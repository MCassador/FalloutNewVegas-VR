// FNVVR (01/12, not MODWVR's): the game's depth of an eye (multisampled or not) to the raw 32-bit picture MODWVR's csKey reads (F32: slice.w 1)
#ifdef MULTISAMPLED
Texture2DMS<float> depthSrc : register(t0);
#else
Texture2D<float> depthSrc : register(t0);
#endif
RWTexture2D<uint> rawOut : register(u0);
[numthreads(8, 8, 1)]
void csDepth(uint3 tid : SV_DispatchThreadID)
{
    uint w, h;
#ifdef MULTISAMPLED
    uint n;
    depthSrc.GetDimensions(w, h, n);
#else
    depthSrc.GetDimensions(w, h);
#endif
#ifdef HALF
    // (MODWVR's half mode, our depth side: half the size each way, the NEAREST of each 2x2 so a near edge is never lost)
    const uint hw = (w + 1) / 2, hh = (h + 1) / 2;
    if (tid.x >= hw || tid.y >= hh) return;
    float d = 1.0;
    [unroll] for (uint y = 0; y < 2; ++y)
        [unroll] for (uint x = 0; x < 2; ++x)
        {
            const int2 c = int2(min(tid.x * 2 + x, w - 1), min(tid.y * 2 + y, h - 1));
#ifdef MULTISAMPLED
            d = min(d, depthSrc.Load(c, 0));
#else
            d = min(d, depthSrc.Load(int3(c, 0)));
#endif
        }
    rawOut[tid.xy] = asuint(d);
#else
    if (tid.x >= w || tid.y >= h) return;
#ifdef MULTISAMPLED
    rawOut[tid.xy] = asuint(depthSrc.Load(int2(tid.xy), 0));
#else
    rawOut[tid.xy] = asuint(depthSrc.Load(int3(tid.xy, 0)));
#endif
#endif
}
