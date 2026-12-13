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
#include "vr_eye_quality.h"
#include "vr_eye_quality_core.h"
#include "vr_frame_diag.h"
#include "vr_framegen.h"
#include "vr_stats.h"

// 08/12 (eyeq0812, d3d9.vrEyeQuality): per-eye quality of each picture shown (see vr_eye_quality.h). READ ONLY: the threads that make the
// pictures only append blits of them into our own images and one copy into a host buffer (a marker word written last); the worker reads an
// entry when its marker shows (never waiting for the GPU); the photos are read and written by their own thread.

namespace dxvk {

  namespace {

    using namespace veqc;

    const char* const OriginNames[7] = { "none", "real", "gen1", "gen2", "genf", "rep", "held" };
    const char* const ModeNames[6] = { "plain", "ssw", "fg36", "grid3", "menu", "fill" };
    constexpr uint32_t PicOrigins = 5;                // stats by origin 1..4 (real gen1 gen2 genf); 0 unused

    constexpr uint32_t RingW = 1024;                  // the photo ring's width (the eye's aspect kept)
    constexpr uint32_t RingN = 4;                     // pictures in the ring (2 layers each)
    constexpr uint32_t PhotoPics = 3;                 // the newest 3 in a photo
    constexpr uint32_t EntryCount = 8;
    constexpr VkDeviceSize LayerBytes = VkDeviceSize(T) * T * 4;
    constexpr VkDeviceSize EntryBytes = LayerBytes * 4;   // c L, c R, n L, n R
    constexpr VkDeviceSize MarkerBase = EntryBytes * EntryCount;
    constexpr uint32_t CmdCount = 4;
    constexpr double   WindowS = 5.0;
    constexpr uint32_t RollN = 72, RollEvery = 36;    // the auto mark's look: the last 72 pictures, every 36
    constexpr double   AutoGapS = 10.0;
    constexpr uint32_t AutoMax = 20, UserPhotosMax = 60;
    constexpr float    FlipDeadPx = 1.0f;             // a mid error under this (output px) is no flip

    std::atomic<bool> g_on { true }, g_photosOn { true }, g_ready { false };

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
      PFN_vkUnmapMemory unmapMemory = nullptr;
      PFN_vkCreateCommandPool createPool = nullptr;
      PFN_vkAllocateCommandBuffers allocCmds = nullptr;
      PFN_vkResetCommandBuffer resetCmd = nullptr;
      PFN_vkBeginCommandBuffer beginCmd = nullptr;
      PFN_vkEndCommandBuffer endCmd = nullptr;
      PFN_vkCmdPipelineBarrier barrier = nullptr;
      PFN_vkCmdBlitImage blit = nullptr;
      PFN_vkCmdCopyImageToBuffer copyToBuffer = nullptr;
      PFN_vkCmdFillBuffer fillBuffer = nullptr;
      PFN_vkCreateFence createFence = nullptr;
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

    struct Imgs {   // one per variant (UNORM / sRGB: the blits keep the stored values)
      VkImage work = VK_NULL_HANDLE, ring = VK_NULL_HANDLE;   // work: 256x256 x 4 layers; ring: RingW x g_ringH x RingN*2 layers
      VkDeviceMemory workMem = VK_NULL_HANDLE, ringMem = VK_NULL_HANDLE;
      bool ok = false, failed = false;
    };
    Imgs            g_imgs[2];
    uint32_t        g_ringH = 0;                 // set by the first picture (the eye's aspect)
    std::mutex      g_rec;                       // the recording threads (images, ring, photo request, command buffers)
    VkBuffer        g_buf = VK_NULL_HANDLE;
    VkDeviceMemory  g_bufMem = VK_NULL_HANDLE;
    uint8_t*        g_map = nullptr;
    VkBuffer        g_photoBuf = VK_NULL_HANDLE;   // PhotoPics * 2 layers of RingW x g_ringH RGBA + a marker; mapped only by the photo thread
    VkDeviceMemory  g_photoMem = VK_NULL_HANDLE;
    VkDeviceSize    g_photoBytes = 0;
    bool            g_photoFailed = false;
    VkQueryPool     g_queries = VK_NULL_HANDLE;
    VkCommandPool   g_pool = VK_NULL_HANDLE;
    VkCommandBuffer g_cmds[CmdCount] = { };
    VkFence         g_fences[CmdCount] = { };
    bool            g_fenceUsed[CmdCount] = { };
    uint32_t        g_nextCmd = 0;
    bool            g_cachedMem = false;

    struct FormatInfo { VkFormat format = VK_FORMAT_UNDEFINED; bool blit = false, linear = false; };
    FormatInfo      g_formats[8];

    bool isSrgb(VkFormat f) {
      return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_A8B8G8R8_SRGB_PACK32
          || f == VK_FORMAT_R8G8B8_SRGB || f == VK_FORMAT_B8G8R8_SRGB;
    }

    FormatInfo formatInfo(VkFormat f) {   // (g_rec held)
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

    bool makeImage(VkFormat format, uint32_t w, uint32_t h, uint32_t layers, VkImage& image, VkDeviceMemory& memory, VkDeviceSize& size) {
      VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
      info.imageType   = VK_IMAGE_TYPE_2D;
      info.format      = format;
      info.extent      = { w, h, 1 };
      info.mipLevels   = 1;
      info.arrayLayers = layers;
      info.samples     = VK_SAMPLE_COUNT_1_BIT;
      info.tiling      = VK_IMAGE_TILING_OPTIMAL;
      info.usage       = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      if (g_vk.createImage(g_vk.device, &info, nullptr, &image) != VK_SUCCESS) {
        image = VK_NULL_HANDLE;
        return false;
      }
      VkMemoryRequirements req;
      g_vk.imageReq(g_vk.device, image, &req);
      VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      alloc.allocationSize  = req.size;
      alloc.memoryTypeIndex = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      if (alloc.memoryTypeIndex == UINT32_MAX || g_vk.allocateMemory(g_vk.device, &alloc, nullptr, &memory) != VK_SUCCESS
       || g_vk.bindImage(g_vk.device, image, memory, 0) != VK_SUCCESS) {
        g_vk.destroyImage(g_vk.device, image, nullptr);
        if (memory) g_vk.freeMemory(g_vk.device, memory, nullptr);
        image = VK_NULL_HANDLE;
        memory = VK_NULL_HANDLE;
        return false;
      }
      size = req.size;
      return true;
    }

    // the photo buffer (made with the first ring: its size follows the eye's aspect)
    void makePhotoBuffer() {
      if (g_photoBuf || g_photoFailed || !g_photosOn.load())
        return;
      g_photoBytes = VkDeviceSize(PhotoPics) * 2 * RingW * g_ringH * 4;
      VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
      bi.size  = g_photoBytes + 4;
      bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      if (g_vk.createBuffer(g_vk.device, &bi, nullptr, &g_photoBuf) != VK_SUCCESS) {
        g_photoBuf = VK_NULL_HANDLE;
        g_photoFailed = true;
        Logger::warn("VR: EyeQ: the photo buffer could not be made: no photos");
        return;
      }
      VkMemoryRequirements req;
      g_vk.bufferReq(g_vk.device, g_photoBuf, &req);
      VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      alloc.allocationSize = req.size;
      alloc.memoryTypeIndex = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
      if (alloc.memoryTypeIndex == UINT32_MAX)
        alloc.memoryTypeIndex = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      if (alloc.memoryTypeIndex == UINT32_MAX || g_vk.allocateMemory(g_vk.device, &alloc, nullptr, &g_photoMem) != VK_SUCCESS
       || g_vk.bindBuffer(g_vk.device, g_photoBuf, g_photoMem, 0) != VK_SUCCESS) {
        g_vk.destroyBuffer(g_vk.device, g_photoBuf, nullptr);
        if (g_photoMem) g_vk.freeMemory(g_vk.device, g_photoMem, nullptr);
        g_photoBuf = VK_NULL_HANDLE;
        g_photoMem = VK_NULL_HANDLE;
        g_photoFailed = true;
        Logger::warn("VR: EyeQ: the photo buffer had no memory: no photos");
        return;
      }
      Logger::info(str::format("VR: EyeQ: photo buffer ", (g_photoBytes + 524288) / 1048576, " MB (host memory, mapped only while the photo thread reads it)"));
    }

    const Imgs* imgsOf(bool srgb, uint32_t width, uint32_t height) {   // (g_rec held)
      Imgs& m = g_imgs[srgb ? 1 : 0];
      if (m.ok || m.failed)
        return m.ok ? &m : nullptr;
      if (!g_ringH)
        g_ringH = std::clamp((uint32_t(std::lround(double(RingW) * height / std::max(1u, width))) + 1u) & ~1u, 256u, 2048u);
      const VkFormat f = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
      VkDeviceSize ws = 0, rs = 0;
      if (!makeImage(f, T, T, 4, m.work, m.workMem, ws) || !makeImage(f, RingW, g_ringH, RingN * 2, m.ring, m.ringMem, rs)) {
        if (m.work) { g_vk.destroyImage(g_vk.device, m.work, nullptr); g_vk.freeMemory(g_vk.device, m.workMem, nullptr); }
        m.work = VK_NULL_HANDLE;
        m.workMem = VK_NULL_HANDLE;
        m.failed = true;
        Logger::warn(str::format("VR: EyeQ: the ", srgb ? "sRGB" : "UNORM", " images could not be made: those pictures are not read"));
        return nullptr;
      }
      m.ok = true;
      Logger::info(str::format("VR: EyeQ: ", srgb ? "sRGB" : "UNORM", " images made: work ", T, "x", T, " x 4 layers, photo ring ", RingW, "x", g_ringH, " x ", RingN * 2,
        " layers (", (ws + rs + 524288) / 1048576, " MB of video memory); the eye is ", width, "x", height));
      makePhotoBuffer();
      return &m;
    }

    void imageBarrier(VkCommandBuffer cmd, VkImage image, uint32_t layer, uint32_t layers, VkImageLayout from, VkImageLayout to,
        VkAccessFlags srcAccess, VkAccessFlags dstAccess, VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage) {
      VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
      b.srcAccessMask = srcAccess;
      b.dstAccessMask = dstAccess;
      b.oldLayout = from;
      b.newLayout = to;
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = image;
      b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, layer, layers };
      g_vk.barrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    void bufferToHost(VkCommandBuffer cmd, VkBuffer buf, VkDeviceSize offset, VkDeviceSize size, VkDeviceSize markerAt, uint32_t marker) {
      VkBufferMemoryBarrier bb = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
      bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      bb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      bb.buffer = buf;
      bb.offset = offset;
      bb.size   = size;
      g_vk.barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &bb, 0, nullptr);
      g_vk.fillBuffer(cmd, buf, markerAt, 4, marker);
      bb.offset = 0;
      bb.size   = VK_WHOLE_SIZE;
      bb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
      g_vk.barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &bb, 0, nullptr);
    }

    // ---- shared between the recording threads and the worker (g_m) ---------------------------------------------------------------
    std::mutex g_m;
    struct Entry { uint32_t seq = 0; bool busy = false; };
    Entry    g_entries[EntryCount];
    uint32_t g_nextEntry = 0, g_seq = 0;

    struct Cap {   // one picture read (both eyes)
      uint64_t group = 0;
      uint32_t entry = 0, seq = 0;
      bool     gen = false;
      int64_t  qpc = 0;
      double   cpuUs = 0.0;
      uint32_t width = 0, height = 0;
      bool     lensOk = false;
      Lens     lens[2];
      float    pose[2][7] = { };   // the picture's own (the generated pair's new views / the real frame's views)
    };

    struct SlotNote {
      VrFdSlot slot;
      uint64_t group = 0;   // the new picture it showed (0: none)
      bool     unread = false;   // a new picture shown that was not read (its read failed): the sequence breaks
    };

    struct PhotoReq {   // the photo thread's
      uint32_t number = 0;
      std::string tag;
      uint32_t count = 0;
      uint64_t groups[PhotoPics] = { };
      uint64_t slots[PhotoPics] = { };
      uint8_t  origins[PhotoPics] = { };
      uint32_t seq = 0;
      int64_t  qpc = 0;
    };

    std::vector<Cap>      q_caps;
    std::vector<SlotNote> q_slots;
    uint64_t q_missed = 0, q_noBlit = 0, q_photoMissed = 0;
    double   q_cpuUs = 0.0;
    uint64_t q_cpuN = 0;

    // ---- the recording threads' own (g_rec) ----
    uint64_t g_group = 0, g_slotPic = 0;
    struct RingPic { uint64_t group = 0; uint32_t variant = 0; uint64_t slot = 0; uint8_t origin = 0; bool shown = false; };
    RingPic  g_ring[RingN];
    uint32_t g_ringAt = 0;                       // pictures written to the ring
    bool     g_submitLensOk = false;
    float    g_submitFov[2][4] = { }, g_submitPose[2][7] = { };
    // the photo wanted (any thread sets it; the next recording takes it)
    std::atomic<bool> g_photoWant { false };
    std::mutex  g_photoMutex;
    uint32_t    g_photoWantNo = 0;
    std::string g_photoWantTag;
    int64_t     g_photoWantAt = 0;
    std::atomic<bool> g_photoBusy { false };      // the buffer holds a photo the photo thread has not read yet
    uint32_t    g_photoSeq = 0;

    // ---- the photo thread ----
    std::thread             g_photoThread;
    std::mutex              g_pm;
    std::condition_variable g_pcv;
    std::deque<PhotoReq>    g_photoQueue;
    bool                    g_photoStop = false;
    char                    w_stamp[32] = { };
    std::atomic<uint32_t>   g_photoSets { 0 };

    // ---- the worker ----
    std::thread             g_worker;
    std::mutex              g_wm;
    std::condition_variable g_wcv;
    bool                    g_stop = false;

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
      return int32_t(e);
    }

    // The newest pictures of the ring copied into the photo buffer (before this recording writes the ring); (g_rec held)
    void recordPhoto(VkCommandBuffer cmd) {
      if (!g_photoWant.load(std::memory_order_relaxed))
        return;
      if (!g_photoBuf || g_photoBusy.load() || !g_ringAt)
        return;   // (kept wanted: the next recording takes it once the buffer is free)
      PhotoReq pr;
      {
        std::lock_guard<std::mutex> lock(g_photoMutex);
        pr.number = g_photoWantNo;
        pr.tag = g_photoWantTag;
        g_photoWant = false;
      }
      VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
      mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      g_vk.barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
      const uint32_t n = std::min(PhotoPics, g_ringAt);
      for (uint32_t k = 0; k < n; k++) {
        const uint32_t at = (g_ringAt - 1 - k) % RingN;
        const RingPic& rp = g_ring[at];
        const Imgs& m = g_imgs[rp.variant];
        if (!m.ok) continue;
        VkBufferImageCopy c = { };
        c.bufferOffset = VkDeviceSize(k) * 2 * RingW * g_ringH * 4;
        c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, at * 2, 2 };
        c.imageExtent = { RingW, g_ringH, 1 };
        g_vk.copyToBuffer(cmd, m.ring, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_photoBuf, 1, &c);
        pr.groups[k] = rp.group;
        pr.slots[k] = rp.slot;
        pr.origins[k] = rp.origin;
        pr.count = k + 1;
      }
      pr.seq = ++g_photoSeq;
      if (!pr.seq) pr.seq = ++g_photoSeq;
      pr.qpc = qpcNow();
      bufferToHost(cmd, g_photoBuf, 0, g_photoBytes, g_photoBytes, pr.seq);
      g_photoBusy = true;
      {
        std::lock_guard<std::mutex> lock(g_pm);
        g_photoQueue.push_back(pr);
      }
      g_pcv.notify_all();
    }

    // Both eyes (layout `layout`, left as they were) read into the ring, the work image and an entry; false: not read (counted). (g_rec held)
    bool capturePair(VkCommandBuffer cmd, const VkImage src[2], VkImageLayout layout, VkFormat format, uint32_t width, uint32_t height, Cap& cap) {
      const int64_t t0 = qpcNow();
      const FormatInfo fi = formatInfo(format);
      const bool srgb = isSrgb(format);
      const Imgs* m = fi.blit && width && height ? imgsOf(srgb, width, height) : nullptr;
      if (!m || !cmd || !src[0] || !src[1]) {
        std::lock_guard<std::mutex> lock(g_m);
        q_noBlit++;
        return false;
      }

      uint32_t seq = 0;
      int32_t e = -1;
      {
        std::lock_guard<std::mutex> lock(g_m);
        e = takeEntry(seq);
        if (e < 0) {
          q_missed++;
          return false;
        }
      }

      recordPhoto(cmd);   // (the ring as it is: before this picture goes in)

      if (g_queries) {
        g_vk.resetQueries(cmd, g_queries, uint32_t(e) * 2, 2);
        g_vk.timestamp(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, g_queries, uint32_t(e) * 2);
      }

      const bool move = layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && layout != VK_IMAGE_LAYOUT_GENERAL;
      const VkImageLayout readAs = move ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : layout;
      for (uint32_t i = 0; i < 2; i++)
        imageBarrier(cmd, src[i], 0, 1, layout, readAs, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

      const uint32_t at = g_ringAt % RingN;
      const VkFilter filter = fi.linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
      imageBarrier(cmd, m->ring, at * 2, 2, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
      imageBarrier(cmd, m->work, 0, 4, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

      // the whole eye into the ring (1024 wide); its centre at its own pixels into work layers 2-3
      const int32_t nx0 = width >= T ? int32_t(width / 2 - T / 2) : 0, ny0 = height >= T ? int32_t(height / 2 - T / 2) : 0;
      const int32_t nx1 = width >= T ? nx0 + T : int32_t(width), ny1 = height >= T ? ny0 + T : int32_t(height);
      for (uint32_t i = 0; i < 2; i++) {
        VkImageBlit r = { };
        r.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        r.srcOffsets[1]  = { int32_t(width), int32_t(height), 1 };
        r.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, at * 2 + i, 1 };
        r.dstOffsets[1]  = { int32_t(RingW), int32_t(g_ringH), 1 };
        g_vk.blit(cmd, src[i], readAs, m->ring, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r, filter);

        VkImageBlit n = { };
        n.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        n.srcOffsets[0]  = { nx0, ny0, 0 };
        n.srcOffsets[1]  = { nx1, ny1, 1 };
        n.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 2 + i, 1 };
        n.dstOffsets[1]  = { int32_t(T), int32_t(T), 1 };
        g_vk.blit(cmd, src[i], readAs, m->work, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &n, VK_FILTER_NEAREST);
      }
      imageBarrier(cmd, m->ring, at * 2, 2, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

      // the ring's central half into work layers 0-1 (256x256)
      for (uint32_t i = 0; i < 2; i++) {
        VkImageBlit c = { };
        c.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, at * 2 + i, 1 };
        c.srcOffsets[0]  = { int32_t(RingW / 4), int32_t(g_ringH / 4), 0 };
        c.srcOffsets[1]  = { int32_t(RingW / 4 + RingW / 2), int32_t(g_ringH / 4 + g_ringH / 2), 1 };
        c.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, i, 1 };
        c.dstOffsets[1]  = { int32_t(T), int32_t(T), 1 };
        g_vk.blit(cmd, m->ring, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m->work, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c, VK_FILTER_LINEAR);
      }
      imageBarrier(cmd, m->work, 0, 4, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

      VkBufferImageCopy c = { };
      c.bufferOffset = EntryBytes * uint32_t(e);
      c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 4 };
      c.imageExtent = { uint32_t(T), uint32_t(T), 1 };
      g_vk.copyToBuffer(cmd, m->work, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_buf, 1, &c);

      if (g_queries)
        g_vk.timestamp(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, g_queries, uint32_t(e) * 2 + 1);
      bufferToHost(cmd, g_buf, EntryBytes * uint32_t(e), EntryBytes, MarkerBase + VkDeviceSize(e) * 4, seq);

      // (what comes after waits for our reads: a layout change or a write of the picture)
      for (uint32_t i = 0; i < 2; i++)
        imageBarrier(cmd, src[i], 0, 1, readAs, layout, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);

      g_ring[at] = RingPic();
      g_ring[at].group = cap.group;
      g_ring[at].variant = srgb ? 1 : 0;
      g_ringAt++;

      cap.entry = uint32_t(e);
      cap.seq = seq;
      cap.qpc = t0;
      cap.width = width;
      cap.height = height;
      cap.cpuUs = double(qpcNow() - t0) * 1e6 / qpcFreq();
      return true;
    }

    void pushCap(const Cap& c) {
      std::lock_guard<std::mutex> lock(g_m);
      q_caps.push_back(c);
      q_cpuUs += c.cpuUs;
      q_cpuN++;
    }

    void wantPhoto(uint32_t number, const std::string& tag) {
      if (!g_photosOn.load() || !g_ready.load())
        return;
      std::lock_guard<std::mutex> lock(g_photoMutex);
      if (g_photoWant.load()) {
        std::lock_guard<std::mutex> l2(g_m);
        q_photoMissed++;   // (one still waiting: this one dropped)
        return;
      }
      g_photoWantNo = number;
      g_photoWantTag = tag;
      g_photoWantAt = qpcNow();
      g_photoWant = true;
    }

    // ---- PNG (deflate: LZ77 + the fixed Huffman codes; the photo thread) ----------------------------------------------------------
    uint32_t crc32(const uint8_t* p, size_t n, uint32_t c) {
      static uint32_t table[256];
      static bool made = false;
      if (!made) {
        for (uint32_t i = 0; i < 256; i++) {
          uint32_t v = i;
          for (int k = 0; k < 8; k++) v = (v & 1) ? 0xEDB88320u ^ (v >> 1) : v >> 1;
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

    struct Bits {
      std::vector<uint8_t>& o;
      uint32_t acc = 0;
      int n = 0;
      explicit Bits(std::vector<uint8_t>& out) : o(out) { }
      void put(uint32_t bits, int count) {
        acc |= bits << n;
        n += count;
        while (n >= 8) { o.push_back(uint8_t(acc)); acc >>= 8; n -= 8; }
      }
      void flush() { if (n) o.push_back(uint8_t(acc)); acc = 0; n = 0; }
    };

    uint32_t reverseBits(uint32_t code, int len) {
      uint32_t r = 0;
      for (int i = 0; i < len; i++) { r = (r << 1) | (code & 1); code >>= 1; }
      return r;
    }

    void putSymbol(Bits& b, int v) {
      if (v < 144)      b.put(reverseBits(0x30 + v, 8), 8);
      else if (v < 256) b.put(reverseBits(0x190 + v - 144, 9), 9);
      else if (v < 280) b.put(reverseBits(v - 256, 7), 7);
      else              b.put(reverseBits(0xC0 + v - 280, 8), 8);
    }

    void deflateFixed(const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
      static const uint16_t lbase[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
      static const uint8_t  lext[29]  = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
      static const uint16_t dbase[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
      static const uint8_t  dext[30]  = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
      constexpr int HashBits = 15;
      std::vector<int32_t> head(size_t(1) << HashBits, -1);
      Bits b(out);
      b.put(1, 1);   // the last block
      b.put(1, 2);   // fixed Huffman
      const int32_t n = int32_t(in.size());
      const uint8_t* d = in.data();
      auto hashAt = [&] (int32_t i) { return ((uint32_t(d[i]) << 10) ^ (uint32_t(d[i + 1]) << 5) ^ d[i + 2]) & ((1u << HashBits) - 1); };
      int32_t i = 0;
      while (i < n) {
        int32_t len = 0, dist = 0;
        if (i + 2 < n) {
          const uint32_t h = hashAt(i);
          const int32_t cand = head[h];
          head[h] = i;
          if (cand >= 0 && i - cand <= 32768) {
            const int32_t most = std::min<int32_t>(258, n - i);
            int32_t l = 0;
            while (l < most && d[cand + l] == d[i + l]) l++;
            if (l >= 3) { len = l; dist = i - cand; }
          }
        }
        if (len) {
          int li = 28;
          while (lbase[li] > len) li--;
          putSymbol(b, 257 + li);
          if (lext[li]) b.put(uint32_t(len - lbase[li]), lext[li]);
          int di = 29;
          while (dbase[di] > dist) di--;
          b.put(reverseBits(uint32_t(di), 5), 5);
          if (dext[di]) b.put(uint32_t(dist - dbase[di]), dext[di]);
          for (int32_t k = 1; k < len && i + k + 2 < n; k++)
            head[hashAt(i + k)] = i + k;
          i += len;
        } else {
          putSymbol(b, d[i]);
          i++;
        }
      }
      putSymbol(b, 256);
      b.flush();
    }

    bool writePng(const std::wstring& path, uint32_t w, uint32_t h, const uint8_t* rgba) {
      // Paeth-filtered rows (RGB)
      std::vector<uint8_t> raw;
      raw.resize(size_t(w * 3 + 1) * h);
      std::vector<uint8_t> prevRow(size_t(w) * 3, 0), row(size_t(w) * 3);
      for (uint32_t y = 0; y < h; y++) {
        const uint8_t* s = rgba + size_t(y) * w * 4;
        for (uint32_t x = 0; x < w; x++) {
          row[x * 3 + 0] = s[x * 4 + 0];
          row[x * 3 + 1] = s[x * 4 + 1];
          row[x * 3 + 2] = s[x * 4 + 2];
        }
        uint8_t* o = raw.data() + size_t(y) * (w * 3 + 1);
        o[0] = 4;
        for (uint32_t k = 0; k < w * 3; k++) {
          const int a = k >= 3 ? row[k - 3] : 0, bb = prevRow[k], c = k >= 3 ? prevRow[k - 3] : 0;
          const int p = a + bb - c, pa = std::abs(p - a), pb = std::abs(p - bb), pc = std::abs(p - c);
          const int pred = (pa <= pb && pa <= pc) ? a : (pb <= pc ? bb : c);
          o[1 + k] = uint8_t(row[k] - pred);
        }
        prevRow.swap(row);
      }
      std::vector<uint8_t> z = { 0x78, 0x01 };
      deflateFixed(raw, z);
      uint32_t a = 1, bsum = 0;
      for (size_t k = 0; k < raw.size(); ) {   // (adler32 in blocks of 5552)
        const size_t end = std::min(raw.size(), k + 5552);
        for (; k < end; k++) { a += raw[k]; bsum += a; }
        a %= 65521; bsum %= 65521;
      }
      put32(z, (bsum << 16) | a);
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

    std::wstring photoDir(std::string& shown) {
      wchar_t exe[MAX_PATH] = { };
      DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
      std::wstring dir(exe, n);
      const size_t slash = dir.find_last_of(L"\\/");
      dir = slash == std::wstring::npos ? std::wstring(L".") : dir.substr(0, slash);
      dir += L"\\fnvvr";
      CreateDirectoryW(dir.c_str(), nullptr);
      dir += L"\\eyeq";
      CreateDirectoryW(dir.c_str(), nullptr);
      std::wstring stamp;
      for (const char* p = w_stamp; *p; p++) stamp.push_back(wchar_t(*p));
      dir += L"\\" + stamp;
      if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return std::wstring();
      shown = str::fromws(dir.c_str());
      return dir;
    }

    void photoLoop() {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
      std::wstring dir;
      std::string dirShown;
      bool dirTried = false;
      while (true) {
        PhotoReq pr;
        {
          std::unique_lock<std::mutex> lock(g_pm);
          g_pcv.wait(lock, [] { return g_photoStop || !g_photoQueue.empty(); });
          if (g_photoStop)
            break;
          pr = g_photoQueue.front();
          g_photoQueue.pop_front();
        }
        // the marker (the GPU's copy done): checked every 5 ms, never waited on (2 s at most)
        void* mapped = nullptr;
        if (g_vk.mapMemory(g_vk.device, g_photoMem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS || !mapped) {
          Logger::warn(str::format("VR: EyeQ photos #", pr.number, ": the photo buffer could not be mapped (32-bit address space?): none saved"));
          g_photoBusy = false;
          continue;
        }
        const uint8_t* base = static_cast<const uint8_t*>(mapped);
        bool ready = false;
        for (int k = 0; k < 400 && !ready; k++) {
          ready = *reinterpret_cast<const volatile uint32_t*>(base + g_photoBytes) == pr.seq;
          if (!ready) Sleep(5);
          { std::lock_guard<std::mutex> lock(g_pm); if (g_photoStop) break; }
        }
        if (!ready) {
          g_vk.unmapMemory(g_vk.device, g_photoMem);
          Logger::warn(str::format("VR: EyeQ photos #", pr.number, " (", pr.tag, "): the GPU copy did not come in 2 s: none saved"));
          g_photoBusy = false;
          continue;
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (!dirTried) {
          dirTried = true;
          dir = photoDir(dirShown);
          if (dir.empty())
            Logger::warn("VR: EyeQ: the photo folder (<game>\\fnvvr\\eyeq\\<session>) could not be made: no photos");
        }
        std::string names;
        uint32_t saved = 0;
        const int64_t t0 = qpcNow();
        if (!dir.empty()) {
          for (uint32_t k = 0; k < pr.count; k++)
            for (uint32_t eye = 0; eye < 2; eye++) {
              char name[160];
              std::snprintf(name, sizeof(name), "m%u_%s_%u_slot%llu_%s_%s.png", unsigned(pr.number), pr.tag.c_str(), unsigned(k),
                (unsigned long long) pr.slots[k], eye ? "R" : "L", OriginNames[pr.origins[k] % 7]);
              std::wstring wname = dir + L"\\";
              for (const char* q = name; *q; q++) wname.push_back(wchar_t(*q));
              const uint8_t* px = base + (VkDeviceSize(k) * 2 + eye) * RingW * g_ringH * 4;
              if (writePng(wname, RingW, g_ringH, px)) {
                saved++;
                names += str::format(names.empty() ? "" : " ", name);
              }
            }
        }
        g_vk.unmapMemory(g_vk.device, g_photoMem);
        g_photoBusy = false;
        g_photoSets++;
        Logger::info(str::format("VR: EyeQ photos #", pr.number, " (", pr.tag, "): ", saved, " PNG ", RingW, "x", g_ringH, " (k 0 = the newest picture shown, 1 and 2 the ones before; L / R; origin) in ",
          dirShown, "\\ : ", names, " (", r1(qpcMs(t0, qpcNow())), " ms to write, ", r1(qpcMs(pr.qpc, t0)), " ms after the copy was recorded)"));
      }
    }

    // ---- the worker ------------------------------------------------------------------------------------------------------------
    struct EyeMeas {
      bool  shiftOk = false, poseOk = false, midOk = false, flip = false, rflip = false;
      float sx = 0.0f, sy = 0.0f;       // shift against the picture before, output px
      float px = 0.0f, py = 0.0f;       // the poses' prediction
      float err = 0.0f;                 // |s - p|
      float mid = 0.0f;                 // |mid error| (set for the picture before, once this one is in)
      float sharp = 0.0f, ghost = 0.0f, pk2 = 0.0f;
      bool  poseFit = false, poseFitSet = false;
    };

    struct PicRec {   // one picture shown, analysed
      uint64_t group = 0, slot = 0;
      uint8_t  origin = 0, mode = 0;
      bool     vehicle = false;
      int64_t  displayNs = 0;
      EyeMeas  e[2];
      bool     lrOk = false;
      float    lrD = 0.0f;              // |sL - sR|
    };

    // the window's sums
    struct EyeAcc {
      uint64_t n = 0, nShift = 0, flips = 0, rflips = 0, fitN = 0, fitOk = 0;
      double   err = 0.0, mid = 0.0, sharp = 0.0, ghost = 0.0, pk2 = 0.0, mv = 0.0;
      uint64_t nMid = 0, nErr = 0;
      std::vector<float> errV, midV, ghostV;
    };
    struct OriginAcc {
      EyeAcc eye[2];
      uint64_t lrN = 0, srN = 0;
      double   lrD = 0.0, sharpRatio = 0.0, ghostDiff = 0.0;
      std::vector<float> lrV;
    };
    struct Window {
      int64_t  from = 0;
      uint64_t slots[7] = { }, modes[6] = { }, pics = 0, veh = 0, chainBreaks = 0, noCap = 0, late = 0, unshown = 0, flat = 0;
      OriginAcc o[PicOrigins];
      double   gpuUs = 0.0, gpuMost = 0.0, workerUs = 0.0;
      uint64_t gpuN = 0;
    } w_win;

    struct Pending { Cap cap; bool slotSeen = false; };
    std::vector<Pending>  w_caps;
    std::deque<SlotNote>  w_shown;

    // the eyes' pictures (the one before and this one), the last shown picture
    Pic*     w_pic[2][2] = { };   // [eye][0 before, 1 now]
    bool     w_prevOk = false;
    uint64_t w_prevGroup = 0;
    PicRec   w_last;              // the picture before (its mid error waits for this one)
    PicRec   w_last2;             // the one before that
    bool     w_lastOk = false, w_last2Ok = false;
    float    w_lastMid[2][2] = { };   // the signed mid error of the picture before (x y) per eye, for the flips
    bool     w_lastMidOk[2] = { };
    float    w_lastRes[2][2] = { };
    bool     w_lastResOk[2] = { };
    Lens     w_prevLens[2];
    float    w_prevSent[2][7] = { };
    bool     w_prevPoseOk = false;
    uint32_t w_prevW = 0, w_prevH = 0;

    // the auto mark's look
    std::deque<PicRec> w_roll;
    uint32_t w_sinceLook = 0;
    uint32_t w_autoN = 0;
    int64_t  w_autoAt = 0;
    std::atomic<uint32_t> g_autoWin { 0 }, g_userPhotos { 0 };

    void freeEntry(uint32_t e) {
      std::lock_guard<std::mutex> lock(g_m);
      g_entries[e].busy = false;
      g_entries[e].seq = 0;
    }

    void addPic(const PicRec& p);
    void rollingLook(const PicRec& p);

    void breakChain() {
      if (w_lastOk) {   // (the picture before still counted, without its mid error)
        addPic(w_last);
        rollingLook(w_last);
      }
      w_prevOk = false;
      w_lastOk = false;
      w_last2Ok = false;
      w_lastMidOk[0] = w_lastMidOk[1] = false;
      w_lastResOk[0] = w_lastResOk[1] = false;
      w_win.chainBreaks++;
    }

    void addPic(const PicRec& p) {   // into the window (the picture before: its mid error is now known)
      if (p.origin < 1 || p.origin >= PicOrigins)
        return;
      OriginAcc& o = w_win.o[p.origin];
      for (uint32_t e = 0; e < 2; e++) {
        const EyeMeas& m = p.e[e];
        EyeAcc& a = o.eye[e];
        a.n++;
        a.sharp += m.sharp;
        a.ghost += m.ghost;
        a.ghostV.push_back(m.ghost);
        if (m.shiftOk) {
          a.nShift++;
          a.pk2 += m.pk2;
          a.mv += std::hypot(m.sx, m.sy);
          if (m.poseOk) { a.nErr++; a.err += m.err; a.errV.push_back(m.err); }
          if (m.poseFitSet) { a.fitN++; if (m.poseFit) a.fitOk++; }
        }
        if (m.midOk) { a.nMid++; a.mid += m.mid; a.midV.push_back(m.mid); }
        if (m.flip) a.flips++;
        if (m.rflip) a.rflips++;
      }
      if (p.lrOk) { o.lrN++; o.lrD += p.lrD; o.lrV.push_back(p.lrD); }
      if (p.e[0].sharp > 0.5f && p.e[1].sharp > 0.5f) {
        o.srN++;
        o.sharpRatio += p.e[0].sharp / p.e[1].sharp;
        o.ghostDiff += p.e[0].ghost - p.e[1].ghost;
      }
    }

    // one eye clearly worse over a set of pictures: 1 left, 2 right, 0 none; `why` the numbers
    struct Look {
      uint64_t n[2] = { }, nMid[2] = { }, flips[2] = { }, nErr[2] = { };
      double   mid[2] = { }, err[2] = { }, sharp[2] = { }, ghost[2] = { };
      uint64_t nSharp = 0;
      double   genSharp[2] = { }, realSharp[2] = { };
      uint64_t nGen = 0, nReal = 0;
    };

    int verdict(const Look& L, double seconds, std::string& why) {
      int score[2] = { };
      std::string w;
      for (int e = 0; e < 2; e++) {
        const int o = 1 - e;
        const double fa = double(L.flips[e]), fb = double(L.flips[o]);
        if (L.nMid[e] >= 30 && L.nMid[o] >= 30 && fa >= 4.0 * seconds && fa >= 2.0 * fb + 2.0 * seconds) {
          score[e]++;
          w += str::format(" flips ", e ? "R" : "L", " ", r1(fa / seconds), "/s vs ", r1(fb / seconds), "/s;");
        }
        const double ma = L.nMid[e] ? L.mid[e] / double(L.nMid[e]) : 0.0, mb = L.nMid[o] ? L.mid[o] / double(L.nMid[o]) : 0.0;
        if (L.nMid[e] >= 30 && L.nMid[o] >= 30 && ma >= 1.5 && ma >= 1.8 * mb + 0.5) {
          score[e]++;
          w += str::format(" mid ", e ? "R" : "L", " ", r2(ma), " px vs ", r2(mb), ";");
        }
        const double ea = L.nErr[e] ? L.err[e] / double(L.nErr[e]) : 0.0, eb = L.nErr[o] ? L.err[o] / double(L.nErr[o]) : 0.0;
        if (L.nErr[e] >= 30 && L.nErr[o] >= 30 && ea >= 3.0 && ea >= 1.8 * eb + 1.0) {
          score[e]++;
          w += str::format(" err ", e ? "R" : "L", " ", r2(ea), " px vs ", r2(eb), ";");
        }
        if (L.nSharp >= 30) {
          const double sa = L.sharp[e] / double(L.nSharp), sb = L.sharp[o] / double(L.nSharp);
          if (sb > 1.0 && sa < 0.80 * sb) {
            score[e]++;
            w += str::format(" sharp ", e ? "R" : "L", " ", r2(sa), " vs ", r2(sb), " (", r2(sa / sb), ");");
          }
          const double ga = L.ghost[e] / double(L.nSharp), gb = L.ghost[o] / double(L.nSharp);
          if (ga >= gb + 0.10) {
            score[e]++;
            w += str::format(" ghost ", e ? "R" : "L", " ", r3(ga), " vs ", r3(gb), ";");
          }
        }
      }
      why = w;
      if (score[0] && !score[1]) return 1;
      if (score[1] && !score[0]) return 2;
      return 0;
    }

    void lookAdd(Look& L, const PicRec& p) {
      for (int e = 0; e < 2; e++) {
        if (p.e[e].midOk) { L.nMid[e]++; L.mid[e] += p.e[e].mid; }
        if (p.e[e].flip) L.flips[e]++;
        if (p.e[e].shiftOk && p.e[e].poseOk) { L.nErr[e]++; L.err[e] += p.e[e].err; }
      }
      if (p.e[0].sharp > 0.5f && p.e[1].sharp > 0.5f) {
        L.nSharp++;
        for (int e = 0; e < 2; e++) { L.sharp[e] += p.e[e].sharp; L.ghost[e] += p.e[e].ghost; }
      }
    }

    void rollingLook(const PicRec& p) {
      w_roll.push_back(p);
      while (w_roll.size() > RollN) w_roll.pop_front();
      if (++w_sinceLook < RollEvery || w_roll.size() < RollN)
        return;
      w_sinceLook = 0;
      Look L;
      for (const PicRec& r : w_roll) lookAdd(L, r);
      const double secs = std::max(0.2, double(w_roll.back().displayNs - w_roll.front().displayNs) * 1e-9);
      std::string why;
      const int eye = verdict(L, secs, why);
      if (!eye)
        return;
      const int64_t now = qpcNow();
      if (w_autoN >= AutoMax || (w_autoAt && double(now - w_autoAt) / qpcFreq() < AutoGapS))
        return;
      w_autoN++;
      w_autoAt = now;
      g_autoWin++;
      const char* tag = eye == 1 ? "eyeq_left" : "eyeq_right";
      Logger::info(str::format("VR: EyeQ AUTO #", w_autoN, " ", tag, ": the ", eye == 1 ? "LEFT" : "RIGHT", " eye worse over the last ", w_roll.size(), " pictures (", r2(secs),
        " s, slots ", w_roll.front().slot, "..", w_roll.back().slot, "):", why, " photos ", g_photosOn.load() ? "asked" : "off"));
      vrEyeFaultAutoMark(tag);
      wantPhoto(w_autoN, tag);
    }

    void analyse(const Cap& cap, const SlotNote& sn) {
      const int64_t t0 = qpcNow();
      std::atomic_thread_fence(std::memory_order_acquire);
      // the pictures in
      for (uint32_t e = 0; e < 2; e++) {
        Pic* now = w_pic[e][1];
        const uint8_t* p = g_map + EntryBytes * cap.entry;
        toLuma(p + LayerBytes * e, now->c, T * T);
        toLuma(p + LayerBytes * (2 + e), now->n, T * T);
        prepare(*now);
      }
      // GPU time
      if (g_queries) {
        uint64_t ts[4] = { };
        if (g_vk.queryResults(g_vk.device, g_queries, cap.entry * 2, 2, sizeof(ts), ts, 2 * sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_SUCCESS
         && ts[1] && ts[3]) {
          const uint64_t d = ((ts[2] & g_vk.tsMask) - (ts[0] & g_vk.tsMask)) & g_vk.tsMask;
          const double us = double(d) * g_vk.tsNs * 1e-3;
          if (us < 100000.0) {
            w_win.gpuUs += us;
            w_win.gpuMost = std::max(w_win.gpuMost, us);
            w_win.gpuN++;
          }
        }
      }
      freeEntry(cap.entry);

      const VrFdSlot& s = sn.slot;
      PicRec r;
      r.group = cap.group;
      r.slot = s.slot;
      r.origin = uint8_t(s.origin);
      r.mode = uint8_t(s.mode);
      r.vehicle = s.cam.valid && s.cam.hasVehicle;
      r.displayNs = s.displayNs;
      w_win.pics++;
      w_win.modes[uint32_t(s.mode) % 6]++;
      if (r.vehicle) w_win.veh++;

      // the pose the compositor gets: the slot's submitted one (else the picture's own)
      float sent[2][7];
      bool sentOk = std::fabs(s.sent[0][3]) + std::fabs(s.sent[0][0]) + std::fabs(s.sent[0][1]) + std::fabs(s.sent[0][2]) > 0.5f;
      std::memcpy(sent, sentOk ? s.sent : cap.pose, sizeof(sent));
      if (!sentOk)
        sentOk = std::fabs(cap.pose[0][3]) + std::fabs(cap.pose[0][0]) + std::fabs(cap.pose[0][1]) + std::fabs(cap.pose[0][2]) > 0.5f;

      const bool chain = w_prevOk && cap.width == w_prevW && cap.height == w_prevH;
      bool flat = false;
      for (uint32_t e = 0; e < 2; e++) {
        EyeMeas& m = r.e[e];
        Pic& now = *w_pic[e][1];
        m.sharp = now.sharp;
        if (now.cTex < 0.5f) flat = true;
        float ux = 0.0f, uy = 0.0f;
        if (chain) {
          Pic& before = *w_pic[e][0];
          Shift sh;
          shiftBetween(before, now, sh);
          if (sh.ok) {
            const float kx = float(cap.width) * 0.5f / float(T), ky = float(cap.height) * 0.5f / float(T);
            m.shiftOk = true;
            m.sx = sh.x * kx;
            m.sy = sh.y * ky;
            m.pk2 = sh.pk2;
            const float mag = std::hypot(sh.x, sh.y);
            if (mag > 0.5f) { ux = sh.x / mag; uy = sh.y / mag; }
            if (sentOk && w_prevPoseOk && cap.lensOk) {
              float dx = 0.0f, dy = 0.0f;
              if (predictShift(w_prevSent[e], w_prevLens[e], sent[e], cap.lens[e], float(cap.width), float(cap.height), dx, dy)) {
                m.poseOk = true;
                m.px = dx;
                m.py = dy;
                m.err = std::hypot(m.sx - dx, m.sy - dy);
                if (std::hypot(dx, dy) > 2.0f) {
                  m.poseFitSet = true;
                  m.poseFit = m.err < std::hypot(m.sx + dx, m.sy + dy);
                }
                // back and forth against the poses: the residual's sign against the picture before's
                const float rx = m.sx - dx, ry = m.sy - dy;
                if (w_lastResOk[e] && std::hypot(rx, ry) > FlipDeadPx && std::hypot(w_lastRes[e][0], w_lastRes[e][1]) > FlipDeadPx
                 && rx * w_lastRes[e][0] + ry * w_lastRes[e][1] < 0.0f)
                  m.rflip = true;
                w_lastRes[e][0] = rx; w_lastRes[e][1] = ry; w_lastResOk[e] = true;
              } else {
                w_lastResOk[e] = false;
              }
            } else {
              w_lastResOk[e] = false;
            }
          } else {
            w_lastResOk[e] = false;
          }
        }
        m.ghost = ghost(now, ux, uy);
      }
      if (flat) w_win.flat++;
      if (r.e[0].shiftOk && r.e[1].shiftOk) {
        r.lrOk = true;
        r.lrD = std::hypot(r.e[0].sx - r.e[1].sx, r.e[0].sy - r.e[1].sy);
      }

      // the picture before: where it landed against the line between its neighbours (by their display times)
      if (w_lastOk && w_last2Ok) {
        const double span = double(r.displayNs - w_last2.displayNs);
        const double a = span > 0.0 ? double(w_last.displayNs - w_last2.displayNs) / span : 0.5;
        for (uint32_t e = 0; e < 2; e++) {
          EyeMeas& lm = w_last.e[e];
          if (!lm.shiftOk || !r.e[e].shiftOk || a <= 0.0 || a >= 1.0) { w_lastMidOk[e] = false; continue; }
          const float mx = float(lm.sx - (lm.sx + r.e[e].sx) * a), my = float(lm.sy - (lm.sy + r.e[e].sy) * a);
          lm.midOk = true;
          lm.mid = std::hypot(mx, my);
          if (w_lastMidOk[e] && lm.mid > FlipDeadPx && std::hypot(w_lastMid[e][0], w_lastMid[e][1]) > FlipDeadPx && mx * w_lastMid[e][0] + my * w_lastMid[e][1] < 0.0f)
            lm.flip = true;
          w_lastMid[e][0] = mx; w_lastMid[e][1] = my; w_lastMidOk[e] = true;
        }
      }
      if (w_lastOk) {
        addPic(w_last);
        rollingLook(w_last);
      }

      // this one becomes the picture before
      w_last2 = w_last;
      w_last2Ok = w_lastOk;
      w_last = r;
      w_lastOk = true;
      for (uint32_t e = 0; e < 2; e++) std::swap(w_pic[e][0], w_pic[e][1]);
      w_prevOk = true;
      w_prevGroup = cap.group;
      w_prevW = cap.width;
      w_prevH = cap.height;
      w_prevPoseOk = sentOk && cap.lensOk;
      if (cap.lensOk) { w_prevLens[0] = cap.lens[0]; w_prevLens[1] = cap.lens[1]; }
      std::memcpy(w_prevSent, sent, sizeof(w_prevSent));
      w_win.workerUs += double(qpcNow() - t0) * 1e6 / qpcFreq();
    }

    void process() {
      std::vector<Cap> caps;
      std::vector<SlotNote> slots;
      {
        std::lock_guard<std::mutex> lock(g_m);
        caps.swap(q_caps);
        slots.swap(q_slots);
      }
      for (const Cap& c : caps) w_caps.push_back({ c, false });
      for (const SlotNote& s : slots) w_shown.push_back(s);

      const int64_t now = qpcNow();
      while (!w_shown.empty()) {
        const SlotNote& sn = w_shown.front();
        if (!sn.group) {   // a slot without a new picture (rep / held / none), or one not read
          w_win.slots[uint32_t(sn.slot.origin) % 7]++;
          if (sn.unread) {
            w_win.noCap++;
            breakChain();
          }
          w_shown.pop_front();
          continue;
        }
        auto it = std::find_if(w_caps.begin(), w_caps.end(), [&] (const Pending& p) { return p.cap.group == sn.group; });
        if (it == w_caps.end()) {   // (its read failed: not recorded)
          w_win.slots[uint32_t(sn.slot.origin) % 7]++;
          w_win.noCap++;
          breakChain();
          w_shown.pop_front();
          continue;
        }
        const uint32_t marker = reinterpret_cast<volatile uint32_t*>(g_map + MarkerBase)[it->cap.entry];
        if (marker != it->cap.seq) {
          if (qpcMs(it->cap.qpc, now) > 1000.0) {   // (never came: dropped)
            freeEntry(it->cap.entry);
            w_caps.erase(it);
            w_win.slots[uint32_t(sn.slot.origin) % 7]++;
            w_win.late++;
            breakChain();
            w_shown.pop_front();
            continue;
          }
          break;   // (in order: wait for it)
        }
        w_win.slots[uint32_t(sn.slot.origin) % 7]++;
        const Cap cap = it->cap;
        w_caps.erase(it);
        // the pictures read before it and not shown (a real frame copied in a slot that showed the pair generated from it): never will be
        for (size_t i = 0; i < w_caps.size(); ) {
          if (w_caps[i].cap.group < cap.group) {
            freeEntry(w_caps[i].cap.entry);
            w_caps.erase(w_caps.begin() + i);
            w_win.unshown++;
          } else {
            i++;
          }
        }
        const SlotNote note = sn;
        w_shown.pop_front();
        analyse(cap, note);
      }

      // pictures read but never shown as new in a slot (1 s): freed
      for (size_t i = 0; i < w_caps.size(); ) {
        if (qpcMs(w_caps[i].cap.qpc, now) > 1000.0) {
          freeEntry(w_caps[i].cap.entry);
          w_caps.erase(w_caps.begin() + i);
          w_win.unshown++;
        } else {
          i++;
        }
      }
    }

    void meanP95(std::vector<float>& v, double sum, uint64_t n, std::string& out) {
      if (!n || v.empty()) { out = "-"; return; }
      const size_t k = std::min(v.size() - 1, size_t(std::floor(0.95 * double(v.size() - 1) + 0.5)));
      std::nth_element(v.begin(), v.begin() + k, v.end());
      out = str::format(r2(sum / double(n)), "/", r2(v[k]));
    }

    void windowLine(int64_t now) {
      Window& w = w_win;
      uint64_t missed, noBlit, photoMissed;
      double cpuUs;
      uint64_t cpuN;
      {
        std::lock_guard<std::mutex> lock(g_m);
        missed = q_missed; noBlit = q_noBlit; photoMissed = q_photoMissed;
        cpuUs = q_cpuUs; cpuN = q_cpuN;
        q_missed = q_noBlit = q_photoMissed = 0;
        q_cpuUs = 0.0; q_cpuN = 0;
      }
      const double secs = std::max(0.001, qpcMs(w.from, now) * 1e-3);
      uint64_t slotsAll = 0;
      for (uint32_t k = 0; k < 7; k++) slotsAll += w.slots[k];
      if (slotsAll || w.pics || missed || noBlit) {
        std::string s = str::format("VR: Stats eyeq: win=", r2(secs), " on=1 pics=", w.pics, " slots=", slotsAll);
        for (uint32_t k = 0; k < 7; k++)
          if (w.slots[k]) s += str::format(" o_", OriginNames[k], "=", w.slots[k]);
        for (uint32_t k = 0; k < 6; k++)
          if (w.modes[k]) s += str::format(" m_", ModeNames[k], "=", w.modes[k]);
        s += str::format(" veh=", w.veh, " chain_breaks=", w.chainBreaks, " no_cap=", w.noCap, " late=", w.late, " unshown=", w.unshown, " missed=", missed,
          " no_blit=", noBlit, " flat=", w.flat);
        uint64_t fitN = 0, fitOk = 0;
        Look L;
        for (uint32_t o = 1; o < PicOrigins; o++) {
          OriginAcc& oa = w.o[o];
          if (!oa.eye[0].n && !oa.eye[1].n) continue;
          for (uint32_t e = 0; e < 2; e++) {
            EyeAcc& a = oa.eye[e];
            const std::string k = str::format(" ", OriginNames[o], "_", e ? "R" : "L", "_");
            std::string err, mid, gh;
            meanP95(a.errV, a.err, a.nErr, err);
            meanP95(a.midV, a.mid, a.nMid, mid);
            meanP95(a.ghostV, a.ghost, a.n, gh);
            s += str::format(k, "n=", a.n, k, "err=", err, k, "mid=", mid, k, "flip=", r2(double(a.flips) / secs), k, "rflip=", r2(double(a.rflips) / secs),
              k, "sharp=", a.n ? r2(a.sharp / double(a.n)) : std::string("-"), k, "ghost=", gh, k, "pk2=", a.nShift ? r3(a.pk2 / double(a.nShift)) : std::string("-"),
              k, "mv=", a.nShift ? r1(a.mv / double(a.nShift)) : std::string("-"));
            fitN += a.fitN; fitOk += a.fitOk;
            L.nMid[e] += a.nMid; L.mid[e] += a.mid; L.flips[e] += a.flips; L.nErr[e] += a.nErr; L.err[e] += a.err;
            if (o == 1) { L.realSharp[e] += a.sharp; } else { L.genSharp[e] += a.sharp; }
          }
          std::string lr;
          meanP95(oa.lrV, oa.lrD, oa.lrN, lr);
          s += str::format(" ", OriginNames[o], "_lr_d=", lr, " ", OriginNames[o], "_lr_sharp=", oa.srN ? r3(oa.sharpRatio / double(oa.srN)) : std::string("-"),
            " ", OriginNames[o], "_lr_ghost=", oa.srN ? r3(oa.ghostDiff / double(oa.srN)) : std::string("-"));
          L.nSharp += oa.srN;
          if (o == 1) L.nReal += oa.eye[0].n; else L.nGen += oa.eye[0].n;
          // the sharpness sums for the verdict: the pictures with both eyes measured (= every picture: sharp is always set)
          for (uint32_t e = 0; e < 2; e++) { L.sharp[e] += oa.eye[e].sharp; L.ghost[e] += oa.eye[e].ghost; }
        }
        // each eye's generated against its real pictures
        for (uint32_t e = 0; e < 2; e++) {
          const double rs = L.nReal ? L.realSharp[e] / double(L.nReal) : 0.0, gs = L.nGen ? L.genSharp[e] / double(L.nGen) : 0.0;
          s += str::format(" ", e ? "R" : "L", "_gen_real_sharp=", rs > 0.01 && L.nGen ? r3(gs / rs) : std::string("-"));
          uint64_t gm = 0, rm = 0; double gmv = 0.0, rmv = 0.0;
          for (uint32_t o = 1; o < PicOrigins; o++) {
            if (o == 1) { rm += w.o[o].eye[e].nMid; rmv += w.o[o].eye[e].mid; } else { gm += w.o[o].eye[e].nMid; gmv += w.o[o].eye[e].mid; }
          }
          s += str::format(" ", e ? "R" : "L", "_gen_real_mid=", gm && rm ? r2(gmv / double(gm)) + "/" + r2(rmv / double(rm)) : std::string("-"));
        }
        // (the verdict's sharpness / ghost means need equal counts: L.nSharp counts pictures with both eyes > 0.5; the sums above take all)
        uint64_t allN = 0;
        for (uint32_t o = 1; o < PicOrigins; o++) allN += w.o[o].eye[0].n;
        L.nSharp = allN;
        std::string why;
        const int eye = verdict(L, secs, why);
        s += str::format(" posefit=", fitN ? r2(double(fitOk) / double(fitN)) : std::string("-"), " worse=", eye == 1 ? "left" : eye == 2 ? "right" : "none");
        if (eye) {
          std::string compact = why;
          for (char& c : compact) if (c == ' ') c = '_';
          s += " why=" + compact;
        }
        s += str::format(" automarks=", g_autoWin.exchange(0), " photos=", g_photoSets.exchange(0), " photo_dropped=", photoMissed);
        const double gpuAvg = w.gpuN ? w.gpuUs / double(w.gpuN) : 0.0;
        s += str::format(" cost_gpu_us=", w.gpuN ? r1(gpuAvg) : std::string("-"), " cost_gpu_us_max=", w.gpuN ? r1(w.gpuMost) : std::string("-"),
          " cost_gpu_ms_slot=", slotsAll && w.gpuN ? r3(w.gpuUs / double(slotsAll) * 1e-3) : std::string("-"),
          " cost_rec_us=", cpuN ? r1(cpuUs / double(cpuN)) : std::string("-"), " cost_worker_us=", w.pics ? r1(w.workerUs / double(w.pics)) : std::string("-"),
          " cost_worker_pct=", r2(w.workerUs / (secs * 1e6) * 100.0));
        Logger::info(s);
      }
      w = Window();
      w.from = now;
    }

    void workerLoop() {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
      w_win = Window();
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
  void vrEyeQualityConfigure(const Config& config) {
    g_on = config.getOption<bool>("d3d9.vrEyeQuality", true);
    g_photosOn = config.getOption<bool>("d3d9.vrEyeQualityPhotos", true);
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::snprintf(w_stamp, sizeof(w_stamp), "%04d%02d%02d-%02d%02d%02d", int(st.wYear), int(st.wMonth), int(st.wDay), int(st.wHour), int(st.wMinute), int(st.wSecond));
    Logger::info(g_on.load()
      ? str::format("VR: EyeQ (eyeq0812, d3d9.vrEyeQuality ON; read only, nothing shown changes): every new picture shown (real and generated) read per eye: its central half at ",
          T, "x", T, " (the shift against the same eye's picture before, sub-pixel, output px; its residual against the submitted poses; the 'mid' error against the line between its neighbours; the back-and-forth flips > ",
          FlipDeadPx, " px; |shiftL - shiftR|) and its centre at its own pixels ", T, "x", T, " (sharpness = mean |Laplacian|; doubled edges at 3-16 px); 'VR: Stats eyeq' every ", WindowS,
          " s by origin real/gen1/gen2/genf; AUTO MARK eyeq_left / eyeq_right over the last ", RollN, " pictures (1 per ", AutoGapS, " s, ", AutoMax, " a session); photos ",
          g_photosOn.load() ? str::format("ON (d3d9.vrEyeQualityPhotos): both eyes of the newest ", PhotoPics, " pictures, ", RingW, " px wide, on each user MARK (", UserPhotosMax,
            " a session) and eyeq AUTO MARK, in <game>\\fnvvr\\eyeq\\", w_stamp) : std::string("off (d3d9.vrEyeQualityPhotos)"))
      : std::string("VR: EyeQ off (d3d9.vrEyeQuality False)"));
  }

  bool vrEyeQualityOn() {
    return g_on.load(std::memory_order_relaxed);
  }

  void vrEyeQualityInit(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device, uint32_t queueFamily) {
    if (!g_on.load() || g_ready.load() || !gipa)
      return;

    const bool again = g_vk.device == device && g_buf != VK_NULL_HANDLE;
    if (!again) {
      auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
      auto memProps = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
      auto devProps = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
      auto famProps = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
      g_vk.formatProps = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(gipa(instance, "vkGetPhysicalDeviceFormatProperties"));
      if (!gdpa || !memProps || !g_vk.formatProps) {
        Logger::warn("VR: EyeQ: Vulkan functions missing: off");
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
        & ld(g_vk.bindBuffer, "vkBindBufferMemory") & ld(g_vk.mapMemory, "vkMapMemory") & ld(g_vk.unmapMemory, "vkUnmapMemory")
        & ld(g_vk.createPool, "vkCreateCommandPool") & ld(g_vk.allocCmds, "vkAllocateCommandBuffers")
        & ld(g_vk.resetCmd, "vkResetCommandBuffer") & ld(g_vk.beginCmd, "vkBeginCommandBuffer") & ld(g_vk.endCmd, "vkEndCommandBuffer")
        & ld(g_vk.barrier, "vkCmdPipelineBarrier") & ld(g_vk.blit, "vkCmdBlitImage") & ld(g_vk.copyToBuffer, "vkCmdCopyImageToBuffer")
        & ld(g_vk.fillBuffer, "vkCmdFillBuffer") & ld(g_vk.createFence, "vkCreateFence")
        & ld(g_vk.fenceStatus, "vkGetFenceStatus") & ld(g_vk.resetFences, "vkResetFences") & ld(g_vk.waitFences, "vkWaitForFences")
        & ld(g_vk.submit, "vkQueueSubmit");
      if (!ok) {
        Logger::warn("VR: EyeQ: Vulkan device functions missing: off");
        g_vk.device = VK_NULL_HANDLE;
        return;
      }

      VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
      bi.size  = MarkerBase + EntryCount * 4;
      bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      if (g_vk.createBuffer(device, &bi, nullptr, &g_buf) != VK_SUCCESS) {
        g_buf = VK_NULL_HANDLE;
        g_vk.device = VK_NULL_HANDLE;
        Logger::warn("VR: EyeQ: the read-back buffer could not be made: off");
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
        Logger::warn("VR: EyeQ: the read-back memory could not be had (32-bit address space?): off");
        return;
      }
      g_map = static_cast<uint8_t*>(mapped);
      std::memset(g_map, 0, size_t(bi.size));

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
        Logger::warn("VR: EyeQ: no command buffers of our own: the generated pictures are not read");
      }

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

      for (uint32_t e = 0; e < 2; e++)
        for (uint32_t k = 0; k < 2; k++)
          if (!w_pic[e][k]) w_pic[e][k] = new Pic();
    }

    {
      std::lock_guard<std::mutex> lock(g_m);
      for (auto& e : g_entries) e = Entry();
      q_caps.clear(); q_slots.clear();
    }
    {
      std::lock_guard<std::mutex> lock(g_rec);
      g_ringAt = 0;
      g_slotPic = 0;
    }
    w_caps.clear();
    w_shown.clear();
    w_roll.clear();
    w_prevOk = w_lastOk = w_last2Ok = false;
    g_photoWant = false;
    g_photoBusy = false;
    g_stop = false;
    g_photoStop = false;
    g_worker = std::thread(workerLoop);
    if (g_photosOn.load())
      g_photoThread = std::thread(photoLoop);
    g_ready = true;
    Logger::info(str::format("VR: EyeQ: ready", again ? " (again: the first session's buffers kept)" : "", ": read-back ", (MarkerBase + EntryCount * 4) / 1024, " KB ",
      g_cachedMem ? "host-cached" : "host-visible (uncached: slower reads)", " (", EntryCount, " pictures in flight), images made at the first picture, GPU timestamps ",
      g_queries ? "on" : "off", ", command buffers for the generated pictures ", g_pool ? "on" : "OFF", ", ~3.2 MB of RAM for the worker's pictures"));
  }

  void vrEyeQualityShutdown() {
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
    if (g_photoThread.joinable()) {
      {
        std::lock_guard<std::mutex> lock(g_pm);
        g_photoStop = true;
        g_photoQueue.clear();
      }
      g_pcv.notify_all();
      g_photoThread.join();
    }
    for (uint32_t i = 0; i < CmdCount; i++)
      if (g_fences[i] && g_fenceUsed[i])
        g_vk.waitFences(g_vk.device, 1, &g_fences[i], VK_TRUE, 1'000'000'000ull);
    // (the images and buffers are KEPT: a new session on the same device uses them again)
    for (const Pending& p : w_caps) freeEntry(p.cap.entry);
    w_caps.clear();
    w_shown.clear();
    Logger::info(str::format("VR: EyeQ: stopped (", w_autoN, " eyeq AUTO MARKs, ", g_userPhotos.load(), " user MARK photo sets asked this session)"));
  }

  void vrEyeQualitySubmitLens(const float fov[2][4], const float pose[2][7]) {
    if (!g_ready.load(std::memory_order_relaxed))
      return;
    std::lock_guard<std::mutex> lock(g_rec);
    std::memcpy(g_submitFov, fov, sizeof(g_submitFov));
    std::memcpy(g_submitPose, pose, sizeof(g_submitPose));
    g_submitLensOk = std::isfinite(fov[0][0]) && fov[0][1] > fov[0][0] && fov[1][1] > fov[1][0] && fov[0][2] > fov[0][3] && fov[1][2] > fov[1][3];
  }

  void vrEyeQualitySubmitReal(VkCommandBuffer cmd, VkImage left, VkImage right, uint32_t width, uint32_t height, VkFormat format) {
    if (!g_ready.load(std::memory_order_relaxed))
      return;
    std::lock_guard<std::mutex> lock(g_rec);
    const bool lensOk = g_submitLensOk;
    g_submitLensOk = false;
    Cap cap;
    cap.group = ++g_group;
    cap.gen = false;
    const VkImage src[2] = { left, right };
    if (!capturePair(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, format, width, height, cap)) {
      g_slotPic = 0;
      return;
    }
    if (lensOk) {
      cap.lensOk = true;
      for (uint32_t e = 0; e < 2; e++) {
        cap.lens[e].l = std::tan(g_submitFov[e][0]);
        cap.lens[e].r = std::tan(g_submitFov[e][1]);
        cap.lens[e].t = std::tan(g_submitFov[e][2]);
        cap.lens[e].b = std::tan(g_submitFov[e][3]);
        std::memcpy(cap.pose[e], g_submitPose[e], sizeof(cap.pose[e]));
      }
    }
    g_slotPic = cap.group;
    pushCap(cap);
  }

  void vrEyeQualityGenPair(VkQueue queue, const VrFgRequest& request, bool readable) {
    if (!g_ready.load(std::memory_order_relaxed))
      return;
    std::lock_guard<std::mutex> lock(g_rec);
    g_slotPic = 0;
    const uint32_t k = g_nextCmd;
    const bool cmdFree = g_pool && g_fences[k] && (!g_fenceUsed[k] || g_vk.fenceStatus(g_vk.device, g_fences[k]) == VK_SUCCESS);
    if (!queue || !readable || !cmdFree || !request.targets[0] || !request.targets[1]) {
      std::lock_guard<std::mutex> l2(g_m);
      (cmdFree ? q_noBlit : q_missed)++;
      return;
    }
    if (g_fenceUsed[k]) {
      g_vk.resetFences(g_vk.device, 1, &g_fences[k]);
      g_fenceUsed[k] = false;
    }
    VkCommandBuffer cmd = g_cmds[k];
    g_vk.resetCmd(cmd, 0);
    VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    g_vk.beginCmd(cmd, &begin);

    Cap cap;
    cap.group = ++g_group;
    cap.gen = true;
    // (the pictures still acquired, not released: the runtime does not read them yet; left as the generator left them)
    const bool got = capturePair(cmd, request.targets, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, request.targetFormat, request.targetWidth, request.targetHeight, cap);
    g_vk.endCmd(cmd);
    if (!got)
      return;   // (nothing recorded but our own: not submitted; its entry was not taken)

    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    if (g_vk.submit(queue, 1, &si, g_fences[k]) != VK_SUCCESS) {
      std::lock_guard<std::mutex> l2(g_m);
      q_missed++;
      return;   // (its entry times out in the worker; the ring slot it wrote is not trusted: it may hold an older picture)
    }
    g_fenceUsed[k] = true;
    g_nextCmd = (k + 1) % CmdCount;
    cap.lensOk = true;
    for (uint32_t e = 0; e < 2; e++) {
      const VrFgView& v = request.newViews[e];
      cap.lens[e].l = std::tan(v.fov[0]);
      cap.lens[e].r = std::tan(v.fov[1]);
      cap.lens[e].t = std::tan(v.fov[2]);
      cap.lens[e].b = std::tan(v.fov[3]);
      for (uint32_t c = 0; c < 4; c++) cap.pose[e][c] = v.orientation[c];
      for (uint32_t c = 0; c < 3; c++) cap.pose[e][4 + c] = v.position[c];
    }
    g_slotPic = cap.group;
    pushCap(cap);
  }

  void vrEyeQualitySlot(const VrFdSlot& slot) {
    if (!g_ready.load(std::memory_order_relaxed))
      return;
    SlotNote sn;
    sn.slot = slot;
    {
      std::lock_guard<std::mutex> lock(g_rec);
      const bool fresh = slot.origin == VrFdOrigin::Real || slot.origin == VrFdOrigin::Gen1 || slot.origin == VrFdOrigin::Gen2 || slot.origin == VrFdOrigin::GenForward;
      sn.group = fresh ? g_slotPic : 0;
      sn.unread = fresh && !g_slotPic;
      if (sn.group)
        for (RingPic& rp : g_ring)
          if (rp.group == sn.group && !rp.shown) { rp.shown = true; rp.slot = slot.slot; rp.origin = uint8_t(slot.origin); }
      g_slotPic = 0;
    }
    std::lock_guard<std::mutex> lock(g_m);
    q_slots.push_back(sn);
  }

  void vrEyeQualityUserMark(uint32_t number) {
    if (!g_ready.load() || !g_photosOn.load())
      return;
    if (g_userPhotos.load() >= UserPhotosMax) {
      Logger::info(str::format("VR: EyeQ photos for MARK #", number, ": not taken (", UserPhotosMax, " user MARK photo sets this session already)"));
      return;
    }
    g_userPhotos++;
    wantPhoto(number, "user");
  }

}
