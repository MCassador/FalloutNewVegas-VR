#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "../../util/config/config.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_eye_fault.h"
#include "vr_eye_fault_core.h"
#include "vr_eye_quality.h"   // 08/12 (eyeq0812)
#include "vr_frame_diag.h"
#include "vr_framegen.h"
#include "vr_object_motion.h"
#include "vr_stats.h"

// 08/12 (eyefault0812, d3d9.vrEyeFaultDetect): the automatic wrong-eye recorder (see vr_eye_fault.h). READ ONLY: the threads that make the
// pictures only append blits of them into our images and a copy into a host buffer (a marker word written last); a worker thread reads
// them when the marker shows (never waiting for the GPU), runs the checks of vr_eye_fault_core.h and writes the lines and the PNGs.

namespace dxvk {

  namespace {

    using namespace vref;

    enum Stage : uint32_t { SGame = 0, SHost = 1, SSubmit = 2, SGen = 3, StageCount = 4 };
    const char* const StageNames[StageCount] = { "game", "host", "submit", "gen" };
    const char* const OriginNames[7] = { "none", "real", "gen1", "gen2", "genf", "rep", "held" };
    const char* const ModeNames[6] = { "plain", "ssw", "fg36", "grid3", "menu", "fill" };

    constexpr uint32_t TopSize = 512;                 // the work image's first level (the eye blitted to it, then halved to 256)
    constexpr uint32_t EntryCount = 40;               // read-back entries (one eye each)
    constexpr VkDeviceSize EntryBytes = VkDeviceSize(Src) * Src * 4;
    constexpr VkDeviceSize MarkerBase = EntryBytes * EntryCount;
    constexpr uint32_t CmdCount = 4;
    constexpr uint32_t DoneRing = 24;                 // analysed records kept per stage
    constexpr uint32_t RgbKeep = 5;                   // ... of which the newest keep their colours (for the PNGs)
    constexpr uint32_t SlotRingN = 64;
    constexpr int      SlotsBefore = 8, SlotsAfter = 4;
    constexpr double   WindowS = 5.0;
    constexpr double   EventGapS = 4.0, DumpGapS = 20.0;
    constexpr uint32_t EventsMax = 100, DumpsMax = 30, DumpsPerMinute = 3, AutoMarksMax = 300;
    constexpr double   AutoMarkGapS = 5.0;
    constexpr uint32_t BaseN = 512, BaseLearn = 100;  // baselines: the last 512 checks per stage; fixed floors before 100

    // The checks' floors (vr_eye_fault_core.h numbers; fnv-re\eyefault0812\core_test.cpp: the recorder's real thumbnails of the 0014 / 0015
    // sessions give vfrac <= 0.12, neg <= 0.08, bad <= 0.49 with rel <= 0.94 in sound pairs; the left eye lit yellow in 0014 EVENT #29
    // gave bad 0.55 rel 1.11; synthetic faults: 2 px up 0.86 vfrac, 2 deg stale 0.36 neg, the left lens 0.98 bad)
    constexpr float VertFloor = 0.35f, VertOver = 0.20f;
    constexpr float NegFloor = 0.25f, NegOver = 0.15f;
    constexpr float BadFloor = 0.45f, BadOver = 0.20f, RelFloor = 0.85f, RelOver = 0.30f;
    constexpr int   MinTextured = 24;
    constexpr float CrossFloor = 10.0f, CrossFactor = 3.0f, CrossAdd = 6.0f, CrossOverBase = 2.0f;   // 0..255 at 64 px
    constexpr float GenEyeShift = 2.0f;               // px of 64: a generated eye moved apart from the other
    constexpr float SplitFactor = 1.5f, SplitAdd = 2.0f, SplitFrames = 3.0f;
    constexpr float GpuIdleLimit = 3.0f;              // % idle under which the GPU is the limit

    std::atomic<bool> g_on { false }, g_dump { true }, g_autoMarkOn { true }, g_ready { false };

    double qpcFreq() {
      static double f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return double(q.QuadPart); } ();
      return f;
    }

    int64_t qpcNow() {
      LARGE_INTEGER q;
      QueryPerformanceCounter(&q);
      return q.QuadPart;
    }

    double qpcMs(int64_t a, int64_t b) { return double(b - a) * 1e3 / qpcFreq(); }

    std::string r1(double x) { return str::format(std::round(x * 10.0) / 10.0); }
    std::string r2(double x) { return str::format(std::round(x * 100.0) / 100.0); }
    std::string r3(double x) { return str::format(std::round(x * 1000.0) / 1000.0); }

    std::string wallClock() {
      SYSTEMTIME st = { };
      GetLocalTime(&st);
      char wall[32];
      std::snprintf(wall, sizeof(wall), "%02u:%02u:%02u.%03u", unsigned(st.wHour), unsigned(st.wMinute), unsigned(st.wSecond), unsigned(st.wMilliseconds));
      return wall;
    }

    // ---- Vulkan ---------------------------------------------------------------------------------------------------------------
    struct Vk {
      VkDevice device = VK_NULL_HANDLE;
      VkPhysicalDevice phys = VK_NULL_HANDLE;
      VkPhysicalDeviceMemoryProperties mem = { };
      PFN_vkGetPhysicalDeviceFormatProperties formatProps = nullptr;
      PFN_vkCreateImage createImage = nullptr;
      PFN_vkDestroyImage destroyImage = nullptr;
      PFN_vkGetImageMemoryRequirements imageReq = nullptr;
      PFN_vkAllocateMemory allocateMemory = nullptr;
      PFN_vkFreeMemory freeMemory = nullptr;
      PFN_vkBindImageMemory bindImage = nullptr;
      PFN_vkCreateBuffer createBuffer = nullptr;
      PFN_vkDestroyBuffer destroyBuffer = nullptr;
      PFN_vkGetBufferMemoryRequirements bufferReq = nullptr;
      PFN_vkBindBufferMemory bindBuffer = nullptr;
      PFN_vkMapMemory mapMemory = nullptr;
      PFN_vkCreateCommandPool createPool = nullptr;
      PFN_vkDestroyCommandPool destroyPool = nullptr;
      PFN_vkAllocateCommandBuffers allocCmds = nullptr;
      PFN_vkResetCommandBuffer resetCmd = nullptr;
      PFN_vkBeginCommandBuffer beginCmd = nullptr;
      PFN_vkEndCommandBuffer endCmd = nullptr;
      PFN_vkCmdPipelineBarrier barrier = nullptr;
      PFN_vkCmdBlitImage blit = nullptr;
      PFN_vkCmdCopyImageToBuffer copyToBuffer = nullptr;
      PFN_vkCmdFillBuffer fillBuffer = nullptr;
      PFN_vkCreateFence createFence = nullptr;
      PFN_vkDestroyFence destroyFence = nullptr;
      PFN_vkGetFenceStatus fenceStatus = nullptr;
      PFN_vkResetFences resetFences = nullptr;
      PFN_vkWaitForFences waitFences = nullptr;
      PFN_vkQueueSubmit submit = nullptr;
      PFN_vkCreateQueryPool createQueries = nullptr;
      PFN_vkCmdResetQueryPool resetQueries = nullptr;
      PFN_vkCmdWriteTimestamp timestamp = nullptr;
      PFN_vkGetQueryPoolResults queryResults = nullptr;
      double tsNs = 1.0;
      uint64_t tsMask = ~0ull;
    } g_vk;

    struct Work { VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; bool ok = false, failed = false; };
    Work            g_work[StageCount][2];   // [stage][0 UNORM, 1 sRGB]; made at the first use
    std::mutex      g_workMutex;
    VkBuffer        g_buf = VK_NULL_HANDLE;
    VkDeviceMemory  g_bufMem = VK_NULL_HANDLE;
    uint8_t*        g_map = nullptr;
    VkQueryPool     g_queries = VK_NULL_HANDLE;
    VkCommandPool   g_pool = VK_NULL_HANDLE;
    VkCommandBuffer g_cmds[CmdCount] = { };
    VkFence         g_fences[CmdCount] = { };
    bool            g_fenceUsed[CmdCount] = { };
    uint32_t        g_nextCmd = 0;
    bool            g_cachedMem = false;

    struct FormatInfo { VkFormat format = VK_FORMAT_UNDEFINED; bool blit = false, linear = false; };
    FormatInfo      g_formats[8];
    std::mutex      g_formatMutex;

    bool isSrgb(VkFormat f) {
      return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_A8B8G8R8_SRGB_PACK32
          || f == VK_FORMAT_R8G8B8_SRGB || f == VK_FORMAT_B8G8R8_SRGB;
    }

    FormatInfo formatInfo(VkFormat f) {
      std::lock_guard<std::mutex> lock(g_formatMutex);
      for (auto& fi : g_formats)
        if (fi.format == f)
          return fi;
      for (auto& fi : g_formats) {
        if (fi.format == VK_FORMAT_UNDEFINED) {
          VkFormatProperties fp = { };
          g_vk.formatProps(g_vk.phys, f, &fp);
          fi.format = f;
          fi.blit   = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) != 0;
          fi.linear = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
          return fi;
        }
      }
      return FormatInfo();
    }

    uint32_t memoryType(uint32_t bits, VkMemoryPropertyFlags want) {
      for (uint32_t i = 0; i < g_vk.mem.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (g_vk.mem.memoryTypes[i].propertyFlags & want) == want)
          return i;
      return UINT32_MAX;
    }

    // our image of a stage (512 + 256, 2 layers = the eyes), made at its first use (any thread, once)
    const Work* workOf(uint32_t stage, bool srgb) {
      std::lock_guard<std::mutex> lock(g_workMutex);
      Work& w = g_work[stage][srgb ? 1 : 0];
      if (w.ok || w.failed)
        return w.ok ? &w : nullptr;

      VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
      info.imageType   = VK_IMAGE_TYPE_2D;
      info.format      = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
      info.extent      = { TopSize, TopSize, 1 };
      info.mipLevels   = 2;
      info.arrayLayers = 2;
      info.samples     = VK_SAMPLE_COUNT_1_BIT;
      info.tiling      = VK_IMAGE_TILING_OPTIMAL;
      info.usage       = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

      if (g_vk.createImage(g_vk.device, &info, nullptr, &w.image) != VK_SUCCESS) {
        w.image = VK_NULL_HANDLE;
        w.failed = true;
        Logger::warn(str::format("VR: EyeFault: the ", StageNames[stage], " stage's work image could not be made: that stage is not read"));
        return nullptr;
      }

      VkMemoryRequirements req;
      g_vk.imageReq(g_vk.device, w.image, &req);
      VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      alloc.allocationSize  = req.size;
      alloc.memoryTypeIndex = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

      if (alloc.memoryTypeIndex == UINT32_MAX || g_vk.allocateMemory(g_vk.device, &alloc, nullptr, &w.memory) != VK_SUCCESS
       || g_vk.bindImage(g_vk.device, w.image, w.memory, 0) != VK_SUCCESS) {
        g_vk.destroyImage(g_vk.device, w.image, nullptr);
        if (w.memory)
          g_vk.freeMemory(g_vk.device, w.memory, nullptr);
        w.image = VK_NULL_HANDLE;
        w.memory = VK_NULL_HANDLE;
        w.failed = true;
        Logger::warn(str::format("VR: EyeFault: the ", StageNames[stage], " stage's work image had no memory: that stage is not read"));
        return nullptr;
      }

      w.ok = true;
      Logger::info(str::format("VR: EyeFault: the ", StageNames[stage], " stage read through its own ", TopSize, "x", TopSize, " -> ", Src, "x", Src, " image (",
        srgb ? "sRGB" : "UNORM", ", ", (req.size + 524288) / 1048576, " MB of video memory)"));
      return &w;
    }

    // ---- shared between the threads that record and the worker (g_m) ---------------------------------------------------------
    std::mutex g_m;
    struct Entry { uint32_t seq = 0; bool busy = false; int64_t at = 0; };
    Entry    g_entries[EntryCount];
    uint32_t g_nextEntry = 0, g_seq = 0;

    struct Meta {
      uint32_t stage = 0;
      uint64_t group = 0;
      int64_t  qpc = 0;
      bool     lensOk = false;
      Lens     lens[2];
      bool     poseOk = false, oldPoseOk = false;
      float    pose[2][7] = { }, oldPose[2][7] = { };
      bool     eyeSet[2] = { };
      VrEfGameEye eye[2];
      uint32_t objDraws[2] = { }, objFrame[2] = { };
      int64_t  dtNs = 0, displayNs = 0, fromNs = 0;
      uint32_t phase = 0;
      uint64_t fgFrame = 0;
    };

    struct Cap {   // one eye recorded
      uint32_t stage = 0, eye = 0, entry = 0, seq = 0;
      uint64_t group = 0;
      int64_t  qpc = 0;
      double   cpuUs = 0.0;
    };

    struct SlotNote {
      VrFdSlot slot;
      int32_t  stage = -1;   // the record it showed (-1 none)
      uint64_t group = 0;
      bool     fresh = false;   // a picture new in this slot
    };

    std::vector<Cap>      q_caps;
    std::vector<Meta>     q_metas;
    std::vector<SlotNote> q_slots;
    uint64_t q_missed[StageCount] = { }, q_skipGpu[StageCount] = { }, q_noBlit[StageCount] = { };
    double   q_cpuUs = 0.0;
    uint64_t q_cpuN = 0;
    bool     q_gpuLimited = false;

    // ---- the recording threads' own ----
    uint64_t g_gameFrame = 0;                 // the game's thread (game / host)
    bool     g_gameTake = true;               // (the frame's eyes recorded or skipped together)
    Lens     g_gameLens[2];                   // the last lenses of the game stage (for 'submit' when no other)
    std::atomic<bool> g_gameLensOk { false };
    std::mutex g_lensMutex;
    uint64_t g_fillGroup = 0;                 // the fill thread (submit / gen)
    uint64_t g_slotSubmit = 0, g_slotGen = 0, g_lastSubmit = 0, g_lastGen = 0;
    uint64_t g_genCount = 0;
    Lens     g_genLens[2];
    bool     g_genLensOk = false;

    // ---- auto marks (any thread) ----
    std::mutex g_markMutex;
    uint32_t   g_markNo = 0;
    int64_t    g_markAt = 0;
    uint64_t   g_markSuppressed = 0;
    std::atomic<uint32_t> g_marksWin { 0 };

    // ---- the worker ----
    std::thread             g_worker;
    std::mutex              g_wm;
    std::condition_variable g_wcv;
    bool                    g_stop = false;
    char                    w_stamp[32] = { };

    struct Rec {
      bool     used = false;
      uint64_t n = 0;              // the record's number (all stages)
      Meta     meta;
      bool     eyeIn[2] = { };
      uint32_t entry[2] = { }, seq[2] = { };
      int64_t  capQpc = 0, readyQpc = 0;
      double   cpuUs = 0.0, gpuUs[2] = { -1.0, -1.0 };
      bool     ok = false;
      float    small[2][Small * Small];
      float    lum[2] = { };
      // the checks
      bool     stereoOk = false, noLens = false;
      StereoOut st;
      float    tanPerPx = 0.0f, ipdMm = 0.0f, relDeg = 0.0f;
      int64_t  partner = -1;       // the same frame at the stage before (record number)
      uint32_t partnerStage = 0;
      float    xd[2] = { -1.0f, -1.0f }, xdx[2] = { }, xdy[2] = { };
      int64_t  bestN[2] = { -1, -1 };
      bool     split = false, genShiftClear = false;
      int64_t  prev = -1;          // the same stage's record before
      float    td[2] = { -1.0f, -1.0f }, tdx[2] = { }, tdy[2] = { };
      uint32_t fire = 0;
      std::string why;
      uint8_t  eyeGuess = 0;       // 1 left, 2 right
      int32_t  rgb = -1;           // its colours' place in the stage's colour ring
      // the slot that showed it (submit / gen)
      bool     slotSet = false;
      VrFdSlot slot;
    };

    enum Fire : uint32_t { FVert = 1, FNeg = 2, FBad = 4, FCross = 8, FSplit = 16, FGenShift = 32 };

    std::vector<Rec*> w_pending;
    Rec*     w_done[StageCount][DoneRing] = { };
    uint32_t w_doneAt[StageCount] = { };
    uint64_t w_recN = 0;
    std::vector<uint8_t> w_rgb[StageCount][RgbKeep];   // 256x256 RGB x 2 eyes
    uint32_t w_rgbAt[StageCount] = { };
    uint64_t w_rgbOwner[StageCount][RgbKeep] = { };
    RectMap* w_maps[StageCount] = { };
    uint8_t  w_lum[2][Src * Src], w_grid[2][Grid * Grid];
    float    w_ipd = 0.064f;
    Quat     w_rel;
    bool     w_relOk = false;
    float    w_base[StageCount][5][BaseN] = { };   // vfrac negfrac badfrac relMed cross-max
    uint32_t w_baseN[StageCount] = { };
    float    w_p95[StageCount][5] = { };

    struct SlotRec { SlotNote note; uint64_t n = 0; int64_t recN = -1; };
    SlotRec  w_slots[SlotRingN];
    uint64_t w_slotN = 0;

    struct PendingEvent {
      uint32_t number = 0;
      int64_t  recN = -1;
      uint32_t stage = 0;
      uint64_t slotsAt = 0;       // w_slotN when it fired
      int64_t  at = 0;
      bool     dump = false;
    };
    std::vector<PendingEvent> w_events;
    uint32_t w_eventN = 0, w_dumps = 0;
    int64_t  w_lastEvent = 0, w_lastDump = 0;
    std::deque<int64_t> w_dumpTimes;
    uint64_t w_suppressed = 0, w_suppressedSince = 0;
    // 08/12 (marks1649-0812, d3d9.vrEyeFaultNearSkip; 0017 log: 171 fires 'no match', all with the hands / the gun / the sword a few cm from
    // the eyes - near 9-37 of ~210 tiles - and at the game stage itself: occlusion and disparity past the search, normal stereo): the
    // 'no match' check skipped when the near tiles are this % of the textured ones or more (0 = never); counted in 'near_skip'
    std::atomic<int32_t> g_nearSkipPct { 8 };
    std::atomic<uint64_t> g_nearSkipped { 0 };
    std::wstring w_dir;
    bool     w_dirMade = false, w_dirFailed = false;

    struct Window {
      int64_t  from = 0;
      uint64_t caps[StageCount] = { }, recs[StageCount] = { }, checks[StageCount] = { }, noLens[StageCount] = { }, late = 0, oneEyed = 0;
      uint64_t fire[StageCount] = { }, fireEye[3] = { }, events = 0, suppressed = 0, dumps = 0;
      double   vf[StageCount] = { }, ng[StageCount] = { }, bd[StageCount] = { }, rl[StageCount] = { }, la[StageCount] = { }, dm[StageCount] = { };
      double   xs[StageCount] = { }, xl[StageCount] = { }, xr[StageCount] = { };
      uint64_t xn[StageCount] = { };
      double   gpuUs = 0.0, gpuMost = 0.0, workerUs = 0.0;
      uint64_t gpuN = 0, submits = 0;
    } w_win;

    // ---------------------------------------------------------------------------------------------------------------------------
    int32_t takeEntry(uint32_t& seq) {   // (g_m held)
      const uint32_t e = g_nextEntry;
      if (g_entries[e].busy)
        return -1;
      g_nextEntry = (e + 1) % EntryCount;
      seq = ++g_seq;
      if (!seq)
        seq = ++g_seq;
      g_entries[e].seq  = seq;
      g_entries[e].busy = true;
      g_entries[e].at   = qpcNow();
      return int32_t(e);
    }

    void imageBarrier(VkCommandBuffer cmd, VkImage image, uint32_t level, uint32_t levels, uint32_t layer, uint32_t layers, VkImageLayout from,
        VkImageLayout to, VkAccessFlags srcAccess, VkAccessFlags dstAccess, VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage) {
      VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
      b.srcAccessMask = srcAccess;
      b.dstAccessMask = dstAccess;
      b.oldLayout = from;
      b.newLayout = to;
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = image;
      b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, level, levels, layer, layers };
      g_vk.barrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    // One eye (the source in TRANSFER_SRC_OPTIMAL or GENERAL) into layer `eye` of the stage's image, halved to 256, copied to entry e
    void recordEye(VkCommandBuffer cmd, VkImage src, VkImageLayout srcLayout, uint32_t width, uint32_t height, bool linear, const Work& w,
        uint32_t eye, uint32_t e, uint32_t seq) {
      if (g_queries) {
        g_vk.resetQueries(cmd, g_queries, e * 2, 2);
        g_vk.timestamp(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, g_queries, e * 2);
      }

      imageBarrier(cmd, w.image, 0, 2, eye, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

      VkImageBlit r = { };
      r.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      r.srcOffsets[1]  = { int32_t(width), int32_t(height), 1 };
      r.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, eye, 1 };
      r.dstOffsets[1]  = { int32_t(TopSize), int32_t(TopSize), 1 };
      g_vk.blit(cmd, src, srcLayout, w.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r, linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);

      imageBarrier(cmd, w.image, 0, 1, eye, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
      VkImageBlit h = { };
      h.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, eye, 1 };
      h.srcOffsets[1]  = { int32_t(TopSize), int32_t(TopSize), 1 };
      h.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 1, eye, 1 };
      h.dstOffsets[1]  = { int32_t(Src), int32_t(Src), 1 };
      g_vk.blit(cmd, w.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, w.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &h, VK_FILTER_LINEAR);
      imageBarrier(cmd, w.image, 1, 1, eye, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

      VkBufferImageCopy c = { };
      c.bufferOffset = EntryBytes * e;
      c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 1, eye, 1 };
      c.imageExtent = { uint32_t(Src), uint32_t(Src), 1 };
      g_vk.copyToBuffer(cmd, w.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_buf, 1, &c);

      if (g_queries)
        g_vk.timestamp(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, g_queries, e * 2 + 1);

      VkBufferMemoryBarrier bb = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
      bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      bb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      bb.buffer = g_buf;
      bb.offset = EntryBytes * e;
      bb.size   = EntryBytes;
      g_vk.barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &bb, 0, nullptr);
      g_vk.fillBuffer(cmd, g_buf, MarkerBase + VkDeviceSize(e) * 4, 4, seq);
      bb.offset = 0;
      bb.size   = VK_WHOLE_SIZE;
      bb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
      g_vk.barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &bb, 0, nullptr);
    }

    // The picture made readable by a blit (its writes before waited for), read, and left as it was; false: not recorded (counted)
    bool captureEye(uint32_t stage, VkCommandBuffer cmd, uint32_t eye, VkImage image, VkImageLayout layout, VkFormat format, uint32_t width,
        uint32_t height, uint64_t group, double startUs = 0.0) {
      const int64_t t0 = qpcNow();
      const FormatInfo fi = formatInfo(format);
      const Work* w = fi.blit ? workOf(stage, isSrgb(format)) : nullptr;

      if (!w || !image || !cmd || !width || !height || eye > 1) {
        std::lock_guard<std::mutex> lock(g_m);
        q_noBlit[stage]++;
        return false;
      }

      uint32_t seq = 0;
      int32_t e = -1;
      {
        std::lock_guard<std::mutex> lock(g_m);
        e = takeEntry(seq);
        if (e < 0) {
          q_missed[stage]++;
          return false;
        }
      }

      const bool move = layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && layout != VK_IMAGE_LAYOUT_GENERAL;
      const VkImageLayout readAs = move ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : layout;
      imageBarrier(cmd, image, 0, 1, 0, 1, layout, readAs, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
      recordEye(cmd, image, readAs, width, height, fi.linear, *w, eye, uint32_t(e), seq);
      // (what comes after waits for our read: a layout change or a write of the picture)
      imageBarrier(cmd, image, 0, 1, 0, 1, readAs, layout, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);

      Cap c;
      c.stage = stage;
      c.eye = eye;
      c.entry = uint32_t(e);
      c.seq = seq;
      c.group = group;
      c.qpc = t0;
      c.cpuUs = startUs + double(qpcNow() - t0) * 1e6 / qpcFreq();
      std::lock_guard<std::mutex> lock(g_m);
      q_caps.push_back(c);
      q_cpuUs += c.cpuUs;
      q_cpuN++;
      return true;
    }

    bool gpuLimitedNow() {
      const double idle = vrStatsGpuIdleRecent();
      return idle >= 0.0 && idle < GpuIdleLimit;
    }

    void noteGpuLimit(bool limited) {
      static bool was = false;
      static uint32_t lines = 0;
      if (limited == was)
        return;
      was = limited;
      {
        std::lock_guard<std::mutex> lock(g_m);
        q_gpuLimited = limited;
      }
      if (lines < 20) {
        lines++;
        Logger::info(limited
          ? str::format("VR: EyeFault: the GPU is the limit (idle ", r1(vrStatsGpuIdleRecent()), " %, under ", GpuIdleLimit, " %): the game, host and gen stages read every 2nd frame (submit every frame)")
          : std::string("VR: EyeFault: the GPU is no longer the limit: every frame read again"));
      }
    }

    void pushMeta(const Meta& m) {
      std::lock_guard<std::mutex> lock(g_m);
      q_metas.push_back(m);
    }

    void lensFromFov(const VrFgView& v, Lens& l) {
      l.l = std::tan(v.fov[0]);
      l.r = std::tan(v.fov[1]);
      l.t = std::tan(v.fov[2]);
      l.b = std::tan(v.fov[3]);
    }

    void poseOf(const VrFgView& v, float o[7]) {
      for (uint32_t k = 0; k < 4; k++) o[k] = v.orientation[k];
      for (uint32_t k = 0; k < 3; k++) o[4 + k] = v.position[k];
    }

    // ---- the worker ------------------------------------------------------------------------------------------------------------
    Rec* doneAt(uint32_t stage, uint32_t back) {   // 0 = the newest
      if (back >= DoneRing)
        return nullptr;
      Rec* r = w_done[stage][(w_doneAt[stage] + DoneRing - 1 - back) % DoneRing];
      return r && r->used ? r : nullptr;
    }

    Rec* recByN(int64_t n) {
      if (n < 0)
        return nullptr;
      for (uint32_t s = 0; s < StageCount; s++)
        for (uint32_t i = 0; i < DoneRing; i++) {
          Rec* r = w_done[s][i];
          if (r && r->used && int64_t(r->n) == n)
            return r;
        }
      return nullptr;
    }

    Rec* recByGroup(uint32_t stage, uint64_t group) {
      for (Rec* r : w_pending)
        if (r->meta.stage == stage && r->meta.group == group)
          return r;
      for (uint32_t i = 0; i < DoneRing; i++) {
        Rec* r = w_done[stage][i];
        if (r && r->used && r->meta.group == group)
          return r;
      }
      return nullptr;
    }

    void mergeMeta(Meta& into, const Meta& m) {
      if (m.lensOk) { into.lensOk = true; std::memcpy(into.lens, m.lens, sizeof(m.lens)); }
      if (m.poseOk) { into.poseOk = true; std::memcpy(into.pose, m.pose, sizeof(m.pose)); }
      if (m.oldPoseOk) { into.oldPoseOk = true; std::memcpy(into.oldPose, m.oldPose, sizeof(m.oldPose)); }
      for (uint32_t e = 0; e < 2; e++) {
        if (m.eyeSet[e]) {
          into.eyeSet[e] = true;
          into.eye[e] = m.eye[e];
          into.objDraws[e] = m.objDraws[e];
          into.objFrame[e] = m.objFrame[e];
          into.lens[e] = m.lens[e];
        }
      }
      if (into.eyeSet[0] && into.eyeSet[1]) into.lensOk = true;
      if (m.stage == SGen) {
        into.dtNs = m.dtNs; into.displayNs = m.displayNs; into.fromNs = m.fromNs; into.phase = m.phase; into.fgFrame = m.fgFrame;
      }
      if (!into.qpc) into.qpc = m.qpc;
    }

    void p95Update(uint32_t s) {
      const uint32_t n = std::min(w_baseN[s], BaseN);
      if (n < BaseLearn) {
        for (uint32_t k = 0; k < 5; k++) w_p95[s][k] = 0.0f;
        return;
      }
      std::vector<float> v(n);
      for (uint32_t k = 0; k < 5; k++) {
        std::memcpy(v.data(), w_base[s][k], n * sizeof(float));
        std::nth_element(v.begin(), v.begin() + (n * 95) / 100, v.end());
        w_p95[s][k] = v[(n * 95) / 100];
      }
    }

    void baseAdd(uint32_t s, const float val[5]) {
      const uint32_t i = w_baseN[s] % BaseN;
      for (uint32_t k = 0; k < 5; k++) w_base[s][k][i] = val[k];
      w_baseN[s]++;
      if (w_baseN[s] % 64 == 0 || w_baseN[s] == BaseLearn)
        p95Update(s);
    }

    // the eyes' lenses and rotation for the stereo grid
    bool stereoGeometry(Rec& r, Lens lens[2], Quat& rel) {
      bool ok = r.meta.lensOk;
      if (ok) {
        lens[0] = r.meta.lens[0];
        lens[1] = r.meta.lens[1];
      } else if (r.meta.stage == SSubmit && g_gameLensOk.load()) {
        std::lock_guard<std::mutex> lock(g_lensMutex);
        lens[0] = g_gameLens[0];
        lens[1] = g_gameLens[1];
        ok = true;
      } else if (r.meta.stage == SSubmit && r.slotSet) {
        ok = false;
      }

      // the right eye's rotation into the left's (conj(qL) * qR) and the eyes' distance, from the poses this record has, else the last
      const float (*pose)[7] = r.meta.poseOk ? r.meta.pose : r.slotSet ? r.slot.image : nullptr;
      if (pose && (pose[0][3] != 0.0f || pose[0][0] != 0.0f)) {
        const Quat qL = { pose[0][0], pose[0][1], pose[0][2], pose[0][3] }, qR = { pose[1][0], pose[1][1], pose[1][2], pose[1][3] };
        const float nL = std::sqrt(qL.x * qL.x + qL.y * qL.y + qL.z * qL.z + qL.w * qL.w), nR = std::sqrt(qR.x * qR.x + qR.y * qR.y + qR.z * qR.z + qR.w * qR.w);
        if (nL > 0.5f && nR > 0.5f) {
          Quat q = qMul(qConj(qL), qR);
          const float nq = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
          q = { q.x / nq, q.y / nq, q.z / nq, q.w / nq };
          if (qAngleDeg(q) < 20.0f) {
            // (rounded: the grid is made again only when the eyes' rotation really changes)
            auto rd = [] (float x) { return std::round(x * 2000.0f) / 2000.0f; };
            w_rel = { rd(q.x), rd(q.y), rd(q.z), rd(q.w) };
            w_relOk = true;
          }
          const float dx = pose[1][4] - pose[0][4], dy = pose[1][5] - pose[0][5], dz = pose[1][6] - pose[0][6];
          const float ipd = std::sqrt(dx * dx + dy * dy + dz * dz);
          if (ipd > 0.04f && ipd < 0.09f)
            w_ipd = ipd;
        }
      }
      rel = w_relOk ? w_rel : Quat();
      return ok;
    }

    void analyse(Rec& r) {
      const uint32_t s = r.meta.stage;
      for (uint32_t e = 0; e < 2; e++) {
        r.lum[e] = 0.0f;
        toSmall(w_lum[e], r.small[e]);
        r.lum[e] = meanOf(r.small[e], Small * Small);
      }

      // (1) the stereo check
      Lens lens[2];
      Quat rel;
      if (stereoGeometry(r, lens, rel)) {
        if (!w_maps[s])
          w_maps[s] = new RectMap();
        if (buildMap(*w_maps[s], lens[0], lens[1], rel)) {
          const RectMap& m = *w_maps[s];
          rectify(w_lum[0], m.lx, m.ly, w_grid[0]);
          rectify(w_lum[1], m.rx, m.ry, w_grid[1]);
          const int dMax = std::min(24, int(std::ceil(w_ipd / 0.25f / m.tanPerPx)) + 1);
          stereo(w_grid[0], w_grid[1], -3, dMax, 2, r.st);
          r.stereoOk = true;
          r.tanPerPx = m.tanPerPx;
          r.ipdMm = w_ipd * 1000.0f;
          r.relDeg = qAngleDeg(rel);
        }
      } else {
        r.noLens = true;
      }

      // (2) the stage before, the same frame
      auto crossWith = [&] (Rec* p, bool shift) {
        if (!p || !p->ok)
          return;
        r.partner = int64_t(p->n);
        r.partnerStage = p->meta.stage;
        for (uint32_t e = 0; e < 2; e++) {
          int dx = 0, dy = 0;
          float d = 0.0f, d0 = 0.0f;
          if (shift) {
            bestShift(p->small[e], r.small[e], 3, dx, dy, d, d0, 2);
          } else {
            d = diffAt(p->small[e], r.small[e], 0, 0, 2);
          }
          r.xd[e] = d;
          r.xdx[e] = float(dx);
          r.xdy[e] = float(dy);
        }
      };

      const int64_t maxAge = int64_t(0.4 * qpcFreq());
      if (s == SHost) {
        crossWith(recByGroup(SGame, r.meta.group), false);
      } else if (s == SSubmit || s == SGen) {
        // the newest records of the stage before within 0.4 s: the one both eyes match best is this frame's source; each eye's own best too
        const uint32_t from = s == SGen ? uint32_t(SSubmit) : (doneAt(SHost, 0) && r.capQpc - doneAt(SHost, 0)->capQpc < maxAge ? uint32_t(SHost) : uint32_t(SGame));
        Rec* best = nullptr;
        float bestSum = 1e9f, eyeBest[2] = { 1e9f, 1e9f };
        Rec* eyeRec[2] = { };
        for (uint32_t back = 0; back < 6; back++) {
          Rec* p = doneAt(from, back);
          if (!p || !p->ok || r.capQpc - p->capQpc > maxAge || p->capQpc > r.capQpc)
            continue;
          float d[2];
          for (uint32_t e = 0; e < 2; e++) {
            d[e] = diffAt(p->small[e], r.small[e], 0, 0, 2, 2);
            if (d[e] < eyeBest[e]) { eyeBest[e] = d[e]; eyeRec[e] = p; }
          }
          if (d[0] + d[1] < bestSum) { bestSum = d[0] + d[1]; best = p; }
        }
        crossWith(best, s == SGen);
        if (s == SGen && best && r.partner >= 0) {
          // an eye moved apart only if each eye is clearly better at its own shift than at the other's
          const uint32_t m = std::fabs(r.xdx[1]) + std::fabs(r.xdy[1]) > std::fabs(r.xdx[0]) + std::fabs(r.xdy[0]) ? 1u : 0u;
          const float alt = diffAt(best->small[m], r.small[m], int(r.xdx[1 - m]), int(r.xdy[1 - m]), 3, 2);
          r.genShiftClear = alt >= 1.3f * r.xd[m] + 1.0f;
        }
        if (eyeRec[0] && eyeRec[1]) {
          r.bestN[0] = int64_t(eyeRec[0]->n);
          r.bestN[1] = int64_t(eyeRec[1]->n);
          if (eyeRec[0] != eyeRec[1]) {
            // each eye's best frame clearly better than the other eye's best, and the two frames really different
            const float a0 = diffAt(eyeRec[1]->small[0], r.small[0], 0, 0, 2, 2), a1 = diffAt(eyeRec[0]->small[1], r.small[1], 0, 0, 2, 2);
            const float frames = 0.5f * (diffAt(eyeRec[0]->small[0], eyeRec[1]->small[0], 0, 0, 2, 2) + diffAt(eyeRec[0]->small[1], eyeRec[1]->small[1], 0, 0, 2, 2));
            r.split = s == SSubmit && frames >= SplitFrames && a0 >= SplitFactor * eyeBest[0] + SplitAdd && a1 >= SplitFactor * eyeBest[1] + SplitAdd;
          }
        }
      }

      // (3) the same stage's picture before
      if (Rec* p = doneAt(s, 0)) {
        if (p->ok && r.capQpc - p->capQpc < maxAge) {
          r.prev = int64_t(p->n);
          for (uint32_t e = 0; e < 2; e++) {
            int dx, dy;
            float d0;
            bestShift(p->small[e], r.small[e], 3, dx, dy, r.td[e], d0, 2);
            r.tdx[e] = float(dx);
            r.tdy[e] = float(dy);
          }
        }
      }

      // the faults
      const float* p95 = w_p95[s];
      std::string why;
      auto add = [&] (uint32_t bit, const std::string& text) { r.fire |= bit; why += (why.empty() ? "" : "; ") + text; };
      const bool menu = r.slotSet && (r.slot.menu || r.slot.mode == VrFdMode::Menu);

      if (r.stereoOk && r.st.textured >= MinTextured && !menu) {
        if (r.st.vfrac >= std::max(VertFloor, p95[0] + VertOver))
          add(FVert, str::format("stereo: ", int(r.st.vfrac * 100.0f), "% of the right eye's tiles match the left ", r1(r.st.vMean),
            " rows off (", r1(r.st.vMean * r.tanPerPx * 57.29578f * 60.0f), "' of arc; the session's 95% ", int(p95[0] * 100.0f), "%)"));
        if (r.st.negfrac >= std::max(NegFloor, p95[1] + NegOver))
          add(FNeg, str::format("stereo: ", int(r.st.negfrac * 100.0f), "% of the tiles at a NEGATIVE disparity (impossible: one eye turned / from another time; median column ",
            r1(r.st.dMed), ", the session's 95% ", int(p95[1] * 100.0f), "%)"));
        const int32_t nearPct = g_nearSkipPct.load(std::memory_order_relaxed);   // 08/12 (marks1649-0812)
        const bool nearContent = nearPct > 0 && r.st.textured > 0 && r.st.nearT * 100 >= nearPct * r.st.textured;
        const bool badNow = r.st.badfrac >= std::max(BadFloor, p95[2] + BadOver) && r.st.relMed >= std::max(RelFloor, p95[3] + RelOver);

        if (badNow && nearContent)
          g_nearSkipped++;

        if (badNow && !nearContent)
          add(FBad, str::format("stereo: ", int(r.st.badfrac * 100.0f), "% of the tiles match NOTHING in the other eye (relative difference ", r2(r.st.relMed),
            ", brightness left - right ", r1(r.st.lumAll), "; the session's 95% ", int(p95[2] * 100.0f), "% / ", r2(p95[3]), ")"));
      }

      const float mx = std::max(r.xd[0], r.xd[1]), mn = std::min(r.xd[0], r.xd[1]);
      if (r.partner >= 0 && mn >= 0.0f && !menu && mx >= std::max(CrossFloor, CrossOverBase * p95[4]) && mx >= CrossFactor * mn + CrossAdd)
        add(FCross, str::format("the ", r.xd[1] > r.xd[0] ? "RIGHT" : "LEFT", " eye changed by this stage alone: against the ", StageNames[r.partnerStage],
          " stage's same frame left ", r1(r.xd[0]), ", right ", r1(r.xd[1]), " (0..255 at 64 px; the session's 95% ", r1(p95[4]), ")"));

      if (s == SGen && r.partner >= 0 && !menu && r.genShiftClear && (std::fabs(r.xdx[0] - r.xdx[1]) >= GenEyeShift || std::fabs(r.xdy[0] - r.xdy[1]) >= GenEyeShift))
        add(FGenShift, str::format("the generated eyes moved apart from their source: left ", r.xdx[0], " / ", r.xdy[0], " px, right ", r.xdx[1], " / ", r.xdy[1], " px (64 px)"));

      if (r.split && !menu) {
        const Rec* a = recByN(r.bestN[0]);
        const Rec* b = recByN(r.bestN[1]);
        const bool rightOlder = a && b && b->n < a->n;
        add(FSplit, str::format("the eyes show DIFFERENT frames: left = ", StageNames[r.partnerStage], " #", r.bestN[0], ", right = #", r.bestN[1],
          " (the ", rightOlder ? "RIGHT" : "LEFT", " one older)"));
      }

      // which eye
      if (r.fire) {
        if ((r.fire & FCross) && mx >= 2.0f * mn + 4.0f)
          r.eyeGuess = r.xd[1] > r.xd[0] ? 2 : 1;
        else if (r.fire & FSplit) {
          const Rec* a = recByN(r.bestN[0]);
          const Rec* b = recByN(r.bestN[1]);
          r.eyeGuess = a && b ? (b->n < a->n ? 2 : 1) : 0;
        } else if (r.fire & FGenShift)
          r.eyeGuess = std::fabs(r.xdx[1]) + std::fabs(r.xdy[1]) > std::fabs(r.xdx[0]) + std::fabs(r.xdy[0]) ? 2 : 1;
        else if (r.td[0] >= 0.0f && r.td[1] >= 0.0f && std::max(r.td[0], r.td[1]) >= 1.8f * std::min(r.td[0], r.td[1]) + 3.0f)
          r.eyeGuess = r.td[1] > r.td[0] ? 2 : 1;
        else if (r.partner >= 0 && mn >= 0.0f && mx >= 1.8f * mn + 3.0f)
          r.eyeGuess = r.xd[1] > r.xd[0] ? 2 : 1;
        r.why = why;
      }

      // the baselines (after the checks: a fault does not raise its own bar)
      if (r.stereoOk && r.st.textured >= MinTextured && !r.fire) {
        const float v[5] = { r.st.vfrac, r.st.negfrac, r.st.badfrac, r.st.relMed, r.partner >= 0 ? mx : 0.0f };
        baseAdd(s, v);
      }

      // the window
      w_win.checks[s]++;
      if (r.stereoOk && r.st.textured >= MinTextured) {
        w_win.vf[s] += r.st.vfrac; w_win.ng[s] += r.st.negfrac; w_win.bd[s] += r.st.badfrac; w_win.rl[s] += r.st.relMed;
        w_win.la[s] += r.st.lumAll; w_win.dm[s] += r.st.dMed;
      }
      if (r.noLens)
        w_win.noLens[s]++;
      if (r.partner >= 0 && mn >= 0.0f) {
        w_win.xs[s] += mx; w_win.xl[s] += r.xd[0]; w_win.xr[s] += r.xd[1]; w_win.xn[s]++;
      }
    }

    std::string poseText(const float p[7]) {
      // the position in mm and the heading / pitch in degrees (OpenXR: -z ahead, +y up)
      const float x = p[0], y = p[1], z = p[2], w = p[3];
      const float fx = -(2.0f * (x * z + w * y)), fy = -(2.0f * (y * z - w * x)), fz = -(1.0f - 2.0f * (x * x + y * y));
      const float yaw = std::atan2(-fx, -fz) * 57.29578f, pitch = std::asin(std::max(-1.0f, std::min(1.0f, fy))) * 57.29578f;
      return str::format(int(std::lround(p[4] * 1000.0f)), ",", int(std::lround(p[5] * 1000.0f)), ",", int(std::lround(p[6] * 1000.0f)), "mm@", r1(yaw), "/", r1(pitch));
    }

    std::string lensText(const Lens& l) {
      return str::format(r3(l.l), "/", r3(l.r), "/", r3(l.t), "/", r3(l.b));
    }

    std::string recLine(uint32_t number, const char* kind, int64_t rel, const Rec& r) {
      std::string s = str::format("VR: EyeFault #", number, " ", kind, " ", rel >= 0 ? "+" : "", rel, " ", StageNames[r.meta.stage], " n=", r.n, " g=", r.meta.group,
        " ms=", r1(qpcMs(r.capQpc, r.readyQpc)));
      if (!r.ok)
        return s + " (one eye only: not checked)";
      if (r.stereoOk)
        s += str::format(" st tex=", r.st.textured, " vf=", r2(r.st.vfrac), " ng=", r2(r.st.negfrac), " bd=", r2(r.st.badfrac), " near=", r.st.nearT,
          " rel=", r2(r.st.relMed), " vm=", r1(r.st.vMean), " dm=", r1(r.st.dMed), " lumlr=", r1(r.st.lumAll), " ipd=", r1(r.ipdMm), " rot=", r2(r.relDeg));
      else
        s += r.noLens ? " st=no_lens" : " st=-";
      s += str::format(" lum=", r1(r.lum[0]), "/", r1(r.lum[1]));
      if (r.partner >= 0)
        s += str::format(" x=", StageNames[r.partnerStage], "#", r.partner, " xl=", r1(r.xd[0]), " xr=", r1(r.xd[1]),
          r.meta.stage == SGen ? str::format(" xs=", r.xdx[0], ",", r.xdy[0], "|", r.xdx[1], ",", r.xdy[1]) : std::string());
      if (r.bestN[0] >= 0 && r.bestN[0] != r.bestN[1])
        s += str::format(" best=", r.bestN[0], "|", r.bestN[1]);
      if (r.prev >= 0)
        s += str::format(" t=", r1(r.td[0]), "|", r1(r.td[1]), " ts=", r.tdx[0], ",", r.tdy[0], "|", r.tdx[1], ",", r.tdy[1]);
      if (r.meta.lensOk)
        s += str::format(" lens=", lensText(r.meta.lens[0]), "|", lensText(r.meta.lens[1]));
      for (uint32_t e = 0; e < 2; e++) {
        if (!r.meta.eyeSet[e])
          continue;
        const VrEfGameEye& g = r.meta.eye[e];
        s += str::format(" ", e ? "R" : "L", ":jit=", r2(g.jitter[0]), ",", r2(g.jitter[1]), " win=", g.window[2] ? str::format(g.window[2], "x", g.window[3], "@", g.window[0], ",", g.window[1]) : std::string("all"),
          g.reset ? " RESET" : "", " ", g.renderW, "x", g.renderH, "->", g.outW, "x", g.outH, g.async ? " async" : "", " obj=", r.meta.objDraws[e], "@", r.meta.objFrame[e]);
      }
      if (r.meta.poseOk)
        s += str::format(" pose=", poseText(r.meta.pose[0]), "|", poseText(r.meta.pose[1]));
      if (r.meta.stage == SGen)
        s += str::format(" dt_ms=", r2(double(r.meta.dtNs) * 1e-6), " phase=", r.meta.phase, " src_ms=", r2(double(r.meta.displayNs - r.meta.fromNs) * 1e-6), " fg=", r.meta.fgFrame);
      if (r.slotSet) {
        const VrFdSlot& f = r.slot;
        s += str::format(" slot=", f.slot, " o=", OriginNames[uint32_t(f.origin) % 7], " m=", ModeNames[uint32_t(f.mode) % 6], f.late ? " late" : "",
          " d=", f.depth, " skip=", f.skipped, " age_ms=", f.tookQpc && f.slotQpc ? r1(qpcMs(f.tookQpc, f.slotQpc)) : std::string("-"),
          " sent=", poseText(f.sent[0]), "|", poseText(f.sent[1]));
      }
      s += str::format(" gpu_us=", r.gpuUs[0] >= 0.0 ? r1(r.gpuUs[0]) : std::string("-"), "|", r.gpuUs[1] >= 0.0 ? r1(r.gpuUs[1]) : std::string("-"));
      if (r.fire)
        s += str::format(" FIRE=", r.eyeGuess == 2 ? "R" : r.eyeGuess == 1 ? "L" : "?");
      return s;
    }

    // ---- PNG --------------------------------------------------------------------------------------------------------------------
    uint32_t crc32(const uint8_t* p, size_t n, uint32_t c) {
      static uint32_t table[256];
      static bool made = false;
      if (!made) {
        for (uint32_t i = 0; i < 256; i++) {
          uint32_t x = i;
          for (int k = 0; k < 8; k++) x = (x & 1) ? 0xEDB88320u ^ (x >> 1) : x >> 1;
          table[i] = x;
        }
        made = true;
      }
      c = ~c;
      for (size_t i = 0; i < n; i++)
        c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
      return ~c;
    }

    void put32(std::vector<uint8_t>& v, uint32_t x) {
      v.push_back(uint8_t(x >> 24)); v.push_back(uint8_t(x >> 16)); v.push_back(uint8_t(x >> 8)); v.push_back(uint8_t(x));
    }

    void chunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data) {
      put32(out, uint32_t(data.size()));
      const size_t at = out.size();
      out.insert(out.end(), type, type + 4);
      out.insert(out.end(), data.begin(), data.end());
      put32(out, crc32(out.data() + at, data.size() + 4, 0));
    }

    bool writePng(const std::wstring& path, uint32_t w, uint32_t h, const uint8_t* rgb) {
      std::vector<uint8_t> raw;
      raw.reserve(size_t(w * 3 + 1) * h);
      for (uint32_t y = 0; y < h; y++) {
        raw.push_back(0);
        raw.insert(raw.end(), rgb + size_t(y) * w * 3, rgb + size_t(y + 1) * w * 3);
      }
      std::vector<uint8_t> z = { 0x78, 0x01 };
      for (size_t at = 0; at < raw.size(); ) {
        const size_t len = std::min<size_t>(65535, raw.size() - at);
        const bool last = at + len >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(uint8_t(len)); z.push_back(uint8_t(len >> 8));
        z.push_back(uint8_t(~len)); z.push_back(uint8_t((~len) >> 8));
        z.insert(z.end(), raw.begin() + at, raw.begin() + at + len);
        at += len;
      }
      uint32_t a = 1, b = 0;
      for (uint8_t c : raw) { a = (a + c) % 65521; b = (b + a) % 65521; }
      put32(z, (b << 16) | a);
      std::vector<uint8_t> png = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
      std::vector<uint8_t> ihdr;
      put32(ihdr, w); put32(ihdr, h);
      ihdr.push_back(8); ihdr.push_back(2); ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
      chunk(png, "IHDR", ihdr);
      chunk(png, "IDAT", z);
      chunk(png, "IEND", { });
      HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (f == INVALID_HANDLE_VALUE)
        return false;
      DWORD wrote = 0;
      const bool ok = WriteFile(f, png.data(), DWORD(png.size()), &wrote, nullptr) && wrote == png.size();
      CloseHandle(f);
      return ok;
    }

    bool dumpDir() {
      if (w_dirMade) return true;
      if (w_dirFailed) return false;
      wchar_t exe[MAX_PATH] = { };
      DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
      std::wstring dir(exe, n);
      const size_t slash = dir.find_last_of(L"\\/");
      dir = slash == std::wstring::npos ? std::wstring(L".") : dir.substr(0, slash);
      dir += L"\\fnvvr";
      CreateDirectoryW(dir.c_str(), nullptr);
      dir += L"\\eyefault";
      CreateDirectoryW(dir.c_str(), nullptr);
      std::wstring stamp;
      for (const char* p = w_stamp; *p; p++) stamp.push_back(wchar_t(*p));
      dir += L"\\" + stamp;
      if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        w_dirFailed = true;
        Logger::warn("VR: EyeFault: the PNG folder (<game>\\fnvvr\\eyefault\\<session>) could not be made: no pictures saved");
        return false;
      }
      w_dir = dir;
      w_dirMade = true;
      return true;
    }

    bool dumpRec(uint32_t number, const Rec& r, const char* tag) {
      if (r.rgb < 0 || w_rgbOwner[r.meta.stage][r.rgb] != r.n || !dumpDir())
        return false;
      const std::vector<uint8_t>& src = w_rgb[r.meta.stage][r.rgb];
      if (src.size() != size_t(Src) * Src * 3 * 2)
        return false;
      std::vector<uint8_t> out(size_t(Src) * 2 * Src * 3);
      for (uint32_t y = 0; y < uint32_t(Src); y++)
        for (uint32_t e = 0; e < 2; e++)
          std::memcpy(out.data() + (size_t(y) * Src * 2 + e * Src) * 3, src.data() + (size_t(e) * Src * Src + size_t(y) * Src) * 3, size_t(Src) * 3);
      char name[96];
      std::snprintf(name, sizeof(name), "\\ef%u_%s_%s_n%llu.png", unsigned(number), StageNames[r.meta.stage], tag, (unsigned long long) r.n);
      std::wstring wname;
      for (const char* q = name; *q; q++) wname.push_back(wchar_t(*q));
      return writePng(w_dir + wname, Src * 2, Src, out.data());
    }

    // ---- the events -------------------------------------------------------------------------------------------------------------
    // the frame's chain through the stages (game -> host -> submit -> gen), each found from the one after by its partner
    void chainOf(Rec* r, Rec* chain[StageCount]) {
      for (uint32_t s = 0; s < StageCount; s++) chain[s] = nullptr;
      chain[r->meta.stage] = r;
      Rec* at = r;
      while (at && at->partner >= 0) {
        Rec* p = recByN(at->partner);
        if (!p || p->meta.stage >= at->meta.stage)
          break;
        chain[p->meta.stage] = p;
        at = p;
      }
      if (chain[SHost] && !chain[SGame])
        chain[SGame] = recByGroup(SGame, chain[SHost]->meta.group);
    }

    void emitEvent(const PendingEvent& ev) {
      Rec* r = recByN(ev.recN);
      if (!r) {
        Logger::info(str::format("VR: Event eyefault #", ev.number, ": its record left the ring before it was written (the worker too slow)"));
        return;
      }

      Rec* chain[StageCount];
      chainOf(r, chain);
      // the first stage where it shows: the earliest record of the chain that fired (else this one)
      uint32_t first = r->meta.stage;
      for (uint32_t s = 0; s < StageCount; s++)
        if (chain[s] && chain[s]->fire) { first = s; break; }
      const Rec* f = chain[first];
      uint8_t eye = f->eyeGuess ? f->eyeGuess : r->eyeGuess;
      if (!eye)
        for (uint32_t s = 0; s < StageCount && !eye; s++)
          if (chain[s] && chain[s]->eyeGuess) eye = chain[s]->eyeGuess;

      std::string stages;
      for (uint32_t s = 0; s < StageCount; s++)
        stages += str::format(s ? " " : "", StageNames[s], "=", chain[s] ? (chain[s]->fire ? "FAULT" : "ok") : "-");

      Logger::info(str::format("VR: Event eyefault #", ev.number, ": ", eye == 2 ? "RIGHT" : eye == 1 ? "LEFT" : "UNKNOWN (both / which not proven)", " eye, first at stage ",
        StageNames[first], " | ", f->why.empty() ? r->why : f->why, " | stages: ", stages, " | n=", r->n,
        r->slotSet ? str::format(" slot=", r->slot.slot, " o=", OriginNames[uint32_t(r->slot.origin) % 7], " m=", ModeNames[uint32_t(r->slot.mode) % 6]) : std::string(),
        " | ", w_suppressedSince, " suppressed since the event before; the chain, the frames round it and the slots ", -SlotsBefore, "..+", SlotsAfter, " below"));
      w_suppressedSince = 0;

      // the chain
      for (uint32_t s = 0; s < StageCount; s++)
        if (chain[s])
          Logger::info(recLine(ev.number, "chain", 0, *chain[s]));

      // the game / host frames round it (3 before, 2 after)
      for (uint32_t s = SGame; s <= SHost; s++) {
        Rec* c = chain[s];
        if (!c) continue;
        for (int64_t rel = -3; rel <= 2; rel++) {
          if (!rel) continue;
          Rec* o = recByGroup(s, uint64_t(int64_t(c->meta.group) + rel));
          if (o && o->ok)
            Logger::info(recLine(ev.number, "frame", rel, *o));
        }
      }

      // the slots round the one that showed it
      int64_t center = -1;
      for (uint64_t k = w_slotN > SlotRingN ? w_slotN - SlotRingN : 0; k < w_slotN; k++) {
        const SlotRec& sr = w_slots[k % SlotRingN];
        if (sr.n == k && sr.recN >= 0 && (sr.recN == int64_t(r->n) || (chain[SSubmit] && sr.recN == int64_t(chain[SSubmit]->n)) || (chain[SGen] && sr.recN == int64_t(chain[SGen]->n)))) {
          center = int64_t(k);
          break;
        }
      }
      if (center < 0)
        center = int64_t(ev.slotsAt) - 1;
      for (int64_t rel = -SlotsBefore; rel <= SlotsAfter; rel++) {
        const int64_t k = center + rel;
        if (k < 0 || uint64_t(k) >= w_slotN || w_slotN - uint64_t(k) > SlotRingN)
          continue;
        const SlotRec& sr = w_slots[uint64_t(k) % SlotRingN];
        if (sr.n != uint64_t(k))
          continue;
        const VrFdSlot& sl = sr.note.slot;
        Rec* o = recByN(sr.recN);
        std::string line = str::format("VR: EyeFault #", ev.number, " slot ", rel >= 0 ? "+" : "", rel, " slot=", sl.slot, " o=", OriginNames[uint32_t(sl.origin) % 7],
          " m=", ModeNames[uint32_t(sl.mode) % 6], sl.late ? " late" : "", sr.note.fresh ? " new" : " again", " d=", sl.depth,
          " for_ms=", r1(double(sl.displayNs - sl.drawnForNs) * 1e-6), " age_ms=", sl.tookQpc && sl.slotQpc ? r1(qpcMs(sl.tookQpc, sl.slotQpc)) : std::string("-"),
          " gen_dt_ms=", r1(sl.genDtMs), " sent=", poseText(sl.sent[0]), "|", poseText(sl.sent[1]), " img=", poseText(sl.image[0]), "|", poseText(sl.image[1]));
        if (o)
          line += " | " + recLine(ev.number, "rec", 0, *o).substr(std::strlen("VR: EyeFault #") + std::to_string(ev.number).size() + 1);
        else
          line += sr.recN >= 0 ? str::format(" | rec n=", sr.recN, " (gone)") : std::string(" | (no picture read)");
        Logger::info(line);
      }

      // the pictures: each stage's record of the chain and the one before it
      if (ev.dump) {
        uint32_t saved = 0;
        for (uint32_t s = 0; s < StageCount; s++) {
          if (!chain[s]) continue;
          saved += dumpRec(ev.number, *chain[s], "0") ? 1 : 0;
          if (Rec* p = recByN(chain[s]->prev))
            saved += dumpRec(ev.number, *p, "before") ? 1 : 0;
        }
        w_win.dumps++;
        Logger::info(str::format("VR: EyeFault #", ev.number, " pictures: ", saved, " PNG (left | right, 256x256 each) in <game>\\fnvvr\\eyefault\\", w_stamp, "\\ef", ev.number, "_*.png"));
      }

      vrEyeFaultAutoMark(str::format("eyefault #", ev.number, ": ", eye == 2 ? "right" : eye == 1 ? "left" : "?", " eye at ", StageNames[first]).c_str());
    }

    void maybeEvent(Rec& r) {
      if (!r.fire)
        return;
      w_win.fire[r.meta.stage]++;
      w_win.fireEye[r.eyeGuess % 3]++;
      const int64_t now = r.readyQpc;
      if (w_eventN >= EventsMax || (w_lastEvent && double(now - w_lastEvent) / qpcFreq() < EventGapS)) {
        w_suppressed++;
        w_suppressedSince++;
        w_win.suppressed++;
        return;
      }
      PendingEvent ev;
      ev.number = ++w_eventN;
      ev.recN = int64_t(r.n);
      ev.stage = r.meta.stage;
      ev.slotsAt = w_slotN;
      ev.at = now;
      while (!w_dumpTimes.empty() && double(now - w_dumpTimes.front()) / qpcFreq() > 60.0)
        w_dumpTimes.pop_front();
      ev.dump = g_dump.load() && w_dumps < DumpsMax && w_dumpTimes.size() < DumpsPerMinute && (!w_lastDump || double(now - w_lastDump) / qpcFreq() >= DumpGapS);
      if (ev.dump) {
        w_dumps++;
        w_lastDump = now;
        w_dumpTimes.push_back(now);
      }
      w_lastEvent = now;
      w_win.events++;
      w_events.push_back(ev);
    }

    // ---- the worker's loop ------------------------------------------------------------------------------------------------------
    void takeQueues(std::vector<Cap>& caps, std::vector<Meta>& metas, std::vector<SlotNote>& slots) {
      std::lock_guard<std::mutex> lock(g_m);
      caps.swap(q_caps);
      metas.swap(q_metas);
      slots.swap(q_slots);
    }

    Rec* pendingFor(uint32_t stage, uint64_t group, bool make) {
      for (Rec* r : w_pending)
        if (r->meta.stage == stage && r->meta.group == group)
          return r;
      if (!make)
        return nullptr;
      Rec* r = new Rec();
      r->used = true;
      r->meta.stage = stage;
      r->meta.group = group;
      w_pending.push_back(r);
      return r;
    }

    void freeEntry(uint32_t e) {
      std::lock_guard<std::mutex> lock(g_m);
      g_entries[e].busy = false;
      g_entries[e].seq = 0;
    }

    void finish(Rec* r) {
      const uint32_t s = r->meta.stage;
      Rec*& slot = w_done[s][w_doneAt[s] % DoneRing];
      if (slot)
        delete slot;
      slot = r;
      w_doneAt[s] = (w_doneAt[s] + 1) % DoneRing;
    }

    void process() {
      std::vector<Cap> caps;
      std::vector<Meta> metas;
      std::vector<SlotNote> slots;
      takeQueues(caps, metas, slots);

      for (const Cap& c : caps) {
        Rec* r = pendingFor(c.stage, c.group, true);
        if (r->eyeIn[c.eye]) {   // (the same eye twice: the older dropped)
          freeEntry(r->entry[c.eye]);
        }
        r->eyeIn[c.eye] = true;
        r->entry[c.eye] = c.entry;
        r->seq[c.eye] = c.seq;
        if (!r->capQpc) r->capQpc = c.qpc;
        r->cpuUs += c.cpuUs;
        w_win.caps[c.stage]++;
      }

      for (const Meta& m : metas) {
        Rec* r = recByGroup(m.stage, m.group);
        if (!r) r = pendingFor(m.stage, m.group, true);
        mergeMeta(r->meta, m);
      }

      // the slots: which record each showed
      for (const SlotNote& sn : slots) {
        SlotRec& sr = w_slots[w_slotN % SlotRingN];
        sr.note = sn;
        sr.n = w_slotN;
        sr.recN = -1;
        if (sn.stage >= 0) {
          Rec* r = recByGroup(uint32_t(sn.stage), sn.group);
          if (r) {
            if (sn.fresh && !r->slotSet) {
              r->slot = sn.slot;
              r->slotSet = true;
            }
            sr.recN = int64_t(r->n);   // (0 until it has its number: set below when it is finished)
            if (!r->n) sr.recN = -int64_t(2 + w_slotN);   // (a placeholder: filled when the record gets its number)
          }
        }
        w_slotN++;
      }

      // the records whose eyes are in
      const int64_t now = qpcNow();
      for (size_t i = 0; i < w_pending.size(); ) {
        Rec* r = w_pending[i];
        bool ready = true, late = false;
        for (uint32_t e = 0; e < 2; e++) {
          if (!r->eyeIn[e]) { ready = false; continue; }
          const uint32_t marker = reinterpret_cast<volatile uint32_t*>(g_map + MarkerBase)[r->entry[e]];
          if (marker != r->seq[e]) {
            ready = false;
            if (qpcMs(r->capQpc, now) > 1000.0) late = true;
          }
        }
        // a record whose eyes never all come (an eye failed): dropped after 1 s
        if (!ready && (late || (r->capQpc && qpcMs(r->capQpc, now) > 1000.0) || (!r->capQpc && r->meta.qpc && qpcMs(r->meta.qpc, now) > 1000.0))) {
          for (uint32_t e = 0; e < 2; e++)
            if (r->eyeIn[e]) freeEntry(r->entry[e]);
          if (r->eyeIn[0] || r->eyeIn[1]) {
            if (late) w_win.late++; else w_win.oneEyed++;
          }
          delete r;
          w_pending.erase(w_pending.begin() + i);
          continue;
        }
        if (!ready) { i++; continue; }

        std::atomic_thread_fence(std::memory_order_acquire);   // (the pictures read after their markers)
        const int64_t t0 = qpcNow();
        r->readyQpc = t0;
        r->n = ++w_recN;
        r->ok = true;
        const uint32_t s = r->meta.stage;
        // its colours kept for the PNGs (the newest RgbKeep of the stage)
        const uint32_t k = w_rgbAt[s] % RgbKeep;
        w_rgbAt[s]++;
        std::vector<uint8_t>& rgb = w_rgb[s][k];
        rgb.resize(size_t(Src) * Src * 3 * 2);
        w_rgbOwner[s][k] = r->n;
        r->rgb = int32_t(k);
        for (uint32_t e = 0; e < 2; e++) {
          const uint8_t* p = g_map + EntryBytes * r->entry[e];
          toLuma(p, w_lum[e]);
          uint8_t* q = rgb.data() + size_t(e) * Src * Src * 3;
          for (int px = 0; px < Src * Src; px++) {
            q[px * 3 + 0] = p[px * 4 + 0];
            q[px * 3 + 1] = p[px * 4 + 1];
            q[px * 3 + 2] = p[px * 4 + 2];
          }
          if (g_queries) {
            uint64_t ts[4] = { };
            if (g_vk.queryResults(g_vk.device, g_queries, r->entry[e] * 2, 2, sizeof(ts), ts, 2 * sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_SUCCESS
             && ts[1] && ts[3]) {
              const uint64_t d = ((ts[2] & g_vk.tsMask) - (ts[0] & g_vk.tsMask)) & g_vk.tsMask;
              r->gpuUs[e] = double(d) * g_vk.tsNs * 1e-3;
              if (r->gpuUs[e] < 100000.0) {
                w_win.gpuUs += r->gpuUs[e];
                w_win.gpuMost = std::max(w_win.gpuMost, r->gpuUs[e]);
                w_win.gpuN++;
              }
            }
          }
          freeEntry(r->entry[e]);
        }
        w_pending.erase(w_pending.begin() + i);

        // the slots that pointed at it before it had a number
        for (uint32_t k2 = 0; k2 < SlotRingN; k2++) {
          SlotRec& sr = w_slots[k2];
          if (sr.recN < -1 && sr.note.stage == int32_t(s) && sr.note.group == r->meta.group)
            sr.recN = int64_t(r->n);
        }

        analyse(*r);
        finish(r);
        w_win.recs[s]++;
        if (s == SSubmit) w_win.submits++;
        maybeEvent(*r);
        w_win.workerUs += double(qpcNow() - t0) * 1e6 / qpcFreq();
      }

      // the events whose slots after are in (or 0.6 s later)
      for (size_t i = 0; i < w_events.size(); ) {
        const PendingEvent& ev = w_events[i];
        if (w_slotN >= ev.slotsAt + SlotsAfter + 2 || qpcMs(ev.at, now) > 600.0) {
          emitEvent(ev);
          w_events.erase(w_events.begin() + i);
        } else {
          i++;
        }
      }
    }

    void windowLine(int64_t now) {
      Window& w = w_win;
      uint64_t missed[StageCount], skipGpu[StageCount], noBlit[StageCount];
      double cpuUs;
      uint64_t cpuN;
      bool limited;
      {
        std::lock_guard<std::mutex> lock(g_m);
        std::memcpy(missed, q_missed, sizeof(missed));
        std::memcpy(skipGpu, q_skipGpu, sizeof(skipGpu));
        std::memcpy(noBlit, q_noBlit, sizeof(noBlit));
        std::memset(q_missed, 0, sizeof(q_missed));
        std::memset(q_skipGpu, 0, sizeof(q_skipGpu));
        std::memset(q_noBlit, 0, sizeof(q_noBlit));
        cpuUs = q_cpuUs; cpuN = q_cpuN; limited = q_gpuLimited;
        q_cpuUs = 0.0; q_cpuN = 0;
      }

      uint64_t caps = 0;
      for (uint32_t s = 0; s < StageCount; s++) caps += w.caps[s];
      if (caps) {
        std::string s = str::format("VR: Stats eyefault: win=", r2(qpcMs(w.from, now) * 1e-3), " on=1");
        for (uint32_t k = 0; k < StageCount; k++)
          s += str::format(" ", StageNames[k], "_caps=", w.caps[k], " ", StageNames[k], "_checks=", w.checks[k]);
        uint64_t missedAll = 0, skipAll = 0, noBlitAll = 0;
        for (uint32_t k = 0; k < StageCount; k++) { missedAll += missed[k]; skipAll += skipGpu[k]; noBlitAll += noBlit[k]; }
        s += str::format(" missed=", missedAll, " no_blit=", noBlitAll, " late=", w.late, " one_eyed=", w.oneEyed, " skip_gpu=", skipAll, " gpu_limited=", limited ? 1 : 0,
          " gpu_idle=", r1(vrStatsGpuIdleRecent()));
        for (uint32_t k = 0; k < StageCount; k++)
          s += str::format(" fire_", StageNames[k], "=", w.fire[k]);
        s += str::format(" fire_l=", w.fireEye[1], " fire_r=", w.fireEye[2], " fire_q=", w.fireEye[0], " events=", w.events, " suppressed=", w.suppressed, " dumps=", w.dumps,
          " automarks=", g_marksWin.exchange(0), " near_skip=", g_nearSkipped.exchange(0));   // 08/12 (marks1649-0812)
        for (uint32_t k = 0; k < StageCount; k++) {
          const double n = double(std::max<uint64_t>(w.checks[k] - w.noLens[k], 1));
          if (!w.checks[k]) continue;
          s += str::format(" vf_", StageNames[k], "=", r3(w.vf[k] / n), " ng_", StageNames[k], "=", r3(w.ng[k] / n), " bd_", StageNames[k], "=", r3(w.bd[k] / n),
            " rl_", StageNames[k], "=", r2(w.rl[k] / n), " lumlr_", StageNames[k], "=", r1(w.la[k] / n), " dm_", StageNames[k], "=", r1(w.dm[k] / n));
          if (w.xn[k])
            s += str::format(" x_", StageNames[k], "=", r1(w.xs[k] / double(w.xn[k])), " xl_", StageNames[k], "=", r1(w.xl[k] / double(w.xn[k])), " xr_", StageNames[k], "=", r1(w.xr[k] / double(w.xn[k])));
          if (w.noLens[k])
            s += str::format(" no_lens_", StageNames[k], "=", w.noLens[k]);
          s += str::format(" p95_", StageNames[k], "=", r2(w_p95[k][0]), "/", r2(w_p95[k][1]), "/", r2(w_p95[k][2]), "/", r2(w_p95[k][3]), "/", r1(w_p95[k][4]));
        }
        const double gpuAvg = w.gpuN ? w.gpuUs / double(w.gpuN) : 0.0;
        uint64_t recs = 0;
        for (uint32_t k = 0; k < StageCount; k++) recs += w.recs[k];
        s += str::format(" cost_gpu_us=", w.gpuN ? r1(gpuAvg) : std::string("-"), " cost_gpu_us_max=", w.gpuN ? r1(w.gpuMost) : std::string("-"),
          " cost_gpu_ms_frame=", w.submits && w.gpuN ? r3(w.gpuUs / double(w.submits) * 1e-3) : std::string("-"),
          " cost_rec_us=", cpuN ? r1(cpuUs / double(cpuN)) : std::string("-"), " cost_worker_us=", recs ? r1(w.workerUs / double(recs)) : std::string("-"),
          " cost_worker_pct=", r2(w.workerUs / std::max(1.0, qpcMs(w.from, now) * 1e3) * 100.0));
        Logger::info(s);
      }

      w = Window();
      w.from = now;
    }

    void workerLoop() {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
      w_win.from = qpcNow();
      while (true) {
        {
          std::unique_lock<std::mutex> lock(g_wm);
          g_wcv.wait_for(lock, std::chrono::milliseconds(3), [] { return g_stop; });
          if (g_stop)
            break;
        }
        process();
        const int64_t t1 = qpcNow();
        if (qpcMs(w_win.from, t1) >= WindowS * 1e3)
          windowLine(t1);
      }
    }

  }

  // -------------------------------------------------------------------------------------------------------------------------------
  void vrEyeFaultConfigure(const Config& config) {
    g_on = config.getOption<bool>("d3d9.vrEyeFaultDetect", false);
    g_dump = config.getOption<bool>("d3d9.vrEyeFaultDump", true);
    g_autoMarkOn = config.getOption<bool>("d3d9.vrAutoMark", true);
    g_nearSkipPct = std::clamp(config.getOption<int32_t>("d3d9.vrEyeFaultNearSkip", 8), 0, 100);   // 08/12 (marks1649-0812)
    Logger::info(str::format("VR: EyeFault: the 'no match' check skipped with near content (the hands / the gun / a blade a few cm from the eyes: ",
      "near tiles >= ", g_nearSkipPct.load(), " % of the textured ones; 0 = never) (d3d9.vrEyeFaultNearSkip, marks1649-0812; 'near_skip' in 'VR: Stats eyefault')"));
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::snprintf(w_stamp, sizeof(w_stamp), "%04d%02d%02d-%02d%02d%02d", int(st.wYear), int(st.wMonth), int(st.wDay), int(st.wHour), int(st.wMinute), int(st.wSecond));
    Logger::info(g_on.load()
      ? str::format("VR: EyeFault (eyefault0812, d3d9.vrEyeFaultDetect ON; read only, nothing shown changes): each eye read at 256x256 at the stages game (before the external upscaler), host (its output, the same-frame way), submit (the real frame into the swapchains) and gen (a generated pair); checks: stereo (the right eye's 8x8 tiles found in the left on their row at a sound disparity; faults: off their row >= ",
          int(VertFloor * 100), "%, negative disparity >= ", int(NegFloor * 100), "%, no match >= ", int(BadFloor * 100), "% with relative difference >= ", RelFloor,
          ", each over the session's 95% by ", VertOver, " / ", NegOver, " / ", BadOver, "), one eye changed by a stage alone (>= ", CrossFloor, " and >= ", CrossFactor, "x the other + ", CrossAdd,
          ", 64 px), the eyes from different frames, generated eyes moved apart (>= ", GenEyeShift, " px of 64); 'VR: Event eyefault #N' (1 per ", EventGapS, " s, ", EventsMax,
          " a session) with the stage chain, the frames and slots ", -SlotsBefore, "..+", SlotsAfter, "; PNG ", g_dump.load() ? str::format("ON (d3d9.vrEyeFaultDump, 1 per ", DumpGapS, " s, ", DumpsPerMinute, " a minute, ", DumpsMax, " a session) in <game>\\fnvvr\\eyefault\\", w_stamp) : std::string("off"),
          "; the GPU the limit (idle < ", GpuIdleLimit, " %): game/host/gen every 2nd frame; 'VR: Stats eyefault' every ", WindowS, " s")
      : std::string("VR: EyeFault off (d3d9.vrEyeFaultDetect False)"));
    Logger::info(g_autoMarkOn.load() ? "VR: AUTO MARK on (d3d9.vrAutoMark): 'VR: ===== AUTO MARK #N (reason)' when eyefault, fg_jolt, slot_jolt or blink fires (in game, 1 per 5 s, 300 a session)"
                                     : "VR: AUTO MARK off (d3d9.vrAutoMark False)");
  }

  bool vrEyeFaultOn() {
    return g_on.load(std::memory_order_relaxed);
  }

  void vrEyeFaultInit(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device, uint32_t queueFamily) {
    if (!g_on.load() || g_ready.load() || !gipa)
      return;

    // (a second session on the same device keeps what the first made: DXVK's queue may still use it)
    const bool again = g_vk.device == device && g_buf != VK_NULL_HANDLE;

    if (!again) {
      auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
      auto memProps = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
      auto devProps = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
      auto famProps = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
      g_vk.formatProps = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(gipa(instance, "vkGetPhysicalDeviceFormatProperties"));

      if (!gdpa || !memProps || !g_vk.formatProps) {
        Logger::warn("VR: EyeFault: Vulkan functions missing: off");
        return;
      }

      g_vk.device = device;
      g_vk.phys = physicalDevice;
      memProps(physicalDevice, &g_vk.mem);
      auto ld = [&] (auto& target, const char* name) {
        target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(gdpa(device, name));
        return target != nullptr;
      };

      bool ok = ld(g_vk.createImage, "vkCreateImage") & ld(g_vk.destroyImage, "vkDestroyImage") & ld(g_vk.imageReq, "vkGetImageMemoryRequirements")
        & ld(g_vk.allocateMemory, "vkAllocateMemory") & ld(g_vk.freeMemory, "vkFreeMemory") & ld(g_vk.bindImage, "vkBindImageMemory")
        & ld(g_vk.createBuffer, "vkCreateBuffer") & ld(g_vk.destroyBuffer, "vkDestroyBuffer") & ld(g_vk.bufferReq, "vkGetBufferMemoryRequirements")
        & ld(g_vk.bindBuffer, "vkBindBufferMemory") & ld(g_vk.mapMemory, "vkMapMemory")
        & ld(g_vk.createPool, "vkCreateCommandPool") & ld(g_vk.destroyPool, "vkDestroyCommandPool") & ld(g_vk.allocCmds, "vkAllocateCommandBuffers")
        & ld(g_vk.resetCmd, "vkResetCommandBuffer") & ld(g_vk.beginCmd, "vkBeginCommandBuffer") & ld(g_vk.endCmd, "vkEndCommandBuffer")
        & ld(g_vk.barrier, "vkCmdPipelineBarrier") & ld(g_vk.blit, "vkCmdBlitImage") & ld(g_vk.copyToBuffer, "vkCmdCopyImageToBuffer")
        & ld(g_vk.fillBuffer, "vkCmdFillBuffer") & ld(g_vk.createFence, "vkCreateFence") & ld(g_vk.destroyFence, "vkDestroyFence")
        & ld(g_vk.fenceStatus, "vkGetFenceStatus") & ld(g_vk.resetFences, "vkResetFences") & ld(g_vk.waitFences, "vkWaitForFences")
        & ld(g_vk.submit, "vkQueueSubmit");

      if (!ok) {
        Logger::warn("VR: EyeFault: Vulkan device functions missing: off");
        g_vk.device = VK_NULL_HANDLE;
        return;
      }

      // the read-back buffer: EntryCount eyes of 256x256 RGBA + their markers, host-cached memory first (the worker reads it)
      VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
      bi.size  = MarkerBase + EntryCount * 4;
      bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      if (g_vk.createBuffer(device, &bi, nullptr, &g_buf) != VK_SUCCESS) {
        g_buf = VK_NULL_HANDLE;
        g_vk.device = VK_NULL_HANDLE;
        Logger::warn("VR: EyeFault: the read-back buffer could not be made: off");
        return;
      }
      VkMemoryRequirements req;
      g_vk.bufferReq(device, g_buf, &req);
      VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      alloc.allocationSize = req.size;
      alloc.memoryTypeIndex = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
      g_cachedMem = alloc.memoryTypeIndex != UINT32_MAX;
      if (!g_cachedMem)
        alloc.memoryTypeIndex = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      void* mapped = nullptr;
      if (alloc.memoryTypeIndex == UINT32_MAX || g_vk.allocateMemory(device, &alloc, nullptr, &g_bufMem) != VK_SUCCESS
       || g_vk.bindBuffer(device, g_buf, g_bufMem, 0) != VK_SUCCESS || g_vk.mapMemory(device, g_bufMem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        g_vk.destroyBuffer(device, g_buf, nullptr);
        if (g_bufMem) g_vk.freeMemory(device, g_bufMem, nullptr);
        g_buf = VK_NULL_HANDLE;
        g_bufMem = VK_NULL_HANDLE;
        g_vk.device = VK_NULL_HANDLE;
        Logger::warn("VR: EyeFault: the read-back memory could not be had (32-bit address space?): off");
        return;
      }
      g_map = static_cast<uint8_t*>(mapped);
      std::memset(g_map, 0, size_t(bi.size));

      // the generated pairs' own command buffers (the fill thread's queue family)
      VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
      pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
      pi.queueFamilyIndex = queueFamily;
      VkCommandBufferAllocateInfo ci = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
      ci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      ci.commandBufferCount = CmdCount;
      if (g_vk.createPool(device, &pi, nullptr, &g_pool) == VK_SUCCESS && (ci.commandPool = g_pool, g_vk.allocCmds(device, &ci, g_cmds) == VK_SUCCESS)) {
        for (uint32_t i = 0; i < CmdCount; i++) {
          VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
          if (g_vk.createFence(device, &fi, nullptr, &g_fences[i]) != VK_SUCCESS)
            g_fences[i] = VK_NULL_HANDLE;
        }
      } else {
        g_pool = VK_NULL_HANDLE;
        Logger::warn("VR: EyeFault: no command buffers of our own: the gen stage is not read");
      }

      // GPU timestamps round each eye's read (the queue family's valid bits)
      uint32_t validBits = 0;
      if (famProps) {
        uint32_t n = 0;
        famProps(physicalDevice, &n, nullptr);
        std::vector<VkQueueFamilyProperties> fams(n);
        famProps(physicalDevice, &n, fams.data());
        if (queueFamily < n)
          validBits = fams[queueFamily].timestampValidBits;
      }
      if (validBits && devProps && ld(g_vk.createQueries, "vkCreateQueryPool") & ld(g_vk.resetQueries, "vkCmdResetQueryPool")
       & ld(g_vk.timestamp, "vkCmdWriteTimestamp") & ld(g_vk.queryResults, "vkGetQueryPoolResults")) {
        VkPhysicalDeviceProperties dp = { };
        devProps(physicalDevice, &dp);
        g_vk.tsNs = dp.limits.timestampPeriod > 0.0f ? dp.limits.timestampPeriod : 1.0;
        g_vk.tsMask = validBits >= 64 ? ~0ull : ((1ull << validBits) - 1ull);
        VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = EntryCount * 2;
        if (g_vk.createQueries(device, &qi, nullptr, &g_queries) != VK_SUCCESS)
          g_queries = VK_NULL_HANDLE;
      }
    }

    {
      std::lock_guard<std::mutex> lock(g_m);
      for (auto& e : g_entries) e = Entry();
      q_caps.clear(); q_metas.clear(); q_slots.clear();
    }
    g_stop = false;
    g_worker = std::thread(workerLoop);
    g_ready = true;
    Logger::info(str::format("VR: EyeFault: ready", again ? " (again: the first session's buffers kept)" : "", ": read-back ", (MarkerBase + EntryCount * 4) / 1024, " KB ",
      g_cachedMem ? "host-cached" : "host-visible (uncached: slower reads)", " (", EntryCount, " eyes in flight), work images made at each stage's first use (",
      TopSize, "x", TopSize, " + ", Src, "x", Src, ", 2 layers, ~2.6 MB each), ", RgbKeep, " pictures kept per stage for the PNGs (~", RgbKeep * StageCount * Src * Src * 6 / 1048576,
      " MB of RAM), GPU timestamps ", g_queries ? "on" : "off (none on this queue family)", ", command buffers for the gen stage ", g_pool ? "on" : "OFF"));
  }

  void vrEyeFaultShutdown() {
    if (!g_ready.exchange(false))
      return;

    if (g_worker.joinable()) {
      {
        std::lock_guard<std::mutex> lock(g_wm);
        g_stop = true;
      }
      g_wcv.notify_all();
      g_worker.join();
    }

    // the gen stage's command buffers are done once their fences are (the fill thread's queue: the backend waited for it); the images,
    // the buffer and the queries are KEPT (DXVK's queue may still run a game / host read of this frame; a new session uses them again)
    for (uint32_t i = 0; i < CmdCount; i++)
      if (g_fences[i] && g_fenceUsed[i])
        g_vk.waitFences(g_vk.device, 1, &g_fences[i], VK_TRUE, 1'000'000'000ull);

    for (Rec* r : w_pending) delete r;
    w_pending.clear();
    w_events.clear();
    Logger::info(str::format("VR: EyeFault: stopped (", w_eventN, " events, ", w_suppressed, " suppressed, ", w_dumps, " with PNG this session)"));
  }

  void vrEyeFaultGame(uint32_t eye, VkCommandBuffer cmd, VkImage image, VkImageLayout layout, VkFormat format, uint32_t width, uint32_t height, const VrEfGameEye& info) {
    if (!g_ready.load(std::memory_order_relaxed) || eye > 1)
      return;

    const int64_t t0 = qpcNow();
    if (eye == 0) {
      g_gameFrame++;
      const bool limited = gpuLimitedNow();
      noteGpuLimit(limited);
      g_gameTake = !limited || (g_gameFrame & 1) == 0;
    }

    {
      std::lock_guard<std::mutex> lock(g_lensMutex);
      g_gameLens[eye] = { info.lens[0], info.lens[1], info.lens[2], info.lens[3] };
      if (eye == 1) g_gameLensOk = true;
    }

    if (!g_gameTake) {
      std::lock_guard<std::mutex> lock(g_m);
      q_skipGpu[SGame]++;
      return;
    }

    Meta m;
    m.stage = SGame;
    m.group = g_gameFrame;
    m.qpc = t0;
    m.eyeSet[eye] = true;
    m.eye[eye] = info;
    m.lens[eye] = { info.lens[0], info.lens[1], info.lens[2], info.lens[3] };
    vrObjMotionEyeNow(eye, m.objDraws[eye], m.objFrame[eye]);

    if (info.samples <= 1)
      captureEye(SGame, cmd, eye, image, layout, format, width, height, g_gameFrame, double(qpcNow() - t0) * 1e6 / qpcFreq());
    else {
      std::lock_guard<std::mutex> lock(g_m);
      q_noBlit[SGame]++;
    }
    pushMeta(m);

    // the host stage of this frame has the same lenses (the upscaler's output covers the same columns; the async way's is read in 'submit')
    if (!info.async) {
      Meta h = m;
      h.stage = SHost;
      pushMeta(h);
    }
  }

  void vrEyeFaultHost(uint32_t eye, VkCommandBuffer cmd, VkImage image, VkImageLayout layout, VkFormat format, uint32_t width, uint32_t height) {
    if (!g_ready.load(std::memory_order_relaxed) || eye > 1)
      return;
    if (!g_gameTake) {
      std::lock_guard<std::mutex> lock(g_m);
      q_skipGpu[SHost]++;
      return;
    }
    captureEye(SHost, cmd, eye, image, layout, format, width, height, g_gameFrame);
  }

  // 08/12 (asyncfix0812): the next submit's lenses / poses (the fill thread only)
  static bool  g_submitLensOk = false;
  static float g_submitFov[2][4] = { }, g_submitPose[2][7] = { };

  void vrEyeFaultSubmitLens(const float fov[2][4], const float pose[2][7]) {
    vrEyeQualitySubmitLens(fov, pose);   // 08/12 (eyeq0812): the same lenses / poses for the eye quality measures
    std::memcpy(g_submitFov, fov, sizeof(g_submitFov));
    std::memcpy(g_submitPose, pose, sizeof(g_submitPose));
    g_submitLensOk = std::isfinite(fov[0][0]) && fov[0][1] > fov[0][0] && fov[1][1] > fov[1][0] && fov[0][2] > fov[0][3] && fov[1][2] > fov[1][3];
  }

  void vrEyeFaultSubmitReal(VkCommandBuffer cmd, VkImage left, VkImage right, uint32_t width, uint32_t height, VkFormat format) {
    const bool lensOk = g_submitLensOk;
    g_submitLensOk = false;
    if (!g_ready.load(std::memory_order_relaxed))
      return;
    const uint64_t group = ++g_fillGroup;
    bool any = false;
    any |= captureEye(SSubmit, cmd, 0, left, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, format, width, height, group);
    any |= captureEye(SSubmit, cmd, 1, right, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, format, width, height, group);
    if (any) {
      g_slotSubmit = group;
      g_lastSubmit = group;
      Meta m;
      m.stage = SSubmit;
      m.group = group;
      m.qpc = qpcNow();
      if (lensOk) {   // 08/12 (asyncfix0812): the submitted frame's own lenses and poses (the swapchain picture is the whole eye)
        m.lensOk = true;
        m.poseOk = true;
        for (uint32_t e = 0; e < 2; e++) {
          m.lens[e].l = std::tan(g_submitFov[e][0]);
          m.lens[e].r = std::tan(g_submitFov[e][1]);
          m.lens[e].t = std::tan(g_submitFov[e][2]);
          m.lens[e].b = std::tan(g_submitFov[e][3]);
          std::memcpy(m.pose[e], g_submitPose[e], sizeof(m.pose[e]));
        }
      }
      pushMeta(m);
    }
  }

  void vrEyeFaultGenPair(VkQueue queue, const VrFgRequest& request, bool readable) {
    if (!g_ready.load(std::memory_order_relaxed))
      return;

    const int64_t t0 = qpcNow();
    g_genCount++;
    for (uint32_t i = 0; i < 2; i++)
      lensFromFov(request.newViews[i], g_genLens[i]);
    g_genLensOk = true;

    if (gpuLimitedNow() && (g_genCount & 1)) {
      std::lock_guard<std::mutex> lock(g_m);
      q_skipGpu[SGen]++;
      return;
    }

    const uint32_t k = g_nextCmd;
    const bool cmdFree = g_pool && g_fences[k] && (!g_fenceUsed[k] || g_vk.fenceStatus(g_vk.device, g_fences[k]) == VK_SUCCESS);
    const FormatInfo fi = formatInfo(request.targetFormat);
    if (!queue || !readable || !cmdFree || !fi.blit || !request.targets[0] || !request.targets[1]) {
      std::lock_guard<std::mutex> lock(g_m);
      (cmdFree ? q_noBlit : q_missed)[SGen]++;
      return;
    }

    if (g_fenceUsed[k]) {
      g_vk.resetFences(g_vk.device, 1, &g_fences[k]);
      g_fenceUsed[k] = false;
    }
    g_nextCmd = (k + 1) % CmdCount;
    VkCommandBuffer cmd = g_cmds[k];
    g_vk.resetCmd(cmd, 0);
    VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    g_vk.beginCmd(cmd, &begin);

    const uint64_t group = ++g_fillGroup;
    // (the pictures still acquired, not released: the runtime does not read them yet; left as the generator left them)
    bool any = false;
    any |= captureEye(SGen, cmd, 0, request.targets[0], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, request.targetFormat, request.targetWidth, request.targetHeight, group);
    any |= captureEye(SGen, cmd, 1, request.targets[1], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, request.targetFormat, request.targetWidth, request.targetHeight, group);
    g_vk.endCmd(cmd);

    if (!any)
      return;   // (nothing recorded: the command buffer is simply not submitted; the entries were never taken)

    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    if (g_vk.submit(queue, 1, &si, g_fences[k]) != VK_SUCCESS) {
      std::lock_guard<std::mutex> lock(g_m);
      q_missed[SGen]++;
      return;   // (its entries time out in the worker)
    }
    g_fenceUsed[k] = true;
    g_slotGen = group;
    g_lastGen = group;

    Meta m;
    m.stage = SGen;
    m.group = group;
    m.qpc = t0;
    m.lensOk = true;
    m.lens[0] = g_genLens[0];
    m.lens[1] = g_genLens[1];
    m.poseOk = true;
    poseOf(request.newViews[0], m.pose[0]);
    poseOf(request.newViews[1], m.pose[1]);
    m.oldPoseOk = true;
    poseOf(request.oldViews[0], m.oldPose[0]);
    poseOf(request.oldViews[1], m.oldPose[1]);
    m.dtNs = request.dtNs;
    m.displayNs = request.displayNs;
    m.fromNs = request.fromNs;
    m.phase = request.phase;
    m.fgFrame = request.frame;
    pushMeta(m);
  }

  void vrEyeFaultSlot(const VrFdSlot& slot) {
    if (!g_ready.load(std::memory_order_relaxed))
      return;
    SlotNote sn;
    sn.slot = slot;
    switch (slot.origin) {
      case VrFdOrigin::Real:       sn.stage = g_slotSubmit ? int32_t(SSubmit) : -1; sn.group = g_slotSubmit; sn.fresh = g_slotSubmit != 0; break;
      case VrFdOrigin::Gen1:
      case VrFdOrigin::Gen2:
      case VrFdOrigin::GenForward: sn.stage = g_slotGen ? int32_t(SGen) : -1; sn.group = g_slotGen; sn.fresh = g_slotGen != 0; break;
      case VrFdOrigin::Repeat:     sn.stage = g_lastSubmit ? int32_t(SSubmit) : -1; sn.group = g_lastSubmit; break;
      case VrFdOrigin::Held:       sn.stage = g_lastGen ? int32_t(SGen) : -1; sn.group = g_lastGen; break;
      default: break;
    }
    // (a real frame's lenses when no game stage is read: the generated pairs' fov is the real one's with d3d9.vrFrameGenRealLens)
    if (sn.fresh && sn.stage == int32_t(SSubmit) && !g_gameLensOk.load() && g_genLensOk) {
      Meta m;
      m.stage = SSubmit;
      m.group = g_slotSubmit;
      m.lensOk = true;
      m.lens[0] = g_genLens[0];
      m.lens[1] = g_genLens[1];
      pushMeta(m);
    }
    g_slotSubmit = g_slotGen = 0;
    std::lock_guard<std::mutex> lock(g_m);
    q_slots.push_back(sn);
  }

  void vrEyeFaultAutoMark(const char* reason) {
    if (!g_autoMarkOn.load(std::memory_order_relaxed) || !reason)
      return;
    std::lock_guard<std::mutex> lock(g_markMutex);
    const int64_t now = qpcNow();
    if (g_markNo >= AutoMarksMax || (g_markAt && double(now - g_markAt) / qpcFreq() < AutoMarkGapS)) {
      g_markSuppressed++;
      return;
    }
    g_markNo++;
    g_markAt = now;
    g_marksWin++;
    Logger::info(str::format("VR: ===== AUTO MARK #", g_markNo, " (", reason, ") at ", wallClock(), " (wall clock; written by the mod, not the user; ",
      g_markSuppressed, " more suppressed since the one before: 1 per ", AutoMarkGapS, " s) ====="));
    g_markSuppressed = 0;
  }

}
