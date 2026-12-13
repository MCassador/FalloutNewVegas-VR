#pragma once

#include <cstdint>
#include "vr_types.h"
#include "vr_game_state.h"
#include "vr_game_space.h"

#include <string>

namespace dxvk {

  /**
   * \brief Native VR Bullet Time (real-time matrix slow-motion replacing vanilla VATS)
   */
  constexpr float VrBulletTimeScale        = 0.35f; // 01/11 (user: the NPCs a little slower): 35 %
  constexpr float VrBulletTimeStartupCost  = 15.0f; // 15 Action Points to enter
  constexpr float VrBulletTimeDrainRate    = 12.0f; // 12 Action Points per second

  /**
   * \brief Whether VR Bullet Time is currently active
   */
  bool vrBulletTimeIsActive();

  /**
   * \brief 06/12 b: our own bullet time's extras on (it is on and was begun in our mode: A marks limbs, their glow and
   *    label, marked shots, the last shot's camera); false in the add-on mode, where A does the game's own action
   */
  bool vrBulletTimeMarksActive();

  /**
   * \brief Gets the current bullet time scaling factor (0.35f when active, 1.0f when normal)
   */
  float vrBulletTimeScale();

  /**
   * \brief Updates bullet time input, AP management and sounds every frame
   * \param [in] input VR input state
   * \param [in] state Game state
   * \param [in] dt Frame delta time in seconds
   */
  void vrBulletTimeUpdate(const VrInputState& input, VrGameStateKind state, float dt);

  /**
   * \brief Forces bullet time off (e.g. when menu opens or player dies)
   */
  void vrBulletTimeReset();

  /// 01/11: the game's main loop's work (the action points spent, there)
  void vrBulletTimeOnMainLoop();

  /// 01/11: right before the game draws the frame (the first-person model shown again in the bullet time)
  void vrBulletTimeBeforeDraw();

  /**
   * \brief 01/11 (user: in the bullet time the limb the gun points at glows as in V.A.T.S.): the body part of a
   *    living NPC nearest the right controller's aim (15 degrees at most) highlighted by the game's own V.A.T.S.
   *    highlight (0x705910's object, SetTarget 0x800AC0, as its script command does at 0x5BB5E7); put out when the
   *    aim leaves him or the bullet time ends
   */
  void vrBulletTimeAimUpdate(const VrGameCameraPose& baseCamera, const VrPose& handInReference, bool hasHand,
    bool markPressed = false);

  /**
   * \brief 01/11 (user: V.A.T.S. in real time, several limbs marked and shot): the next limb marked, where it is now
   *    (its bone), taken off the marks; false when none is marked
   */
  bool vrBulletTimeShotTarget(VrVector3& at);

  /**
   * \brief 01/11 (user: marked, the hands and arms pulled towards the NPC shot, lightly): the right hand's pose turned
   *    a little towards the next limb marked (a third of the way, 12 degrees at most); false when none is marked
   */
  bool vrBulletTimePullHand(VrGameCameraPose& hand);

  /// 02/11: the last marked shot's camera, as the VR menu's option (0 none, 1 the NPC, 2 the bullet, 3 a zoom, 4 by chance)
  void vrBulletTimeSetCamera(uint32_t kind);

  /// 02/11: a shot of the player's sent to a mark, from where to where (the game's world)
  void vrBulletTimeShotFired(const VrVector3& from, const VrVector3& to);

  /**
   * \brief 02/11: while the last marked shot's camera lasts, the eyes' base it puts them on (the game's world, the
   *    head turning about it as ever), given the player's own; false when none
   */
  bool vrBulletTimeCamera(const VrGameCameraPose& own, VrGameCameraPose& pose, bool firing);

  /**
   * \brief 02/11 (user: the marks as V.A.T.S.'s: the limb's name and hit chance): the limb aimed at in the bullet
   *    time, where it is (the game's world), its name and its hit chance as V.A.T.S. reckons it (0 to 100); false
   *    when none is aimed at
   */
  bool vrBulletTimeAimLabel(VrVector3& at, std::string& name, int32_t& percent);

  /**
   * \brief 06/12 (user: the Native Bullet Time add-on's behaviour, native in ours; vr_bullet_time_addon.cpp): the
   *    add-on mode's settings (d3d9.vrBulletTime*; its ini's defaults)
   */
  struct VrBulletTimeAddonConfig {
    uint32_t mode            = 1;      ///< 0 ours (35 %, 15 AP to enter, no drain), 1 as the add-on
    uint32_t button          = 0;      ///< 0 the right stick's click, 1 right B (jump moved to the right stick's click)
    float    speed           = 0.30f;  ///< SlowTimePercent 30
    bool     timeGuard       = true;   ///< TimeGuardEnabled
    uint32_t timeGuardMs     = 50;     ///< TimeGuardIntervalMs
    uint32_t menuGuardMs     = 550;    ///< MenuExitGuardMs
    bool     drain           = true;   ///< DrainAP
    uint32_t costMode        = 1;      ///< APCostMode: 0 fixed, 1 weapon with fallback, 2 weapon only
    float    weaponPercent   = 50.0f;  ///< WeaponAPPercent per interval
    uint32_t intervalMs      = 1000;   ///< APIntervalMs
    float    fallbackCost    = 10.0f;  ///< FallbackAPCost
    bool     shots           = true;   ///< ShotAPEnabled
    float    shotPercent     = 25.0f;  ///< ShotAPPercent per round
    float    shotFallback    = 5.0f;   ///< ShotFallbackAPCost
    uint32_t shotPollMs      = 35;     ///< ShotAmmoPollMs
    uint32_t shotMaxDelta    = 8;      ///< ShotMaxAmmoDelta
    bool     shotNeedsFire   = true;   ///< ours: a drop counted only when one of our projectiles left meanwhile (no magazine taken out)
    bool     perks           = true;   ///< d3d9.vrBulletTimePerks: the 15 perk adaptations
    bool     renamePerks     = true;   ///< the four replaced perks' names changed in memory (in place)
    uint32_t knockdownCooldownMs = 5000; ///< 06/12 c (add-on v1.0.1 KnockdownCooldownMs): per target, Toppling Strike and Cruel Fate, real ms, 0 off
    uint32_t cruelCooldownMs = 3000;   ///< 06/12 c (add-on v1.0.1 CruelFateCooldownMs): global after a successful Cruel Fate effect, real ms, 0 off
    bool     perkTexts       = true;   ///< 06/12 c: d3d9.vrBulletTimePerkTexts: the 15 perks' descriptions with their Bullet Time line (UpdateDescriptions)
  };

  /// 06/12: the add-on mode's settings (vr_system.cpp), its hit hooks installed when the perks are on
  void vrBulletTimeAddonConfigure(const VrBulletTimeAddonConfig& config);

  /// 06/12: the VR menu's "Camera lenta: modo" (0 ours, 1 as the add-on, 06/12 d: 2 Pulso, as the Wrist Boy add-on), saved as BulletTimeMode=
  void vrBulletTimeSetMode(uint32_t mode, const char* source);
  uint32_t vrBulletTimeMode();

  /// 06/12: the VR menu's "Camera lenta: botao" (0 right stick's click, 1 right B), saved as BulletTimeButton=
  void vrBulletTimeSetButton(uint32_t button, const char* source);
  uint32_t vrBulletTimeButton();

  /// 06/12: right B toggles the bullet time; the game's jump then comes from the right stick's click (vr_controller_pad)
  bool vrBulletTimeOnB();

  /// 06/12: the world's speed a bullet time would take by the mode chosen (0.35 ours, the add-on's 0.30)
  float vrBulletTimeModeScale();

  /**
   * \brief 06/12 b: the game world's speed now against real time, for what we time by the real clock but should follow the
   *    game's (the flying tracer's run-on after the bullet is gone): the game's global time multiplier (0x011AC3A0, 0.05 to
   *    1) while the add-on mode's bullet time set it, else 1 (ours slows by our timer's step and is left as it was)
   */
  float vrBulletTimeWorldScale();

  /// 06/12: the menu's exit guard of the add-on mode (ms), 0 in ours
  uint32_t vrBulletTimeMenuGuardMs();

  /// 06/12 (vr_bullet_time_addon.cpp, the game's main loop): the add-on mode's work while it lasts
  void vrBulletTimeAddonOnMainLoop(bool active);

  /// 06/12 d: the add-on mode's file lends the Pulso mode the game's time multiplier (BSTimer::SetGlobalTimeMultiplier 0x00AA4DB0
  /// with "now") and a weapon's own V.A.T.S. AP cost before the perks (0 unknown)
  bool vrBulletTimeSetGameTime(float value);
  float vrBulletTimeWeaponBaseAp(uintptr_t weapon);

  /**
   * \brief 06/12 d: the Wrist Boy add-on's behaviour (vr_bullet_time_wrist.cpp), d3d9.vrBulletTimeWrist*: the VR menu's third
   *    "Camera lenta: modo" (2, "Pulso (Wrist Boy)") and its own row "Camera lenta no pulso"; the defaults are the add-on's ini
   */
  struct VrBulletTimeWristConfig {
    bool  wristRow     = false;   ///< d3d9.vrBulletTimeWrist: wrist slow motion until the VR menu's row is chosen (BulletTimeWrist=)
    float ramp         = 0.20f;   ///< RampSeconds: easing from one speed to another
    float wristScale   = 0.25f;   ///< TimeScale: the world at the wrist
    float wristPlayer  = 0.0f;    ///< PlayerTimeScale: walking at the wrist (0 = with the world)
    float linger       = 0.35f;   ///< LingerSeconds after the hand leaves the wrist
    float absScale     = 0.15f;   ///< AbsoluteTimeScale (time-follows-motion off)
    float absPlayer    = 0.33f;   ///< AbsolutePlayerTimeScale: sandevistan, walking as a share of normal
    float baseSeconds  = 3.0f;    ///< AbsoluteBaseSeconds: a full AP bar lasts base + perAgility x Agility s
    float perAgility   = 0.6f;    ///< AbsoluteSecondsPerAgility
    bool  motionDrain  = true;    ///< DrainByMotion
    float motionFull   = 1.0f;    ///< MotionFullSpeed (m/s): the normal drain
    float motionDead   = 0.05f;   ///< MotionDeadzone (m/s)
    float motionMin    = 0.0f;    ///< MotionMinDrain
    float motionMax    = 2.0f;    ///< MotionMaxDrain
    bool  shotsCost    = true;    ///< ShotsCostAP: each shot its V.A.T.S. AP with the perks
    float shotMult     = 1.0f;    ///< ShotAPMultiplier
    bool  noRegen      = false;   ///< NoAPRegen
    bool  follow       = true;    ///< TimeFollowsMotion
    float still        = 0.002f;  ///< MotionTimeStill
    float moving       = 0.5f;    ///< MotionTimeMoving
    float fullSpeed    = 2.5f;    ///< MotionTimeFullSpeed (m/s)
    float firing       = 0.5f;    ///< MotionTimeFiring: at least this with the right trigger held
    float firingLinger = 0.4f;    ///< MotionTimeFiringLinger (s)
    bool  endNoAp      = true;    ///< EndWhenNoActionPoints
    bool  lootFull     = true;    ///< LootAtFullSpeed
    bool  sound        = true;    ///< Sound: the game's VATS enter / exit and Pip-Boy raise / lower, real time
    bool  defence      = true;    ///< Defence: co-op only, hits cut while the hand is at the wrist
    float defenceCut   = 0.5f;    ///< DefenceCut: the share of a hit's damage removed (at most 0.9)
    // 07/12 (the audit against the add-on's source)
    float apPerSecond  = 0.0f;    ///< ActionPointsPerSecond: a fixed drain when BaseSeconds and SecondsPerAgility are both 0 (0 = none)
    bool  testInfiniteAp = false; ///< TestInfiniteAP: absolute bullet mode costs no AP at all (no drain, free shots, no AP checks)
    bool  meleeCost    = false;   ///< MeleeAttacksCostAP: each attack the game starts with a weapon without ammo costs its V.A.T.S. AP
    float soundVolume  = 1.0f;    ///< SoundVolume (0..1), every sound of the mode
    float wristSoundVolume = 1.0f; ///< WristSoundVolume (0..1), on top of SoundVolume, the Pip-Boy raise / lower
    bool  killCacheFix = true;    ///< 08/12 d3d9.vrPulsoKillCacheFix: a kill camera that began under our speed cached it: cleared when we give back
  };

  void vrBulletTimeWristConfigure(const VrBulletTimeWristConfig& config);
  /// The VR menu's "Camera lenta no pulso" (any mode), saved as BulletTimeWrist=
  void vrBulletTimeWristSetRow(bool on, const char* source);
  bool vrBulletTimeWristRow();
  /// 07/12 (spidy0712): the Pulso mode or the wrist row holds the game's speed now (absolute bullet mode on, or its speed engaged);
  /// the hit stop (vr_punch_feel.cpp) stays out meanwhile. The game's main loop only
  bool vrBulletTimeWristEngaged();
  /// The renderer, each frame: the right hand at the left wrist's Pip-Boy screen; a loot panel up or a game menu
  void vrBulletTimeWristHand(bool atScreen, bool looting);
  /// 07/12: the renderer, each frame: the head (the centre eye) in the game's world, where it is drawn from (game units)
  void vrBulletTimeWristHead(bool tracked, const VrVector3& world);
  /// vrBulletTimeUpdate, each frame: the controllers, and the bullet-time button's new press (the Pulso mode's absolute mode)
  void vrBulletTimeWristFrame(const VrInputState& input, VrGameStateKind state, float dt, bool pressed);
  /// vrBulletTimeOnMainLoop: the game's side
  void vrBulletTimeWristOnMainLoop();
  /// The add-on mode's Actor::HitMe hook: the co-op defence (hooks installed when wanted)
  bool vrBulletTimeWristDefenceWanted();
  bool vrBulletTimeWristDefenceOn();
  void vrBulletTimeWristOnPlayerHit(uint8_t* hit);

  /// 06/12: the add-on mode asks the bullet time to stop (AP empty), the reason given; taken by vrBulletTimeUpdate
  bool vrBulletTimeAddonTakeStop(std::string& why);

  /// 06/12: the bullet time began / ended (the render thread), for the add-on mode's logs
  void vrBulletTimeAddonStarted(float ap);
  void vrBulletTimeAddonStopped(const char* why, float ap);

}

