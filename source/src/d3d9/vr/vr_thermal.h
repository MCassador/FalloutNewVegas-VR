#pragma once

#include <cstdint>

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 04/12 (user: New Vegas Drivables' thermal view for OUR Vertibird; d3d9.vrVertibirdThermal)
   *
   * In our Vertibird (the pilot's seat, its interior, the door gun) X held and then Y pressed cycles the thermal view: white hot, black hot,
   * off (the mod's own cycle, its iKeyThermal: 'cycles white hot, black hot, off'); 05/12: + green marks (night vision) before off. Both eyes are drawn by FSR 1's last pass (vr_fsr.cpp,
   * the palette ported from the mod's Thermal.fx, GPL-3). X alone is still the XRE's menu key there, sent on X's RELEASE (a tap under 0.5 s
   * with no Y) so that X can start the chord. Out of the Vertibird the view goes off. Logs: 'VR: Thermal:'.
   */
  void vrThermalConfigure(bool enabled);
  bool vrThermalEnabled();

  /// Every frame, early (before anything reads Y): \p x / \p y the left controller's X and Y, \p active in our Vertibird (in game).
  /// \returns true when Y must be taken from everything else this frame (it is the chord's)
  bool vrThermalInput(bool x, bool y, bool active);

  /// Every frame, after vrThermalInput: asks FSR 1's pass for the view while on and \p draw (in game: not over a menu or the Pip-Boy);
  /// \p active in our Vertibird (off when it goes false)
  void vrThermalFrame(bool active, bool draw, bool fsrActive);

  /// One true per clean X tap (released within 0.5 s, no Y): the XRE's menu key is pulsed by the caller
  bool vrThermalTakeMenuTap();

  /// 0 off, 1 white hot, 2 black hot
  uint32_t vrThermalMode();

  /**
   * \brief 05/12 (user: "the MODWVR add-on night-vision in our mod, BUT with the night vision WE made"; d3d9.vrNightVision*)
   *
   * The add-on (GPL-3, LICENCA-FNVVR.md): a controller brought beside the temple on its own side and its first face button tapped:
   * the right temple + A switches the night vision, the left temple + X the Pip-Boy light; that press is taken from everything else
   * until let go; only in game. Here the night vision is OUR view (vr_fsr.cpp's thermal pass: green marks by default, white hot or
   * black hot by the VR menu), in both eyes, on foot and in any ride; off at the start. Logs: 'VR: Night vision:'.
   */
  void vrNightVisionConfigure(bool available, bool gesture, bool lightGesture);

  /// 0 green marks, 1 white hot, 2 black hot (the VR menu's 'Visão noturna: imagem')
  void vrNightVisionSetMode(uint32_t mode, const char* by);
  void vrNightVisionSet(bool on, const char* by);
  bool vrNightVisionOn();

  /// Every frame, early: the temple gestures. \p a / \p x the right A and the left X; \p head / \p left / \p right the poses in the tracking
  /// space (\p leftOk / \p rightOk tracked), \p playing in game (no menu, no Pip-Boy). Bits back: 1 X taken, 2 A taken, 4 the Pip-Boy light asked
  uint32_t vrNightVisionInput(bool playing, bool headOk, const VrPose& head, bool leftOk, const VrPose& left, bool rightOk, const VrPose& right,
    bool a, bool x);

}
