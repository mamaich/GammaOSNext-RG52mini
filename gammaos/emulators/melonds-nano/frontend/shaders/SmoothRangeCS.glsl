#version 450
// Motion smoothing: each native pixel's 3x3 colour range (per channel minimum and
// maximum), what a sample of the other frame is measured against: a sample inside the
// range of the pixels around where it should be matches (half a pixel of disagreement,
// the 3D re-sampled at another position, is forgiven)
#include "SmoothCommon.glsl"
layout(local_size_x = 16, local_size_y = 16) in;

void main()
{
    const ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    const int k = int(gl_GlobalInvocationID.z);
    vec3 lo = vec3(1.0), hi = vec3(0.0);
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
        {
            const vec3 c = imageLoad(uNatCur, ivec3(ClampNat(p + ivec2(dx, dy)), k)).rgb;
            lo = min(lo, c);
            hi = max(hi, c);
        }
    imageStore(uRangeCur, ivec3(p, k), vec4(lo, 1.0));
    imageStore(uRangeCur, ivec3(p, k + 2), vec4(hi, 1.0));
}
