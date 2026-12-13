#pragma once

#include <cstdint>

#include "vr_game_space.h"
#include "vr_melee.h"

namespace dxvk {

  class VrPlayerBody;

  /**
   * \brief 22/11 (MODWVR 1.1.7): our own shots and blades hurt our own body, a shot of ours into our own head kills at once, and
   *    our body takes the hits' gore
   *
   * The body is the one drawn under the headset (VrPlayerBody, posed for the eyes), as capsules taken right after each pose, and
   * the head from the headset. A shot of ours is cast once as it is made, 3 m along its line, against them: it must come into one
   * from outside (as MODWVR's 0x103d91d0), the gun's hand and a hand on the gun are never hit, the head is taken when it is met
   * within 25 cm after another part. A blade's sweep (vr_melee_swing) is cast the same way, the hand or hands holding it never hit.
   * What met us is dealt on the game's main loop: a shot by the game's Projectile::CombatHit (0x9C30D0) on us, a blow by
   * Actor::CombatHit (0x899CB0) on us; Actor::HitMe (its call at 0x89A738) gets the part met, the place, the way, the limb damage
   * (x fCombatPlayerLimbDamageMult, x the weapon's) and, for a gun, the part's multiplier; a shot's head: 100000 health damage.
   * d3d9.vrSelfHit (True), d3d9.vrSelfGore (True); log lines 'VR: Self-hit:' and 'VR: Self gore:'.
   * 22/11: the arms and hands cast against are the ones SEEN (with d3d9.vrArms the first-person model's; the body's are shrunk
   * away); a hole or a cut on us is our wound model (Meshes\fnvvr\Ferida\Ferida.nif) hung on the bone of the skin drawn where the
   * line meets it, as MODWVR's on its player (sized by the damage, an exit hole, the blood running down, a limb dripping).
   */
  void vrSelfHitConfigure(bool selfHit, bool gore);

  /// 05/12 (perf-0512 round 2): d3d9.vrNpcGoreOnePerFrame (default True): one NPC hit's wounds painted a frame (2 before)
  void vrSelfHitNpcGoreOnePerFrame(bool on);

  /// The body as posed for the eyes this frame (right after VrPlayerBody::update); usable: in game, first person, on foot
  // 22/11: the hands as drawn now (VrBodyHands, game units), taken by the next capture for the hand capsules
  void vrSelfHitHandsSeen(bool hasLeft, const VrVector3& left, bool hasRight, const VrVector3& right);
  // 22/11: the palm: the drawn wrist to the controller's grip (game units)
  void vrSelfHitPalms(const bool has[2], const VrVector3 wrist[2], const VrVector3 grip[2]);

  void vrSelfHitCaptureBody(const VrPlayerBody& body, bool usable, const VrGameCameraPose& eyes, bool leftOnWeapon,
    bool bothOnMelee);

  /// Once a frame, on the game's thread: what met us is dealt here when the main loop's hook is not there
  void vrSelfHitOnFrame();

  /// The game's main loop (vr_climb.cpp's): what met us is dealt
  void vrSelfHitOnMainLoop();

  /// 23/11: d3d9.vrSelfGoreMesh (False): MODWVR's mesh mode instead of its default, the body map
  void vrSelfHitGoreMesh(bool mesh);

  /// 23/11: d3d9.vrNpcBodyMap (True): MODWVR's body map on the NPCs we shoot (their wounds and runs painted, the game's skinned
  /// blood decals on them refused); \c vrSelfHitNoteNpcBody, before the game's HitImpact, marks the body hit
  void vrSelfHitNpcBodyMap(bool on);
  void vrSelfHitNoteNpcBody(uintptr_t actor, const uint8_t* hitData);

  /// 23/11 (MODWVR's gore on our own body, ported faithfully): the first-person model just posed as drawn (VrWeaponHand::updateHook,
  /// after the arms are put on the controllers): its wounds made and bent on that pose; \p shift its draw shift, \p hand the drawn
  /// wrists (firstPersonHand) for the proof in the log
  void vrSelfHitFirstPersonDrawn(uintptr_t root, const VrVector3& shift, const bool hasHand[2], const VrVector3 hand[2]);

  /// A shot of ours was just made (createProjectileHook): cast against our body
  void vrSelfHitNoteShot(uint8_t* projectile, bool thrown);

  /// A blade swept from \p from to \p to this frame at \p speed (m/s); true when it met our body and the blow is queued
  bool vrSelfHitMelee(const VrSegment& from, const VrSegment& to, bool power, float speed, uint64_t bladeSince,
    const char* kind);

  /// A hit on an actor got its marks (vr_decals' hitImpactHook): the gore on our body when it is us
  void vrSelfHitGoreOnHit(uintptr_t actor, const uint8_t* hitData);

}
