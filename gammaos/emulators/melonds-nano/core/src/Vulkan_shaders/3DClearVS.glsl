#version 450

layout(location = 0) in vec2 vPosition;

layout(push_constant) uniform PC
{
    uvec4 uColor;
    uint uDepth;
    uint uOpaquePolyID;
    uint uFogFlag;
};

void main()
{
    // window depth, same value GL got from (uDepth / 8388608) - 1 in [-1,1]
#ifdef WRev
    // reversed W-buffer depth, see 3DRenderVS
    float fdepth = 1.0 / float(max(uDepth, 1u));
#else
    float fdepth = float(uDepth) / 16777216.0;
#endif
    gl_Position = vec4(vPosition, fdepth, 1.0);
}
