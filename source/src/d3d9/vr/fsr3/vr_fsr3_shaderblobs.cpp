// FNVVR (19/11): the FSR 3.1 upscaler's shader table (AMD FidelityFX SDK, MIT, see LICENSE-FidelityFX-SDK.md), in place of
// the SDK's ffx_fsr3upscaler_shaderblobs.cpp and the permutation headers FidelityFX_SC generates: the passes come from
// gen_fsr3_shaders.py (glslang, vr_fsr3_shaders.h). Only the Lanczos LUT choice and the sharpened accumulation vary; the
// context is always made with the options those variants were compiled for (see vr_fsr2.cpp, FSR 3.1's part).

#include <cstring>

#include "upscalers/fsr3/internal/ffx_fsr3upscaler_shaderblobs.h"
#include "upscalers/fsr3/internal/ffx_fsr3upscaler_private.h"
#include "vr_fsr3_shaders.h"
#include "vr_fsr3_shaders_modwvr.h"   // 11/12 (fsr31shaders-1112): AMD's FSR 3.1.4 SPIR-V as MODWVR runs it (gen_fsr3_modwvr_shaders.py)

#include <cstdio>
#include <string>

// 11/12 (fsr31shaders-1112, d3d9.vrFsr31NativeShadersModwvr): the native way's passes from MODWVR's set (AMD's own SPIR-V of FFX 3.1.4,
// made from the SDK's GLSL, 16-bit maths when the card has it, storage formats as the resources) instead of ours (FFX 3.1.6's HLSL
// through glslang, 32-bit, storage formats all 32-bit). vr_fsr3.cpp sets it before the contexts are made and logs what each pass got.
bool        g_vrFsr3ShadersModwvr = false;
std::string g_vrFsr3ShaderPicks;          // "PASS=modwvr<blob>:<table>:<sha>" per pass of the last context made (vr_fsr3.cpp clears it)
uint32_t    g_vrFsr3ShaderPicksModwvr = 0;   // passes that got his blob in the last context
uint32_t    g_vrFsr3ShaderPicksOurs   = 0;   // passes that got ours
extern uint32_t g_vrFfxSamplerBindingShift;   // fsr3/backend/vk/ffx_vk.cpp: 320 ours (glslang shift), 1000 AMD's

namespace {
  const char* vrFsr3PassName(int pass) {
    switch (pass) {
      case FFX_FSR3UPSCALER_PASS_PREPARE_INPUTS:         return "prepare_inputs";
      case FFX_FSR3UPSCALER_PASS_LUMA_PYRAMID:           return "luma_pyramid";
      case FFX_FSR3UPSCALER_PASS_SHADING_CHANGE_PYRAMID: return "shading_change_pyramid";
      case FFX_FSR3UPSCALER_PASS_SHADING_CHANGE:         return "shading_change";
      case FFX_FSR3UPSCALER_PASS_PREPARE_REACTIVITY:     return "prepare_reactivity";
      case FFX_FSR3UPSCALER_PASS_LUMA_INSTABILITY:       return "luma_instability";
      case FFX_FSR3UPSCALER_PASS_ACCUMULATE:             return "accumulate";
      case FFX_FSR3UPSCALER_PASS_ACCUMULATE_SHARPEN:     return "accumulate_sharpen";
      case FFX_FSR3UPSCALER_PASS_RCAS:                   return "rcas";
      case FFX_FSR3UPSCALER_PASS_DEBUG_VIEW:             return "debug_view";
      case FFX_FSR3UPSCALER_PASS_GENERATE_REACTIVE:      return "generate_reactive";
      default:                                           return "?";
    }
  }

  void vrFsr3NotePick(int pass, uint32_t options, const char* what) {
    char line[160];
    snprintf(line, sizeof(line), "%s%s(options 0x%02x)=%s", g_vrFsr3ShaderPicks.empty() ? "" : " ", vrFsr3PassName(pass), options, what);
    g_vrFsr3ShaderPicks += line;
  }

  // his blob for this pass and these options (the same index his DLL reads), or null
  const VrFsr3MwPick* vrFsr3ModwvrPick(int pass, uint32_t options) {
    const uint32_t fp16  = (options & FSR3UPSCALER_SHADER_PERMUTATION_ALLOW_FP16) ? 1u : 0u;
    const uint32_t flags = options & 0x3fu;

    for (const VrFsr3MwPick& pick : g_vrFsr3MwPicks) {
      if (pick.pass == pass && pick.fp16 == fp16 && pick.flags == flags)
        return &pick;
    }

    return nullptr;
  }
}

FfxErrorCode fsr3UpscalerGetPermutationBlobByIndex(FfxFsr3UpscalerPass passId, uint32_t permutationOptions, FfxShaderBlob* outBlob) {
  const uint32_t lut = (permutationOptions & FSR3UPSCALER_SHADER_PERMUTATION_USE_LANCZOS_TYPE) ? 1u : 0u;
  std::memset(outBlob, 0, sizeof(FfxShaderBlob));

  // 11/12 (fsr31shaders-1112): MODWVR's set; a pass/option with no blob of his falls back to ours (said in the log)
  if (g_vrFsr3ShadersModwvr) {
    if (const VrFsr3MwPick* pick = vrFsr3ModwvrPick(int(passId), permutationOptions)) {
      const VrFsr3MwBlob& b = g_vrFsr3MwBlobs[pick->blob];
      outBlob->data       = reinterpret_cast<const uint8_t*>(b.spirv);
      outBlob->size       = b.size;
      outBlob->entryName  = "main";
      outBlob->cbvCount   = b.cbv;
      outBlob->srvTextureCount = b.srv;
      outBlob->uavTextureCount = b.uav;
      outBlob->samplerCount    = b.smp;
      outBlob->boundConstantBufferNames  = const_cast<const char**>(b.cbvNames);
      outBlob->boundConstantBuffers      = b.cbvBindings;
      outBlob->boundConstantBufferCounts = b.cbvCounts;
      outBlob->boundConstantBufferSpaces = b.cbvSpaces;
      outBlob->boundSRVTextureNames      = const_cast<const char**>(b.srvNames);
      outBlob->boundSRVTextures          = b.srvBindings;
      outBlob->boundSRVTextureCounts     = b.srvCounts;
      outBlob->boundSRVTextureSpaces     = b.srvSpaces;
      outBlob->boundUAVTextureNames      = const_cast<const char**>(b.uavNames);
      outBlob->boundUAVTextures          = b.uavBindings;
      outBlob->boundUAVTextureCounts     = b.uavCounts;
      outBlob->boundUAVTextureSpaces     = b.uavSpaces;
      g_vrFfxSamplerBindingShift = 1000u;   // AMD's static samplers (his s_LinearClamp at 1001)
      char what[64];
      snprintf(what, sizeof(what), "modwvr%u:%c:%s", pick->blob, pick->table, b.sha);
      vrFsr3NotePick(int(passId), permutationOptions, what);
      g_vrFsr3ShaderPicksModwvr++;
      return FFX_OK;
    }

    vrFsr3NotePick(int(passId), permutationOptions, "OURS(no MODWVR blob)");
  }

  g_vrFfxSamplerBindingShift = 320u;   // ours: glslang --shift-sampler-binding 320
  if (!g_vrFsr3ShadersModwvr)
    vrFsr3NotePick(int(passId), permutationOptions, lut ? "ours:lut" : "ours");
  g_vrFsr3ShaderPicksOurs++;

  for (const VrFsr3ShaderEntry& entry : g_vrFsr3Shaders) {
    if (entry.pass != int(passId) || entry.lut != lut)
      continue;

    outBlob->data       = reinterpret_cast<const uint8_t*>(entry.spirv);
    outBlob->size       = entry.size;
    outBlob->entryName  = "CS";
    outBlob->cbvCount   = entry.cbv;
    outBlob->srvTextureCount = entry.srv;
    outBlob->uavTextureCount = entry.uav;
    outBlob->samplerCount    = entry.smp;
    outBlob->boundConstantBufferNames  = const_cast<const char**>(entry.cbvNames);
    outBlob->boundConstantBuffers      = entry.cbvBindings;
    outBlob->boundConstantBufferCounts = entry.cbvCounts;
    outBlob->boundConstantBufferSpaces = entry.cbvSpaces;
    outBlob->boundSRVTextureNames      = const_cast<const char**>(entry.srvNames);
    outBlob->boundSRVTextures          = entry.srvBindings;
    outBlob->boundSRVTextureCounts     = entry.srvCounts;
    outBlob->boundSRVTextureSpaces     = entry.srvSpaces;
    outBlob->boundUAVTextureNames      = const_cast<const char**>(entry.uavNames);
    outBlob->boundUAVTextures          = entry.uavBindings;
    outBlob->boundUAVTextureCounts     = entry.uavCounts;
    outBlob->boundUAVTextureSpaces     = entry.uavSpaces;
    return FFX_OK;
  }

  // 19/11: a pass with no blob here makes the context fail (its pipeline gets no code): said in the log by vr_fsr3.cpp
  extern int g_vrFsr3MissingPass;
  g_vrFsr3MissingPass = int(passId);
  return FFX_ERROR_INVALID_ARGUMENT;
}

int g_vrFsr3MissingPass = -1;

// 11/12 (fsr31shaders-1112): for vr_fsr3.cpp's log line
const char* vrFsr3ModwvrSetHash() { return g_vrFsr3MwSetHash; }
const char* vrFsr3ModwvrDllHash() { return g_vrFsr3MwDllHash; }


FfxErrorCode fsr3UpscalerIsWave64(uint32_t, bool& isWave64) {
  isWave64 = false;
  return FFX_OK;
}
