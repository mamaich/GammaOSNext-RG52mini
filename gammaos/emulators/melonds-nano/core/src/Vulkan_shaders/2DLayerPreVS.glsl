#version 450

struct sBGConfig
{
    ivec2 Size;
    int Type;
    int PalOffset;
    int TileOffset;
    int MapOffset;
    bool Clamp;
};

layout(set = 0, binding = 0, std140) uniform ubBGConfig
{
    int uVRAMMask;
    sBGConfig uBGConfig[4];
};

layout(push_constant) uniform PC
{
    int uCurBG;
};

layout(location = 0) in vec2 vPosition;

layout(location = 0) smooth out vec2 fTexcoord;

void main()
{
    // GL clip z 0 is window depth 0.5
    gl_Position = vec4((vPosition * 2) - 1, 0.5, 1);
    fTexcoord = vPosition * vec2(uBGConfig[uCurBG].Size);
}
