#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>

#include "vr_fsr.h"
#include "vr_fsr2.h"   // 04/12 g: vrFsr2Wanted (the vignette not drawn on that path)
#include "vr_panel_compose.h"   // 08/12 (fgfsr4-0812): vrComposeVignetteDefer / vrComposeVignetteNote
#include "vr_own_tank.h"        // 08/12 (marks1649-0812): vrOwnTankSeatedNow
#include "vr_scope.h"           // 08/12 (marks1649-0812): vrScopeSighting / vrScopePanelActive / vrScopeBinocularActive
#include "vr_warthog_diag.h"    // 08/12 (marks1649-0812): vrWarthogTurretSightOn

#include "../../util/util_likely.h"
#include "../../util/util_error.h"
#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

// 19/11: SMAA 1x (iryoku/smaa, MIT: smaa/LICENSE-SMAA.txt) before FSR 1: its shader text and its two lookup textures
#include "smaa/smaa_hlsl.h"
#include "smaa/smaa_passes.h"
#include "smaa/AreaTex.h"
#include "smaa/SearchTex.h"

namespace dxvk {

  // d3dcompiler_47's blob (ID3D10Blob: IUnknown, then these two). 27/10: outside the anonymous namespace: there, GCC
  // saw no class implementing it and called its pure methods (address 0) instead of the blob's own
  struct ShaderBlob : public IUnknown {
    virtual LPVOID STDMETHODCALLTYPE GetBufferPointer() = 0;
    virtual SIZE_T STDMETHODCALLTYPE GetBufferSize() = 0;
  };

  namespace {

    // d3dcompiler_47's D3DCompile

    using CompileFn = HRESULT (WINAPI*)(LPCVOID source, SIZE_T size, LPCSTR name, const void* defines, void* include,
      LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, ShaderBlob** code, ShaderBlob** errors);

    constexpr UINT CompileOptimise = 1u << 15;  // D3DCOMPILE_OPTIMIZATION_LEVEL3

    // A quad over the target; c0 the half-pixel shift of the target (-1 / width, 1 / height)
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

    // The enlargement: 4 x 4 Lanczos-2, clamped to the nearest four texels (no ringing); c0 the source's size and its
    // texel
    const char UpscaleSource[] = R"(
      sampler2D source : register(s0);
      float4 size : register(c0);
      float lanczos2(float x) {
        x = max(abs(x), 1e-4);
        float px = 3.14159265 * x;
        return x < 2.0 ? 2.0 * sin(px) * sin(px * 0.5) / (px * px) : 0.0;
      }
      float4 main(float2 uv : TEXCOORD0) : COLOR {
        float2 p    = uv * size.xy - 0.5;
        float2 f    = frac(p);
        float2 base = (floor(p) + 0.5) * size.zw;
        float3 sum = 0.0, lo = 1.0, hi = 0.0;
        float weights = 0.0;
        [unroll] for (int j = -1; j <= 2; j++) {
          [unroll] for (int i = -1; i <= 2; i++) {
            float3 c = tex2Dlod(source, float4(base + float2(i, j) * size.zw, 0.0, 0.0)).rgb;
            float w = lanczos2(float(i) - f.x) * lanczos2(float(j) - f.y);
            sum += c * w;
            weights += w;
            if (i >= 0 && i <= 1 && j >= 0 && j <= 1) {
              lo = min(lo, c);
              hi = max(hi, c);
            }
          }
        }
        return float4(clamp(sum / weights, lo, hi), 1.0);
      }
    )";

    // FSR 1's RCAS on the enlarged image; c0 its size and texel, c1.x the sharpness (OptiScaler's: 1 FSR 1's most),
    // c1.y the contrast (the sharpening times 1 + contrast x the neighbourhood's contrast, within 0 and 1)
    const char SharpenSource[] = R"(
      sampler2D source : register(s0);
      float4 size : register(c0);
      float4 sharpness : register(c1);
      float4 vig : register(c2);
      float4 eyeTan : register(c3);
      float4 rest : register(c4);
      float4 blink : register(c5);
      float4 thermal : register(c6);
      float4 markColour : register(c7);    // 05/12: the green marks' colour (the HUD's), thermal mode 3
      sampler2D heatMask : register(s1);   // 04/12 later: this eye's warm bodies (vr_thermal_heat.cpp), when c6.w is 1
      // 04/12 (user: New Vegas Drivables' thermal view in our Vertibird; d3d9.vrVertibirdThermal): c6.x the mode (0 off, 1 white hot, 2 black hot, 3 green marks),
      // c6.y seconds (the grain's seed), c6.z the grain's share. The sensor curve, the two palettes, the grain, the scan lines and the lens falloff
      // are ported from New Vegas Drivables' shaders\NewVegasDrivables\Thermal.fx and ThermalPalette.hlsl:
      //   New Vegas Drivables (Nexus Mods 100007), by its author 'Into The Rough' (the ESM's author field), 2026; GNU GPL v3
      //   (docs\licenses\New Vegas Drivables.txt); FNVVR is GPL-3 since 04/12 (COPYING, LICENCA-FNVVR.md).
      // Changed for VR: no heat mask (its HeatTex, the game's V.A.T.S. highlight target, is not captured here: HeatAvailable 0), the grain
      // weaker, the scan lines a fixed 600 over the picture (not one per 2 pixels of a 3000-pixel eye), the falloff round this eye's
      // straight-ahead line (its tangents, c3) so both eyes agree
      float thermalHash(float2 p) { return frac(sin(dot(p, float2(12.9898, 78.233))) * 43758.5453); }
      float3 thermalView(float3 c, float2 uv) {
        if (thermal.x < 0.5)
          return c;
        float lum = dot(c, float3(0.299, 0.587, 0.114));
        float v = saturate((lum - 0.04) / 0.62);
        v = pow(v, 1.3);
        // 04/12 later (user: "people and creatures must glow"): the warm bodies' mask (c6.w 1), its wide soft 5 x 5 bloom (the mod's
        // heatGlow: 3 of its 1080-line pixels apart, the same share of the picture here) and the mod's ThermalLevel, both palettes
        float body = 0.0, glow = 0.0;
        [branch] if (thermal.w > 0.5) {
          body = saturate(tex2Dlod(heatMask, float4(uv, 0.0, 0.0)).r * 3.0);
          float2 px = float2(size.y / size.x, 1.0) * (3.0 / 1080.0);
          float g = 0.0;
          [unroll] for (int y = -2; y <= 2; y++)
            [unroll] for (int x = -2; x <= 2; x++)
              g += tex2Dlod(heatMask, float4(uv + float2(x, y) * px, 0.0, 0.0)).r;
          glow = saturate(g / 25.0);
        }
        // 05/12 (user: "the mod's NIGHT VISION that marks NPCs or cars in GREEN"): mode 3, the look New Vegas Drivables' thermal view has
        // in the user's game (its Thermal.fx not made, 'post pass palette fallback'; PROVED from its DLL, its log and its ESM): its image
        // space modifier DrvThermalIS (saturation 0, a cool tint 0.55 0.65 0.8 at 0.3) over the game's own V.A.T.S. highlight, which paints
        // the listed actors and vehicles in the HUD's colour (c7, green in the user's game); here the same mask, pulsing a little
        if (thermal.x > 2.5) {
          float n = saturate(lum * 1.35);
          float3 base = n * float3(0.86, 0.92, 1.0);
          float mark = body * (0.8 + 0.2 * sin(thermal.y * 4.712389));
          float halo = saturate(glow * 1.6 - body);
          float3 col = lerp(base, markColour.rgb * (0.65 + 0.35 * n), mark * 0.85) + markColour.rgb * halo * 0.3;
          col += (thermalHash(uv * size.xy + thermal.y * 37.0) - 0.5) * thermal.z * 0.5;
          return saturate(col);
        }
        if (thermal.x > 1.5) {
          float background = 0.58 - 0.24 * v;
          float halo = min(background, 0.58 - 0.56 * glow);
          v = halo + (0.015 - halo) * body;
        } else {
          float background = max(v, glow * 0.75);
          v = background + (1.0 - background) * body;
        }
        v += (thermalHash(uv * size.xy + thermal.y * 37.0) - 0.5) * thermal.z;
        v *= 0.97 + 0.03 * sin(uv.y * 600.0 * 3.14159);
        float2 t = float2(lerp(eyeTan.x, eyeTan.y, uv.x), lerp(eyeTan.z, eyeTan.w, uv.y));
        v *= 1.0 - dot(t, t) * 0.18;
        return saturate(v) * float3(0.93, 0.97, 1.0);
      }
      float3 at(float2 uv) { return tex2Dlod(source, float4(uv, 0.0, 0.0)).rgb; }
      // 03/12: the rest frame (c3 the eye image's edges as tangents left, right, top, bottom; c4.x its opacity, c4.yz its half width / height
      // as tangents, c4.w this eye's shift of its centre (the frame 1.5 m away): a thin light rounded rectangle and two short level ticks
      float3 restFrame(float3 c, float2 uv) {
        float2 t = float2(lerp(eyeTan.x, eyeTan.y, uv.x), lerp(eyeTan.z, eyeTan.w, uv.y)) - float2(rest.w, 0.0);
        float r = 0.10;
        float2 q = abs(t) - (rest.yz - r);
        float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
        float fw = max(fwidth(d), 1e-5);
        float edgeLine = 1.0 - smoothstep(0.004, 0.004 + 1.5 * fw, abs(d));
        float tick = (1.0 - smoothstep(0.003, 0.003 + 1.5 * fw, abs(t.y))) * step(rest.y - 0.09, abs(t.x)) * step(abs(t.x), rest.y);
        float halo = (1.0 - smoothstep(0.004, 0.016, abs(d))) * (1.0 - edgeLine);
        c *= 1.0 - 0.35 * rest.x * halo;
        return lerp(c, float3(0.82, 0.84, 0.86), rest.x * max(edgeLine, tick));
      }
      float4 main(float2 uv : TEXCOORD0) : COLOR {
        float2 t = size.zw;
        float3 b = at(uv + float2(0.0, -t.y));
        float3 d = at(uv + float2(-t.x, 0.0));
        float3 e = at(uv);
        float3 f = at(uv + float2(t.x, 0.0));
        float3 h = at(uv + float2(0.0, t.y));
        float3 mn4 = min(min(b, d), min(f, h));
        float3 mx4 = max(max(b, d), max(f, h));
        float3 hitMin = mn4 / (4.0 * mx4 + 1e-5);
        float3 hitMax = (1.0 - mx4) / (4.0 * mn4 - 4.0 - 1e-5);
        float3 lobes = max(-hitMin, hitMax);
        float3 spread = mx4 - mn4;
        float local = max(spread.r, max(spread.g, spread.b));
        float amount = sharpness.x * saturate(1.0 + sharpness.y * local);
        float lobe = max(-0.1875, min(max(lobes.r, max(lobes.g, lobes.b)), 0.0)) * amount;
        float3 c = saturate((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0));
        // 27/10: cooler (c1.z, the yellow out, the brightness kept) and more saturated (c1.w)
        float3 luma = float3(0.299, 0.587, 0.114);
        float before = dot(c, luma);
        c *= float3(1.0 - 0.05 * sharpness.z, 1.0 - 0.012 * sharpness.z, 1.0 + 0.10 * sharpness.z);
        c *= before / max(dot(c, luma), 1e-4);
        float l = dot(c, luma);
        c = l + (c - l) * sharpness.w;
        c = thermalView(c, uv);   // 04/12: the Vertibird's thermal view
        // 30/11: the turning vignette; 04/12 g (user: "the darkening does NOTHING"): a tunnel round this eye's straight-ahead line (c3 the
        // image's edges as tangents): c2.x its opacity, c2.y / c2.z the angles (radians) it starts / is black at
        {
          float2 vt = float2(lerp(eyeTan.x, eyeTan.y, uv.x), lerp(eyeTan.z, eyeTan.w, uv.y));
          c *= 1.0 - vig.x * smoothstep(vig.y, vig.z, atan(length(vt)));
        }
        c = restFrame(c, uv);
        c *= 1.0 - blink.x;   // 04/12: the reposition camera's blink
        return float4(saturate(c), 1.0);
      }
    )";

    // 18/11: AMD FidelityFX CAS (Contrast Adaptive Sharpening), its non-scaling filter ported to a ps_3_0 pass in place of
    // RCAS. c0 the size and texel, c1.x the strength (0-1), c1.zw the colour as in RCAS's pass.
    //   Copyright (c) 2020 Advanced Micro Devices, Inc. All rights reserved.
    //   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
    //   documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
    //   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
    //   persons to whom the Software is furnished to do so, subject to the following conditions: The above copyright notice
    //   and this permission notice shall be included in all copies or substantial portions of the Software.
    //   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
    //   WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
    //   COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
    //   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
    const char CasSource[] = R"(
      sampler2D source : register(s0);
      float4 size : register(c0);
      float4 sharpness : register(c1);
      float4 vig : register(c2);
      float4 eyeTan : register(c3);
      float4 rest : register(c4);
      float4 blink : register(c5);
      float4 thermal : register(c6);
      float4 markColour : register(c7);    // 05/12: the green marks' colour (the HUD's), thermal mode 3
      sampler2D heatMask : register(s1);   // 04/12 later: this eye's warm bodies (vr_thermal_heat.cpp), when c6.w is 1
      // 04/12 (user: New Vegas Drivables' thermal view in our Vertibird; d3d9.vrVertibirdThermal): c6.x the mode (0 off, 1 white hot, 2 black hot, 3 green marks),
      // c6.y seconds (the grain's seed), c6.z the grain's share. The sensor curve, the two palettes, the grain, the scan lines and the lens falloff
      // are ported from New Vegas Drivables' shaders\NewVegasDrivables\Thermal.fx and ThermalPalette.hlsl:
      //   New Vegas Drivables (Nexus Mods 100007), by its author 'Into The Rough' (the ESM's author field), 2026; GNU GPL v3
      //   (docs\licenses\New Vegas Drivables.txt); FNVVR is GPL-3 since 04/12 (COPYING, LICENCA-FNVVR.md).
      // Changed for VR: no heat mask (its HeatTex, the game's V.A.T.S. highlight target, is not captured here: HeatAvailable 0), the grain
      // weaker, the scan lines a fixed 600 over the picture (not one per 2 pixels of a 3000-pixel eye), the falloff round this eye's
      // straight-ahead line (its tangents, c3) so both eyes agree
      float thermalHash(float2 p) { return frac(sin(dot(p, float2(12.9898, 78.233))) * 43758.5453); }
      float3 thermalView(float3 c, float2 uv) {
        if (thermal.x < 0.5)
          return c;
        float lum = dot(c, float3(0.299, 0.587, 0.114));
        float v = saturate((lum - 0.04) / 0.62);
        v = pow(v, 1.3);
        // 04/12 later (user: "people and creatures must glow"): the warm bodies' mask (c6.w 1), its wide soft 5 x 5 bloom (the mod's
        // heatGlow: 3 of its 1080-line pixels apart, the same share of the picture here) and the mod's ThermalLevel, both palettes
        float body = 0.0, glow = 0.0;
        [branch] if (thermal.w > 0.5) {
          body = saturate(tex2Dlod(heatMask, float4(uv, 0.0, 0.0)).r * 3.0);
          float2 px = float2(size.y / size.x, 1.0) * (3.0 / 1080.0);
          float g = 0.0;
          [unroll] for (int y = -2; y <= 2; y++)
            [unroll] for (int x = -2; x <= 2; x++)
              g += tex2Dlod(heatMask, float4(uv + float2(x, y) * px, 0.0, 0.0)).r;
          glow = saturate(g / 25.0);
        }
        // 05/12 (user: "the mod's NIGHT VISION that marks NPCs or cars in GREEN"): mode 3, the look New Vegas Drivables' thermal view has
        // in the user's game (its Thermal.fx not made, 'post pass palette fallback'; PROVED from its DLL, its log and its ESM): its image
        // space modifier DrvThermalIS (saturation 0, a cool tint 0.55 0.65 0.8 at 0.3) over the game's own V.A.T.S. highlight, which paints
        // the listed actors and vehicles in the HUD's colour (c7, green in the user's game); here the same mask, pulsing a little
        if (thermal.x > 2.5) {
          float n = saturate(lum * 1.35);
          float3 base = n * float3(0.86, 0.92, 1.0);
          float mark = body * (0.8 + 0.2 * sin(thermal.y * 4.712389));
          float halo = saturate(glow * 1.6 - body);
          float3 col = lerp(base, markColour.rgb * (0.65 + 0.35 * n), mark * 0.85) + markColour.rgb * halo * 0.3;
          col += (thermalHash(uv * size.xy + thermal.y * 37.0) - 0.5) * thermal.z * 0.5;
          return saturate(col);
        }
        if (thermal.x > 1.5) {
          float background = 0.58 - 0.24 * v;
          float halo = min(background, 0.58 - 0.56 * glow);
          v = halo + (0.015 - halo) * body;
        } else {
          float background = max(v, glow * 0.75);
          v = background + (1.0 - background) * body;
        }
        v += (thermalHash(uv * size.xy + thermal.y * 37.0) - 0.5) * thermal.z;
        v *= 0.97 + 0.03 * sin(uv.y * 600.0 * 3.14159);
        float2 t = float2(lerp(eyeTan.x, eyeTan.y, uv.x), lerp(eyeTan.z, eyeTan.w, uv.y));
        v *= 1.0 - dot(t, t) * 0.18;
        return saturate(v) * float3(0.93, 0.97, 1.0);
      }
      float3 at(float2 uv) { return tex2Dlod(source, float4(uv, 0.0, 0.0)).rgb; }
      // 03/12: the rest frame (c3 the eye image's edges as tangents left, right, top, bottom; c4.x its opacity, c4.yz its half width / height
      // as tangents, c4.w this eye's shift of its centre (the frame 1.5 m away): a thin light rounded rectangle and two short level ticks
      float3 restFrame(float3 c, float2 uv) {
        float2 t = float2(lerp(eyeTan.x, eyeTan.y, uv.x), lerp(eyeTan.z, eyeTan.w, uv.y)) - float2(rest.w, 0.0);
        float r = 0.10;
        float2 q = abs(t) - (rest.yz - r);
        float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
        float fw = max(fwidth(d), 1e-5);
        float edgeLine = 1.0 - smoothstep(0.004, 0.004 + 1.5 * fw, abs(d));
        float tick = (1.0 - smoothstep(0.003, 0.003 + 1.5 * fw, abs(t.y))) * step(rest.y - 0.09, abs(t.x)) * step(abs(t.x), rest.y);
        float halo = (1.0 - smoothstep(0.004, 0.016, abs(d))) * (1.0 - edgeLine);
        c *= 1.0 - 0.35 * rest.x * halo;
        return lerp(c, float3(0.82, 0.84, 0.86), rest.x * max(edgeLine, tick));
      }
      float4 main(float2 uv : TEXCOORD0) : COLOR {
        float2 t = size.zw;
        float3 a = at(uv + float2(-t.x, -t.y));
        float3 b = at(uv + float2( 0.0, -t.y));
        float3 c = at(uv + float2( t.x, -t.y));
        float3 d = at(uv + float2(-t.x,  0.0));
        float3 e = at(uv);
        float3 f = at(uv + float2( t.x,  0.0));
        float3 g = at(uv + float2(-t.x,  t.y));
        float3 h = at(uv + float2( 0.0,  t.y));
        float3 i = at(uv + float2( t.x,  t.y));
        float3 mn = min(min(min(d, e), min(f, b)), h);
        float3 mn2 = min(mn, min(min(a, c), min(g, i)));
        mn += mn2;
        float3 mx = max(max(max(d, e), max(f, b)), h);
        float3 mx2 = max(mx, max(max(a, c), max(g, i)));
        mx += mx2;
        float3 amp = sqrt(saturate(min(mn, 2.0 - mx) / max(mx, 1e-5)));
        float peak = -1.0 / lerp(8.0, 5.0, saturate(sharpness.x));
        float3 w = amp * peak;
        float3 col = saturate((b * w + d * w + f * w + h * w + e) / (1.0 + 4.0 * w));
        float3 luma = float3(0.299, 0.587, 0.114);
        float before = dot(col, luma);
        col *= float3(1.0 - 0.05 * sharpness.z, 1.0 - 0.012 * sharpness.z, 1.0 + 0.10 * sharpness.z);
        col *= before / max(dot(col, luma), 1e-4);
        float l = dot(col, luma);
        col = l + (col - l) * sharpness.w;
        col = thermalView(col, uv);   // 04/12: the Vertibird's thermal view
        // 30/11: the turning vignette; 04/12 g (user: "the darkening does NOTHING"): a tunnel round this eye's straight-ahead line (c3 the
        // image's edges as tangents): c2.x its opacity, c2.y / c2.z the angles (radians) it starts / is black at
        {
          float2 vt = float2(lerp(eyeTan.x, eyeTan.y, uv.x), lerp(eyeTan.z, eyeTan.w, uv.y));
          col *= 1.0 - vig.x * smoothstep(vig.y, vig.z, atan(length(vt)));
        }
        col = restFrame(col, uv);
        col *= 1.0 - blink.x;   // 04/12: the reposition camera's blink
        return float4(saturate(col), 1.0);
      }
    )";

    // 30/11: the turning vignette (vrFsrSetVignette)
    float g_vignette = 0.0f;
    std::chrono::steady_clock::time_point g_vignetteAt = std::chrono::steady_clock::now();

    float vignetteNow() {
      return std::chrono::duration<float>(std::chrono::steady_clock::now() - g_vignetteAt).count() < 0.25f ? g_vignette : 0.0f;
    }

    // 04/12 g (user: "the vignette does nothing"): the proof it reaches the images the headset gets: FSR 1's final pass is the eye image
    // submitted (also shown again in a repeated slot), so the eye images drawn here with it over 0.2 are counted ('VR: Vignette:' every 5 s)
    struct VigCount {
      uint64_t images = 0, over = 0, notDrawn = 0;
      float    most = 0.0f;
      std::chrono::steady_clock::time_point at = std::chrono::steady_clock::now();
      bool     any = false;
    } g_vigCount;

    void vignetteCountLog() {
      auto now = std::chrono::steady_clock::now();
      float t = std::chrono::duration<float>(now - g_vigCount.at).count();

      if (t < 5.0f)
        return;

      if (g_vigCount.any) {
        float most = g_vigCount.most;
        Logger::info(str::format("VR: Vignette: over ", t, " s ", g_vigCount.images, " eye images drawn by FSR 1's final pass (the ones submitted), ",
          g_vigCount.over, " of them with the tunnel over 0.2 (most ", most, ": clear to ", 22.0f + 28.0f * (1.0f - most), " deg, black past ",
          37.0f + 28.0f * (1.0f - most), " deg from the eye's middle); asked over 0.2 ", g_vigCount.notDrawn, " times while FSR 1 did not draw the eyes",
          " (FSR temporal on, or FSR off / failed: no vignette then)"));
      }

      g_vigCount = VigCount();
      g_vigCount.at = now;
    }

    // 03/12 (user: vehicle third person sickness; vr_ride_comfort.cpp): the rest frame's opacity, asked every frame (0 after 0.25 s unasked)
    float g_restFrame = 0.0f;
    std::chrono::steady_clock::time_point g_restFrameAt = std::chrono::steady_clock::now();
    uint64_t g_restFrameDrawn = 0;

    float restFrameNow() {
      return std::chrono::duration<float>(std::chrono::steady_clock::now() - g_restFrameAt).count() < 0.25f ? g_restFrame : 0.0f;
    }

    // 04/12: the reposition camera's blink (vrFsrSetBlink)
    float g_blink = 0.0f;
    std::chrono::steady_clock::time_point g_blinkAt = std::chrono::steady_clock::now();

    // 04/12: the Vertibird's thermal view (vrFsrSetThermal): 0 off, 1 white hot, 2 black hot, 3 (05/12) green marks; asked every frame, off 0.25 s after the last ask
    uint32_t g_thermal = 0;
    float    g_thermalSeconds = 0.0f;
    uint64_t g_thermalDrawn = 0;
    std::chrono::steady_clock::time_point g_thermalAt = std::chrono::steady_clock::now();

    IDirect3DTexture9* g_thermalHeat = nullptr;   // 04/12 later: this eye's warm bodies (vrFsrSetThermalHeat, before its upscale)
    uint64_t g_thermalHeatDrawn = 0;

    uint32_t thermalNow() {
      return std::chrono::duration<float>(std::chrono::steady_clock::now() - g_thermalAt).count() < 0.25f ? g_thermal : 0u;
    }

    float blinkNow() {
      return std::chrono::duration<float>(std::chrono::steady_clock::now() - g_blinkAt).count() < 0.25f ? g_blink : 0.0f;
    }

    // 03/12: the eye about to be enlarged (vrFsrSetEyeFov), for the rest frame
    uint32_t g_fovEyeForRest = 0;
    bool     g_fovEyeKnownForRest = false;
    float    g_fovLForRest = -1.0f, g_fovRForRest = 1.0f, g_fovTForRest = 1.0f, g_fovBForRest = -1.0f;

    uint32_t g_sharpenMode = 1;
    float    g_casStrength = 0.5f;

    bool  g_enabled   = true;
    float g_sharpness = 1.0f;
    float g_contrast  = 0.0f;
    float g_cool      = 0.0f;
    float g_saturate  = 1.0f;
    bool  g_failed    = false;
    bool  g_logged    = false;

    IDirect3DDevice9*                    g_device = nullptr;
    Com<IDirect3DVertexShader9>          g_vertex;
    Com<IDirect3DPixelShader9>           g_upscale;
    Com<IDirect3DPixelShader9>           g_sharpen;
    Com<IDirect3DPixelShader9>           g_cas;
    Com<IDirect3DVertexDeclaration9>     g_declaration;
    Com<IDirect3DStateBlock9>            g_state;
    Com<IDirect3DTexture9>               g_sourceCopy;
    Com<IDirect3DTexture9>               g_enlarged;
    D3DSURFACE_DESC                      g_sourceDesc = { };
    D3DSURFACE_DESC                      g_enlargedDesc = { };

    bool compileEntry(const char* source, const char* entry, const char* target, Com<ShaderBlob>& code);

    bool compile(const char* source, const char* target, Com<ShaderBlob>& code) {
      return compileEntry(source, "main", target, code);
    }

    bool compileEntry(const char* source, const char* entry, const char* target, Com<ShaderBlob>& code) {
      static CompileFn compileFn = [] {
        HMODULE module = LoadLibraryA("d3dcompiler_47.dll");
        return module ? reinterpret_cast<CompileFn>(GetProcAddress(module, "D3DCompile")) : nullptr;
      }();

      if (!compileFn) {
        Logger::warn("VR: FSR: d3dcompiler_47.dll not found, the eyes are enlarged the plain way");
        return false;
      }

      ShaderBlob* blob = nullptr;
      ShaderBlob* errors = nullptr;
      HRESULT hr = compileFn(source, std::strlen(source), "vr_fsr", nullptr, nullptr, entry, target,
        CompileOptimise, 0, &blob, &errors);

      if (errors) {
        if (FAILED(hr))
          Logger::warn(str::format("VR: FSR: ", target, " shader: ", static_cast<const char*>(errors->GetBufferPointer())));

        errors->Release();
      }

      if (FAILED(hr) || !blob)
        return false;

      code = blob;
      blob->Release();
      return true;
    }

    bool prepare(IDirect3DDevice9* device) {
      if (g_device == device && g_sharpen != nullptr)
        return true;

      g_device = device;
      Com<ShaderBlob> vs, up, sharp, cas;
      Logger::info("VR: FSR: compiling its shaders");

      if (!compile(VertexSource, "vs_3_0", vs) || !compile(UpscaleSource, "ps_3_0", up) || !compile(SharpenSource, "ps_3_0", sharp))
        return false;

      // 18/11: AMD CAS on its own: if it cannot be made, CAS falls back to RCAS (FSR keeps working)
      g_cas = nullptr;
      if (!compile(CasSource, "ps_3_0", cas) || FAILED(device->CreatePixelShader(static_cast<const DWORD*>(cas->GetBufferPointer()), &g_cas))) {
        g_cas = nullptr;
        Logger::warn("VR: Sharpening: AMD CAS could not be made, RCAS is used in its place");
      }

      Logger::info("VR: FSR: shaders compiled, made on the device");
      static const D3DVERTEXELEMENT9 elements[] = {
        { 0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        D3DDECL_END(),
      };

      return SUCCEEDED(device->CreateVertexShader(static_cast<const DWORD*>(vs->GetBufferPointer()), &g_vertex))
          && SUCCEEDED(device->CreatePixelShader(static_cast<const DWORD*>(up->GetBufferPointer()), &g_upscale))
          && SUCCEEDED(device->CreatePixelShader(static_cast<const DWORD*>(sharp->GetBufferPointer()), &g_sharpen))
          && SUCCEEDED(device->CreateVertexDeclaration(elements, &g_declaration))
          && SUCCEEDED(device->CreateStateBlock(D3DSBT_ALL, &g_state));
    }

    // A render target texture of this size and format, made again when they change
    bool target(IDirect3DDevice9* device, Com<IDirect3DTexture9>& texture, D3DSURFACE_DESC& made, UINT width, UINT height,
        D3DFORMAT format) {
      if (texture != nullptr && made.Width == width && made.Height == height && made.Format == format)
        return true;

      texture = nullptr;

      if (FAILED(device->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, format, D3DPOOL_DEFAULT, &texture, nullptr))
       && FAILED(device->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, format = D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
            &texture, nullptr)))
        return false;

      made = { };
      made.Width  = width;
      made.Height = height;
      made.Format = format;
      return true;
    }

    // 01/12 (Fov Render): the scissor of the next passes (SetRenderTarget resets the scissor rectangle to the whole target, so it is set after it)
    const RECT* g_passScissor = nullptr;

    void pass(IDirect3DDevice9* device, IDirect3DSurface9* into, UINT width, UINT height, IDirect3DTexture9* from,
        UINT fromWidth, UINT fromHeight, IDirect3DPixelShader9* shader, float amount) {
      device->SetRenderTarget(0, into);

      D3DVIEWPORT9 viewport = { 0, 0, width, height, 0.0f, 1.0f };
      device->SetViewport(&viewport);

      if (g_passScissor)
        device->SetScissorRect(g_passScissor);

      const float shift[4] = { -1.0f / float(width), 1.0f / float(height), 0.0f, 0.0f };
      const float size[4]  = { float(fromWidth), float(fromHeight), 1.0f / float(fromWidth), 1.0f / float(fromHeight) };
      const float sharp[4] = { amount, g_contrast, g_cool, g_saturate };
      device->SetVertexShaderConstantF(0, shift, 1);
      device->SetPixelShaderConstantF(0, size, 1);
      device->SetPixelShaderConstantF(1, sharp, 1);
      // 04/12 g (user: "the darkening (vignette) does NOTHING"; the 2044 logs: 'most 0.5' was 50 % darkness only at the image's very border
      // (0.42 to 1.05 of its half width), outside what the lenses show well): the strength s (0..1) now the tunnel's size: clear to 22 + 28 x
      // (1 - s) degrees from this eye's straight-ahead line, BLACK 15 degrees further (s 1: ~65 % of the field darkened, 0.7: ~45 %, 0.5: ~30 %),
      // its opacity full from s 0.2 (no ring at the field's edge as it fades)
      {
        float s = vignetteNow();
        float inner = (22.0f + 28.0f * (1.0f - s)) * 0.0174532925f;
        float opacity = std::clamp(s * 5.0f, 0.0f, 1.0f);

        // 08/12 (fgfsr4-0812, d3d9.vrFrameGenVignetteAfter): with the frame gen's panels-after copy the tunnel is left to vr_panel_compose
        // (drawn over the real eyes after that copy and into each generated pair's head overlay: never moved with the world)
        if (opacity > 0.0f && vrComposeVignetteDefer()) {
          vrComposeVignetteNote(opacity, inner, inner + 15.0f * 0.0174532925f);
          opacity = 0.0f;
        }

        const float vig[4] = { opacity, inner, inner + 15.0f * 0.0174532925f, float(width) / float(std::max<UINT>(height, 1)) };
        device->SetPixelShaderConstantF(2, vig, 1);
      }
      // 03/12: the rest frame (vrFsrSetRestFrame): 70 x 56 degrees, 1.5 m away (this eye's centre shifted by half of 64 mm over 1.5 m)
      {
        float a = restFrameNow();
        const float tangents[4] = { g_fovEyeKnownForRest ? g_fovLForRest : -1.0f, g_fovEyeKnownForRest ? g_fovRForRest : 1.0f,
                                    g_fovEyeKnownForRest ? g_fovTForRest : 1.0f, g_fovEyeKnownForRest ? g_fovBForRest : -1.0f };
        const float rest[4] = { a, 0.70f, 0.53f, g_fovEyeKnownForRest ? (g_fovEyeForRest == 0 ? 0.0213f : -0.0213f) : 0.0f };
        device->SetPixelShaderConstantF(3, tangents, 1);
        device->SetPixelShaderConstantF(4, rest, 1);
        const float blink[4] = { blinkNow(), 0.0f, 0.0f, 0.0f };
        device->SetPixelShaderConstantF(5, blink, 1);
        // 04/12: the thermal view (c6: mode, seconds, the grain's share)
        uint32_t thermalMode = thermalNow();
        // 04/12 later: c6.w 1 with this eye's warm bodies' mask on s1 (linear, clamped)
        bool heat = thermalMode != 0 && g_thermalHeat != nullptr && shader != g_upscale.ptr();
        const float thermalConst[4] = { float(thermalMode), std::fmod(g_thermalSeconds, 1000.0f), 0.035f, heat ? 1.0f : 0.0f };
        device->SetPixelShaderConstantF(6, thermalConst, 1);
        // 05/12: the green marks' colour (thermal mode 3): the HUD main colour of the user's game (FalloutPrefs.ini 26 255 128), the one the
        // game paints its V.A.T.S. highlight in
        const float markColour[4] = { 26.0f / 255.0f, 1.0f, 128.0f / 255.0f, 0.0f };
        device->SetPixelShaderConstantF(7, markColour, 1);

        if (heat) {
          device->SetTexture(1, g_thermalHeat);
          device->SetSamplerState(1, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
          device->SetSamplerState(1, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
          device->SetSamplerState(1, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
          device->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
          device->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
          device->SetSamplerState(1, D3DSAMP_SRGBTEXTURE, FALSE);
          g_thermalHeatDrawn++;
        } else {
          device->SetTexture(1, nullptr);
        }

        if (thermalMode != 0 && shader != g_upscale.ptr())
          g_thermalDrawn++;

        if (a > 0.001f && shader != g_upscale.ptr())
          g_restFrameDrawn++;
      }
      device->SetPixelShader(shader);
      device->SetTexture(0, from);

      static const float quad[] = { -1.0f, 1.0f, 1.0f, 1.0f, -1.0f, -1.0f, 1.0f, -1.0f };
      device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, 2 * sizeof(float));
    }

    // 19/11 (user: "Anti-serrilhado": SMAA in place of MSAA): SMAA 1x, High preset, luma edges, on the eye's picture at the
    // size it is drawn, before FSR 1's enlargement. Three passes: the edges, their blending weights (with SMAA's area and
    // search textures), the neighbourhood blended.
    bool g_smaa       = false;
    bool g_smaaFailed = false;
    bool g_smaaLogged = false;
    Com<IDirect3DVertexShader9> g_smaaVs[3];
    Com<IDirect3DPixelShader9>  g_smaaPs[3];
    Com<IDirect3DTexture9>      g_smaaArea, g_smaaSearch, g_smaaEdges, g_smaaBlend, g_smaaOut;
    D3DSURFACE_DESC             g_smaaEdgesDesc = { }, g_smaaBlendDesc = { }, g_smaaOutDesc = { };
    // The GPU's time of the three passes: timestamp pairs in a ring, read a few frames later
    constexpr uint32_t          SmaaQueries = 6;
    Com<IDirect3DQuery9>        g_smaaStart[SmaaQueries], g_smaaEnd[SmaaQueries], g_smaaFreq;
    bool                        g_smaaPending[SmaaQueries] = { };
    uint32_t                    g_smaaQuery = 0;
    double                      g_smaaMs = 0.0;
    uint32_t                    g_smaaTimed = 0, g_smaaRuns = 0;
    uint64_t                    g_smaaTicks = 0;

    bool prepareSmaa(IDirect3DDevice9* device) {
      if (g_smaaPs[2] != nullptr)
        return true;

      if (g_smaaFailed)
        return false;

      Logger::info("VR: SMAA: compiling its shaders (iryoku/smaa, MIT; High preset)");
      static const char* passes[3] = { "#define PASS_EDGE 1\n", "#define PASS_BLEND 1\n", "#define PASS_NEIGHBOUR 1\n" };

      for (uint32_t i = 0; i < 3; i++) {
        std::string source = std::string(passes[i]) + g_smaaPrefix + g_smaaHlsl + g_smaaPasses;
        Com<ShaderBlob> vs, ps;

        if (!compileEntry(source.c_str(), "VS", "vs_3_0", vs) || !compileEntry(source.c_str(), "PS", "ps_3_0", ps)
         || FAILED(device->CreateVertexShader(static_cast<const DWORD*>(vs->GetBufferPointer()), &g_smaaVs[i]))
         || FAILED(device->CreatePixelShader(static_cast<const DWORD*>(ps->GetBufferPointer()), &g_smaaPs[i]))) {
          g_smaaFailed = true;
          Logger::warn(str::format("VR: SMAA: its pass ", i, " could not be made: no SMAA"));
          return false;
        }
      }

      // The area texture (R8G8, D3D9's A8L8 as SMAA asks) and the search texture (R8, L8)
      if (FAILED(device->CreateTexture(AREATEX_WIDTH, AREATEX_HEIGHT, 1, 0, D3DFMT_A8L8, D3DPOOL_MANAGED, &g_smaaArea, nullptr))
       || FAILED(device->CreateTexture(SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, 1, 0, D3DFMT_L8, D3DPOOL_MANAGED, &g_smaaSearch, nullptr))) {
        g_smaaFailed = true;
        Logger::warn("VR: SMAA: its textures could not be made: no SMAA");
        return false;
      }

      D3DLOCKED_RECT locked = { };

      if (SUCCEEDED(g_smaaArea->LockRect(0, &locked, nullptr, 0))) {
        for (uint32_t y = 0; y < AREATEX_HEIGHT; y++)
          std::memcpy(static_cast<uint8_t*>(locked.pBits) + y * locked.Pitch, areaTexBytes + y * AREATEX_PITCH, AREATEX_PITCH);

        g_smaaArea->UnlockRect(0);
      }

      if (SUCCEEDED(g_smaaSearch->LockRect(0, &locked, nullptr, 0))) {
        for (uint32_t y = 0; y < SEARCHTEX_HEIGHT; y++)
          std::memcpy(static_cast<uint8_t*>(locked.pBits) + y * locked.Pitch, searchTexBytes + y * SEARCHTEX_PITCH, SEARCHTEX_PITCH);

        g_smaaSearch->UnlockRect(0);
      }

      for (uint32_t i = 0; i < SmaaQueries; i++) {
        device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &g_smaaStart[i]);
        device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &g_smaaEnd[i]);
      }

      device->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &g_smaaFreq);
      Logger::info("VR: SMAA: made (edges, blending weights, neighbourhood blending)");
      return true;
    }

    void smaaSampler(IDirect3DDevice9* device, DWORD stage, IDirect3DBaseTexture9* texture, bool linear) {
      device->SetTexture(stage, texture);
      device->SetSamplerState(stage, D3DSAMP_MINFILTER, linear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
      device->SetSamplerState(stage, D3DSAMP_MAGFILTER, linear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
      device->SetSamplerState(stage, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
      device->SetSamplerState(stage, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
      device->SetSamplerState(stage, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
      device->SetSamplerState(stage, D3DSAMP_SRGBTEXTURE, FALSE);
    }

    void smaaPass(IDirect3DDevice9* device, uint32_t index, IDirect3DSurface9* into, UINT width, UINT height, bool clear) {
      device->SetRenderTarget(0, into);
      D3DVIEWPORT9 viewport = { 0, 0, width, height, 0.0f, 1.0f };
      device->SetViewport(&viewport);

      if (clear)
        device->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0);

      const float shift[4]   = { -1.0f / float(width), 1.0f / float(height), 0.0f, 0.0f };
      const float metrics[4] = { 1.0f / float(width), 1.0f / float(height), float(width), float(height) };
      device->SetVertexShaderConstantF(0, shift, 1);
      device->SetVertexShaderConstantF(1, metrics, 1);
      device->SetPixelShaderConstantF(1, metrics, 1);
      device->SetVertexShader(g_smaaVs[index].ptr());
      device->SetPixelShader(g_smaaPs[index].ptr());
      static const float quad[] = { -1.0f, 1.0f, 1.0f, 1.0f, -1.0f, -1.0f, 1.0f, -1.0f };
      device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, 2 * sizeof(float));
    }

    // The SMAA'd copy of \p source (w x h) into g_smaaOut; false: not done (the picture goes on as it is)
    bool runSmaa(IDirect3DDevice9* device, IDirect3DTexture9* source, UINT width, UINT height, D3DFORMAT format) {
      if (!prepareSmaa(device)
       || !target(device, g_smaaEdges, g_smaaEdgesDesc, width, height, D3DFMT_A8R8G8B8)
       || !target(device, g_smaaBlend, g_smaaBlendDesc, width, height, D3DFMT_A8R8G8B8)
       || !target(device, g_smaaOut, g_smaaOutDesc, width, height, format))
        return false;

      Com<IDirect3DSurface9> edges, blend, out;

      if (FAILED(g_smaaEdges->GetSurfaceLevel(0, &edges)) || FAILED(g_smaaBlend->GetSurfaceLevel(0, &blend))
       || FAILED(g_smaaOut->GetSurfaceLevel(0, &out)))
        return false;

      // The time of an earlier run, when the GPU has it
      uint32_t q = g_smaaQuery;
      g_smaaQuery = (g_smaaQuery + 1) % SmaaQueries;

      if (g_smaaPending[q] && g_smaaStart[q] != nullptr && g_smaaEnd[q] != nullptr) {
        uint64_t a = 0, b = 0;

        if (!g_smaaTicks && g_smaaFreq != nullptr)
          g_smaaFreq->GetData(&g_smaaTicks, sizeof(g_smaaTicks), 0);

        if (g_smaaStart[q]->GetData(&a, sizeof(a), 0) == S_OK && g_smaaEnd[q]->GetData(&b, sizeof(b), 0) == S_OK && b > a && g_smaaTicks) {
          g_smaaMs += double(b - a) * 1000.0 / double(g_smaaTicks);
          g_smaaTimed++;
        }

        g_smaaPending[q] = false;
      }

      bool timed = g_smaaStart[q] != nullptr && g_smaaEnd[q] != nullptr;

      if (timed) {
        if (!g_smaaTicks && g_smaaFreq != nullptr)
          g_smaaFreq->Issue(D3DISSUE_END);

        g_smaaStart[q]->Issue(D3DISSUE_END);
      }

      // 1. the edges (luma), 2. the blending weights, 3. the neighbourhood blended
      smaaSampler(device, 0, source, false);
      smaaPass(device, 0, edges.ptr(), width, height, true);
      smaaSampler(device, 0, g_smaaEdges.ptr(), true);
      smaaSampler(device, 1, g_smaaArea.ptr(), true);
      smaaSampler(device, 2, g_smaaSearch.ptr(), false);
      smaaPass(device, 1, blend.ptr(), width, height, true);
      smaaSampler(device, 0, source, true);
      smaaSampler(device, 1, g_smaaBlend.ptr(), true);
      device->SetTexture(2, nullptr);
      smaaPass(device, 2, out.ptr(), width, height, false);
      device->SetTexture(1, nullptr);

      if (timed) {
        g_smaaEnd[q]->Issue(D3DISSUE_END);
        g_smaaPending[q] = true;
      }

      // Back to FSR 1's own vertex shader and sampler
      device->SetVertexShader(g_vertex.ptr());
      smaaSampler(device, 0, nullptr, false);

      if (++g_smaaRuns % 1800 == 0 && g_smaaTimed) {
        Logger::info(str::format("VR: SMAA: ", g_smaaMs / double(g_smaaTimed), " ms of GPU per eye (", width, "x", height,
          ", ", g_smaaTimed, " eyes timed)"));
        g_smaaMs = 0.0;
        g_smaaTimed = 0;
      }

      if (!g_smaaLogged) {
        g_smaaLogged = true;
        Logger::info(str::format("VR: SMAA: the first eye anti-aliased at ", width, "x", height, ", before FSR 1"));
      }

      return true;
    }

  }


  static bool g_physicsGrab = true;

  void vrSetPhysicsGrabWanted(bool wanted) {
    g_physicsGrab = wanted;
  }


  bool vrPhysicsGrabWanted() {
    return g_physicsGrab;
  }


  void vrFsrSetColour(float cool, float saturation) {
    g_cool     = std::clamp(cool, 0.0f, 6.0f);
    g_saturate = std::clamp(saturation, 0.5f, 2.0f);
  }


  void vrFsrSetSharpening(float sharpness, float contrast) {
    g_sharpness = std::clamp(sharpness, 0.0f, 1.3f);
    g_contrast  = std::clamp(contrast, -4.0f, 0.0f);
  }


  void vrFsrSetSharpenMode(uint32_t mode, float casStrength) {
    mode = std::min<uint32_t>(mode, 2);
    casStrength = std::clamp(casStrength, 0.0f, 1.0f);

    if (mode == g_sharpenMode && casStrength == g_casStrength)
      return;

    g_sharpenMode = mode;
    g_casStrength = casStrength;
    Logger::info(str::format("VR: Sharpening (menu Nitidez): ", mode == 0 ? "off" : mode == 1 ? "FSR 1 RCAS (as before)" : "AMD CAS",
      mode == 2 ? str::format(", strength ", casStrength, ", also on eyes not enlarged") : std::string()));
  }


  // 05/12 (fsr-certo-0512): FSR 1's final pass over the temporal eye (vrFsrPostEffects): when it last ran, how often
  static std::chrono::steady_clock::time_point g_postAt = std::chrono::steady_clock::now() - std::chrono::seconds(10);
  static uint64_t g_postDrawn = 0;

  void vrFsrSetVignette(float amount) {
    g_vignette = std::clamp(amount, 0.0f, 1.0f);
    g_vignetteAt = std::chrono::steady_clock::now();

    // 04/12 g: asked where FSR 1's final pass does not run (the vignette is drawn only there)
    if (g_vignette > 0.2f) {
      g_vigCount.any = true;

      // 05/12: with FSR 3.1 the MODWVR way its output gets FSR 1's final pass too (vrFsrPostEffects)
      if (!g_enabled || g_failed || (vrFsr2Wanted() && std::chrono::steady_clock::now() - g_postAt > std::chrono::milliseconds(500)))
        g_vigCount.notDrawn++;
    }

    vignetteCountLog();
  }


  // 03/12 (user: vehicle third person sickness): the rest frame's opacity (0..1), asked every frame it is wanted
  void vrFsrSetRestFrame(float opacity) {
    g_restFrame = std::clamp(opacity, 0.0f, 1.0f);
    g_restFrameAt = std::chrono::steady_clock::now();
  }


  void vrFsrSetThermal(uint32_t mode, float seconds) {
    g_thermal = std::min<uint32_t>(mode, 3u);   // 05/12: + 3 green marks
    g_thermalSeconds = seconds;
    g_thermalAt = std::chrono::steady_clock::now();
  }

  uint64_t vrFsrThermalDrawn() {
    return g_thermalDrawn;
  }

  void vrFsrSetThermalHeat(IDirect3DTexture9* heat) {
    g_thermalHeat = heat;
  }

  uint64_t vrFsrThermalHeatDrawn() {
    return g_thermalHeatDrawn;
  }

  void vrFsrSetBlink(float amount) {
    g_blink = std::clamp(amount, 0.0f, 1.0f);
    g_blinkAt = std::chrono::steady_clock::now();
  }


  uint64_t vrFsrRestFrameDrawn() {
    return g_restFrameDrawn;
  }


  bool vrFsrActive() {
    return g_enabled && !g_failed;
  }


  void vrFsrSetSmaa(bool on) {
    if (on != g_smaa)
      Logger::info(on ? "VR: Anti-aliasing: SMAA 1x (High) on each eye before FSR 1 (the game's MSAA off)"
                      : "VR: Anti-aliasing: SMAA off");

    g_smaa = on;
  }


  void vrFsrConfigure(bool enabled, float sharpness, float contrast) {
    g_enabled   = enabled;
    g_sharpness = std::clamp(sharpness, 0.0f, 1.3f);
    g_contrast  = std::clamp(contrast, -4.0f, 0.0f);
    Logger::info(enabled ? str::format("VR: FSR 1 enlarges the eyes drawn smaller (d3d9.vrRenderScale), RCAS sharpness ",
                                       g_sharpness, " (d3d9.vrFsrSharpness), contrast ", g_contrast, " (d3d9.vrFsrContrast)")
                         : std::string("VR: FSR 1 off (d3d9.vrFsr), the eyes are enlarged the plain way"));
  }


  namespace {
    int32_t g_fovPct = 0;
    float   g_fovInner = 30.0f, g_fovOuter = 30.0f, g_fovUp = 30.0f, g_fovDown = 30.0f;
    // The eye about to be enlarged: its index and its tangents (left and down negative)
    uint32_t g_fovEye = 0;
    bool     g_fovEyeKnown = false;
    float    g_fovL = -1.0f, g_fovR = 1.0f, g_fovT = 1.0f, g_fovB = -1.0f;
    RECT     g_fovLogged[2] = { };
    int32_t  g_fovLoggedPct[2] = { -1, -1 };
    uint32_t g_fovLogs = 0;

    // His 0x105f83c0..0x105f8721 then 0x105fed88..0x105fee3a: the window in the enlarged picture's pixels; false when off or the whole picture
    bool fovWindow(UINT width, UINT height, RECT& out) {
      if (g_fovPct <= 0 || !g_fovEyeKnown || width < 128 || height < 128 || !(g_fovR > g_fovL) || !(g_fovT > g_fovB))
        return false;

      float s = 1.0f, t = 0.0f;

      if (g_fovPct > 50)
        s = 1.0f - float(g_fovPct - 50) * 0.5f / 50.0f;
      else if (g_fovPct < 50)
        t = 1.0f - float(g_fovPct) / 50.0f;

      constexpr float Rad = 0.0174532925f;
      float inner = std::tan(g_fovInner * Rad) * s, outer = std::tan(g_fovOuter * Rad) * s;
      float xl = g_fovEye == 0 ? -outer : -inner;
      float xr = g_fovEye == 0 ?  inner :  outer;
      float yt = std::tan(g_fovUp * Rad) * s, yb = -std::tan(g_fovDown * Rad) * s;

      float u0 = std::clamp((xl - g_fovL) / (g_fovR - g_fovL), 0.0f, 1.0f);
      float u1 = std::clamp((xr - g_fovL) / (g_fovR - g_fovL), 0.0f, 1.0f);
      float v0 = std::clamp((g_fovT - yt) / (g_fovT - g_fovB), 0.0f, 1.0f);
      float v1 = std::clamp((g_fovT - yb) / (g_fovT - g_fovB), 0.0f, 1.0f);

      if (t > 0.0f) {
        u0 += (0.0f - u0) * t;
        v0 += (0.0f - v0) * t;
        u1 += (1.0f - u1) * t;
        v1 += (1.0f - v1) * t;
      }

      LONG x0 = std::max<LONG>(LONG(std::floor(u0 * float(width))) - 16, 0);
      LONG y0 = std::max<LONG>(LONG(std::floor(v0 * float(height))) - 16, 0);
      LONG x1 = std::min<LONG>(LONG(std::ceil(u1 * float(width))) + 16, LONG(width));
      LONG y1 = std::min<LONG>(LONG(std::ceil(v1 * float(height))) + 16, LONG(height));

      if (x1 - x0 < 64) {
        x0 = std::max<LONG>(0, (x0 + x1) / 2 - 32);
        x1 = std::min<LONG>(LONG(width), x0 + 64);
      }

      if (y1 - y0 < 64) {
        y0 = std::max<LONG>(0, (y0 + y1) / 2 - 32);
        y1 = std::min<LONG>(LONG(height), y0 + 64);
      }

      out = { x0, y0, x1, y1 };
      bool whole = x0 == 0 && y0 == 0 && x1 == LONG(width) && y1 == LONG(height);
      uint32_t e = std::min<uint32_t>(g_fovEye, 1);

      if ((g_fovLoggedPct[e] != g_fovPct || std::abs(g_fovLogged[e].left - x0) > 8 || std::abs(g_fovLogged[e].top - y0) > 8) && g_fovLogs < 60) {
        g_fovLogs++;
        g_fovLoggedPct[e] = g_fovPct;
        g_fovLogged[e] = out;
        Logger::info(str::format("VR: Fov Render ", g_fovPct, "% (d3d9.vrFovRender): eye ", e, " window ", x0, ",", y0, " ", x1 - x0, "x", y1 - y0, " of ", width, "x", height,
          " px (uv ", u0, " ", v0, " .. ", u1, " ", v1, ", s ", s, ", t ", t, "): ", whole ? "the whole picture (nothing saved)"
          : str::format("FSR 1's EASU inside it, the rest a plain linear stretch (", int(100.0f - 100.0f * float((x1 - x0) * (y1 - y0)) / float(width * height)), "% of the pixels)")));
      }

      return !whole;
    }
  }

  void vrFsrSetFovRender(int32_t percent, const char* by) {
    g_fovPct = std::clamp((std::clamp(percent, 0, 100) + 2) / 5 * 5, 0, 100);
    g_fovLoggedPct[0] = g_fovLoggedPct[1] = -1;
    Logger::info(str::format("VR: Fov Render ", g_fovPct, "%", g_fovPct ? str::format(": FSR 1's EASU only inside a window of ", g_fovInner, "/", g_fovOuter, "/", g_fovUp, "/",
      g_fovDown, " degrees (inner/outer/up/down) x the share of the percentage, the rest a plain linear stretch (MODWVR 1.2's foveated upscaling; the draw size unchanged)")
      : std::string(" (off: FSR 1 on the whole picture)"), " (", by, ")"));
  }

  int32_t vrFsrFovRender() {
    return g_fovPct;
  }

  // 08/12 (fsr4-0812, "Imagem: como o MODWVR (FSR 4)"): the same window (his 0x105f83c0..0x105f8721) as UV of a picture with these
  // tangents (left / bottom negative), for the external upscaler; false when Fov Render is off or the tangents are bad
  // 08/12 (marks1649-0812, d3d9.vrFovRenderSight; 0017 log: "o fov render ficou bugado quando peguei o tanque; na mira do tanque ficou igual o
  // fov nas laterais"): the window is fixed round each eye's middle (+-26 degrees at 65 %), the anti-air tank's HUD is +-26.6 x +-11.3 degrees
  // round the BARREL's way (it lags the head: the turret 40 deg/s): its sides and its lag fell in the plain stretch. MODWVR draws his scope
  // on its own layer (never upscaled by the foveated pass); here the window is widened while a sight is up
  namespace {
    int32_t     g_sightPct = 50;
    const char* g_sightWas = nullptr;
    uint32_t    g_sightLogs = 0;

    const char* sightUp() {
      if (vrOwnTankSeatedNow())     return "our tank's seat (its HUD)";
      if (vrWarthogTurretSightOn()) return "the Warthog's turret sight";
      if (vrScopeBinocularActive()) return "the binoculars' glass";
      if (vrScopePanelActive())     return "the power armour's scope glass";
      if (vrScopeSighting())        return "a scope sighted through";
      return nullptr;
    }
  }

  void vrFsrSetSightFovRender(int32_t percent) {
    g_sightPct = percent < 0 ? -1 : std::clamp((std::clamp(percent, 0, 100) + 2) / 5 * 5, 0, 100);
    Logger::info(str::format("VR: Image (MODWVR FSR 4): with a sight up (our tank's seat, the Warthog's turret sight, a scope, the binoculars) the "
      "external upscaler's window ", g_sightPct < 0 ? std::string("unchanged") : g_sightPct == 0 ? std::string("OFF: the whole eye")
      : str::format("made at Fov Render ", g_sightPct, " % (when lower than the setting's)"), " (d3d9.vrFovRenderSight; 'VR: Image (MODWVR FSR 4): a sight up' on each change)"));
  }

  bool vrFsrFovWindowUv(uint32_t eye, float l, float r, float t, float b, float& u0, float& v0, float& u1, float& v1) {
    int32_t pct = g_fovPct;

    // 08/12 (marks1649-0812): a sight up: the window's percentage lowered (wider window; 0 = the whole eye)
    if (pct > 0 && g_sightPct >= 0) {
      const char* why = sightUp();

      if (why && g_sightPct < pct)
        pct = g_sightPct;

      if (eye == 0 && why != g_sightWas) {
        if (g_sightLogs < 200) {
          g_sightLogs++;
          Logger::info(str::format("VR: Image (MODWVR FSR 4): a sight up: ", why ? why : "none", " -> the window at Fov Render ",
            why && g_sightPct < g_fovPct ? (g_sightPct ? str::format(g_sightPct, " %") : std::string("OFF (the whole eye)")) : str::format(g_fovPct, " % (the setting's)"),
            " (d3d9.vrFovRenderSight ", g_sightPct, ")"));
        }

        g_sightWas = why;
      }
    }

    if (pct <= 0 || !(r > l) || !(t > b) || !std::isfinite(l) || !std::isfinite(r) || !std::isfinite(t) || !std::isfinite(b))
      return false;

    float s = 1.0f, k = 0.0f;

    if (pct > 50)
      s = 1.0f - float(pct - 50) * 0.5f / 50.0f;
    else if (pct < 50)
      k = 1.0f - float(pct) / 50.0f;

    constexpr float Rad = 0.0174532925f;
    float inner = std::tan(g_fovInner * Rad) * s, outer = std::tan(g_fovOuter * Rad) * s;
    float xl = eye == 0 ? -outer : -inner;
    float xr = eye == 0 ?  inner :  outer;
    float yt = std::tan(g_fovUp * Rad) * s, yb = -std::tan(g_fovDown * Rad) * s;

    u0 = std::clamp((xl - l) / (r - l), 0.0f, 1.0f);
    u1 = std::clamp((xr - l) / (r - l), 0.0f, 1.0f);
    v0 = std::clamp((t - yt) / (t - b), 0.0f, 1.0f);
    v1 = std::clamp((t - yb) / (t - b), 0.0f, 1.0f);

    if (k > 0.0f) {
      u0 += (0.0f - u0) * k;
      v0 += (0.0f - v0) * k;
      u1 += (1.0f - u1) * k;
      v1 += (1.0f - v1) * k;
    }

    return u1 > u0 && v1 > v0;
  }

  void vrFsrSetFovRenderAngles(float inner, float outer, float up, float down) {
    auto ok = [] (float a) { return std::isfinite(a) && a > 1.0f && a < 89.0f; };
    g_fovInner = ok(inner) ? inner : 30.0f;
    g_fovOuter = ok(outer) ? outer : 30.0f;
    g_fovUp    = ok(up)    ? up    : 30.0f;
    g_fovDown  = ok(down)  ? down  : 30.0f;
  }

  void vrFsrSetEyeFov(uint32_t eye, float angleLeft, float angleRight, float angleUp, float angleDown) {
    g_fovEye = eye;
    g_fovL = std::tan(angleLeft);
    g_fovR = std::tan(angleRight);
    g_fovT = std::tan(angleUp);
    g_fovB = std::tan(angleDown);
    g_fovEyeKnown = eye <= 1 && std::isfinite(g_fovL) && std::isfinite(g_fovR) && std::isfinite(g_fovT) && std::isfinite(g_fovB);
    g_fovEyeForRest = eye;
    g_fovEyeKnownForRest = g_fovEyeKnown;
    g_fovLForRest = g_fovL;
    g_fovRForRest = g_fovR;
    g_fovTForRest = g_fovT;
    g_fovBForRest = g_fovB;
  }


  // 08/12 (asyncfix0812, d3d9.vrFsr2FallbackColumns): the source's columns the next enlargement reads (vrFsrSetSourceColumns)
  static bool     g_srcCols = false;
  static uint32_t g_srcColX = 0, g_srcColW = 0;

  void vrFsrSetSourceColumns(bool on, uint32_t x, uint32_t w) {
    g_srcCols = on && w > 0;
    g_srcColX = x;
    g_srcColW = w;
  }


  static bool upscaleNow(IDirect3DDevice9* device, IDirect3DSurface9* source, IDirect3DSurface9* destination) {
    if (!g_enabled || g_failed || !device || !source || !destination)
      return false;

    D3DSURFACE_DESC from = { }, into = { };

    if (FAILED(source->GetDesc(&from)) || FAILED(destination->GetDesc(&into)))
      return false;

    // 08/12 (asyncfix0812): only the eye's own columns of a widened drawing (the log 0016: the whole 3580 px wide drawing went into the
    // 3740 px eye, its 2471 px of the eye's own lens squeezed 0.69x across about the eye's middle - each eye differently)
    RECT srcRect = { };
    const bool srcCols = g_srcCols && g_srcColW && g_srcColX + g_srcColW <= from.Width;

    if (srcCols) {
      srcRect = { LONG(g_srcColX), 0, LONG(g_srcColX + g_srcColW), LONG(from.Height) };
      from.Width = g_srcColW;
    }

    // Nothing to enlarge, nor colour to change
    bool colour = g_cool > 0.0f || g_saturate != 1.0f || vignetteNow() > 0.001f || restFrameNow() > 0.001f || blinkNow() > 0.001f
      || thermalNow() != 0;   // 03/12: + the rest frame; 04/12: + the blink, + the thermal view

    if (into.Width <= from.Width && into.Height <= from.Height && !colour && g_sharpenMode != 2 && !(g_smaa && !g_smaaFailed))
      return false;

    if (!prepare(device)
     || !target(device, g_sourceCopy, g_sourceDesc, from.Width, from.Height, from.Format)
     || !target(device, g_enlarged, g_enlargedDesc, into.Width, into.Height, into.Format)) {
      g_failed = true;
      Logger::warn("VR: FSR: its shaders or targets could not be made, the eyes are enlarged the plain way");
      return false;
    }

    Com<IDirect3DSurface9> copy, enlarged;

    if (FAILED(g_sourceCopy->GetSurfaceLevel(0, &copy)) || FAILED(g_enlarged->GetSurfaceLevel(0, &enlarged))
     || FAILED(device->StretchRect(source, srcCols ? &srcRect : nullptr, copy.ptr(), nullptr, D3DTEXF_NONE)))
      return false;

    // The game's state kept (its targets are not in the state block)
    Com<IDirect3DSurface9> target0, depth;
    device->GetRenderTarget(0, &target0);
    device->GetDepthStencilSurface(&depth);
    g_state->Capture();

    device->SetDepthStencilSurface(nullptr);
    device->SetRenderState(D3DRS_ZENABLE, FALSE);
    device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    device->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    device->SetVertexDeclaration(g_declaration.ptr());
    device->SetVertexShader(g_vertex.ptr());

    if (!g_logged)
      Logger::info("VR: FSR: first enlargement");

    // 19/11: SMAA first, at the size drawn (the menu's "Anti-serrilhado")
    IDirect3DTexture9* picture = g_sourceCopy.ptr();

    if (g_smaa && !g_smaaFailed && runSmaa(device, g_sourceCopy.ptr(), from.Width, from.Height, g_sourceDesc.Format))
      picture = g_smaaOut.ptr();

    // 01/12 (MODWVR 1.2 Fov Render): the whole picture stretched plainly first, then FSR 1's EASU only inside the window (the scissor)
    RECT window = { };
    // (also when the eye is drawn wider than it is shown, as the user's 4288x3215 -> 2987x3215: FSR 1's pass runs on every output pixel either way)
    bool windowed = fovWindow(into.Width, into.Height, window);

    if (windowed) {
      Com<IDirect3DSurface9> pictureSurface;

      if (FAILED(picture->GetSurfaceLevel(0, &pictureSurface))
       || FAILED(device->StretchRect(pictureSurface.ptr(), nullptr, enlarged.ptr(), nullptr, D3DTEXF_LINEAR))) {
        windowed = false;
        static bool told = false;

        if (!told) {
          told = true;
          Logger::warn("VR: Fov Render: the plain stretch of the picture failed: FSR 1 on the whole picture");
        }
      } else {
        g_passScissor = &window;
        device->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
      }
    }

    pass(device, enlarged.ptr(), into.Width, into.Height, picture, from.Width, from.Height, g_upscale.ptr(), g_sharpness);

    // The sharpening only inside the window too, the edges copied as stretched; not when the final pass changes the colour (cool, saturation,
    // vignette): then it runs on the whole picture, so the colour is the same inside and out
    bool sharpenWindowed = windowed && !colour && SUCCEEDED(device->StretchRect(enlarged.ptr(), nullptr, destination, nullptr, D3DTEXF_NONE));

    if (windowed && !sharpenWindowed) {
      g_passScissor = nullptr;
      device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    }

    {
      static int32_t toldPct = -1;
      static bool toldSharpen = false;

      if (windowed && (toldPct != g_fovPct || toldSharpen != sharpenWindowed)) {
        toldPct = g_fovPct;
        toldSharpen = sharpenWindowed;
        Logger::info(str::format("VR: Fov Render ", g_fovPct, "%: EASU inside the window", sharpenWindowed ? ", the sharpening too" : ", the sharpening on the whole picture (a colour change is on)",
          "; the edges are OUR plain linear stretch (MODWVR's edge shader with smooth 0.5 / steady 0.9 is not decoded)"));
      }
    }
    // 18/11: the final picture sharpened by RCAS (as before), AMD CAS, or nothing (RCAS at 0: only the colour)
    if (g_sharpenMode == 2 && g_cas != nullptr)
      pass(device, destination, into.Width, into.Height, g_enlarged.ptr(), into.Width, into.Height, g_cas.ptr(), g_casStrength);
    else
      pass(device, destination, into.Width, into.Height, g_enlarged.ptr(), into.Width, into.Height, g_sharpen.ptr(),
        g_sharpenMode == 0 ? 0.0f : g_sharpness);

    if (sharpenWindowed) {
      g_passScissor = nullptr;
      device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    }

    // 04/12 g: the eye image submitted, with its vignette
    {
      float v = vignetteNow();
      g_vigCount.images++;

      if (v > 0.2f) {
        g_vigCount.over++;
        g_vigCount.any = true;
      }

      g_vigCount.most = std::max(g_vigCount.most, v);
    }

    device->SetTexture(0, nullptr);
    device->SetRenderTarget(0, target0.ptr());
    device->SetDepthStencilSurface(depth.ptr());
    g_state->Apply();

    if (!g_logged) {
      g_logged = true;
      Logger::info(str::format("VR: FSR 1: the eyes enlarged from ", from.Width, "x", from.Height, " to ",
        into.Width, "x", into.Height));
    }

    return true;
  }


  // 05/12 (fsr-certo-0512, d3d9.vrImageMode 1): FSR 1's final pass (the RCAS shader, its sharpening 0 = the picture as it is) over the
  // eye FSR 3.1 made, so the vehicle tunnel, the rest frame, the blink, the thermal view, night vision and the green marks are drawn on
  // that path too (before: none of them while FSR temporal drew the eyes); FSR 1's colour is not applied twice (FSR 3.1 has its own pass)
  static bool postNow(IDirect3DDevice9* device, IDirect3DSurface9* eye) {
    // the eye image submitted, with its vignette (counted as FSR 1's pass counts it)
    float v = vignetteNow();
    g_vigCount.images++;

    if (v > 0.2f) {
      g_vigCount.over++;
      g_vigCount.any = true;
    }

    g_vigCount.most = std::max(g_vigCount.most, v);
    g_postAt = std::chrono::steady_clock::now();

    // 08/12 (fgfsr4-0812, d3d9.vrFrameGenVignetteAfter): a tunnel left to vr_panel_compose needs no pass of its own here
    const bool vigLeft = v > 0.001f && vrComposeVignetteDefer();

    if (vigLeft) {
      const float inner = (22.0f + 28.0f * (1.0f - v)) * 0.0174532925f;
      vrComposeVignetteNote(std::clamp(v * 5.0f, 0.0f, 1.0f), inner, inner + 15.0f * 0.0174532925f);
    }

    if (!((v > 0.001f && !vigLeft) || restFrameNow() > 0.001f || blinkNow() > 0.001f || thermalNow() != 0))
      return false;

    if (!g_enabled || g_failed || !device || !eye)
      return false;

    D3DSURFACE_DESC into = { };

    if (FAILED(eye->GetDesc(&into)) || !prepare(device) || !target(device, g_enlarged, g_enlargedDesc, into.Width, into.Height, into.Format))
      return false;

    Com<IDirect3DSurface9> copy;

    if (FAILED(g_enlarged->GetSurfaceLevel(0, &copy)) || FAILED(device->StretchRect(eye, nullptr, copy.ptr(), nullptr, D3DTEXF_NONE)))
      return false;

    Com<IDirect3DSurface9> target0, depth;
    device->GetRenderTarget(0, &target0);
    device->GetDepthStencilSurface(&depth);
    g_state->Capture();

    device->SetDepthStencilSurface(nullptr);
    device->SetRenderState(D3DRS_ZENABLE, FALSE);
    device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    device->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    device->SetVertexDeclaration(g_declaration.ptr());
    device->SetVertexShader(g_vertex.ptr());

    const RECT* scissor = g_passScissor;
    float cool = g_cool, saturate = g_saturate;
    g_passScissor = nullptr;
    g_cool = 0.0f;
    g_saturate = 1.0f;
    pass(device, eye, into.Width, into.Height, g_enlarged.ptr(), into.Width, into.Height, g_sharpen.ptr(), 0.0f);
    g_cool = cool;
    g_saturate = saturate;
    g_passScissor = scissor;

    device->SetTexture(0, nullptr);
    device->SetTexture(1, nullptr);
    device->SetRenderTarget(0, target0.ptr());
    device->SetDepthStencilSurface(depth.ptr());
    g_state->Apply();

    if (g_postDrawn++ == 0)
      Logger::info(str::format("VR: FSR 3.1: FSR 1's final pass drawn over the temporal eye (", into.Width, "x", into.Height,
        "): the tunnel, the rest frame, the blink, the thermal view, night vision and the marks"));

    return true;
  }


  // 05/12 round 4 (upscaler): FSR 1's shaders made on a main-menu / loading frame (the first frame of play paid for them)
  void vrFsrWarmup(IDirect3DDevice9* device) {
    static bool done = false;

    if (done || !device)
      return;

    done = true;
    auto t0 = std::chrono::steady_clock::now();
    bool ok = false;

    try {
      ok = prepare(device);
    } catch (...) {
      ok = false;
    }

    Logger::info(str::format("VR: Main menu warm-up: FSR 1's shaders made ahead in ",
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), " ms", ok ? "" : " (not made: at the first frame as before)"));
  }


  bool vrFsrPostEffects(IDirect3DDevice9* device, IDirect3DSurface9* eye) {
    try {
      return postNow(device, eye);
    } catch (...) {
      Logger::err("VR: FSR 3.1: FSR 1's final pass over the temporal eye failed: no tunnel / thermal / marks over it from now on");
    }

    g_failed = true;
    return false;
  }


  // 08/12 (hostasync0812): true when FSR 1's final pass over the temporal eye would draw INTO the eye this frame (postNow's own test: a
  // tunnel not left to vr_panel_compose, the rest frame, the blink, the thermal view); the async way cannot have it (the eye is not the
  // picture shown), so such a frame is drawn by FSR 1
  bool vrFsrPostNeedsEye() {
    if (!g_enabled || g_failed)
      return false;
    const float v = vignetteNow();
    const bool vigLeft = v > 0.001f && vrComposeVignetteDefer();
    return (v > 0.001f && !vigLeft) || restFrameNow() > 0.001f || blinkNow() > 0.001f || thermalNow() != 0;
  }


  // 27/10 (the game crashed at start: an exception out of the first enlargement, DXVK turning down a shader most
  // likely): anything thrown stops FSR for the session, the plain copy instead
  bool vrFsrUpscale(IDirect3DDevice9* device, IDirect3DSurface9* source, IDirect3DSurface9* destination) {
    try {
      return upscaleNow(device, source, destination);
    } catch (const DxvkError& e) {
      Logger::err(str::format("VR: FSR: ", e.message(), "; the eyes are enlarged the plain way"));
    } catch (const std::exception& e) {
      Logger::err(str::format("VR: FSR: ", e.what(), "; the eyes are enlarged the plain way"));
    } catch (...) {
      Logger::err("VR: FSR: an error; the eyes are enlarged the plain way");
    }

    g_failed = true;
    return false;
  }

}
