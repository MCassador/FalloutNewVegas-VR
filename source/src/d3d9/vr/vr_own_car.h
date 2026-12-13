#pragma once

#include <cstdint>

#include "vr_game_space.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 30/11 stage 1 (user: "faca a logica dos carros que irei importar agora sem depender do mod: a fisica, entrar, etc separado;
   *        e o banco de tras e para ser igual qualquer outro banco"): FNVVR's own cars, no Halo4Warthog.esp
   *
   * The carrier: an ACTIVATOR of our own plugin 'FNVVR - Veiculos.esp' (one per model, its MODL our NIF with a BSFadeNode root, no
   * collision), placed by PlaceAtMe next to the player the first time it is called, made persistent (JIP SetPersistent) and kept in the
   * player's JIP aux variable 'FNVVRCarro<kind>' (saved with the game). Moved by us: every frame its drawn root (local rotation +
   * translation, our tilt and wheels), 4 times a second (and when it stops) its reference by the console's own SetPos / SetAngle
   * (0x005C0740 / 0x005C0B10: TESObjectREFR::SetLocationOnReference re-files a persistent exterior reference in its world's grid), so
   * the game saves where it is. Nothing of the game drives it: no AI, no character controller, no Havok body.
   *
   * Seats: rows of our model table (position from the model's own node or a mirrored copy, facing, the seated legs); boarding (A
   * pointing at the car within 6 m) takes the free seat nearest to where the ray met the car; the driver's seat drives, every other
   * seat (the passenger's, a rear one) only rides. Getting out (A in the seat): at once beside the seat's door, on the ground found by
   * a ray, first person all along (the game's view is never touched).
   *
   * Physics (ours, metres and seconds, fixed 1/120 s steps, the frame's time in full): 4 Havok rays a frame under the wheels (past
   * actors, ragdolls and clutter) build the ground; a spring-damper per wheel on a level body (its pitch and roll drawn only), gravity
   * 9.81, ballistic in the air (a ramp's vertical speed kept: the launch), a bump stop on landing; an arcade tyre: the yaw rate chased
   * to the bicycle model's (limited by the front grip), the side slip taken out at most at the grip's acceleration (the rear's 0.35 with
   * the handbrake: a drift; a donut at a standstill); the walls by rays from the middle to the leading edge each frame (never through),
   * the speed into the wall reflected x0.15, along it kept x0.85. Actors in the way are hit by us (damage, PushActorAway, the ragdoll
   * thrown) and never stop the car.
   *
   * Controls (the driver): right trigger throttle, left trigger brake / reverse, left stick X or the wheel held by the grips steers,
   * B the handbrake, the left stick's click the third person (chase), A out. Logs 'VR: Own car:'.
   */
  struct VrOwnCarInput {
    bool      live = false;          // in game with the controllers read
    bool      tracked[2] = { false, false };
    VrVector3 hand[2] = { };         // the hands in the game's world (units)
    VrVector3 aim[2] = { };          // their pointing direction (unit)
    bool      grip[2] = { false, false };
    bool      triggerRight = false;  // raw, before anything took them
    bool      triggerLeft = false;
    bool      a = false;             // Activate
    bool      b = false;             // Jump
    bool      y = false;             // Y held (the vehicle menu's chord Y+A is not ours)
    bool      sneak = false;         // the left stick's click
    bool      horn = false;          // 30/11: the right stick's click (VrAction::Vats): the driver's horn
    VrVector2 move = { };            // the left stick
    VrVector2 turn = { };            // the right stick
    bool      headKnown = false;
    VrVector3 head = { };
    VrVector3 headForward = { };
  };

  struct VrOwnCarTake {
    bool triggers = false;
    bool activate = false;
    bool jump = false;
    bool sneak = false;
    bool vats = false;               // 30/11: the right stick's click taken (the driver's horn, never the bullet time)
    bool keepAttack = false;         // 30/11 later: with the triggers taken, RT (Attack) still the game's (the armed driver fires)
    bool keepRightGrip = false;      // 30/11 later: with the grips taken, the right grip (Grab) still the game's (the gun hand)
    bool grips = false;
    bool move = false;
    bool turn = false;
  };

  /// 05/12 D (the tanks' aim): the first thing a line from `from` to `to` (units, any length) meets that a shot would: solid world,
  /// props, clutter, bodies and characters; never our cars' boxes nor the player's own collision (his controller's system group)
  bool vrOwnCarAimRay(const VrVector3& from, const VrVector3& to, VrVector3& point, uint32_t& layer);

  /// 05/12 D (the tanks' lock): a follower seated in one of our cars (never a target); our other cars' references (not the one ridden,
  /// not destroyed), at most `most`
  bool vrOwnCarIsRider(uintptr_t actor);
  /// 05/12 E: from a point inside the seated car's drawn shape along `way` (unit): the distance (units) to leave it; 0 outside
  float vrOwnCarBoxExit(const VrVector3& from, const VrVector3& way);
  /// 05/12 E: a blast's area damage at `at` (units) on the game's main loop: characters within radiusM (m) with a clear line take damage x
  /// (1 .. 0.25 by distance) and a push (force); never the player, a rider of our cars or a co-op peer; our other cars inside take
  /// damage x vehicleShare. Logged ('VR: Blast'). Shared by the tanks and the aircraft
  void vrOwnCarBlast(const VrVector3& at, float radiusM, float damage, float force, float vehicleShare, const char* what, uint32_t shot);
  /// 06/12: the same with the share of full damage (fullShare x the radius) and the round's own explosion (its damage within its radius,
  /// already applied by the game): each victim takes only what is missing up to the wanted damage
  void vrOwnCarBlastFull(const VrVector3& at, float radiusM, float damage, float force, float vehicleShare, const char* what, uint32_t shot,
                         float fullShare, float gameDamage, float gameRadiusM);

  /// 05/12 E: d3d9.vrOwnCarRideBoxKeyframed (the riding box keyframed and moved by velocity while it rides)
  void vrOwnCarConfigureRideBox(bool keyframed);
  /// 06/12 (combate): d3d9.vrBlastCreditsPlayer (our blast / ram damage counted as the player's: the game's kill XP)
  void vrOwnCarConfigureBlastCredit(bool enabled);
  uint32_t vrOwnCarOtherCars(uintptr_t* refs, uint32_t most);

  /// 06/12: the right stick's turns of a tank's view (vr_own_tank.cpp), summed in radians: the view's smoothing / tunnel take them as they are
  double vrOwnTankViewTurns();
  /// 06/12: on main-menu frames, one of the own cars' / tanks' scripts compiled a call (none left in play's first frame or a boarding)
  void vrOwnCarPrecompileMenuFrame();

  /// d3d9.vrOwnCar*: read once (vr_system.cpp)
  void vrOwnCarConfigure(bool on, bool diag, float gravity, float speedScale, float grip, float eyeAbove, float wheelDegrees,
                         bool ram, float ramForce, float ramDamage, float ramThrow, bool sounds);

  /// 30/11 later: d3d9.vrOwnCarHorn (the right stick's click while driving), d3d9.vrOwnCarFollowers / FollowerRange (the player's
  /// teammates within that many metres take the free passenger seats when he boards), d3d9.vrOwnCarRiderSitDown (units: the game's
  /// chair-sit pelvis over the actor's root, the Vertibird's measured 43)
  void vrOwnCarConfigureMore(bool horn, bool followers, float followerRange, float riderSitDown, float size);

  /// Once a frame, before the game's controls read \p in (the renderer, with the Warthog's buttons): boarding, getting out, the pedals
  void vrOwnCarInputFrame(const VrOwnCarInput& in, float dt, VrOwnCarTake& take);

  /// Once a frame in game, on the frame's thread, before the seat is read for the eyes: the physics, the drawn car, the player moved
  void vrOwnCarFrame(float dt);

  /// A load / the main menu: every seat and every car's 3D forgotten (found again after)
  void vrOwnCarLoading();
  /// 30/11 later: everything of ours let go (the seat, the queued moves, followers, sounds, view, controls), the reason logged
  void vrOwnCarClear(const char* why);

  /// In one of our seats (any), driving, just out (2 s)
  bool vrOwnCarSeated();
  bool vrOwnCarDriving();
  bool vrOwnCarJustLeft();
  /// The seat's eye point (vr_warthog_diag's vrWarthogSeat asks first): the car's drawn frame, level roll; \p third our chase view
  bool vrOwnCarSeat(VrGameCameraPose& eye, bool& third);
  /// 02/12: a ray from..to for the third person's camera (own cars' boxes passed): true = blocked, fraction = the free part of the way
  bool vrOwnCarCameraRay(const VrVector3& from, const VrVector3& to, float& fraction);
  /// 03/12 (vr_ride_comfort.cpp): the seat's full frame (forward with the car's pitch, up with its roll); false when not seated
  bool vrOwnCarRideFrame(VrVector3& forward, VrVector3& up);
  /// A donut / handbrake slide now (the eyes' yaw smoothing follows quicker)
  bool vrOwnCarSpinning();
  /// A hand on the wheel drawn there
  bool vrOwnCarHandPin(uint32_t hand, VrVector3& at);
  /// The seat's legs (degrees) and the car's floor height (units), for vr_body (vr_car_model's vrCarModelSeatPose asks first)
  bool vrOwnCarSeatPose(float& thighDeg, float& shinDeg, float& reclineDeg, float& floorZ);
  /// The seated body's pelvis (vr_warthog_diag's vrWarthogBodyPelvis passes it): the eyes fitted so it lands on the seat
  void vrOwnCarBodyPelvis(bool has, const VrVector3& pelvis, float dt);
  /// Our cars' 3D roots, hidden from the game's activation pick (vr_car_model's hook)
  uint32_t vrOwnCarPickHide(uintptr_t* roots, uint32_t most);

  /// The vehicle menu: the models (1 the Barbie car, 2 the buggy), their state (0 ready, 1 already here, -1 our plugin not loaded,
  /// -2 the player in it, -3 the game's scripts not available) and the call (placed at \p at, its heading \p yawDegrees)
  /// 01/12: the car's condition for the menu (HP %, fuel %, -1 = off) and the wreck's replacement cost; false = not known yet
  bool        vrOwnCarCondition(uint32_t kind, float& hpPercent, float& fuelPercent, int& replaceCost);
  /// 01/12: the cars' life (each part its own d3d9 key)
  void        vrOwnCarConfigureLife(bool movingCollision, bool health, float maxHp, bool wreck, int replaceCost, bool heal, float healPerSecond,
                                    float capsPerHp, bool fuel, float fuelRate, float fuelPerFlamer);
  /// 01/12 stage 2: d3d9.vrOwnCarMapMarker / vrOwnCarDelivery
  void        vrOwnCarConfigureStage2(bool mapMarker, bool delivery);
  /// 02/12: d3d9.vrOwnCarBulletDecals (bullet holes on our cars, put on the visible car)
  void        vrOwnCarConfigureDecals(bool on);
  /// 02/12 (crash a0df in LoadedAreaBound::Update while driving; the box's reference placed again every second, never with 3D): d3d9.vrOwnCarBoxRetryLimit
  void        vrOwnCarConfigureBoxRetry(bool limit);
  /// 04/12 (user approved items 1 and 2 of fnv-re\carros-comparacao.md): d3d9.vrOwnCarImpactSounds (walls, landings, kerbs, people run
  /// over, splashes: the game's own sounds by the surface and the speed into it), d3d9.vrOwnCarHaptics + HapticsAmp (a pulse on the
  /// controllers for each impact while in the car), d3d9.vrOwnCarHapticsRumble (the driver's light engine rumble, x; 0 = none)
  void        vrOwnCarConfigureFeel(bool impactSounds, bool haptics, float hapticsAmp, float rumble);
  /// 04/12 later (user: "e os PNEUS, da para furar?"): d3d9.vrOwnCarTyres (bullets / lasers near a wheel burst its tyre after
  /// d3d9.vrOwnCarTyreHits hits; a grenade on the box bursts those within 1.5 m): the corner on its rim, less grip, drag, a pull
  void        vrOwnCarConfigureTyres(bool on, int hits);
  /// 04/12 later b (user: the flat tyre not seen, no fire, no tyre marks): d3d9.vrOwnCarTyreVisible, vrOwnCarFire / FireSeconds / FireHurt,
  /// vrOwnCarFxMethod / FxDiag, vrOwnCarTyreSmoke, vrOwnCarSkidMarks / MarkSeconds, vrOwnCarWreckFlight / WreckExplosion
  void        vrOwnCarConfigureEffects(bool tyreVisible, bool fire, float fireSeconds, float fireHurt, int fxMethod, bool fxDiag, bool tyreSmoke,
                                       bool marks, float markSeconds, bool wreckFlight, int wreckExplosion);
  /// 04/12: once a frame after vrOwnCarFrame (the renderer): what the controllers feel now (amplitude per hand, 0 left 1 right; for
  /// \p seconds); false = nothing this frame. Never the camera
  bool        vrOwnCarHaptics(float amp[2], float& seconds);
  /// 05/12: a row listed in the vehicle menu (the personal tanks, kinds 3 and 4, only with their plugin 'FNVVR - Tanques Pessoal.esp')
  bool        vrOwnCarPresent(uint32_t kind);
  uint32_t    vrOwnCarKinds();
  const char* vrOwnCarName(uint32_t kind);
  int         vrOwnCarMenuStatus(uint32_t kind, float& metres);
  bool        vrOwnCarCall(uint32_t kind, const VrVector3& at, float yawDegrees);

}
