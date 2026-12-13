// 29/11 (user: the Halo Warthog in VR "like our planes and helicopters"; stage 1 = diagnostic only): see vr_warthog_diag.h.
// Nothing here changes the game: the functions below only read (GetFormFromMod, AuxVarGet*, IsControlPressed...).
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <atomic>
#include <functional>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_body_match.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_nvse.h"
#include "vr_controller_pad.h"
#include "vr_warthog_diag.h"
#include "vr_car_model.h"
#include "vr_own_car.h"
#include "vr_drivables.h"
#include "vr_fsr.h"
#include "vr_options_menu.h"
#include "vr_ride_comfort.h"
#include "vr_door_gun.h"   // 04/12: the Vertibird's door gun's hands (vrWarthogHandPin)

namespace dxvk {

  // vr_gamepad_hook.cpp: the gamepad state handed to the game while the VR controllers are in use
  bool vrGamepadReportedState(VrPadState& pad);
  // vr_gamepad_hook.cpp (29/11 stage 2): while on, the state handed to the game also goes into JIP LN's own gamepad copy
  void vrGamepadMirrorToJip(bool on);
  // vr_gamepad_hook.cpp (29/11 stage 3): seated in the Warthog, the pad's RT / LT (and RB) from these instead of our actions
  void vrGamepadWarthogTriggers(bool on, bool right, bool left, bool rightShoulder);
  // vr_gamepad_hook.cpp (29/11 stage 5): the wheel held, its steering as the left stick's X
  void vrGamepadWarthogStick(bool on, float x);
  // vr_gamepad_hook.cpp (29/11 stage 17): the boost (X) / handbrake (Y) buttons added to the pad while driving the Warthog
  void vrGamepadWarthogButtons(bool on, uint16_t set);
  // stage 28: other vehicles (item 14), the co-op peers (item 6), the vehicle menu's scripts compiled ahead (item 9)
  bool vrAircraftPiloting();
  bool vrTitanModeActive();
  bool vrCreatureRiding();
  bool vrNetIsPeerCharacter(uintptr_t actor);
  bool vrVehicleMenuPrecompileStep();

  namespace {

    constexpr float NearMetres = 15.0f;
    float Every = 0.5f;   // stage 28: ~2 Hz (d3d9.vrWarthogDiagEvery; was 0.25 s = 28 % of the 944c log)
    constexpr float SameKeep   = 2.0f;    // an unchanged line again after this long
    // stage 28 (fnvvr-aviao/scripts/patch_warthog_stage28.py; fnv-re/veiculos-bugs-revisao.md): the scripts compiled ahead, one a frame
    void wqEnsure_seat();
    void wqEnsure_ownBody();
    void wqEnsure_quickExit();
    void wqEnsure_key();
    void wqEnsure_idleStop();
    void wqEnsure_aim();
    void wqEnsure_donut();
    void wqEnsure_air();
    void wqEnsure_ram();
    void wqEnsure_crest();
    void wqEnsure_dd();
    void wqEnsure_release();
    void wqEnsure_noTurret();
    void wqPrecompileStep(float dt);
    void glideLeakJob();
    void idleStopIfWarthog(const char* why);
    uintptr_t reference3D(uintptr_t reference);
    bool  g_nodeGuardOn = true;      // d3d9.vrWarthogNodeGuard (item 1)
    bool  g_leakProofOn = true;      // d3d9.vrWarthogGlideLeakProof (item 2)
    bool  g_glideRestoreOn = false;  // d3d9.vrWarthogGlideRestore (item 2)
    bool  g_ownResendOn = true;      // d3d9.vrWarthogOwnBodyResend (item 3)
    bool  g_loadResetOn = true;      // d3d9.vrWarthogLoadReset (item 4)
    bool  g_standRestOn = true;      // d3d9.vrWarthogSkeletonStandOnly (item 5)
    bool  g_ramPeersOn = true;       // d3d9.vrWarthogRamSkipPeers (item 6)
    bool  g_viewResetOn = true;      // d3d9.vrWarthogSeatViewReset (items 7, 8)
    bool  g_precompileOn = true;     // d3d9.vrWarthogPrecompile (item 9)
    bool  g_noTurretModelOn = true;  // d3d9.vrWarthogNoTurretWithModel (item 10)
    bool  g_netTurretOn = true;      // d3d9.vrWarthogNetTurretBody (item 13)
    bool  g_gateVehiclesOn = true;   // d3d9.vrWarthogGateOtherVehicles (item 14)
    bool  g_loadingNow = false;
    float g_ownBodyResendIn = 0.0f;
    uint32_t g_ownBodyResends = 0;
    // stage 29: our quick exit on (mirrored here for the own-body script: *_FNVVRQuickExit, read by ExitRequest / TurretExitStart.gek)
    bool  g_quickExitMirror = true;
    bool  g_skipExitClipOn = true;   // d3d9.vrWarthogSkipExitClip
    void  noTurretTick(float dt, bool isNear);
    void  wqEnsure_noTurretFlag();
    void  unstickTick(float dt, bool isNear);
    void  wqEnsure_unstick();

    bool g_enabled = true;
    bool g_tried   = false;
    bool g_absent  = false;
    uintptr_t g_car = 0;

    struct Part {
      const char* name;
      const char* text;
      void*       script = nullptr;
      bool        tried  = false;
    };

    // Each returns one string (under 256 characters). Locals only as format arguments (the classic parser's way).
    Part g_parts[] = {
      { "state",
        "ref rWho\nstring_var wqS\nref wqCar\nref wqCrew\nfloat wqDrive\nfloat wqTurret\nfloat wqPhase\nfloat wqPh0\nfloat wqMount\nfloat wqDismount\n"
        "float wqDist\nfloat wqFirst\nfloat wqWeapon\n"
        "Begin Function { rWho }\n"
        "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
        "let wqDrive := H4WDriveQ.iActivated\n"
        "let wqTurret := player.AuxVarGetFlt \"_H4WPlayerTurret\"\n"
        "let wqPhase := wqCar.AuxVarGetFlt \"_H4WDriverPhase\"\n"
        "let wqCrew := wqCar.AuxVarGetRef \"_H4WCrew\" 0\n"
        "let wqPh0 := wqCar.AuxVarGetFlt \"_H4WPhase\" 0\n"
        "let wqMount := H4WControllerQ.iMounting\n"
        "let wqDismount := H4WControllerQ.iDismounting\n"
        "let wqDist := player.GetDistance wqCar\n"
        "let wqFirst := IsPC1stPerson\n"
        "let wqWeapon := player.IsWeaponOut\n"
        "let wqS := sv_Construct \"drive %.0f turret %.0f driverPhase %.0f crew0 %i phase0 %.0f mounting %.0f dismounting %.0f dist %.0f u 1st %.0f weaponOut %.0f\" "
        "wqDrive wqTurret wqPhase wqCrew wqPh0 wqMount wqDismount wqDist wqFirst wqWeapon\nSetFunctionValue wqS\n"
        "End\n" },
      { "look",
        "ref rWho\nstring_var wqS\nref wqCar\nref wqHit\nfloat wqCarZ\nfloat wqPlZ\nfloat wqPlX\nfloat wqHeadCar\nfloat wqCarHead\nfloat wqLos\n"
        "float wqOsX\nfloat wqOsZ\nfloat wqChase\nfloat wqVanity\n"
        "Begin Function { rWho }\n"
        "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
        "let wqCarZ := wqCar.GetAngle Z\n"
        "let wqPlZ := player.GetAngle Z\n"
        "let wqPlX := player.GetAngle X\n"
        "let wqHeadCar := player.GetHeadingAngle wqCar\n"
        "let wqCarHead := wqCar.GetHeadingAngle player\n"
        "let wqHit := ObjectUnderReticle 0 1400\n"
        "let wqLos := player.GetLOS wqCar\n"
        "set wqOsX to GetNumericGameSetting fOverShoulderPosX\n"
        "set wqOsZ to GetNumericGameSetting fOverShoulderPosZ\n"
        "set wqChase to GetNumericGameSetting fChaseCameraMax\n"
        "set wqVanity to GetNumericGameSetting fVanityModeWheelMin\n"
        "let wqS := sv_Construct \"carYaw %.1f playerYaw %.1f playerPitch %.1f player->car %.1f car->player %.1f reticle %i LOS %.0f overShoulderX %.1f Z %.1f chaseMax %.1f vanityMin %.1f\" "
        "wqCarZ wqPlZ wqPlX wqHeadCar wqCarHead wqHit wqLos wqOsX wqOsZ wqChase wqVanity\nSetFunctionValue wqS\n"
        "End\n" },
      { "pad",
        "ref rWho\nstring_var wqS\nfloat wqXbox\nfloat wqLsx\nfloat wqRt\nfloat wqLt\nfloat wqC0\nfloat wqC1\nfloat wqC2\nfloat wqC3\nfloat wqC5\nfloat wqC56\n"
        "Begin Function { rWho }\n"
        "let wqXbox := IsXBox\n"
        "let wqLsx := GetLeftStickX\n"
        "let wqRt := GetRightTrigger\n"
        "let wqLt := GetLeftTrigger\n"
        "let wqC0 := IsControlPressed 0 6\n"
        "let wqC1 := IsControlPressed 1 6\n"
        "let wqC2 := IsControlPressed 2\n"
        "let wqC3 := IsControlPressed 3\n"
        "let wqC5 := IsControlPressed 5\n"
        "let wqC56 := IsControlPressed 5 6\n"
        "let wqS := sv_Construct \"IsXBox %.0f LStickX %.2f RTrig %.2f LTrig %.2f ctl0fwd %.0f ctl1back %.0f ctl2left %.0f ctl3right %.0f ctl5 %.0f ctl5/6 %.0f\" "
        "wqXbox wqLsx wqRt wqLt wqC0 wqC1 wqC2 wqC3 wqC5 wqC56\nSetFunctionValue wqS\n"
        "End\n" },
      { "ctl",
        "ref rWho\nstring_var wqS\nfloat wqC4\nfloat wqC6\nfloat wqC7\nfloat wqC8\nfloat wqC9\nfloat wqC11\nfloat wqC12\nfloat wqC16\nfloat wqC18\nfloat wqK18\n"
        "Begin Function { rWho }\n"
        "let wqC4 := IsControlPressed 4 6\n"
        "let wqC6 := IsControlPressed 6 6\n"
        "let wqC7 := IsControlPressed 7 6\n"
        "let wqC8 := IsControlPressed 8 6\n"
        "let wqC9 := IsControlPressed 9 6\n"
        "let wqC11 := IsControlPressed 11 6\n"
        "let wqC12 := IsControlPressed 12 6\n"
        "let wqC16 := IsControlPressed 16 6\n"
        "let wqC18 := IsControlPressed 18 6\n"
        "let wqK18 := IsKeyPressed 18 6\n"
        "let wqS := sv_Construct \"ctl4attack %.0f ctl6aim %.0f ctl7ready %.0f ctl8crouch %.0f ctl9run %.0f ctl11auto %.0f ctl12jump %.0f ctl16vats %.0f ctl18 %.0f keyE %.0f\" "
        "wqC4 wqC6 wqC7 wqC8 wqC9 wqC11 wqC12 wqC16 wqC18 wqK18\nSetFunctionValue wqS\n"
        "End\n" },
      { "buttons",
        "ref rWho\nstring_var wqS\nfloat wqB1\nfloat wqB2\nfloat wqB3\nfloat wqB4\nfloat wqB5\nfloat wqB6\nfloat wqB7\nfloat wqB8\nfloat wqB9\nfloat wqB10\nfloat wqB11\n"
        "Begin Function { rWho }\n"
        "let wqB1 := IsButtonPressed 32768\n"
        "let wqB2 := IsButtonPressed 16384\n"
        "let wqB3 := IsButtonPressed 128\n"
        "let wqB4 := IsButtonPressed 256\n"
        "let wqB5 := IsButtonPressed 512\n"
        "let wqB6 := IsButtonPressed 1\n"
        "let wqB7 := IsButtonPressed 64\n"
        "let wqB8 := IsButtonPressed 2\n"
        "let wqB9 := IsButtonPressed 32\n"
        "let wqB10 := IsButtonPressed 4096\n"
        "let wqB11 := IsButtonPressed 8192\n"
        "let wqS := sv_Construct \"btn32768 %.0f 16384 %.0f 128 %.0f 256 %.0f 512 %.0f 1 %.0f 64 %.0f 2 %.0f 32 %.0f 4096(A) %.0f 8192(B) %.0f\" "
        "wqB1 wqB2 wqB3 wqB4 wqB5 wqB6 wqB7 wqB8 wqB9 wqB10 wqB11\nSetFunctionValue wqS\n"
        "End\n" },
      { "seats",
        "ref rWho\nstring_var wqS\nref wqCar\narray_var wqP\narray_var wqG\nfloat wqDx\nfloat wqDy\nfloat wqDz\nfloat wqGx\nfloat wqGy\nfloat wqGz\n"
        "Begin Function { rWho }\n"
        "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
        "if wqCar.HasLoaded3D == 0\nreturn\nendif\n"
        "let wqP := wqCar.GetNifBlockTranslation \"WHDriverSeat\" 1\n"
        "let wqG := wqCar.GetNifBlockTranslation \"WHGunnerSeat\" 1\n"
        "if eval (ar_Size wqP) == 3\nlet wqDx := wqP[0]\nlet wqDy := wqP[1]\nlet wqDz := wqP[2]\nendif\n"
        "if eval (ar_Size wqG) == 3\nlet wqGx := wqG[0]\nlet wqGy := wqG[1]\nlet wqGz := wqG[2]\nendif\n"
        "let wqS := sv_Construct \"%.1f %.1f %.1f %.1f %.1f %.1f\" wqDx wqDy wqDz wqGx wqGy wqGz\nSetFunctionValue wqS\n"
        "End\n" },
      { "cameraRay",
        "ref rWho\nstring_var wqS\nfloat wqR0\nfloat wqR1\nfloat wqR2\n"
        "Begin Function { rWho }\n"
        "let wqR0 := H4WCameraRay 0\n"
        "let wqR1 := H4WCameraRay 1\n"
        "let wqR2 := H4WCameraRay 2\n"
        "let wqS := sv_Construct \"%.3f %.3f %.3f\" wqR0 wqR1 wqR2\nSetFunctionValue wqS\n"
        "End\n" },
    };

    enum { State, Look, Pad, Ctl, Buttons, Seats, CameraRay, PartCount };

    // 29/11 stage 2 (the log of b7e0: the mod's scripts never saw our A, sticks or triggers; cause in vr_gamepad_hook.cpp jipMirror and
    // below): d3d9.vrWarthogPadToScripts / d3d9.vrWarthogActivateKey, both only within NearMetres of the Warthog or in it
    bool   g_padToScripts = true;
    bool   g_activateKey  = true;
    bool   g_mirrorOn     = false;
    void*  g_keyScript    = nullptr;
    bool   g_keyTried     = false;
    bool   g_keyHeld      = false;
    float  g_keyHeldFor   = 0.0f;
    int    g_keyCode      = -1;
    bool   g_aGameWas     = false;
    uint32_t g_keyPresses = 0;
    constexpr float KeyMostSeconds = 0.3f;   // never longer (a menu opening under it: the key is not left held)

    float      g_clock    = 0.0f;
    float      g_since    = 0.0f;
    bool       g_wasNear  = false;
    bool       g_aWas     = false;
    int        g_burst    = 0;
    std::string g_lastState;
    std::string g_lastLine;
    std::string g_lastInput;
    std::string g_seatWas;

    template<typename T>
    T readField(uintptr_t base, uintptr_t offset) {
      T value = { };
      if (base && VrGameMemory::readable(base + offset, sizeof(T)))
        std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
      return value;
    }

    uintptr_t player() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? readField<uintptr_t>(VrGame::Player, 0) : 0;
    }

    uint32_t formId(uintptr_t form) {
      return readField<uint32_t>(form, 0x0C);
    }

    float yawOf(const VrVector3& v) {
      return std::atan2(v.x, v.y) * 57.2957795f;
    }

    // 29/11 stage 3 (the 806d log: seated, RT/LT never reached the mod; the eyes 2.2-2.8 m from WHDriverSeat on the game's chase camera):
    // the seat, polled from the mod 10 times a second: 0 none, 1 driver seated (H4WDriveQ.iActivated, _H4WDriverPhase 2), 2 turret
    // (_H4WPlayerTurret 2)
    bool   g_triggersOn  = true;    // d3d9.vrWarthogTriggers
    bool   g_seatEyesOn  = true;    // d3d9.vrWarthogSeatEyes
    bool   g_thirdOn     = true;    // d3d9.vrWarthogThirdPerson (the left stick's click switches)
    float  g_eyeAbove[2] = { 0.65f, 0.65f };   // d3d9.vrWarthogEyeAboveSeat / ...Gunner (metres over WHDriverSeat / WHGunnerSeat)
    int    g_seatKind    = 0;
    int    g_seatPhase   = 0;   // stage 12: the mod's phase (1 climbing in, 2 seated)
    int    g_seatKindWas = -1;
    void*  g_seatScript  = nullptr;
    bool   g_seatTried   = false;
    float  g_seatPoll    = 0.0f;
    bool   g_third       = false;
    bool   g_sneakWas    = false;
    bool   g_trigWasR = false, g_trigWasL = false;
    uintptr_t g_seatRoot = 0, g_seatNode[2] = { 0, 0 };
    bool   g_seatNodeSaid = false;

    // 29/11 stage 4 (see fnvvr-aviao/scripts/patch_warthog_body.py)
    bool   g_ownBodyOn    = true;    // d3d9.vrWarthogOwnBody
    bool   g_thirdBodyOn  = true;    // d3d9.vrWarthogThirdBody
    bool   g_turretAxisOn = true;    // d3d9.vrWarthogTurretAxisEye
    float  g_turretEyeAbove = 1.32f; // d3d9.vrWarthogTurretEyeAbove (metres over WHTMount, the turret's yaw pivot)
    void*  g_ownBodyScript = nullptr;
    bool   g_ownBodyTried  = false;
    int    g_ownBodySet    = -1;
    uintptr_t g_mountNode  = 0;
    // stage 5 (fnvvr-aviao/scripts/patch_warthog_hands.py)
    uintptr_t g_wheelNode = 0, g_wheelRim = 0, g_gunGrip[2] = { 0, 0 }, g_gunnerFeet = 0;
    bool  g_turretStandOn = true;   // d3d9.vrWarthogTurretStand
    // stage 7 (fnvvr-aviao/scripts/patch_warthog_view7.py)
    bool  g_blockThirdOn = true;    // d3d9.vrWarthogBlockThirdPerson
    bool  g_seatFitOn    = true;    // d3d9.vrWarthogSeatFit
    // stage 11: starts from the fit measured in the 1749 / 8c3b logs (37 cm forward) and is kept between boardings
    VrVector3 g_seatFit = { 0.0f, 0.37f * VrGameUnitsPerMetre, 0.0f };   // right, forward, up (units), added to the driver's eyes
    VrVector3 g_seatFitAt = { };    // WHDriverSeat as last read
    VrVector3 g_seatFitFrame[2] = { };
    float g_seatFitTime = 0.0f;
    bool  g_seatFitSaid = false;
    // stage 6 (fnvvr-aviao/scripts/patch_warthog_turret6.py)
    bool  g_keepModViewOn = true;   // d3d9.vrWarthogKeepModView
    bool  g_turretDragOn  = true;   // d3d9.vrWarthogTurretDrag
    bool  g_turretFrozen  = false;  // the eyes kept (in the car's frame) since the gun was taken
    VrVector3 g_turretEyeLocal = { };
    uintptr_t g_pitchPivot = 0, g_muzzle = 0, g_boreSight = 0;
    constexpr float GunEyeBehind = 0.45f, GunEyeOver = 0.50f;
    float g_turretBack = 0.45f;   // stage 19: d3d9.vrWarthogTurretBack (m, the feet behind the grips' middle)
    float g_turretGrabCm = 70.0f; // stage 21: d3d9.vrWarthogTurretGrabCm (a handle within this when the grip closes is taken)
    // 06/12 (the 060003 session, MARK #1: 'the gun taken by the right hand (its right grip 34.6 cm away)' then 'the gun taken by the left hand
    // (its right grip 36.5 cm away)': both hands pinned to WHTurretGripR, the same point 42 3 -48 cm from the eyes): the left hand takes
    // WHTurretGripL, the right one WHTurretGripR (d3d9.vrWarthogGripBySide)
    bool  g_gripBySide = true;
    float standingEyes();         // stage 19: below

    // stage 8 (fnvvr-aviao/scripts/patch_warthog_stage8.py)
    bool  g_steadyOn = true;          // d3d9.vrWarthogSeatSteady
    bool  g_thirdHandsAtSeatOn = true;  // d3d9.vrWarthogThirdHandsAtSeat
    bool  g_steadyHave = false;
    int   g_steadyKind = 0;
    VrVector3 g_steadyLocal = { };
    float g_steadyRootZ = 0.0f;
    float g_steadyLast = 0.0f, g_steadyLogIn = 2.0f, g_steadySum = 0.0f, g_steadyRootSum = 0.0f;
    uint32_t g_steadyCount = 0;
    VrVector3 g_steadyOut = { };
    // stage 9 (fnvvr-aviao/scripts/patch_warthog_stage9.py): the driver's eyes as a fixed point of the car root's frame
    bool  g_fixedHave = false;
    VrVector3 g_fixedLocal = { };
    bool  g_fixedSaid = false;

    // the car root's world transform: p_world = t + s * R * p_local (R row-major, as the game keeps it)
    // stage 10: the visible car's height is the node "Base" (the script's fatherZ over the actor's root): the frame of the fixed point
    uintptr_t g_baseNode = 0, g_bodyNode = 0;
    bool  g_sightOn = true;           // d3d9.vrWarthogTurretSight
    float g_sightDistance = 25.0f;    // d3d9.vrWarthogTurretSightDistance (m)
    float g_burstIn = -1.0f, g_burstLeft = 0.0f, g_burstSeated = 0.0f;
    int   g_burstNext = 0;

    // stage 28 (item 1; the review: the node pointers kept only by the root's address, the glide WRITES into them): a node is used only
    // while its parent chain still reaches the car's current root; all cleared with no 3D, at a load and when the root changes
    uintptr_t g_springNode = 0;   // item 2: SpringFR (the mod's suspension ray origin, under Base)
    uint32_t  g_nodeClears = 0;

    bool descendsFrom(uintptr_t node, uintptr_t root) {
      uintptr_t o = node;

      for (int i = 0; o && i < 24; i++) {
        if (o == root)
          return true;

        if (!VrGameMemory::readable(o + VrGame::ObjectParent, sizeof(uintptr_t)))
          return false;

        o = *reinterpret_cast<const uintptr_t*>(o + VrGame::ObjectParent);
      }

      return false;
    }

    void clearNodes(const char* why) {
      if (!g_seatRoot && !g_baseNode && !g_seatNode[0])
        return;

      g_seatRoot = 0;
      g_baseNode = g_bodyNode = g_springNode = 0;
      g_seatNode[0] = g_seatNode[1] = 0;
      g_mountNode = g_wheelNode = g_wheelRim = g_gunnerFeet = 0;
      g_gunGrip[0] = g_gunGrip[1] = 0;
      g_pitchPivot = g_muzzle = g_boreSight = 0;

      if (g_nodeClears++ < 40)
        Logger::info(str::format("VR: Warthog nodes: all cached nodes cleared (", why, "; ", g_nodeClears, " so far; d3d9.vrWarthogNodeGuard)"));
    }

    void refreshNodes(uintptr_t root) {
      g_seatRoot    = root;
    g_baseNode    = vrFindGameObject(root, "Base", 40);
    g_bodyNode    = vrFindGameObject(root, "Body", 40);
    Logger::info(str::format("VR: Warthog steady: the visible car's nodes: Base ", g_baseNode ? "found" : "MISSING (the root used)", ", Body ",
      g_bodyNode ? "found" : "MISSING"));
    g_seatNode[0] = vrFindGameObject(root, "WHDriverSeat", 40);
    g_seatNode[1] = vrFindGameObject(root, "WHGunnerSeat", 40);
    g_mountNode   = vrFindGameObject(root, "WHTMount", 40);
    g_wheelNode   = vrFindGameObject(root, "WHB_b_steering_wheel", 40);
    g_wheelRim    = vrFindGameObject(root, "WHGripleft", 40);
    g_gunGrip[0]  = vrFindGameObject(root, "WHTurretGripL", 40);
    g_gunGrip[1]  = vrFindGameObject(root, "WHTurretGripR", 40);
    g_gunnerFeet  = vrFindGameObject(root, "WHGunnerCamera", 40);
    g_pitchPivot  = vrFindGameObject(root, "WHPitchPivot", 40);
    g_muzzle      = vrFindGameObject(root, "WHMuzzle", 40);
    g_boreSight   = vrFindGameObject(root, "WHBoreSight", 40);
    Logger::info(str::format("VR: Warthog hands: the wheel ", g_wheelNode ? "found" : "MISSING", ", its rim ", g_wheelRim ? "found" : "MISSING",
      ", the gun's grips ", g_gunGrip[0] && g_gunGrip[1] ? "found" : "MISSING", ", the gunner's feet (WHGunnerCamera) ", g_gunnerFeet ? "found" : "MISSING"));

    if (!g_seatNodeSaid || !g_seatNode[0] || !g_seatNode[1]) {
      g_seatNodeSaid = true;
      Logger::info(str::format("VR: Warthog seat: its model read: WHDriverSeat ", g_seatNode[0] ? "found" : "MISSING", ", WHGunnerSeat ",
        g_seatNode[1] ? "found" : "MISSING"));
    }
        g_springNode  = vrFindGameObject(root, "SpringFR", 40);
    }

    // the nodes for this frame's 3D of the car (found again when the root changed or Base is no longer under it); false: no 3D
    bool syncNodes() {
      uintptr_t root = g_car ? reference3D(g_car) : 0;

      if (!root) {
        clearNodes("the Warthog has no 3D");
        return false;
      }

      if (root != g_seatRoot || (g_nodeGuardOn && g_baseNode && !descendsFrom(g_baseNode, root)))
        refreshNodes(root);

      return true;
    }

    bool rootTransform(float r[9], VrVector3& t, float& s) {
      uintptr_t frame = g_baseNode ? g_baseNode : g_seatRoot;

      if (!frame)
        return false;

      for (int i = 0; i < 9; i++)
        r[i] = readField<float>(frame, VrGame::ObjectWorldRotation + 4 * i);

      t = readField<VrVector3>(frame, VrGame::ObjectWorldTranslation);
      s = readField<float>(frame, VrGame::ObjectWorldScale);
      return s > 1e-3f;
    }

    float steadyClock() {
      static auto start = std::chrono::steady_clock::now();
      return std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
    }

    bool carAxes(VrVector3& o, VrVector3& f, VrVector3& r) {
      if (!g_seatRoot)
        return false;

      o = readField<VrVector3>(g_seatRoot, VrGame::ObjectWorldTranslation);
      f = { readField<float>(g_seatRoot, VrGame::ObjectWorldRotation + 4), readField<float>(g_seatRoot, VrGame::ObjectWorldRotation + 16), 0.0f };
      float l = std::hypot(f.x, f.y);

      if (l < 1e-3f)
        return false;

      f = f * (1.0f / l);
      r = { f.y, -f.x, 0.0f };
      return true;
    }

    // standing behind the gun: 45 cm behind the grips' middle along the turret's heading, 50 cm over them; kept while held
    bool turretEye(VrVector3& eye) {
      if (!g_turretStandOn || g_seatKind != 2 || !g_mountNode || !g_gunGrip[0] || !g_gunGrip[1])
        return false;

      VrVector3 o, f, r;
      const VrVector3 up = { 0.0f, 0.0f, 1.0f };

      if (!carAxes(o, f, r))
        return false;

      if (g_turretFrozen) {
        eye = o + r * g_turretEyeLocal.x + f * g_turretEyeLocal.y + up * g_turretEyeLocal.z;
        return true;
      }

      VrVector3 g = (readField<VrVector3>(g_gunGrip[0], VrGame::ObjectWorldTranslation) + readField<VrVector3>(g_gunGrip[1], VrGame::ObjectWorldTranslation)) * 0.5f;
      VrVector3 mf = { readField<float>(g_mountNode, VrGame::ObjectWorldRotation + 4), readField<float>(g_mountNode, VrGame::ObjectWorldRotation + 16), 0.0f };

      // stage 8: the turret's heading is the gun's (WHMuzzle - WHPitchPivot); WHTMount's column is ~90 degrees off it
      if (g_turretDragOn && g_muzzle && g_pitchPivot) {
        VrVector3 gun = readField<VrVector3>(g_muzzle, VrGame::ObjectWorldTranslation) - readField<VrVector3>(g_pitchPivot, VrGame::ObjectWorldTranslation);
        mf = { gun.x, gun.y, 0.0f };
      }

      float ml = std::hypot(mf.x, mf.y);
      mf = ml > 1e-3f ? mf * (1.0f / ml) : f;
      eye = g - mf * (GunEyeBehind * VrGameUnitsPerMetre) + up * (GunEyeOver * VrGameUnitsPerMetre);

      // stage 19 (the 73b7 log: eyes 3.5-14.9 cm over the grips, 91.7 over WHGunnerCamera; stage 15's '1.33 m over WHTMount' is the grips'
      // own height (Skeleton.nif: 190.8 - 97.9 units), so the body, standing under the eyes, sank 0.75 m into the bed; the hands 84-90 cm
      // from the grips): the FEET on the bed (WHGunnerCamera's height: where TurretTick.gek SetPosEx's the gunner) d3d9.vrWarthogTurretBack
      // behind the grips' middle along the gun's level heading (taken from WHPitchPivot along the barrel, so the gun's pitch does not move
      // him), the eyes at his standing eye height over them (the calibrated one, seated players too)
      if (g_pitchPivot && g_muzzle) {
        VrVector3 pp = readField<VrVector3>(g_pitchPivot, VrGame::ObjectWorldTranslation);
        VrVector3 barrel = readField<VrVector3>(g_muzzle, VrGame::ObjectWorldTranslation) - pp;
        float bl = vrLength(barrel);
        float along = bl > 1e-3f ? vrDot(g - pp, barrel * (1.0f / bl)) : -0.6f * VrGameUnitsPerMetre;   // the grips behind the pivot (< 0)
        float floorZ = g_gunnerFeet ? readField<VrVector3>(g_gunnerFeet, VrGame::ObjectWorldTranslation).z : g.z - 0.95f * VrGameUnitsPerMetre;
        VrVector3 feet = { pp.x + mf.x * (along - g_turretBack * VrGameUnitsPerMetre), pp.y + mf.y * (along - g_turretBack * VrGameUnitsPerMetre), floorZ };
        eye = feet + up * (standingEyes() * VrGameUnitsPerMetre);
      }

      return true;
    }

    void freezeTurretEye(bool on) {
      VrVector3 eye, o, f, r;

      if (on && !g_turretFrozen && turretEye(eye) && carAxes(o, f, r)) {
        VrVector3 d = eye - o;
        g_turretEyeLocal = { vrDot(d, r), vrDot(d, f), d.z };
        g_turretFrozen = true;
      } else if (!on) {
        g_turretFrozen = false;
      }
    }

    float standingEyes();   // below

    bool warthogStandFloor(float& floorZ) {
      VrVector3 eye;

      if (!turretEye(eye))
        return false;

      floorZ = eye.z - standingEyes() * VrGameUnitsPerMetre;   // the body standing under the eyes
      return true;
    }

    void setOwnBody(int on) {
      // stage 28 (item 3): the AuxVar is JIP's temporary kind (gone after a load): re-sent every 1 s while seated
      bool resend = g_ownResendOn && on == 1 && g_ownBodySet == 1 && g_ownBodyResendIn <= 0.0f;

      if (on == g_ownBodySet && !resend)
        return;

      if (on == 1)
        g_ownBodyResendIn = 1.0f;

      wqEnsure_ownBody();   // stage 28: compiled ahead (wqPrecompileStep)

      double value = 0.0;

      // stage 29: *_FNVVRQuickExit 1 while seated with our quick exit: the mod's exit clips are not started (ExitRequest / TurretExitStart.gek)
      float skip = on == 1 && g_quickExitMirror && g_skipExitClipOn ? 1.0f : 0.0f;

      if (g_ownBodyScript && vrNvseNumberRefNumbers(g_ownBodyScript, reinterpret_cast<void*>(player()), float(on), skip, 0.0f, 0.0f, value)) {
        g_ownBodySet = on;

        if (resend) {
          if (++g_ownBodyResends <= 2 || g_ownBodyResends % 120 == 0)
            Logger::info(str::format("VR: Warthog body: *_FNVVRWarthogOwnBody 1 re-sent (", g_ownBodyResends, " so far; every 1 s seated: a load clears it; d3d9.vrWarthogOwnBodyResend)"));
        } else
        Logger::info(on ? "VR: Warthog body: *_FNVVRWarthogOwnBody 1: the mod's RenderSeat.gek no longer poses the player's skeleton (H4WVisualAlign), "
                          "only our seated body (d3d9.vrWarthogOwnBody)"
                        : "VR: Warthog body: *_FNVVRWarthogOwnBody 0: the mod poses the player's skeleton again");
      }
    }

    // stage 13 (fnvvr-aviao/scripts/patch_warthog_stage13.py)
    bool  g_quickExitOn = true;     // d3d9.vrWarthogQuickExit
    int   g_quickExitDone = 0;
    void* g_quickExitScript = nullptr;
    bool  g_quickExitTried = false;
    float g_seatLeftAt = -100.0f;
    float steadyClock();
    // stage 16: after the quick exit, the player's place and skeleton at 0.1 .. 5 s (the f9d9 exit: 'pulando e baixando, pernas bugadas')
    float g_exitClock = -1.0f;
    // stage 27: the mod's exit idle watched for this long after a quick exit (d3d9.vrWarthogExitIdleClear)
    bool  g_idleClearOn = true;
    float g_idleClearFor = 0.0f, g_idleClearAt = 0.0f;
    int   g_idleEaseFrames = 0, g_idleStops = 0;
    // stage 25: the driver's eye gimbal
    bool  g_gimbalOn = false;         // d3d9.vrWarthogEyeGimbal (stage 26: off by default)
    bool  g_eyeFixedOn = true;        // stage 26: d3d9.vrWarthogEyeFixed
    bool  g_followPitchOn = true;     // stage 26: d3d9.vrWarthogEyeFollowPitch
    bool  g_eyeFixedHave = false, g_eyeFixedSaid = false;
    VrVector3 g_eyeFixedLocal = { };
    float g_eyeFixedRaise = 0.0f, g_eyeFixedRim = 0.0f;
    float g_gimbalSeconds = 0.35f;    // d3d9.vrWarthogEyeGimbalSeconds
    float g_gimbalRangeCm = 12.0f;    // d3d9.vrWarthogEyeGimbalRangeCm
    float g_overWheelCm = 15.0f;      // d3d9.vrWarthogEyeOverWheelCm
    bool  g_gimbalHave = false;
    float g_gimbalZ = 0.0f, g_gimbalV = 0.0f, g_gimbalLast = 0.0f, g_gimbalRaise = 0.0f, g_gimbalRimTop = 0.0f;
    VrVector3 g_exitCam = { };   // stage 20: the game's camera (the tick's input)
    VrVector3 g_finalEye = { }, g_lastPelvis = { };
    bool g_hasPelvis = false;
    VrVector3 g_lastDriverEye = { };   // stage 18: the driver's eye point (vrWarthogSeat), for the car model's fit log
    int   g_exitStep = 0;
    int   g_exitKind = 0;
    bool  g_nearNow;
    uintptr_t reference3D(uintptr_t reference);

    // stage 22: TurretAim.gek's '*_H4WBoreFloor' (360 entries, by the turret's own yaw '_H4WTurretYaw'): the lowest pitch it lets the gun
    // take there (clamp pitch floorAngle 65), so the barrel clears the car's own body in the front sector
    double turretFloor() {
      static void* script = nullptr;
      static bool tried = false;

      if (!tried) {
        tried = true;
        script = vrNvseCompile("ref rWho\nref wqCar\nfloat wqY\nint wqI\nBegin Function { rWho }\n"
                               "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
                               "if eval (wqCar.AuxVarSize \"*_H4WBoreFloor\") != 360\nSetFunctionValue -999\nreturn\nendif\n"
                               "let wqY := wqCar.AuxVarGetFlt \"_H4WTurretYaw\"\nlet wqI := (floor (wqY + 0.5)) % 360\n"
                               "SetFunctionValue (wqCar.AuxVarGetFlt \"*_H4WBoreFloor\" wqI)\nEnd\n");
      }

      double value = -999.0;

      if (!script || !vrNvseNumber(script, reinterpret_cast<void*>(player()), value))
        return -999.0;

      return value;
    }

    void quickExit(int kind) {
      wqEnsure_quickExit();   // stage 28: compiled ahead (wqPrecompileStep)

      double value = 0.0;
      bool ok = g_quickExitScript && vrNvseNumberRefNumbers(g_quickExitScript, reinterpret_cast<void*>(player()), float(kind), 0.0f, 0.0f, 0.0f, value);
      g_quickExitDone = kind;
      g_exitClock = 0.0f;
      g_idleClearFor = 3.0f;   // stage 27
      g_idleClearAt = 0.0f;
      g_idleEaseFrames = 0;
      g_idleStops = 0;
      vrWarthogReleaseVisual();   // stage 24: OnFoot's own release, at once
      g_exitStep = 0;
      g_exitKind = kind;
      Logger::info(str::format("VR: Warthog exit: ", kind == 2 ? "the turret" : "the driver's seat", ": the mod's exit animation skipped (",
        kind == 2 ? "TurretRelease.gek called" : "phase 4 and the dismount set, as at the foot's touch", ", PlayGroup Idle) ", ok ? "ok" : "FAILED",
        " (d3d9.vrWarthogQuickExit)"));
    }

    // stage 28 (item 10): the message, in the VR menu's language
    void* g_noTurretScript = nullptr;
    bool  g_noTurretTried = false;

    void sayNoTurret() {
      wqEnsure_noTurret();

      if (g_noTurretScript)
        vrNvseRunRefNumbers(g_noTurretScript, reinterpret_cast<void*>(player()), vrOptionsMenuEnglish() ? 1.0f : 0.0f, 0.0f, 0.0f);
    }

    void pollSeat() {
      wqEnsure_seat();   // stage 28: compiled ahead (wqPrecompileStep)

      double value = 0.0;
      int code = g_seatScript && vrNvseNumber(g_seatScript, reinterpret_cast<void*>(player()), value) ? int(value) : 0;
      g_seatKind  = code / 10;   // stage 12: 10 + the mod's phase (driver), 20 + it (turret)
      g_seatPhase = code % 10;

      // stage 28 (item 10; the 944c log 2243/2295: the Buggy worn, the turret manned on the hidden Warthog's bed, a gun not drawn):
      // with a car model worn the turret is let go at once (the mod's TurretRelease), with a message (d3d9.vrWarthogNoTurretWithModel)
      if (g_noTurretModelOn && g_seatKind == 2 && g_seatPhase != 3 && vrCarModelActive()) {
        static float refusedAt = -100.0f;
        g_seatLeftAt = steadyClock();   // stage 30: the safety net's window
        g_seatKind = 0;

        if (steadyClock() - refusedAt > 2.0f) {
          refusedAt = steadyClock();
          quickExit(2);
          sayNoTurret();
          Logger::info(str::format("VR: Warthog seat: the TURRET refused (phase ", g_seatPhase, "): a car model is worn, the Warthog's turret is hidden; let go at once (d3d9.vrWarthogNoTurretWithModel)"));
        }

        return;
      }

      // stage 13 (d3d9.vrWarthogQuickExit): getting out (the mod's phase 3) is not a seat of ours; the mod's exit done at once
      if (g_seatPhase == 3) {
        int kind = g_seatKind;
        g_seatKind = 0;

        if (g_quickExitOn && g_quickExitDone != kind)
          quickExit(kind);
      } else {
        g_quickExitDone = 0;
      }

      if (g_seatKind != 0)
        g_seatLeftAt = steadyClock();
    }

    // stage 5 (d3d9.vrWarthogTurretStand)
    constexpr float StandBehindMetres = 0.30f;

    float standingEyes() {
      // 06/12 (PROVEN, logs-0412 060134: 'Body: this player's saved eyes are 1.27454 m, under 1.45 m (a seated take saved as a standing one):
      // the calibration is not used', yet the turret frame said 'standing eyes 127.454 cm' and MARK #10 'the eyes ... 127 cm over the feet':
      // the turret's eye point 41 cm under a standing gunner's, the body standing crouched under it, the gun over the eyes; user: "meu corpo
      // ta meio que agachado ... ficando abaixo da torre"): the body's own rule (vr_body_match: under 1.45 m not a standing take): the
      // character's standing eyes then. The eye POINT (the seat reference) is raised; the body stands under it at its full height
      const VrBodyMatch& m = vrBodyMatch();
      const bool usable = m.calibrated && !m.seated && m.eyeHeight >= 1.45f && m.eyeHeight < 2.3f;
      static int said = -1;

      if (int(usable) != said) {
        said = int(usable);
        Logger::info(str::format("VR: Warthog turret: the gunner's standing eyes ", usable ? m.eyeHeight : VrCharacterEyes, " m over the feet (",
          usable ? "the player's standing calibration" : str::format("the character's: the saved ", m.eyeHeight, " m is a seated take or none"), ")"));
      }

      return usable ? m.eyeHeight : VrCharacterEyes;
    }

    using Get3DFn = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);

    bool isCode(uintptr_t address) {
      MEMORY_BASIC_INFORMATION info = { };

      if (!address || !VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) || info.State != MEM_COMMIT)
        return false;

      return info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
    }

    uintptr_t reference3D(uintptr_t reference) {
      auto vtable = readField<uintptr_t>(reference, 0);

      if (!vtable || !VrGameMemory::readable(vtable + VrGame::RefGet3DSlot, sizeof(uintptr_t)))
        return 0;

      uintptr_t get3D = readField<uintptr_t>(vtable, VrGame::RefGet3DSlot);
      return isCode(get3D) ? reinterpret_cast<Get3DFn>(get3D)(reference, nullptr) : 0;
    }

    std::string run(int i) {
      Part& p = g_parts[i];

      if (!p.tried) {
        p.tried  = true;
        p.script = vrNvseCompile(p.text);

        if (!p.script)
          Logger::warn(str::format("VR: Warthog: the diagnostic's '", p.name, "' part did NOT compile (its values show as n/a)"));
      }

      std::string text;

      if (!p.script)
        return "n/a";

      if (!vrNvseString(p.script, reinterpret_cast<void*>(player()), text))
        return "none";

      return text;
    }

    void find() {
      g_tried = true;

      if (!vrNvseAvailable()) {
        g_absent = true;
        Logger::info("VR: Warthog: diagnostic off for this session: FNVVR_Bridge.dll (NVSE) not available");
        return;
      }

      void* script = vrNvseCompile("ref rWho\nstring_var wqS\nref wqCar\nBegin Function { rWho }\n"
                                   "if IsModLoaded \"Halo4Warthog.esp\" == 0\nreturn\nendif\n"
                                   "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\nSetFunctionValue wqCar\nEnd\n");
      void* form = nullptr;

      if (!script || !vrNvseForm(script, reinterpret_cast<void*>(player()), form) || !form) {
        g_absent = true;
        Logger::info(script ? "VR: Warthog: diagnostic off for this session: Halo4Warthog.esp not loaded (or its Warthog 0x801 not found)"
                            : "VR: Warthog: diagnostic off for this session: the finder did not compile");
        return;
      }

      g_car = reinterpret_cast<uintptr_t>(form);
      Logger::info(str::format("VR: Warthog: diagnostic on: Halo4Warthog.esp's Warthog found (ref ", std::hex, formId(g_car), std::dec,
        "); logs within ", NearMetres, " m or in it, ~4 times a second"));
    }

    bool parseSix(const std::string& text, float v[6]) {
      return std::sscanf(text.c_str(), "%f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6;
    }

    // xNVSE's HoldKey / ReleaseKey on the Activate control's keyboard key (GetControl 5): its 'hold' makes the key's inserted
    // and game states true on the next DirectInput poll, what IsControlPressed 5 6 reads. Returns the key code, -1 none bound.
    int activateKey(bool down) {
      wqEnsure_key();   // stage 28: compiled ahead (wqPrecompileStep)

      double value = -1.0;

      if (!g_keyScript || !vrNvseNumberRefNumbers(g_keyScript, reinterpret_cast<void*>(player()), down ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f, value))
        return -1;

      return int(value);
    }

    void releaseKey(const char* why) {
      if (!g_keyHeld)
        return;

      int key = activateKey(false);
      g_keyHeld = false;
      Logger::info(str::format("VR: Warthog fix: Activate key 0x", std::hex, key, std::dec, " released (", why, ", held ", g_keyHeldFor, " s)"));
    }

    void setMirror(bool on) {
      if (on == g_mirrorOn)
        return;

      g_mirrorOn = on;
      vrGamepadMirrorToJip(on);
      Logger::info(str::format("VR: Warthog fix: our pad to JIP's copy (the mod's IsButtonPressed / sticks / triggers) ", on ? "ON" : "off"));
    }

    std::string ours(const VrWarthogDiagInput& in) {
      VrPadState pad;
      bool padOn = vrGamepadReportedState(pad);
      std::string text = str::format("A raw ", in.aRaw ? 1 : 0, " A to game ", in.aToGame ? 1 : 0, " eject took A ", in.ejectTookA ? 1 : 0,
        " our activate target ", std::hex, in.activateRef ? formId(in.activateRef) : 0u, std::dec,
        in.activateRef && in.activateRef == g_car ? " (THE WARTHOG)" : "",
        " | fix: pad to JIP ", g_mirrorOn ? 1 : 0, " Activate key held ", g_keyHeld ? 1 : 0);

      if (padOn)
        text += str::format(" | pad to game: buttons 0x", std::hex, pad.buttons, std::dec, " LT ", int(pad.leftTrigger), " RT ", int(pad.rightTrigger),
          " LX ", pad.thumbLeftX, " LY ", pad.thumbLeftY, " RX ", pad.thumbRightX, " RY ", pad.thumbRightY);
      else
        text += " | pad to game: none (the VR controllers are not reported as a gamepad now)";

      return text;
    }

  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 30/11 stage 27 (fnvvr-aviao/scripts/patch_warthog_stage27.py). PROVED in the 944c log + the mod's KF files (warthog_kf_spine.py): after
  // the quick exits 'Warthog skeleton: put back at rest' reset Bip01 Spine 130-283 times, to 18 -395 112 cm (turret) and -278 -1 112 cm
  // (driver), NonAccum 0 0 0 = EXACTLY the last keys of gunner_exit.kf / driver_exit.kf (Bip01 Spine 13 -277 79 / -195 -1 79 units,
  // NonAccum 0 0 0; 3.97 s, CLAMP): the mod's exit idle (TurretExitStart.gek / ExitRequest.gek 'player.ForcePlayIdle H4W_*_exit 1',
  // kNVSE: PlayIdle at once on the third-person Animation) played whole and held its end ~4 s. Its first frames (Spine 1 -56 69,
  // 0 -85 102, 0 -118 137 = 25/38/53 % of the clip's first key -224 252) show it was still EASING IN when our quick exit called
  // ForceStopIdle (kNVSE: Animation::SpecialIdleFree 0x498910 (true, false)), and SpecialIdleFree returns doing NOTHING for a sequence
  // in state 2 (ease in) or 5 (transition destination) ('ANIMATION: Trying to SpecialIdleFree an animation that just started').
  // The reaction layers (RideIdle.gek) are not it: their keys are the seat's pose and StopRide.gek (OnFoot) deactivates them.
  // Now, 3 s after a quick exit: the player's third-person Animation (process +0x68 -> MiddleHighProcess +0x1C0) special idle
  // (+0x124 AnimIdle, its sequence +0x18, state +0x44) is watched each frame and ForceStopIdle 1 called as soon as it is past its
  // ease-in; 'VR: Warthog exit: anims cleared:' (d3d9.vrWarthogExitIdleClear)
  namespace {
    constexpr uintptr_t ProcessAnimation  = 0x1C0;   // MiddleHighProcess::pAnimation
    constexpr uintptr_t AnimActor         = 0x04;
    constexpr uintptr_t AnimManagerField  = 0xD8;    // Animation::spManager
    constexpr uintptr_t AnimIdleField     = 0x124;   // Animation::spAnimIdle
    constexpr uintptr_t AnimIdleSeqField  = 0x18;    // AnimIdle: its BSAnimGroupSequence
    constexpr uintptr_t SeqNameField      = 0x08;
    constexpr uintptr_t SeqWeightField    = 0x1C;
    constexpr uintptr_t SeqStateField     = 0x44;
    constexpr uintptr_t ManagerVtableAddr = 0x0109619C;   // NiControllerManager
    constexpr uintptr_t GroupSeqVtable    = 0x0101DE3C;   // BSAnimGroupSequence
    constexpr uintptr_t ManagerSeqArray   = 0x38, ManagerSeqEnd = 0x3E;

    void* g_idleStopScript = nullptr;
    bool  g_idleStopTried = false;
    uintptr_t g_idleSeen = 0;

    const char* stateName(uint32_t s) {
      static const char* names[] = { "inactive", "animating", "EASING IN", "easing out", "transition source", "TRANSITION DEST", "morph source" };
      return s < 7 ? names[s] : "?";
    }

    // the player's third-person Animation (not the first-person one at +0x690), checked: its actor is him, its manager a NiControllerManager
    uintptr_t thirdAnimation() {
      uintptr_t me = player();
      uintptr_t process = me ? readField<uintptr_t>(me, VrGame::ActorProcess) : 0;
      uintptr_t anim = process ? readField<uintptr_t>(process, ProcessAnimation) : 0;

      if (!anim || anim == readField<uintptr_t>(me, VrGame::PlayerFirstPersonAnimData) || readField<uintptr_t>(anim, AnimActor) != me)
        return 0;

      uintptr_t manager = readField<uintptr_t>(anim, AnimManagerField);
      return manager && readField<uintptr_t>(manager, 0) == ManagerVtableAddr ? anim : 0;
    }

    std::string seqName(uintptr_t seq) {
      uintptr_t p = readField<uintptr_t>(seq, SeqNameField);
      char buf[160] = { };

      if (!p || !VrGameMemory::readable(p, 1))
        return "?";

      for (size_t i = 0; i + 1 < sizeof(buf) && VrGameMemory::readable(p + i, 1); i++) {
        buf[i] = *reinterpret_cast<const char*>(p + i);

        if (!buf[i])
          break;
      }

      return buf;
    }

    // the active sequences of his third-person manager that are the mod's (name with 'H4Warthog'), with their weight and state
    std::string activeH4W(uintptr_t anim) {
      uintptr_t manager = anim ? readField<uintptr_t>(anim, AnimManagerField) : 0;
      uintptr_t seqs = manager ? readField<uintptr_t>(manager, ManagerSeqArray) : 0;
      uint32_t count = manager ? readField<uint16_t>(manager, ManagerSeqEnd) : 0;
      std::string text;

      if (!seqs || count > 512 || !VrGameMemory::readable(seqs, count * 4))
        return "?";

      for (uint32_t i = 0; i < count; i++) {
        uintptr_t s = reinterpret_cast<const uintptr_t*>(seqs)[i];

        if (!s || readField<uintptr_t>(s, 0) != GroupSeqVtable)
          continue;

        uint32_t state = readField<uint32_t>(s, SeqStateField);
        std::string n = seqName(s);
        std::string low = n;
        std::transform(low.begin(), low.end(), low.begin(), [] (char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; });

        if (state != 0 && low.find("h4warthog") != std::string::npos) {
          size_t slash = n.find_last_of("\\/");
          text += str::format(text.empty() ? "" : ", ", slash == std::string::npos ? n : n.substr(slash + 1), " w ", readField<float>(s, SeqWeightField),
            " ", stateName(state));
        }
      }

      return text.empty() ? std::string("none") : text;
    }

    std::string idleNow() {
      uintptr_t anim = thirdAnimation();

      if (!anim)
        return " | idle: no third-person Animation";

      uintptr_t idle = readField<uintptr_t>(anim, AnimIdleField);
      uintptr_t seq = idle ? readField<uintptr_t>(idle, AnimIdleSeqField) : 0;
      return str::format(" | special idle: ", seq ? seqName(seq) + " " + stateName(readField<uint32_t>(seq, SeqStateField)) + " w "
        + str::format(readField<float>(seq, SeqWeightField)) : std::string(idle ? "(no sequence)" : "none"), "; the mod's active clips: ", activeH4W(anim));
    }

    // stage 28 (item 5): ForceStopIdle only when the player's special idle is the mod's (H4Warthog) and past its ease-in
    void idleStopIfWarthog(const char* why) {
      uintptr_t anim = thirdAnimation();
      uintptr_t idle = anim ? readField<uintptr_t>(anim, AnimIdleField) : 0;
      uintptr_t seq = idle ? readField<uintptr_t>(idle, AnimIdleSeqField) : 0;

      if (!seq || readField<uintptr_t>(seq, 0) != GroupSeqVtable)
        return;

      std::string name = seqName(seq), low = name;
      std::transform(low.begin(), low.end(), low.begin(), [] (char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; });
      uint32_t state = readField<uint32_t>(seq, SeqStateField);

      if (low.find("h4warthog") == std::string::npos || state == 2 || state == 5)
        return;

      wqEnsure_idleStop();
      double value = 0.0;
      bool ok = g_idleStopScript && vrNvseNumber(g_idleStopScript, reinterpret_cast<void*>(player()), value);
      Logger::info(str::format("VR: Warthog skeleton: the mod's idle '", name, "' stopped (", why, ") ", ok ? "ok" : "FAILED"));
    }

    void exitIdleClear(float dt) {
      if (!g_idleClearOn || g_idleClearFor <= 0.0f)
        return;

      g_idleClearFor -= dt;
      g_idleClearAt += dt;
      uintptr_t anim = thirdAnimation();
      uintptr_t idle = anim ? readField<uintptr_t>(anim, AnimIdleField) : 0;
      uintptr_t seq = idle ? readField<uintptr_t>(idle, AnimIdleSeqField) : 0;

      if (g_idleClearFor <= 0.0f)
        Logger::info(str::format("VR: Warthog exit: anims: the watch over (+", g_idleClearAt, " s): ", g_idleStops, " stop(s);", idleNow()));

      if (!seq || readField<uintptr_t>(seq, 0) != GroupSeqVtable)
        return;

      std::string name = seqName(seq);
      std::string low = name;
      std::transform(low.begin(), low.end(), low.begin(), [] (char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; });

      if (low.find("h4warthog") == std::string::npos) {   // not the mod's: left alone (said once)
        if (g_idleSeen != seq) {
          g_idleSeen = seq;
          Logger::info(str::format("VR: Warthog exit: anims: the special idle '", name, "' is not the mod's: left playing"));
        }

        return;
      }

      uint32_t state = readField<uint32_t>(seq, SeqStateField);

      if (state == 2 || state == 5) {   // SpecialIdleFree would refuse it now
        if (g_idleEaseFrames++ == 0)
          Logger::info(str::format("VR: Warthog exit: anims: '", name, "' ", stateName(state), " (weight ", readField<float>(seq, SeqWeightField), ") at +",
            g_idleClearAt, " s: the game refuses to free an idle that just started; freed when its ease-in is over"));

        return;
      }

      wqEnsure_idleStop();   // stage 28: compiled ahead (wqPrecompileStep)

      double value = 0.0;
      float weight = readField<float>(seq, SeqWeightField);
      bool ok = g_idleStopScript && vrNvseNumber(g_idleStopScript, reinterpret_cast<void*>(player()), value);
      g_idleStops++;
      uintptr_t after = readField<uintptr_t>(anim, AnimIdleField);
      Logger::info(str::format("VR: Warthog exit: anims cleared: '", name, "' (", stateName(state), ", weight ", weight, ") stopped at +", g_idleClearAt,
        " s after ", g_idleEaseFrames, " frame(s) of its ease-in: ForceStopIdle 1 ", ok ? "ok" : "FAILED", ", the special idle ",
        after ? (after == idle ? "STILL THERE" : "replaced") : "freed", " (stop ", g_idleStops, "); the mod's active clips: ", activeH4W(anim)));
      g_idleEaseFrames = 0;

      if (g_idleStops >= 8)   // never a loop
        g_idleClearFor = 0.0f;
    }
  }


  void vrWarthogExitIdleClearConfigure(bool on) {
    g_idleClearOn = on;
    Logger::info(str::format("VR: Warthog exit: d3d9.vrWarthogExitIdleClear ", on ? "on" : "off",
      " (stage 27: the mod's exit idle freed as soon as the game allows, after a quick exit)"));
  }


  // stage 16: the exit's timeline (after d3d9.vrWarthogQuickExit): where the player is against the car, where his skeleton is against
  // him (Bip01 and its head: the mod's H4WSeatFrame / H4WSeatBase over Bip01 carry the seat's offset), the mod's seat code, first or third
  // person, the knock state; at 0.1, 0.25, 0.5, 1, 1.5, 2, 3, 4 and 5 s
  namespace {
    void exitTimeline(float dt) {
      static const float At[] = { 0.1f, 0.25f, 0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 5.0f };

      if (g_exitClock < 0.0f)
        return;

      g_exitClock += dt;

      if (g_exitStep >= 9) {
        g_exitClock = -1.0f;
        return;
      }

      if (g_exitClock < At[g_exitStep])
        return;

      g_exitStep++;
      uintptr_t me = player();
      // stage 22: the THIRD-person skeleton (render state +0x14; Get3D gave the first-person one in first person)
      uintptr_t skelState = me ? readField<uintptr_t>(me, 0x64) : 0;
      uintptr_t skel = skelState ? readField<uintptr_t>(skelState, 0x14) : 0;

      if (!me || !g_car)
        return;

      VrVector3 meAt  = readField<VrVector3>(me, VrGame::RefLocation);
      VrVector3 carAt = readField<VrVector3>(g_car, VrGame::RefLocation);
      auto cm = [] (const VrVector3& v) { return str::format(int(v.x / VrGameUnitsPerMetre * 100.0f), " ", int(v.y / VrGameUnitsPerMetre * 100.0f), " ",
        int(v.z / VrGameUnitsPerMetre * 100.0f)); };
      uintptr_t bip   = skel ? vrFindGameObject(skel, "Bip01", 8) : 0;
      uintptr_t head  = skel ? vrFindGameObject(skel, "Bip01 Head", 40) : 0;
      uintptr_t frame = skel ? vrFindGameObject(skel, "H4WSeatFrame", 8) : 0;
      uintptr_t base  = skel ? vrFindGameObject(skel, "H4WSeatBase", 10) : 0;
      uintptr_t process = VrGameMemory::readable(me + VrGame::ActorProcess, 4) ? readField<uintptr_t>(me, VrGame::ActorProcess) : 0;
      std::string text = str::format("VR: Warthog exit: +", At[g_exitStep - 1], " s (", g_exitKind == 2 ? "turret" : "driver", "): the car's place z ",
        int(carAt.z / VrGameUnitsPerMetre * 100.0f), " cm, his z ", int(meAt.z / VrGameUnitsPerMetre * 100.0f), " cm; the player ", cm(meAt - carAt),
        " cm from the car (x y z), seat code ", g_seatKind * 10 + g_seatPhase, ", third person byte ", int(readField<uint8_t>(me, VrGame::PlayerCurrentThirdPerson)),
        " | his skeleton (cm from his place): root ", skel ? cm(readField<VrVector3>(skel, VrGame::ObjectWorldTranslation) - meAt) : std::string("-"),
        ", Bip01 ", bip ? cm(readField<VrVector3>(bip, VrGame::ObjectWorldTranslation) - meAt) : std::string("-"),
        ", head ", head ? cm(readField<VrVector3>(head, VrGame::ObjectWorldTranslation) - meAt) : std::string("-"),
        " | H4WSeatFrame local ", frame ? cm(readField<VrVector3>(frame, VrGame::ObjectLocalTranslation)) : std::string("none"),
        ", H4WSeatBase local ", base ? cm(readField<VrVector3>(base, VrGame::ObjectLocalTranslation)) : std::string("none"),
        process ? str::format(" | process ", std::hex, process, std::dec) : std::string(),
        str::format(" | the eyes drawn ", cm(g_finalEye - g_exitCam), " cm from the game's camera, the camera ", cm(g_exitCam - meAt), " from his place"),
        idleNow(), str::format(" | controls off 0x", std::hex, int(readField<uint8_t>(me, VrGame::PlayerDisabledControls)), std::dec));   // stage 27, 30
      Logger::info(text);
    }
  }


  void vrWarthogDiagConfigure(bool enabled) {
    g_enabled = enabled;
    Logger::info(str::format("VR: Warthog: d3d9.vrWarthogDiag ", enabled ? "on" : "off", " (diagnostic only, nothing changed)"));
  }


  void vrWarthogInputConfigure(bool padToScripts, bool activateKey) {
    g_padToScripts = padToScripts;
    g_activateKey  = activateKey;
    Logger::info(str::format("VR: Warthog fix: d3d9.vrWarthogPadToScripts ", padToScripts ? "on" : "off", ", d3d9.vrWarthogActivateKey ",
      activateKey ? "on" : "off", " (only within ", NearMetres, " m of Halo4Warthog.esp's Warthog or in it)"));
  }


  void vrWarthogNotInGame() {
    releaseKey("not in game");
    setMirror(false);
  }


  // 30/11 (the c097 log: 'input, camera and aircraft' 0.65-0.73 ms a frame driving against 0.24-0.35 on foot): the per-frame Warthog work
  // timed; 'VR: Warthog tick cost:' every 10 s while seated or near
  void vrWarthogDiagTickBody(float dt, const VrWarthogDiagInput& in);

  namespace {
    double   g_tickMs = 0.0, g_tickMost = 0.0;
    uint32_t g_tickFrames = 0;
    float    g_tickLogIn = 10.0f;
  }

  void vrWarthogDiagTick(float dt, const VrWarthogDiagInput& in) {
    auto from = std::chrono::steady_clock::now();
    vrWarthogDiagTickBody(dt, in);

    if (!g_car || g_absent || !(g_seatKind != 0 || g_nearNow))
      return;

    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
    g_tickMs += ms;
    g_tickMost = std::max(g_tickMost, ms);
    g_tickFrames++;
    g_tickLogIn -= dt;

    if (g_tickLogIn <= 0.0f && g_tickFrames) {
      g_tickLogIn = 10.0f;
      Logger::info(str::format("VR: Warthog tick cost: ", g_tickMs / g_tickFrames, " ms a frame average, ", g_tickMost, " ms the longest over ", g_tickFrames,
        " frames (", g_seatKind == 1 ? "driving" : g_seatKind == 2 ? "at the turret" : "near", "; the seat poll, the car model, the air lift, the diagnostics; the glide apart)"));
      g_tickMs = g_tickMost = 0.0;
      g_tickFrames = 0;
    }
  }


  void vrWarthogDiagTickBody(float dt, const VrWarthogDiagInput& in) {
    if (!g_enabled && !g_padToScripts && !g_activateKey)
      return;

    if (!g_tried)
      find();

    g_loadingNow = false;   // stage 28 (item 4)
    wqPrecompileStep(dt);   // stage 28 (item 9)

    if (g_absent || !g_car)
      return;

    uintptr_t me = player();

    if (!me)
      return;

    // 29/11 (d3d9.vrCarModel): the Warthog drawn as the car chosen in the VR menu (vr_car_model.cpp)
    uintptr_t carRoot3D = reference3D(g_car);

    // stage 28 (item 1): no pointer into an old 3D of the car kept
    if (g_nodeGuardOn && g_seatRoot && carRoot3D != g_seatRoot)
      clearNodes(carRoot3D ? "the Warthog's 3D changed" : "the Warthog has no 3D");

    vrCarModelTick(dt, carRoot3D);

    // 30/11 (the 54ac log: the car model never placed, the Warthog's 3D 0 all session): why it has none, every 10 s while a model is chosen
    {
      static float noRootIn = 0.0f;
      noRootIn -= dt;

      if (!carRoot3D && vrOptionsCarModelPath() && noRootIn <= 0.0f) {
        noRootIn = 10.0f;
        uint32_t flags = readField<uint32_t>(g_car, VrGame::FormFlags);
        VrVector3 at = readField<VrVector3>(g_car, VrGame::RefLocation), mine = readField<VrVector3>(me, VrGame::RefLocation);
        Logger::info(str::format("VR: Car model: waiting: the Warthog (ref ", std::hex, formId(g_car), ") has NO 3D: form flags 0x", flags,
          std::dec, (flags & 0x800) ? " DISABLED" : " not disabled", (flags & 0x20) ? " DELETED" : "", "; ", vrLength(at - mine) / VrGameUnitsPerMetre,
          " m from the player at ", at.x, " ", at.y, " ", at.z, " (the car model is put on it when the Warthog has its 3D again)"));
      }
    }

    VrVector3 carAt = readField<VrVector3>(g_car, VrGame::RefLocation);
    VrVector3 meAt  = readField<VrVector3>(me, VrGame::RefLocation);
    float metres = vrLength(carAt - meAt) / VrGameUnitsPerMetre;
    bool isNear = metres <= NearMetres;   // ('near' is a Windows macro)

    // stage 28 (item 14): flying, in the BT or riding: no A -> Activate and no JIP pad copy for the Warthog
    bool otherVehicle = g_gateVehiclesOn && g_seatKind == 0 && (vrAircraftPiloting() || vrTitanModeActive() || vrCreatureRiding());
    {
      static bool otherWas = false;

      if (otherVehicle != otherWas && isNear) {
        Logger::info(otherVehicle ? "VR: Warthog fix: in another vehicle near the Warthog: A and the pad copy kept from its scripts (d3d9.vrWarthogGateOtherVehicles)"
                                  : "VR: Warthog fix: out of the other vehicle: A and the pad copy for the Warthog again");
        otherWas = otherVehicle;
      }

      if (!isNear)
        otherWas = false;
    }

    if (otherVehicle && g_keyHeld)
      releaseKey("in another vehicle");

    // stage 2: the scripts see our controllers (near / in it only)
    setMirror(g_padToScripts && isNear && !otherVehicle);

    bool aGameDown = in.aToGame && !g_aGameWas;
    g_aGameWas = in.aToGame;

    if (g_keyHeld) {
      g_keyHeldFor += dt;

      if (!isNear)
        releaseKey("away from the Warthog");
      else if (!in.aToGame)
        releaseKey("A let go");
      else if (g_keyHeldFor >= KeyMostSeconds)
        releaseKey("most time");
    } else if (aGameDown && isNear && g_activateKey && !otherVehicle) {
      g_keyCode = activateKey(true);
      g_keyHeld = g_keyCode >= 0;
      g_keyHeldFor = 0.0f;
      g_keyPresses++;
      Logger::info(g_keyHeld ? str::format("VR: Warthog fix: A reached the game ", metres, " m from the Warthog: Activate key 0x", std::hex, g_keyCode, std::dec,
                                           " held for the mod's IsControlPressed 5 (HoldKey, press ", g_keyPresses, ")")
                             : std::string("VR: Warthog fix: A reached the game but no keyboard key is bound to Activate (GetControl 5): nothing held"));
    }

    // stage 3: the seat, 10 times a second near the Warthog (none away from it)
    g_seatPoll += dt;

    if (!isNear)
      g_seatKind = 0;
    else if (g_seatPoll >= 0.1f && (g_triggersOn || g_seatEyesOn)) {
      g_seatPoll = 0.0f;
      pollSeat();
    }

    if (g_seatKind != g_seatKindWas) {
      Logger::info(str::format("VR: Warthog seat: ", g_seatKind == 1 ? "DRIVER seated" : g_seatKind == 2 ? "TURRET manned" : "not seated",
        " (", metres, " m; triggers fix ", g_triggersOn ? "on" : "off", ", seat eyes ", g_seatEyesOn ? "on" : "off", ", view ",
        g_third ? "third person" : "first person", ")"));
      g_seatKindWas = g_seatKind;

      // stage 28 (items 7, 8; the 944c log 8996-9010: the turret boarded in third person after a third-person exit): each seat
      // starts in first person, the first-person view's smoothing from nothing (d3d9.vrWarthogSeatViewReset)
      if (g_viewResetOn) {
        if (g_third)
          Logger::info("VR: Warthog view: back to FIRST person for the new seat (d3d9.vrWarthogSeatViewReset)");

        g_third = false;
        VrGameCameraPose none;
        vrWarthogEyeSmoothFrame(none, -1.0f);
      }
    }

    // stage 16: the drawn car is glided by the renderer before the eyes (vrWarthogBodyGlideFrame), not here
    // stage 19: the crest's rise under a lighter gravity (the mod's own vertical speed)
    vrWarthogAirFrame(dt);
    vrWarthogDriveDiagFrame(dt);   // 30/11 stage A0: 'Warthog hit:' / 'Warthog air trace:' (reads only)
    g_nearNow = isNear;
    g_finalEye = in.eye;
    g_exitCam = in.gameCamera;
    exitIdleClear(dt);            // stage 27: the mod's exit idle freed once past its ease-in
    vrWarthogSkeletonFrame(dt);   // stage 22: before the timeline reads it
    exitTimeline(dt);

    // stage 10: the per-frame burst (driver)
    {
      VrGameCameraPose be;
      bool bt = false;
      vrWarthogFrameBurst(dt, vrWarthogSeat(be, bt) ? be.position : VrVector3 { });
    }

    // stage 4: the mod's own posing of the player's skeleton off while we seat the body
    g_ownBodyResendIn -= dt;   // stage 28 (item 3)
    noTurretTick(dt, isNear);   // stage 29
    unstickTick(dt, isNear);    // stage 30
    setOwnBody(g_ownBodyOn && g_seatEyesOn && g_seatKind != 0 ? 1 : 0);

    if (!g_enabled)
      return;

    if (isNear != g_wasNear) {
      Logger::info(str::format("VR: Warthog: ", isNear ? "within " : "farther than ", NearMetres, " m of the Warthog (", metres, " m)"));
      g_wasNear = isNear;
      g_since   = SameKeep;
    }

    bool aDown = in.aRaw && !g_aWas;
    g_aWas = in.aRaw;

    if (!isNear)
      return;

    if (aDown) {
      Logger::info(str::format("VR: Warthog: A pressed ", metres, " m from the Warthog: ", ours(in)));
      g_burst = 4;
      g_clock = Every;   // the game's side of it on this very frame and the next ones
    }

    g_clock += dt;
    g_since += dt;

    if (g_clock < Every)
      return;

    g_clock = 0.0f;

    std::string state = run(State);
    std::string look  = run(Look);
    std::string seats = run(Seats);
    std::string ray   = run(CameraRay);

    // a seat change (enter / exit): always, once
    std::string seat = state.substr(0, state.find(" crew0"));

    if (seat != g_seatWas) {
      Logger::info(str::format("VR: Warthog: SEAT ", g_seatWas.empty() ? "first seen" : "changed", ": ", seat, " (was: ", g_seatWas, ")"));
      g_seatWas = seat;
      g_since   = SameKeep;
    }

    std::string geo;
    float s[6];

    if (parseSix(seats, s)) {
      VrVector3 driver = { s[0], s[1], s[2] };
      VrVector3 gunner = { s[3], s[4], s[5] };
      geo = str::format("eye->driverSeat ", vrLength(in.eye - driver) / VrGameUnitsPerMetre * 100.0f, " cm, eye->gunnerSeat ",
        vrLength(in.eye - gunner) / VrGameUnitsPerMetre * 100.0f, " cm");

      if (in.headKnown)
        geo += str::format(", head->driverSeat ", vrLength(in.head - driver) / VrGameUnitsPerMetre * 100.0f, " cm");
    } else {
      geo = "seats: " + seats;
    }

    std::string camRay = ray;
    float r[3];

    if (std::sscanf(ray.c_str(), "%f %f %f", &r[0], &r[1], &r[2]) == 3)
      camRay = str::format(ray, " (yaw ", std::atan2(r[0], r[1]) * 57.2957795f, ")");

    std::string line = str::format(state, " | ", look, " | headYaw ", in.headKnown ? yawOf(in.headFwd) : -999.0f, " gameCamYaw ", yawOf(in.camForward),
      " | ", geo, " | H4WCameraRay ", camRay);
    std::string input = str::format(run(Pad), " | ", run(Ctl), " | ", run(Buttons), " | ", ours(in));

    bool force = g_burst > 0 || g_since >= SameKeep;

    if (force || line != g_lastLine)
      Logger::info(str::format("VR: Warthog: ", metres, " m: ", line));

    if (force || input != g_lastInput)
      Logger::info(str::format("VR: Warthog input: ", input));

    if (force)
      g_since = 0.0f;

    if (g_burst > 0)
      g_burst--;

    g_lastLine  = line;
    g_lastInput = input;
  }


  void vrWarthogSeatConfigure(bool triggers, bool seatEyes, bool thirdPerson, float eyeAboveDriver, float eyeAboveGunner) {
    g_triggersOn  = triggers;
    g_seatEyesOn  = seatEyes;
    g_thirdOn     = thirdPerson;
    g_eyeAbove[0] = std::clamp(eyeAboveDriver, -1.0f, 2.5f);
    g_eyeAbove[1] = std::clamp(eyeAboveGunner, -1.0f, 2.5f);
    Logger::info(str::format("VR: Warthog seat: d3d9.vrWarthogTriggers ", triggers ? "on" : "off", ", d3d9.vrWarthogSeatEyes ", seatEyes ? "on" : "off",
      " (eyes ", g_eyeAbove[0] * 100.0f, " cm over WHDriverSeat, ", g_eyeAbove[1] * 100.0f, " cm over WHGunnerSeat), d3d9.vrWarthogThirdPerson ",
      thirdPerson ? "on (left stick click)" : "off"));
  }


  void vrWarthogNoteButtons(bool rawRight, bool rawLeft, bool rawSneak, bool& takeTriggers, bool& takeSneak) {
    takeTriggers = false;
    takeSneak    = false;
    bool seated = g_seatKind != 0;

    // the triggers: the mod's (RT accelerator / LT brake, the turret's fire on RB), none of ours (fire, magazine...) while seated
    bool on = g_triggersOn && seated;
    vrGamepadWarthogTriggers(on, on && rawRight, on && rawLeft, on && g_seatKind == 2 && rawRight);
    takeTriggers = on;

    if (on && (rawRight != g_trigWasR || rawLeft != g_trigWasL))
      Logger::info(str::format("VR: Warthog triggers: right ", rawRight ? 1 : 0, " left ", rawLeft ? 1 : 0, " handed to the mod as RT ",
        rawRight ? 255 : 0, " LT ", rawLeft ? 255 : 0, g_seatKind == 2 ? " + RB (the turret's fire)" : " (accelerator / brake)"));

    g_trigWasR = on && rawRight;
    g_trigWasL = on && rawLeft;

    // the view: the left stick's click switches first / third person while seated (not the game's: no crouch, no horn)
    if (g_thirdOn && seated) {
      if (rawSneak && !g_sneakWas) {
        g_third = !g_third;
        Logger::info(str::format("VR: Warthog view: ", g_third ? "THIRD person (behind the Warthog)" : "FIRST person (the seat)", " (left stick click)"));
      }

      takeSneak = true;
    }

    g_sneakWas = rawSneak;
  }


  // 03/12 (user: comfort in vehicles; vr_ride_comfort.cpp's horizon lock): the full frame of the vehicle whose seat vrWarthogSeat gives (the
  // same order: our own car, a New Vegas Drivables ride, the Halo Warthog's driver seat): forward with its pitch, up with its roll
  bool vrRideVehicleFrame(VrVector3& forward, VrVector3& up, bool& air, int& legacyLevel) {
    air = false;
    legacyLevel = -1;

    if (vrOwnCarRideFrame(forward, up))
      return true;

    if (vrDrivablesRideFrame(forward, up, air, legacyLevel))
      return true;

    if (!g_seatEyesOn || !g_car || g_seatKind != 1)
      return false;

    uintptr_t root = reference3D(g_car);

    if (!root)
      return false;

    float r[9];

    for (int i = 0; i < 9; i++)
      r[i] = readField<float>(root, VrGame::ObjectWorldRotation + 4 * i);

    VrVector3 f = { r[1], r[4], r[7] }, u = { r[2], r[5], r[8] };
    float fl = vrLength(f), ul = vrLength(u);

    if (fl < 0.5f || fl > 2.0f || ul < 0.5f || ul > 2.0f)
      return false;

    forward = f * (1.0f / fl);
    up = u * (1.0f / ul);
    return true;
  }


  bool vrWarthogSeat(VrGameCameraPose& eye, bool& third) {
    third = false;

    // 30/11 (vr_own_car.cpp): in one of our own cars its seat is the seat (the eyes, the body, the chase view as here)
    if (vrOwnCarSeat(eye, third))
      return true;

    // 02/12 (vr_drivables.cpp): in one of New Vegas Drivables' rides its seat is the seat (the eyes, the body, the chase view as here)
    if (vrDrivablesSeat(eye, third))
      return true;

    if (!g_seatEyesOn || !g_car || g_seatKind == 0)
      return false;

    uintptr_t root = reference3D(g_car);

    if (!root)
      return false;

    if (root != g_seatRoot || (g_nodeGuardOn && g_baseNode && !descendsFrom(g_baseNode, root)))
      refreshNodes(root);   // stage 28 (item 1)


    uintptr_t node = g_seatNode[g_seatKind == 2 ? 1 : 0];

    // 29/11 (d3d9.vrCarModel, vr_car_model.cpp): the Warthog drawn as another car: the driver's seat point is that car's
    if (g_seatKind == 1) {
      static bool ourSaid = false;
      uintptr_t ours = vrCarModelSeatNode();

      if (bool(ours) != ourSaid) {
        ourSaid = bool(ours);
        Logger::info(ours ? "VR: Car model: the driver's seat point is the car model's BarbieDriverSeat (not WHDriverSeat)"
                          : "VR: Car model: the driver's seat point is WHDriverSeat again");
      }

      if (ours)
        node = ours;
    }

    if (!node)
      return false;

    VrVector3 at = readField<VrVector3>(node, VrGame::ObjectWorldTranslation);
    float r[9];

    for (int i = 0; i < 9; i++)
      r[i] = readField<float>(root, VrGame::ObjectWorldRotation + 4 * i);

    // the car's level heading: its model's Y axis (the rotation's second column), as the creature ride's saddle
    VrVector3 f = { r[1], r[4], 0.0f };
    float length = std::hypot(f.x, f.y);

    if (length < 1e-3f)
      return false;

    f = f * (1.0f / length);
    eye.forward  = f;
    eye.up       = { 0.0f, 0.0f, 1.0f };
    eye.right    = { f.y, -f.x, 0.0f };
    eye.position = at + eye.up * (g_eyeAbove[g_seatKind == 2 ? 1 : 0] * VrGameUnitsPerMetre);

    // stage 7 (d3d9.vrWarthogSeatFit): the driver's eyes moved so that the seated body's pelvis lands on WHDriverSeat
    if (g_seatKind == 1 && g_seatFitOn) {
      eye.position = eye.position + eye.right * g_seatFit.x + eye.forward * g_seatFit.y + eye.up * g_seatFit.z;
      g_seatFitAt = at;
      g_seatFitFrame[0] = eye.right;
      g_seatFitFrame[1] = eye.forward;
    }

    // stage 4 (d3d9.vrWarthogTurretAxisEye): the gunner's eyes on the turret's yaw axis (WHTMount turns; WHGunnerSeat goes round it)
    if (g_seatKind == 2 && g_turretAxisOn && g_mountNode)
      eye.position = readField<VrVector3>(g_mountNode, VrGame::ObjectWorldTranslation) + eye.up * (g_turretEyeAbove * VrGameUnitsPerMetre);

    // stage 5 (d3d9.vrWarthogTurretStand): standing behind the gun, the feet where the mod puts the gunner's (WHGunnerCamera), the eyes
    // at the standing height, 30 cm behind the yaw axis along the turret's heading
    float floorZ = 0.0f;

    VrVector3 standEye;

    if (g_seatKind == 2 && warthogStandFloor(floorZ) && turretEye(standEye))
      eye.position = standEye;   // stage 6: from the gun itself (and kept while it is held)

    // stage 8 (d3d9.vrWarthogTurretDrag): at the gun the view's base turns with the turret (the gun's heading)
    if (g_seatKind == 2 && g_turretDragOn && g_muzzle && g_pitchPivot) {
      VrVector3 gun = readField<VrVector3>(g_muzzle, VrGame::ObjectWorldTranslation) - readField<VrVector3>(g_pitchPivot, VrGame::ObjectWorldTranslation);
      VrVector3 gf = { gun.x, gun.y, 0.0f };
      float gl = std::hypot(gf.x, gf.y);

      if (gl > 1e-3f) {
        gf = gf * (1.0f / gl);
        eye.forward = gf;
        eye.right   = { gf.y, -gf.x, 0.0f };
      }
    }

    // stage 8 (d3d9.vrWarthogSeatSteady): rigid with the car's place and heading; the seat's bob on the body lift and the root's height
    // smoothed (once a frame: this is asked several times a frame)
    VrVector3 o, cf, cr;

    // stage 9: the driver's eyes a fixed point of the car's root frame (measured until the seat fit is kept), no smoothing; the turret raw
    float rr[9], rs = 1.0f;
    VrVector3 rt;

    if (g_steadyOn && g_seatKind != 1)
      g_fixedHave = false;

    // stage 12 (d3d9.vrWarthogSeatSteady): the eyes on the VISIBLE seat (as computed above: WHDriverSeat + height + fit, level heading),
    // only the frame-to-frame height jitter taken out (0.08 s, the height alone): the stage 9/10 fixed point turned with the frame's
    // full rotation round a pivot at the ground (the 6de4 bursts: 165-188 cm instead of 205) and is not used any more
    // stage 16: with the drawn car glided (vrWarthogBodyGlideFrame, before this) the eyes are rigid on its seat: no filter of their own
    if (g_steadyOn && g_seatKind == 1 && !vrWarthogGlideActive()) {
      float now = steadyClock();
      float sdt = now - g_steadyLast;

      if (!g_steadyHave || g_steadyKind != 1 || sdt > 0.5f) {
        g_steadyRootZ = eye.position.z;
        g_steadyHave  = true;
        g_steadyKind  = 1;
        g_steadyLast  = now;
      } else if (sdt > 0.002f) {
        g_steadyRootZ += (eye.position.z - g_steadyRootZ) * std::min(1.0f, sdt / 0.08f);
        g_steadyLast   = now;
      }

      eye.position.z = g_steadyRootZ;
    } else if (g_seatKind != 1) {
      g_steadyHave = false;
    }

    // stage 25 (user: 'a camera tem que ficar ACIMA do volante e FIXA, sem mexer, sem chacoalhar, independente de o carro subir ou descer';
    // the b76a bursts: the eyes rigid on the drawn seat while the drawn car still steps 4.6-6.1 cm a frame): d3d9.vrWarthogEyeGimbal: the
    // eye point's WORLD height followed critically damped (d3d9.vrWarthogEyeGimbalSeconds) and kept within d3d9.vrWarthogEyeGimbalRangeCm
    // of the seat's eye point (never into the car or the ground on a climb); horizontally exact, level, the car's heading this frame. And
    // raised so it is d3d9.vrWarthogEyeOverWheelCm over the wheel's rim top (centre + radius) at least
    if (g_seatKind == 1 && g_gimbalOn) {
      uintptr_t wheel = vrCarModelWheelNode() ? vrCarModelWheelNode() : g_wheelNode;
      uintptr_t rim   = vrCarModelWheelRim() ? vrCarModelWheelRim() : g_wheelRim;
      float raise = 0.0f, rimTop = 0.0f;

      if (wheel && rim) {
        VrVector3 c = readField<VrVector3>(wheel, VrGame::ObjectWorldTranslation);
        rimTop = c.z + vrLength(readField<VrVector3>(rim, VrGame::ObjectWorldTranslation) - c);
        raise = std::clamp(rimTop + g_overWheelCm * 0.01f * VrGameUnitsPerMetre - eye.position.z, 0.0f, 0.35f * VrGameUnitsPerMetre);
      }

      float target = eye.position.z + raise;
      float now = steadyClock();
      float sdt = now - g_gimbalLast;

      if (!g_gimbalHave || sdt > 0.5f) {
        g_gimbalZ = target;
        g_gimbalV = 0.0f;
        g_gimbalHave = true;
        g_gimbalLast = now;
      } else if (sdt > 0.002f) {
        float omega = 2.0f / g_gimbalSeconds, x = omega * sdt;
        float e = 1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
        float change = g_gimbalZ - target;
        float temp = (g_gimbalV + omega * change) * sdt;
        g_gimbalV = (g_gimbalV - omega * temp) * e;
        g_gimbalZ = target + (change + temp) * e;
        g_gimbalLast = now;
      }

      float range = g_gimbalRangeCm * 0.01f * VrGameUnitsPerMetre;
      g_gimbalZ = std::clamp(g_gimbalZ, target - range, target + range);
      eye.position.z = g_gimbalZ;
      g_gimbalRaise = raise;
      g_gimbalRimTop = rimTop;
    } else if (g_seatKind != 1) {
      g_gimbalHave = false;
    }

    // stage 26 (user: 'a visao tem que ficar SEMPRE com o olho na direcao do painel/vidro e nao ficar subindo e abaixando'; the 2199 bursts:
    // the gimbal moved the eye against the car up to 12 cm and the raise changed every frame): d3d9.vrWarthogEyeFixed: the eye a FIXED
    // point of the drawn (glided) car body (Body's world frame, the seat node's place): learned while the seat fit settles (3 s), its raise
    // over the wheel's rim (d3d9.vrWarthogEyeOverWheelCm) computed then and kept; afterwards rigid. The view: the car's heading and, with
    // d3d9.vrWarthogEyeFollowPitch, its pitch (roll level), so the dash stays put in the view on slopes
    if (g_seatKind == 1 && g_eyeFixedOn && !g_gimbalOn) {
      uintptr_t frameNode = g_bodyNode ? g_bodyNode : root;
      float br[9];

      for (int i = 0; i < 9; i++)
        br[i] = readField<float>(frameNode, VrGame::ObjectWorldRotation + 4 * i);

      // 30/11 (the 3dc7 log: the eye learned with the Barbie car, 37 cm ahead of its seat point, kept for the buggy: over its wheel): the
      // car model's seat point changed (another model, or the Warthog's own): learned again
      static uintptr_t eyeSeatWas = 0;

      if (vrCarModelSeatNode() != eyeSeatWas) {
        if (g_eyeFixedHave)
          Logger::info("VR: Warthog eyes: the car model changed: the fixed eye learned again on its seat"
            " (30/11: with the seat fit learned again over 3 s too, not the old car's)");

        eyeSeatWas = vrCarModelSeatNode();
        g_eyeFixedHave = false;
        // 30/11 (the 1529 log, L6630: the switch Buggy -> Warthog kept the Buggy's seat fit, 29 cm forward / 15 down, and learned
        // the eye at once with it: 52.5 cm ahead of the new seat, raised 35 cm = the clamp): the fit learned again on the new seat
        g_seatFitTime = 0.0f;
        g_seatFitSaid = false;
      }

      bool learning = !g_eyeFixedHave || (g_seatFitOn && !g_seatFitSaid);

      if (learning) {
        uintptr_t wheel = vrCarModelWheelNode() ? vrCarModelWheelNode() : g_wheelNode;
        uintptr_t rim   = vrCarModelWheelRim() ? vrCarModelWheelRim() : g_wheelRim;
        float raise = 0.0f, rimTop = 0.0f;

        if (wheel && rim) {
          VrVector3 c = readField<VrVector3>(wheel, VrGame::ObjectWorldTranslation);
          rimTop = c.z + vrLength(readField<VrVector3>(rim, VrGame::ObjectWorldTranslation) - c);
          raise = std::clamp(rimTop + g_overWheelCm * 0.01f * VrGameUnitsPerMetre - eye.position.z, 0.0f, 0.35f * VrGameUnitsPerMetre);
        }

        VrVector3 d = eye.position + VrVector3 { 0.0f, 0.0f, raise } - at;
        g_eyeFixedLocal = { br[0] * d.x + br[3] * d.y + br[6] * d.z, br[1] * d.x + br[4] * d.y + br[7] * d.z, br[2] * d.x + br[5] * d.y + br[8] * d.z };
        g_eyeFixedRaise = raise;
        g_eyeFixedRim = rimTop > 0.0f ? (eye.position.z + raise - rimTop) : -999.0f;
        g_eyeFixedHave = true;
        g_eyeFixedSaid = false;
      } else if (!g_eyeFixedSaid) {
        g_eyeFixedSaid = true;
        Logger::info(str::format("VR: Warthog eyes: fixed in the car body (d3d9.vrWarthogEyeFixed): ", g_eyeFixedLocal.x / VrGameUnitsPerMetre * 100.0f, " ",
          g_eyeFixedLocal.y / VrGameUnitsPerMetre * 100.0f, " ", g_eyeFixedLocal.z / VrGameUnitsPerMetre * 100.0f, " cm from the seat point in Body's frame; raised ",
          g_eyeFixedRaise / VrGameUnitsPerMetre * 100.0f, " cm once, so ", g_eyeFixedRim / VrGameUnitsPerMetre * 100.0f,
          " cm over the wheel's rim top; pitch followed ", g_followPitchOn ? "yes" : "no"));
      }

      const VrVector3& l = g_eyeFixedLocal;
      eye.position = at + VrVector3 { br[0] * l.x + br[1] * l.y + br[2] * l.z, br[3] * l.x + br[4] * l.y + br[5] * l.z, br[6] * l.x + br[7] * l.y + br[8] * l.z };

      if (g_followPitchOn) {
        // the body's column that is the car's forward (the level heading above), with its pitch
        VrVector3 c0 = { br[0], br[3], br[6] }, c1 = { br[1], br[4], br[7] };
        float d0 = vrDot(c0, eye.forward), d1 = vrDot(c1, eye.forward);
        VrVector3 fw = std::fabs(d0) >= std::fabs(d1) ? c0 * (d0 < 0.0f ? -1.0f : 1.0f) : c1 * (d1 < 0.0f ? -1.0f : 1.0f);
        float fl = vrLength(fw);
        VrVector3 rt = { fw.y, -fw.x, 0.0f };
        float rl = std::hypot(rt.x, rt.y);

        if (fl > 1e-3f && rl > 1e-3f && std::fabs(fw.z / fl) < 0.8f) {
          fw = fw * (1.0f / fl);
          rt = rt * (1.0f / rl);
          eye.forward = fw;
          eye.right   = rt;
          eye.up      = { rt.y * fw.z - rt.z * fw.y, rt.z * fw.x - rt.x * fw.z, rt.x * fw.y - rt.y * fw.x };
        }
      }
    } else if (g_seatKind != 1) {
      g_eyeFixedHave = false;
    }

    if (false && g_steadyOn && g_seatKind == 1 && rootTransform(rr, rt, rs)) {
      bool learning = !g_fixedHave || (g_seatFitOn && !g_seatFitSaid);

      if (learning) {
        VrVector3 d = (eye.position - rt) * (1.0f / rs);
        g_fixedLocal = { rr[0] * d.x + rr[3] * d.y + rr[6] * d.z, rr[1] * d.x + rr[4] * d.y + rr[7] * d.z, rr[2] * d.x + rr[5] * d.y + rr[8] * d.z };
        g_fixedHave  = true;
        g_fixedSaid  = false;
      } else {
        const VrVector3& l = g_fixedLocal;
        eye.position = rt + VrVector3 { rr[0] * l.x + rr[1] * l.y + rr[2] * l.z, rr[3] * l.x + rr[4] * l.y + rr[5] * l.z, rr[6] * l.x + rr[7] * l.y + rr[8] * l.z } * rs;

        if (!g_fixedSaid) {
          g_fixedSaid = true;
          Logger::info(str::format("VR: Warthog steady: the driver's eyes fixed in the car's frame at ", l.x / VrGameUnitsPerMetre * 100.0f, " ",
            l.y / VrGameUnitsPerMetre * 100.0f, " ", l.z / VrGameUnitsPerMetre * 100.0f, " cm from its root (no smoothing, no bob; d3d9.vrWarthogSeatSteady)"));
        }
      }
    }

    if (false && g_steadyOn && carAxes(o, cf, cr)) {   // stage 8's smoothing (lagged: the eyes sank when the car climbed), kept off
      VrVector3 d = eye.position - o;
      VrVector3 local = { vrDot(d, cr), vrDot(d, cf), d.z };
      float now = steadyClock();
      float dt = now - g_steadyLast;

      if (!g_steadyHave || g_steadyKind != g_seatKind || dt > 0.5f) {
        g_steadyLocal = local;
        g_steadyRootZ = o.z;
        g_steadyHave  = true;
        g_steadyKind  = g_seatKind;
        g_steadyLast  = now;
      } else if (dt > 0.002f) {
        g_steadyLocal = g_steadyLocal + (local - g_steadyLocal) * std::min(1.0f, dt / 0.25f);
        g_steadyRootZ += (o.z - g_steadyRootZ) * std::min(1.0f, dt / 0.12f);
        g_steadyLast  = now;
        g_steadySum     += vrLength(local - g_steadyLocal);
        g_steadyRootSum += std::fabs(o.z - g_steadyRootZ);
        g_steadyCount++;
        g_steadyLogIn -= dt;

        if (g_steadyLogIn <= 0.0f && g_steadyCount) {
          g_steadyLogIn = 2.0f;
          Logger::info(str::format("VR: Warthog steady: in 2 s the seat moved on the car ", g_steadySum / g_steadyCount / VrGameUnitsPerMetre * 100.0f,
            " cm and the car's height ", g_steadyRootSum / g_steadyCount / VrGameUnitsPerMetre * 100.0f, " cm from the smoothed eyes on average (",
            g_steadyCount, " frames; d3d9.vrWarthogSeatSteady)"));
          g_steadySum = g_steadyRootSum = 0.0f;
          g_steadyCount = 0;
        }
      }

      g_steadyOut = VrVector3 { o.x, o.y, g_steadyRootZ } + cr * g_steadyLocal.x + cf * g_steadyLocal.y + VrVector3 { 0.0f, 0.0f, 1.0f } * g_steadyLocal.z;
      eye.position = g_steadyOut;
    }

    third = g_thirdOn && g_third;

    if (g_seatKind == 1)
      g_lastDriverEye = eye.position;
    return true;
  }


  bool vrWarthogThirdHandsAtSeat() {
    return g_thirdHandsAtSeatOn;
  }


  void vrWarthogSteadyConfigure(bool steady, bool thirdHandsAtSeat) {
    g_steadyOn = steady;
    g_thirdHandsAtSeatOn = thirdHandsAtSeat;
    Logger::info(str::format("VR: Warthog steady: d3d9.vrWarthogSeatSteady ", steady ? "on" : "off", ", d3d9.vrWarthogThirdHandsAtSeat ", thirdHandsAtSeat ? "on" : "off"));
  }


  void vrWarthogBodyConfigure(bool ownBody, bool thirdBody, bool turretAxisEye, float turretEyeAbove) {
    g_ownBodyOn      = ownBody;
    g_thirdBodyOn    = thirdBody;
    g_turretAxisOn   = turretAxisEye;
    g_turretEyeAbove = std::clamp(turretEyeAbove, 0.0f, 3.0f);
    Logger::info(str::format("VR: Warthog body: d3d9.vrWarthogOwnBody ", ownBody ? "on" : "off", ", d3d9.vrWarthogThirdBody ", thirdBody ? "on" : "off",
      ", d3d9.vrWarthogTurretAxisEye ", turretAxisEye ? "on" : "off", " (", g_turretEyeAbove * 100.0f, " cm over the turret's yaw pivot)"));
  }


  bool vrWarthogThirdBody() {
    return g_thirdBodyOn;
  }


  float vrWarthogTurretYaw() {
    if (!g_mountNode || g_seatKind != 2)
      return -999.0f;

    float r1 = readField<float>(g_mountNode, VrGame::ObjectWorldRotation + 4);
    float r4 = readField<float>(g_mountNode, VrGame::ObjectWorldRotation + 16);
    return std::atan2(r1, r4) * 57.2957795f;
  }

  // ------------------------------------------------------------------------------------------------------------------------------
  // 29/11 stage 5: the wheel and the gun by hand; one body (see fnvvr-aviao/scripts/patch_warthog_hands.py)
  namespace {
    bool  g_wheelHandsOn  = true;    // d3d9.vrWarthogWheelHands
    float g_wheelDegrees  = 90.0f;   // d3d9.vrWarthogWheelDegrees: the wheel turned this far = full lock
    bool  g_turretHandsOn = true;    // d3d9.vrWarthogTurretHands
    bool  g_oneBodyOn     = true;    // d3d9.vrWarthogOneBody

    bool  g_wheelHeld[2] = { false, false };
    float g_wheelAngle   = 0.0f;     // degrees, anticlockwise as the driver sees it
    float g_wheelLast    = 0.0f;
    int   g_wheelCount   = 0;
    float g_wheelSaid    = 0.0f;
    bool  g_gunHeld[2]   = { false, false };
    bool  g_dragOn = false;
    bool  g_turretAimInit = false;
    float g_wantYaw = 0.0f, g_wantPitch = 0.0f, g_dragLateral0 = 0.0f, g_turretAimSaid = 0.0f;
    int   g_dragHands = 0;
    float g_dragGunYaw = 0.0f, g_dragGunPitch = 0.0f, g_dragHandsYaw = 0.0f, g_dragHandsZ = 0.0f, g_turretSaid = 0.0f;
    int   g_gunGripOf[2] = { 0, 1 };
    VrVector3 g_gunTakeFrom[2] = { };   // stage 19: where the hand took the handle (from it)
    float g_gunTakeT[2] = { 1.0f, 1.0f };
    bool  g_pinOn[2]     = { false, false };
    VrVector3 g_pinAt[2];
    void* g_aimScript    = nullptr;
    bool  g_aimTried     = false;
    bool  g_aimOn        = false;
    float g_aimSaid      = 0.0f;
    uintptr_t g_culledRoot = 0;
    bool  g_oneBodySaid  = false;
    float g_bodyDiagIn   = -1.0f;
    int   g_bodyDiagKind = 0;

    VrVector3 worldAt(uintptr_t node) {
      return readField<VrVector3>(node, VrGame::ObjectWorldTranslation);
    }

    bool carFrame(VrVector3& f, VrVector3& r) {
      if (!g_seatRoot)
        return false;

      f = { readField<float>(g_seatRoot, VrGame::ObjectWorldRotation + 4), readField<float>(g_seatRoot, VrGame::ObjectWorldRotation + 16), 0.0f };
      float l = std::hypot(f.x, f.y);

      if (l < 1e-3f)
        return false;

      f = f * (1.0f / l);
      r = { f.y, -f.x, 0.0f };
      return true;
    }

    void sendAim(bool on, const VrVector3& d) {
      wqEnsure_aim();   // stage 28: compiled ahead (wqPrecompileStep)

      double value = 0.0;

      if (g_aimScript)
        vrNvseNumberRefNumbers(g_aimScript, reinterpret_cast<void*>(player()), on ? 1.0f : 0.0f, d.x, d.y, d.z, value);

      g_aimOn = on;
    }

    void releaseHands(const char* why) {
      if (g_wheelHeld[0] || g_wheelHeld[1])
        Logger::info(str::format("VR: Warthog hands: the wheel let go (", why, ")"));

      if (g_gunHeld[0] || g_gunHeld[1])
        Logger::info(str::format("VR: Warthog hands: the gun let go (", why, ")"));

      g_wheelHeld[0] = g_wheelHeld[1] = false;
      g_gunHeld[0] = g_gunHeld[1] = false;
      g_dragOn = false;
      g_dragHands = 0;
      g_turretAimInit = false;
      freezeTurretEye(false);
      g_pinOn[0] = g_pinOn[1] = false;
      g_wheelAngle = 0.0f;
      g_wheelCount = 0;
      vrGamepadWarthogStick(false, 0.0f);

      if (g_aimOn)
        sendAim(false, { 0.0f, 1.0f, 0.0f });
    }

    // the drawn tree's meshes within this far of the eyes, for the diagnostic
    std::string nearMeshes(uintptr_t root, const VrVector3& eye, float metres, uint32_t most) {
      std::string list;
      uint32_t found = 0;

      if (!root)
        return " none";

      vrVisitGameObjects(root, 40, [&] (uintptr_t obj, uint32_t) {
        if (found >= most)
          return;

        uintptr_t t = readField<uintptr_t>(obj, 0);
        uintptr_t asGeometry = t ? readField<uintptr_t>(t, 0x18) : 0;

        if (!isCode(asGeometry))
          return;

        uintptr_t geometry = reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(asGeometry)(obj, nullptr);

        if (!geometry || !VrGameMemory::readable(geometry, 0xC0))
          return;

        uintptr_t bound = readField<uintptr_t>(geometry, VrGame::ObjectWorldBound);

        if (!bound || !VrGameMemory::readable(bound, 16))
          return;

        VrVector3 c = readField<VrVector3>(bound, 0);
        float d = vrLength(c - eye) / VrGameUnitsPerMetre;

        if (d > metres)
          return;

        const char* label = readField<const char*>(geometry, VrGame::ObjectName);
        uint32_t flags = readField<uint32_t>(geometry, VrGame::ObjectFlags);
        found++;
        list += str::format(" '", label && VrGameMemory::readable(reinterpret_cast<uintptr_t>(label), 1) ? label : "?", "'",
          (flags & VrGame::ObjectFlagAppCulled) ? " CULLED" : "", " ", d, " m");
      });

      return list.empty() ? std::string(" none") : list;
    }
  }


  void vrWarthogViewConfigure(bool keepModView, bool turretDrag) {
    g_keepModViewOn = keepModView;
    g_turretDragOn  = turretDrag;
    Logger::info(str::format("VR: Warthog view: d3d9.vrWarthogKeepModView ", keepModView ? "on" : "off", ", d3d9.vrWarthogTurretDrag ", turretDrag ? "on" : "off"));
  }


  bool vrWarthogHoldsView() {
    return g_keepModViewOn && g_seatKind != 0;
  }


  void vrWarthogHandsConfigure(bool wheelHands, float wheelDegrees, bool turretHands, bool turretStand, bool oneBody) {
    g_wheelHandsOn  = wheelHands;
    g_wheelDegrees  = std::clamp(wheelDegrees, 20.0f, 540.0f);
    g_turretHandsOn = turretHands;
    g_turretStandOn = turretStand;
    g_oneBodyOn     = oneBody;
    Logger::info(str::format("VR: Warthog hands: d3d9.vrWarthogWheelHands ", wheelHands ? "on" : "off", " (full lock at ", g_wheelDegrees,
      " degrees), d3d9.vrWarthogTurretHands ", turretHands ? "on" : "off", ", d3d9.vrWarthogTurretStand ", turretStand ? "on" : "off",
      ", d3d9.vrWarthogOneBody ", oneBody ? "on" : "off"));
  }


  bool vrWarthogStanding(float& floorZ) {
    // 02/12 c (vr_drivables.cpp, d3d9.vrDrivablesStanding): a New Vegas Drivables ride with a standing rider (skateboard, pogo stick...)
    if (vrDrivablesStanding(floorZ))
      return true;

    return warthogStandFloor(floorZ);
  }


  void vrWarthogHands(const VrWarthogHandsInput& in, float dt, bool& takeGrips, bool& takeTurn) {
    takeGrips = false;
    takeTurn  = false;

    if (in.live && g_seatKind != 0 && g_nodeGuardOn)
      syncNodes();   // stage 28 (item 1): the hands run before vrWarthogSeat in the frame

    if (!in.live || g_seatKind == 0 || !g_seatRoot) {
      releaseHands(!in.live ? "not in game" : "not seated");
      return;
    }

    VrVector3 f, r;

    if (!carFrame(f, r)) {
      releaseHands("no frame");
      return;
    }

    const VrVector3 up = { 0.0f, 0.0f, 1.0f };

    // (A) the wheel
    // 29/11 (d3d9.vrCarModel): the Warthog drawn as another car: its wheel's centre and rim
    uintptr_t wheelNode = vrCarModelWheelNode() ? vrCarModelWheelNode() : g_wheelNode;
    uintptr_t wheelRim  = vrCarModelWheelNode() ? vrCarModelWheelRim() : g_wheelRim;

    if (g_seatKind == 1 && g_wheelHandsOn && wheelNode) {
      VrVector3 c = worldAt(wheelNode);
      float rim = wheelRim ? vrLength(worldAt(wheelRim) - c) : 0.12f * VrGameUnitsPerMetre;
      int before = int(g_wheelHeld[0]) + int(g_wheelHeld[1]);

      for (int h = 0; h < 2; h++) {
        bool was = g_wheelHeld[h];
        g_wheelHeld[h] = in.tracked[h] && in.grip[h] && (was || vrLength(in.hand[h] - c) < 0.22f * VrGameUnitsPerMetre);

        if (g_wheelHeld[h] != was)
          Logger::info(str::format("VR: Warthog hands: the wheel ", g_wheelHeld[h] ? "taken" : "let go", " by the ", h ? "right" : "left", " hand (",
            vrLength(in.hand[h] - c) / VrGameUnitsPerMetre * 100.0f, " cm from its centre)"));
      }

      int count = int(g_wheelHeld[0]) + int(g_wheelHeld[1]);
      auto angleOf = [&] (const VrVector3& v) { return std::atan2(vrDot(v, up), vrDot(v, r)) * 57.2957795f; };
      float now = count == 2 ? angleOf(in.hand[1] - in.hand[0]) : count == 1 ? angleOf(in.hand[g_wheelHeld[1] ? 1 : 0] - c) : 0.0f;

      if (count == 0) {
        g_wheelAngle = 0.0f;
        vrGamepadWarthogStick(false, 0.0f);
      } else {
        if (count != before || count != g_wheelCount) {
          g_wheelLast = now;   // a hand taken or let go: no jump
        } else {
          float d = now - g_wheelLast;

          while (d > 180.0f) d -= 360.0f;
          while (d < -180.0f) d += 360.0f;

          g_wheelAngle = std::clamp(g_wheelAngle + d, -g_wheelDegrees * 1.5f, g_wheelDegrees * 1.5f);
          g_wheelLast = now;
        }

        // clockwise (the angle going down, as the driver sees it) steers right
        float steer = std::clamp(-g_wheelAngle / g_wheelDegrees, -1.0f, 1.0f);
        vrGamepadWarthogStick(true, steer);
        takeGrips = true;
        g_wheelSaid += dt;

        if (g_wheelSaid >= 2.0f) {
          g_wheelSaid = 0.0f;
          Logger::info(str::format("VR: Warthog hands: the wheel held by ", count, " hand(s): turned ", g_wheelAngle, " degrees, the steering sent ", steer));
        }
      }

      g_wheelCount = count;

      for (int h = 0; h < 2; h++) {
        g_pinOn[h] = g_wheelHeld[h];

        if (g_wheelHeld[h]) {
          VrVector3 v = in.hand[h] - c;
          v = v - f * vrDot(v, f);
          float l = vrLength(v);
          g_pinAt[h] = l > 1e-3f ? c + v * (rim / l) : c + r * (h ? rim : -rim);
        }
      }
    } else if (g_wheelHeld[0] || g_wheelHeld[1]) {
      releaseHands("out of the driver's seat");
    }

    // (B) the gun
    if (g_seatKind == 2 && g_turretHandsOn && g_gunGrip[0] && g_gunGrip[1]) {
      VrVector3 grip[2] = { worldAt(g_gunGrip[0]), worldAt(g_gunGrip[1]) };

      for (int h = 0; h < 2; h++) {
        bool was = g_gunHeld[h];
        float d0 = vrLength(in.hand[h] - grip[0]), d1 = vrLength(in.hand[h] - grip[1]);

        if (!was)
          g_gunGripOf[h] = g_gripBySide ? h : (d0 <= d1 ? 0 : 1);

        // stage 21 (the 79f3 log: no 'gun taken' in the whole session; the turret frame lines put his hands 40-68 cm OVER the grips and
        // 20-27 cm behind them, a seated player's hands, never within stage 19's 25 cm): Filthy Casual TTR's grab-local offset (MIT): a grip
        // closed with a handle within d3d9.vrWarthogTurretGrabCm (70) takes it from where the hand is; the drawn hand eased onto the handle
        // (100 ms smoothstep) and kept there; let go when the grip opens or the real hand moves 40 cm from where it took the handle (in the
        // gun's frame, so the gun's own turn does not let go). Every press logged
        static bool gripWas[2] = { false, false };
        bool pressed = in.grip[h] && !gripWas[h];
        gripWas[h] = in.grip[h];
        float nearest = g_gripBySide ? (h ? d1 : d0) : std::min(d0, d1);
        float drift = 0.0f;

        if (was) {
          VrVector3 now3 = in.hand[h] - grip[g_gunGripOf[h]];
          drift = vrLength(now3 - g_gunTakeFrom[h]);
        }

        if (!was)
          g_gunHeld[h] = in.tracked[h] && in.grip[h] && pressed && nearest < g_turretGrabCm * 0.01f * VrGameUnitsPerMetre;
        else
          g_gunHeld[h] = in.tracked[h] && in.grip[h] && drift < 0.40f * VrGameUnitsPerMetre;

        if (pressed && !was)
          Logger::info(str::format("VR: Warthog hands: the ", h ? "right" : "left", " grip closed, the nearest handle ", nearest / VrGameUnitsPerMetre * 100.0f,
            " cm away: ", g_gunHeld[h] ? "TAKEN" : str::format("refused (over d3d9.vrWarthogTurretGrabCm ", g_turretGrabCm, ")")));

        if (g_gunHeld[h] && !was) {
          g_gunTakeFrom[h] = in.hand[h] - grip[g_gunGripOf[h]];
          g_gunTakeT[h] = 0.0f;
        }

        if (was && !g_gunHeld[h] && in.grip[h])
          Logger::info(str::format("VR: Warthog hands: the ", h ? "right" : "left", " hand let go of the gun: moved ", drift / VrGameUnitsPerMetre * 100.0f,
            " cm from where it took the handle"));

        if (g_gunHeld[h] != was)
          Logger::info(str::format("VR: Warthog hands: the gun ", g_gunHeld[h] ? "taken" : "let go", " by the ", h ? "right" : "left", " hand (its ",
            g_gunGripOf[h] ? "right" : "left", " grip ", std::min(d0, d1) / VrGameUnitsPerMetre * 100.0f, " cm away)"));

        g_pinOn[h] = g_gunHeld[h];

        if (g_gunHeld[h]) {
          g_gunTakeT[h] = std::min(1.0f, g_gunTakeT[h] + dt / 0.1f);
          float s = g_gunTakeT[h] * g_gunTakeT[h] * (3.0f - 2.0f * g_gunTakeT[h]);
          g_pinAt[h] = grip[g_gunGripOf[h]] + g_gunTakeFrom[h] * (1.0f - s);
        }
      }

      // stage 8 (d3d9.vrWarthogTurretDrag): the turret's aim always ours while manned (else the mod aims by the rendered camera, which turns
      // with the turret now: a loop): held, the handles pushed left / right of where they were taken turn it (in the turret's own frame,
      // which turns with it: a rate, not a place), their height pitches it; not held, the right stick turns and pitches it
      if (g_turretDragOn) {
        VrVector3 gun = (g_muzzle && g_pitchPivot) ? worldAt(g_muzzle) - worldAt(g_pitchPivot) : f;
        float gunYaw = std::atan2(gun.x, gun.y) * 57.2957795f;
        float gunPitch = std::atan2(gun.z, std::hypot(gun.x, gun.y)) * 57.2957795f;
        VrVector3 gf = { gun.x, gun.y, 0.0f };
        float gl = std::hypot(gf.x, gf.y);
        gf = gl > 1e-3f ? gf * (1.0f / gl) : f;
        VrVector3 gr = { gf.y, -gf.x, 0.0f };

        if (!g_turretAimInit) {
          g_turretAimInit = true;
          g_wantYaw   = gunYaw;
          g_wantPitch = std::clamp(gunPitch, -20.0f, 60.0f);
          Logger::info(str::format("VR: Warthog turret: the aim is ours (the gun at heading ", gunYaw, ", ", gunPitch, " up): the handles or the right stick turn it, the gunner with it"));
        }

        VrVector3 m = { 0.0f, 0.0f, 0.0f };
        int n = 0;

        for (int h = 0; h < 2; h++)
          if (g_gunHeld[h]) { m = m + in.hand[h]; n++; }

        float rate = 0.0f;

        if (n > 0) {
          m = m * (1.0f / float(n));
          VrVector3 eye;

          if (!turretEye(eye))
            eye = m - gf * (0.45f * VrGameUnitsPerMetre);

          float lateral = vrDot(m - eye, gr);

          if (!g_dragOn || n != g_dragHands) {
            g_dragLateral0 = lateral;
            g_dragHandsZ   = m.z;
            g_dragGunPitch = g_wantPitch;
            g_dragOn       = true;
            g_dragHands    = n;
            Logger::info(str::format("VR: Warthog turret: held by ", n, " hand(s): push the handles left / right to turn, up / down to pitch"));
          }

          float off = (lateral - g_dragLateral0) / VrGameUnitsPerMetre * 100.0f;   // cm, right +
          rate = std::fabs(off) > 2.0f ? std::clamp((off - std::copysign(2.0f, off)) * 6.0f, -150.0f, 150.0f) : 0.0f;

          // stage 19: the right stick turns the gun (and him with it) while held too
          if (std::fabs(in.stick.x) > 0.15f)
            rate = std::clamp(rate + in.stick.x * 90.0f, -150.0f, 150.0f);
          g_wantPitch = std::clamp(g_dragGunPitch + std::atan2(g_dragHandsZ - m.z, 0.42f * VrGameUnitsPerMetre) * 57.2957795f, -20.0f, 60.0f);
        } else {
          if (g_dragOn) {
            g_dragOn = false;
            g_dragHands = 0;
            Logger::info("VR: Warthog turret: the handles let go (the right stick turns it now)");
          }

          rate = std::fabs(in.stick.x) > 0.15f ? in.stick.x * 90.0f : 0.0f;

          if (std::fabs(in.stick.y) > 0.15f)
            g_wantPitch = std::clamp(g_wantPitch + in.stick.y * 45.0f * dt, -20.0f, 60.0f);
        }

        g_wantYaw += rate * dt;
        float lead = g_wantYaw - gunYaw;

        while (lead > 180.0f) lead -= 360.0f;
        while (lead < -180.0f) lead += 360.0f;

        g_wantYaw = gunYaw + std::clamp(lead, -30.0f, 30.0f);   // never far ahead of the gun
        float y = g_wantYaw / 57.2957795f, p = g_wantPitch / 57.2957795f;
        sendAim(true, { std::sin(y) * std::cos(p), std::cos(y) * std::cos(p), std::sin(p) });
        takeTurn  = true;
        takeGrips = n > 0;
        g_turretAimSaid += dt;

        if (g_turretAimSaid >= 2.0f && (n > 0 || rate != 0.0f)) {
          g_turretAimSaid = 0.0f;
          Logger::info(str::format("VR: Warthog turret: ", n > 0 ? "the handles" : "the right stick", " turn it at ", rate, " degrees/s; wanted heading ",
            g_wantYaw, ", ", g_wantPitch, " up; the gun at ", gunYaw, ", ", gunPitch, "; the mod's lowest pitch at this turret yaw (its bore floor, clears the car) ",
            turretFloor()));
        }
      } else if (g_gunHeld[0] || g_gunHeld[1]) {
        VrVector3 d = { 0.0f, 0.0f, 0.0f };

        for (int h = 0; h < 2; h++)
          if (g_gunHeld[h])
            d = d + in.aim[h];

        float l = vrLength(d);
        d = l > 1e-3f ? d * (1.0f / l) : f;
        sendAim(true, d);
        takeGrips = true;
        takeTurn  = true;
      } else if (g_aimOn) {
        sendAim(false, f);
      }

      freezeTurretEye(false);

      // every 1 s while manned: where the eyes are against the gun, the turret, the hands
      g_turretSaid += dt;

      if (g_turretSaid >= 1.0f) {
        g_turretSaid = 0.0f;
        VrVector3 eye, gm = (grip[0] + grip[1]) * 0.5f;
        bool haveEye = turretEye(eye);
        VrVector3 pivot = worldAt(g_mountNode), feet = g_gunnerFeet ? worldAt(g_gunnerFeet) : pivot;
        VrVector3 gun = g_muzzle && g_pitchPivot ? worldAt(g_muzzle) - worldAt(g_pitchPivot) : f;
        float cm = 100.0f / VrGameUnitsPerMetre;
        {
          // stage 19: in the gun's frame (from the grips' middle: ahead along the gun's level heading, right, up), cm
          VrVector3 hf = { gun.x, gun.y, 0.0f };
          float hl = std::hypot(hf.x, hf.y);
          hf = hl > 1e-3f ? hf * (1.0f / hl) : f;
          VrVector3 hr = { hf.y, -hf.x, 0.0f };
          float fz = 0.0f;
          bool hasFloor = warthogStandFloor(fz);
          auto gf3 = [&] (const VrVector3& p) { VrVector3 d = p - gm; return str::format(int(vrDot(d, hf) * cm), " ", int(vrDot(d, hr) * cm), " ", int(d.z * cm)); };
          VrVector3 feetAt = { eye.x, eye.y, hasFloor ? fz : eye.z };
          Logger::info(str::format("VR: Warthog turret frame (cm from the grips' middle: ahead right up): feet ", gf3(feetAt), " | eyes ", gf3(eye),
            " | yaw pivot ", gf3(pivot), " | pitch pivot ", g_pitchPivot ? gf3(worldAt(g_pitchPivot)) : std::string("-"), " | WHGunnerCamera ", gf3(feet),
            " | hands L ", gf3(in.hand[0]), " R ", gf3(in.hand[1]), " | standing eyes ", standingEyes() * 100.0f, " cm, d3d9.vrWarthogTurretBack ", g_turretBack * 100.0f));
        }
        Logger::info(str::format("VR: Warthog turret: eyes ", haveEye ? "" : "(none) ", vrLength(eye - gm) * cm, " cm from the grips (", (eye.z - gm.z) * cm,
          " over), ", vrLength(VrVector3 { eye.x - pivot.x, eye.y - pivot.y, 0.0f }) * cm, " cm from the yaw axis, ", (eye.z - feet.z) * cm,
          " cm over WHGunnerCamera; the gun heading ", std::atan2(gun.x, gun.y) * 57.2957795f, ", ", std::atan2(gun.z, std::hypot(gun.x, gun.y)) * 57.2957795f,
          " up; held L ", g_gunHeld[0] ? 1 : 0, " R ", g_gunHeld[1] ? 1 : 0, ", hands from the grips L ", vrLength(in.hand[0] - grip[0]) * cm, " R ",
          vrLength(in.hand[1] - grip[1]) * cm, " cm; eyes kept ", g_turretFrozen ? 1 : 0));
      }
    } else if (g_gunHeld[0] || g_gunHeld[1] || g_aimOn) {
      releaseHands("out of the turret");
    }
  }


  // 29/11 (vr_car_model.cpp): the wheel as the hands turn it, read only
  bool vrWarthogWheelTurn(float& degrees, float& fullLock) {
    fullLock = g_wheelDegrees;
    degrees  = (g_wheelHeld[0] || g_wheelHeld[1]) && g_seatKind == 1 ? g_wheelAngle : 0.0f;
    return g_wheelHeld[0] || g_wheelHeld[1];
  }


  bool vrAircraftHeliHandPin(uint32_t hand, VrVector3& at);   // vr_aircraft.cpp (05/12 build A)


  bool vrWarthogHandPin(uint32_t hand, VrVector3& at) {
    if (vrAircraftHeliHandPin(hand, at))   // 05/12 build A: the personal helicopters' collective / cyclic in the hands
      return true;

    if (vrDoorGunHandPin(hand, at))   // 04/12: our Vertibird's door gun's handles (vr_door_gun.cpp)
      return true;

    if (vrOwnCarHandPin(hand, at))   // 30/11: our own car's wheel
      return true;

    if (vrDrivablesHandPin(hand, at))   // 03/12 a: a New Vegas Drivables ride's grips (handlebars, reins)
      return true;

    if (hand > 1 || !g_pinOn[hand])
      return false;

    at = g_pinAt[hand];
    return true;
  }


  void vrWarthogOneBodyFrame(bool seated, const VrVector3& eye, float dt) {
    // the player's third-person root (ref +0x64 render state, +0x14 its root: as the Titan's first-person guard)
    uintptr_t who = player();
    uintptr_t state = who ? readField<uintptr_t>(who, 0x64) : 0;
    uintptr_t third = state ? readField<uintptr_t>(state, 0x14) : 0;

    // stage 6: only with the game in FIRST person and the first-person model shown (the Titan's rule: the game sets its first-person pass,
    // where our hands are, up only with exactly one of the two culled); in its third person the game's draw is our posed body
    uintptr_t fpRoot = who ? readField<uintptr_t>(who, VrGame::PlayerFirstPersonRoot) : 0;
    bool gameFirst = who && !readField<uint8_t>(who, VrGame::PlayerThirdPerson) && fpRoot
      && !(readField<uint32_t>(fpRoot, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled);

    if (seated && g_oneBodyOn && third && gameFirst) {
      uint32_t flags = readField<uint32_t>(third, VrGame::ObjectFlags);

      if (!(flags & VrGame::ObjectFlagAppCulled) && VrGameMemory::readable(third + VrGame::ObjectFlags, 4)) {
        *reinterpret_cast<uint32_t*>(third + VrGame::ObjectFlags) = flags | VrGame::ObjectFlagAppCulled;
        g_culledRoot = third;

        if (!g_oneBodySaid) {
          g_oneBodySaid = true;
          Logger::info(str::format("VR: Warthog body: the game's own third-person draw of the player culled while seated (third person byte ",
            int(readField<uint8_t>(who, VrGame::PlayerThirdPerson)), "; our body shows it in its own pass; d3d9.vrWarthogOneBody)"));
        }
      }
    } else if (g_culledRoot) {
      if (g_culledRoot == third && VrGameMemory::readable(third + VrGame::ObjectFlags, 4))
        *reinterpret_cast<uint32_t*>(third + VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;

      g_culledRoot = 0;
      g_oneBodySaid = false;
      Logger::info("VR: Warthog body: the game's third-person draw of the player given back (not seated)");
    }

    // diagnostic: what is drawn near the eyes, 1 s after sitting and every 15 s
    if (!seated) {
      g_bodyDiagIn = -1.0f;
      return;
    }

    if (g_bodyDiagIn < 0.0f || g_bodyDiagKind != g_seatKind) {
      g_bodyDiagIn = 1.0f;
      g_bodyDiagKind = g_seatKind;
    }

    g_bodyDiagIn -= dt;

    if (g_bodyDiagIn > 0.0f)
      return;

    g_bodyDiagIn = 15.0f;
    uintptr_t fp = who ? readField<uintptr_t>(who, VrGame::PlayerFirstPersonRoot) : 0;
    Logger::info(str::format("VR: Warthog body diag: ", g_seatKind == 2 ? "turret" : "driver", "; third person byte ", who ? int(readField<uint8_t>(who, VrGame::PlayerThirdPerson)) : -1,
      ", the third-person root flags 0x", std::hex, third ? readField<uint32_t>(third, VrGame::ObjectFlags) : 0u, ", the first-person root flags 0x",
      fp ? readField<uint32_t>(fp, VrGame::ObjectFlags) : 0u, std::dec, " | third-person meshes within 1.2 m:", nearMeshes(third, eye, 1.2f, 14),
      " | first-person:", nearMeshes(fp, eye, 1.2f, 10), " | the car's:", nearMeshes(g_seatRoot, eye, 1.0f, 8)));
  }

  // ------------------------------------------------------------------------------------------------------------------------------
  // 29/11 stage 7: the game kept in first person while the Warthog seat is ours; the driver's eyes fitted to the seated body
  namespace {
    using SetFirstPersonFn = void (__thiscall*)(uintptr_t player, uint8_t first);
    uint8_t* g_setFirstPersonTrampoline = nullptr;
    uint32_t g_thirdRefused = 0;

    void __fastcall setFirstPersonHook(uintptr_t player, void*, uint8_t first) {
      // 02/12 (vr_drivables.cpp, d3d9.vrDrivablesFirstPerson): New Vegas Drivables' switch to third person in its rides refused too
      if (!first && vrDrivablesRefuseThirdPerson())
        return;

      if (!first && g_blockThirdOn && g_seatKind != 0) {
        if (g_thirdRefused++ < 8)
          Logger::info(str::format("VR: Warthog view: the switch to third person refused (", g_seatKind == 2 ? "turret" : "driver",
            " seat ours; the mod's ToggleFirstPerson 0; ", g_thirdRefused, " so far; d3d9.vrWarthogBlockThirdPerson)"));
        return;
      }

      reinterpret_cast<SetFirstPersonFn>(g_setFirstPersonTrampoline)(player, first);
    }
  }


  void vrWarthogViewGuardInstall(bool on) {
    g_blockThirdOn = on;

    if (on)
      vrSetFirstPersonGuardEnsure("the Warthog seat (d3d9.vrWarthogBlockThirdPerson)");
  }


  // 02/12: the hook installed once for whoever asks first (the Warthog, New Vegas Drivables' rides); each asks its own flag in it
  bool vrSetFirstPersonNow() {
    uintptr_t pc = VrGameMemory::readable(VrGame::Player, 4) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;

    if (!pc)
      return false;

    if (g_setFirstPersonTrampoline)
      reinterpret_cast<SetFirstPersonFn>(g_setFirstPersonTrampoline)(pc, 1);
    else if (VrGameMemory::matches(VrGame::SetFirstPerson, VrGame::SetFirstPersonPrologue, sizeof(VrGame::SetFirstPersonPrologue)))
      reinterpret_cast<SetFirstPersonFn>(VrGame::SetFirstPerson)(pc, 1);
    else
      return false;

    return true;
  }


  void vrSetFirstPersonGuardEnsure(const char* who) {
    if (g_setFirstPersonTrampoline) {
      Logger::info(str::format("VR: Warthog view: SetFirstPerson already hooked; the switch to third person also refused for ", who));
      return;
    }

    // PlayerCharacter::SetFirstPerson 0x00950110: push ebp / mov ebp,esp / sub esp,8 (6 bytes, nothing relative), then the rest
    static const uint8_t head[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08 };

    if (!VrGameMemory::matches(VrGame::SetFirstPerson, VrGame::SetFirstPersonPrologue, sizeof(VrGame::SetFirstPersonPrologue))) {
      Logger::warn("VR: Warthog view: SetFirstPerson 0x950110 is not the expected code (another plugin hooks it?): the third person is not blocked");
      return;
    }

    auto* tramp = static_cast<uint8_t*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));

    if (!tramp) {
      Logger::warn("VR: Warthog view: no memory for the SetFirstPerson trampoline: the third person is not blocked");
      return;
    }

    std::memcpy(tramp, head, sizeof(head));
    tramp[6] = 0xE9;
    int32_t back = int32_t(VrGame::SetFirstPerson + sizeof(head)) - int32_t(uintptr_t(tramp) + 11);
    std::memcpy(tramp + 7, &back, 4);

    uint8_t jump[6] = { 0xE9, 0, 0, 0, 0, 0x90 };
    int32_t to = int32_t(uintptr_t(&setFirstPersonHook)) - int32_t(VrGame::SetFirstPerson + 5);
    std::memcpy(jump + 1, &to, 4);
    g_setFirstPersonTrampoline = tramp;

    if (!VrGameMemory::replaceBytes(VrGame::SetFirstPerson, head, jump, sizeof(jump))) {
      g_setFirstPersonTrampoline = nullptr;
      VirtualFree(tramp, 0, MEM_RELEASE);
      Logger::warn("VR: Warthog view: SetFirstPerson could not be hooked: the third person is not blocked");
      return;
    }

    Logger::info(str::format("VR: Warthog view: SetFirstPerson hooked: the switch to third person refused for ", who));
  }


  void vrWarthogSeatFitConfigure(bool on) {
    g_seatFitOn = on;
    Logger::info(str::format("VR: Warthog seat fit: d3d9.vrWarthogSeatFit ", on ? "on" : "off", " (the driver's eyes moved so the seated pelvis is on WHDriverSeat)"));
  }


  void vrWarthogBodyPelvis(bool has, const VrVector3& pelvis, float dt) {
    vrOwnCarBodyPelvis(has, pelvis, dt);   // 30/11: our own car's seat fit (nothing out of its seats)

    g_hasPelvis = has;

    if (has)
      g_lastPelvis = pelvis;

    if (g_seatKind != 1 || !g_seatFitOn) {
      g_seatFitTime = 0.0f;
      g_seatFitSaid = false;

      // stage 11: the fit is kept between boardings (the eyes on the seat at once next time)

      return;
    }

    if (!has)
      return;

    // stage 18 (user: 'muito baixo sentado, meu corpo abaixo do banco'): every 5 s in the car model, where the body and eyes are
    {
      static float fitLogIn = 0.0f;
      float cushion = 0.0f, screenTop = 0.0f, wheel = 0.0f;
      fitLogIn -= dt;

      if (fitLogIn <= 0.0f && vrCarModelHeights(cushion, screenTop, wheel)) {
        fitLogIn = 5.0f;
        const float cm = 100.0f / VrGameUnitsPerMetre;
        Logger::info(str::format("VR: Car model fit: the pelvis ", (pelvis.z - cushion) * cm, " cm over the cushion; the eyes ", (g_lastDriverEye.z - cushion) * cm,
          " cm over the cushion, ", (g_lastDriverEye.z - wheel) * cm, " cm over the wheel's centre, ", (g_lastDriverEye.z - screenTop) * cm,
          " cm over the windshield's top (d3d9.vrCarModelSeatUp / vrWarthogEyeAboveSeat)"));
      }
    }

    g_seatFitTime += dt;

    // for 3 s after sitting: the eyes' base moved by the pelvis's distance from the seat (the body follows the base), then kept
    if (g_seatPhase != 2) {   // stage 12: not while the mod's climb-in plays (the pelvis is not on the seat yet)
      g_seatFitTime = 0.0f;
      return;
    }

    if (g_seatFitTime <= 3.0f) {
      VrVector3 e = g_seatFitAt - pelvis;
      VrVector3 inSeat = { vrDot(e, g_seatFitFrame[0]), vrDot(e, g_seatFitFrame[1]), e.z };
      float k = std::min(1.0f, dt * 2.0f);
      const float most = 0.45f * VrGameUnitsPerMetre;
      const float mostUp = 0.15f * VrGameUnitsPerMetre;   // stage 12: the 6de4 log, +45 cm (the clamp) from a body not yet seated
      g_seatFit = { std::clamp(g_seatFit.x + inSeat.x * k, -most, most), std::clamp(g_seatFit.y + inSeat.y * k, -most, most),
                    std::clamp(g_seatFit.z + inSeat.z * k, -mostUp, mostUp) };
    } else if (!g_seatFitSaid) {
      g_seatFitSaid = true;
      VrVector3 e = g_seatFitAt - pelvis;
      Logger::info(str::format("VR: Warthog seat fit: the eyes moved ", g_seatFit.x / VrGameUnitsPerMetre * 100.0f, " cm right, ", g_seatFit.y / VrGameUnitsPerMetre * 100.0f,
        " cm forward, ", g_seatFit.z / VrGameUnitsPerMetre * 100.0f, " cm up; the pelvis now ", vrLength(e) / VrGameUnitsPerMetre * 100.0f, " cm from WHDriverSeat; kept"));
    }
  }

  // ------------------------------------------------------------------------------------------------------------------------------
  // 29/11 stage 10: the turret's sight; the per-frame burst
  void vrWarthogSightConfigure(bool on, float distance) {
    g_sightOn = on;
    g_sightDistance = std::clamp(distance, 3.0f, 200.0f);
    Logger::info(str::format("VR: Warthog sight: d3d9.vrWarthogTurretSight ", on ? "on" : "off", " (", g_sightDistance, " m ahead of the muzzle)"));
  }


  bool vrWarthogTurretSightOn() {
    return g_sightOn && g_seatKind == 2;
  }


  bool vrWarthogSight(VrVector3& at, float& radius) {
    // 03/12 i (user: "AIMING RETICLES in third and first person in these tanks and vehicles"): a New Vegas Drivables ride's weapon (vr_drivables.cpp,
    // d3d9.vrDrivablesReticle) drawn by this same red dot
    if (g_seatKind != 2 && vrDrivablesReticle(at, radius))
      return true;

    if (!g_sightOn || g_seatKind != 2 || !g_muzzle || !g_pitchPivot)
      return false;

    VrVector3 m = readField<VrVector3>(g_muzzle, VrGame::ObjectWorldTranslation);
    VrVector3 d = m - readField<VrVector3>(g_pitchPivot, VrGame::ObjectWorldTranslation);

    // stage 20 (user: 'o tiro nao segue o ponto vermelho'): Fire.gek puts its emitter at WHMuzzle turned to WHBoreSight (SetAngleEx ... 4)
    // and fires: the shot's line is WHMuzzle -> WHBoreSight, not the barrel's WHPitchPivot -> WHMuzzle; both logged every 2 s
    if (g_boreSight) {
      VrVector3 b = readField<VrVector3>(g_boreSight, VrGame::ObjectWorldTranslation) - m;
      static float saidAt = -10.0f;
      float now = steadyClock();

      if (now - saidAt > 2.0f && vrLength(b) > 1e-3f && vrLength(d) > 1e-3f) {
        saidAt = now;
        auto hp = [] (const VrVector3& v) { return str::format(std::atan2(v.x, v.y) * 57.2957795f, " / ", std::atan2(v.z, std::hypot(v.x, v.y)) * 57.2957795f); };
        Logger::info(str::format("VR: Warthog sight: the shot's line (WHMuzzle -> WHBoreSight) heading / pitch ", hp(b), ", the barrel (WHPitchPivot -> WHMuzzle) ", hp(d),
          ", ", std::acos(std::clamp(vrDot(b, d) / (vrLength(b) * vrLength(d)), -1.0f, 1.0f)) * 57.2957795f, " degrees apart; the dot on the shot's line"));
      }

      if (vrLength(b) > 1e-3f)
        d = b;
    }
    float l = vrLength(d);

    if (l < 1e-3f)
      return false;

    at = m + d * (g_sightDistance * VrGameUnitsPerMetre / l);
    radius = g_sightDistance * VrGameUnitsPerMetre * 0.006f;
    return true;
  }


  // stage 20 (user: 'o corpo fica abaixando e subindo' at the gun): per frame for 2 s at 0, 10, 20 and 30 s manned: the world heights (cm)
  // of the actor's root, the drawn car (Base), the bed (WHGunnerCamera), our eye point, the eyes last drawn and the body's pelvis, each
  // over the bed too: which of them bobs, and against what
  namespace {
    float     g_tBurstSeated = 0.0f, g_tBurstLeft = 0.0f;
    int       g_tBurstNext = 0;
    bool      g_burstsOn = false;   // 30/11: d3d9.vrWarthogFrameBursts (the per-frame lines; off by default)

    void turretBurst(float dt, const VrVector3& eye) {
      static const float At[] = { 0.0f, 10.0f, 20.0f, 30.0f };
      g_tBurstSeated += dt;

      if (g_tBurstNext < 4 && g_tBurstSeated >= At[g_tBurstNext]) {
        g_tBurstLeft = 2.0f;
        g_tBurstNext++;
        Logger::info(str::format("VR: Warthog turret frames: burst ", g_tBurstNext, " (2 s, every frame, world z cm: dt ms | root | drawn car | bed (WHGunnerCamera) | "
          "our eye point | the eyes drawn | the body's pelvis || over the bed: eye point, eyes drawn, pelvis)"));
      }

      if (g_tBurstLeft <= 0.0f)
        return;

      g_tBurstLeft -= dt;
      const float cm = 100.0f / VrGameUnitsPerMetre;
      float root = g_seatRoot ? readField<VrVector3>(g_seatRoot, VrGame::ObjectWorldTranslation).z : 0.0f;
      float car  = g_baseNode ? readField<VrVector3>(g_baseNode, VrGame::ObjectWorldTranslation).z : 0.0f;
      float bed  = g_gunnerFeet ? readField<VrVector3>(g_gunnerFeet, VrGame::ObjectWorldTranslation).z : 0.0f;
      Logger::info(str::format("VR: Warthog turret frames: ", dt * 1000.0f, " | ", root * cm, " | ", car * cm, " | ", bed * cm, " | ", eye.z * cm, " | ", g_finalEye.z * cm,
        " | ", g_hasPelvis ? g_lastPelvis.z * cm : -999999.0f, " || ", (eye.z - bed) * cm, " ", (g_finalEye.z - bed) * cm, " ", g_hasPelvis ? (g_lastPelvis.z - bed) * cm : -999.0f));
    }
  }


  void vrWarthogFrameBurstsConfigure(bool on) {
    g_burstsOn = on;
    Logger::info(str::format("VR: Warthog frames: d3d9.vrWarthogFrameBursts ", on ? "on" : "off", " (the per-frame diagnostic bursts at 0..60 s seated)"));
  }


  void vrWarthogFrameBurst(float dt, const VrVector3& eye) {
    if (!g_burstsOn) {
      g_tBurstSeated = g_tBurstLeft = 0.0f;
      g_tBurstNext = 0;
      g_burstSeated = g_burstLeft = 0.0f;
      g_burstNext = 0;
      return;
    }

    if (g_seatKind == 2) {
      turretBurst(dt, eye);
    } else {
      g_tBurstSeated = 0.0f;
      g_tBurstNext = 0;
      g_tBurstLeft = 0.0f;
    }

    if (g_seatKind != 1) {
      g_burstSeated = 0.0f;
      g_burstNext = 0;
      g_burstLeft = 0.0f;
      return;
    }

    g_burstSeated += dt;
    static const float At[] = { 0.0f, 10.0f, 20.0f, 30.0f, 45.0f, 60.0f };
    // stage 16: per burst, the eyes over the drawn seat (min/max) and the drawn car's largest height step in a frame, raw and glided
    static float eMin = 1e9f, eMax = -1e9f, rawStep = 0.0f, shownStep = 0.0f, lastRaw = 0.0f, lastShown = 0.0f, offMost = 0.0f;
    static float eyeStep = 0.0f, lastEyeW = 0.0f, overRimMin = 1e9f;   // stage 25
    static float pMin = 1e9f, pMax = -1e9f;   // stage 26b: the body's pelvis over the drawn seat
    static int frames = 0;
    auto summary = [&] () {
      if (frames > 2)
        Logger::info(str::format("VR: Warthog frames: burst ", g_burstNext, " summary (", frames, " frames): the eyes ", eMin, " .. ", eMax,
          " cm over the drawn seat; the drawn car's largest step in a frame ", rawStep, " cm raw, ", shownStep, " cm glided; glided at most ", offMost,
          " cm from raw (d3d9.vrWarthogBodyGlide ", vrWarthogGlideActive() ? "on" : "off", "); the eye's world height step at most ", eyeStep,
          " cm a frame, the eye at least ", overRimMin, " cm over the wheel's rim top (raised ", g_gimbalRaise / VrGameUnitsPerMetre * 100.0f,
          " cm; d3d9.vrWarthogEyeGimbal ", g_gimbalOn ? "on" : "off", "); the body's pelvis ", pMin, " .. ", pMax, " cm over the drawn seat"));
      eMin = 1e9f; eMax = -1e9f; rawStep = shownStep = offMost = 0.0f; frames = 0;
      eyeStep = 0.0f; overRimMin = 1e9f; pMin = 1e9f; pMax = -1e9f;
    };

    if (g_burstNext < 6 && g_burstSeated >= At[g_burstNext]) {
      if (g_burstLeft > 0.0f)
        summary();

      g_burstLeft = 2.0f;
      g_burstNext++;
      Logger::info(str::format("VR: Warthog frames: burst ", g_burstNext, " (2 s, every frame: dt ms | heights cm over the root's: Base Body seat eyes | root z | drawn car raw/glided cm over the root | eyes over the drawn seat cm)"));
    }

    if (g_burstLeft <= 0.0f)
      return;

    g_burstLeft -= dt;
    float rz = g_seatRoot ? readField<VrVector3>(g_seatRoot, VrGame::ObjectWorldTranslation).z : 0.0f;
    auto h = [&] (uintptr_t n) { return n ? (readField<VrVector3>(n, VrGame::ObjectWorldTranslation).z - rz) / VrGameUnitsPerMetre * 100.0f : -999.0f; };
    // the seat the eyes use (the Barbie car's when it is worn)
    uintptr_t seatNode = vrCarModelSeatNode() ? vrCarModelSeatNode() : g_seatNode[0];
    float seatZ = seatNode ? readField<VrVector3>(seatNode, VrGame::ObjectWorldTranslation).z : eye.z;
    float overSeat = (eye.z - seatZ) / VrGameUnitsPerMetre * 100.0f;
    float rawCm = vrWarthogGlideActive() ? (vrWarthogGlideRaw() - rz) / VrGameUnitsPerMetre * 100.0f : h(g_baseNode);
    float shownCm = h(g_baseNode);
    float rawW = vrWarthogGlideActive() ? vrWarthogGlideRaw() / VrGameUnitsPerMetre * 100.0f : rz / VrGameUnitsPerMetre * 100.0f + shownCm;
    float shownW = rz / VrGameUnitsPerMetre * 100.0f + shownCm;

    if (frames > 0) {
      rawStep = std::max(rawStep, std::fabs(rawW - lastRaw));
      shownStep = std::max(shownStep, std::fabs(shownW - lastShown));
    }

    lastRaw = rawW;
    lastShown = shownW;
    offMost = std::max(offMost, std::fabs(shownW - rawW));
    eMin = std::min(eMin, overSeat);
    float pelvisOver = g_hasPelvis ? (g_lastPelvis.z - seatZ) / VrGameUnitsPerMetre * 100.0f : -999.0f;

    if (g_hasPelvis) {
      pMin = std::min(pMin, pelvisOver);
      pMax = std::max(pMax, pelvisOver);
    }
    {
      float eyeW = eye.z / VrGameUnitsPerMetre * 100.0f;

      if (frames > 0)
        eyeStep = std::max(eyeStep, std::fabs(eyeW - lastEyeW));

      lastEyeW = eyeW;

      if (g_gimbalRimTop != 0.0f)
        overRimMin = std::min(overRimMin, (eye.z - g_gimbalRimTop) / VrGameUnitsPerMetre * 100.0f);
    }
    eMax = std::max(eMax, overSeat);
    frames++;

    Logger::info(str::format("VR: Warthog frames: ", dt * 1000.0f, " | ", h(g_baseNode), " ", h(g_bodyNode), " ", h(g_seatNode[0]), " ",
      (eye.z - rz) / VrGameUnitsPerMetre * 100.0f, " | ", rz, " | drawn car ", rawCm, " / ", shownCm, " | eyes over the seat ", overSeat, " | pelvis over the seat ", pelvisOver));

    if (g_burstLeft <= 0.0f)
      summary();
  }

  // ------------------------------------------------------------------------------------------------------------------------------
  // 29/11 stage 13
  // stage 21: seated now (vr_body's stray-skeleton test stays off only while seated: right after leaving, the mod's seat frames can still
  // hold the skeleton metres away for a few frames, and stage 16's 2 s let it be drawn there, in the ground)
  bool vrWarthogSeated() {
    return g_seatKind != 0 || vrOwnCarSeated() || vrDrivablesRiding();   // 02/12: New Vegas Drivables' rides too
  }


  bool vrWarthogJustLeft() {
    return (g_seatKind == 0 && steadyClock() - g_seatLeftAt < 2.0f) || vrOwnCarJustLeft() || vrDrivablesJustLeft();
  }


  void vrWarthogGripBySideConfigure(bool on) {
    g_gripBySide = on;
    Logger::info(str::format("VR: Warthog hands: d3d9.vrWarthogGripBySide ", on ? "on" : "off", " (the turret: the left hand takes the left handle, the right hand the right one)"));
  }


  void vrWarthogTurretGrabConfigure(float cm) {
    g_turretGrabCm = std::clamp(cm, 10.0f, 150.0f);
    Logger::info(str::format("VR: Warthog hands: d3d9.vrWarthogTurretGrabCm ", g_turretGrabCm, " (stage 21: a handle this near when the grip closes is taken)"));
  }


  bool vrWarthogSeatActive() {
    return g_seatKind != 0 || steadyClock() - g_seatLeftAt < 2.0f || vrOwnCarSeated() || vrOwnCarJustLeft()
        || vrDrivablesRiding() || vrDrivablesJustLeft();   // 02/12: New Vegas Drivables' rides too
  }


  void vrWarthogQuickExitConfigure(bool on) {
    g_quickExitOn = on;
    g_quickExitMirror = on;   // stage 29
    Logger::info(str::format("VR: Warthog exit: d3d9.vrWarthogQuickExit ", on ? "on" : "off"));
  }

  // ------------------------------------------------------------------------------------------------------------------------------
  // 29/11 stage 16 (fnvvr-aviao/scripts/patch_warthog_stage16.py; replaces stage 14). PROVED in the f9d9 bursts (warthog_burst_world.py):
  // the mod's fatherZ on "Base" is the drawn car's height MINUS the actor root's (fZposDelta = -carz): the root jumps up to 25 cm a frame
  // (its rigged SetActorVelocity Z) and fatherZ takes it back, so the drawn car (root + fatherZ) is smooth where the root is not. Stage 14
  // glided fatherZ itself (a LOCAL height): the root's jumps went straight into the drawn car (jerk 37.7 cm against 5.5 raw) and the eyes'
  // 0.08 s filter lagged the car by up to 45 cm (eyes over the seat 29..92 cm). Now, as Filthy Casual TTR's road fit (MIT, credited in
  // LICENSE-FilthyCasualTTR.txt: the car's VISUAL pose smoothed, written as render-only world transforms, the eye rigid on the smoothed
  // seat): the drawn car's WORLD height followed by a type-2 tracking spring (no lag on a steady climb; critically damped, omega 2/T,
  // T = d3d9.vrWarthogGlideSeconds), written into the WORLD transforms of "Base" and everything under it (Body's sway left out), the
  // locals, the actor's root and Havok untouched (the game rebuilds the worlds from the locals on its next update: nothing to restore).
  // Runs once a frame from the renderer BEFORE the seat is read for the eyes (vrWarthogBodyGlideFrame), so the car, the Barbie car hung
  // on WHBodyLift (its tick runs after this), the seat and the eyes all come from the same glided car.
  namespace {
    bool  g_bodyGlideOn = true;      // d3d9.vrWarthogBodyGlide
    float g_glideSeconds = 0.25f;    // d3d9.vrWarthogGlideSeconds
    bool  g_glideHave = false;
    float g_glideZ = 0.0f, g_glideV = 0.0f, g_glideRaw = 0.0f;
    bool  g_glideSaid = false;
    // stage 17: the raw height's speed, clamped and smoothed (the feed-forward), its limit d3d9.vrWarthogGlideMaxSpeed (m/s); the cost
    float g_glideMaxSpeed = 3.0f, g_glideVEst = 0.0f, g_glideLastRaw = 0.0f;
    double g_glideCostSum = 0.0, g_glideCostMost = 0.0;
    uint32_t g_glideCostFrames = 0, g_glideNodes = 0;
    float g_glideCostIn = 10.0f;
    uint32_t g_glideFrames = 0;
    // 30/11 (the c097 log: after the 0.49 s jump at L3398, burst 4 found the drawn car 121 cm over the car and snapping 155 cm in one frame,
    // L3430-3432; bursts 2 and 6 lagged 67 and 114 cm): the take-offs are 3.6-9.2 m/s (the 'Warthog air:' lines) and the feed-forward
    // was clamped to 3 m/s, so in the air the spring fell behind until the 1.5 m reset. d3d9.vrWarthogGlideAirFollow: the clamp only on a
    // lone frame over the limit (the mod's terrain clamp step); 2 frames in a row over it (a jump, a fall) = the raw's own speed fed
    // forward, unsmoothed, and the spring 1.5x stiffer, until 0.3 s after the last such frame (warthog_glide_sim3.py: the c097 bursts
    // and jumps of 3.6-9.2 m/s: at most 23-43 cm off instead of 49-133 cm and 1-2 snaps of 154-157 cm)
    bool  g_glideAirOn = true;
    float g_glideLatch = 0.0f, g_glidePrev = 0.0f;
    int   g_glideOver = 0;
    bool  g_jumpOn = false;
    float g_jumpTime = 0.0f, g_jumpOffMost = 0.0f, g_jumpStepMost = 0.0f, g_jumpRawStepMost = 0.0f;
    uint32_t g_glideSnaps = 0;
    constexpr float GlideAirHold = 0.3f, GlideAirStiffer = 1.5f;

    // stage 28 (item 2): the mod's suspension rays (Drive.gek GetRayCastPos "SpringXX") are cast from SpringFR..RL's WORLD places at
    // the next frame's start: if the glided worlds are still there then, the mod's physics reads the smoothed car. Proved or not by
    // 'VR: Warthog glide leak:' (d3d9.vrWarthogGlideLeakProof); d3d9.vrWarthogGlideRestore puts the game's worlds back there
    std::atomic<bool> g_leakQueued { false };
    uintptr_t g_leakRoot = 0;
    float g_leakRaw = 0.0f, g_leakGlided = 0.0f;
    uint32_t g_leakFrames = 0, g_leakOnGlided = 0, g_leakOnRaw = 0, g_leakOther = 0, g_leakRestores = 0, g_leakNoLoop = 0;
    float g_leakSum = 0.0f, g_leakMost = 0.0f, g_leakLogIn = 5.0f;

    void glideLeakNote(uintptr_t root, float raw, float glided) {
      g_leakRoot = root;
      g_leakRaw = raw;
      g_leakGlided = glided;

      if (!g_leakQueued.exchange(true))
        vrNvseRunOnMainLoop([] { glideLeakJob(); }, "the Warthog's glide leak check");
    }

    // world = parent world * local, for every object under 'top' (top itself: its world z replaced by 'topZ'), parents first; the
    // body's sway (the mod's SetNifBlockRotation "Body") taken as no rotation; nothing written into the locals
    void glideWorld(uintptr_t top, float topZ, uintptr_t swayless) {
      vrVisitGameObjects(top, 60, [top, topZ, swayless] (uintptr_t object, uint32_t) {
        uintptr_t parent = readField<uintptr_t>(object, VrGame::ObjectParent);

        if (!parent || !VrGameMemory::readable(object + VrGame::ObjectWorldScale, 4) || !VrGameMemory::readable(parent + VrGame::ObjectWorldScale, 4))
          return;

        static const float identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
        float pr[9], lr[9], wr[9];

        for (int i = 0; i < 9; i++) {
          pr[i] = readField<float>(parent, VrGame::ObjectWorldRotation + 4 * i);
          lr[i] = object == swayless ? identity[i] : readField<float>(object, VrGame::ObjectLocalRotation + 4 * i);
        }

        for (int r = 0; r < 3; r++)
          for (int c = 0; c < 3; c++)
            wr[r * 3 + c] = pr[r * 3] * lr[c] + pr[r * 3 + 1] * lr[3 + c] + pr[r * 3 + 2] * lr[6 + c];

        VrVector3 pt = readField<VrVector3>(parent, VrGame::ObjectWorldTranslation);
        VrVector3 lt = readField<VrVector3>(object, VrGame::ObjectLocalTranslation);
        float ps = readField<float>(parent, VrGame::ObjectWorldScale);
        float ls = readField<float>(object, VrGame::ObjectLocalScale);
        VrVector3 wt = { pt.x + (pr[0] * lt.x + pr[1] * lt.y + pr[2] * lt.z) * ps,
                         pt.y + (pr[3] * lt.x + pr[4] * lt.y + pr[5] * lt.z) * ps,
                         pt.z + (pr[6] * lt.x + pr[7] * lt.y + pr[8] * lt.z) * ps };

        if (object == top) {
          wt.z = topZ;
          g_glideNodes = 0;
        }

        g_glideNodes++;

        std::memcpy(reinterpret_cast<void*>(object + VrGame::ObjectWorldRotation), wr, sizeof(wr));
        std::memcpy(reinterpret_cast<void*>(object + VrGame::ObjectWorldTranslation), &wt, sizeof(wt));
        *reinterpret_cast<float*>(object + VrGame::ObjectWorldScale) = ps * ls;
      });
    }

    // the drawn car's raw world height: Base's world from its parent's world and its own (the mod's) local
    bool rawBaseWorldZ(float& z) {
      uintptr_t parent = readField<uintptr_t>(g_baseNode, VrGame::ObjectParent);

      if (!parent || !VrGameMemory::readable(parent + VrGame::ObjectWorldScale, 4) || !VrGameMemory::readable(g_baseNode + VrGame::ObjectLocalTranslation, 12))
        return false;

      VrVector3 pt = readField<VrVector3>(parent, VrGame::ObjectWorldTranslation);
      VrVector3 lt = readField<VrVector3>(g_baseNode, VrGame::ObjectLocalTranslation);
      float ps = readField<float>(parent, VrGame::ObjectWorldScale);
      z = pt.z + (readField<float>(parent, VrGame::ObjectWorldRotation + 24) * lt.x + readField<float>(parent, VrGame::ObjectWorldRotation + 28) * lt.y
                + readField<float>(parent, VrGame::ObjectWorldRotation + 32) * lt.z) * ps;
      return std::isfinite(z);
    }
  }


  void vrWarthogGlideAirConfigure(bool on) {
    g_glideAirOn = on;
    Logger::info(str::format("VR: Warthog glide: d3d9.vrWarthogGlideAirFollow ", on ? "on" : "off", " (a jump or a fall followed at the car's own speed, not 3 m/s)"));
  }


  void vrWarthogGlideMaxSpeedConfigure(float metresPerSecond) {
    g_glideMaxSpeed = std::clamp(metresPerSecond, 0.2f, 30.0f);
    Logger::info(str::format("VR: Warthog glide: d3d9.vrWarthogGlideMaxSpeed ", g_glideMaxSpeed, " m/s (stage 17: a faster raw step is followed without a kick)"));
  }


  void vrWarthogBodyGlideConfigure(bool on, float seconds) {
    g_bodyGlideOn = on;
    g_glideSeconds = std::clamp(seconds, 0.05f, 2.0f);
    Logger::info(str::format("VR: Warthog glide: d3d9.vrWarthogBodyGlide ", on ? "on" : "off", ", d3d9.vrWarthogGlideSeconds ", g_glideSeconds,
      " (stage 16: the drawn car's WORLD height glided, render-only, its sway zeroed; the eyes rigid on its seat)"));
  }


  float vrWarthogGlideRaw() {
    return g_glideHave ? g_glideRaw : -999999.0f;
  }


  bool vrWarthogGlideActive() {
    return g_glideHave;
  }


  void vrWarthogBodyGlideFrame(float dt) {
    // only with this frame's 3D of the Warthog (its nodes found by vrWarthogSeat for this same root: no stale pointers)
    uintptr_t root = g_car && g_seatKind != 0 ? reference3D(g_car) : 0;
    float raw = 0.0f;

    if (!g_bodyGlideOn || !root || root != g_seatRoot || !g_baseNode || !rawBaseWorldZ(raw)) {
      g_glideHave = false;
      return;
    }

    // stage 28 (item 1): Base must still hang under this root (a 3D rebuilt at the same address leaves old pointers)
    if (g_nodeGuardOn && !descendsFrom(g_baseNode, root)) {
      clearNodes("Base no longer under the car's root: not glided");
      g_glideHave = false;
      return;
    }

    g_glideRaw = raw;

    if (!g_glideHave || dt <= 0.0f || dt > 0.25f || std::fabs(raw - g_glideZ) > 1.5f * VrGameUnitsPerMetre) {
      // 30/11: a reset while gliding (the car more than 1.5 m from the drawn one) is a visible jump: logged
      if (g_glideHave && dt > 0.0f && dt <= 0.25f) {
        g_glideSnaps++;
        Logger::info(str::format("VR: Warthog glide: SNAPPED onto the car: ", std::fabs(raw - g_glideZ) / VrGameUnitsPerMetre * 100.0f, " cm apart (", g_glideSnaps,
          " so far; following a jump ", g_glideLatch > 0.0f ? "yes" : "no", ", d3d9.vrWarthogGlideAirFollow ", g_glideAirOn ? "on" : "off", ")"));
      }

      g_glideZ = raw;
      g_glideV = 0.0f;
      g_glideVEst = 0.0f;
      g_glideLastRaw = raw;
      g_glideHave = true;
      g_glideLatch = 0.0f;
      g_glideOver = 0;
      g_jumpOn = false;
    } else if (g_glideAirOn) {
      // 30/11: d3d9.vrWarthogGlideAirFollow (see g_glideAirOn)
      float limit = g_glideMaxSpeed * VrGameUnitsPerMetre;
      float vNow = (raw - g_glideLastRaw) / dt;
      float rawStep = std::fabs(raw - g_glideLastRaw);
      g_glideLastRaw = raw;
      g_glideOver = std::fabs(vNow) > limit ? g_glideOver + 1 : 0;

      if (g_glideOver >= 2)
        g_glideLatch = GlideAirHold;

      bool follow = g_glideLatch > 0.0f;

      if (follow) {
        g_glideLatch -= dt;
        g_glideVEst = vNow;
      } else {
        g_glideVEst += (std::clamp(vNow, -limit, limit) - g_glideVEst) * std::min(1.0f, dt / 0.15f);
      }

      // 30/11: softer in first person (d3d9.vrWarthogEyeSmooth), not while a jump is followed
      float w = 2.0f / (g_glideSeconds * (follow ? 1.0f : vrWarthogEyeGlideFactor())) * (follow ? GlideAirStiffer : 1.0f);
      int steps = std::max(1, int(dt / 0.004f) + 1);
      float h = dt / float(steps);

      for (int i = 0; i < steps; i++) {
        float a = w * w * (raw - g_glideZ) + 2.0f * w * (g_glideVEst - g_glideV);
        g_glideV += a * h;
        g_glideZ += g_glideV * h;
      }

      const float cm = 100.0f / VrGameUnitsPerMetre;

      if (follow && !g_jumpOn) {
        g_jumpOn = true;
        g_jumpTime = g_jumpOffMost = g_jumpStepMost = g_jumpRawStepMost = 0.0f;
      }

      if (g_jumpOn) {
        g_jumpTime += dt;
        g_jumpOffMost = std::max(g_jumpOffMost, std::fabs(g_glideZ - raw) * cm);
        g_jumpStepMost = std::max(g_jumpStepMost, std::fabs(g_glideZ - g_glidePrev) * cm);
        g_jumpRawStepMost = std::max(g_jumpRawStepMost, rawStep * cm);

        if (!follow) {
          g_jumpOn = false;
          Logger::info(str::format("VR: Warthog glide: a jump / fall followed for ", g_jumpTime, " s: the drawn car at most ", g_jumpOffMost,
            " cm from the car, its largest step ", g_jumpStepMost, " cm a frame (the car's own ", g_jumpRawStepMost, " cm) (d3d9.vrWarthogGlideAirFollow)"));
        }
      }
    } else {
      // stage 17 (the 7de8 burst 5: a 31.8 cm raw step shown as 11.3 cm in one frame: stage 16's 2w*e term kicks on a step):
      // critically damped, x'' = w^2 (z - x) + 2w (v_ff - x'), v_ff = the raw's own speed clamped to d3d9.vrWarthogGlideMaxSpeed and
      // smoothed over 0.15 s: a steady climb still followed with no lag, a step (the mod's terrain clamp) eased in (simulated on the
      // 7de8 bursts, warthog_glide_sim2.py: 31.8 cm -> 3.4 cm in a frame; driving 1-2 cm)
      float limit = g_glideMaxSpeed * VrGameUnitsPerMetre;
      float vRaw = std::clamp((raw - g_glideLastRaw) / dt, -limit, limit);
      g_glideLastRaw = raw;
      g_glideVEst += (vRaw - g_glideVEst) * std::min(1.0f, dt / 0.15f);
      float w = 2.0f / (g_glideSeconds * vrWarthogEyeGlideFactor());
      int steps = std::max(1, int(dt / 0.004f) + 1);
      float h = dt / float(steps);

      for (int i = 0; i < steps; i++) {
        float a = w * w * (raw - g_glideZ) + 2.0f * w * (g_glideVEst - g_glideV);
        g_glideV += a * h;
        g_glideZ += g_glideV * h;
      }
    }

    g_glidePrev = g_glideZ;
    auto costFrom = std::chrono::steady_clock::now();
    float springRaw = g_springNode ? readField<VrVector3>(g_springNode, VrGame::ObjectWorldTranslation).z : 0.0f;   // stage 28 (item 2)
    glideWorld(g_baseNode, g_glideZ, g_bodyNode);
    if ((g_leakProofOn || g_glideRestoreOn) && g_springNode)
      glideLeakNote(root, springRaw, readField<VrVector3>(g_springNode, VrGame::ObjectWorldTranslation).z);
    g_glideFrames++;
    double cost = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - costFrom).count();
    g_glideCostSum += cost;
    g_glideCostMost = std::max(g_glideCostMost, cost);
    g_glideCostFrames++;
    g_glideCostIn -= dt;

    if (g_glideCostIn <= 0.0f && g_glideCostFrames) {
      g_glideCostIn = 10.0f;
      Logger::info(str::format("VR: Warthog glide cost: ", g_glideNodes, " objects rewritten a frame, ", g_glideCostSum / g_glideCostFrames, " ms average, ",
        g_glideCostMost, " ms the longest over ", g_glideCostFrames, " frames"));
      g_glideCostSum = g_glideCostMost = 0.0;
      g_glideCostFrames = 0;
    }

    if (!g_glideSaid) {
      g_glideSaid = true;
      Logger::info(str::format("VR: Warthog glide: the drawn car glided in the world (stage 16): its height ", (raw - readField<VrVector3>(root, VrGame::ObjectWorldTranslation).z)
        / VrGameUnitsPerMetre * 100.0f, " cm over the actor's root now; Body's sway ", g_bodyNode ? "zeroed" : "not found"));
    }
  }

  // stage 16: within 15 m of the Warthog this frame (vr_body: no knock-down 'get-up' for a skeleton the mod's seat frames moved)
  bool vrWarthogNear() {
    return (g_nearNow && !g_absent && g_car) || vrOwnCarSeated() || vrOwnCarJustLeft() || vrDrivablesRiding() || vrDrivablesJustLeft();
  }


  namespace {
    bool g_thirdArmsOn = true;   // d3d9.vrWarthogThirdArms
  }

  void vrWarthogThirdArmsConfigure(bool on) {
    g_thirdArmsOn = on;
    Logger::info(str::format("VR: Warthog arms: d3d9.vrWarthogThirdArms ", on ? "on" : "off", " (our third person: the seated body's own arms reach the hands, on the wheel when held)"));
  }

  bool vrWarthogThirdArms() {
    return g_thirdArmsOn;
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 29/11 stage 17 (fnvvr-aviao/scripts/patch_warthog_stage17.py; user: "zerinho": the grip boosts, B the handbrake, the stick spins it).
  // The mod's Drive script (Drive.gek 624-625, IsXBox): IsButtonPressed 32768 (Y) = handbrake, 16384 (X) = boost. NATIVE: the handbrake
  // (ebrake, 733-740 / 813-837) brakes (its force REPLACES the throttle's), lets the car slide (iDrift, MaxForceYDrift 15.5) and turns
  // on a 4 m radius: the yaw it asks is Steer * speed / radius (RotForce, 872-884), so a handbrake turn at speed, but a stopped car
  // does not turn: no donut. OURS (d3d9.vrWarthogDonut): handbrake + throttle + the stick (or the wheel) past 60 % under
  // d3d9.vrWarthogDonutMaxSpeed: the car's heading turned by the same means the mod turns it (SetAngle Z on the car, read back by its
  // script next run as carFacingDir), up to d3d9.vrWarthogDonutRate degrees/s, eased in over 0.3 s; Havok untouched.
  namespace {
    bool  g_gripBoostOn = true;     // d3d9.vrWarthogGripBoost
    bool  g_bBrakeOn    = true;     // d3d9.vrWarthogBHandbrake
    bool  g_donutOn     = true;     // d3d9.vrWarthogDonut
    float g_donutRate   = 110.0f;   // d3d9.vrWarthogDonutRate (degrees/s at full stick)
    float g_donutMaxSpeed = 8.0f;   // d3d9.vrWarthogDonutMaxSpeed (the mod's velocityX, m/s: Drive.gek's 9.81 / 44.73 m/s)
    float g_donutForward  = 4.0f;   // d3d9.vrWarthogDonutSpeed (stage 18: m/s along the heading while spinning)
    bool  g_boostWas = false, g_brakeWas = false;
    float g_donutEase = 0.0f, g_donutTurned = 0.0f, g_donutLogIn = 0.0f;
    bool  g_donutWas = false;
    void* g_donutScript = nullptr;
    bool  g_donutTried = false;
    double g_donutSpeed = 0.0;
    // 30/11 (the 1529 log: it stopped when the stick crossed the centre): d3d9.vrWarthogDonutStart (0.25: the steering share that starts it,
    // either way, the stick or the wheel by hand), d3d9.vrWarthogDriftRate (degrees/s at full steering, B over DonutMaxSpeed),
    // d3d9.vrWarthogTurnVignetteDonut (the turning vignette's most while it spins)
    float g_donutStart = 0.25f, g_driftRate = 70.0f, g_donutVignette = 0.3f;
    int   g_donutMode = 0, g_donutDir = 1;   // 1 the donut (slow, throttle), 2 the drift (fast, steered)
    uint32_t g_donutReverses = 0;
  }

  // the mod's speed (m/s) from the drive state read each frame (vrWarthogDriveDiagFrame), defined further down
  float vrWarthogModSpeed();


  void vrWarthogDonutTuneConfigure(float start, float driftRate, float vignette) {
    g_donutStart = std::clamp(start, 0.05f, 0.9f);
    g_driftRate = std::clamp(driftRate, 0.0f, 360.0f);
    g_donutVignette = std::clamp(vignette, 0.0f, 1.0f);
    Logger::info(str::format("VR: Warthog donut: d3d9.vrWarthogDonutStart ", g_donutStart, " (B + throttle + steering, the stick or the wheel, either way; held while B and"
      " the throttle are held, the last way kept, turned back past it the other way), d3d9.vrWarthogDriftRate ", g_driftRate,
      " degrees/s (B + steering over d3d9.vrWarthogDonutMaxSpeed: a slide, the handbrake not braking), d3d9.vrWarthogTurnVignetteDonut ", g_donutVignette));
  }


  void vrWarthogDonutSpeedConfigure(float metresPerSecond) {
    g_donutForward = std::clamp(metresPerSecond, 0.0f, 15.0f);
    Logger::info(str::format("VR: Warthog donut: d3d9.vrWarthogDonutSpeed ", g_donutForward, " m/s along the heading while spinning (stage 18)"));
  }


  void vrWarthogDriveConfigure(bool gripBoost, bool bHandbrake, bool donut, float rate, float maxSpeed) {
    g_gripBoostOn = gripBoost;
    g_bBrakeOn = bHandbrake;
    g_donutOn = donut;
    g_donutRate = std::clamp(rate, 10.0f, 360.0f);
    g_donutMaxSpeed = std::clamp(maxSpeed, 0.5f, 40.0f);
    Logger::info(str::format("VR: Warthog drive: d3d9.vrWarthogGripBoost ", gripBoost ? "on" : "off", " (a grip away from the wheel = X, the boost), d3d9.vrWarthogBHandbrake ",
      bHandbrake ? "on" : "off", " (B = Y, the handbrake), d3d9.vrWarthogDonut ", donut ? "on" : "off", " (", g_donutRate, " degrees/s under ", g_donutMaxSpeed, ")"));
  }


  void vrWarthogDriveButtons(bool gripL, bool gripR, bool rawB, bool rawThrottle, bool& takeB) {
    takeB = false;
    static auto lastAt = std::chrono::steady_clock::now();
    auto nowAt = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(nowAt - lastAt).count();
    lastAt = nowAt;
    bool driving = g_seatKind == 1 && g_seatPhase == 2 && g_car && !g_absent;
    bool boost = driving && g_gripBoostOn && ((gripL && !g_pinOn[0]) || (gripR && !g_pinOn[1]));
    bool brake = driving && g_bBrakeOn && rawB;
    takeB = driving && g_bBrakeOn;

    // the assisted donut (stage 18; the dc08 log: it turned -104 and -164 degrees, but in place, and refused over 8): held while B +
    // the throttle + the stick (or the wheel) past 60 % (35 % once started); the car's heading turned (SetAngle Z) at the rate, scaled
    // down over d3d9.vrWarthogDonutMaxSpeed (to 30 % at +12), never refused; and the car driven along its heading at
    // d3d9.vrWarthogDonutSpeed (m/s, the mod's own headingVelocityX/Y, which its script turns into SetActorVelocity X/Y every run:
    // Drive.gek 805-806 / 1111-1124) = it circles round. Meanwhile the handbrake is NOT handed to the mod (its ebrake brakes the car to
    // a stop, Drive.gek 813-837), the throttle is (the engine's sound)
    // 30/11 (the 1529 log): the steering = the stick handed to the game or the wheel held by hand, the larger; started with B + the
    // throttle + steering past d3d9.vrWarthogDonutStart either way under DonutMaxSpeed (a donut: the throttle keeps it, the steering's
    // way latched, turned back only past the start share the other way, at 50 % rate with the steering centred); over it B + steering
    // = a drift (the yaw added, the car's own speed kept: it slides; held while steered past 15 %); the mod's handbrake never braking
    // while either runs
    VrPadState pad;
    float stick = vrGamepadReportedState(pad) ? float(pad.thumbLeftX) / 32767.0f : 0.0f;
    float wheelDeg = 0.0f, wheelLock = 90.0f;

    if (vrWarthogWheelTurn(wheelDeg, wheelLock) && wheelLock > 1.0f) {
      float ws = std::clamp(-wheelDeg / wheelLock, -1.0f, 1.0f);   // anticlockwise as the driver sees it = left = the stick's minus

      if (std::fabs(ws) > std::fabs(stick))
        stick = ws;
    }

    float modSpeed = std::fabs(vrWarthogModSpeed());
    bool fast = modSpeed >= g_donutMaxSpeed;
    bool want = false;

    if (driving && g_donutOn && brake) {
      if (g_donutWas) {
        if (g_donutMode == 2 && !fast && rawThrottle)
          g_donutMode = 1;   // a drift slowed into a donut

        want = g_donutMode == 2 ? std::fabs(stick) > 0.15f : rawThrottle;
      } else if (std::fabs(stick) > g_donutStart && (fast || rawThrottle)) {
        want = true;
        g_donutMode = fast ? 2 : 1;
        g_donutDir = stick > 0.0f ? 1 : -1;
      }
    }

    if (want && g_donutWas && stick * float(g_donutDir) < -g_donutStart) {
      g_donutDir = -g_donutDir;
      g_donutReverses++;
      Logger::info(str::format("VR: Warthog donut: turned the other way (steering ", stick, "; ", g_donutReverses, " so far)"));
    }

    g_donutEase = want ? std::min(1.0f, g_donutEase + dt / 0.3f) : 0.0f;
    vrGamepadWarthogButtons(driving, uint16_t((boost ? 0x4000 : 0) | (brake && !want ? 0x8000 : 0)));

    if (boost != g_boostWas || brake != g_brakeWas)
      Logger::info(str::format("VR: Warthog drive: boost (X) ", boost ? 1 : 0, " handbrake (Y) ", brake ? 1 : 0, " (grips L ", gripL ? 1 : 0, " R ", gripR ? 1 : 0,
        ", on the wheel L ", g_pinOn[0] ? 1 : 0, " R ", g_pinOn[1] ? 1 : 0, ", B ", rawB ? 1 : 0, ")"));

    g_boostWas = boost;
    g_brakeWas = brake;

    if (want != g_donutWas) {
      Logger::info(want ? str::format("VR: Warthog donut: started as a ", g_donutMode == 2 ? "DRIFT" : "DONUT", " (B + throttle ", rawThrottle ? 1 : 0,
                            " + steering ", stick, ", way ", g_donutDir, "; the car's speed ", modSpeed, " m/s; d3d9.vrWarthogDonut)")
                        : str::format("VR: Warthog donut: stopped after ", g_donutTurned, " degrees (B ", rawB ? 1 : 0, ", throttle ", rawThrottle ? 1 : 0,
                            ", stick ", stick, ", the car's speed ", g_donutSpeed, ")"));
      g_donutWas = want;
      g_donutTurned = 0.0f;
      g_donutLogIn = 0.5f;
    }

    if (!want || dt <= 0.0f || dt > 0.1f)
      return;

    wqEnsure_donut();   // stage 28: compiled ahead (wqPrecompileStep)

    // 30/11: the donut at d3d9.vrWarthogDonutRate x the steering along its way (at least 50 %), driven along its heading (it circles);
    // the drift at d3d9.vrWarthogDriftRate x the steering, the car's speed left as it is (it slides sideways)
    float steerAmt = std::clamp(stick * float(g_donutDir), 0.0f, 1.0f);
    float rate = g_donutMode == 2 ? float(g_donutDir) * g_driftRate * steerAmt * g_donutEase
                                  : float(g_donutDir) * g_donutRate * std::max(0.5f, steerAmt) * g_donutEase;
    float add = rate * dt;
    float forward = g_donutMode == 1 ? g_donutForward * g_donutEase : 0.0f;

    if (g_donutScript && vrNvseNumberRefNumbers(g_donutScript, reinterpret_cast<void*>(player()), add, forward, 0.0f, 0.0f, g_donutSpeed))
      g_donutTurned += add;

    g_donutLogIn -= dt;

    if (g_donutLogIn <= 0.0f) {
      g_donutLogIn = 0.5f;
      Logger::info(str::format("VR: Warthog donut: ", g_donutMode == 2 ? "drift " : "donut ", rate, " degrees/s (", g_donutTurned, " so far), the car's speed ", g_donutSpeed, " m/s, driven ",
        forward, " m/s along its heading; held: B ", rawB ? 1 : 0, " throttle ", rawThrottle ? 1 : 0, " stick ", stick, "; the handbrake kept from the mod"));
    }
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 29/11 stage 19 (user: "sem fisica de rampar com o carro"). PROVED in Drive.gek 1317-1322 / 1366: the car's height is the mod's own
  // scripted spring (fVerticalVelocity, secZdelta), and with no wheel on the ground while still RISING its gravity is xgrav -40 (four
  // times the -9.8 of the world; -15 otherwise): a crest's upward speed of 3 m/s dies in 0.075 s (11 cm of flight). d3d9.vrWarthogAirLift
  // (True): while both axles are off the ground and fVerticalVelocity > 0, (40 - d3d9.vrWarthogAirGravity) * dt is given back to
  // fVerticalVelocity each frame (the mod's own variable, its own integration): the rise under AirGravity (12 m/s^2) instead of 40; the
  // fall untouched (the mod's -15). Logged at take-off / landing.
  namespace {
    bool  g_airOn = false;         // d3d9.vrWarthogAirLift (30/11 7277 log: off by default; it lifted a cliff's spring pop 2.6 m)
    float g_airGravity = 12.0f;    // d3d9.vrWarthogAirGravity
    void* g_airScript = nullptr;
    bool  g_airTried = false;
    bool  g_airborne = false;
    float g_airTime = 0.0f, g_airGiven = 0.0f;
    double g_airVz = 0.0;
  }


  void vrWarthogAirConfigure(bool on, float gravity) {
    g_airOn = on;
    g_airGravity = std::clamp(gravity, 2.0f, 40.0f);
    Logger::info(str::format("VR: Warthog air: d3d9.vrWarthogAirLift ", on ? "on" : "off", ", d3d9.vrWarthogAirGravity ", g_airGravity,
      " m/s2 (the mod's rising gravity off the ground is 40)"));
  }


  void vrWarthogAirFrame(float dt) {
    bool driving = g_airOn && g_seatKind == 1 && g_seatPhase == 2 && g_car && !g_absent;

    if (!driving || dt <= 0.0f || dt > 0.1f) {
      g_airborne = false;
      return;
    }

    wqEnsure_air();   // stage 28: compiled ahead (wqPrecompileStep)

    if (!g_airScript)
      return;

    float give = (40.0f - g_airGravity) * dt;
    double vz = -999.0;

    if (!vrNvseNumberRefNumbers(g_airScript, reinterpret_cast<void*>(player()), give, 0.0f, 0.0f, 0.0f, vz))
      return;

    bool up = vz > -998.0;

    if (up && !g_airborne) {
      g_airborne = true;
      g_airTime = 0.0f;
      g_airGiven = 0.0f;
      g_airVz = vz;
      Logger::info(str::format("VR: Warthog air: off the ground rising at ", vz, " m/s (the mod's fVerticalVelocity): its rise eased to ", g_airGravity, " m/s2"));
    }

    if (up) {
      g_airTime += dt;
      g_airGiven += give;
    } else if (g_airborne) {
      g_airborne = false;
      Logger::info(str::format("VR: Warthog air: the rise over after ", g_airTime, " s (", g_airGiven, " m/s given back; it left at ", g_airVz, " m/s)"));
    }
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 30/11 stage A0 (fnv-re/veiculos-proprio-plano.md; DIAGNOSTIC ONLY: reads, never writes). d3d9.vrWarthogDriveDiag (True). Driving
  // (driver seated, phase 2), once a frame: the mod's own state (H4WDriveQ, Drive.gek's variables) and the carrier's character controller.
  //  'VR: Warthog hit:' when a probe is under 36 units (Drive.gek 978: the wall response) with the car moving, or its speed falls 30 %+ in
  //   a frame from over 2 m/s, or its forward speed turns from over +1 to under -0.2 m/s (the x -0.3 bounce, Drive.gek 982/986): the
  //   3 probes' distances and what each ray hits now (GetRayCastRef 38: form, actor, dead, ragdolled, hostile, teammate), the speed
  //   before / after, the actors within 6 m (name, distance, degrees off the nose, dead, ragdolled, hostile, teammate), when the mod's
  //   Ram (Ram.gek, its *_H4WRamDelay re-armed to 0.35) last ran; then the next 6 frames ('+N').
  //  'VR: Warthog air trace:' every frame with both axles off the ground: the root's z and its step this frame, the visual car (Base, raw)
  //   over the root, fatherZ, fVerticalVelocity, the controller's velocity z / gravity / fall time, rigged, fVerticalTimer, the health;
  //   at landing one summary line, and the health 0.5 s later (the mod's fall damage lands on the ground, Drive.gek 1071-1095).
  namespace {
    bool   g_ddOn = true;              // d3d9.vrWarthogDriveDiag
    void*  g_ddState = nullptr;
    void*  g_ddProbes = nullptr;
    void*  g_ddActors = nullptr;
    bool   g_ddTried = false, g_ddFull = false;
    float  g_ddClock = 0.0f;

    // the state read each frame
    struct DriveState {
      float speed = 0, vx = 0, hitC = 4096, hitL = 4096, hitR = 4096, repeated = 0, vz = 0, front = 1, rear = 1, rigged = 0;
      float fatherZ = 0, vTimer = 0, health = 0, ramDelay = 0, collision = 0, trueSpeed = 0, ebrake = 0, throttle = 0;
      float hx = 0, hy = 0;   // A1: the mod's headingVelocityX / Y (m/s; the world's Y / X)
      bool  ok = false;
    };
    DriveState g_ddPrev;
    bool   g_ddHavePrev = false;
    float  g_ddRamAt = -100.0f;
    float  g_ddEventAt = -100.0f;
    int    g_ddFollow = 0;
    uint32_t g_ddEvents = 0, g_ddHitLines = 0;

    // the flight
    bool   g_ddAir = false;
    float  g_ddAirTime = 0.0f, g_ddAirVz0 = 0.0f, g_ddAirHealth0 = 0.0f, g_ddRootStepMost = 0.0f, g_ddGapMost = 0.0f, g_ddTimerMost = 0.0f;
    float  g_ddCtrlVzMin = 1e9f, g_ddCtrlVzMax = -1e9f, g_ddLastVz = 0.0f, g_ddLastRootZ = 0.0f, g_ddRootZ0 = 0.0f;
    uint32_t g_ddAirFrames = 0, g_ddRiggedFrames = 0, g_ddFlights = 0, g_ddAirLines = 0;
    float  g_ddAfterLanding = -1.0f;
    float  g_ddLandHealth = 0.0f;

    constexpr const char* DdStateHead =
      "ref rWho\nstring_var wqS\nstring_var wqT\nref wqCar\nfloat wqA\nfloat wqB\nfloat wqC\nfloat wqD\nfloat wqE\nfloat wqF\nfloat wqG\nfloat wqH\n"
      "float wqI\nfloat wqJ\nBegin Function { rWho }\n"
      "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
      "let wqA := H4WDriveQ.headingVelocity\nlet wqB := H4WDriveQ.velocityX\nlet wqC := H4WDriveQ.hitDistanceCenter\n"
      "let wqD := H4WDriveQ.hitDistanceLeft\nlet wqE := H4WDriveQ.hitDistanceRight\nlet wqF := H4WDriveQ.iRepeatedHit\n"
      "let wqG := H4WDriveQ.fVerticalVelocity\nlet wqH := H4WDriveQ.iFrontOnGround\nlet wqI := H4WDriveQ.iRearOnGround\nlet wqJ := H4WDriveQ.rigged\n"
      "let wqS := sv_Construct \"%.4f %.4f %.2f %.2f %.2f %.0f %.4f %.0f %.0f %.0f\" wqA wqB wqC wqD wqE wqF wqG wqH wqI wqJ\n";
    constexpr const char* DdStateMore =
      "let wqA := H4WDriveQ.fatherZ\nlet wqB := H4WDriveQ.fVerticalTimer\nlet wqC := wqCar.GetAV Health\n"
      "let wqD := wqCar.AuxVarGetFlt \"*_H4WRamDelay\"\nlet wqE := H4WDriveQ.fCollisionVelocity\nlet wqF := H4WDriveQ.trueVelocity\n"
      "let wqG := H4WDriveQ.ebrake\nlet wqH := H4WDriveQ.throttle\n"
      "let wqI := H4WDriveQ.headingVelocityX\nlet wqJ := H4WDriveQ.headingVelocityY\n"
      "let wqT := sv_Construct \" %.2f %.3f %.1f %.3f %.2f %.3f %.0f %.2f %.4f %.4f\" wqA wqB wqC wqD wqE wqF wqG wqH wqI wqJ\n"
      "let wqS := wqS + wqT\n";
    constexpr const char* DdStateEnd = "SetFunctionValue wqS\nEnd\n";

    // one probe: its form id and flags (a actor, d dead, r ragdolled, h hostile, t teammate), or 'none'
    std::string ddProbeBlock(const char* node) {
      return std::string("let wqR := wqCar.GetRayCastRef 38 \"") + node + "\"\n"
        "let wqIsA := 0\nlet wqDd := 0\nlet wqRg := 0\nlet wqHs := 0\nlet wqTm := 0\n"
        "if IsReference wqR\n"
        "if wqR.IsActor\nlet wqIsA := 1\nlet wqDd := wqR.GetDead\nlet wqRg := wqR.GetIsRagdolled\nlet wqHs := wqR.IsCompassHostile\nlet wqTm := wqR.GetPlayerTeammate\nendif\n"
        "let wqT := sv_Construct \" " + node + " %i a%.0f d%.0f r%.0f h%.0f t%.0f\" wqR wqIsA wqDd wqRg wqHs wqTm\n"
        "else\nlet wqT := sv_Construct \" " + node + " none\"\nendif\n"
        "let wqS := wqS + wqT\n";
    }

    std::string ddProbesText() {
      return std::string("ref rWho\nstring_var wqS\nstring_var wqT\nref wqCar\nref wqR\nfloat wqIsA\nfloat wqDd\nfloat wqRg\nfloat wqHs\nfloat wqTm\n"
        "Begin Function { rWho }\n"
        "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
        "let wqS := sv_Construct \"rays now:\"\n")
        + ddProbeBlock("probe1") + ddProbeBlock("probe2") + ddProbeBlock("probe3") + "SetFunctionValue wqS\nEnd\n";
    }

    // the actors (high process) within 6 m of the car, the first 4: name, form, metres, degrees off its nose, flags
    constexpr const char* DdActorsText =
      "ref rWho\nstring_var wqS\nstring_var wqT\nref wqCar\nref wqA\narray_var wqActors\narray_var wqEntry\nfloat wqM\nfloat wqH\nfloat wqN\n"
      "float wqDd\nfloat wqRg\nfloat wqHs\nfloat wqTm\n"
      "Begin Function { rWho }\n"
      "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
      "let wqS := sv_Construct \"actors within 6 m:\"\n"
      "let wqN := 0\n"
      "let wqActors := GetActorsByProcessingLevel 0\n"
      "foreach wqEntry <- wqActors\n"
      "let wqA := *wqEntry\n"
      "if wqA != player\nif wqA != wqCar\n"
      "let wqM := (wqA.GetDistance wqCar) / 70\n"
      "if wqM < 6\nif wqN < 4\n"
      "let wqH := wqCar.GetHeadingAngle wqA\nlet wqDd := wqA.GetDead\nlet wqRg := wqA.GetIsRagdolled\nlet wqHs := wqA.IsCompassHostile\nlet wqTm := wqA.GetPlayerTeammate\n"
      "let wqT := sv_Construct \" [%n %i %.1fm %.0fdeg d%.0f r%.0f h%.0f t%.0f]\" wqA wqA wqM wqH wqDd wqRg wqHs wqTm\n"
      "let wqS := wqS + wqT\n"
      "endif\nlet wqN := wqN + 1\nendif\n"
      "endif\nendif\n"
      "loop\n"
      "let wqT := sv_Construct \" (%.0f in all)\" wqN\nlet wqS := wqS + wqT\n"
      "SetFunctionValue wqS\nEnd\n";

    bool ddRead(DriveState& s) {
      std::string text;

      if (!g_ddState || !vrNvseString(g_ddState, reinterpret_cast<void*>(player()), text))
        return false;

      float v[20] = { };
      int n = std::sscanf(text.c_str(), "%f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f",
        &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11], &v[12], &v[13], &v[14], &v[15], &v[16], &v[17],
        &v[18], &v[19]);

      if (n < 10)
        return false;

      s.speed = v[0]; s.vx = v[1]; s.hitC = v[2]; s.hitL = v[3]; s.hitR = v[4]; s.repeated = v[5]; s.vz = v[6]; s.front = v[7]; s.rear = v[8]; s.rigged = v[9];
      s.fatherZ = v[10]; s.vTimer = v[11]; s.health = v[12]; s.ramDelay = v[13]; s.collision = v[14]; s.trueSpeed = v[15]; s.ebrake = v[16]; s.throttle = v[17];
      s.hx = v[18]; s.hy = v[19];
      s.ok = true;
      return true;
    }

    // the carrier's character controller (its process +0x68, level +0x28 <= 1 (high / middle-high), controller +0x138: velocity +0x4F0 (Havok units/s,
    // 0.1 m), fall time +0x548, gravity +0x54C; as vr_climb.cpp reads the player's)
    bool ddController(float& vz, float& gravity, float& fallTime) {
      uintptr_t process = readField<uintptr_t>(g_car, 0x68);

      if (!process || readField<uint8_t>(process, 0x28) > 1)
        return false;

      uintptr_t controller = readField<uintptr_t>(process, 0x138);

      if (!controller || !VrGameMemory::readable(controller + 0x4F0, 0x60))
        return false;

      vz = readField<float>(controller, 0x4F8) * 0.1f;
      fallTime = readField<float>(controller, 0x548);
      gravity = readField<float>(controller, 0x54C);
      return true;
    }

    float ddRootZ() {
      return readField<VrVector3>(g_car, VrGame::RefLocation).z;
    }

    // the visual car's (Base's) world z before our glide, or -1e9
    float ddBaseRawZ() {
      if (vrWarthogGlideActive())
        return vrWarthogGlideRaw();

      return g_baseNode ? readField<VrVector3>(g_baseNode, VrGame::ObjectWorldTranslation).z : -1e9f;
    }

    std::string ddShort(const DriveState& s) {
      return str::format("speed ", s.speed, " m/s (forward ", s.vx, "), probes C ", s.hitC, " L ", s.hitL, " R ", s.hitR, " u, repeatedHit ", s.repeated,
        ", throttle ", s.throttle, " handbrake ", s.ebrake, ", collision speed ", s.collision, ", health ", s.health);
    }
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 30/11 stage A1 (the 3dc7 log: no stop was caused by an actor; the mod's own Ram (Ram.gek) only every 0.35 s, only hostile or over
  // 12 m/s, a push of ~13; its probes take a non-teammate, alive or dead, for a wall, Drive.gek 978-987). d3d9.vrWarthogRam (True): once a
  // frame driving over 3 m/s, the high-process actors in the car's way (from 35 % of its half length ahead of its middle to its nose plus
  // 0.12 s of travel, within its half width + 35 units, along the way it MOVES, so reversing too) are hit by us before the probes:
  //  on the game's main loop (the AI threads stopped there; the 10/11 Havok crash): teammates / the mod's crew left alone; the living
  //  take DamageAV Health (speed - 3)^2 x d3d9.vrWarthogRamDamage (no aggro, as the mod's Ram) and car.PushActorAway him
  //  speed x d3d9.vrWarthogRamForce (the game's knock, linear in it: CombatFormulas::GetKnockbackSpeed 0x646580); once his ragdoll is
  //  dynamic (<= 0.6 s) every body of it is thrown at (along x speed x d3d9.vrWarthogRamThrow, across 0.25 x speed away from the
  //  middle, up 2 + 0.12 x speed) m/s; the dead and the already ragdolled are thrown at once (the dead at 0.6 of it).
  //  the car's speed: within 0.5 s of such a contact, if the mod's speed falls under 75 % of the speed before it or turns back (its
  //  bounce / stop on him), its headingVelocityX/Y are given back x d3d9.vrWarthogRamKeep (twice at most). Statics are not touched.
  // Logs 'VR: Warthog ram:' (each contact, what the main loop did, the throw, the speed kept).
  namespace {
    bool  g_ramOn = true;            // d3d9.vrWarthogRam
    float g_ramForcePerMs = 3.0f;    // d3d9.vrWarthogRamForce (PushActorAway's force per m/s)
    float g_ramDamage = 1.5f;        // d3d9.vrWarthogRamDamage (health per (m/s over 3)^2)
    float g_ramThrow = 0.9f;         // d3d9.vrWarthogRamThrow (the ragdoll along the car's way at this share of its speed)
    float g_ramKeep = 0.88f;         // d3d9.vrWarthogRamKeep (the speed given back after a bounce / stop on him)
    void* g_ramScript = nullptr;
    void* g_ramKeepScript = nullptr;
    bool  g_ramTried = false;
    constexpr float RamHalfLength = 230.0f, RamHalfWidth = 125.0f;   // units: the probes at +215 / -220, the side rays at 123 (RoadSupport.gek)

    struct RamCool { uintptr_t actor = 0; float until = 0.0f; };
    RamCool  g_ramCool[16];
    uint32_t g_ramIds = 0, g_ramLogs = 0;
    float    g_ramContactAt = -100.0f, g_ramKeepHx = 0.0f, g_ramKeepHy = 0.0f, g_ramKeepSpeed = 0.0f;
    float    g_ramPrevHx = 0.0f, g_ramPrevHy = 0.0f;
    int      g_ramRestores = 0;
    bool     g_ramHavePrev = false;

    // the throws waiting for a ragdoll: touched on the main loop only
    struct RamThrow { uintptr_t actor = 0; uint32_t form = 0; VrVector3 v; float left = 0.0f; uint32_t id = 0; };
    RamThrow g_ramThrows[8];
    std::atomic<int>  g_ramPending { 0 };
    std::atomic<bool> g_ramTickQueued { false };
    std::chrono::steady_clock::time_point g_ramTickAt = std::chrono::steady_clock::now();

    using RamGetBodyFn  = uintptr_t (__fastcall*)(uintptr_t collision, void* unused);
    using RamActivateFn = void (__fastcall*)(uintptr_t body, void* unused);

    constexpr const char* RamText =
      "ref rWho\nref wqCar\nfloat wqF\nfloat wqD\nfloat wqC\nfloat wqE\n"
      "Begin Function { rWho, wqF, wqD, wqC, wqE }\n"
      "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
      "if rWho.GetPlayerTeammate\nSetFunctionValue 0\nreturn\nendif\n"
      "if eval (rWho.AuxVarGetFlt \"_H4WAttached\") != 0\nSetFunctionValue 0\nreturn\nendif\n"
      "if rWho.GetDead\nSetFunctionValue 2\nreturn\nendif\n"
      "if rWho.GetIsRagdolled\nSetFunctionValue 3\nreturn\nendif\n"
      "if wqD > 0\nrWho.DamageAV Health wqD\nendif\n"
      "if rWho.GetDead\nSetFunctionValue 4\nreturn\nendif\n"
      "wqCar.PushActorAway rWho wqF\n"
      "SetFunctionValue 1\nEnd\n";
    constexpr const char* RamKeepText =
      "ref rWho\nfloat wqA\nfloat wqB\nfloat wqC\nfloat wqD\n"
      "Begin Function { rWho, wqA, wqB, wqC, wqD }\n"
      "let H4WDriveQ.headingVelocityX := wqA\nlet H4WDriveQ.headingVelocityY := wqB\n"
      "SetFunctionValue 1\nEnd\n";

    bool ramListed(uintptr_t actor) {
      if (!actor || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return false;

      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      uint32_t end = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

      if (!actors || end > 4096 || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * sizeof(uintptr_t)))
        return false;

      for (uint32_t i = 0; i < end; i++)
        if (actors[i] == actor)
          return true;

      return false;
    }

    uintptr_t ramMovingBody(uintptr_t node) {
      uintptr_t collision = readField<uintptr_t>(node, VrGame::ObjectCollision);
      uintptr_t bhk = collision ? reinterpret_cast<RamGetBodyFn>(VrGame::CollisionObjectGetBody)(collision, nullptr) : 0;
      uintptr_t body = bhk ? readField<uintptr_t>(bhk, VrGame::RefObjectHavok) : 0;
      uint8_t motion = body ? readField<uint8_t>(body, VrGame::BodyMotionType) : 0;
      return body && motion != VrGame::MotionKeyframed && motion != VrGame::MotionFixed ? body : 0;
    }

    void ramBodies(uintptr_t node, uint32_t depth, uintptr_t* bodies, uint32_t& count) {
      if (!node || depth > 40 || count >= 32)
        return;

      if (uintptr_t body = ramMovingBody(node))
        bodies[count++] = body;

      uintptr_t asNode = vrGameAsNode(node);

      if (!asNode)
        return;

      auto children = readField<const uintptr_t*>(asNode, VrGame::NodeChildren);
      uint16_t childCount = readField<uint16_t>(asNode, VrGame::NodeChildCount);

      if (!children || childCount > 512 || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(children), childCount * sizeof(uintptr_t)))
        return;

      for (uint16_t i = 0; i < childCount; i++)
        ramBodies(children[i], depth + 1, bodies, count);
    }

    // every moving body of his ragdoll at this speed (m/s); how many (main loop only)
    uint32_t ramSetBodies(uintptr_t actor, const VrVector3& mps, bool apply) {
      if (!VrGameMemory::readable(VrGame::HavokScale, sizeof(float)))
        return 0;

      float k = VrGameUnitsPerMetre * *reinterpret_cast<const float*>(VrGame::HavokScale);
      uintptr_t bodies[32] = { };
      uint32_t count = 0;
      ramBodies(reference3D(actor), 0, bodies, count);

      if (!apply)
        return count;

      for (uint32_t i = 0; i < count; i++) {
        if (!VrGameMemory::readable(bodies[i] + VrGame::BodyLinearVelocity, 16))
          continue;

        alignas(16) float value[4];
        std::memcpy(value, reinterpret_cast<void*>(bodies[i] + VrGame::BodyLinearVelocity), sizeof(value));
        value[0] = mps.x * k;
        value[1] = mps.y * k;
        value[2] = mps.z * k;
        std::memcpy(reinterpret_cast<void*>(bodies[i] + VrGame::BodyLinearVelocity), value, sizeof(value));
        reinterpret_cast<RamActivateFn>(VrGame::EntityActivate)(bodies[i], nullptr);
      }

      return count;
    }

    // main loop: the throws whose ragdoll has become dynamic
    void ramThrowTick() {
      g_ramTickQueued = false;
      auto now = std::chrono::steady_clock::now();
      float dt = std::clamp(std::chrono::duration<float>(now - g_ramTickAt).count(), 0.0f, 0.1f);
      g_ramTickAt = now;
      int pending = 0;

      for (RamThrow& t : g_ramThrows) {
        if (!t.actor)
          continue;

        if (!ramListed(t.actor) || readField<uint32_t>(t.actor, VrGame::FormId) != t.form) {
          Logger::info(str::format("VR: Warthog ram #", t.id, ": he left the high process before his ragdoll was thrown"));
          t = RamThrow();
          continue;
        }

        uint32_t n = ramSetBodies(t.actor, t.v, false);

        if (n >= 3) {
          ramSetBodies(t.actor, t.v, true);
          Logger::info(str::format("VR: Warthog ram #", t.id, ": his ragdoll thrown (", n, " bodies) at ", t.v.x, " ", t.v.y, " ", t.v.z, " m/s (",
            vrLength(t.v), " m/s), ", 0.6f - t.left, " s after the push"));
          t = RamThrow();
          continue;
        }

        t.left -= dt;

        if (t.left <= 0.0f) {
          Logger::info(str::format("VR: Warthog ram #", t.id, ": no dynamic ragdoll within 0.6 s (", n, " moving bodies): only the game's push"));
          t = RamThrow();
          continue;
        }

        pending++;
      }

      g_ramPending = pending;
    }

    void ramOnMainLoop(uintptr_t actor, uint32_t form, float force, float damage, VrVector3 throwV, uint32_t id) {
      if (!ramListed(actor) || readField<uint32_t>(actor, VrGame::FormId) != form) {
        Logger::info(str::format("VR: Warthog ram #", id, ": he was no longer in the high process on the main loop"));
        return;
      }

      double r = -1.0;
      bool ran = g_ramScript && vrNvseNumberRefNumbers(g_ramScript, reinterpret_cast<void*>(actor), force, damage, 0.0f, 0.0f, r);
      int code = ran ? int(r + 0.5) : -1;
      const char* what = code == 0 ? "a teammate or the mod's crew: left alone" : code == 1 ? "alive: damaged and pushed" : code == 2 ? "dead: his body thrown"
                       : code == 3 ? "already ragdolled: thrown" : code == 4 ? "killed by the hit: his body thrown" : "the script did not run";
      uint32_t bodies = 0;

      if (code == 2 || code == 3)
        bodies = ramSetBodies(actor, code == 2 ? throwV * 0.6f : throwV, true);

      if (code == 1 || code == 4) {
        for (RamThrow& t : g_ramThrows) {
          if (!t.actor || t.actor == actor) {
            t = { actor, form, throwV, 0.6f, id };
            g_ramPending++;
            break;
          }
        }
      }

      Logger::info(str::format("VR: Warthog ram #", id, ": ", what, code == 2 || code == 3 ? str::format(" (", bodies, " bodies at once)") : std::string(),
        code == 1 || code == 4 ? std::string(" (the ragdoll thrown when it is dynamic)") : std::string()));
    }

    void warthogRamFrame(const DriveState& s, float dt) {
      if (!g_ramOn) {
        g_ramHavePrev = false;
        return;
      }

      wqEnsure_ram();   // stage 28: compiled ahead (wqPrecompileStep)

      // the throws waiting on the main loop: one tick a frame
      if (g_ramPending > 0 && !g_ramTickQueued.exchange(true))
        vrNvseRunOnMainLoop([] { ramThrowTick(); }, "the Warthog's ram throws");

      float speed = std::hypot(s.hx, s.hy);

      // the speed kept after a contact
      if (g_ddClock - g_ramContactAt < 0.5f && g_ramRestores < 2 && g_ramKeepSpeed > 3.0f && g_ramKeepScript) {
        bool back = g_ramKeepHx * s.hx + g_ramKeepHy * s.hy < 0.0f;

        if (speed < g_ramKeepSpeed * 0.75f || back) {
          double r = 0.0;

          if (vrNvseNumberRefNumbers(g_ramKeepScript, reinterpret_cast<void*>(player()), g_ramKeepHx * g_ramKeep, g_ramKeepHy * g_ramKeep, 0.0f, 0.0f, r)) {
            g_ramRestores++;
            Logger::info(str::format("VR: Warthog ram: the car's speed kept: the mod had it at ", speed, " m/s", back ? " BACKWARDS" : "", " ",
              g_ddClock - g_ramContactAt, " s after the contact (", g_ramKeepSpeed, " m/s before): given back ", g_ramKeepSpeed * g_ramKeep, " m/s"));
            speed = g_ramKeepSpeed * g_ramKeep;
          }
        }
      }

      float prevHx = g_ramHavePrev ? g_ramPrevHx : s.hx, prevHy = g_ramHavePrev ? g_ramPrevHy : s.hy;
      g_ramPrevHx = s.hx;
      g_ramPrevHy = s.hy;
      g_ramHavePrev = true;

      if (speed < 3.0f || !VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) || !VrGameMemory::readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return;

      auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
      uint32_t end = *reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd);

      if (!actors || end > 4096 || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(actors), end * sizeof(uintptr_t)))
        return;

      VrVector3 carAt = readField<VrVector3>(g_car, VrGame::RefLocation);
      // the world's velocity is (headingVelocityY, headingVelocityX): Drive.gek 1105-1124 (SetActorVelocity X from Y)
      VrVector3 dir  = { s.hy / speed, s.hx / speed, 0.0f };
      VrVector3 side = { dir.y, -dir.x, 0.0f };
      float lead = speed * VrGameUnitsPerMetre * 0.12f + 30.0f;
      uint32_t hits = 0;

      for (uint32_t i = 0; i < end && hits < 4; i++) {
        uintptr_t actor = actors[i];

        if (!actor || actor == g_car || !VrGameMemory::readable(actor + VrGame::RefLocation, sizeof(VrVector3)))
          continue;

        VrVector3 rel = readField<VrVector3>(actor, VrGame::RefLocation) - carAt;

        if (std::fabs(rel.z) > 220.0f)
          continue;

        float along  = rel.x * dir.x + rel.y * dir.y;
        float across = rel.x * side.x + rel.y * side.y;

        if (along < RamHalfLength * 0.35f || along > RamHalfLength + lead || std::fabs(across) > RamHalfWidth + 35.0f)
          continue;

        bool cooling = false;
        RamCool* freeSlot = nullptr;

        for (RamCool& c : g_ramCool) {
          if (c.actor == actor && g_ddClock < c.until)
            cooling = true;

          if (!freeSlot && (!c.actor || g_ddClock >= c.until))
            freeSlot = &c;
        }

        if (cooling)
          continue;

        // stage 28 (item 6): the other player's character here is only our copy of him (his own game never sees the hit)
        if (g_ramPeersOn && vrNetIsPeerCharacter(actor)) {
          static uint32_t peerSaid = 0;

          if (peerSaid++ < 5)
            Logger::info("VR: Warthog ram: a co-op peer's character in the way: not hit (d3d9.vrWarthogRamSkipPeers)");

          continue;
        }

        if (freeSlot)
          *freeSlot = { actor, g_ddClock + 0.8f };

        hits++;
        uint32_t id = ++g_ramIds;
        uint32_t form = readField<uint32_t>(actor, VrGame::FormId);
        float force = std::clamp(speed * g_ramForcePerMs, 4.0f, 150.0f);
        float over = std::max(0.0f, speed - 3.0f);
        float damage = std::clamp(over * over * g_ramDamage, 0.0f, 2000.0f);
        float away = across >= 0.0f ? 1.0f : -1.0f;
        VrVector3 throwV = dir * (speed * g_ramThrow) + side * (away * speed * 0.25f) + VrVector3 { 0.0f, 0.0f, 2.0f + speed * 0.12f };

        // the contact: the speed before it (last frame's, before any bounce of the mod)
        g_ramContactAt = g_ddClock;
        g_ramKeepHx = prevHx;
        g_ramKeepHy = prevHy;
        g_ramKeepSpeed = std::hypot(prevHx, prevHy);
        g_ramRestores = 0;

        if (g_ramLogs++ < 300)
          Logger::info(str::format("VR: Warthog ram #", id, ": form ", std::hex, form, std::dec, " ", along / VrGameUnitsPerMetre, " m ahead of the car's middle, ",
            across / VrGameUnitsPerMetre, " m across, the car at ", speed, " m/s: force ", force, ", damage ", damage, ", throw ", throwV.x, " ", throwV.y, " ",
            throwV.z, " m/s (d3d9.vrWarthogRam)"));

        vrNvseRunOnMainLoop([actor, form, force, damage, throwV, id] { ramOnMainLoop(actor, form, force, damage, throwV, id); }, "the Warthog's ram");
      }
    }

    // ------------------------------------------------------------------------------------------------------------------------------
    // 30/11 stage A2 (the 3dc7 log: 11 flights, none rising: the car always left a crest with the mod's vertical speed already -0.3 to
    // -3.3 m/s, its rise on the ramp (the root's) never handed to it; falling at 15 m/s2 (flight #6: -3.28 -> -10.53 m/s in 0.48 s); the
    // root jerked 0..24 cm a frame against a smooth fVerticalVelocity, the controller's vz -3..-14 m/s; the mod's band pull ('rigged') in
    // every air frame). d3d9.vrWarthogJump (True), with both axles off the ground:
    //  the launch: on the first air frame, the root's rise on the ground (its z a second, 60 ms average) handed to fVerticalVelocity
    //   when over 1 m/s at over 5 m/s (at most d3d9.vrWarthogLaunchMax); the rise then eased by the AirLift (12 m/s2, not 40);
    //  the fall: (15 - d3d9.vrWarthogFallGravity) x dt given back to fVerticalVelocity each frame while falling (9.81 m/s2);
    //  the airtime: the mod's fVerticalTimer held at d3d9.vrWarthogAirTimerCap (1.6 s: its damage 20 x t x 6 stays under the 200 that
    //   turns the engine off, never the 100000 of 3.5 s);
    //  d3d9.vrWarthogAirVelocitySync (True): the car's SetActorVelocity Z = fVerticalVelocity x 10 after the mod's script each frame
    //   (its root moved by the same speed as the drawn car).
    // Log 'VR: Warthog jump:' (each take-off and landing).
    bool  g_crestOn = true;           // d3d9.vrWarthogJump
    float g_fallGravity = 9.81f;     // d3d9.vrWarthogFallGravity
    float g_launchMax = 8.0f;        // d3d9.vrWarthogLaunchMax
    float g_airTimerCap = 1.6f;      // d3d9.vrWarthogAirTimerCap (0 = the mod's)
    bool  g_airSync = false;         // d3d9.vrWarthogAirVelocitySync (off by default; only downward when on)
    bool  g_crestLaunched = false;   // this flight is one of our launches
    uint32_t g_crestClamped = 0;     // frames whose upward speed was taken away
    void* g_crestScript = nullptr;
    bool  g_crestTried = false, g_crestHaveZ = false, g_crestAir = false;
    float g_crestRise = 0.0f, g_crestLastZ = 0.0f, g_crestLaunch = 0.0f, g_crestRiseAt = 0.0f, g_crestT = 0.0f, g_crestZ0 = 0.0f, g_crestTop = 0.0f;
    float g_crestVzTop = -1e9f, g_crestVzLow = 1e9f, g_crestTimerMost = 0.0f;
    uint32_t g_crestFlights = 0, g_crestFrames = 0, g_crestRan = 0;

    // wqA dt, wqB the launch (> 0), -1 = take any upward speed away, 0 nothing; wqC 1 sync downward, 2 ease the rise, 3 both; wqD the
    // timer's cap; the gravity inlined: falling (15 - g) x dt given back, rising after our launch (40 - g) x dt
    std::string JumpTextFor(float g) {
      return std::string("ref rWho\nref wqCar\nfloat wqA\nfloat wqB\nfloat wqC\nfloat wqD\nfloat wqV\nfloat wqW\n"
        "Begin Function { rWho, wqA, wqB, wqC, wqD }\n"
        "if eval H4WDriveQ.iFrontOnGround == 0 && H4WDriveQ.iRearOnGround == 0\n"
        "let wqV := H4WDriveQ.fVerticalVelocity\n"
        "if wqB > 0\nif wqB > wqV\nlet wqV := wqB\nendif\nendif\n"
        "if wqB < 0\nif wqV > 0\nlet wqV := 0\nendif\nendif\n"
        "if wqV < 0\nlet wqV := wqV + ") + std::to_string(15.0f - g) + " * wqA\nelse\n"
        "if wqC >= 2\nif wqV > 0\nlet wqV := wqV + " + std::to_string(40.0f - g) + " * wqA\nendif\nendif\nendif\n"
        "let H4WDriveQ.fVerticalVelocity := wqV\n"
        "if eval wqD > 0 && H4WDriveQ.fVerticalTimer > wqD\nlet H4WDriveQ.fVerticalTimer := wqD\nendif\n"
        "let wqW := 0\nif wqC == 1\nlet wqW := 1\nendif\nif wqC == 3\nlet wqW := 1\nendif\n"
        "if wqW\nif wqV < 0\nlet wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\nlet wqV := wqV * 10\nwqCar.SetActorVelocity Z wqV\nendif\nendif\n"
        "SetFunctionValue H4WDriveQ.fVerticalVelocity\nreturn\nendif\n"
        "SetFunctionValue -999\nEnd\n";
    }

    void warthogJumpFrame(const DriveState& s, float dt) {
      if (!g_crestOn) {
        g_crestHaveZ = g_crestAir = false;
        return;
      }

      float z = readField<VrVector3>(g_car, VrGame::RefLocation).z;
      bool air = s.front < 0.5f && s.rear < 0.5f;

      if (!air) {
        if (g_crestHaveZ && dt > 0.0f) {
          float rise = (z - g_crestLastZ) / VrGameUnitsPerMetre / dt;
          g_crestRise += (std::clamp(rise, -30.0f, 30.0f) - g_crestRise) * (1.0f - std::exp(-dt / 0.06f));
        }

        if (g_crestAir) {
          g_crestAir = false;

          if (g_crestFlights <= 80)
            Logger::info(str::format("VR: Warthog jump: flight #", g_crestFlights, " landed after ", g_crestT, " s (", g_crestFrames, " frames): launched ",
              g_crestLaunch, " m/s (the root's rise on the ground ", g_crestRiseAt, " m/s), fVerticalVelocity ", g_crestVzTop, " .. ", g_crestVzLow,
              " m/s, the root at most ", (g_crestTop - g_crestZ0) / VrGameUnitsPerMetre * 100.0f, " cm over where it left and landed ",
              (z - g_crestZ0) / VrGameUnitsPerMetre * 100.0f, " cm from it; fVerticalTimer at most ", g_crestTimerMost, " s (cap ", g_airTimerCap,
              "); the script ran in ", g_crestRan, " frames; an upward speed taken away in ", g_crestClamped, " frames; fall gravity ", g_fallGravity,
              " m/s2, the root's speed ", g_airSync ? "synced downward" : "the mod's", ", AirLift ", g_airOn ? "on" : "off"));
        }

        g_crestLastZ = z;
        g_crestHaveZ = true;
        return;
      }

      wqEnsure_crest();   // stage 28: compiled ahead (wqPrecompileStep)

      float launch = 0.0f;
      float speed = std::hypot(s.hx, s.hy);

      if (!g_crestAir) {
        g_crestAir = true;
        g_crestFlights++;
        g_crestT = 0.0f;
        g_crestFrames = g_crestRan = 0;
        g_crestZ0 = g_crestTop = z;
        g_crestVzTop = -1e9f;
        g_crestVzLow = 1e9f;
        g_crestTimerMost = 0.0f;
        g_crestRiseAt = g_crestRise;

        if (g_crestRise > 1.0f && speed > 5.0f)
          launch = std::min(g_crestRise, g_launchMax);

        g_crestLaunch = launch;
        g_crestLaunched = launch > 0.0f;
        g_crestClamped = 0;

        if (g_crestFlights <= 80)
          Logger::info(str::format("VR: Warthog jump: flight #", g_crestFlights, " off the ground at ", speed, " m/s; the root rose ", g_crestRise,
            " m/s on the ground, the mod's vertical speed ", s.vz, " m/s: ", launch > 0.0f ? str::format("LAUNCHED at ", launch, " m/s") : std::string("no launch (under 1 m/s or 5 m/s)")));
      }

      g_crestT += dt;
      g_crestFrames++;
      g_crestTop = std::max(g_crestTop, z);
      g_crestTimerMost = std::max(g_crestTimerMost, s.vTimer);
      double vz = -999.0;

      // 7277: a launch only on its first frame; a flight we did not launch never keeps an upward speed; after 4 s only the timer's cap
      bool late = g_crestT > 4.0f;
      float give = late ? 0.0f : dt;
      float wantB = late ? 0.0f : launch > 0.0f ? launch : g_crestLaunched ? 0.0f : -1.0f;
      float flags = late ? 0.0f : float((g_airSync ? 1 : 0) + (g_crestLaunched && !g_airOn ? 2 : 0));
      if (!late && !g_crestLaunched && s.vz > 0.0f)
        g_crestClamped++;

      if (g_crestScript && vrNvseNumberRefNumbers(g_crestScript, reinterpret_cast<void*>(player()), give, wantB, flags, g_airTimerCap, vz) && vz > -998.0) {
        g_crestRan++;
        g_crestVzTop = std::max(g_crestVzTop, float(vz));
        g_crestVzLow = std::min(g_crestVzLow, float(vz));
      }

      g_crestLastZ = z;
      g_crestHaveZ = true;
    }
  }


  void vrWarthogRamConfigure(bool on, float forcePerMs, float damage, float throwShare, float keep) {
    g_ramOn = on;
    g_ramForcePerMs = std::clamp(forcePerMs, 0.5f, 10.0f);
    g_ramDamage = std::clamp(damage, 0.0f, 20.0f);
    g_ramThrow = std::clamp(throwShare, 0.0f, 2.0f);
    g_ramKeep = std::clamp(keep, 0.0f, 1.0f);
    Logger::info(str::format("VR: Warthog ram: d3d9.vrWarthogRam ", on ? "on" : "off", " (stage A1: actors in the car's way pushed (force ", g_ramForcePerMs,
      " per m/s), damaged ((m/s over 3)^2 x ", g_ramDamage, "), their ragdolls thrown (", g_ramThrow, " of the speed), the car's speed kept (", g_ramKeep, "))"));
  }


  void vrWarthogJumpConfigure(bool on, float fallGravity, float launchMax, float timerCap, bool sync) {
    g_crestOn = on;
    g_fallGravity = std::clamp(fallGravity, 2.0f, 15.0f);
    g_launchMax = std::clamp(launchMax, 0.0f, 15.0f);
    g_airTimerCap = std::clamp(timerCap, 0.0f, 3.4f);
    g_airSync = sync;
    Logger::info(str::format("VR: Warthog jump: d3d9.vrWarthogJump ", on ? "on" : "off", " (stage A2: launch from the ramp's rise, at most ", g_launchMax,
      " m/s; falling at ", g_fallGravity, " m/s2 (the mod's 15); fVerticalTimer held at ", g_airTimerCap, " s; d3d9.vrWarthogAirVelocitySync ", sync ? "on" : "off", ")"));
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 30/11 (user: the third person 'mais suave, menos enjoo' at speed and in turns): d3d9.vrWarthogChaseSmooth (True). The old chase:
  // its anchor 0.3 s behind the seat (6 m late at 20 m/s, lurching on each speed change), its heading a 3/s lerp. Now: the anchor a
  // critically damped spring (5/s) on the seat 0.15 s ahead WITH the car's velocity fed forward (no lag at a steady speed); the height a
  // slower one (2.5/s) with the vertical speed of the last 0.6 s fed forward (no bump followed); the heading a critically damped spring
  // (d3d9.vrWarthogChaseYawOmega 3.5/s, at most 120 degrees/s) on the way the car MOVES (its facing when slow, reversing or spinning);
  // 6 m back + 0.06 m per m/s (8.5 at most), 2.2 m up + 0.015 per m/s; the horizon level, 10 degrees down. Measured, old or new:
  // 'VR: Warthog chase:' every 5 s (the camera's yaw rate peak / rms against the car's, its height's bob and vertical speed).
  namespace {
    bool  g_chaseSmoothOn = true;    // d3d9.vrWarthogChaseSmooth
    float g_chaseYawOmega = 3.5f;    // d3d9.vrWarthogChaseYawOmega
    bool  g_cHave = false;
    float g_cYaw = 0.0f, g_cYawRate = 0.0f, g_cZ = 0.0f, g_cVz = 0.0f, g_cCarVz = 0.0f, g_cSpeed = 0.0f;
    VrVector3 g_cPos, g_cVel, g_cSeatPrev, g_cCarVel;

    // 02/12 d3d9.vrCarChaseSpeed
    bool  g_ccOn = true;
    float g_ccBackFast = 10.0f, g_ccOverFast = 3.8f, g_ccFullKmh = 90.0f;
    float g_ccSpeed = 0.0f;       // m/s, the ground speed smoothed over ~0.8 s
    float g_ccOver = 2.2f;        // the height used (rate limited)
    float g_ccClear = 1.0f;       // the free share of the ray roof -> camera (the pull-in)
    float g_ccLog = 0.0f;
    uint32_t g_ccPulls = 0;
    bool  g_ccBlockedNow = false;

    bool  g_cmHave = false;
    float g_cmT = 0.0f, g_cmYaw = 0.0f, g_cmCarYaw = 0.0f, g_cmZ1 = 0.0f, g_cmZ2 = 0.0f;
    float g_cmYawPeak = 0.0f, g_cmYawSq = 0.0f, g_cmCarPeak = 0.0f, g_cmCarSq = 0.0f, g_cmBobPeak = 0.0f, g_cmBobSq = 0.0f, g_cmVzPeak = 0.0f;
    float g_cmDist = 0.0f, g_cmSpeedMost = 0.0f;
    float g_cmSx1 = 0.0f, g_cmSy1 = 0.0f, g_cmSx2 = 0.0f, g_cmSy2 = 0.0f, g_cmScrPeak = 0.0f, g_cmScrSq = 0.0f, g_cmJitPeak = 0.0f, g_cmJitSq = 0.0f;
    uint32_t g_cmSn = 0;
    uint32_t g_cmN = 0, g_cmZn = 0;

    float wrapPi(float a) {
      while (a > 3.14159265f) a -= 6.2831853f;
      while (a < -3.14159265f) a += 6.2831853f;
      return a;
    }
  }


  void vrWarthogChaseConfigure(bool smooth, float yawOmega) {
    g_chaseSmoothOn = smooth;
    g_chaseYawOmega = std::clamp(yawOmega, 1.0f, 12.0f);
    Logger::info(str::format("VR: Warthog chase: d3d9.vrWarthogChaseSmooth ", smooth ? "on" : "off", ", d3d9.vrWarthogChaseYawOmega ", g_chaseYawOmega,
      " /s (the third person: rigid on the drawn car, its heading a spring (45..120 deg/s), the distance by the speed, the horizon level)"));
  }


  void vrCarChaseConfigure(bool on, float backFast, float overFast, float fullKmh) {
    g_ccOn = on;
    g_ccBackFast = std::clamp(backFast, 6.0f, 20.0f);
    g_ccOverFast = std::clamp(overFast, 2.2f, 8.0f);
    g_ccFullKmh = std::clamp(fullKmh, 20.0f, 250.0f);
    Logger::info(str::format("VR: Car chase: d3d9.vrCarChaseSpeed ", on ? "on" : "off", ": from 6 m back / 2.2 m over at rest to ", g_ccBackFast, " m / ", g_ccOverFast,
      " m at ", g_ccFullKmh, " km/h (smoothed 0.8 s, the height at most 1 m/s), the anchor up to 2 m ahead, the camera pulled in by a ray from the roof"));
  }


  bool vrWarthogChaseSmooth() {
    return g_chaseSmoothOn;
  }


  // 30/11 (the 7277 log: 'tremendo inteiro'; the camera's height bob 7-20 cm, its place a spring on the seat with the speed fed forward
  // while the drawn car steps unevenly frame to frame: the car shook against the smoothed camera): the camera's place now RIGID on the
  // drawn car's seat point (vrWarthogSeat, read after the glide, the car's drawn pose), so the car cannot move on screen but by the
  // heading's spring; the heading a critically damped spring at most 45 deg/s standing .. 120 at 15 m/s (a donut no longer spins the
  // view at 120); the distance from the speed averaged over 1 s
  VrGameCameraPose vrWarthogChasePose(const VrGameCameraPose& seat, float dt, bool reset) {
    const float u = VrGameUnitsPerMetre;
    dt = std::clamp(dt, 0.0f, 0.1f);
    VrVector3 sp = seat.position;
    float fl = std::hypot(seat.forward.x, seat.forward.y);
    VrVector3 facing = fl > 1e-3f ? VrVector3 { seat.forward.x / fl, seat.forward.y / fl, 0.0f } : VrVector3 { 0.0f, 1.0f, 0.0f };
    // 03/12 f (user: "riding fast in third person, turning gives a LOT of motion sickness"): in a New Vegas Drivables ride the camera's height
    // follows the ride eased over 0.35 s (no road bumps) and its heading's spring 30 % softer
    const bool drv = vrDrivablesRiding();
    // 08/12 (camsuave0812): the seat's move in this frame (a cut: mode 6 puts its heading behind the car at once)
    const float seatMoved = g_cHave ? vrLength(sp - g_cSeatPrev) : 0.0f;

    if (reset || !g_cHave || vrLength(sp - g_cSeatPrev) > 40.0f * u) {
      g_cYaw = std::atan2(facing.x, facing.y);
      g_cYawRate = 0.0f;
      g_cSeatPrev = sp;
      g_cCarVel = { };
      g_cSpeed = 0.0f;
      g_cHave = true;
      g_cZ = sp.z;
    } else if (dt > 0.0f) {
      VrVector3 v = (sp - g_cSeatPrev) * (1.0f / dt);
      g_cCarVel = g_cCarVel + (VrVector3 { v.x, v.y, 0.0f } - g_cCarVel) * (1.0f - std::exp(-dt / 0.12f));
    }

    g_cSeatPrev = sp;

    // 04/12 g: not in 'Presa' (mode 5: rigid on the car, its height too); 08/12: nor 'Presa suave' (6, the same place)
    if (drv && !reset && dt > 0.0f && vrRideCameraMode() != 5 && vrRideCameraMode() != 6) {
      g_cZ += (sp.z - g_cZ) * std::min(1.0f, dt / 0.35f);
      sp.z = g_cZ;
    } else {
      g_cZ = sp.z;
    }

    float speed = std::hypot(g_cCarVel.x, g_cCarVel.y) / u;

    if (dt > 0.0f)
      g_cSpeed += (std::min(speed, 60.0f) - g_cSpeed) * (1.0f - std::exp(-dt / 1.0f));

    VrVector3 dir = facing;

    if (speed > 3.0f) {
      VrVector3 vd = { g_cCarVel.x / (speed * u), g_cCarVel.y / (speed * u), 0.0f };

      if (vrDot(vd, facing) > 0.3f) {
        float w = std::clamp((speed - 3.0f) / 5.0f, 0.0f, 1.0f);
        VrVector3 m = facing * (1.0f - w) + vd * w;
        float ml = std::hypot(m.x, m.y);
        dir = ml > 1e-3f ? VrVector3 { m.x / ml, m.y / ml, 0.0f } : facing;
      }
    }

    // 02/12 d3d9.vrCarChaseSpeed: the ground speed smoothed over 0.8 s (never pumping), its share of the way to the full speed
    float ccT = 0.0f;

    if (g_ccOn) {
      if (reset)
        g_ccSpeed = 0.0f;
      else if (dt > 0.0f)
        g_ccSpeed += (std::min(speed, 80.0f) - g_ccSpeed) * (1.0f - std::exp(-dt / 0.8f));

      float x = std::clamp(g_ccSpeed * 3.6f / g_ccFullKmh, 0.0f, 1.0f);
      ccT = x * x * (3.0f - 2.0f * x);
    }

    // 04/12 (user on 339d: "the camera is still not good in THIRD PERSON"; the 339d log: the camera's yaw rate 15-40 deg/s rms, peaks
    // 35-77, while the ride's was 20-57 rms: the heading spring passed most of every steering input to the view, and at 29-46 fps with
    // 35-61 % of the headset's slots repeated every world rotation is shown in uneven steps): d3d9.vrRideCameraMode 1 (smooth) / 2
    // (reposition) take the heading from the direction of travel through a dead band, a 1 s spring and a rate cap (vr_ride_comfort.cpp
    // vrRideChaseYaw); 0 = the spring below, as before
    const int32_t camMode = vrRideCameraMode();
    // 04/12 f (user on 812f: "an option BY STEPS, like walking on foot"; d3d9.vrRideCameraMode 3, vr_ride_comfort.cpp vrRideStepYaw): the
    // heading held, jumped behind the travel by whole steps once it is a step off; the place still follows the car (below)
    bool stepJumped = false;

    if (camMode != 6)
      vrRideSmoothLeft("another third-person camera mode");   // 08/12: once, only if mode 6 was on

    if (camMode == 3) {
      g_cYaw = vrRideStepYaw(1, std::atan2(dir.x, dir.y), dt, reset, drv ? "New Vegas Drivables chase" : "car chase", stepJumped);
      g_cYawRate = 0.0f;
    } else if (camMode == 4) {
      // 04/12 g (user on d310: "a reverse logic, another style"): 'Sem giro' - the heading held still in the world (vr_ride_comfort.cpp
      // vrRideFixedYaw), put behind the travel only when it is over 100 degrees off; the place below rigid on the car
      g_cYaw = vrRideFixedYaw(std::atan2(dir.x, dir.y), speed, dt, reset, drv ? "New Vegas Drivables chase" : "car chase", stepJumped);
      g_cYawRate = 0.0f;
    } else if (camMode == 5) {
      // 04/12 g: 'Presa' - on a pole behind the car: its own heading every frame, no spring (the car cannot move on screen)
      g_cYaw = std::atan2(facing.x, facing.y);
      g_cYawRate = 0.0f;
    } else if (camMode == 6) {
      // 08/12 (camsuave0812): 'Presa suave (rumo pela cabeca)' - the place below as 'Presa' (rigid on the car, along the camera's heading),
      // the heading held in the world and pulled behind the car by a slow capped spring only past the dead zone (vr_ride_comfort.cpp
      // vrRideSmoothYaw): the car's turns no longer baked into every frame; its forward speed signed (reversing holds the heading)
      const float forwardMs = vrDot(g_cCarVel, facing) / u;
      const char* why = reset ? "entered the third person" : seatMoved > 15.0f * u ? "a cut: the car moved over 15 m in a frame" : nullptr;
      g_cYaw = vrRideSmoothYaw(std::atan2(facing.x, facing.y), forwardMs, dt, why, drv ? "New Vegas Drivables chase" : "car chase");
      g_cYawRate = 0.0f;
    } else if (camMode >= 1) {
      g_cYaw = vrRideChaseYaw(std::atan2(dir.x, dir.y), speed, dt, reset);
      g_cYawRate = 0.0f;
    } else if (dt > 0.0f) {
      float w0 = g_chaseYawOmega * (1.0f + 0.35f * ccT) * (drv ? 0.7f : 1.0f);   // 02/12: a little less lag at speed (you see where you go)
      float most = (45.0f + 75.0f * std::clamp(speed / 15.0f, 0.0f, 1.0f)) / 57.2957795f;
      float err = wrapPi(std::atan2(dir.x, dir.y) - g_cYaw);
      g_cYawRate += (w0 * w0 * err - 2.0f * w0 * g_cYawRate) * dt;
      g_cYawRate = std::clamp(g_cYawRate, -most, most);
      g_cYaw = wrapPi(g_cYaw + g_cYawRate * dt);
    }

    // 02/12 c (user on d910: "the third-person cameras of BIG vehicles must be further away"): a New Vegas Drivables ride's own base
    // (vr_drivables.cpp: its bound and the mod's boom; d3d9.vrDrivablesChaseSize), FNVVR's cars' 6 m / 2.2 m otherwise
    float baseBack = 6.0f, baseOver = 2.2f;
    vrDrivablesChaseBase(baseBack, baseOver);
    float back = std::clamp(baseBack + 0.06f * g_cSpeed, baseBack, baseBack + 2.5f);
    float over = std::clamp(baseOver + 0.015f * g_cSpeed, baseOver, baseOver + 0.6f);
    float look = 0.0f;

    if (g_ccOn) {
      back = baseBack + (g_ccBackFast - 6.0f) * ccT;
      float overWant = baseOver + (g_ccOverFast - 2.2f) * ccT;

      if (reset)
        g_ccOver = overWant;
      else
        g_ccOver += std::clamp(overWant - g_ccOver, -1.0f * dt, 1.0f * dt);   // never faster than 1 m/s up or down

      over = g_ccOver;
      look = 2.0f * ccT;
    }

    // 04/12 g: 'Sem giro' a little further and higher (the car turning in front of you stays in view)
    if (camMode == 4) {
      back += 1.5f;
      over += 0.8f;
    }

    constexpr float Down = 0.17f;
    VrVector3 h = { std::sin(g_cYaw), std::cos(g_cYaw), 0.0f };
    VrGameCameraPose chase = seat;
    chase.right   = { h.y, -h.x, 0.0f };
    chase.forward = h * std::cos(Down) - VrVector3 { 0.0f, 0.0f, std::sin(Down) };
    chase.up      = h * std::sin(Down) + VrVector3 { 0.0f, 0.0f, std::cos(Down) };
    chase.position = sp + h * ((look - back) * u) + VrVector3 { 0.0f, 0.0f, over * u };

    // 03/12 (user: 'delayed frames' and sickness in third person at speed; d3d9.vrRideLazyChase, vr_ride_comfort.cpp): the camera holds
    // still while the place above is within a dead-zone radius of it, follows by a critically damped spring outside it, its height a
    // constant offset over the ground under it (a ray down; over the aircraft for a flying ride), not the car's bumps and jumps
    // 04/12 f: a step jumps the lazy camera's place with it (no glide sideways after the blink)
    // 04/12 g: never in 'Sem giro' / 'Presa' (their place rigid on the car: nothing between the car and the camera to judder)
    if (vrRideLazyChaseOn() && camMode != 2 && camMode != 4 && camMode != 5 && camMode != 6)   // 08/12: nor 'Presa suave'   // 04/12: the reposition mode holds its own still camera (below)
      chase.position = vrRideLazyChase(chase.position, seat.position, g_cCarVel, over, vrDrivablesFlying(), dt, reset || stepJumped);

    if (g_ccOn) {
      // the camera kept out of terrain / statics: one ray from the roof (0.5 m over the seat) to the camera; pulled in at once, let out slowly
      VrVector3 from = sp + VrVector3 { 0.0f, 0.0f, 0.5f * u };
      float frac = 1.0f;
      g_ccBlockedNow = false;

      // 02/12 c: a hit inside a New Vegas Drivables ride's own bound is its own hull (the camera clears it), not a wall
      if (!reset && vrOwnCarCameraRay(from, chase.position, frac) && !vrDrivablesOwnHull(from + (chase.position - from) * frac)) {
        float len = std::max(vrLength(chase.position - from), 1.0f);
        frac = std::clamp(frac - 0.5f * u / len, 0.15f, 1.0f);   // 0.5 m off the wall
        g_ccBlockedNow = frac < 0.999f;
      } else {
        frac = 1.0f;
      }

      if (reset)
        g_ccClear = 1.0f;
      else if (frac < g_ccClear) {
        if (g_ccClear - frac > 0.02f)
          g_ccPulls++;

        g_ccClear = frac;
      } else {
        g_ccClear = std::min(frac, g_ccClear + 0.8f * dt);
      }

      if (g_ccClear < 0.999f)
        chase.position = from + (chase.position - from) * g_ccClear;

      g_ccLog += dt;

      if (g_ccLog >= 2.0f) {
        g_ccLog = 0.0f;
        Logger::info(str::format("VR: Car chase: speed ", g_ccSpeed * 3.6f, " km/h (smoothed; raw ", speed * 3.6f, "), back ", back, " m, over ", over, " m, look-ahead ", look,
          " m, ray ", g_ccClear < 0.999f ? "PULLED IN to " : "clear ", g_ccClear < 0.999f ? str::format(g_ccClear * 100.0f, " % of the way") : std::string(), " (", g_ccPulls,
          " pull-ins so far)"));
      }
    }

    // 04/12 (d3d9.vrRideCameraMode 2, vr_ride_comfort.cpp): the camera still in the world (no turn, no move: nothing for the repeated
    // slots to judder), put again behind the ride with a short blink when it is too far, off to the side or turned away
    if (camMode == 2)
      chase = vrRideSnapChase(chase, seat.position, g_cCarVel, speed, dt, reset);

    // 04/12 (d3d9.vrRideChaseVignette): the edges darkened by the CAMERA's own turning (not the ride's)
    vrRideChaseVignette(chase, std::atan2(facing.x, facing.y), dt, reset);   // 04/12 g: + the vehicle's heading
    return chase;
  }


  void vrWarthogChaseMeasure(const VrGameCameraPose& chase, const VrGameCameraPose& seat, float dt, bool reset) {
    const float d2r = 57.2957795f;
    float yaw = std::atan2(chase.forward.x, chase.forward.y);
    float carYaw = std::atan2(seat.forward.x, seat.forward.y);
    float z = chase.position.z / VrGameUnitsPerMetre * 100.0f;

    if (reset || !g_cmHave || dt <= 0.0f) {
      g_cmHave = true;
      g_cmYaw = yaw;
      g_cmCarYaw = carYaw;
      g_cmZ1 = g_cmZ2 = z;
      g_cmZn = 0;
      g_cmSn = 0;
      return;
    }

    // the drawn car (its seat point) on screen: degrees right / up of the view's middle
    {
      VrVector3 rel = seat.position - chase.position;
      float fy = std::max(vrDot(rel, chase.forward), 1.0f);
      float sx = std::atan2(vrDot(rel, chase.right), fy) * d2r, sy = std::atan2(vrDot(rel, chase.up), fy) * d2r;

      if (g_cmSn >= 1) {
        float m = std::hypot(sx - g_cmSx1, sy - g_cmSy1);
        g_cmScrPeak = std::max(g_cmScrPeak, m);
        g_cmScrSq += m * m;
      }

      if (g_cmSn >= 2) {
        float j = std::hypot(sx - 2.0f * g_cmSx1 + g_cmSx2, sy - 2.0f * g_cmSy1 + g_cmSy2);
        g_cmJitPeak = std::max(g_cmJitPeak, j);
        g_cmJitSq += j * j;
      }

      g_cmSx2 = g_cmSx1; g_cmSy2 = g_cmSy1; g_cmSx1 = sx; g_cmSy1 = sy;
      g_cmSn++;
    }

    float rate = std::fabs(wrapPi(yaw - g_cmYaw)) / dt * d2r;
    float carRate = std::fabs(wrapPi(carYaw - g_cmCarYaw)) / dt * d2r;
    g_cmYaw = yaw;
    g_cmCarYaw = carYaw;
    g_cmYawPeak = std::max(g_cmYawPeak, rate);
    g_cmCarPeak = std::max(g_cmCarPeak, carRate);
    g_cmYawSq += rate * rate;
    g_cmCarSq += carRate * carRate;

    // 06/12 (perf: the bob line held 102-234 cm 'bobs' that were the camera's switch frames): a height jump over 50 cm in one frame is a
    // switch (first / third person, a reposition), not a bob: the height's history starts over there
    if (g_cmZn >= 1 && std::fabs(z - g_cmZ1) > 50.0f) {
      g_cmZn = 0;
      g_cmZ1 = g_cmZ2 = z;
    }

    g_cmVzPeak = std::max(g_cmVzPeak, g_cmZn >= 1 ? std::fabs(z - g_cmZ1) / 100.0f / dt : 0.0f);

    if (g_cmZn >= 2) {
      float bob = std::fabs(z - 2.0f * g_cmZ1 + g_cmZ2);
      g_cmBobPeak = std::max(g_cmBobPeak, bob);
      g_cmBobSq += bob * bob;
    }

    g_cmZ2 = g_cmZ1;
    g_cmZ1 = z;
    g_cmZn++;
    g_cmN++;
    g_cmT += dt;
    g_cmDist = vrLength(chase.position - seat.position) / VrGameUnitsPerMetre;
    g_cmSpeedMost = std::max(g_cmSpeedMost, g_cSpeed);

    if (g_cmT >= 5.0f && g_cmN > 0) {
      Logger::info(str::format("VR: Warthog chase: ", g_chaseSmoothOn ? "smooth" : "OLD", " over ", g_cmT, " s: the camera's yaw rate peak ", g_cmYawPeak,
        " deg/s, rms ", std::sqrt(g_cmYawSq / g_cmN), " (the car's ", g_cmCarPeak, " / ", std::sqrt(g_cmCarSq / g_cmN), "); its height: bob (2nd difference) peak ",
        g_cmBobPeak, " cm, rms ", std::sqrt(g_cmBobSq / std::max(1u, g_cmN)), " cm, vertical speed peak ", g_cmVzPeak, " m/s; ", g_cmDist,
        " m from the seat; the car at most ", g_cmSpeedMost, " m/s; the car ON SCREEN: moves ", std::sqrt(g_cmScrSq / g_cmN), " deg a frame rms (peak ",
        g_cmScrPeak, "), jitter (2nd difference) ", std::sqrt(g_cmJitSq / g_cmN), " deg rms (peak ", g_cmJitPeak, ")"));
      g_cmT = 0.0f;
      g_cmN = 0;
      g_cmYawPeak = g_cmYawSq = g_cmCarPeak = g_cmCarSq = g_cmBobPeak = g_cmBobSq = g_cmVzPeak = g_cmSpeedMost = 0.0f;
      g_cmScrPeak = g_cmScrSq = g_cmJitPeak = g_cmJitSq = 0.0f;
    }
  }

  // ------------------------------------------------------------------------------------------------------------------------------
  // 30/11 (user after the c9f3 test: 'melhora um pouco os frames em primeira pessoa tambem e tira um pouco o tremor'; the third person's
  // fix: the place locked to the drawn car, only the view's turning smoothed). d3d9.vrWarthogEyeSmooth (True), first person in the
  // driver's seat: the eye's place stays the fixed point of the drawn car (stage 26); the orientation the car gives the view is smoothed:
  // its yaw a critically damped spring with the car's yaw rate (0.1 s average) fed forward (a steady turn followed with no lag, the
  // frame-to-frame jitter filtered), its pitch a critically damped spring, the roll level; time constant d3d9.vrWarthogEyeSmoothSeconds
  // (0.2 s); a jump of over 30 degrees taken at once. The drawn car's height glided 1.5x softer in first person (vrWarthogEyeGlideFactor;
  // the cockpit moves with it, so it stays locked to the eye). Measured every 5 s, on or off: 'VR: Warthog eyes smooth:' (the view's yaw
  // and pitch jitter (2nd difference) raw / shown, the eye's height and the drawn car's (glided, raw) 2nd difference).
  namespace {
    bool  g_eyeSmoothOn = true;        // d3d9.vrWarthogEyeSmooth
    float g_eyeSmoothSeconds = 0.2f;   // d3d9.vrWarthogEyeSmoothSeconds
    constexpr float EyeGlideSofter = 1.5f;
    bool  g_esHave = false;
    float g_esYaw = 0.0f, g_esYawRate = 0.0f, g_esPitch = 0.0f, g_esPitchRate = 0.0f, g_esTargetYaw = 0.0f, g_esFf = 0.0f;
    uint32_t g_esSnaps = 0;

    // the measure: 0 raw yaw, 1 shown yaw, 2 raw pitch, 3 shown pitch (degrees), 4 the eye's height, 5 the glided car's, 6 the raw car's (cm)
    struct EyeSeries { float x1 = 0.0f, x2 = 0.0f, sq = 0.0f, peak = 0.0f; };
    EyeSeries g_em[7];
    uint32_t g_emN = 0, g_emSeen = 0;
    float g_emT = 0.0f;

    void eyeSeries(EyeSeries& s, float x, bool angle) {
      if (g_emSeen >= 2) {
        float d = angle ? wrapPi((x - s.x1) - (s.x1 - s.x2)) : (x - 2.0f * s.x1 + s.x2);
        d = std::fabs(d);
        s.sq += d * d;
        s.peak = std::max(s.peak, d);
      }

      s.x2 = s.x1;
      s.x1 = x;
    }
  }


  float vrWarthogEyeGlideFactor() {
    return g_eyeSmoothOn && g_seatKind == 1 && !(g_thirdOn && g_third) ? EyeGlideSofter : 1.0f;
  }


  void vrWarthogEyeSmoothConfigure(bool on, float seconds) {
    g_eyeSmoothOn = on;
    g_eyeSmoothSeconds = std::clamp(seconds, 0.05f, 1.0f);
    Logger::info(str::format("VR: Warthog eyes smooth: d3d9.vrWarthogEyeSmooth ", on ? "on" : "off", ", d3d9.vrWarthogEyeSmoothSeconds ", g_eyeSmoothSeconds,
      " (first person: the eye locked to the drawn car, its view's yaw (the yaw rate fed forward) and pitch smoothed, roll level; the drawn car's height ",
      EyeGlideSofter, "x softer)"));
  }


  // 30/11 (user after 1529: 'em primeira pessoa ao virar para os lados ainda ta meio enjoativo'; the 1529 lines: the pitch jitter cut 5-10x,
  // the yaw's hardly). d3d9.vrWarthogEyeYawSteady (True): the shown yaw = the car's yaw RATE filtered over d3d9.vrWarthogEyeYawRateSeconds
  // (0.25 s; its change at most d3d9.vrWarthogEyeYawAccel deg/s2, 360) integrated, pulled back to the car's yaw over 0.35 s, never more than
  // 20 degrees off (a steady turn: the rate matches, no lag). d3d9.vrWarthogTurnVignette (True): the eyes' edges darkened while the car
  // turns over d3d9.vrWarthogTurnVignetteFrom (20 deg/s), full 40 deg/s over it, at most d3d9.vrWarthogTurnVignetteStrength (0.6), in
  // 0.15 s, out 0.4 s (FSR 1's final pass, vr_fsr.cpp). Both in the 'Warthog eyes smooth:' line (the yaw RATE's jitter a frame, the
  // vignette's most and share of the time).
  namespace {
    bool  g_yawSteadyOn = true;       // d3d9.vrWarthogEyeYawSteady
    float g_yawRateSeconds = 0.25f;   // d3d9.vrWarthogEyeYawRateSeconds
    float g_yawAccel = 360.0f;        // d3d9.vrWarthogEyeYawAccel (deg/s2)
    bool  g_vigOn = true;             // d3d9.vrWarthogTurnVignette
    float g_vigStrength = 0.6f;       // d3d9.vrWarthogTurnVignetteStrength
    float g_vigFrom = 20.0f;          // d3d9.vrWarthogTurnVignetteFrom (deg/s)
    float g_ysRate = 0.0f, g_vigNow = 0.0f;
    // the measure: the yaw rate's change a frame (deg/s), the car's and the shown; the vignette
    float g_rmPrevCar = 0.0f, g_rmPrevShown = 0.0f, g_rmRateCar = 0.0f, g_rmRateShown = 0.0f;
    float g_rmCarSq = 0.0f, g_rmCarPeak = 0.0f, g_rmShownSq = 0.0f, g_rmShownPeak = 0.0f, g_vigMost = 0.0f, g_vigOnT = 0.0f, g_turnPeak = 0.0f;
    uint32_t g_rmSeen = 0;
    // 04/12 e: the turn rates (deg/s) the view took, the vehicle's and the shown, and the lag (degrees)
    float g_rtCarSq = 0.0f, g_rtCarPeak = 0.0f, g_rtShownSq = 0.0f, g_rtShownPeak = 0.0f, g_rtLagPeak = 0.0f;
    // 04/12 j (the 2313 log, DLL c4ab: right after boarding, the ride standing still - its own yaw rate -2.6 / -0.5 / 0 deg/s at 0.02 / 0.5 /
    // 2 s - the first-person tunnel at 0.7 for 2.5 s in the hot rod (L5611, the turn measured from the seat's heading peaking 1599 deg/s), 0.3
    // for 1.75 s in the flatbed (L7661), 0.3 for 4 s in the wheelchair (L12023); the user lowered both tunnels 70 -> 30 % right after (L5800)):
    // in a New Vegas Drivables ride the tunnel is driven by the RIDE ROOT's own heading (vrDrivablesRideFrame) as its NET turn over the last
    // 0.25 s (a swing back and forth adds up to little), and held off in the first 3 s after boarding while the ride is under 1 m/s
    struct TunnelSource {
      bool  boarded = false;
      std::chrono::steady_clock::time_point boardedAt;
      bool  said = false;
      bool  have = false;                  // the root's heading seen
      float yawPrev = 0.0f, yawU = 0.0f;   // radians; unwrapped
      float clock = 0.0f;                  // s of first-person frames
      float ringT[64] = { }, ringY[64] = { };
      int   head = 0, n = 0;
      bool  posHave = false;
      VrVector3 posPrev = { };
      float speed = 0.0f;                  // m/s, the seat point's travel (its own jumps left out)
      // the measure over the 5 s line
      float rootPeak = 0.0f, seatPeak = 0.0f, heldT = 0.0f, heldMost = 0.0f;
      uint32_t frames = 0, noRoot = 0, jumps = 0;
    } g_tun;
    // 04/12 f: the vehicle's heading minus the view's this frame (radians; 0 when the view is not turned off it): the body's seat keeps the
    // vehicle's heading (vr_stereo_renderer.cpp turns the body's seat pose back by it)
    float g_eyeYawOffset = 0.0f;

    // 04/12 g: the first-person sway absorber (vr_ride_comfort.h vrRideFirstSwayOn) and its measure
    struct SwayState {
      bool      have = false;
      VrVector3 prev;
      float     vz = 0.0f, vl = 0.0f, oz = 0.0f, ol = 0.0f;   // units/s; units
      float     dz1 = 0.0f, dl1 = 0.0f, sz1 = 0.0f, sl1 = 0.0f;
      uint32_t  k = 0, n = 0;
      float     t = 0.0f, rzSq = 0.0f, rlSq = 0.0f, szSq = 0.0f, slSq = 0.0f, rzPeak = 0.0f, rlPeak = 0.0f, oMost = 0.0f;
    } g_sway;
  }


  float vrWarthogEyeYawOffset() {
    return g_eyeYawOffset;
  }


  void vrWarthogTurnComfortConfigure(bool yawSteady, float rateSeconds, float accel, bool vignette, float strength, float from) {
    g_yawSteadyOn = yawSteady;
    g_yawRateSeconds = std::clamp(rateSeconds, 0.05f, 1.0f);
    g_yawAccel = std::clamp(accel, 30.0f, 3000.0f);
    g_vigOn = vignette;
    g_vigStrength = std::clamp(strength, 0.0f, 1.0f);
    g_vigFrom = std::clamp(from, 0.0f, 180.0f);
    Logger::info(str::format("VR: Warthog eyes smooth: d3d9.vrWarthogEyeYawSteady ", yawSteady ? "on" : "off", " (the car's yaw rate over ", g_yawRateSeconds,
      " s, changing at most ", g_yawAccel, " deg/s2), d3d9.vrWarthogTurnVignette ", vignette ? "on" : "off", " (from ", g_vigFrom, " deg/s, full ", g_vigFrom + 40.0f,
      ", strength ", g_vigStrength, ")"));
  }


  void vrWarthogEyeSmoothFrame(VrGameCameraPose& seat, float dt) {
    // 04/12 e (user on 73de: "turns need to be smoothed MORE in first AND third person inside the car - the world outside; turning to the
    // sides gives nausea"; the 1919 log: in New Vegas Drivables' first-person seat the eyes' base turned 13-65 deg/s rms, peaks 38-153,
    // with no smoothing and no vignette: this ran only for the Warthog's driver and our own cars): New Vegas Drivables' ground rides too
    // (never its aircraft), and the strength from the row '1a pessoa: suavizar o giro' (d3d9.vrRideFirstYaw: 0 off, 1 the keys as before,
    // 2 strong, 3 most) and '1a pessoa: escurecer ao girar' (d3d9.vrRideFirstVignette)
    const bool own = g_seatKind == 1 || vrOwnCarSeated();
    const bool drv = !own && vrDrivablesRiding() && !vrDrivablesFlying();
    const int32_t level = vrRideFirstYawLevel();
    const float vigStrength = vrRideFirstVignette(g_vigOn ? g_vigStrength : 0.0f);

    {
      static int32_t saidLevel = -1;
      static float saidVig = -1.0f;
      static bool saidDrv = false;

      if ((own || drv) && dt > 0.0f && (level != saidLevel || vigStrength != saidVig || drv != saidDrv)) {
        saidLevel = level;
        saidVig = vigStrength;
        saidDrv = drv;
        Logger::info(str::format("VR: Ride comfort: first-person turn (", drv ? "New Vegas Drivables ride" : g_seatKind == 1 ? "Warthog seat" : "our car", "): smoothing ",
          level, level == 0 ? " (off: the vehicle's heading as it is)" : level == 1 ? " (normal: the d3d9.vrWarthogEyeYaw* keys)" : level == 2 ? " (strong)"
          : level == 3 ? " (most)" : str::format(" (BY STEPS of ", vrRideStepDegrees(), " degrees: the view held, the cabin and the body turning under it)"),
          ", vignette ", vigStrength * 100.0f, " % from ", g_vigFrom, " deg/s"));
      }
    }

    if ((!own && !(drv && (level > 0 || vigStrength > 0.0f || vrRideFirstSwayOn()))) || dt <= 0.0f || dt > 0.25f) {   // 30/11: our own cars' seats too
      g_sway.have = false;   // 04/12 g
      g_esHave = false;
      g_emSeen = 0;
      g_rmSeen = 0;
      g_vigNow = 0.0f;
      g_ysRate = 0.0f;
      vrFsrSetVignette(vrDrivablesTurnVignette());   // 03/12 f: a New Vegas Drivables chase's turn vignette (0 otherwise)
      g_eyeYawOffset = 0.0f;

      // 04/12 j: out of a Drivables ride the tunnel's source starts over; in one (third person, a long frame) the boarding time kept,
      // the heading's history and the seat point's travel started again
      if (!drv) {
        g_tun = TunnelSource { };
      } else {
        if (!g_tun.boarded) {
          g_tun.boarded = true;
          g_tun.boardedAt = std::chrono::steady_clock::now();
        }

        g_tun.have = false;
        g_tun.posHave = false;
        g_tun.n = 0;
      }

      return;
    }

    float fl = vrLength(seat.forward);

    if (fl < 1e-3f) {
      g_eyeYawOffset = 0.0f;
      return;
    }

    // 04/12 g (user: "the Hover Bike in FIRST person is almost perfect"; the 2044 log: the hover's root never tilts, the bikes' and cars'
    // 2-3 degrees (the truck's 24-31), the seat point swinging with it): New Vegas Drivables ground rides: the seat's frame-to-frame
    // vertical / sideways jolt (its displacement minus its own 0.3 s average velocity's) absorbed into an offset of at most 6 cm that eases
    // back over 0.25 s, when '1a pessoa: amortecer balanco' is on (d3d9.vrRideFirstSway); measured on or off
    if (drv) {
      SwayState& W = g_sway;
      const float u = VrGameUnitsPerMetre, cmU = 100.0f / VrGameUnitsPerMetre;
      float rlen = std::hypot(seat.forward.x, seat.forward.y);
      VrVector3 rl = rlen > 1e-3f ? VrVector3 { seat.forward.y / rlen, -seat.forward.x / rlen, 0.0f } : VrVector3 { 1.0f, 0.0f, 0.0f };
      VrVector3 dd = seat.position - W.prev;

      if (!W.have || vrLength(dd) > 3.0f * u) {
        W = SwayState { true, seat.position };
      } else {
        W.prev = seat.position;
        float dz = dd.z, dl = vrDot(dd, rl);
        W.vz += (dz / dt - W.vz) * (1.0f - std::exp(-dt / 0.3f));
        W.vl += (dl / dt - W.vl) * (1.0f - std::exp(-dt / 0.3f));
        float oz0 = W.oz, ol0 = W.ol;

        if (vrRideFirstSwayOn()) {
          const float most = 0.06f * u, k = std::exp(-dt / 0.25f);
          W.oz = std::clamp((W.oz - (dz - W.vz * dt)) * k, -most, most);
          W.ol = std::clamp((W.ol - (dl - W.vl * dt)) * k, -most, most);
        } else {
          W.oz = W.ol = 0.0f;
        }

        float sz = dz + (W.oz - oz0), sl = dl + (W.ol - ol0);

        if (W.k >= 1) {
          float rz = (dz - W.dz1) * cmU, rlj = (dl - W.dl1) * cmU, shz = (sz - W.sz1) * cmU, shl = (sl - W.sl1) * cmU;
          W.rzSq += rz * rz;
          W.rlSq += rlj * rlj;
          W.szSq += shz * shz;
          W.slSq += shl * shl;
          W.rzPeak = std::max(W.rzPeak, std::fabs(rz));
          W.rlPeak = std::max(W.rlPeak, std::fabs(rlj));
          W.n++;
        }

        W.dz1 = dz; W.dl1 = dl; W.sz1 = sz; W.sl1 = sl;
        W.k++;
        W.oMost = std::max(W.oMost, std::hypot(W.oz, W.ol) * cmU);
        W.t += dt;

        if (W.t >= 5.0f && W.n > 0) {
          float q = 1.0f / float(W.n);
          Logger::info(str::format("VR: Ride comfort: first-person sway over ", W.t, " s (New Vegas Drivables ride, absorber ", vrRideFirstSwayOn() ? "ON" : "off",
            "): the seat's jolt a frame (2nd difference) vertical ", std::sqrt(W.rzSq * q), " cm rms (peak ", W.rzPeak, "), sideways ", std::sqrt(W.rlSq * q),
            " (peak ", W.rlPeak, "); shown vertical ", std::sqrt(W.szSq * q), ", sideways ", std::sqrt(W.slSq * q), "; the eye at most ", W.oMost,
            " cm off the seat point"));
          W.t = W.rzSq = W.rlSq = W.szSq = W.slSq = W.rzPeak = W.rlPeak = W.oMost = 0.0f;
          W.n = 0;
        }

        seat.position = seat.position + VrVector3 { 0.0f, 0.0f, W.oz } + rl * W.ol;
      }
    } else {
      g_sway.have = false;
    }

    VrVector3 f = seat.forward * (1.0f / fl);
    float ty = std::atan2(f.x, f.y), tp = std::asin(std::clamp(f.z, -1.0f, 1.0f));

    // 06/12 (the perf table on 052153: the tank's 30-degree stick steps in the hatch view came out as 72-121 deg/s glides 24-30 degrees
    // behind, peaks 1860 deg/s at the 30-degree lag cap): the player's own turn of the tank's view (vr_own_tank's right stick, summed) is
    // applied to the shown heading in the same frame, whole (a real step, or the stick's set rate), never smoothed as a vehicle's turn
    {
      static double seen = 0.0;
      static uint32_t said = 0;
      double sum = vrOwnTankViewTurns();
      float turned = float(sum - seen);
      seen = sum;

      if (own && g_esHave && std::fabs(turned) > 1e-5f && std::fabs(turned) < 3.2f) {
        float lagBefore = wrapPi(ty - turned - g_esYaw);
        g_esYaw = wrapPi(g_esYaw + turned);
        g_esTargetYaw = wrapPi(g_esTargetYaw + turned);

        if (level == 4)
          vrRideStepShift(0, turned);

        if (std::fabs(turned) > 0.2f && said < 60) {
          said++;
          Logger::info(str::format("VR: Ride comfort: the tank's stick turn ", turned * 57.2957795f, " deg applied to the first-person view in this frame (smoothing ", level,
            "); the lag left ", wrapPi(ty - g_esYaw) * 57.2957795f, " deg (before it ", lagBefore * 57.2957795f, ")"));
        }
      }
    }

    // 04/12 e: the lag allowed (normal 20 degrees as before, strong 30, most 40); a jump: 15 degrees past it (30 at least, as before)
    // 04/12 f: by steps (level 4) the steps' own logic (vrRideStepYaw) takes any turn, no jump test on the heading here
    const float lagMost = (level <= 1 ? 20.0f : level == 2 ? 30.0f : level == 3 ? 40.0f : vrRideStepDegrees()) * 0.0174532925f;
    const float snapAt = level == 4 ? 10.0f : std::max(0.5236f, lagMost + 0.2618f);

    if (!g_esHave || std::fabs(wrapPi(ty - g_esYaw)) > snapAt || std::fabs(tp - g_esPitch) > 0.5236f) {
      if (g_esHave)
        g_esSnaps++;

      g_esYaw = ty;
      g_esPitch = tp;
      g_esYawRate = g_esPitchRate = g_esFf = 0.0f;
      g_ysRate = 0.0f;

      // 04/12 f: by steps, started on the vehicle's heading
      if (level == 4) {
        bool jumped = false;
        g_esYaw = vrRideStepYaw(0, ty, dt, true, drv ? "New Vegas Drivables ride" : g_seatKind == 1 ? "Warthog seat" : "our car", jumped);
      }

      g_esHave = true;
    } else {
      float rate = std::clamp(wrapPi(ty - g_esTargetYaw) / dt, -6.0f, 6.0f);
      g_esFf += (rate - g_esFf) * (1.0f - std::exp(-dt / 0.1f));
      float w = 1.0f / g_eyeSmoothSeconds;
      int steps = std::max(1, int(dt / 0.004f) + 1);
      float h = dt / float(steps);

      // 30/11: d3d9.vrWarthogEyeYawSteady: the car's rate filtered, its change limited, integrated, pulled back to the car's yaw
      // 04/12 e: strong / most: the rate filtered over 0.5 / 0.8 s, its change at most 150 / 90 deg/s2, pulled back over 0.8 / 1.4 s,
      // the pull quicker as the lag nears its most (5x at it: no hard stop against the clamp in a long turn)
      const bool steady = (level >= 2 && level <= 3) || (level == 1 && g_yawSteadyOn);

      // 04/12 f (user on 812f: "instead of it following, an option BY STEPS, like walking on foot"): the view's heading held still in the
      // world while the vehicle turns, jumped by whole steps once it is a step off (vr_ride_comfort.cpp vrRideStepYaw: the blink, the log)
      if (level == 4) {
        bool jumped = false;
        g_esYaw = vrRideStepYaw(0, ty, dt, false, drv ? "New Vegas Drivables ride" : g_seatKind == 1 ? "Warthog seat" : "our car", jumped);
        g_ysRate = g_esFf;
        g_esYawRate = 0.0f;
      } else if (steady) {
        // 30/11: a donut / drift followed 4x quicker (its spin felt, not hidden behind the 20 degree clamp)
        bool spinning = g_donutWas || vrOwnCarSpinning();
        float rateSeconds = level == 1 ? g_yawRateSeconds : level == 2 ? 0.5f : 0.8f;
        float accel = level == 1 ? g_yawAccel : level == 2 ? 150.0f : 90.0f;
        float pull = level == 1 ? 0.35f : level == 2 ? 0.8f : 1.4f;
        float most = accel * (spinning ? 4.0f : 1.0f) / 57.2957795f * dt;
        g_ysRate += std::clamp((rate - g_ysRate) * (1.0f - std::exp(-dt / (spinning ? 0.08f : rateSeconds))), -most, most);
        g_esYaw = wrapPi(g_esYaw + g_ysRate * dt);
        float err = wrapPi(ty - g_esYaw);

        if (level >= 2) {
          float k = err / lagMost;
          pull /= 1.0f + 4.0f * k * k;
        }

        float pullStep = err * (1.0f - std::exp(-dt / pull));

        // 04/12 f (the 1959 log, Warthog seat, strong: 'the vehicle turned ... peak 84, the view ... peak 120', lag 22 degrees): the quick
        // pull near the most lag turned the view FASTER than the vehicle; now the view's turn rate is never above the vehicle's own (0.1 s
        // average) or the filtered rate, + 5 deg/s (the lag's hard limit below still holds)
        if (level >= 2) {
          float cap = std::max(std::fabs(g_esFf), std::fabs(g_ysRate)) + 0.0873f;
          float total = std::clamp(g_ysRate + pullStep / dt, -cap, cap);
          pullStep = (total - g_ysRate) * dt;
        }

        g_esYaw = wrapPi(g_esYaw + pullStep);
        err = wrapPi(ty - g_esYaw);

        if (std::fabs(err) > lagMost)
          g_esYaw = wrapPi(ty - (err > 0.0f ? lagMost : -lagMost));

        g_esYawRate = g_ysRate;
      } else {
        g_ysRate = g_esFf;

        // 04/12 e: level 0: the heading as it is (kept here so the jump test above does not fire on a stale heading)
        if (level == 0) {
          g_esYaw = ty;
          g_esYawRate = g_esFf;
        }
      }

      for (int i = 0; i < steps; i++) {
        if (!steady && level == 1) {
          g_esYawRate += (w * w * wrapPi(ty - g_esYaw) + 2.0f * w * (g_esFf - g_esYawRate)) * h;
          g_esYaw = wrapPi(g_esYaw + g_esYawRate * h);
        }

        g_esPitchRate += (w * w * (tp - g_esPitch) - 2.0f * w * g_esPitchRate) * h;
        g_esPitch += g_esPitchRate * h;
      }
    }

    g_esTargetYaw = ty;
    // 04/12 e: level 0 the vehicle's heading as it is; a Drivables ride: only the yaw (its pitch / roll the horizon lock's, vrRideHorizon)
    const bool applied = own ? g_eyeSmoothOn : level > 0;
    float shownYaw = applied && level > 0 ? g_esYaw : ty, shownPitch = own && g_eyeSmoothOn ? g_esPitch : tp;
    g_eyeYawOffset = applied ? wrapPi(ty - shownYaw) : 0.0f;

    // the measure (on or off)
    const float d2r = 57.2957795f, cm = 100.0f / VrGameUnitsPerMetre;

    // 30/11: the yaw RATE's change a frame (deg/s), the car's and the shown (a frame's length does not count in it)
    {
      float rc = wrapPi(ty - g_rmPrevCar) / dt * d2r, rs = wrapPi(shownYaw - g_rmPrevShown) / dt * d2r;

      // 04/12 e: the turn rates themselves and the lag
      if (g_rmSeen >= 1) {
        g_rtCarSq += rc * rc;
        g_rtCarPeak = std::max(g_rtCarPeak, std::fabs(rc));
        g_rtShownSq += rs * rs;
        g_rtShownPeak = std::max(g_rtShownPeak, std::fabs(rs));
      }

      g_rtLagPeak = std::max(g_rtLagPeak, std::fabs(wrapPi(ty - shownYaw)) * d2r);

      if (g_rmSeen >= 2) {
        float jc = std::fabs(rc - g_rmRateCar), js = std::fabs(rs - g_rmRateShown);
        g_rmCarSq += jc * jc;
        g_rmCarPeak = std::max(g_rmCarPeak, jc);
        g_rmShownSq += js * js;
        g_rmShownPeak = std::max(g_rmShownPeak, js);
      }

      if (g_rmSeen >= 1) {
        g_rmRateCar = rc;
        g_rmRateShown = rs;
      }

      g_rmPrevCar = ty;
      g_rmPrevShown = shownYaw;
      g_rmSeen++;
    }

    // 30/11: d3d9.vrWarthogTurnVignette: by the car's turning (its filtered rate)
    // 04/12 g (user: "the darkening does NOTHING"; the live log at smoothing 3: most 0.176 / 0.031 / 0.0005): it took the VIEW's rate,
    // which the smoothing itself slows; now the VEHICLE's own (0.1 s average: what the eyes see turn but the inner ear does not feel), in
    // 0.1 s, out 0.4 s (vr_fsr.cpp draws it as a tunnel now)
    {
      float turn = std::fabs(g_esFf) * d2r;

      // 04/12 j: a Drivables ride: the ride root's net turn over 0.25 s; held off while boarding (first 3 s, under 1 m/s)
      if (drv) {
        auto nowC = std::chrono::steady_clock::now();

        if (!g_tun.boarded) {
          g_tun.boarded = true;
          g_tun.boardedAt = nowC;
        }

        if (!g_tun.said) {
          g_tun.said = true;
          Logger::info("VR: Ride comfort: first-person tunnel (New Vegas Drivables ride): from the ride root's own heading, its net turn over 0.25 s "
            "(not the seat's heading); held off for the first 3 s after boarding while the ride is under 1 m/s");
        }

        float since = std::chrono::duration<float>(nowC - g_tun.boardedAt).count();

        // the speed from the seat point's travel; a jump of the seat point itself (its fixing at boarding) left out
        if (g_tun.posHave) {
          float moved = vrLength(seat.position - g_tun.posPrev) / VrGameUnitsPerMetre;

          if (moved > 0.5f && moved > 3.0f * std::max(g_tun.speed, 1.0f) * dt)
            g_tun.jumps++;
          else
            g_tun.speed += (moved / dt - g_tun.speed) * std::min(1.0f, dt / 0.3f);
        }

        g_tun.posPrev = seat.position;
        g_tun.posHave = true;

        // the root's heading (the seat's when the root's frame cannot be read)
        VrVector3 rf, ru;
        bool ra = false;
        int rl = -1;
        float ry = ty;

        if (vrDrivablesRideFrame(rf, ru, ra, rl) && std::hypot(rf.x, rf.y) > 0.2f)
          ry = std::atan2(rf.x, rf.y);
        else
          g_tun.noRoot++;

        g_tun.yawU = g_tun.have ? g_tun.yawU + wrapPi(ry - g_tun.yawPrev) : ry;
        g_tun.yawPrev = ry;
        g_tun.have = true;
        g_tun.clock += dt;
        g_tun.ringT[g_tun.head] = g_tun.clock;
        g_tun.ringY[g_tun.head] = g_tun.yawU;
        g_tun.head = (g_tun.head + 1) % 64;
        g_tun.n = std::min(g_tun.n + 1, 64);

        float oldT = g_tun.clock, oldY = g_tun.yawU;

        for (int k = 1; k < g_tun.n; k++) {
          int i = (g_tun.head - 1 - k + 128) % 64;

          if (g_tun.clock - g_tun.ringT[i] > 0.25f)
            break;

          oldT = g_tun.ringT[i];
          oldY = g_tun.ringY[i];
        }

        float span = g_tun.clock - oldT;
        float rootTurn = span >= 0.08f ? std::fabs(g_tun.yawU - oldY) / span * d2r : 0.0f;
        bool held = since < 3.0f && g_tun.speed < 1.0f;

        g_tun.seatPeak = std::max(g_tun.seatPeak, turn);
        g_tun.rootPeak = std::max(g_tun.rootPeak, rootTurn);

        if (held) {
          g_tun.heldT += dt;
          g_tun.heldMost = std::max(g_tun.heldMost, rootTurn);
        }

        g_tun.frames++;
        turn = held ? 0.0f : rootTurn;
      }

      g_turnPeak = std::max(g_turnPeak, turn);
      // 04/12 e: the strength from the row '1a pessoa: escurecer ao girar' / d3d9.vrRideFirstVignette when chosen, else the key's
      float want = std::min(vigStrength, g_donutWas ? g_donutVignette : 1.0f) * std::clamp((turn - g_vigFrom) / 40.0f, 0.0f, 1.0f);
      g_vigNow += (want - g_vigNow) * (1.0f - std::exp(-dt / (want > g_vigNow ? 0.1f : 0.4f)));
      vrFsrSetVignette(g_vigNow);
      g_vigMost = std::max(g_vigMost, g_vigNow);
      g_vigOnT += g_vigNow > 0.05f ? dt : 0.0f;
    }
    eyeSeries(g_em[0], ty, true);
    eyeSeries(g_em[1], shownYaw, true);
    eyeSeries(g_em[2], tp, false);
    eyeSeries(g_em[3], shownPitch, false);
    eyeSeries(g_em[4], seat.position.z * cm, false);
    eyeSeries(g_em[5], g_glideZ * cm, false);
    eyeSeries(g_em[6], g_glideRaw * cm, false);

    if (g_emSeen >= 2)
      g_emN++;

    g_emSeen++;
    g_emT += dt;

    if (g_emT >= 5.0f && g_emN > 0) {
      auto rms = [&] (int i, float k) { return std::sqrt(g_em[i].sq / g_emN) * k; };
      Logger::info(str::format("VR: Warthog eyes smooth: ", g_eyeSmoothOn ? "on" : "OFF", " over ", g_emT, " s: the view's yaw jitter (2nd difference) shown ",
        rms(1, d2r), " deg rms (peak ", g_em[1].peak * d2r, ") against the car's ", rms(0, d2r), " (peak ", g_em[0].peak * d2r, "); pitch jitter shown ",
        rms(3, d2r), " (peak ", g_em[3].peak * d2r, ") against ", rms(2, d2r), " (peak ", g_em[2].peak * d2r, "); the eye's height 2nd difference ",
        rms(4, 1.0f), " cm rms (peak ", g_em[4].peak, "); the drawn car's height glided ", rms(5, 1.0f), " cm (peak ", g_em[5].peak, "), raw ", rms(6, 1.0f),
        " cm (peak ", g_em[6].peak, "); glide x", vrWarthogEyeGlideFactor(), "; ", g_esSnaps, " snaps over 30 degrees so far; the yaw RATE's change a frame shown ",
        std::sqrt(g_rmShownSq / g_emN), " deg/s rms (peak ", g_rmShownPeak, ") against the car's ", std::sqrt(g_rmCarSq / g_emN), " (peak ", g_rmCarPeak,
        "), steady yaw ", g_yawSteadyOn ? "on" : "off", "; the car turned at most ", g_turnPeak, " deg/s, the vignette at most ", g_vigMost, ", on ", g_vigOnT,
        " s (strength ", vigStrength, ")"));
      // 04/12 e: the turn the view took, by seat and level
      Logger::info(str::format("VR: Ride comfort: first-person turn over ", g_emT, " s (", drv ? "New Vegas Drivables ride" : g_seatKind == 1 ? "Warthog seat" : "our car",
        ", smoothing ", level, "): the vehicle turned ", std::sqrt(g_rtCarSq / g_emN), " deg/s rms (peak ", g_rtCarPeak, "), the view ", std::sqrt(g_rtShownSq / g_emN),
        " (peak ", g_rtShownPeak, "); its change a frame ", std::sqrt(g_rmShownSq / g_emN), " deg/s rms against the vehicle's ", std::sqrt(g_rmCarSq / g_emN),
        "; the view at most ", g_rtLagPeak, level == 4 ? " degrees off the vehicle (steps of " : " degrees behind the vehicle (most ", lagMost * d2r, "); vignette at most ", g_vigMost, ", on ", g_vigOnT, " s"));
      // 04/12 j: the tunnel's source
      if (drv && g_tun.frames > 0) {
        Logger::info(str::format("VR: Ride comfort: first-person tunnel source over ", g_emT, " s (New Vegas Drivables ride): the ride root's net turn over 0.25 s, most ",
          g_tun.rootPeak, " deg/s (the seat's heading's filtered rate, no longer used, most ", g_tun.seatPeak, "); the root's frame not read in ", g_tun.noRoot,
          " of ", g_tun.frames, " frames (the seat's heading then); held off at boarding (first 3 s under 1 m/s) for ", g_tun.heldT, " s (the root turning at most ",
          g_tun.heldMost, " deg/s then); the ride ", g_tun.speed, " m/s now (the seat point's travel; ", g_tun.jumps, " jumps of it left out)"));
        g_tun.rootPeak = g_tun.seatPeak = g_tun.heldT = g_tun.heldMost = 0.0f;
        g_tun.frames = g_tun.noRoot = g_tun.jumps = 0;
      }

      g_rmCarSq = g_rmCarPeak = g_rmShownSq = g_rmShownPeak = g_vigMost = g_vigOnT = g_turnPeak = 0.0f;
      g_rtCarSq = g_rtCarPeak = g_rtShownSq = g_rtShownPeak = g_rtLagPeak = 0.0f;
      g_emT = 0.0f;
      g_emN = 0;

      for (EyeSeries& s : g_em)
        s.sq = s.peak = 0.0f;
    }

    if (!applied)
      return;

    float cp = std::cos(shownPitch);
    VrVector3 fw = { std::sin(shownYaw) * cp, std::cos(shownYaw) * cp, std::sin(shownPitch) };
    VrVector3 rt = { std::cos(shownYaw), -std::sin(shownYaw), 0.0f };
    seat.forward = fw;
    seat.right   = rt;
    seat.up      = { rt.y * fw.z - rt.z * fw.y, rt.z * fw.x - rt.x * fw.z, rt.x * fw.y - rt.y * fw.x };
  }

  float vrWarthogModSpeed() {
    return g_ddHavePrev ? g_ddPrev.speed : float(g_donutSpeed);
  }

  void vrWarthogDriveDiagConfigure(bool on) {
    g_ddOn = on;
    Logger::info(str::format("VR: Warthog hit: d3d9.vrWarthogDriveDiag ", on ? "on" : "off",
      " (stage A0, diagnostic only: 'Warthog hit:' on probe hits / speed drops / bounces, 'Warthog air trace:' every frame in the air)"));
  }


  void vrWarthogDriveDiagFrame(float dt) {
    bool driving = (g_ddOn || g_ramOn || g_crestOn) && g_seatKind == 1 && g_seatPhase == 2 && g_car && !g_absent;

    if (!driving || dt <= 0.0f || dt > 0.25f) {
      g_ddHavePrev = false;
      g_ddAir = false;
      g_ddFollow = 0;
      return;
    }

    g_ddClock += dt;

    wqEnsure_dd();   // stage 28: compiled ahead (wqPrecompileStep)

    DriveState s;

    if (!ddRead(s))
      return;

    // 30/11 stages A1 / A2 (their own keys)
    warthogRamFrame(s, dt);
    warthogJumpFrame(s, dt);

    if (!g_ddOn) {
      g_ddLastRootZ = ddRootZ();
      g_ddPrev = s;
      g_ddHavePrev = true;
      return;
    }

    float rootZ = ddRootZ();
    float baseZ = ddBaseRawZ();
    float cvz = 0.0f, cgrav = 0.0f, cfall = 0.0f;
    bool  haveCtl = ddController(cvz, cgrav, cfall);

    // the mod's Ram re-arms its delay to 0.35 when it runs (Drive.gek 967-974)
    if (g_ddHavePrev && s.ramDelay > g_ddPrev.ramDelay + 0.1f)
      g_ddRamAt = g_ddClock;

    // ---- hits
    if (g_ddHavePrev) {
      const DriveState& p = g_ddPrev;
      float probeMin = std::min(s.hitC, std::min(s.hitL, s.hitR));
      bool probe = probeMin < 36.0f && (std::fabs(p.speed) > 1.0f || std::fabs(s.speed) > 1.0f);
      bool drop = p.speed > 2.0f && s.speed < p.speed * 0.7f;
      bool flip = p.vx > 1.0f && s.vx < -0.2f;

      if ((probe || drop || flip) && g_ddClock - g_ddEventAt >= 0.25f && g_ddHitLines < 600) {
        g_ddEventAt = g_ddClock;
        g_ddEvents++;
        g_ddFollow = 6;
        std::string rays, actors;

        if (g_ddProbes)
          vrNvseString(g_ddProbes, reinterpret_cast<void*>(player()), rays);

        if (g_ddActors)
          vrNvseString(g_ddActors, reinterpret_cast<void*>(player()), actors);

        float ramAgo = g_ddClock - g_ddRamAt;
        Logger::info(str::format("VR: Warthog hit: #", g_ddEvents, " (", probe ? "probe<36 " : "", drop ? "speed drop " : "", flip ? "bounce back " : "",
          "): speed ", p.speed, " -> ", s.speed, " m/s, forward ", p.vx, " -> ", s.vx, "; probes C ", s.hitC, " L ", s.hitL, " R ", s.hitR,
          " u (was ", p.hitC, " ", p.hitL, " ", p.hitR, "), repeatedHit ", s.repeated, ", collision speed ", s.collision, ", health ", p.health, " -> ", s.health,
          ", throttle ", s.throttle, " handbrake ", s.ebrake, "; the mod's Ram ", ramAgo < 2.0f ? str::format("ran ", ramAgo, " s ago") : std::string("not in the last 2 s"),
          " (its delay ", s.ramDelay, ")"));
        Logger::info(str::format("VR: Warthog hit: #", g_ddEvents, " ", rays.empty() ? std::string("rays: (no reader)") : rays));
        Logger::info(str::format("VR: Warthog hit: #", g_ddEvents, " ", actors.empty() ? std::string("actors: (no reader)") : actors));
        g_ddHitLines += 3;
      } else if (g_ddFollow > 0 && g_ddHitLines < 600) {
        Logger::info(str::format("VR: Warthog hit: #", g_ddEvents, " +", 7 - g_ddFollow, ": ", ddShort(s)));
        g_ddFollow--;
        g_ddHitLines++;
      }
    }

    // ---- the air
    bool air = s.front < 0.5f && s.rear < 0.5f;
    float step = g_ddHavePrev ? (rootZ - g_ddLastRootZ) / VrGameUnitsPerMetre * 100.0f : 0.0f;
    float gap = baseZ > -1e8f ? (baseZ - rootZ) / VrGameUnitsPerMetre * 100.0f : -999.0f;

    if (air && !g_ddAir) {
      g_ddAir = true;
      g_ddFlights++;
      g_ddAirTime = 0.0f;
      g_ddAirVz0 = s.vz;
      g_ddAirHealth0 = s.health;
      g_ddRootZ0 = rootZ;
      g_ddRootStepMost = g_ddGapMost = g_ddTimerMost = 0.0f;
      g_ddCtrlVzMin = 1e9f;
      g_ddCtrlVzMax = -1e9f;
      g_ddAirFrames = g_ddRiggedFrames = g_ddAirLines = 0;

      if (g_ddFlights <= 60)
        Logger::info(str::format("VR: Warthog air trace: flight #", g_ddFlights, " off the ground at ", s.speed, " m/s, rising ", s.vz,
          " m/s (fVerticalVelocity); per frame: dt ms | root z cm, its step cm | Base (visual, raw) over the root cm, fatherZ u | fVerticalVelocity m/s |"
          " controller vz m/s, gravity, fall time s | rigged | fVerticalTimer s | health"));
    }

    if (air) {
      g_ddAirTime += dt;
      g_ddAirFrames++;
      g_ddRootStepMost = std::max(g_ddRootStepMost, std::fabs(step));

      if (gap > -998.0f)
        g_ddGapMost = std::max(g_ddGapMost, std::fabs(gap));

      g_ddTimerMost = std::max(g_ddTimerMost, s.vTimer);
      g_ddRiggedFrames += s.rigged > 0.5f ? 1 : 0;
      g_ddLastVz = s.vz;

      if (haveCtl) {
        g_ddCtrlVzMin = std::min(g_ddCtrlVzMin, cvz);
        g_ddCtrlVzMax = std::max(g_ddCtrlVzMax, cvz);
      }

      if (g_ddFlights <= 60 && g_ddAirLines < 200 && (g_ddAirFrames & 1) == 0) {   // stage 28 (item 11): half the lines
        g_ddAirLines++;
        Logger::info(str::format("VR: Warthog air trace: #", g_ddFlights, " ", dt * 1000.0f, " | ", rootZ / VrGameUnitsPerMetre * 100.0f, " ", step, " | ", gap, " ",
          s.fatherZ, " | ", s.vz, " | ", haveCtl ? str::format(cvz, " ", cgrav, " ", cfall) : std::string("no controller"), " | ", s.rigged, " | ", s.vTimer,
          " | ", s.health));
      }
    } else if (g_ddAir) {
      g_ddAir = false;

      if (g_ddFlights <= 60)
        Logger::info(str::format("VR: Warthog air trace: flight #", g_ddFlights, " landed after ", g_ddAirTime, " s (", g_ddAirFrames, " frames): left rising ", g_ddAirVz0,
          " m/s, last fVerticalVelocity ", g_ddLastVz, " m/s; the root ", (rootZ - g_ddRootZ0) / VrGameUnitsPerMetre * 100.0f, " cm from where it left, its largest step ",
          g_ddRootStepMost, " cm a frame; the visual car at most ", g_ddGapMost, " cm off the root; the controller's vz ",
          g_ddCtrlVzMin < 1e8f ? str::format(g_ddCtrlVzMin, " .. ", g_ddCtrlVzMax, " m/s") : std::string("not read"), "; rigged in ", g_ddRiggedFrames,
          " frames; fVerticalTimer at most ", g_ddTimerMost, " s (0.8 = fall damage, 3.5 = destroyed); health ", g_ddAirHealth0, " -> ", s.health));

      g_ddAfterLanding = 0.5f;
      g_ddLandHealth = s.health;
    }

    if (g_ddAfterLanding >= 0.0f) {
      g_ddAfterLanding -= dt;

      if (g_ddAfterLanding < 0.0f && g_ddFlights <= 60)
        Logger::info(str::format("VR: Warthog air trace: flight #", g_ddFlights, " +0.5 s after landing: health ", g_ddLandHealth, " -> ", s.health,
          ", speed ", s.speed, " m/s, collision speed ", s.collision));
    }

    g_ddLastRootZ = rootZ;
    g_ddPrev = s;
    g_ddHavePrev = true;
  }


  void vrWarthogTurretBackConfigure(float metres) {
    g_turretBack = std::clamp(metres, 0.0f, 1.5f);
    Logger::info(str::format("VR: Warthog turret: d3d9.vrWarthogTurretBack ", g_turretBack, " m (stage 19: the gunner's feet on the bed behind the grips)"));
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 29/11 stage 22 (user: 'meu corpo continua bugando e demorando para aparecer'; the fb77 log: after the turret's exit 'its skeleton is
  // away from the player (its head 247 cm across, 287 cm up)' again and again for 40 s, the body hidden; the exit timeline read the
  // skeleton by Get3D, the FIRST-person one, and showed nothing). d3d9.vrWarthogSkeletonReset: out of the seats within 15 m, every frame,
  // the THIRD-person skeleton's chain from Bip01 Head up to its root: each of the mod's inserted parents (H4W*: H4WSeatFrame, H4WSeatBase,
  // H4WSeatHips, H4WSeatWaist, H4WSeatRibs, H4WSeatChest, H4WLookNeck, H4WHeadOnly...) whose local transform is not the rest (identity)
  // put back to it, and the world transforms under the highest one rebuilt from the locals (no NiAVObject::Update, Havok untouched).
  // Logged: what was reset and the head against his place before / after; while the skeleton is still away, the chain every 2 s.
  namespace {
    bool     g_skelResetOn = true;   // d3d9.vrWarthogSkeletonReset
    float    g_skelLogIn = 0.0f;
    uint32_t g_skelResets = 0;

    uintptr_t thirdPersonRoot() {
      uintptr_t who = player();
      uintptr_t state = who ? readField<uintptr_t>(who, 0x64) : 0;
      return state ? readField<uintptr_t>(state, 0x14) : 0;
    }

    std::string nodeName(uintptr_t n) {
      const char* s = readField<const char*>(n, VrGame::ObjectName);
      return s && VrGameMemory::readable(reinterpret_cast<uintptr_t>(s), 4) ? std::string(s) : std::string("?");
    }

    void propagateFrom(uintptr_t top) {
      vrVisitGameObjects(top, 60, [] (uintptr_t object, uint32_t) {
        uintptr_t parent = readField<uintptr_t>(object, VrGame::ObjectParent);

        if (!parent || !VrGameMemory::readable(object + VrGame::ObjectWorldScale, 4) || !VrGameMemory::readable(parent + VrGame::ObjectWorldScale, 4))
          return;

        float pr[9], lr[9], wr[9];

        for (int i = 0; i < 9; i++) {
          pr[i] = readField<float>(parent, VrGame::ObjectWorldRotation + 4 * i);
          lr[i] = readField<float>(object, VrGame::ObjectLocalRotation + 4 * i);
        }

        for (int r = 0; r < 3; r++)
          for (int c = 0; c < 3; c++)
            wr[r * 3 + c] = pr[r * 3] * lr[c] + pr[r * 3 + 1] * lr[3 + c] + pr[r * 3 + 2] * lr[6 + c];

        VrVector3 pt = readField<VrVector3>(parent, VrGame::ObjectWorldTranslation);
        VrVector3 lt = readField<VrVector3>(object, VrGame::ObjectLocalTranslation);
        float ps = readField<float>(parent, VrGame::ObjectWorldScale);
        float ls = readField<float>(object, VrGame::ObjectLocalScale);
        VrVector3 wt = { pt.x + (pr[0] * lt.x + pr[1] * lt.y + pr[2] * lt.z) * ps,
                         pt.y + (pr[3] * lt.x + pr[4] * lt.y + pr[5] * lt.z) * ps,
                         pt.z + (pr[6] * lt.x + pr[7] * lt.y + pr[8] * lt.z) * ps };
        std::memcpy(reinterpret_cast<void*>(object + VrGame::ObjectWorldRotation), wr, sizeof(wr));
        std::memcpy(reinterpret_cast<void*>(object + VrGame::ObjectWorldTranslation), &wt, sizeof(wt));
        *reinterpret_cast<float*>(object + VrGame::ObjectWorldScale) = ps * ls;
      });
    }
  }


  void vrWarthogSkeletonResetConfigure(bool on) {
    g_skelResetOn = on;
    Logger::info(str::format("VR: Warthog skeleton: d3d9.vrWarthogSkeletonReset ", on ? "on" : "off",
      " (out of the seats: the mod's H4W* parents on the third-person head's chain put back at rest)"));
  }


  void vrWarthogSkeletonFrame(float dt) {
    if (!g_skelResetOn || g_seatKind != 0 || !g_nearNow || !g_car || g_absent)
      return;

    uintptr_t me = player();
    uintptr_t root = thirdPersonRoot();
    uintptr_t head = root ? vrFindGameObject(root, "Bip01 Head", 40) : 0;

    if (!me || !head)
      return;

    VrVector3 place = readField<VrVector3>(me, VrGame::RefLocation);
    const float cm = 100.0f / VrGameUnitsPerMetre;
    auto rel = [&] (const VrVector3& p) { VrVector3 d = p - place; return str::format(int(d.x * cm), " ", int(d.y * cm), " ", int(d.z * cm)); };
    VrVector3 headBefore = readField<VrVector3>(head, VrGame::ObjectWorldTranslation);
    uintptr_t chain[48];
    int n = 0;

    for (uintptr_t o = readField<uintptr_t>(head, VrGame::ObjectParent); o && o != root && n < 48; o = readField<uintptr_t>(o, VrGame::ObjectParent))
      chain[n++] = o;

    static const float identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    uintptr_t top = 0;
    std::string fixed;

    // stage 23 (the 6bc6 log, 3105/3143/4372/4416: 'still away ... the chain's moved locals: Bip01 Spine -278 -1 112 cm', 'Bip01 NonAccum
    // 0 0 56': the mod's H4WVisualAlign writes the player's OWN bones' local translations, which no animation writes back): the rest
    // locals of the chain's own bones kept on foot (sane head, no H4W* off rest, not within 2 s of leaving), and after leaving any own
    // bone more than 15 cm off its rest put back to it (its translation; the animation keeps turning it)
    static std::unordered_map<std::string, VrVector3> rest;
    float awayBefore = vrLength(VrVector3 { headBefore.x - place.x, headBefore.y - place.y, 0.0f }) * cm;
    float upBefore = (headBefore.z - place.z) * cm;
    bool saneBefore = awayBefore < 40.0f && upBefore > 120.0f && upBefore < 210.0f;
    // stage 28 (item 5; the 944c log 3598 / 8717 / 8951 / 11736: a VR lean of 41-46 cm or a crouch pulled to 139 cm; rests learnt
    // crouched, NonAccum 68-94): away only beyond 1 m (the mod's own are 169-400 cm), the rest learnt only standing (head over 140 cm,
    // NonAccum over 85 cm), and in the 5 s after leaving only a bone 40 cm off is put back (d3d9.vrWarthogSkeletonStandOnly)
    bool strayBefore = g_standRestOn ? (awayBefore > 100.0f || upBefore < 60.0f || upBefore > 230.0f) : !saneBefore;
    float nonAccumCm = -1.0f;

    for (int i = 0; i < n; i++)
      if (nodeName(chain[i]) == "Bip01 NonAccum")
        nonAccumCm = readField<VrVector3>(chain[i], VrGame::ObjectLocalTranslation).z * cm;

    bool standingBefore = !g_standRestOn || (saneBefore && upBefore > 140.0f && (nonAccumCm < 0.0f || nonAccumCm > 85.0f));
    const bool g_ownRestJust = steadyClock() - g_seatLeftAt < 5.0f;
    bool anyH4W = false;

    for (int i = 0; i < n; i++)
      if (nodeName(chain[i]).rfind("H4W", 0) == 0 && vrLength(readField<VrVector3>(chain[i], VrGame::ObjectLocalTranslation)) >= 0.5f)
        anyH4W = true;

    if (saneBefore && standingBefore && !anyH4W && !g_ownRestJust) {   // stage 26: not within the 5 s either; stage 28: standing
      for (int i = 0; i < n; i++) {
        std::string name = nodeName(chain[i]);

        if (name.rfind("H4W", 0) != 0)
          rest[name] = readField<VrVector3>(chain[i], VrGame::ObjectLocalTranslation);
      }
    }

    for (int i = n - 1; i >= 0; i--) {
      std::string name = nodeName(chain[i]);

      if (name.rfind("H4W", 0) != 0) {
        auto found = rest.find(name);

        // stage 24: OFF (the 1e6d log: its 'rest' was taken from the skeleton as our own body had posed it: the head put at 139 cm,
        // and something rewrote the spine every frame after it, 252 fights)
        // stage 26: back on, only within 5 s of leaving a seat or while the head is away (the seat idles key Bip01 Spine's translation:
        // the 2199 log, the head 235 cm up and 298-385 cm from both seats = not car-anchored)
        if ((g_ownRestJust || strayBefore) && found != rest.end() && VrGameMemory::readable(chain[i] + VrGame::ObjectLocalTranslation, 12)) {
          VrVector3 t = readField<VrVector3>(chain[i], VrGame::ObjectLocalTranslation);
          float limit = (strayBefore || !g_standRestOn ? 0.15f : 0.40f) * VrGameUnitsPerMetre;   // stage 28

          if (vrLength(t - found->second) > limit) {
            std::memcpy(reinterpret_cast<void*>(chain[i] + VrGame::ObjectLocalTranslation), &found->second, sizeof(VrVector3));
            fixed += str::format(fixed.empty() ? "" : ", ", name, " (", int(t.x * cm), " ", int(t.y * cm), " ", int(t.z * cm), " cm -> its rest ",
              int(found->second.x * cm), " ", int(found->second.y * cm), " ", int(found->second.z * cm), ")");

            if (!top)
              top = chain[i];
          }
        }

        continue;
      }

      if (!VrGameMemory::readable(chain[i] + VrGame::ObjectLocalRotation, 48))
        continue;

      VrVector3 t = readField<VrVector3>(chain[i], VrGame::ObjectLocalTranslation);
      float turned = 0.0f;

      for (int k = 0; k < 9; k++)
        turned = std::max(turned, std::fabs(readField<float>(chain[i], VrGame::ObjectLocalRotation + 4 * k) - identity[k]));

      if (vrLength(t) < 0.5f && turned < 0.002f)
        continue;

      VrVector3 zero = { };
      std::memcpy(reinterpret_cast<void*>(chain[i] + VrGame::ObjectLocalTranslation), &zero, sizeof(zero));
      std::memcpy(reinterpret_cast<void*>(chain[i] + VrGame::ObjectLocalRotation), identity, sizeof(identity));
      fixed += str::format(fixed.empty() ? "" : ", ", name, " (", int(t.x * cm), " ", int(t.y * cm), " ", int(t.z * cm), " cm, turned ", turned, ")");

      if (!top)
        top = chain[i];
    }

    if (top)
      propagateFrom(top);

    VrVector3 headAfter = readField<VrVector3>(head, VrGame::ObjectWorldTranslation);
    float away = vrLength(VrVector3 { headAfter.x - place.x, headAfter.y - place.y, 0.0f }) * cm;
    float up = (headAfter.z - place.z) * cm;
    bool stray = (g_standRestOn ? away > 100.0f : away > 60.0f) || up < 60.0f || up > 230.0f;   // stage 28 (item 5)
    g_skelLogIn -= dt;

    if (top) {
      g_skelResets++;

      if (g_skelResets <= 3 || g_skelLogIn <= 0.0f) {
        g_skelLogIn = 2.0f;
        Logger::info(str::format("VR: Warthog skeleton: put back at rest (", g_skelResets, "): ", fixed, "; the head ", rel(headBefore), " -> ", rel(headAfter),
          " cm from his place"));
      }
    } else if (stray && g_skelLogIn <= 0.0f) {
      g_skelLogIn = 2.0f;

      // stage 24: away with no H4W* parent off its rest: the mod's alignment released and the idle stopped (at most 6 times a stay)
      static int releases = 0;
      static float lastAway = -100.0f;
      float nowAway = steadyClock();

      if (nowAway - lastAway > 5.0f)
        releases = 0;

      lastAway = nowAway;

      if (releases < 6) {
        releases++;
        bool ok = vrWarthogReleaseVisual();
        Logger::info(str::format("VR: Warthog skeleton: away after leaving: the mod's alignment released (H4WVisualAlign player car -1 0) and the idle stopped ",
          ok ? "ok" : "FAILED", " (", releases, " of 6)"));
      }
      std::string text;

      for (int i = n - 1; i >= 0; i--) {
        VrVector3 t = readField<VrVector3>(chain[i], VrGame::ObjectLocalTranslation);

        if (vrLength(t) >= 0.5f)
          text += str::format(text.empty() ? "" : ", ", nodeName(chain[i]), " ", int(t.x * cm), " ", int(t.y * cm), " ", int(t.z * cm));
      }

      Logger::info(str::format("VR: Warthog skeleton: still away (the head ", rel(headAfter), " cm from his place) with no H4W* parent off its rest; the root ",
        rel(readField<VrVector3>(root, VrGame::ObjectWorldTranslation)), " cm; the chain's moved locals (cm): ", text.empty() ? std::string("none") : text,
        (g_car && reference3D(g_car) == g_seatRoot && g_seatNode[0] && g_seatNode[1])
          ? str::format(" | the head from WHDriverSeat ", int(vrLength(headAfter - readField<VrVector3>(g_seatNode[0], VrGame::ObjectWorldTranslation)) * cm),
              " cm, from WHGunnerSeat ", int(vrLength(headAfter - readField<VrVector3>(g_seatNode[1], VrGame::ObjectWorldTranslation)) * cm), " cm (stage 25: car-anchored?)")
          : std::string()));
    }
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 30/11 stage 24 (the 1e6d crash, fnvvr_crash 00:07:55: 0xC0000005 at 0x0044DDCA reading 0x8, ecx 0; the caller 0x00780632 is in
  // InventoryMenu::Select (0x00780140, the inventory's click): 'mov ecx, [0x11D9EA8]; call 0x44DDC0' reads the selected entry's form
  // (+8) with NO entry selected (0x11D9EA8 = 0), reached from the menu click (0x0070BB8D, RealTimeMenus.dll+0x1D36 on the stack) right
  // after the Pip-Boy's inventory list was refreshed (the Warthog's exit changes the inventory: the mod's EquipItem / SetWeaponOut).
  // Not the Warthog code (no node of ours on the stack). d3d9.vrInventorySelectGuard: those 11 bytes jump to a few of ours that skip
  // the case (to its end, 0x007807D4, where it goes when the item is not a weapon) when nothing is selected.
  namespace {
    bool g_invGuardDone = false;
  }

  void vrInventorySelectGuardInstall(bool on) {
    if (!on || g_invGuardDone)
      return;

    const uintptr_t at = 0x00780627;
    static const uint8_t expect[11] = { 0x8B, 0x0D, 0xA8, 0x9E, 0x1D, 0x01, 0xE8, 0x8E, 0xD7, 0xCC, 0xFF };

    if (!VrGameMemory::matchesExact(at, expect, sizeof(expect))) {
      Logger::warn("VR: Inventory guard: InventoryMenu::Select's code at 0x780627 is not the expected one (another plugin?): not guarded");
      return;
    }

    auto* t = static_cast<uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));

    if (!t) {
      Logger::warn("VR: Inventory guard: no memory for its code: not guarded");
      return;
    }

    auto rel = [] (const uint8_t* from, uintptr_t to) { return int32_t(to) - int32_t(uintptr_t(from) + 5); };
    size_t k = 0;
    const uint8_t mov[6] = { 0x8B, 0x0D, 0xA8, 0x9E, 0x1D, 0x01 };   // mov ecx, [0x11D9EA8]
    std::memcpy(t + k, mov, 6); k += 6;
    t[k++] = 0x85; t[k++] = 0xC9;                                     // test ecx, ecx
    t[k++] = 0x0F; t[k++] = 0x84;                                     // je 0x007807D4
    { int32_t r = int32_t(0x007807D4) - int32_t(uintptr_t(t + k) + 4); std::memcpy(t + k, &r, 4); k += 4; }
    t[k] = 0xE8;                                                      // call 0x0044DDC0
    { int32_t r = rel(t + k, 0x0044DDC0); std::memcpy(t + k + 1, &r, 4); k += 5; }
    t[k] = 0xE9;                                                      // jmp 0x00780632
    { int32_t r = rel(t + k, 0x00780632); std::memcpy(t + k + 1, &r, 4); k += 5; }

    uint8_t jump[11] = { 0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
    int32_t to = int32_t(uintptr_t(t)) - int32_t(at + 5);
    std::memcpy(jump + 1, &to, 4);

    if (!VrGameMemory::replaceBytes(at, expect, jump, sizeof(jump))) {
      VirtualFree(t, 0, MEM_RELEASE);
      Logger::warn("VR: Inventory guard: could not be written: not guarded");
      return;
    }

    g_invGuardDone = true;
    Logger::info("VR: Inventory guard: InventoryMenu::Select skips its weapon case when no item is selected (0x11D9EA8 = 0; the 1e6d crash) (d3d9.vrInventorySelectGuard)");
  }


  // stage 24: the mod's own visual alignment released for the player (OnFoot.gek's 'H4WVisualAlign who car -1 0'), the idle stopped
  namespace {
    void* g_releaseScript = nullptr;
    bool  g_releaseTried = false;
  }

  bool vrWarthogReleaseVisual() {
    wqEnsure_release();   // stage 28: compiled ahead (wqPrecompileStep)

    double value = 0.0;
    bool ok = g_releaseScript && vrNvseNumber(g_releaseScript, reinterpret_cast<void*>(player()), value);
    idleStopIfWarthog("the alignment released");   // stage 28 (item 5): never a bed's or a chair's idle
    return ok;
  }


  void vrWarthogEyeGimbalConfigure(bool on, float seconds, float rangeCm, float overWheelCm) {
    g_gimbalOn = on;
    g_gimbalSeconds = std::clamp(seconds, 0.05f, 2.0f);
    g_gimbalRangeCm = std::clamp(rangeCm, 0.0f, 50.0f);
    g_overWheelCm = std::clamp(overWheelCm, -50.0f, 60.0f);
    Logger::info(str::format("VR: Warthog eyes: d3d9.vrWarthogEyeGimbal ", on ? "on" : "off", " (", g_gimbalSeconds, " s, within ", g_gimbalRangeCm,
      " cm of the seat's eye point), d3d9.vrWarthogEyeOverWheelCm ", g_overWheelCm));
  }


  void vrWarthogEyeFixedConfigure(bool fixed, bool followPitch) {
    g_eyeFixedOn = fixed;
    g_followPitchOn = followPitch;
    Logger::info(str::format("VR: Warthog eyes: d3d9.vrWarthogEyeFixed ", fixed ? "on" : "off", ", d3d9.vrWarthogEyeFollowPitch ", followPitch ? "on" : "off",
      " (stage 26: the driver's eye a fixed point of the drawn car body)"));
  }

  // ------------------------------------------------------------------------------------------------------------------------------
  // 30/11 stage 28 (fnvvr-aviao/scripts/patch_warthog_stage28.py; fnv-re/veiculos-bugs-revisao.md)
  namespace {
    void wqEnsure_seat() {
    if (!g_seatTried) {
        g_seatTried  = true;
        g_seatScript = vrNvseCompile("ref rWho\nref wqCar\nfloat wqR\nfloat wqT\nfloat wqP\nBegin Function { rWho }\n"
                                     "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
                                     "let wqR := 0\n"
                                     "let wqT := player.AuxVarGetFlt \"_H4WPlayerTurret\"\n"
                                     "let wqP := wqCar.AuxVarGetFlt \"_H4WDriverPhase\"\n"
                                     "if eval (wqP == 1 || wqP == 2) && wqT == 0\nlet wqR := 10 + wqP\nendif\n"
                                     "if eval wqT == 1 || wqT == 2\nlet wqR := 20 + wqT\nendif\n""if eval wqP == 3 && wqT == 0\nlet wqR := 13\nendif\n""if wqT == 3\nlet wqR := 23\nendif\n"
                                     "SetFunctionValue wqR\nEnd\n");

        if (!g_seatScript)
          Logger::warn("VR: Warthog seat: the seat script did NOT compile: no trigger / seat / view fixes");
      }
    }

    void wqEnsure_ownBody() {
    if (!g_ownBodyTried) {
        g_ownBodyTried  = true;
        g_ownBodyScript = vrNvseCompile("ref rWho\nfloat wqOn\nfloat wqB\nfloat wqC\nfloat wqD\nBegin Function { rWho, wqOn, wqB, wqC, wqD }\n"
                                        "player.AuxVarSetFlt \"*_FNVVRWarthogOwnBody\" wqOn\nplayer.AuxVarSetFlt \"*_FNVVRQuickExit\" wqB\nSetFunctionValue wqOn\nEnd\n");

        if (!g_ownBodyScript)
          Logger::warn("VR: Warthog body: the AuxVar script did NOT compile: the mod keeps posing the player's skeleton");
      }
    }

    void wqEnsure_quickExit() {
    if (!g_quickExitTried) {
        g_quickExitTried  = true;
        g_quickExitScript = vrNvseCompile("ref rWho\nref wqCar\nfloat wqKind\nfloat wqB\nfloat wqC\nfloat wqD\n"
                                          "Begin Function { rWho, wqKind, wqB, wqC, wqD }\n"
                                          "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
                                          "if wqKind == 1\nlet H4WControllerQ.iDismount := 0\nlet H4WControllerQ.iDismounting := 2\n"
                                          "wqCar.AuxVarSetFlt \"_H4WDriverPhase\" 4\nelse\nCall (CompileScript \"H4W/TurretRelease.gek\") wqCar\nendif\n"
                                          "player.ForceStopIdle 1\nplayer.PlayGroup Idle 1\nEnablePlayerControls 1 1 1 1 1 1 1\nSetFunctionValue 1\nEnd\n");

        if (!g_quickExitScript)
          Logger::warn("VR: Warthog exit: the quick exit script did NOT compile: the mod's exit animation plays");
      }
    }

    void wqEnsure_key() {
    if (!g_keyTried) {
        g_keyTried  = true;
        g_keyScript = vrNvseCompile("ref rWho\nfloat wqDown\nfloat wqB\nfloat wqC\nfloat wqD\nint wqKey\n"
                                    "Begin Function { rWho, wqDown, wqB, wqC, wqD }\n"
                                    "let wqKey := GetControl 5\n"
                                    "if wqKey < 1 || wqKey > 254\nSetFunctionValue -1\nreturn\nendif\n"
                                    "if wqDown\nHoldKey wqKey\nelse\nReleaseKey wqKey\nendif\n"
                                    "SetFunctionValue wqKey\nEnd\n");

        if (!g_keyScript)
          Logger::warn("VR: Warthog fix: the Activate key script did NOT compile: A does not reach the mod's IsControlPressed");
      }
    }

    void wqEnsure_idleStop() {
    if (!g_idleStopTried) {
        g_idleStopTried = true;
        g_idleStopScript = vrNvseCompile("ref rWho\nBegin Function { rWho }\nplayer.ForceStopIdle 1\nSetFunctionValue 1\nEnd\n");

        if (!g_idleStopScript)
          Logger::warn("VR: Warthog exit: anims: the ForceStopIdle script did NOT compile");
      }
    }

    void wqEnsure_aim() {
    if (!g_aimTried) {
        g_aimTried  = true;
        g_aimScript = vrNvseCompile("ref rWho\nfloat wqOn\nfloat wqX\nfloat wqY\nfloat wqZ\nBegin Function { rWho, wqOn, wqX, wqY, wqZ }\n"
                                    "player.AuxVarSetFlt \"*_FNVVRTurretHands\" wqOn\nplayer.AuxVarSetFlt \"*_FNVVRAimX\" wqX\n"
                                    "player.AuxVarSetFlt \"*_FNVVRAimY\" wqY\nplayer.AuxVarSetFlt \"*_FNVVRAimZ\" wqZ\nSetFunctionValue wqOn\nEnd\n");

        if (!g_aimScript)
          Logger::warn("VR: Warthog hands: the aim script did NOT compile: the gun keeps aiming by the view");
      }
    }

    void wqEnsure_donut() {
    if (!g_donutTried) {
      g_donutTried = true;
      // wqA: degrees added to the heading; wqB: the speed along it (m/s, 0 = none)
      g_donutScript = vrNvseCompile("ref rWho\nref wqCar\nfloat wqA\nfloat wqB\nfloat wqC\nfloat wqD\nfloat wqV\nfloat wqE\n"
                                    "Begin Function { rWho, wqA, wqB, wqC, wqD }\n"
                                    "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
                                    "let wqV := H4WDriveQ.velocityX\n"
                                    "let wqE := (wqCar.GetAngle Z) + wqA\nwqCar.SetAngle Z wqE\n"
                                    "if wqB > 0\nlet H4WDriveQ.headingVelocityX := (cos wqE) * wqB\nlet H4WDriveQ.headingVelocityY := (sin wqE) * wqB\nendif\n"
                                    "SetFunctionValue wqV\nEnd\n");

      if (!g_donutScript) {
        Logger::warn("VR: Warthog donut: the script with the forward motion did NOT compile (H4WDriveQ.headingVelocityX/Y?): turning only");
        g_donutScript = vrNvseCompile("ref rWho\nref wqCar\nfloat wqA\nfloat wqB\nfloat wqC\nfloat wqD\nfloat wqV\nfloat wqE\n"
                                      "Begin Function { rWho, wqA, wqB, wqC, wqD }\n"
                                      "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
                                      "let wqV := H4WDriveQ.velocityX\n"
                                      "let wqE := (wqCar.GetAngle Z) + wqA\nwqCar.SetAngle Z wqE\n"
                                      "SetFunctionValue wqV\nEnd\n");
        if (!g_donutScript)
          Logger::warn("VR: Warthog donut: the turning script did NOT compile: no assisted donut");
      }
    }
    }

    void wqEnsure_air() {
    if (!g_airTried) {
      g_airTried = true;
      // returns the vertical speed when airborne and rising (after the gift), -999 otherwise
      g_airScript = vrNvseCompile("ref rWho\nfloat wqA\nfloat wqB\nfloat wqC\nfloat wqD\n"
                                  "Begin Function { rWho, wqA, wqB, wqC, wqD }\n"
                                  "if eval H4WDriveQ.iFrontOnGround == 0 && H4WDriveQ.iRearOnGround == 0 && H4WDriveQ.fVerticalVelocity > 0\n"
                                  "let H4WDriveQ.fVerticalVelocity := H4WDriveQ.fVerticalVelocity + wqA\n"
                                  "SetFunctionValue H4WDriveQ.fVerticalVelocity\nreturn\nendif\n"
                                  "SetFunctionValue -999\nEnd\n");

      if (!g_airScript)
        Logger::warn("VR: Warthog air: the script did NOT compile (H4WDriveQ.iFrontOnGround / iRearOnGround / fVerticalVelocity?): no air lift");
    }
    }

    void wqEnsure_ram() {
    if (!g_ramTried) {
        g_ramTried = true;
        g_ramScript = vrNvseCompile(RamText);
        g_ramKeepScript = vrNvseCompile(RamKeepText);
        Logger::info(str::format("VR: Warthog ram: scripts compiled: hit ", g_ramScript ? "yes" : "NO", ", speed kept ", g_ramKeepScript ? "yes" : "NO"));
      }
    }

    void wqEnsure_crest() {
    if (!g_crestTried) {
        g_crestTried = true;
        g_crestScript = vrNvseCompile(JumpTextFor(g_fallGravity).c_str());
        Logger::info(str::format("VR: Warthog jump: the script ", g_crestScript ? "compiled" : "did NOT compile (H4WDriveQ.fVerticalTimer / SetActorVelocity?): no jump change"));
      }
    }

    void wqEnsure_dd() {
    if (!g_ddTried) {
      g_ddTried = true;
      g_ddState = vrNvseCompile((std::string(DdStateHead) + DdStateMore + DdStateEnd).c_str());
      g_ddFull = g_ddState != nullptr;

      if (!g_ddState) {
        Logger::warn("VR: Warthog hit: the full state reader did NOT compile (fatherZ / fVerticalTimer / trueVelocity / ebrake / throttle / *_H4WRamDelay?): the core only");
        g_ddState = vrNvseCompile((std::string(DdStateHead) + DdStateEnd).c_str());
      }

      g_ddProbes = vrNvseCompile(ddProbesText().c_str());
      g_ddActors = vrNvseCompile(DdActorsText);
      Logger::info(str::format("VR: Warthog hit: readers compiled: state ", g_ddState ? (g_ddFull ? "full" : "core") : "NO", ", probes ", g_ddProbes ? "yes" : "NO",
        ", actors ", g_ddActors ? "yes" : "NO"));
    }
    }

    void wqEnsure_release() {
    if (!g_releaseTried) {
      g_releaseTried = true;
      g_releaseScript = vrNvseCompile("ref rWho\nref wqCar\nBegin Function { rWho }\n"
                                      "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
                                      "H4WVisualAlign player wqCar -1 0\nSetFunctionValue 1\nEnd\n");

      if (!g_releaseScript)
        Logger::warn("VR: Warthog skeleton: the release script (H4WVisualAlign -1) did NOT compile");
    }
    }

    void wqEnsure_noTurret() {
      if (!g_noTurretTried) {
        g_noTurretTried = true;
        g_noTurretScript = vrNvseCompile("ref rWho\nfloat wqE\nfloat wqB\nfloat wqC\nBegin Function { rWho, wqE, wqB, wqC }\n"
                                         "if wqE\nMessageEx \"The turret is not available with this car model\"\n"
                                         "else\nMessageEx \"A torre nao funciona com este modelo de carro\"\nendif\nEnd\n");
      }
    }

    // item 9 (the 944c log 2858-2860: 34 ms on the first driving frame, the readers + ram + jump compiled together; 2016: 40 ms on the
    // vehicle menu's first opening): one script compiled a frame, from 1 s in game
    struct PreItem { const char* name; void (*make)(); };
    const PreItem g_preItems[] = {
      { "seat", wqEnsure_seat }, { "own body", wqEnsure_ownBody }, { "quick exit", wqEnsure_quickExit }, { "Activate key", wqEnsure_key },
      { "idle stop", wqEnsure_idleStop }, { "release", wqEnsure_release }, { "turret aim", wqEnsure_aim }, { "donut", wqEnsure_donut },
      { "air", wqEnsure_air }, { "ram", wqEnsure_ram }, { "jump", wqEnsure_crest }, { "drive readers", wqEnsure_dd }, { "turret message", wqEnsure_noTurret }, { "turret flag", wqEnsure_noTurretFlag }, { "unstick", wqEnsure_unstick },
    };
    float g_preIn = 1.0f;
    size_t g_preNext = 0;
    bool  g_preMenuDone = false, g_preSaid = false;
    double g_preMs = 0.0, g_preMost = 0.0;
    uint32_t g_preCount = 0;

    void wqPrecompileStep(float dt) {
      if (!g_precompileOn || g_preSaid)
        return;

      if (g_preIn > 0.0f) {
        g_preIn -= dt;
        return;
      }

      auto from = std::chrono::steady_clock::now();
      const char* what = nullptr;

      if (!g_preMenuDone) {
        g_preMenuDone = !vrVehicleMenuPrecompileStep();
        what = g_preMenuDone ? nullptr : "vehicle menu";
      }

      if (!what && g_preMenuDone) {
        if (g_absent || !g_car || g_preNext >= sizeof(g_preItems) / sizeof(g_preItems[0])) {
          g_preSaid = true;
          Logger::info(str::format("VR: Warthog precompile: done: ", g_preCount, " steps, ", g_preMs, " ms in all, ", g_preMost, " ms the longest frame",
            g_absent || !g_car ? " (no Warthog: only the vehicle menu's)" : "", " (d3d9.vrWarthogPrecompile)"));
          return;
        }

        what = g_preItems[g_preNext].name;
        g_preItems[g_preNext++].make();
      }

      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
      g_preMs += ms;
      g_preMost = std::max(g_preMost, ms);
      g_preCount++;

      if (what && ms > 4.0)
        Logger::info(str::format("VR: Warthog precompile: ", what, " ", ms, " ms (ahead of its first use)"));
    }

    // item 2: at the main loop's turn (the next frame's start, before the mod's quest scripts): where SpringFR is in the world
    void glideLeakJob() {
      g_leakQueued = false;

      if (!vrNvseOnMainLoopNow()) {   // run at once (no main loop hook): it would undo the glide before the eyes
        if (g_leakNoLoop++ == 0)
          Logger::info("VR: Warthog glide leak: the main loop's hook is not there: not checked, not restored");

        return;
      }

      uintptr_t root = g_car ? reference3D(g_car) : 0;

      if (!root || root != g_leakRoot || root != g_seatRoot || !g_springNode || !g_baseNode || !descendsFrom(g_springNode, root)
       || !descendsFrom(g_baseNode, root))
        return;

      float now = readField<VrVector3>(g_springNode, VrGame::ObjectWorldTranslation).z;
      float off = std::fabs(g_leakGlided - g_leakRaw);
      g_leakFrames++;

      if (off > 1.0f) {
        if (std::fabs(now - g_leakGlided) < 0.25f)
          g_leakOnGlided++;
        else if (std::fabs(now - g_leakRaw) < 0.25f)
          g_leakOnRaw++;
        else
          g_leakOther++;

        g_leakSum += off;
        g_leakMost = std::max(g_leakMost, off);
      }

      if (g_glideRestoreOn) {
        propagateFrom(g_baseNode);
        g_leakRestores++;
      }

      static auto said = std::chrono::steady_clock::now();
      auto t = std::chrono::steady_clock::now();

      if (std::chrono::duration<float>(t - said).count() >= 5.0f) {
        said = t;
        uint32_t told = g_leakOnGlided + g_leakOnRaw + g_leakOther;
        const float cm = 100.0f / VrGameUnitsPerMetre;
        Logger::info(str::format("VR: Warthog glide leak: over ", g_leakFrames, " frames, of the ", told, " with the glide 1+ unit off the game's: SpringFR at the next",
          " frame's start ON THE GLIDED place ", g_leakOnGlided, ", on the game's ", g_leakOnRaw, ", elsewhere ", g_leakOther, " (the glide off the game's ",
          told ? g_leakSum / told * cm : 0.0f, " cm on average, ", g_leakMost * cm, " cm most)", g_leakOnGlided * 2 > told && told > 10 ? ": LEAK PROVED" : "",
          "; d3d9.vrWarthogGlideRestore ", g_glideRestoreOn ? "on" : "off", " (", g_leakRestores, " restores)"));
        g_leakFrames = g_leakOnGlided = g_leakOnRaw = g_leakOther = g_leakRestores = 0;
        g_leakSum = g_leakMost = 0.0f;
      }
    }
  }


  // item 4: a load or the main menu: nothing of the seat kept (called every frame there, said once)
  // 05/12 night (perf-0512, d3d9.vrWarthogPrecompileMenu): the precompile's steps on the main menu's frames (compile only)
  static bool   g_preMenuOn = true;
  static bool   g_preMenuSaid = false;
  static double g_preMenuMs = 0.0;
  static uint32_t g_preMenuCount = 0;

  // 1 = in the game's plugin list, 0 = not, -1 = the list not read yet (the game's data handler: mods count +0x218, list +0x21C, name +0x20)
  static int32_t warthogPluginLoaded() {
    constexpr uintptr_t ModCount = 0x218, Mods = 0x21C, ModName = 0x20;
    uintptr_t data = VrGameMemory::readable(VrGame::DataHandler, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::DataHandler) : 0;

    if (!data || !VrGameMemory::readable(data + ModCount, 4 + 0xFF * 4))
      return -1;

    uint32_t count = std::min<uint32_t>(*reinterpret_cast<const uint32_t*>(data + ModCount), 0xFF);

    for (uint32_t i = 0; i < count; i++) {
      uintptr_t mod = *reinterpret_cast<const uintptr_t*>(data + Mods + 4 * i);

      if (mod && VrGameMemory::readable(mod + ModName, 0x104)) {
        const char* name = reinterpret_cast<const char*>(mod + ModName);

        if (strnlen(name, 0x104) < 0x104 && !_stricmp(name, "Halo4Warthog.esp"))
          return 1;
      }
    }

    return count ? 0 : -1;
  }

  void vrWarthogPrecompileMenuConfigure(bool on) {
    g_preMenuOn = on;
  }

  void vrWarthogPrecompileMenuFrame() {
    if (!g_preMenuOn || !g_precompileOn || g_preSaid || g_preMenuSaid || !vrNvseAvailable())
      return;

    auto from = std::chrono::steady_clock::now();
    bool did = false;

    if (!g_preMenuDone) {
      g_preMenuDone = !vrVehicleMenuPrecompileStep();
      did = !g_preMenuDone;
    }

    if (!did && g_preMenuDone) {
      int32_t loaded = warthogPluginLoaded();

      if (loaded < 0)
        return;

      if (loaded == 0 || g_preNext >= sizeof(g_preItems) / sizeof(g_preItems[0])) {
        g_preMenuSaid = true;
        Logger::info(str::format("VR: Main menu warm-up: the Warthog / vehicle menu scripts compiled out of play: ", g_preMenuCount, " steps, ",
          g_preMenuMs, " ms (", loaded == 0 ? "Halo4Warthog.esp not loaded: the vehicle menu's only" : "all", "; d3d9.vrWarthogPrecompileMenu)"));
        return;
      }

      g_preItems[g_preNext++].make();
    }

    g_preMenuMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
    g_preMenuCount++;
  }


  void vrWarthogLoading() {
    if (!g_loadResetOn)
      return;

    bool first = !g_loadingNow;
    g_loadingNow = true;
    bool wasSeated = g_seatKind != 0;
    g_seatKind = g_seatPhase = 0;
    g_seatKindWas = -1;
    clearNodes("a load / the main menu");
    g_ownBodySet = -1;
    g_ownBodyResendIn = 0.0f;
    g_glideHave = false;
    g_third = false;
    g_quickExitDone = 0;
    g_eyeFixedHave = false;
    g_steadyHave = false;
    g_fixedHave = false;
    g_idleClearFor = 0.0f;
    g_exitClock = -1.0f;
    VrGameCameraPose none;
    vrWarthogEyeSmoothFrame(none, -1.0f);
    vrCarModelLoading();

    if (first)
      Logger::info(str::format("VR: Warthog: a load / the main menu: the seat state cleared (was seated ", wasSeated ? "yes" : "no",
        "; SetFirstPerson no longer refused, nodes, own-body flag, glide, view, smoothing; d3d9.vrWarthogLoadReset)"));
  }


  // item 13: the co-op body sent from our pelvis while in a Warthog seat (the turret stands: the mod's seat frames hold the root away)
  bool vrWarthogNetSeated() {
    return g_netTurretOn && g_seatKind != 0;
  }


  void vrWarthogStage28Configure(bool nodeGuard, bool leakProof, bool glideRestore, bool ownResend, bool loadReset, bool standRest, bool ramPeers,
                                 bool viewReset, bool precompile, bool noTurretModel, bool netTurret, bool gateVehicles, float diagEvery) {
    g_nodeGuardOn = nodeGuard;
    g_leakProofOn = leakProof;
    g_glideRestoreOn = glideRestore;
    g_ownResendOn = ownResend;
    g_loadResetOn = loadReset;
    g_standRestOn = standRest;
    g_ramPeersOn = ramPeers;
    g_viewResetOn = viewReset;
    g_precompileOn = precompile;
    g_noTurretModelOn = noTurretModel;
    g_netTurretOn = netTurret;
    g_gateVehiclesOn = gateVehicles;
    Every = std::clamp(diagEvery, 0.1f, 5.0f);
    Logger::info(str::format("VR: Warthog stage 28: NodeGuard ", nodeGuard, ", GlideLeakProof ", leakProof, ", GlideRestore ", glideRestore, ", OwnBodyResend ",
      ownResend, ", LoadReset ", loadReset, ", SkeletonStandOnly ", standRest, ", RamSkipPeers ", ramPeers, ", SeatViewReset ", viewReset, ", Precompile ",
      precompile, ", NoTurretWithModel ", noTurretModel, ", NetTurretBody ", netTurret, ", GateOtherVehicles ", gateVehicles, ", DiagEvery ", Every, " s"));
  }

  // ------------------------------------------------------------------------------------------------------------------------------
  // 30/11 stage 29 (fnvvr-aviao/scripts/patch_warthog_stage29.py; the ec31 log 3556-3693: the turret refused only after the mod had
  // started its boarding, gunner_enter.kf playing and the legs bent): both of the mod's ways to the turret (the A press, Controller's
  // GetHeadingAngle >= 120, and the G menu, MenuChoice.gek) go through TurretBoard.gek, edited to refuse at its top while
  // *_FNVVRNoTurret > 0 (backup fnv-re/backup-warthog-stage29-3011): set here every 1 s near the car while a car model is worn
  // (a temporary AuxVar: gone after a load) (d3d9.vrWarthogNoTurretWithModel)
  namespace {
    void* g_ntFlagScript = nullptr;
    bool  g_ntFlagTried = false;
    float g_ntIn = 0.0f;
    int   g_ntSet = -1;
    double g_ntHits = 0.0;

    void wqEnsure_noTurretFlag() {
      if (!g_ntFlagTried) {
        g_ntFlagTried = true;
        g_ntFlagScript = vrNvseCompile("ref rWho\nfloat wqOn\nfloat wqB\nfloat wqC\nfloat wqD\nBegin Function { rWho, wqOn, wqB, wqC, wqD }\n"
                                       "player.AuxVarSetFlt \"*_FNVVRNoTurret\" wqOn\n"
                                       "SetFunctionValue (player.AuxVarGetFlt \"*_FNVVRNoTurretHits\")\nEnd\n");

        if (!g_ntFlagScript)
          Logger::warn("VR: Warthog seat: the turret flag script did NOT compile: the turret refused only after its boarding started");
      }
    }

    void noTurretTick(float dt, bool isNear) {
      int want = g_noTurretModelOn && isNear && vrCarModelActive() ? (vrOptionsMenuEnglish() ? 2 : 1) : 0;
      g_ntIn -= dt;

      if (want == g_ntSet && (want == 0 || g_ntIn > 0.0f))
        return;

      g_ntIn = 1.0f;
      wqEnsure_noTurretFlag();
      double hits = 0.0;

      if (!g_ntFlagScript || !vrNvseNumberRefNumbers(g_ntFlagScript, reinterpret_cast<void*>(player()), float(want), 0.0f, 0.0f, 0.0f, hits))
        return;

      if (want != g_ntSet)
        Logger::info(str::format("VR: Warthog seat: *_FNVVRNoTurret ", want, want ? ": the turret's boarding refused by the mod's TurretBoard.gek (a car model worn)"
          : ": the turret free again", " (stage 29)"));

      if (hits > g_ntHits)
        Logger::info(str::format("VR: Warthog seat: turret boarding blocked before it started (TurretBoard.gek refused it; ", int(hits), " so far; no gunner_enter played)"));

      g_ntSet = want;
      g_ntHits = hits;
    }
  }


  void vrWarthogSkipExitClipConfigure(bool on) {
    g_skipExitClipOn = on;
    g_ownBodySet = -1;   // sent again with the new value
    Logger::info(str::format("VR: Warthog exit: d3d9.vrWarthogSkipExitClip ", on ? "on" : "off",
      " (stage 29: with our quick exit the mod's driver_exit / gunner_exit clips are not started: *_FNVVRQuickExit)"));
  }

  // ------------------------------------------------------------------------------------------------------------------------------
  // 30/11 stage 30 (fnvvr-aviao/scripts/patch_warthog_stage30.py; the naoanda log 5920-6340: after the driver's quick exit the player
  // 2.79 m from the car could turn but not walk, the stick forward and his place unchanged; the mod's state 'dismounting 3' (its normal
  // end: Controller.gek's dismount block ran, EnablePlayerControls there and in DriverRelease.gek). What held him is not proved by that
  // log (no controls byte in it): now logged ('controls off 0x' in the exit timeline), and a safety net, only within 30 s of leaving a
  // Warthog seat (or a turret refusal), near it, in no other vehicle (d3d9.vrWarthogUnstick):
  //  - the movement controls (PlayerCharacter +0x680 bit 0) still off for 1 s: the mod's own end done again (EnablePlayerControls,
  //    ToggleNoMovementCombat 0, H4WControllerQ's iMount / iMounting / iMountCounter / iDismount / iDismounting 0) when the mod has
  //    nobody seated (H4WDriveQ.iActivated 0, _H4WDriverPhase 0, _H4WPlayerTurret 0)
  //  - the left stick pushed (over 60 %) with the controls on and the player not moved 5 cm in 1.5 s: gravity 1 if 0, collision on,
  //    the fall reset, lifted 30 units (stuck in the ground or the car)
  namespace {
    bool  g_unstickOn = true;
    void* g_unstickScript = nullptr;
    bool  g_unstickTried = false, g_unstickFull = false;
    float g_ctlOffFor = 0.0f, g_stillFor = 0.0f;
    VrVector3 g_stillAt = { };
    uint32_t g_unstickRuns = 0;

    void wqEnsure_unstick() {
      if (g_unstickTried)
        return;

      g_unstickTried = true;
      const char* head = "ref rWho\nref wqCar\nfloat wqMode\nfloat wqB\nfloat wqC\nfloat wqD\nfloat wqG\nBegin Function { rWho, wqMode, wqB, wqC, wqD }\n"
                         "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
                         "if eval H4WDriveQ.iActivated || (wqCar.AuxVarGetFlt \"_H4WDriverPhase\") || (player.AuxVarGetFlt \"_H4WPlayerTurret\")\nSetFunctionValue -1\nreturn\nendif\n"
                         "let wqG := player.GetActorGravityMult\n"
                         "if wqMode == 1\nEnablePlayerControls 1 1 1 1 1 1 1\nToggleNoMovementCombat 0\n";
      const char* vars = "let H4WControllerQ.iMount := 0\nlet H4WControllerQ.iMounting := 0\nlet H4WControllerQ.iMountCounter := 0\n"
                         "let H4WControllerQ.iDismount := 0\nlet H4WControllerQ.iDismounting := 0\n";
      const char* tail = "endif\n"
                         "if wqMode == 2\nif wqG <= 0\nplayer.SetActorGravityMult 1\nendif\nplayer.ToggleObjectCollision 1\nplayer.ResetFallTime\n"
                         "player.SetPos Z ((player.GetPos Z) + 30)\nendif\n"
                         "SetFunctionValue wqG\nEnd\n";
      g_unstickScript = vrNvseCompile((std::string(head) + vars + tail).c_str());
      g_unstickFull = g_unstickScript != nullptr;

      if (!g_unstickScript)
        g_unstickScript = vrNvseCompile((std::string(head) + tail).c_str());

      Logger::info(str::format("VR: Warthog unstick: the script ", g_unstickScript ? (g_unstickFull ? "compiled" : "compiled without the mod's mount variables")
        : "did NOT compile: no safety net"));
    }

    void unstickRun(int mode, const std::string& why) {
      wqEnsure_unstick();
      double gravity = -2.0;
      bool ok = g_unstickScript && vrNvseNumberRefNumbers(g_unstickScript, reinterpret_cast<void*>(player()), float(mode), 0.0f, 0.0f, 0.0f, gravity);
      g_unstickRuns++;
      Logger::info(str::format("VR: Warthog unstick #", g_unstickRuns, ": ", why, ": ", !ok ? "the script FAILED"
        : gravity == -1.0 ? "not done (the mod has the player seated / boarding)"
        : mode == 1 ? "the mod's own end done again (EnablePlayerControls, ToggleNoMovementCombat 0, its mount / dismount state cleared)"
                    : "gravity / collision back, the fall reset, lifted 30 units",
        "; his gravity was ", gravity, " (d3d9.vrWarthogUnstick)"));
    }

    void unstickTick(float dt, bool isNear) {
      uintptr_t me = player();

      if (!g_unstickOn || !me || g_seatKind != 0 || !isNear || steadyClock() - g_seatLeftAt > 30.0f
       || vrAircraftPiloting() || vrTitanModeActive() || vrCreatureRiding() || g_unstickRuns >= 12) {
        g_ctlOffFor = g_stillFor = 0.0f;
        return;
      }

      uint8_t controls = readField<uint8_t>(me, VrGame::PlayerDisabledControls);
      VrVector3 at = readField<VrVector3>(me, VrGame::RefLocation);

      if (controls & 1) {
        g_ctlOffFor += dt;
        g_stillFor = 0.0f;

        if (g_ctlOffFor > 1.0f) {
          unstickRun(1, str::format("the movement controls still off (0x", std::hex, int(controls), std::dec, ") ", g_ctlOffFor, " s, ",
            steadyClock() - g_seatLeftAt, " s after the seat"));
          g_ctlOffFor = -3.0f;   // again after 4 s if still off
        }

        return;
      }

      g_ctlOffFor = 0.0f;
      VrPadState pad;
      float stick = vrGamepadReportedState(pad) ? std::hypot(float(pad.thumbLeftX), float(pad.thumbLeftY)) / 32767.0f : 0.0f;

      if (stick < 0.6f) {
        g_stillFor = 0.0f;
        g_stillAt = at;
        return;
      }

      if (g_stillFor <= 0.0f)
        g_stillAt = at;

      g_stillFor += dt;

      if (vrLength(at - g_stillAt) > 5.0f * VrGameUnitsPerMetre / 100.0f) {
        g_stillFor = 0.0f;
        return;
      }

      if (g_stillFor > 1.5f) {
        unstickRun(2, str::format("the stick pushed ", int(stick * 100.0f), " % for ", g_stillFor, " s with the controls on and the player not moved (",
          steadyClock() - g_seatLeftAt, " s after the seat)"));
        g_stillFor = -3.0f;
      }
    }
  }


  void vrWarthogUnstickConfigure(bool on) {
    g_unstickOn = on;
    Logger::info(str::format("VR: Warthog unstick: d3d9.vrWarthogUnstick ", on ? "on" : "off",
      " (stage 30: within 30 s of leaving a seat: the controls given back / the player freed if held)"));
  }

}
