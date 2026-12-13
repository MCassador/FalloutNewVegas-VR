#include "../../util/log/log.h"
#include "../../util/util_string.h"
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>

#include "vr_body_slots.h"
#include "vr_magazine.h"
#include "vr_math.h"

// log.h brings windows.h, whose far / near macros clash with the names below
#undef far
#undef near

namespace dxvk {

  namespace {

    struct PartException {
      const char*      name;
      VrWeaponPartKind kind;
    };

    // Parts the keywords would get wrong, compared without case and
    // without the "##" prefix
    const PartException PartExceptions[] = {
      // The sniper rifle's second magazine model, for its other clip size
      { "srcliphigh",  VrWeaponPartKind::None },
      // The clamp over the Tesla cannon's cell (##TCECCell), which its
      // reload animation carries in
      { "tcclip",      VrWeaponPartKind::None },
      // The missile or mini-nuke in a launcher's tube
      { "nifround",    VrWeaponPartKind::Projectile },
      // 29/10 (user: some of the new weapons' bolts cannot be pulled): Weapons of the New Millenia's AKs (AK-47, AK-74,
      // AKS-74u, AN-94, AEK-971, 9A-91) and Sten name their bolt after the riot shotgun's mechanism, the M14 its
      // operating rod's handle
      { "riotmechanism", VrWeaponPartKind::Rack },
      { "pullrod",       VrWeaponPartKind::Rack },
    };

    // Also the ammunition boxes of the heavy weapons and the Red Glare's
    // rocket canister
    const char* const MagazineWords[] = { "clip", "magazine", "drum", "cell", "battery", "ammo", "canister" };

    // Parts next to the magazine, or magazines that do not come out
    const char* const NotMagazineWords[] = { "release", "latch", "lock", "spring", "peg", "bay", "assembly", "moon" };

    const char* const RackWords[] = { "slide", "bolt", "charginghandle", "lever", "bar" };

    // Barrels, and parts next to the rack part
    const char* const NotRackWords[] = { "barrel", "lock", "pin", "release", "trigger" };

    const char* const RoundWords[] = { "shell", "bullet", "round" };

    // Spent cases
    const char* const NotRoundWords[] = { "empty", "casing" };

    const char* const HingeWords[] = { "stock" };

    // The lock over a magazine, named with it
    const char* const LockWords[] = { "lock" };

    const char* const LoaderWords[] = { "speedloader" };

    // A loading gate, and the cap over the loading port of the Cowboy
    // repeater, the brush gun and the trail carbine
    const char* const GateWords[] = { "gate", "reloadcap" };

    // What a cylinder holds besides rounds: spent cases
    const char* const CartridgeWords[] = { "shell", "bullet", "casing" };

    template<size_t N>
    bool containsAny(const std::string& name, const char* const (&words)[N]) {
      for (const char* word : words) {
        if (name.find(word) != std::string::npos)
          return true;
      }

      return false;
    }

  }


  namespace {

    // The name without its "##" prefix and geometry suffix, in lower case,
    // or an empty name if it is not a part
    std::string partName(const char* name) {
      std::string part;

      if (!name || std::strncmp(name, "##", 2))
        return part;

      for (const char* c = name + 2; *c && *c != ':'; c++)
        part += char(std::tolower(static_cast<unsigned char>(*c)));

      return part;
    }

    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

  }


  VrWeaponPartKind vrClassifyWeaponPart(const char* name) {
    std::string part = partName(name);

    if (part.empty())
      return VrWeaponPartKind::None;

    for (const PartException& exception : PartExceptions) {
      if (part == exception.name)
        return exception.kind;
    }

    if (containsAny(part, LoaderWords))
      return VrWeaponPartKind::Loader;

    if (containsAny(part, MagazineWords) && containsAny(part, LockWords))
      return VrWeaponPartKind::Lock;

    if (containsAny(part, MagazineWords) && !containsAny(part, NotMagazineWords))
      return VrWeaponPartKind::Magazine;

    if (containsAny(part, RackWords) && !containsAny(part, NotRackWords))
      return VrWeaponPartKind::Rack;

    if (containsAny(part, RoundWords) && !containsAny(part, NotRoundWords))
      return VrWeaponPartKind::Round;

    if (containsAny(part, HingeWords))
      return VrWeaponPartKind::Hinge;

    if (containsAny(part, GateWords))
      return VrWeaponPartKind::Gate;

    return VrWeaponPartKind::None;
  }


  // 19/11 (user: some guns have no hands' reload and no rounds shown; the logs: mods' and DLC's NIFs name their magazine "Mag", "##Mag01", "M4Mag" or
  // "Clip" without the "##" the parts have): d3d9.vrReloadAnyMagazine: a second look, only when no "##" magazine was found, at any node or shape whose
  // name (any case, "##" or not) has clip / mag / magazine / drum in it, and none of the parts next to a magazine nor "magnum", "magnet", "image"
  bool g_anyMagazine = true;

  void vrReloadAnyMagazineConfigure(bool on) {
    g_anyMagazine = on;
  }

  bool vrReloadAnyMagazine() {
    return g_anyMagazine;
  }


  // 22/11 (Weapons of the New Millenia's L96A1: its magazine '##SRClip' and bolt '##TurnLever', its reload animation 2hrreloada.kf moving the
  // hunting rifle's '##HRClip' / '##HRBolt'): d3d9.vrReloadTrackAlias: a magazine (and then a rack part) the reload animation has no track for
  // follows the one magazine (rack) track of the animation that names no part of the model (vr_reload_animation.cpp, VrSequenceTracks::alias)
  bool g_reloadTrackAlias = true;

  void vrReloadTrackAliasConfigure(bool on) {
    g_reloadTrackAlias = on;
    Logger::info(str::format("VR: Reload: a magazine its reload animation does not move follows the animation's own magazine track ",
      on ? "ON" : "off", " (d3d9.vrReloadTrackAlias)"));
  }

  bool vrReloadTrackAlias() {
    return g_reloadTrackAlias;
  }


  // 22/11 (user: "some of the new weapons don't show the rounds in the holster"): the ammunition pouch hung only a magazine's copy
  // (VrManualReload::m_spareShown: VrReloadKind::Magazine); d3d9.vrPouchSpareRounds: the speed loader of a revolver and the round of a gun
  // loaded round by round or of a break action hang there too (vr_weapon_hand.cpp placeSpare, m_lastSparePart)
  bool g_pouchSpareRounds = true;

  void vrPouchSpareRoundsConfigure(bool on) {
    g_pouchSpareRounds = on;
    Logger::info(str::format("VR: Pouch: the speed loader / round of the guns not loaded by magazine hangs there too ",
      on ? "ON" : "off", " (d3d9.vrPouchSpareRounds)"));
  }

  bool vrPouchSpareRounds() {
    return g_pouchSpareRounds;
  }


  // 23/11 (Another Millenia without MODWVR's patch; patch_another_millenia.py): see vr_magazine.h
  bool g_reloadAxisCheck   = true;
  bool g_launcherRound     = true;
  bool g_reloadCarriedPart = true;
  bool g_magazineTwins     = true;
  bool g_akimboOneGun      = true;
  bool g_tubeSelfLoading   = true;

  void vrAnotherMilleniaConfigure(bool axisCheck, bool launcherRound, bool carriedPart, bool twins, bool akimboOneGun, bool tubeSelfLoading) {
    g_reloadAxisCheck   = axisCheck;
    g_launcherRound     = launcherRound;
    g_reloadCarriedPart = carriedPart;
    g_magazineTwins     = twins;
    g_akimboOneGun      = akimboOneGun;
    g_tubeSelfLoading   = tubeSelfLoading;
    Logger::info(str::format("VR: Reload: a magazine's way in checked (past its place as it seats, or back in one step) ", axisCheck ? "ON" : "off",
      " (d3d9.vrReloadAxisCheck); a one-round launcher loaded with its grenade / rocket ", launcherRound ? "ON" : "off",
      " (d3d9.vrLauncherRound); the part the reload carries in place of a magazine it never moves ", carriedPart ? "ON" : "off",
      " (d3d9.vrReloadCarriedPart); a second magazine at the same place hidden while the magazine is out ", twins ? "ON" : "off",
      " (d3d9.vrMagazineTwins); an akimbo model's second gun hidden ", akimboOneGun ? "ON" : "off",
      " (d3d9.vrAkimboOneGun); a tube gun with an operating rod / charging handle not worked after each shot ", tubeSelfLoading ? "ON" : "off",
      " (d3d9.vrTubeSelfLoading)"));
  }

  bool vrLauncherRound()     { return g_launcherRound; }
  bool vrReloadCarriedPart() { return g_reloadCarriedPart; }
  bool vrMagazineTwins()     { return g_magazineTwins; }
  bool vrAkimboOneGun()      { return g_akimboOneGun; }
  bool vrTubeSelfLoading()   { return g_tubeSelfLoading; }

  bool vrLooseMagazineName(const char* name) {
    if (!g_anyMagazine || !name || !name[0])
      return false;

    std::string part;
    const char* c = !std::strncmp(name, "##", 2) ? name + 2 : name;

    for (; *c && *c != ':'; c++)
      part += char(std::tolower(static_cast<unsigned char>(*c)));

    // 23/11 (Another Millenia's PKM family: its belt box '##PKMBox', "NONE (the game's reload)"): "box" too, the last look as the others
    static const char* const Loose[] = { "clip", "mag", "drum", "box" };
    static const char* const Not[]   = { "magnum", "magnet", "image", "release", "latch", "lock", "spring", "peg", "bay", "assembly", "moon", "tcclip", "srcliphigh",
                                         "shellcasing", "node", "well", "catch", "button", "guide", "plate" };

    // 22/11 (user: "some of the new weapons can't be reloaded"; Weapons of the New Millenia's Sten Mk. II: its side magazine is
    // '##PowerCellAssembly', the node its reload animation 2hareloadd.kf carries out and back, refused above for "assembly"): a magazine
    // here only, the last look, when the model has no other (the vanilla Gauss rifle's '##MicroFusionCell' is found first)
    if (part == "powercellassembly")
      return true;

    if (!containsAny(part, Loose))
      return false;

    for (const char* word : Not) {
      if (part.find(word) != std::string::npos)
        return false;
    }

    return true;
  }


  bool vrIsCartridgePart(const char* name) {
    VrWeaponPartKind kind = vrClassifyWeaponPart(name);

    return kind == VrWeaponPartKind::Round
      || (kind == VrWeaponPartKind::None && containsAny(partName(name), CartridgeWords));
  }


  float vrDistanceToSegment(
    const VrVector3&            point,
    const VrVector3&            start,
    const VrVector3&            axis,
          float                 length) {
    float along = std::clamp(vrDot(point - start, axis), 0.0f, length);
    return vrLength(point - (start + axis * along));
  }


  bool vrIsAtMagazinePouch(
    const VrGameCameraPose&     head,
    const VrVector3&            hand,
    const VrMagazinePouch&      pouch) {
    // Level, forward follows the head's forward axis, and its up axis
    // as the head pitches towards straight up or down
    VrVector3 forward = {
      head.forward.x - head.forward.z * head.up.x,
      head.forward.y - head.forward.z * head.up.y,
      0.0f };

    float length = vrLength(forward);

    if (length < 1e-4f)
      return false;

    forward = forward * (1.0f / length);

    // The game's world is right-handed with Z up: facing north (+Y), east
    // (+X) is to the right
    VrVector3 right  = { forward.y, -forward.x, 0.0f };
    VrVector3 offset = (hand - head.position) * (1.0f / VrGameUnitsPerMetre);

    return -vrDot(offset, forward) >= pouch.behind
        &&  vrDot(offset, right)   <= pouch.right
        &&  offset.z               >= -pouch.below
        &&  vrLength(offset)       <= pouch.reach;
  }


  // 11/11: the hand at the magazine editor's place at the holster
  static bool atHolster(const VrMagazineInput& input) {
    return input.hasHolster && vrLength(input.hand - input.holster) < VrSpareReach * VrGameUnitsPerMetre;
  }


  // 19/11 (user: the magazine "meio que puxa": caught at 6 cm of the way in and drawn at the mouth at once; MODWVR: a funnel that takes the
  // magazine within 7 cm and commits it within 3 cm, modwvr-spec-holster-pouch.md): d3d9.vrMagGuidedInsert: from 7 cm off the way in its angle and place
  // lean towards the well's line (more the nearer), on it at 3 cm; on the rail it is where the hand is along the well (no jump to the mouth), and it
  // clicks in only pushed all the way
  namespace {
    bool g_magGuided = true;
    constexpr float GuideOuter  = 0.07f;
    constexpr float GuideCommit = 0.03f;
    uint32_t g_magGuideLogs = 0;
    // 06/12 (user, Weapons of the New Millenia's VSS Vintorez: "close to putting it in, it is thrown out"; log 06/12 14:36: 7 times 'on the well's rail'
    // then 'let go of' with nothing between, the cause not in the log): d3d9.vrMagReleaseAtEndClicks, and every insert that ends without clicking in logged
    bool g_magReleaseAtEnd = true;
    uint32_t g_magEndLogs = 0;

    double secondsNow() {
      return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
  }

  void vrMagReleaseAtEndConfigure(bool on) {
    g_magReleaseAtEnd = on;
    Logger::info(str::format("VR: Mag insert: a magazine on the rail let go of in the frame it reaches its place clicks in ", on ? "ON" : "off",
      " (d3d9.vrMagReleaseAtEndClicks); an insert that ends without clicking in is logged ('Mag insert: ENDED without clicking in')"));
  }

  bool vrMagReleaseAtEnd() {
    return g_magReleaseAtEnd;
  }


  void VrMagazineHand::railBegin(float along, float across) {
    m_railFrames  = 0;
    m_railSince   = secondsNow();
    m_railDeepest = along;
    m_railAlong   = along;
    m_railAcross  = across;
    m_railAside   = 0.0f;
    m_railTraced  = 0;
  }


  void VrMagazineHand::railFrame(float along, float across, float aside) {
    m_railFrames++;
    m_railDeepest = std::min(m_railDeepest, along);
    m_railAlong   = along;
    m_railAcross  = across;
    m_railAside   = aside;
    m_railTrace[m_railTraced % 6] = along;
    m_railTraced++;
  }


  std::string VrMagazineHand::railTrace() const {
    std::string text;
    uint32_t n = std::min<uint32_t>(m_railTraced, 6);

    for (uint32_t i = 0; i < n; i++) {
      float v = m_railTrace[(m_railTraced - n + i) % 6];
      text += str::format(i ? " " : "", std::round(v * 1000.0f) / 10.0f);
    }

    return text.empty() ? std::string("-") : text;
  }


  void VrMagazineHand::railEnd(const char* why, const VrMagazineInput& input) {
    if (g_magEndLogs >= 80)
      return;

    g_magEndLogs++;
    Logger::info(str::format("VR: Mag insert: ENDED without clicking in: ", why, input.active ? "" : " (the last tracked frame's place below)", "; ",
      m_railAlong * 100.0f, " cm out (it clicks at 0, its place; the deepest it went ", m_railDeepest * 100.0f, " cm out, pushed ",
      (m_engageAlong - m_railDeepest) * 100.0f, " cm of the ", m_engageAlong * 100.0f, " cm needed), ", m_railAcross * 100.0f, " cm off its line (moved ",
      m_railAside * 100.0f, " cm aside of the ", m_reach.leave * 100.0f, " allowed); on the rail ", secondsNow() - m_railSince, " s, ", m_railFrames,
      " frames; the last frames' cm out: ", railTrace(), " (d3d9.vrMagReleaseAtEndClicks ", g_magReleaseAtEnd ? 1 : 0, ")"));
  }

  void vrMagGuidedInsertConfigure(bool on) {
    g_magGuided = on;
    Logger::info(on ? "VR: Mag insert: guided along the well (from 7 cm the angle and place lean onto its line, on the rail at 3 cm, it follows the hand, clicks in only at the end) (d3d9.vrMagGuidedInsert)"
                    : "VR: Mag insert: caught at 6 cm and put at the well's mouth as before (d3d9.vrMagGuidedInsert = False)");
  }

  bool vrMagGuidedInsert() {
    return g_magGuided;
  }


  VrMagazineEvent VrMagazineHand::update(const VrMagazineInput& input) {
    bool pressed = input.grip && !m_gripDown;
    m_gripDown = input.grip;

    constexpr float M = VrGameUnitsPerMetre;

    VrVector3 fromWell = (input.held - input.well) * (1.0f / M);
    float along = vrDot(fromWell, input.axis);

    // The mouth of the well, where a magazine enters it, and the way into
    // it from there
    VrVector3 mouth = input.well + input.axis * (m_reach.depth * M);
    float toWay     = vrDistanceToSegment(input.held, mouth, input.axis, m_reach.approach * M) / M;

    switch (m_state) {
      case VrMagazineState::InWeapon:
        if (input.active && pressed && !input.blocked && ejectDistance(input) <= m_reach.eject) {
          seat(input, along);
          m_canInsert = false;
          return VrMagazineEvent::Ejected;
        }

        // 11/11 (user: the magazine editor, "the magazines at the holster to take and adjust"): there (or when the
        // editor's draw asked for it there) the weapon's own magazine comes out into the hand
        if (input.active && input.hasHolster && ((input.forceTake && input.grip) || (pressed && atHolster(input)))) {
          m_state     = VrMagazineState::InHand;
          m_canInsert = false;
          m_canEnter  = toWay > m_reach.capture + m_reach.rearm;
          return VrMagazineEvent::Ejected;
        }
        break;

      case VrMagazineState::Seating: {
        m_guide = 0.0f;

        VrVector3 across = fromWell - input.axis * along;

        // 06/12: the attempt on the rail followed (its place read only while the hands are tracked and free)
        if (m_guidedSeat && input.active)
          railFrame(along - m_alongStart, vrLength(across), vrLength(across - m_acrossStart));

        if (!input.grip || !input.active) {
          if (m_guidedSeat) {
            // 06/12 (d3d9.vrMagReleaseAtEndClicks): let go of in the frame it reached its place (a quick push let go of at its end): clicked in, as
            // it would have the frame before with the trigger held; before, the let-go was read first and it fell from the well
            if (g_magReleaseAtEnd && input.active && along - m_alongStart <= 0.0f) {
              m_seat       = 0.0f;
              m_state      = VrMagazineState::InWeapon;
              m_guidedSeat = false;

              if (g_magGuideLogs++ < 60)
                Logger::info(str::format("VR: Mag insert: clicked in as the trigger was let go of at its place (", -(along - m_alongStart) * 100.0f,
                  " cm past it, ", vrLength(across) * 100.0f, " cm off its line; on the rail at ", m_engageAlong * 100.0f, " cm out) (d3d9.vrMagReleaseAtEndClicks)"));

              return VrMagazineEvent::Inserted;
            }

            railEnd(!input.active ? (input.inactiveWhy ? input.inactiveWhy : "the magazine hand no longer free (reason not told)")
                                  : "the left trigger let go of before its place (it falls)", input);
            m_guidedSeat = false;
          }

          return drop(input);
        }

        float slide = along - m_alongStart;
        m_seat = std::max(slide, 0.0f);

        // 19/11 (guided): on the rail it follows the hand along the whole way in; off it only pulled back past the way's end or moved aside
        if (m_guidedSeat) {
          m_guideTravel = std::max(m_guideTravel, m_seat);

          if (m_seat > m_reach.depth + m_reach.approach + m_reach.slack || vrLength(across - m_acrossStart) > m_reach.leave) {
            railEnd(m_seat > m_reach.depth + m_reach.approach + m_reach.slack ? "pulled back out past the way in's end (still in the hand)"
                                                                              : "moved aside off the rail (still in the hand)", input);
            m_state      = VrMagazineState::InHand;
            m_canEnter   = false;
            m_guidedSeat = false;
            return VrMagazineEvent::Cleared;
          }

          if (slide <= 0.0f) {
            m_state      = VrMagazineState::InWeapon;
            m_guidedSeat = false;

            if (g_magGuideLogs++ < 60)
              Logger::info(str::format("VR: Mag insert: clicked in, pushed ", m_guideTravel * 100.0f, " cm along the well, ", vrLength(across) * 100.0f,
                " cm off its line (on the rail at ", m_engageAcross * 100.0f, " cm off, ", m_engageAlong * 100.0f, " cm out)"));

            return VrMagazineEvent::Inserted;
          }

          break;
        }

        if (m_seat >= m_reach.armed)
          m_canInsert = true;

        if (m_seat > m_reach.depth + m_reach.slack || vrLength(across - m_acrossStart) > m_reach.leave) {
          m_state    = VrMagazineState::InHand;
          m_canEnter = false;
          return VrMagazineEvent::Cleared;
        }

        if (m_canInsert && slide <= 0.0f) {
          m_state = VrMagazineState::InWeapon;
          return VrMagazineEvent::Inserted;
        }
      } break;

      case VrMagazineState::InHand:
        m_guide = 0.0f;

        if (!input.grip || !input.active) {
          VrMagazineEvent dropped = drop(input);

          // 06/12: a magazine let go of in the hand, never on the rail this time: how near the way in it came
          if (dropped == VrMagazineEvent::Dropped && g_magGuided && g_magEndLogs < 80) {
            g_magEndLogs++;
            Logger::info(str::format("VR: Mag insert: the magazine in the hand ", !input.active ? (input.inactiveWhy ? input.inactiveWhy : "no longer free (reason not told)")
              : "let go of", "; never on the rail since it was taken: the nearest it came to the well's way in ",
              m_handNearest < 1e8f ? str::format(m_handNearest * 100.0f, " cm") : std::string("- (no tracked frame)"), " (the rail takes it within ",
              GuideCommit * 100.0f, " cm, in front of the well, once it went ", (m_reach.capture + m_reach.rearm) * 100.0f, " cm away after coming out)"));
          }

          m_handNearest = 1e9f;
          return dropped;
        }

        m_handNearest = std::min(m_handNearest, toWay);

        if (toWay > m_reach.capture + m_reach.rearm)
          m_canEnter = true;

        // 19/11 (guided): within 7 cm of the way in, in front of the well, it leans onto the line; on it at 3 cm (no jump: where the hand is along)
        if (g_magGuided) {
          float end = m_reach.depth + m_reach.approach;
          bool ahead = along > -0.01f && along < end + 0.03f;

          if (m_canEnter && !input.closed && ahead && toWay < GuideOuter) {
            float t = std::clamp(1.0f - (toWay - GuideCommit) / (GuideOuter - GuideCommit), 0.0f, 1.0f);
            m_guide      = t * t * (3.0f - 2.0f * t);
            m_guideAlong = std::clamp(along, 0.0f, end);
          }

          if (m_canEnter && !input.closed && ahead && toWay <= GuideCommit) {
            seat(input, 0.0f);
            m_guidedSeat   = true;
            m_guideTravel  = 0.0f;
            m_engageAcross = vrLength(fromWell - input.axis * along);
            m_engageAlong  = std::max(along, 0.0f);
            m_canInsert    = true;
            m_guide        = 1.0f;
            m_handNearest  = 1e9f;
            railBegin(along, m_engageAcross);

            if (g_magGuideLogs++ < 60)
              Logger::info(str::format("VR: Mag insert: on the well's rail ", m_engageAlong * 100.0f, " cm out and ", m_engageAcross * 100.0f,
                " cm off its line (it leaned on from 7 cm); push it all the way to click it in"));

            return VrMagazineEvent::Engaged;
          }

          break;
        }

        // A magazine coming from beyond the mouth starts at the mouth
        if (m_canEnter && !input.closed && toWay <= m_reach.capture) {
          seat(input, std::max(along - m_reach.depth, 0.0f));
          m_canInsert = true;
          return VrMagazineEvent::Engaged;
        }
        break;

      case VrMagazineState::Out:
        return take(input, pressed, toWay);
    }

    return VrMagazineEvent::None;
  }


  // 07/11 (MODWVR, fnv-re/modwvr-exato-bolsa.md §9-10): the hand within 11.25 cm of the spare on the chest
  static bool atPouch(const VrMagazineInput& input, const VrMagazinePouch& back) {
    // 11/11: the magazine editor's place at the holster too
    if (atHolster(input))
      return true;

    if (input.hasPouch)
      // 14/11: the pouch's radius is resizable (vr_body_slots.h): the reach the take really has
      return vrLength(input.hand - input.pouch) < vrBodySlotReach(VrBodySlot::Pouch, VrSpareReach) * VrGameUnitsPerMetre;

    return vrIsAtMagazinePouch(input.head, input.hand, back);
  }


  VrMagazineEvent VrMagazineHand::take(const VrMagazineInput& input, bool pressed, float toWay) {
    bool forced = input.forceTake && input.grip;

    if (!input.active || (!forced && (!pressed || !atPouch(input, m_reach.pouch))))
      return VrMagazineEvent::None;

    if (!input.roundsHeld)
      return VrMagazineEvent::NoRounds;

    m_state    = VrMagazineState::InHand;
    m_canEnter = toWay > m_reach.capture + m_reach.rearm;
    return VrMagazineEvent::Taken;
  }


  VrMagazineEvent VrMagazineHand::drop(const VrMagazineInput& input) {
    m_state = VrMagazineState::Out;

    // 30/10: let go of behind the back, the magazine goes back in its pouch (07/11: MODWVR's, on the chest)
    if (input.active && atPouch(input, m_reach.pouch))
      return VrMagazineEvent::Stowed;

    return VrMagazineEvent::Dropped;
  }


  int32_t VrMagazineRounds::eject(int32_t clip, bool hasChamber) {
    m_chambered = hasChamber && clip > 0;
    m_partial   = std::max(clip - (m_chambered ? 1 : 0), 0);
    m_inHand    = true;
    return m_chambered ? 1 : 0;
  }


  void VrMagazineRounds::take() {
    m_partial = -1;
    m_inHand  = true;
  }


  int32_t VrMagazineRounds::stow() {
    int32_t kept = m_inHand ? std::max(m_partial, 0) : 0;
    m_partial = -1;
    m_inHand  = false;
    return kept;
  }


  int32_t VrMagazineRounds::drop(int32_t fullRounds) {
    int32_t lost = m_inHand ? (m_partial >= 0 ? m_partial : std::max(fullRounds, 0)) : 0;
    m_partial = -1;
    m_inHand  = false;
    return lost;
  }


  void VrMagazineRounds::insert(bool chambered) {
    m_chambered = chambered;
    m_inHand    = false;
  }


  int32_t VrMagazineRounds::loaded(int32_t filled, int32_t inventory) const {
    int32_t wanted = (m_partial >= 0 ? m_partial : filled) + (m_chambered ? 1 : 0);
    return std::clamp(wanted, 0, std::max(inventory, 0));
  }


  void VrMagazineRounds::reset() {
    m_partial   = -1;
    m_chambered = false;
    m_inHand    = false;
  }


  void VrMagazineHand::seat(const VrMagazineInput& input, float start) {
    VrVector3 fromWell = (input.held - input.well) * (1.0f / VrGameUnitsPerMetre);
    float along = vrDot(fromWell, input.axis);

    m_state       = VrMagazineState::Seating;
    m_alongStart  = start;
    m_acrossStart = fromWell - input.axis * along;
    m_seat        = std::max(along - start, 0.0f);
  }


  void VrMagazineHand::reset() {
    m_guide      = 0.0f;
    m_guidedSeat = false;
    m_state     = VrMagazineState::InWeapon;
    m_canInsert = false;
    m_canEnter  = false;
    m_seat      = 0.0f;
  }


  void VrMagazineHand::empty() {
    reset();
    m_state = VrMagazineState::Out;
  }


  VrRoundEvent VrRoundLoader::update(const VrRoundInput& input, const VrRoundLoopTiming& loop) {
    bool pressed = input.grip && !m_gripDown;
    m_gripDown = input.grip;

    float toPort = vrLength(input.round - input.port) / VrGameUnitsPerMetre;

    switch (m_state) {
      case VrRoundState::Empty:
        if (!input.active || !pressed || !vrIsAtMagazinePouch(input.head, input.hand, m_reach.pouch))
          return VrRoundEvent::None;

        if (!input.roundsHeld)
          return VrRoundEvent::NoRounds;

        m_state    = VrRoundState::Holding;
        m_canStart = toPort > m_reach.capture + m_reach.rearm;
        return VrRoundEvent::Taken;

      case VrRoundState::Holding:
        if (!input.grip || !input.active) {
          m_state = VrRoundState::Empty;
          return VrRoundEvent::Dropped;
        }

        if (toPort > m_reach.capture + m_reach.rearm)
          m_canStart = true;

        if (m_canStart && !input.closed && toPort <= m_reach.capture && loop.length > 0.0f) {
          m_state    = VrRoundState::Loading;
          m_placed   = false;
          m_time     = 0.0f;
          m_lastTime = 0.0f;
          return VrRoundEvent::Started;
        }
        break;

      case VrRoundState::Loading: {
        if (!input.grip || !input.active) {
          m_state = VrRoundState::Empty;
          return VrRoundEvent::Dropped;
        }

        if (input.closed || toPort > m_reach.leave) {
          stop(input);
          return VrRoundEvent::Stopped;
        }

        m_lastTime = m_time;
        m_time    += std::max(input.dt, 0.0f);

        // The next loop brings the next round
        if (m_time >= loop.length) {
          m_time   = std::fmod(m_time, loop.length);
          m_placed = false;
        }

        if (!m_placed && m_time >= loop.placed) {
          m_placed = true;
          return VrRoundEvent::Placed;
        }
      } break;
    }

    return VrRoundEvent::None;
  }


  void VrRoundLoader::refuse() {
    m_state    = VrRoundState::Holding;
    m_canStart = false;
  }


  void VrRoundLoader::reset() {
    m_state    = VrRoundState::Empty;
    m_canStart = false;
    m_placed   = false;
    m_time     = 0.0f;
    m_lastTime = 0.0f;
  }


  void VrRoundLoader::stop(const VrRoundInput& input) {
    m_state    = VrRoundState::Holding;
    m_canStart = vrLength(input.round - input.port) / VrGameUnitsPerMetre > m_reach.capture + m_reach.rearm;
  }


  float VrMagazineHand::ejectDistance(const VrMagazineInput& input) const {
    constexpr float M = VrGameUnitsPerMetre;
    // 29/10: past a usual magazine's size (15 cm round its centre), the hand that much further from its centre
    constexpr float UsualRadius = 0.15f;
    float larger = std::max(input.wellRadius - UsualRadius, 0.0f);
    return std::max(vrDistanceToSegment(input.hand, input.well, input.axis, m_reach.below * M) / M - larger, 0.0f);
  }


  // 08/11 (user: MODWVR's way of working the slide, "pulled with the fingers, more faithful"; fnv-re/modwvr-exato-ferrolho.md
  // §3-§4): taken by the trigger of the hand without the weapon (a lever by its grip too), at the part's rear end; the
  // hand's move along the part's way pulls it, from where it was taken, up to 10 % past its travel, no smoothing, no
  // letting go by moving aside; past 60 % of the travel (at least 0.5 u) the round is chambered while still held, again
  // only once back under 40 % (at least 0.3 u); let go of, it springs home over its whole travel in 70 ms
  VrRackEvent VrRackHand::update(const VrRackInput& input) {
    constexpr float U = VrGameUnitsPerMetre;
    constexpr float PastTravel = 1.1f, BackShare = 0.6f, FrontShare = 0.4f, SpringTime = 0.07f;
    const float backMin = 0.5f / U, frontMin = 0.3f / U, lockedPull = 0.4f / U;

    bool button  = input.grip || (input.lever && input.leverGrip);
    bool pressed = button && !m_gripDown;
    m_gripDown = button;

    float travel = std::max(input.travel, 1e-4f);
    float rest   = std::clamp(input.rest, 0.0f, travel);
    float dt     = std::clamp(input.dt, 0.0f, 0.1f);
    float along  = vrDot((input.hand - input.rack) * (1.0f / U), input.axis);
    float back   = std::max(BackShare * travel, backMin);
    float front  = std::max(FrontShare * travel, frontMin);

    if (!m_held) {
      // Springing home (to where it rests: locked back, jammed part of the way)
      if (m_shown > rest) {
        m_shown = std::max(rest, m_shown - travel / SpringTime * dt);

        if (m_springing && m_shown <= rest + 1e-5f) {
          m_springing = false;
          return VrRackEvent::Snapped;
        }
      } else {
        m_shown     = rest;
        m_springing = false;
      }

      if (!input.active || !pressed || input.blocked || !grabbable(input))
        return VrRackEvent::None;

      // Taken where it is: locked back, all the way back (a little further back chambers then)
      m_held       = true;
      m_pullStart  = std::max(rest, std::min(m_shown, travel));
      m_pull       = m_pullStart;
      m_alongStart = along;
      m_lockedGrab = m_pullStart >= back;
      m_armed      = true;
      m_springing  = false;
      m_shown      = m_pull;
      return VrRackEvent::Grabbed;
    }

    if (!button || !input.active) {
      m_held      = false;
      m_shown     = m_pull;
      m_springing = m_shown > rest + 1e-5f;
      m_armed     = false;
      m_lockedGrab = false;
      m_pull      = 0.0f;
      return VrRackEvent::Released;
    }

    m_pull  = std::clamp(m_pullStart + along - m_alongStart, 0.0f, PastTravel * travel);
    m_shown = m_pull;

    float serve = m_lockedGrab ? std::min(m_pullStart + lockedPull, PastTravel * travel) : back;

    if (m_armed && m_pull >= serve) {
      m_armed      = false;
      m_lockedGrab = false;
      return VrRackEvent::Racked;
    }

    if (!m_armed && m_pull < front)
      m_armed = true;

    return VrRackEvent::None;
  }


  void VrRackHand::reset() {
    m_held       = false;
    m_full       = false;
    m_pull       = 0.0f;
    m_shown      = 0.0f;
    m_armed      = false;
    m_lockedGrab = false;
    m_springing  = false;
  }


  // 08/11 (MODWVR's §3.2): a sphere round the part's rear end (its middle + 0.9 of its radius along the pull), at most
  // 11.5 cm (13.2 for a lever), less for a small part (half its radius + 8.5 cm); the old way along its travel kept too
  float VrRackHand::rearDistance(const VrRackInput& input) const {
    constexpr float M = VrGameUnitsPerMetre;
    VrVector3 rear = input.rack + input.axis * (0.9f * input.radius * M);
    return vrLength(input.hand - rear) / M;
  }


  float VrRackHand::rearReach(const VrRackInput& input) const {
    if (input.lever)
      return 0.115f * 1.15f;

    return input.radius > 0.01f ? std::min(0.115f, 0.5f * input.radius + 0.085f) : 0.115f;
  }


  bool VrRackHand::grabbable(const VrRackInput& input) const {
    float segment = vrDistanceToSegment(input.hand, input.rack, input.axis, (input.travel + input.behind) * VrGameUnitsPerMetre)
      / VrGameUnitsPerMetre;
    return segment <= m_reach.grab || rearDistance(input) <= rearReach(input);
  }


  float VrRackHand::grabDistance(const VrRackInput& input) const {
    constexpr float M = VrGameUnitsPerMetre;
    float segment = vrDistanceToSegment(input.hand, input.rack, input.axis, (input.travel + input.behind) * M) / M;
    // the rear sphere counted as near as the segment's reach is
    float rear = rearDistance(input) * (m_reach.grab / std::max(rearReach(input), 1e-3f));
    return std::min(segment, rear);
  }


  VrBreakEvent VrBreakHand::update(const VrBreakInput& input) {
    bool pressed = input.grip && !m_gripDown;
    m_gripDown = input.grip;

    if (!input.active || !pressed || input.blocked || workDistance(input) > m_reach.reach)
      return VrBreakEvent::None;

    m_open = !m_open;
    return m_open ? VrBreakEvent::Opened : VrBreakEvent::Closed;
  }


  void VrBreakHand::reset() {
    m_open = false;
  }


  float VrBreakHand::workDistance(const VrBreakInput& input) const {
    constexpr float M = VrGameUnitsPerMetre;
    return vrDistanceToSegment(input.hand, input.breech, input.barrel, m_reach.length * M) / M;
  }


  VrLockEvent VrLockHand::update(const VrLockInput& input) {
    bool pressed = input.grip && !m_gripDown;
    m_gripDown = input.grip;

    if (!m_held) {
      if (!input.active || !pressed || input.blocked || grabDistance(input) > m_reach.grab)
        return VrLockEvent::None;

      m_held = true;
      return VrLockEvent::Grabbed;
    }

    // Let go of, it stays as it is, open or shut
    if (!input.grip || !input.active) {
      m_held = false;
      m_turn = m_open ? 1.0f : 0.0f;
      return VrLockEvent::None;
    }

    // The hand about the axis, from the lock shut towards open
    VrVector3 offset = input.hand - input.pivot;
    VrVector3 shut   = input.arm - input.axis * vrDot(input.arm, input.axis);
    float shutLength = vrLength(shut);

    if (shutLength <= 0.0f || input.angle <= 0.0f)
      return VrLockEvent::None;

    shut = shut * (1.0f / shutLength);
    VrVector3 side = cross(input.axis, shut);

    float angle = std::atan2(vrDot(offset, side), vrDot(offset, shut));
    m_turn = std::clamp(angle / input.angle, 0.0f, 1.0f);

    if (!m_open && m_turn >= m_reach.open) {
      m_open = true;
      return VrLockEvent::Opened;
    }

    if (m_open && m_turn <= m_reach.shut) {
      m_open = false;
      return VrLockEvent::Shut;
    }

    return VrLockEvent::None;
  }


  void VrLockHand::reset() {
    m_held = false;
    m_open = false;
    m_turn = 0.0f;
  }


  float VrLockHand::grabDistance(const VrLockInput& input) const {
    constexpr float M = VrGameUnitsPerMetre;
    float length = vrLength(input.arm);

    if (length <= 0.0f)
      return FLT_MAX;

    // Along the lock as it is turned now
    VrQuaternion turn = vrQuaternionFromAxisAngle(input.axis, m_turn * input.angle);
    VrVector3 arm = vrGameRotationFromQuaternion(turn) * input.arm;
    return vrDistanceToSegment(input.hand, input.pivot, arm * (1.0f / length), 2.0f * length) / M;
  }


  float vrTurnRate(
    const VrGameCameraPose&     from,
    const VrGameCameraPose&     to,
    const VrVector3&            axis,
          float                 dt) {
    if (dt <= 0.0f)
      return 0.0f;

    // Each axis of a frame turned by an angle about a unit axis, crossed
    // with where it was, adds up to twice the sine of the angle along it
    VrVector3 turn = cross(from.forward, to.forward) + cross(from.up, to.up) + cross(from.right, to.right);
    float s = std::clamp(0.5f * vrLength(turn), 0.0f, 1.0f);

    if (s <= 0.0f)
      return 0.0f;

    float angle = std::asin(s);
    return angle * vrDot(turn, axis) / (2.0f * s * dt);
  }


  VrBreakEvent VrFlickHand::update(const VrFlickInput& input) {
    float last = m_lastRoll;
    m_lastRoll = input.active ? input.roll : 0.0f;
    m_wait     = std::max(m_wait - input.dt, 0.0f);

    if (!input.active || input.blocked || m_wait > 0.0f)
      return VrBreakEvent::None;

    // The slower of the two frames, if they turn the same way
    float roll = last * m_lastRoll > 0.0f
      ? (m_lastRoll > 0.0f ? std::min(last, m_lastRoll) : std::max(last, m_lastRoll))
      : 0.0f;

    bool opens  = !m_open && roll >=  m_reach.rate;
    bool closes =  m_open && roll <= -m_reach.rate;

    if (!opens && !closes)
      return VrBreakEvent::None;

    m_open = opens;
    m_wait = m_reach.rest;
    return m_open ? VrBreakEvent::Opened : VrBreakEvent::Closed;
  }


  void VrFlickHand::reset() {
    m_open     = false;
    m_lastRoll = 0.0f;
    m_wait     = 0.0f;
  }


  bool vrFindMagazineTiming(
    const VrMagazineSample*     samples,
          size_t                count,
          VrMagazineTiming&     timing) {
    // Out of its place by more than this, the magazine has moved
    constexpr float Moved = 0.01f;
    // The new magazine is held this far out of its place before it goes in
    constexpr float Held  = 0.04f;
    // 23/11 (d3d9.vrReloadAxisCheck): back in its place from this far in one sample (1/60 s, 18 m/s): not carried in, it reappears
    // (metres; the vanilla 2hareloadd.kf's cell snaps in from 13 cm, the FAMAS family's magazine from 4.87 m)
    constexpr float Teleport = 0.30f;

    size_t first = count;
    size_t last  = count;
    float  far   = 0.0f;

    for (size_t i = 0; i < count; i++) {
      float distance = vrLength(samples[i].offset);

      if (distance > Moved) {
        if (first == count)
          first = i;

        last = i;
        far  = std::max(far, distance);
      }
    }

    // The magazine must leave and come back before the animation ends
    if (first == count || last + 1 >= count)
      return false;

    float reach = std::min(Held, far * 0.75f);
    size_t grip = last;

    while (grip > first && vrLength(samples[grip].offset) < reach)
      grip -= 1;

    // 23/11 (Another Millenia's 2haReloadS.kf; the log: the Bulldog's magazine along 0, 0.99, 0.13 = UP, the FAMAS family's 0.04, -0.56,
    // 0.82 = sideways; MODWVR rewrote that track "straight down"): d3d9.vrReloadAxisCheck
    bool noAxis = false;

    if (g_reloadAxisCheck) {
      // (1) A magazine pushed past its place as it seats (the Bulldog's '##SRClip2' comes up from below, goes 6 cm above its place and
      //     settles) is "held" on the wrong side: the way in is where it was before it crossed its place (on the other side, at least
      //     as far out, the magazine near its place in between), after it was farthest out
      size_t farthest = first;

      for (size_t i = first; i <= last; i++) {
        if (vrLength(samples[i].offset) > vrLength(samples[farthest].offset))
          farthest = i;
      }

      const VrVector3 seen = samples[grip].offset;
      float nearest = vrLength(seen);

      for (size_t i = grip; i > farthest; i--) {
        nearest = std::min(nearest, vrLength(samples[i].offset));
        const VrVector3& before = samples[i - 1].offset;

        if (vrLength(before) >= reach && vrDot(before, seen) < 0.0f && nearest < reach) {
          Logger::info(str::format("VR: Reload animation: the magazine goes ", vrLength(seen) * 100.0f, " cm past its place at ",
            samples[grip].time, " s as it seats: its way in taken at ", samples[i - 1].time, " s, from the other side (d3d9.vrReloadAxisCheck)"));
          grip = i - 1;
          break;
        }
      }

      // (2) A magazine that comes back to its place in one step (the FAMAS family's '##SRClip' falls away and is in its place again
      //     from 4.7 m off: another magazine is put in): its way in is not animated, none is given (the caller's own, away from the
      //     weapon's middle, as for a weapon without a reload animation)
      float jump = vrLength(samples[last + 1].offset - samples[last].offset);

      if (jump > Teleport) {
        noAxis = true;
        Logger::info(str::format("VR: Reload animation: the magazine is back in its place from ", jump * 100.0f, " cm off in one step at ",
          samples[last + 1].time, " s: its way in is not animated, the weapon's own is used (d3d9.vrReloadAxisCheck)"));
      }
    }

    float length = vrLength(samples[grip].offset);

    timing.out  = samples[first].time;
    timing.in   = samples[last + 1].time;
    timing.grip = samples[grip].time;
    timing.axis = noAxis ? VrVector3() : samples[grip].offset * (1.0f / length);
    return true;
  }


  bool vrFindRoundTiming(
    const VrMagazineSample*     samples,
          size_t                count,
          VrMagazineTiming&     timing,
          size_t&               place) {
    // Within this of its place the round is still, for this long
    constexpr float Still     = 0.003f;
    constexpr float StillTime = 0.1f;
    // It must have come from this far
    constexpr float Moved     = 0.03f;
    // It is held this far out of its place before it goes in
    constexpr float Held      = 0.04f;

    for (size_t i = 1; i < count; i++) {
      const VrVector3& at = samples[i].offset;

      // Still from here on for long enough
      size_t end = i;

      while (end + 1 < count && vrLength(samples[end + 1].offset - at) <= Still)
        end += 1;

      if (samples[end].time - samples[i].time < StillTime)
        continue;

      float far = 0.0f;

      for (size_t j = 0; j < i; j++)
        far = std::max(far, vrLength(samples[j].offset - at));

      if (far < Moved)
        continue;

      float reach = std::min(Held, far * 0.75f);
      size_t grip = i - 1;

      while (grip > 0 && vrLength(samples[grip].offset - at) < reach)
        grip -= 1;

      VrVector3 from = samples[grip].offset - at;

      timing.out  = samples[0].time;
      timing.in   = samples[i].time;
      timing.grip = samples[grip].time;
      timing.axis = from * (1.0f / vrLength(from));
      place = i;
      return true;
    }

    return false;
  }


  size_t vrFindMagazineHold(
    const VrGameTransform*      inHand,
          size_t                count) {
    // Moving with the hand, between two samples: metres and radians (2 degrees)
    constexpr float MaxStep = 0.003f;
    constexpr float MaxTurn = 0.035f;

    auto carried = [inHand] (size_t a, size_t b) {
      return vrLength(inHand[b].translate - inHand[a].translate) <= MaxStep
          && vrRotationAngle(inHand[a].rotate, inHand[b].rotate) <= MaxTurn;
    };

    size_t best = count;

    for (size_t i = 1; i + 1 < count; i++) {
      if (!carried(i - 1, i) || !carried(i, i + 1))
        continue;

      if (best == count || vrLength(inHand[i].translate) < vrLength(inHand[best].translate))
        best = i;
    }

    return best;
  }


  bool vrFindRackMotion(
    const VrMagazineSample*     samples,
          size_t                count,
          VrRackMotion&         motion) {
    // Pulled back by more than this, the part racks the weapon
    constexpr float Moved = 0.01f;
    // Within this of its place, the part is home
    constexpr float Home  = 0.003f;

    size_t back = count;
    float  far  = Moved;

    for (size_t i = 0; i < count; i++) {
      float distance = vrLength(samples[i].offset);

      if (distance > far) {
        back = i;
        far  = distance;
      }
    }

    if (back == count)
      return false;

    size_t start = back;

    while (start > 0 && vrLength(samples[start - 1].offset) > Home)
      start -= 1;

    size_t home = back;

    while (home + 1 < count && vrLength(samples[home].offset) > Home)
      home += 1;

    motion.start  = start;
    motion.back   = back;
    motion.home   = home;
    motion.axis   = samples[back].offset * (1.0f / far);
    motion.travel = far;
    return true;
  }


  int32_t vrFindNearestSound(
    const float*                times,
          size_t                count,
          float                 time,
          float                 window,
          int32_t               exclude) {
    return vrFindSoundDuring(times, count, time, time, window, exclude);
  }


  int32_t vrFindSoundDuring(
    const float*                times,
          size_t                count,
          float                 from,
          float                 to,
          float                 window,
          int32_t               exclude) {
    int32_t nearest = -1;
    float   best    = window;

    for (size_t i = 0; i < count; i++) {
      float distance = std::max({ from - times[i], times[i] - to, 0.0f });

      if (int32_t(i) != exclude && distance <= best) {
        nearest = int32_t(i);
        best    = distance;
      }
    }

    return nearest;
  }


  VrReloadParts vrPartsToWork(const VrReloadSituation& situation) {
    VrReloadParts parts;

    // The hand is busy with what it reloads the weapon with
    bool handBusy = situation.magazine == VrMagazineState::InHand
                 || situation.magazine == VrMagazineState::Seating;
    bool empty    = situation.clip <= 0;

    switch (situation.kind) {
      case VrReloadKind::Magazine: {
        if (situation.magazine != VrMagazineState::InWeapon)
          break;

        parts.rack = situation.hasRack && (situation.jammed || situation.pendingFill);

        // A lock is opened to take the magazine out, and shut over a
        // loaded one
        bool takeOut = !parts.rack && (empty || (situation.jammed && !situation.hasRack));
        bool locked  = situation.hasLock && !situation.lockOpen;

        parts.magazine = takeOut && !locked;
        parts.lock     = situation.hasLock && !parts.rack && (takeOut ? locked : situation.lockOpen);
      } break;

      case VrReloadKind::Rounds: {
        bool holding = situation.rounds != VrRoundState::Empty;

        parts.port = holding && !situation.full;
        parts.rack = !holding && situation.hasRack
          && (situation.jammed || (situation.unchambered && !empty));
      } break;

      case VrReloadKind::BreakAction:
        parts.hinge = situation.actionOpen
          ? situation.magazine == VrMagazineState::InWeapon && !empty
          : !handBusy && (empty || situation.jammed);
        break;

      case VrReloadKind::Cylinder:
      case VrReloadKind::None:
        break;
    }

    return parts;
  }

}
