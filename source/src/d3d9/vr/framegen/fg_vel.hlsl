// FNVVR 08/12 (fgmarks0812, d3d9.vrFrameGenObjectMotion; not MODWVR's text): the eye's object-motion picture (vr_object_motion: the actor
// mask with (previous - current) drawn px in red / green, 1 in blue where valid) reduced to the half-size raw depth csKey reads, as csDepth
// reduces the depth: of each 2x2 the sample with the NEAREST depth; its vector halved (raw px). This is MODWVR's velIn (t1).
// 10/12 (npcfg1012, d3d9.vrObjectMotionFsr1): MULTISAMPLED = the game's MSAA depth (FSR 1 + MSAA): each pixel's NEAREST sample; the vector
// picture is the mask resolved (one value a pixel; an edge half covered has blue 0.5, not valid: the camera's motion there)
#ifdef MULTISAMPLED
Texture2DMS<float> depthSrc : register(t0);
#else
Texture2D<float>  depthSrc : register(t0);
#endif
Texture2D<float4> velSrc   : register(t1);
RWTexture2D<float4> velOut : register(u0);
[numthreads(8, 8, 1)]
void csVel(uint3 tid : SV_DispatchThreadID)
{
    uint w, h;
#ifdef MULTISAMPLED
    uint n;
    depthSrc.GetDimensions(w, h, n);
#else
    depthSrc.GetDimensions(w, h);
#endif
#ifdef FULL
    // FNVVR 08/12 (fullgrid0812, d3d9.vrFrameGenFullGrid): csKey at the drawn size, as MODWVR's: the picture as it is (one sample a pixel, its
    // vector in drawn px, never halved), the same guard and the same first-person mark in w
    if (tid.x >= w || tid.y >= h) return;
    const float4 fv = velSrc.Load(int3(tid.xy, 0));
    velOut[tid.xy] = fv.z > 0.5 && all(abs(fv.xy) < 4096.0) ? float4(fv.xy, 1.0, fv.w) : float4(0.0, 0.0, 0.0, fv.w);
#else
    const uint hw = (w + 1) / 2, hh = (h + 1) / 2;
    if (tid.x >= hw || tid.y >= hh) return;
    float d = 2.0;
    int2 best = int2(tid.xy * 2);
    [unroll] for (uint y = 0; y < 2; ++y)
        [unroll] for (uint x = 0; x < 2; ++x)
        {
            const int2 c = int2(min(tid.x * 2 + x, w - 1), min(tid.y * 2 + y, h - 1));
#ifdef MULTISAMPLED
            float dc = 2.0;
            for (uint s = 0; s < n; ++s)
                dc = min(dc, depthSrc.Load(c, s));
#else
            const float dc = depthSrc.Load(int3(c, 0));
#endif
            if (dc < d) { d = dc; best = c; }
        }
    const float4 v = velSrc.Load(int3(best, 0));
    // (marks1649-0812: the mark in w kept also where the vector is not valid: w 2 = a first-person pixel, csKey's near draw)
    velOut[tid.xy] = v.z > 0.5 && all(abs(v.xy) < 4096.0) ? float4(v.xy * 0.5, 1.0, v.w) : float4(0.0, 0.0, 0.0, v.w);
#endif
}
