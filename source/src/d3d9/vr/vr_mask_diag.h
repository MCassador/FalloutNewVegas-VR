#pragma once

// 05/12 (dlss-helper-analise.md 4): MEASURE ONLY - which of the game's pass groups after the depth resolve changes how much of the
// eye's picture. FSR 3.1's transparency mask (item C) compared the scene before and after ALL of RenderScenePostResolveDepth and
// marked 80-89 % of the picture; this splits that change by group (water/refraction, the two blended ranges, the sorted alpha
// passes, the depth-off group) on one frame in N, from small copies read back a few frames later. Nothing drawn changes.
// d3d9.vrMaskDiag (False), d3d9.vrMaskDiagEvery (90; one eye per sampled frame, in turn).
// 05/12 v2 (the 18:07 session: all of the change was in the sorted alpha passes, 0x00B65D78): with the same key, every draw of those
// passes on a sampled eye gets a D3D9 occlusion query; a few samples later the pixels each covered are added up by geometry name, its
// parent's name, the game's shader and property classes, the pass type and the blend state, and the largest are logged every 5 s.

#include <cstdint>

#include "../d3d9_include.h"

namespace dxvk {

  void vrMaskDiagConfigure(bool on, uint32_t every);

  // 05/12 round 3 step 2: the geometry (NiGeometry*) the game is drawing a pass of right now (nullptr outside one), once
  // vrMaskDiagInstallPassHook took the 9 RenderPassImmediately calls (with or without the diagnostic)
  extern void* g_vrPassGeometry;
  bool vrMaskDiagInstallPassHook();

  void vrMaskDiagSetDevice(IDirect3DDevice9* device);

  // around the eye's RenderScenePostResolveDepth (vr_render_passes.cpp sceneDrawPostHook)
  void vrMaskDiagSceneBegin(uint32_t eye);
  void vrMaskDiagSceneEnd(uint32_t eye);

}
