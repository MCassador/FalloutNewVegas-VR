#pragma once

#include <cstdint>

#include <d3d9.h>

#include "vr_backend.h"

namespace dxvk {

  /**
   * 10/12 (yawwarp1012): d3d9.vrRepeatYawWarp, the depth-aware yaw compensation of the slots that show the last game frame again.
   *
   * With the game slower than the headset (5-40 % of the slots repeat the frame before), the runtime reprojects a repeated slot with the
   * head's pose only: a turn the game camera makes by itself (a car turning, the smooth turn of the stick, the chase camera behind the car)
   * is not in it, so the world stops for a slot and then jumps. d3d9.vrRideReproject turned the WHOLE old picture (the cabin, the car and
   * the hands slid too) and was rejected. This one turns only what is beyond a distance:
   *  - every submitted frame (game thread, OpenXR submitFrame): each eye classified at half size from the game's depth (resolved to its
   *    nearest sample after the eye was drawn) and from a copy of the eye taken before our panels were drawn into it (near / panel bits);
   *  - every shown frame (fill thread): its picture and classes kept;
   *  - a slot that repeats (fill thread): if the game camera turned since the shown frame was drawn (its yaw note + rate, predicted to the
   *    slot's display time), a new picture in the main swapchain: far pixels by the pure rotation's homography, near / panel pixels as
   *    they were, holes from the world's edge; the pose submitted the frame's own (the runtime still follows the head).
   * Off with SSW or the frame gen; off for the session by itself on any failure (logged).
   */
  struct VrYawNote {
    bool    valid  = false;
    uint8_t source = 0;      // 1 vehicle first person, 2 vehicle third person / chase, 3 the stick's smooth turn on foot
    float   yaw    = 0.0f;   // radians (game yaw, growing to the right)
    float   rate   = 0.0f;   // radians per second
  };

  /// Config (vr_system.cpp): logs 'VR: Repeat yaw warp ON/off (...)'
  void vrYawWarpConfigure(bool on, float nearM, float nearThirdM, float nearFootM, float mostDeg, float minDeg, bool flip);

  /// The key on and not turned off by itself
  bool vrYawWarpWanted();

  /// The turn left as it is (d3d9.vrRepeatYawWarpMinDeg) and the one taken as a jump (d3d9.vrRepeatYawWarpMostDeg), degrees
  float vrYawWarpMinDeg();
  float vrYawWarpMostDeg();

  /// The backend's path this slot: plain (no SSW, no frame gen); the D3D9 side copies nothing otherwise
  void vrYawWarpSetPathOk(bool plain);

  /// The turn configuration (smooth or snap), from the VR options
  void vrYawWarpSetSmoothTurn(bool smooth);

  /// The head look's stick turn this frame (radians, + right), called with every player update
  void vrYawWarpStickTurn(float turned);

  /// Once a game frame (renderer): the eyes' base yaw in a vehicle view, or the stick's on foot
  void vrYawWarpFrame(bool inGame, bool vehicleView, bool third, float forwardX, float forwardY, float dt);

  /// The newest frame's note (OpenXR submitFrame)
  VrYawNote vrYawWarpTakeNote();

  /// 10/12 (yawwarp4-1012): d3d9.vrRepeatYawWarpHost: the warp on frames the external upscaler's host drew (FSR 4); off: those slots
  /// repeated as before, the diagnosis still measured
  void vrYawWarpSetHost(bool on);
  bool vrYawWarpHostOn();
  /// The kept picture's path (0 FSR 1, 1 host, 2 FSR 3.1, 3 FSR 1 columns; ~0u none)
  uint32_t vrYawWarpKeptPath();

  /// 10/12 (yawwarp4-1012): one fill-thread slot for the timing diagnosis ('VR: Yawwarp slot' lines, 'VR: Stats yawwarp timing'); measure only
  struct VrYawSlotDiag {
    int64_t   slotTime = 0;        // this slot's display time (ns)
    int64_t   shownMeant = 0;      // the shown frame's own display time (the slot it was drawn for)
    int64_t   shownAt = 0;         // the slot it was first shown at
    int64_t   newestDisplay = 0;   // the newest submitted frame's display time
    uint64_t  shownSeq = 0;
    bool      fresh = false;       // a new game frame this slot
    bool      repeat = false;      // the last frame again (warped or not)
    bool      warped = false;
    double    applied = 0.0;       // the turn the warp applied (rad)
    VrYawNote shown, newest;
    uint32_t  path = ~0u;
  };
  void vrYawWarpSlotDiag(const VrYawSlotDiag& d);

  /// D3D9 side, around the game's first-person pass of an eye (vr_render_passes.cpp): the world's depth (MSAA resolved to the nearest
  /// sample) kept right before it (the game clears it there) and right after it (the arms and gun in it); the world camera's near/far
  void vrYawWarpSceneDepth(uint32_t eye, bool afterFirstPerson, float nearUnits, float farUnits);

  /// D3D9 side, after an eye was copied for the headset: the depth kept for this eye by vrYawWarpSceneDepth handed on (10/12
  /// yawwarp2-1012: no longer the depth bound here - log 0057: near_pct 0 always; that one is not the world's)
  /// 10/12 (yawwarp3-1012): \p path 0 FSR 1 / a plain copy (the depth over the picture's own lens), 1 the external upscaler's host
  /// (FSR 4), 2 the internal temporal upscaler (FSR 3.1), 3 FSR 1 over the eye's columns of a widened drawing; \p depthLens / \p pictureLens
  /// (tangents left right top bottom; null: the same lens) map the picture's pixels to the depth's
  void vrYawWarpCaptureEye(IDirect3DDevice9* device, uint32_t eye, uint32_t path, const float* depthLens, const float* pictureLens);

  /// D3D9 side, before vr_panel_compose draws into the eyes: the eyes copied as the game drew them
  void vrYawWarpBeforePanels(IDirect3DDevice9* device, IDirect3DTexture9* const eyes[VrEyeCount]);

  /// The backend's Vulkan device (nothing made until the first use)
  void vrYawWarpVkInit(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physical, VkDevice device);

  /// Game thread, OpenXR submitFrame (DXVK's queue locked), after the eyes' copy into ring slot \p slot was recorded into \p cmd
  /// (the game side's command buffer \p cmdIndex): the eyes classified into the slot's class pictures. False: none for this slot.
  bool vrYawWarpClassify(VkCommandBuffer cmd, uint32_t cmdIndex, uint32_t slot, const VrEyeImage eyes[VrEyeCount], const VrYawNote& note);

  /// The slot's frame has no class pictures (not classified this time)
  void vrYawWarpSlotNoClass(uint32_t slot);

  /// Fill thread: the shown frame's picture (ring slot \p slot, TRANSFER_SRC layout) and classes kept, recorded into \p cmd.
  /// False: the next repeats are not warped.
  bool vrYawWarpKeep(VkCommandBuffer cmd, uint32_t slot, VkImage ring0, VkImage ring1, VkFormat format, uint32_t width, uint32_t height);

  /// Fill thread: a repeated slot's pictures recorded into \p cmd (the fill side's command buffer \p cmdIndex) and copied into the main
  /// swapchain images \p dst (COLOR_ATTACHMENT layout, as the ring copy leaves them). \p turn is the game yaw since the shown frame
  /// (radians, + right). False: nothing recorded (the backend then leaves the slot empty: the pictures were acquired already).
  bool vrYawWarpRecord(VkCommandBuffer cmd, uint32_t cmdIndex, const VkImage dst[VrEyeCount], const VrEyeView views[VrEyeCount], float turn,
    uint8_t source);

  /// Fill thread: one slot's outcome for 'VR: Stats yawwarp' (0 repeat seen, 1 warped, 2 no turn, 3 no depth / classes, 4 refused: other;
  /// 5 the path not plain: SSW / frame gen). \p why for 4 and 5 (logged once per reason)
  void vrYawWarpCount(uint32_t kind, double turnDeg = 0.0, double cpuMs = 0.0, const char* why = nullptr);

  /// Fill thread: 'VR: Stats yawwarp' every 5 s
  void vrYawWarpStatsTick();

}
