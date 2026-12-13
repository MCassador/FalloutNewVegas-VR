#include <algorithm>
#include <cstdint>
#include <cstring>

#include "../../util/util_likely.h"
#include "../../util/util_error.h"
#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_hdr_scrub.h"

namespace dxvk {

  // d3dcompiler_47's blob, as in vr_fsr.cpp
  struct ScrubShaderBlob : public IUnknown {
    virtual LPVOID STDMETHODCALLTYPE GetBufferPointer() = 0;
    virtual SIZE_T STDMETHODCALLTYPE GetBufferSize() = 0;
  };

  namespace {

    using CompileFn = HRESULT (WINAPI*)(LPCVOID source, SIZE_T size, LPCSTR name, const void* defines, void* include,
      LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, ScrubShaderBlob** code, ScrubShaderBlob** errors);

    constexpr float Highest = 32.0f;   // of a colour: above any sky or lamp of the scene

    bool g_enabled = true;
    bool g_failed = false;
    IDirect3DDevice9* g_device = nullptr;
    IDirect3DDevice9* g_madeFor = nullptr;
    Com<IDirect3DVertexShader9> g_vertex;
    Com<IDirect3DPixelShader9> g_pixel;
    Com<IDirect3DVertexDeclaration9> g_declaration;
    Com<IDirect3DStateBlock9> g_state;
    Com<IDirect3DTexture9> g_copy;
    Com<IDirect3DQuery9> g_query;
    bool g_queryOpen = false;
    D3DSURFACE_DESC g_copyDesc = { };
    uint32_t g_runs = 0, g_runsWith = 0;
    DWORD g_pixels = 0, g_pixelsMost = 0;
    bool g_logged = false;

    const char VertexSource[] = R"(
      float4 shift : register(c0);
      struct Out { float4 pos : POSITION; float2 uv : TEXCOORD0; };
      Out main(float2 p : POSITION) {
        Out o;
        o.pos = float4(p.x + shift.x, p.y + shift.y, 0.0, 1.0);
        o.uv  = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
        return o;
      }
    )";

    // A comparison with a colour not a number is false: both come out 0 for it. Only the wrong pixels are written
    const char PixelSource[] = R"(
      sampler2D scene : register(s0);
      float4 size : register(c0);   // the texel; z the highest
      float good(float3 c) {
        float3 low = c >= 0.0 ? 1.0 : 0.0;
        float3 high = c <= size.z ? 1.0 : 0.0;
        return low.r * low.g * low.b * high.r * high.g * high.b;
      }
      float4 main(float2 uv : TEXCOORD0) : COLOR {
        float4 c = tex2Dlod(scene, float4(uv, 0.0, 0.0));
        clip(0.5 - good(c.rgb));
        float3 sum = 0.0;
        float count = 0.0;
        for (int j = -1; j <= 1; j++) {
          for (int i = -1; i <= 1; i++) {
            float3 n = tex2Dlod(scene, float4(uv + float2(i, j) * size.xy, 0.0, 0.0)).rgb;
            if (good(n) > 0.5) {
              sum += n;
              count += 1.0;
            }
          }
        }
        // None good round it: the sun's disc is one, as high as may be; what is not a number, black
        float3 own = c.rgb >= 0.0 ? min(c.rgb, size.z) : 0.0;
        return float4(count > 0.0 ? sum / count : own, 1.0);
      }
    )";

    bool compile(const char* source, const char* target, Com<ScrubShaderBlob>& code) {
      static CompileFn compileFn = [] {
        HMODULE module = LoadLibraryA("d3dcompiler_47.dll");
        return module ? reinterpret_cast<CompileFn>(GetProcAddress(module, "D3DCompile")) : nullptr;
      }();

      if (!compileFn)
        return false;

      ScrubShaderBlob* blob = nullptr;
      ScrubShaderBlob* errors = nullptr;
      HRESULT hr = compileFn(source, std::strlen(source), "vr_hdr_scrub", nullptr, nullptr, "main", target, 1u << 15, 0, &blob, &errors);

      if (FAILED(hr) || !blob) {
        Logger::warn(str::format("VR: HDR scrub: a shader did not compile: ", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?"));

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

    bool prepare() {
      if (g_failed || !g_device)
        return false;

      if (g_madeFor == g_device && g_pixel != nullptr)
        return true;

      g_madeFor = g_device;
      Com<ScrubShaderBlob> vs, ps;
      static const D3DVERTEXELEMENT9 elements[] = {
        { 0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        D3DDECL_END(),
      };

      if (!compile(VertexSource, "vs_3_0", vs) || !compile(PixelSource, "ps_3_0", ps)
       || FAILED(g_device->CreateVertexShader(static_cast<const DWORD*>(vs->GetBufferPointer()), &g_vertex))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(ps->GetBufferPointer()), &g_pixel))
       || FAILED(g_device->CreateVertexDeclaration(elements, &g_declaration))
       || FAILED(g_device->CreateStateBlock(D3DSBT_ALL, &g_state))) {
        Logger::warn("VR: HDR scrub: could not be made, the scene stays as it is");
        g_failed = true;
        g_pixel = nullptr;
        return false;
      }

      g_device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &g_query);
      return true;
    }

  }


  void vrHdrScrubConfigure(bool enabled) {
    g_enabled = enabled;

    if (!enabled)
      Logger::info("VR: HDR scrub off (d3d9.vrHdrScrub)");
  }


  void vrHdrScrubSetDevice(IDirect3DDevice9* device) {
    g_device = device;
  }


  void vrHdrScrub() {
    if (!g_enabled || !prepare())
      return;

    Com<IDirect3DSurface9> target;
    D3DSURFACE_DESC desc = { };

    if (FAILED(g_device->GetRenderTarget(0, &target)) || !target || FAILED(target->GetDesc(&desc)))
      return;

    if (!g_logged) {
      g_logged = true;
      Logger::info(str::format("VR: HDR scrub: the scene's target ", desc.Width, "x", desc.Height, ", format ", uint32_t(desc.Format), ", multisample ", uint32_t(desc.MultiSampleType)));
    }

    // Only a target of floats can hold such colours
    if (desc.Format != D3DFMT_A16B16G16R16F && desc.Format != D3DFMT_A32B32G32R32F)
      return;

    if (g_copy == nullptr || g_copyDesc.Width != desc.Width || g_copyDesc.Height != desc.Height || g_copyDesc.Format != desc.Format) {
      g_copy = nullptr;

      if (FAILED(g_device->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT, &g_copy, nullptr))) {
        Logger::warn("VR: HDR scrub: no texture for its copy");
        g_failed = true;
        return;
      }

      g_copyDesc = desc;
    }

    Com<IDirect3DSurface9> copy;

    if (FAILED(g_copy->GetSurfaceLevel(0, &copy)) || FAILED(g_device->StretchRect(target.ptr(), nullptr, copy.ptr(), nullptr, D3DTEXF_NONE)))
      return;

    // How many it found: the answer of an earlier one, without waiting for it
    if (g_query != nullptr && g_queryOpen) {
      DWORD found = 0;

      if (g_query->GetData(&found, sizeof(found), 0) == S_OK) {
        g_queryOpen = false;
        g_pixels += found;
        g_pixelsMost = std::max(g_pixelsMost, found);
        g_runsWith += found ? 1 : 0;
      }
    }

    g_state->Capture();
    g_device->SetRenderState(D3DRS_ZENABLE, FALSE);
    g_device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    g_device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    g_device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    g_device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    g_device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    g_device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    g_device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    g_device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    g_device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
    g_device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    g_device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    g_device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    g_device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    g_device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    g_device->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    g_device->SetVertexDeclaration(g_declaration.ptr());
    g_device->SetVertexShader(g_vertex.ptr());
    g_device->SetPixelShader(g_pixel.ptr());
    g_device->SetTexture(0, g_copy.ptr());
    D3DVIEWPORT9 viewport = { 0, 0, desc.Width, desc.Height, 0.0f, 1.0f };
    g_device->SetViewport(&viewport);
    const float shift[4] = { -1.0f / float(desc.Width), 1.0f / float(desc.Height), 0.0f, 0.0f };
    const float size[4]  = { 1.0f / float(desc.Width), 1.0f / float(desc.Height), Highest, 0.0f };
    g_device->SetVertexShaderConstantF(0, shift, 1);
    g_device->SetPixelShaderConstantF(0, size, 1);

    bool asking = g_query != nullptr && !g_queryOpen;

    if (asking)
      g_query->Issue(D3DISSUE_BEGIN);

    static const float quad[] = { -1.0f, 1.0f, 1.0f, 1.0f, -1.0f, -1.0f, 1.0f, -1.0f };
    g_device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, 2 * sizeof(float));

    if (asking) {
      g_query->Issue(D3DISSUE_END);
      g_queryOpen = true;
    }

    g_device->SetTexture(0, nullptr);
    g_state->Apply();

    if (++g_runs >= 1800) {
      Logger::info(str::format("VR: HDR scrub over ", g_runs, " eyes: ", g_runsWith, " had wrong pixels, ", g_pixels, " in all, ", g_pixelsMost, " at most in one"));
      g_runs = g_runsWith = 0;
      g_pixels = g_pixelsMost = 0;
    }
  }

}
