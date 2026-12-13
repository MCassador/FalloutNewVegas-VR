#pragma once

#include <cstdint>
#include <string>

#include "vr_game_space.h"
#include "vr_weapon_aim.h"
#include "vr_melee.h"
#include "vr_magazine.h"

namespace dxvk {

  /**
   * \brief 16/11 (user: "MODWVR 1.1.6's dual wield, only through the numbered holsters"): the SECOND gun in the free hand
   *
   * Ported from MODWVR 1.1.6 (DLL 503266c4f4c2, module 0x10341000..0x10349000,
   * exact reading in fnv-re/modwvr-exato-duas-armas.md).
   *
   * - A gun (weapon types 3 to 9) drawn from a numbered holster (vr_holsters8) while ANOTHER weapon is out in the other hand is not refused:
   *   it is the second gun, a model of the weapon (its own NIF) in the free hand while that hand's grip stays closed. The main weapon stays
   *   the game's equipped one, as before. The same weapon needs two in the inventory.
   * - Its rounds are min(the weapon's clip, the ammunition carried); each shot takes one (player.RemoveItem) and fires the game's own
   *   TESObjectWEAP::Fire for that weapon, from the model's muzzle along the hand, so the game's sound, spread, damage and projectile are the
   *   weapon's. A shot every clamp(1000 / the weapon's rate, 60, 1000) ms at most (150 ms without a rate); automatic holds, semi presses.
   *   No reload: empty, the trigger clicks; put it back (grip open) and draw it again.
   * - The spread of BOTH guns is x1.5 while two are out (MODWVR's "precision down 50%").
   * - Each hand's own trigger fires its gun: the left trigger the left hand's, the right trigger the right's.
   */
  void vrOffhandConfigure(bool on);
  bool vrDualWieldEnabled();

  /// 19/11 (MODWVR 1.1.6's melee second weapon): d3d9.vrDualMelee: a melee weapon (types 1, 2) from a numbered holster into the LEFT hand while a
  /// weapon is out in the right; its blade hits, stabs and sticks in as the right's
  void vrDualMeleeConfigure(bool on);
  /// The left melee weapon's blade (game world) were the hand at the given pose; its form and type
  bool vrOffhandMeleeBladeAt(const VrGameCameraPose& hand, VrSegment& world, const uint8_t*& form, int32_t& type);
  bool vrOffhandMeleeActive();
  /// The right hand's melee blade (in its hand frame: forward, up, right): the left one is held as it, mirrored (taken once a draw)
  void vrOffhandSetRightBlade(const VrVector3& baseInHand, const VrVector3& tipInHand);

  /// 17/11 d3d9.vrOffhandLeftRot ("pitch yaw roll", degrees) and d3d9.vrOffhandLeftOffset ("x y z", cm): a nudge on the second gun in the LEFT hand, in the controller's axes
  /// (x right, y forward, z up), applied after the mirrored hold; 0 by default
  void vrOffhandLeftTune(const VrVector3& rotDegrees, const VrVector3& offsetCm);

  /// 17/11 d3d9.vrLeftGunMirror (True): a gun in the left hand (main or second) is the right hand's hold mirrored; False = as before
  void vrLeftGunMirrorConfigure(bool on);
  bool vrLeftGunMirror();

  /// 17/11 d3d9.vrLeftGunMirrorPose (True): the main gun in the left hand is placed at the left controller as the right hand's place mirrored across the
  /// controller's side axis (its own side axis flipped too, so it stays a gun), the left hand mirrored onto it: the hand is then the right hand's mirror
  /// image about its controller. False: MODWVR's literal copy (the same place in the controller's frame, not mirrored), as 7b8d8b2d0ff7
  /// d3d9.vrLeftGunReload (True): with the main gun in the left hand the hands' reload works with its roles swapped (the RIGHT hand ejects, takes from the
  /// pouch and inserts; MODWVR's HoldsReloadPart(S)); False: the game's own reload (X) then, as ecff60f189ef
  void vrLeftGunPoseConfigure(bool mirrorPose, bool swapReload);

  /// 19/11 (MODWVR 1.1.6): d3d9.vrLeftHandModwvrExact (True): a gun in the left hand at the controller as in the right (not mirrored, vrLeftGunMirrorPose
  /// then ignored) and the left hand = the right's hold reflected across the controller's side plane: R = G Refl M Sz, t = G Refl p (n = G^T controller.right)
  void vrLeftHandExactConfigure(bool on);
  bool vrLeftHandExact();
  void vrLeftHandReflect(const VrGameRotation& gunR, const VrGameCameraPose& controller, const VrGameTransform& hold, VrGameRotation& rot, VrVector3& at, VrVector3& normal);
  bool vrLeftGunMirrorPose();
  bool vrLeftGunReloadSwap();
  /// 20/11 (MODWVR 1.1.6, support latch 0x101F5680 refused by HandTaken(S) 0x1000D422 -> 0x103BC300: the reload hand reserved near the MAGAZINE,
  /// flag 0x119D92D9 set at 0x103A9F61): d3d9.vrReloadLeftHandGun (True): the gun in the LEFT hand, the RIGHT hand near its magazine well takes no
  /// support on the gun (its grip there does not turn the magazine off); False = as before
  void vrReloadLeftHandGunConfigure(bool on);
  bool vrReloadLeftHandGun();

  /**
   * \brief The right hand's hold of a gun mirrored for the left hand
   *
   * \param [in] rIn, tIn The gun's turn and place in the RIGHT controller's frame (columns right, forward, up; game units)
   * \param [out] rOut, tOut The same in the LEFT controller's frame: M * rIn * Mgun and M * tIn, M = diag(-1,1,1) (the controller's lateral axis),
   *   Mgun the reflection across the gun's own lateral axis (the one of its axes most along the controller's), then the d3d9.vrOffhandLeft* nudge
   */
  /// 17/11: the nudge (d3d9.vrOffhandLeft*) put on a gun's world turn and place, in the axes of \p controller (right, forward, up)
  void vrOffhandNudgeWorld(const VrGameCameraPose& controller, VrGameRotation& rot, VrVector3& at);

  /// 17/11 (MODWVR 1.1.6: the gun at the controller as in the right hand, the HAND placed on it mirrored): where the left hand bone goes (world) while the second gun is in the left hand
  bool vrOffhandLeftHandTarget(VrGameTransform& target);

  void vrOffhandMirrorHold(const VrGameRotation& rIn, const VrVector3& tIn, VrGameRotation& rOut, VrVector3& tOut);

  /**
   * \brief 22/11 (user approved: "the gun put in the LEFT hand from the wheel reloadable with the RIGHT hand, as the main gun in the left"):
   *    d3d9.vrSecondGunReload (True)
   *
   * The second gun's own magazine part (vrFindWeaponPart on its model) is taken out, carried, let go of, put back in the pouch and pushed in by the
   * RIGHT hand with the main reload's own logic (VrMagazineHand, VrMagazineRounds; the right trigger as with the main gun in the left), drawn centred
   * on the right controller. Its rounds stay a view on the inventory, as the game's clip: nothing is taken out until a shot (or a magazine let go of
   * falls, as the main one's). A gun with a rack part keeps one chambered; pushed into an empty chamber it is racked (VrRackHand) before it fires.
   * False: refilled only by putting it back and drawing it again (MODWVR 1.1.6)
   */
  void vrSecondGunReloadConfigure(bool on);
  bool vrSecondGunReloadEnabled();

  struct VrOffhandReloadInput {
    /// In game, the head and both controllers tracked
    bool             active   = false;
    VrGameCameraPose head     = { };
    /// The RIGHT controller (game world): the magazine's hand
    VrGameCameraPose hand     = { };
    /// The right trigger as pulled
    bool             trigger  = false;
    /// 22/11: the right grip as pulled (only logged: the take is the trigger's, as the main gun's in the left)
    bool             grip     = false;
    /// The ammunition pouch (game world), as the main reload has it
    bool             hasPouch = false;
    VrVector3        pouch    = { };
    float            dt       = 0.0f;
  };

  struct VrOffhandReloadOutput {
    VrMagazineEvent magazine = VrMagazineEvent::None;
    bool            racked   = false;
  };

  /// Each frame after the main reload (vr_stereo_renderer updateManualReload)
  VrOffhandReloadOutput vrOffhandReloadUpdate(const VrOffhandReloadInput& in);

  /// A right trigger press begun at the left second gun's well or rack part, holding its magazine, or at the pouch with its magazine out is the
  /// reload's until let go: kept from the game (the right hand's weapon does not fire)
  bool vrOffhandReloadTakesRightTrigger(bool trigger);

  /// 22/11 (d3d9.vrEjectMagazineButton): X ejects the second gun's magazine in the next vrOffhandReloadUpdate (falls from its well); false and why when it cannot
  bool vrOffhandEjectRequest(std::string& why);

  struct VrOffhandInput {
    /// In game, first person, no V.A.T.S.
    bool             active      = false;
    uint64_t         now         = 0;
    bool             menu        = false;
    bool             tracked[2]  = { };
    /// The controllers in the game world
    VrGameCameraPose hand[2]     = { };
    /// 17/11 (user: the second gun in the left hand held wrong): each hand's wrist target (the frame the hand is drawn in: what the other gun's hold is measured in)
    bool             wristKnown[2] = { };
    VrGameTransform  wrist[2]    = { };
    /// Grips and triggers as the player pulled them (before anything took them)
    bool             grip[2]     = { };
    bool             trigger[2]  = { };
    /// 19/11: the grip just squeezed with the hand at a holster (puts a sticky second weapon back)
    bool             putAway[2]  = { };
    /// The main weapon: out, and the hand that holds it (-1 none)
    bool             mainOut     = false;
    int32_t          mainHolder  = -1;
  };

  struct VrOffhandOutput {
    float       pulse[2]    = { };
    float       pulseSec[2] = { };
    std::string message;
  };

  /**
   * \brief The second gun is drawn into \p hand from a holster
   *
   * \param [in] form The weapon's form (TESObjectWEAP*), \p count how many of it the inventory holds
   * \param [out] why Why not, when it returns false
   */
  bool vrOffhandBegin(uint32_t hand, int32_t slot, const uint8_t* form, uint32_t count, const std::string& name, bool mainOut, int32_t mainHolder,
    const uint8_t* mainForm, std::string& why, bool sticky = false);

  /// 19/11 (user: "the wheel gives a weapon in EACH hand, as the purple holsters"): the second weapon taken from the wheel stays in the hand with the grip open
  /// (not MODWVR's rule, which holds it only while the grip is closed) until put back: the grip squeezed with the hand at a holster
  bool vrOffhandSticky();

  VrOffhandOutput vrOffhandUpdate(const VrOffhandInput& in);

  /// A second gun is in that hand (its grip is its)
  bool vrOffhandHolds(uint32_t hand);

  /// Two guns out: the spread of both x1.5
  bool vrOffhandDual();

  /// The projectile hook: the shot just asked for is the second gun's: its muzzle, its aim and its spread
  bool vrOffhandConsumeShot(const void* weapon, float& x, float& y, float& z, float& heading, float& pitch, float& spreadHeading, float& spreadPitch);

  /// 16/11 (user: "each gun must fire from its own barrel"): the replica's ProjectileNode (nullptr none), whether the shot's origin is that node's, and the
  /// seconds since the second gun last fired (1e9 never): the muzzle flash of the game (the main gun's) is drawn again on it
  uint8_t* vrOffhandMuzzleNode();
  bool vrOffhandMuzzleKnown();
  float vrOffhandSinceShot();

  /// The first-person model's update (vr_weapon_hand.cpp updateHook): the second gun's model on its hand
  void vrOffhandPlaceModel(uint8_t* root, void* updateData);

  /// 07/12 (vr_vis_holsters.cpp, the selfie view): the second gun's drawn model (its node, form) and where it is in the game world now; false: none out
  bool vrOffhandSelfieModel(void*& node, uint32_t& formId, VrGameRotation& rot, VrVector3& at, uint32_t& hand);

  /// The second gun forgotten (a load, a session's end)
  void vrOffhandDrop(const char* why);

  /// What the other players are told: its hand, its form id and rounds, false when none
  bool vrOffhandNet(uint32_t& hand, uint32_t& formId, int32_t& rounds);

  /// Shots made since the start (for the net's counters)
  uint32_t vrOffhandShots();

  /**
   * \brief 17/11 (user, co-op/PvP: the other player sees our second gun): its model's place in the game world (its local axes as columns of \p rot,
   *    its origin at \p at), the hand it is in, its form id and rounds, when it is drawn on our hand
   */
  bool vrOffhandShare(uint32_t& hand, uint32_t& formId, int32_t& rounds, VrGameRotation& rot, VrVector3& at);

  /// The other player's second gun, drawn on his character (a copy of the weapon's model in the world, put where his hand's frame says); \p actor
  /// keys it. vrOffhandRemoteHide leaves them all out again after the eyes were drawn (so one not posed again is gone)
  void vrOffhandRemotePlace(uintptr_t actor, uint32_t formId, uint32_t hand, const VrGameRotation& rot, const VrVector3& at);
  void vrOffhandRemoteHide();

  /// 17/11: the other players' hand props (a gun held in his left hand, the item pulled to eat or drink, a magazine, the flag): a copy of the model at \p path
  /// (the game's own path of it) placed as the second gun is; \p kind tells the props apart, \p label for the log; hidden with the second guns after the eyes
  void vrPropRemotePlace(uintptr_t actor, uint32_t kind, const char* path, uint32_t part, uint32_t hand, const VrGameRotation& rot, const VrVector3& at, const char* label);

}
