#pragma once

#include <array>
#include <string>

#include <d3d9.h>

#include "vr_backend.h"

namespace dxvk {

  /**
   * \brief 28/10 (user: on OpenComposite the menus, the HUD and the loading screens are all wrong)
   *
   * OpenComposite's overlays are a part of OpenVR's: a quad placed by its absolute position alone (its turn left
   * out, so it never faces the player), the head-relative ones never placed (left at a metre before the room's
   * origin), the sort order ignored, and drawn only in frames with eye images. On it the panels are drawn here
   * instead, into each eye's image before it is handed in: each a quad where it is (in the room, or on the head),
   * turned as it is, in the panels' order, with its own alpha; the lasers too, as thin beams.
   */
  void vrComposeSetPanel(VrPanelId id, IDirect3DTexture9* texture, const VrPose& pose, float width,
    VrPanelAnchor anchor, bool premultiplied);

  void vrComposeHidePanel(VrPanelId id);

  void vrComposeSetPointer(VrHand hand, const VrPointerSubmission& pointer);

  void vrComposeHidePointer(VrHand hand);

  /// The eye images cleared to black (a frame of panels alone)
  void vrComposeClearEyes(IDirect3DDevice9* device, IDirect3DTexture9* const eyes[VrEyeCount]);

  /// The panels and lasers drawn into the eye images, each seen from its eye
  void vrComposeDraw(IDirect3DDevice9* device, IDirect3DTexture9* const eyes[VrEyeCount],
    const std::array<VrEyeView, VrEyeCount>& views);

  /// 08/12 (fgmath0812): what the last vrComposeDraw drew into the eyes (no depth: a frame gen moves those pixels as the world behind them).
  /// Bit = panel id (ids 62+ in bit 62), bit 63 = a laser pointer. 0: nothing
  uint64_t vrComposeLastMask();
  /// 08/12 (fgmath0812): the QPC count when a menu-like panel (the game's menu, the console, our VR menu / quick wheel, the Pip-Boy in
  /// front, a notice, the loot panel, the co-op / PvP screens) or a laser pointer was last drawn into the eyes (0: never)
  int64_t vrComposeMenuDrawnAt();
  /// 08/12 (fgmath0812): the mask's menu-like bits (as vrComposeMenuDrawnAt counts them)
  uint64_t vrComposeMenuBits();
  /// 09/12 (fgmath0912, d3d9.vrFrameGenBakedPanelRefuse): the F10 panel (VrPanelId::ForeignMenu) among the menu bits (default true)
  void vrComposeSetForeignIsMenu(bool on);

  /// 08/12 (fgpanel0812, d3d9.vrFrameGenPanelsAfter): our panels and lasers composed again over each GENERATED frame instead of being
  /// moved by the frame gen as the world behind them. With panels or lasers to draw: the eyes copied as the game drew them into \p world
  /// (the frame gen's picture), and the panels drawn into an overlay set of their own (transparent, premultiplied alpha): those on the
  /// head into one picture (kept at their place on the screen), the rest and the lasers into another (turned with the head by the
  /// generator). Called BEFORE vrComposeDraw. Returns the set (0..2) or -1 (nothing drawn, nothing copied: the eyes are the world)
  int32_t vrComposeDrawAfter(IDirect3DDevice9* device, IDirect3DTexture9* const eyes[VrEyeCount],
    const std::array<VrEyeView, VrEyeCount>& views, IDirect3DTexture9* world[VrEyeCount]);

  struct VrComposeOverlay {
    VkImage       head[VrEyeCount]  = { };   // VK_NULL_HANDLE: no panel on the head this frame
    VkImage       other[VrEyeCount] = { };   // VK_NULL_HANDLE: no other panel nor laser
    VkImageLayout headLayout[VrEyeCount]  = { };
    VkImageLayout otherLayout[VrEyeCount] = { };
    VkFormat      format = VK_FORMAT_UNDEFINED;
    uint32_t      width = 0, height = 0;
    std::array<VrEyeView, VrEyeCount> views = { };   // the eyes' views the overlay was drawn with
    uint64_t      serial = 0;                        // the draw's number (a set drawn again changes it)
  };

  /// 08/12 (fgpanel0812): an overlay set as last drawn (false: never drawn / out of range)
  bool vrComposeOverlayGet(int32_t set, VrComposeOverlay& out);

  /// 08/12 (fgpanel0812): the GPU's time of vrComposeDrawAfter (the copy + the overlay draws), ms per call over the last window, and the
  /// calls with something drawn; reset on read
  void vrComposeAfterStatsTake(double& gpuMs, double& gpuMsMax, uint32_t& calls, uint32_t& headCalls, uint32_t& otherCalls);

  /// 08/12 (fgpanel0812): set by the OpenXR backend each frame: the frame gen is on (no SSW) with d3d9.vrFrameGenPanelsAfter
  void vrComposeSetAfterWanted(bool on);

  /// 08/12 (fgfsr4-0812, d3d9.vrFrameGenVignetteAfter): the vehicle / ride tunnel drawn after the frame gen's copy instead of in FSR 1's pass
  void vrComposeSetVignetteAfter(bool on);
  bool vrComposeVignetteAfter();
  /// true: FSR 1's pass leaves the tunnel out this frame (the key, the shader made, the frame gen's panels-after copy wanted)
  bool vrComposeVignetteDefer();
  /// the frame's tunnel (opacity 0..1, the angles in radians where it starts / is black), drawn by the next vrComposeDraw (and the overlay)
  void vrComposeVignetteNote(float opacity, float inner, float outer);
  /// ' vig_after=.. vig_ready=.. vig_notes=.. vig_eye_frames=.. vig_overlays=.. vig_most_pct=..' for 'VR: Stats fgfsr4' (sums reset)
  std::string vrComposeVignetteStatsTake();
  bool vrComposeAfterWanted();

  /// 11/12 (hudquad1012, d3d9.vrModwvrHudQuad): set by the bridge each frame: the head-locked HUD (VrPanelId::HudHead) left out of the eyes,
  /// the frame gen's overlays and the panel mask (the OpenXR backend shows it as its own quad layer). The other panels as before
  void vrComposeSetHudQuad(bool on);
  /// 11/12 (hudquad1012): the head-locked HUD panel's picture if it is shown (nullptr: hidden)
  IDirect3DTexture9* vrComposeHudTexture();
  /// 11/12 (hudquad1012): the key on with the OpenXR backend and the runtime has not refused the quad (vr_openxr_backend.cpp)
  bool vrHudQuadActive();

}
