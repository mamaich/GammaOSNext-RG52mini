#version 450

layout(set = 0, binding = 0, std140) uniform ubCaptureConfig
{
    vec2 uInvCaptureSize;
    int uSrcALayer;
    int uSrcBLayer;
    int uSrcBOffset;
    int uDstMode;
    ivec2 uBlendFactors;
    vec4 uSrcAOffset[48];
    float uSrcBColorFactor;
};

layout(location = 0) in ivec2 vPosition;
layout(location = 1) in ivec2 vTexcoord;

layout(location = 0) smooth out vec4 fTexcoord;
#ifdef FusedA
layout(location = 1) smooth out vec2 fSrc;
// the 3D layer coordinate of CaptureFS cSrcA 3: BG0CalcAndFetch()'s without
// mosaic, (offset + source position) / BG size, linear in the position
layout(location = 2) smooth out vec2 fTex3D;

layout(push_constant) uniform PC
{
    ivec4 uSrc0;
    ivec4 uSrc1;
    ivec4 uLine3D;
};
#endif

void main()
{
    vec2 pos = vec2(vPosition) * uInvCaptureSize.xx;
    gl_Position = vec4((pos * 2) - 1, 0, 1);
    fTexcoord.xy = vec2(vTexcoord) / vec2(256,192);
    fTexcoord.z = vTexcoord.y;
    fTexcoord.w = float(vTexcoord.y + uSrcBOffset) / 256.0;
#ifdef FusedA
    fSrc = vec2(vTexcoord);
    fTex3D = (vec2(uLine3D.xy) + vec2(vTexcoord)) / vec2(max(uSrc1.xy, ivec2(1)));
#endif
}
