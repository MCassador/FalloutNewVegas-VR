#pragma once

// 10/12 (replay1012, d3d9.vrSecondEyeReplay, default False): the right eye's world scene drawn by repeating the left eye's, as MODWVR
// does it (its DXVK: StereoBeginPass / StereoReplay, the plugin's "U draw" -> "L capture" -> "R replay"); rewritten here for our renderer.
// The game walks and draws the world scene (RenderScenePreResolveDepth + PostResolveDepth) once, for the left eye; DXVK keeps the commands
// it recorded (kept CS chunks) and runs them again for the right eye, with the camera's constants rewritten: the clip rows (ModelViewProj
// and the like), the view rows (WorldView and the like) and the eye's place (EyePosition and the like) of every draw, worked out from the
// left eye's values and the right eye's place in the left eye's view axes (the eyes parallel). The right eye's game call runs with its
// draws left out (its accumulator empty: the right eye's culling registers nothing on a replayed frame).
// Each pass falls back to the old way (the game draws the right eye) when the replay cannot be proven right: the eyes turned apart, a
// shader without a known rule, a matrix that is not a camera's, an eye point not found, fixed-function transforms, clip planes, the actor
// mask (frame gen's object motion) drawing in the pass, a texture upload in the pass, the lens mask cleared in the pass.
// Lines: 'VR: Second-eye replay ON/off' at the start, 'VR: Stats replay' every 5 s, 'VR: Stats replay_check' with
// d3d9.vrSecondEyeReplayCheck (the rewritten constants against the ones the game makes for the right eye, one frame in 5 s).
// This file: the shader rules and the rewrite (plain C++); vr_second_eye_replay_dev.cpp: the device's side (recording and replay).

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dxvk {

  enum class VrRepKind : uint8_t {
    Clip,        // clip rows (4): x, y, z, w of the clip position
    View,        // view rows (2 to 4): x right, y up, z forward
    EyePoint,    // the eye's place (xyz)
    Direction,   // a direction tied to the camera (unchanged: the eyes are parallel)
    Other,
  };

  struct VrRepItem {
    VrRepKind   kind  = VrRepKind::Other;
    bool        main  = false;   // the draw's own clip rows (not the frame before's)
    uint16_t    reg   = 0;
    uint16_t    count = 0;
    std::string name;
  };

  struct VrRepShaderRule {
    bool        pixel   = false;
    bool        ok      = false;     // the shader's camera constants known (else why)
    std::string why;                 // 10/12 (replay1012b): with the register / constant that was missing
    std::string id;                  // 10/12 (replay1012b): the shader's name in the game's packages (NNN/NAME) or its hash
    uint32_t    readMax = 0;         // the highest float register read + 1
    std::vector<VrRepItem> items;    // the camera's constants, clip rows first
    std::vector<VrRepItem> names;    // every float constant of the shader's table (for the check's report)
    std::vector<bool> readMask;      // 10/12 (replay1012d): the float registers the shader reads from the API (not its defs)
    const char* table = nullptr;     // 10/12 (replay1012d): a shader without CTAB, its table from ours (vr_second_eye_replay.cpp)

    const char* nameOf(uint32_t reg) const;
  };

  // The rule of a shader's bytecode (SM 1 to 3): its constant table (CTAB) and the registers it reads
  std::shared_ptr<const VrRepShaderRule> vrRepAnalyzeShader(const void* bytecode, size_t bytes);

  // 10/12 (replay1012b): a shader's name, from the game's packages (Data\Shaders\shaderpackage*.sdp, read once at the first call):
  // "002/SKY.vso" (package and entry), else "h" and the bytecode's FNV-1a hash
  std::string vrRepShaderName(const void* bytecode, size_t bytes);
  size_t vrRepShaderNamesKnown();

  // The two eyes of a recording
  struct VrRepEyes {
    double d[3] = { };           // the right eye's place in the left eye's view axes: right, up, forward (game units)
    double hxL = 1.0, cxL = 0.0, hyL = 1.0, cyL = 0.0;   // (r - l) / 2, (r + l) / 2, (t - b) / 2, (t + b) / 2 (tangents)
    double hxR = 1.0, cxR = 0.0, hyR = 1.0, cyR = 0.0;
    double posL[3] = { }, posR[3] = { };                // world
  };

  struct VrRepPatch {
    uint16_t reg;
    float    v[4];
  };

  // The draw's model -> left-eye view rows (from its clip rows), s2 = the model's scale squared
  struct VrRepXform {
    bool   valid = false;
    // 10/12 (replay1012c): the model's origin at the eye (the sky: the game puts it on the camera each frame, for each eye). Then the
    // draw is the same for both eyes but the projection (no eye offset: the sky at infinity, as the game draws it for the right eye)
    bool   centered = false;
    double vx[4] = { }, vy[4] = { }, vz[4] = { };
    double s2 = 1.0;
  };

  enum VrRepReason : uint32_t {
    VrRepOff,
    VrRepNoSinglePass,
    VrRepEyesTurned,
    VrRepRightMoved,
    VrRepNotWorld,
    VrRepShaderUnknown,
    VrRepNotCamera,
    VrRepEyePoint,
    VrRepViewRows,
    VrRepFixedFunction,
    VrRepClipPlanes,
    VrRepActorMask,
    VrRepUpload,
    VrRepLensMask,
    VrRepPartMissing,
    VrRepCheckFrame,
    VrRepSessionOff,
    VrRepNoDraws,
    VrRepReasonCount
  };

  const char* vrRepReasonName(uint32_t reason);

  // The right eye's values of the rule's registers (\p c the API's float constants, \p regs of them). \p xf in: the vertex shader's
  // (for a pixel shader), out: the clip rows' (for a vertex shader). VrRepReasonCount when all is proven, else the reason (\p failName
  // the constant's name)
  uint32_t vrRepRewrite(const VrRepShaderRule& rule, const float* c, uint32_t regs, const VrRepEyes& eyes,
    VrRepXform& xf, std::vector<VrRepPatch>& out, const char** failName);

  // A camera as vr_render_passes.cpp keeps it: rotation (row-major, columns forward, up, right), place, frustum (l, r, t, b, near, far)
  struct VrRepCamera {
    double rot[9] = { };
    double pos[3] = { };
    double fr[6]  = { };
  };

  // Configuration (vr_system.cpp) and the hooks of vr_render_passes.cpp (vr_second_eye_replay_dev.cpp)
  void vrRepConfigure(bool on, bool check);
  bool vrRepOn();

  // The left eye's culling with the planes of both eyes done (single pass): its camera and the right eye's foreseen one
  void vrRepNoteLeft(uint64_t frame, const VrRepCamera& left, const VrRepCamera& right);
  // The left eye's scene pass (part 0 Pre, 1 Post): begin / end recording (\p worldCamera: the eye's own world camera)
  bool vrRepLeftBegin(uint32_t part, uint64_t frame, bool worldCamera);
  void vrRepLeftEnd(uint32_t part, double ms);
  void vrRepLeftPlain(uint32_t part, double ms);
  // The right eye's culling (single pass, its view inside the planes): true = replayed this frame (register nothing)
  bool vrRepRightDecide(uint64_t frame, const VrRepCamera& right);
  // The right eye's scene pass: true = replay it (then call the game with its draws left out, then vrRepRightEnd)
  bool vrRepRightBegin(uint32_t part, uint64_t frame);
  void vrRepRightEnd(uint32_t part, bool replayed, double ms);

  // d3d9_device.cpp: the right eye's game call while its draws are left out
  extern bool     g_vrRepSuppress;
  extern uint64_t g_vrRepSuppressed;

}
