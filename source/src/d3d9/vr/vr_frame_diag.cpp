#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "../../util/config/config.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_eye_fault.h"   // 08/12 (eyefault0812)
#include "vr_eye_quality.h"   // 08/12 (eyeq0812)
#include "vr_frame_diag.h"
#include "vr_framegen.h"
#include "vr_panel_compose.h"

// 08/12 (framediag0812, d3d9.vrFrameDiag): the frame recorder. READ ONLY: the shown pictures, the pacing, the poses and the labels are
// never touched. The fill thread only (a) appends blits of the picture it just sent into a thumbnail (in its own copy's command buffer for
// a real frame, in ours right after the generator's for a generated pair; both on the queue the picture was made on) and (b) writes one
// small record per slot. Everything else (the read-back, the detectors, the log lines, the PNG files) runs on our worker thread, which
// never waits for the GPU: a thumbnail is read once its marker word (written last, after a host barrier) shows its number.

namespace dxvk {

  namespace {

    constexpr uint32_t ThumbW = 64, ThumbH = 64, ThumbPx = ThumbW * ThumbH;
    constexpr uint32_t WorkSize = 1024, WorkLevels = 5;   // 1024 -> 512 -> 256 -> 128 -> 64, both eyes as 2 layers
    constexpr uint32_t EntryCount = 32;
    constexpr VkDeviceSize EntryBytes = VkDeviceSize(ThumbPx) * 4 * 2;
    constexpr VkDeviceSize MarkerBase = EntryBytes * EntryCount;
    constexpr uint32_t CmdCount = 4;
    constexpr uint32_t SlotRing = 512, StoreCount = 64;
    constexpr int64_t  Before = 12, After = 6;
    constexpr uint32_t EventsMax = 200, DumpsMax = 60;
    constexpr double   EventGapS = 2.0;
    constexpr double   WindowS = 5.0;
    constexpr float    UnitsPerMetre = 69.99125f;

    // The detectors' thresholds (0..255 luminance of the 64x64 thumbnails; px = thumbnail pixels, ~1.5 degrees each)
    constexpr double BlinkRel = 0.25, BlinkBackRel = 0.10, BlinkMinAbs = 6.0;
    constexpr double BlackMean = 2.0, BlackBefore = 10.0;
    constexpr double EmptySd = 1.0, EmptyBeforeSd = 8.0;
    constexpr double JitterPx = 2.0, ShiftContrast = 3.0;
    constexpr double BlurDrop = 0.40, BlurBack = 0.80, BlurMinEnergy = 2.0;
    constexpr double GhostLum = 24.0, GhostStillPx = 1.0;
    constexpr uint32_t GhostBlocks = 3;
    constexpr double EyesFactor = 3.0, EyesMinAbs = 12.0;
    constexpr uint32_t EyesMinSamples = 300;
    // 08/12 (crash0812b, "the right eye strange, wrong frames at moments"): one eye's picture moved / changed without the other
    constexpr double OneEyeShiftPx = 3.0, OneEyeChange = 8.0, OneEyeFactor = 4.0;

    enum Det : uint32_t { DBlink = 1, DBlack = 2, DEmpty = 4, DJitter = 8, DBlur = 16, DGhost = 32, DEyes = 64, DJolt = 128 };
    const char* const DetNames[8] = { "blink", "black", "empty", "jitter", "blur", "ghost", "eyes", "jolt" };
    const char* const OriginNames[7] = { "none", "real", "gen1", "gen2", "genf", "rep", "held" };
    const char* const ModeNames[6] = { "plain", "ssw", "fg36", "grid3", "menu", "fill" };   // (08/12 fgmodwvr0812: fill)
    const char* const GroupNames[6] = { "foot", "car1", "car3", "air", "ui", "unk" };

    std::atomic<bool> g_on { true }, g_dump { true }, g_genSrc { true };

    double qpcFreq() {
      static double f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return double(q.QuadPart); } ();
      return f;
    }

    int64_t qpcNow() {
      LARGE_INTEGER q;
      QueryPerformanceCounter(&q);
      return q.QuadPart;
    }

    double qpcUs(int64_t a, int64_t b) {
      return double(b - a) * 1e6 / qpcFreq();
    }

    // ---- Vulkan ----
    struct Vk {
      bool ok = false;
      VkDevice device = VK_NULL_HANDLE;
      VkPhysicalDevice phys = VK_NULL_HANDLE;
      uint32_t family = 0;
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
      PFN_vkUnmapMemory unmapMemory = nullptr;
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
      PFN_vkDestroyQueryPool destroyQueries = nullptr;
      PFN_vkCmdResetQueryPool resetQueries = nullptr;
      PFN_vkCmdWriteTimestamp timestamp = nullptr;
      PFN_vkGetQueryPoolResults queryResults = nullptr;
      double tsNs = 1.0;
      uint64_t tsMask = ~0ull;
    } g_vk;

    struct Work { VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; VkFormat format = VK_FORMAT_UNDEFINED; bool ok = false; };
    Work           g_work[2];   // 0: UNORM (the ring's display values), 1: sRGB (the generated swapchains: decoded and encoded again)
    VkBuffer       g_buf = VK_NULL_HANDLE;
    VkDeviceMemory g_bufMem = VK_NULL_HANDLE;
    uint8_t*       g_map = nullptr;
    VkQueryPool    g_queries = VK_NULL_HANDLE;
    VkCommandPool  g_pool = VK_NULL_HANDLE;
    VkCommandBuffer g_cmds[CmdCount] = { };
    VkFence        g_fences[CmdCount] = { };
    bool           g_fenceUsed[CmdCount] = { };
    uint32_t       g_nextCmd = 0;
    struct FormatInfo { VkFormat format = VK_FORMAT_UNDEFINED; bool blit = false, linear = false; };
    FormatInfo     g_formats[6];
    std::atomic<bool> g_ready { false };

    // ---- shared between the fill thread and the worker (g_m) ----
    std::mutex g_m;
    struct Entry { uint32_t seq = 0; bool busy = false; int64_t at = 0; };
    Entry    g_entries[EntryCount];
    uint32_t g_nextEntry = 0, g_seq = 0;
    uint64_t g_missed = 0;   // a thumbnail not taken: the read-back ring full, a format not blittable, our command buffer busy

    struct Rec {
      VrFdSlot s;
      uint64_t n = 0;
      uint32_t thumb = 0;
      uint64_t mask = 0;
      bool     menuBits = false, hasCam = false;
      float    camPos[3] = { }, camYaw = 0.0f;
      uint32_t bucket = 5;
      int64_t  drawnFor = 0, source = 0;
      double   genGpuMs = -1.0, fillUs = 0.0;
      char     jolt[12] = { };
      // the worker's
      bool     has = false, pair = false;
      float    lum = 0.0f, sd = 0.0f, en = 0.0f, lr = 0.0f, dx = 0.0f, dy = 0.0f;
      uint32_t ghost = 0, hits = 0;
      double   diagGpuMs = -1.0;
      // 08/12 (crash0812b): per eye (0 left, 1 right): the move since the slot before and the mean change of the 8x8 blocks; one eye alone (1 L, 2 R)
      bool     eyePair = false;
      float    dxE[2] = { }, dyE[2] = { }, de[2] = { };
      uint8_t  oneEye = 0;
    };
    Rec      g_slots[SlotRing];
    uint64_t g_slotN = 0;
    double   g_fillUsSum = 0.0, g_fillUsMost = 0.0;
    uint64_t g_fillN = 0;

    // ---- the fill thread's own ----
    uint32_t g_slotReal = 0, g_slotGen = 0, g_lastRealThumb = 0, g_lastGenThumb = 0;
    float    g_lastGenNew[2][7] = { };
    int64_t  g_lastGenDisplay = 0, g_lastGenFrom = 0, g_lastRealTook = 0;
    double   g_fillUsNow = 0.0;
    char     g_joltNow[12] = { };

    // ---- the worker's ----
    std::thread             g_worker;
    std::mutex              g_wm;
    std::condition_variable g_wcv;
    bool                    g_stop = false;

    struct Thumb {
      uint32_t id = 0;
      bool     missing = true;
      double   gpuMs = -1.0;
      uint8_t  rgba[ThumbPx * 4 * 2];
      float    y[2][ThumbPx];
      float    mean = 0.0f, sd = 0.0f, energy = 0.0f, lr = 0.0f;
      float    col[2][ThumbW], row[2][ThumbH], block[2][64];
      bool     contrastX = false, contrastY = false;
    };
    Thumb*   w_store = nullptr;   // StoreCount (2.6 MB), allocated with the worker
    Rec      w_recs[SlotRing];
    uint64_t w_copied = 0, w_resolved = 0;
    uint64_t w_missedSeen = 0;
    uint32_t w_lrHist[257] = { };
    uint32_t w_lrN = 0;
    struct PendingEvent { uint32_t number = 0; uint64_t center = 0; std::string why; bool dump = false; };
    std::vector<PendingEvent> w_pending;
    uint32_t w_events = 0, w_dumps = 0;
    uint64_t w_suppressed = 0, w_suppressedSince = 0;
    int64_t  w_lastEventQpc = 0;
    std::wstring w_dumpDir;
    bool     w_dumpDirMade = false, w_dumpDirFailed = false;
    char     w_stamp[32] = { };

    struct Window {
      int64_t  from = 0;
      uint64_t slots = 0, origin[7] = { }, det[8] = { }, events = 0, suppressed = 0, dumps = 0, thumbs = 0, late = 0;
      uint64_t modeN[6] = { }, modeHits[6] = { }, modeDet[6][8] = { };
      uint64_t groupN[6] = { }, groupHits[6] = { }, groupDet[6][8] = { };
      double   gpuSum = 0.0, gpuMost = 0.0, workerUs = 0.0, lumSum = 0.0;
      uint64_t gpuN = 0, lumN = 0;
      uint64_t oneEye[2] = { };   // 08/12 (crash0812b)
    } w_win;

    // ---------------------------------------------------------------------------------------------------------------------------------
    bool isSrgb(VkFormat f) {
      return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_A8B8G8R8_SRGB_PACK32
          || f == VK_FORMAT_R8G8B8_SRGB || f == VK_FORMAT_B8G8R8_SRGB;
    }

    const FormatInfo& formatInfo(VkFormat f) {
      for (auto& fi : g_formats) {
        if (fi.format == f)
          return fi;
      }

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

      static FormatInfo none;
      return none;
    }

    uint32_t memoryType(const VkPhysicalDeviceMemoryProperties& mp, uint32_t bits, VkMemoryPropertyFlags want) {
      for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
          return i;
      }
      return UINT32_MAX;
    }

    bool makeWork(Work& w, VkFormat format, const VkPhysicalDeviceMemoryProperties& mp) {
      VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
      info.imageType   = VK_IMAGE_TYPE_2D;
      info.format      = format;
      info.extent      = { WorkSize, WorkSize, 1 };
      info.mipLevels   = WorkLevels;
      info.arrayLayers = 2;
      info.samples     = VK_SAMPLE_COUNT_1_BIT;
      info.tiling      = VK_IMAGE_TILING_OPTIMAL;
      info.usage       = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

      if (g_vk.createImage(g_vk.device, &info, nullptr, &w.image) != VK_SUCCESS) {
        w.image = VK_NULL_HANDLE;
        return false;
      }

      VkMemoryRequirements req;
      g_vk.imageReq(g_vk.device, w.image, &req);
      VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      alloc.allocationSize  = req.size;
      alloc.memoryTypeIndex = memoryType(mp, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

      if (alloc.memoryTypeIndex == UINT32_MAX || g_vk.allocateMemory(g_vk.device, &alloc, nullptr, &w.memory) != VK_SUCCESS
       || g_vk.bindImage(g_vk.device, w.image, w.memory, 0) != VK_SUCCESS) {
        g_vk.destroyImage(g_vk.device, w.image, nullptr);
        w.image = VK_NULL_HANDLE;
        if (w.memory)
          g_vk.freeMemory(g_vk.device, w.memory, nullptr);
        w.memory = VK_NULL_HANDLE;
        return false;
      }

      w.format = format;
      w.ok = true;
      return true;
    }

    // A read-back entry for a new thumbnail (-1: none free: counted missed). Fill thread
    int32_t takeEntry(uint32_t& seq) {
      std::lock_guard<std::mutex> lock(g_m);
      const uint32_t e = g_nextEntry;

      if (g_entries[e].busy) {
        g_missed++;
        return -1;
      }

      g_nextEntry = (e + 1) % EntryCount;
      seq = ++g_seq;
      if (!seq)
        seq = ++g_seq;
      g_entries[e].seq  = seq;
      g_entries[e].busy = true;
      g_entries[e].at   = qpcNow();
      return int32_t(e);
    }

    void dropEntry(int32_t e) {
      std::lock_guard<std::mutex> lock(g_m);
      g_entries[e].busy = false;
      g_entries[e].seq  = 0;
      g_missed++;
    }

    void imageBarrier(VkCommandBuffer cmd, VkImage image, uint32_t level, uint32_t levels, VkImageLayout from, VkImageLayout to,
        VkAccessFlags srcAccess, VkAccessFlags dstAccess, VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage) {
      VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
      b.srcAccessMask = srcAccess;
      b.dstAccessMask = dstAccess;
      b.oldLayout = from;
      b.newLayout = to;
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = image;
      b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, level, levels, 0, VK_REMAINING_ARRAY_LAYERS };
      g_vk.barrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    // Both eyes (layout TRANSFER_SRC_OPTIMAL) halved down to 64x64 into entry e, its marker = seq written last (after a host barrier)
    void recordChain(VkCommandBuffer cmd, const VkImage src[2], uint32_t width, uint32_t height, bool linear, const Work& w, uint32_t e, uint32_t seq) {
      if (g_queries) {
        g_vk.resetQueries(cmd, g_queries, e * 2, 2);
        g_vk.timestamp(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, g_queries, e * 2);   // (once the copies before it are done)
      }

      imageBarrier(cmd, w.image, 0, WorkLevels, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

      for (uint32_t i = 0; i < 2; i++) {
        VkImageBlit r = { };
        r.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        r.srcOffsets[1]  = { int32_t(width), int32_t(height), 1 };
        r.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, i, 1 };
        r.dstOffsets[1]  = { int32_t(WorkSize), int32_t(WorkSize), 1 };
        g_vk.blit(cmd, src[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, w.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r,
          linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
      }

      for (uint32_t l = 1; l < WorkLevels; l++) {
        imageBarrier(cmd, w.image, l - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageBlit r = { };
        r.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l - 1, 0, 2 };
        r.srcOffsets[1]  = { int32_t(WorkSize >> (l - 1)), int32_t(WorkSize >> (l - 1)), 1 };
        r.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 2 };
        r.dstOffsets[1]  = { int32_t(WorkSize >> l), int32_t(WorkSize >> l), 1 };
        g_vk.blit(cmd, w.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, w.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r, VK_FILTER_LINEAR);
      }

      imageBarrier(cmd, w.image, WorkLevels - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

      VkBufferImageCopy c = { };
      c.bufferOffset = EntryBytes * e;
      c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, WorkLevels - 1, 0, 2 };
      c.imageExtent = { ThumbW, ThumbH, 1 };
      g_vk.copyToBuffer(cmd, w.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_buf, 1, &c);

      VkBufferMemoryBarrier bb = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
      bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      bb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      bb.buffer = g_buf;
      bb.offset = 0;
      bb.size   = VK_WHOLE_SIZE;
      g_vk.barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &bb, 0, nullptr);
      g_vk.fillBuffer(cmd, g_buf, MarkerBase + VkDeviceSize(e) * 4, 4, seq);
      bb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
      g_vk.barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &bb, 0, nullptr);

      if (g_queries)
        g_vk.timestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_queries, e * 2 + 1);
    }

    // ---- the worker: thumbnails' features ----------------------------------------------------------------------------------------
    void features(Thumb& t) {
      double sum = 0.0, sq = 0.0, energy = 0.0;

      for (uint32_t e = 0; e < 2; e++) {
        const uint8_t* p = t.rgba + size_t(e) * ThumbPx * 4;
        float* y = t.y[e];

        for (uint32_t i = 0; i < ThumbPx; i++) {
          const float v = (54.0f * p[i * 4] + 183.0f * p[i * 4 + 1] + 19.0f * p[i * 4 + 2]) * (1.0f / 256.0f);
          y[i] = v;
          sum += v;
          sq  += double(v) * v;
        }

        for (uint32_t x = 0; x < ThumbW; x++) t.col[e][x] = 0.0f;
        for (uint32_t b = 0; b < 64; b++) t.block[e][b] = 0.0f;

        for (uint32_t yy = 0; yy < ThumbH; yy++) {
          float rs = 0.0f;
          for (uint32_t x = 0; x < ThumbW; x++) {
            const float v = y[yy * ThumbW + x];
            rs += v;
            t.col[e][x] += v;
            t.block[e][(yy / 8) * 8 + x / 8] += v;
            if (x + 1 < ThumbW) energy += std::fabs(y[yy * ThumbW + x + 1] - v);
            if (yy + 1 < ThumbH) energy += std::fabs(y[(yy + 1) * ThumbW + x] - v);
          }
          t.row[e][yy] = rs / float(ThumbW);
        }

        for (uint32_t x = 0; x < ThumbW; x++) t.col[e][x] /= float(ThumbH);
        for (uint32_t b = 0; b < 64; b++) t.block[e][b] /= 64.0f;
      }

      const double n = double(ThumbPx) * 2.0;
      t.mean   = float(sum / n);
      t.sd     = float(std::sqrt(std::max(0.0, sq / n - (sum / n) * (sum / n))));
      t.energy = float(energy / (2.0 * 2.0 * double(ThumbW - 1) * ThumbH));

      // the eyes apart: the left against the right moved sideways (the eyes' asymmetric fields: up to ~6 px), the best of +-10
      double best = 1e9;
      for (int32_t d = -10; d <= 10; d++) {
        double s = 0.0;
        for (uint32_t yy = 0; yy < ThumbH; yy++) {
          const float* l = t.y[0] + yy * ThumbW;
          const float* r = t.y[1] + yy * ThumbW;
          for (int32_t x = 10; x < int32_t(ThumbW) - 10; x++)
            s += std::fabs(l[x] - r[x + d]);
        }
        best = std::min(best, s);
      }
      t.lr = float(best / (double(ThumbH) * double(ThumbW - 20)));

      auto range = [] (const float* a, uint32_t n) { float lo = a[0], hi = a[0]; for (uint32_t i = 1; i < n; i++) { lo = std::min(lo, a[i]); hi = std::max(hi, a[i]); } return hi - lo; };
      t.contrastX = range(t.col[0], ThumbW) > ShiftContrast && range(t.col[1], ThumbW) > ShiftContrast;
      t.contrastY = range(t.row[0], ThumbH) > ShiftContrast && range(t.row[1], ThumbH) > ShiftContrast;
    }

    // The content's move from a to b (b[x + s] ~ a[x]), the mean taken out, sub-pixel
    float shift1D(const float* a, const float* b, uint32_t n) {
      constexpr int32_t R = 8;
      double ma = 0.0, mb = 0.0;
      for (uint32_t x = R; x < n - R; x++) { ma += a[x]; mb += b[x]; }
      ma /= double(n - 2 * R);
      mb /= double(n - 2 * R);
      double err[2 * R + 1];
      int32_t bestS = -R;

      for (int32_t s = -R; s <= R; s++) {
        double e = 0.0;
        for (int32_t x = R; x < int32_t(n) - R; x++)
          e += std::fabs((a[x] - ma) - (b[x + s] - mb));
        err[s + R] = e;
        if (s > -R && e < err[bestS + R])
          bestS = s;
      }

      double off = 0.0;
      if (bestS > -R && bestS < R) {
        const double l = err[bestS + R - 1], c = err[bestS + R], r = err[bestS + R + 1];
        const double den = l - 2.0 * c + r;
        if (den > 1e-6)
          off = std::clamp(0.5 * (l - r) / den, -0.5, 0.5);
      }
      return float(bestS + off);
    }

    Thumb* thumbOf(uint32_t id) {
      if (!id || !w_store)
        return nullptr;
      Thumb& t = w_store[id % StoreCount];
      return t.id == id && !t.missing ? &t : nullptr;
    }

    // 0 done or missing, 1 still on its way
    bool thumbPending(uint32_t id) {
      if (!id || !w_store)
        return false;
      const Thumb& t = w_store[id % StoreCount];
      return t.id < id;
    }

    // The read-back entries done (their marker), taken into the store; ones not done after 1 s dropped
    void pollEntries() {
      struct Done { uint32_t e, seq; bool late; };
      Done done[EntryCount];
      uint32_t nd = 0;
      const int64_t now = qpcNow();
      {
        std::lock_guard<std::mutex> lock(g_m);
        for (uint32_t e = 0; e < EntryCount; e++) {
          if (!g_entries[e].busy)
            continue;
          const uint32_t marker = *reinterpret_cast<volatile const uint32_t*>(g_map + MarkerBase + VkDeviceSize(e) * 4);
          if (marker == g_entries[e].seq)
            done[nd++] = { e, g_entries[e].seq, false };
          else if (qpcUs(g_entries[e].at, now) > 1e6)
            done[nd++] = { e, g_entries[e].seq, true };
        }
      }

      std::sort(done, done + nd, [] (const Done& a, const Done& b) { return a.seq < b.seq; });

      for (uint32_t k = 0; k < nd; k++) {
        Thumb& t = w_store[done[k].seq % StoreCount];
        t.id = done[k].seq;
        t.missing = done[k].late;
        t.gpuMs = -1.0;

        if (!done[k].late) {
          std::memcpy(t.rgba, g_map + EntryBytes * done[k].e, size_t(EntryBytes));

          if (g_queries) {
            uint64_t ts[2] = { };
            if (g_vk.queryResults(g_vk.device, g_queries, done[k].e * 2, 2, sizeof(ts), ts, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
              t.gpuMs = double((ts[1] - ts[0]) & g_vk.tsMask) * g_vk.tsNs * 1e-6;
          }

          features(t);
          w_win.thumbs++;

          if (t.gpuMs >= 0.0 && t.gpuMs < 50.0) {
            w_win.gpuSum += t.gpuMs;
            w_win.gpuMost = std::max(w_win.gpuMost, t.gpuMs);
            w_win.gpuN++;
          }
        } else {
          w_win.late++;
        }

        std::lock_guard<std::mutex> lock(g_m);
        g_entries[done[k].e].busy = false;
      }
    }

    Rec* recAt(uint64_t n) {
      if (n >= w_copied || n + SlotRing <= w_copied)
        return nullptr;
      Rec& r = w_recs[n % SlotRing];
      return r.n == n ? &r : nullptr;
    }

    double poseDiff(const float a[7], const float b[7], double& deg) {
      const double dot = std::fabs(double(a[0]) * b[0] + double(a[1]) * b[1] + double(a[2]) * b[2] + double(a[3]) * b[3]);
      deg = 2.0 * std::acos(std::min(1.0, dot)) * 57.29578;
      const double dx = a[4] - b[4], dy = a[5] - b[5], dz = a[6] - b[6];
      return std::sqrt(dx * dx + dy * dy + dz * dz) * 1000.0;
    }

    double lrMedian() {
      if (w_lrN < EyesMinSamples)
        return -1.0;
      uint32_t half = w_lrN / 2, acc = 0;
      for (uint32_t i = 0; i < 257; i++) {
        acc += w_lrHist[i];
        if (acc > half)
          return (double(i) + 0.5) * 0.25;
      }
      return 64.0;
    }

    std::string r1(double x) { return str::format(std::round(x * 10.0) / 10.0); }
    std::string r2(double x) { return str::format(std::round(x * 100.0) / 100.0); }

    std::string slotLine(uint32_t number, int64_t rel, const Rec& r, const Rec* prev) {
      const VrFdSlot& s = r.s;
      std::string cam = "-", camDeg = "-";
      if (prev && r.hasCam && prev->hasCam) {
        const double dx = r.camPos[0] - prev->camPos[0], dy = r.camPos[1] - prev->camPos[1], dz = r.camPos[2] - prev->camPos[2];
        double d = (r.camYaw - prev->camYaw) * 57.29578;
        while (d > 180.0) d -= 360.0;
        while (d < -180.0) d += 360.0;
        cam = r1(std::sqrt(dx * dx + dy * dy + dz * dz) / UnitsPerMetre * 100.0);
        camDeg = r2(d);
      }
      double pdeg = 0.0, pmm = 0.0;
      if (s.show) {
        for (uint32_t i = 0; i < 2; i++) {
          double dg = 0.0;
          pmm = std::max(pmm, poseDiff(s.sent[i], s.image[i], dg));
          pdeg = std::max(pdeg, dg);
        }
      }
      std::string hits;
      for (uint32_t d = 0; d < 8; d++) {
        if (r.hits & (1u << d))
          hits += (hits.empty() ? "" : "+") + std::string(DetNames[d]);
      }
      char mask[24] = "0x";
      {
        uint32_t at = 2;
        bool any = false;
        for (int32_t sh = 60; sh >= 0; sh -= 4) {
          const uint32_t d = uint32_t(r.mask >> sh) & 15u;
          if (d || any || sh == 0) {
            mask[at++] = "0123456789abcdef"[d];
            any = true;
          }
        }
        mask[at] = 0;
      }
      return str::format("VR: FrameDiag #", number, " s=", rel, " n=", r.n, " slot=", s.slot, " o=", OriginNames[uint32_t(s.origin) % 7], " m=", ModeNames[uint32_t(s.mode) % 6],
        " v=", GroupNames[std::min<uint32_t>(r.bucket, 5)], " for_ms=", r.drawnFor ? r1(double(s.displayNs - r.drawnFor) * 1e-6) : std::string("-"),
        " src_ms=", r.source ? r1(double(s.displayNs - r.source) * 1e-6) : std::string("-"),
        " age_ms=", s.tookQpc && s.slotQpc > s.tookQpc ? r1(qpcUs(s.tookQpc, s.slotQpc) * 1e-3) : std::string("-"),
        " d=", s.depth, " skip=", s.skipped, s.late ? " late=1" : "", " pose_mm=", r1(pmm), " pose_deg=", r2(pdeg), " ride_deg=", r2(s.rideTurnDeg),
        " cam_cm=", cam, " cam_deg=", camDeg, " mask=", mask, " cpu_ms=", r2(s.cpuMs), " wait_ms=", r2(s.waitMs),
        " gen_dt_ms=", (s.origin == VrFdOrigin::Gen1 || s.origin == VrFdOrigin::Gen2 || s.origin == VrFdOrigin::GenForward) ? r1(s.genDtMs) : std::string("-"),
        " gen_gpu_ms=", r.genGpuMs >= 0.0 ? r2(r.genGpuMs) : std::string("-"), " diag_gpu_ms=", r.diagGpuMs >= 0.0 ? r2(r.diagGpuMs) : std::string("-"),
        " diag_us=", r1(r.fillUs), " th=", r.thumb, r.has ? str::format(" lum=", r1(r.lum), " sd=", r1(r.sd), " en=", r2(r.en), " lr=", r1(r.lr)) : std::string(" lum=-"),
        r.pair ? str::format(" dx=", r2(r.dx), " dy=", r2(r.dy)) : std::string(), r.ghost ? str::format(" gb=", r.ghost) : std::string(),
        r.eyePair ? str::format(" dx_l=", r2(r.dxE[0]), " dx_r=", r2(r.dxE[1]), " dy_l=", r2(r.dyE[0]), " dy_r=", r2(r.dyE[1]), " de_l=", r1(r.de[0]), " de_r=", r1(r.de[1])) : std::string(),
        r.oneEye ? (r.oneEye == 2 ? " oe=R" : " oe=L") : "",
        hits.empty() ? std::string() : " hit=" + hits, r.jolt[0] ? str::format(" jolt=", r.jolt) : std::string());
    }

    // ---- PNG (stored deflate, crc32 and adler32 by hand) ----
    uint32_t crc32(const uint8_t* p, size_t n, uint32_t c) {
      static uint32_t table[256];
      static bool made = false;
      if (!made) {
        for (uint32_t i = 0; i < 256; i++) {
          uint32_t v = i;
          for (int k = 0; k < 8; k++)
            v = (v & 1) ? 0xEDB88320u ^ (v >> 1) : v >> 1;
          table[i] = v;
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
      for (size_t at = 0; at < raw.size() || at == 0; ) {
        const size_t len = std::min<size_t>(65535, raw.size() - at);
        const bool last = at + len >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(uint8_t(len)); z.push_back(uint8_t(len >> 8));
        z.push_back(uint8_t(~len)); z.push_back(uint8_t((~len) >> 8));
        z.insert(z.end(), raw.begin() + at, raw.begin() + at + len);
        at += len;
        if (last)
          break;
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
      if (w_dumpDirMade)
        return true;
      if (w_dumpDirFailed)
        return false;

      wchar_t exe[MAX_PATH] = { };
      DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
      std::wstring dir(exe, n);
      const size_t slash = dir.find_last_of(L"\\/");
      dir = slash == std::wstring::npos ? std::wstring(L".") : dir.substr(0, slash);
      dir += L"\\fnvvr";
      CreateDirectoryW(dir.c_str(), nullptr);
      dir += L"\\framediag";
      CreateDirectoryW(dir.c_str(), nullptr);
      std::wstring stamp;
      for (const char* p = w_stamp; *p; p++)
        stamp.push_back(wchar_t(*p));
      dir += L"\\" + stamp;

      if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        w_dumpDirFailed = true;
        Logger::warn("VR: FrameDiag: the PNG folder (<game>\\fnvvr\\framediag\\<session>) could not be made: no thumbnails saved");
        return false;
      }

      w_dumpDir = dir;
      w_dumpDirMade = true;
      return true;
    }

    void emitEvent(const PendingEvent& ev) {
      const Rec* c = recAt(ev.center);
      uint32_t saved = 0;

      Logger::info(str::format("VR: FrameDiag EVENT #", ev.number, ": ", ev.why, c ? str::format(" | at n=", c->n, " slot=", c->s.slot, " o=", OriginNames[uint32_t(c->s.origin) % 7],
        " m=", ModeNames[uint32_t(c->s.mode) % 6], " v=", GroupNames[std::min<uint32_t>(c->bucket, 5)]) : std::string(" | (the slot left the ring)"),
        " | ", w_suppressedSince, " suppressed since the event before; slots ", -Before, "..+", After, " below (s=0 the slot)"));
      w_suppressedSince = 0;

      for (int64_t rel = -Before; rel <= After; rel++) {
        const int64_t n = int64_t(ev.center) + rel;
        const Rec* r = n >= 0 ? recAt(uint64_t(n)) : nullptr;
        if (!r)
          continue;
        Logger::info(slotLine(ev.number, rel, *r, n > 0 ? recAt(uint64_t(n - 1)) : nullptr));

        if (ev.dump && r->has && dumpDir()) {
          const Thumb* t = thumbOf(r->thumb);
          if (!t)
            continue;
          std::vector<uint8_t> rgb(size_t(ThumbW) * 2 * ThumbH * 3);
          for (uint32_t y = 0; y < ThumbH; y++) {
            for (uint32_t e = 0; e < 2; e++) {
              for (uint32_t x = 0; x < ThumbW; x++) {
                const uint8_t* p = t->rgba + (size_t(e) * ThumbPx + y * ThumbW + x) * 4;
                uint8_t* q = rgb.data() + (size_t(y) * ThumbW * 2 + e * ThumbW + x) * 3;
                q[0] = p[0]; q[1] = p[1]; q[2] = p[2];
              }
            }
          }
          char name[96];
          std::snprintf(name, sizeof(name), "\\ev%u_s%+03d_%s.png", unsigned(ev.number), int(rel), OriginNames[uint32_t(r->s.origin) % 7]);
          std::wstring wname;
          for (const char* q = name; *q; q++)
            wname.push_back(wchar_t(*q));
          if (writePng(w_dumpDir + wname, ThumbW * 2, ThumbH, rgb.data()))
            saved++;
        }
      }

      if (ev.dump) {
        w_win.dumps++;
        Logger::info(str::format("VR: FrameDiag #", ev.number, " thumbnails: ", saved, " PNG (left | right, 64x64 each) in <game>\\fnvvr\\framediag\\", w_stamp, "\\ev", ev.number, "_s*.png"));
      }
    }

    // The detectors for the slot c (its neighbours resolved)
    void detect(uint64_t cn) {
      Rec* c = recAt(cn);
      if (!c)
        return;
      Rec* p = cn ? recAt(cn - 1) : nullptr;
      Rec* n = recAt(cn + 1);
      uint32_t hits = 0;
      std::string why;
      auto add = [&] (uint32_t bit, const std::string& text) { hits |= bit; why += (why.empty() ? "" : "; ") + text; };

      if (c->has && p && p->has) {
        const double base = std::max<double>(p->lum, 8.0);
        const double d1 = double(c->lum) - p->lum;

        if (n && n->has && std::fabs(d1) / base > BlinkRel && std::fabs(d1) > BlinkMinAbs && std::fabs(double(n->lum) - p->lum) / base < BlinkBackRel)
          add(DBlink, str::format("blink: mean luminance ", r1(p->lum), " -> ", r1(c->lum), " -> ", r1(n->lum)));

        if (c->lum < BlackMean && p->lum > BlackBefore)
          add(DBlack, str::format("black: mean luminance ", r1(p->lum), " -> ", r1(c->lum)));
        else if (c->sd < EmptySd && p->sd > EmptyBeforeSd)
          add(DEmpty, str::format("empty (one flat colour): spread ", r1(p->sd), " -> ", r1(c->sd), " at luminance ", r1(c->lum)));

        if (n && n->has && p->en > BlurMinEnergy && c->en < (1.0 - BlurDrop) * p->en && n->en > BlurBack * p->en)
          add(DBlur, str::format("blur: edge energy ", r2(p->en), " -> ", r2(c->en), " -> ", r2(n->en)));

        if (n && n->has && c->pair && n->pair) {
          const bool bx = (c->dx > JitterPx && n->dx < -JitterPx) || (c->dx < -JitterPx && n->dx > JitterPx);
          const bool by = (c->dy > JitterPx && n->dy < -JitterPx) || (c->dy < -JitterPx && n->dy > JitterPx);
          if (bx || by)
            add(DJitter, str::format("back-and-forth: the picture moved ", r2(c->dx), " / ", r2(c->dy), " px then ", r2(n->dx), " / ", r2(n->dy),
              " px (x / y, 64 px thumbnail)"));
        }

        const Thumb* tp = thumbOf(p->thumb);
        const Thumb* tc = thumbOf(c->thumb);
        const Thumb* tn = n ? thumbOf(n->thumb) : nullptr;
        if (tp && tc && tn && tp != tc && tc != tn && c->pair && n->pair && std::fabs(c->dx) < GhostStillPx && std::fabs(c->dy) < GhostStillPx
         && std::fabs(n->dx) < GhostStillPx && std::fabs(n->dy) < GhostStillPx) {
          uint32_t blocks = 0;
          double most = 0.0;
          for (uint32_t e = 0; e < 2; e++) {
            for (uint32_t b = 0; b < 64; b++) {
              const double a = tc->block[e][b] - tp->block[e][b], z = tc->block[e][b] - tn->block[e][b], back = tn->block[e][b] - tp->block[e][b];
              if (std::fabs(a) > GhostLum && std::fabs(z) > GhostLum && std::fabs(back) < GhostLum / 3.0) {
                blocks++;
                most = std::max(most, std::fabs(a));
              }
            }
          }
          c->ghost = blocks;
          if (blocks >= GhostBlocks)
            add(DGhost, str::format("ghost: ", blocks, " of 128 blocks (8x8 px) differ in this slot only, by up to ", r1(most), " (the scene still)"));
        }
      }

      // 08/12 (crash0812b): one eye's picture moved or changed while the other's did not (a picture of another time in one eye)
      if (c->has && c->eyePair && !c->s.menu) {
        const double sx = std::fabs(double(c->dxE[1]) - c->dxE[0]), sy = std::fabs(double(c->dyE[1]) - c->dyE[0]);
        const uint32_t big = c->de[1] > c->de[0] ? 1u : 0u;
        const bool shift  = sx > OneEyeShiftPx || sy > OneEyeShiftPx;
        const bool change = c->de[big] > OneEyeChange && c->de[big] > OneEyeFactor * (c->de[1 - big] + 1.0);
        if (shift || change) {
          const uint32_t who = change ? big : (std::max(std::fabs(c->dxE[1]), std::fabs(c->dyE[1])) > std::max(std::fabs(c->dxE[0]), std::fabs(c->dyE[0])) ? 1u : 0u);
          c->oneEye = uint8_t(who + 1);
          w_win.oneEye[who]++;
          add(DEyes, str::format("one eye alone (", who ? "RIGHT" : "LEFT", "): moved left ", r2(c->dxE[0]), " / ", r2(c->dyE[0]), " px, right ", r2(c->dxE[1]), " / ",
            r2(c->dyE[1]), " px; changed left ", r1(c->de[0]), ", right ", r1(c->de[1]), " (8x8 blocks, mean)"));
        }
      }

      if (c->has) {
        const double med = lrMedian();
        if (med > 0.0 && c->lr > EyesFactor * med && c->lr > EyesMinAbs && !c->s.menu)
          add(DEyes, str::format("eyes apart: left vs right ", r1(c->lr), " (the session's median ", r2(med), ")"));
      }

      if (c->jolt[0])
        add(DJolt, str::format(c->jolt, " written for this slot"));

      c->hits = hits;
      if ((hits & DBlink) && !c->s.menu)
        vrEyeFaultAutoMark("blink");   // 08/12 (eyefault0812)

      // the window's counts
      const uint32_t mode = uint32_t(c->s.mode) % 6, group = std::min<uint32_t>(c->bucket, 5);
      w_win.slots++;
      w_win.origin[uint32_t(c->s.origin) % 7]++;
      w_win.modeN[mode]++;
      w_win.groupN[group]++;
      if (c->has) { w_win.lumSum += c->lum; w_win.lumN++; }

      if (!hits)
        return;

      w_win.modeHits[mode]++;
      w_win.groupHits[group]++;
      for (uint32_t d = 0; d < 8; d++) {
        if (hits & (1u << d)) {
          w_win.det[d]++;
          w_win.modeDet[mode][d]++;
          w_win.groupDet[group][d]++;
        }
      }

      const int64_t at = c->s.slotQpc;
      if (w_events >= EventsMax || (w_lastEventQpc && double(at - w_lastEventQpc) / qpcFreq() < EventGapS)) {
        w_suppressed++;
        w_suppressedSince++;
        w_win.suppressed++;
        return;
      }

      PendingEvent ev;
      ev.number = ++w_events;
      ev.center = cn;
      ev.why = why;
      ev.dump = g_dump.load(std::memory_order_relaxed) && w_dumps < DumpsMax;
      if (ev.dump)
        w_dumps++;
      w_lastEventQpc = at;
      w_win.events++;
      w_pending.push_back(ev);
    }

    void resolve() {
      while (w_resolved < w_copied) {
        Rec* r = recAt(w_resolved);
        if (!r) {   // (fell out of the ring: the worker too slow)
          w_resolved = w_copied > SlotRing ? std::max(w_resolved + 1, w_copied - SlotRing + 1) : w_resolved + 1;
          continue;
        }
        if (thumbPending(r->thumb))
          break;

        const Thumb* t = thumbOf(r->thumb);
        r->has = t != nullptr;
        if (t) {
          r->lum = t->mean;
          r->sd  = t->sd;
          r->en  = t->energy;
          r->lr  = t->lr;
          r->diagGpuMs = t->gpuMs;
        }

        Rec* p = w_resolved ? recAt(w_resolved - 1) : nullptr;
        if (t && p && p->has) {
          const Thumb* tp = thumbOf(p->thumb);
          if (tp == t) {
            r->pair = true;
            r->dx = r->dy = 0.0f;
          } else if (tp) {
            r->pair = true;
            r->dx = t->contrastX && tp->contrastX ? 0.5f * (shift1D(tp->col[0], t->col[0], ThumbW) + shift1D(tp->col[1], t->col[1], ThumbW)) : 0.0f;
            r->dy = t->contrastY && tp->contrastY ? 0.5f * (shift1D(tp->row[0], t->row[0], ThumbH) + shift1D(tp->row[1], t->row[1], ThumbH)) : 0.0f;
            // 08/12 (crash0812b): each eye on its own
            r->eyePair = true;
            for (uint32_t e = 0; e < 2; e++) {
              r->dxE[e] = t->contrastX && tp->contrastX ? shift1D(tp->col[e], t->col[e], ThumbW) : 0.0f;
              r->dyE[e] = t->contrastY && tp->contrastY ? shift1D(tp->row[e], t->row[e], ThumbH) : 0.0f;
              double d = 0.0;
              for (uint32_t b = 0; b < 64; b++)
                d += std::fabs(t->block[e][b] - tp->block[e][b]);
              r->de[e] = float(d / 64.0);
            }
          }
        }

        // the eyes' difference of the session (new pictures in the game only)
        if (t && (!p || p->thumb != r->thumb) && !r->s.menu) {
          w_lrHist[std::min<uint32_t>(uint32_t(r->lr * 4.0f), 256)]++;
          w_lrN++;
        }

        if (w_resolved >= 1)
          detect(w_resolved - 1);

        w_resolved++;
      }

      // the events whose 6 slots after are resolved
      for (size_t i = 0; i < w_pending.size(); ) {
        if (w_resolved > w_pending[i].center + After || w_resolved + SlotRing / 2 < w_copied) {
          emitEvent(w_pending[i]);
          w_pending.erase(w_pending.begin() + i);
        } else {
          i++;
        }
      }
    }

    void windowLine(int64_t now) {
      Window& w = w_win;
      double fillUs = 0.0, fillMost = 0.0;
      uint64_t fillN = 0, missed = 0;
      {
        std::lock_guard<std::mutex> lock(g_m);
        fillUs = g_fillUsSum; fillMost = g_fillUsMost; fillN = g_fillN; missed = g_missed;
        g_fillUsSum = g_fillUsMost = 0.0;
        g_fillN = 0;
      }

      if (w.slots) {
        std::string s = str::format("VR: Stats framediag: win=", r2(qpcUs(w.from, now) * 1e-6), " slots=", w.slots);
        for (uint32_t o = 0; o < 7; o++)
          s += str::format(" ", OriginNames[o], "=", w.origin[o]);
        for (uint32_t d = 0; d < 8; d++)
          s += str::format(" ", DetNames[d], "=", w.det[d]);
        s += str::format(" events=", w.events, " suppressed=", w.suppressed, " dumps=", w.dumps);
        for (uint32_t m = 0; m < 6; m++) {
          s += str::format(" ", ModeNames[m], "_n=", w.modeN[m], " ", ModeNames[m], "_hits=", w.modeHits[m]);
          for (uint32_t d = 0; d < 8; d++)
            if (w.modeDet[m][d]) s += str::format(" ", ModeNames[m], "_", DetNames[d], "=", w.modeDet[m][d]);
        }
        for (uint32_t g = 0; g < 6; g++) {
          s += str::format(" ", GroupNames[g], "_n=", w.groupN[g], " ", GroupNames[g], "_hits=", w.groupHits[g]);
          for (uint32_t d = 0; d < 8; d++)
            if (w.groupDet[g][d]) s += str::format(" ", GroupNames[g], "_", DetNames[d], "=", w.groupDet[g][d]);
        }
        const double med = lrMedian();
        const double fillAvg = fillN ? fillUs / double(fillN) : 0.0;
        const double workerAvg = w.slots ? w.workerUs / double(w.slots) : 0.0;
        s += str::format(" lum_avg=", w.lumN ? r1(w.lumSum / double(w.lumN)) : std::string("-"), " lr_median=", med > 0.0 ? r2(med) : std::string("-"),
          " cost_cpu_us=", r1(fillAvg + workerAvg), " cost_fill_us=", r1(fillAvg), " cost_fill_us_max=", r1(fillMost), " cost_worker_us=", r1(workerAvg),
          " cost_gpu_ms=", w.gpuN ? str::format(std::round(w.gpuSum / double(w.gpuN) * 1000.0) / 1000.0) : std::string("-"),
          " cost_gpu_ms_max=", w.gpuN ? str::format(std::round(w.gpuMost * 1000.0) / 1000.0) : std::string("-"),
          " thumbs=", w.thumbs, " thumbs_missed=", missed - w_missedSeen, " thumbs_late=", w.late,
          " one_eye_l=", w.oneEye[0], " one_eye_r=", w.oneEye[1]);
        Logger::info(s);
      }

      w_missedSeen = missed;
      w = Window();
      w.from = now;
    }

    void workerLoop() {
      w_win.from = qpcNow();

      while (true) {
        {
          std::unique_lock<std::mutex> lock(g_wm);
          g_wcv.wait_for(lock, std::chrono::milliseconds(4), [] { return g_stop; });
          if (g_stop)
            break;
        }

        const int64_t t0 = qpcNow();
        pollEntries();

        // the new slots copied
        {
          std::lock_guard<std::mutex> lock(g_m);
          if (g_slotN > w_copied + SlotRing)
            w_copied = g_slotN - SlotRing;
          for (; w_copied < g_slotN; w_copied++)
            w_recs[w_copied % SlotRing] = g_slots[w_copied % SlotRing];
        }

        resolve();
        const int64_t t1 = qpcNow();
        w_win.workerUs += qpcUs(t0, t1);

        if (qpcUs(w_win.from, t1) >= WindowS * 1e6)
          windowLine(t1);
      }
    }

  }

  // -------------------------------------------------------------------------------------------------------------------------------------
  void vrFrameDiagConfigure(const Config& config) {
    g_on   = config.getOption<bool>("d3d9.vrFrameDiag", true);
    g_dump = config.getOption<bool>("d3d9.vrFrameDiagDump", true);
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::snprintf(w_stamp, sizeof(w_stamp), "%04d%02d%02d-%02d%02d%02d", int(st.wYear), int(st.wMonth), int(st.wDay), int(st.wHour), int(st.wMinute), int(st.wSecond));
    Logger::info(g_on.load()
      ? str::format("VR: FrameDiag (framediag0812, d3d9.vrFrameDiag ON; read only, nothing shown changes): each slot kept (ring of ", SlotRing,
          "), each NEW picture sent thumbnailed on the GPU (64x64 per eye, blits; read back by a worker, never waited for); detectors: blink (mean luminance moves > ",
          int(BlinkRel * 100), "% and > ", BlinkMinAbs, " and comes back within ", int(BlinkBackRel * 100), "%), black (< ", BlackMean, " after > ", BlackBefore,
          "), empty (spread < ", EmptySd, " after > ", EmptyBeforeSd, "), back-and-forth (> ", JitterPx, " px one way then > ", JitterPx, " px back), blur (edge energy drops > ",
          int(BlurDrop * 100), "% and comes back to ", int(BlurBack * 100), "%, energy > ", BlurMinEnergy, "), ghost (>= ", GhostBlocks, " blocks of 8x8 px differ by > ", GhostLum,
          " in one slot only, the picture still < ", GhostStillPx, " px), eyes (left vs right > ", EyesFactor, "x the session's median and > ", EyesMinAbs, ", after ", EyesMinSamples,
          " pictures; or one eye alone: its picture moved > ", OneEyeShiftPx, " px apart from the other's or changed > ", OneEyeChange, " and > ", OneEyeFactor, "x the other's), fg_jolt / slot_jolt; 'VR: FrameDiag EVENT #N' with ", Before, " slots before and ", After, " after, at most ", EventsMax, " a session, 1 per ", EventGapS,
          " s; PNG thumbnails ", g_dump.load() ? str::format("ON (d3d9.vrFrameDiagDump, at most ", DumpsMax, " events) in <game>\\fnvvr\\framediag\\", w_stamp) : std::string("off (d3d9.vrFrameDiagDump)"),
          "; 'VR: Stats framediag' every ", WindowS, " s")
      : std::string("VR: FrameDiag off (d3d9.vrFrameDiag False)"));
    vrEyeFaultConfigure(config);   // 08/12 (eyefault0812)
    vrEyeQualityConfigure(config);   // 08/12 (eyeq0812)
  }

  bool vrFrameDiagOn() {
    return g_on.load(std::memory_order_relaxed) || vrEyeFaultOn() || vrEyeQualityOn();   // 08/12 (eyefault0812, eyeq0812): they read the generated pairs too
  }

  void vrFrameDiagGenReadable(bool readable) {
    if (g_genSrc.exchange(readable) && !readable)
      Logger::warn("VR: FrameDiag: the runtime refused TRANSFER_SRC on the generated swapchains (made as before): no thumbnails of generated pairs");
  }

  void vrFrameDiagInit(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device, uint32_t queueFamily) {
    // 08/12 (eyefault0812): the eye fault recorder made after this, whatever way this returns
    struct EyeFaultAfter {
      PFN_vkGetInstanceProcAddr gipa; VkInstance instance; VkPhysicalDevice phys; VkDevice device; uint32_t family;
      ~EyeFaultAfter() { vrEyeFaultInit(gipa, instance, phys, device, family); vrEyeQualityInit(gipa, instance, phys, device, family); }   // (+ 08/12 eyeq0812)
    } eyeFaultAfter = { gipa, instance, physicalDevice, device, queueFamily };

    if (!g_on.load() || g_ready.load() || !gipa)
      return;

    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
    auto memProps = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
    auto devProps = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
    auto famProps = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    g_vk.formatProps = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(gipa(instance, "vkGetPhysicalDeviceFormatProperties"));

    if (!gdpa || !memProps || !g_vk.formatProps) {
      Logger::warn("VR: FrameDiag: Vulkan functions missing: off");
      return;
    }

    g_vk.device = device;
    g_vk.phys = physicalDevice;
    g_vk.family = queueFamily;
    auto ld = [&] (auto& target, const char* name) {
      target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(gdpa(device, name));
      return target != nullptr;
    };

    bool ok = ld(g_vk.createImage, "vkCreateImage") & ld(g_vk.destroyImage, "vkDestroyImage") & ld(g_vk.imageReq, "vkGetImageMemoryRequirements")
      & ld(g_vk.allocateMemory, "vkAllocateMemory") & ld(g_vk.freeMemory, "vkFreeMemory") & ld(g_vk.bindImage, "vkBindImageMemory")
      & ld(g_vk.createBuffer, "vkCreateBuffer") & ld(g_vk.destroyBuffer, "vkDestroyBuffer") & ld(g_vk.bufferReq, "vkGetBufferMemoryRequirements")
      & ld(g_vk.bindBuffer, "vkBindBufferMemory") & ld(g_vk.mapMemory, "vkMapMemory") & ld(g_vk.unmapMemory, "vkUnmapMemory")
      & ld(g_vk.createPool, "vkCreateCommandPool") & ld(g_vk.destroyPool, "vkDestroyCommandPool") & ld(g_vk.allocCmds, "vkAllocateCommandBuffers")
      & ld(g_vk.resetCmd, "vkResetCommandBuffer") & ld(g_vk.beginCmd, "vkBeginCommandBuffer") & ld(g_vk.endCmd, "vkEndCommandBuffer")
      & ld(g_vk.barrier, "vkCmdPipelineBarrier") & ld(g_vk.blit, "vkCmdBlitImage") & ld(g_vk.copyToBuffer, "vkCmdCopyImageToBuffer")
      & ld(g_vk.fillBuffer, "vkCmdFillBuffer") & ld(g_vk.createFence, "vkCreateFence") & ld(g_vk.destroyFence, "vkDestroyFence")
      & ld(g_vk.fenceStatus, "vkGetFenceStatus") & ld(g_vk.resetFences, "vkResetFences") & ld(g_vk.waitFences, "vkWaitForFences")
      & ld(g_vk.submit, "vkQueueSubmit");

    if (!ok) {
      Logger::warn("VR: FrameDiag: Vulkan device functions missing: off");
      return;
    }

    VkPhysicalDeviceMemoryProperties mp = { };
    memProps(physicalDevice, &mp);

    // the read-back buffer: 32 entries of both eyes' 64x64 RGBA + their markers; host-cached memory first (the worker reads it)
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size  = MarkerBase + EntryCount * 4;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    if (g_vk.createBuffer(device, &bi, nullptr, &g_buf) != VK_SUCCESS) {
      g_buf = VK_NULL_HANDLE;
      Logger::warn("VR: FrameDiag: the read-back buffer could not be made: off");
      return;
    }

    VkMemoryRequirements req;
    g_vk.bufferReq(device, g_buf, &req);
    VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memoryType(mp, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    const bool cached = alloc.memoryTypeIndex != UINT32_MAX;
    if (!cached)
      alloc.memoryTypeIndex = memoryType(mp, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

    void* mapped = nullptr;
    if (alloc.memoryTypeIndex == UINT32_MAX || g_vk.allocateMemory(device, &alloc, nullptr, &g_bufMem) != VK_SUCCESS
     || g_vk.bindBuffer(device, g_buf, g_bufMem, 0) != VK_SUCCESS || g_vk.mapMemory(device, g_bufMem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
      Logger::warn("VR: FrameDiag: the read-back memory could not be had: off");
      vrFrameDiagShutdown();
      return;
    }

    g_map = static_cast<uint8_t*>(mapped);
    std::memset(g_map, 0, size_t(bi.size));

    if (!makeWork(g_work[0], VK_FORMAT_R8G8B8A8_UNORM, mp))
      Logger::warn("VR: FrameDiag: the UNORM work image could not be made: no thumbnails of real frames");
    if (!makeWork(g_work[1], VK_FORMAT_R8G8B8A8_SRGB, mp))
      Logger::warn("VR: FrameDiag: the sRGB work image could not be made: no thumbnails of generated pairs");

    VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = queueFamily;
    VkCommandBufferAllocateInfo ci = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    ci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ci.commandBufferCount = CmdCount;

    if (g_vk.createPool(device, &pi, nullptr, &g_pool) != VK_SUCCESS || (ci.commandPool = g_pool, g_vk.allocCmds(device, &ci, g_cmds) != VK_SUCCESS)) {
      Logger::warn("VR: FrameDiag: command buffers unavailable: off");
      vrFrameDiagShutdown();
      return;
    }

    for (uint32_t i = 0; i < CmdCount; i++) {
      VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
      if (g_vk.createFence(device, &fi, nullptr, &g_fences[i]) != VK_SUCCESS) {
        g_fences[i] = VK_NULL_HANDLE;
        Logger::warn("VR: FrameDiag: fences unavailable: off");
        vrFrameDiagShutdown();
        return;
      }
    }

    // GPU timestamps round our blits (the queue family's valid bits)
    uint32_t validBits = 0;
    if (famProps) {
      uint32_t n = 0;
      famProps(physicalDevice, &n, nullptr);
      std::vector<VkQueueFamilyProperties> fams(n);
      famProps(physicalDevice, &n, fams.data());
      if (queueFamily < n)
        validBits = fams[queueFamily].timestampValidBits;
    }

    if (validBits && devProps && ld(g_vk.createQueries, "vkCreateQueryPool") & ld(g_vk.destroyQueries, "vkDestroyQueryPool")
     & ld(g_vk.resetQueries, "vkCmdResetQueryPool") & ld(g_vk.timestamp, "vkCmdWriteTimestamp") & ld(g_vk.queryResults, "vkGetQueryPoolResults")) {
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

    w_store = new Thumb[StoreCount];
    g_stop = false;
    g_worker = std::thread(workerLoop);
    g_vk.ok = true;
    g_ready = true;
    Logger::info(str::format("VR: FrameDiag: ready: work images 2 x ", WorkSize, "x", WorkSize, " (", WorkLevels, " levels, 2 layers; ~22 MB of VRAM), read-back ",
      (MarkerBase + EntryCount * 4) / 1024, " KB ", cached ? "host-cached" : "host-visible (uncached: slower reads)", ", GPU timestamps ", g_queries ? "on" : "off (none on this queue family)"));
  }

  void vrFrameDiagShutdown() {
    vrEyeFaultShutdown();   // 08/12 (eyefault0812)
    vrEyeQualityShutdown();   // 08/12 (eyeq0812)
    g_ready = false;

    if (g_worker.joinable()) {
      {
        std::lock_guard<std::mutex> lock(g_wm);
        g_stop = true;
      }
      g_wcv.notify_all();
      g_worker.join();
    }

    if (!g_vk.device)
      return;

    for (uint32_t i = 0; i < CmdCount; i++) {
      if (g_fences[i]) {
        if (g_fenceUsed[i])
          g_vk.waitFences(g_vk.device, 1, &g_fences[i], VK_TRUE, 1'000'000'000ull);
        g_vk.destroyFence(g_vk.device, g_fences[i], nullptr);
      }
      g_fences[i] = VK_NULL_HANDLE;
      g_fenceUsed[i] = false;
    }

    if (g_pool)
      g_vk.destroyPool(g_vk.device, g_pool, nullptr);
    g_pool = VK_NULL_HANDLE;

    if (g_queries && g_vk.destroyQueries)
      g_vk.destroyQueries(g_vk.device, g_queries, nullptr);
    g_queries = VK_NULL_HANDLE;

    for (auto& w : g_work) {
      if (w.image)
        g_vk.destroyImage(g_vk.device, w.image, nullptr);
      if (w.memory)
        g_vk.freeMemory(g_vk.device, w.memory, nullptr);
      w = Work();
    }

    if (g_map && g_vk.unmapMemory)
      g_vk.unmapMemory(g_vk.device, g_bufMem);
    g_map = nullptr;
    if (g_buf)
      g_vk.destroyBuffer(g_vk.device, g_buf, nullptr);
    g_buf = VK_NULL_HANDLE;
    if (g_bufMem)
      g_vk.freeMemory(g_vk.device, g_bufMem, nullptr);
    g_bufMem = VK_NULL_HANDLE;

    delete[] w_store;
    w_store = nullptr;
    g_vk.ok = false;
    g_vk.device = VK_NULL_HANDLE;

    std::lock_guard<std::mutex> lock(g_m);
    for (auto& e : g_entries)
      e = Entry();
  }

  void vrFrameDiagRecordReal(VkCommandBuffer cmd, VkImage left, VkImage right, uint32_t width, uint32_t height, VkFormat format) {
    vrEyeFaultSubmitReal(cmd, left, right, width, height, format);   // 08/12 (eyefault0812)
    vrEyeQualitySubmitReal(cmd, left, right, width, height, format);   // 08/12 (eyeq0812)
    if (!g_ready.load(std::memory_order_relaxed))
      return;

    const int64_t t0 = qpcNow();
    const Work& w = g_work[isSrgb(format) ? 1 : 0];
    const FormatInfo& fi = formatInfo(format);
    uint32_t seq = 0;
    int32_t e = -1;

    if (w.ok && fi.blit && left && right && width && height && (e = takeEntry(seq)) >= 0) {
      const VkImage src[2] = { left, right };
      recordChain(cmd, src, width, height, fi.linear, w, uint32_t(e), seq);
      g_slotReal = g_lastRealThumb = seq;
    } else {
      if (e < 0 && !(w.ok && fi.blit)) {
        std::lock_guard<std::mutex> lock(g_m);
        g_missed++;
      }
      g_slotReal = g_lastRealThumb = 0;
    }

    g_fillUsNow += qpcUs(t0, qpcNow());
  }

  void vrFrameDiagGenPair(VkQueue queue, const VrFgRequest& request) {
    vrEyeFaultGenPair(queue, request, g_genSrc.load());   // 08/12 (eyefault0812)
    vrEyeQualityGenPair(queue, request, g_genSrc.load());   // 08/12 (eyeq0812)
    if (!g_ready.load(std::memory_order_relaxed))
      return;

    const int64_t t0 = qpcNow();
    g_slotGen = g_lastGenThumb = 0;
    for (uint32_t i = 0; i < 2; i++) {
      const VrFgView& v = request.newViews[i];
      for (uint32_t k = 0; k < 4; k++) g_lastGenNew[i][k] = v.orientation[k];
      for (uint32_t k = 0; k < 3; k++) g_lastGenNew[i][4 + k] = v.position[k];
    }
    g_lastGenDisplay = request.displayNs;
    g_lastGenFrom = request.fromNs;

    const Work& w = g_work[isSrgb(request.targetFormat) ? 1 : 0];
    const FormatInfo& fi = formatInfo(request.targetFormat);
    const uint32_t k = g_nextCmd;
    const bool cmdFree = !g_fenceUsed[k] || g_vk.fenceStatus(g_vk.device, g_fences[k]) == VK_SUCCESS;
    uint32_t seq = 0;
    int32_t e = -1;

    if (!queue || !g_genSrc.load(std::memory_order_relaxed) || !w.ok || !fi.blit || !cmdFree || !request.targets[0] || !request.targets[1]
     || (e = takeEntry(seq)) < 0) {
      if (e < 0 && !(queue && g_genSrc.load(std::memory_order_relaxed) && w.ok && fi.blit && cmdFree && request.targets[0] && request.targets[1])) {
        std::lock_guard<std::mutex> lock(g_m);
        g_missed++;
      }
      g_fillUsNow += qpcUs(t0, qpcNow());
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

    // (the pictures are still acquired, not released: the runtime does not read them yet; left as the generator left them)
    for (uint32_t i = 0; i < 2; i++)
      imageBarrier(cmd, request.targets[i], 0, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

    recordChain(cmd, request.targets, request.targetWidth, request.targetHeight, fi.linear, w, uint32_t(e), seq);

    for (uint32_t i = 0; i < 2; i++)
      imageBarrier(cmd, request.targets[i], 0, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);

    g_vk.endCmd(cmd);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;

    if (g_vk.submit(queue, 1, &si, g_fences[k]) == VK_SUCCESS) {
      g_fenceUsed[k] = true;
      g_slotGen = g_lastGenThumb = seq;
    } else {
      dropEntry(e);
    }

    g_fillUsNow += qpcUs(t0, qpcNow());
  }

  void vrFrameDiagTrigger(const char* why) {
    vrEyeFaultAutoMark(why);   // 08/12 (eyefault0812): fg_jolt (> 120 px) / slot_jolt
    if (!g_ready.load(std::memory_order_relaxed) || !why)
      return;
    std::snprintf(g_joltNow, sizeof(g_joltNow), "%s", why);
  }

  void vrFrameDiagSlot(const VrFdSlot& slot) {
    vrEyeFaultSlot(slot);   // 08/12 (eyefault0812)
    vrEyeQualitySlot(slot);   // 08/12 (eyeq0812)
    if (!g_ready.load(std::memory_order_relaxed))
      return;

    const int64_t t0 = qpcNow();
    Rec r;
    r.s = slot;

    switch (slot.origin) {
      case VrFdOrigin::Real:       r.thumb = g_slotReal; break;
      case VrFdOrigin::Gen1:
      case VrFdOrigin::Gen2:
      case VrFdOrigin::GenForward: r.thumb = g_slotGen; break;
      case VrFdOrigin::Held:       r.thumb = g_lastGenThumb; break;
      case VrFdOrigin::Repeat:     r.thumb = g_lastRealThumb; break;
      default:                     r.thumb = 0; break;
    }

    if (slot.copied)
      g_lastRealTook = slot.tookQpc;

    const bool gen = slot.origin == VrFdOrigin::Gen1 || slot.origin == VrFdOrigin::Gen2 || slot.origin == VrFdOrigin::GenForward;

    if (gen || slot.origin == VrFdOrigin::Held) {
      // the generated picture's own pose (the one it was warped to) and times
      std::memcpy(r.s.image, g_lastGenNew, sizeof(r.s.image));
      r.drawnFor = g_lastGenDisplay;
      r.source = g_lastGenFrom;
      if (gen)
        r.genGpuMs = vrFrameGenStats().gpuMs;
    } else {
      r.drawnFor = slot.drawnForNs;
      r.source = slot.drawnForNs;
    }

    r.s.tookQpc = slot.copied ? slot.tookQpc : g_lastRealTook;

    // the game camera this slot presents (with our frame gen: as it presented it; else the shown real frame's)
    uint32_t bucket = 5;
    if (slot.fgOn) {
      r.hasCam = vrFrameGenPresentedCam(r.camPos, r.camYaw, bucket);
    } else if (slot.cam.valid) {
      r.hasCam = true;
      std::memcpy(r.camPos, slot.cam.pos, sizeof(r.camPos));
      r.camYaw = slot.cam.yaw;
      bucket = slot.cam.bucket;
    }

    r.mask = vrComposeLastMask();
    r.menuBits = (r.mask & vrComposeMenuBits()) != 0;
    if (r.menuBits)
      r.s.menu = true;
    r.bucket = r.s.menu ? 4u : r.hasCam ? std::min<uint32_t>(bucket, 4) : 5u;

    if (g_joltNow[0]) {
      std::memcpy(r.jolt, g_joltNow, sizeof(r.jolt));
      r.jolt[sizeof(r.jolt) - 1] = 0;
      g_joltNow[0] = 0;
    }

    g_slotReal = g_slotGen = 0;
    const double us = g_fillUsNow + qpcUs(t0, qpcNow());
    r.fillUs = us;
    g_fillUsNow = 0.0;

    std::lock_guard<std::mutex> lock(g_m);
    r.n = g_slotN;
    g_slots[g_slotN % SlotRing] = r;
    g_slotN++;
    g_fillUsSum += us;
    g_fillUsMost = std::max(g_fillUsMost, us);
    g_fillN++;
  }

}
