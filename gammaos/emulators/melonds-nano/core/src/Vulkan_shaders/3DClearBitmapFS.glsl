#version 450

layout(set = 1, binding = 0) uniform usampler2D ClearBitmapColor;
layout(set = 1, binding = 1) uniform usampler2D ClearBitmapDepth;

layout(push_constant) uniform PC
{
    vec2 uClearBitmapOffset;
    uint uOpaquePolyID;
};

layout(location = 0) smooth in vec2 fTexcoord;

// the one byte attribute buffer (see 3DEdgeBlockFS)
layout(constant_id = 0) const bool cPackedAttr = false;

layout(location = 0) out vec4 oColor;
layout(location = 1) out vec4 oAttr;

void main()
{
    vec2 pos = fTexcoord + uClearBitmapOffset;

    vec4 color = vec4(texture(ClearBitmapColor, pos)) / vec4(63,63,63,31);
    uint depth = texture(ClearBitmapDepth, pos).r;
#ifdef WRev
    // reversed W-buffer depth, see 3DRenderVS
    float fdepth = 1.0 / float(max(depth & 0xFFFFFFu, 1u));
#else
    float fdepth = float(depth & 0xFFFFFFu) / 16777216.0;
#endif

    oColor = color;
#ifdef WAttr
    // the depth bytes GL's depth buffer held, see 3DRenderFS
    {
        float f = float(depth & 0xFFFFFFu) / 16777216.0;
        float F = f * 16777216.0;
        float I = floor(F);
        float dd = (F - I) - f;
        uint d = uint(int(I) + int(floor(dd + 0.5)));
        oAttr = vec4(float(d & 0xFFu) / 255.0, float((d >> 8) & 0xFFu) / 255.0, float(depth >> 24), float((d >> 16) & 0xFFu) / 255.0);
    }
#else
    if (cPackedAttr)
    {
        // the clear plane's flag bit is 0
        oAttr = vec4(float(uOpaquePolyID) / 255.0, 0.0, 0.0, 0.0);
        gl_FragDepth = fdepth;
        return;
    }
    oAttr.r = float(uOpaquePolyID) / 63.0;
    oAttr.g = 0;
    oAttr.b = float(depth >> 24);
    oAttr.a = 0;
#endif
    gl_FragDepth = fdepth;
}
