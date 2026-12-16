#version 450

layout(set = 1, binding = 0) uniform sampler2D DepthBuffer;
layout(set = 1, binding = 1) uniform sampler2D AttrBuffer;

layout(set = 0, binding = 0, std140) uniform uConfig
{
    vec2 uScreenSize;
    int uDispCnt;
    vec4 uToonColors[32];
    vec4 uEdgeColors[8];
    vec4 uFogColor;
    float uFogDensity[34];
    int uFogOffset;
    int uFogShift;
};

layout(location = 0) out vec4 oColor;

vec4 CalculateFog(float depth)
{
    int idepth = int(depth * 16777216.0);
    int densityid, densityfrac;

    if (idepth < uFogOffset)
    {
        densityid = 0;
        densityfrac = 0;
    }
    else
    {
        uint udepth = uint(idepth);
        udepth -= uint(uFogOffset);
        udepth = (udepth >> 2) << uint(uFogShift);

        densityid = int(udepth >> 17);
        if (densityid >= 32)
        {
            densityid = 32;
            densityfrac = 0;
        }
        else
        densityfrac = int(udepth & uint(0x1FFFF));
    }

    float density = mix(uFogDensity[densityid], uFogDensity[densityid+1], float(densityfrac)/131072.0);

    return vec4(density, density, density, density);
}

void main()
{
    ivec2 coord = ivec2(gl_FragCoord.xy);

    vec4 ret = vec4(0,0,0,0);
    vec4 attr = texelFetch(AttrBuffer, coord, 0);
#ifdef WAttr
    // the depth GL's D24 buffer held, kept in the attribute buffer (see
    // 3DRenderFS), read back as the D24 texel would be
    uint d24 = uint(attr.r * 255.0 + 0.5) | (uint(attr.g * 255.0 + 0.5) << 8) | (uint(attr.a * 255.0 + 0.5) << 16);
    if (attr.b != 0) ret = CalculateFog(float(d24) / 16777215.0);
#else
    vec4 depth = texelFetch(DepthBuffer, coord, 0);

    if (attr.b != 0) ret = CalculateFog(depth.r);
#endif

    oColor = ret;
}
