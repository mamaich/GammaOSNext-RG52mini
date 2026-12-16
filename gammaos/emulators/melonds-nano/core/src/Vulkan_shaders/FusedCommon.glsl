// Shared by FusedOutputFS and CaptureFS (FusedA): the colour the 2D
// compositor apply pass writes for one subpixel, from the DS pixel's resolve
// program and the line's hi-res source. The fetches are 2DCompositorFS's,
// with the chunk's BG config taken from the line entry (s0, s1) instead of
// ubBGConfig.
//
// The includer defines FUSED_SCANLINE_BINDING (set 0, ubScanlineConfig with
// FUSED_NUM_SCANLINES entries), FUSED_TEX3D (the 3D layer with the sampler
// of the draw's wrap mode, repeat or transparent border: one fetch instead
// of a choice between two, which costs far more than the fetch on Mali),
// FUSED_CAPTURE128, FUSED_CAPTURE256 and FUSED_MOSAIC (set 1 bindings), and
// FUSED_SRC_IS_3D(src) (true when the source is the 3D layer, a constant
// where the includer knows it), and FUSED_LINE3D, an ivec4 the draw's lines
// share: BG0 offset x, BG0 offset y minus the line, BG0 mosaic enable and
// mosaic size x of ubScanlineConfig (only read when the source is the 3D
// layer). The y offset of the 3D layer is the line itself, so with the line
// taken out it is the same for all lines and a screen is one draw.

struct sScanline
{
    ivec2 BGOffset[4];
    ivec4 BGRotscale[2];
    int BackColor;
    uint WinRegs;
    int WinMask;
    ivec4 WinPos;
    bvec4 BGMosaicEnable;
    ivec4 MosaicSize;
};

layout(set = 0, binding = FUSED_SCANLINE_BINDING, std140) uniform ubScanlineConfig
{
    sScanline uScanline[FUSED_NUM_SCANLINES];
};

layout(set = 1, binding = FUSED_TEX3D) uniform sampler2D Tex3D;
layout(set = 1, binding = FUSED_CAPTURE128) uniform sampler2DArray Capture128Tex;
layout(set = 1, binding = FUSED_CAPTURE256) uniform sampler2DArray Capture256Tex;
layout(set = 1, binding = FUSED_MOSAIC) uniform isampler2D MosaicTex;

int MosaicX = 0;

vec4 BG0CalcAndFetch(vec2 coord, int sl, ivec4 s1)
{
    // the line's BG0 offset and mosaic enable come with the draw
    // (FUSED_LINE3D, the same for every line of the draw): a load from
    // ubScanlineConfig indexed by the pixel's line costs more than the fetch
    ivec2 bgoffset = ivec2(FUSED_LINE3D.x, FUSED_LINE3D.y + sl);
    vec2 bgpos = vec2(bgoffset.xy) + coord;

    if (FUSED_LINE3D.z != 0)
    {
        bgpos = floor(bgpos) - vec2(MosaicX, 0);
    }

    // s1.z (clamp) chose the sampler
    return textureLod(Tex3D, bgpos / vec2(s1.xy), 0);
}

vec4 BGCaptureFetch(int bg, vec2 coord, int sl, ivec4 s0, ivec4 s1)
{
    ivec2 bgoffset = uScanline[sl].BGOffset[bg];
    vec2 bgpos;
    {
        bgpos = vec2(bgoffset.xy) / 256;
        vec4 rotscale = vec4(uScanline[sl].BGRotscale[bg - 2]) / 256;
        mat2 rsmatrix = mat2(rotscale.xy, rotscale.zw);
        bgpos = bgpos + (coord * rsmatrix);
    }
    if (uScanline[sl].BGMosaicEnable[bg])
    {
        bgpos = floor(bgpos) - vec2(MosaicX, 0);
    }
    bgpos.y += s0.w;
    vec3 capcoord = vec3(bgpos / vec2(s1.xy), s0.z);
    if (s1.z != 0)
    {
        if (any(lessThan(capcoord.xy, vec2(0))) || any(greaterThanEqual(capcoord.xy, vec2(1))))
            return vec4(0);
    }
    if (s0.y == 7)
        return textureLod(Capture128Tex, capcoord, 0);
    else
        return textureLod(Capture256Tex, capcoord, 0);
}

// BGCaptureFetch() for a capture BG drawn 1:1, the line's values coming with
// the draw (FUSED_LINE3D: reference x, reference y - 256 * line, mosaic
// enable, mosaic size x; the reference point moves down 256 per line, so the
// lines share them). coord: the subpixel in the screen, its y not cut to the
// line
vec4 BGCaptureStraightFetch(vec2 coord, ivec4 s0, ivec4 s1)
{
    vec2 bgpos = vec2(FUSED_LINE3D.xy) / 256 + coord;
    if (FUSED_LINE3D.z != 0)
    {
        bgpos = floor(bgpos) - vec2(MosaicX, 0);
    }
    bgpos.y += s0.w;
    vec3 capcoord = vec3(bgpos / vec2(s1.xy), s0.z);
    if (s1.z != 0)
    {
        if (any(lessThan(capcoord.xy, vec2(0))) || any(greaterThanEqual(capcoord.xy, vec2(1))))
            return vec4(0);
    }
    if (s0.y == 7)
        return textureLod(Capture128Tex, capcoord, 0);
    else
        return textureLod(Capture256Tex, capcoord, 0);
}

ivec3 Unpack18(uint v)
{
    return ivec3(v & 0x3F, (v >> 6) & 0x3F, (v >> 12) & 0x3F);
}

// what a resolve program (2DResolveFS) makes of the source colour srccol
ivec3 RunResolved(uvec2 prog, vec4 srccol)
{
    if (!(srccol.a > 0))
        return Unpack18(prog.x);
    ivec4 s = ivec4(srccol * 255.0) >> ivec4(2,2,2,3);
    ivec3 k = ivec3(int(prog.y & 0x7FFu), int((prog.y >> 11) & 0x7FFu), int((prog.y >> 22) | ((prog.x >> 26) << 10)));
    if (((prog.x >> 18) & 0x3u) == 1u)
        return ((s.rgb * int((prog.x >> 20) & 0x1Fu)) + k) >> (4 + int((prog.x >> 25) & 0x1u));
    int eva = (s.a & 0x1F) + 1;
    return ((s.rgb * eva) + (k * (32 - eva)) + 0x10) >> 5;
}

// the apply pass result for a subpixel of DS pixel (xpos, line of scanline
// entry sl) with resolve program prog, 6 bit per channel as the final pass
// reads it back
ivec3 ApplyResolved(uvec2 prog, int sl, int xpos, vec2 bgcoord, ivec4 s0, ivec4 s1)
{
    ivec3 col = Unpack18(prog.x);

    // mode 0: the source does not matter here
    if (((prog.x >> 18) & 0x3u) != 0u)
    {
        int mossize = FUSED_SRC_IS_3D(s0.x) ? FUSED_LINE3D.w : uScanline[sl].MosaicSize.x;
        if (mossize > 0)
            MosaicX = texelFetch(MosaicTex, ivec2(xpos, mossize), 0).r;

        int src = s0.x;
        vec4 srccol;
        if (FUSED_SRC_IS_3D(src))
            srccol = BG0CalcAndFetch(bgcoord, sl, s1);
        else
            srccol = BGCaptureFetch(src, bgcoord, sl, s0, s1);

        col = RunResolved(prog, srccol);
    }

    // the apply pass stores col << 2 in an 8 bit channel and the final pass
    // reads it back >> 2: that round trip clamps to 0..63
    return clamp(col, 0, 63);
}
