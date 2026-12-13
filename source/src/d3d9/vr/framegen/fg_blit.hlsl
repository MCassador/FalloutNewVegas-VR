// MODWVR 1.2 frame generator's final warp (nvvr_genblit "ps"), his plugin's source text (0x10dd9351), used with the author's written permission.
// Reconstructed from the text (the strings dump left out the lines of a lone brace). FNVVR addition: csBlit runs his ps unchanged as a compute
// pass writing an RGBA8 picture (an XR swapchain in sRGB cannot be written as storage; the picture is copied into it bit for bit)
cbuffer B : register(b0) { float4 oc; float4 cr; float4 sz; float4 ord; float4 ofov; float4 nfov; float4 m0; float4 m1; float4 m2; float4 ovf; };   // (FNVVR 08/12 fgpanel0812: ofov.. ovf the overlays)   // (FNVVR: sz.zw the output size, ord.x 1 = B G R A order, ord.y the half mode's 2)   // oc: the crop in the headset's picture (px); cr: the crop in the eye as drawn (render px); sz.xy: the frame's size
Texture2D<float2> g : register(t0);   // per render-size pixel of the crop: how far back to read the frame (render px)
Texture2D<float4> f : register(t1);   // the frame it was made from, the full size
SamplerState s : register(s0);
// FNVVR 08/12 (fgpanel0812, d3d9.vrFrameGenPanelsAfter): our panels drawn apart (premultiplied alpha, the eye's picture size), composed over the
// generated picture: on the head at the same place on the screen; the others and the lasers turned by the head's turn since they were drawn
Texture2D<float4> ovHead  : register(t2);
Texture2D<float4> ovOther : register(t3);
float2 OverlayUv(float2 t)   // a direction's tangents in the overlay's view -> its picture (0..1, top row at the view's up)
{
    return float2((t.x - ofov.x) / (ofov.y - ofov.x), (ofov.z - t.y) / (ofov.z - ofov.w));
}
float3 OverOverlay(float3 c, Texture2D<float4> o, float2 uv)
{
    if (any(uv < 0.0) || any(uv > 1.0)) return c;
    const float4 p = o.SampleLevel(s, uv, 0);
    return p.rgb + c * (1.0 - p.a);
}
float3 CatRom(float2 px)   // (5 bilinear taps: as sharp as the frame - the generator's own before v2)
{
    const float2 t1 = floor(px - 0.5) + 0.5; const float2 q = px - t1;
    const float2 w0 = q * (-0.5 + q * (1.0 - 0.5 * q)), w1 = 1.0 + q * q * (-2.5 + 1.5 * q), w2 = q * (0.5 + q * (2.0 - 1.5 * q)), w3 = q * q * (-0.5 + 0.5 * q);
    const float2 w12 = w1 + w2, o12 = w2 / w12;
    const float2 p0 = (t1 - 1.0) / sz.xy, p3 = (t1 + 2.0) / sz.xy, p12 = (t1 + o12) / sz.xy;
    float3 r = f.SampleLevel(s, float2(p12.x, p0.y), 0).rgb * (w12.x * w0.y);
    r += f.SampleLevel(s, float2(p0.x, p12.y), 0).rgb * (w0.x * w12.y);
    r += f.SampleLevel(s, float2(p12.x, p12.y), 0).rgb * (w12.x * w12.y);
    r += f.SampleLevel(s, float2(p3.x, p12.y), 0).rgb * (w3.x * w12.y);
    r += f.SampleLevel(s, float2(p12.x, p3.y), 0).rgb * (w12.x * w3.y);
    return saturate(r / (w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y));
}
struct V { float4 pos : SV_Position; };
float4 ps(V i) : SV_Target
{
    const float2 p = i.pos.xy;
    if (p.x < oc.x || p.y < oc.y || p.x >= oc.x + oc.z || p.y >= oc.y + oc.w) return float4(0, 0, 0, 1);
    const float2 r = cr.xy + (p - oc.xy) * (cr.zw / oc.zw);                      // this pixel in the eye as drawn
    const int2 c = clamp(int2(floor(r - cr.xy)), int2(0, 0), int2(cr.zw) - 1);   // its pixel of the generated picture
    const float2 rs = r - g.Load(int3(c, 0));                                   // where it was in the frame
    const float2 q = oc.xy + (rs - cr.xy) * (oc.zw / cr.zw);
    return float4(CatRom(clamp(q, oc.xy + 0.5, oc.xy + oc.zw - 0.5)), 1);
}
// FNVVR 08/12 (ghost0812): MODWVR's own half mode (his 'psHalf', same text 0x10dd9351): a pixel = the 2x2 of the full picture round its point
// (one bilinear tap) lifted by a 0.08 sharpen against four neighbours 2 full pixels off. Before, the half mode ran the full mode's
// Catmull-Rom at the 2x2's corner (his "v2's way", 77-81 % of the detail by his own measure, and harder edges that shimmer)
float4 psHalf(V i)
{
    const float2 p = i.pos.xy;   // (csBlit passes the half pixel's point already doubled: his i.pos.xy * 2)
    if (p.x < oc.x || p.y < oc.y || p.x >= oc.x + oc.z || p.y >= oc.y + oc.w) return float4(0, 0, 0, 1);
    const float2 r = cr.xy + (p - oc.xy) * (cr.zw / oc.zw);
    const int2 c = clamp(int2(floor(r - cr.xy)), int2(0, 0), int2(cr.zw) - 1);
    const float2 rs = r - g.Load(int3(c, 0));
    const float2 q = oc.xy + (rs - cr.xy) * (oc.zw / cr.zw);
    const float2 lo = oc.xy + 1.0, hi = oc.xy + oc.zw - 1.0;
    const float3 c0 = f.SampleLevel(s, clamp(q, lo, hi) / sz.xy, 0).rgb;
    const float3 nb = (f.SampleLevel(s, clamp(q + float2(2, 0), lo, hi) / sz.xy, 0).rgb + f.SampleLevel(s, clamp(q - float2(2, 0), lo, hi) / sz.xy, 0).rgb
                     + f.SampleLevel(s, clamp(q + float2(0, 2), lo, hi) / sz.xy, 0).rgb + f.SampleLevel(s, clamp(q - float2(0, 2), lo, hi) / sz.xy, 0).rgb) * 0.25;
    return float4(saturate(c0 + 0.08 * (c0 - nb)), 1);
}

RWTexture2D<uint> blitOut : register(u0);   // (FNVVR: 8-bit colour packed by hand, copied bit for bit into the swapchain)
[numthreads(8, 8, 1)]
void csBlit(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= (uint)sz.z || tid.y >= (uint)sz.w) return;
    V v;
    // (MODWVR's half mode: a pixel of the half-size picture = its point in the full picture, ord.y = 2; 1 = full size)
    v.pos = float4((float2(tid.xy) + 0.5) * max(ord.y, 1.0), 0.0, 1.0);
    float4 c = ord.y > 1.5 ? psHalf(v) : ps(v);   // (ghost0812: his psHalf in the half mode)
    // (FNVVR, not his: a NaN / inf answer - a black dot after saturate - replaced by the frame's own pixel there)
    if (any(isnan(c)) || any(isinf(c))) c = float4(f.SampleLevel(s, v.pos.xy / sz.xy, 0).rgb, 1.0);
    c = saturate(c);
    if (ovf.x > 0.5 || ovf.y > 0.5)
    {
        const float2 u = v.pos.xy / sz.xy;   // this pixel in the generated view (its tangents: nfov)
        const float3 d = float3(lerp(nfov.x, nfov.y, u.x), lerp(nfov.z, nfov.w, u.y), -1.0);
        if (ovf.x > 0.5) c.rgb = OverOverlay(c.rgb, ovHead, OverlayUv(d.xy));
        if (ovf.y > 0.5)
        {
            const float3 e = float3(dot(m0.xyz, d), dot(m1.xyz, d), dot(m2.xyz, d));
            if (e.z < -1e-4) c.rgb = OverOverlay(c.rgb, ovOther, OverlayUv(e.xy / -e.z));
        }
        c = saturate(c);
    }
    const uint4 b = uint4(c * 255.0 + 0.5);
    blitOut[tid.xy] = ord.x > 0.5 ? (b.z | (b.y << 8) | (b.x << 16) | (b.w << 24)) : (b.x | (b.y << 8) | (b.z << 16) | (b.w << 24));
}
