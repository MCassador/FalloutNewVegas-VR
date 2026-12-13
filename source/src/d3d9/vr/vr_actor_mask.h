#pragma once

#include <string>

#include <cstdint>

#include "../d3d9_include.h"

namespace dxvk {

  /**
   * 05/12 round 3 (the user: far NPCs smeared "like slow motion" with FSR 4): the pixels of the skinned draws (people, creatures)
   * of each eye's scene marked in a mask the size of the game's target, for the external upscaler (vr_fsr2 hands it on as reactive).
   * Each skinned draw of the eye's scene pass is drawn a second time into the mask (same vertex shader, depth tested LESSEQUAL
   * against what it just wrote, no depth write). Off unless d3d9.vrUpscalerHostActorMask > 0.
   */

  // d3d9_device.cpp: true while an eye's scene pass draws with the mask on
  extern bool g_vrActorMaskNow;

  void vrActorMaskConfigure(float reactive);

  // 05/12 round 3 step 2 (d3d9.vrUpscalerHostActorVectors): each skinned geometry of the eye's scene gets a number in the mask (red,
  // n / 255) and its world transform now and one frame before, for vectors of its own (rigid: the whole geometry moves as one)
  void vrActorMaskConfigureVectors(bool on);
  bool vrActorMaskVectors();

  struct VrActorXf {
    float rot[9];      // NiMatrix3, rows
    float pos[3];
    float scale;
  };

  struct VrActorEntry {
    VrActorXf now, before;
    bool      hasBefore;
  };

  // this eye's table (index 0 = number 1); count 0 = none
  const VrActorEntry* vrActorMaskTable(uint32_t& count);

  // vr_fsr2.cpp, once a stereo frame: this frame's transforms become "one frame before"
  void vrActorMaskEndFrame();

  // 05/12 round 4 (d3d9_device.cpp, scene pass, vectors on): this non-skinned draw's geometry moved since the frame before
  bool vrActorMaskMovingStatic();

  float vrActorMaskReactive();

  // vr_render_passes.cpp: around the eye's scene pass
  void vrActorMaskSceneBegin(uint32_t eye);
  void vrActorMaskSceneEnd();

  // 08/12 (objmv0812, d3d9.vrObjectMotionVectors; vr_object_motion.cpp): the mask becomes A16B16G16R16F with each marked draw's own
  // (previous - current) drawn pixels in red / green, 1 in blue where that vector is valid, 1 in alpha for every marked pixel
  void vrActorMaskConfigureObjectMotion(bool on, uint32_t maxDraws);
  bool vrActorMaskObjectMotion();
  // vr_render_passes.cpp: around the eye's first-person pass (does nothing unless object motion is on; the mask is not cleared)
  void vrActorMaskFirstPersonBegin(uint32_t eye);
  void vrActorMaskFirstPersonEnd();
  // 08/12 (marks1649-0812, d3d9.vrFrameGenNearDraw): every first-person draw marked with alpha 2 (the frame gen's near draw); the draws not
  // skinned and not moved (the gun held still) only into alpha, so the upscaler's motion pass sees no change but its alpha test (> 0.5)
  void vrActorMaskSetFirstPersonMark(bool on);
  // d3d9_device.cpp: in the first-person pass with the mark on, a draw neither skinned nor moved still goes to the mask (alpha only)
  bool vrActorMaskFirstPersonAll();
  // vr_framegen.cpp's 'VR: Stats fgmarks': first-person draws marked 2 and of them the alpha-only ones since the last call
  void vrActorMaskTakeFirstPersonMarks(uint64_t& marked, uint64_t& forced);

  // d3d9_device.cpp: after a skinned DrawIndexedPrimitive in the scene pass (vsMajor: the bound vertex shader's version, 0 fixed)
  void vrActorMaskDraw(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, INT base, UINT minIndex, UINT vertices, UINT start, UINT count,
    uint32_t vsMajor, bool skinned = true);

  // vr_fsr2.cpp: the mask (nullptr: none) and the draws it got since the last call; the game target's size it is made at
  // 11/12 (fsr31igual-1112): MODWVR's draw classes by shader name with his native FSR (vr_actor_mask.cpp)
  extern bool g_vrActorMaskNative;
  void vrActorMaskConfigureNative(bool reactive, bool animated, bool body, bool alphaTest);
  int vrActorMaskNativeClass(IDirect3DDevice9* device);   // 0 none, 1 animated, 2 masked (reactive), 3 left out
  void vrActorMaskReactiveDraw(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, INT base, UINT minIndex, UINT vertices, UINT start, UINT count,
    uint32_t vsMajor);
  void vrActorMaskNoteAnimatedDraw();
  std::string vrActorMaskNativeStatsText();

  IDirect3DTexture9* vrActorMaskTake(uint32_t& draws);
  // 08/12 (fgmarks0812, d3d9.vrFrameGenObjectMotion; vr_framegen.cpp at the eye's end): the mask with object motion on (nullptr: none),
  // not taken (the draws count stays for vr_fsr2)
  IDirect3DTexture9* vrActorMaskPeek(uint32_t eye);
  void vrActorMaskSetTargetSize(uint32_t width, uint32_t height);

  // 10/12 (npcfg1012, d3d9.vrObjectMotionFsr1): the object-motion mask also with the FSR 1 image path, ONLY for the Frame Gen (MODWVR's
  // velIn): FSR 1 never reads it. Drawn only while the Frame Gen captures eyes (vrFrameGenCapture feeds it every eye: the game's eye
  // target's size and MSAA; no feed for 2 frames = no mask draws). With the game's MSAA the mask is a multisampled render target of
  // that MSAA (the game's depth tests it), resolved by the Frame Gen's own StretchRect copy. No reactive mask, nothing to vr_fsr2.
  void vrActorMaskConfigureFsr1(bool on);
  // the mode is on (object motion on, not failed): vr_render_passes calls the scene / first-person begins with it, as with vrFsr2Wanted
  bool vrActorMaskFsr1On();
  // vr_framegen.cpp at each eye's capture (Frame Gen on): the game's eye depth's size and MSAA; \p usable false: the Frame Gen cannot read
  // that MSAA (nothing drawn)
  void vrActorMaskFsr1Feed(uint32_t width, uint32_t height, D3DMULTISAMPLE_TYPE samples, bool usable);
  // vr_framegen.cpp: the mask's drawn surface for this eye (multisampled with the game's MSAA), nullptr: none; not AddRef'd
  IDirect3DSurface9* vrActorMaskPeekSurface(uint32_t eye);

}
