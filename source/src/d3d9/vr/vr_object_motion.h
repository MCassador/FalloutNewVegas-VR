#pragma once

// 08/12 (objmv0812, d3d9.vrObjectMotionVectors, default False): per-object motion vectors for the external upscaler (FSR 4) as MODWVR
// makes them ("object motion: %u moving draws ..."; its pixel shader reads "cur : TEXCOORD6, prev : TEXCOORD7"): each skinned draw
// and each draw whose geometry moved, in the eye's scene and first-person passes, is drawn again right after the game's own draw into
// the actor mask (vr_actor_mask.cpp, then A16B16G16R16F) with the game's vertex shader rewritten (vr_object_motion_patch.cpp) to run
// once with this frame's constants and once with the frame before's (the same geometry, the same eye, put at c128+), and our pixel
// shader writing (previous - current) in the drawn picture's pixels (jittered; vr_fsr2's motion pass takes the jitter out), 1 in blue
// where it is valid, 1 in alpha for every marked pixel. vr_fsr2_motion.comp uses it in place of the camera's motion there.

#include <cstdint>

#include "../d3d9_include.h"

namespace dxvk {

  // d3d9_device.cpp SetVertexShaderConstantF: the game's uploads noted (where the bone palettes are)
  extern bool g_vrObjMotionTrack;
  void vrObjMotionNoteVsConstants(uint32_t start, uint32_t count);

  void vrObjMotionConfigure(bool on, uint32_t maxDraws);
  bool vrObjMotionOn();

  // vr_actor_mask.cpp: the eye's scene pass begins (a new frame for that eye) / the first-person pass is on or off
  void vrObjMotionEyeBegin(uint32_t eye);
  void vrObjMotionFirstPerson(bool on);
  // 08/12 (marks1649-0812, d3d9.vrFrameGenNearDraw): the first-person pass's vectors drawn with alpha 2 (the frame gen's near draw)
  void vrObjMotionSetFirstPersonMark(bool on);

  // vr_actor_mask.cpp, before the second draw (the mask's target, states and pixel shader already set):
  // 1 = our shaders and the constants of the frame before bound (a vector draw), 0 = draw the plain mark (no vector for it),
  // -1 = no second draw (this geometry was already drawn into the mask this eye)
  int  vrObjMotionSetup(IDirect3DDevice9* device, uint32_t eye, void* geometry, bool skinned, INT base, UINT start, UINT count,
    uint32_t vsMajor, const D3DVIEWPORT9& viewport);
  void vrObjMotionRestore(IDirect3DDevice9* device);

  // vr_actor_mask.cpp: a draw left out before the setup (another target than the eye's)
  // 11/12 (fsr31igual-1112): MODWVR's textured variant of the vector draw (the game's alpha test kept on the texture's alpha)
  void vrObjMotionSetNativeAlphaTest(bool on);
  void vrObjMotionSetDrawAlphaTest(bool enabled, DWORD ref, DWORD func);
  uint64_t vrObjMotionTakeTexturedDraws();
  void vrObjMotionNotEyeTarget();
  // vr_actor_mask.cpp: the CPU time of one second draw (ours, all of it)
  void vrObjMotionCpu(double us);

  // vr_fsr2.cpp: the motion pass's check on the object-vector pixels (sums 27-30 of vr_fsr2_motion.comp): the check grid's pixels,
  // those with an object vector, and the colour error there with the object vectors / with the camera's motion / not moved (x 10000)
  void vrObjMotionNoteCheck(uint32_t eye, uint32_t gridPixels, uint32_t objPixels, uint32_t errObject, uint32_t errCamera, uint32_t errStill);

  // 08/12 (eyefault0812, vr_eye_fault.cpp): the eye's object-vector draws so far this frame and its frame count (read on the game's thread)
  void vrObjMotionEyeNow(uint32_t eye, uint32_t& draws, uint32_t& frame);

}
