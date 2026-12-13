// 05/12 (dlss-helper-analise.md, stage 0): the client of the 64-bit upscaler host. See vr_upscaler_host.h.
// The protocol (vr_upscaler_ipc.h) is MIT and shared with the host; the host is a separate program (MIT) that talks to us only
// through the shared block, two events and pictures / fences shared by the driver (NT handles). Nothing here loads NVIDIA's or
// AMD's upscaler DLLs: they live in the host's process only (dlss-helper-analise.md 5.4).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <atomic>
#include <thread>
#include <vector>
#include <mutex>

#include "vr_upscaler_host.h"
#include "vr_upscaler_ipc.h"

#include "../d3d9_interfaces.h"

#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  namespace {

    enum class State { Off, Starting, Running, Failed };

    uint32_t g_mode  = 0;
    float    g_ratio = 1.7f;
    State    g_state = State::Off;

    // Vulkan (DXVK's device and queue, through its interop)
    VkInstance       g_instance = VK_NULL_HANDLE;
    VkPhysicalDevice g_physical = VK_NULL_HANDLE;
    VkDevice         g_device   = VK_NULL_HANDLE;
    VkQueue          g_queue    = VK_NULL_HANDLE;
    uint32_t         g_family   = 0;

    struct {
      PFN_vkGetDeviceProcAddr                     getDeviceProcAddr = nullptr;
      PFN_vkGetInstanceProcAddr                   getInstanceProcAddr = nullptr;
      PFN_vkGetPhysicalDeviceProperties2          GetPhysicalDeviceProperties2 = nullptr;
      PFN_vkGetPhysicalDeviceMemoryProperties     GetPhysicalDeviceMemoryProperties = nullptr;
      PFN_vkCreateImage                           CreateImage = nullptr;
      PFN_vkGetImageMemoryRequirements            GetImageMemoryRequirements = nullptr;
      PFN_vkAllocateMemory                        AllocateMemory = nullptr;
      PFN_vkBindImageMemory                       BindImageMemory = nullptr;
      PFN_vkCreateSemaphore                       CreateSemaphore = nullptr;
      PFN_vkGetSemaphoreCounterValue              GetSemaphoreCounterValue = nullptr;
      PFN_vkSignalSemaphore                       SignalSemaphore = nullptr;
      PFN_vkGetMemoryWin32HandlePropertiesKHR     GetMemoryWin32HandlePropertiesKHR = nullptr;
      PFN_vkImportSemaphoreWin32HandleKHR         ImportSemaphoreWin32HandleKHR = nullptr;
      PFN_vkCreateCommandPool                     CreateCommandPool = nullptr;
      PFN_vkAllocateCommandBuffers                AllocateCommandBuffers = nullptr;
      PFN_vkBeginCommandBuffer                    BeginCommandBuffer = nullptr;
      PFN_vkEndCommandBuffer                      EndCommandBuffer = nullptr;
      PFN_vkResetCommandBuffer                    ResetCommandBuffer = nullptr;
      PFN_vkCmdPipelineBarrier                    CmdPipelineBarrier = nullptr;
      PFN_vkCmdBlitImage                          CmdBlitImage = nullptr;
      PFN_vkQueueSubmit                           QueueSubmit = nullptr;
      PFN_vkCreateFence                           CreateFence = nullptr;
      PFN_vkGetFenceStatus                        GetFenceStatus = nullptr;
      PFN_vkResetFences                           ResetFences = nullptr;
    } vkx;

    // the host
    FuhBlock* g_block   = nullptr;
    HANDLE    g_map     = nullptr;
    HANDLE    g_post    = nullptr;
    HANDLE    g_stateEv = nullptr;
    HANDLE    g_job     = nullptr;
    HANDLE    g_process = nullptr;
    std::chrono::steady_clock::time_point g_startedAt;

    struct Shared { VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; uint32_t width = 0, height = 0; };
    Shared       g_pic[FUH_RING][FUH_EYES][FUH_PIC_COUNT];
    VkSemaphore  g_fenceIn = VK_NULL_HANDLE, g_fenceOut = VK_NULL_HANDLE, g_fenceConsumed = VK_NULL_HANDLE;
    VkCommandPool   g_pool = VK_NULL_HANDLE;
    VkCommandBuffer g_cmd[FUH_RING] = { };
    VkFence         g_cmdFence[FUH_RING] = { };
    bool            g_cmdUsed[FUH_RING] = { };
    uint32_t g_renderW = 0, g_renderH = 0, g_outW = 0, g_outH = 0;

    // this frame
    uint64_t g_frame = 0;          // the frame being built (eye 0 starts it)
    bool     g_frameOpen = false;  // eye 0 recorded, eye 1 not yet
    VkImage  g_eye0Image = VK_NULL_HANDLE;
    VkImageLayout g_eye0Layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkExtent3D g_eye0Extent = { };
    uint64_t g_posted = 0;
    std::chrono::steady_clock::time_point g_postedAt[FUH_RING];
    uint64_t g_postedFrame[FUH_RING] = { };
    std::chrono::steady_clock::time_point g_lastProgress;

    // the 5-s line
    std::chrono::steady_clock::time_point g_winStart;
    uint64_t g_winPosted = 0, g_winThrough = 0, g_winBusy = 0, g_winOdd = 0;
    double   g_winLatMs = 0.0, g_winLatMax = 0.0;
    uint64_t g_winLatN = 0;
    uint64_t g_throughSeen = 0;

    // 05/12 stage 0b (d3d9.vrUpscalerHost 5): the game's queue waits on the GPU for the host's 'out' of the same frame, right after
    // the post (as a real upscaler's output will be needed). A thread of ours watches every 2 ms: the host's result is timed there
    // (post -> out, the client's view), and a wait not answered in 150 ms is released from the CPU (vkSignalSemaphore on 'out') so
    // the game can never hang on the host; that turns the host off for the session.
    bool                  g_sameFrame = false;
    std::atomic<uint64_t> g_waitFrame { 0 };       // the frame our queue waits for (0 none)
    std::atomic<int64_t>  g_waitPostedUs { 0 };    // when it was posted (steady clock, us)
    std::atomic<bool>     g_watchRun { false };
    std::atomic<uint32_t> g_released { 0 };        // waits released from the CPU
    std::atomic<uint64_t> g_twN { 0 }, g_twSumUs { 0 }, g_twMaxUs { 0 };
    std::thread           g_watchThread;

    int64_t nowUs() {
      return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }


    // ---- 05/12 stage 1 (the temporal path) -------------------------------------------------------------------------------------
    uint32_t g_tKind = 0, g_tQuality = 1;
    bool g_edgesOn = false;       // 08/12 (fsr4-0812)
    float g_edgeSharpen = 0.0f;
    bool g_edgesDepth = true;     // 08/12 (edges0812, d3d9.vrUpscalerHostEdgesDepth)
    int32_t g_queuePrio = -1;     // 08/12 (hostslow0812, d3d9.vrUpscalerHostQueuePriority): -1 the host's own, 0 NORMAL, 100 HIGH
    int64_t g_aRecQpc = 0;        // 08/12 (hostslow0812): when this frame's first eye's inputs were recorded (QPC)

    // 08/12 (hostslow0812): the post's QPC and its inputs' recorded QPC for the host's '[times]' line (block [31..35 + 4 slot], [50 + slot])
    void notePostTimes(uint32_t slot, uint64_t frame, int64_t recQpc) {
      if (!g_block || slot >= FUH_RING)
        return;
      LARGE_INTEGER q;
      QueryPerformanceCounter(&q);
      const uint64_t r = uint64_t(recQpc ? recQpc : q.QuadPart), p = uint64_t(q.QuadPart);
      g_block->reserved[32 + 4 * slot] = uint32_t(p);
      g_block->reserved[33 + 4 * slot] = uint32_t(p >> 32);
      g_block->reserved[34 + 4 * slot] = uint32_t(r);
      g_block->reserved[35 + 4 * slot] = uint32_t(r >> 32);
      g_block->reserved[50 + slot] = uint32_t(frame);
    }
    FuhCamExt* g_camExt = nullptr;   // 08/12 (edges0812): right after the block in the same mapping
    FuhEyeCam  g_aCam[2] = { };      // (the async way: staged per eye, written with the frame's post)

    // 08/12 (edges0812): one eye's camera for the host (frame = the post's)
    void fillCam(FuhEyeCam& c, const VrHostEyeInputs& in, uint64_t frame) {
      std::memset(&c, 0, sizeof(c));
      if (!in.camOn)
        return;
      for (int k = 0; k < 3; k++) { c.forward[k] = in.camForward[k]; c.right[k] = in.camRight[k]; c.up[k] = in.camUp[k]; c.position[k] = in.camPos[k]; }
      for (int k = 0; k < 4; k++) c.lens[k] = in.camLens[k];
      c.nearZ = in.camNear; c.farZ = in.camFar;
      c.frame = frame;
      c.valid = 1u;
    }
    uint32_t g_lastWin[4] = { };
    bool     g_tComputeQueue = false;   // 05/12 quality round
    uint32_t g_tUpscaler = FUH_UPSCALER_COPY;   // what the host is asked for
    uint32_t g_tRw = 0, g_tRh = 0, g_tOw = 0, g_tOh = 0;
    uint64_t g_tPost = 0;                        // posts (one per eye)
    uint64_t g_tEyePost[2] = { };                // the eye's post this frame (its submit waits for it)
    uint64_t g_tWaitValue[2] = { }, g_tConsumedValue[2] = { };
    VkPipelineStageFlags g_tWaitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo g_tTimeline[2] = { { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO }, { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO } };
    VkCommandBuffer g_tCmd[2][8] = { };          // [eye][the caller's slot]
    std::chrono::steady_clock::time_point g_tWin;
    uint64_t g_tWinEyes = 0, g_tWinWaitSlot = 0;
    double   g_tWinPostMs = 0.0;
    std::string g_tWhy;
    bool     g_tDebugView = false;   // 05/12 stage 1b
    std::chrono::steady_clock::time_point g_tWarnedAt;   // the cost warning, once a minute at most

    // ---- 08/12 (hostasync0812, d3d9.vrUpscalerHostAsync): MODWVR's async way (his game's 0x105f77c0 / 0x10614e40 / 0x106130e0, the
    // presenter 0x10874d10). The game never waits for the host in the same frame: ONE post a frame with both eyes (frame F in slot F % 3),
    // its slot checked on the CPU first (the host's OUT of F - 3 and the presenter's read of that slot, up to 12 ms like his, else the frame
    // is drawn by FSR 1), CONSUMED = F signalled from the CPU at the post. The OpenXR fill thread (the presenter, its own queue) takes the
    // newest frame whose OUT it SEES done and copies / composes the host's output into the headset's picture; nothing ever waits for the host
    // on the GPU. The old same-frame path is never mixed in once this runs (the fences' values only go up).
    bool g_aWanted = false;                       // the key
    std::atomic<bool> g_aPresenter { false };     // the OpenXR backend: its own queue and its compose pass ready
    bool g_aAnswered = false;                     // the host said FUH_ASYNC_MAGIC
    bool g_aSampled = false;                      // the outputs imported SAMPLED (the presenter's compose reads them as textures)
    bool g_aEngaged = false;                      // decided at the host's start: the async way for the session
    bool g_aTold = false;
    uint64_t g_aLast = 0;                         // the last frame posted
    uint64_t g_aF = 0;                            // this frame's number (eye 0 decided it)
    uint32_t g_aS = 0;
    bool     g_aFrameOn = false;                  // this frame goes async (eye 0 said so)
    bool     g_aEyeRecorded[2] = { };
    FuhEyeParams g_aParams[2] = { };
    uint64_t g_aTakeFrame = 0;                    // posted, not yet taken by the bridge
    uint32_t g_aTakeSlot = 0;
    uint64_t g_aInValue = 0;
    VkTimelineSemaphoreSubmitInfo g_aTimeline = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    std::mutex g_aMutex;                          // the slots (the game's thread and the fill thread)
    uint64_t    g_aSlotFrame[FUH_RING] = { };     // the frame the slot holds (0: none)
    bool        g_aSlotReading[FUH_RING] = { };   // the presenter is recording its read
    VkSemaphore g_aSlotReadSem[FUH_RING] = { };   // the presenter's queue's semaphore and value after its last read
    uint64_t    g_aSlotReadValue[FUH_RING] = { };
    // the 5-s line 'VR: Stats hostasync'
    std::chrono::steady_clock::time_point g_aWin;
    uint64_t g_aWinFrames = 0, g_aWinSlotWaits = 0, g_aWinFbSlot = 0, g_aWinFbPost = 0, g_aWinFbEye = 0, g_aDepthMax = 0, g_aDepthSum = 0;
    double   g_aWinSlotWaitMs = 0.0, g_aWinSlotWaitMax = 0.0, g_aWinCpuMs = 0.0;
    std::string g_aWinFbWhy;
    std::atomic<uint64_t> g_aShown { 0 }, g_aGone { 0 }, g_aOverlay { 0 }, g_aPlain { 0 }, g_aPresFail { 0 }, g_aFenceWaits { 0 }, g_aFenceWaitUs { 0 },
                          g_aFenceWaitMaxUs { 0 }, g_aNotYet { 0 }, g_aFinal { 0 };
    // 08/12 (asyncfix0812): the menu's colour by the fill thread's compose (d3d9.vrUpscalerHostAsyncColour), the frame's kept with its slot;
    // the 5-s line also when nothing is posted (the log 0016: every frame went to FSR 1 - the colour pass - and the line never came)
    bool     g_aColourWanted = true;
    bool     g_aColourNext = false;               // this frame's (the game's thread, before Begin)
    float    g_aColourNextV[2] = { 0.0f, 1.0f };
    bool     g_aSlotColourOn[FUH_RING] = { };     // (under g_aMutex)
    float    g_aSlotColour[FUH_RING][2] = { };
    uint64_t g_aWinBegins = 0, g_aWinSplit = 0, g_aWinColour = 0, g_aSplitLogs = 0;
    std::vector<std::pair<std::string, uint64_t>> g_aWinFbWhys;
    std::atomic<uint64_t> g_aShownColour { 0 }, g_aColourLost { 0 };
    // 09/12 (hostgpuwait0912, d3d9.vrUpscalerHostAsyncGpuWait / ...Depth): logs 0029 / 0032 - with the game's window in front the game took
    // ~88 % of the GPU and the host started 21-27 ms late, so its frames were reclaimed by the ring before the fill thread showed them (frozen
    // headset). After eye 1's submit (IN = F) a wait-only batch makes the game's queue wait ON THE GPU for OUT >= F - depth: the game's next
    // work (the rest of this frame, the next frame's scene) cannot run ahead of the host. The watch thread releases it from the CPU after
    // 500 ms (a dead host; 3 within 30 s = off), fail() releases what is still pending. The ring also keeps a done frame until the fill
    // thread has had one look at it (g_aFillChance), at most 25 ms (or while the fill thread is not running)
    bool     g_agwOn = true;
    uint32_t g_agwDepth = 1;
    uint64_t g_agwValue = 0;                      // the value the last wait-only batch waits for
    std::atomic<uint64_t> g_agwTop { 0 };         // the highest OUT value a submitted wait waits for (fail() releases up to it)
    VkTimelineSemaphoreSubmitInfo g_agwTimeline = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    VkPipelineStageFlags g_agwStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    uint64_t g_agwWinWaits = 0, g_agwWinFree = 0, g_agwWinFail = 0, g_agwFailLogs = 0;
    std::atomic<uint64_t> g_aFillChance { 0 };    // every host frame <= it the fill thread has seen done (one chance to show it)
    std::atomic<int64_t>  g_aFillPassUs { 0 };    // the fill thread's last pick (steady clock, us)
    uint64_t g_aWinUnseenWaits = 0, g_aWinUnseenClaimed = 0, g_aWinFillStale = 0;
    double   g_aWinUnseenMs = 0.0, g_aWinUnseenMax = 0.0;
    // 10/12 (hostasync1012, the async way WITHOUT the Frame Gen and WITHOUT the GPU wait). Logs 0029 (game window in front): depth_avg 2.93-2.99
    // (always 3 posts ahead of the host's OUT), slot_waits 243-312 of 266-330 frames (the game already spinning in Begin when OUT(F-3) came),
    // shown 2-12 of 266-330, not_yet 330-358 of ~360 slots: Begin claimed the slot of F-3 the very instant the host finished it, so the fill
    // thread (one look per headset slot) almost never saw a done host frame = the frozen headset; same session with another window in front
    // (host fast, depth 1.9) shown 198-268. The guard below (hostgpuwait0912's, now its own key) keeps the NEWEST done host frame for the fill
    // thread's one look (a newer done frame frees it at once: the fill thread shows the newest anyway); the game posts at most `depth` frames
    // ahead (a CPU check, never a GPU wait); the give-up to FSR 1 after `slotWait` ms
    bool     g_aKeep = true;                      // d3d9.vrUpscalerHostAsyncKeep
    uint32_t g_aDepthCap = FUH_RING;              // d3d9.vrUpscalerHostAsyncDepth (1..3)
    double   g_aSlotWaitMs = 12.0;                // d3d9.vrUpscalerHostAsyncSlotWaitMs (MODWVR's 12)
    std::atomic<int64_t>  g_aPostUs[FUH_RING] = { };   // each slot's post (steady clock, us), read by the fill thread
    std::atomic<uint64_t> g_aSlotsHost { 0 }, g_aSlotsFb { 0 }, g_aSlotsRep { 0 }, g_aGoneUnseen { 0 }, g_aShowN { 0 }, g_aShowUs { 0 }, g_aShowMaxUs { 0 };
    std::atomic<uint64_t> g_aShowHist[6] = { };   // post -> shown: <30, <45, <60, <80, <110, >=110 ms
    std::atomic<double>   g_aLastShowMs { 0.0 };
    uint64_t g_aWinKeepNewer = 0, g_aWinDepthWaits = 0;

    // 08/12 (fgfix0812, measurement only, d3d9.vrUpscalerHostGpuTimes): GPU timestamps on the game's queue around each eye's round trip
    // to the host: T0 before the input copies (after the game's own FSR input passes), T1 after them (IN signalled), T2 when the copy-back
    // command buffer starts (= after its wait for the host's OUT), T3 after the copy back. Read later without waiting (the same eye and
    // caller slot's next use). Line 'VR: Stats hostgpu' with the host's 5-s line.
    struct {
      PFN_vkCreateQueryPool     CreateQueryPool = nullptr;
      PFN_vkCmdResetQueryPool   CmdResetQueryPool = nullptr;
      PFN_vkCmdWriteTimestamp   CmdWriteTimestamp = nullptr;
      PFN_vkGetQueryPoolResults GetQueryPoolResults = nullptr;
    } vkq;
    bool        g_tsOn = true, g_tsTried = false, g_tsOk = false;
    VkQueryPool g_tsPool = VK_NULL_HANDLE;
    double      g_tsPeriodNs = 1.0;
    bool        g_tsPending[2][8] = { };
    struct TsWin { uint64_t n = 0, lost = 0; double inMs = 0.0, gapMs = 0.0, gapMax = 0.0, outMs = 0.0, allMs = 0.0; };
    TsWin       g_tsWin[2];

    bool tsReady() {
      if (g_tsTried)
        return g_tsOk;

      g_tsTried = true;

      if (!g_tsOn)
        return false;

      vkq.CreateQueryPool     = reinterpret_cast<PFN_vkCreateQueryPool>(vkx.getDeviceProcAddr(g_device, "vkCreateQueryPool"));
      vkq.CmdResetQueryPool   = reinterpret_cast<PFN_vkCmdResetQueryPool>(vkx.getDeviceProcAddr(g_device, "vkCmdResetQueryPool"));
      vkq.CmdWriteTimestamp   = reinterpret_cast<PFN_vkCmdWriteTimestamp>(vkx.getDeviceProcAddr(g_device, "vkCmdWriteTimestamp"));
      vkq.GetQueryPoolResults = reinterpret_cast<PFN_vkGetQueryPoolResults>(vkx.getDeviceProcAddr(g_device, "vkGetQueryPoolResults"));
      VkPhysicalDeviceProperties2 props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
      vkx.GetPhysicalDeviceProperties2(g_physical, &props);
      g_tsPeriodNs = double(props.properties.limits.timestampPeriod);

      if (!vkq.CreateQueryPool || !vkq.CmdResetQueryPool || !vkq.CmdWriteTimestamp || !vkq.GetQueryPoolResults
       || !props.properties.limits.timestampComputeAndGraphics || g_tsPeriodNs <= 0.0) {
        Logger::warn("VR: Upscaler host GPU times (fgfix0812): no timestamps on this queue - 'VR: Stats hostgpu' not written");
        return false;
      }

      VkQueryPoolCreateInfo info = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
      info.queryType  = VK_QUERY_TYPE_TIMESTAMP;
      info.queryCount = 2 * 8 * 4;

      if (vkq.CreateQueryPool(g_device, &info, nullptr, &g_tsPool) != VK_SUCCESS) {
        Logger::warn("VR: Upscaler host GPU times (fgfix0812): the query pool could not be made - 'VR: Stats hostgpu' not written");
        return false;
      }

      g_tsOk = true;
      Logger::info(str::format("VR: Upscaler host GPU times (fgfix0812, d3d9.vrUpscalerHostGpuTimes): timestamps on the game's queue around each eye's ",
        "round trip (inputs copied | waiting for the host's result | result copied back), tick ", g_tsPeriodNs, " ns; line 'VR: Stats hostgpu'"));
      return true;
    }

    // the eye and caller slot's last timestamps (if done), into the window
    void tsCollect(uint32_t eye, uint32_t slot) {
      if (!g_tsPending[eye][slot])
        return;

      g_tsPending[eye][slot] = false;
      uint64_t data[8] = { };   // (value, availability) x 4
      vkq.GetQueryPoolResults(g_device, g_tsPool, (eye * 8 + slot) * 4, 4, sizeof(data), data, 2 * sizeof(uint64_t),
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
      TsWin& w = g_tsWin[eye];

      if (!data[1] || !data[3] || !data[5] || !data[7] || data[2] < data[0] || data[4] < data[2] || data[6] < data[4]) {
        w.lost++;
        return;
      }

      const double k = g_tsPeriodNs * 1e-6;
      const double gap = double(data[4] - data[2]) * k;
      w.n++;
      w.inMs  += double(data[2] - data[0]) * k;
      w.gapMs += gap;
      w.gapMax = std::max(w.gapMax, gap);
      w.outMs += double(data[6] - data[4]) * k;
      w.allMs += double(data[6] - data[0]) * k;
    }

    std::string tsLine(double secs) {
      std::string text = str::format("VR: Stats hostgpu: win=", secs, " on=", g_tsOk ? 1 : 0);

      for (uint32_t e = 0; e < 2; e++) {
        TsWin& w = g_tsWin[e];
        const double n = w.n ? double(w.n) : 1.0;
        const char* x = e ? "_r" : "_l";
        text += str::format(" n", x, "=", w.n, " lost", x, "=", w.lost, " in_ms", x, "=", w.inMs / n, " wait_ms", x, "=", w.gapMs / n,
          " wait_ms_max", x, "=", w.gapMax, " out_ms", x, "=", w.outMs / n, " all_ms", x, "=", w.allMs / n);
        w = TsWin();
      }

      const double hostEye = g_block ? double(g_block->statGpuMsAvg) : 0.0;
      text += str::format(" host_gpu_ms=", hostEye, " window_pct=", g_tRw && g_tRh ? 100.0 * double(g_lastWin[2]) * double(g_lastWin[3]) / (double(g_tRw) * double(g_tRh)) : 0.0);
      return text;
    }

    void watchThread() {
      uint64_t timedFrame = 0;
      while (g_watchRun.load()) {
        uint64_t f = g_waitFrame.load();
        if (f) {
          uint64_t out = 0;
          vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out);
          int64_t waited = nowUs() - g_waitPostedUs.load();
          if (out >= f) {
            if (timedFrame != f) {
              timedFrame = f;
              uint64_t us = uint64_t(std::max<int64_t>(0, waited));
              g_twN++; g_twSumUs += us;
              uint64_t m = g_twMaxUs.load();
              while (us > m && !g_twMaxUs.compare_exchange_weak(m, us)) { }
            }
          } else if (waited > 500000) {   // 05/12 stage 1c: 150 -> 500 ms (a game / GPU hitch is not a dead host)
            VkSemaphoreSignalInfo sig = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
            sig.semaphore = g_fenceOut;
            sig.value = f;
            vkx.SignalSemaphore(g_device, &sig);
            g_released++;
          }
        }
        Sleep(2);
      }
    }
    // 05/12 fix (log 18:07: posting stopped after 5 frames for good): when the last post happened, and the stall report
    std::chrono::steady_clock::time_point g_lastPostAt;
    bool     g_stallReported = false;
    double   g_winSubmitMs = 0.0;

    void addressSpace(uint32_t& freeMb, uint32_t& largestMb) {
      MEMORY_BASIC_INFORMATION info = { };
      uintptr_t at = 0x10000;
      uint64_t free = 0, largest = 0;

      while (at < 0xFFFF0000u && VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof(info)) == sizeof(info)) {
        if (info.State == MEM_FREE) {
          free += info.RegionSize;
          largest = std::max<uint64_t>(largest, info.RegionSize);
        }

        uintptr_t next = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
        if (next <= at)
          break;
        at = next;
      }

      freeMb    = uint32_t(free >> 20);
      largestMb = uint32_t(largest >> 20);
    }

    std::string spaceText() {
      uint32_t f = 0, l = 0;
      addressSpace(f, l);
      return str::format(f, " MB of the 32-bit address space free, the largest block ", l, " MB");
    }

    void fail(const std::string& why) {
      if (g_state == State::Failed)
        return;

      g_state = State::Failed;
      g_tWhy = why;

      // 09/12 (hostgpuwait0912): the game's queue may wait on the GPU for an OUT the host will never signal now: released from the CPU
      if (const uint64_t top = g_agwTop.load(); top && g_device && g_fenceOut && vkx.GetSemaphoreCounterValue && vkx.SignalSemaphore) {
        uint64_t out = 0;
        if (vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out) == VK_SUCCESS && out < top) {
          VkSemaphoreSignalInfo sig = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
          sig.semaphore = g_fenceOut;
          sig.value = top;
          VkResult r = vkx.SignalSemaphore(g_device, &sig);
          Logger::warn(str::format("VR: Upscaler host async GPU wait (hostgpuwait0912): the game's queue's wait for the host's OUT ", top,
            " released from the CPU as the host goes off (OUT was ", out, "; result ", int(r), ")"));
        }
      }

      if (g_tKind)
        Logger::info("VR: Image path now: FSR 1 (the external upscaler is OFF for the session; the temporal start settings: no MSAA, drawn smaller)");
      Logger::warn(str::format("VR: Upscaler host: OFF for this session: ", why, g_tKind
        ? " (the eyes go to FSR 1 for the rest of the session, with the temporal way's start settings - no MSAA, drawn smaller - so blurrier and more jagged than the usual FSR 1 + MSAA; restart the game)"
        : " (the eyes stay on FSR 1 as before)"));

      // the host is closed with its job; what it shares stays valid in our device until the game ends
      if (g_job) {
        CloseHandle(g_job);
        g_job = nullptr;
      }
    }

    template<typename T>
    bool loadDevice(T& fn, const char* name) {
      fn = reinterpret_cast<T>(vkx.getDeviceProcAddr(g_device, name));
      return fn != nullptr;
    }

    std::wstring ourFolder() {
      HMODULE self = nullptr;
      wchar_t path[MAX_PATH * 2] = { };

      if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&vrUpscalerHostMode), &self) || !GetModuleFileNameW(self, path, MAX_PATH * 2))
        return std::wstring();

      std::wstring p = path;
      size_t cut = p.find_last_of(L"\\/");
      return cut == std::wstring::npos ? std::wstring(L".") : p.substr(0, cut);
    }

    std::string narrow(const std::wstring& w) {
      std::string s;
      for (wchar_t c : w)
        s.push_back(c < 128 ? char(c) : '?');
      return s;
    }

    // DXVK's device, our command pool, the functions the import needs (the device must have VK_KHR_external_memory_win32 and
    // VK_KHR_external_semaphore_win32 on: DXVK turns them on when the driver has them)
    bool setUpVulkan(IDirect3DDevice9* device) {
      Com<ID3D9VkInteropDevice> interop;

      if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice), reinterpret_cast<void**>(&interop)))) {
        fail("the device has no Vulkan interop");
        return false;
      }

      interop->GetVulkanHandles(&g_instance, &g_physical, &g_device);
      uint32_t queueIndex = 0;
      interop->GetSubmissionQueue(&g_queue, &queueIndex, &g_family);

      HMODULE loader = GetModuleHandleA("vulkan-1.dll");
      vkx.getDeviceProcAddr   = loader ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(reinterpret_cast<void*>(GetProcAddress(loader, "vkGetDeviceProcAddr"))) : nullptr;
      vkx.getInstanceProcAddr = loader ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(loader, "vkGetInstanceProcAddr"))) : nullptr;

      if (!vkx.getDeviceProcAddr || !vkx.getInstanceProcAddr || !g_device || !g_queue) {
        fail("the Vulkan loader or DXVK's device is not reachable");
        return false;
      }

      vkx.GetPhysicalDeviceProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(vkx.getInstanceProcAddr(g_instance, "vkGetPhysicalDeviceProperties2"));
      vkx.GetPhysicalDeviceMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(vkx.getInstanceProcAddr(g_instance, "vkGetPhysicalDeviceMemoryProperties"));

      bool ok = vkx.GetPhysicalDeviceProperties2 && vkx.GetPhysicalDeviceMemoryProperties;
#define VR_LOAD(name) ok = loadDevice(vkx.name, "vk" #name) && ok;
      VR_LOAD(CreateImage) VR_LOAD(GetImageMemoryRequirements) VR_LOAD(AllocateMemory) VR_LOAD(BindImageMemory)
      VR_LOAD(CreateSemaphore) VR_LOAD(GetSemaphoreCounterValue) VR_LOAD(SignalSemaphore) VR_LOAD(CreateCommandPool) VR_LOAD(AllocateCommandBuffers)
      VR_LOAD(BeginCommandBuffer) VR_LOAD(EndCommandBuffer) VR_LOAD(ResetCommandBuffer) VR_LOAD(CmdPipelineBarrier)
      VR_LOAD(CmdBlitImage) VR_LOAD(QueueSubmit) VR_LOAD(CreateFence) VR_LOAD(GetFenceStatus) VR_LOAD(ResetFences)
#undef VR_LOAD

      if (!ok) {
        fail("Vulkan functions missing");
        return false;
      }

      // only there when DXVK turned the extensions on
      vkx.GetMemoryWin32HandlePropertiesKHR = reinterpret_cast<PFN_vkGetMemoryWin32HandlePropertiesKHR>(vkx.getDeviceProcAddr(g_device, "vkGetMemoryWin32HandlePropertiesKHR"));
      vkx.ImportSemaphoreWin32HandleKHR = reinterpret_cast<PFN_vkImportSemaphoreWin32HandleKHR>(vkx.getDeviceProcAddr(g_device, "vkImportSemaphoreWin32HandleKHR"));

      if (!vkx.GetMemoryWin32HandlePropertiesKHR || !vkx.ImportSemaphoreWin32HandleKHR) {
        fail("DXVK's Vulkan device has no VK_KHR_external_memory_win32 / VK_KHR_external_semaphore_win32");
        return false;
      }

      VkCommandPoolCreateInfo poolInfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
      poolInfo.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
      poolInfo.queueFamilyIndex = g_family;

      VkCommandBufferAllocateInfo alloc = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
      alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      alloc.commandBufferCount = FUH_RING;

      if (vkx.CreateCommandPool(g_device, &poolInfo, nullptr, &g_pool) != VK_SUCCESS
       || (alloc.commandPool = g_pool, vkx.AllocateCommandBuffers(g_device, &alloc, g_cmd) != VK_SUCCESS)) {
        fail("no command pool / buffers");
        return false;
      }

      VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };

      for (uint32_t s = 0; s < FUH_RING; s++) {
        if (vkx.CreateFence(g_device, &fenceInfo, nullptr, &g_cmdFence[s]) != VK_SUCCESS) {
          fail("no fence");
          return false;
        }
      }

      return true;
    }

    bool startHost(uint32_t outW, uint32_t outH) {
      g_outW = outW;
      g_outH = outH;
      g_renderW = g_tKind ? g_tRw : std::max(64u, uint32_t(std::lround(float(outW) / g_ratio)));
      g_renderH = g_tKind ? g_tRh : std::max(64u, uint32_t(std::lround(float(outH) / g_ratio)));

      VkPhysicalDeviceIDProperties ids = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
      VkPhysicalDeviceProperties2 props = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &ids };
      vkx.GetPhysicalDeviceProperties2(g_physical, &props);

      if (!ids.deviceLUIDValid) {
        fail("the GPU has no LUID (the host could not find the same adapter)");
        return false;
      }

      std::wstring folder = ourFolder() + L"\\fnvvr\\upscaler";
      std::wstring exe = folder + L"\\fnvvr_upscaler_host.exe";

      if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        fail(str::format("the host is not installed (", narrow(exe), ")"));
        return false;
      }

      DWORD pid = GetCurrentProcessId();
      std::wstring id = std::to_wstring(pid);
      // 08/12 (edges0812): the block + each eye's camera after it (an older host maps only the block)
      const uint32_t mapBytes = FUH_BLOCK_SIZE + uint32_t(sizeof(FuhCamExt));
      g_map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, mapBytes, (std::wstring(FUH_BLOCK_PREFIX) + id).c_str());
      g_post = CreateEventW(nullptr, FALSE, FALSE, (std::wstring(FUH_POST_PREFIX) + id).c_str());
      g_stateEv = CreateEventW(nullptr, FALSE, FALSE, (std::wstring(FUH_STATE_PREFIX) + id).c_str());
      g_block = g_map ? static_cast<FuhBlock*>(MapViewOfFile(g_map, FILE_MAP_ALL_ACCESS, 0, 0, mapBytes)) : nullptr;

      if (!g_block || !g_post || !g_stateEv) {
        fail(str::format("the shared block / events could not be made (", GetLastError(), ")"));
        return false;
      }

      std::memset(g_block, 0, mapBytes);
      g_camExt = reinterpret_cast<FuhCamExt*>(reinterpret_cast<char*>(g_block) + FUH_BLOCK_SIZE);
      g_block->magic = FUH_MAGIC;
      g_block->version = FUH_PROTOCOL_VERSION;
      g_block->size = FUH_BLOCK_SIZE;
      g_block->clientPid = pid;
      std::memcpy(&g_block->adapterLuidLow, ids.deviceLUID, 4);
      std::memcpy(&g_block->adapterLuidHigh, ids.deviceLUID + 4, 4);
      g_block->requestedUpscaler = g_tKind ? g_tUpscaler : FUH_UPSCALER_COPY;
      // (the block's: 0 native AA, 1 Quality, 2 Balanced, 3 Performance; ours: 0 1.5, 1 1.7, 2 2.0, 3 1.0 native AA, 4 1.3 = DLSS's Quality preset)
      g_block->quality = g_tQuality == 3 ? 0u : g_tQuality == 4 ? 1u : g_tQuality + 1;
      g_block->inputFlags = (g_tDebugView ? FUH_INPUT_DEBUG_VIEW : 0u) | (g_tComputeQueue ? FUH_INPUT_COMPUTE_QUEUE : 0u)
                          | (g_tKind == 3 ? FUH_INPUT_PREFER_FSR3 : 0u)    // 05/12 round 5: FSR 3.1 through the host
                          | (g_aWanted ? FUH_INPUT_ASYNC : 0u);            // 08/12 (hostasync0812): an older host ignores it
      g_block->renderW = g_renderW;
      g_block->renderH = g_renderH;
      g_block->outW = g_outW;
      g_block->outH = g_outH;
      g_block->eyeCount = FUH_EYES;
      g_block->ringSize = FUH_RING;
      g_block->configGeneration = 1;
      if (g_edgesOn) {   // 08/12 (fsr4-0812): the windowed mode's edge pass
        g_block->reserved[0] = FUH_EDGE_MAGIC;
        std::memcpy(&g_block->reserved[1], &g_edgeSharpen, 4);
      }
      g_block->reserved[23] = FUH_CAM_MAGIC;              // 08/12 (edges0812): the cameras follow the block
      g_block->reserved[24] = g_edgesDepth ? 1u : 0u;     // the edges steadied by depth + camera (1) or by the motion vectors (0)
      if (g_queuePrio >= 0) {                             // 08/12 (hostslow0812): the queue priority asked (else the host's own)
        g_block->reserved[29] = FUH_QPRIO_MAGIC;
        g_block->reserved[30] = g_queuePrio > 0 ? 100u : 0u;
      }
      g_block->reserved[31] = FUH_TIMES_MAGIC;            // 08/12 (hostslow0812): each post's times sent

      g_job = CreateJobObjectW(nullptr, nullptr);
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = { };
      limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;

      if (!g_job || !SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        fail(str::format("the job object for the host could not be made (", GetLastError(), ")"));
        return false;
      }

      std::wstring cmd = L"\"" + exe + L"\" " + std::to_wstring(pid) + L" \"" + folder + L"\"";
      std::vector<wchar_t> line(cmd.begin(), cmd.end());
      line.push_back(0);
      STARTUPINFOW si = { sizeof(si) };
      PROCESS_INFORMATION pi = { };

      if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, folder.c_str(), &si, &pi)) {
        fail(str::format("the host did not start (error ", GetLastError(), ")"));
        return false;
      }

      if (!AssignProcessToJobObject(g_job, pi.hProcess)) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        fail(str::format("the host could not be put in its job (error ", GetLastError(), ")"));
        return false;
      }

      ResumeThread(pi.hThread);
      CloseHandle(pi.hThread);
      g_process = pi.hProcess;
      g_startedAt = std::chrono::steady_clock::now();
      g_state = State::Starting;
      Logger::info(str::format("VR: Upscaler host: started (pid ", pi.dwProcessId, ", ", narrow(exe), "), round trip only (stage 0, the picture not changed): eyes ",
        g_renderW, "x", g_renderH, " -> ", g_outW, "x", g_outH, " (1/", g_ratio, " a side), ", FUH_RING, " slots; ", spaceText()));
      return true;
    }

    HANDLE fromHost(uint64_t value) {
      HANDLE out = nullptr;

      if (!value || !DuplicateHandle(g_process, reinterpret_cast<HANDLE>(uintptr_t(value)), GetCurrentProcess(), &out, 0, FALSE, DUPLICATE_SAME_ACCESS))
        return nullptr;

      return out;
    }

    bool importPicture(Shared& p, const FuhPicture& desc, VkImageUsageFlags usage, uint32_t& memTypes, VkPhysicalDeviceMemoryProperties& mem) {
      HANDLE nt = fromHost(desc.hostHandle);

      if (!nt)
        return false;

      VkExternalMemoryImageCreateInfo ext = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
      ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
      VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ext };
      info.imageType = VK_IMAGE_TYPE_2D;
      info.format = VkFormat(desc.vkFormat);
      info.extent = { desc.width, desc.height, 1 };
      info.mipLevels = 1;
      info.arrayLayers = 1;
      info.samples = VK_SAMPLE_COUNT_1_BIT;
      info.tiling = VK_IMAGE_TILING_OPTIMAL;
      info.usage = usage;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      bool ok = vkx.CreateImage(g_device, &info, nullptr, &p.image) == VK_SUCCESS;

      if (ok) {
        VkMemoryWin32HandlePropertiesKHR hp = { VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR };
        VkResult hr = vkx.GetMemoryWin32HandlePropertiesKHR(g_device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, nt, &hp);
        VkMemoryRequirements req = { };
        vkx.GetImageMemoryRequirements(g_device, p.image, &req);
        uint32_t bits = req.memoryTypeBits & (hr == VK_SUCCESS ? hp.memoryTypeBits : ~0u), type = UINT32_MAX;
        memTypes = bits;

        for (uint32_t i = 0; i < mem.memoryTypeCount && type == UINT32_MAX; i++)
          if ((bits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            type = i;
        for (uint32_t i = 0; i < mem.memoryTypeCount && type == UINT32_MAX; i++)
          if (bits & (1u << i))
            type = i;

        VkMemoryDedicatedAllocateInfo dedicated = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
        dedicated.image = p.image;
        VkImportMemoryWin32HandleInfoKHR import = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &dedicated };
        import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
        import.handle = nt;
        VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import };
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = type;
        ok = type != UINT32_MAX && vkx.AllocateMemory(g_device, &alloc, nullptr, &p.memory) == VK_SUCCESS
          && vkx.BindImageMemory(g_device, p.image, p.memory, 0) == VK_SUCCESS;
      }

      CloseHandle(nt);   // (an NT handle import does not take it)
      p.width = desc.width;
      p.height = desc.height;
      return ok;
    }

    bool importFence(VkSemaphore& s, uint64_t value) {
      HANDLE nt = fromHost(value);

      if (!nt)
        return false;

      VkSemaphoreTypeCreateInfo type = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
      type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
      VkSemaphoreCreateInfo info = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type };
      bool ok = vkx.CreateSemaphore(g_device, &info, nullptr, &s) == VK_SUCCESS;

      if (ok) {
        VkImportSemaphoreWin32HandleInfoKHR import = { VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR };
        import.semaphore = s;
        import.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
        import.handle = nt;
        ok = vkx.ImportSemaphoreWin32HandleKHR(g_device, &import) == VK_SUCCESS;
      }

      CloseHandle(nt);
      return ok;
    }

    // the host said ready: every picture and fence into DXVK's device (once, on the game's thread)
    bool importAll() {
      uint32_t before = 0, beforeLargest = 0;
      addressSpace(before, beforeLargest);
      auto t0 = std::chrono::steady_clock::now();
      VkPhysicalDeviceMemoryProperties mem = { };
      vkx.GetPhysicalDeviceMemoryProperties(g_physical, &mem);
      uint32_t types = 0;
      static const char* names[FUH_PIC_COUNT] = { "colour", "depth", "motion", "reactive", "output" };

      // 08/12 (hostasync0812): with the async way the outputs are also SAMPLED (the presenter composes our panels over them in a shader); a
      // driver that refuses it keeps the same-frame way
      g_aSampled = g_aWanted && g_aAnswered;

      for (uint32_t s = 0; s < FUH_RING; s++) {
        for (uint32_t e = 0; e < FUH_EYES; e++) {
          for (uint32_t k = 0; k < FUH_PIC_COUNT; k++) {
            VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

            if (g_aSampled && k == FUH_PIC_OUTPUT) {
              if (importPicture(g_pic[s][e][k], g_block->pic[s][e][k], usage | VK_IMAGE_USAGE_SAMPLED_BIT, types, mem))
                continue;
              Logger::warn("VR: Upscaler host async (hostasync0812): the host's output could not be imported as a texture: the same-frame way stays");
              g_aSampled = false;
              g_pic[s][e][k] = Shared();   // (a failed import holds nothing usable; its leftovers are left)
            }

            if (!importPicture(g_pic[s][e][k], g_block->pic[s][e][k], usage, types, mem)) {
              fail(str::format("the host's ", names[k], " picture (slot ", s, ", eye ", e, ", ", g_block->pic[s][e][k].width, "x",
                g_block->pic[s][e][k].height, ", Vulkan format ", g_block->pic[s][e][k].vkFormat, ") could not be imported into DXVK's device"));
              return false;
            }
          }
        }
      }

      if (!importFence(g_fenceIn, g_block->fenceIn) || !importFence(g_fenceOut, g_block->fenceOut) || !importFence(g_fenceConsumed, g_block->fenceConsumed)) {
        fail("the host's fences could not be imported as timeline semaphores");
        return false;
      }

      uint32_t after = 0, afterLargest = 0;
      addressSpace(after, afterLargest);
      Logger::info(str::format("VR: Upscaler host: ready (host pid ", g_block->hostPid, ", ", g_block->hostBits, "-bit, '", g_block->upscalerName, "'): ",
        FUH_RING * FUH_EYES * FUH_PIC_COUNT, " shared pictures and 3 fences imported into DXVK's device in ",
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), " ms; the 32-bit address space ", before, " -> ", after,
        " MB free, the largest block ", beforeLargest, " -> ", afterLargest, " MB (memory types 0x", std::hex, types, std::dec, ")"));
      return true;
    }

    void barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, uint32_t srcFamily, uint32_t dstFamily,
                 VkAccessFlags srcAccess, VkAccessFlags dstAccess) {
      VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
      b.srcAccessMask = srcAccess;
      b.dstAccessMask = dstAccess;
      b.oldLayout = from;
      b.newLayout = to;
      b.srcQueueFamilyIndex = srcFamily;
      b.dstQueueFamilyIndex = dstFamily;
      b.image = image;
      b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
      vkx.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    // one eye's finished picture into the slot's shared colour (scaled to the render size, as an upscaler's input will be)
    void recordEye(VkCommandBuffer cmd, uint32_t slot, uint32_t eye, VkImage src, VkImageLayout srcLayout, VkExtent3D srcExtent) {
      VkImage dst = g_pic[slot][eye][FUH_PIC_COLOUR].image;
      barrier(cmd, src, srcLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
      barrier(cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_EXTERNAL, g_family,
        0, VK_ACCESS_TRANSFER_WRITE_BIT);
      VkImageBlit blit = { };
      blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      blit.srcOffsets[1] = { int32_t(srcExtent.width), int32_t(srcExtent.height), 1 };
      blit.dstOffsets[1] = { int32_t(g_pic[slot][eye][FUH_PIC_COLOUR].width), int32_t(g_pic[slot][eye][FUH_PIC_COLOUR].height), 1 };
      vkx.CmdBlitImage(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
      barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, g_family, VK_QUEUE_FAMILY_EXTERNAL,
        VK_ACCESS_TRANSFER_WRITE_BIT, 0);
      barrier(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, srcLayout, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    }

    void logWindow(bool force) {
      auto now = std::chrono::steady_clock::now();

      if (!force && std::chrono::duration<double>(now - g_winStart).count() < 5.0)
        return;

      double secs = std::chrono::duration<double>(now - g_winStart).count();
      g_winStart = now;
      Logger::info(str::format("VR: Upscaler host over ", secs, " s: ", g_winPosted, " frames posted, ", g_winThrough, " came back (both eyes), ",
        g_winBusy, " not posted (the slot still in use), ", g_winOdd, " eyes out of order | back ", g_winLatN ? g_winLatMs / double(g_winLatN) : 0.0,
        " ms after the post on average (max ", g_winLatMax, ", seen from the game's next frames) | the host's GPU ",
        g_block ? g_block->statGpuMsAvg : 0.0f, " ms avg, ", g_block ? g_block->statGpuMsMax : 0.0f, " max (session), ",
        g_block ? g_block->statFrames : 0, " frames, ", g_block ? g_block->statSkipped : 0, " skipped | the game's thread ",
        g_winPosted ? g_winSubmitMs / double(g_winPosted) : 0.0, " ms per post (flush + submit) | ", spaceText(),
        g_sameFrame ? str::format(" | SAME FRAME (the game's GPU waits): the result seen by our thread ", g_twN.load() ? double(g_twSumUs.load()) / 1000.0 / double(g_twN.load()) : 0.0,
          " ms after the post on average (max ", double(g_twMaxUs.load()) / 1000.0, "), ", g_released.load(), " waits released from the CPU") : std::string()));
      g_twN = 0; g_twSumUs = 0; g_twMaxUs = 0;
      g_winPosted = g_winThrough = g_winBusy = g_winOdd = 0;
      g_winLatMs = g_winLatMax = 0.0;
      g_winLatN = 0;
      g_winSubmitMs = 0.0;
    }

    // what came back since the last look (never waits)
    void watch() {
      if (g_sameFrame && g_released.load() > 0) {
        g_watchRun = false;
        fail(str::format(g_released.load(), " of the game's GPU waits for the host were released from the CPU after 150 ms (the host did not answer)"));
        return;
      }

      uint64_t out = 0;

      if (vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out) != VK_SUCCESS) {
        fail("the host's 'out' fence cannot be read");
        return;
      }

      auto now = std::chrono::steady_clock::now();

      if (out > g_throughSeen) {
        for (uint32_t s = 0; s < FUH_RING; s++) {
          if (g_postedFrame[s] > g_throughSeen && g_postedFrame[s] <= out) {
            double ms = std::chrono::duration<double, std::milli>(now - g_postedAt[s]).count();
            g_winLatMs += ms;
            g_winLatMax = std::max(g_winLatMax, ms);
            g_winLatN++;
            g_winThrough++;
          }
        }

        g_throughSeen = out;
        g_lastProgress = now;
      }

      // the watchdog: posted frames and no progress for 2 s, or the host gone
      if (g_posted > out && std::chrono::duration<double>(now - g_lastProgress).count() > 2.0) {
        fail(str::format("the host finished nothing for 2 s (", out, " done of ", g_posted, " posted; its state ", g_block->state, ": ", g_block->status, ")"));
        return;
      }

      if (g_process && WaitForSingleObject(g_process, 0) == WAIT_OBJECT_0) {
        DWORD code = 0;
        GetExitCodeProcess(g_process, &code);
        fail(str::format("the host exited (code ", code, "; see fnvvr\\upscaler\\fnvvr_upscaler_host.log)"));
      }
    }

  }


  // ---- 05/12 stage 1 ---------------------------------------------------------------------------------------------------------------

  // 05/12 quality round: ask the host for an async compute queue (d3d9.vrUpscalerHostComputeQueue)
  void vrUpscalerHostSetGpuTimes(bool on) {
    g_tsOn = on;
  }


  void vrUpscalerHostSetComputeQueue(bool on) {
    g_tComputeQueue = on;
    Logger::info(str::format("VR: Upscaler host: its FSR asked on ", on ? "an async COMPUTE queue (a test: the self-tests gave the same picture, the cost not proven lower)" : "the direct queue (as before)",
      " (d3d9.vrUpscalerHostComputeQueue; the host's log says which it made)"));
  }


  void vrUpscalerHostSetEdges(bool on, float sharpen) {
    g_edgesOn = on;
    g_edgeSharpen = std::clamp(sharpen, 0.0f, 1.0f);
    if (on)
      Logger::info(str::format("VR: Upscaler host: windowed mode (fsr4-0812, MODWVR's Fov Render through the external upscaler): the upscaler draws only the Fov Render",
        " window of each eye, the host's own edge pass the rest (its sharpening ", g_edgeSharpen, "); an older host draws the whole eye"));
  }


  // 08/12 (edges0812): the edges' steady pass by depth + camera (default) or by the motion vectors (the old way)
  void vrUpscalerHostSetQueuePriority(int32_t prio) {
    g_queuePrio = prio < 0 ? -1 : prio > 0 ? 100 : 0;
  }


  void vrUpscalerHostSetEdgesDepth(bool on) {
    g_edgesDepth = on;
    Logger::info(str::format("VR: Upscaler host: the edges' steady pass asked by ", on ? "DEPTH + the camera (MODWVR's psPeriA; d3d9.vrUpscalerHostEdgesDepth True)"
      : "the MOTION VECTORS (the old way; d3d9.vrUpscalerHostEdgesDepth False)", " - each eye's camera sent after the block either way; the host's log says which it runs"));
  }


  void vrUpscalerHostSetTemporal(uint32_t kind, uint32_t quality) {
    g_tKind = kind > 3 ? 0u : kind;   // 05/12 round 5: 3 = FSR 3.1 through the host
    g_tQuality = std::min(quality, 4u);   // 05/12 quality round: 3 = native AA 1.0, 4 = ultra quality 1.3
    g_tUpscaler = (g_tKind == 1 || g_tKind == 3) ? FUH_UPSCALER_FSR : g_tKind == 2 ? FUH_UPSCALER_DLSS : FUH_UPSCALER_COPY;

    if (g_tKind) {
      g_mode = 0;   // (the stage-0 round trip never runs with it)
      g_sameFrame = true;
      Logger::info(str::format("VR: Upscaler host: the VR menu's 'Upscaler externo (teste)' = ", g_tKind == 1 ? "FSR 4 (AMD)" : g_tKind == 3 ? "FSR 3.1 (AMD)" : "DLSS (NVIDIA)",
        ", ", g_tQuality == 0 ? "Quality 1.5" : g_tQuality == 1 ? "Balanced 1.7" : g_tQuality == 2 ? "Performance 2.0" : g_tQuality == 3 ? "Native AA 1.0" : "Ultra Quality 1.3",
        ": the eyes' temporal inputs (vr_fsr2, no FFX context in the game) go to the 64-bit host and its result is used in the SAME frame",
        " (the GPU waits for it; 150 ms without an answer = released from the CPU and FSR 1 again)"));
    }
  }


  void vrUpscalerHostSetDebugView(bool on) {
    g_tDebugView = on;
    if (on)
      Logger::info("VR: Upscaler host: DEBUG VIEW (d3d9.vrUpscalerHostDebugView): the upscaler draws its own debug view (motion vectors, depth, reactive, ...) instead of the picture");
  }


  uint32_t vrUpscalerHostTemporalKind() {
    return g_state == State::Failed ? 0u : g_tKind;
  }


  // 05/12 round 4: the external upscaler is drawing the eyes right now (read from the OpenXR fill thread: a plain read of the state)
  bool vrUpscalerHostTemporalActive() {
    return g_tKind != 0 && g_state == State::Running;
  }


  bool vrUpscalerHostTemporalReady(IDirect3DDevice9* device, uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh, std::string& why) {
    if (!g_tKind || g_state == State::Failed) {
      why = g_tWhy;
      return false;
    }

    if (g_state == State::Off) {
      g_tRw = rw; g_tRh = rh; g_tOw = ow; g_tOh = oh;
      if (!setUpVulkan(device) || !startHost(ow, oh)) {
        why = g_tWhy;
        return false;
      }
    }

    if (g_state == State::Starting) {
      uint32_t st = g_block->state;
      double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_startedAt).count();

      if (st == FUH_STATE_READY) {
        // 08/12 (hostasync0812): the host's answer to FUH_INPUT_ASYNC (an older host leaves reserved[19] at 0)
        g_aAnswered = g_aWanted && g_block->reserved[19] == FUH_ASYNC_MAGIC;
        if (!importAll())
          return false;
        g_aEngaged = g_aAnswered && g_aSampled && g_aPresenter.load();
        g_aWin = std::chrono::steady_clock::now();
        if (g_aWanted)
          Logger::info(str::format("VR: Upscaler host async (hostasync0812, d3d9.vrUpscalerHostAsync): ", g_aEngaged
            ? "ON - MODWVR's way: one post a frame with both eyes, the game never waits for the host (its slot checked on the CPU, up to 12 ms, else FSR 1 that frame), the OpenXR fill thread shows the host's output once it sees it done"
            : !g_aAnswered ? "OFF - this host does not answer it (an older host): the same-frame way (the game's GPU waits)"
            : !g_aSampled ? "OFF - the host's output cannot be read as a texture here: the same-frame way"
            : "OFF - the OpenXR fill thread has no queue of its own (d3d9.vrOpenXrOwnQueue) or its compose pass failed: the same-frame way",
            " | host queue priority ", g_block->reserved[20], " (0 normal, 100 high; d3d9.vrUpscalerHostQueuePriority ",
            g_queuePrio < 0 ? std::string("-1 = the host's own") : g_queuePrio > 0 ? std::string("HIGH asked") : std::string("NORMAL asked"),
            ") | each post's times to the host (hostslow0812): its [times] line, here host_post_in_ms / host_start_ms / host_span_ms / host_gap_ms"));
        if (g_aEngaged)   // 09/12 (hostgpuwait0912): the one start line
          Logger::info(str::format("VR: Upscaler host async GPU wait (hostgpuwait0912, d3d9.vrUpscalerHostAsyncGpuWait ", g_agwOn ? "True" : "False",
            ", d3d9.vrUpscalerHostAsyncGpuWaitDepth ", g_agwDepth, "): ", g_agwOn
            ? str::format("after each post (IN = F) the game's queue waits ON THE GPU for the host's OUT of F - ", g_agwDepth,
                " (released from the CPU after 500 ms); a done host frame is not reclaimed by the ring before the fill thread has looked at it (25 ms at most);",
                " the CPU's 12 ms give-up / FSR 1 only for a dead host; counters gw_* / unseen_* in 'VR: Stats hostasync'")
            : std::string("OFF - the game never waits for the host on the GPU (as hostasync0812)")));
        if (g_aEngaged)   // 10/12 (hostasync1012): the one start line
          Logger::info(str::format("VR: Upscaler host async keep (hostasync1012, d3d9.vrUpscalerHostAsyncKeep ", g_aKeep ? "True" : "False",
            ", d3d9.vrUpscalerHostAsyncDepth ", g_aDepthCap, ", d3d9.vrUpscalerHostAsyncSlotWaitMs ", g_aSlotWaitMs, "): ", g_aKeep
            ? "the ring never takes back the NEWEST host frame done before the fill thread has had one look at it (a newer done one or 25 ms frees it; logs 0029: the slot was taken the instant OUT came, 2-12 of 266-330 frames shown)"
            : "OFF - a done host frame is taken back by the ring at once (as hostasync0812)",
            str::format(" | the game posts at most ", g_aDepthCap, " frames ahead of the host's OUT (CPU check at eye 0, never a GPU wait), then FSR 1 for that frame after ",
              g_aSlotWaitMs, " ms | 'VR: Stats hostasync' slots_host / slots_fb / slots_rep / gone_unseen / keep_newer / post_show_ms")));
        g_state = State::Running;
        g_winStart = g_lastProgress = g_lastPostAt = g_tWin = std::chrono::steady_clock::now();
        g_watchRun = true;
        g_watchThread = std::thread(watchThread);
        g_watchThread.detach();
        Logger::info(str::format("VR: Upscaler host: the temporal upscaler is drawing the eyes: '", g_block->upscalerName, "', ", g_tRw, "x", g_tRh,
          " -> ", g_tOw, "x", g_tOh, " per eye"));
        Logger::info(str::format("VR: Image path now: EXTERNAL ", g_block->upscalerName, " (64-bit host) draws the eyes"));
        // 08/12 (fsr4-0812): what the host made (its FFX flags / version, whether it can draw a window)
        Logger::info(str::format("VR: Upscaler host: FFX create flags 0x", std::hex, g_block->reserved[10], ", dispatch flags 0x", g_block->reserved[11],
          ", upscaler version id 0x", g_block->reserved[12], std::dec, " (0 = an older host that does not say) | windowed upscaling ",
          g_block->reserved[8] == FUH_WINDOW_MAGIC ? "SUPPORTED" : "NOT supported by this host (the whole eye is upscaled)",
          g_edgesOn ? " | asked: yes" : " | asked: no"));
        // 08/12 (edges0812): the way the host's edges are steadied (its answer in reserved[25]; an older host leaves it 0)
        if (g_edgesOn)
          Logger::info(str::format("VR: Upscaler host edges (edges0812, d3d9.vrUpscalerHostEdgesDepth ", g_edgesDepth ? "True" : "False", "): the host steadies the edges by ",
            g_block->reserved[25] == 1 ? "DEPTH + the camera (MODWVR's psPeriA; each eye's camera sent after the block)"
            : g_block->reserved[25] == 2 ? "the MOTION VECTORS (the old way)" : "? (an older host: the motion vectors)"));
      } else if (st == FUH_STATE_FAILED) {
        fail(str::format("the host reports: ", g_block->status));
      } else if (WaitForSingleObject(g_process, 0) == WAIT_OBJECT_0) {
        fail("the host exited while starting (see fnvvr\\upscaler\\fnvvr_upscaler_host.log)");
      } else if (waited > 30.0) {
        fail(str::format("the host was not ready in 30 s (status: ", g_block->status, ")"));
      }

      if (g_state != State::Running) {
        why = g_tWhy;
        return false;
      }
    }

    // 05/12 stage 1c: a released wait is a late frame, not a dead host: logged, and only 3 within 30 s turn the upscaler off
    {
      static uint32_t seen = 0;
      static std::chrono::steady_clock::time_point times[3];
      uint32_t now = g_released.load();

      while (seen < now) {
        auto t = std::chrono::steady_clock::now();
        times[seen % 3] = t;
        seen++;
        uint64_t out = 0;
        vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out);
        Logger::warn(str::format("VR: Upscaler host: a result was late by over 500 ms (released from the CPU; that frame may show an old picture): #", seen,
          " this session; the host has done ", g_block->done, " of ", g_block->posted, ", its 'out' ", out, ", its state ", g_block->state));

        if (seen >= 3 && std::chrono::duration<double>(t - times[(seen - 3) % 3]).count() < 30.0) {
          g_watchRun = false;
          fail(str::format(seen, " results late by over 500 ms, 3 of them within 30 s (the host is not keeping up)"));
          why = g_tWhy;
          return false;
        }
      }

      // the host stopped working (nothing done for 2 s while eyes are posted)
      if (g_posted > g_block->done && std::chrono::duration<double>(std::chrono::steady_clock::now() - g_postedAt[g_posted % FUH_RING]).count() > 2.0) {
        g_watchRun = false;
        fail(str::format("the host has done nothing for 2 s (", g_block->done, " of ", g_posted, " posted; its state ", g_block->state, ": ", g_block->status, ")"));
        why = g_tWhy;
        return false;
      }
    }

    if (rw != g_tRw || rh != g_tRh || ow != g_tOw || oh != g_tOh) {
      fail(str::format("the eye's sizes changed (", rw, "x", rh, " -> ", ow, "x", oh, ", the host has ", g_tRw, "x", g_tRh, " -> ", g_tOw, "x", g_tOh,
        "); restart the game"));
      why = g_tWhy;
      return false;
    }

    if (g_process && WaitForSingleObject(g_process, 0) == WAIT_OBJECT_0) {
      fail("the host exited (see fnvvr\\upscaler\\fnvvr_upscaler_host.log)");
      why = g_tWhy;
      return false;
    }

    return g_state == State::Running;
  }


  VkCommandBuffer vrUpscalerHostTemporalEye(IDirect3DDevice9* device, uint32_t eye, uint32_t slot, VkCommandBuffer cmd, const VrHostEyeInputs& in) {
    if (g_state != State::Running || eye > 1 || slot >= 8) {
      vkx.EndCommandBuffer(cmd);
      return VK_NULL_HANDLE;
    }

    auto t0 = std::chrono::steady_clock::now();
    uint64_t post = ++g_tPost;
    uint32_t s = uint32_t(post % FUH_RING);

    // the host's slot free: the post that used it last is done (bounded wait; the release thread unblocks a stuck host)
    for (int tries = 0; tries < 200; tries++) {
      uint64_t out = 0;
      vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out);
      if (g_postedFrame[s] == 0 || out >= g_postedFrame[s])
        break;
      if (tries == 0)
        g_tWinWaitSlot++;
      Sleep(1);
    }

    // 08/12 (fgfix0812): T0 (the eye's last timestamps read first, if done)
    const bool ts = tsReady();
    const uint32_t q0 = (eye * 8 + slot) * 4;

    if (ts) {
      tsCollect(eye, slot);
      vkq.CmdResetQueryPool(cmd, g_tsPool, q0, 4);
      vkq.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_tsPool, q0);
    }

    // the inputs into the slot (each given to the host: queue family ownership released to it)
    struct Src { VkImage image; VkImageLayout layout; uint32_t pic; };
    const Src srcs[4] = { { in.colour, in.colourLayout, FUH_PIC_COLOUR }, { in.depth, in.depthLayout, FUH_PIC_DEPTH },
                          { in.motion, in.motionLayout, FUH_PIC_MOTION }, { in.reactive, in.reactiveLayout, FUH_PIC_REACTIVE } };

    for (const Src& src : srcs) {
      VkImage dst = g_pic[s][eye][src.pic].image;
      barrier(cmd, src.image, src.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
      barrier(cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_EXTERNAL, g_family, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
      VkImageBlit blit = { };
      blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      blit.srcOffsets[1] = { int32_t(in.rw), int32_t(in.rh), 1 };
      blit.dstOffsets[1] = { int32_t(in.rw), int32_t(in.rh), 1 };
      vkx.CmdBlitImage(cmd, src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
      barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, g_family, VK_QUEUE_FAMILY_EXTERNAL, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
      barrier(cmd, src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, src.layout, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
    }

    if (ts)   // 08/12 (fgfix0812): T1
      vkq.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_tsPool, q0 + 1);

    vkx.EndCommandBuffer(cmd);

    // submit it (after all the game has drawn so far), signal IN = post
    Com<ID3D9VkInteropDevice> interop;
    if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice), reinterpret_cast<void**>(&interop)))) {
      fail("the device has no Vulkan interop");
      return VK_NULL_HANDLE;
    }

    VkTimelineSemaphoreSubmitInfo timeline = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    timeline.signalSemaphoreValueCount = 1;
    timeline.pSignalSemaphoreValues = &post;
    VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &timeline };
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &g_fenceIn;
    interop->FlushRenderingCommands();
    interop->LockSubmissionQueue();
    VkResult r = vkx.QueueSubmit(g_queue, 1, &submit, VK_NULL_HANDLE);
    interop->ReleaseSubmissionQueue();

    if (r != VK_SUCCESS) {
      fail(str::format("the inputs' submission failed (", int(r), ")"));
      return VK_NULL_HANDLE;
    }

    // post this eye only (the other eye's parameters zero: the host skips it)
    FuhFrame& f = g_block->frames[s];
    std::memset(&f, 0, sizeof(f));
    f.frame = post;
    FuhEyeParams& p = f.eye[eye];
    p.jitterX = in.jitterX; p.jitterY = in.jitterY; p.mvScaleX = in.mvScaleX; p.mvScaleY = in.mvScaleY;
    p.nearZ = in.nearZ; p.farZ = in.farZ; p.fovY = in.fovY; p.frameMs = in.frameMs;
    p.renderW = in.rw; p.renderH = in.rh; p.outW = in.ow; p.outH = in.oh;
    p.reset = in.reset ? 1u : 0u; p.sharpness = in.sharpness;
    g_lastWin[0] = in.winX; g_lastWin[1] = in.winY; g_lastWin[2] = in.winW; g_lastWin[3] = in.winH;
    if (in.winW && in.winH) {   // 08/12 (fsr4-0812): the upscaled window (render pixels)
      p.flags = (in.winX & 0xFFFFu) | ((in.winY & 0xFFFFu) << 16);
      p.pad = (in.winW & 0xFFFFu) | ((in.winH & 0xFFFFu) << 16);
    }
    if (g_camExt) {   // 08/12 (edges0812): this eye's camera with the post (the other eye's entry not valid for it)
      fillCam(g_camExt->cam[s][eye], in, post);
      std::memset(&g_camExt->cam[s][eye ^ 1u], 0, sizeof(FuhEyeCam));
    }
    notePostTimes(s, post, 0);   // 08/12 (hostslow0812)
    MemoryBarrier();
    g_block->posted = post;
    g_waitPostedUs = nowUs();
    g_waitFrame = post;
    SetEvent(g_post);
    g_posted = post;
    g_postedFrame[s] = post;
    g_postedAt[s] = std::chrono::steady_clock::now();
    g_tEyePost[eye] = post;

    // the caller's next command buffer: the host's result into in.output
    if (!g_tCmd[eye][slot]) {
      VkCommandBufferAllocateInfo alloc = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
      alloc.commandPool = g_pool;
      alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      alloc.commandBufferCount = 1;
      if (vkx.AllocateCommandBuffers(g_device, &alloc, &g_tCmd[eye][slot]) != VK_SUCCESS) {
        fail("a command buffer could not be made");
        return VK_NULL_HANDLE;
      }
    }

    VkCommandBuffer next = g_tCmd[eye][slot];
    vkx.ResetCommandBuffer(next, 0);
    VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkx.BeginCommandBuffer(next, &begin);

    if (ts)   // 08/12 (fgfix0812): T2 (this command buffer starts after its wait for the host's OUT)
      vkq.CmdWriteTimestamp(next, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_tsPool, q0 + 2);

    VkImage res = g_pic[s][eye][FUH_PIC_OUTPUT].image;
    barrier(next, res, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_EXTERNAL, g_family, 0, VK_ACCESS_TRANSFER_READ_BIT);
    barrier(next, in.output, in.outputLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
      VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkImageBlit blit = { };
    blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    blit.srcOffsets[1] = { int32_t(in.ow), int32_t(in.oh), 1 };
    blit.dstOffsets[1] = { int32_t(in.ow), int32_t(in.oh), 1 };
    vkx.CmdBlitImage(next, res, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, in.output, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
    barrier(next, in.output, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
      VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
    barrier(next, res, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, g_family, VK_QUEUE_FAMILY_EXTERNAL, VK_ACCESS_TRANSFER_READ_BIT, 0);

    if (ts) {   // 08/12 (fgfix0812): T3
      vkq.CmdWriteTimestamp(next, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_tsPool, q0 + 3);
      g_tsPending[eye][slot] = true;
    }

    g_tWinEyes++;
    g_tWinPostMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    // the 5-s line
    auto now = std::chrono::steady_clock::now();
    double secs = std::chrono::duration<double>(now - g_tWin).count();
    if (secs >= 5.0) {
      uint64_t out = 0;
      vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out);
      Logger::info(str::format("VR: Upscaler host over ", secs, " s: '", g_block->upscalerName, "' ", g_tRw, "x", g_tRh, " -> ", g_tOw, "x", g_tOh,
        " | ", g_tWinEyes, " eyes posted, the host has done ", out, " of ", g_tPost, " | the host's GPU ", g_block->statGpuMsAvg, " ms avg per eye, ",
        g_block->statGpuMsMax, " max (session) | the result seen ", g_twN.load() ? double(g_twSumUs.load()) / 1000.0 / double(g_twN.load()) : 0.0,
        " ms after the post (max ", double(g_twMaxUs.load()) / 1000.0, "; the game's GPU waits for it), ", g_released.load(), " waits released | ",
        g_tWinWaitSlot, " posts waited for a slot | the game's thread ", g_tWinEyes ? g_tWinPostMs / double(g_tWinEyes) : 0.0, " ms per eye | ", spaceText()));
      if (g_tsOk)   // 08/12 (fgfix0812)
        Logger::info(tsLine(secs));
      if (g_edgesOn)   // 08/12 (fsr4-0812)
        Logger::info(str::format("VR: Upscaler host window: the last eye's window ", g_lastWin[2], "x", g_lastWin[3], " at ", g_lastWin[0], ",", g_lastWin[1],
          " of ", g_tRw, "x", g_tRh, " render px (", g_tRw && g_tRh ? 100.0 * double(g_lastWin[2]) * double(g_lastWin[3]) / (double(g_tRw) * double(g_tRh)) : 0.0,
          " % of the eye) | the host drew ", g_block->reserved[9], " eyes windowed so far, passed on ", g_block->reserved[13], " history resets | FFX create flags 0x",
          std::hex, g_block->reserved[10], " dispatch flags 0x", g_block->reserved[11], " version id 0x", g_block->reserved[12], std::dec,
          " | edges steadied by ", g_block->reserved[25] == 1 ? "DEPTH + camera" : g_block->reserved[25] == 2 ? "motion vectors" : "?", ": the last counted eye rejected ",
          g_block->reserved[26] / 100.0, " % of the history px, clamped ", g_block->reserved[27] / 100.0, " % of those used (", g_block->reserved[28], " eyes counted)"));
      // 05/12 stage 1b: the host's GPU per frame (both eyes) against a 72 Hz frame (13.9 ms): over 40 % = a warning, once a minute
      double perFrame = 2.0 * double(g_block->statGpuMsAvg);
      if (perFrame > 0.4 * 13.9 && std::chrono::duration<double>(now - g_tWarnedAt).count() > 60.0) {
        g_tWarnedAt = now;
        Logger::warn(str::format("VR: Upscaler host: the upscaler takes ", perFrame, " ms of GPU a frame (both eyes, ", g_tOw, "x", g_tOh,
          " each) = ", perFrame * 100.0 / 13.9, " % of a 72 Hz frame: for more FPS choose 'Upscaler externo: saida' = Automatica (smaller output) in the VR menu"));
      }

      g_tWin = now;
      g_tWinEyes = g_tWinWaitSlot = 0;
      g_tWinPostMs = 0.0;
      g_twN = 0; g_twSumUs = 0; g_twMaxUs = 0;
    }

    return next;
  }


  // ---- 08/12 (hostasync0812) -------------------------------------------------------------------------------------------------------

  void vrUpscalerHostSetAsync(bool on) {
    g_aWanted = on;
    Logger::info(str::format("VR: Upscaler host async (hostasync0812): d3d9.vrUpscalerHostAsync = ", on ? "True (MODWVR's way when the host and the OpenXR fill thread can)" : "False (the same-frame way, as before)"));
  }


  void vrUpscalerHostAsyncSetPresenter(bool ready) {
    g_aPresenter = ready;
  }


  // 09/12 (hostgpuwait0912): the keys (the line comes when the async way engages)
  void vrUpscalerHostSetAsyncGpuWait(bool on, int32_t depth) {
    g_agwOn = on;
    g_agwDepth = uint32_t(std::clamp<int32_t>(depth, 1, int32_t(FUH_RING)));
  }


  // 10/12 (hostasync1012): the keys, before the host starts (the line comes when the async way engages)
  void vrUpscalerHostSetAsyncKeep(bool keep, int32_t depth, float slotWaitMs) {
    g_aKeep = keep;
    g_aDepthCap = uint32_t(std::clamp<int32_t>(depth, 1, int32_t(FUH_RING)));
    g_aSlotWaitMs = double(std::clamp(slotWaitMs, 2.0f, 100.0f));
  }


  // 10/12 (hostasync1012): the fill thread, once per headset slot when the async way is on
  void vrUpscalerHostAsyncNoteSlot(uint32_t kind) {
    switch (kind) {
      case 0: g_aSlotsRep++; break;
      case 1: g_aSlotsHost++; break;
      case 2: g_aSlotsFb++; break;
      case 3: g_aGoneUnseen++; break;
      default: break;
    }
  }


  // 10/12 (hostasync1012): a read-only view for other systems (the pacing): false = the async way is not running
  bool vrUpscalerHostAsyncState(VrHostAsyncState& s) {
    s = VrHostAsyncState();
    if (!vrUpscalerHostAsyncOn())
      return false;
    uint64_t out = 0;
    vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out);
    s.on = true;
    s.posted = g_aLast;
    s.out = out;
    s.inFlight = g_aLast > out ? uint32_t(g_aLast - out) : 0u;
    s.depthCap = g_aDepthCap;
    s.lastPostShowMs = g_aLastShowMs.load();
    s.hostGpuMs = g_block ? double(g_block->statGpuMsAvg) : 0.0;
    return true;
  }


  bool vrUpscalerHostAsyncWanted() {
    return g_aWanted;
  }


  bool vrUpscalerHostAsyncOn() {
    return g_aEngaged && g_state == State::Running && g_tKind != 0;
  }


  // 08/12 (asyncfix0812): the 5-s line (the game's thread: from each frame's Begin, so it comes also when nothing is posted; was only after a post)
  static void asyncStatsLine() {
    auto now = std::chrono::steady_clock::now();
    double secs = std::chrono::duration<double>(now - g_aWin).count();

    if (secs < 5.0)
      return;

    uint64_t out = 0;
    vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out);
    const uint64_t shown = g_aShown.exchange(0), gone = g_aGone.exchange(0), ov = g_aOverlay.exchange(0), plain = g_aPlain.exchange(0);
    const uint64_t pf = g_aPresFail.exchange(0), fw = g_aFenceWaits.exchange(0), fwUs = g_aFenceWaitUs.exchange(0), fwMax = g_aFenceWaitMaxUs.exchange(0);
    const uint64_t notYet = g_aNotYet.exchange(0), fin = g_aFinal.exchange(0), shownColour = g_aShownColour.exchange(0), colourLost = g_aColourLost.exchange(0);
    const uint64_t gwN = g_twN.exchange(0), gwUs = g_twSumUs.exchange(0), gwMax = g_twMaxUs.exchange(0);   // 09/12 (hostgpuwait0912): the watch thread's timing
    std::string whys;
    for (const auto& w : g_aWinFbWhys)
      whys += str::format(whys.empty() ? "" : "; ", w.first, " x", w.second);
    Logger::info(str::format("VR: Stats hostasync secs=", secs, " on=1 frames=", g_aWinFrames, " fps=", double(g_aWinFrames) / secs,
      " depth_avg=", g_aWinFrames ? double(g_aDepthSum) / double(g_aWinFrames) : 0.0, " depth_max=", g_aDepthMax,
      " slot_waits=", g_aWinSlotWaits, " slot_wait_ms=", g_aWinSlotWaits ? g_aWinSlotWaitMs / double(g_aWinSlotWaits) : 0.0, " slot_wait_max=", g_aWinSlotWaitMax,
      " fb_slot=", g_aWinFbSlot, " fb_post=", g_aWinFbPost, " fb_eye=", g_aWinFbEye, " gpu_wait_ms=0",
      " shown=", shown, " shown_overlay=", ov, " shown_plain=", plain, " gone=", gone, " pres_fail=", pf, " final=", fin,
      " not_yet=", notYet, " fence_waits=", fw, " fence_wait_ms=", fw ? double(fwUs) / 1000.0 / double(fw) : 0.0, " fence_wait_max=", double(fwMax) / 1000.0,
      " rec_cpu_ms=", g_aWinFrames ? g_aWinCpuMs / double(g_aWinFrames) : 0.0,
      " out=", out, " posted=", g_aLast, " host_gpu_ms=", g_block->statGpuMsAvg, " host_skipped=", g_block->statSkipped,
      " host_both=", g_block->reserved[22], " host_noremake=", g_block->reserved[21], " host_remakes=", g_block->reserved[14],
      " edges_way=", g_block->reserved[25], " edges_rej_pct=", g_block->reserved[26] / 100.0, " edges_clamp_pct=", g_block->reserved[27] / 100.0,
      // 08/12 (hostslow0812): the host's [times] answers (its last 5-s window, ms): post -> our IN reached on the GPU, IN -> its list's GPU
      // start, its list's GPU span, of it outside its own passes; the queue priority it runs
      " host_times=", g_block->reserved[44] == FUH_TIMES_MAGIC ? 1 : 0, " host_post_in_ms=", g_block->reserved[45] / 1000.0,
      " host_start_ms=", g_block->reserved[46] / 1000.0, " host_span_ms=", g_block->reserved[47] / 1000.0, " host_gap_ms=", g_block->reserved[48] / 1000.0,
      " host_times_n=", g_block->reserved[49], " host_queue_prio=", g_block->reserved[20],
      " begins=", g_aWinBegins, " split=", g_aWinSplit, " colour_wanted=", g_aColourWanted ? 1 : 0, " colour_frames=", g_aWinColour,
      " shown_colour=", shownColour, " colour_lost=", colourLost,
      // 09/12 (hostgpuwait0912): the game's GPU wait for the host (gw_ms = from the wait's submit until OUT seen by the watch thread, only
      // the waits not met at the submit: the GPU stall is at most that), the ring's guard for frames the fill thread has not seen yet
      " gw_on=", g_aEngaged && g_agwOn ? 1 : 0, " gw_depth=", g_agwDepth, " gw_waits=", g_agwWinWaits, " gw_free=", g_agwWinFree,
      " gw_pending=", gwN, " gw_ms=", gwN ? double(gwUs) / 1000.0 / double(gwN) : 0.0, " gw_max=", double(gwMax) / 1000.0,
      " gw_fail=", g_agwWinFail, " gw_released=", g_released.load(),
      " unseen_waits=", g_aWinUnseenWaits, " unseen_wait_ms=", g_aWinUnseenWaits ? g_aWinUnseenMs / double(g_aWinUnseenWaits) : 0.0,
      " unseen_wait_max=", g_aWinUnseenMax, " unseen_claimed=", g_aWinUnseenClaimed, " fill_stale=", g_aWinFillStale,
      " fill_chance=", g_aFillChance.load(),
      // 10/12 (hostasync1012): the headset's slots (new from the host | new not from the host = FSR 1 fallback frames | the last again), the host
      // frames whose slot was taken back before the fill thread ever showed them, claims freed by a newer done host frame, Begin's waits on the
      // depth cap, post -> shown (the fill thread's read of the host's output) in ms and its spread
      [&]() {
        const uint64_t sh = g_aSlotsHost.exchange(0), sf = g_aSlotsFb.exchange(0), sr = g_aSlotsRep.exchange(0), gu = g_aGoneUnseen.exchange(0);
        const uint64_t pn = g_aShowN.exchange(0), pUs = g_aShowUs.exchange(0), pMax = g_aShowMaxUs.exchange(0);
        uint64_t hist[6];
        for (uint32_t i = 0; i < 6; i++)
          hist[i] = g_aShowHist[i].exchange(0);
        const uint64_t all = sh + sf + sr;
        return str::format(" keep=", g_aKeep ? 1 : 0, " depth_cap=", g_aDepthCap, " slot_wait_cap=", g_aSlotWaitMs,
          " slots=", all, " slots_host=", sh, " slots_fb=", sf, " slots_rep=", sr, " rep_pct=", all ? 100.0 * double(sr) / double(all) : 0.0,
          " host_shown_fps=", double(sh) / secs, " gone_unseen=", gu, " keep_newer=", g_aWinKeepNewer, " depth_waits=", g_aWinDepthWaits,
          " post_show_n=", pn, " post_show_ms=", pn ? double(pUs) / 1000.0 / double(pn) : 0.0, " post_show_max=", double(pMax) / 1000.0,
          " post_show_hist=", hist[0], "/", hist[1], "/", hist[2], "/", hist[3], "/", hist[4], "/", hist[5]);
      }(),
      g_aWinFbWhy.empty() ? std::string() : str::format(" fb_post_why=\"", g_aWinFbWhy, "\""),
      whys.empty() ? std::string() : str::format(" fb_whys=\"", whys, "\"")));
    g_aWin = now;
    g_aWinFrames = g_aWinSlotWaits = g_aWinFbSlot = g_aWinFbPost = g_aWinFbEye = g_aDepthMax = g_aDepthSum = 0;
    g_aWinBegins = g_aWinSplit = g_aWinColour = 0;
    g_aWinSlotWaitMs = g_aWinSlotWaitMax = g_aWinCpuMs = 0.0;
    g_aWinFbWhy.clear();
    g_aWinFbWhys.clear();
    g_agwWinWaits = g_agwWinFree = g_agwWinFail = 0;   // 09/12 (hostgpuwait0912)
    g_aWinUnseenWaits = g_aWinUnseenClaimed = g_aWinFillStale = 0;
    g_aWinUnseenMs = g_aWinUnseenMax = 0.0;
    g_aWinKeepNewer = g_aWinDepthWaits = 0;   // 10/12 (hostasync1012)
  }


  // the game's thread, eye 0 (MODWVR 0x105f77c0): this frame's number and slot; the slot's last frame done by the host and read by the presenter
  // (a spin, then up to 12 ms); false = this frame by FSR 1 (both eyes)
  bool vrUpscalerHostAsyncBegin(bool eligible, const char* why) {
    // 08/12 (asyncfix0812): the frame before went async with eye 0 (its eye left as it was: the host's output is the picture) and was never
    // posted (eye 1 not async): that frame's eyes differ (eye 0 stale) - counted and logged ('split')
    if (g_aFrameOn && g_aEyeRecorded[0]) {
      g_aWinSplit++;
      if (g_aSplitLogs++ < 10)
        Logger::warn(str::format("VR: Upscaler host async (asyncfix0812): frame ", g_aF, ": eye 0 went async, eye 1 did not (never posted): that frame's left eye was not drawn"));
    }

    g_aFrameOn = false;
    g_aEyeRecorded[0] = g_aEyeRecorded[1] = false;
    g_aTakeFrame = 0;   // (a new frame: a post the bridge never took is not this frame's)

    if (!vrUpscalerHostAsyncOn())
      return false;

    g_aWinBegins++;
    asyncStatsLine();

    if (!eligible) {
      g_aWinFbPost++;
      if (why) {
        g_aWinFbWhy = why;
        bool found = false;
        for (auto& w : g_aWinFbWhys)
          if (w.first == why) { w.second++; found = true; break; }
        if (!found && g_aWinFbWhys.size() < 8)
          g_aWinFbWhys.push_back({ std::string(why), 1 });
      }
      return false;
    }

    const uint64_t f = g_aLast + 1;
    const uint32_t s = uint32_t(f % FUH_RING);
    auto t0 = std::chrono::steady_clock::now();
    bool ok = false, waited = false;
    // 09/12 (hostgpuwait0912): the frame the slot holds, done by the host, is not taken from the fill thread before it has had one look at
    // it (g_aFillChance; a newer done frame seen counts: the fill thread shows the newest) - up to 25 ms from t0, not while the fill thread
    // has not picked for 100 ms (not running); the 12 ms give-up below stays only for OUT / the presenter's read (a dead or stuck host)
    // 10/12 (hostasync1012): the guard also without the GPU wait (d3d9.vrUpscalerHostAsyncKeep), freed at once by a newer done host frame
    // (the fill thread shows the newest), never for a slot frame not done (claimed and never posted: nothing to show); the game posts at most
    // g_aDepthCap frames ahead of OUT (3 = the slot rule alone, as before)
    const bool guard = g_agwOn || g_aKeep;
    bool unseenWaited = false, staleNoted = false, keepNewer = false, depthWait = false;
    std::chrono::steady_clock::time_point unseenAt;

    for (;;) {
      uint64_t out = 0;
      vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out);
      bool readOk = false, outOk = false, seenOk = true;
      const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      {
        std::lock_guard<std::mutex> l(g_aMutex);
        uint64_t rv = 0;
        readOk = !g_aSlotReading[s] && (!g_aSlotReadValue[s] || !g_aSlotReadSem[s]
          || (vkx.GetSemaphoreCounterValue(g_device, g_aSlotReadSem[s], &rv) == VK_SUCCESS && rv >= g_aSlotReadValue[s]));
        outOk = f <= FUH_RING || out >= f - FUH_RING;
        const uint64_t old = g_aSlotFrame[s];

        if (outOk && g_aDepthCap < FUH_RING && f > g_aDepthCap && out < f - g_aDepthCap) {   // 10/12 (hostasync1012): the depth cap
          outOk = false;
          depthWait = true;
        }

        if (guard && old && readOk && outOk && old > g_aFillChance.load()) {
          if (g_aKeep && out > old) {
            keepNewer = true;   // (a newer host frame is done: the fill thread shows that one)
          } else if (!(g_aKeep && out < old)) {
            const bool stale = nowUs() - g_aFillPassUs.load() > 100000;
            if (stale && !staleNoted) { staleNoted = true; g_aWinFillStale++; }
            seenOk = stale;
          }
        }

        if (readOk && outOk && (seenOk || elapsed > 25.0)) {
          if (keepNewer)
            g_aWinKeepNewer++;
          if (!seenOk)
            g_aWinUnseenClaimed++;   // (the fill thread had no look at it in 25 ms: dropped as before)
          g_aSlotFrame[s] = f;   // claimed: the frame it held is gone for the presenter
          g_aSlotColourOn[s] = g_aColourNext;   // 08/12 (asyncfix0812): this frame's colour, for the fill thread's compose
          g_aSlotColour[s][0] = g_aColourNextV[0];
          g_aSlotColour[s][1] = g_aColourNextV[1];
          ok = true;
        }
      }

      if (ok)
        break;

      waited = true;

      if (readOk && outOk && !seenOk && !unseenWaited) {   // 09/12 (hostgpuwait0912)
        unseenWaited = true;
        unseenAt = std::chrono::steady_clock::now();
      }

      if (!(readOk && outOk) && elapsed > g_aSlotWaitMs)   // 10/12 (hostasync1012): d3d9.vrUpscalerHostAsyncSlotWaitMs (was 12)
        break;

      YieldProcessor();
      Sleep(0);
    }

    if (unseenWaited) {   // 09/12 (hostgpuwait0912)
      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - unseenAt).count();
      g_aWinUnseenWaits++;
      g_aWinUnseenMs += ms;
      g_aWinUnseenMax = std::max(g_aWinUnseenMax, ms);
    }

    if (depthWait)   // 10/12 (hostasync1012)
      g_aWinDepthWaits++;

    if (waited) {
      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      g_aWinSlotWaits++;
      g_aWinSlotWaitMs += ms;
      g_aWinSlotWaitMax = std::max(g_aWinSlotWaitMax, ms);
    }

    if (!ok) {
      g_aWinFbSlot++;
      return false;
    }

    g_aF = f;
    g_aS = s;
    g_aFrameOn = true;
    std::memset(g_aParams, 0, sizeof(g_aParams));
    std::memset(g_aCam, 0, sizeof(g_aCam));   // 08/12 (edges0812)
    if (g_aColourNext)
      g_aWinColour++;
    return true;
  }


  bool vrUpscalerHostAsyncFrameOn() {
    return g_aFrameOn && vrUpscalerHostAsyncOn();
  }


  // one eye's inputs copied into the slot at the end of the caller's recording (no submit here, no result copied back)
  bool vrUpscalerHostAsyncEye(uint32_t eye, VkCommandBuffer cmd, const VrHostEyeInputs& in) {
    if (!vrUpscalerHostAsyncFrameOn() || eye > 1)
      return false;

    auto t0 = std::chrono::steady_clock::now();
    if (eye == 0) {   // 08/12 (hostslow0812): the frame's inputs start being recorded
      LARGE_INTEGER q;
      QueryPerformanceCounter(&q);
      g_aRecQpc = q.QuadPart;
    }
    struct Src { VkImage image; VkImageLayout layout; uint32_t pic; };
    const Src srcs[4] = { { in.colour, in.colourLayout, FUH_PIC_COLOUR }, { in.depth, in.depthLayout, FUH_PIC_DEPTH },
                          { in.motion, in.motionLayout, FUH_PIC_MOTION }, { in.reactive, in.reactiveLayout, FUH_PIC_REACTIVE } };

    for (const Src& src : srcs) {
      VkImage dst = g_pic[g_aS][eye][src.pic].image;
      barrier(cmd, src.image, src.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
      barrier(cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_EXTERNAL, g_family, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
      VkImageBlit blit = { };
      blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      blit.srcOffsets[1] = { int32_t(in.rw), int32_t(in.rh), 1 };
      blit.dstOffsets[1] = { int32_t(in.rw), int32_t(in.rh), 1 };
      vkx.CmdBlitImage(cmd, src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
      barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, g_family, VK_QUEUE_FAMILY_EXTERNAL, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
      barrier(cmd, src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, src.layout, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
    }

    FuhEyeParams& p = g_aParams[eye];
    p.jitterX = in.jitterX; p.jitterY = in.jitterY; p.mvScaleX = in.mvScaleX; p.mvScaleY = in.mvScaleY;
    p.nearZ = in.nearZ; p.farZ = in.farZ; p.fovY = in.fovY; p.frameMs = in.frameMs;
    p.renderW = in.rw; p.renderH = in.rh; p.outW = in.ow; p.outH = in.oh;
    p.reset = in.reset ? 1u : 0u; p.sharpness = in.sharpness;
    g_lastWin[0] = in.winX; g_lastWin[1] = in.winY; g_lastWin[2] = in.winW; g_lastWin[3] = in.winH;

    if (in.winW && in.winH) {
      p.flags = (in.winX & 0xFFFFu) | ((in.winY & 0xFFFFu) << 16);
      p.pad = (in.winW & 0xFFFFu) | ((in.winH & 0xFFFFu) << 16);
    }

    fillCam(g_aCam[eye], in, 0);   // 08/12 (edges0812): the frame number set at the post
    g_aEyeRecorded[eye] = true;
    g_aWinCpuMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return true;
  }


  // eye 1's submit (the caller's): it signals IN = F (eye 0's copies were submitted before it on the same queue)
  void vrUpscalerHostAsyncSubmit(uint32_t eye, VkSubmitInfo& submit) {
    if (eye != 1 || !vrUpscalerHostAsyncFrameOn() || !g_aEyeRecorded[0] || !g_aEyeRecorded[1])
      return;

    g_aInValue = g_aF;
    g_aTimeline = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    g_aTimeline.pNext = submit.pNext;
    g_aTimeline.signalSemaphoreValueCount = 1;
    g_aTimeline.pSignalSemaphoreValues = &g_aInValue;
    submit.pNext = &g_aTimeline;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &g_fenceIn;
  }


  // after the caller's submit: eye 1 posts the frame (MODWVR 0x106130e0: one record with both eyes, then the event)
  void vrUpscalerHostAsyncPosted(uint32_t eye, bool submitted) {
    if (eye != 1 || !g_aFrameOn)
      return;

    g_aFrameOn = false;

    if (!submitted || !g_aEyeRecorded[0] || !g_aEyeRecorded[1] || g_state != State::Running) {
      g_aWinFbEye++;
      return;
    }

    const uint64_t f = g_aF;
    const uint32_t s = g_aS;
    FuhFrame& fr = g_block->frames[s];
    std::memset(&fr, 0, sizeof(fr));
    fr.frame = f;
    fr.eye[0] = g_aParams[0];
    fr.eye[1] = g_aParams[1];
    if (g_camExt)   // 08/12 (edges0812): both eyes' cameras with the frame's post
      for (uint32_t e = 0; e < 2; e++) {
        g_camExt->cam[s][e] = g_aCam[e];
        g_camExt->cam[s][e].frame = g_aCam[e].valid ? f : 0;
      }
    // CONSUMED from the CPU: the slot was checked in vrUpscalerHostAsyncBegin (the host's wait for CONSUMED >= F - 3 is met)
    VkSemaphoreSignalInfo sig = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
    sig.semaphore = g_fenceConsumed;
    sig.value = f;
    VkResult r = vkx.SignalSemaphore(g_device, &sig);

    if (r != VK_SUCCESS) {
      fail(str::format("async: CONSUMED could not be signalled from the CPU (", int(r), ")"));
      return;
    }

    notePostTimes(s, f, g_aRecQpc);   // 08/12 (hostslow0812)
    MemoryBarrier();
    g_block->posted = f;
    SetEvent(g_post);
    g_aLast = f;
    g_aTakeFrame = f;
    g_aTakeSlot = s;
    g_tPost = f;
    g_posted = f;
    g_postedFrame[s] = f;
    g_postedAt[s] = g_lastPostAt = std::chrono::steady_clock::now();
    g_aPostUs[s] = nowUs();   // 10/12 (hostasync1012)
    g_aWinFrames++;

    uint64_t out = 0;
    vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out);
    const uint64_t depth = f > out ? f - out : 0;
    g_aDepthSum += depth;
    g_aDepthMax = std::max(g_aDepthMax, depth);
  }


  // 09/12 (hostgpuwait0912): eye 1, right after its submit (IN = F) with DXVK's submission queue still locked: a wait-only batch - the game's
  // queue waits on the GPU for OUT >= F - depth before anything submitted after it (the rest of this frame, the next frame's scene) runs.
  // Met already = nothing submitted. Not met = the watch thread times it and releases it from the CPU after 500 ms (a dead host)
  void vrUpscalerHostAsyncGpuWait(VkQueue queue) {
    if (!g_agwOn || !queue || !vrUpscalerHostAsyncFrameOn() || !g_aEyeRecorded[0] || !g_aEyeRecorded[1] || g_aF <= g_agwDepth)
      return;

    const uint64_t v = g_aF - g_agwDepth;   // (posts are numbered without gaps: F - depth was posted)
    uint64_t out = 0;
    vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out);
    g_agwWinWaits++;

    if (out >= v) {
      g_agwWinFree++;
      return;
    }

    g_agwValue = v;
    g_agwTimeline = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    g_agwTimeline.waitSemaphoreValueCount = 1;
    g_agwTimeline.pWaitSemaphoreValues = &g_agwValue;
    VkSubmitInfo wait = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    wait.pNext = &g_agwTimeline;
    wait.waitSemaphoreCount = 1;
    wait.pWaitSemaphores = &g_fenceOut;
    wait.pWaitDstStageMask = &g_agwStage;
    // (the watch thread: when posted first, then the value - it never sees the new value with an old time)
    g_waitPostedUs = nowUs();
    g_waitFrame = v;
    VkResult r = vkx.QueueSubmit(queue, 1, &wait, VK_NULL_HANDLE);

    if (r != VK_SUCCESS) {
      g_agwWinFail++;
      if (g_agwFailLogs++ < 5)
        Logger::warn(str::format("VR: Upscaler host async GPU wait (hostgpuwait0912): the wait-only batch for OUT ", v, " was refused (", int(r), "); this frame runs without it"));
      return;
    }

    uint64_t top = g_agwTop.load();
    while (v > top && !g_agwTop.compare_exchange_weak(top, v)) { }
  }


  // 09/12 (hostgpuwait0912): the fill thread's pick (see the header)
  void vrUpscalerHostAsyncFillPass(uint64_t notReady) {
    if (!g_aEngaged || !(g_agwOn || g_aKeep))   // 10/12 (hostasync1012): also for the keep guard alone
      return;

    uint64_t out = 0;
    if (vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out) != VK_SUCCESS)
      return;

    uint64_t chance = out;
    if (notReady && notReady <= chance)
      chance = notReady - 1;   // (its game part not done: not eligible in this pick yet)

    uint64_t was = g_aFillChance.load();
    while (chance > was && !g_aFillChance.compare_exchange_weak(was, chance)) { }
    g_aFillPassUs = nowUs();
  }


  bool vrUpscalerHostAsyncTake(uint64_t& frame, uint32_t& slot) {
    frame = g_aTakeFrame;
    slot = g_aTakeSlot;
    g_aTakeFrame = 0;
    // (a post older than 200 ms is not this frame's: a frame the bridge never submitted)
    if (frame && std::chrono::duration<double>(std::chrono::steady_clock::now() - g_postedAt[slot]).count() > 0.2)
      frame = 0;
    return frame != 0;
  }


  // ---- the presenter's side (the OpenXR fill thread) ----

  VkSemaphore vrUpscalerHostAsyncOutSemaphore() {
    return g_aEngaged ? g_fenceOut : VK_NULL_HANDLE;
  }


  bool vrUpscalerHostAsyncOutDone(uint64_t frame, uint32_t slot) {
    if (!g_aEngaged || slot >= FUH_RING)
      return false;
    {
      std::lock_guard<std::mutex> l(g_aMutex);
      if (g_aSlotFrame[slot] != frame)
        return false;
    }
    uint64_t out = 0;
    return vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out) == VK_SUCCESS && out >= frame;
  }


  bool vrUpscalerHostAsyncGone(uint64_t frame, uint32_t slot) {
    if (!g_aEngaged || slot >= FUH_RING)
      return true;
    std::lock_guard<std::mutex> l(g_aMutex);
    return g_aSlotFrame[slot] != frame;
  }


  bool vrUpscalerHostAsyncBeginRead(uint64_t frame, uint32_t slot, VkImage outputs[2]) {
    if (!g_aEngaged || slot >= FUH_RING)
      return false;

    std::lock_guard<std::mutex> l(g_aMutex);

    if (g_aSlotFrame[slot] != frame) {
      g_aGone++;
      return false;
    }

    g_aSlotReading[slot] = true;
    outputs[0] = g_pic[slot][0][FUH_PIC_OUTPUT].image;
    outputs[1] = g_pic[slot][1][FUH_PIC_OUTPUT].image;

    // 10/12 (hostasync1012): post -> the fill thread's read of the host's output (= shown in this slot)
    if (const int64_t at = g_aPostUs[slot].load(); at) {
      const int64_t us = nowUs() - at;
      if (us >= 0 && us < 2000000) {
        g_aShowN++;
        g_aShowUs += uint64_t(us);
        uint64_t m = g_aShowMaxUs.load();
        while (uint64_t(us) > m && !g_aShowMaxUs.compare_exchange_weak(m, uint64_t(us))) { }
        const double ms = double(us) / 1000.0;
        g_aShowHist[ms < 30.0 ? 0 : ms < 45.0 ? 1 : ms < 60.0 ? 2 : ms < 80.0 ? 3 : ms < 110.0 ? 4 : 5]++;
        g_aLastShowMs = ms;
      }
    }
    return true;
  }


  void vrUpscalerHostAsyncEndRead(uint32_t slot, VkSemaphore sem, uint64_t value, uint32_t how) {
    if (slot >= FUH_RING)
      return;

    bool colourOn = false;
    {
      std::lock_guard<std::mutex> l(g_aMutex);
      g_aSlotReading[slot] = false;
      g_aSlotReadSem[slot] = sem;
      g_aSlotReadValue[slot] = sem ? value : 0;
      colourOn = g_aSlotColourOn[slot];
    }

    if (how == 0) g_aPresFail++;
    else { g_aShown++; (how == 2 ? g_aOverlay : g_aPlain)++; }
    if (how == 3 || (how == 2 && colourOn)) g_aShownColour++;   // 08/12 (asyncfix0812)
    if (how == 4) g_aColourLost++;
  }


  void vrUpscalerHostAsyncSetColourWanted(bool on) {
    g_aColourWanted = on;
  }


  bool vrUpscalerHostAsyncColourWanted() {
    return g_aColourWanted;
  }


  void vrUpscalerHostAsyncSetColour(bool on, float cool, float saturation) {
    g_aColourNext = on;
    g_aColourNextV[0] = cool;
    g_aColourNextV[1] = saturation;
  }


  bool vrUpscalerHostAsyncColourOf(uint32_t slot, float colour[2]) {
    if (slot >= FUH_RING)
      return false;
    std::lock_guard<std::mutex> l(g_aMutex);
    colour[0] = g_aSlotColour[slot][0];
    colour[1] = g_aSlotColour[slot][1];
    return g_aSlotColourOn[slot];
  }


  void vrUpscalerHostAsyncNote(uint32_t what, double ms) {
    switch (what) {
      case 0: {   // a presenter's wait for OUT (the fill label's done time)
        g_aFenceWaits++;
        uint64_t us = uint64_t(std::max(0.0, ms) * 1000.0);
        g_aFenceWaitUs += us;
        uint64_t m = g_aFenceWaitMaxUs.load();
        while (us > m && !g_aFenceWaitMaxUs.compare_exchange_weak(m, us)) { }
        break;
      }
      case 1: g_aNotYet++; break;   // a frame done on the game's queue whose host output was not done yet (left for a later slot)
      case 2: g_aFinal++; break;    // the frame gen's picture taken from the host's output
      default: break;
    }
  }


  uint32_t vrUpscalerHostAsyncFamily() {
    return g_family;
  }


  void vrUpscalerHostTemporalSubmit(uint32_t eye, VkSubmitInfo& submit) {
    if (eye > 1 || !g_tEyePost[eye])
      return;

    g_tWaitValue[eye] = g_tEyePost[eye];
    g_tConsumedValue[eye] = g_tEyePost[eye];
    VkTimelineSemaphoreSubmitInfo& t = g_tTimeline[eye];
    t = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    t.pNext = submit.pNext;
    t.waitSemaphoreValueCount = 1;
    t.pWaitSemaphoreValues = &g_tWaitValue[eye];
    t.signalSemaphoreValueCount = 1;
    t.pSignalSemaphoreValues = &g_tConsumedValue[eye];
    submit.pNext = &t;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &g_fenceOut;
    submit.pWaitDstStageMask = &g_tWaitStage;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &g_fenceConsumed;
    g_tEyePost[eye] = 0;
  }


  void vrUpscalerHostConfigure(uint32_t mode, float ratio) {
    g_sameFrame = mode == 5 || g_tKind != 0;   // 05/12 stage 0b: the round trip with the game's GPU waiting for it in the same frame
    g_mode  = g_tKind ? 0u : mode >= 1 ? 1u : 0u;   // (stage 1 in use: the stage-0 round trip does not run)
    g_ratio = std::clamp(ratio, 1.0f, 3.0f);

    if (mode > 1 && mode != 5)
      Logger::warn(str::format("VR: Upscaler host: d3d9.vrUpscalerHost ", mode, " asked for: this build has the round trip (1) and the same-frame round trip (5)"));
    if (g_sameFrame && mode == 5)
      Logger::info("VR: Upscaler host (d3d9.vrUpscalerHost 5): SAME FRAME - the game's GPU waits for the host's result right after each post "
                   "(a wait not answered in 150 ms is released from the CPU and the host turned off); the picture NOT changed");

    Logger::info(g_mode ? str::format("VR: Upscaler host (d3d9.vrUpscalerHost 1): round trip only - each eye as FSR 1 finished it goes to the 64-bit host",
                                       " and back, the picture in the headset NOT changed; inputs at 1/", g_ratio, " a side (d3d9.vrUpscalerHostRatio)")
                        : std::string("VR: Upscaler host off (d3d9.vrUpscalerHost 0)"));
  }


  uint32_t vrUpscalerHostMode() {
    return g_state == State::Failed ? 0u : g_mode;
  }


  void vrUpscalerHostEye(IDirect3DDevice9* device, uint32_t eye, IDirect3DSurface9* finished) {
    if (g_mode == 0 || g_state == State::Failed || eye > 1 || !device || !finished)
      return;

    Com<ID3D9VkInteropTexture> tex;
    VkImage image = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };

    if (FAILED(finished->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&tex)))
     || FAILED(tex->GetVulkanImageInfo(&image, &layout, &info)) || !image) {
      fail("the eye picture has no Vulkan image");
      return;
    }

    if (g_state == State::Off) {
      if (!setUpVulkan(device) || !startHost(info.extent.width, info.extent.height))
        return;
    }

    if (g_state == State::Starting) {
      uint32_t st = g_block->state;
      double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_startedAt).count();

      if (st == FUH_STATE_READY) {
        if (!importAll())
          return;

        g_state = State::Running;
        g_winStart = g_lastProgress = g_lastPostAt = std::chrono::steady_clock::now();

        if (g_sameFrame) {
          g_watchRun = true;
          g_watchThread = std::thread(watchThread);
          g_watchThread.detach();
        }
      } else if (st == FUH_STATE_FAILED) {
        fail(str::format("the host reports: ", g_block->status));
        return;
      } else if (WaitForSingleObject(g_process, 0) == WAIT_OBJECT_0) {
        fail("the host exited while starting (see fnvvr\\upscaler\\fnvvr_upscaler_host.log)");
        return;
      } else if (waited > 30.0) {
        fail(str::format("the host was not ready in 30 s (status: ", g_block->status, ")"));
        return;
      } else {
        return;
      }
    }

    watch();

    if (g_state != State::Running)
      return;

    if (eye == 0) {
      if (g_frameOpen)
        g_winOdd++;   // (the last frame's eye 1 never came: that frame is dropped)

      g_frame++;
      g_frameOpen = true;
      g_eye0Image = image;
      g_eye0Layout = layout;
      g_eye0Extent = info.extent;
      logWindow(false);
      return;
    }

    // eye 1: both eyes recorded and handed to the host in one submission
    if (!g_frameOpen) {
      g_winOdd++;
      return;
    }

    g_frameOpen = false;
    uint64_t n = g_frame;
    uint32_t slot = uint32_t(n % FUH_RING);
    uint64_t out = 0;
    vkx.GetSemaphoreCounterValue(g_device, g_fenceOut, &out);

    // the slot is free once the host finished the frame that used it last and our copy of it is done.
    // 05/12 fix: this compared 'out' with the GAME's frame number minus the ring (n - 3). The game counts every frame, posted or
    // not; once one post was skipped (the host 87 ms behind at the start), n - 3 ran ahead of every frame ever posted, 'out' could
    // never reach it, and no frame was posted again (log 18:07: 5 posted, then '0 posted, ~250 not posted' for the session)
    bool hostBusy = g_postedFrame[slot] != 0 && out < g_postedFrame[slot];
    bool copyBusy = g_cmdUsed[slot] && vkx.GetFenceStatus(g_device, g_cmdFence[slot]) != VK_SUCCESS;

    if (hostBusy || copyBusy) {
      g_winBusy++;
      auto now = std::chrono::steady_clock::now();
      double idle = std::chrono::duration<double>(now - g_lastPostAt).count();

      // nothing posted for 1 s: each slot's state, once per stall
      if (idle > 1.0 && !g_stallReported) {
        g_stallReported = true;
        std::string slots;
        for (uint32_t k = 0; k < FUH_RING; k++)
          slots += str::format(" | slot ", k, ": frame ", g_postedFrame[k], g_postedFrame[k] ? str::format(" posted ",
            std::chrono::duration<double, std::milli>(now - g_postedAt[k]).count(), " ms ago") : std::string(), ", host ",
            g_postedFrame[k] == 0 ? "-" : out >= g_postedFrame[k] ? "done" : "NOT done", ", our copy ",
            !g_cmdUsed[k] ? "-" : vkx.GetFenceStatus(g_device, g_cmdFence[k]) == VK_SUCCESS ? "done" : "NOT done");
        Logger::warn(str::format("VR: Upscaler host: nothing posted for ", idle, " s (game frame ", n, ", slot ", slot, " wanted; 'out' ", out,
          ", posted ", g_posted, ", the host's done ", g_block->done, ", its state ", g_block->state, ": ", g_block->status, ")", slots));
      }

      // the watchdog on our side: 2 s without a post while frames keep coming = off for the session (FSR 1 goes on as always)
      if (idle > 2.0) {
        fail(str::format("no frame could be posted for ", idle, " s (the slots stayed busy; see the 'nothing posted' line)"));
        return;
      }

      return;
    }

    auto t0 = std::chrono::steady_clock::now();
    Com<ID3D9VkInteropDevice> interop;

    if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice), reinterpret_cast<void**>(&interop)))) {
      fail("the device has no Vulkan interop");
      return;
    }

    if (g_cmdUsed[slot])
      vkx.ResetFences(g_device, 1, &g_cmdFence[slot]);

    VkCommandBuffer cmd = g_cmd[slot];
    vkx.ResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkx.BeginCommandBuffer(cmd, &begin);
    recordEye(cmd, slot, 0, g_eye0Image, g_eye0Layout, g_eye0Extent);
    recordEye(cmd, slot, 1, image, layout, info.extent);
    vkx.EndCommandBuffer(cmd);

    // after everything the game drew this frame (both eyes finished), on DXVK's queue
    uint64_t values[2] = { n, n };   // in = n; consumed = n (stage 0 reads no output: the slot is let go at once)
    VkSemaphore signals[2] = { g_fenceIn, g_fenceConsumed };
    VkTimelineSemaphoreSubmitInfo timeline = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    timeline.signalSemaphoreValueCount = g_sameFrame ? 1 : 2;
    timeline.pSignalSemaphoreValues = values;
    VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &timeline };
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.signalSemaphoreCount = g_sameFrame ? 1 : 2;
    submit.pSignalSemaphores = signals;

    // stage 0b: our queue then waits for the host's 'out' = n (everything the game submits after this waits too), and lets the slot go
    uint64_t waitValue = n, consumedValue = n;
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo timeline2 = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
    timeline2.waitSemaphoreValueCount = 1;
    timeline2.pWaitSemaphoreValues = &waitValue;
    timeline2.signalSemaphoreValueCount = 1;
    timeline2.pSignalSemaphoreValues = &consumedValue;
    VkSubmitInfo submit2 = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &timeline2 };
    submit2.waitSemaphoreCount = 1;
    submit2.pWaitSemaphores = &g_fenceOut;
    submit2.pWaitDstStageMask = &waitStage;
    submit2.signalSemaphoreCount = 1;
    submit2.pSignalSemaphores = &g_fenceConsumed;

    interop->FlushRenderingCommands();
    interop->LockSubmissionQueue();
    VkResult r = vkx.QueueSubmit(g_queue, 1, &submit, g_cmdFence[slot]);
    if (r == VK_SUCCESS && g_sameFrame) {
      g_waitPostedUs = nowUs();
      g_waitFrame = n;   // (the watchdog thread knows before the GPU can wait)
      r = vkx.QueueSubmit(g_queue, 1, &submit2, VK_NULL_HANDLE);
    }
    interop->ReleaseSubmissionQueue();

    if (r != VK_SUCCESS) {
      fail(str::format("the copy's submission failed (", int(r), ")"));
      return;
    }

    g_cmdUsed[slot] = true;

    FuhFrame& f = g_block->frames[slot];
    std::memset(&f, 0, sizeof(f));
    f.frame = n;

    for (uint32_t e = 0; e < FUH_EYES; e++) {
      f.eye[e].renderW = g_renderW;
      f.eye[e].renderH = g_renderH;
      f.eye[e].outW = g_outW;
      f.eye[e].outH = g_outH;
      f.eye[e].mvScaleX = f.eye[e].mvScaleY = 1.0f;
    }

    if (g_posted <= out)
      g_lastProgress = std::chrono::steady_clock::now();   // (nothing was pending: the watchdog's clock starts at this post)

    notePostTimes(slot, n, 0);   // 08/12 (hostslow0812)
    MemoryBarrier();
    g_block->posted = n;
    SetEvent(g_post);
    g_lastPostAt = std::chrono::steady_clock::now();

    if (g_stallReported) {
      g_stallReported = false;
      Logger::info(str::format("VR: Upscaler host: posting again at game frame ", n));
    }
    g_posted = n;
    g_postedFrame[slot] = n;
    g_postedAt[slot] = std::chrono::steady_clock::now();
    g_winPosted++;
    g_winSubmitMs += std::chrono::duration<double, std::milli>(g_postedAt[slot] - t0).count();
  }

}
