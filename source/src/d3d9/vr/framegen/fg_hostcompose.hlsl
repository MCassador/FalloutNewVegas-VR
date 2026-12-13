// FNVVR 08/12 (hostasync0812, d3d9.vrUpscalerHostAsync) - not MODWVR's text. The OpenXR fill thread's picture of a real frame drawn by the
// external upscaler in MODWVR's async way: the host's output (the eye before our panels) with the frame's overlay set over it (our panels,
// lasers and the vehicle tunnel, premultiplied alpha, drawn with the frame's own views: pixel for pixel, no reprojection), 8-bit colour
// packed by hand (the ring picture it is copied into is the eye's B8G8R8A8 format; a storage write of it is not allowed on every driver).
// The overlays' order and blend are fg_blit.hlsl's (the head's first, then the others'): a generated frame and a real one look the same.
// 08/12 (asyncfix0812, d3d9.vrUpscalerHostAsyncColour): the VR menu's colour ("Menos amarelo", "Cor") on the host's output BEFORE the
// overlays, the same math as the same-frame way's pass (fsr2/vr_fsr2_colour.comp, without its CAS): it was why the async way never ran
// with the user's colour (every frame went to FSR 1).
Texture2D<float4> src     : register(t0);   // the host's output (B8G8R8A8_UNORM, its bytes as the game's eye has them)
Texture2D<float4> ovHead  : register(t1);   // panels on the head (a 1x1 transparent picture when none)
Texture2D<float4> ovOther : register(t2);   // the other panels and the lasers (idem)
RWTexture2D<uint> outp    : register(u0);   // the eye's size

[[vk::push_constant]] cbuffer HcPush { float4 hcCol; };   // x: cool (0..6), y: saturation (0.5..2), z: 1 = the colour on

float3 Over(float3 c, Texture2D<float4> o, uint2 p, uint2 size)
{
    uint w, h;
    o.GetDimensions(w, h);
    const int2 q = int2(min((p * uint2(w, h)) / size, uint2(w, h) - 1));
    const float4 v = o.Load(int3(q, 0));
    return v.rgb + c * (1.0 - v.a);
}

float3 Colour(float3 c)
{
    if (hcCol.z == 0.0) return c;
    c = (any(isnan(c)) || any(isinf(c))) ? float3(0.0, 0.0, 0.0) : saturate(c);
    const float3 luma = float3(0.299, 0.587, 0.114);
    const float before = dot(c, luma);
    c *= float3(1.0 - 0.05 * hcCol.x, 1.0 - 0.012 * hcCol.x, 1.0 + 0.10 * hcCol.x);
    c *= before / max(dot(c, luma), 1e-4);
    const float l = dot(c, luma);
    c = l + (c - l) * hcCol.y;
    c = any(isnan(c)) ? float3(0.0, 0.0, 0.0) : c;
    return saturate(c);
}

[numthreads(8, 8, 1)]
void csCompose(uint3 tid : SV_DispatchThreadID)
{
    uint w, h;
    outp.GetDimensions(w, h);
    if (tid.x >= w || tid.y >= h) return;
    float3 c = Colour(src.Load(int3(tid.xy, 0)).rgb);
    c = Over(c, ovHead, tid.xy, uint2(w, h));
    c = Over(c, ovOther, tid.xy, uint2(w, h));
    const uint3 b = uint3(saturate(c) * 255.0 + 0.5);
    outp[tid.xy] = b.z | (b.y << 8) | (b.x << 16) | (255u << 24);   // B G R A in memory (the ring's format)
}
