#pragma once

#include <cstdint>
#include <string>

#include <d3d9.h>

namespace dxvk {

  /**
   * \brief 05/12 (perf-0512 round 2; user: "add more logs to improve the game: fps, frames, shots, NPCs"): one group of lines every
   *        5 s, 'VR: Stats <family>: win=<s> key=value ...' (fnv-re\perf-0512\STATS-FORMATO.md), and one line per notable event,
   *        'VR: Event <kind>: key=value ...'. Counters bumped in hooks we already have; list walks at most once a window; the
   *        collection's own cost printed ('VR: Stats stats'). d3d9.vrStatsLog (default True).
   */
  enum class VrStat : uint32_t {
    PlayerFired, NpcFired, PlayerHits, PlayerHeadshots, HitsOnPlayer, OtherHits, KillsSeen,
    GoreHits, AudioReads, GlowBorrows, GuardsFired, Count
  };

  enum class VrStatMs : uint32_t { Gore, AudioRead, GlowBorrow, Count };

  void vrStatsConfigure(bool on);

  bool vrStatsOn();

  /// Any thread
  void vrStatsCount(VrStat stat, uint32_t n = 1);

  /// Any thread: a time of one of our subsystems (its sum and its worst in the window)
  void vrStatsMs(VrStatMs stat, double ms);

  /// The game's thread, once a stereo frame (vr_stereo_renderer.cpp, FrameSections::end): our frame's sections (Count, the renderer's
  /// order) and the game's part since our last frame
  void vrStatsFrame(IDirect3DDevice9* device, const double* sections, uint32_t count, double gameMs);

  /// A hit made by the game (vr_decals.cpp's impact hook, after the game's own impact): who hit whom, where, killed
  void vrStatsHit(uintptr_t target, const uint8_t* hitData);

  /// A projectile made (vr_weapon_hand.cpp's createProjectileHook)
  void vrStatsShot(void* shooter);

  /// 05/12 round 5 (perf-0512): every slow frame (vr_stereo_renderer.cpp's FrameSections, not only its 300 lines): its cause's code
  /// (0-14 our sections, 15 the game's part, 16-23 a pass, 24 nothing over its usual by 2 ms, 25 the rest of the eyes), its ms and
  /// whether it got a 'Slow frame' line; 'VR: Stats slow' every 5 s
  void vrStatsSlow(uint32_t cause, double ms, bool logged);

  const char* vrStatsSlowKey(uint32_t cause);

  /// 05/12 round 5: the game's part's spike of this frame (vr_render_passes.cpp, vrGamePartEnd), for 'VR: Event hitch' with block=game
  void vrStatsGameSpike(uint32_t reads, uint32_t readKb, uint32_t faults, int32_t busyPct, bool cellChanged, const std::string& topStep);

  /// 05/12 round 5: a panel frame (renderPanelFrame: a load, the main menu, a menu), what it was
  void vrStatsMenuFrame(const char* what);

  /// 05/12 round 5 (d3d9.vrGpuEyeTimes): a GPU timestamp on the game's queue: 0 before the left eye, 1 after it, 2 after the right
  /// eye, 3 after the frame's submit; read back 4 frames later, never waited for
  void vrStatsGpuMark(IDirect3DDevice9* device, uint32_t point);

  void vrStatsGpuConfigure(bool on);

  /// 06/12 round 19 (perf-0512): the GPU's idle % over the last second (DXVK's idle ticks; -1 not known yet)
  double vrStatsGpuIdleRecent();

  /// 05/12 round 8 (perf-0512): a GPU stage of an eye timed on the game's queue (0 shadows, 1 water, 2 scene, 3 first person, 4 image space,
  /// 5 the eye copy); returns its pair (~0u when not timed), given back to vrStatsGpuStageEnd
  uint32_t vrStatsGpuStageBegin(uint32_t stage);

  void vrStatsGpuStageEnd(uint32_t pair);

  /// 05/12 round 8: the fps estimate for a row of FSR 1's 'Resolucao (% da area)', from this session's or the saved last one's
  /// measurements; ' | sem medida ainda' without data
  std::string vrStatsAreaEstimate(uint32_t percent);

  /// 05/12 round 11 (perf-0512): counters of the areas' families ('VR: Stats body / first / weapons / npc'), bumped where the work is done
  /// (any thread). A counter never bumped this session prints '-'.
  enum class VrStatK : uint32_t {
    FpPlaced, FpNotPlaced, ScreenPassDraws, RecoilKicks, HeliBursts, HeliRounds, Blasts, BlastVictims,
    MeleeSwings, MeleeHits, MeleeMisses, GunBash, Parries, Throws, Reloads, ReloadRefused, HolsterDraws, HolsterStows,
    TouchGrabs, TouchDrags, TouchStaggers, TouchKnockdowns, TouchPulled, TouchSkinFixes, TankShots, JetRounds,
    KillsShot, KillsMelee, KillsBlast, KillsRam, CorpsesCalmed, ArmsStretchedLeft, ArmsStretchedRight, ShoulderReach,
    OverPeriod,   // 06/12 round 17: frames over the runtime's period + 4 ms at half rate (not all missed a slot)
    PaDashUs,     // 06/12: the power armour's dashboard, its CPU in microseconds (vr_power_armor.cpp vrPowerArmorDashFrame)
    MountFpFrames, MountEyesInside,   // 06/12: a mount in our first person: frames, and those with the eyes inside the body (vr_drivables vrDrivablesMountBodyNote)
    // 06/12 (d3d9.vrRealBullets, vr_weapon_hand.cpp): the player's bullets made to fly, those seen to impact, the player's hitscan bullets
    // left hitscan (and why, in 'VR: Real bullets:'), a projectile form NOT put back as it was (must stay 0)
    RealBulletsShots, RealBulletsHits, RealBulletsLeftHitscan, RealBulletsRestoreFail,
    // 09/12 (armas0912, vr_weapon_hand.cpp): MODWVR's gun hold: placements with the barrel hold, kicks from the stats, left-hand takes and frames
    // on the gun, reach-limit pulls, trigger-finger pulls, support-finger fits
    GunBarrelHeld, RecoilModwvrKicks, TwoHandModwvrTakes, TwoHandModwvrFrames, ReachLimitPulls, TriggerFingerPulls, SupportFingersFit,
    Count
  };

  void vrStatsAdd(VrStatK key, double value = 1.0);

  /// A melee miss and its nearest distance in cm (the window's smallest kept)
  void vrStatsMeleeMiss(double nearestCm);

  /// A projectile made with its weapon form (the player's shots counted by weapon form id)
  void vrStatsShotWeapon(void* shooter, void* weapon);

  /// 05/12 round 5: the crash record's context (no allocation: called from the crash handler)
  void vrStatsCrashContext(char* out, size_t size);

  /// 06/12 round 21 (perf-0512): our work inside the game's melee hit, timed per blow on the blow's thread only (vr_melee_swing's
  /// 'VR: Melee cost' line). GameHitImpact is the game's HitImpact (our DecalCheck runs inside it).
  enum class VrHitCost : uint32_t {
    NpcBodyNote, MarksBefore, GameHitImpact, StatsHit, NpcTouchNote, BulletHole, WoundLeaks, SelfGore, DecalCheck, Limb, Knockback, Count
  };

  bool        vrStatsHitCostOn();
  int64_t     vrStatsHitCostNow();
  void        vrStatsHitCostLapTo(VrHitCost part, int64_t& mark);
  void        vrStatsHitCostBegin();
  void        vrStatsHitCostEnd(double* parts);
  /// 06/12 round 22: the visibility pass's base switched (eyes' base <-> the game's camera), 'VR: Stats world' cull_flips
  void        vrStatsCullFlip();
  std::string vrStatsHitCostText(const double* parts, double gameMs);

  /// A hook's laps: to(part) adds the time since the last mark to the part; stop(part) adds and ends; the tail part (if any) added on leaving
  struct VrHitCostLap {
    bool      on;
    VrHitCost tail;
    int64_t   mark = 0;

    explicit VrHitCostLap(VrHitCost t = VrHitCost::Count) : on(vrStatsHitCostOn()), tail(t) { if (on) mark = vrStatsHitCostNow(); }
    ~VrHitCostLap() { if (on && tail != VrHitCost::Count) vrStatsHitCostLapTo(tail, mark); }
    void to(VrHitCost part) { if (on) vrStatsHitCostLapTo(part, mark); }
    void stop(VrHitCost part) { to(part); on = false; }
    VrHitCostLap(const VrHitCostLap&) = delete;
    VrHitCostLap& operator=(const VrHitCostLap&) = delete;
  };

  /// 'VR: Event <kind>: <keys>' (at most 300 lines of a kind)
  void vrStatsEvent(const char* kind, const std::string& keys);

}
