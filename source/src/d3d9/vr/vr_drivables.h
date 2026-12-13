#pragma once

#include <cstdint>
#include <string>

#include "vr_game_space.h"
#include "vr_types.h"

namespace dxvk {

  struct VrPadState;   // vr_controller_pad.h

  /**
   * \brief 02/12 (user, with the third-party mod "New Vegas Drivables" (Nexus 100007, GPL-3, no source) riding a horse and a car:
   *        "a camera ficou muito ruim, o corpo ficou sem braco; tem que ser igual ao sistema que usamos nos nossos carros"):
   *        FNVVR's own seat, view and body in that mod's rides. Interoperation only: its public state read, nothing of it copied
   *
   * Detection (d3d9.vrDrivables, the master): the mod's quest DrvState (New Vegas Drivables.esm 0x47B423: iRideKind 0 foot / 1 ground /
   * 2 air / 3 water / 4 mount, iAirborne, fSpeed, rRide) read on the game's main loop a few times a second through FNVVR's NVSE bridge;
   * the ride's base form looked up in the mod's own INI (Data\config\NewVegasDrivables.ini + _user.ini, read once, never written):
   * its [VehicleN] sClass / sRouteClass / seat values. Every change logged 'VR: Drivables:'.
   *
   * The seat (d3d9.vrDrivablesSeatEyes): the eyes' base on the driver's seat / saddle in the ride's frame (its 3D root), the point
   * measured once seated: the mod's seated character's head bone (+ d3d9.vrDrivablesEyeOverHeadCm / EyeAheadOfHeadCm) relative to the
   * ride, fixed once it stops moving; the INI's seat values only if no head is found. Handed to the renderer through vr_warthog_diag's
   * vrWarthogSeat (as FNVVR's own cars): the head's offset taken out over 2 s, the body seated there, the mod's camera ignored.
   * Level view (yaw with the ride) by default; d3d9.vrDrivablesTilt turns it with the ride's pitch / roll; aircraft
   * (d3d9.vrDrivablesAirTilt, default on) turn with it as FNVVR's own aircraft cockpits do (vr_aircraft: the P-51's eyes on its roll node).
   *
   * The first person (d3d9.vrDrivablesFirstPerson): in a ride the game's switch to third person (the mod's SetFirstPerson 0x950110 calls)
   * refused by the Warthog's hook, and the game put back in first person once if it already was in third: FNVVR's body and arms drawn.
   *
   * The third person (d3d9.vrDrivablesThirdPerson): FNVVR's own chase view (the Warthog's / own cars'), switched by the left stick's
   * click as in FNVVR's own cars (taken from the game there); in an aircraft the click stays the game's (the mod's descend) and a
   * DOUBLE click switches. Every ride starts in first person.
   */
  void vrDrivablesConfigure(bool on, bool seatEyes, bool firstPerson, bool thirdPerson, bool tilt, bool airTilt, bool straddle,
                            float eyeOverHeadCm, float eyeAheadOfHeadCm, float pollSeconds);

  /// 02/12 b (the 52ba test: "the right stick turns my body, it should turn the HORSE"; the plane's right stick down crouched the player):
  /// d3d9.vrDrivablesSticksToGame (in a ride the right stick goes to the game's pad, FNVVR's own turn, head-driven heading and right-stick
  /// crouch / jump off, as in FNVVR's own aircraft), d3d9.vrDrivablesSeatRefix (the seat point fixed again when the head bone drifts;
  /// off: the 52ba log's re-fixes were the mod's rider animation), d3d9.vrDrivablesForwardFromNodes (the ride's forward from its wheels /
  /// yoke nodes), d3d9.vrDrivablesInputDiag (what our pad hands the game in a ride, against the ride's speed and yaw rate)
  void vrDrivablesConfigureMore(bool sticksToGame, bool seatRefix, bool forwardFromNodes, bool inputDiag);
  /// In a ride with d3d9.vrDrivablesSticksToGame: the right stick is not FNVVR's (no turn, no crouch / jump by it)
  bool vrDrivablesSticksToGame();
  /// 02/12 d: and it goes to the game's pad (on a mount only, d3d9.vrDrivablesRightStickMountOnly: in a car the game turned the player with it)
  bool vrDrivablesRightStickToGame();
  /// 02/12 d: d3d9.vrDrivablesSeatFromIni, d3d9.vrDrivablesRightStickMountOnly
  void vrDrivablesConfigureD(bool seatFromIni, bool rightStickMountOnly);

  /// 02/12 c (the d910 test): d3d9.vrDrivablesNoArmorTap (no power-armour third-person tap by A in a ride nor 2.5 s after: it put the game in
  /// third person on getting out), DefaultForwardX (the mod's models face +X), SeatCache (a model's seat fixed once, reused), Standing (a
  /// rider the mod's own text calls standing: our body standing on the feet's level), ChaseSize (the chase boom from the ride's bound and
  /// the mod's camDistMin; the camera ray's hits inside its own bound ignored), Buttons (the mod's keys by our buttons in rides)
  void vrDrivablesConfigureC(bool noArmorTap, bool defaultForwardX, bool seatCache, bool standing, bool chaseSize, bool buttons);
  /// A ride now or less than 2.5 s ago: the power armour's A tap is not ours
  bool vrDrivablesBlocksArmorTap();
  /// A standing rider: the floor's world height under the feet
  bool vrDrivablesStanding(float& floorZ);
  /// The chase's base distance and height (metres) for this ride
  bool vrDrivablesChaseBase(float& back, float& over);
  /// A world point inside the ride's own bound (the chase ray's hit on its own hull)
  bool vrDrivablesOwnHull(const VrVector3& point);

  struct VrDrivablesButtonsIn {
    bool live = false;
    bool x = false, y = false, a = false, b = false;
    bool leftTrigger = false, rightTrigger = false, leftGrip = false, rightGrip = false;
    bool leftClick = false, rightClick = false;
    float moveY = 0.0f;   // 02/12 e: the left stick's Y (the horse's MoveForward / MoveBack keys)
    float turnX = 0.0f;   // 03/12 g: the right stick's X (a plane's rudder, the pad's LB / RB)
  };

  struct VrDrivablesButtonsTake {
    bool reload = false, y = false, activate = false, jump = false, attack = false;
    bool leftTrigger = false, leftGrip = false, rightGrip = false, leftClick = false, rightClick = false;
  };

  /// Once a frame (the renderer's button block): the mod's keys pressed from our buttons in a ride; \p take = kept from the game
  void vrDrivablesButtons(const VrDrivablesButtonsIn& in, VrDrivablesButtonsTake& take);

  /// 02/12 e (the 41e5 test): d3d9.vrDrivablesYokeForward (off), ShowArms (the first-person model the mod culls shown again in our first
  /// person), MountMoveKeys (the horse walked by the game's MoveForward / MoveBack keys too), ShowHead (the rider's head the mod shrinks
  /// shown in our chase view)
  void vrDrivablesConfigureE(bool yokeForward, bool showArms, bool mountMoveKeys, bool showHead);
  /// Once a frame in game before the eyes (the renderer, before the Warthog's one-body frame): the first-person model shown in a ride
  void vrDrivablesShowFirstPerson();
  /// vr_body asks: in a ride, seen from outside, the head bone put back to its size
  bool vrDrivablesShowHeadFix();

  /// 03/12 a (the 5b9a test): d3d9.vrDrivablesCopyPose (our body takes the mod's rider pose: its root, legs and spine, moved to our eyes),
  /// GripHands (the hands drawn on the ride's grips), ExitHold (the body not drawn while the mod's exit clip moves the character),
  /// StandFromLegs (a rider the mod stands is standing), BikeCentre (a bike's rider on its centre line)
  void vrDrivablesConfigureF(bool copyPose, bool gripHands, bool exitHold, bool standFromLegs, bool bikeCentre);
  /// vr_body asks: the seated body keeps the mod's own pose (no seat legs of ours)
  bool vrDrivablesCopyPose();
  /// The renderer, once a frame in game: the hands near the ride's grips
  void vrDrivablesHandsFrame(const bool tracked[2], const VrVector3 hand[2]);
  /// vr_warthog_diag's vrWarthogHandPin asks: a hand drawn on its grip
  bool vrDrivablesHandPin(uint32_t hand, VrVector3& at);
  /// The renderer before the body: true = not drawn now (just out of a ride, the mod's exit clip)
  bool vrDrivablesBodyHold(const VrVector3& eyes, float dt);

  /// 03/12 b: d3d9.vrDrivablesCameraNode (an aircraft's eyes on its PlaneCamera node), d3d9.vrDrivablesEyeGlide (0.5 s glides in and out)
  void vrDrivablesConfigureG(bool cameraNode, bool eyeGlide);
  /// A load or the main menu: the ride's state forgotten
  void vrDrivablesLoading();
  /// The renderer after the eyes' base is set in game: just out of a ride, glided from the last seat eyes
  void vrDrivablesExitGlide(VrGameCameraPose& pose);

  /// 03/12 d: d3d9.vrDrivablesTriggers; the left trigger handed to the game's pad (LT) now
  void vrDrivablesConfigureH(bool triggers);
  bool vrDrivablesLeftTriggerToGame();
  /// 03/12 e: the right trigger handed to the game's pad (RT, the throttle) now, the hands free or not
  bool vrDrivablesRightTriggerToGame();

  /// 03/12 d: d3d9.vrDrivablesNoCockpitThird, d3d9.vrDrivablesTurretStick
  void vrDrivablesConfigureI(bool noCockpitThird, bool turretStick);

  /// 03/12 f: d3d9.vrDrivablesAirKeys, AutoIgnition, BikeFollowHead, NoBulletTime, TurnVignette
  void vrDrivablesConfigureJ(bool airKeys, bool autoIgnition, bool bikeFollowHead, bool noBulletTime, bool turnVignette);
  /// FNVVR's bullet time not started now (a ride, or just out of one)
  bool vrDrivablesBlocksBulletTime();
  /// The chase view's turn vignette now (0..0.6)
  float vrDrivablesTurnVignette();

  /// 03/12 g (the 56b2 aircraft test): d3d9.vrDrivablesAirPad: in an aircraft our buttons go onto the mod's own pad layout (its guide's
  /// 'plane', 'vtol', 'balloon'), not onto the game's keys; d3d9.vrDrivablesChaseFromSeat: a big aircraft's chase from its middle
  void vrDrivablesConfigureK(bool airPad, bool chaseFromSeat);
  /// vr_controls, the game's pad in game: the aircraft's layout put on it (its buttons, triggers; the right stick at rest)
  void vrDrivablesAirPadApply(VrPadState& pad);

  /// 03/12 h (the 8aa3 test): d3d9.vrDrivablesAirBodyFollow, NoPadBack, ExitMarks
  void vrDrivablesConfigureL(bool airBodyFollow, bool noPadBack, bool exitMarks);
  /// vr_controls, the game's pad in a ride: the pad's Back taken out (the mod's camera switch)
  void vrDrivablesPadFilter(VrPadState& pad);
  /// vr_body with the mod's pose copied, in an aircraft: where the mod's rider's neck stood in the ride (world), our body held there
  bool vrDrivablesRiderNeck(VrVector3& world);
  /// 03/12 k (the 5cee test): a hover ride's bank (the mod's 'RotControl' node turns the drawn ride and its rider while the root stays level):
  /// \p undo turns the rider back upright under our level eyes (vr_body, about the neck); false = no bank (d3d9.vrDrivablesAirBodyFollow)
  bool vrDrivablesRiderBank(struct VrGameRotation& undo, float& degrees);
  /// The renderer's MARK: an automatic block is due now (just out of a ride)
  bool vrDrivablesExitMarkDue();

  /// 03/12 i (the 3e0f test): vr_npc_touch asks: this actor is the ride (a horse ridden or left less than 3 s ago), never taken by the hands
  bool vrDrivablesNoTouch(uintptr_t actor);
  /// 03/12 i: an armed ride's reticle (d3d9.vrDrivablesReticle): where its weapon points (a ray from its ProjectileNode), the dot's radius;
  /// the Warthog's turret sight draws it (vr_warthog_diag vrWarthogSight)
  bool vrDrivablesReticle(VrVector3& at, float& radius);
  void vrDrivablesConfigureM(bool reticle);
  /// 03/12 j (the 1c8d test): d3d9.vrDrivablesVtolAimStick (in a VTOL the right stick goes to the game: the mod's crosshair, its guns' aim)
  void vrDrivablesConfigureN(bool vtolAimStick);
  /// 04/12 (the d6f0 test, the skateboard): d3d9.vrDrivablesHeadUnderEyes, BankAirOnly, BothGripsNoBrake
  void vrDrivablesConfigureO(bool headUnderEyes, bool bankAirOnly, bool bothGripsNoBrake);
  /// 04/12: vr_body with the mod's pose copied: a standing rider on a ground ride (the skateboard, the pogo, ...) whose eyes stay on the seat
  /// point: the copied body's neck kept under our eyes, the legs bent or straightened for it, the feet left where the mod put them
  bool vrDrivablesStandingFit();
  /// 04/12 b (the 88c8 test): d3d9.vrDrivablesFallView, MountOnSaddle, MountBehindCm, HoverSeatNode
  void vrDrivablesConfigureP(bool fallView, bool mountOnSaddle, float mountBehindCm, bool hoverSeatNode);
  /// 04/12 b: vr_body with the mod's pose copied on a mount: where our body's neck goes (the mod's rider's own place on the saddle, a little
  /// back, kept under and behind \p eyes); false = the usual place behind the eyes
  bool vrDrivablesMountNeck(const VrVector3& eyes, VrVector3& place);
  /// 04/12 c (the skateboard's tricks): d3d9.vrDrivablesSkateStable
  void vrDrivablesConfigureQ(bool skateStable);
  /// 04/12 c: a standing rider's board frame for vr_body's stable stance: the ride's root (world), its level heading, in the air (DrvState)
  bool vrDrivablesSkateFrame(VrVector3& origin, VrVector3& forward, bool& air, float& rideStamp);
  /// 04/12 d: d3d9.vrDrivablesThirdModPose
  void vrDrivablesConfigureR(bool thirdModPose);
  /// 04/12 d: our chase view of a ride with the mod's pose copied: vr_body leaves the mod's rider exactly as the mod poses it (logged at each switch)
  bool vrDrivablesModPoseView();
  /// 04/12 e: d3d9.vrDrivablesSkateModArms
  void vrDrivablesConfigureS(bool skateModArms);
  /// 04/12 e: a standing rider in our first person: the mod's whole rider (arms and hands) kept, only moved under our eyes (logged at each switch)
  bool vrDrivablesSkateModArms();
  /// 04/12 f: d3d9.vrDrivablesBikeModRider, d3d9.vrDrivablesBikeLeftBarCm, d3d9.vrDrivablesBikeFireLmb
  void vrDrivablesConfigureT(bool bikeModRider, float bikeLeftBarCm, bool bikeFireLmb);
  /// 04/12 f: a motorcycle / bicycle (INI route) in our first person: the mod's rider, leaned under our eyes (vr_body; logged at each switch)
  bool vrDrivablesBikeModRider();
  /// 04/12 f: and a weapon in the hand there: the right arm off the bar (our first-person arms drawn, the left hand kept on its grip)
  bool vrDrivablesBikeGunArm();
  /// 04/12 f: our first-person arms hidden for the mod's rider's own (the skateboard; a bike with no weapon in the hand)
  bool vrDrivablesModArmsFirstPerson();
  /// 04/12 g: a ride's grip node (BicycleGripL / R ...) where it is now, pinned or not; false without one
  bool vrDrivablesGripAt(uint32_t hand, VrVector3& at);
  /// 04/12 g: vr_body's bike lean and arms, kept for the MARK (cm; -1 = not measured)
  void vrDrivablesBikeArmsNote(float leanCm, float headGapCm, const float before[2], const float after[2]);
  /// 05/12: d3d9.vrDrivablesBikeHandFromBike (the hand on a bike's grip with the mod's turn there, not the one our spine lean gave it)
  bool vrDrivablesBikeHandFromBike();
  /// 05/12: d3d9.vrDrivablesBikeTurnAssist (0 the mod's own, 1 x2.5, 2 x4 its yaw feedback gain and cap), the VR menu's choice (-1 = not
  /// chosen: the key rules), the level wanted now
  void vrDrivablesConfigureBikeTurnAssist(int keyLevel);
  /// 06/12: d3d9.vrDeathCamFollow (the death view follows a moving body slowly, re-anchors behind a blink, keeps off walls)
  void vrDrivablesConfigureDeathFollow(bool on);
  /// 06/12: d3d9.vrDeathCamFollowFast (the death view's place follows the body at its own speed)
  void vrDrivablesConfigureDeathFollowFast(bool on);
  /// 06/12 b: d3d9.vrDeathCamLead (the fast corpse followed without the low-pass's lag)
  void vrDrivablesConfigureDeathLead(bool on);
  void vrDrivablesSetBikeTurnAssistMenu(int menuLevel);
  int  vrDrivablesBikeTurnAssistLevel();
  void vrDrivablesConfigureBikeHands(bool fromBike);
  /// 05/12: vr_body's bike hands, kept for the MARK: the lean's tilt, per hand the lean's turn of the hand, the wrist off the mod's (deg),
  /// the arm's need (x its length), the elbow the mod's / ours (deg), the hand from its grip before the lean (cm)
  void vrDrivablesBikeHandsNote(float tiltDeg, const float leanTurn[2], const float wristOff[2], const float need[2], const float elbowPre[2],
                                const float elbowNow[2], const float preGrip[2]);
  /// 04/12 h: d3d9.vrDrivablesMountSeatAtRest, d3d9.vrDrivablesMountHeadHideCm
  void vrDrivablesConfigureU(bool mountSeatAtRest, float mountHeadHideCm);
  /// 06/12 (the 060446 session, mounting the horse): d3d9.vrDrivablesMountHoldView, d3d9.vrDrivablesMountNeckFromSeat
  void vrDrivablesConfigureMountBoarding(bool holdView, bool neckFromSeat);
  /// 06/12: vr_body on a mount in our first person: the eyes against the drawn head / neck / chest (boarding lines, 5 s lines, Stats keys)
  /// 07/12: + the pelvis, and every 2 s the eyes and the body against the mount's saddle node (its pitch, the slope)
  void vrDrivablesMountBodyNote(const VrVector3& eyes, const VrVector3& head, const VrVector3& neck, const VrVector3& chest, const VrVector3& pelvis, float dt);
  /// 07/12 (the saddle horse: "my body goes forward and back with the terrain's height"): d3d9.vrDrivablesMountSaddleCarry (the seat's eye
  /// point and the rider's neck at rest carried by the DrvHorseSaddle node's move), MountSaddleEyes (the eyes too), MountSaddleEyeSec (their ease)
  void vrDrivablesConfigureSaddle(bool carry, bool eyes, float eyeSec);
  /// 04/12 i: d3d9.vrDrivablesTransitionHands / TransitionReachCm (hands out of the body's reach around boarding and leaving), BoardingEase
  void vrDrivablesConfigureV(bool transitionHands, float reachCm, bool boardingEase);
  /// 04/12 j: d3d9.vrDrivablesRideFire (a weapon out in a ride: the right trigger the mod's {Fire}, the left one the throttle)
  void vrDrivablesConfigureW(bool rideFire);
  /// 04/12 l: d3d9.vrDeathCamCalm (+ BackM, OverM, DriftS), d3d9.vrFallViewSmooth (+ S), d3d9.vrDrivablesWheelDraw, WheelStopSpeed,
  /// BoardHeadingHold, SeatGlide; 05/12: RideFireFresh
  void vrDrivablesConfigureX(bool deathCalm, float deathBackM, float deathOverM, float deathDriftS, bool fallSmooth, float fallSmoothS,
                             bool wheelDraw, float wheelStopMs, bool boardHeading, bool seatGlide, bool rideFireFresh);
  /// 04/12 l: vr_quick_wheel: a weapon chosen for the main hand (in a ride the mod's WeaponToggle is tapped so it draws it)
  void vrDrivablesWheelPickedWeapon(const std::string& name);
  /// 04/12 l: the renderer's quick wheel: its grip + trigger refused (and said) while a ride moves (the trigger is the ride's); hand 1 right, 0 left
  bool vrDrivablesWheelChordRefused(int hand);
  /// 04/12 i: the renderer's Titan teleport ride not started now (in a Drivables ride, or within 1.5 s after leaving one)
  bool vrDrivablesBlocksTeleportRide();
  /// 04/12 h: vr_body once a frame seated (the real eyes, world): a mount's head / neck measured against \p eyes and, in our first person,
  /// drawn shrunk this frame when nearer than d3d9.vrDrivablesMountHeadHideCm (last frame's shrink given back first)
  void vrDrivablesMountHeadFrame(const VrVector3& eyes);
  /// 04/12 h: at the eye's first-person pass: the shrunk head still shrunk when drawn? (logged)
  void vrDrivablesMountHeadAtPass();
  /// The renderer once a frame in game: the game's camera's forward (in a ride the mod's camera: its crosshair)
  void vrDrivablesGameCameraForward(const VrVector3& forward);

  /// The game's main loop (vr_climb.cpp's hook): DrvState read, the seat measured, the game put back in first person
  void vrDrivablesOnMainLoop();

  /// Once a frame in game (the renderer, before the seat is read for the eyes): the diagnostics that need the game's camera
  void vrDrivablesFrame(const VrVector3& gameCamera, float dt);

  /// Once a frame (the renderer's button block): the view's switch; \p takeSneak = the left stick's click kept from the game
  void vrDrivablesInputFrame(bool live, bool rawSneak, bool& takeSneak);

  /// In one of the mod's rides now (DrvState's kind not 0), the master key on
  bool vrDrivablesRiding();
  /// 03/12 (vr_ride_comfort.cpp, the horizon lock): the ride's full frame (forward with its pitch, up with its roll), whether it flies, and
  /// the old tilt keys' wish (0 / 100 % level, -1 none); false when not in a ride
  bool vrDrivablesRideFrame(VrVector3& forward, VrVector3& up, bool& air, int& legacyLevel);
  /// 03/12: in a New Vegas Drivables aircraft (the lazy chase keeps its height over the aircraft, not the ground)
  bool vrDrivablesFlying();
  /// Out of one for less than 2 s
  bool vrDrivablesJustLeft();
  /// The seat's eye point (vr_warthog_diag's vrWarthogSeat asks); \p third our chase view
  bool vrDrivablesSeat(VrGameCameraPose& eye, bool& third);
  /// The game's switch to third person refused now (the Warthog's SetFirstPerson hook asks)
  bool vrDrivablesRefuseThirdPerson();
  /// Astride (a horse, a bicycle, a motorcycle): the body's straddle pose (as Filthy Casual's creature ride)
  bool vrDrivablesStraddle();

  /// 03/12 (the renderer's MARK block, d3d9.vrMarkButton): the ride's state now (kind, base form, profile, seat point, forward axis, chase,
  /// the hands on its grips, the keys FNVVR holds for it) as a few one-line log entries, each starting with \p prefix
  void vrDrivablesLogState(const char* prefix);

}
