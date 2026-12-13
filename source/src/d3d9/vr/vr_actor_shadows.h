#pragma once

namespace dxvk {

  /**
   * 25/11 (upstream v0.16 port, 7868a207b "Force actor shadows off in VR"; d3d9.vrNoActorShadows, True): bDrawShadows:Display,
   * iActorShadowCountInt:Display and iActorShadowCountExt:Display set to 0 in memory at start, as the Viva New Vegas INI does:
   * actor shadows cost a lot in the headset for little gain. Each setting is written only when its name is the expected one.
   * The game writes them back to the INI when it saves it (its options menu): False here does not restore the INI's numbers.
   */
  void vrActorShadowsInstall(bool off);

}
