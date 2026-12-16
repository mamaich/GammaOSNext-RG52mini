#version 450

// Edge marking drawn as one quad per tile of TILE x TILE DS pixels (64x48
// tiles, triangle strip of 4 vertices per instance). A tile whose blocks and the
// blocks one DS pixel around it (the neighbours its pixels compare against)
// all hold one polygon ID has no edge pixel, since the edge test only marks
// a pixel against a neighbour with another ID: its quad is collapsed
// outside the clip volume and the edge test does not run there.
// BlockBuffer is 3DEdgeBlockFS's output: ID / 255 per DS pixel, 1.0 for a
// block holding several IDs.

// tiles of TILE x TILE DS pixels (even)
#define TILE 4
#define TILESW (256 / TILE)
#define TILESH (192 / TILE)

// The Under build is for the frames whose block pass writes the RGBA8 image
// with the DS pixels' colours (3DEdgeBlockFS, Under): the same value is in A.
layout(set = 2, binding = 0) uniform sampler2D BlockBuffer;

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
    // depth holds the reversed W-buffer depth (see 3DRenderVS): nearer is larger
    int uDepthRev;
    vec4 uClearColor;   // 6-bit values, 0..63
};

void main()
{
    ivec2 tile = ivec2(gl_InstanceIndex % TILESW, gl_InstanceIndex / TILESW);
    ivec2 org = tile * TILE;

#ifdef Under
    float ref = texelFetch(BlockBuffer, org, 0).a;
#else
    float ref = texelFetch(BlockBuffer, org, 0).r;
#endif
    bool edge = (ref == 1.0);
    // the software renderer's border around the screen holds the clear
    // polygon ID: the neighbours outside the screen compare against it.
    // The gathers below clamp to the screen there.
    if (tile.x == 0 || tile.y == 0 || tile.x == TILESW - 1 || tile.y == TILESH - 1)
        edge = edge || (int(ref * 255.0 + 0.5) != uClearPolyID);

    // the blocks from org - 1 to org + TILE, each gather reads the 2x2
    // texels around the corner it is given
    const vec2 inv = vec2(1.0 / 256.0, 1.0 / 192.0);
    for (int y = 0; y < TILE + 2; y += 2)
        for (int x = 0; x < TILE + 2; x += 2)
#ifdef Under
            edge = edge || any(notEqual(textureGather(BlockBuffer, vec2(org + ivec2(x, y)) * inv, 3), vec4(ref)));
#else
            edge = edge || any(notEqual(textureGather(BlockBuffer, vec2(org + ivec2(x, y)) * inv, 0), vec4(ref)));
#endif

    if (!edge)
    {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    int c = gl_VertexIndex;
    vec2 p = vec2(tile + ivec2(c & 1, c >> 1)) / vec2(TILESW, TILESH);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
