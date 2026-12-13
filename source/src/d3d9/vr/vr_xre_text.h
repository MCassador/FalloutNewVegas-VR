#pragma once

namespace dxvk {

  /**
   * \brief Shows the XRE Vertibird's menus in Portuguese, as they are shown: its plugin is not changed
   *
   * Called once the plugin was found loaded.
   */
  void vrInstallXreMenuText();

  /// 16/11: no message box shown while a PvP session runs (logged; taken as shown)
  void vrSetDropMessageBoxes(bool drop);

  /**
   * \brief 09/11: whether one of its messages at start was kept from showing since last asked: its script is waiting for an answer
   *
   * \param [out] nvse Whether it was the one that it has no NVSE, which is false: its own check runs out of its 2 seconds as the game loads
   */
  bool vrXreTakeSkippedMessage(bool& nvse);

}
