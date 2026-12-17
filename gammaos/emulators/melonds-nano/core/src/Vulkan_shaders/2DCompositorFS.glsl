#version 450

// The 2D compositor, built two ways:
//
// (default)  full compositor, one invocation per output pixel. Used when an
//            engine has more than one hi-res layer at once.
// Apply      one invocation per output pixel: fetches the source subpixel
//            exactly like the full compositor and runs the program the
//            resolve pass (2DResolveFS) left for its DS pixel.
//
// The resolve pass runs one invocation per DS pixel (256x192). Every layer
// except the single hi-res source (3D on BG0 or a hi-res capture BG on
// BG2/BG3) is fixed per DS pixel, so the result only depends on whether the
// source subpixel is opaque: it writes the final colour for a transparent
// source and the blend program for an opaque one.
//
// Apply + Dual: the same for an engine with two hi-res sources at once (the
// 3D layer and a capture BG, or two capture BGs). The resolve pass leaves one
// such program per source, each worked out with the other source transparent.
// With both subpixels opaque the upper source hides the lower one from the
// top two layers, or the lower one is the second layer right under it; the
// second happens only where both lie above every fixed layer, and there the
// two subpixels are composed with the full compositor's own effect rules.
// The pass is drawn line by line (the same rectangle cut to each line's
// rows) with the line's values as push constants, and built per source pair.
//
// Only the hi-res source is sampled per subpixel; BG layers, rotscale BGs and
// sprites are sampled at DS resolution, like the hardware.

// one binding per GL texture unit: BGLayerTex[0..3] are units 0..3
layout(set = 1, binding = 0) uniform sampler2D BGLayerTex0;
layout(set = 1, binding = 1) uniform sampler2D BGLayerTex1;
layout(set = 1, binding = 2) uniform sampler2D BGLayerTex2;
layout(set = 1, binding = 3) uniform sampler2D BGLayerTex3;
layout(set = 1, binding = 4) uniform sampler2DArray OBJLayerTex;
#ifdef Dual
// the capture image each capture BG reads (the 128 or the 256 one, by its
// type), so a fetch has no choice between two samplers to make
layout(set = 1, binding = 5) uniform sampler2DArray CaptureTexBG2;
layout(set = 1, binding = 6) uniform sampler2DArray CaptureTexBG3;
#else
layout(set = 1, binding = 5) uniform sampler2DArray Capture128Tex;
layout(set = 1, binding = 6) uniform sampler2DArray Capture256Tex;
#endif
layout(set = 1, binding = 7) uniform isampler2D MosaicTex;
// the BG palettes as 18 bit colour words, for the layer textures that hold
// palette indices (2DLayerPreFS): row 0 the standard palette, 1 + 16 *
// slot + n extended palette n of slot
layout(set = 1, binding = 8) uniform usampler2D PalTex;
#ifdef Apply
layout(set = 1, binding = 9) uniform usampler2D ResolveTex;
#endif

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

layout(set = 0, binding = 1, std140) uniform ubScanlineConfig
{
    sScanline uScanline[192];
};

layout(set = 0, binding = 2, std140) uniform ubCompositorConfig
{
    ivec4 uBGPrio;
    bool uEnableOBJ;
    bool uEnable3D;
    int uBlendCnt;
    int uBlendEffect;
    ivec3 uBlendCoef;
};

// bits 0-7: scale factor, bits 8-15: hi-res source BG + 1 (Apply), bits
// 16-19: the BG's layer texture holds palette indices (full compositor)
layout(push_constant) uniform PC
{
    int uConfig;
#ifdef Dual
    // the draw covers one line: what the hi-res fetches read of its
    // ubScanlineConfig entry. Bits 0-3: BG mosaic enable, from bit 4: BG
    // mosaic size
    int uLineMisc;
    ivec2 uLineOffset[4];
    ivec4 uLineRot[2];
#endif
};

// the line's values the hi-res fetches read
#ifdef Dual
#define LINE_BGOFFSET(bg, line) uLineOffset[bg]
#define LINE_BGROTSCALE(rs, line) uLineRot[rs]
#define LINE_BGMOSAIC(bg, line) ((uLineMisc & (1 << bg)) != 0)
#define LINE_MOSAICSIZE(line) (uLineMisc >> 4)
#else
#define LINE_BGOFFSET(bg, line) uScanline[line].BGOffset[bg]
#define LINE_BGROTSCALE(rs, line) uScanline[line].BGRotscale[rs]
#define LINE_BGMOSAIC(bg, line) uScanline[line].BGMosaicEnable[bg]
#define LINE_MOSAICSIZE(line) uScanline[line].MosaicSize.x
#endif

layout(location = 0) smooth in vec4 fTexcoord;

layout(location = 0) out vec4 oColor;

int MosaicX = 0;

ivec3 ConvertColor(int col)
{
    ivec3 ret;
    ret.r = (col & 0x1F) << 1;
    ret.g = ((col & 0x3E0) >> 4) | (col >> 15);
    ret.b = (col & 0x7C00) >> 9;
    return ret;
}

// hi-res fetches: the GL compositor's code, evaluated at the subpixel
// (Dual: the textures have one level and nearest filtering, so the explicit
// level 0 is the same texel without the derivatives)
#ifdef Dual
#define HIRES_SAMPLE(tex, coord) textureLod(tex, coord, 0.0)
#define CAPTURE_SAMPLE(bg, coord) return textureLod(CaptureTexBG##bg, coord, 0.0);
#else
#define HIRES_SAMPLE(tex, coord) texture(tex, coord)
#define CAPTURE_SAMPLE(bg, coord) \
    if (uBGConfig[bg].Type == 7) \
        return texture(Capture128Tex, coord); \
    else \
        return texture(Capture256Tex, coord);
#endif

vec4 BG0CalcAndFetch(vec2 coord, int line)
{
    ivec2 bgoffset = LINE_BGOFFSET(0, line);
    vec2 bgpos = vec2(bgoffset.xy) + coord;

    if (LINE_BGMOSAIC(0, line))
    {
        bgpos = floor(bgpos) - vec2(MosaicX, 0);
    }

    return HIRES_SAMPLE(BGLayerTex0, bgpos / vec2(uBGConfig[0].Size));
}

#define CAPTURE_CALC_AND_FETCH(bg, rs) \
vec4 BG##bg##CaptureFetch(vec2 coord, int line) \
{ \
    ivec2 bgoffset = LINE_BGOFFSET(bg, line); \
    vec2 bgpos; \
    { \
        bgpos = vec2(bgoffset.xy) / 256; \
        vec4 rotscale = vec4(LINE_BGROTSCALE(rs, line)) / 256; \
        mat2 rsmatrix = mat2(rotscale.xy, rotscale.zw); \
        bgpos = bgpos + (coord * rsmatrix); \
    } \
    if (LINE_BGMOSAIC(bg, line)) \
    { \
        bgpos = floor(bgpos) - vec2(MosaicX, 0); \
    } \
    bgpos.y += uBGConfig[bg].MapOffset; \
    vec3 capcoord = vec3(bgpos / vec2(uBGConfig[bg].Size), uBGConfig[bg].TileOffset); \
    if (uBGConfig[bg].Clamp) \
    { \
        if (any(lessThan(capcoord.xy, vec2(0))) || any(greaterThanEqual(capcoord.xy, vec2(1)))) \
            return vec4(0); \
    } \
    CAPTURE_SAMPLE(bg, capcoord) \
}

CAPTURE_CALC_AND_FETCH(2, 0)
CAPTURE_CALC_AND_FETCH(3, 1)

#ifndef Apply

// DS resolution fetches. Text BGs: the GL fetch is floor(offset + coord),
// constant over the DS pixel. Rotscale BGs: the reference point plus x times
// (PA, PC), like the hardware and the software renderer. Wrapping follows
// the GL samplers: REPEAT, or CLAMP_TO_BORDER with a transparent border.

// an index texel (2DLayerPreFS) as the colour texel the layer stacking
// converts with ivec4(col * 255.0) >> 2: 8 bit values 4 * c6 + 1, so the
// round trip through the float is safe on either side (the palette word
// holds the 6 bit channels)
vec4 IndexColor(int bg, vec4 t)
{
    uint idx = uint(t.r * 255.0 + 0.5);
    uint pal = uint(t.g * 255.0 + 0.5);
    uint row = uint(uBGConfig[bg].PalOffset);
    row += (row != 0u) ? pal : 0u;
    uint w = texelFetch(PalTex, ivec2(int(idx), int(row)), 0).r;
    uvec3 c6 = uvec3(w, w >> 6, w >> 12) & 0x3Fu;
    return vec4(vec3((c6 << 2) | 1u) / 255.0, t.a);
}

#define NATIVE_FETCH(bg) \
vec4 BG##bg##NativeFetch(int xpos, int line) \
{ \
    ivec2 bgoffset = uScanline[line].BGOffset[bg]; \
    ivec2 bgpos; \
    if ((bg >= 2) && (uBGConfig[bg].Type >= 2)) \
    { \
        ivec4 rotscale = uScanline[line].BGRotscale[(bg >= 2) ? (bg - 2) : 0]; \
        bgpos = (bgoffset + (xpos * rotscale.xz)) >> 8; \
    } \
    else \
        bgpos = bgoffset + ivec2(xpos, 0); \
    if (uScanline[line].BGMosaicEnable[bg]) \
        bgpos.x -= MosaicX; \
    if (uBGConfig[bg].Clamp) \
    { \
        if (any(lessThan(bgpos, ivec2(0))) || any(greaterThanEqual(bgpos, uBGConfig[bg].Size))) \
            return vec4(0); \
    } \
    vec4 t = texelFetch(BGLayerTex##bg, bgpos & (textureSize(BGLayerTex##bg, 0) - 1), 0); \
    if ((uConfig & (0x10000 << bg)) != 0) \
        t = IndexColor(bg, t); \
    return t; \
}

NATIVE_FETCH(0)
NATIVE_FETCH(1)
NATIVE_FETCH(2)
NATIVE_FETCH(3)

// the OBJ layer is rendered at DS resolution
void CalcSpriteMosaic(in ivec2 coord, out ivec4 objflags, out vec4 objcolor)
{
    for (int i = 0; i < 16; i++)
    {
        ivec2 curpos = ivec2(coord.x - 15 + i, coord.y);

        if (curpos.x < 0)
        {
            objflags = ivec4(0);
            objcolor = vec4(0);
        }
        else
        {
            int mosx = texelFetch(MosaicTex, ivec2(curpos.x, uScanline[curpos.y].MosaicSize.z), 0).r;
            vec4 color = texelFetch(OBJLayerTex, ivec3(curpos, 0), 0);
            ivec4 flags = ivec4(texelFetch(OBJLayerTex, ivec3(curpos, 1), 0) * 255.0);

            bool latch = false;
            if (mosx == 0)
                latch = true;
            else if (flags.g == 0)
                latch = true;
            else if (objflags.g == 0)
                latch = true;
            else if (flags.a < objflags.a)
                latch = true;

            if (latch)
            {
                objflags = flags;
                objcolor = color;
            }
        }
    }
}

// layer stacking, as the GL compositor
void StackLayers(vec4 layercol0, vec4 layercol1, vec4 layercol2, vec4 layercol3, vec4 layercol4,
                 ivec4 objflags, uint winsel, int line,
                 out ivec4 col1, out int mask1, out ivec4 col2, out int mask2, out bool specialcase)
{
    col1 = ivec4(ConvertColor(uScanline[line].BackColor), 0x20);
    mask1 = 0x20;
    col2 = ivec4(0);
    mask2 = 0;
    specialcase = false;

    ivec4 bgprio = uBGPrio;
    bool enable3d = uEnable3D;
    bool enableobj = uEnableOBJ;

#define BG_STEP(bg, col) \
    if ((bgprio[bg] == prio) && (col.a > 0) && ((winsel & (1u << bg)) != 0u)) \
    { \
        col2 = col1; \
        mask2 = mask1 << 8; \
        col1 = ivec4(col * 255.0) >> ivec4(2,2,2,3); \
        mask1 = (1 << bg); \
        specialcase = (bg == 0) && enable3d; \
    }

    for (int prio = 3; prio >= 0; prio--)
    {
        BG_STEP(3, layercol3)
        BG_STEP(2, layercol2)
        BG_STEP(1, layercol1)
        BG_STEP(0, layercol0)

        if (enableobj && (objflags.a == prio) && (layercol4.a > 0) && ((winsel & (1u << 4)) != 0u))
        {
            col2 = col1;
            mask2 = mask1 << 8;
            col1 = ivec4(layercol4 * 255.0) >> ivec4(2,2,2,3);
            mask1 = (1 << 4);
            specialcase = (objflags.r != 0);
        }
    }
#undef BG_STEP
}

// effect selection, as the GL compositor; evy is returned in eva for
// effects 2 and 3
void SelectEffect(ivec4 col1, int mask1, int mask2, bool specialcase, ivec4 objflags, uint winsel,
                  out int effect, out int eva, out int evb)
{
    effect = 0;
    eva = 0;
    evb = 0;

    if (specialcase && (uBlendCnt & mask2) != 0)
    {
        if (mask1 == (1<<0))
        {
            // 3D layer blending
            effect = 4;
            eva = (col1.a & 0x1F) + 1;
            evb = 32 - eva;
        }
        else if (objflags.r == 1)
        {
            // semi-transparent sprite
            effect = 1;
            eva = uBlendCoef[0];
            evb = uBlendCoef[1];
        }
        else //if (objflags.r == 2)
        {
            // bitmap sprite
            effect = 1;
            eva = col1.a;
            evb = 16 - eva;
        }
    }
    else if (((uBlendCnt & mask1) != 0) && ((winsel & (1u << 5)) != 0u))
    {
        effect = uBlendEffect;
        if (effect == 1)
        {
            if ((uBlendCnt & mask2) != 0)
            {
                eva = uBlendCoef[0];
                evb = uBlendCoef[1];
            }
            else
                effect = 0;
        }
        else if (effect >= 2)
            eva = uBlendCoef[2];
    }
}

#endif

ivec3 ApplyEffect(ivec4 col1, ivec4 col2, int effect, int eva, int evb)
{
    if (effect == 1)
    {
        // blending
        col1 = ((col1 * eva) + (col2 * evb) + 0x8) >> 4;
        col1 = min(col1, 0x3F);
    }
    else if (effect == 2)
    {
        // brightness up
        col1 = col1 + ((((0x3F - col1) * eva) + 0x8) >> 4);
    }
    else if (effect == 3)
    {
        // brightness down
        col1 = col1 - (((col1 * eva) + 0x7) >> 4);
    }
    else if (effect == 4)
    {
        // 3D layer blending
        col1 = ((col1 * eva) + (col2 * evb) + 0x10) >> 5;
    }

    return col1.rgb;
}

void CalcMosaicX(int xpos, int line)
{
    if (LINE_MOSAICSIZE(line) > 0)
        MosaicX = texelFetch(MosaicTex, ivec2(xpos, LINE_MOSAICSIZE(line)), 0).r;
}

#ifdef Apply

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

#ifdef Dual

// the pipeline variant (VKRenderer2D::RenderDual()): bit 0 the first source
// is stacked above the second, bits 1-2 the pair: 0 the 3D layer and BG2,
// 1 the 3D layer and BG3, 2 BG2 and BG3
layout(constant_id = 0) const int kDualPair = 3;
const bool kFirstAbove = (kDualPair & 1) != 0;
const int kSourceA = ((kDualPair >> 1) == 2) ? 2 : 0;
const int kSourceB = ((kDualPair >> 1) == 0) ? 2 : 3;
// the upper source and the lower one
const int kUpper = kFirstAbove ? kSourceA : kSourceB;
const int kLower = kFirstAbove ? kSourceB : kSourceA;

vec4 SourceFetch(int bg, vec2 coord, int line)
{
    if (bg == 0)
        return BG0CalcAndFetch(coord, line);
    if (bg == 2)
        return BG2CaptureFetch(coord, line);
    return BG3CaptureFetch(coord, line);
}

// both sources opaque and above every fixed layer: source bg1 is the top
// layer and bg2 the second. The full compositor's StackLayers, SelectEffect
// and ApplyEffect for that pair (no sprite on top, so only the 3D layer is
// a special case); win5: the window enables colour effects
ivec3 DualTop(vec4 srccol1, vec4 srccol2, int bg1, int bg2, bool win5)
{
    ivec4 col1 = ivec4(srccol1 * 255.0) >> ivec4(2,2,2,3);
    ivec4 col2 = ivec4(srccol2 * 255.0) >> ivec4(2,2,2,3);
    int mask1 = 1 << bg1;
    int mask2 = (1 << bg2) << 8;

    int effect = 0, eva = 0, evb = 0;
    if ((bg1 == 0) && uEnable3D && ((uBlendCnt & mask2) != 0))
    {
        // 3D layer blending
        effect = 4;
        eva = (col1.a & 0x1F) + 1;
        evb = 32 - eva;
    }
    else if (((uBlendCnt & mask1) != 0) && win5)
    {
        effect = uBlendEffect;
        if (effect == 1)
        {
            if ((uBlendCnt & mask2) != 0)
            {
                eva = uBlendCoef[0];
                evb = uBlendCoef[1];
            }
            else
                effect = 0;
        }
        else if (effect >= 2)
            eva = uBlendCoef[2];
    }
    return ApplyEffect(col1, col2, effect, eva, evb);
}

void main()
{
    vec2 bgcoord = vec2(fTexcoord.x, fract(fTexcoord.y));
    int xpos = int(fTexcoord.x);
    int line = int(fTexcoord.y);

    uvec4 prog = texelFetch(ResolveTex, ivec2(xpos, line), 0);
    // the two flags of the pair sit above the first program's bits
    bool toptwo = (prog.x & (1u << 27)) != 0u;
    bool win5 = (prog.x & (1u << 28)) != 0u;
    prog.x &= 0x07FFFFFFu;
    ivec3 col = Unpack18(prog.x);

    // the upper source first
    uvec2 prog1 = kFirstAbove ? prog.xy : prog.zw;
    uvec2 prog2 = kFirstAbove ? prog.zw : prog.xy;
    bool use1 = ((prog1.x >> 18) & 0x3u) != 0u;
    bool use2 = ((prog2.x >> 18) & 0x3u) != 0u;

    if (use1 || use2)
    {
        CalcMosaicX(xpos, line);

        const int bg1 = kUpper;
        const int bg2 = kLower;

        // a source that cannot show here is not fetched: as a transparent one
        vec4 srccol1 = vec4(0);
        vec4 srccol2 = vec4(0);
        if (use1)
            srccol1 = SourceFetch(bg1, bgcoord, line);
        if (use2)
            srccol2 = SourceFetch(bg2, bgcoord, line);

        if (srccol1.a > 0)
        {
            if ((srccol2.a > 0) && toptwo)
                col = DualTop(srccol1, srccol2, bg1, bg2, win5);
            else
                col = clamp(RunResolved(prog1, srccol1), 0, 63);
        }
        else if (srccol2.a > 0)
            col = clamp(RunResolved(prog2, srccol2), 0, 63);
    }

    oColor = vec4(vec3(col << 2) / 255.0, 1);
}

#else

void main()
{
    vec2 bgcoord = vec2(fTexcoord.x, fract(fTexcoord.y));
    int xpos = int(fTexcoord.x);
    int line = int(fTexcoord.y);

    uvec2 prog = texelFetch(ResolveTex, ivec2(xpos, line), 0).rg;
    ivec3 col = Unpack18(prog.x);

    // mode 0: the source does not matter here
    if (((prog.x >> 18) & 0x3u) != 0u)
    {
        CalcMosaicX(xpos, line);

        int src = ((uConfig >> 8) & 0xFF) - 1;
        vec4 srccol;
        if (src == 0)
            srccol = BG0CalcAndFetch(bgcoord, line);
        else if (src == 2)
            srccol = BG2CaptureFetch(bgcoord, line);
        else
            srccol = BG3CaptureFetch(bgcoord, line);

        // 0..63 like the program it replaces (blending capped at 63)
        col = clamp(RunResolved(prog, srccol), 0, 63);
    }

    oColor = vec4(vec3(col << 2) / 255.0, 1);
}

#endif

#else

void main()
{
    vec2 bgcoord = vec2(fTexcoord.x, fract(fTexcoord.y));
    int xpos = int(fTexcoord.x);
    int line = int(fTexcoord.y);

    CalcMosaicX(xpos, line);

    vec4 layercol4;
    ivec4 objflags;
    if (uScanline[line].MosaicSize.z > 0)
    {
        CalcSpriteMosaic(ivec2(xpos, line), objflags, layercol4);
    }
    else
    {
        layercol4 = texelFetch(OBJLayerTex, ivec3(xpos, line, 0), 0);
        objflags = ivec4(texelFetch(OBJLayerTex, ivec3(xpos, line, 1), 0) * 255.0);
    }

    int winmask = uScanline[line].WinMask;
    ivec4 winpos = uScanline[line].WinPos;
    bool inside_win0, inside_win1;

    if (xpos < winpos[0])
        inside_win0 = ((winmask & (1<<0)) != 0);
    else if (xpos < winpos[1])
        inside_win0 = ((winmask & (1<<1)) != 0);
    else
        inside_win0 = ((winmask & (1<<2)) != 0);

    if (xpos < winpos[2])
        inside_win1 = ((winmask & (1<<3)) != 0);
    else if (xpos < winpos[3])
        inside_win1 = ((winmask & (1<<4)) != 0);
    else
        inside_win1 = ((winmask & (1<<5)) != 0);

    uint winregs = uScanline[line].WinRegs;
    uint winsel = winregs;
    if (objflags.b > 0)
        winsel = winregs >> 8;
    if (inside_win1)
        winsel = winregs >> 16;
    if (inside_win0)
        winsel = winregs >> 24;

    ivec4 col1, col2;
    int mask1, mask2;
    bool specialcase;
    int effect, eva, evb;

    vec4 layercol0 = uEnable3D ? BG0CalcAndFetch(bgcoord, line) : BG0NativeFetch(xpos, line);
    vec4 layercol1 = BG1NativeFetch(xpos, line);
    vec4 layercol2 = (uBGConfig[2].Type >= 7) ? BG2CaptureFetch(bgcoord, line) : BG2NativeFetch(xpos, line);
    vec4 layercol3 = (uBGConfig[3].Type >= 7) ? BG3CaptureFetch(bgcoord, line) : BG3NativeFetch(xpos, line);

    StackLayers(layercol0, layercol1, layercol2, layercol3, layercol4, objflags, winsel, line,
                col1, mask1, col2, mask2, specialcase);
    SelectEffect(col1, mask1, mask2, specialcase, objflags, winsel, effect, eva, evb);
    ivec3 col = ApplyEffect(col1, col2, effect, eva, evb);

    oColor = vec4(vec3(col << 2) / 255.0, 1);
}

#endif
