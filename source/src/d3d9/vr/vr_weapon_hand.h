#pragma once

#include <unordered_map>
#include <array>
#include <chrono>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "vr_game_nodes.h"
#include "vr_grab_fingers.h"
#include "vr_magazine.h"
#include "vr_melee.h"
#include "vr_pipboy_size.h"
#include "vr_reload_animation.h"
#include "vr_throw.h"
#include "vr_throw_animation.h"
#include "vr_titan_net.h"
#include "vr_weapon_aim.h"

struct IDirect3DDevice9;

namespace dxvk {

  struct VrScopeSight;

  struct VrTitanMapView;
  struct VrCabinContact;

  /**
   * \brief Whether the player pilots a Titan of TitanFallout (holds its gun)
   */
  bool vrTitanModeActive();
  /// 16/11: the form id of the Titan's gun last held while piloting (0 none)
  uint32_t vrTitanWeaponFormId();
  /// 16/11: a BT dismissed by us (disabled; nothing of ours enables it again)
  bool vrTitanIsDismissedId(uint32_t id);
  /// 17/11: items (form id, wanted count) topped up in the player's inventory on the game's main loop; counts logged
  void vrTopUpItems(const std::vector<std::pair<uint32_t, int32_t>>& items, const char* what);
  /// 17/11: a call item's (the Drop Marker's, the flare's) round put in the inventory before it is equipped
  void vrChargeCallItem(uint32_t weaponId, const char* what);

  /// 27/10: melee weapons tilted forward in the hand (degrees, the VR page's "Melee tilt", 0 as the game holds them)
  void vrSetMeleeTilt(float degrees);

  /// 20/11 (fnv-re\modwvr-exato-armas-brancas.md): d3d9.vrMeleeGripModwvr: a melee weapon in MODWVR's grip table sits in the
  /// hand as his does (turned 20 degrees about its own Z, a two-handed one at its lower grip, his finger pose); False = as before
  void vrSetMeleeGripModwvr(bool on);
  /// 02/12 (melee-grips.md): d3d9.vrMeleeOwnRows (FNVVR's own set / lower grip rows, vr_melee_grip_table.h) and d3d9.vrMeleeTwoHandModwvrHold (a two-handed
  /// melee weapon in MODWVR's '2hm' hold instead of the game's); both True, False = as before
  void vrSetMeleeOwnRows(bool ownRows, bool twoHandModwvrHold);

  /// 20/11 (diagnostic): FNVVR's placement path of the weapon model this frame (VrWeaponHand::m_placePath), "" without one
  const char* vrWeaponHandPlacePath();

  /// 19/11 (MODWVR's [Recoil]): d3d9.vrRecoilHandOnly: the kick on the gun in the hand only (a spring), the game's camera shake refused
  void vrRecoilHandOnlyConfigure(bool on);

  /**
   * rief 09/12 (armas0912): MODWVR 1.2's gun hold, each part on or off: d3d9.vrGunBarrelHold, d3d9.vrRecoilModwvrStats,
   *    d3d9.vrTwoHandModwvr, d3d9.vrTwoHandReachLimit, d3d9.vrGunFingersModwvr (all on by default)
   */
  void vrGunModwvrConfigure(bool barrelHold, bool recoilStats, bool twoHand, bool reachLimit, bool fingers);

  /// 19/11 (MODWVR's): d3d9.vrNoAttackMove: a shot's animation does not move the player (the stick at rest); the stick's state each frame
  void vrNoAttackMoveConfigure(bool on);
  void vrSetMoveStickActive(bool active);

  /// 19/11: d3d9.vrFireCameraHold: the game's camera kick of a shot kept out of the view and the body (vr_stereo_renderer.cpp)
  void vrFireCameraHoldConfigure(bool on);
  void vrDesktopPresentConfigure(bool on);   // vr_stereo_renderer.cpp (08/12 desk0812)

  /// 12/11 (d3d9.vrPipBoyFaceAssist, False): the open Pip-Boy rolls about the forearm to face the eye (off: the controller's roll is kept)
  void vrSetPipBoyFaceAssist(bool on);

  /// 12/11 (d3d9.vrPipBoyOpenPresent, False): the old open presentation (the open arm rule and the growth while open);
  /// off, opening the Pip-Boy moves nothing (MODWVR's way): its size the player's open or closed, the arms the closed rule
  void vrSetPipBoyOpenPresent(bool on);

  /// 12/11 (d3d9.vrPipBoyFrameDiag, False): the Pip-Boy's per-frame diagnostic lines
  void vrSetPipBoyFrameDiag(bool on);
  /// 13/11: a held Pip-Boy placed in the hand in the open Pip-Boy's draw too (d3d9.vrPipBoyHeldScreenFollow)
  void vrSetPipBoyHeldScreenFollow(bool on);
  /// 14/11 (online): our gun held with both hands sent as drawn, along both hands' line (d3d9.vrNetTwoHandAim, True)
  void vrSetNetTwoHandAim(bool on);
  bool vrPipBoyOpenPresent();
  /// 23/11: the right hand holds the Lil-Pip 3000's lid (vr_weapon_hand.cpp keepLilPipLid): the trigger must not fire the gun then
  bool vrLilPipLidGrabbed();

  /// 29/10: the weapon (form) about to be equipped again comes straight into the hand, without its draw animation
  void vrWeaponHandDrawInstantly(const void* form);

  /// 03/11 (user: the Bear Trap Fist snaps as its punch hits): the trap's jaws on the weapon in the hand snap shut
  /// and open again as the game's power attack does it (nothing if the weapon has none)
  void vrWeaponHandSnapTrap();

  /// 29/10: the weapon (form) is drawn in the hand and the game's hand is on it
  bool vrWeaponHandSettled(const void* form);

  /// 29/10 (diagnostics): the outfit read for the arms' log (from the game's main loop)
  void vrWeaponHandDiagOnMainLoop();

  /// 29/10 (diagnostics): the lights near the player logged for a few seconds (the Pip-Boy opened)
  void vrWeaponHandDiagLights();

  /**
   * \brief 28/10: the surface a free hand's fingers close on: how far a point (game units) is out of it, below
   *    nought inside; nullptr for none
   */
  void vrSetGraspSurface(float (*surface)(const VrVector3& point));

  /**
   * \brief 27/10: whether the player fired within this many seconds (a shot's kick turns the player)
   */
  bool vrPlayerFiredWithin(float seconds);
  /// 16/11: our projectiles fired since the game started (a shotgun's pellets each), for the PvP accuracy
  uint32_t vrPlayerProjectileCount();

  /// 01/11: the muzzle drawn in the hand and the way its barrel points (the world, game units), else (no gun in the
  /// hand) the right controller's place and pointing; false without either. \p barrel tells which.
  bool vrWeaponHandAimRay(VrVector3& muzzle, VrVector3& way, bool* barrel = nullptr);
  /// 06/12 (vr_gun_rattle.cpp): the gun drawn in the hand, its game animation type (3 pistol .. 9 launcher), -1 when no gun with a
  /// muzzle is in the hand (holstered, fists, melee, the Pip-Boy)
  int32_t vrWeaponHandGunType();

  /// 29/10: how far the game kicked the view on a shot (radians): the gun in the hand kicks as much
  void vrNoteShotKick(float radians);

  /// 29/10: the game's muzzle flash shown (d3d9.vrMuzzleFlash), else its fire, glow and light hidden
  void vrSetMuzzleFlash(bool shown);

  /// 29/10: how far a magazine the reload animation holds far from the hand is slid into it (m, d3d9.vrMagazineInward)
  void vrSetMagazineInward(float metres);

  /// 30/10: a magazine held in the left hand raised this far along itself, out of the hand (m; d3d9.vrMagazineGripRaise)
  void vrSetMagazineGripRaise(float metres);

  /// 30/10: the magazines' grips adjusted by hand in the game (VrOptions::gripEdit)
  void vrSetGripEdit(bool editing);
  bool vrGripEdit();

  /// 12/11 (user, the Pip-Boy Selection Menu's models, the Pip-Boy 2500 awkward on the wrist: "a way to turn it and leave
  /// it where I want on the hand"): the Pip-Boy's place on the left forearm adjusted by hand in the game, kept for each
  /// Pip-Boy model (fnvvr\pipboy_adjust.txt); the editor is on for this session only
  void vrSetPipBoyAdjustEdit(bool editing);
  bool vrPipBoyAdjustEdit();
  /// 12/11: the Pip-Boy model worn now back to its own place (the VR menu)
  void vrPipBoyAdjustResetCurrent();

  /// 31/10 (user: an adjuster as the magazines' for knives, axes, bats, scythes: the hand's place on them, the wrist,
  /// the fingers): a melee weapon in the right hand moved and turned in it by the left grip, its fingers curled
  void vrSetMeleeGripEdit(bool editing);

  /// 29/10: before an eye's world is drawn, the shown muzzle flash's light at the muzzle in the hand (the world's frame)
  void vrMuzzleFlashLightToWorld();

  /**
   * \brief 27/10: the game reloads the player's weapon (the clip had this many rounds): BT's XO-16 plays Titanfall's
   *    reload while piloting
   */
  void vrTitanNoteReload(int32_t clipBefore);

  /**
   * \brief 26/10: the first-person arms bent from the shoulders to the hands (d3d9.vrArms), as FNVVRMC's
   */
  void vrSetArmIk(bool enabled);
  bool vrArmIkEnabled();

  /// Piloting, the stick moves BT
  bool vrTitanSteering();

  /**
   * \brief 13/11 (user, piloting: "pulled upward, jumping, it hitches"): the piloted BT's place this frame and what the
   * layer did to it since the last call (its own place writes, the put-downs), for the pilot's camera diagnostics and glide
   */
  struct VrTitanPilotSample {
    bool      valid      = false;
    VrVector3 bt         = { };
    bool      jumping    = false;   // the layer's jump (up or falling from it)
    bool      dashing    = false;
    bool      steering   = false;
    bool      running    = false;
    uint32_t  writesXY   = 0;
    uint32_t  writesZ    = 0;
    uint32_t  putDowns   = 0;
    float     writeZMost = 0.0f;    // game units, signed
  };

  bool vrTitanPilotSample(VrTitanPilotSample& out);

  /// 13/11: d3d9.vrTitanHideWorldArms and d3d9.vrTitanPutDownCheck
  void vrSetTitanPilotFixes(bool hideWorldArms, bool putDownCheck);

  /// 13/11: d3d9.vrTitanCameraGlide (the pilot's eyes glide over BT's steps) and d3d9.vrTitanPilotDiag (its log lines);
  /// defined in vr_stereo_renderer.cpp
  void vrSetTitanCameraGlide(bool glide, bool diag);

  /// 13/11 (user: "walking in the robot, passing over higher things it glitches; remove this camera sway from holes and higher
  /// terrain"): d3d9.vrTitanCameraDeadBandCm (35: changes of the pilot's height under it are not followed at all),
  /// d3d9.vrTitanCameraSmoothS (0.5: a real change taken over this, critically damped, no overshoot) and
  /// d3d9.vrTitanCameraRecentreS (3: inside the band the eyes come back to the true height this slowly). Both of the first
  /// 0 = the 13/11 glide as before. Defined in vr_stereo_renderer.cpp
  void vrSetTitanCameraSteady(float deadBandCm, float smoothS, float recentreS);

  /// 13/11 (d3d9.vrTitanZoom, False): the view's zoom on A while piloting (27/10); defined in vr_stereo_renderer.cpp
  void vrSetTitanZoom(bool on);

  /**
   * \brief Whether the Titan's gun is drawn: the player is still in the Titan for TitanFallout's script (the
   * Titan can stay under him for a moment after he got out)
   */
  bool vrTitanWeaponHeld();

  /**
   * \brief B was held to get out: once the Titan's gun is gone, the player is out (the Titan under him no longer
   * keeps the Titan's mode on)
   */
  void vrTitanExitRequested();

  /// 16/11: the weapon drawn shown in the hand at once (no wait for the game's draw): in PvP matches, or always
  void vrSetInstantDraw(bool pvp, bool always);

  /// 20/11 (user: a weapon picked from the Pip-Boy or the wheel moves the arm; MODWVR 1.1.6 [equip]): d3d9.vrEquipNoAnim (True): every frame the player's
  /// equip speed (both animations, +0x11C) 20 as MODWVR's 0x1019E300 -> 0x1019E0F0 (called each frame by 0x106480FC, gated only by its master switch), and the
  /// game's reload of a weapon being equipped (Actor_AddWornItem, return 0x0088DF73) has its reload action cut until the weapon is out, as piloting
  void vrSetEquipNoAnim(bool on);
  bool vrEquipNoAnim();
  void vrEquipNoAnimTick(uintptr_t player);
  /// Each frame (the game's thread): the player's equip animation 20x while instant draw is wanted, back after
  void vrInstantEquipTick(uintptr_t player, bool inPvpMatch);

  /**
   * \brief Whether the Titan piloted is doomed (its health nearly gone): getting out is ejecting
   */
  bool vrTitanDoomed();

  /**
   * \brief Size of the Titan's cockpit and its offset from the eyes, in cm (right, forward, up)
   */
  void vrSetTitanCockpitConfig(float scale, const VrVector3& offsetCm);

  /**
   * \brief How far the Titan's gun is held outside the cockpit: the hand's reach scaled, and an offset in cm
   */
  void vrSetTitanArmConfig(float scale, const VrVector3& offsetCm);

  /**
   * \brief Parts of TitanFallout's Titan within this many metres of the head are hidden while piloting
   */
  void vrSetTitanHideRadius(float metres);

  /**
   * \brief 13/11: d3d9.vrTitanHideEvery (s between the checks of BT's hidden parts; 0 = every eye) and
   * d3d9.vrTitanPilotHideSmoke (BT's smoke shapes hidden while piloting)
   */
  void vrSetTitanCostConfig(float hideEvery, bool hideSmoke);

  /**
   * \brief 13/11: once per main frame: while piloting (and 60 s after) a 'VR: Titan cost:' line every 10 s with the
   * time of our Titan code in the eyes, BT's parts hidden and drawn, and the draws per frame
   */
  void vrTitanCostFrame(IDirect3DDevice9* device);

  /**
   * \brief 13/11 (user: "that dark shadow on the ground doesn't even show; remove it, also when I'm not inside"):
   * d3d9.vrTitanNoShadow. Around the game's shadow pass (DrawWorldShadows 0x00871290, vr_render_passes.cpp), BT's 3D
   * roots are APP_CULLED and put back as they were right after: the game's own loop there then culls BT's shadow light
   * (it does the same with the player's node). Only flags of this frame: nothing reaches the save.
   * Fills the roots to cull (none with the key off) and returns how many; vrTitanShadowPassDone gets the pass's time.
   */
  uint32_t vrTitanShadowRoots(uint8_t** roots, uint32_t max);
  void vrTitanShadowPassDone(double ms, uint32_t culled);

  /// 13/11: d3d9.vrTitanNoShadow
  void vrSetTitanNoShadow(bool enabled);
  // 13/11: the other Titan mods' companions (BT7274Summon): no shadow / never a Vertibird passenger (their AI untouched)
  void vrSetTitanNativeConfig(bool noShadow, bool noAircraft);
  // 13/11: TitanFallout's BT built by the game with BT7274Summon's model and clips (d3d9.vrTitanUseBt7274Model) and its XO-16 (d3d9.vrTitanBt7274Gun)
  void vrSetTitanBt7274Model(bool model, bool gun);
  // 13/11: the BT-7274 model's extras (d3d9.vrTitanBt7274*)
  struct VrTitanBt7274Options {
    bool      smooth    = true;   // third person: drawn at the camera's smoothed target, the same frame
    bool      aimPose   = true;   // third person, firing: chest and right arm turned so the XO-16 points at the reticle
    bool      pod       = true;   // the cockpit's missile pod on its left shoulder (missiles leave it)
    bool      sweep     = true;   // following: BT7274Summon's low sweep at a foe at its feet
    bool      missiles  = true;   // following: a missile now and then at a far foe
    bool      tracers   = true;   // bt_world's tracers / smoke / sparks on it
    float     radius    = 100.0f; // its bound's half width (units): the character controller's size
    VrVector3 podOffset = { -78.0f, 8.0f, 60.0f };
    bool      clips     = true;   // third person, piloted: the game plays BT-7274's own equip / aim / attack clips on it
    float     gunRange  = 3500.0f;// the XO-16's max range for the AI (units; its own is 375 = 5.4 m), 0 = left as it is
    bool      lmgPlayerOnly = true; // TitanFallout's light machine gun 'player only': the AI never takes it back
    bool      lmgClips  = true;   // following: TitanFallout's LMG as a one-hand pistol (BT-7274's 1hp clips fire it); piloted: as it was
    bool      combatStyle = true; // TitanFallout's BT given BT7274Summon's combat style (its companion's way of fighting)
    float     aimSide   = 75.0f;  // third person: how far (degrees) the chest turns the gun toward the aim, to the sides
    bool      ledgeSnap = true;   // third person: the camera snaps its height to the model on a big vertical step (climbing)
    bool      autoFire  = true;   // following: our layer fires the XO-16 for the BT at its combat target (its skeleton plays no attack clip)
    bool      feet      = true;   // third person: when slow/standing, draw the body at BT's real place so the feet stay planted
    bool      unstick   = true;   // following: after ~1.5 s stuck on an obstacle, MoveTo it toward the player so it is never left behind
  };
  /// 13/11: the third-person camera's filter for the game-drawn BT-7274 (velocity-predicted, heading smoothed)
  bool vrTitanPilotNative();
  /// 13/11: the third-person camera's smoothed heading, this frame (the game-drawn BT-7274 is turned to it)
  void vrTitanThirdYaw(float yaw);
  /// 14/11: d3d9.vrTitanBt7274LedgeSnap (the camera's height snaps to BT's on a big vertical step)
  bool vrTitanBt7274LedgeSnap();
  /// 14/11: the hybrid (d3d9.vrTitanHybrid): the companion is the follower, the TitanFallout robot only for piloting
  void vrSetTitanHybrid(bool on);
  /// 14/11: for the wheel agent: the follower the B-trigger should target (the companion in the hybrid), 0 when not active
  bool vrTitanHybridActive();
  uintptr_t vrTitanHybridFollower();
  void vrSetTitanBt7274Options(const VrTitanBt7274Options& options);
  /// 13/11: at the main menu: gives TitanFallout's BT base BT-7274's model before a save's BT is built (once)
  void vrTitanModelTick();

  /**
   * \brief 13/11 (user: "inside the Titan, looking down, it looks like I'm on the ground; I can't see its legs"):
   * d3d9.vrTitanEyeHeight (m over BT's feet while piloting; -1 auto = Titanfall's cockpit eye at the cockpit's size, 0 off)
   * and d3d9.vrTitanPilotLegs (the outside BT's hip and legs drawn while piloting, the cockpit's own legs hidden)
   */
  void vrSetTitanEyeConfig(float eyeHeight, bool pilotLegs, bool pilotBody);

  /// 13/11: d3d9.vrTitanArms, the first-person arms reach the hands while piloting
  void vrSetTitanArms(bool enabled);

  /// 13/11: d3d9.vrTitanPilotBody and piloting now: the player's own body seated in the cockpit
  bool vrTitanPilotBodyOn();

  /// The eyes' height over BT's feet wanted while piloting (m), 0 = TitanFallout's own (no change)
  float vrTitanEyeTarget();

  /**
   * \brief Whether the cockpit and BT are drawn in the game's light (titan_cockpit_lit.nif)
   */
  void vrSetTitanCockpitLit(bool lit);

  /**
   * \brief How much the cockpit shakes (hits, steps, landing, shots), 0 for not at all
   */
  void vrSetTitanShake(float amount);

  /**
   * \brief Whether BT's gun is held steady by the cockpit's side and only aimed by the controller
   */
  void vrSetTitanGunFixed(bool fixed);

  /**
   * \brief How high the Titan jumps, in metres (0: no jump)
   */
  void vrSetTitanJumpHeight(float metres);

  /// 12/11 (d3d9.vrTitanFollowDist, game units, 1000 by default, 200 to 2000): BT's follow distance (the TitanFollowPlayer package's)
  void vrSetTitanFollowDist(float units);

  /// 12/11 (d3d9.vrTitanFollowJump, off by default): the layer's own jump arc for a BT that follows (writes its position)
  void vrSetTitanFollowJump(bool on);

  /// 13/11 (d3d9.vrTitanFollowRunSpeed, m/s, 7 by default, 0 = off: the game's own speeds): the most a BT with nobody in it
  /// runs (the game's cached run/walk speeds of the actor scaled down; no position written)
  void vrSetTitanFollowRunSpeed(float metresPerSecond);

  /// 13/11 (d3d9.vrTitanPilotRunSpeed, m/s, 0 by default since the movement rate fix = TitanFallout's own run only; 8.5 was the
  /// old default): the piloted BT's run made up to this along the stick when TitanFallout's own run is slower (position writes)
  void vrSetTitanPilotRunSpeed(float metresPerSecond);

  /// 13/11 (user: the piloted BT runs slowly, forward slower than backward, the jump pulls down):
  /// d3d9.vrTitanPilotRateFix: the follow cap's factor taken out of BT's animation movement rate when it is piloted;
  /// d3d9.vrTitanRaySkipSelf: the blocking rays skip BT's own collision and the pilot's, the run's push compared along the stick;
  /// d3d9.vrTitanJumpLandFix: the landing ray skips BT and the pilot (and near hits at the top), a piloted put-down falls instead
  /// of teleporting. All true by default
  void vrSetTitanPilotMoveFixes(bool rateFix, bool raySkipSelf, bool jumpLandFix);

  /// 13/11 (d3d9.vrTitanSettle, True): a piloted BT over 0.5 m above the ground (rays past its own collision) falls onto it
  void vrSetTitanSettle(bool on);

  /// 13/11 (d3d9.vrTitanLegsOnCockpit, True): the drawn hip and legs of d3d9.vrTitanPilotLegs follow the cockpit
  void vrSetTitanLegsOnCockpit(bool on);

  /// 13/11: d3d9.vrTitanLegsFrameLock, d3d9.vrTitanCockpitPersist, d3d9.vrTitanSteadyAim (all True)
  void vrSetTitanPilotSteady(bool legsFrameLock, bool cockpitPersist, bool steadyAim);

  /// 13/11 (d3d9.vrTitanPilotLegsBelowHip, True): with d3d9.vrTitanPilotLegs only the thighs down are drawn
  void vrSetTitanLegsBelowHip(bool on);

  /// 13/11 (d3d9.vrTitanFirstPersonGuard, True): piloting, the third-person model never left shown with the first person
  void vrSetTitanFirstPersonGuard(bool on);

  /// 13/11 (d3d9.vrTitanPipBoyDraw, True): piloting with the Pip-Boy open, the cockpit drawn whatever the game's Pip-Boy camera sees
  void vrSetTitanPipBoyDraw(bool on);

  /// 13/11 (d3d9.vrTitanFirstPersonAlpha, True): piloting, TitanFallout's `Player.SetActorAlpha 0` (its weapon away) undone on the
  /// first-person root (the cockpit, BT's arms, the hands), which the player's SetAlpha fades with SetAlphaOnNode
  void vrSetTitanFirstPersonAlpha(bool on);

  /// 13/11 (d3d9.vrTitanInstantSwap, True): a weapon picked while piloting is in BT's hand at once (the equip's reload action
  /// cut, no XO-16 reload/draw clip); vrTitanInstantSwap(): the key on and piloting
  void vrSetTitanInstantSwap(bool on);
  bool vrTitanInstantSwap();

  /// 13/11: d3d9.vrTitanThirdShots (True), vrTitanFireArc (100 degrees), vrTitanThirdAimPose (True), vrTitanThirdReticleSmooth (True),
  /// vrTitanThirdReticleFar (60 m): the third-person view's shots from BT's muzzle, the arc, BT holding the gun up, the reticle
  void vrSetTitanThirdShooting(bool shots, float fireArc, bool aimPose, bool reticleSmooth, float reticleFar);

  /// 13/11: d3d9.vrTitanThirdGunAim (True), vrTitanThirdGunAimMax (70), vrTitanShotClear (True), vrTitanThirdReload (True)
  void vrSetTitanThirdGun(bool gunAim, float gunAimMax, bool shotClear, bool reload);

  /// 13/11 (04fb): d3d9.vrTitanThirdTorso (True), vrTitanThirdTorsoMax (60), vrTitanThirdHideHands (True), vrTitanThirdPipFront (True:
  /// in the third-person view the Pip-Boy opens on the panel in front and the view stays; vr_stereo_renderer reads vrTitanThirdPipFront)
  void vrSetTitanThirdBody(bool torso, float torsoMax, bool hideHands, bool pipFront);
  bool vrTitanThirdPipFront();

  /// 13/11 (853e, d3d9.vrTitanThirdGunShow, True): the world XO-16 never culled in the third-person view, its state logged
  void vrSetTitanThirdGunShow(bool on);

  /// 13/11 (d3d9.vrTitanThirdPerson, True: the third-person view offered on A while piloting); defined in vr_stereo_renderer.cpp
  void vrSetTitanThirdPerson(bool on);

  /// 13/11 (d3d9.vrTitanHideJiggle, True): BT's hanging hoses hidden
  void vrSetTitanHideJiggle(bool on);

  /// 13/11: d3d9.vrTitanThirdReticle (True) and d3d9.vrTitanStrafeRun (True)
  void vrSetTitanThirdExtras(bool reticle, bool strafeRun);

  /// 14/11: d3d9.vrTitanWalkDiag (True): log of BT's way against its heading, the game's movement group, our clip and pushes
  void vrSetTitanWalkDiag(bool on);

  /// 14/11: d3d9.vrTitanMenuHold (True): a menu (a dialogue) open while piloting holds BT still; d3d9.vrTitanThirdSmoothHeight (True):
  /// the third-person view draws BT's height through a short predicting filter (no per-frame pops)
  void vrSetTitanMenuHold(bool hold, bool smoothHeight);

  /// 15/11: d3d9.vrTitanPushBtAxes (True): the layer's stick pushes of the piloted BT along BT's heading, not the camera's
  void vrSetTitanPushBtAxes(bool on);

  /// 15/11: d3d9.vrNetTitanDropSync (True): our BT's drop (beam, streak) sent online, his drawn here (FND1); every frame: vrTitanDropTick
  void vrSetNetTitanDropSync(bool on);

  /// 15/11: d3d9.vrTitanGameSoundVolume (0.5): the game's own sounds of TitanFallout's BT (its SOUN records, its creatures' feet/idle)
  void vrSetTitanGameSoundVolume(float volume);
  void vrTitanDropTick(float dt);

  /// 13/11 (d3d9.vrTitanShotSoundAlways, True): the XO-16's shot sounds for every shot of the player piloting
  void vrSetTitanShotSoundAlways(bool on);

  /// 22/11 (d3d9.vrTracersAllGuns, True): tracers also for the flying (non-hitscan) bullets, behind the bullet at its own speed
  void vrSetTracersAllGuns(bool on);

  /// 06/12 (user: "the VSS does not show its slow shot yet"; d3d9.vrTracerFlyingTail, True): a flying bullet's tracer as long as ~1.5 real
  /// frames of its flight, run on to where the bullet ended (impact / gone) instead of vanishing at once, and left in the scope's own
  /// view when it is out in the world (not near the scope's camera)
  void vrSetTracerFlyingTail(bool on);

  /// 06/12 (user: "the tracer has to be THICKER"; d3d9.vrTracerWidth 3, d3d9.vrTracerMinAngle 0.15; the menu's Armas > "Rastro das balas:
  /// espessura", TracerWidth=): the shot tracers' cross-section this many times the old (1-4), whatever their length, and never thinner
  /// than this angle from the eye (degrees; < 0 keeps the current)
  void vrSetTracerWidth(float times, float minAngle, const char* source);
  float vrTracerWidth();

  /// 06/12 b (user: "the VSS's looks strange: it should be SLOWER"; d3d9.vrTracerLength 2; the menu's Armas > "Rastro das balas:
  /// comprimento", TracerLength=): a flying bullet's streak behind it: 1 Curto 1 m, 2 Médio 3 m, 3 Longo (1.5 real frames of its
  /// flight, 3 to 12 m, as before); a hitscan one's 1 m for Curto, else 3 m
  void vrSetTracerLength(int32_t mode, const char* source);
  int32_t vrTracerLength();

  /// 06/12 (user: "all my guns' bullets fly as the VSS's"; d3d9.vrRealBullets, True; the VR menu's Armas > "Balas de verdade", saved as
  /// RealBullets=): the player's own hitscan bullets made to fly (the projectile form's hitscan flag lifted, its gravity set to the real
  /// one, only around the game's Projectile::Launch of that shot, then put back), at their calibre's speed; off = as before
  void vrSetRealBullets(bool on, const char* source);
  bool vrRealBulletsOn();

  /// 23/11 (user: the Millenia packs' laser sights): d3d9.vrLaserAimsShot (True) a gun with a laser beam in its model fires to the
  /// beam's dot; d3d9.vrLaserLength (True) the beam drawn to what it meets; d3d9.vrLaserDot (True) a dot there; d3d9.vrLaserRange (m)
  void vrSetLaserSight(bool aimsShot, bool length, bool dot, float range);

  /// 23/11 (user: the Another Millenia akimbo pistols show one gun, "the second gun in the LEFT hand"): d3d9.vrAkimboLeftHand (True): a model
  /// with an 'Akimbo' node (a copy of the gun in the model root's frame) has that gun drawn in the left hand, the right hand's hold mirrored;
  /// the left trigger fires the same weapon from it. False: d3d9.vrAkimboOneGun as before
  void vrAkimboLeftHandConfigure(bool on);

  /// 24/11 (user: the guns in the LEFT hand held wrong): d3d9.vrGripByType (True): a gun with no hold of its own (draw_grips.txt) takes the right
  /// hand's hold most guns of its animation type share (the hold is the animation's Weapon bone, not the gun's); False: the mesh's grip guess
  void vrGripByTypeConfigure(bool on);

  /// 26/11 (user: the left hand supporting the 'Chinese Pistol' goes wrong): d3d9.vrPistolBraceCup (True): a pistol braced by the left hand whose aim
  /// animation holds that hand off the gun (over 35 cm from the right hand) has the left hand cupping the right hand as the game's own pistol aim holds it
  void vrPistolBraceCupConfigure(bool on);

  /// 02/12 (user: the scoped pistol held with both hands disappears; the binoculars can't be looked through): d3d9.vrBraceScopedNoAim (True):
  /// braced, a one-handed gun whose scope is there (its flag, or its scope mod installed) does not press the game's aim, whose scope view stops
  /// placing the first-person model (log: 'not been placed for 20 frames' right after 'the game aims')
  void vrBraceScopedNoAimConfigure(bool on);

  /// 02/12 (user: the binoculars put to the face don't show as binoculars; log 0e50: the eye 1-12 cm behind the eyepiece but 68-85 degrees off
  /// its sight line; their NIF's '##Binoculars' is turned ~62 degrees in the model, the game's idle holds them so): d3d9.vrBinocularsAlign (True):
  /// a gun with a MODWVR 1.2 twin row is turned about the controller so the row's forward / up are the controller's
  void vrBinocularsAlignConfigure(bool on);
  /// 05/12 (d3d9.vrBinocularsGrip): with the binoculars' glass on (d3d9.vrBinocularsPanel) they are held as the hand holds a pistol (the hand on
  /// the controller, the wrist natural), not turned about the controller onto their sight line (d3d9.vrBinocularsAlign's 131 degrees)
  void vrBinocularsGripConfigure(bool natural);
  /// 05/12 (d3d9.vrCollimator, d3d9.vrCollimatorWindow cm): a gun's painted red dot made a collimated one, the shot along its line
  void vrCollimatorConfigure(bool on, float windowCm);
  /// The akimbo second gun was drawn in the left hand in the last 0.25 s
  bool vrAkimboLeftHandActive();
  /// Each frame (renderer): the triggers that fire the akimbo pair, as pressed: a new press picks the gun that fires (left or right)
  void vrAkimboTriggers(bool left, bool right);
  /// The shot being made is the akimbo LEFT gun's (vr_self_hit: the left hand is that gun's hand)
  bool vrAkimboLeftShotNow();

  /// 13/11: d3d9.vrTitanThirdSmoothModel (True) and d3d9.vrTitanSettleThirdFast (True)
  void vrSetTitanThirdModel(bool smoothModel, bool settleFast);

  /// 13/11 (d3d9.vrTitanMenuRestore, True): piloting, a menu (a dialogue) closing puts the camera back; defined in vr_stereo_renderer.cpp
  void vrSetTitanMenuRestore(bool on);

  /// 14/11 (log 1411 esferas-morte-dialogo; defined in vr_stereo_renderer.cpp): d3d9.vrHolsterKeepThroughMenu (True): a weapon
  /// held by a hand when a menu (a dialogue) opens stays in it after the menu until that grip closes again; d3d9.vrPipBoyNoOpenDead
  /// (True): dead, the wrist does not ask the game's Pip-Boy; d3d9.vrChuteNoDead (True): dead, no parachute and no move back into the air
  void vrSetDeathMenuResets(bool keepThroughMenu, bool pipBoyNoOpenDead, bool chuteNoDead);
  bool vrChuteNoDead();
  /// The player's life state (Actor +0x108) 1 (dying) or 2 (dead)
  bool vrPlayerDeadNow();
  bool vrTitanThirdReticle();

  /// 13/11: the cockpit's size against Titanfall's (1 at d3d9.vrTitanCockpitScale 0.8)
  float g_titanCockpitScaleForThird();

  /// 13/11: the first-person passes run so far, and how many the game had set up (0x011DE9D1) or not; vr_render_passes.cpp
  void vrFirstPersonPassStats(uint32_t& calls, uint32_t& setUp, uint32_t& notSetUp);

  /// 13/11: d3d9.vrTitanPartsGuard (True) and d3d9.vrTitanCasingsFromBT (True)
  void vrSetTitanPartsGuards(bool partsGuard, bool casingsFromBt);

  /// 13/11 (d3d9.vrTitanPilotRateMin, 0.9; 0 = off): the least animation movement rate of a piloted BT
  void vrSetTitanPilotRateMin(float rate);

  /// 13/11: d3d9.vrTitanJumpForward (m, 2.5; 0 = as before), d3d9.vrTitanJumpQuietSteps (True), d3d9.vrTitanRunJumpDistance (m, 10)
  void vrSetTitanJumpAir(float forwardMetres, bool quietSteps, float runMetres);

  /// 12/11: whether the reference with this form id is one of our BTs (TitanFallout's robot) found since the load: the aircraft's
  /// passenger list leaves it out
  bool vrTitanIsBtId(uint32_t id);

  /**
   * \brief Moves a jumping Titan, from the game's update of the player
   */
  void vrTitanPlayerUpdate();

  /**
   * \brief 11/11 (user: "a function for BT like follower NPCs: dismiss him or tell him to stay put"): asks our own BT
   * (nobody in it) to follow (0), stay where it is (1) or leave (2, back only by the Titan Drop Marker); given on the
   * next frame (vrTitanOrdersTick)
   */
  void vrTitanOrder(uint32_t order);

  /// 17/11 (PvP spectate): the first-person arms, hands, gun and wrist not drawn while the eyes follow a teammate
  void vrWeaponHandSpectating(bool on);

  /// For the VR menu: 0 our BT follows, 1 it stays, 2 dismissed, 3 no BT of ours near, 4 piloted
  uint32_t vrTitanOrderState();

  /// Gives the orders asked and keeps them, once a frame in the game; a load forgets the session's ones
  void vrTitanOrdersTick(bool inGame, bool loading, float dt);


  /**
   * \brief What the first-person model shows in a frame
   */
  enum class VrFirstPersonMode {
    /// The weapon in the right hand, the left hand free or on the weapon
    Hands,
    /// The weapon is holstered: both hands are free, each at its controller
    FreeHands,
    /// The left forearm carries the Pip-Boy, the right hand is hidden
    PipBoy,
    /// Nothing is drawn: the controllers point at a menu with their lasers,
    /// and the game would otherwise animate the arms in front of its camera
    Hidden,
  };

  /**
   * \brief The thrown or placed weapon in the right hand, as last drawn
   *
   * Points are in the right hand's frame (forward, up, right, see
   * vrPointFromHand) and lengths in game units, unless noted.
   */
  struct VrHeldThrown {
    /// The weapon (TESObjectWEAP*)
    const uint8_t* form = nullptr;
    /// Its type, 10 to 13
    int32_t        type = 0;
    /// Centre and radius of its model's bound
    VrVector3      centre;
    float          radius = 0.0f;
    /// Whether its model is drawn: the game hides it once it is thrown,
    /// until the next one is shown
    bool           shown = false;
    /// Whether its model is loaded, and the parts found in it
    bool           loaded = false;
    VrThrowParts   parts;
    /// Where the pin sits in the grenade, with parts.pin
    VrVector3      pin;
    float          pinRadius = 0.0f;
    /// The button, or a mine's light, which is pressed to arm it
    bool           hasButton = false;
    VrVector3      button;
    float          buttonRadius = 0.0f;
    /// The stick or bottle the lighter lights, with parts.lighter
    bool           hasFuse = false;
    VrVector3      fuse;
    float          fuseRadius = 0.0f;
    /// The lighter's flame in the left controller's frame, with
    /// parts.lighter
    bool           hasFlame = false;
    VrVector3      flame;
  };

  /**
   * \brief What the left hand did to the thrown weapon in the right hand
   */
  struct VrThrowArmState {
    /// The left hand holds the pin
    bool pinHeld = false;
    /// The pin is out of the grenade
    bool pinOut  = false;
    /// The lighter is lit
    bool lit     = false;
    /// The weapon is armed: a mine's light is lit
    bool armed   = false;
  };

  /**
   * \brief Where and how fast a weapon thrown by hand leaves it
   */
  struct VrThrowRelease {
    /// Start of the projectile in the game world
    VrVector3 origin;
    /// Unit direction it leaves along
    VrVector3 direction;
    /// Share of the game's full throw it gets, from 0 to 1
    float     share = 1.0f;
    /// Fastest it leaves, in game units per second, whatever the share
    float     maxSpeed = 0.0f;
  };

  /**
   * \brief Speeds of the last weapon thrown by hand, in game units per second
   */
  struct VrThrowSpeeds {
    /// What the game's own throw at full power would have given
    float full  = 0.0f;
    /// What the projectile was given
    float given = 0.0f;
  };

  /**
   * \brief Puts the first-person weapon in the hand and shoots where it points
   *
   * Two calls of the game are redirected, see findings/weapon.md:
   *
   * - Main::PlaceCamera draws the first-person model (arms and weapon)
   *   around the origin and updates it right before it is culled. After
   *   that update the whole model is moved so that its weapon node lands
   *   on the hand, turned from the game's camera to the hand, and updated
   *   again. The first-person camera is moved to the eye, so that the model
   *   is seen with the right parallax in each eye. The left forearm is
   *   then moved so that the left hand lands on the left controller, unless
   *   the left hand holds the weapon: the left hand then stays where the
   *   game animates it on the weapon, and a gun points along the line
   *   between the hands. A two-handed melee weapon still follows the right
   *   hand alone, which swings it. The meshes skinned to the upper arms
   *   are culled, so that only the hands are drawn.
   * - TESObjectWEAP::Fire creates the player's projectiles from the muzzle
   *   the game animated in front of its camera. They start from the muzzle
   *   drawn in the hand instead, along the barrel as it is drawn, with the
   *   game's spread kept. The game's auto-aim, which would turn them
   *   towards the point under the centre of its camera, the head, leaves
   *   them alone. A flame, or a laser beam while it fades, stays on the
   *   shooter's projectile node every frame: while FlameProjectile or
   *   BeamProjectile places it, that node is put at the muzzle drawn in
   *   the hand.
   * - AnimData::MorphOrBlendToSequence starts the game's animations. When
   *   the other hand supports a pistol, the game's aim animation starts
   *   without blending from the previous pose, so the left hand is on the
   *   weapon at once instead of reaching for it.
   * - While the Pip-Boy is shown, the model stays where the game puts it,
   *   the left forearm, which carries the Pip-Boy, is moved to the left
   *   controller as the free hand is, and the right hand and the weapon
   *   are hidden. RenderPipBoy updates the model again before it draws the
   *   Pip-Boy screen, so the forearm is moved again after that update.
   * - While a menu is pointed at with the lasers, the whole model is
   *   hidden.
   * - The weapon's magazine, a part of its model, is drawn in the left
   *   hand while the left hand holds it, sliding along its well while it
   *   is in it, and hidden while it is neither in the hand nor in the
   *   weapon, see VrMagazineHand. The game's reload animation of the
   *   weapon tells how the hand holds it and along which direction it
   *   comes out, see vrReadReloadAnimation. A weapon loaded round by
   *   round, or a break action, has the round its reload animation
   *   carries in in the place of the magazine: it is drawn between the
   *   thumb and the index finger of the left hand, shown even if the game
   *   hides it, and goes into the place the animation puts it.
   * - The weapon's rack part (slide, charging handle, bolt) is drawn back
   *   while the left hand pulls it, see VrRackHand, and locked back while
   *   nothing is chambered, along the way the reload animation pulls it,
   *   the left hand holding it as the animation does.
   * - A weapon thrown by hand (see VrHandThrow) leaves from where and as
   *   fast as the hand let it go, not from the game's animation: while it
   *   is fired, the projectile starts at the release, along the hand's
   *   motion, and Projectile::AddInitialVelocity's speed (and a missile's
   *   speed multiplier) gives it a share of the game's own throw. A
   *   grenade's pin follows the left hand that holds it and is hidden once
   *   pulled out, the lighter of the dynamite and the fire bomb is in the
   *   left hand, its flame lit while the left trigger is held, and a
   *   mine's light is lit once it is armed.
   *
   * Only used on the game's main thread.
   */
  /// 09/11: the parachute over the player, its model's origin at these feet, turned to this heading (radians), open this much (0 to 1)
  void vrParachuteSet(bool on, const VrVector3& feet, float heading, float open);
  /// 09/11: a passenger's, jumping with him
  void vrParachuteSetRider(uint32_t rider, bool on, const VrVector3& feet, float heading, float open);
  /// 09/11 (user: "first and third person"): under a parachute the game's own third-person view, its model and animation, and the eyes behind it
  bool vrParachuteThirdPerson();
  void vrParachuteSetThirdPerson(bool third);
  /// The view chosen for it: the VR page's option, the left stick's click while in the air
  bool vrParachuteWantsThird();
  void vrSetParachuteWantsThird(bool third);

  class VrWeaponHand {

  public:

    /// 05/11: what the world's positions lose to come to the space the first-person model is drawn in
    bool drawShift(VrVector3& shift) const {
      shift = m_drawShift;
      return m_hasDrawShift;
    }


    ~VrWeaponHand();

    /**
     * \brief Redirects the game's calls
     * \returns \c nullptr if the executable is not the supported version
     */
    static std::unique_ptr<VrWeaponHand> install();

    /**
     * \brief Makes the Titan jump, piloting: moved up and down in the game's update of the player
     */
    void requestTitanJump();

    /// 13/11 (d3d9.vrTitanJumpQuietSteps): in the layer's jump (not a settle), the move keys are let go for TitanFallout's script
    bool titanAirKeysOff() const;

    /// 13/11 (d3d9.vrTitanThirdPerson): the piloted BT's feet and heading
    bool titanChase(VrVector3& feet, float& heading) const;

    /// 13/11: getting out (B held, its script asked) or ejecting
    bool titanLeaving() const;

    /**
     * \brief Makes the Titan dash (Titanfall's dodge), piloting: this way in the body's axes (x right, y forward),
     * moved in the game's update of the player while nothing stops it, if a dash is charged
     */
    void requestTitanDash(const VrVector2& direction);

    /**
     * \brief Draws Titanfall's BT in place of TitanFallout's robots, walking; once a frame
     */
    void updateTitanWorld(float dt);

    /**
     * \brief 27/10: places the tracers of the player's shots in the world; once a frame, in the game
     */
    void placeShotTracers();

    /**
     * \brief 23/11 (d3d9.vrLaserLength / vrLaserDot): a laser sight's beam drawn in the world to what it meets, and its dot; once a
     *    frame, in the game (the line from the gun's last placement)
     */
    void placeLaserBeam();
    void placeLaserSight(uint8_t* weapon, const uint8_t* form, const VrVector3& drawnRoot, uint8_t* muzzle);
    void findLaserBeam(uint8_t* weapon, const uint8_t* form);
    void makeLaserCopies(uint8_t* beam);
    void dropLaserCopies();
    bool placeLaserCopy(uint8_t* node, uint8_t* graph, const VrGameRotation& world, const VrVector3& at, const VrVector3& centre, float radius);
    float laserReach(const VrVector3& from, const VrVector3& way, float range, bool& met, bool& onActor);
    bool laserShotLine(const VrVector3& muzzle, VrVector3& way, float& reach, bool& met, bool& onActor);

    /**
     * \brief 16/11 (user: "when I shoot, the bullet stays stuck in front of the scope"): while the scope's own view is drawn, from
     *    the lens along the barrel, what hangs on the muzzle in front of it (the bullets' tracers, the Titan's, the muzzle flash's
     *    copies: the main gun's and the second gun's) is left out; put back after (the flags it had)
     */
    void scopePassHide(bool hide);

    /**
     * \brief 13/11: MODWVR 1.1.4's purple balls at the places worn on the body while one is moved (VrBodySlot): the game's primitive sphere, hung in the world's scene graph; once a frame
     */
    /// \p eye: 0 / 1 just before that eye's world draw, -1 at the frame's start
    void placeSlotBalls(int32_t eye = -1);
    // 29/11 (vr_warthog_diag, d3d9.vrWarthogTurretSight): the Warthog turret's red dot, the game's primitive sphere as the purple balls
    void placeWarthogSight();
    void*    m_sightPrim    = nullptr;
    uint8_t* m_sightNode    = nullptr;
    float    m_sightRadius  = 0.0f;
    bool     m_sightFailed  = false;
    bool     m_sightShown   = false;
    void*    m_slotBallPrims[13]  = { };
    uint8_t* m_slotBallNodes[13]  = { };
    float    m_slotBallRadius[13] = { };
    bool     m_slotBallsFailed   = false;
    bool     m_slotBallsChecked  = false;
    bool     m_slotBallsShown    = false;

    struct TitanTracer {
      VrVector3 from;
      VrVector3 way;
      std::chrono::steady_clock::time_point start;
      bool      live = false;
      float     range = 1e9f;
    };

    struct TitanWorld {
      uintptr_t               actor = 0;
      uint8_t*                root  = nullptr;
      void*                   model = nullptr;
      // 13/11 (d3d9.vrTitanUseBt7274Model): TitanFallout's BT built by the game with BT-7274's model and clips (no bt_world,
      // no bank, no cap): its own 3D, the parts we culled for the first-person view, its Weapon node and muzzle
      bool                    native        = false;
      uint8_t*                nativeRoot    = nullptr;
      uint8_t*                nativeWeapon  = nullptr;
      uint8_t*                nativeMuzzle  = nullptr;
      std::vector<uint8_t*>   nativeCulled;
      float                   nativeGunWait = 0.0f;
      // 13/11: its third-person draw shift, aim pose, missile pod, combat (sweep, missiles) and its logs
      bool                    nativeShifted = false;
      uint8_t*                nativeSpine   = nullptr;
      uint8_t*                nativeArm     = nullptr;
      uint8_t*                nativeChest   = nullptr;
      uint8_t*                nativePod     = nullptr;
      float                   nativeAimW    = 0.0f;
      float                   nativeSweepWait   = 0.0f;
      float                   nativeMissileWait = 4.0f;
      float                   nativeFireWait    = 0.0f;   // 14/11: d3d9.vrTitanBt7274AutoFire (the follower's XO-16 cadence)
      float                   nativeCombatLog   = 0.0f;
      uintptr_t               nativeTarget  = 0;
      uint32_t                nativeShots   = 0;
      uint32_t                nativeTracers = 0;
      bool                    nativePiloted = false;
      std::chrono::steady_clock::time_point nativeKneelAt = { };  // 14/11: the last boarding/exit kneel, to not replay it on a flicker
      bool                    nativeKneelHas = false;
      std::array<uint8_t*, 10> legs = { };
      std::array<uint8_t*, 2>  hatch = { };
      VrVector3               last  = { };
      float                   speed = 0.0f;
      float                   phase = 0.0f;
      VrVector3               hold  = { };
      // 11/11: where it stood when the player took off in an aircraft (or rode one), kept there till he is down again
      VrVector3               parked = { };
      bool                    parkedOn = false;
      // 11/11: in a guest's game, ours (not a co-op copy of the host's): told to the co-op once (left alone)
      int                     ownInGuest = -1;
      // 11/11 (user: "like follower NPCs: dismiss him or tell him to stay put"): the VR menu's order (-1 not read yet
      // from the save, 0 follows, 1 stays, 2 dismissed) and the place it was told to stay at
      int                     order  = -1;
      VrVector3               stayAt = { };
      uint32_t                stayLogs = 0;
      // Whether it was last logged as ours for those orders (-1 not yet)
      int                     ownSaid = -1;
      bool                    holding = false;
      // With nobody in it: where it last was a metre away from, how long since, walked by the layer (stuck)
      VrVector3               moveCheck = { };
      float                   stillTime = 0.0f;
      bool                    ownWalk   = false;
      float                   ownBlocked = 0.0f;
      // 29/10: how long it has been high above the ground under it (s)
      float                   highTime  = 0.0f;
      // 12/11 (user: BT does not jump or climb when following): the jump the layer gives it when stuck or when the player is
      // above (an arc from where it is to the ground by the player's side); the time since the last one ended (s)
      bool                    followJumping = false;
      float                   followJumpT   = 0.0f;
      float                   followJumpDur = 0.0f;
      float                   followJumpPeak = 0.0f;
      VrVector3               followJumpFrom = { };
      VrVector3               followJumpTo   = { };
      float                   sinceFollowJump = 99.0f;
      float                   aboveTime = 0.0f;
      // 12/11 (user: "farther away, WITHOUT teleporting to me"): the follow is the game's AI alone; the layer's one safety move (other cell /
      // lost far away), its cooldown, the time spent in another cell or lost, the ground fix after a MoveTo, the log's wait and the
      // number of position writes the layer made to this BT while it follows
      float                   safetyCool  = 0.0f;
      float                   otherTime   = 0.0f;
      bool                    safetySnap  = false;
      float                   safetySnapT = 0.0f;
      float                   followLogWait = 0.0f;
      uint32_t                followMoves = 0;
      // 12/11 (user: the park point flickers): while parked the follow package is held off (the Rex wait package); the last
      // put-back's log wait and where the BT was last seen parked (to tell a walk from a teleport)
      bool                    parkAi      = false;
      float                   parkLogWait = 0.0f;
      VrVector3               parkSeen    = { };
      // 12/11: where it last stood while the player was NOT aboard an aircraft (the park point's source: the point sampled at boarding
      // was on the aircraft's roof, the BT having been taken up by the passenger list the same frame)
      VrVector3               freeAt      = { };
      bool                    hasFree     = false;
      float                   ammoWait   = 0.0f;
      float                   fightLogWait = 0.0f;
      uint32_t                shots      = 0;
      uint32_t                movedShots = 0;
      std::array<uint8_t*, 3> spine = { };
      VrVector3               spineBind = { };
      uint8_t*                eye   = nullptr;
      uint8_t*                gun   = nullptr;
      uint8_t*                fingers[2][9] = { };
      uint8_t*                thumbs[2][2]  = { };
      float                   heading = 0.0f;
      // 27/10: piloted and seen from outside in V.A.T.S.: the player's shots leave its XO-16
      bool                    cinema  = false;
      float                   turn    = 0.0f;
      float                   time    = 0.0f;
      float                   eyeYaw  = 0.0f;
      VrVector3               rShoulderBind = { };
      VrVector3               rElbowBind    = { };
      VrVector3               rWristBind    = { };
      uint32_t                parts   = 0;
      // Titanfall's embark: its nodes, as the clip names them
      std::vector<uint8_t*>   clipNodes;
      bool                    clipBound = false;
      bool                    clipOn    = false;
      std::vector<VrVector3>  clipBind;

      // 25/10 (user: BT fighting for real; smoke and sparks when hurt): the robot's combat target, the chest
      // turned to it, where the XO-16's muzzle is (the world); the smoke's puffs, the sparks and the tracers
      struct Puff {
        VrVector3 at, drift;
        float     age  = 0.0f;
        float     life = 0.0f;
        bool      live = false;
      };
      uintptr_t               target     = 0;
      float                   aimYaw     = 0.0f;
      float                   aimPitch   = 0.0f;
      VrVector3               muzzle     = { };
      bool                    hasMuzzle  = false;
      bool                    fxBound    = false;
      uint8_t*                smoke[14][3] = { };
      uint8_t*                sparks[6]  = { };
      uint8_t*                tracerNodes[8] = { };
      Puff                    puffs[14]  = { };
      Puff                    sparkFx[6] = { };
      TitanTracer             tracers[8] = { };
      uint32_t                tracerNext = 0;
      float                   smokeWait  = 0.0f;
      float                   sparkWait  = 0.0f;
      float                   health     = 1.0f;

      // 25/10 (user: BT walking, running, starting, stopping, turning and idling as in Titanfall, aiming by pose,
      // flinching when hit): the clips of Titanfall's bank on its nodes. The clip playing, the one it fades from,
      // what it is doing, the aim's weight, the flinch over it
      struct Play {
        int32_t clip = -1;
        float   time = 0.0f;
        float   rate = 1.0f;
        bool    loop = true;
      };
      std::vector<uint8_t*>   bankNodes;
      bool                    bankBound  = false;
      bool                    gunOnProp  = false;
      Play                    cur, prev;
      float                   fade       = 1.0f;
      uint32_t                mode       = 0;
      float                   still      = 0.0f;
      float                   scanWait   = 30.0f;
      float                   combatTime = 100.0f;
      float                   turnTime   = 0.0f;
      bool                    ran        = false;
      VrVector2               velocity   = { };
      // 12/11 (user: "the BT following looks jerky"): the ground velocity from the displacement over REAL time (the actor's place
      // only changes on the game's ticks, a frame's own step jumps with the frame time), summed over a short window and filtered
      // (0.25 s), horizontal only; the model's turn towards it (0.3 s); the speeds summed for the follow log
      VrVector3               velAcc     = { };
      float                   velAccT    = 0.0f;
      VrVector3               velWorld   = { };
      bool                    velHas     = false;
      // 12/11 (user: "the BT keeps being PULLED toward me"): the place and real time of the last frame the following BT was
      // seen at, for the one-frame jump detector (log only), the last process level seen and the logs said
      VrVector3               seenAt     = { };
      std::chrono::steady_clock::time_point seenTime = { };
      bool                    seenHas    = false;
      int                     seenMoves  = 0;
      int                     seenLevel  = -9;
      int                     tpLogs     = 0;
      std::chrono::steady_clock::time_point tpLogAt = { };
      // 13/11 (d3d9.vrTitanFollowRunSpeed): the speed cap of a BT with nobody in it: the game's own cached run/walk (units/s),
      // the bits of what was written (to tell the game's values from ours), the learnt correction of the model (actual speed /
      // cached x scale), the measuring window (real time, horizontal) and its logs
      bool                    capOn      = false;
      float                   capRawRun  = 0.0f;
      float                   capRawWalk = 0.0f;
      uint32_t                capWroteRun  = 0;
      uint32_t                capWroteWalk = 0;
      float                   capK       = 1.0f;
      float                   capCorr    = 1.0f;
      VrVector3               capAt      = { };
      bool                    capHas     = false;
      std::chrono::steady_clock::time_point capTime = { };
      float                   capWinT    = 0.0f;
      float                   capWinD    = 0.0f;
      float                   capSpeed   = 0.0f;
      float                   capPeak    = 0.0f;
      float                   capSlowT   = 0.0f;
      float                   capLogWait = 0.0f;
      int                     capAdjLogs = 0;
      bool                    capNoCache = false;
      int                     capPilot   = -1;      // 13/11: piloted when last seen (-1 not yet), for the enter/exit log
      // 13/11 (d3d9.vrTitanPilotRateFix): its third-person animation's movement rate (Animation +0x10C) learnt while it follows,
      // the cap's k taken out (rate / k, the last seen while running and while walking), and the rate set at the pilot's ENTER
      float                   rateRun    = 0.0f;
      float                   rateWalk   = 0.0f;
      bool                    rateFixed  = false;
      float                   rateStale  = -1.0f;
      float                   rateTarget = 0.0f;
      float                   rateSeen   = -1.0f;
      uint32_t                rateLogs   = 0;
      bool                    coopIgnored = false;   // told to New Vegas Co-op as ours alone (solo or host)
      int                     levelLogs  = 0;
      std::chrono::steady_clock::time_point velAt = { };
      float                   yawOff     = 0.0f;
      char                    way        = 'f';
      float                   speedSum   = 0.0f;
      uint32_t                speedN     = 0;
      float                   aimWeight  = 0.0f;
      Play                    flinch;
      float                   lastHealth = -1.0f;
      uint8_t*                clipHand  = nullptr;
      // 11/11: the other player's Titan drawn here (no actor): it aims where he aims
      bool                    remoteAim = false;
      // 12/11: a co-op copy of the other player's BT, hidden while his picture is drawn from his stream (-1 not said)
      int                     streamHidSaid = -1;
      // 13/11 (d3d9.vrTitanLegsOnCockpit): BT's root from the raw eyes (its own axes, averaged), the drift logged
      VrVector3               legsOff    = { };
      bool                    legsHas    = false;
      float                   legsMostAcross = 0.0f;
      float                   legsMostUp = 0.0f;
      float                   legsLogWait = 0.0f;
      uint32_t                legsLogs   = 0;
      float                   legsLearn  = 0.0f;
      bool                    legsJitHas = false;
      VrVector3               legsRawRel = { };
      VrVector3               legsDrawnRel = { };
      float                   legsJitRaw = 0.0f;
      float                   legsJitDrawn = 0.0f;
      VrVector3               legsLastOff = { };
      float                   partsCheck = 0.0f;
      std::vector<uint8_t*>   jiggles;
      bool                    jiggleFound = false;
      float                   watchWait  = 0.0f;
      uint32_t                watchLogs  = 0;
      uint32_t                watchPlaced = 0;
      uint32_t                watchFpCalls = 0;
      uint32_t                watchFpYes = 0;
      uint32_t                watchFpNo  = 0;
      uint32_t                watchFpFixes = 0;
      float                   legsDiagWait = 0.0f;
      uint32_t                legsDiagLogs = 0;
    };

    // 25/10 (user: the embark as Titanfall's, BT taking him in his hand): Titanfall 2's at_mount_stand_front,
    // baked for the world BT's nodes (tools\bake_bt_anim.py, Data\meshes\fnvvr\bt_embark.btan): per frame and node
    // the local rotation (row by row) and translation
    struct TitanClip {
      uint32_t                 frames = 0;
      float                    fps    = 30.0f;
      std::vector<std::string> names;
      std::vector<float>       data;
    };

    bool loadTitanClip();
    static bool readTitanClip(const char* file, TitanClip& clip);

    // Titanfall's bank for the world BT (tools\bake_bt_bank.py, Data\meshes\fnvvr\bt_anims.btbk): per clip and
    // frame and node a quaternion and a translation
    struct BankClip {
      std::string        name;
      uint32_t           frames = 0;
      float              fps    = 30.0f;
      float              speed  = 0.0f;
      float              turn   = 0.0f;
      bool               delta  = false;
      std::vector<float> data;
    };

    bool loadTitanBank();
    int32_t bankClip(const char* name) const;
    void sampleBank(int32_t clip, float time, bool loop, float* out) const;
    void animateTitanWorld(TitanWorld& world, uint8_t* bt, float dt, const VrVector3& moved, const VrGameRotation& facing,
                           const VrTitanNetAnim* net = nullptr);
    /// 13/11: the piloted BT's world XO-16 in the third-person view: Titanfall's reload (d3d9.vrTitanThirdReload), else pointed at
    /// the aim while firing (d3d9.vrTitanThirdGunAim)
    void thirdPersonGun(TitanWorld& world);
    std::vector<std::string> m_bankNodes;
    std::vector<BankClip>    m_bank;
    bool                     m_bankTried  = false;
    bool                     m_bankLoaded = false;
    std::vector<float>       m_bankPose, m_bankPose2, m_bankPose3;

    /// The world BT's smoke, sparks and tracers, placed in the world, facing the eyes
    void placeTitanWorldFx(TitanWorld& world, uint8_t* bt, float dt, bool shown);
    /// 13/11 (d3d9.vrTitanUseBt7274Model): TitanFallout's BT drawn by the game with BT-7274's model: culled in the first-person
    /// cockpit, its attached weapon model hidden, its muzzle for the shots, BT-7274's XO-16 given to it while it follows
    void updateTitanNativeModel(TitanWorld& world, uint8_t* root, float dt);
    /// 14/11: the hybrid swap (d3d9.vrTitanHybrid): hide the BT7274Summon companion while a TitanFallout robot is in use, show it otherwise
    void hybridTick(uint8_t* object, float dt);
    uint32_t  m_fxRandom   = 7274;
    std::chrono::steady_clock::time_point m_lastWorldEngage = { };
    std::chrono::steady_clock::time_point m_lastWorldKill   = { };
    TitanClip m_embarkClip;
    // 25/10 (user: the dismount as Titanfall's): at_dismount_stand, played on the Titan just left
    TitanClip m_dismountClip;
    bool      m_dismountLoaded   = false;
    uintptr_t m_titanLastPiloted = 0;
    bool      m_embarkClipTried  = false;
    bool      m_embarkClipLoaded = false;
    bool      m_embarkPlaying    = false;
    VrVector3 m_embarkHand       = { };
    float     m_embarkClock      = 0.0f;

    bool loadTitanWorld();

    static uint8_t* findTitanNode(uint8_t* root, const char* name);

    void*                   m_titanWorldModel  = nullptr;
    bool                    m_titanWorldFailed = false;
    float                   m_titanWorldScan   = 0.0f;
    std::vector<TitanWorld> m_titanWorld;

    // 11/11 (user: "my robot walking in my game and his in his, like the aircraft"): the other player's Titan where this
    // game has no co-op copy of it: a copy of our BT hung on a node of the world (the one his aircraft hangs on), placed
    // where his stream says (vr_net.cpp, TitanBodyPacket) and posed by Titanfall's bank from how it moves; no actor, no
    // collision, no script. Taken away by vr_net (his stream stopped, another cell, a co-op copy found) or by a load
    struct TitanRemote {
      uint64_t       key        = 0;
      TitanWorld     world;
      void*          parent     = nullptr;
      uintptr_t      wantParent = 0;
      VrVector3      at         = { };
      VrGameRotation facing;
      float          scale      = 1.0f;
      float          health     = 1.0f;
      VrVector3      aim        = { };
      bool           aimed      = false;
      std::chrono::steady_clock::time_point setAt = { };
      bool           shown      = false;
      bool           failed     = false;
      uint32_t       hiddenWhy  = 0xFFFFFFFF;
      uint32_t       frames     = 0;
      VrVector3      lastAt     = { };
      bool           hasLast    = false;
      float          logWait    = 0.0f;
      // 12/11: his bank state for this frame (vr_net, TitanAnimPacket), the co-op's copy of his BT hidden for it, the
      // way it was last posed (-1 not said, 0 from its motion, 1 from his bank state)
      VrTitanNetAnim anim;
      bool           hasAnim    = false;
      std::chrono::steady_clock::time_point animAt = { };
      uintptr_t      copyActor  = 0;
      int            posedSaid  = -1;
      uintptr_t      nearOwnSaid = 0;  // 12/11: our own BT said to lie within 3 m of this picture (not a copy of it)
      // 13/11: in his jump's air (vr_net, FNB3; vrTitanRemoteAir), when said: its legs held, not walked
      bool           airborne   = false;
      std::chrono::steady_clock::time_point airAt = { };
    };
    std::vector<TitanRemote> m_titanRemote;
    bool m_animAirborne = false;  // 13/11: animateTitanWorld for a picture in the air (set around the call)

    void updateTitanRemote(float dt, uint8_t* object);
    void dropTitanRemote(TitanRemote& remote);
    void setTitanRemote(uint64_t key, uintptr_t parent, const VrVector3& at, const VrGameRotation& facing, float scale,
                        float health, const VrVector3& aim, bool aimed);
    void goneTitanRemote(uint64_t key, const char* why);

    void titanPunch(const VrVector3& fist, bool closed);

    VrVector3                               m_titanFist         = { };
    bool                                    m_hasTitanFist      = false;
    bool                                    m_titanPunchUpdated = false;
    bool                                    m_checkedTitanPunch = false;
    bool                                    m_canTitanPunch     = false;
    uint32_t                                m_titanPunchLogs    = 0;
    std::vector<std::pair<uintptr_t, float>> m_titanPunched;

    void updateTitanJump();

    void updateTitanDash();

    /**
     * \brief The game's Havok ray (camera pick layer: buildings, rocks, the ground, not actors) from one point to
     * another in the world; on a hit, how far along it (0 to 1)
     */
    /// 09/11: the parachutes, every frame: as vrParachuteSet and vrParachuteSetRider left them
    void placeParachute();
    // 10/11: ours, the passengers' five, the other players' three (co-op)
    static constexpr uint32_t MostChutes = 9;

    bool titanRay(const VrVector3& from, const VrVector3& to, float& fraction);

    /// 13/11: titanRay's cast, with what it hit (the pick's collidable, 0 when clear)
    bool titanRayCast(const VrVector3& from, const VrVector3& to, float& fraction, uintptr_t& collidable);

    /// 13/11 (d3d9.vrTitanRaySkipSelf / vrTitanJumpLandFix): titanRay that goes on past BT's own collision and the pilot's
    /// (by reference, else by place); use 0 = a blocking ray, 1 = the jump's landing ray (also past what is above BT's feet,
    /// and past hits within 1 m of the start unless BT comes down), 2 = the put-down's side rays (past what is 0.5 m over its
    /// feet), 3 = the settle's support rays (past what is 0.3 m over its feet and thin things: clutter, weapons, projectiles,
    /// bipeds, debris, shell casings, small transparent, dead bipeds, character controllers). why: what it hit, for the log
    bool titanRaySkip(uint8_t* titan, const VrVector3& from, const VrVector3& to, float& fraction, int use, std::string* why);
    std::string titanHitText(uintptr_t collidable, uint8_t*& ref, int& kind);

    /// Something solid this close ahead of the Titan, along the way (game units), at its knees or chest
    bool titanBlocked(uint8_t* titan, const VrVector3& way, float distance);

    bool     m_checkedRay = false;
    bool     m_canRay     = false;
    uint32_t m_rayLogs    = 0;

    // 25/10 (user: BT's dodges on the grips): the dash's way (world), start and the place last asked for (to see
    // when something stopped it), its charges (2, coming back one at a time)
    bool                                  m_titanDashing   = false;
    VrVector3                             m_dashWay        = { };
    std::chrono::steady_clock::time_point m_dashStart      = { };
    float                                 m_dashDone       = 0.0f;
    VrVector3                             m_dashAsked      = { };
    bool                                  m_hasDashAsked   = false;
    float                                 m_dashStep       = 0.0f;
    float                                 m_dashCharge     = 2.0f;
    std::array<uint8_t*, 2>               m_hudDashPips    = { };

    void updateTitanFollow();

    /// The reload control was pressed while piloting: BT's left hand follows the reload's animation for a while
    void startTitanReload() {
      m_titanReload = 2.8f;
    }

    float     m_titanReload      = 0.0f;
    VrGameCameraPose m_titanAimPose = { };
    VrVector3 m_titanAim         = { };
    bool      m_hasTitanAim      = false;
    VrVector3 m_titanGunPlace    = { };
    bool      m_hasTitanGunPlace = false;
    float     m_titanReloadBlend = 0.0f;
    uint32_t  m_titanGunFace     = 0;
    float     m_titanHatchClock  = 100.0f;
    bool      m_titanHatchMode   = false;
    bool      m_titanHatchLeft   = false;
    VrVector3 m_titanGripFromEye = { };
    bool      m_hasTitanGrip     = false;
    VrVector3 m_titanShift       = { };

    std::chrono::steady_clock::time_point m_followTime    = { };
    bool                                  m_hasFollowTime = false;
    bool                                  m_checkedFollow = false;
    bool                                  m_canFollow     = false;
    uint32_t                              m_followLogs    = 0;

    uintptr_t                             m_titanJumper     = 0;
    float                                 m_titanJumpBase   = 0.0f;
    std::chrono::steady_clock::time_point m_titanJumpTime   = { };
    bool                                  m_titanJumping    = false;
    std::chrono::steady_clock::time_point m_titanLandedAt   = { };  // 13/11: the last landing of our jump (vr_net FNB3)
    // 27/10: piloting, the player's controller's gravity (as it was) and the screen splatters' settings (as they were)
    bool                                  m_titanGravitySet = false;
    float                                 m_titanGravityWas = 1.0f;
    uintptr_t                             m_titanGravityOn  = 0;
    bool                                  m_splattersOff    = false;
    uint8_t                               m_splattersWere[4] = { 1, 1, 1, 1 };
    // 25/10 (user: jumping onto rocks and houses BT went into them; landing lower the pilot seemed to get out and
    // back): the jump only rises; from its top the game's own fall (with its collision) brings BT down
    bool                                  m_titanFalling    = false;
    std::chrono::steady_clock::time_point m_titanFallTime   = { };
    float                                 m_titanFallZ      = 0.0f;
    float                                 m_titanFallLow    = 0.0f;
    uint32_t                              m_titanFallStill  = 0;
    // 11/11: the jump started running (its push in the air is the run's)
    bool                                  m_titanJumpRan    = false;
    bool                                  m_titanFallOwn    = false;
    bool                                  m_loggedTitanJump = false;
    // 13/11 (d3d9.vrTitanJumpLandFix / vrTitanRaySkipSelf): the blocking and landing rays' logs
    uint32_t                              m_blockLogs       = 0;
    std::chrono::steady_clock::time_point m_blockLogAt      = { };
    uint32_t                              m_landRayLogs     = 0;
    uint32_t                              m_fallInsteadLogs = 0;
    // 13/11 (d3d9.vrTitanSettle): the fall under way is a settle (no landing sound or shake under 1.5 m, the run kept as it is)
    bool                                  m_titanSettling   = false;
    // 13/11 (d3d9.vrTitanCockpitPersist / vrTitanSteadyAim)
    void                                  keepTitanCockpit(uint8_t* root, const VrVector3& shift, void* updateData);
    bool                                  m_cockpitPlacedThis = false;
    // 13/11 (d3d9.vrTitanThirdReticle / vrTitanStrafeRun)
    std::vector<uint8_t*>                 m_thirdCulled;
    uint8_t*                              m_thirdCullOf   = nullptr;
    uint8_t*                              m_thirdGun      = nullptr;
    bool                                  m_thirdGunMine  = false;
    bool                                  m_thirdCullSaid = false;
    uint32_t                              m_thirdCullLogs = 0;
    float                                 m_runForward    = 8.0f;
    float                                 m_strafeLogWait = 0.0f;
    uint32_t                              m_strafeLogs    = 0;
    // 13/11: the path the last first-person placement took, and d3d9.vrTitanFirstPersonGuard's count
    const char*                           m_placePath   = "";
    // 13/11 (d3d9.vrTitanPipBoyDraw): the cockpit's parts marked always-drawn while the Pip-Boy is open piloting
    std::vector<uint8_t*>                 m_pipDrawParts;
    uint8_t*                              m_pipDrawOf    = nullptr;
    bool                                  m_pipDrawOn    = false;
    float                                 m_pipDrawAfter = 0.0f;
    uint32_t                              m_pipDrawFrames = 0;
    uint32_t                              m_pipDrawPlaced = 0;
    uint32_t                              m_pipDrawLogs  = 0;
    uint32_t                              m_fpGuardFixes = 0;
    uint32_t                              m_fpGuardLogs  = 0;
    // 13/11 (d3d9.vrTitanCasingsFromBT): the gun's casings' node and its own place
    uint8_t*                              m_casingNode = nullptr;
    VrGameRotation                        m_casingRot;
    VrVector3                             m_casingPos  = { };
    bool                                  m_casingHas  = false;
    const uint8_t*                        m_casingForm = nullptr;
    uint32_t                              m_casingLogs = 0;
    const uint8_t*                        m_cockpitWeaponSeen = nullptr;
    std::string                           m_cockpitWatchName;
    float                                 m_cockpitWatch      = 0.0f;
    uint32_t                              m_cockpitGuardPlaced = 0;
    uint32_t                              m_cockpitRootCulled = 0;
    uint32_t                              m_cockpitUnculled   = 0;
    uint32_t                              m_cockpitReattached = 0;
    uint32_t                              m_cockpitKeepLogs   = 0;
    bool                                  m_rootUncullOwned   = false;
    float                                 m_rootUncullAge     = 0.0f;
    std::vector<uint8_t*>                 m_rootChildrenCulled;
    float                                 m_aimStrayMost      = 0.0f;
    float                                 m_aimStrayWait      = 0.0f;
    uint32_t                              m_aimStrayLogs      = 0;
    // 13/11 (d3d9.vrTitanJumpForward): BT's horizontal velocity as drawn (game units/s), the jump in the air: start, last place
    // written, takeoff velocity, time, logs
    void                                  trackTitanGround();
    std::chrono::steady_clock::time_point m_groundTime      = { };
    VrVector3                             m_groundLast      = { };
    VrVector3                             m_groundVel       = { };
    bool                                  m_groundHas       = false;
    bool                                  m_airHas          = false;
    VrVector3                             m_airFrom         = { };
    VrVector3                             m_airLast         = { };
    VrVector3                             m_airV0           = { };
    float                                 m_airT            = 0.0f;
    float                                 m_airFade         = 0.12f;   // s, the takeoff speed's fade (a running jump's longer)
    // 13/11: the fastest BT went across in the last 0.5 s on the ground (game units/s), and that velocity: a running jump's takeoff
    float                                 m_groundPeak      = 0.0f;
    VrVector3                             m_groundPeakVel   = { };
    float                                 m_groundPeakAge   = 0.0f;
    float                                 m_runSeenAge      = 99.0f;   // s since the run flag was last on (on the ground)
    uint32_t                              m_airLogs         = 0;
    uint32_t                              m_settleLogs      = 0;
    float                                 m_settleDiagWait  = 0.0f;

    /**
     * \brief The game's camera turned with the body, the same for both eyes: the Titan's cockpit is placed at it
     */
    void setBodyCamera(const VrGameCameraPose& pose, const VrVector3& viewOffset) {
      m_bodyCamera    = pose;
      m_hasBodyCamera = true;
      m_viewOffset    = viewOffset;
    }

    /// Where the eyes are drawn from the body's camera while they ride a jump of the player
    VrVector3 m_viewOffset = { };

    /// 13/11 (d3d9.vrTitanLegsOnCockpit): the eyes' height before the pilot's steady height (the renderer, each frame piloting)
    void setTitanRawEyeZ(float z, bool has) {
      m_titanRawEyeZ   = z;
      m_titanRawEyeHas = has;
    }

    float m_titanRawEyeZ   = 0.0f;
    bool  m_titanRawEyeHas = false;

    /**
     * \brief Sets the poses for the frame about to be drawn
     *
     * \param [in] gameCamera Camera the game placed the first-person model
     *    for, before the VR layer replaced it
     * \param [in] hand Pose of the hand holding the weapon in the game world,
     *    or \c nullptr if the weapon stays where the game puts it
     * \param [in] otherHand Pose of the other hand in the game world, or
     *    \c nullptr if it is not tracked
     * \param [in] grip Whether the other hand's grip on the weapon is held:
     *    it takes the weapon once it comes near it, and lets go on release
     * \param [in] mode What the model shows. \c hand is ignored unless it
     *    is VrFirstPersonMode::Hands or VrFirstPersonMode::FreeHands.
     * \param [in] dt Time since the previous frame, in seconds
     */
    void beginFrame(
      const VrGameCameraPose&     gameCamera,
      const VrGameCameraPose*     hand,
      const VrGameCameraPose*     otherHand,
            bool                  grip,
            VrFirstPersonMode     mode,
            float                 dt);

    /**
     * \brief Sets how far the fingers of a hand are curled
     *
     * Only a free hand follows them: the left hand away from the weapon and
     * the Pip-Boy forearm, the right hand with no weapon at all. Without
     * them the left hand stays open and the right hand keeps the game's
     * fist.
     *
     * \param [in] hand The hand
     * \param [in] curls The fingers' curls, or \c nullptr if they are not
     *    tracked
     */
    /// 30/10: the grip editor's controls this frame: the right grip drags the magazine, A picks the next finger (all,
    /// thumb ... little), B puts the weapon's grip back to the automatic one, the right stick's Y curls
    void setGripEditInput(bool drag, bool next, bool reset, float stick, float dt, bool dragLeft = false) {
      m_editDragLeft = dragLeft;
      m_editDrag  = drag;
      m_editNext  = next && !m_editNextWas;
      m_editReset = reset && !m_editResetWas;
      m_editNextWas  = next;
      m_editResetWas = reset;
      m_editStick = stick;
      m_editDt    = dt;
    }

    /// 12/11: the Pip-Boy editor's controls this frame: the right hand holds the Pip-Boy (its grip, taken within reach
    /// of the screen), A at it puts this model's own place back
    void setPipBoyAdjustInput(bool holding, bool reset) {
      m_pipAdjHolding = holding;
      m_pipAdjReset   = m_pipAdjReset || reset;
    }

    /// 12/11: the right controller within reach of the Pip-Boy's screen, its editor on (as last placed)
    bool pipBoyAdjustNear() const {
      return m_pipAdjNear;
    }

    /// 12/11 (user: "the arm is hidden with the Pip-Boy 2500, and as it is not on the arm, it should be pulled from the
    /// waist"): the Pip-Boy worn is held in the hand, not worn on the wrist (its Pip-Boy Selection Menu settings say
    /// Type=Handheld, or the VR menu's choice for that model)
    bool pipBoyHandheld() const {
      return m_pipBoyHandheld;
    }

    /// 13/11: the Pip-Boy model worn (its file), empty before it is found
    const std::string& pipBoyModelKey() const {
      return m_pipBoyKey;
    }

    /// 12/11: the held Pip-Boy this frame: the way in use (not piloting...), in the left hand or on the left hip; the
    /// hip as a left hand's controller hanging there, in the game's world (null: not known this frame)
    void setPipBoyHandheldState(bool active, bool inHand, const VrGameCameraPose* hip) {
      m_hhActive = active;
      m_hhInHand = inHand;
      m_hhHasHip = hip != nullptr;

      if (hip)
        m_hhHip = *hip;
    }

    /// 12/11: a held Pip-Boy waiting on the hip
    bool pipBoyAtHip() const {
      return m_pipBoyHandheld && m_hhActive && !m_hhInHand;
    }

    /// 12/11 (user: "I want to adjust the grip of his fingers too"): the Pip-Boy editor at a held Pip-Boy in the left
    /// hand: A picks the next finger (all of them after the little one), the right stick curls it, B puts the model's
    /// natural hold back; saved with the model's place (once a frame)
    void editPipBoyFingers(bool next, bool reset, float stick, float dt);

    /// 30/10: a magazine is held in the left hand (the grip editor's controls are its)
    bool editsGrip() const;

    /// 31/10: a melee weapon is in the right hand with its editor on
    bool editsMeleeGrip() const;

    /// 31/10: the melee grip editor adjusts the left hand on a two-handed melee weapon (its place, its wrist, its fingers)
    bool editsMeleeLeft() const;

    /// 10/11 (co-op): a hand's finger curls (its controller's), for the other players
    bool shareCurls(uint32_t hand, VrFingerCurls& curls) const {
      if (hand > 1 || !m_hasFingers[hand])
        return false;

      curls = m_fingerCurls[hand];
      return true;
    }

    /// 17/11: how far the trigger finger of the hand holding the main gun is pulled (0 to 1), for its index curl
    void setGunTrigger(float pull) {
      m_ttTriggerPull = pull;
    }

    void setFingers(VrHand hand, const VrFingerCurls* curls) {
      m_hasFingers[uint32_t(hand)]  = curls != nullptr;
      m_fingerCurls[uint32_t(hand)] = curls ? *curls : VrFingerCurls();
    }

    /**
     * \brief A free hand's finger bones, read from the first-person model
     *
     * \returns \c nullptr until the model was drawn with that hand
     */
    const VrFingerRig* fingerRig(VrHand hand) const {
      return m_hasFingerRig[uint32_t(hand)] ? &m_fingerRigs[uint32_t(hand)] : nullptr;
    }

    /**
     * \brief Called before the game places the first-person camera for an eye
     *
     * \param [in] main The game's Main object
     * \param [in] eyePosition Position of the eye being drawn, in the game world
     */
    void beforePlaceCamera(
            void*                 main,
      const VrVector3&            eyePosition);

    /**
     * \brief 27/10: once a frame after the eyes: logs what the game had when the first-person model stopped being
     *    placed in game
     */
    void watchPlacement(bool inGame);

    /**
     * \brief 08/11: the Stimpak's model on this hand's bone (0 left, 1 right), or put away (-1)
     */
    void setStimpakHand(int32_t hand) {
      if (hand != m_stimpakHand)
        m_stimpakSet = false;

      m_stimpakHand = hand;
    }

    /**
     * \brief 08/11: the needle's point and the mesh's middle from the controller (right, up, back, metres); false until hung
     */
    bool stimpakPoints(VrVector3& tip, VrVector3& back) const {
      if (m_stimpakHand < 0 || !m_stimpakPoints)
        return false;

      tip  = m_stimpakTipOff;
      back = m_stimpakBackOff;
      return true;
    }

    /**
     * \brief 08/11: the other arm as it is drawn, from its controller (right, up, back, metres); false until known
     */
    bool stimpakOtherArm(VrVector3& elbow, VrVector3& wrist, VrVector3& fingers) const {
      if (m_stimpakHand < 0 || !m_stimpakArm)
        return false;

      elbow   = m_stimpakElbowOff;
      wrist   = m_stimpakWristOff;
      fingers = m_stimpakFingersOff;
      return true;
    }

    /**
     * \brief 08/11: the syringe pushed this far along its needle (game units), going into the skin
     */
    void setStimpakPush(float units) {
      m_stimpakPush = units;
    }

    /**
     * \brief 27/10: the trigger was just pressed sighting through a scope: the actor on its line is noted
     */
    void notePressTarget();

    /**
     * \brief Whether the game's aim control should be pressed
     *
     * True while the other hand supports a one-handed weapon: the game
     * only holds those with both hands while it aims.
     */
    bool wantsGameAim() const {
      return m_braced && !m_bracedScopeNoAim;
    }

    /**
     * \brief Whether the left hand holds the weapon or supports it
     *
     * Decided when the model was last placed, in the previous frame.
     */
    bool leftHandOnWeapon() const {
      return m_twoHanded || m_braced;
    }

    /**
     * \brief 07/11 (user: MODWVR's draw from the back and its passing between the hands): where MODWVR's holster has the
     *    weapon: 0 in the right hand, 1 in the left by its handle (as the right holds it), 2 held where it is by the
     *    controller \p holder (its place in that controller's frame, taken then), 3 loose (still in the world where it
     *    was); \p changes counts the changes of hand (each blended 0.15 s); \p visible: shown (MODWVR hides it the frame
     *    it is let go); \p active: MODWVR's holster drives the weapon (a draw shown at once, never waited for)
     */
    void setModwvrHold(uint32_t mode, int32_t holder, uint32_t changes, bool visible, bool active, bool support = false) {
      m_ttSupport     = support;
      m_ttHoldMode    = mode;
      m_ttHolder      = holder;
      m_ttChanges     = changes;
      m_ttVisible     = visible;
      m_ttActive      = active;
    }

    /// 07/11 (user: "only the first time; drawn more than once the animation comes back"): each draw waits again for
    /// the game to settle the gun (held still meanwhile), the same gun drawn again too
    void restartDraw() {
      m_drawWeapon = nullptr;
      m_drawForm   = nullptr;
      m_turnWeapon = nullptr;
      m_turnForm   = nullptr;
    }

    /// 07/11 (user: MODWVR's pouch): its spare magazine (a copy of the weapon's) hangs on the chest at \p at (game
    /// world), upright, turned to \p forward (level)
    void setSparePouch(bool show, const VrVector3& at, const VrVector3& forward) {
      m_spareShow    = show;
      m_spareAt      = at;
      m_spareForward = forward;
    }

    /// 30/11 (diagnostic: the spare gone after a right-stick turn): the next two placements of the spare (an eye each) log
    /// \p text with how it was drawn: shown, culled, its bound from the eye and against the first-person camera's frustum
    /// 30/11 (the pouch MARK): whether the last eye drew the spare at the pouch, and its node from that eye (game units)
    bool spareDrawn(VrVector3& rel) const {
      rel = m_spareDrawnRel;
      return m_spareDrawnPlaced;
    }

    void requestSpareDiag(const std::string& text, const VrVector3& look, const VrVector3& up) {
      m_spareDiag     = text;
      m_spareDiagEyes = 1;
      m_spareDiagLook = look;
      m_spareDiagUp   = up;
    }

    /// 07/11: the weapon's place drawn last (game world), the frame its hand's pose would have; false without one
    bool modwvrWeaponFrame(VrGameCameraPose& frame) const {
      frame = m_ttLastTo;
      return m_ttHasLastTo;
    }

    /// 07/12 (armasolta0712): the loose weapon caught: its last place (where it was let go) forgotten, no 0.15 s blend from there (our copy
    /// brought it to the hand already)
    void forgetModwvrPlace() {
      m_ttHasLastTo = false;
      m_ttBlending  = false;
    }

    /// 17/11 (main gun in the LEFT hand, the hands' reload with its roles swapped: MODWVR's HoldsReloadPart(S) by the support hand's index): the frame
    /// the gun's parts (well, rack, lock) were measured in, as it is now with the left controller at \p leftController (game world). Its right axis
    /// flipped when the gun's place is mirrored (vrLeftGunMirrorPose). False unless the main gun was last placed in the left hand
    bool leftGunFrame(const VrGameCameraPose& leftController, VrGameCameraPose& frame) const {
      if (!m_ttHasGunInLeft)
        return false;

      auto axis = [&leftController] (const VrVector3& r) {
        return leftController.forward * r.x + leftController.up * r.y + leftController.right * r.z;
      };

      frame.position = leftController.position + axis(m_ttGunInLeft.position);
      frame.forward  = axis(m_ttGunInLeft.forward);
      frame.up       = axis(m_ttGunInLeft.up);
      frame.right    = axis(m_ttGunInLeft.right);
      return true;
    }

    /// 17/11: the hands' reload with its roles swapped (the gun in the left hand, the magazine taken by the RIGHT hand); set each frame by the renderer
    void setReloadSwap(bool on) {
      m_reloadSwap = on;
    }

    /// 07/11: the barrel as last placed (the shots' muzzle and way), false without a gun
    bool modwvrAimRay(VrVector3& muzzle, VrVector3& way) const;

    /**
     * \brief Where the Pip-Boy's screen is relative to the left controller
     *
     * The centre of the screen when the left forearm takes its free pose
     * around the controller, as it does while the Pip-Boy is shown. Read
     * from the model each time it is drawn, so it is known before the
     * Pip-Boy is first opened.
     *
     * \returns The point in metres along the controller's forward, up and
     *    right axes, or \c nullptr if the screen was not found
     */
    const VrVector3* pipBoyScreen() const {
      // 12/11: a held Pip-Boy on the hip has none to look at (it is not in the hand)
      return m_hasPipBoyScreen && !pipBoyAtHip() ? &m_pipBoyScreen : nullptr;
    }

    /**
     * \brief Which way the Pip-Boy's screen faces relative to the left
     *    controller
     *
     * Away from the forearm's axis, through the screen's centre, measured
     * with pipBoyScreen.
     *
     * \returns The unit direction along the controller's forward, up and
     *    right axes, or \c nullptr if the screen was not found
     */
    const VrVector3* pipBoyScreenNormal() const {
      // 27/10: turned towards the eye while open, as the hand is
      return m_hasPipBoyScreen && !pipBoyAtHip() ? &m_pipBoyFacing : nullptr;
    }

    /**
     * \brief Sets the size of the Pip-Boy on the left forearm
     *
     * The Pip-Boy grows about the point of the forearm's axis below the
     * centre of its screen, so that it stays around the forearm. Applied
     * when the model is next drawn.
     *
     * \param [in] factor Size as a factor of the game's size
     */
    void setPipBoyScale(float factor) {
      m_pipBoyScale = factor;
    }

    /**
     * \brief Blade of the melee weapon in the right hand
     *
     * Measured from the weapon's bound once the game has settled the weapon
     * in its idle pose, see vrMeasureBlade and VrHeldRotationSettle, and
     * given in the hand's frame, so
     * that it can be placed on the hand pose of a later frame. The weapon
     * is then held still in the hand, so the blade does not change.
     *
     * \returns The blade, or \c nullptr if the hand holds no one- or
     *    two-handed melee weapon
     */
    const VrBlade* blade() const {
      return m_hasBlade ? &m_blade : nullptr;
    }

    /// 02/11 (user: hit the NPCs with the butt, the barrel): a gun in the hand, its length from the butt to the muzzle
    /// in the hand's frame (its bound along the barrel), swung as a blunt weapon
    const VrBlade* bashBlade() const {
      return m_hasAim && m_hasBash ? &m_bash : nullptr;
    }

    /// 28/10: the weapon node as drawn last, in the world: brought from where the model is drawn by the hand's pose
    /// there and in the world (the same hand), its scale
    bool drawnWeaponWorld(const VrGameCameraPose& handWorld, VrGameTransform& world, float& scale) const;

    /**
     * \brief Whether the melee weapon of the blade is automatic
     *
     * Automatic melee weapons (chainsaw, thermic lance...) run while the
     * attack control is held, see findings/melee.md §11.
     */
    /// 02/11: the right hand's pose as the weapon is held with both hands (a two-handed melee weapon along the line
    /// between the hands), for the swing to hit where the weapon is drawn; the hand itself otherwise
    VrGameCameraPose meleeSwingHand(const VrGameCameraPose& hand) const {
      VrGameCameraPose result = hand;

      if (m_meleeLever && m_hasMeleeSupport && m_hasOtherHand)
        result = vrComputeTwoHandedPose(hand, vrPointFromHand(hand, m_meleeSupport) - hand.position,
          m_otherHand.position - hand.position);

      // 02/11: the weapon slid along itself in the hand (its blade with it) past the hand's width the blade was
      // measured with
      if (m_hasBlade && m_hasMeleeTop) {
        VrVector3 along = vrPointFromHand(result, m_blade.tip) - vrPointFromHand(result, m_blade.base);
        float length = vrLength(along);

        if (length > 1e-3f)
          result.position = result.position + along * ((m_rightSlide - 0.10f) * VrGameUnitsPerMetre / length);
      }

      return result;
    }

    /// 02/11: the left hand holds the weapon too (a two-handed one along the line between the hands)
    bool heldByBothHands() const {
      return m_twoHanded || m_meleeLever;
    }

    /// 02/11: the right controller's grip (the left one's is the grip given to beginFrame)
    void setRightGrip(bool squeezed) {
      m_rightGrip = squeezed;
    }

    /// 02/11: a melee weapon is held by the hands themselves (see MeleeFree)
    bool meleeFreeActive() const {
      return m_meleeFree.active;
    }

    /// 02/11: that hand holds the melee weapon
    bool meleeFreeHolds(VrHand hand) const {
      return m_meleeFree.active && m_meleeFree.grip[uint32_t(hand)].holds;
    }

    /// 02/11: both hands let go of the melee weapon: it is to be dropped (once)
    /// 02/11: where the melee weapon was (in the world) when the last hand let go of it
    VrVector3 meleeDropAt() const {
      return m_meleeFree.at;
    }

    bool takeMeleeDrop() {
      bool wanted = m_meleeDropPending;
      m_meleeDropPending = false;
      return wanted;
    }

    bool bladeIsAutomatic() const {
      return m_hasBlade && m_bladeAutomatic;
    }

    /**
     * \brief Sets where the magazine of the weapon in the hand is drawn
     *
     * Applied when the model is next drawn. In the left hand, the magazine
     * is held as the game's reload animation holds it, with the fingers
     * closed on it. Between the hand and the well it moves smoothly.
     *
     * \param [in] state Where the magazine is
     * \param [in] seat How far out of its place it is along its well, in
     *    metres, while it is in the well
     */
    void setMagazine(VrMagazineState state, float seat);

    /// 19/11 (guided insert): the magazine in the hand leans onto the well's line by \p guide (0 to 1), at \p along (m out of its place)
    void setMagazineGuide(float guide, float along);

    /**
     * \brief Sets how the left hand loads a weapon loaded round by round
     *
     * Applied when the model is next drawn. A hand holding a handful holds
     * its round between the thumb and the index finger, at its controller.
     * While it loads, a round goes from there into the loading port in
     * each loop of the game's loading animation, and comes to its place
     * when the loop's round does; the next one is in the fingers when the
     * loop starts again.
     *
     * \param [in] state Where the handful is
     * \param [in] time Time in the loading loop, while it loads
     */
    void setRoundLoop(VrRoundState state, float time);

    /**
     * \brief Where a round enters the loading port
     *
     * Its place, out along the way it goes in by a few centimetres, in
     * the right hand's frame (see vrPointFromHand), measured each time the
     * model is drawn.
     *
     * \returns The point, or \c nullptr if the weapon in the hand is not
     *    loaded round by round with a loading loop
     */
    const VrVector3* roundPort() const {
      return m_hasRoundPort ? &m_roundPort : nullptr;
    }

    /**
     * \brief Where the magazine sits in the weapon in the right hand
     *
     * The centre of the magazine's meshes where the game draws it, measured
     * each time the model is drawn, given in the right hand's frame (see
     * vrPointFromHand) so that it can be placed on the hand pose of a
     * later frame.
     *
     * \returns The point, or \c nullptr if the weapon in the hand has no
     *    magazine
     */
    /// 29/10: the magazine's bound radius (m)
    float magazineRadius() const {
      return m_magazineRadius;
    }

    const VrVector3* magazineWell() const {
      return m_hasMagazine ? &m_magazineWell : nullptr;
    }

    /**
     * \brief Direction the magazine comes out of the weapon along
     *
     * A unit vector in the right hand's frame (forward, up and right),
     * valid with magazineWell.
     */
    const VrVector3& magazineAxis() const {
      return m_magazineAxis;
    }

    /**
     * \brief Where the centre of a magazine held by the left hand is
     *
     * In the left controller's frame (see vrPointFromHand), valid with
     * magazineWell. A round is held between the thumb and the index
     * finger.
     */
    const VrVector3& magazineHeld() const {
      return m_magazineHeld;
    }

    /// 30/10: the weapon's magazine part last found (a detachable magazine, not a round or speed loader)
    uint8_t* lastMagazinePart() const {
      return m_lastMagazinePart;
    }

    /// 30/10: where the weapon throws its cases out (its ShellCasingNode) in the game world, and its sides
    bool ejectionPort(VrVector3& at, VrVector3& outward, VrVector3& up) const {
      at = m_ejectAt; outward = m_ejectOut; up = m_ejectUp;
      return m_hasEject;
    }

    /**
     * \brief Whether the magazine is the round the weapon fires
     *
     * A launcher's missile or mini-nuke, valid with magazineWell: it is
     * never taken out, and leaves the weapon when it is fired.
     */
    bool magazineFired() const {
      return m_magazineFired;
    }

    /**
     * \brief Sets where the rack part of the weapon in the hand is drawn
     *
     * Applied when the model is next drawn.
     *
     * \param [in] held The left hand holds it
     * \param [in] pull How far back the hand holds it, in metres
     * \param [in] rest How far back it rests while the hand does not hold
     *    it, in metres: all the way back while nothing is chambered, part
     *    of the way while the weapon is jammed
     */
    void setRack(bool held, float pull, float rest);

    /**
     * \brief Where the rack part's centre is when it is home
     *
     * In the right hand's frame (see vrPointFromHand), measured each time
     * the model is drawn.
     *
     * \returns The point, or \c nullptr if the weapon in the hand is not
     *    reloaded by hand or has no rack part
     */
    const VrVector3* rackPart() const {
      return m_hasRack ? &m_rackCentre : nullptr;
    }

    /**
     * \brief Direction the rack part is pulled back along
     *
     * A unit vector in the right hand's frame, valid with rackPart.
     */
    const VrVector3& rackAxis() const {
      return m_rackAxis;
    }

    /**
     * \brief How far the rack part is pulled back, in metres
     */
    float rackTravel() const {
      return m_rackTravel;
    }

    /// 29/10: how much further back along its way the rack part is also taken, in metres
    float rackBehind() const {
      return m_rackBehind;
    }

    /// 08/11 (MODWVR's): the rack part's bound radius (m) and whether it is a lever (taken by the grip too)
    float rackRadius() const {
      return m_rackRadius;
    }

    /// 22/11 (d3d9.vrPumpSupportHand): the rack part is a pump's forend ('##Stock' of a gun loaded round by round, placeRack)
    bool rackPump() const {
      return m_hasRack && m_rackPump;
    }

    /// 22/11 (d3d9.vrPumpSupportHand): how far back the support hand holds the pump (m, VrManualReload::pumpSupportPull): the left hand drawn on
    /// the gun rides back with it (reachArms)
    void setPumpSupport(float pull) {
      m_pumpSupportPull = pull;
    }

    bool rackLever() const {
      return m_rackLever;
    }

    /// 23/11 (d3d9.vrTubeSelfLoading): the rack part is an operating rod or charging handle (placeRack): a tube gun so is self-loading
    bool rackSelfLoading() const {
      return m_hasRack && m_rackSelfLoading;
    }

    /**
     * \brief Sets how far the lock over the magazine is turned open
     *
     * Applied when the model is next drawn, from 0 (shut, as the game's
     * reload animation starts with it) to 1 (as open as it turns it).
     *
     * \param [in] turn How far it is turned
     * \param [in] driven The weapon is reloaded by hand: the lock is drawn
     *    as it is turned, the game's pose of it is left as it is otherwise
     */
    void setLock(float turn, bool driven) {
      m_lockTurn   = turn;
      m_lockDriven = driven;
    }

    /**
     * \brief Where the lock over the magazine turns about
     *
     * In the right hand's frame (see vrPointFromHand), measured each time
     * the model is drawn.
     *
     * \returns The point, or \c nullptr if the weapon in the hand is not
     *    reloaded by hand or has no lock its reload animation turns
     */
    const VrVector3* lockPivot() const {
      return m_hasLock ? &m_lockPivot : nullptr;
    }

    /**
     * \brief Axis the lock turns about to open
     *
     * A unit vector in the right hand's frame, valid with lockPivot.
     */
    const VrVector3& lockAxis() const {
      return m_lockAxis;
    }

    /**
     * \brief From the lock's pivot to its middle, shut
     *
     * In the right hand's frame, in game units, valid with lockPivot.
     */
    const VrVector3& lockArm() const {
      return m_lockArm;
    }

    /**
     * \brief How far the lock turns open, in radians
     */
    float lockAngle() const {
      return m_reloadAnimation.lock.angle;
    }

    /**
     * \brief Opens or closes the action of the weapon in the hand
     *
     * From the next frame on, the barrel of a break action swings down
     * about the hinge, the stock staying in the hand, and a revolver's
     * cylinder or loading gate swings out, as far as the game's reload
     * animation opens them.
     */
    void setActionOpen(bool open) {
      m_actionOpen = open;
    }

    /**
     * \brief Sets the parts of the weapon in the hand that glow
     *
     * Applied when the model is next drawn, see vrPartsToWork. A part
     * glows only if the weapon has it and it is drawn.
     */
    void setHighlight(const VrReloadParts& parts) {
      m_highlight = parts;
    }

    /**
     * \brief Takes the parts to glow in the eye being drawn
     *
     * Each placement of the model, once per eye, finds them again in the
     * model, so they are only taken once.
     *
     * \param [out] root The first-person model's root
     * \param [out] parts The parts that glow
     * \param [out] drawn The model's world transforms as it was drawn:
     *    once it is drawn, the game updates it again where it animates it
     * \returns \c false if nothing glows in this eye
     */
    bool takeHighlight(uint8_t*& root, std::vector<uint8_t*>& parts, VrGameWorldTransforms& drawn);

    /**
     * \brief Direction the barrel of a break action points along from its
     *    breech
     *
     * A unit vector in the right hand's frame, measured each time the
     * model is drawn, as it is drawn (open or closed). The breech is
     * magazineWell.
     *
     * \returns The direction, or \c nullptr if the weapon in the hand is
     *    not a break action reloaded by hand
     */
    const VrVector3* actionBarrel() const {
      return m_hasMagazine && m_hasHinge && !m_swingAction ? &m_actionBarrel : nullptr;
    }

    /**
     * \brief Axis a revolver in the hand turns about when it is flicked
     *    open
     *
     * Along its barrel, the way its cylinder or loading gate swings out: a
     * unit vector in the right hand's frame, measured each time the model
     * is drawn.
     *
     * \returns The axis, or \c nullptr if the weapon in the hand is not a
     *    revolver reloaded by hand
     */
    const VrVector3* actionRoll() const {
      return m_hasMagazine && m_hasHinge && m_swingAction ? &m_actionRoll : nullptr;
    }

    /**
     * \brief The game's reload animation of the weapon in the hand
     *
     * \returns The animation, or \c nullptr if it was not read
     */
    const VrReloadAnimation* reloadAnimation() const {
      return m_hasMagazine && m_hasReloadAnimation ? &m_reloadAnimation : nullptr;
    }

    /**
     * \brief The thrown or placed weapon in the right hand
     *
     * \returns The weapon as drawn on the last frame, or \c nullptr if the
     *    hand holds none
     */
    const VrHeldThrown* heldThrown() const {
      return m_hasThrown ? &m_thrown : nullptr;
    }

    /**
     * \brief Sets what the left hand did to the thrown weapon in the hand
     *
     * Applied when the model is next drawn.
     */
    void setThrowArmState(const VrThrowArmState& state) {
      m_throwArm = state;
    }

    /**
     * \brief What the game's attack animation of the grenade or mine in
     *    the hand does with the left hand
     *
     * \returns The animation, or \c nullptr until it is read, or if the
     *    weapon is not armed by hand or has none
     */
    const VrThrowAnimation* throwAnimation() const {
      return m_hasThrown && m_hasThrowAnimation && m_throwAnimationForm == m_thrown.form
        ? &m_throwAnimation : nullptr;
    }

    /**
     * \brief Shows the next thrown weapon in the hand
     *
     * The game hides the model in the hand when it launches the weapon and
     * shows the next one when its throw animation puts it back in the
     * hand, which a throw by hand never plays. The model is shown again
     * the next time it is drawn.
     */
    void showThrownAgain() {
      m_showThrown = true;
    }

    /**
     * \brief Makes the next projectiles of the player leave as thrown
     *
     * \param [in] release Where and how fast, or \c nullptr to go back to
     *    the muzzle drawn in the hand
     */
    void setThrowRelease(const VrThrowRelease* release);

    /**
     * \brief Speeds of the last weapon thrown with setThrowRelease
     */
    const VrThrowSpeeds& throwSpeeds() const {
      return m_throwSpeeds;
    }

    /**
     * \brief The last projectile launched with setThrowRelease
     *
     * \returns The projectile, or \c nullptr if none was launched: only
     *    valid while the game keeps it, look it up by its form id
     */
    uint8_t* thrownProjectile() const {
      return m_thrownProjectile;
    }

  private:

    /**
     * \brief How the action of the weapon opens to be loaded
     */
    enum class ActionKind {
      None,           ///< It does not open: a magazine, or a loading port
      Break,          ///< A break action: the barrel turns down about the breech
      Swing,          ///< A revolver: its cylinder or loading gate swings out
    };

    enum class GripKind {
      None,           ///< The other hand does not hold the weapon
      TwoHanded,      ///< Held with both hands, the line between them aims
      TwoHandedMelee, ///< Held with both hands, the right hand alone swings it
      Braced,         ///< One-handed, supported while the game aims
    };

    /**
     * \brief Nodes of the left forearm that carry the Pip-Boy
     *
     * The Pip-Boy is a rigid model attached to the forearm's twist bone,
     * its screen one of its parts, see findings/pipboy.md §3.8.
     */
    struct PipBoyNodes {
      uint8_t* hand    = nullptr;
      uint8_t* forearm = nullptr;
      uint8_t* twist   = nullptr;
      /// Root of the Pip-Boy model, a child of the twist bone
      uint8_t* device  = nullptr;
      uint8_t* screen  = nullptr;
    };

    VrWeaponHand() = default;

    VrGameCameraPose m_gameCamera;
    VrGameCameraPose m_hand;
    bool             m_hasHand = false;
    VrGameCameraPose m_otherHand;
    bool             m_hasOtherHand = false;

    std::array<VrFingerCurls, VrHandCount> m_fingerCurls = { };
    std::array<bool, VrHandCount>          m_hasFingers  = { };
    float                                  m_ttTriggerPull = 0.0f;
    std::array<VrFingerRig, VrHandCount>   m_fingerRigs;
    std::array<bool, VrHandCount>          m_hasFingerRig = { };
    bool             m_grip = false;
    VrFirstPersonMode m_mode = VrFirstPersonMode::Hands;

    // Whether the other hand holds the weapon
    bool             m_twoHanded = false;
    bool             m_braced = false;
    /// 02/12 (d3d9.vrBraceScopedNoAim): the gun held has the game's scope (set by updateScopeSight), braced it does not ask the game to aim
    bool             m_bracedScopeNoAim = false;
    /// 02/12 (d3d9.vrBinocularsAlign): the binoculars' turn logged for this form
    const uint8_t*   m_binocularsLogged = nullptr;
    // 05/12 (user: "he holds them with the WRIST TURNED"; d3d9.vrBinocularsGrip): the binoculars held this frame, the turn the 02/12 alignment
    // asks (degrees), and the right wrist's lines
    bool             m_binocularsHeld = false;
    float            m_binocularsTurn = 0.0f;
    uint32_t         m_binoWristLogs = 0;
    std::chrono::steady_clock::time_point m_binoWristAt = { };
    const uint8_t*   m_scopeNoAimLogged = nullptr;

    // Whether the aim animation of a new brace still has to skip its blend:
    // only the first one, so that returning to the aim after a shot keeps
    // the game's blend. Cleared at the frame after it was skipped.
    bool             m_snapAim = false;
    bool             m_snappedAim = false;

    // Set before PlaceCamera, used by the update it makes
    uint8_t*         m_main = nullptr;
    VrVector3        m_rootPosition;
    VrVector3        m_eyePosition;
    // 06/11: the eye placed before it, the other one
    VrVector3        m_otherEyePosition;

    // Offset from the world to the model's drawing space, set when the
    // forearm carrying the Pip-Boy was moved for the eye being drawn, for
    // RenderPipBoy's update
    VrVector3        m_pipBoyShift;
    bool             m_pipBoyPlaced = false;

    // Centre of the Pip-Boy's screen and the way it faces in the left
    // controller's frame
    VrVector3        m_pipBoyScreen;
    VrVector3        m_pipBoyScreenNormal;
    // 27/10: the forearm's axis along the controller's axes; the hand's turn about it towards the eye while the
    // Pip-Boy is open (radians), the screen's facing so turned
    VrVector3        m_pipBoyAxis;
    bool             m_hasPipBoyAxis = false;
    float            m_pipBoyRoll    = 0.0f;
    VrVector3        m_pipBoyFacing;
    bool             m_loggedPipBoyRoll = false;
    // 27/10: the drawn forearm's axis and the wrist along the controller's axes, measured once a frame
    VrVector3        m_pipBoyAxisLocal;
    VrVector3        m_pipBoyPivotLocal;
    bool             m_hasPipBoyLine  = false;
    bool             m_pipBoyMeasured = false;
    uint32_t         m_pipBoyRollLogs = 0;
    void rollPipBoyToEye(bool open, float dt);
    void measurePipBoyFacing(uint8_t* root, const VrVector3& shift);
    bool             m_hasPipBoyScreen = false;

    // Size asked for the Pip-Boy, and the model it was applied to with the
    // model's own placement, compared but only dereferenced once found in
    // the model again. The written placement tells whether the game has
    // placed the model again since.
    float            m_pipBoyScale = 1.0f;
    uint8_t*         m_pipBoyDevice = nullptr;
    VrNodeScale      m_pipBoyOwnPlacement;
    VrNodeScale      m_pipBoyWrittenPlacement;
    float            m_pipBoyAppliedScale = 1.0f;
    // 12/11: the Pip-Boy editor: the model's own turn and the one written; the user's adjustment applied (moved in the
    // twist bone's frame, turned about the model's origin); the model worn (its key: its first-person model's path)
    VrGameRotation   m_pipBoyOwnRotation;
    VrGameRotation   m_pipBoyWrittenRotation;
    VrVector3        m_pipBoyAppliedOffset = { };
    VrGameRotation   m_pipBoyAppliedTurn;
    uint8_t*         m_pipBoyKeyDevice = nullptr;
    std::string      m_pipBoyKey;
    std::string      m_pipBoyScreenLoggedKey;
    std::string      m_pipBoyMissingKey;
    uint32_t         m_pipBoyMissingCheck = 0;
    // Its controls, and the drag: the right hand's turn and place in the twist bone's frame as it took the Pip-Boy,
    // the adjustment then
    bool             m_pipAdjHolding  = false;
    bool             m_pipAdjReset    = false;
    bool             m_pipAdjNear     = false;
    bool             m_pipAdjDragging = false;
    VrGameRotation   m_pipAdjHand0;
    VrVector3        m_pipAdjHandAt0 = { };
    VrVector3        m_pipAdjOffset0 = { };
    VrGameRotation   m_pipAdjTurn0;
    // 12/11: the held Pip-Boy (Type=Handheld): decided for the model worn (its key, the VR menu's choices' count), the
    // armour's form; the renderer's state (the way in use, in the hand or on the hip, the hip's pose); the hand bone's
    // and the twist bone's places in the forearm (measured with the screen); the logs
    bool             m_pipBoyHandheld  = false;
    std::string      m_pipBoyTypeKey;
    uint32_t         m_pipBoyTypeGen   = 0;
    uint32_t         m_pipBoyFormId    = 0;
    bool             m_hhActive        = false;
    bool             m_hhInHand        = false;
    bool             m_hhHasHip        = false;
    VrGameCameraPose m_hhHip;
    VrVector3        m_pipBoyWristOffset = { };
    VrVector3        m_pipBoyTwistOffset = { };
    bool             m_hasPipBoyOffsets  = false;
    int32_t          m_hhPlacedLogged    = -1;
    uint32_t         m_hhShownLogs       = 0;
    uint32_t         m_hhMissLogs        = 0;
    std::string      m_pipBoyCensusKey;
    // 12/11: the first-person parts when the census was taken (a glove put on later: taken again)
    uintptr_t        m_pipBoyCensusParts = 0;
    uint32_t         m_pipBoyCensusLogs  = 0;
    // 12/11: the held Pip-Boy's forearm (user: "the forearm is blank"): the armour's full sleeve ('Pipboyoff', which the
    // game leaves out with a Pip-Boy worn) added to the first-person upper body; the short one ('Pipboyon') hidden for
    // it (compared, never read); the part and armour a try failed for; any made this session
    uint8_t*         m_sleeveHidShort    = nullptr;
    uint8_t*         m_sleeveFailedPart  = nullptr;
    uint32_t         m_sleeveFailedId    = 0;
    bool             m_sleeveMade        = false;
    uint32_t         m_sleeveLogs        = 0;
    // 12/11: the finger the Pip-Boy editor's stick curls (VrFingerCount: all), curled since the last save
    uint32_t         m_pipFinger         = 5;
    bool             m_pipFingerCurled   = false;

    // Muzzle relative to the first-person root, its rotation, and the
    // direction the hand pointed, when the weapon was last drawn in the hand
    VrVector3        m_muzzleOffset;
    VrGameRotation   m_muzzleRotation;
    VrVector3        m_aimDirection;
    bool             m_hasAim = false;
    bool             m_loggedFollow = false;
    // 27/10: the game's muzzle flash moved to the muzzle in the hand (weapon last logged, not dereferenced)
    const uint8_t*   m_loggedFlashWeapon = nullptr;
    // 28/10: what the muzzle flash hung below when last logged (compared, not dereferenced)
    const uint8_t*   m_loggedFlashParent = nullptr;
    // 28/10: the times the flash's particle systems were made local, logged
    uint32_t         m_loggedFlashParticles = 0;
    friend void vrMuzzleFlashLightToWorld();
    friend bool vrWeaponHandAimRay(VrVector3& muzzle, VrVector3& way, bool* barrel);
    friend int32_t vrWeaponHandGunType();
    friend bool vrTitanPilotBodyOn();
    uint32_t         m_flashLightLogs = 0;
    // 29/10: the flash's pieces logged on the first frames of a weapon's first shots
    const uint8_t*   m_flashDiagWeapon = nullptr;
    bool             m_flashDiagShown = false;
    uint32_t         m_flashDiagShots = 0;
    uint32_t         m_flashDiagFrames = 0;
    // 27/10: V.A.T.S. seen from outside while piloting (see titanCinemaShot): on, and the point BT aims at
    bool             m_titanCinema       = false;
    // 13/11 (d3d9.vrTitanPilotLegs): the piloted BT's world model shows its hip and legs (set each frame), and the cockpit's own
    // lower body (its 'BT' node's def_l_hip, def_r_hip and bt_def_c_hip), hidden while it does
    bool             m_titanWorldLegs    = false;
    void*            m_cockpitLegsOf     = nullptr;
    // 13/11 (d3d9.vrTitanArms): the cockpit's world transform as placeTitanCockpit put it this eye (keepTitanCockpitPlace)
    VrGameRotation   m_cockpitPlacedRot  = { };
    VrVector3        m_cockpitPlacedAt   = { };
    bool             m_hasCockpitPlaced  = false;
    std::array<uint8_t*, 3> m_cockpitLegs = { };
    bool             m_cockpitLegsHidden = false;
    bool             m_hasCinemaTarget   = false;
    VrVector3        m_cinemaTarget      = { };
    bool             m_cinemaShotNew     = false;
    VrVector3        m_cinemaShotFrom    = { };
    VrVector3        m_cinemaShotTo      = { };
    bool             m_loggedFlashPlace  = false;

    // Melee weapon held still in the hand, see placeModel: the weapon node
    // and form it was drawn with, compared but not dereferenced, and its
    // rotation relative to the hand once the game has settled it. The model
    // is placed once per eye, the settling is followed once per frame.
    const uint8_t*       m_heldWeapon = nullptr;
    const uint8_t*       m_heldForm   = nullptr;
    VrHeldRotationSettle m_heldSettle;
    bool                 m_heldSettleUpdated = false;
    float                m_frameTime = 0.0f;

    // Weapon just drawn, see settleDrawnWeapon: the weapon node and form
    // it was drawn with, compared but not dereferenced
    const uint8_t*       m_drawWeapon = nullptr;
    const uint8_t*       m_drawForm   = nullptr;
    VrDrawSettle         m_drawSettle;
    // 03/11 (user: a gun with a bipod drawn, the knife taken back: the wrist turns with a strange animation): after
    // the game's hand reaches it, the weapon kept hidden until the game stops turning it in the hand
    const uint8_t*       m_turnWeapon = nullptr;
    const uint8_t*       m_turnForm   = nullptr;
    VrGameRotation       m_turnWas;
    bool                 m_turnHasWas = false;
    bool                 m_turnDone   = false;
    float                m_turnFor    = 0.0f;
    float                m_turnStill  = 0.0f;
    bool drawStillTurning(const uint8_t* weapon, const uint8_t* form, const VrGameRotation& weaponRotation);
    bool                 m_drawSettleUpdated = false;

    // 29/10: a weapon taken back into the hand (the knife out of the hand): its draw animation cut until then; the
    // angle the last melee weapon was held at
    const void*          m_instantForm = nullptr;
    std::chrono::steady_clock::time_point m_instantUntil = { };
    bool                 m_instantCut  = false;
    const void*          m_heldWasForm = nullptr;
    VrGameRotation       m_heldWasRotation;

    bool instantDraw(const void* form) const {
      return form && form == m_instantForm && std::chrono::steady_clock::now() < m_instantUntil;
    }

    void cutDrawAnimation();
    void logLights(uint8_t* root);
    friend void vrWeaponHandDrawInstantly(const void* form);
    friend bool vrWeaponHandSettled(const void* form);

    // Blade of the held melee weapon, in the hand's frame, and whether the
    // weapon is in the hand this frame
    VrBlade          m_blade;
    bool             m_bladeMeasured = false;
    // 27/10: the melee tilt the blade was measured with
    float            m_bladeTilt     = 0.0f;

    void alignMelee(uint8_t* weapon, const VrGameCameraPose& hand, void* updateData);
    bool             m_hasBlade = false;
    VrBlade          m_bash = { };
    bool             m_hasBash = false;
    bool             m_loggedBash = false;
    bool             m_bladeAutomatic = false;

    // Magazine of the weapon in the hand: where it is drawn, where it sits
    // in the weapon in the right hand's frame, the centre of its meshes in
    // its own frame, its rotation relative to the left controller while
    // held (for the weapon form it was taken from, compared but not
    // dereferenced) and the magazine the VR layer culled, compared but only
    // touched once found in the weapon again
    VrMagazineState  m_magazineState = VrMagazineState::InWeapon;
    float            m_magazineSeat = 0.0f;
    // 19/11 (guided insert)
    float            m_magGuide = 0.0f;
    float            m_magGuideAlong = 0.0f;
    bool             m_magGuideLogged = false;
    VrVector3        m_magazineWell;
    uint8_t*         m_lastMagazinePart = nullptr;
    // 22/11 (d3d9.vrPouchSpareRounds): what the pouch hangs a copy of: the magazine, or a speed loader / round
    uint8_t*         m_lastSparePart    = nullptr;
    // 23/11 (Another Millenia): the magazine is a one-round launcher's grenade / rocket (d3d9.vrLauncherRound); the part the reload
    // animation carries in place of the magazine (d3d9.vrReloadCarriedPart); the magazine's twins at its place, for which weapon, hidden
    // now (d3d9.vrMagazineTwins); the rack part is a rod / charging handle (d3d9.vrTubeSelfLoading)
    bool                     m_launcherRound   = false;
    std::string              m_carriedName;
    const uint8_t*           m_twinForm        = nullptr;
    std::vector<std::string> m_twinNames;
    bool                     m_twinsCulled     = false;
    uint32_t                 m_twinLogs        = 0;
    bool                     m_rackSelfLoading = false;
    bool             m_hasEject = false;
    // 30/10: the muzzle flash drawn as a copy of the game's, hung on the muzzle in the hand (it follows the barrel)
    uint8_t*         m_flashSource = nullptr;
    uint8_t*         m_flashMuzzle = nullptr;
    uint8_t*         m_flashCopy = nullptr;
    uint32_t         m_flashCopyLogs = 0;
    // 23/11 (d3d9.vrLaserAimsShot / vrLaserLength / vrLaserDot): the gun's laser beam (a long thin mesh named laser / beam), its line
    uint8_t*         m_laserWeapon     = nullptr;
    const uint8_t*   m_laserForm       = nullptr;
    const uint8_t*   m_laserLoggedForm = nullptr;
    uint8_t*         m_laserBeam       = nullptr;
    const char*      m_laserBeamName   = nullptr;
    int32_t          m_laserAxis       = 0;
    float            m_laserLow        = 0.0f;
    float            m_laserHigh       = 0.0f;
    float            m_laserStartAt    = 0.0f;
    float            m_laserEndAt      = 0.0f;
    VrVector3        m_laserCentre     = { };
    float            m_laserThick      = 0.3f;
    bool             m_laserColours    = false;
    float            m_laserBrightLow  = 0.0f;
    float            m_laserBrightHigh = 0.0f;
    float            m_laserBright     = 0.64f;
    bool             m_laserSignKnown  = false;
    bool             m_laserCulledByUs = false;
    uint32_t         m_laserPlacement  = 0;
    std::chrono::steady_clock::time_point m_laserPlacedAt = { };
    VrVector3        m_laserOffset     = { };
    VrVector3        m_laserFromMuzzle = { };
    VrVector3        m_laserWay        = { };
    VrGameRotation   m_laserRotation   = { };
    float            m_laserScale      = 1.0f;
    uint8_t*         m_laserCopySource = nullptr;
    uint8_t*         m_laserCopy       = nullptr;
    uint8_t*         m_laserDotCopy    = nullptr;
    bool             m_laserCopyShown  = false;
    int32_t          m_laserLastState  = -1;
    uint32_t         m_laserDrawLogs   = 0;
    uint32_t         m_laserShotLogs   = 0;
    // 16/11 (user: "each gun must fire from its own barrel"): the second gun's own copy of the flash, hung on its replica's muzzle
    uint8_t*         m_offFlashSource = nullptr;
    uint8_t*         m_offFlashMuzzle = nullptr;
    uint8_t*         m_offFlashCopy = nullptr;
    uint32_t         m_offFlashLogs = 0;
    VrVector3        m_ejectAt, m_ejectOut, m_ejectUp;
    // 30/10: the magazine's box in its own frame (game units), for the weapon it was measured on; the fitted curls
    const uint8_t*   m_magazineBoxForm = nullptr;
    bool             m_hasMagazineBox = false;
    VrVector3        m_magazineBoxMin;
    VrVector3        m_magazineBoxMax;
    // 30/10: some of its vertices (its own frame, unscaled), to tell a curved magazine
    std::vector<VrVector3> m_magazinePoints;
    VrFingerCurls    m_magazineCurls = { };
    const uint8_t*   m_gripDumpForm = nullptr;
    VrGameTransform  m_snugInHand;
    // 30/10: the grip's magazine centre in the controller's frame, for the weapon it was made for: where the reload's
    // logic sees the magazine held (the well is met where it is drawn)
    const uint8_t*   m_gripHeldForm = nullptr;
    VrVector3        m_gripHeld;
    // 30/10: the magazine's own way into the weapon (up) and the barrel's (forward), in its frame, while seated
    // 30/10: the grip editor: its controls, the drag's start, the finger picked (5: all)
    bool             m_editDrag = false, m_editNext = false, m_editReset = false;
    bool             m_editNextWas = false, m_editResetWas = false;
    float            m_editStick = 0.0f, m_editDt = 0.0f;
    bool             m_editDragging = false;
    VrGameRotation   m_editRot0;
    VrVector3        m_editPos0;
    VrVector3        m_editOffset0;
    VrGameRotation   m_editTurn0;
    uint32_t         m_editFinger = 5;
    bool             m_editCurled = false;
    bool             m_editHolding = false;
    // 31/10: the melee grip editor (the left grip drags the weapon in the right hand)
    bool             m_editDragLeft = false;
    bool             m_meleeEditHolding = false;
    bool             m_meleeDragging = false;
    VrGameRotation   m_meleeRot0 = { };
    VrVector3        m_meleePos0 = { };
    VrVector3        m_meleeOffset0 = { };
    VrGameRotation   m_meleeTurn0 = { };
    void applyMeleeAdjust(const uint8_t* form, uint8_t* weapon, const VrGameCameraPose& hand, void* updateData);
    bool applyMeleeCurls(const uint8_t* form, VrFingerCurls& curls);
    // 30/10: the Pip-Boy's screen light (RenderedMenuLight), found each frame, put out before each eye
    uint8_t*         m_menuLight = nullptr;

    /// 30/10: the player's own adjustment of this weapon's magazine grip put on the pose (and the editor's drag)
    void applyGripAdjust(const uint8_t* form, uint8_t* magazine, VrGameTransform& pose, VrGameTransform& inHand,
      float handScale, const VrVector3& shift);
    /// 30/10: the player's curls of this weapon's grip put on the fitted ones (and the editor's stick)
    void applyGripCurls(const uint8_t* form, VrFingerCurls& curls);

    const uint8_t*   m_magAxesForm = nullptr;
    VrVector3        m_magUpNode;
    VrVector3        m_magForwardNode;
    // 30/10: the magazine's turn in the weapon (the weapon's frame), while seated; the weapon's turn this frame
    VrGameRotation   m_magInWeapon;
    VrGameRotation   m_weaponTurnNow;
    const uint8_t*   m_gripLoggedForm = nullptr;
    // 30/10: the magazine as a stack of thin boxes along its length (its own frame, unscaled): a flat face has no
    // vertices in its middle, the boxes fill it
    struct MagazineSlab {
      float fwd0, fwd1, side0, side1;
    };

    // 30/10: per weapon, how far the magazine was moved out of the open hand, and the curls fitted on its vertices
    // (the first, picture-made grip, put back at the user's word)
    const uint8_t*   m_gripClearForm = nullptr;
    float            m_gripClear = 0.0f;
    const uint8_t*   m_curlsFitForm = nullptr;
    VrFingerCurls    m_curlsFit = { };

    const uint8_t*   m_slabForm = nullptr;
    VrVector3        m_slabUp, m_slabFwd, m_slabSide;
    float            m_slabStart = 0.0f;
    float            m_slabStep = 1.0f;
    std::vector<MagazineSlab> m_slabs;
    // 30/10: per weapon, the magazine moved across its length in the palm's frame (cm) and the curls closed on it
    const uint8_t*   m_fistForm = nullptr;
    VrVector3        m_fistShift;
    VrFingerCurls    m_fistCurls = { };

    /// 30/10: the magazine's slabs, once per weapon, along its axes
    void buildMagazineSlabs(const uint8_t* form, const VrVector3& up, const VrVector3& fwd, const VrVector3& side);

    /// 30/10: how far a point (the game world) is from the magazine drawn at a pose (game units; 0 inside)
    float magazineGap(const VrVector3& at, const VrGameTransform& pose, float scale) const;

    /// 30/10: whether a segment (the game world) passes within reach of the magazine
    bool segmentMeetsMagazine(const VrVector3& from, const VrVector3& to, const VrGameTransform& pose, float scale) const;
    const uint8_t*   m_snugLoggedForm = nullptr;
    VrVector3        m_magazineAxis;
    VrVector3        m_magazineHeld;
    bool             m_hasMagazine = false;
    bool             m_magazineFired = false;
    VrVector3        m_magazineCentre;
    bool             m_hasMagazineCentre = false;
    // 29/10: a gun without a scope: its ##SightingNode (the world's frame) and the way it points, for shots along its
    // sights' line while it is aimed down them
    bool             m_hasIronSight = false;
    VrVector3        m_ironSight;
    VrVector3        m_ironForward;
    uint32_t         m_ironLogs = 0;
    uint32_t         m_ironMissLogs = 0;
    const uint8_t*   m_ironLoggedForm = nullptr;
    // 29/10: the gun held with both hands, as the game holds it at rest and through a shot (a log)
    const uint8_t*   m_holdForm = nullptr;
    // 29/10: the game's left hand off the gun: both hands aim along its barrel, the left one drawn at its controller
    bool m_heavyGrip = false;   // 05/11: a handle or launcher weapon: taken anywhere along it, the left hand on its handle
    bool             m_supportOffGun = false;
    /// 07/11: the left hand where the game holds the gun with both hands (slid back along it within the arm's reach)
    bool             m_supportOnGun = false;
    /// 26/11 (d3d9.vrPistolBraceCup): the left hand's target (drawn frame) cupping the right hand on a braced pistol, for placeOtherHand this frame
    bool             m_hasBraceTarget = false;
    VrGameTransform  m_braceTarget;
    const uint8_t*   m_braceLogged    = nullptr;
    /// 07/11: the left hand free at its controller while a weapon is out (the game's pose holds it on the weapon)
    bool             m_leftFreeWeapon = false;
    uint32_t         m_leftFreeLogs = 0;
    uint32_t         m_upperRestLogs = 0;
    /// 07/11: the right hand holding the weapon (placed by it, not the free pose)
    bool             m_rightOnWeapon = false;
    /// 07/11: the left hand's place on the gun, kept from when it took hold (in the weapon node's frame)
    bool             m_supportLocked = false;
    uint8_t*         m_supportLockNode = nullptr;
    VrGameRotation   m_supportLockRot;
    VrVector3        m_supportLockAt;
    /// 08/11: the gun's best place for the left hand seen (the farthest from its node: the handguard, not the magazine)
    uint8_t*         m_supportBestNode = nullptr;
    VrGameRotation   m_supportBestRot;
    VrVector3        m_supportBestAt;
    /// 08/11: the game's left hand held still on the gun (its pose there, how long)
    VrVector3        m_supportStillAt;
    float            m_supportStillFor = 0.0f;
    std::chrono::steady_clock::time_point m_supportStillClock;
    bool             m_hasSupportStill = false;
    uint32_t         m_supportReachLogs = 0;
    const uint8_t*   m_loggedOffGun = nullptr;
    // 29/10: measured only held with both hands as the game draws them (a free left hand is ours), latched per weapon
    const uint8_t*   m_offGunForm = nullptr;
    const uint8_t*   m_offGunMeasured = nullptr;
    uint32_t         m_twoHandedFrames = 0;
    // 29/10: how the weapon was last drawn in V.A.T.S. (a log)
    int              m_vatsDrawLogged = 0;
    uint32_t         m_vatsDrawLogs = 0;
    VrGameRotation   m_holdRest;
    VrVector3        m_holdSupport;
    VrVector3        m_holdRight;
    bool             m_holdFiring = false;
    float            m_holdTurn = 0.0f;
    float            m_holdSupportMoved = 0.0f;
    float            m_holdRightMoved = 0.0f;
    uint32_t         m_holdLogs = 0;
    float            m_magazineRadius    = 0.0f;
    const uint8_t*   m_magazineForm = nullptr;
    VrGameRotation   m_magazineGrip;
    bool             m_hasMagazineGrip = false;
    uint8_t*         m_hiddenMagazine = nullptr;
    // A round the game hides, shown by the VR layer while it is held
    uint8_t*         m_shownRound = nullptr;
    bool             m_loggedMagazine = false;

    // Where the magazine was last drawn out of the weapon, in the game
    // world, and the blend from there when it moves between the hand and
    // the well (1 when done)
    VrGameTransform  m_magazineDrawn;
    bool             m_hasMagazineDrawn = false;
    // 30/10: the fist's blade logged
    bool             m_loggedFistBlade = false;
    VrGameTransform  m_magazineFrom;
    float            m_magazineBlend = 1.0f;

    // Parts of the weapon to glow, and those found at the last placement
    // of the model, in the model below its root, with the model as placed
    VrReloadParts         m_highlight;
    uint8_t*              m_highlightRoot = nullptr;
    std::vector<uint8_t*> m_highlightParts;
    VrGameWorldTransforms m_highlightDrawn;

    // The left hand loading a weapon round by round: where its handful
    // is, the time in the loading loop, and where a round enters the port
    VrRoundState     m_roundState = VrRoundState::Empty;
    float            m_roundTime  = 0.0f;
    VrVector3        m_roundPort;
    bool             m_hasRoundPort = false;

    // The magazine is a round, held between the thumb and the index
    // finger: the round in the left hand bone's frame then, in units of
    // the hand's scale
    bool             m_pinched = false;
    VrGameTransform  m_pinchInHand;
    bool             m_hasPinch = false;

    // Rack part of the weapon in the hand: how the hand holds it, where it
    // is home in the right hand's frame, the way back and its length, and
    // its rack part the name was logged for, compared but not dereferenced
    bool             m_rackHeld = false;
    float            m_rackPull = 0.0f;
    float            m_rackRest = 0.0f;
    VrVector3        m_rackCentre;
    VrVector3        m_rackAxis;
    float            m_rackTravel = 0.0f;
    float            m_rackBehind = 0.0f;
    bool             m_hasRack = false;
    // 08/11 (MODWVR's, fnv-re/modwvr-exato-ferrolho.md §6): the rack part's radius and kind; the left hand pinned to it
    // while held (its place and turn from the part's point in the weapon's turn, taken once at the grab), its fingers
    // closed on the part's mesh then; the part's mesh points in its own frame
    float            m_rackRadius = 0.0f;
    bool             m_rackLever  = false;
    // 22/11 (d3d9.vrPumpSupportHand): a pump's forend, the way it is pulled back in the weapon's frame, how far the support hand holds it back (m)
    bool             m_rackPump   = false;
    VrVector3        m_rackAxisWeapon = { -1.0f, 0.0f, 0.0f };
    float            m_pumpSupportPull = 0.0f;
    bool             m_rackPinned = false;
    VrGameTransform  m_rackPinInHand;
    VrGameTransform  m_rackPinPose;
    VrVector3        m_rackPinCentre;
    VrFingerCurls    m_rackPinCurls = { 0.6f, 0.8f, 0.8f, 0.8f, 0.8f };
    const uint8_t*   m_rackPointsNode = nullptr;
    std::vector<VrVector3> m_rackPoints;
    uint32_t         m_rackPinLogs = 0;
    bool pinRack(uint8_t* rack, const VrGameTransform& partPose, uint8_t* otherHand, const VrVector3& shift, uint8_t* weapon);
    const uint8_t*   m_loggedRack = nullptr;

    // Action that opens in the hand: whether it is to be open, how far it
    // is open (0 closed, 1 open), whether the weapon has one, whether it
    // is a revolver's, the direction of a break action's barrel and the
    // axis a revolver is flicked open about, in the right hand's frame,
    // and the turn of the hinge part in the weapon node's frame as drawn
    bool             m_actionOpen = false;
    float            m_actionSwing = 0.0f;
    bool             m_hasHinge = false;
    bool             m_swingAction = false;
    VrVector3        m_actionBarrel;
    VrGameRotation   m_actionTurn;
    VrVector3        m_actionRoll;

    // The shells of a break action besides the one found as its round: the
    // caravan shotgun has one part per shell. Each one's pose relative to
    // that round, for the weapon form they were measured on (compared but
    // not dereferenced), and those the VR layer culled, compared but only
    // touched once found in the weapon again.
    struct OtherShell {
      uint8_t*        part;
      VrGameTransform fromRound;
    };

    std::vector<OtherShell> m_otherShells;
    const uint8_t*   m_otherShellsForm = nullptr;
    std::vector<uint8_t*> m_hiddenShells;

    // The game's reload animation of the weapon form it was read for,
    // compared but not dereferenced, how many times it was tried for it and
    // how many draws to wait before the next try
    VrReloadAnimation m_reloadAnimation;
    bool             m_hasReloadAnimation = false;
    const uint8_t*   m_reloadForm = nullptr;
    uint32_t         m_reloadTries = 0;
    uint32_t         m_reloadWait = 0;

    // Lock over the magazine: how far it is to be turned open and whether
    // it is drawn so, its middle in its own frame, and where it turns
    // about, its axis and its arm (shut) in the right hand's frame
    float            m_lockTurn = 0.0f;
    bool             m_lockDriven = false;
    VrVector3        m_lockCentre;
    bool             m_hasLockCentre = false;
    VrVector3        m_lockPivot;
    VrVector3        m_lockAxis;
    VrVector3        m_lockArm;
    bool             m_hasLock = false;
    bool             m_loggedLock = false;

    // Set while the game creates a projectile aimed with the hand, so that
    // its auto-aim leaves it alone
    bool             m_handAimedShot = false;

    // The thrown weapon in the hand, whether it is armed, and whether the
    // next one is to be shown
    VrHeldThrown     m_thrown;
    bool             m_hasThrown  = false;
    VrThrowArmState  m_throwArm;
    bool             m_showThrown = false;

    // Where the pin is in the left controller's frame while the hand
    // holds it, taken when it took it
    VrGameTransform  m_pinInHand;
    bool             m_hasPinInHand = false;

    // Last projectile thrown by hand, compared but not dereferenced
    uint8_t*         m_thrownProjectile = nullptr;

    // Set while the game fires a weapon thrown by hand, and the projectile
    // whose speed was set, compared but not dereferenced
    VrThrowRelease   m_throwRelease;
    bool             m_throwing = false;
    const uint8_t*   m_throwSped = nullptr;
    VrThrowSpeeds    m_throwSpeeds;

    // Thrown weapon whose model was last logged, compared but not
    // dereferenced
    const uint8_t*   m_loggedThrownForm = nullptr;
    uint32_t         m_loggedThrownObjects = 0;
    bool             m_loggedPin = false;
    bool             m_loggedLighter = false;
    int32_t          m_loggedLighterSource = 0;

    // Sparks of the lit fuse, see emitSparks: the system's time they
    // started from, less the particles already given, and of the last
    // frame; the system's time as left after that frame, and whether the
    // game updates the system itself
    bool             m_canEmitSparks = false;
    bool             m_sparking      = false;
    bool             m_loggedSparks  = false;
    bool             m_sparkUpdated  = false;
    bool             m_sparkGameClock = false;
    float            m_sparkStart    = 0.0f;
    float            m_sparkLast     = 0.0f;
    float            m_sparkBegin    = 0.0f;
    float            m_sparkSeen     = 0.0f;
    bool             m_loggedSparkState = false;

    // The particle system's parts the model culls, shown while the fuse
    // sparks, and the system they belong to, compared but not dereferenced
    // unless it is still in the hand
    std::array<uint8_t*, 4> m_sparkShown = { };
    uint32_t         m_sparkShownCount = 0;
    const uint8_t*   m_sparkShownSystem = nullptr;

    // How the game's idle pose holds the lighter in the left hand, see
    // measureIdleLighter, for the weapon form compared but not dereferenced
    VrLighterHold    m_idleLighter;
    const uint8_t*   m_idleLighterForm = nullptr;
    bool             m_hasIdleLighter  = false;
    bool             m_idleLighterUpdated = false;
    int32_t          m_loggedIdleLighter = -1;

    // The game's attack animation of the grenade or mine in the hand, read
    // once its model is in the hand, and the weapon it was read for,
    // compared but not dereferenced
    VrThrowAnimation m_throwAnimation;
    bool             m_hasThrowAnimation   = false;
    const uint8_t*   m_throwAnimationForm  = nullptr;
    uint32_t         m_throwAnimationTries = 0;
    uint32_t         m_throwAnimationWait  = 0;

    // Thrown weapon held as its attack animation lets go of it, see
    // regripThrown: the weapon it was read for, compared but not
    // dereferenced, whether the hand holds it so, and the weapon node's
    // own local transform while it is posed
    VrThrownGrip     m_thrownGrip;
    bool             m_hasThrownGrip    = false;
    bool             m_usesThrownGrip   = false;
    const uint8_t*   m_thrownGripForm   = nullptr;
    uint32_t         m_thrownGripTries  = 0;
    uint32_t         m_thrownGripWait   = 0;
    VrGameRotation   m_gripSavedRotate;
    VrVector3        m_gripSavedTranslate;
    float            m_gripSavedScale   = 1.0f;

    // The identity, for a part held at the hand bone itself
    VrGameTransform  m_atHandBone;

    // Weapon node whose barrel angle was last logged, compared but not
    // dereferenced
    const uint8_t*   m_loggedBarrelWeapon = nullptr;

    // Weapon whose parts were last logged, compared but not dereferenced,
    // and the number of objects of its model then
    const uint8_t*   m_loggedPartsForm    = nullptr;
    uint32_t         m_loggedPartsObjects = 0;

    bool             m_loggedActive = false;
    bool             m_loggedFrame  = false;
    bool             m_loggedArms   = false;
    bool             m_loggedOtherHand = false;
    bool             m_loggedTwoHanded = false;
    bool             m_loggedTwoHandedMelee = false;
    // 30/10: a two-handed melee weapon's upper grip (where the game's right hand held it), drawn this frame
    bool             m_hasMeleeTop = false;
    VrVector3        m_meleeTop;
    VrGameTransform  m_meleeTopInHand;
    // 31/10 (user: the two-handed melee weapons, the left hand's wrist adjusted too): the editor on the left hand (A past
    // all the fingers, a two-handed melee weapon held), the weapon held two-handed, where the left hand is placed on it
    // while it is (the weapon's frame, game units) and of which weapon, its fingers kept
    bool             m_meleeEditLeft = false;
    bool             m_meleeTwoHandedType = false;
    bool             m_meleeLeftPlacing = false;
    // 31/10: a claw's nails measured on its model (the hand's frame), for which weapon
    VrBlade          m_clawBlade;
    const uint8_t*   m_clawForm = nullptr;
    bool             m_hasClawBlade = false;
    // 31/10: the left hand's place where it took a two-handed melee weapon (the weapon's frame), for which weapon
    VrGameTransform  m_meleeGrabInWeapon;
    const uint8_t*   m_meleeGrabForm = nullptr;
    bool             m_meleeGrabFresh = false;
    // 02/11 (user, Hard Bullet: the bat held where he wants, both hands on it): where the left hand holds the
    // two-handed melee weapon, in the right hand's frame; the weapon then lies along the line between the hands
    VrVector3        m_meleeSupport = { };
    bool             m_hasMeleeSupport = false;
    bool             m_meleeLever = false;
    // 02/11 (user: the right hand fixed on the two-handed swords; it must slide on the handle): how far the weapon is
    // slid up in the right hand (m, the right hand that far down its handle), for which weapon, and as the left took it
    float            m_rightSlide = 0.10f;
    const uint8_t*   m_rightSlideForm = nullptr;
    float            m_meleeSlideAtGrab = 0.10f;
    float            m_meleeSupportLength = 0.0f;
    uint32_t         m_rightSlideLogs = 0;
    float            m_rightSlideLogged = 0.10f;
    bool             m_loggedMeleeLever = false;
    uint32_t         m_meleeGrabLogs = 0;
    VrGameTransform  m_meleeLeftInWeapon;
    const uint8_t*   m_meleeLeftForm = nullptr;
    VrFingerCurls    m_meleeLeftCurls = { };

    // 31/10: the left hand's place on a two-handed melee weapon as the player set it (the weapon's frame), false if
    // none; its fingers' curls where he curled them
    bool meleeLeftAdjust(const uint8_t* form, VrGameTransform& inWeapon, VrFingerCurls& curls, bool& curled) const;
    void saveMeleeLeft(const uint8_t* form, const VrGameTransform& inWeapon);
    bool             m_loggedMeleeTop = false;
    bool             m_loggedBraced = false;
    bool             m_loggedSnapAim = false;
    bool             m_loggedPipBoy = false;
    bool             m_loggedRightHand = false;
    bool             m_loggedFist = false;
    bool             m_loggedScreen = false;
    bool             m_loggedPipBoyScale = false;
    bool             m_loggedAutoAim = false;

    // Objects culled by the VR layer, compared but not dereferenced until
    // they are found in the model again, and whether the right hand and the
    // weapon are among them
    std::vector<uint8_t*> m_hiddenObjects;
    bool             m_hidesRightHand = false;
    bool             m_hidesModel = false;
    uint32_t         m_unhideLogs = 0;
    bool             m_loggedHidden = false;
    // The weapon node is culled while the weapon is holstered
    bool             m_hidesHolstered = false;
    bool             m_loggedFreeHands = false;

    static void __fastcall updateHook(
            uint8_t*              object,
            void*                 unused,
            void*                 updateData);

    static void __fastcall pipBoyUpdateHook(
            uint8_t*              object,
            void*                 unused,
            void*                 updateData);

    static void* __cdecl createProjectileHook(
            void* projectile, void* shooter, void* target, void* weapon,
            float x, float y, float z, float heading, float pitch,
            uint32_t a9, uint32_t a10, uint32_t a11, uint32_t a12,
            float spreadHeading, float spreadPitch, uint32_t a15);

    static float __fastcall projectileSpeedHook(
            uint8_t*              projectile,
            void*                 unused);

    static void __fastcall flameProcess3DHook(
            uint8_t*              projectile,
            void*                 unused);

    static void __fastcall flameUpdateHook(
            uint8_t*              projectile,
            void*                 unused,
            float                 dt);

    // 27/10: the game's muzzle flash placed (and its sparks let go) at the muzzle in the hand
    static void __fastcall muzzleFlashPlaceHook(
            uint8_t*              flash,
            void*                 unused,
            uint8_t*              actor);

    static void __fastcall beamProcess3DHook(
            uint8_t*              projectile,
            void*                 unused);

    static void __fastcall beamUpdateHook(
            uint8_t*              projectile,
            void*                 unused,
            float                 dt);

    /**
     * \brief Where the player's shots start, aimed with the hand
     *
     * \param [in] shooter Actor firing
     * \param [out] muzzle World position of the muzzle drawn in the hand
     * \returns \c false unless the player fires the weapon drawn in the
     *    hand, outside V.A.T.S.
     */
    static bool handMuzzle(
      const void*                 shooter,
            VrVector3&            muzzle);

    /**
     * \brief Calls a FlameProjectile or BeamProjectile function with
     *    the shooter's projectile node at the muzzle drawn in the hand
     *
     * The node is restored afterwards: the game animates the first-person
     * model from it.
     */
    template<typename Fn>
    static void withNodeAtMuzzle(uint8_t* projectile, Fn&& call);

    static void __fastcall autoAimHook(
            uint8_t*              player,
            void*                 unused,
            void*                 projectile,
            void*                 releaseNode,
            float*                heading,
            float*                pitch,
            void*                 origin,
            float                 startHeading,
            float                 startPitch);

    static void* __fastcall playSequenceHook(
            uint8_t*              animData,
            void*                 unused,
            void*                 sequence,
            uint32_t              groupId,
            int32_t               sequenceType);

    void placeModel(uint8_t* root, void* updateData);

    void placePipBoyArm(uint8_t* root, const VrVector3& shift, void* updateData);

    void readFingerRigs(uint8_t* root);

    void placeFreeHands(uint8_t* root, const VrVector3& drawnRoot, const VrVector3& shift, void* updateData,
      bool keepWeapon = false);

    // 07/11: MODWVR's holster's place of the weapon (see setModwvrHold)
    uint32_t         m_ttHoldMode   = 0;
    bool             m_ttSupport    = false;
    // 07/11 (user: drawn from the shoulder "it turns, an animation turning the wrist with it"): while the game still
    // settles a gun just drawn, the gun held still and the right hand closed at its controller (no animation shown)
    bool             m_ttDrawFreeze = false;
    // 07/11: MODWVR's spare on the chest: shown, where, its heading; the copy and what it was copied from
    bool             m_spareShow    = false;
    VrVector3        m_spareAt;
    VrVector3        m_spareForward;
    uint8_t*         m_spareCopy    = nullptr;
    uint8_t*         m_spareWeapon  = nullptr;
    const uint8_t*   m_spareSource  = nullptr;

    void placeSpare(uint8_t* root, uint8_t* weapon, const VrVector3& shift, void* updateData);
    // 30/11 (diagnostic): what requestSpareDiag asked, logged by placeSpare
    std::string      m_spareDiag;
    uint32_t         m_spareDiagEyes = 0;
    VrVector3        m_spareDiagLook;
    VrVector3        m_spareDiagUp;
    uint8_t*         m_spareDiagMain = nullptr;
    // 30/11 (the pouch MARK): how the last eye drew the spare: placed, its node from that eye (game units)
    bool             m_spareDrawnPlaced = false;
    VrVector3        m_spareDrawnRel;
    void logSpareDiag(uint8_t* root, uint8_t* weapon, const uint8_t* source, const VrVector3& shift, const char* outcome);
    // 07/11 (user: "the forearm still turns, it must show at the right place at once"): the right hand's grip on each gun
    // as the game holds it settled (kept once its draw settles), the hand put there while a draw is held still
    bool             m_ttRecordGrip = false;
    const uint8_t*   m_ttForm       = nullptr;
    bool             m_ttHasHandTarget = false;
    // 17/11 (MODWVR: a gun in the left hand is at the controller as in the right; the hand is mirrored onto it): the left hand bone's target (drawn frame) while it holds the main gun
    bool             m_ttHasLeftTarget = false;
    VrGameTransform  m_ttLeftTarget;
    // 17/11 (user: the left hand's fingers not on the grip): the game's right-hand finger pose on this gun, mirrored for the left hand (the index left to the trigger)
    std::vector<VrBonePose> m_ttLeftFingers;
    bool             m_ttHasLeftFingers = false;
    // 23/11 (d3d9.vrAkimboLeftHand): the model's 'Akimbo' node (its second gun) this frame, for the left hand; whether the left hand was placed
    // and holds a reload part; the right controller the gun was put at (its recoil in it); the left gun's kick (in the controller's frame);
    // the right hand's finger pose mirrored; each gun's muzzle (0 left, 1 right; from the drawn root, as m_muzzleOffset) and turn
    uint8_t*         m_akimboNode       = nullptr;
    bool             m_akimboHandPlaced = false;
    bool             m_akimboHandHeld   = false;
    VrGameCameraPose m_akimboRightFrame = { };
    VrGameTransform  m_akimboKick;
    std::vector<VrBonePose> m_akimboLeftFingers;
    bool             m_akimboHasMuzzles = false;
    VrVector3        m_akimboMuzzleOffset[2]   = { };
    VrGameRotation   m_akimboMuzzleRotation[2];
    const uint8_t*   m_akimboLogged     = nullptr;
    const uint8_t*   m_akimboHandLogged = nullptr;
    // 17/11: the gun's frame (its hand's, what its parts were measured in) in the left controller's frame (forward, up, right), for the swapped reload
    bool             m_ttHasGunInLeft = false;
    VrGameCameraPose m_ttGunInLeft;
    // 17/11 (MODWVR 0x101C3F30: the support latched, the right controller's place kept in the gun's frame, the gun turned so it points there): gun in the
    // left hand, the right hand on its front
    bool             m_ttSupLatched = false;
    VrVector3        m_ttSupLocal;
    VrGameTransform  m_ttSupHandRel;
    uint32_t         m_ttSupLatches = 0;
    // 17/11: the hands' reload with its roles swapped (see setReloadSwap); the magazine drawn in the right hand (its node, kept out of the gun's move)
    bool             m_reloadSwap   = false;
    uint8_t*         m_magOutOfGun  = nullptr;
    VrGameRotation   m_magGripRight;
    bool             m_hasMagGripRight = false;
    // 17/11 (user: right-hand gun, the left hand grabs the front at a wrong spot for a frame or a few, then snaps): a short trace of each latch
    uint32_t         m_supportTraceLeft = 0;
    uint32_t         m_supportTraces    = 0;
    bool             m_supportTraceWas  = false;
    // 0 the game's animated left hand, 1 the best place kept (the lock to be taken), 2 the lock; how far (cm) that is from the animated hand
    uint32_t         m_supportTraceSrc  = 0;
    float            m_supportTraceGap  = 0.0f;
    VrGameTransform  m_ttHandTarget;
    int32_t          m_ttHolder     = 1;
    uint32_t         m_ttChanges    = 0;
    bool             m_ttVisible    = true;
    bool             m_ttActive     = false;
    uint32_t         m_ttModeWas    = 0;
    int32_t          m_ttHolderWas  = 1;
    uint32_t         m_ttChangesWas = 0;
    bool             m_ttHasLastTo  = false;
    VrGameCameraPose m_ttLastTo;
    VrGameCameraPose m_ttRel;
    VrGameCameraPose m_ttFrozen;
    bool             m_ttBlending   = false;
    float            m_ttBlendT     = 1.0f;
    VrGameCameraPose m_ttBlendFrom;
    uint32_t         m_ttLogs       = 0;
    // 07/11 (user: the weapon in one eye only): the weapon node's own place as the game had it, put back before the
    // next eye's placement and at the frame's end (else the next eye moved it again from there)
    uint8_t*         m_ttSavedNode  = nullptr;
    VrGameRotation   m_ttSavedRotate;
    VrVector3        m_ttSavedTranslate;

    void restoreModwvrLocal();

    void placeModwvrHold(uint8_t* root, uint8_t* weapon, const VrVector3& drawnRoot, const VrVector3& shift,
      VrGameCameraPose& hand, void* updateData);

    // 02/11 (user, Hard Bullet: "redo the whole melee logic, not on the game's animation"): a melee weapon held by
    // the hands themselves. Both hands take the free pose at their controllers (as with no weapon), the weapon is
    // placed by the mod against the hand holding it, where that hand took it; either hand takes it anywhere along it
    // with its grip, both hands hold it along the line between them, the last hand letting go drops it.
    struct MeleeGrip {
      bool      holds = false;
      VrVector3 at    = { };     // the weapon's place in the hand's frame (forward, up, right)
      VrVector3 axes[3] = { };   // the weapon's axes in the hand's frame
      VrVector3 handIn = { };    // the hand's centre in the weapon's frame
      bool      gripWas = false;
    };

    struct MeleeFree {
      bool           active = false;
      const uint8_t* form   = nullptr;
      MeleeGrip      grip[2];        // VrHand order: left, right
      uint32_t       primary = 1;
      bool           armed   = false; // the right grip squeezed once since it came to the hand
      bool           hasWeapon = false;
      VrVector3      at = { };       // the weapon in the world
      VrVector3      axes[3] = { };
      VrVector3      bladeA = { }, bladeB = { };   // its blade in its own frame
      bool           dropWanted = false;
      uint32_t       logs = 0;
      MeleeGrip      rightGrip;      // 02/11: how the right hand held it as the game gave it (each hand's grip from it)
    };

    MeleeFree m_meleeFree;
    bool      m_rightGrip = false;
    // 02/11 (the log: "both hands let go, it falls" then "on" again at once, the drop asked for wiped with it): a drop
    // kept until the renderer takes it, and the hands do not take the weapon over again for a while after one
    bool      m_meleeDropPending = false;
    float     m_meleeRetakeWait  = 0.0f;

    void captureMeleeFree(uint8_t* weapon, const uint8_t* form, const VrVector3& shift);

    void placeMeleeFree(uint8_t* root, uint8_t* weapon, const VrVector3& drawnRoot, const VrVector3& shift, void* updateData);

    static PipBoyNodes findPipBoy(uint8_t* root);

    void measurePipBoyScreen(const PipBoyNodes& nodes);

    void scalePipBoy(const PipBoyNodes& nodes);

    /// 12/11: the Pip-Boy model worn (its key), logged as it changes
    void notePipBoyModel(uint8_t* root, const PipBoyNodes& nodes);

    /// 12/11: the Pip-Boy model placed: its own place moved and turned by the adjustment, grown by the size wanted
    void writePipBoyPlacement(const PipBoyNodes& nodes, const VrVector3& offset, const VrGameRotation& turn, float wanted);

    /// 12/11: a point of the Pip-Boy model (in the twist bone's frame, unscaled) where the model's own place has it
    VrVector3 pipBoyOwnPoint(const VrVector3& point, float parentScale) const;

    /// 12/11: the Pip-Boy model is moved or turned by the user's adjustment
    bool pipBoyAdjusted() const;

    /// 12/11: the Pip-Boy editor: the right hand within reach, and the Pip-Boy it holds following it (the arms placed)
    void dragPipBoy(uint8_t* root, void* updateData);

    /// 12/11: whether the Pip-Boy worn is held (its Selection Menu ini, the VR menu's choice), logged
    void decidePipBoyType();

    /// 12/11: the frame a held Pip-Boy's model is placed in, as the twist bone would be with the left hand at its free
    /// pose: the drawn left hand's (in the hand) or a hand hanging at the hip's (on the hip); false: not known
    bool pipBoyHeldFrame(const PipBoyNodes& nodes, VrGameRotation& rotate, VrVector3& translate, float& scale) const;

    /// 12/11: a held Pip-Boy drawn in the left hand or on the hip (for this eye), the arm kept shown
    void placeHandheldPipBoy(uint8_t* root, void* updateData);

    /// 12/11: the left arm's meshes culled by something else than FNVVR shown again (a held Pip-Boy)
    void keepPipBoyArmShown(uint8_t* root, const PipBoyNodes& nodes);

    /// 12/11: the left arm's and the Pip-Boy's meshes and whether they are drawn, logged once a model
    void logPipBoyArmCensus(uint8_t* root, const PipBoyNodes& nodes);

    /// 12/11: a held Pip-Boy leaves the forearm bare: the armour's full sleeve shown (added once), the short one hidden;
    /// worn again, as the game has it
    void fillHeldForearm(uint8_t* root, bool want, void* updateData);

    /// 12/11: the armour's full sleeve read from its model and added to the first-person upper body, bound to its bones
    uint8_t* graftHeldSleeve(uint8_t* root, uint8_t* part, uint8_t* shortSleeve, void* updateData, std::string& why);

    /// 12/11: the left hand's curls holding the Pip-Boy: the model's own (its editor), else a natural hold
    VrFingerCurls pipBoyHoldCurls() const;

    void updateGrip(GripKind kind, bool canHold, const VrVector3& support);

    void measureBlade(const uint8_t* weapon, const VrGameCameraPose& hand);

    void placeThrown(
            uint8_t*              root,
            uint8_t*              weapon,
            uint8_t*              otherHand,
      const uint8_t*              form,
            int8_t                type,
      const VrGameCameraPose&     hand,
      const VrVector3&            shift,
            void*                 updateData);

    void readThrowAnimation(
      const uint8_t*              form,
            int8_t                type,
      const VrThrowAnimationNodes& nodes);

    /**
     * \brief Holds a thrown weapon as its attack animation lets go of it
     *
     * When the game's idle holds the weapon turned far from that, such as
     * a spear held as a cane that the attack flips in the hand, the
     * weapon node is posed in the right hand as at the release and its
     * world transform updated. It keeps that local transform until
     * restoreThrownGrip, after the model's update.
     *
     * \returns Whether the weapon node was posed
     */
    bool regripThrown(uint8_t* root, uint8_t* weapon, const uint8_t* form, void* updateData);

    /**
     * \brief Gives the weapon node its own local transform back and poses
     *    the parts below it as at the release
     */
    void restoreThrownGrip(uint8_t* weapon, void* updateData);

    void posePart(uint8_t* part, const VrPartPose& pose, void* updateData);

    void poseParts(uint8_t* node, const std::vector<VrPartPose>& poses, void* updateData);

    void placeThrownPin(uint8_t* pin, const VrGameCameraPose& hand, const VrGameTransform& controller, void* updateData);

    /**
     * \brief Gives the lit fuse its sparks
     *
     * The particle system's emitter gives as many particles as the
     * attack animation would since the last frame, while the weapon in
     * the hand is armed by its fuse. The system is updated here unless
     * the game updates it.
     *
     * \param [in] sparks The particle system, or \c nullptr
     * \param [in] model The weapon's model the system is in
     */
    void emitSparks(uint8_t* sparks, uint8_t* model);

    /**
     * \brief Culls again the parts of the particle system shown for the
     *    sparks
     *
     * \param [in] sparks The particle system in the hand this frame, or
     *    \c nullptr: the parts are only touched if it is the one they
     *    belong to, which is then still alive
     */
    void hideSparks(uint8_t* sparks);

    /**
     * \brief Logs what became of the sparks once, after they have burnt
     *    for a while
     */
    void logSparks(uint8_t* sparks, uint8_t* controller, float time);

    void placeLighter(
            uint8_t*              lighter,
            uint8_t*              flame,
            uint8_t*              otherHand,
      const VrGameCameraPose&     controller,
      const VrVector3&            shift,
            void*                 updateData);

    void setThrowSpeed(uint8_t* projectile);

    void findHighlight(uint8_t* root, uint8_t* weapon, uint8_t* hinge, uint8_t* lock, bool swing);

    /**
     * \brief A part of the weapon the left hand holds as the reload
     *    animation does
     */
    struct HeldPart {
      /// Where the part is drawn
      VrGameTransform                pose;
      /// The part in the hand bone's frame, in units of the hand's scale
      const VrGameTransform*         inHand;
      /// Rotations of the bones below the hand
      const std::vector<VrBonePose>* fingers;
      /// 30/10: the fingers closed on the part's shape instead (each until it touches it), or \c nullptr
      const VrFingerCurls*           curls = nullptr;
    };

    /**
     * \brief 30/10 (user: "hold the magazine for real, the finger bones closed on it, as other games do"): the left
     *    hand's fingers closed on the magazine it holds, each until it meets the magazine's box (its shown vertices
     *    in its own frame), the hand where the reload animation puts it
     *
     * \returns Whether the fingers were fitted (the rig and the box known)
     */
    bool fitMagazineFingers(uint8_t* magazine, const VrGameTransform& pose, const VrGameTransform& inHand,
      float handScale, const uint8_t* form, VrFingerCurls& curls);

    /// 30/10: the hand and the magazine written once per weapon for the offline pictures (fnvvr\\grip_last.json)
    void dumpGrip(const uint8_t* form, const VrGameTransform& pose, float scale, const VrVector3& low,
      const VrVector3& high, const VrFingerRig& rig, const VrGameCameraPose& controller, const VrGameTransform& target,
      const VrFingerCurls& curls);

    /// 30/10: the magazine's box measured once per weapon (its shown vertices in its own frame)
    bool measureMagazineBox(uint8_t* magazine, const uint8_t* form);

    /**
     * \brief 30/10 (the grip's picture: the open fingers went through the magazine, none could close): the magazine
     *    slid along the palm's direction, at the reload animation's angle, until it rests against the hand without
     *    going through the palm or the open fingers; the hand stays where the animation puts it
     *
     * \returns Whether it was placed (pose and inHand changed)
     */
    bool snugMagazine(uint8_t* magazine, VrGameTransform& pose, VrGameTransform& inHand, float handScale,
      const uint8_t* form);

    /**
     * \brief 30/10 (user: "redo every magazine, the hand must take it right, see how Titanfall does it"): the magazine
     *    held in the left hand as Titanfall 2's reloads hold that kind of magazine (R-201, Flatline, CAR, P2016,
     *    Spitfire, Devotion; fnvvr-build: tf2-extract/work/grips), measured in the palm's frame (origin the middle
     *    knuckle, X the fingers' way, Y index to little knuckle, Z out of the back of the hand) and put in this hand's
     *    palm; the hand stays at its free pose around the controller
     *
     * \param [out] pose The magazine where it is drawn
     * \param [out] inHand The magazine in the hand bone's frame, for placeOtherHand
     * \param [out] curls Titanfall's curls of that grip
     */
    bool tf2Grip(uint8_t* magazine, const uint8_t* form, const VrVector3& shift, float handScale,
      VrGameTransform& pose, VrGameTransform& inHand, VrFingerCurls& curls);

    /// 30/10: a round drum held by its rim in the palm
    bool discGrip(uint8_t* magazine, const uint8_t* form, const VrVector3& shift, float handScale,
      const VrVector3& up, const VrVector3& fwd, const VrVector3& mid, float diameter, float thickness, float scale,
      VrGameTransform& pose, VrGameTransform& inHand, VrFingerCurls& curls);

    /**
     * \brief Puts the free left hand around its controller
     *
     * \param [in] held The part the hand holds where it is drawn, or
     *    \c nullptr
     */
    void placeOtherHand(
            uint8_t*              root,
            uint8_t*              otherHand,
      const VrVector3&            shift,
            void*                 updateData,
      const HeldPart*             held);

    /**
     * \brief How the left hand holds the lighter of the weapon in the right
     *    hand: as the game's idle pose holds it, else as its attack
     *    animation does
     *
     * \returns \c nullptr if neither brings it within reach of the hand
     */
    const VrLighterHold* lighterHold(const uint8_t* form) const;

    /**
     * \brief Reads how the game's idle pose holds the lighter in the left
     *    hand
     *
     * Once per frame, with the model as the game animates it, before the
     * left hand is moved: the lighter in the hand bone's frame and the
     * fingers on it, kept while it is within reach of the hand.
     *
     * \param [in] weapon The weapon node
     * \param [in] otherHand The left hand bone
     */
    void measureIdleLighter(uint8_t* root, uint8_t* weapon, uint8_t* otherHand, const uint8_t* form);

    /**
     * \brief The part the left hand holds while a thrown weapon is in the
     *    right hand, as the game holds it
     *
     * The lighter (see lighterHold), or the pin while the hand holds it.
     * A lighter out of reach of the hand in the game's poses stands in the
     * hand at a fixed pose: the hand is then at its free pose with the
     * attack animation's fingers.
     *
     * \param [in] form The weapon in the right hand
     * \param [in] otherHand The left hand bone
     * \param [out] held Where the part is drawn and how the hand holds it
     * \returns \c false if the hand holds nothing
     */
    bool thrownHeldPart(const uint8_t* form, uint8_t* otherHand, const VrVector3& shift, HeldPart& held) const;

    /**
     * \brief Finds how the action of the weapon opens
     *
     * A break action is not loaded round by round, has no magazine part
     * and has a hinge part. A revolver (a one-handed pistol) has a speed
     * loader, or is loaded round by round through a loading gate.
     *
     * \param [out] kind How it opens
     * \returns The hinge part or the loading gate, or \c nullptr if there
     *    is none or the reload animation tells which part swings out
     */
    static uint8_t* findAction(uint8_t* weapon, const uint8_t* form, ActionKind& kind);

    /**
     * \brief Draws the action as far open as it is
     *
     * The hinge part turns in the weapon as the reload animation turns
     * it, and the weapon stays in the hand: a break action's hinge part,
     * named as a stock, carries the barrel, the shells and the muzzle,
     * and a revolver's swings its cylinder out or is its loading gate.
     *
     * \param [in] hinge The part found by findAction
     */
    void openAction(
            uint8_t*              weapon,
            uint8_t*              hinge,
            ActionKind            kind,
      const uint8_t*              form,
            void*                 updateData);

    /**
     * \brief Finds where the left hand holds a round between its thumb
     *    and its index finger
     *
     * The middle of their last joints, with the fingers posed as they are
     * on a held part, in the hand bone's frame: the round keeps the
     * rotation in the hand the reload animation gives it, its centre goes
     * there. Sets m_pinchInHand.
     *
     * \param [in] centre The centre of the round's meshes in its frame
     * \param [in] scale The round's scale over the hand's
     */
    void pinchRound(uint8_t* otherHand, const VrVector3& centre, float scale);

    /**
     * \brief The magazine, or round, in the left hand bone's frame while
     *    the hand holds it
     */
    const VrGameTransform& magazineInHand() const {
      return m_pinched && m_hasPinch ? m_pinchInHand : m_reloadAnimation.magazineInHand;
    }

    /**
     * \brief Where the magazine held by the left hand is drawn, the hand
     *    taking its free pose around its controller
     *
     * \param [in] handScale The left hand bone's scale
     * \param [in] shift Offset from the world to the model's drawing space
     */
    VrGameTransform magazineAtController(float handScale, const VrVector3& shift) const;

    /**
     * \brief Culls the cartridges in a revolver's cylinder while it is
     *    emptied
     *
     * Its live rounds and spent cases, not those of its speed loader, from
     * the time it is swung open until a speed loader is pushed home.
     */
    void hideCylinder(uint8_t* weapon);

    /**
     * 27/10: the game's muzzle flash, hung below the first-person root where
     * the projectile node was before the weapon was put in the hand, moved to
     * the muzzle node as it is drawn.
     */
    void placeMuzzleFlash(uint8_t* player, uint8_t* root, uint8_t* weapon, uint8_t* muzzle, void* updateData);
    void placeOffhandFlash(uint8_t* node, bool show, void* updateData);

    /**
     * \brief Draws the other shells of a break action with its round
     *
     * In the weapon they are where the game draws them, culled while the
     * action is emptied, and in the hand they keep their place next to the
     * round.
     *
     * \param [in] round The round part
     * \param [in] pose Where the round is drawn, or \c nullptr if the game
     *    draws it in the weapon or it is not drawn
     */
    void placeOtherShells(
            uint8_t*              weapon,
            uint8_t*              round,
      const uint8_t*              form,
      const VrGameTransform*      pose,
            void*                 updateData);

    /**
     * \brief Finds the weapon's magazine and where it is drawn
     *
     * The magazine of a break action (with a hinge) is its shells, that of
     * a revolver its speed loader, or its round with a loading gate.
     * \param [out] pose Where the magazine is drawn, in the model's
     *    drawing space
     * \returns The magazine to draw at the pose, or \c nullptr if the
     *    game draws it in the weapon or it is not drawn
     */
    uint8_t* placeMagazine(
            uint8_t*              root,
            uint8_t*              weapon,
            ActionKind            action,
            uint8_t*              hinge,
            uint8_t*              leftHand,
            bool                  handPlaced,
      const VrGameCameraPose&     hand,
      const uint8_t*              form,
      const VrVector3&            shift,
            VrGameTransform&      pose);

    /**
     * \brief Finds the weapon's rack part and where it is drawn
     *
     * \param [out] pose Where the rack part is drawn, in the model's
     *    drawing space
     * \returns The rack part to draw at the pose, or \c nullptr if the
     *    game draws it
     */
    uint8_t* placeRack(
            uint8_t*              weapon,
      const VrGameCameraPose&     hand,
            VrGameTransform&      pose);

    /// 23/11 (d3d9.vrMagazineTwins): hides the magazine's twins (its siblings named as it and a number, at its place) while it is out
    void hideMagazineTwins(uint8_t* weapon, uint8_t* magazine, const uint8_t* form);

    /// 23/11 (d3d9.vrAkimboLeftHand): the left hand bone's target (drawn frame) on the akimbo gun: the right hand's place about its controller
    /// mirrored about the left one; its fingers (the right's, mirrored) kept in m_akimboLeftFingers
    bool akimboLeftTarget(uint8_t* root, const VrVector3& shift, VrGameTransform& target);
    /// 23/11: the 'Akimbo' gun put in the drawn left hand (or hidden), the muzzle and shell nodes put on the gun that fires
    void placeAkimboGun(uint8_t* root, uint8_t* weapon, const uint8_t* form, const VrVector3& drawnRoot, void* updateData);
    /// 23/11: with the akimbo gun in the left hand, the muzzle of the gun that fires now (from the drawn root, as m_muzzleOffset) and its turn
    bool akimboMuzzle(VrVector3& offset, VrGameRotation& rotation) const;

    /**
     * \brief Finds the lock over the weapon's magazine and draws it as far
     *    open as it is turned
     *
     * \returns The lock, or \c nullptr if the weapon has none to turn by
     *    hand
     */
    uint8_t* placeLock(
            uint8_t*              weapon,
      const VrGameCameraPose&     hand,
            void*                 updateData);

    /**
     * \brief Draws a part of the weapon at a pose for this update only
     */
    void drawPart(
            uint8_t*              part,
      const VrGameTransform&      pose,
            void*                 updateData);

    bool holdsMagazine() const;

    bool holdsRack() const;

    void hideArms(uint8_t* root, bool rightHand);

    void hideModel(uint8_t* root);

    void updateTitanCockpit(uint8_t* root, uint8_t* weapon, const uint8_t* form,
      const VrVector3& shift, void* updateData);

    bool loadTitanCockpit();

    void placeTitanCockpit(uint8_t* root, const VrVector3& shift, void* updateData);

    void removeTitanCockpit();

    void*    m_cockpit          = nullptr;
    uint8_t* m_cockpitParent    = nullptr;
    bool     m_cockpitFailed    = false;
    void*    m_chutes[MostChutes] = { };
    bool     m_chuteFailed      = false;
    bool     m_loggedTitanArm   = false;

    VrVector3 titanAnchor() const;

    struct TitanArm {
      uint8_t*  shoulder        = nullptr;
      uint8_t*  elbow           = nullptr;
      uint8_t*  wrist           = nullptr;
      std::vector<std::pair<uint8_t*, uint32_t>> fingers;
      std::array<uint8_t*, 2> thumb = { };
      VrVector3 shoulderBind    = { };
      VrVector3 elbowBind       = { };
      VrVector3 wristBind       = { };
      float     palm            = 0.0f;
      bool      found           = false;
      bool      placed          = false;
      VrVector3 shoulderFromEye = { };
      float     reach           = 0.0f;
    };

    void readTitanArms();

    void placeTitanGun(uint8_t* weapon, void* updateData);

    void releaseTitanGun();

    void placeTitanGunParts(uint8_t* weapon, const uint8_t* form, VrVector3 grip,
      const VrGameRotation& rotation, void* updateData);

    void placeTitanPod(void* updateData);

    // 27/10 (user: BT's own XO-16 as in Titanfall 2): its pieces (TitanXO16_<bone>, tools\build_xo16.py) played by
    // Titanfall's clips (reload, reload empty, draw, holster, attack), the gun turned in BT's hand by them, the
    // reload leading his left hand, Titanfall's sounds
    enum Xo16Clip : uint32_t { Xo16Reload, Xo16ReloadEmpty, Xo16Draw, Xo16Holster, Xo16Attack, Xo16ClipCount, Xo16None = Xo16ClipCount };
    bool readXo16Clips();
    const TitanClip* xo16Clip(float& time, uint32_t& kind);
    void animateXo16();
    void leadTitanXo16(const VrVector3& eye);
    void noteXo16Shot();
    std::array<TitanClip, Xo16ClipCount> m_xo16Clips;
    bool                     m_xo16ClipsRead    = false;
    bool                     m_xo16ClipsLoaded  = false;
    bool                     m_xo16Sounds       = false;
    std::vector<uint8_t*>    m_xo16Nodes;
    int32_t                  m_xo16HandIndex    = -1;
    int32_t                  m_xo16GunIndex     = -1;
    int32_t                  m_xo16CurlIndex    = -1;
    std::array<uint8_t*, 2>  m_xo16Wheels       = { };
    std::chrono::steady_clock::time_point m_xo16ReloadStart = { }, m_xo16DrawStart = { }, m_xo16LastShot = { },
                                          m_xo16BurstStart = { }, m_xo16LastShotSound = { };
    bool                     m_xo16Reloading    = false;
    bool                     m_xo16ReloadEmpty  = false;
    bool                     m_xo16Drawing      = false;
    bool                     m_xo16Firing       = false;
    bool                     m_xo16WasShown     = false;
    float                    m_xo16Spin         = 0.0f;
    float                    m_xo16SpinSpeed    = 0.0f;
    float                    m_xo16LastCycle    = -1.0f;
    float                    m_xo16Rumble       = 0.0f;
    // the left hand on the gun (the gun's units, its axes), its fingers, and its share over the controller's
    std::array<VrVector3, 3> m_xo16HandLocal    = { };
    // the XO-16 in the world: the aim's axes (X right, Y the barrel, Z up), turned by its clips
    VrGameRotation           m_xo16Rotation;
    // the same without its clips' turn: its shots and its reticle
    VrGameRotation           m_xo16Rest;
    bool                     m_xo16HasHand      = false;
    float                    m_xo16HandCurl     = 1.0f;
    float                    m_xo16HandWeight   = 0.0f;
    uint32_t                 m_xo16Logs         = 0;

  public:
    void startXo16Reload(bool empty);

    /// A rumble asked for by the XO-16's reload (0: none), taken
    float takeXo16Rumble() {
      float rumble = m_xo16Rumble;
      m_xo16Rumble = 0.0f;
      return rumble;
    }

  private:

    bool      m_gunPartsRead     = false;
    uint8_t*  m_titanXo16        = nullptr;
    uint8_t*  m_titanReticle     = nullptr;
    bool      m_titanXo16Shown   = false;
    VrVector3 m_titanXo16Tip     = { };
    bool      m_loggedTitanParts = false;
    float     m_titanPodClock    = 0.0f;

  public:

    /// The missile trigger was pressed piloting: BT's rocket pod rises and the missile leaves from it
    void startTitanPod();

    /// Whether the stick steers the Titan (the Titan's script moves it); otherwise it stays where it is
    void setTitanSteering(bool steering) {
      m_titanSteering = steering;
    }

    /// The move stick piloting (the cockpit's left control stick leans with it)
    void setTitanMove(const VrVector2& move) {
      m_titanMove = move;
    }

    /// Whether the Titan runs (the left stick's click): its walk is helped along, not its run
    void setTitanRun(bool run) {
      m_titanRunning = run;
    }

    bool m_titanRunning = false;

    /// A wounded enemy is near enough in front to be executed (A)
    bool titanExecutable() const {
      return m_execCandidate != 0 && !m_execActive;
    }

    /// BT takes the wounded enemy in his left hand and crushes it
    void startTitanExecution();

    // 25/10 (user: in BT, take the NPCs in the left hand, break them in two, tear their heads off): the left grip
    // takes whoever BT's left hand reaches and holds them; let go they drop, flung they fly; held, the right grip
    // tears the head off, the left trigger crushes them
    void setTitanLeftGrip(bool held) { m_leftGrip = held; }
    bool titanHolding() const { return m_heldActor != 0; }
    bool titanGrabbedThisPress() const { return m_grabbedPress; }
    void titanHeldAction(uint32_t action) { if (m_heldActor) m_heldPending = action; }
    void updateTitanGrab();
    bool titanKill(uintptr_t actor, int32_t limb, uint32_t type);
    bool      m_leftGrip     = false;
    bool      m_leftGripWas  = false;
    bool      m_grabbedPress = false;
    uintptr_t m_heldActor    = 0;
    uint32_t  m_heldPending  = 0;
    float     m_heldWait     = 0.0f;
    VrVector3 m_leftPalm     = { };
    bool      m_hasLeftPalm  = false;
    VrVector3 m_palmLast     = { };
    VrVector3 m_palmSpeed    = { };
    bool      m_hasPalmLast  = false;
    uintptr_t m_thrownActor  = 0;
    VrVector3 m_heldFrom     = { };
    float     m_heldPull     = 1.0f;
    VrVector3 m_thrownAt     = { };
    VrVector3 m_thrownSpeed  = { };
    float     m_thrownTime   = 0.0f;
    std::chrono::steady_clock::time_point m_grabClock = { };
    bool      m_hasGrabClock = false;
    bool      m_checkedKill  = false;
    bool      m_canKill      = false;

    // 25/10 (user: doomed and the eject, as Titanfall's): out of a doomed Titan the pilot is thrown up high and
    // let down onto the ground found by the Havok ray
    void updateTitanEject();

    /// B held to get out of a doomed Titan: the eject follows
    void armTitanEject() {
      m_ejectArmed = true;
    }
    bool      m_ejectArmed   = false;
    bool      m_ejecting     = false;
    std::chrono::steady_clock::time_point m_ejectStart = { };
    float     m_ejectBase    = 0.0f;
    float     m_ejectHealth  = 0.0f;
    uint8_t*  m_hudEject     = nullptr;
    std::chrono::steady_clock::time_point m_lastEjectLine = { };

    // 25/10 (user: the execution, BT grabbing and crushing a wounded enemy): the enemy offered (and its head, for
    // the marker), the one taken, where it was taken from and BT's hand holding it (world), how far along
    void placeTitanExecute(void* updateData);
    void updateTitanExecute();
    bool      m_execRead      = false;
    uint8_t*  m_execMarker    = nullptr;
    uintptr_t m_execCandidate = 0;
    VrVector3 m_execHead      = { };
    bool      m_execActive    = false;
    uintptr_t m_execTarget    = 0;
    std::chrono::steady_clock::time_point m_execStart = { };
    VrVector3 m_execFrom      = { };
    bool      m_hasExecFrom   = false;
    VrVector3 m_execHold      = { };
    bool      m_hasExecHold   = false;
    bool      m_execCrushed   = false;

    // 25/10 (user: BT walking normally a bit faster): the walk helped along in the game's update of the player
    void updateTitanWalk();
    std::chrono::steady_clock::time_point m_walkTime    = { };
    bool                                  m_hasWalkTime = false;
    // Where the walk's help left BT, to see how far the game itself moved it since
    VrVector3                             m_walkLast    = { };
    bool                                  m_hasWalkLast = false;
    // 11/11: TitanFallout's run slowed (where BT was the last frame), and the log of it
    VrVector3                             m_runLast     = { };
    bool                                  m_hasRunLast  = false;
    float                                 m_runLogWait  = 0.0f;
    uint32_t                              m_runLogs     = 0;

    // 25/10 (user: where the shots go): the XO-16's tracers, flying from the muzzle
    void placeTitanTracers(void* updateData);
    std::array<TitanTracer, 8> m_tracers   = { };
    std::array<uint8_t*, 8>    m_tracerNodes = { };
    bool                       m_tracersRead = false;
    uint32_t                   m_tracerNext  = 0;

    // 27/10 (user: seeing where the shots go): the player's bullets' tracers, in the world's scene graph (copies of
    // the cockpit model's TitanTracer0), flying at the projectile's speed
    struct ShotTracer {
      VrVector3 from;
      VrVector3 way;
      std::chrono::steady_clock::time_point start;
      float     speed = 800.0f;  // m/s
      float     range = 0.0f;    // the game's units
      bool      live  = false;
      // 22/11 (d3d9.vrTracersAllGuns): a flying bullet followed (its form id and reference), where it was last and the way it went
      uint32_t  followId = 0;
      uint8_t*  follow   = nullptr;
      VrVector3 head;
      VrVector3 lastWay;
      // 06/12 (user: "the VSS does not show its slow shot yet"; d3d9.vrTracerFlyingTail): the bullet gone or impacted, the streak runs on
      // to where it ended (endPoint) at its speed (at least ShotTracerTailLeast s), then stops; what it did logged for the first ones
      uint32_t  number     = 0;       // 1.. for the logged ones, 0 = not logged
      uint32_t  framesFly  = 0;       // frames drawn while the bullet flew
      uint32_t  framesTail = 0;       // frames drawn after it ended
      uint32_t  scopeCut   = 0;       // scope passes it was left out of (near the scope's camera)
      uint32_t  scopeKept  = 0;       // scope passes it was drawn in (out in the world)
      bool      ended      = false;
      const char* why      = nullptr; // why it ended
      const char* endFrom  = nullptr; // where its end point came from
      std::chrono::steady_clock::time_point endedAt;
      std::chrono::steady_clock::time_point seenAt;  // the bullet last read alive
      VrVector3 endPoint;
      VrVector3 endTail;              // the streak's tail when the bullet ended
      float     endStreak  = 0.0f;    // its length then (the game's units)
      float     endSeconds = 0.0f;    // how long the tail takes to reach endPoint
      float     flight     = 0.0f;    // s, start to end
      float     streakMost = 0.0f;    // the longest streak drawn (the game's units)
      // where it was drawn this frame (the scope pass leaves out only a streak near its camera)
      VrVector3 drawnTail;
      VrVector3 drawnHead;
      bool      drawn      = false;
      // 06/12 (d3d9.vrRealBullets): a shot we made fly; the line it was sent along (its drop measured from it at the end)
      bool      real       = false;
      VrVector3 sentFrom;
      VrVector3 sentWay;
      // 06/12 b (user: "rounder, and the VSS's looks strange: it should be SLOWER"; d3d9.vrTracerLength): its age in the game's time
      // (the real time times the world's speed: the bullet time slows it), the last placement, the bullet's speed as seen (its flight
      // so far over the real time, m/s), the world's speed then, the streak wanted (units), the head's moves between drawn frames
      // (units), the diameter drawn (units)
      std::chrono::steady_clock::time_point placedAt;
      std::chrono::steady_clock::time_point movedAt;   // the bullet last read somewhere new
      float     gameAge    = 0.0f;
      float     seenSpeed  = 0.0f;
      float     worldSpeed = 1.0f;
      float     streakWant = 0.0f;
      float     stepMost   = 0.0f;
      float     stepSum    = 0.0f;
      uint32_t  steps      = 0;
      bool      hadHead    = false;
      VrVector3 lastHead;
      float     diameter   = 0.0f;
      // 06/12 c (user: "a trail per pellet; trails by the ammunition"): its look by the clip's ammunition (vr_weapon_hand.cpp
      // tracerAmmoStyle): the colour variant (0 orange, 1 bright, 2 fire, 3 white), the diameter and streak times the base, its class;
      // the shot's pellet it is (1..) and how many the shot had so far
      uint8_t     colour    = 0;
      float       widthMul  = 1.0f;
      float       lengthMul = 1.0f;
      const char* style     = nullptr;
      uint32_t    pellet    = 1;
    };

    // 06/12: the shot tracers' slots (8 before; 16 for the automatic guns' flying bullets, live for their whole flight). 06/12 c: 48,
    // a shotgun's pellets each with its own (a 12 Ga. shell's 7 to 9 at once)
    static constexpr uint32_t ShotTracerSlots = 48;
    // 06/12 c: the colour variants of shot_tracer.nif (FnvvrTracerRod/Head, ...Hot, ...Fire, ...White)
    static constexpr uint32_t ShotTracerColours = 4;
    void endShotTracerLog(ShotTracer& tracer, const char* how);
    std::string realBulletDropText(const ShotTracer& tracer) const;
    // returns the diameter drawn (the game's units); 06/12 c: times widthMul (the ammunition's)
    float placeStretchedTracer(uint8_t* node, uint8_t* graph, const VrVector3& tail, const VrVector3& way, float length, const VrVector3& eye,
                               float widthMul = 1.0f);
    // 06/12 c: slot k's rod (or head) of this colour, its copy made at its first use (the orange one, made at the load, otherwise)
    uint8_t* shotTracerNode(uint32_t k, uint32_t colour, bool head);
    // 06/12 d: placeLaserCopy for our own tracer copies, their bounds kept from one check (no VirtualQuery a frame)
    bool placeTracerCopy(uint8_t* node, uint8_t* graph, const VrGameRotation& world, const VrVector3& at, const VrVector3& centre, float radius);
    // 06/12 b (user: "rounder"): the round head (shot_tracer.nif's FnvvrTracerHead), whole to the eye, this wide
    void placeTracerHead(uint8_t* node, uint8_t* graph, const VrVector3& at, float diameter, const VrVector3& eye);

    float shotReach(const VrVector3& from, const VrVector3& way, float range);
    // 27/10: right after a bullet is made, its turn checked (put back on its line), the first few followed
    void checkShot(uint8_t* bullet, const VrVector3& from, float heading, float pitch);
    void followShot();

    struct ShotTrack {
      uint32_t  id      = 0;
      uint8_t*  bullet  = nullptr;
      VrVector3 from;
      VrVector3 way;
      VrVector3 last;
      float     zero    = 0.0f;  // the game's units, 0 when not sighting
      uint32_t  frames  = 0;
      uint32_t  number  = 0;
    } m_shotTrack;
    uint32_t m_shotsFollowed  = 0;
    // 27/10: the first-person model's placements and PlaceCamera's calls, frames without one
    uint32_t m_placements      = 0;
    uint32_t m_placeCalls      = 0;
    uint32_t m_lastPlacements  = 0;
    uint32_t m_lastPlaceCalls  = 0;
    uint32_t m_unplacedFrames  = 0;
    uint32_t m_unplacedLogs    = 0;
    bool     m_loggedPipBoyHands = false;
    uint32_t m_hitLogs        = 0;
    // 08/11: the Stimpak's model (a copy of the game's animation's), hung on a hand's bone, placed once a grab
    void*    m_stimpakNode    = nullptr;
    bool     m_stimpakFailed  = false;
    bool     m_stimpakSet     = false;
    bool     m_stimpakPoints  = false;
    int32_t  m_stimpakHand    = -1;
    // For each hand's bone (0 left, 1 right): the model's place, the needle's point and the mesh's middle
    VrGameRotation m_stimpakRot[2]  = { };
    VrVector3      m_stimpakAt[2]   = { };
    VrVector3      m_stimpakTip[2]  = { };
    VrVector3      m_stimpakBack[2] = { };
    VrVector3      m_stimpakTipOff;
    VrVector3      m_stimpakBackOff;
    bool           m_stimpakArm     = false;
    float          m_stimpakPush    = 0.0f;
    VrVector3      m_stimpakElbowOff;
    VrVector3      m_stimpakWristOff;
    VrVector3      m_stimpakFingersOff;
    void placeHeldStimpak(uint8_t* root, void* updateData);
    // 27/10: the actor on the scope's line at the trigger's press, where it was and how far along the line
    uintptr_t m_pressActor     = 0;
    VrVector3 m_pressActorAt;
    float     m_pressAlong     = 0.0f;
    float     m_pressOff       = 0.0f;  // 27/10: the press's line from the actor taken (the game's units)
    // 27/10: the actor's bone nearest the press's crosshair (its parent's and its own names, the head carried on to
    // its top), the point on it (its share), how far the crosshair was from it and how far away (units)
    bool        m_pressBone      = false;
    std::string m_pressBoneFrom;
    std::string m_pressBoneTo;
    bool        m_pressBoneTop   = false;
    float       m_pressBoneShare = 0.0f;
    float       m_pressBoneApart = 0.0f;
    float       m_pressBoneAlong = 0.0f;
    VrVector3   m_pressCrosshair;
    uint32_t  m_pressLogs      = 0;
    bool pressTarget(const VrScopeSight& sight, VrVector3& target, float& moved);
    uint32_t m_shotCheckLogs  = 0;
    float    m_lastZero       = 0.0f;
    bool     m_formByIdChecked = false;
    bool     m_canFormById     = false;
    void addShotTracer(const VrVector3& muzzle, const VrVector3& from, const VrVector3& way, const void* projectile, uint8_t* bullet);
    bool loadShotTracers();
    std::array<ShotTracer, ShotTracerSlots> m_shotTracers     = { };
    std::array<void*, ShotTracerSlots>      m_shotTracerNodes = { };
    // 06/12 b (user: "rounder"): each slot's round head (empty with the old flat mesh: shot_tracer.nif not installed)
    std::array<void*, ShotTracerSlots>      m_shotTracerHeads = { };
    // 06/12 c: the other colours' copies per slot (made at their first use), and the model's nodes they are copied from
    std::array<std::array<void*, ShotTracerSlots>, ShotTracerColours - 1> m_shotTracerTintRods  = { };
    std::array<std::array<void*, ShotTracerSlots>, ShotTracerColours - 1> m_shotTracerTintHeads = { };
    std::array<uint8_t*, ShotTracerColours> m_shotTracerRodSource  = { };
    std::array<uint8_t*, ShotTracerColours> m_shotTracerHeadSource = { };
    // 06/12 c: the current shot's pellets (its projectiles within ShotTracerApart), their slots, said when the shot is over
    uint32_t                  m_shotPellets      = 0;
    std::array<uint8_t, 16>   m_shotPelletSlots  = { };
    bool                      m_shotPelletsSay   = false;
    uint32_t                  m_shotPelletLogs   = 0;
    uint32_t                  m_shotPelletsCut   = 0;
    // 06/12 (d3d9.vrTracerFlyingTail): the real frames' interval (s, smoothed), measured between placeShotTracers calls
    std::chrono::steady_clock::time_point m_shotTracerPlacedAt;
    float                     m_shotTracerFrame  = 0.028f;
    uint32_t                  m_flyingTracerLogs = 0;
    uint32_t                  m_shotTracerReused = 0;
    uint32_t                  m_shotTracerNext  = 0;
    bool                      m_shotTracersFailed = false;
    bool                      m_shotTracersUsed   = false;
    std::chrono::steady_clock::time_point m_shotTracerLast;
    uint32_t                  m_shotLogs = 0;
    uint32_t                  m_spreadLogs = 0;

    // 25/10 (user: the control sticks with the pilot's hands): the cockpit's sticks lean to the pilot's hand
    // near them (right, left), the left one also with the move stick
    void placeTitanSticks(const VrVector3& shift, void* updateData);
    VrVector2                m_titanMove      = { };
    bool                     m_sticksRead     = false;
    std::array<uint8_t*, 2>  m_sticks         = { };
    std::array<VrVector3, 2> m_stickBase      = { };
    std::array<VrVector3, 2> m_stickLean      = { };
    std::array<VrVector3, 2> m_pilotHand      = { };
    std::array<bool, 2>      m_hasPilotHand   = { };
    bool                     m_loggedSticks   = false;

    uint8_t*                              m_titanPod       = nullptr;
    bool                                  m_titanPodFired  = false;
    std::chrono::steady_clock::time_point m_titanPodStart  = { };
    VrVector3                             m_titanPodMuzzle = { };
    VrVector3                             m_titanPodAim    = { };
    bool                                  m_titanSteering  = false;

  private:

    void showTitanWeapon(uint8_t* weapon);

    std::vector<uint8_t*> m_titanWeaponHidden;

    // The Pip-Boy open on the left console: the wrist's (and the arm) culled each frame, shown again before
    bool                  m_titanPipOnConsole = false;
    std::vector<uint8_t*> m_titanPipHidden;
    bool                  m_loggedTitanPip    = false;

    void hideTitanPipArm(uint8_t* root);

    void showTitanPipArm();

    // The map screen on the left console, in the game world, taken where the cockpit was placed
    bool                  m_hasTitanMapScreen = false;
    VrVector3             m_titanMapCentre    = { };
    VrVector3             m_titanMapNormal    = { };
    VrVector3             m_titanMapRight     = { };
    float                 m_titanMapWidth     = 0.0f;

    // The places found on the Mojave's map, read every few seconds
    struct TitanMarker {
      float       u        = 0.0f;
      float       v        = 0.0f;
      uint32_t    type     = 0;
      bool        travel   = false;
      VrVector3   position = { };
      std::string name;
    };

    std::vector<TitanMarker>              m_titanMarkers;
    std::chrono::steady_clock::time_point m_titanMarkersTime;
    bool                                  m_titanMarkersRead   = false;
    bool                                  m_loggedTitanMarkers = false;

    void readTitanMarkers(uint8_t* world, float west, float north, float east, float south);

    /// 25/10: the Titan's ammunition kept up with nobody in it
    void keepTitanAmmo(uint8_t* titan);
    static float playerWeight(uint8_t* object);
    /// 12/11: the entries of the player's inventory changes (distinct items), -1 if not readable; for the Titan's enter/exit log
    static int playerItems(uint8_t* object);
    static int32_t titanItemCount(uint8_t* titan, uint32_t id, bool& changed);
    static uint8_t* titanItemEntry(uint8_t* titan, uint32_t id);
    static void keepTitanGun(uint8_t* titan);
    static void freeTitan(uint8_t* titan);
    uint32_t m_ammoLogs = 0;

    // Titanfall's missile on BT's missiles: the model, and the ones whose 3D was not there yet when fired
    struct TitanMissile {
      uint8_t*  projectile = nullptr;
      uintptr_t vtable     = 0;
      float     age        = 0.0f;
      uint8_t*  root       = nullptr;
      uint8_t*  copy       = nullptr;
    };

    void*                     m_titanMissileModel  = nullptr;
    bool                      m_titanMissileFailed = false;
    std::vector<TitanMissile> m_missilesPending;
    uint32_t                  m_missileLogs        = 0;

    void noteTitanMissile(uint8_t* projectile);

    bool dressTitanMissile(TitanMissile& missile);

    void cullMissileModel(uint8_t* root, uint8_t* copy);

    bool loadTitanMissileModel();

    // The salvo seen from the cockpit: copies of Titanfall's missile under it
    std::vector<uint8_t*> m_salvo;
    bool                  m_salvoMade = false;
    VrVector3             m_salvoFrom = { };

    // Titanfall's clips of the rocket pod, and its pieces
    TitanClip             m_podDraw;
    TitanClip             m_podAttack;
    std::vector<uint8_t*> m_podNodes;
    bool                  m_podClipsRead   = false;
    bool                  m_podClipsLoaded = false;

    void placeTitanSalvo(float t, void* updateData);

  public:

    /**
     * \brief 25/10: whether TitanFallout's missile key is held now: from the pod's box being out (Titanfall's draw
     *    played) for a moment, so that the script's missile leaves its muzzle
     */
    bool titanMissileKey() const;

    /**
     * \brief 25/10: out of the Titan, the player sprints (helped along the way he moves)
     */

    void setPlayerSprint(bool sprint) {
      m_playerSprint = sprint;
    }

    void updatePlayerSprint();

  private:

    bool      m_playerSprint     = false;
    bool      m_leftTitan        = false;
    bool      m_loggedCarrySetting = false;

    /// 25/10: where the XO-16's shots go (the reticle over it), the enemy aimed at; the gun's sounds made quieter
    void updateTitanGunAim(const VrVector3& from, const VrVector3& way);
    void quietTitanGun(bool quiet, bool silent);
    VrVector3 m_gunAimPoint       = { };
    bool      m_hasGunAim         = false;
    uintptr_t m_gunTarget         = 0;
    float     m_reticleDistance   = 0.0f;
    VrVector3 m_gunWay            = { };
    bool      m_hasGunWay         = false;
    VrVector3 m_gunShown          = { };
    bool      m_hasGunShown       = false;
    uint32_t  m_gunAimLogs        = 0;
    uint32_t  m_gunQuietLevel     = 0;  // 0 the game's sound, 1 quieter, 2 silent (the XO-16's own)
    uint8_t*  m_gunSounds[2]      = { };
    uint16_t  m_gunSoundAtt[2]    = { };
    uint32_t  m_gunSoundLogs      = 0;
    std::chrono::steady_clock::time_point m_leftTitanAt = { };
    bool      m_hasSprintLast    = false;
    VrVector3 m_sprintLast       = { };
    std::chrono::steady_clock::time_point m_sprintTime = { };
    float     m_sprintLogWait    = 0.0f;
    uint32_t  m_sprintLogs       = 0;

  public:

  private:


    void updateTitanMissiles(float dt);

    VrGameRotation        m_titanGunRotation = { };
    VrVector3             m_titanHeadPush    = { };
    VrVector3             m_drawShift        = { };
    // 01/12 (MODWVR 1.2 twin row, the binoculars): the sight line his row gives (world, unit)
    VrVector3             m_twinForward      = { };
    VrVector3             m_twinUp           = { };
    // 28/10: the right hand's pose where the model is drawn, as the weapon was last placed in it
    VrGameCameraPose      m_drawnHand        = { };
    bool                  m_hasDrawnHand     = false;
    // 28/10: the weapon node as placed in that hand, at that time (later it is the game's own pose again)
    VrGameTransform       m_drawnWeapon      = { };
    // 10/11: when it was placed (a weapon put away leaves the last one behind)
    std::chrono::steady_clock::time_point m_drawnWeaponWhen = { };
    float                 m_drawnWeaponScale = 1.0f;
    bool                  m_hasDrawnWeapon   = false;
    mutable bool          m_loggedWeaponWorld = false;
    bool                  m_fpHandKept[2]    = { };
    VrVector3             m_fpHandAt[2]      = { };
    VrGameRotation        m_fpHandRot[2]     = { };
    VrVector3             m_fpElbowAt[2]     = { };
    // 10/11 (co-op): the drawn left hand in the drawn Weapon node's axes (kept with the hands)
    bool                  m_leftOnGunKept    = false;
    VrGameRotation        m_leftOnGunTurn;
    VrVector3             m_leftOnGunAt      = { };
    void keepFirstPersonHands(uint8_t* root);

    /// 27/10: the held gun's scope for the eye about to be drawn (vr_scope.h)
    void updateScopeSight(uint8_t* root);
    /// 05/12 (d3d9.vrCollimator): the held gun's painted red dot drawn for the eye about to be drawn at infinity along the shot line, hidden
    /// when that eye is out of the sight's window
    void placeCollimator(uint8_t* root, void* updateData);
    /// 05/12 (d3d9.vrCollimator): a shot while an eye saw the red dot: from the dot's line abreast of the muzzle, along it
    bool collimatorShotLine(const VrVector3& muzzle, const VrVector3& wayNow, VrVector3& start, VrVector3& way);
    const uint8_t* m_scopeLogged = nullptr;
    /// 27/10: the eyepiece read from the gun's mesh, in the gun node's frame, for this gun model and scope part
    struct ScopeShape {
      bool        found  = false;
      VrVector3   eyepiece = { };
      float       radius = 0.0f;
      const char* how    = nullptr;
    };
    ScopeShape     m_scopeShape;
    uint8_t*       m_scopeShapeNode = nullptr;
    uint8_t*       m_scopeShapePart = nullptr;
    const uint8_t* m_scopeShapeForm = nullptr;
    ScopeShape findScopeShape(uint8_t* weapon, uint8_t* part);

    /// 26/10: the first-person arms bent from the game's shoulders to the hands the layer placed
    void reachArms(uint8_t* root, void* updateData);
    bool m_loggedArmIk = false;
    uint32_t m_armIkLogs = 0;
    /// 27/10: each hand's roll about its forearm from the elbow's hinge (radians, kept going the same way round), and
    /// whether the arms' skin follows the forearms' twist bones
    float m_armRoll[2] = { };
    /// 27/10: when each forearm's roll was last turned (it is taken as it is after a pause)
    std::chrono::steady_clock::time_point m_armRollAt[2];
    bool m_armRollSeen[2] = { };
    /// 27/10: each elbow's last way (square to the reach line), it never whips round
    VrVector3 m_armPole[2];
    std::chrono::steady_clock::time_point m_armPoleAt[2];
    bool m_armPoleSeen[2] = { };
    uint32_t m_armRollLogs = 0;
    /// 26/10: the Titan Drop Marker kept charged, checked every second
    void chargeTitanMarker(uint8_t* object);
    float m_markerWait = 0.0f;
    /// 27/10: the hand steadied while sighting through a scope
    VrGameCameraPose m_stableHand;
    bool m_hasStableHand = false;
    uint32_t m_markerCharges = 0;
    bool     m_markerQueued = false;   // 17/11: a round add waiting for the game's main loop
    int m_markerCalls = -1;
    uint8_t* m_armTwistBone = nullptr;
    bool m_armTwistSkinned = false;
    bool                  m_hasDrawShift     = false;
    bool                  m_loggedTitanHead  = false;

  public:

    /**
     * \brief The head's place in the game for this frame, or \c nullptr if it is not tracked
     */
    void setHead(const VrVector3* head);

    /**
     * \brief 26/10: a first-person hand's bone in the world (its drawn place plus the model's draw shift), for the
     *    body's arms
     * \param [in] hand 0 left, 1 right
     */
    bool firstPersonHand(uint32_t hand, VrVector3& position, VrGameRotation& rotation) const;

    /**
     * \brief 26/10: a first-person forearm's start (its elbow) in the world, as firstPersonHand
     */
    bool firstPersonElbow(uint32_t hand, VrVector3& position) const;

    /// 10/11 (user: "the Titan online as the aircraft"): the Titan piloted now (its actor), 0 when none
    uintptr_t titanPiloted() const { return m_titanJumping ? m_titanJumper : m_titanBody; }

    /// 13/11: the 3D roots of TitanFallout's robots near the player (piloted, following or standing), up to max; how many there are
    uint32_t titanShadowRoots(uint8_t** roots, uint32_t max);

    /**
     * \brief 26/10: where the layer puts a hand's bone about its controller, in the world (its FreeHandPose,
     *    mirrored for the right hand), for the body's own hands
     * \param [in] hand 0 left, 1 right
     */
    bool bodyHandTarget(uint32_t hand, VrGameTransform& target) const;

    /// 10/11 (co-op): the muzzle of the weapon in the hand and the way it points (the game's world), for the other players
    bool shareAim(VrVector3& muzzle, VrVector3& way) const;

    /// 10/11 (co-op): the gun drawn in the hand, in the right wrist's axes (bodyHandTarget's); held with both hands
    bool shareWeapon(VrGameRotation& turn, VrVector3& at, bool& twoHanded) const;

    /// 17/11 (user: "see my friend perfectly"): the weapon held in the LEFT hand (MODWVR's hand change / drawn by the left hand): its model's place in the
    /// world and the game's path of its model, to be drawn on his left hand; false when it is not in the left hand
    bool shareLeftWeapon(VrGameRotation& rot, VrVector3& at, std::string& path) const;

    /// 07/12 c (Visible Holsters' selfie view): the weapon in the hand as drawn for you (its "Weapon" node, the game's world), its world scale and the
    /// hand holding it (0 left: MODWVR's hand change; 1 right: as the right controller holds it now, along both hands when held with both); quiet
    bool selfieWeapon(VrGameTransform& world, float& scale, uint32_t& hand) const;

    /// 17/11 (user: "see my friend perfectly"): the magazine in the hand during a hand reload: its place in the world, the weapon's model path and the hash
    /// (16 bits) of the name of the magazine's part in it, and the hand it is in (0 left, 1 right); false when none is in a hand
    bool shareMagazine(VrGameRotation& rot, VrVector3& at, std::string& path, uint16_t& part, uint32_t& hand) const;

    /// 17/11 (user: the Stimpak at the neck seen by the other player): the syringe in the hand that holds it for the neck's stab (the game's Stempax model's "Stimpak"
    /// node, its place as drawn including the push of the stab), the model's path and the part's name hash; false when no Stimpak is held for the neck
    bool shareStimpak(VrGameRotation& rot, VrVector3& at, std::string& path, uint16_t& part, uint32_t& hand) const;

    /// 10/11 (co-op, user: "he does not hold it with both hands right"): the left hand on the gun held with both hands,
    /// in the Weapon node's axes, as drawn (both read together)
    bool shareLeftOnGun(VrGameRotation& turn, VrVector3& at) const;

    /**
     * \brief Piloting, where the cockpit's eyes are in the game and which way it faces (level)
     */
    bool titanCockpitFrame(VrVector3& eye, VrVector3& forward) const;

    /**
     * \brief 25/10: piloting, the map screen on the left console (by the arrow), in the game world
     *
     * \param [out] centre Its middle
     * \param [out] normal Unit direction it faces, towards the pilot
     * \param [out] right Unit direction of its width, left to right as the pilot sees it
     * \param [out] width Its width, in game units
     */
    bool titanMapScreen(VrVector3& centre, VrVector3& normal, VrVector3& right, float& width) const;

    /**
     * \brief Piloting, where the pilot is on the worldspace's map (the Pip-Boy's), and which way the cockpit faces
     */
    bool titanMapView(VrTitanMapView& view);

    /// 08/11: the same from any place (the Vertibird's panel), the way it faces level
    bool mapViewFrom(VrTitanMapView& view, const VrVector3& eye, const VrVector3& forward);

    /// 08/11: those fighting the player and his companions within this many metres, for the Vertibird's panel
    void radarAround(const VrVector3& centre, const VrVector3& forward, float metres, std::vector<VrCabinContact>& contacts);

    /**
     * \brief 25/10: the Pip-Boy is open on the left console: the one on the wrist is hidden
     */
    void setTitanPipBoyOnConsole(bool onConsole) {
      m_titanPipOnConsole = onConsole;
    }

    /**
     * \brief A game is loaded (or the main menu shown): the actors and their 3D are made anew, so everything kept
     * of the last world's (TitanFallout's robots and BT drawn on them, the Titan's hidden parts, the targets) is
     * let go without being touched
     */
    void forgetTitanWorld();

    /**
     * \brief While BT plays Titanfall's embark: where its right hand is (the world) and how far along it is (s)
     */
    /**
     * \brief 27/10: V.A.T.S. playing its shots while piloting, seen from outside: from the eyes (in BT's chest) and
     * the game's aim, its target (the world): the living actor nearest the aim (its middle), else what the aim meets,
     * else 40 m out. BT is drawn whole and aims at it while setTitanCinema is on.
     */
    bool titanCinemaTarget(const VrVector3& eyes, const VrVector3& aim, VrVector3& target);

    /// 27/10: a camera kept out of the walls and the ground: brought in from the point it looks at
    VrVector3 titanCinemaClear(const VrVector3& look, const VrVector3& camera);

    /// 27/10: the first of the pilot's shots since the last call while V.A.T.S. is seen from outside: from BT's muzzle
    /// to where it stops
    bool takeCinemaShot(VrVector3& from, VrVector3& to) {
      if (!m_cinemaShotNew)
        return false;

      m_cinemaShotNew = false;
      from = m_cinemaShotFrom;
      to   = m_cinemaShotTo;
      return true;
    }

    /// 13/11 (d3d9.vrTitanThirdPerson): the third-person view: BT drawn whole, the cockpit and the pilot not (never the V.A.T.S. flag)
    void setTitanThirdView(bool on) {
      m_titanThirdView = on;
    }

    /// 13/11 (d3d9.vrTitanThirdSmoothModel): the third-person camera's smoothed target (the model's place across)
    void setTitanThirdAnchor(const VrVector3& at, bool has) {
      m_thirdAnchor    = at;
      m_thirdAnchorHas = has;
    }

    VrVector3 m_thirdAnchor    = { };
    bool      m_thirdAnchorHas = false;

    /// 14/11 (d3d9.vrTitanMenuHold): a menu (a dialogue) open while piloting: BT held where it was, its walk/run clip stopped;
    /// called every frame by the renderer with the game's state
    void titanMenuHold(bool menu);
    /// 14/11: true once after such a menu closed: the renderer lets the move keys go for a few frames (TitanFallout's script
    /// then starts its walk/run anew from the idle)
    bool takeTitanMenuRepress() {
      bool r = m_menuHoldRepress;
      m_menuHoldRepress = false;
      return r;
    }

    uintptr_t m_menuHoldBt      = 0;
    VrVector3 m_menuHoldAt      = { };
    VrVector3 m_menuHoldPlayer  = { };
    float     m_menuHoldMost    = 0.0f;
    uint32_t  m_menuHoldPins    = 0;
    std::chrono::steady_clock::time_point m_menuHoldSince = { };
    bool      m_menuHoldRepress = false;

    bool m_titanThirdView = false;

    void setTitanCinema(bool on) {
      m_titanCinema = on;

      if (!on) {
        m_hasCinemaTarget = false;
        m_cinemaShotNew   = false;
      }
    }

    bool titanEmbarkHand(VrVector3& hand, float& clock) const {
      if (!m_embarkPlaying)
        return false;

      hand  = m_embarkHand;
      clock = m_embarkClock;
      return true;
    }

  private:


    uint8_t*              m_titanGunNode    = nullptr;
    std::vector<void*>    m_titanGunCopies;
    std::vector<uint8_t*> m_titanGunSources;
    bool                  m_loggedTitanGun  = false;

    uintptr_t findTitanBelow(float& metres) const;

    VrVector3 titanReach(const VrVector3& hand, const VrVector3& shift, bool left) const;

    void placeTitanArms(const VrVector3& shift, void* updateData);

    void placeTitanRadar();

    /// Titanfall's HUD on the glass: BT's health, the missile's charge and the clip by the reticle
    void placeTitanHud();
    bool                     m_hudRead      = false;
    std::array<uint8_t*, 20> m_hudHealth    = { };
    std::array<uint8_t*, 20> m_hudLow       = { };
    std::array<uint8_t*, 10> m_hudPodCharge = { };
    std::array<std::array<uint8_t*, 10>, 3> m_hudAmmo = { };
    uint8_t*  m_hudAmmoLabel  = nullptr;
    uint8_t*  m_hudReloadText = nullptr;
    uint8_t*  m_hudDoomed    = nullptr;
    uint8_t*  m_hudPodReady  = nullptr;
    uint8_t*  m_hudPodDim    = nullptr;
    float     m_hudShown     = 1.0f;
    uintptr_t m_hudTitan     = 0;
    bool      m_loggedHud    = false;
    bool      m_titanMissileUsed = false;

    // 25/10 (user: Titanfall's damage, red screens, shaking, the glass cracking; the cockpit shaking with the
    // steps, the landing and the shots): the shake, from the strongest of what started it, fading
    void addTitanShake(float amount) { m_titanShake = std::max(m_titanShake, amount); }
    float     m_titanShake      = 0.0f;
    float     m_titanShakeClock = 0.0f;
    VrVector3 m_shakeAnchor     = { };
    bool      m_hasShakeAnchor  = false;
    float     m_stepDistance    = 0.0f;
    float     m_stepTime        = 0.0f;
    float     m_stepRest        = 0.0f;
    float     m_lookUpTilt      = 0.0f;
    float     m_swaySpeed       = 0.0f;
    float     m_swayAccel       = 0.0f;
    float     m_swayTurn        = 0.0f;
    float     m_swayPhase       = 0.0f;
    VrVector3 m_swayForward     = { 0.0f, 1.0f, 0.0f };
    float     m_hudLastHealth   = -1.0f;
    float     m_damageFlash     = 0.0f;
    bool      m_damageStrong    = false;
    uint8_t*  m_hudDamage       = nullptr;
    uint8_t*  m_hudDamageWeak   = nullptr;
    // 27/10: the hatch's inside closing once the eyes are in (TitanBootTop, TitanBootBot) and its tiles
    uint8_t*  m_bootTop         = nullptr;
    uint8_t*  m_bootBot         = nullptr;
    std::array<uint8_t*, 256> m_bootTiles = { };
    uint32_t  m_bootTileCount   = 0;
    bool      m_loggedBoot      = false;
    std::array<uint8_t*, 3> m_hudCracks = { };
    // 25/10 (user: the animated screens): frames over the console's screens, one shown at a time
    std::array<uint8_t*, 8> m_hudScreens = { };

    // 25/10 (user: Titanfall's sounds): what the sounds follow
    std::vector<uintptr_t> m_radarHostile;
    std::chrono::steady_clock::time_point m_lastEngage   = { };
    std::chrono::steady_clock::time_point m_lastKill     = { };
    std::chrono::steady_clock::time_point m_lastCritical = { };
    bool  m_saidHalfDoom = false;
    bool  m_saidDoom     = false;
    float m_beepTime     = 0.0f;

    /// Titanfall's lock-on for the missile: the enemy nearest the aim, the brackets closing on it, LOCK
    void placeTitanLock(void* updateData);
    bool      m_lockRead      = false;
    uint8_t*  m_lock          = nullptr;
    uint8_t*  m_lockText      = nullptr;
    uintptr_t m_lockTarget    = 0;
    float     m_lockProgress  = 0.0f;
    bool      m_loggedTitanLock = false;
    // The missile fired while locked goes to this actor (its centre, world)
    uintptr_t m_missileTarget = 0;
    VrVector3 m_missileAt     = { };
    std::chrono::steady_clock::time_point m_titanMissileAt = { };

    bool                     m_radarRead  = false;
    uint8_t*                 m_radar      = nullptr;
    uint8_t*                 m_radarSweep = nullptr;
    std::array<uint8_t*, 16> m_radarDots  = { };
    // 25/10 (user: allies and enemies in different colours): the player's companions, in blue
    std::array<uint8_t*, 8>  m_radarAllies = { };

    TitanArm  m_titanArms[2];
    bool      m_titanArmsRead     = false;
    VrVector3 m_titanTarget[2]    = { };
    VrVector3 m_titanForward[2]   = { };
    VrVector3 m_titanUp[2]        = { };
    bool      m_hasTitanTarget[2] = { };
    uint32_t  m_titanArmLogs      = 0;
    float     m_titanGunRear      = 0.0f;
    float     m_titanGunFront     = 0.0f;
    VrVector3 m_titanPalm         = { };
    bool      m_hasTitanPalm      = false;

  public:

    /// A Titan of TitanFallout's is near and nobody pilots it
    bool titanUnpiloted() const {
      return !m_titanWorld.empty() && !vrTitanModeActive();
    }

    /// A Titan of TitanFallout's is near, piloted or not
    bool titanNear() const {
      return !m_titanWorld.empty();
    }

    /// 11/11: the VR menu's BT orders (follow, stay, dismiss) given and kept, each on our own BT's reference only
    void updateTitanOrders(float dt);

    /// 11/11: a robot is ours for those orders (never the co-op's copy of the host's, nor the other player's); logged
    /// once each time the answer changes
    bool titanOursForOrders(TitanWorld& world);

    /// 12/11: holds a parked BT's AI off (the stay package) or lets it follow again; logged
    void titanParkAi(TitanWorld& world, bool park);

  private:
    bool      m_loggedTitanOutside = false;

    void keepTitanCockpitPlace(void* updateData);
    void hideTitanBody(bool piloting);

    VrGameCameraPose      m_bodyCamera      = { };
    bool                  m_hasBodyCamera   = false;
    uintptr_t             m_titanBody       = 0;
    uint32_t              m_titanBodyLogs   = 0;
    std::vector<uint8_t*> m_titanBodyHidden;
    uint32_t m_cockpitLogs      = 0;

    /**
     * \brief Follows the right hand on a weapon just drawn
     *
     * Once per frame, until the hand settles on the weapon node.
     *
     * \param [in] drawnWeapon Where the game animates the weapon node
     * \param [in] weaponRotation The weapon node's rotation there
     * \returns \c true while the model is hidden, the hand being far
     *    from the weapon node
     */
    bool settleDrawnWeapon(
            uint8_t*              root,
      const uint8_t*              weapon,
      const uint8_t*              form,
      const VrVector3&            drawnWeapon,
      const VrGameRotation&       weaponRotation);

    void hide(uint8_t* object, bool log);

    void show(uint8_t* object);

    void showArms(uint8_t* root);

    bool holdsWeapon(const uint8_t* player) const;

    const uint8_t* weaponForm(const uint8_t* player) const;

    int8_t weaponType(const uint8_t* player) const;

    static bool isMelee(const uint8_t* weapon);

    GripKind weaponGrip(const uint8_t* player) const;

  };

}
