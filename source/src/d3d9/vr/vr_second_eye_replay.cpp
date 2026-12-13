#include "vr_second_eye_replay.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>

// 10/12 (replay1012): the shader rules and the rewrite of the second-eye replay (see vr_second_eye_replay.h)

namespace dxvk {

  namespace {

    // The game's names of its camera constants (its shader packages, Data\Shaders\shaderpackage*.sdp, read 10/12)
    struct KnownName {
      const char* name;
      VrRepKind   kind;
      bool        main;
    };

    const KnownName g_known[] = {
      { "ModelViewProj",          VrRepKind::Clip,      true  },
      { "SkinModelViewProj",      VrRepKind::Clip,      true  },
      { "WorldViewProj",          VrRepKind::Clip,      true  },
      { "PrevModelViewProj",      VrRepKind::Clip,      false },
      { "WorldView",              VrRepKind::View,      false },
      { "SkinWorldView",          VrRepKind::View,      false },
      { "WorldViewTranspose",     VrRepKind::View,      false },
      { "SkinWorldViewTranspose", VrRepKind::View,      false },
      { "PrevModelView",          VrRepKind::View,      false },
      { "EyePosition",            VrRepKind::EyePoint,  false },
      { "EyePos",                 VrRepKind::EyePoint,  false },
      { "VEyePosition",           VrRepKind::EyePoint,  false },
      { "CameraPos",              VrRepKind::EyePoint,  false },
      { "EyeVector",              VrRepKind::Direction, false },
      { "EyeDir",                 VrRepKind::Direction, false },
      { "BillboardRight",         VrRepKind::Direction, false },
      { "BillboardUp",            VrRepKind::Direction, false },
      { "CameraUp",               VrRepKind::Direction, false },
    };

    uint64_t fnv1a(const void* data, size_t bytes);

    // 10/12 (replay1012d): shaders without a constant table (CTAB stripped), their table from the game's own shader they were made
    // from. h590c5c06096d3df8 (test 0043/0046, the plants wrong in the right eye): the game's GRASS2002.vso (shaderpackage*.sdp, its
    // CTAB: DiffuseDir c0, DiffuseColor c1, ScaleMask c2, WindData c4, AlphaParam c5, AmbientColor c6, AddlParams c7, ModelViewProj
    // c9-c12, FogColor c14, FogParam c15, InstanceData c20+) with 22 tokens more (the instance's w tested against a def -32768 at
    // c250) and no CTAB, made at run time (its bytes in no file of the game, its plugins or the packages). Its bytecode (log 0046):
    // oPos.xyz = dp4 c9/c10/c11 and oPos.w = dp4 c12 of the instance's place (c[a0+20]); the check frame of log 0046: of its 251
    // registers only c9, c11, c12 differ between the eyes (ModelViewProj's rows; c10 the same up to rounding).
    struct TableEntry {
      const char* name;
      uint16_t    reg;
      uint16_t    count;
    };

    struct KnownNoTable {
      uint64_t    hash;
      const char* label;
      TableEntry  entries[12];
    };

    const KnownNoTable g_noTable[] = {
      { 0x590c5c06096d3df8ull, "GRASS2002.vso without CTAB", {
        { "DiffuseDir", 0, 1 }, { "DiffuseColor", 1, 1 }, { "ScaleMask", 2, 1 }, { "WindData", 4, 1 }, { "AlphaParam", 5, 1 },
        { "AmbientColor", 6, 1 }, { "AddlParams", 7, 1 }, { "ModelViewProj", 9, 4 }, { "FogColor", 14, 1 }, { "FogParam", 15, 1 },
        { "InstanceData", 20, 2 }, { nullptr, 0, 0 } } },
    };

    constexpr uint32_t RegConst  = 2;
    constexpr uint32_t RegConst2 = 11;
    constexpr uint32_t RegConst3 = 12;
    constexpr uint32_t RegConst4 = 13;

    uint32_t regType(uint32_t token) {
      return ((token >> 28) & 0x7u) | ((token >> 8) & 0x18u);
    }

    int32_t constIndex(uint32_t token) {
      uint32_t base = token & 0x7FFu;

      switch (regType(token)) {
        case RegConst:  return int32_t(base);
        case RegConst2: return int32_t(base + 2048u);
        case RegConst3: return int32_t(base + 4096u);
        case RegConst4: return int32_t(base + 6144u);
        default:        return -1;
      }
    }

    // The CTAB comment's float constants
    void readTable(const uint8_t* blob, size_t size, std::vector<VrRepItem>& out) {
      // after "CTAB": Size, Creator, Version, Constants, ConstantInfo, Flags, Target
      if (size < 4 + 28)
        return;

      const uint8_t* c = blob + 4;
      size_t csize = size - 4;
      uint32_t hdr[7];
      std::memcpy(hdr, c, sizeof(hdr));
      uint32_t count = hdr[3];
      uint32_t info  = hdr[4];

      for (uint32_t k = 0; k < count && k < 1024; k++) {
        size_t at = size_t(info) + size_t(k) * 20u;

        if (at + 20u > csize)
          return;

        uint32_t nameOffset;
        uint16_t regSet, regIndex, regCount;
        std::memcpy(&nameOffset, c + at, 4);
        std::memcpy(&regSet,     c + at + 4, 2);
        std::memcpy(&regIndex,   c + at + 6, 2);
        std::memcpy(&regCount,   c + at + 8, 2);

        if (regSet != 2 /* D3DXRS_FLOAT4 */ || nameOffset >= csize)
          continue;

        VrRepItem item;
        const char* name = reinterpret_cast<const char*>(c + nameOffset);
        size_t n = 0;

        while (nameOffset + n < csize && name[n] != '\0' && n < 64)
          n++;

        item.name.assign(name, n);
        item.reg   = regIndex;
        item.count = regCount;

        for (const auto& known : g_known) {
          if (item.name == known.name) {
            item.kind = known.kind;
            item.main = known.main;
            break;
          }
        }

        out.push_back(std::move(item));
      }
    }

    inline double dot3(const double* a, const double* b) {
      return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    }

    inline double dot4p(const double* row, const double* p) {
      return row[0] * p[0] + row[1] * p[1] + row[2] * p[2] + row[3];
    }

    void load(const float* c, uint32_t reg, double* out) {
      for (uint32_t i = 0; i < 4; i++)
        out[i] = double(c[reg * 4u + i]);
    }

    VrRepPatch patchOf(uint32_t reg, const double* v) {
      VrRepPatch p;
      p.reg = uint16_t(reg);

      for (uint32_t i = 0; i < 4; i++)
        p.v[i] = float(v[i]);

      return p;
    }

  }


  const char* VrRepShaderRule::nameOf(uint32_t reg) const {
    for (const auto& n : names) {
      if (reg >= n.reg && reg < uint32_t(n.reg) + n.count)
        return n.name.c_str();
    }

    return "(unnamed)";
  }


  const char* vrRepReasonName(uint32_t reason) {
    static const char* names[VrRepReasonCount] = {
      "off", "no_single_pass", "eyes_turned", "right_moved", "not_world", "shader_unknown", "not_camera", "eye_point",
      "view_rows", "fixed_function", "clip_planes", "actor_mask", "texture_upload", "lens_mask", "part_missing",
      "check_frame", "session_off", "no_draws",
    };

    return reason < VrRepReasonCount ? names[reason] : "?";
  }


  namespace {
    std::shared_ptr<VrRepShaderRule> analyzeShader(const void* bytecode, size_t bytes);
  }


  std::shared_ptr<const VrRepShaderRule> vrRepAnalyzeShader(const void* bytecode, size_t bytes) {
    auto rule = analyzeShader(bytecode, bytes);
    rule->id = vrRepShaderName(bytecode, bytes);   // 10/12 (replay1012b)
    return rule;
  }


  namespace {

  std::shared_ptr<VrRepShaderRule> analyzeShader(const void* bytecode, size_t bytes) {
    auto rule = std::make_shared<VrRepShaderRule>();
    const uint32_t* tok = reinterpret_cast<const uint32_t*>(bytecode);
    size_t n = bytes / 4u;

    if (!tok || n < 2) {
      rule->why = "no bytecode";
      return rule;
    }

    uint32_t version = tok[0];
    uint32_t major = (version >> 8) & 0xFFu;
    rule->pixel = (version >> 16) == 0xFFFFu;

    bool table = false;
    std::vector<bool> read(8192, false);
    std::vector<bool> defined(8192, false);
    std::vector<int32_t> relativeBases;
    size_t i = 1;

    while (i < n) {
      uint32_t t = tok[i];

      if (t == 0x0000FFFFu)
        break;

      uint32_t op = t & 0xFFFFu;

      if (op == 0xFFFEu) {
        uint32_t len = (t >> 16) & 0x7FFFu;

        if (len >= 1 && i + 1 + len <= n && tok[i + 1] == 0x42415443u /* 'CTAB' */) {
          readTable(reinterpret_cast<const uint8_t*>(&tok[i + 1]), size_t(len) * 4u, rule->names);
          table = true;
        }

        i += 1 + len;
        continue;
      }

      size_t len = 0;

      if (major >= 2) {
        len = (t >> 24) & 0xFu;
      } else if (op == 0x51u) {
        len = 5;   // def: the register and four values
      } else {
        // SM 1: the parameters have bit 31 set, the next instruction not
        while (i + 1 + len < n && (tok[i + 1 + len] & 0x80000000u))
          len++;
      }

      if (i + 1 + len > n)
        break;

      if (op == 0x51u) {
        int32_t reg = constIndex(tok[i + 1]);

        if (reg >= 0)
          defined[size_t(reg)] = true;
      } else if (op != 0x1Fu && op != 0x2Fu && op != 0x30u && op != 0xFFFDu) {
        // dcl, defi, defb, phase: no float constant read
        for (size_t p = 1; p <= len; p++) {
          uint32_t param = tok[i + p];
          int32_t reg = constIndex(param);

          if (reg < 0)
            continue;

          if (param & (1u << 13))
            relativeBases.push_back(reg);
          else
            read[size_t(reg)] = true;

          rule->readMax = std::max(rule->readMax, uint32_t(reg) + 1u);
        }
      }

      i += 1 + len;
    }

    // 10/12 (replay1012d): a shader without CTAB in our table
    if (!table) {
      uint64_t h = fnv1a(bytecode, bytes);

      for (const auto& k : g_noTable) {
        if (k.hash != h)
          continue;

        for (const auto& t : k.entries) {
          if (!t.name)
            break;

          VrRepItem item;
          item.name  = t.name;
          item.reg   = t.reg;
          item.count = t.count;

          for (const auto& known : g_known) {
            if (item.name == known.name) {
              item.kind = known.kind;
              item.main = known.main;
              break;
            }
          }

          rule->names.push_back(std::move(item));
        }

        rule->table = k.label;
        table = true;
      }
    }

    // 10/12 (replay1012d): what the shader reads (the check compares only these; a relative read: from its base on)
    rule->readMask.assign(8192, false);

    for (size_t r = 0; r < read.size(); r++)
      rule->readMask[r] = read[r] && !defined[r];

    for (int32_t base : relativeBases) {
      for (size_t r = size_t(base); r < 8192u && r < size_t(base) + 256u; r++)
        rule->readMask[r] = rule->readMask[r] || !defined[r];
    }

    // The camera's constants, clip rows first (the main ones before the frame before's), then views, eye points, directions
    for (const auto& item : rule->names) {
      if (item.kind != VrRepKind::Other)
        rule->items.push_back(item);

      rule->readMax = std::max(rule->readMax, uint32_t(item.reg) + item.count);
    }

    std::stable_sort(rule->items.begin(), rule->items.end(), [] (const VrRepItem& a, const VrRepItem& b) {
      if (a.kind != b.kind)
        return uint32_t(a.kind) < uint32_t(b.kind);
      return a.main > b.main;
    });

    bool anyRead = false;

    for (size_t r = 0; r < read.size(); r++)
      anyRead |= read[r] && !defined[r];

    anyRead |= !relativeBases.empty();

    if (!table) {
      rule->why = anyRead ? "no constant table" : "";
      rule->ok  = !anyRead;
      return rule;
    }

    auto named = [&rule] (uint32_t reg) {
      for (const auto& item : rule->names) {
        if (reg >= item.reg && reg < uint32_t(item.reg) + item.count)
          return true;
      }
      return false;
    };

    for (size_t r = 0; r < read.size(); r++) {
      if (read[r] && !defined[r] && !named(uint32_t(r))) {
        rule->why = "a constant read that has no name: c" + std::to_string(r);
        return rule;
      }
    }

    for (const auto& item : rule->items) {
      if (item.kind == VrRepKind::Clip && item.count != 4) {
        rule->why = "clip rows not 4: " + item.name + " c" + std::to_string(item.reg) + " x" + std::to_string(item.count);
        return rule;
      }

      if (item.kind == VrRepKind::View && (item.count < 2 || item.count > 4)) {
        rule->why = "view rows not 2 to 4: " + item.name + " c" + std::to_string(item.reg) + " x" + std::to_string(item.count);
        return rule;
      }

      // 10/12 (replay1012b): a def inside a camera constant is no reason to refuse. The game's sky shaders (SKY.vso, SKYSTARS.vso and
      // 142 more of its packages) keep ModelViewProj at c0-c3 in their table but read only its rows x, y, w; their c2 is a def (the sky
      // pushed to the far plane). A def'd register is the shader's own value (DXVK puts it in the shader), so the rewritten row the
      // replay writes there is never read; the rows the rewrite works from are the game's, set in full.

      for (int32_t base : relativeBases) {
        if (base >= int32_t(item.reg) && base < int32_t(item.reg) + int32_t(item.count)) {
          rule->why = "relative addressing into a camera constant: " + item.name + " c" + std::to_string(base) + "[a0]";
          return rule;
        }
      }
    }

    rule->ok = true;
    return rule;
  }

  }


  namespace {

    uint64_t fnv1a(const void* data, size_t bytes) {
      const uint8_t* p = reinterpret_cast<const uint8_t*>(data);
      uint64_t h = 0xCBF29CE484222325ull;

      for (size_t i = 0; i < bytes; i++) {
        h ^= p[i];
        h *= 0x100000001B3ull;
      }

      return h;
    }

    std::mutex                                 s_sdpMutex;
    bool                                       s_sdpRead = false;
    std::unordered_map<uint64_t, std::string>  s_sdpNames;

    // The game's packages: uint32 magic, count, size; then each entry a 0x100-byte name, a uint32 size and the bytecode
    void readPackages() {
      for (uint32_t k = 0; k < 64; k++) {
        char path[64];
        std::snprintf(path, sizeof(path), "Data/Shaders/shaderpackage%03u.sdp", k);
        FILE* f = std::fopen(path, "rb");

        if (!f)
          continue;

        std::vector<uint8_t> d;
        uint8_t buf[65536];
        size_t got;

        while ((got = std::fread(buf, 1, sizeof(buf), f)) != 0)
          d.insert(d.end(), buf, buf + got);

        std::fclose(f);

        if (d.size() < 12)
          continue;

        uint32_t count;
        std::memcpy(&count, d.data() + 4, 4);
        size_t at = 12;

        for (uint32_t e = 0; e < count && at + 0x104 <= d.size(); e++) {
          const char* name = reinterpret_cast<const char*>(d.data() + at);
          size_t n = 0;

          while (n < 0x100 && name[n] != '\0')
            n++;

          uint32_t size;
          std::memcpy(&size, d.data() + at + 0x100, 4);
          at += 0x104;

          if (at + size > d.size())
            break;

          char pkg[8];
          std::snprintf(pkg, sizeof(pkg), "%03u/", k);
          s_sdpNames.emplace(fnv1a(d.data() + at, size), std::string(pkg) + std::string(name, n));
          at += size;
        }
      }
    }

  }


  size_t vrRepShaderNamesKnown() {
    std::lock_guard<std::mutex> lock(s_sdpMutex);
    return s_sdpNames.size();
  }


  std::string vrRepShaderName(const void* bytecode, size_t bytes) {
    if (!bytecode || !bytes)
      return "none";

    uint64_t h = fnv1a(bytecode, bytes);
    std::lock_guard<std::mutex> lock(s_sdpMutex);

    if (!s_sdpRead) {
      s_sdpRead = true;
      readPackages();
    }

    auto e = s_sdpNames.find(h);

    if (e != s_sdpNames.end())
      return e->second;

    char b[24];
    std::snprintf(b, sizeof(b), "h%016llx", static_cast<unsigned long long>(h));
    return b;
  }


  uint32_t vrRepRewrite(const VrRepShaderRule& rule, const float* c, uint32_t regs, const VrRepEyes& e,
      VrRepXform& xf, std::vector<VrRepPatch>& out, const char** failName) {
    // 10/12 (replay1012c): a draw centered on the eye (VrRepXform::centered) gets no eye offset, its eye points stay
    double dx = xf.centered ? 0.0 : e.d[0], dy = xf.centered ? 0.0 : e.d[1], dz = xf.centered ? 0.0 : e.d[2];

    for (const auto& item : rule.items) {
      if (uint32_t(item.reg) + item.count > regs) {
        *failName = item.name.c_str();
        return VrRepShaderUnknown;
      }

      switch (item.kind) {
        case VrRepKind::Clip: {
          double r0[4], r1[4], r2[4], r3[4], vx[4], vy[4];
          load(c, item.reg + 0, r0);
          load(c, item.reg + 1, r1);
          load(c, item.reg + 2, r2);
          load(c, item.reg + 3, r3);

          for (uint32_t i = 0; i < 4; i++) {
            vx[i] = e.hxL * r0[i] + e.cxL * r3[i];
            vy[i] = e.hyL * r1[i] + e.cyL * r3[i];
          }

          // A camera's rows: the view axes in the model's space at right angles and of one length (the model's scale)
          double s2 = dot3(r3, r3);
          double xx = dot3(vx, vx), yy = dot3(vy, vy);
          double tol = 2e-3 * s2;

          if (!(s2 > 1e-20) || std::abs(xx - s2) > tol || std::abs(yy - s2) > tol
           || std::abs(dot3(vx, vy)) > tol || std::abs(dot3(vx, r3)) > tol || std::abs(dot3(vy, r3)) > tol) {
            *failName = item.name.c_str();
            return VrRepNotCamera;
          }

          if (item.main && !xf.valid) {
            xf.valid = true;
            xf.s2 = s2;

            for (uint32_t i = 0; i < 4; i++) {
              xf.vx[i] = vx[i];
              xf.vy[i] = vy[i];
              xf.vz[i] = r3[i];
            }

            // 10/12 (replay1012c): the model's origin on the eye (view-space offset under 1 game unit), not a skinned draw (its
            // SkinModelViewProj has no offset because the bones carry the camera: those keep the eye offset). The sky (SKY*.vso):
            // the user saw it wrong in the right eye with the offset (4de06746e2f7: replay_check ModelViewProj bad, the game's right
            // eye has only the projection changed)
            // 10/12 (replay1012d): and every sky shader by name (SKY*.vso: SKYT.vso, the sun / moon / clouds placed off the eye but
            // carried with it, still bad in the check of log 0046 with the offset)
            if ((item.name.compare(0, 4, "Skin") != 0 && std::abs(vx[3]) < 1.0 && std::abs(vy[3]) < 1.0 && std::abs(r3[3]) < 1.0)
             || rule.id.find("/SKY") != std::string::npos) {
              xf.centered = true;
              dx = dy = dz = 0.0;
            }
          }

          // The right eye: its view = the left's moved by d (the same axes); its projection from its own frustum
          double a = dot3(r2, r3) / s2;
          double n0[4], n1[4], n2[4], n3[4];

          for (uint32_t i = 0; i < 4; i++) {
            n3[i] = r3[i];
            n2[i] = r2[i];
          }

          n3[3] -= dz;
          n2[3] -= a * dz;

          for (uint32_t i = 0; i < 4; i++) {
            double ex = vx[i] - (i == 3 ? dx : 0.0);
            double ey = vy[i] - (i == 3 ? dy : 0.0);
            n0[i] = (ex - e.cxR * n3[i]) / e.hxR;
            n1[i] = (ey - e.cyR * n3[i]) / e.hyR;
          }

          out.push_back(patchOf(item.reg + 0, n0));
          out.push_back(patchOf(item.reg + 1, n1));
          out.push_back(patchOf(item.reg + 2, n2));
          out.push_back(patchOf(item.reg + 3, n3));
          break;
        }

        case VrRepKind::View: {
          const double d[3] = { dx, dy, dz };
          const double* fromClip[3] = { xf.vx, xf.vy, xf.vz };

          for (uint32_t j = 0; j < item.count && j < 3; j++) {
            double row[4];
            load(c, item.reg + j, row);

            // Checked against the clip rows' view when the shader has both
            if (xf.valid && item.name.compare(0, 4, "Prev") != 0) {
              double scale = std::sqrt(xf.s2) + std::abs(fromClip[j][3]);

              for (uint32_t i = 0; i < 4; i++) {
                if (std::abs(row[i] - fromClip[j][i]) > 1e-3 * scale) {
                  *failName = item.name.c_str();
                  return VrRepViewRows;
                }
              }
            }

            row[3] -= d[j];
            out.push_back(patchOf(item.reg + j, row));
          }
          break;
        }

        case VrRepKind::EyePoint: {
          double p[4];
          load(c, item.reg, p);

          if (xf.valid) {
            double ex = dot4p(xf.vx, p), ey = dot4p(xf.vy, p), ez = dot4p(xf.vz, p);
            double tol = 0.5 * std::sqrt(xf.s2) + 1e-5 * (std::abs(xf.vx[3]) + std::abs(xf.vy[3]) + std::abs(xf.vz[3]));

            if (std::abs(ex) < tol && std::abs(ey) < tol && std::abs(ez) < tol) {
              // The eye in the model's space: moved by d along the view axes there
              for (uint32_t i = 0; i < 3; i++)
                p[i] += (dx * xf.vx[i] + dy * xf.vy[i] + dz * xf.vz[i]) / xf.s2;

              out.push_back(patchOf(item.reg, p));
              break;
            }
          }

          double w[3] = { p[0] - e.posL[0], p[1] - e.posL[1], p[2] - e.posL[2] };
          double far = std::abs(e.posL[0]) + std::abs(e.posL[1]) + std::abs(e.posL[2]);

          if (std::sqrt(dot3(w, w)) < 0.5 + 1e-6 * far) {
            // The eye in the world (centered: the eye's own, kept)
            if (xf.centered)
              break;

            for (uint32_t i = 0; i < 3; i++)
              p[i] = e.posR[i];

            out.push_back(patchOf(item.reg, p));
            break;
          }

          if (std::abs(p[0]) + std::abs(p[1]) + std::abs(p[2]) < 1e-6)
            break;   // the view's own origin (or not set): the same for both eyes

          *failName = item.name.c_str();
          return VrRepEyePoint;
        }

        case VrRepKind::Direction:
        case VrRepKind::Other:
          break;
      }
    }

    return VrRepReasonCount;
  }

}
