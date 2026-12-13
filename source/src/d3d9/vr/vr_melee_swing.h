#pragma once

#include <atomic>
#include <memory>

#include "vr_melee.h"

namespace dxvk {

  /**
   * \brief What a swing did in a frame
   */
  struct VrMeleeHit {
    /// Number of actors hit
    uint32_t count = 0;
    /// Whether the swing's hits were power attacks
    bool     power = false;
  };

  /**
   * \brief Hits what the blade of the melee weapon in the hand touches
   *
   * The player swings the weapon held in the hand instead of pressing the
   * attack control, see findings/melee.md §9. Each frame, the blade is
   * swept from where it was on the previous frame to where the hand holds
   * it now, against capsules around the skeleton bones of the loaded
   * actors. Both are taken relative to the player's body, so that only the
   * hand's own motion sweeps and makes speed: running into an actor or
   * turning with the weapon held still does not hit. When it touches one while its tip moves at least at the hit
   * speed, the game's Actor::CombatHit deals the hit as if the player's
   * swing animation had reached it: the game computes the damage,
   * criticals, sounds, reaction and crime. The limb it hits is the one the
   * blade touched, not the one the game would pick along the view, and the
   * blood and reaction follow the blade's contact and motion. A swing made
   * while a power attack is charged is a power attack. The blade held
   * still across the front of the head is a guard, which holds the game's
   * block control.
   *
   * Automatic melee weapons (chainsaw, thermic lance...) also run while the
   * attack control is held, as in the game: the control is passed to the
   * game, which plays the weapon's attack and decides when it hits, and
   * each of those hits lands on what the blade touches at that moment,
   * however slowly it moves, instead of the actor the game would pick in
   * front of the head. See findings/melee.md §11.
   *
   * Only used on the game's main thread.
   */
  /// 28/10: the melee weapon in the hand is a blunt one (its impact data set a bat's, a pipe's, a sledgehammer's...)
  bool vrMeleeWeaponIsBlunt();

  /// 19/11 (MODWVR's): d3d9.vrMeleeNoKnockback: none of our melee blows (blade, fist, blunt, gun butt...) gets the game's knockback (he stays where it found him)
  void vrMeleeSetNoKnockback(bool enabled);

  /// 26/11: the right hand holds an object with the physics grab (its fist does not punch then)
  void vrMeleeSetRightHoldsObject(bool holds);

  /// 26/11 (upstream v0.18 port): d3d9.vrUnarmedRightGrab (True)
  void vrUnarmedRightGrabConfigure(bool on);
  bool vrUnarmedRightGrab();

  /// 26/11 (upstream v0.11 port): d3d9.vrUnarmedTrigger (True): the right trigger closes the bare right hand's index
  void vrUnarmedTriggerConfigure(bool on);
  bool vrUnarmedTrigger();

  /// 19/11 (precision): d3d9.vrMeleeBoneFit: each person's bone its own thickness for the blade's contact (was 12 cm for all)
  void vrMeleeSetBoneFit(bool enabled);

  /// 19/11: d3d9.vrSneakKill: sneaking unseen, a blade at his neck or head from behind kills him at once
  void vrMeleeSetSneakKill(bool enabled);

  /// 05/12 (corpo a corpo, MODWVR x FNVVR): d3d9.vrMeleeStrikerSize: the striker's own half size added to each bone's flesh in the hit test
  /// (a fist 3.5 cm, a blunt weapon or a gun's butt 2 cm; a blade or a claw none, as before)
  void vrMeleeSetStrikerSize(bool enabled);

  /// 05/12 (corpo a corpo): d3d9.vrMeleeFightDiag: the fight measured in the log (the left fist's hit / miss line, how much of our blow he
  /// blocked, his blows on us right after ours, what a blow costs): 'Melee AI:', 'Melee cost:', 'Melee striker:'
  void vrMeleeSetFightDiag(bool enabled);

  /// 06/12 (corpo a corpo, round 2): d3d9.vrMeleeHeadShape: the skull as a hit shape of its own (the head bone up 1.6 neck lengths, 9 cm
  /// about it, the NPC touch's head); before only the neck's capsule reached the head
  void vrMeleeSetHeadShape(bool enabled);

  /// 06/12 (corpo a corpo, round 2): d3d9.vrMeleeStabFollowsTouch: a thrust the NPC touch put into him (the blade in his wound) whose
  /// capsule test met nobody is dealt where the touch has it (his actor and the bone of the wound)
  void vrMeleeSetStabFollowsTouch(bool enabled);

  /// 06/12 (corpo a corpo, round 2): d3d9.vrMeleeWornStaysOnHand: a weapon worn on the hand (WEAP type 0: fists, claws, gauntlets) is never
  /// left in the wound by the right grip; true (and a log line) when this weapon type is kept on the hand
  void vrMeleeSetWornStaysOnHand(bool enabled);

  /// 06/12 (log 060259: a swing's hit and the same blade's stab hit 31-32 ms apart on one NPC, both damaging): d3d9.vrStabOneHit: the stab's
  /// hit is skipped when the same right blade's swing hit him within 200 ms (one blow, one hit; the blade still goes in)
  void vrMeleeSetStabOneHit(bool enabled);
  bool vrMeleeKeepWornOnHand(int32_t weaponType, const char* why);

  /// 19/11 (dual melee): while the LEFT hand's melee weapon acts, the melee weapon's class (blunt, claw, its sound) and its damage are its own
  void vrMeleeLeftScope(const uint8_t* form, int32_t type);
  void vrMeleeLeftScopeEnd();

  /// 31/10: while a melee hit is being dealt, where the weapon touched the body
  bool vrMeleeDealingAt(VrVector3& at);

  /// 31/10: the melee weapon in the hand is a claw (a gauntlet with claws or blades: its impact data set a claw's)
  bool vrMeleeWeaponIsClaw();

  /// 03/11 (user: the claw's, the knife's, the bat's own sound as in the game): the melee weapon's (or the fists')
  /// impact data set's flesh sound played at \p actor (at most every 0.15 s for one actor); \p bash a gun's butt
  void vrMeleeHitSound(uintptr_t actor, bool bash = false);

  /// 17/11 (user: "defesa"): a melee swing of an NPC was parried by the gun held across it since the last call (the hand buzzes once)
  bool vrMeleeParryTaken();

  /// 17/11: the gun is held across the front now (within 0.25 s) with the menu's "Defesa com a arma" on: a melee blow on us from the front may be parried (the PvP hit
  /// path asks this for a player's blow; the NPCs' go through combatHitHook)
  bool vrMeleeGunGuarding();

  /// 31/10: bare fists or a hand-to-hand weapon worn on both hands (gloves, knuckles, tape), not a claw
  bool vrMeleeBothFists();

  /// 22/11 (MODWVR 1.1.7's self-hit): a hit of ours on ourselves is dealt now: the game's knockback skipped (attacker and target
  /// the same); false when that knockback is not hooked
  bool vrMeleeSelfBlow(bool on);

  /// 22/11: a weapon's impact data set: 1 blunt, 0 edged, 2 claw, -1 unknown
  int32_t vrMeleeImpactKindOf(const uint8_t* weapon);

  /// 07/12 (spidy0712): the strongest melee hit's force (0..1, vrPunchStrength of the swing's speed) since the last call, 0 when none;
  /// the renderer takes it after each update / updateLeftFist / updateLeftMelee for the haptic by force (d3d9.vrMeleeHapticByForce)
  float vrMeleeTakeHitStrength();

  class VrMeleeSwing {

  public:

    ~VrMeleeSwing();

    /**
     * \brief Finds the game's functions and data
     * \returns \c nullptr if the executable is not the supported version
     */
    static std::unique_ptr<VrMeleeSwing> install(const VrSwingConfig& config);

    /**
     * \brief Follows the blade for a frame and hits what it touches
     *
     * \param [in] hand Pose of the hand holding the weapon in the game
     *    world, or \c nullptr if it is not tracked or not in game
     * \param [in] blade Blade of the weapon in the hand, or \c nullptr if
     *    the hand holds no melee weapon
     * \param [in] automatic Whether that weapon is automatic
     * \param [in] power Whether the swing's hits are power attacks, see
     *    VrPowerCharge; the automatic weapon's hits never are
     * \param [in] head Head pose in the game world
     * \param [in] body Pose the eyes and hands are placed on in the game
     *    world, which moves and turns with the player
     * \param [in] dt Time since the previous frame, in seconds
     */
    VrMeleeHit update(
      const VrGameCameraPose*     hand,
      const VrBlade*              blade,
            bool                  automatic,
            bool                  power,
      const VrGameCameraPose&     head,
      const VrGameCameraPose&     body,
            float                 dt,
            bool                  bash = false);

    /**
     * \brief Whether the game's attack control is held back
     *
     * A melee weapon swung with the hand is not swung by the game's own
     * animation as well. Automatic melee weapons keep the control, which
     * runs them.
     */
    bool swingsWithHand() const {
      return m_hasBlade && !m_automatic && !m_bash;
    }

    /**
     * \brief Whether the game's block control should be held
     */
    bool wantsBlock() const {
      return m_guard.guarding();
    }

    /**
     * \brief 27/10: a blade thrust slowly into an actor (see vr_npc_touch.h) hits him with the weapon's damage
     *
     * \param [in] from Blade on the frame before, in the game world
     * \param [in] to Blade now
     * \returns The actors hit
     */
    uint32_t stab(const VrSegment& from, const VrSegment& to);

    bool dealing() const {
      return m_dealing;
    }

    VrVector3 contactPoint() const {
      return m_contact.hit.location;
    }

    /**
     * \brief 31/10 (user: the boxing gloves only work on the right hand): the left fist's punches, with the same
     *    fist's front as the right's (bare fists, gloves, knuckles; not a claw)
     */
    VrMeleeHit updateLeftFist(const VrGameCameraPose* hand, const VrBlade* blade, const VrGameCameraPose& body, float dt);

    /**
     * \brief 19/11 (dual melee, MODWVR 1.1.6): the LEFT hand's melee weapon (a second weapon from a holster, vr_offhand) swung: its hits as the
     *    right's (the same rules, its own classification and damage); \p blade in the left hand's frame. Not with updateLeftFist the same frame
     */
    VrMeleeHit updateLeftMelee(const VrGameCameraPose* hand, const VrBlade* blade, const uint8_t* form, int32_t type, const VrGameCameraPose& body, float dt);

    /// 19/11: the left melee weapon's blade thrust into an actor (vr_npc_touch's left wound)
    uint32_t stabLeft(const VrSegment& from, const VrSegment& to, const uint8_t* form, int32_t type);

  private:

    VrMeleeSwing(const VrSwingConfig& config, bool motorFound)
    : m_swing(config), m_leftSwing(config), m_motorFound(motorFound) { }

    /**
     * \brief Where the blade touched the actor being hit
     */
    struct Contact {
      uintptr_t  actor = 0;
      uintptr_t  bone  = 0;
      float      time  = 0.0f;
      float      distance = 0.0f;
      VrBladeHit hit;
      float      radius = 0.0f;
      // 05/12 (d3d9.vrMeleeStrikerSize): > 0 when only the striker's own size reached the flesh: how far outside it the line passed
      float      lineGap = -1.0f;
      // 06/12 (d3d9.vrMeleeHeadShape): the skull's shape met; (d3d9.vrMeleeStabFollowsTouch) the contact given by the NPC touch
      bool       skull = false;
      bool       fromTouch = false;
    };

    // 19/11 (precision): one swing of each hand (0 left, 1 right): its peak speed, hits, the nearest bone missed, a touch too slow
    struct SwingTrack {
      bool        on     = false;
      float       peak   = 0.0f;
      uint32_t    frames = 0;
      uint32_t    hits   = 0;
      const char* bone   = nullptr;
      float       gap    = 1e9f;
      float       radius = 0.0f;
      const char* nearName = nullptr;
      bool        slowTouch = false;
      const char* slowBone  = nullptr;
      float       slowSpeed = 0.0f;
      float       striker   = 0.0f;   // 05/12: the striker's half size counted (game units)
    };
    SwingTrack  m_track[2];
    int32_t     m_trackSide = 1;
    mutable float       m_nearGap = 1e9f;
    mutable const char* m_nearBone = nullptr;
    mutable float       m_nearRadius = 0.0f;
    mutable float       m_nearStriker = 0.0f;

    void trackSwing(uint32_t side, const VrSegment& current, bool hadBlade, float threshold);

    VrSwingTracker m_swing;
    VrGuardTracker m_guard;
    // 31/10: the left fist's swing and where its front was
    VrSwingTracker m_leftSwing;
    VrSegment      m_leftBlade;
    bool           m_hasLeftBlade = false;
    uint32_t       m_loggedLeftMelee = 0;
    uint32_t       m_loggedLeftHits = 0;

    // Whether the game's melee hits can be taken over, see meleeAttackHook
    bool           m_motorFound = false;

    /**
     * \brief What the game computed for the hit being dealt, for the log
     */
    struct Dealt {
      bool        seen         = false;
      bool        limbSet      = false;
      const char* limb         = nullptr;
      int32_t     part         = -1;   // 28/10: the body part (BGSBodyPart::LIMB_ENUM)
      float       healthDamage = 0.0f;
      float       limbDamage   = 0.0f;
      uint32_t    flags        = 0;
      float       blocked      = 0.0f;   // 05/12: HitData +0x24 fPercentBlocked (0..1) as the game had it at the limb's choice
      float       healthBefore = -1.0f;  // 05/12: his health before our hit (d3d9.vrMeleeFightDiag)
      int64_t     sincePrevMs  = -1;     // 06/12: ms since our previous hit on him (-1 none known)
    };

    // 06/12 (d3d9.vrMeleeStabFollowsTouch): while set, findContact answers only for this actor, with this bone and point
    uintptr_t      m_forcedActor = 0;
    uintptr_t      m_forcedBone  = 0;
    VrVector3      m_forcedAt;
    VrVector3      m_forcedWay;

    // Contact of the hit being dealt, while Actor::CombatHit runs
    Contact        m_contact;
    Dealt          m_dealt;
    bool           m_dealing = false;

    // Blade on the previous frame, in the body's frame
    VrSegment      m_blade;
    bool           m_hasBlade = false;

    // An automatic melee weapon is in the hand, and the hits the game
    // decided for it since the last frame. The game may decide them on
    // another thread.
    std::atomic<bool>     m_automatic = { false };
    std::atomic<uint32_t> m_motorHits = { 0 };

    uint32_t       m_loggedHits = 0;
    uint32_t       m_loggedGuards = 0;
    uint32_t       m_loggedDamage = 0;
    uint32_t       m_loggedMotorHits = 0;
    uint32_t       m_reactionLogs = 0;

    void logDealt(uintptr_t actor);

    uint32_t hitActors(uint8_t* player, const VrSegment& from, const VrSegment& to, bool motor, bool power);

    uint32_t hitWithMotor(uint8_t* player, const VrSegment& blade);

    bool findContact(uintptr_t actor, const VrSegment& from, const VrSegment& to, Contact& contact) const;

    bool setTargetedLimb(uintptr_t hitData, void* projectile);

    int32_t limbOfContact(uintptr_t bodyParts) const;

    // 28/10: the body part (BGSBodyPart::LIMB_ENUM) of m_contact on an actor, or -1
    int32_t contactPart(uintptr_t actor) const;

    bool m_stabbing = false;

    // 02/11: the blade is a gun's length (a gun bash): blunt, no guard, the trigger left to the gun
    bool m_bash = false;
    uint32_t m_loggedBashes = 0;
    // 17/11 (user: "coronhada"): no new gun blow before this (the clock of vr_melee_swing.cpp's balance), 0.8 s after a blow that hit
    float m_bashReadyAt = 0.0f;
    uint32_t m_loggedBashRefusals = 0;
    // 17/11 (user: "defesa"): the gun held across the front (vrIsGuardPose), not the game's block control (a gun's would aim)
    VrGuardTracker m_gunGuard;

    static void __fastcall setTargetedLimbHook(uintptr_t hitData, void* unused, void* projectile);

    static void __fastcall meleeAttackHook(uintptr_t actor, void* unused, uint32_t power, uint32_t inCombat);

  };

}
