#pragma once

#include <cstdint>

#include "vr_own_car.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 05/12 (user: "the TWO TANKS ... everything with the same logic as theirs"): the turrets, guns, tracks, HUD and sounds of our
   *        own cars' tracked rows (vr_own_car.cpp's g_kinds 3 and 4; their models, sprites, sounds and plugin only on the user's PC, never in
   *        a release)
   *
   * Called by vr_own_car.cpp (and the projectile hook). Per model (1 the cannon tank, 2 the anti-air tank) on its drawn root:
   *  - the aim: where the head looks (default), or the right hand's pointing, or the head plus the right stick's turn (d3d9.vrOwnTankAim /
   *    the VR menu); the turret chases it about the hull's up at a limited rate and the gun about the turret's right within its limits
   *    (world stabilised: the aim is a world direction each frame); the cannon tank's second seat lays its roof machine gun the same way;
   *  - the weapons: the right trigger the seat's gun (the cannon: one shot then 3 s; the machine gun / the AA's twin guns while held), the
   *    left trigger the AA's missiles; each shot the player's FireWeapon of a FalloutNV.esm weapon (the door gun's way), moved by the
   *    projectile hook (vrOwnTankShot) to the muzzle node along the barrel, then made faster (vrOwnTankShotMade): the cannon's 40 mm grenade
   *    (it falls: the game's own gravity) at 245 m/s (the drop of 200 m/s under 9.81 for its 1.5 g), the missiles at 200 m/s; the AA's lock
   *    (a living actor within 20 degrees of the aim and 650 m, held 1 s) steers its missiles toward it on the game's main loop (their
   *    heading / pitch written; proved or not by the log: 'homing');
   *  - the HUD (d3d9.vrOwnTankHud): the reticles alone in the middle (where you aim, where the barrel points; the AA's lock box), the rest
   *    (health, rounds / reload, RDY, heat, warning) on a small panel below the gaze (size and height: the VR menu), drawn as quads of
   *    Meshes\FNVVR\TanquePessoal\HudTanque*.nif hung on the tank's root;
   *  - the sounds (Data\Sound\fx\FNVVR\TanquePessoal, vr_audio_device voices 6-20): engine, tracks, start / stop, the guns, reloads, lock;
   *  - the drawn tracks (one of 8 UV frames by the distance each track ran) and the road wheels rolled.
   * Logs 'VR: Own tank:'.
   */
  struct VrOwnTankFrame {
    uint32_t  model = 0;             // 1 the cannon tank, 2 the anti-air tank
    uintptr_t root = 0;              // its drawn root (world written this frame)
    VrVector3 origin = { };          // the hull's frame (units; right, forward, up unit)
    VrVector3 right = { }, forward = { }, up = { };
    float     leftRun = 0.0f, rightRun = 0.0f;   // metres each track ran this frame
    bool      seated = false;        // the player in it
    int       seat = -1;             // 0 the driver's (and the cannon / the AA's guns), 1 the cannon tank's machine gun
    bool      destroyed = false;
    float     speed = 0.0f;          // m/s
    float     throttle = 0.0f;       // 0..1 (the pedals' most)
    float     hpShare = 1.0f;        // 0..1
  };

  /// d3d9.vrOwnTank*: read once (vr_system.cpp). aim 0 head, 1 right hand, 2 head + the right stick (smooth), 3 head + the right stick (snap)
  void vrOwnTankConfigure(bool on, int aim, float traverseDeg, float elevateDeg, bool diag);

  /// 05/12 B: d3d9.vrOwnTankStickMode (0 the game's, 1 classic), vrOwnTankThirdPerson (boarding into our third person), vrOwnTankSeatButton
  /// (0 B, 1 the right stick's click, 2 none), vrOwnTankCrewDies, vrOwnTankHud / HudSize (%) / HudDrop (degrees under the gaze),
  /// vrOwnTankSounds, vrOwnTankHoming
  void vrOwnTankConfigureMore(int stickMode, bool thirdPerson, int seatButton, bool crewDies, bool hud, int hudSize, int hudDrop,
                              bool sounds, bool homing);

  /// A setting as in use: the VR menu's choice (vrOptionsTankChoice) else the key. 0 aim, 1 stick mode, 2 third person (0/1), 3 the seat
  /// button, 4 the crew dies (0/1), 5 the HUD's size (%), 6 its height (degrees under the gaze), 7 the HUD on (0/1)
  int32_t vrOwnTankSetting(uint32_t which);
  /// 05/12 C: d3d9.vrOwnTankSeatHeight (setting 8: 0 inside, the eyes 0.30 m over the hatch's rim; 1 head out, 0.60 m)
  void vrOwnTankConfigureSeat(int height);
  /// The key alone (the VR menu's rows before a choice)
  int32_t vrOwnTankKey(uint32_t which);

  /// Once a frame after the car's pose is written (vr_own_car.cpp's vrOwnCarFrame), for each tank with 3D
  void vrOwnTankUpdate(const VrOwnTankFrame& frame, const VrOwnCarInput& in, float dt);

  /// The turret's yaw off the hull (radians, + to the right) as drawn now (the turret seat's place and eyes)
  float vrOwnTankTurretYaw(uint32_t model);
  /// 05/12 E: the view's base off the hull (radians, + right) the right stick turned (the driver's seat facing and the third person's
  /// camera; 0 when the aim is the head's or the hand's)
  float vrOwnTankViewYaw(uint32_t model);

  /// A tank's 3D gone (a load, the reference lost): its nodes forgotten
  void vrOwnTankForget(uint32_t model);

  /// From the projectile hook (vr_weapon_hand.cpp), the player's shot: one a tank asked for (its weapon, within 0.3 s) starts at the
  /// muzzle along the barrel (the cannon and the missiles without the game's spread)
  bool vrOwnTankShot(void* weapon, float& x, float& y, float& z, float& heading, float& pitch, float& spreadHeading, float& spreadPitch);
  /// ... and made: its speed and reach; a locked missile kept to steer
  void vrOwnTankShotMade(void* form, void* made);

  /// What the controllers feel now from the tanks' guns (amplitude per hand); false = nothing
  bool vrOwnTankHaptics(float amp[2], float& seconds);

  /// 05/12 D: d3d9.vrOwnTankHideBody (setting 10: our body, arms and weapon not drawn while seated in a tank), d3d9.vrOwnTankFireAligned
  /// (setting 9: 0 fire always, 1 only with the barrel on the aim point), d3d9.vrOwnTankShellDrop (the cannon shell's fall in g used for
  /// its elevation; 0 = aimed straight)
  void vrOwnTankConfigureAim(bool hideBody, int fireAligned, float shellDrop);
  /// 05/12 E: d3d9.vrOwnTankStickSpeed (setting 11): the right stick's turn of the view's base and the turret, deg/s
  void vrOwnTankConfigureStick(int degreesPerSecond);
  /// 06/12: d3d9.vrOwnTankRightStick (setting 12: 0 turns the hull, 1 only the view and the turret, 2 nothing), vrOwnTankBlastRadius /
  /// BlastDamage (settings 13 / 14: the shell's blast, m / HP; the missile's scaled)
  void vrOwnTankConfigureRightStick(int mode, int blastRadius, int blastDamage);
  /// The right stick's mode in use (setting 12)
  int32_t vrOwnTankRightStickMode();

  /// 05/12 D: the renderer, each frame: true while the player sits in one of our tanks with the body hidden (our body then not posed);
  /// it also culls / gives back the game's first-person model (arms, weapon, Pip-Boy: shown again while a menu is open)
  bool vrOwnTankBodyHidden();
  /// 06/12: the same state, read only (no culling, no log): for other checks that would warn about the hidden model
  bool vrOwnTankBodyHiddenNow();
  /// 08/12 (marks1649-0812): the player sat in one of our tanks within the last 0.3 s (read only; for the image's sight window)
  bool vrOwnTankSeatedNow();
  /// 06/12: one script of the tanks compiled (main-menu frames); false once all are
  bool vrOwnTankPrecompileStep();

  /// 05/12 D: a projectile's impact (Projectile::AddImpact's callers, vr_own_car.cpp): one of the tanks' rounds measured where it ended
  void vrOwnTankProjectileHit(void* projectile, void* collidee, const VrVector3* at, uintptr_t collidable, uint32_t layer, bool ownBox);
  /// 05/12 E: one of the tanks' own rounds (the last 64 made): our own box never takes damage from it
  bool vrOwnTankOwnRound(void* projectile);
  /// 05/12 E: the HP one of our rounds takes off another of our cars it meets (a shell 600, a missile 300, a gun round 8)
  float vrOwnTankDirectHit(void* projectile);
  /// 05/12 E: d3d9.vrOwnTankShellBlastRadius / ShellBlastDamage / MissileBlastRadius / MissileBlastDamage (m, HP at the middle)
  void vrOwnTankConfigureBlast(float shellRadius, float shellDamage, float missileRadius, float missileDamage);

}
