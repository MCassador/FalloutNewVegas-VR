#pragma once

#include <cstdint>
#include <string>

namespace dxvk {

  /**
   * \brief 21/11 (FPS held by the game's thread: the "rest of the eye" 2.0 | 1.8 ms and the game's own part ~5 ms not broken
   *    down; C:\src\fnv-re\fps-cpu-decomp.md): a timeline of checkpoints on the game's thread, diagnostic only.
   *
   * Each checkpoint (a mark) closes the step opened by the one before it: the time from a mark to the next one is added to
   * the first mark's step, so the steps add up to all the time of the game's thread (nothing counted twice, nothing left
   * out). Marks are placed by our own code (vrPerfMark) and, in the game's code, at the call instructions of the main loop
   * (Main::OnIdle 0x0086E650), Main::Swap (0x0086FF70) and Main::DrawWorldStandard (0x00870BD0): the call is redirected to
   * a few bytes that mark and jump on to whatever the call reached (the game's function or another plugin's hook of it).
   * The return address is never touched, the registers and flags are kept, nothing else is done there: no behaviour
   * change. Only calls our code does not hook are used (ours are marked inside our hooks instead). Placed once, after a
   * few hundred frames (every hook of ours and of the plugins is in place by then); d3d9.vrPerfProbes False = none.
   * The steps are kept per eye (left, right) and outside the eyes; logged every 900 frames after "VR: Perf:":
   * "VR: Perf: the eye's steps", "VR: Perf: the main loop's steps" and "VR: Perf: our NVSE script calls".
   */
  enum class VrPerf : uint32_t {
    // Our frame (VrStereoRenderer::renderFrame), outside the eyes
    FrameStart, FrameWait, FrameAfterWait, EyeOurSetup, EyeAfterSwap, BetweenEyes, FrameAfterEyes, FrameEnd,
    // Main::Swap, per eye
    SwapLock, SwapStartThreads, SwapHud3D, SwapInterface, SwapWaitThreads, SwapReturnTexture, SwapGarbage, SwapRendererStep,
    SwapCameraScene, SwapUnlock,
    // Main::DrawWorldStandard, per eye
    DrawWaitParallel, DrawInit, DrawVatsQuery, DrawInitTarget, DrawVats, DrawRestartTarget, DrawFirstPersonDepth,
    DrawRefraction, DrawPlaceCamera, DrawDoDepth, DrawFog, DrawSplatter, DrawEnd,
    // Our pass hooks (vr_render_passes.cpp): the hook's own work before the pass, the pass, our work after it
    WaterHook, WaterPass, WaterAfter, ShadowsHook, ShadowsPass, ShadowsAfter, SceneHook, ScenePass, SceneCull, SceneDrawPre,
    SceneDrawPost, SceneAfterDraw, SceneAfter, SceneHdrScrub, SceneWounds, SceneHookEnd, FirstPersonHook, FirstPersonPass,
    FirstPersonAfter, ImageSpaceHook, ImageSpacePass, ImageSpaceAfter,
    // The interface (vr_stereo_renderer.cpp's interface hooks)
    InterfaceCull, InterfaceCapture, InterfaceLayer, InterfaceAfter,
    // Main::OnIdle, outside the swap
    IdleStart, IdleUpdatePlayer, IdleImageSpace, IdleResets, IdleMessageBox, IdleTimer, IdlePollControls, IdleIoQueue,
    IdleScaleLod, IdleTextures, IdleFaders, IdleParallelBegin, IdleCalendar, IdleListsLock, IdleActorScripts, IdleProcessLists,
    IdleUnlock, IdleGarbage, IdleTrees, IdleGridCell, IdleDecals, IdleCameraFov, IdleMultiBoundReset, IdleVisibility,
    IdleAiStart, IdleAiTasksStart, IdleAnimations, IdlePathing, IdleNavMesh, IdleCombat, IdleParallelEnd, IdleAttachments,
    IdleLights, IdlePostSwap, IdleAiWait, IdleAiTasksWait, IdleNonRenderSafeAi, IdlePostThreads, IdleScriptsClear,
    MainLoopOnIdle,
    // Our NVSE main-loop callback (vr_climb.cpp)
    LoopKnife, LoopMagazines, LoopSnacks, LoopCreatureRide, LoopPowerArmor, LoopWeaponDiag, LoopDecals, LoopBulletTime,
    LoopWeaponDrop, LoopNet, LoopAlso, LoopClimb, LoopEnd,
    // 21/11 (second pass), per eye: the call at 0x0087055E is the renderer's frame end (0x00B6B730): the rendered textures let go
    // (0x00B6B6C0), NiRenderer EndFrame (0x00E69660: D3D9 EndScene, the skin key) and DisplayFrame (0x00E75000: the swap chains'
    // Present); then ReturnRenderedTexture
    RendererReleaseTextures, D3dEndScene, D3dAfterEndScene, D3dPresent, D3dPresentWindow, D3dAfterPresent, SwapEndReturnTexture,
    // Outside the eyes: Main::PostSwapProcess (0x008705D0) and Main::UpdateNonRenderSafeAITasks (0x0086F6A0) call by call
    PsAudio, AudioBs, AudioRadio, AudioMedia, AudioRegion, PsProcessLists, PlChangeLevel, PlAiTasks, PlCombatants, PlUpdate,
    PlAutoAim, PsParticles, PsRunScripts, ScriptsClear, ScriptsTes,
    NrMagic, NrParallelAnim, NrAnim, NrDetection, NrNonRenderSafe, NrPipBoy, NrChildAttaches, NrEndInput, NrProcessQueue,
    NrParticles, NrBeginInput, NrInput, NrCombatMain,
    // 21/11 (third pass), per eye: Present split (the device lock, our onPresent's quit check, the stereo renderer's onPresent),
    // NiRenderer EndFrame's skin key call (0x00E6968B), DisplayFrame's spin lock (0x00E7507F)
    D3dPresentLocked, VrQuitCheck, VrStereoPresent, D3dPresentDecided, EndFrameSkinKey, DisplayFrameListLock,
    // 21/11 (fourth pass), per eye: the offscreen frame end (0x00B6B790) at each of its 32 calls
    OffscreenEnd0, OffscreenEnd1, OffscreenEnd2, OffscreenEnd3, OffscreenEnd4, OffscreenEnd5, OffscreenEnd6, OffscreenEnd7, OffscreenEnd8, OffscreenEnd9, OffscreenEnd10, OffscreenEnd11, OffscreenEnd12, OffscreenEnd13, OffscreenEnd14, OffscreenEnd15, OffscreenEnd16, OffscreenEnd17, OffscreenEnd18, OffscreenEnd19, OffscreenEnd20, OffscreenEnd21, OffscreenEnd22, OffscreenEnd23, OffscreenEnd24, OffscreenEnd25, OffscreenEnd26, OffscreenEnd27, OffscreenEnd28, OffscreenEnd29, OffscreenEnd30, OffscreenEnd31,
    // Outside the eyes: TES::RunScripts (0x00455490) call by call
    RsLock, RsQuestList, RsQuest, RsInteriorCell, RsGridCell, RsPlayer, RsUnlock,
    // 21/11 (fifth pass), per eye: Main::DrawWorld_ImageSpace (0x00875FD0) after its offscreen frame end
    ImgAccumulate, ImgVatsPrepare, ImgEffects, ImgAfterEffects, ImgVatsShutdown, ImgReturnTexture, ImgEnd,
    // InventoryChanges::RunScripts' lock (BSSpinLock 0x011C64E0)
    InvLock,
    // 08/12 (gamecpu0812): the main loop (WinMain) at xNVSE's hook (0x0086B386, its jmp: kMessage_MainGameLoop to the plugins) and
    // after it (0x0086B38D, the call to 0x004DC020)
    NvseLoop, MainLoopRest,
    Count
  };

  /// 21/11: what the game's thread waited for (counted by the step it fell in)
  enum class VrPerfWaitKind : uint32_t { DeviceLock, CsThread, GpuResource, FrameLatency, StagingMemory, Count };

  /// 0, 1: an eye; 2: outside the eyes; 3: another pass (the scope's own view, the healing pass)
  constexpr uint32_t VrPerfContexts = 4;

  /// d3d9.vrPerfProbes
  void vrPerfProbeConfigure(bool enabled);

  /// 08/12 (gamecpu0812, measure only): d3d9.vrGameCpuStats (default True). Built on the marks above (d3d9.vrPerfProbes): each step of
  /// the game's part outside the eyes put in a group (actors' animation, AI lists, AI tasks, combat, pathing, AI threads, scripts, effects,
  /// loading, xNVSE's loop...), summed per frame; the Havok step (TESObjectCELL::UpdateExteriorWorld, its call at 0x004BA9B0) timed on any
  /// thread; the plugins' DLLs by a sample of the game's thread now and then. One line 'VR: Stats game_cpu: win=...' a Stats window
  /// (fnv-re\perf-0512\STATS-FORMATO.md, section gamecpu0812)
  void vrGameCpuConfigure(bool on);

  /// The window's 'VR: Stats game_cpu' line (empty when off); its sums reset. The game's thread, from vr_stats.cpp's emit
  std::string vrGameCpuStatsLine(double windowSeconds);

  /// 05/12 (perf-0512, defined in vr_stereo_renderer.cpp): d3d9.vrBlockProbes (default True): checkpoints in the blocks 'input, camera and
  /// aircraft' and 'body' (lines 'VR: Block costs' every 900 frames, 'VR: Block hitch' over 4 ms)
  void vrSetBlockProbes(bool on);

  /// 05/12 (perf-0512 round 2, defined in vr_stereo_renderer.cpp): d3d9.vrBodyMapWarmup (default True)
  void vrSetBodyMapWarmup(bool on);

  /// 05/12 night (perf-0512, defined in vr_stereo_renderer.cpp): d3d9.vrScreenPassEyeFrustum (default True)
  void vrSetScreenPassEyeFrustum(bool on);

  /// 05/12 night (perf-0512, defined in vr_stereo_renderer.cpp): work moved out of play onto main-menu frames: d3d9.vrWarthogPrecompileMenu,
  /// d3d9.vrAircraftModelPreload, d3d9.vrSelfHitWarmup (all default True)
  void vrSetMenuWarmups(bool warthog, bool aircraft, bool wounds);

  /// 05/12 round 5 (perf-0512, defined in vr_stereo_renderer.cpp): d3d9.vrSlowFrameMargin (ms, default 8; 0 = over 28 ms as before)
  void vrSetSlowFrameMargin(float ms);

  /// 05/12 round 5 (perf-0512, defined in vr_stereo_renderer.cpp): d3d9.vrTitanMenuPreload (default True): the shots' tracers
  /// (titan_cockpit.nif) and BT's world model (with TitanFallout.esp) read on a main-menu frame, not at the first shot / first frame
  void vrSetTitanMenuPreload(bool on);

  /// 05/12 round 5 (perf-0512, defined in vr_self_hit.cpp): d3d9.vrGorePinGrid (default True): the wound's rim pin through a grid
  void vrSetGorePinGrid(bool on);

  /// 05/12 round 6 (perf-0512, defined in vr_stats.cpp): d3d9.vrLowMemoryMb (default 400; 0 = off)
  void vrSetLowMemoryMb(float mb);

  /// 06/12 round 18 (perf-0512, defined in vr_stats.cpp): d3d9.vrMemoryPurge (default False), d3d9.vrMemoryPurgeMb (650)
  void vrSetMemoryPurge(bool on, float mb);

  /// 06/12 round 20 (perf-0512, vr_perf_probe.cpp): a main-loop step's running total (ms) and count, outside the eyes
  void vrPerfStepTotal(VrPerf id, double& ms, uint32_t& hits);

  /// 06/12 round 20 (perf-0512, vr_ride_comfort.cpp): d3d9.vrCellReadAhead (default False)
  void vrSetCellReadAhead(bool on);
  /// 06/12 round 21 (perf-0512): 'VR: Game settings: loading: at=<when> key=value ...' from the game's own Setting objects
  void vrLogLoadingSettings(const char* when);
  /// 06/12 round 22 (perf-0512): piloting our aircraft, the game's visibility pass always from the eyes' base (d3d9.vrAirCullFromEyes)
  void vrSetAirCullFromEyes(bool on);
  bool vrRideAirCullFromEyes();
  /// 06/12 round 22: the player's cell wait timed; skipped piloting over \p metres above the land when \p skip (d3d9.vrAirCellWaitSkip / M)
  void vrSetAirCellWait(bool skip, float metres);
  /// 06/12 round 24: the always-on Pip-Boy's slow Items list rebuilt at most every \p seconds (d3d9.vrPipBoyItemsRebuildS)
  void vrSetPipBoyItemsRebuildS(float seconds);

  /// 05/12 round 7 (perf-0512, defined in vr_audio_device.cpp): d3d9.vrAudioReadAsync (default True)
  void vrAudioReadAsyncConfigure(bool on);

  /// 05/12 night (perf-0512, defined in vr_audio_device.cpp): d3d9.vrAudioWaveCache (default True): our WAVs kept in memory, 48 MB at most
  void vrAudioWaveCacheConfigure(bool on);

  /// 05/12 (perf-0512, defined in vr_pipboy_always_on.cpp): d3d9.vrPipBoyAlwaysOnCopyCheck (default True): the always-on Pip-Boy's memory
  /// tests by ReadProcessMemory instead of VirtualQuery
  void vrPipBoyAlwaysOnCopyCheckConfigure(bool on);

  /// 05/12 (perf-0512): d3d9.vrPerfDeepEvery (default 4): the sampler of the game's thread and the per-script timing only in 1 window of N
  void vrPerfDeepEveryConfigure(int every);

  /// 21/11: d3d9.vrOneFramePresentEvent (test, off by default): the left eye's renderer frame end (0x0087055E) goes straight to the
  /// game's 0x00B6B730, past xNVSE's DisplayFrameHook (kMessage_OnFramePresent to every plugin): the plugins told once a frame
  void vrPerfOnePresentConfigure(bool enabled);

  /// A checkpoint of the timeline (the game's thread only; elsewhere nothing)
  void vrPerfMark(VrPerf id);

  /// The context of the steps opened from now on: 0 or 1 for an eye, 2 outside the eyes, 3 another pass
  void vrPerfContext(uint32_t context);

  /// Our frame's start, on the game's thread: places the game's marks once, when due
  void vrPerfFrameStart();

  /// A stereo frame ended (VrRenderPasses::endFrame)
  void vrPerfFrameEnd();

  /// The window's lines, after "VR: Perf:" (frames: the render profile's)
  void vrPerfLog(uint32_t frames);

  /// One of our NVSE script calls (vr_nvse.cpp), its time in QueryPerformanceCounter ticks
  void vrPerfScriptCall(void* compiled, int64_t ticks);

  /// QueryPerformanceCounter
  int64_t vrPerfNow();

  /// 21/11: a wait of the game's thread (elsewhere nothing), in QueryPerformanceCounter ticks
  void vrPerfWait(VrPerfWaitKind kind, int64_t ticks);

  /// 05/12 (perf-0512 round 2): the session's total of a wait on the game's thread (QPC ticks; only with d3d9.vrPerfProbes)
  int64_t vrPerfWaitTotalTicks(VrPerfWaitKind kind);
  bool vrPerfWaitsMeasured();

  /// A mark at the scope's end
  struct VrPerfAtExit {
    VrPerf id;
    explicit VrPerfAtExit(VrPerf i) : id(i) { }
    ~VrPerfAtExit() { vrPerfMark(id); }
  };

  /// 24/11 (what the right eye's "rest of the eye" is, before any HUD work): parts of an eye outside its timed passes, summed per eye
  /// into d3d9.vrSinglePass's 5 s line (vr_render_passes.cpp); counted only on the game's thread inside an eye, always on (a counter read)
  enum class VrEyePart : uint32_t { InterfaceCull, EyeCapture, HeadHud, HandHud, Menu, GameInterface, Present, Count };

  void vrEyePartTicks(VrEyePart part, int64_t ticks);

  /// 25/11 (the flight's stutters): the steps outside the eyes since the last mark (the game's part between our frames), the biggest
  /// first; empty when d3d9.vrPerfProbes is off
  void vrPerfOutsideMark();
  std::string vrPerfOutsideTop(uint32_t count);

  struct VrEyePartTimer {
    VrEyePart part;
    int64_t   start;
    explicit VrEyePartTimer(VrEyePart p) : part(p), start(vrPerfNow()) { }
    ~VrEyePartTimer() { vrEyePartTicks(part, vrPerfNow() - start); }
  };

}
