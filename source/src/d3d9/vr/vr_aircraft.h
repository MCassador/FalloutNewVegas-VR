#pragma once

#include <string>

#include <cstdint>

#include "vr_game_space.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief Whether the player pilots one of the flight mods' aircraft
   *
   * Read by the head look, which leaves the player's heading to the
   * aircraft's script meanwhile.
   */
  bool vrAircraftPiloting();

  /// 20/11: piloting the P-51 / Bronco in its cockpit view (not the Vertibird, not the chase view)
  bool vrAircraftCockpitView();

  /// 20/11: d3d9.vrAircraftArmsBound (default True): in the cockpit view the first-person meshes' bounds grown (the arms seen)
  void vrAircraftSetArmsBound(bool on);
  bool vrAircraftArmsBound();

  /// 20/11: d3d9.vrAircraftFreeHands (default True): in the P-51 / Bronco cockpit view the weapon put away and the hands free,
  /// as the Vertibird's (its mod locks fighting with JIP's DisablePlayerControlsAltEx, not the game's field)
  void vrAircraftSetFreeHands(bool on);
  bool vrAircraftFreeHands();

  /// 20/11: d3d9.vrPlaneBody (default False): the player's body drawn seated in the P-51 / Bronco cockpit
  void vrAircraftSetPlaneBody(bool on);
  bool vrAircraftPlaneBody();

  /// 22/11: d3d9.vrPlaneChaseBody (default True): in the P-51's chase view too the body drawn seated in the model's pilot seat,
  /// its head shown (as in the helicopters' third-person view); the mod's alpha 0 not put back going to the chase view
  void vrAircraftSetPlaneChaseBody(bool on);
  bool vrAircraftPlaneChaseBody();

  /// 20/11 (user: "draw it until it is perfect and working": the game's first-person arms never showed in this cockpit):
  /// d3d9.vrAircraftOwnHands (default True): our own rigid gloved hands (Meshes\FNVVR\Aviao\MaoVR_L/R.nif) hung on the
  /// aircraft's model at the controllers, the right one on its stick's grip while the stick is held; the game's arms hidden
  void vrAircraftSetOwnHands(bool on);
  bool vrAircraftOwnHands();

  /// 20/11: d3d9.vrAircraftArmsFade (default True): in the cockpit view the first-person meshes' fade (the script's actor alpha 0) back to 1
  void vrAircraftSetArmsFade(bool on);
  bool vrAircraftArmsFade();

  /// Each frame: the hands' places in the game's world (nullptr: that hand not shown), the right on the stick
  void vrAircraftPlaceHands(bool show, const VrGameCameraPose* left, const VrGameCameraPose* right, bool rightOnStick);

  /// 20/11 (user: a plane flown as in the Far Cry 5 VR video): d3d9.vrAircraftHandStick (default True): the P-51 / Bronco's
  /// pitch and bank from the right hand held on an invisible stick (right grip), not the right thumbstick
  void vrAircraftSetHandStick(bool on);
  bool vrAircraftHandStick();

  /// 20/11 (user: "the first-person mode inside the cockpit"): d3d9.vrAircraftStartCockpit (default True): the P-51 / Bronco
  /// boarded in its chase view, V pressed once for its script so it starts in the cockpit view
  void vrAircraftSetStartCockpit(bool on);
  bool vrAircraftStartCockpit();

  /// 20/11 (user: a plane as in the Far Cry 5 VR video, the Boeing Stearman PT-17 chosen): d3d9.vrAircraftStearman (default True):
  /// the P-51 drawn as our Stearman (Meshes\FNVVR\Aviao\StearmanVR.nif, its origin the pilot's eyes), the P-51's own geometry hidden
  void vrAircraftSetStearman(bool on);

  /// 20/11: the eyes on the P-51's roll node for the chosen model (its wheels on the P-51's ground)
  VrVector3 vrAircraftModelEyes();

  /// 20/11 (user: "fix where these aircraft's guns are, add the missile launcher like the Vertibird's, the rounds' streaks"):
  /// each frame from the controls: the guns held (the right trigger) and a missile asked (the right stick's click, its press)
  void vrAircraftSetGuns(bool firing, bool missile);

  /// 20/11 (user: "check that both aircraft's shots follow the sight exactly"): the point the P-51's guns converge on (its
  /// Fire.gek's GetReticlePos 6 30000: the game camera's ray), read every 0.05 s while piloting; false when not known
  bool vrAircraftAimPoint(VrVector3& point);

  /// 21/11: a projectile made by someone else (the projectile hook): XRE's gun's shot seen, for the helicopter's sight
  void vrAircraftNoteShot(void* shooter, void* form, float& x, float& y, float& z, float& heading, float& pitch);
  /// 21/11: the round just made (after vrAircraftNoteShot moved it): measured for its fall
  void vrAircraftShotMade(void* form, void* made);

  /// 22/11 (user: "the missiles too slow"): d3d9.vrMissileSpeedScale (default 6): XRE Missiles.esp's two missiles (5000 and 1550 units/s
  /// in the plugin) and the P-51's missile (the game's, 1550) that many times faster, in memory only
  void vrAircraftSetMissileSpeedScale(float scale);
  /// 21/11: the biplane's rounds turned to its ring sight's point
  void vrAircraftPlaneShot(void* projectile, float x, float y, float z, float& heading, float& pitch);

  /// 20/11 (user: "the menus in third person in real time in the cockpit"): the P-51 mod's instruments for our cockpit panel
  struct VrPlaneInstruments {
    bool  known = false;
    float knots = 0.0f, feet = 0.0f, climbFpm = 0.0f, heading = 0.0f, throttle = 0.0f, hull = 0.0f, ammo = 0.0f;
    float turboLeft = 0.0f, turboWait = 0.0f;
  };
  VrPlaneInstruments vrAircraftInstruments();

  /// 20/11: d3d9.vrPlaneNeedleSign (1, or -1 if the needles turn the wrong way)
  void vrAircraftSetNeedleSign(float sign);

  /// 20/11 (user: "I cannot see the bullets' trail"): d3d9.vrAircraftTracers (default True): the P-51's gun projectile
  /// (P51FlightNV.esp 0x821, tracer chance 0 in the plugin) given tracer chance 1 in memory, the plugin untouched
  void vrAircraftSetTracers(bool on);

  /// 20/11 (user: "turning too fast"): d3d9.vrAircraftStickRate: the mouse the stick at its end sends the P-51 / Bronco script
  /// a second (default 450; it was 900)
  void vrAircraftSetStickRate(float rate);

  /// 21/11: d3d9.vrAircraftDirectStick: the P-51's pitch and bank written from the stick (a turn rate, as the Vertibird), not as mouse
  void vrAircraftSetDirectStick(bool on);
  bool vrAircraftDirectStick();
  /// nose up and bank right, -1..1; false if it could not (then the mouse is used)
  bool vrAircraftSteer(float nose, float bank, float dt);
  float vrAircraftStickRate();

  /// The stick's deflection this frame (x bank right, y forward = nose down; -1..1), for the Stearman's stick
  void vrAircraftSetStickDeflection(float x, float y);

  /**
   * \brief 10/11 (user: "my aircraft only shows for me, his only for him"): our parked Vertibird's frame, as its pilot's eyes
   *        would be in it (right, forward, up): for the other player's game to draw it where it stands in ours
   */
  bool vrAircraftParkedFrame(VrVector3& eyes, VrVector3& right, VrVector3& forward, VrVector3& up);

  // 21/11 (co-op): the helicopters' size and model shift by model; our flown airplane as drawn (world place, axes, scale, model)
  float vrAircraftHeliSizeOf(uint32_t model);
  VrVector3 vrAircraftHeliShiftOf(uint32_t model);
  /// 01/12 (our cars' delivery helicopter): how far a model is lowered under the eyes (its skids 215 units under them)
  float vrAircraftHeliDropOf(uint32_t model);
  bool vrAircraftPlaneFrame(VrVector3& at, VrVector3& right, VrVector3& forward, VrVector3& up, float& scale, uint32_t& model);
  /// 22/11 (co-op): the cabin's other seat's eyes from the pilot's along the aircraft's right (game units, as drawn), by Vertibird model
  float vrAircraftHeliOtherSeatX(uint32_t model);
  /// 05/12 (co-op, the Apache's tandem seats): the other seat's eyes along the nose and up from the pilot's (0 for side-by-side cabins)
  VrVector3 vrAircraftHeliOtherSeatAlong(uint32_t model);
  /// 05/12: the personal helicopters 12/13: d3d9.vrHeliProfiles, d3d9.vrHeliStickAnim, d3d9.vrHeliPersonalSeatBack
  void vrAircraftSetHeliPersonal(bool profiles, bool stickAnim, float seatBack);
  bool vrAircraftHeliProfiles();
  /// 22/11 (co-op): the streak of the helicopter round just made, as drawn here (taken once; false if none)
  bool vrAircraftTakeHeliStreak(VrVector3& from, VrVector3& way);

  /// 10/11 (user: "I fly his aircraft, he flies mine"): our parked aircraft's place, heading (degrees) and health; and its
  /// home taken from the other player's spot (the two swapped), or its own again
  bool vrAircraftParkedSpot(VrVector3& at, float& yawDegrees, float& health);
  void vrAircraftSetHome(bool on, const VrVector3& at, float yawDegrees, float health);

  /// 10/11: the other player started the XRE platform lift \p index (from \p fromFloor): started here too
  void vrXreLiftHeard(uint8_t index, uint8_t fromFloor);

  /// 11/11 (user: call the Vertibird as the Titan's Drop Marker calls BT): the player fired FNVVR's "Sinalizador do
  /// Vertibird" along \p heading (radians, as the game's shots): the parked XRE aircraft comes down ahead of him (done in
  /// the aircraft's update, on the game's main thread). Logs "VR: Vertibird call: ...".
  void vrVertibirdCallShot(float heading);
  /// A load or the main menu: a call coming down is stopped where it is
  void vrVertibirdCallReset();
  /// 17/11: our Vertibird call landed (since its last reset): the PvP special's time starts
  bool vrVertibirdCallLanded();
  /// 14/11: once a called Vertibird lands its door knob is healed (Disable, MoveTo itself, Enable) so its door can be
  /// activated (d3d9.vrVertibirdCallHealKnob, True)
  void vrSetVertibirdCallHealKnob(bool on);

  /**
   * \brief The aircraft of the flight mods (P-51 Mustang Flight NV, OV-10
   *    Bronco Flight NV), seen from the VR layer
   *
   * 25/10 (user: pilot the P-51 in first person, in VR, as BT). The mods'
   * scripts (JIP LN NVSE user functions) put the player, invisible, on a
   * node of the aircraft's model every frame: its pilot camera in the
   * cockpit view, its chase camera behind it otherwise, and turn him with
   * its heading and pitch. The aircraft is an activator placed in the world
   * (its base form 0x000800 of its plugin), found among the references of
   * the player's cell by its model's nodes. Piloting is the player standing
   * on one of those camera nodes.
   *
   * In the cockpit view the eyes are put where the game's camera would be
   * on the pilot camera, turned with the whole aircraft (heading, pitch and
   * roll of its roll node), the head free inside it.
   *
   * Only used on the game's main thread.
   */
  struct VrCabinView;

  /// 05/12 build A: the personal helicopters' stick flying: the controllers' grips in the game's world (0 left, 1 right)
  struct VrHeliHands {
    bool             tracked[2] = { };
    bool             grip[2] = { };
    VrGameCameraPose pose[2] = { };
  };

  /// What the hands on the handles give: [0] the collective (left), [1] the cyclic (right); the sticks -1..1; a pulse per hand (0 none)
  struct VrHeliSticks {
    bool  taken[2] = { };
    float pitch = 0.0f, yaw = 0.0f, roll = 0.0f, lift = 0.0f;
    float haptic[2] = { };
  };

  /// 05/12 build B: the personal helicopters' weapons: the buttons in (this frame's), what goes to XRE out
  struct VrHeliArmsIn {
    bool fire = false, weaponPress = false, flares = false;
  };

  struct VrHeliArmsOut {
    bool  fire = false;          // XRE's fire key
    bool  weaponPulse = false;   // XRE's weapon key (bringing its weapon to the loadout's)
    bool  flaresUsed = false;    // the left trigger is the flares' (not XRE's power)
    float haptic[2] = { };       // 0 left, 1 right
  };

  /// The small weapons HUD: 5 lines (0 green, 1 amber, 2 red) and a bar (heat, or the magazine's share)
  struct VrHeliHud {
    std::string lines[5];
    uint32_t    colour[5] = { };
    float       bar = 0.0f;
    bool        barHot = false;
    // 05/12 B2: what the game's HUD shows
    uint32_t    model = 0;
    int         slot = 0;
    float       heading = 0.0f, pitch = 0.0f, bank = 0.0f, altitude = 0.0f;
    float       collective = 0.0f, stickPitch = 0.0f, stickYaw = 0.0f, stickRoll = 0.0f;
    float       hull = 1.0f, heat = 0.0f, flareWait = 0.0f, rockets = 0.0f, rocketReload = 0.0f, cannonReload = 0.0f;
    int         cannonRounds = 0;
    bool        overheated = false, flaresReady = true;
    // 05/12 jet B: the jet's (model 14)
    bool        jet = false, jetHud = true, vtol = false, going = false, boost = false, stall = false, arcade = true;
    float       speed = 0.0f, climb = 0.0f, throttle = 0.0f, lockHeld = 0.0f, gunReload = 0.0f, missileReload = 0.0f;
    int         lock = 0, gunRounds = 0, missiles = 0;
    VrVector3   velocity = { }, nose = { }, target = { };
  };

  /// 05/12 B2: the personal helicopters' own rounds (the projectile hook): moved to XRE's gun place along the sight; then their speed
  bool vrAircraftHeliOwnShot(void* weapon, float& x, float& y, float& z, float& heading, float& pitch);
  void vrAircraftHeliOwnShotMade(void* form, void* made);
  void vrAircraftSetHeliShots(bool own, uint32_t minigun, uint32_t cannon, uint32_t rockets, bool sounds, bool softLandings);
  /// 05/12 B3: the Apache's rockets' blast radius (MissileExplosion's while ours fly), back in time
  void vrAircraftSetHeliBlast(bool on, float radius);
  void vrAircraftHeliTick();
  /// 05/12 guns: our own rounds (Forefront's ballistics, swept hits, the game's round fired at what they meet), the cannon's blast, the sight
  void vrAircraftSetHeliGunSim(bool sim, float spreadMrad, bool drop, float splash, bool impacts, float cannonRadius, float cannonDamage, bool ccip, bool crewSafe);
  bool  vrAircraftHeliGunSimKey();
  int32_t vrAircraftHeliGunSpeedKey();
  void vrAircraftSetHeliGunSpeed(int32_t mode);   // 06/12: 0 Forefront's, 1 fast, 2 instant
  float vrAircraftHeliGunSpreadKey();
  float vrAircraftHeliGunSplashKey();
  float vrAircraftHeliCannonBlastKey();
  bool  vrAircraftHeliRocketShrinkKey();
  /// 05/12 jet B: the personal aircraft's own engine sounds (12/13/14); false = XRE's blades play
  bool vrAircraftEngineSound(bool on, float power, float dt);
  /// 05/12 C: the personal helicopters' own hull (d3d9.vrHeliOwnHull ...), the HUD's size (share) and height (degrees under the sight line)
  void vrAircraftSetHeliHull(bool ownHull, float shotClearance, float enemyHitShare, int32_t hudSize, int32_t hudDrop);
  float vrAircraftHeliHudSize();
  float vrAircraftHeliHudDrop();
  int32_t vrAircraftHeliHudSizeKey();
  int32_t vrAircraftHeliHudDropKey();

  bool vrAircraftHeliArms(const VrHeliArmsIn& in, float dt, VrHeliArmsOut& out);
  bool vrAircraftHeliHud(VrHeliHud& out);
  void vrAircraftHeliHeadLook(const VrVector3& at, const VrVector3& forward);
  bool vrAircraftHeliForceModel();
  void vrAircraftSetHeliWeapons(bool weapons, bool cannonHeadAim, bool hud);

  bool vrAircraftHeliHandPin(uint32_t hand, VrVector3& at);
  bool vrAircraftHeliHandleHeld(uint32_t hand);
  void vrAircraftSetHeliFlight(int32_t flightModel, bool stickFlying, float assist, float hoverComp, int32_t sensitivity, bool invertPitch);
  int32_t vrAircraftHeliFlightModelKey();
  /// 05/12 A2: d3d9.vrHeliAutoLevel (0 off, 1 slow, 2 fast): levelling with the stick let go
  void vrAircraftSetHeliAutoLevel(int32_t level);
  int32_t vrAircraftHeliAutoLevelKey();
  bool vrAircraftHeliStickFlyingKey();
  float vrAircraftHeliSensitivity();
  bool vrAircraftHeliInvertPitch();

  class VrAircraft {

  public:

    enum class Kind : uint32_t { None, P51, Bronco, Vertibird };

    /**
     * \brief Finds the aircraft and whether it is piloted
     * \param [in] gameCamera The game's camera this frame (its height over
     *    the player's feet is the eyes' height over the pilot camera)
     * \param [in] dt Time since the last frame, in seconds
     */
    void update(const VrGameCameraPose& gameCamera, float dt);

    bool piloting() const { return m_piloting; }
    bool cockpit() const { return m_piloting && m_cockpit; }
    Kind kind() const { return m_kind; }

    /// 08/11: walking in the XRE Vertibird's cabin (the script moves him, by W, A, S and D)
    bool vertibirdCabin() const { return m_vertibirdCabin; }

    /// 08/11: the Vertibird: its height over the floor (game units)
    float vertibirdFloor() const;

    /// Its landing: 0 none, 1 and 2 going down, 3 on the ground
    int32_t vertibirdLanding() const;

    /// Its script takes the controls
    bool vertibirdControlsOn() const;

    /** 08/11: on its way out: the pilot still in the seat, the controls off */
    bool vertibirdShuttingDown() const;

    /** 08/11: up from the seat and on foot in the one cabin, no loading: it hovers or stays on the ground */
    bool vertibirdInterior() const;

    /** \returns whether it went: not while it starts, lands or stops */
    bool vertibirdSetInterior(bool on);

    /** Walking in the interior, along the aircraft's right and forward, -1 to 1 */
    void vertibirdWalk(float right, float forward, float dt);

    /** 08/11: sits in this seat, the left or the right, and flies from there */
    void vertibirdSit(bool left);

    /** Turning on foot in the interior, radians, to the right when positive; back as it was in the seat */
    void vertibirdTurn(float angle);

    /** How far under the seat's eyes its floor is (units), for the body standing on it */
    float vertibirdStandingEyes() const;

    /** 12/11: where we are in our cabin, from the right seat's eyes on its axes (units), and whether we stand (not in a seat) */
    bool vertibirdOwnPlace(VrVector3& place, bool& standing) const;

    /** What stands in the cabin: how many (none but in the back made for them), where in the game's world and how far they reach (units);
        its name and use on the HUD; used, as the game's own would be */
    uint32_t vertibirdItemCount() const;
    bool vertibirdItemPoint(uint32_t item, VrVector3& point, float& radius) const;
    std::string vertibirdItemLabel(int32_t item) const;
    void vertibirdItemUse(int32_t item);

    /**
     * \brief 09/11: out of it by its own way, back to the height it was at
     * \param [in] eject He opens his parachute as soon as he is out: asked with vertibirdTakeEject
     */
    void vertibirdJump(bool eject);
    bool vertibirdTakeEject();

    /// 09/11: the passengers that jumped with him, once: out of the mod's list, enabled, restrained: theirs is the parachute's code now
    bool vertibirdTakeJumpers(std::vector<uintptr_t>& jumpers, VrVector3& from);

    /// 09/11: shot down (or out of fuel): its script's crash is running
    bool vertibirdCrashing() const;

    /** 09/11 (user: "a button to stand up and sit"): up beside the seat he is in; into the nearer seat, or from the back the one he was in */
    void vertibirdStandUp();
    void vertibirdSitNearest();

    /** 09/11: on the bed: A to sleep, B up. Which way its legs lie, in the game's world */
    bool vertibirdLying() const;
    void vertibirdGetUp();
    void vertibirdSleep();
    bool vertibirdCanSleep() const;

    /// Starts its script's landing
    void vertibirdLand();

    /// 08/11: where the eyes are and how the cockpit is turned, in the game's axes
    bool vertibirdFrame(VrVector3& eyes, VrVector3& right, VrVector3& forward, VrVector3& up) const;

    /// 09/11: the same for another player's game: the eyes of the right seat, wherever the pilot walked or sat
    bool vertibirdSeatFrame(VrVector3& seat, VrVector3& right, VrVector3& forward, VrVector3& up) const;

    /// 09/11: another player's shot hit us: out of the mod's own health, and down as the mod goes down
    void vertibirdTakeHit(float damage) const;

    /// Our cabin is shown
    bool vertibirdHasCabin() const;

    /// Where a screen of our cabin is, in the game's axes and units: the map's, or the whole panel's face
    bool vertibirdScreen(bool map, VrVector3& centre, VrVector3& normal, VrVector3& side, float& width, float& height) const;
    /// 21/11: the helicopters' gunsight: where XRE's gun's shots go (200 m along its line)
    bool vertibirdGunPoint(VrVector3& point, float dt);
    /// 21/11: the Gazelle's / Alouette's own gauge needles turned from the flight
    void heliNeedles(float dt);
    /// 21/11: the helicopters' third-person view on (its panels not shown then)
    void setVertibirdChase(bool on) { m_vertibirdChaseOn = on; }
    bool vertibirdChaseOn() const { return m_vertibirdChaseOn; }

    /// What its panel shows, but for the radar and the hands
    void vertibirdPanel(VrCabinView& view) const;

    /// Its HUD off or on
    void vertibirdToggleHud();

    /// 08/11 (user: "full control, loops, rolling over, no limits"): flown from here: turned about its own three axes, its
    /// power pushing it along its nose, the left stick along its up; it hovers with no power
    bool vertibirdFree() const { return m_free; }

    /// This frame's sticks, -1 to 1: nose down, to the right, right wing down, up
    void vertibirdSticks(float pitch, float yaw, float roll, float lift);

    /// 05/12 build A: the personal 12/13's cyclic / collective in the hands (false: none taken; the pins cleared when not flying them)
    bool heliStickFlying(const VrHeliHands& in, float dt, VrHeliSticks& out);
    /// 05/12 build A: one step of the personal 12/13's force model (units/s)
    VrVector3 heliForceStep(VrVector3 vUnits, float dt);

    /// Back to level by itself, and going down too
    void vertibirdAssist(bool level, bool down);

    /// What the rotor's sound follows, 0 to 1
    float vertibirdPower() const;

    /// Its boosters run
    bool vertibirdBoosting() const;

    /// Its blades turn: since its controls came on, until it shuts down
    bool vertibirdBlades() const { return m_vertibirdBlades; }

    /**
     * \brief The eyes' base pose in the cockpit
     * \returns \c false unless the cockpit view is piloted
     */
    bool cockpitPose(VrGameCameraPose& pose) const;

    /**
     * \brief The eyes' base pose in the chase view (behind the aircraft, level)
     * \returns \c false unless the chase view is piloted
     */
    bool chasePose(VrGameCameraPose& pose) const;

    /**
     * \brief 22/11: the pilot seat's pose (the cockpit view's eyes), in the P-51's chase view too
     * \returns \c false unless piloted (the cockpit view, or the P-51's chase view with its roll node)
     */
    bool seatPose(VrGameCameraPose& pose) const;

    /**
     * \brief Forgets the aircraft (a game was loaded)
     */
    void forget();

  private:

    uintptr_t m_craft      = 0;
    uintptr_t m_root       = 0;
    uintptr_t m_pilotNode  = 0;
    uintptr_t m_chaseNode  = 0;
    uintptr_t m_rollNode   = 0;
    Kind      m_kind       = Kind::None;
    float     m_scanWait   = 0.0f;
    bool      m_piloting   = false;
    bool      m_cockpit    = false;
    float     m_eyeHeight  = 0.0f;
    bool      m_hasPose    = false;
    VrGameCameraPose m_pose = { };
    VrGameCameraPose m_chase = { };
    VrGameCameraPose m_seat = { };   // 22/11: the pilot seat (the cockpit's eyes) in either view
    bool      m_hasSeat     = false;
    bool      m_hasChase    = false;
    float     m_chaseYaw    = 0.0f;
    bool      m_hasChaseYaw = false;
    VrVector3 m_lastPilot   = { };
    VrVector3 m_lastChase   = { };
    bool      m_hasLastNodes = false;
    bool      m_vertibirdCabin = false;
    bool      m_vertibirdBlades = false;

    bool updateVertibird(const VrGameCameraPose& gameCamera, float dt);
    bool updateFreeFlight(float dt, float* delta);

    bool      m_free = false;
    bool      m_freeBlending = false;
    bool      m_assistLevel = false;
    bool      m_assistDown = false;
    VrVector3 m_freeForward = { 0.0f, 1.0f, 0.0f };
    VrVector3 m_freeUp = { 0.0f, 0.0f, 1.0f };
    VrVector3 m_freeRight = { 1.0f, 0.0f, 0.0f };
    VrVector3 m_chaseAt   = { };   // 21/11: the airplane's place as the chase view follows it (eased)
    bool      m_vertibirdChaseOn = false;
    float     m_freeHeading = 0.0f;
    float     m_stickPitch = 0.0f;
    float     m_stickYaw = 0.0f;
    float     m_stickRoll = 0.0f;
    float     m_stickLift = 0.0f;
    float     m_ratePitch = 0.0f;
    float     m_rateYaw = 0.0f;
    float     m_rateRoll = 0.0f;
    uint32_t  m_freeLogFrames = 0;
    uint32_t  m_freeLogs = 0;

    VrVector3 m_vertibirdLast = { };
    bool      m_vertibirdHasLast = false;
    float     m_vertibirdSpeed = 0.0f;
    float     m_vertibirdClimb = 0.0f;
    bool find();
    bool valid() const;
    bool readNodes(uintptr_t craft);

  };

  /**
   * \brief 09/11: the parked Vertibird's door (the mod's door knob) when a ray from origin along direction meets any part of the parked aircraft within
   *        reach; its distance along it. Null otherwise
   */
  void* vrAircraftParkedTarget(const VrVector3& origin, const VrVector3& direction, float reach, float& along);

  /**
   * \brief 12/11 (user: "inside the cabin, he standing and I getting up, it bugs"): the cabin's walls, the same for the pilot
   *        walking in ours and for a passenger walking in another player's: from (fromX, fromY) to (x, y), kept inside
   *        (units, from the right seat's eyes along its right and forward)
   */
  void vrVertibirdCabinWalls(float fromX, float fromY, float& x, float& y);

  /// 12/11: the eyes standing in the cabin over the right seat's eyes, and its floor under them (units)
  float vrVertibirdCabinStandingEyes();
  float vrVertibirdCabinFloor();

  /// 04/12 (user: New Vegas Drivables' door minigun on ours; vr_door_gun.cpp): our cabin's node (its local frame the right seat's eyes: X right,
  /// Y forward, Z up, units) when it has its walkable back (build_cabin.py --rear, its 'rear_00'), else 0. The door gun is hung on it
  uintptr_t vrAircraftDoorGunCabin();

}
