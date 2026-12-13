#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"
#include "../../util/com/com_pointer.h"
#include "../d3d9_interfaces.h"
#include "../d3d9_device.h"

#include "vr_game_space.h"
#include "vr_yaw_warp.h"

// glslang's SPIR-V of vr_yawwarp_class.comp / vr_yawwarp_warp.comp (src/d3d9/meson.build, d3d9_shaders)
#include <vr_yawwarp_class.h>
#include <vr_yawwarp_warp.h>

// 10/12 (yawwarp1012, d3d9.vrRepeatYawWarp): see vr_yaw_warp.h.

namespace dxvk {

  namespace {

    constexpr uint32_t SlotMax = 8;    // ring slots (the backend's RingSize is 6)
    constexpr uint32_t CmdMax  = 8;    // the backend's command buffers per side (CmdCount)
    constexpr uint32_t Counters = 8;   // per eye: near, panel, hole, edge, warped
    constexpr float    Pi = 3.14159265f;

    // ---- config ----
    std::atomic<bool>  g_on        { false };
    std::atomic<bool>  g_host      { false };   // 10/12 (yawwarp4-1012): d3d9.vrRepeatYawWarpHost
    std::atomic<bool>  g_off       { false };   // turned off for the session by itself
    std::atomic<bool>  g_pathOk    { false };   // the backend's path is plain (no SSW, no frame gen)
    std::atomic<bool>  g_smooth    { false };
    std::atomic<bool>  g_noteNow   { false };   // this game frame has a turn to follow (no D3D9 copies otherwise)
    float              g_nearM      = 3.0f;
    float              g_nearThirdM = 10.0f;
    float              g_nearFootM  = 1.5f;
    float              g_mostDeg    = 10.0f;
    float              g_minDeg     = 0.05f;
    bool               g_flip       = false;

    std::mutex         g_offMutex;
    std::string        g_offWhy;

    void turnOff(const std::string& why) {
      std::lock_guard<std::mutex> lock(g_offMutex);

      if (g_off.exchange(true))
        return;

      g_offWhy = why;
      Logger::warn(str::format("VR: Repeat yaw warp: turned OFF for this session by itself: ", why, " (the repeated slots as before; d3d9.vrRepeatYawWarp)"));
    }

    bool active() {
      return g_on.load(std::memory_order_relaxed) && !g_off.load(std::memory_order_relaxed) && g_pathOk.load(std::memory_order_relaxed);
    }

    float wrapPi(float a) {
      while (a > Pi) a -= 2.0f * Pi;
      while (a < -Pi) a += 2.0f * Pi;
      return a;
    }

    // ---- the yaw note (game thread) ----
    std::mutex g_noteMutex;
    VrYawNote  g_note;
    bool       g_noteFresh = false;
    float      g_stickPending = 0.0f;

    // ---- stats (fill thread mostly; the classify's under the same lock) ----
    struct Stats {
      uint64_t repeat = 0, warped = 0, noTurn = 0, noDepth = 0, other = 0, notPlain = 0;
      double   degSum = 0.0, degMost = 0.0, shiftSum = 0.0;
      double   cpuSum = 0.0, cpuMost = 0.0;
      uint64_t cpuN = 0;
      double   gpuSum = 0.0, gpuMost = 0.0;
      uint64_t gpuN = 0;
      uint64_t px = 0, nearPx = 0, panelPx = 0, holePx = 0, edgePx = 0, warpPx = 0;
      uint64_t classified = 0, unclassified = 0, noPanelCopy = 0;
      uint64_t source[4] = { };
      // 10/12 (yawwarp2-1012): the depth's own diagnosis per eye (the classify's GPU counters, read a use later)
      struct DepthDiag {
        uint64_t frames = 0, before = 0, after = 0, nearPx = 0, px = 0;
        float    minA = 2.0f, maxA = -1.0f, minB = 2.0f, maxB = -1.0f;
        float    centreA = -1.0f, centreB = -1.0f;
        float    nearU = 0.0f, farU = 0.0f, dThresh = 0.0f;
      } depth[2];
      uint64_t sceneBefore[2] = { }, sceneAfter[2] = { };   // copies made on the D3D9 side
      uint64_t path[4] = { };        // 10/12 (yawwarp3-1012): eyes handed on by path: FSR 1, host (FSR 4), FSR 3.1, FSR 1 columns
      uint64_t lensRefused = 0;      // eyes whose lenses were unknown or did not overlap
    };

    std::mutex            g_statsMutex;
    Stats                 g_stats;

    // 10/12 (yawwarp4-1012): the timing diagnosis (fill thread; measure only). Per slot the heading each way would show: 0 none (the
    // last frame as it is), 1 current (the newest frame's heading carried to this slot, as the warp does), 2 shown timeline (the shown
    // frame's heading carried by the time since it was FIRST SHOWN, not since the slot it was drawn for), 3 what was really shown;
    // its step against the vehicle's own turn over the slot ('err'), and steps against the turn ('back': the world going back)
    struct TimingRule { double errSum = 0.0, errFreshSum = 0.0, errRepSum = 0.0; uint64_t n = 0, nFresh = 0, nRep = 0, back = 0; };
    struct Timing {
      uint64_t slots = 0, turning = 0, fresh = 0, freshLate = 0, repeat = 0, warped = 0, hostSlots = 0;
      double   freshLagSum = 0.0, freshLagMost = 0.0, repMeantSum = 0.0, repShownSum = 0.0, newestAheadSum = 0.0;
      uint64_t newestN = 0;
      TimingRule rule[4];
    };
    std::mutex g_timingMutex;
    Timing     g_timing;
    struct TimingPrev { bool valid = false; int64_t t = 0; double D[4] = { }; uint8_t source = 0; };
    TimingPrev g_timingPrev;
    int64_t    g_lineWindowAt = 0;
    uint32_t   g_lineBudget = 0;
    int64_t    g_lineT0 = 0;
    LARGE_INTEGER         g_statsSince = { };
    std::set<std::string> g_toldWhy;

    // ---- D3D9 side (render thread) ----
    // 10/12 (yawwarp2-1012): the world's depth kept around the first-person pass (0 before it, 1 after it), not the one bound at the
    // eye's copy (log 0057: near_pct 0 in all 60 windows; at the copy the game has another depth bound - 'multisample 0' against the
    // scene's 2 - as FSR 3.1 found on 19/11: all far)
    struct DepthCopy {
      Com<IDirect3DTexture9>     tex;
      Com<IDirect3DSurface9>     surf;
      Com<ID3D9VkInteropTexture> iop;
      UINT                       w = 0, h = 0;
      D3DFORMAT                  fmt = D3DFMT_UNKNOWN;
      bool                       done = false;   // made for the eye being drawn
      bool                       ready = false;  // handed on at the eye's copy
    };

    struct D3dEye {
      DepthCopy                  dc[2];
      IDirect3DSurface9*         sceneDepthSeen = nullptr;   // compared only (the surface bound at the first-person pass)
      D3DSURFACE_DESC            sceneDesc = { };
      bool                       depthReady = false;
      float                      nearU = 0.0f, farU = 0.0f;       // the world camera's at the first-person pass
      float                      readyNearU = 0.0f, readyFarU = 0.0f;
      // 10/12 (yawwarp3-1012): the picture's pixels to the depth's (u' = u * s + o, v' = v * s + o; 1 0 1 0 = the same lens) and the path
      float                      readyMap[4] = { 1.0f, 0.0f, 1.0f, 0.0f };
      uint32_t                   readyPath = 0;

      Com<IDirect3DTexture9>     worldTex;
      Com<IDirect3DSurface9>     worldSurf;
      Com<ID3D9VkInteropTexture> worldIop;
      UINT                       worldW = 0, worldH = 0;
      D3DFORMAT                  worldFmt = D3DFMT_UNKNOWN;
      bool                       worldReady = false;
      bool                       eyeSampled = false;   // the eye's own image readable by shaders (its usage)
    };

    std::mutex g_d3dMutex;
    D3dEye     g_eye[2];
    IDirect3DDevice9* g_dev = nullptr;   // the game's device (seen at the eyes' copies; the first-person hook has none at hand)

    // ---- Vulkan side ----
    struct Fn {
      PFN_vkCreateImage                  createImage = nullptr;
      PFN_vkDestroyImage                 destroyImage = nullptr;
      PFN_vkGetImageMemoryRequirements   getImageMemoryRequirements = nullptr;
      PFN_vkAllocateMemory               allocateMemory = nullptr;
      PFN_vkFreeMemory                   freeMemory = nullptr;
      PFN_vkBindImageMemory              bindImageMemory = nullptr;
      PFN_vkCreateImageView              createImageView = nullptr;
      PFN_vkDestroyImageView             destroyImageView = nullptr;
      PFN_vkCreateSampler                createSampler = nullptr;
      PFN_vkCreateShaderModule           createShaderModule = nullptr;
      PFN_vkDestroyShaderModule          destroyShaderModule = nullptr;
      PFN_vkCreateDescriptorSetLayout    createDescriptorSetLayout = nullptr;
      PFN_vkCreatePipelineLayout         createPipelineLayout = nullptr;
      PFN_vkCreateComputePipelines       createComputePipelines = nullptr;
      PFN_vkCreateDescriptorPool         createDescriptorPool = nullptr;
      PFN_vkAllocateDescriptorSets       allocateDescriptorSets = nullptr;
      PFN_vkUpdateDescriptorSets         updateDescriptorSets = nullptr;
      PFN_vkCmdBindPipeline              cmdBindPipeline = nullptr;
      PFN_vkCmdBindDescriptorSets        cmdBindDescriptorSets = nullptr;
      PFN_vkCmdPushConstants             cmdPushConstants = nullptr;
      PFN_vkCmdDispatch                  cmdDispatch = nullptr;
      PFN_vkCmdPipelineBarrier           cmdPipelineBarrier = nullptr;
      PFN_vkCmdCopyImage                 cmdCopyImage = nullptr;
      PFN_vkCmdFillBuffer                cmdFillBuffer = nullptr;
      PFN_vkCreateBuffer                 createBuffer = nullptr;
      PFN_vkGetBufferMemoryRequirements  getBufferMemoryRequirements = nullptr;
      PFN_vkBindBufferMemory             bindBufferMemory = nullptr;
      PFN_vkMapMemory                    mapMemory = nullptr;
      PFN_vkCreateQueryPool              createQueryPool = nullptr;
      PFN_vkCmdResetQueryPool            cmdResetQueryPool = nullptr;
      PFN_vkCmdWriteTimestamp            cmdWriteTimestamp = nullptr;
      PFN_vkGetQueryPoolResults          getQueryPoolResults = nullptr;
      PFN_vkGetPhysicalDeviceMemoryProperties getPhysicalDeviceMemoryProperties = nullptr;
      PFN_vkGetPhysicalDeviceFormatProperties getPhysicalDeviceFormatProperties = nullptr;
      PFN_vkGetPhysicalDeviceProperties  getPhysicalDeviceProperties = nullptr;
    };

    struct OwnImage {
      VkImage        image  = VK_NULL_HANDLE;
      VkDeviceMemory memory = VK_NULL_HANDLE;
      VkImageView    view   = VK_NULL_HANDLE;
      bool           fresh  = true;   // its layout still UNDEFINED (GENERAL after the first use)
    };

    struct Vk {
      PFN_vkGetInstanceProcAddr gipa = nullptr;
      VkInstance       instance = VK_NULL_HANDLE;
      VkPhysicalDevice physical = VK_NULL_HANDLE;
      VkDevice         device   = VK_NULL_HANDLE;
      Fn               f;
      bool             tried = false, ok = false;
      VkPhysicalDeviceMemoryProperties mem = { };
      double           tsNs = 0.0;

      VkSampler             sampler = VK_NULL_HANDLE;
      VkDescriptorSetLayout dslClass = VK_NULL_HANDLE, dslWarp = VK_NULL_HANDLE;
      VkPipelineLayout      plClass = VK_NULL_HANDLE, plWarp = VK_NULL_HANDLE;
      VkPipeline            pClass = VK_NULL_HANDLE, pWarp = VK_NULL_HANDLE;
      VkDescriptorPool      pool = VK_NULL_HANDLE;
      VkDescriptorSet       setClass[CmdMax][2] = { };
      VkDescriptorSet       setWarp[CmdMax][2] = { };

      VkBuffer              cntBuf = VK_NULL_HANDLE;
      VkDeviceMemory        cntMem = VK_NULL_HANDLE;
      uint32_t*             cnt = nullptr;
      bool                  cntPending[CmdMax] = { };
      bool                  diagPending[CmdMax] = { };   // 10/12 (yawwarp2-1012): the classify's depth diagnosis (side A's command buffers)
      float                 diagThresh[CmdMax][2] = { }, diagNear[CmdMax][2] = { }, diagFar[CmdMax][2] = { };
      bool                  diagHad[CmdMax][2][2] = { };
      VkQueryPool           queries = VK_NULL_HANDLE;
      bool                  queryPending[CmdMax] = { };
      double                pendingShift[CmdMax] = { };

      // the pictures (the eye's size W x H; classes at half size CW x CH)
      uint32_t              W = 0, H = 0, CW = 0, CH = 0;
      OwnImage              cls[SlotMax][2];
      bool                  clsValid[SlotMax] = { };
      OwnImage              src[2], srcCls[2], out[2];
      bool                  srcValid = false;
      uint32_t              clsPath[SlotMax] = { };   // 10/12 (yawwarp4-1012): each ring slot's frame's path (vrYawWarpCaptureEye's)
      uint32_t              srcPath = ~0u;            // the kept picture's

      // views of DXVK's images made for one classify, destroyed when its command buffer comes round again
      std::vector<VkImageView> classViews[CmdMax];
      // pictures of an old size, destroyed 64 submissions later
      std::vector<std::pair<uint64_t, OwnImage>> doomed;
      uint64_t              submits = 0;
    };

    std::mutex g_vkMutex;
    Vk         g_vk;

    uint32_t memoryType(uint32_t bits, VkMemoryPropertyFlags want) {
      for (uint32_t i = 0; i < g_vk.mem.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (g_vk.mem.memoryTypes[i].propertyFlags & want) == want)
          return i;
      }

      return ~0u;
    }

    void destroyImage(OwnImage& img) {
      if (img.view)   g_vk.f.destroyImageView(g_vk.device, img.view, nullptr);
      if (img.image)  g_vk.f.destroyImage(g_vk.device, img.image, nullptr);
      if (img.memory) g_vk.f.freeMemory(g_vk.device, img.memory, nullptr);
      img = OwnImage();
    }

    bool makeImage(OwnImage& img, VkFormat format, uint32_t w, uint32_t h) {
      VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
      info.imageType   = VK_IMAGE_TYPE_2D;
      info.format      = format;
      info.extent      = { w, h, 1 };
      info.mipLevels   = 1;
      info.arrayLayers = 1;
      info.samples     = VK_SAMPLE_COUNT_1_BIT;
      info.tiling      = VK_IMAGE_TILING_OPTIMAL;
      info.usage       = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

      if (g_vk.f.createImage(g_vk.device, &info, nullptr, &img.image) != VK_SUCCESS)
        return false;

      VkMemoryRequirements req = { };
      g_vk.f.getImageMemoryRequirements(g_vk.device, img.image, &req);
      uint32_t type = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

      VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      alloc.allocationSize  = req.size;
      alloc.memoryTypeIndex = type;

      if (type == ~0u || g_vk.f.allocateMemory(g_vk.device, &alloc, nullptr, &img.memory) != VK_SUCCESS
       || g_vk.f.bindImageMemory(g_vk.device, img.image, img.memory, 0) != VK_SUCCESS) {
        destroyImage(img);
        return false;
      }

      VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
      vi.image    = img.image;
      vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
      vi.format   = format;
      vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

      if (g_vk.f.createImageView(g_vk.device, &vi, nullptr, &img.view) != VK_SUCCESS) {
        destroyImage(img);
        return false;
      }

      img.fresh = true;
      return true;
    }

    VkShaderModule shader(const uint32_t* code, size_t bytes) {
      VkShaderModuleCreateInfo info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
      info.codeSize = bytes;
      info.pCode    = code;
      VkShaderModule module = VK_NULL_HANDLE;
      return g_vk.f.createShaderModule(g_vk.device, &info, nullptr, &module) == VK_SUCCESS ? module : VK_NULL_HANDLE;
    }

    struct ClassPC {
      uint32_t clsW, clsH, colW, colH, depW, depH;
      float    dThresh;
      uint32_t flags;
      uint32_t diagBase, pad0, pad1, pad2;
      float    uvMap[4];   // 10/12 (yawwarp3-1012): the picture's uv to the depth's (s, o for u; s, o for v)
    };

    struct WarpPC {
      float    m0[4], m1[4], m2[4], tan[4];
      uint32_t w, h, cw, ch;
      uint32_t cntBase, pad0, pad1, pad2;
    };

    // Everything made once (under g_vkMutex)
    bool ensureVk() {
      if (g_vk.ok)
        return true;

      if (g_vk.tried)
        return false;

      g_vk.tried = true;

      if (!g_vk.gipa || !g_vk.device) {
        turnOff("the Vulkan device was not handed over (OpenXR backend only)");
        return false;
      }

      auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(g_vk.gipa(g_vk.instance, "vkGetDeviceProcAddr"));
      Fn& f = g_vk.f;
      f.getPhysicalDeviceMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(g_vk.gipa(g_vk.instance, "vkGetPhysicalDeviceMemoryProperties"));
      f.getPhysicalDeviceFormatProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(g_vk.gipa(g_vk.instance, "vkGetPhysicalDeviceFormatProperties"));
      f.getPhysicalDeviceProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(g_vk.gipa(g_vk.instance, "vkGetPhysicalDeviceProperties"));

      if (!gdpa || !f.getPhysicalDeviceMemoryProperties || !f.getPhysicalDeviceFormatProperties || !f.getPhysicalDeviceProperties) {
        turnOff("Vulkan's instance functions not found");
        return false;
      }

      auto ld = [&] (auto& target, const char* name) {
        target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(gdpa(g_vk.device, name));
        return target != nullptr;
      };

      bool ok = ld(f.createImage, "vkCreateImage") & ld(f.destroyImage, "vkDestroyImage") & ld(f.getImageMemoryRequirements, "vkGetImageMemoryRequirements")
        & ld(f.allocateMemory, "vkAllocateMemory") & ld(f.freeMemory, "vkFreeMemory") & ld(f.bindImageMemory, "vkBindImageMemory")
        & ld(f.createImageView, "vkCreateImageView") & ld(f.destroyImageView, "vkDestroyImageView") & ld(f.createSampler, "vkCreateSampler")
        & ld(f.createShaderModule, "vkCreateShaderModule") & ld(f.destroyShaderModule, "vkDestroyShaderModule")
        & ld(f.createDescriptorSetLayout, "vkCreateDescriptorSetLayout") & ld(f.createPipelineLayout, "vkCreatePipelineLayout")
        & ld(f.createComputePipelines, "vkCreateComputePipelines") & ld(f.createDescriptorPool, "vkCreateDescriptorPool")
        & ld(f.allocateDescriptorSets, "vkAllocateDescriptorSets") & ld(f.updateDescriptorSets, "vkUpdateDescriptorSets")
        & ld(f.cmdBindPipeline, "vkCmdBindPipeline") & ld(f.cmdBindDescriptorSets, "vkCmdBindDescriptorSets") & ld(f.cmdPushConstants, "vkCmdPushConstants")
        & ld(f.cmdDispatch, "vkCmdDispatch") & ld(f.cmdPipelineBarrier, "vkCmdPipelineBarrier") & ld(f.cmdCopyImage, "vkCmdCopyImage")
        & ld(f.cmdFillBuffer, "vkCmdFillBuffer") & ld(f.createBuffer, "vkCreateBuffer") & ld(f.getBufferMemoryRequirements, "vkGetBufferMemoryRequirements")
        & ld(f.bindBufferMemory, "vkBindBufferMemory") & ld(f.mapMemory, "vkMapMemory");

      if (!ok) {
        turnOff("Vulkan's device functions not found");
        return false;
      }

      // timestamps are optional
      bool ts = ld(f.createQueryPool, "vkCreateQueryPool") & ld(f.cmdResetQueryPool, "vkCmdResetQueryPool")
        & ld(f.cmdWriteTimestamp, "vkCmdWriteTimestamp") & ld(f.getQueryPoolResults, "vkGetQueryPoolResults");

      f.getPhysicalDeviceMemoryProperties(g_vk.physical, &g_vk.mem);

      // the class pictures are r8ui storage images
      VkFormatProperties fp8 = { }, fp32 = { };
      f.getPhysicalDeviceFormatProperties(g_vk.physical, VK_FORMAT_R8_UINT, &fp8);
      f.getPhysicalDeviceFormatProperties(g_vk.physical, VK_FORMAT_R32_UINT, &fp32);

      if (!(fp8.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) || !(fp32.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
        turnOff("the GPU has no R8_UINT / R32_UINT storage images");
        return false;
      }

      VkSamplerCreateInfo si = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
      si.magFilter = si.minFilter = VK_FILTER_NEAREST;
      si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
      si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
      si.maxLod = 0.0f;

      if (f.createSampler(g_vk.device, &si, nullptr, &g_vk.sampler) != VK_SUCCESS) {
        turnOff("the sampler could not be made");
        return false;
      }

      // the class pass: depth before the first person, eye, eye before the panels (sampled), the sampler, the classes (storage),
      // the depth after the first person (sampled), the depth's diagnosis (storage buffer)
      {
        VkDescriptorSetLayoutBinding b[7] = { };
        for (uint32_t i = 0; i < 7; i++) {
          b[i].binding = i;
          b[i].descriptorCount = 1;
          b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        b[0].descriptorType = b[1].descriptorType = b[2].descriptorType = b[5].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        b[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        b[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        b[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        VkDescriptorSetLayoutCreateInfo li = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        li.bindingCount = 7;
        li.pBindings = b;
        ok = f.createDescriptorSetLayout(g_vk.device, &li, nullptr, &g_vk.dslClass) == VK_SUCCESS;
      }

      // the warp: kept picture, its classes, the output (storage images), the counters (storage buffer)
      if (ok) {
        VkDescriptorSetLayoutBinding b[4] = { };
        for (uint32_t i = 0; i < 4; i++) {
          b[i].binding = i;
          b[i].descriptorCount = 1;
          b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
          b[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        }
        b[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        VkDescriptorSetLayoutCreateInfo li = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        li.bindingCount = 4;
        li.pBindings = b;
        ok = f.createDescriptorSetLayout(g_vk.device, &li, nullptr, &g_vk.dslWarp) == VK_SUCCESS;
      }

      auto pipeline = [&] (VkDescriptorSetLayout dsl, uint32_t pcBytes, const uint32_t* code, size_t bytes, VkPipelineLayout& pl, VkPipeline& p) {
        VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, pcBytes };
        VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &dsl;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &range;

        if (f.createPipelineLayout(g_vk.device, &pli, nullptr, &pl) != VK_SUCCESS)
          return false;

        VkShaderModule module = shader(code, bytes);

        if (!module)
          return false;

        VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = module;
        ci.stage.pName  = "main";
        ci.layout = pl;
        bool made = f.createComputePipelines(g_vk.device, VK_NULL_HANDLE, 1, &ci, nullptr, &p) == VK_SUCCESS;
        f.destroyShaderModule(g_vk.device, module, nullptr);
        return made;
      };

      ok = ok && pipeline(g_vk.dslClass, sizeof(ClassPC), vr_yawwarp_class, sizeof(vr_yawwarp_class), g_vk.plClass, g_vk.pClass)
              && pipeline(g_vk.dslWarp, sizeof(WarpPC), vr_yawwarp_warp, sizeof(vr_yawwarp_warp), g_vk.plWarp, g_vk.pWarp);

      if (ok) {
        VkDescriptorPoolSize sizes[4] = {
          { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  CmdMax * 2 * 4 },
          { VK_DESCRIPTOR_TYPE_SAMPLER,        CmdMax * 2 },
          { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  CmdMax * 2 * 4 },
          { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, CmdMax * 2 * 2 },
        };
        VkDescriptorPoolCreateInfo pi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        pi.maxSets = CmdMax * 4;
        pi.poolSizeCount = 4;
        pi.pPoolSizes = sizes;
        ok = f.createDescriptorPool(g_vk.device, &pi, nullptr, &g_vk.pool) == VK_SUCCESS;

        for (uint32_t c = 0; c < CmdMax && ok; c++) {
          for (uint32_t e = 0; e < 2 && ok; e++) {
            VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
            ai.descriptorPool = g_vk.pool;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &g_vk.dslClass;
            ok = f.allocateDescriptorSets(g_vk.device, &ai, &g_vk.setClass[c][e]) == VK_SUCCESS;
            ai.pSetLayouts = &g_vk.dslWarp;
            ok = ok && f.allocateDescriptorSets(g_vk.device, &ai, &g_vk.setWarp[c][e]) == VK_SUCCESS;
          }
        }
      }

      if (ok) {
        VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bi.size  = 2 * CmdMax * 2 * Counters * sizeof(uint32_t);   // the warps' counters, then the classifies' depth diagnosis
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ok = f.createBuffer(g_vk.device, &bi, nullptr, &g_vk.cntBuf) == VK_SUCCESS;

        if (ok) {
          VkMemoryRequirements req = { };
          f.getBufferMemoryRequirements(g_vk.device, g_vk.cntBuf, &req);
          uint32_t type = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
          VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
          alloc.allocationSize = req.size;
          alloc.memoryTypeIndex = type;
          void* mapped = nullptr;
          ok = type != ~0u && f.allocateMemory(g_vk.device, &alloc, nullptr, &g_vk.cntMem) == VK_SUCCESS
            && f.bindBufferMemory(g_vk.device, g_vk.cntBuf, g_vk.cntMem, 0) == VK_SUCCESS
            && f.mapMemory(g_vk.device, g_vk.cntMem, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS;
          g_vk.cnt = static_cast<uint32_t*>(mapped);
        }
      }

      if (!ok) {
        turnOff("its shaders, pipelines, descriptors or counters could not be made");
        return false;
      }

      if (ts) {
        VkPhysicalDeviceProperties props = { };
        f.getPhysicalDeviceProperties(g_vk.physical, &props);
        g_vk.tsNs = props.limits.timestampPeriod;
        VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = CmdMax * 2;

        if (!(g_vk.tsNs > 0.0) || f.createQueryPool(g_vk.device, &qi, nullptr, &g_vk.queries) != VK_SUCCESS)
          g_vk.queries = VK_NULL_HANDLE;
      }

      g_vk.ok = true;
      Logger::info(str::format("VR: Repeat yaw warp: Vulkan ready (2 compute pipelines; GPU time ", g_vk.queries ? "measured" : "NOT measured (no timestamps)", ")"));
      return true;
    }

    // The pictures for an eye size (under g_vkMutex); an old size's go to the doomed list
    bool ensureSized(uint32_t w, uint32_t h) {
      if (g_vk.W == w && g_vk.H == h && g_vk.src[0].image)
        return true;

      auto doom = [] (OwnImage& img) {
        if (img.image)
          g_vk.doomed.push_back({ g_vk.submits, img });
        img = OwnImage();
      };

      for (auto& s : g_vk.cls) { doom(s[0]); doom(s[1]); }
      for (uint32_t i = 0; i < 2; i++) { doom(g_vk.src[i]); doom(g_vk.srcCls[i]); doom(g_vk.out[i]); }
      std::memset(g_vk.clsValid, 0, sizeof(g_vk.clsValid));
      g_vk.srcValid = false;

      const uint32_t cw = (w + 1) / 2, ch = (h + 1) / 2;
      bool ok = true;

      for (uint32_t s = 0; s < SlotMax && ok; s++)
        ok = makeImage(g_vk.cls[s][0], VK_FORMAT_R8_UINT, cw, ch) && makeImage(g_vk.cls[s][1], VK_FORMAT_R8_UINT, cw, ch);

      for (uint32_t i = 0; i < 2 && ok; i++)
        ok = makeImage(g_vk.src[i], VK_FORMAT_R32_UINT, w, h) && makeImage(g_vk.srcCls[i], VK_FORMAT_R8_UINT, cw, ch)
          && makeImage(g_vk.out[i], VK_FORMAT_R32_UINT, w, h);

      if (!ok) {
        for (auto& s : g_vk.cls) { doom(s[0]); doom(s[1]); }
        for (uint32_t i = 0; i < 2; i++) { doom(g_vk.src[i]); doom(g_vk.srcCls[i]); doom(g_vk.out[i]); }
        turnOff(str::format("its pictures for ", w, "x", h, " could not be made (GPU memory)"));
        return false;
      }

      g_vk.W = w; g_vk.H = h; g_vk.CW = cw; g_vk.CH = ch;
      const double mb = (double(w) * h * 4.0 * 4.0 + double(cw) * ch * (SlotMax * 2 + 2)) / (1024.0 * 1024.0);
      Logger::info(str::format("VR: Repeat yaw warp: pictures made for ", w, "x", h, " eyes: the kept picture and the output per eye, ", SlotMax * 2 + 2,
        " class pictures at ", cw, "x", ch, " (", mb, " MB of GPU memory, plus the D3D9 side's depth and panel-free copies)"));
      return true;
    }

    void barrierImage(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, uint32_t layer, VkImageLayout from, VkImageLayout to,
        VkAccessFlags srcAccess, VkAccessFlags dstAccess, VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage) {
      VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
      b.srcAccessMask = srcAccess;
      b.dstAccessMask = dstAccess;
      b.oldLayout = from;
      b.newLayout = to;
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = image;
      b.subresourceRange = { aspect, 0, 1, layer, 1 };
      g_vk.f.cmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    // An own image to GENERAL for a use (from UNDEFINED the first time)
    void ownTo(VkCommandBuffer cmd, OwnImage& img, VkAccessFlags srcAccess, VkAccessFlags dstAccess, VkPipelineStageFlags dstStage) {
      barrierImage(cmd, img.image, VK_IMAGE_ASPECT_COLOR_BIT, 0, img.fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
        img.fresh ? 0 : srcAccess, dstAccess, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, dstStage);
      img.fresh = false;
    }

    VkImageView dxvkView(VkImage image, VkFormat format, VkImageAspectFlags aspect, uint32_t layer, uint32_t cmdIndex) {
      VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
      vi.image    = image;
      vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
      vi.format   = format;
      vi.subresourceRange = { aspect, 0, 1, layer, 1 };
      VkImageView view = VK_NULL_HANDLE;

      if (g_vk.f.createImageView(g_vk.device, &vi, nullptr, &view) != VK_SUCCESS)
        return VK_NULL_HANDLE;

      g_vk.classViews[cmdIndex].push_back(view);
      return view;
    }

    bool fourByteColour(VkFormat f) {
      switch (f) {
        case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB:
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB:
          return true;
        default:
          return false;
      }
    }

    void tellOnce(const char* why) {
      if (!why)
        return;

      std::lock_guard<std::mutex> lock(g_statsMutex);

      if (g_toldWhy.size() < 40 && g_toldWhy.insert(why).second)
        Logger::info(str::format("VR: Repeat yaw warp: a repeated slot NOT warped: ", why, " (said once)"));
    }

  }


  // ------------------------------------------------------------------------------------------------------------------------------
  void vrYawWarpConfigure(bool on, float nearM, float nearThirdM, float nearFootM, float mostDeg, float minDeg, bool flip) {
    g_on = on;
    g_nearM      = std::clamp(nearM, 0.5f, 50.0f);
    g_nearThirdM = std::clamp(nearThirdM, 0.5f, 100.0f);
    g_nearFootM  = std::clamp(nearFootM, 0.3f, 50.0f);
    g_mostDeg    = std::clamp(mostDeg, 1.0f, 30.0f);
    g_minDeg     = std::clamp(minDeg, 0.0f, 2.0f);
    g_flip       = flip;

    if (!on) {
      Logger::info("VR: Repeat yaw warp off (d3d9.vrRepeatYawWarp False: a slot with no new game frame shows the last one as before, the runtime turning it with the head only)");
      return;
    }

    Logger::info(str::format("VR: Repeat yaw warp ON (d3d9.vrRepeatYawWarp, yawwarp1012): a slot with no new game frame shows the last one with the world beyond ",
      g_nearM, " m in a vehicle's first person (d3d9.vrRepeatYawWarpNearM; ", g_nearThirdM, " m in its third person, d3d9.vrRepeatYawWarpNearThirdM; ",
      g_nearFootM, " m on foot, d3d9.vrRepeatYawWarpNearFootM) turned by the game camera's own yaw since it ",
      "was drawn (a vehicle's heading, first and third person; the stick's smooth turn on foot), the near things (cabin, car, hands, gun, body) and our panels left still, ",
      "the pose submitted the frame's own (the runtime still follows the head); turns under ", g_minDeg, " deg left as they are (d3d9.vrRepeatYawWarpMinDeg), over ",
      g_mostDeg, " deg taken as a jump (d3d9.vrRepeatYawWarpMostDeg), sign ", flip ? "FLIPPED (d3d9.vrRepeatYawWarpFlip)" : "as derived (d3d9.vrRepeatYawWarpFlip off)",
      "; never with SSW or the frame gen; off by itself on any failure; 'VR: Stats yawwarp' every 5 s"));
  }


  bool vrYawWarpWanted() {
    return g_on.load(std::memory_order_relaxed) && !g_off.load(std::memory_order_relaxed);
  }


  float vrYawWarpMinDeg() {
    return g_minDeg;
  }


  float vrYawWarpMostDeg() {
    return g_mostDeg;
  }


  void vrYawWarpSetPathOk(bool plain) {
    g_pathOk.store(plain, std::memory_order_relaxed);
  }


  void vrYawWarpSetSmoothTurn(bool smooth) {
    g_smooth.store(smooth, std::memory_order_relaxed);
  }


  void vrYawWarpStickTurn(float turned) {
    if (!g_on.load(std::memory_order_relaxed) || !std::isfinite(turned))
      return;

    std::lock_guard<std::mutex> lock(g_noteMutex);
    g_stickPending += turned;
  }


  void vrYawWarpFrame(bool inGame, bool vehicleView, bool third, float forwardX, float forwardY, float dt) {
    if (!g_on.load(std::memory_order_relaxed))
      return;

    static uint8_t prevSource = 0;
    static float prevYaw = 0.0f, rate = 0.0f, stickYaw = 0.0f;
    float stick = 0.0f;
    VrYawNote n;
    {
      std::lock_guard<std::mutex> lock(g_noteMutex);
      stick = g_stickPending;
      g_stickPending = 0.0f;
    }

    const float fl = std::hypot(forwardX, forwardY);

    if (!inGame || !(dt > 0.0f && dt < 0.25f)) {
      prevSource = 0;
    } else if (vehicleView && fl > 1e-3f) {
      const uint8_t source = third ? 2 : 1;
      const float yaw = std::atan2(forwardX, forwardY);

      if (prevSource != source) {
        rate = 0.0f;
      } else {
        const float d = wrapPi(yaw - prevYaw);
        // (a jump - a reposition, a load, a switch of view - gives no rate)
        rate = std::fabs(d) > 10.0f * Pi / 180.0f ? 0.0f : rate + (std::clamp(d / dt, -3.0f, 3.0f) - rate) * (1.0f - std::exp(-dt / 0.05f));
      }

      prevYaw = yaw;
      prevSource = source;
      n.valid = true;
      n.source = source;
      n.yaw = yaw;
      n.rate = rate;
    } else if (!vehicleView && g_smooth.load(std::memory_order_relaxed)) {
      // on foot: the stick's own smooth turn, summed (the head's turns are the runtime's)
      if (prevSource != 3)
        stickYaw = 0.0f;

      stickYaw = wrapPi(stickYaw + stick);
      prevSource = 3;
      n.valid = true;
      n.source = 3;
      n.yaw = stickYaw;
      n.rate = std::clamp(stick / dt, -8.0f, 8.0f);
    } else {
      prevSource = 0;
    }

    g_noteNow.store(n.valid, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_noteMutex);
    g_note = n;
    g_noteFresh = true;
  }


  VrYawNote vrYawWarpTakeNote() {
    std::lock_guard<std::mutex> lock(g_noteMutex);
    VrYawNote n = g_noteFresh ? g_note : VrYawNote();
    g_noteFresh = false;
    return n;
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  void vrYawWarpSceneDepth(uint32_t eye, bool afterFirstPerson, float nearUnits, float farUnits) {
    if (eye > 1)
      return;

    std::lock_guard<std::mutex> lock(g_d3dMutex);
    D3dEye& e = g_eye[eye];
    DepthCopy& c = e.dc[afterFirstPerson ? 1 : 0];
    c.done = false;

    if (!g_dev || !active() || !g_noteNow.load(std::memory_order_relaxed) || !(nearUnits > 0.0f) || !(farUnits > nearUnits))
      return;

    IDirect3DDevice9* device = g_dev;
    Com<IDirect3DSurface9> depth;
    D3DSURFACE_DESC dd = { };

    if (FAILED(device->GetDepthStencilSurface(&depth)) || depth == nullptr || FAILED(depth->GetDesc(&dd)))
      return;

    if (c.tex == nullptr || c.w != dd.Width || c.h != dd.Height || c.fmt != dd.Format) {
      c.tex = nullptr;
      c.surf = nullptr;
      c.iop = nullptr;
      Com<IDirect3DTexture9> tex;
      Com<IDirect3DSurface9> surf;
      Com<ID3D9VkInteropTexture> iop;

      // (INTZ: the occlusion grid's copy, proven to take the game's D24S8 MSAA 2x resolve; a texture, so readable by shaders)
      if (FAILED(device->CreateTexture(dd.Width, dd.Height, 1, D3DUSAGE_DEPTHSTENCIL, D3DFORMAT(MAKEFOURCC('I', 'N', 'T', 'Z')), D3DPOOL_DEFAULT, &tex, nullptr))
       || FAILED(tex->GetSurfaceLevel(0, &surf)) || FAILED(tex->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&iop)))) {
        turnOff(str::format("no INTZ texture for the depth's copy (", dd.Width, "x", dd.Height, ")"));
        return;
      }

      VkImage image = VK_NULL_HANDLE;
      VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
      VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };

      if (FAILED(iop->GetVulkanImageInfo(&image, &layout, &ci)) || !image || !(ci.usage & VK_IMAGE_USAGE_SAMPLED_BIT)) {
        turnOff("the depth's copy is not readable by shaders");
        return;
      }

      c.tex = tex;
      c.surf = surf;
      c.iop = iop;
      c.w = dd.Width;
      c.h = dd.Height;
      c.fmt = dd.Format;
      Logger::info(str::format("VR: Repeat yaw warp: eye ", eye, "'s depth copy ", afterFirstPerson ? "AFTER" : "BEFORE", " the first-person pass made, ",
        dd.Width, "x", dd.Height, " (the game's format ", uint32_t(dd.Format), ", multisample ", uint32_t(dd.MultiSampleType),
        dd.MultiSampleType != D3DMULTISAMPLE_NONE ? ": resolved to each pixel's NEAREST sample)" : ")", ", Vulkan format ", int32_t(ci.format),
        "; the world camera's near ", nearUnits, " far ", farUnits));
    }

    // (depth grows with distance in this game - the occlusion grid's log 'depth grows with distance': the nearest sample is the smallest)
    if (!static_cast<D3D9DeviceEx*>(device)->VrResolveDepthAsync(depth.ptr(), c.surf.ptr(), false)) {
      turnOff("the game's depth could not be resolved into the copy (its format, size or samples)");
      return;
    }

    c.done = true;
    e.nearU = nearUnits;
    e.farU  = farUnits;
    e.sceneDepthSeen = depth.ptr();
    e.sceneDesc = dd;

    std::lock_guard<std::mutex> s(g_statsMutex);
    (afterFirstPerson ? g_stats.sceneAfter : g_stats.sceneBefore)[eye]++;
  }


  void vrYawWarpCaptureEye(IDirect3DDevice9* device, uint32_t eye, uint32_t path, const float* depthLens, const float* pictureLens) {
    if (eye > 1 || !device)
      return;

    std::lock_guard<std::mutex> lock(g_d3dMutex);
    g_dev = device;
    D3dEye& e = g_eye[eye];
    const bool made[2] = { e.dc[0].done, e.dc[1].done };
    e.dc[0].done = e.dc[1].done = false;
    e.dc[0].ready = e.dc[1].ready = false;
    e.depthReady = false;

    if (!active() || !g_noteNow.load(std::memory_order_relaxed))
      return;

    // (once: the depth bound here, against the scene's - the proof of log 0057's near_pct 0)
    static bool told[2] = { };

    if (!told[eye] && e.sceneDepthSeen) {
      Com<IDirect3DSurface9> bound;
      D3DSURFACE_DESC bd = { };

      if (SUCCEEDED(device->GetDepthStencilSurface(&bound)) && bound != nullptr && SUCCEEDED(bound->GetDesc(&bd))) {
        told[eye] = true;
        Logger::info(str::format("VR: Repeat yaw warp: eye ", eye, ": the depth bound at the eye's copy is ", bd.Width, "x", bd.Height, " format ",
          uint32_t(bd.Format), " multisample ", uint32_t(bd.MultiSampleType), ", ", bound.ptr() == e.sceneDepthSeen ? "the SAME surface" : "ANOTHER surface",
          " than the scene's at its first-person pass (", e.sceneDesc.Width, "x", e.sceneDesc.Height, " format ", uint32_t(e.sceneDesc.Format), " multisample ",
          uint32_t(e.sceneDesc.MultiSampleType), "); the warp reads the scene's (before / after the first-person pass: ", made[0] ? "kept" : "none", " / ",
          made[1] ? "kept" : "none", ")"));
      }
    }

    if (!made[0] && !made[1])
      return;   // (counted as 'no depth' at the submission)

    // 10/12 (yawwarp3-1012): another lens than the picture's (log 0061: the external FSR 4 refused every eye here as 'the lens differs'
    // though its drawing covers the eye's own view - 'not widened, over the whole 3188x2390'): the picture's pixels mapped to the depth's
    // through both lenses (tangents); FSR 1 and a plain copy keep the old identity (the same lens, non-uniform scale only)
    float map[4] = { 1.0f, 0.0f, 1.0f, 0.0f };

    if (path != 0) {
      const float* D = depthLens;
      const float* P = pictureLens;
      const bool known = D && P && std::fabs(D[1] - D[0]) > 1e-4f && std::fabs(D[3] - D[2]) > 1e-4f && std::isfinite(D[0] + D[1] + D[2] + D[3] + P[0] + P[1] + P[2] + P[3]);

      if (known) {
        map[0] = (P[1] - P[0]) / (D[1] - D[0]);
        map[1] = (P[0] - D[0]) / (D[1] - D[0]);
        map[2] = (P[3] - P[2]) / (D[3] - D[2]);
        map[3] = (P[2] - D[2]) / (D[3] - D[2]);
      }

      // (the picture must lie mostly inside the drawing: a depth for its pixels)
      const bool overlaps = known && map[0] > 0.0f && map[2] > 0.0f && map[1] > -0.25f && map[1] + map[0] < 1.25f && map[3] > -0.25f && map[3] + map[2] < 1.25f;
      static bool toldLens[4] = { };

      if (!toldLens[path & 3u] && known) {
        toldLens[path & 3u] = true;
        Logger::info(str::format("VR: Repeat yaw warp: eye ", eye, " drawn through another lens than its picture (path ",
          path == 1 ? "host (external FSR 4)" : path == 2 ? "FSR 3.1" : "FSR 1 columns", "): the depth's tangents ", D[0], " ", D[1], " ", D[2], " ", D[3],
          ", the picture's ", P[0], " ", P[1], " ", P[2], " ", P[3], " -> the picture's u to the depth's u x", map[0], " + ", map[1], ", v x", map[2], " + ", map[3],
          overlaps ? " (used)" : " (REFUSED: the picture is not inside the drawing)"));
      }

      if (!overlaps) {
        std::lock_guard<std::mutex> st(g_statsMutex);
        g_stats.lensRefused++;
        return;
      }
    }

    e.dc[0].ready = made[0];
    e.dc[1].ready = made[1];
    e.readyNearU = e.nearU;
    e.readyFarU = e.farU;
    std::memcpy(e.readyMap, map, sizeof(map));
    e.readyPath = path & 3u;
    e.depthReady = true;

    std::lock_guard<std::mutex> st(g_statsMutex);
    g_stats.path[path & 3u]++;
  }


  void vrYawWarpBeforePanels(IDirect3DDevice9* device, IDirect3DTexture9* const eyes[VrEyeCount]) {
    if (!device)
      return;

    std::lock_guard<std::mutex> lock(g_d3dMutex);
    g_dev = device;
    const bool want = active() && g_noteNow.load(std::memory_order_relaxed);

    for (uint32_t i = 0; i < 2; i++) {
      D3dEye& e = g_eye[i];
      e.worldReady = false;

      if (!want)
        continue;
      Com<IDirect3DSurface9> s;
      D3DSURFACE_DESC d = { };

      if (!eyes[i] || FAILED(eyes[i]->GetSurfaceLevel(0, &s)) || FAILED(s->GetDesc(&d)) || d.MultiSampleType != D3DMULTISAMPLE_NONE)
        continue;

      if (e.worldTex == nullptr || e.worldW != d.Width || e.worldH != d.Height || e.worldFmt != d.Format) {
        e.worldTex = nullptr;
        e.worldSurf = nullptr;
        e.worldIop = nullptr;
        Com<IDirect3DTexture9> tex;
        Com<IDirect3DSurface9> surf;
        Com<ID3D9VkInteropTexture> iop;

        if (FAILED(device->CreateTexture(d.Width, d.Height, 1, D3DUSAGE_RENDERTARGET, d.Format, D3DPOOL_DEFAULT, &tex, nullptr))
         || FAILED(tex->GetSurfaceLevel(0, &surf)) || FAILED(tex->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&iop)))) {
          static uint32_t told = 0;
          if (told++ < 3)
            Logger::warn(str::format("VR: Repeat yaw warp: no copy of eye ", i, " before the panels (", d.Width, "x", d.Height, " format ", uint32_t(d.Format),
              "): the panels of this eye are warped as the world"));
          continue;
        }

        VkImage image = VK_NULL_HANDLE;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };

        if (FAILED(iop->GetVulkanImageInfo(&image, &layout, &ci)) || !(ci.usage & VK_IMAGE_USAGE_SAMPLED_BIT))
          continue;

        e.worldTex = tex;
        e.worldSurf = surf;
        e.worldIop = iop;
        e.worldW = d.Width;
        e.worldH = d.Height;
        e.worldFmt = d.Format;
      }

      // the eye's own image must be readable by shaders too (the panels found by comparing the two)
      {
        Com<ID3D9VkInteropTexture> eyeIop;
        VkImage image = VK_NULL_HANDLE;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        e.eyeSampled = SUCCEEDED(eyes[i]->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&eyeIop)))
          && SUCCEEDED(eyeIop->GetVulkanImageInfo(&image, &layout, &ci)) && (ci.usage & VK_IMAGE_USAGE_SAMPLED_BIT);
      }

      e.worldReady = e.eyeSampled && SUCCEEDED(device->StretchRect(s.ptr(), nullptr, e.worldSurf.ptr(), nullptr, D3DTEXF_NONE));
    }
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  void vrYawWarpVkInit(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physical, VkDevice device) {
    std::lock_guard<std::mutex> lock(g_vkMutex);
    g_vk.gipa = gipa;
    g_vk.instance = instance;
    g_vk.physical = physical;
    g_vk.device = device;
  }


  void vrYawWarpSlotNoClass(uint32_t slot) {
    std::lock_guard<std::mutex> lock(g_vkMutex);

    if (slot < SlotMax)
      g_vk.clsValid[slot] = false;
  }


  bool vrYawWarpClassify(VkCommandBuffer cmd, uint32_t cmdIndex, uint32_t slot, const VrEyeImage eyes[VrEyeCount], const VrYawNote& note) {
    if (!g_on.load(std::memory_order_relaxed) || g_off.load(std::memory_order_relaxed) || slot >= SlotMax || cmdIndex >= CmdMax)
      return false;

    // the D3D9 side's copies of this frame (taken: the next frame makes its own); 10/12 (yawwarp2-1012): the world's depth kept before
    // (k 0) and after (k 1) the first-person pass
    struct In {
      bool ready = false, world = false;
      bool has[2] = { };
      VkImage depth[2] = { };
      VkImageLayout depthLayout[2] = { VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_UNDEFINED };
      VkFormat depthFormat[2] = { VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED };
      VkImage worldImg = VK_NULL_HANDLE;
      VkImageLayout worldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      VkFormat worldFormat = VK_FORMAT_UNDEFINED;
      uint32_t dw = 0, dh = 0;
      float nearU = 0.0f, farU = 0.0f;
      float map[4] = { 1.0f, 0.0f, 1.0f, 0.0f };
      uint32_t path = 0;
    } in[2];
    {
      std::lock_guard<std::mutex> lock(g_d3dMutex);

      for (uint32_t i = 0; i < 2; i++) {
        D3dEye& e = g_eye[i];

        if (e.depthReady) {
          for (uint32_t k = 0; k < 2; k++) {
            DepthCopy& c = e.dc[k];
            VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };

            if (c.ready && c.iop != nullptr && SUCCEEDED(c.iop->GetVulkanImageInfo(&in[i].depth[k], &in[i].depthLayout[k], &ci)) && in[i].depth[k]
             && (!in[i].dw || (ci.extent.width == in[i].dw && ci.extent.height == in[i].dh))) {
              in[i].has[k] = true;
              in[i].depthFormat[k] = ci.format;
              in[i].dw = ci.extent.width;
              in[i].dh = ci.extent.height;
            }

            c.ready = false;
          }

          in[i].ready = in[i].has[0] || in[i].has[1];
          in[i].nearU = e.readyNearU;
          in[i].farU = e.readyFarU;
          std::memcpy(in[i].map, e.readyMap, sizeof(in[i].map));
          in[i].path = e.readyPath;
        }

        VkImageCreateInfo wi = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };

        if (e.worldReady && e.worldIop != nullptr && SUCCEEDED(e.worldIop->GetVulkanImageInfo(&in[i].worldImg, &in[i].worldLayout, &wi)) && in[i].worldImg
         && wi.extent.width == eyes[i].extent.width && wi.extent.height == eyes[i].extent.height) {
          in[i].world = true;
          in[i].worldFormat = wi.format;
        }

        e.depthReady = false;
        e.worldReady = false;
      }
    }

    std::lock_guard<std::mutex> lock(g_vkMutex);
    g_vk.submits++;

    // views of the last use of this command buffer (done: the backend waited its fence before handing it out), the old size's pictures
    for (VkImageView v : g_vk.classViews[cmdIndex])
      if (g_vk.f.destroyImageView) g_vk.f.destroyImageView(g_vk.device, v, nullptr);
    g_vk.classViews[cmdIndex].clear();

    while (!g_vk.doomed.empty() && g_vk.doomed.front().first + 64 < g_vk.submits) {
      destroyImage(g_vk.doomed.front().second);
      g_vk.doomed.erase(g_vk.doomed.begin());
    }

    // 10/12 (yawwarp2-1012): this command buffer's last classify is done: its depth diagnosis into the stats
    if (g_vk.diagPending[cmdIndex] && g_vk.cnt) {
      std::lock_guard<std::mutex> st(g_statsMutex);

      for (uint32_t e = 0; e < 2; e++) {
        const uint32_t* d = g_vk.cnt + CmdMax * 2 * Counters + (cmdIndex * 2 + e) * Counters;
        auto asF = [] (uint32_t bits) { float f; std::memcpy(&f, &bits, sizeof(f)); return f; };
        Stats::DepthDiag& g = g_stats.depth[e];
        g.frames++;
        g.nearPx += d[4];
        g.px += d[5];
        g.nearU = g_vk.diagNear[cmdIndex][e];
        g.farU = g_vk.diagFar[cmdIndex][e];
        g.dThresh = g_vk.diagThresh[cmdIndex][e];

        if (g_vk.diagHad[cmdIndex][e][0] && d[0]) {
          g.before++;
          g.minA = std::min(g.minA, asF(~d[0]));
          g.maxA = std::max(g.maxA, asF(d[1]));
          g.centreA = asF(d[6]);
        }

        if (g_vk.diagHad[cmdIndex][e][1] && d[2]) {
          g.after++;
          g.minB = std::min(g.minB, asF(~d[2]));
          g.maxB = std::max(g.maxB, asF(d[3]));
          g.centreB = asF(d[7]);
        }
      }
    }

    g_vk.diagPending[cmdIndex] = false;
    g_vk.clsValid[slot] = false;

    auto unclassified = [] {
      std::lock_guard<std::mutex> s(g_statsMutex);
      g_stats.unclassified++;
    };

    if (!g_pathOk.load(std::memory_order_relaxed) || !note.valid) {
      unclassified();
      return false;
    }

    if (!in[0].ready || !in[1].ready) {
      unclassified();
      return false;
    }

    if (!ensureVk())
      return false;

    const uint32_t w = eyes[0].extent.width, h = eyes[0].extent.height;

    if (!w || !h || !ensureSized(w, h))
      return false;

    const float cutM = note.source == 2 ? g_nearThirdM : note.source == 3 ? g_nearFootM : g_nearM;
    const VkImageLayout ro = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    bool noPanel = false;

    // the diagnosis's uints cleared for both eyes
    const VkDeviceSize diagOffset = VkDeviceSize(CmdMax * 2 * Counters + cmdIndex * 2 * Counters) * sizeof(uint32_t);
    g_vk.f.cmdFillBuffer(cmd, g_vk.cntBuf, diagOffset, 2 * Counters * sizeof(uint32_t), 0);
    {
      VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
      mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
      g_vk.f.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    for (uint32_t i = 0; i < 2; i++) {
      const VrEyeImage& eye = eyes[i];
      VkImageView depthView[2] = { };

      for (uint32_t k = 0; k < 2; k++) {
        if (in[i].has[k] && !(depthView[k] = dxvkView(in[i].depth[k], in[i].depthFormat[k], VK_IMAGE_ASPECT_DEPTH_BIT, 0, cmdIndex))) {
          turnOff("a view of the depth's copy could not be made");
          return false;
        }
      }

      const uint32_t k0 = in[i].has[0] ? 0u : 1u;   // a copy there is (bound in the other's place too when one is missing)
      VkImageView eyeView = in[i].world ? dxvkView(eye.image, eye.format, VK_IMAGE_ASPECT_COLOR_BIT, eye.arrayLayer, cmdIndex) : VK_NULL_HANDLE;
      VkImageView worldView = in[i].world && eyeView ? dxvkView(in[i].worldImg, in[i].worldFormat, VK_IMAGE_ASPECT_COLOR_BIT, 0, cmdIndex) : VK_NULL_HANDLE;
      const bool world = eyeView && worldView;

      if (!world)
        noPanel = true;

      // the inputs readable: depth (all its aspects move together), the eye and its copy (to and back from their own layouts)
      VkImageAspectFlags dAspect[2] = { };
      VkImageLayout dRead[2] = { };

      for (uint32_t k = 0; k < 2; k++) {
        const VkFormat df = in[i].depthFormat[k];
        const bool stencil = df == VK_FORMAT_D24_UNORM_S8_UINT || df == VK_FORMAT_D32_SFLOAT_S8_UINT || df == VK_FORMAT_D16_UNORM_S8_UINT;
        dAspect[k] = VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        dRead[k] = in[i].depthLayout[k] == VK_IMAGE_LAYOUT_GENERAL ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
      }

      const VkImageLayout eRead = eye.layout == VK_IMAGE_LAYOUT_GENERAL ? VK_IMAGE_LAYOUT_GENERAL : ro;
      const VkImageLayout wRead = in[i].worldLayout == VK_IMAGE_LAYOUT_GENERAL ? VK_IMAGE_LAYOUT_GENERAL : ro;

      // (no panel copy: the bindings still valid - a depth's view for all three, never read as colour with flags 0)
      VkDescriptorImageInfo ii[6] = { };
      ii[0] = { VK_NULL_HANDLE, depthView[k0], dRead[k0] };
      ii[1] = { VK_NULL_HANDLE, world ? eyeView : depthView[k0], world ? eRead : dRead[k0] };
      ii[2] = { VK_NULL_HANDLE, world ? worldView : depthView[k0], world ? wRead : dRead[k0] };
      ii[3] = { g_vk.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
      ii[4] = { VK_NULL_HANDLE, g_vk.cls[slot][i].view, VK_IMAGE_LAYOUT_GENERAL };
      const uint32_t k1 = in[i].has[1] ? 1u : 0u;
      ii[5] = { VK_NULL_HANDLE, depthView[k1], dRead[k1] };
      VkDescriptorBufferInfo bi = { g_vk.cntBuf, 0, VK_WHOLE_SIZE };
      VkWriteDescriptorSet wr[7] = { };

      for (uint32_t k = 0; k < 7; k++) {
        wr[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wr[k].dstSet = g_vk.setClass[cmdIndex][i];
        wr[k].dstBinding = k;
        wr[k].descriptorCount = 1;
        wr[k].descriptorType = k == 3 ? VK_DESCRIPTOR_TYPE_SAMPLER : k == 4 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
          : k == 6 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        if (k == 6) wr[k].pBufferInfo = &bi; else wr[k].pImageInfo = &ii[k];
      }

      g_vk.f.updateDescriptorSets(g_vk.device, 7, wr, 0, nullptr);

      for (uint32_t k = 0; k < 2; k++) {
        if (in[i].has[k])
          barrierImage(cmd, in[i].depth[k], dAspect[k], 0, in[i].depthLayout[k], dRead[k], VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT
            | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
      }

      if (world) {
        barrierImage(cmd, eye.image, VK_IMAGE_ASPECT_COLOR_BIT, eye.arrayLayer, eye.layout, eRead, VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        barrierImage(cmd, in[i].worldImg, VK_IMAGE_ASPECT_COLOR_BIT, 0, in[i].worldLayout, wRead, VK_ACCESS_MEMORY_WRITE_BIT,
          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
      }

      ownTo(cmd, g_vk.cls[slot][i], VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

      // the cut as a stored depth (D3D's range: n -> 0, f -> 1)
      const double n = in[i].nearU, f = in[i].farU, z = double(cutM) * VrGameUnitsPerMetre;
      const double dThresh = z <= n ? 0.0 : (f / (f - n)) * (1.0 - n / z);

      ClassPC pc = { };
      pc.clsW = g_vk.CW; pc.clsH = g_vk.CH;
      pc.colW = w; pc.colH = h;
      pc.depW = in[i].dw; pc.depH = in[i].dh;
      pc.dThresh = float(dThresh);
      pc.flags = (world ? 1u : 0u) | (in[i].has[0] ? 4u : 0u) | (in[i].has[1] ? 8u : 0u);
      pc.diagBase = CmdMax * 2 * Counters + (cmdIndex * 2 + i) * Counters;
      std::memcpy(pc.uvMap, in[i].map, sizeof(pc.uvMap));
      g_vk.diagThresh[cmdIndex][i] = float(dThresh);
      g_vk.diagNear[cmdIndex][i] = float(n);
      g_vk.diagFar[cmdIndex][i] = float(f);
      g_vk.diagHad[cmdIndex][i][0] = in[i].has[0];
      g_vk.diagHad[cmdIndex][i][1] = in[i].has[1];

      g_vk.f.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_vk.pClass);
      g_vk.f.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_vk.plClass, 0, 1, &g_vk.setClass[cmdIndex][i], 0, nullptr);
      g_vk.f.cmdPushConstants(cmd, g_vk.plClass, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
      g_vk.f.cmdDispatch(cmd, (g_vk.CW + 7) / 8, (g_vk.CH + 7) / 8, 1);

      // back as DXVK and the backend had them; the classes for the fill thread's copy
      for (uint32_t k = 0; k < 2; k++) {
        if (in[i].has[k])
          barrierImage(cmd, in[i].depth[k], dAspect[k], 0, dRead[k], in[i].depthLayout[k], VK_ACCESS_SHADER_READ_BIT,
            VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
      }

      if (world) {
        barrierImage(cmd, eye.image, VK_IMAGE_ASPECT_COLOR_BIT, eye.arrayLayer, eRead, eye.layout, VK_ACCESS_SHADER_READ_BIT,
          VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        barrierImage(cmd, in[i].worldImg, VK_IMAGE_ASPECT_COLOR_BIT, 0, wRead, in[i].worldLayout, VK_ACCESS_SHADER_READ_BIT,
          VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
      }

      barrierImage(cmd, g_vk.cls[slot][i].image, VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    }

    // the diagnosis read by the host when this command buffer comes round again
    {
      VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
      mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
      mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
      g_vk.f.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    g_vk.diagPending[cmdIndex] = true;
    g_vk.clsValid[slot] = true;
    g_vk.clsPath[slot] = in[0].path;

    std::lock_guard<std::mutex> s(g_statsMutex);
    g_stats.classified++;
    if (noPanel)
      g_stats.noPanelCopy++;
    return true;
  }


  bool vrYawWarpKeep(VkCommandBuffer cmd, uint32_t slot, VkImage ring0, VkImage ring1, VkFormat format, uint32_t width, uint32_t height) {
    if (!vrYawWarpWanted())
      return false;

    std::lock_guard<std::mutex> lock(g_vkMutex);
    g_vk.srcValid = false;

    if (!g_vk.ok || slot >= SlotMax || !g_vk.clsValid[slot] || width != g_vk.W || height != g_vk.H || !ring0 || !ring1)
      return false;

    if (!fourByteColour(format)) {
      turnOff(str::format("the eyes' format ", int32_t(format), " is not 8-bit RGBA / BGRA"));
      return false;
    }

    const VkImage ring[2] = { ring0, ring1 };

    for (uint32_t i = 0; i < 2; i++) {
      ownTo(cmd, g_vk.src[i], VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
      ownTo(cmd, g_vk.srcCls[i], VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

      VkImageCopy region = { };
      region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      region.extent = { width, height, 1 };
      // (the ring slot is in TRANSFER_SRC after the game side's copy; the bytes as they are into r32ui)
      g_vk.f.cmdCopyImage(cmd, ring[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_vk.src[i].image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
      region.extent = { g_vk.CW, g_vk.CH, 1 };
      g_vk.f.cmdCopyImage(cmd, g_vk.cls[slot][i].image, VK_IMAGE_LAYOUT_GENERAL, g_vk.srcCls[i].image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);

      barrierImage(cmd, g_vk.src[i].image, VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT);
      barrierImage(cmd, g_vk.srcCls[i].image, VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }

    g_vk.srcValid = true;
    g_vk.srcPath = g_vk.clsPath[slot];
    return true;
  }


  uint32_t vrYawWarpKeptPath() {
    std::lock_guard<std::mutex> lock(g_vkMutex);
    return g_vk.srcValid ? g_vk.srcPath : ~0u;
  }


  void vrYawWarpSetHost(bool on) {
    g_host = on;
    Logger::info(on ? "VR: Repeat yaw warp on the external upscaler's frames too (d3d9.vrRepeatYawWarpHost True)"
                    : "VR: Repeat yaw warp NOT on the external upscaler's frames (d3d9.vrRepeatYawWarpHost False, yawwarp4-1012: the user's 'worse with FSR 4' "
                      "under study; those slots repeated as before; 'VR: Stats yawwarp timing' and 'VR: Yawwarp slot' still measure what each way would show)");
  }


  bool vrYawWarpHostOn() {
    return g_host.load(std::memory_order_relaxed);
  }


  bool vrYawWarpRecord(VkCommandBuffer cmd, uint32_t cmdIndex, const VkImage dst[VrEyeCount], const VrEyeView views[VrEyeCount], float turn,
      uint8_t source) {
    if (!vrYawWarpWanted() || cmdIndex >= CmdMax)
      return false;

    std::lock_guard<std::mutex> lock(g_vkMutex);

    if (!g_vk.ok || !g_vk.srcValid || !dst[0] || !dst[1])
      return false;

    // this command buffer's last warp is done (the backend waited its fence): its counters and GPU time into the stats
    {
      std::lock_guard<std::mutex> s(g_statsMutex);

      if (g_vk.cntPending[cmdIndex] && g_vk.cnt) {
        for (uint32_t e = 0; e < 2; e++) {
          const uint32_t* c = g_vk.cnt + (cmdIndex * 2 + e) * Counters;
          g_stats.nearPx += c[0];
          g_stats.panelPx += c[1];
          g_stats.holePx += c[2];
          g_stats.edgePx += c[3];
          g_stats.warpPx += c[4];
          g_stats.px += uint64_t(c[0]) + c[1] + c[2] + c[3] + c[4];
        }
      }

      if (g_vk.queryPending[cmdIndex] && g_vk.queries) {
        uint64_t t[2] = { };

        if (g_vk.f.getQueryPoolResults(g_vk.device, g_vk.queries, cmdIndex * 2, 2, sizeof(t), t, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS
         && t[1] >= t[0]) {
          const double ms = double(t[1] - t[0]) * g_vk.tsNs * 1e-6;
          g_stats.gpuSum += ms;
          g_stats.gpuMost = std::max(g_stats.gpuMost, ms);
          g_stats.gpuN++;
        }
      }

      g_vk.cntPending[cmdIndex] = false;
      g_vk.queryPending[cmdIndex] = false;
    }

    if (g_vk.queries) {
      g_vk.f.cmdResetQueryPool(cmd, g_vk.queries, cmdIndex * 2, 2);
      g_vk.f.cmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_vk.queries, cmdIndex * 2);
    }

    g_vk.f.cmdFillBuffer(cmd, g_vk.cntBuf, cmdIndex * 2 * Counters * sizeof(uint32_t), 2 * Counters * sizeof(uint32_t), 0);
    {
      VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
      mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
      g_vk.f.cmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    // the content's turn: a game turn to the right (yaw +) moves the world LEFT on the stage, a rotation about +Y by +a
    // (-Z ahead, +X right, +Y up); the old eye direction of a new pixel = R^T Ry(-a) R d (R: the eye's orientation in the stage)
    const float a = g_flip ? -turn : turn;
    const float ca = std::cos(a), sa = std::sin(a);
    // Ry(-a)
    const float ry[3][3] = { { ca, 0.0f, -sa }, { 0.0f, 1.0f, 0.0f }, { sa, 0.0f, ca } };
    double shift = 0.0;

    for (uint32_t i = 0; i < 2; i++) {
      const VrQuaternion& q = views[i].pose.orientation;
      const float x = q.x, y = q.y, z = q.z, w = q.w;
      const float R[3][3] = {
        { 1.0f - 2.0f * (y * y + z * z), 2.0f * (x * y - z * w),        2.0f * (x * z + y * w) },
        { 2.0f * (x * y + z * w),        1.0f - 2.0f * (x * x + z * z), 2.0f * (y * z - x * w) },
        { 2.0f * (x * z - y * w),        2.0f * (y * z + x * w),        1.0f - 2.0f * (x * x + y * y) },
      };
      float T[3][3], M[3][3];

      for (uint32_t r = 0; r < 3; r++)
        for (uint32_t c = 0; c < 3; c++)
          T[r][c] = ry[r][0] * R[0][c] + ry[r][1] * R[1][c] + ry[r][2] * R[2][c];   // Ry(-a) R

      for (uint32_t r = 0; r < 3; r++)
        for (uint32_t c = 0; c < 3; c++)
          M[r][c] = R[0][r] * T[0][c] + R[1][r] * T[1][c] + R[2][r] * T[2][c];      // R^T (Ry(-a) R)

      WarpPC pc = { };
      for (uint32_t c = 0; c < 3; c++) {
        pc.m0[c] = M[0][c];
        pc.m1[c] = M[1][c];
        pc.m2[c] = M[2][c];
      }
      pc.tan[0] = std::tan(views[i].fov.angleLeft);
      pc.tan[1] = std::tan(views[i].fov.angleRight);
      pc.tan[2] = std::tan(views[i].fov.angleUp);
      pc.tan[3] = std::tan(views[i].fov.angleDown);
      pc.w = g_vk.W; pc.h = g_vk.H; pc.cw = g_vk.CW; pc.ch = g_vk.CH;
      pc.cntBase = (cmdIndex * 2 + i) * Counters;

      if (i == 0 && pc.tan[1] - pc.tan[0] > 0.1f)
        shift = std::fabs(std::tan(double(a))) * double(g_vk.W) / double(pc.tan[1] - pc.tan[0]);

      VkDescriptorImageInfo ii[3] = {
        { VK_NULL_HANDLE, g_vk.src[i].view,    VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, g_vk.srcCls[i].view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, g_vk.out[i].view,    VK_IMAGE_LAYOUT_GENERAL },
      };
      VkDescriptorBufferInfo bi = { g_vk.cntBuf, 0, VK_WHOLE_SIZE };
      VkWriteDescriptorSet wr[4] = { };

      for (uint32_t k = 0; k < 4; k++) {
        wr[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wr[k].dstSet = g_vk.setWarp[cmdIndex][i];
        wr[k].dstBinding = k;
        wr[k].descriptorCount = 1;
        wr[k].descriptorType = k < 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        if (k < 3) wr[k].pImageInfo = &ii[k]; else wr[k].pBufferInfo = &bi;
      }

      g_vk.f.updateDescriptorSets(g_vk.device, 4, wr, 0, nullptr);
      ownTo(cmd, g_vk.out[i], VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

      g_vk.f.cmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_vk.pWarp);
      g_vk.f.cmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_vk.plWarp, 0, 1, &g_vk.setWarp[cmdIndex][i], 0, nullptr);
      g_vk.f.cmdPushConstants(cmd, g_vk.plWarp, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
      g_vk.f.cmdDispatch(cmd, (g_vk.W + 15) / 16, (g_vk.H + 15) / 16, 1);

      barrierImage(cmd, g_vk.out[i].image, VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

      // into the swapchain image (COLOR_ATTACHMENT as the ring copy leaves it), the bytes as they are
      barrierImage(cmd, dst[i], VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
      VkImageCopy region = { };
      region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      region.extent = { g_vk.W, g_vk.H, 1 };
      g_vk.f.cmdCopyImage(cmd, g_vk.out[i].image, VK_IMAGE_LAYOUT_GENERAL, dst[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
      barrierImage(cmd, dst[i], VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    }

    if (g_vk.queries) {
      g_vk.f.cmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_vk.queries, cmdIndex * 2 + 1);
      g_vk.queryPending[cmdIndex] = true;
    }

    g_vk.cntPending[cmdIndex] = true;

    std::lock_guard<std::mutex> s(g_statsMutex);
    g_stats.shiftSum += shift;
    if (source < 4)
      g_stats.source[source]++;
    return true;
  }


  void vrYawWarpSlotDiag(const VrYawSlotDiag& d) {
    if (!g_on.load(std::memory_order_relaxed) || g_off.load(std::memory_order_relaxed))
      return;

    auto wrapD = [] (double a) { while (a > 3.14159265) a -= 6.2831853; while (a < -3.14159265) a += 6.2831853; return a; };
    TimingPrev& prev = g_timingPrev;

    if (!d.shown.valid || !d.newest.valid || d.newest.source != d.shown.source || !(d.fresh || d.repeat) || !d.slotTime) {
      prev.valid = false;
      return;
    }

    const double Y = d.shown.yaw;
    const double rate = d.newest.rate;   // (rad/s, the vehicle's or the stick's)
    double dCur = 0.0, dAlt = 0.0;

    if (d.repeat) {
      const double ahead = std::clamp(double(d.slotTime - d.newestDisplay) * 1e-9, -0.1, 0.1);
      dCur = wrapD(double(d.newest.yaw) + rate * ahead - Y);
      dAlt = rate * std::clamp(double(d.slotTime - d.shownAt) * 1e-9, 0.0, 0.15);
    }

    const double D[4] = { Y, Y + dCur, Y + dAlt, Y + (d.warped ? d.applied : 0.0) };
    const double dt = prev.valid ? double(d.slotTime - prev.t) * 1e-9 : 0.0;
    const bool stepOk = prev.valid && prev.source == d.shown.source && dt > 0.002 && dt < 0.05;
    const bool turning = std::fabs(rate) > 5.0 / 57.2957795;
    const double ideal = rate * dt;
    double step[4] = { };

    if (stepOk)
      for (uint32_t k = 0; k < 4; k++)
        step[k] = wrapD(D[k] - prev.D[k]);

    const double meantMs = double(d.slotTime - d.shownMeant) * 1e-6;
    const double shownMs = double(d.slotTime - d.shownAt) * 1e-6;
    const double newestMs = double(d.slotTime - d.newestDisplay) * 1e-6;
    {
      std::lock_guard<std::mutex> lock(g_timingMutex);
      Timing& t = g_timing;
      t.slots++;
      if (d.path == 1) t.hostSlots++;

      if (d.fresh) {
        t.fresh++;
        t.freshLagSum += meantMs;
        t.freshLagMost = std::max(t.freshLagMost, meantMs);
        if (meantMs > 6.0) t.freshLate++;
      } else {
        t.repeat++;
        if (d.warped) t.warped++;
        t.repMeantSum += meantMs;
        t.repShownSum += shownMs;
      }

      t.newestAheadSum += newestMs;
      t.newestN++;

      if (stepOk && turning) {
        t.turning++;

        for (uint32_t k = 0; k < 4; k++) {
          TimingRule& r = t.rule[k];
          const double e = std::fabs(step[k] - ideal) * 57.2957795;
          r.errSum += e;
          r.n++;
          if (d.fresh) { r.errFreshSum += e; r.nFresh++; } else { r.errRepSum += e; r.nRep++; }
          if (std::fabs(rate) > 10.0 / 57.2957795 && step[k] * rate < 0.0 && std::fabs(step[k]) > 0.02 / 57.2957795)
            r.back++;
        }
      }
    }

    // a line a slot while turning: up to 300 in each minute
    if (stepOk && turning) {
      if (!g_lineT0)
        g_lineT0 = d.slotTime;

      if (!g_lineWindowAt || d.slotTime - g_lineWindowAt > 60'000'000'000ll) {
        g_lineWindowAt = d.slotTime;
        g_lineBudget = 300;
      }

      if (g_lineBudget) {
        g_lineBudget--;
        const double r2d = 57.2957795;
        Logger::info(str::format("VR: Yawwarp slot: t_ms=", int64_t(double(d.slotTime - g_lineT0) * 1e-6), " kind=", d.fresh ? "F" : d.warped ? "W" : "R",
          " seq=", d.shownSeq, " path=", d.path == 1 ? "host" : d.path == 0 ? "fsr1" : d.path == 2 ? "fsr3" : d.path == 3 ? "fsr1cols" : "none",
          " meant_ago_ms=", meantMs, " shown_ago_ms=", shownMs, " newest_ago_ms=", newestMs,
          " yaw_shown=", Y * r2d, " yaw_newest=", double(d.newest.yaw) * r2d, " rate_dps=", rate * r2d,
          " d_cur=", dCur * r2d, " d_shown=", dAlt * r2d, " applied=", (d.warped ? d.applied : 0.0) * r2d,
          " ideal=", ideal * r2d, " step_none=", step[0] * r2d, " step_cur=", step[1] * r2d, " step_shown=", step[2] * r2d, " step_real=", step[3] * r2d));
      }
    }

    prev.valid = true;
    prev.t = d.slotTime;
    prev.source = d.shown.source;
    std::memcpy(prev.D, D, sizeof(D));
  }


  void vrYawWarpCount(uint32_t kind, double turnDeg, double cpuMs, const char* why) {
    if (!g_on.load(std::memory_order_relaxed))
      return;

    if ((kind == 4 || kind == 5) && why)
      tellOnce(why);

    std::lock_guard<std::mutex> lock(g_statsMutex);

    switch (kind) {
      case 0: g_stats.repeat++; break;
      case 1:
        g_stats.warped++;
        g_stats.degSum += std::fabs(turnDeg);
        g_stats.degMost = std::max(g_stats.degMost, std::fabs(turnDeg));
        g_stats.cpuSum += cpuMs;
        g_stats.cpuMost = std::max(g_stats.cpuMost, cpuMs);
        g_stats.cpuN++;
        break;
      case 2: g_stats.noTurn++; break;
      case 3: g_stats.noDepth++; break;
      case 4: g_stats.other++; break;
      case 5: g_stats.notPlain++; break;
      default: break;
    }
  }


  void vrYawWarpStatsTick() {
    if (!g_on.load(std::memory_order_relaxed))
      return;

    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    Stats s;
    double secs = 0.0;
    {
      std::lock_guard<std::mutex> lock(g_statsMutex);

      if (!g_statsSince.QuadPart) {
        g_statsSince = now;
        return;
      }

      secs = double(now.QuadPart - g_statsSince.QuadPart) / double(freq.QuadPart);

      if (secs < 5.0)
        return;

      s = g_stats;
      g_stats = Stats();
      g_statsSince = now;
    }

    const double px = double(std::max<uint64_t>(s.px, 1));
    const double gpuAvg = s.gpuN ? s.gpuSum / double(s.gpuN) : 0.0;
    const double cpuAvg = s.cpuN ? s.cpuSum / double(s.cpuN) : 0.0;
    std::string why;
    {
      std::lock_guard<std::mutex> lock(g_offMutex);
      why = g_offWhy;
    }

    Logger::info(str::format("VR: Stats yawwarp: win=", secs, " slots_repeat=", s.repeat, " warped=", s.warped, " skipped_noturn=", s.noTurn,
      " skipped_nodepth=", s.noDepth, " skipped_other=", s.other, " skipped_path=", s.notPlain,
      " yaw_deg_avg=", s.warped ? s.degSum / double(s.warped) : 0.0, " yaw_deg_max=", s.degMost,
      " shift_px_avg=", s.warped ? s.shiftSum / double(s.warped) : 0.0,
      " near_pct=", 100.0 * double(s.nearPx) / px, " panel_pct=", 100.0 * double(s.panelPx) / px, " holes_pct=", 100.0 * double(s.holePx) / px,
      " edge_pct=", 100.0 * double(s.edgePx) / px, " gpu_ms=", gpuAvg, " gpu_ms_max=", s.gpuMost, " cpu_ms=", cpuAvg, " cpu_ms_max=", s.cpuMost,
      " frames_classified=", s.classified, " frames_unclassified=", s.unclassified, " no_panel_copy=", s.noPanelCopy,
      " src_car1=", s.source[1], " src_car3=", s.source[2], " src_stick=", s.source[3],
      " path=", [&s] {
        static const char* const Names[4] = { "fsr1", "host", "fsr3", "fsr1cols" };
        uint32_t most = 0;
        for (uint32_t k = 1; k < 4; k++)
          if (s.path[k] > s.path[most]) most = k;
        return s.path[most] ? Names[most] : "none";
      }(),
      " eyes_fsr1=", s.path[0], " eyes_host=", s.path[1], " eyes_fsr3=", s.path[2], " eyes_fsr1cols=", s.path[3], " eyes_lens_refused=", s.lensRefused,
      " state=", g_off.load() ? "OFF (" + why + ")" : g_pathOk.load() ? std::string("on") : std::string("waiting (SSW / frame gen on)")));

    // 10/12 (yawwarp2-1012): the depth the classify read, per eye (the world's, kept before / after the first-person pass; min/max over
    // the window, the centre of the picture's lower part last seen: a car's dashboard, the hands); -1 = none
    {
      std::string line = "VR: Stats yawwarp depth:";

      for (uint32_t e = 0; e < 2; e++) {
        const Stats::DepthDiag& d = s.depth[e];
        auto v = [] (float x, bool had) { return had ? x : -1.0f; };
        line += str::format(" | eye", e, " frames=", d.frames, " copies_before=", s.sceneBefore[e], " copies_after=", s.sceneAfter[e],
          " read_before=", d.before, " read_after=", d.after, " near_u=", d.nearU, " far_u=", d.farU, " dthresh=", d.dThresh,
          " min_before=", v(d.minA, d.before > 0), " max_before=", v(d.maxA, d.before > 0), " min_after=", v(d.minB, d.after > 0),
          " max_after=", v(d.maxB, d.after > 0), " below_pct=", d.px ? 100.0 * double(d.nearPx) / double(d.px) : 0.0,
          " centre_low_before=", v(d.centreA, d.before > 0), " centre_low_after=", v(d.centreB, d.after > 0));
      }

      Logger::info(line);
    }

    // 10/12 (yawwarp4-1012): the timing diagnosis
    {
      Timing t;
      {
        std::lock_guard<std::mutex> lock(g_timingMutex);
        t = g_timing;
        g_timing = Timing();
      }

      auto avg = [] (double sum, uint64_t n) { return n ? sum / double(n) : 0.0; };
      auto rules = [&] (const char* what, int which) {
        static const char* const Names[4] = { "none", "current", "shown", "real" };
        std::string out = str::format(" | ", what, ":");
        for (uint32_t k = 0; k < 4; k++) {
          const TimingRule& r = t.rule[k];
          out += str::format(" ", Names[k], "=", which == 0 ? avg(r.errSum, r.n) : which == 1 ? avg(r.errFreshSum, r.nFresh) : which == 2 ? avg(r.errRepSum, r.nRep)
            : double(r.back));
        }
        return out;
      };

      Logger::info(str::format("VR: Stats yawwarp timing: slots=", t.slots, " host_slots=", t.hostSlots, " turning=", t.turning, " fresh=", t.fresh,
        " fresh_late=", t.freshLate, " fresh_lag_ms=", avg(t.freshLagSum, t.fresh), " fresh_lag_ms_max=", t.freshLagMost,
        " repeat=", t.repeat, " warped=", t.warped, " repeat_since_meant_ms=", avg(t.repMeantSum, t.repeat), " repeat_since_shown_ms=", avg(t.repShownSum, t.repeat),
        " newest_ago_ms=", avg(t.newestAheadSum, t.newestN),
        rules("err_deg (|step - the vehicle's turn over the slot|, turning slots)", 0), rules("err_deg at new frames", 1), rules("err_deg at repeats", 2),
        rules("back (steps against the turn)", 3)));
    }

    // too slow: off for the session (never a stall for it)
    if (s.gpuN >= 20 && gpuAvg > 4.0)
      turnOff(str::format("the warp took ", gpuAvg, " ms of GPU on average over ", s.gpuN, " slots (over 4 ms)"));
    else if (s.cpuN >= 20 && cpuAvg > 4.0)
      turnOff(str::format("the warp's slot took ", cpuAvg, " ms of the fill thread on average over ", s.cpuN, " slots (over 4 ms)"));
  }

}
