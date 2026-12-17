#version 450
// Motion smoothing: the two in-between pictures at the source's resolution. A pixel
// at phase t (0 A, 1 B) blends A read t of its native pixel's vector back and B read
// the rest of it forward; a miss shows A as it is, a screen planned whole shows A
// whole, phase 0 is A and phase 1 is B (SmoothDecideCS: B only ever shows on its own
// refresh, never early).
#include "SmoothCommon.glsl"
layout(local_size_x = 16, local_size_y = 16) in;

vec4 Hist(ivec2 q, ivec4 o)
{
    q = clamp(q, ivec2(0), ivec2(kNatW, kNatH) * o.w - 1);
    return imageLoad(uHist, ivec3(o.xy + q, o.z));
}

// (q, d: out-image pixels; the history is kept at the out images' scale, the source
// is read at its own through SrcAtOut)
vec4 Between(ivec2 q, int k, int phase, bool whole, uint pick)
{
    const ivec4 o = uOut[k];
    // (tests, MELONDS_NANO_SMOOTH_SHOW=5: the history as it is)
    if ((uFlags & 64) != 0)
        return Hist(q, o);
    if (phase >= 1024)
        return SrcAtOut(vec2(q), k);
    const bool nearA = phase < 512;
    // (a screen shown whole: A, so the frame lands at the same point of its frame as always; a
    // pixel that missed, among pixels that move: the frame nearer in time, half a step off at most)
    if (phase <= 0 || (whole && (uFlags & 1) == 0))
        return Hist(q, o);
    if (((pick >> 16) & kFlagJump) != 0u && (uFlags & 1) == 0)
        return SrcAtOut(vec2(q), k);
    if (((pick >> 16) & kFlagMiss) != 0u && (uFlags & 1) == 0)
        return nearA ? Hist(q, o) : SrcAtOut(vec2(q), k);
    const ivec2 v = UnpackVec(pick);
    const float t = float(phase) / 1024.0;
    const vec2 d = vec2(v * o.w);
    const ivec2 qa = q - ivec2(floor(d * t + 0.5));
    const vec2 qb = vec2(q) + d * (1.0 - t);
    if ((uFlags & 1) != 0)
    {
        // (tests, MELONDS_NANO_SMOOTH_SHOW: 1 the pixels' vectors, 2 the blocks' searched
        // vectors, 3 how far the two native frames differ there)
        const ivec2 np = q / o.w;
        if ((uFlags & 8) != 0)
            return vec4(vec3(float(Sad3(NatHist(np, k), NatCur(np, k))) / 96.0), 1.0);
        if ((uFlags & 128) != 0)
        {
            // (6: the 3D scene's moves, the frame before's in red/green, none black)
            const uvec2 mm = (((uFlags >> 8) & 3) == k + 1) ? texelFetch(uScene, np, 0).rg : uvec2(0u);
            const uint m = (uFlags & 2048) != 0 ? mm.g : mm.r;
            if (m == 0u)
                return vec4(0.0, 0.0, 0.0, 1.0);
            return vec4(0.5 + vec2(UnpackVec(m)) / 16.0, 1.0, 1.0);
        }
        if ((uFlags & 32) != 0)
        {
            const uint f = pick >> 16;
            return vec4((f & kFlagMiss) != 0u ? 1.0 : 0.0, (f & kFlagScroll) != 0u ? 1.0 : 0.0, (f & kFlagSharp) != 0u ? 1.0 : 0.0, 1.0);
        }
        if ((uFlags & 16) != 0)
            return vec4(0.5 + vec2(UnpackVec(imageLoad(uFieldRaw, ivec3(np / kBlock, k)).r)) / 16.0, 0.25, 1.0);
        return vec4(0.5 + vec2(v) / 16.0, nearA ? 0.0 : 1.0, 1.0);
    }
    // (the exact mode: a picture that slides in at the screen's edge is only in the frame that has it on
    // the screen; the other's place for it lies outside, where its edge pixels would be repeated)
    if ((uFlags & 16384) != 0)
    {
        const ivec2 size = ivec2(kNatW, kNatH) * o.w;
        const bool aOut = any(lessThan(qa, ivec2(0))) || any(greaterThanEqual(qa, size));
        const bool bOut = any(lessThan(qb, vec2(0.0))) || any(greaterThanEqual(qb, vec2(size)));
        if (aOut && !bOut)
            return SrcAtOut(qb, k);
        if (bOut && !aOut)
            return Hist(qa, o);
    }
    if (((pick >> 16) & kFlagSharp) != 0u)
        return nearA ? Hist(qa, o) : SrcAtOut(qb, k);
    const vec4 ca = Hist(qa, o), cb = SrcAtOut(qb, k);
    // (the exact mode: where the two frames' samples along the move differ plainly, the move does not hold at
    // the pixel (an edge that moved another way, a border that grew by a line): the nearer frame's, not a mix
    // of the two that neither frame has, a dark row along a border's edge)
    if ((uFlags & 16384) != 0)
    {
        const vec3 d = abs(ca.rgb - cb.rgb);
        if (d.r + d.g + d.b > 96.0 / 255.0)
            return nearA ? ca : cb;
    }
    return mix(ca, cb, t);
}

void main()
{
    const int k = int(gl_GlobalInvocationID.z);
    // (a screen the painter took, SmoothPaintCS: it paints the in-between pictures; B itself
    // is copied here)
    if (PaintedScreen(k) && St.Phase1[k] > 0 && St.Phase1[k] < 1024 && ((uFlags & 4) == 0 || (St.Phase2[k] > 0 && St.Phase2[k] < 1024)))
        return;
    const ivec4 o = uOut[k];
    const ivec2 q = ivec2(gl_GlobalInvocationID.xy);
    if (q.x >= kNatW * o.w || q.y >= kNatH * o.w)
        return;
    uint pick = imageLoad(uPick, ivec3(q / o.w, k)).r;
    // (the exact mode, the 3D scene's screen: the move of what lands here at each picture's
    // moment, SmoothSplatCS; where nothing lands, the pixel's own)
    uint pick1 = pick, pick2 = pick;
    if ((uFlags & 32768) != 0 && ((uFlags >> 8) & 3) == k + 1)
    {
        const uint s1 = imageLoad(uSplat, ivec3(q / o.w, k * 2)).r;
        const uint s2 = imageLoad(uSplat, ivec3(q / o.w, k * 2 + 1)).r;
        if (s1 != 0xFFFFFFFFu)
            pick1 = imageLoad(uPick, ivec3(int(s1 & 0xFFFFu) % kNatW, int(s1 & 0xFFFFu) / kNatW, k)).r;
        if (s2 != 0xFFFFFFFFu)
            pick2 = imageLoad(uPick, ivec3(int(s2 & 0xFFFFu) % kNatW, int(s2 & 0xFFFFu) / kNatW, k)).r;
    }
    // (a screen drawn along its own vector: every changed pixel takes it, blended)
    if ((St.Global & (1u << k)) != 0u)
        pick = ((pick >> 16) & kFlagChanged) != 0u ? (St.Dominant[k] & 0xFFFFu) : 0u;
    const ivec3 at = ivec3(o.xy + q, o.z);
    if ((St.Global & (1u << k)) != 0u)
        pick1 = pick2 = pick;
    imageStore(uMid1, at, Between(q, k, St.Phase1[k], (St.Whole1 & (1u << k)) != 0u, pick1));
    if ((uFlags & 4) != 0)
        imageStore(uMid2, at, Between(q, k, St.Phase2[k], (St.Whole2 & (1u << k)) != 0u, pick2));
}
