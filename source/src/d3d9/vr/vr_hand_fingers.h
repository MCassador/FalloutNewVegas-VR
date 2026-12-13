#pragma once

#include "vr_types.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  /**
   * \brief Number of finger bones below each hand bone of the first-person
   *    model: three for the thumb, a metacarpal and three for each finger
   */
  constexpr uint32_t VrFingerBoneCount = 19;

  /**
   * \brief Finds a finger bone of the first-person model by its name
   *
   * \param [in] name Bone name, such as \c "Bip01 R Finger21"
   * \param [out] hand Hand the bone belongs to
   * \param [out] index Index of the bone, below VrFingerBoneCount
   * \returns \c true if the name is a finger bone of either hand
   */
  bool vrFindFingerBone(const char* name, VrHand& hand, uint32_t& index);

  /**
   * \brief Finger a finger bone belongs to
   */
  VrFinger vrFingerOfBone(uint32_t index);

  /**
   * \brief Local rotation of a finger bone for a hand's finger curls
   *
   * Each bone turns from the open pose, the free hand's relaxed pose, to
   * the closed pose, the game's own fist, by the curl of its finger. The
   * right hand's poses are the left hand's mirrored.
   *
   * \param [in] index Index of the bone, below VrFingerBoneCount
   * \param [in] hand Hand the bone belongs to
   * \param [in] curls Curl of each finger of that hand
   */
  VrGameRotation vrPoseFingerBone(uint32_t index, VrHand hand, const VrFingerCurls& curls);

  /**
   * rief 02/12: real hand tracking (OpenXR XR_EXT_hand_tracking, controllers put down): each finger bone's own curl
   *
   * The backend gives, per hand, a curl for each of the VrFingerBoneCount bones (0 the open pose .. 1 the game's fist, from the
   * real joint's flexion), the per-finger curls it reported for that hand (\c summary) and a weight (0 the controller path, 1
   * the tracked hand; it fades over ~0.2 s). vrPoseFingerBone then poses each bone at the caller's curl for its finger plus
   * weight * (bone's curl - the finger's summary): with the tracked curls passed in, each bone follows its own joint; with any
   * other pose (a grip fitted on an object, a gun), the real fingers' shape is kept on top of it.
   */
  void vrSetTrackedFingerBones(VrHand hand, float weight, const float* boneCurls, const VrFingerCurls& summary);

  /// 02/12: d3d9.vrHandTracking (default True): real hand tracking used when the controllers are put down; menu row for the session
  bool vrHandTrackingOn();
  void vrSetHandTrackingOn(bool on, const char* by);
  /// 02/12: d3d9.vrThumbrestTouch (default True): the thumb on the Touch's thumbrest counts as the thumb down
  bool vrThumbrestTouchOn();
  void vrSetThumbrestTouchOn(bool on, const char* by);

  /// 02/12: the tracked hands' tuning (dxvk.conf, read at start)
  struct VrHandTrackingTuning {
    float smoothing  = 0.5f;    // d3d9.vrHandTrackingSmoothing: 0 raw .. 0.9 very smooth
    float strength   = 1.0f;    // d3d9.vrHandTrackingStrength: how far the game's fingers follow the real ones
    float thumbBase  = 0.35f;   // d3d9.vrHandTrackingThumbBase: the thumb's first bone follows only this share
    bool  flipPalm   = false;   // d3d9.vrHandTrackingFlipPalm: the flexion's sign reversed
    float palmOffset = 0.03f;   // d3d9.vrHandTrackingPalmOffset: m from the palm joint into the palm, the grip's centre
    float pitch      = 0.0f;    // d3d9.vrHandTrackingPitch: degrees the made grip is turned about its X axis
  };

  VrHandTrackingTuning& vrHandTrackingTuning();

}
