#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_bleeding.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_nvse.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  namespace {

    using Get3DFn  = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);
    using IsDeadFn = uint32_t  (__fastcall*)(uintptr_t actor, void* unused, uint32_t unknown);

    // How long a wound bleeds (s), how many at once, the drips moved this often (s) when their bone moved this far
    // (m); the others' health looked at this often (s), this near (m)
    constexpr float    BleedFor    = 25.0f;
    constexpr uint32_t MostBleeds  = 10;
    constexpr float    MoveEvery   = 0.1f;
    constexpr float    MoveFrom    = 0.01f;
    constexpr float    LookEvery   = 0.25f;
    constexpr float    LookWithin  = 40.0f;
    // A wound made by the hands' blades or blows is not made again by the health it took (s)
    constexpr float    ExactWins   = 0.5f;
    constexpr uint32_t MaxActors   = 4096;

    struct Bleed {
      uintptr_t   actor  = 0;
      uintptr_t   root   = 0;
      std::string bone;
      VrVector3   local  = { };
      float       left   = BleedFor;
      uintptr_t   ref    = 0;
      uint32_t    refId  = 0;
      VrVector3   placed = { };
      float       moveWait = 0.0f;
    };

    struct Pending {
      uintptr_t   actor = 0;
      std::string bone;
      VrVector3   local = { };
    };

    bool g_enabled = true;
    std::mutex g_mutex;
    std::vector<Pending> g_pending;
    std::vector<Bleed>   g_bleeds;
    std::map<uintptr_t, float> g_health;
    std::map<uintptr_t, std::chrono::steady_clock::time_point> g_exact;
    std::chrono::steady_clock::time_point g_last = { };
    float g_lookWait = 0.0f;
    uint32_t g_logs = 0;

    bool  g_compiled = false;
    void* g_baseScript   = nullptr;
    void* g_placeScript  = nullptr;
    void* g_moveScript   = nullptr;
    void* g_removeScript = nullptr;
    void* g_healthScript = nullptr;
    void* g_hitScript    = nullptr;
    void* g_base = nullptr;

    template<typename T>
    T read(uintptr_t base, uintptr_t offset = 0) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(value));
      return value;
    }

    template<typename Fn>
    Fn slot(uintptr_t object, uintptr_t offset) {
      return reinterpret_cast<Fn>(read<uintptr_t>(read<uintptr_t>(object), offset));
    }

    VrVector3 position(uintptr_t node) { return read<VrVector3>(node, VrGame::ObjectWorldTranslation); }
    VrGameRotation rotation(uintptr_t node) { return read<VrGameRotation>(node, VrGame::ObjectWorldRotation); }

    bool compile() {
      if (g_compiled)
        return g_placeScript && g_base;

      g_compiled = true;
      g_baseScript = vrNvseCompile("ref rWho\nref rBase\nBegin Function { rWho }\n"
        "set rBase to GetFormFromMod \"FalloutNV.esm\" \"099B6C\"\nSetFunctionValue rBase\nEnd\n");
      // 30/10 (user: the blood floats, not on the NPC): placed from him, at once where the wound is (JIP LN's
      // SetPosEx moves its 3D too, SetPos left it where it was made)
      g_placeScript = vrNvseCompile("ref rWho\nfloat fX\nfloat fY\nfloat fZ\nfloat fD\nref rBase\nref rDrip\n"
        "Begin Function { rWho, fX, fY, fZ, fD }\nset rBase to GetFormFromMod \"FalloutNV.esm\" \"099B6C\"\n"
        "set rDrip to rWho.PlaceAtMe rBase 1\nrDrip.SetPosEx fX fY fZ\nSetFunctionValue rDrip\nEnd\n");
      g_moveScript = vrNvseCompile("ref rDrip\nfloat fX\nfloat fY\nfloat fZ\nBegin Function { rDrip, fX, fY, fZ }\n"
        "rDrip.SetPosEx fX fY fZ\nEnd\n");
      g_removeScript = vrNvseCompile("ref rDrip\nBegin Function { rDrip }\nrDrip.Disable\nrDrip.MarkForDelete\nEnd\n");
      g_healthScript = vrNvseCompile("ref rWho\nfloat f\nBegin Function { rWho }\nset f to rWho.GetAV Health\n"
        "SetFunctionValue f\nEnd\n");
      g_hitScript = vrNvseCompile("ref rWho\nfloat f\nBegin Function { rWho }\nset f to rWho.GetHitLocation\n"
        "SetFunctionValue f\nEnd\n");

      uintptr_t player = read<uintptr_t>(VrGame::Player);

      if (g_baseScript && player)
        vrNvseForm(g_baseScript, reinterpret_cast<void*>(player), g_base);

      Logger::info(str::format("VR: Bleeding: the dripping blood ", g_base ? "found" : "NOT found", ", scripts ",
        g_placeScript && g_moveScript && g_removeScript ? "compiled" : "NOT compiled", ", shots ",
        g_healthScript && g_hitScript ? "followed (health and the part hit)" : "not followed"));
      return g_placeScript && g_base;
    }

    bool listed(uintptr_t actor) {
      if (!VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
       || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return false;

      auto actors = read<const uintptr_t*>(VrGame::ProcessActors);
      auto end    = read<uint32_t>(VrGame::ProcessHighEnd);

      for (uint32_t i = 0; actors && end <= MaxActors && i < end; i++)
        if (actors[i] == actor)
          return true;

      return false;
    }

    uintptr_t root3D(uintptr_t actor) {
      uintptr_t root = slot<Get3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr);
      return root ? vrGameAsNode(root) : 0;
    }

    bool refAlive(const Bleed& b) {
      return b.ref && VrGameMemory::readable(b.ref, 0x40) && read<uint32_t>(b.ref, VrGame::FormId) == b.refId;
    }

    void remove(Bleed& b) {
      if (g_removeScript && refAlive(b))
        vrNvseRun(g_removeScript, reinterpret_cast<void*>(b.ref));

      b.ref = 0;
    }

    // The game's hit location (BGSBodyPart's type) to the bone a shot's wound is on
    const char* boneOfHit(int32_t hit) {
      switch (hit) {
        case 1: case 2: case 13: return "Bip01 Head";
        case 3:  return "Bip01 L UpperArm";
        case 4:  return "Bip01 L Forearm";
        case 5:  return "Bip01 R UpperArm";
        case 6:  return "Bip01 R Forearm";
        case 7:  return "Bip01 L Thigh";
        case 8:  return "Bip01 L Calf";
        case 9:  return "Bip01 L Foot";
        case 10: return "Bip01 R Thigh";
        case 11: return "Bip01 R Calf";
        case 12: return "Bip01 R Foot";
        default: return "Bip01 Spine2";
      }
    }

    void addLocked(uintptr_t actor, const std::string& bone, const VrVector3& local) {
      for (Bleed& b : g_bleeds) {
        if (b.actor == actor && b.bone == bone && vrLength(b.local - local) < 0.05f * VrGameUnitsPerMetre) {
          b.left = BleedFor;
          return;
        }
      }

      // The oldest makes room
      if (g_bleeds.size() >= MostBleeds) {
        auto oldest = std::min_element(g_bleeds.begin(), g_bleeds.end(),
          [] (const Bleed& a, const Bleed& b) { return a.left < b.left; });
        remove(*oldest);
        g_bleeds.erase(oldest);
      }

      Bleed b;
      b.actor = actor;
      b.bone  = bone;
      b.local = local;
      g_bleeds.push_back(b);
    }

    // Who lost health since last looked: a wound on the part hit last
    void lookForShots(uintptr_t player) {
      if (!g_healthScript || !g_hitScript)
        return;

      auto actors = read<const uintptr_t*>(VrGame::ProcessActors);
      auto end    = read<uint32_t>(VrGame::ProcessHighEnd);
      VrVector3 me = read<VrVector3>(player, VrGame::RefLocation);
      auto now = std::chrono::steady_clock::now();
      std::map<uintptr_t, float> seen;

      for (uint32_t i = 0; actors && end <= MaxActors && i < end; i++) {
        uintptr_t actor = actors[i];

        if (!actor || actor == player || !VrGameMemory::readable(actor, 0x40))
          continue;

        if (vrLength(read<VrVector3>(actor, VrGame::RefLocation) - me) > LookWithin * VrGameUnitsPerMetre)
          continue;

        double health = 0.0;

        if (!vrNvseNumber(g_healthScript, reinterpret_cast<void*>(actor), health))
          continue;

        seen[actor] = float(health);
        auto was = g_health.find(actor);

        if (was == g_health.end() || float(health) > was->second - 1.0f)
          continue;

        auto exact = g_exact.find(actor);

        if (exact != g_exact.end() && std::chrono::duration<float>(now - exact->second).count() < ExactWins)
          continue;

        double hit = 0.0;
        vrNvseNumber(g_hitScript, reinterpret_cast<void*>(actor), hit);
        uintptr_t root = root3D(actor);
        uintptr_t node = root ? vrFindGameObject(root, boneOfHit(int32_t(hit)), 32) : 0;

        if (!node)
          continue;

        // Its middle, on the side towards the player
        VrVector3 at = position(node);
        uintptr_t children = read<uintptr_t>(node, VrGame::NodeChildren);
        uint16_t  count    = read<uint16_t>(node, VrGame::NodeChildCount);
        uintptr_t child    = children && count ? read<uintptr_t>(children) : 0;

        if (child && VrGameMemory::readable(child, 0xA0))
          at = at + (position(child) - at) * 0.5f;

        VrVector3 toMe = me - at;
        toMe.z = 0.0f;
        float length = vrLength(toMe);

        if (length > 1e-3f)
          at = at + toMe * (0.06f * VrGameUnitsPerMetre / length);

        addLocked(actor, boneOfHit(int32_t(hit)), vrTranspose(rotation(node)) * (at - position(node)));

        if (g_logs++ < 60)
          Logger::info(str::format("VR: Bleeding: hurt (", was->second - float(health), " health), hit at ",
            int32_t(hit), ": bleeds from ", boneOfHit(int32_t(hit))));
      }

      g_health.swap(seen);
    }

  }


  void vrBleedConfigure(bool enabled) {
    g_enabled = enabled;
    Logger::info(enabled ? "VR: Bleeding: on (d3d9.vrBleeding)" : "VR: Bleeding: off (d3d9.vrBleeding)");
  }


  void vrBleedAdd(uintptr_t actor, uintptr_t bone, const VrVector3& point) {
    if (!g_enabled || !actor || !bone || !VrGameMemory::readable(bone, 0xA0))
      return;

    auto name = read<const char*>(bone, VrGame::ObjectName);

    if (!name)
      return;

    std::lock_guard<std::mutex> lock(g_mutex);
    g_pending.push_back({ actor, name, vrTranspose(rotation(bone)) * (point - position(bone)) });
    g_exact[actor] = std::chrono::steady_clock::now();
  }


  void vrBleedOnMainLoop() {
    auto now = std::chrono::steady_clock::now();
    float dt = g_last.time_since_epoch().count() ? std::min(std::chrono::duration<float>(now - g_last).count(), 0.25f) : 0.0f;
    g_last = now;
    uintptr_t player = VrGameMemory::readable(VrGame::Player, 4) ? read<uintptr_t>(VrGame::Player) : 0;

    if (!player)
      return;

    std::lock_guard<std::mutex> lock(g_mutex);

    // 30/10: off, any drip still placed is taken away
    if (!g_enabled) {
      for (Bleed& b : g_bleeds)
        remove(b);

      g_bleeds.clear();
      g_pending.clear();
      return;
    }

    if (!compile())
      return;

    for (const Pending& p : g_pending)
      addLocked(p.actor, p.bone, p.local);

    g_pending.clear();

    if ((g_lookWait -= dt) <= 0.0f) {
      g_lookWait = LookEvery;
      lookForShots(player);
    }

    for (auto it = g_bleeds.begin(); it != g_bleeds.end();) {
      Bleed& b = *it;
      b.left -= dt;
      uintptr_t root = b.left > 0.0f && listed(b.actor) ? root3D(b.actor) : 0;
      uintptr_t node = root ? vrFindGameObject(root, b.bone.c_str(), 32) : 0;

      if (!node) {
        remove(b);
        it = g_bleeds.erase(it);
        continue;
      }

      VrVector3 at = position(node) + rotation(node) * b.local;

      if (!b.ref) {
        void* ref = nullptr;

        if (vrNvseFormRefNumbers(g_placeScript, reinterpret_cast<void*>(b.actor), at.x, at.y, at.z, 0.0f, ref) && ref) {
          b.ref    = reinterpret_cast<uintptr_t>(ref);
          b.refId  = read<uint32_t>(b.ref, VrGame::FormId);
          b.placed = at;
        } else {
          it = g_bleeds.erase(it);
          continue;
        }
      } else if ((b.moveWait -= dt) <= 0.0f && vrLength(at - b.placed) > MoveFrom * VrGameUnitsPerMetre) {
        b.moveWait = MoveEvery;

        if (refAlive(b) && g_moveScript) {
          vrNvseRunRefNumbers(g_moveScript, reinterpret_cast<void*>(b.ref), at.x, at.y, at.z);
          b.placed = at;
        }
      }

      ++it;
    }
  }

}
