#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_chamber_round.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_math.h"
#include "vr_weapon_aim.h"
#include "vr_weapon_hand.h"
#include "vr_weapon_parts.h"

namespace dxvk {

  namespace {

    using ObjectUpdateFn = void (__fastcall*)(uint8_t* object, void* unused, void* updateData);

    // The parts are a few levels below the weapon node (as vr_weapon_parts.cpp)
    constexpr uint32_t MaxDepth = 12;

    // 21/11: VrRackHand::update serves the gun (chambers, throws the round out) at 60 % of the travel (BackShare): the
    // round is thrown out there too; a stroke starts past 8 % and ends home under 4 %; a cover is open at 90 %
    constexpr float EjectShare      = 0.6f;
    constexpr float StrokeStart     = 0.08f;
    constexpr float StrokeEnd       = 0.04f;
    constexpr float ForwardShare    = 0.05f;
    constexpr float CoverOpenShare  = 0.9f;
    // A gun the hand does not work: the travel its own animation is measured against (the hands' fallback, 4 cm)
    constexpr float FallbackTravel  = 0.04f;
    // After a shot of a gun that cycles itself: its spent case shown until its own bolt animation takes it, at most
    constexpr double SpentSeconds   = 0.6;

    bool g_on     = true;
    bool g_covers = true;

    std::atomic<uint8_t> g_want = { uint8_t(VrChamberContent::Empty) };
    std::atomic<int32_t> g_clip = { -1 };

    template<typename T>
    T rd(const uint8_t* base, uintptr_t offset) {
      T value;
      std::memcpy(&value, base + offset, sizeof(value));
      return value;
    }

    template<typename T>
    void wr(uint8_t* base, uintptr_t offset, const T& value) {
      std::memcpy(base + offset, &value, sizeof(value));
    }

    VrGameRotation readRotation(const uint8_t* object, uintptr_t offset) {
      VrGameRotation r;
      std::memcpy(r.m, object + offset, sizeof(r.m));
      return r;
    }

    const char* nameOf(const uint8_t* object) {
      auto name = rd<const char*>(object, VrGame::ObjectName);
      return name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 1) && strnlen(name, 256) < 256 ? name : "";
    }

    uint8_t* parentOf(const uint8_t* object) {
      return rd<uint8_t*>(object, VrGame::ObjectParent);
    }

    uint8_t* find(uint8_t* root, const char* name) {
      return reinterpret_cast<uint8_t*>(vrFindGameObject(reinterpret_cast<uintptr_t>(root), name, MaxDepth));
    }

    template<typename Fn>
    void forChildren(uint8_t* object, const Fn& fn) {
      uintptr_t node = vrGameAsNode(reinterpret_cast<uintptr_t>(object));

      if (!node || !VrGameMemory::readable(node + VrGame::NodeChildCount, 2))
        return;

      auto children = rd<uint8_t* const*>(reinterpret_cast<const uint8_t*>(node), VrGame::NodeChildren);
      auto count    = rd<uint16_t>(reinterpret_cast<const uint8_t*>(node), VrGame::NodeChildCount);

      if (!children || count > 256 || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(children), count * sizeof(void*)))
        return;

      for (uint32_t i = 0; i < count; i++) {
        if (children[i])
          fn(children[i]);
      }
    }

    void setCulled(uint8_t* object, bool culled) {
      if (!object)
        return;

      uint32_t flags = rd<uint32_t>(object, VrGame::ObjectFlags);
      uint32_t want  = culled ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled);

      if (want != flags)
        wr(object, VrGame::ObjectFlags, want);
    }

    void placeLocal(uint8_t* object, const VrVector3& local, void* updateData) {
      VrVector3 was = rd<VrVector3>(object, VrGame::NodeLocalTranslate);

      if (vrLength(was - local) < 1e-4f)
        return;

      wr(object, VrGame::NodeLocalTranslate, local);
      reinterpret_cast<ObjectUpdateFn>(VrGame::ObjectUpdate)(object, nullptr, updateData);
    }

    const char* contentName(VrChamberContent c) {
      switch (c) {
        case VrChamberContent::Live: return "a live round";
        case VrChamberContent::Case: return "the spent case only";
        default:                     return "empty";
      }
    }

    double nowSeconds() {
      using namespace std::chrono;
      return duration<double>(steady_clock::now().time_since_epoch()).count();
    }

    // At most 300 lines a session and 10 a second
    bool logAllowed() {
      static uint32_t total = 0;
      static double   second = 0.0;
      static uint32_t inSecond = 0;
      double now = nowSeconds();

      if (now - second >= 1.0) {
        second   = now;
        inSecond = 0;
      }

      if (total >= 300 || inSecond >= 10)
        return false;

      total++;
      inSecond++;
      return true;
    }

    struct Cover {
      uint8_t*  node   = nullptr;
      VrVector3 rest;
      float     length = 0.0f;   // model units
    };

    // The model found with the nodes (cached by its root), or the last one looked at without them
    struct Model {
      const uint8_t* form    = nullptr;
      uint8_t*  root         = nullptr;
      uint8_t*  chamber      = nullptr;
      VrVector3 chamberRest;
      uint8_t*  bullet       = nullptr;
      uint32_t  cases        = 0;
      uint8_t*  fixed        = nullptr;
      std::vector<Cover> covers;
      uint8_t*  muzzle       = nullptr;
      // The rack part as the game animates it (its local place in the root's frame), when it hangs from the root
      uint8_t*  rack         = nullptr;
      VrVector3 rackRest;
    };

    Model    g_model;
    // The weapon node's first child and the form last looked at (found or not)
    uint8_t*       g_lookedChild = nullptr;
    const uint8_t* g_lookedForm  = nullptr;

    // The round's cycle
    struct Cycle {
      VrChamberContent shown       = VrChamberContent::Empty;
      VrChamberContent settledWant = VrChamberContent::Empty;
      VrChamberContent carried     = VrChamberContent::Empty;
      VrChamberContent drawn       = VrChamberContent::Empty;
      bool    stroke     = false;
      bool    ejected    = false;
      bool    incoming   = false;
      bool    handStroke = false;
      float   maxBack    = 0.0f;
      int32_t lastClip   = -1;
      double  spentUntil = 0.0;
    };

    Cycle g_cycle;

    uint8_t* firstChild(uint8_t* weapon) {
      uint8_t* first = nullptr;
      forChildren(weapon, [&] (uint8_t* child) {
        if (!first)
          first = child;
      });
      return first;
    }

    bool modelStillThere(uint8_t* weapon) {
      if (!g_model.root)
        return false;

      bool there = false;
      forChildren(weapon, [&] (uint8_t* child) {
        there = there || child == g_model.root;
      });

      if (!there)
        return false;

      uint8_t* held = g_model.chamber ? g_model.chamber : g_model.fixed;
      return held && parentOf(held) == g_model.root;
    }

    void lookAt(uint8_t* weapon, const uint8_t* form) {
      g_model = Model();
      g_lookedChild = firstChild(weapon);
      g_lookedForm  = form;

      uint8_t* chamber = find(weapon, "BSISChambered");
      uint8_t* fixed   = find(weapon, "BSISChamberedFixed");

      if (chamber && !vrGameAsNode(reinterpret_cast<uintptr_t>(chamber)))
        chamber = nullptr;

      if (fixed && !vrGameAsNode(reinterpret_cast<uintptr_t>(fixed)))
        fixed = nullptr;

      if (!chamber && !fixed)
        return;

      g_model.form    = form;
      g_model.root    = parentOf(chamber ? chamber : fixed);
      g_model.chamber = chamber;
      g_model.fixed   = fixed;

      if (!g_model.root)
        return;

      std::string parts;

      if (chamber) {
        g_model.chamberRest = rd<VrVector3>(chamber, VrGame::NodeLocalTranslate);

        forChildren(chamber, [&] (uint8_t* child) {
          const char* name = nameOf(child);

          if (!std::strcmp(name, "BSISChamberedBullet")) {
            g_model.bullet = child;
          } else {
            g_model.cases++;
            parts += str::format(", case '", name, "'");
          }
        });

        parts = str::format("'BSISChambered'", parts, g_model.bullet ? ", bullet 'BSISChamberedBullet'" : ", no bullet (a shell)");
      }

      if (fixed)
        parts += parts.empty() ? "'BSISChamberedFixed' (still)" : ", 'BSISChamberedFixed' (still)";

      // The port covers hang from the root: 'BSISPortCover@460' = 4.60 units long, '@370r40' the bolt bar turns 40 degrees too
      forChildren(g_model.root, [&] (uint8_t* child) {
        const char* name = nameOf(child);
        constexpr char Prefix[] = "BSISPortCover@";

        if (std::strncmp(name, Prefix, sizeof(Prefix) - 1))
          return;

        Cover cover;
        cover.node   = child;
        cover.rest   = rd<VrVector3>(child, VrGame::NodeLocalTranslate);
        cover.length = float(std::strtol(name + sizeof(Prefix) - 1, nullptr, 10)) / 100.0f;

        if (cover.length > 0.0f && cover.length < 20.0f) {
          g_model.covers.push_back(cover);
          parts += str::format(", port cover '", name, "' (", cover.length, " units)");
        }
      });

      g_model.muzzle = find(weapon, VrGame::ProjectileNodeName);

      if (!g_model.muzzle)
        g_model.muzzle = find(weapon, VrGame::ProjectileNodeAltName);

      // The bolt as the game animates it: followed only when it hangs from the root too (the same frame)
      uint8_t* rack = vrFindWeaponPart(weapon, VrWeaponPartKind::Rack);

      if (rack && parentOf(rack) == g_model.root) {
        g_model.rack     = rack;
        g_model.rackRest = rd<VrVector3>(rack, VrGame::NodeLocalTranslate);
      }

      const char* gun   = form ? rd<const char*>(form, VrGame::WeaponFullName) : nullptr;
      const char* model = form ? rd<const char*>(form, VrGame::WeaponModelPath) : nullptr;

      if (logAllowed()) {
        Logger::info(str::format("VR: Chamber: '", gun ? gun : "", "' (", model ? model : "", ") shows its chambered round: ", parts,
          rack ? str::format(", its bolt '", nameOf(rack), g_model.rack ? "' (its animation followed too)" : "' (not under the root: the hand's pull only)")
               : std::string(", no bolt part (shown / hidden only, the hand's pull if any)"),
          g_model.muzzle ? "" : ", no ProjectileNode (the round rides back along -X)"));
      }

      // A new model: the round as the state says, no stroke
      VrChamberContent want = VrChamberContent(g_want.load());
      g_cycle = Cycle();
      g_cycle.shown       = want;
      g_cycle.settledWant = want;
      g_cycle.drawn       = want;
      g_cycle.lastClip    = g_clip.load();
    }

    void logState(const uint8_t* form, VrChamberContent from, VrChamberContent to, const char* why) {
      if (from == to || !logAllowed())
        return;

      const char* gun = form ? rd<const char*>(form, VrGame::WeaponFullName) : nullptr;
      Logger::info(str::format("VR: Chamber: '", gun ? gun : "", "': ", contentName(from), " -> ", contentName(to), " (", why, ")"));
    }

  }


  void vrChamberRoundConfigure(bool on, bool covers) {
    g_on     = on;
    g_covers = covers;
    Logger::info(str::format("VR: Chamber: the round in the chamber drawn on the meshes that carry it ", on ? "on" : "off",
      ", port covers ", covers ? "on" : "off", " (d3d9.vrChamberRound, d3d9.vrChamberPortCovers)"));
  }


  bool vrChamberRoundEnabled() {
    return g_on;
  }


  VrChamberContent vrChamberContentFor(const VrReloadSituation* situation, int32_t clip) {
    if (!situation || situation->kind == VrReloadKind::None)
      return clip > 0 ? VrChamberContent::Live : VrChamberContent::Empty;

    if (situation->actionOpen || situation->pendingFill)
      return VrChamberContent::Empty;

    // A jam, or a hand-cycled gun after a shot (vrTubeWorkEachShot) or after its last round: the spent case is there
    if (situation->jammed || situation->unchambered)
      return VrChamberContent::Case;

    return clip > 0 ? VrChamberContent::Live : VrChamberContent::Empty;
  }


  void vrChamberRoundSetState(VrChamberContent content, int32_t clip) {
    g_want = uint8_t(content);
    g_clip = clip;
  }


  void vrChamberRoundPlace(uint8_t* weapon, const uint8_t* form, const VrChamberBolt& bolt, void* updateData) {
    if (!g_on || !weapon)
      return;

    // Cached per model: looked at again only when the weapon node's model or the form changes
    if (!modelStillThere(weapon)) {
      if (firstChild(weapon) == g_lookedChild && form == g_lookedForm && !g_model.root)
        return;

      lookAt(weapon, form);

      if (!g_model.root)
        return;
    }

    Model& m = g_model;
    Cycle& c = g_cycle;
    double now = nowSeconds();

    // The root's frame: the hand's pull (metres in the world) in its units
    float scale = rd<float>(m.root, VrGame::ObjectWorldScale);
    scale = std::isfinite(scale) && scale > 1e-3f ? scale : 1.0f;
    const float perMetre = VrGameUnitsPerMetre / scale;

    // Back along the barrel: from the muzzle to the chamber, in the root's frame
    VrVector3 back = { -1.0f, 0.0f, 0.0f };
    uint8_t*  at   = m.chamber ? m.chamber : m.fixed;

    if (m.muzzle && at) {
      VrGameRotation toRoot = vrTranspose(readRotation(m.root, VrGame::ObjectWorldRotation));
      VrVector3 way = toRoot * (rd<VrVector3>(at, VrGame::ObjectWorldTranslation) - rd<VrVector3>(m.muzzle, VrGame::ObjectWorldTranslation));
      float length = vrLength(way);

      if (length > 1e-3f)
        back = way * (1.0f / length);
    }

    float travel = (bolt.hasRack && bolt.travel > 1e-4f ? bolt.travel : FallbackTravel) * perMetre;
    float handBack = bolt.hasRack ? std::clamp(bolt.pull, 0.0f, bolt.travel * 1.1f) * perMetre : 0.0f;

    // The bolt as the game's own animation moves it (a shot's cycle, the game's reload), from its home: its place
    // forward-most seen (the model may be found mid-stroke)
    float gameBack = 0.0f;

    if (m.rack) {
      float along = vrDot(rd<VrVector3>(m.rack, VrGame::NodeLocalTranslate) - m.rackRest, back);

      if (along < 0.0f)
        m.rackRest = m.rackRest + back * along;
      else
        gameBack = std::min(along, travel * 1.1f);
    }

    float boltBack = std::max(handBack, gameBack);

    VrChamberContent want = VrChamberContent(g_want.load());
    int32_t clip = g_clip.load();
    VrChamberContent before = c.drawn;

    if (!c.stroke) {
      // A shot of a gun that cycles itself: its spent case until its own animation takes it (or a moment)
      if (clip >= 0 && c.lastClip > clip && c.shown == VrChamberContent::Live && want == VrChamberContent::Live && vrPlayerFiredWithin(0.3f)) {
        c.shown = VrChamberContent::Case;
        c.spentUntil = now + SpentSeconds;
      } else if (want != c.settledWant) {
        c.shown       = want;
        c.settledWant = want;
        c.spentUntil  = 0.0;
      }

      if (c.spentUntil > 0.0 && now > c.spentUntil) {
        c.spentUntil = 0.0;
        c.shown = want;
      }

      if (boltBack > StrokeStart * travel) {
        c.stroke     = true;
        c.ejected    = false;
        c.incoming   = false;
        c.maxBack    = boltBack;
        c.carried    = c.shown;
        c.handStroke = bolt.held;
      }
    }

    c.lastClip = clip;

    float offset = 0.0f;
    VrChamberContent drawn = c.shown;

    if (c.stroke) {
      c.handStroke = c.handStroke || bolt.held;
      c.maxBack    = std::max(c.maxBack, boltBack);

      if (!c.ejected && boltBack >= EjectShare * travel) {
        c.ejected = true;

        if (c.carried != VrChamberContent::Empty)
          logState(form, c.carried, VrChamberContent::Empty, str::format("thrown out at ", int(EjectShare * 100.0f), " % of the pull").c_str());

        c.carried = VrChamberContent::Empty;
      }

      // The next round at the bolt face as it comes forward
      if (c.ejected && !c.incoming && want == VrChamberContent::Live
       && (boltBack < c.maxBack - ForwardShare * travel || boltBack < EjectShare * travel))
        c.incoming = true;

      if (boltBack < StrokeEnd * travel) {
        // Home: thrown out (the next one chambered, or nothing); a press-check keeps what it held; a cycle of the
        // game's own animation that did not reach the eject point leaves what the game says
        VrChamberContent home = c.ejected ? (c.incoming || want == VrChamberContent::Live ? VrChamberContent::Live : VrChamberContent::Empty)
          : (c.handStroke ? c.carried : want);
        c.stroke      = false;
        c.shown       = home;
        c.settledWant = want;
        c.spentUntil  = 0.0;
        drawn         = home;
      } else if (!c.ejected) {
        drawn  = c.carried;
        offset = boltBack;
      } else if (c.incoming) {
        drawn  = VrChamberContent::Live;
        offset = boltBack;
      } else {
        drawn  = VrChamberContent::Empty;
      }
    }

    c.drawn = drawn;

    if (drawn != before && !(c.stroke && c.ejected && drawn == VrChamberContent::Empty))
      logState(form, before, drawn, c.stroke ? (c.incoming ? "the next round rides in with the bolt" : "riding with the bolt") : "the reload state");

    // Drawn: the case and bullet shown or culled, the round moved with the bolt
    if (m.chamber) {
      setCulled(m.chamber, drawn == VrChamberContent::Empty);
      setCulled(m.bullet, drawn != VrChamberContent::Live);
      placeLocal(m.chamber, m.chamberRest + back * offset, updateData);
    }

    // The Combat Shotgun's shell stays where it is, seen through the slide's window
    if (m.fixed)
      setCulled(m.fixed, drawn == VrChamberContent::Empty);

    if (g_covers) {
      float open = std::clamp(boltBack / std::max(CoverOpenShare * travel, 1e-3f), 0.0f, 1.0f);

      for (const Cover& cover : m.covers)
        placeLocal(cover.node, cover.rest + back * (cover.length * open), updateData);
    }
  }

}
