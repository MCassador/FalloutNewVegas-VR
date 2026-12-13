#pragma once

#include "vr_game_state.h"

namespace dxvk {

  /**
   * \brief 12/11 (user: "keep the last screen on the Pip-Boy's glass, to see it at a glance without opening it"): the
   *    closed Pip-Boy's glass shows the last image its open screen showed
   *
   * The open Pip-Boy's screen is the game's own geometry "pipboyscreen:0" of the first-person model, a
   * BSShaderNoLightingProperty whose base map the game sets to the rendered menu's texture (InterfaceFxTexture, a
   * BSRenderedTexture of type 0x2D) while it draws the screen, and back to its default (screen.dds, black) after
   * (FORenderedMenu::SetScreenTexture, @fnv 0x007fae70; RenderPipBoy, @fnv 0x008761e0).
   *
   * - While the Pip-Boy is open (InterfaceManager+0x4BC is 3, for a moment already), the menu's image is copied, as
   *   the game draws it (VrMenuCapture), whole and at its size, into a rendered texture of the same type borrowed from
   *   the game's texture manager and kept.
   * - While no rendered menu is drawn (closed), during each eye's first-person pass only, the screen geometry's base
   *   map is that texture, as the game sets it for the open screen: the same geometry, UVs and texture type, so the
   *   picture sits on the glass exactly as when open. The default is put back right after the pass, so nothing of it
   *   stays in the game between frames (saves, loads, menus).
   * - The image is dropped at a loading screen and in the main menu: the glass is the game's until the Pip-Boy has been
   *   open again.
   *
   * Only used on the game's main thread, except the option.
   */
  void vrSetPipBoyGlassEnabled(bool enabled);

  /// Once per frame, before the eyes are drawn
  void vrPipBoyGlassFrame(VrGameStateKind state);

  /// Around each eye's first-person pass
  void vrPipBoyGlassBeginFirstPerson();
  void vrPipBoyGlassEndFirstPerson();

  /**
   * \brief 12/11 (user: "the Pip-Boy 2500: closing, its screen keeps showing a moment, like a lag"): a held Pip-Boy
   *    closing (asked to, or the game's states 4-5: the menus fading out, the arm lowering) shows no menu on its screen
   *
   * Main_DrawWorld_RenderedMenu's SetScreenTexture (the call at 0x00876606) given the closed glass's image instead of
   * the menu's: the last image kept (the glass on), else the game's default screen. Set each frame.
   */
  void vrPipBoyGlassSetClosingQuiet(bool quiet);

  /**
   * \brief 12/11 (Pip-Boy always on, test): the glass's kept texture (a BSRenderedTexture of the interface's type 0x2D,
   *    borrowed now if none yet) for vr_pipboy_always_on to draw the hidden menu into; null with the reason when the
   *    glass is off or failed. Main thread.
   */
  void* vrPipBoyGlassLiveTarget(const char** why);

  /// The menu was drawn into it: the closed glass shows it
  void vrPipBoyGlassLiveDrawn();

  /// 12/11 (always on, debug): the Direct3D texture (IDirect3DTexture9*) of a BSRenderedTexture, and the one the
  /// closed glass binds now (null: none)
  void* vrPipBoyGlassD3DOf(void* rendered);
  void* vrPipBoyGlassShownD3D();

  /// 12/11: the closed glass has an image to show (the opening flicker is skipped then: the screen stays lit)
  bool vrPipBoyGlassHasImage();

  /**
   * \brief 13/11 (user, prints 139/140: the closed glass saturated green and sharp, the real menu open washed out and
   *    teal): the open screen drawn as the closed glass is
   *
   * Main_DrawWorld_RenderedMenu (@fnv 0x008761e0) draws the open Pip-Boy's screen geometry a second time, after the
   * model, with its NiAlphaProperty turned to blending (0x008765BA: SetAlphaBlending(1), src SRCALPHA, dest ONE, set by
   * FORenderedMenu_SetupScreen @fnv 0x007fc2d0): the menu ADDED onto the glass the model drew with screen.dds. The
   * closed glass is the same geometry and property drawn once with blending off (opaque). opaqueOpen: that call given 0
   * while the Pip-Boy's own screen is drawn. matchGlass: the Pip-Boy menu's image effect (blur radius/intensity,
   * scanlines, pulse) set to the always-on renderer's before each draw. newScreenOnHeld: a held Pip-Boy (the 2500) gets
   * the new screen too (off: its screen is the game's, as before the 12/11 glass).
   */
  void vrPipBoyGlassConfigure(bool opaqueOpen, bool matchGlass, bool newScreenOnHeld);

  /// Each frame: the Pip-Boy worn is a held one (not on the wrist), its model's file (logged when it changes)
  void vrPipBoyGlassSetWorn(bool held, const char* model);

  /// The new screen (the glass's image, always on, the open screen opaque) applies to the Pip-Boy worn
  bool vrPipBoyGlassNewScreen();

  /// The open menu's image effect is to match the always-on renderer's (d3d9.vrPipBoyOpenScreenMatchGlass)
  bool vrPipBoyGlassMatchEffect();

}
