#include "vr_object_motion_patch.h"

#include <algorithm>

namespace dxvk {

  namespace {

    // D3D9 shader tokens (d3d9types.h)
    constexpr uint32_t OpMov   = 1;
    constexpr uint32_t OpDcl   = 31;
    constexpr uint32_t OpDefB  = 47;
    constexpr uint32_t OpDefI  = 48;
    constexpr uint32_t OpDef   = 81;
    constexpr uint32_t OpEnd   = 0x0000FFFF;
    constexpr uint32_t OpComment = 0xFFFE;

    constexpr uint32_t RegTemp     = 0;
    constexpr uint32_t RegInput    = 1;
    constexpr uint32_t RegConst    = 2;
    constexpr uint32_t RegAddr     = 3;
    constexpr uint32_t RegRastOut  = 4;
    constexpr uint32_t RegAttrOut  = 5;
    constexpr uint32_t RegOutput   = 6;    // TEXCRDOUT in SM 2, o# in SM 3
    constexpr uint32_t RegSampler  = 10;

    constexpr uint32_t UsagePosition = 0;
    constexpr uint32_t UsageTexcoord = 5;

    constexpr uint32_t RelativeBit = 1u << 13;

    uint32_t regType(uint32_t t) { return ((t >> 28) & 7u) | ((t >> 8) & 0x18u); }
    uint32_t regNum(uint32_t t)  { return t & 0x7FFu; }

    uint32_t withReg(uint32_t t, uint32_t type, uint32_t num) {
      t &= ~(0x70000000u | 0x1800u | 0x7FFu);
      return t | ((type & 7u) << 28) | ((type & 0x18u) << 8) | (num & 0x7FFu);
    }

    uint32_t dstToken(uint32_t type, uint32_t num) {
      return withReg(0x80000000u | (0xFu << 16), type, num);
    }

    uint32_t srcToken(uint32_t type, uint32_t num) {
      return withReg(0x80000000u | (0xE4u << 16), type, num);   // .xyzw
    }

    // rows a matrix instruction reads from its second source (m4x4 m4x3 m3x4 m3x3 m3x2)
    uint32_t matrixRows(uint32_t op) {
      switch (op) {
        case 20: return 4;
        case 21: return 3;
        case 22: return 4;
        case 23: return 3;
        case 24: return 2;
        default: return 1;
      }
    }

    bool flowControl(uint32_t op) {
      return (op >= 25 && op <= 30) || (op >= 38 && op <= 45) || op == 94 || op == 96;
    }

    struct Instr {
      uint32_t op;
      size_t   at;      // index of the opcode token
      uint32_t length;  // tokens after it
    };

  }


  bool vrObjMotionPatchVs(const uint32_t* code, size_t words, uint32_t offset,
      std::vector<uint32_t>& out, VrObjMotionPatchInfo& info, const char*& why) {
    out.clear();
    info = VrObjMotionPatchInfo();
    why = nullptr;

    if (!code || words < 2) {
      why = "no bytecode";
      return false;
    }

    uint32_t version = code[0];

    if ((version & 0xFFFF0000u) != 0xFFFE0000u) {
      why = "not a vertex shader";
      return false;
    }

    info.major = (version >> 8) & 0xFFu;

    if (info.major != 2 && info.major != 3) {
      why = "vs_1_x (no instruction lengths)";
      return false;
    }

    // The instructions
    std::vector<Instr> list;
    size_t i = 1;
    bool ended = false;

    while (i < words) {
      uint32_t t = code[i];

      if (t == OpEnd) {
        ended = true;
        break;
      }

      uint32_t op = t & 0xFFFFu;

      if (op == OpComment) {
        i += 1 + ((t >> 16) & 0x7FFFu);
        continue;
      }

      uint32_t length = (t >> 24) & 0xFu;

      if (i + 1 + length > words) {
        why = "an instruction runs past the end";
        return false;
      }

      if (flowControl(op)) {
        why = "flow control";
        return false;
      }

      if (t & (1u << 28)) {
        why = "predication";
        return false;
      }

      list.push_back({ op, i, length });
      i += 1 + length;
    }

    if (!ended) {
      why = "no end token";
      return false;
    }

    // What the shader uses: temps, its defined constants, its outputs, its float constant reads
    std::vector<bool> defined(256, false);
    int32_t  tempHigh = -1;
    uint32_t staticEnd = 0, relMin = 0xFFFFu, relMax = 0;
    bool relative = false;
    // SM 3: the output position's register, and which o# are declared
    int32_t  posOut = -1;
    uint32_t outsUsed = 0;
    bool foundRastPos = false;

    for (const Instr& in : list) {
      const uint32_t* p = code + in.at + 1;

      if (in.op == OpDcl) {
        if (in.length != 2) {
          why = "a declaration of another length";
          return false;
        }

        uint32_t type = regType(p[1]);

        if (type == RegOutput && info.major == 3) {
          uint32_t usage = p[0] & 0x1Fu, index = (p[0] >> 16) & 0xFu, reg = regNum(p[1]);

          if (reg >= 12) {
            why = "an output past o11";
            return false;
          }

          outsUsed |= 1u << reg;

          if (usage == UsagePosition && index == 0)
            posOut = int32_t(reg);
        }

        continue;
      }

      if (in.op == OpDef) {
        if (in.length != 5 || regType(p[0]) != RegConst) {
          why = "an odd def";
          return false;
        }

        uint32_t reg = regNum(p[0]);

        if (reg < 256)
          defined[reg] = true;

        continue;
      }

      if (in.op == OpDefI || in.op == OpDefB) {
        why = "integer / bool constants";
        return false;
      }

      info.instructions++;

      // every other instruction: the destination, then the sources (a relative source has one more token)
      if (in.length == 0)
        continue;

      for (uint32_t k = 0; k < in.length; k++) {
        uint32_t t = p[k];
        uint32_t type = regType(t), reg = regNum(t);
        bool dst = k == 0;

        if (dst) {
          if (t & RelativeBit) {
            why = "a relative destination";
            return false;
          }

          if (type == RegRastOut && reg == 0)
            foundRastPos = true;
          else if (type != RegTemp && type != RegAddr && type != RegRastOut && type != RegAttrOut && type != RegOutput) {
            why = "a destination of another register type";
            return false;
          }
        } else {
          if (type == RegConst) {
            if (t & RelativeBit) {
              relative = true;
              relMin = std::min(relMin, reg);
              relMax = std::max(relMax, reg);
            } else if (reg >= 256 || !defined[reg]) {
              staticEnd = std::max(staticEnd, reg + (k == 2 ? matrixRows(in.op) : 1u));
            }
          } else if (type != RegTemp && type != RegInput && type != RegAddr && type != RegSampler) {
            why = "a source of another register type (integer / bool / loop / predicate)";
            return false;
          }

          // its relative-address token
          if (t & RelativeBit) {
            if (k + 1 >= in.length || regType(p[k + 1]) != RegAddr) {
              why = "relative addressing by something other than a0";
              return false;
            }

            k++;
            continue;
          }
        }

        if (type == RegTemp)
          tempHigh = std::max(tempHigh, int32_t(reg));
      }
    }

    if (info.major == 2 && !foundRastPos) {
      why = "no oPos written";
      return false;
    }

    if (info.major == 3 && posOut < 0) {
      why = "no output position declared";
      return false;
    }

    if (staticEnd + offset > 256 || (relative && relMax + offset >= 256)) {
      why = "its constants would land past c255";
      return false;
    }

    info.staticEnd = staticEnd;
    info.relative  = relative;
    info.relMin    = relative ? relMin : 0;
    info.relMax    = relMax;
    info.temps     = uint32_t(tempHigh + 1);

    // our temps: P (this frame's position), Q (the previous frame's), D (every other output)
    const uint32_t P = uint32_t(tempHigh + 1), Q = P + 1, D = P + 2;

    if (D >= 32) {
      why = "too many temps";
      return false;
    }

    // SM 3: two free outputs for TEXCOORD6 / 7 (the game's other outputs are not written any more)
    uint32_t out6 = 0, out7 = 0;

    if (info.major == 3) {
      uint32_t freeOuts[2] = { };
      uint32_t found = 0;

      for (uint32_t r = 0; r < 12 && found < 2; r++)
        if (int32_t(r) != posOut)
          freeOuts[found++] = r;

      out6 = freeOuts[0];
      out7 = freeOuts[1];
    }

    auto isPosition = [&] (uint32_t type, uint32_t reg) {
      return info.major == 2 ? (type == RegRastOut && reg == 0) : (type == RegOutput && int32_t(reg) == posOut);
    };

    auto isOutput = [&] (uint32_t type) {
      return type == RegRastOut || type == RegAttrOut || type == RegOutput;
    };

    out.reserve(words * 2 + 32);
    out.push_back(version);

    // declarations: inputs and samplers as they are; SM 3's outputs: the position kept, TEXCOORD6 / 7 added
    for (const Instr& in : list) {
      if (in.op != OpDcl)
        continue;

      const uint32_t* p = code + in.at + 1;

      if (info.major == 3 && regType(p[1]) == RegOutput && int32_t(regNum(p[1])) != posOut)
        continue;

      out.insert(out.end(), code + in.at, code + in.at + 1 + in.length);
    }

    if (info.major == 3) {
      out.push_back(OpDcl | (2u << 24));
      out.push_back(0x80000000u | UsageTexcoord | (6u << 16));
      out.push_back(dstToken(RegOutput, out6));
      out.push_back(OpDcl | (2u << 24));
      out.push_back(0x80000000u | UsageTexcoord | (7u << 16));
      out.push_back(dstToken(RegOutput, out7));
    }

    // the shader's own constants, and the same values again where its second run reads them (a relative read that lands on a
    // defined register, c[a0 + base], gets the defined value in both runs; the offline test's PARTICLE shader does that)
    for (const Instr& in : list) {
      if (in.op != OpDef)
        continue;

      out.insert(out.end(), code + in.at, code + in.at + 1 + in.length);
      uint32_t reg = regNum(code[in.at + 1]);

      if (reg + offset < 256) {
        size_t first = out.size();
        out.insert(out.end(), code + in.at, code + in.at + 1 + in.length);
        out[first + 1] = withReg(out[first + 1], RegConst, reg + offset);
      }
    }

    // the body twice
    for (uint32_t pass = 0; pass < 2; pass++) {
      for (const Instr& in : list) {
        if (in.op == OpDcl || in.op == OpDef)
          continue;

        size_t first = out.size();
        out.insert(out.end(), code + in.at, code + in.at + 1 + in.length);

        for (uint32_t k = 0; k < in.length; k++) {
          uint32_t& t = out[first + 1 + k];
          uint32_t type = regType(t), reg = regNum(t);

          if (k == 0) {
            if (isPosition(type, reg))
              t = withReg(t, RegTemp, pass ? Q : P);
            else if (isOutput(type))
              t = withReg(t, RegTemp, D);
            continue;
          }

          if (pass == 1 && type == RegConst && ((t & RelativeBit) || reg >= 256 || !defined[reg]))
            t = withReg(t, RegConst, reg + offset);

          if (t & RelativeBit)
            k++;
        }
      }
    }

    // oPos = P, TEXCOORD6 = P, TEXCOORD7 = Q
    auto mov = [&] (uint32_t dst, uint32_t src) {
      out.push_back(OpMov | (2u << 24));
      out.push_back(dst);
      out.push_back(src);
    };

    if (info.major == 2) {
      mov(dstToken(RegRastOut, 0), srcToken(RegTemp, P));
      mov(dstToken(RegOutput, 6), srcToken(RegTemp, P));
      mov(dstToken(RegOutput, 7), srcToken(RegTemp, Q));
    } else {
      mov(dstToken(RegOutput, uint32_t(posOut)), srcToken(RegTemp, P));
      mov(dstToken(RegOutput, out6), srcToken(RegTemp, P));
      mov(dstToken(RegOutput, out7), srcToken(RegTemp, Q));
    }

    out.push_back(OpEnd);
    (void)outsUsed;
    return true;
  }

}
