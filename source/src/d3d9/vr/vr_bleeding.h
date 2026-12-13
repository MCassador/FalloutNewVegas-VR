#pragma once

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 30/10 (user: where I stab or strike, and where a shot hits, it should go on bleeding)
   *
   * A wound bleeds the game's own dripping blood (FalloutNV.esm's FXDrippingBlood01, a moveable static) placed at it
   * and kept on its bone as he moves, for a while. Wounds made by the hands' blades and blows are at their point; the
   * others (shots, anything that hurts him) are found by his health going down and the part the game says was hit
   * last. All of it from the game's main loop.
   */
  void vrBleedAdd(uintptr_t actor, uintptr_t bone, const VrVector3& point);

  /// The main loop's work: the drips placed, moved with their bones and taken away; the shot ones found
  void vrBleedOnMainLoop();

  /// d3d9.vrBleeding
  void vrBleedConfigure(bool enabled);

}
