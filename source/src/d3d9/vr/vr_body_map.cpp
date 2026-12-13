#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include "vr_body_map.h"
#include <chrono>   // 05/12 (perf-0512 round 2)
#include "vr_dds.h"

#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_math.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  struct BodyMapBlob : public IUnknown {
    virtual LPVOID STDMETHODCALLTYPE GetBufferPointer() = 0;
    virtual SIZE_T STDMETHODCALLTYPE GetBufferSize() = 0;
  };

  namespace {

    using CompileFn = HRESULT (WINAPI*)(LPCVOID source, SIZE_T size, LPCSTR name, const void* defines, void* include,
      LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2, BodyMapBlob** code, BodyMapBlob** errors);

    // ---- MODWVR's shaders (MODWVR.dll 1.1.7, its HLSL sources as they are in the DLL: 0x10AD1E70 'body blood', 0x10AD4990 'body
    // paint', 0x10AD4CF0 'body height', 0x10AD4E30 'body height flat', 0x10AD4E90 'body hole', 0x10AD0C30 'body table'; 0x10AD1448
    // 'body skin' with one change: its NDC z (0.5 there, its depth test in the pixel shader against an INTZ copy of the depth) is
    // ours the eye's depth moved toward the eye by its tolerance (0.3 + 0.003 z units, c5), for the hardware depth test: DXVK
    // refuses a depth StretchRect inside the scene, and the 'body blood' test is turned off by nf.z = 1e9)
    const char BloodSource[] = R"HLSL(static const float3 kBloodRef = float3(0.224, 0.016, 0.000);
float3 BloodTint(float t) { return t < 1.5 ? float3(0.217, 0.204, 0.088) : (t < 2.5 ? float3(0.204, 0.227, 0.001) : float3(0.019, 0.042, 0.058)); }
float3 BloodRecolour(float3 s, float t)
{
    if (t < 0.5) return s;
    float red = max(s.r - max(s.g, s.b), 0.0);
    return saturate(s + red / (kBloodRef.r - kBloodRef.g) * (BloodTint(t) - kBloodRef));
}

sampler2D sDepth : register(s0);
sampler2D sTab : register(s1);
sampler2D sCol : register(s2);
sampler2D sAux : register(s3);
sampler2D sWall : register(s4);
sampler2D sScene : register(s5);
sampler2D sBurn1 : register(s6);   // (AN ENERGY WEAPON'S BURN: its walls - laser, plasma, alien, electric: tools/energy.py <kind>0_d.dds, the same band)
sampler2D sBurn2 : register(s7);
sampler2D sBurn3 : register(s8);
sampler2D sBurn4 : register(s9);
sampler2D sBurn5 : register(s10);  // (a burning bolt's crater - tools/burns.py fire0_d.dds)
sampler2D sAuxL : register(s11);   // (the aux pages again, read LINEAR: a burn's crater depth between the 1 mm pixels)
sampler2D sTTab : register(s12);   // (a page's four quarters: their tiles - r g b the tile's number, a = 1)
float4 nf : register(c0);
float4 tab : register(c1);
float4 pc : register(c2);
float4 at : register(c3);
float4 gn : register(c4);
float4 dsz : register(c5);
float4 op : register(c6);
float4 atl : register(c7);   // xy: 1 / the atlas's width, 1 / its height (THE ATLAS GROWS)

float3 ToXYZ(float3 q, float ax)
{
    if (ax < 0.5) return float3(q.z, q.x, q.y);
    if (ax < 1.5) return float3(q.x, q.z, q.y);
    return q;
}
// the page of cube c (x y z) facing dir: its pixel for (u, v) in 0..1; false when none
bool Page(float3 c, float dir, float2 uv, out float2 a)
{
    a = float2(0, 0);
    if (c.x < 0 || c.y < 0 || c.z < 0 || c.x >= pc.y || c.y >= pc.z || c.z >= pc.w) return false;
    float idx = pc.x + ((c.z * pc.z + c.y) * pc.y + c.x) * 6.0 + dir;
    float row = floor((idx + 0.5) * tab.y);
    float col = idx - row * tab.x;
    float4 e = tex2Dlod(sTab, float4((col + 0.5) * tab.y, (row + 0.5) * tab.z, 0, 0));
    if (e.b < 0.5) return false;
    float slot = floor(e.r * 255.0 + 0.5) + 256.0 * floor(e.g * 255.0 + 0.5);
    // THE PAGE IN QUARTERS: its pixel (0 .. 62 across) in the quarter's tile - 31 + a ring of one each
    float2 px = saturate(uv) * 62.0;
    float2 qd = min(floor(px / 31.0), 1.0);
    float ti = slot * 4.0 + qd.y * 2.0 + qd.x;
    float trow = floor((ti + 0.5) / 512.0);
    float4 t = tex2Dlod(sTTab, float4((ti - trow * 512.0 + 0.5) / 512.0, (trow + 0.5) / 512.0, 0, 0));
    if (t.a < 0.5) return false;
    float tile = floor(t.r * 255.0 + 0.5) + 256.0 * floor(t.g * 255.0 + 0.5) + 65536.0 * floor(t.b * 255.0 + 0.5);
    float sy = floor((tile + 0.5) / at.x);
    float sx = tile - sy * at.x;
    a = (float2(sx, sy) * 33.0 + 1.0 + (px - qd * 31.0)) * atl.xy;
    return true;
}

float4 main(float2 vpos : VPOS, float3 P : TEXCOORD0, float3 N : TEXCOORD1, float3 V : TEXCOORD2, float z : TEXCOORD3) : COLOR0
{
    float d = tex2Dlod(sDepth, float4((vpos + 0.5) * dsz.xy, 0, 0)).r;
    float zd = nf.x * nf.y / (nf.y - d * (nf.y - nf.x));
    float3 dst = tex2Dlod(sScene, float4((vpos + 0.5) * op.zw, 0, 0)).rgb;   // (what the eye has here: the skin as the game lit it)
    float3 Vn = normalize(V);
    clip(nf.z + nf.w * z - abs(zd - z));
    clip(dot(normalize(N), Vn) + 0.05);   // (its far side: not this)
    // the facing it faces most, else the next (each blood triangle is painted on its own facing only)
    float3 an = abs(N);
    float ax1 = an.z >= an.x && an.z >= an.y ? 2.0 : (an.y >= an.x ? 1.0 : 0.0);
    float3 an2 = an; if (ax1 > 1.5) an2.z = -1; else if (ax1 > 0.5) an2.y = -1; else an2.x = -1;
    float ax2 = an2.z >= an2.x && an2.z >= an2.y ? 2.0 : (an2.y >= an2.x ? 1.0 : 0.0);
    float ax = ax1, sgn = 1, dir = 0;
    float3 q = 0, cq = 0;
    float2 a = 0;
    float4 aux = 0;
    bool found = false;
    [loop] for (int k = 0; k < 2 && !found; ++k)
    {
        ax = k == 0 ? ax1 : ax2;
        float nax = ax > 1.5 ? N.z : (ax > 0.5 ? N.y : N.x);
        sgn = nax >= 0 ? 1.0 : -1.0;
        dir = ax * 2.0 + (sgn > 0 ? 0.0 : 1.0);
        q = ax > 1.5 ? P.xyz : (ax > 0.5 ? P.xzy : P.yzx);   // (u, v, w)
        cq = floor(q);
        if (Page(ToXYZ(cq, ax), dir, frac(q.xy), a))
        {
            aux = tex2Dlod(sAux, float4(a, 0, 0));
            found = abs(aux.r - frac(q.z)) <= at.z;
        }
    }
    if (!found) { clip(-1); }
    float4 c = tex2Dlod(sCol, float4(a, 0, 0));
    if (gn.z > 0.5) return float4(dst * float3(1, 1 + 0.8 * aux.g, 1), 1);   // (test: the pages shown)
    // THE BLOOD'S OWN COLOUR, SOLID (op.x 1, user 2026-10-12) lit by how bright the skin is here (its light: the skin's brightness over a typical
    // skin's), or op.x 0 the see-through look (what is there darkened and reddened by it) - or between
    // (AT MOST 1.6 - skin in full sun: user 2026-10-17 on the wholly burned bodies, "a shiny light ... on the edges of their clothing and
    // skin" - the game's own specular and rim light, brightest at the edges, lit a burn up to 3x: work/burns/light_cap.png)
    float light = clamp(dot(dst, float3(0.3, 0.59, 0.11)) / 0.3, 0.12, 1.6);
    float3 seeThrough = dst * (1.0 - c.a + c.rgb * gn.x);
    // (solid, nothing seen through it - user 2026-10-12: "I don't want it see through": the blood's colour unmixed wherever there is
    // blood, only its very edge soft)
    float solid = saturate((c.a - 0.2) * 5.0);
    float3 own = lerp(dst, c.rgb / max(c.a, 0.004) * light * op.y, solid);
    float4 outc = float4(lerp(seeThrough, own, op.x), 1);
    if (aux.g > 0.004)
    {
        // INTO THE HOLE: the eye's ray below the skin, in steps; the hole's depth at each step's place (the same band of cubes)
        float vw = ax > 1.5 ? Vn.z : (ax > 0.5 ? Vn.y : Vn.x);
        float2 vuv = ax > 1.5 ? Vn.xy : (ax > 0.5 ? Vn.xz : Vn.yz);
        float cosv = max(vw * sgn, 0.08);
        float2 slide = vuv / cosv;              // (u, v) moved per unit of depth
        float dmax = at.w;                     // the deepest a hole goes (cube units)
        float stepd = dmax / 14.0;
        // A BURN'S CRATER READ SMOOTHLY (user 2026-10-17: the burned flesh "very low resolution"): its wall is the burn's own picture at the
        // texture's resolution, but where the ray meets it was found 1 mm pixel by 1 mm pixel - its slope drawn in steps. Inside a burn
        // (aux.a's kind, PaintCavity) the depth is read between the pixels, and the place round it too where its neighbours agree (never
        // across its 0 / 1 seam). A gunshot's hole is read as it always was.
        bool burnPx = floor(aux.a * 255.0 + 0.5) >= 15.5;
        if (burnPx)
        {
            float4 al = tex2Dlod(sAuxL, float4(a, 0, 0));
            aux.g = max(al.g, 0.005);
            if (abs(al.b - aux.b) < 0.1) aux.b = al.b;
        }
        float dep = 0, prevDep = 0, cav = aux.g * dmax, prevCav = cav, around = aux.b, wall = aux.a;
        bool hit = false;
        [loop] for (int i = 1; i <= 14 && !hit; ++i)
        {
            prevDep = dep; prevCav = cav;
            dep = stepd * i;
            float2 quv = q.xy - slide * dep;
            float2 cell = floor(quv);
            float2 a2;
            cav = 0;
            if (Page(ToXYZ(float3(cell, cq.z), ax), dir, frac(quv), a2))
            {
                float4 x = tex2Dlod(sAux, float4(a2, 0, 0));
                if (burnPx && x.g > 0.004)
                {
                    float4 xl = tex2Dlod(sAuxL, float4(a2, 0, 0));
                    x.g = xl.g;
                    if (abs(xl.b - x.b) < 0.1) x.b = xl.b;
                }
                cav = x.g * dmax;
                if (x.g > 0.004) { around = x.b; wall = x.a; }
            }
            if (dep >= cav) hit = true;
        }
        // (between the last two steps: where the ray met it)
        float t = saturate((prevCav - prevDep) / max((dep - prevDep) - (cav - prevCav), 1e-4));
        float hd = lerp(prevDep, dep, t);
        float depU = hd * gn.w;                // game units below the skin
        // (aux.a: the blood's type in its low 4 bits, a burn's kind above them - PaintCavity)
        float code = floor(wall * 255.0 + 0.5);
        float burn = floor(code / 16.0);
        float vtex = (wall > 0.5 ? 233.0 : 9.0) + saturate(depU / 1.68) * 221.0;
        float4 wuv = float4((1.0 + frac(around) * 510.0) / 1024.0, vtex / 512.0, 0, 0);
        float3 wc = burn < 0.5 ? tex2Dlod(sWall, wuv).rgb : burn < 1.5 ? tex2Dlod(sBurn1, wuv).rgb : burn < 2.5 ? tex2Dlod(sBurn2, wuv).rgb
                  : burn < 3.5 ? tex2Dlod(sBurn3, wuv).rgb : burn < 4.5 ? tex2Dlod(sBurn4, wuv).rgb : tex2Dlod(sBurn5, wuv).rgb;
        if (!hit) wc = burn < 0.5 ? float3(0.06, 0.004, 0.003) : float3(0.02, 0.016, 0.014);   // (no wall within reach: the track goes on, dark)
        float code0 = floor(aux.a * 255.0 + 0.5);
        wc = BloodRecolour(wc, code0 - floor(code0 / 16.0) * 16.0);
        float ao = 1.0 - 0.7 * saturate(hd / dmax);
        outc = float4(lerp(dst * wc * gn.y * ao, wc * light * op.y * ao, op.x), 1);
    }
    return outc;
}
)HLSL";
    const char PaintSource[] = R"HLSL(static const float3 kBloodRef = float3(0.224, 0.016, 0.000);
float3 BloodTint(float t) { return t < 1.5 ? float3(0.217, 0.204, 0.088) : (t < 2.5 ? float3(0.204, 0.227, 0.001) : float3(0.019, 0.042, 0.058)); }
float3 BloodRecolour(float3 s, float t)
{
    if (t < 0.5) return s;
    float red = max(s.r - max(s.g, s.b), 0.0);
    return saturate(s + red / (kBloodRef.r - kBloodRef.g) * (BloodTint(t) - kBloodRef));
}

sampler2D sSrc : register(s0);
float4 main(float4 c : COLOR0, float2 t : TEXCOORD0) : COLOR0
{
    float4 s = tex2D(sSrc, t);
    float a = lerp(s.a, saturate((s.a - c.g) / max(fwidth(s.a), 0.02) + 0.5), step(0.002, c.g));
    return float4(BloodRecolour(s.rgb, floor(c.b * 255.0 + 0.5)), a * c.a);
}
)HLSL";
    const char HeightSource[] = R"HLSL(
sampler2D sSrc : register(s0);
float4 main(float4 c : COLOR0, float2 t : TEXCOORD0) : COLOR0
{
    float4 s = tex2D(sSrc, t);
    float a = lerp(s.a, saturate((s.a - c.g) / max(fwidth(s.a), 0.02) + 0.5), step(0.002, c.g));
    return float4(c.r, 0, 0, a * c.a);
}
)HLSL";
    const char HeightFlatSource[] = R"HLSL(
float4 main(float4 c : COLOR0) : COLOR0 { return float4(c.r, 0, 0, 1); }
)HLSL";
    const char HoleSource[] = R"HLSL(
float4 main(float4 c : COLOR0) : COLOR0 { return float4(0, c.r, c.g, c.b); }
)HLSL";
    const char TableSource[] = R"HLSL(
float4 main(float4 c : COLOR0) : COLOR0 { return c; }
)HLSL";
    const char SkinSource[] = R"HLSL(
float4 cx : register(c0);
float4 cy : register(c1);
float4 cw : register(c2);
float4 eyeW : register(c3);
float4 rest : register(c4);
float4 dz : register(c5);   // (ours: the projection z A, B and the depth tolerance)
float4 pal[240] : register(c8);
struct VI { float3 p : POSITION; float3 n : NORMAL; float4 w : BLENDWEIGHT; float4 i : BLENDINDICES; };
struct VO { float4 pos : POSITION; float3 P : TEXCOORD0; float3 N : TEXCOORD1; float3 V : TEXCOORD2; float z : TEXCOORD3; };
VO main(VI v)
{
    VO o;
    float4 r0 = 0, r1 = 0, r2 = 0;
    [unroll] for (int k = 0; k < 4; ++k)
    {
        int b = (int)(v.i[k] + 0.5) * 3;
        r0 += pal[b] * v.w[k]; r1 += pal[b + 1] * v.w[k]; r2 += pal[b + 2] * v.w[k];
    }
    float4 p = float4(v.p, 1);
    float4 W = float4(dot(r0, p), dot(r1, p), dot(r2, p), 1);
    float z = dot(cw, W);
    float zb = max(z - (dz.z + dz.w * z), 0.001);   // (ours: the eye's depth, nearer by MODWVR's tolerance, for the hardware test)
    o.pos = float4(dot(cx, W), dot(cy, W), (dz.x * zb + dz.y) * z / zb, z);
    o.P = (v.p - rest.xyz) * rest.w;
    o.N = v.n;
    float3 e = eyeW.xyz - W.xyz;
    o.V = float3(r0.x * e.x + r1.x * e.y + r2.x * e.z, r0.y * e.x + r1.y * e.y + r2.y * e.z, r0.z * e.x + r1.z * e.y + r2.z * e.z);
    o.z = z;
    return o;
}
)HLSL";

    // ---- MODWVR's numbers
    constexpr float    Cube        = 4.33938f;     // 0x10AD54EC: units per cube (62 px: 1 mm a pixel)
    constexpr float    InvCube     = 0.230448f;
    constexpr uint32_t MaxDim      = 64;
    constexpr uint32_t MaxBones    = 80;
    constexpr uint32_t TabWidth    = 4096;
    constexpr uint32_t TileTabSide = 512;
    constexpr int32_t  AtlasSize   = 12288;        // iBodyMapSize
    constexpr float    Gain        = 1.6f;         // fBodyMapGain
    constexpr float    HoleGain    = 1.6f;         // fBodyMapHoleGain
    constexpr float    Opacity     = 1.0f;         // fBodyMapOpacity
    constexpr float    DepthTolA   = 0.3f, DepthTolB = 0.003f;   // nf.zw

    struct Piece {
      bool      inUse = false, fp = false;
      uintptr_t geom = 0, data = 0, inst = 0;
      uint32_t  count = 0;
      std::vector<VrVector3> rest, normals;
      std::vector<uint16_t>  tris;
      std::vector<uintptr_t> bones;
      std::vector<VrGameRotation> skinRot;
      std::vector<VrVector3> skinPos;
      std::vector<float> skinScale;
      std::vector<float> w4, i4;     // 4 per vertex
      VrVector3 origin = { 0.0f, 0.0f, 0.0f };
      int32_t   dim[3] = { 1, 1, 1 };
      uint32_t  base = 0, pages = 0;
      uint32_t  range = 0;                                 // 05/12 round 9: the pages reserved (given back at its release)
      std::chrono::steady_clock::time_point lastUse;       // 05/12 round 9: its last paint (the eviction when the tables are full)
      Com<IDirect3DVertexBuffer9> vb;
      Com<IDirect3DIndexBuffer9>  ib;
      // 23/11: a first-person piece's bones as the game skins them (kept at the arm's placement, in the world)
      std::vector<VrGameRotation> drawnRot;
      std::vector<VrVector3>      drawnPos;
      std::vector<float>          drawnScale;
      bool                        drawnOk = false;
      // 23/11: the shown body sections (a dismembered body's cut-off ones left out of the draw, as MODWVR's)
      uint64_t                    visMask = ~0ull;
      std::vector<uint16_t>       visTris;
      bool                        noneShown = false;
      IDirect3DDevice9* builtFor = nullptr;
      std::string name;
    };

    struct PaintV { float x, y, z, rhw; uint32_t color; float u, v; };
    struct TableWrite { uint32_t index, color; };

    std::recursive_mutex g_lock;
    IDirect3DDevice9* g_device = nullptr;
    IDirect3DDevice9* g_madeFor = nullptr;
    bool g_failed = false, g_dirty = true;
    Com<IDirect3DVertexShader9> g_skinVs;
    Com<IDirect3DPixelShader9>  g_bloodPs, g_paintPs, g_heightPs, g_heightFlatPs, g_holePs, g_tablePs;
    Com<IDirect3DVertexDeclaration9> g_decl;
    // 23/11: the paint passes' own vertex stage (no fixed-function state of the game's in them)
    const char PaintVsSource[] = R"(
      float4 px : register(c0);   // 2 / width, -2 / height
      struct V { float4 p : POSITION; float4 c : COLOR0; float2 t : TEXCOORD0; };
      V main(V i) { V o; o.p = float4(i.p.x * px.x - 1.0, 1.0 + i.p.y * px.y, 0.0, 1.0); o.c = i.c; o.t = i.t; return o; }
    )";
    const D3DVERTEXELEMENT9 PaintElements[] = {
      { 0, 0,  D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
      { 0, 16, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0 },
      { 0, 20, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
      D3DDECL_END()
    };
    Com<IDirect3DVertexShader9> g_paintVs;
    Com<IDirect3DVertexDeclaration9> g_paintDecl;
    Com<IDirect3DSurface9> g_savedRt[3];

    void targetsOff() {
      for (uint32_t i = 0; i < 3; i++) {
        g_savedRt[i] = nullptr;
        g_device->GetRenderTarget(i + 1, &g_savedRt[i]);
        g_device->SetRenderTarget(i + 1, nullptr);
      }

      g_device->SetRenderState(D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
      g_device->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    }

    void targetsBack() {
      for (uint32_t i = 0; i < 3; i++) {
        if (g_savedRt[i] != nullptr)
          g_device->SetRenderTarget(i + 1, g_savedRt[i].ptr());

        g_savedRt[i] = nullptr;
      }
    }
    Com<IDirect3DStateBlock9> g_state;
    Com<IDirect3DTexture9> g_col, g_aux, g_pageTab, g_tileTab, g_scene, g_dummy;
    uint32_t g_sceneW = 0, g_sceneH = 0;
    D3DFORMAT g_sceneFormat = D3DFMT_UNKNOWN;
    std::map<int32_t, Com<IDirect3DTexture9>> g_stamps;
    std::map<int32_t, bool> g_stampTried;

    int32_t  g_perRow = 0, g_S = 0, g_atlH = 1024, g_tabH = 256;
    uint32_t g_pagesUsed = 0, g_tilesUsed = 0, g_slots = 0;
    std::vector<uint32_t> g_freeTiles;
    // 05/12 round 9 (perf-0512; 052325: the tables full, 194,010 refusals): the page ranges and page slots given back by released pieces,
    // the geometries refused while full (not asked again until pages were freed), the session's counts
    std::map<uint32_t, uint32_t> g_freeRanges;              // base -> size
    std::vector<uint16_t> g_freeSlots;
    std::unordered_map<uintptr_t, uint32_t> g_refused;     // geometry -> g_freedGen at its refusal
    uint32_t g_freedGen = 0;
    uint32_t g_built = 0, g_released = 0, g_evicted = 0, g_rangesReused = 0;

    void freeRange(uint32_t base, uint32_t size) {
      if (!size)
        return;

      auto next = g_freeRanges.lower_bound(base);

      // joined with the one after, then the one before
      if (next != g_freeRanges.end() && base + size == next->first) {
        size += next->second;
        next = g_freeRanges.erase(next);
      }

      if (next != g_freeRanges.begin()) {
        auto before = std::prev(next);

        if (before->first + before->second == base) {
          base = before->first;
          size += before->second;
          g_freeRanges.erase(before);
        }
      }

      // the top one lowers the high-water mark
      if (base + size == g_pagesUsed)
        g_pagesUsed = base;
      else
        g_freeRanges[base] = size;
    }

    bool allocRange(uint32_t size, uint32_t& base) {
      auto best = g_freeRanges.end();

      for (auto it = g_freeRanges.begin(); it != g_freeRanges.end(); ++it) {
        if (it->second >= size && (best == g_freeRanges.end() || it->second < best->second))
          best = it;
      }

      if (best != g_freeRanges.end()) {
        base = best->first;
        uint32_t left = best->second - size;
        g_freeRanges.erase(best);

        if (left)
          g_freeRanges[base + size] = left;

        g_rangesReused++;
        return true;
      }

      if (uint64_t(g_pagesUsed) + size > uint64_t(TabWidth) * 4096u)
        return false;

      base = g_pagesUsed;
      g_pagesUsed += size;
      return true;
    }
    std::vector<int32_t>  g_tileOf;                // slot * 4 + quarter -> tile (-1 none)
    std::unordered_map<uint64_t, uint16_t> g_pageOf;
    std::vector<Piece> g_pieces;
    std::unordered_map<uintptr_t, int32_t> g_pieceOf;
    std::vector<TableWrite> g_tableWrites, g_tileWrites;
    std::vector<uint32_t> g_clearTiles;
    std::map<int32_t, std::vector<PaintV>> g_batches[3];   // per pass (colour, height, hole), per stamp code
    uint32_t g_logs = 0, g_drawLogs = 0;

    template<typename T>
    T rd(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
      return value;
    }

    bool compile(const char* source, const char* target, const char* name, Com<BodyMapBlob>& code) {
      static CompileFn compileFn = [] {
        HMODULE module = LoadLibraryA("d3dcompiler_47.dll");
        return module ? reinterpret_cast<CompileFn>(GetProcAddress(module, "D3DCompile")) : nullptr;
      }();

      if (!compileFn) {
        Logger::warn("VR: Body map: [bodymap] d3dcompiler_47.dll not found: no body maps");
        return false;
      }

      BodyMapBlob* blob = nullptr;
      BodyMapBlob* errors = nullptr;
      HRESULT hr = compileFn(source, std::strlen(source), name, nullptr, nullptr, "main", target, 1u << 15, 0, &blob, &errors);

      if (errors) {
        if (FAILED(hr))
          Logger::warn(str::format("VR: Body map: [bodymap] the ", name, " shader did not compile: ", static_cast<const char*>(errors->GetBufferPointer())));

        errors->Release();
      }

      if (FAILED(hr) || !blob)
        return false;

      code = blob;
      blob->Release();
      return true;
    }

    bool makeTarget(uint32_t w, uint32_t h, Com<IDirect3DTexture9>& out) {
      out = nullptr;
      return SUCCEEDED(g_device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &out, nullptr));
    }

    void fill(IDirect3DTexture9* t, const RECT* r) {
      Com<IDirect3DSurface9> s;

      if (t && SUCCEEDED(t->GetSurfaceLevel(0, &s)))
        g_device->ColorFill(s.ptr(), r, 0);
    }

    // 0x10587C20 (CreateBodyMaps) with 0x10590310 (the atlas's size)
    bool prepare() {
      if (g_failed || !g_device)
        return false;

      if (g_madeFor == g_device && g_bloodPs != nullptr)
        return true;

      g_madeFor = g_device;
      int32_t v = std::clamp(AtlasSize, 1024, 16384);
      g_perRow = v / 33;
      g_S = g_perRow * 33;
      g_atlH = 1024;
      g_tabH = 256;
      Com<BodyMapBlob> skin, blood, paint, height, flat, hole, table, paintVs;

      if (!compile(SkinSource, "vs_3_0", "body skin", skin) || !compile(BloodSource, "ps_3_0", "body blood", blood)
       || !compile(PaintSource, "ps_3_0", "body paint", paint) || !compile(HeightSource, "ps_3_0", "body height", height)
       || !compile(HeightFlatSource, "ps_3_0", "body height flat", flat) || !compile(HoleSource, "ps_3_0", "body hole", hole)
       || !compile(TableSource, "ps_3_0", "body table", table) || !compile(PaintVsSource, "vs_3_0", "paint vs", paintVs)) {
        g_failed = true;
        return false;
      }

      const D3DVERTEXELEMENT9 elements[] = {
        { 0, 0,  D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 12, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL, 0 },
        { 0, 24, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDWEIGHT, 0 },
        { 0, 40, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDINDICES, 0 },
        D3DDECL_END()
      };

      if (FAILED(g_device->CreateVertexShader(static_cast<const DWORD*>(skin->GetBufferPointer()), &g_skinVs))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(blood->GetBufferPointer()), &g_bloodPs))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(paint->GetBufferPointer()), &g_paintPs))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(height->GetBufferPointer()), &g_heightPs))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(flat->GetBufferPointer()), &g_heightFlatPs))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(hole->GetBufferPointer()), &g_holePs))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(table->GetBufferPointer()), &g_tablePs))
       || FAILED(g_device->CreateVertexDeclaration(elements, &g_decl))
       || FAILED(g_device->CreateVertexShader(static_cast<const DWORD*>(paintVs->GetBufferPointer()), &g_paintVs))
       || FAILED(g_device->CreateVertexDeclaration(PaintElements, &g_paintDecl))
       || FAILED(g_device->CreateStateBlock(D3DSBT_ALL, &g_state))
       || !makeTarget(TileTabSide, TileTabSide, g_tileTab) || !makeTarget(g_S, g_atlH, g_col) || !makeTarget(g_S, g_atlH, g_aux)
       || !makeTarget(TabWidth, g_tabH, g_pageTab)
       || FAILED(g_device->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_dummy, nullptr))) {
        g_failed = true;
        Logger::warn(str::format("VR: Body map: [bodymap] the body maps could not be made (atlas ", g_S, " x ", g_atlH, ") - no blood on bodies is shown"));
        return false;
      }

      g_dirty = true;
      Logger::info(str::format("VR: Body map: MODWVR's body map made: atlas ", g_S, " x ", g_atlH, " (", g_perRow, " tiles of 33 px a row), page table ",
        TabWidth, " x ", g_tabH, ", tile table 512 x 512, its 8 shaders compiled"));
      return true;
    }

    // ---- the stamp pictures (0x1058F040 / 0x105903E0: id 0 spray, 1-6 entry, 7-12 exit, 13 slash0, 14-17 blunt, 18-37 the energy
    // kinds and fire (id-18: /4 kind, %4 variant), 38-43 burntile, 44-47 bruise)
    IDirect3DTexture9* stamp(int32_t id) {
      auto found = g_stamps.find(id);

      if (found != g_stamps.end())
        return found->second.ptr();

      if (g_stampTried[id])
        return nullptr;

      g_stampTried[id] = true;
      static const char* Kinds[5] = { "laser", "plasma", "alien", "electric", "fire" };
      std::string name = id == 0 ? "Spray\\spray_d" : id <= 6 ? str::format("Wound\\entry", id - 1, "_d") : id <= 12 ? str::format("Wound\\exit", id - 7, "_d")
        : id == 13 ? "Wound\\slash0_d" : id <= 17 ? str::format("Wound\\blunt", id - 14, "_d") : id <= 37 ? str::format("Wound\\", Kinds[(id - 18) / 4], (id - 18) % 4, "_d")
        : id <= 43 ? str::format("Wound\\burntile", id - 38, "_d") : str::format("Wound\\bruise", id - 44, "_d");
      std::string path = "Data\\Textures\\NVVR\\" + name + ".dds";
      HANDLE file = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
      std::vector<uint8_t> bytes;

      if (file != INVALID_HANDLE_VALUE) {
        DWORD size = GetFileSize(file, nullptr), got = 0;

        if (size != INVALID_FILE_SIZE && size > 128) {
          bytes.resize(size);

          if (!ReadFile(file, bytes.data(), size, &got, nullptr) || got != size)
            bytes.clear();
        }

        CloseHandle(file);
      }

      VrImage image;
      Com<IDirect3DTexture9> tex;

      if (!bytes.empty() && vrDecodeDds(bytes.data(), bytes.size(), image) && image.width && image.height
       && SUCCEEDED(g_device->CreateTexture(image.width, image.height, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nullptr))) {
        std::vector<uint32_t> level = image.pixels;
        uint32_t w = image.width, h = image.height;
        bool ok = true;

        for (DWORD l = 0; l < tex->GetLevelCount() && ok; l++) {
          D3DLOCKED_RECT lock;

          if (!(ok = SUCCEEDED(tex->LockRect(l, &lock, nullptr, 0))))
            break;

          for (uint32_t y = 0; y < h; y++)
            std::memcpy(static_cast<uint8_t*>(lock.pBits) + size_t(y) * lock.Pitch, &level[size_t(y) * w], w * 4u);

          tex->UnlockRect(l);
          uint32_t nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
          std::vector<uint32_t> next(size_t(nw) * nh);

          for (uint32_t y = 0; y < nh; y++) {
            for (uint32_t x = 0; x < nw; x++) {
              uint32_t sum[4] = { };

              for (uint32_t k = 0; k < 4; k++) {
                uint32_t sx = std::min(w - 1, x * 2 + (k & 1)), sy = std::min(h - 1, y * 2 + (k >> 1));
                uint32_t v = level[size_t(sy) * w + sx];

                for (uint32_t ch = 0; ch < 4; ch++)
                  sum[ch] += (v >> (8 * ch)) & 0xFF;
              }

              next[size_t(y) * nw + x] = ((sum[3] / 4) << 24) | ((sum[2] / 4) << 16) | ((sum[1] / 4) << 8) | (sum[0] / 4);
            }
          }

          level.swap(next);
          w = nw;
          h = nh;
        }

        if (ok) {
          g_stamps[id] = tex;
          return tex.ptr();
        }
      }

      Logger::warn(str::format("VR: Body map: [bodymap] the picture ", path, " did not load"));
      return nullptr;
    }

    // ---- pages and tiles (0x1058A1D0 key, 0x1058A240 page, 0x105916C0 its entry, 0x10591B20 quarter, 0x10591CA0 its entry)
    int32_t getPage(int32_t piece, uint32_t dir, int32_t cx, int32_t cy, int32_t cz) {
      Piece& p = g_pieces[piece];

      if (cx < 0 || cy < 0 || cz < 0 || cx >= p.dim[0] || cy >= p.dim[1] || cz >= p.dim[2])
        return -1;

      uint64_t key = (uint64_t(piece) << 40) | (uint64_t(dir) << 32) | (uint64_t(cx & 0x3FF) << 20) | (uint64_t(cy & 0x3FF) << 10) | uint64_t(cz & 0x3FF);
      auto found = g_pageOf.find(key);

      if (found != g_pageOf.end())
        return found->second;

      uint16_t slot;

      // 05/12 round 9: a slot given back by a released piece first
      if (!g_freeSlots.empty()) {
        slot = g_freeSlots.back();
        g_freeSlots.pop_back();
      } else {
        if (g_slots >= 0xFFFF)
          return -1;

        slot = uint16_t(g_slots++);
        g_tileOf.resize(size_t(g_slots) * 4, -1);
      }

      g_pageOf.emplace(key, slot);
      p.pages++;
      uint32_t index = p.base + ((uint32_t(cz) * p.dim[1] + uint32_t(cy)) * p.dim[0] + uint32_t(cx)) * 6 + dir;
      g_tableWrites.push_back({ index, 0xFF0000FFu | (uint32_t(slot & 0xFF) << 16) | (uint32_t((slot >> 8) & 0xFF) << 8) });
      return slot;
    }

    int32_t getQuarter(uint16_t slot, uint32_t q) {
      int32_t& tile = g_tileOf[size_t(slot) * 4 + q];

      if (tile >= 0)
        return tile;

      uint32_t maxTiles = uint32_t(g_perRow) * uint32_t(g_perRow);
      uint32_t t;

      if (!g_freeTiles.empty()) {
        t = g_freeTiles.back();
        g_freeTiles.pop_back();
      } else if (g_tilesUsed < maxTiles) {
        t = g_tilesUsed++;
      } else {
        return -1;
      }

      tile = int32_t(t);
      g_clearTiles.push_back(t);
      g_tileWrites.push_back({ uint32_t(slot) * 4 + q, 0xFF000000u | ((t & 0xFF) << 16) | (((t >> 8) & 0xFF) << 8) | ((t >> 16) & 0xFF) });
      return tile;
    }

    // ---- triangle / box overlap (separating axes), MODWVR's 0x10592010 / 0x105921F0
    bool triBox(const VrVector3 t[3], const VrVector3& lo, const VrVector3& hi) {
      VrVector3 c = (lo + hi) * 0.5f, h = (hi - lo) * 0.5f;
      VrVector3 v[3] = { t[0] - c, t[1] - c, t[2] - c };
      const float* hv = &h.x;

      for (int a = 0; a < 3; a++) {
        float mn = std::min({ (&v[0].x)[a], (&v[1].x)[a], (&v[2].x)[a] }), mx = std::max({ (&v[0].x)[a], (&v[1].x)[a], (&v[2].x)[a] });

        if (mn > hv[a] || mx < -hv[a])
          return false;
      }

      VrVector3 e[3] = { v[1] - v[0], v[2] - v[1], v[0] - v[2] };
      VrVector3 n = { e[0].y * e[1].z - e[0].z * e[1].y, e[0].z * e[1].x - e[0].x * e[1].z, e[0].x * e[1].y - e[0].y * e[1].x };
      float r = h.x * std::fabs(n.x) + h.y * std::fabs(n.y) + h.z * std::fabs(n.z);

      if (std::fabs(vrDot(n, v[0])) > r)
        return false;

      for (int i = 0; i < 3; i++) {
        for (int a = 0; a < 3; a++) {
          VrVector3 axis = a == 0 ? VrVector3 { 0.0f, -e[i].z, e[i].y } : a == 1 ? VrVector3 { e[i].z, 0.0f, -e[i].x } : VrVector3 { -e[i].y, e[i].x, 0.0f };
          float p0 = vrDot(axis, v[0]), p1 = vrDot(axis, v[1]), p2 = vrDot(axis, v[2]);
          float rr = h.x * std::fabs(axis.x) + h.y * std::fabs(axis.y) + h.z * std::fabs(axis.z);

          if (std::min({ p0, p1, p2 }) > rr || std::max({ p0, p1, p2 }) < -rr)
            return false;
        }
      }

      return true;
    }

    struct ClipV { float x, y, u, v, h, c0, c1, c2; };

    std::vector<ClipV> clipTo(std::vector<ClipV> poly, float x0, float y0, float x1, float y1) {
      auto pass = [&] (auto inside, auto cut) {
        std::vector<ClipV> out;

        for (size_t i = 0; i < poly.size(); i++) {
          const ClipV& a = poly[i];
          const ClipV& b = poly[(i + 1) % poly.size()];
          bool ia = inside(a), ib = inside(b);

          if (ia)
            out.push_back(a);

          if (ia != ib) {
            float t = cut(a, b);
            ClipV m;
            m.x = a.x + (b.x - a.x) * t; m.y = a.y + (b.y - a.y) * t; m.u = a.u + (b.u - a.u) * t; m.v = a.v + (b.v - a.v) * t;
            m.h = a.h + (b.h - a.h) * t; m.c0 = a.c0 + (b.c0 - a.c0) * t; m.c1 = a.c1 + (b.c1 - a.c1) * t; m.c2 = a.c2 + (b.c2 - a.c2) * t;
            out.push_back(m);
          }
        }

        poly.swap(out);
      };

      pass([&] (const ClipV& p) { return p.x >= x0; }, [&] (const ClipV& a, const ClipV& b) { return (x0 - a.x) / (b.x - a.x); });
      if (poly.size() >= 3) pass([&] (const ClipV& p) { return p.x <= x1; }, [&] (const ClipV& a, const ClipV& b) { return (x1 - a.x) / (b.x - a.x); });
      if (poly.size() >= 3) pass([&] (const ClipV& p) { return p.y >= y0; }, [&] (const ClipV& a, const ClipV& b) { return (y0 - a.y) / (b.y - a.y); });
      if (poly.size() >= 3) pass([&] (const ClipV& p) { return p.y <= y1; }, [&] (const ClipV& a, const ClipV& b) { return (y1 - a.y) / (b.y - a.y); });
      return poly;
    }

    uint32_t byte(float v) {
      return uint32_t(std::clamp(int32_t(v * 255.0f + 0.5f), 0, 255));
    }

    // ---- growing (0x10589460 atlas, 0x105897C0 page table), on the render thread before the paints
    bool grow() {
      int32_t rows = int32_t((g_tilesUsed + uint32_t(g_perRow) - 1) / uint32_t(g_perRow));
      int32_t want = std::clamp(((rows + 31) * 33) & ~1023, 1024, g_S);

      if (want > g_atlH) {
        Com<IDirect3DTexture9> col, aux;

        if (!makeTarget(g_S, want, col) || !makeTarget(g_S, want, aux)) {
          Logger::warn(str::format("VR: Body map: [bodymap] the atlas could not be made taller (", g_S, " x ", g_atlH, " -> ", g_S, " x ", want, ")"));
          return false;
        }

        RECT r = { 0, 0, g_S, g_atlH };
        Com<IDirect3DSurface9> a, b;

        for (auto pair : { std::make_pair(g_col.ptr(), col.ptr()), std::make_pair(g_aux.ptr(), aux.ptr()) }) {
          if (SUCCEEDED(pair.first->GetSurfaceLevel(0, &a)) && SUCCEEDED(pair.second->GetSurfaceLevel(0, &b))) {
            fill(pair.second, nullptr);

            if (!g_dirty)
              g_device->StretchRect(a.ptr(), &r, b.ptr(), &r, D3DTEXF_NONE);
          }

          a = nullptr;
          b = nullptr;
        }

        g_col = col;
        g_aux = aux;
        g_atlH = want;
        Logger::info(str::format("VR: Body map: after the body blood atlas was made taller: ", g_S, " x ", g_atlH));
      }

      int32_t tabRows = std::clamp(int32_t(((g_pagesUsed + 4095) >> 12) + 255) & ~255, 256, 4096);

      if (tabRows > g_tabH) {
        Com<IDirect3DTexture9> tab;

        if (!makeTarget(TabWidth, tabRows, tab))
          return false;

        fill(tab.ptr(), nullptr);
        RECT r = { 0, 0, LONG(TabWidth), g_tabH };
        Com<IDirect3DSurface9> a, b;

        if (!g_dirty && SUCCEEDED(g_pageTab->GetSurfaceLevel(0, &a)) && SUCCEEDED(tab->GetSurfaceLevel(0, &b)))
          g_device->StretchRect(a.ptr(), &r, b.ptr(), &r, D3DTEXF_NONE);

        g_pageTab = tab;
        g_tabH = tabRows;
      }

      return true;
    }

    // 23/11: the diagnostic: the stamp's coverage in its new tiles (colour alpha > 0.2) and the height written (aux alpha or red)
    bool g_diagWanted = false;
    uint32_t g_diagDone = 0;
    std::vector<uint32_t> g_diagTiles;

    void diagnoseTiles() {
      Com<IDirect3DSurface9> small, sys, col, aux;
      uint64_t texels = 0, covered = 0, solid = 0, height = 0;

      if (SUCCEEDED(g_device->CreateRenderTarget(33, 33, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &small, nullptr))
       && SUCCEEDED(g_device->CreateOffscreenPlainSurface(33, 33, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr))
       && SUCCEEDED(g_col->GetSurfaceLevel(0, &col)) && SUCCEEDED(g_aux->GetSurfaceLevel(0, &aux))) {
        for (uint32_t t : g_diagTiles) {
          RECT r = { LONG((t % uint32_t(g_perRow)) * 33), LONG((t / uint32_t(g_perRow)) * 33), 0, 0 };
          r.right = r.left + 33;
          r.bottom = r.top + 33;

          for (uint32_t which = 0; which < 2; which++) {
            D3DLOCKED_RECT lock;

            if (FAILED(g_device->StretchRect(which ? aux.ptr() : col.ptr(), &r, small.ptr(), nullptr, D3DTEXF_NONE))
             || FAILED(g_device->GetRenderTargetData(small.ptr(), sys.ptr())) || FAILED(sys->LockRect(&lock, nullptr, D3DLOCK_READONLY)))
              continue;

            for (uint32_t y = 1; y < 32; y++) {
              const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(lock.pBits) + size_t(y) * lock.Pitch);

              for (uint32_t x = 1; x < 32; x++) {
                uint32_t a = row[x] >> 24, red = (row[x] >> 16) & 0xFF;

                if (which) {
                  height += (red || a) ? 1 : 0;
                } else {
                  texels++;
                  covered += a > 51 ? 1 : 0;
                  solid += a > 230 ? 1 : 0;
                }
              }
            }

            sys->UnlockRect();
          }
        }
      }

      Logger::info(str::format("VR: Body map: DIAGNOSTIC of an NPC wound's paint: ", g_diagTiles.size(), " new tiles, ", texels, " texels: colour alpha > 0.2 on ",
        texels ? 100.0 * double(covered) / double(texels) : 0.0, " %, > 0.9 on ", texels ? 100.0 * double(solid) / double(texels) : 0.0,
        " %; aux written on ", texels ? 100.0 * double(height) / double(texels) : 0.0, " % (MODWVR's entry stamp covers ~15-40 % of its ring; a filled disc ~100 %)"));
      g_diagTiles.clear();
      g_diagWanted = false;
      g_diagDone++;
    }

    void setTarget(IDirect3DTexture9* t, uint32_t& w, uint32_t& h) {
      Com<IDirect3DSurface9> s;
      t->GetSurfaceLevel(0, &s);
      g_device->SetRenderTarget(0, s.ptr());
      D3DSURFACE_DESC d;
      s->GetDesc(&d);
      w = d.Width;
      h = d.Height;
      D3DVIEWPORT9 vp = { 0, 0, w, h, 0.0f, 1.0f };
      g_device->SetViewport(&vp);
      float px[4] = { 2.0f / float(w), -2.0f / float(h), 0.0f, 0.0f };
      g_device->SetVertexShaderConstantF(0, px, 1);
    }

    void tableQuads(const std::vector<TableWrite>& writes, uint32_t width, std::vector<PaintV>& out) {
      for (const TableWrite& w : writes) {
        float x = float(w.index % width), y = float(w.index / width);
        PaintV a = { x - 0.5f, y - 0.5f, 0.0f, 1.0f, w.color, 0.0f, 0.0f }, b = a, c = a, d = a;
        b.x += 1.0f; c.y += 1.0f; d.x += 1.0f; d.y += 1.0f;
        out.insert(out.end(), { a, b, c, b, d, c });
      }
    }

    // ---- the frame's paints drawn (0x1058A500): grow, clear, tables ("body table"), then colour / height / hole
    void flush() {
      bool any = g_dirty || !g_tableWrites.empty() || !g_tileWrites.empty() || !g_clearTiles.empty();

      for (auto& b : g_batches)
        any = any || !b.empty();

      if (!any || !grow())
        return;

      g_state->Capture();
      Com<IDirect3DSurface9> rt0, ds;
      g_device->GetRenderTarget(0, &rt0);
      g_device->GetDepthStencilSurface(&ds);
      g_device->SetDepthStencilSurface(nullptr);

      if (g_dirty) {
        fill(g_col.ptr(), nullptr);
        fill(g_aux.ptr(), nullptr);
        fill(g_pageTab.ptr(), nullptr);
        fill(g_tileTab.ptr(), nullptr);
        g_dirty = false;
      }

      for (uint32_t t : g_clearTiles) {
        RECT r = { LONG((t % uint32_t(g_perRow)) * 33), LONG((t / uint32_t(g_perRow)) * 33), 0, 0 };
        r.right = r.left + 33;
        r.bottom = r.top + 33;
        fill(g_col.ptr(), &r);
        fill(g_aux.ptr(), &r);
      }

      // 23/11: the diagnostic's tiles (the ones this paint takes)
      if (g_diagWanted && g_diagTiles.empty())
        g_diagTiles.assign(g_clearTiles.begin(), g_clearTiles.begin() + std::min<size_t>(64, g_clearTiles.size()));

      g_clearTiles.clear();
      // 23/11: our own vertex stage (DXVK's fixed-function one took the game's texture-stage states: the stamps' UVs went astray)
      g_device->SetVertexShader(g_paintVs.ptr());
      g_device->SetVertexDeclaration(g_paintDecl.ptr());
      targetsOff();
      g_device->SetRenderState(D3DRS_ZENABLE, FALSE);
      g_device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
      g_device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
      g_device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
      g_device->SetRenderState(D3DRS_FOGENABLE, FALSE);
      g_device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
      g_device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
      g_device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
      g_device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
      g_device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
      uint32_t w = 0, h = 0;
      std::vector<PaintV> quads;

      if (!g_tableWrites.empty()) {
        setTarget(g_pageTab.ptr(), w, h);
        g_device->SetPixelShader(g_tablePs.ptr());
        tableQuads(g_tableWrites, TabWidth, quads);
        g_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(quads.size() / 3), quads.data(), sizeof(PaintV));
        g_tableWrites.clear();
        quads.clear();
      }

      if (!g_tileWrites.empty()) {
        setTarget(g_tileTab.ptr(), w, h);
        g_device->SetPixelShader(g_tablePs.ptr());
        tableQuads(g_tileWrites, TileTabSide, quads);
        g_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(quads.size() / 3), quads.data(), sizeof(PaintV));
        g_tileWrites.clear();
        quads.clear();
      }

      for (uint32_t s = 0; s < 16; s++) {
        g_device->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        g_device->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        g_device->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        g_device->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, FALSE);
      }

      g_device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
      g_device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
      g_device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
      g_device->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0);
      g_device->SetSamplerState(0, D3DSAMP_MIPMAPLODBIAS, 0);

      // colour: "body paint", alpha blended (SRCALPHA / INVSRCALPHA; alpha ONE / INVSRCALPHA)
      if (!g_batches[0].empty()) {
        setTarget(g_col.ptr(), w, h);
        g_device->SetPixelShader(g_paintPs.ptr());
        g_device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        g_device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
        g_device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        g_device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        g_device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, TRUE);
        g_device->SetRenderState(D3DRS_SRCBLENDALPHA, D3DBLEND_ONE);
        g_device->SetRenderState(D3DRS_DESTBLENDALPHA, D3DBLEND_INVSRCALPHA);
        g_device->SetRenderState(D3DRS_BLENDOPALPHA, D3DBLENDOP_ADD);

        for (auto& [code, v] : g_batches[0]) {
          IDirect3DTexture9* t = stamp(code);

          if (t && v.size() >= 3) {
            g_device->SetTexture(0, t);
            g_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(v.size() / 3), v.data(), sizeof(PaintV));
          }
        }

        g_device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
        g_device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
      }

      // height: aux.r, alpha test > 40, R only ("body height" with the stamp, "body height flat" for code 0x30)
      if (!g_batches[1].empty()) {
        setTarget(g_aux.ptr(), w, h);
        g_device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED);
        g_device->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
        g_device->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATER);
        g_device->SetRenderState(D3DRS_ALPHAREF, 40);

        for (auto& [code, v] : g_batches[1]) {
          IDirect3DTexture9* t = code >= 0x30 ? nullptr : stamp(code);

          if (v.size() < 3 || (code < 0x30 && !t))
            continue;

          g_device->SetPixelShader(code >= 0x30 ? g_heightFlatPs.ptr() : g_heightPs.ptr());
          g_device->SetTexture(0, t);
          g_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(v.size() / 3), v.data(), sizeof(PaintV));
        }

        g_device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
      }

      // the hole: aux g b a, BLENDOP MAX (ONE / ONE)
      if (!g_batches[2].empty()) {
        setTarget(g_aux.ptr(), w, h);
        g_device->SetPixelShader(g_holePs.ptr());
        g_device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
        g_device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        g_device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_MAX);
        g_device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
        g_device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);

        for (auto& [code, v] : g_batches[2]) {
          if (v.size() >= 3)
            g_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(v.size() / 3), v.data(), sizeof(PaintV));
        }
      }

      for (auto& b : g_batches)
        b.clear();

      if (g_diagWanted && !g_diagTiles.empty())
        diagnoseTiles();

      g_device->SetTexture(0, nullptr);
      g_state->Apply();
      g_device->SetRenderTarget(0, rt0.ptr());
      g_device->SetDepthStencilSurface(ds.ptr());
      targetsBack();
    }

    // 23/11: MODWVR's shown sections (0x1058F150 the mask, 0x1058EE00 / 0x1058F260 the index buffer of the shown partitions only)
    void updateSections(Piece& p) {
      if (!VrGameMemory::readable(p.inst + 0x38, 8))
        return;

      uint32_t  n    = rd<uint32_t>(p.inst, 0x34);
      uintptr_t list = rd<uintptr_t>(p.inst, 0x38);

      if (!n || n > 64 || !list || !VrGameMemory::readable(list, n * 4))
        return;

      uint64_t mask = 0;

      for (uint32_t k = 0; k < n; k++)
        mask |= (rd<uint8_t>(list, 4 * k) & 1) ? (1ull << k) : 0ull;

      if (mask == p.visMask)
        return;

      p.visMask = mask;
      p.visTris.clear();
      p.noneShown = mask == 0;
      p.builtFor = nullptr;   // its buffers made again
      uint64_t all = n == 64 ? ~0ull : ((1ull << n) - 1);

      if (mask == all || !mask)
        return;

      uintptr_t part = VrGameMemory::readable(p.inst + 0x0C, 4) ? rd<uintptr_t>(p.inst, 0x0C) : 0;
      uint32_t  count = part && VrGameMemory::readable(part + 0x0C, 4) ? rd<uint32_t>(part, 0x08) : 0;
      uintptr_t parts = count ? rd<uintptr_t>(part, 0x0C) : 0;
      uint32_t  dataTris = rd<uint16_t>(p.data, 0x40);
      uint32_t  stride = 0;

      for (uint32_t s : { 0x2Cu, 0x30u }) {
        if (stride || count != n || !parts || !VrGameMemory::readable(parts, count * s))
          continue;

        uint32_t sum = 0;

        for (uint32_t i = 0; i < count; i++)
          sum += rd<uint16_t>(parts + i * s, 0x1E);

        if (sum == dataTris)
          stride = s;
      }

      static uint32_t s_logs = 0;

      if (!stride) {
        if (s_logs++ < 8)
          Logger::warn(str::format("VR: Body map: the piece '", p.name, "' has sections hidden but its partitions could not be read (", count, " of ", n,
            "): its blood drawn on all of it"));
        return;
      }

      for (uint32_t i = 0; i < count; i++) {
        if (!(mask & (1ull << i)))
          continue;

        uintptr_t P    = parts + i * stride;
        uintptr_t vmap = rd<uintptr_t>(P, 0x0C);
        uintptr_t tl   = rd<uintptr_t>(P, 0x14);
        uintptr_t sl   = rd<uintptr_t>(P, 0x18);
        uint32_t  nv   = rd<uint16_t>(P, 0x1C);
        uint32_t  nt   = rd<uint16_t>(P, 0x1E);
        uint32_t  ns   = rd<uint16_t>(P, 0x22);

        if (!vmap || !tl || !nv || !VrGameMemory::readable(vmap, nv * 2))
          continue;

        auto put = [&] (uint32_t a, uint32_t b, uint32_t c2) {
          if (a >= nv || b >= nv || c2 >= nv)
            return;

          uint16_t x = rd<uint16_t>(vmap, 2 * a), y = rd<uint16_t>(vmap, 2 * b), z = rd<uint16_t>(vmap, 2 * c2);

          if (x < p.count && y < p.count && z < p.count)
            p.visTris.insert(p.visTris.end(), { x, y, z });
        };

        if (!ns) {
          if (VrGameMemory::readable(tl, nt * 6)) {
            for (uint32_t t = 0; t < nt; t++)
              put(rd<uint16_t>(tl, 6 * t), rd<uint16_t>(tl, 6 * t + 2), rd<uint16_t>(tl, 6 * t + 4));
          }
        } else if (sl && VrGameMemory::readable(sl, ns * 2)) {
          uint32_t total = 0;

          for (uint32_t k = 0; k < ns; k++)
            total += rd<uint16_t>(sl, 2 * k);

          if (VrGameMemory::readable(tl, total * 2)) {
            uint32_t at = 0;

            for (uint32_t k = 0; k < ns; k++) {
              uint32_t len = rd<uint16_t>(sl, 2 * k);

              for (uint32_t j = 2; j < len; j++) {
                uint32_t a = rd<uint16_t>(tl, 2 * (at + j - 2)), b = rd<uint16_t>(tl, 2 * (at + j - 1)), c2 = rd<uint16_t>(tl, 2 * (at + j));

                if (a == b || b == c2 || a == c2)
                  continue;

                if (j & 1)
                  put(b, a, c2);
                else
                  put(a, b, c2);
              }

              at += len;
            }
          }
        }
      }

      p.noneShown = p.visTris.empty();

      if (s_logs++ < 12)
        Logger::info(str::format("VR: Body map: the piece '", p.name, "' drawn only on its shown body sections (MODWVR's): ", p.visTris.size() / 3, " of ",
          p.tris.size() / 3, " triangles"));
    }

    // ---- a piece's buffers (0x105823E0): rest positions, normals, its 4 heaviest weights and their (compacted) bones
    bool buffers(Piece& p) {
      if (p.builtFor == g_device && p.vb != nullptr)
        return true;

      p.vb = nullptr;
      p.ib = nullptr;
      p.builtFor = g_device;

      if (FAILED(g_device->CreateVertexBuffer(p.count * 56, D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &p.vb, nullptr))
       || FAILED(g_device->CreateIndexBuffer(UINT((p.visTris.empty() ? p.tris : p.visTris).size() * 2), D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &p.ib, nullptr)))
        return false;

      float* v = nullptr;

      if (FAILED(p.vb->Lock(0, 0, reinterpret_cast<void**>(&v), 0)))
        return false;

      for (uint32_t i = 0; i < p.count; i++, v += 14) {
        std::memcpy(v, &p.rest[i], 12);
        std::memcpy(v + 3, &p.normals[i], 12);
        std::memcpy(v + 6, &p.w4[i * 4], 16);
        std::memcpy(v + 10, &p.i4[i * 4], 16);
      }

      p.vb->Unlock();
      void* ix = nullptr;

      if (FAILED(p.ib->Lock(0, 0, &ix, 0)))
        return false;

      const std::vector<uint16_t>& drawnTris = p.visTris.empty() ? p.tris : p.visTris;
      std::memcpy(ix, drawnTris.data(), drawnTris.size() * 2);
      p.ib->Unlock();
      return true;
    }

    // 0x105892B0: the piece still the same geometry (its data and skin the same, attached)
    bool stillThere(const Piece& p) {
      return VrGameMemory::readable(p.geom, VrGame::GeometrySkinInstance + 4) && rd<uintptr_t>(p.geom, 0xB8) == p.data
        && rd<uintptr_t>(p.geom, VrGame::GeometrySkinInstance) == p.inst && rd<uintptr_t>(p.geom, VrGame::ObjectParent) != 0;
    }

    // 0x10588880: a piece let go, its pages' tiles freed (cleared on the next flush)
    void release(int32_t index) {
      Piece& p = g_pieces[index];

      for (auto it = g_pageOf.begin(); it != g_pageOf.end();) {
        if (int32_t(it->first >> 40) != index) {
          ++it;
          continue;
        }

        uint16_t slot = it->second;
        // 05/12 round 9: its page-table entry cleared (alpha 0: no page) and its slot given back
        uint64_t key = it->first;
        uint32_t dir = uint32_t(key >> 32) & 0xFF, cx = uint32_t(key >> 20) & 0x3FF, cy = uint32_t(key >> 10) & 0x3FF, cz = uint32_t(key) & 0x3FF;
        g_tableWrites.push_back({ p.base + ((cz * uint32_t(p.dim[1]) + cy) * uint32_t(p.dim[0]) + cx) * 6 + dir, 0 });
        g_freeSlots.push_back(slot);

        for (uint32_t q = 0; q < 4; q++) {
          int32_t& t = g_tileOf[size_t(slot) * 4 + q];

          if (t >= 0) {
            g_freeTiles.push_back(uint32_t(t));
            g_clearTiles.push_back(uint32_t(t));
            g_tileWrites.push_back({ uint32_t(slot) * 4 + q, 0 });
            t = -1;
          }
        }

        it = g_pageOf.erase(it);
      }

      g_pieceOf.erase(p.geom);
      // 05/12 round 9: its page range given back (before, kept for the session: the tables filled in long fights)
      freeRange(p.base, p.range);

      if (p.range) {
        g_freedGen++;
        g_released++;
      }

      p = Piece();
    }

    // The draw (0x10583A40): MODWVR's states, its samplers, its constants; one indexed draw per piece
    void draw(const VrGameCameraState& cam, bool fp, const VrVector3& shift) {
      std::lock_guard<std::recursive_mutex> lock(g_lock);
      bool any = false;

      for (int32_t i = 0; i < int32_t(g_pieces.size()); i++) {
        Piece& p = g_pieces[i];

        if (!p.inUse)
          continue;

        if (!stillThere(p)) {
          if (g_logs++ < 20)
            Logger::info(str::format("VR: Body map: the piece '", p.name, "' is gone - its blood let go"));

          release(i);
          continue;
        }

        any = any || (p.fp == fp && p.pages > 0);
      }

      if (!g_device || !any || !prepare())
        return;

      flush();

      VrVector3 forward = { cam.rotation[0], cam.rotation[3], cam.rotation[6] };
      VrVector3 up      = { cam.rotation[1], cam.rotation[4], cam.rotation[7] };
      VrVector3 right   = { cam.rotation[2], cam.rotation[5], cam.rotation[8] };
      VrVector3 eye     = { cam.translation[0], cam.translation[1], cam.translation[2] };
      eye = eye - shift;
      float l = cam.frustum[0], r = cam.frustum[1], t = cam.frustum[2], b = cam.frustum[3], n = cam.frustum[4], f = cam.frustum[5];

      if (!(r - l > 1e-5f) || !(t - b > 1e-5f) || !(f - n > 1e-3f))
        return;

      g_state->Capture();
      Com<IDirect3DSurface9> rt;

      if (FAILED(g_device->GetRenderTarget(0, &rt)) || rt == nullptr) {
        g_state->Apply();
        return;
      }

      // sScene: the eye's picture copied (MODWVR copies only the bodies' rectangle)
      D3DSURFACE_DESC desc;
      rt->GetDesc(&desc);

      if (g_scene == nullptr || g_sceneW != desc.Width || g_sceneH != desc.Height || g_sceneFormat != desc.Format) {
        g_scene = nullptr;
        g_sceneW = desc.Width;
        g_sceneH = desc.Height;
        g_sceneFormat = desc.Format;

        if (FAILED(g_device->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT, &g_scene, nullptr)))
          g_scene = nullptr;
      }

      Com<IDirect3DSurface9> sceneSurface;

      if (g_scene == nullptr || FAILED(g_scene->GetSurfaceLevel(0, &sceneSurface))
       || FAILED(g_device->StretchRect(rt.ptr(), nullptr, sceneSurface.ptr(), nullptr, D3DTEXF_NONE))) {
        if (g_drawLogs++ < 5)
          Logger::warn(str::format("VR: Body map: [bodymap] the eye's picture (", desc.Width, "x", desc.Height, " format ", int(desc.Format), ") could not be copied - no blood on bodies this eye"));

        g_state->Apply();
        return;
      }

      g_device->SetRenderTarget(0, rt.ptr());
      targetsOff();
      g_device->SetRenderState(D3DRS_ZENABLE, TRUE);
      g_device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
      g_device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
      g_device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
      g_device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
      g_device->SetRenderState(D3DRS_FOGENABLE, FALSE);
      g_device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
      g_device->SetRenderState(D3DRS_CLIPPING, TRUE);
      g_device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
      g_device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
      g_device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
      g_device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
      g_device->SetRenderState(D3DRS_DEPTHBIAS, 0);
      g_device->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
      g_device->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
      g_device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
      g_device->SetVertexDeclaration(g_decl.ptr());
      g_device->SetStreamSourceFreq(0, 1);
      g_device->SetStreamSourceFreq(1, 1);
      g_device->SetVertexShader(g_skinVs.ptr());
      g_device->SetPixelShader(g_bloodPs.ptr());

      auto sampler = [&] (uint32_t s, IDirect3DBaseTexture9* tex, bool linear) {
        g_device->SetTexture(s, tex);
        g_device->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        g_device->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        g_device->SetSamplerState(s, D3DSAMP_MINFILTER, linear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
        g_device->SetSamplerState(s, D3DSAMP_MAGFILTER, linear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
        g_device->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        g_device->SetSamplerState(s, D3DSAMP_MAXMIPLEVEL, 0);
        g_device->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, FALSE);
      };

      sampler(0, g_dummy.ptr(), false);
      sampler(1, g_pageTab.ptr(), false);
      sampler(2, g_col.ptr(), true);
      sampler(3, g_aux.ptr(), false);
      sampler(4, stamp(1), true);
      sampler(5, g_scene.ptr(), false);
      sampler(6, stamp(0x12), true);
      sampler(7, stamp(0x16), true);
      sampler(8, stamp(0x1A), true);
      sampler(9, stamp(0x1E), true);
      sampler(10, stamp(0x22), true);
      sampler(11, g_aux.ptr(), true);
      sampler(12, g_tileTab.ptr(), false);

      // VS c0..c3 (0x10584942): the eye's projection rows, NDC z ours (c5)
      float vsc[6][4] = {
        { (2.0f * right.x - (r + l) * forward.x) / (r - l), (2.0f * right.y - (r + l) * forward.y) / (r - l), (2.0f * right.z - (r + l) * forward.z) / (r - l),
          (2.0f * -vrDot(right, eye) - (r + l) * -vrDot(forward, eye)) / (r - l) },
        { (2.0f * up.x - (t + b) * forward.x) / (t - b), (2.0f * up.y - (t + b) * forward.y) / (t - b), (2.0f * up.z - (t + b) * forward.z) / (t - b),
          (2.0f * -vrDot(up, eye) - (t + b) * -vrDot(forward, eye)) / (t - b) },
        { forward.x, forward.y, forward.z, -vrDot(forward, eye) },
        { eye.x, eye.y, eye.z, 1.0f },
        { 0.0f, 0.0f, 0.0f, 0.0f },
        { f / (f - n), -n * f / (f - n), DepthTolA, DepthTolB },
      };
      g_device->SetVertexShaderConstantF(0, &vsc[0][0], 4);
      g_device->SetVertexShaderConstantF(5, &vsc[5][0], 1);

      // PS c0..c7 (0x10584BA9); nf.z 1e9: its own depth test off (ours is the hardware's)
      float psc[8][4] = {
        { n, f, 1e9f, 0.0f },
        { float(TabWidth), 1.0f / float(TabWidth), 1.0f / float(g_tabH), 0.0f },
        { 0.0f, 1.0f, 1.0f, 1.0f },
        { float(g_perRow), 1.0f / float(g_S), 0.2419355f, 0.5761f },
        { Gain, HoleGain, 0.0f, Cube },
        { 1.0f, 1.0f, 0.0f, 0.0f },
        { std::clamp(Opacity, 0.0f, 1.0f), 1.0f, 1.0f / float(desc.Width), 1.0f / float(desc.Height) },
        { 1.0f / float(g_S), 1.0f / float(g_atlH), 0.0f, 0.0f },
      };
      g_device->SetPixelShaderConstantF(0, &psc[0][0], 8);
      uint32_t drawn = 0;

      for (Piece& p : g_pieces) {
        // 24/11 (streaks off cut-off parts): a piece the game does not draw (culled, or a parent up to its root) not drawn either
        if (p.inUse && p.pages) {
          bool culled = false;

          for (uintptr_t at = p.geom, depth = 0; at && depth < 64 && VrGameMemory::readable(at + VrGame::ObjectFlags, 4); at = rd<uintptr_t>(at, VrGame::ObjectParent), depth++) {
            if (rd<uint32_t>(at, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled) {
              culled = true;
              break;
            }
          }

          if (culled) {
            static uint32_t s_culledLogs = 0;

            if (s_culledLogs++ < 8)
              Logger::info(str::format("VR: Body map: the piece '", p.name, "' is culled by the game (a cut-off or hidden part): its blood not drawn"));

            continue;
          }
        }

        if (p.inUse && !fp && !p.fp && p.pages)
          updateSections(p);

        if (p.noneShown)
          continue;

        if (!p.inUse || p.fp != fp || !p.pages || !buffers(p))
          continue;

        // 23/11: a diagnostic: body sections cut off (BSDismemberSkinInstance: +0x34 count, +0x38 {u8 shown, u8, u16 part}): MODWVR draws
        // only the shown ones' triangles (0x1058F150); ours all of them
        if (!fp && VrGameMemory::readable(p.inst + 0x38, 8)) {
          uint32_t sections = rd<uint32_t>(p.inst, 0x34);
          uintptr_t list = rd<uintptr_t>(p.inst, 0x38);

          if (sections && sections <= 64 && list && VrGameMemory::readable(list, sections * 4)) {
            uint32_t hidden = 0;

            for (uint32_t k = 0; k < sections; k++)
              hidden += (rd<uint8_t>(list, 4 * k) & 1) ? 0 : 1;

            static std::vector<uintptr_t> s_said;

            if (hidden && hidden < sections && std::find(s_said.begin(), s_said.end(), p.geom) == s_said.end() && s_said.size() < 12) {
              s_said.push_back(p.geom);
              Logger::info(str::format("VR: Body map: DIAGNOSTIC: the piece '", p.name, "' has ", hidden, " of ", sections,
                " body sections hidden (cut off): its blood drawn only on the shown ones"));
            }
          }
        }

        // the palette (0x1058C5A0): bone world x skin to bone, 3 rows a bone
        std::vector<float> pal(p.bones.size() * 12);
        bool ok = true;

        for (size_t k = 0; k < p.bones.size() && ok; k++) {
          uintptr_t bone = p.bones[k];

          if (!VrGameMemory::readable(bone + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize)) {
            ok = false;
            break;
          }

          VrGameRotation br = rd<VrGameRotation>(bone, VrGame::ObjectWorldRotation);
          VrVector3      bt = rd<VrVector3>(bone, VrGame::ObjectWorldTranslation);
          float          bs = rd<float>(bone, VrGame::ObjectWorldScale);

          // 23/11: the arms with the pose they were drawn with (not the game's animated pose they are back at after the pass)
          if (fp && p.drawnOk && k < p.drawnRot.size()) {
            br = p.drawnRot[k];
            bt = p.drawnPos[k];
            bs = p.drawnScale[k];
          }
          VrGameRotation R  = br * p.skinRot[k];
          float          s  = bs * p.skinScale[k];
          VrVector3      T  = br * p.skinPos[k] * bs + bt;

          for (int row = 0; row < 3; row++) {
            pal[k * 12 + row * 4 + 0] = s * R.m[row][0];
            pal[k * 12 + row * 4 + 1] = s * R.m[row][1];
            pal[k * 12 + row * 4 + 2] = s * R.m[row][2];
            pal[k * 12 + row * 4 + 3] = (&T.x)[row];
          }
        }

        if (!ok)
          continue;

        float rest[4] = { p.origin.x, p.origin.y, p.origin.z, InvCube };
        float pc[4] = { float(p.base), float(p.dim[0]), float(p.dim[1]), float(p.dim[2]) };
        g_device->SetVertexShaderConstantF(4, rest, 1);
        g_device->SetVertexShaderConstantF(8, pal.data(), UINT(p.bones.size() * 3));
        g_device->SetPixelShaderConstantF(2, pc, 1);
        g_device->SetStreamSource(0, p.vb.ptr(), 0, 56);
        g_device->SetIndices(p.ib.ptr());
        g_device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, p.count, 0, UINT((p.visTris.empty() ? p.tris : p.visTris).size() / 3));
        drawn++;
      }

      for (uint32_t s = 0; s < 13; s++)
        g_device->SetTexture(s, nullptr);

      g_device->SetStreamSource(0, nullptr, 0, 0);
      g_device->SetIndices(nullptr);
      g_state->Apply();
      g_device->SetRenderTarget(0, rt.ptr());
      targetsBack();

      static uint32_t s_drawn[2] = { };

      if (drawn && s_drawn[fp ? 1 : 0]++ < 12)
        Logger::info(str::format("VR: Body map: the blood drawn over ", drawn, fp ? " first-person piece(s) (the arms as drawn)" : " piece(s) of our body",
          " (", g_tilesUsed, " tiles, atlas ", g_S, " x ", g_atlH, ")"));
    }

  }


  namespace {
    bool has(const bool flags[2], int32_t side) {
      return flags && side >= 0 && side < 2 && flags[side];
    }
  }


  void vrBodyMapSetDevice(IDirect3DDevice9* device) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    g_device = device;
  }


  void vrBodyMapWarmup() {
    static bool done = false;
    std::lock_guard<std::recursive_mutex> lock(g_lock);

    if (done || !g_device || g_failed)
      return;

    done = true;
    auto from = std::chrono::steady_clock::now();
    bool ok = prepare();
    Logger::info(str::format("VR: Body map: made ahead on a load / main menu frame in ",
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count(), " ms (", ok ? "ready" : "FAILED",
      "; d3d9.vrBodyMapWarmup; before, the first NPC hit of a session paid it)"));
  }


  // 05/12 round 11 (perf-0512): 'VR: Stats body' map_* keys
  void vrBodyMapCounts(uint32_t& pieces, uint32_t& pages, uint32_t& total, uint32_t& built, uint32_t& released, uint32_t& evicted, uint32_t& refused) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    pieces = 0;

    for (const Piece& p : g_pieces)
      pieces += p.inUse ? 1 : 0;

    pages = g_pagesUsed;
    total = TabWidth * 4096u;
    built = g_built;
    released = g_released;
    evicted = g_evicted;
    refused = uint32_t(g_refused.size());
  }


  void vrBodyMapClear() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    g_pieces.clear();
    g_pieceOf.clear();
    g_pageOf.clear();
    g_tileOf.clear();
    g_freeTiles.clear();
    g_tableWrites.clear();
    g_tileWrites.clear();
    g_clearTiles.clear();

    for (auto& b : g_batches)
      b.clear();

    g_tilesUsed = g_slots = g_pagesUsed = 0;
    // 05/12 round 9
    g_freeRanges.clear();
    g_freeSlots.clear();
    g_refused.clear();
    g_freedGen++;
    g_dirty = true;
  }


  void vrBodyMapDiagnoseNext() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);

    // 24/11: the GPU readback removed (a stall; its job done: the filled rings proven)
  }


  uint32_t vrBodyMapPieces() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    uint32_t n = 0;

    for (const Piece& p : g_pieces)
      n += p.inUse && p.pages ? 1 : 0;

    return n;
  }


  int32_t vrBodyMapStampId(int32_t kind, int32_t variant) {
    if (kind == 0) return 1 + std::clamp(variant, 0, 5);
    if (kind == 1) return 7 + std::clamp(variant, 0, 5);
    if (kind >= 3 && kind <= 7) return 6 + 4 * kind + std::clamp(variant, 0, 3);
    return 13;
  }


  int32_t vrBodyMapPiece(uintptr_t geometry, bool firstPerson) {
    const auto pieceFrom = std::chrono::steady_clock::now();   // 05/12 (perf-0512 round 2): the build's time in its line
    std::lock_guard<std::recursive_mutex> lock(g_lock);

    if (!geometry || !VrGameMemory::readable(geometry, VrGame::GeometrySkinInstance + 4))
      return -1;

    uintptr_t data = rd<uintptr_t>(geometry, 0xB8), inst = rd<uintptr_t>(geometry, VrGame::GeometrySkinInstance);
    auto found = g_pieceOf.find(geometry);

    if (found != g_pieceOf.end()) {
      Piece& p = g_pieces[found->second];

      if (p.data == data && p.inst == inst) {
        p.lastUse = std::chrono::steady_clock::now();   // 05/12 round 9
        return found->second;
      }

      release(found->second);
    }

    // 05/12 round 9 (perf-0512): refused while the tables were full: not read again until pages were given back
    {
      auto refused = g_refused.find(geometry);

      if (refused != g_refused.end()) {
        if (refused->second == g_freedGen)
          return -1;

        g_refused.erase(refused);
      }
    }

    // ReadPiece 0x1058D130: vertices, normals, triangles (shape or strips), the skin's 4 heaviest weights a vertex, <= 80 bones
    if (!data || !inst || !VrGameMemory::readable(data, 0x50) || !VrGameMemory::readable(inst, VrGame::SkinInstanceBones + 4))
      return -1;

    uint32_t  count    = rd<uint16_t>(data, 0x08);
    uintptr_t vertices = rd<uintptr_t>(data, 0x20), normals = rd<uintptr_t>(data, 0x24);
    uintptr_t skinData = rd<uintptr_t>(inst, VrGame::SkinInstanceData), bones = rd<uintptr_t>(inst, VrGame::SkinInstanceBones);

    if (!count || !vertices || !skinData || !bones || !VrGameMemory::readable(vertices, count * 12u) || !VrGameMemory::readable(skinData, 0x48))
      return -1;

    uint32_t  boneCount = rd<uint32_t>(skinData, VrGame::SkinDataBoneCount);
    uintptr_t boneData  = rd<uintptr_t>(skinData, 0x40);

    if (!boneCount || boneCount > 256 || !boneData || !VrGameMemory::readable(boneData, boneCount * 0x4C) || !VrGameMemory::readable(bones, boneCount * 4))
      return -1;

    Piece p;
    p.geom = geometry;
    p.data = data;
    p.inst = inst;
    p.fp = firstPerson;
    p.count = count;
    const char* name = rd<const char*>(geometry, VrGame::ObjectName);
    p.name = name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 1) ? name : "?";
    p.rest.resize(count);
    std::memcpy(p.rest.data(), reinterpret_cast<const void*>(vertices), count * 12u);
    p.normals.assign(count, VrVector3 { 0.0f, 1.0f, 0.0f });

    if (normals && VrGameMemory::readable(normals, count * 12u))
      std::memcpy(p.normals.data(), reinterpret_cast<const void*>(normals), count * 12u);

    uint32_t  triangles = rd<uint16_t>(data, 0x40);
    uintptr_t list      = rd<uintptr_t>(data, 0x48);

    if (triangles && rd<uint32_t>(data, 0x44) == triangles * 3u && list && VrGameMemory::readable(list, triangles * 6u)) {
      p.tris.resize(triangles * 3u);
      std::memcpy(p.tris.data(), reinterpret_cast<const void*>(list), triangles * 6u);
    } else if (triangles) {
      uint32_t strips = rd<uint16_t>(data, 0x44);
      uintptr_t lengths = rd<uintptr_t>(data, 0x48), points = rd<uintptr_t>(data, 0x4C);
      uint32_t total = 0;

      if (strips && lengths && points && VrGameMemory::readable(lengths, strips * 2u))
        for (uint32_t s = 0; s < strips; s++) total += rd<uint16_t>(lengths, 2 * s);

      if (total && VrGameMemory::readable(points, total * 2u)) {
        uint32_t at = 0;

        for (uint32_t s = 0; s < strips; s++) {
          uint32_t len = rd<uint16_t>(lengths, 2 * s);

          for (uint32_t k = 2; k < len; k++) {
            uint16_t a = rd<uint16_t>(points, 2 * (at + k - 2)), b = rd<uint16_t>(points, 2 * (at + k - 1)), c = rd<uint16_t>(points, 2 * (at + k));

            if (a == b || b == c || a == c)
              continue;

            if (k & 1) std::swap(a, b);
            p.tris.insert(p.tris.end(), { a, b, c });
          }

          at += len;
        }
      }
    }

    if (p.tris.size() < 3)
      return -1;

    for (uint16_t& v : p.tris)
      v = v < count ? v : 0;

    std::vector<std::vector<std::pair<float, uint32_t>>> weights(count);

    for (uint32_t k = 0; k < boneCount; k++) {
      uintptr_t bd = boneData + k * 0x4C;
      uintptr_t wl = rd<uintptr_t>(bd, 0x44);
      uint32_t  wn = rd<uint16_t>(bd, 0x48);

      if (!wl || !wn || !VrGameMemory::readable(wl, wn * 8u))
        continue;

      for (uint32_t q = 0; q < wn; q++) {
        uint32_t v = rd<uint16_t>(wl, 8 * q);
        float    w = rd<float>(wl, 8 * q + 4);

        if (v < count && w > 0.0f)
          weights[v].push_back({ w, k });
      }
    }

    std::vector<int32_t> compact(boneCount, -1);
    p.w4.assign(count * 4, 0.0f);
    p.i4.assign(count * 4, 0.0f);

    for (uint32_t v = 0; v < count; v++) {
      auto& list4 = weights[v];
      std::sort(list4.begin(), list4.end(), [] (const auto& a, const auto& b) { return a.first > b.first; });
      float sum = 0.0f;

      for (size_t q = 0; q < list4.size() && q < 4; q++)
        sum += list4[q].first;

      for (size_t q = 0; q < list4.size() && q < 4; q++) {
        uint32_t k = list4[q].second;

        if (compact[k] < 0) {
          compact[k] = int32_t(p.bones.size());
          uintptr_t bd = boneData + k * 0x4C;
          p.bones.push_back(rd<uintptr_t>(bones, 4 * k));
          p.skinRot.push_back(rd<VrGameRotation>(bd, 0));
          p.skinPos.push_back(rd<VrVector3>(bd, 0x24));
          p.skinScale.push_back(rd<float>(bd, 0x30));
        }

        p.w4[v * 4 + q] = sum > 0.0f ? list4[q].first / sum : 0.0f;
        p.i4[v * 4 + q] = float(compact[k]);
      }
    }

    if (p.bones.size() > MaxBones) {
      Logger::warn(str::format("VR: Body map: [bodymap] '", p.name, "': ", p.bones.size(), " bones in use - more than the ", MaxBones, " a draw can carry: no blood maps on it"));
      return -1;
    }

    // its cubes (0x1058C800): origin = min - C, at most 64 a side, 6 pages a cube
    VrVector3 mn = p.rest[0], mx = p.rest[0];

    for (const VrVector3& v : p.rest) {
      mn = { std::min(mn.x, v.x), std::min(mn.y, v.y), std::min(mn.z, v.z) };
      mx = { std::max(mx.x, v.x), std::max(mx.y, v.y), std::max(mx.z, v.z) };
    }

    p.origin = mn - VrVector3 { Cube, Cube, Cube };

    for (int i = 0; i < 3; i++)
      p.dim[i] = std::clamp(int32_t(std::ceil(((&mx.x)[i] - (&p.origin.x)[i]) / Cube)) + 1, 1, int32_t(MaxDim));

    uint32_t pages = uint32_t(p.dim[0] * p.dim[1] * p.dim[2] * 6);

    // 05/12 round 9 (perf-0512; 052325: 194,010 refusals once full, 920 slow frames): a range given back by a released piece first; full:
    // the pieces not painted for 30 s let go, oldest first, until it fits; still full: refused, not asked again until pages are freed
    uint32_t base = 0;
    bool got = allocRange(pages, base);

    while (!got) {
      const auto now = std::chrono::steady_clock::now();
      int32_t oldest = -1;

      for (int32_t i = 0; i < int32_t(g_pieces.size()); i++) {
        const Piece& o = g_pieces[i];

        if (o.inUse && o.range && now - o.lastUse > std::chrono::seconds(30) && (oldest < 0 || o.lastUse < g_pieces[oldest].lastUse))
          oldest = i;
      }

      if (oldest < 0)
        break;

      release(oldest);
      g_evicted++;
      got = allocRange(pages, base);
    }

    if (!got) {
      g_refused[geometry] = g_freedGen;
      static uint32_t s_fullAsked = 0;
      static std::chrono::steady_clock::time_point s_fullSaid;
      const auto fullNow = std::chrono::steady_clock::now();
      s_fullAsked++;
      uint32_t live = 0;

      for (const Piece& o : g_pieces)
        live += o.inUse ? 1 : 0;

      if (s_fullAsked == 1 || fullNow - s_fullSaid > std::chrono::seconds(10)) {
        s_fullSaid = fullNow;
        Logger::warn(str::format("VR: Body map: [bodymap] the page tables are full - this body piece gets no blood map (refused ", s_fullAsked,
          " time(s) so far; ", g_pagesUsed, " of ", TabWidth * 4096u, " pages reserved, ", g_freeRanges.size(), " free ranges; ", live,
          " live pieces, all painted in the last 30 s; this piece wants ", pages, "; built ", g_built, ", released ", g_released, ", evicted ", g_evicted,
          "; refused pieces are not asked again until pages are freed)"));
      }

      return -1;
    }

    p.base = base;
    p.range = pages;
    p.lastUse = std::chrono::steady_clock::now();
    g_built++;
    p.inUse = true;
    int32_t index = int32_t(g_pieces.size());

    for (int32_t i = 0; i < int32_t(g_pieces.size()); i++) {
      if (!g_pieces[i].inUse && g_pieces[i].geom == 0) {
        index = i;
        break;
      }
    }

    if (index == int32_t(g_pieces.size()))
      g_pieces.push_back(Piece());

    g_pieces[index] = std::move(p);
    g_pieceOf[geometry] = index;
    Piece& q = g_pieces[index];

    if (g_logs++ < 30)
      Logger::info(str::format("VR: Body map: our ", firstPerson ? "first-person " : "", "piece '", q.name, "' carries a blood map: ", q.count, " vertices, ",
        q.tris.size() / 3, " triangles, ", q.bones.size(), " bones, ", q.dim[0], " x ", q.dim[1], " x ", q.dim[2], " cubes (base ", q.base, "), built in ",
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pieceFrom).count(), " ms"));

    return index;
  }


  void vrBodyMapPaint(int32_t piece, const VrBodyMapVertex tri[3], const VrVector3& restNormal, int32_t mode, int32_t code,
      float f0, float f1, uint32_t extra) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);

    if (piece < 0 || piece >= int32_t(g_pieces.size()) || !g_pieces[piece].inUse || !g_perRow) {
      if (!g_perRow && g_device)
        prepare();

      if (piece < 0 || piece >= int32_t(g_pieces.size()) || !g_pieces[piece].inUse || !g_perRow)
        return;
    }

    const Piece& p = g_pieces[piece];
    uint32_t alphaByte = byte(f1);
    VrVector3 an = { std::fabs(restNormal.x), std::fabs(restNormal.y), std::fabs(restNormal.z) };
    int32_t axis = an.z >= an.x && an.z >= an.y ? 2 : (an.y >= an.x ? 1 : 0);
    uint32_t dir = uint32_t(axis * 2 + ((&restNormal.x)[axis] < 0.0f ? 1 : 0));

    // (u, v, w) of each corner in cube units, as the 'body blood' shader reads them
    VrVector3 q[3];

    for (int k = 0; k < 3; k++) {
      VrVector3 c = (tri[k].rest - p.origin) * InvCube;
      q[k] = axis == 2 ? c : axis == 1 ? VrVector3 { c.x, c.z, c.y } : VrVector3 { c.y, c.z, c.x };

      if (!std::isfinite(q[k].x) || !std::isfinite(q[k].y) || !std::isfinite(q[k].z))
        return;
    }

    VrVector3 lo = { std::min({ q[0].x, q[1].x, q[2].x }), std::min({ q[0].y, q[1].y, q[2].y }), std::min({ q[0].z, q[1].z, q[2].z }) };
    VrVector3 hi = { std::max({ q[0].x, q[1].x, q[2].x }), std::max({ q[0].y, q[1].y, q[2].y }), std::max({ q[0].z, q[1].z, q[2].z }) };

    if (hi.x - lo.x >= 8.0f || hi.y - lo.y >= 8.0f || hi.z - lo.z >= 8.0f)
      return;

    const float ring = 1.0f / 62.0f, along = 15.0f / 62.0f;
    int32_t key = mode ? 0x30 : code;

    for (int32_t cw = int32_t(std::floor(lo.z - along)); cw <= int32_t(std::floor(hi.z + along)); cw++) {
      for (int32_t cv = int32_t(std::floor(lo.y - ring)); cv <= int32_t(std::floor(hi.y + ring)); cv++) {
        for (int32_t cu = int32_t(std::floor(lo.x - ring)); cu <= int32_t(std::floor(hi.x + ring)); cu++) {
          if (!triBox(q, VrVector3 { cu - ring, cv - ring, cw - along }, VrVector3 { cu + 1 + ring, cv + 1 + ring, cw + 1 + along }))
            continue;

          int32_t cx = axis == 2 ? cu : axis == 1 ? cu : cw;
          int32_t cy = axis == 2 ? cv : axis == 1 ? cw : cu;
          int32_t cz = axis == 2 ? cw : axis == 1 ? cv : cv;
          int32_t slot = getPage(piece, dir, cx, cy, cz);

          if (slot < 0)
            continue;

          for (uint32_t quarter = 0; quarter < 4; quarter++) {
            float qx = float(quarter & 1), qy = float(quarter >> 1);

            if (!triBox(q, VrVector3 { cu + qx * 0.5f - ring, cv + qy * 0.5f - ring, cw - along },
                           VrVector3 { cu + (qx + 1) * 0.5f + ring, cv + (qy + 1) * 0.5f + ring, cw + 1 + along }))
              continue;

            int32_t tile = getQuarter(uint16_t(slot), quarter);

            if (tile < 0)
              continue;

            float sx = float(tile % g_perRow), sy = float(tile / g_perRow);
            std::vector<ClipV> poly(3);

            for (int k = 0; k < 3; k++) {
              poly[k].x  = sx * 33.0f + 1.0f - qx * 31.0f + (q[k].x - float(cu)) * 62.0f;
              poly[k].y  = sy * 33.0f + 1.0f - qy * 31.0f + (q[k].y - float(cv)) * 62.0f;
              poly[k].u  = tri[k].u;
              poly[k].v  = tri[k].v;
              poly[k].h  = std::clamp(q[k].z - float(cw), 0.0f, 1.0f);
              poly[k].c0 = tri[k].c0;
              poly[k].c1 = tri[k].c1;
              poly[k].c2 = tri[k].c2;
            }

            float thr[3] = { tri[0].thr < 0.0f ? f0 : tri[0].thr, tri[1].thr < 0.0f ? f0 : tri[1].thr, tri[2].thr < 0.0f ? f0 : tri[2].thr };
            float thrMean = (thr[0] + thr[1] + thr[2]) / 3.0f;
            std::vector<ClipV> c = clipTo(poly, sx * 33.0f, sy * 33.0f, sx * 33.0f + 33.0f, sy * 33.0f + 33.0f);

            for (size_t k = 1; k + 1 < c.size(); k++) {
              for (const ClipV* v : { &c[0], &c[k], &c[k + 1] }) {
                uint32_t color = mode == 2
                  ? (byte(v->c2) << 24) | (byte(v->c0) << 16) | (byte(v->c1) << 8) | (extra & 0xFF)
                  : (alphaByte << 24) | (byte(v->h) << 16) | (byte(thrMean) << 8) | (extra & 0xFF);
                PaintV pv = { v->x - 0.5f, v->y - 0.5f, 0.0f, 1.0f, color, v->u, v->v };

                if (mode == 0) {
                  g_batches[0][key].push_back(pv);
                  g_batches[1][key].push_back(pv);
                } else if (mode == 1) {
                  g_batches[1][key].push_back(pv);
                } else {
                  g_batches[2][key].push_back(pv);
                }
              }
            }
          }
        }
      }
    }
  }


  void vrBodyMapDrawWorld(const VrGameCameraState& camera) {
    draw(camera, false, VrVector3 { 0.0f, 0.0f, 0.0f });
  }


  void vrBodyMapFirstPersonDrawn(const VrVector3& shift, const bool hasHand[2], const VrVector3 hand[2]) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    static uint32_t s_proofs = 0;

    for (Piece& p : g_pieces) {
      if (!p.inUse || !p.fp || !p.pages)
        continue;

      p.drawnOk = true;
      p.drawnRot.resize(p.bones.size());
      p.drawnPos.resize(p.bones.size());
      p.drawnScale.resize(p.bones.size());

      for (size_t k = 0; k < p.bones.size() && p.drawnOk; k++) {
        uintptr_t bone = p.bones[k];

        if (!VrGameMemory::readable(bone + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize)) {
          p.drawnOk = false;
          break;
        }

        p.drawnRot[k]   = rd<VrGameRotation>(bone, VrGame::ObjectWorldRotation);
        p.drawnPos[k]   = rd<VrVector3>(bone, VrGame::ObjectWorldTranslation) + shift;
        p.drawnScale[k] = rd<float>(bone, VrGame::ObjectWorldScale);

        const char* name = rd<const char*>(bone, VrGame::ObjectName);
        int32_t side = !name ? -1 : !std::strcmp(name, "Bip01 L Hand") ? 0 : !std::strcmp(name, "Bip01 R Hand") ? 1 : -1;

        if (side >= 0 && has(hasHand, side) && s_proofs < 6) {
          s_proofs++;
          Logger::info(str::format("VR: Body map: the arms' blood drawn on the bones the game drew '", p.name, "' with (kept at the arm's placement): its '",
            name, "' ", vrLength(p.drawnPos[k] - hand[side]) / 70.0f * 100.0f, " cm from the drawn wrist"));
        }
      }
    }
  }


  void vrBodyMapDrawFirstPerson(const VrGameCameraState& eyeCamera, const VrGameCameraState* armsCamera) {
    // 23/11 (the test of 40f8c1f5c7a2: drawn, nothing seen on the hand): the camera whose eye is by the arms' bones now (the arms'
    // frame: the game draws them near the origin with its first-person camera, the eye's camera is in the world)
    VrVector3 bone = { 0.0f, 0.0f, 0.0f };
    bool found = false;
    {
      std::lock_guard<std::recursive_mutex> lock(g_lock);

      for (const Piece& p : g_pieces) {
        if (p.inUse && p.fp && p.pages && !p.bones.empty() && VrGameMemory::readable(p.bones[0] + VrGame::ObjectWorldTranslation, 12)) {
          bone = rd<VrVector3>(p.bones[0], VrGame::ObjectWorldTranslation);
          found = true;
          break;
        }
      }
    }

    if (!found)
      return;

    // the arms' pose kept at their placement is in the world: the eye's camera
    {
      std::lock_guard<std::recursive_mutex> lock(g_lock);
      bool kept = false;

      for (const Piece& p : g_pieces)
        kept = kept || (p.inUse && p.fp && p.pages && p.drawnOk);

      if (kept) {
        draw(eyeCamera, true, VrVector3 { 0.0f, 0.0f, 0.0f });
        return;
      }
    }

    auto off = [&] (const VrGameCameraState& c) { return vrLength(bone - VrVector3 { c.translation[0], c.translation[1], c.translation[2] }); };
    float eyeOff = off(eyeCamera), armsOff = armsCamera ? off(*armsCamera) : 1e30f;
    const VrGameCameraState& use = armsOff < eyeOff ? *armsCamera : eyeCamera;
    float best = std::min(eyeOff, armsOff);
    static int8_t s_said = -1;
    int8_t now = best > 300.0f ? 2 : armsOff < eyeOff ? 1 : 0;

    if (now != s_said && g_drawLogs < 40) {
      s_said = now;
      Logger::info(str::format("VR: Body map: the arms' blood ", now == 2 ? "NOT drawn: no camera near the arms' bones" : now == 1
        ? "drawn with the game's first-person camera" : "drawn with the eye's camera", " (the arm's bone ", eyeOff / 70.0f, " m from the eye's camera, ",
        armsCamera ? armsOff / 70.0f : -1.0f, " m from the first-person one)"));
    }

    if (best <= 300.0f)
      draw(use, true, VrVector3 { 0.0f, 0.0f, 0.0f });
  }


  // ---------------------------------------------------------------- 23/11: MODWVR's blood in the air and its stains (spray)
  //
  // Drops in the air drawn as its flight.nif quads are (0x10410FB0 / 0x1042B4E0 / 0x1042BBF0): camera-facing quads of the spray atlas
  // spray_d.dds (cell row 10 + blood type, column 1), stretched along their flight; the stream's parcels joined into a ribbon. The
  // stains: its stain models' quads (stains.nif, 0x104207E0: the atlas cell row = impact angle class, column = variant), coloured as
  // its world blood map colours a stain (10acd498: the flat blood of cell (0, 15), recoloured by type, lit by the scene's brightness,
  // a sharp edge at alpha 0.5)

  namespace {

    const char SprayVsSource[] = R"(
      float4 row[4] : register(c0);
      struct O { float4 pos : POSITION; float2 uv : TEXCOORD0; float type : TEXCOORD1; };
      O main(float3 p : POSITION, float3 t : TEXCOORD0) {
        O o;
        float4 w = float4(p, 1);
        o.pos = float4(dot(row[0], w), dot(row[1], w), dot(row[2], w), dot(row[3], w));
        o.uv = t.xy;
        o.type = t.z;
        return o;
      }
    )";

    const char SprayPsSource[] = R"(
      static const float3 kBloodRef = float3(0.224, 0.016, 0.000);
      float3 BloodTint(float t) { return t < 1.5 ? float3(0.217, 0.204, 0.088) : (t < 2.5 ? float3(0.204, 0.227, 0.001) : float3(0.019, 0.042, 0.058)); }
      float3 BloodRecolour(float3 s, float t)
      {
          if (t < 0.5) return s;
          float red = max(s.r - max(s.g, s.b), 0.0);
          return saturate(s + red / (kBloodRef.r - kBloodRef.g) * (BloodTint(t) - kBloodRef));
      }
      sampler2D sSpray : register(s0);
      sampler2D sScene : register(s1);
      float4 op : register(c0);
      float4 main(float2 vpos : VPOS, float2 uv : TEXCOORD0, float type : TEXCOORD1) : COLOR0
      {
          float4 s = tex2D(sSpray, uv);
          float3 dst = tex2Dlod(sScene, float4((vpos + 0.5) * op.xy, 0, 0)).rgb;
          float light = clamp(dot(dst, float3(0.3, 0.59, 0.11)) / 0.3, 0.12, 3.0);
          float3 bc = BloodRecolour(tex2Dlod(sSpray, float4(0.03125, 0.96875, 0, 0)).rgb, floor(type + 0.5));
          float a = saturate((s.a - 0.5) / max(fwidth(s.a), 0.001) + 0.5);
          if (op.z > 0.5) return float4(bc * light, a);
          return float4(BloodRecolour(s.rgb, floor(type + 0.5)) * min(light, 1.6), s.a);
      }
    )";

    struct SprayV { float x, y, z, u, v, t; };

    Com<IDirect3DVertexShader9> g_sprayVs;
    Com<IDirect3DPixelShader9>  g_sprayPs;
    Com<IDirect3DVertexDeclaration9> g_sprayDecl;
    bool g_sprayFailed = false;
    std::vector<VrBloodDrop>  g_airDrops;
    std::vector<VrBloodStain> g_stainList;
    size_t g_stainNext = 0;
    constexpr size_t MostStains = 8192;

    bool sprayReady() {
      if (g_sprayFailed || !prepare())
        return false;

      if (g_sprayPs != nullptr)
        return true;

      Com<BodyMapBlob> vs, ps;
      const D3DVERTEXELEMENT9 elements[] = {
        { 0, 0,  D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 12, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        D3DDECL_END()
      };

      if (!compile(SprayVsSource, "vs_3_0", "spray vs", vs) || !compile(SprayPsSource, "ps_3_0", "spray ps", ps)
       || FAILED(g_device->CreateVertexShader(static_cast<const DWORD*>(vs->GetBufferPointer()), &g_sprayVs))
       || FAILED(g_device->CreatePixelShader(static_cast<const DWORD*>(ps->GetBufferPointer()), &g_sprayPs))
       || FAILED(g_device->CreateVertexDeclaration(elements, &g_sprayDecl))) {
        g_sprayFailed = true;
        Logger::warn("VR: Blood spray: its shaders could not be made - no drops in the air nor stains drawn");
        return false;
      }

      return true;
    }

    void drawSpray(const VrGameCameraState& cam) {
      if (g_airDrops.empty() && g_stainList.empty())
        return;

      if (!sprayReady())
        return;

      IDirect3DTexture9* spray = stamp(0);

      if (!spray)
        return;

      VrVector3 forward = { cam.rotation[0], cam.rotation[3], cam.rotation[6] };
      VrVector3 up      = { cam.rotation[1], cam.rotation[4], cam.rotation[7] };
      VrVector3 right   = { cam.rotation[2], cam.rotation[5], cam.rotation[8] };
      VrVector3 eye     = { cam.translation[0], cam.translation[1], cam.translation[2] };
      float l = cam.frustum[0], r = cam.frustum[1], t = cam.frustum[2], b = cam.frustum[3], n = cam.frustum[4], f = cam.frustum[5];

      if (!(r - l > 1e-5f) || !(t - b > 1e-5f) || !(f - n > 1e-3f))
        return;

      float view[3][4] = {
        { right.x, right.y, right.z, -vrDot(right, eye) },
        { up.x, up.y, up.z, -vrDot(up, eye) },
        { forward.x, forward.y, forward.z, -vrDot(forward, eye) },
      };
      float clip[4][4] = { };

      for (uint32_t k = 0; k < 4; k++) {
        float vx = view[0][k], vy = view[1][k], vz = view[2][k];
        clip[0][k] = (2.0f * vx - (r + l) * vz) / (r - l);
        clip[1][k] = (2.0f * vy - (t + b) * vz) / (t - b);
        clip[2][k] = (f / (f - n)) * vz - (k == 3 ? n * f / (f - n) : 0.0f);
        clip[3][k] = vz;
      }

      std::vector<SprayV> stains, drops;
      stains.reserve(g_stainList.size() * 6);

      auto quad = [] (std::vector<SprayV>& out, const VrVector3& c, const VrVector3& ax, const VrVector3& ay, float u0, float v0, float du, float dv, float type) {
        VrVector3 p[4] = { c - ax - ay, c + ax - ay, c - ax + ay, c + ax + ay };
        float uv[4][2] = { { u0, v0 + dv }, { u0 + du, v0 + dv }, { u0, v0 }, { u0 + du, v0 } };

        for (int k : { 0, 1, 2, 1, 3, 2 })
          out.push_back({ p[k].x, p[k].y, p[k].z, uv[k][0], uv[k][1], type });
      };

      for (const VrBloodStain& s : g_stainList)
        quad(stains, s.centre, s.ax, s.ay, s.u0, s.v0, 0.0610352f, 0.0610352f, float(s.type));

      for (const VrBloodDrop& d : g_airDrops) {
        VrVector3 view = d.centre - eye;
        VrVector3 side = { d.axis.y * view.z - d.axis.z * view.y, d.axis.z * view.x - d.axis.x * view.z, d.axis.x * view.y - d.axis.y * view.x };
        float sl = vrLength(side);

        if (sl < 1e-5f) {
          side = right;
          sl = 1.0f;
        }

        side = side * (d.halfW / sl);
        float cell = 0.0625f;
        quad(drops, d.centre, d.axis * d.halfLen, side, 1.0f * cell + 0.000732f, float(10 + std::min<int32_t>(d.type, 3)) * cell + 0.000732f, 0.0610352f, 0.0610352f, float(d.type));
      }

      g_state->Capture();
      Com<IDirect3DSurface9> rt;

      if (FAILED(g_device->GetRenderTarget(0, &rt)) || rt == nullptr) {
        g_state->Apply();
        return;
      }

      D3DSURFACE_DESC desc;
      rt->GetDesc(&desc);

      if (g_scene == nullptr || g_sceneW != desc.Width || g_sceneH != desc.Height || g_sceneFormat != desc.Format) {
        g_scene = nullptr;
        g_sceneW = desc.Width;
        g_sceneH = desc.Height;
        g_sceneFormat = desc.Format;

        if (FAILED(g_device->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT, &g_scene, nullptr)))
          g_scene = nullptr;
      }

      Com<IDirect3DSurface9> sceneSurface;

      if (g_scene == nullptr || FAILED(g_scene->GetSurfaceLevel(0, &sceneSurface))
       || FAILED(g_device->StretchRect(rt.ptr(), nullptr, sceneSurface.ptr(), nullptr, D3DTEXF_NONE))) {
        g_state->Apply();
        return;
      }

      g_device->SetRenderTarget(0, rt.ptr());
      g_device->SetRenderState(D3DRS_ZENABLE, TRUE);
      g_device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
      g_device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
      g_device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
      g_device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
      g_device->SetRenderState(D3DRS_FOGENABLE, FALSE);
      g_device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
      g_device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
      g_device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
      g_device->SetRenderState(D3DRS_COLORWRITEENABLE, 7);
      g_device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
      g_device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
      g_device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
      g_device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
      g_device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
      g_device->SetRenderState(D3DRS_DEPTHBIAS, 0);
      g_device->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
      g_device->SetVertexDeclaration(g_sprayDecl.ptr());
      g_device->SetVertexShader(g_sprayVs.ptr());
      g_device->SetPixelShader(g_sprayPs.ptr());
      g_device->SetVertexShaderConstantF(0, &clip[0][0], 4);
      g_device->SetTexture(0, spray);
      g_device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
      g_device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
      g_device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
      g_device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
      g_device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
      g_device->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
      g_device->SetTexture(1, g_scene.ptr());
      g_device->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
      g_device->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
      g_device->SetSamplerState(1, D3DSAMP_MINFILTER, D3DTEXF_POINT);
      g_device->SetSamplerState(1, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
      g_device->SetSamplerState(1, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
      g_device->SetSamplerState(1, D3DSAMP_SRGBTEXTURE, FALSE);
      float op[4] = { 1.0f / float(desc.Width), 1.0f / float(desc.Height), 1.0f, 0.0f };

      if (!stains.empty()) {
        g_device->SetPixelShaderConstantF(0, op, 1);
        g_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(stains.size() / 3), stains.data(), sizeof(SprayV));
      }

      if (!drops.empty()) {
        op[2] = 0.0f;
        g_device->SetPixelShaderConstantF(0, op, 1);
        g_device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(drops.size() / 3), drops.data(), sizeof(SprayV));
      }

      g_device->SetTexture(0, nullptr);
      g_device->SetTexture(1, nullptr);
      g_state->Apply();
      g_device->SetRenderTarget(0, rt.ptr());
    }

  }


  void vrBloodSetDrops(const std::vector<VrBloodDrop>& drops) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    g_airDrops = drops;
  }


  void vrBloodAddStain(const VrBloodStain& stain) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);

    if (g_stainList.size() < MostStains) {
      g_stainList.push_back(stain);
    } else {
      g_stainList[g_stainNext] = stain;
      g_stainNext = (g_stainNext + 1) % MostStains;
    }
  }


  void vrBloodClear() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    g_airDrops.clear();
    g_stainList.clear();
    g_stainNext = 0;
  }


  void vrBloodDrawWorld(const VrGameCameraState& camera) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);

    if (g_device)
      drawSpray(camera);
  }

}
