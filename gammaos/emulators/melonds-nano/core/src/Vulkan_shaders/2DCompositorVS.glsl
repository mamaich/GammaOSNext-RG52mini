#version 450

// bits 0-7: scale factor (see 2DCompositorFS)
layout(push_constant) uniform PC
{
    int uConfig;
};

layout(location = 0) in vec2 vPosition;

layout(location = 0) smooth out vec4 fTexcoord;

void main()
{
    // GL clip z 0 is window depth 0.5
    gl_Position = vec4((vPosition * 2) - 1, 0.5, 1);
    fTexcoord.xy = vPosition * vec2(256, 192);
    fTexcoord.zw = fTexcoord.xy * (uConfig & 0xFF);
}
