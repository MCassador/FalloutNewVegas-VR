#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"
#include "../../util/sync/sync_scoped.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_perf_probe.h"

namespace dxvk {

  // vr_nvse.cpp: a compiled script's text after its Begin line (first 120 characters)
  std::string vrNvseScriptText(void* compiled);

  namespace {

    constexpr uint32_t StepCount = uint32_t(VrPerf::Count);

    struct StepName {
      VrPerf      id;
      const char* name;
    };

    // What each step covers: from its mark to the next one
    const StepName StepNames[] = {
      { VrPerf::FrameStart,           "our frame's start (state, growth log, Pip-Boy glass, hitch watch, early parts)" },
      { VrPerf::FrameWait,            "waiting for the runtime (waitFrame)" },
      { VrPerf::FrameAfterWait,       "ours before the eyes (input, camera, body, hands, HUD meters, culling pose)" },
      { VrPerf::EyeOurSetup,          "ours at the eye's start (eye pose, sky, slot balls)" },
      { VrPerf::EyeAfterSwap,         "ours after the game's swap (endEye, HUD restore)" },
      { VrPerf::BetweenEyes,          "ours between and after the eyes (to the next eye or the frame's end)" },
      { VrPerf::FrameAfterEyes,       "ours after the eyes (FSR jitter, passes' end, preview, NPC restore, sections)" },
      { VrPerf::FrameEnd,             "after our frame (back in OnIdle, to its next mark)" },
      { VrPerf::SwapLock,             "Swap: lock the renderer" },
      { VrPerf::SwapStartThreads,     "Swap: render threads' start, loading fader, canopy shadow, Main_DrawWorld's start (our Pip-Boy render hook)" },
      { VrPerf::SwapHud3D,            "Swap: Interface::DrawHUDMenu3D" },
      { VrPerf::SwapInterface,        "Swap: Interface::Click's start (the interface render, to our interface hooks)" },
      { VrPerf::SwapWaitThreads,      "Swap: MTRenderingSystem::WaitForThreads" },
      { VrPerf::SwapReturnTexture,    "Swap: ReturnRenderedTexture, screenshot keys" },
      { VrPerf::SwapGarbage,          "Swap: NiObjectGarbage::Update" },
      { VrPerf::SwapRendererStep,     "Swap: the renderer's frame end (0x00B6B730 at 0x0087055E: EndFrame, DisplayFrame)" },
      { VrPerf::SwapCameraScene,      "Swap: BSSceneGraph::SetCameraScene" },
      { VrPerf::SwapUnlock,           "Swap: unlock the renderer, Swap's end" },
      { VrPerf::DrawWaitParallel,     "DrawWorld: WaitForParallelUpdate (the parallel animation update's end)" },
      { VrPerf::DrawInit,             "DrawWorld_Init (camera, sky, sun; our sky anchor)" },
      { VrPerf::DrawVatsQuery,        "DrawWorld: V.A.T.S. occlusion query" },
      { VrPerf::DrawInitTarget,       "DrawWorld: InitRenderTexture" },
      { VrPerf::DrawVats,             "DrawWorld: V.A.T.S." },
      { VrPerf::DrawRestartTarget,    "DrawWorld: RestartRenderTexture (3 calls; scope scissor)" },
      { VrPerf::DrawFirstPersonDepth, "DrawWorld: first person into the depth (depth of field)" },
      { VrPerf::DrawRefraction,       "DrawWorld: refraction" },
      { VrPerf::DrawPlaceCamera,      "DrawWorld: first-person setup (PlaceCamera; our hands and gun)" },
      { VrPerf::DrawDoDepth,          "DrawWorld: DoDepth (depth of field)" },
      { VrPerf::DrawFog,              "DrawWorld: 0x00875FA0 (volumetric fog?), sun position" },
      { VrPerf::DrawSplatter,         "DrawWorld: screen splatter" },
      { VrPerf::DrawEnd,              "DrawWorld_End (and back to Swap)" },
      { VrPerf::WaterHook,            "water: our hook" },
      { VrPerf::WaterPass,            "water: the pass" },
      { VrPerf::WaterAfter,           "water: after it" },
      { VrPerf::ShadowsHook,          "shadow maps: our hook (camera to the head)" },
      { VrPerf::ShadowsPass,          "shadow maps: the pass (and the Pip-Boy's offscreen menu)" },
      { VrPerf::ShadowsAfter,         "shadow maps: after it" },
      { VrPerf::SceneHook,            "scene: our hook (muzzle light, remote Pip-Boys, FSR)" },
      { VrPerf::ScenePass,            "scene: DrawScene's setup (to the culling)" },
      { VrPerf::SceneCull,            "scene: culling (AccumulateScene)" },
      { VrPerf::SceneDrawPre,         "scene: drawing, RenderScenePreResolveDepth (and the V.A.T.S. bits after it)" },
      { VrPerf::SceneDrawPost,        "scene: drawing, RenderScenePostResolveDepth" },
      { VrPerf::SceneAfterDraw,       "scene: DrawScene's end (blood splatter culling)" },
      { VrPerf::SceneAfter,           "scene: after the pass (remote Pip-Boys' end)" },
      { VrPerf::SceneHdrScrub,        "scene: our HDR scrub" },
      { VrPerf::SceneWounds,          "scene: our wounds" },
      { VrPerf::SceneHookEnd,         "scene: our hook's end (to the next mark)" },
      { VrPerf::FirstPersonHook,      "first person: our hook (scope)" },
      { VrPerf::FirstPersonPass,      "first person: the pass" },
      { VrPerf::FirstPersonAfter,     "first person: after it (scope)" },
      { VrPerf::ImageSpaceHook,       "image space: our hook" },
      { VrPerf::ImageSpacePass,       "image space: the pass" },
      { VrPerf::ImageSpaceAfter,      "image space: after it (scope picture)" },
      { VrPerf::InterfaceCull,        "interface: its culling (our HUD isolation)" },
      { VrPerf::InterfaceCapture,     "interface: our eye capture" },
      { VrPerf::InterfaceLayer,       "interface: the HUD or menu drawn (our layer)" },
      { VrPerf::InterfaceAfter,       "interface: after our render hook (to the next mark)" },
      { VrPerf::IdleStart,            "OnIdle: start, menu flags" },
      { VrPerf::IdleUpdatePlayer,     "OnIdle: UpdatePlayer, Steam callbacks" },
      { VrPerf::IdleImageSpace,       "OnIdle: UpdateImageSpace, menu flags" },
      { VrPerf::IdleResets,           "OnIdle: 0x00851D90, Havok batch and foot cast resets" },
      { VrPerf::IdleMessageBox,       "OnIdle: message box, 0x00483710, sleep, fade counter" },
      { VrPerf::IdleTimer,            "OnIdle: UpdateTimer" },
      { VrPerf::IdlePollControls,     "OnIdle: PollControls" },
      { VrPerf::IdleIoQueue,          "OnIdle: IOManager::UpdateQueue (loading), menus" },
      { VrPerf::IdleScaleLod,         "OnIdle: ScaleLOD" },
      { VrPerf::IdleTextures,         "OnIdle: BSTextureManager::Update, menu background (our live Pip-Boy)" },
      { VrPerf::IdleFaders,           "OnIdle: faders, screen splatter" },
      { VrPerf::IdleParallelBegin,    "OnIdle: parallel update begin, cell test, scene graph Advance" },
      { VrPerf::IdleCalendar,         "OnIdle: Calendar::Update, RunAnimations" },
      { VrPerf::IdleListsLock,        "OnIdle: the process lists' lock" },
      { VrPerf::IdleActorScripts,     "OnIdle: ProcessLists::RunActorScripts" },
      { VrPerf::IdleProcessLists,     "OnIdle: radiation, process levels, followers" },
      { VrPerf::IdleUnlock,           "OnIdle: unlock, memory level, texture purge" },
      { VrPerf::IdleGarbage,          "OnIdle: GarbageCollector (update, temporary effects)" },
      { VrPerf::IdleTrees,            "OnIdle: BSTreeManager::Update (trees)" },
      { VrPerf::IdleGridCell,         "OnIdle: UpdateCurrentGridCell, interface idle" },
      { VrPerf::IdleDecals,           "OnIdle: BGSDecalManager::UpdateDecals" },
      { VrPerf::IdleCameraFov,        "OnIdle: camera, FOV, BSShaderManager::SetFOV" },
      { VrPerf::IdleMultiBoundReset,  "OnIdle: TES::ResetAllMultiBoundNodes" },
      { VrPerf::IdleVisibility,       "OnIdle: occlusion planes, multibound visibility (our culling camera)" },
      { VrPerf::IdleAiStart,          "OnIdle: AILinearTaskThreadManager::StartThreads" },
      { VrPerf::IdleAiTasksStart,     "OnIdle: AITaskManager::StartTasksDuringRendering" },
      { VrPerf::IdleAnimations,       "OnIdle: UpdateAnimationsAndEffects" },
      { VrPerf::IdlePathing,          "OnIdle: PathManager::Update" },
      { VrPerf::IdleNavMesh,          "OnIdle: NavMeshRender::Update, obstacles" },
      { VrPerf::IdleCombat,           "OnIdle: CombatManager" },
      { VrPerf::IdleParallelEnd,      "OnIdle: parallel update end, menu background" },
      { VrPerf::IdleAttachments,      "OnIdle: CheckWithinMultiBoundTask::DoAttachments" },
      { VrPerf::IdleLights,           "OnIdle: ShadowSceneNode::ProcessAllQueuedLights, karma (to our frame)" },
      { VrPerf::IdlePostSwap,         "OnIdle: PostSwapProcess" },
      { VrPerf::IdleAiWait,           "OnIdle: AILinearTaskThreadManager::WaitForThreads (the AI threads' end)" },
      { VrPerf::IdleAiTasksWait,      "OnIdle: AITaskManager::WaitForTasksDuringRendering" },
      { VrPerf::IdleNonRenderSafeAi,  "OnIdle: UpdateNonRenderSafeAITasks" },
      { VrPerf::IdlePostThreads,      "OnIdle: PostThreadsProcess, console" },
      { VrPerf::IdleScriptsClear,     "OnIdle's end (script optimisations, memory pool), the main loop to the next OnIdle" },
      { VrPerf::MainLoopOnIdle,       "main loop: the OnIdle call (NVSE's loop hook, if there), OnIdle's first lines" },
      { VrPerf::LoopKnife,            "our NVSE loop: start, stuck knife" },
      { VrPerf::LoopMagazines,        "our NVSE loop: magazines" },
      { VrPerf::LoopSnacks,           "our NVSE loop: Filthy Casual snacks" },
      { VrPerf::LoopCreatureRide,     "our NVSE loop: creature rides" },
      { VrPerf::LoopPowerArmor,       "our NVSE loop: power armour" },
      { VrPerf::LoopWeaponDiag,       "our NVSE loop: weapon hand diagnostics" },
      { VrPerf::LoopDecals,           "our NVSE loop: decals" },
      { VrPerf::LoopBulletTime,       "our NVSE loop: bullet time" },
      { VrPerf::LoopWeaponDrop,       "our NVSE loop: weapon drop" },
      { VrPerf::LoopNet,              "our NVSE loop: co-op" },
      { VrPerf::LoopAlso,             "our NVSE loop: the added loop" },
      { VrPerf::LoopClimb,            "our NVSE loop: climbing" },
      { VrPerf::LoopEnd,              "after our NVSE loop (the other plugins' loops, the main loop)" },
      { VrPerf::RendererReleaseTextures, "renderer frame end: the rendered textures let go (0x00B6B6C0), EndFrame to EndScene" },
      { VrPerf::D3dEndScene,          "D3D9 EndScene" },
      { VrPerf::D3dAfterEndScene,     "after EndScene: skin key, DisplayFrame to its Present" },
      { VrPerf::D3dPresent,           "D3D9 Present: our onPresent (the left eye's dropped)" },
      { VrPerf::D3dPresentWindow,     "D3D9 Present: the window's present (the right eye)" },
      { VrPerf::D3dAfterPresent,      "after Present: DisplayFrame's end, back in Swap" },
      { VrPerf::SwapEndReturnTexture, "Swap: ReturnRenderedTexture after the frame end" },
      { VrPerf::PsAudio,              "PostSwap: UpdateAudio's start" },
      { VrPerf::AudioBs,              "PostSwap: BSAudio::Update" },
      { VrPerf::AudioRadio,           "PostSwap: FalloutRadio::Update" },
      { VrPerf::AudioMedia,           "PostSwap: FalloutAudioMedia::Update" },
      { VrPerf::AudioRegion,          "PostSwap: UpdateRegionSounds" },
      { VrPerf::PsProcessLists,       "PostSwap: UpdateProcessLists' start" },
      { VrPerf::PlChangeLevel,        "PostSwap: ChangeProcessLevelTempList" },
      { VrPerf::PlAiTasks,            "PostSwap: AITaskManager::UpdateTasks" },
      { VrPerf::PlCombatants,         "PostSwap: CombatManager::UpdateCombatants" },
      { VrPerf::PlUpdate,             "PostSwap: ProcessLists::UpdateProcessLists (the actors' AI)" },
      { VrPerf::PlAutoAim,            "PostSwap: UpdateAutoAimActor" },
      { VrPerf::PsParticles,          "PostSwap: queued particle updates" },
      { VrPerf::PsRunScripts,         "PostSwap: RunScripts' start" },
      { VrPerf::ScriptsClear,         "PostSwap: Script::ClearCachedValues" },
      { VrPerf::ScriptsTes,           "PostSwap: TES::RunScripts (quest and object scripts)" },
      { VrPerf::NrMagic,              "NonRenderSafeAI: UpdateMagicTempEffects" },
      { VrPerf::NrParallelAnim,       "NonRenderSafeAI: ParallelUpdateAnimationScenegraph" },
      { VrPerf::NrAnim,               "NonRenderSafeAI: UpdateAnimationScenegraph" },
      { VrPerf::NrDetection,          "NonRenderSafeAI: ReconcileDetectionData" },
      { VrPerf::NrNonRenderSafe,      "NonRenderSafeAI: UpdateNonRenderSafeStuff" },
      { VrPerf::NrPipBoy,             "NonRenderSafeAI: Pip-Boy update" },
      { VrPerf::NrChildAttaches,      "NonRenderSafeAI: PerformQueuedChildAttaches" },
      { VrPerf::NrEndInput,           "NonRenderSafeAI: TaskQueue ThreadEndInput" },
      { VrPerf::NrProcessQueue,       "NonRenderSafeAI: TaskQueue ProcessQueue" },
      { VrPerf::NrParticles,          "NonRenderSafeAI: queued particle updates" },
      { VrPerf::NrBeginInput,         "NonRenderSafeAI: TaskQueue ThreadBeginInput" },
      { VrPerf::NrInput,              "NonRenderSafeAI: ThreadProcessInput" },
      { VrPerf::NrCombatMain,         "NonRenderSafeAI: CombatManager::UpdateMainThread" },
      { VrPerf::D3dPresentLocked,     "D3D9 Present: after the device lock (lost device, back buffers)" },
      { VrPerf::VrQuitCheck,          "D3D9 Present: our quit check (vrNetGameQuitting, a VirtualQuery)" },
      { VrPerf::VrStereoPresent,      "D3D9 Present: the stereo renderer's onPresent" },
      { VrPerf::D3dPresentDecided,    "D3D9 Present: decided (dropped: its return; the right eye: to the window's present)" },
      { VrPerf::EndFrameSkinKey,      "EndFrame: the skin key raise (0x00E8BF80), DisplayFrame to its spin lock" },
      { VrPerf::DisplayFrameListLock, "DisplayFrame: the spin lock 0x011C5F80 and its queue, to the Present" },
      { VrPerf::RsLock,               "RunScripts: the process lists' lock (BSSpinLock 0x011F11A0)" },
      { VrPerf::RsQuestList,          "RunScripts: the quest list" },
      { VrPerf::RsQuest,              "RunScripts: the quests' RunScript (each, to the next)" },
      { VrPerf::RsInteriorCell,       "RunScripts: the interior cell's RunScripts (its references, their inventories)" },
      { VrPerf::RsGridCell,           "RunScripts: the grid cells' RunScripts (their references, their inventories)" },
      { VrPerf::RsPlayer,             "RunScripts: the player's RunScript (and inventory)" },
      { VrPerf::RsUnlock,             "RunScripts: the unlock, its end" },
      { VrPerf::ImgAccumulate,        "ImageSpace: after the offscreen frame end, menu checks, Interface::Accumulate" },
      { VrPerf::ImgVatsPrepare,       "ImageSpace: V.A.T.S. effect prepare, to RenderImageSpaceEffects" },
      { VrPerf::ImgEffects,           "ImageSpace: BSShaderManager::RenderImageSpaceEffects (HDR, bloom, the effects)" },
      { VrPerf::ImgAfterEffects,      "ImageSpace: after RenderImageSpaceEffects" },
      { VrPerf::ImgVatsShutdown,      "ImageSpace: V.A.T.S. effect shutdown" },
      { VrPerf::ImgReturnTexture,     "ImageSpace: ReturnRenderedTexture" },
      { VrPerf::ImgEnd,               "ImageSpace: its end (and back to DrawWorld)" },
      { VrPerf::InvLock,              "InventoryChanges::RunScripts: its lock 0x011C64E0 and its items' scripts" },
      { VrPerf::NvseLoop,             "main loop: xNVSE's hook (0x0086B386: kMessage_MainGameLoop to the plugins before ours)" },
      { VrPerf::MainLoopRest,         "main loop: after xNVSE's hook (0x0086B38D) to the OnIdle call" },
    };

    // The game's calls marked: the call instruction, the function it reaches in the game (0: any), its step. Only calls
    // our code does not hook (checked against the source on 21/11: none of these addresses is used by it)
    struct Site {
      uintptr_t site;
      uintptr_t game;
      VrPerf    id;
    };

    const Site Sites[] = {
      // Main::Swap (0x0086FF70)
      { 0x0086FF94, 0x004A0370, VrPerf::SwapLock },
      { 0x00870063, 0x00BA2F30, VrPerf::SwapStartThreads },
      { 0x00870403, 0x00709B40, VrPerf::SwapHud3D },
      { 0x00870417, 0x007028B0, VrPerf::SwapInterface },
      { 0x00870426, 0x00BA2FA0, VrPerf::SwapWaitThreads },
      { 0x0087044B, 0x00B6DA10, VrPerf::SwapReturnTexture },
      { 0x0087054D, 0x00C458F0, VrPerf::SwapGarbage },
      { 0x0087055E, 0x00B6B730, VrPerf::SwapRendererStep },
      { 0x0087058C, 0x00C51F20, VrPerf::SwapCameraScene },
      { 0x00870594, 0x004A03C0, VrPerf::SwapUnlock },
      // Main::DrawWorldStandard (0x00870BD0); its passes, DrawWorld_Init and PlaceCamera are marked in our hooks
      { 0x00870C16, 0x00872AD0, VrPerf::DrawWaitParallel },
      { 0x00870C31, 0x008749B0, VrPerf::DrawVatsQuery },
      { 0x00870C53, 0x00872F50, VrPerf::DrawInitTarget },
      { 0x00870C63, 0x00874AC0, VrPerf::DrawVats },
      { 0x00870C76, 0x00874B50, VrPerf::DrawRestartTarget },
      { 0x00870ED0, 0x008746D0, VrPerf::DrawFirstPersonDepth },
      { 0x00870EE3, 0x00874B50, VrPerf::DrawRestartTarget },
      { 0x00870F23, 0x00874920, VrPerf::DrawRefraction },
      { 0x00870F46, 0x00874B50, VrPerf::DrawRestartTarget },
      { 0x00870FBD, 0x00875E40, VrPerf::DrawDoDepth },
      { 0x00870FDC, 0x00875FA0, VrPerf::DrawFog },
      { 0x00871114, 0x00876A20, VrPerf::DrawSplatter },
      { 0x00871208, 0x00876850, VrPerf::DrawEnd },
      // Main::OnIdle (0x0086E650); not 0x0086E8FD (our live Pip-Boy's, checked each frame), 0x0086EBF5 / 0x0086EC18
      // (our culling camera's), 0x0086EDE8 (our frame's)
      { 0x0086E6A1, 0x00AF2640, VrPerf::IdleStart },
      { 0x0086E760, 0x0086F940, VrPerf::IdleUpdatePlayer },
      { 0x0086E799, 0x0086FD90, VrPerf::IdleImageSpace },
      { 0x0086E836, 0x00851D90, VrPerf::IdleResets },
      { 0x0086E848, 0x0086F190, VrPerf::IdleMessageBox },
      { 0x0086E884, 0x0086F260, VrPerf::IdleTimer },
      { 0x0086E88C, 0x0086F390, VrPerf::IdlePollControls },
      { 0x0086E897, 0x00C3DBF0, VrPerf::IdleIoQueue },
      { 0x0086E8DB, 0x0086EFE0, VrPerf::IdleScaleLod },
      { 0x0086E8F5, 0x00B6DD00, VrPerf::IdleTextures },
      { 0x0086E90A, 0x007011D0, VrPerf::IdleFaders },
      { 0x0086E938, 0x00A81A20, VrPerf::IdleParallelBegin },
      { 0x0086E9CA, 0x00867A40, VrPerf::IdleCalendar },
      { 0x0086E9F0, 0x0040FBF0, VrPerf::IdleListsLock },
      { 0x0086E9FA, 0x00978550, VrPerf::IdleActorScripts },
      { 0x0086EA3F, 0x009777A0, VrPerf::IdleProcessLists },
      { 0x0086EA8B, 0x009777A0, VrPerf::IdleProcessLists },
      { 0x0086EABB, 0x0040FBA0, VrPerf::IdleUnlock },
      { 0x0086EADF, 0x00868850, VrPerf::IdleGarbage },
      { 0x0086EB14, 0x006652E0, VrPerf::IdleTrees },
      { 0x0086EB1F, 0x0086FBE0, VrPerf::IdleGridCell },
      { 0x0086EB4A, 0x0049FFF0, VrPerf::IdleDecals },
      { 0x0086EB5B, 0x00712E60, VrPerf::IdleCameraFov },
      { 0x0086EBCC, 0x0045BC80, VrPerf::IdleMultiBoundReset },
      { 0x0086EBEB, 0x00450B80, VrPerf::IdleVisibility },
      { 0x0086EC87, 0x008C78C0, VrPerf::IdleAiStart },
      { 0x0086EC93, 0x008CA070, VrPerf::IdleAiTasksStart },
      { 0x0086EC9B, 0x0086FC60, VrPerf::IdleAnimations },
      { 0x0086ECE2, 0x006EBC50, VrPerf::IdlePathing },
      { 0x0086ECE7, 0x00552BA0, VrPerf::IdleNavMesh },
      { 0x0086ED55, 0x00991500, VrPerf::IdleCombat },
      { 0x0086ED66, 0x00A81A80, VrPerf::IdleParallelEnd },
      { 0x0086ED8B, 0x0057AB70, VrPerf::IdleAttachments },
      { 0x0086ED90, 0x00B60040, VrPerf::IdleLights },
      { 0x0086EDF0, 0x008705D0, VrPerf::IdlePostSwap },
      { 0x0086EE4E, 0x008C7990, VrPerf::IdleAiWait },
      { 0x0086EE5A, 0x008CA300, VrPerf::IdleAiTasksWait },
      { 0x0086EE62, 0x0086F6A0, VrPerf::IdleNonRenderSafeAi },
      { 0x0086EE6A, 0x00870610, VrPerf::IdlePostThreads },
      { 0x0086EE8F, 0x005AE270, VrPerf::IdleScriptsClear },
      // The game's main loop (WinMain), its OnIdle call
      { 0x0086B3E3, 0x0086E650, VrPerf::MainLoopOnIdle },
      // 08/12 (gamecpu0812): the main loop's call after xNVSE's hook returns (0x0086B38B: mov ecx, eax; call 0x004DC020); the hook's
      // own jmp at 0x0086B386 is marked by placeNvseLoopMark
      { 0x0086B38D, 0x004DC020, VrPerf::MainLoopRest },
      // 21/11 (second pass): the renderer's frame end (0x00B6B730, called at 0x0087055E), Swap's ReturnRenderedTexture after it
      { 0x00B6B737, 0x00B6B6C0, VrPerf::RendererReleaseTextures },
      { 0x00870574, 0x00B6DA10, VrPerf::SwapEndReturnTexture },
      // Main::PostSwapProcess (0x008705D0) and what it calls
      { 0x008705DA, 0x0086F640, VrPerf::PsAudio },
      { 0x0086F650, 0x00AD7740, VrPerf::AudioBs },
      { 0x0086F657, 0x00832AD0, VrPerf::AudioRadio },
      { 0x0086F65F, 0x0082FB70, VrPerf::AudioMedia },
      { 0x0086F664, 0x0082D7C0, VrPerf::AudioRegion },
      { 0x008705E2, 0x0086F890, VrPerf::PsProcessLists },
      { 0x0086F8AB, 0x0096EB40, VrPerf::PlChangeLevel },
      { 0x0086F8F0, 0x008C94E0, VrPerf::PlAiTasks },
      { 0x0086F8FB, 0x00991DC0, VrPerf::PlCombatants },
      { 0x0086F905, 0x0096D810, VrPerf::PlUpdate },
      { 0x0086F928, 0x00964260, VrPerf::PlAutoAim },
      { 0x008705F6, 0x00552570, VrPerf::PsParticles },
      { 0x008705FE, 0x0086F670, VrPerf::PsRunScripts },
      { 0x0086F68C, 0x005A38E0, VrPerf::ScriptsClear },
      { 0x0086F697, 0x00455490, VrPerf::ScriptsTes },
      // Main::UpdateNonRenderSafeAITasks (0x0086F6A0)
      { 0x0086F719, 0x0096C240, VrPerf::NrMagic },
      { 0x0086F732, 0x0096C970, VrPerf::NrParallelAnim },
      { 0x0086F73E, 0x0096C860, VrPerf::NrAnim },
      { 0x0086F748, 0x0096C710, VrPerf::NrDetection },
      { 0x0086F760, 0x009781D0, VrPerf::NrNonRenderSafe },
      { 0x0086F77F, 0x007FA990, VrPerf::NrPipBoy },
      { 0x0086F793, 0x0054AE30, VrPerf::NrChildAttaches },
      { 0x0086F79F, 0x0087A6D0, VrPerf::NrEndInput },
      { 0x0086F7AB, 0x0087A790, VrPerf::NrProcessQueue },
      { 0x0086F7B0, 0x00552570, VrPerf::NrParticles },
      { 0x0086F7CE, 0x0087A6B0, VrPerf::NrBeginInput },
      { 0x0086F7E0, 0x007034C0, VrPerf::NrInput },
      { 0x0086F823, 0x00991600, VrPerf::NrCombatMain },
      // 21/11 (third pass): NiRenderer EndFrame (0x00E69660) after its EndScene; DisplayFrame (0x00E75000)
      { 0x00E6968B, 0x00E8BF80, VrPerf::EndFrameSkinKey },
      { 0x00E7507F, 0x0040FBF0, VrPerf::DisplayFrameListLock },
      // 21/11 (fourth pass): the offscreen frame end (0x00B6B790: state 2, NiRenderer EndFrame = EndScene and the skin key)
      { 0x004A0B9E, 0x00B6B790, VrPerf::OffscreenEnd0 },
      { 0x004BC0D6, 0x00B6B790, VrPerf::OffscreenEnd1 },
      { 0x004E303B, 0x00B6B790, VrPerf::OffscreenEnd2 },
      { 0x004E8EF2, 0x00B6B790, VrPerf::OffscreenEnd3 },
      { 0x004E8F5A, 0x00B6B790, VrPerf::OffscreenEnd4 },
      { 0x004EB495, 0x00B6B790, VrPerf::OffscreenEnd5 },
      { 0x004EB877, 0x00B6B790, VrPerf::OffscreenEnd6 },
      { 0x004EBE83, 0x00B6B790, VrPerf::OffscreenEnd7 },
      { 0x004ED38A, 0x00B6B790, VrPerf::OffscreenEnd8 },
      { 0x0054EC01, 0x00B6B790, VrPerf::OffscreenEnd9 },
      { 0x0054ECCA, 0x00B6B790, VrPerf::OffscreenEnd10 },
      { 0x007FBDD9, 0x00B6B790, VrPerf::OffscreenEnd11 },
      { 0x007FE44F, 0x00B6B790, VrPerf::OffscreenEnd12 },
      { 0x008013C1, 0x00B6B790, VrPerf::OffscreenEnd13 },
      { 0x0087475D, 0x00B6B790, VrPerf::OffscreenEnd14 },
      { 0x008748B4, 0x00B6B790, VrPerf::OffscreenEnd15 },
      { 0x00874ADE, 0x00B6B790, VrPerf::OffscreenEnd16 },
      { 0x0087589A, 0x00B6B790, VrPerf::OffscreenEnd17 },
      { 0x00876021, 0x00B6B790, VrPerf::OffscreenEnd18 },
      { 0x00876837, 0x00B6B790, VrPerf::OffscreenEnd19 },
      { 0x00B6469A, 0x00B6B790, VrPerf::OffscreenEnd20 },
      { 0x00B64860, 0x00B6B790, VrPerf::OffscreenEnd21 },
      { 0x00B64992, 0x00B6B790, VrPerf::OffscreenEnd22 },
      { 0x00B64A6A, 0x00B6B790, VrPerf::OffscreenEnd23 },
      { 0x00B64BD0, 0x00B6B790, VrPerf::OffscreenEnd24 },
      { 0x00B65229, 0x00B6B790, VrPerf::OffscreenEnd25 },
      { 0x00B65468, 0x00B6B790, VrPerf::OffscreenEnd26 },
      { 0x00B65C8D, 0x00B6B790, VrPerf::OffscreenEnd27 },
      { 0x00B9FA82, 0x00B6B790, VrPerf::OffscreenEnd28 },
      { 0x00BD7B4D, 0x00B6B790, VrPerf::OffscreenEnd29 },
      { 0x00BD805C, 0x00B6B790, VrPerf::OffscreenEnd30 },
      { 0x00C03FB7, 0x00B6B790, VrPerf::OffscreenEnd31 },
      // TES::RunScripts (0x00455490): the process lists' lock (BSSpinLock 0x011F11A0), the quest list, each quest's RunScript,
      // the interior's or each grid cell's TESObjectCELL::RunScripts (0x0054C740), the player's RunScript, the unlock
      { 0x004554C3, 0x0040FBF0, VrPerf::RsLock },
      { 0x004554D5, 0x00455600, VrPerf::RsQuestList },
      { 0x00455513, 0x0060D4D0, VrPerf::RsQuest },
      { 0x00455534, 0x0054C740, VrPerf::RsInteriorCell },
      { 0x004555BC, 0x0054C740, VrPerf::RsGridCell },
      { 0x004555E5, 0x00565870, VrPerf::RsPlayer },
      { 0x004555EF, 0x0040FBA0, VrPerf::RsUnlock },
      // 21/11 (fifth pass): DrawWorld_ImageSpace (0x00875FD0); its RenderImageSpaceEffects call (0x00876136) is our part highlight's
      { 0x0087607C, 0x00702870, VrPerf::ImgAccumulate },
      { 0x008760A9, 0x00801A60, VrPerf::ImgVatsPrepare },
      { 0x00876153, 0x008019D0, VrPerf::ImgVatsShutdown },
      { 0x0087616A, 0x00B6DA10, VrPerf::ImgReturnTexture },
      { 0x008761BA, 0x00712E60, VrPerf::ImgEnd },
      // InventoryChanges::RunScripts (0x004D2480): its lock
      { 0x004D24DB, 0x0040FBF0, VrPerf::InvLock },
    };

    struct Step {
      int64_t  ticks[VrPerfContexts] = { };
      uint32_t hits[VrPerfContexts]  = { };
      // 21/11: the longest single interval, and the thread's CPU cycles in it (how busy it was, not waiting or swapped out)
      int64_t  most[VrPerfContexts]   = { };
      uint64_t cycles[VrPerfContexts] = { };
    };

    uint64_t g_lastCycles = 0;

    // 21/11 (fourth pass): the step after "EndFrame: the skin key raise" by the frame end that led to it (0..31: the offscreen frame
    // end's calls, 32: the renderer's frame end in Swap); integers only (also run in the game's calls)
    struct AfterSkin {
      int64_t  ticks[2] = { }, most[2] = { };
      uint64_t cycles[2] = { };
      uint32_t hits[2] = { };
    };

    AfterSkin g_afterSkin[33];
    uint32_t  g_frameEndBy = 32;

    // The game's spin locks (BSSpinLock: the owner's thread id at +0) found held by another thread when we got to take them
    struct HeldLock {
      uintptr_t lock;
      uint32_t  checks = 0, held = 0;
      uint32_t  tids[4] = { }, tidHits[4] = { };
    };

    HeldLock g_heldLocks[3] = { { 0x011C5F80 }, { 0x011F11A0 }, { 0x011C64E0 } };

    void markExtras(uint32_t id, uint32_t last, uint32_t ctx, int64_t took, uint64_t cycles) {
      if (last == uint32_t(VrPerf::EndFrameSkinKey) && ctx < 2) {
        AfterSkin& a = g_afterSkin[g_frameEndBy];
        a.ticks[ctx] += took;
        a.most[ctx] = std::max(a.most[ctx], took);
        a.cycles[ctx] += cycles;
        a.hits[ctx]++;
      }

      if (id >= uint32_t(VrPerf::OffscreenEnd0) && id <= uint32_t(VrPerf::OffscreenEnd31))
        g_frameEndBy = id - uint32_t(VrPerf::OffscreenEnd0);
      else if (id == uint32_t(VrPerf::RendererReleaseTextures))
        g_frameEndBy = 32;

      HeldLock* h = id == uint32_t(VrPerf::DisplayFrameListLock) ? &g_heldLocks[0]
        : (id == uint32_t(VrPerf::RsLock) || id == uint32_t(VrPerf::IdleListsLock)) ? &g_heldLocks[1]
        : id == uint32_t(VrPerf::InvLock) ? &g_heldLocks[2] : nullptr;

      if (h) {
        uint32_t owner = *reinterpret_cast<const volatile uint32_t*>(h->lock);
        h->checks++;

        if (owner && owner != GetCurrentThreadId()) {
          h->held++;

          for (uint32_t i = 0; i < 4; i++) {
            if (h->tids[i] == owner || !h->tids[i]) {
              h->tids[i] = owner;
              h->tidHits[i]++;
              break;
            }
          }
        }
      }
    }

    bool     g_enabled  = true;
    // 05/12 (perf-0512, d3d9.vrPerfDeepEvery): the sampler and the per-script timing on in 1 window of N (the window's line says which)
    volatile bool g_deep       = true;
    uint32_t      g_deepEvery  = 4;
    uint32_t      g_deepWindow = 0;
    DWORD    g_thread   = 0;
    uint32_t g_context  = 2;
    uint32_t g_last     = StepCount;
    uint32_t g_lastCtx  = 2;
    int64_t  g_lastAt   = 0;
    int64_t  g_windowAt = 0;
    uint32_t g_frames   = 0;
    uint32_t g_starts   = 0;
    bool     g_placed   = false;
    Step     g_steps[StepCount];

    // 08/12 (gamecpu0812, d3d9.vrGameCpuStats): the game's part grouped per frame. Each step outside the eyes (context 2) has a group;
    // markAt adds the step's ticks to its group for this frame (integers only); vrPerfFrameStart folds the frame into the window
    enum GcCat : uint8_t {
      GcNone, GcOurs, GcAnim, GcAiLists, GcAiTasks, GcAiCombat, GcAiPath, GcAiStart, GcAiWait, GcScripts, GcEffects, GcWorldAnim,
      GcPlayer, GcIo, GcScenePrep, GcAudio, GcNvse, GcOursLoop, GcOther, GcCount
    };

    bool    g_gcOn = true;
    uint8_t g_gcCat[StepCount] = { };
    int64_t g_gcFrame[GcCount] = { };
    // The Havok step's call redirected once the AI threads are known stopped (after WaitForThreads, the mark at 0x0086EE62)
    volatile bool g_gcHavokPending = false;
    void gcPlaceHavokNow();
    void placeNvseLoopMark();
    // Our NVSE script calls: a small table by the compiled script (any thread)
    struct ScriptStat {
      void*    compiled = nullptr;
      uint32_t calls    = 0;
      int64_t  ticks    = 0;
    };

    constexpr uint32_t ScriptSlots = 251;
    std::mutex g_scriptLock;
    ScriptStat g_scripts[ScriptSlots];
    uint32_t   g_scriptsLost = 0;

    int64_t frequency() {
      static int64_t f = [] {
        LARGE_INTEGER q = { };
        QueryPerformanceFrequency(&q);
        return int64_t(q.QuadPart > 0 ? q.QuadPart : 1);
      } ();
      return f;
    }

    // Integers only: it also runs in the game's calls, between any two instructions of the game's (the FPU untouched)
    inline void markAt(uint32_t id) {
      if (!g_enabled || id >= StepCount || GetCurrentThreadId() != g_thread)
        return;

      LARGE_INTEGER now;
      QueryPerformanceCounter(&now);
      ULONG64 cycles = 0;
      QueryThreadCycleTime(GetCurrentThread(), &cycles);

      if (g_last < StepCount) {
        Step& last = g_steps[g_last];
        int64_t took = now.QuadPart - g_lastAt;
        last.ticks[g_lastCtx] += took;
        last.most[g_lastCtx] = std::max(last.most[g_lastCtx], took);
        last.cycles[g_lastCtx] += cycles - g_lastCycles;

        if (g_lastCtx == 2)   // 08/12 (gamecpu0812)
          g_gcFrame[g_gcCat[g_last]] += took;
      }

      markExtras(id, g_last, g_lastCtx, now.QuadPart - g_lastAt, cycles - g_lastCycles);

      // 08/12 (gamecpu0812): the AI threads have finished this frame's work here (AILinearTaskThreadManager::WaitForThreads returned)
      if (g_gcHavokPending && id == uint32_t(VrPerf::IdleNonRenderSafeAi)
       && (g_last == uint32_t(VrPerf::IdleAiWait) || g_last == uint32_t(VrPerf::IdleAiTasksWait)))
        gcPlaceHavokNow();

      g_steps[id].hits[g_context]++;
      g_last    = id;
      g_lastAt  = now.QuadPart;
      g_lastCtx = g_context;
      g_lastCycles = cycles;
    }

    // Called by the marks placed in the game's calls (the registers and flags kept by them)
    __attribute__((force_align_arg_pointer)) void __cdecl vrPerfMarkFromGame(uint32_t id) {
      markAt(id);
    }

    std::string moduleName(uintptr_t address) {
      HMODULE module = nullptr;

      if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(address), &module) || !module)
        return "no module";

      char path[MAX_PATH] = { };
      GetModuleFileNameA(module, path, MAX_PATH);
      const char* name = std::strrchr(path, '\\');
      return name ? name + 1 : path;
    }

    // The bytes for one call: pushad, pushfd, push id, call vrPerfMarkFromGame, add esp 4, popfd, popad, jmp target
    constexpr size_t ThunkSize = 32;

    void writeThunk(uint8_t* at, uint32_t id, uintptr_t target) {
      at[0] = 0x60;
      at[1] = 0x9C;
      at[2] = 0x68;
      std::memcpy(at + 3, &id, 4);
      at[7] = 0xE8;
      int32_t call = int32_t(reinterpret_cast<uintptr_t>(&vrPerfMarkFromGame) - (reinterpret_cast<uintptr_t>(at) + 12));
      std::memcpy(at + 8, &call, 4);
      at[12] = 0x83;
      at[13] = 0xC4;
      at[14] = 0x04;
      at[15] = 0x9D;
      at[16] = 0x61;
      at[17] = 0xE9;
      int32_t jump = int32_t(target - (reinterpret_cast<uintptr_t>(at) + 22));
      std::memcpy(at + 18, &jump, 4);

      for (size_t i = 22; i < ThunkSize; i++)
        at[i] = 0xCC;
    }

    // 21/11: d3d9.vrOneFramePresentEvent. xNVSE (nvse_1_4.dll, its DisplayFrameHook) writes its own call at 0x0087055E: it sends
    // kMessage_OnFramePresent to every plugin's NVSE listener, then calls the game's 0x00B6B730 (the rendered textures let go,
    // NiRenderer EndFrame = EndScene and the skin key, DisplayFrame = Present). Main::Swap runs once per eye, so the plugins hear
    // of two presents a frame; with the key the left eye calls 0x00B6B730 itself (the same renderer work, its Present dropped by
    // us as before), the right eye goes through xNVSE as now
    constexpr uintptr_t FrameEndSite = 0x0087055E;
    constexpr uintptr_t FrameEnd     = 0x00B6B730;
    using FrameEndFn = void (__cdecl*)();

    bool      g_onePresent      = false;
    bool      g_onePlaced       = false;
    uint32_t  g_eyeNow          = 2;
    uintptr_t g_frameEndReached = FrameEnd;
    uint32_t  g_frameEndSkipped = 0;

    void __cdecl frameEndHook() {
      if (g_onePresent && g_eyeNow == 0 && GetCurrentThreadId() == g_thread) {
        g_frameEndSkipped++;
        reinterpret_cast<FrameEndFn>(FrameEnd)();
        return;
      }

      reinterpret_cast<FrameEndFn>(g_frameEndReached)();
    }

    void placeOnePresent() {
      g_onePlaced = true;
      uintptr_t target = 0;

      if (!VrGameMemory::callTarget(FrameEndSite, &target) || !target) {
        Logger::warn("VR: Perf: d3d9.vrOneFramePresentEvent: the call at 0x0087055E was not found, left as it is");
        return;
      }

      if (target == FrameEnd) {
        Logger::info("VR: Perf: d3d9.vrOneFramePresentEvent: the call at 0x0087055E reaches the game's 0x00B6B730 itself (no plugin's hook): nothing to skip");
        return;
      }

      g_frameEndReached = target;

      if (!VrGameMemory::redirectCall(FrameEndSite, target, reinterpret_cast<const void*>(&frameEndHook))) {
        Logger::warn("VR: Perf: d3d9.vrOneFramePresentEvent: the call at 0x0087055E could not be redirected, left as it is");
        return;
      }

      Logger::info(str::format("VR: Perf: d3d9.vrOneFramePresentEvent: the left eye's frame end calls the game's 0x00B6B730 directly; the right eye's ",
        "goes on to 0x", std::hex, target, std::dec, " (", moduleName(target), ", xNVSE's DisplayFrameHook: kMessage_OnFramePresent to the plugins) as before"));
    }

    // 21/11 (fifth pass): the game's thread sampled while one step lasts over 0.75 ms (the sleep after the image space's offscreen
    // frame end: what it sleeps in). A thread of ours wakes every ~1 ms; it suspends the game's thread, reads its EIP and the values
    // on its stack that fall in a module (return addresses, a few stale ones), resumes it: no lock, no allocation, no loader call
    // while it is suspended. Counted by step and stack; logged with module+offset
    struct ModuleRange {
      uintptr_t base, end;
      // 08/12 (gamecpu0812): its code (the executable sections, for the return-address test), its kind and its DLL slot
      uintptr_t codeLo = 0, codeHi = 0;
      int32_t   slot = -1;
      uint8_t   kind = 0;
    };

    struct SampleStack {
      uint32_t  step = 0, depth = 0, hits = 0;
      uintptr_t pc[8] = { };
    };

    constexpr uint32_t SampleSlots = 509;
    SampleStack     g_sampleStacks[SampleSlots];
    ModuleRange     g_modules[512];
    uint32_t        g_moduleCount = 0;
    uintptr_t       g_stackTop    = 0;
    HANDLE          g_mainHandle  = nullptr;
    volatile uint32_t g_samplesTaken = 0, g_samplesLost = 0;

    bool inModule(uintptr_t a) {
      uint32_t lo = 0, hi = g_moduleCount;

      while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;

        if (a < g_modules[mid].base)
          hi = mid;
        else if (a >= g_modules[mid].end)
          lo = mid + 1;
        else
          return true;
      }

      return false;
    }

    // 08/12 (gamecpu0812, d3d9.vrGameCpuStats): the plugins' DLLs in the game's part, by a sample now and then. Group 0 = xNVSE's main
    // loop (the steps NvseLoop and LoopEnd: kMessage_MainGameLoop to the plugins, xNVSE's events), sampled at the sampler's pace (~1 ms);
    // group 1 = the rest of the game's part outside the eyes, at most every 6 ms. At most 3 samples a frame in each. The game's thread is
    // suspended only to copy its EIP and up to 8 KB of its stack; the copy is read after it runs again (no lock, no allocation while
    // it is stopped). Group 0: the plugin whose callback runs = the last named module before xNVSE's frame, from the stack's top down;
    // group 1: every named module on the stack once (inclusive: a plugin's hook and the game's work it calls) and the one at EIP (self)
    enum : uint8_t { ModOther, ModExe, ModXnvse, ModNamed };
    constexpr uint32_t DllSlots      = 24;
    constexpr uint32_t DllStackWords = 2048;
    std::string           g_dllNames[DllSlots];
    uint32_t              g_dllCount = 0;
    std::atomic<uint32_t> g_dllLoop[DllSlots + 2];   // + xNVSE itself, + none found
    std::atomic<uint32_t> g_dllHook[DllSlots], g_dllSelf[DllSlots];
    std::atomic<uint32_t> g_dllSamples[2];
    std::atomic<uint32_t> g_dllCostUs { 0 };
    std::atomic<uint32_t> g_dllFrameSamples[2];   // this frame's, by group (3 at most each)
    int64_t               g_dllNextAt[2] = { };
    uintptr_t             g_dllStack[DllStackWords];

    int32_t moduleAt(uintptr_t a) {
      uint32_t lo = 0, hi = g_moduleCount;

      while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;

        if (a < g_modules[mid].base)
          hi = mid;
        else if (a >= g_modules[mid].end)
          lo = mid + 1;
        else
          return int32_t(mid);
      }

      return -1;
    }

    // A stack value that is a return address: in the module's code, after a call (E8 rel32, or FF /2 in its 2, 3, 6 and 7 byte forms)
    bool looksLikeReturn(uintptr_t a, const ModuleRange& m) {
      if (!m.codeLo || a < m.codeLo + 7 || a >= m.codeHi)
        return false;

      const uint8_t* p = reinterpret_cast<const uint8_t*>(a);
      return p[-5] == 0xE8
          || (p[-2] == 0xFF && (p[-1] & 0x38) == 0x10)
          || (p[-3] == 0xFF && (p[-2] & 0x38) == 0x10)
          || (p[-6] == 0xFF && (p[-5] & 0x38) == 0x10)
          || (p[-7] == 0xFF && (p[-6] & 0x38) == 0x10);
    }

    uint32_t dllGroup(uint32_t step, uint32_t ctx) {
      if (ctx != 2 || step >= StepCount)
        return 2;

      uint8_t c = g_gcCat[step];
      return c == GcNvse ? 0 : (c == GcNone || c == GcOurs || c == GcOursLoop) ? 2 : 1;
    }

    void dllAttribute(uint32_t group, uintptr_t eip, uint32_t words) {
      g_dllSamples[group]++;
      bool seen[DllSlots] = { };
      int32_t lastNamed = -1, owner = -1;
      bool xnvse = false;

      for (uint32_t i = 0; i <= words; i++) {
        uintptr_t a = i == 0 ? eip : g_dllStack[i - 1];
        int32_t m = moduleAt(a);

        if (m < 0)
          continue;

        const ModuleRange& r = g_modules[m];

        // Only the plugins, ours and xNVSE are read (never unloaded; a system DLL's range may be gone since the list was made)
        if (r.kind != ModNamed && r.kind != ModXnvse)
          continue;

        if (i > 0 && !looksLikeReturn(a, r))
          continue;

        if (r.kind == ModXnvse) {
          xnvse = true;

          if (owner < 0 && lastNamed >= 0)
            owner = lastNamed;
        }

        if (r.kind != ModNamed || r.slot < 0)
          continue;

        if (owner < 0)
          lastNamed = r.slot;

        if (group == 1) {
          if (!seen[r.slot])
            g_dllHook[r.slot]++;

          if (i == 0)
            g_dllSelf[r.slot]++;
        }

        seen[r.slot] = true;
      }

      if (owner < 0)
        owner = lastNamed;   // xNVSE's frame past the 8 KB copied: the outermost named module seen

      if (group == 0)
        g_dllLoop[owner >= 0 ? uint32_t(owner) : xnvse ? DllSlots : DllSlots + 1]++;
    }

    DWORD WINAPI samplerMain(void*) {
      HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* high resolution */, TIMER_ALL_ACCESS);

      if (!timer)
        timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);

      const int64_t threshold = frequency() * 3 / 4000;

      while (true) {
        LARGE_INTEGER due;
        due.QuadPart = -10000;

        if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
          WaitForSingleObject(timer, 20);
        else
          Sleep(1);

        uint32_t step = *reinterpret_cast<volatile uint32_t*>(&g_last);
        uint32_t ctx  = *reinterpret_cast<volatile uint32_t*>(&g_lastCtx);
        int64_t  at   = *reinterpret_cast<volatile int64_t*>(&g_lastAt);
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);

        bool deepWant = g_deep && step < StepCount && step != uint32_t(VrPerf::FrameWait) && now.QuadPart - at >= threshold;
        // 08/12 (gamecpu0812): a sample for the plugins' DLLs
        uint32_t group = g_gcOn ? dllGroup(step, ctx) : 2;
        bool dllWant = group < 2 && now.QuadPart >= g_dllNextAt[group] && g_dllFrameSamples[group].load() < 3;

        if (!deepWant && !dllWant)
          continue;

        if (SuspendThread(g_mainHandle) == DWORD(-1))
          continue;

        CONTEXT c = { };
        c.ContextFlags = CONTEXT_CONTROL;
        bool held = GetThreadContext(g_mainHandle, &c) && *reinterpret_cast<volatile uint32_t*>(&g_last) == step;
        uint32_t dllWords = 0;
        bool dllTaken = false;

        if (held && dllWant) {
          uintptr_t sp = c.Esp & ~uintptr_t(3);
          uintptr_t top = std::min<uintptr_t>(g_stackTop, sp + DllStackWords * 4);
          dllWords = sp && top > sp ? uint32_t((top - sp) / 4) : 0;

          if (dllWords)
            std::memcpy(g_dllStack, reinterpret_cast<const void*>(sp), dllWords * 4);

          dllTaken = true;
        }

        if (held && deepWant) {
          uintptr_t pc[8] = { c.Eip };
          uint32_t depth = 1;

          for (uintptr_t sp = c.Esp & ~uintptr_t(3); depth < 8 && sp + 4 <= g_stackTop && sp < c.Esp + 4096; sp += 4) {
            uintptr_t v = *reinterpret_cast<const uintptr_t*>(sp);

            if (inModule(v))
              pc[depth++] = v;
          }

          uint32_t key = step;

          for (uint32_t i = 0; i < 6 && i < depth; i++)
            key = key * 31u + uint32_t(pc[i]);

          bool kept = false;

          for (uint32_t i = 0; i < 16 && !kept; i++) {
            SampleStack& s = g_sampleStacks[(key + i) % SampleSlots];
            bool same = s.hits && s.step == step && s.depth == depth;

            for (uint32_t k = 0; same && k < depth && k < 6; k++)
              same = s.pc[k] == pc[k];

            if (same) {
              s.hits++;
              kept = true;
            } else if (!s.hits) {
              s.step = step;
              s.depth = depth;
              std::memcpy(s.pc, pc, sizeof(pc));
              s.hits = 1;
              kept = true;
            }
          }

          g_samplesTaken++;

          if (!kept)
            g_samplesLost++;
        }

        ResumeThread(g_mainHandle);

        if (dllTaken) {
          LARGE_INTEGER back;
          QueryPerformanceCounter(&back);
          g_dllCostUs += uint32_t((back.QuadPart - now.QuadPart) * 1000000 / frequency());
          g_dllFrameSamples[group]++;
          // group 0 at the sampler's pace; group 1 at most every 6 ms
          g_dllNextAt[group] = now.QuadPart + (group == 0 ? 0 : frequency() * 6 / 1000);
          dllAttribute(group, c.Eip, dllWords);
        }
      }

      return 0;
    }

    void startSampler() {
      HMODULE modules[512];
      DWORD bytes = 0;

      if (K32EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &bytes)) {
        for (DWORD i = 0; i < bytes / sizeof(HMODULE) && g_moduleCount < 512; i++) {
          MODULEINFO info = { };

          if (K32GetModuleInformation(GetCurrentProcess(), modules[i], &info, sizeof(info)))
            g_modules[g_moduleCount++] = { reinterpret_cast<uintptr_t>(info.lpBaseOfDll), reinterpret_cast<uintptr_t>(info.lpBaseOfDll) + info.SizeOfImage };
        }

        std::sort(g_modules, g_modules + g_moduleCount, [] (const ModuleRange& a, const ModuleRange& b) { return a.base < b.base; });
      }

      // 08/12 (gamecpu0812): each module's code range (from its PE headers) and kind; the plugins (Data\NVSE\Plugins) and our d3d9.dll
      // named, by their file name (lower case, '.dll' off, other than a-z 0-9 = '_')
      {
        HMODULE ours = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCSTR>(&vrPerfMarkFromGame), &ours);
        uintptr_t exe = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));

        for (uint32_t i = 0; i < g_moduleCount; i++) {
          ModuleRange& m = g_modules[i];
          auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(m.base);

          if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 && uint32_t(dos->e_lfanew) < 4096) {
            auto nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(m.base + dos->e_lfanew);

            if (nt->Signature == IMAGE_NT_SIGNATURE) {
              const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);

              for (uint32_t k = 0; k < nt->FileHeader.NumberOfSections && k < 96; k++) {
                if (!(s[k].Characteristics & IMAGE_SCN_MEM_EXECUTE) || !s[k].Misc.VirtualSize)
                  continue;

                uintptr_t lo = m.base + s[k].VirtualAddress, hi = lo + s[k].Misc.VirtualSize;

                if (hi > m.end)
                  continue;

                m.codeLo = m.codeLo ? std::min(m.codeLo, lo) : lo;
                m.codeHi = std::max(m.codeHi, hi);
              }
            }
          }

          char path[MAX_PATH] = { };
          GetModuleFileNameA(reinterpret_cast<HMODULE>(m.base), path, MAX_PATH);
          std::string lower = path;
          std::transform(lower.begin(), lower.end(), lower.begin(), [] (char ch) { return char(std::tolower(uint8_t(ch))); });
          size_t slash = lower.find_last_of("\\/");
          std::string file = slash == std::string::npos ? lower : lower.substr(slash + 1);

          if (m.base == exe) {
            m.kind = ModExe;
            continue;
          }

          if (file.rfind("nvse_1_", 0) == 0) {
            m.kind = ModXnvse;
            continue;
          }

          if (m.base != reinterpret_cast<uintptr_t>(ours) && lower.find("\\nvse\\plugins\\") == std::string::npos)
            continue;

          std::string key = file.size() > 4 && file.compare(file.size() - 4, 4, ".dll") == 0 ? file.substr(0, file.size() - 4) : file;

          for (char& ch : key) {
            if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')))
              ch = '_';
          }

          int32_t slot = -1;

          for (uint32_t k = 0; k < g_dllCount && slot < 0; k++) {
            if (g_dllNames[k] == key)
              slot = int32_t(k);
          }

          if (slot < 0 && g_dllCount < DllSlots) {
            slot = int32_t(g_dllCount);
            g_dllNames[g_dllCount++] = key;
          }

          m.kind = ModNamed;
          m.slot = slot;
        }
      }

      g_stackTop   = reinterpret_cast<uintptr_t>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase);
      g_mainHandle = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, GetCurrentThreadId());
      HANDLE sampler = g_mainHandle && g_moduleCount ? CreateThread(nullptr, 64 << 10, &samplerMain, nullptr, 0, nullptr) : nullptr;

      if (sampler) {
        SetThreadPriority(sampler, THREAD_PRIORITY_ABOVE_NORMAL);
        CloseHandle(sampler);
      }

      Logger::info(str::format("VR: Perf: the sampler of the game's thread in steps over 0.75 ms: ",
        sampler ? "on" : "NOT started", ", ", g_moduleCount, " modules"));
    }

    std::string codeName(uintptr_t a) {
      for (uint32_t i = 0; i < g_moduleCount; i++) {
        if (a >= g_modules[i].base && a < g_modules[i].end)
          return str::format(moduleName(a), "+0x", std::hex, a - g_modules[i].base, std::dec);
      }

      return str::format("0x", std::hex, a, std::dec);
    }

    // 21/11 (TES::RunScripts 2.7 ms a frame): Script::Run (0x005AC1E0, __thiscall: the owner reference, its locals, the container,
    // partial; ret 0x10) at the quest's call (TESQuest::RunScript, 0x0060D500) and the reference's (TESObjectREFR::RunScript,
    // 0x00565979), chained to what they reached (xNVSE may hook them), timed per script while TES::RunScripts runs (its mark the
    // last one). Script: form id +0x0C, type +0x28 (0 object, 1 quest, 0x100 magic), its quest +0x40 (xNVSE GameScript.h)
    double ms(int64_t ticks, uint32_t frames);
    std::string fixed(double v);

    using ScriptRunFn = uint8_t (__fastcall*)(void* script, void* unused, void* owner, void* locals, void* container, uint32_t partial);
    constexpr uintptr_t ScriptRunFunction = 0x005AC1E0;
    // 21/11 (fifth pass): and InventoryChanges::RunScripts' (0x004D25FF; its owner a shared temporary reference given the item's form)
    constexpr uintptr_t ScriptRunSites[3] = { 0x0060D500, 0x00565979, 0x004D25FF };
    uintptr_t g_scriptRunReached[3] = { ScriptRunFunction, ScriptRunFunction, ScriptRunFunction };

    struct GameScriptStat {
      void*    script = nullptr;
      uint32_t owner  = 0;
      uint32_t site   = 0;
      uint32_t calls  = 0;
      int64_t  ticks  = 0;
      int64_t  most   = 0;
    };

    constexpr uint32_t GameScriptSlots = 1021;
    GameScriptStat g_gameScripts[GameScriptSlots];
    uint32_t g_gameScriptsLost = 0;
    uint64_t g_gameScriptRuns  = 0, g_gameScriptRunsOutside = 0;
    int64_t  g_gameScriptTicks = 0;
    uint32_t g_gameScriptDepth = 0;

    uint32_t formIdOf(const void* form) {
      uintptr_t f = reinterpret_cast<uintptr_t>(form);
      return f && VrGameMemory::readable(f + 0x0C, 4) ? *reinterpret_cast<const uint32_t*>(f + 0x0C) : 0;
    }

    template<uint32_t I>
    uint8_t __fastcall gameScriptRun(void* script, void* unused, void* owner, void* locals, void* container, uint32_t partial) {
      auto original = reinterpret_cast<ScriptRunFn>(g_scriptRunReached[I]);

      // Only on the game's thread, inside TES::RunScripts, not nested
      bool inRunScripts = g_last == uint32_t(VrPerf::ScriptsTes) || (g_last >= uint32_t(VrPerf::RsLock) && g_last <= uint32_t(VrPerf::RsPlayer))
                       || g_last == uint32_t(VrPerf::InvLock);

      // 05/12 (perf-0512): not timed in the windows without the deep parts
      if (!g_deep)
        return original(script, nullptr, owner, locals, container, partial);

      if (!g_enabled || !inRunScripts || g_gameScriptDepth || GetCurrentThreadId() != g_thread) {
        if (g_enabled && GetCurrentThreadId() == g_thread)
          g_gameScriptRunsOutside++;

        return original(script, nullptr, owner, locals, container, partial);
      }

      LARGE_INTEGER start, end;
      QueryPerformanceCounter(&start);
      g_gameScriptDepth++;
      uint8_t result = original(script, nullptr, owner, locals, container, partial);
      g_gameScriptDepth--;
      QueryPerformanceCounter(&end);

      int64_t took = end.QuadPart - start.QuadPart;
      g_gameScriptRuns++;
      g_gameScriptTicks += took;
      uint32_t at = uint32_t((reinterpret_cast<uintptr_t>(script) >> 3) % GameScriptSlots);

      for (uint32_t i = 0; i < GameScriptSlots; i++) {
        GameScriptStat& s = g_gameScripts[(at + i) % GameScriptSlots];

        if (s.script == script || !s.script) {
          if (!s.script) {
            s.script = script;
            s.site   = I;
            // The owner: the reference's base object, or none for a quest's (its quest is read from the script)
            uintptr_t ref = reinterpret_cast<uintptr_t>(owner);
            s.owner = ref && VrGameMemory::readable(ref + 0x20, 4) ? formIdOf(*reinterpret_cast<void* const*>(ref + 0x20)) : 0;
          }

          s.calls++;
          s.ticks += took;
          s.most = std::max(s.most, took);
          return result;
        }
      }

      g_gameScriptsLost++;
      return result;
    }

    void placeScriptTiming() {
      std::string text;

      for (uint32_t i = 0; i < 3; i++) {
        uintptr_t target = 0;
        const void* hook = i == 0 ? reinterpret_cast<const void*>(&gameScriptRun<0>) : i == 1 ? reinterpret_cast<const void*>(&gameScriptRun<1>)
                         : reinterpret_cast<const void*>(&gameScriptRun<2>);

        if (!VrGameMemory::callTarget(ScriptRunSites[i], &target) || !target) {
          text += str::format(" 0x", std::hex, ScriptRunSites[i], std::dec, " not a call;");
          continue;
        }

        g_scriptRunReached[i] = target;

        if (!VrGameMemory::redirectCall(ScriptRunSites[i], target, hook)) {
          text += str::format(" 0x", std::hex, ScriptRunSites[i], std::dec, " not redirected;");
          continue;
        }

        text += str::format(" 0x", std::hex, ScriptRunSites[i], " -> 0x", target, std::dec, target != ScriptRunFunction ? str::format(" (", moduleName(target), ")") : std::string(), ";");
      }

      Logger::info(std::string("VR: Perf: the game's scripts timed per script in TES::RunScripts (Script::Run at the quest's and the reference's calls):") + text);
    }

    // A loaded plugin's file name by its load index (TESDataHandler's ModList: the count +0x218, ModInfo* from +0x21C; ModInfo's
    // name +0x20, index +0x40C; as vr_stereo_renderer.cpp reads it)
    std::string pluginOf(uint32_t formId) {
      uint32_t index = formId >> 24;

      if (index == 0xFF)
        return "made in game";

      if (!VrGameMemory::readable(VrGame::DataHandler, 4))
        return "?";

      uintptr_t data = *reinterpret_cast<const uintptr_t*>(VrGame::DataHandler);

      if (!data || !VrGameMemory::readable(data + 0x218, 4 + 0xFF * 4))
        return "?";

      uint32_t count = std::min<uint32_t>(*reinterpret_cast<const uint32_t*>(data + 0x218), 0xFF);

      for (uint32_t i = 0; i < count; i++) {
        uintptr_t mod = *reinterpret_cast<const uintptr_t*>(data + 0x21C + 4 * i);

        if (!mod || !VrGameMemory::readable(mod, 0x40C + 1))
          continue;

        uint8_t at = *reinterpret_cast<const uint8_t*>(mod + 0x40C);

        if ((at < 0xFF ? at : i) == index) {
          const char* name = reinterpret_cast<const char*>(mod + 0x20);
          return strnlen(name, 0x104) < 0x104 ? std::string(name) : std::string("?");
        }
      }

      return "?";
    }

    void logGameScripts(uint32_t frames) {
      std::vector<GameScriptStat> all;

      for (GameScriptStat& s : g_gameScripts) {
        if (s.script && s.calls)
          all.push_back(s);

        s.calls = 0;
        s.ticks = 0;
        s.most  = 0;
      }

      std::sort(all.begin(), all.end(), [] (const GameScriptStat& a, const GameScriptStat& b) { return a.ticks > b.ticks; });
      std::string parts;

      for (size_t i = 0; i < all.size() && i < 15; i++) {
        const GameScriptStat& s = all[i];
        uintptr_t sc = reinterpret_cast<uintptr_t>(s.script);
        uint32_t type = VrGameMemory::readable(sc + 0x28, 2) ? *reinterpret_cast<const uint16_t*>(sc + 0x28) : 0xFFFF;
        uint32_t id = formIdOf(s.script);
        uint32_t quest = type == 1 && VrGameMemory::readable(sc + 0x40, 4) ? formIdOf(*reinterpret_cast<void* const*>(sc + 0x40)) : 0;
        uint32_t owner = type == 1 ? quest : s.owner;
        parts += str::format(" [", fixed(ms(s.ticks, frames)), " ms, ", double(s.calls) / frames, " a frame, longest ", fixed(ms(s.most, 1)), "] ",
          type == 1 ? "quest" : s.site == 2 ? "inventory item" : type == 0 ? "object" : type == 0x100 ? "magic" : "other", " script ", std::hex, id, std::dec,
          " (", pluginOf(id), ")",
          owner ? str::format(type == 1 ? " of quest " : s.site == 2 ? " of item " : " on ", std::hex, owner, std::dec, " (", pluginOf(owner), ")") : std::string(), ";");
      }

      // 21/11 (fifth pass): the inventory items' scripts alone (the player's and the containers' in the cells), the costliest
      {
        std::string items;
        double itemsMs = 0.0;
        uint32_t listed = 0;

        for (const GameScriptStat& s : all) {
          if (s.site != 2)
            continue;

          itemsMs += ms(s.ticks, frames);

          if (listed++ < 15) {
            uint32_t id = formIdOf(s.script);
            items += str::format(" [", fixed(ms(s.ticks, frames)), " ms, ", double(s.calls) / frames, " a frame] item ", std::hex, s.owner, std::dec, " (",
              pluginOf(s.owner), "), script ", std::hex, id, std::dec, " (", pluginOf(id), ");");
          }
        }

        Logger::info(str::format("VR: Perf: the inventory items' scripts (InventoryChanges::RunScripts, the player's and the containers') over ", frames,
          " frames: ", fixed(itemsMs), " ms a frame, ", listed, " scripts; the costliest (the item's form id, the first item seen with that script):",
          items.empty() ? std::string(" none") : items));
      }

      Logger::info(str::format("VR: Perf: the game's scripts in TES::RunScripts over ", frames, " frames: ", fixed(ms(g_gameScriptTicks, frames)),
        " ms a frame in ", double(g_gameScriptRuns) / frames, " runs a frame (quest and reference scripts; ", all.size(), " scripts; ",
        double(g_gameScriptRunsOutside) / frames, " runs a frame elsewhere not timed", g_gameScriptsLost ? str::format(", ", g_gameScriptsLost, " not kept") : std::string(),
        "); the costliest (form ids in FNVEdit):", parts.empty() ? std::string(" none") : parts));

      g_gameScriptRuns = g_gameScriptRunsOutside = 0;
      g_gameScriptTicks = 0;
      g_gameScriptsLost = 0;
    }

    void place() {
      g_placed = true;

      auto* block = static_cast<uint8_t*>(VirtualAlloc(nullptr, std::size(Sites) * ThunkSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));

      if (!block) {
        Logger::warn("VR: Perf: no memory for the marks in the game's calls; only ours are timed");
        return;
      }

      uint32_t placed = 0;
      std::string chained, missed;

      for (size_t i = 0; i < std::size(Sites); i++) {
        const Site& s = Sites[i];
        uintptr_t target = 0;

        if (!VrGameMemory::callTarget(s.site, &target) || !target) {
          missed += str::format(missed.empty() ? "" : ", ", "0x", std::hex, s.site, std::dec);
          continue;
        }

        uint8_t* thunk = block + i * ThunkSize;
        writeThunk(thunk, uint32_t(s.id), target);
        FlushInstructionCache(GetCurrentProcess(), thunk, ThunkSize);

        if (!VrGameMemory::redirectCall(s.site, target, thunk)) {
          missed += str::format(missed.empty() ? "" : ", ", "0x", std::hex, s.site, std::dec);
          continue;
        }

        placed++;

        if (s.game && target != s.game)
          chained += str::format(chained.empty() ? "" : ", ", "0x", std::hex, s.site, " -> 0x", target, std::dec, " (", moduleName(target), ")");
      }

      Logger::info(str::format("VR: Perf: ", placed, " of ", std::size(Sites), " marks placed in the game's calls (d3d9.vrPerfProbes, diagnostic: ",
        "each call goes on to what it reached); reaching another hook: ", chained.empty() ? "none" : chained,
        "; not a call, left as they are: ", missed.empty() ? "none" : missed));

      // 08/12 (gamecpu0812): xNVSE's main-loop hook marked; the Havok step's call redirected after the next WaitForThreads
      placeNvseLoopMark();
      g_gcHavokPending = g_gcOn;

      // The window starts again with the marks in place
      for (Step& step : g_steps)
        step = Step();

      g_last = StepCount;
    }

    double ms(int64_t ticks, uint32_t frames) {
      return double(ticks) * 1000.0 / double(frequency()) / double(std::max(frames, 1u));
    }

    std::string fixed(double v) {
      return str::format(int64_t(v * 1000.0 + (v >= 0.0 ? 0.5 : -0.5)) / 1000.0);
    }

    const char* nameOf(uint32_t id) {
      static const char* const OffscreenNames[32] = {
        "offscreen frame end (0x00B6B790) called at 0x004A0B9E",
        "offscreen frame end (0x00B6B790) called at 0x004BC0D6",
        "offscreen frame end (0x00B6B790) called at 0x004E303B",
        "offscreen frame end (0x00B6B790) called at 0x004E8EF2",
        "offscreen frame end (0x00B6B790) called at 0x004E8F5A",
        "offscreen frame end (0x00B6B790) called at 0x004EB495",
        "offscreen frame end (0x00B6B790) called at 0x004EB877",
        "offscreen frame end (0x00B6B790) called at 0x004EBE83",
        "offscreen frame end (0x00B6B790) called at 0x004ED38A",
        "offscreen frame end (0x00B6B790) called at 0x0054EC01",
        "offscreen frame end (0x00B6B790) called at 0x0054ECCA",
        "offscreen frame end (0x00B6B790) called at 0x007FBDD9",
        "offscreen frame end (0x00B6B790) called at 0x007FE44F",
        "offscreen frame end (0x00B6B790) called at 0x008013C1",
        "offscreen frame end (0x00B6B790) called at 0x0087475D",
        "offscreen frame end (0x00B6B790) called at 0x008748B4",
        "offscreen frame end (0x00B6B790) called at 0x00874ADE",
        "offscreen frame end (0x00B6B790) called at 0x0087589A",
        "offscreen frame end (0x00B6B790) called at 0x00876021",
        "offscreen frame end (0x00B6B790) called at 0x00876837",
        "offscreen frame end (0x00B6B790) called at 0x00B6469A",
        "offscreen frame end (0x00B6B790) called at 0x00B64860",
        "offscreen frame end (0x00B6B790) called at 0x00B64992",
        "offscreen frame end (0x00B6B790) called at 0x00B64A6A",
        "offscreen frame end (0x00B6B790) called at 0x00B64BD0",
        "offscreen frame end (0x00B6B790) called at 0x00B65229",
        "offscreen frame end (0x00B6B790) called at 0x00B65468",
        "offscreen frame end (0x00B6B790) called at 0x00B65C8D",
        "offscreen frame end (0x00B6B790) called at 0x00B9FA82",
        "offscreen frame end (0x00B6B790) called at 0x00BD7B4D",
        "offscreen frame end (0x00B6B790) called at 0x00BD805C",
        "offscreen frame end (0x00B6B790) called at 0x00C03FB7",
      };

      if (id >= uint32_t(VrPerf::OffscreenEnd0) && id < uint32_t(VrPerf::OffscreenEnd0) + 32)
        return OffscreenNames[id - uint32_t(VrPerf::OffscreenEnd0)];

      for (const StepName& n : StepNames) {
        if (uint32_t(n.id) == id)
          return n.name;
      }

      return "?";
    }

    bool eyeStep(uint32_t id) {
      return (id >= uint32_t(VrPerf::EyeOurSetup) && id <= uint32_t(VrPerf::EyeAfterSwap))
          || (id >= uint32_t(VrPerf::SwapLock) && id <= uint32_t(VrPerf::InterfaceAfter))
          || (id >= uint32_t(VrPerf::RendererReleaseTextures) && id <= uint32_t(VrPerf::SwapEndReturnTexture))
          || (id >= uint32_t(VrPerf::D3dPresentLocked) && id <= uint32_t(VrPerf::OffscreenEnd31))
          || (id >= uint32_t(VrPerf::ImgAccumulate) && id <= uint32_t(VrPerf::ImgEnd));
    }

    // 21/11: a step's extras for the log: its longest interval, hits a frame and how busy the thread was (cycles a ms of the
    // step against the busiest large step's: 100 % = computing all along; far less = waiting, or swapped out)
    double g_cyclesRef = 0.0;

    double cyclesPerMs(const Step& s, uint32_t c) {
      return s.ticks[c] > 0 ? double(s.cycles[c]) / (double(s.ticks[c]) * 1000.0 / double(frequency())) : 0.0;
    }

    std::string extras(const Step& s, uint32_t c, uint32_t frames) {
      double busy = g_cyclesRef > 0.0 ? 100.0 * cyclesPerMs(s, c) / g_cyclesRef : 0.0;
      return str::format("longest ", fixed(ms(s.most[c], 1)), ", ", double(s.hits[c]) / frames, " a frame, busy ", int(busy + 0.5), " %");
    }

    // 21/11: the waits, by kind and by the step open then (the game's thread)
    constexpr uint32_t WaitKinds = uint32_t(VrPerfWaitKind::Count);
    const char* const WaitNames[WaitKinds] = { "the D3D9 device lock (spin)", "the CS thread", "a GPU resource", "the frame latency",
      "DXVK's staging memory (ThrottleAllocation)" };
    struct WaitStat {
      int64_t  ticks = 0;
      uint32_t count = 0;
    };
    WaitStat g_waits[WaitKinds][StepCount + 1];
    int64_t  g_waitTotal[WaitKinds] = { };   // 05/12 (perf-0512 round 2): the session's totals, for 'VR: Stats frame'

    // The device lock's holders while the game's thread spun on it
    struct Holder {
      uint32_t tid   = 0;
      int64_t  ticks = 0;
      uint32_t count = 0;
    };
    std::mutex g_holderLock;
    Holder     g_holders[8];

    void contestedLock(int64_t ticks, uint32_t owner) {
      if (!g_enabled || GetCurrentThreadId() != g_thread)
        return;

      vrPerfWait(VrPerfWaitKind::DeviceLock, ticks);
      std::lock_guard<std::mutex> lock(g_holderLock);

      for (Holder& h : g_holders) {
        if (h.tid == owner || !h.tid) {
          h.tid = owner;
          h.ticks += ticks;
          h.count++;
          return;
        }
      }
    }

    // A thread's name (DXVK names its threads), for the log
    std::string threadName(uint32_t tid) {
      using DescriptionFn = HRESULT (WINAPI*)(HANDLE, PWSTR*);
      static auto describe = reinterpret_cast<DescriptionFn>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetThreadDescription"));
      std::string name;
      HANDLE thread = describe ? OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid) : nullptr;

      if (thread) {
        PWSTR text = nullptr;

        if (SUCCEEDED(describe(thread, &text)) && text) {
          for (const wchar_t* c = text; *c && name.size() < 40; c++)
            name += *c < 128 ? char(*c) : '?';

          LocalFree(text);
        }

        CloseHandle(thread);
      }

      return name.empty() ? std::string("unnamed") : name;
    }

  }


  // ---- 08/12 (gamecpu0812, d3d9.vrGameCpuStats; measure only, nothing of the game's changed): the game's part between our frames by
  // group, the Havok step, the plugins' DLLs; 'VR: Stats game_cpu: win=...' (fnv-re\perf-0512\STATS-FORMATO.md, section gamecpu0812)
  namespace {

    struct GcKey {
      GcCat       cat;
      const char* key;
    };

    const GcKey GcKeys[] = {
      { GcAnim, "anim" }, { GcAiLists, "ai_lists" }, { GcAiTasks, "ai_tasks" }, { GcAiCombat, "ai_combat" }, { GcAiPath, "ai_path" },
      { GcAiStart, "ai_start" }, { GcAiWait, "ai_wait" }, { GcScripts, "scripts" }, { GcEffects, "effects" }, { GcWorldAnim, "world_anim" },
      { GcPlayer, "player" }, { GcIo, "io" }, { GcScenePrep, "scene_prep" }, { GcAudio, "audio" }, { GcNvse, "nvse" }, { GcOther, "other" },
      { GcOursLoop, "ours_loop" }, { GcOurs, "ours" },
    };

    // The game's own groups (ours and our NVSE loop apart)
    bool gcGame(uint32_t c) {
      return c != GcNone && c != GcOurs && c != GcOursLoop && c < GcCount;
    }

    // The actors' work on the game's thread (the AI threads' waits apart)
    bool gcActor(uint32_t c) {
      return c == GcAnim || c == GcAiLists || c == GcAiTasks || c == GcAiCombat || c == GcAiPath;
    }

    // Each step's group. The addresses are the marks' (Sites above); what each call is, from the decomp (C:\src\fnv-decomp):
    // Main::OnIdle 0x0086E650, Main::PostSwapProcess 0x008705D0, Main::UpdateNonRenderSafeAITasks 0x0086F6A0, TES::RunScripts 0x00455490
    void gcBuildCats() {
      for (uint32_t id = 0; id < StepCount; id++)
        g_gcCat[id] = GcOther;

      auto set = [] (std::initializer_list<VrPerf> ids, GcCat cat) {
        for (VrPerf id : ids)
          g_gcCat[uint32_t(id)] = cat;
      };

      // Our frame outside the eyes (the runtime's wait in it)
      set({ VrPerf::FrameStart, VrPerf::FrameWait, VrPerf::FrameAfterWait, VrPerf::EyeOurSetup, VrPerf::EyeAfterSwap, VrPerf::BetweenEyes,
            VrPerf::FrameAfterEyes }, GcOurs);
      // ProcessLists::ParallelUpdateAnimationScenegraph 0x0096C970 (one actor after another on this thread while
      // bTaskletActorSceneGraphUpdates is 0) / ProcessLists::UpdateAnimationScenegraph 0x0096C860 (iNumHWThreads 1)
      set({ VrPerf::NrParallelAnim, VrPerf::NrAnim }, GcAnim);
      // The process lists: OnIdle's lock + 0x009777A0 (radiation, process levels, followers), PostSwap's UpdateProcessLists
      // 0x0086F890 (ChangeProcessLevelTempList 0x0096EB40, ProcessLists::UpdateProcessLists 0x0096D810, UpdateAutoAimActor), and
      // NonRenderSafeAI's dialogue speaker, ReconcileDetectionData 0x0096C710, UpdateNonRenderSafeStuff 0x009781D0
      set({ VrPerf::IdleListsLock, VrPerf::IdleProcessLists, VrPerf::PsProcessLists, VrPerf::PlChangeLevel, VrPerf::PlUpdate,
            VrPerf::PlAutoAim, VrPerf::IdleNonRenderSafeAi, VrPerf::NrDetection, VrPerf::NrNonRenderSafe }, GcAiLists);
      // AITaskManager::UpdateTasks 0x008C94E0: the actors' tasks, run here or by the AI task threads by bUseThreadedAI (0x011DFB68)
      set({ VrPerf::PlAiTasks }, GcAiTasks);
      set({ VrPerf::IdleCombat, VrPerf::PlCombatants, VrPerf::NrCombatMain }, GcAiCombat);
      set({ VrPerf::IdlePathing, VrPerf::IdleNavMesh }, GcAiPath);
      // AILinearTaskThreadManager::StartThreads 0x008C78C0 (actor updates, movement, detection, Havok on the AI threads, during the eyes)
      // and its WaitForThreads 0x008C7990 after the swap (this thread waiting for them)
      set({ VrPerf::IdleAiStart, VrPerf::IdleAiTasksStart }, GcAiStart);
      set({ VrPerf::IdleAiWait, VrPerf::IdleAiTasksWait }, GcAiWait);
      set({ VrPerf::IdleActorScripts, VrPerf::PsRunScripts, VrPerf::ScriptsClear, VrPerf::ScriptsTes, VrPerf::RsLock, VrPerf::RsQuestList,
            VrPerf::RsQuest, VrPerf::RsInteriorCell, VrPerf::RsGridCell, VrPerf::RsPlayer, VrPerf::RsUnlock, VrPerf::InvLock }, GcScripts);
      set({ VrPerf::NrMagic, VrPerf::IdleGarbage, VrPerf::PsParticles, VrPerf::NrParticles, VrPerf::IdleDecals }, GcEffects);
      set({ VrPerf::IdleAnimations, VrPerf::IdleCalendar, VrPerf::IdleParallelBegin, VrPerf::IdleParallelEnd, VrPerf::IdleTrees }, GcWorldAnim);
      set({ VrPerf::IdleUpdatePlayer }, GcPlayer);
      // IOManager::UpdateQueue, UpdateCurrentGridCell, the task queue's finished jobs (models, attaches)
      set({ VrPerf::IdleIoQueue, VrPerf::IdleGridCell, VrPerf::NrProcessQueue, VrPerf::NrChildAttaches, VrPerf::NrEndInput,
            VrPerf::NrBeginInput }, GcIo);
      set({ VrPerf::IdleTextures, VrPerf::IdleScaleLod, VrPerf::IdleMultiBoundReset, VrPerf::IdleVisibility, VrPerf::IdleAttachments,
            VrPerf::IdleLights, VrPerf::IdleCameraFov, VrPerf::IdleFaders, VrPerf::IdleImageSpace }, GcScenePrep);
      set({ VrPerf::PsAudio, VrPerf::AudioBs, VrPerf::AudioRadio, VrPerf::AudioMedia, VrPerf::AudioRegion }, GcAudio);
      // xNVSE's hook to our NVSE loop (the plugins before ours) and from its end to the main loop (the plugins after ours, xNVSE's
      // events and delayed scripts)
      set({ VrPerf::NvseLoop, VrPerf::LoopEnd }, GcNvse);
      set({ VrPerf::LoopKnife, VrPerf::LoopMagazines, VrPerf::LoopSnacks, VrPerf::LoopCreatureRide, VrPerf::LoopPowerArmor,
            VrPerf::LoopWeaponDiag, VrPerf::LoopDecals, VrPerf::LoopBulletTime, VrPerf::LoopWeaponDrop, VrPerf::LoopNet, VrPerf::LoopAlso,
            VrPerf::LoopClimb }, GcOursLoop);
    }

    struct GcWindow {
      int64_t  sum[GcCount]  = { };
      int64_t  most[GcCount] = { };
      int64_t  gameSum = 0, gameMost = 0, mainSum = 0, mainMost = 0, actorSum = 0, actorMost = 0;
      uint32_t frames = 0, skipped = 0, deep = 0, actorsRead = 0, highMost = 0;
      uint64_t high = 0, anim = 0;
    };

    GcWindow g_gcWin;
    int64_t  g_gcFoldAt = 0;

    template<typename T>
    T gameRead(uintptr_t at) {
      return *reinterpret_cast<const volatile T*>(at);
    }

    // The Havok step outside: GridCellArray::UpdateManagedNodes (0x004BA9A0) calls TESObjectCELL::UpdateExteriorWorld (0x00554780, cdecl,
    // a float; it calls the exterior bhkWorld's Update, vtable +0xC4 = bhkWorld::Update 0x00C6AE70) at 0x004BA9B0. Its caller,
    // TES::UpdateCellAnimations (0x00453550), runs on the AI thread 2 with iNumHWThreads > 1 (AILinearTaskThreadManager::AIThread2TaskFunc,
    // during the eyes), on this thread otherwise. Interiors (TESObjectCELL::UpdateManagedNodes' own call of +0xC4) not timed
    constexpr uintptr_t HavokSite = 0x004BA9B0, HavokFunction = 0x00554780;
    using HavokFn = void (__cdecl*)(float);
    uintptr_t             g_havokReached = HavokFunction;
    int                   g_havokResult  = 0;   // 0 not yet, 1 placed, -1 not a call there, -2 not written
    bool                  g_havokLogged  = false;
    std::atomic<uint32_t> g_havokUs[2], g_havokSteps[2];
    std::atomic<uint32_t> g_havokMostUs { 0 };

    __attribute__((force_align_arg_pointer)) void __cdecl havokStep(float time) {
      LARGE_INTEGER a, b;
      QueryPerformanceCounter(&a);
      reinterpret_cast<HavokFn>(g_havokReached)(time);
      QueryPerformanceCounter(&b);
      uint32_t us = uint32_t((b.QuadPart - a.QuadPart) * 1000000 / frequency());
      uint32_t t = GetCurrentThreadId() == g_thread ? 0 : 1;
      g_havokUs[t] += us;
      g_havokSteps[t]++;
      uint32_t most = g_havokMostUs.load();

      while (us > most && !g_havokMostUs.compare_exchange_weak(most, us)) { }
    }

    // From markAt (in the game's call, after WaitForThreads: no AI thread in TES::UpdateCellAnimations): integers only, no log
    void gcPlaceHavokNow() {
      g_gcHavokPending = false;
      uint8_t* code = reinterpret_cast<uint8_t*>(HavokSite);

      if (code[0] != 0xE8) {
        g_havokResult = -1;
        return;
      }

      int32_t rel = 0;
      std::memcpy(&rel, code + 1, 4);
      g_havokReached = HavokSite + 5 + rel;
      DWORD old = 0;

      if (!VirtualProtect(code, 5, PAGE_EXECUTE_READWRITE, &old)) {
        g_havokResult = -2;
        return;
      }

      int32_t now = int32_t(reinterpret_cast<uintptr_t>(&havokStep) - (HavokSite + 5));
      std::memcpy(code + 1, &now, 4);
      VirtualProtect(code, 5, old, &old);
      FlushInstructionCache(GetCurrentProcess(), code, 5);
      g_havokResult = 1;
    }

    // xNVSE writes a jmp at 0x0086B386 (Hooks_Gameplay.cpp kMainLoopHookPatchAddr, back at 0x0086B38B); without it the game's call is
    // there. Either way the mark's thunk goes on to what it reached (registers, flags and the stack as they were)
    void placeNvseLoopMark() {
      constexpr uintptr_t Site = 0x0086B386;
      uint8_t* code = reinterpret_cast<uint8_t*>(Site);
      uint8_t op = code[0];

      if (op != 0xE8 && op != 0xE9) {
        Logger::warn(str::format("VR: Game CPU: 0x0086B386 is neither a call nor a jmp (0x", std::hex, uint32_t(op), std::dec, "): xNVSE's loop not marked"));
        return;
      }

      int32_t rel = 0;
      std::memcpy(&rel, code + 1, 4);
      uintptr_t target = Site + 5 + rel;
      auto* thunk = static_cast<uint8_t*>(VirtualAlloc(nullptr, ThunkSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
      DWORD old = 0;

      if (!thunk || !VirtualProtect(code, 5, PAGE_EXECUTE_READWRITE, &old)) {
        Logger::warn("VR: Game CPU: xNVSE's loop not marked (no memory or the code not writable)");
        return;
      }

      writeThunk(thunk, uint32_t(VrPerf::NvseLoop), target);
      FlushInstructionCache(GetCurrentProcess(), thunk, ThunkSize);
      int32_t now = int32_t(reinterpret_cast<uintptr_t>(thunk) - (Site + 5));
      std::memcpy(code + 1, &now, 4);
      VirtualProtect(code, 5, old, &old);
      FlushInstructionCache(GetCurrentProcess(), code, 5);
      Logger::info(str::format("VR: Game CPU: the main loop's ", op == 0xE9 ? "jmp" : "call", " at 0x0086B386 marked (to 0x", std::hex, target, std::dec,
        ", ", moduleName(target), "): steps 'xNVSE's hook' and 'after xNVSE's hook' (0x0086B38D)"));
    }

    // Our frame's start (the mark FrameStart just closed the game's part): this frame's groups into the window
    void gcFold() {
      int64_t at = g_lastAt, gap = g_gcFoldAt ? at - g_gcFoldAt : -1;
      g_gcFoldAt = at;
      g_dllFrameSamples[0] = 0;
      g_dllFrameSamples[1] = 0;
      GcWindow& w = g_gcWin;

      if (!g_havokLogged && g_havokResult != 0) {
        g_havokLogged = true;
        Logger::info(g_havokResult > 0
          ? str::format("VR: Game CPU: the Havok step's call at 0x004BA9B0 (TESObjectCELL::UpdateExteriorWorld) timed, to 0x", std::hex, g_havokReached,
              std::dec, g_havokReached != HavokFunction ? " (" + moduleName(g_havokReached) + ")" : std::string(" (the game's)"))
          : str::format("VR: Game CPU: the Havok step NOT timed (0x004BA9B0 ", g_havokResult == -1 ? "is not a call" : "not writable", ")"));
      }

      // A menu, a load or a panel frame between (over 250 ms), or the game's calls not marked yet: the frame left out
      if (gap < 0 || gap > frequency() / 4 || !g_placed) {
        w.skipped += gap >= 0 ? 1 : 0;
        std::fill(std::begin(g_gcFrame), std::end(g_gcFrame), 0);
        return;
      }

      int64_t game = 0, actor = 0;

      for (uint32_t c = 0; c < GcCount; c++) {
        int64_t v = g_gcFrame[c];
        w.sum[c] += v;
        w.most[c] = std::max(w.most[c], v);
        game  += gcGame(c) ? v : 0;
        actor += gcActor(c) ? v : 0;
      }

      int64_t main = game + g_gcFrame[GcOursLoop];
      w.gameSum += game;
      w.gameMost = std::max(w.gameMost, game);
      w.mainSum += main;
      w.mainMost = std::max(w.mainMost, main);
      w.actorSum += actor;
      w.actorMost = std::max(w.actorMost, actor);
      w.frames++;
      w.deep += g_deep ? 1 : 0;

      // The actors: ProcessLists (0x011E0E80) heads +0x14 and tails +0x24 by level (as vr_stats.cpp); ParallelUpdateAnimationScenegraph
      // walks from the high head to the middle-high tail
      uint32_t h0 = gameRead<uint32_t>(0x011E0E94), t0 = gameRead<uint32_t>(0x011E0EA4), t1 = gameRead<uint32_t>(0x011E0EA8);

      if (t0 >= h0 && t0 - h0 < 100000 && t1 >= h0 && t1 - h0 < 100000) {
        w.high += t0 - h0;
        w.anim += t1 - h0;
        w.highMost = std::max(w.highMost, t0 - h0);
        w.actorsRead++;
      }

      std::fill(std::begin(g_gcFrame), std::end(g_gcFrame), 0);
    }

    // The game's Setting objects (value +4, 'name:section' +8; the name checked once)
    struct GcSetting {
      uintptr_t   at;
      const char* name;
      const char* key;
      int         state;
    };

    GcSetting g_gcSettings[] = {
      { 0x011C3EA4, "iNumHWThreads", "hw_threads", 0 }, { 0x011DFB68, "bUseThreadedAI", "threaded_ai", 0 },
      { 0x011F1260, "bTaskletActorSceneGraphUpdates", "tasklet_scenegraph", 0 },
      { 0x011F126C, "bTaskletActorAnimMovementUpdates", "tasklet_anim_movement", 0 },
      { 0x011F127C, "bTaskletTempEffectsUpdate", "tasklet_temp_effects", 0 },
    };

    std::string gcSetting(GcSetting& s) {
      if (s.state == 0) {
        size_t n = std::strlen(s.name);
        uintptr_t name = VrGameMemory::readable(s.at + 4, 8) ? gameRead<uintptr_t>(s.at + 8) : 0;
        bool ok = name && VrGameMemory::readable(name, n + 1) && !std::memcmp(reinterpret_cast<const void*>(name), s.name, n)
               && reinterpret_cast<const char*>(name)[n] == ':';
        s.state = ok ? 1 : -1;
      }

      if (s.state < 0)
        return "-";

      uint32_t v = gameRead<uint32_t>(s.at + 4);
      return s.name[0] == 'b' ? std::to_string(v & 0xFF) : std::to_string(int32_t(v));
    }

    std::string gcNum(double v, int decimals) {
      double scale = decimals >= 3 ? 1000.0 : decimals == 2 ? 100.0 : decimals == 1 ? 10.0 : 1.0;
      return str::format(int64_t(v * scale + (v >= 0.0 ? 0.5 : -0.5)) / scale);
    }

    uint32_t g_gcLines = 0;

  }


  void vrGameCpuConfigure(bool on) {
    g_gcOn = on;
    gcBuildCats();
    Logger::info(on
      ? "VR: Game CPU: d3d9.vrGameCpuStats on (measure only): 'VR: Stats game_cpu' every 5 s, the game's part by group, the Havok step, the plugins' DLLs by sample (needs d3d9.vrPerfProbes)"
      : "VR: Game CPU: d3d9.vrGameCpuStats off");
  }


  std::string vrGameCpuStatsLine(double win) {
    if (!g_gcOn)
      return std::string();

    GcWindow w = g_gcWin;
    g_gcWin = GcWindow();
    uint32_t f = w.frames;
    auto avg  = [f] (int64_t t) { return f ? gcNum(ms(t, f), 3) : std::string("-"); };
    auto most = [f] (int64_t t) { return f ? gcNum(ms(t, 1), 2) : std::string("-"); };

    std::string s = str::format("VR: Stats game_cpu: win=", gcNum(win, 2), " frames=", f, " skipped=", w.skipped, " deep_frames=", w.deep,
      " probes=", g_enabled ? 1 : 0, " marked=", g_placed ? 1 : 0,
      " main_ms=", avg(w.mainSum), " main_ms_max=", most(w.mainMost), " game_ms=", avg(w.gameSum), " game_ms_max=", most(w.gameMost),
      " actor_ms=", avg(w.actorSum), " actor_ms_max=", most(w.actorMost));

    for (const GcKey& k : GcKeys)
      s += str::format(" ", k.key, "_ms=", avg(w.sum[k.cat]), " ", k.key, "_ms_max=", most(w.most[k.cat]));

    // The actors in high (and the animation's walk: high + middle-high), the cost each
    double high = w.actorsRead ? double(w.high) / w.actorsRead : -1.0, anim = w.actorsRead ? double(w.anim) / w.actorsRead : -1.0;
    double actorMs = f ? ms(w.actorSum, f) : 0.0, animMs = f ? ms(w.sum[GcAnim], f) : 0.0;
    s += str::format(" high=", high >= 0.0 ? gcNum(high, 1) : std::string("-"), " high_max=", w.actorsRead ? std::to_string(w.highMost) : std::string("-"),
      " anim_actors=", anim >= 0.0 ? gcNum(anim, 1) : std::string("-"),
      " actor_us_per_high=", f && high > 0.0 ? gcNum(actorMs * 1000.0 / high, 1) : std::string("-"),
      " anim_us_per_actor=", f && anim > 0.0 ? gcNum(animMs * 1000.0 / anim, 1) : std::string("-"));

    // Havok (exterior), per game frame: on this thread, on the others (the AI thread 2)
    {
      uint32_t us0 = g_havokUs[0].exchange(0), us1 = g_havokUs[1].exchange(0), n0 = g_havokSteps[0].exchange(0), n1 = g_havokSteps[1].exchange(0);
      uint32_t mostUs = g_havokMostUs.exchange(0);
      bool timed = g_havokResult > 0 && f;
      s += str::format(" havok_ms=", timed ? gcNum(us0 / 1000.0 / f, 3) : std::string("-"), " havok_other_ms=", timed ? gcNum(us1 / 1000.0 / f, 3) : std::string("-"),
        " havok_steps_main=", timed ? std::to_string(n0) : std::string("-"), " havok_steps_other=", timed ? std::to_string(n1) : std::string("-"),
        " havok_step_ms_max=", timed ? gcNum(mostUs / 1000.0, 2) : std::string("-"));
    }

    for (GcSetting& g : g_gcSettings)
      s += str::format(" ", g.key, "=", gcSetting(g));

    // The plugins' DLLs: each one's share of the samples times the group's measured ms a frame
    {
      uint32_t n0 = g_dllSamples[0].exchange(0), n1 = g_dllSamples[1].exchange(0), costUs = g_dllCostUs.exchange(0);
      double loopMs = f ? ms(w.sum[GcNvse], f) : 0.0, restMs = f ? ms(w.gameSum - w.sum[GcNvse], f) : 0.0;
      auto share = [] (uint32_t hits, uint32_t of, double groupMs) { return of ? gcNum(groupMs * hits / of, 3) : std::string("-"); };
      s += str::format(" dll_samples_loop=", n0, " dll_samples_game=", n1, " dll_sample_cost_ms=", f ? gcNum(costUs / 1000.0 / f, 3) : std::string("-"));

      for (uint32_t k = 0; k < g_dllCount; k++)
        s += str::format(" loop_", g_dllNames[k], "_ms=", share(g_dllLoop[k].exchange(0), n0, loopMs));

      s += str::format(" loop_xnvse_ms=", share(g_dllLoop[DllSlots].exchange(0), n0, loopMs), " loop_none_ms=", share(g_dllLoop[DllSlots + 1].exchange(0), n0, loopMs));

      for (uint32_t k = 0; k < g_dllCount; k++)
        s += str::format(" hook_", g_dllNames[k], "_ms=", share(g_dllHook[k].exchange(0), n1, restMs),
          " hook_", g_dllNames[k], "_self_ms=", share(g_dllSelf[k].exchange(0), n1, restMs));
    }

    // Once, when the sampler has named them (it starts with the marks, ~600 frames in)
    if (!g_gcLines && g_dllCount) {
      g_gcLines = 1;
      std::string names;

      for (uint32_t k = 0; k < g_dllCount; k++)
        names += str::format(k ? ", " : "", g_dllNames[k]);

      Logger::info(str::format("VR: Game CPU: the DLLs named in 'VR: Stats game_cpu' (loop_<dll>_ms, hook_<dll>_ms, hook_<dll>_self_ms): ", names));
    }

    return s;
  }


  void vrPerfDeepEveryConfigure(int every) {
    g_deepEvery = uint32_t(std::clamp(every, 1, 100));
    g_deep = true;
    Logger::info(str::format("VR: Perf: the sampler and the per-script timing on in 1 window of ", g_deepEvery, " (d3d9.vrPerfDeepEvery; 1 = every window)"));
  }


  void vrPerfProbeConfigure(bool enabled) {
    g_enabled = enabled;
    sync::g_contestedLockHook = enabled ? &contestedLock : nullptr;
    Logger::info(enabled
      ? "VR: Perf: the game's thread timed step by step (d3d9.vrPerfProbes, diagnostic; lines 'VR: Perf: the eye's steps', 'the main loop's steps', 'our NVSE script calls')"
      : "VR: Perf: the step by step timing is off (d3d9.vrPerfProbes False)");
  }


  void vrPerfMark(VrPerf id) {
    markAt(uint32_t(id));
  }


  void vrPerfOnePresentConfigure(bool enabled) {
    g_onePresent = enabled;
    Logger::info(enabled ? "VR: Perf: d3d9.vrOneFramePresentEvent ON (test): the plugins' OnFramePresent once a frame (the right eye's)"
                         : "VR: Perf: d3d9.vrOneFramePresentEvent off: the plugins' OnFramePresent per eye, as before");
  }


  void vrPerfContext(uint32_t context) {
    if (GetCurrentThreadId() != g_thread)
      return;

    g_eyeNow = context;

    if (g_enabled)
      g_context = std::min(context, VrPerfContexts - 1);
  }


  void vrPerfFrameStart() {
    if (!g_thread) {
      g_thread = GetCurrentThreadId();
      LARGE_INTEGER now;
      QueryPerformanceCounter(&now);
      g_windowAt = now.QuadPart;
    }

    if (GetCurrentThreadId() != g_thread)
      return;

    g_eyeNow = 2;
    ++g_starts;

    // ~10 s in: our hooks and the plugins' are all in place (d3d9.vrOneFramePresentEvent first: the mark there goes on to it)
    if (g_onePresent && !g_onePlaced && g_starts >= 600)
      placeOnePresent();

    if (!g_enabled)
      return;

    g_context = 2;

    if (!g_placed && g_starts >= 600) {
      place();
      placeScriptTiming();
      startSampler();
    }

    markAt(uint32_t(VrPerf::FrameStart));

    // 08/12 (gamecpu0812): the game's part just closed, by group
    if (g_gcOn)
      gcFold();
  }


  void vrPerfFrameEnd() {
    g_frames++;
  }


  void vrPerfLog(uint32_t frames) {
    if (!g_enabled)
      return;

    frames = std::max(frames, 1u);

    // 05/12 (perf-0512): this window's deep parts said; the next window's chosen
    {
      bool deepWas = g_deep;
      g_deepWindow++;
      g_deep = g_deepEvery <= 1 || g_deepWindow % g_deepEvery == 0;
      Logger::info(str::format("VR: Perf: in this window the sampler and the per-script timing were ", deepWas ? "ON" : "OFF (their lines below empty)",
        " (d3d9.vrPerfDeepEvery ", g_deepEvery, ": on in 1 window of ", g_deepEvery, "; compare the main loop's steps of ON and OFF windows)"));
    }

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double wallMs = ms(now.QuadPart - g_windowAt, frames);
    g_windowAt = now.QuadPart;

    // 21/11: the thread's cycles a ms when it computes all along: the most of the steps over 0.2 ms a frame
    g_cyclesRef = 0.0;

    for (const Step& s : g_steps) {
      for (uint32_t c = 0; c < VrPerfContexts; c++) {
        if (ms(s.ticks[c], frames) >= 0.2)
          g_cyclesRef = std::max(g_cyclesRef, cyclesPerMs(s, c));
      }
    }

    // The eye's steps, left | right, the largest first
    {
      std::vector<std::pair<double, uint32_t>> order;
      double total[2] = { }, outside = 0.0, other = 0.0;

      for (uint32_t id = 0; id < StepCount; id++) {
        if (!eyeStep(id))
          continue;

        const Step& s = g_steps[id];
        double l = ms(s.ticks[0], frames), r = ms(s.ticks[1], frames);
        total[0] += l;
        total[1] += r;
        outside  += ms(s.ticks[2], frames);
        other    += ms(s.ticks[3], frames);

        if (l + r >= 0.005)
          order.push_back({ l + r, id });
      }

      std::sort(order.begin(), order.end(), [] (const auto& a, const auto& b) { return a.first > b.first; });
      std::string parts;

      for (const auto& o : order) {
        const Step& s = g_steps[o.second];
        parts += str::format(parts.empty() ? "" : ", ", nameOf(o.second), " ", fixed(ms(s.ticks[0], frames)), " | ", fixed(ms(s.ticks[1], frames)));

        if (o.first >= 0.05)
          parts += str::format(" (left: ", extras(s, 0, frames), "; right: ", extras(s, 1, frames), ")");
      }

      Logger::info(str::format("VR: Perf: the eye's steps over ", frames, " frames, ms a frame for the left | right eye (each from its mark to the next; ",
        g_placed ? "the game's calls marked" : "the game's calls NOT marked yet, ours only", "): all ", fixed(total[0]), " | ", fixed(total[1]),
        "; the same steps outside the eyes (panel frames) ", fixed(outside), ", in other passes (scope, healing) ", fixed(other), "; ", parts));
    }

    // The main loop's steps, outside the eyes
    {
      std::vector<std::pair<double, uint32_t>> order;
      double total = 0.0;
      uint64_t marks = 0;

      for (uint32_t id = 0; id < StepCount; id++) {
        const Step& s = g_steps[id];

        for (uint32_t c = 0; c < VrPerfContexts; c++)
          marks += s.hits[c];

        if (eyeStep(id))
          continue;

        double v = ms(s.ticks[2], frames) + ms(s.ticks[3], frames);
        total += v;

        if (v >= 0.005)
          order.push_back({ v, id });
      }

      std::sort(order.begin(), order.end(), [] (const auto& a, const auto& b) { return a.first > b.first; });
      std::string parts;

      for (const auto& o : order) {
        parts += str::format(parts.empty() ? "" : ", ", nameOf(o.second), " ", fixed(o.first));

        if (o.first >= 0.05)
          parts += str::format(" (", extras(g_steps[o.second], 2, frames), ")");
      }

      Logger::info(str::format("VR: Perf: the main loop's steps over ", frames, " frames, ms a frame outside the eyes (the wall clock ", fixed(wallMs),
        " ms a frame, ", double(marks) / frames, " marks a frame; busy 100 % = ", int(g_cyclesRef / 1000.0 + 0.5), " Mcycles a s): all ", fixed(total), "; ", parts));
    }

    // 21/11: the waits of the game's thread, by kind, and the steps they fell in (the largest first)
    {
      std::string kinds, steps;
      std::vector<std::pair<double, std::pair<uint32_t, uint32_t>>> order;

      for (uint32_t k = 0; k < WaitKinds; k++) {
        int64_t ticks = 0;
        uint64_t count = 0;

        for (uint32_t id = 0; id <= StepCount; id++) {
          const WaitStat& w = g_waits[k][id];
          ticks += w.ticks;
          count += w.count;

          if (w.count && ms(w.ticks, frames) >= 0.002)
            order.push_back({ ms(w.ticks, frames), { k, id } });
        }

        kinds += str::format(k ? ", " : "", WaitNames[k], " ", fixed(ms(ticks, frames)), " ms (", double(count) / frames, " a frame)");
      }

      std::sort(order.begin(), order.end(), [] (const auto& a, const auto& b) { return a.first > b.first; });

      for (size_t i = 0; i < order.size() && i < 12; i++) {
        const auto& o = order[i];
        const WaitStat& w = g_waits[o.second.first][o.second.second];
        steps += str::format(i ? ", " : "", WaitNames[o.second.first], " in '", o.second.second < StepCount ? nameOf(o.second.second) : "before any mark",
          "' ", fixed(o.first), " ms (", double(w.count) / frames, " a frame)");
      }

      std::string holders;
      {
        std::lock_guard<std::mutex> lock(g_holderLock);

        for (Holder& h : g_holders) {
          if (h.tid)
            holders += str::format(holders.empty() ? "" : ", ", "thread ", h.tid, " '", threadName(h.tid), "' ", fixed(ms(h.ticks, frames)), " ms (",
              double(h.count) / frames, " a frame)");

          h = Holder();
        }
      }

      if (g_onePlaced && g_frameEndReached != FrameEnd) {
        Logger::info(str::format("VR: Perf: d3d9.vrOneFramePresentEvent: ", g_frameEndSkipped, " left-eye frame ends past xNVSE's OnFramePresent in the window"));
        g_frameEndSkipped = 0;
      }

      Logger::info(str::format("VR: Perf: the game's thread waited over ", frames, " frames, ms a frame: ", kinds, "; the device lock held by: ",
        holders.empty() ? std::string("none") : holders, "; by step: ", steps.empty() ? std::string("none") : steps));

      for (auto& kind : g_waits)
        for (WaitStat& w : kind)
          w = WaitStat();
    }

    // 21/11 (fourth pass): the wait after the skin key by frame end, the game's spin locks held by others
    {
      std::vector<std::pair<double, uint32_t>> order;

      for (uint32_t i = 0; i < 33; i++) {
        double v = ms(g_afterSkin[i].ticks[0], frames) + ms(g_afterSkin[i].ticks[1], frames);

        if (v >= 0.005)
          order.push_back({ v, i });
      }

      std::sort(order.begin(), order.end(), [] (const auto& a, const auto& b) { return a.first > b.first; });
      std::string parts, locks;

      for (size_t k = 0; k < order.size() && k < 8; k++) {
        const AfterSkin& a = g_afterSkin[order[k].second];
        auto busy = [&] (uint32_t c) {
          double perMs = a.ticks[c] > 0 ? double(a.cycles[c]) / (double(a.ticks[c]) * 1000.0 / double(frequency())) : 0.0;
          return g_cyclesRef > 0.0 ? int(100.0 * perMs / g_cyclesRef + 0.5) : 0;
        };
        parts += str::format(k ? ", " : "", order[k].second < 32 ? nameOf(uint32_t(VrPerf::OffscreenEnd0) + order[k].second) : "the renderer's frame end in Swap",
          " ", fixed(ms(a.ticks[0], frames)), " | ", fixed(ms(a.ticks[1], frames)), " (longest ", fixed(ms(a.most[0], 1)), " | ", fixed(ms(a.most[1], 1)),
          ", busy ", busy(0), " | ", busy(1), " %, ", double(a.hits[0]) / frames, " | ", double(a.hits[1]) / frames, " a frame)");
      }

      for (HeldLock& h : g_heldLocks) {
        locks += str::format(locks.empty() ? "" : "; ", "0x", std::hex, h.lock, std::dec, " held by another thread in ", h.held, " of ", h.checks, " takes");

        for (uint32_t i = 0; i < 4 && h.tids[i]; i++)
          locks += str::format(i ? ", " : ": ", "thread ", h.tids[i], " '", threadName(h.tids[i]), "' ", h.tidHits[i]);

        h = HeldLock { h.lock };
      }

      for (AfterSkin& a : g_afterSkin)
        a = AfterSkin();

      Logger::info(str::format("VR: Perf: after EndFrame's skin key, by the frame end that led to it, ms a frame left | right: ",
        parts.empty() ? std::string("none") : parts, ". The game's spin locks: ", locks, " (the game's thread is ", g_thread, ")"));
    }

    // 21/11 (fifth pass): the sampled stacks, the commonest first
    if (g_mainHandle) {
      std::vector<SampleStack> all;

      for (SampleStack& s : g_sampleStacks) {
        if (s.hits)
          all.push_back(s);

        s = SampleStack();
      }

      std::sort(all.begin(), all.end(), [] (const SampleStack& a, const SampleStack& b) { return a.hits > b.hits; });
      std::string parts;

      for (size_t i = 0; i < all.size() && i < 10; i++) {
        parts += str::format(" [", all[i].hits, "] '", nameOf(all[i].step), "':");

        for (uint32_t k = 0; k < all[i].depth; k++)
          parts += str::format(k ? " < " : " ", codeName(all[i].pc[k]));

        parts += ";";
      }

      Logger::info(str::format("VR: Perf: the game's thread sampled over ", frames, " frames: ", g_samplesTaken, " samples (", g_samplesLost,
        " not kept); the commonest stacks (EIP, then the module addresses on its stack, the first ones the callers):", parts.empty() ? std::string(" none") : parts));
      g_samplesTaken = g_samplesLost = 0;
    }

    for (Step& step : g_steps)
      step = Step();

    // 21/11: the game's scripts, per script
    logGameScripts(frames);

    // Our NVSE script calls
    {
      std::vector<ScriptStat> all;
      uint32_t lost = 0;
      {
        std::lock_guard<std::mutex> lock(g_scriptLock);

        for (ScriptStat& s : g_scripts) {
          if (s.compiled && s.calls)
            all.push_back(s);

          s.calls = 0;
          s.ticks = 0;
        }

        lost = g_scriptsLost;
        g_scriptsLost = 0;
      }

      uint64_t calls = 0;
      int64_t ticks = 0;

      for (const ScriptStat& s : all) {
        calls += s.calls;
        ticks += s.ticks;
      }

      std::sort(all.begin(), all.end(), [] (const ScriptStat& a, const ScriptStat& b) { return a.ticks > b.ticks; });
      std::string parts;

      for (size_t i = 0; i < all.size() && i < 8; i++) {
        std::string text = vrNvseScriptText(all[i].compiled);
        parts += str::format(" [", double(all[i].calls) / frames, " a frame, ", fixed(ms(all[i].ticks, frames)), " ms] \"", text.substr(0, 90), "\"");
      }

      Logger::info(str::format("VR: Perf: our NVSE script calls over ", frames, " frames: ", double(calls) / frames, " a frame, ",
        fixed(ms(ticks, frames)), " ms a frame (any thread), ", all.size(), " scripts", lost ? str::format(", ", lost, " calls not kept (table full)") : std::string(),
        "; the costliest:", parts.empty() ? std::string(" none") : parts));
    }
  }


  void vrPerfScriptCall(void* compiled, int64_t ticks) {
    if (!g_enabled || !compiled)
      return;

    std::lock_guard<std::mutex> lock(g_scriptLock);
    uint32_t at = uint32_t((reinterpret_cast<uintptr_t>(compiled) >> 4) % ScriptSlots);

    for (uint32_t i = 0; i < ScriptSlots; i++) {
      ScriptStat& s = g_scripts[(at + i) % ScriptSlots];

      if (s.compiled == compiled || !s.compiled) {
        s.compiled = compiled;
        s.calls++;
        s.ticks += ticks;
        return;
      }
    }

    g_scriptsLost++;
  }


  void vrPerfWait(VrPerfWaitKind kind, int64_t ticks) {
    if (!g_enabled || uint32_t(kind) >= WaitKinds || GetCurrentThreadId() != g_thread)
      return;

    WaitStat& w = g_waits[uint32_t(kind)][std::min(g_last, StepCount)];
    w.ticks += ticks;
    w.count++;
    g_waitTotal[uint32_t(kind)] += ticks;
  }


  int64_t vrPerfWaitTotalTicks(VrPerfWaitKind kind) {
    return uint32_t(kind) < WaitKinds ? g_waitTotal[uint32_t(kind)] : 0;
  }


  bool vrPerfWaitsMeasured() {
    return g_enabled;
  }


  // 06/12 round 20 (perf-0512): a main-loop step's running total outside the eyes (ms) and its count
  void vrPerfStepTotal(VrPerf id, double& ms, uint32_t& hits) {
    uint32_t i = uint32_t(id);
    ms = 0.0;
    hits = 0;

    if (i >= StepCount)
      return;

    ms = double(g_steps[i].ticks[2]) * 1000.0 / double(frequency());
    hits = g_steps[i].hits[2];
  }


  int64_t vrPerfNow() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
  }


  namespace {
    int64_t g_outsideSnap[StepCount] = { };
  }


  void vrPerfOutsideMark() {
    if (!g_enabled)
      return;

    for (uint32_t i = 0; i < StepCount; i++)
      g_outsideSnap[i] = g_steps[i].ticks[2];
  }


  std::string vrPerfOutsideTop(uint32_t count) {
    if (!g_enabled)
      return std::string();

    std::vector<std::pair<int64_t, uint32_t>> took;

    for (uint32_t i = 0; i < StepCount; i++) {
      int64_t now = g_steps[i].ticks[2];
      int64_t d = now >= g_outsideSnap[i] ? now - g_outsideSnap[i] : now;

      if (d > 0)
        took.emplace_back(d, i);
    }

    std::sort(took.begin(), took.end(), [] (const auto& a, const auto& b) { return a.first > b.first; });
    std::string text;

    for (uint32_t k = 0; k < took.size() && k < count; k++)
      text += str::format(k ? ", " : "", nameOf(took[k].second), " ", int(double(took[k].first) * 10000.0 / double(frequency()) + 0.5) / 10.0, " ms");

    return text;
  }

}
