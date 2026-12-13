#pragma once

// 10/12 (gpupass1012, d3d9.vrGpuPassTimes, default False; MEASURE ONLY, nothing drawn changes): where the GPU's time of each eye goes.
// Timestamps on the game's queue (D3D9 timestamp queries, read 6 frames later, never waited for) at the boundaries of the game's passes
// (shadows, water, scene, first person, image space, interface) and of ours (the eye's capture: FSR temporal / FSR 1 / plain copy, the
// frame gen's capture, the host's eye; the menu / panels; the submit). Each stretch between two marks belongs to the zone open at its
// start ('eye_unmarked' = inside an eye but in no zone). Draws, render target 0 sets, clears and StretchRect / ColorFill counted per zone.
// Line 'VR: Stats gpupass' every 5 s (zones by ms an eye, biggest first) and 'VR: Stats gpupass_sum' (the window's summary).

#include <cstdint>

#include "../d3d9_include.h"

namespace dxvk {

  extern bool     g_vrGpuPassOn;
  // d3d9_device.cpp (only while on): 0 draws, 1 render target 0 sets, 2 clears, 3 StretchRect + ColorFill
  extern uint64_t g_vrGpuPassCounts[4];

  void vrGpuPassConfigure(bool on);

  // vr_stereo_renderer.cpp renderFrame: before the left eye / after the submit; around each eye
  void vrGpuPassFrameBegin(IDirect3DDevice9* device);
  void vrGpuPassFrameEnd();
  void vrGpuPassEyeBegin(uint32_t eye);
  void vrGpuPassEyeEnd(uint32_t eye);

  // a zone (\p label a string literal: kept by pointer); the token goes back to vrGpuPassPop (~0u: not marked)
  uint32_t vrGpuPassPush(const char* label, bool ours);
  void vrGpuPassPop(uint32_t token);

  struct VrGpuZone {
    uint32_t token;
    VrGpuZone(const char* label, bool ours) : token(g_vrGpuPassOn ? vrGpuPassPush(label, ours) : ~0u) { }
    ~VrGpuZone() { if (token != ~0u) vrGpuPassPop(token); }
    VrGpuZone(const VrGpuZone&) = delete;
    VrGpuZone& operator = (const VrGpuZone&) = delete;
  };

}
