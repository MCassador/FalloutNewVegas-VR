#pragma once

#include <cstdint>

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 04/12 (user: New Vegas Drivables' door minigun on OUR Vertibird; d3d9.vrVertibirdDoorGun)
   *
   * The mod's own (proved from its files, fnv-re\tmp-drivables\minigun-termica): its Vertibird's door seat (INI [Vehicle20]
   * 'sPassenger2WeaponID=000E0F', 'fPassenger2LookArc=75') hands the seated player the WEAP DrvVertibirdDoorGun '5mm Door Cannon', a copy of
   * the vanilla Minigun (WeapMinigun 0x0000433F): the same model Weapons\2HandHandle\Minigun.NIF, the same sounds (WPNMinigunSpinLPM,
   * equip / unequip, dry fire), the vanilla impact set, its projectile a copy of MinigunTracerProjectile (762mmProjectile.NIF, the minigun's
   * muzzle flash) at 20 shots a second, no ammo. Nothing of the mod is used here: the VANILLA minigun's model, sound and weapon.
   *
   * Ours: the vanilla minigun hung on our cabin at the jump door (the back's left wall, 'Porta de salto'), a gun on a pivot. Walking in the
   * interior (it hovers there), a grip closed within reach of its handles takes it (the Warthog turret's take / let go, vr_warthog_diag.cpp),
   * the drawn hand put on the handle; the gun turns so that it points from the hands through its pivot (75 degrees each side of straight out
   * of the door, 60 down, 30 up). The right trigger fires: the player's FireWeapon WeapMinigun (the BT-7274 XO-16's proven way), its shot moved
   * by the projectile hook to the gun's muzzle along the gun; the minigun's loop while firing; a haptic pulse on the holding hands each shot.
   * Logs: 'VR: Door gun:'.
   */
  struct VrDoorGunHands {
    bool      tracked[2] = { false, false };
    VrVector3 hand[2];                        // the controllers' grips in the game's world (units)
    bool      grip[2]    = { false, false };
    bool      trigger    = false;             // the right trigger
  };

  struct VrDoorGunFeedback {
    float haptic[2] = { 0.0f, 0.0f };         // a pulse this frame on that hand (its strength, 0 none)
    bool  nearHandles = false;                  // a hand within reach of the handles, the gun not held: the prompt
  };

  void vrDoorGunConfigure(bool enabled);

  /// Every frame from the renderer's Vertibird controls: \p cabin vrAircraftDoorGunCabin() while piloting ours (0 otherwise: the gun taken off),
  /// \p inside walking in its interior (else let go)
  void vrDoorGunFrame(uintptr_t cabin, bool inside, const VrDoorGunHands& in, float dt, VrDoorGunFeedback& out);

  bool vrDoorGunHeld();

  /// The gun's pivot in the game's world this frame (false: no gun hung): the renderer checks it against the jump door's point (the log)
  bool vrDoorGunPivotWorld(VrVector3& at);

  /// The interior's prompt for the gun (last frame's): near its handles "Grip) Metralhadora da porta", held its use; else empty
  const char* vrDoorGunPrompt();

  /// A hand on the gun: where it is drawn (the handle, the game's world)
  bool vrDoorGunHandPin(uint32_t hand, VrVector3& at);

  /// From the projectile hook, the player's shot: if it is one the gun asked for (WeapMinigun, within 0.3 s), its start and way are the gun's
  bool vrDoorGunShot(void* weapon, float& x, float& y, float& z, float& heading, float& pitch);

}
