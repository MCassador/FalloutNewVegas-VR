#pragma once

#include <cstdint>
#include <string>

#include <vulkan/vulkan.h>

/**
 * 19/11 (user: "FSR 2 does not serve; do FSR 3.1, as MODWVR"): AMD's FSR 3.1 upscaler (FidelityFX SDK, MIT, vr/fsr3) on the
 * game's Vulkan device (DXVK's), one context per eye; used by vr_fsr2.cpp in place of FSR 2.2 when the VR menu's Upscaler
 * is FSR 3.1, with the same inputs (the eye's columns, its depth, the motion vectors and reactive mask of FNVVR's own pass).
 * Built in its own library (C++20, the SDK's types): only plain Vulkan types cross this header.
 */
struct VrFsr3Image {
  VkImage  image  = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  uint32_t width  = 0;
  uint32_t height = 0;
};

struct VrFsr3Frame {
  VrFsr3Image color, depth, motion, reactive, output;
  float    jitterX = 0.0f, jitterY = 0.0f;   ///< Render px, as FSR 3 has it (unjittered = centre - jitter)
  float    motionScaleX = 1.0f, motionScaleY = 1.0f;
  float    sharpness = 0.0f;
  float    frameMs = 11.0f;
  bool     reset = false;
  float    nearPlane = 1.0f, farPlane = 1000.0f;
  float    fovY = 1.5f;
  float    metresPerUnit = 1.0f / 70.0f;
  float    velocityFactor = 1.0f;   ///< 19/11: FSR 3.1's fVelocityFactor (0 steadier bright pixels, 1 AMD's)
  bool     debugView = false;       ///< 11/12 (fsr31onda-1112): FFX's debug view drawn into this frame's output (the native way's burst dump)
};

/// Made for this eye at these sizes (again when they change); \p error says why not
bool vrFsr3Prepare(uint32_t eye, VkDevice device, VkPhysicalDevice physical, PFN_vkGetDeviceProcAddr getDeviceProcAddr,
  uint32_t renderWidth, uint32_t renderHeight, uint32_t outputWidth, uint32_t outputHeight, std::string& error);

/// Records FSR 3.1's passes into \p cmd
bool vrFsr3Dispatch(uint32_t eye, VkCommandBuffer cmd, const VrFsr3Frame& frame, std::string& error);

/// FSR 3.1's own jitter (Halton 2,3) for this frame
void vrFsr3Jitter(int32_t index, uint32_t renderWidth, uint32_t outputWidth, float& x, float& y);

/// The last message the SDK gave
std::string vrFsr3LastMessage();

/// 11/12 (fsr31nativo-1112, d3d9.vrFsr31Native): MODWVR's native FSR 3.1.4: contexts made with DYNAMIC_RESOLUTION only, its dispatch
/// clamps, no diagnosis; the FFX Vulkan backend's descriptor pool sized \p poolPerSet descriptors of each type per set (0 = AMD's 512:
/// ~500 MB of the 32-bit address space a context). Set before the contexts are made
void vrFsr3SetNative(bool on, uint32_t poolPerSet);
bool vrFsr3Native();
void vrFsr3SetNativeOwnSharpen(bool on);   // 11/12 (fsr31igual-1112)
/// 11/12 (fsr31shaders-1112, d3d9.vrFsr31NativeShadersModwvr, True): the native way's passes from MODWVR's own set (AMD's FFX 3.1.4
/// SPIR-V, taken from his MODWVR.dll by fsr3/gen_fsr3_modwvr_shaders.py); False = ours (FFX 3.1.6 HLSL through glslang). Before the contexts
void vrFsr3SetNativeShadersModwvr(bool on);

/// 19/11: how many times the SDK scheduled its debug view
uint32_t vrFsr3DebugViewRuns();

/// 05/12: what the two contexts hold on the card (the SDK's own count)
uint64_t vrFsr3MemoryBytes();

/// 19/11 (the wobble): what FSR 3.1 is told, tried from dxvk.conf: its debug view drawn into the eye
/// (d3d9.vrFsr3DebugView), the motion vectors' scale multiplied (d3d9.vrFsr3MvScale "x y"), the depth told as inverted /
/// with an infinite far plane (d3d9.vrFsr3DepthInverted / d3d9.vrFsr3DepthInfinite), near and far swapped (d3d9.vrFsr3SwapNearFar)
void vrFsr3SetDiagnosis(bool debugView, float mvX, float mvY, bool depthInverted, bool depthInfinite, bool swapNearFar);
