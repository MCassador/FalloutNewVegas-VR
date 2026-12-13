#pragma once

#include <string>

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 09/12 (andar0912): MODWVR 1.2's walking, view and body on foot, reimplemented from its decompiled C
   *
   * Seven parts, each its own key (all True by default, read once from the user's dxvk.conf): the spine kept straight
   * (d3d9.vrBodySpineStraight), the left stick's analog speed with the even stride (d3d9.vrMoveAnalogSpeed), the view's
   * base held at rest, frozen, refused when it jumps and smoothed (d3d9.vrCameraStabilise), the AP sprint on the left
   * stick's click (d3d9.vrSprintModwvr), the character pulled after the head in the room (d3d9.vrRoomscaleLeash), the
   * stick's turns about the head (d3d9.vrTurnPivotHead) and the physical sneak by the head's height
   * (d3d9.vrPhysicalSneakModwvr). On foot only: the renderer says when (vrModwvrMoveSetOnFoot)
   */
  void vrModwvrMoveInit();

  bool vrModwvrSpineStraight();
  bool vrModwvrAnalogSpeed();
  bool vrModwvrCameraStabilise();
  bool vrModwvrSprintOn();
  bool vrModwvrLeashOn();
  bool vrModwvrTurnPivotHead();
  bool vrModwvrPhysicalSneak();

  /// On foot this frame (not a vehicle, a seat, the Titan, a parachute, V.A.T.S., third person, menus)
  void vrModwvrMoveSetOnFoot(bool onFoot);
  bool vrModwvrMoveOnFoot();

  /// The left stick as the game gets it (-1..1), on foot: MODWVR's analog filter 0x10435880 (and the sprint's stop checks)
  void vrModwvrMoveFilterStick(float& x, float& y);

  /// MODWVR 0x10436610: the left stick's short click; true when it started (false: stopped or refused, no AP)
  bool vrModwvrSprintToggle();
  void vrModwvrSprintStop(const char* why);
  bool vrModwvrSprinting();

  /// MODWVR 0x108946b0: the room's anchor (tracking metres, y up) pulled to within the radius of the head; the part
  /// taken (tracking metres) when it was
  bool vrModwvrLeash(const VrVector3& head, VrVector3& anchor, float dt, VrVector3& taken);
  /// MODWVR 0x1041a740: a walk in the game's world (units, x/y) to be made by the character's next movement steps
  void vrModwvrPendingAdd(float x, float y);
  void vrModwvrPendingClear(const char* why);
  /// What is still to be walked (units, x/y; z 0)
  VrVector3 vrModwvrPending();

  /// MODWVR 0x104af3b0 / 0x104bd4a0 / 0x104a9530 / 0x10436750: the eyes' base from the game camera's place (the head-look's,
  /// without our sneak's height change): the player's x/y plus the walk still pending, the camera's height held at rest,
  /// frozen, refused when it jumps; all smoothed. roomWalk: the walk added to the pending one this frame (units)
  bool vrModwvrCameraBase(VrVector3& position, float dt, bool stickIdle, const VrVector3& roomWalk);
  void vrModwvrCameraReset();
  /// MODWVR 0x10074890: the game's eyes over the feet (m) most often seen standing, 0 before any
  float vrModwvrGameEye();

  /// MODWVR 0x10089930 / 0x10089ae0: the physical sneak by the head's height (m over the real floor); taps the
  /// sneak control (true while it is to be held pressed). capDrop: the view lowered for a button sneak (m)
  bool vrModwvrSneakUpdate(float eye, bool tracked, float calibrated, bool allowed, bool sneaking, float dt, float& capDrop);

  void vrModwvrCountPivot(float radians);
  void vrModwvrCountCamera(float baseShiftUnits);

  /// The 5 s window's counters
  std::string vrModwvrMoveStatsText();
  void vrModwvrMoveStatsTick(float dt);

}
