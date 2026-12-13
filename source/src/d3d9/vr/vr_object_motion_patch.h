#pragma once

// 08/12 (objmv0812): the game's own vertex shaders (SM 2.0 / 3.0 bytecode) rewritten for the per-object motion pass, as MODWVR
// does it (its strings: "[dlssvel] vertex shader '%s' could not be patched", the pixel shader reading "cur : TEXCOORD6, prev :
// TEXCOORD7"). No DXVK types here: the same file builds the offline test (fnv-re\objmv0812\).
//
// The rewritten shader runs the game's code twice:
//   1. as it is, its position written to a new temp P (every other output to a dummy temp D);
//   2. again with every float constant read c[n] moved to c[n + offset] (the previous frame's constants are put there),
//      its position into a new temp Q (other outputs to D); constants the shader defines itself (def) are not moved;
//   then oPos = P, TEXCOORD6 = P, TEXCOORD7 = Q. Only position, TEXCOORD6 and TEXCOORD7 come out.
// Refused (why set): vs_1_x, flow control, predication, integer / bool constants, relative output / dest addressing,
// constants that would land past c255, an output position that cannot be found (SM 3).

#include <cstddef>
#include <cstdint>
#include <vector>

namespace dxvk {

  struct VrObjMotionPatchInfo {
    uint32_t major         = 0;
    uint32_t staticEnd     = 0;    // highest statically read float constant + 1 (defined ones left out)
    bool     relative      = false;
    uint32_t relMin        = 0;    // the lowest / highest base of a relative read c[a0 + base]
    uint32_t relMax        = 0;
    uint32_t instructions  = 0;    // of the game's body
    uint32_t temps         = 0;    // temps the game uses (highest + 1)
  };

  bool vrObjMotionPatchVs(const uint32_t* code, size_t words, uint32_t offset,
    std::vector<uint32_t>& out, VrObjMotionPatchInfo& info, const char*& why);

}
