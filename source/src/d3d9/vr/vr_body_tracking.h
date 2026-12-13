#pragma once

#include <cstdint>

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 29/10 (user, Quest 3: "the shoulders from the headset, for real"): the headset's own body tracking (Meta's
   *    XR_FB_body_tracking, the high fidelity of XR_META_body_tracking_fidelity), read through an OpenXR API layer of
   *    our own that OpenComposite's loader puts in front of the runtime (Virtual Desktop's VDXR): it asks for the
   *    extensions as the instance is made, and locates the body as OpenComposite waits for each frame
   *
   * Poses are in the runtime's stage space, the one OpenVR's standing poses are given in (the headset's own pose
   * located in it too, to check they line up).
   */
  struct VrTrackedBody {
    bool      valid      = false;
    float     confidence = 0.0f;
    bool      highFidelity = false;
    VrPose    head;
    VrPose    neck;
    VrPose    chest;
    VrPose    spineUpper;
    VrPose    hips;
    /// Left (0) and right (1): the shoulder (the clavicle's end), the upper arm's top, the elbow, the wrist
    VrPose    shoulder[2];
    VrPose    upperArm[2];
    VrPose    lowerArm[2];
    VrPose    wrist[2];
    /// 10/11: Meta's full body (XR_META_body_tracking_full_body): left (0) and right (1) the hip (the thigh's top),
    /// the knee, the ankle, the ball of the foot
    bool      hasLegs    = false;
    VrPose    upperLeg[2];
    VrPose    knee[2];
    VrPose    ankle[2];
    VrPose    footBall[2];
    /// The headset located in the same space
    bool      hasView    = false;
    VrPose    view;
    /// Counted at each body located
    uint64_t  frame      = 0;
  };

  /**
   * \brief Before the OpenVR runtime starts: the layer's manifest written next to the DLL and OpenXR's loader told
   *    to load it (XR_API_LAYER_PATH, XR_ENABLE_API_LAYERS); nothing when both are disabled (d3d9.vrBodyTracking,
   *    d3d9.vrSteamFrame)
   *
   * 22/11: the same layer suggests Touch's bindings for the Steam Frame's controllers too, remapped, where the runtime
   * offers XR_VALVE_frame_controller_interaction (\c steamFrame)
   */
  void vrBodyTrackingPrepare(bool enabled, bool steamFrame);

  /// The body last located; \c false while there is none
  bool vrTrackedBody(VrTrackedBody& body);

  /**
   * \brief 01/12 (MODWVR 1.2's "Camera Tracking" in its VR settings, [VR] bCameraTracking = cfg+0x55, default Off): on, the body is the headset's
   *    own body tracking (Virtual Desktop / Meta's inside-out tracking, as before); off, the tracked body is not used and the body is solved from
   *    the headset and the controllers (his 0x1083e620 skips xrLocateBodyJointsFB when cfg+0x55 is 0). d3d9.vrBodyCameraTracking (True: the
   *    user's behaviour so far); the VR menu's Corpo row switches it for the session. The layer keeps locating, so switching back is at once
   */
  void vrSetBodyCameraTracking(bool on, const char* by);

  /// 01/12 (Frame Gen below OpenComposite, stage L1): d3d9.vrFrameGenLayer (code default False): our OpenXR layer (this one) hooks xrWaitFrame /
  /// xrBeginFrame / xrEndFrame and passes them through untouched, logging ids, rates, threads, missed frames and what OpenComposite submits.
  /// Set before vrBodyTrackingPrepare (the layer is then loaded even without body tracking); fixed for the session
  void vrSetFrameGenLayer(bool on);
  /// 01/12 (stage L2): d3d9.vrFrameGenLayerGenerate: frames of ours put in before OpenComposite's while the game is slower than the headset
  /// (repeats of OC's last layers with their own poses for now; the depth-made frame is stage L3). Live (the Settings > VR "Frame Gen" row)
  void vrSetFrameGenLayerGenerate(bool on, const char* by);
  bool vrFrameGenLayerGenerate();
  /// 01/12: d3d9.vrFrameGenLayerTint: a magenta square in the inserted frames only
  void vrSetFrameGenLayerTint(bool on);
  /// 01/12 (stage L3): d3d9.vrFrameGenLayerGenerated (True): the inserted frames made by MODWVR's depth reprojection (vr_framegen.cpp); False: repeats
  void vrSetFrameGenLayerGenerated(bool on);
  /// 01/12 (V1): d3d9.vrFrameGenVirtual: the layer answers OpenComposite's frame calls and a fill thread of ours owns the runtime's frames (gameplay
  /// only; menus, Pip-Boy, loads, V.A.T.S. and any failure: plain pass-through). Fixed at the start
  void vrSetFrameGenVirtual(bool on);
  /// 01/12 (V2): d3d9.vrFrameGenVirtualGenerate: MODWVR's generated pair (half mode) in the empty slots of the virtual loop. Live
  void vrSetFrameGenVirtualGenerate(bool on, const char* by);
  bool vrFrameGenVirtualGenerate();
  /// 01/12: the renderer's game state each frame (gameplay = in game, no V.A.T.S.)
  void vrFrameGenSetGameplay(bool gameplay);
  /// 01/12 (X2): what the renderer set last (in game, not V.A.T.S.'s bullet time)
  bool vrFrameGenGameplay();
  /// 02/12: why not gameplay (the renderer's game state and bullet time), for the skip reasons
  void vrFrameGenSetGameplayWhy(uint32_t state, bool bulletTime);
  const char* vrFrameGenGameplayWhy();
  bool vrBodyCameraTracking();

}
