#pragma once

#include "vr_game_state.h"

namespace dxvk {

  /**
   * \brief 12/11 (test, off by default; study C:\src\fnv-re\pipboy-sempre-ligado-estudo.md, plan "B-real"): the closed
   *    Pip-Boy's glass shows the game's own Pip-Boy menu, live, without opening the Pip-Boy
   *
   * The Pip-Boy's menus (Stats 1003, Inventory 1002, Map 1023) are kept by the game, hidden (InterfaceManager_
   * PreLoadMainMenus, trait 0xFA3 = 0, their node AppCulled). Our own FORenderedTerminal instance (as the console's)
   * draws the current tab's menu node (its +0x14) into the glass's texture (vr_pipboy_glass) with FORenderedMenu::Render,
   * the same orthographic 1280x960 view the open Pip-Boy is drawn with, from our hook of UpdateOffscreenInterface
   * (0x008719F8), at most 10 times a second, only with the Pip-Boy closed (+0x4BC 0) and its screen in view. Nothing of
   * the menu stack, the menu mode, the HUD nor the menus' traits is changed; the node's AppCulled flag is put back after.
   *
   * Every game call runs guarded: a fault, a missing menu or three failures in a row turn it off for the session, the
   * glass then shows the last image kept, as before. Main thread only, except the option.
   */
  void vrSetPipBoyAlwaysOn(bool enabled);

  /// Once per frame, before the eyes are drawn (after vrPipBoyGlassFrame)
  void vrPipBoyAlwaysOnFrame(VrGameStateKind state);
  /// 15/11 (PvP, d3d9.vrPvpPerf): paused while a PvP match runs (the glass keeps its last picture)
  void vrPipBoyAlwaysOnPvpPause(bool pause);

  /// Each frame from the Pip-Boy's gaze: its screen in view or the wrist raised; the player lying
  void vrPipBoyAlwaysOnSetView(bool screenInView, bool lying);

  /// 12/11: wanted, supported and not turned off by a fault: the closed glass shows the live image, so the real menu need not open
  /// for a look (the Pip-Boy's gaze then waits for the right hand). False means the old look-to-open behaviour
  bool vrPipBoyAlwaysOnHealthy();

  /// From the offscreen hook (0x008719F8), after the game's UpdateOffscreenInterface
  void vrPipBoyAlwaysOnOffscreen(bool consoleShown);

  /**
   * rief 13/11 (user: the real menu open blurrier and glowier than the closed glass): from the offscreen hook, BEFORE
   *    the game's UpdateOffscreenInterface draws the open Pip-Boy: its FORenderedMenu image effect (DoEffect, @fnv
   *    0x007fbee0: blur radius +0x40, blur intensity +0x44, scanline scale +0x48, scanlines +0x4C, and the pulse it adds,
   *    +0x8C to the intensity, +0x90 to the radius) set to our always-on renderer's, the one the closed glass is drawn
   *    with. Only while the Pip-Boy is the rendered menu and d3d9.vrPipBoyOpenScreenMatchGlass (vrPipBoyGlassMatchEffect)
   */
  void vrPipBoyAlwaysOnBeforeMenuDraw();

}
