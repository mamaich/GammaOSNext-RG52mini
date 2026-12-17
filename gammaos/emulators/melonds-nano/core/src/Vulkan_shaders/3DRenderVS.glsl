#version 450

layout(set = 0, binding = 0, std140) uniform uConfig
{
    vec2 uScreenSize;
    int uDispCnt;
    vec4 uToonColors[32];
    vec4 uEdgeColors[8];
    vec4 uFogColor;
    float uFogDensity[34];
    int uFogOffset;
    int uFogShift;
};

layout(location = 0) in uvec4 vPosition;
layout(location = 1) in uvec4 vColor;
layout(location = 2) in ivec2 vTexcoord;
// R32G32B32_UINT data, read as unsigned and cast like GL did with ivec3
layout(location = 3) in uvec3 vPolygonAttrU;

layout(location = 0) smooth out vec4 fColor;
layout(location = 1) smooth out vec2 fTexcoord;
// per polygon values in one flat integer (one varying scalar instead of
// three): bits 0-5 polygon ID, 6 fog, 7-8 blend mode, 9-10 texture source
// (0 cache, 1 and 2 the 128 and 256 wide captures), 11 no texture, 16-31
// texture layer
layout(location = 2) flat out int fPolyInfo;

#if defined(WBuffer) || defined(WRev)
layout(location = 3) smooth out float fZ;
#endif

#ifdef Outline
// The variant for opaque draws that work out the edge marking flag per pixel
// (3DRenderFS, Outline). Outline weights, linear on the screen (bits 0-2 of
// the attribute word, see BuildPolygon): each one that is not 1 everywhere in
// a triangle is 0 along an edge of the polygon, so the fragment shader finds
// the pixels whose neighbour lies outside the polygon
layout(location = 4) noperspective out vec3 fOutline;
#endif

void main()
{
    ivec3 vPolygonAttr = ivec3(vPolygonAttrU);
    int attr = vPolygonAttr.x;
    int zshift = (attr >> 16) & 0x1F;

#ifdef DepthMargin
    // Draws of polygons with the DS's "equal" depth test (attribute bit 14)
    // that write no depth (DrawPolygons(), pipeline key bit 22). The DS passes
    // such a polygon where its depth is within a margin of the stored one:
    // 0x200 for a Z-buffered frame, 0xFF for a W-buffered one (the software
    // renderer's DepthTest_Equal_Z/W). The hardware test of these draws is
    // LESS_OR_EQUAL (GREATER_OR_EQUAL on the reversed W depth): with the
    // depth it compares moved nearer by the margin, every pixel up to the
    // margin behind the stored depth passes as well, as on the DS (a decal
    // laid on the ground, e.g. a character's shadow, is drawn whole instead
    // of in the pixels where it happens to come out in front). A build of
    // its own, so every other draw runs the shaders it always ran
#if defined(WBuffer) || defined(WRev)
    const uint margin = 0xFFu;
#else
    const uint margin = 0x200u;
#endif
    const uint zfull = vPosition.z << zshift;
    // (0 only when the margin is taken off a depth of the margin or less)
    const uint zmoved = ((attr & (1 << 14)) == 0) ? zfull : (zfull > margin ? zfull - margin : 0u);
#endif

    vec4 fpos;
    fpos.xy = (((vec2(vPosition.xy) ) * 2.0) / uScreenSize) - 1.0;
#ifdef WBuffer
#ifdef DepthMargin
    fZ = float(zmoved) / 16777216.0;
#else
    fZ = float(vPosition.z << zshift) / 16777216.0;
#endif
    fpos.z = 0;
#elif defined(WRev)
    // W-buffering with the hardware depth test: the W-buffer depth z of the
    // vertex is the polygon's normalised W times a power of two, the same
    // factor for every vertex of the polygon, so the depth GL interpolates
    // with perspective correction (z / w linear in screen space, divided by
    // 1 / w) is the reciprocal of what the rasterizer interpolates linearly
    // for a window depth of 1 / z. Depth is stored as 1 / z (float) and
    // tested with the reversed comparisons: no fragment shader depth write.
    // z is never 0 here (a polygon with W = 0 is degenerate and not drawn)
#ifdef DepthMargin
    fpos.z = 1.0 / float(max(zmoved, 1u));
#else
    fpos.z = 1.0 / float(max(vPosition.z << zshift, 1u));
#endif
    // the depth GL wrote, for the fog variant that keeps it in the
    // attribute buffer (WAttr in 3DRenderFS)
    fZ = float(vPosition.z << zshift) / 16777216.0;
#else
    // window depth, same value GL got from (z / 8388608) - 1 in [-1,1]
#ifdef DepthMargin
    fpos.z = float(zmoved) / 16777216.0;
#else
    fpos.z = float(vPosition.z << zshift) / 16777216.0;
#endif
#endif
    fpos.w = float(vPosition.w) / 65536.0f;
    fpos.xyz *= fpos.w;

    int texwidth = vPolygonAttr.z & 0xFFFF;
    int texheight = (vPolygonAttr.z >> 16) & 0xFFFF;
    vec2 texfactor = 1.0 / (16 * vec2(texwidth, texheight));

    vec2 texcoord = vec2(vTexcoord);
    int capyoffset = vPolygonAttr.y >> 16;
    int attrz = 0;
    if (capyoffset != -1)
    {
        texcoord.y += capyoffset;
        if (texwidth == 128)
            attrz = 1;
        else
            attrz = 2;
    }

    fColor = vec4(vColor) / vec4(255.0,255.0,255.0,31.0);
    fTexcoord = texcoord * texfactor;
    int layer = vPolygonAttr.y & 0xFFFF;
    fPolyInfo = ((attr >> 24) & 0x3F) | (((attr >> 15) & 0x1) << 6) | (((attr >> 4) & 0x3) << 7) | (attrz << 9) |
                ((layer == 0xFFFF ? 1 : 0) << 11) | (layer << 16);

#ifdef Outline
    fOutline = vec3(float(attr & 1), float((attr >> 1) & 1), float((attr >> 2) & 1));
#endif

    gl_Position = fpos;
}
