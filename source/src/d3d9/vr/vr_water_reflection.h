#pragma once

namespace dxvk {

  /**
   * 25/11 (upstream v0.20 port, d3d9.vrWaterReflectionFrustum, True): the water's mirrored camera gets the eye's frustum
   * flipped vertically, so the reflection lines up with the headset's asymmetric eye (see vr_water_reflection.cpp).
   * \returns \c true if the three calls were taken
   */
  bool vrWaterReflectionInstall(bool on);

}
