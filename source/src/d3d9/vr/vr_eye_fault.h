#pragma once

#include <cstdint>

#include <vulkan/vulkan_core.h>

namespace dxvk {

  class Config;
  struct VrFgRequest;
  struct VrFdSlot;

  /**
   * \brief 08/12 (eyefault0812, d3d9.vrEyeFaultDetect): the automatic "wrong eye" recorder (READ ONLY: nothing shown changes).
   *
   * The user: the RIGHT eye "estranho / frames errados" at moments (Frame Gen fill + the external FSR 4 host, Fov Render 65, objmv), and he
   * does not want to press MARK. Each eye is reduced on the GPU to 256x256 (blits into our own images, a host buffer read by a worker,
   * never waited for) at four places of the pipeline:
   *   game   - the eye as the game drew it, before the external upscaler (vr_fsr2.cpp, DXVK's queue)
   *   host   - the external upscaler's output (the same-frame way only; the async way's output is read in 'submit')
   *   submit - the real frame as copied into the headset's swapchains (vr_frame_diag.cpp's hook, the OpenXR fill thread)
   *   gen    - a generated pair before its release (the same)
   * The worker checks each pair: (1) STEREO: both eyes resampled into one grid of directions (each eye's own lens and rotation) and each
   * textured 8x8 tile of the right eye searched for in the left one (rows -2..+2, columns of sound disparity, objects a few cm from the eyes
   * searched apart): a sound pair matches on its row at a column >= 0 (vr_eye_fault_core.h, tested on the recorder's real thumbnails);
   * (2) each eye against the stage before for the same frame (one eye changed by a stage = that stage broke that eye; the two eyes best
   * matching different frames = a stale eye); (3) each eye against its own picture before. A fault writes 'VR: Event eyefault #N' with the
   * first stage where it shows and the eye, the slots round it, PNGs of both eyes per stage (<game>\fnvvr\eyefault\<session>), and an
   * AUTO MARK. 'VR: Stats eyefault' every 5 s. Format: fnv-re/perf-0512/STATS-FORMATO.md (eyefault0812).
   */

  /// d3d9.vrEyeFaultDetect (False), d3d9.vrEyeFaultDump (True), d3d9.vrAutoMark (True); called by vrFrameDiagConfigure
  void vrEyeFaultConfigure(const Config& config);
  bool vrEyeFaultOn();
  /// called by vrFrameDiagInit / vrFrameDiagShutdown (the backend's Vulkan device = DXVK's)
  void vrEyeFaultInit(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physicalDevice, VkDevice device, uint32_t queueFamily);
  void vrEyeFaultShutdown();

  /// what vr_fsr2.cpp knows of an eye it gives the external upscaler
  struct VrEfGameEye {
    float    lens[4] = { };       // the picture's tangents left right top bottom
    float    jitter[2] = { };     // the jitter told the upscaler (render px)
    uint32_t window[4] = { };     // the upscaled window (render px; [2] 0 = the whole eye)
    uint32_t renderW = 0, renderH = 0, outW = 0, outH = 0;
    bool     reset = false, async = false;
    uint32_t samples = 1;         // the picture's samples (a multisampled one is not read)
  };

  /// vr_fsr2.cpp, DXVK's queue (the game's thread): the eye's colour as drawn, before the external upscaler (recorded at the end of `cmd`;
  /// the picture left in `layout`)
  void vrEyeFaultGame(uint32_t eye, VkCommandBuffer cmd, VkImage image, VkImageLayout layout, VkFormat format, uint32_t width, uint32_t height, const VrEfGameEye& info);
  /// vr_fsr2.cpp: the external upscaler's output for that eye (the same-frame way), in GENERAL
  void vrEyeFaultHost(uint32_t eye, VkCommandBuffer cmd, VkImage image, VkImageLayout layout, VkFormat format, uint32_t width, uint32_t height);

  /// vr_frame_diag.cpp (the fill thread): the ring's two eyes copied into the swapchains (layout TRANSFER_SRC_OPTIMAL)
  void vrEyeFaultSubmitReal(VkCommandBuffer cmd, VkImage left, VkImage right, uint32_t width, uint32_t height, VkFormat format);
  /// 08/12 (asyncfix0812): the fill thread, just before vrEyeFaultSubmitReal: the shown real frame's lenses (fov angles left right up down,
  /// radians) and poses (x y z w, then the position) for its stereo check (log 0016: 'no_lens_submit' = every pair - the game stage never
  /// ran and no pair was generated, so the check had no lens)
  void vrEyeFaultSubmitLens(const float fov[2][4], const float pose[2][7]);
  /// vr_frame_diag.cpp (the fill thread, its lock held): a generated pair made (COLOR_ATTACHMENT_OPTIMAL, still acquired)
  void vrEyeFaultGenPair(VkQueue queue, const VrFgRequest& request, bool readable);
  /// vr_frame_diag.cpp (the fill thread): once per slot after xrEndFrame
  void vrEyeFaultSlot(const VrFdSlot& slot);

  /// Any thread: a strong detector fired (eyefault, fg_jolt, slot_jolt, blink): 'VR: ===== AUTO MARK #N (reason) at hh:mm:ss.mmm ====='
  /// (at most 1 per 5 s, 300 a session; d3d9.vrAutoMark)
  void vrEyeFaultAutoMark(const char* reason);

}
