#pragma once

#include "../d3d9_include.h"

namespace dxvk {

  /**
   * \brief 27/10 (user: an upscaler as Skyrim VR's, FSR 1): the game drawn smaller (d3d9.vrRenderScale), its image
   *    enlarged into the eye's as AMD's FSR 1 does
   *
   * Two passes of the game's own device, its state kept: the image enlarged by a 4 x 4 Lanczos-2 filter clamped to its
   * nearest four texels (FSR 1's EASU without its edge direction: no ringing), then sharpened by FSR 1's RCAS (its
   * contrast-adaptive sharpening, the same lobe and limit). The shaders are compiled at the first use with the
   * system's d3dcompiler_47.dll. Images of the same size, or anything failing, are left to the plain copy.
   * d3d9.vrFsr turns it off. 27/10 (user: as OptiScaler's sharpening): d3d9.vrFsrSharpness is RCAS's sharpness as
   * OptiScaler gives it (0 none, 1 FSR 1's most, up to 1.3), d3d9.vrFsrContrast its contrast (0 off; below 0 less
   * sharpening where the image's contrast is high, its edges, more on fine detail; -2 as he set it).
   */
  void vrFsrConfigure(bool enabled, float sharpness, float contrast);

  /// 27/10: the sharpness and contrast chosen on the VR options page, at once
  void vrFsrSetSharpening(float sharpness, float contrast);

  /// 18/11: the eyes' final picture sharpened by 0 nothing, 1 FSR 1's RCAS (as before), 2 AMD FidelityFX CAS at this strength
  /// (0-1; CAS also without enlargement)
  void vrFsrSetSharpenMode(uint32_t mode, float casStrength);

  /// 27/10: the colour chosen on the VR options page: how much cooler (0 the game's, the yellow out above), saturation
  /// (1 the game's)
  void vrFsrSetColour(float cool, float saturation);

  /// 30/11 (the Warthog's turning comfort): the eyes' edges darkened by this share (0-1) in FSR 1's final pass; it lapses 0.25 s after
  /// the last call (each frame while wanted)
  void vrFsrSetVignette(float amount);

  /// 03/12 (user: vehicle third person sickness; vr_ride_comfort.cpp): a thin light rounded rectangle (70 x 56 degrees, 1.5 m away) and two
  /// level ticks drawn on each eye in FSR 1's last pass, locked to the head; its opacity 0..1, asked every frame (gone 0.25 s after the last ask)
  void vrFsrSetRestFrame(float opacity);
  /// 04/12 (vr_ride_comfort.cpp, the reposition camera): the whole picture darkened by this share (1 black), asked every frame (0 after 0.25 s)
  void vrFsrSetBlink(float amount);
  /// 04/12 (user: New Vegas Drivables' thermal view in our Vertibird; vr_thermal.cpp): both eyes drawn as a thermal camera in FSR 1's last pass
  /// (its palette ported from the mod's Thermal.fx, GPL-3): \p mode 0 off, 1 white hot, 2 black hot, 3 (05/12) green marks; asked every frame (off 0.25 s after the last
  /// ask); \p seconds moves its grain. Needs FSR 1's pass (d3d9.vrFsr): without it nothing is drawn (vrFsrThermalDrawn stays)
  void vrFsrSetThermal(uint32_t mode, float seconds);
  /// 04/12: how many final passes (eyes) have drawn the thermal view so far
  uint64_t vrFsrThermalDrawn();
  /// 04/12 later (user: "people and creatures must glow"; vr_thermal_heat.cpp): this eye's warm bodies' mask, set just before its
  /// vrFsrUpscale (null: none, the brightness only); blurred and lit by the mod's ThermalLevel in the last pass
  void vrFsrSetThermalHeat(IDirect3DTexture9* heat);
  /// 04/12 later: how many final passes have drawn the thermal view WITH a warm bodies' mask so far
  uint64_t vrFsrThermalHeatDrawn();
  /// 03/12: how many final passes have drawn it so far; FSR 1 running (not off, not failed)
  uint64_t vrFsrRestFrameDrawn();
  bool vrFsrActive();

  /// 19/11 (the VR menu's "Anti-serrilhado" = SMAA): SMAA 1x (iryoku/smaa, MIT, High) on each eye before FSR 1
  void vrFsrSetSmaa(bool on);

  /**
   * \brief 01/12 (MODWVR 1.2's "Fov Render", fnv-re/modwvr12-fovrender.md): FOVEATED UPSCALING, not foveated drawing. The game still draws the
   *    whole eye; FSR 1's enlargement (EASU) runs only inside a window round the eye's straight-ahead line, the rest of the picture is a plain
   *    linear stretch (RCAS / CAS and the colour still on the whole picture). \p percent 0..100 in steps of 5 (0 = off), as his setter 0x100b4fb0;
   *    the window as his 0x105f83c0: s = 1 - (pct - 50) / 100 above 50 (0.85 at 65, 0.60 at 90, 0.50 at 100), s = 1 at 50, below 50 the window
   *    pushed toward the whole picture by t = 1 - pct / 50; its edges tan(angle) x s (left eye: outer to the left, inner to the right; the right eye
   *    mirrored; up, down), in the eye's own tangents; 16 px margin, at least 64 x 64 (his 0x105fe6e0). d3d9.vrFovRender (0 = off in the code; his default is 65, the user runs 90),
   *    d3d9.vrFovRenderAngles "inner outer up down" degrees (30 each, his). Saves FSR 1's EASU (and RCAS, without a colour change) time only (the draw size is untouched). His edge pass (its own shader with
   *    smooth 0.5 / steady 0.9) is an undecoded blob: the edges here are OUR plain linear stretch, his smooth / steady are not used
   */
  void vrFsrSetFovRender(int32_t percent, const char* by);
  int32_t vrFsrFovRender();
  void vrFsrSetFovRenderAngles(float inner, float outer, float up, float down);
  /// 08/12 (fsr4-0812, "Imagem: como o MODWVR (FSR 4)"): the same window as UV (0..1, top-left origin) of a picture drawn with these tangents
  /// (left / bottom negative) for \p eye; false when Fov Render is off (the external upscaler then works on the whole eye)
  bool vrFsrFovWindowUv(uint32_t eye, float l, float r, float t, float b, float& u0, float& v0, float& u1, float& v1);
  /// 08/12 (marks1649-0812, d3d9.vrFovRenderSight): while a sight is up (our tank's seat and its HUD, the Warthog's turret sight, a scope
  /// sighted through, the binoculars' / power armour's glass) the window above is made with this Fov Render percentage instead (when lower;
  /// 0 = the whole eye through the external upscaler; -1 = off). Lines 'VR: Image (MODWVR FSR 4): a sight up ...' on each change
  void vrFsrSetSightFovRender(int32_t percent);
  /// The eye about to be enlarged and its field of view (radians, OpenXR's signs), set just before vrFsrUpscale
  void vrFsrSetEyeFov(uint32_t eye, float angleLeft, float angleRight, float angleUp, float angleDown);

  /**
   * \brief Enlarges the whole of \c source into the whole of \c destination
   *
   * \returns \c false if it was not done (the caller copies the plain way)
   */
  bool vrFsrUpscale(IDirect3DDevice9* device, IDirect3DSurface9* source, IDirect3DSurface9* destination);
  /// 08/12 (asyncfix0812, d3d9.vrFsr2FallbackColumns): the next vrFsrUpscale reads only these columns of its source (the eye's own columns
  /// of a drawing widened for the temporal upscaler); off = the whole source (as before). Set just before, cleared just after
  void vrFsrSetSourceColumns(bool on, uint32_t x, uint32_t w);

  /// 05/12 (fsr-certo-0512, d3d9.vrImageMode 1): FSR 1's final pass over an eye FSR 3.1 made (its sharpening 0, its colour left to
  /// FSR 3.1's pass): the tunnel, the rest frame, the blink, the thermal view / night vision / marks (vrFsrSetThermalHeat before)
  bool vrFsrPostEffects(IDirect3DDevice9* device, IDirect3DSurface9* eye);

  /// 08/12 (hostasync0812): FSR 1's final pass would draw into the eye this frame (the async external upscaler then leaves the frame to FSR 1)
  bool vrFsrPostNeedsEye();

  // 05/12 round 4 (upscaler): FSR 1's shaders made on a main-menu / loading frame
  void vrFsrWarmup(IDirect3DDevice9* device);

  /// 27/10: d3d9.vrPhysicsGrab (holding world objects with the hands), read with the other options
  void vrSetPhysicsGrabWanted(bool wanted);
  bool vrPhysicsGrabWanted();

}
