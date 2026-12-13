#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * 22/11 (user: "remove the fog? daytime is the worst"): the outdoor fog pushed away.
   *
   * The sky works the fog's near and far distances out of the weather each frame (Sky::UpdateFog) and its atmosphere
   * copies them into the fog property the shaders read (Atmosphere::Update, BSFogProperty::SetDistance). Before the
   * world is drawn (our DrawWorld_Init hook) that property's two distances are set to the sky's own times the VR menu's
   * factor. Where they sit is found in the running game, not guessed: the first outdoor frame looks in the sky for a
   * pair of distances the property holds as well; none found, nothing is touched (logged). Outdoors only (the sky in
   * its full mode), never under water (a far under 5000 units) nor indoors (the cell's own fog).
   */
  void vrFogSetLevel(uint32_t level);
  void vrFogBeforeDraw();

}
