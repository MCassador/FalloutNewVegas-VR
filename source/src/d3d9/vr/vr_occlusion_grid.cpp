#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "../d3d9_device.h"

#include "vr_occlusion_grid.h"
#include "vr_gpu_pass.h"   // 10/12 (cpu1012c, measure only)

// 10/12 (cpu1012): MODWVR's culling grid (his helper's "the culling's depth grid: %ux%u tiles per eye, from each frame's own depth",
// 128 x 96 tiles of min/max depth, the near draw and moving things never walls; "culling grids: %llu made, %llu published, %llu
// skipped (read-backs full)"), done in our renderer with D3D9 passes: his runs in the x64 helper that already holds the depth for
// DLSS/FSR 4, ours has no such helper. Behaviour re-implemented from the decomp (modwvr-decomp: modwvr_dlss_host 0x140004460 and its
// HLSL), no code of his.

namespace dxvk {

  // d3dcompiler_47's blob, as in vr_hdr_scrub.cpp / vr_fsr.cpp: declared OUTSIDE the anonymous namespace. 10/12 (cpu1012b, the hang
  // of 860301c08a58): inside it GCC knew every class of the type (none implements it in this file) and turned the calls of
  // GetBufferPointer into a call of __cxa_pure_virtual, linked as address 0: the game jumped to 0x0F2F0000 in prepare()
  struct VrGridShaderBlob : public IUnknown {
    virtual LPVOID STDMETHODCALLTYPE GetBufferPointer() = 0;
    virtual SIZE_T STDMETHODCALLTYPE GetBufferSize() = 0;
  };

  struct VrGridMacro {
    LPCSTR name;
    LPCSTR definition;
  };

  namespace {

    using GridShaderBlob = VrGridShaderBlob;
    using GridMacro = VrGridMacro;

    bool  g_wanted = false;
    float g_near   = 150.0f;

    using GridClock = std::chrono::steady_clock;

    double microsecondsSince(GridClock::time_point start) {
      return std::chrono::duration<double, std::micro>(GridClock::now() - start).count();
    }

    /// The reduced picture: 8 x 8 of its pixels make one tile
    constexpr uint32_t ReducedW = VrOcclusionGrid::Cols * 8;
    constexpr uint32_t ReducedH = VrOcclusionGrid::Rows * 8;
    /// A grid older than this (frames of the culling) is not used: the queries take over
    constexpr uint32_t MaxAge   = 6;
    /// A box over more tiles is drawn without a look (the test's cost; such a box is near and big, rarely covered)
    constexpr uint32_t MaxTiles = 3072;
    /// Pixels every box reaches past its corners on screen
    constexpr float    ScreenPad = 2.0f;
    /// A tile hides a box only when its farthest point is nearer than the box's nearest by this (units, and share of the distance)
    constexpr float    MarginUnits = 8.0f;
    constexpr float    MarginShare = 0.02f;
    /// Most a box may grow on screen for the eye's move, share of the view's larger side (more: not hidden)
    constexpr float    MaxGrowShare = 0.25f;
    /// Nearest a corner may be to the eye along the view (units)
    constexpr float    MinW = 1.0f;
    /// 10/12 (cpu1012b): a read-back not done after this many frames is let go; this many grids made and none ever published:
    /// the grid is off for the session (the queries go on)
    constexpr uint32_t StaleFrames   = 90;
    constexpr uint64_t NeverReadyMax = 300;

    using CompileFn = HRESULT (WINAPI*)(LPCVOID source, SIZE_T size, LPCSTR name, const GridMacro* defines, void* include,
      LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, GridShaderBlob** code, GridShaderBlob** errors);

    const char VertexSource[] = R"(
      float4 shift : register(c0);
      float4 main(float2 p : POSITION) : POSITION {
        return float4(p.x + shift.x, p.y + shift.y, 0.0, 1.0);
      }
    )";

    // One reduced pixel: the farthest of S x S depth pixels spread over its footprint (spacing at most one pixel: none missed).
    // A pixel nearer than the nearest wall counts as "far" (never a wall): the hands, the weapon, the body, a cabin.
    const char ReduceSource[] = R"(
      sampler2D depthTex : register(s0);
      float4 org : register(c0);
      float4 cfg : register(c1);
      float4 inv : register(c2);
      float4 main(float2 vpos : VPOS) : COLOR {
        float2 base = org.xy + floor(vpos + 0.25) * cfg.xy;
        float2 stepSize = cfg.xy / S;
        float far = cfg.w > 0.5 ? 0.0 : 1.0;
        [unroll] for (int j = 0; j < S; j++) {
          [unroll] for (int i = 0; i < S; i++) {
            float d = tex2Dlod(depthTex, float4((base + (float2(i, j) + 0.5) * stepSize) * inv.xy, 0.0, 0.0)).r;
            if (cfg.w > 0.5)
              far = max(far, d < cfg.z ? 1.0 : d);
            else
              far = min(far, d > cfg.z ? 0.0 : d);
          }
        }
        return float4(far, 0.0, 0.0, 1.0);
      }
    )";

    // One tile: the farthest of 8 x 8 reduced pixels
    const char TileSource[] = R"(
      sampler2D reduced : register(s0);
      float4 cfg : register(c0);
      float4 main(float2 vpos : VPOS) : COLOR {
        float2 base = floor(vpos + 0.25) * 8.0;
        float far = cfg.w > 0.5 ? 0.0 : 1.0;
        [unroll] for (int j = 0; j < 8; j++) {
          [unroll] for (int i = 0; i < 8; i++) {
            float d = tex2Dlod(reduced, float4((base + float2(i, j) + 0.5) * cfg.xy, 0.0, 0.0)).r;
            far = cfg.w > 0.5 ? max(far, d) : min(far, d);
          }
        }
        return float4(far, 0.0, 0.0, 1.0);
      }
    )";

    bool compile(const char* source, const char* target, const GridMacro* defines, Com<GridShaderBlob>& code) {
      static CompileFn compileFn = [] {
        HMODULE module = LoadLibraryA("d3dcompiler_47.dll");
        return module ? reinterpret_cast<CompileFn>(GetProcAddress(module, "D3DCompile")) : nullptr;
      }();

      if (!compileFn) {
        Logger::warn("VR: Occlusion grid: d3dcompiler_47.dll not found");
        return false;
      }

      GridShaderBlob* blob = nullptr;
      GridShaderBlob* errors = nullptr;
      HRESULT hr = compileFn(source, std::strlen(source), "vr_occlusion_grid", defines, nullptr, "main", target, 1u << 15, 0, &blob, &errors);

      if (FAILED(hr) || !blob) {
        Logger::warn(str::format("VR: Occlusion grid: a shader did not compile: ", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?"));

        if (errors)
          errors->Release();

        return false;
      }

      if (errors)
        errors->Release();

      code = blob;
      blob->Release();
      return true;
    }

    // Row vector times a D3D matrix
    void transform(const float* v, const float* m, float* out) {
      for (uint32_t c = 0; c < 4; c++)
        out[c] = v[0] * m[c] + v[1] * m[4 + c] + v[2] * m[8 + c] + v[3] * m[12 + c];
    }

    /// The view depth (clip w, units) a stored depth stands for; +inf for the cleared far value or anything not a distance
    float distanceOf(float stored, const VrOcclusionView& view, bool grows) {
      constexpr float Inf = std::numeric_limits<float>::infinity();
      float range = view.maxZ - view.minZ;

      if (!(std::fabs(range) > 1e-6f))
        return Inf;

      float z = (stored - view.minZ) / range;

      if (!(z == z) || (grows ? z >= 0.999999f : z <= 0.000001f))
        return Inf;

      const float* p = view.proj;
      float den = z * p[11] - p[10];

      if (!(std::fabs(den) > 1e-12f))
        return Inf;

      float zv = (p[14] - z * p[15]) / den;
      float w  = zv * p[11] + p[15];
      return (w > 0.0f && w < 1e30f) ? w : Inf;
    }

    /// The stored depth of a point at view depth \p w (clip w) on the view's axis
    float storedAt(float w, const VrOcclusionView& view) {
      const float* p = view.proj;

      if (!(std::fabs(p[11]) > 1e-12f))
        return view.maxZ;

      float zv = (w - p[15]) / p[11];
      float z  = (zv * p[10] + p[14]) / w;
      return view.minZ + z * (view.maxZ - view.minZ);
    }

  }


  void vrOcclusionGridConfigure(bool on, float nearUnits) {
    g_wanted = on;
    g_near   = std::clamp(nearUnits, 30.0f, 2000.0f);
    Logger::info(str::format("VR: Occlusion grid ", on ? "ON" : "off", " (d3d9.vrOcclusionGrid; MODWVR's culling grid: the left eye's depth after its opaque "
      "world reduced on the GPU to ", VrOcclusionGrid::Cols, "x", VrOcclusionGrid::Rows, " tiles of the farthest depth, read back without waiting; an object, "
      "tree, land piece, actor or door is left out only when every tile its box covers is wholly nearer, in two grids in a row; pixels nearer than ", g_near,
      " units (d3d9.vrOcclusionGridNear) are never walls; the occlusion queries only while no grid is ready; 'VR: Stats occgrid' every 5 s)"));
  }


  bool vrOcclusionGridWanted() {
    return g_wanted;
  }


  float vrOcclusionGridNear() {
    return g_near;
  }


  VrOcclusionGrid::VrOcclusionGrid(IDirect3DDevice9* device)
  : m_device(device), m_far(Cols * Rows, std::numeric_limits<float>::infinity()) { }


  VrOcclusionGrid::~VrOcclusionGrid() {
    releaseAll();
  }


  void VrOcclusionGrid::fail(const char* why) {
    m_failed = true;
    m_counters.lastRefusal = why;
    Logger::warn(str::format("VR: Occlusion grid off for this session: ", why, " (the occlusion queries go on as before)"));
    releaseAll();
  }


  void VrOcclusionGrid::releaseAll() {
    for (Slot& s : m_slots) {
      s.memory  = nullptr;
      s.done    = nullptr;
      s.pending = false;
    }

    m_depthCopy = nullptr;
    m_reduced   = nullptr;
    m_tiles     = nullptr;
    m_depthW = m_depthH = 0;
    m_depthFormat = D3DFMT_UNKNOWN;
    m_published = false;
  }


  bool VrOcclusionGrid::prepare() {
    if (m_failed)
      return false;

    if (m_vs != nullptr && m_psTile != nullptr)
      return true;

    Com<GridShaderBlob> vs, ps;
    static const D3DVERTEXELEMENT9 elements[] = {
      { 0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
      D3DDECL_END(),
    };

    if (!compile(VertexSource, "vs_3_0", nullptr, vs) || !compile(TileSource, "ps_3_0", nullptr, ps)
     || FAILED(m_device->CreateVertexShader(static_cast<const DWORD*>(vs->GetBufferPointer()), &m_vs))
     || FAILED(m_device->CreatePixelShader(static_cast<const DWORD*>(ps->GetBufferPointer()), &m_psTile))
     || FAILED(m_device->CreateVertexDeclaration(elements, &m_declaration))
     || FAILED(m_device->CreateStateBlock(D3DSBT_ALL, &m_state))) {
      m_vs = nullptr;
      m_psTile = nullptr;
      fail("its shaders could not be made");
      return false;
    }

    Logger::info(str::format("VR: Occlusion grid: shaders made; tiles ", Cols, "x", Rows, ", the reduced depth ", ReducedW, "x", ReducedH, ", ", Slots, " read-back slots"));
    return true;
  }


  IDirect3DPixelShader9* VrOcclusionGrid::reduceShader(uint32_t samples) {
    samples = std::clamp(samples, 1u, 8u);

    if (m_psReduce[samples] == nullptr) {
      char value[4] = { char('0' + samples), 0, 0, 0 };
      const GridMacro defines[] = { { "S", value }, { nullptr, nullptr } };
      Com<GridShaderBlob> ps;

      if (!compile(ReduceSource, "ps_3_0", defines, ps)
       || FAILED(m_device->CreatePixelShader(static_cast<const DWORD*>(ps->GetBufferPointer()), &m_psReduce[samples])))
        return nullptr;

      Logger::info(str::format("VR: Occlusion grid: the reduce shader for ", samples, "x", samples, " samples a pixel made"));
    }

    return m_psReduce[samples].ptr();
  }


  bool VrOcclusionGrid::prepareTargets(const D3DSURFACE_DESC& depthDesc) {
    if (m_depthCopy == nullptr || m_depthW != depthDesc.Width || m_depthH != depthDesc.Height || m_depthFormat != depthDesc.Format) {
      m_depthCopy = nullptr;

      if (FAILED(m_device->CreateTexture(depthDesc.Width, depthDesc.Height, 1, D3DUSAGE_DEPTHSTENCIL,
            D3DFORMAT(MAKEFOURCC('I', 'N', 'T', 'Z')), D3DPOOL_DEFAULT, &m_depthCopy, nullptr))) {
        fail("no INTZ texture for the depth's copy");
        return false;
      }

      m_depthW = depthDesc.Width;
      m_depthH = depthDesc.Height;
      m_depthFormat = depthDesc.Format;
      Logger::info(str::format("VR: Occlusion grid: the depth's copy made, ", m_depthW, "x", m_depthH, " (the game's depth format ", uint32_t(depthDesc.Format),
        ", multisample ", uint32_t(depthDesc.MultiSampleType), depthDesc.MultiSampleType != D3DMULTISAMPLE_NONE ? ": resolved keeping each pixel's farthest sample)" : ")"));
    }

    if (m_reduced == nullptr
     && FAILED(m_device->CreateTexture(ReducedW, ReducedH, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &m_reduced, nullptr))) {
      fail("no target for the reduced depth");
      return false;
    }

    if (m_tiles == nullptr
     && FAILED(m_device->CreateTexture(Cols, Rows, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &m_tiles, nullptr))) {
      fail("no target for the tiles");
      return false;
    }

    for (Slot& s : m_slots) {
      if (s.memory == nullptr
       && FAILED(m_device->CreateOffscreenPlainSurface(Cols, Rows, D3DFMT_R32F, D3DPOOL_SYSTEMMEM, &s.memory, nullptr))) {
        fail("no memory surface for a read-back");
        return false;
      }

      if (s.done == nullptr && FAILED(m_device->CreateQuery(D3DQUERYTYPE_EVENT, &s.done))) {
        fail("no event query");
        return false;
      }
    }

    return true;
  }


  void VrOcclusionGrid::make(const VrOcclusionView& view, const float* eye, uint32_t frame) {
    if (m_failed || !prepare())
      return;

    m_lastMadeFrame = frame;   // (the frame asked for, also when every slot is busy: poll lets a stale one go by it)

    auto start = GridClock::now();

    Slot* slot = nullptr;

    for (Slot& s : m_slots) {
      if (!s.pending) {
        slot = &s;
        break;
      }
    }

    if (!slot) {
      m_counters.skippedFull += 1;
      return;
    }

    Com<IDirect3DSurface9> depth;
    D3DSURFACE_DESC depthDesc = { };

    if (FAILED(m_device->GetDepthStencilSurface(&depth)) || depth == nullptr || FAILED(depth->GetDesc(&depthDesc))) {
      m_counters.refused += 1;
      m_counters.lastRefusal = "no depth bound";
      return;
    }

    if (!(view.width >= 64.0f && view.height >= 64.0f) || view.x < 0.0f || view.y < 0.0f
     || view.x + view.width > float(depthDesc.Width) + 0.5f || view.y + view.height > float(depthDesc.Height) + 0.5f) {
      m_counters.refused += 1;
      m_counters.lastRefusal = "the viewport is not inside the depth";
      return;
    }

    float footX = view.width / float(ReducedW);
    float footY = view.height / float(ReducedH);
    float foot  = std::max(footX, footY);

    if (foot > 8.0f) {
      m_counters.refused += 1;
      m_counters.lastRefusal = "the eye is over 8 depth pixels a reduced pixel";
      return;
    }

    if (!prepareTargets(depthDesc))
      return;

    IDirect3DPixelShader9* reduce = reduceShader(uint32_t(std::ceil(foot - 1e-4f)));

    if (!reduce) {
      fail("the reduce shader could not be made");
      return;
    }

    Com<IDirect3DSurface9> copySurface, reducedSurface, tilesSurface;

    if (FAILED(m_depthCopy->GetSurfaceLevel(0, &copySurface)) || FAILED(m_reduced->GetSurfaceLevel(0, &reducedSurface))
     || FAILED(m_tiles->GetSurfaceLevel(0, &tilesSurface))) {
      fail("a surface level could not be had");
      return;
    }

    bool grows = vrDepthGrowsWithDistance(view);
    // 10/12 (cpu1012c, d3d9.vrGpuPassTimes, measure only): the grid's GPU parts as zones of their own inside the left eye's 'scene'
    uint32_t gpuPart = g_vrGpuPassOn ? vrGpuPassPush("occgrid_resolve", true) : ~0u;
    const bool resolved = static_cast<D3D9DeviceEx*>(m_device)->VrResolveDepthAsync(depth.ptr(), copySurface.ptr(), grows);

    if (gpuPart != ~0u)
      vrGpuPassPop(gpuPart);

    if (!resolved) {
      fail("the depth could not be copied (its format or size differs from the INTZ copy's)");
      return;
    }

    gpuPart = g_vrGpuPassOn ? vrGpuPassPush("occgrid_reduce", true) : ~0u;

    // The game's targets kept (a state block holds no targets)
    Com<IDirect3DSurface9> targets[4];

    for (uint32_t i = 0; i < 4; i++) {
      if (FAILED(m_device->GetRenderTarget(i, &targets[i])))
        targets[i] = nullptr;
    }

    m_state->Capture();

    m_device->SetDepthStencilSurface(nullptr);

    for (uint32_t i = 1; i < 4; i++) {
      if (targets[i] != nullptr)
        m_device->SetRenderTarget(i, nullptr);
    }

    m_device->SetRenderState(D3DRS_ZENABLE, FALSE);
    m_device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    m_device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    m_device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    m_device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    m_device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    m_device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    m_device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    m_device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    m_device->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
    m_device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN
      | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
    m_device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    m_device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    m_device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    m_device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    m_device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    m_device->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    m_device->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0);
    m_device->SetVertexDeclaration(m_declaration.ptr());
    m_device->SetVertexShader(m_vs.ptr());

    // (twice the target each way: every pixel written whatever the half-pixel rules; the shaders place themselves by VPOS)
    static const float quad[] = { -2.0f, 2.0f, 2.0f, 2.0f, -2.0f, -2.0f, 2.0f, -2.0f };
    const float mode = grows ? 1.0f : 0.0f;

    // 1: the eye's viewport -> the reduced depth
    {
      m_device->SetRenderTarget(0, reducedSurface.ptr());
      D3DVIEWPORT9 viewport = { 0, 0, ReducedW, ReducedH, 0.0f, 1.0f };
      m_device->SetViewport(&viewport);
      m_device->SetPixelShader(reduce);
      m_device->SetTexture(0, m_depthCopy.ptr());
      const float shift[4] = { -1.0f / float(ReducedW), 1.0f / float(ReducedH), 0.0f, 0.0f };
      const float ps[12] = {
        view.x, view.y, 0.0f, 0.0f,
        footX, footY, storedAt(g_near, view), mode,
        1.0f / float(depthDesc.Width), 1.0f / float(depthDesc.Height), 0.0f, 0.0f };
      m_device->SetVertexShaderConstantF(0, shift, 1);
      m_device->SetPixelShaderConstantF(0, ps, 3);
      m_device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, 2 * sizeof(float));
    }

    // 2: the reduced depth -> the tiles
    {
      m_device->SetRenderTarget(0, tilesSurface.ptr());
      D3DVIEWPORT9 viewport = { 0, 0, Cols, Rows, 0.0f, 1.0f };
      m_device->SetViewport(&viewport);
      m_device->SetPixelShader(m_psTile.ptr());
      m_device->SetTexture(0, m_reduced.ptr());
      const float shift[4] = { -1.0f / float(Cols), 1.0f / float(Rows), 0.0f, 0.0f };
      const float ps[4] = { 1.0f / float(ReducedW), 1.0f / float(ReducedH), 0.0f, mode };
      m_device->SetVertexShaderConstantF(0, shift, 1);
      m_device->SetPixelShaderConstantF(0, ps, 1);
      m_device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, 2 * sizeof(float));
    }

    m_device->SetTexture(0, nullptr);

    // The game's targets and states back
    m_device->SetRenderTarget(0, targets[0].ptr());

    for (uint32_t i = 1; i < 4; i++) {
      if (targets[i] != nullptr)
        m_device->SetRenderTarget(i, targets[i].ptr());
    }

    m_device->SetDepthStencilSurface(depth.ptr());
    m_state->Apply();

    if (gpuPart != ~0u)
      vrGpuPassPop(gpuPart);

    // Read back later without waiting: the event tells when the copy is done
    gpuPart = g_vrGpuPassOn ? vrGpuPassPush("occgrid_readback", true) : ~0u;
    const HRESULT readHr = m_device->GetRenderTargetData(tilesSurface.ptr(), slot->memory.ptr());

    if (gpuPart != ~0u)
      vrGpuPassPop(gpuPart);

    if (FAILED(readHr)) {
      m_counters.refused += 1;
      m_counters.lastRefusal = "the read-back could not be asked for";
      m_counters.makeUs += microsecondsSince(start);
      return;
    }

    slot->done->Issue(D3DISSUE_END);
    slot->pending = true;
    slot->frame   = frame;
    slot->view    = view;
    std::memcpy(slot->eye, eye, sizeof(slot->eye));

    m_counters.made += 1;

    if (m_counters.made >= NeverReadyMax && m_counters.published == 0) {
      fail("no grid was ever read back");
      return;
    }

    if (m_madeCount++ == 0)
      Logger::info(str::format("VR: Occlusion grid: the first grid asked for (eye viewport ", view.width, "x", view.height, " at ", view.x, ",", view.y,
        ", depth ", depthDesc.Width, "x", depthDesc.Height, ", ", grows ? "depth grows with distance" : "reversed depth", ", walls from ", g_near,
        " units = stored depth ", storedAt(g_near, view), ")"));

    m_counters.makeUs += microsecondsSince(start);
  }


  void VrOcclusionGrid::poll() {
    if (m_failed)
      return;

    auto start = GridClock::now();
    Slot* newest = nullptr;

    for (Slot& s : m_slots) {
      if (!s.pending || s.done == nullptr)
        continue;

      HRESULT hr = s.done->GetData(nullptr, 0, 0);

      if (hr == S_FALSE) {
        // (never waited for: a slot the GPU never answers is let go, counted as refused)
        if (int32_t(m_lastMadeFrame - s.frame) > int32_t(StaleFrames)) {
          s.pending = false;
          m_counters.refused += 1;
          m_counters.lastRefusal = "a read-back was not done after 90 frames";
        }

        continue;
      }

      if (hr == D3DERR_DEVICELOST) {
        releaseAll();
        return;
      }

      if (hr != S_OK) {
        s.pending = false;
        continue;
      }

      if (!newest || int32_t(s.frame - newest->frame) > 0) {
        if (newest)
          newest->pending = false;   // an older finished one: dropped

        newest = &s;
      } else {
        s.pending = false;
      }
    }

    if (newest) {
      if (!m_published || int32_t(newest->frame - m_pubFrame) > 0)
        publish(*newest);

      newest->pending = false;
    }

    m_counters.pollUs += microsecondsSince(start);
  }


  void VrOcclusionGrid::publish(Slot& slot) {
    D3DLOCKED_RECT locked = { };

    if (FAILED(slot.memory->LockRect(&locked, nullptr, D3DLOCK_READONLY)) || !locked.pBits) {
      m_counters.refused += 1;
      m_counters.lastRefusal = "a read-back could not be locked";
      return;
    }

    bool grows = vrDepthGrowsWithDistance(slot.view);

    for (uint32_t y = 0; y < Rows; y++) {
      const float* row = reinterpret_cast<const float*>(static_cast<const uint8_t*>(locked.pBits) + size_t(y) * size_t(locked.Pitch));

      for (uint32_t x = 0; x < Cols; x++)
        m_far[y * Cols + x] = distanceOf(row[x], slot.view, grows);
    }

    slot.memory->UnlockRect();

    m_pubView  = slot.view;
    m_pubFrame = slot.frame;
    std::memcpy(m_pubEye, slot.eye, sizeof(m_pubEye));
    m_growsWithDistance = grows;
    m_published = true;
    m_seq += 1;

    // The view's axes in the world (row vectors: the columns of its rotation)
    const float* v = m_pubView.view;

    for (uint32_t a = 0; a < 3; a++) {
      float x = v[a], y = v[4 + a], z = v[8 + a];
      float len = std::sqrt(x * x + y * y + z * z);
      float inv = len > 1e-6f ? 1.0f / len : 0.0f;
      m_axes[a * 3 + 0] = x * inv;
      m_axes[a * 3 + 1] = y * inv;
      m_axes[a * 3 + 2] = z * inv;
    }

    m_focal = 0.5f * std::max(std::fabs(m_pubView.proj[0]) * m_pubView.width, std::fabs(m_pubView.proj[5]) * m_pubView.height);
    m_counters.published += 1;
  }


  bool VrOcclusionGrid::usable(uint32_t frame) const {
    return !m_failed && m_published && frame - m_pubFrame <= MaxAge;
  }


  VrOcclusionGrid::Answer VrOcclusionGrid::test(const VrOcclusionBox& box, const float* eyeNow, float extraLateral) {
    // (one test in 16 timed, counted 16 times: the clock's own cost is not small next to a test)
    const bool timed = (m_counters.tests++ & 15u) == 0;
    auto start = timed ? GridClock::now() : GridClock::time_point();
    Answer answer = Answer::Visible;

    do {
      const VrOcclusionView& view = m_pubView;
      const float side = std::max(view.width, view.height);

      // How far the eye's move since the grid can slide a wall's edge on screen (walls are never nearer than g_near)
      float d[3] = { eyeNow[0] - m_pubEye[0], eyeNow[1] - m_pubEye[1], eyeNow[2] - m_pubEye[2] };
      float dx = d[0] * m_axes[0] + d[1] * m_axes[1] + d[2] * m_axes[2];
      float dy = d[0] * m_axes[3] + d[1] * m_axes[4] + d[2] * m_axes[5];
      float dz = d[0] * m_axes[6] + d[1] * m_axes[7] + d[2] * m_axes[8];
      float lateral = std::sqrt(dx * dx + dy * dy) + extraLateral;
      float grow = ScreenPad + (m_focal * lateral + 0.6f * side * std::fabs(dz)) / g_near;

      if (!(grow <= MaxGrowShare * side)) {
        answer = Answer::Guarded;
        break;
      }

      float minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f, nearW = 1e30f;
      bool behind = false;

      for (uint32_t i = 0; i < 8 && !behind; i++) {
        float world[4] = {
          ((i & 1) ? box.max[0] : box.min[0]) - view.posAdjust[0],
          ((i & 2) ? box.max[1] : box.min[1]) - view.posAdjust[1],
          ((i & 4) ? box.max[2] : box.min[2]) - view.posAdjust[2],
          1.0f };

        float eye[4], clip[4];
        transform(world, view.view, eye);
        transform(eye, view.proj, clip);

        if (!(clip[3] >= MinW)) {
          behind = true;
          break;
        }

        float rhw = 1.0f / clip[3];
        float x = view.x + (clip[0] * rhw + 1.0f) * 0.5f * view.width;
        float y = view.y + (1.0f - clip[1] * rhw) * 0.5f * view.height;

        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
        minY = std::min(minY, y);
        maxY = std::max(maxY, y);
        nearW = std::min(nearW, clip[3]);
      }

      if (behind) {
        answer = Answer::Behind;
        break;
      }

      minX -= grow;
      minY -= grow;
      maxX += grow;
      maxY += grow;

      if (minX < view.x || minY < view.y || maxX >= view.x + view.width || maxY >= view.y + view.height) {
        answer = Answer::Offscreen;
        break;
      }

      int32_t tx0 = int32_t((minX - view.x) * float(Cols) / view.width);
      int32_t tx1 = int32_t((maxX - view.x) * float(Cols) / view.width);
      int32_t ty0 = int32_t((minY - view.y) * float(Rows) / view.height);
      int32_t ty1 = int32_t((maxY - view.y) * float(Rows) / view.height);
      tx0 = std::clamp(tx0, 0, int32_t(Cols) - 1);
      tx1 = std::clamp(tx1, 0, int32_t(Cols) - 1);
      ty0 = std::clamp(ty0, 0, int32_t(Rows) - 1);
      ty1 = std::clamp(ty1, 0, int32_t(Rows) - 1);

      if (uint32_t(tx1 - tx0 + 1) * uint32_t(ty1 - ty0 + 1) > MaxTiles) {
        answer = Answer::Big;
        break;
      }

      float limit = nearW - (MarginUnits + MarginShare * nearW);
      bool covered = limit > 0.0f;

      for (int32_t ty = ty0; ty <= ty1 && covered; ty++) {
        const float* row = &m_far[size_t(ty) * Cols];

        for (int32_t tx = tx0; tx <= tx1; tx++) {
          // (a wall is never nearer than g_near: a nearer value is not one of ours, never trusted)
          if (!(row[tx] < limit) || row[tx] < 0.9f * g_near) {
            covered = false;
            break;
          }
        }
      }

      answer = covered ? Answer::Covered : Answer::Visible;
    } while (false);

    switch (answer) {
      case Answer::Covered:   m_counters.covered   += 1; break;
      case Answer::Visible:   m_counters.visible   += 1; break;
      case Answer::Offscreen: m_counters.offscreen += 1; break;
      case Answer::Behind:    m_counters.behind    += 1; break;
      case Answer::Big:       m_counters.big       += 1; break;
      case Answer::Guarded:   m_counters.guarded   += 1; break;
    }

    if (timed)
      m_counters.testUs += 16.0 * microsecondsSince(start);

    return answer;
  }

}
