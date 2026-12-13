#pragma once

#include <cstdint>

#include "vr_game_space.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 03/12 (user: in vehicles "delayed frames" and sickness, worst in third person driving fast and turning; approved after the research
   * on VR racing / flight games): four comfort parts for every vehicle seat FNVVR draws (our own cars, the Halo Warthog, New Vegas Drivables
   * rides, our aircraft), each with its dxvk.conf key (vr_system.cpp) and its row in the VR menu's 'Conforto no veiculo' tab (saved in
   * vr_options.ini, which then wins over dxvk.conf):
   *
   * 1. Lazy third-person camera (d3d9.vrRideLazyChase True, d3d9.vrRideLazyRadius 2.0 m): the chase camera (vr_warthog_diag.cpp
   *    vrWarthogChasePose) holds still while the place it wants is inside a dead-zone radius of it (1.5x the radius at 25 m/s), and follows
   *    by a critically damped spring outside it (the car's velocity fed forward: no lag at a steady speed, no sudden pull); its height a
   *    constant offset over the GROUND under it (a Havok ray down, smoothed; the seat's height over the ground learned on level road), never
   *    under the seat + 0.5 m; for a flying ride over the aircraft, smoothed. Log 'VR: Ride comfort: lazy chase' every 5 s.
   * 2. Horizon lock (d3d9.vrRideHorizonGround 100, d3d9.vrRideHorizonAir 0 %, d3d9.vrRideHorizonFilterGround 0.35 s, ...FilterAir 0 s):
   *    first person in a vehicle seat: 0 % the view turns fully with the vehicle's pitch and roll, 100 % the horizon level; the share that
   *    reaches the view low-pass filtered (the head's inertia). The old d3d9.vrDrivablesTilt / AirTilt still force 0 / 100 % on Drivables
   *    rides when set away from their defaults. Log 'VR: Ride comfort: horizon' every 5 s.
   * 3. Rest frame (d3d9.vrRideRestFrame 0 = off, else its opacity %): a thin light rounded rectangle locked to the head (FSR 1's last pass,
   *    vr_fsr.cpp), only in a vehicle's third person. Log 'VR: Ride comfort: rest frame' when shown / hidden and every 10 s while shown.
   * 4. Vehicle performance mode (d3d9.vrRidePerf 1: 0 off, 1 light, 2 medium, 3 strong): while in a vehicle (1 s in, out at once in menus /
   *    loads, 1.5 s after leaving) the game's draw distances that it reads every frame are cut: the grass fade (fGrassStartFadeDistance), the
   *    objects' and items' LOD fade multipliers (BSFadeNode's table, actors untouched), and at 'strong' the water reflections; put back as
   *    they were. Log 'VR: Vehicle perf:' at each switch and every 5 s in a vehicle (ms a frame, fps, headset slots new / repeated).
   */
  enum class VrRideOption : uint32_t { LazyChase = 0, LazyRadius = 1, HorizonGround = 2, HorizonAir = 3, RestFrame = 4, Perf = 5,
                                       CameraMode = 6, ChaseVignette = 7, Reproject = 8, Cadence = 9,
                                       FirstYaw = 10, FirstVignette = 11, ChaseYaw = 12, StepDeg = 13, StepBlink = 14,
                                       FirstSway = 15, Count = 16 };   // 04/12 g: FirstSway

  /**
   * \brief 04/12 e (user on 73de: "turns need to be smoothed MORE in first AND third person inside the car - the world outside; turning to
   * the sides gives nausea"; the 1919 log: in New Vegas Drivables' first-person seat the view took the ride's raw heading (the eyes' base
   * turning 13-65 deg/s rms, peaks 38-153) with NO smoothing and NO turn vignette (vr_warthog_diag.cpp vrWarthogEyeSmoothFrame ran only
   * for the Warthog's driver seat and our own cars; Drivables' own vignette only in its chase); the chase camera at its 40 deg/s cap in
   * most turns (rms 18-42 deg/s, 80 past 100 degrees off, with the car at 77-311 deg/s):
   * - d3d9.vrRideFirstYaw (2; row '1a pessoa: suavizar o giro'): 0 off, 1 normal (the Warthog's d3d9.vrWarthogEyeYaw* keys, as before),
   *   2 strong, 3 most: the turn the view takes from the vehicle in first person (Warthog, our cars, Drivables ground rides) filtered
   *   slower, its change limited more, the lag allowed larger and eased back softly (the world turns gently; the cabin turns a little
   *   against the view). Never in an aircraft.
   * - d3d9.vrRideFirstVignette (60; row '1a pessoa: escurecer ao girar'): the same seats, the edges darkened by the vehicle's turn (max %).
   * - d3d9.vrRideChaseYaw (2; row '3a pessoa: suavizar o giro'): 1 normal (as before), 2 strong, 3 most: the chase camera's turn slower,
   *   its cap and acceleration lower, the cap's rise past large angles gradual instead of doubling at 100 degrees.
   * vr_system.cpp calls vrRideTurnConfigure (until then the defaults above). Logs: 'VR: Warthog eyes smooth:' and 'VR: Ride comfort: chase
   * camera' every 5 s (the level, the shown turn rate and its change)
   */
  void vrRideTurnConfigure(int32_t firstYaw, int32_t firstVignettePct, int32_t chaseYaw);
  /// 0..4 (the menu's choice, else the key; 4 = by steps, 04/12 f)
  int32_t vrRideFirstYawLevel();
  /// The first-person turn vignette's strength 0..1: the menu's / the key's choice, else 'keyStrength' (the Warthog's own key)
  float vrRideFirstVignette(float keyStrength);

  /**
   * \brief 04/12 f (user on 812f: "the camera still isn't good; instead of it following, what about an option BY STEPS, like walking on
   * foot?"): the vehicle's turn shown by steps, as the on-foot snap turn. '1a pessoa: suavizar o giro' = Por passos (d3d9.vrRideFirstYaw
   * 4): the view's heading held still in the world while the vehicle turns (the cabin turns under you; the body stays in its seat, turned
   * with the vehicle), jumped by whole steps once the vehicle is a step off. '3a pessoa: modo da camera' = Por passos
   * (d3d9.vrRideCameraMode 3): the chase camera keeps following the car's place at its distance but holds its heading, jumped behind the
   * car by whole steps once the travel is a step off (unlike 'Reposiciona', which holds the camera's place still too and jumps only when
   * the car is far, off to the side or turned away). The step d3d9.vrRideStepDegrees (row 'Passos: angulo'; default the on-foot
   * d3d9.vrSnapTurnAngle, 30), a short blink at each jump d3d9.vrRideStepBlink (0.12 s; row 'Passos: piscar'; 0 = none, as on foot).
   * Log 'VR: Ride comfort: step turn' at each jump (the first 300) and a summary every 5 s
   */
  void vrRideStepConfigure(float stepDeg, float blinkSeconds);
  float vrRideStepDegrees();
  /// which 0 first person, 1 third person: the held heading (radians) from the heading wanted; 'snapped' when it jumped this frame
  float vrRideStepYaw(uint32_t which, float wantYaw, float dt, bool reset, const char* who, bool& snapped);
  /// 06/12: the step turn's held heading moved by `delta` radians (a tank's right-stick turn of the view: taken whole, not as a vehicle turn)
  void vrRideStepShift(uint32_t which, float delta);

  void vrRideComfortConfigure(bool lazyChase, float lazyRadiusM, int32_t horizonGround, int32_t horizonAir, float filterGround, float filterAir,
    int32_t restFrame, int32_t perf);

  /// The value in use: the VR menu's choice when made (vr_options.ini), else dxvk.conf's (radius in cm, horizon and rest frame in %)
  int32_t vrRideOptionEffective(VrRideOption option);
  /// The VR menu changed it (logged)
  void vrRideOptionChanged(VrRideOption option, int32_t value);

  /// 1. vr_warthog_diag.cpp vrWarthogChasePose: on; the camera's place from the place it wants (units), the seat, the car's velocity (units/s)
  bool vrRideLazyChaseOn();
  VrVector3 vrRideLazyChase(const VrVector3& want, const VrVector3& seat, const VrVector3& carVelocity, float overM, bool air, float dt, bool reset);

  /**
   * \brief 04/12 (user on 339d: "the camera is still not good in THIRD PERSON"; the 339d log: the camera's yaw 15-40 deg/s rms with peaks
   * of 35-77 while driving, 29-46 fps with 35-61 % of the headset's slots repeated, the dead zone never holding at speed): the chase's
   * camera mode (d3d9.vrRideCameraMode, row '3a pessoa: modo da camera'): 0 as before (a 3.5/s heading spring), 1 smooth (default: the
   * heading from the direction of travel through a dead band of d3d9.vrRideChaseYawBand degrees, a d3d9.vrRideChaseYawSeconds spring with
   * the travel's turn rate (1 s average) fed forward, at most d3d9.vrRideChaseYawMost deg/s), 2 reposition (the camera still in the world,
   * put behind the ride again with a short blink when it is d3d9.vrRideSnapDistance m away, d3d9.vrRideSnapAngle degrees off the view's
   * middle, or turned away). d3d9.vrRideChaseVignette (%, row '3a pessoa: escurecer ao girar'): the edges darkened by the CAMERA's turn rate
   * (from 8 deg/s, full at 35), in place of the ride's. Log 'VR: Ride comfort: chase camera' every 5 s.
   */
  void vrRideChaseConfigure(int32_t mode, float yawSeconds, float yawBandDeg, float yawMostDeg, float snapDistanceM, float snapAngleDeg,
    int32_t vignettePct);
  int32_t vrRideCameraMode();
  /// The chase's heading (radians) from the heading it wants (the direction of travel)
  float vrRideChaseYaw(float wantYaw, float speedMs, float dt, bool reset);
  /// Mode 2: the still camera from the chase pose it would have now
  VrGameCameraPose vrRideSnapChase(const VrGameCameraPose& ideal, const VrVector3& seat, const VrVector3& carVelocity, float speedMs, float dt, bool reset);
  /// The vignette by the camera's own turn rate (the final chase pose, every frame in third person); 04/12 g: and by half the vehicle's
  /// (its heading 'vehicleYaw', radians), never in mode 4 (the world does not turn there)
  void vrRideChaseVignette(const VrGameCameraPose& chase, float vehicleYaw, float dt, bool reset);

  /**
   * \brief 04/12 g (user on d310: "third-person cameras need a lot of change - a reverse logic, another style"): two more chase modes in
   * '3a pessoa: modo da camera' (d3d9.vrRideCameraMode): 4 'Sem giro' - the camera never turns by itself: its heading held still in the
   * world, its place carried rigidly with the car (1.5 m further, 0.8 m higher), the car turning in front of you; put behind the travel
   * again (the steps' blink, 'Passos: piscar') only when the travel is over 100 degrees off the view for 0.4 s at over 2 m/s; 5 'Presa' -
   * rigid on a pole behind the car: the car's own heading and height every frame, no spring, no lazy camera, so the car cannot move on
   * screen (the world turns exactly with it). Both never use the lazy chase. Logs: 'VR: Ride comfort: fixed heading (third person)' at
   * each put-behind and every 5 s; the 'chase camera' line names the mode
   */
  float vrRideFixedYaw(float wantYaw, float speedMs, float dt, bool reset, const char* who, bool& snapped);

  /**
   * \brief 08/12 (camsuave0812; without frame gen / SSW the game gives 24-40 real frames at 72 Hz and in 'Presa' each turn of the car is
   * baked into the picture, the runtime reprojecting only the head: the whole world turns in steps): chase mode 6 'Presa suave (rumo pela
   * cabeca)' (d3d9.vrRideCameraMode 6 / vr_options.ini RideCameraMode=6): the camera's PLACE rigid on the car as in 'Presa' (the seat point
   * carried with the car's own displacement every frame, no lazy camera, no height easing; behind / over the car along the CAMERA's
   * heading, so the car stays in the middle and turns in front of you), its HEADING held still in the world (no pitch / roll: level) and
   * turned only by a critically damped spring once the car's heading is over d3d9.vrRideSmoothDeadZone (35) degrees off it, pulled then
   * all the way behind the car (let go under 2 degrees), the spring's time d3d9.vrRideSmoothSeconds (0.8 s), its turn at most
   * d3d9.vrRideSmoothMost (45) deg/s and its change at most d3d9.vrRideSmoothAccel (60) deg/s2 (never a jump). The spring only pulls while
   * the car goes forward over 1 m/s or turns by itself over 10 deg/s (not reversing): stopped or reversing the heading eases to a stop and
   * holds. The tank's own stick turn of the view (vrOwnTankViewTurns) taken whole, as in 'Presa'. Started behind the car on entering, after
   * a cut (the car over 15 m in a frame), at a recentre (vrRideSmoothRecentred) or after 0.3 s not asked. Logs 'VR: Ride camera smooth:'
   * (start with the parameters, a line every ~1 s while on, each reset, and at the end)
   */
  void vrRideSmoothConfigure(float deadZoneDeg, float springSeconds, float mostDegS, float accelDegS2);
  /// The heading (radians) of the chase camera from the car's heading `carYaw` (the seat's facing), its forward speed (m/s, signed)
  /// resetWhy: nullptr, else why the heading goes behind the car at once (entering the third person, a cut)
  float vrRideSmoothYaw(float carYaw, float forwardSpeedMs, float dt, const char* resetWhy, const char* who);
  /// The renderer: the view was centred again (SteamVR's recentre / a head jump): the next frame puts the heading behind the car
  void vrRideSmoothRecentred();
  /// The renderer: the vehicle's third person ended (a line with the totals, once)
  void vrRideSmoothLeft(const char* why);
  /// Mode 6 in use (asked in the last 0.3 s): the direction `v` turned about the vertical by the camera's heading minus the car's, so the
  /// third-person aims taken about the seat (vr_stereo_renderer.cpp handInGame, the own car's / Warthog's head) go where the player looks /
  /// points in the PICTURE; false (v untouched) otherwise
  bool vrRideSmoothAimRotate(VrVector3& v);

  /**
   * \brief 04/12 g (user: "the Hover Bike in FIRST person is almost perfect"; the 2044 log: the hover's root never tilts (0 degrees off
   * vertical, pitch / roll 0) while the bikes / cars tilt 2-3 degrees (the truck 24-31), the eye on the seat swinging with it):
   * d3d9.vrRideFirstSway (False; row '1a pessoa: amortecer balanco'): New Vegas Drivables ground rides in first person: the seat point's
   * frame-to-frame vertical and sideways jolts (its motion minus its own 0.3 s average) absorbed into an offset of at most 6 cm that eases
   * back over 0.25 s (no time-step feed-forward: no judder). Measured on or off: 'VR: Ride comfort: first-person sway' every 5 s
   */
  bool vrRideFirstSwayOn();
  void vrRideFirstSwayConfigure(bool on);

  /**
   * \brief 04/12 (user on d6f0: third person in the cars "improved only a little"; d6f0: 35 fps median, 50 % of the headset's slots the last
   * frame again): d3d9.vrRideReproject (True; row 'Veiculo: compensar quadros repetidos'): in a vehicle view (our cars, the Warthog, New
   * Vegas Drivables rides, seat or chase; the helicopters' and planes' chase) the eyes' base heading and its turn rate go with each game
   * frame to the OpenXR backend (vrOpenXrRideNote), which submits a frame shown again (or late) turned by the camera's turn since it was
   * drawn: the runtime's reprojection then shows the camera's turn in those slots too. d3d9.vrRideReprojectMost (10 degrees: more is a
   * jump, not corrected), d3d9.vrRideReprojectFlip (False: the other sign, only if the test shows it doubled). Log 'VR: OpenXR: vehicle
   * reprojection' every 5 s (backend) and 'VR: Ride comfort: reprojection' every 5 s (the camera's turn rate sent).
   */
  void vrRideReprojectConfigure(bool on, float mostDeg, bool flip);
  /// 04/12 d (user on 5dc7: "more improvements in the third-person cameras because of the frames"): d3d9.vrRideCadence (1; row 'Ritmo
  /// fixo': 0 Desligado, 1 Veiculos, 2 Sempre): the OpenXR fill thread shows new frames on an even grid of N slots (vr_openxr_backend.cpp)
  void vrRideCadenceConfigure(int32_t mode);
  /// 04/12 b (cdec: the race track flickering; the visibility pass switching cameras in the seat): d3d9.vrRideCullFromEyes (True)
  void vrRideCullConfigure(bool fromEyesInSeat);
  bool vrRideCullFromEyesInSeat();
  void vrRideReprojectFrame(bool vehicleView, const VrGameCameraPose& base, float dt, const char* who);

  /// 2. The renderer: first person in a vehicle seat, the eyes' base turned by the share of the vehicle's (filtered) pitch and roll the
  /// setting leaves; the heading the one the eyes already have. legacyLevel >= 0 overrides the setting (the old Drivables keys)
  void vrRideHorizon(VrGameCameraPose& eyes, const VrVector3& vehicleForward, const VrVector3& vehicleUp, bool air, int32_t legacyLevel, float dt, const char* who);

  /// 3. The renderer, every frame: in a vehicle's third person (in game)
  void vrRideRestFrame(bool vehicleThird, const char* who);

  /// 4. The renderer, every frame: in game, in a vehicle, which
  void vrRidePerfFrame(bool inGame, bool inVehicle, const char* who, float dt);

}
