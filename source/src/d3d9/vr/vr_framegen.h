#pragma once

#include <cstdint>
#include <string>

#include "../d3d9_include.h"
#include "vr_backend.h"
#include "vr_game_camera.h"
#include "vr_game_space.h"

namespace dxvk {

  /**
   * \brief 01/12 (MODWVR 1.2's "Frame Gen", stage L3, fnv-re/modwvr12-framegen.md): his depth-based forward reprojection run on our Vulkan
   *    device for the frames our OpenXR layer puts in between OpenComposite's (vr_body_tracking.cpp, d3d9.vrFrameGenLayerGenerate).
   *
   * His four passes (csKey, csDisp, psGen, the final warp genblit), compiled from his HLSL text (framegen\*.hlsl, glslang's HLSL front end,
   * framegen\build_shaders.sh), in his order with his constant block. The renderer hands in each eye as it is finished (its picture, the
   * game's depth, the camera it was drawn with); the layer asks for the two generated eyes for a new display time with the headset's new
   * views. The camera's whole motion is in the new camera: the headset's (from the runtime) and the game camera's own (walking, the stick's
   * turn, a car, an aircraft: its speed and turn rate from the last two finished frames, carried on to the new display time).
   */
  enum class VrFgSituation : uint32_t { OnFoot = 0, Car1st = 1, Car3rd = 2, Aircraft = 3, Count = 4 };

  struct VrFgEyeCapture {
    VrGameCameraState camera = { };   // the eye's camera as drawn (the game's world)
    VrGameCameraPose  base   = { };   // the game's own camera, before the headset
    VrFgSituation     situation = VrFgSituation::OnFoot;
    bool              gameplay  = true;   // false: a menu, a load, a cut
    // 07/12 (fgveic0712; user: "the frame gen is very bad in third person ... shaking in the vehicles"): in a vehicle's third-person view
    // the vehicle the camera follows (a point at its middle, its heading) and a vertical cylinder round it (m): its pixels move with the
    // vehicle in a generated frame, not as the still world (d3d9.vrFrameGenFollowVehicle)
    bool              follow = false;
    VrGameCameraPose  followSeat = { };
    float             followRadius = 0.0f, followBelow = 0.0f, followAbove = 0.0f;
    // 08/12 (fgfsr4-0812, d3d9.vrFrameGenTemporalLens): the temporal upscaler drew this eye (lensWanted) and its lenses as tangents left right
    // top bottom (lensSet): the game's whole drawing without the jitter (the depth's), what the picture covers, the eye's own frustum
    bool              lensWanted = false, lensSet = false;
    float             lens[4] = { }, colourLens[4] = { }, eyeLens[4] = { };
    bool              fsr1Columns = false;   // 08/12 (asyncfix0812): FSR 1 drew the eye's own columns that frame (the lenses set alike)
  };

  /// At the end of an eye (its picture finished in \p eyeSurface): the picture and the game's depth copied, the camera kept
  void vrFrameGenCapture(IDirect3DDevice9* device, uint32_t eye, IDirect3DSurface9* eyeSurface, const VrFgEyeCapture& info);

  struct VrFgView {
    float orientation[4] = { 0.0f, 0.0f, 0.0f, 1.0f };   // x y z w (OpenXR)
    float position[3]    = { };
    float fov[4]         = { };   // angle left, right, up, down (radians)
  };

  struct VrFgRequest {
    VrFgView oldViews[2];
    VrFgView newViews[2];
    int64_t  dtNs = 0;            // the new display time less the finished frame's
    VkImage  targets[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    VkFormat targetFormat = VK_FORMAT_UNDEFINED;
    uint32_t targetWidth = 0, targetHeight = 0;
    uint64_t frame = 0;           // 01/12 (X2): the captured frame to generate from (vrFrameGenCompleteFrame when it was shown); 0: the newest
    uint64_t waitValue = 0;       // 02/12: with vrFrameGenSetQueue: the wait semaphore's value to wait for, the signal's to set (0: none)
    uint64_t signalValue = 0;
    // 08/12 (fgmath0812, measure only): the slot's display time, the display time the frame was drawn for, which generated slot
    // (1 / 2 = +1 / +2 after the game's slot; 0 = other, a late frame carried forward) - 'VR: Stats fg_err'
    int64_t  displayNs = 0;
    int64_t  fromNs = 0;
    uint32_t phase = 0;
    // 08/12 (fgmodwvr0812, d3d9.vrFrameGenHandCapsules; MODWVR's h0/h1 + capA/capB): each controller's grip at the shown frame's display time
    // (oldGrip), at the generated slot's (newGrip) and its aim at the shown frame's (oldAim, the capsule's axis), stage space; hands[h] false = none
    bool     hands[2] = { false, false };
    VrFgView oldGrip[2], newGrip[2], oldAim[2];
    // 09/12 (fgmath0912, d3d9.vrFrameGenFillMotion): MODWVR's player motion (0x10897d90: ratio capped 4.0, the move only under 64 units and
    // 0.15 rad, else the head alone, no refusal; misc.x capped 4.0); set by the fill mode
    bool     modwvrMotion = false;
  };

  /// The two eyes generated into \p targets (left in COLOR_ATTACHMENT_OPTIMAL). False: skipped, \p reason why (nothing written)
  bool vrFrameGenRender(const VrFgRequest& request, const char*& reason);

  /// 08/12 (fgmodwvr0812): the hand capsules of the window for 'VR: Stats fg_fill' (pairs with a hand's capsule / pairs asked with hands but
  /// not on foot or in a followed view, the hands' motion in cm / degrees between the shown frame and the generated slot), the sums reset
  std::string vrFrameGenCapsuleStatsTake();

  /// The finished eye's size and format (the swapchains are made to match); false before both eyes were captured
  bool vrFrameGenEyeImage(uint32_t& width, uint32_t& height, VkFormat& format);

  struct VrFgStats {
    VrFgSituation situation = VrFgSituation::OnFoot;
    float         speed     = 0.0f;   // the game camera's, m/s
    float         yawRate   = 0.0f;   // deg/s
    double        gpuMs     = 0.0;    // the last generated pair
    /// 02/12: the last pair's GPU time by part, both eyes: 0 depth (copy + raw), 1 clears + csKey, 2 csDisp, 3 psGen, 4 the blit, 5 the copy out
    double        partMs[6] = { };
    uint64_t      partsFrom = 0;      // bumped each time the parts are read anew
  };

  VrFgStats vrFrameGenStats();
  /// 01/12 (X2): the newest frame with both eyes captured (0: none); lock-free, safe with DXVK's queue locked
  uint64_t vrFrameGenCompleteFrame();
  /// 02/12: the captured frame now shown by the OpenXR fill thread: its capture set is never written over
  void vrFrameGenProtect(uint64_t frame);
  /// 02/12: d3d9.vrOpenXrFrameGenFull: the generated pair at the eye's full size (false: half each way)
  void vrFrameGenSetFull(bool full);
  /// 06/12 round 4: d3d9.vrFrameGenBackStep (a real frame drawn for up to 30 ms after the new display time stepped back, not repeated)
  void vrFrameGenSetBackStep(bool on);
  /// 02/12: the generated pairs submitted on this queue (the OpenXR fill thread's own) waiting / signalling these timeline semaphores, with no
  /// DXVK queue lock; VK_NULL_HANDLE: DXVK's queue, locked (as before)
  void vrFrameGenSetQueue(VkQueue queue, VkSemaphore waitSemaphore, VkSemaphore signalSemaphore);
  /// 02/12: the captured frame's two colour pictures (layout GENERAL), to be overwritten by the caller with the eyes as submitted (our panels
  /// drawn in); marks them final. Never waits (false when the generator is busy or the frame is gone)
  /// 08/12 (fgpanel0812): \p overlaySet >= 0: the pictures copied are the eyes BEFORE our panels (d3d9.vrFrameGenPanelsAfter), and the
  /// panels are composed again over each pair generated from this frame from that overlay set (vr_panel_compose's vrComposeOverlayGet)
  bool vrFrameGenFinalColour(uint64_t frame, VkImage images[2], VkFormat& format, uint32_t& width, uint32_t& height, int32_t overlaySet = -1);

  /// 08/12 (fgfsr4-0812, d3d9.vrFrameGenTemporalLens): eyes drawn by the temporal upscaler (the external FSR 4 / FSR 3.1) generated through
  /// their own lenses (the depth = the widened, jittered drawing; the picture = the eye's columns at the output size); off: as before
  void vrFrameGenSetTemporalLens(bool on);
  bool vrFrameGenTemporalLens();
  /// 08/12 (fgfsr4-0812): ' tl=.. tl_pairs=.. ...' for 'VR: Stats fgfsr4' (the sums reset)
  std::string vrFrameGenTemporalStatsTake();

  /// 08/12 (fgpanel0812): ' pa_pairs=.. pa_head_pairs=.. pa_other_pairs=.. pa_missing=..' for 'VR: Stats fg_err' (the sums reset)
  std::string vrFrameGenPanelsAfterStatsTake();

  const char* vrFrameGenSituationName(VrFgSituation situation);

  /// 02/12 (user: frames out of place flying, driving, running fast): d3d9.vrFrameGenVehicleTurn (a car's or an aircraft's whole turn carried
  /// on, not the heading only), d3d9.vrFrameGenGameStep (speed from the game's own step of the frame), d3d9.vrFrameGenFastJump (fast, a move
  /// is a jump only past 2.5x the frame before's)
  void vrFrameGenSetMotion(bool vehicleTurn, bool gameStep, bool fastJump);
  /// 02/12 (log a0df: the car's two-frame turn rate up to 261 deg/s): d3d9.vrFrameGenVehicleSmooth, a vehicle's motion over the last 3 intervals
  void vrFrameGenSetVehicleSmooth(bool on);
  /// 02/12: the motion seen since the last call, for the per-second line (empty: nothing)
  std::string vrFrameGenMotionSummary();

  /// 07/12 (fgveic0712): d3d9.vrFrameGenFollowVehicle (a third-person vehicle's pixels moved with the vehicle) and its cylinder's scale
  void vrFrameGenSetFollow(bool on, float scale);

  /// 07/12 (fgveic0712): what one headset slot showed, for 'VR: Stats fg_motion': the game camera as that slot presents the world (a real
  /// frame's own, a generated frame's carried on, a repeat's frozen); the second difference over three slots is the world's shake
  enum class VrFgSlotKind : uint32_t { Real = 0, RealLate = 1, Generated = 2, Repeated = 3 };
  /// 07/12 (fgveic0712b): drawnForNs, a real frame's own display time (the one the game drew it for; 0 for the others): a real frame
  /// shown over half a slot before it is counted 'early' in the timeline keys (lag_*) of 'VR: Stats fg_motion'
  void vrFrameGenSlotShown(VrFgSlotKind kind, uint64_t capture, int64_t displayNs, bool menu, int64_t drawnForNs = 0, const char* why = nullptr);
  /// 07/12 (fgveic0712c): the captured frame was drawn in a vehicle (car 1st / 3rd person, aircraft; false if not captured)
  bool vrFrameGenCaptureInVehicle(uint64_t capture);
  /// 07/12 (fgveic0712c): the last generated pair still on the GPU (a new one would be refused 'still on the GPU')
  bool vrFrameGenPairOnGpu();
  /// 07/12 (fgveic0712): the window's keys for 'VR: Stats fg_motion' (its sums reset)
  std::string vrFrameGenMotionStatsTake();

  /// 08/12 (fgmath0812): the window's keys for 'VR: Stats fg_err' (the generated pairs' prediction error against the camera between the two
  /// real frames round them; its sums reset)
  std::string vrFrameGenErrStatsTake();

  /// 08/12 (fgmath0812, d3d9.vrFrameGenMenuReturnClean): the camera history (speed, turn, the followed vehicle) forgotten and every
  /// captured frame up to now refused as a source: generation starts from frames made after this call (two needed for the speed).
  /// Returns how many captured frames were refused (complete pairs held now)
  uint32_t vrFrameGenForgetHistory();

  /// 08/12 (fgmarks0812, the 0015 log's marks): d3d9.vrFrameGenCapsulesModwvr (the hands' capsules as MODWVR's 0x105fa230: the right
  /// hand 30 cm behind to 1 m ahead, 16 cm round; the left 30 cm behind to 22 cm ahead, 14 cm round; off: ours, 12 cm / 55 cm / 13 cm both)
  /// and d3d9.vrFrameGenObjectMotion (the eye's object-motion picture, vr_object_motion's, given to csKey as MODWVR's velIn with the
  /// camera before; on foot a pixel with its own motion is not taken by our body cylinder). Lines 'VR: Stats fgmarks' every ~5 s
  void vrFrameGenSetMarksFixes(bool capsulesModwvr, bool objectMotion);

  /// 08/12 (marks1649-0812): d3d9.vrFrameGenNearDraw (MODWVR's near draw from the first-person mark: capsules / body cylinder only for
  /// the first-person pass's pixels; vr_actor_mask marks every first-person draw with alpha 2)
  void vrFrameGenSetNearDraw(bool on);

}
