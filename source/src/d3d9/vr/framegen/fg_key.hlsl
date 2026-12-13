// MODWVR 1.2 frame generator (csKey, csDisp), his helper's source text (host blob 0x140047e90), used with the author's written permission.
// FNVVR change (one line, marked): the body cylinder is also tested without a near-draw slice.
// FNVVR 08/12 (fgmarks0812): with slice.y 1 (no near draw: slice.x 0) a pixel with its own motion skips the body cylinder (marked).
// FNVVR 08/12 (marks1649-0812, d3d9.vrFrameGenNearDraw): slice.z 1 = MODWVR's near draw taken from the first-person mark (velIn.w 2: our first-person
// pass is drawn into the world's depth, no depth slice): the capsules and the body cylinder only for those pixels, as his (marked).
// FNVVR 08/12 (ghost0812): those pixels' distance through the world's near / far, never his slice formula (no slice: it was NaN) (marked).

cbuffer G : register(b0)
{
    float4 fr;      // this frame's lens (unjittered): left right top bottom tangents
    float4 pfr;     // the previous frame's lens (a thing's own motion: what the camera alone gave it)
    float4 gfr;     // the generated frame's lens
    float4 jnf;     // jitter x, y (the sample's offset, render px), near, far
    float4 slice;   // near draw: depth max, near, far; w = depth format (0 D24, 1 F32)
    float4 g0, g1, g2;          // this camera -> the generated frame's camera (the world)
    float4 r0, r1, r2;          // this camera -> the previous frame's camera
    float4 h0[3];               // the left hand: this camera -> the generated camera, moved with its controller
    float4 h1[3];               // the right hand
    float4 bm[3];               // your body
    float4 capA0, capB0, capA1, capB1;   // the hands' capsules (A.w = radius, 0 = none)
    float4 bodyC, bodyU;                 // the body's cylinder: centre + radius, axis + height
    float4 size;    // x, y = the eye as drawn (render px); z = previous camera valid; w = velocity picture valid
    float4 crop;    // the lens crop in the eye as drawn: x0 y0 w h (px)
    float4 ocrop;   // the same crop in the output: x0 y0 w h (px)
    float4 misc;    // x = how far a thing's own motion goes on (0.5: half a game frame); y = reach of the uncovered search (render px); zw = the finished eye's texture size
};
Texture2D<uint> depthIn : register(t0);
Texture2D<float4> velIn : register(t1);

// this pixel's point: where its sample was (render px) and where it lands in the generated frame, and its key (the distance from the new camera)
bool Target(uint2 id, out float2 s, out float2 t, out uint key)
{
    s = float2(0, 0); t = float2(0, 0); key = 0xFFFFFFFFu;
    const float W = size.x, H = size.y;
    const uint raw = depthIn[id];
    const float d = slice.w < 0.5 ? (float)(raw & 0xFFFFFFu) / 16777215.0 : asfloat(raw);
    const float n = jnf.z, f = jnf.w;
    const bool sky = d >= 0.9999995;
    const bool nearMark = slice.x <= 0.0 && slice.z > 0.5;   /* FNVVR marks1649-0812: the first-person mark is the near draw */
    const bool nearDraw = nearMark ? velIn[id].w > 1.5 : (slice.x > 0.0 && d < slice.x);
    const bool anyPixel = slice.x <= 0.0 && !nearMark;   /* FNVVR: no near draw at all: every pixel may be a hand's / the body's */
    float z;
    // FNVVR 08/12 (ghost0812): the slice's own depth range only for MODWVR's slice (slice.x > 0). With the mark as the near draw (nearMark:
    // slice.x 0, slice.y / slice.z our flags 1 / 1) his line gave d / 0 * (1 - 1) = NaN: every first-person pixel was dropped from the key
    // (log 0018: the generated frames' arms / gun eaten at their edges, 'ghost' 1491 against 99 in 0017 before the mark); our first-person
    // pass is drawn into the world's depth: the world's near / far, as every pixel had before marks1649
    if (nearDraw && !nearMark) { const float d2 = d / slice.x; z = slice.y * slice.z / (slice.z - d2 * (slice.z - slice.y)); }
    else z = n * f / (f - d * (f - n));
    s = float2(id) + 0.5 + jnf.xy;
    const float tx = fr.x + s.x / W * (fr.y - fr.x);
    const float ty = fr.z - s.y / H * (fr.z - fr.w);
    const float3 dir = float3(tx, 1.0, ty);
    float3 q;
    if (sky) q = float3(dot(g0.xyz, dir), dot(g1.xyz, dir), dot(g2.xyz, dir));   // at infinity: the turn only
    else
    {
        const float3 p = dir * z;
        int k = -1;
        float best = 1e30;
        [unroll] for (int h = 0; h < 2; ++h)
        {
            const float4 A = h == 0 ? capA0 : capA1;
            const float4 B = h == 0 ? capB0 : capB1;
            if (A.w > 0.0 && (anyPixel || nearDraw))
            {
                const float3 ab = B.xyz - A.xyz;
                const float tt = saturate(dot(p - A.xyz, ab) / max(dot(ab, ab), 1e-6));
                const float dist = length(p - (A.xyz + ab * tt));
                if (dist < A.w && dist < best) { best = dist; k = h; }
            }
        }
        // FNVVR 08/12 (fgmarks0812, d3d9.vrFrameGenObjectMotion; slice.y 1 = on, on foot only): a pixel with a motion of its own (its object-motion
        // vector valid: our arms, gun, Pip-Boy, an NPC near us) is not taken by our body cylinder: it goes on by its own motion below (MODWVR's
        // cylinder is the near draw's alone, so his arms and gun outside the capsules always took their own motion)
        const bool ownFirst = !nearMark && slice.y > 0.5 && size.z > 0.5 && size.w > 0.5 && velIn[id].z > 0.5;
        if (k < 0 && !ownFirst && (nearDraw || anyPixel) && bodyC.w > 0.0)   /* FNVVR: also without a near draw (our cabin / own body: camera-locked) */
        {
            const float3 v = p - bodyC.xyz;
            const float along = dot(v, bodyU.xyz);
            const float radial = length(v - along * bodyU.xyz);
            if (radial < bodyC.w && along > -bodyC.w && along < bodyU.w) k = 2;
        }
        float4 m0 = g0, m1 = g1, m2 = g2;
        if (k == 0) { m0 = h0[0]; m1 = h0[1]; m2 = h0[2]; }
        else if (k == 1) { m0 = h1[0]; m1 = h1[1]; m2 = h1[2]; }
        else if (k == 2) { m0 = bm[0]; m1 = bm[1]; m2 = bm[2]; }
        float3 pm = p;
        // A THING WITH ITS OWN MOTION (an NPC, a creature, a door, grass in the wind, YOUR OWN HANDS, ARMS, GUN, PIP-BOY): its motion over the
        // last game frame IN 3D, carried on by misc.x of a game frame, then seen through the generated camera. (11-26, the user's hands snapping
        // while he ran: this was its screen motion less the camera's, scaled in pixels - for a thing half a metre away that rides with you those
        // are two big shifts that should cancel, and a pixel shift is not linear as you close in on it: 10-15 % of them was left, 6-30 px every
        // generated picture.) Where it was last frame: its pixel then (the velocity picture) through last frame's lens, at its depth from the
        // camera now (exact for what rides with you; a far thing's depth hardly changes in a frame), into this camera's space.
        if (k < 0 && size.z > 0.5 && size.w > 0.5)
        {
            const float4 v = velIn[id];
            if (v.z > 0.5)
            {
                const float2 sp = s + v.xy;   // (its pixel last frame, as the velocity picture has it: previous minus now)
                const float3 dPrev = float3(pfr.x + sp.x / W * (pfr.y - pfr.x), 1.0, pfr.z - sp.y / H * (pfr.z - pfr.w));
                const float3 was = dPrev * p.y;   // where it was, as last frame's camera saw it
                const float3 x = was - float3(r0.w, r1.w, r2.w);
                const float3 prevP = float3(dot(float3(r0.x, r1.x, r2.x), x), dot(float3(r0.y, r1.y, r2.y), x), dot(float3(r0.z, r1.z, r2.z), x));
                const float3 mv3 = p - prevP;   // its own motion over the last game frame (this camera's space)
                // (more than 35 % of its distance in a frame: a jump, not a motion - judged by the smaller of its motion through the world and its
                //  motion as you saw it. 11-26, his own play recorded: a gun held close to the face while he ran moved 4-5 cm through the WORLD in
                //  a two-headset-frame step - over the limit at 15 cm from the eye - and for that one generated picture it was left behind as
                //  scenery, 20-90 px off: "an after image of my arm ... to where it never is". What rides with you hardly moves as you see it.)
                const float3 mvSeen = p - was;
                if (min(dot(mv3, mv3), dot(mvSeen, mvSeen)) < 0.1225 * p.y * p.y) pm = p + misc.x * mv3;
            }
        }
        q = float3(dot(m0.xyz, pm) + m0.w, dot(m1.xyz, pm) + m1.w, dot(m2.xyz, pm) + m2.w);
    }
    if (q.y < 1e-3) return false;
    t = float2((q.x / q.y - gfr.x) / (gfr.y - gfr.x) * W, (gfr.z - q.z / q.y) / (gfr.z - gfr.w) * H);
    if (!(abs(t.x) < 1e6 && abs(t.y) < 1e6)) return false;
    key = sky ? 0x7F000000u : asuint(q.y);   // (a positive float's bits order as the float does: the nearest is the smallest)
    return true;
}
bool InCrop(int2 c) { return c.x >= (int)crop.x && c.y >= (int)crop.y && c.x < (int)(crop.x + crop.z) && c.y < (int)(crop.y + crop.w); }

RWTexture2D<uint> keyOut : register(u0);
[numthreads(8, 8, 1)]
void csKey(uint3 tid : SV_DispatchThreadID)
{
    const uint2 id = tid.xy + (uint2)crop.xy;
    if (id.x >= (uint)(crop.x + crop.z) || id.y >= (uint)(crop.y + crop.w)) return;
    float2 s, t; uint key;
    if (!Target(id, s, t, key)) return;
    const int2 c = int2(floor(t));
    if (!InCrop(c)) return;
    InterlockedMin(keyOut[c], key);
}

Texture2D<uint> keyIn : register(t2);
RWTexture2D<uint> dispOut : register(u0);
[numthreads(8, 8, 1)]
void csDisp(uint3 tid : SV_DispatchThreadID)
{
    const uint2 id = tid.xy + (uint2)crop.xy;
    if (id.x >= (uint)(crop.x + crop.z) || id.y >= (uint)(crop.y + crop.w)) return;
    float2 s, t; uint key;
    if (!Target(id, s, t, key)) return;
    const int2 c = int2(floor(t));
    if (!InCrop(c)) return;
    if (keyIn[c] != key) return;
    const float2 dd = t - s;
    dispOut[c] = f32tof16(dd.x) | (f32tof16(dd.y) << 16);
}
