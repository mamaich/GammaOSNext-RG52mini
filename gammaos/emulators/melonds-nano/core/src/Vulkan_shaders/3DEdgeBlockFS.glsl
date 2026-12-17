#version 450

// Edge marking tiles: one fragment per DS pixel, giving the polygon ID of
// its uScale x uScale block as a byte (ID / 255), or 255 when the block
// holds more than one. 3DEdgeTileVS reads these.
//
// cPackedAttr: the attribute buffer is the one byte form, which frames with
// edge marking and without fog use: the polygon ID in bits 0-5, in bit 6
// the flag of an opaque polygon (0 on the clear plane). The block compares
// whole bytes, so a block whose pixels share the ID but not the flag counts
// as holding several IDs: the edge test then runs on its tile, which only
// costs time (the test itself compares the IDs).
//
// The Outline build is for frames with polygons whose opaque pixels work the
// edge flag out (3DRenderFS, Outline): those set bit 7 of the byte on their
// pixels without the flag. The flag says nothing about which polygon a pixel
// belongs to, so the block leaves it out of its comparison: a tile needs the
// edge test where the IDs change, exactly as without such polygons.
layout(constant_id = 0) const bool cPackedAttr = false;
// the 3x block read by gathers (MELONDS_VK_EDGEGATHER=0: by single texels)
layout(constant_id = 1) const bool cGather3 = true;

layout(set = 1, binding = 1) uniform sampler2D AttrBuffer;

#ifdef Under
// The builds for frames that mix a marked pixel with the colour behind it
// (edge marking with antialiasing, see 3DFinalPassEdgeFS, Under): the edge
// pass writes the colour buffer and cannot read it, so the output is RGBA8
// here, with the block's byte in A and, in RGB, the colour of the DS pixel
// (the texel in the middle of its block, the pixel itself at 1x) as the 3D
// pass left it. Under = 1 fetches that colour; Under = 2 does not (RGB 0):
// it is drawn where no marked pixel can have a polygon of another ID behind
// it, where the colour is never read (VKRenderer3D::MixRegions()).
#if Under == 1
layout(set = 1, binding = 0) uniform sampler2D ColorBuffer;
#endif
#endif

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

layout(location = 0) out vec4 oBlock;

#ifdef Outline
// A byte without bit 7, as a key: byte / 128 without its whole part gives
// the same value for k and k + 128, and the keys of different bytes are
// 1 / 128 apart (bit 7 is only ever set together with bit 6). The texels of
// a block are alike when its lowest and highest key are.
#define KEY(a) (cPackedAttr ? fract((a) * (255.0 / 128.0)) : (a))
#define LOOK4(g) { vec4 k = KEY(g); lo = min(lo, k); hi = max(hi, k); }
#define LOOK1(a) { float k = KEY(a); lo.x = min(lo.x, k); hi.x = max(hi.x, k); }
#else
#define LOOK4(g) mixed = mixed || any(notEqual(g, vec4(ref)));
#define LOOK1(a) mixed = mixed || (a != ref);
#endif

void main()
{
    ivec2 org = ivec2(gl_FragCoord.xy) * uScale;
    int s = uScale;
    float ref = texelFetch(AttrBuffer, org, 0).r;
    bool mixed = false;
#ifdef Outline
    vec4 lo = vec4(KEY(ref)), hi = lo;
#endif

    if ((s & 1) == 0)
    {
        // each gather reads the 2x2 texels around the corner it is given
        vec2 inv = 1.0 / uScreenSize;
        for (int y = 0; y < s; y += 2)
            for (int x = 0; x < s; x += 2)
            {
                vec4 g = textureGather(AttrBuffer, (vec2(org + ivec2(x, y)) + 1.0) * inv, 0);
                LOOK4(g)
            }
    }
    else if (s == 3 && cGather3)
    {
        // 3x: the gathers around the four inner corners of the block read
        // its nine texels (the middle row and column twice), four texture
        // instructions instead of nine
        vec2 inv = 1.0 / uScreenSize;
        for (int y = 0; y < 2; y++)
            for (int x = 0; x < 2; x++)
            {
                vec4 g = textureGather(AttrBuffer, (vec2(org + ivec2(x, y)) + 1.0) * inv, 0);
                LOOK4(g)
            }
    }
    else
    {
        for (int y = 0; y < s; y++)
            for (int x = 0; x < s; x++)
                LOOK1(texelFetch(AttrBuffer, org + ivec2(x, y), 0).r)
    }

#ifdef Outline
    lo.xy = min(lo.xy, lo.zw);
    hi.xy = max(hi.xy, hi.zw);
    mixed = (max(hi.x, hi.y) - min(lo.x, lo.y)) > (0.25 / 128.0);
#endif

    // ref is ID / 63, or the attribute byte / 255
#ifdef Under
    float id;
    if (cPackedAttr)
        id = mixed ? 1.0 : float(int(ref * 255.0 + 0.5) & 0x3F) / 255.0;
    else
        id = mixed ? 1.0 : ref * (63.0 / 255.0);
#if Under == 1
    oBlock = vec4(texelFetch(ColorBuffer, org + ivec2(s >> 1), 0).rgb, id);
#else
    oBlock = vec4(0.0, 0.0, 0.0, id);
#endif
#else
    if (cPackedAttr)
        oBlock = vec4(mixed ? 1.0 : float(int(ref * 255.0 + 0.5) & 0x3F) / 255.0);
    else
        oBlock = vec4(mixed ? 1.0 : ref * (63.0 / 255.0));
#endif
}
