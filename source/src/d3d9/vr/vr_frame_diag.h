#pragma once

#include <cstdint>

#include <vulkan/vulkan_core.h>

#include "vr_slot_motion.h"

namespace dxvk {

  class Config;
  struct VrFgRequest;

  /**
   * \brief 08/12 (framediag0812, d3d9.vrFrameDiag, True): a frame recorder for every headset slot (READ ONLY: nothing shown, no pacing,
   *    pose, label or picture changes).
   *
   * The user: "coloque todos os logs possiveis para pegar todo tipo de frame e de bug na imagem". Each slot the OpenXR fill thread sent is
   * kept in a ring (origin, mode, times, poses, the game camera, panels, CPU / GPU times); each NEW picture sent (a real frame copied from the
   * ring, a generated pair before its release) is reduced on the GPU to a 64x64 thumbnail per eye (blits, our own images, a host-visible
   * buffer read back by a worker thread, never waited for). The worker runs cheap image detectors (blink, black, empty, back-and-forth,
   * blur, ghost, eyes apart) and, on a hit or an fg_jolt / slot_jolt, writes the 12 slots before and the 6 after ('VR: FrameDiag EVENT'),
   * the thumbnails as PNG (d3d9.vrFrameDiagDump), and every 5 s 'VR: Stats framediag'. Format: fnv-re/perf-0512/STATS-FORMATO.md (framediag0812).
   */
  enum class VrFdOrigin : uint8_t { None = 0, Real = 1, Gen1 = 2, Gen2 = 3, GenForward = 4, Repeat = 5, Held = 6 };
  enum class VrFdMode : uint8_t { Plain = 0, Ssw = 1, Fg36 = 2, Grid3 = 3, Menu = 4, Fill = 5 };   // (08/12 fgmodwvr0812: Fill = the frame gen's MODWVR fill mode)

  /// One slot as the fill thread sent it (filled at the end of fillSlot)
  struct VrFdSlot {
    uint64_t   slot = 0;            // the game's slot count (mySlot)
    int64_t    displayNs = 0;       // this slot's display time (XrTime)
    int64_t    periodNs = 0;
    int64_t    drawnForNs = 0;      // the shown real picture's own display time (a copied frame's, else the swapchain's last)
    int64_t    tookQpc = 0;         // a copied frame: when the game took its slot (its poses read just after); 0 otherwise
    int64_t    slotQpc = 0;         // this slot's xrWaitFrame return
    VrFdOrigin origin = VrFdOrigin::None;
    VrFdMode   mode = VrFdMode::Plain;
    bool       fgOn = false, copied = false, late = false, menu = false, show = false;
    uint32_t   depth = 0;           // a copied frame: slots from its begin to this one
    uint64_t   skipped = 0;         // a copied frame: newer frames passed over before it
    float      sent[2][7] = { };    // the poses submitted (XrPosef: orientation x y z w, position x y z)
    float      image[2][7] = { };   // the shown real picture's own poses (a generated pair's are taken from its request)
    VrSlotCam  cam;                 // the shown real frame's camera (the path without our frame gen)
    double     rideTurnDeg = 0.0, genDtMs = 0.0, cpuMs = 0.0, waitMs = 0.0;
  };

  /// d3d9.vrFrameDiag / d3d9.vrFrameDiagDump (read with the backend's options; writes the start line)
  void vrFrameDiagConfigure(const Config& config);
  bool vrFrameDiagOn();

  /// After the backend's Vulkan functions are loaded (its device and queue family): our images, buffer, queries, worker
  void vrFrameDiagInit(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device, uint32_t queueFamily);
  /// After the backend's GPU work is done (its timeline B reached): our resources freed, the worker stopped
  void vrFrameDiagShutdown();

  /// Fill thread, the copy into the swapchains: the ring's two eyes (layout TRANSFER_SRC_OPTIMAL) thumbnailed in the same command buffer
  void vrFrameDiagRecordReal(VkCommandBuffer cmd, VkImage left, VkImage right, uint32_t width, uint32_t height, VkFormat format);
  /// Fill thread, a generated pair made (its swapchain pictures still acquired, layout COLOR_ATTACHMENT_OPTIMAL), the queue usable:
  /// thumbnailed in our own command buffer on \p queue (after the generator's, before the release)
  void vrFrameDiagGenPair(VkQueue queue, const VrFgRequest& request);
  /// The generated swapchains made without TRANSFER_SRC (the runtime refused it): no generated thumbnails
  void vrFrameDiagGenReadable(bool readable);

  /// Fill thread, once per slot after xrEndFrame
  void vrFrameDiagSlot(const VrFdSlot& slot);

  /// Fill thread: an fg_jolt / slot_jolt was just written for this slot (an event around it)
  void vrFrameDiagTrigger(const char* why);

  /// vr_framegen.cpp: the game camera the last slot presented with our frame gen (false: none)
  bool vrFrameGenPresentedCam(float position[3], float& yaw, uint32_t& bucket);

}
