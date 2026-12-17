#version 450
// Motion smoothing: a miss is widened by a pixel (the in-between picture shows the
// plain frame there, and the warped picture next to it is the one that could be
// wrong), seams of the field are found (neighbours whose vectors part by more than 3
// pixels where the picture has detail: a surface the field breaks up; less is a 3D
// scene in perspective, a pixel and a half halfway), and the pixels that changed,
// missed and seamed are counted per screen for the decision
#include "SmoothCommon.glsl"
layout(local_size_x = 16, local_size_y = 16) in;

shared uint sCount[4];

void main()
{
    const ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    const int k = int(gl_GlobalInvocationID.z);
    const int t = int(gl_LocalInvocationIndex);
    if (t < 4)
        sCount[t] = 0u;
    barrier();
    // (the exact mode: the splat cleared for this frame, SmoothSplatCS)
    if ((uFlags & 32768) != 0)
    {
        imageStore(uSplat, ivec3(p, k * 2), uvec4(0xFFFFFFFFu));
        imageStore(uSplat, ivec3(p, k * 2 + 1), uvec4(0xFFFFFFFFu));
    }
    // (a screen the painter took, SmoothPaintCS: only the count of pixels that differ from
    // the frame before, which the plan's rate needs)
    if (PaintedScreen(k))
    {
        if (imageLoad(uNatPrev, ivec3(p, k)).rgb != imageLoad(uNatCur, ivec3(p, k)).rgb)
            atomicAdd(sCount[3], 1u);
        barrier();
        if (t == 0 && sCount[3] != 0u)
            atomicAdd(St.Differ[k], sCount[3]);
        return;
    }
    const uint own = imageLoad(uPickRaw, ivec3(p, k)).r;
    const ivec2 v = UnpackVec(own);
    uint any = 0u;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
            any |= imageLoad(uPickRaw, ivec3(ClampNat(p + ivec2(dx, dy)), k)).r >> 16;
    const bool miss = (any & kFlagMiss) != 0u;
    const bool changed = (any & kFlagChanged) != 0u;
    const ivec2 vr = UnpackVec(imageLoad(uPickRaw, ivec3(ClampNat(p + ivec2(1, 0)), k)).r);
    const ivec2 vd = UnpackVec(imageLoad(uPickRaw, ivec3(ClampNat(p + ivec2(0, 1)), k)).r);
    // (two pixels whose vectors came from their lines' scroll part as the layers do)
    const uint fr = imageLoad(uPickRaw, ivec3(ClampNat(p + ivec2(1, 0)), k)).r >> 16;
    const uint fd = imageLoad(uPickRaw, ivec3(ClampNat(p + ivec2(0, 1)), k)).r >> 16;
    const bool ownScroll = ((own >> 16) & kFlagScroll) != 0u;
    // (the exact mode, uFlags bit 13: either of the two from what the hardware drew, a sprite's
    // or a 3D polygon's own move, the edge of that object: a 3D scene in perspective parts
    // its near and far surfaces, a sprite parts from what is behind it)
    const bool exactEdge = (uFlags & 8192) != 0;
    const bool splitR = max(abs(vr.x - v.x), abs(vr.y - v.y)) > 3 &&
                        !(exactEdge ? (ownScroll || (fr & kFlagScroll) != 0u) : (ownScroll && (fr & kFlagScroll) != 0u));
    const bool splitD = max(abs(vd.x - v.x), abs(vd.y - v.y)) > 3 &&
                        !(exactEdge ? (ownScroll || (fd & kFlagScroll) != 0u) : (ownScroll && (fd & kFlagScroll) != 0u));
    const bool split = splitR || splitD;
    bool seam = false;
    if (split && changed)
    {
        const vec3 lo = imageLoad(uRangeHist, ivec3(p, k)).rgb, hi = imageLoad(uRangeHist, ivec3(p, k + 2)).rgb;
        const vec3 d = (hi - lo) * 255.0;
        seam = d.r + d.g + d.b > 48.0;
    }
    imageStore(uPick, ivec3(p, k), uvec4(PackVec(v, (miss ? kFlagMiss : 0u) | (changed ? kFlagChanged : 0u) | ((own >> 16) & (kFlagSharp | kFlagScroll | kFlagScene | kFlagJump | kFlagSprite)))));
    if (changed)
    {
        atomicAdd(sCount[0], 1u);
        if (miss)
            atomicAdd(sCount[1], 1u);
        if (seam)
            atomicAdd(sCount[2], 1u);
    }
    if (imageLoad(uNatPrev, ivec3(p, k)).rgb != imageLoad(uNatCur, ivec3(p, k)).rgb)
        atomicAdd(sCount[3], 1u);
    barrier();
    if (t == 0)
    {
        if (sCount[3] != 0u) atomicAdd(St.Differ[k], sCount[3]);
        if (sCount[0] != 0u) atomicAdd(St.Changed[k], sCount[0]);
        if (sCount[1] != 0u) atomicAdd(St.Missed[k], sCount[1]);
        if (sCount[2] != 0u) atomicAdd(St.Seams[k], sCount[2]);
    }
}
