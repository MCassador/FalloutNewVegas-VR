#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

#include "vr_panel_compose.h"

#include "../d3d9_interfaces.h"

#include "../../util/util_likely.h"
#include "../../util/util_error.h"
#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_math.h"

namespace dxvk {

  struct ComposeShaderBlob : public IUnknown {
    virtual LPVOID STDMETHODCALLTYPE GetBufferPointer() = 0;
    virtual SIZE_T STDMETHODCALLTYPE GetBufferSize() = 0;
  };

  namespace {

    using CompileFn = HRESULT (WINAPI*)(LPCVOID source, SIZE_T size, LPCSTR name, const void* defines, void* include,
      LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, ComposeShaderBlob** code, ComposeShaderBlob** errors);

    // The corners come in clip space already
    const char VertexSource[] = R"(
      struct Out { float4 pos : POSITION; float2 uv : TEXCOORD0; };
      Out main(float4 p : POSITION, float2 uv : TEXCOORD0) {
        Out o;
        o.pos = p;
        o.uv  = uv;
        return o;
      }
    )";

    // c0: the panel's colour multiplier (its alpha for a premultiplied one too); c1.x: 1 to draw a flat colour
    const char PixelSource[] = R"(
      sampler2D image : register(s0);
      float4 tint : register(c0);
      float4 flat : register(c1);
      float4 main(float2 uv : TEXCOORD0) : COLOR {
        if (flat.x > 0.5) {
          float across = abs(uv.x * 2.0 - 1.0);
          return float4(tint.rgb, tint.a * saturate(1.0 - across * across));
        }
        return tex2D(image, uv) * tint;
      }
    )";

    // 08/12 (fgfsr4-0812, d3d9.vrFrameGenVignetteAfter): the vehicle / ride tunnel as FSR 1's final pass draws it (vr_fsr.cpp: 1 - c1.x x
    // smoothstep(c1.y, c1.z, the angle from this eye's straight-ahead line), c0 the eye's edges as tangents), drawn as black with that alpha
    const char VignetteSource[] = R"(
      float4 tan4 : register(c0);
      float4 vig  : register(c1);
      float4 main(float2 uv : TEXCOORD0) : COLOR {
        float2 vt = float2(lerp(tan4.x, tan4.y, uv.x), lerp(tan4.z, tan4.w, uv.y));
        return float4(0.0, 0.0, 0.0, vig.x * smoothstep(vig.y, vig.z, atan(length(vt))));
      }
    )";

    struct Vertex {
      float pos[4];
      float uv[2];
    };

    struct Panel {
      Com<IDirect3DTexture9> texture;
      VrPose        pose;
      float         width = 1.0f;
      VrPanelAnchor anchor = VrPanelAnchor::Room;
      bool          premultiplied = false;
    };

    std::map<uint32_t, Panel> g_panels;
    VrPointerSubmission g_pointers[VrHandCount] = { };
    bool g_pointerShown[VrHandCount] = { };

    IDirect3DDevice9*                g_madeFor = nullptr;
    bool                             g_failed  = false;
    Com<IDirect3DVertexShader9>      g_vertex;
    Com<IDirect3DPixelShader9>       g_pixel;
    Com<IDirect3DPixelShader9>       g_vigPs;      // 08/12 (fgfsr4-0812)
    bool                             g_vigFailed = false;
    Com<IDirect3DVertexDeclaration9> g_declaration;
    Com<IDirect3DStateBlock9>        g_state;

    // The lasers: this wide (m), this colour
    constexpr float PointerWidth = 0.004f;
    constexpr float PointerColour[4] = { 0.55f, 0.85f, 1.0f, 0.9f };
    constexpr float PointerInactive = 0.45f;

    bool compile(const char* source, const char* target, Com<ComposeShaderBlob>& code) {
      static CompileFn compileFn = [] {
        HMODULE module = LoadLibraryA("d3dcompiler_47.dll");
        return module ? reinterpret_cast<CompileFn>(GetProcAddress(module, "D3DCompile")) : nullptr;
      }();

      if (!compileFn)
        return false;

      ComposeShaderBlob* blob = nullptr;
      ComposeShaderBlob* errors = nullptr;
      HRESULT hr = compileFn(source, std::strlen(source), "vr_panel_compose", nullptr, nullptr, "main", target,
        1u << 15, 0, &blob, &errors);

      if (errors) {
        if (FAILED(hr))
          Logger::warn(str::format("VR: Panels: ", target, " shader: ", static_cast<const char*>(errors->GetBufferPointer())));

        errors->Release();
      }

      if (FAILED(hr) || !blob)
        return false;

      code = blob;
      blob->Release();
      return true;
    }

    bool prepare(IDirect3DDevice9* device) {
      if (g_failed)
        return false;

      if (g_madeFor == device && g_pixel != nullptr)
        return true;

      g_madeFor = device;
      Com<ComposeShaderBlob> vs, ps;

      const D3DVERTEXELEMENT9 elements[] = {
        { 0, 0,  D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        D3DDECL_END()
      };

      if (!compile(VertexSource, "vs_3_0", vs) || !compile(PixelSource, "ps_3_0", ps)
       || FAILED(device->CreateVertexShader(static_cast<const DWORD*>(vs->GetBufferPointer()), &g_vertex))
       || FAILED(device->CreatePixelShader(static_cast<const DWORD*>(ps->GetBufferPointer()), &g_pixel))
       || FAILED(device->CreateVertexDeclaration(elements, &g_declaration))
       || FAILED(device->CreateStateBlock(D3DSBT_ALL, &g_state))) {
        g_failed = true;
        Logger::warn("VR: Panels: could not be drawn into the eyes (no shaders), none are shown on OpenComposite");
        return false;
      }

      Logger::info("VR: Panels: drawn into the eyes' images (OpenComposite's overlays are only placed by their position)");

      // 08/12 (fgfsr4-0812): the tunnel drawn after the frame gen (a failure leaves it in FSR 1's pass, as before)
      Com<ComposeShaderBlob> vig;
      g_vigPs = nullptr;

      if (!compile(VignetteSource, "ps_3_0", vig) || FAILED(device->CreatePixelShader(static_cast<const DWORD*>(vig->GetBufferPointer()), &g_vigPs))) {
        g_vigPs = nullptr;
        g_vigFailed = true;
        Logger::warn("VR: Frame Gen vignette after (d3d9.vrFrameGenVignetteAfter): its shader could not be made: the tunnel stays in FSR 1's pass");
      }

      return true;
    }

    // A point of the room seen from an eye, in its clip space
    void toClip(const VrPose& eye, const VrFov& fov, const VrVector3& room, float out[4]) {
      VrVector3 v = vrRotate(vrConjugate(eye.orientation), room - eye.position);
      float l = std::tan(fov.angleLeft), r = std::tan(fov.angleRight);
      float u = std::tan(fov.angleUp), d = std::tan(fov.angleDown);
      float w = -v.z;
      out[0] = (2.0f * v.x + (r + l) * v.z) / (r - l);
      out[1] = (2.0f * v.y + (u + d) * v.z) / (u - d);
      out[2] = 0.5f * w;
      out[3] = w;
    }

    // 08/12 (fgpanel0812): drawing into an overlay (transparent, premultiplied): its alpha written too, as 'over'
    bool g_overlayMode = false;

    // 08/12 (fgfsr4-0812, d3d9.vrFrameGenVignetteAfter; log 0011-fgfill-fsr4: every 'blink' of the frame diag is a generated pair, +25-30 of
    // 255, in a car / ride with the tunnel on; its thumbnails: the middle the same, the dark ring 59-75 -> 86-102): the tunnel was drawn into
    // the picture by FSR 1's final pass, so the generator moved its black ring with the world (outward as the car goes forward). Now FSR 1
    // leaves it out while the frame gen's panels-after copy is made; it is drawn here: into the real eyes after that copy (under the panels),
    // and into the head overlay each generated pair is composed with
    std::atomic<bool> g_vigAfter { true };
    struct VigPending { bool on = false; float opacity = 0.0f, inner = 0.0f, outer = 0.0f; } g_vigPending;
    std::atomic<uint32_t> g_vigFrames { 0 }, g_vigOverlays { 0 }, g_vigNotes { 0 };
    std::atomic<uint32_t> g_vigMostPct { 0 };

    void blend(IDirect3DDevice9* device, bool premultiplied) {
      device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
      device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
      device->SetRenderState(D3DRS_SRCBLEND, premultiplied ? D3DBLEND_ONE : D3DBLEND_SRCALPHA);
      device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);

      if (g_overlayMode) {
        device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, TRUE);
        device->SetRenderState(D3DRS_BLENDOPALPHA, D3DBLENDOP_ADD);
        device->SetRenderState(D3DRS_SRCBLENDALPHA, D3DBLEND_ONE);
        device->SetRenderState(D3DRS_DESTBLENDALPHA, D3DBLEND_INVSRCALPHA);
      } else {
        device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
      }
    }

  }


  void vrComposeSetVignetteAfter(bool on) {
    g_vigAfter.store(on, std::memory_order_relaxed);
  }


  bool vrComposeVignetteAfter() {
    return g_vigAfter.load(std::memory_order_relaxed);
  }


  bool vrComposeVignetteDefer() {
    return g_vigAfter.load(std::memory_order_relaxed) && !g_vigFailed && g_vigPs != nullptr && vrComposeAfterWanted();
  }


  void vrComposeVignetteNote(float opacity, float inner, float outer) {
    if (!g_vigPending.on)
      g_vigNotes++;

    g_vigPending.on      = opacity > 0.0f;
    g_vigPending.opacity = opacity;
    g_vigPending.inner   = inner;
    g_vigPending.outer   = outer;
    uint32_t pct = uint32_t(std::lround(std::clamp(opacity, 0.0f, 1.0f) * 100.0f));
    uint32_t was = g_vigMostPct.load(std::memory_order_relaxed);
    while (pct > was && !g_vigMostPct.compare_exchange_weak(was, pct)) { }
  }


  std::string vrComposeVignetteStatsTake() {
    return str::format(" vig_after=", g_vigAfter.load() ? 1 : 0, " vig_ready=", g_vigPs != nullptr ? 1 : 0, " vig_notes=", g_vigNotes.exchange(0),
      " vig_eye_frames=", g_vigFrames.exchange(0), " vig_overlays=", g_vigOverlays.exchange(0), " vig_most_pct=", g_vigMostPct.exchange(0));
  }


  // 11/12 (hudquad1012, d3d9.vrModwvrHudQuad): the head-locked HUD shown as the OpenXR backend's quad layer, left out here
  static std::atomic<bool> g_hudQuad { false };

  static bool hudQuadSkips(uint32_t id) {
    return id == uint32_t(VrPanelId::HudHead) && g_hudQuad.load(std::memory_order_relaxed);
  }

  void vrComposeSetHudQuad(bool on) {
    g_hudQuad.store(on, std::memory_order_relaxed);
  }

  IDirect3DTexture9* vrComposeHudTexture() {
    auto it = g_panels.find(uint32_t(VrPanelId::HudHead));
    return it != g_panels.end() ? it->second.texture.ptr() : nullptr;
  }

  void vrComposeSetPanel(VrPanelId id, IDirect3DTexture9* texture, const VrPose& pose, float width,
      VrPanelAnchor anchor, bool premultiplied) {
    if (!texture)
      return;

    Panel& panel = g_panels[uint32_t(id)];
    panel.texture = texture;
    panel.pose    = pose;
    panel.width   = width;
    panel.anchor  = anchor;
    panel.premultiplied = premultiplied;
  }


  void vrComposeHidePanel(VrPanelId id) {
    g_panels.erase(uint32_t(id));
  }


  void vrComposeSetPointer(VrHand hand, const VrPointerSubmission& pointer) {
    g_pointers[uint32_t(hand)]     = pointer;
    g_pointerShown[uint32_t(hand)] = pointer.length > 0.0f;
  }


  void vrComposeHidePointer(VrHand hand) {
    g_pointerShown[uint32_t(hand)] = false;
  }


  void vrComposeClearEyes(IDirect3DDevice9* device, IDirect3DTexture9* const eyes[VrEyeCount]) {
    for (uint32_t i = 0; i < VrEyeCount; i++) {
      Com<IDirect3DSurface9> surface;

      if (eyes[i] && SUCCEEDED(eyes[i]->GetSurfaceLevel(0, &surface)))
        device->ColorFill(surface.ptr(), nullptr, D3DCOLOR_ARGB(255, 0, 0, 0));
    }
  }


  namespace {
    std::atomic<uint64_t> g_composeMask { 0 };
    std::atomic<int64_t>  g_composeMenuAt { 0 };
  }

  // 09/12 (fgmath0912, d3d9.vrFrameGenBakedPanelRefuse): another mod's menu panel (F10) counted as a menu too
  static std::atomic<bool> g_foreignIsMenu { true };

  void vrComposeSetForeignIsMenu(bool on) {
    g_foreignIsMenu.store(on, std::memory_order_relaxed);
  }

  uint64_t vrComposeMenuBits() {
    auto bit = [] (VrPanelId id) { return uint64_t(1) << std::min<uint32_t>(uint32_t(id), 62u); };
    return bit(VrPanelId::Menu) | bit(VrPanelId::Terminal) | bit(VrPanelId::QuickWheel) | bit(VrPanelId::Notice) | bit(VrPanelId::PipBoyFront)
         | bit(VrPanelId::QuickMenu) | bit(VrPanelId::LootPanel) | bit(VrPanelId::LobbyScreen) | bit(VrPanelId::NetChat)
         | bit(VrPanelId::PipBoySelect) | bit(VrPanelId::HostPanel) | bit(VrPanelId::PvpScreen) | (uint64_t(1) << 63)
         | (g_foreignIsMenu.load(std::memory_order_relaxed) ? bit(VrPanelId::ForeignMenu) : 0);
  }

  uint64_t vrComposeLastMask() {
    return g_composeMask.load(std::memory_order_relaxed);
  }

  int64_t vrComposeMenuDrawnAt() {
    return g_composeMenuAt.load(std::memory_order_relaxed);
  }

  namespace {
    void drawPanelsInto(IDirect3DDevice9* device, IDirect3DSurface9* surface, const VrEyeView& eye, const VrPose& head, uint32_t which);
    void blend(IDirect3DDevice9* device, bool premultiplied);

    // 08/12 (fgfsr4-0812): the pending tunnel over a whole picture seen from this eye (an eye: darkened; an overlay: its alpha, premultiplied)
    void drawVignetteInto(IDirect3DDevice9* device, IDirect3DSurface9* surface, const VrEyeView& eye) {
      if (!g_vigPending.on || g_vigPs == nullptr)
        return;

      D3DSURFACE_DESC desc = { };
      surface->GetDesc(&desc);
      device->SetRenderTarget(0, surface);
      D3DVIEWPORT9 port = { 0, 0, desc.Width, desc.Height, 0.0f, 1.0f };
      device->SetViewport(&port);
      device->SetPixelShader(g_vigPs.ptr());
      blend(device, g_overlayMode);
      const float tangents[4] = { std::tan(eye.fov.angleLeft), std::tan(eye.fov.angleRight), std::tan(eye.fov.angleUp), std::tan(eye.fov.angleDown) };
      const float vig[4] = { g_vigPending.opacity, g_vigPending.inner, g_vigPending.outer, 0.0f };
      device->SetPixelShaderConstantF(0, tangents, 1);
      device->SetPixelShaderConstantF(1, vig, 1);
      device->SetTexture(0, nullptr);
      const Vertex strip[4] = {
        { { -1.0f,  1.0f, 0.5f, 1.0f }, { 0.0f, 0.0f } }, { { 1.0f,  1.0f, 0.5f, 1.0f }, { 1.0f, 0.0f } },
        { { -1.0f, -1.0f, 0.5f, 1.0f }, { 0.0f, 1.0f } }, { { 1.0f, -1.0f, 0.5f, 1.0f }, { 1.0f, 1.0f } },
      };
      device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, strip, sizeof(Vertex));
      device->SetPixelShader(g_pixel.ptr());
    }

    // The device state for our quads (no depth, no stencil, the colour only unless an overlay's alpha too); the target, depth surface
    // and viewport kept in the caller's to put back
    void beginQuads(IDirect3DDevice9* device) {
      g_state->Capture();
      device->SetVertexShader(g_vertex.ptr());
      device->SetPixelShader(g_pixel.ptr());
      device->SetVertexDeclaration(g_declaration.ptr());
      device->SetDepthStencilSurface(nullptr);
      device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
      device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
      device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
      device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
      device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
      device->SetRenderState(D3DRS_FOGENABLE, FALSE);
      device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
      device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
      device->SetRenderState(D3DRS_COLORWRITEENABLE, g_overlayMode
        ? (D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA)
        : (D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE));
      device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
      device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
      device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
      device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
      device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
      device->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    }
  }

  void vrComposeDraw(IDirect3DDevice9* device, IDirect3DTexture9* const eyes[VrEyeCount],
      const std::array<VrEyeView, VrEyeCount>& views) {
    bool pointers = g_pointerShown[0] || g_pointerShown[1];

    // 08/12 (fgmath0812): what goes into the eyes this frame, for the frame gen (measure + d3d9.vrFrameGenMenuReturnClean)
    {
      uint64_t mask = pointers ? (uint64_t(1) << 63) : 0;

      for (const auto& entry : g_panels) {
        if (!hudQuadSkips(entry.first))   // 11/12 (hudquad1012): not in the eyes
          mask |= uint64_t(1) << std::min<uint32_t>(entry.first, 62u);
      }

      g_composeMask.store(mask, std::memory_order_relaxed);

      if (mask & vrComposeMenuBits()) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        g_composeMenuAt.store(now.QuadPart, std::memory_order_relaxed);
      }
    }

    // 08/12 (fgfsr4-0812): the tunnel FSR 1 left out this frame is drawn first, under the panels
    const bool vig = g_vigPending.on;

    // 11/12 (hudquad1012): the HUD alone, shown as the backend's quad, draws nothing here
    const bool panels = !g_panels.empty() && !(g_panels.size() == 1 && hudQuadSkips(g_panels.begin()->first));

    if ((!panels && !pointers && !vig) || !prepare(device)) {
      g_vigPending.on = false;
      return;
    }

    // The head between the eyes, turned as they are
    VrPose head;
    head.position    = (views[0].pose.position + views[1].pose.position) * 0.5f;
    head.orientation = views[0].pose.orientation;

    // A state block keeps neither the targets nor the depth surface
    Com<IDirect3DSurface9> targetWas, depthWas;
    device->GetRenderTarget(0, &targetWas);
    device->GetDepthStencilSurface(&depthWas);
    D3DVIEWPORT9 portWas = { };
    device->GetViewport(&portWas);
    g_overlayMode = false;
    beginQuads(device);

    for (uint32_t e = 0; e < VrEyeCount; e++) {
      Com<IDirect3DSurface9> surface;

      if (!eyes[e] || FAILED(eyes[e]->GetSurfaceLevel(0, &surface)))
        continue;

      drawVignetteInto(device, surface.ptr(), views[e]);
      drawPanelsInto(device, surface.ptr(), views[e], head, 0);
    }

    if (vig && g_vigPs != nullptr)
      g_vigFrames++;

    g_vigPending.on = false;

    device->SetRenderTarget(0, targetWas.ptr());
    device->SetDepthStencilSurface(depthWas.ptr());
    device->SetViewport(&portWas);
    g_state->Apply();
  }


  namespace {

    // The panels (and lasers) seen from one eye into one picture: \p which 0 all, 1 those on the head, 2 the others and the lasers
    void drawPanelsInto(IDirect3DDevice9* device, IDirect3DSurface9* surface, const VrEyeView& eye, const VrPose& head, uint32_t which) {
      {
      D3DSURFACE_DESC desc = { };
      surface->GetDesc(&desc);
      device->SetRenderTarget(0, surface);
      D3DVIEWPORT9 port = { 0, 0, desc.Width, desc.Height, 0.0f, 1.0f };
      device->SetViewport(&port);

      // The panels in their order (the menu first, the gunsight last)
      for (const auto& entry : g_panels) {
        const Panel& panel = entry.second;

        if ((which == 1 && panel.anchor != VrPanelAnchor::Head) || (which == 2 && panel.anchor == VrPanelAnchor::Head))
          continue;

        if (hudQuadSkips(entry.first))   // 11/12 (hudquad1012): the backend's quad layer
          continue;

        D3DSURFACE_DESC image = { };

        if (FAILED(panel.texture->GetLevelDesc(0, &image)) || !image.Width || !image.Height)
          continue;

        VrPose placed = panel.anchor == VrPanelAnchor::Head ? vrCompose(head, panel.pose) : panel.pose;
        float halfW = panel.width * 0.5f;
        float halfH = halfW * float(image.Height) / float(image.Width);
        // OpenVR's overlay: +X right, +Y up, seen from its +Z side; the image's top row at +Y
        const float corners[4][4] = {
          { -halfW,  halfH, 0.0f, 0.0f }, { halfW,  halfH, 1.0f, 0.0f },
          { -halfW, -halfH, 0.0f, 1.0f }, { halfW, -halfH, 1.0f, 1.0f },
        };
        Vertex quad[4];

        for (uint32_t c = 0; c < 4; c++) {
          toClip(eye.pose, eye.fov, vrTransformPoint(placed, { corners[c][0], corners[c][1], 0.0f }), quad[c].pos);
          quad[c].uv[0] = corners[c][2];
          quad[c].uv[1] = corners[c][3];
        }

        blend(device, panel.premultiplied);
        const float tint[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
        const float flat[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        device->SetPixelShaderConstantF(0, tint, 1);
        device->SetPixelShaderConstantF(1, flat, 1);
        device->SetTexture(0, panel.texture.ptr());
        device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(Vertex));
      }

      // The lasers: a strip along each one, turned to the eye
      for (uint32_t h = 0; h < VrHandCount; h++) {
        if (!g_pointerShown[h] || which == 1)
          continue;

        const VrPointerSubmission& pointer = g_pointers[h];
        VrVector3 from = pointer.origin.position;
        VrVector3 way  = vrRotate(pointer.origin.orientation, { 0.0f, 0.0f, -1.0f });
        VrVector3 to   = from + way * pointer.length;
        VrVector3 toEye = eye.pose.position - (from + to) * 0.5f;
        VrVector3 side = { way.y * toEye.z - way.z * toEye.y, way.z * toEye.x - way.x * toEye.z, way.x * toEye.y - way.y * toEye.x };
        float sideLength = vrLength(side);

        if (sideLength < 1e-5f)
          continue;

        side = side * (PointerWidth * 0.5f / sideLength);
        const VrVector3 points[4] = { from - side, from + side, to - side, to + side };
        Vertex strip[4];

        for (uint32_t c = 0; c < 4; c++) {
          toClip(eye.pose, eye.fov, points[c], strip[c].pos);
          strip[c].uv[0] = float(c & 1);
          strip[c].uv[1] = float(c >> 1);
        }

        blend(device, false);
        const float tint[4] = { PointerColour[0], PointerColour[1], PointerColour[2],
          PointerColour[3] * (pointer.active ? 1.0f : PointerInactive) };
        const float flat[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
        device->SetPixelShaderConstantF(0, tint, 1);
        device->SetPixelShaderConstantF(1, flat, 1);
        device->SetTexture(0, nullptr);
        device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, strip, sizeof(Vertex));
      }
      }
    }

  }


  // ---------------------------------------------------------------------------------------------------------------------------------
  // 08/12 (fgpanel0812, d3d9.vrFrameGenPanelsAfter; log 0010-fgmath: panel_pairs = every generated pair in the car, panel_mask 2 = the HUD
  // in front of the head): the panels are drawn into the eyes with no depth before the frame gen's capture, so the generator moved their
  // pixels as the world behind them (a car's road under the HUD: the HUD smeared and shook). Now the generator's picture is the eyes as
  // the game drew them, and the panels are composed again over each generated frame from these overlays.

  namespace {
    constexpr int32_t OverlaySets = 3;   // (a set is drawn again 3 frames later: the shown frame's never while the generator reads it)

    struct OverlaySet {
      Com<IDirect3DTexture9> head[VrEyeCount], other[VrEyeCount];
      VrComposeOverlay       info;
    };

    std::mutex                          g_ovMutex;
    OverlaySet                          g_ov[OverlaySets];
    int32_t                             g_ovNext = 0;
    uint64_t                            g_ovSerial = 0;
    uint32_t                            g_ovWidth = 0, g_ovHeight = 0;
    Com<IDirect3DTexture9>              g_world[VrEyeCount];
    D3DFORMAT                           g_worldFormat = D3DFMT_UNKNOWN;
    std::vector<Com<IDirect3DTexture9>> g_ovOld;   // (never released while the session runs: a generator may still read one)
    std::atomic<bool>                   g_afterWanted { false };
    bool                                g_afterFailed = false;
    bool                                g_afterTold = false;

    // the GPU's time of each call (D3D9 timestamps, read 4 calls later, never waited for)
    struct AfterTimer { Com<IDirect3DQuery9> begin, end, freq; bool pending = false; };
    AfterTimer g_afterTimer[4];
    uint32_t   g_afterTimerNext = 0;
    double     g_afterMsSum = 0.0, g_afterMsMost = 0.0;
    uint32_t   g_afterMsN = 0, g_afterCalls = 0, g_afterHead = 0, g_afterOther = 0;

    bool vkImageOf(IDirect3DTexture9* texture, VkImage& image, VkImageLayout& layout, VkFormat& format) {
      Com<ID3D9VkInteropTexture> interop;

      if (!texture || FAILED(texture->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&interop))))
        return false;

      VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
      image = VK_NULL_HANDLE;
      return SUCCEEDED(interop->GetVulkanImageInfo(&image, &layout, &info)) && image && ((format = info.format), true);
    }

    bool makeTarget(IDirect3DDevice9* device, uint32_t w, uint32_t h, D3DFORMAT format, Com<IDirect3DTexture9>& out) {
      if (out != nullptr)
        g_ovOld.push_back(out);

      out = nullptr;
      return SUCCEEDED(device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, format, D3DPOOL_DEFAULT, &out, nullptr)) && out != nullptr;
    }

    void timerHarvest(AfterTimer& t) {
      if (!t.pending)
        return;

      UINT64 a = 0, b = 0, f = 0;

      if (t.begin->GetData(&a, sizeof(a), 0) == S_OK && t.end->GetData(&b, sizeof(b), 0) == S_OK && t.freq->GetData(&f, sizeof(f), 0) == S_OK) {
        if (f && b >= a) {
          const double ms = double(b - a) * 1000.0 / double(f);
          std::lock_guard<std::mutex> lock(g_ovMutex);
          g_afterMsSum += ms;
          g_afterMsMost = std::max(g_afterMsMost, ms);
          g_afterMsN++;
        }
      }

      t.pending = false;
    }
  }


  void vrComposeSetAfterWanted(bool on) {
    g_afterWanted.store(on, std::memory_order_relaxed);
  }


  bool vrComposeAfterWanted() {
    return g_afterWanted.load(std::memory_order_relaxed) && !g_afterFailed;
  }


  int32_t vrComposeDrawAfter(IDirect3DDevice9* device, IDirect3DTexture9* const eyes[VrEyeCount],
      const std::array<VrEyeView, VrEyeCount>& views, IDirect3DTexture9* world[VrEyeCount]) {
    world[0] = world[1] = nullptr;
    const bool pointers = g_pointerShown[0] || g_pointerShown[1];
    bool hasHead = false, hasOther = pointers;

    for (const auto& entry : g_panels) {
      if (!hudQuadSkips(entry.first))   // 11/12 (hudquad1012)
        (entry.second.anchor == VrPanelAnchor::Head ? hasHead : hasOther) = true;
    }

    // 08/12 (fgfsr4-0812): the tunnel left out of the picture goes into the head overlay (on the screen, as it is on the real eyes)
    const bool vig = g_vigPending.on && g_vigPs != nullptr;
    hasHead = hasHead || vig;

    if ((!hasHead && !hasOther) || g_afterFailed || !eyes[0] || !eyes[1] || !prepare(device))
      return -1;

    Com<IDirect3DSurface9> eyeSurface[VrEyeCount];
    D3DSURFACE_DESC desc = { };

    for (uint32_t e = 0; e < VrEyeCount; e++) {
      if (FAILED(eyes[e]->GetSurfaceLevel(0, &eyeSurface[e])))
        return -1;
    }

    eyeSurface[0]->GetDesc(&desc);

    // (made again for a new eye size / format; the old ones kept: a generator may still read them)
    if (desc.Width != g_ovWidth || desc.Height != g_ovHeight || desc.Format != g_worldFormat) {
      bool ok = true;

      for (uint32_t e = 0; e < VrEyeCount && ok; e++) {
        ok = makeTarget(device, desc.Width, desc.Height, desc.Format, g_world[e]);

        for (int32_t k = 0; k < OverlaySets && ok; k++)
          ok = makeTarget(device, desc.Width, desc.Height, D3DFMT_A8R8G8B8, g_ov[k].head[e]) && makeTarget(device, desc.Width, desc.Height, D3DFMT_A8R8G8B8, g_ov[k].other[e]);
      }

      if (!ok) {
        g_afterFailed = true;
        Logger::warn(str::format("VR: Frame Gen panels after (d3d9.vrFrameGenPanelsAfter): the copies / overlays could not be made (", desc.Width, "x", desc.Height,
          " format ", uint32_t(desc.Format), "): the panels stay in the generator's picture as before"));
        return -1;
      }

      {
        std::lock_guard<std::mutex> lock(g_ovMutex);
        for (auto& set : g_ov)
          set.info = VrComposeOverlay();
      }

      g_ovWidth = desc.Width;
      g_ovHeight = desc.Height;
      g_worldFormat = desc.Format;
      Logger::info(str::format("VR: Frame Gen panels after (d3d9.vrFrameGenPanelsAfter): made 2 eye copies (format ", uint32_t(desc.Format), ") and ", OverlaySets,
        " overlay sets of 2 x 2 pictures (A8R8G8B8), ", desc.Width, "x", desc.Height, ": ", (2.0 * desc.Width * desc.Height * 4.0 * (1 + 2 * OverlaySets)) / 1048576.0,
        " MB of video memory"));
    }

    const int32_t k = g_ovNext;
    g_ovNext = (g_ovNext + 1) % OverlaySets;
    OverlaySet& set = g_ov[k];

    // the GPU's time of the copy and the overlays (harvest a timer 4 calls old first)
    AfterTimer& timer = g_afterTimer[g_afterTimerNext];
    g_afterTimerNext = (g_afterTimerNext + 1) % 4;
    timerHarvest(timer);

    if (timer.begin == nullptr) {
      if (FAILED(device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &timer.begin)) || FAILED(device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &timer.end))
       || FAILED(device->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &timer.freq)))
        timer.begin = timer.end = timer.freq = nullptr;
    }

    if (timer.begin != nullptr)
      timer.begin->Issue(D3DISSUE_END);

    // the eyes as the game drew them (the generator's picture)
    bool copied = true;

    for (uint32_t e = 0; e < VrEyeCount; e++) {
      Com<IDirect3DSurface9> dst;
      copied = copied && SUCCEEDED(g_world[e]->GetSurfaceLevel(0, &dst))
        && SUCCEEDED(device->StretchRect(eyeSurface[e].ptr(), nullptr, dst.ptr(), nullptr, D3DTEXF_NONE));
    }

    // the overlays: cleared transparent, the panels drawn over with their alpha
    VrPose head;
    head.position    = (views[0].pose.position + views[1].pose.position) * 0.5f;
    head.orientation = views[0].pose.orientation;

    Com<IDirect3DSurface9> targetWas, depthWas;
    device->GetRenderTarget(0, &targetWas);
    device->GetDepthStencilSurface(&depthWas);
    D3DVIEWPORT9 portWas = { };
    device->GetViewport(&portWas);
    g_overlayMode = true;
    beginQuads(device);

    for (uint32_t e = 0; e < VrEyeCount; e++) {
      for (uint32_t kind = 1; kind <= 2; kind++) {
        if (!(kind == 1 ? hasHead : hasOther))
          continue;

        Com<IDirect3DSurface9> surface;

        if (FAILED((kind == 1 ? set.head[e] : set.other[e])->GetSurfaceLevel(0, &surface)))
          continue;

        device->ColorFill(surface.ptr(), nullptr, D3DCOLOR_ARGB(0, 0, 0, 0));

        if (kind == 1 && vig) {
          drawVignetteInto(device, surface.ptr(), views[e]);   // (08/12 fgfsr4-0812: under the head's panels)

          if (e == 0)
            g_vigOverlays++;
        }

        drawPanelsInto(device, surface.ptr(), views[e], head, kind);
      }
    }

    g_overlayMode = false;
    device->SetRenderTarget(0, targetWas.ptr());
    device->SetDepthStencilSurface(depthWas.ptr());
    device->SetViewport(&portWas);
    g_state->Apply();

    if (timer.begin != nullptr) {
      timer.end->Issue(D3DISSUE_END);
      timer.freq->Issue(D3DISSUE_END);
      timer.pending = true;
    }

    VrComposeOverlay info;
    bool ok = copied;
    VkFormat fmt = VK_FORMAT_UNDEFINED;

    for (uint32_t e = 0; e < VrEyeCount && ok; e++) {
      if (hasHead)  ok = ok && vkImageOf(set.head[e].ptr(), info.head[e], info.headLayout[e], fmt);
      if (hasOther) ok = ok && vkImageOf(set.other[e].ptr(), info.other[e], info.otherLayout[e], fmt);
    }

    {
      std::lock_guard<std::mutex> lock(g_ovMutex);
      g_afterCalls++;
      if (hasHead)  g_afterHead++;
      if (hasOther) g_afterOther++;

      if (!ok) {
        set.info = VrComposeOverlay();
        return -1;
      }

      info.format = fmt;
      info.width  = desc.Width;
      info.height = desc.Height;
      info.views  = views;
      info.serial = ++g_ovSerial;
      set.info = info;
    }

    if (!g_afterTold) {
      g_afterTold = true;
      Logger::info(str::format("VR: Frame Gen panels after: first frame: the eyes copied before our panels (the generator's picture), overlay set ", k,
        " drawn: on the head ", hasHead ? "yes" : "no", ", others / lasers ", hasOther ? "yes" : "no", " (VkFormat ", uint32_t(fmt), ")"));
    }

    world[0] = g_world[0].ptr();
    world[1] = g_world[1].ptr();
    return k;
  }


  bool vrComposeOverlayGet(int32_t set, VrComposeOverlay& out) {
    if (set < 0 || set >= OverlaySets)
      return false;

    std::lock_guard<std::mutex> lock(g_ovMutex);
    out = g_ov[set].info;
    return out.serial != 0;
  }


  void vrComposeAfterStatsTake(double& gpuMs, double& gpuMsMax, uint32_t& calls, uint32_t& headCalls, uint32_t& otherCalls) {
    std::lock_guard<std::mutex> lock(g_ovMutex);
    gpuMs = g_afterMsN ? g_afterMsSum / g_afterMsN : 0.0;
    gpuMsMax = g_afterMsMost;
    calls = g_afterCalls;
    headCalls = g_afterHead;
    otherCalls = g_afterOther;
    g_afterMsSum = g_afterMsMost = 0.0;
    g_afterMsN = g_afterCalls = g_afterHead = g_afterOther = 0;
  }

}
