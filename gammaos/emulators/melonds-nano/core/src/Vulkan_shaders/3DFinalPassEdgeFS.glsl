#version 450

layout(set = 1, binding = 0) uniform sampler2D DepthBuffer;
layout(set = 1, binding = 1) uniform sampler2D AttrBuffer;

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

// the one byte attribute buffer (see 3DEdgeBlockFS): the polygon ID in
// bits 0-5, the opaque polygon flag (G and A of the RGBA8 form) in bit 6.
// The Outline build is for frames with polygons whose opaque pixels work the
// edge flag out (3DRenderFS, Outline): bit 7 is then set on the opaque pixels
// of those polygons that do NOT carry the edge flag (G of the RGBA8 form is
// 0 on them while A is 1).
layout(constant_id = 0) const bool cPackedAttr = false;

#ifdef Under
// The build for frames with antialiasing (drawn per marked tile): the colour
// of every DS pixel as the 3D pass left it, in RGB of the block image
// (3DEdgeBlockFS, Under)
layout(set = 2, binding = 0) uniform sampler2D UnderBuffer;
#endif

layout(location = 0) out vec4 oColor;

// polygon ID, and whether an opaque polygon was drawn there (attribute G,
// the same as A: both are written by opaque polygons only, as 1, and are 0
// on the clear plane)
int AttrPolyID(vec4 attr)
{
    if (cPackedAttr)
        return int(attr.r * 255.0 + 0.5) & 0x3F;
    return int(attr.r * 63.0 + 0.5);
}
bool AttrOpaque(vec4 attr)
{
    if (cPackedAttr)
        return attr.r >= (63.5 / 255.0);
    return attr.a >= 0.5;
}

// the software renderer surrounds the screen with a border holding the
// clear polygon ID and clear depth, so neighbours outside the screen
// compare against those values.
// bit 0 of the result: the neighbour makes this pixel an edge
// bit 1: the neighbour holds the clear plane
// The depths are only fetched for neighbours with another polygon ID: the
// texel fetches bound this pass, and inside a polygon every neighbour has
// its ID. RefDepth: this pixel's depth, fetched with the first such neighbour
float RefDepth = -1.0;

int EdgeAgainst(ivec2 coord, int refPolyID, ivec2 refCoord)
{
    int polyid;
    float depth;
    bool clear;

    bool outside = coord.x < 0 || coord.y < 0 || coord.x >= int(uScreenSize.x) || coord.y >= int(uScreenSize.y);
    vec4 attr = vec4(0);
    if (outside)
        polyid = uClearPolyID;
    else
    {
        // attribute alpha is 0 where no opaque polygon was drawn over the
        // clear plane (this also holds with the clear bitmap, whose depth
        // differs per pixel)
        attr = texelFetch(AttrBuffer, coord, 0);
        polyid = AttrPolyID(attr);
    }
    if (polyid == refPolyID)
        return 0;

    if (outside)
    {
        depth = uClearDepth;
        clear = true;
    }
    else
    {
        depth = texelFetch(DepthBuffer, coord, 0).r;
        clear = !AttrOpaque(attr);
    }
    if (RefDepth < 0.0)
        RefDepth = texelFetch(DepthBuffer, refCoord, 0).r;
    float refDepth = RefDepth;

    bool nearer = (uDepthRev != 0) ? (refDepth > depth) : (refDepth < depth);
    if (nearer)
        return clear ? 3 : 1;
    return 0;
}

void main()
{
    ivec2 coord = ivec2(gl_FragCoord.xy);

    vec4 attr = texelFetch(AttrBuffer, coord, 0);

    // the edge flag is set by opaque polygon pixels and kept by
    // translucent pixels drawn over them, clear pixels never have it
#ifdef Outline
    if (cPackedAttr ? (attr.r < (63.5 / 255.0) || attr.r >= (127.5 / 255.0)) : (attr.g == 0.0))
        discard;
#else
    if (cPackedAttr ? !AttrOpaque(attr) : (attr.g == 0.0))
        discard;
#endif

    int polyid = AttrPolyID(attr);

    // neighbours are one DS pixel away, which is uScale pixels here
    int s = uScale;
#ifdef Under
    // (each neighbour's answer kept: the first that made this pixel an edge
    // gives the colour behind it, see below)
    int e0 = EdgeAgainst(coord + ivec2(0,-s), polyid, coord);
    int e1 = EdgeAgainst(coord + ivec2(0, s), polyid, coord);
    int e2 = EdgeAgainst(coord + ivec2(-s,0), polyid, coord);
    int e3 = EdgeAgainst(coord + ivec2( s,0), polyid, coord);
    int e = e0 | e1 | e2 | e3;
    if (e == 0)
        discard;
#else
    int e = EdgeAgainst(coord + ivec2(0,-s), polyid, coord) |
            EdgeAgainst(coord + ivec2(0, s), polyid, coord) |
            EdgeAgainst(coord + ivec2(-s,0), polyid, coord) |
            EdgeAgainst(coord + ivec2( s,0), polyid, coord);
    if (e == 0)
        discard;
#endif

    // without antialiasing the colour is replaced by the edge colour
    // (blend ONE, ZERO), and the alpha is blended as dst * constant + src
    // with the constant 1 and src 0, which keeps the pixel's alpha.
    // With antialiasing the software renderer sets the coverage of a
    // marked pixel to 16, so the antialiasing step gives it
    // (top * 17 + bottom * 15) / 32 for alpha (constant 17/32, src the
    // bottom part), and the same for the colour if the bottom alpha is
    // not zero, which is done here on the 6-bit values.
    // The pixel underneath is the clear plane when a neighbour that marked
    // it holds the clear plane, otherwise it is taken as an opaque polygon
    // pixel whose colour is not known here, so the colour stays the edge
    // colour (the Under build takes the neighbour's, see below). The colour
    // of the clear bitmap is not known here either.
    vec4 ret;
    ret.rgb = uEdgeColors[polyid >> 3].rgb;
    ret.a = 0.0;
    if ((uDispCnt & (1<<4)) != 0)
    {
        bool botclear = ((e & 2) != 0);
        float bota = botclear ? uClearAlpha : 1.0;
        ret.a = bota * (15.0 / 32.0);

        if (botclear && (uClearBitmap == 0) && (uClearAlpha > 0.0))
        {
            ivec3 top = ivec3(ret.rgb * 63.0 + 0.5);
            ivec3 bot = ivec3(uClearColor.rgb + 0.5);
            ret.rgb = vec3(((top * 17) + (bot * 15)) >> 5) / 63.0;
        }
#ifdef Under
        // Over a polygon: the software renderer keeps the pixel the marked
        // one was drawn over and mixes the two the same way. That pixel is
        // gone here; what lies behind an outline shows in the neighbour that
        // made this pixel an edge (it is behind it and of another polygon),
        // so its DS pixel's colour, as the 3D pass left it, takes its place
        // (the first such neighbour in the order of the tests; none of them
        // holds the clear plane here). On the 6-bit values, as above.
        // UnderBuffer has one texel per DS pixel: fetched by the position on
        // the screen, nearest (no division per pixel).
        if (!botclear)
        {
            ivec2 off = (e0 != 0) ? ivec2(0, -s) : (e1 != 0) ? ivec2(0, s) : (e2 != 0) ? ivec2(-s, 0) : ivec2(s, 0);
            vec3 under = textureLod(UnderBuffer, (vec2(coord + off) + 0.5) / uScreenSize, 0).rgb;
            ivec3 top = ivec3(ret.rgb * 63.0 + 0.5);
            ivec3 bot = ivec3(under * 63.0 + 0.5);
            ret.rgb = vec3(((top * 17) + (bot * 15)) >> 5) / 63.0;
        }
#endif
    }

    oColor = ret;
}
