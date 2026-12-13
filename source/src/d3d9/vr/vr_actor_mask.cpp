#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <string>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "vr_actor_mask.h"
#include "vr_game_memory.h"
#include "vr_mask_diag.h"
#include "vr_object_motion.h"
#include "vr_second_eye_replay.h"   // 11/12 (fsr31igual-1112): vrRepShaderName (the game's shader package names)

#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  // d3dcompiler_47's blob (as vr_fsr.cpp's ShaderBlob; its own name here)
  struct VrActorMaskBlob : public IUnknown {
    virtual LPVOID STDMETHODCALLTYPE GetBufferPointer() = 0;
    virtual SIZE_T STDMETHODCALLTYPE GetBufferSize() = 0;
  };

  bool g_vrActorMaskNow = false;
  bool g_vrActorMaskNative = false;   // 11/12 (fsr31igual-1112): MODWVR's draw classes by shader name (vrActorMaskNativeClass)

  namespace {
    // 11/12 (fsr31igual-1112, vrActorMaskConfigureNative): his reactive draws, his animated draws (grass, SpeedTree, skin, hair), his body
    // motion for palettes past c127 (the actor numbers kept under the per-object vectors), the alpha test of textured vector draws
    bool     g_natReactive = false, g_natAnimated = false, g_natBody = false, g_natAlphaTest = false;
    uint64_t g_natReactDraws = 0, g_natAnimDraws = 0, g_natExcluded = 0;
  }

  namespace {

    using CompileFn = HRESULT (WINAPI*)(LPCVOID source, SIZE_T size, LPCSTR name, const void* defines, void* include,
      LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, VrActorMaskBlob** code, VrActorMaskBlob** errors);

    // the mask's colour from c31 (free in the game's pixel shaders: FNV's use the low registers)
    const char PixelSource[] = "float4 c : register(c31); float4 main() : COLOR0 { return c; }";
    constexpr UINT MaskRegister = 31;

    float    g_reactive = 0.0f;
    bool     g_failed   = false;
    uint32_t g_eye      = 0;
    uint32_t g_targetW  = 0, g_targetH = 0;
    uint32_t g_draws    = 0, g_skipped = 0, g_logged = 0;

    // 05/12 round 3 step 2: the actor numbers
    bool     g_vectors = false;
    uint32_t g_noGeometry = 0, g_badGeometry = 0, g_loggedGeom = 0;
    std::unordered_map<void*, uint32_t>  g_ids;          // this eye's scene: geometry -> number (1..254)
    std::vector<VrActorEntry>            g_table;        // this eye's scene, index = number - 1
    std::vector<VrActorEntry>            g_tableTaken;   // what vr_fsr2 got for the eye
    std::unordered_map<void*, VrActorXf> g_xfNow, g_xfBefore;   // this frame's / the frame before's, by geometry
    std::unordered_map<void*, bool>      g_moving;               // 05/12 round 4: this eye's scene: geometry -> moved since the frame before
    // 08/12 (objmv0812): the mask holds each draw's own motion (vr_object_motion.cpp)
    bool     g_objmv = false;
    bool     g_inFirstPerson = false;
    // 08/12 (marks1649-0812): the first-person mark (alpha 2) and its counts
    bool     g_fpMark = false;
    bool     g_fpForcedNow = false;
    std::atomic<uint64_t> g_fpMarked { 0 }, g_fpForced { 0 };
    // 10/12 (npcfg1012, d3d9.vrObjectMotionFsr1): the FSR 1 way (only for the Frame Gen), the frames left with the Frame Gen feeding, this
    // eye's scene drew into the mask, the eye target's MSAA (the mask's drawn surface multisampled alike: a render target, no texture)
    bool     g_fsr1 = false;
    uint32_t g_fsr1Live = 0;
    bool     g_sceneOn = false;
    D3DMULTISAMPLE_TYPE g_targetMs = D3DMULTISAMPLE_NONE;
    bool     g_fsr1Told = false, g_fsr1MsRefusedTold = false;
    uint64_t g_movingCount = 0, g_staticCount = 0;

    bool readXf(void* geometry, VrActorXf& xf) {
      uintptr_t g = uintptr_t(geometry);

      if (!g || !VrGameMemory::readable(g + 0x68, 0x34))
        return false;

      const float* f = reinterpret_cast<const float*>(g + 0x68);   // NiAVObject m_kWorld: rotate (3x3), translate, scale
      std::memcpy(xf.rot, f, sizeof(xf.rot));
      std::memcpy(xf.pos, f + 9, sizeof(xf.pos));
      xf.scale = f[12];

      for (uint32_t i = 0; i < 13; i++)
        if (!(f[i] == f[i]) || f[i] > 1.0e7f || f[i] < -1.0e7f)
          return false;

      return xf.scale > 0.01f && xf.scale < 100.0f;
    }

    // this draw's number (0: none - the mask's camera-only motion, as before)
    uint32_t actorNumber() {
      if (g_objmv && !g_natBody)
        return 0;   // 08/12 (objmv0812): no numbers, each draw writes its own motion (11/12: kept with his body motion, d3d9.vrFsr31NativeBodyMotion)

      if (!g_vectors)
        return 1;

      void* geometry = g_vrPassGeometry;

      if (!geometry) {
        g_noGeometry++;
        return 0;
      }

      auto found = g_ids.find(geometry);

      if (found != g_ids.end())
        return found->second;

      if (g_table.size() >= 254)
        return 0;

      VrActorEntry entry = { };

      if (!readXf(geometry, entry.now)) {
        g_badGeometry++;
        return 0;
      }

      auto before = g_xfBefore.find(geometry);
      entry.hasBefore = before != g_xfBefore.end();

      if (entry.hasBefore)
        entry.before = before->second;

      g_xfNow[geometry] = entry.now;
      g_table.push_back(entry);
      uint32_t number = uint32_t(g_table.size());
      g_ids[geometry] = number;

      if (g_loggedGeom < 6) {
        g_loggedGeom++;
        Logger::info(str::format("VR: Actor vectors: skinned geometry ", uint32_t(uintptr_t(geometry)), " number ", number, " at ",
          entry.now.pos[0], " ", entry.now.pos[1], " ", entry.now.pos[2], ", scale ", entry.now.scale, entry.hasBefore ? ", seen the frame before" : ""));
      }

      return number;
    }

    IDirect3DDevice9*           g_device = nullptr;
    // 06/12 round 8 (the in-game mask was empty): occlusion queries around the mask draws of one frame in 60, read later, never waited for
    constexpr uint32_t          DiagQueries = 512;
    std::vector<Com<IDirect3DQuery9>> g_diagQ;
    uint32_t                    g_diagUsed = 0, g_diagFrame = 0, g_diagPendingFrom = 0, g_diagStateLogged = 0;
    bool                        g_diagSampling = false, g_diagPending = false;
    uint64_t                    g_diagDraws = 0, g_diagSamples = 0, g_diagZeroDraws = 0, g_diagRead = 0, g_diagLost = 0;
    Com<IDirect3DTexture9>      g_mask;
    Com<IDirect3DSurface9>      g_maskSurface;
    Com<IDirect3DPixelShader9>  g_ps2, g_ps3;

    bool compile(const char* target, Com<VrActorMaskBlob>& code) {
      static CompileFn compileFn = [] {
        HMODULE module = LoadLibraryA("d3dcompiler_47.dll");
        return module ? reinterpret_cast<CompileFn>(GetProcAddress(module, "D3DCompile")) : nullptr;
      } ();

      if (!compileFn)
        return false;

      VrActorMaskBlob* blob = nullptr;
      VrActorMaskBlob* errors = nullptr;
      HRESULT hr = compileFn(PixelSource, std::strlen(PixelSource), "vr_actor_mask", nullptr, nullptr, "main", target, 0, 0, &blob, &errors);

      if (errors)
        errors->Release();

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
        g_mask = nullptr;
        g_maskSurface = nullptr;
        g_ps2 = nullptr;
        g_ps3 = nullptr;
        g_device = device;
      }

      if (g_ps2 == nullptr) {
        Com<VrActorMaskBlob> p2, p3;

        if (!compile("ps_2_0", p2) || !compile("ps_3_0", p3)
         || FAILED(device->CreatePixelShader(static_cast<const DWORD*>(p2->GetBufferPointer()), &g_ps2))
         || FAILED(device->CreatePixelShader(static_cast<const DWORD*>(p3->GetBufferPointer()), &g_ps3))) {
          Logger::err("VR: Actor mask: its pixel shader could not be made; the mask is off for the session");
          g_failed = true;
          return false;
        }
      }

      if (!g_targetW || !g_targetH)
        return false;

      D3DSURFACE_DESC desc = { };

      // 08/12 (objmv0812): with object motion the mask holds motion: 16-bit floats
      const D3DFORMAT maskFormat = g_objmv ? D3DFMT_A16B16G16R16F : D3DFMT_A8R8G8B8;

      // (10/12 npcfg1012: with the game's MSAA (the FSR 1 way) the drawn surface is a multisampled render target and g_mask stays empty)
      if (g_maskSurface != nullptr && SUCCEEDED(g_maskSurface->GetDesc(&desc)) && desc.Width == g_targetW && desc.Height == g_targetH
       && desc.Format == maskFormat && desc.MultiSampleType == g_targetMs)
        return true;

      g_mask = nullptr;
      g_maskSurface = nullptr;

      if (g_targetMs != D3DMULTISAMPLE_NONE
        ? FAILED(device->CreateRenderTarget(g_targetW, g_targetH, maskFormat, g_targetMs, 0, FALSE, &g_maskSurface, nullptr)) || g_maskSurface == nullptr
        : FAILED(device->CreateTexture(g_targetW, g_targetH, 1, D3DUSAGE_RENDERTARGET, maskFormat, D3DPOOL_DEFAULT, &g_mask, nullptr))
       || FAILED(g_mask->GetSurfaceLevel(0, &g_maskSurface))) {
        Logger::err(str::format("VR: Actor mask: its ", g_targetW, "x", g_targetH, " target (", uint32_t(g_targetMs),
          " samples) could not be made; the mask is off for the session"));
        g_mask = nullptr;
        g_maskSurface = nullptr;
        g_failed = true;
        return false;
      }

      device->ColorFill(g_maskSurface.ptr(), nullptr, 0);
      Logger::info(str::format("VR: Actor mask: made at ", g_targetW, "x", g_targetH, " (the game's eye target); each skinned draw of the eye's scene ",
        "drawn again into it, depth-tested against itself; reactive ", g_reactive, " for the external upscaler",
        g_objmv ? "; OBJECT MOTION: 16-bit float, each draw's own (previous - current) pixels (objmv0812)" : "",
        g_fsr1 ? str::format("; the FSR 1 way, only for the Frame Gen (npcfg1012), ", uint32_t(g_targetMs), " sample(s) as the game's eye target",
          g_targetMs != D3DMULTISAMPLE_NONE ? " (resolved by the Frame Gen's copy)" : "") : std::string()));
      return true;
    }

  }


  void vrActorMaskConfigure(float reactive) {
    g_reactive = std::clamp(reactive, 0.0f, 1.0f);
    Logger::info(g_reactive > 0.0f
      ? str::format("VR: Actor mask (d3d9.vrUpscalerHostActorMask ", g_reactive, "): the people's and creatures' pixels (skinned draws) marked reactive "
                    "for the external upscaler, so it does not drag their history (no own motion vectors for them yet)")
      : std::string("VR: Actor mask off (d3d9.vrUpscalerHostActorMask 0)"));
  }


  float vrActorMaskReactive() {
    return g_failed ? 0.0f : g_reactive;
  }


  void vrActorMaskSetTargetSize(uint32_t width, uint32_t height) {
    g_targetW = width;
    g_targetH = height;
  }


  void vrActorMaskSceneBegin(uint32_t eye) {
    g_eye = eye;
    // 10/12 (npcfg1012): the FSR 1 way draws only while the Frame Gen feeds it (its captures)
    g_sceneOn = (g_reactive > 0.0f || g_vectors || g_objmv) && !g_failed && g_targetW != 0 && (!g_fsr1 || g_fsr1Live > 0);
    g_vrActorMaskNow = g_sceneOn;
    g_inFirstPerson = false;
    vrObjMotionFirstPerson(false);

    if (g_objmv)
      vrObjMotionEyeBegin(eye);   // 08/12 (objmv0812): a new frame for this eye

    g_ids.clear();
    g_table.clear();
    g_moving.clear();

    // this eye's mask starts empty (the last eye's was taken by vr_fsr2 at its capture)
    if (g_vrActorMaskNow && g_device && g_maskSurface != nullptr)
      g_device->ColorFill(g_maskSurface.ptr(), nullptr, 0);
  }


  void vrActorMaskSceneEnd() {
    g_vrActorMaskNow = false;
  }


  // 08/12 (objmv0812): the first-person pass (arms, gun, Pip-Boy) into the same mask, after the scene's (not cleared)
  void vrActorMaskFirstPersonBegin(uint32_t eye) {
    if (!g_objmv || g_failed || !g_targetW || g_maskSurface == nullptr || eye > 1 || eye != g_eye || (g_fsr1 && !g_sceneOn))   // (npcfg1012)
      return;

    g_vrActorMaskNow = true;
    g_inFirstPerson = true;
    vrObjMotionFirstPerson(true);
  }


  void vrActorMaskSetFirstPersonMark(bool on) {
    g_fpMark = on;
    vrObjMotionSetFirstPersonMark(on);
  }


  bool vrActorMaskFirstPersonAll() {
    g_fpForcedNow = g_fpMark && g_inFirstPerson && g_objmv && g_vrActorMaskNow;
    return g_fpForcedNow;
  }


  void vrActorMaskTakeFirstPersonMarks(uint64_t& marked, uint64_t& forced) {
    marked = g_fpMarked.exchange(0);
    forced = g_fpForced.exchange(0);
  }


  void vrActorMaskFirstPersonEnd() {
    if (!g_inFirstPerson)
      return;

    g_vrActorMaskNow = false;
    g_inFirstPerson = false;
    vrObjMotionFirstPerson(false);
  }


  void vrActorMaskDraw(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, INT base, UINT minIndex, UINT vertices, UINT start, UINT count,
      uint32_t vsMajor, bool skinned) {
    // 08/12 (marks1649-0812): this draw came only for the first-person mark (read at once: an early return below must not leave it set)
    const bool forcedFlag = g_fpForcedNow;
    g_fpForcedNow = false;

    if (!device || !ready(device))
      return;

    // 08/12 (objmv0812): our CPU time for this draw, all of it
    const auto cpuStart = std::chrono::steady_clock::now();
    struct CpuNote {
      std::chrono::steady_clock::time_point at;
      ~CpuNote() {
        if (g_objmv)
          vrObjMotionCpu(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - at).count());
      }
    } cpuNote = { cpuStart };

    uint32_t number = actorNumber();

    // only into the eye's own scene target (its size; not multisampled)
    Com<IDirect3DSurface9> rt0;

    if (FAILED(device->GetRenderTarget(0, &rt0)) || rt0 == nullptr) {
      g_skipped++;
      return;
    }

    D3DSURFACE_DESC rtDesc = { };
    rt0->GetDesc(&rtDesc);

    if (rtDesc.Width != g_targetW || rtDesc.Height != g_targetH || rtDesc.MultiSampleType != g_targetMs) {   // (npcfg1012: the FSR 1 way's MSAA)
      if (g_logged < 4) {
        g_logged++;
        Logger::info(str::format("VR: Actor mask: a skinned draw into a ", rtDesc.Width, "x", rtDesc.Height, " target (", uint32_t(rtDesc.MultiSampleType),
          " samples) left out (the eye's is ", g_targetW, "x", g_targetH, ")"));
      }

      if (g_objmv)
        vrObjMotionNotEyeTarget();

      g_skipped++;
      return;
    }

    // 08/12 (objmv0812): and only against the eye's own depth (the mask's draw is depth-tested against what the game just wrote)
    if (g_objmv) {
      Com<IDirect3DSurface9> ds;
      D3DSURFACE_DESC dsDesc = { };

      if (FAILED(device->GetDepthStencilSurface(&ds)) || ds == nullptr || FAILED(ds->GetDesc(&dsDesc))
       || dsDesc.Width != g_targetW || dsDesc.Height != g_targetH || dsDesc.MultiSampleType != g_targetMs) {
        vrObjMotionNotEyeTarget();
        g_skipped++;
        return;
      }
    }

    // what we change, kept
    Com<IDirect3DSurface9> rts[3];
    for (uint32_t i = 0; i < 3; i++)
      device->GetRenderTarget(i + 1, &rts[i]);

    D3DVIEWPORT9 viewport = { };
    RECT scissor = { };
    device->GetViewport(&viewport);
    device->GetScissorRect(&scissor);
    Com<IDirect3DPixelShader9> ps;
    device->GetPixelShader(&ps);
    float constant[4] = { };
    device->GetPixelShaderConstantF(MaskRegister, constant, 1);

    static const D3DRENDERSTATETYPE states[] = { D3DRS_ZFUNC, D3DRS_ZWRITEENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_ALPHATESTENABLE,
      D3DRS_COLORWRITEENABLE, D3DRS_SRGBWRITEENABLE, D3DRS_FOGENABLE, D3DRS_STENCILENABLE, D3DRS_SEPARATEALPHABLENDENABLE };
    constexpr uint32_t StateCount = sizeof(states) / sizeof(states[0]);
    DWORD saved[StateCount] = { };

    for (uint32_t i = 0; i < StateCount; i++)
      device->GetRenderState(states[i], &saved[i]);

    // 11/12 (fsr31igual-1112): the game's alpha test for the vector draw's textured variant (read before it is turned off below)
    if (g_natAlphaTest) {
      DWORD ate = 0, aref = 0, afunc = 0;
      device->GetRenderState(D3DRS_ALPHATESTENABLE, &ate);
      device->GetRenderState(D3DRS_ALPHAREF, &aref);
      device->GetRenderState(D3DRS_ALPHAFUNC, &afunc);
      vrObjMotionSetDrawAlphaTest(ate != 0, aref, afunc);
    }

    // the mask's draw
    device->SetRenderTarget(0, g_maskSurface.ptr());
    for (uint32_t i = 0; i < 3; i++)
      if (rts[i] != nullptr)
        device->SetRenderTarget(i + 1, nullptr);
    device->SetViewport(&viewport);
    device->SetScissorRect(&scissor);
    device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    device->SetPixelShader(vsMajor >= 3 ? g_ps3.ptr() : g_ps2.ptr());
    // 05/12 round 3 step 2: red = the actor's number / 255 (0 = no own motion), alpha 1 = an actor's pixel
    // 08/12 (marks1649-0812, d3d9.vrFrameGenNearDraw): a first-person pixel 2 (the frame gen's near draw); a draw here only for the mark
    // (neither skinned nor moved: vrActorMaskFirstPersonAll) writes alpha alone
    const bool fpMark = g_fpMark && g_inFirstPerson;
    const bool fpForced = fpMark && forcedFlag && !skinned;
    const float one[4] = { fpForced ? 0.0f : float(number) / 255.0f, 0.0f, 0.0f, fpMark ? 2.0f : 1.0f };
    device->SetPixelShaderConstantF(MaskRegister, one, 1);

    if (fpMark) {
      g_fpMarked++;
      if (fpForced) {
        g_fpForced++;
        device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_ALPHA);
      }
    }
    // 08/12 (objmv0812): the vector draw (our shaders, the frame before's constants), the plain mark (0, 0, 0, 1), or none (drawn already)
    int objmv = g_objmv && !fpForced ? vrObjMotionSetup(device, g_eye, g_vrPassGeometry, skinned, base, start, count, vsMajor, viewport) : 0;
    // 06/12 round 8: what the mask draws inherit, logged at the first few
    if (g_diagStateLogged < 3) {
      g_diagStateLogged++;
      Com<IDirect3DSurface9> ds;
      D3DSURFACE_DESC dsDesc = { };
      if (SUCCEEDED(device->GetDepthStencilSurface(&ds)) && ds != nullptr)
        ds->GetDesc(&dsDesc);
      DWORD zen = 0, zfn = 0, zwr = 0, cull = 0, sten = 0, clip = 0;
      device->GetRenderState(D3DRS_ZENABLE, &zen);
      device->GetRenderState(D3DRS_CULLMODE, &cull);
      device->GetRenderState(D3DRS_CLIPPLANEENABLE, &clip);
      zfn = saved[0]; zwr = saved[1]; sten = saved[7];
      Logger::info(str::format("VR: Actor mask diag: draw #", g_diagStateLogged, ": the game's target ", rtDesc.Width, "x", rtDesc.Height, " format ",
        uint32_t(rtDesc.Format), " samples ", uint32_t(rtDesc.MultiSampleType), "; its depth ", ds != nullptr ? str::format(dsDesc.Width, "x", dsDesc.Height,
        " format ", uint32_t(dsDesc.Format), " samples ", uint32_t(dsDesc.MultiSampleType)) : std::string("NONE"), "; the game's Z enable ", zen, ", func ", zfn,
        " (ours 4 = LESSEQUAL), write ", zwr, "; cull ", cull, ", stencil ", sten, ", clip planes 0x", clip, "; vertex shader v", vsMajor,
        "; viewport ", viewport.X, ",", viewport.Y, " ", viewport.Width, "x", viewport.Height, " z ", viewport.MinZ, "-", viewport.MaxZ, "; actor number ", number));
    }

    IDirect3DQuery9* diagQ = nullptr;

    if (g_diagSampling && g_diagUsed < DiagQueries) {
      if (g_diagQ.size() <= g_diagUsed) {
        Com<IDirect3DQuery9> made;
        if (SUCCEEDED(device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &made)) && made != nullptr)
          g_diagQ.push_back(made);
      }
      if (g_diagQ.size() > g_diagUsed)
        diagQ = g_diagQ[g_diagUsed++].ptr();
    }

    if (objmv >= 0) {
      if (diagQ)
        diagQ->Issue(D3DISSUE_BEGIN);
      device->DrawIndexedPrimitive(type, base, minIndex, vertices, start, count);
      if (diagQ)
        diagQ->Issue(D3DISSUE_END);
    } else if (diagQ) {
      g_diagUsed--;   // 08/12: not drawn: its query not used
    }

    if (objmv == 1)
      vrObjMotionRestore(device);

    // back as it was
    device->SetRenderTarget(0, rt0.ptr());
    for (uint32_t i = 0; i < 3; i++)
      if (rts[i] != nullptr)
        device->SetRenderTarget(i + 1, rts[i].ptr());
    device->SetViewport(&viewport);
    device->SetScissorRect(&scissor);
    for (uint32_t i = 0; i < StateCount; i++)
      device->SetRenderState(states[i], saved[i]);
    device->SetPixelShader(ps.ptr());
    device->SetPixelShaderConstantF(MaskRegister, constant, 1);

    if (objmv >= 0)
      g_draws++;
  }


  // 11/12 (fsr31igual-1112): MODWVR's classes of a draw by its shaders' names in the game's packages (MODWVR 0x10628ea0 with 0x1062a370
  // masked: PARTICLE PRECIP BEAM BOLT WATER; 0x1062a3f0 animated: SKIN HAIR GRASS STB STLEAF STFROND DISTTREE; 0x10628560 left out:
  // IS* SKY* DEBUG DISTLOD). 0 none, 1 animated, 2 masked, 3 left out
  namespace {
    struct NatClass { Com<IUnknown> hold; uint8_t cls = 0; };
    std::unordered_map<void*, NatClass> g_natVs, g_natPs;
    uint32_t g_natLogged = 0;

    uint8_t classOfName(const std::string& full) {
      std::string n = full.substr(full.find('/') == std::string::npos ? 0 : full.find('/') + 1);
      for (char& ch : n)
        ch = char(std::toupper(static_cast<unsigned char>(ch)));
      auto has = [&] (const char* k) { return n.find(k) != std::string::npos; };

      if (n.rfind("IS", 0) == 0 || n.rfind("SKY", 0) == 0 || has("DEBUG") || has("DISTLOD"))
        return 3;
      if (has("PARTICLE") || has("PRECIP") || has("BEAM") || has("BOLT") || has("WATER"))
        return 2;
      if (has("SKIN") || has("HAIR") || has("GRASS") || has("STB") || has("STLEAF") || has("STFROND") || has("DISTTREE"))
        return 1;
      return 0;
    }

    template <typename T>
    uint8_t classOf(std::unordered_map<void*, NatClass>& cache, T* shader) {
      if (!shader)
        return 0;

      auto found = cache.find(shader);

      if (found != cache.end())
        return found->second.cls;

      if (cache.size() > 4096)
        cache.clear();

      NatClass entry;
      entry.hold = static_cast<IUnknown*>(shader);   // held: its address is not reused while it is in the cache
      UINT size = 0;

      if (SUCCEEDED(shader->GetFunction(nullptr, &size)) && size) {
        std::vector<uint8_t> code(size);

        if (SUCCEEDED(shader->GetFunction(code.data(), &size))) {
          std::string name = vrRepShaderName(code.data(), size);
          entry.cls = classOfName(name);

          if (entry.cls && g_natLogged < 24) {
            g_natLogged++;
            Logger::info(str::format("VR: FSR 3.1 native: shader '", name, "' is MODWVR's ", entry.cls == 1 ? "ANIMATED (its own vectors)"
              : entry.cls == 2 ? "MASKED (reactive)" : "LEFT OUT (no vectors)", " class"));
          }
        }
      }

      uint8_t cls = entry.cls;
      cache.emplace(shader, std::move(entry));
      return cls;
    }
  }


  void vrActorMaskConfigureNative(bool reactive, bool animated, bool body, bool alphaTest) {
    g_natReactive  = reactive;
    g_natAnimated  = animated;
    g_natBody      = body;
    g_natAlphaTest = alphaTest;
    g_vrActorMaskNative = reactive || animated;
    vrObjMotionSetNativeAlphaTest(alphaTest);
    Logger::info(str::format("VR: Actor mask as MODWVR (fsr31igual-1112): his masked draws (PARTICLE PRECIP BEAM BOLT WATER) into the mask's alpha as "
      "reactive ", reactive ? "ON" : "off", " (d3d9.vrFsr31NativeReactive); his animated draws (SKIN HAIR GRASS STB STLEAF STFROND DISTTREE) with "
      "their own vectors ", animated ? "ON" : "off", " (d3d9.vrFsr31NativeAnimated); body motion for palettes past c127 ", body ? "ON" : "off",
      "; the vector draws' alpha test from the texture (his textured variant) ", alphaTest ? "ON" : "off", " (d3d9.vrFsr31NativeAlphaTest)"));
  }


  int vrActorMaskNativeClass(IDirect3DDevice9* device) {
    if (!g_vrActorMaskNative || !device)
      return 0;

    Com<IDirect3DVertexShader9> vs;
    Com<IDirect3DPixelShader9>  ps;
    device->GetVertexShader(&vs);
    device->GetPixelShader(&ps);
    const uint8_t v = classOf(g_natVs, vs.ptr()), p = classOf(g_natPs, ps.ptr());

    if (v == 3 || p == 3) {
      g_natExcluded++;
      return 3;
    }

    if ((v == 2 || p == 2))
      return g_natReactive ? 2 : 0;

    if (v == 1 && g_natAnimated)
      return 1;

    return 0;
  }


  // 11/12 (fsr31igual-1112): his masked draw: the same geometry drawn again into the mask, alpha only (his COLORWRITEENABLE 8), depth-tested
  // against the eye's depth (LESSEQUAL, no write), no alpha test: alpha -1 = reactive 1 (vr_fsr2_motion.comp: min(-alpha, 0.9))
  void vrActorMaskReactiveDraw(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, INT base, UINT minIndex, UINT vertices, UINT start, UINT count,
      uint32_t vsMajor) {
    if (!device || !g_natReactive || !ready(device) || g_maskSurface == nullptr)
      return;

    Com<IDirect3DSurface9> rt0, ds;

    if (FAILED(device->GetRenderTarget(0, &rt0)) || rt0 == nullptr)
      return;

    D3DSURFACE_DESC rtDesc = { }, dsDesc = { };
    rt0->GetDesc(&rtDesc);

    if (rtDesc.Width != g_targetW || rtDesc.Height != g_targetH || rtDesc.MultiSampleType != g_targetMs
     || FAILED(device->GetDepthStencilSurface(&ds)) || ds == nullptr || FAILED(ds->GetDesc(&dsDesc))
     || dsDesc.Width != g_targetW || dsDesc.Height != g_targetH || dsDesc.MultiSampleType != g_targetMs)
      return;

    Com<IDirect3DSurface9> rts[3];
    for (uint32_t i = 0; i < 3; i++)
      device->GetRenderTarget(i + 1, &rts[i]);

    D3DVIEWPORT9 viewport = { };
    RECT scissor = { };
    device->GetViewport(&viewport);
    device->GetScissorRect(&scissor);
    Com<IDirect3DPixelShader9> ps;
    device->GetPixelShader(&ps);
    float constant[4] = { };
    device->GetPixelShaderConstantF(MaskRegister, constant, 1);

    static const D3DRENDERSTATETYPE states[] = { D3DRS_ZFUNC, D3DRS_ZWRITEENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_ALPHATESTENABLE,
      D3DRS_COLORWRITEENABLE, D3DRS_SRGBWRITEENABLE, D3DRS_FOGENABLE, D3DRS_STENCILENABLE, D3DRS_SEPARATEALPHABLENDENABLE };
    constexpr uint32_t StateCount = sizeof(states) / sizeof(states[0]);
    DWORD saved[StateCount] = { };

    for (uint32_t i = 0; i < StateCount; i++)
      device->GetRenderState(states[i], &saved[i]);

    device->SetRenderTarget(0, g_maskSurface.ptr());
    for (uint32_t i = 0; i < 3; i++)
      if (rts[i] != nullptr)
        device->SetRenderTarget(i + 1, nullptr);
    device->SetViewport(&viewport);
    device->SetScissorRect(&scissor);
    device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_ALPHA);
    device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    device->SetPixelShader(vsMajor >= 3 ? g_ps3.ptr() : g_ps2.ptr());
    const float mark[4] = { 0.0f, 0.0f, 0.0f, -1.0f };
    device->SetPixelShaderConstantF(MaskRegister, mark, 1);
    device->DrawIndexedPrimitive(type, base, minIndex, vertices, start, count);

    device->SetRenderTarget(0, rt0.ptr());
    for (uint32_t i = 0; i < 3; i++)
      if (rts[i] != nullptr)
        device->SetRenderTarget(i + 1, rts[i].ptr());
    device->SetViewport(&viewport);
    device->SetScissorRect(&scissor);
    for (uint32_t i = 0; i < StateCount; i++)
      device->SetRenderState(states[i], saved[i]);
    device->SetPixelShader(ps.ptr());
    device->SetPixelShaderConstantF(MaskRegister, constant, 1);
    g_natReactDraws++;
  }


  void vrActorMaskNoteAnimatedDraw() {
    g_natAnimDraws++;
  }


  std::string vrActorMaskNativeStatsText() {
    std::string s = str::format(" reactive_draws=", g_natReactDraws, " animated_draws=", g_natAnimDraws, " left_out_draws=", g_natExcluded,
      " textured_vector_draws=", vrObjMotionTakeTexturedDraws());
    g_natReactDraws = g_natAnimDraws = g_natExcluded = 0;
    return s;
  }


  IDirect3DTexture9* vrActorMaskTake(uint32_t& draws) {
    draws = g_draws;
    g_draws = 0;
    g_tableTaken = g_table;
    return (g_reactive > 0.0f || g_vectors || g_objmv) && !g_failed ? g_mask.ptr() : nullptr;
  }


  IDirect3DTexture9* vrActorMaskPeek(uint32_t eye) {
    return g_objmv && !g_failed && eye == g_eye ? g_mask.ptr() : nullptr;
  }


  // 10/12 (npcfg1012, d3d9.vrObjectMotionFsr1)
  IDirect3DSurface9* vrActorMaskPeekSurface(uint32_t eye) {
    return g_objmv && !g_failed && eye == g_eye && (!g_fsr1 || g_sceneOn) ? g_maskSurface.ptr() : nullptr;
  }


  void vrActorMaskConfigureFsr1(bool on) {
    g_fsr1 = on;
  }


  bool vrActorMaskFsr1On() {
    return g_fsr1 && g_objmv && !g_failed;
  }


  void vrActorMaskFsr1Feed(uint32_t width, uint32_t height, D3DMULTISAMPLE_TYPE samples, bool usable) {
    if (!vrActorMaskFsr1On() || !width || !height)
      return;

    if (!usable) {
      if (!g_fsr1MsRefusedTold) {
        g_fsr1MsRefusedTold = true;
        Logger::warn(str::format("VR: Object motion for the Frame Gen (npcfg1012): the game's eye target has ", uint32_t(samples),
          " samples and the Frame Gen's reduce pass for it could not be made: no own motion (nothing drawn)"));
      }
      return;
    }

    g_targetW = width;
    g_targetH = height;
    g_targetMs = samples;
    g_fsr1Live = 2;

    if (!g_fsr1Told) {
      g_fsr1Told = true;
      Logger::info(str::format("VR: Object motion for the Frame Gen (npcfg1012): the Frame Gen captures eyes: the mask drawn at ", width, "x", height,
        ", ", uint32_t(samples), " sample(s) (the game's eye target), from the next frame; 'vel_eyes' / 'vel_eyes_msaa' in 'VR: Stats fgmarks'"));
    }
  }


  void vrActorMaskConfigureVectors(bool on) {
    g_vectors = on && vrMaskDiagInstallPassHook();
    Logger::info(g_vectors
      ? std::string("VR: Actor vectors ON (d3d9.vrUpscalerHostActorVectors): the people's and creatures' pixels move with their own geometry's "
                    "world transform (rigid, frame to frame) instead of with the world")
      : std::string(on ? "VR: Actor vectors: the pass hook could not be taken: off" : "VR: Actor vectors off (d3d9.vrUpscalerHostActorVectors)"));
  }


  bool vrActorMaskVectors() {
    return g_vectors && !g_failed && !g_objmv;   // 08/12 (objmv0812): the rigid table is not used with object motion
  }


  // 08/12 (objmv0812): object motion needs the pass hook (the geometry of each draw) and the mask's draws
  void vrActorMaskConfigureObjectMotion(bool on, uint32_t maxDraws) {
    bool hooked = on && vrMaskDiagInstallPassHook();
    g_objmv = hooked;
    vrObjMotionConfigure(hooked, maxDraws);

    if (on && !hooked)
      Logger::warn("VR: Object motion: the pass hook (RenderPassImmediately) could not be taken: OFF");
  }


  bool vrActorMaskObjectMotion() {
    return g_objmv && !g_failed && vrObjMotionOn();
  }


  const VrActorEntry* vrActorMaskTable(uint32_t& count) {
    count = uint32_t(g_tableTaken.size());
    return count ? g_tableTaken.data() : nullptr;
  }


  // 05/12 round 4: every pass geometry of the eye's scene: moved since the frame before? (its transform kept for the next frame)
  bool vrActorMaskMovingStatic() {
    void* geometry = g_vrPassGeometry;

    if (!(g_vectors || g_objmv) || !geometry)
      return false;

    if (g_moving.size() > 8192)
      g_moving.clear();

    auto found = g_moving.find(geometry);

    if (found != g_moving.end())
      return found->second;

    VrActorXf xf = { };
    bool moved = false;

    if (readXf(geometry, xf)) {
      g_xfNow[geometry] = xf;
      auto before = g_xfBefore.find(geometry);

      if (before != g_xfBefore.end()) {
        const VrActorXf& b = before->second;
        float dp = std::fabs(xf.pos[0] - b.pos[0]) + std::fabs(xf.pos[1] - b.pos[1]) + std::fabs(xf.pos[2] - b.pos[2]);
        float dr = 0.0f;

        for (uint32_t i = 0; i < 9; i++)
          dr += std::fabs(xf.rot[i] - b.rot[i]);

        moved = dp > 0.05f || dr > 1.0e-4f || std::fabs(xf.scale - b.scale) > 1.0e-4f;
      }
    }

    g_moving[geometry] = moved;
    (moved ? g_movingCount : g_staticCount)++;
    return moved;
  }


  void vrActorMaskEndFrame() {
    static uint32_t frames = 0;

    if (g_fsr1Live)
      g_fsr1Live--;   // 10/12 (npcfg1012): the Frame Gen's captures keep it up

    // 06/12 round 8: the sampled frame's queries read once all are answered (never waited for; given up after 30 frames)
    if (g_diagPending) {
      bool all = true;
      uint64_t samples = 0, zero = 0;
      for (uint32_t i = 0; i < g_diagUsed; i++) {
        DWORD n = 0;
        HRESULT hr = g_diagQ[i]->GetData(&n, sizeof(n), 0);
        if (hr != S_OK) { all = false; break; }
        samples += n;
        zero += n == 0;
      }
      if (all) {
        g_diagDraws += g_diagUsed; g_diagSamples += samples; g_diagZeroDraws += zero; g_diagRead++;
        g_diagPending = false;
        g_diagUsed = 0;
      } else if (g_diagFrame - g_diagPendingFrom > 30) {
        g_diagLost++;
        g_diagPending = false;
        g_diagUsed = 0;
      }
    }

    g_diagFrame++;

    if (g_diagSampling) {
      g_diagSampling = false;
      g_diagPending = g_diagUsed > 0;
      g_diagPendingFrom = g_diagFrame;
    } else if (!g_diagPending && (g_reactive > 0.0f || g_vectors) && g_diagFrame % 60 == 0) {
      g_diagSampling = true;   // the next frame's mask draws are counted
      g_diagUsed = 0;
    }

    if ((g_reactive > 0.0f || g_vectors) && frames % 300 == 299) {
      Logger::info(str::format("VR: Actor mask diag over 300 frames: ", g_diagRead, " frames sampled, ", g_diagDraws, " mask draws, the samples they WROTE ",
        g_diagSamples, " (", g_diagDraws ? double(g_diagSamples) / double(g_diagDraws) : 0.0, " a draw), draws that wrote nothing ", g_diagZeroDraws,
        ", sampled frames lost ", g_diagLost, " | draws left out (other target) ", g_skipped));
      g_diagDraws = g_diagSamples = g_diagZeroDraws = g_diagRead = g_diagLost = 0;
    }

    if (g_vectors && ++frames % 900 == 0) {
      Logger::info(str::format("VR: Actor vectors over 900 frames: skinned draws without a pass geometry ", g_noGeometry, ", geometries not readable ",
        g_badGeometry, ", geometries this frame ", g_xfNow.size(), "; other geometries that MOVED (own vectors too) ", g_movingCount, " of ",
        g_movingCount + g_staticCount, " looked at"));
      g_noGeometry = g_badGeometry = 0;
      g_movingCount = g_staticCount = 0;
    }

    g_xfBefore.swap(g_xfNow);
    g_xfNow.clear();
  }

}
