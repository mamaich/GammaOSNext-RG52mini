#version 450

// Fog drawn as one quad per tile of TILE x TILE DS pixels (64x48 tiles,
// triangle strip of 4 vertices per instance). A tile that holds no pixel
// with the fog flag (its bit in uFogTiles clear, see
// VKRenderer3D::SetFogTiles()) is left as it is by the fog pass: its quad is
// collapsed outside the clip volume and the fog shader does not run there.

// tiles of TILE x TILE DS pixels
#define TILE 4
#define TILESW (256 / TILE)
#define TILESH (192 / TILE)

layout(set = 0, binding = 0, std140) uniform uConfig
{
    vec2 uScreenSize;
    int uDispCnt;
    int uScale;
    vec4 uToonColors[32];
    vec4 uEdgeColors[8];
    vec4 uFogColor;
    float uFogDensity[34];
    int uFogOffset;
    int uFogShift;
    int uClearPolyID;
    float uClearDepth;
    float uClearAlpha;
    int uClearBitmap;
    int uDepthRev;
    vec4 uClearColor;
    // bit x & 31 of word x >> 5 of tile row y, two rows per element
    uvec4 uFogTiles[TILESH / 2];
};

void main()
{
    ivec2 tile = ivec2(gl_InstanceIndex % TILESW, gl_InstanceIndex / TILESW);
    uint word = uFogTiles[tile.y >> 1][((tile.y & 1) << 1) | (tile.x >> 5)];

    if (((word >> uint(tile.x & 31)) & 1u) == 0u)
    {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    int c = gl_VertexIndex;
    vec2 p = vec2(tile + ivec2(c & 1, c >> 1)) / vec2(TILESW, TILESH);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
