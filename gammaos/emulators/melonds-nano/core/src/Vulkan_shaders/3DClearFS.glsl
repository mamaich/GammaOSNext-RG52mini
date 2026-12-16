#version 450

layout(push_constant) uniform PC
{
    uvec4 uColor;
    uint uDepth;
    uint uOpaquePolyID;
    uint uFogFlag;
};

// the one byte attribute buffer (see 3DEdgeBlockFS)
layout(constant_id = 0) const bool cPackedAttr = false;

layout(location = 0) out vec4 oColor;
layout(location = 1) out vec4 oAttr;

#ifdef WAttr
// the depth bytes of the clear plane, see 3DRenderFS
uint DepthBits(float f)
{
    float F = f * 16777216.0;
    float I = floor(F);
    float d = (F - I) - f;
    return uint(int(I) + int(floor(d + 0.5)));
}
#endif

void main()
{
    oColor = vec4(uColor).rgba / 31.0;
#ifdef WAttr
    uint d = DepthBits(float(uDepth) / 16777216.0);
    oAttr = vec4(float(d & 0xFFu) / 255.0, float((d >> 8) & 0xFFu) / 255.0, float(uFogFlag), float((d >> 16) & 0xFFu) / 255.0);
#else
    if (cPackedAttr)
    {
        // the clear plane's flag bit is 0
        oAttr = vec4(float(uOpaquePolyID) / 255.0, 0.0, 0.0, 0.0);
        return;
    }
    oAttr.r = float(uOpaquePolyID) / 63.0;
    oAttr.g = 0;
    oAttr.b = float(uFogFlag);
    oAttr.a = 0;
#endif
}
