// 08/12 (hostasync0812): see vr_host_present.h

#include <mutex>
#include <vector>

#include "vr_host_present.h"
#include "vr_panel_compose.h"
#include "framegen/fg_cshostcompose.h"

#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  namespace {

    struct {
      PFN_vkGetDeviceProcAddr          getDeviceProcAddr = nullptr;
#define HP_FN(name) PFN_vk##name name = nullptr;
      HP_FN(CreateDescriptorSetLayout) HP_FN(CreatePipelineLayout) HP_FN(CreateShaderModule) HP_FN(DestroyShaderModule)
      HP_FN(CreateComputePipelines) HP_FN(CreateDescriptorPool) HP_FN(AllocateDescriptorSets) HP_FN(UpdateDescriptorSets)
      HP_FN(CreateImage) HP_FN(GetImageMemoryRequirements) HP_FN(AllocateMemory) HP_FN(BindImageMemory) HP_FN(CreateImageView)
      HP_FN(CmdPipelineBarrier) HP_FN(CmdCopyImage) HP_FN(CmdBindPipeline) HP_FN(CmdBindDescriptorSets) HP_FN(CmdDispatch)
      HP_FN(CmdClearColorImage) HP_FN(CmdPushConstants)
#undef HP_FN
    } hp;

    enum : uint32_t { BindSrc = 10, BindHead = 11, BindOther = 12, BindOut = 20 };

    VkDevice              g_device = VK_NULL_HANDLE;
    uint32_t              g_family = 0;
    uint32_t              g_cmdCount = 0;
    VkPhysicalDeviceMemoryProperties g_memory = { };
    VkDescriptorSetLayout g_setLayout = VK_NULL_HANDLE;
    VkPipelineLayout      g_pipeLayout = VK_NULL_HANDLE;
    VkPipeline            g_pipe = VK_NULL_HANDLE;
    VkDescriptorPool      g_pool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> g_sets;   // [cmd][eye][pass] (08/12 asyncfix0812: pass 1 = the frame gen's picture with the colour)
    bool                  g_ready = false;

    struct Img { VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; uint32_t w = 0, h = 0; };
    Img                   g_dummy;            // 1x1, transparent: an overlay that is not there
    bool                  g_dummyCleared = false;
    Img                   g_out[2];           // R32_UINT, the eye's size
    bool                  g_outBad = false;

    struct ViewEntry { VkImage image; VkFormat format; VkImageView view; };
    std::vector<ViewEntry> g_views;           // (the host's outputs and the overlays: a fixed few pictures a session; never destroyed)
    bool                  g_viewsFull = false;

    template <typename T>
    bool load(T& fn, const char* name) {
      fn = reinterpret_cast<T>(hp.getDeviceProcAddr(g_device, name));
      return fn != nullptr;
    }

    uint32_t memoryType(uint32_t bits, VkMemoryPropertyFlags flags) {
      for (uint32_t i = 0; i < g_memory.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (g_memory.memoryTypes[i].propertyFlags & flags) == flags)
          return i;
      }
      return UINT32_MAX;
    }

    bool makeImage(Img& img, VkFormat format, uint32_t w, uint32_t h, VkImageUsageFlags usage) {
      VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
      info.imageType = VK_IMAGE_TYPE_2D;
      info.format = format;
      info.extent = { w, h, 1 };
      info.mipLevels = 1;
      info.arrayLayers = 1;
      info.samples = VK_SAMPLE_COUNT_1_BIT;
      info.tiling = VK_IMAGE_TILING_OPTIMAL;
      info.usage = usage;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

      if (hp.CreateImage(g_device, &info, nullptr, &img.image) != VK_SUCCESS)
        return false;

      VkMemoryRequirements req = { };
      hp.GetImageMemoryRequirements(g_device, img.image, &req);
      VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      alloc.allocationSize = req.size;
      alloc.memoryTypeIndex = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

      if (alloc.memoryTypeIndex == UINT32_MAX || hp.AllocateMemory(g_device, &alloc, nullptr, &img.memory) != VK_SUCCESS
       || hp.BindImageMemory(g_device, img.image, img.memory, 0) != VK_SUCCESS)
        return false;

      VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
      view.image = img.image;
      view.viewType = VK_IMAGE_VIEW_TYPE_2D;
      view.format = format;
      view.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

      if (hp.CreateImageView(g_device, &view, nullptr, &img.view) != VK_SUCCESS)
        return false;

      img.w = w;
      img.h = h;
      return true;
    }

    VkImageView viewOf(VkImage image, VkFormat format) {
      for (const ViewEntry& v : g_views) {
        if (v.image == image && v.format == format)
          return v.view;
      }

      if (g_views.size() >= 64) {
        g_viewsFull = true;
        return VK_NULL_HANDLE;
      }

      VkImageViewCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
      info.image = image;
      info.viewType = VK_IMAGE_VIEW_TYPE_2D;
      info.format = format;
      info.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
      VkImageView view = VK_NULL_HANDLE;

      if (hp.CreateImageView(g_device, &info, nullptr, &view) != VK_SUCCESS)
        return VK_NULL_HANDLE;

      g_views.push_back({ image, format, view });
      return view;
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
      hp.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    const VkAccessFlags AnyRead  = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_MEMORY_READ_BIT;
    const VkAccessFlags AnyWrite = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_MEMORY_WRITE_BIT;

    void copy(VkCommandBuffer cmd, VkImage src, VkImageLayout srcLayout, VkImage dst, uint32_t w, uint32_t h) {
      VkImageCopy region = { };
      region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      region.extent = { w, h, 1 };
      hp.CmdCopyImage(cmd, src, srcLayout, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }

  }


  bool vrHostPresentInit(VkDevice device, uint32_t family, uint32_t cmdCount, const VkPhysicalDeviceMemoryProperties& memory, std::string& why) {
    if (g_ready)
      return true;

    g_device = device;
    g_family = family;
    g_cmdCount = cmdCount;
    g_memory = memory;
    HMODULE loader = GetModuleHandleA("vulkan-1.dll");
    hp.getDeviceProcAddr = loader ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(reinterpret_cast<void*>(GetProcAddress(loader, "vkGetDeviceProcAddr"))) : nullptr;

    if (!hp.getDeviceProcAddr || !device) {
      why = "the Vulkan loader is not reachable";
      return false;
    }

    bool ok = true;
#define HP_LOAD(name) ok = load(hp.name, "vk" #name) && ok;
    HP_LOAD(CreateDescriptorSetLayout) HP_LOAD(CreatePipelineLayout) HP_LOAD(CreateShaderModule) HP_LOAD(DestroyShaderModule)
    HP_LOAD(CreateComputePipelines) HP_LOAD(CreateDescriptorPool) HP_LOAD(AllocateDescriptorSets) HP_LOAD(UpdateDescriptorSets)
    HP_LOAD(CreateImage) HP_LOAD(GetImageMemoryRequirements) HP_LOAD(AllocateMemory) HP_LOAD(BindImageMemory) HP_LOAD(CreateImageView)
    HP_LOAD(CmdPipelineBarrier) HP_LOAD(CmdCopyImage) HP_LOAD(CmdBindPipeline) HP_LOAD(CmdBindDescriptorSets) HP_LOAD(CmdDispatch)
    HP_LOAD(CmdClearColorImage) HP_LOAD(CmdPushConstants)
#undef HP_LOAD

    if (!ok) {
      why = "a Vulkan function is missing";
      return false;
    }

    VkDescriptorSetLayoutBinding bindings[4] = {
      { BindSrc,   VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
      { BindHead,  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
      { BindOther, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
      { BindOut,   VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr } };
    VkDescriptorSetLayoutCreateInfo setInfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    setInfo.bindingCount = 4;
    setInfo.pBindings = bindings;
    VkPipelineLayoutCreateInfo layoutInfo = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &g_setLayout;
    // 08/12 (asyncfix0812): the colour (cool, saturation, on) as push constants of the compose
    VkPushConstantRange pushRange = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 16 };
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;

    if (hp.CreateDescriptorSetLayout(device, &setInfo, nullptr, &g_setLayout) != VK_SUCCESS
     || hp.CreatePipelineLayout(device, &layoutInfo, nullptr, &g_pipeLayout) != VK_SUCCESS) {
      why = "no descriptor set / pipeline layout";
      return false;
    }

    VkShaderModuleCreateInfo shader = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    shader.codeSize = sizeof(fg_cshostcompose);
    shader.pCode = fg_cshostcompose;
    VkShaderModule module = VK_NULL_HANDLE;

    if (hp.CreateShaderModule(device, &shader, nullptr, &module) != VK_SUCCESS) {
      why = "the compose shader could not be made";
      return false;
    }

    VkComputePipelineCreateInfo pipe = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    pipe.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipe.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipe.stage.module = module;
    pipe.stage.pName = "main";
    pipe.layout = g_pipeLayout;
    VkResult pr = hp.CreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipe, nullptr, &g_pipe);
    hp.DestroyShaderModule(device, module, nullptr);

    if (pr != VK_SUCCESS) {
      why = str::format("the compose pipeline could not be made (", int(pr), ")");
      return false;
    }

    const uint32_t sets = cmdCount * 4;   // (08/12 asyncfix0812: x2, the frame gen's picture composed with the colour)
    VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, sets * 3 }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, sets } };
    VkDescriptorPoolCreateInfo poolInfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    poolInfo.maxSets = sets;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = sizes;

    if (hp.CreateDescriptorPool(device, &poolInfo, nullptr, &g_pool) != VK_SUCCESS) {
      why = "no descriptor pool";
      return false;
    }

    g_sets.resize(sets);
    std::vector<VkDescriptorSetLayout> layouts(sets, g_setLayout);
    VkDescriptorSetAllocateInfo alloc = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    alloc.descriptorPool = g_pool;
    alloc.descriptorSetCount = sets;
    alloc.pSetLayouts = layouts.data();

    if (hp.AllocateDescriptorSets(device, &alloc, g_sets.data()) != VK_SUCCESS) {
      why = "no descriptor sets";
      return false;
    }

    if (!makeImage(g_dummy, VK_FORMAT_B8G8R8A8_UNORM, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
      why = "no stand-in overlay picture";
      return false;
    }

    g_ready = true;
    Logger::info(str::format("VR: Upscaler host async (hostasync0812): the OpenXR fill thread's compose pass ready (the host's output + the overlay set -> the ring, ",
      sets, " descriptor sets, queue family ", family, ")"));
    return true;
  }


  bool vrHostPresentRecord(VkCommandBuffer cmd, const VrHostPresentArgs& a, uint32_t& how, std::string& why) {
    how = 0;

    if (!g_ready) {
      why = "the compose pass is not made";
      return false;
    }

    if (!a.hostOut[0] || !a.hostOut[1] || !a.ring[0] || !a.ring[1] || !a.width || !a.height) {
      why = "no pictures";
      return false;
    }

    // the overlays of the frame (vr_panel_compose's set, drawn with the frame's own views: pixel for pixel)
    VrComposeOverlay ov;
    bool overlays = a.overlaySet >= 0 && vrComposeOverlayGet(a.overlaySet, ov) && ov.format != VK_FORMAT_UNDEFINED
      && (ov.head[0] || ov.head[1] || ov.other[0] || ov.other[1]);
    // 08/12 (asyncfix0812, d3d9.vrUpscalerHostAsyncColour): the VR menu's colour drawn here too (the same-frame way's pass is on the eye)
    const bool colourOn = a.colourOn;
    bool compose = overlays || colourOn;
    VkImageView srcView[2] = { }, headView[2] = { }, otherView[2] = { };

    if (compose) {
      for (uint32_t i = 0; i < 2 && compose; i++) {
        srcView[i] = viewOf(a.hostOut[i], VK_FORMAT_B8G8R8A8_UNORM);
        headView[i] = overlays && ov.head[i] && ov.headLayout[i] != VK_IMAGE_LAYOUT_UNDEFINED ? viewOf(ov.head[i], ov.format) : g_dummy.view;
        otherView[i] = overlays && ov.other[i] && ov.otherLayout[i] != VK_IMAGE_LAYOUT_UNDEFINED ? viewOf(ov.other[i], ov.format) : g_dummy.view;
        compose = srcView[i] && headView[i] && otherView[i];
      }

      if (compose && !g_outBad && (g_out[0].w != a.width || g_out[0].h != a.height)) {
        // (made once at the eye's size; a new size leaves the old pictures behind: a ring re-made, rare)
        for (uint32_t i = 0; i < 2 && !g_outBad; i++)
          g_outBad = !makeImage(g_out[i], VK_FORMAT_R32_UINT, a.width, a.height, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        if (g_outBad)
          Logger::warn("VR: Upscaler host async (hostasync0812): the compose pictures could not be made: the panels (and the menu's colour) are left out of the host's frames");
      }

      compose = compose && !g_outBad;
      overlays = overlays && compose;
    }

    const bool colourNow = colourOn && compose;

    // 1) the host's outputs to us (from VK_QUEUE_FAMILY_EXTERNAL; kept in GENERAL: copied from and read as textures)
    for (uint32_t i = 0; i < 2; i++)
      barrier(cmd, a.hostOut[i], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_EXTERNAL, g_family, 0, AnyRead);

    if (compose && !g_dummyCleared) {
      barrier(cmd, g_dummy.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
      VkClearColorValue none = { };
      VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
      hp.CmdClearColorImage(cmd, g_dummy.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &none, 1, &range);
      barrier(cmd, g_dummy.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
      g_dummyCleared = true;
    }

    // one compose of eye i into g_out[i] (the host's output, the colour when on, the overlays given), then copied into dst (left TRANSFER_SRC)
    auto composeInto = [&] (uint32_t i, uint32_t pass, VkImageView head, VkImageView other, VkImage dst, VkImageLayout dstFrom, VkImageLayout dstTo) {
      VkDescriptorSet set = g_sets[((a.cmdIndex % g_cmdCount) * 2 + i) * 2 + pass];   // (its command buffer's earlier use is done: beginCmdB waited its fence)
      VkDescriptorImageInfo img[4] = {
        { VK_NULL_HANDLE, srcView[i], VK_IMAGE_LAYOUT_GENERAL }, { VK_NULL_HANDLE, head, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, other, VK_IMAGE_LAYOUT_GENERAL }, { VK_NULL_HANDLE, g_out[i].view, VK_IMAGE_LAYOUT_GENERAL } };
      const uint32_t binds[4] = { BindSrc, BindHead, BindOther, BindOut };
      VkWriteDescriptorSet w[4] = { };

      for (uint32_t k = 0; k < 4; k++) {
        w[k] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        w[k].dstSet = set;
        w[k].dstBinding = binds[k];
        w[k].descriptorCount = 1;
        w[k].descriptorType = k == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        w[k].pImageInfo = &img[k];
      }

      hp.UpdateDescriptorSets(g_device, 4, w, 0, nullptr);
      const float push[4] = { a.colour[0], a.colour[1], colourNow ? 1.0f : 0.0f, 0.0f };
      barrier(cmd, g_out[i].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        AnyRead, VK_ACCESS_SHADER_WRITE_BIT);
      hp.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeLayout, 0, 1, &set, 0, nullptr);
      hp.CmdPushConstants(cmd, g_pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
      hp.CmdDispatch(cmd, (a.width + 7) / 8, (a.height + 7) / 8, 1);
      barrier(cmd, g_out[i].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
      barrier(cmd, dst, dstFrom, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, AnyRead | AnyWrite, VK_ACCESS_TRANSFER_WRITE_BIT);
      copy(cmd, g_out[i].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, a.width, a.height);
      barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, dstTo, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        VK_ACCESS_TRANSFER_WRITE_BIT, dstTo == VK_IMAGE_LAYOUT_GENERAL ? AnyRead : VK_ACCESS_TRANSFER_READ_BIT);
    };

    if (compose)
      hp.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipe);

    // 2) the frame gen's picture: the output as it is (the eye before our panels); 08/12 (asyncfix0812): with the menu's colour when on,
    // as the same-frame way's eye has it (its colour pass is on the eye, the frame gen's picture copied from it)
    for (uint32_t i = 0; i < 2; i++) {
      if (!a.finalColour[i])
        continue;
      if (colourNow) {
        composeInto(i, 1, g_dummy.view, g_dummy.view, a.finalColour[i], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
        continue;
      }
      barrier(cmd, a.finalColour[i], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        AnyRead | AnyWrite, VK_ACCESS_TRANSFER_WRITE_BIT);
      copy(cmd, a.hostOut[i], VK_IMAGE_LAYOUT_GENERAL, a.finalColour[i], a.width, a.height);
      barrier(cmd, a.finalColour[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        VK_ACCESS_TRANSFER_WRITE_BIT, AnyRead);
    }

    // 3) the ring: a copy, or the compose with the overlays (and / or the colour)
    if (compose) {
      // the overlays (DXVK's pictures, drawn before the frame's copy on the game's queue, which this frame waited for) read in GENERAL, put back after
      auto overlayLayouts = [&] (bool toGeneral) {
        for (uint32_t i = 0; i < 2 && overlays; i++) {
          const VkImage img[2] = { headView[i] != g_dummy.view ? ov.head[i] : VK_NULL_HANDLE, otherView[i] != g_dummy.view ? ov.other[i] : VK_NULL_HANDLE };
          const VkImageLayout lay[2] = { ov.headLayout[i], ov.otherLayout[i] };

          for (uint32_t k = 0; k < 2; k++) {
            if (img[k] && lay[k] != VK_IMAGE_LAYOUT_GENERAL)
              barrier(cmd, img[k], toGeneral ? lay[k] : VK_IMAGE_LAYOUT_GENERAL, toGeneral ? VK_IMAGE_LAYOUT_GENERAL : lay[k], VK_QUEUE_FAMILY_IGNORED,
                VK_QUEUE_FAMILY_IGNORED, AnyWrite, AnyRead | AnyWrite);
          }
        }
      };
      overlayLayouts(true);

      for (uint32_t i = 0; i < 2; i++)
        composeInto(i, 0, headView[i], otherView[i], a.ring[i], a.ringWritten[i] ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

      overlayLayouts(false);
      how = overlays ? 2 : 3;
    } else {
      for (uint32_t i = 0; i < 2; i++) {
        barrier(cmd, a.ring[i], a.ringWritten[i] ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, AnyRead, VK_ACCESS_TRANSFER_WRITE_BIT);
        copy(cmd, a.hostOut[i], VK_IMAGE_LAYOUT_GENERAL, a.ring[i], a.width, a.height);
        barrier(cmd, a.ring[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
          VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
      }

      how = colourOn ? 4 : 1;   // (4: the colour asked but its compose not possible: shown without it)
    }

    // 4) the outputs given back to the host (VK_QUEUE_FAMILY_EXTERNAL, GENERAL)
    for (uint32_t i = 0; i < 2; i++)
      barrier(cmd, a.hostOut[i], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, g_family, VK_QUEUE_FAMILY_EXTERNAL, AnyRead, 0);

    if (g_viewsFull) {
      g_viewsFull = false;
      Logger::warn("VR: Upscaler host async (hostasync0812): over 64 pictures seen for the compose: a frame shown without its panels");
    }

    return true;
  }

}
