#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace dxvk {

  /**
   * \brief 27/10: xNVSE's script interface, kept by FNVVR's own small plugin (Data\NVSE\Plugins\FNVVR_Bridge.dll)
   *
   * As FNVVRMC (LIME99902) does from its plugin: small scripts compiled once and run on the game's main thread
   * (GetItemCount, EquipItem, PlaceAtMe...). Nothing works without the bridge; each call then returns false.
   */
  bool vrNvseAvailable();

  /**
   * \brief Compiles a script (a "Begin Function" block), or returns null
   */
  void* vrNvseCompile(const char* text);

  /**
   * \brief Runs a compiled function on the player with one reference argument, and gives the number it returns
   */
  bool vrNvseNumber(void* script, void* argument, double& value);

  /**
   * \brief Runs a compiled function on the player with one reference argument
   */
  bool vrNvseRun(void* script, void* argument);

  /// 28/10: runs a function script of one argument that returns a form, the form
  bool vrNvseForm(void* script, void* argument, void*& form);

  /**
   * \brief 27/10: runs a compiled function on the player with three numbers
   */
  bool vrNvseRunNumbers(void* script, float a, float b, float c);

  /**
   * \brief 27/10: has the bridge call this from the game's main loop (xNVSE's MainGameLoop), before each frame's update
   */
  bool vrNvseOnMainLoop(void (*loop)());

  /**
   * \brief 28/10: runs a compiled function with a reference and three numbers
   */
  bool vrNvseRunRefNumbers(void* script, void* reference, float a, float b, float c);

  /**
   * \brief 30/10: runs a function of a reference and four numbers that returns a form, the form
   */
  bool vrNvseFormRefNumbers(void* script, void* reference, float a, float b, float c, float d, void*& form);
  /**
   * \brief 07/11: runs a function of a reference and four numbers that returns a number, the number
   */
  bool vrNvseNumberRefNumbers(void* script, void* reference, float a, float b, float c, float d, double& value);
  /**
   * \brief 07/11: runs a function of two references and a number
   */
  bool vrNvseRunRefRefNumber(void* script, void* first, void* second, float number);
  /**
   * \brief 07/11: runs a function of one reference argument that returns a string, the string
   */
  bool vrNvseString(void* script, void* argument, std::string& text);

  /**
   * rief 12/11 (a crash in the game's inventory menu with the Pip-Boy open: FilterFunc on a freed entry, the world running
   *        under Real Time Menus): no inventory or item flag change while a menu is open
   *
   * vrInventoryGate is told each frame whether a game menu is open (any state but "in game"). A caller that is about to
   * change the player's inventory (AddItem, RemoveItem, EquipItem, UnequipItem, a form's flags) asks vrInventoryDefer
   * first: true means a menu is open, do not change now (it logs once per burst). vrInventoryRan notes that a change was
   * made; vrInventoryPending says one was held back or made less than a second ago.
   */
  void vrInventoryGate(bool menuOpen);
  bool vrInventoryMenuOpen();
  bool vrInventoryDefer(const char* what);
  void vrInventoryRan(const char* what);
  bool vrInventoryPending(std::string* why = nullptr);

  /**
   * rief 12/11 (a crash on an AI worker thread in InventoryChanges_GetInventoryWeight, 86 ms after the Titan's exit script): what
   *        changes the player's inventory runs on the game's main loop, where the AI threads are not running
   *
   * vrNvseRunOnMainLoop queues \p job for the main loop's next turn (run at once if it is already on it, or if the main loop's hook
   * is not there: the old way). The void script runners (vrNvseRun, vrNvseRunNumbers, vrNvseRunRefNumbers, vrNvseRunRefRefNumber)
   * queue by themselves a script whose text changes the player's inventory (player. or rWho. AddItem, RemoveItem, EquipItem,
   * UnequipItem, RemoveAllItems, RemoveItemTarget) when they are called from elsewhere (they return true: asked). The ones that
   * return a value (vrNvseNumber...) are not queued: their callers queue the whole tick. vrNvseMainLoopBegin / End are called by
   * the main loop's hook around its work.
   */
  void vrNvseRunOnMainLoop(std::function<void()> job, const char* what);
  bool vrNvseOnMainLoopNow();
  void vrNvseMainLoopBegin();
  void vrNvseMainLoopEnd();

}
