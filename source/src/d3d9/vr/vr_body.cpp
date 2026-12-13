#include <unordered_set>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_body.h"
#include "vr_drivables.h"
#include "vr_car_model.h"
#include "vr_hand_fingers.h"
#include "vr_head_look.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_weapon_drawn.h"
#include "vr_weapon_hand.h"
#include "vr_math.h"
#include "vr_weapon_aim.h"
#include "vr_options_menu.h"
#include "vr_nvcoop_bridge.h"
#include "vr_pipboy_share.h"
#include "vr_pvp_hits.h"
#include "vr_nvse.h"
#include "vr_net.h"
#include "vr_offhand.h"
#include "vr_aircraft.h"
#include "vr_warthog_diag.h"
#include "vr_modwvr_move.h"   // 09/12 (andar0912)

namespace dxvk {

  // 12/11: the Pip-Boy's per-frame diagnostics (d3d9.vrPipBoyFrameDiag, False: they served their purpose)
  extern bool g_vrPipBoyFrameDiag;


  namespace {

    // The player's render state, its third-person root (the first-person one is elsewhere)
    constexpr uintptr_t RefRenderState  = 0x64;
    constexpr uintptr_t RenderStateRoot = 0x14;

    constexpr const char* BoneNames[] = {
      "Bip01 Pelvis", "Bip01 Spine", "Bip01 Spine1", "Bip01 Spine2", "Bip01 Neck1", "Bip01 Head",
      "Bip01 L UpperArm", "Bip01 R UpperArm", "Bip01 L Forearm", "Bip01 R Forearm", "Bip01 L Hand", "Bip01 R Hand",
      "Bip01 L Thigh", "Bip01 L Calf", "Bip01 L Foot", "Bip01 R Thigh", "Bip01 R Calf", "Bip01 R Foot",
    };

    // 19/11 (user: "in first person, holding the gun with both hands, the character animates (drawing, aiming, firing, the two-hand hold); I want NONE of
    // the game's animations on the body"; MODWVR, modwvr-exato-corpo-rastreado.md: its spine, neck and head are written from the headset and the
    // bones' REST turns (Rw[k] = ... RR[k]), never from the game's pose; the arms by IK): d3d9.vrBodyNoWeaponAnims. Here the upper body's bones take, before
    // ours pose them, the pose they had the last time no weapon was out (kept each frame then, one set standing and one sneaking): the weapon's equip / aim /
    // attack / two-hand layers leave nothing on the pelvis, spine, neck, head, clavicles and arms; the legs keep the game's walk
    constexpr const char* NeutralBones[] = {
      "Bip01 Pelvis", "Bip01 Spine", "Bip01 Spine1", "Bip01 Spine2", "Bip01 Neck", "Bip01 Neck1", "Bip01 Head",
      "Bip01 L Clavicle", "Bip01 R Clavicle", "Bip01 L UpperArm", "Bip01 R UpperArm", "Bip01 L Forearm", "Bip01 R Forearm",
      "Bip01 L Hand", "Bip01 R Hand", "Bip01 L ForeTwist", "Bip01 R ForeTwist", "Bip01 L UpArmTwistBone", "Bip01 R UpArmTwistBone",
    };

    // 19/11 (test d3d9-c3631: "NonAccum held ~92 cm" = skeleton.nif's NonAccum has no height (the game's carries the pelvis's ~92 cm): its rest place dropped
    // the body 92 cm; but the same lines show the game's NonAccum moving 83.6 -> 94.9 cm against that fixed rest = the fire animation swings it ~11 cm):
    // the NonAccum is held at the GAME's own place (turn and place) of the last frame no shot was fired (0.6 s), while shots are fired
    struct HeldNonAccum {
      bool           known = false;
      VrGameRotation rotation;
      VrVector3      translation = { };
    };
    HeldNonAccum g_nonAccumHeld;
    constexpr uint32_t NeutralCount = sizeof(NeutralBones) / sizeof(NeutralBones[0]);

    struct NeutralPose {
      bool           known = false;
      // 19/11: which bones it has (a bone not in the file is left to the game: identity written on it collapsed it on its parent)
      bool           has[32] = { };
      VrGameRotation rotation[NeutralCount];
      VrVector3      translation[NeutralCount] = { };
    };

    bool        g_noWeaponAnims = true;
    NeutralPose g_neutral[2];   // 0 standing, 1 sneaking
    // 19/11 (test corpo-treme: "NOT ignored yet" 30 times, the weapon never put away): MODWVR's REST turns (RR): the skeleton.nif's own pose (the game's
    // model loader, read once by the bones' names), used from the first frame; the pose seen with no weapon out only if the file cannot be read
    NeutralPose g_rest;
    bool        g_restTried = false;

    using SkeletonLoadFn = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);

    void loadRestPose() {
      if (g_restTried)
        return;

      g_restTried = true;
      void* loader = VrGameMemory::readable(VrGame::ModelLoaderSingleton, sizeof(void*)) ? *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton) : nullptr;
      const char* path = "Meshes\\Characters\\_Male\\skeleton.nif";
      void* skeleton = loader ? reinterpret_cast<SkeletonLoadFn>(VrGame::ModelLoaderLoadFile)(loader, path, 0, 1, 0, 0, 0) : nullptr;
      uint32_t found = 0;
      std::string missing;

      for (uint32_t i = 0; skeleton && i < NeutralCount; i++) {
        uintptr_t node = vrFindGameObject(reinterpret_cast<uintptr_t>(skeleton), NeutralBones[i], 64);

        if (node) {
          std::memcpy(&g_rest.rotation[i], reinterpret_cast<const void*>(node + VrGame::ObjectLocalRotation), sizeof(VrGameRotation));
          std::memcpy(&g_rest.translation[i], reinterpret_cast<const void*>(node + VrGame::NodeLocalTranslate), sizeof(VrVector3));
          g_rest.has[i] = true;
          found++;
        } else {
          g_rest.has[i] = false;
          missing += missing.empty() ? NeutralBones[i] : std::string(", ") + NeutralBones[i];
          g_rest.rotation[i]    = VrGameRotation();
          g_rest.translation[i] = { };
        }
      }

      g_rest.known = found >= 7;
      Logger::info(str::format("VR: Body: the skeleton's rest pose ", g_rest.known ? "read" : "NOT read", " from ", path, " (", found, " of ", NeutralCount,
        " upper-body bones): the weapon's animations are replaced by it", g_rest.known ? "" : "; the pose seen with no weapon out is used instead",
        missing.empty() ? std::string() : "; not in the file (left to the game): " + missing));
    }
    uint32_t    g_noWeaponAnimLogs = 0;
    uint64_t    g_noWeaponAnimLogAt = 0;

    // What is worn on the head (the root's children, named after their slots) and the face: not drawn
    constexpr const char* HeadWear[] = {
      // 02/11: "Hat" hidden again (the hat shown brought the head's other parts with it)
      "Head", "Hair", "Hat", "EyeGlasses", "NoseRing", "Earrings", "Mask", "Choker", "MouthObject", "BSFaceGenNiNodeSkinned",
    };

    constexpr uint32_t SkeletonDepth = 32;  // 27/10: NVCS's skeleton is deeper

    // As Quake VR's avatar (vr_avatar.cpp solveTorso): the neck's top this far behind and below the eyes, in the
    // head's axes; the body bends forward up to this much as it goes down, fully at this depth (m); down at most
    // this far, eased this quickly (s)
    constexpr float EyesForward   = 0.08f;
    constexpr float EyesUp        = 0.08f;
    constexpr float CrouchTilt    = 0.436f;  // 25 degrees
    constexpr float CrouchDepth   = 0.65f;
    constexpr float MaxDrop       = 0.9f;
    constexpr float DropEase      = 0.08f;
    // The bend's share through the spine (Spine, Spine1, Spine2: 40, 75, 100 % of it)
    constexpr float BendShares[3] = { 0.40f, 0.35f, 0.25f };
    // Its heading (vr_torso.cpp): the head's, and the hands' (weight 2.5) when both are this far ahead of the chest
    // (m); within 70 degrees of the head, moving past 8 degrees at this rate (1/s)
    constexpr float HandsWeight   = 2.5f;
    constexpr float HandsAhead    = 0.05f;
    // 28/10 (user: the body turns where the headset turns, he cannot look at his shoulders): the head's vote this
    // light, the body still until 35 degrees off, then turned at this rate; the head up to 80 degrees round from it
    constexpr float HeadWeight    = 0.35f;
    constexpr float NeckMax       = 1.40f;   // 80 degrees
    constexpr float DeadZone      = 0.61f;   // 35 degrees
    constexpr float YawRate       = 4.0f;
    // Its arms (solveArm): the elbow's pole down, out and back; the shoulder towards the hand this far (m), then
    // the arm stretching this much, past which the hand leaves it
    constexpr float ElbowOut      = 0.35f;
    constexpr float ElbowBack     = 0.25f;
    constexpr float ShoulderReach = 0.08f;
    constexpr float ArmStretch    = 4.0f;  // 26/10: as far as needed, the arm always ends at the hand
    // Standing still below this (m/s) the knees bend to keep the feet where they stand; rising or falling faster
    // than that the body is the game's animation alone
    constexpr float StillSpeed    = 0.3f;
    constexpr float AirborneSpeed = 1.5f;
    // The body's hands shrunk into the layer's own
    constexpr float Hidden        = 0.001f;
    // 27/10: the chest squared to the heading by at most this much (radians), through Spine1 and Spine2 by these
    // shares; the shoulders' middle this far behind the neck's top, moved there by at most this much (m)
    constexpr float ChestSquareMax   = 0.7f;
    constexpr float ChestShares[2]   = { 0.4f, 0.6f };
    // 28/10 (user: the shoulders lined up with mine; the log: 17 to 22 cm behind the eyes): 2 cm
    constexpr float ShouldersBehind  = 0.02f;
    constexpr float ShouldersMoveMax = 0.25f;
    // 28/10 (user: the arms straight, the elbows bending only with the Pip-Boy pulled up; the log: the shoulders 20-29 cm
    // behind the eyes): the chest leans forward to bring the shoulders back by this share of how far the body stands
    // behind the eyes (its belly stays there), at most this lean (radians), through Spine1 and Spine2 by halves
    constexpr float ShouldersReturn  = 1.0f;
    constexpr float ChestLeanMax     = 0.6f;
    float g_squared = 0.0f;
    // 29/10: the chest's turn towards the head (radians), for the log
    float g_twist = 0.0f;
    // 29/10: the clavicles raised to the tracked shoulders (m), for the log
    float g_raised = 0.0f;
    // 29/10: the hips squared to the heading (radians), for the log
    float g_hipsSquared = 0.0f;
    // 27/10: scaled up to the player's height by at most this, eased this quickly (s)
    constexpr float MaxScale      = 1.12f;  // 28/10: 1.25 made a giant of a wrong height
    // 28/10: the standing eyes counted per centimetre over the feet, from this to that (m)
    constexpr float EyesCountLow  = 1.30f;
    constexpr float EyesCountHigh = 1.95f;
    constexpr float ScaleEase     = 0.5f;

    bool g_enabled = true;
    // 27/10: the body this much further behind the eyes, along its level facing (m, d3d9.vrBodyBehind)
    float g_behind = 0.12f;
    // 04/12 g: a bike's spine lean and the head's gap after it this frame (cm, -1 none; d3d9.vrDrivablesBikeModRider), for the MARK
    float g_bikeLeanCm = -1.0f, g_bikeHeadGapCm = -1.0f;
    // 05/12 (user: "on the MOTORCYCLE the HAND is positioned wrong"): the mod's arms on a bike as it posed them BEFORE our spine lean (the
    // hands' turn on the grips, the forearms, the elbows' angle, the hands from the grips), for the arms' stage; the lean's tilt (deg)
    VrGameRotation g_bikeHandPre[2], g_bikeForePre[2];
    float g_bikeElbowPre[2] = { -1.0f, -1.0f }, g_bikePreGrip[2] = { -1.0f, -1.0f };
    bool  g_bikePreHave = false;
    float g_bikeTiltDeg = -1.0f;

    // the angle (deg) of the turn from a to b (b = a * d: d's angle)
    float rotAngleDeg(const VrGameRotation& a, const VrGameRotation& b) {
      VrGameRotation dl = vrTranspose(a) * b;
      float c = std::clamp((dl.m[0][0] + dl.m[1][1] + dl.m[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f);
      return std::acos(c) * 57.2957795f;
    }

    // the angle (deg) between two directions (-1 if one is null)
    float vecAngleDeg(const VrVector3& a, const VrVector3& b) {
      float la = vrLength(a), lb = vrLength(b);

      if (la < 1e-4f || lb < 1e-4f)
        return -1.0f;

      return std::acos(std::clamp(vrDot(a, b) / (la * lb), -1.0f, 1.0f)) * 57.2957795f;
    }
    // 18/11: the view above the body (m)
    float g_viewAbove = 0.0f;
    // 12/11: d3d9.vrBodyFreeNeck
    bool g_freeNeck = false;
    // 12/11 (user: "deitado no chao limitar a 55 graus ele vira o corpo"): d3d9.vrLieNeckDeg, the view's turn free of the lying body (degrees)
    float g_lieNeckDeg = 55.0f;
    // 12/11 (user: "walking while lying got too slow"): d3d9.vrLieCrawlSpeed, m/s
    float g_lieCrawlSpeed = 0.75f;
    // 12/11: the Pip-Boy open (or closing), and the wrist option on: the heading is not led by the hands then
    bool g_pipOpen  = false;
    float g_bodyShiftM = 0.0f;   // 12/11: how far the body is moved under the head this frame (m, flat), for the Pip-Boy close diag
    bool g_pipWrist = false;

    // The root shown for the eyes this frame, culled again during the game's first-person pass
    uintptr_t g_shownRoot = 0;
    // 13/11 (the 81d7 diag: seated in the Titan, the root shown, alpha 1, all meshes drawn, but its parent's world bound 1 km
    // from the eyes with a 1 cm radius): d3d9.vrTitanSeatParentBound: while the eyes draw, that parent's bound is grown to
    // hold the posed root's (union of the two), put back after the eyes; logged before/after once per seating
    bool      g_seatParentBound = false;
    bool      g_planeSeatParentBound = true;   // 20/11
    bool      g_seatDiagOn = false;     // d3d9.vrBodySeatDiag
    uintptr_t g_parentBoundOf = 0;     // the bound written (its parent's NiBound), 0 none
    float     g_parentBoundSaved[4] = { };
    bool      g_parentBoundSaid = false;
    // 13/11: the seat diag's state (seatDiag below)
    struct SeatDiag {
      bool      on = false;
      bool      titan = false;
      float     time = 0.0f, next = 0.0f;
      uint32_t  lines = 0, drawLines = 0, drawnFor = 0;
      VrVector3 rootAt = { };
    } g_seatDiag;
    bool g_hasPilotSeat = false;
    uint32_t g_followFrames = 0, g_followMissed = 0;   // 03/12 j (d3d9.vrDrivablesAirBodyFollow's frames)
    VrGameCameraPose g_pilotSeat = { };
    // 13/11 (user: "put my body like in the original Titan print"): the Titan's cockpit seat: Titanfall 2's cockpit floor is
    // ~0.85 m under the eye, so the legs recline forward to it (thighs almost level, shins 45 degrees) instead of the
    // aircraft's upright seat (the shins straight down went 1.2 m under the eyes, through the floor)
    bool g_pilotSeatTitan = false;
    bool g_pilotSeatPlane = false;   // 20/11: the P-51 / Bronco cockpit
    bool g_pilotSeatHeli  = false;   // 21/11: the Gazelle / Alouette (Vertibird models 8, 9)
    bool g_showHead       = false;   // 21/11: seen from outside (the helicopters' third-person view): the head not shrunk
    // 14/11: seated astride a creature (vr_creature_ride.cpp)
    bool g_pilotSeatStraddle = false;
    // d3d9.vrTitanSeatUp / vrTitanSeatForward (m, the whole seated body), vrTitanSeatRecline (the spine leaned back), vrTitanSeatThigh
    // (the thighs up from level), vrTitanSeatShin (the shins forward from straight down); angles kept in radians
    float g_titanSeatUp = 0.0f, g_titanSeatForward = 0.0f;
    // (preview 08: the hips 0.53 m under the eyes and 6 cm ahead, the knees 0.44 m under and 0.49 m ahead, between the consoles)
    float g_titanSeatRecline = 0.61f, g_titanSeatThigh = 0.21f, g_titanSeatShin = 0.44f;
    // 20/11 (user: "my body is set wrong in the seat"; the log with the Vertibird's seat: hips 39 cm behind and 55 under the eyes,
    // knees 76 and feet 116 under them, while the Stearman's seat and floor are ~70 cm under the eyes: the legs through its floor):
    // the aircraft's own seat on the Titan's path: hips ~15 behind and ~62 under, the knees a little up, the shins forward to
    // the pedals on the floor (d3d9.vrPlaneSeatUp/Forward/Recline/Thigh/Shin)
    float g_planeSeatUp = -0.13f, g_planeSeatForward = 0.04f;
    float g_planeLift = 0.0f;   // the model raised over the eyes (VR menu): the seat with it
    float g_planeSeatRecline = 0.52f, g_planeSeatThigh = 0.17f, g_planeSeatShin = 1.31f;
    bool      g_standing = false;
    float     g_standingFloor = 0.0f;
    VrVector3 g_standingWay = { };
    float     g_standingSpeed = 0.0f;
    float     g_standingStep = 0.0f;
    bool      g_standingLying = false;
    // 14/11 (d3d9.vrNetRideStandFloor): standing in another player's cabin, the root on its floor (not on our character
    // kept 12 m beside his aircraft); g_standingRide is set each frame by the renderer
    bool      g_rideStandFloor = true;
    bool      g_standingRide = false;

    // 10/11 (user: kneeling, crawling, getting up "exactly as his"): MODWVR's low postures' state (§9 of
    // fnv-re/modwvr-exato-corpo-rastreado.md), the names after its S[...] slots
    // 10/11 (user, prints: lying, the legs still turned round): each leg bone's own knee front (thigh, calf) and the foot's
    // right, in the bone's frame, learned standing; lying, the bones are turned from where they really face, not a guess;
    // the lying diag shows where the knees face (up x100, and towards the belly x100)
    VrVector3 g_legLocal[2][3];
    bool      g_legLocalHas[2][3] = { };
    float     g_kneeFaceUp[2] = { }, g_kneeFaceBelly[2] = { };
    // 10/11: crawling, the pole's outward share (x100) and how far the swivel search moved the knee (cm), for the diag
    float     g_crawlPoleOut[2] = { }, g_crawlSearchCm[2] = { };

    struct LowLeg {
      bool      plantHas = false, swinging = false;   // PL+0x70, +0x71
      VrVector3 plant = { }, start = { }, goal = { };
      float     elapsed = 0.0f, duration = 0.3f;
      bool      prevHas = false;
      VrVector3 prevPole = { }, prevAnkle = { }, prevFoot = { }, prevKnee = { };
    };

    struct LowState {
      bool      modeA = false;        // S[8]
      float     armA = 0.0f;          // S[0xC]
      float     fastFor = 0.0f;       // S[0x14]
      float     weightA = 0.0f;       // S[0x18]
      float     crouch = 0.0f;        // S[0x24]
      float     trunk = 0.0f;         // S[0x28]
      float     cooldown = 0.0f;      // S[0x560]
      float     kneel = 0.0f;         // S[0x578]
      float     hipsUpFor = 0.0f;     // S[0x57C]
      float     rise = 0.0f;          // S[0x580]
      float     stillFor = 0.0f;      // S[0x584]
      float     heading = 0.0f;       // S[0x570]
      bool      headingHas = false;   // S[0x574]
      float     getUp = 0.0f;         // S[0x5AC]
      float     settledFor = 0.0f;    // S[0x5EC]
      float     headVz = 0.0f;        // S[0x5F0] m/s
      float     headZ = 0.0f;         // S[0x5F4]
      bool      headHas = false;      // S[0x5F8]
      bool      crawl = false;        // S[0x550]
      float     movingFor = 0.0f, quietFor = 0.0f;   // S[0x554], S[0x558]
      float     crawlBlend = 0.0f;    // S[0x888]
      float     speedFactor = 0.0f;   // S[0x88C]
      float     distance = 0.0f;      // S[0x55C]
      VrVector3 velocity = { };       // S[0xF0] game units a second, across
      VrVector3 lastRoot = { };
      bool      rootHas = false;
      LowLeg    leg[2];
    };

    LowState g_low;
    // 10/11: lying down by the right stick, and the legs' way kept from when it began
    bool      g_stickLie = false;
    // 10/11: lying (the weight past a half), for the arms (their shoulders the body's however far from the game's)
    bool      g_lyingNow = false;
    bool      g_stickLieHasLegs = false;
    VrVector3 g_stickLieLegs = { };
    VrVector3 g_standingLegs = { };

    // 26/10: its shoulder joints, for the first-person arms
    bool      g_hasShoulders = false;
    VrVector3 g_shoulders[2] = { };

    // 26/10: the body's own right hand shown: the layer's first-person arms and right hand (the root's children so
    // named, the weapon and the Pip-Boy glove apart) not drawn in that pass, their flags put back after it
    bool g_ownRightHand = false;
    constexpr const char* FirstPersonHidden[] = { "UpperBody", "RightHand", "LeftHand" };
    uintptr_t g_fpHidden[8] = { };
    uint32_t  g_fpFlags[8]  = { };
    uint32_t  g_fpHiddenCount = 0;

    using ObjectUpdateFn = void (__fastcall*)(uintptr_t object, void* unused, void* updateData);

    struct ZeroUpdateData {
      uint8_t bytes[24] = { };
    };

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

    const char* name(uintptr_t node) {
      return read<const char*>(node, VrGame::ObjectName);
    }

    VrVector3 position(uintptr_t node) { return read<VrVector3>(node, VrGame::ObjectWorldTranslation); }
    VrGameRotation rotation(uintptr_t node) { return read<VrGameRotation>(node, VrGame::ObjectWorldRotation); }

    // 10/11 (the crash at 20:47 in Havok's step, reading 0x78, another player's character posed): his character is posed
    // without the game's update, which also moves the ragdoll's collision objects (let go of meanwhile, as Havok's threads
    // read them): each world transform under the node worked out from its parent's, nothing else touched
    bool g_manualRefresh = false;

    void manualWorld(uintptr_t top) {
      vrVisitGameObjects(top, 32, [] (uintptr_t node, uint32_t) {
        uintptr_t parent = read<uintptr_t>(node, VrGame::ObjectParent);

        if (!parent)
          return;

        VrGameRotation parentRotation = rotation(parent);
        float parentScale = read<float>(parent, VrGame::ObjectWorldScale);
        VrVector3 local = read<VrVector3>(node, VrGame::ObjectLocalTranslation);
        write(node, VrGame::ObjectWorldRotation, parentRotation * read<VrGameRotation>(node, VrGame::ObjectLocalRotation));
        write(node, VrGame::ObjectWorldTranslation, position(parent) + (parentRotation * local) * parentScale);
        write(node, VrGame::ObjectWorldScale, parentScale * read<float>(node, VrGame::ObjectLocalScale));
      });
    }

    void refresh(uintptr_t node) {
      if (g_manualRefresh) {
        manualWorld(node);
        return;
      }

      ZeroUpdateData data;
      reinterpret_cast<ObjectUpdateFn>(VrGame::ObjectUpdate)(node, nullptr, &data);
    }

    // A node's world rotation and translation set through its parent
    void setWorld(uintptr_t node, const VrGameRotation& worldRotation, const VrVector3* worldTranslation) {
      uintptr_t parent = read<uintptr_t>(node, VrGame::ObjectParent);
      VrGameRotation parentRotation;
      VrVector3 parentTranslation = { };
      float parentScale = 1.0f;

      if (parent) {
        parentRotation    = rotation(parent);
        parentTranslation = position(parent);
        parentScale       = read<float>(parent, VrGame::ObjectWorldScale);
        parentScale       = parentScale > 1e-6f ? parentScale : 1.0f;
      }

      write(node, VrGame::ObjectLocalRotation, vrTranspose(parentRotation) * worldRotation);

      if (worldTranslation)
        write(node, VrGame::ObjectLocalTranslation, (vrTranspose(parentRotation) * (*worldTranslation - parentTranslation)) * (1.0f / parentScale));
    }

    VrVector3 unit(const VrVector3& v, const VrVector3& fallback) {
      float length = vrLength(v);
      return length > 1e-5f ? v * (1.0f / length) : fallback;
    }

    // 02/11: a frame from a way ahead and a way up: its axes ahead, to the left, up (as columns)
    VrGameRotation frameOf(const VrVector3& ahead, const VrVector3& upWay) {
      VrVector3 x = unit(ahead, VrVector3 { 0.0f, 1.0f, 0.0f });
      VrVector3 z = unit(upWay - x * vrDot(upWay, x), VrVector3 { 0.0f, 0.0f, 1.0f });
      VrVector3 y = { z.y * x.z - z.z * x.y, z.z * x.x - z.x * x.z, z.x * x.y - z.y * x.x };
      VrGameRotation r;

      for (uint32_t i = 0; i < 3; i++) {
        r.m[i][0] = (&x.x)[i];
        r.m[i][1] = (&y.x)[i];
        r.m[i][2] = (&z.x)[i];
      }

      return r;
    }

    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    // Turned about the vertical by a heading's change (the heading grows clockwise, from north towards east)
    VrGameRotation headingTurn(float angle) {
      float s = std::sin(angle);
      float c = std::cos(angle);
      VrGameRotation r;
      r.m[0][0] = c;  r.m[0][1] = s;  r.m[0][2] = 0.0f;
      r.m[1][0] = -s; r.m[1][1] = c;  r.m[1][2] = 0.0f;
      r.m[2][0] = 0.0f; r.m[2][1] = 0.0f; r.m[2][2] = 1.0f;
      return r;
    }

    // A bone turned (in the world) so that one way of it goes the other way
    bool finite(const VrVector3& v) {
      return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    void aim(uintptr_t bone, const VrVector3& from, const VrVector3& to) {
      if (!finite(from) || !finite(to) || vrLength(from) < 1e-3f || vrLength(to) < 1e-3f)
        return;

      VrGameRotation turn = vrComputeRotationBetween(from, to);

      for (const auto& row : turn.m) {
        if (!std::isfinite(row[0]) || !std::isfinite(row[1]) || !std::isfinite(row[2]))
          return;
      }

      setWorld(bone, turn * rotation(bone), nullptr);
      refresh(bone);
    }

    // Two bones (a thigh and its calf, an upper arm and its forearm) bent so that the end reaches the target, the
    // joint bending towards the pole; the target is clamped to the chain's reach
    void reach(uintptr_t upper, uintptr_t lower, uintptr_t end, const VrVector3& target, const VrVector3& pole) {
      VrVector3 a = position(upper), b = position(lower), c = position(end);
      float l1 = vrLength(b - a), l2 = vrLength(c - b);

      if (l1 < 1.0f || l2 < 1.0f)
        return;

      VrVector3 way = target - a;
      float d = std::clamp(vrLength(way), std::abs(l1 - l2) + 0.5f, l1 + l2 - 0.05f);
      VrVector3 dir = unit(way, unit(c - a, { 0.0f, 0.0f, -1.0f }));
      VrVector3 side = unit(pole - dir * vrDot(pole, dir), unit(b - a - dir * vrDot(b - a, dir), { 0.0f, 1.0f, 0.0f }));
      float cosine = std::clamp((l1 * l1 + d * d - l2 * l2) / (2.0f * l1 * d), -1.0f, 1.0f);
      VrVector3 joint = a + dir * (l1 * cosine) + side * (l1 * std::sqrt(1.0f - cosine * cosine));

      aim(upper, b - a, joint - a);
      VrVector3 b2 = position(lower), c2 = position(end);
      aim(lower, c2 - b2, (a + dir * d) - b2);
    }

    // 04/12 d: a turn by \p angle (radians) about the unit \p axis (right hand)
    VrGameRotation axisTurn(const VrVector3& axis, float angle) {
      float sn = std::sin(angle), cs = std::cos(angle), t = 1.0f - cs;
      VrGameRotation r;
      r.m[0][0] = cs + axis.x * axis.x * t;          r.m[0][1] = axis.x * axis.y * t - axis.z * sn; r.m[0][2] = axis.x * axis.z * t + axis.y * sn;
      r.m[1][0] = axis.y * axis.x * t + axis.z * sn; r.m[1][1] = cs + axis.y * axis.y * t;          r.m[1][2] = axis.y * axis.z * t - axis.x * sn;
      r.m[2][0] = axis.z * axis.x * t - axis.y * sn; r.m[2][1] = axis.z * axis.y * t + axis.x * sn; r.m[2][2] = cs + axis.z * axis.z * t;
      return r;
    }

    // 07/11: the land's height under a point (TES::GetLandHeightAt 0x004572E0, __thiscall on the TES 0x011DEA10: the
    // point, the height; false where no land is loaded, inside), the game's own call as its movers make it
    bool landHeight(const VrVector3& at, float& height) {
      constexpr uintptr_t TesSingleton    = 0x011DEA10;
      constexpr uintptr_t GetLandHeightAt = 0x004572E0;
      static const uint8_t Prologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x89, 0x4D, 0xF0 };
      static const bool callable = VrGameMemory::matches(GetLandHeightAt, Prologue, sizeof(Prologue));
      uintptr_t tes = callable && VrGameMemory::readable(TesSingleton, 4) ? read<uintptr_t>(TesSingleton, 0) : 0;

      if (!tes)
        return false;

      float found = 0.0f;
      bool  has   = (reinterpret_cast<uint32_t (__fastcall*)(uintptr_t, void*, const VrVector3*, float*)>(GetLandHeightAt)(
        tes, nullptr, &at, &found) & 0xFF) != 0;

      if (!has || !std::isfinite(found))
        return false;

      height = found;
      return true;
    }

    // A bone moved out along the way from its parent (its local translation scaled): the skin between stretches
    void lengthen(uintptr_t bone, float factor) {
      write(bone, VrGame::ObjectLocalTranslation, read<VrVector3>(bone, VrGame::ObjectLocalTranslation) * factor);
      refresh(bone);
    }

    // An arm stretched by a factor: its forearm and its hand moved out along their bones
    void stretch(uintptr_t upper, uintptr_t lower, uintptr_t end, float factor) {
      (void)upper;
      lengthen(lower, factor);
      lengthen(end, factor);
    }

    bool startsWith(const char* text, const char* prefix) {
      return text && std::strncmp(text, prefix, std::strlen(prefix)) == 0;
    }

  }


  void vrSetBodyBehind(float metres) {
    g_behind = std::clamp(metres, 0.0f, 0.4f);
  }


  void vrSetViewAbove(float metres) {
    float value = std::isfinite(metres) ? std::clamp(metres, -0.10f, 0.40f) : 0.0f;

    if (std::abs(value - g_viewAbove) > 1e-4f)
      Logger::info(str::format("VR: Body: the view above the body ", value * 100.0f, " cm (the menu's Visão acima do corpo): the drawn body's neck ", value * 100.0f, " cm lower under the eyes, standing or crouched"));

    g_viewAbove = value;
  }


  namespace {
    // 30/11 (d3d9.vrBodyChainRest): the mod's H4W* nodes between the pelvis and the arms / head put at rest for our drawing
    bool  g_chainRest     = true;
    float g_squaredRaw    = 0.0f;   // the chest squaring's angle before its clamp (the log)
    bool  g_chainSeatWas  = false;
    float g_chainWindow   = 0.0f;   // seconds left of the 2-second lines after a seat
    float g_chainLogWait  = 0.0f;
    uint32_t g_chainLines = 0;
  }


  void vrSetBodyChainRest(bool on) {
    g_chainRest = on;
    Logger::info(on ? "VR: Body: nodes inserted between the pelvis and the arms / head (the Warthog mod's H4W*) put at rest for our drawing on foot (d3d9.vrBodyChainRest)"
                    : "VR: Body: inserted nodes on the upper body left as the game has them (d3d9.vrBodyChainRest = False)");
  }


  void vrSetBodyNoWeaponAnims(bool on) {
    g_noWeaponAnims = on;
    Logger::info(on ? "VR: Body: the game's weapon animations (equip, aim, attack, two hands) left off the upper body in first person: its pose with no weapon out kept (MODWVR's; d3d9.vrBodyNoWeaponAnims)"
                    : "VR: Body: the game's weapon animations on the body as before (d3d9.vrBodyNoWeaponAnims = False)");
  }


  namespace {
    // 01/12 (MODWVR 1.2's torso-yaw controller, his solver 0x108302f0 at 0x10834492..0x10834b11; modwvr12-corpo.md §2.2). PROVEN numbers:
    // 85 deg hard limit (x12, hold 3 s), cap 1.75 rad/s (6 with both arms out), w eased over 0.06 s, |w| <= 7 rad/s; modes in his order:
    // fast (both hands > 0.45 m from the chest, gain 20), arms hanging (normal to the hand line, > 4 deg off, accepted, gain 6), hands ahead
    // (held 0.15 s past 15 deg, reset under 3, accepted, head pitch < 25 deg, gain 6), re-centre (looking > 25 deg away 1.5 s with the head
    // level < 15 deg and turning < 60 deg/s, latched until under 23 deg, target 20 deg short of the head, gain 4), else hold.
    // Accept test 0x1082eff0: |ref - c| + min(5 deg, |c - Y| / 2) < |ref - Y| (ref = the hands' direction), also against the head when level and
    // still; always while the 85 deg hold lasts. NOT ported (identities UNPROVEN in the spec): his modes 2, 4 and 6 and the head-rate feed-forward.
    // Ours: the hands' midpoint / chest point are our chestAt (15 cm behind the eyes); the head rate filtered over 0.05 s; the stick's turn turns
    // the torso rigidly (his solver works in the play space, so a stick turn never moves it there either)
    bool  g_turnModwvr = false;
    // 06/12 (the 060003 session, MARK #2 / #3 after the Warthog's turret: 'Body turn: head -44.8 deg, torso 40.3 deg, off -85.2 deg ... mode limit
    // ... head rate -1000.98 deg/s', then 'mode hold' at 85 deg off for ~6 s: the exit turned the view's heading 85 deg in one frame, the torso
    // stayed, the 85 deg limit only pushed it to the limit and the re-centre waits for a level head (he looked down, pitch 54): his body
    // twisted 60-86 deg off his head): a jump of the view's heading over 45 deg in one frame (not the stick's, it is taken apart) turns the
    // torso with it (d3d9.vrBodyTurnSnapReset)
    bool  g_turnSnapReset = true;
    uint32_t g_turnSnaps = 0;
    float g_turnHard = 85.0f, g_turnMax = 100.0f, g_turnRecSec = 1.5f, g_turnRecDeg = 25.0f, g_turnShort = 20.0f;

    struct BodyTurn {
      bool  init = false;
      float Y = 0.0f, w = 0.0f;
      float handsHold = 0.0f, farT = 0.0f, hold85 = 0.0f;
      bool  latch = false, handsOn = false;
      float prevH = 0.0f, rate = 0.0f;
      float ref = 0.0f;
      bool  refInit = false;
      const char* mode = "reset";
      float target = 0.0f, gain = 0.0f;
      float logT = 0.0f, diagT = 0.0f;
      const char* lastMode = "";
      uint32_t recentres = 0, limits = 0, leads = 0;
    } g_bt;

    float btWrap(float a) {
      return std::remainder(a, 6.2831853f);
    }

    // One step; game heading sign (forward (sin h, cos h)), radians; hands in game units
    float bodyTurnStep(float H, float pitch, float dt, float stick, bool has0, bool has1, const VrVector3& h0, const VrVector3& h1,
        const VrVector3& chest, const VrVector3& eyes, float u) {
      constexpr float Deg = 0.017453293f;
      BodyTurn& b = g_bt;

      if (!b.init) {
        b = BodyTurn();
        b.init  = true;
        b.Y     = H;
        b.prevH = H;
        b.mode  = "reset";
        Logger::info(str::format("VR: Body turn: torso heading set to the head's (", H / Deg, " deg)"));
        return b.Y;
      }

      dt = std::clamp(dt, 0.0f, 0.1f);
      b.Y     = btWrap(b.Y + stick);
      b.prevH = btWrap(b.prevH + stick);

      if (g_turnSnapReset && std::abs(btWrap(H - b.prevH)) > 45.0f * Deg) {
        float jump = btWrap(H - b.prevH);
        b.Y = btWrap(b.Y + jump);
        b.prevH = H;
        b.rate = 0.0f;
        b.w = 0.0f;
        b.hold85 = 0.0f;
        b.farT = 0.0f;
        b.latch = false;

        if (g_turnSnaps++ < 60)
          Logger::info(str::format("VR: Body turn: the view's heading jumped ", jump / Deg, " deg in one frame (an exit / a teleport, not a head turn): the torso turned with it, now ",
            btWrap(H - b.Y) / Deg, " deg off the head (d3d9.vrBodyTurnSnapReset)"));

        return b.Y;
      }
      float r = dt > 1e-4f ? btWrap(H - b.prevH) / dt : 0.0f;
      b.prevH = H;
      b.rate += (r - b.rate) * std::min(1.0f, dt / 0.05f);
      float D = btWrap(H - b.Y);
      b.hold85 = std::max(0.0f, b.hold85 - dt);

      bool both = has0 && has1;
      VrVector3 mid = (h0 + h1) * 0.5f - chest;
      float midFlat = std::hypot(mid.x, mid.y) / u, midUp = mid.z / u;
      float t84 = std::atan2(mid.x, mid.y);
      auto flatLen = [] (const VrVector3& v) { return std::hypot(v.x, v.y); };

      bool fast = both && vrLength(h0 - chest) / u > 0.45f && vrLength(h1 - chest) / u > 0.45f;
      VrVector3 line = h1 - h0;
      float tc8 = std::atan2(-line.y, line.x);
      bool hanging = both && h0.z < eyes.z - 0.3f * u && h1.z < eyes.z - 0.3f * u && flatLen(line) > 0.15f * u
        && std::abs(flatLen(h0 - chest) - flatLen(h1 - chest)) < 0.08f * u && std::abs(h0.z - h1.z) < 0.08f * u
        && flatLen(h0 - chest) < 0.45f * u && flatLen(h1 - chest) < 0.45f * u;
      b.handsOn = both && midFlat > 0.3f && std::abs(midUp) < (b.handsOn ? 0.5f : 0.4f);

      if (both && midFlat > 0.05f) {
        if (!b.refInit)
          b.ref = t84;

        b.refInit = true;
        b.ref = btWrap(b.ref + btWrap(t84 - b.ref) * std::min(1.0f, dt / 0.1f));
      } else {
        b.ref = H;
        b.refInit = false;
      }

      bool level = std::abs(pitch) < 15.0f * Deg && std::abs(b.rate) < 20.0f * Deg;

      auto accept = [&] (float c) {
        if (b.hold85 > 0.0f)
          return true;

        float m = std::min(5.0f * Deg, std::abs(btWrap(c - b.Y)) * 0.5f);
        return std::abs(btWrap(b.ref - c)) + m < std::abs(btWrap(b.ref - b.Y))
          || (level && std::abs(btWrap(H - c)) + m < std::abs(btWrap(H - b.Y)));
      };

      if (std::abs(D) > g_turnRecDeg * Deg && std::abs(pitch) < 15.0f * Deg && std::abs(b.rate) < 60.0f * Deg)
        b.farT += dt;
      else if (std::abs(D) <= g_turnRecDeg * Deg)
        b.farT = 0.0f;

      if (!b.latch && b.farT > g_turnRecSec) {
        b.latch = true;
        b.recentres++;
        Logger::info(str::format("VR: Body turn: re-centre after ", g_turnRecSec, " s at ", D / Deg, " deg off (target the head - ", g_turnShort, " deg)"));
      }

      if (b.latch && std::abs(D) <= 23.0f * Deg) {
        b.latch = false;
        b.farT = 0.0f;
      }

      if (b.handsOn) {
        float o = std::abs(btWrap(t84 - b.Y));

        if (o > 15.0f * Deg)
          b.handsHold += dt;
        else if (o < 3.0f * Deg)
          b.handsHold = 0.0f;
      } else {
        b.handsHold = 0.0f;
      }

      b.target = b.Y;
      b.gain   = 0.0f;
      b.mode   = "hold";
      bool isFast = false;

      if (fast) {
        b.target = t84;
        b.gain   = 20.0f;
        b.mode   = "fast";
        isFast   = true;
      } else if (hanging) {
        if (std::abs(btWrap(tc8 - b.Y)) > 4.0f * Deg && accept(tc8)) {
          b.target = tc8;
          b.gain   = 6.0f;
          b.mode   = "hanging";
        }
      } else if (b.handsOn) {
        if (b.handsHold > 0.15f && accept(t84) && std::abs(pitch) < 25.0f * Deg) {
          if (std::strcmp(b.lastMode, "hands") != 0) {
            b.leads++;
            Logger::info(str::format("VR: Body turn: hands lead (held ", b.handsHold, " s, ", btWrap(t84 - b.Y) / Deg, " deg)"));
          }

          b.target = t84;
          b.gain   = 6.0f;
          b.mode   = "hands";
        }
      } else if (b.latch && std::abs(D) > 23.0f * Deg) {
        b.target = btWrap(H - (D > 0.0f ? 1.0f : -1.0f) * g_turnShort * Deg);
        b.gain   = 4.0f;
        b.mode   = "recentre";
      }

      float cap = isFast ? 6.0f : g_turnMax * Deg;
      float ws  = std::clamp(btWrap(b.target - b.Y) * b.gain, -cap, cap);

      if (std::abs(D) > g_turnHard * Deg) {
        ws += (D - (D > 0.0f ? 1.0f : -1.0f) * g_turnHard * Deg) * 12.0f;
        b.hold85 = 3.0f;

        if (std::strcmp(b.lastMode, "limit") != 0) {
          b.limits++;
          Logger::info(str::format("VR: Body turn: ", g_turnHard, " deg limit pushing (", D / Deg, " deg)"));
        }

        b.mode = "limit";
      }

      if (dt > 0.0f) {
        float a = std::clamp(dt / 0.06f, 0.0f, 1.0f);
        b.w += (std::clamp(ws, -7.0f, 7.0f) - b.w) * a;
        b.Y = btWrap(b.Y + b.w * dt);
      }

      // The log: every 0.5 s while it turns (> 2 deg/s) or the mode changed, else every 5 s
      b.logT += dt;
      bool changed = std::strcmp(b.mode, b.lastMode) != 0;

      if (changed || (std::abs(b.w) > 2.0f * Deg && b.logT >= 0.5f) || b.logT >= 5.0f) {
        b.logT = 0.0f;
        static uint32_t lines = 0;

        if (++lines <= 400 || lines % 50 == 0)
          Logger::info(str::format("VR: Body turn: head ", H / Deg, " deg, torso ", b.Y / Deg, " deg, off ", btWrap(H - b.Y) / Deg, " deg, w ", b.w / Deg,
            " deg/s, mode ", b.mode, ", target ", b.target / Deg, " deg, gain ", b.gain, ", stick ", stick / Deg, " deg, head rate ", b.rate / Deg, " deg/s"));
      }

      b.lastMode = b.mode;
      return b.Y;
    }
  }


  namespace {
    // 01/12 (MODWVR 1.2 stage 2): the pelvis heading P (game sign) and the planted feet (world, game units)
    bool g_legSteps = false;

    struct LegState {
      bool      has = false;
      float     P = 0.0f, prevP = 0.0f, rate = 0.0f;
      bool      planted[2] = { };
      VrVector3 at[2] = { };
      float     yaw[2] = { };
      bool      swing[2] = { };
      float     t[2] = { };
      VrVector3 from[2] = { };
      float     fromYaw[2] = { };
      float     logT = 0.0f, proofT = 0.0f;
      uint32_t  steps = 0;
      float     prevHead = 0.0f;
      float     stick = 0.0f;   // 02/12: this frame's turn by the stick (the planted feet turned with it in the legs' block)
    } g_legs;

    float smooth01(float x) {
      x = std::clamp(x, 0.0f, 1.0f);
      return x * x * (3.0f - 2.0f * x);
    }

    // 02/12 (user: "the legs' delay walking and jumping, the wrong frames, fighting an animation?"; log 6307-pernas: "the legs turn with the body
    // again" 313 times alternating with "pelvis heading set to the torso's", 1-2 lines apart): legSteps needed !airborne, and airborne was the root's
    // vertical speed over 1.5 m/s in ONE frame (no ground test, no time): sprinting up a slope (1.5-1.8 m/s up) and the climb's pulls crossed it
    // frame by frame ("Body neck ... in the air" next to each switch); each switch turned the legs from P to the torso's heading and back (P set
    // again, the planted feet dropped) and cut the feet's IK on and off (with the neck lock the body hangs from the eyes: the feet popped from the
    // ground to the animation's place). Now (d3d9.vrBodyAirFilter): the game's own character controller says it (+0x3F0, vr_climb.cpp: 0 ground,
    // 1 jumping, 2 in the air): jumping at once, in the air after g_airDelay s, back on the ground at once; a climb's hold counts as the air
    bool  g_airFilter = true;
    float g_airDelay  = 0.15f;
    bool  g_legBlend  = true;
    bool  g_walkRoot  = true;
    bool  g_legStick  = true;
    bool  g_climbingNow = false;
    DWORD g_climbingTick = 0;

    struct AirState {
      bool      air = false;
      float     offFor = 0.0f, airFor = 0.0f;
      int32_t   lastState = -2;
      bool      lastRaw = false;
      float     logT = 0.0f;
      uint32_t  states[5] = { };   // frames: ground, jumping, in the air, another state, not read
      uint32_t  stateChanges = 0, airSwitches = 0, rawSwitches = 0, climbFrames = 0, modeSwitches = 0, walkSwitches = 0, frames = 0;
      uint32_t  lines = 0, sumLines = 0, modeLines = 0;
      // the feet's IK weight (1 on the ground, faded out in the air and back in on landing) and the last ground targets (x y from the root, z world)
      float     ikW = 1.0f;
      bool      hasTarget = false;
      VrVector3 target[2] = { };
      // the legs' heading as drawn last frame, and the blend after a change of who gives it (0 the torso's, 1 the pelvis P)
      bool      drawnHas = false;
      DWORD     drawnTick = 0;
      float     drawn = 0.0f;
      float     blendT = 0.0f;
      int32_t   source = -1;
      bool      walking = false;
    } g_air;

    // The player's character controller's state (the process +0x68, high +0x28 <= 1, controller +0x138, its state now +0x3F0; vr_climb.cpp), -1 unread
    int32_t controllerState(uintptr_t object) {
      if (!object || !VrGameMemory::readable(object + 0x68, 4))
        return -1;

      uintptr_t process = read<uintptr_t>(object, 0x68);

      if (!process || !VrGameMemory::readable(process + 0x28, 1) || read<uint8_t>(process, 0x28) > 1 || !VrGameMemory::readable(process + 0x138, 4))
        return -1;

      uintptr_t control = read<uintptr_t>(process, 0x138);

      if (!control || !VrGameMemory::readable(control + 0x3F0, 4))
        return -1;

      uint32_t s = read<uint32_t>(control, 0x3F0);
      return s <= 6 ? int32_t(s) : -1;
    }

    // In the air for the legs this frame (rawAir: the old one-frame vertical speed test; vertical: that speed, m/s)
    bool legsAirStep(uintptr_t object, bool rawAir, float vertical, float dt) {
      AirState& A = g_air;
      dt = std::clamp(dt, 0.0f, 0.1f);
      int32_t s = controllerState(object);
      bool climbing = g_climbingNow && GetTickCount() - g_climbingTick < 300;
      bool off  = s >= 0 ? (s == 1 || s == 2) : rawAir;
      bool jump = s == 1;
      off = off || climbing;
      A.offFor = off ? A.offFor + dt : 0.0f;
      bool was = A.air;
      A.air = off && (jump || A.offFor + 1e-4f >= g_airDelay);

      A.frames++;
      A.states[s < 0 ? 4 : s <= 2 ? s : 3]++;

      if (A.lastState != -2 && s != A.lastState)
        A.stateChanges++;

      A.lastState = s;

      if (rawAir != A.lastRaw)
        A.rawSwitches++;

      A.lastRaw = rawAir;
      A.climbFrames += climbing ? 1 : 0;

      if (A.air != was) {
        A.airSwitches++;

        if (++A.lines <= 300 || A.lines % 50 == 0)
          Logger::info(A.air
            ? str::format("VR: Legs: in the air (", climbing ? "a climb's hold" : s == 1 ? "the game's controller jumping" : s == 2
                ? str::format("the game's controller in the air ", A.offFor, " s") : std::string("no controller: the root's vertical speed"),
                ", vertical ", vertical, " m/s): the game's animation has the legs, their IK faded out over 0.1 s")
            : str::format("VR: Legs: on the ground again after ", A.airFor, " s in the air (controller state ", s, ", vertical ", vertical,
                " m/s): the feet's IK back over 0.1 s"));
      }

      A.airFor = A.air ? A.airFor + dt : 0.0f;
      return A.air;
    }

    // Every 5 s, when anything moved: the controller's states, our switches, what the old test would have done
    void legsAirSummary(float dt) {
      AirState& A = g_air;
      A.logT += std::clamp(dt, 0.0f, 0.1f);

      if (A.logT < 5.0f)
        return;

      if ((A.airSwitches || A.stateChanges || A.modeSwitches || A.climbFrames) && (++A.sumLines <= 400 || A.sumLines % 20 == 0))
        Logger::info(str::format("VR: Legs: 5 s: controller frames ground ", A.states[0], " / jumping ", A.states[1], " / in the air ", A.states[2],
          " / other ", A.states[3], " / unread ", A.states[4], ", its changes ", A.stateChanges, "; our in-air switches ", A.airSwitches,
          " (the old one-frame test: ", A.rawSwitches, "), climbing frames ", A.climbFrames, ", legs' mode switches ", A.modeSwitches,
          ", walking/standing switches ", A.walkSwitches, " (", A.frames, " frames; d3d9.vrBodyAirFilter ", g_airFilter ? "on" : "off", ")"));

      A.logT = 0.0f;
      std::memset(A.states, 0, sizeof(A.states));
      A.stateChanges = A.airSwitches = A.rawSwitches = A.climbFrames = A.modeSwitches = A.walkSwitches = A.frames = 0;
    }
  }

  void vrSetBodyLegsTune(bool airFilter, float airDelay, bool legBlend, bool walkRoot, bool stickTurn) {
    g_airFilter = airFilter;
    g_airDelay  = std::clamp(airDelay, 0.0f, 1.0f);
    g_legBlend  = legBlend;
    g_walkRoot  = walkRoot;
    g_legStick  = stickTurn;
    Logger::info(str::format("VR: Legs: in the air from the game's character controller (jumping at once, in the air after ", g_airDelay,
      " s, a climb too) ", airFilter ? "ON" : "off (the root's vertical speed in one frame)", " (d3d9.vrBodyAirFilter / vrBodyAirDelay); the pelvis heading kept and the legs blended ",
      "across modes, IK faded 0.1 s at takeoff and landing ", legBlend ? "ON" : "off", " (d3d9.vrBodyLegBlend); walking, the legs along the game's heading ",
      walkRoot ? "ON" : "off", " (d3d9.vrBodyLegsFollowWalk); the stick turns the pelvis and the planted feet ", stickTurn ? "ON" : "off", " (d3d9.vrBodyLegsStickTurn)"));
  }

  void vrBodySetClimbing(bool climbing) {
    g_climbingNow  = climbing;
    g_climbingTick = GetTickCount();
  }


  namespace {
    bool g_neckLock = false;
  }

  void vrSetBodyNeckLock(bool on, const char* by) {
    g_neckLock = on;
    Logger::info(on ? str::format("VR: Body neck: locked to the eyes on foot (no ease, raised and lowered, in falls too; the legs take the ground) (", by, ")")
                    : str::format("VR: Body neck: as before (lowered only, eased 0.08 s, the game's height in the air) (", by, ")"));
  }

  bool vrBodyNeckLock() {
    return g_neckLock;
  }


  void vrSetBodyLegSteps(bool on, const char* by) {
    g_legSteps = on;
    g_legs.has = false;
    Logger::info(on ? str::format("VR: Legs: MODWVR 1.2 pelvis and steps ON (pelvis 35 deg behind the torso standing / 10 walking, walking eased 0.35 s; feet planted standing, a step at ",
      "(35 - 15 x turnW) deg of foot yaw or 0.15 x leg of distance, 0.3 s, lift 0.045 x leg; needs d3d9.vrBodyTurnModwvr) (", by, ")")
      : str::format("VR: Legs: the legs turn with the body as before (", by, ")"));
  }

  bool vrBodyLegSteps() {
    return g_legSteps;
  }


  void vrSetBodyTurnModwvr(bool on, const char* by) {
    g_turnModwvr = on;
    g_bt.init = false;
    Logger::info(on ? str::format("VR: Body turn: MODWVR 1.2 torso yaw ON (hard ", g_turnHard, " deg, cap ", g_turnMax, " deg/s, re-centre ", g_turnRecDeg, " deg / ",
      g_turnRecSec, " s, stop ", g_turnShort, " deg short, hands 15 deg / 0.15 s, no head twist; legs still turn with the body) (", by, ")")
      : str::format("VR: Body turn: our heading as before (", by, ")"));
  }

  bool vrBodyTurnModwvr() {
    return g_turnModwvr;
  }


  void vrSetBodyTurnSnapReset(bool on) {
    g_turnSnapReset = on;
    Logger::info(str::format("VR: Body turn: d3d9.vrBodyTurnSnapReset ", on ? "on" : "off", " (the view's heading jumping over 45 deg in one frame, an exit or a teleport, turns the torso with it)"));
  }

  void vrSetBodyTurnModwvrTune(float hardDeg, float maxDegS, float recentreSec, float recentreDeg, float stopShortDeg) {
    g_turnHard   = std::clamp(hardDeg, 30.0f, 170.0f);
    g_turnMax    = std::clamp(maxDegS, 10.0f, 400.0f);
    g_turnRecSec = std::clamp(recentreSec, 0.1f, 10.0f);
    g_turnRecDeg = std::clamp(recentreDeg, 5.0f, 80.0f);
    g_turnShort  = std::clamp(stopShortDeg, 0.0f, 60.0f);
  }


  void vrSetBodyFreeNeck(bool on) {
    g_freeNeck = on;
    Logger::info(on ? "VR: Body: free neck on (head never turns the body; hands/walk only)"
                    : "VR: Body: original heading (free neck off; Tactical Freelook extra turn removed)");
  }


  void vrSetBodyLieNeck(float degrees) {
    g_lieNeckDeg = std::clamp(degrees, 20.0f, 90.0f);
  }


  void vrSetLieCrawlSpeed(float metresPerSecond) {
    g_lieCrawlSpeed = std::clamp(metresPerSecond, 0.2f, 1.5f);
  }


  float vrLieCrawlSpeed() {
    return g_lieCrawlSpeed;
  }


  void vrBodySetPipBoy(bool open, bool wrist) {
    g_pipOpen  = open;
    g_pipWrist = wrist;
  }


  void vrSetBodyEnabled(bool enabled) {
    g_enabled = enabled;
    Logger::info(enabled ? "VR: Body: the player's body is shown under the headset (d3d9.vrBody)"
                         : "VR: Body: the player's body is not shown (d3d9.vrBody = False)");
  }


  bool vrBodyShoulder(uint32_t side, VrVector3& position) {
    if (!g_hasShoulders || side > 1)
      return false;

    position = g_shoulders[side];
    return true;
  }


  namespace {

    // 05/11 (user, prints: looking down, planes before the eyes; "when I turn my head some part of the body turns with it",
    // "a mesh over the game's real one"): the first-person model is the whole outfit or bare body, chest and legs too, tied
    // to the camera: a flat screen never looks there. While it is drawn, the bones that are not the arms' are gathered at
    // the shoulders, and the clavicles (the arms' start, the shoulders' top skinned to them) take the real body's pose, a
    // little smaller to stay under its skin: nothing of it is left to turn with the head. Only their world place changes,
    // which the skin reads: the arms, their children, were placed already and stay
    struct Gathered {
      uintptr_t      bone;
      float          scale;
      VrVector3      at;
      VrGameRotation turn;
    };

    constexpr float ClavicleUnderSkin = 0.94f;

    // Nothing worn: the root's upper part is named after the bare body's form, not an armor's (the log: "UpperBody 00000019"
    // against "UpperBody 0400885B"); armors carry the same cap meshes, so these tell it, not the meshes
    bool wearsNothing(uintptr_t root) {
      uintptr_t children = read<uintptr_t>(root, VrGame::NodeChildren);
      uint16_t  count    = read<uint16_t>(root, VrGame::NodeChildCount);

      for (uint32_t i = 0; children && i < std::min<uint32_t>(count, 64u); i++) {
        uintptr_t   child = read<uintptr_t>(children, 4 * i);
        const char* label = child ? name(child) : nullptr;

        if (label && !std::strcmp(label, "UpperBody 00000019"))
          return true;
      }

      return false;
    }

    constexpr const char* NotArms[] = { "Bip01 Pelvis", "Bip01 Spine", "Bip01 Spine1", "Bip01 Spine2", "Bip01 Neck", "Bip01 Neck1",
      "Bip01 Head", "Bip01 L Thigh", "Bip01 R Thigh", "Bip01 L Calf", "Bip01 R Calf", "Bip01 L Foot", "Bip01 R Foot",
      "Bip01 L Toe0", "Bip01 R Toe0" };

    Gathered g_gathered[18];
    uint32_t g_gatheredCount = 0;
    bool     g_loggedGathered = false;

  }


  bool vrFirstPersonDrawShift(VrVector3& shift);   // vr_weapon_hand.cpp


  void vrBodyNakedFirstPerson(bool begin) {
    if (!begin) {
      for (uint32_t i = 0; i < g_gatheredCount; i++) {
        write(g_gathered[i].bone, VrGame::ObjectWorldScale, g_gathered[i].scale);
        write(g_gathered[i].bone, VrGame::ObjectWorldTranslation, g_gathered[i].at);
        write(g_gathered[i].bone, VrGame::ObjectWorldRotation, g_gathered[i].turn);
      }

      g_gatheredCount = 0;
      return;
    }

    g_gatheredCount = 0;
    uintptr_t object = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? read<uintptr_t>(VrGame::Player, 0) : 0;
    uintptr_t first  = object ? read<uintptr_t>(object, VrGame::PlayerFirstPersonRoot) : 0;

    VrVector3 shift;

    if (!first || !g_shownRoot || !vrFirstPersonDrawShift(shift))
      return;

    uintptr_t clavicle[2] = { };
    uintptr_t bones[16] = { };
    uint32_t  count = 0;

    vrVisitGameObjects(first, 40, [&] (uintptr_t node, uint32_t) {
      const char* label = name(node);

      if (!label)
        return;

      if (!std::strcmp(label, "Bip01 L Clavicle"))
        clavicle[0] = node;
      else if (!std::strcmp(label, "Bip01 R Clavicle"))
        clavicle[1] = node;

      for (const char* bone : NotArms) {
        if (!std::strcmp(label, bone) && count < 16)
          bones[count++] = node;
      }
    });

    if (!clavicle[0] || !clavicle[1] || !count)
      return;

    auto keep = [] (uintptr_t bone) {
      g_gathered[g_gatheredCount++] = { bone, read<float>(bone, VrGame::ObjectWorldScale), read<VrVector3>(bone, VrGame::ObjectWorldTranslation),
        read<VrGameRotation>(bone, VrGame::ObjectWorldRotation) };
    };

    // The clavicles in the real body's pose, in the space the model is drawn in
    constexpr const char* ClavicleNames[2] = { "Bip01 L Clavicle", "Bip01 R Clavicle" };
    bool real = true;

    for (uint32_t i = 0; i < 2; i++) {
      uintptr_t own = vrFindGameObject(g_shownRoot, ClavicleNames[i], SkeletonDepth);
      VrVector3 at  = own ? read<VrVector3>(own, VrGame::ObjectWorldTranslation) - shift : VrVector3 { };

      if (!own || !finite(at)) {
        real = false;
        continue;
      }

      keep(clavicle[i]);
      write(clavicle[i], VrGame::ObjectWorldTranslation, at);
      write(clavicle[i], VrGame::ObjectWorldRotation, read<VrGameRotation>(own, VrGame::ObjectWorldRotation));
      write(clavicle[i], VrGame::ObjectWorldScale, read<float>(own, VrGame::ObjectWorldScale) * ClavicleUnderSkin);
    }

    VrVector3 shoulders = (read<VrVector3>(clavicle[0], VrGame::ObjectWorldTranslation)
                         + read<VrVector3>(clavicle[1], VrGame::ObjectWorldTranslation)) * 0.5f;

    for (uint32_t i = 0; i < count; i++) {
      keep(bones[i]);
      write(bones[i], VrGame::ObjectWorldScale, 0.0001f);
      write(bones[i], VrGame::ObjectWorldTranslation, shoulders);
    }

    if (!g_loggedGathered) {
      g_loggedGathered = true;
      Logger::info(str::format("VR: Body: first-person model: its ", count, " bones not of the arms gathered at the shoulders while it is drawn, the clavicles ",
        real ? "in the body's pose" : "NOT in the body's pose (not found)"));
    }

  }


  void vrBodyFirstPersonPass(bool begin) {
    // 04/12 h: a mount's head we shrank for this frame: still shrunk when the world was drawn? (vr_drivables, logged)
    if (begin)
      vrDrivablesMountHeadAtPass();

    // 13/11 (the seat diag): at the eye's first-person pass (after its world pass, where the body is drawn): the root still
    // shown and where it was posed? and the max alpha now
    if (begin && g_seatDiag.on && g_seatDiag.drawnFor != g_seatDiag.lines && g_seatDiag.drawLines < 40) {
      g_seatDiag.drawnFor = g_seatDiag.lines;
      g_seatDiag.drawLines++;
      uintptr_t player = VrGameMemory::readable(VrGame::Player, 4) ? read<uintptr_t>(VrGame::Player, 0) : 0;
      uintptr_t process = player ? read<uintptr_t>(player, VrGame::ActorProcess) : 0;
      float alpha = process && VrGameMemory::readable(process + 0x2B0, 4) ? read<float>(process, 0x2B0) : -1.0f;
      Logger::info(g_shownRoot ? str::format("VR: Body seat diag at the eye's first-person pass: the root ", (read<uint32_t>(g_shownRoot, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled)
                                   ? "CULLED (not drawn in the world pass)" : "shown", ", moved ", vrLength(position(g_shownRoot) - g_seatDiag.rootAt) / VrGameUnitsPerMetre,
                                   " m since posed, max alpha ", alpha)
                               : std::string("VR: Body seat diag at the eye's first-person pass: NO body root shown this frame (restored before the eyes?)"));
    }

    if (!g_shownRoot)
      return;

    uint32_t flags = read<uint32_t>(g_shownRoot, VrGame::ObjectFlags);
    write(g_shownRoot, VrGame::ObjectFlags, begin ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled));

    if (!begin) {
      for (uint32_t i = 0; i < g_fpHiddenCount; i++)
        write(g_fpHidden[i], VrGame::ObjectFlags, g_fpFlags[i]);

      g_fpHiddenCount = 0;
      return;
    }

    if (!g_ownRightHand)
      return;

    uintptr_t object = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? read<uintptr_t>(VrGame::Player, 0) : 0;
    uintptr_t first  = object ? read<uintptr_t>(object, VrGame::PlayerFirstPersonRoot) : 0;
    uintptr_t children = first ? read<uintptr_t>(first, VrGame::NodeChildren) : 0;
    uint16_t  count    = first ? read<uint16_t>(first, VrGame::NodeChildCount) : 0;

    for (uint32_t i = 0; children && i < std::min<uint32_t>(count, 64u) && g_fpHiddenCount < 8; i++) {
      uintptr_t child = read<uintptr_t>(children, 4 * i);
      const char* label = child ? name(child) : nullptr;

      for (const char* hidden : FirstPersonHidden) {
        if (startsWith(label, hidden)) {
          g_fpHidden[g_fpHiddenCount] = child;
          g_fpFlags[g_fpHiddenCount]  = read<uint32_t>(child, VrGame::ObjectFlags);
          write(child, VrGame::ObjectFlags, g_fpFlags[g_fpHiddenCount] | VrGame::ObjectFlagAppCulled);
          g_fpHiddenCount++;
          break;
        }
      }
    }
  }


  // 07/12 (vr_vis_holsters.cpp, the selfie view): the body's root posed for this frame's eyes (set by update, 0 after restore or not shown)
  uintptr_t vrBodyShownRoot() {
    return g_shownRoot;
  }

  // 07/12 b (Visible Holsters' selfie view, vr_vis_holsters.cpp): the head bone's world turn as the headset this frame (the hat's recipe
  // below), for the copy's head; the body's own head is never turned so (shrunk with the neck)
  namespace {
    bool           g_selfieHeadKnown = false;
    VrGameRotation g_selfieHead;
    VrVector3      g_selfieLook = { };
  }

  bool vrBodySelfieHead(VrGameRotation& head, VrVector3& look) {
    if (!g_selfieHeadKnown)
      return false;

    head = g_selfieHead;
    look = g_selfieLook;
    return true;
  }


  bool VrPlayerBody::resolve(uintptr_t root) {
    // 26/10 (crashes in ntdll's heap after getting out of BT, whose script swaps the armour): the game rebuilds the
    // body's parts under the same root when the equipment changes, freeing the old ones. The bones are found again
    // every frame, never kept: a kept one may be freed memory.
    bool fresh = root != m_root;
    m_root = root;

    if (fresh) {
      m_hasYaw = false;
      m_drop   = 0.0f;
      m_legsIk = false;
      m_landHas = false;
    }

    m_headWear.clear();
    m_hat = 0;
    bool all = true;

    for (uint32_t i = 0; i < BoneCount; i++) {
      m_bones[i] = vrFindGameObject(root, BoneNames[i], SkeletonDepth);
      all = all && m_bones[i];
    }

    // The head's wear and the face, among the root's children
    uintptr_t children = read<uintptr_t>(root, VrGame::NodeChildren);
    uint16_t  count    = read<uint16_t>(root, VrGame::NodeChildCount);

    // 02/11 (the hat not found by its name): the body's parts named in the log, each time they change
    {
      static uint32_t lastCount = 0xFFFFFFFF;
      static uint32_t logs = 0;

      if (count != lastCount && logs < 12) {
        lastCount = count;
        logs++;
        std::string names;

        for (uint32_t i = 0; children && i < std::min<uint32_t>(count, 64u); i++) {
          uintptr_t child = read<uintptr_t>(children, 4 * i);
          const char* label = child ? name(child) : nullptr;
          names += str::format(i ? ", " : "", label ? label : "?");
        }

        Logger::info(str::format("VR: Body: its parts (", count, "): ", names));
      }
    }

    for (uint32_t i = 0; children && i < std::min<uint32_t>(count, 64u); i++) {
      uintptr_t child = read<uintptr_t>(children, 4 * i);
      const char* label = child ? name(child) : nullptr;

      // 02/11 (user, a print: the hat's brim at the top of the view): the hat kept apart, shown at the real head
      // 02/11 (the log: "Headband 0400CEEC", the hat worn in the game's Headband slot): either slot
      // 02/11 (user: "remove the hat"): off again, the hat hidden with the head
      constexpr bool HatShown = false;

      if (HatShown && (startsWith(label, "Hat") || startsWith(label, "Headband"))) {
        m_hat = child;
        continue;
      }

      for (const char* wear : HeadWear) {
        if (startsWith(label, wear)) {
          m_headWear.push_back(child);
          break;
        }
      }
    }

    // 02/11 (user, a print: with the head at its size its teeth and hair showed): a hat worn, every mesh of the body
    // that is the head's only (skinned to the neck and the head alone, or hung under the head's bone) hidden, the
    // hat's own apart; the clothes go on below the neck too, so they stay
    if (m_hat && all) {
      uintptr_t headBone = m_bones[Head], neckBone = m_bones[Neck];
      auto under = [] (uintptr_t object, uintptr_t above) {
        for (uint32_t i = 0; object && i < 40; i++) {
          if (object == above)
            return true;

          object = read<uintptr_t>(object, VrGame::ObjectParent);
        }

        return false;
      };
      auto headPart = [&] (uintptr_t bone) { return bone == neckBone || under(bone, headBone); };
      uint32_t hidden = 0;

      vrVisitGameObjects(root, 24, [&] (uintptr_t object, uint32_t) {
        if (!VrGameMemory::readable(object, 4) || under(object, m_hat))
          return;

        uintptr_t table = read<uintptr_t>(object, 0);
        uintptr_t asGeometry = table && VrGameMemory::readable(table + 0x18, 4) ? read<uintptr_t>(table, 0x18) : 0;
        uintptr_t geometry = asGeometry ? reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(asGeometry)(object, nullptr) : 0;

        if (!geometry || !VrGameMemory::readable(geometry, 0xC0))
          return;

        bool head = under(geometry, headBone);
        uintptr_t skin = read<uintptr_t>(geometry, 0xBC);

        if (!head && skin && VrGameMemory::readable(skin, 0x18)) {
          uintptr_t data  = read<uintptr_t>(skin, 0x08);
          uintptr_t bones = read<uintptr_t>(skin, 0x14);
          uint32_t  count = data && VrGameMemory::readable(data, 0x48) ? read<uint32_t>(data, 0x44) : 0;

          if (count && count < 256 && bones && VrGameMemory::readable(bones, count * 4)) {
            head = true;

            for (uint32_t b = 0; b < count && head; b++)
              head = headPart(read<uintptr_t>(bones, b * 4));
          }
        }

        if (head) {
          m_headWear.push_back(geometry);
          hidden++;
        }
      });

      if (m_hatLogs < 3) {
        m_hatLogs++;
        Logger::info(str::format("VR: Body: a hat worn, shown at the real head; ", hidden, " of the head's own meshes hidden"));
      }
    }

    // 26/10: the body's own copy of the weapon (the layer's first-person one is held at the controller)
    if (uintptr_t weapon = vrFindGameObject(root, "Weapon", SkeletonDepth))
      m_headWear.push_back(weapon);

    if (!all && fresh && m_missingLogs++ < 3) {
      std::string missing;

      for (uint32_t i = 0; i < BoneCount; i++) {
        if (!m_bones[i])
          missing += std::string(missing.empty() ? "" : ", ") + BoneNames[i];
      }

      Logger::warn("VR: Body: the player's skeleton lacks " + missing + ", the body is not shown");
      m_bones[BoneCount - 1] = 0;
    } else if (all && fresh) {
      Logger::info(str::format("VR: Body: the player's third-person skeleton found, ", m_headWear.size(),
        " head and face parts not drawn"));
    }

    return all;
  }


  void VrPlayerBody::save(uintptr_t node) {
    for (const Saved& saved : m_saved) {
      if (saved.node == node)
        return;
    }

    Saved saved;
    saved.node        = node;
    saved.rotation    = read<VrGameRotation>(node, VrGame::ObjectLocalRotation);
    saved.translation = read<VrVector3>(node, VrGame::ObjectLocalTranslation);
    saved.scale       = read<float>(node, VrGame::ObjectLocalScale);
    saved.flags       = read<uint32_t>(node, VrGame::ObjectFlags);
    m_saved.push_back(saved);
  }


  void VrPlayerBody::restore() {
    // 13/11 (d3d9.vrTitanSeatParentBound): the parent's bound as the game had it
    if (g_parentBoundOf) {
      if (VrGameMemory::readable(g_parentBoundOf, 16))
        std::memcpy(reinterpret_cast<void*>(g_parentBoundOf), g_parentBoundSaved, 16);

      g_parentBoundOf = 0;
    }

    g_shownRoot    = 0;
    g_hasShoulders = false;
    g_ownRightHand = false;

    if (m_saved.empty() && m_collisions.empty())
      return;

    // 10/11 (crashes: the game's heap overwritten with a float, a player's bone with a garbage collision object, after
    // equipping from the Pip-Boy; between our pose and this, game code runs (equips, scripts, the co-op) and may rebuild
    // parts under the player's root): only nodes still in the player's tree written back, and a collision object only
    // into a slot still holding the 0 we put there (a node gone: its object leaks, nothing written)
    std::unordered_set<uintptr_t> live;
    {
      uintptr_t object = VrGameMemory::readable(VrGame::Player, 4) ? read<uintptr_t>(VrGame::Player, 0) : 0;
      uintptr_t state  = object && VrGameMemory::readable(object + RefRenderState, 4) ? read<uintptr_t>(object, RefRenderState) : 0;
      uintptr_t root   = state && VrGameMemory::readable(state + RenderStateRoot, 4) ? read<uintptr_t>(state, RenderStateRoot) : 0;

      if (root && root == m_root) {
        live.insert(root);
        vrVisitGameObjects(root, 40, [&] (uintptr_t node, uint32_t) { live.insert(node); });
      }
    }

    uint32_t skipped = 0;

    for (const Saved& saved : m_saved) {
      if (!live.count(saved.node)) {
        skipped++;
        continue;
      }

      write(saved.node, VrGame::ObjectLocalRotation, saved.rotation);
      write(saved.node, VrGame::ObjectLocalTranslation, saved.translation);
      write(saved.node, VrGame::ObjectLocalScale, saved.scale);
      write(saved.node, VrGame::ObjectFlags, saved.flags);
    }

    if (!m_saved.empty() && m_root && live.count(m_root))
      refresh(m_root);

    m_saved.clear();

    // 26/10: the ragdoll's collision objects back, the game's pose back first (they are where the game put them)
    for (const auto& kept : m_collisions) {
      if (live.count(kept.first) && read<uintptr_t>(kept.first, VrGame::ObjectCollision) == 0)
        write<uintptr_t>(kept.first, VrGame::ObjectCollision, kept.second);
      else
        skipped++;
    }

    m_collisions.clear();

    static uint32_t skipLogs = 0;

    if (skipped && skipLogs++ < 20)
      Logger::info(str::format("VR: Body: ", skipped, " of the body's nodes not given back (no longer in the player's tree: rebuilt meanwhile)"));
  }


  void VrPlayerBody::captureAnchors() {
    static const Bone Map[10] = { Pelvis, Spine2, LeftThigh, RightThigh, LeftCalf, RightCalf, LeftUpperArm, RightUpperArm, LeftForearm, RightForearm };

    for (uint32_t i = 0; i < 10; i++) {
      uintptr_t bone = m_shown ? m_bones[Map[i]] : 0;
      m_anchors[i].valid = false;

      if (!bone || !VrGameMemory::readable(bone, VrGame::ObjectWorldTranslation + sizeof(VrVector3)))
        continue;

      m_anchors[i].rot   = rotation(bone);
      m_anchors[i].at    = position(bone);
      m_anchors[i].valid = std::isfinite(m_anchors[i].at.x) && std::isfinite(m_anchors[i].at.y) && std::isfinite(m_anchors[i].at.z);
    }
  }


  bool VrPlayerBody::anchorWorld(uint32_t anchor, VrGameRotation& rot, VrVector3& at) const {
    if (anchor >= 10 || !m_anchors[anchor].valid)
      return false;

    rot = m_anchors[anchor].rot;
    at  = m_anchors[anchor].at;
    return true;
  }


  bool VrPlayerBody::jointWorld(uint32_t joint, VrGameRotation& rot, VrVector3& at, float& scale) const {
    static const Bone Map[JointCount] = { Head, Neck, Spine, Spine1, LeftUpperArm, RightUpperArm, LeftForearm, RightForearm, LeftHand, RightHand,
      LeftThigh, RightThigh, LeftCalf, RightCalf, LeftFoot, RightFoot };

    if (joint >= JointCount || !m_shown)
      return false;

    uintptr_t bone = m_bones[Map[joint]];

    if (!bone || !VrGameMemory::readable(bone, VrGame::ObjectWorldTranslation + sizeof(VrVector3))
     || !VrGameMemory::readable(bone, VrGame::ObjectWorldScale + sizeof(float)))
      return false;

    rot   = rotation(bone);
    at    = position(bone);
    scale = read<float>(bone, VrGame::ObjectWorldScale);
    return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z);
  }


  uintptr_t VrPlayerBody::jointNode(uint32_t joint) const {
    static const Bone Map[JointCount] = { Head, Neck, Spine, Spine1, LeftUpperArm, RightUpperArm, LeftForearm, RightForearm, LeftHand, RightHand,
      LeftThigh, RightThigh, LeftCalf, RightCalf, LeftFoot, RightFoot };

    return joint < JointCount && m_shown ? m_bones[Map[joint]] : 0;
  }


  bool VrPlayerBody::groundWorld(VrVector3& at, float& scale) const {
    if (!m_shown || !m_root || !VrGameMemory::readable(m_root, VrGame::ObjectWorldScale + sizeof(float)))
      return false;

    uintptr_t object = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? read<uintptr_t>(VrGame::Player, 0) : 0;

    if (!object || !VrGameMemory::readable(object + VrGame::RefLocation, sizeof(VrVector3)))
      return false;

    at    = read<VrVector3>(object, VrGame::RefLocation);
    scale = read<float>(m_root, VrGame::ObjectWorldScale);
    return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z) && std::isfinite(scale);
  }


  bool VrPlayerBody::share(VrBodyShared& out) const {
    out = VrBodyShared();

    if (!m_shown || !m_root || !m_bones[LeftUpperArm] || !m_bones[RightUpperArm])
      return false;

    const uintptr_t nodes[VrBodySharedBones] = {
      m_root, m_bones[Pelvis], m_bones[Spine], m_bones[Spine1], m_bones[Spine2],
      read<uintptr_t>(m_bones[LeftUpperArm], VrGame::ObjectParent), read<uintptr_t>(m_bones[RightUpperArm], VrGame::ObjectParent),
      m_bones[LeftThigh], m_bones[LeftCalf], m_bones[LeftFoot], m_bones[RightThigh], m_bones[RightCalf], m_bones[RightFoot],
    };

    for (uint32_t i = 0; i < VrBodySharedBones; i++) {
      if (!nodes[i])
        return false;

      out.turn[i] = rotation(nodes[i]);
    }

    out.root  = position(m_root);
    out.has   = finite(out.root);

    // 10/11: the feet
    if (m_bones[LeftFoot] && m_bones[RightFoot]) {
      out.foot[0] = position(m_bones[LeftFoot]);
      out.foot[1] = position(m_bones[RightFoot]);
      out.hasFeet = finite(out.foot[0]) && finite(out.foot[1]) && vrLength(out.foot[0] - out.root) < 2.5f * VrGameUnitsPerMetre
                 && vrLength(out.foot[1] - out.root) < 2.5f * VrGameUnitsPerMetre;
    }
    out.scale = std::isfinite(m_scale) ? std::clamp(m_scale, 1.0f, MaxScale) : 1.0f;

    // 10/11: the pelvis's place (the animation's height under it is not the same in his copy of us)
    if (m_bones[Pelvis]) {
      out.pelvis    = position(m_bones[Pelvis]);
      out.hasPelvis = finite(out.pelvis) && vrLength(out.pelvis - out.root) < 2.0f * VrGameUnitsPerMetre;
    }

    // 12/11 (user: "the legs are not in sync now: you fixed the body, but the legs were left"): what poses our legs (for his
    // copy of us and the logs), and our toes' turns in our feet (his copy's toes were its own walk's)
    {
      constexpr float CrouchFrom = 0.12f;
      static const bool canSneak = VrGameMemory::matches(VrGame::ActorIsSneaking, VrGame::ActorIsSneakingPrologue,
        sizeof(VrGame::ActorIsSneakingPrologue));
      uintptr_t pc = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? read<uintptr_t>(VrGame::Player, 0) : 0;
      bool sneaking = canSneak && pc && (reinterpret_cast<uint32_t (__thiscall*)(uintptr_t)>(VrGame::ActorIsSneaking)(pc) & 0xFF) != 0;
      out.legSource = m_lie >= 0.5f ? VrLegsLying : (g_hasPilotSeat || m_seat > 0.5f) ? VrLegsSeated : g_standing ? VrLegsCabin
                    : m_raised ? VrLegsRaised : m_airborne ? VrLegsAirborne : sneaking ? VrLegsSneak
                    : m_drop > CrouchFrom * VrGameUnitsPerMetre ? VrLegsCrouch : VrLegsAnimation;

      uintptr_t toes[2] = { m_bones[LeftFoot] ? vrFindGameObject(m_bones[LeftFoot], "Bip01 L Toe0", 3) : 0,
                            m_bones[RightFoot] ? vrFindGameObject(m_bones[RightFoot], "Bip01 R Toe0", 3) : 0 };
      out.hasToes = toes[0] && toes[1];

      for (uint32_t s = 0; s < 2 && out.hasToes; s++)
        out.toe[s] = read<VrGameRotation>(toes[s], VrGame::ObjectLocalRotation);
    }

    return out.has;
  }


  void VrPlayerBody::forget() {
    m_saved.clear();
    m_collisions.clear();
    m_headWear.clear();
    m_root   = 0;
    m_shown  = false;
    m_hasYaw = false;
    std::memset(m_bones, 0, sizeof(m_bones));
  }


  namespace { bool g_lowCamera = false; }

  void vrBodySetLowCamera(bool low) {
    g_lowCamera = low;
  }


  // 06/11: the game's own sit state (a chair, a bed), or the renderer's low camera (a script's seat: the sit state stays 0)
  void vrBodySetPilotSeat(const VrGameCameraPose* seat) {
    g_hasPilotSeat = seat != nullptr;

    if (seat)
      g_pilotSeat = *seat;
  }


  void vrBodySetPlaneLift(float metres) {
    g_planeLift = std::clamp(metres, -0.5f, 0.5f);
  }


  void vrBodySetPlaneSeat(float up, float forward, float reclineDeg, float thighDeg, float shinDeg) {
    constexpr float Rad = 0.0174533f;
    g_planeSeatUp      = std::clamp(up, -0.5f, 0.5f);
    g_planeSeatForward = std::clamp(forward, -0.5f, 0.5f);
    g_planeSeatRecline = std::clamp(reclineDeg, 0.0f, 60.0f) * Rad;
    g_planeSeatThigh   = std::clamp(thighDeg, -30.0f, 30.0f) * Rad;
    g_planeSeatShin    = std::clamp(shinDeg, 0.0f, 85.0f) * Rad;
    Logger::info(str::format("VR: Body: the aircraft's seat: the body ", g_planeSeatUp, " m up, ", g_planeSeatForward, " m forward (d3d9.vrPlaneSeatUp/Forward), the spine leaned back ",
      reclineDeg, " degrees (d3d9.vrPlaneSeatRecline), the thighs ", thighDeg, " degrees up (d3d9.vrPlaneSeatThigh), the shins ", shinDeg,
      " degrees forward (d3d9.vrPlaneSeatShin)"));
  }


  void vrBodySetTitanSeat(float up, float forward, float reclineDeg, float thighDeg, float shinDeg) {
    constexpr float Rad = 0.0174533f;
    g_titanSeatUp      = std::clamp(up, -0.5f, 0.5f);
    g_titanSeatForward = std::clamp(forward, -0.5f, 0.5f);
    g_titanSeatRecline = std::clamp(reclineDeg, 0.0f, 60.0f) * Rad;
    g_titanSeatThigh   = std::clamp(thighDeg, -30.0f, 30.0f) * Rad;
    g_titanSeatShin    = std::clamp(shinDeg, 0.0f, 80.0f) * Rad;
    Logger::info(str::format("VR: Body: the Titan's seat: the body ", g_titanSeatUp, " m up, ", g_titanSeatForward, " m forward (d3d9.vrTitanSeatUp/Forward), the spine leaned back ",
      reclineDeg, " degrees (d3d9.vrTitanSeatRecline), the thighs ", thighDeg, " degrees up (d3d9.vrTitanSeatThigh), the shins ", shinDeg,
      " degrees forward (d3d9.vrTitanSeatShin)"));
  }


  void vrBodySetSeatParentBound(bool on, bool diag) {
    g_seatParentBound = on;
    g_seatDiagOn = diag;
    Logger::info(on ? "VR: Body: seated in the Titan, the root's parent bound grown to hold the body while the eyes draw (d3d9.vrTitanSeatParentBound)"
                    : "VR: Body: the root's parent bound left as the game has it (d3d9.vrTitanSeatParentBound False)");
  }


  // 14/11 (user: "JÁ FAÇA", the rider seated astride; Filthy Casual TTR's spreadRideLegs): the pilot seat is a creature's back
  void vrBodySetPilotSeatStraddle(bool straddle) {
    if (straddle != g_pilotSeatStraddle)
      Logger::info(straddle ? "VR: Body: seated astride the creature (Filthy Casual's ride: the knees out to the sides and forward, the shins down along its flanks)"
                            : "VR: Body: off the creature's back");

    g_pilotSeatStraddle = straddle;
  }


  void vrBodySetPlaneSeatParentBound(bool on) {
    g_planeSeatParentBound = on;
    Logger::info(on ? "VR: Body: d3d9.vrPlaneSeatParentBound = True: seated in the aircraft, the root's parent bound grown to hold the body"
                    : "VR: Body: d3d9.vrPlaneSeatParentBound = False");
  }


  void vrBodySetPilotSeatPlane(bool plane) {
    if (plane != g_pilotSeatPlane)
      Logger::info(plane ? "VR: Body: seated in the aircraft's cockpit (its script's SetActorAlpha 0 undone while there)" : "VR: Body: out of the aircraft's cockpit seat");

    g_pilotSeatPlane = plane;
  }


  void vrBodySetPilotSeatHeli(bool heli) {
    if (heli != g_pilotSeatHeli)
      Logger::info(heli ? "VR: Body: seated in the helicopter (its floor 1.03 m under the eyes: the shins 46 degrees forward, the thighs 5 up, the back 10 leaned, 5 cm up)"
                        : "VR: Body: out of the helicopter's seat pose");

    g_pilotSeatHeli = heli;
  }


  void vrBodySetShowHead(bool show) {
    if (show != g_showHead)
      Logger::info(show ? "VR: Body: the head shown (seen from outside)" : "VR: Body: the head hidden again (the eyes in it)");

    g_showHead = show;
  }


  void vrBodySetPilotSeatTitan(bool titan) {
    if (titan != g_pilotSeatTitan)
      Logger::info(titan ? "VR: Body: seated in the Titan's cockpit as in the Vertibird (its arms shrunk: the first-person arms reach the controllers; TitanFallout's alpha undone)"
                         : "VR: Body: out of the Titan's cockpit seat");

    g_pilotSeatTitan = titan;
  }


  void vrBodySetStanding(bool on, float floorZ, const VrVector3& way, float speed) {
    g_standing = on;
    g_standingFloor = floorZ;
    g_standingWay = way;
    g_standingSpeed = speed;
  }


  void vrBodySetStandingRide(bool on) {
    g_standingRide = on;
  }


  void vrSetBodyRideStandFloor(bool on) {
    g_rideStandFloor = on;
    Logger::info(on ? "VR: Body: standing in the other player's cabin, the body's root on its floor under the eyes (d3d9.vrNetRideStandFloor)"
                    : "VR: Body: standing in the other player's cabin, the body on our character beside his aircraft, as before (d3d9.vrNetRideStandFloor = False)");
  }


  void vrBodySetLying(bool on, const VrVector3& legs) {
    g_standingLying = on;
    g_standingLegs = legs;
  }


  void vrBodySetStickLie(bool on) {
    g_stickLie = on;
  }


  bool vrBodyLying() {
    return g_lyingNow;
  }


  float vrBodyShiftCm() {
    return g_bodyShiftM * 100.0f;
  }


  bool vrBodySeated() {
    if (g_standing)
      return false;

    if (g_lowCamera)
      return true;

    uintptr_t object = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? read<uintptr_t>(VrGame::Player, 0) : 0;

    if (!object)
      return false;

    auto sitState = reinterpret_cast<int32_t (__fastcall*)(uintptr_t, void*)>(read<uintptr_t>(read<uintptr_t>(object, 0), VrGame::GetSitStateSlot));
    return sitState(object, nullptr) != 0;
  }


  // 13/11 (user: a NEW game, "leaving the house the body is all bugged; entering another menu it goes back to normal").
  // The log (fnv-re/logs-1311/FalloutNV_d3d9-newgame-docmitchell-corpo-bugado.log): from the bed scene on, the game's OWN
  // first-person camera stood 0.8 to 1.5 m behind and left of the feet, 0.9 to 1.1 m up ("Body diag ... game camera
  // -81 -54 111" in the house, "-115 -75 95" ... "-105 -75 89" outside), the same offset in the player's axes while he
  // walked, growing from ~70 % to ~100 % of one direction; our eyes are on that camera, so the body was dragged up to
  // 1.7 m to be under them, 0.74 m down and bent ("Seated: ... low", "swimming?"). One frame before a dialogue opened,
  // the camera came back by itself, 1.48 m (0.80 m up) in one frame ("The player was moved 1.47819 m"), and all was
  // right; the other menus and the load to Goodsprings had not done it. The game's code (PlayerCharacter::UpdateCamera,
  // 0x0094AE40, first person): the camera is Camera1st's place (0x011E07D0), pulled toward the third-person skeleton's
  // Camera3rd (0x011E07D4) by the player's animation's lowest blend while that blend is under 1, and put on Camera1st
  // the frame it reaches 1. The bed's animation leaves Camera3rd on the pillow and its blend crept toward 1 for minutes.
  // Here: once the camera has stayed over 30 cm off Camera1st for 1 s (and he walked, or 4 s), in first person, free to
  // move, not seated, alive, not lying, no V.A.T.S. / Titan / aircraft / parachute: Camera3rd is put on Camera1st each
  // frame (the pull then moves nothing, whatever the blend), and this frame's camera is taken from Camera1st meanwhile;
  // let go when it stays on Camera1st 2 s or any of those ends. d3d9.vrCameraStaleFix = False: the diagnostics only
  namespace {
    bool g_cameraStaleFix = true;
    constexpr uintptr_t Camera1stNode   = 0x011E07D0;
    constexpr uintptr_t Camera3rdNode   = 0x011E07D4;
    constexpr uint8_t   ControlMovement = 0x1;
  }

  // 13/11 (d3d9.vrTitanMenuRestore): piloting, the Titan's script takes the player's movement away: not a reason to leave the
  // camera off Camera1st there
  bool g_staleTitan = false;

  void vrStaleCameraTitan(bool on) {
    g_staleTitan = on;
  }


  void vrSetCameraStaleFix(bool on) {
    g_cameraStaleFix = on;
    Logger::info(on ? "VR: Camera: the game's camera left pulled toward a stale Camera3rd (a new game's bed) is put back on Camera1st (d3d9.vrCameraStaleFix)"
                    : "VR: Camera: the game's camera pulled toward a stale Camera3rd is only logged (d3d9.vrCameraStaleFix = False)");
  }


  bool vrStaleCameraFix(bool inGame, bool pipBoy, bool special, float dt, VrVector3& camera) {
    static bool fixing = false, walked = false, offSeen = false;
    static float offTime = 0.0f, calmTime = 0.0f, fixTime = 0.0f, reportWait = 0.0f, episodeTime = 0.0f;
    static uint32_t lines = 0, writes = 0, overrides = 0, fixes = 0;
    static VrVector3 lastFeet = { };
    static bool hasFeet = false;
    constexpr uint32_t MaxLines = 80;
    constexpr float Off = 0.30f, Calm = 0.05f, Hold = 1.0f, HoldStill = 4.0f, CalmTime = 2.0f;

    if (!inGame && !pipBoy) {
      offTime = 0.0f;
      hasFeet = false;
      return false;
    }

    uintptr_t self = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? read<uintptr_t>(VrGame::Player, 0) : 0;
    uintptr_t c1 = VrGameMemory::readable(Camera1stNode, sizeof(uintptr_t)) ? read<uintptr_t>(Camera1stNode, 0) : 0;
    uintptr_t c3 = VrGameMemory::readable(Camera3rdNode, sizeof(uintptr_t)) ? read<uintptr_t>(Camera3rdNode, 0) : 0;

    if (!self || !c1 || !c3 || !VrGameMemory::readable(self, VrGame::PlayerDisabledControls + 4)
     || !VrGameMemory::readable(c1, VrGame::ObjectWorldScale + 4) || !VrGameMemory::readable(c3, VrGame::ObjectWorldScale + 4)
     || !std::isfinite(camera.x) || !std::isfinite(camera.y) || !std::isfinite(camera.z))
      return false;

    const float u = VrGameUnitsPerMetre;
    const VrVector3 p1 = position(c1), p3 = position(c3);
    const VrVector3 feet = read<VrVector3>(self, VrGame::RefLocation);
    const float heading = read<float>(self, VrGame::RefHeading);
    const float gap = vrLength(camera - p1) / u;
    const float apart = vrLength(p3 - p1) / u;

    if (!std::isfinite(gap) || !std::isfinite(apart))
      return false;

    float speed = hasFeet && dt > 1e-4f
      ? std::sqrt((feet.x - lastFeet.x) * (feet.x - lastFeet.x) + (feet.y - lastFeet.y) * (feet.y - lastFeet.y)) / u / dt : 0.0f;
    lastFeet = feet;
    hasFeet  = true;

    const bool firstPerson = !read<uint8_t>(self, VrGame::PlayerCurrentThirdPerson) && !read<uint8_t>(self, VrGame::PlayerThirdPerson)
                          && !read<uint8_t>(self, VrGame::PlayerWantsThirdPerson) && !read<uint8_t>(self, VrGame::PlayerTempThirdPerson);
    auto sitFn = reinterpret_cast<int32_t (__fastcall*)(uintptr_t, void*)>(read<uintptr_t>(read<uintptr_t>(self, 0), VrGame::GetSitStateSlot));
    const int32_t sit = sitFn(self, nullptr);
    const bool alive = read<uint32_t>(self, VrGame::ActorLifeState) == 0;
    const bool vats = VrGameMemory::readable(VrGame::VatsCameraState, 4) && read<uint32_t>(VrGame::VatsCameraState, 0) != 0;
    const uint8_t controls = read<uint8_t>(self, VrGame::PlayerDisabledControls);
    const bool movable = !(controls & ControlMovement);
    const bool lying = vrBodyLying();

    const char* why = !firstPerson ? "third person" : sit ? "seated (the game's sit state)" : !alive ? "dead" : vats ? "V.A.T.S."
                    : special ? "Titan, aircraft, parachute or a ride" : lying ? "lying" : (!movable && !g_staleTitan) ? "his movement off (a script)" : nullptr;

    // Where things are, in the player's axes from the feet (cm forward right up), and how far the camera went toward Camera3rd
    auto at = [&] (const VrVector3& p) {
      VrVector3 d = (p - feet) * (100.0f / u);
      float s = std::isfinite(heading) ? std::sin(heading) : 0.0f, c = std::isfinite(heading) ? std::cos(heading) : 1.0f;
      return str::format(int(d.x * s + d.y * c), " ", int(d.x * c - d.y * s), " ", int(d.z));
    };
    auto pull = [&] () {
      VrVector3 d = p3 - p1;
      float l2 = vrDot(d, d);
      return l2 > 1e-4f ? vrDot(camera - p1, d) / l2 : 0.0f;
    };
    auto say = [&] (const std::string& line) {
      if (lines < MaxLines) {
        lines++;
        Logger::info(line);
      }
    };

    // 13/11 (the 12:44 log: in Doc Mitchell's bed the camera 1.3 m from the feet and NO line below: on Camera1st itself):
    // the camera far from the player's place while on Camera1st, once per stay, so the next log tells who moved
    {
      static bool farSeen = false;
      static uint32_t farLines = 0;
      float flat = std::sqrt((camera.x - feet.x) * (camera.x - feet.x) + (camera.y - feet.y) * (camera.y - feet.y)) / u;

      if (flat > 0.6f && gap <= Off && !farSeen && farLines < 20) {
        farSeen = true;
        farLines++;
        say(str::format("VR: Camera: the game's camera ", flat, " m from the player's place but ON Camera1st (", int(gap * 100.0f), " cm): camera ", at(camera),
          " | Camera1st ", at(p1), " | Camera3rd ", at(p3), " cm from the feet; seated ", sit, ", controls off 0x", str::format(std::hex, uint32_t(controls)),
          ": the first-person skeleton itself moved (not the pull to Camera3rd)"));
      } else if (flat < 0.4f) {
        farSeen = false;
      }
    }

    // The diagnostics: the camera off Camera1st, and its way back by itself (the transition the user saw at the dialogue)
    static uint32_t whyLines = 0;
    static bool offLogged = false;

    if (gap > Off && !offSeen && !fixing) {
      offSeen = true;
      episodeTime = 0.0f;
      offLogged = !why || whyLines++ < 20;

      if (offLogged) say(str::format("VR: Camera: the game's camera ", int(gap * 100.0f), " cm off Camera1st (Camera3rd ", int(apart * 100.0f), " cm from it, the camera ",
        int(pull() * 100.0f), " % of the way to it): camera ", at(camera), " | Camera1st ", at(p1), " | Camera3rd ", at(p3),
        " cm from the feet (forward right up); seated ", sit, ", controls off 0x", str::format(std::hex, uint32_t(controls)), ", ", speed, " m/s, ",
        why ? str::format("left alone: ", why) : std::string(g_cameraStaleFix ? "put back if it stays" : "only logged (d3d9.vrCameraStaleFix = False)")));
    }

    if (offSeen) {
      episodeTime += dt;

      if (gap < Calm && !fixing) {
        offSeen = false;

        if (offLogged) say(str::format("VR: Camera: the game's camera back on Camera1st by itself after ", episodeTime, " s off (", why ? why : "free to move", ")"));
      }
    }

    // The fix
    if (!fixing) {
      if (gap > Off && !why) {
        offTime += dt;
        walked = walked || (speed > 0.4f && speed < 20.0f);
      } else {
        offTime = 0.0f;
        walked  = false;
      }

      if (offTime >= Hold && (walked || offTime >= HoldStill)) {
        offTime = 0.0f;

        if (!g_cameraStaleFix) {
          static uint32_t wouldSay = 0;

          if (wouldSay++ < 5)
            say(str::format("VR: Camera: the game's camera ", int(gap * 100.0f), " cm off Camera1st for ", Hold, " s, free to move: NOT put back (d3d9.vrCameraStaleFix = False)"));

          return false;
        }

        fixing    = true;
        calmTime  = 0.0f;
        fixTime   = 0.0f;
        reportWait = 10.0f;
        writes    = 0;
        overrides = 0;
        fixes++;
        say(str::format("VR: Camera: stale Camera3rd (fix ", fixes, "): the game's camera ", int(gap * 100.0f), " cm off Camera1st (", int(pull() * 100.0f),
          " % of the way to Camera3rd, ", int(apart * 100.0f), " cm away: camera ", at(camera), " | Camera1st ", at(p1), " | Camera3rd ", at(p3),
          " cm) for ", Hold, " s", walked ? " walking" : " standing", ": Camera3rd put on Camera1st, the eyes on Camera1st"));
      } else {
        return false;
      }
    }

    // Fixing: let go when its conditions end, or when the camera stays on Camera1st (the pull over or Camera3rd kept where we put it)
    if (why) {
      fixing  = false;
      offSeen = false;
      say(str::format("VR: Camera: stale Camera3rd fix let go after ", fixTime, " s: ", why, " (the camera ", int(gap * 100.0f), " cm off Camera1st; ",
        writes, " writes, ", overrides, " frames taken from Camera1st)"));
      return false;
    }

    if (!inGame)
      return false;

    fixTime += dt;
    calmTime = gap < Calm ? calmTime + dt : 0.0f;

    if (calmTime >= CalmTime) {
      fixing  = false;
      offSeen = false;
      say(str::format("VR: Camera: stale Camera3rd fix done after ", fixTime, " s: the game's camera stays on Camera1st (", writes, " writes, ",
        overrides, " frames taken from Camera1st)"));
      return false;
    }

    // Camera3rd on Camera1st, through its parent (the third-person root, the game's own pose here: ours went back last frame)
    uintptr_t parent = read<uintptr_t>(c3, VrGame::ObjectParent);

    if (parent && VrGameMemory::readable(parent, VrGame::ObjectWorldScale + 4)) {
      VrGameRotation pr = rotation(parent);
      VrVector3 pt = position(parent);
      float ps = read<float>(parent, VrGame::ObjectWorldScale);
      ps = std::isfinite(ps) && ps > 1e-6f ? ps : 1.0f;
      VrVector3 local = (vrTranspose(pr) * (p1 - pt)) * (1.0f / ps);

      if (std::isfinite(local.x) && std::isfinite(local.y) && std::isfinite(local.z)) {
        write(c3, VrGame::ObjectLocalTranslation, local);
        write(c3, VrGame::ObjectWorldTranslation, p1);
        writes++;
      }
    }

    bool taken = false;

    if (gap > Off) {
      camera = p1;
      overrides++;
      taken = true;
    }

    reportWait -= dt;

    if (reportWait <= 0.0f) {
      reportWait = 10.0f;
      say(str::format("VR: Camera: stale Camera3rd fix on for ", fixTime, " s: ", writes, " writes, ", overrides, " frames taken from Camera1st",
        overrides > 30 ? " (the game puts Camera3rd back each frame: only the eyes are right)" : "", "; the camera ", int(gap * 100.0f), " cm off it now"));
    }

    return taken;
  }


  // 13/11 (user: at a new game he wakes lying in Doc Mitchell's bed, and sleeping in a bed, the body must lie on it: on its
  // back along the bed, the feet seen looking down, as lying on the ground). The log (logs-1311/FalloutNV_d3d9-sessao-1244-
  // completa-jogonovo.log L882-L1062): in the bed the game's camera 1.3 m from the player's place and 0.73-0.85 m over it
  // ("Body diag ... game camera -106 -75 85", "Seated: ... the camera 1.39568 m over the feet ... low"), his movement off:
  // the body was taken as SEATED (vrBodySeated: the game's sit state, or the low camera), so it kept the game's pose where
  // the game stands it (moved under the head by nothing: (1 - seat)), not lying. The game's sit/sleep state
  // (Actor::GetSitSleepState, decomp SIT_SLEEP_STATE): 1-5 a chair, 6 load sleep idle, 7 want to sleep, 8 waiting for the
  // sleep animation, 9 sleeping, 10 want to wake. In bed: the sleep states, or (the opening's scripted bed, its sit state 0)
  // the camera low, 0.6 to 2.5 m from the player's place and under 1.1 m over it, with his movement off. Then the body
  // lies as on the ground (the stick's lying: on its back), its axis fixed for the stay: the game's own lying pose (head
  // to feet) if it lies, else from the camera to the player's place, else his heading (the furniture marker's when the game
  // puts him on it); no pivot with the view (the bed holds it), the legs on the mattress (the eyes 0.22 m over it), the
  // body raised to the eyes. d3d9.vrBedLie = False: seated as before
  namespace {
    bool      g_bedLie    = true;
    bool      g_bedNow    = false;
    VrVector3 g_bedLegs   = { 0.0f, 1.0f, 0.0f };
    int32_t   g_bedSitWas = -1;
    constexpr float BedEyesOverMattress = 0.22f;

    const char* sitSleepName(int32_t state) {
      static const char* const Names[] = { "normal", "loading the sit idle", "wants to sit", "waiting for the sit animation", "sitting",
        "wants to stand", "loading the sleep idle", "wants to sleep", "waiting for the sleep animation", "sleeping", "wants to wake" };
      return state >= 0 && state <= 10 ? Names[state] : "?";
    }

    // Camera1st (0x011E07D0) and Camera3rd (0x011E07D4), for the logs
    bool cameraNodes(VrVector3& c1, VrVector3& c3) {
      uintptr_t n1 = VrGameMemory::readable(0x011E07D0, 4) ? read<uintptr_t>(0x011E07D0, 0) : 0;
      uintptr_t n3 = VrGameMemory::readable(0x011E07D4, 4) ? read<uintptr_t>(0x011E07D4, 0) : 0;

      if (!n1 || !n3 || !VrGameMemory::readable(n1, VrGame::ObjectWorldScale + 4) || !VrGameMemory::readable(n3, VrGame::ObjectWorldScale + 4))
        return false;

      c1 = position(n1);
      c3 = position(n3);
      return true;
    }
  }

  // 14/11 (online: the friend's print after a revive, long black spikes from his hands; his log: from the revive at
  // L40775 on, "its head before moving -258 248 49 cm ... 1635 -1618 63 ... 7291 4287 -705" and the arms' "the body's
  // 12.888 / 12.9057 m from the game's", growing to 62.7 m by L44393): after New Vegas Co-op's revive the player's
  // third-person skeleton stays where the downed ragdoll left it, metres from him; the body placed under the head from
  // that skeleton stretched its skin across the distance. A skeleton that far from the player is not drawn
  // (d3d9.vrBodyHideStray, True) until it is back
  namespace {
    bool     g_hideStray     = true;
    bool     g_strayHidden   = false;
    double   g_strayLastSeen = -100.0;
    double   g_strayClock    = 0.0;
    uint32_t g_strayFrames   = 0;
    float    g_strayMost     = 0.0f;
    constexpr float StrayFlat = 2.0f;   // m, the head this far across from the player's place
    constexpr float StrayDown = -0.5f;  // m, or this far below his feet
    constexpr float StrayUp   = 3.0f;   // m, or this far above them
    constexpr float StrayHold = 0.5f;   // s, kept hidden this long after the last stray frame

    // 14/11 (the root of it, d3d9.vrBodyStrayGetUp): the game's knock state machine (MiddleHighProcess::
    // UpdateKnockedDownState, 0x00920150, __thiscall with the actor; its state the process's byte +0x13C: 1/2 pushed
    // down, 3/4 knocked out, 5 getting up, 6 its idle ending, 0 standing) RETURNS AT ONCE for the player whenever his
    // current animation is the first-person one (0x0092017A..0x00920197: the actor is the player and his vtable+0x1E4,
    // 0x00950A10, which reads the byte +0x64A (in third person) and gives +0x690 when it is 0, equals GetAnimation(1),
    // 0x00950A60). New Vegas Co-op wakes him up (life state 0) and FNVVR keeps the first person, so a knock left at 3
    // is never got up from: the ragdoll (its animation off) keeps the third-person skeleton where he lay. It came back
    // only when something put him in third person (L15660 the BT). The fix: while the skeleton is away and his knock
    // state is not 0, the game's own machine is run once a frame on the main loop with +0x64A set to 1 for that call
    // only (his third-person animation), so it queues and plays the game's get-up and turns the ragdoll's animation back
    // on, as for anyone in third person
    using KnockUpdateFn = void (__fastcall*)(uintptr_t process, void* unused, uintptr_t actor);
    constexpr uintptr_t KnockUpdate          = 0x00920150;
    constexpr uint8_t   KnockUpdatePrologue[] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00 };
    constexpr uintptr_t ProcessKnockState    = 0x13C;
    constexpr uintptr_t ActorLifeState       = 0x108;
    constexpr float     GetUpMost            = 10.0f;  // s a get-up is driven at most, per episode

    bool     g_strayGetUp     = true;
    double   g_getUpSince     = -1.0;   // the episode's start (g_strayClock), -1 none
    uint32_t g_getUpCalls     = 0;
    int      g_getUpFrom      = -1;
    int      g_getUpLastState = -1;
    bool     g_getUpQueued    = false;
    bool     g_getUpGaveUp    = false;
    bool     g_getUpPrime     = false;  // 15/11: knock state 0 with the skeleton away: put at 3 once (runGetUp)
    bool     g_getUpPrimed    = false;  // done this episode
    // 16/11 (user: "at respawn sometimes it glitches"; logs-1611 luneta-renascer L3411/L8889): NVCoop's respawn move takes
    // the ragdoll along (the skeleton away for 1 frame only, under the 3 frames that prime the get-up), so the get-up came
    // seconds later, when the player had walked 2 m off the ragdoll: the game's third-person get-up for 2.6 s mid-run.
    // Now primed at the respawn itself (0.2 s after our down ends in a PvP match, the skeleton still lying or just away)
    double   g_respawnPrimeAt = -1.0;
    bool     g_respawnDrive   = false;
    bool     g_respawnWasDown = false;

  }

  // 16/11: the game's get-up is being driven for a skeleton left by a ragdoll (vr_comfort_settings keeps the first person)
  bool vrBodyGetUpActive() {
    return g_getUpSince >= 0.0 && !g_getUpGaveUp;
  }

  namespace {
    int knockState(uintptr_t player) {
      uintptr_t process = player && VrGameMemory::readable(player + VrGame::ActorProcess, 4) ? read<uintptr_t>(player, VrGame::ActorProcess) : 0;
      return process && VrGameMemory::readable(process + ProcessKnockState, 1) ? int(read<uint8_t>(process, ProcessKnockState)) : -1;
    }

    // On the game's main loop: one turn of the game's knock machine on his third-person animation
    void runGetUp() {
      g_getUpQueued = false;
      uintptr_t pc = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? read<uintptr_t>(VrGame::Player, 0) : 0;
      uintptr_t process = pc && VrGameMemory::readable(pc + VrGame::ActorProcess, 4) ? read<uintptr_t>(pc, VrGame::ActorProcess) : 0;

      if (!process || !VrGameMemory::readable(process + ProcessKnockState, 1) || !VrGameMemory::readable(pc + VrGame::PlayerCurrentThirdPerson, 1)
       || !VrGameMemory::matches(KnockUpdate, KnockUpdatePrologue, sizeof(KnockUpdatePrologue)))
        return;

      int before = read<uint8_t>(process, ProcessKnockState);

      // 15/11 (PvP respawn, logs-1511 renascer4 L2262: "its head 4016 cm across ... knock state 0, life state 0"): the
      // ragdoll holds the skeleton with the knock state already 0 (the knockout never went through the machine: it is
      // skipped from its first line for the player in first person, so its state stayed 0 while the ragdoll took him).
      // Put at 3 (knocked out) once, the machine's own path then queues the GetUp idle (3 -> 5), lays the skeleton back
      // on the animation (5: ApplyHavokOperation 0, DoGetUp, UpdateRagDoll; -> 6) and turns the ragdoll's animation on
      // (6: EnableRagdollFeedback(1), EnableRagdollAnim; -> 0)
      if (before == 0 && g_getUpPrime) {
        g_getUpPrime = false;
        int life = VrGameMemory::readable(pc + ActorLifeState, 4) ? int(read<uint32_t>(pc, ActorLifeState)) : -1;

        if (life == 6) {
          Logger::info("VR: Body: knock state 0 with the skeleton away, but still life state 6 (unconscious): left to the game");
          return;
        }

        write<uint8_t>(process, ProcessKnockState, 3);
        before = 3;
        Logger::info(str::format("VR: Body: revive/respawn: knock state 0 but the ragdoll still holds the skeleton (life state ", life,
          "): set to 3 (knocked out) so the game's own get-up ends it"));
      }

      if (before == 0)
        return;

      uint8_t third = read<uint8_t>(pc, VrGame::PlayerCurrentThirdPerson);
      write<uint8_t>(pc, VrGame::PlayerCurrentThirdPerson, 1);
      reinterpret_cast<KnockUpdateFn>(KnockUpdate)(process, nullptr, pc);
      write<uint8_t>(pc, VrGame::PlayerCurrentThirdPerson, third);
      g_getUpCalls++;

      int after = read<uint8_t>(process, ProcessKnockState);

      if (after != g_getUpLastState) {
        Logger::info(str::format("VR: Body: revive: the game's get-up, knock state ", before, " -> ", after, " (turn ", g_getUpCalls,
          after == 5 ? ": the get-up animation queued" : after == 6 ? ": its idle ending" : after == 0 ? ": standing, the ragdoll's animation back on" : "", ")"));
        g_getUpLastState = after;
      }
    }
  }

  // 18/11 (user: "ao morrer e nascer travou na camera ao levantar e nao consegui mais andar"; logs-1811 preso-vert
  // L8270-8330): after a death by the Vertibird the skeleton lay 6.26 m across but 13.64 m BELOW his place (under the
  // street); the prime looked at the horizontal distance only, put the knock at 3 and the game's get-up (3 -> 5) laid
  // him onto that skeleton: killed by the fall (NVCoop: "Knocked out (life state 6, health 200.0) ... lowest Z speed
  // -57743"), a second death in the match. Then the give-up wrote knock 0 in the middle of the machine (state 5: the
  // ragdoll's Havok operation, the temporary third person and its camera never undone) and its episode flags stayed
  // set, so the next respawn primed nothing: he came back lying (head 0.18 m over the feet), the camera 1.67 m behind,
  // unable to walk. Now: a skeleton far in any direction (8 m across, 3 m down or up) is never primed (the 3D is made
  // again instead), the flags are cleared at each respawn, and a get-up that fails is ended by putting him up directly
  namespace {
    bool farForGetUp(float flat, float up) {
      return !std::isfinite(flat) || !std::isfinite(up) || flat > 8.0f || up < -3.0f || up > 3.0f;
    }

    void*    g_standUpdate3d = nullptr;
    void*    g_standControls = nullptr;
    bool     g_standTried    = false;
    uint32_t g_standUps      = 0;
    double   g_standCheckAt  = -1.0;   // the respawn's check, 6 s after it
    bool     g_standQueued   = false;

    // On the game's main loop: the player put standing at once, whatever the knock machine was doing
    void pvpStandUpNow(std::string why) {
      g_standQueued = false;
      uintptr_t pc = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? read<uintptr_t>(VrGame::Player, 0) : 0;
      uintptr_t process = pc && VrGameMemory::readable(pc + VrGame::ActorProcess, 4) ? read<uintptr_t>(pc, VrGame::ActorProcess) : 0;

      if (!pc || !VrGameMemory::readable(pc + VrGame::PlayerDisabledControls, 4) || !VrGameMemory::readable(pc + ActorLifeState, 4)) {
        Logger::warn(str::format("VR: Body: PvP stand-up (", why, "): no player to put up"));
        return;
      }

      if (!g_standTried) {
        g_standTried = true;
        g_standUpdate3d = vrNvseAvailable() ? vrNvseCompile("ref who\nBegin Function { who }\nplayer.Update3D\nEnd\n") : nullptr;
        g_standControls = vrNvseAvailable() ? vrNvseCompile("ref who\nBegin Function { who }\nEnablePlayerControls\nEnd\n") : nullptr;
        Logger::info(str::format("VR: Body: PvP stand-up: scripts ", g_standUpdate3d ? "player.Update3D ok" : "player.Update3D NOT compiled (JIP?)",
          ", ", g_standControls ? "EnablePlayerControls ok" : "EnablePlayerControls NOT compiled"));
      }

      int lifeWas  = int(read<uint32_t>(pc, ActorLifeState));
      int knockWas = process && VrGameMemory::readable(process + ProcessKnockState, 1) ? int(read<uint8_t>(process, ProcessKnockState)) : -1;
      int thirdWas = int(read<uint8_t>(pc, VrGame::PlayerThirdPerson));
      int tempWas  = int(read<uint8_t>(pc, VrGame::PlayerCurrentThirdPerson));
      int ctrlWas  = int(read<uint8_t>(pc, VrGame::PlayerDisabledControls));

      // Unconscious / essential down -> alive (as New Vegas Co-op's own wake-up does), the knock machine to standing,
      // the get-up's temporary third person off
      if (lifeWas == 3 || lifeWas == 6)
        write<uint32_t>(pc, ActorLifeState, 0);
      if (knockWas > 0)
        write<uint8_t>(process, ProcessKnockState, 0);
      write<uint8_t>(pc, VrGame::PlayerCurrentThirdPerson, 0);
      if (thirdWas && VrGameMemory::matches(VrGame::SetFirstPerson, VrGame::SetFirstPersonPrologue, sizeof(VrGame::SetFirstPersonPrologue)))
        reinterpret_cast<void (__thiscall*)(uintptr_t, uint8_t)>(VrGame::SetFirstPerson)(pc, 1);

      // The 3D made again at his place: the ragdoll and its Havok state go with the old one
      bool rebuilt  = g_standUpdate3d && vrNvseRun(g_standUpdate3d, reinterpret_cast<void*>(pc));
      bool controls = g_standControls && vrNvseRun(g_standControls, reinterpret_cast<void*>(pc));
      g_standUps++;

      Logger::warn(str::format("VR: Body: PvP stand-up #", g_standUps, " (", why, "): life state ", lifeWas, " -> ", int(read<uint32_t>(pc, ActorLifeState)),
        ", knock state ", knockWas, " -> ", process && VrGameMemory::readable(process + ProcessKnockState, 1) ? int(read<uint8_t>(process, ProcessKnockState)) : -1,
        ", temporary third person ", tempWas, " -> ", int(read<uint8_t>(pc, VrGame::PlayerCurrentThirdPerson)),
        ", third person ", thirdWas, " -> ", int(read<uint8_t>(pc, VrGame::PlayerThirdPerson)),
        ", controls off 0x", std::hex, ctrlWas, std::dec, "; player.Update3D ", rebuilt ? "run" : "NOT run", ", EnablePlayerControls ", controls ? "run" : "NOT run"));
    }

    void queueStandUp(const std::string& why) {
      if (g_standQueued)
        return;
      g_standQueued = true;
      vrNvseRunOnMainLoop([why] { pvpStandUpNow(why); }, "body: PvP stand-up");
    }
  }

  void vrSetBodyStrayGetUp(bool on) {
    g_strayGetUp = on;
    Logger::info(on ? "VR: Body: a skeleton the ragdoll still holds after a revive is got up by the game's own get-up, run on the third-person animation (d3d9.vrBodyStrayGetUp)"
                    : "VR: Body: no get-up driven for a skeleton left by the ragdoll (d3d9.vrBodyStrayGetUp = False)");
  }

  namespace {
    std::atomic<bool> g_bodySpectating { false };
  }

  void vrBodySetSpectating(bool on) {
    if (g_bodySpectating.exchange(on) != on)
      Logger::info(on ? "VR: Body: PvP: assistindo um aliado: o corpo deixado na pose do jogo (sem os bracos nos controles)"
                      : "VR: Body: PvP: assistir acabou: o corpo de volta sob o oculos");
  }

  bool vrBodyPlayerKnocked() {
    uintptr_t object = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    return object && knockState(object) != 0;
  }

  void vrBodyRetryGetUp(const char* why) {
    uintptr_t object = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    int knock = object ? knockState(object) : 0;
    if (!knock)
      return;
    g_getUpGaveUp = false;
    g_getUpPrimed = true;
    g_getUpSince = g_strayClock;
    g_getUpCalls = 0;
    g_getUpFrom = knock;
    g_getUpLastState = knock;
    g_respawnDrive = true;
    Logger::info(str::format("VR: Body: get-up driven again (", why, "): knock state ", knock));
  }

  void vrSetBodyHideStray(bool on) {
    g_hideStray = on;
    Logger::info(on ? "VR: Body: a skeleton left far from the player (a ragdoll after a revive) is not drawn until it is back (d3d9.vrBodyHideStray)"
                    : "VR: Body: drawn whatever its skeleton's place (d3d9.vrBodyHideStray = False)");
  }

  void vrSetBedLie(bool on) {
    g_bedLie = on;
    Logger::info(on ? "VR: Bed: in a bed (the game's sleep states, or the new game's opening in Doc Mitchell's bed) the body lies on its back along it (d3d9.vrBedLie)"
                    : "VR: Bed: in a bed the body is seated as before (d3d9.vrBedLie = False)");
  }


  // Whether the player is in a bed now (the game's sit/sleep state, or the opening's scripted bed); the legs' way latched
  bool vrBodyBedUpdate(uintptr_t object, const VrVector3& eyes, uintptr_t head, uintptr_t footL, uintptr_t footR) {
    const float u = VrGameUnitsPerMetre;

    if (!object || !VrGameMemory::readable(object, VrGame::PlayerDisabledControls + 4))
      return g_bedNow = false;

    auto sitFn = reinterpret_cast<int32_t (__fastcall*)(uintptr_t, void*)>(read<uintptr_t>(read<uintptr_t>(object, 0), VrGame::GetSitStateSlot));
    const int32_t sit = sitFn(object, nullptr);
    const VrVector3 feet = read<VrVector3>(object, VrGame::RefLocation);
    const VrVector3 toFeet = { feet.x - eyes.x, feet.y - eyes.y, 0.0f };
    const float apart = vrLength(toFeet) / u, up = (eyes.z - feet.z) / u;
    const bool movable = !(read<uint8_t>(object, VrGame::PlayerDisabledControls) & 0x1);
    static uint32_t logs = 0;

    auto where = [&] (const VrVector3& p) {
      VrVector3 d = (p - feet) * (100.0f / u);
      return str::format(int(d.x), " ", int(d.y), " ", int(d.z));
    };

    if (sit != g_bedSitWas) {
      if (logs++ < 80)
        Logger::info(str::format("VR: Bed: the game's sit/sleep state ", g_bedSitWas, " -> ", sit, " (", sitSleepName(sit), "); the eyes ", apart, " m from the player's place, ",
          up, " m over it, his movement ", movable ? "free" : "off", ", the camera ", g_lowCamera ? "low" : "not low"));

      g_bedSitWas = sit;
    }

    const bool sleeping = sit >= 6 && sit <= 10;
    const bool scene = sit == 0 && !movable && (g_bedNow
      ? apart > 0.4f && apart < 3.0f && up < 1.25f
      : g_lowCamera && apart > 0.6f && apart < 2.5f && up < 1.1f);
    const bool bed = g_bedLie && std::isfinite(apart) && std::isfinite(up) && (sleeping || scene);

    if (bed && !g_bedNow) {
      VrVector3 h = head ? position(head) : eyes;
      VrVector3 fm = footL && footR ? (position(footL) + position(footR)) * 0.5f : feet;
      VrVector3 body = { fm.x - h.x, fm.y - h.y, 0.0f };
      float heading = read<float>(object, VrGame::RefHeading);
      VrVector3 faced = std::isfinite(heading) ? VrVector3 { std::sin(heading), std::cos(heading), 0.0f } : VrVector3 { 0.0f, 1.0f, 0.0f };
      const char* from;

      if (head && footL && footR && vrLength(body) > 0.8f * u && std::abs(fm.z - h.z) < 0.6f * u) {
        g_bedLegs = body * (1.0f / vrLength(body));
        from = "the game's own lying pose (its head to its feet)";
      } else if (apart > 0.5f) {
        g_bedLegs = toFeet * (1.0f / vrLength(toFeet));
        from = "the camera to the player's place";
      } else {
        g_bedLegs = faced;
        from = "the player's heading (the bed's marker)";
      }

      VrVector3 c1, c3;
      bool nodes = cameraNodes(c1, c3);

      if (logs++ < 80)
        Logger::info(str::format("VR: Bed: IN BED (", sleeping ? str::format("the game's sleep state ", sit, ", ", sitSleepName(sit)) : std::string("the opening's scripted bed: sit state 0, movement off, the camera low"),
          "): lying on the back, the legs ", int(std::atan2(g_bedLegs.x, g_bedLegs.y) * 57.29578f), " deg (from ", from, "; the player's heading ",
          int(heading * 57.29578f), " deg); cm from the player's place (world x y z): the eyes ", where(eyes), ", the game's head ", where(h), ", its feet ", where(fm),
          nodes ? str::format(", Camera1st ", where(c1), ", Camera3rd ", where(c3)) : std::string("")));
    } else if (!bed && g_bedNow) {
      if (logs++ < 80)
        Logger::info(str::format("VR: Bed: out of bed (the game's sit/sleep state ", sit, ", ", sitSleepName(sit), "; movement ", movable ? "free" : "off",
          ", the eyes ", apart, " m from the player's place, ", up, " m over it)"));
    }

    g_bedNow = bed;
    return bed;
  }


  // 13/11 (user: after a new game the body's shape is right but the CLOTHES are black or missing, until a dialogue opens).
  // The log (sessao-1244): the Vault 21 Jumpsuit put on during the character menus (L914) and the body shown at once
  // (L923); the parts' log only said the count (6, unchanged), so nothing showed what was attached. The game attaches the
  // outfit to the third-person model while it is culled (first person); a model attached so gets its property state
  // (textures, shaders) only from NiAVObject::UpdateProperties (0x00A5A040), and a part that is its own BSFadeNode starts
  // faded out (fCurrentFade +0xB8), faded in only as the game's own cull sees it. Here, each time the body's parts change
  // (another 3D, an outfit put on or off): the parts and their state logged (name, class, culled, fade, meshes, culled,
  // without a shader property, base texture not made yet), again 3 s later; with d3d9.vrBodyPartsRefresh (True) the
  // root's properties updated once, and a part faded out set to its full fade while the body is shown
  namespace {
    bool     g_partsRefresh = true;
    // 06/12 (perf; log 1536-1910: each census 359-420 VirtualQuery calls, 62-87 ms in the body block, 15 'Block hitch (body)'): d3d9.vrBodyPartsCensus
    bool     g_partsCensusOn = false;
    uint32_t g_partsSignature = 0;
    float    g_partsCensusIn = -1.0f;
    uint32_t g_partsCensuses = 0;
    float       g_partsCensusSoon = 0.0f;
    const char* g_partsCensusWhy  = "";
    constexpr uintptr_t UpdateProperties = 0x00A5A040;
    constexpr uint8_t   UpdatePropertiesPrologue[] = { 0x51, 0x56, 0x8B, 0xF1, 0x6A, 0x00, 0xB9, 0xA0, 0x42, 0x1F, 0x01 };
    constexpr uintptr_t FadeLast = 0xB4, FadeCurrent = 0xB8;

    const char* rttiName(uintptr_t object) {
      uintptr_t table = VrGameMemory::readable(object, 4) ? read<uintptr_t>(object, 0) : 0;
      uintptr_t fn = table && VrGameMemory::readable(table + 8, 4) ? read<uintptr_t>(table, 8) : 0;

      if (!fn || !VrGameMemory::readable(fn, 4))
        return "?";

      uintptr_t rtti = reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(fn)(object, nullptr);
      const char* label = rtti && VrGameMemory::readable(rtti, 4) ? read<const char*>(rtti, 0) : nullptr;
      return label && VrGameMemory::readable(reinterpret_cast<uintptr_t>(label), 1) ? label : "?";
    }

    bool isFadeNode(uintptr_t object) {
      return !std::strcmp(rttiName(object), "BSFadeNode") && VrGameMemory::readable(object, FadeCurrent + 4);
    }

    // 13/11 (447c: the seated body posed right in the Titan, never seen; the alpha fix's line never logged): what the game
    // has for the player's 3D while seated, for 2 s after sitting down at 5 a second, then every 10 s; the Vertibird's seat
    // logged the same way to compare (it shows there)

    void seatDiag(uintptr_t object, uintptr_t root, const VrVector3& eyes, bool titan, float dt) {
      SeatDiag& d = g_seatDiag;

      if (!g_seatDiagOn) {
        d.on = false;
        return;
      }

      if (!d.on || d.titan != titan) {
        d = SeatDiag { };
        d.on = true;
        d.titan = titan;
      }

      d.time += dt;

      if (d.time < d.next || d.lines >= 80)
        return;

      d.next = d.time < 2.0f ? d.time + 0.2f : d.time + 10.0f;
      d.lines++;
      const float u = VrGameUnitsPerMetre;
      auto cm = [&] (const VrVector3& p) {
        VrVector3 x = p - eyes;
        return str::format(int(x.x * 100.0f / u), " ", int(x.y * 100.0f / u), " ", int(x.z * 100.0f / u));
      };
      // the high process: level, its max alpha (+0x2B0, what the fade node draws with), the actor's own getter (vtable +0x420)
      uintptr_t process = VrGameMemory::readable(object + VrGame::ActorProcess, 4) ? read<uintptr_t>(object, VrGame::ActorProcess) : 0;
      int level = process && VrGameMemory::readable(process + 0x28, 1) ? int(read<uint8_t>(process, 0x28)) : -1;
      float maxAlpha = process && VrGameMemory::readable(process + 0x2B0, 4) ? read<float>(process, 0x2B0) : -1.0f;
      uintptr_t table = read<uintptr_t>(object, 0);
      uintptr_t getter = table && VrGameMemory::readable(table + 0x420, 4) ? read<uintptr_t>(table, 0x420) : 0;
      float actorAlpha = getter >= 0x00401000 && getter < 0x00E00000 ? reinterpret_cast<float (__thiscall*)(uintptr_t)>(getter)(object) : -1.0f;
      // the root, its bound, its parent
      uint32_t flags = read<uint32_t>(root, VrGame::ObjectFlags);
      uintptr_t bound = read<uintptr_t>(root, VrGame::ObjectWorldBound);
      std::string boundText = bound && VrGameMemory::readable(bound, 16)
        ? str::format(cm(read<VrVector3>(bound, 0)), " r ", int(read<float>(bound, 12) * 100.0f / u)) : std::string("none");
      uintptr_t parent = read<uintptr_t>(root, VrGame::ObjectParent);
      std::string parentText = "none";

      if (parent && VrGameMemory::readable(parent, 0xC0)) {
        uintptr_t pb = read<uintptr_t>(parent, VrGame::ObjectWorldBound);
        parentText = str::format(rttiName(parent), " '", name(parent) ? name(parent) : "", "' flags 0x", std::hex, read<uint32_t>(parent, VrGame::ObjectFlags), std::dec,
          pb && VrGameMemory::readable(pb, 16) ? str::format(" bound ", cm(read<VrVector3>(pb, 0)), " r ", int(read<float>(pb, 12) * 100.0f / u)) : std::string(""));
      }

      // the meshes: culled, and their shader alpha (+0x28) and fade alpha (+0x2C, SetAlphaOnNode's)
      static const bool canProperty = VrGameMemory::matches(VrGame::ObjectGetProperty, VrGame::ObjectGetPropertyPrologue, sizeof(VrGame::ObjectGetPropertyPrologue));
      uint32_t meshes = 0, culled = 0, lowAlpha = 0, lowFade = 0;
      float minAlpha = 1.0f, minFade = 1.0f;
      std::string firstCulled;

      vrVisitGameObjects(root, 40, [&] (uintptr_t obj, uint32_t) {
        uintptr_t t = VrGameMemory::readable(obj, 4) ? read<uintptr_t>(obj, 0) : 0;
        uintptr_t asGeometry = t && VrGameMemory::readable(t + 0x18, 4) ? read<uintptr_t>(t, 0x18) : 0;
        uintptr_t geometry = asGeometry ? reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(asGeometry)(obj, nullptr) : 0;

        if (!geometry || !VrGameMemory::readable(geometry, 0xC0))
          return;

        meshes++;

        if (read<uint32_t>(geometry, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled) {
          culled++;

          if (firstCulled.empty() && name(geometry))
            firstCulled = name(geometry);
        }

        uintptr_t property = canProperty ? reinterpret_cast<uintptr_t (__thiscall*)(uintptr_t, uint32_t)>(VrGame::ObjectGetProperty)(geometry, VrGame::ShadePropertyType) : 0;

        if (property && VrGameMemory::readable(property, 0x30)) {
          float a = read<float>(property, 0x28), f = read<float>(property, 0x2C);
          lowAlpha += a < 0.99f ? 1 : 0;
          lowFade  += f < 0.99f ? 1 : 0;
          minAlpha = std::min(minAlpha, a);
          minFade  = std::min(minFade, f);
        }
      });

      d.rootAt = position(root);
      Logger::info(str::format("VR: Body seat diag (", titan ? "Titan" : "Vertibird", ", ", d.time, " s seated): process level ", level, ", max alpha (+0x2B0) ", maxAlpha,
        ", the actor's alpha ", actorAlpha, " | root ", rttiName(root), " flags 0x", std::hex, flags, std::dec, (flags & VrGame::ObjectFlagAppCulled) ? " CULLED" : "",
        isFadeNode(root) ? str::format(" fade ", read<float>(root, FadeCurrent)) : std::string(""), " scale ", read<float>(root, VrGame::ObjectWorldScale),
        " at ", cm(position(root)), " cm from the eyes, bound ", boundText, " | parent ", parentText, " | ", meshes, " meshes, ", culled, " culled",
        firstCulled.empty() ? std::string("") : str::format(" (first '", firstCulled, "')"), ", ", lowAlpha, " with shader alpha < 1 (least ", minAlpha, "), ",
        lowFade, " with fade alpha < 1 (least ", minFade, ")"));
    }

    void partsCensus(uintptr_t root, const char* why) {
      if (!g_partsCensusOn || g_partsCensuses++ >= 40)
        return;

      uintptr_t children = read<uintptr_t>(root, VrGame::NodeChildren);
      uint16_t  count    = read<uint16_t>(root, VrGame::NodeChildCount);
      std::string line = str::format("VR: Body parts (", why, "): the root ", rttiName(root), isFadeNode(root)
        ? str::format(" fade ", read<float>(root, FadeCurrent)) : std::string(""), (read<uint32_t>(root, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled) ? " culled" : "", "; ");
      static const bool canProperty = VrGameMemory::matches(VrGame::ObjectGetProperty, VrGame::ObjectGetPropertyPrologue, sizeof(VrGame::ObjectGetPropertyPrologue));

      for (uint32_t i = 0; children && i < std::min<uint32_t>(count, 24u); i++) {
        uintptr_t child = read<uintptr_t>(children, 4 * i);

        if (!child || !VrGameMemory::readable(child, 0xAC))
          continue;

        const char* label = name(child);
        uint32_t meshes = 0, culled = 0, noShader = 0, noTexture = 0;

        vrVisitGameObjects(child, 24, [&] (uintptr_t object, uint32_t) {
          uintptr_t table = VrGameMemory::readable(object, 4) ? read<uintptr_t>(object, 0) : 0;
          uintptr_t asGeometry = table && VrGameMemory::readable(table + 0x18, 4) ? read<uintptr_t>(table, 0x18) : 0;
          uintptr_t geometry = asGeometry ? reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(asGeometry)(object, nullptr) : 0;

          if (!geometry || !VrGameMemory::readable(geometry, 0xC0))
            return;

          meshes++;

          if (read<uint32_t>(geometry, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled)
            culled++;

          uintptr_t property = canProperty ? reinterpret_cast<uintptr_t (__thiscall*)(uintptr_t, uint32_t)>(VrGame::ObjectGetProperty)(geometry, VrGame::ShadePropertyType) : 0;

          if (!property || !VrGameMemory::readableNow(property, VrGame::ShaderPropertyTextures + 4)) {
            noShader++;
            return;
          }

          // 15/11 (crash5): each pointer of the chain asked of the system now (readable() remembers a region for a frame,
          // and the game frees these while it swaps an outfit), aligned, and the property's table in the game's image
          // (another shader class's +0xAC is no texture set: 0x3AEF6F4A, a float, was followed)
          auto ok = [] (uintptr_t p, size_t n) { return p >= 0x10000 && (p & 3) == 0 && VrGameMemory::readableNow(p, n); };
          uintptr_t propertyTable = read<uintptr_t>(property, 0);

          if (propertyTable < 0x00400000 || propertyTable >= 0x01300000) {
            noShader++;
            return;
          }

          uintptr_t textures = read<uintptr_t>(property, VrGame::ShaderPropertyTextures);
          uintptr_t base = ok(textures, 4) ? read<uintptr_t>(textures, 0) : 0;
          uintptr_t data = ok(base, VrGame::TextureRendererData + 4) ? read<uintptr_t>(base, VrGame::TextureRendererData) : 0;

          if (!ok(data, VrGame::TextureDataD3DTexture + 4) || !read<uintptr_t>(data, VrGame::TextureDataD3DTexture))
            noTexture++;
        });

        line += str::format(i ? " | " : "", label ? label : "?", " (", rttiName(child),
          isFadeNode(child) ? str::format(", fade ", read<float>(child, FadeCurrent)) : std::string(""),
          (read<uint32_t>(child, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled) ? ", CULLED" : "",
          meshes ? str::format(", ", meshes, " meshes", culled ? str::format(", ", culled, " culled") : std::string(""),
            noShader ? str::format(", ", noShader, " WITHOUT a shader property") : std::string(""),
            noTexture ? str::format(", ", noTexture, " base texture NOT MADE") : std::string("")) : std::string(", no mesh"), ")");
      }

      Logger::info(line);
    }
  }

  // 06/12 (perf): the body parts' census lines (a diagnostic of 15/11; each a fresh VirtualQuery per mesh: 62-87 ms a census)
  void vrSetBodyPartsCensus(bool on) {
    g_partsCensusOn = on;
    Logger::info(on ? "VR: Body parts: the census lines on (d3d9.vrBodyPartsCensus; each one 60-90 ms of VirtualQuery in the body block)"
                    : "VR: Body parts: the census lines off (d3d9.vrBodyPartsCensus False; they cost 62-87 ms each in the body block: 06/12 log 1536-1910)");
  }


  void vrSetBodyPartsRefresh(bool on) {
    g_partsRefresh = on;
    Logger::info(on ? "VR: Body parts: a change of the body's parts (another 3D, an outfit) updates their properties, a part faded out is shown (d3d9.vrBodyPartsRefresh)"
                    : "VR: Body parts: changes only logged (d3d9.vrBodyPartsRefresh = False)");
  }


  // Each frame the body is shown, before it is posed
  void vrBodyPartsWatch(uintptr_t root, float dt) {
    uintptr_t children = read<uintptr_t>(root, VrGame::NodeChildren);
    uint16_t  count    = read<uint16_t>(root, VrGame::NodeChildCount);
    uint32_t  signature = 2166136261u ^ uint32_t(root);

    for (uint32_t i = 0; children && i < std::min<uint32_t>(count, 64u); i++)
      signature = (signature ^ read<uint32_t>(children, 4 * i)) * 16777619u;

    if (signature != g_partsSignature) {
      bool first = g_partsSignature == 0;
      g_partsSignature = signature;

      // 15/11 (user, PvP: "I respawn WITHOUT THE BODY"; renascer2 log: after NVCoop's Reset3DState the root had only Bip01
      // (1 mesh) and Camera3rd, against 6 parts before): told to vr_net (a PvP respawn asks the game for the 3D again)
      static uint32_t mostParts = 0;
      mostParts = std::max<uint32_t>(mostParts, count);
      if (!first && count <= 2 && mostParts >= 4)
        vrNetBodyPartsLost(count, mostParts);
      static const bool canUpdate = VrGameMemory::matches(UpdateProperties, UpdatePropertiesPrologue, sizeof(UpdatePropertiesPrologue));
      // 15/11 (crash5: AV in partsCensus' walk reading 0x3AEF6F4A, PvP lobby while NVCoop put the class outfit on): the
      // census is no longer taken on the frame the parts change (the game is swapping the 3D, its old meshes and shader
      // properties freed under the walk): 0.5 s after the last change, and again 3 s after
      g_partsCensusSoon = 0.5f;
      g_partsCensusWhy  = first ? "first seen, 0.5 s on" : "0.5 s after the change";

      if (g_partsRefresh && canUpdate) {
        reinterpret_cast<void (__fastcall*)(uintptr_t, void*)>(UpdateProperties)(root, nullptr);
        static uint32_t said = 0;

        if (said++ < 40)
          Logger::info("VR: Body parts: their properties updated (NiAVObject::UpdateProperties on the body's root)");
      }

      g_partsCensusIn = 3.0f;
    }

    if (g_partsCensusSoon > 0.0f && (g_partsCensusSoon -= dt) <= 0.0f)
      partsCensus(root, g_partsCensusWhy);

    if (g_partsCensusIn > 0.0f && (g_partsCensusIn -= dt) <= 0.0f)
      partsCensus(root, "3 s after the change");

    // A part faded out (a BSFadeNode the game's own cull has not faded in, the body culled in first person)
    if (g_partsRefresh) {
      static uint32_t fadeLogs = 0;
      auto unfade = [&] (uintptr_t node) {
        if (!isFadeNode(node))
          return;

        float fade = read<float>(node, FadeCurrent);

        if (std::isfinite(fade) && fade < 0.99f) {
          if (fadeLogs++ < 20) {
            const char* label = name(node);
            Logger::info(str::format("VR: Body parts: '", label ? label : "?", "' faded to ", fade, ": shown at its full fade"));
          }

          write<float>(node, FadeLast, 1.0f);
          write<float>(node, FadeCurrent, 1.0f);
        }
      };

      unfade(root);

      for (uint32_t i = 0; children && i < std::min<uint32_t>(count, 64u); i++) {
        uintptr_t child = read<uintptr_t>(children, 4 * i);

        if (child && VrGameMemory::readable(child, 0xAC))
          unfade(child);
      }
    }
  }


  bool vrParachuteThirdPerson();
  bool vrPowerArmorThirdActive();

  void VrPlayerBody::update(bool active, const VrVector3& eyes, const VrVector3& look, const VrVector3& up,
      const VrBodyHands& hands, float dt, const VrBodyTracked* tracked) {
    // Whatever was left posed (the eyes not drawn since) goes back first
    restore();
    g_selfieHeadKnown = false;

    uintptr_t object = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? read<uintptr_t>(VrGame::Player, 0) : 0;
    uintptr_t state  = object ? read<uintptr_t>(object, RefRenderState) : 0;
    uintptr_t root   = state && VrGameMemory::readable(state, RenderStateRoot + 4) ? read<uintptr_t>(state, RenderStateRoot) : 0;

    // The game's own third-person view shows it as it is
    bool firstPerson = object && !read<uint8_t>(object, VrGame::PlayerThirdPerson);

    // 09/11 (user: "the character does not show in third person"; the log: "the third-person model flags 0x40884007 (culled)"): the game showed it as the view
    // changed, and restore() just put back the flag saved while it was hidden, in the first person. Under a parachute it is shown, its hands on the handles, nothing in them
    {
      static bool weaponHidden = false;
      bool chuteThird = vrParachuteThirdPerson();

      if (root && (chuteThird || weaponHidden)) {
        if (chuteThird)
          write(root, VrGame::ObjectFlags, read<uint32_t>(root, VrGame::ObjectFlags) & ~VrGame::ObjectFlagAppCulled);

        // 18/11: in the power armour's third person the weapon stays in his hands
        bool hideWeapon = chuteThird && !vrPowerArmorThirdActive();

        if (uintptr_t weapon = vrFindGameObject(root, "Weapon", SkeletonDepth)) {
          uint32_t flags = read<uint32_t>(weapon, VrGame::ObjectFlags);
          write(weapon, VrGame::ObjectFlags, hideWeapon ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled));
        }
      }

      weaponHidden = chuteThird;
    }

    active = active && g_enabled && root && firstPerson && resolve(root);

    // 14/11 (vrBodyHideStray, above vrSetBodyHideStray): a skeleton left where the downed ragdoll lay, metres from the
    // player, is not posed nor drawn (its skin stretched into spikes across the distance); back once it is near again
    g_strayClock += std::max(dt, 0.0f);

    // 16/11: the PvP respawn's get-up at once (g_respawnPrimeAt above)
    {
      bool downNow = vrNetPvpInstantRespawn() && vrNetDownWithin(0.25);
      if (g_respawnWasDown && !downNow && g_strayGetUp) {
        g_respawnPrimeAt = g_strayClock + 0.2;
        // 18/11 (preso-vert): what the last episode left (given up, its start kept) no longer blocks this respawn's get-up
        int life = object && VrGameMemory::readable(object + ActorLifeState, 4) ? int(read<uint32_t>(object, ActorLifeState)) : -1;
        bool fields = object && VrGameMemory::readable(object + VrGame::PlayerDisabledControls, 4);
        Logger::info(str::format("VR: Body: PvP respawn: states now: knock ", knockState(object), ", life ", life,
          ", third person ", fields ? int(read<uint8_t>(object, VrGame::PlayerThirdPerson)) : -1,
          ", temporary third person ", fields ? int(read<uint8_t>(object, VrGame::PlayerCurrentThirdPerson)) : -1,
          ", controls off 0x", std::hex, fields ? int(read<uint8_t>(object, VrGame::PlayerDisabledControls)) : -1, std::dec,
          ", piloting the aircraft ", vrAircraftPiloting() ? 1 : 0, ", pilot seat ", g_hasPilotSeat ? 1 : 0,
          ", spectating ", g_bodySpectating.load() ? 1 : 0, ", skeleton away ", g_strayHidden ? 1 : 0,
          "; the last get-up's flags cleared (gave up ", g_getUpGaveUp ? 1 : 0, ", primed ", g_getUpPrimed ? 1 : 0,
          ", driving ", g_respawnDrive ? 1 : 0, ", running since ", g_getUpSince >= 0.0 ? g_strayClock - g_getUpSince : -1.0, " s)"));
        g_getUpGaveUp  = false;
        g_getUpPrimed  = false;
        g_getUpPrime   = false;
        g_getUpSince   = -1.0;
        g_respawnDrive = false;
        g_standCheckAt = g_strayClock + 6.0;
      }
      g_respawnWasDown = downNow;

      if (g_respawnPrimeAt >= 0.0 && g_strayClock >= g_respawnPrimeAt) {
        bool late = g_strayClock - g_respawnPrimeAt > 2.0;
        int knock = knockState(object);
        float lyingUp = 9.0f;
        float awayM = 0.0f;
        float flatM = 0.0f;
        if (active && m_bones[Head]) {
          lyingUp = (position(m_bones[Head]).z - position(root).z) / VrGameUnitsPerMetre;
          VrVector3 d = position(m_bones[Head]) - position(root);
          awayM = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) / VrGameUnitsPerMetre;
          flatM = std::sqrt(d.x * d.x + d.y * d.y) / VrGameUnitsPerMetre;
        }
        bool held = g_strayHidden || g_strayClock - g_strayLastSeen < 1.0 || (std::isfinite(lyingUp) && lyingUp < 1.1f);
        // 17/11 (logs-1611 nave-preso: the skeleton 23 m off, left by the Vertibird's crash; the knock put at 3 made him
        // unconscious, life state 6: NVCoop's "down" again and stuck in third person): never primed farther than 8 m
        // 18/11 (preso-vert: 6.26 m across but 13.64 m below): far in any direction (farForGetUp); the 3D made again at
        // his place instead of a get-up onto it
        bool farAway = active && m_bones[Head] && farForGetUp(flatM, lyingUp);
        if (!late && farAway) {
          Logger::info(str::format("VR: Body: PvP respawn: the skeleton ", flatM, " m across and ", lyingUp, " m up from his place (", awayM,
            " m; a vehicle's wreck?): no get-up primed (it would lay him onto it), the player put up directly"));
          g_respawnPrimeAt = -1.0;
          queueStandUp("the skeleton far at the respawn");
        } else if (!late && knock > 0 && !g_getUpPrimed && g_getUpSince < 0.0) {
          // Still knocked at the respawn, the skeleton near: the game's machine driven to its end (it was left alone)
          g_respawnPrimeAt = -1.0;
          g_getUpGaveUp = false;
          g_getUpSince = g_strayClock;
          g_getUpCalls = 0;
          g_getUpFrom = knock;
          g_getUpLastState = knock;
          g_respawnDrive = true;
          Logger::info(str::format("VR: Body: PvP respawn: still knocked (state ", knock, "), the skeleton ", awayM, " m off: the game's get-up driven to its end"));
        } else if (late || g_getUpPrimed || g_getUpSince >= 0.0 || knock != 0) {
          g_respawnPrimeAt = -1.0;
        } else if (held) {
          g_respawnPrimeAt = -1.0;
          g_getUpPrimed = true;
          g_getUpPrime = true;
          g_getUpGaveUp = false;
          g_getUpSince = g_strayClock;
          g_getUpCalls = 0;
          g_getUpFrom = 3;
          g_getUpLastState = 3;
          g_respawnDrive = true;
          Logger::info(str::format("VR: Body: PvP respawn: the ragdoll still holds the skeleton (its head ", lyingUp * 100.0f,
            " cm over the feet", g_strayHidden ? ", away" : "", "): the game's get-up primed at once, not after walking off it"));
        }
      }

      // Driven until standing even with the skeleton near (the stray block below only drives it while away)
      if (g_respawnDrive || g_getUpSince >= 0.0) {
        int life = VrGameMemory::readable(object + ActorLifeState, 4) ? int(read<uint32_t>(object, ActorLifeState)) : -1;
        if (life == 6 && vrNetPvpInstantRespawn()) {
          // 17/11 (nave-preso): our knock made him unconscious: given up
          // 18/11 (preso-vert): the knock is no longer written 0 in the middle of the machine (it left the ragdoll's
          // Havok state and the temporary third person on: lying, unable to walk); he is put up directly instead
          Logger::warn("VR: Body: PvP: the get-up made the player unconscious (life state 6): given up, the player put up directly (no second get-up)");
          g_respawnDrive = false;
          g_getUpGaveUp = true;
          g_getUpPrime = false;
          g_getUpSince = -1.0;
          queueStandUp("the get-up made him unconscious");
        }
      }

      // 18/11: 6 s after the respawn he must be up; if not (knocked, the get-up's third person, or the get-up given up),
      // put up directly. Proved in the log either way
      if (g_standCheckAt >= 0.0 && g_strayClock >= g_standCheckAt) {
        g_standCheckAt = -1.0;
        int knock = knockState(object);
        int life = object && VrGameMemory::readable(object + ActorLifeState, 4) ? int(read<uint32_t>(object, ActorLifeState)) : -1;
        bool fields = object && VrGameMemory::readable(object + VrGame::PlayerDisabledControls, 4);
        int temp = fields ? int(read<uint8_t>(object, VrGame::PlayerCurrentThirdPerson)) : 0;
        int ctrl = fields ? int(read<uint8_t>(object, VrGame::PlayerDisabledControls)) : 0;
        float headUp = active && m_bones[Head] ? (position(m_bones[Head]).z - position(root).z) / VrGameUnitsPerMetre : 9.0f;
        bool downAgain = vrNetDownWithin(1.0) || life == 1 || life == 2;
        bool stuck = !downAgain && (knock > 0 || (temp && (ctrl & 1)) || (g_getUpGaveUp && headUp < 1.0f));
        Logger::info(str::format("VR: Body: PvP respawn +6 s: knock ", knock, ", life ", life, ", temporary third person ", temp, ", controls off 0x",
          std::hex, ctrl, std::dec, ", head ", headUp, " m over the feet", downAgain ? " (down again: not checked)" : "",
          stuck ? ": STILL DOWN, put up directly" : ": up"));
        if (stuck) {
          g_respawnDrive = false;
          g_getUpGaveUp = true;
          g_getUpSince = -1.0;
          queueStandUp("still down 6 s after the respawn");
        }
      }

      if (g_respawnDrive) {
        int knock = knockState(object);
        if (g_getUpSince < 0.0 || g_strayClock - g_getUpSince > GetUpMost || (knock == 0 && g_getUpCalls > 0)) {
          if (knock == 0 && g_getUpCalls > 0)
            Logger::info(str::format("VR: Body: PvP respawn: get-up done in ", g_getUpCalls, " turns, ", g_strayClock - std::max(g_getUpSince, 0.0), " s"));
          g_respawnDrive = false;
          if (!g_strayHidden) {
            g_getUpSince = -1.0;
            g_getUpPrimed = false;
            g_getUpPrime = false;
          }
        } else if (!g_getUpQueued && (knock > 0 || g_getUpPrime)) {
          g_getUpQueued = true;
          vrNvseRunOnMainLoop([] { runGetUp(); }, "body: the game's get-up at the PvP respawn");
        }
      }
    }

    // 29/11 stage 16 (Warthog): in its seats (and 2 s after) the mod's H4WSeatFrame carries the skeleton away from the actor on purpose,
    // the body is ours there: no stray test (the f9d9 turret: the body hidden again and again, 2.3-2.4 m 'away')
    if (active && (g_hideStray || g_strayGetUp) && !g_hasPilotSeat && m_bones[Head] && !vrWarthogSeated()) {   // stage 21: seated only
      VrVector3 headAt = position(m_bones[Head]);
      VrVector3 placeAt = position(root);
      float flat = std::sqrt((headAt.x - placeAt.x) * (headAt.x - placeAt.x) + (headAt.y - placeAt.y) * (headAt.y - placeAt.y)) / VrGameUnitsPerMetre;
      float up = (headAt.z - placeAt.z) / VrGameUnitsPerMetre;
      bool stray = std::isfinite(flat) && std::isfinite(up) && (flat > StrayFlat || up < StrayDown || up > StrayUp);
      int knock = knockState(object);

      if (stray) {
        g_strayLastSeen = g_strayClock;
        g_strayFrames++;
        g_strayMost = std::max(g_strayMost, flat);

        if (!g_strayHidden) {
          g_strayHidden = true;
          int life = VrGameMemory::readable(object + ActorLifeState, 4) ? int(read<uint32_t>(object, ActorLifeState)) : -1;
          Logger::info(str::format("VR: Body: its skeleton is away from the player (its head ", int(flat * 100.0f), " cm across, ", int(up * 100.0f),
            " cm up from his place), knock state ", knock, ", life state ", life, knock > 0 ? " (the ragdoll still holds it: the game's knock machine is skipped in first person)" : "",
            g_hideStray ? ": not drawn until it is back (d3d9.vrBodyHideStray)" : ""));
        }

        // 15/11: knock state 0 and still away for 20 frames (a PvP respawn / a co-op revive whose knockout never went
        // through the machine): primed once to 3 on the main loop, then driven as below
        // 16/11 (PvP): primed at once (the respawn's ragdoll is never a body still settling)
        // review S1: 3 frames, and only when we were down in the last 10 s (a healthy teleport is never knocked down)
        bool instant = vrNetPvpInstantRespawn() && vrNetDownWithin(10.0);
        // 29/11 stage 16 (the f9d9 exit, 'cai no chao com os bracos tudo cagado'): out of the Warthog the mod's seat frames left the
        // skeleton 2-3 m off for 20 frames with knock state 0; this primed a knock-down (3) and the game's get-up animation played (him on
        // the ground, third person 2.6 s). Never primed within 15 m of the Warthog (a real knock-down there has its knock state > 0)
        if (g_strayGetUp && knock == 0 && !g_getUpPrimed && !g_getUpGaveUp && g_strayFrames >= (instant ? 3u : 20u) && !vrWarthogNear()
            && !(instant && farForGetUp(flat, up))) {   // 17/11, 18/11 (down 13.64 m): not for a skeleton left far by a vehicle (see the respawn prime)
          g_getUpPrimed = true;
          g_getUpPrime = true;
          knock = 3;  // for the lines below; runGetUp writes it
        }

        // 14/11 (d3d9.vrBodyStrayGetUp): the game's own get-up run on the third-person animation while it is knocked
        if (g_strayGetUp && knock > 0 && !g_getUpGaveUp && !(instant && farForGetUp(flat, up))) {
          if (g_getUpSince < 0.0) {
            g_getUpSince = g_strayClock;
            g_getUpCalls = 0;
            g_getUpFrom = knock;
            g_getUpLastState = knock;
            Logger::info(str::format("VR: Body: revive: the ragdoll still held the skeleton ", flat, " m away (knock state ", knock,
              "): ending it by the game's own get-up (0x00920150 run on the third-person animation each frame)"));
          }

          if (g_strayClock - g_getUpSince > GetUpMost) {
            g_getUpGaveUp = true;
            int life = VrGameMemory::readable(object + ActorLifeState, 4) ? int(read<uint32_t>(object, ActorLifeState)) : -1;
            Logger::warn(str::format("VR: Body: revive: the game's get-up did not end the knock in ", GetUpMost, " s (", g_getUpCalls,
              " turns, knock state ", g_getUpFrom, " -> ", knock, ", life state ", life, "; it waits for life state not 6 and fatigue not below 0): left to the game"));
          } else if (!g_getUpQueued) {
            g_getUpQueued = true;
            vrNvseRunOnMainLoop([] { runGetUp(); }, "body: the game's get-up after a revive");
          }
        }
      } else if (g_strayHidden && g_strayClock - g_strayLastSeen > StrayHold) {
        g_strayHidden = false;
        Logger::info(str::format("VR: Body: its skeleton back with the player in ", g_strayFrames, " frames (head ", int(flat * 100.0f), " cm across, ", int(up * 100.0f),
          " cm up): drawn again (the farthest ", g_strayMost, " m", g_getUpPrimed ? "; its knock state was 0, put at 3 for the get-up" : "",
          g_getUpSince >= 0.0 ? str::format("; by the game's get-up: knock state ", g_getUpFrom, " -> ", knock, " in ", g_getUpCalls, " turns, ",
            g_strayClock - g_getUpSince, " s") : std::string(), ")"));
        g_strayFrames = 0;
        g_strayMost = 0.0f;
        g_getUpSince = -1.0;
        g_getUpGaveUp = false;
        g_getUpPrimed = false;
        g_getUpPrime = false;
      }

      if (g_strayHidden && g_hideStray)
        active = false;
    }

    if (g_bodySpectating.load())
      active = false;

    if (active != m_shown)
      Logger::info(active ? "VR: Body: shown under the headset"
                 : g_strayHidden ? "VR: Body: not shown (its skeleton is away from the player)" : "VR: Body: not shown (third person, a vehicle, a menu)");

    m_shown = active;

    if (!active) {
      m_hasYaw = false;
      return;
    }

    const float u = VrGameUnitsPerMetre;

    // 06/11 (user, a print seated, "the math"; the log: moved 25 to 33 cm off its seat by the rule for standing, turned
    // with the player's own shoulders): seated, the body stays as the game seats it, and the eyes come down to it
    // (updateSeatedEyes)
    // 13/11: the body's parts watched (black or missing clothes after a new game), and a bed lies instead of sitting
    vrBodyPartsWatch(root, dt);
    const bool bed = vrBodyBedUpdate(object, eyes, m_bones[Head], m_bones[LeftFoot], m_bones[RightFoot]) && !g_hasPilotSeat;
    // 13/11 (user, a print: on the Vertibird's bed only the hands and the Pip-Boy, the mattress under the view; the log
    // L2791 "Body lying diag (cm from the eyes): ... pelvis -17 0 -77 ... feet L 29 -20 -153": the body hung UPRIGHT under
    // the eyes, through the mattress): lying, its spine was fitted from a hip on the player's place (rootAt, the cabin's
    // floor 1.71 m under the eyes) up to the neck, so it stood. A bed (ours or the Vertibird's): the hip on the mattress
    const bool bedLike = g_bedLie && (bed || (g_standing && g_standingLying));
    const float mattressZ = eyes.z - BedEyesOverMattress * VrGameUnitsPerMetre;
    bool seated = g_hasPilotSeat || (vrBodySeated() && !bed);
    m_seat += ((seated ? 1.0f : 0.0f) - m_seat) * std::min(dt / 0.4f, 1.0f);

    // 26/10 (the game froze and crashed in Havok, from these refreshes): the skeleton's ragdoll bodies kept out of
    // the posing, their collision objects let go of until the game's pose is back (each refresh put them where the
    // posed bones went: scaled, turned, the arms shrunk to nothing)
    vrVisitGameObjects(root, SkeletonDepth, [this] (uintptr_t node, uint32_t) {
      uintptr_t collision = read<uintptr_t>(node, VrGame::ObjectCollision);

      if (collision) {
        m_collisions.push_back({ node, collision });
        write<uintptr_t>(node, VrGame::ObjectCollision, 0);
      }
    });

    // Every bone brought up from the animation first (the game leaves some of them old in first person)
    refresh(root);

    VrVector3 rootAt = position(root);
    VrGameRotation rootRotation = rotation(root);

    // Everything changed below goes back after the eyes are drawn
    save(root);

    for (uintptr_t bone : m_bones)
      save(bone);

    for (uintptr_t wear : m_headWear)
      save(wear);

    // 30/11 (d3d9.vrBodyChainRest's log): 30 s of lines after a seat is left
    if (g_chainSeatWas && !g_hasPilotSeat)
      g_chainWindow = 30.0f;

    g_chainSeatWas = g_hasPilotSeat;

    // 19/11 (d3d9.vrBodyNoWeaponAnims, MODWVR's): the upper body without the weapon's animations (see NeutralBones); not seated / in a cockpit, first person
    if (g_noWeaponAnims && !g_hasPilotSeat && !(VrGameMemory::readable(object + VrGame::PlayerCurrentThirdPerson, 1) && read<uint8_t>(object, VrGame::PlayerCurrentThirdPerson))) {
      static const bool canSneak = VrGameMemory::matches(VrGame::ActorIsSneaking, VrGame::ActorIsSneakingPrologue, sizeof(VrGame::ActorIsSneakingPrologue));
      bool sneaking = canSneak && (reinterpret_cast<uint32_t (__thiscall*)(uintptr_t)>(VrGame::ActorIsSneaking)(object) & 0xFF) != 0;
      NeutralPose& neutral = g_neutral[sneaking ? 1 : 0];
      uintptr_t nodes[NeutralCount] = { };

      for (uint32_t i = 0; i < NeutralCount; i++)
        nodes[i] = vrFindGameObject(root, NeutralBones[i], SkeletonDepth);

      // 30/11 (d3d9.vrBodyChainRest; user: the chest pouch wrong after leaving the Warthog, on a right turn): the nodes between the
      // pelvis and the upper arms / head that are not Bip01 bones: the mod's H4W* put at rest (identity, no offset) for our drawing
      // (saved, given back after it), any other only logged. Every 2 s for 30 s after a seat, and while the chest squaring is at its clamp
      {
        g_chainWindow = std::max(g_chainWindow - dt, 0.0f);
        g_chainLogWait -= dt;
        std::string turnedList;
        bool fixedAny = false;
        const uint32_t ends[3] = { 9, 10, 6 };   // Bip01 L UpperArm, R UpperArm, Head (NeutralBones)
        uintptr_t seen[24];
        uint32_t seenCount = 0;

        for (uint32_t e = 0; e < 3; e++) {
          uintptr_t end = nodes[ends[e]];

          for (uintptr_t o = end ? read<uintptr_t>(end, VrGame::ObjectParent) : 0; o && o != root && o != nodes[0]; o = read<uintptr_t>(o, VrGame::ObjectParent)) {
            const char* name = read<const char*>(o, VrGame::ObjectName);
            bool named = name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 4);

            if (named && !std::strncmp(name, "Bip01", 5))
              continue;

            bool dup = false;

            for (uint32_t k = 0; k < seenCount; k++)
              dup = dup || seen[k] == o;

            if (dup || seenCount >= 24)
              continue;

            seen[seenCount++] = o;
            VrGameRotation r = read<VrGameRotation>(o, VrGame::ObjectLocalRotation);
            VrVector3 t = read<VrVector3>(o, VrGame::NodeLocalTranslate);
            float angle = vrRotationAngle(r, VrGameRotation()) * 57.29578f;
            float cm = vrLength(t) / VrGameUnitsPerMetre * 100.0f;
            bool h4w = named && !std::strncmp(name, "H4W", 3);

            if (angle < 0.2f && cm < 0.5f)
              continue;

            if (h4w && g_chainRest) {
              save(o);
              write(o, VrGame::ObjectLocalRotation, VrGameRotation());
              write(o, VrGame::NodeLocalTranslate, VrVector3 { });
              fixedAny = true;
            }

            turnedList += str::format(turnedList.empty() ? "" : ", ", named ? name : "?", " ", int(angle), " deg ", int(cm), " cm",
              h4w ? (g_chainRest ? " (put at rest)" : " (left: key off)") : " (not H4W*, left)");
          }
        }

        if (fixedAny)
          refresh(root);

        bool clamped = std::abs(g_squaredRaw) > ChestSquareMax + 0.01f;

        if (g_chainLines < 300 && g_chainLogWait <= 0.0f && (g_chainWindow > 0.0f || clamped || !turnedList.empty())) {
          g_chainLogWait = 2.0f;
          g_chainLines++;
          Logger::info(str::format("VR: Body chain: ", turnedList.empty() ? std::string("no inserted node turned between the pelvis and the arms / head") : "inserted nodes turned: " + turnedList,
            "; the chest squaring last frame ", int(g_squaredRaw * 57.29578f), " deg before its clamp (", int(ChestSquareMax * 57.29578f), ")",
            g_chainWindow > 0.0f ? str::format(" [", int(30.0f - g_chainWindow), " s after a seat]") : std::string()));
        }
      }

      if (!VrWeaponDrawn::weaponOut()) {
        // No weapon out: this is the pose to keep
        for (uint32_t i = 0; i < NeutralCount; i++) {
          if (nodes[i]) {
            neutral.rotation[i]    = read<VrGameRotation>(nodes[i], VrGame::ObjectLocalRotation);
            neutral.translation[i] = read<VrVector3>(nodes[i], VrGame::NodeLocalTranslate);
          }

          neutral.has[i] = nodes[i] != 0;
        }

        neutral.known = nodes[0] != 0;
      }

      loadRestPose();

      // MODWVR's: the rest turns, from the first frame a weapon is out; else the pose seen with no weapon out
      const NeutralPose& base = g_rest.known ? g_rest : neutral;

      if (VrWeaponDrawn::weaponOut() && base.known) {
        uintptr_t head = nodes[6], pelvis = nodes[0], nonAccum = vrFindGameObject(root, "Bip01 NonAccum", SkeletonDepth);
        VrVector3 headWas = head ? position(head) : VrVector3 { }, pelvisWas = pelvis ? position(pelvis) : VrVector3 { };
        VrVector3 nonAccumWas = nonAccum ? position(nonAccum) : VrVector3 { };
        uintptr_t bip01 = vrFindGameObject(root, "Bip01", SkeletonDepth);
        VrVector3 bipAt = bip01 ? position(bip01) - position(root) : VrVector3 { };

        // The NonAccum: its game place kept while no shot was fired, held while firing
        bool firing = vrPlayerFiredWithin(0.6f);
        VrVector3 nonAccumGame = nonAccum ? read<VrVector3>(nonAccum, VrGame::NodeLocalTranslate) : VrVector3 { };

        if (nonAccum && !firing) {
          g_nonAccumHeld.rotation    = read<VrGameRotation>(nonAccum, VrGame::ObjectLocalRotation);
          g_nonAccumHeld.translation = nonAccumGame;
          g_nonAccumHeld.known       = true;
        } else if (nonAccum && g_nonAccumHeld.known) {
          save(nonAccum);
          write(nonAccum, VrGame::ObjectLocalRotation, g_nonAccumHeld.rotation);
          write(nonAccum, VrGame::NodeLocalTranslate, g_nonAccumHeld.translation);
        }

        for (uint32_t i = 0; i < NeutralCount; i++) {
          if (!nodes[i] || !base.has[i])
            continue;

          save(nodes[i]);
          write(nodes[i], VrGame::ObjectLocalRotation, base.rotation[i]);
          write(nodes[i], VrGame::NodeLocalTranslate, base.translation[i]);
        }

        refresh(root);

        uint64_t now = GetTickCount64();

        // 19/11: while firing, 4 lines a second (120 at most): the non-accumulating root's push the rest place took away, the skeleton's root (Bip01, left
        // to the game) from the actor's root along the heading, and the head's (to tell what still moves the body under the head)
        {
          static uint64_t fireLogAt = 0;
          static uint32_t fireLogs = 0, burstFrames = 0;
          static bool wasFiring = false;
          bool firingNow = vrPlayerFiredWithin(0.3f);

          if (firingNow && !wasFiring)
            burstFrames = 0;

          wasFiring = firingNow;

          if (firingNow && fireLogs < 400 && (burstFrames++ < 60 || now - fireLogAt >= 250)) {
            fireLogAt = now;
            fireLogs++;
            VrVector3 actorAt = read<VrVector3>(object, VrGame::RefLocation);
            VrVector3 fwd = { std::sin(m_yaw), std::cos(m_yaw), 0.0f }, rgt = { std::cos(m_yaw), -std::sin(m_yaw), 0.0f };
            // forward / right / up of the body's heading, cm, from the actor's place
            auto fru = [&] (const VrVector3& w) {
              VrVector3 d = (w - actorAt) * (100.0f / VrGameUnitsPerMetre);
              return str::format(int(vrDot(d, fwd)), " ", int(vrDot(d, rgt)), " ", int(d.z));
            };
            VrVector3 c1, c3;
            bool cams = cameraNodes(c1, c3);
            VrVector3 headNow = head ? position(head) - position(root) : VrVector3 { };
            auto cm = [] (const VrVector3& v) { return str::format(int(v.x * 100.0f / VrGameUnitsPerMetre), " ", int(v.y * 100.0f / VrGameUnitsPerMetre), " ",
              int(v.z * 100.0f / VrGameUnitsPerMetre)); };
            Logger::info(str::format("VR: Body fire (fwd right up cm from the actor's place): actor at ", int(actorAt.x), " ", int(actorAt.y), " units; root ", fru(position(root)),
              "; eyes ", fru(eyes), "; Camera1st ", cams ? fru(c1) : std::string("-"), "; NonAccum game local ", cm(nonAccumGame), firing && g_nonAccumHeld.known ? " (held at " + cm(g_nonAccumHeld.translation) + ")" : std::string(" (free)"),
              "; Bip01 ", cm(bipAt), "; head (rest) ", cm(headNow), " from the root; moved under the head ", g_bodyShiftM * 100.0f, " cm (last frame)"));
          }
        }

        if (g_noWeaponAnimLogs < 30 && now - g_noWeaponAnimLogAt > 2000) {
          g_noWeaponAnimLogs++;
          g_noWeaponAnimLogAt = now;
          Logger::info(str::format("VR: Body: weapon anims ignored (", g_rest.known ? "the skeleton's rest pose" : sneaking ? "sneaking pose seen with no weapon" : "standing pose seen with no weapon",
            "): the head would have been ",
            head ? vrLength(position(head) - headWas) / VrGameUnitsPerMetre * 100.0f : 0.0f, " cm and the pelvis ",
            pelvis ? vrLength(position(pelvis) - pelvisWas) / VrGameUnitsPerMetre * 100.0f : 0.0f, " cm off (d3d9.vrBodyNoWeaponAnims)"));
        }
      } else if (VrWeaponDrawn::weaponOut() && g_noWeaponAnimLogs < 30 && GetTickCount64() - g_noWeaponAnimLogAt > 5000) {
        g_noWeaponAnimLogs++;
        g_noWeaponAnimLogAt = GetTickCount64();
        Logger::info("VR: Body: weapon anims NOT ignored yet: no pose without a weapon seen this session (put the weapon away once)");
      }
    }

    write(root, VrGame::ObjectFlags, read<uint32_t>(root, VrGame::ObjectFlags) & ~VrGame::ObjectFlagAppCulled);
    g_shownRoot = root;

    for (uintptr_t wear : m_headWear) {
      const char* label = g_showHead ? name(wear) : nullptr;

      if (g_showHead && !(label && VrGameMemory::readable(reinterpret_cast<uintptr_t>(label), 7) && std::strcmp(label, "Weapon") == 0)) {
        // 03/12 a (the 5b9a log: 'Drivables head: the head bone at scale 0.001, put back to 1' and still "my HEAD disappears"): the mod's
        // own first person also culls the head's parts (face, hair, hat); seen from outside in its rides they are shown (saved, restored)
        uint32_t wf = read<uint32_t>(wear, VrGame::ObjectFlags);

        if ((wf & VrGame::ObjectFlagAppCulled) && vrDrivablesShowHeadFix()) {
          write(wear, VrGame::ObjectFlags, wf & ~VrGame::ObjectFlagAppCulled);
          static uint32_t saidWear = 0;

          if (saidWear++ < 5)
            Logger::info(str::format("VR: Drivables head: a head part ('", label && VrGameMemory::readable(reinterpret_cast<uintptr_t>(label), 1) ? label : "?",
              "') was culled (the mod's own first person): shown in our chase view"));
        }

        continue;
      }

      write(wear, VrGame::ObjectFlags, read<uint32_t>(wear, VrGame::ObjectFlags) | VrGame::ObjectFlagAppCulled);
    }

    // 08/11 (user: "my character seated in it, seeing my body"; then, a print: the chest and armour before the eyes): turned
    // with the aircraft, the spine upright, the thighs ahead and the shins down, the neck where a standing body has it
    // (under and behind the eyes), a little further back; there whatever the head does; the arms still reach the hands
    if (!g_hasPilotSeat) {
      g_seatDiag.on = false;
      g_parentBoundSaid = false;
    }

    // 13/11 (user: "you put the body in, it didn't appear"; the log: 'Body: seated in the Titan's cockpit', 'shown under the
    // headset', the arms 0.00002 m from the controllers, the root fade 1): TitanFallout's script, in first person inside the Titan,
    // runs `Player.SetActorAlpha 0` (in third person 1), and the game draws the player's 3D at the alpha its fade node asks the
    // actor for when drawing (BSFadeNode_GetLinkedActorAlpha 0x0086A050 -> actor vtable +0x420 = 0x008C47F0 -> the high
    // process's max alpha, +0x2B0, written by Actor::SetAlpha 0x008C4790 from SetActorAlpha's UpdateActorPresentation): 0, so
    // the seated body was posed and never seen. Seated in the Titan it is put at 1 here, each frame (the script writes 0
    // again each frame; leaving the Titan the script sets it back to 1 itself)
    // 20/11 (user: "my body does not show" in the P-51; its Resume.gek runs `player.SetActorAlpha 0` on boarding): the same there
    if (g_hasPilotSeat && (g_pilotSeatTitan || g_pilotSeatPlane)) {
      constexpr uintptr_t ProcessLevel = 0x28, ProcessMaxAlpha = 0x2B0;
      uintptr_t process = VrGameMemory::readable(object + VrGame::ActorProcess, 4) ? read<uintptr_t>(object, VrGame::ActorProcess) : 0;
      static uint32_t alphaLogs = 0;

      if (process && VrGameMemory::readable(process, ProcessMaxAlpha + 4) && read<uint8_t>(process, ProcessLevel) == 0) {
        float alpha = read<float>(process, ProcessMaxAlpha);

        if (!(alpha >= 0.999f)) {
          if (alphaLogs < 6 && ++alphaLogs)
            Logger::info(str::format("VR: Body: the player's actor alpha ", alpha, g_pilotSeatPlane ? " (the aircraft script's SetActorAlpha)" : " (TitanFallout's SetActorAlpha in the Titan)", ": set to 1 for the seated body"));

          write<float>(process, ProcessMaxAlpha, 1.0f);
        }
      } else if (alphaLogs < 6 && ++alphaLogs) {
        Logger::info(str::format("VR: Body: seated in the Titan, the player's alpha NOT readable (process ", process ? "level not 0" : "missing", ")"));
      }
    }

    if (g_hasPilotSeat) {
      constexpr float NeckBehindMore = 0.06f;
      const VrGameCameraPose& seat = g_pilotSeat;
      VrGameRotation turned;

      for (uint32_t i = 0; i < 3; i++) {
        turned.m[i][0] = (&seat.right.x)[i];
        turned.m[i][1] = (&seat.forward.x)[i];
        turned.m[i][2] = (&seat.up.x)[i];
      }

      // 03/12 a (user: "look at ALL the real poses of the mod and replicate them on our VR body"; d3d9.vrDrivablesCopyPose): in a New Vegas
      // Drivables ride the skeleton keeps the pose the mod gave it this frame (its root's turn: the skateboard's sideways stance; the
      // pelvis, the legs, the spine: seated, astride, standing), only moved so the neck comes behind our eyes; the arms still reach the
      // controllers (or the grips) below
      const bool copyPose = vrDrivablesCopyPose();
      // 04/12 d (user: "when in THIRD PERSON, keep the MOD's body, not my VR body"): our chase view of a ride: the skeleton left exactly as the
      // mod posed it (none of the fitting below, nor the arms to the controllers; vr_drivables, d3d9.vrDrivablesThirdModPose)
      const bool modPose = copyPose && vrDrivablesModPoseView();

      if (!copyPose) {
        setWorld(root, turned, nullptr);
        refresh(root);
      }

      const Bone seatedLegs[2][3] = { { LeftThigh, LeftCalf, LeftFoot }, { RightThigh, RightCalf, RightFoot } };

      // 13/11 (user, option B: "the cockpit at 0.8, the seat adjusted only in the Titan"): in the Titan the Vertibird's pose with
      // the cockpit's seat (TitanSeat: the spine leaned back so the hips sit forward on the seat ~0.5 m under the eyes, the thighs
      // a little up so the knees show over the console's edge, the shins down and forward to the floor, the whole body moved
      // by up/forward); elsewhere the Vertibird's own numbers
      const bool planeSeat = g_pilotSeatPlane && !g_pilotSeatTitan;
      // 20/11 (user, prints: "in the biplane my body still is not right in the seat", the knees right under the eyes): the
      // Stearman's seat sits low, its legs out to the pedals: 8 cm lower, the thighs level, the shins further out
      const bool stearman = planeSeat && vrOptionsPlaneIsStearman();
      const bool heliSeat = g_pilotSeatHeli && !g_pilotSeatTitan && !planeSeat;
      // 30/11 (user: "my legs show through the car's floor" in third person): the Warthog drawn as a lower car (vr_car_model.cpp): that
      // car's own seated legs (thighs nearly level, shins out forward, the back leaned) instead of the Vertibird's (shins straight down)
      float carThigh = 0.0f, carShin = 0.0f, carRecline = 0.0f, carFloor = 0.0f;
      const bool carSeat = !g_pilotSeatTitan && !planeSeat && !heliSeat && !g_pilotSeatStraddle && vrWarthogSeatActive() && vrCarModelSeatPose(carThigh, carShin, carRecline, carFloor);
      const bool titanSeat = g_pilotSeatTitan || planeSeat || heliSeat || carSeat;
      constexpr float HeliThigh = 0.087f, HeliShin = 0.803f, HeliRecline = 0.175f, HeliUp = 0.05f, HeliForward = 0.0f;
      const float seatThigh = carSeat ? carThigh * 0.0174533f : heliSeat ? HeliThigh : planeSeat ? g_planeSeatThigh : g_titanSeatThigh;
      const float seatShin  = carSeat ? carShin * 0.0174533f : heliSeat ? HeliShin : stearman ? 0.785f : planeSeat ? g_planeSeatShin : g_titanSeatShin;   // its pedals' floor 0.90 m under the eyes
      const float seatRecline = carSeat ? carRecline * 0.0174533f : heliSeat ? HeliRecline : planeSeat ? g_planeSeatRecline : g_titanSeatRecline;
      // 20/11 later (user: "the camera inside my body"; the Maule's +15 cm lift raised the chest to the eyes): the lift moves the cabin only
      const float seatUp = carSeat ? 0.0f : heliSeat ? HeliUp : planeSeat ? g_planeSeatUp : g_titanSeatUp,
                  seatForward = carSeat ? 0.0f : heliSeat ? HeliForward : planeSeat ? g_planeSeatForward : g_titanSeatForward;
      const float thighUp = titanSeat ? std::sin(seatThigh) : -0.262f, thighOn = titanSeat ? std::cos(seatThigh) : 0.965f;
      const float shinOn  = titanSeat ? std::sin(seatShin) : 0.202f,   shinDown = titanSeat ? std::cos(seatShin) : 0.979f;

      for (uint32_t i = 0; i < 2 && !copyPose; i++) {
        VrVector3 side = seat.right * (i ? 1.0f : -1.0f);
        const auto& leg = seatedLegs[i];

        // 14/11: astride a creature (FC spreadRideLegs: the knee out 28, forward 16, down 18 units from the carrier; the shin
        // {side 2, back 8, down 24}): the thighs out to the side, forward and down around its back, the shins down its flanks
        if (g_pilotSeatStraddle) {
          aim(m_bones[leg[0]], position(m_bones[leg[1]]) - position(m_bones[leg[0]]), side * 0.70f + seat.forward * 0.45f - seat.up * 0.55f);
          aim(m_bones[leg[1]], position(m_bones[leg[2]]) - position(m_bones[leg[1]]), side * 0.08f - seat.forward * 0.31f - seat.up * 0.95f);
          continue;
        }

        aim(m_bones[leg[0]], position(m_bones[leg[1]]) - position(m_bones[leg[0]]), seat.forward * thighOn + seat.up * thighUp + side * 0.15f);
        aim(m_bones[leg[1]], position(m_bones[leg[2]]) - position(m_bones[leg[1]]), seat.forward * shinOn - seat.up * shinDown + side * 0.02f);
      }

      if (!copyPose)
        aim(m_bones[Spine], position(m_bones[Neck]) - position(m_bones[Spine]), titanSeat
          ? seat.up * std::cos(seatRecline) - seat.forward * std::sin(seatRecline) : seat.up * 0.99f - seat.forward * 0.06f);

      VrVector3 neck = seat.position - seat.forward * ((EyesForward + g_behind + NeckBehindMore) * u) - seat.up * (EyesUp * u);

      if (titanSeat)
        neck = neck + seat.up * (seatUp * u) + seat.forward * (seatForward * u);

      // 04/12 h (user: "riding the HORSE I'm too close to its head; jumping, its head goes INTO my camera"): a mount's head measured against
      // the eyes each frame and, in our first person, drawn shrunk while nearer than d3d9.vrDrivablesMountHeadHideCm (vr_drivables)
      vrDrivablesMountHeadFrame(eyes);

      // 04/12 b (user: "on the HORSE my body must be adjusted more FORWARD, correctly on the saddle"; the 88c8 log: MARK #11 / #12 the drawn head
      // 36 cm behind the eyes, the mod's own rider's neck 6 cm behind its eye point): on a mount our neck goes on the mod's rider's own place
      // on the saddle, a little back (vr_drivables, d3d9.vrDrivablesMountOnSaddle / MountBehindCm)
      if (copyPose && !modPose && finite(eyes)) {
        VrVector3 mountNeck;

        if (vrDrivablesMountNeck(eyes, mountNeck))
          neck = mountNeck;
      }
      // 03/12 c (user on the skateboard: "the body FAR from the board, the legs wrong"; the 28a8 log: our root 25-43 cm aside of the eyes and
      // 10 cm higher where the mod's rider has it 8 cm aside: the neck was put 40 cm behind the eyes, Corpo atras included, and the whole
      // copied body, feet too, went with it): with the mod's pose copied the root and the feet stay where the mod put them on the ride; only
      // the spine leans toward the neck's place behind our eyes (at most 30 cm; d3d9.vrDrivablesCopyPose)
      if (modPose) {
        // (the mod's pose as it is)
      } else if (copyPose) {
        // 03/12 h (the 8aa3 log, the Vertibird and the alien craft: 'our neck's place 100-295 cm from the mod's rider's neck' while flying,
        // 7-26 cm standing; the head 40-365 cm off the seat point, more the faster): the mod's rider is drawn behind the aircraft it sits in
        // (its pose lags the ride's), the body far from our eyes, the arms short of the hands. In an aircraft the copied body is moved
        // whole onto where the rider's neck stood in the ride (vr_drivables, d3d9.vrDrivablesAirBodyFollow); its pose stays the mod's
        {
          VrVector3 restNeck;

          // 03/12 k (the 5cee log, the alien craft: the neck held behind the eyes but the pelvis 46-48 cm and the root 88-92 cm aside, the ride's
          // root level: the mod banks the rider with its 'RotControl'): the rider turned back upright about its neck first (vr_drivables)
          {
            VrGameRotation undo;
            float bankDeg = 0.0f;

            if (vrDrivablesRiderBank(undo, bankDeg)) {
              VrVector3 pivot = position(m_bones[Neck]);
              VrVector3 placed = pivot + undo * (position(root) - pivot);
              setWorld(root, undo * rotation(root), &placed);
              refresh(root);
            }
          }

          // 03/12 i (the 3e0f log, the alien craft: the rider's neck taken 'standing' 76 cm off the seat point (it hovered), the body then held
          // 41-76 cm to the right of the eyes, MARK #87-#93): the body moved whole onto OUR neck's place behind the eyes, not onto that sample
          if (vrDrivablesRiderNeck(restNeck)) {
            VrVector3 shift = neck - position(m_bones[Neck]);
            float sl = vrLength(shift);

            if (sl > 0.01f * u && sl < 8.0f * u) {
              VrVector3 placed = position(root) + shift;
              setWorld(root, rotation(root), &placed);
              refresh(root);
            }

            static float followSaidAt = -100.0f;
            static float followClock = 0.0f;
            followClock += std::clamp(dt, 0.0f, 0.1f);
            g_followFrames++;

            if (followClock - followSaidAt >= 5.0f) {
              followSaidAt = followClock;
              // 03/12 j (user on the alien craft: "my BODY keeps leaving and coming back to its place"): how many of the copied-pose frames got the move
              Logger::info(str::format("VR: Drivables pose: the mod's rider ", sl / u * 100.0f, " cm off its standing place in the aircraft: our body moved onto it",
                " (d3d9.vrDrivablesAirBodyFollow); moved in ", g_followFrames, " of ", g_followFrames + g_followMissed, " copied-pose frames since the last line"));
              g_followFrames = g_followMissed = 0;
            }
          } else {
            g_followMissed++;
          }
        }

        // 04/12 (user on the skateboard: "my HEAD doesn't stay fixed on the body, it goes UP and DOWN, out of it"; the d6f0 log: the mod's rider
        // crouches, kicks, winds up and lands (its clips Stand_Ride_To_Crouch, Crouch_Ride_Idle, Jump_Start, Hard_Land): the mod's own camera on
        // its head 110-150 cm over the feet in the 'Body diag' lines while our eyes stayed 144-158; 'our neck's place 37-69 cm from the mod's
        // rider's neck' in all 14 lines of the 3 rides, the spine's lean (at most 30 cm) cannot lift a crouched body: the drawn head 17-19 cm under
        // the eyes at MARK #7 / #12 (on foot 6-17) and 86 cm at #14 (the mod's grab, its camera 52 cm over the feet)): for a standing rider whose
        // eyes stay on the seat point the neck is kept under OUR eyes as on foot (EyesForward + the menu's body-behind back, EyesUp down), the
        // spine leans level toward it (at most 30 cm), the pelvis carries the rest (all of the height, at most 20 cm level) and the legs bend or
        // straighten from it to the feet where the mod put them on the ride (their turn kept); only the legs' reach limits the rise
        // (d3d9.vrDrivablesHeadUnderEyes)
        // (the eyes on the seat: not gliding in, not a chase view)
        // 04/12 e (user after 5dc7: "the skateboard is still not good in FIRST person, keep the mod's REAL hand and arm"; the 5dc7 log, first
        // person: the drawn head only 10-35 cm over the pelvis at MARK #5 / #12-#14 and under it at #6 / #15 (the mod's own pose in our third
        // person: 62-63 cm, MARK #10 / #11), the root 58 cm aside at #15; in the 'stand fit' lines the legs short of the hips' place in 38-261 of
        // 241-267 frames and the head 18-42 cm under the eyes on average: the leg / torso re-solve breaks the mod's coherent pose): a standing
        // rider in our first person keeps the mod's whole pose (its arms and hands too: the arm stage below is skipped, our first-person arms
        // hidden) and is only moved whole so its head comes under our eyes as on foot (EyesForward + the menu's body-behind back, EyesUp down):
        // at most 20 cm level, 25 cm up (the feet off the deck in the mod's deepest crouches) and 5 cm down (the feet never sunk in the deck),
        // eased over 0.08 s (d3d9.vrDrivablesSkateModArms)
        // 04/12 f (user: "on motorcycles and bicycles, in first person the mod's rider holding the handlebar too, the RIGHT hand able to shoot")
        // 04/12 g (user after 73de: "in first person on the motorcycle the HAND is not correct"; the 1919 log, the Light scrambler, no weapon out:
        // 'Drivables whole rider ... the mod's head from its place under the eyes mean 26-30 max 33-90 cm -> ... at the limits in 216-255 of
        // 239-255 frames' (L17375, L17502, L17558, L17609, L17653, L17728); MARK #21 / #22 (L17483 / L17511): the seat's eyes, on the mod's
        // rider's head, 18 / 25 cm AHEAD of our eyes = the mod's rider leans forward onto the bars while the player sits up. The whole rider
        // was moved back 20 cm (the clamp) every frame while the bike and its grips stay: its hands drawn ~20 cm behind the handlebar, its
        // seat and feet off the bike too): on a bike the pelvis and the legs stay where the mod put them, the spine leans toward the head's
        // place under the eyes (at most 40 cm, eased 0.08 s) and the mod's hands are reached back onto the grips in the arms' stage below
        // (d3d9.vrDrivablesBikeModRider)
        if (vrDrivablesBikeModRider() && finite(eyes) && m_bones[Head] && m_bones[Spine] && vrLength(eyes - seat.position) < 0.8f * u) {
          struct LeanStats {
            uint32_t frames = 0, atMost = 0;
            float clock = 0.0f, saidAt = 0.0f, before = 0.0f, beforeMax = 0.0f, after = 0.0f, afterMax = 0.0f, lean = 0.0f;
            float ahead = 0.0f, aside = 0.0f, rise = 0.0f;   // the head's place from the mod's head (seat axes), summed
            VrVector3 eased = { };
            bool easedHave = false;
          };
          static LeanStats ls;
          constexpr float LeanMost = 0.40f;
          float ldt = std::clamp(dt, 0.0f, 0.1f);
          VrVector3 headPlace = eyes - seat.forward * ((EyesForward + g_behind) * u) - seat.up * (EyesUp * u);
          VrVector3 headNow = position(m_bones[Head]);
          VrVector3 want = headPlace - headNow;
          float before = vrLength(want);
          bool limited = before > LeanMost * u;

          if (limited)
            want = want * (LeanMost * u / before);

          if (!ls.easedHave || vrLength(want - ls.eased) > 0.6f * u) {
            ls.eased = want;
            ls.easedHave = true;
          } else {
            ls.eased = ls.eased + (want - ls.eased) * std::min(1.0f, ldt / 0.08f);
          }

          VrVector3 spineAt = position(m_bones[Spine]);

          // 05/12: the mod's arms as it posed them, before the lean below turns them with the spine (g_bikeHandPre)
          {
            const Bone upP[2] = { LeftUpperArm, RightUpperArm }, foP[2] = { LeftForearm, RightForearm }, wrP[2] = { LeftHand, RightHand };
            g_bikePreHave = true;

            for (uint32_t i = 0; i < 2; i++) {
              if (!m_bones[upP[i]] || !m_bones[foP[i]] || !m_bones[wrP[i]]) {
                g_bikePreHave = false;
                break;
              }

              g_bikeHandPre[i] = rotation(m_bones[wrP[i]]);
              g_bikeForePre[i] = rotation(m_bones[foP[i]]);
              VrVector3 sP = position(m_bones[upP[i]]), eP = position(m_bones[foP[i]]), wP = position(m_bones[wrP[i]]);
              g_bikeElbowPre[i] = vecAngleDeg(sP - eP, wP - eP);
              VrVector3 gP;
              g_bikePreGrip[i] = vrDrivablesGripAt(i, gP) ? vrLength(wP - gP) / u * 100.0f : -1.0f;
            }
          }

          g_bikeTiltDeg = 0.0f;

          if (finite(ls.eased) && vrLength(ls.eased) > 0.005f * u && vrLength(headNow - spineAt) > 0.05f * u) {
            g_bikeTiltDeg = vecAngleDeg(headNow - spineAt, (headNow + ls.eased) - spineAt);
            aim(m_bones[Spine], headNow - spineAt, (headNow + ls.eased) - spineAt);
            refresh(root);
          }

          float after = vrLength(headPlace - position(m_bones[Head]));
          g_bikeLeanCm = vrLength(ls.eased) / u * 100.0f;
          g_bikeHeadGapCm = after / u * 100.0f;
          VrVector3 rawWant = headPlace - headNow;
          ls.frames++;
          ls.atMost += limited ? 1 : 0;
          ls.before += before;  ls.beforeMax = std::max(ls.beforeMax, before);
          ls.after += after;    ls.afterMax = std::max(ls.afterMax, after);
          ls.lean += vrLength(ls.eased);
          ls.ahead += vrDot(rawWant, seat.forward);
          ls.aside += vrDot(rawWant, seat.right);
          ls.rise += vrDot(rawWant, seat.up);
          ls.clock += ldt;

          if (ls.clock - ls.saidAt >= 5.0f) {
            float n = float(ls.frames), cm = 100.0f / u;
            Logger::info(str::format("VR: Drivables bike lean over ", ls.clock - ls.saidAt, " s (", ls.frames, " frames): the mod's head from its place under the eyes mean ",
              ls.before / n * cm, " max ", ls.beforeMax * cm, " cm (that place from the mod's head on average: ", ls.ahead / n * cm, " ahead, ", ls.aside / n * cm, " right, ",
              ls.rise / n * cm, " up) -> the spine leaned mean ", ls.lean / n * cm, " cm (at most ", LeanMost * 100.0f, ": at it in ", ls.atMost,
              " frames), the head then mean ", ls.after / n * cm, " max ", ls.afterMax * cm, " cm from it; the pelvis and the feet left on the bike; the right arm ",
              vrDrivablesBikeGunArm() ? "FREE (a weapon out: our arms)" : "on the bar (the mod's arms, reached to the grips)", " (d3d9.vrDrivablesBikeModRider)"));
            float clock = ls.clock;
            VrVector3 keep = ls.eased;
            bool keepHave = ls.easedHave;
            ls = LeanStats();
            ls.clock = ls.saidAt = clock;
            ls.eased = keep;
            ls.easedHave = keepHave;
          }
        } else if (vrDrivablesSkateModArms() && finite(eyes) && m_bones[Head] && vrLength(eyes - seat.position) < 0.8f * u) {
          struct WholeStats {
            uint32_t frames = 0, clamped = 0;
            float clock = 0.0f, saidAt = 0.0f, before = 0.0f, beforeMax = 0.0f, after = 0.0f, afterMax = 0.0f, upMost = -1e9f, downMost = 1e9f;
            VrVector3 eased = { };
            bool easedHave = false;
          };
          static WholeStats ws;
          float wdt = std::clamp(dt, 0.0f, 0.1f);
          VrVector3 headPlace = eyes - seat.forward * ((EyesForward + g_behind) * u) - seat.up * (EyesUp * u);
          VrVector3 headNow = position(m_bones[Head]);
          VrVector3 want = headPlace - headNow;
          float before = vrLength(want);
          float upW = vrDot(want, seat.up);
          VrVector3 levelW = want - seat.up * upW;
          float levelLen = vrLength(levelW);
          bool clamped = false;

          if (levelLen > 0.20f * u) {
            levelW = levelW * (0.20f * u / levelLen);
            clamped = true;
          }

          if (upW > 0.25f * u || upW < -0.05f * u) {
            upW = std::clamp(upW, -0.05f * u, 0.25f * u);
            clamped = true;
          }

          VrVector3 shift = levelW + seat.up * upW;

          if (!ws.easedHave || vrLength(shift - ws.eased) > 0.6f * u) {
            ws.eased = shift;
            ws.easedHave = true;
          } else {
            ws.eased = ws.eased + (shift - ws.eased) * std::min(1.0f, wdt / 0.08f);
          }

          if (finite(ws.eased)) {
            VrVector3 placed = position(root) + ws.eased;
            setWorld(root, rotation(root), &placed);
            refresh(root);
          }

          float after = vrLength(headPlace - position(m_bones[Head]));
          ws.frames++;
          ws.clamped += clamped ? 1 : 0;
          ws.before += before;  ws.beforeMax = std::max(ws.beforeMax, before);
          ws.after += after;    ws.afterMax = std::max(ws.afterMax, after);
          ws.upMost = std::max(ws.upMost, vrDot(ws.eased, seat.up));
          ws.downMost = std::min(ws.downMost, vrDot(ws.eased, seat.up));
          ws.clock += wdt;

          if (ws.clock - ws.saidAt >= 5.0f) {
            float n = float(ws.frames), cm = 100.0f / u;
            Logger::info(str::format("VR: Drivables whole rider over ", ws.clock - ws.saidAt, " s (", ws.frames, " frames): the mod's head from its place under the eyes mean ",
              ws.before / n * cm, " max ", ws.beforeMax * cm, " cm -> moved whole, mean ", ws.after / n * cm, " max ", ws.afterMax * cm,
              " cm; moved up ", ws.downMost * cm, " to ", ws.upMost * cm, " cm (the feet off the deck by that), at the limits in ", ws.clamped,
              " frames (d3d9.vrDrivablesSkateModArms)"));
            float clock = ws.clock;
            VrVector3 keep = ws.eased;
            bool keepHave = ws.easedHave;
            ws = WholeStats();
            ws.clock = ws.saidAt = clock;
            ws.eased = keep;
            ws.easedHave = keepHave;
          }
        } else if (vrDrivablesStandingFit() && finite(eyes) && m_bones[Pelvis] && vrLength(eyes - seat.position) < 0.8f * u) {
          const Bone fitLegs[2][3] = { { LeftThigh, LeftCalf, LeftFoot }, { RightThigh, RightCalf, RightFoot } };
          VrVector3 place = eyes - seat.forward * ((EyesForward + g_behind) * u) - seat.up * (EyesUp * u);
          VrVector3 neck0 = position(m_bones[Neck]);
          float gapBefore = vrLength(place - neck0);
          VrVector3 footAt[2], kneeWay[2];
          VrGameRotation footTurn[2];
          float legLong[2] = { 0.0f, 0.0f };
          bool legsOk = true;

          for (uint32_t i = 0; i < 2; i++) {
            if (!m_bones[fitLegs[i][0]] || !m_bones[fitLegs[i][1]] || !m_bones[fitLegs[i][2]]) {
              legsOk = false;
              continue;
            }

            VrVector3 hip = position(m_bones[fitLegs[i][0]]), knee = position(m_bones[fitLegs[i][1]]), foot = position(m_bones[fitLegs[i][2]]);
            footAt[i]   = foot;
            footTurn[i] = rotation(m_bones[fitLegs[i][2]]);
            kneeWay[i]  = knee - (hip + foot) * 0.5f;
            legLong[i]  = vrLength(knee - hip) + vrLength(foot - knee);
            legsOk = legsOk && finite(hip) && finite(knee) && finite(foot) && legLong[i] > 0.3f * u;
          }

          // 04/12 c (user: "on the skateboard the body gets all TWISTED depending on the tricks"; VR skate games keep the rider upright and let the
          // board flip; the mod's rider changes its stance from clip to clip (d6f0: its root 0 to -25 deg off the board, the feet swapped in a
          // ride) and RotControl flips the deck 126-154 deg): d3d9.vrDrivablesSkateStable, for a standing rider in our first person.
          // 04/12 d (user after 1d00: "the skateboard body is still bugged"; logs-0112\skate-1320.log, first person: the 1d00 stance taken 0.7 s
          // into the ride was 62-90 deg off the clip's pelvis in EVERY 5 s line (riding straight too; 179 in a switch) and a spine bone 56-77 deg
          // off, so the clamps (12 / 8 deg) held the body on that boarding pose against every clip; MARK #20-#23: the pelvis 62-68 cm under the
          // eyes but the head 45-70 cm under them, the head 0-22 cm over the pelvis where on foot it is 50-55 (MARK #8 / #9): the torso folded
          // over; the head 31-45 cm under the eyes on average in every 'stand fit' line): no stance taken and no spine clamp any more; the clip's
          // pose kept and only the TORSO set upright: the pelvis-to-neck line turned about the pelvis to at most 15 deg off the vertical (its yaw
          // the clip's), the pelvis centred over the feet (at most 12 cm off), the spine's lean toward the neck's place at most 15 cm (was 30);
          // the legs solved again below; in the air (DrvState airborne) the feet held where they last stood on the deck (with the board's root),
          // back onto the clip's over 0.2 s on landing. The log every 5 s: the clip's torso tilt against what was left, frames held
          struct SkateStance {
            VrVector3 footInBoard[2], kneeInBoard[2];
            VrGameRotation footTurnInBoard[2];
            bool feetHave = false;
            float landAt = -1.0f, clock = 0.0f, saidAt = 0.0f, rideStamp = -1e9f;
            bool airWas = false;
            uint32_t frames = 0, airFrames = 0, landings = 0, uprighted = 0;
            float tiltMost = 0.0f, tiltLeft = 0.0f;
          };
          static SkateStance sk;
          VrVector3 skOrigin, skFwd;
          bool skAir = false;
          float skRide = 0.0f;
          const bool stable = legsOk && vrDrivablesSkateFrame(skOrigin, skFwd, skAir, skRide);

          if (!stable || skRide != sk.rideStamp) {
            sk.feetHave = false;
            sk.landAt = -1.0f;
            sk.airWas = false;
            sk.rideStamp = skRide;
          }

          if (stable) {
            const VrVector3 upW = { 0.0f, 0.0f, 1.0f };
            const VrGameRotation board = frameOf(skFwd, upW);
            const VrGameRotation boardT = vrTranspose(board);
            uintptr_t pel = m_bones[Pelvis];
            sk.clock += std::clamp(dt, 0.0f, 0.1f);

            // the pelvis centred over the feet (at most 12 cm off, level) and the torso upright (at most 15 deg off the vertical)
            {
              VrVector3 mid = (footAt[0] + footAt[1]) * 0.5f;
              VrVector3 pelAt = position(pel);
              VrVector3 off = pelAt - mid;
              off = off - upW * vrDot(off, upW);
              float offLen = vrLength(off);

              if (offLen > 0.12f * u)
                pelAt = pelAt - off * (1.0f - 0.12f * u / offLen);

              VrGameRotation pelTurn = rotation(pel);
              VrVector3 torso = position(m_bones[Neck]) - position(pel);
              float tl = vrLength(torso);
              constexpr float TiltMost = 15.0f * 0.0174533f;

              if (tl > 0.2f * u) {
                VrVector3 tu = torso * (1.0f / tl);
                float tilt = std::acos(std::clamp(tu.z, -1.0f, 1.0f));
                sk.tiltMost = std::max(sk.tiltMost, tilt);
                VrVector3 axis = cross(tu, upW);
                float al = vrLength(axis);

                if (tilt > TiltMost && al > 1e-4f) {
                  pelTurn = axisTurn(axis * (1.0f / al), tilt - TiltMost) * pelTurn;
                  sk.uprighted++;
                }

                sk.tiltLeft = std::max(sk.tiltLeft, std::min(tilt, TiltMost));
              }

              setWorld(pel, pelTurn, &pelAt);
              refresh(pel);
            }

            // the feet: on the deck the clip's (kept in the board's frame), in the air held there, eased back on landing
            float back = sk.landAt >= 0.0f ? std::clamp((sk.clock - sk.landAt) / 0.2f, 0.0f, 1.0f) : 1.0f;

            if (sk.airWas && !skAir) {
              sk.landAt = sk.clock;
              sk.landings++;
              back = 0.0f;
            }

            sk.airWas = skAir;

            for (uint32_t i = 0; i < 2; i++) {
              VrVector3 clipFoot = footAt[i], clipKnee = kneeWay[i];
              VrGameRotation clipTurn = footTurn[i];

              if (sk.feetHave && (skAir || back < 1.0f)) {
                VrVector3 heldFoot = skOrigin + board * sk.footInBoard[i];
                VrVector3 heldKnee = board * sk.kneeInBoard[i];
                float w = skAir ? 0.0f : back * back * (3.0f - 2.0f * back);
                footAt[i]   = heldFoot + (clipFoot - heldFoot) * w;
                kneeWay[i]  = heldKnee + (clipKnee - heldKnee) * w;
                footTurn[i] = w < 0.5f ? board * sk.footTurnInBoard[i] : clipTurn;
              }

              if (!skAir && back >= 1.0f) {
                sk.footInBoard[i] = boardT * (clipFoot - skOrigin);
                sk.kneeInBoard[i] = boardT * clipKnee;
                sk.footTurnInBoard[i] = boardT * clipTurn;
              }
            }

            if (!skAir && back >= 1.0f)
              sk.feetHave = true;

            sk.frames++;
            sk.airFrames += skAir ? 1 : 0;

            if (sk.clock - sk.saidAt >= 5.0f) {
              Logger::info(str::format("VR: Drivables stance over ", sk.clock - sk.saidAt, " s (", sk.frames, " frames): the clip tilted the torso (pelvis to neck) up to ",
                int(sk.tiltMost * 57.29578f), " deg off the vertical, set upright in ", sk.uprighted, " frames (left at most ", int(sk.tiltLeft * 57.29578f),
                "); the feet held in the air in ", sk.airFrames, " frames, ", sk.landings, " landing(s) eased (d3d9.vrDrivablesSkateStable)"));
              sk.saidAt = sk.clock;
              sk.frames = sk.airFrames = sk.landings = sk.uprighted = 0;
              sk.tiltMost = sk.tiltLeft = 0.0f;
            }
          }

          // (1) the spine leans level toward the place (at most 30 cm)
          VrVector3 toPlace = place - neck0;
          VrVector3 level = toPlace - seat.up * vrDot(toPlace, seat.up);
          float levelLen = vrLength(level);
          const float leanMost = stable ? 0.15f : 0.30f;   // 04/12 d: an upright torso in the stable stance
          VrVector3 lean = levelLen > leanMost * u ? level * (leanMost * u / levelLen) : level;
          VrVector3 spineAt = position(m_bones[Spine]);

          if (vrLength(lean) > 0.01f * u) {
            aim(m_bones[Spine], neck0 - spineAt, (neck0 + lean) - spineAt);
            refresh(root);
          }

          // (2) the pelvis carries the rest: all of the height, at most 20 cm level; as far as both legs still reach their feet (98 %)
          VrVector3 rest = place - position(m_bones[Neck]);
          float restUp = vrDot(rest, seat.up);
          VrVector3 restLevel = rest - seat.up * restUp;
          float restLevelLen = vrLength(restLevel);

          if (restLevelLen > 0.20f * u)
            restLevel = restLevel * (0.20f * u / restLevelLen);

          // 04/12 c: the stable stance keeps the pelvis over the feet (the level shift had the legs short in 90 % of the 144f frames)
          if (stable)
            restLevel = { 0.0f, 0.0f, 0.0f };

          VrVector3 shift = restLevel + seat.up * restUp;
          float share = 0.0f;

          if (legsOk && finite(shift)) {
            auto reaches = [&] (float s) {
              for (uint32_t i = 0; i < 2; i++) {
                if (vrLength(footAt[i] - (position(m_bones[fitLegs[i][0]]) + shift * s)) > legLong[i] * 0.98f)
                  return false;
              }

              return true;
            };

            if (reaches(1.0f)) {
              share = 1.0f;
            } else {
              float lo = 0.0f, hi = 1.0f;

              for (int k = 0; k < 10; k++) {
                float mid = (lo + hi) * 0.5f;
                (reaches(mid) ? lo : hi) = mid;
              }

              share = lo;
            }
          }

          if ((share > 0.0f && vrLength(shift * share) > 0.005f * u) || stable) {
            uintptr_t pelvis = m_bones[Pelvis];
            VrVector3 moved = position(pelvis) + shift * share;
            setWorld(pelvis, rotation(pelvis), &moved);
            refresh(pelvis);

            // (3) the legs from the moved hips to the feet where the mod put them (the knees bend the way the mod bent them), the feet's turn kept
            for (uint32_t i = 0; i < 2; i++) {
              reach(m_bones[fitLegs[i][0]], m_bones[fitLegs[i][1]], m_bones[fitLegs[i][2]], footAt[i], kneeWay[i]);
              setWorld(m_bones[fitLegs[i][2]], footTurn[i], nullptr);
              refresh(m_bones[fitLegs[i][2]]);
            }
          }

          // the log every 5 s: the neck from its place (the mod's pose -> ours), the head from the eyes, how far the hips went
          struct FitStats {
            uint32_t frames = 0, short_ = 0;
            float clock = 0.0f, saidAt = 0.0f;
            float before = 0.0f, beforeMax = 0.0f, after = 0.0f, afterMax = 0.0f;
            float headGap = 0.0f, headGapMax = 0.0f, under = 0.0f, underMin = 1e9f, underMax = -1e9f;
            float rise = 0.0f, riseMin = 1e9f, riseMax = -1e9f;
          };
          static FitStats fit;
          VrVector3 headAt = position(m_bones[Head]);
          float gapAfter = vrLength(place - position(m_bones[Neck]));
          float headGap  = vrLength(eyes - headAt);
          float under    = vrDot(eyes - headAt, seat.up);
          float rise     = vrDot(shift * share, seat.up);
          fit.frames++;
          fit.short_ += share < 0.999f ? 1 : 0;
          fit.before += gapBefore;  fit.beforeMax = std::max(fit.beforeMax, gapBefore);
          fit.after  += gapAfter;   fit.afterMax  = std::max(fit.afterMax, gapAfter);
          fit.headGap += headGap;   fit.headGapMax = std::max(fit.headGapMax, headGap);
          fit.under  += under;      fit.underMin  = std::min(fit.underMin, under);  fit.underMax = std::max(fit.underMax, under);
          fit.rise   += rise;       fit.riseMin   = std::min(fit.riseMin, rise);    fit.riseMax  = std::max(fit.riseMax, rise);
          fit.clock  += std::clamp(dt, 0.0f, 0.1f);

          if (fit.clock - fit.saidAt >= 5.0f) {
            float n = float(fit.frames), cm = 100.0f / u;
            Logger::info(str::format("VR: Drivables stand fit over ", fit.clock - fit.saidAt, " s (", fit.frames, " frames): the neck from its place under the eyes: the mod's pose mean ",
              fit.before / n * cm, " max ", fit.beforeMax * cm, " cm -> ours mean ", fit.after / n * cm, " max ", fit.afterMax * cm,
              " cm; the head bone from the eyes mean ", fit.headGap / n * cm, " max ", fit.headGapMax * cm, " cm (under them mean ", fit.under / n * cm,
              ", ", fit.underMin * cm, " to ", fit.underMax * cm, " cm); the hips moved up mean ", fit.rise / n * cm, " (", fit.riseMin * cm, " to ",
              fit.riseMax * cm, ") cm, the legs short of it in ", fit.short_, " frames", legsOk ? "" : " (the legs NOT found this frame)",
              " (d3d9.vrDrivablesHeadUnderEyes)"));
            float clock = fit.clock;
            fit = FitStats();
            fit.clock = fit.saidAt = clock;
          }
        } else {
          VrVector3 neckAt = position(m_bones[Neck]);
          VrVector3 want = neck - neckAt;
          float away = vrLength(want);
          VrVector3 lean = away > 0.30f * u ? want * (0.30f * u / away) : want;
          VrVector3 spineAt = position(m_bones[Spine]);

          if (vrLength(lean) > 0.01f * u) {
            aim(m_bones[Spine], neckAt - spineAt, (neckAt + lean) - spineAt);
            refresh(root);
          }

          static float saidAt = -100.0f;
          static float poseClock = 0.0f;
          poseClock += std::clamp(dt, 0.0f, 0.1f);

          if (poseClock - saidAt >= 5.0f) {
            saidAt = poseClock;
            Logger::info(str::format("VR: Drivables pose: our neck's place ", away / u * 100.0f, " cm from the mod's rider's neck (the spine leaned ",
              vrLength(lean) / u * 100.0f, " cm toward it); the root and the feet kept where the mod put them"));
          }
        }
      } else {
        VrVector3 placed = position(root) + (neck - position(m_bones[Neck]));
        setWorld(root, rotation(root), &placed);
        refresh(root);
      }

      // 06/12 (the 060446 session, mounting the horse: "the camera goes inside the body"): on a mount in our first person, the eyes against the
      // drawn head / neck / chest after our placement (vr_drivables vrDrivablesMountBodyNote: boarding lines, 5 s lines, Stats keys)
      if (copyPose && !modPose && finite(eyes) && m_bones[Head] && m_bones[Neck] && m_bones[Spine2])
        vrDrivablesMountBodyNote(eyes, position(m_bones[Head]), position(m_bones[Neck]), position(m_bones[Spine2]),
          m_bones[Pelvis] ? position(m_bones[Pelvis]) : position(m_bones[Spine2]), dt);   // 07/12: + the pelvis

      // 21/11: the real head's offset from the seat's eye point followed (never the eyes inside the chest or the collar)
      if (finite(eyes) && !g_pilotSeatStraddle && !copyPose) {
        // 21/11 later (user: "passing my view in front of the arm, the arm jerked to another place"): the spine's bend followed the
        // head at once and far (30 cm aside, 40 forward): the shoulder jumped, the arm's elbow turned over. Now at most 12 cm aside and
        // 20 forward, eased in over ~0.15 s; the drop (what keeps the eyes out of the collar) still at once
        static float easedAhead = 0.0f, easedAside = 0.0f;
        VrVector3 lean = eyes - seat.position;
        float wantAhead = std::clamp(vrDot(lean, seat.forward), -0.15f * u, 0.20f * u);
        float wantAside = std::clamp(vrDot(lean, seat.right), -0.12f * u, 0.12f * u);
        float ease = 1.0f - std::exp(-std::clamp(dt, 0.0f, 0.1f) / 0.15f);
        easedAhead += (wantAhead - easedAhead) * ease;
        easedAside += (wantAside - easedAside) * ease;
        float ahead = easedAhead, aside = easedAside;
        float rise  = std::clamp(vrDot(lean, seat.up), -0.30f * u, 0.05f * u);

        if (rise < -0.005f * u) {
          VrVector3 lowered = position(root) + seat.up * rise;
          setWorld(root, rotation(root), &lowered);
          refresh(root);
        }

        if (std::abs(ahead) > 0.01f * u || std::abs(aside) > 0.01f * u) {
          VrVector3 spineAt = position(m_bones[Spine]);
          VrVector3 neckAt = position(m_bones[Neck]);
          aim(m_bones[Spine], neckAt - spineAt, (neckAt + seat.forward * ahead + seat.right * aside) - spineAt);
          refresh(root);
        }

        static uint32_t leanLogs = 0;
        static uint32_t leanFrames = 0;

        if (leanLogs < 60 && (leanFrames++ % 300) == 0 && ++leanLogs)
          Logger::info(str::format("VR: Body: seated, the real head from the seat's eye point: ", int(ahead * 100.0f / u), " cm ahead, ", int(aside * 100.0f / u),
                                   " cm aside, ", int(rise * 100.0f / u), " cm up: the spine bent to it, the body lowered with it"));
      }

      // 13/11 (user: "no legs visible" in the Titan): where the seated hips, knees and feet are from the eyes (cm in the seat's
      // axes: forward, right, up; the cockpit at size s has its floor ~60 x s cm and its seat ~45 x s cm under the eyes)
      // 30/11: in a car model, the feet against its floor (every 10 s, the first 12 times)
      if (carSeat) {
        static uint32_t carLegLogs = 0, carLegFrames = 0;

        if (carLegLogs < 12 && (carLegFrames++ % 600) == 0 && ++carLegLogs) {
          float feet = std::min(position(m_bones[LeftFoot]).z, position(m_bones[RightFoot]).z);
          Logger::info(str::format("VR: Body: seated in the car model (thighs ", carThigh, " up, shins ", carShin, " forward, back ", carRecline,
            " degrees): hips ", int((position(m_bones[Spine]).z - carFloor) * 100.0f / u), " cm, knees ", int((position(m_bones[LeftCalf]).z - carFloor) * 100.0f / u),
            " cm, the lower foot ", int((feet - carFloor) * 100.0f / u), " cm over the car's floor", feet < carFloor ? " (UNDER it)" : ""));
        }
      }

      if (g_pilotSeatTitan || g_pilotSeatPlane || g_pilotSeatHeli) {
        static uint32_t legLogs = 0;
        static uint32_t legFrames = 0;

        if (legLogs < 4 && (legFrames++ % 300) == 0 && ++legLogs) {
          auto at = [&] (Bone b) {
            VrVector3 d = position(m_bones[b]) - seat.position;
            return str::format(int(vrDot(d, seat.forward) * 100.0f / u), " ", int(vrDot(d, seat.right) * 100.0f / u), " ", int(vrDot(d, seat.up) * 100.0f / u));
          };
          Logger::info(str::format(g_pilotSeatHeli ? "VR: Body: seated in the helicopter, cm from the eyes forward/right/up: hips " : g_pilotSeatPlane ? "VR: Body: seated in the aircraft (the Vertibird's seat), cm from the eyes forward/right/up: hips " : "VR: Body: seated in the Titan (the Vertibird's path, the Titan's seat), cm from the eyes forward/right/up: hips ", at(Spine),
            " | knees L ", at(LeftCalf), " R ", at(RightCalf), " | feet L ", at(LeftFoot), " R ", at(RightFoot), " | the root's scale ",
            read<float>(root, VrGame::ObjectWorldScale)));
        }
      }

      seatDiag(object, root, eyes, g_pilotSeatTitan, dt);

      // 20/11 (user: the body never seen in the P-51; the log: seated, alpha 1, the skeleton 13-17 m from the eyes before placing):
      // the root moved there may lie outside its parent's bound, culled whole; grown as for the Titan (d3d9.vrPlaneSeatParentBound)
      if ((g_pilotSeatTitan && g_seatParentBound) || (g_pilotSeatPlane && g_planeSeatParentBound)) {
        uintptr_t parent = read<uintptr_t>(root, VrGame::ObjectParent);
        uintptr_t own    = read<uintptr_t>(root, VrGame::ObjectWorldBound);
        uintptr_t bound  = parent && VrGameMemory::readable(parent, 0xC0) ? read<uintptr_t>(parent, VrGame::ObjectWorldBound) : 0;

        if (bound && own && VrGameMemory::readable(bound, 16) && VrGameMemory::readable(own, 16) && !g_parentBoundOf) {
          VrVector3 pc = read<VrVector3>(bound, 0), rc = read<VrVector3>(own, 0);
          float pr = read<float>(bound, 12), rr = read<float>(own, 12);
          float gap = vrLength(rc - pc);

          if (std::isfinite(gap) && std::isfinite(pr) && std::isfinite(rr) && gap + rr > pr) {
            std::memcpy(g_parentBoundSaved, reinterpret_cast<const void*>(bound), 16);
            g_parentBoundOf = bound;
            // the smallest sphere holding both
            float radius = (gap + rr + pr) * 0.5f;
            VrVector3 centre = gap > 1e-3f ? pc + (rc - pc) * ((radius - pr) / gap) : pc;

            if (rr >= gap + pr) {
              radius = rr;
              centre = rc;
            }

            write<VrVector3>(bound, 0, centre);
            write<float>(bound, 12, radius);

            if (!g_parentBoundSaid) {
              g_parentBoundSaid = true;
              const float u = VrGameUnitsPerMetre;
              Logger::info(str::format(g_pilotSeatPlane ? "VR: Body: seated in the aircraft, the root's parent ('" : "VR: Body: seated in the Titan, the root's parent ('", name(parent) ? name(parent) : "", "', ", int(read<uint16_t>(parent, VrGame::NodeChildCount)),
                " children, flags 0x", std::hex, read<uint32_t>(parent, VrGame::ObjectFlags), std::dec, ") had its bound ", vrLength(pc - eyes) / u, " m from the eyes, radius ", pr / u,
                " m, not holding the body (", vrLength(rc - eyes) / u, " m, radius ", rr / u, " m): grown to ", vrLength(centre - eyes) / u, " m, radius ", radius / u,
                " m while the eyes draw, put back after (d3d9.vrTitanSeatParentBound / vrPlaneSeatParentBound)"));
            }
          }
        }
      }

      rootAt       = position(root);
      rootRotation = rotation(root);
      m_yaw        = std::atan2(seat.forward.x, seat.forward.y);
      m_hasYaw     = true;
    }

    // 14/11 (d3d9.vrNetRideStandFloor; user online: riding in the friend's Vertibird "bugged and out of frame, shaking in my
    // game and his"; the log, standing in his cabin: "our body's root is 30 cm aside and -166..-214 cm up from where it
    // should be under our eyes: not sent" / "our body is under us again: sent" 82 times in a minute, "the eyes 2.31 m above
    // its head (swimming?): raised to them" / "back where the game stands it", "Body diag ... eyes 328 1130 487"; his log
    // "N without his body (his last body there drawn)" 68-186 in 5 s, animcheck snaps 30): our character, kept 12 m beside
    // his aircraft by SetPos every 0.25 s and falling between, was 1.6 to 7.7 m under the eyes, and the body stood on it
    // (raised at most 1.5 m). Standing in his cabin the root is put on its floor, under the eyes
    {
      static bool said = false;
      static double nextSay = 0.0;
      static uint32_t frames = 0;
      static float lowest = 0.0f, highest = 0.0f;
      bool onFloor = g_rideStandFloor && g_standingRide && g_standing && !g_hasPilotSeat && !g_standingLying;

      if (onFloor) {
        float under = (eyes.z - rootAt.z) / u;
        VrVector3 placed = { eyes.x, eyes.y, g_standingFloor };
        setWorld(root, rotation(root), &placed);
        refresh(root);
        float apart = vrLength(VrVector3 { rootAt.x - placed.x, rootAt.y - placed.y, 0.0f }) / u;
        rootAt = position(root);
        lowest = frames ? std::max(lowest, under) : under;
        highest = frames ? std::min(highest, under) : under;
        frames++;
        double now = double(GetTickCount()) / 1000.0;

        if (!said || now >= nextSay) {
          Logger::info(str::format("VR: Body: riding, standing in his cabin: the root on its floor, ", (eyes.z - g_standingFloor) / u,
            " m under the eyes (d3d9.vrNetRideStandFloor); our character ", apart, " m aside, ", under, " m under the eyes now",
            said ? str::format(" (", frames, " frames since the last line, it was ", highest, " to ", lowest, " m under them)") : std::string()));
          said = true;
          nextSay = now + 10.0;
          frames = 0;
        }
      } else if (said) {
        said = false;
        frames = 0;
        Logger::info("VR: Body: riding, standing in his cabin no more: the root where the game stands it");
      }
    }

    float speed = m_hasYaw && dt > 1e-4f ? vrLength(VrVector3 { rootAt.x - m_lastRoot.x, rootAt.y - m_lastRoot.y, 0.0f }) / u / dt : 0.0f;
    float climb = m_hasYaw && dt > 1e-4f ? std::abs(rootAt.z - m_lastRoot.z) / u / dt : 0.0f;
    const bool rawAirborne = climb > AirborneSpeed && !g_standing;
    // 02/12 (d3d9.vrBodyAirFilter; see legsAirStep): the game's controller's ground state, filtered, not one frame's vertical speed
    bool airborne = rawAirborne;

    if (g_airFilter)
      airborne = legsAirStep(object, rawAirborne, climb, dt) && !g_standing;

    m_airborne = airborne;

    // 12/11: the root's flat velocity, smoothed (the free neck's walking direction)
    if (m_hasYaw && dt > 1e-4f) {
      VrVector3 step = { (rootAt.x - m_lastRoot.x) / dt, (rootAt.y - m_lastRoot.y) / dt, 0.0f };
      m_moveVel = m_moveVel + (step - m_moveVel) * (1.0f - std::exp(-dt / 0.12f));
    } else {
      m_moveVel = { };
    }

    m_lastRoot = rootAt;

    if (g_standing)
      speed = g_standingSpeed;

    // Its heading: the head's (looking down, its up tells it) and the hands' when both are ahead
    VrVector3 flatLook = { look.x, look.y, 0.0f };

    if (vrLength(flatLook) < 0.3f)
      flatLook = flatLook + VrVector3 { up.x, up.y, 0.0f } * (look.z < 0.0f ? 1.0f : -1.0f);

    flatLook = unit(flatLook, { rootRotation.m[0][1], rootRotation.m[1][1], 0.0f });
    float headYaw = std::atan2(flatLook.x, flatLook.y);
    VrVector3 chestAt = eyes - flatLook * (0.15f * u);
    VrVector3 vote = flatLook;
    bool handsVote = false;
    float handsYaw = 0.0f;       // 12/11: where the hands alone point (the free neck's heading)
    float shoulderYaw = 0.0f;    // 12/11: where the tracked shoulders' line faces

    // 28/10: not with a hand raised by the face (the Pip-Boy looked at)
    bool raised = (hands.has[0] && hands.position[0].z > eyes.z - 0.3f * u)
               || (hands.has[1] && hands.position[1].z > eyes.z - 0.3f * u);

    if (hands.has[0] && hands.has[1] && !raised) {
      VrVector3 middle = (hands.position[0] + hands.position[1]) * 0.5f - chestAt;
      middle.z = 0.0f;

      if (vrDot(middle, flatLook) > HandsAhead * u) {
        vote = flatLook * HeadWeight + unit(middle, flatLook) * HandsWeight;
        handsVote = true;
        handsYaw = std::atan2(middle.x, middle.y);
      }
    }

    float target = std::atan2(vote.x, vote.y);

    // 29/10: tracked, the real shoulders' line (its right, x y: the heading's right is cos, -sin)
    bool real = tracked && tracked->has;

    if (real) {
      VrVector3 line = tracked->shoulder[1] - tracked->shoulder[0];
      line.z = 0.0f;

      if (vrLength(line) > 0.1f * u) {
        target = std::atan2(-line.y, line.x);
        shoulderYaw = target;
      } else
        real = false;
    }

    if (real != m_wasTracked) {
      Logger::info(real ? "VR: Body: its heading and shoulders the player's own, from the headset's body tracking"
                        : "VR: Body: its heading and shoulders made up from the head and the hands (no body tracking)");
      m_wasTracked = real;
    }

    target = headYaw + std::clamp(std::remainder(target - headYaw, 6.2831853f), -NeckMax, NeckMax);

    if (!m_hasYaw) {
      // 12/11 (user: "the head must NEVER turn the body"): free neck, the first heading ever is the hands' (the head's only if
      // there are no hands); after a reset (a load, a vehicle) the body keeps the heading it had, the hands and the walk
      // correct it. The head never gives it
      static bool yawEver = false;

      if (!g_freeNeck || (!yawEver && !handsVote))
        m_yaw = target;
      else if (!yawEver)
        m_yaw = handsYaw;

      yawEver  = true;
      m_hasYaw = true;
      m_yawVel = 0.0f;
      m_neckOver = 0.0f;
    }

    // 12/11 (user, later: "the head must NEVER turn the body, I don't want that damn effect"): the head has no part in the
    // heading at all now (no 70 degree clamp, no tracked-shoulders source, no hint): only the hands (past the 35 degree zone's
    // edge) and the walk (8 degrees, not backwards); with neither, the heading stays. Below, the older text:
    // 12/11 (user: "turning my head to look at my shoulders, the body gives a slight turn, it pulls that turn"): the free
    // neck. The head is free up to 70 degrees. Same day (user: "I want my normal turn, without the smooth turn"): the
    // heading follows its target 1:1 the same frame, no spring and no delay: the hands (past a 35 degree dead zone: outside
    // it the heading sits exactly at the zone's edge), else the way it walks (8 degree zone), else the tracked shoulders
    // (25 degrees); and the head beyond 70 degrees is a hard, continuous clamp every frame (heading = head -/+ 70). Only a
    // change of source (hands appear or go, walking starts) would be a step: the hint's pull is capped at a quick rate
    // (720 degrees a second, no easing otherwise) so none is ever seen as a one-frame jump
    if (!seated && g_freeNeck) {
      constexpr float Deg         = 0.017453293f;
      constexpr float WalkBack    = 100.0f * Deg;
      constexpr float HintRate    = 720.0f * Deg;
      constexpr float WalkingZone = 8.0f * Deg;
      constexpr float TwoPi       = 6.2831853f;

      auto excess = [] (float d, float zone) { return d - std::clamp(d, -zone, zone); };

      float wayLen = vrLength(m_moveVel) / u;
      bool walking = wayLen > StillSpeed && wayLen < 8.0f && !airborne;

      // The Pip-Boy open, or the wrist coming up to it (the left hand raised without the other beside it): the hands swing
      // then, and the left forearm with the Pip-Boy goes with the torso: the heading stays off the hands and the tracked
      // shoulders (the way it walks or the head's reach only)
      bool wristUp = g_pipWrist && hands.has[0] && hands.position[0].z > eyes.z - 0.50f * u
                  && !(hands.has[1] && vrLength(hands.position[0] - hands.position[1]) < 0.45f * u);
      bool hold = g_pipOpen || wristUp;

      if (hold != m_pipHold) {
        m_pipHold = hold;
        static uint32_t holdLogs = 0;

        if (holdLogs++ < 60)
          Logger::info(hold ? str::format("VR: Body: Pip-Boy ", g_pipOpen ? "open" : "coming up", ": the heading left off the hands (only the way it walks turns it), now ", m_yaw / Deg, " degrees")
                            : std::string("VR: Body: Pip-Boy shut: the heading follows the hands again (a quick catch-up, no jump)"));
      }

      float pull = 0.0f;

      if (handsVote && !hold) {
        pull = excess(std::remainder(handsYaw - m_yaw, TwoPi), DeadZone);
      } else if (walking) {
        // Walking backwards (the way against the body's) turns nothing
        float d = std::remainder(std::atan2(m_moveVel.x, m_moveVel.y) - m_yaw, TwoPi);

        if (std::abs(d) < WalkBack)
          pull = excess(d, WalkingZone);
      }
      // 12/11 (user: "I don't want that damn effect"): no tracked-shoulders source (on the Quest they are inferred from the
      // head, so they leaked its turns) and no head clamp: with neither the hands nor the walk, the heading stays

      float before = m_yaw;
      float cap = HintRate * dt;
      m_yaw += std::clamp(pull, -cap, cap);

      float moved = std::abs(std::remainder(m_yaw - before, TwoPi));
      bool turning = moved > 5.0f * Deg * dt;   // more than 5 degrees a second

      if (turning && !m_turning)
        m_turnCount++;

      m_turning = turning;
      m_turnMax = std::max(m_turnMax, moved);
      m_turnLogT += dt;

      if (m_turnLogT >= 5.0f) {
        m_turnLogT = 0.0f;

        if (m_turnCount) {
          Logger::info(str::format("VR: Body: turned ", m_turnCount, " times, max pull ", m_turnMax / Deg, " degrees in a frame"));
          m_turnCount = 0;
          m_turnMax = 0.0f;
        }
      }
    } else if (seated || !g_freeNeck) {
      m_yawVel = 0.0f;
      m_neckOver = 0.0f;
      m_turning = false;
    }

    if (!seated && !g_freeNeck) {
      float off = std::remainder(target - m_yaw, 6.2831853f);

      // Walking it follows at once; standing, only once well off (or the head's alone without the hands)
      // 29/10: tracked, the real shoulders followed at once (their jitter eased)
      if (real)
        m_yaw += off * (1.0f - std::exp(-15.0f * dt));
      else if (speed > StillSpeed)
        m_yaw += off * (1.0f - std::exp(-12.0f * dt));
      else if (std::abs(off) > (handsVote ? DeadZone : DeadZone * 0.5f))
        m_yaw += off * (1.0f - std::exp(-YawRate * dt));
      else
        m_yaw += off * (1.0f - std::exp(-0.8f * dt));  // 28/10: back under the head slowly

      m_yaw = headYaw + std::clamp(std::remainder(m_yaw - headYaw, 6.2831853f), -NeckMax, NeckMax);
    }

    // 01/12 (MODWVR 1.2, d3d9.vrBodyTurnModwvr): the torso's heading from his controller (standing / walking, not seated, not lying)
    const bool turnModwvr = g_turnModwvr && !seated && m_lie < 0.05f;
    // 02/12: this frame's turn by the stick, before the lying block below takes it (the legs' pelvis heading turns with it too)
    const float stickNow = vrHeadLookPeekStickTurn();

    if (turnModwvr) {
      float pitch = 0.0f;
      vrHeadPitch(pitch);
      m_yaw = bodyTurnStep(headYaw, pitch, dt, stickNow, hands.has[0], hands.has[1], hands.position[0], hands.position[1], chestAt, eyes, u);
    } else if (g_bt.init) {
      g_bt.init = false;
      Logger::info(seated ? "VR: Body turn: seated: the heading as before" : m_lie >= 0.05f ? "VR: Body turn: lying: the heading as before" : "VR: Body turn: off");
    }

    // 30/11 (diagnostic: the pouch on the stick's turns): the head's yaw off the body's heading now (radians, game sign)
    vrBodyNoteYawOff(std::remainder(headYaw - m_yaw, 6.2831853f));

    // 10/11 (user: "lying down does not work", "copy the other mod's logic exactly"): MODWVR's lying mode, its numbers
    // (fnv-re/modwvr-exato-corpo-rastreado.md §3.4 and §8), on our body: lying is mode B of its posture classifier, the
    // head's height over the floor against the standing one; the body's axis and roll from the headset, locked as it lies
    {
      constexpr float Deg = 0.017453293f;
      float eyesUp = (eyes.z - rootAt.z) / u;
      uint32_t lieMode = vrOptionsLieMode();

      // 12/11: the view's turn since last frame in the game's world (the turning stick's snap or smooth step, the head's
      // own movement with it), for the lying body below; the stick's turn is taken every frame so none piles up
      static float prevViewYaw = 0.0f;
      static bool  hasPrevViewYaw = false;
      float stickTurn = 0.0f;
      bool  stickStep = vrHeadLookTakeStickTurn(stickTurn);
      float viewStep  = hasPrevViewYaw ? std::remainder(headYaw - prevViewYaw, 6.2831853f) : 0.0f;
      prevViewYaw = headYaw;
      hasPrevViewYaw = true;
      // 13/11: in a bed, lying as by the stick (on the back), the bed's axis
      bool stickLie = (g_stickLie || bed) && !seated && !airborne && !g_standing;

      // Its lengths, from the game's pose (m)
      auto length = [&] (Bone from, Bone to) {
        return m_bones[from] && m_bones[to] ? vrLength(position(m_bones[to]) - position(m_bones[from])) / u : 0.0f;
      };
      float leg = std::max(length(LeftThigh, LeftCalf) + length(LeftCalf, LeftFoot), 0.3f);
      float spineLen = std::max(length(Pelvis, Spine) + length(Spine, Spine1) + length(Spine1, Spine2) + length(Spine2, Neck), 0.2f);

      // S[0]: the standing head height, raised whenever higher, slowly to the head while standing (dt/3)
      if (m_standEyes <= 0.0f)
        m_standEyes = std::max(eyesUp, 1.2f);

      m_standEyes = std::max(m_standEyes, eyesUp);
      // r = head / max(0.3, standing); its quirk: the head at or under 0.3 m reads 1
      float r = eyesUp <= 0.3f ? 1.0f : eyesUp / std::max(0.3f, m_standEyes);

      // (10/11, the log: "77 % of the standing 0.64 m": the quirk's 1 let the standing height sink to the floor) only
      // standing for real, not lying, the head over 0.3 m
      if (eyesUp > 0.3f && eyesUp / std::max(0.3f, m_standEyes) > 0.85f && m_lie <= 0.0f && !g_stickLie && !seated && !airborne)
        m_standEyes += (eyesUp - m_standEyes) * std::min(dt / 3.0f, 1.0f);

      float neckUp  = eyesUp - EyesUp;
      float stretch = (neckUp - spineLen) / std::max(0.001f, leg);

      // Mode B: armed under 26 % for 0.33 s, at once under 20 %; out over 45 % with the stretch over 0.38
      bool canLie = lieMode != 0 && !seated && !airborne && !g_standing;

      if (!m_lieB) {
        m_lieArm = canLie && r < 0.26f ? m_lieArm + dt : 0.0f;

        if (canLie && (r < 0.2f || m_lieArm > 0.33f))
          m_lieB = true;
      } else if (!canLie || (r > 0.45f && stretch > 0.38f)) {
        m_lieB   = false;
        m_lieArm = 0.0f;
      }

      bool lying = m_lieB || stickLie || (g_standing && g_standingLying);

      // The lying weight w: up at most 2.857 a second with the neck under 0.75 spine lengths (else 2), down 2 a second
      float rise = (neckUp / spineLen < 0.75f ? 2.857f : 2.0f) * dt;
      m_lie = lying ? std::min(m_lie + rise, 1.0f) : std::max(m_lie - 2.0f * dt, 0.0f);

      // The headset's axes (the game's world, Z up): its right, forward and up
      VrVector3 zUp = { 0.0f, 0.0f, 1.0f };
      VrVector3 headRight = cross(look, up);
      auto flat = [] (const VrVector3& v) { return VrVector3 { v.x, v.y, 0.0f }; };

      // §8.1: the axis from the feet to the head, from the headset
      auto measureAxis = [&] (VrVector3& axis) {
        VrVector3 rightFlat = flat(headRight);
        VrVector3 agree = flat(look + up * 2.0f);

        if (vrLength(rightFlat) > 0.35f) {
          axis = unit(flat(cross(zUp, headRight)), VrVector3 { 0.0f, 1.0f, 0.0f });

          // Looking down, the head low: face down, kept; looking straight up: face up, the other way; else it agrees
          // with the headset's forward and twice its up
          if (look.z < -0.25f && eyesUp < 0.35f * leg) {
          } else if (look.z > 0.95f) {
            axis = axis * -1.0f;
          } else if (vrLength(agree) > 1e-3f && vrDot(axis, agree) < 0.0f) {
            axis = axis * -1.0f;
          }
        } else {
          VrVector3 body = { std::sin(m_yaw), std::cos(m_yaw), 0.0f };
          axis = vrLength(agree) > 0.2f ? unit(agree, body) : body;
        }
      };

      if (m_lie <= 0.0f) {
        m_lieLocked = false;
        m_lieOffFor = 0.0f;
      } else {
        VrVector3 measured = m_lieF;
        measureAxis(measured);

        // The stick's lying and a bed: the legs ahead the way the body faced (ours, not MODWVR's)
        if (bed && stickLie) {
          measured = g_bedLegs * -1.0f;
        } else if (stickLie) {
          if (!g_stickLieHasLegs) {
            g_stickLieLegs    = VrVector3 { std::sin(m_yaw), std::cos(m_yaw), 0.0f };
            g_stickLieHasLegs = true;
          }

          measured = g_stickLieLegs * -1.0f;
        } else if (g_standing && g_standingLying && vrLength(flat(g_standingLegs)) > 0.1f) {
          measured = unit(flat(g_standingLegs), VrVector3 { 0.0f, 1.0f, 0.0f }) * -1.0f;
        }

        if (!m_lieLocked || (bed && stickLie)) {
          m_lieF = measured;
          m_lieLocked = true;
          m_lieOffFor = 0.0f;
        } else if (!stickLie) {
          // Off by more than 30 degrees for 1.5 s: turned towards it at 30 degrees a second (past 110, left)
          float off = std::acos(std::clamp(vrDot(measured, m_lieF), -1.0f, 1.0f));
          m_lieOffFor = off > 30.0f * Deg && off < 110.0f * Deg ? m_lieOffFor + dt : 0.0f;

          if (m_lieOffFor > 1.5f) {
            float step = std::min(30.0f * Deg * dt, off);
            float side = (m_lieF.x * measured.y - m_lieF.y * measured.x) >= 0.0f ? 1.0f : -1.0f;
            float yaw  = std::atan2(m_lieF.x, m_lieF.y) - side * step;
            m_lieF = VrVector3 { std::sin(yaw), std::cos(yaw), 0.0f };
          }
        }

        // 12/11 (user: lying down, the right stick's turn: "past 70 degrees it turns the BODY, my camera ends up behind his
        // body"): the view turns free of the lying body up to 70 degrees, like a neck (stick or the real head); past it the
        // body pivots round the head with the view, its heading held every frame at the view's yaw -/+ 70 degrees, 1:1, no
        // smoothing. The body hangs from the eyes (neckTop), so the head end stays under the camera after the turn
        {
          const float LieNeck = g_lieNeckDeg * Deg;
          VrVector3 faced  = m_lieSupine ? m_lieF * -1.0f : m_lieF;
          float     facing = std::atan2(faced.x, faced.y);
          float     away   = std::remainder(facing - headYaw, 6.2831853f);

          static uint32_t pivotFired = 0, pivotSince = 0;
          static float    lieLogWait = 0.0f;
          static bool     lieStickSince = false;

          // 12/11 (user: "the right stick must turn the body together when it passes 55"): a stick step that takes the view
          // past the limit turns the body by the whole step (the view's turn in the world: head yaw from the headset's
          // forward in the game's world, so the stick's turn is in it), keeping the offset it had before the step; the
          // hard clamp below then only catches what is left (the real head)
          // 13/11: in a bed the bed holds the body: no pivot
          if (!bed && stickStep && std::abs(away) > LieNeck && std::abs(viewStep) > 0.01f && std::abs(std::remainder(away + viewStep, 6.2831853f)) <= LieNeck + 0.02f) {
            float yawF = std::atan2(m_lieF.x, m_lieF.y) + viewStep;
            m_lieF = VrVector3 { std::sin(yawF), std::cos(yawF), 0.0f };
            faced  = m_lieSupine ? m_lieF * -1.0f : m_lieF;
            facing = std::atan2(faced.x, faced.y);
            away   = std::remainder(facing - headYaw, 6.2831853f);
            pivotFired++;
            pivotSince++;

            if (stickLie)
              g_stickLieLegs = m_lieF * -1.0f;
          }

          if (!bed && std::abs(away) > LieNeck) {
            float turnBy = headYaw + std::copysign(LieNeck, away) - facing;
            float yawF   = std::atan2(m_lieF.x, m_lieF.y) + turnBy;
            m_lieF = VrVector3 { std::sin(yawF), std::cos(yawF), 0.0f };
            facing += turnBy;
            away = std::remainder(facing - headYaw, 6.2831853f);
            pivotFired++;
            pivotSince++;

            if (stickLie)
              g_stickLieLegs = m_lieF * -1.0f;
          }

          // 12/11: while lying and turning (a stick step or the clamp firing), at most once a second: the view's yaw in the
          // world, the stick's and the head's parts (the game's heading sign), the body's heading and how often it pivoted
          lieStickSince = lieStickSince || stickStep;
          lieLogWait -= dt;

          if (m_lie > 0.5f && lieLogWait <= 0.0f && (lieStickSince || pivotSince)) {
            float bodyHeading = 0.0f, headRef = 0.0f;
            vrHeadLookAngles(bodyHeading, headRef);
            Logger::info(str::format("VR: Lying: view yaw ", int(headYaw / Deg), " deg (stick ", int(bodyHeading / Deg), " deg + head ", int(headRef / Deg),
              " deg), body ", int(facing / Deg), " deg, ", int(away / Deg), " deg off the view, pivot fired ", pivotFired, " times (", pivotSince, " in the last second)"));
            lieLogWait    = 1.0f;
            pivotSince    = 0;
            lieStickSince = false;
          }
        }

        // §8.1: the chest's front A = F x head-right, square to F, pulled to it at 120 degrees a second times its
        // confidence (1.5 times its length); the roll acos(-A.z): 0 face down, 90 degrees on the side, 180 face up
        VrVector3 front = cross(m_lieF, headRight);
        float confidence = std::min(1.5f * vrLength(front), 1.0f);
        front = front - m_lieF * vrDot(front, m_lieF);

        if (stickLie)
          front = zUp, confidence = 1.0f;

        if (vrLength(front) > 1e-3f) {
          front = unit(front, zUp);
          float off = std::acos(std::clamp(vrDot(front, m_lieA), -1.0f, 1.0f));
          float step = std::min(120.0f * Deg * confidence * dt, off);
          m_lieA = off > 1e-4f ? unit(m_lieA + (front - m_lieA) * (step / off), front) : front;
        }

        m_lieA = unit(m_lieA - m_lieF * vrDot(m_lieA, m_lieF), zUp);
        m_lieRoll = std::acos(std::clamp(-m_lieA.z, -1.0f, 1.0f));

        // For the rest of the body: the legs' way, on the back or front, its heading the axis's
        m_lieDir    = m_lieF * -1.0f;
        m_hasLieDir = true;
        m_lieSupine = m_lieRoll > 90.0f * Deg;
        // Faced towards the feet on the back, towards the head on the front, so the spine's lay below is a pitch and its
        // side's turn at most a quarter
        VrVector3 heading = m_lieSupine ? m_lieF * -1.0f : m_lieF;
        float lieYaw = std::atan2(heading.x, heading.y);
        m_yaw = lieYaw + std::remainder(m_yaw - lieYaw, 6.2831853f) * (1.0f - m_lie);
      }

      if (!stickLie)
        g_stickLieHasLegs = false;

      bool shownLying = m_lie > 0.5f;
      g_lyingNow = shownLying;

      if (shownLying != m_wasLying) {
        m_wasLying = shownLying;

        if (shownLying)
          Logger::info(str::format("VR: Lying: body follows the view past +/-", int(g_lieNeckDeg + 0.5f), " deg (stick/head)"));

        Logger::info(shownLying ? str::format("VR: Body: lying down (MODWVR's lying mode", bed ? ", in a bed" : g_standing && g_standingLying ? ", on the Vertibird's bed" : stickLie ? ", by the stick" : "",
            bedLike ? str::format(", the hip on the mattress ", (mattressZ - rootAt.z) / u, " m over the player's place") : std::string(""), "): the eyes ", eyesUp,
            " m over the feet, ", int(r * 100.0f), " % of the standing ", m_standEyes, " m, rolled ", int(m_lieRoll / Deg),
            " degrees (0 face down, 180 face up)")
          : std::string("VR: Body: up from lying down"));
      }

      if (m_lie <= 0.0f)
        m_hasLieDir = false;
    }

    float rootYaw = std::atan2(rootRotation.m[0][1], rootRotation.m[1][1]);

    if (seated)
      m_yaw = rootYaw + std::remainder(m_yaw - rootYaw, 6.2831853f) * std::exp(-8.0f * dt);

    // 01/12 (MODWVR 1.2 stage 2, d3d9.vrBodyLegSteps): the pelvis heading P lags the torso's m_yaw by his dead band (35 deg standing, 10 walking; walking
    // also eased over 0.35 s; his 0x100647e3..0x100648f2): the skeleton is turned by P (pelvis, legs), and the chest squaring below (to m_yaw, clamped
    // 40 deg) turns Spine1 / Spine2 the rest of the way, so the belly up faces m_yaw and the legs never twist more than the band behind it
    // 02/12 (d3d9.vrBodyLegBlend): legOwner = P runs (in the air too, so a jump or a fall never sets it again); legSteps = on the ground (planted
    // feet, steps, the IK). Without the key as before: P only on the ground, set to the torso's each time it comes back
    const bool legOwner = g_legSteps && turnModwvr && !g_hasPilotSeat && !g_standing;
    const bool legSteps = legOwner && !airborne;
    const bool pRuns = g_legBlend ? legOwner : legSteps;
    const bool walkingNow = speed > StillSpeed;

    if (walkingNow != g_air.walking) {
      g_air.walking = walkingNow;
      g_air.walkSwitches++;
    }

    const bool drawnFresh = g_air.drawnHas && GetTickCount() - g_air.drawnTick < 500;

    if (pRuns) {
      constexpr float Deg = 0.017453293f;
      LegState& L = g_legs;

      if (!L.has) {
        L = LegState();
        L.has = true;
        // 02/12: from the legs as they were drawn (the torso's heading while P was off), not snapped to the torso's
        L.P = L.prevP = g_legBlend && drawnFresh ? g_air.drawn : m_yaw;

        if (++g_air.modeLines <= 200 || g_air.modeLines % 50 == 0)
          Logger::info(g_legBlend && drawnFresh
            ? str::format("VR: Legs: pelvis heading taken from the legs as drawn (", L.P / Deg, " deg; the torso's ", m_yaw / Deg, " deg)")
            : str::format("VR: Legs: pelvis heading set to the torso's (", m_yaw / Deg, " deg)"));
      }

      // 02/12 (d3d9.vrBodyLegsStickTurn; log 6307 2204-2246: after two 30-degree snap turns standing the pelvis stayed 35 deg behind the torso,
      // "chest - pelvis -35 deg", until the legs stepped): the stick turns P with the torso (bodyTurnStep adds it to Y); no rate, no step from it
      L.stick = 0.0f;

      if (g_legStick && std::isfinite(stickNow) && std::abs(stickNow) > 1e-6f) {
        L.P     = std::remainder(L.P + stickNow, 6.2831853f);
        L.prevP = std::remainder(L.prevP + stickNow, 6.2831853f);
        L.stick = stickNow;
      }

      if (walkingNow && g_walkRoot) {
        // 02/12 (d3d9.vrBodyLegsFollowWalk): the game's walk/run animation steps along ITS heading (rootYaw: the stick's heading plus the head's yaw,
        // vr_head_look.h), and the skeleton is turned by P - rootYaw, so any difference slid the feet sideways (v sin of it: 1.7 m/s at 5 m/s and
        // 20 deg) while P followed the torso (10 deg band, 0.35 s) and the torso does not follow the walk (MODWVR's solver): the legs along the
        // walk, eased 0.1 s; the chest squaring turns the spine toward the torso's heading as before
        L.P = std::remainder(L.P + std::remainder(rootYaw - L.P, 6.2831853f) * (1.0f - std::exp(-std::max(dt, 0.0f) / 0.1f)), 6.2831853f);
      } else {
        float d  = std::remainder(m_yaw - L.P, 6.2831853f);
        float db = (walkingNow ? 10.0f : 35.0f) * Deg;

        if (std::abs(d) > db) {
          float move = d - (d > 0.0f ? db : -db);

          // 02/12 (vrBodyLegBlend): a big excess (P left along the walk when it stops) taken at 360 deg/s at most, not in one frame
          if (g_legBlend)
            move = std::clamp(move, -6.2831853f * std::max(dt, 0.0f), 6.2831853f * std::max(dt, 0.0f));

          L.P = std::remainder(L.P + move, 6.2831853f);
        }

        if (walkingNow)
          L.P = std::remainder(L.P + std::remainder(m_yaw - L.P, 6.2831853f) * std::min(1.0f, dt / 0.35f), 6.2831853f);
      }

      float r = dt > 1e-4f ? std::remainder(L.P - L.prevP, 6.2831853f) / dt : 0.0f;
      L.prevP = L.P;
      L.rate += (r - L.rate) * std::min(1.0f, dt / 0.1f);

      // In the air the feet are the animation's: none stays planted for the landing (a new plant where they come down)
      if (airborne) {
        L.planted[0] = L.planted[1] = false;
        L.swing[0] = L.swing[1] = false;
      }
    } else if (g_legs.has) {
      g_legs.has = false;
      g_air.modeSwitches++;

      if (++g_air.modeLines <= 200 || g_air.modeLines % 50 == 0)
        Logger::info(str::format("VR: Legs: the legs turn with the body again (", seated ? "seated" : m_lie >= 0.05f ? "lying" : g_hasPilotSeat ? "a seat"
          : g_standing ? "a cabin" : airborne ? "in the air" : "switched off", g_legBlend ? "; blended 0.15 s" : "", ")"));
    }

    float legYaw = pRuns ? g_legs.P : m_yaw;

    // 02/12 (d3d9.vrBodyLegBlend): a change of who gives the legs' heading (P or the torso's) blended over 0.15 s from the heading drawn last frame
    if (g_legBlend) {
      int32_t source = pRuns ? 1 : 0;

      if (drawnFresh && g_air.source >= 0 && source != g_air.source)
        g_air.blendT = 0.15f;

      g_air.source = source;

      if (drawnFresh && g_air.blendT > 0.0f && std::isfinite(g_air.drawn)) {
        float part = std::clamp(dt / g_air.blendT, 0.0f, 1.0f);
        legYaw = std::remainder(g_air.drawn + std::remainder(legYaw - g_air.drawn, 6.2831853f) * part, 6.2831853f);
        g_air.blendT = std::max(0.0f, g_air.blendT - dt);
      } else {
        g_air.blendT = 0.0f;
      }

      g_air.drawn     = legYaw;
      g_air.drawnHas  = true;
      g_air.drawnTick = GetTickCount();
    }

    legsAirSummary(dt);

    const VrVector3 legForward = { std::sin(legYaw), std::cos(legYaw), 0.0f };
    const VrVector3 legRight   = { std::cos(legYaw), -std::sin(legYaw), 0.0f };
    VrGameRotation turn = headingTurn(std::remainder(legYaw - rootYaw, 6.2831853f));
    VrVector3 forward = { std::sin(m_yaw), std::cos(m_yaw), 0.0f };
    VrVector3 right   = { std::cos(m_yaw), -std::sin(m_yaw), 0.0f };

    // (for the log at the end)
    VrVector3 feetAt = read<VrVector3>(object, VrGame::RefLocation);
    VrVector3 flat = { };
    float tilt = 0.0f;

    if (!g_hasPilotSeat) {
    // The feet where they stand, before the body is moved (turned with it)
    VrVector3 feet[2] = {
      rootAt + turn * (position(m_bones[LeftFoot]) - rootAt),
      rootAt + turn * (position(m_bones[RightFoot]) - rootAt),
    };

    // The neck's top (the head bone's pivot), where it must be: behind and below the eyes
    // 10/11 (the log lying: the head 21 cm behind the eyes, the view over the chest, "inside the body, transparent"): lying,
    // the head under the eyes as MODWVR's (the neck hung from the eyes): the menu's body behind (for standing) left out
    VrVector3 neckTop = eyes - look * (EyesForward * u) - up * (EyesUp * u) - forward * (g_behind * u * (1.0f - std::clamp(m_lie, 0.0f, 1.0f)));

    // 18/11 (user: "raise my view"; the VR menu's Visão acima do corpo): the body lowered under the camera by this much (the world's vertical), not seated (vehicle, ride, the real seat) and fading out
    // lying; the real eye height, the floor and the calibration are untouched; the arms still reach the hands
    if (!seated)
      neckTop.z -= g_viewAbove * u * (1.0f - std::clamp(m_lie, 0.0f, 1.0f));

    // 10/11 (user: "in the VR menu, to set it myself"): lying, the menu's Deitado: câmera p/ frente/trás moves the view along
    // the body (towards the feet when positive): the body the other way under it
    if (m_lie > 0.0f && m_hasLieDir) {
      VrVector3 feetWay = { -m_lieF.x, -m_lieF.y, 0.0f };

      if (vrLength(feetWay) > 0.1f)
        neckTop = neckTop - unit(feetWay, forward) * (vrOptionsLieEyeAhead() * u * std::clamp(m_lie, 0.0f, 1.0f));
    }

    // 10/11 (user: "just repeat his logic: the camera must see my whole body, not be inside it"): no change of ours here
    // any more; as MODWVR, the view stays at the eyes and the body hangs from the neck under them, the spine's profile
    // curving up from the floor to the neck (VrSneak puts the eyes 0.40 m over the floor lying by the stick)

    // Turned first
    setWorld(root, turn * rootRotation, nullptr);
    refresh(root);

    // 27/10 (user: the arms out of my real shoulders): as tall as the player, scaled from its feet (the standing eyes
    // and the game's head at their highest yet), so its shoulders, where the first-person arms come out, are the
    // player's own; lower than that it goes down as before
    float eyesHigh = (eyes.z - feetAt.z) / u;
    float headHigh = (position(m_bones[Head]).z - feetAt.z) / u;

    // 28/10: the most common height (the highest ever was a step or a jump, 2.05 m)
    if (!airborne && !seated && eyesHigh >= EyesCountLow && eyesHigh < EyesCountHigh) {
      uint32_t bin = std::min(uint32_t((eyesHigh - EyesCountLow) * 100.0f), EyesBins - 1);
      m_eyesCount[bin]++;
      uint32_t most = 0;

      for (uint32_t b = 1; b < EyesBins; b++)
        most = m_eyesCount[b] > m_eyesCount[most] ? b : most;

      if (m_eyesCount[most] >= 30)
        m_tallEyes = EyesCountLow + (float(most) + 0.5f) / 100.0f;

      // Halved now and then, the newest heights count most (another player, the headset moved)
      if (m_eyesCount[most] > 20000) {
        for (uint32_t& c : m_eyesCount)
          c /= 2;
      }
    }

    if (!airborne && !seated && headHigh > 0.9f && headHigh < 2.2f) {
      // 06/11 (user, MODWVR growing up: the head well above the body; the log: the eyes still counted 1.475 m from the child's
      // height, the model's head 1.28 -> 1.53 m, scaled 1): the model grew, the eyes' count starts over
      if (m_tallHead > 0.9f && headHigh > m_tallHead + 0.05f) {
        for (uint32_t& c : m_eyesCount)
          c = 0;

        m_tallEyes = 0.0f;
        Logger::info(str::format("VR: Body: the model grew, its head ", m_tallHead, " -> ", headHigh, " m: the eyes' height is measured again"));
      }

      m_tallHead = std::max(m_tallHead, headHigh);
    }

    float tall = m_tallEyes > 1.0f && m_tallHead > 0.9f ? std::clamp((m_tallEyes - EyesUp) / m_tallHead, 1.0f, MaxScale) : 1.0f;
    m_scale += (tall - m_scale) * std::min(dt / ScaleEase, 1.0f);

    if (m_scale > 1.002f && std::isfinite(m_scale)) {
      write(root, VrGame::ObjectLocalScale, read<float>(root, VrGame::ObjectLocalScale) * m_scale);
      refresh(root);
    }

    // 07/11 (user: "taking the gun the body moves back"; the log: the game's head 35 to 41 cm ahead of the feet with a
    // rifle out, 3 to 5 cm with it away): the game's aiming stance leans the chest forward, and the body is placed by
    // its head (under the player's), so it went back that far. The stance's lean past a standing one's taken out of the
    // spine first (as its crouch bend is put in), the body upright under the player as with the weapon away
    if (!seated && m_lie < 0.05f) {
      constexpr float LeanStanding = 0.06f;   // m: the head ahead of the spine's foot standing
      constexpr float LeanMostOut  = 0.6f;    // radians (34 degrees)
      VrVector3 base = position(m_bones[Spine]);
      VrVector3 lean = position(m_bones[Head]) - base;
      float ahead = vrDot(lean, forward);
      float high  = lean.z;
      float past  = ahead - LeanStanding * u;

      if (past > 0.005f * u && high > 0.1f * u && std::isfinite(past)) {
        float back = std::clamp(std::atan2(ahead, high) - std::atan2(ahead - past, high), 0.0f, LeanMostOut);
        const Bone chain[3] = { Spine, Spine1, Spine2 };

        for (uint32_t i = 0; i < 3; i++) {
          float angle = back * BendShares[i];
          VrVector3 to = VrVector3 { 0.0f, 0.0f, 1.0f } * std::cos(angle) - forward * std::sin(angle);
          aim(m_bones[chain[i]], { 0.0f, 0.0f, 1.0f }, to);
        }

        static uint32_t leanLogs = 0;
        static float loggedBack = -1.0f;

        if (leanLogs < 20 && std::abs(back - loggedBack) > 0.1f) {
          leanLogs++;
          loggedBack = back;
          VrVector3 hips = position(m_bones[Pelvis]) - rootAt;
          Logger::info(str::format("VR: Body: the game's stance leaned its head ", ahead / u * 100.0f, " cm ahead of the spine (the hips ",
            vrDot(hips, forward) / u * 100.0f, " cm ahead of the feet): straightened ", back * 57.29578f,
            " degrees, the head now ", vrDot(position(m_bones[Head]) - base, forward) / u * 100.0f, " cm ahead"));
        }
      }
    }

    // 10/11: MODWVR's lying spine (§3.4 step 3, §8.3): the hip this high over the floor (12 % of the leg, 4 % more on the
    // side), the segments' elevations fitted so the neck is where the head puts it (weights 0.15, 0.5, 1, 1.4; at most
    // 88 degrees, the pelvis 65; 24 halvings on [0, 10.2393]), each segment along cos(a) F + sin(a) up, its side the lying
    // right A x F; blended by w
    if (m_lie > 0.01f && m_hasLieDir) {
      constexpr float Deg = 0.017453293f;
      const Bone chain[5] = { Pelvis, Spine, Spine1, Spine2, Neck };
      bool all = true;

      for (Bone b : chain)
        all = all && m_bones[b];

      if (all && m_bones[LeftThigh] && m_bones[LeftCalf] && m_bones[LeftFoot]) {
        float w = m_lie;
        VrVector3 zUp = { 0.0f, 0.0f, 1.0f };
        VrVector3 F = m_lieF, A = m_lieA;
        VrVector3 R = unit(cross(A, F), VrVector3 { 1.0f, 0.0f, 0.0f });
        float legLen = vrLength(position(m_bones[LeftCalf]) - position(m_bones[LeftThigh]))
                     + vrLength(position(m_bones[LeftFoot]) - position(m_bones[LeftCalf]));
        float segment[4], total = 0.0f;

        for (uint32_t i = 0; i < 4; i++) {
          segment[i] = vrLength(position(m_bones[chain[i + 1]]) - position(m_bones[chain[i]]));
          total += segment[i];
        }

        for (uint32_t i = 0; i < 4; i++)
          segment[i] = segment[i] > 0.0f ? segment[i] : 0.25f * total;

        float hip   = (bedLike ? std::max(rootAt.z, mattressZ) : rootAt.z) + 0.12f * legLen + 0.04f * legLen * std::sin(m_lieRoll);
        float neckZ = neckTop.z - (position(m_bones[Head]).z - position(m_bones[Neck]).z);
        float wanted = std::clamp(neckZ - hip, 0.0f, total);
        constexpr float Weights[4] = { 0.15f, 0.5f, 1.0f, 1.4f };

        auto height = [&] (float k) {
          float h = 0.0f;

          for (uint32_t i = 0; i < 4; i++)
            h += segment[i] * std::sin(std::clamp(k * Weights[i], 0.0f, 88.0f * Deg));

          return h;
        };

        float lo = 0.0f, hi = 10.2393f, k = hi;

        if (height(hi) > wanted) {
          for (uint32_t step = 0; step < 24; step++) {
            float mid = 0.5f * (lo + hi);
            (height(mid) < wanted ? lo : hi) = mid;
          }

          k = 0.5f * (lo + hi);
        }

        for (uint32_t i = 0; i < 4; i++) {
          float elevation = std::clamp(k * Weights[i], 0.0f, (i == 0 ? 65.0f : 88.0f) * Deg);
          VrVector3 along = unit(F * std::cos(elevation) + zUp * std::sin(elevation), F);
          VrVector3 now = position(m_bones[chain[i + 1]]) - position(m_bones[chain[i]]);
          float nowLength = vrLength(now);

          if (nowLength < 1e-3f)
            continue;

          VrVector3 to = unit(now * ((1.0f - w) / nowLength) + along * w, along);
          aim(m_bones[chain[i]], now, to);

          // Its side to the lying right (a turn about the segment only): the pelvis by its thighs, the spine by its shoulders
          VrVector3 sideNow = i == 0
            ? position(m_bones[RightThigh]) - position(m_bones[LeftThigh])
            : (m_bones[RightUpperArm] && m_bones[LeftUpperArm] ? position(m_bones[RightUpperArm]) - position(m_bones[LeftUpperArm]) : VrVector3 { });
          sideNow = sideNow - to * vrDot(sideNow, to);
          VrVector3 sideTo = R - to * vrDot(R, to);

          if (vrLength(sideNow) > 1e-3f && vrLength(sideTo) > 1e-3f) {
            sideNow = unit(sideNow, R);
            sideTo  = unit(sideNow * (1.0f - w) + unit(sideTo, R) * w, R);
            aim(m_bones[chain[i]], sideNow, sideTo);
          }
        }
      }
    }

    // 10/11: the eyes over the feet (m), for the low postures' legs below
    const float eyesUpNow = (eyes.z - rootAt.z) / u;

    // Bent forward as it goes down (last frame's depth)
    float depth = std::clamp(m_drop / (CrouchDepth * u), 0.0f, 1.0f);
    tilt = airborne || m_lie > 0.05f ? 0.0f : CrouchTilt * depth;

    if (tilt > 0.01f) {
      const Bone chain[3] = { Spine, Spine1, Spine2 };

      for (uint32_t i = 0; i < 3; i++) {
        float angle = tilt * BendShares[i];
        VrVector3 to = VrVector3 { 0.0f, 0.0f, 1.0f } * std::cos(angle) + forward * std::sin(angle);
        aim(m_bones[chain[i]], { 0.0f, 0.0f, 1.0f }, to);
      }
    }

    // Moved so that its head is at the neck's top, never above where the game stands it
    VrVector3 head = position(m_bones[Head]);
    m_lastNativeHead = head;
    m_headInBody     = vrTranspose(frameOf(forward, VrVector3 { 0.0f, 0.0f, 1.0f })) * rotation(m_bones[Head]);
    m_hasHeadInBody  = true;
    // 13/11: in a bed the lying body is also raised to the eyes on the pillow (the player's place is on the floor)
    float wantedDrop = airborne ? 0.0f : std::clamp(head.z - neckTop.z, bedLike && m_lie > 0.0f ? -1.5f * u : 0.0f, (MaxDrop + 2.0f * m_lie) * u);

    // 08/11 (user: "the same swimming": out of the body; the log: in the water the game's camera 2.1 to 2.7 m over the
    // feet, which sink): it never went above where the game stands it (the feet kept on the ground); with the eyes this
    // far above its head it rises to them (only a swim, or a ledge, puts them so high), back down under the lower gap
    {
      constexpr float RaiseFrom = 0.30f, RaiseUntil = 0.15f, RaiseMost = 1.5f;
      float above = (neckTop.z - head.z) / u;

      // 19/11 (test corpo-treme: "raised to them" / "back where the game stands it" over and over with a weapon out: the game's aim pose lowering its
      // head for a moment shook the body up and down): raised only after the eyes have stayed that far above it for 0.5 s
      static float aboveFor = 0.0f;
      aboveFor = above > RaiseFrom && std::isfinite(above) ? aboveFor + dt : 0.0f;

      // 29/11 Warthog stage 21: right after leaving its seat, no 0.5 s wait (the user: 'demora para centralizar')
      if (!m_raised && !bedLike && above > RaiseFrom && std::isfinite(above) && aboveFor >= (vrWarthogJustLeft() ? 0.0f : 0.5f)) {
        m_raised = true;
        Logger::info(str::format("VR: Body: the eyes ", above, " m above its head (swimming?): raised to them"));
      } else if (m_raised && !(above > RaiseUntil)) {
        m_raised = false;
        Logger::info("VR: Body: back where the game stands it");
      }

      if (m_raised && m_lie < 0.5f)
        wantedDrop = -std::min(above, RaiseMost) * u;
    }
    // 01/12 (user: "on higher or lower ground I see the neck's hole, it goes up or down"; the cause in this code: the drop was eased over
    // DropEase (0.08 s) after the head, never raised above where the game stands the body (0 at least, the raise only past 0.30 m for 0.5 s),
    // and nothing in the air (airborne: 0), so on a step, a kerb, a fall or a landing the body's neck left the eyes for a moment).
    // d3d9.vrBodyNeckLock, on foot (not seated, not lying, not in a bed, a seat or a cabin): the drop is the head's height over the neck's
    // place every frame, either way, in the air too (as MODWVR hangs its body from the headset); the legs take the ground (the IK below)
    const bool neckLock = g_neckLock && !seated && m_lie < 0.05f && !bedLike && !g_hasPilotSeat && !g_standing;
    const float easedDrop = m_drop + (wantedDrop - m_drop) * std::min(dt / DropEase, 1.0f);

    if (neckLock) {
      float locked = head.z - neckTop.z;

      if (!std::isfinite(locked))
        locked = easedDrop;

      m_drop = std::clamp(locked, -1.5f * u, MaxDrop * u);
    } else {
      m_drop = easedDrop;
    }

    // The proof (on or off): while the ground under the body or the eyes move up or down (the root or the eyes past 1 cm in a frame), a line
    // every 0.1 s: eyes, the neck's place, the drawn head, their gap, the root (the game's feet), and what the eased drop would have been
    {
      static float lastRootZ = 0.0f, lastEyesZ = 0.0f, sampleT = 0.0f;
      static uint32_t neckLogs = 0;
      bool moving = std::abs(rootAt.z - lastRootZ) > 0.01f * u || std::abs(eyes.z - lastEyesZ) > 0.01f * u;
      lastRootZ = rootAt.z;
      lastEyesZ = eyes.z;
      sampleT += dt;

      if (moving && sampleT >= 0.1f && m_lie < 0.05f && !seated && (++neckLogs <= 600 || neckLogs % 100 == 0)) {
        sampleT = 0.0f;
        float drawnHead = head.z - m_drop;
        Logger::info(str::format("VR: Body neck: eyes z ", eyes.z / u, " m, neck place ", neckTop.z / u, " m, drawn head ", drawnHead / u, " m (gap ",
          (drawnHead - neckTop.z) / u * 100.0f, " cm), root ", rootAt.z / u, " m, eyes over the root ", (eyes.z - rootAt.z) / u, " m, drop ", m_drop / u * 100.0f,
          " cm (eased would be ", easedDrop / u * 100.0f, " cm, gap ", (head.z - easedDrop - neckTop.z) / u * 100.0f, " cm)", airborne ? ", in the air" : "",
          neckLock ? ", LOCKED" : ", not locked"));
      }
    }

    VrVector3 shift = { (neckTop.x - head.x) * (1.0f - m_seat), (neckTop.y - head.y) * (1.0f - m_seat), -m_drop };

    // 12/11 (user: with the wrist raised and the Pip-Boy open, "the body or the arm is pushed forward by the game's animation
    // when the menu opens"; the log: the root, camera and body diag steady, so the push must come through the game's pose
    // of the spine chain: the body is placed by its head (neckTop - head), so if the animation moves the spine's foot
    // forward of the root, the whole body is moved back by the same under the head). The spine's place along the heading
    // (from the root) and the left hand's (from the spine) kept as they were before the menu (a 0.3 s average while it is
    // shut); open and standing still, the spine's excess past 2 cm is put back in the root's shift, blended over ~0.1 s.
    // Logged: each frame for ~1 s after each of the first four openings (DIAG), and once with what was pushed and held
    {
      static float baseSpine = 0.0f, baseHand = 0.0f, heldX = 0.0f, openTime = 0.0f, peakX = 0.0f, peakY = 0.0f;
      static bool  hasBase = false, wasOpen = false, summarized = true;
      static uint32_t opens = 0, diagFrames = 0;

      const bool open = g_pipOpen && !seated && m_bones[Spine] && m_bones[LeftHand];
      VrVector3 rootNow = position(root);
      float spineFwd = vrDot(position(m_bones[Spine]) - rootNow, forward);
      float handFwd  = m_bones[LeftHand] ? vrDot(position(m_bones[LeftHand]) - position(m_bones[Spine]), forward) : 0.0f;
      float dtf = std::clamp(dt, 0.0001f, 0.1f);

      if (!open && std::isfinite(spineFwd) && std::isfinite(handFwd)) {
        if (!hasBase) {
          baseSpine = spineFwd;
          baseHand  = handFwd;
          hasBase   = true;
        } else {
          float a = 1.0f - std::exp(-dtf / 0.3f);
          baseSpine += (spineFwd - baseSpine) * a;
          baseHand  += (handFwd - baseHand) * a;
        }
      }

      if (open && !wasOpen) {
        openTime   = 0.0f;
        peakX      = 0.0f;
        peakY      = 0.0f;
        diagFrames = 0;
        summarized = false;
        opens++;
      }

      wasOpen = open;
      float dx = open && hasBase ? spineFwd - baseSpine : 0.0f;
      float dy = open && hasBase ? handFwd - baseHand : 0.0f;
      bool  still = speed < StillSpeed && !airborne && m_lie < 0.05f;
      float over = std::max(std::abs(dx) - 0.02f * u, 0.0f);
      float want = open && still && std::isfinite(dx) ? std::copysign(std::min(over, 0.25f * u), dx) : 0.0f;
      heldX += (want - heldX) * (1.0f - std::exp(-dtf / 0.04f));

      if (std::abs(heldX) > 1e-4f) {
        shift.x += forward.x * heldX * (1.0f - m_seat);
        shift.y += forward.y * heldX * (1.0f - m_seat);
      }

      if (open) {
        openTime += dtf;

        if (std::abs(dx) > std::abs(peakX)) peakX = dx;
        if (std::abs(dy) > std::abs(peakY)) peakY = dy;

        auto cm = [u] (float v) { return int(v / u * 1000.0f + (v >= 0.0f ? 0.5f : -0.5f)) / 10.0f; };

        if (opens <= 4 && diagFrames < 90 && openTime <= 1.1f) {
          diagFrames++;
          if (g_vrPipBoyFrameDiag) Logger::info(str::format("VR: Pip-Boy open diag +", int(openTime * 1000.0f), " ms: the game's spine ", cm(spineFwd), " cm ahead of the root (before the menu ",
            cm(baseSpine), "), its left hand ", cm(handFwd), " cm ahead of the spine (", cm(baseHand), "), the eyes ", cm(vrDot(eyes - rootNow, forward)),
            " cm ahead of the root, the root's shift ", cm(vrDot(shift, forward)), " cm (held ", cm(heldX), "), ", still ? "standing" : "moving"));
        }

        if (!summarized && openTime >= 0.5f) {
          summarized = true;
          Logger::info(str::format("VR: Pip-Boy open: game anim pushed body ", cm(peakX), " cm / arm ", cm(peakY), " cm forward ",
            (std::abs(peakX) > 0.02f * u && still) ? "\xE2\x80\x94 body held (the arm is on our own bend anyway)" : "\xE2\x80\x94 under 2 cm or moving, nothing held"));
        }
      }
    }
    // 07/11 (user, a print: lying, the belt under the eyes, the legs off to the side): from where the root is now (laying
    // it down about its hips moved it; standing it is still at rootAt)
    VrVector3 placed = position(root) + shift;
    setWorld(root, rotation(root), &placed);
    refresh(root);

    // 10/11 (user: "do everything exactly as his"): MODWVR's legs in its low postures (fnv-re/modwvr-exato-corpo-rastreado.md
    // §8.4, §9): mode A (the crouch, kneeling), lying (B), its get-up blend, crawling on the back or side, knee-walking face
    // down, the 30-degree fold, the poles and their limits, the knee's swivel search, the foot's pitch clamp, the floor
    // and the rate limits; standing (none of them) the game's own legs. Ground(...) is the flat floor under the player
    {
      constexpr float Deg = 0.017453293f, Pi = 3.1415927f;
      constexpr float RestLeg = 61.04f, RestAnkle = 7.0746f, RestFoot = 11.74f;
      const float k = u;
      const float dtc = std::clamp(dt, 0.0f, 0.1f), dts = std::clamp(dt, 0.0001f, 0.1f);
      auto ss = [] (float x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * x * (x * (x * 6.0f - 15.0f) + 10.0f); };
      auto perp = [] (const VrVector3& v, const VrVector3& axis) { return v - axis * vrDot(v, axis); };
      auto wrapA = [] (float x) { return std::remainder(x, 6.2831853f); };
      auto slerpV = [&] (VrVector3 x, VrVector3 y, float f) {
        x = unit(x, y); y = unit(y, x);
        float c = std::clamp(vrDot(x, y), -1.0f, 1.0f), an = std::acos(c);

        if (an < 1e-4f)
          return y;

        VrVector3 o = perp(y, x);
        o = vrLength(o) > 1e-5f ? unit(o, y) : unit(perp(VrVector3 { 0.0f, 0.0f, 1.0f }, x), VrVector3 { 1.0f, 0.0f, 0.0f });
        return unit(x * std::cos(an * f) + o * std::sin(an * f), y);
      };
      auto toward = [&] (VrVector3 from, VrVector3 to, float most) {
        float an = std::acos(std::clamp(vrDot(unit(from, to), unit(to, from)), -1.0f, 1.0f));
        return an <= most || an < 1e-5f ? unit(to, from) : slerpV(from, to, most / an);
      };
      auto turnFrame = [&] (uintptr_t bone, VrVector3 aim0, VrVector3 side0, VrVector3 aim1, VrVector3 side1) {
        if (!bone || vrLength(aim0) < 1e-3f || vrLength(aim1) < 1e-3f)
          return;

        VrGameRotation delta = frameOf(aim1, side1) * vrTranspose(frameOf(aim0, side0));

        for (const auto& row : delta.m)
          if (!std::isfinite(row[0]) || !std::isfinite(row[1]) || !std::isfinite(row[2]))
            return;

        setWorld(bone, delta * rotation(bone), nullptr);
        refresh(bone);
      };

      LowState& S = g_low;
      VrVector3 zUp = { 0.0f, 0.0f, 1.0f };
      // 13/11: in a bed the legs lie on the mattress, under the eyes on the pillow
      float floorZ = bedLike ? std::max(rootAt.z, mattressZ) : rootAt.z;
      float w = m_lie, lw = ss(m_lie);
      bool modeB = m_lieB || g_stickLie || bed || (g_standing && g_standingLying);
      const Bone legs[2][3] = { { LeftThigh, LeftCalf, LeftFoot }, { RightThigh, RightCalf, RightFoot } };
      const char* const Toes[2] = { "Bip01 L Toe0", "Bip01 R Toe0" };
      bool bonesOk = m_bones[Pelvis] && m_bones[Neck];

      for (const auto& l : legs)
        for (Bone b : l)
          bonesOk = bonesOk && m_bones[b];

      if (bonesOk) {
        // The leg's lengths, the rest skeleton's foot at its size (§3.1)
        float t  = vrLength(position(m_bones[LeftCalf]) - position(m_bones[LeftThigh]));
        float sh = vrLength(position(m_bones[LeftFoot]) - position(m_bones[LeftCalf]));
        float L  = std::max(t + sh, 1.0f);
        float scale = L / RestLeg;
        float ankleH = std::max(0.02f * L, RestAnkle * scale);
        float footLen = RestFoot * scale > 0.05f * L ? RestFoot * scale : 0.17f * L;
        float beta = std::atan2(ankleH, std::max(0.001f, footLen));
        float footDiag = std::sqrt(ankleH * ankleH + footLen * footLen);
        float fz = floorZ + 0.055f * L;
        float halfHip = 0.5f * vrLength(position(m_bones[RightThigh]) - position(m_bones[LeftThigh]));
        VrVector3 hipMid = (position(m_bones[LeftThigh]) + position(m_bones[RightThigh])) * 0.5f;
        float neckZ = position(m_bones[Neck]).z;
        float spineLen = std::max(vrLength(position(m_bones[Neck]) - position(m_bones[Pelvis])), 1.0f);
        float r = eyesUpNow <= 0.3f ? 1.0f : eyesUpNow / std::max(0.3f, m_standEyes);

        // The body's horizontal velocity S[0xF0] (dt/0.08), a jump over 1.5 L a teleport (reset)
        bool reset = !S.rootHas || vrLength(VrVector3 { rootAt.x - S.lastRoot.x, rootAt.y - S.lastRoot.y, 0.0f }) > 1.5f * L;

        if (!reset && dt > 1e-4f) {
          VrVector3 v = { (rootAt.x - S.lastRoot.x) / dt, (rootAt.y - S.lastRoot.y) / dt, 0.0f };
          S.velocity = S.velocity + (v - S.velocity) * std::min(dt / 0.08f, 1.0f);
        } else if (reset) {
          S.velocity = VrVector3 { };
        }

        S.lastRoot = rootAt;
        S.rootHas  = true;
        float speed = vrLength(S.velocity) / k;

        // S[0x5F0] the head's vertical speed (m/s), dt/0.15
        if (S.headHas && dt > 1e-4f)
          S.headVz += ((eyes.z - S.headZ) / dt / k - S.headVz) * std::clamp(dt / 0.15f, 0.0f, 1.0f);

        S.headZ = eyes.z;
        S.headHas = true;

        // The gait heading H (the pelvis forward, across) and the lying axes
        VrVector3 pelvisRight = unit(position(m_bones[RightThigh]) - position(m_bones[LeftThigh]), VrVector3 { 1.0f, 0.0f, 0.0f });
        VrVector3 pelvisUp    = unit(position(m_bones[Neck]) - position(m_bones[Pelvis]), zUp);
        VrVector3 pelvisFwd   = unit(cross(pelvisUp, pelvisRight), VrVector3 { 0.0f, 1.0f, 0.0f });
        VrVector3 H = unit(VrVector3 { std::sin(m_yaw), std::cos(m_yaw), 0.0f }, VrVector3 { 0.0f, 1.0f, 0.0f });
        float roll = m_lieRoll;
        float sR = std::sin(roll), cH = (1.0f - std::cos(roll)) * 0.5f;
        VrVector3 FL = m_hasLieDir ? m_lieF : H, A = m_hasLieDir ? m_lieA : zUp;
        VrVector3 RL = unit(cross(A, FL), VrVector3 { H.y, -H.x, 0.0f });
        VrVector3 Fh = unit(VrVector3 { FL.x, FL.y, 0.0f }, H);
        VrVector3 Lh = { Fh.y, -Fh.x, 0.0f };

        if (vrDot(Lh, RL) < 0.0f)
          Lh = Lh * -1.0f;

        // §9.5 S[0x28], the trunk's elevation, while lying
        {
          float hipRef = floorZ + 0.12f * L + 0.04f * L * std::sin(roll);
          float theta = std::asin(std::clamp((neckZ - hipRef) / std::max(1.0f, spineLen), 0.0f, 1.0f));
          S.trunk = w > 0.0f ? ss((theta - 25.0f * Deg) / (40.0f * Deg)) : 0.0f;
        }

        // §9.1 the kneel weight S[0x578], the head still S[0x584], the rise S[0x580]
        S.kneel = 1.0f - ss((hipMid.z - fz - t) / (0.3f * t));
        S.stillFor = std::fabs(S.headVz) < 0.03f ? S.stillFor + dt : 0.0f;

        if (S.weightA > 0.5f) {
          if (S.headVz > 0.12f)
            S.rise += 4.0f * dt;
          else if (S.stillFor > 0.4f && S.kneel > 0.99f)
            S.rise -= dt / 0.4f;
        } else {
          S.rise -= dt / 0.4f;
        }

        S.rise = std::clamp(S.rise, 0.0f, 1.0f);

        // §9.1 mode A
        {
          bool moving = speed > 0.2f;
          S.cooldown = std::max(0.0f, S.cooldown - dtc);
          bool blocked = S.getUp > 0.3f || S.cooldown > 0.0f;
          bool lookDown = look.z < -0.55f;
          bool candidate = r > 0.25f && r < 0.62f && (r < 0.55f || !lookDown);
          bool allowed = !seated && !airborne && !g_standing;
          S.fastFor = speed > 0.3f ? S.fastFor + dtc : 0.0f;
          S.hipsUpFor = S.kneel < 0.05f ? S.hipsUpFor + dtc : 0.0f;

          if (!S.modeA) {
            S.armA = allowed && candidate && !moving && !blocked && S.kneel > 0.5f ? S.armA + dtc : 0.0f;
            float need = lookDown && r > 0.52f ? 1.0f : 0.5f;

            if (S.armA > need)
              S.modeA = true;
          } else if (!allowed || r > 0.8f || S.hipsUpFor > 0.15f || S.fastFor > 0.25f || (neckZ - floorZ) < spineLen
                  || S.getUp > 0.3f || S.cooldown > 0.0f) {
            S.modeA = false;
            S.armA = 0.0f;
          }

          float wantA = S.modeA && !modeB ? 1.0f : 0.0f;
          S.weightA += std::clamp(wantA - S.weightA, -dt / 0.45f, dt / 0.35f);
          float crouchWant = std::clamp((0.92f - r) / 0.27f, 0.0f, 1.0f);
          S.crouch += (crouchWant - S.crouch) * std::clamp(dtc / 0.12f, 0.0f, 1.0f);

          if (S.crouch < 0.004f && crouchWant <= 0.0f)
            S.crouch = 0.0f;
        }

        // The crouch heading S[0x570]: 60-degree dead zone, 90 degrees a second
        float hYaw = std::atan2(H.x, H.y);

        if (S.weightA <= 0.0f && !S.modeA) {
          S.headingHas = false;
        } else if (!S.headingHas) {
          S.heading = hYaw;
          S.headingHas = true;
        } else {
          float d = wrapA(hYaw - S.heading);

          if (std::fabs(d) > 60.0f * Deg)
            S.heading = wrapA(S.heading + std::clamp(d - std::copysign(60.0f * Deg, d), -90.0f * Deg * dt, 90.0f * Deg * dt));
        }

        bool low = S.modeA || modeB || S.weightA > 0.001f || w > 0.001f;

        // §8.4.6 the get-up blend S[0x5AC]
        {
          float tRoll = w > 0.0f ? ss((cH - 0.35f) / 0.3f) : 0.0f;
          float tRise = ss((S.trunk - 0.4f) / 0.35f);
          float m = S.headVz > 0.25f && S.trunk > 0.35f ? 1.0f : tRise;
          float target = m * tRoll;

          if (w > 0.0f && !modeB)
            target = std::max(target, S.getUp);

          S.getUp += std::clamp(target - S.getUp, -dt / 0.8f, dt / 0.35f);

          if (S.getUp > 0.3f)
            S.cooldown = 1.2f;

          if (w <= 0.0f)
            S.getUp = 0.0f;
        }

        float g = ss(S.getUp);

        // §8.4.8 / §9.3 settled lying, the crawl flag and blend, the speed factor, the distance
        S.settledFor = modeB && w >= 0.999f ? S.settledFor + dt : 0.0f;
        bool settled = S.settledFor > 0.5f && S.trunk < 0.35f && std::fabs(S.headVz) < 0.2f;

        if (settled) {
          S.movingFor = speed > 0.15f ? S.movingFor + dt : 0.0f;
          S.quietFor  = speed < 0.08f ? S.quietFor + dt : 0.0f;

          if (S.movingFor > 0.35f)
            S.crawl = true;
          else if (S.quietFor > 0.5f)
            S.crawl = false;
        } else {
          S.crawl = false;
          S.movingFor = S.quietFor = 0.0f;
        }

        S.crawlBlend += std::clamp((S.crawl ? 1.0f : 0.0f) - S.crawlBlend, -dt / (settled ? 0.45f : 0.12f), 4.0f * dt);

        if (S.crawlBlend < 0.003f && !S.crawl)
          S.crawlBlend = 0.0f;

        {
          float target = S.crawl ? ss((speed - 0.08f) / 0.7f) : 0.0f;
          S.speedFactor += (target - S.speedFactor) * std::clamp(dt / (target > S.speedFactor ? 0.15f : 0.4f), 0.0f, 1.0f);
        }

        if (S.crawlBlend > 0.0f)
          S.distance += speed * k * dt;

        float c = ss(S.crawlBlend);

        // 10/11: standing straight (the game's own legs), each bone's knee front and the foot's right, in its own frame
        if (!low && m_lie <= 0.0f) {
          for (uint32_t li = 0; li < 2; li++) {
            uintptr_t th = m_bones[legs[li][0]], ca = m_bones[legs[li][1]], fo = m_bones[legs[li][2]];
            uintptr_t to = vrFindGameObject(fo, Toes[li], 3);
            VrVector3 hp = position(th), kn = position(ca), an = position(fo);
            VrVector3 axT = unit(kn - hp, zUp * -1.0f), axC = unit(an - kn, zUp * -1.0f);

            if (vrDot(unit(an - hp, axT), zUp) > -0.9f)
              continue;

            auto learn = [&] (uint32_t j, uintptr_t bone, VrVector3 worldWay, VrVector3 axis) {
              VrVector3 wv = perp(worldWay, axis);

              if (vrLength(wv) < 0.5f)
                return;

              wv = unit(wv, worldWay);
              VrVector3 local = vrTranspose(rotation(bone)) * wv;

              if (!std::isfinite(local.x) || !std::isfinite(local.y) || !std::isfinite(local.z))
                return;

              g_legLocal[li][j] = g_legLocalHas[li][j] ? unit(g_legLocal[li][j] + (local - g_legLocal[li][j]) * 0.05f, local) : local;
              g_legLocalHas[li][j] = true;
            };

            learn(0, th, pelvisFwd, axT);
            learn(1, ca, pelvisFwd, axC);

            if (to)
              learn(2, fo, pelvisRight, unit(position(to) - an, H));
          }
        }

        if (low) {
          for (uint32_t li = 0; li < 2; li++) {
            uintptr_t thigh = m_bones[legs[li][0]], calf = m_bones[legs[li][1]], foot = m_bones[legs[li][2]];
            uintptr_t toe = vrFindGameObject(foot, Toes[li], 3);
            LowLeg& PL = S.leg[li];
            float side = li ? 1.0f : -1.0f;
            VrVector3 hip = position(thigh), knee0 = position(calf), ankle0 = position(foot);
            VrVector3 toe0 = toe ? position(toe) : ankle0 + H * footLen;

            // The standing chain: the game's leg now
            VrVector3 standKnee = knee0, standAnkle = ankle0;
            VrVector3 standShin = unit(ankle0 - knee0, zUp * -1.0f);
            VrVector3 standFoot = unit(toe0 - ankle0, H);

            // ---------- lying (§8.4.1-8.4.4, 8.4.6, 9.3, 9.4) ----------
            VrVector3 T = ankle0, PLp = A, FD = standFoot;

            if (lw > 0.0f || w > 0.0f) {
              float aA = (sR * 35.0f + 4.0f) * 0.5f * Deg;
              T = hip - FL * (0.998f * L * std::cos(aA)) + A * (0.6f * L * std::sin(aA))
                + RL * (side * L * (1.0f - sR) * (0.04f + 0.08f * (1.0f - cH)));
              T.z = floorZ + ankleH;
              PLp = unit(A + RL * (side * 0.35f * (1.0f - cH)), VrVector3 { 0.0f, 1.0f, 0.0f });
              VrVector3 D = unit(T - hip, FL * -1.0f);
              VrVector3 Pd = perp(PLp, D);
              Pd = vrLength(Pd) > 1e-4f ? unit(Pd, Lh) : unit(perp(H, D), Lh);
              FD = unit(D * std::sin(45.0f * Deg + beta) + Pd * std::cos(45.0f * Deg + beta), D);
              T.z = std::max(T.z, floorZ + std::max(footDiag * std::max(0.0f, -FD.z), 0.03f * L));
              {
                float c1 = 0.998f * L * std::cos(aA), dz = T.z - hip.z;
                VrVector3 hv = { T.x - hip.x, T.y - hip.y, 0.0f };
                float hl = vrLength(hv);

                if (c1 * c1 - dz * dz > 0.0f && hl > 0.001f && std::sqrt(c1 * c1 - dz * dz) < hl) {
                  float keep = std::sqrt(c1 * c1 - dz * dz) / hl;
                  T.x = hip.x + hv.x * keep;
                  T.y = hip.y + hv.y * keep;
                }
              }

              // §8.4.6 the get-up: sitting up, the knees raised
              if (g > 0.0f) {
                VrVector3 X = hip - Fh * (0.6f * L) + Lh * (side * (halfHip + 0.02f * L));
                T.x += (X.x - T.x) * g;
                T.y += (X.y - T.y) * g;
                T.z += (floorZ + ankleH - T.z) * g;
                PLp = slerpV(PLp, unit(zUp - FL * 0.35f + Lh * (0.12f * side), zUp), g);
                FD  = slerpV(FD, unit(FL * -footLen - zUp * ankleH, FD), g);
              }

              // §9.3 crawling on the back or side
              if (c > 0.0f && cH > 0.35f) {
                float back = (0.74f - 0.14f * S.speedFactor) * L * (1.0f - 0.25f * g);
                float latBase = halfHip + 0.03f * L;
                float reach = std::clamp(k * std::sqrt(0.3f * speed * (L / k)), 0.13f * L, 0.24f * L);
                float latTol = 0.15f * L;
                VrVector3 v = S.velocity;
                float nf = vrDot(v, Fh) / reach, nl = -side * vrDot(v, Lh) / latTol;
                float mag = std::sqrt(nf * nf + nl * nl);
                // 10/11 (user: "slower"): the menu's pace stretches each step
                float dur = std::clamp(2.0f / std::max(0.001f, mag) * 0.33f, 0.14f, 0.45f) / std::max(vrOptionsLieLegSpeed(), 0.25f);

                if (mag > 0.0001f) {
                  nf /= mag;
                  nl /= mag;
                } else {
                  nf = nl = 0.0f;
                }

                // 10/11 (user: "the legs to the side when moving, I want them straighter"): the menu's share of the sideways part
                nl *= vrOptionsLieLegSide();

                // 10/11 (user: after changing Deitado: câmera p/ frente/trás "they bugged again"): that option moves the body
                // under the view, so feet planted on the floor before it were left where the body was: planted again
                {
                  static float lastAhead[2] = { 1e9f, 1e9f };
                  float aheadNow = vrOptionsLieEyeAhead();

                  if (lastAhead[li] != aheadNow) {
                    lastAhead[li] = aheadNow;
                    PL.plantHas = false;
                    PL.swinging = false;
                  }
                }

                if (!PL.plantHas) {
                  PL.plant = hip - Fh * (back + side * 0.4f * nf * reach) + Lh * (side * (latBase + side * 0.4f * nl * latTol));
                  PL.plant.z = floorZ;
                  PL.plantHas = true;
                  PL.swinging = false;
                }

                if (!PL.swinging) {
                  VrVector3 e = PL.plant - hip;
                  float eF = (-vrDot(e, Fh) - back) / reach, eL = (side * vrDot(e, Lh) - latBase) / latTol;
                  float E = eF * eF + eL * eL;
                  bool otherSwinging = S.leg[1 - li].swinging;

                  if ((E > 1.0f && (eL * nl + eF * nf) > 0.0f && !otherSwinging) || E > 1.6f) {
                    float backT = back - 0.85f * nf * reach, latT = latBase - 0.85f * nl * latTol;
                    PL.goal = hip + v * dur - Fh * backT + Lh * (side * latT);
                    PL.goal.z = floorZ;
                    PL.start = PL.plant;
                    PL.swinging = true;
                    PL.elapsed = 0.0f;
                    PL.duration = dur;
                  }
                }

                VrVector3 Pc = PL.plant;

                if (PL.swinging) {
                  PL.elapsed += dt;
                  float uu = std::clamp(PL.elapsed / PL.duration, 0.0f, 1.0f);
                  Pc = PL.start + (PL.goal - PL.start) * ss(uu);
                  Pc.z += std::sin(Pi * uu) * (0.04f * S.speedFactor + 0.015f) * L;

                  if (uu >= 1.0f) {
                    PL.plant = PL.goal;
                    PL.swinging = false;
                  }
                }

                Pc.z += ankleH;
                float wc = ss((cH - 0.35f) / 0.3f) * (0.65f * S.speedFactor + 0.35f) * c;
                T = T + (Pc - T) * wc;
                PLp = slerpV(PLp, unit(zUp - FL * 0.35f + Lh * (0.12f * side), zUp), wc);
                FD  = slerpV(FD, unit(FL * -footLen - zUp * ankleH, FD), wc);
              } else {
                PL.plantHas = false;
                PL.swinging = false;
              }

              // §9.4 knee-walking face down
              if (c > 0.0f && cH < 0.5f && sR < 0.8f) {
                float phi = Pi * S.distance / std::max(0.001f, 0.5f * L) + (li ? Pi : 0.0f);
                float kw = ss((0.5f - cH) / 0.3f) * (0.6f * S.speedFactor + 0.4f) * c * ss(std::max(0.0f, std::sin(phi))) * (1.0f - sR);

                if (kw > 0.0f) {
                  VrVector3 dir = Lh * (side * std::sin(40.0f * Deg)) - Fh * std::cos(40.0f * Deg);
                  VrVector3 K = hip + dir * t;
                  K.z = fz;
                  VrVector3 kneeK = hip + unit(K - hip, dir) * t;
                  VrVector3 ankK = kneeK - Fh * (0.85f * sh) - Lh * (side * 0.15f * sh);
                  ankK.z = floorZ + 0.55f * ankleH;
                  T = T + (ankK - T) * kw;
                  PLp = slerpV(PLp, unit(kneeK - (hip + ankK) * 0.5f, VrVector3 { 0.0f, 1.0f, 0.0f }), kw);
                }
              }
            }

            // The two-bone IK (§3.11.2-d)
            auto twoBone = [&] (VrVector3 target, VrVector3 pole, VrVector3& kneeOut, VrVector3& ankleOut) {
              VrVector3 way = target - hip;
              float d = vrLength(way);
              float maxR = 0.9995f * (t + sh), minR = std::sqrt(std::max(t * t + sh * sh - 2.0f * t * sh * std::cos(22.0f * Deg), 0.0f));
              VrVector3 uu = unit(way, unit(ankle0 - hip, zUp * -1.0f));

              if (d < minR) {
                VrVector3 hint = perp(pole, zUp);
                VrVector3 flat = { way.x, way.y, 0.0f };
                flat = vrLength(flat) > 1e-3f ? unit(flat, hint) : unit(hint, H);
                float need = std::sqrt(std::max(minR * minR - way.z * way.z, 0.0f));
                way = VrVector3 { flat.x * need, flat.y * need, way.z };
                uu = unit(way, uu);
                d = minR;
              }

              d = std::min(d, maxR);
              float cc = std::clamp((d * d + t * t - sh * sh) / (2.0f * t * d), -1.0f, 1.0f);
              VrVector3 ph = unit(perp(pole, uu), unit(perp(H, uu), zUp));
              kneeOut  = hip + uu * (cc * t) + ph * (std::sqrt(1.0f - cc * cc) * t);
              ankleOut = hip + uu * d;
            };

            VrVector3 kneeL = standKnee, ankleL = standAnkle;

            if (lw > 0.0f || w > 0.0f)
              twoBone(T, PLp, kneeL, ankleL);

            // ---------- the kneel chain (§9.2) ----------
            float sel = li ? std::min(1.0f - ss(S.rise), ss(2.0f * (S.kneel - 0.45f))) : ss(S.kneel / 0.45f);
            float kneel = sel * ss(S.weightA);
            VrVector3 kneeK = standKnee, ankleK = standAnkle, shinK = standShin, footK = standFoot;

            if (kneel > 0.0f) {
              float kap = S.heading;
              VrVector3 Hk = { std::sin(kap), std::cos(kap), 0.0f }, Rk = { std::cos(kap), -std::sin(kap), 0.0f };
              float dz = hip.z - fz;

              if (dz >= 0.999f * t) {
                kneeK = hip - zUp * t;
              } else {
                VrVector3 k0 = hip + Hk * std::sqrt(std::max(0.0f, t * t - dz * dz));
                k0.z = fz;
                k0 = k0 + Rk * (side * 0.05f * L);
                VrVector3 flat = unit(VrVector3 { k0.x - hip.x, k0.y - hip.y, 0.0f }, Hk);
                float horiz = std::sqrt(std::max(0.0f, t * t - (hip.z - fz) * (hip.z - fz)));
                VrVector3 kk = { hip.x + flat.x * horiz, hip.y + flat.y * horiz, fz };
                kneeK = hip + unit(kk - hip, VrVector3 { 0.0f, 1.0f, 0.0f }) * t;
              }

              float a2 = std::max(0.0f, kneeK.z - (floorZ + 0.55f * ankleH));
              float b2 = std::sqrt(std::max(0.0f, sh * sh - a2 * a2));
              VrVector3 thighDir = unit(kneeK - hip, zUp * -1.0f);
              auto shinAt = [&] (float phi) {
                float cs = std::cos(side * phi), sn = std::sin(side * phi);
                VrVector3 back = Hk * -1.0f;
                VrVector3 rot = { back.x * cs - back.y * sn, back.x * sn + back.y * cs, 0.0f };
                return unit(rot * b2 - zUp * a2, zUp * -1.0f);
              };

              shinK = shinAt(0.0f);

              if (std::acos(std::clamp(vrDot(thighDir, shinK), -1.0f, 1.0f)) > 158.0f * Deg) {
                float lo = 0.0f, hi = 90.0f * Deg;

                for (uint32_t i = 0; i < 12; i++) {
                  float mid = 0.5f * (lo + hi);
                  (std::acos(std::clamp(vrDot(thighDir, shinAt(mid)), -1.0f, 1.0f)) > 158.0f * Deg ? lo : hi) = mid;
                }

                shinK = shinAt(hi);
              }

              ankleK = kneeK + shinK * sh;
              VrVector3 hf = unit(VrVector3 { shinK.x, shinK.y, 0.0f }, Hk * -1.0f);
              footK = unit(hf * std::cos(20.0f * Deg) - zUp * std::sin(20.0f * Deg), hf);
            }

            // The standing/kneel mix T_sk, the kneel bump
            VrVector3 Tsk = standAnkle + (ankleK - standAnkle) * kneel;
            bool chainBlend = false;

            if (kneel > 0.0f && kneel < 1.0f) {
              VrVector3 d = slerpV(unit(standKnee - hip, zUp * -1.0f), unit(kneeK - hip, zUp * -1.0f), kneel);

              if (hip.z + t * d.z < fz) {
                float zc = std::clamp((fz - hip.z) / t, -1.0f, 1.0f);
                VrVector3 flat = unit(VrVector3 { d.x, d.y, 0.0f }, VrVector3 { std::sin(S.heading), std::cos(S.heading), 0.0f });
                float hz = std::sqrt(std::max(0.0f, 1.0f - zc * zc));
                d = VrVector3 { flat.x * hz, flat.y * hz, zc };
              }

              VrVector3 km = hip + d * t;
              VrVector3 e = slerpV(standShin, shinK, kneel);

              if (km.z + sh * e.z < floorZ + 0.55f * ankleH) {
                float zc = std::clamp((floorZ + 0.55f * ankleH - km.z) / sh, -1.0f, 1.0f);
                VrVector3 flat = unit(VrVector3 { e.x, e.y, 0.0f }, VrVector3 { -std::sin(S.heading), -std::cos(S.heading), 0.0f });
                float hz = std::sqrt(std::max(0.0f, 1.0f - zc * zc));
                e = VrVector3 { flat.x * hz, flat.y * hz, zc };
              }

              Tsk = km + e * sh;
              chainBlend = true;
            }

            float shareK = kneel * (1.0f - lw), shareS = (1.0f - kneel) * (1.0f - lw);
            float bump = 0.0f;

            if (ss(S.weightA) > 0.01f && shareK > 0.0f && shareS > 0.0f)
              bump = std::sin(Pi * std::clamp(shareS / (shareK + shareS), 0.0f, 1.0f)) * 0.12f * L * ss(S.weightA);

            VrVector3 Tf = ankleL * lw + Tsk * (1.0f - lw) + VrVector3 { 0.0f, 0.0f, bump };

            // §8.4.7 step 4: the 30-degree fold
            if (shareS < 0.9999f && (!chainBlend || lw > 0.0f)) {
              float minD = std::sqrt(std::max(t * t + sh * sh - 2.0f * t * sh * std::cos(30.0f * Deg), 0.0f));
              float dz = Tf.z - hip.z;

              if (minD > std::fabs(dz)) {
                float h = 1.05f * std::sqrt(minD * minD - dz * dz);
                VrVector3 hv = { Tf.x - hip.x, Tf.y - hip.y, 0.0f };
                VrVector3 Rg = { H.y, -H.x, 0.0f };

                if (vrLength(hv) < h) {
                  VrVector3 way = hv + Rg * (side * 0.5f * h);
                  way = vrLength(way) > 1e-3f ? unit(way, Rg) : Rg * side;
                  Tf.x = hip.x + way.x * h;
                  Tf.y = hip.y + way.y * h;
                }
              }
            }

            // §8.4.7 step 5: the poles from their own knees, mixed
            auto poleOf = [&] (VrVector3 kn, VrVector3 an, VrVector3 fallback) {
              VrVector3 axis = unit(an - hip, zUp * -1.0f);
              VrVector3 off = perp(kn - (hip + an) * 0.5f, axis);
              return vrLength(off) > 0.01f * L ? unit(off, fallback) : unit(fallback, zUp);
            };
            // (10/11: the straight leg's fallback the belly's front, not the heading that lying runs along the leg)
            VrVector3 Pst = poleOf(standKnee, standAnkle, pelvisFwd);
            VrVector3 Pkn = poleOf(kneeK, ankleK, unit(H - zUp, H));
            VrVector3 Pli = poleOf(kneeL, ankleL, PLp);
            VrVector3 P = slerpV(slerpV(Pst, Pkn, kneel), Pli, lw);

            // §8.4.7 step 6: at most 120 degrees from outward
            {
              VrVector3 uu = unit(Tf - hip, zUp * -1.0f);
              VrVector3 Pp = perp(P, uu), o = perp(pelvisRight * side, uu);

              if (vrLength(Pp) > 1e-3f && vrLength(o) > 1e-3f) {
                Pp = unit(Pp, H);
                o = unit(o, H);

                if (vrDot(Pp, o) < -0.5f) {
                  VrVector3 q = unit(Pp - o * vrDot(Pp, o), Pp);
                  P = q * 0.866f - o * 0.5f;
                }
              }
            }

            // 10/11 (user, prints: crawling back on the back, "the legs open to the sides, the thigh not pulled to my front"; the
            // log: both knees ~35 cm out, the feet in): crawling, the knees bend to the belly's side (up on the back), no splay
            float upShare = (lw > 0.0f && cH > 0.35f) ? c * lw : 0.0f;

            if (upShare > 0.0f)
              P = slerpV(P, A, upShare);

            g_crawlPoleOut[li] = vrDot(unit(perp(P, unit(Tf - hip, zUp * -1.0f)), A), pelvisRight * side);

            // §9.5 the pole at most 360 degrees a second
            if (PL.prevHas && !reset)
              P = toward(PL.prevPole, P, 2.0f * Pi * dts);

            // The final IK, the knee's swivel search (§9.5.1)
            VrVector3 knee, ankle;
            twoBone(Tf, P, knee, ankle);

            auto cost = [&] (const VrVector3& kn) {
              VrVector3 U = pelvisFwd, V = pelvisUp;
              VrVector3 Rr = unit(cross(V, U), pelvisRight);

              if (vrDot(Rr, pelvisRight) < 0.0f)
                Rr = Rr * -1.0f;

              VrVector3 th = unit(kn - hip, zUp * -1.0f);
              float pen = 0.0f;
              float ab = std::asin(std::clamp(side * vrDot(th, Rr), -1.0f, 1.0f));
              pen += ab > 45.0f * Deg ? ab - 45.0f * Deg : ab < -25.0f * Deg ? -25.0f * Deg - ab : 0.0f;
              VrVector3 tp = perp(th, Rr);

              if (vrDot(tp, tp) > 1e-10f) {
                float fl = std::atan2(vrDot(tp, U), -vrDot(tp, V));

                if (fl > 135.0f * Deg)
                  pen += fl - 135.0f * Deg;
                else if (fl < -40.0f * Deg)
                  pen += std::min(-40.0f * Deg - fl, fl + 2.0f * Pi - 135.0f * Deg);
              }

              VrVector3 shinV = ankle - kn;
              VrVector3 pk = perp(shinV, th) * -1.0f;
              VrVector3 ref = perp(U, th);

              if (vrDot(pk, pk) > 0.0001f && vrLength(ref) > 1e-4f) {
                pk = unit(pk, ref);
                ref = unit(ref, pk);
                float tw = std::atan2(vrDot(cross(ref, pk), th), vrDot(ref, pk)) * side;
                pen += tw > 45.0f * Deg ? tw - 45.0f * Deg : tw < -35.0f * Deg ? -35.0f * Deg - tw : 0.0f;
              }

              VrVector3 lat = unit(cross(pelvisFwd, pelvisUp), pelvisRight);

              if (vrDot(lat, pelvisRight) < 0.0f)
                lat = lat * -1.0f;

              float cr = -side * vrDot(lat, kn - hip) - halfHip;
              float rr = 1.0f;
              {
                VrVector3 ax = unit(ankle - hip, zUp);
                VrVector3 cc = hip + ax * vrDot(ax, kn - hip);
                rr = std::max(0.001f, vrLength(kn - cc));
              }

              return pen + 2.0f * std::max(0.0f, cr) / rr + 1.5f * std::max(0.0f, fz - kn.z) / rr;
            };

            {
              VrVector3 ax = unit(ankle - hip, zUp * -1.0f);
              VrVector3 Cc = hip + ax * vrDot(ax, knee - hip);
              float rad = vrLength(knee - Cc);

              if (rad * rad >= 0.0001f) {
                VrVector3 e1 = unit(knee - Cc, P), e2 = cross(ax, e1);
                float best = cost(knee);

                // 10/11: crawling on the back the search not run (it may only open the knee to the side)
                if (best >= 0.0001f && upShare < 0.5f) {
                  VrVector3 bestKnee = knee;

                  for (uint32_t i = 1; i <= 36 && best >= 0.0001f; i++) {
                    for (float sgn : { -1.0f, 1.0f }) {
                      float th = sgn * float(i) * 5.0f * Deg;
                      VrVector3 cand = Cc + (e1 * std::cos(th) + e2 * std::sin(th)) * rad;
                      float cst = cost(cand);

                      if (cst < best - 0.0001f) {
                        best = cst;
                        bestKnee = cand;
                      }
                    }
                  }

                  g_crawlSearchCm[li] = vrLength(bestKnee - knee) * (100.0f / u);
                  knee = bestKnee;
                } else {
                  g_crawlSearchCm[li] = 0.0f;
                }

                // §9.5 the swivel at most 4 m/s along its circle, then the knee lifted to fz
                if (low && PL.prevHas && !reset) {
                  VrVector3 prevOff = perp(PL.prevKnee - Cc, ax), nowOff = perp(knee - Cc, ax);

                  if (vrLength(prevOff) > 1e-3f && vrLength(nowOff) > 1e-3f) {
                    float most = 4.0f * k * dts / rad;
                    VrVector3 lim = toward(unit(prevOff, nowOff), unit(nowOff, prevOff), most);
                    knee = Cc + lim * rad;
                  }
                }

                if (knee.z < fz) {
                  VrVector3 upOnCircle = unit(perp(zUp, ax), e1);
                  VrVector3 lo = unit(knee - Cc, e1), hi = upOnCircle;

                  for (uint32_t i = 0; i < 16; i++) {
                    VrVector3 mid = unit(lo + hi, hi);
                    ((Cc + mid * rad).z < fz ? lo : hi) = mid;
                  }

                  knee = Cc + hi * rad;
                }
              }
            }

            // §8.4.8 the foot: the candidates turned with their shins onto the final shin, mixed, the pitch clamp
            VrVector3 shinF = unit(ankle - knee, zUp * -1.0f);
            auto onShin = [&] (VrVector3 f, VrVector3 fromShin) {
              VrGameRotation turn = vrComputeRotationBetween(unit(fromShin, shinF), shinF);
              return unit(turn * f, f);
            };
            VrVector3 Fst = onShin(standFoot, standShin);
            VrVector3 Fkn = onShin(footK, shinK);
            VrVector3 Fli = onShin(FD, unit(ankleL - kneeL, shinF));
            VrVector3 Ffoot = slerpV(slerpV(Fst, Fkn, kneel), Fli, lw);
            {
              float el = std::asin(std::clamp(vrDot(Ffoot, shinF), -1.0f, 1.0f));
              float want = std::clamp(el, beta - 25.0f * Deg, beta + 50.0f * Deg);

              if (std::fabs(want - el) > 1e-4f) {
                VrVector3 o = perp(Ffoot, shinF);
                o = vrLength(o) > 1e-4f ? unit(o, H) : unit(perp(H, shinF), Lh);
                Ffoot = unit(shinF * std::sin(want) + o * std::cos(want), Ffoot);
              }
            }

            // The low posture's ankle floor, the toe on the floor, the ankle speed limit, the foot at 540 degrees a second
            if (low) {
              float minZ = floorZ + std::max(footDiag * std::max(0.0f, -Ffoot.z), 0.55f * ankleH) + bump
                         + (PL.swinging ? 0.08f * L : 0.0f) + 0.03f * L;

              if (ankle.z < minZ) {
                twoBone(VrVector3 { ankle.x, ankle.y, minZ }, unit(knee - (hip + ankle) * 0.5f, P), knee, ankle);
                shinF = unit(ankle - knee, shinF);
              }

              if (PL.prevHas && !reset) {
                float stepB = PL.swinging ? 3.0f * vrLength(VrVector3 { PL.goal.x - PL.start.x, PL.goal.y - PL.start.y, 0.0f }) / std::max(0.1f, PL.duration) : 0.0f;
                float base = (bump > 0.0f ? 4.0f : 2.5f) * k + 1.2f * vrLength(S.velocity);
                float limit = std::max(base, stepB) * dts;
                VrVector3 moved = ankle - PL.prevAnkle;

                if (vrLength(moved) > limit) {
                  VrVector3 target = PL.prevAnkle + unit(moved, VrVector3 { 0.0f, 1.0f, 0.0f }) * limit;
                  twoBone(target, unit(knee - (hip + ankle) * 0.5f, P), knee, ankle);
                  shinF = unit(ankle - knee, shinF);
                }

                Ffoot = toward(PL.prevFoot, Ffoot, 3.0f * Pi * dts);
              }

              if (floorZ - 0.005f * L > ankle.z + Ffoot.z * footLen) {
                float want = std::clamp((floorZ - ankle.z) / std::max(footLen, 1e-3f), -1.0f, 1.0f);
                VrVector3 flat = unit(VrVector3 { Ffoot.x, Ffoot.y, 0.0f }, H);
                float hz = std::sqrt(std::max(0.0f, 1.0f - want * want));
                Ffoot = VrVector3 { flat.x * hz, flat.y * hz, want };
              }
            }

            PL.prevHas   = low;
            PL.prevPole  = P;
            PL.prevAnkle = ankle;
            PL.prevFoot  = Ffoot;
            PL.prevKnee  = knee;

            if (!low)
              continue;

            // §3.11.3: the bones turned by their whole frames (aim and knee side), the toe with the foot
            VrVector3 pHat = unit(perp(P, unit(ankle - hip, zUp * -1.0f)), H);
            VrVector3 u0 = unit(ankle0 - hip, zUp * -1.0f);
            VrVector3 k0 = perp(knee0 - hip, u0);
            // 10/11 (user: lying, the legs twisted, the feet upside down, the knees pinched; the cause: the leg nearly straight, its
            // knee's front taken from the heading, which lying runs along the leg: the side was taken, the thigh turned a quarter
            // round, the calf and the foot with it): the knee's front now the pelvis's (the belly's), as a real knee's
            VrVector3 kneeFront = perp(pelvisFwd, u0);
            kneeFront = vrLength(kneeFront) > 1e-3f ? unit(kneeFront, pelvisFwd) : unit(perp(A, u0), Lh);
            VrVector3 pole0 = vrLength(k0) > 0.03f * L ? unit(k0, kneeFront) : kneeFront;

            if (vrDot(pole0, kneeFront) < 0.0f && vrLength(k0) < 0.1f * L)
              pole0 = kneeFront;
            // 10/11: where each bone really faces now (learned standing); the old guesses only before that
            VrVector3 thighAim0 = unit(knee0 - hip, u0);
            VrVector3 thighSide0 = g_legLocalHas[li][0] ? perp(rotation(thigh) * g_legLocal[li][0], thighAim0) : perp(pole0, thighAim0);
            turnFrame(thigh, knee0 - hip, thighSide0, knee - hip, perp(pHat, unit(knee - hip, pHat)));
            VrVector3 kneeNow = position(calf), ankleNow = position(foot);
            VrVector3 calfAim0 = unit(ankleNow - kneeNow, pHat);
            VrVector3 calfSide0 = g_legLocalHas[li][1] ? perp(rotation(calf) * g_legLocal[li][1], calfAim0) : perp(pHat, calfAim0);
            turnFrame(calf, ankleNow - kneeNow, calfSide0, ankle - knee, perp(pHat, unit(ankle - knee, pHat)));

            if (g_legLocalHas[li][1]) {
              VrVector3 face = unit(rotation(calf) * g_legLocal[li][1], pHat);
              g_kneeFaceUp[li] = face.z;
              g_kneeFaceBelly[li] = vrDot(face, A);
            }

            if (toe) {
              VrVector3 footAt = position(foot);
              VrVector3 toeWay = position(toe) - footAt;
              // the foot's right: the knee's hinge (the shin and the knee's front), not the pelvis's: the foot not twisted on its shin
              VrVector3 shinNow = unit(ankle - knee, shinF), kneeFace = unit(perp(pHat, shinNow), pHat);
              VrVector3 footRight = unit(cross(shinNow, kneeFace), pelvisRight);

              if (vrDot(footRight, pelvisRight) < -0.5f)
                footRight = footRight * -1.0f;

              VrVector3 footSide0 = g_legLocalHas[li][2] ? perp(rotation(foot) * g_legLocal[li][2], unit(toeWay, Ffoot)) : perp(pelvisRight, unit(toeWay, Ffoot));
              turnFrame(foot, toeWay, footSide0, Ffoot, perp(footRight, Ffoot));
            }
          }
        } else {
          for (LowLeg& lg : S.leg) {
            lg.prevHas = false;
            lg.plantHas = false;
            lg.swinging = false;
          }
        }
      }
    }

    // 10/11 (user, prints lying: the arms stretched from the belt, the feet twisted): while lying, every 2 s, where the
    // body's parts are from the eyes (cm: ahead across, right, up) and which way each foot's toe points
    {
      static float lieDiagWait = 0.0f;
      lieDiagWait -= dt;

      if (m_lie > 0.5f && lieDiagWait <= 0.0f) {
        lieDiagWait = 2.0f;
        VrVector3 f = unit(VrVector3 { look.x, look.y, 0.0f }, forward);
        VrVector3 rgt = { f.y, -f.x, 0.0f };
        auto at = [&] (Bone b) {
          if (!m_bones[b])
            return std::string("-");

          VrVector3 d = (position(m_bones[b]) - eyes) * (100.0f / u);
          return str::format(int(vrDot(d, f)), " ", int(vrDot(d, rgt)), " ", int(d.z));
        };
        auto toeOf = [&] (Bone footBone, const char* toeName) {
          uintptr_t toe = m_bones[footBone] ? vrFindGameObject(m_bones[footBone], toeName, 3) : 0;

          if (!toe)
            return std::string("-");

          VrVector3 d = unit(position(toe) - position(m_bones[footBone]), VrVector3 { 0.0f, 0.0f, 1.0f });
          return str::format(int(vrDot(d, f) * 100.0f), " ", int(vrDot(d, rgt) * 100.0f), " ", int(d.z * 100.0f));
        };
        Logger::info(str::format("VR: Body lying diag (cm from the eyes: ahead right up): head ", at(Head), " neck ", at(Neck),
          " chest ", at(Spine2), " pelvis ", at(Pelvis), " | upper arms L ", at(LeftUpperArm), " R ", at(RightUpperArm),
          " forearms L ", at(LeftForearm), " R ", at(RightForearm), " hands L ", at(LeftHand), " R ", at(RightHand),
          " | knees L ", at(LeftCalf), " R ", at(RightCalf), " feet L ", at(LeftFoot), " R ", at(RightFoot),
          " | toes' way (x100) L ", toeOf(LeftFoot, "Bip01 L Toe0"), " R ", toeOf(RightFoot, "Bip01 R Toe0"),
          " | knees face up (x100) L ", int(g_kneeFaceUp[0] * 100.0f), " R ", int(g_kneeFaceUp[1] * 100.0f),
          " belly-way L ", int(g_kneeFaceBelly[0] * 100.0f), " R ", int(g_kneeFaceBelly[1] * 100.0f),
          " (learned ", g_legLocalHas[0][0] && g_legLocalHas[0][1] ? 1 : 0, g_legLocalHas[0][2] ? 1 : 0, ")",
          " | poles out (x100) L ", int(g_crawlPoleOut[0] * 100.0f), " R ", int(g_crawlPoleOut[1] * 100.0f),
          " search moved (cm) L ", int(g_crawlSearchCm[0]), " R ", int(g_crawlSearchCm[1]),
          " | rolled ", int(m_lieRoll * 57.3f), ", the low postures: kneel ", g_low.weightA, " get-up ", g_low.getUp, " crawl ", g_low.crawlBlend));
      }
    }

    // 29/10 (user, prints: walking the body is right, standing still it is twisted, a leg across the view): the game's
    // standing stances (a gun's) turn the hips and legs aside; the hips squared to the heading too (the legs with
    // them), at most this much (radians), before the chest
    // 03/12 b (user on 28a8: "the skateboard position is still bugged"; its pose line: the knees 20 cm to the right of the pelvis, the feet
    // one ahead of the other along the board = the mod turns the rider sideways at the PELVIS, the root facing forward): with the mod's pose
    // copied the pelvis keeps its turn (this squaring turned it back up to 57 degrees toward the heading)
    if (m_lie < 0.5f && !vrDrivablesCopyPose()) {
      constexpr float HipsSquareMax = 1.0f;
      VrVector3 hips = position(m_bones[RightThigh]) - position(m_bones[LeftThigh]);
      hips.z = 0.0f;

      if (vrLength(hips) > 0.05f * u) {
        // 01/12 (stage 2): squared to the pelvis heading P (the legs'), not the torso's
        float aside = std::clamp(std::atan2(hips.x * legRight.y - hips.y * legRight.x, hips.x * legRight.x + hips.y * legRight.y),
          -HipsSquareMax, HipsSquareMax);
        g_hipsSquared = aside;

        // 12/11 (the legs shaking): the turn starts from the edge of a 2-degree dead zone, not from a step (at the old 1.7 degrees it was
        // all or nothing, the hips jumping back and forth as the game's stance hovered there)
        constexpr float HipsDeadZone = 0.035f;
        float turn = aside - std::clamp(aside, -HipsDeadZone, HipsDeadZone);

        if (turn != 0.0f && std::isfinite(turn)) {
          setWorld(m_bones[Pelvis], headingTurn(-turn) * rotation(m_bones[Pelvis]), nullptr);
          refresh(m_bones[Pelvis]);
        }
      }
    }

    // 27/10 (user: the right arm not out of my shoulder): the chest squared to the heading (the game's aiming stances
    // turn it, the right shoulder some 15 cm behind the left), then the shoulders' middle under the neck's top, so
    // that the first-person arms come out of square shoulders under the head
    VrVector3 line = position(m_bones[RightUpperArm]) - position(m_bones[LeftUpperArm]);
    line.z = 0.0f;
    g_squared = 0.0f;

    if (vrLength(line) > 0.05f * u && m_lie < 0.5f) {
      g_squaredRaw = std::atan2(line.x * right.y - line.y * right.x, line.x * right.x + line.y * right.y);
      g_squared = std::clamp(g_squaredRaw, -ChestSquareMax, ChestSquareMax);
      const Bone chest[2] = { Spine1, Spine2 };

      for (uint32_t i = 0; i < 2; i++) {
        setWorld(m_bones[chest[i]], headingTurn(-g_squared * ChestShares[i]) * rotation(m_bones[chest[i]]), nullptr);
        refresh(m_bones[chest[i]]);
      }
    }

    // 29/10 (user: "the clavicles, the ribs, as we turn for real: turning the head the body should turn a little"):
    // the chest turned towards where the head looks, a share of how far it looks off the body's heading, at most
    // this, through the spine as a real one twists (Spine, Spine1, Spine2), the shoulders with it
    {
      constexpr float TwistShare = 0.35f;
      constexpr float TwistMax   = 0.45f;  // 26 degrees
      constexpr float TwistShares[3] = { 0.2f, 0.35f, 0.45f };
      // (tracked, the heading is the real chest's already)
      // (12/11, the free neck: the chest stays square, the head turns on it)
      // 01/12 (MODWVR 1.2's solved spine is straight, modwvr12-corpo.md §2.3): no twist toward the head with d3d9.vrBodyTurnModwvr
      // 09/12 (andar0912, d3d9.vrBodySpineStraight): on foot, MODWVR's straight spine whatever the turn mode (its solved spine never twists)
      bool spineStraight = vrModwvrSpineStraight() && vrModwvrMoveOnFoot();
      float twist = real || g_freeNeck || m_lie > 0.05f || (g_turnModwvr && g_bt.init) || spineStraight ? 0.0f : std::clamp(std::remainder(headYaw - m_yaw, 6.2831853f) * TwistShare, -TwistMax, TwistMax);
      g_twist = twist;

      if (std::abs(twist) > 0.005f && std::isfinite(twist)) {
        const Bone spine[3] = { Spine, Spine1, Spine2 };

        for (uint32_t i = 0; i < 3; i++) {
          setWorld(m_bones[spine[i]], headingTurn(twist * TwistShares[i]) * rotation(m_bones[spine[i]]), nullptr);
          refresh(m_bones[spine[i]]);
        }
      }
    }

    VrVector3 middle = (position(m_bones[LeftUpperArm]) + position(m_bones[RightUpperArm])) * 0.5f;
    VrVector3 centre = neckTop - forward * (ShouldersBehind * u) - middle;

    // 18/11 (user: "when I turn my head the arms move"; the code: the body's heading is steady, the Corpo atras offset is along it, so with the shoulders tracked what moved them was the cap: the tracked shoulders
    // were pulled to at most 25 cm (12 cm a clavicle) and the rest of the offsets of Corpo atras / Visao acima (up to 32 + 32 cm) was left to the neck rule, which follows the eyes as the head turns): the
    // user's offsets are put on the tracked shoulders themselves, so the shoulders are the tracked ones moved by them, the snap complete and the head not in it. 12 cm of Corpo atras is nothing (its default)
    const float userBack = (m_lie < 0.5f && !seated) ? std::max(0.0f, g_behind - 0.12f) : 0.0f;
    const float userDown = (m_lie < 0.5f && !seated) ? g_viewAbove : 0.0f;
    const VrVector3 userShift = forward * (-userBack * u) + VrVector3 { 0.0f, 0.0f, -userDown * u };

    // 29/10: tracked, the shoulders' middle where the real one is
    if (real)
      centre = (tracked->shoulder[0] + tracked->shoulder[1]) * 0.5f + userShift - middle;

    centre.z = 0.0f;

    if (m_lie > 0.5f)
      centre = VrVector3 { };
    float centreLength = vrLength(centre);

    if (std::isfinite(centreLength) && centreLength > 1e-3f) {
      centre = centre * (std::min(centreLength, (ShouldersMoveMax + (real ? userBack : 0.0f)) * u) / centreLength);
      VrVector3 moved = position(root) + centre;
      setWorld(root, rotation(root), &moved);
      refresh(root);
      shift = shift + centre;
    }

    // 29/10 (user: tracked, "his shoulder a little lower than my real one, almost there"; then "the left shoulder is
    // a mess"; the log: the left shoulder 26 cm under the right one, the game's stance's): each clavicle moved so its
    // shoulder is the player's own (each side on its own), at most this far (m), the arms out of them
    if (real && m_lie < 0.5f) {
      constexpr float ShoulderMoveMax = 0.12f;
      const Bone uppers[2] = { LeftUpperArm, RightUpperArm };
      float raised = 0.0f;

      for (uint32_t i = 0; i < 2; i++) {
        uintptr_t clavicle = read<uintptr_t>(m_bones[uppers[i]], VrGame::ObjectParent);

        if (!clavicle)
          continue;

        // 30/10 (user, a print: the head moved back, the collar's cloth filled the view; the log: the tracked shoulders
        // 9 cm under the eyes): never higher than this under the eyes (a person's are 20 cm or so under them)
        constexpr float ShoulderUnderEyes = 0.18f;
        VrVector3 wanted = tracked->shoulder[i] + userShift;
        wanted.z = std::min(wanted.z, eyes.z - (ShoulderUnderEyes + userDown) * u);
        VrVector3 move = wanted - position(m_bones[uppers[i]]);
        float length = vrLength(move);

        if (!std::isfinite(length) || length < 0.002f * u)
          continue;

        if (length > ShoulderMoveMax * u)
          move = move * (ShoulderMoveMax * u / length);

        VrVector3 moved = position(clavicle) + move;
        setWorld(clavicle, rotation(clavicle), &moved);
        refresh(clavicle);
        raised += 0.5f * move.z;
      }

      g_raised = raised / u;
    } else {
      g_raised = 0.0f;
    }

    // 18/11 (user, the head turn / the arm's joint): every 2 s, the head's yaw against the body's heading, each clavicle (the upper arm's parent) and upper arm in the body-heading frame (forward, right, up cm)
    // from the neck's base, the tracked shoulder in the same frame, and the distance between the first-person model's upper arm and the body's (the arms are reached from the body's shoulders; this is the gap
    // the sleeve shows) with the two bones' scales: the next log shows whether a pure head turn moves them and by whom
    {
      static float armLogWait = 0.0f;
      armLogWait -= dt;

      if (armLogWait <= 0.0f && m_lie < 0.5f) {
        armLogWait = 2.0f;
        const VrVector3 right2 = { std::cos(m_yaw), -std::sin(m_yaw), 0.0f };
        const VrVector3 neckBase = position(m_bones[Neck]);
        auto frame = [&] (const VrVector3& point) {
          VrVector3 d = point - neckBase;
          return str::format(int(vrDot(d, forward) / u * 100.0f), " ", int(vrDot(d, right2) / u * 100.0f), " ", int(d.z / u * 100.0f));
        };
        std::string line;
        const Bone armBones[2] = { LeftUpperArm, RightUpperArm };
        uintptr_t first = 0;
        VrVector3 drawShift;
        {
          uintptr_t player = VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? read<uintptr_t>(VrGame::Player, 0) : 0;
          first = player ? read<uintptr_t>(player, VrGame::PlayerFirstPersonRoot) : 0;
          vrFirstPersonDrawShift(drawShift);
        }

        for (uint32_t i = 0; i < 2; i++) {
          uintptr_t clavicle = read<uintptr_t>(m_bones[armBones[i]], VrGame::ObjectParent);
          uintptr_t fpUpper = first ? vrFindGameObject(first, i ? "Bip01 R UpperArm" : "Bip01 L UpperArm", 40) : 0;
          line += str::format(i ? " | R: " : "L: ", "clavicle ", clavicle ? frame(position(clavicle)) : std::string("-"), ", upper arm ", frame(position(m_bones[armBones[i]])),
            real ? str::format(", tracked ", frame(tracked->shoulder[i])) : std::string(), fpUpper
              ? str::format(", first-person upper arm ", vrLength(position(fpUpper) + drawShift - position(m_bones[armBones[i]])) / u * 100.0f, " cm from the body's (scales ",
                  read<float>(fpUpper, VrGame::ObjectWorldScale), " / ", read<float>(m_bones[armBones[i]], VrGame::ObjectWorldScale), ")")
              : std::string(", no first-person upper arm"));
        }

        Logger::info(str::format("VR: Body: head yaw ", std::remainder(headYaw - m_yaw, 6.2831853f) * 57.29578f, " degrees off the body's heading; cm from the neck's base (forward right up): ", line,
          " | the user's offsets on the shoulders: ", userBack * 100.0f, " back, ", userDown * 100.0f, " down"));
      }
    }

    // 28/10: the shoulders back under the head, the chest leaning forward over the belly
    // (29/10: tracked, the shoulders are where the real ones are)
    if (g_behind > 0.0f && !real && m_lie < 0.5f) {
      VrVector3 shoulders = (position(m_bones[LeftUpperArm]) + position(m_bones[RightUpperArm])) * 0.5f;
      float lever = vrLength(shoulders - position(m_bones[Spine1]));

      if (std::isfinite(lever) && lever > 0.1f * u) {
        float lean = std::min(std::asin(std::min(g_behind * ShouldersReturn * u / lever, 0.95f)), ChestLeanMax);
        const Bone chest[2] = { Spine1, Spine2 };

        for (uint32_t i = 0; i < 2; i++) {
          VrVector3 to = VrVector3 { 0.0f, 0.0f, 1.0f } * std::cos(lean * 0.5f) + forward * std::sin(lean * 0.5f);
          aim(m_bones[chest[i]], { 0.0f, 0.0f, 1.0f }, to);
        }
      }
    }

    // Still and lowered, the knees bend: the feet back where they stood (moved with the body), the knees forward
    // 07/11 (user: "the legs and feet must not go into the ground, on the slopes"): walking too (the knees bend instead
    // of the feet sinking with the body lowered), and each foot moved with the land under it outside (the game's walk
    // puts them at its own height, under the land going up), its step's lift kept
    flat = { shift.x, shift.y, 0.0f };
    g_bodyShiftM = vrLength(flat) / u;

    // 02/12 (d3d9.vrBodyLegBlend): one owner a phase, handed over smoothly: on the ground the feet's IK, in the air the game's jump / fall
    // animation; the IK's weight out over 0.1 s at a takeoff (the feet leave the ground last) and back over 0.1 s at a landing
    if (g_legBlend) {
      float stepW = std::clamp(dt, 0.0f, 0.1f) / 0.1f;
      g_air.ikW = airborne ? std::max(0.0f, g_air.ikW - stepW) : std::min(1.0f, g_air.ikW + stepW);
    } else {
      g_air.ikW = 1.0f;
    }

    // 08/11: on the cabin's floor, whatever the game's animation is doing in the air: each foot under its hip, a step at a time along the way he goes
    if (g_standing && m_lie < 0.5f) {
      constexpr float Stride = 0.28f, Lift = 0.09f, Ankle = 0.09f, HipSide = 0.11f, CycleLength = 1.2f;
      float amount = std::clamp(g_standingSpeed / 1.2f, 0.0f, 1.0f);
      g_standingStep = std::remainder(g_standingStep + 6.2831853f * g_standingSpeed * dt / CycleLength, 6.2831853f);
      VrVector3 hips = position(m_bones[Spine]);

      for (uint32_t i = 0; i < 2; i++) {
        float phase = g_standingStep + (i ? 3.1415927f : 0.0f);
        VrVector3 target = hips + right * ((i ? HipSide : -HipSide) * u);
        target = target + g_standingWay * (std::sin(phase) * Stride * amount * u);
        target.z = g_standingFloor + (Ankle + std::max(0.0f, std::cos(phase)) * Lift * amount) * u;

        if (i)
          reach(m_bones[RightThigh], m_bones[RightCalf], m_bones[RightFoot], target, forward + right * 0.1f);
        else
          reach(m_bones[LeftThigh], m_bones[LeftCalf], m_bones[LeftFoot], target, forward - right * 0.1f);
      }
    } else if (!airborne && !seated && m_lie < 0.5f && !m_raised) {
      float standZ = read<VrVector3>(object, VrGame::RefLocation).z;
      VrVector3 targets[2] = { feet[0] + flat, feet[1] + flat };
      float lands[2] = { };
      float raw[2]   = { };

      for (uint32_t i = 0; i < 2; i++) {
        float ground = 0.0f;

        if (landHeight(targets[i], ground) && std::abs(ground - standZ) < 0.5f * u)
          raw[i] = ground - standZ;
      }

      // 12/11 (user: "looking down at my legs they shake a little, like a duplicated animation"): the land under each foot
      // smoothed (0.1 s), and the IK latched with hysteresis: on over 3 units (drop or land), off under 0.5 units, in
      // between as it was; at one threshold it switched on and off with the head's tilt, the game's knees and the IK's alternating
      {
        const float blend = 1.0f - std::exp(-std::clamp(dt, 0.0f, 0.1f) / 0.1f);

        if (m_landHas && (std::abs(raw[0] - m_land[0]) > 30.0f || std::abs(raw[1] - m_land[1]) > 30.0f))
          m_landHas = false;

        for (uint32_t i = 0; i < 2; i++) {
          m_land[i] = m_landHas ? m_land[i] + (raw[i] - m_land[i]) * blend : raw[i];
          lands[i]  = m_land[i];
          targets[i].z += lands[i];
        }

        m_landHas = true;
      }

      const bool anyLand = std::abs(lands[0]) > 3.0f || std::abs(lands[1]) > 3.0f;
      // 01/12 (d3d9.vrBodyNeckLock): the body raised over where the game stands it (a negative drop) also has the legs reach for the ground
      const bool allCalm = (g_neckLock ? std::abs(m_drop) : m_drop) < 0.5f && std::abs(lands[0]) < 0.5f && std::abs(lands[1]) < 0.5f;
      const bool wasIk = m_legsIk;

      if (m_drop > 3.0f || (g_neckLock && m_drop < -3.0f) || anyLand)
        m_legsIk = true;
      else if (allCalm)
        m_legsIk = false;

      if (m_legsIk != wasIk)
        m_legSwitches++;

      // What the old single threshold (0.5 units, the raw land) would have done, for the log
      {
        bool oldIk = m_drop > 0.5f || std::abs(raw[0]) > 0.5f || std::abs(raw[1]) > 0.5f;

        if (oldIk != m_legsIkOld)
          m_legOldSwitches++;

        m_legsIkOld = oldIk;
      }

      m_legLogT += std::clamp(dt, 0.0f, 0.1f);

      if (m_legLogT >= 5.0f) {
        if (m_legSwitches || m_legOldSwitches)
          Logger::info(str::format("VR: Legs: IK on/off switches ", m_legSwitches, " in 5 s (drop ", m_drop / u * 100.0f, " cm, lands ",
            lands[0] / u * 100.0f, "/", lands[1] / u * 100.0f, " cm, the old single threshold would have made ", m_legOldSwitches, ")"));

        m_legSwitches = m_legOldSwitches = 0;
        m_legLogT = 0.0f;
      }

      static bool hystLogged = false;

      if (!hystLogged) {
        hystLogged = true;
        Logger::info("VR: Legs: standing IK latched with hysteresis (on over 3 units of drop or land, off under 0.5), the land under the feet smoothed 0.1 s");
      }

      // 01/12 (MODWVR 1.2 stage 2): standing, each foot stays where it was put (world) until it steps: his balance step when the foot's yaw is
      // past (35 - 15 x turnW) deg of the pelvis heading (0x1008dd93..0x1008ddcd; turnW = smoothstep((|pelvis rate| - 25 deg/s) / 40 deg/s)) or it
      // is 0.15 x leg from where the body's pose puts it (his 0.15 L; the extra (1 + 1.5 ss1) not ported: unproven); the one further off first,
      // the other waits; 0.3 s (his 0.26..0.36), lift 0.045 x leg (his), our smoothstep path. Walking: the game's walk as before
      bool plantedIk = false;
      float footTurn[2] = { };

      if (legSteps && !walkingNow) {
        constexpr float Deg = 0.017453293f;
        LegState& L = g_legs;
        const float leg = std::max(0.3f * u, vrLength(position(m_bones[LeftCalf]) - position(m_bones[LeftThigh]))
          + vrLength(position(m_bones[LeftFoot]) - position(m_bones[LeftCalf])));
        float turnW = smooth01((std::abs(L.rate) / Deg - 25.0f) / 40.0f);
        float yawThr = (35.0f - 15.0f * turnW) * Deg;
        float posThr = 0.15f * leg;
        float err[2] = { };

        // 02/12 (d3d9.vrBodyLegsStickTurn): the planted feet (and a swing's start) turned with the stick about the feet's middle, so the stick makes no step
        if (g_legStick && std::abs(L.stick) > 1e-6f) {
          VrVector3 middle = (targets[0] + targets[1]) * 0.5f;
          VrGameRotation byStick = headingTurn(L.stick);

          for (uint32_t i = 0; i < 2; i++) {
            if (!L.planted[i])
              continue;

            VrVector3 v = byStick * VrVector3 { L.at[i].x - middle.x, L.at[i].y - middle.y, 0.0f };
            L.at[i] = { middle.x + v.x, middle.y + v.y, L.at[i].z };
            L.yaw[i] = std::remainder(L.yaw[i] + L.stick, 6.2831853f);

            if (L.swing[i]) {
              VrVector3 w = byStick * VrVector3 { L.from[i].x - middle.x, L.from[i].y - middle.y, 0.0f };
              L.from[i] = { middle.x + w.x, middle.y + w.y, L.from[i].z };
              L.fromYaw[i] = std::remainder(L.fromYaw[i] + L.stick, 6.2831853f);
            }
          }

          L.stick = 0.0f;
        }

        for (uint32_t i = 0; i < 2; i++) {
          if (!L.planted[i] || vrLength(VrVector3 { L.at[i].x - targets[i].x, L.at[i].y - targets[i].y, 0.0f }) > 1.5f * leg) {
            L.planted[i] = true;
            L.swing[i] = false;
            L.at[i] = targets[i];
            L.yaw[i] = L.P;
          }

          if (L.swing[i]) {
            L.t[i] += dt / 0.3f;
            float s = smooth01(L.t[i]);
            VrVector3 pos = L.from[i] + (targets[i] - L.from[i]) * s;
            pos.z = L.from[i].z + (targets[i].z - L.from[i].z) * s + 0.045f * leg * 4.0f * s * (1.0f - s);
            float yaw = L.fromYaw[i] + std::remainder(L.P - L.fromYaw[i], 6.2831853f) * s;

            if (L.t[i] >= 1.0f) {
              L.swing[i] = false;
              L.at[i] = targets[i];
              L.yaw[i] = L.P;
            } else {
              targets[i] = pos;
              footTurn[i] = std::remainder(yaw - L.P, 6.2831853f);
              continue;
            }
          }

          float ey = std::abs(std::remainder(L.P - L.yaw[i], 6.2831853f));
          float ep = vrLength(VrVector3 { L.at[i].x - targets[i].x, L.at[i].y - targets[i].y, 0.0f });
          err[i] = std::max(ey / yawThr, ep / posThr);
          VrVector3 kept = L.at[i];
          kept.z = targets[i].z;   // the land under the body now (the knees take the rest)
          targets[i] = kept;
          footTurn[i] = std::remainder(L.yaw[i] - L.P, 6.2831853f);
        }

        if (!L.swing[0] && !L.swing[1]) {
          int32_t f = err[0] >= err[1] ? 0 : 1;

          if (err[f] >= 1.0f) {
            L.swing[f] = true;
            L.t[f] = 0.0f;
            L.from[f] = L.at[f];
            L.fromYaw[f] = L.yaw[f];
            L.steps++;
            static uint32_t stepLogs = 0;

            if (++stepLogs <= 300 || stepLogs % 50 == 0)
              Logger::info(str::format("VR: Legs: step ", f ? "R" : "L", ": yaw error ", std::abs(std::remainder(L.P - L.yaw[f], 6.2831853f)) / Deg, " deg (threshold ",
                yawThr / Deg, ", turnW ", turnW, "), pos error ", vrLength(VrVector3 { L.at[f].x - (f ? feet[1] : feet[0]).x - flat.x, L.at[f].y - (f ? feet[1] : feet[0]).y - flat.y, 0.0f }) / u * 100.0f,
                " cm (threshold ", posThr / u * 100.0f, " cm), swing 0.30 s; pelvis ", L.P / Deg, " deg, torso ", m_yaw / Deg, " deg"));
          }
        }

        plantedIk = true;
      } else if (legSteps) {
        g_legs.planted[0] = g_legs.planted[1] = false;
        g_legs.swing[0] = g_legs.swing[1] = false;
      }

      if (m_legsIk || plantedIk) {
        // 02/12 (vrBodyLegBlend): just landed, from the animation's feet to the ground's over 0.1 s; the ground targets kept for a takeoff's fade
        VrVector3 aimAt[2] = { targets[0], targets[1] };
        const Bone endBones[2] = { LeftFoot, RightFoot };

        for (uint32_t i = 0; i < 2; i++) {
          if (g_legBlend && g_air.ikW < 1.0f) {
            VrVector3 anim = position(m_bones[endBones[i]]);
            aimAt[i] = anim + (targets[i] - anim) * smooth01(g_air.ikW);
          }

          g_air.target[i] = { targets[i].x - rootAt.x, targets[i].y - rootAt.y, targets[i].z };
        }

        g_air.hasTarget = true;

        // 01/12 (stage 2): the knees toward the pelvis heading P (the legs'), the same as m_yaw without it
        reach(m_bones[LeftThigh], m_bones[LeftCalf], m_bones[LeftFoot], aimAt[0], legForward - legRight * 0.1f);
        reach(m_bones[RightThigh], m_bones[RightCalf], m_bones[RightFoot], aimAt[1], legForward + legRight * 0.1f);

        // a planted foot keeps its own heading
        const Bone footBones[2] = { LeftFoot, RightFoot };

        for (uint32_t i = 0; i < 2 && plantedIk; i++) {
          if (std::abs(footTurn[i]) > 0.002f && std::isfinite(footTurn[i])) {
            setWorld(m_bones[footBones[i]], headingTurn(footTurn[i]) * rotation(m_bones[footBones[i]]), nullptr);
            refresh(m_bones[footBones[i]]);
          }
        }
      } else {
        g_air.hasTarget = false;
      }

      // 01/12 (stage 2 proof): the drawn chest (the upper arms' line) and hips (the thighs' line) against the head, the torso m_yaw and the pelvis P:
      // once a second while the head turns (> 10 deg/s), else every 5 s
      if (legSteps) {
        constexpr float Deg = 0.017453293f;
        LegState& L = g_legs;
        float headRate = dt > 1e-4f ? std::abs(std::remainder(headYaw - L.prevHead, 6.2831853f)) / dt : 0.0f;
        L.prevHead = headYaw;
        L.proofT += dt;

        if (L.proofT >= (headRate > 10.0f * Deg ? 1.0f : 5.0f)) {
          L.proofT = 0.0f;
          VrVector3 chestLine = position(m_bones[RightUpperArm]) - position(m_bones[LeftUpperArm]);
          VrVector3 hipLine   = position(m_bones[RightThigh]) - position(m_bones[LeftThigh]);
          float chestYaw = std::atan2(-chestLine.y, chestLine.x);
          float hipYaw   = std::atan2(-hipLine.y, hipLine.x);
          static uint32_t proofLogs = 0;

          if (++proofLogs <= 600 || proofLogs % 50 == 0)
            Logger::info(str::format("VR: Legs: head ", headYaw / Deg, " deg (turning ", headRate / Deg, " deg/s), chest drawn ", chestYaw / Deg, " deg (off the head ",
              std::remainder(headYaw - chestYaw, 6.2831853f) / Deg, "), torso ", m_yaw / Deg, ", pelvis ", L.P / Deg, " (hips drawn ", hipYaw / Deg, ", chest - pelvis ",
              std::remainder(chestYaw - hipYaw, 6.2831853f) / Deg, " deg), feet ", L.planted[0] ? (L.swing[0] ? "L stepping" : "L planted") : "L free", " / ",
              L.planted[1] ? (L.swing[1] ? "R stepping" : "R planted") : "R free", ", steps so far ", L.steps, walkingNow ? ", walking" : ", standing",
              "; the game's heading ", rootYaw / Deg, " deg (legs drawn ", legYaw / Deg, ", off it ", std::remainder(legYaw - rootYaw, 6.2831853f) / Deg,
              " deg), speed ", speed, " m/s"));
        }
      }

      static uint32_t landLogs = 0;

      if ((std::abs(lands[0]) > 3.0f || std::abs(lands[1]) > 3.0f) && landLogs < 10) {
        landLogs++;
        Logger::info(str::format("VR: Body: the feet on the land, left ", lands[0] / u * 100.0f, " cm, right ",
          lands[1] / u * 100.0f, " cm from where the game stands (the body ", m_drop / u * 100.0f, " cm down)"));
      }
    } else if (g_legBlend && airborne && !seated && m_lie < 0.5f && !m_raised && g_air.hasTarget && g_air.ikW > 0.0f) {
      // 02/12 (vrBodyLegBlend): just off the ground: the feet leave the ground's targets (carried with the root across) over 0.1 s for the animation's
      const Bone endBones[2] = { LeftFoot, RightFoot };
      VrVector3 aimAt[2];

      for (uint32_t i = 0; i < 2; i++) {
        VrVector3 anim = position(m_bones[endBones[i]]);
        VrVector3 ground = { rootAt.x + g_air.target[i].x, rootAt.y + g_air.target[i].y, g_air.target[i].z };
        aimAt[i] = anim + (ground - anim) * smooth01(g_air.ikW);
      }

      reach(m_bones[LeftThigh], m_bones[LeftCalf], m_bones[LeftFoot], aimAt[0], legForward - legRight * 0.1f);
      reach(m_bones[RightThigh], m_bones[RightCalf], m_bones[RightFoot], aimAt[1], legForward + legRight * 0.1f);
    }

    } else {
      m_headInBody = vrTranspose(frameOf(forward, VrVector3 { 0.0f, 0.0f, 1.0f })) * rotation(m_bones[Head]);
    }

    // The arms reach the controllers, the body's hands shrunk into the layer's own; one not tracked hangs as the
    // game has it, its hand shrunk too
    const Bone uppers[2] = { LeftUpperArm, RightUpperArm }, forearms[2] = { LeftForearm, RightForearm }, wrists[2] = { LeftHand, RightHand };
    float gaps[2] = { };

    // 26/10: the shoulders, where the first-person arms come out
    for (uint32_t i = 0; i < 2; i++)
      g_shoulders[i] = position(m_bones[uppers[i]]);

    g_hasShoulders = finite(g_shoulders[0]) && finite(g_shoulders[1]);
    // 04/12 d: in our chase view of a New Vegas Drivables ride the mod's rider keeps its own arms (d3d9.vrDrivablesThirdModPose)
    // 04/12 e: and in our first person on a standing ride with the mod's whole rider (d3d9.vrDrivablesSkateModArms)
    // 04/12 f: and on a bike in our first person while no weapon is in the hand (its hands on the handlebar); a weapon out: the usual arms
    // below (ours drawn by the layer, the right one with the weapon, the left one on its grip; d3d9.vrDrivablesBikeModRider)
    const bool drvModArms = g_hasPilotSeat && vrDrivablesCopyPose() && (vrDrivablesModPoseView() || vrDrivablesModArmsFirstPerson());

    // 04/12 g (the 1919 log: the mod's rider moved 20 cm off its place each frame, its hands with it, the grips staying on the bike): on a bike
    // in our first person with no weapon out, the mod's own arms are reached back onto the ride's grips (BicycleGripL / R), the hands keeping
    // the turn the mod gave them; past the arm's length the shoulder goes toward the grip first, then the arm stretches. Every 5 s the hands'
    // distance from the grips before and after (d3d9.vrDrivablesBikeModRider)
    {
      const bool bikeArms = drvModArms && g_hasPilotSeat && vrDrivablesBikeModRider() && !vrDrivablesBikeGunArm();
      float handBefore[2] = { -1.0f, -1.0f }, handAfter[2] = { -1.0f, -1.0f };
      // 05/12: per hand: the lean's turn of the hand (deg), the wrist off the mod's own wrist (hand vs forearm, deg), the arm's need over
      // its length (grip distance / length, after the shoulder's move), the shoulder moved (cm), the elbow's angle after (deg)
      float leanTurn[2] = { -1.0f, -1.0f }, wristOff[2] = { -1.0f, -1.0f }, armNeed[2] = { -1.0f, -1.0f }, shoulderMoved[2] = { 0.0f, 0.0f },
            elbowNow[2] = { -1.0f, -1.0f };

      for (uint32_t i = 0; i < 2 && bikeArms; i++) {
        VrVector3 grip;

        if (!vrDrivablesGripAt(i, grip) || !m_bones[uppers[i]] || !m_bones[forearms[i]] || !m_bones[wrists[i]])
          continue;

        VrGameRotation handTurn = rotation(m_bones[wrists[i]]);
        handBefore[i] = vrLength(position(m_bones[wrists[i]]) - grip) / u * 100.0f;

        // 05/12 (user after 74c5: "on the MOTORCYCLE the HAND is positioned wrong"; the 051757 log L14538 / L14604: the spine leaned 26 cm
        // (11-18 frames at its 40 cm limit) to bring the mod's head back under our eyes, the mod's hands then 27 cm from the grips (L14539 /
        // L14605)): the lean above (aim of the Spine) turned the whole upper body, the arms and the hands' WORLD turn with it by its tilt, while
        // the grips stay with the bike; that leaned turn was then put back on the grip. The hand now takes the turn the MOD gave it on the grip
        // before the lean (d3d9.vrDrivablesBikeHandFromBike); how much the lean had turned it said in the 5 s 'bike hands' line
        if (g_bikePreHave) {
          leanTurn[i] = rotAngleDeg(g_bikeHandPre[i], handTurn);

          if (vrDrivablesBikeHandFromBike())
            handTurn = g_bikeHandPre[i];
        }

        // a grip far away (a bad node, the rider thrown off) is left alone
        if (handBefore[i] > 120.0f)
          continue;

        VrVector3 outward = right * (i ? 1.0f : -1.0f);
        VrVector3 pole    = VrVector3 { 0.0f, 0.0f, -1.0f } + outward * ElbowOut - forward * ElbowBack;
        VrVector3 shoulder = position(m_bones[uppers[i]]);
        float length = vrLength(position(m_bones[forearms[i]]) - shoulder) + vrLength(position(m_bones[wrists[i]]) - position(m_bones[forearms[i]]));
        float distance = vrLength(grip - shoulder);

        if (distance > length) {
          VrVector3 moved = shoulder + unit(grip - shoulder, forward) * std::min(distance - length, ShoulderReach * u);
          setWorld(m_bones[uppers[i]], rotation(m_bones[uppers[i]]), &moved);
          refresh(m_bones[uppers[i]]);
          shoulderMoved[i] = vrLength(moved - shoulder) / u * 100.0f;
          shoulder = moved;
          distance = vrLength(grip - shoulder);
        }

        armNeed[i] = length > 1e-3f ? distance / length : -1.0f;

        if (distance > length * 0.97f)
          stretch(m_bones[uppers[i]], m_bones[forearms[i]], m_bones[wrists[i]], std::min(distance / (length * 0.97f), ArmStretch));

        reach(m_bones[uppers[i]], m_bones[forearms[i]], m_bones[wrists[i]], grip, pole);
        setWorld(m_bones[wrists[i]], handTurn, nullptr);
        refresh(m_bones[wrists[i]]);
        handAfter[i] = vrLength(position(m_bones[wrists[i]]) - grip) / u * 100.0f;

        {
          VrVector3 sN = position(m_bones[uppers[i]]), eN = position(m_bones[forearms[i]]), wN = position(m_bones[wrists[i]]);
          elbowNow[i] = vecAngleDeg(sN - eN, wN - eN);

          if (g_bikePreHave)
            wristOff[i] = rotAngleDeg(vrTranspose(g_bikeForePre[i]) * g_bikeHandPre[i], vrTranspose(rotation(m_bones[forearms[i]])) * rotation(m_bones[wrists[i]]));
        }
      }

      if (g_hasPilotSeat && vrDrivablesBikeModRider()) {
        vrDrivablesBikeArmsNote(g_bikeLeanCm, g_bikeHeadGapCm, handBefore, handAfter);
        {
          const float noPre[2] = { -1.0f, -1.0f };
          vrDrivablesBikeHandsNote(g_bikeTiltDeg, leanTurn, wristOff, armNeed, g_bikePreHave ? g_bikeElbowPre : noPre, elbowNow,
            g_bikePreHave ? g_bikePreGrip : noPre);
        }

        // 05/12: the hands over 5 s (the lean's turn of the hand, the wrist off the mod's, the arm's need, the elbows)
        {
          struct HandStats {
            uint32_t n[2] = { }, stretched[2] = { }, shoulder[2] = { };
            float lean[2] = { }, leanMax[2] = { }, wrist[2] = { }, wristMax[2] = { }, need[2] = { }, needMax[2] = { }, elbowPre[2] = { }, elbowNow[2] = { },
                  elbowNowMax[2] = { }, preGrip[2] = { }, tilt = 0.0f, tiltMax = 0.0f;
            uint32_t tiltN = 0;
          };
          static HandStats hs;
          static float hsClock = 0.0f, hsSaidAt = 0.0f;
          hsClock += std::clamp(dt, 0.0f, 0.1f);

          if (bikeArms && g_bikeTiltDeg >= 0.0f) {
            hs.tilt += g_bikeTiltDeg;  hs.tiltMax = std::max(hs.tiltMax, g_bikeTiltDeg);  hs.tiltN++;
          }

          for (uint32_t i = 0; i < 2 && bikeArms; i++) {
            if (handAfter[i] < 0.0f || leanTurn[i] < 0.0f)
              continue;

            hs.n[i]++;
            hs.lean[i] += leanTurn[i];        hs.leanMax[i] = std::max(hs.leanMax[i], leanTurn[i]);
            hs.wrist[i] += std::max(wristOff[i], 0.0f);  hs.wristMax[i] = std::max(hs.wristMax[i], wristOff[i]);
            hs.need[i] += armNeed[i];         hs.needMax[i] = std::max(hs.needMax[i], armNeed[i]);
            hs.stretched[i] += armNeed[i] > 0.97f ? 1 : 0;
            hs.shoulder[i] += shoulderMoved[i] > 0.0f ? 1 : 0;
            hs.elbowPre[i] += std::max(g_bikeElbowPre[i], 0.0f);
            hs.elbowNow[i] += std::max(elbowNow[i], 0.0f);  hs.elbowNowMax[i] = std::max(hs.elbowNowMax[i], elbowNow[i]);
            hs.preGrip[i] += std::max(g_bikePreGrip[i], 0.0f);
          }

          if (hsClock - hsSaidAt >= 5.0f) {
            hsSaidAt = hsClock;

            if (hs.n[0] || hs.n[1]) {
              auto m = [&] (float s, uint32_t i) { return hs.n[i] ? s / float(hs.n[i]) : -1.0f; };
              auto side = [&] (uint32_t i) {
                return str::format(i ? "R" : "L", " (", hs.n[i], " frames): the mod's hand from its grip BEFORE the lean ", m(hs.preGrip[i], i),
                  " cm; the lean turned the hand ", m(hs.lean[i], i), " deg (max ", hs.leanMax[i], "); the wrist then off the mod's own wrist ", m(hs.wrist[i], i),
                  " deg (max ", hs.wristMax[i], "); the arm's need ", m(hs.need[i], i), " x its length (max ", hs.needMax[i], "; stretched in ", hs.stretched[i],
                  ", the shoulder moved in ", hs.shoulder[i], "); the elbow the mod's ", m(hs.elbowPre[i], i), " deg -> ours ", m(hs.elbowNow[i], i), " (max ",
                  hs.elbowNowMax[i], ", 180 = straight)");
              };
              Logger::info(str::format("VR: Drivables bike hands over 5 s: the spine's lean tilt mean ", hs.tiltN ? hs.tilt / float(hs.tiltN) : -1.0f, " deg (max ", hs.tiltMax,
                "); the hand on the grip with ", vrDrivablesBikeHandFromBike() ? "the MOD's turn there (before the lean)" : "the leaned turn (the old way)",
                " (d3d9.vrDrivablesBikeHandFromBike) | ", side(0), " | ", side(1)));
            }

            hs = HandStats();
          }
        }
        static float armsClock = 0.0f, armsSaidAt = 0.0f, sumBefore[2] = { }, sumAfter[2] = { }, maxBefore[2] = { }, maxAfter[2] = { };
        static uint32_t armsFrames = 0, armsMissed[2] = { };
        armsClock += std::clamp(dt, 0.0f, 0.1f);

        if (bikeArms) {
          armsFrames++;

          for (uint32_t i = 0; i < 2; i++) {
            if (handAfter[i] < 0.0f) {
              armsMissed[i]++;
              continue;
            }

            sumBefore[i] += handBefore[i];  maxBefore[i] = std::max(maxBefore[i], handBefore[i]);
            sumAfter[i] += handAfter[i];    maxAfter[i] = std::max(maxAfter[i], handAfter[i]);
          }
        }

        if (armsClock - armsSaidAt >= 5.0f) {
          armsSaidAt = armsClock;
          auto mean = [&] (float s, uint32_t i) { uint32_t n = armsFrames - armsMissed[i]; return n ? s / float(n) : -1.0f; };
          Logger::info(bikeArms || armsFrames
            ? str::format("VR: Drivables bike arms over 5 s (", armsFrames, " frames with the mod's arms): its hands from the grips before our reach L mean ",
                mean(sumBefore[0], 0), " max ", maxBefore[0], " R mean ", mean(sumBefore[1], 1), " max ", maxBefore[1], " cm -> after L mean ", mean(sumAfter[0], 0),
                " max ", maxAfter[0], " R mean ", mean(sumAfter[1], 1), " max ", maxAfter[1], " cm; not reached (no grip / over 120 cm) L ", armsMissed[0], " R ", armsMissed[1],
                " frames (d3d9.vrDrivablesBikeModRider)")
            : std::string("VR: Drivables bike arms over 5 s: a weapon out all along: our first-person arms, the left hand on its grip (d3d9.vrDrivablesBikeModRider)"));
          armsFrames = 0;

          for (uint32_t i = 0; i < 2; i++)
            sumBefore[i] = sumAfter[i] = maxBefore[i] = maxAfter[i] = 0.0f, armsMissed[i] = 0;
        }
      }

      g_bikeLeanCm = g_bikeHeadGapCm = -1.0f;
      g_bikePreHave = false;
      g_bikeTiltDeg = -1.0f;
    }

    for (uint32_t i = 0; i < 2 && !drvModArms; i++) {
      // The layer draws this forearm itself (the left one, with the Pip-Boy): the upper arm reaches its elbow, the
      // body's forearm and hand shrunk away
      if (hands.has[i] && hands.toElbow[i]) {
        VrVector3 shoulder = position(m_bones[uppers[i]]);
        aim(m_bones[uppers[i]], position(m_bones[forearms[i]]) - shoulder, hands.elbow[i] - shoulder);

        // Stretched (or shortened) to it along the bone (the upper arm's skin from the shoulder to the elbow); 28/10
        // (user: a long tube with the Pip-Boy): 4 % at most, past it the shoulder towards the elbow (18 cm at most)
        float upperLength = vrLength(position(m_bones[forearms[i]]) - shoulder);
        float wanted      = vrLength(hands.elbow[i] - shoulder);

        if (upperLength > 1.0f && wanted > upperLength * 1.04f) {
          VrVector3 moved = shoulder + unit(hands.elbow[i] - shoulder, forward)
            * std::min(wanted - upperLength * 1.04f, 0.18f * u);
          setWorld(m_bones[uppers[i]], rotation(m_bones[uppers[i]]), &moved);
          refresh(m_bones[uppers[i]]);
          shoulder = moved;
          aim(m_bones[uppers[i]], position(m_bones[forearms[i]]) - shoulder, hands.elbow[i] - shoulder);
          upperLength = vrLength(position(m_bones[forearms[i]]) - shoulder);
          wanted      = vrLength(hands.elbow[i] - shoulder);
        }

        if (upperLength > 1.0f)
          lengthen(m_bones[forearms[i]], std::clamp(wanted / upperLength, 0.3f, 1.04f));

        gaps[i] = vrLength(position(m_bones[forearms[i]]) - hands.elbow[i]) / u;
        write(m_bones[forearms[i]], VrGame::ObjectLocalScale, Hidden);
        refresh(m_bones[forearms[i]]);
        continue;
      }

      if (hands.has[i]) {
        VrVector3 outward = right * (i ? 1.0f : -1.0f);
        VrVector3 pole    = VrVector3 { 0.0f, 0.0f, -1.0f } + outward * ElbowOut - forward * ElbowBack;
        VrVector3 shoulder = position(m_bones[uppers[i]]);
        float length = vrLength(position(m_bones[forearms[i]]) - shoulder) + vrLength(position(m_bones[wrists[i]]) - position(m_bones[forearms[i]]));
        float distance = vrLength(hands.position[i] - shoulder);

        // Past the arm's length the shoulder goes towards the hand first
        if (distance > length) {
          VrVector3 moved = shoulder + unit(hands.position[i] - shoulder, forward) * std::min(distance - length, ShoulderReach * u);
          setWorld(m_bones[uppers[i]], rotation(m_bones[uppers[i]]), &moved);
          refresh(m_bones[uppers[i]]);
          shoulder = moved;
          distance = vrLength(hands.position[i] - shoulder);
        }

        // Then it stretches exactly to the hand: the forearm and the hand moved out along their bones (the skin between
        // them stretches), so that the hand ends where it must, at the end of its own arm
        if (distance > length * 0.97f)
          stretch(m_bones[uppers[i]], m_bones[forearms[i]], m_bones[wrists[i]], std::min(distance / (length * 0.97f), ArmStretch));

        reach(m_bones[uppers[i]], m_bones[forearms[i]], m_bones[wrists[i]], hands.position[i], pole);
        gaps[i] = vrLength(position(m_bones[wrists[i]]) - hands.position[i]) / u;

        // 26/10: the body's own hand stays at the end of its arm, only turned as the layer turns its hand; a hand not
        // shown is put on the target itself (shrunk into the layer's)
        if (hands.shown[i]) {
          if (hands.turned[i]) {
            setWorld(m_bones[wrists[i]], hands.rotation[i], nullptr);
            refresh(m_bones[wrists[i]]);
          }
        } else if (finite(hands.position[i])) {
          VrVector3 at = hands.position[i];
          setWorld(m_bones[wrists[i]], hands.turned[i] ? hands.rotation[i] : rotation(m_bones[wrists[i]]), &at);
          refresh(m_bones[wrists[i]]);
        }

        if (hands.shown[i]) {
          g_ownRightHand = true;

          continue;
        }
      }

      // 26/10: no hand to reach (the first-person arms reach the hands): the body's whole arm shrunk away
      if (!hands.has[i]) {
        write(m_bones[uppers[i]], VrGame::ObjectLocalScale, Hidden);
        refresh(m_bones[uppers[i]]);
        continue;
      }

      write(m_bones[wrists[i]], VrGame::ObjectLocalScale, Hidden);
      refresh(m_bones[wrists[i]]);
    }

    // The neck's top and the head shrunk away (the collar round them too), as Quake VR's avatar: Neck1, under which
    // only the head is (the clavicles hang from Neck)
    write(m_bones[Neck], VrGame::ObjectLocalScale, g_showHead ? 1.0f : Hidden);

    // 02/12 e (user on New Vegas Drivables: "in ALL of them in third person my HEAD disappears"): its own first person shrinks the rider's
    // head bone (its RiderFirstPerson, the game kept in first person by us); seen from outside, in its rides, the head put back to its
    // size (d3d9.vrDrivablesShowHead; the bone saved before, restored after the eyes)
    if (g_showHead && m_bones[Head] && vrDrivablesShowHeadFix()) {
      float headScale = read<float>(m_bones[Head], VrGame::ObjectLocalScale);
      static uint32_t saidHead = 0;

      if (headScale < 0.5f) {
        write(m_bones[Head], VrGame::ObjectLocalScale, 1.0f);

        if (saidHead++ < 3)
          Logger::info(str::format("VR: Drivables head: the rider's head bone was at scale ", headScale, " (the mod's own first person): put back to 1 in our chase view"));
      }
    }

    // 29/10 (user, a print: looking down, a brown stump before the eyes; "the head should be adjusted a bit"): the
    // shrunk neck sunk into the chest (most of the way to Spine2), the collar drawn in with it out of sight
    {
      VrVector3 neckAt  = position(m_bones[Neck]);
      VrVector3 chestAt = position(m_bones[Spine2]);
      // 02/11 (user, print: looking down, a collar's cloth in spikes before the eyes): sunk down to the chest's bone,
      // the cloth drawn to it inside the body
      // 05/11 (user, a print: nothing worn, a hole in the chest with the shorts seen through it): the bare body's own
      // skin there is pulled apart by that; without a collar to hide it stays where it is, the neck closes on itself
      VrVector3 sunk    = wearsNothing(root) || g_showHead ? neckAt : chestAt + (neckAt - chestAt) * 0.0f;

      if (finite(sunk))
        setWorld(m_bones[Neck], rotation(m_bones[Neck]), &sunk);
    }

    refresh(m_bones[Neck]);

    // 02/11 (user: a hat worn, a piece of it seen at the top of the view): the head bone (the hat skinned to it) at
    // the real head: under and behind the eyes as a head's bone is, turned as the headset, at the body's size (the
    // shrunk neck undone for it); the face, the hair and the rest worn on the head stay hidden
    // 02/11 (user, print: the head's parts shown, teeth, hair, at the eyes: "the head must not show"): off, the head
    // shrunk with the neck again (the parts worn on it not all named, only the shrink hides them all)
    // 02/11 (user, a print: the hat's brim seen at the top): again, only with a hat worn, the head's own meshes hidden
    // by what they are skinned to (resolve)
    bool ShowHat = m_hat != 0;

    if (m_hasHeadInBody && m_bones[Head] && finite(eyes) && vrLength(look) > 1e-3f) {
      g_selfieLook      = unit(look, forward);
      g_selfieHead      = frameOf(g_selfieLook, unit(up, VrVector3 { 0.0f, 0.0f, 1.0f })) * m_headInBody;
      g_selfieHeadKnown = true;
    }

    if (ShowHat && m_hasHeadInBody && m_bones[Head] && finite(eyes) && vrLength(look) > 1e-3f) {
      VrVector3 ahead = unit(look, forward), upWay = unit(up, VrVector3 { 0.0f, 0.0f, 1.0f });
      VrGameRotation headTurn = frameOf(ahead, upWay) * m_headInBody;
      VrVector3 headAt = eyes - ahead * (0.04f * u) - upWay * (0.09f * u);
      float neckScale = read<float>(m_bones[Neck], VrGame::ObjectWorldScale);
      float bodyScale = read<float>(m_bones[Spine2], VrGame::ObjectWorldScale);

      if (neckScale > 1e-6f && bodyScale > 1e-6f && finite(headAt)) {
        write(m_bones[Head], VrGame::ObjectLocalScale, bodyScale / neckScale);
        setWorld(m_bones[Head], headTurn, &headAt);
        refresh(m_bones[Head]);

        if (!m_loggedHat) {
          m_loggedHat = true;
          Logger::info("VR: Body: the head bone at the real head (a hat worn shows at the top of the view), the face hidden");
        }
      }
    }

    m_logWait -= dt;

    if (m_logWait <= 0.0f) {
      m_logWait = 5.0f;
      Logger::info(str::format("VR: Body: its head before moving ", int((m_lastNativeHead.x - feetAt.x) * 100.0f / u), " ",
        int((m_lastNativeHead.y - feetAt.y) * 100.0f / u), " ", int((m_lastNativeHead.z - feetAt.z) * 100.0f / u),
        " cm (world x y z from the feet), the root at ", int((rootAt.x - feetAt.x) * 100.0f / u), " ", int((rootAt.y - feetAt.y) * 100.0f / u),
        " ", int((rootAt.z - feetAt.z) * 100.0f / u), ", the eyes at ", int((eyes.x - feetAt.x) * 100.0f / u), " ",
        int((eyes.y - feetAt.y) * 100.0f / u), " ", int((eyes.z - feetAt.z) * 100.0f / u)));
      Logger::info(str::format("VR: Body: heading ", m_yaw * 57.29578f, " (head ", headYaw * 57.29578f, "), moved ",
        vrLength(flat) / u, " m under the head, ", m_drop / u, " m down, bent ", tilt * 57.29578f, " degrees, ",
        speed, " m/s", airborne ? " (airborne)" : "", ", hands ",
        hands.has[0] ? str::format(gaps[0], " m") : std::string("-"), " / ",
        hands.has[1] ? str::format(gaps[1], " m") : std::string("-"), " from the arms"));

      // 27/10: its height and its shoulders from the eyes (cm: forward, right, up along its heading)
      auto fromEyes = [&] (const VrVector3& at) {
        VrVector3 v = (at - eyes) * (100.0f / u);
        return str::format(int(vrDot(v, forward)), " ", int(vrDot(v, right)), " ", int(v.z));
      };

      Logger::info(str::format("VR: Body: the hips squared by ", int(g_hipsSquared * 57.29578f), " degrees, the chest by ", int(g_squared * 57.29578f), " degrees (",
        int(g_squaredRaw * 57.29578f), " before the clamp), turned ",
        int(g_twist * 57.29578f), " degrees towards the head, the shoulders raised ", int(g_raised * 100.0f), " cm, scaled ", m_scale, " (the eyes standing ", m_tallEyes, " m, its head ",
        m_tallHead, " m), its shoulders from the eyes L ", fromEyes(g_shoulders[0]), " R ", fromEyes(g_shoulders[1]), " cm"));
    }
  }

  namespace {

    // 09/11 (user, co-op: "each one seeing the other's hand moving"): the other players' characters posed for our eyes
    // 10/11: after the arms and the head, his body's bones in VrBodyShared's order (its root apart)
    constexpr uint32_t RemoteBoneCount = 19;
    constexpr uint32_t RemoteBodyFirst = 7;
    constexpr const char* RemoteBoneNames[RemoteBoneCount] = {
      "Bip01 L UpperArm", "Bip01 R UpperArm", "Bip01 L Forearm", "Bip01 R Forearm", "Bip01 L Hand", "Bip01 R Hand", "Bip01 Head",
      "Bip01 Pelvis", "Bip01 Spine", "Bip01 Spine1", "Bip01 Spine2", "Bip01 L Clavicle", "Bip01 R Clavicle",
      "Bip01 L Thigh", "Bip01 L Calf", "Bip01 L Foot", "Bip01 R Thigh", "Bip01 R Calf", "Bip01 R Foot",
    };
    // His arm stretched at most this much (his character stands where the mod puts it, not exactly under his headset)
    constexpr float RemoteStretch  = 1.3f;
    // 11/11: his Pip-Boy open, the shoulder slides towards the hand until the arm reaches this share of its length, at most this far (m)
    constexpr float RemotePipBoyReach   = 0.85f;
    constexpr float RemoteShoulderSlide = 0.15f;
    // His head turned at most this far round from his character's heading, and up or down (radians)
    constexpr float RemoteYawMax   = 1.4f;
    constexpr float RemotePitchMax = 1.1f;
    constexpr uintptr_t RemoteRefAngleZ = 0x2C;

    struct RemoteFinger {
      uintptr_t node  = 0;
      uint8_t   hand  = 0;
      uint8_t   index = 0;
    };

    struct RemoteBones {
      uintptr_t actor = 0;
      uintptr_t root  = 0;
      uintptr_t bones[RemoteBoneCount] = { };
      bool      whole = false;
      // 10/11: the finger bones under his hands, as the first-person model's (vrFindFingerBone)
      RemoteFinger fingers[2 * VrFingerBoneCount];
      uint32_t     fingerCount = 0;
      // 11/11 remote arms: each arm's twist bones (upper arm's, forearm's), when the skeleton has them
      uintptr_t    twists[2][2] = { };
      // 12/11 (user: "the legs are not in sync"): his toes (Bip01 L/R Toe0), when the skeleton has them
      uintptr_t    toes[2] = { };
    };

    struct RemoteSaved {
      uintptr_t      node = 0;
      VrGameRotation rotation;
      VrVector3      translation = { };
      float          scale = 1.0f;
    };

    RemoteBones g_remoteBones[4];

    // 10/11: what the last posing did, for its log
    struct RemoteDiag {
      VrVector3 shoulder[2] = { };
      VrVector3 target[2] = { };
      float     reach[2] = { };
      bool      onGun[2] = { };
      float     slid[2] = { };
      VrVector3 gun = { };
      // 10/11: how far our copy of his gun was turned onto his muzzle (degrees; -1 not done), its tip found, the grip's
      // distance to the tip here and to his muzzle there (m)
      float     gunFix = -1.0f;
      bool      gunTip = false;
      float     gunTipLong = 0.0f;
      float     gunMuzzleLong = 0.0f;
      // 10/11: his muzzle flash (0 none, 1 no tip on his gun, 2 moved to it, 3 hanging nowhere) and how far it was moved (m)
      int       flash = 0;
      // 10/11: how far his copy's feet were from his before the legs reached them (m; -1 not sent)
      float     feetOff = -1.0f;
      // 10/11: his character's fade as the game had it (-1 no fade node), its flags
      float     fade = -1.0f;
      uint32_t  flags = 0;
      float     flashMoved = 0.0f;
    };

    RemoteDiag g_remoteDiag;

    // 11/11 remote legs: his feet looked for on our ground this far above and under them (m); the foot bone this high over
    // the ground standing (skeleton.nif: Bip01 L/R Foot 7.07 units over the root); his pelvis lowered at most this (m) for
    // his legs to reach his feet
    // 12/11 (user: "the legs are not in sync"; the log: 4 of 24 looks had a foot raised 27 to 65 cm, the ray finding something
    // up to 60 cm over his foot): looked for from 35 cm over it, a foot raised at most this far (m), further left as his game has it
    constexpr float RemoteFootRayUp   = 0.35f;
    constexpr float RemoteFootRayDown = 0.6f;
    constexpr float RemoteLegRaiseMost = 0.25f;
    constexpr float RemoteAnkle       = 7.07f;
    constexpr float RemotePelvisDrop  = 0.15f;
    // 11/11 remote head: his head turned about his look at most this far round (radians), and its neck's top (Neck1) this
    // share of the head's turn (the neck itself carries the clavicles: not turned)
    constexpr float RemoteRollMax     = 0.8f;
    constexpr float RemoteNeckShare   = 0.35f;
    // The head bone's turn in a face's frame (ahead, left, up), from skeleton.nif's bind pose (facing +Y, level): the face
    // ahead is the head bone's Y, up its X
    constexpr float RemoteHeadInFace[9] = { 0.00285f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, -0.00285f, 0.0f };
    // About where the eyes are from the head bone, in the face's frame (game units: ahead, left, up)
    constexpr VrVector3 RemoteEyesFromHead = { 7.0f, 0.0f, 7.0f };

    struct RemoteLegs {
      float    spineGap = 0.0f;
      float    ground[2] = { -1e9f, -1e9f };
      float    raised[2] = { };
      // 12/11: how far under our ground a foot left as his game has it was (m)
      float    kept[2] = { };
      float    lowered = 0.0f;
      float    shortBy[2] = { };
      uint32_t shortCount = 0;
    };

    RemoteLegs g_remoteLegs;

    // 11/11 (user: "I turn my Pip-Boy light on, his turns on too"): the glow node of a Pip-Boy model, and its first
    // geometry's shade property (for the log: shared between the copies of the model?)
    uintptr_t pipGlow(uintptr_t root) {
      uintptr_t glow = root ? vrFindGameObject(root, "PipboyLightEffect", SkeletonDepth) : 0;
      return glow ? glow : root ? vrFindGameObject(root, "PipboyLightEffect:0", SkeletonDepth) : 0;
    }

    uintptr_t glowProperty(uintptr_t glow) {
      static const bool callable = VrGameMemory::matches(VrGame::ObjectGetProperty, VrGame::ObjectGetPropertyPrologue, sizeof(VrGame::ObjectGetPropertyPrologue));
      uintptr_t node = glow ? vrGameAsNode(glow) : 0;

      if (!callable || !node || !read<uint16_t>(node, VrGame::NodeChildCount))
        return 0;

      const uintptr_t* children = read<const uintptr_t*>(node, VrGame::NodeChildren);
      using GetPropertyFn = uintptr_t (__thiscall*)(uintptr_t, int32_t);
      return children && children[0] ? reinterpret_cast<GetPropertyFn>(VrGame::ObjectGetProperty)(children[0], VrGame::PropertyTypeShade) : 0;
    }

    // 11/11: a character's root culled this frame (vrRemoteBodyHideWhole) and its flags before
    std::vector<std::pair<uintptr_t, uint32_t>> g_remoteHiddenFlags;

    // 10/11 (user: "my friend's character blinked, went out at times"): drawn where he really is (or where the host's NPC
    // is), his model's bounds stayed where the game had him; it culled him by them. Each bound carried along (and grown,
    // his limbs reach further), put back with the rest
    struct RemoteBound {
      uintptr_t at = 0;
      float     data[4] = { };
    };

    std::vector<RemoteBound> g_remoteBounds;

    // 10/11 (user: "riding in his aircraft, he still does not see me, I do not see him"; the log: his character posed in
    // the seat all along): the game fades a character by its own place's distance (his co-op character far behind his
    // aircraft): its fade node's fade (BSFadeNode +0xB4 last, +0xB8 now) full while it is drawn for our eyes, put back after
    struct RemoteFade {
      uintptr_t node = 0;
      float     last = 1.0f;
      float     now = 1.0f;
    };

    std::vector<RemoteFade> g_remoteFades;
    uint32_t    g_remoteNext = 0;
    std::vector<RemoteSaved> g_remoteSaved;
    std::vector<uintptr_t>   g_remoteRefresh;
    std::vector<std::pair<uintptr_t, uintptr_t>> g_remoteCollisions;

    // 10/11 (a friend's crash in the walk, reading a freed node: his character's model was partly made again, an outfit
    // or a weapon changed, under the same root): his bones found again every frame, in one walk, none kept from before
    const RemoteBones* remoteBones(uintptr_t actor, uintptr_t root) {
      RemoteBones* slot = nullptr;

      for (RemoteBones& known : g_remoteBones) {
        if (known.actor == actor)
          slot = &known;
      }

      bool fresh = !slot;

      if (!slot)
        slot = &g_remoteBones[g_remoteNext++ % 4];

      bool wasWhole = !fresh && slot->whole;
      uint32_t hadFingers = fresh ? 0xFFFFFFFFu : slot->fingerCount;
      *slot = RemoteBones();
      slot->actor = actor;
      slot->root  = root;

      vrVisitGameObjects(root, SkeletonDepth, [slot] (uintptr_t node, uint32_t) {
        const char* name = read<const char*>(node, VrGame::ObjectName);

        if (!name || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 4))
          return;

        for (uint32_t i = 0; i < RemoteBoneCount; i++) {
          if (!slot->bones[i] && !std::strcmp(name, RemoteBoneNames[i]))
            slot->bones[i] = node;
        }

        // 11/11 remote arms: the twist bones, for the wrist's turn shared along the forearm
        static const char* const TwistNames[2][2] = {
          { "Bip01 LUpArmTwistBone", "Bip01 L ForeTwist" },
          { "Bip01 RUpArmTwistBone", "Bip01 R ForeTwist" },
        };

        for (uint32_t s = 0; s < 2; s++)
          for (uint32_t t = 0; t < 2; t++)
            if (!slot->twists[s][t] && !std::strcmp(name, TwistNames[s][t]))
              slot->twists[s][t] = node;

        // 12/11: his toes
        static const char* const ToeNames[2] = { "Bip01 L Toe0", "Bip01 R Toe0" };

        for (uint32_t s = 0; s < 2; s++)
          if (!slot->toes[s] && !std::strcmp(name, ToeNames[s]))
            slot->toes[s] = node;

        VrHand hand;
        uint32_t index = 0;

        if (slot->fingerCount < 2 * VrFingerBoneCount && vrFindFingerBone(name, hand, index))
          slot->fingers[slot->fingerCount++] = { node, uint8_t(hand == VrHand::Left ? 0 : 1), uint8_t(index) };
      });

      slot->whole = true;
      std::string missing;

      for (uint32_t i = 0; i < RemoteBoneCount; i++) {
        if (!slot->bones[i]) {
          slot->whole = false;
          missing += std::string(" ") + RemoteBoneNames[i];
        }
      }

      // Said when it changes
      if (fresh || slot->whole != wasWhole || slot->fingerCount != hadFingers)
        Logger::info(slot->whole ? str::format("VR: Body: another player's character found with its arms and head (", slot->fingerCount,
                                     " finger bones): posed as his headset and hands")
                                 : "VR: Body: another player's character lacks bones, not posed:" + missing);

      return slot->whole ? slot : nullptr;
    }

    void remoteSave(uintptr_t node) {
      for (const RemoteSaved& saved : g_remoteSaved) {
        if (saved.node == node)
          return;
      }

      RemoteSaved saved;
      saved.node        = node;
      saved.rotation    = read<VrGameRotation>(node, VrGame::ObjectLocalRotation);
      saved.translation = read<VrVector3>(node, VrGame::ObjectLocalTranslation);
      saved.scale       = read<float>(node, VrGame::ObjectLocalScale);
      g_remoteSaved.push_back(saved);
    }

    void carryBounds(uintptr_t root, const VrVector3& moved, float grow) {
      if (!finite(moved))
        return;

      vrVisitGameObjects(root, SkeletonDepth, [&] (uintptr_t node, uint32_t) {
        uintptr_t bound = read<uintptr_t>(node, VrGame::ObjectWorldBound);

        if (!bound || !VrGameMemory::readable(bound, sizeof(float) * 4))
          return;

        for (const RemoteBound& kept : g_remoteBounds) {
          if (kept.at == bound)
            return;
        }

        RemoteBound kept;
        kept.at = bound;
        std::memcpy(kept.data, reinterpret_cast<const void*>(bound), sizeof(kept.data));
        g_remoteBounds.push_back(kept);
        float* data = reinterpret_cast<float*>(bound);
        data[0] += moved.x;
        data[1] += moved.y;
        data[2] += moved.z;
        data[3] += grow;
      });
    }

    // 10/11: the turn taking the way a onto the way b (both of length 1), about their common normal
    VrGameRotation turnBetween(const VrVector3& a, const VrVector3& b) {
      VrVector3 axis = { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
      float s = vrLength(axis);
      float c = std::clamp(vrDot(a, b), -1.0f, 1.0f);
      VrGameRotation r;

      for (uint32_t i = 0; i < 3; i++)
        for (uint32_t j = 0; j < 3; j++)
          r.m[i][j] = i == j ? 1.0f : 0.0f;

      if (s < 1e-6f)
        return r;

      VrVector3 k = axis * (1.0f / s);
      const float kv[3] = { k.x, k.y, k.z };
      const float cross[3][3] = { { 0.0f, -k.z, k.y }, { k.z, 0.0f, -k.x }, { -k.y, k.x, 0.0f } };

      for (uint32_t i = 0; i < 3; i++)
        for (uint32_t j = 0; j < 3; j++)
          r.m[i][j] = (i == j ? c : 0.0f) + s * cross[i][j] + (1.0f - c) * kv[i] * kv[j];

      return r;
    }

    // What came over the link, eased between packets: made a true rotation again
    VrGameRotation remoteOrthonormal(const VrGameRotation& r) {
      return frameOf(VrVector3 { r.m[0][0], r.m[1][0], r.m[2][0] }, VrVector3 { r.m[0][2], r.m[1][2], r.m[2][2] });
    }

    // 11/11 remote arms (user: "the gun is not in my friend's real pose, his hand is locked and turned"; prints: a wrist wrung,
    // the fingers bent oddly, the gun off the palm). His arms were bent by the shortest arc from his copy's animation (each
    // bone's turn about itself the animation's, the elbow on a fixed pole), the hand then given his controller's turn: the
    // hand up to 180 degrees round on its forearm, the forearm's twist bone (the wrist's skin) left where the animation had
    // it. Now as our own first-person arms (APPROVED 07/11, vr_weapon_hand.cpp reachArms "on its own bend") and MODWVR's
    // tracked third-person body (fnv-re/modwvr-exato-bracos.md 3.10): the elbow where the hand's forearm runs back from the
    // hand, both bones on the arm's own bend, the wrist's turn on the forearm's twist bone (up to 90 degrees, the rest on the
    // whole arm while it is straight). The skeletons' numbers below were read from both skeleton.nif (the first-person and
    // the third-person ones are the same here)
    constexpr float RemoteHandRest[2][9] = {
      { 0.99246f, 0.11483f, -0.04297f, 0.09349f, -0.48199f,  0.87117f,  0.07932f, -0.86862f, -0.48909f },
      { 0.99246f, 0.11483f,  0.04297f, 0.09349f, -0.48199f, -0.87117f, -0.07932f,  0.86862f, -0.48909f },
    };
    constexpr float RemoteUpperTwistRest[2][9] = {
      { 1.0f, 0.0f, 0.0f, 0.0f, 0.94980f,  0.31290f, 0.0f, -0.31290f, 0.94980f },
      { 1.0f, 0.0f, 0.0f, 0.0f, 0.94980f, -0.31290f, 0.0f,  0.31290f, 0.94980f },
    };
    constexpr float RemoteForeTwistRest[2][9] = {
      { 1.0f, 0.0f, 0.0f, 0.0f, 0.94248f,  0.33427f, 0.0f, -0.33427f, 0.94248f },
      { 1.0f, 0.0f, 0.0f, 0.0f, 0.94248f, -0.33427f, 0.0f,  0.33427f, 0.94248f },
    };
    // The "Weapon" node on "Bip01 R Hand" (both skeletons: rows as the game's NiMatrix3, game units): the gun's grip in the hand
    constexpr float RemoteWeaponInHand[9] = { 0.99115f, 0.12462f, -0.04581f, -0.05057f, 0.03529f, -0.99810f, -0.12276f, 0.99158f, 0.04128f };
    constexpr VrVector3 RemoteWeaponInHandAt = { 6.1714f, 1.9885f, 0.7594f };
    // As our own arms: the elbow led by the hand this share, the pole turned at most this a frame (radians) after a share
    constexpr float RemoteFollowHand = 0.8f;
    constexpr float RemotePoleFollow = 0.6f;
    constexpr float RemotePoleStep   = 0.44f;
    // The forearm's twist bone takes the wrist's turn up to this (radians, MODWVR's)
    constexpr float RemoteTwistMost  = 1.5707963f;

    VrGameRotation remoteRows(const float (&m)[9]) {
      VrGameRotation r;

      for (uint32_t row = 0; row < 3; row++)
        for (uint32_t col = 0; col < 3; col++)
          r.m[row][col] = m[row * 3 + col];

      return r;
    }

    // A turn about a unit axis (Rodrigues)
    VrGameRotation remoteAxisTurn(const VrVector3& axis, float angle) {
      float s = std::sin(angle), c = std::cos(angle);
      VrGameRotation r;

      for (uint32_t j = 0; j < 3; j++) {
        VrVector3 e = { j == 0 ? 1.0f : 0.0f, j == 1 ? 1.0f : 0.0f, j == 2 ? 1.0f : 0.0f };
        VrVector3 v = e * c + cross(axis, e) * s + axis * (vrDot(axis, e) * (1.0f - c));
        r.m[0][j] = v.x;
        r.m[1][j] = v.y;
        r.m[2][j] = v.z;
      }

      return r;
    }

    // The twist of a turn about a unit axis (its swing left out), in -pi..pi (as vr_weapon_hand.cpp's twistAbout)
    float remoteTwistAbout(const VrGameRotation& r, const VrVector3& axis) {
      const auto& m = r.m;
      float w = std::sqrt(std::max(0.0f, 1.0f + m[0][0] + m[1][1] + m[2][2])) * 0.5f;
      VrVector3 q = {
        std::copysign(std::sqrt(std::max(0.0f, 1.0f + m[0][0] - m[1][1] - m[2][2])) * 0.5f, m[2][1] - m[1][2]),
        std::copysign(std::sqrt(std::max(0.0f, 1.0f - m[0][0] + m[1][1] - m[2][2])) * 0.5f, m[0][2] - m[2][0]),
        std::copysign(std::sqrt(std::max(0.0f, 1.0f - m[0][0] - m[1][1] + m[2][2])) * 0.5f, m[1][0] - m[0][1]),
      };
      float a = vrDot(q, axis);

      if (w < 1e-6f && std::abs(a) < 1e-6f)
        return 0.0f;

      return std::remainder(2.0f * std::atan2(a, w), 6.2831853f);
    }

    // The angle between two turns (degrees)
    float remoteTurnApart(const VrGameRotation& a, const VrGameRotation& b) {
      float trace = 0.0f;

      for (uint32_t i = 0; i < 3; i++)
        for (uint32_t k = 0; k < 3; k++)
          trace += a.m[k][i] * b.m[k][i];

      return std::acos(std::clamp((trace - 1.0f) * 0.5f, -1.0f, 1.0f)) * 57.29578f;
    }

    // A bone's world turn on the arm's own bend: along it X, the elbow's hinge its -Z (as the skeleton bends)
    VrGameRotation remoteOnBend(const VrVector3& along, const VrVector3& hinge) {
      VrVector3 h = unit(hinge - along * vrDot(hinge, along), VrVector3 { 0.0f, 0.0f, 1.0f });
      VrVector3 c = cross(along, h);
      VrGameRotation world, local;
      world.m[0][0] = along.x; world.m[0][1] = h.x; world.m[0][2] = c.x;
      world.m[1][0] = along.y; world.m[1][1] = h.y; world.m[1][2] = c.y;
      world.m[2][0] = along.z; world.m[2][1] = h.z; world.m[2][2] = c.z;
      local.m[0][0] = 1.0f; local.m[0][1] =  0.0f; local.m[0][2] = 0.0f;
      local.m[1][0] = 0.0f; local.m[1][1] =  0.0f; local.m[1][2] = 1.0f;
      local.m[2][0] = 0.0f; local.m[2][1] = -1.0f; local.m[2][2] = 0.0f;
      return world * vrTranspose(local);
    }

    // Each other player's elbows' poles, so that they never whip round between two frames
    struct RemoteArmState {
      uintptr_t actor = 0;
      VrVector3 pole[2] = { };
      bool      seen[2] = { };
      std::chrono::steady_clock::time_point at[2];
    };

    RemoteArmState g_remoteArmStates[4];
    uint32_t       g_remoteArmNext = 0;

    RemoteArmState& remoteArmState(uintptr_t actor) {
      for (RemoteArmState& known : g_remoteArmStates) {
        if (known.actor == actor)
          return known;
      }

      RemoteArmState& slot = g_remoteArmStates[g_remoteArmNext++ % 4];
      slot = RemoteArmState();
      slot.actor = actor;
      return slot;
    }

    // What one arm's bending did, for the log
    struct RemoteArmDiag {
      bool  done = false;
      float wrung = 0.0f;     // the hand's turn about the forearm from its rest (degrees, before it was shared)
      float onArm = 0.0f;     // of it, taken by the whole arm (it was straight enough)
      float bent = 0.0f;      // the wrist's bend (degrees)
      float led = 0.0f;       // the elbow led by the hand (share)
    };

    // His arm bent from its shoulder to the target, its hand to be turned as handTurn (when given): the elbow where the hand's
    // forearm runs back from it, both bones on their own bend, the forearm's twist bone turned with the wrist
    void remoteArm(const RemoteBones& found, uint32_t i, const VrVector3& target, const VrGameRotation* handTurn,
                   const VrVector3& basePole, RemoteArmState& state, RemoteArmDiag& diag) {
      uintptr_t upper = found.bones[i], lower = found.bones[2 + i], wrist = found.bones[4 + i];
      VrVector3 S = position(upper), E0 = position(lower), W0 = position(wrist);
      float l1 = vrLength(E0 - S), l2 = vrLength(W0 - E0);

      if (l1 < 1.0f || l2 < 1.0f || !finite(target)) {
        reach(upper, lower, wrist, target, basePole);
        return;
      }

      VrVector3 way = target - S;
      float d = std::clamp(vrLength(way), std::abs(l1 - l2) + 0.5f, l1 + l2 - 0.05f);
      VrVector3 dir = unit(way, unit(W0 - S, VrVector3 { 0.0f, 0.0f, -1.0f }));
      VrVector3 pole = basePole - dir * vrDot(basePole, dir);
      VrVector3 bentNow = (E0 - S) - dir * vrDot(E0 - S, dir);
      pole = unit(pole, unit(bentNow, VrVector3 { 0.0f, 1.0f, 0.0f }));
      const VrGameRotation rest = remoteRows(RemoteHandRest[i]);

      // The elbow where his hand's forearm runs back from the hand (as far as the reach allows), faded in as the hand says it
      if (handTurn) {
        VrVector3 handWay = unit(*handTurn * (vrTranspose(rest) * VrVector3 { 1.0f, 0.0f, 0.0f }), dir);
        VrVector3 hint = (target - handWay * l2) - S;
        hint = hint - dir * vrDot(hint, dir);
        float hintLength = vrLength(hint);
        float say = RemoteFollowHand * std::clamp((hintLength - 0.12f * l2) / (0.35f * l2), 0.0f, 1.0f);

        if (std::isfinite(hintLength) && say > 0.0f && hintLength > 1e-3f) {
          VrVector3 blended = pole * (1.0f - say) + hint * (say / hintLength);

          if (vrLength(blended) > 0.2f)
            pole = unit(blended - dir * vrDot(blended, dir), pole);
        }

        diag.led = say;
      }

      // Never above the shoulder-to-hand line (sideways at most)
      {
        VrVector3 down = VrVector3 { 0.0f, 0.0f, -1.0f } - dir * (-dir.z);
        float downLength = vrLength(down);

        if (downLength > 0.3f && vrDot(pole, down) < 0.0f) {
          down = down * (1.0f / downLength);
          VrVector3 aside = cross(dir, down);
          pole = aside * (vrDot(pole, aside) >= 0.0f ? 1.0f : -1.0f);
        }
      }

      // It never whips round: towards the new way by a share of it, at most a step
      {
        auto now = std::chrono::steady_clock::now();

        if (state.seen[i] && std::chrono::duration<float>(now - state.at[i]).count() < 0.25f) {
          VrVector3 last = state.pole[i] - dir * vrDot(state.pole[i], dir);

          if (vrLength(last) > 0.1f) {
            last = unit(last, pole);
            float angle = std::atan2(vrDot(cross(last, pole), dir), vrDot(last, pole));
            float step = std::clamp(angle * RemotePoleFollow, -RemotePoleStep, RemotePoleStep);
            pole = unit(last * std::cos(step) + cross(dir, last) * std::sin(step), pole);
          }
        }

        state.pole[i] = pole;
        state.at[i]   = now;
        state.seen[i] = true;
      }

      float cosine = std::clamp((l1 * l1 + d * d - l2 * l2) / (2.0f * l1 * d), -1.0f, 1.0f);
      VrVector3 E = S + dir * (l1 * cosine) + pole * (l1 * std::sqrt(1.0f - cosine * cosine));
      VrVector3 W = S + dir * d;
      VrVector3 upperWay = unit(E - S, dir);
      VrVector3 lowerWay = unit(W - E, dir);
      VrVector3 bend = cross(upperWay, lowerWay);
      float sinB = vrLength(bend);
      VrVector3 hinge = sinB > 0.15f ? bend * (1.0f / sinB) : unit(cross(pole, dir), VrVector3 { 0.0f, 0.0f, 1.0f });
      VrGameRotation U = remoteOnBend(upperWay, hinge);
      VrGameRotation F = remoteOnBend(lowerWay, hinge);
      bool twistSet = false;
      VrGameRotation twistLocal;

      // The wrist's turn about the forearm: its twist bone takes it up to 90 degrees; past that, the whole arm while it is
      // straight (its hinge then hardly shows), as MODWVR's twistSplit
      if (handTurn) {
        const VrVector3 X = { 1.0f, 0.0f, 0.0f };
        float theta = remoteTwistAbout((vrTranspose(F) * *handTurn) * vrTranspose(rest), X);

        if (std::isfinite(theta)) {
          diag.wrung = theta * 57.29578f;
          float excess = theta - std::clamp(theta, -RemoteTwistMost, RemoteTwistMost);
          float straight = 1.0f - std::clamp((sinB - 0.17f) * 4.0f, 0.0f, 1.0f);
          float e = excess * straight;

          if (std::abs(e) > 1e-4f) {
            U = U * remoteAxisTurn(X, e);
            F = F * remoteAxisTurn(X, e);
            theta -= e;
            diag.onArm = e * 57.29578f;
          }

          twistLocal = remoteAxisTurn(X, std::clamp(theta, -RemoteTwistMost, RemoteTwistMost)) * remoteRows(RemoteForeTwistRest[i]);
          twistSet = true;
        }

        VrVector3 handWay = *handTurn * (vrTranspose(rest) * X);
        diag.bent = std::acos(std::clamp(vrDot(unit(handWay, lowerWay), lowerWay), -1.0f, 1.0f)) * 57.29578f;
      }

      setWorld(upper, U, nullptr);
      refresh(upper);

      if (uintptr_t upperTwist = found.twists[i][0]; upperTwist && read<uintptr_t>(upperTwist, VrGame::ObjectParent) == upper) {
        remoteSave(upperTwist);
        write(upperTwist, VrGame::ObjectLocalRotation, remoteRows(RemoteUpperTwistRest[i]));
        refresh(upperTwist);
      }

      setWorld(lower, F, nullptr);

      if (uintptr_t foreTwist = found.twists[i][1]; twistSet && foreTwist && read<uintptr_t>(foreTwist, VrGame::ObjectParent) == lower) {
        remoteSave(foreTwist);
        write(foreTwist, VrGame::ObjectLocalRotation, twistLocal);
      }

      refresh(lower);
      diag.done = true;
    }

  }


  // vr_weapon_hand.cpp: another player's muzzle flash as a copy on the tip of the gun drawn in his hand
  bool vrRemoteMuzzleFlash(uintptr_t actor, uintptr_t tip);

  // vr_net.cpp: the game's Havok ray (1 hit, 0 clear, -1 none to be had); 11/11 remote legs: his feet on our ground
  int vrNetRay(const VrVector3& from, const VrVector3& to, float& share);


  namespace {
    // 12/11 (user: "the legs are not in sync"): what the other players' legs became, for vr_net's log each second
    VrRemoteLegStats g_legStats;
  }


  void vrRemoteLegStatsTake(VrRemoteLegStats& out) {
    out = g_legStats;
    g_legStats = VrRemoteLegStats();
  }


  const char* vrLegSourceName(uint32_t source) {
    switch (source) {
      case VrLegsAnimation: return "animation";
      case VrLegsCrouch:    return "crouch (real)";
      case VrLegsSneak:     return "sneak (the game's crouch)";
      case VrLegsLying:     return "lying";
      case VrLegsSeated:    return "seated";
      case VrLegsCabin:     return "walking in the aircraft's cabin";
      case VrLegsAirborne:  return "in the air";
      case VrLegsRaised:    return "raised to the eyes (swimming)";
      default:              return "unknown";
    }
  }


  namespace {
    // 12/11 (user, co-op: "the place I set, for my friend too"): what became of each other player's Pip-Boy here, said
    // when it changes
    struct RemotePipSaid {
      uintptr_t actor = 0;
      int       state = -1;
      uint32_t  key   = 0;
      uint32_t  here  = 0;
      uint32_t  says  = 0;
      int       sleeve = -1;
    };

    std::vector<RemotePipSaid> g_remotePipSaid;
    // 13/11: d3d9.vrNetRemotePipFix and d3d9.vrNetRideFix (vr_net.cpp passes them on)
    bool g_remotePipFix = true;
    bool g_remoteRideFix = true;

    bool sameName(uintptr_t node, const char* prefix) {
      const char* name = node ? read<const char*>(node, VrGame::ObjectName) : nullptr;
      return name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 8) && !std::strncmp(name, prefix, std::strlen(prefix));
    }

    // His Pip-Boy put where he has it: on his wrist with his own place, in his drawn left hand, or on his hip (the model's
    // root: its screen's ancestor hanging from a bone of his skeleton; saved, put back with the bones after the eyes)
    void remotePipBoy(uintptr_t actor, uintptr_t root, uintptr_t hand, const VrRemotePose& pose) {
      if (!pose.pipMode || !root)
        return;

      constexpr uint32_t PipDepth = 40;
      uintptr_t screen = vrFindGameObject(root, VrGame::PipBoyScreenNodeName, PipDepth);

      if (!screen)
        screen = vrFindGameObject(root, VrGame::PipBoyScreenNodeAltName, PipDepth);

      uintptr_t device = screen, bone = 0;

      for (uint32_t depth = 0; device && depth < PipDepth; depth++) {
        uintptr_t parent = read<uintptr_t>(device, VrGame::ObjectParent);

        if (!parent || parent == root) {
          device = 0;
          break;
        }

        if (sameName(parent, "Bip01")) {
          bone = parent;
          break;
        }

        device = parent;
      }

      if (!bone)
        device = 0;

      uint32_t here = vrPipBoyWornKeyHash(actor);
      bool same = here && pose.pipKey && here == pose.pipKey;
      // 0 no model found, 1 another model here, 2 his own place on the wrist, 3 the wrist as is, 4 in his hand, 5 no hand
      // bone, 6 on his hip
      int state = !device ? 0 : !same ? 1 : pose.pipMode == 1 ? (pose.pipAdjusted ? 2 : 3) : pose.pipMode == 2 ? (hand ? 4 : 5) : 6;

      if (device && same && finite(pose.pipAt)) {
        if (pose.pipMode == 1 && pose.pipAdjusted) {
          remoteSave(device);
          VrGameRotation own = read<VrGameRotation>(device, VrGame::ObjectLocalRotation);
          VrVector3 ownAt = read<VrVector3>(device, VrGame::ObjectLocalTranslation);
          write(device, VrGame::ObjectLocalRotation, pose.pipTurn * own);
          write(device, VrGame::ObjectLocalTranslation, ownAt + pose.pipAt);
          refresh(device);
        } else if (pose.pipMode == 2 && hand && pose.pipHandFrame && pose.has[0] && pose.turned[0] && finite(pose.hand[0])) {
          // 13/11 (the friend's print: the user's held Pip-Boy up at her face): in the frame of his sent hand pose (as his
          // game sent it), at his drawn wrist (his hand pose's place, or where his arm reached)
          remoteSave(device);
          VrGameRotation handTurn = remoteOrthonormal(pose.turn[0]);
          VrVector3 at = position(hand) + handTurn * pose.pipAt;
          setWorld(device, handTurn * pose.pipTurn, &at);
          refresh(device);
        } else if (pose.pipMode == 2 && hand) {
          remoteSave(device);
          VrGameRotation handTurn = rotation(hand);
          float handScale = read<float>(hand, VrGame::ObjectWorldScale);
          handScale = std::isfinite(handScale) && handScale > 1e-4f ? handScale : 1.0f;
          VrVector3 at = position(hand) + (handTurn * pose.pipAt) * handScale;
          setWorld(device, handTurn * pose.pipTurn, &at);
          refresh(device);
        } else if (pose.pipMode == 3 && finite(pose.eyes) && finite(pose.look)) {
          VrVector3 f = { pose.look.x, pose.look.y, 0.0f };
          float length = vrLength(f);

          if (length > 1e-4f) {
            f = f * (1.0f / length);
            VrVector3 r = { f.y, -f.x, 0.0f };
            VrVector3 z = { 0.0f, 0.0f, 1.0f };
            VrGameRotation frame;
            const VrVector3 axes[3] = { r, f, z };

            for (uint32_t c = 0; c < 3; c++) {
              frame.m[0][c] = axes[c].x;
              frame.m[1][c] = axes[c].y;
              frame.m[2][c] = axes[c].z;
            }

            remoteSave(device);
            VrVector3 at = pose.eyes + frame * pose.pipAt;
            setWorld(device, frame * pose.pipTurn, &at);
            refresh(device);
          }
        }
      }

      // 13/11 (the friend's print: the user's left forearm invisible, the glove floating off the elbow): his outfit's
      // forearm is the short sleeve ('Pipboyon', cut for a Pip-Boy on the wrist) while his Pip-Boy is in his hand or on his
      // hip: its full sleeve ('Pipboyoff') shown and the short one hidden for our eyes (flags put back after the eyes)
      int sleeve = 0;  // 0 not asked, 1 full shown, 2 no full sleeve in his model here, 3 already whole

      if (g_remotePipFix && device && same && (pose.pipMode == 2 || pose.pipMode == 3)) {
        uintptr_t shortSleeve = 0, fullSleeve = 0;
        vrVisitGameObjects(root, 24, [&] (uintptr_t object, uint32_t) {
          if (vrGameAsNode(object))
            return;

          const char* name = read<const char*>(object, VrGame::ObjectName);

          if (!name || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 9))
            return;

          if (!shortSleeve && !_strnicmp(name, "pipboyon", 8))
            shortSleeve = object;
          else if (!fullSleeve && !_strnicmp(name, "pipboyoff", 9))
            fullSleeve = object;
        });

        if (!shortSleeve)
          sleeve = 3;
        else if (!fullSleeve)
          sleeve = 2;
        else {
          sleeve = 1;
          uint32_t shortFlags = read<uint32_t>(shortSleeve, VrGame::ObjectFlags);
          uint32_t fullFlags  = read<uint32_t>(fullSleeve, VrGame::ObjectFlags);
          g_remoteHiddenFlags.push_back({ shortSleeve, shortFlags });
          g_remoteHiddenFlags.push_back({ fullSleeve, fullFlags });
          write<uint32_t>(shortSleeve, VrGame::ObjectFlags, shortFlags | VrGame::ObjectFlagAppCulled);
          write<uint32_t>(fullSleeve, VrGame::ObjectFlags, fullFlags & ~VrGame::ObjectFlagAppCulled);
        }
      }

      RemotePipSaid* said = nullptr;

      for (RemotePipSaid& s : g_remotePipSaid) {
        if (s.actor == actor)
          said = &s;
      }

      if (!said) {
        if (g_remotePipSaid.size() >= 8)
          g_remotePipSaid.erase(g_remotePipSaid.begin());

        g_remotePipSaid.push_back(RemotePipSaid());
        said = &g_remotePipSaid.back();
        said->actor = actor;
      }

      if (sleeve != said->sleeve && said->says < 60) {
        said->sleeve = sleeve;
        said->says++;
        Logger::info(str::format("VR: Net: his forearm (his Pip-Boy ", pose.pipMode == 2 ? "in his hand" : pose.pipMode == 3 ? "on his hip" : "on his wrist", "): ",
          sleeve == 1 ? "his outfit's full sleeve ('Pipboyoff') shown, the short one ('Pipboyon') hidden"
        : sleeve == 2 ? "his outfit here has the short sleeve only ('Pipboyon', no 'Pipboyoff'): the forearm stays as the game draws it"
        : sleeve == 3 ? "no short sleeve in his outfit here: whole already"
                      : "as the game draws it"));
      }

      if ((state != said->state || pose.pipKey != said->key || here != said->here) && said->says < 60) {
        said->state = state;
        said->key   = pose.pipKey;
        said->here  = here;
        said->says++;
        static const char* const Modes[] = { "?", "on his wrist", "held in his left hand", "on his left hip" };
        const char* name = device ? read<const char*>(device, VrGame::ObjectName) : nullptr;
        const char* boneName = bone ? read<const char*>(bone, VrGame::ObjectName) : nullptr;
        name     = name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 1) ? name : "?";
        boneName = boneName && VrGameMemory::readable(reinterpret_cast<uintptr_t>(boneName), 1) ? boneName : "?";
        const float cm = 100.0f / VrGameUnitsPerMetre;
        // Its meshes skinned to his bones follow them, not the model's root moved (said, to know what was seen)
        uint32_t meshes = 0, skinned = 0;

        if (device) {
          vrVisitGameObjects(device, 16, [&] (uintptr_t object, uint32_t) {
            if (vrGameAsNode(object) || !VrGameMemory::readable(object + VrGame::GeometrySkinInstance, sizeof(uintptr_t)))
              return;

            meshes++;
            skinned += read<uintptr_t>(object, VrGame::GeometrySkinInstance) ? 1 : 0;
          });
        }

        Logger::info(str::format("VR: Net: his Pip-Boy (", skinned, " of ", meshes, " meshes under its root skinned to his bones: those follow the bones, not the move): ",
          Modes[std::min<uint32_t>(pose.pipMode, 3u)], ", his model's key ", std::hex, pose.pipKey,
          ", here ", here, std::dec, ", sent at ", pose.pipAt.x * cm, " ", pose.pipAt.y * cm, " ", pose.pipAt.z * cm, " cm",
          pose.pipMode == 1 ? (pose.pipAdjusted ? " (his own place)" : " (the model's own place)") : "", ": ",
          state == 0 ? std::string("no Pip-Boy model with a screen found on his character here: nothing done")
        : state == 1 ? std::string(here ? "model differs here: default (as the game draws it)" : "the Pip-Boy he wears here not known yet: default")
        : state == 2 ? str::format("his offset applied on '", name, "' (on '", boneName, "')")
        : state == 3 ? str::format("'", name, "' as the game has it (he has not moved it)")
        : state == 4 ? str::format("'", name, "' put in his drawn left hand (taken off '", boneName, "')")
        : state == 5 ? std::string("no left hand bone found: default")
                     : str::format("'", name, "' put on his hip (taken off '", boneName, "')")));
      }
    }
  }


  // 18/11: frames his gun was put in his hand by his aim alone (no gun pose heard), for the 5 s log
  static uint32_t g_remoteGunByAim = 0;
  // 18/11 (d3d9.vrNetRemoteGunAsHeld): his hand as heard, his gun as sent
  static bool g_remoteGunAsHeld = true;
  static uint32_t g_remoteGunHeldFrames = 0;

  void vrRemoteBodyPose(uintptr_t actor, const VrRemotePose& heard) {
    if (!actor || !VrGameMemory::readable(actor, RefRenderState + sizeof(uintptr_t)))
      return;

    VrRemotePose pose = heard;

    uintptr_t state = read<uintptr_t>(actor, RefRenderState);
    uintptr_t root  = state && VrGameMemory::readable(state, RenderStateRoot + sizeof(uintptr_t)) ? read<uintptr_t>(state, RenderStateRoot) : 0;

    // Not drawn now (far, behind a wall the game culls): nothing to pose
    // 10/11 (user: "the host cannot see me beside him in the aircraft"): why not, said when it changes
    {
      static int said = -1;
      int why = !root ? 1 : (read<uint32_t>(root, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled) ? 2 : 0;

      if (why != said) {
        said = why;
        Logger::info(why == 1 ? "VR: Body: another player's character has no 3D here (not loaded near us): not posed"
                   : why == 2 ? "VR: Body: another player's character is hidden here (disabled or culled): not posed"
                              : "VR: Body: another player's character is drawn here: posed");
      }
    }

    if (!root || (read<uint32_t>(root, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled))
      return;

    const RemoteBones* found = remoteBones(actor, root);

    if (!found)
      return;

    // His character not faded out by its own place's distance, for our eyes
    // 12/11 (task 5): not while New Vegas Co-op hides the other players as a cutscene (its SetActorAlpha 0 is that fade)
    bool coopHides = vrNvcoopCutsceneHiding();
    {
      static bool said = false;

      if (coopHides != said) {
        said = coopHides;
        Logger::info(coopHides ? "VR: Body: New Vegas Co-op hides the other players (a cutscene): their characters not made visible"
                               : "VR: Body: New Vegas Co-op shows the other players again: their characters kept visible for our eyes");
      }
    }

    if (!coopHides) {
      using GetFadeFn = uintptr_t (__thiscall*)(uintptr_t);
      uintptr_t table = read<uintptr_t>(root, 0);
      uintptr_t getter = table && VrGameMemory::readable(table + 0x10, sizeof(uintptr_t)) ? read<uintptr_t>(table, 0x10) : 0;
      // (NiAVObject's fifth virtual, GetFadeNode: only a function of the game's own)
      uintptr_t fadeNode = getter >= 0x00401000 && getter < 0x00E00000 ? reinterpret_cast<GetFadeFn>(getter)(root) : 0;
      g_remoteDiag.flags = read<uint32_t>(root, VrGame::ObjectFlags);

      if (fadeNode == root && VrGameMemory::readable(root, 0xC0)) {
        float now = read<float>(root, 0xB8);
        g_remoteDiag.fade = now;

        if (std::isfinite(now) && now < 0.999f) {
          g_remoteFades.push_back({ root, read<float>(root, 0xB4), now });
          write<float>(root, 0xB4, 1.0f);
          write<float>(root, 0xB8, 1.0f);
        }
      }
    }

    const uintptr_t* bone = found->bones;
    float angle = read<float>(actor, RemoteRefAngleZ);

    if (!std::isfinite(angle))
      return;

    // Without the game's update (its collision objects untouched): see manualWorld
    g_manualRefresh = true;

    remoteSave(root);

    for (uint32_t i = 0; i < RemoteBoneCount; i++)
      remoteSave(bone[i]);

    // 10/11: his body as he sees it: its root where his is (from his feet), turned as his; its pelvis, spine,
    // clavicles and legs turned as his (their lengths the character's own)
    VrVector3 rootWas = position(root);

    // 11/11 (user: "my friend's character all messed up when a new save starts, the hands coming out"; the log: his
    // eyes heard up to 85 cm aside of his body, e.g. eyes -72 -46 162 with the head drawn at 34 4 147): his headset's
    // place and his body's disagree (a new game's calibration, a load, a teleport). His eyes, hands and muzzle are
    // brought over his body then (kept as they are around his eyes), so the arms do not stretch out of it
    {
      // 11/11 (plano A): with his root placed (no body of his: riding, or on foot at his feet as heard), against that
      VrVector3 under = pose.body && finite(pose.bodyRoot) ? pose.bodyRoot : pose.placeRoot && finite(pose.rootAt) ? pose.rootAt : rootWas;
      VrVector3 off = { pose.eyes.x - under.x, pose.eyes.y - under.y, 0.0f };
      float apart = vrLength(off);
      const float u = VrGameUnitsPerMetre;
      // 13/11 (user: "my friend seated in the Vertibird is not smooth"; his log: "eyes heard 45-65 cm aside of his body" every
      // 5 s while he sat, his root put under his pelvis): seated in an aircraft, leaning to a window is not a disagreement
      const float allowed = (g_remoteRideFix && pose.inCraft && pose.body ? 0.75f : 0.45f) * u;

      if (finite(pose.eyes) && finite(under) && apart > allowed && apart < 50.0f * u) {
        VrVector3 shift = off * -((apart - allowed) / apart);  // 11/11: to the threshold, not 15 cm (a 30 cm snap)
        pose.eyes = pose.eyes + shift;

        for (uint32_t i = 0; i < 2; i++)
          if (pose.has[i] && finite(pose.hand[i]))
            pose.hand[i] = pose.hand[i] + shift;

        if (finite(pose.muzzle))
          pose.muzzle = pose.muzzle + shift;

        static double nextSay = 0.0;
        double now = double(GetTickCount()) / 1000.0;

        if (now >= nextSay) {
          nextSay = now + 5.0;
          Logger::info(str::format("VR: Body: another player's eyes heard ", apart / u * 100.0f,
            " cm aside of his body (his headset and his body disagree): his eyes, hands and muzzle brought over his body"));
        }
      }
    }

    // 10/11 (user, a print: his hands over his head, the gun above where he holds it): his body as tall as his own
    // (his game makes it as tall as he is; his hands and eyes are where he really has them)
    float scale = pose.body && std::isfinite(pose.bodyScale) ? std::clamp(pose.bodyScale, 0.8f, 1.3f) : 1.0f;

    // 12/11: no body of his: his character's own walk
    if (!(pose.body && finite(pose.bodyRoot)))
      g_legStats.walkFrames++;

    // 18/11 (user, PvP online: "my friend crouches, half his leg in the ground"): his body comes as his game drew it (root,
    // pelvis, feet in the world); crouched (sneak or a real crouch) his feet came under the ground of his character here (his
    // own VR body lowered to his real head and the game's sneak lowering it again). His character's place here is his
    // ground (New Vegas Co-op puts it there): his lowest foot is kept at least the foot bone's height over it (learned from
    // his standing feet), the whole body lifted by the difference (at most 50 cm); never lowered. Each 2 s: heard x drawn
    {
      static float sole = 0.08f * VrGameUnitsPerMetre;
      static uint32_t lifted = 0, looked = 0;
      static float liftMost = 0.0f, underMost = 0.0f;
      static double nextSay = 0.0;
      static uint8_t sourceSaid = VrLegsNone;
      const float u = VrGameUnitsPerMetre;
      bool standingKind = pose.legSource == VrLegsAnimation || pose.legSource == VrLegsSneak || pose.legSource == VrLegsCrouch;

      if (pose.body && finite(pose.bodyRoot) && pose.hasFeet && finite(pose.footAt[0]) && finite(pose.footAt[1]) && !pose.inCraft && standingKind
       && VrGameMemory::readable(actor, VrGame::RefLocation + sizeof(VrVector3))) {
        float ground = read<VrVector3>(actor, VrGame::RefLocation).z;
        float lowest = std::min(pose.footAt[0].z, pose.footAt[1].z);
        looked++;

        if (pose.legSource == VrLegsAnimation) {
          float h = lowest - ground;

          if (h > 0.0f && h < 0.2f * u)
            sole += (h - sole) * 0.02f;
        }

        float lift = ground + sole - lowest;
        underMost = std::max(underMost, lift);

        if (std::isfinite(ground) && std::fabs(pose.bodyRoot.z - ground) < 1.0f * u && lift > 0.03f * u) {
          lift = std::min(lift, 0.5f * u);
          pose.bodyRoot.z   += lift;
          pose.bodyPelvis.z += lift;
          pose.footAt[0].z  += lift;
          pose.footAt[1].z  += lift;
          lifted++;
          liftMost = std::max(liftMost, lift);
        }

        sourceSaid = pose.legSource;
      }

      double now = double(GetTickCount()) / 1000.0;

      if (now >= nextSay && looked) {
        nextSay = now + 2.0;

        if (lifted || sourceSaid != VrLegsAnimation)
          Logger::info(str::format("VR: Net: his feet vs his ground here (", vrLegSourceName(sourceSaid), "): heard up to ", int(underMost / u * 100.0f),
            " cm under the foot's height over it (", int(sole / u * 100.0f), " cm, learned standing); lifted ", lifted, " of ", looked,
            " frames, most ", int(liftMost / u * 100.0f), " cm (never lowered)"));

        lifted = looked = 0;
        liftMost = 0.0f;
        underMost = -1e9f;
      }
    }

    if (pose.body && finite(pose.bodyRoot)) {
      VrVector3 rootAt = pose.bodyRoot;
      setWorld(root, remoteOrthonormal(pose.bodyTurn[0]), &rootAt);

      if (std::fabs(scale - 1.0f) > 0.002f)
        write(root, VrGame::ObjectLocalScale, read<float>(root, VrGame::ObjectLocalScale) * scale);

      refresh(root);

      for (uint32_t k = 1; k < VrBodySharedBones; k++) {
        // 10/11 (user: "walking, he floats at times"; a print: crouched, a knee up, off the ground): the pelvis where
        // his is; its height under the root was the animation of his copy here (running, jumping, standing), not his
        VrVector3 pelvisAt = pose.bodyPelvis;
        bool placed = k == 1 && pose.hasPelvis && finite(pelvisAt) && vrLength(pelvisAt - rootAt) < 2.0f * VrGameUnitsPerMetre;

        // 11/11 remote legs (user: "our characters must not stretch when we pass over a hole or a higher place"; the logs:
        // his head drawn 12 to 38 cm over his eyes crouched, the spine then bent up to 128 degrees): in the skeleton the
        // spine hangs from "Bip01 NonAccum", not from the pelvis (skeleton.nif: Spine < NonAccum, Pelvis < NonAccum, the
        // thighs < Pelvis). Only the pelvis was put at his: the legs went with it, the spine stayed at his copy's own
        // animation's height, the skin between stretched by the difference. Their common parent moved instead, the
        // spine with the pelvis as on his body
        if (placed) {
          uintptr_t pelvis = bone[RemoteBodyFirst];
          uintptr_t spine  = bone[RemoteBodyFirst + 1];
          uintptr_t common = read<uintptr_t>(pelvis, VrGame::ObjectParent);

          if (common && common != root && read<uintptr_t>(spine, VrGame::ObjectParent) == common) {
            VrVector3 moved = pelvisAt - position(pelvis);
            g_remoteLegs.spineGap = vrLength(moved) / VrGameUnitsPerMetre;
            remoteSave(common);
            VrVector3 commonAt = position(common) + moved;
            setWorld(common, rotation(common), &commonAt);
            refresh(common);
            placed = false;
          }
        }

        setWorld(bone[RemoteBodyFirst + k - 1], remoteOrthonormal(pose.bodyTurn[k]), placed ? &pelvisAt : nullptr);
        refresh(bone[RemoteBodyFirst + k - 1]);
      }

      // 11/11 remote legs: his feet on our ground (the game's Havok ray down through each: never under it, a floor or a rock
      // the land under it does not have, as his own body's feet were put on the bare land), and his pelvis lowered, a
      // little, until his legs reach them; a foot still out of reach stays short of it (the legs never stretch)
      // 12/11 (user: "the legs are not in sync now: you fixed the body, but the legs were left"; this log: his thighs, calves
      // and feet are his game's (his feet drawn within 1 cm of his in 21 of 24 looks), but 3 looks had a foot "raised" 27 to
      // 65 cm onto what the ray found up to 60 cm over it (a ledge, a car, a body), the leg then folded by the reach with
      // its knee turned ahead, not as his game had it): looked for from 35 cm over the foot, raised at most 25 cm (more: our
      // ground there is not his, his foot left as his game has it, warned); seated, lying, in his cabin or in an aircraft
      // his legs are left as his game has them
      VrVector3 footTargets[2] = { pose.footAt[0], pose.footAt[1] };
      bool feetHeard = pose.hasFeet && finite(pose.footAt[0]) && finite(pose.footAt[1]);
      // 12/11 (user: "the leg still looks doubled, bugged"; the log: "feet put on our ground 35 times by 19 cm on average (most
      // 24 cm), left as his 81 (most 46 cm)" every second, while his game's bones alone put his feet within 1 cm of his in
      // 21 of 24 looks): the ray finds his own character's leg (or something over his foot), not the land; his legs are
      // left exactly as his game's bones put them, never moved to our ground
      bool leftAlone = true || pose.inCraft || pose.legSource == VrLegsSeated || pose.legSource == VrLegsLying || pose.legSource == VrLegsCabin;
      g_legStats.frames++;

      if (feetHeard && leftAlone)
        g_legStats.leftAlone++;

      if (feetHeard && !leftAlone) {
        const float u = VrGameUnitsPerMetre;

        for (uint32_t s = 0; s < 2; s++) {
          VrVector3 from = footTargets[s] + VrVector3 { 0.0f, 0.0f, RemoteFootRayUp * u };
          VrVector3 to   = footTargets[s] - VrVector3 { 0.0f, 0.0f, RemoteFootRayDown * u };
          float share = 1.0f;
          g_remoteLegs.ground[s] = -1e9f;

          if (vrNetRay(from, to, share) == 1 && share < 1.0f) {
            float groundZ = from.z + (to.z - from.z) * share;
            float want = groundZ + RemoteAnkle * scale;
            float under = (want - footTargets[s].z) / u;
            g_remoteLegs.ground[s] = -under;

            if (under > RemoteLegRaiseMost) {
              // 12/11: our ground there is not his: his foot as his game has it
              g_remoteLegs.kept[s] = under;
              g_legStats.feetKept++;
              g_legStats.keptMost = std::max(g_legStats.keptMost, under);

              static double nextSay = 0.0;
              static uint32_t since = 0;
              double nowS = double(GetTickCount()) / 1000.0;
              since++;

              if (nowS >= nextSay) {
                nextSay = nowS + 2.0;
                Logger::warn(str::format("VR: Net: his ", s ? "right" : "left", " foot would be ", int(under * 100.0f),
                  " cm under our ground as his game's bones put it (over ", int(RemoteLegRaiseMost * 100.0f),
                  " cm: our ground there is not his): left as his game has it (", since, " such feet in the last 2 s)"));
                since = 0;
              }
            } else if (under > 0.015f) {
              g_remoteLegs.raised[s] = under;
              footTargets[s].z = want;
              g_legStats.feetMoved++;
              g_legStats.movedSum += under;
              g_legStats.movedMost = std::max(g_legStats.movedMost, under);

              if (under > 0.10f) {
                static double nextSay = 0.0;
                double nowS = double(GetTickCount()) / 1000.0;

                if (nowS >= nextSay) {
                  nextSay = nowS + 2.0;
                  Logger::warn(str::format("VR: Net: his ", s ? "right" : "left", " foot would be ", int(under * 100.0f),
                    " cm under our ground as his game's bones put it: put on it (his leg bent to reach it, the knee his way)"));
                }
              }
            }
          }
        }

        // The pelvis down as far as the nearer foot is out of the legs' reach (at most RemotePelvisDrop)
        float out = 1e9f;

        for (uint32_t s = 0; s < 2; s++) {
          uintptr_t thigh = bone[13 + 3 * s], calf = bone[14 + 3 * s], foot = bone[15 + 3 * s];
          float length = vrLength(position(calf) - position(thigh)) + vrLength(position(foot) - position(calf));
          out = std::min(out, vrLength(footTargets[s] - position(thigh)) - length * 0.98f);
        }

        uintptr_t common = read<uintptr_t>(bone[RemoteBodyFirst], VrGame::ObjectParent);

        if (out > 0.01f * u && out < 1e8f && common && common != root) {
          float drop = std::min(out, RemotePelvisDrop * u);
          remoteSave(common);
          VrVector3 commonAt = position(common) - VrVector3 { 0.0f, 0.0f, drop };
          setWorld(common, rotation(common), &commonAt);
          refresh(common);
          g_remoteLegs.lowered = drop / u;
        }
      }

      // 11/11 (user, the mirror test: "at times the body stretched upwards"; the log: crouched, his eyes 90 cm up, his
      // pelvis 37, the head drawn 108 to 146: the torso upright over a low pelvis): the spine bent forward until the head
      // is no higher than his eyes (at most 80 degrees)
      {
        uintptr_t spine = bone[RemoteBodyFirst + 1];
        uintptr_t headBone = bone[6];
        const float u = VrGameUnitsPerMetre;

        if (spine && headBone && finite(pose.eyes)) {
          VrVector3 from = position(spine);
          VrVector3 v = position(headBone) - from;
          float above = (from.z + v.z) - (pose.eyes.z - 0.08f * u);
          float length = vrLength(v);

          if (above > 0.12f * u && length > 0.2f * u) {
            VrGameRotation facing = rotation(root);
            VrVector3 fwd = { facing.m[0][1], facing.m[1][1], 0.0f };
            float fl = vrLength(fwd);
            fwd = fl > 0.2f ? fwd * (1.0f / fl) : VrVector3 { 0.0f, 1.0f, 0.0f };
            float height = std::max(v.z - above, length * std::cos(80.0f * 3.14159265f / 180.0f));
            float flatNow = std::sqrt(std::max(v.x * v.x + v.y * v.y, 0.0f));
            float flatNew = std::sqrt(std::max(length * length - height * height, 0.0f));
            VrVector3 side = { v.x, v.y, 0.0f };
            side = flatNow > 1e-3f ? side * (1.0f / flatNow) : fwd;
            // its lean kept in its own direction when it already leans forward, else forward
            VrVector3 way = vrDot(side, fwd) > 0.0f ? side : fwd;
            VrVector3 target = way * flatNew + VrVector3 { 0.0f, 0.0f, height };
            VrVector3 a = v * (1.0f / length), b = target * (1.0f / std::max(vrLength(target), 1e-3f));
            float bend = std::acos(std::clamp(vrDot(a, b), -1.0f, 1.0f));

            if (bend > 0.02f) {
              setWorld(spine, turnBetween(a, b) * rotation(spine), nullptr);
              refresh(spine);
            }

            static double nextSay = 0.0;
            double nowS = double(GetTickCount()) / 1000.0;

            if (nowS >= nextSay) {
              nextSay = nowS + 5.0;
              Logger::info(str::format("VR: Body: another player's head drawn ", above / u * 100.0f,
                " cm over his eyes (crouched under an upright torso): his spine bent ", bend * 57.29578f, " degrees forward"));
            }
          }
        }
      }

      // His body's heading, for the elbows and the neck
      VrGameRotation turned = rotation(root);
      VrVector3 ahead = { turned.m[0][1], turned.m[1][1], 0.0f };

      if (vrLength(ahead) > 0.2f)
        angle = std::atan2(ahead.x, ahead.y);

      // 10/11 (the review: his copy's legs another length than his, its feet off the ground or under it): each leg
      // reaches where his foot is, the knee ahead, the foot turned as his
      g_remoteDiag.feetOff = -1.0f;

      if (feetHeard) {
        VrVector3 kneeWay = vrLength(ahead) > 0.2f ? ahead * (1.0f / vrLength(ahead)) : VrVector3 { std::sin(angle), std::cos(angle), 0.0f };
        float most = 0.0f;

        for (uint32_t s = 0; s < 2; s++) {
          uintptr_t thigh = bone[13 + 3 * s], calf = bone[14 + 3 * s], foot = bone[15 + 3 * s];
          // 11/11 remote legs: on our ground (above)
          VrVector3 target = footTargets[s];
          float off = vrLength(position(foot) - target);
          most = std::max(most, off);

          if (off < 0.02f * VrGameUnitsPerMetre || off > 1.0f * VrGameUnitsPerMetre)
            continue;

          VrGameRotation footTurn = rotation(foot);
          // 12/11 (user: "the legs are not in sync"): the knee bent his way (its side of the line from his hip to his foot, as
          // his game's bones have it: a step, a crouch, a knee out), not always ahead
          VrVector3 pole = kneeWay;
          {
            VrVector3 hip = position(thigh), line = position(foot) - hip, bend = position(calf) - hip;
            float ll = vrDot(line, line);

            if (ll > 1e-4f)
              bend = bend - line * (vrDot(bend, line) / ll);

            if (finite(bend) && vrLength(bend) > 0.01f * VrGameUnitsPerMetre)
              pole = bend;
          }

          // (reach: the target clamped to the leg's own length, never stretched)
          reach(thigh, calf, foot, target, pole);
          setWorld(foot, footTurn, nullptr);
          refresh(thigh);
          g_legStats.bent++;

          // 11/11 remote legs: short of it (out of the leg's reach): counted, for the log
          float shortBy = vrLength(position(foot) - target) / VrGameUnitsPerMetre;
          g_remoteLegs.shortBy[s] = shortBy;

          if (shortBy > 0.02f)
            g_remoteLegs.shortCount++;
        }

        g_remoteDiag.feetOff = most / VrGameUnitsPerMetre;
      }

      // 12/11 (user: "the legs are not in sync"): his toes as his game turns them in his feet
      if (pose.hasToes && found->toes[0] && found->toes[1]) {
        for (uint32_t s = 0; s < 2; s++) {
          remoteSave(found->toes[s]);
          write(found->toes[s], VrGame::ObjectLocalRotation, remoteOrthonormal(pose.toe[s]));
          refresh(found->toes[s]);
        }

        g_legStats.withToes++;
      }

      // 11/11 remote legs: what his legs and pelvis became, every 5 s
      {
        static auto nextSay = std::chrono::steady_clock::now();
        auto nowSay = std::chrono::steady_clock::now();

        if (nowSay >= nextSay) {
          nextSay = nowSay + std::chrono::seconds(5);
          auto cm = [] (float m) { return m < -1e8f ? std::string("no ground") : str::format(int(std::lround(m * 100.0f))); };
          Logger::info(str::format("VR: Body: another player's legs: the spine's base brought with his pelvis ", int(g_remoteLegs.spineGap * 100.0f),
            " cm (his copy's animation had it there) | feet heard above our ground L ", cm(g_remoteLegs.ground[0]), " R ", cm(g_remoteLegs.ground[1]),
            " cm, raised onto it L ", int(g_remoteLegs.raised[0] * 100.0f), " R ", int(g_remoteLegs.raised[1] * 100.0f),
            " cm, left as his (our ground over ", int(RemoteLegRaiseMost * 100.0f), " cm off) L ", int(g_remoteLegs.kept[0] * 100.0f), " R ", int(g_remoteLegs.kept[1] * 100.0f),
            " cm | pelvis lowered ", int(g_remoteLegs.lowered * 100.0f), " cm for the legs' reach | legs short of the feet L ", int(g_remoteLegs.shortBy[0] * 100.0f),
            " R ", int(g_remoteLegs.shortBy[1] * 100.0f), " cm (never stretched: clamped ", g_remoteLegs.shortCount, " times so far)", feetHeard ? "" : " | his feet not sent"));
        }

        uint32_t kept = g_remoteLegs.shortCount;
        g_remoteLegs = RemoteLegs();
        g_remoteLegs.shortCount = kept;
      }

      static uint32_t logs = 0;

      if (logs++ < 3)
        Logger::info("VR: Body: another player's character takes his own body's pose (its place, turn, spine and legs)");
    }

    VrVector3 forward = { std::sin(angle), std::cos(angle), 0.0f };
    VrVector3 right   = { forward.y, -forward.x, 0.0f };

    // 10/11: no body of his, in an aircraft: his character's root under his eyes, turned as he looks
    if (!pose.body && pose.placeRoot && finite(pose.rootAt)) {
      VrVector3 flat = { pose.look.x, pose.look.y, 0.0f };

      if (vrLength(flat) > 0.2f) {
        flat = flat * (1.0f / vrLength(flat));
        angle = std::atan2(flat.x, flat.y);
      }

      VrVector3 at = pose.rootAt;
      setWorld(root, frameOf(VrVector3 { std::sin(angle), std::cos(angle), 0.0f }, VrVector3 { 0.0f, 0.0f, 1.0f }), &at);
      refresh(root);
      forward = { std::sin(angle), std::cos(angle), 0.0f };
      right   = { forward.y, -forward.x, 0.0f };
    }

    // His arms reach his hands, the elbows down, out and back as the player's own; 10/11: the right one first, his gun
    // put in it as he holds it, then the left one (on the gun held with both hands: moved as far as his right hand
    // fell short, so it stays on it)
    // 11/11 remote arms: the elbows led by the hands, the bones on their own bend, the wrists' turn on the forearms' twist
    // bones (remoteArm); his right hand holding a gun put where our copy of his gun has its grip (the skeleton's Weapon
    // node in the hand), not where his free hand would be
    VrVector3 rightShort = { };
    // 10/11 (user: "he does not hold it with both hands right"): the gun as placed, for his left hand on it
    bool gunPlaced = false;
    VrGameRotation gunTurn;
    // 10/11: his gun as his game holds it (his left hand's place on it is in its frame), before ours is turned onto his aim
    VrGameRotation gunTurnSent;
    VrVector3 gunWorld = { };
    // 18/11 (vrNetRemoteGunAsHeld): his gun where he sent it (in his heard hand's frame), his hand left as heard
    bool gunAsHeld = false;
    VrVector3 heldGunAt = { };
    VrGameRotation heldGunTurn;
    int gunState = 0;
    uintptr_t gunFound = 0;
    // 11/11 remote arms: for the log
    RemoteArmState& armState = remoteArmState(actor);
    RemoteArmDiag armDiag[2];
    float heardVsDrawn[2] = { -1.0f, -1.0f };
    float gripTurned = -1.0f, gripMoved = -1.0f;
    const VrGameRotation weaponInHand = remoteRows(RemoteWeaponInHand);

    for (uint32_t n = 0; n < 2; n++) {
      uint32_t i = 1 - n;

      if (!pose.has[i] || !finite(pose.hand[i]))
        continue;

      VrVector3 handAt = pose.hand[i];
      bool onGun = false;
      VrGameRotation onGunTurn;
      uintptr_t upper = bone[i], lower = bone[2 + i], wrist = bone[4 + i];
      // 11/11 remote arms: the turn his hand is drawn with (his free hand's as heard, or on his gun)
      bool hasTurn = pose.turned[i];
      VrGameRotation handTurn = hasTurn ? remoteOrthonormal(pose.turn[i]) : rotation(wrist);
      uintptr_t gun = 0;

      if (i == 0 && pose.twoHanded && finite(rightShort))
        handAt = handAt + rightShort;

      // His left hand where he draws it on his gun (on our copy of his gun, as placed in his right hand)
      if (i == 0 && pose.leftOnGun && gunPlaced && finite(pose.leftGunAt)) {
        // (in his gun's frame as he holds it: where his left hand really is)
        VrVector3 onGunAt = gunWorld + gunTurnSent * pose.leftGunAt;

        if (finite(onGunAt)) {
          handAt    = onGunAt;
          onGunTurn = gunTurnSent * remoteOrthonormal(pose.leftGunTurn);
          onGun     = true;
          handTurn  = onGunTurn;
          hasTurn   = true;
        }
      }

      // 10/11: his gun in his right hand as he holds it (the character's Weapon node, under the hand)
      // 11/11 remote arms: placed first where he holds it (his free hand's wrist and the gun on it, as heard), turned onto his
      // aim; his hand then put on its grip (the gun on the Weapon node, the node in the hand as the skeleton has it: the
      // grip in the palm, as his first-person hand holds it), the arm reaching that
      if (i == 1) {
        gunState = pose.weapon ? (pose.turned[1] ? 1 : 3) : 0;

        // 18/11 (user, PvP online: "his gun and hands out of step for me, right in his game"; logs-1811 sync: 99 of 150 looks "gun:
        // none" while his muzzle was heard, his gun then the game's animation's under hands placed by his controllers): no gun
        // pose heard but his aim heard: his gun on the grip of his right hand as drawn here (below), the hands and the gun together
        if (!pose.weapon && pose.aim && pose.turned[1]) {
          uintptr_t byAim = vrFindGameObject(root, "Weapon", SkeletonDepth);

          if (byAim && byAim != wrist) {
            gun = byAim;
            gunFound = byAim;
            remoteSave(gun);
            g_remoteGunByAim++;
          }
        }

        if (pose.weapon && pose.turned[1]) {
          gun = vrFindGameObject(root, "Weapon", SkeletonDepth);
          gunFound = gun;

          if (gun && gun != wrist) {
            VrGameRotation hand = remoteOrthonormal(pose.turn[1]);
            VrVector3 gunAt = pose.hand[1] + hand * pose.weaponAt;
            remoteSave(gun);
            gunTurn     = hand * remoteOrthonormal(pose.weaponTurn);
            gunTurnSent = gunTurn;
            setWorld(gun, gunTurn, &gunAt);

            // 10/11: his body made taller, his gun as large as his
            if (std::fabs(scale - 1.0f) > 0.002f)
              write(gun, VrGame::ObjectLocalScale, read<float>(gun, VrGame::ObjectLocalScale) / scale);

            refresh(gun);

            // 10/11 (user: "the gun's shot still wrong, he still raises it"): turned about the grip until its ProjectileNode's
            // barrel is his aim (vrComputeBarrelDirection, his pose's aimWay); 11/11: not with his left hand on it (the gun
            // drawn as he holds it, the left hand then on it)
            g_remoteDiag.gunFix = -1.0f;

            // 14/11 (user, online: his two-handed gun pointing up): with his left hand on it, measured only (the log: how far
            // his gun as sent is off his aim; d3d9.vrNetTwoHandAim on his side sends it along both hands' line)
            if (pose.aim && finite(pose.aimWay) && vrLength(pose.aimWay) > 0.5f) {
              uintptr_t tip = vrFindGameObject(gun, "ProjectileNode", SkeletonDepth);

              if (!tip)
                tip = vrFindGameObject(gun, VrGame::ProjectileNodeAltName, SkeletonDepth);

              float u = VrGameUnitsPerMetre;
              g_remoteDiag.gunTip = tip != 0;

              if (tip) {
                VrVector3 barrel = vrComputeBarrelDirection(rotation(tip));
                float lb = vrLength(barrel);

                if (lb > 0.5f) {
                  VrVector3 a = barrel * (1.0f / lb), b = pose.aimWay * (1.0f / vrLength(pose.aimWay));
                  float angle = std::acos(std::clamp(vrDot(a, b), -1.0f, 1.0f));
                  g_remoteDiag.gunFix = angle * 57.29578f;
                  g_remoteDiag.gunTipLong = vrLength(position(tip) - gunAt) / u;
                  g_remoteDiag.gunMuzzleLong = finite(pose.muzzle) ? vrLength(pose.muzzle - gunAt) / u : 0.0f;

                  if (!pose.leftOnGun && angle > 0.01f && angle < 3.0f)
                    gunTurn = turnBetween(a, b) * gunTurn;
                }
              }
            }

            // The hand on the gun's grip
            VrGameRotation gripTurn = gunTurn * vrTranspose(weaponInHand);
            VrVector3 gripAt = gunAt - gripTurn * RemoteWeaponInHandAt;

            if (finite(gripAt)) {
              gripTurned = remoteTurnApart(hand, gripTurn);
              gripMoved  = vrLength(gripAt - pose.hand[1]) / VrGameUnitsPerMetre;

              // 18/11 (user, PvP online: "his gun and hands in wrong frames for me, right in his game"; logs-1811 sync: his right
              // hand drawn 13-23 degrees (one hand) and up to 60 (both hands) off the hand he sent, to sit on our copy's grip):
              // his hand as heard, his gun as he sent it in that hand's frame
              if (g_remoteGunAsHeld && finite(gunAt)) {
                gunAsHeld   = true;
                heldGunAt   = gunAt;
                heldGunTurn = gunTurn;
              } else {
                handAt   = gripAt;
                handTurn = gripTurn;
                hasTurn  = true;
              }
            } else {
              gun = 0;
            }
          }
        }
      }

      VrVector3 heardAt = handAt;
      // 11/11: his Pip-Boy open, the left arm raised to it: the elbow out and down, not back
      VrVector3 outward  = right * (i ? 1.0f : -1.0f);
      VrVector3 pole     = pose.pipBoy && i == 0 ? VrVector3 { 0.0f, 0.0f, -1.0f } + outward * 0.8f
                                                 : VrVector3 { 0.0f, 0.0f, -1.0f } + outward * ElbowOut - forward * ElbowBack;
      VrVector3 shoulder = position(upper);
      float length   = vrLength(position(lower) - shoulder) + vrLength(position(wrist) - position(lower));
      float distance = vrLength(handAt - shoulder);
      g_remoteDiag.shoulder[i] = shoulder;
      g_remoteDiag.target[i]   = handAt;
      g_remoteDiag.reach[i]    = length > 1.0f ? distance / length : 0.0f;
      g_remoteDiag.onGun[i]    = onGun;

      // 11/11 (user, a print: his friend at the Pip-Boy, the left arm straight across his face; the log: hands 30 cm before
      // his eyes at their height, reach 1.07-1.24): his body stands behind his eyes, his hands where they are; as his own
      // body does (ShoulderReach), the shoulder goes towards the hand first, so the elbow bends
      g_remoteDiag.slid[i] = 0.0f;

      if (pose.pipBoy && length > 1.0f && distance > length * RemotePipBoyReach) {
        float slide = std::min(distance - length * RemotePipBoyReach, RemoteShoulderSlide * VrGameUnitsPerMetre);
        VrVector3 moved = shoulder + unit(handAt - shoulder, forward) * slide;
        setWorld(upper, rotation(upper), &moved);
        refresh(upper);
        shoulder = moved;
        distance = vrLength(handAt - shoulder);
        g_remoteDiag.slid[i] = slide / VrGameUnitsPerMetre;
      }

      // 11/11 (user: "my friend's character bugged many times"; the log: 22 of 123 looks with an arm stretched 1.3 to 1.8
      // times its length, his hands 60-80 cm aside or behind his body): his arm reaches at most 8 % past its length; a hand
      // heard further is reached toward, not stretched to
      if (length > 1.0f && distance > length * 1.08f) {
        handAt   = shoulder + (handAt - shoulder) * (length * 1.08f / distance);
        distance = length * 1.08f;

        static uint32_t clamps = 0;

        if ((clamps++ % 200) == 0)
          Logger::info(str::format("VR: Body: another player's hand heard ", g_remoteDiag.reach[i], " times his arm's length away: reached toward (",
            clamps, " so far)"));
      }

      if (length > 1.0f && distance > length * 0.97f)
        stretch(upper, lower, wrist, std::min(distance / (length * 0.97f), RemoteStretch));

      // 11/11 remote arms: bent as our own arms are (remoteArm), the hand then turned as his
      remoteArm(*found, i, handAt, hasTurn ? &handTurn : nullptr, pole, armState, armDiag[i]);

      if (hasTurn) {
        setWorld(wrist, handTurn, nullptr);
        refresh(wrist);
      }

      if (pose.turned[i])
        heardVsDrawn[i] = remoteTurnApart(remoteOrthonormal(pose.turn[i]), rotation(wrist));

      // 10/11: his gun in his right hand as he holds it; 11/11 remote arms: in the hand as drawn (its grip in the palm, the
      // hand where the arm reached)
      if (i == 1) {
        rightShort = position(wrist) - heardAt;

        if (gun) {
          VrVector3 gunAt = position(wrist) + rotation(wrist) * RemoteWeaponInHandAt;
          gunTurn   = rotation(wrist) * weaponInHand;

          // 18/11: as he holds it (his hand as heard): his gun where he sent it, moved with his drawn wrist where the arm reached
          if (gunAsHeld) {
            VrVector3 reachShift = position(wrist) - heardAt;
            gunAt   = heldGunAt + (vrLength(reachShift) < 0.3f * VrGameUnitsPerMetre ? reachShift : VrVector3 { });
            gunTurn = heldGunTurn;
            g_remoteGunHeldFrames++;
          }
          gunWorld  = gunAt;
          gunPlaced = true;
          gunState  = 2;
          setWorld(gun, gunTurn, &gunAt);
          refresh(gun);
          g_remoteDiag.gun = gunAt;

          // With his left hand on it, the gun as he holds it is the one his left hand's place is in
          if (pose.leftOnGun)
            gunTurnSent = gunTurn;

          // 10/11 (user: "his muzzle flash is off, where the gun was before"): the game hangs his flash with the barrel
          // as it animates his gun, not under it; for our eyes it goes on the tip of the gun drawn in his hand (put back
          // with the rest after)
          {
            uintptr_t tip = vrFindGameObject(gun, "ProjectileNode", SkeletonDepth);
            uintptr_t process = VrGameMemory::readable(actor, VrGame::ActorProcess + sizeof(uintptr_t)) ? read<uintptr_t>(actor, VrGame::ActorProcess) : 0;
            uintptr_t flash = process && VrGameMemory::readable(process, VrGame::ProcessMuzzleFlash + sizeof(uintptr_t))
                           && read<uintptr_t>(process, 0) == VrGame::HighProcessVtable ? read<uintptr_t>(process, VrGame::ProcessMuzzleFlash) : 0;
            uintptr_t node = flash && VrGameMemory::readable(flash, VrGame::MuzzleFlashNode + sizeof(uintptr_t)) ? read<uintptr_t>(flash, VrGame::MuzzleFlashNode) : 0;
            uintptr_t under = node ? read<uintptr_t>(node, VrGame::ObjectParent) : 0;
            g_remoteDiag.flash = node ? (under ? (tip ? 2 : 1) : 3) : 0;

            // 10/11 (the review: moved, its particles stayed where the game made them): the game's hidden, a copy hung on
            // the tip of the gun drawn in his hand (as our own gun's), shown while the game shows its own
            if (tip && node && under && node != tip && vrRemoteMuzzleFlash(actor, tip)) {
              g_remoteDiag.flash = 2;
              g_remoteDiag.flashMoved = vrLength(position(tip) - position(node)) / VrGameUnitsPerMetre;
            }
          }

          static uint32_t gunLogs = 0;

          if (gunLogs++ < 3)
            Logger::info(std::string("VR: Body: another player's gun put in his hand as he holds it, the hand on its grip") + (pose.twoHanded ? " (with both hands)" : ""));
        }
      }

      // 10/11: his fingers as his controller's
      if (pose.curled[i]) {
        for (uint32_t f = 0; f < found->fingerCount; f++) {
          const RemoteFinger& finger = found->fingers[f];

          if (finger.hand != i)
            continue;

          VrHand side = i ? VrHand::Right : VrHand::Left;
          VrGameRotation local = vrPoseFingerBone(finger.index, side, pose.curls[i]);

          // 11/11 remote arms (a print: the fingers bent oddly): the poses are the first-person skeleton's, whose fingers
          // hang from their palm bones (Bip01 L Hand01..04); the third-person one has none, its fingers hang from the hand
          // itself (their rest exactly the palm bone's turn times the finger's, both skeleton.nif read): the palm bone's
          // pose taken in (the bone before each finger's first in vr_hand_fingers.cpp's list)
          bool base = finger.index == 4 || finger.index == 8 || finger.index == 12 || finger.index == 16;

          if (base && read<uintptr_t>(finger.node, VrGame::ObjectParent) == wrist)
            local = vrPoseFingerBone(finger.index - 1, side, pose.curls[i]) * local;

          remoteSave(finger.node);
          write(finger.node, VrGame::ObjectLocalRotation, local);
        }

        refresh(wrist);
      }

    }

    // 12/11 (user, co-op: "the place I set, for my friend too"): his Pip-Boy where he has it, once his arms are posed
    remotePipBoy(actor, root, bone[4], pose);

    // 11/11 remote arms: what the wrists and the gun became, every 5 s
    {
      static auto nextSay = std::chrono::steady_clock::now();
      auto nowSay = std::chrono::steady_clock::now();

      if (nowSay >= nextSay && (armDiag[0].done || armDiag[1].done)) {
        nextSay = nowSay + std::chrono::seconds(5);
        auto deg = [] (float v) { return v < 0.0f ? std::string("-") : str::format(int(v + 0.5f)); };
        struct ByAimReset { ~ByAimReset() { g_remoteGunByAim = 0; g_remoteGunHeldFrames = 0; } } byAimReset;
        Logger::info(str::format("VR: Body: another player's wrists: heard turn vs drawn turn L ", deg(heardVsDrawn[0]), " R ", deg(heardVsDrawn[1]),
          " deg | wrung on the forearm L ", int(armDiag[0].wrung), " R ", int(armDiag[1].wrung), " deg (twist bones ",
          found->twists[0][1] ? "L" : "-", found->twists[1][1] ? "R" : "-", ", up to 90; the whole arm took L ", int(armDiag[0].onArm), " R ", int(armDiag[1].onArm),
          ") | wrists bent L ", int(armDiag[0].bent), " R ", int(armDiag[1].bent), " deg | elbows led by the hands L ", int(armDiag[0].led * 100.0f),
          "% R ", int(armDiag[1].led * 100.0f), "% | gun placed by his aim (no gun pose heard) ", g_remoteGunByAim, " frames, as he holds it (his hand as heard) ",
          g_remoteGunHeldFrames, " frames in 5 s | gun: ",
          gunPlaced ? str::format("the right hand on its grip, ", deg(gripTurned), " deg and ",
          int(gripMoved * 100.0f), " cm from the free hand he sent; barrel ", pose.leftOnGun ? "(as he holds it, not turned) " : "turned ",
          g_remoteDiag.gunFix < 0.0f ? std::string("-") : str::format(g_remoteDiag.gunFix), pose.leftOnGun ? " deg off his aim" : " deg onto his aim",
          pose.leftOnGun ? "; his left hand on it" : "") : std::string(gunState == 0 ? "none" : "not placed")));
      }
    }

    // 10/11 (user: "his gun still where the game has it"): what became of his gun here, said when it changes
    {
      static int said = -1;
      static uint32_t sayings = 0;
      int state = gunState * 2 + (pose.leftOnGun ? 1 : 0);

      if (state != said && sayings < 60) {
        said = state;
        sayings++;
        uintptr_t parent = gunFound ? read<uintptr_t>(gunFound, VrGame::ObjectParent) : 0;
        const char* parentName = parent ? read<const char*>(parent, VrGame::ObjectName) : nullptr;

        if (parentName && !VrGameMemory::readable(reinterpret_cast<uintptr_t>(parentName), 4))
          parentName = nullptr;

        static const char* const States[] = {
          "none in his pose (holstered, or his game did not send it)", "his gun heard, but no Weapon node on his character",
          "put in his hand as he holds it", "his gun heard, his right hand without its turn",
        };
        Logger::info(str::format("VR: Body: another player's gun: ", States[gunState],
          gunState == 2 ? str::format(" (the node under '", parentName ? parentName : "?", "')") : std::string(),
          pose.twoHanded ? (pose.leftOnGun ? ", both hands: his left one on it as he draws it" : ", both hands: his left hand's place not sent") : ""));
      }
    }

    // His head as his headset, within a neck's reach of his character's heading
    uintptr_t head = bone[6];

    // 11/11 remote head (user: "the other's headset, his head must turn for real, one looking at the other"): the head was
    // turned as his look ON TOP of the turn it already had from his copy's animation and his leaning spine
    // (frameOf(look) * (body^T * head as it was)): his face off his look by however the animation tilted the head (an aim,
    // an idle glance) and by his torso's lean. Now his face exactly his look (yaw, pitch, roll within a neck's limits),
    // from the head bone's own turn in a face (the skeleton's bind pose), the neck's top taking a share of it
    if (finite(pose.look) && vrLength(pose.look) > 1e-3f) {
      const VrVector3 Z = { 0.0f, 0.0f, 1.0f };
      VrVector3 look = unit(pose.look, forward);
      float pitch = std::clamp(std::asin(std::clamp(look.z, -1.0f, 1.0f)), -RemotePitchMax, RemotePitchMax);
      float turn  = std::clamp(std::remainder(std::atan2(look.x, look.y) - angle, 6.2831853f), -RemoteYawMax, RemoteYawMax);
      float yaw   = angle + turn;
      VrVector3 ahead = { std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), std::sin(pitch) };
      // His head's roll about his look, within RemoteRollMax
      VrVector3 level = unit(Z - ahead * vrDot(Z, ahead), unit(VrVector3 { -ahead.x, -ahead.y, 0.0f }, forward));
      VrVector3 upHeard = unit(pose.up - ahead * vrDot(pose.up, ahead), level);
      float roll = std::atan2(vrDot(cross(level, upHeard), ahead), vrDot(level, upHeard));
      float rollKept = std::isfinite(roll) ? std::clamp(roll, -RemoteRollMax, RemoteRollMax) : 0.0f;
      VrVector3 upWay = level * std::cos(rollKept) + cross(ahead, level) * std::sin(rollKept);
      const VrGameRotation headInFace = remoteRows(RemoteHeadInFace);
      VrGameRotation wanted = frameOf(ahead, upWay) * headInFace;
      VrGameRotation was = rotation(head);
      // The old way's face, for the log
      VrGameRotation oldWay = frameOf(ahead, unit(pose.up, Z)) * (vrTranspose(frameOf(forward, Z)) * was);
      float neckShared = 0.0f;

      // The neck's top a share of the turn (Neck1: only the head under it)
      uintptr_t neck = read<uintptr_t>(head, VrGame::ObjectParent);
      const char* neckName = neck ? name(neck) : nullptr;

      if (neckName && VrGameMemory::readable(reinterpret_cast<uintptr_t>(neckName), 12) && !std::strcmp(neckName, "Bip01 Neck1")) {
        VrGameRotation delta = wanted * vrTranspose(was);
        float c = std::clamp((delta.m[0][0] + delta.m[1][1] + delta.m[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f);
        float a = std::acos(c);
        VrVector3 axis = { delta.m[2][1] - delta.m[1][2], delta.m[0][2] - delta.m[2][0], delta.m[1][0] - delta.m[0][1] };
        float al = vrLength(axis);

        if (a > 0.01f && a < 3.0f && al > 1e-4f) {
          remoteSave(neck);
          setWorld(neck, remoteAxisTurn(axis * (1.0f / al), a * RemoteNeckShare) * rotation(neck), nullptr);
          refresh(neck);
          neckShared = a * RemoteNeckShare * 57.29578f;
        }
      }

      setWorld(head, wanted, nullptr);
      refresh(head);

      // His look heard against his face drawn, every 5 s
      {
        static auto nextSay = std::chrono::steady_clock::now();
        auto nowSay = std::chrono::steady_clock::now();

        if (nowSay >= nextSay) {
          nextSay = nowSay + std::chrono::seconds(5);
          VrVector3 heardWay = unit(pose.look, forward);
          auto faceOf = [&headInFace] (const VrGameRotation& h) {
            VrGameRotation face = h * vrTranspose(headInFace);
            return VrVector3 { face.m[0][0], face.m[1][0], face.m[2][0] };
          };
          auto apart = [] (const VrVector3& a, const VrVector3& b) {
            return std::acos(std::clamp(vrDot(unit(a, b), unit(b, a)), -1.0f, 1.0f)) * 57.29578f;
          };
          VrGameRotation face = rotation(head) * vrTranspose(headInFace);
          VrVector3 eyesDrawn = position(head) + face * RemoteEyesFromHead;
          const float u = VrGameUnitsPerMetre;
          Logger::info(str::format("VR: Body: another player's head: heard look vs drawn face ", int(apart(heardWay, faceOf(rotation(head))) + 0.5f),
            " deg (the old way's face ", int(apart(heardWay, faceOf(oldWay)) + 0.5f), " deg off; its turn from his body's heading ",
            int(turn * 57.29578f), ", pitch ", int(pitch * 57.29578f), ", roll heard ", int(roll * 57.29578f), " kept ", int(rollKept * 57.29578f),
            " deg; the neck's top took ", int(neckShared), ") | eyes drawn about ", int(vrLength(eyesDrawn - pose.eyes) / u * 100.0f),
            " cm from his heard eyes (", int((eyesDrawn.z - pose.eyes.z) / u * 100.0f), " up)"));
        }
      }
    }

    // 10/11 (user: "always logs, in co-op, for you to find what to better"): what was heard and what was drawn, every 5 s,
    // in cm from his body's root along his heading (forward, right, up)
    {
      static auto next = std::chrono::steady_clock::now();
      auto now = std::chrono::steady_clock::now();

      if (now >= next) {
        next = now + std::chrono::seconds(5);
        VrVector3 base = position(root);
        float u = VrGameUnitsPerMetre;
        auto at = [&] (const VrVector3& p) {
          VrVector3 v = (p - base) * (100.0f / u);
          return str::format(int(vrDot(v, forward)), " ", int(vrDot(v, right)), " ", int(v.z));
        };

        Logger::info(str::format("VR: Body diag, another player (cm from his root: forward right up): scale ", scale,
          " | eyes heard ", at(pose.eyes), " | head drawn ", at(position(bone[6])),
          " | shoulders L ", at(g_remoteDiag.shoulder[0]), " R ", at(g_remoteDiag.shoulder[1]),
          " | hands heard L ", pose.has[0] ? at(pose.hand[0]) : std::string("-"), " R ", pose.has[1] ? at(pose.hand[1]) : std::string("-"),
          " | aimed at L ", at(g_remoteDiag.target[0]), g_remoteDiag.onGun[0] ? " (on the gun)" : "", " R ", at(g_remoteDiag.target[1]),
          " | wrists drawn L ", at(position(bone[4])), " R ", at(position(bone[5])),
          " | reach (of the arm's length) L ", g_remoteDiag.reach[0], " R ", g_remoteDiag.reach[1],
          " | gun ", gunState == 2 ? at(g_remoteDiag.gun) : std::string("not placed"), pose.twoHanded ? " (both hands)" : "",
          " | his muzzle ", pose.aim ? at(pose.muzzle) : std::string("not heard"),
          " | his flash ", g_remoteDiag.flash == 2 ? str::format("a copy on our gun's tip (the game's was ", g_remoteDiag.flashMoved, " m off, hidden)") : g_remoteDiag.flash == 1 ? std::string("there, no tip")
                         : g_remoteDiag.flash == 3 ? std::string("not hung") : std::string("none"),
          " | gun turned onto it ", g_remoteDiag.gunFix, " deg (tip ", g_remoteDiag.gunTip ? "found" : "not found", ", grip to tip ",
          int(g_remoteDiag.gunTipLong * 100.0f), " cm here, to his muzzle ", int(g_remoteDiag.gunMuzzleLong * 100.0f), " cm)",
          " | pelvis ", pose.hasPelvis ? at(pose.bodyPelvis) : std::string("-"), " | body ", pose.body ? 1 : 0,
          " | his character's fade ", g_remoteDiag.fade < 0.0f ? std::string("none") : str::format(int(g_remoteDiag.fade * 100.0f), "% (drawn full)"),
          " flags ", std::hex, g_remoteDiag.flags, std::dec,
          " | Pip-Boy ", pose.pipBoy ? "open" : "closed", " (shoulders slid L ", int(g_remoteDiag.slid[0] * 100.0f), " R ", int(g_remoteDiag.slid[1] * 100.0f),
          " cm) | his light ", pose.pipLight ? "on" : "off", " | fingers L ", pose.curled[0] ? 1 : 0, " R ", pose.curled[1] ? 1 : 0,
          " | feet ", g_remoteDiag.feetOff >= 0.0f ? str::format(int(g_remoteDiag.feetOff * 100.0f), " cm off before the legs reached his") : std::string("not sent")));
      }
    }

    g_remoteDiag = RemoteDiag();

    // 17/11 (user: "see my friend perfectly"): what his hand holds besides the gun in his right hand, as a model copy in that hand's frame (a gun in his left
    // hand: his character's own gun, in his right hand, is made tiny meanwhile); left out again after the eyes (vrRemoteBodyRestore)
    if (pose.propKind && pose.propHand < 2 && pose.has[pose.propHand] && pose.turned[pose.propHand] && finite(pose.hand[pose.propHand]) && pose.propPath[0]) {
      VrGameRotation handFrame = remoteOrthonormal(pose.turn[pose.propHand]);
      static const char* const Labels[] = { "", "his gun in his left hand", "the item in his hand", "the magazine in his hand", "the flag in his hand" };
      vrPropRemotePlace(actor, pose.propKind, pose.propPath, pose.propPart, pose.propHand, handFrame * pose.propTurn, pose.hand[pose.propHand] + handFrame * pose.propAt, Labels[pose.propKind]);

      if (pose.propKind == 1) {
        if (uintptr_t ownGun = vrFindGameObject(root, "Weapon", SkeletonDepth)) {
          remoteSave(ownGun);
          write(ownGun, VrGame::ObjectLocalScale, 0.001f);
          refresh(ownGun);
        }
      }
    }

    // 17/11 (user: the other player sees our second gun): a copy of its model in his hand's frame (left out again after the eyes, vrRemoteBodyRestore)
    if (pose.offhand && pose.offHand < 2 && pose.has[pose.offHand] && pose.turned[pose.offHand] && finite(pose.hand[pose.offHand])) {
      VrGameRotation handFrame = remoteOrthonormal(pose.turn[pose.offHand]);
      vrOffhandRemotePlace(actor, pose.offForm, pose.offHand, handFrame * pose.offTurn, pose.hand[pose.offHand] + handFrame * pose.offAt);
    }

    // 13/11 (co-op PvP): a hit's flinch, his lost limbs, his bones as drawn kept for the hits (vr_pvp_hits.cpp)
    vrPvpRemoteDrawn(actor, root, VrPvpPoseHooks { [] (uintptr_t n) { remoteSave(n); }, [] (uintptr_t n) { refresh(n); } });

    // Put back from its root; its bounds where it is drawn, half a metre larger (his arms reach out)
    g_remoteRefresh.push_back(root);
    g_manualRefresh = false;
    carryBounds(root, position(root) - rootWas, 0.5f * VrGameUnitsPerMetre);
  }


  void vrRemoteMuzzleFlashesHidden();

  bool vrBodySkeletonAway() {
    return g_strayHidden;
  }


  namespace { float g_diagYawOff = 0.0f; }

  void vrBodyNoteYawOff(float off) {
    g_diagYawOff = off;
  }


  float vrBodyYawOffHead() {
    return g_diagYawOff;
  }


  bool vrBodyInPilotSeat() {
    return g_hasPilotSeat;
  }


  bool vrRemoteBodyHideWhole(uintptr_t actor) {
    if (!actor || !VrGameMemory::readable(actor, RefRenderState + sizeof(uintptr_t)))
      return false;

    uintptr_t state = read<uintptr_t>(actor, RefRenderState);
    uintptr_t root  = state && VrGameMemory::readable(state, RenderStateRoot + sizeof(uintptr_t)) ? read<uintptr_t>(state, RenderStateRoot) : 0;

    if (!root || !VrGameMemory::readable(root, VrGame::ObjectLocalScale + sizeof(float)) || (read<uint32_t>(root, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled))
      return false;

    remoteSave(root);
    write<float>(root, VrGame::ObjectLocalScale, 0.001f);
    // 11/11 (a print: his head and gun seen in his BT): culled too, put back by vrRemoteBodyRestore
    g_remoteHiddenFlags.push_back({ root, read<uint32_t>(root, VrGame::ObjectFlags) });
    write<uint32_t>(root, VrGame::ObjectFlags, read<uint32_t>(root, VrGame::ObjectFlags) | VrGame::ObjectFlagAppCulled);
    g_manualRefresh = true;
    refresh(root);
    g_manualRefresh = false;
    g_remoteRefresh.push_back(root);
    return true;
  }


  void vrBodyRemotePipFix(bool on) {
    g_remotePipFix = on;
  }


  void vrBodyRideFix(bool on) {
    g_remoteRideFix = on;
  }


  void vrBodyRemoteGunAsHeld(bool on) {
    g_remoteGunAsHeld = on;
    Logger::info(on ? "VR: Body: another player's gun as he holds it (d3d9.vrNetRemoteGunAsHeld): his right hand as heard, his gun where he sent it"
                    : "VR: Body: another player's gun (d3d9.vrNetRemoteGunAsHeld=False): his right hand turned onto our copy's grip, as before");
  }


  void vrRemoteBodyRestore() {
    // 17/11: his second gun's copy out again (a pose not heard or not posed next frame leaves it out)
    vrOffhandRemoteHide();

    // 10/11 (the review: a copy left lit when his posing stopped mid-flash): hidden till posed again
    vrRemoteMuzzleFlashesHidden();

    for (const auto& hidden : g_remoteHiddenFlags) {
      if (VrGameMemory::readable(hidden.first, VrGame::ObjectFlags + sizeof(uint32_t)))
        write<uint32_t>(hidden.first, VrGame::ObjectFlags, hidden.second);
    }

    g_remoteHiddenFlags.clear();

    for (auto saved = g_remoteSaved.rbegin(); saved != g_remoteSaved.rend(); ++saved) {
      write(saved->node, VrGame::ObjectLocalRotation, saved->rotation);
      write(saved->node, VrGame::ObjectLocalTranslation, saved->translation);
      write(saved->node, VrGame::ObjectLocalScale, saved->scale);
    }

    g_manualRefresh = true;

    for (uintptr_t node : g_remoteRefresh)
      refresh(node);

    g_manualRefresh = false;

    for (const auto& kept : g_remoteCollisions)
      write<uintptr_t>(kept.first, VrGame::ObjectCollision, kept.second);

    for (const RemoteFade& fade : g_remoteFades) {
      if (VrGameMemory::readable(fade.node, 0xC0)) {
        write<float>(fade.node, 0xB4, fade.last);
        write<float>(fade.node, 0xB8, fade.now);
      }
    }

    g_remoteFades.clear();

    for (auto kept = g_remoteBounds.rbegin(); kept != g_remoteBounds.rend(); ++kept) {
      if (VrGameMemory::readable(kept->at, sizeof(kept->data)))
        std::memcpy(reinterpret_cast<void*>(kept->at), kept->data, sizeof(kept->data));
    }

    g_remoteBounds.clear();

    g_remoteSaved.clear();
    g_remoteRefresh.clear();
    g_remoteCollisions.clear();
  }


  uint32_t vrBoneNameHash(const char* name) {
    uint32_t hash = 2166136261u;

    for (size_t i = 0; name && name[i] && i < 64; i++)
      hash = (hash ^ uint8_t(name[i])) * 16777619u;

    return hash;
  }


  namespace {

    uintptr_t npcRoot(uintptr_t actor) {
      if (!actor || !VrGameMemory::readable(actor, RefRenderState + sizeof(uintptr_t)))
        return 0;

      uintptr_t state = read<uintptr_t>(actor, RefRenderState);
      return state && VrGameMemory::readable(state, RenderStateRoot + sizeof(uintptr_t)) ? read<uintptr_t>(state, RenderStateRoot) : 0;
    }

  }


  uint32_t vrNpcBonesRead(uintptr_t actor, uint32_t most, uint32_t* hashes, VrGameRotation* turns, VrVector3* places) {
    uintptr_t root = npcRoot(actor);

    if (!root)
      return 0;

    uint32_t count = 0;

    vrVisitGameObjects(root, SkeletonDepth, [&] (uintptr_t node, uint32_t) {
      if (count >= most || !read<uintptr_t>(node, VrGame::ObjectCollision))
        return;

      const char* name = read<const char*>(node, VrGame::ObjectName);

      if (!name || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 4))
        return;

      hashes[count] = vrBoneNameHash(name);
      turns[count]  = rotation(node);
      places[count] = position(node);

      if (finite(places[count]))
        count++;
    });

    return count;
  }


  void vrRemoteNpcPose(uintptr_t actor, uint32_t count, const uint32_t* hashes, const VrGameRotation* turns, const VrVector3* places,
                       float weight) {
    uintptr_t root = npcRoot(actor);
    weight = std::clamp(std::isfinite(weight) ? weight : 1.0f, 0.0f, 1.0f);

    if (weight <= 0.001f || !root || !count || (read<uint32_t>(root, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled))
      return;

    // His bones here, by their names (found again every frame: his model may be made again)
    constexpr uint32_t Most = 32;
    uintptr_t nodes[Most] = { };
    uint32_t wanted = std::min(count, Most);

    vrVisitGameObjects(root, SkeletonDepth, [&] (uintptr_t node, uint32_t) {
      const char* name = read<const char*>(node, VrGame::ObjectName);

      if (!name || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 4))
        return;

      uint32_t hash = vrBoneNameHash(name);

      for (uint32_t i = 0; i < wanted; i++) {
        if (!nodes[i] && hashes[i] == hash)
          nodes[i] = node;
      }
    });

    g_manualRefresh = true;
    uintptr_t first = 0;
    VrVector3 firstWas = { };

    for (uint32_t i = 0; i < wanted && !first; i++) {
      if (nodes[i]) {
        first = nodes[i];
        firstWas = position(first);
      }
    }

    // Parents first (as read there): each placed and turned in the world, its children with it
    for (uint32_t i = 0; i < wanted; i++) {
      if (!nodes[i] || !finite(places[i]))
        continue;

      remoteSave(nodes[i]);
      VrVector3 at = places[i];
      VrGameRotation turn = remoteOrthonormal(turns[i]);

      // 10/11: eased in and out over the game's own pose (here, its parents already his)
      if (weight < 0.999f) {
        VrVector3 was = position(nodes[i]);
        VrQuaternion from = vrQuaternionFromGameRotation(rotation(nodes[i]));
        VrQuaternion to   = vrQuaternionFromGameRotation(turn);

        if (finite(was)) {
          at   = was + (at - was) * weight;
          turn = remoteOrthonormal(vrGameRotationFromQuaternion(vrSlerp(from, to, weight)));
        }
      }

      // 10/11 (user: "lying on the ground, over a hole, the character stretches like dough"): each bone placed at its own
      // place (eased apart between two packets, or a pose's bones out of line) changed the lengths between them; only the
      // first (his pelvis or root) placed, the others turned on their parents (their lengths the model's own)
      setWorld(nodes[i], turn, nodes[i] == first ? &at : nullptr);
      refresh(nodes[i]);
    }

    // 13/11 (co-op PvP): another player down, posed bone by bone: his lost limbs too (vr_pvp_hits.cpp; NPCs: nothing)
    vrPvpRemoteDrawn(actor, root, VrPvpPoseHooks { [] (uintptr_t n) { remoteSave(n); }, [] (uintptr_t n) { refresh(n); } });

    g_remoteRefresh.push_back(root);
    g_manualRefresh = false;

    // Its bounds where it is drawn (a ragdoll spreads further)
    if (first)
      carryBounds(root, position(first) - firstWas, 1.0f * VrGameUnitsPerMetre);
  }


  void vrRemoteBodyForget() {
    g_remoteBounds.clear();
    g_remoteSaved.clear();
    g_remoteRefresh.clear();
    g_remoteCollisions.clear();

    for (RemoteBones& known : g_remoteBones)
      known = RemoteBones();
  }
}
