#include <functional>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_stats.h"   // 06/12 round 12 (perf-0512)
#include "vr_crash_log.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_melee.h"
#include "vr_npc_touch.h"
#include "vr_hold_defaults.h"
#include "vr_melee_swing.h"
#include "vr_climb.h"
#include "vr_creature_ride.h"
#include "vr_drivables.h"
#include "vr_nvse.h"
#include "vr_nvcoop_bridge.h"
#include "vr_wounds.h"
#include "vr_bleeding.h"
#include "vr_weapon_aim.h"
#include "vr_net.h"

namespace dxvk {

  namespace {

    using Get3DFn        = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);
    using IsActorFn      = uint32_t (__fastcall*)(uintptr_t reference, void* unused);
    using IsDeadFn       = uint32_t (__fastcall*)(uintptr_t actor, void* unused, uint32_t unknown);

    constexpr uint32_t MaxProcessActors = 4096;
    constexpr uint32_t MaxTouched       = 8;
    constexpr uint32_t SkeletonDepth    = 32;

    // Actors this closeBy a hand are looked at (m)
    constexpr float Near = 1.6f;
    // 28/10 (crash in Havok with BT by the player): only people: the head this high above the feet (m), else he is
    // lying (knocked down, his ragdoll the game's) or not a person (BT, the big creatures)
    // 28/10 (a crouching ghoul's head is 0.7 m high: held, he was let go): lower, and lower still for one held
    constexpr float HeadLowest     = 0.5f;
    constexpr float HeadLowestHeld = 0.3f;
    constexpr float HeadHighest = 2.6f;

    // The bones, parents first (they are turned in this order, each one's children with it), and how far each one
    // may be turned from the game's pose (radians)
    enum Bone : uint32_t {
      Spine, Spine1, Spine2, Neck, Head,
      // 02/11 (user: move their arms without twisting, the shoulders and the spine with them): the collarbones
      LClavicle, RClavicle,
      LUpperArm, LForearm, LHand, RUpperArm, RForearm, RHand,
      LThigh, LCalf, LFoot, RThigh, RCalf, RFoot,
      BoneCount, NoBone = BoneCount,
    };

    constexpr const char* BoneNames[BoneCount] = {
      "Bip01 Spine", "Bip01 Spine1", "Bip01 Spine2", "Bip01 Neck1", "Bip01 Head",
      "Bip01 L Clavicle", "Bip01 R Clavicle",
      "Bip01 L UpperArm", "Bip01 L Forearm", "Bip01 L Hand", "Bip01 R UpperArm", "Bip01 R Forearm", "Bip01 R Hand",
      "Bip01 L Thigh", "Bip01 L Calf", "Bip01 L Foot", "Bip01 R Thigh", "Bip01 R Calf", "Bip01 R Foot",
    };

    constexpr float MaxTurn[BoneCount] = {
      0.30f, 0.35f, 0.35f, 0.85f, 0.70f,
      0.35f, 0.35f,
      1.60f, 1.80f, 0.80f, 1.60f, 1.80f, 0.80f,
      0.90f, 1.20f, 0.50f, 0.90f, 1.20f, 0.50f,
    };

    // The parts a hand touches: a segment from one bone's joint to another's (or by `beyond` of that, the other way,
    // for the head, the hands and the feet), its radius (m), the bone turned when it is pushed, and those turned
    // towards the hand holding it (the nearest to it first)
    struct Part {
      Bone        from;
      Bone        to;
      float       beyond;
      float       radius;
      Bone        pushed;
      Bone        chain[3];
      const char* name;
    };

    constexpr Part Parts[] = {
      { Spine,     Spine2,    0.0f, 0.12f, Spine,     { Spine1,    Spine,     NoBone }, "belly" },
      { Spine2,    Neck,      0.0f, 0.12f, Spine1,    { Spine2,    Spine1,    NoBone }, "chest" },
      { Neck,      Head,      0.0f, 0.055f, Neck,      { Neck,      Spine2,    NoBone }, "neck" },
      { Head,      Neck,     -1.6f, 0.09f, Neck,      { Neck,      Spine2,    NoBone }, "head" },
      { LUpperArm, LForearm,  0.0f, 0.045f, LUpperArm, { LUpperArm, NoBone,    NoBone }, "left arm" },
      { LForearm,  LHand,     0.0f, 0.038f, LUpperArm, { LForearm,  LUpperArm, NoBone }, "left forearm" },
      { LHand,     LForearm, -0.45f, 0.035f, LForearm,  { LForearm,  LUpperArm, NoBone }, "left hand" },
      { RUpperArm, RForearm,  0.0f, 0.045f, RUpperArm, { RUpperArm, NoBone,    NoBone }, "right arm" },
      { RForearm,  RHand,     0.0f, 0.038f, RUpperArm, { RForearm,  RUpperArm, NoBone }, "right forearm" },
      { RHand,     RForearm, -0.45f, 0.035f, RForearm,  { RForearm,  RUpperArm, NoBone }, "right hand" },
      { LThigh,    LCalf,     0.0f, 0.07f, LThigh,    { LThigh,    NoBone,    NoBone }, "left thigh" },
      { LCalf,     LFoot,     0.0f, 0.05f, LThigh,    { LCalf,     LThigh,    NoBone }, "left leg" },
      { LFoot,     LCalf,    -0.35f, 0.045f, LCalf,     { LCalf,     LThigh,    NoBone }, "left foot" },
      { RThigh,    RCalf,     0.0f, 0.07f, RThigh,    { RThigh,    NoBone,    NoBone }, "right thigh" },
      { RCalf,     RFoot,     0.0f, 0.05f, RThigh,    { RCalf,     RThigh,    NoBone }, "right leg" },
      { RFoot,     RCalf,    -0.35f, 0.045f, RCalf,     { RCalf,     RThigh,    NoBone }, "right foot" },
    };
    constexpr uint32_t PartCount = sizeof(Parts) / sizeof(Parts[0]);
    constexpr uint32_t NoPart = PartCount;

    // 27/10 (user: the hand still goes through): the hand is the palm to the fingers' ends, this thick (m)
    // 28/10 (user: the hand stops short of the head, it must touch it): the parts' radii a person's, the hand this
    // thick about its palm-to-fingers line (the controller's grip at its middle)
    constexpr float HandRadius = 0.015f;
    // 28/10: a hand stops this far short of an actor's collision (m)
    constexpr float HandSkin   = 0.005f;
    // 28/10: the hands' rays start this far behind where they were shown (m)
    constexpr float HandBackOff = 0.03f;
    VrVector3 g_shown[2][2] = { };
    bool      g_shownValid[2] = { };
    // 28/10 (user: the touch too strong, the NPCs twist): a push turns the bone this share of the way the hand went
    // in, at most this share of its turn
    // 28/10 (user: the hand stays away): off, the touched part turned away from the hand stopped on his collision
    constexpr float YieldGain  = 0.0f;
    constexpr float YieldShare = 0.3f;
    // Pushed in, the bone follows at once; out (or let go), it springs back this quickly (s)
    constexpr float SpringBack = 0.15f;
    // The grip takes a part this much farther out than it is touched (m)
    // 31/10 (user: taking them is hard, those running above all; the log: grips closed 8 to 20 cm off his skin took
    // nothing): Blade & Sorcery's hand takes what is near it, the hand drawn onto the skin
    constexpr float GripSlack  = 0.18f;
    // A hand coming in faster than this (m/s) shoves him away, harder up to that speed; again after this (s); his
    // body is then left to the game (on the ground) this long (s). As fast, a hand goes into him (a blow).
    constexpr float ShoveSpeed = 2.8f;
    constexpr float ShoveHard  = 5.5f;
    constexpr float ShoveAgain = 1.2f;
    constexpr float ShovenRest = 6.0f;
    // 27/10 (crashes in Havok while one was held and moved by SetPos): held, he is not moved, only his bones turn to
    // the hand; he is let go with the hand this far from where it holds him (m)
    // 28/10: he no longer comes with the hand (0.8 stretched the arm); held still now, this only a safety: the grip
    // opened lets go
    // 28/10 (user: one sitting pulled, the arm stretched): let go this far off (m)
    // 31/10 (user: held, he must never leave the hand, pulled as in Blade & Sorcery; the log: let go at 0.6 m, him
    // pulled at 2.6 m/s and going away faster): only the grip opened lets go, or him this far off
    constexpr float LetGo          = 1.5f;
    // 28/10: the hand shown on a held NPC at most this far from the controller (m); his restraint given again this
    // often (s): his combat packages took him off again
    // 28/10 (user: pulling, the hand does not stay on him): the hand shown on the point held this far off
    // 31/10: with the wider grip (GripSlack), the hand drawn onto him from that far
    // 02/11 (user: the hand must not come off him): 35 cm (was 22)
    constexpr float HeldHandMost   = 0.35f;
    // 28/10: the grip closed takes a part the hand comes onto within this of closing (s)
    // 31/10 (user: one running is hard to take): the grip closed a little before reaching him takes him
    constexpr float GripReach      = 1.2f;
    // 28/10: held, a hand lets go once its grip has been open this long, or its controller without tracking (s)
    constexpr float GripOpenFor    = 0.12f;
    constexpr float TrackLostFor   = 0.5f;
    // 28/10 (user: pulled by the arm, it twists): the held point goes at most this far towards the hand (m)
    constexpr float HeldReach      = 0.25f;
    // 31/10 (user: pulling one walking, his neck stretched): his body's parts (belly, chest, neck, head) bend only this
    // far towards the hand (m), the rest of the way his whole body is pulled (his limbs as before)
    constexpr float HeldReachBody  = 0.08f;
    // 28/10: the capsules a touching hand stops on, this much fatter (m)
    constexpr float TouchSkin      = 0.01f;
    constexpr float RestrainAgain  = 0.5f;
    // 28/10: held, his part follows the hand this share a frame, at most this far, at most this share of its turn
    // 28/10: the hand shown on a held part follows it this slowly (s); the part held follows the hand fully after
    // this (s); the parts from this one on are the limbs; a hand coming in faster than this (m/s) kicks the part it
    // hits away by this much a m/s, at most this share of its turn
    constexpr float HeldHandEase  = 0.08f;
    constexpr float HeldBlendIn   = 0.2f;
    constexpr uint32_t FirstLimbPart = 4;
    // 28/10 (the log: hands put on the face kicked the neck 24 degrees, the parts trembled): faster, less
    // 07/11 (user: "the logic of touching the NPCs, MODWVR's"): its touch swing (vr_npc_jiggle.cpp) replaces the slaps,
    // the blows' turns and the hand stopped on the skin here
    // 10/11 (user: "it mixed MODWVR's logic with mine: his face turns before the hand gets there, the physical hand no
    // longer hits them"): off, the player's own touch again (the slaps, the blows' turns, the hand stopped on the skin)
    bool g_modwvrTouch = false;

    constexpr float SlapSpeed     = 2.5f;
    constexpr float SlapMost      = 0.26f;
    // 28/10: a blow's turn given over this (s)
    constexpr float KickIn        = 0.04f;
    constexpr float SlapGain      = 0.12f;
    constexpr float SlapShare     = 0.6f;

    // 27/10 (user: the same for the melee weapons, as ImmersiveWeaponPenetrationVR and PhysicalCollisionVR):
    // - 27/10 (user: the blade must go into him, its point inside): it is never stopped on him;
    // - pushed in point first (its tip going along it at least this fast, m/s, mostly along it) it stays in, at most
    //   this share of its length, sliding in and out behind the hand this slowly (s, the resistance);
    // - in, with the hand this far from it (m) it slides out; pulled out (the tip back at the wound) it is free;
    // - in, he bleeds this much health a second.
    constexpr float StabSpeed    = 0.12f;
    constexpr float StabAlong    = 0.5f;
    // 27/10 (user: held, the NPC trembles): the held bones go this share of the way to the hand each frame, at most
    // this far (radians)
    // 28/10 (user: the NPCs tremble, the bones moved too much): slower still
    constexpr float HoldShare    = 0.2f;
    constexpr float HoldStepMost = 0.06f;
    // A push followed this quickly (s), not at once (the hand going a little in and out made them tremble)
    constexpr float YieldIn      = 0.08f;
    constexpr float MaxInsert    = 0.75f;
    constexpr float SlideResist  = 0.10f;
    constexpr float MaxStretch   = 0.12f;  // 28/10 (user: the knife pulls the arm back): was 0.40; aside of its line
    constexpr float MaxStretchAll = 0.35f;
    constexpr float BleedEvery   = 1.0f;  // s, 3 health each time

    bool g_enabled = true;

    struct Touched {
      uintptr_t actor = 0;
      VrVector3 turn[BoneCount] = { };   // each bone's turn from the game's pose (axis times angle, in the world)
      bool      inside[2] = { };
      float     shoveWait = 0.0f;
      float     rest      = 0.0f;
      float     unseen    = 0.0f;
      VrVector3 pull      = { };   // 28/10: the speed he is pulled at (m/s, across), smoothed
      VrVector3 kick[BoneCount] = { };   // 28/10: what is left of a blow's turn to give each bone
      VrVector3 spin[BoneCount] = { };   // 30/10: each bone's swing (its turn's speed, radians a second)
      VrVector3 pole[PartCount] = { };   // 28/10: each held limb's bending side, kept (a straight limb has none)
      VrVector3 hinge[PartCount] = { };  // 02/11: each held limb's elbow (knee) axis, in its upper bone's axes
      // 02/11 (user, Hard Bullet: move each real part, its muscles): each bone's muscle, as PuppetMaster's (1 holds
      // the game's pose firmly, low lets it swing and droop); lowered by blows and by a hand holding it, it comes back
      float     muscle[BoneCount] = { };
      bool      muscleSet = false;
      bool      muscleLogged = false;
      bool      hasHinge[PartCount] = { };
      VrVector3 wrungFrom = { };         // 28/10: both hands on his head, their line then, in his head's axes
      VrVector3 wrungAxes[3] = { };      // 28/10: both hands on a part, their frame then, in the part's axes
      bool      hasWrungFrom = false;
      float     pullFor   = 0.0f;  // 28/10: how long he has been pulled since the last log (s)
      VrVector3 pullFrom  = { };   // 28/10: where he was then
    };

    Touched g_touched[MaxTouched];

    // 02/11: the time the touch has run (s)
    float g_touchClock = 0.0f;

    // 02/11 (Hard Bullet's PuppetMaster: collisionResistance, regainPinSpeed, GrabPuppetMuscleRelaxer): a blow's turn
    // (rad) that takes a muscle's whole strength; the strength coming back a second; the least left; a held part's
    // muscles and those next to it relaxed to these
    constexpr float MuscleResistance = 0.8f;
    constexpr float MuscleRegain     = 0.6f;
    constexpr float MuscleFloor      = 0.1f;
    constexpr float MuscleHeld       = 0.15f;
    constexpr float MuscleNearHeld   = 0.55f;

    void musclesReady(Touched& t) {
      if (t.muscleSet)
        return;

      for (float& m : t.muscle)
        m = 1.0f;

      t.muscleSet = true;
    }

    void muscleHit(Touched& t, uint32_t b, float angle) {
      if (b >= BoneCount)
        return;

      musclesReady(t);
      t.muscle[b] = std::max(MuscleFloor, t.muscle[b] - angle / MuscleResistance);
    }

    struct Hand {
      float     heldFor    = 0.0f;     // 02/11: how long it has held him (s)
      float     releasedAt = -100.0f;  // 02/11: g_touchClock when it let go
      VrVector3 velWas  = { };   // 02/11: its speed against the player's on the frame before (m/s)
      bool      hasVel  = false;
      bool      had     = false;
      VrVector3 last    = { };
      bool      gripWas = false;
      uintptr_t held    = 0;
      uint32_t  part    = NoPart;
      VrVector3 point   = { };   // where it took the part, in that part's bone's axes
      VrVector3 shown   = { };   // 28/10: the shown hand's shift onto it, smoothed
      // 04/11 (user: held, he trembles with a fake trail): the hand's way out of his skin, smoothed apart from the
      // shift (put into it, the shift's easing took it back each frame: in and out, a tremble)
      VrVector3 pushShown = { };
      VrVector3 velSmooth = { };  // 04/11: its speed against the player's, smoothed (m/s)
      float     boost     = 0.0f; // 04/11: how far a shaking hand lets the part held follow it, smoothed
      // 04/11: how steady he is held, logged each second: the largest jumps a frame (cm) of the hand shown, of the
      // place held against his own place, and the largest acceleration felt
      VrVector3 steadyShownWas = { }, steadyPointWas = { };
      bool      steadyHas = false;
      float     steadyFor = 0.0f, steadyShown = 0.0f, steadyPoint = 0.0f, steadyShake = 0.0f;
      bool      hasShown = false;
      float     weight  = 0.0f;   // 28/10: how far the held part follows the hand yet (0 to 1)
      float     open    = 0.0f;   // 28/10: held, how long its grip has been open (s)
      float     gripFor = 10.0f;  // 28/10: how long its grip has been closed holding nothing (s)
      bool      pressLogged = false;
      float     lost    = 0.0f;   // 28/10: held, how long its controller has been without tracking (s)
      VrVector3 lastFingers = { };
      bool      loggedLost  = false;
      // 30/10: how far its palm is turned onto the skin yet (0 to 1), and whether its first turn was logged
      float     palmShare = 0.0f;
      bool      palmLogged = false;
      // 30/10: his heading off the way to the player when taken (radians: 0 facing the player, pi his back)
      float     faceOff = 0.0f;
      // 30/10: how long it has held his head or neck from behind (s)
      float     chokeFor = 0.0f;
    };

    Hand g_hands[2];

    // 31/10 (user: the hand's place on each part held adjusted by hand, kept; then: the head adjusted from the front,
    // from the side it should be its own, the whole body held anywhere, smooth around it): per part, the places
    // adjusted, each where the hand took him (the automatic point, the part's bone's axes, game units), how far the
    // player moved it from there and the fingers' curls (below nought: the automatic ones). A hold takes the ones
    // near where it takes him, blended by their distance (inverse square, softened by HoldSoft): all of it within
    // HoldNear of the nearest, none past HoldFar; one taken within HoldSame of a place adjusts that place
    struct HoldSample {
      VrVector3 at     = { };
      VrVector3 offset = { };
      float     curls[5] = { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };
    };

    struct HoldBlend {
      VrVector3 offset   = { };
      float     curls[5] = { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };
      float     share    = 0.0f;
      float     nearest  = 0.0f;   // m
      uint32_t  count    = 0;
    };

    constexpr float HoldSoft = 0.01f;   // m
    constexpr float HoldNear = 0.05f;
    constexpr float HoldFar  = 0.15f;
    constexpr float HoldSame = 0.03f;

    std::map<std::string, std::vector<HoldSample>> g_holdMap;
    bool g_holdAdjustLoaded = false;
    bool g_holdEdit = false;
    // 31/10 (user: an NPC standing still in front of him to map the holds on): the training one placed while the hold
    // editor is on (his reference's id), asked for by the editor turned on, taken away when it is turned off
    uint32_t g_dummyId     = 0;
    bool     g_dummyWanted = false;
    constexpr const char* HoldAdjustFile = "fnvvr\\hold_adjust.txt";

    struct HoldEditInput {
      bool  grip[2] = { };
      bool  next = false, reset = false, nextWas = false, resetWas = false;
      float stick = 0.0f, dt = 0.0f;
    };

    HoldEditInput g_holdIn;
    bool      g_holdDragging[2] = { };
    VrVector3 g_holdDragFrom[2] = { };
    VrVector3 g_holdPoint0[2] = { };
    uint32_t  g_holdFinger = 5;
    bool      g_holdCurled = false;
    // Each hand's hold: where it took him (the automatic point), the fingers blended from the places near and how
    // much of them, the place it adjusts (an index in its part's list, below nought: none yet)
    VrVector3 g_holdTaken[2] = { };
    float     g_holdCurls[2][5] = { { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f }, { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f } };
    float     g_holdShare[2] = { };
    int32_t   g_holdSample[2] = { -1, -1 };

    // Lines "part|at x y z offset x y z five curls"; 31/10's first ones (one place per part: "part|1 x y z five curls")
    // keep their fingers, at that place
    void loadHoldAdjust() {
      if (g_holdAdjustLoaded)
        return;

      g_holdAdjustLoaded = true;
      uint32_t count = 0;
      FILE* in = std::fopen(HoldAdjustFile, "rb");
      // 31/10: the player's places built in, when he has no file of his own
      size_t builtIn = 0;
      char line[512];

      auto next = [&] {
        if (in)
          return std::fgets(line, sizeof(line), in) != nullptr;

        if (builtIn >= sizeof(VrHoldDefaults) / sizeof(VrHoldDefaults[0]))
          return false;

        std::strncpy(line, VrHoldDefaults[builtIn++], sizeof(line) - 1);
        line[sizeof(line) - 1] = 0;
        return true;
      };

      {
        while (next()) {
          char* bar = std::strchr(line, '|');

          if (!bar)
            continue;

          *bar = 0;
          HoldSample s;
          float n[11] = { };
          int got = std::sscanf(bar + 1, "%f %f %f %f %f %f %f %f %f %f %f", &n[0], &n[1], &n[2], &n[3], &n[4],
            &n[5], &n[6], &n[7], &n[8], &n[9], &n[10]);

          if (got == 11) {
            s.at     = VrVector3 { n[0], n[1], n[2] };
            s.offset = VrVector3 { n[3], n[4], n[5] };

            for (uint32_t f = 0; f < 5; f++)
              s.curls[f] = n[6 + f];
          } else if (got == 9 && n[0] != 0.0f) {
            s.at = VrVector3 { n[1], n[2], n[3] };

            for (uint32_t f = 0; f < 5; f++)
              s.curls[f] = n[4 + f];
          } else {
            continue;
          }

          g_holdMap[line].push_back(s);
          count++;
        }

        if (in)
          std::fclose(in);
      }

      Logger::info(str::format("VR: NPC touch: ", count, " hold place(s) on ", g_holdMap.size(), " part(s) read from ",
        in ? HoldAdjustFile : "the built-in ones (no file of the player's)"));
    }

    void saveHoldAdjust() {
      if (FILE* out = std::fopen(HoldAdjustFile, "wb")) {
        for (const auto& [name, list] : g_holdMap) {
          for (const HoldSample& s : list)
            std::fprintf(out, "%s|%g %g %g %g %g %g %g %g %g %g %g\n", name.c_str(), s.at.x, s.at.y, s.at.z,
              s.offset.x, s.offset.y, s.offset.z, s.curls[0], s.curls[1], s.curls[2], s.curls[3], s.curls[4]);
        }

        std::fclose(out);
      }
    }

    // The places adjusted on a part near a point taken (its bone's axes), blended
    HoldBlend blendHold(const char* part, const VrVector3& at) {
      HoldBlend b;
      auto found = g_holdMap.find(part);

      if (found == g_holdMap.end() || found->second.empty())
        return b;

      const float u = VrGameUnitsPerMetre;
      float total = 0.0f, nearest = 1e9f;
      float curlSum[5] = { }, curlWeight[5] = { };

      for (const HoldSample& s : found->second) {
        float d = vrLength(at - s.at) / u;
        float w = 1.0f / (d * d + HoldSoft * HoldSoft);
        nearest = std::min(nearest, d);
        total += w;
        b.offset = b.offset + s.offset * w;

        for (uint32_t f = 0; f < 5; f++) {
          if (s.curls[f] >= 0.0f) {
            curlSum[f]    += s.curls[f] * w;
            curlWeight[f] += w;
          }
        }
      }

      float t = std::clamp((nearest - HoldNear) / (HoldFar - HoldNear), 0.0f, 1.0f);
      b.share   = 1.0f - t * t * (3.0f - 2.0f * t);
      b.offset  = b.offset * (b.share / total);
      b.nearest = nearest;
      b.count   = uint32_t(found->second.size());

      for (uint32_t f = 0; f < 5; f++)
        b.curls[f] = curlWeight[f] > 0.0f ? curlSum[f] / curlWeight[f] : -1.0f;

      return b;
    }

    // The hand's hold as the places near where it took him make it: its point, its fingers
    void applyHoldBlend(uint32_t h, const char* part) {
      HoldBlend b = blendHold(part, g_holdTaken[h]);

      // 02/11 (user: with the editor's places the arm comes out of joint and goes back; the log: the places on his
      // left arm moved the hold 23 to 33 cm from where the hand took him): as Hard Bullet's grab (NearestPosition), the
      // hold stays where the hand took him, the editor's place only nudging it (not while editing)
      constexpr float HoldOffsetMost = 0.06f;
      const float u = VrGameUnitsPerMetre;
      float moved = vrLength(b.offset);

      if (!g_holdEdit && moved > HoldOffsetMost * u) {
        static uint32_t logs = 0;

        if (logs++ < 40)
          Logger::info(str::format("VR: NPC touch: the editor's place on his ", part, " would move the hold ",
            moved / u * 100.0f, " cm, kept to ", HoldOffsetMost * 100.0f, " cm from where the hand took him"));

        b.offset = b.offset * (HoldOffsetMost * u / moved);
      }

      g_hands[h].point = g_holdTaken[h] + b.offset;
      g_holdShare[h]   = b.share;

      for (uint32_t f = 0; f < 5; f++)
        g_holdCurls[h][f] = b.curls[f];
    }

    // The place the hand h adjusts: the one where it took him (within HoldSame), else a new one from its hold now
    HoldSample& editedHold(uint32_t h, const char* part) {
      std::vector<HoldSample>& list = g_holdMap[part];

      if (g_holdSample[h] < 0 || size_t(g_holdSample[h]) >= list.size()) {
        const float u = VrGameUnitsPerMetre;
        float best = HoldSame * u;
        g_holdSample[h] = -1;

        for (size_t i = 0; i < list.size(); i++) {
          float d = vrLength(list[i].at - g_holdTaken[h]);

          if (d < best) {
            best = d;
            g_holdSample[h] = int32_t(i);
          }
        }

        if (g_holdSample[h] < 0) {
          HoldSample s;
          s.at     = g_holdTaken[h];
          s.offset = g_hands[h].point - g_holdTaken[h];

          for (uint32_t f = 0; f < 5; f++)
            s.curls[f] = g_holdShare[h] >= 0.999f ? g_holdCurls[h][f] : -1.0f;

          list.push_back(s);
          g_holdSample[h] = int32_t(list.size() - 1);
          Logger::info(str::format("VR: NPC touch: a new hold place on his ", part, " (", list.size(), " on it now)"));
        }
      }

      return list[size_t(g_holdSample[h])];
    }

    // The parts within reach this frame, as turned, that the hands and the blade stop on
    struct Capsule {
      VrVector3 a, b;
      float     radius;
      uintptr_t actor;
      uint32_t  part;
      uintptr_t bone;
    };

    // 28/10: and the creatures' bones (parts from PartCount on)
    constexpr uint32_t MaxCreatureCapsules = 160;
    constexpr uint32_t MaxCapsules = MaxTouched * PartCount + MaxCreatureCapsules;
    Capsule  g_capsules[MaxCapsules];
    uint32_t g_capsuleCount = 0;
    // 28/10: the people within reach this frame (their skin, whether touched or not)
    uintptr_t g_reach[MaxTouched] = { };
    uint32_t  g_reachCount = 0;

    // The blade in a wound: the actor, the part, where it went in and its way, in the part's bone's axes, and how deep
    struct Lodged {
      uintptr_t actor  = 0;
      uint32_t  part   = NoPart;
      // 30/10: the bone it is in (a creature's parts are numbered afresh each frame: found by it)
      uintptr_t bone   = 0;
      VrVector3 entry  = { };
      VrVector3 way    = { };
      float     depth  = 0.0f;
      float     bleed  = 0.0f;
      // 28/10: its hit dealt (at a fast thrust, or half the blade deep)
      bool      struck = false;
      // 30/10: its deep hit dealt (Blade & Sorcery's pierce deep); through him and out (its skewer)
      bool      deep   = false;
      bool      skewered = false;
      // 30/10: frames since it went in (its first ones logged)
      uint32_t  frames = 0;
    };

    void killByStab(uintptr_t actor);

    // 28/10 (user: into the body as I push, as the head): any push forward, the point first (within this of straight
    // into the skin, its cosine); down to this short of the hilt (m); the deeper the slower it follows the hand, at
    // the hilt this many times; slowly in, its hit this deep (a share of the blade)
    constexpr float PointFirst    = 0.42f;  // 65 degrees
    // 31/10 (user: the knife hurts just by touching; the log: in at 0.36 m/s): pushed in from this on (m/s), a touch
    // stops on the skin
    constexpr float PushIn        = 0.25f;
    constexpr float HiltGap       = 0.02f;
    constexpr float DeepResist    = 3.0f;
    constexpr float StrikeDeep    = 0.5f;

    // 30/10 (user: the stuck knife slid aside going in and out, not natural; Blade & Sorcery: a stuck blade is a
    // slider on its wound's line): its depth follows the hand's push this quickly (s), in harder the deeper (x
    // DeepResist at the hilt), out easier; its angle free in a cone about the line that closes as it goes in (this
    // at the skin, none at a dagger's 3 cm or a sword's 10 cm); the hand this far off the blade drawn tears it out (m)
    // 30/10 (user: "stab smoothly as in Blade & Sorcery"): half the resistance
    constexpr float StuckIn      = 0.04f;
    constexpr float StuckOut     = 0.025f;
    constexpr float WobbleMost   = 0.52f;   // 30 degrees
    constexpr float ShortDagger  = 0.03f;
    constexpr float ShortSword   = 0.10f;
    constexpr float SwordFrom    = 0.35f;   // m of blade
    constexpr float TornOut      = 0.5f;   // 30/10: was 0.35 (torn out too soon)
    // 30/10: a thrust goes in at least this fast (m/s), within 35 degrees of the blade (its cosine; B&S's pierce);
    // pushed slowly, the point within 60 degrees of straight into the skin
    constexpr float ThrustSpeed  = 0.8f;
    constexpr float ThrustAlong  = 0.82f;
    constexpr float PushStraight = 0.5f;
    // 19/11 (user: MODWVR's knife kills feel closer; MODWVR [Stab] fSpeed 0.5 m/s, fCone 50, fAngle 70, read at 0x103fc5f0 /
    // 0x103f6b20): d3d9.vrEasyStab: a thrust goes in from 0.5 m/s within 50 degrees of the blade, a slow push with the point within 70
    // degrees of straight into the skin
    bool g_easyStab = true;
    // 19/11: d3d9.vrStabTug: a blade pulled out fast tugs him towards the hand (MODWVR's fTug)
    bool g_stabTug = true;
    // 06/12 (d3d9.vrStabStickCm): the pull a blade in a wound holds against (cm, 0 none)
    float    g_stabStickCm = 5.0f;
    uint32_t g_stickLogs = 0;
    constexpr float EasyThrustSpeed  = 0.5f;
    constexpr float EasyThrustAlong  = 0.643f;   // cos 50
    constexpr float EasyPushStraight = 0.342f;   // cos 70

    // A vector turned as the shortest turn from one way to another turns them
    VrVector3 turnedAs(const VrVector3& v, const VrVector3& from, const VrVector3& to) {
      auto cross = [] (const VrVector3& a, const VrVector3& b) {
        return VrVector3 { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
      };
      VrVector3 k = cross(from, to);
      float s = vrLength(k);
      float c = vrDot(from, to);

      if (s < 1e-6f)
        return v;

      k = k * (1.0f / s);
      return v * c + cross(k, v) * s + k * (vrDot(k, v) * (1.0f - c));
    }

    Lodged    g_lodged;
    // 28/10: how far the hand had the blade's tip from where the wound holds it, the last frame (game units), and the
    // share of it the wound's part follows
    VrVector3 g_lodgedPull = { };
    constexpr float StabBodyDrag = 0.3f;  // 28/10: 0.6 moved them too much
    // 28/10: the hand this far off before it drags him (m): small pulls are taken by the wound
    constexpr float StabDragSlack = 0.04f;
    bool      g_hadBlade = false;
    VrVector3 g_lastBlade[2] = { };

    // Actors already written in the log
    uintptr_t g_loggedActors[16] = { };
    uint32_t  g_loggedNext = 0;

    void* g_shove[3] = { };
    bool  g_shoveTried  = false;
    void* g_bleed = nullptr;
    bool  g_bleedTried = false;
    uint32_t g_logs = 0;

    template<typename T>
    T read(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(value));
      return value;
    }

    template<typename T>
    void write(uintptr_t base, uintptr_t offset, const T& value) {
      std::memcpy(reinterpret_cast<void*>(base + offset), &value, sizeof(value));
    }

    template<typename Fn>
    Fn slot(uintptr_t object, uintptr_t offset) {
      return reinterpret_cast<Fn>(read<uintptr_t>(read<uintptr_t>(object, 0), offset));
    }

    // 02/11 (crash 0xC000001D, executing the heap, in vrNpcTouchUpdate): an address in executable memory (a module's
    // code), its page's answer cached
    bool executable(uintptr_t address) {
      struct Page { uintptr_t page; bool code; };
      static Page cache[32] = { };
      static uint32_t next = 0;
      uintptr_t page = address & ~uintptr_t(0xFFF);

      for (const Page& c : cache)
        if (c.page == page && page)
          return c.code;

      MEMORY_BASIC_INFORMATION info = { };
      bool code = VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) == sizeof(info)
        && info.State == MEM_COMMIT && info.Type == MEM_IMAGE
        && (info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
      cache[next++ % 32] = { page, code };
      return code;
    }

    // An object kept from an earlier frame (an actor held, killed, let go) still one whose method can be called: its
    // memory readable, its table's entry in a module's code (freed and reused, it was the heap)
    bool callable(uintptr_t object, uintptr_t offset) {
      if (!object || !VrGameMemory::readable(object, 4))
        return false;

      uintptr_t table = read<uintptr_t>(object, 0);

      if (!table || !VrGameMemory::readable(table + offset, 4))
        return false;

      return executable(read<uintptr_t>(table, offset));
    }

    // 05/11: where the game has him in falling and getting up (the process's GetKnockedState, table +0x40C; the state
    // machine 0x00920150: 2, 1 pushed down; 4, 3 knocked out; 5 the getting-up clip): 0 on his feet. At 5 the game changes
    // his bodies' motion and blends them back: holding or posing him then is what the height of his head did not tell
    int knockStage(uintptr_t actor) {
      if (!actor || !VrGameMemory::readable(actor + VrGame::ActorProcess, 4))
        return 0;

      uintptr_t process = read<uintptr_t>(actor, VrGame::ActorProcess);

      if (!callable(process, 0x40C))
        return 0;

      using GetKnocked = int (__fastcall*)(uintptr_t self, void* unused);
      return reinterpret_cast<GetKnocked>(read<uintptr_t>(read<uintptr_t>(process, 0), 0x40C))(process, nullptr) & 0xFF;
    }

    // 08/11 (crash log: a dead body's bone read from null): a creature or a body cut apart (Live Dismemberment) lacks
    // bones; a missing one is at the origin, unturned, never read
    VrVector3 position(uintptr_t node) { return node ? read<VrVector3>(node, VrGame::ObjectWorldTranslation) : VrVector3 { }; }
    VrGameRotation rotation(uintptr_t node) { return node ? read<VrGameRotation>(node, VrGame::ObjectWorldRotation) : VrGameRotation { }; }

    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    VrVector3 unit(const VrVector3& v) {
      float length = vrLength(v);
      return length > 1e-5f ? v * (1.0f / length) : VrVector3 { };
    }

    // Turned by an axis times an angle (Rodrigues)
    VrGameRotation turnBy(const VrVector3& w) {
      VrGameRotation r;
      float angle = vrLength(w);

      if (angle < 1e-5f)
        return r;

      VrVector3 k = w * (1.0f / angle);
      float s = std::sin(angle), c = std::cos(angle), t = 1.0f - c;
      r.m[0][0] = c + k.x * k.x * t;       r.m[0][1] = k.x * k.y * t - k.z * s; r.m[0][2] = k.x * k.z * t + k.y * s;
      r.m[1][0] = k.y * k.x * t + k.z * s; r.m[1][1] = c + k.y * k.y * t;       r.m[1][2] = k.y * k.z * t - k.x * s;
      r.m[2][0] = k.z * k.x * t - k.y * s; r.m[2][1] = k.z * k.y * t + k.x * s; r.m[2][2] = c + k.z * k.z * t;
      return r;
    }

    // The turn (axis times angle) taking one way to another
    VrVector3 turnBetween(const VrVector3& from, const VrVector3& to) {
      float a = vrLength(from), b = vrLength(to);

      if (a < 1e-4f || b < 1e-4f)
        return { };

      VrVector3 axis = cross(from, to);
      float axisLength = vrLength(axis);

      if (axisLength < 1e-6f)
        return { };

      return axis * (std::atan2(axisLength / (a * b), vrDot(from, to) / (a * b)) / axisLength);
    }

    VrVector3 clampTurn(const VrVector3& w, float most) {
      float angle = vrLength(w);
      return angle > most ? w * (most / angle) : w;
    }

    // 27/10 (crashes in Havok): a bone's world transform, and its children's, worked out from their parents' (the
    // game's ObjectUpdate would also move the Havok bodies on them, out of the game's physics step)
    void refresh(uintptr_t node, uint32_t depth = 40) {
      uintptr_t parent = read<uintptr_t>(node, VrGame::ObjectParent);

      if (parent) {
        VrGameRotation parentRotation = rotation(parent);
        float parentScale = read<float>(parent, VrGame::ObjectWorldScale);
        write(node, VrGame::ObjectWorldRotation, parentRotation * read<VrGameRotation>(node, VrGame::ObjectLocalRotation));
        write(node, VrGame::ObjectWorldTranslation,
          position(parent) + (parentRotation * read<VrVector3>(node, VrGame::ObjectLocalTranslation)) * parentScale);
        write(node, VrGame::ObjectWorldScale, parentScale * read<float>(node, VrGame::ObjectLocalScale));
      }

      uintptr_t asNode = depth ? vrGameAsNode(node) : 0;

      if (!asNode)
        return;

      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t count = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < count; i++) {
        if (children[i])
          refresh(children[i], depth - 1);
      }
    }

    // A bone turned in the world, through its parent, its children with it
    // 28/10 (user: touched, they tremble): each bone turned this frame and its own local turn, given back once the
    // frame is drawn: where the animation does not set a bone again, the next frame starts from the game's pose, not
    // from this one (a touch measured on a pose already turned, turned again, back and forth)
    // 10/11 (user: holding, hitting or dragging one alive, his head doubled, "the frames late"; found: the game's AI
    // Linear Task Thread writes the bones' LOCAL turns for its next frame while Main::Swap draws, and the worlds are made
    // again from them only after Swap, so a local turned here plus refresh() drew the subtree from frame N, N+1 or a
    // half-written matrix, frame to frame): only the WORLD transforms are turned here, the subtree rigidly about the
    // bone, and given back once drawn; the locals never read nor written in the frame (the same in 1.0)
    struct SavedBone {
      uintptr_t      node;
      VrGameRotation rotation;   // its world turn before ours
      VrVector3      position;   // its world place before ours
      // 10/11 (crash in the game's heap, its free list overwritten with a float: a world turn given back into a node
      // freed meanwhile): what we wrote last, given back only while it is still there
      VrGameRotation turned;
      VrVector3      turnedAt;
    };

    std::vector<SavedBone> g_savedBones;

    void turnWorld(uintptr_t node, const VrGameRotation& turn, const VrVector3& pivot, uint32_t depth = 40) {
      bool saved = false;

      for (const SavedBone& sb : g_savedBones)
        saved = saved || sb.node == node;

      if (!saved)
        g_savedBones.push_back({ node, rotation(node), position(node), VrGameRotation(), VrVector3() });

      VrGameRotation nowTurn = turn * rotation(node);
      VrVector3 nowAt = pivot + turn * (position(node) - pivot);
      write(node, VrGame::ObjectWorldRotation, nowTurn);
      write(node, VrGame::ObjectWorldTranslation, nowAt);

      for (SavedBone& sb : g_savedBones) {
        if (sb.node == node) {
          sb.turned   = read<VrGameRotation>(node, VrGame::ObjectWorldRotation);
          sb.turnedAt = read<VrVector3>(node, VrGame::ObjectWorldTranslation);
        }
      }

      uintptr_t asNode = depth ? vrGameAsNode(node) : 0;

      if (!asNode)
        return;

      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t count = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < count; i++) {
        if (children[i])
          turnWorld(children[i], turn, pivot, depth - 1);
      }
    }

    void turnBone(uintptr_t node, const VrVector3& w) {
      if (vrLength(w) <= 1e-4f)
        return;

      turnWorld(node, turnBy(w), position(node));
    }

    VrVector3 clampLength(const VrVector3& v, float most) {
      float length = vrLength(v);
      return length > most ? v * (most / length) : v;
    }

    VrVector3 closest(const VrVector3& a, const VrVector3& b, const VrVector3& p) {
      VrVector3 ab = b - a;
      float l2 = vrDot(ab, ab);
      float t = l2 > 1e-6f ? std::clamp(vrDot(p - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
      return a + ab * t;
    }

    VrVector3 along(const VrVector3& a, const VrVector3& b, float t) {
      return a + (b - a) * t;
    }

    uintptr_t player() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    }

    Touched* touchedFor(uintptr_t actor, bool make) {
      Touched* free = nullptr;

      for (Touched& t : g_touched) {
        if (t.actor == actor)
          return &t;

        if (!t.actor && !free)
          free = &t;
      }

      if (!make)
        return nullptr;

      if (!free) {
        // The longest unseen gives his place
        free = &g_touched[0];

        for (Touched& t : g_touched)
          free = t.unseen > free->unseen ? &t : free;
      }

      *free = Touched();
      free->actor = actor;
      return free;
    }

    struct Bones {
      uintptr_t node[BoneCount] = { };
    };

    // A person's skeleton (the spine, the neck, the head and both arms at least)
    bool findBones(uintptr_t actor, Bones& bones) {
      uintptr_t root = slot<Get3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr);
      uintptr_t node = root ? vrGameAsNode(root) : 0;

      if (!node)
        return false;

      for (uint32_t i = 0; i < BoneCount; i++)
        bones.node[i] = vrFindGameObject(node, BoneNames[i], SkeletonDepth);

      for (Bone needed : { Spine1, Neck, Head, LUpperArm, RUpperArm, LForearm, RForearm })
        if (!bones.node[needed])
          return false;

      return true;
    }

    bool hasPart(const Bones& bones, uint32_t p) {
      const Part& part = Parts[p];
      return bones.node[part.from] && bones.node[part.to] && bones.node[part.pushed] && bones.node[part.chain[0]];
    }

    // The part's segment in the world
    void segment(const Bones& bones, uint32_t p, VrVector3& a, VrVector3& b) {
      a = position(bones.node[Parts[p].from]);
      b = position(bones.node[Parts[p].to]);

      if (Parts[p].beyond != 0.0f)
        b = a + (b - a) * Parts[p].beyond;
    }

    void logActor(uintptr_t actor, float headHeight) {
      for (uintptr_t seen : g_loggedActors)
        if (seen == actor)
          return;

      g_loggedActors[g_loggedNext++ % 16] = actor;

      if (g_logs++ < 60)
        Logger::info(str::format("VR: NPC touch: an actor within reach, his head ", headHeight, " m above his feet"));
    }

    void shove(uintptr_t actor, float speed) {
      if (!g_shoveTried) {
        g_shoveTried = true;
        const char* texts[3] = {
          "ref rWho\nBegin Function { rWho }\nplayer.PushActorAway rWho 3\nEnd\n",
          "ref rWho\nBegin Function { rWho }\nplayer.PushActorAway rWho 8\nEnd\n",
          "ref rWho\nBegin Function { rWho }\nplayer.PushActorAway rWho 16\nEnd\n",
        };

        for (uint32_t i = 0; i < 3; i++)
          g_shove[i] = vrNvseCompile(texts[i]);

        Logger::info(g_shove[0] ? "VR: NPC touch: shoving compiled (PushActorAway)" : "VR: NPC touch: shoving not compiled (no xNVSE bridge?)");
      }

      float share = std::clamp((speed - ShoveSpeed) / (ShoveHard - ShoveSpeed), 0.0f, 1.0f);
      uint32_t k = share < 0.34f ? 0 : share < 0.67f ? 1 : 2;

      bool shoved = g_shove[k] && vrNvseRun(g_shove[k], reinterpret_cast<void*>(actor));

      // 10/11 (co-op): his copy pushed too, from our character there
      if (shoved)
        vrNetNoteNpcAct(VrNetNpcAct::Push, actor, float(k == 0 ? 3 : k == 1 ? 8 : 16));

      if (shoved && g_logs++ < 60)
        Logger::info(str::format("VR: NPC touch: shoved an actor at ", speed, " m/s (force ", k == 0 ? 3 : k == 1 ? 8 : 16, ")"));
    }

    void bleed(uintptr_t actor) {
      if (!g_bleedTried) {
        g_bleedTried = true;
        g_bleed = vrNvseCompile("ref rWho\nBegin Function { rWho }\nrWho.DamageActorValue Health 3\nEnd\n");
      }

      if (g_bleed && vrNvseRun(g_bleed, reinterpret_cast<void*>(actor)))
        vrNetNoteNpcAct(VrNetNpcAct::Damage, actor, 0.0f, VrVector3 { }, VrVector3 { }, 3.0f);
    }

    // 28/10: the actors restrained (held, or a blade in them), each seen this frame or not
    struct Restrained {
      uintptr_t actor = 0;
      bool      seen  = false;
      float     again = 0.0f;
      int32_t   speed = 100;   // 28/10: his SpeedMult before he was held
      bool      loose = false;   // 28/10: not restrained while pulled
      float     calm  = 0.0f;    // 28/10: how long since he was last pulled (s)
      int32_t   sitWas = -1;     // 03/11: his sit/sleep state last seen
      bool      standAsked = false;
      uint32_t  sitLogs = 0;
    };

    // 03/11 (user: one sitting taken by a limb stays sitting, broken): the actor's sit/sleep state (fnv_decomp:
    // Actor::m_eSitSleepState +0x1AC; 0 normal, 1-3 sitting down, 4 sitting, 5 wants to stand, 6-8 lying down, 9
    // sleeping, 10 wants to wake), -1 unread
    constexpr uintptr_t ActorSitSleepState = 0x1AC;

    int32_t sitState(uintptr_t actor) {
      if (!actor || !VrGameMemory::readable(actor + ActorSitSleepState, 4))
        return -1;

      int32_t s = *reinterpret_cast<const int32_t*>(actor + ActorSitSleepState);
      return s >= 0 && s <= 10 ? s : -1;
    }

    Restrained g_restrained[4];

    // 06/11 (SetRestrained 0 on letting go freed anyone: a quest's captive, Deputy Beagle's kind): those already restrained when
    // a hand took them stay so. And those a blow hurt while held turn on the player when let go (below)
    uintptr_t g_captives[8] = { };
    uint32_t  g_nextCaptive = 0;
    // 10/11 (user: held and let go, his AI stays bugged): those our hands restrained this session, never taken for the
    // game's captives (who stay restrained when let go)
    uintptr_t g_everHeld[32] = { };
    uint32_t  g_nextEverHeld = 0;
    uintptr_t g_hurtHeld[4] = { };
    uint32_t  g_nextHurt = 0;
    // The last we let go, a moment ago (taken again at once he still reads as restrained, by us)
    uintptr_t g_justFreed = 0;
    std::chrono::steady_clock::time_point g_justFreedAt;

    bool actorNailed(uintptr_t actor);
    void checkUnderground(uintptr_t actor, const struct Bones& bones);
    void lift(uintptr_t actor);

    // 28/10: runs a script on him (or the game's dismember of this limb, a corpse's) from the game's main loop
    void later(uintptr_t actor, void* script, int32_t dismember, uint32_t kind = 1);
    uint32_t partNamed(const char* name);
    float g_frameDt = 0.0f;
    void* g_restrain[2] = { };
    bool  g_restrainTried = false;

    // 28/10 (user: held, he still gets away from my hand): held, his speed is nought (SpeedMult 0, JIP LN's
    // SetSpeedMult refreshing it: he walks nowhere, his physics as it was; their AI off made them fly up), restrained
    // and out of combat; let go, his speed back and his AI on (back for those held before). The let go scripts per
    // speed, which they take
    void* g_holdScript = nullptr;
    void* g_speedScript = nullptr;
    void* g_keepScript = nullptr;
    std::map<int32_t, void*> g_freeScripts;

    // Held now: his speed before
    int32_t holdActor(uintptr_t actor) {
      if (!g_restrainTried) {
        g_restrainTried = true;
        // 28/10 (a crash in JIP LN's hook of the AI's package code just after a hold): his speed read now, the rest
        // done from the game's main loop, as the kills and the cuts (not in the middle of the frame)
        g_speedScript = vrNvseCompile("ref rWho\nfloat fOld\nBegin Function { rWho }\nset fOld to rWho.GetAV SpeedMult\n"
          "SetFunctionValue fOld\nEnd\n");
        g_holdScript = vrNvseCompile("ref rWho\nBegin Function { rWho }\n"
          "rWho.SetRestrained 1\nrWho.StopCombat\nrWho.SetAV SpeedMult 0\nrWho.SetSpeedMult\nEnd\n");
        g_keepScript = vrNvseCompile("ref rWho\nBegin Function { rWho }\nrWho.SetRestrained 1\nrWho.StopCombat\nEnd\n");
        Logger::info(g_holdScript ? "VR: NPC touch: held NPCs stand still (SpeedMult 0, restrained, out of combat)"
                                  : "VR: NPC touch: the hold script did not compile (JIP LN missing?), held NPCs move on");
      }

      bool oursStill = actor == g_justFreed && std::chrono::steady_clock::now() - g_justFreedAt < std::chrono::seconds(3);

      bool ours = false;

      for (uintptr_t e : g_everHeld)
        ours = ours || e == actor;

      if (!ours)
        g_everHeld[g_nextEverHeld++ % 32] = actor;

      if (read<int32_t>(actor, VrGame::ActorLifeState) == 5 && !oursStill && !ours) {
        bool known = false;

        for (uintptr_t c : g_captives)
          known = known || c == actor;

        if (!known)
          g_captives[g_nextCaptive++ % 8] = actor;
      }

      double old = 100.0;

      if (g_speedScript && vrNvseNumber(g_speedScript, reinterpret_cast<void*>(actor), old) && g_logs++ < 60)
        Logger::info(str::format("VR: NPC touch: an actor is held still (his speed was ", old, ")"));

      if (g_holdScript)
        later(actor, g_holdScript, 0);

      // Held before and never let go (his speed nought already): an actor's
      return old >= 1.0 && old < 1000.0 ? int32_t(std::lround(old)) : 100;
    }

    void keepHeld(uintptr_t actor) {
      if (g_keepScript)
        later(actor, g_keepScript, 0);
    }

    void freeActor(uintptr_t actor, int32_t speed) {
      // 31/10: the hold editor's training NPC stays where he is
      if (g_dummyId && read<uint32_t>(actor, VrGame::FormId) == g_dummyId) {
        keepHeld(actor);
        return;
      }

      void*& script = g_freeScripts[speed];

      if (!script)
        // 10/11 (user: let go, "he loses what he was doing, his AI bugged"): his package evaluated again once free
        script = vrNvseCompile(str::format("ref rWho\nBegin Function { rWho }\nrWho.SetRestrained 0\nrWho.SetActorsAI 1\n"
          "rWho.SetSpeedMult ", speed, "\nrWho.EvaluatePackage\nEnd\n").c_str());

      if (script) {
        later(actor, script, 0);

        if (g_logs++ < 60)
          Logger::info(str::format("VR: NPC touch: an actor is let go (his speed back to ", speed, ")"));
      }

      for (uintptr_t& c : g_captives) {
        if (c == actor) {
          // Read again if he is taken again (his quest may have freed him, or the slot gone to another)
          c = 0;
          keepHeld(actor);
          Logger::info("VR: NPC touch: restrained before a hand took him: he stays restrained");
          return;
        }
      }

      g_justFreed = actor;
      g_justFreedAt = std::chrono::steady_clock::now();

      // 06/11: hurt while held (our holding takes him out of combat): he answers, once free. Not a companion
      for (uintptr_t& hurt : g_hurtHeld) {
        if (hurt == actor) {
          hurt = 0;
          static void* angry = nullptr;
          static bool  tried = false;

          if (!tried) {
            tried = true;
            angry = vrNvseCompile("ref rWho\nBegin Function { rWho }\nif rWho.GetPlayerTeammate == 0\nrWho.StartCombat player\nendif\nEnd\n");
          }

          if (angry)
            later(actor, angry, 0);

          if (g_logs++ < 60)
            Logger::info("VR: NPC touch: hurt while held, let go he turns on the player");

          break;
        }
      }
    }

    // Restrained while held or with a blade in him (let go in releaseRestrained)
    void* g_looseScript = nullptr;
    bool  g_looseTried  = false;

    void updateRestrained(uintptr_t actor, bool holdsHim, bool pulled = false) {
      if (!holdsHim)
        return;

      for (Restrained& r : g_restrained) {
        if (r.actor == actor) {
          // 28/10: pulled, his controller must move him: not restrained (his speed still nought); 31/10 (user: held, he
          // must neither run nor play his animations): dragged by SetPosEx since, he stays restrained
          if (pulled && false) {
            r.calm = 0.0f;

            if (!r.loose) {
              if (!g_looseTried) {
                g_looseTried  = true;
                g_looseScript = vrNvseCompile("ref rWho\nBegin Function { rWho }\nrWho.SetRestrained 0\nEnd\n");
              }

              if (g_looseScript)
                later(actor, g_looseScript, 0);

              r.loose = true;
            }

            return;
          }

          if (r.loose) {
            if ((r.calm += g_frameDt) < 0.4f)
              return;

            r.loose = false;
            r.again = 0.0f;
          }

          // 03/11 (user: one sitting taken stays sitting, broken): held while sitting (or sleeping), he is asked to
          // stand (wake) once, as his AI does when it leaves the furniture; each change of his state logged
          int32_t sit = sitState(actor);

          if (sit != r.sitWas) {
            if (r.sitLogs++ < 12)
              Logger::info(str::format("VR: NPC touch: a held actor's sit/sleep state ", r.sitWas, " -> ", sit));

            r.sitWas = sit;
          }

          if (!r.standAsked && (sit >= 1 && sit <= 4 || sit >= 6 && sit <= 9)) {
            r.standAsked = true;
            *reinterpret_cast<int32_t*>(actor + ActorSitSleepState) = sit <= 4 ? 5 : 10;
            Logger::info(str::format("VR: NPC touch: held while ", sit <= 4 ? "sitting" : "lying", " (state ", sit,
              "): asked to ", sit <= 4 ? "stand" : "wake"));
          }

          // Again now and then: his combat takes him off it
          if ((r.again -= g_frameDt) <= 0.0f) {
            r.again = RestrainAgain;
            keepHeld(actor);
          }

          return;
        }
      }

      for (Restrained& r : g_restrained) {
        if (!r.actor) {
          r.actor = actor;
          r.again = RestrainAgain;
          r.speed = holdActor(actor);
          return;
        }
      }
    }

    // 28/10 (user, prints: held and stabbed, they stayed stuck): every frame, whoever neither a hand nor a blade holds
    // any more is let go, whatever became of him (dead, knocked down, out of reach: those were skipped before he was
    // let go, and stayed restrained, their AI off), as long as he is still in the world's actors this frame
    // 30/10 (user: the hands do not take the creatures): a hand's grip on a creature's bone (the nearest one's skin
    // to the palm): the point in its axes, the hand shown there, he held still and pulled as a person is
    struct CreatureHold {
      uintptr_t actor = 0;
      uintptr_t bone  = 0;
      VrVector3 point = { };
      VrVector3 shown = { };
      float     open  = 0.0f;
    };

    CreatureHold g_creatureHold[2];
    bool         g_creatureGripWas[2] = { };
    // 18/11: a creature the ride takes over (set by vrNpcTouchReleaseCreature from the main loop, taken in the creature's update)
    std::atomic<uintptr_t> g_rideRelease { 0 };

    void releaseRestrained(const uintptr_t* actors, uint32_t end) {
      for (Restrained& r : g_restrained) {
        if (!r.actor || g_hands[0].held == r.actor || g_hands[1].held == r.actor || g_lodged.actor == r.actor
         || g_creatureHold[0].actor == r.actor || g_creatureHold[1].actor == r.actor)
          continue;

        bool there = false;

        for (uint32_t i = 0; actors && i < end && !there; i++)
          there = actors[i] == r.actor;

        if (there) {
          freeActor(r.actor, r.speed);
          r = Restrained();
        }
      }
    }

    // 28/10: a held part's bones turned so that its point goes to the target, solved afresh from the pose as it is:
    // a limb (an arm or a leg held by its lower half) as two bones bent at the joint as it bends now, a spine, a neck
    // or an upper limb aimed (the root a share, the nearest bone the rest), each within its reach; scaled by the
    // weight; each turn kept, it springs back from there once let go
    const char* partName(uint32_t p);

    // 02/11 (user: the arm comes out of joint and goes back; Hard Bullet's ragdoll joints have angular limits): the
    // upper arm (shoulder to elbow) at most this far behind his body's plane (the sine: 0.42 = 25 degrees); his front
    // from his own skeleton (the shoulders' line and the spine)
    constexpr float ArmBehindMost = -0.42f;

    VrVector3 turned(const VrVector3& w, const VrVector3& v) {
      float angle = vrLength(w);

      if (angle < 1e-6f)
        return v;

      VrVector3 k = w * (1.0f / angle);
      float c = std::cos(angle), sn = std::sin(angle);
      return v * c + cross(k, v) * sn + k * (vrDot(k, v) * (1.0f - c));
    }

    // 05/11 (the skeleton's bhkRagdollConstraint: a thigh 50 degrees outwards, 30 inwards; hinges: elbows bend 2.27 radians,
    // knees 2.39): how far a thigh goes sideways, as the sine, and the fold a limb's inner angle may not close past
    constexpr float ThighOutMost = 0.77f;
    constexpr float ThighInMost  = 0.50f;
    constexpr float ElbowBendMost = 2.27f;
    constexpr float KneeBendMost  = 2.39f;

    VrVector3 limitThigh(const Bones& bones, Bone b, const VrVector3& w) {
      uintptr_t U = bones.node[b], L = bones.node[b == LThigh ? LCalf : RCalf];

      if (!U || !L || !bones.node[LThigh] || !bones.node[RThigh])
        return w;

      VrVector3 outward = position(bones.node[LThigh]) - position(bones.node[RThigh]);

      if (b == RThigh)
        outward = outward * -1.0f;

      if (vrLength(outward) < 1e-3f || vrLength(position(L) - position(U)) < 1e-3f)
        return w;

      outward = unit(outward);
      VrVector3 d = unit(position(L) - position(U));
      auto sideways = [&] (float share) { return vrDot(turned(w * share, d), outward); };
      auto within = [] (float s) { return s <= ThighOutMost && s >= -ThighInMost; };

      if (within(sideways(1.0f)))
        return w;

      static uint32_t logs = 0;

      if (logs++ < 20)
        Logger::info(str::format("VR: NPC touch: his ", b == LThigh ? "left" : "right", " thigh kept within its joint (it would be ",
          int(std::asin(std::clamp(sideways(1.0f), -1.0f, 1.0f)) * 57.3f), " degrees outwards)"));

      // Already out in the game's pose: only turns that bring it back
      if (!within(sideways(0.0f)))
        return std::abs(sideways(1.0f)) < std::abs(sideways(0.0f)) ? w : VrVector3 { };

      float lo = 0.0f, hi = 1.0f;

      for (uint32_t i = 0; i < 10; i++) {
        float mid = (lo + hi) * 0.5f;
        (within(sideways(mid)) ? lo : hi) = mid;
      }

      return w * lo;
    }

    VrVector3 limitArm(const Bones& bones, Bone b, const VrVector3& w) {
      if (b == LThigh || b == RThigh)
        return limitThigh(bones, b, w);

      if (b != LUpperArm && b != RUpperArm)
        return w;

      uintptr_t U = bones.node[b], L = bones.node[b == LUpperArm ? LForearm : RForearm];

      if (!U || !L || !bones.node[LUpperArm] || !bones.node[RUpperArm] || !bones.node[Neck] || !bones.node[Spine])
        return w;

      VrVector3 across = position(bones.node[LUpperArm]) - position(bones.node[RUpperArm]);
      VrVector3 up     = position(bones.node[Neck]) - position(bones.node[Spine]);
      VrVector3 front  = cross(across, up);

      if (vrLength(front) < 1e-3f || vrLength(position(L) - position(U)) < 1e-3f)
        return w;

      front = unit(front);
      VrVector3 d = unit(position(L) - position(U));
      auto ahead = [&] (float share) { return vrDot(turned(w * share, d), front); };

      if (ahead(1.0f) >= ArmBehindMost)
        return w;

      static uint32_t logs = 0;

      if (logs++ < 30)
        Logger::info(str::format("VR: NPC touch: his ", b == LUpperArm ? "left" : "right", " arm kept from going back out ",
          "of joint (it would be ", int(std::asin(std::clamp(-ahead(1.0f), -1.0f, 1.0f)) * 57.3f), " degrees behind him)"));

      // Already behind in the game's pose: only turns that bring it forward
      if (ahead(0.0f) < ArmBehindMost)
        return ahead(1.0f) > ahead(0.0f) ? w : VrVector3 { };

      float lo = 0.0f, hi = 1.0f;

      for (uint32_t i = 0; i < 10; i++) {
        float mid = (lo + hi) * 0.5f;
        (ahead(mid) >= ArmBehindMost ? lo : hi) = mid;
      }

      return w * lo;
    }

    template<typename PointFn>
    void solveHeld(const Bones& bones, uint32_t p, PointFn pointNow, const VrVector3& target, float weight, Touched& t,
        bool claimed[BoneCount]) {
      const Part& part = Parts[p];
      Bone lower = part.chain[0], upper = part.chain[1];
      bool limb = p >= FirstLimbPart && upper != NoBone && bones.node[upper] && bones.node[lower]
        && !claimed[upper] && !claimed[lower];

      if (limb) {
        uintptr_t U = bones.node[upper], L = bones.node[lower];
        const float u = VrGameUnitsPerMetre;
        bool arm = upper == LUpperArm || upper == RUpperArm;
        static uint32_t armLogs = 0;
        float leaned = 0.0f, shrugged = 0.0f;

        // 02/11 (user: the spine with it): pulled past the arm's length, his chest leans after it (Spine1 and Spine2,
        // at most 0.15 rad each), the shoulder (collarbone) raised or brought forward a little after it
        if (arm) {
          float a0 = vrLength(position(L) - position(U)), b0 = vrLength(pointNow() - position(L));
          float over = vrLength(target - position(U)) - (a0 + b0) * 0.92f;

          for (Bone sb : { Spine1, Spine2 }) {
            uintptr_t n = bones.node[sb];

            if (!n || claimed[sb] || over <= 0.0f)
              continue;

            float share = std::clamp(over / (0.30f * u), 0.0f, 1.0f) * 0.5f;
            VrVector3 joint = position(n);
            VrVector3 turn = clampTurn(turnBetween(pointNow() - joint, target - joint) * share, 0.15f) * weight;
            turnBone(n, turn);
            leaned += vrLength(turn);
          }

          uintptr_t C = bones.node[upper == LUpperArm ? LClavicle : RClavicle];

          if (C) {
            VrVector3 joint = position(C);
            VrVector3 turn = clampTurn(turnBetween(pointNow() - joint, target - joint) * 0.25f, MaxTurn[LClavicle]) * weight;
            turnBone(C, turn);
            shrugged = vrLength(turn);
          }
        }

        VrVector3 S = position(U), E = position(L), G = pointNow();
        float a = vrLength(E - S), b = vrLength(G - E);
        VrVector3 way = target - S;
        float d = vrLength(way);

        if (a > 1.0f && b > 0.5f && d > 0.5f) {
          VrVector3 dir = way * (1.0f / d);
          // 05/11: folded no further than the joint does: the target nearer than that, the limb stays at its fold
          float inner = 3.1415927f - (arm ? ElbowBendMost : KneeBendMost);
          float foldReach = std::sqrt(std::max(a * a + b * b - 2.0f * a * b * std::cos(inner), 0.0f));
          float reach = std::clamp(d, std::min(std::max(std::abs(a - b) + 0.5f, foldReach), (a + b) * 0.999f), (a + b) * 0.999f);
          VrVector3 bend = (E - S) - dir * vrDot(E - S, dir);
          VrVector3 down = VrVector3 { 0.0f, 0.0f, -1.0f } - dir * (-dir.z);
          // 28/10 (user: a leg held trembled: straight, its side came from nothing and flipped): kept
          VrVector3 kept = t.pole[p] - dir * vrDot(t.pole[p], dir);
          VrVector3 pole = vrLength(bend) > 0.05f * a ? unit(bend)
            : vrLength(kept) > 0.1f ? unit(kept)
            : vrLength(down) > 0.1f ? unit(down) : unit(cross(dir, VrVector3 { 1.0f, 0.0f, 0.0f }));

          // 02/11 (user: the arms twist, bend wrong): the elbow's (knee's) own axis, from the game's pose while it is
          // bent, kept in the upper bone's axes while straight; the limb bent about it only, never the other way
          VrVector3 hingeNow = cross(E - S, G - E);
          bool hinged = false;
          VrVector3 n0 = { };

          if (vrLength(hingeNow) > 0.15f * a * b) {
            n0 = unit(hingeNow);
            t.hinge[p] = vrTranspose(rotation(U)) * n0;
            t.hasHinge[p] = true;
          } else if (t.hasHinge[p]) {
            n0 = unit(rotation(U) * t.hinge[p]);
          }

          VrVector3 n = n0 - dir * vrDot(n0, dir);

          if (vrLength(n0) > 0.5f && vrLength(n) > 0.2f) {
            n = unit(n);
            pole = unit(cross(dir, n));
            hinged = true;
          }

          t.pole[p] = pole;
          float c = std::clamp((a * a + reach * reach - b * b) / (2.0f * a * reach), -1.0f, 1.0f);
          VrVector3 elbow = S + dir * (a * c) + pole * (a * std::sqrt(1.0f - c * c));

          VrVector3 first;

          if (hinged) {
            // The upper bone turned so that both its length and the elbow's axis go where they must (no roll left
            // to the forearm, which then only bends)
            VrVector3 u0 = unit(E - S), u1 = unit(elbow - S);
            VrVector3 h0 = unit(n0 - u0 * vrDot(n0, u0)), h1 = unit(n - u1 * vrDot(n, u1));
            const VrVector3 from[3] = { u0, h0, cross(u0, h0) };
            const VrVector3 to[3]   = { u1, h1, cross(u1, h1) };
            VrVector3 spin = { };
            float trace = 0.0f;

            for (uint32_t i = 0; i < 3; i++) {
              spin  = spin + cross(from[i], to[i]);
              trace = trace + vrDot(from[i], to[i]);
            }

            float sine = vrLength(spin) * 0.5f;
            float angle = std::atan2(sine, std::clamp((trace - 1.0f) * 0.5f, -1.0f, 1.0f));
            first = sine > 1e-5f ? spin * (0.5f * angle / sine) : turnBetween(E - S, elbow - S);
          } else {
            first = turnBetween(E - S, elbow - S);
          }

          first = limitArm(bones, upper, clampTurn(first, MaxTurn[upper]) * weight);
          turnBone(U, first);

          if (armLogs < 20 && arm && weight >= 0.99f && (leaned > 0.01f || shrugged > 0.05f || armLogs < 3)) {
            armLogs++;
            Logger::info(str::format("VR: NPC touch: his ", partName(p), " held: the elbow ",
              hinged ? "on its own axis" : "free (no axis yet)", ", the upper arm turned ", int(vrLength(first) * 57.3f),
              " degrees, the shoulder ", int(shrugged * 57.3f), ", the chest leans ", int(leaned * 57.3f)));
          }
          t.turn[upper] = first;

          VrVector3 joint = position(L);
          VrVector3 second = clampTurn(turnBetween(pointNow() - joint, target - joint), MaxTurn[lower]) * weight;
          turnBone(L, second);
          t.turn[lower] = second;
          claimed[upper] = claimed[lower] = true;
          return;
        }
      }

      Bone order[3];
      uint32_t count = 0;

      for (int32_t i = 2; i >= 0; i--)
        if (part.chain[i] != NoBone && bones.node[part.chain[i]] && !claimed[part.chain[i]])
          order[count++] = part.chain[i];

      for (uint32_t i = 0; i < count; i++) {
        Bone b = order[i];
        float share = i + 1 == count ? 1.0f : 0.4f;
        VrVector3 joint = position(bones.node[b]);
        VrVector3 turn = limitArm(bones, b, clampTurn(turnBetween(pointNow() - joint, target - joint) * share, MaxTurn[b]) * weight);
        turnBone(bones.node[b], turn);
        t.turn[b] = turn;
        claimed[b] = true;
      }
    }

    // 28/10: blows to give their parts, the next time their actor is seen
    struct Kick {
      uintptr_t actor = 0;
      VrVector3 at    = { };
      VrVector3 way   = { };
      float     angle = 0.0f;
    };

    Kick     g_kicks[8];
    uint32_t g_nextKick = 0;

    // 28/10: blunt blows, the ragdoll given their momentum once he is dead (within this long, s)
    struct Blow {
      uintptr_t actor = 0;
      VrVector3 at    = { };
      VrVector3 way   = { };
      float     speed = 0.0f;
      float     mass  = 0.0f;
      float     left  = 0.0f;
    };

    constexpr float BlowWaits     = 0.8f;
    // Its momentum given as an impulse this many times it (a hard blow bounces), to the bodies this near the blow (m),
    // at most this speed (m/s)
    constexpr float BlowBounce    = 1.6f;
    constexpr float BlowNear      = 0.35f;
    constexpr float BlowMostSpeed = 9.0f;
    // A blunt weapon stopped on the skin this long after its blow (s); any weapon slower than this (m/s)
    constexpr float ImpactFor     = 0.3f;
    constexpr float BlockSpeed    = 1.8f;
    constexpr float BladeThickness = 0.015f;

    Blow     g_blows[8];
    uint32_t g_nextBlow  = 0;
    float    g_impactFor = 0.0f;

    bool kicked(uintptr_t actor) {
      for (const Kick& k : g_kicks)
        if (k.actor == actor)
          return true;

      return false;
    }

    // 01/11: turns the actor's body heading (SetAngle Z) from blow torque
    void turnActor(uintptr_t actor, float turnDelta);

    // The part nearest each blow at this actor turned along it (as a slap)
    void giveKicks(uintptr_t actor, const Bones& bones, Touched& t) {
      for (Kick& k : g_kicks) {
        if (k.actor != actor)
          continue;

        uint32_t nearest = NoPart;
        float best = 1e9f;
        VrVector3 at = { };

        for (uint32_t p = 0; p < PartCount; p++) {
          if (!hasPart(bones, p))
            continue;

          VrVector3 a, b;
          segment(bones, p, a, b);
          VrVector3 q = closest(a, b, k.at);
          float distance = vrLength(q - k.at);

          if (distance < best) {
            best = distance;
            nearest = p;
            at = q;
          }
        }

        if (nearest != NoPart) {
          Bone pushed = Parts[nearest].pushed;
          VrVector3 lever = at - position(bones.node[pushed]);
          VrVector3 axis = cross(lever, unit(k.way));
          float axisLength = vrLength(axis);

          if (axisLength > 1e-4f) {
            // 28/10: a blunt blow (past a slap's) up to the bone's whole turn, half of it on the one above
            bool hard = k.angle > 0.35f;
            float most = MaxTurn[pushed] * (hard ? 1.0f : SlapShare);
            t.kick[pushed] = t.kick[pushed] + axis * (std::min(k.angle, most) / axisLength);
            muscleHit(t, pushed, std::min(k.angle, most));

            Bone above = Parts[nearest].chain[0] == pushed ? Parts[nearest].chain[1] : Parts[nearest].chain[0];

            if (hard && above != NoBone && bones.node[above]) {
              t.kick[above] = t.kick[above] + axis * (std::min(k.angle * 0.5f, MaxTurn[above]) / axisLength);
              muscleHit(t, above, std::min(k.angle * 0.5f, MaxTurn[above]));
            }

            // A hard blow shakes his trunk's muscles too
            if (hard) {
              muscleHit(t, Spine1, k.angle * 0.25f);
              muscleHit(t, Spine2, k.angle * 0.25f);
            }

            // 02/11 (user, Hard Bullet: hit him and he jolts, his head shakes, each part answers): the blow carried
            // through his skeleton, the weaker a bone's muscle the more it swings. His trunk struck: his head and neck
            // whip the other way (they lag behind the push), his arms swing; his head struck: his neck and chest
            // follow it; a limb struck: his chest jolts, his head nods
            {
              float strength = std::min(k.angle, most);
              VrVector3 push = unit(VrVector3 { k.way.x, k.way.y, k.way.z });
              VrVector3 lag  = cross(VrVector3 { 0.0f, 0.0f, 1.0f }, push * -1.0f);
              VrVector3 same = axis * (1.0f / axisLength);
              bool trunk = pushed == Spine || pushed == Spine1 || pushed == Spine2;
              bool headHit = pushed == Neck || pushed == Head;
              uint32_t given = 0;

              auto give = [&] (Bone b, const VrVector3& way, float gain) {
                if (b >= BoneCount || !bones.node[b] || vrLength(way) < 1e-4f)
                  return;

                float turn = std::min(strength * gain * (1.3f - t.muscle[b]), MaxTurn[b] * 0.8f);
                t.kick[b] = t.kick[b] + unit(way) * turn;
                given++;
              };

              musclesReady(t);

              if (trunk) {
                give(Neck, lag, 0.45f);
                give(Head, lag, 0.6f);
                give(LUpperArm, lag, 0.5f);
                give(RUpperArm, lag, 0.5f);
                give(LForearm, lag, 0.3f);
                give(RForearm, lag, 0.3f);
              } else if (headHit) {
                give(Head, same, 0.4f);
                give(Spine2, same, 0.2f);
                give(LUpperArm, lag, 0.25f);
                give(RUpperArm, lag, 0.25f);
              } else {
                give(Spine2, same, 0.15f);
                give(Neck, lag, 0.15f);
                give(Head, lag, 0.25f);
              }

              static uint32_t carriedLogs = 0;

              if (given && carriedLogs++ < 40)
                Logger::info(str::format("VR: NPC touch: the blow at his ", BoneNames[pushed], " (", int(strength * 57.3f),
                  " degrees) carried to ", given, " more bones (", trunk ? "his head whips back" : headHit ? "his neck follows"
                  : "his chest jolts", ")"));
            }

            // 01/11: lateral torque turns the actor's body heading (SetAngle Z)
            VrVector3 actorPos = read<VrVector3>(actor, VrGame::RefLocation);
            VrVector3 leverAcross = { k.at.x - actorPos.x, k.at.y - actorPos.y, 0.0f };
            VrVector3 wayAcross = unit(VrVector3 { k.way.x, k.way.y, 0.0f });
            const float u = VrGameUnitsPerMetre;
            float torqueZ = (leverAcross.x * wayAcross.y - leverAcross.y * wayAcross.x) / (0.20f * u);

            if (std::fabs(torqueZ) > 0.10f && k.angle >= 0.35f && !g_hands[0].held && !g_hands[1].held) {
              float turnDelta = std::clamp(torqueZ * k.angle * 0.40f, -0.55f, 0.55f);
              turnActor(actor, turnDelta);
            }

            if (g_logs++ < 60)
              Logger::info(str::format("VR: NPC touch: a blow kicks the ", BoneNames[pushed], " by ", int(std::min(k.angle, most) * 57.3f), " degrees"));
          }
        }

        k = Kick();
      }
    }

    // 28/10 (user: hold the head once cut off): a hand that let go for a cut, its grip kept from the physics grab this
    // long (s) and then given to it again, as a new press: it takes the part the game threw off by then
    std::chrono::steady_clock::time_point g_cutAt[2] = { };
    // 28/10 (user: the neck broken should dangle): the one whose neck broke, his head's body offered to those hands
    uintptr_t g_snapActor = 0;
    bool      g_snapHead[2] = { };
    // 28/10: the actor last cut and the bone of the part cut off
    uintptr_t g_cutActor = 0;
    // 28/10: each one's parts cut off already; when to look for the part cut off; blows that may kill
    struct CutParts {
      uintptr_t actor = 0;
      uint32_t  parts = 0;
    };

    CutParts g_cutParts[8];
    uint32_t g_nextCutParts = 0;
    float    g_cutSearch[3] = { };

    struct KillCut {
      uintptr_t actor = 0;
      int32_t   limb  = 0;
      VrVector3 at    = { };
      float     left  = 0.0f;
    };

    KillCut  g_killCuts[4];
    uint32_t g_nextKillCut = 0;
    // 28/10: the part cut off (its node) and when, for its skin
    uintptr_t g_cutNode = 0;
    uintptr_t g_cutVtable = 0;

    // 06/11 (a crash after loading a save, d3d9.dll+0xCD328: the part cut off two minutes ago freed, its memory still readable,
    // its vtable 0): alive only with the vtable it had when it was found
    bool cutNodeAlive() {
      if (!g_cutNode || !VrGameMemory::readableNow(g_cutNode, 0xB0)
       || *reinterpret_cast<const uintptr_t*>(g_cutNode) != g_cutVtable || !g_cutVtable) {
        g_cutNode = 0;
        return false;
      }

      return true;
    }
    float     g_cutScale = 1.0f;
    std::chrono::steady_clock::time_point g_cutNodeAt = { };
    char      g_cutBone[32] = { };
    VrVector3 g_cutAt3D = { };
    // 28/10: when the last cut was made
    std::chrono::steady_clock::time_point g_cutWhen = { };
    bool g_cutRegrip[2] = { };
    // 28/10: the hand held the part cut off (offered it); one holding another part takes what is in its palm
    bool g_cutOffer[2]  = { };
    // 28/10: the hand held another part of him (he died, or a part came off): his bone's body offered to it
    uintptr_t g_keepActor[2] = { };
    char      g_keepBone[2][32] = { };
    // 02/11: where on that bone the hand held him (its axes), the skin point the hand goes on holding
    VrVector3 g_keepPoint[2] = { };

    // 02/11 (user: killed while held he still jumps up; Hard Bullet's body goes limp): his ragdoll's speeds kept low
    // for a moment once he died held (the killing blow's push taken out of it)
    struct DeathCalm {
      uintptr_t actor = 0;
      float     left  = 0.0f;
      bool      logged = false;
    };

    DeathCalm g_deathCalm;

    // 02/11: what each hand's physics grab holds (form ids); the editor's fingers of the place a hand held him by as
    // he died
    uint32_t  g_handHoldsRef[2] = { };
    float     g_keepCurls[2][5] = { };
    float     g_keepShare[2]    = { };
    uint32_t  g_keepId[2]       = { };

    void keepHolding(uint32_t h, uintptr_t actor, uint32_t part);

    // 28/10: a person's part in the limb the game cuts off (GetKillingBlowLimb's numbers)
    bool partInLimb(uint32_t part, int32_t limb) {
      // 0 belly, 1 chest, 2 neck, 3 head, 4-6 the left arm, forearm, hand, 7-9 the right's, 10-12 the left thigh, leg,
      // foot, 13-15 the right's
      switch (limb) {
        case 1: case 2: return part == 2 || part == 3;
        case 3:         return part >= 4 && part <= 6;
        case 4:         return part == 5 || part == 6;
        case 5:         return part >= 7 && part <= 9;
        case 6:         return part == 8 || part == 9;
        case 7:         return part >= 10 && part <= 12;
        case 8:         return part == 11 || part == 12;
        case 9:         return part == 12;
        case 10:        return part >= 13 && part <= 15;
        case 11:        return part == 14 || part == 15;
        case 12:        return part == 15;
        default:        return false;
      }
    }
    // 02/11 (the log: the corpse 34 cm off the hand by the time it was taken, brought back up: a jump): sooner
    constexpr float CutRegripFirst  = 0.02f;  // s, the first press after a cut
    constexpr float CutRegripCycle  = 0.05f;  // s, a press again this often
    constexpr float CutRegripWindow = 1.5f;   // s

    void keepHolding(uint32_t h, uintptr_t actor, uint32_t part) {
      g_keepActor[h] = 0;

      if (h >= 2 || part >= PartCount)
        return;

      std::strncpy(g_keepBone[h], BoneNames[Parts[part].from], sizeof(g_keepBone[h]) - 1);
      g_keepBone[h][sizeof(g_keepBone[h]) - 1] = 0;
      g_keepActor[h] = actor;
      g_keepPoint[h] = g_hands[h].point;
      g_deathCalm = { actor, 1.0f, false };
      g_keepId[h]    = read<uint32_t>(actor, VrGame::FormId);
      g_keepShare[h] = g_holdShare[h];

      for (uint32_t f = 0; f < 5; f++)
        g_keepCurls[h][f] = g_holdCurls[h][f];

      vrStatsAdd(VrStatK::TouchGrabs);   // 06/12 round 12 (perf-0512)
      vrStatsEvent("npc_grab", str::format("hand=", h ? "right" : "left"));

      if (g_logs++ < 120)
        Logger::info(str::format("VR: NPC touch: the ", h ? "right" : "left", " hand goes on holding him by '", g_keepBone[h],
          "', its body offered once his ragdoll's"));
    }

    // 28/10: a part's name, a creature's bone past the person's parts
    const char* partName(uint32_t p) {
      return p < PartCount ? Parts[p].name : "creature's body";
    }

    void letGo(Hand& hand, uint32_t h, const char* why) {
      // 28/10 (user: holding him, he dies, I want to go on holding him): as a cut, the grip handed to the physics grab
      if (hand.held && (std::strcmp(why, "cut") == 0 || std::strcmp(why, "dead") == 0
                     || std::strcmp(why, "his neck broken") == 0)) {
        g_cutRegrip[h] = true;
        g_cutAt[h] = std::chrono::steady_clock::now();
      }

      static uint32_t letGoLogs = 0;

      if (hand.held && letGoLogs++ < 300)
        Logger::info(str::format("VR: NPC touch: the ", h ? "right" : "left", " hand lets go (", why, ")"));

      if (hand.held)
        hand.releasedAt = g_touchClock;

      hand.heldFor = 0.0f;

      hand.held = 0;
      hand.part = NoPart;
      hand.hasShown = false;
      hand.weight = 0.0f;
      hand.gripFor = 10.0f;
      hand.palmShare = 0.0f;
      hand.palmLogged = false;
      hand.faceOff = 0.0f;
      hand.chokeFor = 0.0f;
    }

    void freeBlade(const char* why) {
      g_lodgedPull = { };

      if (g_lodged.actor && g_logs++ < 60)
        Logger::info(str::format("VR: NPC touch: the blade comes out (", why, ")"));

      g_lodged = Lodged();
    }

    // How far a segment, this thick, must move to be out of the parts (none of the actor skipped)
    VrVector3 pushOut(VrSegment s, float thickness, uintptr_t skip) {
      VrVector3 total = { };

      for (uint32_t pass = 0; pass < 2; pass++) {
        for (uint32_t i = 0; i < g_capsuleCount; i++) {
          const Capsule& c = g_capsules[i];

          if (c.actor == skip)
            continue;

          VrSegmentClosest closeBy = vrSegmentClosest(s, VrSegment { c.a, c.b });
          float reach = c.radius + thickness;

          if (closeBy.distance >= reach)
            continue;

          VrVector3 p = along(s.a, s.b, closeBy.s);
          VrVector3 q = along(c.a, c.b, closeBy.t);
          VrVector3 off = p - q;
          float distance = vrLength(off);

          // From the bone's middle: out across it, level
          if (distance < 1e-3f) {
            off = cross(c.b - c.a, VrVector3 { 0.0f, 0.0f, 1.0f });
            distance = vrLength(off);

            if (distance < 1e-3f)
              continue;
          }

          VrVector3 move = off * ((reach - distance) / distance);
          s.a = s.a + move;
          s.b = s.b + move;
          total = total + move;
        }
      }

      return total;
    }

    // 19/11 (dual melee, MODWVR 1.1.6): the hand whose blade updateBlade follows (1 the right, 0 the left's second weapon), the player's place the last
    // frame (its blade's speed is against his own), and the LEFT blade's wound and last place, swapped in while it is followed
    uint32_t  g_bladeHand     = 1;
    VrVector3 g_bladeLastSelf = { };

    struct BladeState {
      Lodged    lodged;
      VrVector3 lodgedPull = { };
      bool      hadBlade   = false;
      VrVector3 lastBlade[2] = { };
      VrVector3 lastSelf   = { };
    };
    BladeState g_leftBlade;

    void swapBlade() {
      std::swap(g_lodged, g_leftBlade.lodged);
      std::swap(g_lodgedPull, g_leftBlade.lodgedPull);
      std::swap(g_hadBlade, g_leftBlade.hadBlade);
      std::swap(g_lastBlade[0], g_leftBlade.lastBlade[0]);
      std::swap(g_lastBlade[1], g_leftBlade.lastBlade[1]);
      std::swap(g_bladeLastSelf, g_leftBlade.lastSelf);
    }

    // The blade: in a wound, it slides along it; else, slow, it stops on them, or, thrust point first, it goes in
    void updateBlade(const VrNpcTouchHand& hand, float dt, VrNpcTouchResult& result) {
      const float u = VrGameUnitsPerMetre;
      VrSegment blade = { hand.bladeBase, hand.bladeTip };
      float length = vrLength(blade.b - blade.a);

      if (!hand.tracked || !hand.armed || length < 0.05f * u) {
        freeBlade("no blade");
        g_hadBlade = false;
        return;
      }

      // 31/10 (user: the right hand holding him jumps from side to side, the left one does not; the log: "the blunt
      // weapon stops on the skin, pushed out 11 cm" while it held): the fist of a hand that holds someone is not
      // pushed out of him (it overrode the hand shown where it holds, every frame)
      if (g_hands[g_bladeHand].held || g_creatureHold[g_bladeHand].actor) {
        g_hadBlade = false;
        return;
      }

      // 30/10 (user: running through someone with the knife in hand killed him, no thrust made): its speed against
      // the player's own
      VrVector3& lastSelf = g_bladeLastSelf;
      VrVector3 selfAt = player() ? read<VrVector3>(player(), VrGame::RefLocation) : VrVector3 { };
      VrVector3 selfMoved = g_hadBlade ? selfAt - lastSelf : VrVector3 { };
      lastSelf = selfAt;
      VrVector3 tipMotion = g_hadBlade ? (blade.b - g_lastBlade[1] - selfMoved) * (1.0f / (dt * u)) : VrVector3 { };
      VrVector3 from[2] = { g_lastBlade[0], g_lastBlade[1] };
      bool hadBlade = g_hadBlade;
      g_lastBlade[0] = blade.a;
      g_lastBlade[1] = blade.b;
      g_hadBlade = true;

      VrVector3 way = unit(blade.b - blade.a);

      if (g_lodged.actor) {
        const Capsule* wound = nullptr;

        for (uint32_t i = 0; i < g_capsuleCount; i++)
          if (g_capsules[i].actor == g_lodged.actor
           && (g_lodged.part < PartCount ? g_capsules[i].part == g_lodged.part : g_capsules[i].bone == g_lodged.bone))
            wound = &g_capsules[i];

        if (!wound) {
          freeBlade("he is out of reach");
          return;
        }

        VrGameRotation r = rotation(wound->bone);
        VrVector3 entry = position(wound->bone) + r * g_lodged.entry;
        VrVector3 into  = unit(r * g_lodged.way);
        // 30/10: as deep as the hand pushes it along the wound's line, down to the hilt; in harder the deeper, out
        // easier
        float deepest = std::max(length - HiltGap * u, 0.3f * length);
        float wanted = std::min(vrDot(blade.b - entry, into), deepest);

        // 06/12 (d3d9.vrStabStickCm; log 060259: blades out 5-6 frames after going in, the hand only 2.8-4 cm back): it stays at its depth
        // until the hand is pulled more than g_stabStickCm past it, then follows the rest of the pull
        if (g_stabStickCm > 0.0f && wanted < g_lodged.depth) {
          float stick = g_stabStickCm * 0.01f * u;
          float pulled = g_lodged.depth - wanted;

          if (pulled <= stick) {
            if (pulled > 0.01f * u && g_stickLogs < 40 && g_lodged.frames == 4) {
              g_stickLogs++;
              Logger::info(str::format("VR: Stab stick: the blade held in the wound while the hand pulls ", pulled / u * 100.0f, " cm (it comes out past ",
                g_stabStickCm, " cm; d3d9.vrStabStickCm)"));
            }

            wanted = g_lodged.depth;
          } else {
            wanted += stick;
          }
        }
        float before = g_lodged.depth;
        float ease = wanted > g_lodged.depth
          ? StuckIn * (1.0f + 0.5f * DeepResist * std::clamp(g_lodged.depth / deepest, 0.0f, 1.0f)) : StuckOut;
        // 03/11 (user: the claw slow to go in; the log: 1 to 1.5 cm behind the hand each frame): a claw's nails
        // follow the hand at once, in and out
        if (vrMeleeWeaponIsClaw())
          ease = 0.004f;

        g_lodged.depth += (wanted - g_lodged.depth) * (1.0f - std::exp(-dt / ease));

        // 30/10 (user: stick the knives in any part as Blade & Sorcery does; its pierce deep, once a stab): this deep
        // in the head (4 cm) or the neck (2 cm) it kills (x32 there), in the belly or the chest (10 cm) it hits again
        // (x2); an arm, a leg, a hand or a foot only its hit
        if (!g_lodged.deep && g_lodged.part <= 3) {
          // 05/11 (user: killing too fast; the log: three kills by the claw's nails alone): the head 8 cm, the neck 6 cm, a
          // claw's nails hit again there, they do not kill
          float deepAt = g_lodged.part == 3 ? 0.08f : g_lodged.part == 2 ? 0.06f : 0.10f;
          bool deadly = g_lodged.part >= 2 && !vrMeleeWeaponIsClaw();

          if (g_lodged.depth > deepAt * u) {
            g_lodged.deep = true;

            if (g_logs++ < 120)
              Logger::info(str::format("VR: NPC touch: the blade ", g_lodged.depth / u * 100.0f, " cm deep in the ",
                partName(g_lodged.part), deadly ? ": it kills him" : ": its hit again"));

            if (deadly) {
              killByStab(g_lodged.actor);
            } else if (g_lodged.struck) {
              result.stabbed     = true;
              result.stabFrom[0] = blade.a;
              result.stabFrom[1] = blade.b;
              result.stabTo[0]   = blade.a;
              result.stabTo[1]   = blade.b;
            }
          }
        }

        // Come in slowly, the hit once it is half the blade deep
        if (!g_lodged.struck && g_lodged.depth > StrikeDeep * length) {
          g_lodged.struck    = true;
          result.stabbed     = true;
          result.stabFrom[0] = blade.a;
          result.stabFrom[1] = blade.b;
          result.stabTo[0]   = blade.a;
          result.stabTo[1]   = blade.b;

          if (g_logs++ < 60)
            Logger::info(str::format("VR: NPC touch: the blade half way into the ", partName(g_lodged.part), " (",
              g_lodged.depth / u, " m): its hit"));
        }

        // 30/10 (the log: in a creature, out at once): its first frames
        if (g_lodged.frames++ < 4 && g_logs++ < 200)
          Logger::info(str::format("VR: NPC touch: stuck frame ", g_lodged.frames, ": the hand pushes it ", wanted / u * 100.0f,
            " cm in, it is ", g_lodged.depth / u * 100.0f, " cm; the tip ", vrLength(blade.b - entry) / u * 100.0f,
            " cm from the entry, the blade ", int(std::acos(std::clamp(vrDot(way, into), -1.0f, 1.0f)) * 57.3f),
            " degrees off the wound"));

        // Drawn back out of the skin (1.5 cm: a slow push's tremble does not take it out): free
        if (wanted <= -0.015f * u && g_lodged.depth < 0.005f * u) {
          // 19/11 (MODWVR's [Stab] fTug 0.4): pulled out fast, the blade tugs him a little towards the hand (0.4 x the pull's
          // speed x 0.1 s, at most 15 cm), as the wound lets go. d3d9.vrStabTug
          float pull = -vrDot(tipMotion, into);

          if (g_stabTug && pull > 0.6f && !vrNpcTouchIsDead(g_lodged.actor)) {
            float tug = std::min(0.4f * pull * 0.1f, 0.15f);
            vrNpcTouchStagger(g_lodged.actor, into * -1.0f, tug, entry);

            vrStatsAdd(VrStatK::TouchPulled);   // 06/12 round 12 (perf-0512)

            if (g_logs++ < 120)
              Logger::info(str::format("VR: Stab tug: the blade pulled out at ", pull, " m/s: he is tugged ", tug * 100.0f, " cm towards the hand"));
          }

          freeBlade(str::format("pulled out after ", g_lodged.frames, " frames, the hand ", wanted / u * 100.0f, " cm in").c_str());
          return;
        }

        g_lodged.depth = std::max(g_lodged.depth, 0.0f);

        // Its way: the hand's, within the cone about the wound's line (closed once it is deep)
        float shortDepth = (length < SwordFrom * u ? ShortDagger : ShortSword) * u;
        float cone = WobbleMost * std::max(1.0f - g_lodged.depth / shortDepth, 0.0f);
        float off = std::acos(std::clamp(vrDot(way, into), -1.0f, 1.0f));
        VrVector3 shown = way;

        // 30/10 (the log: the wrist turned 16 to 25 degrees off the wound, torn out): past the cone the wound's line
        // follows the blade at most this fast (the blade cuts its way), the hand less far off
        if (off > cone) {
          constexpr float CarveRate = 0.8f;   // radians a second
          VrVector3 side = way - into * vrDot(way, into);
          float step = std::min(off - cone, CarveRate * dt);

          if (vrLength(side) > 1e-4f && step > 0.0f) {
            into = unit(into * std::cos(step) + unit(side) * std::sin(step));
            g_lodged.way = vrTranspose(r) * into;
            off = std::acos(std::clamp(vrDot(way, into), -1.0f, 1.0f));
          }
        }

        if (off > cone) {
          VrVector3 side = way - into * vrDot(way, into);
          shown = vrLength(side) > 1e-4f ? unit(into * std::cos(cone) + unit(side) * std::sin(cone)) : into;
        }

        // The blade through the entry, its tip that deep along it: the hand turned (about its grip) and moved there
        VrVector3 tip = entry + shown * g_lodged.depth;

        // 30/10 (Blade & Sorcery's skewer): its tip out of the part on the far side, its hit again, once
        if (!g_lodged.skewered && g_lodged.struck && g_lodged.depth > 0.05f * u
         && vrLength(tip - closest(wound->a, wound->b, tip)) > wound->radius) {
          g_lodged.skewered  = true;
          result.stabbed     = true;
          result.stabFrom[0] = blade.a;
          result.stabFrom[1] = blade.b;
          result.stabTo[0]   = blade.a;
          result.stabTo[1]   = blade.b;
          Logger::info(str::format("VR: NPC touch: the blade through the ", partName(g_lodged.part), " and out: its hit again"));
        }
        VrVector3 grip = hand.palm;
        VrVector3 shift = tip - (grip + turnedAs(blade.b - grip, way, shown));
        g_lodgedPull = shift * -1.0f;

        // 30/10 (the log: thrusts torn out at once, the hand going on past the hilt): only the hand that far aside
        // of the blade tears it out
        // 03/11: a claw's nails hold on (he is pulled along); only a hand 80 cm aside tears them out
        if (vrLength(shift - shown * vrDot(shift, shown)) > (vrMeleeWeaponIsClaw() ? 0.8f : TornOut) * u) {
          freeBlade("torn out, the hand too far aside");
          return;
        }

        result.moved[1] = true;
        result.shift[1] = shift;

        if (vrDot(way, shown) < 0.99999f) {
          result.turned[1]   = true;
          result.palmFrom[1] = way;
          result.palmTo[1]   = shown;
        }

        result.sliding  = std::clamp(std::fabs(g_lodged.depth - before) / (0.01f * u), 0.0f, 1.0f);
        result.depth    = std::max(g_lodged.depth / u, 0.001f);

        g_lodged.bleed += dt;

        if (g_lodged.bleed >= BleedEvery) {
          g_lodged.bleed = 0.0f;
          bleed(g_lodged.actor);
        }

        return;
      }

      float tipSpeed = vrLength(tipMotion);
      bool blunt = vrMeleeWeaponIsBlunt();

      for (uint32_t i = 0; !blunt && i < g_capsuleCount; i++) {
        const Capsule& c = g_capsules[i];
        VrSegmentClosest closeBy = vrSegmentClosest(blade, VrSegment { c.a, c.b });

        // 03/11: a claw's tips caught at the skin drawn (2.5 cm out of the part's shape)
        if (closeBy.distance >= c.radius + (vrMeleeWeaponIsClaw() ? 0.025f * u : 0.0f))
          continue;

        // Thrust in point first: in the wound; 28/10: or pushed in slowly, the point first on the skin
        float forward = vrDot(tipMotion, way);
        VrVector3 axisPoint = closest(c.a, c.b, blade.b);
        float straightIn = vrDot(way, unit(axisPoint - blade.b));
        // 30/10: Blade & Sorcery's pierce: fast and within 35 degrees of the blade, or pushed point first
        // 03/11 (user: the claws to go in as the knife): the nails in from a stroke within 50 degrees of them
        bool thrust = forward > (g_easyStab ? EasyThrustSpeed : ThrustSpeed)
          && forward > (vrMeleeWeaponIsClaw() ? 0.64f : g_easyStab ? EasyThrustAlong : ThrustAlong) * tipSpeed;
        bool pushed = forward > PushIn && straightIn > (g_easyStab ? EasyPushStraight : PushStraight);

        // 03/11 (user: the claw must go in from its start; the log: in already 2 to 8 cm deep, only once half the
        // nails were past the skin): a claw's nails catch as soon as their tips are in the skin, pushed point first
        // more loosely, and go in from there as the hand pushes
        bool claw = vrMeleeWeaponIsClaw();
        // 03/11 (user: still slow to go in, touching it must go in): the clothes and the skin drawn lie outside the
        // part's shape; a claw's tips caught this far out of it
        float skinRadius = c.radius + (claw ? 0.025f * u : 0.0f);
        bool tipIn = vrLength(blade.b - closest(c.a, c.b, blade.b)) < skinRadius;

        // 03/11 (user: slow to stick in; touching the skin it must go in at once): any touch of the tips forward
        if (claw)
          pushed = forward > 0.03f && straightIn > 0.0f;

        if (hadBlade && (claw ? tipIn : closeBy.s > 0.5f) && (thrust || pushed)) {
          // Where it went in: back along it from the tip to the part's skin
          VrVector3 entry = blade.b;

          for (float back = 0.0f; back < length; back += 0.01f * u) {
            VrVector3 p = blade.b - way * back;
            entry = p;

            if (vrLength(p - closest(c.a, c.b, p)) >= skinRadius)
              break;
          }

          VrGameRotation r = rotation(c.bone);
          g_lodged.actor = c.actor;
          g_lodged.part  = c.part;
          g_lodged.bone  = c.bone;
          g_lodged.entry = vrTranspose(r) * (entry - position(c.bone));
          g_lodged.way   = vrTranspose(r) * way;
          // 28/10: in only as far as the tip went (a slow push: its tip), the wound taking it deeper as it is pushed
          g_lodged.depth  = std::clamp(vrDot(blade.b - entry, way), 0.0f, std::max(length - HiltGap * u, 0.3f * length));

          // 03/11: a claw's as deep as its tips are (it follows the hand at once from there)
          g_lodged.bleed  = 0.0f;
          g_lodged.struck = thrust;

          vrWoundAdd(c.actor, c.bone, entry, way, way * 0.0f, 0.016f, 1.4f);
          vrBleedAdd(c.actor, c.bone, entry);
          // 10/11 (co-op): the stab's hole and its bleeding on his copy too
          vrNetNoteWound(1, c.actor, c.bone, entry, way, way * 0.0f, 0.016f, 1.4f);
          vrNetNoteWound(3, c.actor, c.bone, entry, VrVector3 { }, VrVector3 { }, 0.0f, 0.0f);

          // 03/11 (user: the claw's, the knife's sound as in the game): as it goes in
          vrMeleeHitSound(c.actor);
          // 03/11 (user: the claw throws them, it must only stick in): no push from a claw's nails
          if (!claw)
            vrNpcTouchKick(c.actor, entry, way, thrust ? 0.2f : 0.08f);

          // A thrust's hit at once; pushed in slowly, once it is half the blade deep
          if (thrust) {
            result.stabbed     = true;
            result.stabFrom[0] = from[0];
            result.stabFrom[1] = from[1];
            result.stabTo[0]   = blade.a;
            result.stabTo[1]   = blade.b;
          }

          if (g_logs++ < 60)
            Logger::info(str::format("VR: NPC touch: the ", vrMeleeWeaponIsClaw() ? "claw's nails go" : "blade goes",
              " into the ", partName(c.part), thrust ? " thrust at " : " pushed at ",
              forward, " m/s, ", g_lodged.depth / u, " m deep", g_easyStab ? " (easy stab, MODWVR's)" : ""));

          return;
        }
      }

      // 28/10 (user: not into the NPC): slow it stops on them, a blunt one also just after its blow (the impact); a fast
      // swing goes through to hit
      if (tipSpeed < BlockSpeed || (blunt && g_impactFor > 0.0f)) {
        VrVector3 push = pushOut(blade, BladeThickness * u, 0);

        // 28/10 (user: the knife slides): an edged one on it point first back along itself, the tip where it was aimed
        float pushLength = vrLength(push);
        float back = pushLength > 1e-4f ? -vrDot(push * (1.0f / pushLength), way) : 0.0f;

        if (!blunt && back > 0.3f)
          push = way * -(pushLength / back);

        if (vrLength(push) > 0.002f * u && vrLength(push) < 0.5f * u) {
          result.moved[1] = true;
          result.shift[1] = push;

          static uint32_t blockLogs = 0;
          vrStatsAdd(VrStatK::TouchSkinFixes);   // 06/12 round 12 (perf-0512): kept out of the skin

          if (blockLogs++ % 600 == 0)
            Logger::info(str::format("VR: NPC touch: the ", blunt ? "blunt weapon" : "blade", " stops on the skin, pushed out ",
              vrLength(push) / u, " m", g_impactFor > 0.0f ? " (the blow's impact)" : ""));
        }
      }
    }

  }


  void vrNpcTouchConfigure(bool enabled) {
    g_enabled = enabled;
    Logger::info(enabled ? "VR: NPC touch: on (the hands and the blades stop on the NPCs and push their bones; a fast hand shoves; the grip takes a part; a thrust blade stays in)"
                         : "VR: NPC touch: off (d3d9.vrNpcTouch)");
  }


  bool vrNpcTouchGripForGrab(uint32_t hand, bool grip, bool holding) {
    if (hand >= 2 || !g_cutRegrip[hand])
      return grip;

    // 28/10 (user: cutting the head held, it must stay in that hand): after a cut, as long as the grip is held, it is
    // pressed again and again (the part comes a moment later, and may fly), until the hand holds it or a while went by
    float since = std::chrono::duration<float>(std::chrono::steady_clock::now() - g_cutAt[hand]).count();

    if (!grip || holding || since >= CutRegripWindow) {
      g_cutRegrip[hand] = false;
      return grip;
    }

    if (since < CutRegripFirst)
      return false;

    return std::fmod(since - CutRegripFirst, CutRegripCycle) >= CutRegripCycle * 0.4f;
  }


  namespace {
    using CutCollisionBodyFn = uintptr_t (__fastcall*)(uintptr_t collision, void* unused);

    // A node's moving Havok body (hkpRigidBody), or 0
    uintptr_t movingBody(uintptr_t node) {
      uintptr_t collision = read<uintptr_t>(node, VrGame::ObjectCollision);
      uintptr_t bhk = collision ? reinterpret_cast<CutCollisionBodyFn>(VrGame::CollisionObjectGetBody)(collision, nullptr) : 0;
      uintptr_t body = bhk ? read<uintptr_t>(bhk, VrGame::RefObjectHavok) : 0;
      return body && read<uint8_t>(body, VrGame::BodyMotionType) != VrGame::MotionKeyframed
          && read<uint8_t>(body, VrGame::BodyMotionType) != VrGame::MotionFixed ? body : 0;
    }

    // 02/11 (user: bring Hard Bullet's physics: its NPCs are ragdolls whose bones are physical bodies): the Havok
    // bodies a live NPC has under his skeleton, read only (their node, motion type), logged when one is taken
    void logLiveBodies(uintptr_t node, uint32_t depth, std::string& line, uint32_t& count) {
      if (!node || depth > 40 || count >= 40)
        return;

      uintptr_t collision = read<uintptr_t>(node, VrGame::ObjectCollision);
      uintptr_t bhk = collision ? reinterpret_cast<CutCollisionBodyFn>(VrGame::CollisionObjectGetBody)(collision, nullptr) : 0;
      uintptr_t body = bhk ? read<uintptr_t>(bhk, VrGame::RefObjectHavok) : 0;

      if (body) {
        const char* name = read<const char*>(node, VrGame::ObjectName);
        // 02/11 (no ragdoll controller on a live NPC): the bone's own joints, from its bhk body's fields
        uint32_t ragdollJoints = 0, hingeJoints = 0;
        std::string at;

        for (uint32_t o = 0; VrGameMemory::readable(bhk, 0x40) && o < 0x40; o += 4) {
          uintptr_t v = read<uintptr_t>(bhk, o);

          // 23/11 (as impactKind's crash: a float taken for a pointer, the cached readable() said yes): asked of the system now, aligned
          if (v < 0x10000 || (v & 3) || !VrGameMemory::readableNow(v, 0x20))
            continue;

          auto kind = [&] (uintptr_t w) { uintptr_t vt = w >= 0x10000 && !(w & 3) && VrGameMemory::readableNow(w, 4) ? read<uintptr_t>(w, 0) : 0;
            return vt == 0x010C8BEC ? 1 : vt == 0x010C5CE4 ? 2 : 0; };

          if (int k = kind(v)) {
            (k == 1 ? ragdollJoints : hingeJoints)++;
            at += str::format(" +", std::hex, o, std::dec);
          }

          for (uint32_t q = 0; VrGameMemory::readable(v, 0x20) && q < 0x20; q += 4)
            if (int k = kind(read<uintptr_t>(v, q))) {
              (k == 1 ? ragdollJoints : hingeJoints)++;
              at += str::format(" +", std::hex, o, "->+", q, std::dec);
            }
        }

        line += str::format(count ? ", " : "", name ? name : "?", " (motion ", uint32_t(read<uint8_t>(body, VrGame::BodyMotionType)),
          ragdollJoints || hingeJoints ? str::format(", joints ragdoll ", ragdollJoints, " hinge ", hingeJoints, " at", at) : std::string(),
          ")");
        count++;
      }

      uintptr_t asNode = vrGameAsNode(node);

      if (!asNode)
        return;

      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t childCount = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < childCount; i++)
        logLiveBodies(children[i], depth + 1, line, count);
    }

    void probeLiveBodies(uintptr_t actor) {
      static uint32_t probes = 0;

      if (probes >= 6)
        return;

      probes++;
      uintptr_t root = slot<Get3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr);
      std::string line;
      uint32_t count = 0;
      logLiveBodies(root, 0, line, count);
      Logger::info(str::format("VR: NPC touch probe: a live NPC taken has ", count, " Havok bodies: ", line));

      // 02/11 (static analysis, C:\src\fnv-re\ragdoll_findings.md): his bhkRagdollController at Actor+0xAC (vtable
      // 0x10C4DDC), its drive mode (+0x0C), driving (+0x41), hit reaction (+0x28C/+0x28D), its hkaRagdollInstance
      // (+0x48, vtable 0x10CB830): bodies (+0x08, count +0x0C), constraints (+0x14, count +0x18), each in the world
      // when its owner (+0x08) is set. Read only.
      // 23/11 (as impactKind's crash: fields scanned for a vtable, a float taken for a pointer): asked of the system now, aligned
      auto ok = [] (uintptr_t at, size_t n) { return at >= 0x10000 && !(at & 3) && VrGameMemory::readableNow(at, n); };
      uintptr_t ctrl = ok(actor + 0xAC, 4) ? read<uintptr_t>(actor, 0xAC) : 0;

      if (!ok(ctrl, 0x2C0) || read<uintptr_t>(ctrl, 0) != 0x010C4DDC) {
        // 02/11 (the log: none at Actor+0xAC): looked for by its vtable in his fields, his process's (Actor+0x68) and
        // one pointer deeper in each, the offsets logged
        std::string found;
        uintptr_t first = 0;
        auto scan = [&] (uintptr_t base, uint32_t size, const char* name) {
          for (uint32_t o = 0; ok(base, size) && o < size; o += 4) {
            uintptr_t v = read<uintptr_t>(base, o);

            if (ok(v, 4) && read<uintptr_t>(v, 0) == 0x010C4DDC) {
              found += str::format(" ", name, "+", std::hex, o, std::dec);
              first = first ? first : v;
            }

            for (uint32_t q = 0; ok(v, 0x40) && q < 0x40; q += 4) {
              uintptr_t w = read<uintptr_t>(v, q);

              if (ok(w, 4) && read<uintptr_t>(w, 0) == 0x010C4DDC) {
                found += str::format(" ", name, "+", std::hex, o, "->+", q, std::dec);
                first = first ? first : w;
              }
            }
          }
        };

        scan(actor, 0x200, "actor");
        uintptr_t process = ok(actor + 0x68, 4) ? read<uintptr_t>(actor, 0x68) : 0;
        scan(process, 0x400, "process");
        // The 3D model's root (the store at 0x87E38D is on the object Load3D returns)
        scan(root, 0x200, "root");

        // 02/11 (0x87E227: Load3D looks the ragdoll up among a node's extra data, 0x4ADE00): every node's extra data
        // (NiObjectNET +0x10 the list, +0x14 its count), the controller's vtable looked for there
        std::function<void(uintptr_t, uint32_t)> walk = [&] (uintptr_t node, uint32_t depth) {
          if (!ok(node, 0x18) || depth > 40)
            return;

          uintptr_t extra = read<uintptr_t>(node, 0x10);
          uint16_t extraCount = read<uint16_t>(node, 0x14);

          for (uint32_t i = 0; extraCount < 64 && i < extraCount && ok(extra + i * 4, 4); i++) {
            uintptr_t e = read<uintptr_t>(extra, i * 4);

            if (ok(e, 4) && read<uintptr_t>(e, 0) == 0x010C4DDC) {
              const char* name = read<const char*>(node, VrGame::ObjectName);
              found += str::format(" extra data ", i, " of '", name ? name : "?", "'");
              first = first ? first : e;
            }
          }

          uintptr_t asNode = vrGameAsNode(node);

          if (!asNode)
            return;

          auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
          uint16_t childCount = read<uint16_t>(asNode, VrGame::NodeChildCount);

          for (uint16_t i = 0; children && i < childCount; i++)
            walk(children[i], depth + 1);
        };

        walk(root, 0);

        Logger::info(str::format("VR: NPC touch probe: Actor+0xAC holds ", std::hex, ctrl, std::dec,
          ", not the controller; found by its vtable at:", found.empty() ? std::string(" nowhere") : found));

        if (!first)
          return;

        ctrl = first;
      }

      uintptr_t vtable = read<uintptr_t>(ctrl, 0);
      uintptr_t inst   = read<uintptr_t>(ctrl, 0x48);
      std::string text = str::format("VR: NPC touch probe: ragdoll controller vtable ", std::hex, vtable,
        vtable == 0x010C4DDC ? " (bhkRagdollController)" : " (NOT the one expected)", std::dec,
        ", mode ", read<uint32_t>(ctrl, 0x0C), ", driving ", uint32_t(read<uint8_t>(ctrl, 0x41)),
        ", hit reaction ", uint32_t(read<uint8_t>(ctrl, 0x28C)), "/", uint32_t(read<uint8_t>(ctrl, 0x28D)));

      if (ok(inst, 0x30)) {
        uintptr_t ivt = read<uintptr_t>(inst, 0);
        uintptr_t bodies = read<uintptr_t>(inst, 0x08);
        uint32_t bodyCount = read<uint32_t>(inst, 0x0C);
        uintptr_t joints = read<uintptr_t>(inst, 0x14);
        uint32_t jointCount = read<uint32_t>(inst, 0x18);
        uint32_t motions[8] = { };
        uint32_t owned = 0;

        for (uint32_t i = 0; bodyCount < 64 && i < bodyCount && ok(bodies + i * 4, 4); i++) {
          uintptr_t body = read<uintptr_t>(bodies, i * 4);

          if (ok(body, 0xF0))
            motions[read<uint8_t>(body, VrGame::BodyMotionType) & 7]++;
        }

        for (uint32_t i = 0; jointCount < 64 && i < jointCount && ok(joints + i * 4, 4); i++) {
          uintptr_t joint = read<uintptr_t>(joints, i * 4);

          if (ok(joint, 0x10) && read<uintptr_t>(joint, 0x08))
            owned++;
        }

        text += str::format("; ragdoll instance vtable ", std::hex, ivt, ivt == 0x010CB830 ? " (hkaRagdollInstance)" : " (NOT expected)",
          std::dec, ", ", bodyCount, " bodies (motion 1 dynamic: ", motions[1], ", 4 keyframed: ", motions[4], ", 5 fixed: ",
          motions[5], "), ", jointCount, " constraints, ", owned, " of them in the world");
      } else {
        text += "; no ragdoll instance at +0x48";
      }

      Logger::info(text);
    }

    // The nearest "DismemberedLimb" node to a point under a node
    void findThrownOff(uintptr_t node, uint32_t depth, const VrVector3& at, uintptr_t& best, float& bestDistance,
        uint32_t& visited) {
      if (!node || depth > 40 || visited > 300000)
        return;

      visited++;
      const char* name = read<const char*>(node, VrGame::ObjectName);

      if (name && std::strncmp(name, "DismemberedLimb", 15) == 0) {
        float distance = vrLength(position(node) - at);

        if (distance < bestDistance) {
          bestDistance = distance;
          best = node;
        }

        return;
      }

      uintptr_t asNode = vrGameAsNode(node);

      if (!asNode)
        return;

      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t count = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < count; i++)
        findThrownOff(children[i], depth + 1, at, best, bestDistance, visited);
    }

    // Its bone of that name's body, else its first moving body
    uintptr_t partBody(uintptr_t node, const char* bone, uint32_t depth) {
      if (!node || depth > 20)
        return 0;

      const char* name = read<const char*>(node, VrGame::ObjectName);

      if (bone && name && std::strcmp(name, bone) == 0)
        if (uintptr_t body = movingBody(node))
          return body;

      uintptr_t asNode = vrGameAsNode(node);

      if (asNode) {
        auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
        uint16_t count = read<uint16_t>(asNode, VrGame::NodeChildCount);

        for (uint16_t i = 0; children && i < count; i++)
          if (uintptr_t body = partBody(children[i], bone, depth + 1))
            return body;
      }

      return bone ? 0 : movingBody(node);
    }

    uintptr_t g_loggedOffer = 0;
  }


  namespace {
    // 16/11: the actor last cut still a live reference (its vtable's Get3D in the game; a reference's form type), else let go
    bool cutActorAlive() {
      if (g_cutActor && callable(g_cutActor, VrGame::RefGet3DSlot) && vrNetFormIsReference(reinterpret_cast<const void*>(g_cutActor)))
        return true;
      if (g_cutActor) {
        static uint32_t said = 0;
        if (said++ < 20)
          Logger::warn(str::format("VR: NPC touch: the actor last cut (", std::hex, g_cutActor, std::dec, ") is gone (freed): let go"));
        g_cutActor = 0;
        g_cutNode = 0;
      }
      return false;
    }

    void findCutNode() {
      if (!g_cutActor)
        return;

      // 16/11 (crash 12:20:49, d3d9.dll+122143 reading 0x1EC: g_cutActor's vtable 0x1C: the actor cut was freed meanwhile,
      // a PvP bot removed by NVCoop's respawn / round reset): checked before its Get3D, let go when it is gone
      if (!cutActorAlive())
        return;

      uintptr_t best = 0;
      float bestDistance = 3.0f * VrGameUnitsPerMetre;
      uint32_t visited = 0;
      uintptr_t root = slot<Get3DFn>(g_cutActor, VrGame::RefGet3DSlot)(g_cutActor, nullptr);
      findThrownOff(root, 0, g_cutAt3D, best, bestDistance, visited);

      if (!best && VrGameMemory::readable(VrGame::WorldSceneGraph, sizeof(uintptr_t))) {
        visited = 0;
        findThrownOff(*reinterpret_cast<const uintptr_t*>(VrGame::WorldSceneGraph), 0, g_cutAt3D, best, bestDistance, visited);
      }

      if (best && best != g_cutNode) {
        g_cutNode   = best;
        g_cutVtable = *reinterpret_cast<const uintptr_t*>(best);
        g_cutNodeAt = std::chrono::steady_clock::now();
      }
    }
  }


  namespace {
    void ragdollBodies(uintptr_t node, uint32_t depth, uintptr_t* bodies, uint32_t& count);

    // 11/11 (co-op, parts glitching; the 22:00 cut probe: the part cut off hangs under his root as 'DismemberedLimb10
    // RightLeg1' with bodies of its own): his own bodies first, those of the parts cut off him after (pieces = true), so a
    // body's place in the list (a hand's hold, a corpse's first four sent where they lie) is the same in both games
    // whichever slot of his root the game hung a piece in
    void ragdollBodiesHisFirst(uintptr_t node, uint32_t depth, uintptr_t* bodies, uint32_t& count, bool pieces, bool inPiece) {
      if (!node || depth > 40 || count >= 32)
        return;

      if (depth > 0 && !inPiece) {
        const char* name = read<const char*>(node, VrGame::ObjectName);
        inPiece = name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 16) && std::strncmp(name, "DismemberedLimb", 15) == 0;

        // His own first: a piece's subtree left for the second pass
        if (inPiece && !pieces)
          return;
      }

      if (inPiece == pieces) {
        if (uintptr_t body = movingBody(node))
          bodies[count++] = body;
      }

      uintptr_t asNode = vrGameAsNode(node);

      if (!asNode)
        return;

      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t childCount = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < childCount; i++)
        ragdollBodiesHisFirst(children[i], depth + 1, bodies, count, pieces, inPiece);
    }
  }


  bool vrNpcTouchAnyoneNear(const VrVector3& from, float within) {
    uintptr_t self = player();

    if (!g_enabled || !self || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
     || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
      return false;

    const float u = VrGameUnitsPerMetre;
    auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
    auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

    for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end; i++) {
      uintptr_t actor = actors[i];

      if (!actor || actor == self || !(slot<IsActorFn>(actor, VrGame::RefIsActorSlot)(actor, nullptr) & 0xFF))
        continue;

      VrVector3 location = read<VrVector3>(actor, VrGame::RefLocation);

      if (vrLength(location - from) > within * u + 2.0f * u)
        continue;

      // His bones (dead or alive, a creature's too) near
      uintptr_t root = slot<Get3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr);
      uintptr_t node = root ? vrGameAsNode(root) : 0;

      for (const char* name : { "Bip01 Spine2", "Bip01 Spine", "Bip01 Head", "Bip01 Pelvis", "Bip01 L Hand", "Bip01 R Hand" }) {
        uintptr_t bone = node ? vrFindGameObject(node, name, SkeletonDepth) : 0;

        if (bone && vrLength(position(bone) - from) < within * u)
          return true;
      }
    }

    return false;
  }


  bool vrNpcTouchBladeIn(uintptr_t& actor, uintptr_t& bone) {
    actor = bone = 0;

    if (!g_lodged.actor)
      return false;

    for (uint32_t i = 0; i < g_capsuleCount; i++) {
      if (g_capsules[i].actor == g_lodged.actor && g_capsules[i].part == g_lodged.part) {
        actor = g_lodged.actor;
        bone  = g_capsules[i].bone;
        return bone != 0;
      }
    }

    return false;
  }


  void vrNpcTouchLetBladeGo() {
    freeBlade("left in him");
  }


  uint32_t vrNpcTouchRagdollBodies(void* reference, void** bodies, uint32_t most) {
    uintptr_t ref = reinterpret_cast<uintptr_t>(reference);

    // 28/10 (a crash: a reference freed, its vtable nought): its vtable read first
    if (!ref || !bodies || !VrGameMemory::readable(ref, 0x10))
      return 0;

    uintptr_t vtable = read<uintptr_t>(ref, 0);

    if (vtable < 0x00400000 || !VrGameMemory::readable(vtable, VrGame::RefGet3DSlot + sizeof(uintptr_t)))
      return 0;

    uintptr_t root = slot<Get3DFn>(ref, VrGame::RefGet3DSlot)(ref, nullptr);
    uintptr_t found[32] = { };
    uint32_t count = 0;
    // 11/11: his own bodies first, the parts cut off him after (the same places in both games)
    ragdollBodiesHisFirst(root, 0, found, count, false, false);
    uint32_t his = count;
    ragdollBodiesHisFirst(root, 0, found, count, true, false);
    count = std::min(count, most);

    if (count > his) {
      static uint32_t logs = 0;

      if (logs++ < 10)
        Logger::info(str::format("VR: NPC touch: a body's ", his, " ragdoll bodies listed before the ", count - his,
          " of the parts cut off him (the same order in both games)"));
    }

    for (uint32_t i = 0; i < count; i++)
      bodies[i] = reinterpret_cast<void*>(found[i]);

    return count;
  }


  bool vrNpcTouchKeptPoint(uint32_t hand, VrVector3& world) {
    // 02/11 (user: held by the left hand and killed, he dies limp and stays in the hand): the skin point the hand held
    if (hand >= 2 || !g_keepActor[hand] || g_cutOffer[hand])
      return false;

    if (!callable(g_keepActor[hand], VrGame::RefGet3DSlot))
      return false;

    uintptr_t root = slot<Get3DFn>(g_keepActor[hand], VrGame::RefGet3DSlot)(g_keepActor[hand], nullptr);
    uintptr_t node = root ? vrGameAsNode(root) : 0;
    uintptr_t bone = node ? vrFindGameObject(node, g_keepBone[hand], SkeletonDepth) : 0;

    if (!bone)
      return false;

    world = position(bone) + rotation(bone) * g_keepPoint[hand];
    return true;
  }


  void* vrNpcTouchCutBody(uint32_t hand) {
    // 28/10 (user: holding him when he dies, go on holding him): the body of the bone the hand held, once dynamic (not
    // for a hand offered the part cut off)
    if (hand < 2 && g_keepActor[hand] && !g_cutOffer[hand]) {
      if (!g_cutRegrip[hand]) {
        g_keepActor[hand] = 0;
        return nullptr;
      }

      if (!callable(g_keepActor[hand], VrGame::RefGet3DSlot)) {
        g_keepActor[hand] = 0;
        return nullptr;
      }

      uintptr_t root = slot<Get3DFn>(g_keepActor[hand], VrGame::RefGet3DSlot)(g_keepActor[hand], nullptr);
      uintptr_t node = root ? vrGameAsNode(root) : 0;
      uintptr_t bone = node ? vrFindGameObject(node, g_keepBone[hand], SkeletonDepth) : 0;
      return bone ? reinterpret_cast<void*>(movingBody(bone)) : nullptr;
    }

    // 28/10: his neck broken, his head as his ragdoll's (once it is his ragdoll's, dynamic)
    if (hand < 2 && g_snapHead[hand]) {
      if (!g_cutRegrip[hand] || !g_snapActor) {
        g_snapHead[hand] = false;
        return nullptr;
      }

      if (!callable(g_snapActor, VrGame::RefGet3DSlot)) {
        g_snapHead[hand] = false;
        return nullptr;
      }

      uintptr_t root = slot<Get3DFn>(g_snapActor, VrGame::RefGet3DSlot)(g_snapActor, nullptr);
      uintptr_t node = root ? vrGameAsNode(root) : 0;
      uintptr_t head = node ? vrFindGameObject(node, "Bip01 Head", SkeletonDepth) : 0;
      return head ? reinterpret_cast<void*>(movingBody(head)) : nullptr;
    }

    if (hand >= 2 || !g_cutActor || g_cutBone[0] == 0)
      return nullptr;

    // 28/10 (the log: never impaled since): the part thrown off looked for after any cut (what the blade's thrust
    // impales), for 3 s or until found, whichever hand asks; for the hand holding it again, each time
    auto now = std::chrono::steady_clock::now();
    bool regrip = g_cutRegrip[hand] && g_cutOffer[hand];
    bool fresh  = now - g_cutWhen < std::chrono::seconds(3) && !(g_cutNode && g_cutNodeAt > g_cutWhen);

    if (!regrip && !fresh)
      return nullptr;

    if (!cutActorAlive())
      return nullptr;

    uintptr_t best = 0;
    float bestDistance = 3.0f * VrGameUnitsPerMetre;
    uint32_t visited = 0;
    uintptr_t root = slot<Get3DFn>(g_cutActor, VrGame::RefGet3DSlot)(g_cutActor, nullptr);
    findThrownOff(root, 0, g_cutAt3D, best, bestDistance, visited);

    // The whole world only for the hand holding it again (a long walk)
    if (!best && regrip && VrGameMemory::readable(VrGame::WorldSceneGraph, sizeof(uintptr_t))) {
      visited = 0;
      findThrownOff(*reinterpret_cast<const uintptr_t*>(VrGame::WorldSceneGraph), 0, g_cutAt3D, best, bestDistance, visited);
    }

    if (best && best != g_cutNode) {
      g_cutNode   = best;
        g_cutVtable = *reinterpret_cast<const uintptr_t*>(best);
      g_cutNodeAt = now;
    }

    // Offered only to the hand that held the part cut off
    if (!regrip)
      return nullptr;

    uintptr_t body = best ? partBody(best, g_cutBone, 0) : 0;
    body = body ? body : (best ? partBody(best, nullptr, 0) : 0);

    if (body && body != g_loggedOffer && g_logs++ < 60) {
      g_loggedOffer = body;
      const char* name = read<const char*>(best, VrGame::ObjectName);
      Logger::info(str::format("VR: NPC touch: the part cut off ('", name ? name : "", "', ",
        bestDistance / VrGameUnitsPerMetre, " m from the cut) offered to the ", hand ? "right" : "left", " hand"));
    }

    return reinterpret_cast<void*>(body);
  }


  namespace {
    // 28/10: Actor's character controller (__thiscall) and its radius set (__thiscall, a float, 0 the default), as
    // the console's SetSize: the controller's default radius and its radius
    using CharControllerFn       = uintptr_t (__fastcall*)(uintptr_t actor, void* unused);
    using SetControllerRadiusFn  = void (__fastcall*)(uintptr_t actor, void* unused, float radius);
    constexpr uintptr_t ActorCharController     = 0x009306D0;
    constexpr uint8_t   ActorCharControllerPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x45, 0xFC, 0x83, 0x78 };
    constexpr uintptr_t ActorSetControllerRadius = 0x00931F80;
    constexpr uint8_t   ActorSetControllerRadiusPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x89, 0x4D, 0xF8, 0x8B, 0x4D, 0xF8 };
    constexpr uintptr_t ControllerDefaultRadius = 0x5F0;
    constexpr uintptr_t ControllerRadius        = 0x5F8;

    // A person this near the player (m, across) narrows them, gone this far they are back; PLANCK's 26 cm to 15 cm
    constexpr float CloseNear  = 1.5f;
    constexpr float CloseFar   = 2.2f;
    // 30/10 (user: "face to face with them it is strange, the camera"; the log: stopped 0.81 m off him): narrower;
    // (user: running, through them): half, and only while the player walks slowly (stereo renderer)
    // 06/11 (user: in melee, face to face, he goes through them; 2.89 Havok units, 29 cm each: 29 cm apart at half): 41 cm
    // 10/11: 0.5 again, as in 1.0 (the user's A/B test)
    constexpr float CloseShare = 0.5f;

    uintptr_t g_narrowed[MaxTouched] = { };
    bool      g_playerNarrowed = false;
    int       g_closeCalls     = -1;
    uint32_t  g_closeLogs      = 0;

    bool closeCallsMatch() {
      if (g_closeCalls < 0) {
        g_closeCalls = VrGameMemory::matches(ActorCharController, ActorCharControllerPrologue, sizeof(ActorCharControllerPrologue))
                    && VrGameMemory::matches(ActorSetControllerRadius, ActorSetControllerRadiusPrologue, sizeof(ActorSetControllerRadiusPrologue));
        Logger::info(g_closeCalls ? "VR: NPC touch: the character controllers narrow with people near (the game's SetSize)"
                                  : "VR: NPC touch: the game's SetSize is not where it was found, the controllers keep their size");
      }

      return g_closeCalls > 0;
    }

    // 09/11: the actor's character controller's radius now (m), 0 if not known
    float controllerRadius(uintptr_t actor) {
      uintptr_t controller = actor ? reinterpret_cast<CharControllerFn>(ActorCharController)(actor, nullptr) : 0;

      if (!controller || !VrGameMemory::readable(controller + ControllerRadius, 4))
        return 0.0f;

      float radius = read<float>(controller, ControllerRadius);
      return radius > 0.0f && radius < 100.0f ? radius * 6.9991f / VrGameUnitsPerMetre : 0.0f;
    }

    // The actor's controller to this share of its default (0: the default)
    void narrow(uintptr_t actor, float share) {
      uintptr_t controller = reinterpret_cast<CharControllerFn>(ActorCharController)(actor, nullptr);

      if (!controller || !VrGameMemory::readable(controller + ControllerDefaultRadius, 12))
        return;

      float standard = read<float>(controller, ControllerDefaultRadius);

      if (!(standard > 0.0f) || standard > 100.0f)
        return;

      float wanted = share > 0.0f ? standard * share : 0.0f;
      float now    = read<float>(controller, ControllerRadius);

      if (share > 0.0f ? std::fabs(now - wanted) < 1e-4f : std::fabs(now - standard) < 1e-4f)
        return;

      reinterpret_cast<SetControllerRadiusFn>(ActorSetControllerRadius)(actor, nullptr, wanted);

      if (g_closeLogs++ < 12)
        Logger::info(str::format("VR: NPC touch: ", actor == player() ? "the player's" : "a person's",
          " character controller ", share > 0.0f ? "narrowed to " : "back to ", share > 0.0f ? wanted : standard,
          " (its default ", standard, ")"));
    }
  }


  namespace {
    // 28/10: held, the hand's miss beyond this (m) pulls him at this speed per metre more, at most this (m/s),
    // smoothed over this (s); the throwback's time given each frame (s)
    // 28/10 (the recording: pulled a bit fast he was let go): he keeps up
    // 31/10 (user: pulled, his head must come right to the hand where it holds him): followed closer (5 cm, 10 a
    // second, 0.05 s before)
    constexpr float PullSlack = 0.02f;
    // 31/10 (the log: pulled at 2.6 m/s, he went away faster): pulled harder
    constexpr float PullGain  = 15.0f;
    // 02/11: 9 m/s (was 5: running, 7 to 8 m/s, he fell behind the hand)
    constexpr float PullMost  = 9.0f;
    constexpr float PullEase  = 0.03f;
    constexpr float PullTime  = 0.15f;
    constexpr uintptr_t ControllerThrowback     = 0x500;
    constexpr uintptr_t ControllerThrowbackTime = 0x524;
    // 28/10: the pull asked for by the frame, done in the game's main loop (game units in a Havok unit)
    constexpr float PullHavokUnit = 6.9991f;
    constexpr uintptr_t ControllerVelocity = 0x4F0;
    constexpr uintptr_t ControllerProxy    = 0x08;
    constexpr uintptr_t ProxyVelocity      = 0x10;

    struct PullWanted {
      uintptr_t actor = 0;
      VrVector3 velocity = { };   // m/s across, in Havok units a second
      VrVector3 step = { };       // 28/10: this frame's way (game units, across)
      uint32_t  loops = 0;
    };

    // 28/10: a dragged NPC stops this far from a wall ahead of his chest (m)
    constexpr float DragWall = 0.35f;
    void* g_dragScript = nullptr;
    bool  g_dragTried  = false;
    bool  g_loggedWall = false;

    PullWanted g_pullWanted;
    bool g_pullLoop = false;
    bool g_pullLoopTried = false;

    void pullOnMainLoop();
    void pullStepOnMainLoop();

    // 28/10: what kills or cuts off, done from the main loop
    struct Deferred {
      uintptr_t actor     = 0;
      void*     script    = nullptr;
      int32_t   dismember = 0;
      // 11/11: a corpse's cut sent as what it is (it went as blown up always: the other game blew up what the knife cut off)
      uint32_t  kind      = 1;
    };

    Deferred g_deferred[16];  // 28/10: the hold scripts too (was 8)
    uint32_t g_deferredCount = 0;

    using DismemberFn = void (__fastcall*)(uintptr_t actor, void* unused, int32_t cause, int32_t limb, uintptr_t killer);
    constexpr uintptr_t ActorDismember = 0x008B51B0;
    constexpr uint8_t   ActorDismemberPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18, 0x89, 0x4D, 0xF0, 0x8B, 0x45, 0xF0 };

    bool dismemberKnown() {
      static int known = -1;

      if (known < 0) {
        known = VrGameMemory::matches(ActorDismember, ActorDismemberPrologue, sizeof(ActorDismemberPrologue));
        Logger::info(known ? "VR: NPC touch: a corpse's parts are cut off by the game's dismember"
                           : "VR: NPC touch: the game's dismember is not where it was found, corpses are not cut");
      }

      return known > 0;
    }

    void runOne(const Deferred& d) {
      if (d.script)
        vrNvseRun(d.script, reinterpret_cast<void*>(d.actor));
      else if (d.dismember && dismemberKnown()) {
        reinterpret_cast<DismemberFn>(ActorDismember)(d.actor, nullptr, 1, d.dismember, player());
        // 09/11 (user: "if we cut off a leg, an arm, it must show for both"): his copy of it too
        vrNetNoteDismember(d.actor, d.kind, d.dismember);
      }
    }

    void runDeferred() {
      uint32_t count = g_deferredCount;
      g_deferredCount = 0;

      if (!count || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
       || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return;

      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

      for (uint32_t k = 0; k < count && k < 16; k++) {
        bool listed = false;

        for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end && !listed; i++)
          listed = actors[i] == g_deferred[k].actor;

        if (listed)
          runOne(g_deferred[k]);
      }
    }

    // 30/10 (Blade & Sorcery: one held turns to the one holding him, by his angle off times 6 a second): the
    // heading asked for by the frame, set from the main loop (SetAngle Z, degrees)
    struct TurnWanted {
      uintptr_t actor   = 0;
      float     degrees = 0.0f;
      uint32_t  loops   = 0;
    };

    TurnWanted g_turnWanted;
    void*      g_turnScript = nullptr;
    bool       g_turnTried  = false;

    void turnOnMainLoop() {
      TurnWanted wanted = g_turnWanted;

      if (!wanted.actor || ++g_turnWanted.loops > 1 || !g_turnScript
       || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
       || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return;

      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
      bool listed = false;

      for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end && !listed; i++)
        listed = actors[i] == wanted.actor;

      if (!listed || (slot<IsDeadFn>(wanted.actor, VrGame::ActorIsDeadSlot)(wanted.actor, nullptr, 0) & 0xFF))
        return;

      vrNvseRunRefNumbers(g_turnScript, reinterpret_cast<void*>(wanted.actor), wanted.degrees, 0.0f, 0.0f);
    }

    bool ensureLoop();

    void turnActor(uintptr_t actor, float turnDelta) {
      if (!actor || std::fabs(turnDelta) < 1e-3f)
        return;

      if (!g_turnTried) {
        g_turnTried  = true;
        g_turnScript = vrNvseCompile("ref rWho\nfloat a\nfloat b\nfloat c\nBegin Function { rWho, a, b, c }\n"
          "rWho.SetAngle Z a\nEnd\n");
      }

      if (g_turnScript && ensureLoop()) {
        float now = read<float>(actor, VrGame::RefHeading);
        g_turnWanted.actor   = actor;
        g_turnWanted.degrees = (now + turnDelta) * 57.29578f;
        g_turnWanted.loops   = 0;
      }
    }

    // 31/10: the hold editor's training NPC: an NCR prospector (FalloutNV.esm 16503D: no script, unaggressive) placed
    // this far ahead of the player facing him, restrained and out of combat, kept so every second while no hand holds
    // him, taken away (disabled, deleted) once the editor is turned off
    constexpr float    DummyAhead     = 1.0f;
    constexpr uint32_t DummyKeepLoops = 60;
    void*    g_dummyPlace  = nullptr;
    void*    g_dummyKeep   = nullptr;
    void*    g_dummyRemove = nullptr;
    bool     g_dummyTried  = false;
    uint32_t g_dummyLoops  = 0;
    uint32_t g_dummyFails  = 0;

    uintptr_t dummyRef() {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static int found = -1;

      if (found < 0)
        found = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));

      return g_dummyId && found > 0 ? reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(g_dummyId)) : 0;
    }

    void dummyOnMainLoop() {
      uintptr_t self = player();

      if (!self || !VrGameMemory::readable(VrGame::LoadingMenu, sizeof(uintptr_t))
       || *reinterpret_cast<const uintptr_t*>(VrGame::LoadingMenu))
        return;

      if (!g_dummyTried) {
        g_dummyTried  = true;
        g_dummyPlace  = vrNvseCompile("ref rWho\nfloat fX\nfloat fY\nfloat fZ\nfloat fA\nref rBase\nref rNew\n"
          "Begin Function { rWho, fX, fY, fZ, fA }\nset rBase to GetFormFromMod \"FalloutNV.esm\" \"16503D\"\n"
          "set rNew to rWho.PlaceAtMe rBase 1\nrNew.SetPosEx fX fY fZ\nrNew.SetAngle Z fA\nrNew.SetRestrained 1\n"
          "rNew.StopCombat\nrNew.SetAV Aggression 0\nrNew.SetAV Health 2000\nSetFunctionValue rNew\nEnd\n");
        // 31/10 (user, print: the prospector in a helmet): what he wears on his head and face (head, hair, headband,
        // hat, eyeglasses, mask) and his weapon taken from him each time he is kept (equipped once his 3D is there)
        g_dummyKeep   = vrNvseCompile("ref rWho\nref rH\nBegin Function { rWho }\nrWho.SetRestrained 1\nrWho.StopCombat\n"
          "set rH to rWho.GetEquippedObject 0\nif rH\nrWho.RemoveItem rH 1 1\nendif\n"
          "set rH to rWho.GetEquippedObject 1\nif rH\nrWho.RemoveItem rH 1 1\nendif\n"
          "set rH to rWho.GetEquippedObject 9\nif rH\nrWho.RemoveItem rH 1 1\nendif\n"
          "set rH to rWho.GetEquippedObject 10\nif rH\nrWho.RemoveItem rH 1 1\nendif\n"
          "set rH to rWho.GetEquippedObject 11\nif rH\nrWho.RemoveItem rH 1 1\nendif\n"
          "set rH to rWho.GetEquippedObject 14\nif rH\nrWho.RemoveItem rH 1 1\nendif\n"
          "set rH to rWho.GetEquippedObject 5\nif rH\nrWho.RemoveItem rH 1 1\nendif\n"
          "End\n");
        // 12/11 (two crashes after Disable + MarkForDelete of an actor in one go, its Havok island freed with its 3D): disabled only
        g_dummyRemove = vrNvseCompile("ref rWho\nBegin Function { rWho }\nrWho.Disable\nEnd\n");
        Logger::info(g_dummyPlace && g_dummyKeep && g_dummyRemove
          ? "VR: NPC touch: the hold editor's training NPC can be placed (its scripts compiled)"
          : "VR: NPC touch: the hold editor's training NPC's scripts did not compile");
      }

      if (g_dummyWanted && !g_dummyId) {
        if (!g_dummyPlace || g_dummyFails >= 3)
          return;

        const float u = VrGameUnitsPerMetre;
        VrVector3 me = read<VrVector3>(self, VrGame::RefLocation);
        float heading = read<float>(self, VrGame::RefHeading);
        VrVector3 at = me + VrVector3 { std::sin(heading), std::cos(heading), 0.0f } * (DummyAhead * u);
        void* placed = nullptr;

        if (vrNvseFormRefNumbers(g_dummyPlace, reinterpret_cast<void*>(self), at.x, at.y, at.z,
              (heading + 3.14159265f) * 57.29578f, placed) && placed) {
          g_dummyId = read<uint32_t>(reinterpret_cast<uintptr_t>(placed), VrGame::FormId);
          vrNvcoopIgnoreRef(g_dummyId, true, "the hold editor's training NPC");  // 11/11 (passo 3)
          Logger::info(str::format("VR: NPC touch: the hold editor's training NPC placed ", DummyAhead,
            " m ahead (ref ", std::hex, g_dummyId, ")"));
        } else if (++g_dummyFails >= 3) {
          Logger::info("VR: NPC touch: the hold editor's training NPC could not be placed");
        }

        return;
      }

      if (!g_dummyWanted && g_dummyId) {
        uintptr_t ref = dummyRef();

        if (ref && g_dummyRemove)
          vrNvseRun(g_dummyRemove, reinterpret_cast<void*>(ref));

        vrNvcoopIgnoreRef(g_dummyId, false, "the hold editor's training NPC, taken away");

        Logger::info(str::format("VR: NPC touch: the hold editor's training NPC taken away", ref ? "" : " (no longer found)"));
        g_dummyId = 0;
        return;
      }

      if (g_dummyId && ++g_dummyLoops >= DummyKeepLoops) {
        g_dummyLoops = 0;
        uintptr_t ref = dummyRef();

        // Gone (another save loaded): placed again
        if (!ref) {
          g_dummyId = 0;
          return;
        }

        if (g_dummyKeep && g_hands[0].held != ref && g_hands[1].held != ref)
          vrNvseRun(g_dummyKeep, reinterpret_cast<void*>(ref));
      }
    }

    void nailPinsOnMainLoop();

    // 04/11 (crash at 0xD4CB68: a character proxy's cast, on its own thread, its phantom's shape gone: "narrowed to" just
    // before in the log): the controllers' size changed from the main loop, with no one moving, not from the frame
    void (*g_closeNow)(bool) = nullptr;
    bool g_closeWanted = false;

    bool actorListed(uintptr_t actor);

    // 05/11 (user: a blow should play the hit animation, not slide him 12 to 40 cm; FalloutNV.esm's 3rdPersonHitReactions,
    // whose leaves name their .kf files; the game's own way of starting one: AnimData 0x00497CA0, the section its idle keeps
    // at +0x38): one a person at a time. Forms: three variants each of torso, head, arms and legs
    enum HitPart : uint32_t { HitTorso, HitHead, HitArmLeft, HitArmRight, HitLegLeft, HitLegRight };
    constexpr uint32_t HitIdles[6][3] = {
      { 0x25155, 0x25156, 0x25157 }, { 0x25158, 0x25159, 0x2515A }, { 0x2515B, 0x2515F, 0x25162 },
      { 0x25163, 0x25165, 0x25167 }, { 0x25168, 0x25169, 0x2516E }, { 0x2516B, 0x2516C, 0x2516D },
    };
    constexpr uintptr_t AnimDataPlayIdle = 0x00497CA0;
    constexpr uintptr_t RefGetAnimData   = 0x1E4;
    constexpr uint8_t   FormTypePerson   = 0x2A;   // TESNPC: their skeleton is the one these clips are for
    constexpr float     HitClipEvery     = 0.7f;   // s

    struct HitClip {
      uintptr_t actor = 0;
      uint32_t  part  = HitTorso;
    };

    HitClip  g_hitClip;
    uintptr_t g_hitClipLast = 0;
    std::chrono::steady_clock::time_point g_hitClipAt;
    uint32_t g_hitClipRandom = 0x51F15EED;

    void hitClipOnMainLoop() {
      HitClip wanted = g_hitClip;
      g_hitClip = HitClip();

      if (!wanted.actor || !actorListed(wanted.actor) || !callable(wanted.actor, RefGetAnimData)
       || vrNpcTouchIsDead(wanted.actor) || knockStage(wanted.actor))
        return;

      g_hitClipRandom ^= g_hitClipRandom << 13;
      g_hitClipRandom ^= g_hitClipRandom >> 17;
      g_hitClipRandom ^= g_hitClipRandom << 5;
      uint32_t id = HitIdles[wanted.part][g_hitClipRandom % 3];

      using FormByIdFn = uint8_t* (__cdecl*)(uint32_t id);
      using GetAnimDataFn = uintptr_t (__fastcall*)(uintptr_t self, void* unused);
      using PlayIdleFn = void (__fastcall*)(uintptr_t animData, void* unused, void* idle, int section);

      uint8_t* idle = reinterpret_cast<FormByIdFn>(VrGame::FormById)(id);
      uintptr_t animData = slot<GetAnimDataFn>(wanted.actor, RefGetAnimData)(wanted.actor, nullptr);

      if (!idle || !animData || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(idle) + 0x38, 1)) {
        static uint32_t logs = 0;

        if (logs++ < 5)
          Logger::info(str::format("VR: NPC touch: no hit clip for him (form ", id, " ", idle ? "found" : "not found", ", animation data ", animData ? "there" : "none", ")"));

        return;
      }

      int section = idle[0x38] & 0x3F;
      reinterpret_cast<PlayIdleFn>(AnimDataPlayIdle)(animData, nullptr, idle, section);

      static uint32_t logs = 0;

      if (logs++ < 30)
        Logger::info(str::format("VR: NPC touch: a blow plays his hit clip, part ", wanted.part, ", form ", id, ", section ", section));
    }

    // 10/11 (crash in Havok's thread, FalloutNV+0x90D7D8, seconds after a killing punch threw the ragdoll's 13 parts and his
    // death reaction began; the same place as 28/10's after a cut): the dead's ragdolls are written from the game's main
    // loop, not from the frame while Havok's threads step them; the frame's time gathered until then
    void giveBlows(float dt);
    void calmDeath(float dt);
    void updateDeathReactions(uintptr_t self, float dt);
    uintptr_t player();
    float g_ragdollDt = 0.0f;

    // 10/11 (user: hitting them, they tremble, "the frames wrong", something conflicts): a trace of one NPC for 2 s after
    // a blow, a slap, a stagger or a hold (FalloutNV_hittrace.csv), defined by vrNpcTouchUpdate
    void traceStart(uintptr_t actor, const char* why);
    void traceLine(const char* what, float a = 0.0f, float b = 0.0f, float c = 0.0f);
    uint32_t g_traceLoop = 0;

    void ragdollsOnMainLoop() {
      float dt = std::min(g_ragdollDt, 0.1f);
      g_ragdollDt = 0.0f;

      if (dt <= 0.0f)
        return;

      giveBlows(dt);
      calmDeath(dt);
      updateDeathReactions(player(), dt);
    }

    void touchOnMainLoop() {
      g_traceLoop++;
      traceLine("loop start");

      if (g_closeNow)
        g_closeNow(g_closeWanted);

      ragdollsOnMainLoop();

      dummyOnMainLoop();
      hitClipOnMainLoop();
      pullOnMainLoop();
      nailPinsOnMainLoop();
      turnOnMainLoop();
      runDeferred();
      vrBleedOnMainLoop();
      traceLine("loop end");
    }

    bool ensureLoop() {
      if (!g_pullLoopTried) {
        g_pullLoopTried = true;
        g_pullLoop = vrClimbOnMainLoopToo(&touchOnMainLoop);
        Logger::info(g_pullLoop ? "VR: NPC touch: held NPCs are pulled, killed and cut from the game's main loop"
                                : "VR: NPC touch: no main loop from the bridge, NPCs are killed and cut in the frame");
      }

      return g_pullLoop;
    }

    void later(uintptr_t actor, void* script, int32_t dismember, uint32_t kind) {
      Deferred d;
      d.actor     = actor;
      d.script    = script;
      d.dismember = dismember;
      d.kind      = kind;

      if (ensureLoop() && g_deferredCount < 16)
        g_deferred[g_deferredCount++] = d;
      else
        runOne(d);
    }

    // 31/10 (user: the hand locks holding him; the log: pulled at 4 m/s, he went 0 m/s): what became of the drag's
    // steps, logged each second while he is dragged (the steps set, how far they asked and how far he was right after,
    // those stopped by a wall and how far along the ray it was, those of one not among the actors near)
    struct DragCount {
      uint32_t set = 0, wall = 0, unlisted = 0, other = 0;
      float    asked = 0.0f, there = 0.0f, wallAt = 0.0f;
      uint32_t loops = 0;
    };

    DragCount g_drag;
    uint32_t  g_dragLogs = 0;
    // A step at most this long (m): a frame's at the fastest pull, with room for a few frames
    constexpr float DragStepMost = 0.25f;

    void countDrag() {
      DragCount& c = g_drag;

      if (++c.loops < 60)
        return;

      if ((c.set || c.wall || c.unlisted || c.other) && g_dragLogs < 40) {
        g_dragLogs++;
        const float u = VrGameUnitsPerMetre;
        Logger::info(str::format("VR: NPC touch: drag over ", c.loops, " loops: ", c.set, " steps set (", c.asked / u * 100.0f,
          " cm asked, ", c.there / u * 100.0f, " cm there right after), ", c.wall, " stopped by a wall",
          c.wall ? str::format(" (at ", c.wallAt / float(c.wall) * 100.0f, "% of the ray)") : std::string(), ", ",
          c.unlisted, " not among the actors, ", c.other, " other"));
      }

      c = DragCount();
    }

    // 04/11 (user: held by a limb and walked with, he must come walking): while he is dragged the game's own walk is
    // asked of him, through his mover's movement flags (forward, back or sideways as he goes against where he faces;
    // running past 3 m/s), as his AI asks it; nothing once he stops. The step itself stays the drag's. On a held actor
    // only, given back to nothing when let go or dead
    bool      g_dragWalk = true;
    VrVector3 g_dragMoved = { };
    uintptr_t g_walkActor = 0;
    uint32_t  g_walkFlags = 0;
    float     g_walkSpeed = 0.0f;
    uint32_t  g_walkLogs  = 0;

    using MoverSetFlagsFn = void (__fastcall*)(uintptr_t mover, void* unused, uint32_t flags);
    using MoverGetFlagsFn = uint32_t (__fastcall*)(uintptr_t mover, void* unused);
    constexpr uintptr_t ActorMoverOffset = 0x190;   // fnv_decomp: Actor::m_pActorMover
    constexpr uintptr_t MoverSetFlagsAt  = 0x0C;
    constexpr uintptr_t MoverGetFlagsAt  = 0x20;

    bool actorListed(uintptr_t actor) {
      if (!actor || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
       || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return false;

      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

      for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end; i++)
        if (actors[i] == actor)
          return true;

      return false;
    }

    // 04/11 (the log: "movement flags 100 -> 101" every loop: his mover sets them again each frame, from his path, before
    // the animation reads them): what his mover answers when asked for its flags, for him alone, the way he is dragged
    // (the movers' table's GetMovementFlags, patched once): the game's animation reads them through it; he is still moved
    // by the drag alone
    uintptr_t g_walkMover = 0;
    uint32_t  g_walkAnswer = 0;
    MoverGetFlagsFn g_moverGetOriginal = nullptr;
    uintptr_t g_moverPatchedTable = 0;
    volatile LONG g_walkAnswered = 0;

    // 10/11 (user: "holding him, his animations of trying to flee, of running, cancelled, or he bugs in my hand"): the
    // movers of the ones a hand holds and nobody drags: their own walking and running answered none
    volatile uintptr_t g_heldMovers[2] = { };

    // 10/11 (user: held, he comes into me, into my body, and bugs it all; the log: held 17 to 48 cm from the player,
    // about 1 m a second of his own motion going nowhere: our controllers pushing each other): the head, the VR body
    // drawn under it, kept this far from him across (m)
    VrVector3 g_headWorld = { };
    bool      g_hasHead   = false;
    constexpr float HeadApart = 0.38f;

    // 22/11 (user: "pulling him, he must not come inside my camera, physics so he does not pass inside me"; the log 22/11 02:08:
    // held and dragged he came 0.366 m from the head across with 0.38 kept, his own walk 44% towards the player, "put out of the
    // body 93 times"): with d3d9.vrNpcHeldKeepOut his feet are kept g_heldHeadApart from the head across (m), further while the
    // frame finds his skin nearer the eyes than g_heldEyeSkin or the body under them than g_heldBodySkin (g_eyeLeast, m across,
    // for g_eyeActor); the place held is kept out of them too (keepFromBody); False: the 0.38 of before
    bool      g_heldKeepOut   = true;
    float     g_heldHeadApart = 0.50f;
    float     g_heldEyeSkin   = 0.25f;
    float     g_heldBodySkin  = 0.18f;
    uintptr_t g_eyeActor = 0;
    float     g_eyeLeast = 0.0f;
    float     g_eyeHold  = 0.0f;
    uint32_t  g_eyePutOut = 0;
    // 22/11 (user: "holding him, his animations must be cancelled"): d3d9.vrNpcHeldFreeze, his pose kept as he was taken
    bool      g_heldFreeze = true;
    // Put out of the body at most this far a loop (m): the least raised (a hold's first loop, his skin near the eyes) is no jump
    constexpr float OutPerLoop = 0.04f;

    uint32_t __fastcall moverGetFlagsHook(uintptr_t mover, void* unused) {
      uint32_t flags = g_moverGetOriginal(mover, unused);

      if (mover == g_walkMover && g_walkAnswer) {
        InterlockedIncrement(&g_walkAnswered);
        return (flags & ~uint32_t(0x30F)) | g_walkAnswer;
      }

      if (mover && (mover == g_heldMovers[0] || mover == g_heldMovers[1]))
        return flags & ~uint32_t(0x30F);

      return flags;
    }

    uintptr_t walkMoverOf(uintptr_t actor) {
      if (!actorListed(actor) || !VrGameMemory::readable(actor + ActorMoverOffset, 4))
        return 0;

      uintptr_t mover = read<uintptr_t>(actor, ActorMoverOffset);

      if (!mover || !callable(mover, MoverGetFlagsAt))
        return 0;

      uintptr_t table = read<uintptr_t>(mover, 0);

      if (table != g_moverPatchedTable) {
        // One table patched: the NPCs' movers (the player's is another class, untouched)
        if (g_moverPatchedTable)
          return 0;

        auto entry = reinterpret_cast<uintptr_t*>(table + MoverGetFlagsAt);
        DWORD old = 0;

        if (!VirtualProtect(entry, 4, PAGE_EXECUTE_READWRITE, &old))
          return 0;

        g_moverGetOriginal = reinterpret_cast<MoverGetFlagsFn>(*entry);
        *entry = reinterpret_cast<uintptr_t>(&moverGetFlagsHook);
        VirtualProtect(entry, 4, old, &old);
        g_moverPatchedTable = table;
        Logger::info(str::format("VR: NPC touch: the movers' GetMovementFlags answered for one dragged (table ", std::hex, table, ")"));
      }

      return mover;
    }

    void setWalk(uintptr_t actor, uint32_t flags) {
      uintptr_t mover = walkMoverOf(actor);

      if (flags != g_walkAnswer && g_walkLogs++ < 40)
        Logger::info(str::format("VR: NPC touch: dragged, his walk asked ", std::hex, flags, std::dec, " at ", g_walkSpeed,
          " m/s (the game asked for it ", g_walkAnswered, " times since)"));

      g_walkMover  = flags ? mover : 0;
      g_walkAnswer = flags;
    }

    // 04/11 (user: the legs still do not move; his flags answered are not enough): his walk played on him, the game's
    // own groups (as scripts make an NPC walk on the spot): started at once when its way changes, asked again every
    // 0.3 s; his speed given back while he walks (nought may hold his legs still), nought again when he stops
    float g_walkAgain = 0.0f;
    uint32_t g_walkPlayed = 0;
    VrVector3 g_walkWay = { };
    float g_walkTurnFor = 0.0f;

    void* walkScript(uint32_t flags, bool now) {
      static std::map<uint32_t, void*> scripts;
      static const char* const Names[4][2] = {
        { "Forward", "FastForward" }, { "Backward", "FastBackward" }, { "Left", "FastLeft" }, { "Right", "FastRight" } };
      uint32_t key = (flags & 0x30F) | (now ? 0x10000u : 0u);
      auto found = scripts.find(key);

      if (found != scripts.end())
        return found->second;

      uint32_t way = flags & 1 ? 0 : flags & 2 ? 1 : flags & 4 ? 2 : 3;
      std::string text = str::format("ref rWho\nBegin Function { rWho }\nrWho.PlayGroup ", Names[way][flags & 0x200 ? 1 : 0], " ", now ? 1 : 0, "\nEnd\n");
      void* script = vrNvseCompile(text.c_str());
      scripts[key] = script;
      Logger::info(str::format("VR: NPC touch: the walk group of one dragged ", script ? "ready: " : "NOT compiled: ", Names[way][flags & 0x200 ? 1 : 0]));
      return script;
    }

    void playWalk(uintptr_t actor, uint32_t flags, float dt) {
      static void* speedScript = nullptr;
      static void* stopScript  = nullptr;
      static bool  tried = false;

      if (!tried) {
        tried = true;
        speedScript = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iS\nBegin Function { rWho, fA, fB, fC }\n"
          "set iS to fA\nrWho.SetAV SpeedMult iS\nrWho.SetSpeedMult iS\nEnd\n");
        stopScript = vrNvseCompile("ref rWho\nBegin Function { rWho }\nrWho.PlayGroup Idle 1\nEnd\n");
      }

      if (!actorListed(actor))
        return;

      // His speed before he was held
      int32_t held = 100;
      bool stillHeld = false;

      for (const Restrained& r : g_restrained) {
        if (r.actor == actor) {
          held = r.speed;
          stillHeld = true;
        }
      }

      // Let go already: his speed is his own again, not touched here
      if (!stillHeld) {
        g_walkPlayed = 0;
        return;
      }

      if (flags && !g_walkPlayed && speedScript)
        vrNvseRunRefNumbers(speedScript, reinterpret_cast<void*>(actor), float(held), 0.0f, 0.0f);

      if (!flags) {
        if (g_walkPlayed) {
          if (speedScript)
            vrNvseRunRefNumbers(speedScript, reinterpret_cast<void*>(actor), 0.0f, 0.0f, 0.0f);

          if (stopScript)
            vrNvseRun(stopScript, reinterpret_cast<void*>(actor));

          if (g_walkLogs++ < 40)
            Logger::info("VR: NPC touch: dragged no more: his walk stopped, his speed nought again");
        }

        g_walkPlayed = 0;
        return;
      }

      bool changed = (flags & 0x30F) != g_walkPlayed;
      g_walkAgain -= dt;

      if (changed || g_walkAgain <= 0.0f) {
        g_walkAgain = 0.6f;

        if (void* script = walkScript(flags, changed))
          vrNvseRun(script, reinterpret_cast<void*>(actor));

        if (changed && g_walkLogs++ < 40)
          Logger::info(str::format("VR: NPC touch: his walk played: flags ", std::hex, flags & 0x30F, std::dec, " at ", g_walkSpeed,
            " m/s, his speed ", held));
      }

      g_walkPlayed = flags & 0x30F;
    }

    // 05/11 (user: held, he tries to run away): his speed comes back while he is dragged, so he walked by himself, the hand
    // dragged him back, which counted as being dragged, and so on. Now how fast the hand holding him moves caps it: the hand
    // still, he has no walk and no speed
    float g_holdHandSpeed = 0.0f;
    uintptr_t g_ownActor = 0;
    VrVector3 g_ownAfter = { };
    float g_ownCm = 0.0f;
    VrVector3 g_ownNet = { };
    uint32_t g_ownSteps = 0, g_ownLogs = 0;
    // 09/11: his own motion's share away from the player (weighted by length), his distance across (m)
    float g_ownAway = 0.0f, g_ownAwayOf = 0.0f, g_ownApart = 0.0f;
    // 10/11: how often and how far he was put out of the player's body
    uint32_t g_keptOut = 0;
    float g_keptOutCm = 0.0f;
    uint32_t g_ownApartCount = 0;

    void walkOnMainLoop() {
      // 10/11 (user: held and let go, his AI bugs, he runs on his own; the log: "an actor is let go", then "his walk
      // asked 104" and "asked 0", never "dragged no more"): the hand opening never cleared g_pullWanted, so the one let
      // go still counted as dragged: the walk flags forced on him a while longer, the walk group played on him never
      // stopped, his package never evaluated again. The one a hand held and no longer holds: no longer pulled
      {
        static uintptr_t heldBefore = 0;
        uintptr_t was = heldBefore;
        heldBefore = g_pullWanted.actor && vrNpcTouchHoldsActor(g_pullWanted.actor) ? g_pullWanted.actor : 0;

        if (was && g_pullWanted.actor == was && !vrNpcTouchHoldsActor(was)) {
          g_pullWanted = PullWanted();
          g_walkSpeed  = 0.0f;
          Logger::info("VR: NPC touch: the one let go no longer dragged");
        }
      }

      // 10/11: the ones held and not walked by the drag stand still in the hand (their mover answers no movement)
      for (uint32_t h = 0; h < 2; h++) {
        uintptr_t held = g_hands[h].held;
        bool walked = held && held == g_walkActor && g_walkAnswer;
        uintptr_t mover = held && !walked && !vrNpcTouchIsDead(held) ? walkMoverOf(held) : 0;

        if (mover && mover != g_heldMovers[h]) {
          static uint32_t logs = 0;

          if (logs++ < 30)
            Logger::info("VR: NPC touch: the one held stands still in the hand (his walking and running answered none)");
        }

        g_heldMovers[h] = mover;
      }

      uintptr_t actor = g_pullWanted.actor;

      // Let go, or another one: the one who walked stops
      if (g_walkActor && g_walkActor != actor) {
        // 10/11 (user: let go, he stays bugged): the walk played on him by the drag ended (it went on playing), and his
        // package evaluated again
        static void* stopWalk = nullptr;
        static bool  stopTried = false;

        if (!stopTried) {
          stopTried = true;
          stopWalk = vrNvseCompile("ref rWho\nBegin Function { rWho }\nrWho.PlayGroup Idle 1\nrWho.EvaluatePackage\nEnd\n");
        }

        uintptr_t walked = g_walkActor;
        g_walkPlayed = 0;
        setWalk(walked, 0);
        g_walkActor = 0;
        g_walkFlags = 0;

        if (stopWalk && actorListed(walked) && !vrNpcTouchIsDead(walked)) {
          vrNvseRun(stopWalk, reinterpret_cast<void*>(walked));
          Logger::info("VR: NPC touch: dragged no more: the walk played on him stopped, his package evaluated again");
        }
      }

      if (!g_dragWalk || !actor)
        return;

      VrVector3 moved = { g_dragMoved.x, g_dragMoved.y, 0.0f };
      const float u = VrGameUnitsPerMetre;
      float dt = std::max(g_frameDt, 1e-3f);
      // 10/11: as in 1.0 (the user's A/B test): not capped by the hand's speed
      float speed = vrLength(moved) / (u * dt);
      // 04/11 (user: held, he moves all over; the log: forward, aside, back every half second at 0.3 m/s, each restarting
      // his walk): his way and his speed taken over a quarter of a second, a walk only past 0.6 m/s, its way changed only
      // when the new one has lasted 0.35 s
      g_walkSpeed += (speed - g_walkSpeed) * (1.0f - std::exp(-dt / 0.25f));
      g_walkWay = g_walkWay + (moved * (1.0f / (u * dt)) - g_walkWay) * (1.0f - std::exp(-dt / 0.25f));

      uint32_t flags = 0;

      // Started past 0.25 m/s, stopped under 0.1 (no flicker between walking and standing)
      if (g_walkSpeed > (g_walkFlags ? 0.3f : 0.6f) && sitState(actor) <= 0) {
        float heading = read<float>(actor, VrGame::RefHeading);
        VrVector3 ahead = { std::sin(heading), std::cos(heading), 0.0f };
        VrVector3 right = { std::cos(heading), -std::sin(heading), 0.0f };

        float f = vrDot(g_walkWay, ahead), s = vrDot(g_walkWay, right);
        uint32_t way = std::fabs(f) >= std::fabs(s) ? (f >= 0.0f ? 1u : 2u) : (s >= 0.0f ? 8u : 4u);
        uint32_t was = g_walkFlags & 0xF;

        if (was && way != was) {
          g_walkTurnFor += dt;

          if (g_walkTurnFor < 0.35f)
            way = was;
          else
            g_walkTurnFor = 0.0f;
        } else {
          g_walkTurnFor = 0.0f;
        }

        // 10/11: as in 1.0, his run past 3 m/s
        flags = way | (g_walkSpeed > 3.0f ? 0x200u : 0x100u);
      }

      // 22/11 (user: "holding him, his animations cancelled"; the log 22/11 02:08: the walk played on him with his speed given
      // back moved him by himself, "193 cm over 120 steps", 44% towards the player, "pulled at 1.55 m/s, he went 2.63"): one a
      // hand holds still (d3d9.vrNpcHeldFreeze) is not walked; his mover answers none (g_heldMovers), his speed stays nought
      if (g_heldFreeze && flags && (g_hands[0].held == actor || g_hands[1].held == actor)) {
        static uint32_t stillLogs = 0;

        if (stillLogs++ < 10)
          Logger::info("VR: NPC touch: held still (d3d9.vrNpcHeldFreeze): dragged, he is not given his walk");

        flags = 0;
      }

      // Each loop while he walks (his AI may clear them); once when he stops
      if (flags || g_walkFlags)
        setWalk(actor, flags);

      playWalk(actor, flags, dt);

      g_walkFlags = flags;
      g_walkActor = flags ? actor : 0;
    }

    void pullOnMainLoop() {
      g_dragMoved = VrVector3 { };
      pullStepOnMainLoop();
      walkOnMainLoop();
    }

    void pullStepOnMainLoop() {
      countDrag();
      PullWanted wanted = g_pullWanted;

      // Not asked for again by the frame these two loops: nothing (a menu, let go)
      if (!wanted.actor || ++g_pullWanted.loops > 1)
        return;

      // Still among the actors near (not unloaded since)
      if (!VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
       || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return;

      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
      bool listed = false;

      for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end && !listed; i++)
        listed = actors[i] == wanted.actor;

      if (!listed || !closeCallsMatch()) {
        (listed ? g_drag.other : g_drag.unlisted)++;
        g_pullWanted.step = VrVector3 { };
        return;
      }

      // 28/10 (crash in Havok cutting him while held; his body stretched): the dead are not dragged (their ragdoll)
      if (slot<IsDeadFn>(wanted.actor, VrGame::ActorIsDeadSlot)(wanted.actor, nullptr, 0) & 0xFF) {
        g_pullWanted = PullWanted();
        return;
      }

      uintptr_t controller = reinterpret_cast<CharControllerFn>(ActorCharController)(wanted.actor, nullptr);

      if (!controller || !VrGameMemory::readable(controller + ControllerVelocity, 16)) {
        g_drag.other++;
        g_pullWanted.step = VrVector3 { };
        return;
      }

      // 28/10 (the log: his controller's velocity did not move him): stepped by SetPosEx, as climbing moves the
      // player, short of the world (a wall) ahead of his chest
      if (!g_dragTried) {
        g_dragTried = true;
        g_dragScript = vrNvseCompile("ref rWho\nfloat x\nfloat y\nfloat z\nBegin Function { rWho, x, y, z }\n"
          "rWho.SetPosEx x y z\nEnd\n");
        Logger::info(g_dragScript ? "VR: NPC touch: held NPCs are dragged (JIP LN's SetPosEx from the main loop)"
                                  : "VR: NPC touch: JIP LN's SetPosEx did not compile, held NPCs are not dragged");
      }

      if (!g_dragScript)
        return;

      const float u = VrGameUnitsPerMetre;
      VrVector3 step = wanted.step;
      float stepLength = vrLength(step);
      // 09/11 (user: held, he runs like mad; the log: "he moved 6470 cm by himself", then FastForward at 3 m/s): his walk
      // was measured from where we put him, his own motion taken back in it, so the more he walked by himself the faster
      // he seemed dragged, and the faster his walk: now from the hand's step alone
      VrVector3 intended = { step.x, step.y, 0.0f };

      if (vrLength(intended) > DragStepMost * u)
        intended = intended * (DragStepMost * u / vrLength(intended));

      // 06/11 (user: held, he runs away; the log: 2 to 4 m by himself over 120 steps, restrained all the while, so not his AI:
      // his walk's own motion): one held goes where the hand takes him and nowhere else: each loop from where we last put
      // him, across (the ground keeps his height); his walk still plays on the spot
      bool holding = g_hands[0].held == wanted.actor || g_hands[1].held == wanted.actor;
      VrVector3 setFrom = read<VrVector3>(wanted.actor, VrGame::RefLocation);

      // 09/11 (user: held, he shakes and lags; the log: "he moved 2573 cm by himself over 120 steps" with nothing pulling,
      // about 20 cm a loop, put back each loop): put within the player's character controller, the game's physics
      // pushed him out of it each loop and we put him back in. One held stays out of it: never nearer the player
      // (across) than their two controllers and 3 cm; the hand's reach beyond that bends him
      uintptr_t self = player();
      VrVector3 me = self ? read<VrVector3>(self, VrGame::RefLocation) : VrVector3 { };
      float apartLeast = 0.0f;

      // 10/11 (the log: "that motion -79 to -98% away from the player": TOWARDS him, his walk facing the player, not our
      // controllers): no longer kept apart. 10/11 later: his walk now answered none while held (g_heldMovers), and the
      // user: "he comes into my body": kept apart again, from the controller and from the head
      constexpr bool KeepApart = true;

      if (KeepApart && holding && self) {
        float mine = controllerRadius(self), his = controllerRadius(wanted.actor);
        apartLeast = ((mine > 0.0f ? mine : 0.2f) + (his > 0.0f ? his : 0.2f) + 0.03f) * u;
      }

      auto outOf = [] (VrVector3 to, VrVector3 from, VrVector3 centre, float least) {
        if (least <= 0.0f)
          return to;

        VrVector3 off = { to.x - centre.x, to.y - centre.y, 0.0f };
        float apart = vrLength(off);

        if (apart >= least)
          return to;

        VrVector3 way = apart > 1e-3f ? off * (1.0f / apart) : VrVector3 { from.x - centre.x, from.y - centre.y, 0.0f };

        if (vrLength(way) < 1e-3f)
          return to;

        way = unit(way);
        return VrVector3 { centre.x + way.x * least, centre.y + way.y * least, to.z };
      };

      // 22/11: his feet g_heldHeadApart from the head across, more while his skin was near the eyes or the body (the frame's
      // g_eyeLeast); d3d9.vrNpcHeldKeepOut False: 0.38 as before
      float headLeast = KeepApart && holding && g_hasHead
        ? (g_heldKeepOut ? std::max(g_heldHeadApart, g_eyeActor == wanted.actor ? g_eyeLeast : 0.0f) : HeadApart) * u : 0.0f;

      auto keepApart = [&] (VrVector3 to, VrVector3 from) {
        to = outOf(to, from, me, apartLeast);
        // The VR body under the head (the room's walk moves it off the controller): out of it too, then out of the
        // controller again (the two may disagree on the way)
        to = outOf(to, from, g_headWorld, headLeast);
        return outOf(to, from, me, apartLeast);
      };

      // 22/11: put out from where he is at most OutPerLoop a loop (or as far as the hand steps him), never put in
      auto easeOut = [&] (VrVector3 kept, VrVector3 from, float stepped) {
        if (!g_heldKeepOut)
          return kept;

        VrVector3 off = { kept.x - from.x, kept.y - from.y, 0.0f };
        float length = vrLength(off), most = std::max(stepped, OutPerLoop * u);

        if (length <= most || length < 1e-3f)
          return kept;

        return VrVector3 { from.x + off.x * (most / length), from.y + off.y * (most / length), kept.z };
      };

      // 09/11: what moved him by himself, measured: his way against the way from the player, his distance across
      if (holding && self && g_ownActor == wanted.actor) {
        VrVector3 own = { setFrom.x - g_ownAfter.x, setFrom.y - g_ownAfter.y, 0.0f };
        VrVector3 fromMe = { g_ownAfter.x - me.x, g_ownAfter.y - me.y, 0.0f };
        float ownLength = vrLength(own), fromLength = vrLength(fromMe);

        if (ownLength > 0.5f && fromLength > 1e-3f) {
          g_ownAway += ownLength * vrDot(own, fromMe) / (ownLength * fromLength);
          g_ownAwayOf += ownLength;
        }

        g_ownApart += fromLength / u;
        g_ownApartCount++;
      }

      // 10/11: as in 1.0, his own walk is his (not taken back nor snapped back)
      constexpr bool TakeOwnWalkBack = false;

      if (TakeOwnWalkBack && holding && g_ownActor == wanted.actor) {
        VrVector3 own = { setFrom.x - g_ownAfter.x, setFrom.y - g_ownAfter.y, 0.0f };

        // Not across a teleport of the game's
        if (vrLength(own) < 1.0f * u) {
          if (stepLength < 1e-3f && vrLength(own) > 0.25f) {
            VrVector3 back = keepApart(VrVector3 { g_ownAfter.x, g_ownAfter.y, setFrom.z }, setFrom);
            vrNvseRunRefNumbers(g_dragScript, reinterpret_cast<void*>(wanted.actor), back.x, back.y, setFrom.z);
            // 10/11 (user, co-op: "drag a living NPC as the guest"): the host's NPC taken there too
            vrNetNoteNpcDrag(wanted.actor, VrVector3 { back.x, back.y, setFrom.z });
            g_ownAfter = read<VrVector3>(wanted.actor, VrGame::RefLocation);
            return;
          }

          step = step - own;
          stepLength = vrLength(step);
        }
      }

      // 10/11: the hand still, he inside the player's body (he came in, or we did): put out of it
      if (stepLength < 1e-3f) {
        if (holding && (apartLeast > 0.0f || headLeast > 0.0f)) {
          VrVector3 at = read<VrVector3>(wanted.actor, VrGame::RefLocation);
          VrVector3 out = easeOut(keepApart(at, at), at, 0.0f);
          float pushed = vrLength(VrVector3 { out.x - at.x, out.y - at.y, 0.0f });

          if (pushed > 0.01f * u) {
            vrNvseRunRefNumbers(g_dragScript, reinterpret_cast<void*>(wanted.actor), out.x, out.y, at.z);
            vrNetNoteNpcDrag(wanted.actor, VrVector3 { out.x, out.y, at.z });
            g_ownActor = wanted.actor;
            g_ownAfter = read<VrVector3>(wanted.actor, VrGame::RefLocation);
            g_keptOut++;
            g_keptOutCm += pushed / u * 100.0f;
          }
        }

        return;
      }

      // 31/10: the steps of loops the game skipped, not more than this at once
      if (stepLength > DragStepMost * u) {
        step = step * (DragStepMost * u / stepLength);
        stepLength = DragStepMost * u;
      }

      VrVector3 at = read<VrVector3>(wanted.actor, VrGame::RefLocation);

      // 05/11: what he walked by himself since our last step
      if (g_ownActor == wanted.actor) {
        VrVector3 own = { at.x - g_ownAfter.x, at.y - g_ownAfter.y, 0.0f };
        g_ownCm += vrLength(own) / u * 100.0f;
        g_ownNet = g_ownNet + own;

        if (++g_ownSteps >= 120) {
          // 06/11: much path and little net is a jitter (his collision against ours), not a walk
          if (g_ownLogs++ < 40)
            Logger::info(str::format("VR: NPC touch: held, he moved ", g_ownCm, " cm by himself over 120 steps, ending ",
              vrLength(g_ownNet) / u * 100.0f, " cm from where he began; his speed ", read<int32_t>(wanted.actor, VrGame::ActorLifeState) == 5 ? "(restrained)" : "(NOT restrained)",
              "; that motion ", g_ownAwayOf > 0.0f ? int(g_ownAway / g_ownAwayOf * 100.0f) : 0, "% away from the player, he was ",
              g_ownApartCount ? g_ownApart / float(g_ownApartCount) : 0.0f, " m from the player (kept ", apartLeast / u, " m apart",
              " from the controller, ", headLeast / u, " m from the head, ", g_hasHead && self
                ? vrLength(VrVector3 { at.x - g_headWorld.x, at.y - g_headWorld.y, 0.0f }) / u : -1.0f,
              " m from it now; put out of the body ", g_keptOut, " times, ", g_keptOut ? g_keptOutCm / float(g_keptOut) : 0.0f, " cm each)"));
          g_keptOut = 0;
          g_keptOutCm = 0.0f;

          g_ownAway = g_ownAwayOf = g_ownApart = 0.0f;
          g_ownApartCount = 0;

          g_ownSteps = 0;
          g_ownCm = 0.0f;
          g_ownNet = { };
        }
      } else {
        g_ownSteps = 0;
        g_ownCm = 0.0f;
        g_ownNet = { };
      }

      VrVector3 way = step * (1.0f / stepLength);
      VrVector3 chest = at + VrVector3 { 0.0f, 0.0f, 1.1f * u };
      float wallAt = 1.0f;

      if (vrClimbWorldBetween(chest + way * (0.2f * u), chest + way * (DragWall * u + stepLength), &wallAt)) {
        if (!g_loggedWall) {
          g_loggedWall = true;
          Logger::info("VR: NPC touch: a dragged NPC stops at a wall");
        }

        // 31/10: the step left out, not kept for later (it piled up while he stood at the wall)
        g_drag.wall++;
        g_drag.wallAt += wallAt;
        g_pullWanted.step = VrVector3 { };
        return;
      }

      VrVector3 to = easeOut(keepApart(at + step, at), at, stepLength);

      {
        float off = vrLength(VrVector3 { to.x - at.x - step.x, to.y - at.y - step.y, 0.0f });

        if (off > 0.01f * u) {
          g_keptOut++;
          g_keptOutCm += off / u * 100.0f;
        }
      }

      vrNvseRunRefNumbers(g_dragScript, reinterpret_cast<void*>(wanted.actor), to.x, to.y, at.z);
      traceLine("loop SetPosEx", (to.x - at.x) / VrGameUnitsPerMetre * 100.0f, (to.y - at.y) / VrGameUnitsPerMetre * 100.0f, holding ? 1.0f : 0.0f);
      vrNetNoteNpcDrag(wanted.actor, VrVector3 { to.x, to.y, at.z });
      g_pullWanted.step = VrVector3 { };

      VrVector3 after = read<VrVector3>(wanted.actor, VrGame::RefLocation);
      g_ownActor = wanted.actor;
      g_ownAfter = after;
      // 10/11: as in 1.0, his walk's speed from where the drag put him
      (void) intended;
      g_dragMoved = after - at;
      g_drag.set++;
      g_drag.asked += stepLength;
      g_drag.there += vrLength(VrVector3 { after.x - at.x, after.y - at.y, 0.0f });
    }

    // 30/10 (Blade & Sorcery's staggers): one staggered at a time, the way he goes (across) and how far is left (m)
    struct Stagger {
      uintptr_t actor = 0;
      VrVector3 way   = { };
      float     left  = 0.0f;
    };

    Stagger g_stagger;
    constexpr float StaggerEase = 0.08f;   // s

    // His step this frame, from the main loop as a drag (not while a hand holds or drags anyone)
    void stepStagger(float dt, bool holding) {
      Stagger& s = g_stagger;

      if (!s.actor || s.left <= 0.002f || holding) {
        s = Stagger();
        return;
      }

      float step = std::max(s.left * (1.0f - std::exp(-dt / StaggerEase)), std::min(s.left, 0.002f));
      s.left -= step;

      if (!ensureLoop())
        return;

      g_pullWanted.actor = s.actor;
      g_pullWanted.step  = g_pullWanted.step + s.way * (step * VrGameUnitsPerMetre);
      g_pullWanted.loops = 0;
    }

    // 30/10: held by a hand, he turns to keep the side he was taken from towards the player (his face, his back)
    void turnToHolder(uintptr_t actor, float faceOff, float dt) {
      constexpr float TurnRate = 6.0f;   // Blade & Sorcery's turnSpeed
      uintptr_t self = player();

      if (!self || !ensureLoop())
        return;

      if (!g_turnTried) {
        g_turnTried  = true;
        g_turnScript = vrNvseCompile("ref rWho\nfloat a\nfloat b\nfloat c\nBegin Function { rWho, a, b, c }\n"
          "rWho.SetAngle Z a\nEnd\n");
        Logger::info(g_turnScript ? "VR: NPC touch: one held turns to face the player"
                                  : "VR: NPC touch: the turn script did not compile, held NPCs keep their heading");
      }

      VrVector3 me  = read<VrVector3>(self, VrGame::RefLocation);
      VrVector3 him = read<VrVector3>(actor, VrGame::RefLocation);
      float want = std::atan2(me.x - him.x, me.y - him.y) + faceOff;
      float now  = read<float>(actor, VrGame::RefHeading);
      float off  = std::remainder(want - now, 6.2831853f);

      if (std::fabs(off) < 0.05f || !std::isfinite(off))
        return;

      g_turnWanted.actor   = actor;
      g_turnWanted.degrees = (now + off * std::min(TurnRate * dt, 1.0f)) * 57.29578f;
      g_turnWanted.loops   = 0;
    }

    // 02/11 (user: holding him, walking with him, the hand must not come off him): the player's own step this frame,
    // carried to the one held as it is (Hard Bullet drags whom it holds as the player walks)
    VrVector3 g_carryStep = { };
    // 09/11: each hand's step this frame in the world (game units), the player's in it
    VrVector3 g_handStep[2] = { };

    void pullActor(uintptr_t actor, Touched& t, VrVector3 miss, float dt, VrVector3 lead = VrVector3 { }) {
      const float u = VrGameUnitsPerMetre;

      // 03/11 (user: one sitting taken stays sitting, broken): not dragged off his seat while he sits or gets up (his
      // furniture's animation holds him; asked to stand in updateRestrained)
      if (sitState(actor) > 0) {
        t.pull    = VrVector3 { };
        t.pullFor = 0.0f;
        return;
      }
      miss.z = 0.0f;
      float length = vrLength(miss) / u;
      VrVector3 wanted = length > PullSlack
        ? miss * (std::min((length - PullSlack) * PullGain, PullMost) / (length * u)) : VrVector3 { };
      t.pull = t.pull + (wanted - t.pull) * (1.0f - std::exp(-dt / PullEase));

      VrVector3 carry = { g_carryStep.x, g_carryStep.y, 0.0f };

      // 09/11 (user: dragged, he comes frames late): the hand pulling him, its own step this frame (beyond the player's,
      // carried already) along the way it pulls goes to him at once; the spring above only closes what is left
      VrVector3 follow = { };

      // 10/11 (the log: held, the place on him jumped up to 26 cm a frame, 4 to 8 cm before 09/11): off
      constexpr bool FollowHand = false;

      if (FollowHand && length > PullSlack) {
        VrVector3 way = miss * (1.0f / (length * u));
        VrVector3 handOwn = { lead.x - carry.x, lead.y - carry.y, 0.0f };
        float along = vrDot(handOwn, way);

        if (along > 0.0f && along < 0.5f * u)
          follow = way * along;
      }

      if ((vrLength(t.pull) < 0.03f && vrLength(carry) < 0.002f * u && vrLength(follow) < 0.002f * u) || !closeCallsMatch()) {
        t.pullFor = 0.0f;
        return;
      }

      VrVector3 at = read<VrVector3>(actor, VrGame::RefLocation);

      if (t.pullFor <= 0.0f)
        t.pullFrom = at;

      if ((t.pullFor += dt) >= 1.0f) {
        if (g_logs++ < 200)
          Logger::info(str::format("VR: NPC touch: pulled at ", vrLength(t.pull), " m/s, he went ",
            vrLength(VrVector3 { at.x - t.pullFrom.x, at.y - t.pullFrom.y, 0.0f }) / u / t.pullFor, " m/s"));

        t.pullFor  = 0.0f;
      }

      // From the game's main loop, as climbing moves the player
      ensureLoop();

      g_pullWanted.actor = actor;
      g_pullWanted.velocity = t.pull * (u / PullHavokUnit);
      g_pullWanted.step = g_pullWanted.step + t.pull * (u * dt) + carry + follow;
      g_pullWanted.loops = 0;
    }
  }


  namespace {
    // 28/10: the people's skin, an ellipsoid per bone in its own axes (m), measured from the game's meshes
    struct Shape {
      const char* bone;
      VrVector3   centre;
      VrVector3   half;
    };

    constexpr Shape Shapes[] = {
      { "Bip01 Head",       { 0.0707f,  0.0242f,  0.0001f }, { 0.1013f, 0.0936f, 0.0719f } },
      { "Bip01 Neck1",      { 0.0811f,  0.0011f,  0.0001f }, { 0.0563f, 0.0683f, 0.0658f } },
      { "Bip01 Spine2",     { 0.1344f,  0.0123f, -0.0011f }, { 0.1136f, 0.1341f, 0.1650f } },
      { "Bip01 Spine1",     { 0.0692f,  0.0197f,  0.0000f }, { 0.0716f, 0.1159f, 0.1376f } },
      { "Bip01 Spine",      { 0.0562f,  0.0150f, -0.0011f }, { 0.0749f, 0.1167f, 0.1394f } },
      { "Bip01 Pelvis",     { 0.0051f,  0.0137f,  0.0000f }, { 0.1123f, 0.1236f, 0.1708f } },
      { "Bip01 L Clavicle", { 0.0813f,  0.0071f,  0.0218f }, { 0.0752f, 0.0795f, 0.0523f } },
      { "Bip01 R Clavicle", { 0.0830f,  0.0066f, -0.0222f }, { 0.0756f, 0.0795f, 0.0523f } },
      { "Bip01 L UpperArm", { 0.1164f, -0.0049f, -0.0059f }, { 0.1053f, 0.0580f, 0.0560f } },
      { "Bip01 R UpperArm", { 0.1180f, -0.0059f,  0.0059f }, { 0.1097f, 0.0553f, 0.0553f } },
      { "Bip01 L Forearm",  { 0.1288f, -0.0113f, -0.0005f }, { 0.1380f, 0.0467f, 0.0436f } },
      { "Bip01 R Forearm",  { 0.1319f, -0.0043f,  0.0022f }, { 0.1212f, 0.0471f, 0.0436f } },
      { "Bip01 L Hand",     { 0.1247f,  0.0071f, -0.0025f }, { 0.0860f, 0.0230f, 0.0496f } },
      { "Bip01 R Hand",     { 0.1247f,  0.0071f,  0.0025f }, { 0.0860f, 0.0230f, 0.0496f } },
      { "Bip01 L Thigh",    { 0.2487f,  0.0148f,  0.0062f }, { 0.2039f, 0.0939f, 0.0843f } },
      { "Bip01 R Thigh",    { 0.2513f,  0.0207f, -0.0058f }, { 0.2108f, 0.0902f, 0.0847f } },
      { "Bip01 L Calf",     { 0.2165f, -0.0176f,  0.0087f }, { 0.1840f, 0.0645f, 0.0571f } },
      { "Bip01 R Calf",     { 0.2161f, -0.0199f,  0.0002f }, { 0.1760f, 0.0731f, 0.0683f } },
      { "Bip01 L Foot",     { 0.0361f,  0.0639f,  0.0046f }, { 0.0539f, 0.1217f, 0.0468f } },
      { "Bip01 R Foot",     { 0.0361f,  0.0639f, -0.0046f }, { 0.0539f, 0.1217f, 0.0468f } },
    };
    constexpr uint32_t ShapeCount = sizeof(Shapes) / sizeof(Shapes[0]);
    // The vanilla skeleton's spine to neck (m), against which each actor's shapes are scaled
    constexpr float SkeletonSpine = 0.4802f;
    // 28/10: the meshes' ellipsoids this much bigger (simulated: half the skin on or inside them)
    // 28/10 (user's prints: the hand rests on the skin exactly): the meshes' own size, the hand 1 cm thick
    constexpr float ShapeGrow  = 1.0f;
    constexpr float HandOnSkin = 0.01f;
    // 28/10: the hand shown, a body of its own: steps (m), its fastest (m/s), this far from the controller it goes
    // through (m); the shapes joined this smoothly (m)
    constexpr float HandStep    = 0.01f;
    // 01/11: increased to 12.0 m/s so fast punches don't lag behind controller
    constexpr float HandFastest = 12.0f;
    constexpr float HandFar     = 0.20f;
    constexpr float HandFollow  = 0.025f;
    // 28/10: each hand's last two shifts, for their median
    VrVector3 g_lastShifts[2][2] = { };
    uint32_t  g_lastShiftCount[2] = { };
    VrVector3 g_smoothShift[2] = { };
    constexpr float ShiftEase = 0.03f;
    // 28/10: let go, the hand goes back to the controller this fast (m/s) (01/11: 8.0 m/s)
    constexpr float HandReturn  = 8.0f;
    bool      g_returning[2] = { };
    constexpr float SkinSmooth  = 0.03f;
    VrVector3 g_body[2]      = { };
    bool      g_bodyValid[2] = { };
    bool      g_through[2]   = { };

    struct ShapeBones {
      uintptr_t actor = 0;
      uintptr_t root  = 0;
      uintptr_t node[ShapeCount] = { };
      float     scale = 1.0f;
      uint32_t  age   = 0;
    };

    ShapeBones g_shapeBones[MaxTouched];
    uint32_t   g_shapeAge = 0;

    ShapeBones* shapeBonesFor(uintptr_t actor) {
      uintptr_t root3D = slot<Get3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr);
      uintptr_t root = root3D ? vrGameAsNode(root3D) : 0;

      if (!root)
        return nullptr;

      ShapeBones* slotFor = nullptr;

      for (ShapeBones& s : g_shapeBones) {
        if (s.actor == actor && s.root == root) {
          s.age = ++g_shapeAge;
          return &s;
        }

        if (!slotFor || s.age < slotFor->age)
          slotFor = &s;
      }

      *slotFor = ShapeBones();
      slotFor->actor = actor;
      slotFor->root  = root;
      slotFor->age   = ++g_shapeAge;

      for (uint32_t i = 0; i < ShapeCount; i++)
        slotFor->node[i] = vrFindGameObject(root, Shapes[i].bone, SkeletonDepth);

      uintptr_t spine = vrFindGameObject(root, "Bip01 Spine", SkeletonDepth);
      uintptr_t neck  = vrFindGameObject(root, "Bip01 Neck1", SkeletonDepth);

      if (spine && neck)
        slotFor->scale = std::clamp(vrLength(position(neck) - position(spine)) / VrGameUnitsPerMetre / SkeletonSpine, 0.6f, 2.0f);

      return slotFor;
    }

    // 28/10: this frame's shapes of the people near (world: middle, axes, half sizes with the hand's thickness)
    struct ShapeNow {
      VrVector3      centre;
      VrGameRotation r;
      VrVector3      half;
    };

    ShapeNow g_shapesNow[MaxTouched * ShapeCount];
    uint32_t g_shapesNowCount = 0;

    void gatherShapes(float thickness) {
      const float u = VrGameUnitsPerMetre;
      g_shapesNowCount = 0;
      // 28/10 (user: the head cut off in the hand, the fingers on its ball): the part cut off, for two minutes
      if (g_cutNode && std::chrono::steady_clock::now() - g_cutNodeAt < std::chrono::minutes(2) && cutNodeAlive()) {
        const char* name = read<const char*>(g_cutNode, VrGame::ObjectName);

        if (name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 16) && std::strncmp(name, "DismemberedLimb", 15) == 0) {
          for (uint32_t s = 0; s < ShapeCount && g_shapesNowCount < MaxTouched * ShapeCount; s++) {
            uintptr_t bone = vrFindGameObject(g_cutNode, Shapes[s].bone, 20);

            if (!bone)
              continue;

            ShapeNow& n = g_shapesNow[g_shapesNowCount++];
            n.r      = rotation(bone);
            n.centre = position(bone) + n.r * (Shapes[s].centre * (u * g_cutScale));
            n.half   = Shapes[s].half * (u * g_cutScale * ShapeGrow) + VrVector3 { thickness, thickness, thickness };
          }
        } else {
          g_cutNode = 0;
        }
      }

      for (uint32_t a = 0; a < g_reachCount && g_shapesNowCount + ShapeCount <= MaxTouched * ShapeCount; a++) {
        ShapeBones* bones = shapeBonesFor(g_reach[a]);

        for (uint32_t s = 0; bones && s < ShapeCount; s++) {
          if (!bones->node[s])
            continue;

          ShapeNow& n = g_shapesNow[g_shapesNowCount++];
          n.r      = rotation(bones->node[s]);
          n.centre = position(bones->node[s]) + n.r * (Shapes[s].centre * (u * bones->scale));
          n.half   = Shapes[s].half * (u * bones->scale * ShapeGrow) + VrVector3 { thickness, thickness, thickness };
        }
      }
    }

    // How far a point is out of the people's skin (game units, inside below nought): each ellipsoid's distance
    // joined by a smooth minimum
    float skinDistance(const VrVector3& p) {
      const float smooth = SkinSmooth * VrGameUnitsPerMetre;
      float total = 1e30f;

      for (uint32_t i = 0; i < g_shapesNowCount; i++) {
        const ShapeNow& n = g_shapesNow[i];
        VrVector3 l = vrTranspose(n.r) * (p - n.centre);

        // Far from this one (a metre): it does not count
        if (std::fabs(l.x) > n.half.x + VrGameUnitsPerMetre || std::fabs(l.y) > n.half.y + VrGameUnitsPerMetre
         || std::fabs(l.z) > n.half.z + VrGameUnitsPerMetre)
          continue;

        float k0 = vrLength(VrVector3 { l.x / n.half.x, l.y / n.half.y, l.z / n.half.z });
        float k1 = vrLength(VrVector3 { l.x / (n.half.x * n.half.x), l.y / (n.half.y * n.half.y), l.z / (n.half.z * n.half.z) });
        float d = k1 > 1e-9f ? k0 * (k0 - 1.0f) / k1 : -std::min({ n.half.x, n.half.y, n.half.z });

        if (total > 1e29f) {
          total = d;
        } else {
          float h = std::max(smooth - std::fabs(total - d), 0.0f) / smooth;
          total = std::min(total, d) - h * h * h * smooth / 6.0f;
        }
      }

      return total;
    }

    // The hand (its palm, middle and fingertips, as one) moved out of the skin along its slope
    VrVector3 outOfSkin(VrVector3 palm, const VrVector3& toFingers) {
      const float e = 0.002f * VrGameUnitsPerMetre;

      for (uint32_t pass = 0; pass < 4; pass++) {
        // 28/10 (the recording: in a crease the push flipped as the deepest point changed): the pushes averaged
        VrVector3 points[3] = { palm, palm + toFingers * 0.5f, palm + toFingers };
        VrVector3 push = { };
        uint32_t inside = 0;

        for (const VrVector3& p : points) {
          float d = skinDistance(p);

          if (d >= 0.0f)
            continue;

          VrVector3 slope = {
            skinDistance(p + VrVector3 { e, 0.0f, 0.0f }) - d,
            skinDistance(p + VrVector3 { 0.0f, e, 0.0f }) - d,
            skinDistance(p + VrVector3 { 0.0f, 0.0f, e }) - d,
          };
          float slopeLength = vrLength(slope);

          if (slopeLength < 1e-9f)
            continue;

          push = push + slope * (-d / slopeLength);
          inside++;
        }

        if (!inside)
          break;

        palm = palm + push * (1.0f / float(inside));
      }

      return palm;
    }

    bool inSkin(const VrVector3& palm, const VrVector3& toFingers) {
      return skinDistance(palm) < 0.0f || skinDistance(palm + toFingers * 0.5f) < 0.0f || skinDistance(palm + toFingers) < 0.0f;
    }
  }


  namespace {
    std::FILE* g_record = nullptr;
    uint32_t   g_recorded = 0;
    float      g_recordTime = 0.0f;

    void record(const VrNpcTouchHand hands[2], const VrNpcTouchResult& result, float dt) {
      const float u = VrGameUnitsPerMetre;
      g_recordTime += dt;

      if (g_recorded >= 8000)
        return;

      for (uint32_t h = 0; h < 2; h++) {
        bool touching = vrLength(result.shift[h]) > 1e-3f || g_hands[h].held;

        if (!hands[h].tracked || !touching)
          continue;

        if (!g_record) {
          g_record = std::fopen("FalloutNV_touch.csv", "w");

          if (!g_record) {
            g_recorded = 8000;
            return;
          }

          std::fprintf(g_record, "t,hand,held,through,palm_x,palm_y,palm_z,fing_x,fing_y,fing_z,shift_x,shift_y,shift_z,"
            "head_x,head_y,head_z,head_rx,head_ry,head_rz,neck_x,neck_y,neck_z\n");
          Logger::info("VR: NPC touch: the touch is recorded in FalloutNV_touch.csv");
        }

        VrVector3 head = { }, neck = { }, headX = { };

        for (uint32_t i = 0; i < g_capsuleCount; i++) {
          if (g_capsules[i].part < PartCount && std::strcmp(Parts[g_capsules[i].part].name, "head") == 0 && g_capsules[i].bone) {
            head  = position(g_capsules[i].bone);
            headX = rotation(g_capsules[i].bone) * VrVector3 { 1.0f, 0.0f, 0.0f };
            uintptr_t parent = read<uintptr_t>(g_capsules[i].bone, VrGame::ObjectParent);
            neck  = parent ? position(parent) : VrVector3 { };
            break;
          }
        }

        std::fprintf(g_record, "%.4f,%u,%d,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f\n",
          g_recordTime, h, g_hands[h].held ? 1 : 0, g_through[h] ? 1 : 0,
          hands[h].palm.x / u, hands[h].palm.y / u, hands[h].palm.z / u,
          hands[h].fingers.x / u, hands[h].fingers.y / u, hands[h].fingers.z / u,
          result.shift[h].x / u, result.shift[h].y / u, result.shift[h].z / u,
          head.x / u, head.y / u, head.z / u, headX.x, headX.y, headX.z, neck.x / u, neck.y / u, neck.z / u);

        if (++g_recorded % 200 == 0)
          std::fflush(g_record);
      }
    }
  }


  static void closeQuartersNow(bool active);


  void vrNpcTouchCloseQuarters(bool active) {
    g_closeWanted = active;
    g_closeNow    = &closeQuartersNow;

    if (!ensureLoop())
      closeQuartersNow(active);
  }


  static void closeQuartersNow(bool active) {
    uintptr_t self = player();
    bool listed = g_enabled && self
      && VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
      && VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t));

    if (!listed || !closeCallsMatch()) {
      if (self && g_playerNarrowed && g_closeCalls > 0)
        narrow(self, 0.0f);

      for (uintptr_t& a : g_narrowed)
        a = 0;

      g_playerNarrowed = false;
      return;
    }

    const float u = VrGameUnitsPerMetre;
    VrVector3 at = read<VrVector3>(self, VrGame::RefLocation);
    auto actors  = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
    auto end     = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
    bool seen[MaxTouched] = { };
    bool anyone = false;

    for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end; i++) {
      uintptr_t actor = actors[i];

      if (!actor || actor == self || !(slot<IsActorFn>(actor, VrGame::RefIsActorSlot)(actor, nullptr) & 0xFF))
        continue;

      VrVector3 location = read<VrVector3>(actor, VrGame::RefLocation);
      float across = vrLength(VrVector3 { location.x - at.x, location.y - at.y, 0.0f }) / u;
      bool  alive  = !(slot<IsDeadFn>(actor, VrGame::ActorIsDeadSlot)(actor, nullptr, 0) & 0xFF);
      int32_t index = -1;

      for (uint32_t k = 0; k < MaxTouched; k++)
        if (g_narrowed[k] == actor)
          index = int32_t(k);

      if (index >= 0)
        seen[index] = true;

      bool wanted = active && alive && std::fabs(location.z - at.z) < 2.0f * u
        && across < (index >= 0 ? CloseFar : CloseNear);

      if (wanted && index < 0) {
        Bones bones;

        if (!findBones(actor, bones))
          continue;

        float headHeight = (position(bones.node[Head]).z - location.z) / u;

        if (headHeight < HeadLowest || headHeight > HeadHighest || knockStage(actor))
          continue;

        for (uint32_t k = 0; k < MaxTouched && index < 0; k++) {
          if (!g_narrowed[k]) {
            index = int32_t(k);
            g_narrowed[k] = actor;
            seen[k] = true;
            narrow(actor, CloseShare);
          }
        }
      } else if (!wanted && index >= 0) {
        // 28/10 (crash in Havok right after a cut): one dead (his ragdoll taking over) is only forgotten
        if (alive)
          narrow(actor, 0.0f);

        g_narrowed[index] = 0;
      }

      anyone |= wanted;
    }

    // Narrowed ones no longer among the actors near: forgotten (not touched again)
    for (uint32_t k = 0; k < MaxTouched; k++)
      if (g_narrowed[k] && !seen[k])
        g_narrowed[k] = 0;

    if (anyone != g_playerNarrowed) {
      g_playerNarrowed = anyone;
      narrow(self, anyone ? CloseShare : 0.0f);
    }
  }


  namespace {
    void cutBodies(uintptr_t node, uint32_t depth, uintptr_t* bodies, uint32_t& count) {
      if (!node || depth > 20 || count >= 7)
        return;

      if (uintptr_t body = movingBody(node))
        bodies[count++] = body;

      uintptr_t asNode = vrGameAsNode(node);

      if (!asNode)
        return;

      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t childCount = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < childCount; i++)
        cutBodies(children[i], depth + 1, bodies, count);
    }

    bool cutNodeValid() {
      if (!g_cutNode || std::chrono::steady_clock::now() - g_cutNodeAt > std::chrono::minutes(2) || !cutNodeAlive())
        return false;

      const char* name = read<const char*>(g_cutNode, VrGame::ObjectName);
      return name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 16) && std::strncmp(name, "DismemberedLimb", 15) == 0;
    }
  }


  bool vrNpcTouchCutPartBodies(void* body, void*& heaviest, void** others, uint32_t& otherCount) {
    otherCount = 0;
    heaviest = nullptr;

    if (!g_enabled || !body || !cutNodeValid())
      return false;

    uintptr_t bodies[7] = { };
    uint32_t count = 0;
    cutBodies(g_cutNode, 0, bodies, count);
    bool found = false;
    uint32_t best = 0;

    for (uint32_t i = 0; i < count; i++) {
      found |= bodies[i] == reinterpret_cast<uintptr_t>(body);

      if (read<float>(bodies[i], VrGame::BodyInverseMass) < read<float>(bodies[best], VrGame::BodyInverseMass))
        best = i;
    }

    if (!found)
      return false;

    heaviest = reinterpret_cast<void*>(bodies[best]);

    for (uint32_t i = 0; i < count && otherCount < 6; i++)
      if (i != best)
        others[otherCount++] = reinterpret_cast<void*>(bodies[i]);

    return true;
  }


  namespace {

    bool g_lastPartWhole = false;

    // 31/10 (user, prints: run the NPC through with the knife, out of his back, and lift him on it): a dead body's
    // part the blade's tip is in (its ragdoll's bone, once dynamic), the nearest within its skin
    void* deadBodyAt(const VrVector3& point) {
      uintptr_t self = player();

      if (!self || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
       || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return nullptr;

      const float u = VrGameUnitsPerMetre;
      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
      uintptr_t best = 0;
      float bestIn = 1.0f;

      for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end; i++) {
        uintptr_t actor = actors[i];

        if (!actor || actor == self || !(slot<IsActorFn>(actor, VrGame::RefIsActorSlot)(actor, nullptr) & 0xFF))
          continue;

        if (vrLength(read<VrVector3>(actor, VrGame::RefLocation) - point) > 3.0f * u)
          continue;

        if (!(slot<IsDeadFn>(actor, VrGame::ActorIsDeadSlot)(actor, nullptr, 0) & 0xFF))
          continue;

        Bones bones;

        if (!findBones(actor, bones))
          continue;

        for (uint32_t q = 0; q < PartCount; q++) {
          if (!hasPart(bones, q))
            continue;

          VrVector3 a, b;
          segment(bones, q, a, b);
          float in = vrLength(point - closest(a, b, point)) / std::max(Parts[q].radius * u, 1e-3f);

          if (in < bestIn) {
            bestIn = in;
            best   = bones.node[Parts[q].from];
          }
        }
      }

      uintptr_t body = best ? movingBody(best) : 0;
      g_lastPartWhole = body != 0;

      if (body) {
        static uint32_t logs = 0;

        if (logs++ < 12)
          Logger::info(str::format("VR: NPC touch: a dead body run through on the blade by its '",
            read<const char*>(best, VrGame::ObjectName), "'"));
      }

      return reinterpret_cast<void*>(body);
    }

  }


  bool vrNpcTouchLastPartWhole() {
    return g_lastPartWhole;
  }


  void* vrNpcTouchCutPartAt(const VrVector3& point) {
    g_lastPartWhole = false;

    if (!g_enabled)
      return nullptr;

    if (!g_cutNode || std::chrono::steady_clock::now() - g_cutNodeAt > std::chrono::minutes(2) || !cutNodeAlive())
      return deadBodyAt(point);

    const char* name = read<const char*>(g_cutNode, VrGame::ObjectName);

    if (!name || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 16) || std::strncmp(name, "DismemberedLimb", 15) != 0)
      return deadBodyAt(point);

    const float u = VrGameUnitsPerMetre;

    for (uint32_t s = 0; s < ShapeCount; s++) {
      uintptr_t bone = vrFindGameObject(g_cutNode, Shapes[s].bone, 20);

      if (!bone)
        continue;

      VrGameRotation r = rotation(bone);
      VrVector3 centre = position(bone) + r * (Shapes[s].centre * (u * g_cutScale));
      VrVector3 half   = Shapes[s].half * (u * g_cutScale);
      VrVector3 local  = vrTranspose(r) * (point - centre);

      if (vrLength(VrVector3 { local.x / half.x, local.y / half.y, local.z / half.z }) >= 1.0f)
        continue;

      uintptr_t body = movingBody(bone);
      body = body ? body : partBody(g_cutNode, nullptr, 0);
      return reinterpret_cast<void*>(body);
    }

    return deadBodyAt(point);
  }


  float vrNpcTouchSurfaceDistance(const VrVector3& point) {
    float distance = g_shapesNowCount ? skinDistance(point) : 1e30f;

    // 30/10: a creature's bones' capsules
    for (uint32_t i = 0; i < g_capsuleCount; i++) {
      const Capsule& c = g_capsules[i];

      if (c.part >= PartCount)
        distance = std::min(distance, vrLength(point - closest(c.a, c.b, point)) - c.radius);
    }

    return distance;
  }


  namespace {
    // 28/10: the neck wrung past this (radians) snaps; the forearm forced this far past where it goes (m) with the
    // upper arm held, or yanked this far off (m) this fast (m/s) by one hand, breaks; broken, it bends this much the
    // wrong way (radians)
    // (past what his head turns with the hands, from how they took him)
    constexpr float NeckSnap      = 0.5f;
    // 28/10: both hands on his head, it turns with them this far through his neck and his head (radians)
    constexpr float NeckFollow    = 0.5f;
    constexpr float HeadFollow    = 0.4f;
    constexpr float ArmBreakMiss  = 0.18f;
    constexpr float ArmYankMiss   = 0.32f;
    constexpr float ArmYankSpeed  = 1.5f;
    // 02/11: a hold breaks no bone before this (s)
    constexpr float ArmBreakGrace = 0.5f;
    constexpr float BrokenBend    = 0.7f;

    struct Broken {
      uintptr_t actor = 0;
      bool      left  = false;
    };

    Broken   g_broken[8];
    uint32_t g_nextBroken = 0;

    uint32_t partNamed(const char* name) {
      for (uint32_t p = 0; p < PartCount; p++)
        if (std::strcmp(Parts[p].name, name) == 0)
          return p;

      return NoPart;
    }

    // The game's cripple sound at him, then what follows (FXCrippleHead, FalloutNV.esm 0006EB55)
    void* crackScript(const char* then) {
      std::string withSound = str::format("ref rWho\nref rSound\nBegin Function { rWho }\n"
        "set rSound to GetFormFromMod \"FalloutNV.esm\" \"06EB55\"\nif rSound\nrWho.PlaySound3D rSound\nendif\n", then, "\nEnd\n");
      void* script = vrNvseCompile(withSound.c_str());

      if (!script)
        script = vrNvseCompile(str::format("ref rWho\nBegin Function { rWho }\n", then, "\nEnd\n").c_str());

      return script;
    }

    bool isBroken(uintptr_t actor, bool left) {
      for (const Broken& b : g_broken)
        if (b.actor == actor && b.left == left)
          return true;

      return false;
    }

    void breakNeck(uintptr_t actor) {
      static void* script = nullptr;
      static bool tried = false;

      if (!tried) {
        tried  = true;
        script = crackScript("rWho.Kill player");
      }

      for (uint32_t h = 0; h < 2; h++)
        if (g_hands[h].held == actor)
        {
          letGo(g_hands[h], h, "his neck broken");
          g_cutRegrip[h] = true;
          g_cutAt[h]     = std::chrono::steady_clock::now();
          g_snapHead[h]  = true;
          g_snapActor    = actor;
        }

      for (Restrained& r : g_restrained) {
        if (r.actor == actor) {
          freeActor(actor, r.speed);
          r = Restrained();
        }
      }

      g_pullWanted = PullWanted();

      // 28/10 (crash in Havok killing him in the frame, his head still turned): from the main loop
      if (script) {
        later(actor, script, 0);
        vrNetNoteNpcAct(VrNetNpcAct::Kill, actor, 0.0f);
      }

      Logger::info(str::format("VR: NPC touch: his neck is broken (form ", std::hex, read<uint32_t>(actor, VrGame::FormId), ")",
        script ? "" : " (the script did not compile)"));
    }

    void breakArm(uintptr_t actor, bool left) {
      static void* scripts[2] = { };
      static bool tried = false;

      if (!tried) {
        tried = true;
        scripts[0] = crackScript("rWho.DamageAV RightAttackCondition 100");
        scripts[1] = crackScript("rWho.DamageAV LeftAttackCondition 100");
      }

      g_broken[g_nextBroken++ % 8] = { actor, left };
      void* script = scripts[left ? 1 : 0];

      if (script) {
        later(actor, script, 0);
        vrNetNoteNpcAct(VrNetNpcAct::Cripple, actor, 0.0f, VrVector3 { }, VrVector3 { }, left ? 1.0f : 0.0f);
      }

      // 05/11 (the game disarms when an arm is crippled by a hit, 0x0089F580, the right arm always; a script's DamageAV does
      // not): his right arm snapped, he lets the gun fall
      if (!left) {
        static void* dropScript = nullptr;
        static bool  dropTried  = false;

        if (!dropTried) {
          dropTried  = true;
          dropScript = vrNvseCompile("ref rWho\nref rWhom\nBegin Function { rWho }\nset rWhom to rWho.GetEquippedObject 5\n"
            "if rWhom\nrWho.Drop rWhom 1\nendif\nEnd\n");
        }

        if (dropScript)
          later(actor, dropScript, 0);
      }

      Logger::info(str::format("VR: NPC touch: his ", left ? "left" : "right", " arm is broken", script ? "" : " (the script did not compile)"));
    }

    // A broken arm's forearm bent the wrong way at the elbow
    void bendBroken(uintptr_t actor, const Bones& bones) {
      for (const Broken& b : g_broken) {
        if (b.actor != actor)
          continue;

        uintptr_t upper = bones.node[b.left ? LUpperArm : RUpperArm];
        uintptr_t fore  = bones.node[b.left ? LForearm : RForearm];
        uintptr_t hand  = bones.node[b.left ? LHand : RHand];

        if (!upper || !fore || !hand)
          continue;

        VrVector3 upperWay = position(fore) - position(upper);
        VrVector3 foreWay  = position(hand) - position(fore);
        VrVector3 hinge    = cross(upperWay, foreWay);

        if (vrLength(hinge) < 1e-3f * vrLength(upperWay) * vrLength(foreWay))
          hinge = cross(upperWay, VrVector3 { 0.0f, 0.0f, 1.0f });

        if (vrLength(hinge) < 1e-6f)
          continue;

        VrVector3 wrong = turnBy(unit(hinge) * -BrokenBend) * upperWay;
        turnBone(fore, turnBetween(foreWay, wrong));
      }
    }
  }


  namespace {
    uintptr_t g_undergroundLogged[16] = { };
    uint32_t  g_undergroundNext = 0;
    float     g_undergroundIn = 0.0f;

    // How far below the world a point is (m): the game's ray from 1.5 m above it down to it, 0 if it meets nothing
    // (nothing under it within a metre: under a table or an awning a body lies on something, below the ground on
    // nothing, the ground being one-sided)
    float buriedBy(const VrVector3& point) {
      const float u = VrGameUnitsPerMetre;
      float fraction = 1.0f;

      if (!vrClimbWorldBetween(point + VrVector3 { 0.0f, 0.0f, 1.5f * u }, point, &fraction))
        return 0.0f;

      if (vrClimbWorldBetween(point, point - VrVector3 { 0.0f, 0.0f, 1.0f * u }))
        return 0.0f;

      return (1.0f - fraction) * 1.5f;
    }

    void checkUnderground(uintptr_t actor, const Bones& bones) {
      const float u = VrGameUnitsPerMetre;

      for (uintptr_t seen : g_undergroundLogged)
        if (seen == actor)
          return;

      VrVector3 feet = read<VrVector3>(actor, VrGame::RefLocation);
      VrVector3 pelvis = bones.node[Spine] ? position(bones.node[Spine]) : feet;
      float pelvisBuried = buriedBy(pelvis);
      float feetBuried = buriedBy(feet + VrVector3 { 0.0f, 0.0f, 0.05f * u });

      // 28/10 (user: the body on the ground stretched as the cut's bug was): his bones far from his reference too
      // (across: a tall one standing has his pelvis high above his feet)
      float stretched = vrLength(VrVector3 { pelvis.x - feet.x, pelvis.y - feet.y, 0.0f }) / u;

      if (pelvisBuried < 0.25f && feetBuried < 0.25f && stretched < 1.2f)
        return;

      g_undergroundLogged[g_undergroundNext++ % 16] = actor;
      bool dead = vrNpcTouchIsDead(actor);
      bool held = g_hands[0].held == actor || g_hands[1].held == actor;
      bool narrowed = false, cut = false;

      for (uintptr_t a : g_narrowed)
        narrowed |= a == actor;

      for (const CutParts& c : g_cutParts)
        cut |= c.actor == actor && c.parts;

      Logger::warn(str::format("VR: NPC touch: a body ", stretched >= 1.2f ? "stretched" : "below the ground", ": form ", std::hex, read<uint32_t>(actor, VrGame::FormId),
        std::dec, " at (", feet.x, ", ", feet.y, ", ", feet.z, "), his pelvis ", pelvisBuried, " m and his feet ", feetBuried,
        " m under it (", dead ? "dead" : "alive", held ? ", held" : "", cut ? ", parts cut off by the touch" : "",
        narrowed ? ", his controller narrowed" : "", g_pullWanted.actor == actor ? ", being dragged" : "",
        ", his bones ", vrLength(pelvis - feet) / u, " m from his reference)"));

      // 28/10: dead, below the ground and not held, lifted out of it
      if (dead && !held && pelvisBuried >= 0.25f)
        lift(actor);
    }

    // 28/10: a corpse found below the ground lifted out of it: his ragdoll's bodies given LiftSpeed upwards, at most
    // LiftFor
    constexpr float LiftSpeed = 4.0f;
    constexpr float LiftFor   = 1.0f;
    constexpr uintptr_t BodyLinearVelocity = 0x1B0;

    struct Lift {
      uintptr_t actor = 0;
      float     left  = 0.0f;
    };

    Lift g_lifts[4];

    void ragdollBodies(uintptr_t node, uint32_t depth, uintptr_t* bodies, uint32_t& count) {
      if (!node || depth > 40 || count >= 32)
        return;

      if (uintptr_t body = movingBody(node))
        bodies[count++] = body;

      uintptr_t asNode = vrGameAsNode(node);

      if (!asNode)
        return;

      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t childCount = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < childCount; i++)
        ragdollBodies(children[i], depth + 1, bodies, count);
    }

    void lift(uintptr_t actor) {
      for (Lift& l : g_lifts)
        if (l.actor == actor)
          return;

      for (Lift& l : g_lifts) {
        if (!l.actor) {
          l = { actor, LiftFor };
          return;
        }
      }
    }

    void updateLifts(float dt) {
      if (!VrGameMemory::readable(VrGame::HavokScale, sizeof(float)))
        return;

      const float u = VrGameUnitsPerMetre;
      float up = LiftSpeed * u * *reinterpret_cast<const float*>(VrGame::HavokScale);

      for (Lift& l : g_lifts) {
        if (!l.actor)
          continue;

        Bones bones;
        bool known = findBones(l.actor, bones) && bones.node[Spine];

        if (!known) {
          l = Lift();
          continue;
        }

        if (buriedBy(position(bones.node[Spine])) < 0.05f) {
          Logger::info(str::format("VR: NPC touch: the body below the ground (form ", std::hex, read<uint32_t>(l.actor, VrGame::FormId),
            std::dec, ") is lifted out of it"));
          l = Lift();
          continue;
        }

        if ((l.left -= dt) <= 0.0f) {
          Logger::warn(str::format("VR: NPC touch: the body below the ground (form ", std::hex, read<uint32_t>(l.actor, VrGame::FormId),
            std::dec, ") could not be lifted out of it"));
          l = Lift();
          continue;
        }

        uintptr_t root = slot<Get3DFn>(l.actor, VrGame::RefGet3DSlot)(l.actor, nullptr);
        uintptr_t bodies[32] = { };
        uint32_t count = 0;
        ragdollBodies(root, 0, bodies, count);

        for (uint32_t i = 0; i < count; i++) {
          alignas(16) float value[4];
          std::memcpy(value, reinterpret_cast<void*>(bodies[i] + BodyLinearVelocity), sizeof(value));
          value[0] = 0.0f;
          value[1] = 0.0f;
          // 04/12: FNVVR's Havok touches kept for the crash log (a crash in Havok's heap, 04/12 00:44:59)
          vrCrashHavokTouch("NPC touch: a body below the ground lifted (its ragdoll's velocities written)", read<uint32_t>(l.actor, VrGame::FormId));
          value[2] = up;
          std::memcpy(reinterpret_cast<void*>(bodies[i] + BodyLinearVelocity), value, sizeof(value));
          reinterpret_cast<void (__fastcall*)(uintptr_t, void*)>(VrGame::EntityActivate)(bodies[i], nullptr);
        }
      }
    }

    // 28/10: a creature's bones as capsules (Bip01 bones to their Bip01 children): its trunk, neck, head and tail's
    // root this share of the bone's length round (within these, m), its limbs this share
    constexpr float CreatureTrunk[3] = { 0.55f, 0.04f, 0.22f };
    constexpr float CreatureLimb[3]  = { 0.28f, 0.02f, 0.09f };
    uint32_t g_creatureCapsules = 0;

    bool trunkBone(const char* name) {
      for (const char* word : { "Spine", "Pelvis", "Neck", "Head", "Ribcage", "Body", "Abdomen", "Thorax", "Tail1", "Tail01" })
        if (std::strstr(name, word))
          return true;

      return false;
    }

    void creatureBones(uintptr_t actor, uintptr_t node, uint32_t depth, uint32_t first) {
      const float u = VrGameUnitsPerMetre;
      uintptr_t asNode = depth < 40 ? vrGameAsNode(node) : 0;

      if (!asNode)
        return;

      const char* name = read<const char*>(node, VrGame::ObjectName);
      bool bone = name && std::strncmp(name, "Bip01", 5) == 0;
      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t count = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < count; i++) {
        uintptr_t child = children[i];

        if (!child)
          continue;

        const char* childName = read<const char*>(child, VrGame::ObjectName);

        if (bone && childName && std::strncmp(childName, "Bip01", 5) == 0 && vrGameAsNode(child)
         && g_creatureCapsules < MaxCreatureCapsules && g_capsuleCount < MaxCapsules) {
          VrVector3 a = position(node), b = position(child);
          float length = vrLength(b - a) / u;

          if (std::isfinite(length) && length > 0.02f && length < 1.2f) {
            const float* shape = trunkBone(name) ? CreatureTrunk : CreatureLimb;
            Capsule& c = g_capsules[g_capsuleCount++];
            c.a      = a;
            c.b      = b;
            c.radius = std::clamp(length * shape[0], shape[1], shape[2]) * u;
            c.actor  = actor;
            // Its own bones numbered from its first: the same each frame, whoever else is near
            c.part   = PartCount + (g_creatureCapsules++ - first);
            c.bone   = node;
          }
        }

        creatureBones(actor, child, depth + 1, first);
      }
    }

    void addCreatureCapsules(uintptr_t actor) {
      uintptr_t root = slot<Get3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr);

      if (!root)
        return;

      uint32_t before = g_capsuleCount;
      uint32_t first  = g_creatureCapsules;
      creatureBones(actor, root, 0, first);

      static uint32_t creatureLogs = 0;

      if (g_capsuleCount > before && creatureLogs++ < 20)
        Logger::info(str::format("VR: NPC touch: a creature (form ", std::hex, read<uint32_t>(actor, VrGame::FormId), std::dec,
          ") within reach, ", g_creatureCapsules - first, " parts from its skeleton for the blade"));
    }

    // 04/11 (user: take what serves from the Ragdolls mod, MadAce's, for our physics): its ideas made here on the
    // ragdoll's own bodies, with no plugin and no skeleton of its own. Who dies with a hit noted just before, a person
    // not held by a hand: the killing hit's way on him decides how he goes down:
    // - he keeps the speed he had when he went limp;
    // - not moving and shot once (no shotgun, no melee, no huge hit): he stands a moment on his feet, then collapses;
    // - his hand (or both) goes to the wound, that arm kept stiff; his head and his trunk stiff, as a body still tense;
    // - running or hit from behind: his hands come forward to break the fall, his arms and his back stiff;
    // - shot again by an automatic weapon while he stands, his chest shakes.
    // Velocities in game units a second as that mod's (a Havok unit is 7 of them)
    constexpr uintptr_t ReactionBodyAngular = 0x1C0;
    constexpr uintptr_t WeaponNumProjectiles = 0x11E;
    constexpr uintptr_t WeaponSkillValue     = 0x15C;
    constexpr uint32_t  ActorValueExplosives = 35;

    struct HitNote {
      uintptr_t      actor = 0;
      VrVector3      at = { };
      int32_t        limb = -1;
      float          damage = 0.0f;
      const uint8_t* weapon = nullptr;
      bool           projectile = false;
      ULONGLONG      when = 0;
      VrVector3      way = { };          // 04/11: the way the shot went
      bool           pinChecked = false; // 04/11: seen by the nailing
      bool           spikeChecked = false; // 08/11: seen by the spikes stuck in him
    };

    HitNote g_hitNotes[8];
    uint32_t g_hitNoteNext = 0;

    struct AliveSeen {
      uintptr_t actor = 0;
      VrVector3 velocity = { };   // Havok units a second
      int32_t   sit = 0;
      bool      seen = false;
    };

    AliveSeen g_aliveSeen[32];

    struct DeathReaction {
      uintptr_t actor = 0;
      uint32_t  formId = 0;
      float     t = 0.0f;         // since his ragdoll moved (s)
      float     wait = 0.0f;      // for his ragdoll (s)
      bool      moving = false;   // his ragdoll has moved
      VrVector3 velocity = { };
      bool      stand = false, soft = false, shake = false;
      float     shakeWay = 1.0f;
      uint32_t  hands = 0;        // 0 none, 1 left, 2 right, 3 both
      float     grabRate = 2.0f;
      Bone      woundBone = NoBone;
      VrVector3 woundLocal = { };
      bool      stiffHead = false, stiffTorso = false, stiffLeftLeg = false, stiffRightLeg = false;
      ULONGLONG noteWhen = 0;
    };

    DeathReaction g_reactions[4];
    bool g_deathReactions = true;
    uint32_t g_reactionRandom = 0x2545F491u;

    uint32_t reactionRandom(uint32_t below) {
      g_reactionRandom ^= g_reactionRandom << 13;
      g_reactionRandom ^= g_reactionRandom >> 17;
      g_reactionRandom ^= g_reactionRandom << 5;
      return g_reactionRandom % below;
    }

    // A node's ragdoll body's speed set (game units a second, or Havok's as they are)
    void reactionVelocity(uintptr_t node, uintptr_t offset, const VrVector3& v, float scale) {
      uintptr_t body = node ? movingBody(node) : 0;

      if (!body)
        return;

      alignas(16) float value[4];
      std::memcpy(value, reinterpret_cast<void*>(body + offset), sizeof(value));
      value[0] = v.x * scale;
      value[1] = v.y * scale;
      value[2] = v.z * scale;
      std::memcpy(reinterpret_cast<void*>(body + offset), value, sizeof(value));
    }

    // 05/11 (the original's limbs have little damping of their own, a body goes limp): their turning taken away by this share,
    // 1 stiff as a rod, 0 limp, which the reaction lets fall as it ends
    void reactionStill(const Bones& bones, std::initializer_list<Bone> list, float stiffness = 1.0f) {
      for (Bone b : list) {
        uintptr_t body = bones.node[b] ? movingBody(bones.node[b]) : 0;

        if (!body)
          continue;

        alignas(16) float value[4];
        std::memcpy(value, reinterpret_cast<void*>(body + ReactionBodyAngular), sizeof(value));

        for (uint32_t i = 0; i < 3; i++)
          value[i] *= 1.0f - stiffness;

        std::memcpy(reinterpret_cast<void*>(body + ReactionBodyAngular), value, sizeof(value));
      }
    }

    bool reactionHeld(uintptr_t actor, uint32_t formId) {
      for (uint32_t h = 0; h < 2; h++)
        if (g_hands[h].held == actor || (formId && g_handHoldsRef[h] == formId))
          return true;

      return g_lodged.actor == actor || g_deathCalm.actor == actor;
    }

    void beginDeathReaction(uintptr_t actor, const AliveSeen& alive, const HitNote& note) {
      const float u = VrGameUnitsPerMetre;
      uint32_t formId = read<uint32_t>(actor, VrGame::FormId);
      Bones bones;

      if (reactionHeld(actor, formId) || alive.sit > 0 || !findBones(actor, bones))
        return;

      // 11/11 (co-op, the 22:00 session: killed here by the host's cut, "hands to the wound" here while the host's game sent his
      // body bone by bone): drawn by the other game's bones, he goes down as there (its reaction is in them)
      if (vrNetNpcPosedFromOther(actor)) {
        static uint32_t logs = 0;

        if (logs++ < 20)
          Logger::info(str::format("VR: Death reaction: none for ", std::hex, formId, std::dec,
            ": the other player's game draws him bone by bone (his fall comes from there)"));

        return;
      }

      DeathReaction* r = nullptr;

      for (DeathReaction& slot : g_reactions)
        if (!slot.actor || slot.actor == actor)
          r = &slot;

      if (!r)
        return;

      const uint8_t* weapon = note.weapon;
      bool weaponOk = weapon && VrGameMemory::readable(reinterpret_cast<uintptr_t>(weapon), WeaponSkillValue + 4)
        && read<uint8_t>(reinterpret_cast<uintptr_t>(weapon), VrGame::FormType) == VrGame::FormTypeWeapon;
      bool shotgun   = weaponOk && read<uint8_t>(reinterpret_cast<uintptr_t>(weapon), WeaponNumProjectiles) > 1;
      bool automatic = weaponOk && (read<uint8_t>(reinterpret_cast<uintptr_t>(weapon), VrGame::WeaponFlags) & VrGame::WeaponFlagAutomatic);
      bool melee     = !note.projectile || (weaponOk && read<uint8_t>(reinterpret_cast<uintptr_t>(weapon), VrGame::WeaponAnimationType) < 3);
      bool explosive = !weaponOk || read<uint32_t>(reinterpret_cast<uintptr_t>(weapon), WeaponSkillValue) == ActorValueExplosives;

      float toHavok = u * *reinterpret_cast<const float*>(VrGame::HavokScale);
      VrVector3 ground = { alive.velocity.x, alive.velocity.y, 0.0f };
      float speed = vrLength(ground) / toHavok;
      bool inAir   = std::fabs(alive.velocity.z) / toHavok > 1.5f;
      bool moving  = speed > 0.3f || inAir;
      bool running = speed > 2.5f;

      *r = DeathReaction();
      r->actor    = actor;
      r->formId   = formId;
      r->velocity = alive.velocity;
      r->noteWhen = note.when;

      // Thrown by an explosion, killed by no weapon: only the speed he had
      if (!explosive) {
        // The wound's place, on the nearest piece of him
        float nearest = 1e9f;

        for (uint32_t p = 0; p < PartCount; p++) {
          if (!hasPart(bones, p))
            continue;

          VrVector3 a, b;
          segment(bones, p, a, b);
          float d = vrLength(note.at - closest(a, b, note.at));

          if (d < nearest) {
            nearest = d;
            r->woundBone = Parts[p].from;
          }
        }

        if (r->woundBone != NoBone) {
          uintptr_t bone = bones.node[r->woundBone];
          r->woundLocal = vrTranspose(rotation(bone)) * (note.at - position(bone));
        }

        // Which way he faces: the wound behind him or not
        // 08/11 (crash log: reading 0x90, a null bone's place, here): a creature or a body cut apart (Live
        // Dismemberment) lacks some of these bones: then taken as facing the wound
        bool behind = false;

        if (bones.node[RUpperArm] && bones.node[LUpperArm] && bones.node[Neck] && bones.node[Spine] && bones.node[Spine2]) {
          VrVector3 across = position(bones.node[RUpperArm]) - position(bones.node[LUpperArm]);
          VrVector3 upWay  = position(bones.node[Neck]) - position(bones.node[Spine]);
          VrVector3 ahead  = cross(upWay, across);
          behind = vrDot(note.at - position(bones.node[Spine2]), ahead) < 0.0f;
        }

        bool still = !moving && !melee && !shotgun;
        uint32_t limb = note.limb < 0 ? 0 : uint32_t(note.limb);

        r->stand = still;

        if (limb == 0) {
          if (!behind) {
            r->hands = reactionRandom(4);

            if (!r->hands && moving)
              r->soft = true;
            else if (r->hands)
              r->stiffHead = r->stiffTorso = true;
          } else if (!moving) {
            r->hands = reactionRandom(4);
          } else {
            r->soft = true;
          }
        } else if (limb == 1 || limb == 2) {
          if (!shotgun) {
            r->hands = reactionRandom(4);
            r->stiffHead = true;
          }
        } else if (limb == 3 || limb == 4) {
          r->hands = 2;
          r->stiffHead = true;
        } else if (limb == 5 || limb == 6) {
          r->hands = 1;
          r->stiffHead = true;
        } else if (limb >= 7 && limb <= 12) {
          if (running) {
            r->soft = true;
          } else {
            r->hands = reactionRandom(4);
            r->grabRate = moving ? 1.0f : 2.0f;
          }

          (limb <= 9 ? r->stiffLeftLeg : r->stiffRightLeg) = true;
          r->stiffHead = true;
        }

        // A huge hit (half that on the head): no time to feel it
        float huge = limb == 1 || limb == 2 ? 75.0f : 150.0f;

        if (note.damage > huge) {
          r->hands = 0;
          r->stand = false;
        }

        r->shake = automatic && r->stand;
      }

      static uint32_t logs = 0;

      if (logs++ < 40)
        Logger::info(str::format("VR: Death reaction: hit on limb ", note.limb, " for ", note.damage, ", ",
          melee ? "melee" : shotgun ? "shotgun" : automatic ? "automatic" : "single shot", explosive ? " (no reaction: explosive or no weapon)" : "",
          ", he went at ", speed, " m/s: stands ", r->stand ? 1 : 0, ", hands to the wound ", r->hands,
          ", breaks the fall ", r->soft ? 1 : 0));
    }

    void updateDeathReactions(uintptr_t self, float dt) {
      if (!g_enabled || !g_deathReactions || !VrGameMemory::readable(VrGame::HavokScale, sizeof(float))
       || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
       || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return;

      const float u = VrGameUnitsPerMetre;
      const float scale = *reinterpret_cast<const float*>(VrGame::HavokScale);

      // Once: the game's fixed shove on dying off (that mod's GMSTs): he goes down by the blow, not by it
      static bool shoveDone = false;

      if (!shoveDone && self) {
        shoveDone = true;
        void* script = vrNvseCompile("ref rWho\nBegin Function { rWho }\nSetNumericGameSetting fDeathForceForceMin 0\n"
          "SetNumericGameSetting fDeathForceForceMax 0\nSetNumericGameSetting fDeathForceDamageMin 0\n"
          "SetNumericGameSetting fDeathForceDamageMax 0\nEnd\n");
        Logger::info(script ? "VR: Death reaction: the game's fixed shove on dying off (fDeathForce settings 0)"
                            : "VR: Death reaction: the fDeathForce script did not compile, the game's shove stays");

        if (script)
          later(self, script, 0);
      }

      // Who was alive here the last frame and is dead now
      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
      VrVector3 selfAt = self ? read<VrVector3>(self, VrGame::RefLocation) : VrVector3 { };
      ULONGLONG now = GetTickCount64();

      for (AliveSeen& a : g_aliveSeen)
        a.seen = false;

      for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end; i++) {
        uintptr_t actor = actors[i];

        if (!actor || actor == self || !callable(actor, VrGame::RefIsActorSlot)
         || !(slot<IsActorFn>(actor, VrGame::RefIsActorSlot)(actor, nullptr) & 0xFF)
         || vrLength(read<VrVector3>(actor, VrGame::RefLocation) - selfAt) > 40.0f * u)
          continue;

        AliveSeen* known = nullptr;
        AliveSeen* free  = nullptr;

        for (AliveSeen& a : g_aliveSeen) {
          if (a.actor == actor)
            known = &a;
          else if (!a.actor && !free)
            free = &a;
        }

        bool dead = slot<IsDeadFn>(actor, VrGame::ActorIsDeadSlot)(actor, nullptr, 0) & 0xFF;

        if (dead) {
          if (known) {
            for (uint32_t n = 0; n < std::size(g_hitNotes); n++) {
              const HitNote& note = g_hitNotes[(g_hitNoteNext + std::size(g_hitNotes) - 1 - n) % std::size(g_hitNotes)];

              if (note.actor == actor && now - note.when < 1000) {
                beginDeathReaction(actor, *known, note);
                break;
              }
            }

            *known = AliveSeen();
          }

          continue;
        }

        AliveSeen* a = known ? known : free;

        if (!a)
          continue;

        a->actor = actor;
        a->seen  = true;
        a->sit   = sitState(actor);

        uintptr_t controller = reinterpret_cast<CharControllerFn>(ActorCharController)(actor, nullptr);

        if (controller && VrGameMemory::readable(controller + ControllerVelocity, 12))
          a->velocity = read<VrVector3>(controller, ControllerVelocity);
      }

      for (AliveSeen& a : g_aliveSeen)
        if (a.actor && !a.seen)
          a = AliveSeen();

      // Those going down
      for (DeathReaction& r : g_reactions) {
        if (!r.actor)
          continue;

        Bones bones;

        if (!callable(r.actor, VrGame::RefGet3DSlot) || !VrGameMemory::readable(r.actor + VrGame::FormId, 4)
         || read<uint32_t>(r.actor, VrGame::FormId) != r.formId || reactionHeld(r.actor, r.formId)
         || !findBones(r.actor, bones)) {
          r = DeathReaction();
          continue;
        }

        // 11/11 (co-op): the other player's game began drawing him bone by bone: his fall is that game's, ours let go (the two
        // fought: our pushes on his ragdoll under the bones drawn there, the body popping where ours had gone when they ended)
        if (vrNetNpcPosedFromOther(r.actor)) {
          static uint32_t logs = 0;

          if (logs++ < 20)
            Logger::info(str::format("VR: Death reaction: ", std::hex, r.formId, std::dec, " let go after ", r.t,
              " s: the other player's game draws him bone by bone now"));

          r = DeathReaction();
          continue;
        }

        uintptr_t root = slot<Get3DFn>(r.actor, VrGame::RefGet3DSlot)(r.actor, nullptr);

        // His ragdoll not moving yet: wait for it, at most 1 s
        if (!r.moving) {
          uintptr_t bodies[32] = { };
          uint32_t count = 0;
          ragdollBodies(root, 0, bodies, count);

          if (!count) {
            if ((r.wait += dt) > 1.0f)
              r = DeathReaction();

            continue;
          }

          r.moving = true;
          float toHavok = u * scale;
          float speed = vrLength(r.velocity) / toHavok;

          // The speed he had (that mod's limits: not standing still, nor a wild one)
          if (speed > 0.3f && speed < 40.0f) {
            for (uint32_t i = 0; i < count; i++) {
              alignas(16) float value[4];
              std::memcpy(value, reinterpret_cast<void*>(bodies[i] + BodyLinearVelocity), sizeof(value));
              vrCrashHavokTouch("death reaction: the speed he had given to his ragdoll (velocities written)", read<uint32_t>(r.actor, VrGame::FormId));
              value[0] += r.velocity.x;
              value[1] += r.velocity.y;
              value[2] += r.velocity.z;
              std::memcpy(reinterpret_cast<void*>(bodies[i] + BodyLinearVelocity), value, sizeof(value));
            }
          }
        }

        r.t += dt;

        // Shot again while he stands: the chest shakes, no more hands to the wound
        if (r.shake && r.stand) {
          for (const HitNote& note : g_hitNotes) {
            if (note.actor == r.actor && note.when > r.noteWhen) {
              r.noteWhen = note.when;
              r.hands = 0;
              r.stiffTorso = false;
              r.shakeWay = -r.shakeWay;
              reactionVelocity(bones.node[Spine2], ReactionBodyAngular, VrVector3 { 0.0f, 0.0f, 4.0f * r.shakeWay }, 1.0f);
            }
          }
        }

        // Standing a moment
        if (r.stand) {
          if (r.t >= 1.0f) {
            r.stand = false;
          } else {
            uintptr_t pelvis = vrFindGameObject(root, "Bip01 Pelvis", 40);
            uintptr_t accum  = vrFindGameObject(root, "Bip01 NonAccum", 40);
            VrVector3 up = { 0.0f, 0.0f, 7.0f };
            reactionVelocity(bones.node[Spine2], BodyLinearVelocity, up, scale);
            reactionVelocity(pelvis, BodyLinearVelocity, up, scale);
            reactionVelocity(bones.node[LFoot], BodyLinearVelocity, VrVector3 { }, scale);
            reactionVelocity(bones.node[RFoot], BodyLinearVelocity, VrVector3 { }, scale);
            reactionVelocity(pelvis, ReactionBodyAngular, VrVector3 { }, 1.0f);
            reactionVelocity(accum, ReactionBodyAngular, VrVector3 { }, 1.0f);
          }
        }

        // The hands to the wound
        if (r.hands && r.woundBone != NoBone && bones.node[r.woundBone]) {
          uintptr_t bone = bones.node[r.woundBone];
          VrVector3 wound = position(bone) + rotation(bone) * r.woundLocal;

          for (uint32_t h = 0; h < 2; h++) {
            if (!(r.hands & (h == 0 ? 1u : 2u)))
              continue;

            uintptr_t hand = bones.node[h == 0 ? LHand : RHand];

            if (!hand)
              continue;

            VrVector3 to = wound - position(hand);

            // A limb gone: the hand does not fly after it
            if (vrLength(to) > 1.5f * u)
              continue;

            VrVector3 v = to * r.grabRate;
            float most = 5.0f * u;

            if (vrLength(v) > most)
              v = v * (most / vrLength(v));

            reactionVelocity(hand, BodyLinearVelocity, v, scale);

            if (h == 0)
              reactionStill(bones, { LUpperArm, LForearm, LHand });
            else
              reactionStill(bones, { RUpperArm, RForearm, RHand });
          }
        }

        // The fall broken by the arms: first brought forward, then the arms and the back stiff
        if (r.soft && r.t < 2.0f) {
          if (r.t < 0.15f) {
            uintptr_t chest = bones.node[Spine2] ? movingBody(bones.node[Spine2]) : 0;

            if (chest) {
              alignas(16) float value[4];
              std::memcpy(value, reinterpret_cast<void*>(chest + BodyLinearVelocity), sizeof(value));
              VrVector3 v = VrVector3 { value[0], value[1], value[2] } * 1.8f;

              for (uint32_t h = 0; h < 2; h++) {
                uintptr_t hand  = bones.node[h == 0 ? LHand : RHand];
                uintptr_t upper = bones.node[h == 0 ? LUpperArm : RUpperArm];

                if (hand && upper && vrLength(position(upper) - position(hand)) < 30.0f)
                  reactionVelocity(hand, BodyLinearVelocity, v, 1.0f);
              }
            }
          } else {
            reactionStill(bones, { Spine2, Spine1, Spine, LUpperArm, LForearm, LHand, RUpperArm, RForearm, RHand, Neck, Head },
              std::clamp((2.0f - r.t) / 0.75f, 0.0f, 1.0f));
          }
        }

        // Stiff a while after the first moment, then letting go over the last second and a half
        if (r.t > 0.2f) {
          float stiffness = std::clamp((3.0f - r.t) / 1.5f, 0.0f, 1.0f);

          if (r.stiffHead)
            reactionStill(bones, { Neck, Head }, stiffness);

          if (r.stiffTorso)
            reactionStill(bones, { Spine2, Spine1, Spine }, stiffness);

          if (r.stiffLeftLeg)
            reactionStill(bones, { LThigh, LCalf, LFoot }, stiffness);

          if (r.stiffRightLeg)
            reactionStill(bones, { RThigh, RCalf, RFoot }, stiffness);
        }

        if (r.t > 3.0f)
          r = DeathReaction();
      }
    }

    // 04/11 (user, the nail gun: Ragdoll Pinning made ours): what the shot of a weapon whose projectile pins limbs (the
    // Pins Limbs flag: the nail gun's nails, others alike) kills, or hits dead, is carried along the shot to what is behind
    // him and stays nailed there by the bone it went through, until a hand takes him. As that mod does it: that bone's
    // ragdoll body drawn to the place in the wall each frame (x3 of the way a second within 50 units, x1.5 farther), no
    // turning; here to any wall within PinReach and with no plugin
    constexpr uintptr_t WeaponProjectile   = 0x118;
    constexpr uintptr_t ProjectileFlagsAt  = 0x60;
    constexpr uint16_t  ProjectilePinsLimbs = 0x100;
    // 04/11 (the log: shots a little downwards nailed them to the ground they lay on, nothing seen): to a wall only.
    // (user: it pushes the NPCs to walls far away): a wall close behind him only
    constexpr float     PinReach = 2.5f;     // m
    constexpr float     PinFor   = 600.0f;   // s
    constexpr uintptr_t HavokSetMotionType = 0x00CA8420;   // fnv_decomp: hkpRigidBody::setMotionType
    using SetMotionTypeFn = void (__fastcall*)(uintptr_t body, void* unused, int motion, int activation, int filter);

    struct NailPin {
      uintptr_t actor = 0;
      uint32_t  formId = 0;
      Bone      bone = NoBone;
      VrVector3 wall = { };
      float     left = 0.0f;
      // 04/11 (user: it still does not work; one bone pulled, a sleeping body not moved at all): the whole of him carried
      // to the wall first, his bodies woken, then that bone held there
      bool      flying = true;
      float     age = 0.0f;
      float     logIn = 0.5f;
      uint32_t  logs = 0;
      // 04/11 (user: it must hold the head on the wall; the log: it got there, 0.88 m, and fell back to 1.7 m under his
      // weight): there, that bone's body made fixed in the world, the rest of him hanging from it by his own joints;
      // its motion type given back when a hand takes him or the time is up
      uintptr_t fixedBody = 0;
      uintptr_t fixedNode = 0;
      uint8_t   wasMotion = 0;
      float     nearest = 1e9f;
      float     stalled = 0.0f;
      bool      carries = true;  // the whole of him flown (the first pin on him)
      float     wait = 0.0f;     // for his ragdoll (s)
    };

    NailPin g_pins[8];
    bool g_nailPins = true;
    uint32_t g_pinLogs = 0;

    bool weaponPinsLimbs(const uint8_t* weapon) {
      uintptr_t w = reinterpret_cast<uintptr_t>(weapon);

      if (!w || !VrGameMemory::readable(w, WeaponProjectile + 4) || read<uint8_t>(w, VrGame::FormType) != VrGame::FormTypeWeapon)
        return false;

      uintptr_t projectile = read<uintptr_t>(w, WeaponProjectile);
      return projectile && VrGameMemory::readable(projectile + ProjectileFlagsAt, 2)
        && (read<uint16_t>(projectile, ProjectileFlagsAt) & ProjectilePinsLimbs);
    }

    void nailHim(uintptr_t actor, const HitNote& note, uintptr_t self) {
      const float u = VrGameUnitsPerMetre;
      uint32_t formId = read<uint32_t>(actor, VrGame::FormId);
      Bones bones;

      if (reactionHeld(actor, formId) || !findBones(actor, bones))
        return;

      VrVector3 way = note.way;

      if (vrLength(way) < 0.1f && self)
        way = note.at - (read<VrVector3>(self, VrGame::RefLocation) + VrVector3 { 0.0f, 0.0f, 1.2f * u });

      if (vrLength(way) < 0.1f)
        return;

      way = unit(way);

      // Through him first (his own body would stop the ray): from just past the wound, then farther
      static constexpr float Starts[] = { 0.12f, 0.35f, 0.7f };
      bool found = false;
      bool ground = false;
      VrVector3 wall = { };

      for (float start : Starts) {
        VrVector3 from = note.at + way * (start * u);
        VrVector3 to   = note.at + way * (PinReach * u);
        float fraction = 1.0f;

        if (vrClimbWorldBetween(from, to, &fraction)) {
          wall = from + (to - from) * fraction;

          // A wall or the ground: the same ray 15 cm higher ends about as far on a wall, much farther on the ground
          VrVector3 higher = { 0.0f, 0.0f, 0.15f * u };
          float higherAt = 1.0f;
          bool again = vrClimbWorldBetween(from + higher, to + higher, &higherAt);
          float apart = std::fabs(higherAt - fraction) * vrLength(to - from);
          found  = again && apart < 0.15f * u;
          ground = !found;
          break;
        }
      }

      if (!found) {
        if (g_pinLogs++ < 30)
          Logger::info(ground ? "VR: Nailed: only the ground behind him, he falls" : "VR: Nailed: nothing behind him within reach, he falls");
        return;
      }

      // The bone it went through
      Bone bone = NoBone;
      float nearest = 1e9f;

      for (uint32_t p = 0; p < PartCount; p++) {
        if (!hasPart(bones, p))
          continue;

        VrVector3 a, b;
        segment(bones, p, a, b);
        float d = vrLength(note.at - closest(a, b, note.at));

        if (d < nearest) {
          nearest = d;
          bone = Parts[p].from;
        }
      }

      if (bone == NoBone)
        return;

      NailPin* pin = nullptr;
      uint32_t onHim = 0;

      for (NailPin& n : g_pins) {
        if (n.actor == actor) {
          onHim++;

          // That bone is nailed already
          if (n.bone == bone)
            return;
        }

        if (!n.actor && !pin)
          pin = &n;
      }

      if (!pin || onHim >= 3)
        return;

      *pin = NailPin();
      pin->carries = onHim == 0;
      pin->actor  = actor;
      pin->formId = formId;
      pin->bone   = bone;
      pin->wall   = wall - way * (0.04f * u);
      pin->left   = PinFor;

      // He goes to the wall, not on his feet nor breaking his fall; 04/11 (user: they tremble on the wall): nor his hands
      // and his stiffness pulling at him
      for (DeathReaction& r : g_reactions) {
        if (r.actor == actor)
          r = DeathReaction();
      }

      if (g_pinLogs++ < 30)
        Logger::info(str::format("VR: Nailed by '", BoneNames[bone], "' to what is ", vrLength(wall - note.at) / u, " m behind him"));
    }

    // 04/11: the body moving by physics nearest a place, under this node, within what is given (the log: a head 4 cm off
    // the wall, no body above it found, it fell after 3.5 s pressed there)
    void nearestMoving(uintptr_t node, const VrVector3& place, uint32_t depth, uintptr_t& bestNode, uintptr_t& bestBody, float& nearest) {
      if (!node || depth > 40)
        return;

      if (uintptr_t body = movingBody(node)) {
        float d = vrLength(position(node) - place);

        if (d < nearest) {
          nearest  = d;
          bestNode = node;
          bestBody = body;
        }
      }

      uintptr_t asNode = vrGameAsNode(node);

      if (!asNode)
        return;

      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t childCount = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < childCount; i++)
        nearestMoving(children[i], place, depth + 1, bestNode, bestBody, nearest);
    }

    // 04/11 (user: the bodies tremble on the wall): more damping on one nailed, his parts come to rest (hkMotionState's
    // linear and angular damping, read first: only when they read as such)
    constexpr uintptr_t BodyLinearDamping  = 0x194;
    constexpr uintptr_t BodyAngularDamping = 0x198;

    void calmPinned(uintptr_t* bodies, uint32_t count) {
      for (uint32_t i = 0; i < count; i++) {
        if (!VrGameMemory::readable(bodies[i] + BodyAngularDamping, 4))
          continue;

        float linear  = read<float>(bodies[i], BodyLinearDamping);
        float angular = read<float>(bodies[i], BodyAngularDamping);

        if (std::isfinite(linear) && std::isfinite(angular) && linear >= 0.0f && linear < 20.0f && angular >= 0.0f && angular < 20.0f) {
          static uint32_t logs = 0;

          if (logs++ < 3)
            Logger::info(str::format("VR: Nailed: a part's damping was ", linear, " / ", angular, ", now 3 / 6"));

          write(bodies[i], BodyLinearDamping, 3.0f);
          write(bodies[i], BodyAngularDamping, 6.0f);
        }
      }
    }

    // A bone's Havok body whatever its motion (0 if none), or that of the nearest bone above it with one
    uintptr_t pinBody(uintptr_t node) {
      for (uint32_t i = 0; node && i < 4; i++) {
        uintptr_t collision = read<uintptr_t>(node, VrGame::ObjectCollision);
        uintptr_t bhk = collision ? reinterpret_cast<CutCollisionBodyFn>(VrGame::CollisionObjectGetBody)(collision, nullptr) : 0;
        uintptr_t body = bhk ? read<uintptr_t>(bhk, VrGame::RefObjectHavok) : 0;

        if (body)
          return body;

        node = read<uintptr_t>(node, VrGame::ObjectParent);
      }

      return 0;
    }

    // He is still there: his body given its motion back
    void unfixPin(NailPin& pin) {
      if (pin.fixedBody && pin.fixedNode && pinBody(pin.fixedNode) == pin.fixedBody) {
        vrCrashHavokTouch("nailed: a ragdoll body given its motion back (hkpRigidBody::setMotionType)", pin.formId);
        vrCrashHavokBodyEvent(pin.fixedBody, pin.formId, "nailed: a ragdoll body given its motion back");   // 05/12 (perf-0512 2c)
        reinterpret_cast<SetMotionTypeFn>(HavokSetMotionType)(pin.fixedBody, nullptr, pin.wasMotion, 1, 1);

        if (g_pinLogs++ < 200)
          Logger::info(str::format("VR: Nailed: '", BoneNames[pin.bone], "' let off the wall (its motion ", uint32_t(pin.wasMotion), " again)"));
      }

      pin.fixedBody = 0;
    }

    void updateNailPins(uintptr_t self, float dt);
    void updateStuckSpikes(uintptr_t self, float dt);

    // 04/11 (crash at 0xD0D7D8, Havok's step on its own thread, just after bodies were woken and made fixed from the
    // frame): done here, the game's main loop, with no step running
    void nailPinsOnMainLoop() {
      if (g_enabled && VrGameMemory::readable(VrGame::HavokScale, sizeof(float)) && VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t))) {
        updateNailPins(*reinterpret_cast<const uintptr_t*>(VrGame::Player), std::max(g_frameDt, 1.0f / 240.0f));
        updateStuckSpikes(*reinterpret_cast<const uintptr_t*>(VrGame::Player), std::max(g_frameDt, 1.0f / 240.0f));
      }
    }

    // 08/11 (user: "the Railway Rifle: I want the spike to stay stuck in the NPCs"): a shot whose projectile pins limbs (or
    // whose model is a spike or a nail) leaves a copy of its model in whoever it hit, living or dead: under the bone nearest
    // the hit, along the shot, two thirds of it inside, so it goes with him (his ragdoll too). At most SpikeMost, the
    // oldest taken out first; one whose body the game unloaded (it detached it) let go of
    constexpr uint32_t SpikeMost   = 40;
    constexpr float    SpikeInside = 2.0f / 3.0f;

    using SpikeLoadFn   = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders,
      uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using SpikeCloneFn  = void* (__thiscall*)(void* object, void* process);
    using SpikeInitFn   = void  (__thiscall*)(void* process, float scale);
    using SpikeFreeFn   = void  (__thiscall*)(void* process);
    using SpikeAttachFn = void  (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using SpikeDetachFn = void  (__thiscall*)(void* node, void* child);
    using SpikeAssignFn = void* (__thiscall*)(void* pointer, void* object);
    using SpikeAsGeometryFn = uintptr_t (__fastcall*)(uintptr_t object, void* unused);

    struct StuckSpike {
      void*     node   = nullptr;   // a reference of ours (the game's NiPointer assignment)
      uintptr_t bone   = 0;
      uintptr_t actor  = 0;
    };

    std::vector<StuckSpike>                 g_spikes;
    std::map<uintptr_t, void*>              g_spikeModels;   // projectile form: the loader's model (null: none)
    uint32_t                                g_spikeLogs = 0;
    float                                   g_spikeCheck = 0.0f;

    bool spikeCallsOk() {
      static const bool ok = VrGameMemory::matches(VrGame::ModelLoaderLoadFile, VrGame::ModelLoaderLoadFilePrologue, sizeof(VrGame::ModelLoaderLoadFilePrologue))
        && VrGameMemory::matches(VrGame::ObjectClone, VrGame::ObjectClonePrologue, sizeof(VrGame::ObjectClonePrologue))
        && VrGameMemory::matches(VrGame::CloningProcessConstruct, VrGame::CloningProcessConstructPrologue, sizeof(VrGame::CloningProcessConstructPrologue))
        && VrGameMemory::matches(VrGame::NiPointerAssign, VrGame::NiPointerAssignPrologue, sizeof(VrGame::NiPointerAssignPrologue));
      static bool logged = false;

      if (!ok && !logged) {
        logged = true;
        Logger::warn("VR: Spikes: the game's model loading or cloning is not the expected code, no spike stays in the NPCs");
      }

      return ok;
    }

    template<typename Fn>
    Fn spikeMethod(const void* object, uintptr_t entry) {
      uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(object);
      return reinterpret_cast<Fn>(*reinterpret_cast<const uintptr_t*>(vtable + entry));
    }

    std::string spikeLower(std::string text) {
      for (char& c : text)
        c = (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;

      return text;
    }

    // Still one of the bone's children (its memory read first)
    bool spikeOnBone(const StuckSpike& spike) {
      uintptr_t node = reinterpret_cast<uintptr_t>(spike.node);

      if (!node || !spike.bone || read<uintptr_t>(node, VrGame::ObjectParent) != spike.bone
       || !VrGameMemory::readable(spike.bone, VrGame::NodeChildCount + 2) || !callable(spike.bone, VrGame::NodeDetachChildSlot))
        return false;

      auto children = read<uintptr_t>(spike.bone, VrGame::NodeChildren);
      uint16_t count = read<uint16_t>(spike.bone, VrGame::NodeChildCount);

      if (!children || !count || !VrGameMemory::readable(children, uint32_t(count) * 4))
        return false;

      for (uint16_t i = 0; i < count; i++)
        if (read<uintptr_t>(children, i * 4) == node)
          return true;

      return false;
    }

    // The projectile's model path (its TESModel's), read where a path ending in .nif is
    std::string projectileModelPath(uintptr_t projectile) {
      // its TESModel after its bound (0x30) and its name (0x30..0x3C): the path's text at 0x40, else found where it is
      static const uintptr_t Offsets[] = { 0x40, 0x34, 0x44, 0x28 };
      static uintptr_t found = 0;

      for (uintptr_t offset : Offsets) {
        if (found && offset != found)
          continue;

        if (!VrGameMemory::readable(projectile + offset, 4))
          continue;

        uintptr_t text = read<uintptr_t>(projectile, offset);

        // 23/11 (as impactKind's crash: a field taken for a pointer, the cached readable() said yes): asked of the system now, and again
        // at each page the text crosses
        if (text < 0x10000 || !VrGameMemory::readableNow(text, 1))
          continue;

        std::string path;

        for (uint32_t i = 0; i < 260 && (((text + i) & 0xFFF) || VrGameMemory::readableNow(text + i, 1)); i++) {
          char c = *reinterpret_cast<const char*>(text + i);

          if (!c)
            break;

          path += c;
        }

        std::string lower = spikeLower(path);

        if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".nif") == 0) {
          if (!found) {
            found = offset;
            Logger::info(str::format("VR: Spikes: a projectile's model path at +0x", std::hex, offset, std::dec, " ('", path, "')"));
          }

          return path;
        }
      }

      return std::string();
    }

    // A shot that leaves its projectile in him: its projectile pins limbs, or its model is a spike or a nail
    bool spikeShot(const uint8_t* weapon, uintptr_t& projectile, std::string& path) {
      uintptr_t w = reinterpret_cast<uintptr_t>(weapon);

      if (!w || !VrGameMemory::readable(w, WeaponProjectile + 4) || read<uint8_t>(w, VrGame::FormType) != VrGame::FormTypeWeapon)
        return false;

      projectile = read<uintptr_t>(w, WeaponProjectile);

      if (!projectile || !VrGameMemory::readable(projectile, ProjectileFlagsAt + 2))
        return false;

      path = projectileModelPath(projectile);

      if (path.empty())
        return false;

      std::string lower = spikeLower(path);
      bool pins = (read<uint16_t>(projectile, ProjectileFlagsAt) & ProjectilePinsLimbs) != 0;
      return pins || lower.find("spike") != std::string::npos || lower.find("nail") != std::string::npos;
    }

    void releaseSpike(StuckSpike& spike, bool detach) {
      if (spike.node) {
        // taken off his bone only while it surely still holds it (his body loaded, the spike among its children)
        if (detach && actorListed(spike.actor) && spikeOnBone(spike))
          spikeMethod<SpikeDetachFn>(reinterpret_cast<void*>(spike.bone), VrGame::NodeDetachChildSlot)(reinterpret_cast<void*>(spike.bone), spike.node);

        reinterpret_cast<SpikeAssignFn>(VrGame::NiPointerAssign)(&spike.node, nullptr);
      }

      spike = StuckSpike();
    }

    // The nearest node of his skeleton (a creature's, without a person's bones) to a place
    void nearestNode(uintptr_t node, const VrVector3& at, uint32_t depth, uintptr_t& best, float& nearest) {
      if (!node || depth > 40)
        return;

      uintptr_t asNode = vrGameAsNode(node);

      if (!asNode)
        return;

      float d = vrLength(position(node) - at);

      if (d < nearest) {
        nearest = d;
        best = node;
      }

      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t count = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < count; i++)
        nearestNode(children[i], at, depth + 1, best, nearest);
    }

    // Its vertices' reach along a way from a point (its geometry's world places, its children's too)
    void spikeReach(uintptr_t node, const VrVector3& from, const VrVector3& way, uint32_t depth, float& least, float& most) {
      if (!node || depth > 12)
        return;

      auto asGeometry = spikeMethod<SpikeAsGeometryFn>(reinterpret_cast<void*>(node), VrGame::ObjectGetAsGeometrySlot);
      uintptr_t geometry = asGeometry(node, nullptr);

      if (geometry) {
        uintptr_t data = read<uintptr_t>(geometry, VrGame::GeometryModelData);

        if (data && VrGameMemory::readable(data, 0x24)) {
          uint16_t count = read<uint16_t>(data, 0x08);
          uintptr_t vertices = read<uintptr_t>(data, 0x20);

          if (vertices && count && VrGameMemory::readable(vertices, uint32_t(count) * sizeof(VrVector3))) {
            VrGameRotation r = rotation(geometry);
            VrVector3 t = position(geometry);
            float sc = read<float>(geometry, VrGame::ObjectWorldScale);
            sc = sc > 1e-4f ? sc : 1.0f;

            for (uint16_t i = 0; i < count; i++) {
              VrVector3 v = *reinterpret_cast<const VrVector3*>(vertices + i * sizeof(VrVector3));
              float along = vrDot(t + r * (v * sc) - from, way);
              least = std::min(least, along);
              most  = std::max(most, along);
            }
          }
        }
      }

      uintptr_t asNode = vrGameAsNode(node);

      if (!asNode)
        return;

      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t count = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < count; i++)
        spikeReach(children[i], from, way, depth + 1, least, most);
    }

    void stickSpike(const HitNote& note, uintptr_t self) {
      const float u = VrGameUnitsPerMetre;

      if (!note.actor || note.actor == self || !note.projectile || !spikeCallsOk())
        return;

      uintptr_t projectile = 0;
      std::string path;

      if (!spikeShot(note.weapon, projectile, path))
        return;

      VrVector3 way = note.way;
      float wayLength = vrLength(way);

      if (!std::isfinite(wayLength) || wayLength < 1e-4f || !std::isfinite(vrLength(note.at)))
        return;

      way = way * (1.0f / wayLength);

      // Its model, loaded once (the loader's own: cloned for each spike)
      auto known = g_spikeModels.find(projectile);
      void* model = nullptr;

      if (known != g_spikeModels.end()) {
        model = known->second;
      } else {
        std::string full = path;

        if (spikeLower(path).compare(0, 7, "meshes\\") != 0)
          full = "Meshes\\" + path;

        void* loader = VrGameMemory::readable(VrGame::ModelLoaderSingleton, 4) ? *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton) : nullptr;
        void* loaded = loader ? reinterpret_cast<SpikeLoadFn>(VrGame::ModelLoaderLoadFile)(loader, full.c_str(), 0, 1, 0, 0, 0) : nullptr;
        // a reference of ours, kept (the loader's cache lets go of it at a cell change)
        void*& held = g_spikeModels[projectile];
        held = nullptr;

        if (loaded)
          reinterpret_cast<SpikeAssignFn>(VrGame::NiPointerAssign)(&held, loaded);

        model = held;
        Logger::info(str::format("VR: Spikes: the model '", full, model ? "' read: its shots stay in whoever they hit" : "' could not be read"));
      }

      if (!model)
        return;

      // The bone it went into: the nearest piece of a person, else the nearest node of him
      uintptr_t bone = 0;
      Bones bones;

      if (findBones(note.actor, bones)) {
        float nearest = 1e9f;

        for (uint32_t part = 0; part < PartCount; part++) {
          if (!hasPart(bones, part))
            continue;

          VrVector3 a, b;
          segment(bones, part, a, b);
          float d = vrLength(note.at - closest(a, b, note.at));

          if (d < nearest) {
            nearest = d;
            bone = bones.node[Parts[part].from];
          }
        }
      }

      if (!bone && callable(note.actor, VrGame::RefGet3DSlot)) {
        uintptr_t root = slot<Get3DFn>(note.actor, VrGame::RefGet3DSlot)(note.actor, nullptr);
        float nearest = 1e9f;
        nearestNode(root, note.at, 0, bone, nearest);

        if (bone == root)
          bone = 0;
      }

      if (!bone || !vrGameAsNode(bone))
        return;

      // Room for it
      while (g_spikes.size() >= SpikeMost) {
        releaseSpike(g_spikes.front(), true);
        g_spikes.erase(g_spikes.begin());
      }

      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<SpikeInitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<SpikeCloneFn>(VrGame::ObjectClone)(model, process);
      reinterpret_cast<SpikeFreeFn>(VrGame::CloningProcessDestruct)(process);

      if (!copy)
        return;

      StuckSpike spike;
      spike.bone  = bone;
      spike.actor = note.actor;
      reinterpret_cast<SpikeAssignFn>(VrGame::NiPointerAssign)(&spike.node, copy);
      spikeMethod<SpikeAttachFn>(reinterpret_cast<void*>(bone), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(bone), copy, 1);
      uintptr_t node = reinterpret_cast<uintptr_t>(copy);

      if (read<uintptr_t>(node, VrGame::ObjectParent) != bone) {
        releaseSpike(spike, false);
        return;
      }

      // Its length (its Y) along the shot, its tip ahead; placed so two thirds of it are past the hit
      VrVector3 side = cross(way, VrVector3 { 0.0f, 0.0f, 1.0f });

      if (vrLength(side) < 0.1f)
        side = cross(way, VrVector3 { 1.0f, 0.0f, 0.0f });

      side = side * (1.0f / vrLength(side));
      VrVector3 third = cross(side, way);
      VrGameRotation world;

      for (uint32_t i = 0; i < 3; i++) {
        world.m[i][0] = (&side.x)[i];
        world.m[i][1] = (&way.x)[i];
        world.m[i][2] = (&third.x)[i];
      }

      VrGameRotation boneRotation = rotation(bone);
      float boneScale = read<float>(bone, VrGame::ObjectWorldScale);
      boneScale = boneScale > 1e-4f ? boneScale : 1.0f;
      auto placeAt = [&] (const VrVector3& at) {
        write(node, VrGame::ObjectLocalRotation, vrTranspose(boneRotation) * world);
        write(node, VrGame::ObjectLocalTranslation, (vrTranspose(boneRotation) * (at - position(bone))) * (1.0f / boneScale));
        write(node, VrGame::ObjectLocalScale, 1.0f / boneScale);
        write(node, VrGame::ObjectFlags, read<uint32_t>(node, VrGame::ObjectFlags) & ~VrGame::ObjectFlagAppCulled);
        refresh(node);
      };

      placeAt(note.at);

      float least = 1e9f, most = -1e9f;
      spikeReach(node, note.at, way, 0, least, most);
      float length = most - least;

      if (std::isfinite(length) && length > 0.01f * u && length < 2.0f * u) {
        // the back end a third of its length out of him
        float shift = -length * (1.0f - SpikeInside) - least;
        placeAt(note.at + way * shift);
      }

      g_spikes.push_back(spike);

      if (g_spikeLogs++ < 12) {
        const char* boneName = read<const char*>(bone, VrGame::ObjectName);
        Logger::info(str::format("VR: Spikes: one stays in him at '", boneName ? boneName : "?", "', ",
          std::isfinite(length) ? length / u * 100.0f : 0.0f, " cm long, two thirds in (", g_spikes.size(), " now)"));
      }
    }

    void updateStuckSpikes(uintptr_t self, float dt) {
      // The shots of the last moment
      ULONGLONG now = GetTickCount64();

      for (HitNote& note : g_hitNotes) {
        if (!note.actor || note.spikeChecked)
          continue;

        note.spikeChecked = true;

        if (now - note.when < 1000 && actorListed(note.actor))
          stickSpike(note, self);
      }

      // Those whose body is gone (the game detached them with it) let go of, now and then
      if ((g_spikeCheck -= dt) > 0.0f)
        return;

      g_spikeCheck = 1.0f;

      for (size_t i = 0; i < g_spikes.size(); ) {
        StuckSpike& spike = g_spikes[i];
        uintptr_t parent = spike.node ? read<uintptr_t>(reinterpret_cast<uintptr_t>(spike.node), VrGame::ObjectParent) : 0;

        if (!spike.node || parent != spike.bone) {
          releaseSpike(spike, false);
          g_spikes.erase(g_spikes.begin() + i);
        } else {
          i++;
        }
      }
    }

    bool actorNailed(uintptr_t actor) {
      for (const NailPin& pin : g_pins)
        if (pin.actor == actor)
          return true;

      return false;
    }

    void updateNailPins(uintptr_t self, float dt) {
      const float u = VrGameUnitsPerMetre;
      const float scale = *reinterpret_cast<const float*>(VrGame::HavokScale);

      // The shots of the last moment on one dead now
      if (g_nailPins) {
        ULONGLONG now = GetTickCount64();

        for (HitNote& note : g_hitNotes) {
          if (!note.actor || note.pinChecked)
            continue;

          if (now - note.when >= 1000) {
            note.pinChecked = true;
            continue;
          }

          if (!actorListed(note.actor) || !callable(note.actor, VrGame::ActorIsDeadSlot)
           || !(slot<IsDeadFn>(note.actor, VrGame::ActorIsDeadSlot)(note.actor, nullptr, 0) & 0xFF))
            continue;

          note.pinChecked = true;

          if (note.projectile && weaponPinsLimbs(note.weapon))
            nailHim(note.actor, note, self);
        }
      }

      for (NailPin& pin : g_pins) {
        if (!pin.actor)
          continue;

        Bones bones;

        // Out of the actors near (a load, a far cell): not touched, forgotten in time
        if (!actorListed(pin.actor)) {
          if ((pin.left -= dt) <= 0.0f)
            pin = NailPin();

          continue;
        }

        // Gone from the world: nothing to give back (his bodies with him)
        if (!callable(pin.actor, VrGame::RefGet3DSlot) || !VrGameMemory::readable(pin.actor + VrGame::FormId, 4)
         || read<uint32_t>(pin.actor, VrGame::FormId) != pin.formId || !findBones(pin.actor, bones) || !bones.node[pin.bone]) {
          pin = NailPin();
          continue;
        }

        // A hand takes him off the wall, or the time is up
        bool byHand = reactionHeld(pin.actor, pin.formId);

        if (byHand || (pin.left -= dt) <= 0.0f) {
          if (byHand && g_pinLogs++ < 200)
            Logger::info("VR: Nailed: a hand takes him off the wall");

          unfixPin(pin);
          pin = NailPin();
          continue;
        }

        uintptr_t bone = bones.node[pin.bone];
        VrVector3 to = pin.wall - position(bone);
        float distance = vrLength(to);
        uintptr_t root = slot<Get3DFn>(pin.actor, VrGame::RefGet3DSlot)(pin.actor, nullptr);
        uintptr_t bodies[32] = { };
        uint32_t count = 0;
        ragdollBodies(root, 0, bodies, count);

        // His ragdoll not all moving yet (the log: 2 to 8 bodies, he hardly went): his fall waited for, up to 3 s
        if (!pin.fixedBody && count < 10 && (pin.wait += dt) < 3.0f)
          continue;

        if (!pin.fixedBody) {
          pin.age += dt;

          // No nearer for a moment: stopped by the wall (or by himself)
          if (distance < pin.nearest - 0.01f * u) {
            pin.nearest = distance;
            pin.stalled = 0.0f;
          } else {
            pin.stalled += dt;
          }

          // 04/11 (the log: the head fixed 40 cm off the wall, "stopped" while it was still on its way): at the wall, or
          // stopped by it within 22 cm (a head's half width and a little)
          // (held off a little longer by his own shoulders against it: 35 cm once stopped a good while)
          bool there = distance < 0.12f * u || (pin.stalled > 0.12f && distance < 0.22f * u)
            || (pin.stalled > 0.35f && distance < 0.35f * u);
          uintptr_t body = 0, bodyNode = bone;

          if (there) {
            // 04/11 (the log: "Bip01 Head fixed... its motion was 4", then 1.58 m from the place: a body the animation
            // still carries, the bone did not follow it): the nearest one moving by physics, this bone's or above
            // 04/11 (the log: the head 19 cm off, none yet, nothing pushed it any more, it fell away): none yet, it goes on
            // being carried below
            float within = 0.5f * u;
            uintptr_t nearNode = 0, nearBody = 0;
            nearestMoving(root, position(bone), 0, nearNode, nearBody, within);

            if (nearBody) {
              body = nearBody;
              bodyNode = nearNode;
            }

            if (body) {
              pin.wasMotion = read<uint8_t>(body, VrGame::BodyMotionType);
              pin.fixedBody = body;
              pin.fixedNode = bodyNode;
              vrCrashHavokTouch("nailed: a ragdoll body fixed on the wall (hkpRigidBody::setMotionType fixed)", pin.formId);
              vrCrashHavokBodyEvent(body, pin.formId, "nailed: a ragdoll body fixed on the wall");   // 05/12 (perf-0512 2c)
              reinterpret_cast<SetMotionTypeFn>(HavokSetMotionType)(body, nullptr, VrGame::MotionFixed, 1, 1);
              calmPinned(bodies, count);

              // The rest of him stops flying and hangs
              for (uint32_t i = 0; i < count; i++) {
                if (bodies[i] == body)
                  continue;

                alignas(16) float value[4];
                std::memcpy(value, reinterpret_cast<void*>(bodies[i] + BodyLinearVelocity), sizeof(value));
                value[0] *= 0.2f;
                value[1] *= 0.2f;
                value[2] *= 0.2f;
                std::memcpy(reinterpret_cast<void*>(bodies[i] + BodyLinearVelocity), value, sizeof(value));
              }

              if (g_pinLogs++ < 200)
                Logger::info(str::format("VR: Nailed: '", BoneNames[pin.bone], "' fixed on the wall by '",
                  read<const char*>(bodyNode, VrGame::ObjectName), "', ", distance / u, " m from the place, after ",
                  pin.age, " s (its motion was ", uint32_t(pin.wasMotion), "), the rest of him hangs from it"));
            }
          }

          if (body) {
            // Fixed above
          } else if (pin.age > 3.5f) {
            // Never got there
            if (g_pinLogs++ < 200)
              Logger::info(str::format("VR: Nailed: '", BoneNames[pin.bone], "' never reached the wall, ", distance / u, " m off: he falls"));

            pin = NailPin();
            continue;
          } else {
            // Flown there, the whole of him if he is the first pin, at least 6 m/s while far; 04/11 (user: they tremble on
            // the wall; pressed against it at 6 m/s): slower the nearer, 1 m/s at the end
            float flySpeed = distance > 0.6f * u ? std::clamp(distance * 3.0f, 6.0f * u, 25.0f * u)
                                                 : std::clamp(distance * 8.0f, 1.0f * u, 6.0f * u);
            VrVector3 fly = distance > 1.0f ? to * (flySpeed / distance) : VrVector3 { };

            if (pin.carries) {
              for (uint32_t i = 0; i < count; i++) {
                reinterpret_cast<void (__fastcall*)(uintptr_t, void*)>(VrGame::EntityActivate)(bodies[i], nullptr);

                alignas(16) float value[4];
                std::memcpy(value, reinterpret_cast<void*>(bodies[i] + BodyLinearVelocity), sizeof(value));
                vrCrashHavokTouch("nailed: his ragdoll flown to the wall (velocities written, activated)", pin.formId);
                value[0] = fly.x * scale;
                value[1] = fly.y * scale;
                value[2] = fly.z * scale;
                std::memcpy(reinterpret_cast<void*>(bodies[i] + BodyLinearVelocity), value, sizeof(value));
              }
            } else if (uintptr_t moving = movingBody(bone)) {
              reinterpret_cast<void (__fastcall*)(uintptr_t, void*)>(VrGame::EntityActivate)(moving, nullptr);
              reactionVelocity(bone, BodyLinearVelocity, fly, scale);
            }

            reactionVelocity(bone, ReactionBodyAngular, VrVector3 { }, 1.0f);
          }
        }

        // How it goes, measured
        if ((pin.logIn -= dt) <= 0.0f && pin.logs < 6 && g_pinLogs < 200) {
          pin.logIn = 0.5f;
          pin.logs++;
          g_pinLogs++;
          Logger::info(str::format("VR: Nailed: '", BoneNames[pin.bone], "' ", vrLength(to) / u, " m from the place, ", count,
            " moving bodies, ", pin.fixedBody ? "fixed" : "flying"));
        }
      }
    }

    // 02/11: one who died held: his ragdoll's parts not thrown up (at most CalmUp upwards, CalmAcross across), so he
    // falls limp and the hand can bring him in
    void calmDeath(float dt) {
      constexpr float CalmUp = 1.0f, CalmAcross = 1.5f;   // m/s
      DeathCalm& c = g_deathCalm;

      if (!c.actor)
        return;

      if ((c.left -= dt) <= 0.0f || !callable(c.actor, VrGame::RefGet3DSlot)
       || !VrGameMemory::readable(VrGame::HavokScale, sizeof(float))) {
        c = DeathCalm();
        return;
      }

      float toHavok = VrGameUnitsPerMetre * *reinterpret_cast<const float*>(VrGame::HavokScale);
      uintptr_t root = slot<Get3DFn>(c.actor, VrGame::RefGet3DSlot)(c.actor, nullptr);
      uintptr_t bodies[32] = { };
      uint32_t count = 0;
      ragdollBodies(root, 0, bodies, count);
      float fastest = 0.0f;

      for (uint32_t i = 0; i < count; i++) {
        alignas(16) float value[4];
        std::memcpy(value, reinterpret_cast<void*>(bodies[i] + BodyLinearVelocity), sizeof(value));
        VrVector3 v = VrVector3 { value[0], value[1], value[2] } * (1.0f / toHavok);
        fastest = std::max(fastest, vrLength(v));

        vrCrashHavokTouch("NPC touch: died held, his ragdoll calmed (velocities written)", read<uint32_t>(c.actor, VrGame::FormId));
        VrVector3 across = { v.x, v.y, 0.0f };
        float acrossSpeed = vrLength(across);

        if (acrossSpeed > CalmAcross)
          across = across * (CalmAcross / acrossSpeed);

        v = VrVector3 { across.x, across.y, std::min(v.z, CalmUp) };
        value[0] = v.x * toHavok;
        value[1] = v.y * toHavok;
        value[2] = v.z * toHavok;
        std::memcpy(reinterpret_cast<void*>(bodies[i] + BodyLinearVelocity), value, sizeof(value));
      }

      if (count && !c.logged) {
        c.logged = true;
        Logger::info(str::format("VR: NPC touch: died held, his ragdoll's ", count, " parts calmed (the fastest at ",
          fastest, " m/s), he falls limp"));
      }
    }

    // 28/10: a blunt blow's momentum given to a dead one's ragdoll, the bodies near it the most
    void giveBlows(float dt) {
      if (!VrGameMemory::readable(VrGame::HavokScale, sizeof(float)))
        return;

      const float u = VrGameUnitsPerMetre;
      float toHavok = u * *reinterpret_cast<const float*>(VrGame::HavokScale);

      for (Blow& b : g_blows) {
        if (!b.actor)
          continue;

        if ((b.left -= dt) <= 0.0f) {
          b = Blow();
          continue;
        }

        if (!vrNpcTouchIsDead(b.actor))
          continue;

        uintptr_t root = slot<Get3DFn>(b.actor, VrGame::RefGet3DSlot)(b.actor, nullptr);
        uintptr_t bodies[32] = { };
        uint32_t count = 0;
        ragdollBodies(root, 0, bodies, count);

        // Not a ragdoll yet: the next frame
        if (!count)
          continue;

        float fastest = 0.0f;

        for (uint32_t i = 0; i < count; i++) {
          alignas(16) float at[4];
          std::memcpy(at, reinterpret_cast<void*>(bodies[i] + VrGame::BodyCentreOfMass), sizeof(at));
          VrVector3 centre = VrVector3 { at[0], at[1], at[2] } * (1.0f / toHavok);
          float nearness = std::exp(-vrLength(centre - b.at * (1.0f / u)) / BlowNear);
          float inverseMass = read<float>(bodies[i], VrGame::BodyInverseMass);

          if (!std::isfinite(nearness) || !(inverseMass > 0.0f) || nearness < 0.02f)
            continue;

          float added = std::min(BlowBounce * b.mass * b.speed * inverseMass * nearness, BlowMostSpeed);
          fastest = std::max(fastest, added);

          alignas(16) float value[4];
          std::memcpy(value, reinterpret_cast<void*>(bodies[i] + BodyLinearVelocity), sizeof(value));
          vrCrashHavokTouch("NPC touch: a blow's momentum given to a dead one's ragdoll (velocities written, activated)", read<uint32_t>(b.actor, VrGame::FormId));
          value[0] += b.way.x * added * toHavok;
          value[1] += b.way.y * added * toHavok;
          value[2] += b.way.z * added * toHavok;
          std::memcpy(reinterpret_cast<void*>(bodies[i] + BodyLinearVelocity), value, sizeof(value));
          reinterpret_cast<void (__fastcall*)(uintptr_t, void*)>(VrGame::EntityActivate)(bodies[i], nullptr);
        }

        if (g_logs++ < 60)
          Logger::info(str::format("VR: NPC touch: a blunt blow at ", b.speed, " m/s (", b.mass, " kg) throws the body's ",
            count, " parts, the nearest at ", fastest, " m/s"));

        b = Blow();
      }
    }

    // Once a second, every actor within ScanNear of the player
    constexpr float ScanNear = 15.0f;

    void scanUnderground(uintptr_t self) {
      if ((g_undergroundIn -= g_frameDt) > 0.0f || !self)
        return;

      g_undergroundIn = 1.0f;
      const float u = VrGameUnitsPerMetre;
      VrVector3 at = read<VrVector3>(self, VrGame::RefLocation);
      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

      for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end; i++) {
        uintptr_t actor = actors[i];

        if (!actor || actor == self || !(slot<IsActorFn>(actor, VrGame::RefIsActorSlot)(actor, nullptr) & 0xFF))
          continue;

        if (vrLength(read<VrVector3>(actor, VrGame::RefLocation) - at) > ScanNear * u)
          continue;

        Bones bones;

        if (findBones(actor, bones))
          checkUnderground(actor, bones);
      }
    }
  }


  bool vrNpcTouchNearestPerson(const VrVector3& from, float within, VrVector3& at) {
    uintptr_t self = player();

    if (!g_enabled || !self
     || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
     || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
      return false;

    const float u = VrGameUnitsPerMetre;
    auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
    auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
    float best  = within * u;
    bool found  = false;

    auto across = [&from] (const VrVector3& p) {
      return vrLength(VrVector3 { p.x - from.x, p.y - from.y, 0.0f });
    };

    for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end; i++) {
      uintptr_t actor = actors[i];

      if (!actor || actor == self || !(slot<IsActorFn>(actor, VrGame::RefIsActorSlot)(actor, nullptr) & 0xFF))
        continue;

      VrVector3 location = read<VrVector3>(actor, VrGame::RefLocation);

      if (across(location) > best + 0.6f * u
       || (slot<IsDeadFn>(actor, VrGame::ActorIsDeadSlot)(actor, nullptr, 0) & 0xFF))
        continue;

      Bones bones;

      if (!findBones(actor, bones))
        continue;

      float headHeight = (position(bones.node[Head]).z - location.z) / u;

      if (headHeight < HeadLowest || headHeight > HeadHighest || knockStage(actor))
        continue;

      for (Bone b : { Head, Spine2 }) {
        if (!bones.node[b])
          continue;

        VrVector3 p = position(bones.node[b]);
        float d = across(p);

        if (d < best) {
          best  = d;
          at    = p;
          found = true;
        }
      }
    }

    return found;
  }


  int32_t vrNpcTouchCutLimbAt(uintptr_t actor, const VrVector3& at) {
    Bones bones;

    if (!g_enabled || !actor || !findBones(actor, bones))
      return -1;

    // Each part's limb, and from how far along it (towards its far joint) the next one's (the elbow's crook, the knee)
    struct Cut {
      const char* part;
      int32_t     limb;
      int32_t     further;
    };

    static const Cut Cuts[] = {
      { "neck", 1, 1 }, { "head", 1, 1 },
      { "left arm", 3, 4 }, { "left forearm", 4, 4 }, { "right arm", 5, 6 }, { "right forearm", 6, 6 },
      { "left thigh", 7, 8 }, { "left leg", 8, 8 }, { "left foot", 9, 9 },
      { "right thigh", 10, 11 }, { "right leg", 11, 11 }, { "right foot", 12, 12 },
    };

    const float u = VrGameUnitsPerMetre;
    int32_t limb = -1;
    float best = 0.08f * u;

    for (uint32_t p = 0; p < PartCount; p++) {
      if (!hasPart(bones, p))
        continue;

      VrVector3 a, b;
      segment(bones, p, a, b);
      VrVector3 ab = b - a;
      float l2 = vrDot(ab, ab);
      float t = l2 > 1e-6f ? std::clamp(vrDot(at - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
      float out = vrLength(at - (a + ab * t)) - Parts[p].radius * u;

      if (out >= best)
        continue;

      int32_t cut = -1;

      for (const Cut& c : Cuts)
        if (std::strcmp(c.part, Parts[p].name) == 0)
          cut = t > 0.75f ? c.further : c.limb;

      // The trunk or a hand nearest: a blow
      best = out;
      limb = cut;
    }

    return limb;
  }


  bool vrNpcTouchIsPerson(uintptr_t actor) {
    Bones bones;
    return g_enabled && actor && findBones(actor, bones);
  }


  bool vrNpcTouchIsDead(uintptr_t actor) {
    // 02/11: one kept from an earlier frame may be gone: not called then (counted as dead, so let go of)
    if (!callable(actor, VrGame::ActorIsDeadSlot))
      return actor != 0;

    return actor && (slot<IsDeadFn>(actor, VrGame::ActorIsDeadSlot)(actor, nullptr, 0) & 0xFF);
  }


  void vrNpcTouchCutIfKilled(uintptr_t actor, int32_t limb, const VrVector3& at) {
    if (!g_enabled || !actor || limb < 1 || limb > 12)
      return;

    g_killCuts[g_nextKillCut++ % 4] = { actor, limb, at, 0.4f };
  }


  bool vrNpcTouchCanCut(uintptr_t actor) {
    return actor && g_enabled && (vrNpcTouchHoldsActor(actor)
      || (slot<IsDeadFn>(actor, VrGame::ActorIsDeadSlot)(actor, nullptr, 0) & 0xFF));
  }


  bool vrNpcTouchHoldsActor(uintptr_t actor) {
    return actor && (g_hands[0].held == actor || g_hands[1].held == actor
                  || g_creatureHold[0].actor == actor || g_creatureHold[1].actor == actor);
  }


  namespace {
    // 28/10 (user: the head explodes, he wants it cut off): the actor's body parts while one is cut: none explodable
    // (BGSBodyPart flags +0x60 bit 8, explosion chance +0x65, as JIP LN's SetBodyPartFlag and traits), the cut one
    // severable (bit 1), given back a moment later (the game dismembers from a queue)
    using GetActorBaseFn    = uintptr_t (__fastcall*)(uintptr_t actor, void* unused);
    using GetBodyPartDataFn = uintptr_t (__fastcall*)(uintptr_t actorBase, void* unused);
    using GetBodyPartFn     = uintptr_t (__fastcall*)(uintptr_t bodyParts, void* unused, int32_t limb);
    constexpr uintptr_t BodyPartFlags   = 0x60;
    constexpr uintptr_t BodyPartExplode = 0x65;
    constexpr uint8_t   PartSeverable   = 0x01;
    constexpr uint8_t PartFixedRoll = 0x40;
    constexpr uint8_t   PartExplodable  = 0x08;
    constexpr float     PartsBackAfter  = 1.5f;  // s

    struct SavedPart {
      uintptr_t part;
      uint8_t   flags;
      uint8_t   chance;
    };

    SavedPart g_savedParts[15];
    uint32_t  g_savedPartCount = 0;
    float     g_partsBackIn    = 0.0f;

    void partsBack() {
      for (uint32_t i = 0; i < g_savedPartCount; i++) {
        write<uint8_t>(g_savedParts[i].part, BodyPartFlags, g_savedParts[i].flags);
        write<uint8_t>(g_savedParts[i].part, BodyPartExplode, g_savedParts[i].chance);
      }

      g_savedPartCount = 0;
    }

    // 11/11: severOnly's and explodeOnly's, the parts' data as it was kept in saved (also the co-op's cut, see vrNpcTouchForceCut)
    bool forceParts(uintptr_t actor, int32_t limb, bool explode, SavedPart* saved, uint32_t& count);

    void severOnly(uintptr_t actor, int32_t limb) {
      partsBack();

      if (forceParts(actor, limb, false, g_savedParts, g_savedPartCount))
        g_partsBackIn = PartsBackAfter;
    }

    // 28/10: as severOnly, the part blown up (its explosion certain), none cut off
    void explodeOnly(uintptr_t actor, int32_t limb) {
      partsBack();

      if (forceParts(actor, limb, true, g_savedParts, g_savedPartCount))
        g_partsBackIn = PartsBackAfter;
    }

    bool forceParts(uintptr_t actor, int32_t limb, bool explode, SavedPart* saved, uint32_t& count) {
      uintptr_t base = reinterpret_cast<GetActorBaseFn>(VrGame::ActorGetBase)(actor, nullptr);
      uintptr_t parts = base ? slot<GetBodyPartDataFn>(base, VrGame::ActorBaseBodyPartDataSlot)(base, nullptr) : 0;

      if (!parts)
        return false;

      for (int32_t l = 0; l < 15 && count < 15; l++) {
        uintptr_t part = reinterpret_cast<GetBodyPartFn>(VrGame::BodyPartDataGetPart)(parts, nullptr, l);

        if (!part)
          continue;

        uint8_t flags = read<uint8_t>(part, BodyPartFlags);
        saved[count++] = { part, flags, read<uint8_t>(part, BodyPartExplode) };

        if (explode) {
          bool blown = l == limb || (limb == 1 && l == 2);
          flags &= uint8_t(~(PartExplodable | PartSeverable));

          if (blown)
            flags |= PartExplodable;

          write<uint8_t>(part, BodyPartFlags, flags);
          write<uint8_t>(part, BodyPartExplode, blown ? 100 : 0);
          continue;
        }

        bool canGo = flags & (PartSeverable | PartExplodable);
        flags &= uint8_t(~PartExplodable);

        // 05/11 (the game's roll 0x00646E50, as read in the decompilation: with the explosion's chance at nought, a cut rests
        // on the game's dismember chance, about one in two, and a miss cuts nothing): the fixed roll (flag 0x40) makes it
        // certain; the part not an explodable one, it is cut off. Only a part the skeleton's data lets go: a creature's
        // others stay
        if ((l == limb || (limb == 1 && l == 2)) && canGo)
          flags |= PartSeverable | PartFixedRoll;

        write<uint8_t>(part, BodyPartFlags, flags);
        write<uint8_t>(part, BodyPartExplode, 0);
      }

      return true;
    }

    bool g_explodeNext = false;

    // 11/11: the co-op's cut (vrNpcTouchForceCut), its own kept data: the knife's, waiting for the game's queue, left alone
    SavedPart g_forcedParts[15];
    uint32_t  g_forcedPartCount = 0;
  }


  bool vrNpcTouchForceCut(uintptr_t actor, int32_t limb, bool explode) {
    vrNpcTouchUnforceCut();

    if (!actor || limb < 0 || limb >= 15)
      return false;

    if (forceParts(actor, limb, explode, g_forcedParts, g_forcedPartCount))
      return true;

    vrNpcTouchUnforceCut();
    return false;
  }


  void vrNpcTouchUnforceCut() {
    // Backwards: a part read twice (none is) would get its first value
    for (uint32_t i = g_forcedPartCount; i-- > 0; ) {
      write<uint8_t>(g_forcedParts[i].part, BodyPartFlags, g_forcedParts[i].flags);
      write<uint8_t>(g_forcedParts[i].part, BodyPartExplode, g_forcedParts[i].chance);
    }

    g_forcedPartCount = 0;
  }


  namespace {
    // 28/10: after a cut, what the game threw off near it, logged (see probeCut)
    using CollisionBodyFn = uintptr_t (__fastcall*)(uintptr_t collision, void* unused);
    using FindReferenceFn = uintptr_t (__cdecl*)(uintptr_t object);

    VrVector3 g_probeAt = { };
    uintptr_t g_probeActor = 0;
    float     g_probeIn[2] = { };
    uint32_t  g_probes = 0;

    void probeNode(uintptr_t node, uint32_t depth, uint32_t& visited, uint32_t& logged) {
      if (!node || depth > 40 || visited > 300000 || logged >= 40)
        return;

      visited++;
      uintptr_t collision = read<uintptr_t>(node, VrGame::ObjectCollision);

      uintptr_t bhk = collision ? reinterpret_cast<CollisionBodyFn>(VrGame::CollisionObjectGetBody)(collision, nullptr) : 0;
      uintptr_t body = bhk ? read<uintptr_t>(bhk, VrGame::RefObjectHavok) : 0;

      // 28/10: the moving bodies only (the player's own, keyframed, filled the log)
      if (collision && body && read<uint8_t>(body, VrGame::BodyMotionType) != VrGame::MotionKeyframed
       && vrLength(position(node) - g_probeAt) < 2.5f * VrGameUnitsPerMetre) {
        uintptr_t ref = reinterpret_cast<FindReferenceFn>(VrGame::FindReferenceFor3D)(node);
        uintptr_t parent = read<uintptr_t>(node, VrGame::ObjectParent);
        const char* name = read<const char*>(node, VrGame::ObjectName);
        const char* parentName = parent ? read<const char*>(parent, VrGame::ObjectName) : nullptr;
        uint32_t filter = body ? read<uint32_t>(body, VrGame::BodyFilter) : 0;

        Logger::info(str::format("VR: Cut probe: '", name ? name : "", "' under '", parentName ? parentName : "", "', ",
          vrLength(position(node) - g_probeAt) / VrGameUnitsPerMetre, " m from the cut, body ", body ? "yes" : "no",
          body ? str::format(" motion ", uint32_t(read<uint8_t>(body, VrGame::BodyMotionType)), " layer ", filter & 0x7F,
            " group ", filter >> 16) : std::string(),
          ", reference ", ref ? (ref == g_probeActor ? "the cut actor" : "another") : "none"));
        logged++;
      }

      uintptr_t asNode = vrGameAsNode(node);

      if (!asNode)
        return;

      auto children = read<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t count = read<uint16_t>(asNode, VrGame::NodeChildCount);

      for (uint16_t i = 0; children && i < count; i++)
        probeNode(children[i], depth + 1, visited, logged);
    }

    void probeCut() {
      if (!VrGameMemory::readable(VrGame::WorldSceneGraph, sizeof(uintptr_t)))
        return;

      uintptr_t root = *reinterpret_cast<const uintptr_t*>(VrGame::WorldSceneGraph);
      uint32_t visited = 0, logged = 0;
      Logger::info("VR: Cut probe: what is near the cut");
      probeNode(root, 0, visited, logged);
      Logger::info(str::format("VR: Cut probe: ", visited, " nodes looked at, ", logged, " with a collision object near"));
    }
  }


  namespace {
    // 30/10: a blade deep in his head or neck kills him (from the main loop): let go of first as a cut does, the blade
    // left in him
    void killByStab(uintptr_t actor) {
      static void* script = nullptr;
      static bool  tried  = false;

      if (!tried) {
        tried  = true;
        script = vrNvseCompile("ref rWho\nBegin Function { rWho }\nrWho.Kill player\nEnd\n");
      }

      if (!script || !actor || vrNpcTouchIsDead(actor))
        return;

      g_pullWanted = PullWanted();

      // 30/10 (user: the NPCs fly): the hand lets go, the corpse not handed to the physics grab (pulled to the palm
      // by its head, the body flew about)
      // 31/10 (user: holding him with one hand and killing him with the other, the first must go on holding him): it
      // goes on holding his body as a death while held does; the blade comes out of him then, his ragdoll not torn
      // between the hand holding him and the blade in him (what threw it about)
      bool kept = false;

      for (uint32_t h = 0; h < 2; h++) {
        if (g_hands[h].held == actor) {
          g_cutOffer[h] = false;
          keepHolding(h, actor, g_hands[h].part);
          letGo(g_hands[h], h, "dead");
          kept = true;
        }
      }

      if (kept && g_lodged.actor == actor)
        freeBlade("he died held by the other hand");

      for (Restrained& r : g_restrained) {
        if (r.actor == actor) {
          freeActor(actor, r.speed);
          r = Restrained();
        }
      }

      later(actor, script, 0);
    }
  }


  void vrNpcTouchSetHandHolds(uint32_t left, uint32_t right) {
    g_handHoldsRef[0] = left;
    g_handHoldsRef[1] = right;
  }


  void vrNpcTouchSetHead(const VrVector3* head) {
    g_hasHead = head != nullptr;

    if (head)
      g_headWorld = *head;
  }


  void vrNpcTouchForgetKept(uint32_t hand) {
    if (hand < 2) {
      g_keepActor[hand] = 0;
      g_cutRegrip[hand] = false;
    }
  }


  bool vrNpcTouchKeptCurls(uint32_t hand, uint32_t heldRef, float* curls) {
    if (hand >= 2 || !heldRef || heldRef != g_keepId[hand])
      return false;

    for (uint32_t f = 0; f < 5; f++)
      if (g_keepCurls[hand][f] >= 0.0f)
        curls[f] += g_keepShare[hand] * (g_keepCurls[hand][f] - curls[f]);

    return true;
  }


  bool vrNpcTouchSever(uintptr_t actor, int32_t limb, const VrVector3& at) {
    static void* scripts[13] = { };
    static bool tried[13] = { };

    if (!g_enabled || !actor || limb < 1 || limb > 12)
      return false;

    // 11/11: another player's character is his game's: never cut here (it lost its head here only, and died here only)
    if (vrNetIsPeerCharacter(actor)) {
      static uint32_t logs = 0;

      if (logs++ < 10)
        Logger::info(str::format("VR: NPC touch: limb ", limb, " not cut: another player's character (his game's)"));

      return false;
    }

    // 04/11: nailed, a body is not cut (a body made fixed taken apart under Havok)
    if (actorNailed(actor))
      return false;

    // 11/11 (user, co-op: "dismembering some NPCs, sometimes their parts were glitching"): a part the game has off him
    // already (its own gore, or the other player's cut done here) is not cut again (a second piece of it, the other game
    // told again)
    if (vrNetLimbGone(actor, limb)) {
      static uint32_t logs = 0;

      if (logs++ < 20)
        Logger::info(str::format("VR: NPC touch: limb ", limb, " not cut: already off him in the game's limb list (form ", std::hex,
          read<uint32_t>(actor, VrGame::FormId), ")"));

      return false;
    }

    // 02/11 (user, print: held, killed, the knife cut off the arm the hand held, the hand left up in the air with it,
    // the body on the ground; "holding him he must stay in the hand"): a body a hand holds is not cut, nor the part a
    // hand holds a living one by
    {
      uint32_t id = VrGameMemory::readable(actor + VrGame::FormId, 4) ? read<uint32_t>(actor, VrGame::FormId) : 0;
      bool heldBody = id && (id == g_handHoldsRef[0] || id == g_handHoldsRef[1]);
      bool heldPart = false;

      // 02/11 (the log: held by his chest, his arm cut off killed him, his kept bone then found 2 m off, the body
      // bugged): nothing cut off one a hand holds
      // 10/11 (user: "holding him in my hand, I want it to cut the head; but when it cut, he let go of the body"): one
      // alive a hand holds is cut now, the hand that held the part cut off takes it, the other goes on holding his body
      // (keepHolding, below); only the corpse the physics grab holds is not cut
      (void) heldPart;

      if (heldBody) {
        static uint32_t logs = 0;

        if (logs++ < 30)
          Logger::info(str::format("VR: NPC touch: limb ", limb, " not cut, ", heldBody ? "his body is held by a hand"
            : "the hand holds him by it"));
        return false;
      }
    }

    // 28/10 (crash in Havok right after a cut while dragged): no more dragging him
    g_pullWanted = PullWanted();

    // 28/10 (the log: a corpse's head cut off again and again): each part once
    {
      CutParts* entry = nullptr;

      for (CutParts& c : g_cutParts)
        if (c.actor == actor)
          entry = &c;

      if (entry && (entry->parts & (1u << limb)))
        return false;

      if (!entry) {
        entry = &g_cutParts[g_nextCutParts++ % 8];
        *entry = CutParts();
        entry->actor = actor;
      }

      entry->parts |= 1u << limb;
    }

    // 28/10: the part cut off looked for after any cut
    g_snapHead[0] = g_snapHead[1] = false;
    g_cutActor = actor;
    g_cutAt3D  = at;
    g_cutWhen  = std::chrono::steady_clock::now();
    g_cutSearch[0] = 0.3f;
    g_cutSearch[1] = 0.8f;
    g_cutSearch[2] = 1.5f;

    // 28/10 (user: cut more parts off): dead, the game's dismember itself, as for a shot at a corpse's limb
    if (slot<IsDeadFn>(actor, VrGame::ActorIsDeadSlot)(actor, nullptr, 0) & 0xFF) {
      if (!dismemberKnown())
        return false;

      if (g_explodeNext) explodeOnly(actor, limb); else severOnly(actor, limb);
      later(actor, nullptr, limb, g_explodeNext ? 1u : 0u);

      if (g_logs++ < 120)
        Logger::info(str::format("VR: NPC touch: limb ", limb, " cut off a corpse (form ", std::hex, read<uint32_t>(actor, VrGame::FormId), ")"));

      return true;
    }

    if (!tried[limb]) {
      tried[limb] = true;
      std::string text = str::format("ref rWho\nBegin Function { rWho }\nrWho.Kill player ", limb, " 1\nEnd\n");
      scripts[limb] = vrNvseCompile(text.c_str());
    }

    if (!scripts[limb])
      return false;

    // Let go of him first: nothing holds a dead man; 28/10 (user: the left holding him, the right cutting: go on
    // holding him): the hand that held the part cut off is offered it, the other takes again what is in its palm
    for (uint32_t h = 0; h < 2; h++) {
      if (g_hands[h].held == actor) {
        g_cutOffer[h] = partInLimb(g_hands[h].part, limb);

        if (!g_cutOffer[h])
          keepHolding(h, actor, g_hands[h].part);
        else
          g_keepActor[h] = 0;

        if (g_logs++ < 120)
          Logger::info(str::format("VR: NPC touch: the ", h ? "right" : "left", " hand held his ", partName(g_hands[h].part),
            g_cutOffer[h] ? ": it takes the part cut off" : ": it goes on holding him (his body in its palm)"));

        letGo(g_hands[h], h, "cut");
      }
    }

    if (g_lodged.actor == actor)
      freeBlade("he is cut");

    for (Restrained& r : g_restrained) {
      if (r.actor == actor) {
        freeActor(actor, r.speed);
        r = Restrained();
      }
    }

    // Cut off, not blown up
    if (g_explodeNext) explodeOnly(actor, limb); else severOnly(actor, limb);

    // 10/11 (user, co-op: "if I cut his leg, will my friend see it"): one alive cut by the blade too (only a corpse's cut was sent)
    vrNetNoteDismember(actor, g_explodeNext ? 1u : 0u, limb);

    // 28/10: the part cut off, for the hand that held him (its bone's body, once his ragdoll takes over)
    static const char* const CutBones[13] = { "", "Bip01 Head", "Bip01 Head", "Bip01 L UpperArm", "Bip01 L Forearm",
      "Bip01 R UpperArm", "Bip01 R Forearm", "Bip01 L Thigh", "Bip01 L Calf", "Bip01 L Foot", "Bip01 R Thigh",
      "Bip01 R Calf", "Bip01 R Foot" };
    g_cutActor = actor;
    g_cutAt3D  = at;
    g_cutWhen  = std::chrono::steady_clock::now();

    if (ShapeBones* cutBones = shapeBonesFor(actor))
      g_cutScale = cutBones->scale;
    std::strncpy(g_cutBone, CutBones[limb], sizeof(g_cutBone) - 1);

    if (g_probes < 4) {
      g_probes++;
      g_probeAt    = at;
      g_probeActor = actor;
      g_probeIn[0] = 0.5f;
      g_probeIn[1] = 1.5f;
    }
    // 28/10 (crash in Havok after a cut): from the main loop, his bones back to the game's pose
    later(actor, scripts[limb], 0);

    if (g_logs++ < 120)
      Logger::info(str::format("VR: NPC touch: limb ", limb, " cut off (form ", std::hex, read<uint32_t>(actor, VrGame::FormId), ")"));

    return true;
  }


  void vrNpcTouchKick(uintptr_t actor, const VrVector3& at, const VrVector3& way, float angle) {
    if (!g_enabled || !actor)
      return;
    if (vrNetIsPeerCharacter(actor)) {
      static uint32_t said = 0;

      if (said++ < 20)
        Logger::info("VR: NPC touch: a kick on another player's character refused (his body is his game's)");

      return;
    }

    g_kicks[g_nextKick++ % 8] = { actor, at, way, angle };
    traceStart(actor, "a melee blow's kick");
    vrNetNoteNpcAct(VrNetNpcAct::Kick, actor, 0.0f, way, at, angle);
  }


  void vrNpcTouchKnockDown(uintptr_t actor, float share) {
    if (vrNetIsPeerCharacter(actor)) {
      static uint32_t said = 0;

      if (said++ < 20)
        Logger::info("VR: NPC touch: a knock-down on another player's character refused (his body is his game's)");

      return;
    }
    // 30/10: three strengths of the game's own knock (PushActorAway's force), the harder the blow the further
    static void* scripts[3] = { };
    static bool  compiled = false;
    static uint32_t logs = 0;

    if (!g_enabled || !actor)
      return;

    if (!compiled) {
      compiled = true;
      const char* texts[3] = {
        // 30/10 (user: thrown far): smaller
        "ref rWho\nBegin Function { rWho }\nplayer.PushActorAway rWho 2\nEnd\n",
        "ref rWho\nBegin Function { rWho }\nplayer.PushActorAway rWho 4\nEnd\n",
        "ref rWho\nBegin Function { rWho }\nplayer.PushActorAway rWho 7\nEnd\n",
      };

      // 05/12 (corpo a corpo; log 052325: the first knock-down's frame had melee_ms_max 36.47, its compile in it, cause not proven): timed
      auto compileStart = std::chrono::steady_clock::now();

      for (uint32_t i = 0; i < 3; i++)
        scripts[i] = vrNvseCompile(texts[i]);

      double compileMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - compileStart).count();
      Logger::info(str::format(scripts[0] ? "VR: NPC touch: knock-downs compiled (PushActorAway) in " : "VR: NPC touch: knock-downs not compiled (no xNVSE bridge?) in ",
        compileMs, " ms (at the first knock-down)"));
    }

    uint32_t k = share < 0.34f ? 0 : share < 0.67f ? 1 : 2;

    if (!scripts[k])
      return;

    later(actor, scripts[k], 0);
    vrNetNoteNpcAct(VrNetNpcAct::Push, actor, float(k == 0 ? 2 : k == 1 ? 4 : 7));

    vrStatsAdd(VrStatK::TouchKnockdowns);   // 06/12 round 12 (perf-0512)
    vrStatsEvent("npc_knockdown", str::format("force=", k == 0 ? 2 : k == 1 ? 4 : 7));

    if (logs++ < 30)
      Logger::info(str::format("VR: NPC touch: a heavy blow knocks him down (force ", k == 0 ? 2 : k == 1 ? 4 : 7, ")"));
  }


  void vrNpcTouchStagger(uintptr_t actor, const VrVector3& way, float distance, const VrVector3& where) {
    vrStatsAdd(VrStatK::TouchStaggers);   // 06/12 round 12 (perf-0512): staggers asked
    VrVector3 across = { way.x, way.y, 0.0f };

    if (!g_enabled || !actor || distance <= 0.0f || vrLength(across) < 1e-3f || vrNpcTouchIsDead(actor))
      return;

    if (vrNetIsPeerCharacter(actor)) {
      static uint32_t said = 0;

      if (said++ < 20)
        Logger::info("VR: NPC touch: a stagger on another player's character refused (his body is his game's)");

      return;
    }

    vrNetNoteNpcAct(VrNetNpcAct::Stagger, actor, 0.0f, way, where, distance);

    // 05/11: a person flinches, with the clip of the part hit; what has no such clip (creatures) still staggers
    uintptr_t base = VrGameMemory::readable(actor + VrGame::RefBaseForm, 4) ? read<uintptr_t>(actor, VrGame::RefBaseForm) : 0;
    Bones bones;

    // 10/11 (user: the punch "all back as in 1.0"): what came after 1.0 off: one hurt while held no longer turns on the
    // player once let go, and a blow slides him back as then instead of playing his hit clip
    constexpr bool AfterV10 = false;

    if (AfterV10 && (g_hands[0].held == actor || g_hands[1].held == actor)) {
      bool known = false;

      for (uintptr_t h : g_hurtHeld)
        known = known || h == actor;

      if (!known)
        g_hurtHeld[g_nextHurt++ % 4] = actor;
    }

    // 06/11: held too (he went without any reaction), unless his dragged walk is playing: the same section of his animation
    if (AfterV10 && base && VrGameMemory::readable(base + VrGame::FormType, 1) && read<uint8_t>(base, VrGame::FormType) == FormTypePerson
     && !g_walkPlayed && findBones(actor, bones)) {
      auto now = std::chrono::steady_clock::now();

      if (actor != g_hitClipLast || std::chrono::duration<float>(now - g_hitClipAt).count() > HitClipEvery) {
        struct { Bone bone; uint32_t part; } const closest[] = {
          { Head, HitHead }, { Neck, HitHead }, { Spine, HitTorso }, { Spine1, HitTorso }, { Spine2, HitTorso },
          { LUpperArm, HitArmLeft }, { LForearm, HitArmLeft }, { LHand, HitArmLeft },
          { RUpperArm, HitArmRight }, { RForearm, HitArmRight }, { RHand, HitArmRight },
          { LThigh, HitLegLeft }, { LCalf, HitLegLeft }, { LFoot, HitLegLeft },
          { RThigh, HitLegRight }, { RCalf, HitLegRight }, { RFoot, HitLegRight },
        };
        float nearest = 1e30f;
        uint32_t part = HitTorso;

        for (const auto& n : closest) {
          if (!bones.node[n.bone])
            continue;

          float d = vrLength(position(bones.node[n.bone]) - where);

          if (d < nearest) {
            nearest = d;
            part = n.part;
          }
        }

        g_hitClipLast = actor;
        g_hitClipAt   = now;
        g_hitClip     = { actor, part };
        ensureLoop();
      }

      return;
    }

    g_stagger = { actor, unit(across), std::min(distance, 0.4f) };
    traceStart(actor, "a stagger");

    if (g_logs++ < 200)
      Logger::info(str::format("VR: NPC touch: a blow staggers him ", int(distance * 100.0f), " cm back"));
  }


  void vrNpcTouchHitWhileDown(uintptr_t actor) {
    static void* script = nullptr;
    static bool  tried  = false;

    if (!g_enabled || !actor || vrNpcTouchIsDead(actor))
      return;

    if (!tried) {
      tried  = true;
      // 05/11: the script's GetKnockedState reads 0 for one pushed: the stage asked of the game, below
      auto compileStart = std::chrono::steady_clock::now();
      script = vrNvseCompile("ref rWho\nBegin Function { rWho }\nplayer.PushActorAway rWho 2\nEnd\n");
      double compileMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - compileStart).count();
      Logger::info(str::format(script ? "VR: NPC touch: a blow at one getting up knocks him down again (its script compiled in "
                                      : "VR: NPC touch: the knocked state check did not compile (in ", compileMs, " ms)"));
    }

    // 10/11 (user: "all back as in 1.0"): 1.0's check never passed, no second knock-down
    constexpr bool KnockAgainAfterV10 = false;

    if (KnockAgainAfterV10 && script && knockStage(actor) == 5) {
      later(actor, script, 0);
      vrNetNoteNpcAct(VrNetNpcAct::Push, actor, 2.0f);
    }
  }


  bool vrNpcTouchNeckAt(uintptr_t actor, const VrVector3& at) {
    Bones bones;

    if (!g_enabled || !actor || !findBones(actor, bones))
      return false;

    static const uint32_t NeckPart = partNamed("neck");
    uint32_t nearest = NoPart;
    float best = 1e30f;

    for (uint32_t p = 0; p < PartCount; p++) {
      if (!hasPart(bones, p))
        continue;

      VrVector3 a, b;
      segment(bones, p, a, b);
      float distance = vrLength(closest(a, b, at) - at) - Parts[p].radius * VrGameUnitsPerMetre;

      if (distance < best) {
        best = distance;
        nearest = p;
      }
    }

    return nearest == NeckPart;
  }


  void vrNpcTouchKillNow(uintptr_t actor) {
    if (vrNetIsPeerCharacter(actor)) {
      static uint32_t said = 0;

      if (said++ < 20)
        Logger::info("VR: NPC touch: a stab kill on another player's character refused (his body is his game's)");

      return;
    }

    if (g_enabled) {
      killByStab(actor);
      vrNetNoteNpcAct(VrNetNpcAct::Kill, actor, 0.0f);
    }
  }


  void vrNpcTouchBlow(uintptr_t actor, const VrVector3& at, const VrVector3& way, float speed, float mass) {
    if (!g_enabled || !actor)
      return;
    if (vrNetIsPeerCharacter(actor)) {
      static uint32_t said = 0;

      if (said++ < 20)
        Logger::info("VR: NPC touch: a blow on another player's character refused (his body is his game's)");

      return;
    }

    g_blows[g_nextBlow++ % 8] = { actor, at, unit(way), speed, mass, BlowWaits };
    vrNetNoteNpcAct(VrNetNpcAct::Blow, actor, 0.0f, way, at, speed, mass);
    g_impactFor = ImpactFor;
  }


  void vrNpcTouchRestore() {
    // 10/11: the worlds as the game left them (nothing else writes them during Swap; its own made again from its locals
    // after it), its locals never touched
    for (auto sb = g_savedBones.rbegin(); sb != g_savedBones.rend(); ++sb) {
      if (!VrGameMemory::readable(sb->node + VrGame::ObjectWorldTranslation, sizeof(VrVector3)))
        continue;

      // 10/11: only a node still holding what we wrote (one freed or made again meanwhile left alone)
      VrGameRotation nowTurn = read<VrGameRotation>(sb->node, VrGame::ObjectWorldRotation);
      VrVector3 nowAt = read<VrVector3>(sb->node, VrGame::ObjectWorldTranslation);

      if (std::memcmp(&nowTurn, &sb->turned, sizeof(nowTurn)) != 0 || std::memcmp(&nowAt, &sb->turnedAt, sizeof(nowAt)) != 0)
        continue;

      write(sb->node, VrGame::ObjectWorldRotation, sb->rotation);
      write(sb->node, VrGame::ObjectWorldTranslation, sb->position);
    }

    traceLine("restored", float(g_savedBones.size()), float(g_savedBones.size()));
    g_savedBones.clear();
  }


  void vrNpcTouchReleaseCreature(uintptr_t actor) {
    g_rideRelease.store(actor);
  }


  bool vrNpcTouchHolds(uint32_t hand) {
    return hand < 2 && (g_hands[hand].held || g_creatureHold[hand].actor);
  }


  // 26/11 (d3d9.vrHeldNpcSpeaks): the person a hand holds now (0 none; creatures not), read only
  uintptr_t vrNpcTouchHeldPerson(uint32_t hand) {
    return hand < 2 ? g_hands[hand].held : 0;
  }


  bool vrNpcTouchJustHeld(uint32_t hand) {
    // 02/11 (the log: each hand letting go was followed by "a blow staggers him"): not a punch for a moment after
    return vrNpcTouchHolds(hand) || (hand < 2 && g_touchClock - g_hands[hand].releasedAt < 0.7f);
  }


  void vrNpcTouchSetHoldEdit(bool editing) {
    if (editing != g_holdEdit)
      Logger::info(editing ? "VR: NPC touch: hold editor on (holding someone: the other hand's grip moves the place held, A picks a finger, the right stick curls it, B puts the automatic place back)"
                           : "VR: NPC touch: hold editor off (the places adjusted are kept)");

    g_holdEdit = editing;
    g_dummyWanted = editing;
  }


  void vrNpcTouchHoldEditInput(const bool grip[2], bool next, bool reset, float stick, float dt) {
    g_holdIn.grip[0] = grip[0];
    g_holdIn.grip[1] = grip[1];
    g_holdIn.next    = next && !g_holdIn.nextWas;
    g_holdIn.reset   = reset && !g_holdIn.resetWas;
    g_holdIn.nextWas = next;
    g_holdIn.resetWas = reset;
    g_holdIn.stick   = stick;
    g_holdIn.dt      = dt;
  }


  bool vrNpcTouchEditsHold() {
    return g_holdEdit && (g_hands[0].held || g_hands[1].held);
  }


  bool vrNpcTouchHoldEditOn() {
    return g_holdEdit;
  }


  void vrNpcTouchHeldCurls(uint32_t hand, float* curls) {
    if (hand >= 2 || !g_hands[hand].held || g_hands[hand].part >= PartCount)
      return;

    loadHoldAdjust();
    const char* name = Parts[g_hands[hand].part].name;

    // Once a frame (the left hand's call, or the right's when the left holds no one): the stick curls the place's
    if (g_holdEdit && (hand == 0 || !g_hands[0].held)) {
      if (g_holdIn.next) {
        g_holdFinger = (g_holdFinger + 1) % 6;
        static const char* const Names[] = { "the thumb", "the index", "the middle finger", "the ring finger", "the little finger", "all the fingers" };
        Logger::info(str::format("VR: NPC touch: the stick curls ", Names[g_holdFinger]));
      }

      if (std::fabs(g_holdIn.stick) > 0.2f) {
        HoldSample& s = editedHold(hand, name);

        for (uint32_t f = 0; f < 5; f++) {
          if (g_holdFinger != 5 && g_holdFinger != f)
            continue;

          float shown = g_holdCurls[hand][f] >= 0.0f ? curls[f] + g_holdShare[hand] * (g_holdCurls[hand][f] - curls[f]) : curls[f];
          float base  = s.curls[f] >= 0.0f ? s.curls[f] : shown;
          s.curls[f]  = std::clamp(base + g_holdIn.stick * g_holdIn.dt * 0.8f, 0.0f, 1.0f);
        }

        // Shown as the place has them
        g_holdShare[hand] = 1.0f;

        for (uint32_t f = 0; f < 5; f++)
          g_holdCurls[hand][f] = s.curls[f];

        g_holdCurled = true;
      } else if (g_holdCurled) {
        g_holdCurled = false;
        saveHoldAdjust();
      }
    }

    for (uint32_t f = 0; f < 5; f++)
      if (g_holdCurls[hand][f] >= 0.0f)
        curls[f] += g_holdShare[hand] * (g_holdCurls[hand][f] - curls[f]);
  }


  void vrNpcTouchDragWalk(bool enabled) {
    g_dragWalk = enabled;
    Logger::info(enabled ? "VR: NPC touch: one held and dragged is given his walk (d3d9.vrNpcDragWalk)"
                         : "VR: NPC touch: one held and dragged slides, with no walk (d3d9.vrNpcDragWalk)");
  }


  void vrNpcTouchHeldStill(bool freeze, bool keepOut, float headApart, float eyeSkin, float bodySkin) {
    g_heldFreeze    = freeze;
    g_heldKeepOut   = keepOut;
    g_heldHeadApart = std::clamp(std::isfinite(headApart) ? headApart : 0.5f, 0.3f, 1.0f);
    g_heldEyeSkin   = std::clamp(std::isfinite(eyeSkin) ? eyeSkin : 0.25f, 0.1f, 0.6f);
    g_heldBodySkin  = std::clamp(std::isfinite(bodySkin) ? bodySkin : 0.18f, 0.05f, 0.5f);
    Logger::info(str::format("VR: NPC touch: one held ", freeze ? "is shown still as taken, his animation cancelled, not walked when dragged"
      : "plays his animation (as before)", " (d3d9.vrNpcHeldFreeze); ", keepOut
      ? str::format("kept out of the player: his feet ", g_heldHeadApart, " m from the head across, his skin ", g_heldEyeSkin,
          " m from the eyes and ", g_heldBodySkin, " m from the body, put out 4 cm a loop at most")
      : std::string("kept 0.38 m from the head across (as before)"), " (d3d9.vrNpcHeldKeepOut, vrNpcHeldHeadApart, vrNpcHeldEyeSkin, vrNpcHeldBodySkin)"));
  }


  void vrNpcTouchDeathReactions(bool enabled) {
    g_deathReactions = enabled;
    Logger::info(enabled ? "VR: Death reaction: on (d3d9.vrDeathReactions): stand a moment, hands to the wound, the fall broken, the speed kept"
                         : "VR: Death reaction: off (d3d9.vrDeathReactions)");
  }


  bool vrNpcTouchSkinFacing(uintptr_t actor, const VrVector3& at, const VrVector3& way, VrVector3& skin, uintptr_t& bone) {
    Bones bones;

    if (!actor || !findBones(actor, bones))
      return false;

    float nearest = 1e9f;
    uint32_t best = NoPart;
    VrVector3 axis = { }, along = { };

    for (uint32_t p = 0; p < PartCount; p++) {
      if (!hasPart(bones, p))
        continue;

      VrVector3 a, b;
      segment(bones, p, a, b);
      VrVector3 on = closest(a, b, at);
      float d = vrLength(at - on) - Parts[p].radius * VrGameUnitsPerMetre;

      if (d < nearest) {
        nearest = d;
        best = p;
        axis = on;
        along = unit(b - a);
      }
    }

    if (best == NoPart)
      return false;

    VrVector3 out = way * -1.0f;
    out = out - along * vrDot(out, along);

    if (vrLength(out) < 1e-3f)
      out = at - axis;

    if (vrLength(out) < 1e-3f)
      return false;

    skin = axis + unit(out) * (Parts[best].radius * VrGameUnitsPerMetre);
    bone = bones.node[Parts[best].from];
    return true;
  }


  namespace { bool g_stabDepthHaptic = true; }

  void vrSetStabDepthHaptic(bool enabled) {
    g_stabDepthHaptic = enabled;
    Logger::info(enabled ? "VR: Stab haptic: the blade in a wound buzzes the hand by its depth (d3d9.vrStabDepthHaptic)"
                         : "VR: Stab haptic: as before (d3d9.vrStabDepthHaptic = False)");
  }


  bool vrStabDepthHapticOn() {
    return g_stabDepthHaptic;
  }


  void vrNpcTouchStabStick(float cm) {
    g_stabStickCm = std::max(cm, 0.0f);
    Logger::info(cm > 0.0f ? str::format("VR: Stab stick: a blade in a wound stays at its depth until the hand pulls ", cm, " cm past it (d3d9.vrStabStickCm)")
                           : std::string("VR: Stab stick: off, the blade follows the hand out as before (d3d9.vrStabStickCm 0)"));
  }


  void vrNpcTouchStabTug(bool enabled) {
    g_stabTug = enabled;
    Logger::info(enabled ? "VR: Stab tug: a blade pulled out fast tugs him towards the hand (d3d9.vrStabTug)" : "VR: Stab tug: off (d3d9.vrStabTug = False)");
  }


  void vrNpcTouchEasyStab(bool enabled) {
    g_easyStab = enabled;
    Logger::info(enabled ? "VR: NPC touch: easy stab (MODWVR's): a thrust in from 0.5 m/s within 50 degrees, a push within 70 (d3d9.vrEasyStab)"
                         : "VR: NPC touch: stab as before: a thrust in from 0.8 m/s within 35 degrees, a push within 60 (d3d9.vrEasyStab = False)");
  }


  void vrNpcTouchNailPins(bool enabled) {
    g_nailPins = enabled;
    Logger::info(enabled ? "VR: Nailed: what a Pins Limbs shot kills stays nailed to what is behind him (d3d9.vrNailPins)"
                         : "VR: Nailed: off (d3d9.vrNailPins)");
  }


  void vrNpcTouchNoteHit(uintptr_t actor, const VrVector3& at, int32_t limb, float damage, const uint8_t* weapon, bool projectile, const VrVector3& way) {
    HitNote& note = g_hitNotes[g_hitNoteNext % std::size(g_hitNotes)];
    note.actor      = 0;
    note.way        = way;
    note.pinChecked = false;
    note.spikeChecked = false;
    note.at         = at;
    note.limb       = limb;
    note.damage     = damage;
    note.weapon     = weapon;
    note.projectile = projectile;
    note.when       = GetTickCount64();
    note.actor      = actor;
    g_hitNoteNext++;
  }


  namespace {

    // 05/11 (user: bodies tremble on the ground; NVForever's rest rule, [observed on its engine]: velocities flip while the
    // bones hardly move, so how far they went over a window, not how fast they go): every RestWindow the corpses about the
    // player are measured; whichever moved under RestStill for RestAfter has its bodies damped as a nailed one's (they come
    // to rest), until a bone moves over RestWake (a blow) or a hand takes him
    constexpr float    RestWindow = 0.25f;     // s
    constexpr float    RestStill  = 1.0f;      // game units in a window
    constexpr float    RestWake   = 4.0f;
    constexpr float    RestAfter  = 1.0f;      // s
    constexpr float    RestFar    = 6.0f * VrGameUnitsPerMetre;
    constexpr uint32_t RestCorpses = 8;
    constexpr uint32_t RestBodies = 24;

    struct RestingCorpse {
      uintptr_t actor = 0;
      VrVector3 at[BoneCount] = { };
      float     still = 0.0f;
      bool      calmed = false;
      uintptr_t body[RestBodies] = { };
      float     linear[RestBodies] = { };
      float     angular[RestBodies] = { };
      uint32_t  bodies = 0;
      bool      seen = false;
    };

    RestingCorpse g_resting[RestCorpses];
    float g_restClock = 0.0f;
    uint32_t g_restLogs = 0;

    void wakeCorpse(RestingCorpse& c) {
      void* now[RestBodies] = { };
      uint32_t count = vrNpcTouchRagdollBodies(reinterpret_cast<void*>(c.actor), now, RestBodies);

      for (uint32_t i = 0; i < c.bodies; i++) {
        for (uint32_t k = 0; k < count; k++) {
          if (reinterpret_cast<uintptr_t>(now[k]) == c.body[i] && VrGameMemory::readable(c.body[i] + BodyAngularDamping, 4)) {
            write(c.body[i], BodyLinearDamping, c.linear[i]);
            write(c.body[i], BodyAngularDamping, c.angular[i]);
          }
        }
      }

      c.calmed = false;
      c.bodies = 0;
      c.still  = 0.0f;
    }

    void calmCorpse(RestingCorpse& c) {
      void* now[RestBodies] = { };
      uint32_t count = vrNpcTouchRagdollBodies(reinterpret_cast<void*>(c.actor), now, RestBodies);
      c.bodies = 0;

      for (uint32_t k = 0; k < count; k++) {
        uintptr_t b = reinterpret_cast<uintptr_t>(now[k]);

        if (!VrGameMemory::readable(b + BodyAngularDamping, 4))
          continue;

        float linear  = read<float>(b, BodyLinearDamping);
        float angular = read<float>(b, BodyAngularDamping);

        // Read as damping only (calmPinned's test)
        if (!std::isfinite(linear) || !std::isfinite(angular) || linear < 0.0f || linear >= 20.0f || angular < 0.0f || angular >= 20.0f)
          continue;

        c.body[c.bodies] = b;
        c.linear[c.bodies] = linear;
        c.angular[c.bodies] = angular;
        c.bodies++;
        write(b, BodyLinearDamping, 3.0f);
        write(b, BodyAngularDamping, 6.0f);
      }

      c.calmed = true;
      vrStatsAdd(VrStatK::CorpsesCalmed);   // 06/12 round 12 (perf-0512)

      if (g_restLogs++ < 30)
        Logger::info(str::format("VR: NPC touch: a corpse at rest, its ", c.bodies, " bodies calmed"));
    }

    void settleCorpses(float dt) {
      g_restClock += dt;

      if (g_restClock < RestWindow)
        return;

      float window = g_restClock;
      g_restClock = 0.0f;

      uintptr_t self = player();

      if (!self || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return;

      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

      if (!actors || end > MaxProcessActors)
        return;

      VrVector3 me = read<VrVector3>(self, VrGame::RefLocation);

      for (RestingCorpse& c : g_resting)
        c.seen = false;

      for (uint32_t i = 0; i < end; i++) {
        uintptr_t actor = actors[i];

        if (!actor || actor == self || !callable(actor, VrGame::ActorIsDeadSlot) || !vrNpcTouchIsDead(actor))
          continue;

        if (vrLength(read<VrVector3>(actor, VrGame::RefLocation) - me) > RestFar)
          continue;

        RestingCorpse* c = nullptr;

        for (RestingCorpse& r : g_resting)
          if (r.actor == actor)
            c = &r;

        for (RestingCorpse& r : g_resting)
          if (!c && !r.actor)
            c = &r;

        Bones bones;

        if (!c || !findBones(actor, bones))
          continue;

        bool fresh = c->actor != actor;

        if (fresh) {
          *c = RestingCorpse();
          c->actor = actor;
        }

        c->seen = true;

        // A hand on him, a reaction or a nail: not ours
        uint32_t formId = read<uint32_t>(actor, VrGame::FormId);

        if (reactionHeld(actor, formId)) {
          if (c->calmed)
            wakeCorpse(*c);

          fresh = true;
        }

        float moved = 0.0f;

        for (uint32_t b = 0; b < BoneCount; b++) {
          if (!bones.node[b])
            continue;

          VrVector3 p = position(bones.node[b]);

          if (!fresh)
            moved = std::max(moved, vrLength(p - c->at[b]));

          c->at[b] = p;
        }

        if (fresh)
          continue;

        if (moved > RestWake && c->calmed)
          wakeCorpse(*c);
        else if (moved < RestStill)
          c->still += window;
        else
          c->still = 0.0f;

        if (!c->calmed && c->still >= RestAfter)
          calmCorpse(*c);
      }

      // Gone from the list: nothing of his to put back
      for (RestingCorpse& c : g_resting)
        if (c.actor && !c.seen)
          c = RestingCorpse();
    }

  }


  namespace {
    uintptr_t g_traceActor = 0;
    float     g_traceLeft  = 0.0f;
    FILE*     g_trace      = nullptr;
    bool      g_traceTried = false;
    uint32_t  g_traceFrame = 0;
    uint32_t  g_traceLines = 0;
    uint32_t  g_traceRuns  = 0;

    void traceStart(uintptr_t actor, const char* why) {
      if (!actor || g_traceRuns >= 40)
        return;

      if (!g_traceTried) {
        g_traceTried = true;
        g_trace = std::fopen("FalloutNV_hittrace.csv", "w");

        if (g_trace) {
          std::fprintf(g_trace, "clock,frame,loop,what,root_x,root_y,root_z,head_x,head_y,head_z,neck_turn_deg,a,b,c\n");
          Logger::info("VR: NPC touch: 2 s after each blow or hold traced in FalloutNV_hittrace.csv (his root and head each frame and loop, cm)");
        }
      }

      if (!g_trace)
        return;

      if (actor != g_traceActor || g_traceLeft <= 0.0f) {
        g_traceRuns++;
        std::fprintf(g_trace, "# %s, form %08X\n", why, VrGameMemory::readable(actor + VrGame::FormId, 4) ? read<uint32_t>(actor, VrGame::FormId) : 0u);
      }

      g_traceActor = actor;
      g_traceLeft  = 2.0f;
    }

    void traceLine(const char* what, float a, float b, float c) {
      if (!g_traceActor || !g_trace || g_traceLeft <= 0.0f || g_traceLines > 60000)
        return;

      if (!actorListed(g_traceActor)) {
        g_traceActor = 0;
        return;
      }

      const float cm = 100.0f / VrGameUnitsPerMetre;
      VrVector3 root = read<VrVector3>(g_traceActor, VrGame::RefLocation);
      VrVector3 head = { };
      float neck = 0.0f;
      Bones bones;

      if (findBones(g_traceActor, bones) && bones.node[Head]) {
        head = position(bones.node[Head]);

        // the neck's world turn off its saved one, if we turned it (degrees)
        if (bones.node[Neck]) {
          for (const auto& sb : g_savedBones) {
            if (sb.node == bones.node[Neck]) {
              VrGameRotation now = rotation(sb.node);
              float tr = 0.0f;

              for (uint32_t i = 0; i < 3; i++)
                for (uint32_t j = 0; j < 3; j++)
                  tr += now.m[i][j] * sb.rotation.m[i][j];

              neck = std::acos(std::clamp((tr - 1.0f) * 0.5f, -1.0f, 1.0f)) * 57.29578f;
            }
          }
        }
      }

      g_traceLines++;
      std::fprintf(g_trace, "%.4f,%u,%u,%s,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.1f,%.3f,%.3f,%.3f\n", g_touchClock, g_traceFrame, g_traceLoop, what,
        root.x * cm, root.y * cm, root.z * cm, head.x * cm, head.y * cm, head.z * cm, neck, a, b, c);
    }

    struct TraceFrameEnd {
      ~TraceFrameEnd() { traceLine("frame end"); if (g_trace && g_traceLeft <= 0.0f) std::fflush(g_trace); }
    };
  }


  namespace {
    // 22/11 (user: "when I take an NPC with my hand and hold him, his animations must be cancelled: that is not happening").
    // What holding did: SetRestrained 1, StopCombat, SpeedMult 0 (holdActor) and his mover answering no movement
    // (g_heldMovers): his AI's walking stopped, never his animation. His idles, his look at the player, his combat stance kept
    // playing, and dragged, the walk played on him (vrNpcDragWalk) with his speed given back moved him by himself. Now his
    // skeleton is SHOWN as it was when taken: each frame every node under his "Bip01" put back where it was against his 3D root
    // then (the root the game's: dragged and turned, he goes whole), before the hands touch, pull and solve him (the part held
    // still goes to the hand, the slaps still swing him). Only the WORLD transforms, in the frame, saved in g_savedBones and
    // given back by vrNpcTouchRestore once drawn, as turnBone's (10/11): his locals, his animation's clock, his character
    // controller and his ragdoll's bodies are never touched, and the game's next update (Havok's keyframing of his bodies in
    // it) finds his own pose. Let go, his own pose comes back over FrozenBlendOut; dead, dying, knocked down, sitting,
    // unloaded, his 3D made again, a menu: dropped at once, nothing written
    constexpr uint32_t FrozenMost     = 256;
    constexpr float    FrozenBlendOut = 0.3f;

    struct Frozen {
      uintptr_t      actor   = 0;
      uintptr_t      root    = 0;
      uint32_t       count   = 0;
      bool           letGo   = false;
      float          share   = 0.0f;
      float          heldFor = 0.0f;
      uintptr_t      node[FrozenMost];
      VrGameRotation turn[FrozenMost];   // against his root's
      VrVector3      at[FrozenMost];     // in his root's axes, unscaled
    };

    Frozen   g_frozen[2];
    uint32_t g_frozenLogs = 0;
    uint32_t g_frozenPosed = 0, g_frozenAdded = 0;
    float    g_frozenCountFor = 0.0f;

    void dropFrozen(Frozen& f, const char* why) {
      if (f.actor && why && g_frozenLogs++ < 80)
        Logger::info(str::format("VR: NPC touch: held still: his own animation shown again at once (", why, ", held ", f.heldFor, " s)"));

      f.actor   = 0;
      f.root    = 0;
      f.count   = 0;
      f.letGo   = false;
      f.share   = 0.0f;
      f.heldFor = 0.0f;
    }

    void heldStillReset() {
      for (Frozen& f : g_frozen)
        dropFrozen(f, nullptr);

      g_eyeActor = 0;
      g_eyeLeast = 0.0f;
      g_eyeHold  = 0.0f;
    }

    // A node's world set, saved first for vrNpcTouchRestore (as turnWorld)
    void setWorld(uintptr_t node, const VrGameRotation& turn, const VrVector3& at) {
      SavedBone* saved = nullptr;

      for (SavedBone& sb : g_savedBones) {
        if (sb.node == node) {
          saved = &sb;
          break;
        }
      }

      if (!saved) {
        g_savedBones.push_back({ node, rotation(node), position(node), VrGameRotation(), VrVector3() });
        saved = &g_savedBones.back();
      }

      write(node, VrGame::ObjectWorldRotation, turn);
      write(node, VrGame::ObjectWorldTranslation, at);
      saved->turned   = read<VrGameRotation>(node, VrGame::ObjectWorldRotation);
      saved->turnedAt = read<VrVector3>(node, VrGame::ObjectWorldTranslation);
    }

    uintptr_t frozenRoot(uintptr_t actor) {
      if (!actor || !callable(actor, VrGame::RefGet3DSlot))
        return 0;

      uintptr_t root = slot<Get3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr);
      return root ? vrGameAsNode(root) : 0;
    }

    uintptr_t frozenSkeleton(uintptr_t root) {
      uintptr_t skeleton = root ? vrFindGameObject(root, "Bip01", SkeletonDepth) : 0;
      return skeleton ? skeleton : root ? vrFindGameObject(root, "Bip01 NonAccum", SkeletonDepth) : 0;
    }

    float frozenScale(uintptr_t root) {
      float scale = read<float>(root, VrGame::ObjectWorldScale);
      return std::isfinite(scale) && scale > 0.01f && scale < 100.0f ? scale : 1.0f;
    }

    // Why he cannot be shown still now (null: he can)
    const char* frozenRefused(uintptr_t actor) {
      if (!actorListed(actor))
        return "no longer among the actors near";

      if (vrNetIsPlayerCharacter(actor))
        return "another player";

      if (vrNpcTouchIsDead(actor))
        return "dead";

      int32_t life = read<int32_t>(actor, VrGame::ActorLifeState);

      if (life != 0 && life != 5)
        return "dying or unconscious";

      if (knockStage(actor))
        return "knocked down";

      if (sitState(actor) > 0)
        return "sitting or lying in furniture";

      return nullptr;
    }

    bool captureFrozen(Frozen& f, uintptr_t actor) {
      uintptr_t root = frozenRoot(actor);
      uintptr_t skeleton = frozenSkeleton(root);

      if (!skeleton)
        return false;

      VrGameRotation back = vrTranspose(rotation(root));
      VrVector3 rootAt = position(root);
      float inverse = 1.0f / frozenScale(root);
      uint32_t count = 0;
      bool over = false;

      vrVisitGameObjects(skeleton, SkeletonDepth, [&] (uintptr_t object, uint32_t) {
        if (count >= FrozenMost) {
          over = true;
          return;
        }

        f.node[count] = object;
        f.turn[count] = back * rotation(object);
        f.at[count]   = (back * (position(object) - rootAt)) * inverse;
        count++;
      });

      if (over || !count) {
        if (g_frozenLogs++ < 80)
          Logger::info(str::format("VR: NPC touch: held still: his skeleton not kept (", over ? "over 256 nodes" : "no nodes", ")"));

        return false;
      }

      f.actor   = actor;
      f.root    = root;
      f.count   = count;
      f.letGo   = false;
      f.share   = 1.0f;
      f.heldFor = 0.0f;

      if (g_frozenLogs++ < 80)
        Logger::info(str::format("VR: NPC touch: held still: his pose kept as he was taken (", count,
          " nodes under his skeleton), his own animation not shown until let go (d3d9.vrNpcHeldFreeze)"));

      return true;
    }

    struct FrozenSeen {
      uintptr_t      node;
      VrGameRotation gameTurn, turn;
      VrVector3      gameAt, at;
    };

    bool poseFrozen(Frozen& f) {
      uintptr_t root = frozenRoot(f.actor);

      if (!root || root != f.root)
        return false;

      uintptr_t skeleton = frozenSkeleton(root);

      if (!skeleton)
        return false;

      VrGameRotation rootTurn = rotation(root);
      VrVector3 rootAt = position(root);
      float scale = frozenScale(root);
      float share = std::clamp(f.share, 0.0f, 1.0f);
      static std::vector<FrozenSeen> seen;
      seen.clear();
      uint32_t next = 0;

      vrVisitGameObjects(skeleton, SkeletonDepth, [&] (uintptr_t object, uint32_t) {
        if (seen.size() >= FrozenMost * 2)
          return;

        VrGameRotation gameTurn = rotation(object);
        VrVector3 gameAt = position(object);
        int32_t found = -1;

        if (next < f.count && f.node[next] == object)
          found = int32_t(next);

        for (uint32_t i = 0; found < 0 && i < f.count; i++)
          if (f.node[i] == object)
            found = int32_t(i);

        VrGameRotation turn;
        VrVector3 at;

        if (found >= 0) {
          next = uint32_t(found) + 1;
          turn = rootTurn * f.turn[found];
          at   = rootAt + (rootTurn * f.at[found]) * scale;
        } else {
          // One added since he was taken (a weapon drawn, a hat): carried by its parent as the game has it on it
          uintptr_t parent = read<uintptr_t>(object, VrGame::ObjectParent);
          const FrozenSeen* p = nullptr;

          for (auto s = seen.rbegin(); s != seen.rend() && !p; ++s)
            if (s->node == parent)
              p = &*s;

          if (!p) {
            seen.push_back({ object, gameTurn, gameTurn, gameAt, gameAt });
            return;
          }

          VrGameRotation back = vrTranspose(p->gameTurn);
          turn = p->turn * (back * gameTurn);
          at   = p->at + p->turn * (back * (gameAt - p->gameAt));
          g_frozenAdded++;
        }

        // Let go (or taken again while let go): between his own pose and the one kept
        if (share < 0.999f) {
          turn = vrGameRotationFromQuaternion(vrSlerp(vrQuaternionFromGameRotation(gameTurn), vrQuaternionFromGameRotation(turn), share));
          at   = gameAt + (at - gameAt) * share;
        }

        setWorld(object, turn, at);
        seen.push_back({ object, gameTurn, turn, gameAt, at });
      });

      g_frozenPosed++;
      return true;
    }

    // Each frame before the hands touch anyone: the ones held kept still, the ones let go given their own pose back
    void updateHeldStill(float dt) {
      // The one kept out of the eyes, let go: forgotten
      if (g_eyeActor && g_hands[0].held != g_eyeActor && g_hands[1].held != g_eyeActor) {
        g_eyeActor = 0;
        g_eyeLeast = 0.0f;
        g_eyeHold  = 0.0f;
      }

      if (!g_heldFreeze) {
        for (Frozen& f : g_frozen)
          dropFrozen(f, nullptr);

        return;
      }

      // Taken: his pose kept (one per actor); taken again while his own pose came back, the kept one comes back
      for (uint32_t h = 0; h < 2; h++) {
        uintptr_t actor = g_hands[h].held;

        if (!actor)
          continue;

        Frozen* mine = nullptr;
        Frozen* free = nullptr;

        for (Frozen& f : g_frozen) {
          if (f.actor == actor)
            mine = &f;
          else if (!f.actor && !free)
            free = &f;
        }

        if (mine) {
          mine->letGo = false;
          continue;
        }

        for (Frozen& f : g_frozen) {
          if (!free && f.letGo) {
            dropFrozen(f, nullptr);
            free = &f;
          }
        }

        Bones bones;

        if (!free || frozenRefused(actor) || !findBones(actor, bones))
          continue;

        captureFrozen(*free, actor);
      }

      for (Frozen& f : g_frozen) {
        if (!f.actor)
          continue;

        bool held = g_hands[0].held == f.actor || g_hands[1].held == f.actor;

        if (!held && !f.letGo) {
          f.letGo = true;

          if (g_frozenLogs++ < 80)
            Logger::info(str::format("VR: NPC touch: held still: let go after ", f.heldFor, " s, his own animation back over ",
              FrozenBlendOut, " s"));
        }

        if (held)
          f.heldFor += dt;

        f.share = f.letGo ? f.share - dt / FrozenBlendOut : std::min(f.share + dt / FrozenBlendOut, 1.0f);

        if (f.letGo && f.share <= 0.0f) {
          dropFrozen(f, nullptr);
          continue;
        }

        if (const char* why = frozenRefused(f.actor)) {
          dropFrozen(f, why);
          continue;
        }

        if (!poseFrozen(f))
          dropFrozen(f, "his 3D made again");
      }

      if ((g_frozenCountFor += dt) >= 5.0f) {
        static uint32_t countLogs = 0;

        if (g_frozenPosed && countLogs++ < 40)
          Logger::info(str::format("VR: NPC touch: held still: posed ", g_frozenPosed, " times over ", g_frozenCountFor,
            " s (", g_frozenAdded, " node poses carried by their parents, added since he was taken)"));

        g_frozenCountFor = 0.0f;
        g_frozenPosed = g_frozenAdded = 0;
      }
    }

    // 22/11: the eyes and the body under them (a column from the eyes down, the VR body drawn under the head): the gap his skin
    // keeps from it (m), the eyes' share of it (m below them), the column's length (m)
    constexpr float EyeZone    = 0.20f;
    constexpr float BodyColumn = 1.30f;

    struct EyeCount {
      float       time = 0.0f;
      uint32_t    frames = 0, skinIn = 0, targets = 0;
      float       nearest = 1e9f, targetCm = 0.0f, least = 0.0f, across = 1e9f;
      const char* part = "";
    };

    EyeCount g_eyeCount;
    uint32_t g_eyeLogs = 0;

    float bodyGap(const VrVector3& onColumn) {
      return onColumn.z > g_headWorld.z - EyeZone * VrGameUnitsPerMetre ? g_heldEyeSkin : g_heldBodySkin;
    }

    // The place a hand holds him by, kept out of the player's eyes and body (its part's radius and the gap): the hand drawn on it
    // stays out too
    VrVector3 keepFromBody(uintptr_t actor, const VrVector3& target, float radius) {
      if (!g_heldKeepOut || !g_hasHead)
        return target;

      const float u = VrGameUnitsPerMetre;
      VrVector3 top = g_headWorld;
      VrVector3 bottom = g_headWorld - VrVector3 { 0.0f, 0.0f, BodyColumn * u };
      VrVector3 c = closest(top, bottom, target);
      bool eyes = c.z > top.z - EyeZone * u;
      float least = (bodyGap(c) + radius) * u;
      VrVector3 off = eyes ? target - c : VrVector3 { target.x - c.x, target.y - c.y, 0.0f };
      float d = vrLength(off);

      if (d >= least)
        return target;

      VrVector3 way = d > 1e-3f ? off * (1.0f / d) : VrVector3 { };

      if (vrLength(way) < 0.5f) {
        VrVector3 him = read<VrVector3>(actor, VrGame::RefLocation);
        way = unit(VrVector3 { him.x - c.x, him.y - c.y, 0.0f });
      }

      if (vrLength(way) < 0.5f)
        return target;

      g_eyeCount.targets++;
      g_eyeCount.targetCm = std::max(g_eyeCount.targetCm, (least - d) / u * 100.0f);

      return eyes ? c + way * least : VrVector3 { c.x + way.x * least, c.y + way.y * least, target.z };
    }

    // One a hand holds, as shown this frame: how near his skin (the parts not held) comes to the eyes and the body; his feet
    // asked further from the head across while it is too near (g_eyeLeast, rising at most EyeLeastRise, kept EyeLeastHold, then
    // falling slowly), and the main loop asked to put him out when he is nearer than that (the hand still, nothing pulling)
    void eyesFromHeld(uintptr_t actor, const Bones& bones, const uint32_t holderPart[3], float dt) {
      if (!g_heldKeepOut || !g_hasHead)
        return;

      constexpr float EyeLeastMost = 1.0f, EyeLeastRise = 1.5f, EyeLeastFall = 0.1f, EyeLeastHold = 0.5f;
      const float u = VrGameUnitsPerMetre;
      VrVector3 top = g_headWorld;
      VrVector3 bottom = g_headWorld - VrVector3 { 0.0f, 0.0f, BodyColumn * u };
      VrVector3 him = read<VrVector3>(actor, VrGame::RefLocation);
      float across = vrLength(VrVector3 { him.x - top.x, him.y - top.y, 0.0f }) / u;
      float nearest = 1e9f, more = 0.0f;
      uint32_t nearestPart = NoPart;

      for (uint32_t p = 0; p < PartCount; p++) {
        if (!hasPart(bones, p) || p == holderPart[0] || p == holderPart[1])
          continue;

        VrVector3 a, b;
        segment(bones, p, a, b);
        VrSegmentClosest c = vrSegmentClosest(VrSegment { a, b }, VrSegment { top, bottom });
        VrVector3 onColumn = along(top, bottom, c.t);
        float skin = c.distance / u - Parts[p].radius;
        float gap = bodyGap(onColumn);

        if (skin - gap < nearest) {
          nearest = skin - gap;
          nearestPart = p;
        }

        if (skin < gap)
          more = std::max(more, gap - skin);
      }

      if (g_eyeActor != actor) {
        g_eyeActor = actor;
        g_eyeLeast = 0.0f;
        g_eyeHold  = 0.0f;
      }

      float required = more > 0.005f ? std::min(across + more, EyeLeastMost) : 0.0f;

      if (required > 0.0f) {
        g_eyeHold = EyeLeastHold;

        if (required > g_eyeLeast)
          g_eyeLeast = std::min(required, std::max(g_eyeLeast, across) + EyeLeastRise * dt);
      } else if ((g_eyeHold -= dt) <= 0.0f) {
        g_eyeLeast = std::max(g_eyeLeast - EyeLeastFall * dt, 0.0f);
      }

      float least = std::max(g_heldHeadApart, g_eyeLeast);

      if (across < least - 0.01f && (!g_pullWanted.actor || g_pullWanted.actor == actor) && ensureLoop()) {
        g_pullWanted.actor = actor;
        g_pullWanted.loops = 0;
        g_eyePutOut++;
      }

      EyeCount& n = g_eyeCount;
      n.frames++;
      n.skinIn += more > 0.005f ? 1 : 0;
      n.least = std::max(n.least, least);
      n.across = std::min(n.across, across);

      if (nearest < n.nearest) {
        n.nearest = nearest;
        n.part = nearestPart < PartCount ? Parts[nearestPart].name : "";
      }

      if ((n.time += dt) >= 1.0f) {
        if ((n.skinIn || n.targets || g_eyePutOut) && g_eyeLogs++ < 120)
          Logger::info(str::format("VR: NPC touch: kept out of the player over 1 s: his skin came ", n.skinIn ? "INSIDE" : "outside",
            " the gap (", g_heldEyeSkin, " m from the eyes, ", g_heldBodySkin, " from the body) in ", n.skinIn, " of ", n.frames,
            " frames, at worst ", -n.nearest * 100.0f, " cm into it (his ", n.part, "); his feet ", n.across, " m from the head across",
            " at the nearest, kept ", n.least, " m (", g_heldHeadApart, " at least); the place held moved out ", n.targets,
            " times (at most ", n.targetCm, " cm); the main loop asked to put him out ", g_eyePutOut, " times"));

        n = EyeCount();
        g_eyePutOut = 0;
      }
    }
  }


  void vrNpcTouchUpdate(const VrNpcTouchHand given[2], float dt, VrNpcTouchResult& result) {
    g_traceFrame++;

    // 10/11: a frame whose putting back did not run (a load, a frame cut short): its turns forgotten, nothing written
    // into nodes that may be gone
    g_savedBones.clear();

    if (g_traceActor && (g_traceLeft -= std::max(dt, 0.0f)) <= 0.0f) {
      g_traceActor = 0;

      if (g_trace)
        std::fflush(g_trace);
    }

    traceLine("frame start");
    TraceFrameEnd traceEnd;
    settleCorpses(dt);

    // 28/10 (the log: the second hand taking him, the first let go 0.2 s later): a held hand is let go only once its
    // grip has been open GripOpenFor in a row or its controller without tracking TrackLostFor; meanwhile it holds on,
    // where it was last seen
    VrNpcTouchHand hands[2] = { given[0], given[1] };

    // 31/10: the training NPC placed and taken away from the game's main loop
    if (g_dummyWanted != (g_dummyId != 0))
      ensureLoop();

    // 31/10: the hold editor: the other hand's grip drags the place held, in the part's bone's axes
    for (uint32_t h = 0; g_holdEdit && h < 2; h++) {
      Hand& hand = g_hands[h];
      uint32_t o = 1 - h;

      if (!hand.held || hand.part >= PartCount || !given[o].tracked) {
        g_holdDragging[h] = false;
        continue;
      }

      loadHoldAdjust();
      const char* partName = Parts[hand.part].name;

      if (!callable(hand.held, VrGame::RefGet3DSlot))
        continue;

      uintptr_t root = slot<Get3DFn>(hand.held, VrGame::RefGet3DSlot)(hand.held, nullptr);
      uintptr_t node = root ? vrGameAsNode(root) : 0;
      uintptr_t bone = node ? vrFindGameObject(node, BoneNames[Parts[hand.part].from], SkeletonDepth) : 0;

      if (bone && g_holdIn.grip[o]) {
        HoldSample& s = editedHold(h, partName);

        if (!g_holdDragging[h]) {
          g_holdDragging[h] = true;
          g_holdDragFrom[h] = given[o].palm;
          g_holdPoint0[h]   = hand.point;
        }

        hand.point = g_holdPoint0[h] + vrTranspose(rotation(bone)) * (given[o].palm - g_holdDragFrom[h]);
        s.offset   = hand.point - s.at;
      } else if (g_holdDragging[h]) {
        g_holdDragging[h] = false;
        saveHoldAdjust();
        Logger::info(str::format("VR: NPC touch: a hold place on his ", partName, " moved ",
          vrLength(hand.point - g_holdTaken[h]) / VrGameUnitsPerMetre * 100.0f, " cm from where the hand took him, saved (",
          g_holdMap[partName].size(), " on it)"));
      }

      // B: the place where the hand took him (or the one it adjusts) taken away, the others near blended again
      if (g_holdIn.reset) {
        std::vector<HoldSample>& list = g_holdMap[partName];
        int32_t nearby = g_holdSample[h];

        for (size_t i = 0; nearby < 0 && i < list.size(); i++)
          if (vrLength(list[i].at - g_holdTaken[h]) < HoldSame * VrGameUnitsPerMetre)
            nearby = int32_t(i);

        if (nearby >= 0 && size_t(nearby) < list.size())
          list.erase(list.begin() + nearby);

        g_holdSample[h]   = -1;
        g_holdDragging[h] = false;
        applyHoldBlend(h, partName);
        saveHoldAdjust();
        Logger::info(str::format("VR: NPC touch: the hold place on his ", partName, " where the hand took him ",
          nearby >= 0 ? "taken away" : "was the automatic one already", " (", list.size(), " left on it)"));
      }
    }

    for (uint32_t h = 0; h < 2; h++) {
      Hand& hand = g_hands[h];

      if (!hand.held) {
        hand.open = hand.lost = 0.0f;
        continue;
      }

      hand.lost = given[h].tracked ? 0.0f : hand.lost + dt;
      hand.open = !given[h].tracked || given[h].grip ? 0.0f : hand.open + dt;

      if (!given[h].tracked && hand.lost < TrackLostFor && hand.had) {
        if (!hand.loggedLost) {
          hand.loggedLost = true;
          Logger::info(str::format("VR: NPC touch: the ", h ? "right" : "left", " controller lost its tracking while holding, held on"));
        }

        hands[h].tracked = true;
        hands[h].palm    = hand.last;
        hands[h].fingers = hand.lastFingers;
      }

      if (hands[h].tracked && !given[h].grip && hand.open < GripOpenFor)
        hands[h].grip = true;
    }

    result = VrNpcTouchResult();
    uintptr_t self = player();
    g_capsuleCount = 0;
    g_creatureCapsules = 0;
    g_reachCount   = 0;

    if (!g_enabled || !self || dt <= 0.0f
     || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
     || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t))) {
      for (Hand& h : g_hands)
        h = Hand();

      for (Touched& t : g_touched)
        t = Touched();

      g_lodged   = Lodged();
      g_hadBlade = false;
      // 22/11: nobody held still nor kept out (a menu, a load): nothing written
      heldStillReset();
      return;
    }

    stepStagger(dt, g_hands[0].held || g_hands[1].held);

    // 30/10: the main loop's work (the bleeding too) asked for at once
    ensureLoop();

    const float u = VrGameUnitsPerMetre;
    VrVector3 velocity[2] = { };
    float speed[2] = { };
    float slapSpeed[2] = { };

    // 31/10 (user, prints: walking up to them their arms swung back, twisted): the hands' speed against the player's
    // own for the slaps only, as the blade's (running up at 4 m/s, a hand still at his side went into an arm faster
    // than a slap, 2.5); 31/10 (user: running, the weapon and the arm went back and forth, stretched): the rest keeps
    // the speed in the world (running past ShoveSpeed the hand skips its own body, capped at HandFastest, that made it
    // lag behind the controller)
    static VrVector3 lastSelfAt = { };
    static bool      hadSelf    = false;
    VrVector3 selfAt    = read<VrVector3>(self, VrGame::RefLocation);
    VrVector3 selfMoved = hadSelf ? selfAt - lastSelfAt : VrVector3 { };
    lastSelfAt = selfAt;
    hadSelf    = true;

    if (vrLength(selfMoved) > 0.5f * u)
      selfMoved = VrVector3 { };

    g_carryStep = selfMoved;

    // 02/11: each hand's acceleration against the player (m/s2), what shakes one held
    VrVector3 shake[2] = { };

    for (uint32_t h = 0; h < 2; h++) {
      if (hands[h].tracked && g_hands[h].had) {
        velocity[h]  = (hands[h].palm - g_hands[h].last) * (1.0f / (dt * u));
        g_handStep[h] = hands[h].palm - g_hands[h].last;

        if (vrLength(g_handStep[h]) > 0.5f * u)
          g_handStep[h] = VrVector3 { };
        slapSpeed[h] = vrLength(velocity[h] - selfMoved * (1.0f / (dt * u)));

        VrVector3 own = velocity[h] - selfMoved * (1.0f / (dt * u));

        // 04/11 (user: held, he trembles, a fake trail, the frames not aligned): the acceleration from a frame's raw
        // speeds was noise (the hand tracked and the player's step measured at different moments, frames of different
        // lengths): past its 6 m/s2 all the time, his head, chest and arms kicked each frame. Now from the speed
        // smoothed over 60 ms
        if (g_hands[h].hasVel && dt > 1e-4f) {
          VrVector3 before = g_hands[h].velSmooth;
          g_hands[h].velSmooth = before + (own - before) * (1.0f - std::exp(-dt / 0.06f));
          shake[h] = clampLength((g_hands[h].velSmooth - before) * (1.0f / dt), 40.0f);
        } else {
          g_hands[h].velSmooth = own;
        }

        // How far the part held follows a shaking hand: quick to rise, slow to fall, walking alone does not raise it
        {
          float wantedBoost = std::clamp((vrLength(g_hands[h].velSmooth) - 1.0f) / 1.5f, 0.0f, 1.5f);
          float ease = wantedBoost > g_hands[h].boost ? 0.05f : 0.4f;
          g_hands[h].boost += (wantedBoost - g_hands[h].boost) * (1.0f - std::exp(-dt / ease));
        }

        g_hands[h].velWas = own;
        g_hands[h].hasVel = true;
      } else {
        g_hands[h].hasVel = false;
        g_handStep[h] = VrVector3 { };
      }

      speed[h] = vrLength(velocity[h]);
    }

    // 05/11: the hand that holds him (a stagger, with no hand, is not capped)
    g_holdHandSpeed = g_hands[0].held || g_hands[1].held
      ? std::max(g_hands[0].held ? speed[0] : 0.0f, g_hands[1].held ? speed[1] : 0.0f) : g_stagger.actor ? 1000.0f : 0.0f;

    g_frameDt = dt;
    g_touchClock += std::max(dt, 0.0f);

    // 28/10 (user: a dead NPC under the asphalt, the game's: find it): the bodies below the ground near, lifted out
    scanUnderground(self);
    updateLifts(dt);
    // 28/10: blunt blows given to the dead, the impact's moment counted down
    // 10/11: from the game's main loop (ragdollsOnMainLoop); in the frame only with no main loop
    if (ensureLoop()) {
      g_ragdollDt += std::max(dt, 0.0f);
    } else {
      giveBlows(dt);
      calmDeath(dt);
      // 04/11: how those who die near go down
      updateDeathReactions(self, dt);
    }
    g_impactFor = std::max(g_impactFor - dt, 0.0f);

    // 28/10 (user: a stab at the neck killed him before the head came off): a blade blow that killed him cuts off
    // the part it struck
    for (KillCut& k : g_killCuts) {
      if (!k.actor)
        continue;

      if (vrNpcTouchIsDead(k.actor)) {
        KillCut cut = k;
        k = KillCut();
        vrNpcTouchSever(cut.actor, cut.limb, cut.at);
      } else if ((k.left -= dt) <= 0.0f) {
        k = KillCut();
      }
    }

    for (float& s : g_cutSearch) {
      if (s > 0.0f && (s -= dt) <= 0.0f)
        findCutNode();
    }

    // 28/10: the body parts given back after a cut
    if (g_savedPartCount && (g_partsBackIn -= dt) <= 0.0f)
      partsBack();

    for (float& in : g_probeIn) {
      if (in > 0.0f && (in -= dt) <= 0.0f)
        probeCut();
    }

    for (Touched& t : g_touched) {
      t.unseen   += dt;
      t.shoveWait = std::max(t.shoveWait - dt, 0.0f);
      t.rest      = std::max(t.rest - dt, 0.0f);
    }

    // 22/11: the ones held shown still as they were taken (d3d9.vrNpcHeldFreeze), before anything reads their bones
    updateHeldStill(dt);

    auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
    auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
    bool heldSeen[2] = { };

    for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end; i++) {
      uintptr_t actor = actors[i];

      // 10/11 (co-op): another player's character is his to move, not our hands'
      if (!actor || actor == self || vrNetIsPlayerCharacter(actor))
        continue;

      // 03/12 i (the 3e0f log: on the saddle horse the grips on the reins 'took an actor by the chest' = the horse itself, 'held still (his
      // speed was 100)', twice for 2 s; and 0.2 s after getting off 'the right hand takes an actor by the belly' = the horse again: the hand
      // stayed on it, behind): a New Vegas Drivables ride (the horse ridden, or left less than 3 s ago) is never touched (vr_drivables.cpp)
      if (vrDrivablesNoTouch(actor))
        continue;

      if (!(slot<IsActorFn>(actor, VrGame::RefIsActorSlot)(actor, nullptr) & 0xFF))
        continue;

      VrVector3 location = read<VrVector3>(actor, VrGame::RefLocation);
      bool held = g_hands[0].held == actor || g_hands[1].held == actor || g_lodged.actor == actor;
      bool inReach = held;

      for (uint32_t h = 0; h < 2; h++) {
        if (hands[h].tracked) {
          VrVector3 d = hands[h].palm - location;
          d.z = std::max(std::fabs(d.z - 1.0f * u) - 1.0f * u, 0.0f);
          inReach |= vrLength(d) < Near * u;
        }
      }

      if (!inReach)
        continue;

      Touched* resting = touchedFor(actor, false);

      if (resting && resting->rest > 0.0f)
        continue;

      Bones bones;

      // 28/10 (user: stabbing the creatures where I aim): their parts from their own skeleton, for the blade
      if (!findBones(actor, bones)) {
        addCreatureCapsules(actor);
        continue;
      }

      float headHeight = (position(bones.node[Head]).z - location.z) / u;

      if (headHeight > HeadHighest)
        continue;

      logActor(actor, headHeight);

      if (g_reachCount < MaxTouched)
        g_reach[g_reachCount++] = actor;


      // 27/10: lying or dead, his bones are the game's ragdoll: only read, for the hands and the blade
      bool dead = slot<IsDeadFn>(actor, VrGame::ActorIsDeadSlot)(actor, nullptr, 0) & 0xFF;

      // 28/10 (user: holding him when he dies, go on holding him): the grip handed to the physics grab (his ragdoll)
      for (uint32_t h = 0; dead && h < 2; h++) {
        if (g_hands[h].held == actor) {
          g_cutOffer[h] = false;
          keepHolding(h, actor, g_hands[h].part);
          letGo(g_hands[h], h, "dead");
        }
      }

      if (headHeight < (held ? HeadLowestHeld : HeadLowest) || dead || knockStage(actor)) {
        for (uint32_t p = 0; p < PartCount && g_capsuleCount < MaxCapsules; p++) {
          if (!hasPart(bones, p))
            continue;

          Capsule& c = g_capsules[g_capsuleCount++];
          segment(bones, p, c.a, c.b);
          c.radius = Parts[p].radius * u;
          c.actor  = actor;
          c.part   = p;
          c.bone   = bones.node[Parts[p].from];
        }

        continue;
      }

      // Where each hand touches, on the game's pose
      VrVector3 want[BoneCount] = { };
      bool inside[2] = { };
      float best[2] = { 1e9f, 1e9f };
      // 28/10: per hand, the bone pushed hardest and the way it turns
      Bone kickBone[2] = { NoBone, NoBone };
      VrVector3 kickAxis[2] = { };
      float kickDepth[2] = { };
      uint32_t gripPart[2] = { NoPart, NoPart };
      VrVector3 gripAt[2] = { };

      for (uint32_t p = 0; p < PartCount; p++) {
        if (!hasPart(bones, p))
          continue;

        VrVector3 a, b;
        segment(bones, p, a, b);
        VrVector3 pivot = position(bones.node[Parts[p].pushed]);

        for (uint32_t h = 0; h < 2; h++) {
          if (!hands[h].tracked || g_hands[h].held == actor)
            continue;

          VrSegmentClosest closeBy = vrSegmentClosest(VrSegment { hands[h].palm, hands[h].fingers }, VrSegment { a, b });
          VrVector3 handAt = along(hands[h].palm, hands[h].fingers, closeBy.s);
          VrVector3 q = along(a, b, closeBy.t);
          VrVector3 away = q - handAt;
          float distance = closeBy.distance;
          float radius = (Parts[p].radius + HandRadius) * u;

          // The grip takes the part the hand is most in
          // 28/10 (user: his arms crossed, pull his arm: the chest was taken): the nearest skin; (the log: grips
          // closed 10 to 16 cm off the capsules with the hand on his skin) from the hand shown
          {
            VrVector3 shownPalm = g_bodyValid[h] ? g_body[h] : hands[h].palm;
            VrVector3 shownFingers = shownPalm + (hands[h].fingers - hands[h].palm);
            VrSegmentClosest gripBy = vrSegmentClosest(VrSegment { shownPalm, shownFingers }, VrSegment { a, b });
            VrVector3 gripHand = along(shownPalm, shownFingers, gripBy.s);
            VrVector3 gripQ = along(a, b, gripBy.t);

            if (gripBy.distance < radius + GripSlack * u && gripBy.distance - radius < best[h]) {
              best[h] = gripBy.distance - radius;
              gripPart[h] = p;
              gripAt[h] = gripQ + unit(gripHand - gripQ) * (Parts[p].radius * u);
            }
          }

          float depth = radius - distance;

          if (depth <= 0.0f)
            continue;

          inside[h] = true;

          // Away from the hand (or along its motion when the hand is at the bone's middle)
          VrVector3 way = distance > 1e-3f ? away * (1.0f / distance) : unit(velocity[h]);

          if (vrLength(way) < 0.5f)
            continue;

          VrVector3 lever = q - pivot;
          float leverLength = std::max(vrLength(lever), 0.05f * u);
          VrVector3 axis = cross(lever, way);
          float axisLength = vrLength(axis);

          if (axisLength < 1e-4f)
            continue;

          Bone pushed = Parts[p].pushed;

          if (depth > kickDepth[h]) {
            kickDepth[h] = depth;
            kickBone[h]  = pushed;
            kickAxis[h]  = axis * (1.0f / axisLength);
          }

          // 28/10 (user: too strong, they twist): half the push, at most a third of the bone's turn
          float angle = std::min(depth / leverLength * YieldGain, MaxTurn[pushed] * YieldShare);
          want[pushed] = want[pushed] + axis * (angle / axisLength);
        }
      }

      // 28/10: a broken arm stays bent the wrong way
      // 02/11 (user: twisted, left and come back to, his arm turns back the way it was left; Hard Bullet: a broken
      // bone's joint goes loose, the limb limp): no longer bent and held the wrong way each frame (bendBroken), its
      // muscles let go instead (the relaxing below)
      (void) &bendBroken;

      // 28/10: a grip closed near him that takes no part, logged once a press, with how near the nearest part was
      for (uint32_t h = 0; h < 2; h++) {
        static uint32_t missLogs = 0;

        if (hands[h].grip && !g_hands[h].held && !g_hands[h].pressLogged && gripPart[h] == NoPart
         && g_hands[h].gripFor < 0.2f && missLogs < 100) {
          float nearest = 1e9f;
          const char* nearestName = "";

          for (uint32_t p = 0; p < PartCount; p++) {
            if (!hasPart(bones, p))
              continue;

            VrVector3 a, b;
            segment(bones, p, a, b);
            VrSegmentClosest c = vrSegmentClosest(VrSegment { hands[h].palm, hands[h].fingers }, VrSegment { a, b });
            float out = c.distance / u - Parts[p].radius;

            if (out < nearest) {
              nearest = out;
              nearestName = Parts[p].name;
            }
          }

          if (nearest < 0.5f) {
            g_hands[h].pressLogged = true;
            missLogs++;
            Logger::info(str::format("VR: NPC touch: the ", h ? "right" : "left", " grip closed ", int(nearest * 100.0f),
              " cm from his ", nearestName, ", nothing taken", hands[h].holding ? " (that hand holds an object)" : ""));
          }
        }
      }

      Touched* t = touchedFor(actor, inside[0] || inside[1] || gripPart[0] != NoPart || gripPart[1] != NoPart || held
        || kicked(actor));

      if (!t)
        continue;

      // 28/10: the melee blows at him
      // 07/11 (user: MODWVR's touch): its swing kicks the bones (vr_npc_jiggle.cpp); he is never turned nor moved
      // 09/11 (user: holding him, hitting him does nothing much): MODWVR's swing leaves one held alone, so the blows on
      // him are given here
      if (!g_modwvrTouch || held)
        giveKicks(actor, bones, *t);

      // 02/11 (the same): out of reach a while, the turns and swings kept from then are dropped (they were laid on
      // him again as the player came back)
      if (t->unseen > 0.25f) {
        for (uint32_t b = 0; b < BoneCount; b++) {
          t->turn[b] = VrVector3 { };
          t->spin[b] = VrVector3 { };
        }

        t->hasWrungFrom = false;
      }

      t->unseen = 0.0f;
      // 27/10 (user: no shoving the NPCs, he does not want it): a fast hand only goes into him (a blow)
      bool shoven = false;

      for (uint32_t h = 0; h < 2; h++) {

        // 28/10 (user: slap his face and he moves): a hand coming in fast kicks the part it hits away
        // 31/10: nor the hold editor's other hand
        if ((!g_modwvrTouch || held) && inside[h] && !t->inside[h] && slapSpeed[h] > SlapSpeed && kickBone[h] != NoBone && g_hands[h].held != actor
         && !(g_holdEdit && g_hands[1 - h].held == actor)) {
          // 10/11 (user: touching his head, it shakes, frames late; the log: 2.6 m/s already gave the most, 14 degrees on his
          // neck, every brush a jolt the spring swung back and forth): the turn grows with the speed past the slap's, the
          // most only at SlapFull
          // (10/11: back as in 1.0, at the user's word: the speed scaling and the hard slap's stagger off)
          constexpr bool SlapAfterV10 = false;
          constexpr float SlapFull = 6.0f;
          float hard = SlapAfterV10 ? std::clamp((slapSpeed[h] - SlapSpeed) / (SlapFull - SlapSpeed), 0.0f, 1.0f) : 1.0f;
          float kick = std::min({ SlapGain * slapSpeed[h], MaxTurn[kickBone[h]] * SlapShare, SlapMost }) * hard;
          t->kick[kickBone[h]] = t->kick[kickBone[h]] + kickAxis[h] * kick;
          muscleHit(*t, kickBone[h], kick);
          traceStart(actor, "a slap");

          // 10/11 (user: hitting with the hand does nothing): a hard slap (past 5 m/s) plays his hit clip and staggers him a
          // little, as a fist's blow does (not the one this hand holds)
          if (SlapAfterV10 && slapSpeed[h] >= 5.0f && vrLength(velocity[h]) > 1e-3f)
            vrNpcTouchStagger(actor, unit(velocity[h]), std::clamp((slapSpeed[h] - 5.0f) * 0.03f + 0.06f, 0.06f, 0.18f), hands[h].palm);

          if (g_logs++ < 60)
            Logger::info(str::format("VR: NPC touch: a blow at ", slapSpeed[h], " m/s kicks the ", BoneNames[kickBone[h]], " by ", int(kick * 57.3f), " degrees"));
        }

        // The grip closed on a part: it is held there
        // 28/10 (the recording: the second hand closed on its way never took him): within GripReach of closing
        bool closing = hands[h].grip && (!g_hands[h].gripWas || g_hands[h].gripFor < GripReach);

        if (closing && !g_hands[h].held && !hands[h].holding && gripPart[h] != NoPart && !(g_holdEdit && g_hands[1 - h].held)) {
          uintptr_t bone = bones.node[Parts[gripPart[h]].from];

          // 30/10 (user, prints: the hand on the head not right, Blade & Sorcery's lies on it): the point taken on his
          // real skin (the measured shapes, not the capsule), the controller's middle a palm's thickness out of it
          // (it is the middle of the hand: the palm lies on the skin)
          constexpr float PalmThickness = 0.025f;

          // 02/11 (the log: taken from the side, the palm "faced AWAY from his skin", turned 80 of 110 to 132 degrees):
          // an arm or a leg is taken on the side the palm faces (Hard Bullet: the hand around the limb as the
          // controller is turned), not the side nearest the hand's middle
          if (gripPart[h] >= FirstLimbPart && vrLength(hands[h].palmNormal) > 0.5f) {
            VrVector3 a, b;
            segment(bones, gripPart[h], a, b);
            VrVector3 axisAt = closest(a, b, gripAt[h]);
            VrVector3 length = b - a;
            VrVector3 into = unit(hands[h].palmNormal);

            if (vrLength(length) > 1e-3f) {
              length = unit(length);
              VrVector3 side = into * -1.0f - length * vrDot(into * -1.0f, length);

              if (vrLength(side) > 0.3f) {
                VrVector3 before = gripAt[h];
                gripAt[h] = axisAt + unit(side) * (Parts[gripPart[h]].radius * u);

                static uint32_t sideLogs = 0;

                if (vrDot(unit(before - axisAt), unit(side)) < 0.5f && sideLogs++ < 40)
                  Logger::info(str::format("VR: NPC touch: his ", Parts[gripPart[h]].name, " taken on the side the palm faces (",
                    int(std::acos(std::clamp(vrDot(unit(before - axisAt), unit(side)), -1.0f, 1.0f)) * 57.3f),
                    " degrees around it from the nearest side)"));
              }
            }
          }

          VrVector3 skinAt = gripAt[h];
          VrVector3 out;
          {
            VrVector3 a, b;
            segment(bones, gripPart[h], a, b);
            out = unit(skinAt - closest(a, b, skinAt));
          }

          for (uint32_t i = 0; i < 4 && g_shapesNowCount; i++) {
            float d = skinDistance(skinAt);

            if (!std::isfinite(d) || std::fabs(d) > 0.08f * u)
              break;

            skinAt = skinAt - out * d;
          }

          g_hands[h].held  = actor;
          g_hands[h].part  = gripPart[h];
          g_hands[h].point = vrTranspose(rotation(bone)) * (skinAt + out * (PalmThickness * u) - position(bone));
          held = true;

          // 31/10: the player's own places on this part near where the hand took him, blended (none near: the
          // automatic place)
          loadHoldAdjust();
          g_holdTaken[h]  = g_hands[h].point;
          g_holdSample[h] = -1;
          applyHoldBlend(h, Parts[gripPart[h]].name);

          // 31/10 (user: some places taken twist his parts; the map: places dragged 25 to 45 cm out of him, in the
          // air, his spine and neck turned to bring them to the hand): the place laid back on his skin, a palm's
          // thickness out, where it is nearest (along the skin's way out)
          if (g_holdShare[h] > 0.0f && g_shapesNowCount) {
            VrVector3 world = position(bone) + rotation(bone) * g_hands[h].point;
            VrVector3 wanted = world;
            const float e = 0.01f * u;

            for (uint32_t i = 0; i < 6; i++) {
              float d = skinDistance(world);
              float off = d - PalmThickness * u;

              if (!std::isfinite(d) || std::fabs(off) < 0.002f * u)
                break;

              VrVector3 n = {
                skinDistance(world + VrVector3 { e, 0.0f, 0.0f }) - skinDistance(world - VrVector3 { e, 0.0f, 0.0f }),
                skinDistance(world + VrVector3 { 0.0f, e, 0.0f }) - skinDistance(world - VrVector3 { 0.0f, e, 0.0f }),
                skinDistance(world + VrVector3 { 0.0f, 0.0f, e }) - skinDistance(world - VrVector3 { 0.0f, 0.0f, e }) };

              if (vrLength(n) < 1e-4f)
                break;

              world = world - unit(n) * off;
            }

            float laid = vrLength(world - wanted);

            if (std::isfinite(laid) && laid < 0.6f * u) {
              g_hands[h].point = vrTranspose(rotation(bone)) * (world - position(bone));

              static uint32_t laidLogs = 0;

              if (laid > 0.02f * u && laidLogs++ < 60)
                Logger::info(str::format("VR: NPC touch: the hand's place on his ", Parts[gripPart[h]].name, " laid back ",
                  laid / u * 100.0f, " cm onto his skin"));
            }
          }

          if (g_holdShare[h] > 0.0f) {
            static uint32_t blendLogs = 0;

            if (blendLogs++ < 100) {
              HoldBlend b = blendHold(Parts[gripPart[h]].name, g_holdTaken[h]);
              Logger::info(str::format("VR: NPC touch: the hand's place on his ", Parts[gripPart[h]].name, " from ", b.count,
                " adjusted (the nearest ", b.nearest * 100.0f, " cm off, ", int(b.share * 100.0f), "% of them), moved ",
                vrLength(b.offset) / u * 100.0f, " cm"));
            }
          }

          // 30/10: the side he was taken from, kept (from behind he stays with his back to the player)
          if (uintptr_t self = player()) {
            VrVector3 me = read<VrVector3>(self, VrGame::RefLocation), him = read<VrVector3>(actor, VrGame::RefLocation);
            g_hands[h].faceOff = std::remainder(read<float>(actor, VrGame::RefHeading)
              - std::atan2(me.x - him.x, me.y - him.y), 6.2831853f);
          }

          // 28/10 (the recording: it jumped 9 cm when taken): shown from where the touching hand was
          if (g_bodyValid[h]) {
            g_hands[h].shown    = clampLength(g_body[h] - hands[h].palm, HeldHandMost * u);
            g_hands[h].hasShown = true;
            g_hands[h].steadyHas = false;
          }

          // 28/10: on their own count (the shared one ran out early: the second hand's takes were not seen)
          static uint32_t takeLogs = 0;

          traceStart(actor, "a hold");

          if (takeLogs++ < 300)
            Logger::info(str::format("VR: NPC touch: the ", h ? "right" : "left", " hand takes an actor by the ", Parts[gripPart[h]].name,
              std::fabs(g_hands[h].faceOff) > 2.1f ? " from behind" : std::fabs(g_hands[h].faceOff) < 1.0f ? " from the front" : " from the side"));

          // 02/11: probeLiveBodies(actor) no longer called (it crashed the game reading 0xAA2A0000 on the second NPC;
          // what it measured: each bone's bhk body holds its ragdoll joints at +0x14, ragdoll and hinge constraints)
        }

        t->inside[h] = inside[h];
      }

      // Shoven: his body is the game's (on the ground) for a while
      if (shoven) {
        for (uint32_t h = 0; h < 2; h++)
          if (g_hands[h].held == actor)
            letGo(g_hands[h], h, "shoven");

        if (g_lodged.actor == actor)
          freeBlade("he is shoven");

        *t = Touched();
        t->actor = actor;
        t->rest  = ShovenRest;
        continue;
      }

      // 28/10 (user: pull and lift his hand, slap his face, the knife: physics without trembling): the parts held (by
      // a hand or a blade) are solved afresh each frame from the game's pose below, never added up; the others follow
      // a push and spring back
      bool chained[BoneCount] = { };
      uint32_t holderPart[3]   = { NoPart, NoPart, NoPart };   // the left hand, the right hand, the blade
      VrVector3 holderPoint[3] = { };
      VrVector3 holderTarget[3] = { };
      // 22/11: the controllers' palms (the targets may be kept out of the player's eyes and body)
      VrVector3 holderPalm[3] = { };
      float holderWeight[3]    = { };

      for (uint32_t h = 0; h < 2; h++) {
        Hand& hand = g_hands[h];

        if (hand.held != actor)
          continue;

        heldSeen[h] = true;

        if (!hands[h].tracked || !hands[h].grip)
          continue;

        hand.weight = std::min(hand.weight + dt / HeldBlendIn, 1.0f);
        hand.heldFor += dt;
        holderPart[h]   = hand.part;
        holderPoint[h]  = hand.point;
        // 22/11 (user: pulled, he must not come into my camera): the place held goes no nearer the eyes and the body
        holderTarget[h] = keepFromBody(actor, hands[h].palm, hand.part < PartCount ? Parts[hand.part].radius : 0.1f);
        holderPalm[h]   = hands[h].palm;
        holderWeight[h] = hand.weight;
      }

      if (g_lodged.actor == actor && g_lodged.part < PartCount) {
        float pullLength = vrLength(g_lodgedPull);
        float slack = StabDragSlack * u;
        holderPart[2]   = g_lodged.part;
        holderPoint[2]  = g_lodged.entry;
        // 03/11 (user: the claw stuck in him, he must stay on it): a claw's wound follows the nails whole (the knife's
        // a share)
        float drag = vrMeleeWeaponIsClaw() ? 1.0f : StabBodyDrag;
        holderTarget[2] = pullLength > slack ? g_lodgedPull * ((pullLength - slack) / pullLength * drag) : VrVector3 { };
        holderWeight[2] = 1.0f;
      }

      for (uint32_t k = 0; k < 3; k++) {
        if (holderPart[k] == NoPart)
          continue;

        for (Bone b : Parts[holderPart[k]].chain)
          if (b != NoBone)
            chained[b] = true;
      }

      // 30/10 (user: as Blade & Sorcery: a blow's bone swings and settles, a little past its rest and back, as flesh
      // on its joint): each free bone a damped spring about where the hands push it, a blow given as its swing's
      // speed (its turn's peak about the blow's angle)
      constexpr float SpringRate = 14.0f;   // radians a second (2.2 Hz)
      // 31/10 (user, prints: his arms swung back as he came near, twisted): settles past its rest by 9% (was 0.35:
      // 31%, an arm let go from a hold swung a third of the way past it, backwards)
      constexpr float SpringDamp = 0.6f;
      bool turning = false;

      // 02/11 (user, Hard Bullet: each part with its muscles): PuppetMaster's muscles. The parts held relaxed
      // (GrabPuppetMuscleRelaxer), those next to them half; the rest coming back at MuscleRegain a second
      {
        musclesReady(*t);
        float relax[BoneCount];

        for (float& r : relax)
          r = 1.0f;

        for (uint32_t k = 0; k < 3; k++) {
          if (holderPart[k] == NoPart)
            continue;

          const Part& hp = Parts[holderPart[k]];

          for (Bone c : hp.chain)
            if (c != NoBone)
              relax[c] = std::min(relax[c], MuscleHeld);

          relax[hp.from] = std::min(relax[hp.from], MuscleHeld);

          bool leftArm  = hp.from == LUpperArm || hp.from == LForearm || hp.from == LHand;
          bool rightArm = hp.from == RUpperArm || hp.from == RForearm || hp.from == RHand;

          if (leftArm || rightArm) {
            relax[leftArm ? LClavicle : RClavicle] = std::min(relax[leftArm ? LClavicle : RClavicle], MuscleNearHeld);
            relax[Spine2] = std::min(relax[Spine2], MuscleNearHeld);
          } else if (holderPart[k] < FirstLimbPart) {
            // 02/11 (user, Hard Bullet: take him by the shoulder and that arm goes limp): his chest or neck held near a
            // shoulder (its joint within ShoulderNear), that arm's muscles let go: it hangs and swings
            constexpr float ShoulderNear = 0.16f;   // m
            uintptr_t partBone = bones.node[hp.from];

            if (partBone && k < 2) {
              VrVector3 at = position(partBone) + rotation(partBone) * holderPoint[k];

              for (uint32_t side = 0; side < 2; side++) {
                Bone upper = side ? RUpperArm : LUpperArm;

                if (!bones.node[upper] || vrLength(position(bones.node[upper]) - at) > ShoulderNear * VrGameUnitsPerMetre)
                  continue;

                for (Bone b : { upper, side ? RForearm : LForearm, side ? RHand : LHand })
                  relax[b] = std::min(relax[b], 0.12f);

                relax[side ? RClavicle : LClavicle] = std::min(relax[side ? RClavicle : LClavicle], 0.3f);

                static uint32_t limpLogs = 0;

                if (limpLogs++ < 20 && t->muscle[upper] > 0.5f)
                  Logger::info(str::format("VR: NPC touch: held by his ", side ? "right" : "left", " shoulder, that arm goes limp"));
              }
            }


            relax[Spine1] = std::min(relax[Spine1], MuscleNearHeld);
            relax[Spine2] = std::min(relax[Spine2], MuscleNearHeld);
          } else {
            relax[Spine] = std::min(relax[Spine], MuscleNearHeld);
          }
        }

        // 02/11: a broken arm limp for good (Hard Bullet's broken bone: its joint loose)
        for (uint32_t side = 0; side < 2; side++)
          if (isBroken(actor, side == 0))
            for (Bone b : { side ? RUpperArm : LUpperArm, side ? RForearm : LForearm, side ? RHand : LHand })
              relax[b] = std::min(relax[b], 0.08f);

        // Both hands on him (Hard Bullet's pair grab): his trunk, neck and shoulders loosened too
        if (holderPart[0] != NoPart && holderPart[1] != NoPart)
          for (Bone b : { Spine, Spine1, Spine2, Neck, LClavicle, RClavicle })
            relax[b] = std::min(relax[b], 0.35f);

        for (uint32_t b = 0; b < BoneCount; b++) {
          float& m = t->muscle[b];

          if (m > relax[b])
            m += (relax[b] - m) * (1.0f - std::exp(-dt / 0.15f));
          else
            m = std::min(relax[b], m + MuscleRegain * dt);
        }

        // A weak arm droops: its bones turned down towards the ground, more the weaker (not while held)
        const Bone child[BoneCount] = {
          NoBone, NoBone, NoBone, NoBone, NoBone, NoBone, NoBone,
          LForearm, LHand, NoBone, RForearm, RHand, NoBone,
          NoBone, NoBone, NoBone, NoBone, NoBone, NoBone };
        static_assert(sizeof(child) / sizeof(child[0]) == BoneCount, "one per bone");

        for (uint32_t b = 0; b < BoneCount; b++) {
          float m = t->muscle[b];

          if (chained[b] || child[b] == NoBone || m >= 0.8f || !bones.node[b] || !bones.node[child[b]])
            continue;

          VrVector3 length = position(bones.node[child[b]]) - position(bones.node[b]);
          VrVector3 droop = turnBetween(length, VrVector3 { 0.0f, 0.0f, -vrLength(length) });
          // 02/11: limp (a muscle near nothing) it hangs almost straight down
          want[b] = want[b] + clampTurn(droop * ((0.8f - m) / 0.8f * 0.9f), MaxTurn[b] * 0.7f);
        }

        // Shaken by a hand holding him: his head, neck, chest and free arms lag behind the hand's acceleration, the
        // weaker the more (Hard Bullet's ragdoll swinging on its joints)
        for (uint32_t k = 0; k < 2; k++) {
          // 04/11: a real shake only (10 m/s2 of the smoothed speed)
          if (holderPart[k] == NoPart || vrLength(shake[k]) < 10.0f)
            continue;

          VrVector3 lag = cross(VrVector3 { 0.0f, 0.0f, 1.0f }, shake[k] * -1.0f);
          static constexpr struct { Bone bone; float gain; } Shaken[] = {
            { Head, 0.045f }, { Neck, 0.025f }, { Spine2, 0.012f },
            { LUpperArm, 0.035f }, { RUpperArm, 0.035f }, { LForearm, 0.03f }, { RForearm, 0.03f } };

          for (const auto& sh : Shaken) {
            if (chained[sh.bone] || !bones.node[sh.bone])
              continue;

            t->spin[sh.bone] = clampLength(t->spin[sh.bone] + lag * (sh.gain * (1.3f - t->muscle[sh.bone]) * dt * 20.0f), 6.0f);
          }
        }

        if (!t->muscleLogged && (holderPart[0] != NoPart || holderPart[1] != NoPart)) {
          t->muscleLogged = true;
          Logger::info(str::format("VR: NPC touch: muscles (1 firm): head ", t->muscle[Head], ", chest ", t->muscle[Spine2],
            ", left arm ", t->muscle[LUpperArm], " / ", t->muscle[LForearm], ", right arm ", t->muscle[RUpperArm], " / ",
            t->muscle[RForearm], " (held parts relaxed to ", MuscleHeld, ")"));
        }
      }

      for (uint32_t b = 0; b < BoneCount; b++) {
        VrVector3& turn = t->turn[b];
        // 02/11: the spring as strong as its muscle (a weak one swings further and comes back slowly)
        float muscle = t->muscle[b];
        float rate = SpringRate * (0.3f + 0.7f * muscle);

        if (!chained[b]) {
          if (vrLength(t->kick[b]) > 1e-3f) {
            t->spin[b] = t->spin[b] + t->kick[b] * (rate / 0.75f) * (1.0f + 0.6f * (1.0f - muscle));
            t->kick[b] = VrVector3 { };
          }

          uint32_t steps = std::clamp(uint32_t(dt / 0.01f) + 1, 1u, 8u);
          float h = dt / float(steps);

          for (uint32_t s = 0; s < steps; s++) {
            VrVector3 pull = (want[b] - turn) * (rate * rate) - t->spin[b] * (2.0f * SpringDamp * rate);
            t->spin[b] = t->spin[b] + pull * h;
            turn = clampTurn(turn + t->spin[b] * h, MaxTurn[b]);
          }
        } else {
          t->spin[b] = VrVector3 { };
        }

        turning |= vrLength(turn) > 1e-3f || vrLength(t->spin[b]) > 1e-3f;
      }

      // On the game's pose, parents first (the held bones solved after)
      for (uint32_t b = 0; b < BoneCount; b++) {
        if (bones.node[b] && !chained[b])
          turnBone(bones.node[b], t->turn[b]);
      }

      VrVector3 pullMiss = { };
      uint32_t  pullCount = 0;

      // The held parts: where they are held goes to the hand (the blade: after the hand's pull); 28/10 (user: the arm
      // in one hand, the forearm in the other): the nearer the body first, each bone turned by one of them only
      uint32_t holderOrder[3] = { 0, 1, 2 };
      std::sort(holderOrder, holderOrder + 3, [&] (uint32_t x, uint32_t y) { return holderPart[x] < holderPart[y]; });
      bool claimed[BoneCount] = { };
      bool bothDone = false;
      float wrung = 0.0f;
      float missLength[2] = { };

      for (uint32_t o = 0; o < 3; o++) {
        uint32_t k = holderOrder[o];
        if (holderPart[k] == NoPart || !bones.node[Parts[holderPart[k]].from])
          continue;

        const Part& part = Parts[holderPart[k]];
        uintptr_t partBone = bones.node[part.from];
        VrVector3 local = holderPoint[k];
        auto pointNow = [&] { return position(partBone) + rotation(partBone) * local; };
        // 02/11 (user, Hard Bullet: the hold with both hands): both hands on him, a stronger hold, his parts brought
        // further to them
        bool pair = holderPart[0] != NoPart && holderPart[1] != NoPart;
        float reach = (holderPart[k] < FirstLimbPart ? HeldReachBody : HeldReach) * u * (pair ? 1.4f : 1.0f);

        // 03/11 (user: shake him by the hold): a hand shaken fast (past 1 m/s) lets his part follow it up to 2.5
        // times as far, his body swaying with it; slow, as before
        // 04/11: smoothed, against the player (the frame's own speed, his walk in it, pumped it: a tremble)
        if (k < 2)
          reach *= 1.0f + g_hands[k].boost;
        VrVector3 target = k == 2 ? pointNow() + holderTarget[2]
          : pointNow() + clampLength(holderTarget[k] - pointNow(), reach);

        // 28/10 (user: the two-handed hold): both hands on this part: to their middle, turned with the line between
        // them; the second hand only shown on it
        bool both = k < 2 && holderPart[0] == holderPart[1] && holderPart[1 - k] != NoPart;

        if (both && !bothDone) {
          bothDone = true;
          uint32_t j = 1 - k;
          VrVector3 otherLocal = holderPoint[j];
          auto middleNow = [&] { return position(partBone) + rotation(partBone) * ((local + otherLocal) * 0.5f); };
          VrVector3 middleTarget = middleNow() + clampLength((holderTarget[k] + holderTarget[j]) * 0.5f - middleNow(), reach);
          solveHeld(bones, holderPart[k], middleNow, middleTarget, std::min(holderWeight[k], holderWeight[j]), *t, claimed);

          // 28/10 (user: forward and back, the head should move better, it stays stiff): the hands' frame, the line
          // between them and the way their fingers point (a nod turns about the line), from once both hold him
          float weight = std::min(holderWeight[k], holderWeight[j]);
          VrVector3 line = holderTarget[j] - holderTarget[k];
          VrVector3 ahead = (hands[k].fingers - hands[k].palm) + (hands[j].fingers - hands[j].palm);
          float lineLength = vrLength(line);

          if (lineLength > 1e-3f) {
            VrVector3 x = line * (1.0f / lineLength);
            VrVector3 y = ahead - x * vrDot(ahead, x);

            if (vrLength(y) > 1e-3f) {
              y = unit(y);
              const VrVector3 frame[3] = { x, y, cross(x, y) };

              if (!t->hasWrungFrom && weight >= 0.99f) {
                for (uint32_t i = 0; i < 3; i++)
                  t->wrungAxes[i] = vrTranspose(rotation(partBone)) * frame[i];

                t->hasWrungFrom = true;
              }

              // The turn from where the hands' frame was on his head to where it is (a rotation vector)
              auto turnLeft = [&] {
                VrVector3 spin = { };
                float trace = 0.0f;

                for (uint32_t i = 0; i < 3; i++) {
                  VrVector3 now = rotation(partBone) * t->wrungAxes[i];
                  spin  = spin + cross(now, frame[i]);
                  trace = trace + vrDot(now, frame[i]);
                }

                float sine = vrLength(spin) * 0.5f;
                float angle = std::atan2(sine, std::clamp((trace - 1.0f) * 0.5f, -1.0f, 1.0f));
                return sine > 1e-5f ? spin * (0.5f * angle / sine) : VrVector3 { };
              };

              if (t->hasWrungFrom) {
                bool head = holderPart[k] == partNamed("head");
                uintptr_t neck = head ? bones.node[Neck] : 0;

                // Through his neck first, then his head (or the part alone)
                if (neck)
                  turnBone(neck, clampTurn(turnLeft() * 0.55f, NeckFollow) * weight);

                turnBone(partBone, clampTurn(turnLeft(), head ? HeadFollow : MaxTurn[part.from] * 0.6f) * weight);

                // Past what his head turned with them
                wrung = vrLength(turnLeft());
              }
            }
          }
        } else if (!both) {
          solveHeld(bones, holderPart[k], pointNow, target, holderWeight[k], *t, claimed);
        }

        turning = true;

        // 03/11 (user: the claw stuck in him, he must stay on it): what his part could not follow of the nails pulls
        // him as a hand holding him does
        if (k == 2 && vrMeleeWeaponIsClaw()) {
          pullMiss = pullMiss + (target - pointNow());
          pullCount++;
        }

        if (k == 2)
          continue;

        // The hand shown on the point it took (smoothed), let go far from it
        Hand& hand = g_hands[k];
        VrVector3 miss = holderTarget[k] - pointNow();
        pullMiss  = pullMiss + miss;
        pullCount++;
        // 22/11: the hand drawn, let go and breaking an arm by the controller itself (as before when nothing is kept out)
        miss = holderPalm[k] - pointNow();
        missLength[k] = vrLength(miss) / u;

        // 31/10 (user: holding him, killing him with the other hand in the slow motion, he left the hand): never
        // while V.A.T.S. or the kill camera moves the camera
        bool vatsCamera = VrGameMemory::readable(VrGame::VatsCameraState, 4)
          && *reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState) != 0;

        if (vrLength(miss) > LetGo * u && !vatsCamera) {
          Logger::info(str::format("VR: NPC touch: the hand ", vrLength(miss) / u, " m off the part held, pulled at ",
            vrLength(t->pull), " m/s"));
          letGo(hand, k, "too far");
          continue;
        }

        // 28/10 (user: held, he pulls back and stretches my hand): the hand shown at most this far off the real one
        VrVector3 wanted = clampLength(miss * -1.0f, HeldHandMost * u);
        // 28/10 (the recording: it jumped 15 cm when taken): eased in, from where the touching hand was
        VrVector3 was = hand.hasShown ? hand.shown : VrVector3 { };
        // 02/11 (user: holding him the hand must stay on his skin, on his bone, never through him): eased in when
        // taken, then glued to the part (its lag let it sink into him as he moved)
        float ease = hand.heldFor > 0.3f ? 0.02f : HeldHandEase;
        hand.shown = was + (wanted - was) * (1.0f - std::exp(-dt / ease));
        hand.hasShown = true;

        // ... and its palm never inside his skin: pushed out along the skin's way out to lie on it
        VrVector3 pushed = { };

        if (g_shapesNowCount) {
          constexpr float PalmOnSkin = 0.02f;   // m, the palm's middle off the skin
          const float e = 0.01f * u;
          VrVector3 at = hands[k].palm + hand.shown;
          float pushedOut = 0.0f;
          pushed = VrVector3 { };

          // 03/11 (user: the hand holding him must not go through his limbs): the knuckles too (half way out to the
          // fingers' tips), whichever of his parts they are in
          {
            VrVector3 knuckles = at + (hands[k].fingers - hands[k].palm) * 0.5f;

            for (uint32_t i = 0; i < 3; i++) {
              float d = skinDistance(knuckles);

              if (!std::isfinite(d) || d >= 0.0f)
                break;

              VrVector3 n = {
                skinDistance(knuckles + VrVector3 { e, 0.0f, 0.0f }) - skinDistance(knuckles - VrVector3 { e, 0.0f, 0.0f }),
                skinDistance(knuckles + VrVector3 { 0.0f, e, 0.0f }) - skinDistance(knuckles - VrVector3 { 0.0f, e, 0.0f }),
                skinDistance(knuckles + VrVector3 { 0.0f, 0.0f, e }) - skinDistance(knuckles - VrVector3 { 0.0f, 0.0f, e }) };

              if (vrLength(n) < 1e-4f)
                break;

              VrVector3 out = unit(n) * -d;
              pushed = pushed + out;
              knuckles = knuckles + out;
              at = at + out;
              pushedOut += vrLength(out);
            }
          }

          for (uint32_t i = 0; i < 3; i++) {
            float d = skinDistance(at);

            if (!std::isfinite(d) || d >= PalmOnSkin * u)
              break;

            VrVector3 n = {
              skinDistance(at + VrVector3 { e, 0.0f, 0.0f }) - skinDistance(at - VrVector3 { e, 0.0f, 0.0f }),
              skinDistance(at + VrVector3 { 0.0f, e, 0.0f }) - skinDistance(at - VrVector3 { 0.0f, e, 0.0f }),
              skinDistance(at + VrVector3 { 0.0f, 0.0f, e }) - skinDistance(at - VrVector3 { 0.0f, 0.0f, e }) };

            if (vrLength(n) < 1e-4f)
              break;

            VrVector3 out = unit(n) * (PalmOnSkin * u - d);
            pushed = pushed + out;
            at = at + out;
            pushedOut += vrLength(out);
          }

          static uint32_t outLogs = 0;

          if (pushedOut > 0.01f * u && outLogs++ < 30)
            Logger::info(str::format("VR: NPC touch: the ", k ? "right" : "left", " hand holding him kept out of his skin (",
              pushedOut / u * 100.0f, " cm)"));
        }
        hand.pushShown = hand.pushShown + (pushed - hand.pushShown) * (1.0f - std::exp(-dt / 0.04f));
        result.moved[k] = true;
        result.shift[k] = hand.shown + hand.pushShown;

        // 04/11: how steady he is held, measured
        {
          VrVector3 placeOnHim = pointNow() - read<VrVector3>(actor, VrGame::RefLocation);

          if (hand.steadyHas) {
            hand.steadyShown = std::max(hand.steadyShown, vrLength(result.shift[k] - hand.steadyShownWas));
            hand.steadyPoint = std::max(hand.steadyPoint, vrLength(placeOnHim - hand.steadyPointWas));
          }

          hand.steadyShake = std::max(hand.steadyShake, vrLength(shake[k]));
          hand.steadyShownWas = result.shift[k];
          hand.steadyPointWas = placeOnHim;
          hand.steadyHas = true;

          if ((hand.steadyFor += dt) >= 1.0f) {
            static uint32_t steadyLogs = 0;

            if (steadyLogs++ < 60)
              Logger::info(str::format("VR: NPC touch: held steady? largest jumps a frame over 1 s: the hand shown ",
                hand.steadyShown / u * 100.0f, " cm, the place held on him ", hand.steadyPoint / u * 100.0f,
                " cm; its acceleration at most ", hand.steadyShake, " m/s2; the miss ", vrLength(miss) / u * 100.0f, " cm"));

            hand.steadyFor = hand.steadyShown = hand.steadyPoint = hand.steadyShake = 0.0f;
          }
        }

        // 30/10 (user: holding him, the hand must sit on his face right; Blade & Sorcery lays the hand on the part it
        // grapples): the palm turned flat onto his skin where it holds, eased in (0.12 s), at most 60 degrees off the
        // controller
        if (vrLength(hands[k].palmNormal) > 0.5f) {
          constexpr float PalmMost = 1.4f, PalmEase = 0.12f;   // 30/10: 80 degrees (was 60)
          VrVector3 at = hands[k].palm + hand.shown + hand.pushShown;
          const float e = 0.01f * u;
          VrVector3 n = {
            skinDistance(at + VrVector3 { e, 0.0f, 0.0f }) - skinDistance(at - VrVector3 { e, 0.0f, 0.0f }),
            skinDistance(at + VrVector3 { 0.0f, e, 0.0f }) - skinDistance(at - VrVector3 { 0.0f, e, 0.0f }),
            skinDistance(at + VrVector3 { 0.0f, 0.0f, e }) - skinDistance(at - VrVector3 { 0.0f, 0.0f, e }) };

          if (vrLength(n) > 1e-4f) {
            VrVector3 p = unit(hands[k].palmNormal);
            VrVector3 want = unit(n) * -1.0f;
            float angle = std::acos(std::clamp(vrDot(p, want), -1.0f, 1.0f));
            hand.palmShare += (1.0f - hand.palmShare) * (1.0f - std::exp(-dt / PalmEase));
            float s = angle > 1e-3f ? hand.palmShare * std::min(angle, PalmMost) / angle : 0.0f;
            VrVector3 to = p * (1.0f - s) + want * s;

            // 31/10 (user: some places taken twist the arm, the right forearm like rubber; the log: holding, the
            // hands rolled 90 to 160 degrees from the elbows): the palm's turn about the hand's length (the forearm's
            // roll) at most PalmRollMost, the rest of it left out (the wrist's bend towards his skin kept)
            constexpr float PalmRollMost = 0.52f;   // 30 degrees
            VrVector3 f = hands[k].fingers - hands[k].palm;

            if (vrLength(f) > 1e-3f && vrLength(to) > 1e-3f) {
              f = unit(f);
              VrVector3 pAcross = p - f * vrDot(p, f);
              VrVector3 toAcross = to - f * vrDot(to, f);

              if (vrLength(pAcross) > 1e-3f && vrLength(toAcross) > 1e-3f) {
                pAcross  = unit(pAcross);
                toAcross = unit(toAcross);
                float roll = std::atan2(vrDot(cross(pAcross, toAcross), f), vrDot(pAcross, toAcross));
                float over = roll - std::clamp(roll, -PalmRollMost, PalmRollMost);

                if (over != 0.0f) {
                  // Turned back about the hand's length by what is over (Rodrigues)
                  VrVector3 v = unit(to);
                  float c = std::cos(-over), sn = std::sin(-over);
                  to = v * c + cross(f, v) * sn + f * (vrDot(f, v) * (1.0f - c));
                }
              }
            }

            if (vrLength(to) > 1e-3f) {
              result.turned[k]   = true;
              result.palmFrom[k] = p;
              result.palmTo[k]   = unit(to);
            }

            if (!hand.palmLogged) {
              hand.palmLogged = true;
              Logger::info(str::format("VR: NPC touch: the ", k ? "right" : "left", " palm laid on his ", partName(hand.part),
                ", turned ", int(std::min(angle, PalmMost) * 57.3f), " of ", int(angle * 57.3f), " degrees (it faced ",
                vrDot(p, want) > 0.0f ? "his skin" : "AWAY from his skin", ")"));
            }
          }
        }
      }

      // 28/10 (user: from behind, both hands on his head, wring it: his neck broken)
      static const uint32_t HeadPart = partNamed("head");

      if (holderPart[0] != HeadPart || holderPart[1] != HeadPart)
        t->hasWrungFrom = false;

      if (holderPart[0] == HeadPart && holderPart[1] == HeadPart && wrung > NeckSnap) {
        breakNeck(actor);
        continue;
      }

      // 28/10 (user: take his arm and break it): his upper arm held and the forearm forced, or the forearm yanked
      for (uint32_t side = 0; side < 2; side++) {
        bool left = side == 0;
        uint32_t upperPart = partNamed(left ? "left arm" : "right arm");
        uint32_t forePart  = partNamed(left ? "left forearm" : "right forearm");
        uint32_t handPart  = partNamed(left ? "left hand" : "right hand");

        if (isBroken(actor, left))
          continue;

        for (uint32_t k = 0; k < 2; k++) {
          bool distal = holderPart[k] == forePart || holderPart[k] == handPart;

          if (!distal)
            continue;

          // 02/11 (the log: his arm broken the moment his hand was taken): not before the hold has settled
          if (g_hands[k].heldFor < ArmBreakGrace)
            continue;

          bool forced = holderPart[1 - k] == upperPart && missLength[k] > ArmBreakMiss;
          bool yanked = missLength[k] > ArmYankMiss && speed[k] > ArmYankSpeed;

          if (forced || yanked) {
            breakArm(actor, left);
            break;
          }
        }
      }

      // 28/10 (user: pull him, he follows): what the hands miss of him pulls him; 31/10 (user: one standing still to
      // map the holds on): not while the hold editor's other hand drags the place (user: pulled with the editor on,
      // his head stayed and left the hand: pulled then too)
      bool editDrag = g_holdEdit && (g_holdDragging[0] || g_holdDragging[1]);

      if (pullCount && !editDrag) {
        VrVector3 lead = { };
        uint32_t leads = 0;

        for (uint32_t k = 0; k < 2; k++) {
          if (holderPart[k] != NoPart && g_hands[k].held == actor) {
            lead = lead + g_handStep[k];
            leads++;
          }
        }

        pullActor(actor, *t, pullMiss * (1.0f / float(pullCount)), dt, leads ? lead * (1.0f / float(leads)) : VrVector3 { });
      }
      else
        t->pull = VrVector3 { };

      // 30/10: held by a hand, he keeps the side he was taken from towards the player; (Blade & Sorcery's choke) his
      // head or neck held from behind 2 s, he lets his weapon fall
      for (uint32_t h = 0; h < 2; h++) {
        if (g_hands[h].held != actor)
          continue;

        if (!editDrag)
          turnToHolder(actor, g_hands[h].faceOff, dt);

        static const uint32_t NeckPart = partNamed("neck"), HeadPart2 = partNamed("head");
        bool choke = (g_hands[h].part == NeckPart || g_hands[h].part == HeadPart2) && std::fabs(g_hands[h].faceOff) > 2.1f;
        float before = g_hands[h].chokeFor;
        g_hands[h].chokeFor = choke ? g_hands[h].chokeFor + dt : 0.0f;

        if (before < 2.0f && g_hands[h].chokeFor >= 2.0f) {
          static void* dropScript = nullptr;
          static bool  dropTried  = false;

          if (!dropTried) {
            dropTried  = true;
            dropScript = vrNvseCompile("ref rWho\nref rWhom\nBegin Function { rWho }\nset rWhom to rWho.GetEquippedObject 5\n"
              "if rWhom\nrWho.Drop rWhom 1\nendif\nEnd\n");
          }

          if (dropScript)
            later(actor, dropScript, 0);

          Logger::info("VR: NPC touch: held from behind by the head or neck 2 s: he lets his weapon fall");
        }

        break;
      }

      // 28/10: held, he stays where he is (not while pulled)
      updateRestrained(actor, g_hands[0].held == actor || g_hands[1].held == actor || g_lodged.actor == actor || g_leftBlade.lodged.actor == actor,
        vrLength(t->pull) >= 0.03f);

      // The parts as they are now, for the hands and the blade to stop on
      for (uint32_t p = 0; p < PartCount && g_capsuleCount < MaxCapsules; p++) {
        if (!hasPart(bones, p))
          continue;

        Capsule& c = g_capsules[g_capsuleCount++];
        segment(bones, p, c.a, c.b);
        c.radius = Parts[p].radius * u;
        c.actor  = actor;
        c.part   = p;
        c.bone   = bones.node[Parts[p].from];
      }

      // 22/11: one a hand holds kept out of the player's eyes and body (as shown: still, solved)
      if (g_hands[0].held == actor || g_hands[1].held == actor)
        eyesFromHeld(actor, bones, holderPart, dt);

      if (!turning && !inside[0] && !inside[1] && !held)
        *t = Touched();
    }

    // The blade first (in a wound it places the hand), then the hands stop on them, but holding one or striking fast
    updateBlade(hands[1], dt, result);

    // 19/11 (dual melee): the left hand's second melee weapon, the same blade (its own wound, its own weapon's class); what it does to the left hand put
    // in the left's places of the result
    if (hands[0].armed || g_leftBlade.lodged.actor) {
      VrNpcTouchResult left;
      bool scoped = hands[0].armed && hands[0].form;
      swapBlade();
      g_bladeHand = 0;

      if (scoped)
        vrMeleeLeftScope(static_cast<const uint8_t*>(hands[0].form), hands[0].formType);

      updateBlade(hands[0], dt, left);

      if (scoped)
        vrMeleeLeftScopeEnd();

      g_bladeHand = 1;
      swapBlade();

      result.moved[0]    = left.moved[1];
      result.shift[0]    = left.shift[1];
      result.turned[0]   = left.turned[1];
      result.palmFrom[0] = left.palmFrom[1];
      result.palmTo[0]   = left.palmTo[1];
      result.leftStabbed = left.stabbed;
      result.leftStabFrom[0] = left.stabFrom[0];
      result.leftStabFrom[1] = left.stabFrom[1];
      result.leftStabTo[0]   = left.stabTo[0];
      result.leftStabTo[1]   = left.stabTo[1];
      result.leftSliding = left.sliding;
      result.leftDepth   = left.depth;
    }

    // 28/10: the people's skin near, this frame
    gatherShapes(HandOnSkin * u);

    for (uint32_t h = 0; h < 2; h++) {
      // 28/10: nor the hand holding a melee weapon (it goes in with the blade)
      if (!hands[h].tracked || g_hands[h].held || speed[h] > ShoveSpeed || hands[h].holding
       || (h == 1 && (g_lodged.actor || (hands[h].armed && !vrMeleeWeaponIsClaw())))
       || (h == 0 && (g_leftBlade.lodged.actor || hands[h].armed))) {
        g_lastShiftCount[h] = 0;

        // 28/10 (the recording: it jumped 15 cm when let go): held, the hand's body is where it is shown, to go back
        // to the controller as a body once let go
        // 28/10: a fast hand (a blow) goes through, its body with it
        g_bodyValid[h] = hands[h].tracked;
        g_through[h]   = false;
        g_returning[h] = g_hands[h].held != 0;

        if (g_bodyValid[h] && !g_hands[h].held)
          g_body[h] = hands[h].palm + result.shift[h];

        // 28/10 (the recording: let go, the frame its grip opened it was not shown on him): where it was shown
        if (g_bodyValid[h] && !result.moved[h] && g_hands[h].hasShown) {
          result.moved[h] = true;
          result.shift[h] = g_hands[h].shown;
        }

        if (g_bodyValid[h])
          g_body[h] = hands[h].palm + result.shift[h];

        continue;
      }

      VrVector3 start = result.shift[h];
      VrVector3 shift = { };

      // 28/10 (user: still trembling; the physics hands of BONELAB, Auto Hand, HIGGS): the hand shown is a body of
      // its own going to the controller, pushed out of the skin from where it was
      VrVector3 target    = hands[h].palm + start;
      VrVector3 toFingers = hands[h].fingers - hands[h].palm;

      // 29/10 (user, a print: after fast travel the hands stretched far away, "it must never happen"): the hand's own
      // body crawled from the old place at 4 m/s; a controller this far from it (m: no hand moves that far in a
      // frame, the player was moved) takes it with it at once, its past shifts forgotten
      constexpr float HandJumped = 1.0f;

      if (g_bodyValid[h] && vrLength(target - g_body[h]) > HandJumped * u) {
        g_bodyValid[h]      = false;
        g_lastShiftCount[h] = 0;
        g_smoothShift[h]    = VrVector3 { };
        g_returning[h]      = false;
        Logger::info(str::format("VR: NPC touch: the ", h ? "right" : "left", " hand's body ",
          vrLength(target - g_body[h]) / u, " m from its controller (the player moved): taken to it"));
      }

      // 28/10 (the recording: a frame without his skin started the hand at the controller again): it goes on
      if (!g_bodyValid[h]) {
        g_body[h]      = target;
        g_bodyValid[h] = true;
        g_through[h]   = false;
      } else {
        VrVector3 way = target - g_body[h];

        // 28/10 (the recording: it trembled in his creases): the controller in his skin, followed over HandFollow
        if (inSkin(target, toFingers))
          way = way * std::min(dt / HandFollow, 1.0f);

        float wayLength = vrLength(way);
        float most = (g_returning[h] ? HandReturn : HandFastest) * dt * u;

        if (g_returning[h] && vrLength(target - g_body[h]) < 0.01f * u)
          g_returning[h] = false;

        if (wayLength > most)
          way = way * (most / wayLength), wayLength = most;

        uint32_t steps = std::min(uint32_t(std::ceil(wayLength / (HandStep * u))), 40u);
        VrVector3 body = g_body[h];

        for (uint32_t k = 0; k < std::max(steps, 1u); k++) {
          body = body + way * (1.0f / float(std::max(steps, 1u)));

          if (!g_through[h] && g_shapesNowCount)
            body = outOfSkin(body, toFingers);
        }

        if (vrLength(target - body) > HandFar * u)
          g_through[h] = true;
        else if (g_through[h] && !inSkin(body, toFingers))
          g_through[h] = false;

        g_body[h] = body;
      }

      shift = g_body[h] - target;

      // 28/10 (the recording: one frame alone out of line at his hip's crease): the median of the last three
      {
        VrVector3* last = g_lastShifts[h];
        VrVector3 now = shift;
        auto middle = [] (float a, float b, float c) { return std::max(std::min(a, b), std::min(std::max(a, b), c)); };

        if (g_lastShiftCount[h] >= 2)
          shift = VrVector3 { middle(last[0].x, last[1].x, now.x), middle(last[0].y, last[1].y, now.y), middle(last[0].z, last[1].z, now.z) };

        last[0] = last[1];
        last[1] = now;

        // 28/10 (the three recordings replayed: shakes over 2 cm 152 to 5, at 1 cm of lag on average): smoothed
        // over ShiftEase after the median
        g_smoothShift[h] = g_lastShiftCount[h] ? g_smoothShift[h] + (shift - g_smoothShift[h]) * (1.0f - std::exp(-dt / ShiftEase)) : shift;
        shift = g_smoothShift[h];
        g_lastShiftCount[h] = std::min(g_lastShiftCount[h] + 1u, 2u);
      }

      // 07/11 (MODWVR, fnv-re/modwvr-exato-npc-toque-balanco-feridas.md §1.5: the bare hand is not pushed out of a person;
      // he swings): only a hand holding him is shown off its controller
      if (vrLength(shift) > 1e-3f && !(g_modwvrTouch && !g_hands[h].held)) {
        result.moved[h] = true;
        result.shift[h] = start + shift;
      }
    }

    // 28/10: the touch recorded, to be replayed offline
    record(hands, result, dt);

    // 28/10: where each hand is shown this frame, for the next frame's rays
    for (uint32_t h = 0; h < 2; h++) {
      g_shownValid[h] = hands[h].tracked;

      if (hands[h].tracked) {
        g_shown[h][0] = hands[h].palm + result.shift[h];
        g_shown[h][1] = hands[h].fingers + result.shift[h];
      }
    }

    for (uint32_t h = 0; h < 2; h++) {
      Hand& hand = g_hands[h];

      if (hand.held && (!hands[h].grip || !hands[h].tracked || !heldSeen[h]))
        letGo(hand, h, !given[h].tracked ? "its controller without tracking" : !hands[h].grip ? "the grip open" : "out of sight");

      hand.had     = hands[h].tracked;
      hand.gripWas = hands[h].grip;
      hand.gripFor = hands[h].grip && !hand.held ? hand.gripFor + dt : (hands[h].grip ? 10.0f : 0.0f);

      if (!hands[h].grip)
        hand.pressLogged = false;

      if (given[h].tracked) {
        hand.last        = given[h].palm;
        hand.lastFingers = given[h].fingers;
      }
    }

    // 30/10: the creatures held (their capsules are this frame's)
    for (uint32_t h = 0; h < 2; h++) {
      CreatureHold& c = g_creatureHold[h];
      bool grip = hands[h].tracked && hands[h].grip;
      bool pressed = grip && !g_creatureGripWas[h];
      g_creatureGripWas[h] = grip;

      // Taken: a press of the grip, the hand free, a creature's skin within 5 cm of the palm
      if (!c.actor && pressed && !g_hands[h].held && !hands[h].holding && !(h == 1 && (hands[h].armed || g_lodged.actor))) {
        const Capsule* best = nullptr;
        float bestGap = 0.05f * u;

        for (uint32_t i = 0; i < g_capsuleCount; i++) {
          const Capsule& k = g_capsules[i];

          if (k.part < PartCount || !k.bone || vrNpcTouchIsDead(k.actor))
            continue;

          float gap = vrLength(hands[h].palm - closest(k.a, k.b, hands[h].palm)) - k.radius;

          if (gap < bestGap) {
            bestGap = gap;
            best = &k;
          }
        }

        // 18/11: a creature the hands may mount, the other grip already down: not taken here, the ride's
        if (best && vrCreatureRideClaims(read<uint32_t>(best->actor, VrGame::FormId)) && hands[1 - h].grip)
          best = nullptr;

        if (best) {
          VrVector3 q = closest(best->a, best->b, hands[h].palm);
          VrVector3 out = hands[h].palm - q;
          VrVector3 skin = vrLength(out) > 1e-3f ? q + unit(out) * best->radius : q;
          c = CreatureHold();
          c.actor = best->actor;
          c.bone  = best->bone;
          c.point = vrTranspose(rotation(best->bone)) * (skin - position(best->bone));
          c.shown = skin - hands[h].palm;

          auto name = read<const char*>(best->bone, VrGame::ObjectName);
          Logger::info(str::format("VR: NPC touch: the ", h ? "right" : "left", " hand takes a creature (form ", std::hex,
            read<uint32_t>(best->actor, VrGame::FormId), std::dec, ") by '", name ? name : "?", "'"));
        }
      }

      if (!c.actor)
        continue;

      if (g_rideRelease.load() == c.actor) {
        Logger::info(str::format("VR: NPC touch: the ", h ? "right" : "left", " hand lets the creature go (a ride starts on it)"));
        c = CreatureHold();
        continue;
      }

      // Let go: the grip open a moment, the creature dead or out of reach, the hand far off it
      c.open = grip ? 0.0f : c.open + dt;
      bool seen = false;

      for (uint32_t i = 0; i < g_capsuleCount && !seen; i++)
        seen = g_capsules[i].actor == c.actor && g_capsules[i].bone == c.bone;

      VrVector3 at = seen ? position(c.bone) + rotation(c.bone) * c.point : VrVector3 { };
      VrVector3 miss = at - hands[h].palm;
      const char* why = !hands[h].tracked ? "no tracking" : c.open >= GripOpenFor ? "the grip open"
        : !seen ? "out of reach" : vrNpcTouchIsDead(c.actor) ? "dead" : vrLength(miss) > LetGo * u ? "too far" : nullptr;

      if (why) {
        Logger::info(str::format("VR: NPC touch: the ", h ? "right" : "left", " hand lets the creature go (", why, ")"));
        c = CreatureHold();
        continue;
      }

      // Shown on the point it took, at most HeldHandMost off the controller; he held still and pulled to the hand
      VrVector3 wanted = clampLength(miss, HeldHandMost * u);
      c.shown = c.shown + (wanted - c.shown) * (1.0f - std::exp(-dt / HeldHandEase));
      result.moved[h] = true;
      result.shift[h] = c.shown;

      if (Touched* t = touchedFor(c.actor, true)) {
        t->unseen = 0.0f;
        pullActor(c.actor, *t, miss * -1.0f, dt);
        updateRestrained(c.actor, true, vrLength(t->pull) > 0.03f);
      }
    }

    // 28/10: whoever is no longer held let go
    releaseRestrained(actors, end <= MaxProcessActors ? end : 0);

    for (Touched& t : g_touched) {
      if (t.actor && t.unseen > 2.0f && t.rest <= 0.0f)
        t = Touched();
    }
  }


  bool vrNpcTouchSegmentHit(const VrVector3& from, const VrVector3& to, uintptr_t& hitActor, uintptr_t& hitBone,
      VrVector3& at, uintptr_t preferred) {
    uintptr_t self = player();
    hitActor = hitBone = 0;

    if (!g_enabled || !self || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
     || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
      return false;

    const float u = VrGameUnitsPerMetre;
    auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
    auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
    VrSegment step = { from, to };
    VrVector3 middle = (from + to) * 0.5f;
    float reach = vrLength(to - from) * 0.5f + 3.0f * u;
    float best = 2.0f;

    auto test = [&] (uintptr_t actor, uintptr_t bone, const VrVector3& a, const VrVector3& b, float radius) {
      VrSegmentClosest c = vrSegmentClosest(step, VrSegment { a, b });
      // 31/10 (user: the arm, the leg aimed at taken better): the part the throw was aimed at before any other this
      // step goes through (the chest's thick capsule beside an arm took it first)
      float s = c.s - (preferred && bone == preferred ? 1.5f : 0.0f);

      if (c.distance < radius && s < best) {
        best     = s;
        hitActor = actor;
        hitBone  = bone;
        at       = from + (to - from) * c.s;
      }
    };

    for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end; i++) {
      uintptr_t actor = actors[i];

      if (!actor || actor == self || !(slot<IsActorFn>(actor, VrGame::RefIsActorSlot)(actor, nullptr) & 0xFF))
        continue;

      if (vrLength(read<VrVector3>(actor, VrGame::RefLocation) - middle) > reach)
        continue;

      Bones bones;

      if (findBones(actor, bones)) {
        for (uint32_t p = 0; p < PartCount; p++) {
          if (!hasPart(bones, p))
            continue;

          VrVector3 a, b;
          segment(bones, p, a, b);
          test(actor, bones.node[Parts[p].from], a, b, Parts[p].radius * u);
        }

        continue;
      }

      // A creature: its bones as capsules, as for the blade
      uint32_t before = g_capsuleCount, creaturesBefore = g_creatureCapsules;
      addCreatureCapsules(actor);

      for (uint32_t k = before; k < g_capsuleCount; k++)
        test(actor, g_capsules[k].bone, g_capsules[k].a, g_capsules[k].b, g_capsules[k].radius);

      g_capsuleCount = before;
      g_creatureCapsules = creaturesBefore;
    }

    return hitActor != 0;
  }


  bool vrNpcTouchAimAssist(const VrVector3& origin, const VrVector3& way, float within, float range, VrVector3& at,
      uintptr_t& atBone) {
    uintptr_t self = player();

    if (!g_enabled || !self || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t))
     || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
      return false;

    const float u = VrGameUnitsPerMetre;
    auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
    auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
    VrVector3 dir = way * (1.0f / std::max(vrLength(way), 1e-4f));
    VrSegment ray = { origin, origin + dir * (range * u) };
    // 28/10 (user: more places to aim at, the head drew the aim): the part the laser goes through (the first on its
    // way), else the one whose skin is the least angle off it (its thickness counted), within the angle
    float best = std::tan(within);
    bool found = false;

    atBone = 0;

    auto test = [&] (uintptr_t bone, const VrVector3& a, const VrVector3& b, float radius) {
      VrSegmentClosest c = vrSegmentClosest(ray, VrSegment { a, b });
      float along = c.s * range * u;

      if (along < 0.3f * u)
        return;

      // 31/10 (user: aiming at an arm or a leg, the chest beside it took the aim): through it, the nearest first,
      // but the most centred on the laser of the parts within 30 cm of each other along it
      float score = c.distance <= radius
        ? -1000.0f + std::floor(along / (0.3f * u)) * 0.3f + 0.25f * (c.distance / std::max(radius, 1e-3f))
        : (c.distance - radius) / along;           // off it: the angle to its skin

      if (score < best) {
        best   = score;
        at     = a + (b - a) * c.t;
        atBone = bone;
        found  = true;
      }
    };

    for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end; i++) {
      uintptr_t actor = actors[i];

      if (!actor || actor == self || !(slot<IsActorFn>(actor, VrGame::RefIsActorSlot)(actor, nullptr) & 0xFF))
        continue;

      if (vrLength(read<VrVector3>(actor, VrGame::RefLocation) - origin) > (range + 3.0f) * u)
        continue;

      Bones bones;

      if (findBones(actor, bones)) {
        for (uint32_t p = 0; p < PartCount; p++) {
          if (!hasPart(bones, p))
            continue;

          VrVector3 a, b;
          segment(bones, p, a, b);
          test(bones.node[Parts[p].from], a, b, Parts[p].radius * u);
        }

        continue;
      }

      uint32_t before = g_capsuleCount, creaturesBefore = g_creatureCapsules;
      addCreatureCapsules(actor);

      for (uint32_t k = before; k < g_capsuleCount; k++)
        test(g_capsules[k].bone, g_capsules[k].a, g_capsules[k].b, g_capsules[k].radius);

      g_capsuleCount = before;
      g_creatureCapsules = creaturesBefore;
    }

    // Not behind the world
    return found && !vrClimbWorldBetween(origin, at);
  }


  void vrNpcTouchBlowUp(uintptr_t actor, int32_t limb, const VrVector3& at) {
    g_explodeNext = true;
    Logger::info(str::format("VR: NPC touch: limb ", limb, " blown up"));
    vrNpcTouchSever(actor, limb, at);
    g_explodeNext = false;
  }


  // ---------------------------------------------------------------------------------------------------------------------------
  // 26/11 (user: tear a head, an arm or a leg off with the hands; the behaviour of LIME's 2.14.0 "two-hand limb rip", whose code
  // is GPL-3 and is NOT copied: re-implemented): d3d9.vrLimbRip (True).
  //  - Both hands on the same person (living: held by our NPC touch; dead: held by the physics grab) pulled apart: once the hands
  //    are vrLimbRipApart (0.30 m, LIME's) further apart than their closest since both took him, after 0.25 s, the faster hand's
  //    part comes off.
  //  - One hand on a dead body's limb or head yanked away from the body at vrLimbRipYankSpeed (3.0 m/s) for 0.1 s: that part.
  //  - The living: only with both hands (LIME's only gesture; it kills, as LIME's) and only with d3d9.vrLimbRipLiving (True);
  //    never a companion (the game's IsPlayerTeammate) or another player's character (vrNpcTouchSever's own rule).
  //  - The part is the one under the pulling hand (vrNpcTouchCutLimbAt: head, upper arm or forearm, thigh, calf or foot); the trunk
  //    or a hand tears nothing.
  //  - The cut is vrNpcTouchSever, the same as the blade's: the game's own dismember (a living one: the script Kill player <limb> 1,
  //    on the main loop; a corpse: the game's dismember), with its blood and gore; the part offered to the pulling hand.
  //    A corpse's hands let go of it for a few frames first (a held body is never cut: Havok, 02/11).
  // ---------------------------------------------------------------------------------------------------------------------------
  namespace {

    struct RipConfig {
      bool  enabled    = true;
      bool  living     = true;
      float apart      = 0.30f;   // m
      float yankSpeed  = 3.0f;    // m/s
      float yankFor    = 0.10f;   // s
    } g_rip;

    struct RipHand {
      VrVector3 last     = { };
      bool      hasLast  = false;
      float     speed    = 0.0f;   // m/s, smoothed
      VrVector3 velocity = { };    // game units/s, smoothed
      float     yanking  = 0.0f;   // s
    } g_ripHands[2];

    struct RipPair {
      uintptr_t actor   = 0;
      float     closest = 0.0f;    // game units
      float     since   = 0.0f;    // s
    } g_ripPair;

    struct RipPending {
      uintptr_t actor   = 0;
      uint32_t  id      = 0;
      int32_t   limb    = -1;
      uint32_t  hand    = 0;
      VrVector3 at      = { };
      float     age     = 0.0f;
    } g_ripPending;

    bool     g_ripRelease[2] = { };
    uint32_t g_ripLogs       = 0;

    constexpr uintptr_t RipLookupFormById         = 0x004839C0;
    constexpr uint8_t   RipLookupFormByIdPrologue[] = { 0x55, 0x8B, 0xEC, 0x51, 0xC7, 0x45, 0xFC, 0x00, 0x00, 0x00, 0x00 };
    constexpr uintptr_t RipIsTeammateCallSite     = 0x00977D93;
    constexpr uintptr_t RipIsTeammate             = 0x00566950;

    uintptr_t ripActorOf(uint32_t id) {
      static int8_t ok = -1;

      if (ok < 0)
        ok = VrGameMemory::matches(RipLookupFormById, RipLookupFormByIdPrologue, sizeof(RipLookupFormByIdPrologue)) ? 1 : 0;

      if (!ok || !id)
        return 0;

      uintptr_t form = reinterpret_cast<uintptr_t (__cdecl*)(uint32_t)>(RipLookupFormById)(id);

      if (!form || !VrGameMemory::readable(form, 0x10))
        return 0;

      uint8_t type = read<uint8_t>(form, 0x04);
      return type == 0x3B || type == 0x3C ? form : 0;   // Character, Creature
    }

    bool ripTeammate(uintptr_t actor) {
      static int8_t ok = -1;

      if (ok < 0)
        ok = VrGameMemory::callsTo(RipIsTeammateCallSite, RipIsTeammate) ? 1 : 0;

      // Not known: counted as one (never torn)
      return !ok || reinterpret_cast<bool (__fastcall*)(uintptr_t, void*)>(RipIsTeammate)(actor, nullptr);
    }

    const char* ripLimbName(int32_t limb) {
      static const char* const Names[13] = { "?", "head", "head", "left upper arm", "left forearm", "right upper arm", "right forearm",
        "left thigh", "left calf", "left foot", "right thigh", "right calf", "right foot" };
      return limb >= 0 && limb <= 12 ? Names[limb] : "?";
    }

    bool ripNow(uintptr_t actor, int32_t limb, uint32_t hand, const VrVector3& at, const char* how) {
      static const char* const CutBones[13] = { "", "Bip01 Head", "Bip01 Head", "Bip01 L UpperArm", "Bip01 L Forearm",
        "Bip01 R UpperArm", "Bip01 R Forearm", "Bip01 L Thigh", "Bip01 L Calf", "Bip01 L Foot", "Bip01 R Thigh",
        "Bip01 R Calf", "Bip01 R Foot" };
      bool dead = vrNpcTouchIsDead(actor);
      bool done = vrNpcTouchSever(actor, limb, at);

      // A corpse's part offered to the hand that pulled it (the living's is offered by vrNpcTouchSever itself)
      if (done && dead && hand < 2) {
        g_cutOffer[hand] = true;
        std::strncpy(g_cutBone, CutBones[limb], sizeof(g_cutBone) - 1);
      }

      if (g_ripLogs++ < 60)
        Logger::info(str::format("VR: Limb rip: ", how, ": the ", ripLimbName(limb), " (limb ", limb, ") of ", dead ? "a corpse" : "a living one",
          " (form ", std::hex, read<uint32_t>(actor, VrGame::FormId), std::dec, ") ", done ? "torn off" : "NOT torn off (vrNpcTouchSever refused: see the line above)",
          ", by the ", hand ? "right" : "left", " hand"));

      return done;
    }

  }


  void vrLimbRipConfigure(bool enabled, bool living, float apart, float yankSpeed) {
    g_rip.enabled   = enabled;
    g_rip.living    = living;
    g_rip.apart     = std::clamp(apart, 0.05f, 2.0f);
    g_rip.yankSpeed = std::clamp(yankSpeed, 0.5f, 20.0f);
    Logger::info(enabled
      ? str::format("VR: Limb rip (d3d9.vrLimbRip): both hands on one person pulled ", g_rip.apart, " m apart (d3d9.vrLimbRipApart), or one hand on a "
          "corpse's limb yanked away at ", g_rip.yankSpeed, " m/s (d3d9.vrLimbRipYankSpeed), tear that part off with the game's dismember; the living: both "
          "hands only, ", living ? "allowed (d3d9.vrLimbRipLiving; kills, never companions)" : "never (d3d9.vrLimbRipLiving False)")
      : std::string("VR: Limb rip off (d3d9.vrLimbRip False)"));
  }


  bool vrNpcTouchRipReleases(uint32_t hand) {
    return hand < 2 && g_ripRelease[hand];
  }


  void vrNpcTouchRipUpdate(const VrNpcTouchHand hands[2], const uint32_t corpseIds[2], float dt) {
    g_ripRelease[0] = g_ripRelease[1] = false;

    if (!g_enabled || !g_rip.enabled || dt <= 0.0f) {
      g_ripPair = RipPair();
      g_ripPending = RipPending();
      for (RipHand& r : g_ripHands) r = RipHand();
      return;
    }

    const float u = VrGameUnitsPerMetre;

    // Each hand's speed, smoothed over about 40 ms
    for (uint32_t h = 0; h < 2; h++) {
      RipHand& r = g_ripHands[h];

      if (!hands[h].tracked) {
        r = RipHand();
        continue;
      }

      if (r.hasLast) {
        VrVector3 v = (hands[h].palm - r.last) * (1.0f / dt);
        float k = std::min(1.0f, dt / 0.04f);
        r.velocity = r.velocity + (v - r.velocity) * k;
        r.speed = vrLength(r.velocity) / u;
      }

      r.last = hands[h].palm;
      r.hasLast = true;
    }

    // A corpse's rip waits for its hands to let go of it
    if (g_ripPending.actor) {
      g_ripPending.age += dt;
      bool held = (g_ripPending.id && (corpseIds[0] == g_ripPending.id || corpseIds[1] == g_ripPending.id));

      if (!held) {
        ripNow(g_ripPending.actor, g_ripPending.limb, g_ripPending.hand, g_ripPending.at, "pulled off a corpse");
        g_ripPending = RipPending();
      } else if (g_ripPending.age > 1.0f) {
        if (g_ripLogs++ < 60)
          Logger::info("VR: Limb rip: the corpse was still held 1 s later, nothing torn");
        g_ripPending = RipPending();
      } else {
        for (uint32_t h = 0; h < 2; h++)
          g_ripRelease[h] = corpseIds[h] == g_ripPending.id;
      }

      return;
    }

    // What each hand holds: a living person (our hold) or a corpse (the physics grab)
    uintptr_t holds[2] = { };
    bool      living[2] = { };

    for (uint32_t h = 0; h < 2; h++) {
      if (g_hands[h].held && callable(g_hands[h].held, VrGame::ActorIsDeadSlot)) {
        holds[h]  = g_hands[h].held;
        living[h] = !vrNpcTouchIsDead(holds[h]);
      } else if (corpseIds[h]) {
        uintptr_t actor = ripActorOf(corpseIds[h]);

        if (actor && callable(actor, VrGame::ActorIsDeadSlot) && vrNpcTouchIsDead(actor))
          holds[h] = actor;
      }
    }

    auto request = [&] (uintptr_t actor, uint32_t pull, const char* how) {
      int32_t limb = vrNpcTouchCutLimbAt(actor, hands[pull].palm);
      uint32_t other = pull ^ 1u;

      // The trunk or a hand under the pulling hand: the other hand's part, if it holds him by one (two hands)
      if (limb < 1 && holds[other] == actor)
        limb = vrNpcTouchCutLimbAt(actor, hands[other].palm), pull = other;

      if (limb < 1) {
        if (g_ripLogs++ < 60)
          Logger::info(str::format("VR: Limb rip: ", how, ", but no limb or head under the hand (the trunk or a hand): nothing torn"));
        return;
      }

      if (vrNpcTouchIsDead(actor)) {
        // A held body is never cut (Havok): its hands let go first
        g_ripPending.actor = actor;
        g_ripPending.id    = read<uint32_t>(actor, VrGame::FormId);
        g_ripPending.limb  = limb;
        g_ripPending.hand  = pull;
        g_ripPending.at    = hands[pull].palm;
        g_ripPending.age   = 0.0f;

        for (uint32_t h = 0; h < 2; h++)
          g_ripRelease[h] = corpseIds[h] == g_ripPending.id;

        if (g_ripLogs++ < 60)
          Logger::info(str::format("VR: Limb rip: ", how, ": the corpse's ", ripLimbName(limb), " to come off once the hands let go of it"));
      } else {
        ripNow(actor, limb, pull, hands[pull].palm, how);
      }

      g_ripPair = RipPair();
      for (RipHand& r : g_ripHands) r.yanking = 0.0f;
    };

    // Both hands on one person, pulled apart (LIME's gesture)
    if (holds[0] && holds[0] == holds[1]) {
      uintptr_t actor = holds[0];
      float apart = vrLength(hands[1].palm - hands[0].palm);

      if (g_ripPair.actor != actor) {
        g_ripPair.actor   = actor;
        g_ripPair.closest = apart;
        g_ripPair.since   = 0.0f;
      }

      g_ripPair.since  += dt;
      g_ripPair.closest = std::min(g_ripPair.closest, apart);

      bool allowed = !living[0] || (g_rip.living && !ripTeammate(actor));

      if (apart - g_ripPair.closest > g_rip.apart * u && g_ripPair.since > 0.25f) {
        if (allowed) {
          request(actor, g_ripHands[1].speed > g_ripHands[0].speed ? 1u : 0u, "both hands pulled apart");
        } else {
          if (g_ripLogs++ < 60)
            Logger::info(living[0] && g_rip.living ? "VR: Limb rip: both hands pulled a companion apart: not torn (companions never)"
                                                   : "VR: Limb rip: both hands pulled a living one apart: not torn (d3d9.vrLimbRipLiving False)");
          g_ripPair.closest = apart;
        }
      }

      return;
    }

    g_ripPair = RipPair();

    // One hand on a corpse's limb, yanked away from the body
    for (uint32_t h = 0; h < 2; h++) {
      RipHand& r = g_ripHands[h];
      uintptr_t actor = holds[h];

      if (!actor || living[h]) {
        r.yanking = 0.0f;
        continue;
      }

      uintptr_t root = callable(actor, VrGame::RefGet3DSlot) ? slot<Get3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr) : 0;
      VrVector3 centre = root ? read<VrVector3>(root, VrGame::ObjectWorldTranslation) : hands[h].palm;
      VrVector3 out = hands[h].palm - centre;
      float outLength = vrLength(out);
      bool away = outLength > 1e-3f && r.speed > 0.0f && vrDot(r.velocity, out) / (outLength * r.speed * u) > 0.5f;

      r.yanking = r.speed >= g_rip.yankSpeed && away ? r.yanking + dt : 0.0f;

      if (r.yanking >= g_rip.yankFor) {
        request(actor, h, "one hand yanked a corpse's part away");
        return;
      }
    }
  }


  namespace {
    // 06/12 (d3d9.vrNpcEyePoseCheck): the people sampled at the first eye, their bones and where they were
    struct EyeSample {
      uintptr_t actor = 0;
      uintptr_t root  = 0;
      uintptr_t bone[2] = { };
      VrVector3 at[2];
    };
    bool      g_eyeCheck = true;
    EyeSample g_eyeSamples[4];
    uint32_t  g_eyeSampleCount = 0;
    uint64_t  g_eyeFrame = ~0ull;
    uint32_t  g_eyeIndex = 0;
    // 5 s
    uint32_t  g_eyeFrames = 0, g_eyeDiffFrames = 0, g_eyeTouchFrames = 0, g_eyeHeldFrames = 0, g_eyeActorsSum = 0, g_eyeLines = 0;
    float     g_eyeDiffMax = 0.0f;
    std::chrono::steady_clock::time_point g_eyeSince = std::chrono::steady_clock::now();
    // the bones of the last actors looked up (by root)
    struct EyeBones { uintptr_t root = 0, head = 0, hand = 0; uint32_t age = 0; };
    EyeBones  g_eyeBones[8];
    uint32_t  g_eyeAge = 0;

    bool eyeBonesOf(uintptr_t root, uintptr_t& head, uintptr_t& hand) {
      EyeBones* oldest = &g_eyeBones[0];

      for (EyeBones& b : g_eyeBones) {
        if (b.root == root) {
          b.age = ++g_eyeAge;
          head = b.head;
          hand = b.hand;
          return head && hand;
        }

        if (b.age < oldest->age)
          oldest = &b;
      }

      oldest->root = root;
      oldest->head = vrFindGameObject(root, "Bip01 Head", SkeletonDepth);
      oldest->hand = vrFindGameObject(root, "Bip01 R Hand", SkeletonDepth);
      oldest->age  = ++g_eyeAge;
      head = oldest->head;
      hand = oldest->hand;
      return head && hand;
    }
  }


  void vrNpcEyePoseConfigure(bool enabled) {
    g_eyeCheck = enabled;
    Logger::info(enabled ? "VR: NPC eyes: the bones of up to 4 people within 12 m compared between the two eyes' first-person placements (d3d9.vrNpcEyePoseCheck); 'VR: Stats npc_eyes:' every 5 s"
                         : "VR: NPC eyes: off (d3d9.vrNpcEyePoseCheck False)");
  }


  void vrNpcEyePoseSample(uint64_t frame) {
    if (!g_eyeCheck)
      return;

    g_eyeIndex = frame == g_eyeFrame ? g_eyeIndex + 1 : 0;
    g_eyeFrame = frame;
    uintptr_t self = player();

    if (!self || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
      return;

    const float u = VrGameUnitsPerMetre;

    if (g_eyeIndex == 0) {
      // The first eye: the nearest people (a head and a right hand each), where their bones are now
      VrVector3 me = read<VrVector3>(self, VrGame::RefLocation);
      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      auto end    = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);
      g_eyeSampleCount = 0;

      for (uint32_t i = 0; actors && end <= MaxProcessActors && i < end && g_eyeSampleCount < 4; i++) {
        uintptr_t actor = actors[i];

        if (!actor || actor == self || !(slot<IsActorFn>(actor, VrGame::RefIsActorSlot)(actor, nullptr) & 0xFF))
          continue;

        if (vrLength(read<VrVector3>(actor, VrGame::RefLocation) - me) > 12.0f * u)
          continue;

        uintptr_t root3D = slot<Get3DFn>(actor, VrGame::RefGet3DSlot)(actor, nullptr);
        uintptr_t root = root3D ? vrGameAsNode(root3D) : 0;
        uintptr_t head = 0, hand = 0;

        if (!root || !eyeBonesOf(root, head, hand))
          continue;

        EyeSample& s = g_eyeSamples[g_eyeSampleCount++];
        s.actor = actor;
        s.root  = root;
        s.bone[0] = head;
        s.bone[1] = hand;
        s.at[0] = position(head);
        s.at[1] = position(hand);
      }

      return;
    }

    if (g_eyeIndex != 1 || !g_eyeSampleCount)
      return;

    // The second eye: the same bones again
    float most = 0.0f;

    for (uint32_t k = 0; k < g_eyeSampleCount; k++) {
      const EyeSample& s = g_eyeSamples[k];
      uintptr_t root3D = slot<Get3DFn>(s.actor, VrGame::RefGet3DSlot)(s.actor, nullptr);

      if (!root3D || vrGameAsNode(root3D) != s.root)
        continue;

      for (uint32_t b = 0; b < 2; b++)
        most = std::max(most, vrLength(position(s.bone[b]) - s.at[b]));
    }

    float cm = most / u * 100.0f;
    g_eyeFrames++;
    g_eyeActorsSum += g_eyeSampleCount;
    g_eyeDiffMax = std::max(g_eyeDiffMax, cm);

    if (cm > 0.05f)
      g_eyeDiffFrames++;

    if (!g_savedBones.empty())
      g_eyeTouchFrames++;

    if (vrNpcTouchHolds(0) || vrNpcTouchHolds(1))
      g_eyeHeldFrames++;

    auto now = std::chrono::steady_clock::now();

    if (now - g_eyeSince >= std::chrono::seconds(5)) {
      if (g_eyeFrames && g_eyeLines < 2000) {
        g_eyeLines++;
        Logger::info(str::format("VR: Stats npc_eyes: win=", std::chrono::duration<double>(now - g_eyeSince).count(), " frames=", g_eyeFrames,
          " actors_avg=", double(g_eyeActorsSum) / g_eyeFrames, " eye_diff_frames=", g_eyeDiffFrames, " eye_diff_cm_max=", g_eyeDiffMax,
          " touch_frames=", g_eyeTouchFrames, " held_frames=", g_eyeHeldFrames));
      }

      g_eyeFrames = g_eyeDiffFrames = g_eyeTouchFrames = g_eyeHeldFrames = g_eyeActorsSum = 0;
      g_eyeDiffMax = 0.0f;
      g_eyeSince = now;
    }
  }

}
