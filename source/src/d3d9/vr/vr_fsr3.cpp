// FNVVR (19/11): AMD FSR 3.1 upscaler (FidelityFX SDK, MIT; vr/fsr3/LICENSE-FidelityFX-SDK.md) for each eye, on DXVK's own
// Vulkan device. Built with the SDK in its own library (vr/meson.build, vr_fsr3_lib); vr_fsr2.cpp gives it the eye's
// columns, depth, motion vectors and reactive mask exactly as it gives them to FSR 2.2. The way MODWVR feeds FSR 3: motion vectors by depth from the sample's jittered place, the sky by the turn only, a
// reactive mask at 0.9 (AMD's ceiling), the depth handed as drawn.

#include <cstdio>
#include <cstring>
#include <vector>

#include "vr_fsr3.h"

// 19/11: what the SDK got on its first dispatches (ffx_fsr3upscaler.cpp)
extern char     g_vrFsr3Seen[1024];
extern uint32_t g_vrFsr3DebugViewRuns;

#include "upscalers/fsr3/include/ffx_fsr3upscaler.h"
#include "backend/vk/ffx_vk.h"
#include "api/internal/ffx_backends.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <string>
#include "../../util/log/log.h"

  // 06/12 round 10: the 32-bit address space by kind (MB): free, the largest free block, and committed+reserved image / mapped / private
  struct VrVaStat { uint32_t freeMb = 0, largestMb = 0, imageMb = 0, mappedMb = 0, privateMb = 0; };

  static VrVaStat vrVaStat() {
    VrVaStat s;
    uint64_t freeB = 0, largest = 0, image = 0, mapped = 0, priv = 0;
    uintptr_t at = 0x10000;
    MEMORY_BASIC_INFORMATION mbi = { };

    while (at < uintptr_t(0xFFFF0000u) && VirtualQuery(reinterpret_cast<void*>(at), &mbi, sizeof(mbi)) == sizeof(mbi)) {
      uint64_t size = mbi.RegionSize;

      if (mbi.State == MEM_FREE) {
        freeB += size;
        largest = std::max<uint64_t>(largest, size);
      } else if (mbi.Type == MEM_IMAGE) {
        image += size;
      } else if (mbi.Type == MEM_MAPPED) {
        mapped += size;
      } else {
        priv += size;
      }

      uintptr_t next = uintptr_t(mbi.BaseAddress) + uintptr_t(size);

      if (next <= at)
        break;

      at = next;
    }

    s.freeMb = uint32_t(freeB >> 20); s.largestMb = uint32_t(largest >> 20);
    s.imageMb = uint32_t(image >> 20); s.mappedMb = uint32_t(mapped >> 20); s.privateMb = uint32_t(priv >> 20);
    return s;
  }

uint64_t vrFsr3MemoryBytes();

// The SDK's ffx_api.cpp (not built: no providers) has it; the upscaler asks it for its memory use
FfxErrorCode GetResourceSizeFromDescription(FfxDevice device, const FfxCreateResourceDescription* description, uint64_t* size,
    uint64_t* alignment) {
  return ffxGetResourceSizeFromDescriptionVK(device, description, size, alignment);
}

// ffx_vk.cpp (FNVVR): the line of the last backend call that failed
extern int g_ffxVkFailLine;
// vr_fsr3_shaderblobs.cpp: a pass asked for that has no blob (-1 none)
extern int g_vrFsr3MissingPass;
// vr_fsr3_shaderblobs.cpp (11/12, fsr31shaders-1112): MODWVR's shader set (AMD's FFX 3.1.4 SPIR-V) for the native way, and what each pass got
extern bool        g_vrFsr3ShadersModwvr;
extern std::string g_vrFsr3ShaderPicks;
extern uint32_t    g_vrFsr3ShaderPicksModwvr;
extern uint32_t    g_vrFsr3ShaderPicksOurs;
const char* vrFsr3ModwvrSetHash();
const char* vrFsr3ModwvrDllHash();

namespace {

  struct Eye {
    FfxFsr3UpscalerContext* context = nullptr;
    std::vector<uint8_t>    scratch;
    uint32_t rw = 0, rh = 0, dw = 0, dh = 0;
    // 19/11 (962eb036ceae crashed at the first barrier: these three were never made, their slot the NULL resource): FSR 3.1's
    // "shared" resources, which the SDK's own provider (ffx_provider_fsr3upscale.cpp) makes after the context and gives every
    // dispatch: dilated depth, dilated motion vectors, reconstructed previous nearest depth
    FfxInterface            iface = { };
    FfxResourceInternal     shared[3] = { };
    bool                    hasShared = false;
    uint32_t                dispatches = 0;
  };

  void destroyShared(Eye& e) {
    if (!e.hasShared)
      return;

    for (FfxResourceInternal& r : e.shared)
      e.iface.fpDestroyResource(&e.iface, r, 0);

    e.hasShared = false;
  }

  Eye         g_eyes[2];
  std::string g_message;

  // 19/11 (the wobble): what FSR 3.1 is told (see vrFsr3SetDiagnosis)
  uint32_t g_contextFlags  = 0;
  uint32_t g_dispatchFlags = 0;
  float    g_mvMul[2]      = { 1.0f, 1.0f };
  bool     g_swapNearFar   = false;
  bool     g_native        = false;   // 11/12 (fsr31nativo-1112, d3d9.vrFsr31Native): MODWVR's native FSR 3.1.4 settings
  bool     g_nativeShadersModwvr = true;   // 11/12 (fsr31shaders-1112, d3d9.vrFsr31NativeShadersModwvr): his SPIR-V in the native way
  bool     g_nativeOwnSharpen = false;   // 11/12 (fsr31igual-1112, d3d9.vrFsr31NativeOutputSharpen): FFX's RCAS off, his lobe in our output pass

  void message(FfxApiMsgType type, const wchar_t* text) {
    std::string out = type == FFX_API_MESSAGE_TYPE_ERROR ? "error: " : "warning: ";

    for (const wchar_t* c = text; c && *c; c++)
      out += char(*c < 128 ? *c : '?');

    g_message = out;
  }

  FfxApiResource resource(const VrFsr3Image& image, VkImageUsageFlags usage, FfxApiResourceState state, bool written) {
    VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    info.imageType   = VK_IMAGE_TYPE_2D;
    info.format      = image.format;
    info.extent      = { image.width, image.height, 1 };
    info.mipLevels   = 1;
    info.arrayLayers = 1;
    info.samples     = VK_SAMPLE_COUNT_1_BIT;
    info.usage       = usage;
    FfxApiResourceDescription desc = ffxGetImageResourceDescriptionVK(image.image, info,
      written ? FFX_API_RESOURCE_USAGE_UAV : FFX_API_RESOURCE_USAGE_READ_ONLY);
    // 19/11: the whole 64-bit handle (ffxGetResourceVK takes a void*: its top half was cut in the 32-bit build, and AMD's driver
    // crashed on the barrier of the cut image, 69aafa342012)
    FfxApiResource r = { };
    r.resource    = uint64_t(image.image);
    r.description = desc;
    r.state       = state;
    return r;
  }

}


bool vrFsr3Prepare(uint32_t eye, VkDevice device, VkPhysicalDevice physical, PFN_vkGetDeviceProcAddr getDeviceProcAddr,
    uint32_t renderWidth, uint32_t renderHeight, uint32_t outputWidth, uint32_t outputHeight, std::string& error) {
  if (eye > 1)
    return false;

  Eye& e = g_eyes[eye];

  if (e.context && e.rw == renderWidth && e.rh == renderHeight && e.dw == outputWidth && e.dh == outputHeight)
    return true;

  if (e.context) {
    destroyShared(e);
    ffxFsr3UpscalerContextDestroy(e.context);
    delete e.context;
    e.context = nullptr;
  }

  // 06/12 round 11: each context takes ~500 MB of this 32-bit process's address space (log 061216: 1214 -> 713 MB, 705 -> 204 MB); under
  // 600 MB free FSR 3.1 is refused for the session: the contexts already made destroyed (their space back), FSR 1 draws the eyes
  static bool refused = false;   // (sticky for the session: never made and unmade again frame after frame)
  static uint32_t contextCostMb = 520;   // 06/12 round 11b: a context's cost, measured on the first one made (520 MB until then)

  if (refused) {
    error = "FSR 3.1 refused for this session: not enough 32-bit address space";
    return false;
  }

  {
    VrVaStat va = vrVaStat();

    // 06/12 round 11b: refused when what would be LEFT after this context falls under 600 MB
    if (va.freeMb < contextCostMb + 600) {
      refused = true;
      for (Eye& other : g_eyes) {
        if (other.context) {
          destroyShared(other);
          ffxFsr3UpscalerContextDestroy(other.context);
          delete other.context;
          other.context = nullptr;
        }
      }

      VrVaStat after = vrVaStat();
      char line[400];
      snprintf(line, sizeof(line), "VR: FSR 3.1 nao cabe na memoria: voltei para FSR 1 nesta sessao (o espaco de enderecos de 32 bits: %u MB livres, "
        "um contexto do FSR 3.1 custa %u MB e sobrariam menos de 600; os ja feitos foram desfeitos: %u MB livres agora; a escolha salva nao mudou)",
        va.freeMb, contextCostMb, after.freeMb);
      dxvk::Logger::warn(line);
      error = "FSR 3.1 does not fit in the 32-bit address space (" + std::to_string(va.freeMb) + " MB free, ~500 MB a context): FSR 1 for this session";
      return false;
    }
  }

  VkDeviceContext vkContext = { device, physical, getDeviceProcAddr };
  FfxDevice ffxDevice = ffxGetDeviceVK(&vkContext);
  e.scratch.assign(ffxGetScratchMemorySizeVK(physical, 1), 0);

  FfxFsr3UpscalerContextDescription desc = { };
  // LDR colour, depth as D3D draws it (not inverted, a far plane), motion vectors at the render size and not jittered
  desc.flags          = g_contextFlags;   // 19/11: 0 unless dxvk.conf tries another (vrFsr3SetDiagnosis)
  // 11/12 (fsr31nativo-1112): MODWVR makes its two contexts with 0x40 only (DYNAMIC_RESOLUTION; LDR, depth not inverted / not infinite,
  // vectors at render size, no jitter cancellation, no auto exposure: MODWVR 0x1063e150 -> ffxFsr3UpscalerContextCreate 0x10933280)
  if (g_native)
    desc.flags = uint32_t(FFX_FSR3UPSCALER_ENABLE_DYNAMIC_RESOLUTION);
  desc.maxRenderSize  = { renderWidth, renderHeight };
  desc.maxUpscaleSize = { outputWidth, outputHeight };
  desc.fpMessage      = &message;

  if (ffxGetInterfaceVK(&desc.backendInterface, ffxDevice, e.scratch.data(), e.scratch.size(), 1) != FFX_OK) {
    error = "the FSR 3 Vulkan backend could not be set up";
    return false;
  }

  // 11/12 (fsr31shaders-1112): which shaders the passes get (the blob table reads it while the context makes its pipelines)
  g_vrFsr3ShadersModwvr     = g_native && g_nativeShadersModwvr;
  g_vrFsr3ShaderPicks.clear();
  g_vrFsr3ShaderPicksModwvr = 0;
  g_vrFsr3ShaderPicksOurs   = 0;

  e.context = new FfxFsr3UpscalerContext();
  VrVaStat vaBefore = vrVaStat();   // 06/12 round 10: what the context costs THIS 32-bit process
  FfxErrorCode made = ffxFsr3UpscalerContextCreate(e.context, &desc);
  {
    VrVaStat vaAfter = vrVaStat();

    if (made == FFX_OK && vaBefore.freeMb > vaAfter.freeMb)
      contextCostMb = std::max(contextCostMb == 520 ? 0u : contextCostMb, vaBefore.freeMb - vaAfter.freeMb);   // (the measured cost from now on)
    char line[512];
    snprintf(line, sizeof(line), "VR: FSR 3.1: memory: a context for %ux%u -> %ux%u made: the 32-bit address space free %u -> %u MB (largest block %u -> %u MB; "
      "mapped %u -> %u, private %u -> %u MB); the GPU memory of the contexts so far %u MB", renderWidth, renderHeight, outputWidth, outputHeight,
      vaBefore.freeMb, vaAfter.freeMb, vaBefore.largestMb, vaAfter.largestMb, vaBefore.mappedMb, vaAfter.mappedMb, vaBefore.privateMb, vaAfter.privateMb,
      uint32_t(vrFsr3MemoryBytes() >> 20));
    dxvk::Logger::info(line);
  }

  {
    // 11/12 (fsr31shaders-1112): the proof of which set ran, per pass (his = AMD's SPIR-V out of MODWVR.dll; ours = FFX 3.1.6 HLSL by glslang)
    std::string line = std::string("VR: FSR 3.1: eye ") + std::to_string(eye) + "'s shaders: "
      + (g_vrFsr3ShadersModwvr ? std::string("MODWVR's set (AMD FFX 3.1.4 SPIR-V out of MODWVR.dll ") + vrFsr3ModwvrDllHash() + ", set "
          + vrFsr3ModwvrSetHash() + "; d3d9.vrFsr31NativeShadersModwvr)"
        : std::string("OURS (FFX 3.1.6 HLSL through glslang, 32-bit") + (g_native ? "; d3d9.vrFsr31NativeShadersModwvr False)" : ")"))
      + ": " + std::to_string(g_vrFsr3ShaderPicksModwvr) + " passes his, " + std::to_string(g_vrFsr3ShaderPicksOurs) + " ours; "
      + g_vrFsr3ShaderPicks + (made == FFX_OK ? "" : " (the context FAILED)");
    dxvk::Logger::info(line);
  }

  if (made != FFX_OK) {
    delete e.context;
    e.context = nullptr;
    error = "the FSR 3 context could not be made (error " + std::to_string(int(made)) + ", the Vulkan backend at ffx_vk.cpp line "
      + std::to_string(g_ffxVkFailLine) + (g_vrFsr3MissingPass >= 0 ? ", a pass with no shader: " + std::to_string(g_vrFsr3MissingPass) : std::string()) + ") " + g_message;
    return false;
  }

  // 19/11: the shared resources, as the SDK's provider makes them (effect context 0: this backend has only this context)
  {
    e.iface = desc.backendInterface;
    FfxFsr3UpscalerSharedResourceDescriptions descs = { };

    if (ffxFsr3UpscalerGetSharedResourceDescriptions(e.context, &descs) != FFX_OK) {
      error = "the FSR 3 shared resources could not be described";
      return false;
    }

    FfxCreateResourceDescription made3[3] = { descs.dilatedDepth, descs.dilatedMotionVectors, descs.reconstructedPrevNearestDepth };

    for (uint32_t i = 0; i < 3; i++) {
      FfxErrorCode code = e.iface.fpCreateResource(&e.iface, &made3[i], 0, &e.shared[i]);

      if (code != FFX_OK) {
        error = "the FSR 3 shared resource " + std::to_string(i) + " could not be made (error " + std::to_string(int(code))
          + ", the Vulkan backend at ffx_vk.cpp line " + std::to_string(g_ffxVkFailLine) + ")";
        return false;
      }
    }

    e.hasShared = true;
    g_message = "shared resources made (internal " + std::to_string(e.shared[0].internalIndex) + ", " + std::to_string(e.shared[1].internalIndex)
      + ", " + std::to_string(e.shared[2].internalIndex) + "); context flags " + std::to_string(desc.flags)
      + " (HDR " + ((desc.flags & FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE) ? "on" : "off")
      + ", display-size vectors " + ((desc.flags & FFX_FSR3UPSCALER_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS) ? "on" : "off")
      + ", jittered vectors " + ((desc.flags & FFX_FSR3UPSCALER_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION) ? "on" : "off")
      + ", depth inverted " + ((desc.flags & FFX_FSR3UPSCALER_ENABLE_DEPTH_INVERTED) ? "on" : "off")
      + ", depth infinite " + ((desc.flags & FFX_FSR3UPSCALER_ENABLE_DEPTH_INFINITE) ? "on" : "off")
      + ", auto exposure " + ((desc.flags & FFX_FSR3UPSCALER_ENABLE_AUTO_EXPOSURE) ? "on" : "off") + "), max render "
      + std::to_string(renderWidth) + "x" + std::to_string(renderHeight) + ", max output " + std::to_string(outputWidth) + "x" + std::to_string(outputHeight);
  }

  e.rw = renderWidth;
  e.rh = renderHeight;
  e.dw = outputWidth;
  e.dh = outputHeight;
  return true;
}


bool vrFsr3Dispatch(uint32_t eye, VkCommandBuffer cmd, const VrFsr3Frame& f, std::string& error) {
  if (eye > 1 || !g_eyes[eye].context) {
    error = "no FSR 3 context";
    return false;
  }

  // 19/11: every image FSR 3.1 is given must be there (a NULL one crashed AMD's driver at the barrier)
  const VrFsr3Image* given[5] = { &f.color, &f.depth, &f.motion, &f.reactive, &f.output };
  const char* names[5] = { "colour", "depth", "motion vectors", "reactive mask", "output" };

  for (uint32_t i = 0; i < 5; i++) {
    if (given[i]->image == VK_NULL_HANDLE || !given[i]->width || !given[i]->height) {
      error = std::string("FSR 3.1 refused: its ") + names[i] + " image is missing";
      return false;
    }
  }

  if (!g_eyes[eye].hasShared) {
    error = "FSR 3.1 refused: its shared resources were not made";
    return false;
  }

  const VkImageUsageFlags read = VK_IMAGE_USAGE_SAMPLED_BIT;
  const VkImageUsageFlags rw   = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
  FfxFsr3UpscalerDispatchDescription d = { };
  d.commandList   = ffxGetCommandListVK(cmd);
  d.color         = resource(f.color, read, FFX_API_RESOURCE_STATE_COMPUTE_READ, false);
  d.depth         = resource(f.depth, read, FFX_API_RESOURCE_STATE_COMPUTE_READ, false);
  d.motionVectors = resource(f.motion, read, FFX_API_RESOURCE_STATE_COMPUTE_READ, false);
  d.reactive      = resource(f.reactive, read, FFX_API_RESOURCE_STATE_COMPUTE_READ, false);
  d.output        = resource(f.output, rw, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS, true);
  // 19/11: the shared resources, as the SDK's provider gives them
  Eye& e = g_eyes[eye];
  d.dilatedDepth                  = e.iface.fpGetResource(&e.iface, e.shared[0]);
  d.dilatedMotionVectors          = e.iface.fpGetResource(&e.iface, e.shared[1]);
  d.reconstructedPrevNearestDepth = e.iface.fpGetResource(&e.iface, e.shared[2]);

  // The first dispatch of each eye: every handle, whole (64 bits), for the log
  if (e.dispatches++ == 0) {
    char line[512];
    std::snprintf(line, sizeof(line), "first dispatch: colour %llx %ux%u fmt %d, depth %llx fmt %d, motion %llx, reactive %llx, output %llx %ux%u, "
      "shared %llx %llx %llx", (unsigned long long) uint64_t(f.color.image), f.color.width, f.color.height, int(f.color.format),
      (unsigned long long) uint64_t(f.depth.image), int(f.depth.format), (unsigned long long) uint64_t(f.motion.image),
      (unsigned long long) uint64_t(f.reactive.image), (unsigned long long) uint64_t(f.output.image), f.output.width, f.output.height,
      (unsigned long long) d.dilatedDepth.resource, (unsigned long long) d.dilatedMotionVectors.resource,
      (unsigned long long) d.reconstructedPrevNearestDepth.resource);
    g_message = line;

    if (!d.dilatedDepth.resource || !d.dilatedMotionVectors.resource || !d.reconstructedPrevNearestDepth.resource) {
      error = std::string("FSR 3.1 refused: a shared resource is NULL (") + line + ")";
      return false;
    }
  }
  d.jitterOffset            = { f.jitterX, f.jitterY };
  d.motionVectorScale       = g_native ? FfxApiFloatCoords2D { f.motionScaleX, f.motionScaleY }
                                       : FfxApiFloatCoords2D { f.motionScaleX * g_mvMul[0], f.motionScaleY * g_mvMul[1] };
  d.renderSize              = { f.color.width, f.color.height };
  d.upscaleSize             = { f.output.width, f.output.height };
  d.enableSharpening        = f.sharpness > 0.0f;
  d.sharpness               = f.sharpness;
  d.frameTimeDelta          = f.frameMs;
  d.preExposure             = 1.0f;
  d.reset                   = f.reset;
  d.cameraNear              = g_swapNearFar ? f.farPlane : f.nearPlane;
  d.cameraFar               = g_swapNearFar ? f.nearPlane : f.farPlane;
  d.cameraFovAngleVertical  = f.fovY;
  d.viewSpaceToMetersFactor = f.metresPerUnit;
  d.flags                   = g_dispatchFlags;   // 19/11: the debug view with d3d9.vrFsr3DebugView

  // 11/12 (fsr31nativo-1112): MODWVR's dispatch (MODWVR 0x10641b20): frame time held to 1..100 ms, vertical FOV to 0.1..3.1 rad, metres per
  // unit 1/70 when not given, pre-exposure 1; none of dxvk.conf's diagnosis (debug view, swapped planes, scaled vectors)
  if (g_native) {
    d.frameTimeDelta          = std::clamp(f.frameMs, 1.0f, 100.0f);
    d.cameraFovAngleVertical  = std::clamp(f.fovY, 0.1f, 3.1f);
    d.viewSpaceToMetersFactor = f.metresPerUnit > 1.0e-4f ? f.metresPerUnit : 1.0f / 70.0f;
    d.cameraNear              = f.nearPlane;
    d.cameraFar               = f.farPlane;
    d.flags                   = f.debugView ? uint32_t(FFX_FSR3UPSCALER_DISPATCH_DRAW_DEBUG_VIEW) : 0u;   // 11/12 (fsr31onda-1112): one frame of a burst dump only
    // MODWVR runs FFX with its sharpening OFF and sharpens in its own output pass: the RCAS lobe clamp(.., -0.1875, 0) x Sharpness (25 % ->
    // x0.25). FFX's RCAS is the same lobe x 2^-(2 - 2 s): the same strength = s = 1 + log2(Sharpness) / 2 (25 % -> 0, still on)
    const float his = f.sharpness;
    d.enableSharpening = his > 0.001f;
    d.sharpness        = d.enableSharpening ? std::clamp(1.0f + 0.5f * std::log2(his), 0.0f, 1.0f) : 0.0f;
    // 11/12 (fsr31igual-1112, d3d9.vrFsr31NativeOutputSharpen True): exactly his: FFX's RCAS OFF (desc enableSharpening 0, sharpness 0,
    // asm 0x106429df..0x10642b86); the lobe is drawn by vr_fsr2's output pass (vr_fsr2_colour.comp cas.y) - FFX's RCAS also has a
    // denoise term and works on its own output before our copy, his does not
    if (g_nativeOwnSharpen) {
      d.enableSharpening = false;
      d.sharpness        = 0.0f;
    }
  }

  float velocity = f.velocityFactor;
  ffxFsr3UpscalerSetConstant(g_eyes[eye].context, FFX_FSR3UPSCALER_CONFIGURE_UPSCALE_KEY_FVELOCITYFACTOR, &velocity);
  FfxErrorCode code = ffxFsr3UpscalerContextDispatch(g_eyes[eye].context, &d);

  // 19/11 (the 103ee log printed the description before it was filled: zeros): what was told, now filled, and what
  // the SDK itself got and made of it
  if (e.dispatches == 1) {
    char told[512];
    std::snprintf(told, sizeof(told), "; told: motion vector scale %g %g (render %ux%u), jitter %g %g px, near %g far %g, vertical fov %g rad, "
      "metres per unit %g, frame %g ms, pre-exposure %g, sharpening %s %g, dispatch flags %u (debug view %s), reset %d",
      d.motionVectorScale.x, d.motionVectorScale.y, d.renderSize.width, d.renderSize.height, d.jitterOffset.x, d.jitterOffset.y,
      d.cameraNear, d.cameraFar, d.cameraFovAngleVertical, d.viewSpaceToMetersFactor, d.frameTimeDelta, d.preExposure,
      d.enableSharpening ? "on" : "off", d.sharpness, d.flags, (d.flags & FFX_FSR3UPSCALER_DISPATCH_DRAW_DEBUG_VIEW) ? "ON" : "off", int(d.reset));
    g_message += told;
    g_message += "; ";
    g_message += g_vrFsr3Seen;
  }

  if (code != FFX_OK) {
    error = "the FSR 3 dispatch failed (error " + std::to_string(int(code)) + ") " + g_message;
    return false;
  }

  return true;
}


void vrFsr3Jitter(int32_t index, uint32_t renderWidth, uint32_t outputWidth, float& x, float& y) {
  int32_t phases = ffxFsr3UpscalerGetJitterPhaseCount(int32_t(renderWidth), int32_t(outputWidth));
  x = y = 0.0f;
  ffxFsr3UpscalerGetJitterOffset(&x, &y, index, phases);
}


void vrFsr3SetDiagnosis(bool debugView, float mvX, float mvY, bool depthInverted, bool depthInfinite, bool swapNearFar) {
  g_dispatchFlags = debugView ? uint32_t(FFX_FSR3UPSCALER_DISPATCH_DRAW_DEBUG_VIEW) : 0u;
  g_contextFlags  = (depthInverted ? uint32_t(FFX_FSR3UPSCALER_ENABLE_DEPTH_INVERTED) : 0u)
                  | (depthInfinite ? uint32_t(FFX_FSR3UPSCALER_ENABLE_DEPTH_INFINITE) : 0u);
  g_mvMul[0]      = mvX;
  g_mvMul[1]      = mvY;
  g_swapNearFar   = swapNearFar;
}


extern uint32_t g_vrFfxPoolPerSet;   // fsr3/backend/vk/ffx_vk.cpp

void vrFsr3SetNative(bool on, uint32_t poolPerSet) {
  g_native = on;
  g_vrFfxPoolPerSet = on ? poolPerSet : 0u;
}


bool vrFsr3Native() {
  return g_native;
}


void vrFsr3SetNativeOwnSharpen(bool on) {
  g_nativeOwnSharpen = on;
}


void vrFsr3SetNativeShadersModwvr(bool on) {
  g_nativeShadersModwvr = on;
  dxvk::Logger::info(std::string("VR: FSR 3.1 native (fsr31shaders-1112): the passes' shaders ") + (on
    ? std::string("MODWVR's: AMD's FFX 3.1.4 SPIR-V out of MODWVR.dll ") + vrFsr3ModwvrDllHash() + " (set " + vrFsr3ModwvrSetHash()
      + "; 16-bit maths where the card has it, as his)"
    : std::string("OURS: FFX 3.1.6 HLSL through glslang, 32-bit")) + " (d3d9.vrFsr31NativeShadersModwvr)");
}


uint32_t vrFsr3DebugViewRuns() {
  return g_vrFsr3DebugViewRuns;
}


// 05/12 (fsr-certo-0512): what the two contexts hold on the card (the SDK's own count)
uint64_t vrFsr3MemoryBytes() {
  uint64_t total = 0;

  for (Eye& e : g_eyes) {
    FfxApiEffectMemoryUsage use = { };

    if (e.context && ffxFsr3UpscalerContextGetGpuMemoryUsage(e.context, &use) == FFX_OK)
      total += use.totalUsageInBytes;
  }

  return total;
}


std::string vrFsr3LastMessage() {
  return g_message;
}
