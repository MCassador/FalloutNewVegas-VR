#include <algorithm>
#include <cmath>

#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_fsr2.h"
#include "vr_lens_mask.h"
#include "vr_scope.h"

namespace dxvk {

  bool g_vrLensMaskOn = false;

  namespace {

    struct MaskVertex {
      float    x, y, z, rhw;
      D3DCOLOR colour;
    };

    constexpr DWORD MaskFormat = D3DFVF_XYZRHW | D3DFVF_DIFFUSE;
    constexpr uint32_t NoEye = ~0u;

    bool                    g_enabled = true;
    bool                    g_debug   = false;
    std::vector<VrVector2>  g_meshes[2];
    uint32_t                g_eye     = NoEye;
    Com<IDirect3DStateBlock9> g_state;
    bool                    g_stateFailed = false;

    // The vertices placed for the target's size, kept while it stays
    std::vector<MaskVertex> g_placed[2];
    UINT                    g_placedWidth[2]  = { };
    UINT                    g_placedHeight[2] = { };

    // 05/11 (Quest through Virtual Desktop: one empty triangle, every pixel drawn, the corners no lens shows too): an ellipse
    // through the image, this many half-sides from its centre (1: touching the sides, 1.41: through the corners); what lies
    // outside is not drawn. 0: off
    float g_ellipse = 1.15f;

    std::vector<VrVector2> ownMesh() {
      constexpr uint32_t Steps = 96;
      std::vector<VrVector2> mesh;

      auto outer = [] (float c, float s) {
        // From the centre out along this way, to the image's side (half-sides)
        float scale = 1.0f / std::max(std::abs(c), std::abs(s));
        return VrVector2 { 0.5f + 0.5f * c * scale, 0.5f + 0.5f * s * scale };
      };

      auto inner = [] (float c, float s) {
        float x = std::clamp(c * g_ellipse, -1.0f, 1.0f), y = std::clamp(s * g_ellipse, -1.0f, 1.0f);
        return VrVector2 { 0.5f + 0.5f * x, 0.5f + 0.5f * y };
      };

      for (uint32_t i = 0; i < Steps; i++) {
        float a0 = 6.2831853f * float(i) / Steps, a1 = 6.2831853f * float(i + 1) / Steps;
        float c0 = std::cos(a0), s0 = std::sin(a0), c1 = std::cos(a1), s1 = std::sin(a1);
        VrVector2 in0 = inner(c0, s0), in1 = inner(c1, s1), out0 = outer(c0, s0), out1 = outer(c1, s1);

        for (const VrVector2& v : { in0, out0, out1, in0, out1, in1 })
          mesh.push_back(v);
      }

      return mesh;
    }

    uint32_t g_masks     = 0;
    uint32_t g_masksLogs = 0;

    void update() {
      // 19/11: not with FSR temporal (the eye drawn widened: the mask would not fall on the lens's edge)
      g_vrLensMaskOn = g_enabled && g_eye != NoEye && g_eye < 2 && !g_meshes[g_eye].empty() && !vrFsr2Wanted();
    }

    // The hidden share of the image, and how much of it is in its top half (the coordinates' orientation)
    double describe(const char* name, const std::vector<VrVector2>& mesh) {
      double area = 0.0, top = 0.0;

      for (size_t i = 0; i + 2 < mesh.size(); i += 3) {
        const VrVector2& a = mesh[i];
        const VrVector2& b = mesh[i + 1];
        const VrVector2& c = mesh[i + 2];
        double triangle = std::abs((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y)) * 0.5;
        area += triangle;

        if ((a.y + b.y + c.y) / 3.0f < 0.5f)
          top += triangle;
      }

      Logger::info(str::format("VR: Lens mask, ", name, " eye: ", mesh.size() / 3, " triangles, ", area * 100.0,
        " % of the image never seen (", area > 0.0 ? top / area * 100.0 : 0.0, " % of it in the top half)"));
      return area;
    }

  }


  // 02/12 (user: 'white borders on the sides'; the d44c screenshot: pale beige corners outside the lens): the masked corners keep the game's
  // clear colour (the Mojave haze); the runtime's turn of a repeated / late frame brings them into view. d3d9.vrLensMaskBlack: painted black
  bool g_black = false;

  void vrLensMaskBlack(bool black) {
    g_black = black;
    Logger::info(str::format("VR: Lens mask: the masked corners ", black ? "painted BLACK" : "left with the game's clear colour", " (d3d9.vrLensMaskBlack)"));
  }


  void vrLensMaskEllipse(float halfSides) {
    g_ellipse = halfSides;
  }


  void vrLensMaskConfigure(bool enabled, bool debug) {
    g_enabled = enabled;
    g_debug   = debug;
    update();
  }


  void vrLensMaskSetMeshes(const std::vector<VrVector2>& left, const std::vector<VrVector2>& right) {
    g_meshes[0] = left;
    g_meshes[1] = right;
    g_placedWidth[0] = g_placedWidth[1] = 0;

    if (!g_enabled) {
      Logger::info("VR: Lens mask off (d3d9.vrLensMask)");
      return;
    }

    if (left.empty() && right.empty()) {
      Logger::info("VR: Lens mask: the headset gives no hidden area, every pixel is drawn");
      return;
    }

    double hidden = describe("left", left) + describe("right", right);

    // 27/10: the Quest through SteamVR gives one empty triangle: nothing to mask, nothing drawn
    if (hidden < 0.005) {
      g_meshes[0].clear();
      g_meshes[1].clear();

      if (g_ellipse > 0.0f) {
        g_meshes[0] = ownMesh();
        g_meshes[1] = g_meshes[0];
        Logger::info(str::format("VR: Lens mask: the headset gives none; our own, an ellipse of ", g_ellipse, " (d3d9.vrLensMaskEllipse)"));
        describe("left, ours", g_meshes[0]);
      } else {
        Logger::info("VR: Lens mask: nothing hidden to mask, the mask is not drawn");
      }
    }

    update();
  }


  void vrLensMaskEye(uint32_t eye) {
    g_eye = eye;
    update();
  }


  void vrLensMaskAfterClear(IDirect3DDevice9* device) {
    if (!g_vrLensMaskOn || !device || g_stateFailed || vrScopeViewDrawing())
      return;

    // An eye's scene: the depth buffer and the target as big as the game's own image (not a shadow map, not a
    // smaller pass of its effects)
    Com<IDirect3DSurface9> depth, target, back;
    D3DSURFACE_DESC depthDesc = { }, targetDesc = { }, backDesc = { };

    if (FAILED(device->GetDepthStencilSurface(&depth)) || !depth || FAILED(depth->GetDesc(&depthDesc))
     || FAILED(device->GetRenderTarget(0, &target)) || !target || FAILED(target->GetDesc(&targetDesc))
     || FAILED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) || !back || FAILED(back->GetDesc(&backDesc)))
      return;

    UINT width = backDesc.Width, height = backDesc.Height;

    if (depthDesc.Width != width || depthDesc.Height != height || targetDesc.Width != width || targetDesc.Height != height)
      return;

    if (g_state == nullptr && FAILED(device->CreateStateBlock(D3DSBT_ALL, &g_state))) {
      g_stateFailed = true;
      Logger::warn("VR: Lens mask: no state block, the mask is off");
      return;
    }

    uint32_t eye = g_eye;
    std::vector<MaskVertex>& placed = g_placed[eye];

    if (g_placedWidth[eye] != width || g_placedHeight[eye] != height) {
      g_placedWidth[eye]  = width;
      g_placedHeight[eye] = height;
      placed.clear();

      for (const VrVector2& p : g_meshes[eye])
        placed.push_back({ p.x * float(width) - 0.5f, p.y * float(height) - 0.5f, 0.0f, 1.0f, g_debug ? D3DCOLOR_ARGB(255, 255, 0, 0) : D3DCOLOR_ARGB(255, 0, 0, 0) });
    }

    if (placed.size() < 3)
      return;

    g_state->Capture();

    D3DVIEWPORT9 viewport = { 0, 0, width, height, 0.0f, 1.0f };
    device->SetViewport(&viewport);
    device->SetVertexShader(nullptr);
    device->SetPixelShader(nullptr);
    device->SetFVF(MaskFormat);
    device->SetTexture(0, nullptr);

    // At the near plane in the depth buffer, nothing in the image (red to see it)
    device->SetRenderState(D3DRS_ZENABLE,           D3DZB_TRUE);
    device->SetRenderState(D3DRS_ZWRITEENABLE,      TRUE);
    device->SetRenderState(D3DRS_ZFUNC,             D3DCMP_ALWAYS);
    device->SetRenderState(D3DRS_STENCILENABLE,     FALSE);
    device->SetRenderState(D3DRS_ALPHATESTENABLE,   FALSE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE,  FALSE);
    device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    device->SetRenderState(D3DRS_FOGENABLE,         FALSE);
    device->SetRenderState(D3DRS_LIGHTING,          FALSE);
    device->SetRenderState(D3DRS_CULLMODE,          D3DCULL_NONE);
    device->SetRenderState(D3DRS_FILLMODE,          D3DFILL_SOLID);
    device->SetRenderState(D3DRS_CLIPPLANEENABLE,   0);
    device->SetRenderState(D3DRS_DEPTHBIAS,         0);
    device->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
    device->SetRenderState(D3DRS_COLORWRITEENABLE,  (g_debug || g_black)
      ? (D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA) : 0);
    device->SetTextureStageState(0, D3DTSS_COLOROP,   D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP,   D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(1, D3DTSS_COLOROP,   D3DTOP_DISABLE);

    device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(placed.size() / 3), placed.data(), sizeof(MaskVertex));
    g_state->Apply();

    if (++g_masks == 1 || (g_masks % 5000 == 0 && g_masksLogs < 20)) {
      g_masksLogs++;
      Logger::info(str::format("VR: Lens mask drawn ", g_masks, " times so far (", width, "x", height,
        g_debug ? ", in red: d3d9.vrLensMaskDebug)" : ")"));
    }
  }

}
