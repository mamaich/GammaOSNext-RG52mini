#version 450
// Motion smoothing: the frame becomes the history when the plan says so (every new
// picture at one a frame; the repeat of each new picture at one every second frame):
// the source's screens, their native pixels, ranges and vector field (and every frame
// the native pixels as the frame just before)
#include "SmoothCommon.glsl"
layout(local_size_x = 16, local_size_y = 16) in;

void main()
{
    const int k = int(gl_GlobalInvocationID.z);
    const ivec4 o = uOut[k];
    const ivec2 q = ivec2(gl_GlobalInvocationID.xy);
    // (the frame just before, for the next frame's repeat test: every frame)
    if (q.x < kNatW && q.y < kNatH)
        imageStore(uNatPrev, ivec3(q, k), imageLoad(uNatCur, ivec3(q, k)));
    if (St.Keep[k] == 0u)
        return;
    if (q.x < kNatW * o.w && q.y < kNatH * o.w)
        imageStore(uHist, ivec3(o.xy + q, o.z), SrcAtOut(vec2(q), k));
    if (q.x < kNatW && q.y < kNatH)
    {
        imageStore(uNatHist, ivec3(q, k), imageLoad(uNatCur, ivec3(q, k)));
        imageStore(uRangeHist, ivec3(q, k), imageLoad(uRangeCur, ivec3(q, k)));
        imageStore(uRangeHist, ivec3(q, k + 2), imageLoad(uRangeCur, ivec3(q, k + 2)));
    }
    if (q.x < kBlocksX && q.y < kBlocksY)
        imageStore(uFieldHist, ivec3(q, k), imageLoad(uField, ivec3(q, k)));
}
