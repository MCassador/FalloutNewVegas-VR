#pragma once

#include <cstdint>

#ifdef _MSC_VER
#include <intrin.h>
#endif

#include "../d3d9_include.h"

#include "vr_backend.h"
#include "vr_game_state.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * 02/12 (user: New Vegas Drivables' F10 menu shows only on the PC's window, not in the headset): another module's 2D menu,
   * drawn late on the frame's target, shown on a panel of ours (VrPanelId::ForeignMenu) and used with the lasers.
   *
   * Proven from the mod's DLL and its PDB (fnv-re\drivables-menu-vr.md): its ImGui is drawn by its own renderer with
   * DrawIndexedPrimitiveUP (XYZRHW, a scissor rect per command) from a CALL it patches at 0x00B6B737 (the renderer's frame end,
   * 0x00B6B730, run in each eye's Main::Swap), after our interface pass and before that eye's Present; it never binds a target.
   * Its input is the game's OSInputGlobals read in its own poll hook, which calls ours first (DirectInput keys +0x18F8, mouse
   * deltas +0x1B24/+0x1B28, wheel +0x1B2C, buttons +0x1B30): no Windows cursor.
   *
   * - The window: from the end of an eye's interface pass (renderInterfaceHook) to that eye's Present. A UP draw in it whose
   *   return address is neither in our d3d9.dll nor in FalloutNV.exe is "foreign late": drawn again into a transparent texture
   *   of ours (its rectangle = its vertices' box within its scissor rect). Out of the window: one bool per UP draw.
   * - The panel (d3d9.vrForeignMenuPanel): while the menu is open (New Vegas Drivables 1.0.1 recognised: its s_open /
   *   s_choiceOpen read; another build: a big enough rectangle), cut to the rectangle, in front of the player in the room.
   * - The input (d3d9.vrForeignMenuInput): the lasers on the panel move the mod's cursor (mouse deltas written after the game's
   *   poll), the trigger is the left button, A Enter, B Esc, the right stick the wheel; every control is ours meanwhile.
   *
   * Logs "VR: Foreign menu: ...".
   */

  /// The return address of the device's method: the module that called it (ours, the game's, or another one)
#ifdef _MSC_VER
#define VR_FOREIGN_CALLER() _ReturnAddress()
#else
#define VR_FOREIGN_CALLER() __builtin_return_address(0)
#endif

  /// Set while an eye's late window is open: read by the device on each DrawPrimitiveUP / DrawIndexedPrimitiveUP
  extern bool g_vrForeignWatch;

  /// d3d9.vrForeignMenuPanel, d3d9.vrForeignMenuInput, d3d9.vrForeignMenuDistance (m), d3d9.vrForeignMenuWidth (m for the whole screen)
  void vrForeignMenuConfigure(bool panel, bool input, float distance, float width);

  /// An eye's interface pass is over (its late window opens)
  void vrForeignMenuEyeWindow(uint32_t eye);

  /// The eye's Present, or its Swap over (its late window closes)
  void vrForeignMenuEyeEnd();

  /**
   * \brief By the device, at the start of a UP draw while the window is open
   *
   * \p indices is \c nullptr for DrawPrimitiveUP (then \p minIndex / \p numVertices are unused).
   */
  void vrForeignMenuDrawUP(IDirect3DDevice9* device, void* caller, D3DPRIMITIVETYPE type, UINT minIndex, UINT numVertices,
    UINT primCount, const void* indices, D3DFORMAT indexFormat, const void* vertices, UINT stride);

  /**
   * \brief 04/12 (user: the cars' pictures missing from the F10 menu's panel): by the device, at the start of a DrawPrimitive /
   * DrawIndexedPrimitive while the window is open
   *
   * New Vegas Drivables' GARAGE preview is no texture: Showroom::Draw puts an ImGui callback (Showroom::RenderCallback) in the
   * draw list, and its renderer calls it between its UP draws; the callback has the GAME's renderer draw the vehicle's scene
   * (BeginUsingRenderTargetGroup on the default group, the camera's port = the preview box, depth cleared only,
   * BSShaderUtil::RenderScene, EndUsingRenderTargetGroup) straight onto the target: shader draws from FalloutNV.exe that the
   * UP capture never saw. Their viewports' box is copied from the target into the panel's image (with d3d9.vrForeignMenuPanel).
   */
  void vrForeignMenuDraw3D(IDirect3DDevice9* device, void* caller, D3DPRIMITIVETYPE type, UINT primCount);

  /// Once a frame, between VrD3D9Bridge::beginPanels and endPanels: the panel shown, kept or hidden
  void vrForeignMenuPanels(IDirect3DDevice9* device, IVRBackend& backend, const VrInputState& input);

  /// Once a frame, before the game's controls read \p input: the lasers on the panel, every control eaten while it is shown
  void vrForeignMenuFrame(IVRBackend& backend, VrInputState& input, VrGameStateKind state);

  /// The panel is shown with its lasers (VrControls leaves the pointers alone)
  bool vrForeignMenuTakesPointers();

  /**
   * 07/12 (f10fg0712; user: "opening the F10 menu, the picture with frame gen goes wrong"): the panel is in the eyes' pictures, for the
   * OpenXR fill thread's frame gen (thread safe): shown now, or hidden less than 0.15 s ago (frames still queued with it). The panel is
   * drawn into the eyes after their depth was copied for the generator, so a generated frame moves its pixels as the world behind
   * them (and as the hands / gun under it); d3d9.vrFrameGenForeignMenuHold shows the last real frame instead meanwhile
   */
  bool vrForeignMenuPanelUp();

  /// In the game's poll hook, right after OSInputGlobals::Poll (\p input): the cursor, button, wheel and keys written
  void vrForeignMenuPoll(void* input);

  /**
   * 05/12 (user: "a button on the CONTROLLER that opens the mod's menu, the F10 one"; d3d9.vrDrivablesMenuChord, True): Y and the right
   * stick's click (05/12 b: in either order, the second within 0.55 s of Y or 0.3 s of the click; with both grips held the MARK waits
   * 0.3 s for the click: vrForeignMenuChordGrips; not with X held; every attempt logged), in game (on foot or in any ride), with
   * NewVegasDrivables.dll loaded: the mod's own menu key (its
   * ConfigMenu::s_toggleKey with the 1.0.1 build, else [Interface] iKeyConfigMenu of its INI, else 68 = F10) pressed for a few polls
   * in the game's DirectInput state, as F10 itself. The mod's UpdateInput (its poll hook, after ours) toggles the menu on the key's
   * press: pressed again it closes. Y and the click kept from everything else while held (no bullet time, no boost, no wait tap).
   * Called early in the frame (after the MARK and thermal chords, before anything reads Y or the click).
   */
  void vrForeignMenuChord(VrInputState& input, VrGameStateKind state);

  /// d3d9.vrDrivablesMenuChord
  void vrForeignMenuConfigureChord(bool on);

  /// 05/12 b: the chord can fire now (d3d9.vrDrivablesMenuChord on, NewVegasDrivables.dll loaded): the MARK then waits for the click
  bool vrForeignMenuChordArmed();

  /// 05/12 b: the MARK's verdict on a Y pressed with both grips held: \p clickCame the right stick's click within 0.3 s (the chord fires,
  /// the click kept until let go), else the MARK was written; logged as a chord attempt with \p order, \p apart (s) and \p note
  bool vrForeignMenuChordGrips(bool clickCame, const char* order, float apart, const char* note);

  /// NewVegasDrivables.dll is loaded (the vehicle menu's row is shown only then)
  bool vrForeignMenuDrivablesLoaded();

  /// The mod's menu is open (1.0.1 recognised: its s_open / s_choiceOpen; another build: false)
  bool vrForeignMenuDrivablesOpen();

  /// The mod's menu key pressed once (opens it, or closes it when open), \p from for the log; false (said why) when it cannot be
  bool vrForeignMenuToggleDrivables(const char* from);

}
