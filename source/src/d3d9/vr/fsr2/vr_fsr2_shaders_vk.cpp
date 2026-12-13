// FNVVR: the shader table AMD's FidelityFX_SC tool generates, from the variants gen_shaders.py builds with glslang
// (vr_fsr2_shaders.h). Only the Lanczos LUT choice and the sharpened accumulation vary; the context is always made
// with the options those variants were compiled for (see vr_fsr2.cpp).

#include "ffx_fsr2_shaders_vk.h"
#include "vr_fsr2_shaders.h"

Fsr2ShaderBlobVK fsr2GetPermutationBlobByIndexVK(FfxFsr2Pass passId, uint32_t permutationOptions) {
  const uint32_t lut = (permutationOptions & FSR2_SHADER_PERMUTATION_REPROJECT_USE_LANCZOS_TYPE) ? 1u : 0u;
  Fsr2ShaderBlobVK blob = { };

  for (const VrFsr2ShaderEntry& entry : g_vrFsr2Shaders) {
    if (entry.pass != int(passId) || entry.lut != lut)
      continue;

    blob.data                       = reinterpret_cast<const uint8_t*>(entry.spirv);
    blob.size                       = entry.size;
    blob.storageImageCount          = entry.storage;
    blob.sampledImageCount          = entry.sampled;
    blob.uniformBufferCount         = entry.uniform;
    blob.boundStorageImageNames     = entry.storageNames;
    blob.boundStorageImageBindings  = entry.storageBindings;
    blob.boundSampledImageNames     = entry.sampledNames;
    blob.boundSampledImageBindings  = entry.sampledBindings;
    blob.boundUniformBufferNames    = entry.uniformNames;
    blob.boundUniformBufferBindings = entry.uniformBindings;
    break;
  }

  return blob;
}
