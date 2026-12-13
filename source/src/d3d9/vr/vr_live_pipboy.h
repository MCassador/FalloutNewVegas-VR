#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * \brief 28/10 (user: looking at the Pip-Boy without the world outside stopping), as LIME's FNVR (its real-time
   *    Pip-Boy, 2.1.0): while the Pip-Boy is fully open, the main loop's "a menu is open" (Main::bInMenuMode) is
   *    cleared right after the loop records it, so the frame runs its gameplay path; set again for the frame's
   *    drawing (the menu's path draws the Pip-Boy's screen); the AI on the single-thread path meanwhile (its helper
   *    threads stall under a menu: our first try hung twice), switched only while they are idle
   */
  bool vrInstallLivePipBoy();

  void vrSetLivePipBoyEnabled(bool enabled);

  /// 12/11 (d3d9.vrLivePipBoyOneAiThread, False): the AI on one thread while the Pip-Boy is open (the 28/10 guard against
  /// the hang of the first try); off, the game's thread count is kept (a perf test)
  void vrSetLivePipBoyOneAiThread(bool one);

  /// 11/11: puts the frame's drawing hook back in front if another plugin wrote its own call over it (each frame)
  void vrLivePipBoyKeepHook();

  /// The menu flag is cleared by us this frame: the Pip-Boy is open all the same
  bool vrLivePipBoyCleared();

  /// 29/10: the Pip-Boy's screen on a panel in front of the player instead of on the wrist
  void vrSetPipBoyInFront(bool front);
  bool vrPipBoyInFront();

  /**
   * \brief 12/11 (crash 18:04 in InventoryMenu_FilterFunc, the Pip-Boy open with the world running): while the
   *    Pip-Boy's inventory menu is up, the player's inventory is hashed each frame; a change rebuilds the menu's list
   *    (InventoryMenu_UpdateInventoryMenu, 0x00782A90), at most every 0.25 s, never under a count box, another menu
   *    or the inventory's hotkey wheel. Main thread, once per frame.
   */
  void vrLivePipBoyInventoryWatch(bool open, bool menuOver, float dt);

  /// vr_options.ini PipBoyListRefresh (default on)
  void vrSetPipBoyListRefresh(bool enabled);

  /**
   * \brief 22/11 (crashes applying a weapon mod, 0x00783A98 / 0x00783BF3): d3d9.vrItemModGuard (True). FNVVR's
   *    inventory list rebuilds wait while the Item Mod / Repair menu holds an entry of the list (0x011D9F58 /
   *    0x011DA760, the list box's own: a rebuild frees it); with the Pip-Boy open that entry is checked each frame and
   *    pointed at the same stack in the new list if the game rebuilt the list itself
   */
  void vrSetItemModGuard(bool enabled);

  /// True while the Item Mod or Repair menu holds an entry of the inventory list (`wait`: why, for the log); false off
  bool vrPipBoyMenuHoldsListItem(const char** wait);

  /// 12/11: the player's inventory hashed as the watch above hashes it (vr_pipboy_always_on); false if it cannot be read
  bool vrPlayerInventorySignature(uint64_t& sig, uint32_t& entries);

}
