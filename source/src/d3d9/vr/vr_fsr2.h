#pragma once

#include <cstdint>
#include <string>

#include "../d3d9_include.h"

#include "vr_game_space.h"
#include "vr_game_camera.h"

namespace dxvk {

  /**
   * \brief 07/11 (user: the other VR mod's FSR): AMD's FSR 2 (FidelityFX FSR 2.2.1, MIT), temporal: each eye drawn
   *    smaller (d3d9.vrRenderScale) with the camera moved by a fraction of a pixel each frame, the frames gathered
   *    into the eye's image by FSR 2 from the depth and the motion of each pixel (the head's and the walking's,
   *    from the two cameras: what moves on its own is not seen)
   *
   * Recorded into a Vulkan command buffer of its own on the game's device (DXVK's), submitted on its queue after the
   * game's drawing of the eye; d3d9.vrFsr2 turns it on (at the game's start: the depth must be readable),
   * d3d9.vrFsr2Sharpness its sharpening. Anything failing leaves the eyes to FSR 1 or the plain copy.
   */
  struct VrFsr2View {
    VrGameCameraPose pose;
    VrGameFrustum    frustum;    ///< Without the frame's jitter
    float            nearPlane = 0.0f;
    float            farPlane  = 0.0f;
  };

  void vrFsr2Configure(bool enabled, float sharpness);

  /// 07/11: the VR menu's colour (FSR 1's, now after FSR 2) and sharpness
  void vrFsr2SetColour(float cool, float saturation);
  void vrFsr2SetSharpness(float sharpness);

  /// 19/11: diagnosis of the trembling picture (d3d9.vrFsr2Jitter, d3d9.vrFsr2JitterTell, d3d9.vrFsr2MotionVectors)
  /// 19/11: nearer than this (m) reactive for FSR (0 none); the vectors checked against the colour
  void vrFsr2SetNear(float metres, bool check);

  /// 19/11: the eye's frustum widened across to square pixels in a target of this width / height (FSR crops the eye back)
  void vrFsr2Widen(VrGameFrustum& frustum, float aspect);
  /// 08/12 (asyncfix0812, d3d9.vrFsr2FallbackColumns): what vrFsr2Widen made of \p view (its unjittered eye frustum) in a target of
  /// \p targetW x \p targetH: the eye's own columns (whole pixels, as the temporal upscaler crops them) and the lenses of that drawing (\p full the
  /// widened one, \p colour the columns', \p eyeLens the eye's). False when the eyes are not drawn widened (no temporal upscaler / no crop)
  bool vrFsr2ColumnsOf(const VrGameFrustum& view, uint32_t targetW, uint32_t targetH, uint32_t& x, uint32_t& w,
                       float full[4], float colour[4], float eyeLens[4]);
  /// 08/12 (asyncfix0812): d3d9.vrFsr2FallbackColumns (True; False = FSR 1 enlarges the whole widened drawing, as before)
  void vrFsr2SetFallbackColumns(bool on);
  void vrFsr2SetCrop(bool crop);
  /// 19/11: 2 FSR 2.2, 3 FSR 3.1 (the VR menu's Upscaler)
  void vrFsr2SetVersion(uint32_t version);
  /// 19/11: the VR menu's FSR 3.1 rows that apply at once
  void vrFsr2SetLive(float sharpness, float reactive, float nearMetres, bool jitter, float velocity, bool resetOnJump);
  void vrFsr2SetLodBiasValue(float bias);
  /// 19/11: the menu's extra CAS after FSR 3.1 (0 off)
  void vrFsr2SetExtraCas(float strength);
  /// 19/11: the menu's "Limpar pontos pretos": what FSR reads cleaned of NaN / infinite (the depth, the vectors)
  void vrFsr2SetCleanDots(bool on);
  /// 19/11: the game's MSAA with FSR 3.1 (1 none, 2, 4)
  void vrFsr2SetGameMsaa(uint32_t samples);
  /// 19/11 (item C): the eye's HDR scene copied before (0) and after (1) its transparent draws (vr_render_passes); the menu's
  /// "Reativo de particulas/agua" strength (0 off)
  void vrFsr2CaptureScene(uint32_t eye, uint32_t which);
  void vrFsr2SetTransparency(float strength);
  /// 19/11 (item B): the hands (grip poses) in the game's world this frame; the menu's "Maos/arma com movimento"
  void vrFsr2SetHands(const VrGameCameraPose hands[2], const bool valid[2]);
  void vrFsr2SetHandMotion(bool on);
  /// 19/11: the menu's soft foliage / fences (the alpha test's reference moved a little each frame, FSR averages it)
  void vrFsr2SetSoftAlpha(bool on);
  /// 19/11: AMD's LOD bias for the drawn scale (0 none)
  void vrFsr2SetLodBias(float drawnScale);

  /// 19/11: the camera the scene pass draws the eye with (vr_render_passes), used for the motion vectors
  void vrFsr2NoteSceneCamera(uint32_t eye, const VrGameCameraState& camera);

  void vrFsr2SetDiagnosis(float jitterScale, const std::string& tell, bool zeroMotion, bool squarePixels);

  /// 07/11: a test chosen in the VR menu (0 as made, 1 no motion, 2 no jitter, 3-5 the jitter reversed: both, Y, X)
  void vrFsr2SetTest(uint32_t test);
  uint32_t vrFsr2Test();

  /// Asked for (the depth and the game's images readable by shaders from the start)
  bool vrFsr2Wanted();

  /// The frame's sub-pixel move of the camera, added to a frustum (nothing until the first eye is enlarged)
  void vrFsr2Jitter(VrGameFrustum& frustum);

  /// 19/11 (the wobble): the frustum this eye was set to draw with (widened and jittered), against the one the scene used
  void vrFsr2NoteMeant(uint32_t eye, const VrGameFrustum& frustum);
  /// 08/12 (fgfsr4-0812, d3d9.vrFrameGenTemporalLens): the last upscaled eye's lenses as tangents (left right top bottom): \p full the game's
  /// whole drawing without its jitter (widened to the target with the eye's columns), \p colour what the output picture covers (the eye's
  /// own columns), \p eyeLens the eye's own frustum; \p crop: drawn widened. False before the first upscaled eye
  bool vrFsr2LensOf(uint32_t eye, float full[4], float colour[4], float eyeLens[4], bool& crop);

  /// 19/11 (the wobble): FSR 3.1's told values tried from dxvk.conf (see vrFsr3SetDiagnosis)
  void vrFsr2SetDump(bool on);
  /// 11/12 (fsr31onda-1112, d3d9.vrFsr31NativeDump): the native way's burst dump (see vr_fsr2.cpp)
  void vrFsr2SetNativeDump(bool on);
  /// 11/12 (fsr31dumpcedo-1112, d3d9.vrFsr31NativeDumpFrames): the bursts' first frames ("300 900 1800")
  void vrFsr2SetNativeDumpFrames(const std::string& frames);

  /// 19/11: the scene's depth copied right after the first-person pass (vr_render_passes), for FSR (d3d9.vrFsr3KeepSceneDepth)
  void vrFsr2KeepSceneDepth(uint32_t eye);
  void vrFsr2SetKeepSceneDepth(bool on);

  void vrFsr2SetFsr3Diagnosis(bool debugView, float mvX, float mvY, bool depthInverted, bool depthInfinite, bool swapNearFar);

  /**
   * \brief Enlarges the eye drawn (\p color, its depth \p depth) into \p destination
   * \returns \c false if it was not done (the caller copies another way)
   */
  bool vrFsr2Upscale(IDirect3DDevice9* device, uint32_t eye, IDirect3DSurface9* color, IDirect3DSurface9* depth,
    IDirect3DSurface9* destination, const VrFsr2View& view);

  /// 05/12 (fsr-certo-0512, d3d9.vrImageMode 1): FSR 3.1 the MODWVR way: its settings held every frame, the hands' capsules reactive
  /// \p handReactive, RCAS \p sharpness, the game drawn 1 / \p ratio a side; the 5 s line
  void vrFsr2SetModwvrWay(bool on, float handReactive, float sharpness, float ratio, const char* name);

  /// 05/12: FSR 3.1 the MODWVR way is drawing the eyes
  bool vrFsr2ModwvrWay();

  /// 05/12 stage 1 (dlss-helper-analise.md): the MODWVR way's inputs given to the 64-bit upscaler host (FSR 4 / DLSS) instead of an
  /// FFX context in the game (that stays locked); no transparency mask, no near-distance mask (the per-draw mask comes later)
  void vrFsr2SetHostWay(bool on);

  // 06/12 round 9: riding (the cabin rides with the camera: 'not moved' under d3d9.vrFsr2VehicleAttachedMetres), and the memory guard's file
  void vrFsr2SetRiding(bool riding);
  void vrFsr2SetVehicleAttached(float metres);
  bool vrFsr2MemoryLowLastTime(std::string& why);
  int vrFsr2MemoryStep();   // 06/12 round 10

  // 05/12 (FSR 4 quality round): the external upscaler's own sharpening (FSR 4's RCAS, 0 off .. 1), live
  void vrFsr2SetHostSharpness(float sharpness);

  /// 08/12 (fsr4-0812, "Imagem: como o MODWVR (FSR 4)"): extra CAS and the hands' reactive held at 0; the Fov Render window sent to the host
  void vrFsr2SetModwvrImage(bool on);
  /// 08/12 (eyeshape0812, d3d9.vrModwvrEyeShape): the eye's own frustum drawn over the whole (4:3) target, non-square pixels, no widening;
  /// FSR / the host given the whole target (no columns thrown away), its output the eye's size. Set once before the first frame
  void vrFsr2SetEyeShape(bool on);
  /// 11/12 (fsr31nativo-1112, d3d9.vrFsr31Native): MODWVR's native FSR 3.1.4 in the game (no host): RCAS \p sharpness, no reactive / extra CAS /
  /// soft foliage, the object motion read, contexts DYNAMIC_RESOLUTION only, the FFX descriptor pool \p poolPerSet a type a set; 'VR: Stats fsr31native'
  void vrFsr2SetNative(bool on, float sharpness, uint32_t poolPerSet);
  bool vrFsr2Native();
  // 11/12 (fsr31igual-1112): the parts of MODWVR's native FSR the first build lacked (each its own dxvk.conf key, read in vr_system.cpp):
  // his output lobe instead of FFX's RCAS, no 'attached' cabin while riding, his vertical FOV, the reactive draws' and the body-motion
  // flags in the motion pass
  void vrFsr2SetNativeParity(bool ownSharpen, bool noAttached, bool hisFov, bool reactive, bool bodyMotion);

  // 05/12 round 4: on a main-menu / loading frame (vr_stereo_renderer renderPanelFrame): FSR temporal's Vulkan work made ahead
  void vrFsr2Warmup(IDirect3DDevice9* device);

  // 05/12 round 3 (item 3): right before the panels (vr_stereo_renderer): a timestamp submission that proves (or not) the panels come
  // after each eye's copy of the host's result on the GPU; logged every 900 frames ("panel order")
  void vrFsr2PanelProbe(IDirect3DDevice9* device);

  /// Both eyes done: the next frame's jitter
  void vrFsr2EndFrame();

}
