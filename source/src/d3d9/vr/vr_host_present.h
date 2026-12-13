#pragma once

// 08/12 (hostasync0812, d3d9.vrUpscalerHostAsync): the OpenXR fill thread's part of MODWVR's async way. His helper writes each eye
// straight into the headset's swapchain image and his presenter waits for the helper's fence on the GPU before handing it to the runtime
// (his game 0x10874d10, his helper 0x1400042b0 / 0x14000f360). Our swapchains belong to the runtime's Vulkan device, so the host cannot
// write them: the fill thread (its own queue) takes the newest frame whose host output it SEES done (a CPU check, never a GPU wait for
// the host) and here copies / composes that output into the ring picture the swapchain copy reads, with the frame's overlay set (our
// panels, lasers, the tunnel) over it, and gives the frame gen its picture (the output, before the panels).

#include <cstdint>
#include <string>

#include "../d3d9_include.h"
#include "../d3d9_interfaces.h"

namespace dxvk {

  struct VrHostPresentArgs {
    VkImage  hostOut[2]     = { };   // the host's outputs of the frame (GENERAL, owned by VK_QUEUE_FAMILY_EXTERNAL)
    VkImage  ring[2]        = { };   // the fill thread's ring pictures of the frame (left in TRANSFER_SRC_OPTIMAL)
    bool     ringWritten[2] = { };   // (their layout now: TRANSFER_SRC_OPTIMAL if written before, else UNDEFINED)
    VkImage  finalColour[2] = { };   // the frame gen's picture of the frame (GENERAL) or none
    uint32_t width = 0, height = 0;  // the eye's
    int32_t  overlaySet = -1;        // vr_panel_compose's set (-1: none)
    uint32_t cmdIndex = 0;           // the fill thread's command buffer (its own descriptor sets)
    // 08/12 (asyncfix0812, d3d9.vrUpscalerHostAsyncColour): the VR menu's colour of the frame (the same-frame way's colour pass): cool, saturation
    bool     colourOn  = false;
    float    colour[2] = { 0.0f, 1.0f };
  };

  /// Once, with the fill thread's own queue (its family = DXVK's): the compose pass made. False: the async way cannot be shown (why)
  bool vrHostPresentInit(VkDevice device, uint32_t family, uint32_t cmdCount, const VkPhysicalDeviceMemoryProperties& memory, std::string& why);

  /// Recorded into the fill thread's command buffer: the outputs acquired, copied into the frame gen's picture, copied (no overlay) or
  /// composed (overlays) into the ring, given back to the host. how: 1 copied, 2 composed, 3 composed for the colour only (no overlays),
  /// 4 copied without the colour asked (its compose not possible). False: nothing usable recorded (why)
  bool vrHostPresentRecord(VkCommandBuffer cmd, const VrHostPresentArgs& args, uint32_t& how, std::string& why);

}
