#version 450
// Motion smoothing, first pass: the source's DS screens averaged down to the DS's own
// pixels (at 4x and above four filtered samples, each the average of the 2x2 texels at
// the centre of a quarter of the DS pixel's square; below, every texel)
#include "SmoothCommon.glsl"
layout(local_size_x = 16, local_size_y = 16) in;

void main()
{
    const ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    const int k = int(gl_GlobalInvocationID.z);
    const ivec4 r = uRegion[k];
    const int s = r.w;
    vec3 sum = vec3(0.0);
    float n = 0.0;
    if (s >= 4)
    {
        const vec2 size = vec2(textureSize(uSrc, 0).xy);
        const float h = float(s) / 4.0;
        for (int j = 0; j < 2; j++)
            for (int i = 0; i < 2; i++)
            {
                // (the centre of the quarter, rounded to a texel corner: the filter takes 2x2)
                const vec2 c = vec2(r.xy + p * s) + floor(vec2(float(2 * i + 1), float(2 * j + 1)) * h + 0.5);
                sum += textureLod(uSrc, vec3(c / size, float(r.z)), 0.0).rgb;
            }
        n = 4.0;
    }
    else
    {
        for (int j = 0; j < s; j++)
            for (int i = 0; i < s; i++)
                sum += texelFetch(uSrc, ivec3(r.xy + p * s + ivec2(i, j), r.z), 0).rgb;
        n = float(s * s);
    }
    imageStore(uNatCur, ivec3(p, k), vec4(sum / n, 1.0));
}
