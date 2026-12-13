#pragma once

#include "vr_npc_touch.h"

namespace dxvk {

  /**
   * \brief 07/11 (user: "touching the breasts, she gives a shake"; "bring all of MODWVR's"): MODWVR's soft-body swing of
   *    the people near the player, read whole from its binary (fnv-re/modwvr-exato-npc-toque-balanco-feridas.md §3,
   *    0x10219AF0, 0x1021ACA0, 0x1021A270, 0x103254E0 and its UpdateDownwardPass hook)
   *
   * The bones "Bip01 L/R Breast", "Bip01 Breasts" (3 Hz, damping 0.30) and "Bip01 L/R Butt", "Bip01 Butt" (3.6 Hz,
   * 0.36) of MODWVR's skeleton, each only while the worn mesh is skinned to it (looked at every 180 frames), on adults.
   * A spring in the bone's own axes: the body's acceleration felt (filtered 0.03 s, 400 m/s^2 at most) against a fixed
   * standing weight per kind; 3 cm at most (4.5 cm held), bouncing back at -0.6; never more than 4 mm (5 mm) into the
   * body; a pressing hand pushes it in (no speed handed on); a holding hand pulls it ((44w)^2, 1.4 * 44w). The offset is
   * a translation in the parent's space added only while the eyes are drawn (put back at the frame's end): the game's
   * animation never sees it.
   */
  void vrNpcJiggleConfigure(bool enabled);

  /// Each frame after the game's update, before the eyes are drawn
  void vrNpcJiggleUpdate(const VrNpcTouchHand hands[2], float dt);

  /// At the frame's end: the bones' own places back as the game had them
  void vrNpcJiggleRestore();

}
