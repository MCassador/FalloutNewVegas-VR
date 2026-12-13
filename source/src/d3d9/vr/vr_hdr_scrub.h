#pragma once

#include "../d3d9_include.h"

namespace dxvk {

  /**
   * \brief 05/11 (user: on the dead's torso a blob blinks, blue, red, green): a pixel of the scene with a colour not a number
   * or out of all measure, which the bloom then spreads into a blob
   *
   * Once the scene is drawn, the pixels so wrong take their neighbours' colour; the others are not touched. The log says
   * how many there were. d3d9.vrHdrScrub
   */
  void vrHdrScrubConfigure(bool enabled);

  void vrHdrScrubSetDevice(IDirect3DDevice9* device);

  void vrHdrScrub();

}
