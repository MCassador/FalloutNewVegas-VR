#pragma once

#include <cstdint>

#include "vr_game_space.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 29/11 (user: the Halo Warthog, Nexus 100402, "like our planes and helicopters"): DIAGNOSTIC ONLY, nothing changed
   *
   * With Halo4Warthog.esp loaded and the player within 15 m of its Warthog (H4WWarthogRef, the plugin's 0x801) or in it, about
   * 4 times a second: the mod's seat state, what its scripts read from the controls (IsXBox, the sticks and triggers, the
   * IsButtonPressed masks and IsControlPressed codes it uses), the gamepad state we hand the game, the car / player / head /
   * game camera headings, first or third person and the four camera settings it drives, the eye's distance to its seat nodes,
   * H4WCameraRay (its turret's aim), and what our A did (pressed, kept from the game by the magazine eject, our activate target).
   * Small NVSE functions compiled once (vr_nvse); the plugin or the bridge missing: one line, then nothing. d3d9.vrWarthogDiag.
   * Log tags: "VR: Warthog:" (state, A presses, 15 m, seat changes) and "VR: Warthog input:".
   */
  struct VrWarthogDiagInput {
    bool      headKnown   = false;
    VrVector3 head        = { };   // the head in the game's world (units)
    VrVector3 headFwd     = { };
    VrVector3 eye         = { };   // the last eye drawn
    VrVector3 camForward  = { };   // the game's own camera
    bool      aRaw        = false; // A as the player pressed it
    bool      aToGame     = false; // A (Activate) after everything of ours that takes it
    bool      ejectTookA  = false; // our magazine eject kept this A from the game
    uintptr_t activateRef = 0;     // what our A would activate (the game's activate target), 0 none
    VrVector3 gameCamera  = { };   // stage 20: the game's own camera (its place)
  };

  void vrWarthogDiagConfigure(bool enabled);

  /**
   * \brief 29/11 stage 2 (proved by the b7e0 log: the mod's scripts saw none of our controllers): within 15 m of the Warthog or in it,
   *        d3d9.vrWarthogPadToScripts writes the gamepad state we hand the game into JIP LN's own copy (its IsButtonPressed,
   *        GetLeftStickX, GetRightTrigger... read that copy, taken from the real XInput inside its hook before our state is written),
   *        and d3d9.vrWarthogActivateKey holds the Activate control's keyboard key (xNVSE HoldKey, at most 0.3 s) while an A that
   *        reaches the game is held (xNVSE's IsControlPressed, on which the mod boards and gets out, reads only keyboard / mouse).
   *        Log tag "VR: Warthog fix:". Both off outside the game (vrWarthogNotInGame) and away from the Warthog.
   */
  void vrWarthogInputConfigure(bool padToScripts, bool activateKey);
  void vrWarthogNotInGame();

  /**
   * \brief 29/11 stage 3 (the 806d log): seated in the Warthog (the mod's driver phase 2 or turret 2, polled 10 times a second)
   *
   * d3d9.vrWarthogTriggers: the right / left triggers as pressed become the pad's RT / LT (the mod's accelerator / brake; in the turret
   * also RB, its fire) and our own trigger uses (fire, magazine) are taken from the actions meanwhile (vrWarthogNoteButtons, called
   * where the renderer reads the raw triggers). d3d9.vrWarthogSeatEyes: the eyes' base on WHDriverSeat / WHGunnerSeat plus
   * d3d9.vrWarthogEyeAboveSeat(Gunner) metres, turned with the car (level), the head's offset taken out as on the creature ride; the body
   * seated there. d3d9.vrWarthogThirdPerson: the left stick's click switches to a view behind the car (and back), the body still seated.
   * Logs "VR: Warthog seat:", "VR: Warthog triggers:", "VR: Warthog view:", "VR: Warthog eyes:".
   */
  void vrWarthogSeatConfigure(bool triggers, bool seatEyes, bool thirdPerson, float eyeAboveDriver, float eyeAboveGunner);
  void vrWarthogNoteButtons(bool rawRight, bool rawLeft, bool rawSneak, bool& takeTriggers, bool& takeSneak);
  bool vrWarthogSeat(VrGameCameraPose& eye, bool& third);

  /**
   * \brief 29/11 stage 4 (the ad48 test): d3d9.vrWarthogOwnBody (the mod's RenderSeat.gek skips the player's H4WVisualAlign while
   *        *_FNVVRWarthogOwnBody is 1: we seat the body alone), d3d9.vrWarthogThirdBody (third person: the first-person arms culled,
   *        the body's head shown, as the helicopters' chase view), d3d9.vrWarthogTurretAxisEye + vrWarthogTurretEyeAbove (the gunner's
   *        eyes on the turret's yaw axis, WHTMount). Logs "VR: Warthog body:".
   */
  void vrWarthogBodyConfigure(bool ownBody, bool thirdBody, bool turretAxisEye, float turretEyeAbove);
  bool vrWarthogThirdBody();
  /// The turret's yaw in the world (degrees, the game's heading), -999 out of it
  float vrWarthogTurretYaw();

  /**
   * \brief 29/11 stage 5 (the 17c6 test): the wheel and the gun by hand, standing at the gun, one body. See
   *        fnvvr-aviao/scripts/patch_warthog_hands.py. Logs "VR: Warthog hands:", "VR: Warthog body:", "VR: Warthog body diag:".
   */
  struct VrWarthogHandsInput {
    bool      live = false;
    bool      tracked[2] = { false, false };
    bool      grip[2] = { false, false };
    VrVector3 hand[2] = { };
    VrVector3 aim[2] = { };
    VrVector2 stick = { };   // stage 8: the right stick (before our turn takes it)
  };

  void vrWarthogHandsConfigure(bool wheelHands, float wheelDegrees, bool turretHands, bool turretStand, bool oneBody);
  void vrWarthogHands(const VrWarthogHandsInput& in, float dt, bool& takeGrips, bool& takeTurn);
  bool vrWarthogHandPin(uint32_t hand, VrVector3& at);
  /// Standing at the gun: the floor's height (game units)
  bool vrWarthogStanding(float& floorZ);
  /// Each frame in game: the game's own third-person draw of the player culled while seated; the near-eyes diagnostic
  void vrWarthogOneBodyFrame(bool seated, const VrVector3& eye, float dt);

  /// 29/11 stage 6: d3d9.vrWarthogKeepModView (seated, our keepFirstPerson leaves the game in the mod's view: no fight, no flicker),
  /// d3d9.vrWarthogTurretDrag (the gun dragged by the hands round the kept eyes). Log "VR: Warthog turret:".
  void vrWarthogViewConfigure(bool keepModView, bool turretDrag);

  /// 29/11 stage 7: d3d9.vrWarthogBlockThirdPerson (SetFirstPerson(0) refused while the Warthog seat is ours: the game stays in first
  /// person, as in the Vertibird), d3d9.vrWarthogSeatFit (the driver's eyes fitted so the seated pelvis lands on WHDriverSeat)
  void vrWarthogViewGuardInstall(bool on);
  /// 02/12: the SetFirstPerson hook installed once for whoever asks (the Warthog, vr_drivables.cpp); the game put back in first person
  /// now (the original function, past our refusal); false = not reachable
  void vrSetFirstPersonGuardEnsure(const char* who);
  bool vrSetFirstPersonNow();

  /// 29/11 stage 8: d3d9.vrWarthogSeatSteady (the seat's bob and the car's height smoothed under the eyes), d3d9.vrWarthogThirdHandsAtSeat
  /// (in our third-person view the controllers placed about the seat, not the chase camera)
  void vrWarthogSteadyConfigure(bool steady, bool thirdHandsAtSeat);

  /// 29/11 stage 10: the turret's sight (d3d9.vrWarthogTurretSight, ...SightDistance): where to draw the dot (game units) and its radius
  void vrWarthogSightConfigure(bool on, float distance);
  bool vrWarthogSight(VrVector3& at, float& radius);
  /// 08/12 (marks1649-0812): the turret's sight is on and the player at the turret (flags only; no game memory read)
  bool vrWarthogTurretSightOn();
  /// 29/11 stage 10: 'VR: Warthog frames:' bursts while driving (called once a frame from the tick)
  void vrWarthogFrameBurst(float dt, const VrVector3& eye);

  /// 29/11 stage 13: the Warthog seat ours now or less than 2 s ago (no boarding ride, no walking settle); d3d9.vrWarthogQuickExit
  bool vrWarthogSeatActive();
  /// 03/12 (vr_ride_comfort.cpp, the horizon lock): the full frame of the vehicle whose seat vrWarthogSeat gives (own car, New Vegas
  /// Drivables ride, the Warthog's driver seat): forward with pitch, up with roll; whether it flies; the old Drivables tilt keys' wish
  bool vrRideVehicleFrame(VrVector3& forward, VrVector3& up, bool& air, int& legacyLevel);
  /// 29/11 stage 21: seated now; left less than 2 s ago; d3d9.vrWarthogTurretGrabCm
  bool vrWarthogSeated();
  bool vrWarthogJustLeft();
  /// 06/12: d3d9.vrWarthogGripBySide (the turret: each hand its own handle)
  void vrWarthogGripBySideConfigure(bool on);
  void vrWarthogTurretGrabConfigure(float cm);
  /// 29/11 stage 22: d3d9.vrWarthogSkeletonReset; once a frame in the tick
  void vrWarthogSkeletonResetConfigure(bool on);
  void vrWarthogExitIdleClearConfigure(bool on);   // stage 27
  // stage 28 (fnv-re/veiculos-bugs-revisao.md): a load / the main menu clears the seat (item 4); the co-op body in a seat (item 13)
  void vrWarthogLoading();
  void vrWarthogSkipExitClipConfigure(bool on);   // stage 29
  void vrWarthogUnstickConfigure(bool on);        // stage 30
  bool vrWarthogNetSeated();
  void vrWarthogStage28Configure(bool nodeGuard, bool leakProof, bool glideRestore, bool ownResend, bool loadReset, bool standRest, bool ramPeers,
                                 bool viewReset, bool precompile, bool noTurretModel, bool netTurret, bool gateVehicles, float diagEvery);
  void vrWarthogSkeletonFrame(float dt);
  /// 30/11 stage 24: the mod's alignment of the player released (H4WVisualAlign -1) and his idle stopped
  bool vrWarthogReleaseVisual();
  /// 30/11 stage 25: the driver's eye gimbal (d3d9.vrWarthogEyeGimbal, ...Seconds, ...RangeCm, d3d9.vrWarthogEyeOverWheelCm)
  void vrWarthogEyeGimbalConfigure(bool on, float seconds, float rangeCm, float overWheelCm);
  /// 30/11 stage 26: d3d9.vrWarthogEyeFixed, d3d9.vrWarthogEyeFollowPitch
  void vrWarthogEyeFixedConfigure(bool fixed, bool followPitch);
  /// 30/11: d3d9.vrWarthogEyeSmooth / EyeSmoothSeconds: first person, the view's orientation from the car smoothed (the place locked to the
  /// drawn car), the drawn car's height glided softer (the factor); the frame call takes the renderer's seat pose and its step (<= 0 resets)
  void vrWarthogEyeSmoothConfigure(bool on, float seconds);
  void vrWarthogEyeSmoothFrame(VrGameCameraPose& seat, float dt);
  /// 04/12 f: the vehicle's heading minus the view's this frame (radians; the first-person turn smoothing / steps), for the body's seat
  float vrWarthogEyeYawOffset();
  float vrWarthogEyeGlideFactor();
  /// 30/11: d3d9.vrWarthogEyeYawSteady (+EyeYawRateSeconds, EyeYawAccel) and d3d9.vrWarthogTurnVignette (+Strength, From)
  void vrWarthogTurnComfortConfigure(bool yawSteady, float rateSeconds, float accel, bool vignette, float strength, float from);
  /// 30/11 stage 24: d3d9.vrInventorySelectGuard (InventoryMenu::Select with no item selected)
  void vrInventorySelectGuardInstall(bool on);

  /// 29/11 stage 14: d3d9.vrWarthogBodyGlide: the visible car's suspension height glided and its sway zeroed (once a frame, in the tick)
  void vrWarthogBodyGlideConfigure(bool on, float seconds);
  /// 29/11 stage 16: called by the renderer once a frame in game BEFORE the seat is read for the eyes: the drawn car's world height glided
  void vrWarthogBodyGlideFrame(float dt);
  float vrWarthogGlideRaw();
  bool vrWarthogGlideActive();
  /// 29/11 stage 16: within 15 m of the Warthog (vr_body: no knock-down get-up primed for a skeleton the mod's seat frames moved)
  bool vrWarthogNear();
  /// 29/11 stage 17: d3d9.vrWarthogGlideMaxSpeed; d3d9.vrWarthogGripBoost / BHandbrake / Donut / DonutRate / DonutMaxSpeed
  void vrWarthogGlideMaxSpeedConfigure(float metresPerSecond);
  /// 30/11: d3d9.vrWarthogGlideAirFollow (a jump / fall followed at the car's own speed); d3d9.vrWarthogFrameBursts (off: no per-frame lines)
  void vrWarthogGlideAirConfigure(bool on);
  void vrWarthogFrameBurstsConfigure(bool on);
  void vrWarthogDriveConfigure(bool gripBoost, bool bHandbrake, bool donut, float rate, float maxSpeed);
  /// 29/11 stage 18: d3d9.vrWarthogDonutSpeed (m/s along the heading while the donut spins)
  void vrWarthogDonutSpeedConfigure(float metresPerSecond);
  /// 30/11: d3d9.vrWarthogDonutStart / DriftRate / TurnVignetteDonut
  void vrWarthogDonutTuneConfigure(float start, float driftRate, float vignette);
  /// 29/11 stage 19: d3d9.vrWarthogAirLift / AirGravity (the rise off a crest under a lighter gravity), once a frame driving
  void vrWarthogAirConfigure(bool on, float gravity);
  void vrWarthogAirFrame(float dt);
  /// 30/11 stage A0: d3d9.vrWarthogDriveDiag ('Warthog hit:' / 'Warthog air trace:', reads only), once a frame driving
  void vrWarthogDriveDiagConfigure(bool on);
  void vrWarthogDriveDiagFrame(float dt);
  /// 30/11 stage A1: d3d9.vrWarthogRam (+Force, Damage, Throw, Keep): the actors in the car's way pushed, damaged, thrown; its speed kept
  void vrWarthogRamConfigure(bool on, float forcePerMs, float damage, float throwShare, float keep);
  /// 30/11 stage A2: d3d9.vrWarthogJump (+FallGravity, LaunchMax, AirTimerCap, AirVelocitySync)
  void vrWarthogJumpConfigure(bool on, float fallGravity, float launchMax, float timerCap, bool sync);
  /// 30/11: d3d9.vrWarthogChaseSmooth / ChaseYawOmega: the third person's springs; the pose; its measure (old or new) every 5 s
  void vrWarthogChaseConfigure(bool smooth, float yawOmega);
  /// 02/12: d3d9.vrCarChaseSpeed / vrCarChaseBackFast / vrCarChaseOverFast (m) / vrCarChaseSpeedFull (km/h): the chase's distance, height and look-ahead by the speed
  void vrCarChaseConfigure(bool on, float backFast, float overFast, float fullKmh);
  bool vrWarthogChaseSmooth();
  VrGameCameraPose vrWarthogChasePose(const VrGameCameraPose& seat, float dt, bool reset);
  void vrWarthogChaseMeasure(const VrGameCameraPose& chase, const VrGameCameraPose& seat, float dt, bool reset);
  /// 29/11 stage 19: d3d9.vrWarthogTurretBack (m)
  void vrWarthogTurretBackConfigure(float metres);
  /// once a frame in game (the renderer, with the raw grips, B and the right trigger): the boost / handbrake buttons and the donut
  void vrWarthogDriveButtons(bool gripL, bool gripR, bool rawB, bool rawThrottle, bool& takeB);
  /// 29/11 stage 16: d3d9.vrWarthogThirdArms: in our third person the seated body's own arms reach the hands (on the wheel when held)
  void vrWarthogThirdArmsConfigure(bool on);
  bool vrWarthogThirdArms();
  void vrWarthogQuickExitConfigure(bool on);
  bool vrWarthogThirdHandsAtSeat();
  void vrWarthogSeatFitConfigure(bool on);
  void vrWarthogBodyPelvis(bool has, const VrVector3& pelvis, float dt);
  bool vrWarthogHoldsView();

  /// Once per frame in game, on the game's thread (as the aircraft's NVSE calls)
  void vrWarthogDiagTick(float dt, const VrWarthogDiagInput& in);

}
