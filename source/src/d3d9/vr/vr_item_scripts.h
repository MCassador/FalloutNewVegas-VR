#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * \brief 02/12 (user: the ammunition's item scripts ran 500-1000 times a frame, ~0.45 ms of the game's thread, and each
   *        run is a window for the shared script runner's race of the 11:32 and 12:29 crashes): the inventory's item
   *        scripts that cannot do anything there are not run (d3d9.vrSkipIdleItemScripts, default True)
   *
   * InventoryChanges::RunScripts (0x004D2480) runs every item's script (each extra data list with a script, in every
   * container and actor whose RunScript runs) through Script::Run (its call at 0x004D25FF), which gives ScriptRunner::Run
   * effect start 0 and effect finish 0. A magic-effect script (header +0x29) whose only blocks are ScriptEffectStart
   * (block 17, 0x005C42E0: true only with the effect data's start byte, set to 0 by the run) and ScriptEffectFinish
   * (block 18, 0x005C4320: the finish byte, set to 0) skips each block's body and executes nothing; the run returns false.
   * Each script's compiled data is walked once, the way the runner walks it (ScriptName, Begin, End at the top only),
   * and the result is cached; anything else (another block, a line outside a block, an odd size) is run as before.
   */
  void vrItemScriptsConfigure(bool skipIdle);

  /// 05/12 (perf-0512): the inventory loop's GetScript (0x004D2591) answers NULL for an idle script, so the game skips that list's whole
  /// body (one list per unit of a scripted item: ~2500 a frame with the player's special ammunition); d3d9.vrSkipIdleItemLists (default True,
  /// needs vrSkipIdleItemScripts)
  void vrItemListsSkipConfigure(bool on);

  /// The per-900-frames line: runs seen, skipped, the estimated time saved, the scripts and how many item lists they ran on
  void vrItemScriptsLog(uint32_t frames);

}
