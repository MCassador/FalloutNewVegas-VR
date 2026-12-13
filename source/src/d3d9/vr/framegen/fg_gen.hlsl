// MODWVR 1.2 frame generator (psGen), his helper's source text (host blob 0x140049c90), used with the author's written permission.
// FNVVR addition: csGen runs his psGen unchanged as a compute pass (one thread per pixel of the generated picture), writing its answer.

cbuffer G : register(b0)
{
    float4 fr, pfr, gfr, jnf, slice;          // (csKey's: the lenses, jitter + near / far, the near draw's slice)
    float4 gpad[21];                          // (csKey's cameras, hands, body - not used here)
    float4 size, crop, ocrop, misc;
    float4 gcrop;                             // (FILLWARP v2: where the crop is drawn in the generated picture - its render size, from the top left)
};
Texture2D<uint> keyT : register(t0);
Texture2D<uint> dispT : register(t1);
Texture2D<float4> srcCol : register(t2);
Texture2D<uint> depthIn : register(t3);   // the finished eye's own depth (as drawn): what is really at a place in it
SamplerState lin : register(s0);
// the finished eye's distance at a pixel of the eye as drawn (sky: 1e30) - csKey's own reading of the depth
float SrcZ(int2 c)
{
    const uint raw = depthIn[c];
    const float d = slice.w < 0.5 ? (float)(raw & 0xFFFFFFu) / 16777215.0 : asfloat(raw);
    if (d >= 0.9999995) return 1e30;
    const float n = jnf.z, f = jnf.w;
    if (slice.x > 0.0 && d < slice.x) { const float d2 = d / slice.x; return slice.y * slice.z / (slice.z - d2 * (slice.z - slice.y)); }
    return n * f / (f - d * (f - n));
}
float KeyZ(uint key) { return key == 0x7F000000u ? 1e30 : asfloat(key); }
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint i : SV_VertexID)
{
    V o; o.uv = float2((i << 1) & 2, i & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float2 Disp(uint v) { return float2(f16tof32(v & 0xFFFFu), f16tof32(v >> 16)); }
// (Catmull-Rom in 5 bilinear taps: as sharp as the finished eye, no blur from the sub-pixel move)
float3 CatRom(float2 px)
{
    const float2 sz = misc.zw;
    const float2 t1 = floor(px - 0.5) + 0.5;
    const float2 f = px - t1;
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    const float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    const float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    const float2 w3 = f * f * (-0.5 + 0.5 * f);
    const float2 w12 = w1 + w2;
    const float2 o12 = w2 / w12;
    const float2 p0 = (t1 - 1.0) / sz, p3 = (t1 + 2.0) / sz, p12 = (t1 + o12) / sz;
    float3 r = srcCol.SampleLevel(lin, float2(p12.x, p0.y), 0).rgb * (w12.x * w0.y);
    r += srcCol.SampleLevel(lin, float2(p0.x, p12.y), 0).rgb * (w0.x * w12.y);
    r += srcCol.SampleLevel(lin, float2(p12.x, p12.y), 0).rgb * (w12.x * w12.y);
    r += srcCol.SampleLevel(lin, float2(p3.x, p12.y), 0).rgb * (w3.x * w12.y);
    r += srcCol.SampleLevel(lin, float2(p12.x, p3.y), 0).rgb * (w12.x * w3.y);
    const float ws = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return saturate(r / ws);
}
float2 ToOut(float2 r) { return ocrop.xy + (r - crop.xy) * (ocrop.zw / crop.zw); }
// (FILLWARP v2: the finished eye is the upscaled output - about two of its pixels to one of the generated picture's: four bilinear taps half a
//  render pixel apart, a box over them - never one pixel in four, which would shimmer)
float3 Down(float2 px)
{
    const float2 h = 0.25 * (ocrop.zw / crop.zw);
    const float2 sz = misc.zw;
    float3 c = srcCol.SampleLevel(lin, (px + float2(-h.x, -h.y)) / sz, 0).rgb;
    c += srcCol.SampleLevel(lin, (px + float2(h.x, -h.y)) / sz, 0).rgb;
    c += srcCol.SampleLevel(lin, (px + float2(-h.x, h.y)) / sz, 0).rgb;
    c += srcCol.SampleLevel(lin, (px + float2(h.x, h.y)) / sz, 0).rgb;
    return c * 0.25;
}
float4 psGen(V i) : SV_Target
{
    const float2 o = i.pos.xy;                    // (a pixel of the generated picture - drawn at the render size: gcrop)
    const float2 r = crop.xy + (o - gcrop.xy) * (crop.zw / gcrop.zw);   // this pixel in the eye as drawn
    const int2 b = int2(floor(r - 0.5));
    const int2 lo = int2(crop.xy), hi = int2(crop.xy + crop.zw) - 1;
    uint bestKey = 0xFFFFFFFFu, bestDisp = 0u; int2 bestC = b;
    [unroll] for (int y = 0; y < 2; ++y)
        [unroll] for (int x = 0; x < 2; ++x)
        {
            const int2 c = clamp(b + int2(x, y), lo, hi);
            const uint kk = keyT[c];
            if (kk < bestKey) { bestKey = kk; bestDisp = dispT[c]; bestC = c; }
        }
    if (bestKey == 0xFFFFFFFFu)
    {   // a crack (a surface come nearer, drawn bigger than it was) or a thin uncovered strip: the FARTHEST of the cells round it - inside one
        // surface they are all that surface; beside something in front it is what lies behind it, never the thing in front spread wider
        uint farKey = 0u;
        [unroll] for (int y2 = -1; y2 <= 2; ++y2)
            [unroll] for (int x2 = -1; x2 <= 2; ++x2)
            {
                const int2 c = clamp(b + int2(x2, y2), lo, hi);
                const uint kk = keyT[c];
                if (kk != 0xFFFFFFFFu && kk >= farKey) { farKey = kk; bestKey = kk; bestDisp = dispT[c]; bestC = c; }
            }
    }
    const float2 olo = ocrop.xy + 0.5, ohi = ocrop.xy + ocrop.zw - 0.5;
    if (bestKey != 0xFFFFFFFFu)
    {
        // WHERE ITS COLOUR IS READ MUST HOLD THAT THING: the finished eye's own depth there is no nearer than the point chosen. Where it is (the
        // strip a near thing has just uncovered - what was behind it is not in the finished eye), the chosen point's own place is read instead:
        // what lies behind stretched a pixel or two, never a ghost of the edge in front.
        const float2 rs = r - Disp(bestDisp);
        const float zk = KeyZ(bestKey);
        const float zs = SrcZ(clamp(int2(floor(rs)), lo, hi));
        // (FILLWARP v2.1: the answer is where to read the frame - how far back from this pixel, render px; NVVR reads it at the full size)
        if (zs >= zk * 0.9) return float4(r - rs, 0.0, 1.0);
        const float2 own = (float2(bestC) + 0.5) - Disp(bestDisp);
        return float4(r - own, 0.0, 1.0);
    }
    // UNCOVERED: nothing landed here. Along eight ways the first cell something landed on. What is in front (the nearest of them, if others lie
    // well behind it) is left out; of the rest - what lies behind - the nearest way's surface goes on across the gap: its own picture MIRRORED
    // about its edge (the texture continues; a flat smear or a blend of the ways is what an average gave), unless something nearer is there.
    static const int2 kDir[8] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1), int2(1, 1), int2(-1, 1), int2(1, -1), int2(-1, -1) };
    float hz[8], hd[8]; float2 hs[8];
    float nearZ = 1e38, farZ = 0.0;
    const int reach = (int)misc.y;
    [unroll] for (int j = 0; j < 8; ++j)
    {
        hz[j] = 0.0; hd[j] = 0.0; hs[j] = float2(0.0, 0.0);
        int st = 2;
        [loop] while (st <= reach)
        {
            const int2 c = b + kDir[j] * st;
            if (c.x < lo.x || c.y < lo.y || c.x > hi.x || c.y > hi.y) break;
            const uint kk = keyT[c];
            if (kk != 0xFFFFFFFFu) { hz[j] = KeyZ(kk); hd[j] = (float)st; hs[j] = (float2(c) + 0.5) - Disp(dispT[c]); nearZ = min(nearZ, hz[j]); farZ = max(farZ, hz[j]); break; }
            st += 1 + st / 6;
        }
    }
    const bool split = farZ > nearZ * 1.2;   // (something in front among them)
    float bestD = 1e9;
    [unroll] for (int j1 = 0; j1 < 8; ++j1) if (hd[j1] > 0.0 && (!split || hz[j1] > nearZ * 1.2)) bestD = min(bestD, hd[j1] * (j1 < 4 ? 1.0 : 1.4142));
    float2 pick = r; float pickD = 1e9;   // (the nearest way's surface: one place to read)
    [unroll] for (int j2 = 0; j2 < 8; ++j2)
    {
        const float dd = hd[j2] * (j2 < 4 ? 1.0 : 1.4142);
        if (hd[j2] > 0.0 && (!split || hz[j2] > nearZ * 1.2) && dd <= bestD * 1.25)
        {
            float2 at = hs[j2] + float2(kDir[j2]) * (hd[j2] - 0.5);   // (mirrored about the edge, into the surface beside the gap)
            if (SrcZ(clamp(int2(floor(at)), lo, hi)) < hz[j2] * 0.9) at = hs[j2];   // (something nearer there: the edge's own pixel)
            if (dd < pickD) { pickD = dd; pick = at; }
        }
    }
    if (pickD < 1e8) return float4(r - pick, 0.0, 1.0);
    return float4(0.0, 0.0, 0.0, 1.0);   // (nothing anywhere near: the finished eye as it is)
}

RWTexture2D<float2> genOut : register(u0);
[numthreads(8, 8, 1)]
void csGen(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= (uint)gcrop.z || tid.y >= (uint)gcrop.w) return;
    V v;
    v.pos = float4(float2(tid.xy) + gcrop.xy + 0.5, 0.0, 1.0);
    v.uv = float2(0.0, 0.0);
    genOut[tid.xy] = psGen(v).xy;
}
