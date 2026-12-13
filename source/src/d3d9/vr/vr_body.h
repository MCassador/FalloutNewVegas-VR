#pragma once

#include <cstdint>
#include <vector>

#include "vr_game_space.h"
#include "vr_types.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  /**
   * \brief Turns the player's body under the headset on or off (d3d9.vrBody)
   */
  void vrSetBodyEnabled(bool enabled);

  /// 27/10: how far further behind the eyes the body stands (m), to see it looking down
  void vrSetBodyBehind(float metres);

  /// 18/11: the VR menu's "Visão acima do corpo" (metres, -0.10 to 0.40): the eyes this much higher over the drawn body (the standing neck rule's "8 cm under the eyes" plus this; not seated, not lying)
  void vrSetViewAbove(float metres);

  /// 12/11 (d3d9.vrBodyFreeNeck): the head turns freely on the body (70 degrees), which follows the hands and the walk
  void vrSetBodyFreeNeck(bool on);
  /// 01/12 (MODWVR 1.2's full body: "turning the head, his only moves the legs"): the torso's heading by the controller of his solver
  /// (fn 0x108302f0, 0x1083495f..0x10834b11; fnv-re/modwvr12-corpo.md §2.2), no chest twist toward the head. d3d9.vrBodyTurnModwvr (code
  /// default False); the VR menu's Corpo row switches it for the session
  void vrSetBodyTurnModwvr(bool on, const char* by);
  bool vrBodyTurnModwvr();
  /// 06/12: d3d9.vrBodyTurnSnapReset (a jump of the view heading over 45 deg in one frame turns the torso with it)
  void vrSetBodyTurnSnapReset(bool on);
  void vrSetBodyTurnModwvrTune(float hardDeg, float maxDegS, float recentreSec, float recentreDeg, float stopShortDeg);
  /// 01/12 (MODWVR 1.2, stage 2; modwvr12-corpo.md §2.4-2.5): the pelvis and legs behind the torso (35 deg standing / 10 deg walking dead band,
  /// his 0x100647e3), the feet planted standing and stepping when a foot's yaw is (35 - 15 x turnW) deg off (his 0x1008dd93) or it is too far.
  /// Needs d3d9.vrBodyTurnModwvr. d3d9.vrBodyLegSteps (code default False); the VR menu's Corpo row switches it for the session
  void vrSetBodyLegSteps(bool on, const char* by);
  bool vrBodyLegSteps();
  /// 01/12 (user: "on higher or lower ground I see the neck's hole"; MODWVR hangs the body from the headset): on foot, the body's head held at the
  /// neck's place under the eyes every frame (no 0.08 s ease, raised as well as lowered, in a fall too); the legs take the ground's difference.
  /// d3d9.vrBodyNeckLock (code default False); the VR menu's Corpo row switches it for the session
  void vrSetBodyNeckLock(bool on, const char* by);
  bool vrBodyNeckLock();
  /// 02/12 (user: "the legs' delay walking and jumping, the wrong frames"; log 6307: the legs switched between their steps and "turn with the body"
  /// 313 times, the in-air test (the root's vertical speed over 1.5 m/s in ONE frame) flipping on slopes and climbs):
  /// airFilter: in the air from the game's character controller (+0x3F0: 1 jumping at once, 2 in the air after airDelay s), a climb's hold too;
  /// legBlend: the pelvis heading kept across the modes (never set again to the torso's), the legs' drawn heading eased 0.15 s on a mode change,
  ///   the feet's IK faded 0.1 s at a takeoff and a landing;
  /// walkRoot: walking, the legs' heading eased (0.1 s) to the game's own heading, along which its walk animation steps;
  /// stickTurn: the turning stick turns the pelvis heading and the planted feet with the torso (no lag, no step from the stick)
  void vrSetBodyLegsTune(bool airFilter, float airDelay, bool legBlend, bool walkRoot, bool stickTurn);
  /// 02/12: a hand holds the scenery or the climb goes over an edge this frame (vr_climb), for the legs' in-air state
  void vrBodySetClimbing(bool climbing);

  /// 19/11 (MODWVR's): d3d9.vrBodyNoWeaponAnims
  void vrSetBodyNoWeaponAnims(bool on);

  /// 30/11: d3d9.vrBodyChainRest (the Warthog mod's H4W* nodes on the upper body at rest for our drawing on foot)
  void vrSetBodyChainRest(bool on);

  /// 12/11 (d3d9.vrLieNeckDeg, 55): lying down, the view turns this many degrees free of the body; past it the body pivots with the view
  void vrSetBodyLieNeck(float degrees);

  /// 12/11 (d3d9.vrLieCrawlSpeed, m/s, 0.75 by default, 0.2 to 1.5): the flat pace lying down
  void vrSetLieCrawlSpeed(float metresPerSecond);
  float vrLieCrawlSpeed();
  // 12/11: the Pip-Boy open or closing / the wrist option on: the heading is not led by the hands then
  void vrBodySetPipBoy(bool open, bool wrist);

  /**
   * \brief Around the game's first-person pass: the body's root culled during it (the game draws the first-person
   *    model only while the third-person one is culled), shown again after it
   */
  void vrBodyFirstPersonPass(bool begin);

  /**
   * \brief 26/10: a shoulder joint of the body posed for the eyes this frame (world, game units), where the
   *    first-person arm comes out
   * \param [in] side 0 left, 1 right
   */
  bool vrBodyShoulder(uint32_t side, VrVector3& position);

  /// 06/11: whether the game has the player seated (a chair, a bed)
  bool vrBodySeated();

  /// 08/11: seated in an aircraft: the seat's frame, its place the eyes' with the player upright (nullptr: none)
  void vrBodySetPilotSeat(const VrGameCameraPose* seat);

  /// 13/11: the pilot seat is the Titan's cockpit (the legs reclined forward to its floor)
  void vrBodySetPilotSeatTitan(bool titan);

  /// 20/11: seated in the P-51 / Bronco cockpit (its script's actor alpha 0 undone there)
  void vrBodySetPilotSeatPlane(bool plane);
  /// 21/11: seated in the Gazelle / Alouette (their floor is near: the legs forward)
  void vrBodySetPilotSeatHeli(bool heli);
  /// 21/11: the head drawn (the camera outside the body)
  void vrBodySetShowHead(bool show);
  void vrBodySetPlaneSeatParentBound(bool on);

  /// 14/11: the pilot seat is a creature's back (vr_creature_ride.cpp): the legs astride it
  void vrBodySetPilotSeatStraddle(bool straddle);

  /// 13/11: the Titan's seat (m up/forward for the whole seated body; degrees: spine back, thighs up, shins forward)
  void vrBodySetTitanSeat(float up, float forward, float reclineDeg, float thighDeg, float shinDeg);
  /// 20/11: the P-51 / Bronco cockpit's seat (the Stearman's: floor and seat ~70 cm under the eyes)
  void vrBodySetPlaneSeat(float up, float forward, float reclineDeg, float thighDeg, float shinDeg);
  /// 20/11: the aircraft model raised over the eyes (m): the seat goes up with it
  void vrBodySetPlaneLift(float metres);

  /// 13/11: d3d9.vrTitanSeatParentBound (the root's parent's world bound grown to hold the seated body while the eyes draw)
  void vrBodySetSeatParentBound(bool on, bool diag);

  /// 08/11 (user: "walking inside with my normal body"): up from the seat in a cabin the aircraft's script holds him in: the feet on its floor, this high in the
  /// game's units, the legs walking along this way (the game's own animation stands still there), this fast (m/s)
  void vrBodySetStanding(bool on, float floorZ, const VrVector3& way, float speed);

  /// 14/11: standing's on because we ride standing in another player's cabin (our character is 12 m beside his aircraft)
  void vrBodySetStandingRide(bool on);

  /// 14/11 (d3d9.vrNetRideStandFloor, on by default): standing in another player's cabin, the body's root put on its floor
  /// under the eyes, not on our character kept beside his aircraft (it falls between its moves: the body was sent 1.6-7 m low)
  void vrSetBodyRideStandFloor(bool on);

  /// 09/11 (user: "I cannot lie on the bed"): standing's on: on its back instead, its legs this way
  void vrBodySetLying(bool on, const VrVector3& legs);

  /// 10/11: lying down by the right stick: on the back, the legs ahead the way the body faced when it lay down
  void vrBodySetStickLie(bool on);

  /// 10/11: lying down (the arms then come out of the body's shoulders however far from the game's)
  bool vrBodyLying();

  /// 13/11 (d3d9.vrCameraStaleFix, True): the game's first-person camera left pulled toward a stale Camera3rd (a new
  /// game's bed) put back on Camera1st
  void vrSetCameraStaleFix(bool on);

  /// 13/11 (d3d9.vrBedLie, True): in a bed (the game's sleep states, the new game's opening) the body lies on its back along it
  void vrSetBedLie(bool on);

  /// 14/11 (d3d9.vrBodyHideStray, True): a skeleton left far from the player (the downed ragdoll after a revive) is not drawn
  void vrSetBodyHideStray(bool on);
  /// 17/11 (PvP spectate): the eyes away with a teammate: the body not posed by us (the game's downed pose)
  void vrBodySetSpectating(bool on);
  /// 16/11: the game's get-up is being driven after a ragdoll (a revive or a PvP respawn)
  bool vrBodyGetUpActive();
  /// 17/11: the player knocked down now (the game's knock state not 0)
  bool vrBodyPlayerKnocked();
  /// 17/11 (PvP Elimination: left in the third person after a respawn in the freeze): the game's get-up driven again from now
  void vrBodyRetryGetUp(const char* why);

  /// 14/11 (d3d9.vrBodyStrayGetUp, True): a skeleton the ragdoll still holds after a revive (knock state not 0 in first person)
  /// is got up by the game's own knock machine, run on the third-person animation
  void vrSetBodyStrayGetUp(bool on);

  /// 13/11 (d3d9.vrBodyPartsRefresh, True): a change of the body's parts updates their properties, a part faded out is shown
  void vrSetBodyPartsRefresh(bool on);
  /// 06/12 (perf): the body parts' census lines (d3d9.vrBodyPartsCensus, False: 62-87 ms each)
  void vrSetBodyPartsCensus(bool on);

  /// 13/11: called with the game's camera just read; true when this frame's camera was taken from Camera1st
  bool vrStaleCameraFix(bool inGame, bool pipBoy, bool special, float dt, VrVector3& camera);

  /// 13/11: piloting, the movement taken by the Titan's script does not stop the stale camera's fix
  void vrStaleCameraTitan(bool on);

  /// 12/11: how far the body stands from under the eyes' root this frame (cm, flat; the Pip-Boy close diag)
  float vrBodyShiftCm();

  /// 06/11: the game's camera well under its standing height, not sneaking: seated by a script
  void vrBodySetLowCamera(bool low);

  /**
   * \brief The controllers the body's arms reach (world, game units)
   */
  /// 29/10: the player's real shoulders and chest from the headset's body tracking (the game's world)
  struct VrBodyTracked {
    bool      has = false;
    /// Left (0) and right (1): the upper arms' tops
    VrVector3 shoulder[2] = { };
    VrVector3 chest = { };
    /// 10/11: the hips, and (Meta's full body) each leg's hip, knee and ankle, the game's world
    VrVector3 hips = { };
    bool      hasLegs = false;
    VrVector3 legTop[2] = { };
    VrVector3 knee[2] = { };
    VrVector3 ankle[2] = { };
  };

  /**
   * \brief 10/11 (user, prints: his friend's arms behind his head, "it must be 100%"): the body as the player sees his
   *        own, for the other players: its root's place and turn, and the turns of its pelvis, spine, clavicles and legs
   *        (the game's world). Only the hands came before: on the mod's character, turned and placed its own way, a hand
   *        before his chest landed behind its head.
   */
  constexpr uint32_t VrBodySharedBones = 13;

  /// 12/11 (user: "the legs are not in sync now: you fixed the body, but the legs were left"): what poses the legs sent to
  /// the other players (VrBodyShared::legSource), for his copy of us and both games' logs
  enum VrLegSource : uint8_t {
    VrLegsNone = 0, VrLegsAnimation, VrLegsCrouch, VrLegsSneak, VrLegsLying, VrLegsSeated, VrLegsCabin, VrLegsAirborne, VrLegsRaised,
    VrLegsSourceCount
  };

  const char* vrLegSourceName(uint32_t source);

  struct VrBodyShared {
    bool           has = false;
    VrVector3      root = { };
    VrGameRotation turn[VrBodySharedBones];
    // 10/11 (user: "walking, he floats at times"): the pelvis's place too (its height is the animation's, which differs
    // between his game and the copy of him in ours)
    bool           hasPelvis = false;
    VrVector3      pelvis = { };
    // 10/11 (user, a print: his hands over his head, the gun above where he holds it): his body made as tall as he is
    // (VrPlayerBody's scale), so his copy here is too
    float          scale = 1.0f;
    // 10/11 (the review: his copy's legs another length, his feet off the ground): where his feet are
    bool           hasFeet = false;
    VrVector3      foot[2] = { };
    // 12/11 (user: "the legs are not in sync"): what poses the legs now (VrLegSource), and each toe's turn in its foot (his
    // copy's toes were its own walk's)
    uint8_t        legSource = VrLegsNone;
    bool           hasToes = false;
    VrGameRotation toe[2];
  };

  struct VrBodyHands {
    bool           has[2] = { };
    bool           turned[2] = { };
    bool           toElbow[2] = { };
    VrVector3      elbow[2] = { };
    // The body's own hand shown there (else shrunk into the layer's own hand)
    bool           shown[2] = { };
    VrVector3      position[2] = { };
    VrGameRotation rotation[2] = { };
  };

  /**
   * \brief The player's own body seen under the headset
   *
   * 26/10 (user: the body IK, as Tainted Grail VR, Titanfall 2 VR, Quake VR:
   * UNLEASHED). The game keeps animating the player's third-person skeleton
   * in first person (the walk, the idle), only culling it. Its root is shown
   * and posed after the game's animation, for the eyes only:
   *
   * - as Quake VR's avatar: the neck's top is fixed 8 cm behind and 8 cm
   *   below the eyes (in the head's axes) and the hips straight under it,
   *   so the body is always centred under the camera; it goes down to the
   *   eyes (never up), bending forward up to 25 degrees, the knees bending
   *   to keep the feet where they stand still;
   * - its heading: the head's and the hands' (when they are ahead), within
   *   70 degrees of the head, past an 8 degree dead zone;
   * - its arms reach the controllers (two bones, the elbow down, out and
   *   back, the shoulder going 8 cm towards the hand, the arm stretching
   *   1.2 times), the body's hands shrunk into the layer's own hands;
   * - its face and what is worn on the head are not drawn (the head bone
   *   is left alone: the game's first-person camera hangs from it).
   *
   * Everything is put back as the game had it once the eyes are drawn
   * (restore), so the game's own logic never sees the posed body: the
   * layer's hands, weapons and reloads stay exactly as they were.
   *
   * Only used on the game's main thread.
   */
  class VrPlayerBody {

  public:

    /**
     * \param [in] active Shown this frame (in game, first person, not
     *    piloting nor dead)
     * \param [in] eyes The eyes in the game's world, in game units
     * \param [in] look The head's forward
     * \param [in] up The head's up
     * \param [in] hands The controllers, in the game's world
     * \param [in] dt Time since the last frame, in seconds
     */
    void update(bool active, const VrVector3& eyes, const VrVector3& look, const VrVector3& up,
      const VrBodyHands& hands, float dt, const VrBodyTracked* tracked = nullptr);

    /**
     * \brief Puts the skeleton back as the game had it (after the eyes are drawn)
     */
    void restore();

    /**
     * \brief 10/11: the body as posed this frame (between update and restore), for the other players; false when not shown
     */
    bool share(VrBodyShared& out) const;

    /**
     * \brief Forgets the body (a game was loaded)
     */
    void forget();

    // 17/11 (MODWVR 1.1.6's bone-anchored holsters): the bones the holsters follow, as posed now (call captureAnchors after update). anchor: 0 pelvis, 1 chest,
    // 2 left thigh, 3 right thigh, 4 left shin, 5 right shin, 6 left upper arm, 7 right upper arm, 8 left forearm, 9 right forearm; anchorWorld gives the bone's world
    // rotation (its columns the bone's axes) and place, false when it was not posed this frame
    void captureAnchors();
    bool anchorWorld(uint32_t anchor, VrGameRotation& rot, VrVector3& at) const;

    // 18/11 (fnvvr\holsters8-body.json, the holster editor's "real body"; only reads, call right after update as captureAnchors): the drawn body's joints as posed now:
    // 0 head, 1 neck, 2 spine, 3 spine1, 4 left upper arm (shoulder), 5 right upper arm, 6 left forearm (elbow), 7 right forearm, 8 left hand (wrist), 9 right hand,
    // 10 left thigh (hip), 11 right thigh, 12 left calf (knee), 13 right calf, 14 left foot (ankle), 15 right foot: world rotation, place and world scale; false when not posed
    static constexpr uint32_t JointCount = 16;
    bool jointWorld(uint32_t joint, VrGameRotation& rot, VrVector3& at, float& scale) const;
    /// 22/11 (MODWVR 1.1.7's self-hit, vr_self_hit.cpp): the node of a joint of jointWorld's (0 when not posed this frame)
    uintptr_t jointNode(uint32_t joint) const;
    // 18/11: the game's ground under the player (its reference's place) and the body root's world scale (the character's scale x the body's own); false when not posed
    bool groundWorld(VrVector3& at, float& scale) const;

  private:

    enum Bone : uint32_t {
      Pelvis, Spine, Spine1, Spine2, Neck, Head,
      LeftUpperArm, RightUpperArm, LeftForearm, RightForearm, LeftHand, RightHand,
      LeftThigh, LeftCalf, LeftFoot, RightThigh, RightCalf, RightFoot,
      BoneCount
    };

    struct Saved {
      uintptr_t      node = 0;
      VrGameRotation rotation;
      VrVector3      translation = { };
      float          scale = 1.0f;
      uint32_t       flags = 0;
    };

    uintptr_t m_root    = 0;
    uintptr_t m_bones[BoneCount] = { };
    struct AnchorCache { bool valid = false; VrGameRotation rot; VrVector3 at = { }; };
    AnchorCache m_anchors[10];
    std::vector<uintptr_t> m_headWear;
    std::vector<Saved>     m_saved;
    /// 26/10: the skeleton's collision objects (the ragdoll's), let go of while the body is posed
    std::vector<std::pair<uintptr_t, uintptr_t>> m_collisions;
    bool      m_shown   = false;
    bool      m_hasYaw  = false;
    // 29/10: the heading last from the body tracking
    bool      m_wasTracked = false;
    float     m_yaw     = 0.0f;
    // 12/11 (user: the head turned to look at a shoulder pulled the body aside): the free neck's heading spring (rad/s), how
    // long the head has been past the neck's reach (s), the root's flat velocity smoothed (game units/s), and the turns
    // counted for the log (their count, the most turned in one frame in radians, since when, turning now)
    float     m_yawVel     = 0.0f;
    float     m_neckOver   = 0.0f;
    VrVector3 m_moveVel    = { };
    uint32_t  m_turnCount  = 0;
    float     m_turnMax    = 0.0f;
    float     m_turnLogT   = 0.0f;
    bool      m_turning    = false;
    bool      m_pipHold    = false;
    float     m_drop    = 0.0f;
    float     m_seat    = 0.0f;
    // 12/11: in the air this frame (VrLegsAirborne)
    bool      m_airborne = false;
    // 07/11: lying down (0 standing to 1 lying), on its back, the way its legs go (game world, level)
    float     m_lie       = 0.0f;
    bool      m_lieSupine = true;
    bool      m_hasLieDir = false;
    bool      m_wasLying  = false;
    VrVector3 m_lieDir    = { };
    // 10/11 (user: lying "exactly as MODWVR"): its lying mode (fnv-re/modwvr-exato-corpo-rastreado.md §3.4, §8): the
    // standing eyes (m), mode B and its arming time, the body's axis from the feet to the head F, the chest's front A,
    // the roll (radians: 0 face down, pi/2 on the side, pi face up), the axis locked, its disagreement's time
    float     m_standEyes = 0.0f;
    bool      m_lieB      = false;
    float     m_lieArm    = 0.0f;
    VrVector3 m_lieF      = { 0.0f, 1.0f, 0.0f };
    VrVector3 m_lieA      = { 0.0f, 0.0f, 1.0f };
    float     m_lieRoll   = 3.1415927f;
    bool      m_lieLocked = false;
    float     m_lieOffFor = 0.0f;
    // 08/11: raised to the eyes (swimming: the eyes far above the game's head, the feet under the water)
    bool      m_raised    = false;
    // 12/11 (user: the legs shake looking down): the standing legs' IK latched with hysteresis, the land under each foot
    // smoothed, and the switches counted for the log
    bool      m_legsIk       = false;
    bool      m_landHas      = false;
    float     m_land[2]      = { };
    bool      m_legsIkOld    = false;
    uint32_t  m_legSwitches  = 0;
    uint32_t  m_legOldSwitches = 0;
    float     m_legLogT      = 0.0f;
    VrVector3 m_lastRoot = { };
    VrVector3 m_lastNativeHead = { };
    // 02/11 (user: a hat worn, a piece of it seen at the top of the view): the head bone's turn against the body's
    // heading as the game poses it, laid on the real head's
    VrGameRotation m_headInBody;
    bool           m_hasHeadInBody = false;
    bool           m_loggedHat     = false;
    // 02/11: the hat worn (a root child named "Hat"), shown at the real head; the head's own meshes hidden by what
    // they are skinned to (not by name)
    uintptr_t      m_hat           = 0;
    uint32_t       m_hatLogs       = 0;
    // 27/10: the player's standing eyes and the game's head at their highest yet (m), the body scaled to them
    float     m_tallEyes = 0.0f;
    // 28/10: the standing eyes over the feet, counted per centimetre from 1.3 m
    static constexpr uint32_t EyesBins = 65;
    uint32_t  m_eyesCount[EyesBins] = { };
    float     m_tallHead = 0.0f;
    float     m_scale    = 1.0f;
    float     m_logWait = 0.0f;
    uint32_t  m_missingLogs = 0;

    bool resolve(uintptr_t root);
    void save(uintptr_t node);

  };

  /// 05/11: around the first-person model's drawing: with nothing worn, its chest and legs out of the eyes' way
  void vrBodyNakedFirstPerson(bool begin);

  /**
   * \brief 09/11 (user, co-op: "each one seeing the other's hand moving"): another player's headset and controllers,
   *        in our game's world (already moved onto his character here)
   */
  struct VrRemotePose {
    VrVector3      eyes = { };
    VrVector3      look = { 0.0f, 1.0f, 0.0f };
    VrVector3      up   = { 0.0f, 0.0f, 1.0f };
    bool           has[2] = { };
    bool           turned[2] = { };
    VrVector3      hand[2] = { };
    VrGameRotation turn[2];
    // 10/11: his own body as he sees it (VrBodyShared), its root already moved onto his character here
    bool           body = false;
    VrVector3      bodyRoot = { };
    VrGameRotation bodyTurn[VrBodySharedBones];
    // 10/11: his pelvis where his is (VrBodyShared::pelvis)
    bool           hasPelvis = false;
    VrVector3      bodyPelvis = { };
    // 10/11: his body's scale (VrBodyShared::scale)
    float          bodyScale = 1.0f;
    // 10/11: where his feet are (VrBodyShared::foot): his copy's legs reach them
    bool           hasFeet = false;
    VrVector3      footAt[2] = { };
    // 10/11 (his log: riding without his body, his co-op character 12 m aside with its arms stretched 24 times to the
    // seat): no body of his, his character's root put here (under his eyes), turned as he looks
    bool           placeRoot = false;
    VrVector3      rootAt = { };
    // 10/11: the muzzle of the weapon in his hand and the way it points (his shots here leave from there)
    bool           aim = false;
    VrVector3      muzzle = { };
    VrVector3      aimWay = { };
    // 10/11 (user, co-op: "everything as I see it"): each hand's finger curls (0 open, 1 closed)
    bool           curled[2] = { };
    VrFingerCurls  curls[2] = { };
    // 10/11 (user, co-op: "if he holds the gun with both hands, show it"): his gun as he holds it, in his right wrist's
    // axes (his character's own gun hangs from its hand as the game animates it, pointing elsewhere); held with both
    // hands, his left hand on it
    bool           weapon = false;
    bool           twoHanded = false;
    // 10/11 (co-op: holding the other player): each hand's grip pressed, the hand free (no gun in it, not on the gun)
    bool           gripped[2] = { };
    VrGameRotation weaponTurn;
    VrVector3      weaponAt = { };
    // 17/11 (user: "see my friend perfectly"; NetVersion 29): what his hand holds besides the gun in his right hand, as a model copy: 1 his gun in his LEFT
    // hand, 2 the item pulled to eat / drink / use, 3 a magazine, 4 the flag. Its model's path (the game's) and its frame in that hand's sent pose
    uint8_t        propKind = 0;
    uint8_t        propHand = 0;
    /// the part of that model only (a magazine: 16 bits of its node's name's hash), 0 the whole model
    uint16_t       propPart = 0;
    VrGameRotation propTurn;
    VrVector3      propAt = { };
    char           propPath[48] = { };
    // 17/11 (user: the other player sees our second gun, MODWVR 1.1.6's dual wield): its form, the hand it is in and its model's frame in that
    // hand's sent pose (hand[], turn[]): its axes as columns, its origin
    /// 17/11: his spawn protection is on (PosePacket::offFlags & 4)
    bool           protect = false;
    bool           offhand = false;
    uint8_t        offHand = 0;
    uint32_t       offForm = 0;
    int16_t        offRounds = 0;
    VrGameRotation offTurn;
    VrVector3      offAt = { };
    // 10/11 (user: "he does not hold it with both hands right"): his left hand as drawn on his gun, in the gun's axes
    bool           leftOnGun = false;
    VrGameRotation leftGunTurn;
    VrVector3      leftGunAt = { };
    // 11/11: his Pip-Boy open, and his own Pip-Boy light on
    bool           pipBoy = false;
    bool           pipLight = false;
    // 12/11 (user, co-op: "the place I set, for my friend too"): his Pip-Boy as he has it (VrPipBoyShare): 0 not sent (an
    // older FNVVR), 1 on the wrist (pipAdjusted: his own place, pipAt/pipTurn), 2 in his left hand, 3 on his hip; the
    // model's key's hash (applied only on the same model here)
    uint8_t        pipMode = 0;
    bool           pipAdjusted = false;
    // 13/11: held, pipAt / pipTurn in his sent left hand pose's frame (hand[0], turn[0])
    bool           pipHandFrame = false;
    uint32_t       pipKey = 0;
    VrVector3      pipAt = { };
    VrGameRotation pipTurn;
    // 12/11 (user: "the legs are not in sync now: you fixed the body, but the legs were left"): his legs' extra (an FNVVR of
    // 12/11 on; his thighs, calves and feet come with his body, bodyTurn): what poses them in his game (VrLegSource), his
    // toes' turns in his feet; in an aircraft (riding or piloting: his legs as his seat has them, not put on our ground)
    bool           legs = false;
    uint8_t        legSource = VrLegsNone;
    bool           hasToes = false;
    VrGameRotation toe[2];
    bool           inCraft = false;
  };

  /// 12/11 (user: "the legs are not in sync"): what the other players' legs became since the last call (vr_net logs it each
  /// second)
  struct VrRemoteLegStats {
    uint32_t frames     = 0;     ///< posed with his body: his legs from his game's bones (thighs, calves, feet)
    uint32_t withToes   = 0;     ///< his toes too
    uint32_t walkFrames = 0;     ///< no body of his: his character's own walk
    uint32_t feetMoved  = 0;     ///< feet put on our ground (his under it)
    float    movedSum   = 0.0f;  ///< m
    float    movedMost  = 0.0f;
    uint32_t feetKept   = 0;     ///< our ground there too far over his foot: left as his game has it
    float    keptMost   = 0.0f;
    uint32_t bent       = 0;     ///< legs bent to reach a moved foot (the knee his way)
    uint32_t leftAlone  = 0;     ///< seated, lying, his cabin, an aircraft: not put on our ground
  };

  void vrRemoteLegStatsTake(VrRemoteLegStats& out);

  /**
   * \brief 09/11: another player's character (New Vegas Co-op's) posed for our eyes: its arms reach his hands, its head
   *        turned as his headset; put back by vrRemoteBodyRestore once the eyes are drawn, so the game and the mod
   *        never see it. Only on the game's main thread.
   */
  void vrRemoteBodyPose(uintptr_t actor, const VrRemotePose& pose);

  /// 13/11 (d3d9.vrNetRemotePipFix): his held Pip-Boy in his sent hand's frame, his forearm's full sleeve shown when his
  /// Pip-Boy is off the wrist; a seated (riding / piloting) body's eyes let lean further from it before they are brought back
  void vrBodyRemotePipFix(bool on);
  /// 13/11 (d3d9.vrNetRideFix): his body seated in an aircraft (riding, piloting): his eyes may lean 75 cm from it (45 on foot)
  void vrBodyRideFix(bool on);
  /// 18/11 (d3d9.vrNetRemoteGunAsHeld, True): his right hand drawn as heard and his gun where he sent it (not his hand turned
  /// onto our copy's grip: 13-60 degrees off his real hand in logs-1811)
  void vrBodyRemoteGunAsHeld(bool on);

  /// 09/11: the other players' characters back as the game posed them
  void vrRemoteBodyRestore();

  // 11/11: our body in an aircraft's pilot seat now
  bool vrBodyInPilotSeat();
  /// 30/11: the third-person skeleton away from the player (the stray test; the body hidden)
  bool vrBodySkeletonAway();

  /// 30/11 (diagnostic): the head's yaw off the drawn body's heading (radians, the game's sign), as the last update left it
  void  vrBodyNoteYawOff(float off);
  float vrBodyYawOffHead();

  // 11/11: another player's character drawn as nothing this frame (shrunk at its root; put back by vrRemoteBodyRestore),
  // as when he pilots his Titan; false when it is not drawn now
  bool vrRemoteBodyHideWhole(uintptr_t actor);

  /// 09/11: a game was loaded: their bones found again
  void vrRemoteBodyForget();

  /// 10/11: a bone's name as a number (FNV-1a), the same in both games
  uint32_t vrBoneNameHash(const char* name);

  /**
   * \brief 10/11 (user: "NPCs bone by bone", what happens to one in my game or his "at the same time"): an NPC's
   *        physical bones (those with a collision object: his ragdoll's), parents first, as they are now (world)
   * \returns How many were read (at most \p most)
   */
  uint32_t vrNpcBonesRead(uintptr_t actor, uint32_t most, uint32_t* hashes, VrGameRotation* turns, VrVector3* places);

  /**
   * \brief 10/11: an NPC drawn here as the other player's game has him (each bone by its name's number), for our eyes
   *        only, put back with vrRemoteBodyRestore. Only on the game's main thread.
   */
  void vrRemoteNpcPose(uintptr_t actor, uint32_t count, const uint32_t* hashes, const VrGameRotation* turns, const VrVector3* places,
                       float weight = 1.0f);

}
