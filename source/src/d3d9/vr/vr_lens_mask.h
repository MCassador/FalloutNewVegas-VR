#pragma once

#include <vector>

#include "../d3d9_include.h"

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 27/10 (user: optimize without losing quality): what the lenses never show is not drawn
   *
   * The runtime's hidden area mesh (the eye image's corners the lens hides, in the image's 0..1 coordinates, the top
   * left at 0, 0) is drawn into the depth buffer at the near plane right after the game clears the depth of an eye's
   * scene (the game's target's size, not a shadow map or a smaller pass): the GPU then rejects the scene's pixels
   * there before shading them. The game's target is the eye's image stretched, so the coordinates are the same.
   * d3d9.vrLensMask turns it off, d3d9.vrLensMaskDebug paints the masked part red to see where it is.
   */
  extern bool g_vrLensMaskOn;

  /// 28/10: while the first-person pass is drawn, its depth clear left out (the gun hidden inside the world), see
  /// vr_render_passes.cpp
  extern bool g_vrKeepWorldDepth;

  void vrLensMaskConfigure(bool enabled, bool debug);

  /// 05/11: the mask made here when the headset gives none (d3d9.vrLensMaskEllipse; 0 off)
  void vrLensMaskEllipse(float halfSides);
  /// 02/12: the masked corners painted black (d3d9.vrLensMaskBlack)
  void vrLensMaskBlack(bool black);

  /**
   * \brief The meshes of both eyes (triangles, three points each), once the headset gives them
   */
  void vrLensMaskSetMeshes(const std::vector<VrVector2>& left, const std::vector<VrVector2>& right);

  /**
   * \brief The eye being drawn (0, 1), or none (~0u)
   */
  void vrLensMaskEye(uint32_t eye);

  /**
   * \brief Called by the device after a clear of the depth buffer
   */
  void vrLensMaskAfterClear(IDirect3DDevice9* device);

}
