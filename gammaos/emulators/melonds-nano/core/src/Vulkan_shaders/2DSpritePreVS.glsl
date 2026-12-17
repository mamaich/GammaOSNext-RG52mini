#version 450

struct sOAM
{
    ivec2 Position;
    bvec2 Flip;
    ivec2 Size;
    ivec2 BoundSize;
    int OBJMode;
    int Type;
    int PalOffset;
    int TileOffset;
    int TileStride;
    int Rotscale;
    int BGPrio;
    bool Mosaic;
};

layout(set = 0, binding = 0, std140) uniform ubSpriteConfig
{
    int uVRAMMask;
    ivec4 uRotscale[32];
    sOAM uOAM[128];
};

layout(location = 0) in ivec2 vPosition;
layout(location = 1) in int vSpriteIndex;

layout(location = 0) flat out int fSpriteIndex;
layout(location = 1) smooth out vec2 fTexcoord;

void main()
{
    ivec2 sprpos = ivec2((vSpriteIndex & 0xF) * 64, (vSpriteIndex >> 4) * 64);
    ivec2 sprsize = uOAM[vSpriteIndex].Size;
    vec2 vtxpos = vec2(sprpos) + (vPosition * vec2(sprsize));
    vec2 fbsize = vec2(1024, 512);

    // GL clip z 0 is window depth 0.5
    gl_Position = vec4(((vtxpos * 2) / fbsize) - 1, 0.5, 1);
    fSpriteIndex = vSpriteIndex;
    fTexcoord = vPosition * vec2(sprsize);
}
