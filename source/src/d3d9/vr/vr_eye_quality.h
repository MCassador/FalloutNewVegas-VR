#pragma once

#include <cstdint>

#include <vulkan/vulkan_core.h>

namespace dxvk {

  class Config;
  struct VrFgRequest;
  struct VrFdSlot;

  /**
   * \brief 08/12 (eyeq0812, d3d9.vrEyeQuality, True): per-eye picture quality of every picture SHOWN (READ ONLY: nothing shown changes).
   *
   * The user (Quest 3, 72 Hz, the game ~34 fps, Frame Gen fill + FSR 1 or FSR 4): only his LEFT eye trembles, is blurred and doubled;
   * framediag (64x64) and eyefault (stereo tiles) saw nothing left-only. Each new picture put in the swapchains (a real frame copied from the
   * ring, a generated pair before its release) is read per eye with blits into our own images and one copy into a host buffer the worker
   * reads when its marker shows (never waited for): the eye at 1024 px wide into a ring of the last 4 pictures (the photos), its central half
   * at 256x256 (the shift) and its centre at its own pixels, 256x256 (sharpness, doubled edges). Per eye, in the order shown: the shift
   * against the same eye's picture before (output px), its residual against the shift the two submitted poses predict, the 'mid' error
   * (where the picture lands against the line between its neighbours, by their display times: a generated picture off the path of the real
   * ones), the back-and-forth flips of that error, |shiftL - shiftR|, the sharpness and the doubled-edge score; by origin real / gen1 /
   * gen2 / genf (rep / held counted). 'VR: Stats eyeq' every 5 s; an AUTO MARK 'eyeq_left' / 'eyeq_right' when one eye is clearly worse
   * over the last ~72 pictures; on each user MARK and each eyeq AUTO MARK (1 per 10 s, 20 a session) PNG photos of both eyes for the newest
   * 3 pictures (1024 px wide) in <game>\fnvvr\eyeq\<session>\, written by their own thread. Format: fnv-re/perf-0512/STATS-FORMATO.md (eyeq0812).
   */

  /// d3d9.vrEyeQuality (True), d3d9.vrEyeQualityPhotos (True); called by vrFrameDiagConfigure
  void vrEyeQualityConfigure(const Config& config);
  bool vrEyeQualityOn();
  /// called by vrFrameDiagInit / vrFrameDiagShutdown (the backend's Vulkan device)
  void vrEyeQualityInit(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device, uint32_t queueFamily);
  void vrEyeQualityShutdown();

  /// the fill thread, just before vrEyeQualitySubmitReal: the shown real frame's lenses (angles left right up down, radians) and poses
  void vrEyeQualitySubmitLens(const float fov[2][4], const float pose[2][7]);
  /// the fill thread: the ring's two eyes copied into the swapchains (layout TRANSFER_SRC_OPTIMAL), in the copy's command buffer
  void vrEyeQualitySubmitReal(VkCommandBuffer cmd, VkImage left, VkImage right, uint32_t width, uint32_t height, VkFormat format);
  /// the fill thread (its lock held): a generated pair made (COLOR_ATTACHMENT_OPTIMAL, still acquired); our own command buffer on \p queue
  void vrEyeQualityGenPair(VkQueue queue, const VrFgRequest& request, bool readable);
  /// the fill thread: once per slot after xrEndFrame
  void vrEyeQualitySlot(const VrFdSlot& slot);
  /// the game's thread: the user's MARK #number was written (photos of the newest 3 pictures)
  void vrEyeQualityUserMark(uint32_t number);

}
