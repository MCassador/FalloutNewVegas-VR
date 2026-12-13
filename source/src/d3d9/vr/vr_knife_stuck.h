#pragma once

#include <cstdint>

#include "vr_weapon_aim.h"

namespace dxvk {

  /**
   * \brief 28/10 (user: leave the knife stuck in the NPC, then throw it, as Skyrim's Weapon Throw VR): the melee weapon
   *    out of the hand as a reference of its own
   *
   * Let go of with the right grip in a wound, it stays there; held with the grip and let go of in a swing, it is
   * thrown: it flies point first (the hand's speed, gravity), goes into the first body it meets (anyone's, a creature's
   * too), dealing its blow, or falls where it meets the world. Stuck, it is kept against his bone (drawn there before
   * the eyes, its Havok body driven there), he bleeds. The right grip closed on its grip takes it back; held 0.5 s
   * with the hand empty, it flies back to the hand. The scripts (PlaceAtMe and RemoveItem, the blow, Activate and
   * EquipItem) are run from the game's main loop.
   */
  void vrKnifeStuckLeave(uintptr_t actor, uintptr_t bone, const VrGameTransform& weaponWorld, float weaponScale,
    const void* weaponForm);

  /// Thrown from the hand: the weapon's root as drawn, its blade's base and tip, the throw's velocity (all game units)
  void vrKnifeThrow(const VrGameTransform& weaponWorld, float weaponScale, const void* weaponForm,
    const VrVector3& bladeBase, const VrVector3& bladeTip, const VrVector3& velocity, float charge = 0.0f);

  /// A weapon is out of the hand (stuck, flying, fallen)
  bool vrKnifeStuck();

  /// Where its grip is (game units), once it is a reference
  bool vrKnifeStuckAt(VrVector3& at);

  /// Taken back into the hand (from the game's main loop); 29/10: the hand closes on it where it is
  void vrKnifeStuckTake(const VrGameCameraPose& hand);

  /// Called back: it flies back to the hand
  void vrKnifeCallBack(const VrVector3& hand);

  /// 29/10: how it was held as it left the hand (the hand's pose, its root as drawn then): taken or called back, it
  /// comes back so
  void vrKnifeHeldAs(const VrGameCameraPose& hand, const VrGameTransform& weaponWorld);

  /// The game's main loop: the scripts (leaving it, the blow, taking it back, the bleeding)
  void vrKnifeStuckOnMainLoop();

  /// 31/10: the bone of the part the throw was aimed at (0: none), preferred by the knife in flight
  void vrKnifeSetTarget(uintptr_t bone);

  /// Each frame: flying, stuck or coming back (the hand where it comes to, \c nullptr untracked)
  void vrKnifeStuckUpdate(float dt, const VrGameCameraPose* hand);

  /// Before the eyes: drawn where it is
  void vrKnifeStuckPose();

}
