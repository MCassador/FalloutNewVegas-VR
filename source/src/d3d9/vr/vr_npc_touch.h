#pragma once

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 27/10 (user: physics on the NPCs as Skyrim VR's PLANCK: touch them, push them, take them by the clothes)
   *
   * New Vegas has no active ragdoll on the living, so the touch is the hands' against the bones of the actors near
   * them, each frame after the game animated them and before they are drawn:
   * - a hand in a living actor's head, chest, arm or leg turns that bone away from it, as much as it went in, and the
   *   bone springs back once the hand is out; the hand itself stops on him (PhysicalCollisionVR);
   * - a hand coming in fast (a shove) pushes the actor away with the game's PushActorAway, harder the faster it came;
   * - the grip held with the hand on a part takes it: its bones turn towards the hand (he is never moved: SetPos on
   *   him crashed in Havok);
   * - a melee weapon stops on him too, but swung (it hits); thrust in point first, it goes in and stays in, sliding in
   *   and out against the wound, until pulled out (ImmersiveWeaponPenetrationVR).
   * Off in the Titan and the aircraft. d3d9.vrNpcTouch turns it off.
   */
  void vrNpcTouchConfigure(bool enabled);

  /// 04/11: d3d9.vrNpcDragWalk: one held and dragged is given the game's walk
  void vrNpcTouchDragWalk(bool enabled);

  /// 22/11: d3d9.vrNpcHeldFreeze (one held shown still as taken, not walked), d3d9.vrNpcHeldKeepOut (kept out of the player's eyes
  /// and body), d3d9.vrNpcHeldHeadApart (his feet from the head across, m), d3d9.vrNpcHeldEyeSkin / vrNpcHeldBodySkin (m)
  void vrNpcTouchHeldStill(bool freeze, bool keepOut, float headApart, float eyeSkin, float bodySkin);

  /// 04/11: d3d9.vrDeathReactions: how those who die near go down (the ideas of MadAce's Ragdolls mod)
  void vrNpcTouchDeathReactions(bool enabled);

  /// 04/11: a hit on him, as the game dealt it: where, the limb, its health damage, the weapon, by a projectile or not
  void vrNpcTouchNoteHit(uintptr_t actor, const VrVector3& at, int32_t limb, float damage, const uint8_t* weapon, bool projectile, const VrVector3& way);

  /// 04/11: where a blow coming this way meets his skin: the nearest part of his skeleton, the point of its surface
  /// facing the blow and that part's bone; false for one without a person's skeleton
  bool vrNpcTouchSkinFacing(uintptr_t actor, const VrVector3& at, const VrVector3& way, VrVector3& skin, uintptr_t& bone);

  /// 19/11 (MODWVR's [Stab]): d3d9.vrEasyStab: the blade goes in from 0.5 m/s within 50 degrees (was 0.8 / 35)
  void vrNpcTouchEasyStab(bool enabled);

  /// 19/11 (MODWVR's fTug): d3d9.vrStabTug: a blade pulled out fast tugs him towards the hand
  void vrNpcTouchStabTug(bool enabled);

  /// 06/12 (user: "my mod used to have the knives sticking in the body"; d3d9.vrStabStickCm): a blade in a wound comes out only once the hand
  /// is pulled this far (cm) past where it holds; before, it stays at its depth (0 = as before: out with the hand's first 1.5 cm)
  void vrNpcTouchStabStick(float cm);

  /// 19/11: d3d9.vrStabDepthHaptic: the blade in a wound buzzes the hand by its depth (vr_stereo_renderer)
  void vrSetStabDepthHaptic(bool enabled);
  bool vrStabDepthHapticOn();

  /// 04/11: d3d9.vrNailPins: what a Pins Limbs shot kills stays nailed to what is behind him
  void vrNpcTouchNailPins(bool enabled);

  /// 27/10: one hand, in the game's world
  struct VrNpcTouchHand {
    bool      tracked = false;
    bool      grip    = false;
    VrVector3 palm    = { };
    VrVector3 fingers = { };
    // The right hand's melee weapon
    bool      armed   = false;
    VrVector3 bladeBase = { };
    VrVector3 bladeTip  = { };
    // 28/10: it holds something with the physics grab (not pushed out of it)
    bool      holding = false;
    // 30/10: the way its palm faces (a unit vector), or nought
    VrVector3 palmNormal = { };
    // 19/11 (dual melee): the left hand's second melee weapon (its form, TESObjectWEAP*, and type) when it is armed
    const void* form     = nullptr;
    int32_t   formType   = -1;
  };

  struct VrNpcTouchResult {
    // How far each hand is moved, not to go into the NPCs (game units)
    bool      moved[2] = { };
    VrVector3 shift[2] = { };
    // The blade went into one: where it was and is (hit with the weapon's damage)
    bool      stabbed  = false;
    VrVector3 stabFrom[2] = { };
    VrVector3 stabTo[2]   = { };
    // The blade in a wound: how much it slides this frame (0 to 1)
    float     sliding  = 0.0f;
    // 19/11: the blade in a wound: how deep it is now (m; 0 none)
    float     depth    = 0.0f;
    // 19/11 (dual melee): the same for the left hand's second melee weapon
    bool      leftStabbed = false;
    VrVector3 leftStabFrom[2] = { };
    VrVector3 leftStabTo[2]   = { };
    float     leftSliding = 0.0f;
    float     leftDepth   = 0.0f;
    // 30/10: a hand holding someone turned, its palm from this way to this one (unit vectors, the game's world)
    bool      turned[2] = { };
    VrVector3 palmFrom[2] = { };
    VrVector3 palmTo[2]   = { };
  };

  /**
   * \brief Each frame, before the hands are placed
   */
  void vrNpcTouchUpdate(const VrNpcTouchHand hands[2], float dt, VrNpcTouchResult& result);

  /// 28/10: a melee blow at an actor (where, the way it went, how far it turns the part, radians), given to the part
  /// it hit the next time he is seen
  void vrNpcTouchKick(uintptr_t actor, const VrVector3& at, const VrVector3& way, float angle);

  /**
   * \brief 28/10: a blunt weapon's blow (its tip's speed in m/s, its mass in kg): its ragdoll given the momentum if he
   *    dies of it or lies dead, and the weapon stopped on the skin a moment (the impact)
   */
  /**
   * \brief 30/10: a heavy blow knocks him down (the game's PushActorAway, from its main loop), \p share of the
   *    hardest
   */
  void vrNpcTouchKnockDown(uintptr_t actor, float share);

  /// 30/10: a blow at one knocked down or getting up knocks him down again (Blade & Sorcery's)
  void vrNpcTouchHitWhileDown(uintptr_t actor);

  /// 30/10: whether a point on a person is on his neck (nearest his neck's part)
  bool vrNpcTouchNeckAt(uintptr_t actor, const VrVector3& at);

  /// 30/10: he dies now (from the main loop), let go of first
  void vrNpcTouchKillNow(uintptr_t actor);

  /// 30/10: a blow staggers him: he slides this far (m) along its way (across), quickly then slower
  void vrNpcTouchStagger(uintptr_t actor, const VrVector3& way, float distance, const VrVector3& where);

  void vrNpcTouchBlow(uintptr_t actor, const VrVector3& at, const VrVector3& way, float speed, float mass);

  /// 28/10: the bones turned this frame given their own local turns back, once the frame is drawn
  void vrNpcTouchRestore();

  /// 28/10: a hand's grip as the physics grab is to see it: let go a moment after a cut, then pressed again (it takes
  /// the cut off part then)
  bool vrNpcTouchGripForGrab(uint32_t hand, bool grip, bool holding);

  /// 28/10: after a cut, the body (hkpRigidBody) of the part cut off for the hand that held him, or nullptr
  void* vrNpcTouchCutBody(uint32_t hand);

  /// 02/11: the skin point (in the world) a hand held a person by as he died, to go on holding him there
  bool vrNpcTouchKeptPoint(uint32_t hand, VrVector3& world);

  /// 02/11: what each hand's physics grab holds (form ids, 0 for nothing): a body held is not cut
  void vrNpcTouchSetHandHolds(uint32_t left, uint32_t right);

  /// 10/11: where the player's head is in the world (the VR body is drawn under it), or null: one held is kept out of it
  void vrNpcTouchSetHead(const VrVector3* head);

  /// 02/11: the body a hand goes on holding after his death given up (its point found wrong)
  void vrNpcTouchForgetKept(uint32_t hand);

  /// 02/11: the fingers the hold editor gave the place a hand held a person by as he died, blended into \p curls
  /// (five, thumb first) while that hand holds his body (\p heldRef); false if none
  bool vrNpcTouchKeptCurls(uint32_t hand, uint32_t heldRef, float* curls);

  /// 31/10: whether the last part found at the blade's tip (vrNpcTouchCutPartAt) is a whole dead body's
  bool vrNpcTouchLastPartWhole();

  /// 28/10: the blade is in someone's wound: him and the bone it is in
  bool vrNpcTouchBladeIn(uintptr_t& actor, uintptr_t& bone);

  /// 28/10: the first body (anyone's, a person's part or a creature's bone) a segment goes into: him, the bone, where
  bool vrNpcTouchSegmentHit(const VrVector3& from, const VrVector3& to, uintptr_t& actor, uintptr_t& bone, VrVector3& at,
    uintptr_t preferred = 0);

  /// 28/10: the body's part (anyone's) nearest a ray's way, within this angle (radians) and range (m), not behind the
  /// world: the point on it
  bool vrNpcTouchAimAssist(const VrVector3& origin, const VrVector3& way, float within, float range, VrVector3& at,
    uintptr_t& bone);

  /// 28/10: anyone's (dead too, creatures too) body within this of a point (m)
  bool vrNpcTouchAnyoneNear(const VrVector3& from, float within);

  /// 28/10: the blade in the wound let go of (left in him)
  void vrNpcTouchLetBladeGo();

  /// 28/10: a reference's ragdoll's moving bodies (at most \p most), their count
  uint32_t vrNpcTouchRagdollBodies(void* reference, void** bodies, uint32_t most);

  /// 28/10: the nearest standing, living person's head or chest to a point (across, not counting the height) within
  /// this far (m), or false
  bool vrNpcTouchNearestPerson(const VrVector3& from, float within, VrVector3& at);

  /// 28/10: the player's and the people near him character controllers narrower while someone is near (as PLANCK's),
  /// back to the game's when not active or no one is near
  void vrNpcTouchCloseQuarters(bool active);

  /// 28/10: how far a point (game units) is out of the people's skin near and the part cut off (below nought inside)
  float vrNpcTouchSurfaceDistance(const VrVector3& point);

  /// 28/10: the limb a blade struck at this point cuts off (the game's numbers: 1 the head, 3 to 6 the arms, 7 to
  /// 12 the legs), or -1 (the trunk, the hands: a blow)
  int32_t vrNpcTouchCutLimbAt(uintptr_t actor, const VrVector3& at);

  /// 28/10: whether he has a person's skeleton (the spine, the neck, the head and both arms)
  bool vrNpcTouchIsPerson(uintptr_t actor);

  /// 28/10: if a body is one of the part cut off's, its heaviest (the head's) and the others (at most 6), or false
  bool vrNpcTouchCutPartBodies(void* body, void*& heaviest, void** others, uint32_t& otherCount);

  /// 28/10: the body (hkpRigidBody) of the part cut off this point is in, or nullptr
  void* vrNpcTouchCutPartAt(const VrVector3& point);

  /// 28/10: whether he is dead
  bool vrNpcTouchIsDead(uintptr_t actor);

  /// 11/11 (co-op: a part the other game blew up came out cut off here): the game's next dismember of this limb (0x008B51B0,
  /// called at once, not queued) made certain to blow it up (explode) or cut it off, as the knife's; the body parts' data given
  /// back by vrNpcTouchUnforceCut right after it. False if his body part data was not found
  bool vrNpcTouchForceCut(uintptr_t actor, int32_t limb, bool explode);
  void vrNpcTouchUnforceCut();

  /// 28/10: a blade blow struck this limb of his: if it kills him (within a moment), the limb is cut off
  void vrNpcTouchCutIfKilled(uintptr_t actor, int32_t limb, const VrVector3& at);

  /// 28/10: whether a blow may cut a part off him: held by a hand, or dead (a corpse's parts cut off one by one)
  bool vrNpcTouchCanCut(uintptr_t actor);

  /// 28/10: whether a hand holds this actor
  bool vrNpcTouchHoldsActor(uintptr_t actor);

  /**
   * \brief 28/10: cuts a living actor's limb off (the game's dismemberment, he is killed by the player), letting him
   *    go first; the limb as GetKillingBlowLimb numbers them (1 the head, 3 to 6 the arms, 7 to 12 the legs)
   */
  /// 10/11: false when nothing was cut (the blow then the game's hit)
  bool vrNpcTouchSever(uintptr_t actor, int32_t limb, const VrVector3& at);

  /// 28/10: as vrNpcTouchSever, the part blown up (the game's gore) instead of cut off
  void vrNpcTouchBlowUp(uintptr_t actor, int32_t limb, const VrVector3& at);

  /// 27/10: whether a hand holds an actor (its grip is then not the game's grab)
  bool vrNpcTouchHolds(uint32_t hand);

  /// 06/12 (dashboard 'Pose do NPC igual nos dois olhos'; d3d9.vrNpcEyePoseCheck): called at each eye's first-person placement with the
  /// frame's number: the head and right hand bones of up to 4 people within 12 m sampled at the first eye, compared at the second;
  /// 'VR: Stats npc_eyes:' every 5 s
  void vrNpcEyePoseSample(uint64_t frame);
  void vrNpcEyePoseConfigure(bool enabled);

  /// 26/11: the person (not a creature) a hand holds now, 0 if none (vr_npc_voice reads it)
  uintptr_t vrNpcTouchHeldPerson(uint32_t hand);

  /// 26/11 (d3d9.vrLimbRip, LIME's two-hand limb rip re-implemented): options, read by vr_system
  void vrLimbRipConfigure(bool enabled, bool living, float apart, float yankSpeed);

  /// 26/11: each frame after vrNpcTouchUpdate: corpseIds = the physics grab's held reference per hand (0 none)
  void vrNpcTouchRipUpdate(const VrNpcTouchHand hands[2], const uint32_t corpseIds[2], float dt);

  /// 26/11: the physics grab's hand must let go now (a corpse's part about to be torn off)
  bool vrNpcTouchRipReleases(uint32_t hand);

  /// 18/11: let go of this creature (the creature ride starts): a hand holding it lets it go at the next update
  void vrNpcTouchReleaseCreature(uintptr_t actor);

  /// 02/11: the hand holds an actor, or let go of one a moment ago (its fist does not punch then)
  bool vrNpcTouchJustHeld(uint32_t hand);

  /**
   * \brief 31/10 (user: adjust where the hand holds an NPC's head, neck, arm, hand, legs, and keep it): with the
   *    editor on, a hand holding someone has its place on the part moved by the other hand's grip (dragged), A picks
   *    a finger, the right stick curls it, B puts the automatic place back; kept per part (fnvvr\hold_adjust.txt)
   *    and used on every NPC taken by that part
   */
  void vrNpcTouchSetHoldEdit(bool editing);

  /// The editor's controls this frame: each hand's grip, A, B, the right stick (up/down), the frame's time
  void vrNpcTouchHoldEditInput(const bool grip[2], bool next, bool reset, float stick, float dt);

  /// The editor is on and a hand holds someone (its controls are taken from the game)
  bool vrNpcTouchEditsHold();

  /// 31/10: whether the hold editor is on (someone held or not)
  bool vrNpcTouchHoldEditOn();

  /// A hand holding someone: its fingers' curls (the player's for that part, else these)
  void vrNpcTouchHeldCurls(uint32_t hand, float* curls);

}
