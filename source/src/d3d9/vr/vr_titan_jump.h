#pragma once

#include <string>

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 06/12 (user, after piloting BT: "frames atrasados, pulos cagados em terceira pessoa"; log 060446-sessao): BT's jumps and
   * falls in the third-person view, and their measure.
   *
   * The third-person camera's height followed BT's raw height over 0.3 s (vr_stereo_renderer, ThirdFollowUp) while the drawn
   * model's height followed it through a 0.12 s predicting filter (vr_weapon_hand, d3d9.vrTitanThirdSmoothHeight): in a 4.7 m jump
   * (the log: 'the top of the jump, 4.65-4.81 m up after 0.96 s', flight 1.87-1.92 s) the camera stays up to ~1.9 m under BT going
   * up and ~1.9 m over it at the landing, and sinks ~0.8 s after BT has landed; the model's filter carries its falling speed
   * past the ground at the landing (the log: 'at most 33-39 cm off BT's own' in every window with a jump or a fall, 2-12 cm
   * walking). d3d9.vrTitanThirdCameraLock (True): in the air (the layer's jump, its fall, a settle fall) the camera's height is
   * the drawn model's own (one filter for both, a fixed offset as the power armour's third person); on the ground as before.
   * d3d9.vrTitanThirdLandNoSink (True): that filter never carries the model under BT's own height when BT stops coming down.
   * d3d9.vrTitanJumpSummary (True): one line per jump or fall ('VR: Titan jump summary') and the 5 s 'VR: Stats titan' keys.
   */
  void vrTitanJumpConfigure(bool cameraLock, bool landNoSink, bool summary);

  bool vrTitanThirdCameraLockOn();

  /// 06/12 round 2 (the f517 log 060523): d3d9.vrTitanThirdFollowVelocity (True): the third-person camera and the model drawn at its
  /// target follow BT's place across by its filtered velocity (no lag that grows with speed), never over 0.5 m from it; the 0.15 s
  /// ease left the model 1.37-4.0 m behind BT at 9-16 m/s. d3d9.vrTitanAirEyesOnBt (True): in the cockpit, in the air (B jump, fall,
  /// settle fall) the eyes ride BT's own height plus their height over it on the last frame on the ground, not the pilot's raw height
  void vrTitanAirConfigure(bool followVelocity, bool airEyesOnBt);
  bool vrTitanThirdFollowVelocityOn();
  bool vrTitanAirEyesOnBtOn();
  bool vrTitanThirdLandNoSinkOn();

  /// The piloted BT's place and whether the layer has it in the air (defined in vr_weapon_hand.cpp, next to vrTitanPilotSample)
  struct VrTitanAirState {
    bool      valid    = false;
    VrVector3 bt       = { };
    bool      jumping  = false;   // the layer's jump (B)
    bool      falling  = false;   // its fall, or a settle fall
    bool      settling = false;
  };

  bool vrTitanAirState(VrTitanAirState& out);

  /// The third-person view: BT's height this frame through the predicting filter (every third-person frame, the renderer).
  /// With the lock on and BT in the air, cameraZ (the camera's height target, game units) is set to it and locked is true.
  void vrTitanThirdHeightStep(float feetZ, float dt, bool air, float& cameraZ, bool& locked);

  /// The view turned on or off: the filter starts again
  void vrTitanThirdHeightReset();

  /// The model's height lift (filtered minus BT's own, game units) of this frame, if the renderer made it
  bool vrTitanThirdModelLift(float& lift);

  /// Every frame, at the end of the renderer's third-person block: the camera's place (game units)
  void vrTitanJumpFrame(float dt, bool piloting, bool third, const VrVector3& camera);

  /// The drawn model against BT's own place this frame (vr_weapon_hand, the thirdModel block), game units
  void vrTitanJumpModelNote(const VrVector3& drawnMinusBt);

  /// The Titan's own third-person view now (for 'VR: Stats world' third_person)
  bool vrTitanThirdViewNow();

  /// ' third_s=... jumps=...' for 'VR: Stats titan', and the window's sums reset
  std::string vrTitanStatsKeys();

}
