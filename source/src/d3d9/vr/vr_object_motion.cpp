#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#include "vr_object_motion.h"
#include "vr_object_motion_patch.h"

#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  // d3dcompiler_47's blob (as vr_actor_mask.cpp's; its own name here)
  struct VrObjMotionBlob : public IUnknown {
    virtual LPVOID STDMETHODCALLTYPE GetBufferPointer() = 0;
    virtual SIZE_T STDMETHODCALLTYPE GetBufferSize() = 0;
  };

  bool g_vrObjMotionTrack = false;

  namespace {

    using CompileFn = HRESULT (WINAPI*)(LPCVOID source, SIZE_T size, LPCSTR name, const void* defines, void* include,
      LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, VrObjMotionBlob** code, VrObjMotionBlob** errors);

    // Where the frame before's constants go (proven offline on all 404 different SM 2/3 vertex shaders of the 16 packages: the
    // game's own shaders read c0-c85 statically and define c0-c85 at most: fnv-re\objmv0812\verify_result.txt)
    constexpr uint32_t Offset = 128;
    // The pixel shader's register (c30; vr_actor_mask's colour is c31)
    constexpr UINT SizeRegister = 30;

    // (previous - current) in the drawn picture's pixels, valid in blue, marked in alpha
    const char PixelSource[] =
      "float4 size : register(c30);\n"
      "float4 main(float4 cur : TEXCOORD6, float4 prev : TEXCOORD7) : COLOR0 {\n"
      "  float ok = step(1e-4, cur.w) * step(1e-4, prev.w);\n"
      "  float2 pc = (cur.xy / max(cur.w, 1e-4) * float2(0.5, -0.5) + 0.5) * size.xy;\n"
      "  float2 pp = (prev.xy / max(prev.w, 1e-4) * float2(0.5, -0.5) + 0.5) * size.xy;\n"
      "  return float4((pp - pc) * ok, ok, 1.0 + size.z);\n"   // (08/12 marks1649-0812: z 1 = a first-person pixel, alpha 2)
      "}\n";

    // 11/12 (fsr31igual-1112, d3d9.vrFsr31NativeAlphaTest): MODWVR's textured variant (MODWVR 0x1062d8c0): an alpha-tested draw keeps its
    // test on the texture's alpha (here by clip against the game's ALPHAREF in c29, GREATER / GREATEREQUAL only), so the transparent part of a
    // leaf, a grass card or hair writes no vector over what is behind it
    const char PixelSourceTex[] =
      "float4 size : register(c30);\n"
      "float4 aref : register(c29);\n"
      "sampler2D pic : register(s0);\n"
      "float4 main(float4 cur : TEXCOORD6, float4 prev : TEXCOORD7, float4 uv : TEXCOORD0) : COLOR0 {\n"
      "  clip(tex2D(pic, uv.xy).a - aref.x);\n"
      "  float ok = step(1e-4, cur.w) * step(1e-4, prev.w);\n"
      "  float2 pc = (cur.xy / max(cur.w, 1e-4) * float2(0.5, -0.5) + 0.5) * size.xy;\n"
      "  float2 pp = (prev.xy / max(prev.w, 1e-4) * float2(0.5, -0.5) + 0.5) * size.xy;\n"
      "  return float4((pp - pc) * ok, ok, 1.0 + size.z);\n"
      "}\n";
    constexpr UINT AlphaRefRegister = 29;

    struct ShaderEntry {
      Com<IDirect3DVertexShader9> original;   // held: its address is not reused while it is in the cache
      Com<IDirect3DVertexShader9> patched;
      VrObjMotionPatchInfo        info;
      bool                        ok = false;
    };

    struct History {
      uint32_t                    frame[2] = { ~0u, ~0u };
      IDirect3DVertexShader9*     vs[2] = { nullptr, nullptr };
      uint32_t                    count[2] = { 0, 0 };
      float                       c[2][Offset * 4];
    };

    struct Upload {
      uint32_t end   = 0;
      uint64_t stamp = 0;
    };

    // the window's counters (the 'VR: Stats objmv' line)
    struct Win {
      uint64_t frames = 0, eyes = 0, seen = 0, vec = 0, vecSkinned = 0, vecRigid = 0, vecFirst = 0;
      uint64_t firstSeen = 0, dup = 0, noGeometry = 0, fixedFunction = 0, unpatchable = 0, paletteBig = 0, paletteUnknown = 0;
      uint64_t notEyeTarget = 0, constsFailed = 0, budget = 0, shaderNew = 0, restores = 0;
      double   cpuUs = 0.0, cpuFrameMax = 0.0, cpuFrame = 0.0;
      uint32_t perEyeMax = 0, rangeMax = 0;
      uint64_t gridPixels = 0, objPixels = 0;
      double   errObject = 0.0, errCamera = 0.0, errStill = 0.0;
      double   gpuMs = 0.0, gpuMsMax = 0.0;
      uint64_t gpuFrames = 0, gpuDraws = 0, gpuLost = 0;
      // 08/12 (crash0812b, the right eye): the same per eye (0 left, 1 right)
      uint64_t vecEye[2] = { }, firstSeenEye[2] = { }, paletteBigEye[2] = { }, gridEye[2] = { }, objPxEye[2] = { };
      double   errObjEye[2] = { }, errCamEye[2] = { };
    };

    bool     g_on = false;
    bool     g_failed = false;
    uint32_t g_maxDraws = 1024;
    bool     g_firstPerson = false;
    bool     g_fpMark = false;   // 08/12 (marks1649-0812, d3d9.vrFrameGenNearDraw): first-person pixels alpha 2
    uint32_t g_eyeFrame[2] = { 0, 0 };
    uint32_t g_eyeDraws[2] = { 0, 0 };

    IDirect3DDevice9*          g_device = nullptr;
    Com<IDirect3DPixelShader9> g_ps2, g_ps3;
    Com<IDirect3DPixelShader9> g_ps2t, g_ps3t;   // 11/12 (fsr31igual-1112): the textured variant
    bool     g_natAlphaTest = false, g_drawAte = false, g_texBound = false, g_texFailed = false;
    DWORD    g_drawRef = 0, g_drawFunc = 0;
    float    g_savedPs29[4] = { };
    uint64_t g_texDraws = 0;
    std::unordered_map<IDirect3DVertexShader9*, ShaderEntry>     g_shaders;
    std::unordered_map<uint64_t, std::unique_ptr<History>>       g_history[2];
    uint64_t g_shadersMade = 0, g_shadersRefused = 0;
    uint32_t g_refusedLogged = 0, g_paletteLogged = 0, g_firstLogged = 0;

    // the game's constant uploads: by start register, the last one's end and when (g_stamp counts uploads)
    Upload   g_uploads[256];
    uint64_t g_stamp = 0;
    uint32_t g_gameHigh = 0;     // the highest register + 1 the game ever uploaded
    bool     g_ours = false;     // our own SetVertexShaderConstantF calls are not the game's

    // what Restore puts back
    bool                        g_bound = false;
    Com<IDirect3DVertexShader9> g_boundVs;
    float                       g_savedPs[4] = { };
    std::vector<float>          g_savedHigh;
    uint32_t                    g_savedHighCount = 0;

    // GPU time: timestamp pairs around our draws on one frame in 60 (both eyes), read later without waiting
    constexpr uint32_t GpuPairs = 384;
    std::vector<Com<IDirect3DQuery9>> g_gpuQ;
    Com<IDirect3DQuery9> g_gpuFreq;
    uint32_t g_gpuUsed = 0, g_gpuPendingFor = 0;
    bool     g_gpuSampling = false, g_gpuPending = false, g_gpuBroken = false;
    int32_t  g_gpuOpen = -1;

    Win g_win;
    std::chrono::steady_clock::time_point g_winStart;
    bool g_winStarted = false;

    bool compile(const char* target, Com<VrObjMotionBlob>& code, const char* source = PixelSource) {
      static CompileFn compileFn = [] {
        HMODULE module = LoadLibraryA("d3dcompiler_47.dll");
        return module ? reinterpret_cast<CompileFn>(GetProcAddress(module, "D3DCompile")) : nullptr;
      } ();

      if (!compileFn)
        return false;

      VrObjMotionBlob* blob = nullptr;
      VrObjMotionBlob* errors = nullptr;
      HRESULT hr = compileFn(source, std::strlen(source), "vr_object_motion", nullptr, nullptr, "main", target, 0, 0, &blob, &errors);

      if (errors) {
        if (FAILED(hr))
          Logger::err(str::format("VR: Object motion: the pixel shader (", target, ") did not compile: ",
            static_cast<const char*>(errors->GetBufferPointer())));
        errors->Release();
      }

      if (FAILED(hr) || !blob)
        return false;

      code = blob;
      blob->Release();
      return true;
    }

    bool ready(IDirect3DDevice9* device) {
      if (g_failed)
        return false;

      if (g_device != device) {
        g_ps2 = nullptr;
        g_ps3 = nullptr;
        g_ps2t = nullptr;
        g_ps3t = nullptr;
        g_shaders.clear();
        g_history[0].clear();
        g_history[1].clear();
        g_gpuQ.clear();
        g_gpuFreq = nullptr;
        g_gpuPending = g_gpuSampling = false;
        g_device = device;
      }

      if (g_ps2 == nullptr) {
        Com<VrObjMotionBlob> p2, p3;

        if (!compile("ps_2_0", p2) || !compile("ps_3_0", p3)
         || FAILED(device->CreatePixelShader(static_cast<const DWORD*>(p2->GetBufferPointer()), &g_ps2))
         || FAILED(device->CreatePixelShader(static_cast<const DWORD*>(p3->GetBufferPointer()), &g_ps3))) {
          Logger::err("VR: Object motion: its pixel shader could not be made: OFF for the session (the actor vectors as before)");
          g_ps2 = nullptr;
          g_ps3 = nullptr;
          g_failed = true;
          return false;
        }

        Logger::info("VR: Object motion: its pixel shaders made (ps_2_0 and ps_3_0: (previous - current) drawn pixels, valid, marked)");
      }

      // 11/12 (fsr31igual-1112): the textured variant, once (failing it, the vector draws stay untextured)
      if (g_natAlphaTest && g_ps2t == nullptr && !g_texFailed) {
        Com<VrObjMotionBlob> p2, p3;

        if (!compile("ps_2_0", p2, PixelSourceTex) || !compile("ps_3_0", p3, PixelSourceTex)
         || FAILED(device->CreatePixelShader(static_cast<const DWORD*>(p2->GetBufferPointer()), &g_ps2t))
         || FAILED(device->CreatePixelShader(static_cast<const DWORD*>(p3->GetBufferPointer()), &g_ps3t))) {
          g_ps2t = nullptr;
          g_ps3t = nullptr;
          g_texFailed = true;
          Logger::warn("VR: Object motion: the textured (alpha-tested) variant could not be made: the vector draws stay untextured");
        } else {
          Logger::info("VR: Object motion: the textured variant made (fsr31igual-1112: an alpha-tested draw's vectors clipped by its texture's alpha, MODWVR's way)");
        }
      }

      return true;
    }

    ShaderEntry* shaderFor(IDirect3DDevice9* device, IDirect3DVertexShader9* vs) {
      auto found = g_shaders.find(vs);

      if (found != g_shaders.end())
        return &found->second;

      ShaderEntry& entry = g_shaders[vs];
      entry.original = vs;
      g_win.shaderNew++;

      UINT size = 0;
      const char* why = nullptr;
      std::vector<uint32_t> code, patched;

      if (FAILED(vs->GetFunction(nullptr, &size)) || size < 8) {
        why = "no bytecode kept for the shader";
      } else {
        code.resize((size + 3) / 4);

        if (FAILED(vs->GetFunction(code.data(), &size)))
          why = "no bytecode kept for the shader";
        else if (vrObjMotionPatchVs(code.data(), code.size(), Offset, patched, entry.info, why)
              && FAILED(device->CreateVertexShader(reinterpret_cast<const DWORD*>(patched.data()), &entry.patched)))
          why = "the device refused the rewritten shader";
      }

      entry.ok = !why && entry.patched != nullptr;
      (entry.ok ? g_shadersMade : g_shadersRefused)++;

      if (!entry.ok && g_refusedLogged < 24) {
        g_refusedLogged++;
        Logger::info(str::format("VR: Object motion: vertex shader ", uint32_t(uintptr_t(vs)), " (", size, " bytes) could not be rewritten: ",
          why ? why : "?", "; its draws keep the camera's motion"));
      } else if (entry.ok && g_shadersMade <= 4) {
        Logger::info(str::format("VR: Object motion: vertex shader ", uint32_t(uintptr_t(vs)), " rewritten: vs_", entry.info.major,
          ", ", entry.info.instructions, " instructions run twice, constants read statically up to c", int32_t(entry.info.staticEnd) - 1,
          entry.info.relative ? str::format(", relative from c", entry.info.relMin, " to c", entry.info.relMax) : std::string(),
          ", the frame before's at c", Offset, "+ (", patched.size() * 4, " bytes)"));
      }

      return &entry;
    }

    // the bone palette's end: the newest upload holding relMin, carried over uploads that start where it ends (piece by piece)
    uint32_t paletteEnd(uint32_t relMin, uint32_t relMax, uint32_t& pieces) {
      uint64_t best = 0;
      uint32_t end = 0;
      pieces = 0;

      for (uint32_t s = 0; s <= relMin && s < 256; s++) {
        if (g_uploads[s].stamp > best && g_uploads[s].end > relMin) {
          best = g_uploads[s].stamp;
          end = g_uploads[s].end;
        }
      }

      if (!best)
        return 0;

      pieces = 1;

      while (end < 256 && g_uploads[end].end > end && g_uploads[end].stamp + 512 > best && pieces < 128) {
        end = g_uploads[end].end;
        pieces++;
      }

      return end > relMax ? end : 0;
    }

    uint64_t keyOf(void* geometry, INT base, UINT start, UINT count) {
      uint64_t k = uint64_t(uintptr_t(geometry));
      k = k * 0x9E3779B97F4A7C15ull ^ uint64_t(uint32_t(base));
      k = k * 0x9E3779B97F4A7C15ull ^ uint64_t(start);
      k = k * 0x9E3779B97F4A7C15ull ^ uint64_t(count);
      return k ^ (k >> 29);
    }

    void gpuRead() {
      if (!g_gpuPending || !g_device)
        return;

      UINT64 freq = 0;
      bool all = g_gpuFreq != nullptr && g_gpuFreq->GetData(&freq, sizeof(freq), 0) == S_OK && freq > 0;
      double ticks = 0.0;

      for (uint32_t i = 0; all && i + 1 < g_gpuUsed; i += 2) {
        UINT64 a = 0, b = 0;

        if (g_gpuQ[i]->GetData(&a, sizeof(a), 0) != S_OK || g_gpuQ[i + 1]->GetData(&b, sizeof(b), 0) != S_OK) {
          all = false;
          break;
        }

        if (b > a)
          ticks += double(b - a);
      }

      if (all) {
        double ms = ticks * 1000.0 / double(freq);
        g_win.gpuMs += ms;
        g_win.gpuMsMax = std::max(g_win.gpuMsMax, ms);
        g_win.gpuFrames++;
        g_win.gpuDraws += g_gpuUsed / 2;
        g_gpuPending = false;
        g_gpuUsed = 0;
      } else if (g_eyeFrame[0] - g_gpuPendingFor > 30) {
        g_win.gpuLost++;
        g_gpuPending = false;
        g_gpuUsed = 0;
      }
    }

    IDirect3DQuery9* gpuQuery() {
      if (!g_gpuSampling || g_gpuBroken || g_gpuUsed >= GpuPairs * 2)
        return nullptr;

      if (g_gpuQ.size() <= g_gpuUsed) {
        Com<IDirect3DQuery9> made;

        if (FAILED(g_device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &made)) || made == nullptr) {
          g_gpuBroken = true;
          Logger::warn("VR: Object motion: timestamp queries cannot be made: gpu_ms not measured");
          return nullptr;
        }

        g_gpuQ.push_back(made);
      }

      return g_gpuQ[g_gpuUsed++].ptr();
    }

    void logWindow(double seconds) {
      Win& w = g_win;
      auto per = [&] (double v, uint64_t n) { return n ? v / double(n) : 0.0; };
      double errScale = w.objPixels ? 255.0 / double(w.objPixels) : 0.0;
      Logger::info(str::format("VR: Stats objmv: win=", seconds, " on=", g_on && !g_failed ? 1 : 0, " frames=", w.frames, " eyes=", w.eyes,
        " seen=", w.seen, " vec=", w.vec, " vec_skinned=", w.vecSkinned, " vec_rigid=", w.vecRigid, " vec_first=", w.vecFirst,
        " vec_per_eye=", per(double(w.vec), w.eyes), " per_eye_max=", w.perEyeMax,
        " plain_first_seen=", w.firstSeen, " dup=", w.dup, " no_geometry=", w.noGeometry, " fixed_function=", w.fixedFunction,
        " unpatchable=", w.unpatchable, " palette_big=", w.paletteBig, " palette_unknown=", w.paletteUnknown,
        " not_eye_target=", w.notEyeTarget, " consts_failed=", w.constsFailed, " budget=", w.budget,
        " shaders_new=", w.shaderNew, " shaders_ok=", g_shadersMade, " shaders_refused=", g_shadersRefused,
        " range_max=", w.rangeMax, " restore_high=", w.restores,
        " cpu_us=", per(w.cpuUs, w.frames), " cpu_us_max=", w.cpuFrameMax,
        " gpu_ms=", per(w.gpuMs, w.gpuFrames), " gpu_ms_max=", w.gpuMsMax, " gpu_frames=", w.gpuFrames, " gpu_draws=", w.gpuDraws, " gpu_lost=", w.gpuLost,
        " grid_px=", w.gridPixels, " obj_px=", w.objPixels, " obj_share=", per(double(w.objPixels) * 100.0, w.gridPixels),
        " err_obj=", w.errObject * errScale, " err_cam=", w.errCamera * errScale, " err_still=", w.errStill * errScale,
        // 08/12 (crash0812b): per eye (l = eye 0, r = eye 1)
        " vec_l=", w.vecEye[0], " vec_r=", w.vecEye[1], " first_seen_l=", w.firstSeenEye[0], " first_seen_r=", w.firstSeenEye[1],
        " palette_big_l=", w.paletteBigEye[0], " palette_big_r=", w.paletteBigEye[1],
        " obj_share_l=", per(double(w.objPxEye[0]) * 100.0, w.gridEye[0]), " obj_share_r=", per(double(w.objPxEye[1]) * 100.0, w.gridEye[1]),
        " err_obj_l=", per(w.errObjEye[0] * 255.0, w.objPxEye[0]), " err_obj_r=", per(w.errObjEye[1] * 255.0, w.objPxEye[1]),
        " err_cam_l=", per(w.errCamEye[0] * 255.0, w.objPxEye[0]), " err_cam_r=", per(w.errCamEye[1] * 255.0, w.objPxEye[1]),
        // 08/12 (fgfix0812, memory): what this file keeps (the history: entries kept 120 frames, pruned every 300; the rewritten shaders: session)
        " hist_n=", g_history[0].size() + g_history[1].size(), " hist_kb=", uint64_t((g_history[0].size() + g_history[1].size()) * (sizeof(History) + 32u)) / 1024u,
        " shaders_cached=", g_shaders.size()));
      g_win = Win();
    }

  }


  void vrObjMotionConfigure(bool on, uint32_t maxDraws) {
    g_on = on;
    g_maxDraws = std::clamp(maxDraws, 16u, 4096u);
    g_vrObjMotionTrack = on;
    Logger::info(on
      ? str::format("VR: Object motion ON (objmv0812, d3d9.vrObjectMotionVectors): skinned and moving draws of the eye's scene and first-person passes ",
          "drawn again with the game's own vertex shader run with this frame's and the frame before's constants (c", Offset, "+), their (previous - current) ",
          "pixels in the actor mask for the motion pass; at most ", g_maxDraws, " a eye (d3d9.vrObjectMotionMaxDraws); line 'VR: Stats objmv' every 5 s")
      : std::string("VR: Object motion off (d3d9.vrObjectMotionVectors)"));
  }


  bool vrObjMotionOn() {
    return g_on && !g_failed;
  }


  void vrObjMotionNoteVsConstants(uint32_t start, uint32_t count) {
    if (g_ours || start >= 256 || !count)
      return;

    uint32_t end = std::min(start + count, 256u);
    g_uploads[start].end = end;
    g_uploads[start].stamp = ++g_stamp;
    g_gameHigh = std::max(g_gameHigh, end);
  }


  void vrObjMotionEyeBegin(uint32_t eye) {
    if (!g_on || eye > 1)
      return;

    if (!g_winStarted) {
      g_winStarted = true;
      g_winStart = std::chrono::steady_clock::now();
    }

    g_win.perEyeMax = std::max(g_win.perEyeMax, g_eyeDraws[eye]);
    g_eyeFrame[eye]++;
    g_eyeDraws[eye] = 0;
    g_win.eyes++;

    if (eye != 0)
      return;

    // a frame: its CPU time, the GPU sample, the 5 s line, the history's old entries
    g_win.frames++;
    g_win.cpuFrameMax = std::max(g_win.cpuFrameMax, g_win.cpuFrame);
    g_win.cpuFrame = 0.0;
    gpuRead();

    if (g_gpuSampling) {
      g_gpuSampling = false;
      g_gpuPending = g_gpuUsed > 0;
      g_gpuPendingFor = g_eyeFrame[0];

      if (!g_gpuPending)
        g_gpuUsed = 0;
    } else if (!g_gpuPending && !g_gpuBroken && g_device && g_eyeFrame[0] % 60 == 0) {
      if (g_gpuFreq == nullptr && FAILED(g_device->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &g_gpuFreq)))
        g_gpuBroken = true;

      if (g_gpuFreq != nullptr) {
        g_gpuFreq->Issue(D3DISSUE_END);
        g_gpuSampling = true;
        g_gpuUsed = 0;
      }
    }

    if (g_eyeFrame[0] % 300 == 0) {
      for (uint32_t e = 0; e < 2; e++) {
        for (auto i = g_history[e].begin(); i != g_history[e].end(); ) {
          const History& h = *i->second;
          uint32_t newest = std::max(h.frame[0] == ~0u ? 0u : h.frame[0], h.frame[1] == ~0u ? 0u : h.frame[1]);
          i = g_eyeFrame[e] - newest > 120 ? g_history[e].erase(i) : std::next(i);
        }
      }
    }

    double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_winStart).count();

    if (seconds >= 5.0) {
      logWindow(seconds);
      g_winStart = std::chrono::steady_clock::now();
    }
  }


  void vrObjMotionFirstPerson(bool on) {
    g_firstPerson = on;
  }


  void vrObjMotionSetFirstPersonMark(bool on) {
    g_fpMark = on;
  }


  int vrObjMotionSetup(IDirect3DDevice9* device, uint32_t eye, void* geometry, bool skinned, INT base, UINT start, UINT count,
      uint32_t vsMajor, const D3DVIEWPORT9& viewport) {
    g_bound = false;

    if (!g_on || eye > 1 || !device || !ready(device))
      return 0;

    g_win.seen++;

    if (!geometry) {
      g_win.noGeometry++;
      return 0;
    }

    if (g_eyeDraws[eye] >= g_maxDraws) {
      g_win.budget++;
      return 0;
    }

    Com<IDirect3DVertexShader9> vs;

    if (FAILED(device->GetVertexShader(&vs)) || vs == nullptr) {
      g_win.fixedFunction++;
      return 0;
    }

    ShaderEntry* shader = shaderFor(device, vs.ptr());

    if (!shader || !shader->ok) {
      g_win.unpatchable++;
      return 0;
    }

    // the constants this draw reads: its static ones, and with relative reads the bone palette the game uploaded for it
    uint32_t range = shader->info.staticEnd;

    if (shader->info.relative) {
      uint32_t pieces = 0;
      uint32_t end = paletteEnd(shader->info.relMin, shader->info.relMax, pieces);

      if (!end) {
        g_win.paletteUnknown++;
        return 0;
      }

      if (g_paletteLogged < 6) {
        g_paletteLogged++;
        Logger::info(str::format("VR: Object motion: a palette read from c", shader->info.relMin, " (to c", shader->info.relMax, " + a0): the game's upload(s) ",
          "end at c", end - 1, " (", pieces, " piece(s))", end > Offset ? " - PAST c127: left with the camera's motion" : ""));
      }

      range = std::max(range, end);
    }

    if (range > Offset) {
      g_win.paletteBig++;
      g_win.paletteBigEye[eye]++;
      return 0;
    }

    g_win.rangeMax = std::max(g_win.rangeMax, range);

    // this geometry's part (same geometry, same index range) in this eye: this frame's constants kept, the frame before's taken
    auto& slot = g_history[eye][keyOf(geometry, base, start, count)];

    if (!slot)
      slot = std::make_unique<History>();

    History& h = *slot;
    uint32_t frame = g_eyeFrame[eye];
    uint32_t now = frame & 1u, before = now ^ 1u;

    if (h.frame[now] == frame) {
      g_win.dup++;
      return -1;
    }

    if (range && FAILED(device->GetVertexShaderConstantF(0, h.c[now], range))) {
      g_win.constsFailed++;
      return 0;
    }

    h.frame[now] = frame;
    h.vs[now] = vs.ptr();
    h.count[now] = range;

    if (h.frame[before] != frame - 1u || h.vs[before] != vs.ptr() || h.count[before] < range) {
      g_win.firstSeen++;
      g_win.firstSeenEye[eye]++;
      return 0;
    }

    // the frame before's constants at c128+ (the game's own constants up there kept and put back if it ever uploads past c127)
    g_ours = true;
    bool restoreHigh = g_gameHigh > Offset && range;

    if (restoreHigh) {
      g_savedHigh.resize(range * 4);
      restoreHigh = SUCCEEDED(device->GetVertexShaderConstantF(Offset, g_savedHigh.data(), range));
      g_savedHighCount = restoreHigh ? range : 0;
    } else {
      g_savedHighCount = 0;
    }

    if (range && FAILED(device->SetVertexShaderConstantF(Offset, h.c[before], range))) {
      g_ours = false;
      g_win.constsFailed++;
      return 0;
    }

    g_ours = false;
    g_boundVs = vs;
    device->GetPixelShaderConstantF(SizeRegister, g_savedPs, 1);
    const float size[4] = { float(viewport.Width), float(viewport.Height), g_firstPerson && g_fpMark ? 1.0f : 0.0f, 0.0f };
    device->SetPixelShaderConstantF(SizeRegister, size, 1);
    device->SetVertexShader(shader->patched.ptr());
    // 11/12 (fsr31igual-1112): an alpha-tested draw (GREATER / GREATEREQUAL) with his textured variant
    const bool texNow = g_natAlphaTest && g_drawAte && g_ps2t != nullptr && (g_drawFunc == D3DCMP_GREATER || g_drawFunc == D3DCMP_GREATEREQUAL);
    g_drawAte = false;

    if (texNow) {
      device->GetPixelShaderConstantF(AlphaRefRegister, g_savedPs29, 1);
      const float ref[4] = { (float(g_drawRef & 0xFF) + (g_drawFunc == D3DCMP_GREATER ? 0.5f : 0.0f)) / 255.0f, 0.0f, 0.0f, 0.0f };
      device->SetPixelShaderConstantF(AlphaRefRegister, ref, 1);
      device->SetPixelShader(vsMajor >= 3 ? g_ps3t.ptr() : g_ps2t.ptr());
      g_texBound = true;
      g_texDraws++;
    } else {
      device->SetPixelShader(vsMajor >= 3 ? g_ps3.ptr() : g_ps2.ptr());
    }
    g_bound = true;
    g_eyeDraws[eye]++;
    g_win.vec++;
    g_win.vecEye[eye]++;
    (g_firstPerson ? g_win.vecFirst : skinned ? g_win.vecSkinned : g_win.vecRigid)++;

    if (g_savedHighCount)
      g_win.restores++;

    if (g_firstLogged < 3) {
      g_firstLogged++;
      Logger::info(str::format("VR: Object motion: vector draw #", g_firstLogged, " eye ", eye, ", ", skinned ? "skinned" : "rigid (moved)",
        g_firstPerson ? " in the first-person pass" : " in the scene", ", ", count, " triangles, constants c0-c", int32_t(range) - 1,
        " of the frame before at c", Offset, "+, viewport ", viewport.Width, "x", viewport.Height));
    }

    if (IDirect3DQuery9* q = gpuQuery()) {
      q->Issue(D3DISSUE_END);
      g_gpuOpen = int32_t(g_gpuUsed) - 1;
    }

    return 1;
  }


  void vrObjMotionRestore(IDirect3DDevice9* device) {
    if (!g_bound || !device)
      return;

    if (g_gpuOpen >= 0) {
      if (IDirect3DQuery9* q = gpuQuery())
        q->Issue(D3DISSUE_END);
      else
        g_gpuUsed = uint32_t(g_gpuOpen);   // a pair not closed: dropped
      g_gpuOpen = -1;
    }

    device->SetVertexShader(g_boundVs.ptr());
    device->SetPixelShaderConstantF(SizeRegister, g_savedPs, 1);

    if (g_texBound) {   // 11/12 (fsr31igual-1112)
      device->SetPixelShaderConstantF(AlphaRefRegister, g_savedPs29, 1);
      g_texBound = false;
    }

    if (g_savedHighCount) {
      g_ours = true;
      device->SetVertexShaderConstantF(Offset, g_savedHigh.data(), g_savedHighCount);
      g_ours = false;
      g_savedHighCount = 0;
    }

    g_boundVs = nullptr;
    g_bound = false;
  }


  // 11/12 (fsr31igual-1112, d3d9.vrFsr31NativeAlphaTest)
  void vrObjMotionSetNativeAlphaTest(bool on) {
    g_natAlphaTest = on;
  }


  void vrObjMotionSetDrawAlphaTest(bool enabled, DWORD ref, DWORD func) {
    g_drawAte  = enabled;
    g_drawRef  = ref;
    g_drawFunc = func;
  }


  uint64_t vrObjMotionTakeTexturedDraws() {
    uint64_t n = g_texDraws;
    g_texDraws = 0;
    return n;
  }


  void vrObjMotionNotEyeTarget() {
    g_win.notEyeTarget++;
  }


  void vrObjMotionCpu(double us) {
    g_win.cpuUs += us;
    g_win.cpuFrame += us;
  }


  void vrObjMotionNoteCheck(uint32_t eye, uint32_t gridPixels, uint32_t objPixels, uint32_t errObject, uint32_t errCamera, uint32_t errStill) {
    if (eye < 2) {
      g_win.gridEye[eye]   += gridPixels;
      g_win.objPxEye[eye]  += objPixels;
      g_win.errObjEye[eye] += double(errObject) / 10000.0;
      g_win.errCamEye[eye] += double(errCamera) / 10000.0;
    }

    g_win.gridPixels += gridPixels;
    g_win.objPixels  += objPixels;
    g_win.errObject  += double(errObject) / 10000.0;
    g_win.errCamera  += double(errCamera) / 10000.0;
    g_win.errStill   += double(errStill) / 10000.0;
  }

  // 08/12 (eyefault0812)
  void vrObjMotionEyeNow(uint32_t eye, uint32_t& draws, uint32_t& frame) {
    draws = eye < 2 ? g_eyeDraws[eye] : 0;
    frame = eye < 2 ? g_eyeFrame[eye] : 0;
  }

}
