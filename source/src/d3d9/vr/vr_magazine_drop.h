#pragma once

#include <cstdint>

#include "vr_math.h"
#include "vr_weapon_aim.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 30/10 (user: "I want to throw the magazine on the ground, and pick it up again"): a magazine let go of
   *    somewhere else than the pouch falls as a reference of its own
   *
   * It is the game's ammunition with the rounds the magazine held (an empty one holds one, taken from the inventory),
   * placed at the hand by xNVSE (PlaceAtMe, SetRefCount, RemoveItem, SetPos), thrown with the hand's velocity and
   * falling with Havok; picked up, its rounds come back. It is drawn as the weapon's magazine (a copy of its part,
   * put on the reference's 3D, the box culled) while this session knows it.
   */

  /**
   * \brief A magazine is let go of: called from the reload, with its rounds
   *
   * \param [in] ammo The magazine's ammunition (TESAmmo*)
   * \param [in] rounds Rounds it held (0: an empty magazine)
   */
  void vrMagazineDropRounds(const uint8_t* ammo, int32_t rounds);

  /**
   * \brief Where it was let go of, in the same frame: the weapon's magazine part, the hand in the game world (game
   *    units) and its velocity (game units per second)
   *
   * \returns Whether a magazine is going to fall (otherwise the rounds are taken out of the inventory by the caller)
   */
  bool vrMagazineDropAt(uint8_t* part, const VrVector3& at, const VrVector3& velocity, const char* model = nullptr);

  /// 22/11 (d3d9.vrEjectMagazineButton): the next vrMagazineDropAt (this frame's) starts the magazine here with this velocity (the gun's well: an
  /// eject by A / X), not at the hand it is given; the next call takes it, whatever it drops
  void vrMagazineDropFrom(const VrVector3& at, const VrVector3& velocity);

  /// Places the magazines waiting on the game's main loop (xNVSE)
  void vrMagazineDropOnMainLoop();

  /// Each frame: the fallen magazines thrown and dressed
  void vrMagazineDropUpdate(float dt);

  /// The xNVSE bridge can place a magazine (its script compiled)
  bool vrMagazineDropAvailable();

  /**
   * \brief 30/10 (user: a fallen magazine pulled to the left hand comes all wrong in it): how the weapon's reload
   *    animation holds its magazine in the left hand, kept from the reload (the pose the user approved on 29/10)
   *
   * \param [in] weapon The weapon (TESObjectWEAP*)
   * \param [in] rotation The magazine's axes in the left controller's (forward, up, right)
   * \param [in] centre Its centre in the left controller's frame (forward, up, right), game units
   */
  void vrMagazineDropSetGrip(const uint8_t* weapon, const VrGameRotation& rotation, const VrVector3& centre);

  /// 30/10: the left fingers fitted on the weapon's magazine, for a fallen one pulled to the hand
  void vrMagazineDropSetCurls(const uint8_t* weapon, const VrFingerCurls& curls);

  /// The fitted curls of a fallen magazine's weapon
  bool vrMagazineDropCurls(uint32_t refId, VrFingerCurls& curls);

  /**
   * \brief 30/10 (user: a fallen magazine picked up does not go into the weapon): a fallen magazine held in the
   *    left hand becomes the weapon's magazine in the hand: its reference is taken away on the main loop, its rounds
   *    back in the inventory
   *
   * \returns Whether it is a fallen magazine (its ammunition and the rounds it held: 0 for an empty one)
   */
  bool vrMagazineDropTake(uint32_t refId, const uint8_t*& ammo, int32_t& rounds);

  /**
   * \brief A reference pulled to the left hand: if it is a fallen magazine whose weapon's grip is known, how it is
   *    held (its 3D root's axes and centre in the controller's frame), and its 3D root's world rotation and place now
   */
  bool vrMagazineDropHoldPose(uint32_t refId, uint8_t* ref, VrGameRotation& rotation, VrVector3& centre,
    VrGameRotation& rootRotation, VrVector3& rootPosition);

}
