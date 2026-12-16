#version 450

// Resolve pass of the hybrid 2D compositor, one invocation per DS pixel.
// It computes what 2DCompositorFS computes (see the Resolve notes there):
// the final colour for a transparent hi-res source and the blend program for
// an opaque one.
//
// Everything that is the same for the whole draw or a whole line is worked
// out on the CPU (VKRenderer2D::BuildResolveTable): the shader reads one
// table, a header the driver keeps in uniform registers and a few rows per
// line, and does only the per pixel part:
// - window region, from the line's window positions;
// - a layer candidate per layer, one word each: bits 0-17 the colour (6 bits
//   per channel, as the program words store it), bits 18-22 the stack
//   position + 2 (1 the backdrop, 0 nothing). Stack positions are distinct,
//   so the two topmost layers are the largest and second largest word, kept
//   with min/max and no branches, the colour riding along;
// - the colour effect and the program for the hi-res source.

// Built twice: as the fragment shader of a pass over the lines, and with
// Compute as a compute shader, one invocation per DS pixel of the lines
// ystart.. (push constant), 64 pixels of a line per workgroup, writing the
// two results as storage images.
//
// Built a third time with Dual, for an engine that shows two hi-res sources
// at once (2DCompositorFS, Dual): one result of four words per DS pixel,
// the program of each source over the layers that are fixed here.
#ifdef Compute
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
#define TEX_BINDING(n, c) binding = c
#define TABLE_BINDING 0
#else
#define TEX_BINDING(n, c) binding = n
#define TABLE_BINDING 1
#endif

layout(set = 1, TEX_BINDING(0, 0)) uniform sampler2D BGLayerTex0;
layout(set = 1, TEX_BINDING(1, 1)) uniform sampler2D BGLayerTex1;
layout(set = 1, TEX_BINDING(2, 2)) uniform sampler2D BGLayerTex2;
layout(set = 1, TEX_BINDING(3, 3)) uniform sampler2D BGLayerTex3;
layout(set = 1, TEX_BINDING(4, 4)) uniform sampler2DArray OBJLayerTex;
layout(set = 1, TEX_BINDING(7, 5)) uniform isampler2D MosaicTex;
// the BG palettes as 18 bit colour words (row 0 the standard one, 1 + 16 *
// slot + n extended palette n of slot), for the layers stored as indices
// (2DLayerPreFS)
layout(set = 1, TEX_BINDING(8, 8)) uniform usampler2D PalTex;

// VKRenderer2D::sResolveTable
layout(set = 0, binding = TABLE_BINDING, std140) uniform ubResolveTable
{
    // bits 0-3: BG fetched (enabled, valid priority, not the hi-res
    // source), bit 4: OBJ enabled, bit 5: the hi-res source is the display
    // capture shown by sprites (kSprite), bits 8-11: BG is rotscale/bitmap,
    // bits 12-15: BG clamps, bits 16-19: BG texture holds palette
    // indices; y: blend control, z: blend effect, w: unused
    uvec4 uFlags;
    // per BG: stack position + 2, << 18
    uvec4 uBGKey;
    // per BG: texture width - 1 | (height - 1) << 16
    uvec4 uBGWrap;
    // per BG: clamp size, width | height << 16
    uvec4 uBGSize;
    // per BG: the PalTex row of its palettes (0: the standard palette;
    // else the first extended palette of its slot, the texel's palette
    // number picks one of the 16)
    uvec4 uBGPal;
    // EVA, EVB, EVY, unused
    ivec4 uCoef;
    // the hi-res source: x stack position (or -100: never lands), y its
    // layer mask, z 1 when it is the 3D layer, w unused
    ivec4 uSrc;
    // the program of an opaque source on top, by (old top is a second
    // target) | (window enables effects) << 1: x the prog0 bits of mode, a
    // and shift, y/z k = old top colour * y + z
    uvec4 uSrcTop[4];
    // per line, 6 rows:
    //   0: x backdrop candidate, y window control, z window 0 positions
    //      (9 bits each) | window mask << 18 | BG mosaic enable << 24,
    //      w window 1 positions | BG mosaic size << 18 | OBJ mosaic size << 22
    //   1: text BG offsets, x & 0xFFFF | y << 16 (only the wrapped bits
    //      matter)
    //   2-5: BG0-3 on the exact path (rotscale/bitmap, or clamping): x/y
    //      reference, A, C (a text BG as reference * 256, A = 256, C = 0)
    ivec4 uLine[192 * 6];
#ifdef Dual
    // the second hi-res source, as uSrc and uSrcTop
    ivec4 uSrc2;
    uvec4 uSrcTop2[4];
#endif
};

// the pipeline variant (VKRenderer2D::BuildResolveTable): bit 0 mosaic on
// some line, bit 1 a hi-res source, bit 2 a rotscale/bitmap/clamping BG,
// bit 3 (with bit 1) the source is a display capture shown by sprites: the
// sprite pixels flagged for it (2DSpriteFS, blending flag 3) are not a
// fixed layer but the source, stacked where the sprite is
layout(constant_id = 0) const uint kVariant = 7u;
const bool kMosaic = (kVariant & 1u) != 0u;
const bool kSource = (kVariant & 2u) != 0u;
const bool kRot = (kVariant & 4u) != 0u;
#if defined(Dual)
const bool kSprite = false;
#else
const bool kSprite = (kVariant & 8u) != 0u;
#endif

// the program words, and the colour for a transparent source << 2 (alpha:
// the source matters)
#ifdef Compute
layout(set = 1, binding = 6, rg32ui) uniform writeonly uimage2D ResolveImg;
layout(set = 1, binding = 7, rgba8) uniform writeonly image2D ResolveColorImg;

layout(push_constant) uniform PC
{
    int uYStart;
};
#elif defined(Dual)
// x, y: the program words of the first source, z, w: of the second, each as
// the single source form; x bit 27: both sources lie above every fixed
// layer here, bit 28: the window enables colour effects here
layout(location = 0) out uvec4 oDual;
#else
layout(location = 0) out uvec2 oResolve;
layout(location = 1) out vec4 oResolveColor;
#endif

uint Pack18(vec4 col)
{
    uvec3 c = uvec3(col.rgb * 255.0) >> 2u;
    return c.r | (c.g << 6) | (c.b << 12);
}

ivec3 Unpack18(uint v)
{
    return ivec3(uvec3(v, v >> 6, v >> 12) & 0x3Fu);
}

// a layer texel as a candidate word: bits 0-17 the colour, bit 24 opaque.
// An index texel reads its palette entry, already the colour word
#define BG_OPAQUE (1u << 24)
uint BGTexel(int bg, vec4 t)
{
    uint opaque = (t.a > 0.0) ? BG_OPAQUE : 0u;
    if ((uFlags.x & (0x10000u << bg)) == 0u)
        return Pack18(t) | opaque;
    uint idx = uint(t.r * 255.0 + 0.5);
    uint pal = uint(t.g * 255.0 + 0.5);
    uint row = uBGPal[bg];
    row += (row != 0u) ? pal : 0u;
    return texelFetch(PalTex, ivec2(int(idx), int(row)), 0).r | opaque;
}

// a text BG: offset + (x, 0), wrapped
#define TEXT_FETCH(bg) \
uint BG##bg##Text(int xpos, int line, int mosx, uint off) \
{ \
    uvec2 pos = uvec2((off + uint(xpos - mosx)), off >> 16); \
    uint wrap = uBGWrap[bg]; \
    return BGTexel(bg, texelFetch(BGLayerTex##bg, ivec2(pos & uvec2(wrap & 0xFFFFu, wrap >> 16)), 0)); \
}

// a rotscale/bitmap BG, as 2DCompositorFS's NATIVE_FETCH
#define ROT_FETCH(bg) \
uint BG##bg##Rot(int xpos, int line, int mosx, uint off) \
{ \
    ivec4 r = uLine[line * 6 + 2 + bg]; \
    ivec2 bgpos = (r.xy + (xpos * r.zw)) >> 8; \
    bgpos.x -= mosx; \
    if ((uFlags.x & (1u << (12 + bg))) != 0u) \
    { \
        ivec2 size = ivec2(uBGSize[bg] & 0xFFFFu, uBGSize[bg] >> 16); \
        if (any(lessThan(bgpos, ivec2(0))) || any(greaterThanEqual(bgpos, size))) \
            return 0u; \
    } \
    uint wrap = uBGWrap[bg]; \
    return BGTexel(bg, texelFetch(BGLayerTex##bg, ivec2(uvec2(bgpos) & uvec2(wrap & 0xFFFFu, wrap >> 16)), 0)); \
}

TEXT_FETCH(0)
TEXT_FETCH(1)
TEXT_FETCH(2)
TEXT_FETCH(3)
ROT_FETCH(0)
ROT_FETCH(1)
ROT_FETCH(2)
ROT_FETCH(3)

// the OBJ layer with sprite mosaic, as 2DCompositorFS's CalcSpriteMosaic
void SpriteMosaic(ivec2 coord, int mossize, out ivec4 objflags, out vec4 objcolor)
{
    objflags = ivec4(0);
    objcolor = vec4(0);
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
            int mosx = texelFetch(MosaicTex, ivec2(curpos.x, mossize), 0).r;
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

void SelectEffect(int alpha1, int mask1, int mask2, bool specialcase, int objsemi, uint winsel,
                  out int effect, out int eva, out int evb)
{
    effect = 0;
    eva = 0;
    evb = 0;

    int blendcnt = int(uFlags.y);
    if (specialcase && (blendcnt & mask2) != 0)
    {
        if (mask1 == (1<<0))
        {
            // 3D layer blending
            effect = 4;
            eva = (alpha1 & 0x1F) + 1;
            evb = 32 - eva;
        }
        else if (objsemi == 1)
        {
            // semi-transparent sprite
            effect = 1;
            eva = uCoef.x;
            evb = uCoef.y;
        }
        else
        {
            // bitmap sprite
            effect = 1;
            eva = alpha1;
            evb = 16 - eva;
        }
    }
    else if (((blendcnt & mask1) != 0) && ((winsel & (1u << 5)) != 0u))
    {
        effect = int(uFlags.z);
        if (effect == 1)
        {
            if ((blendcnt & mask2) != 0)
            {
                eva = uCoef.x;
                evb = uCoef.y;
            }
            else
                effect = 0;
        }
        else if (effect >= 2)
            eva = uCoef.z;
    }
}

ivec3 ApplyEffect(ivec3 col1, ivec3 col2, int effect, int eva, int evb)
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

    return col1;
}

// the layer mask bit of a stack position (-1 the backdrop, below: none)
int LayerMask(int pos)
{
    if (pos < -1)
        return 0;
    if (pos < 0)
        return 0x20;
    int order = pos & 7;
    return 1 << ((order == 4) ? 4 : (3 - order));
}

#ifdef Dual
// The program of one hi-res source over the fixed layers, the other source
// taken as transparent: what main() works out for its single source (the
// notes on the program's form are there). Returns where an opaque source
// lands: 1 on top, 2 second, 0 out of sight.
int SourceProgram(ivec4 src, uvec4 ontop, int ptop, int psec, ivec3 col1, int alpha1, int mask1,
                  bool specialcase, int objsemi, uint winsel, uint transcol, out uvec2 prog)
{
    prog = uvec2(transcol, 0u);
    if ((winsel & uint(src.y)) == 0u)
        return 0;

    if (src.x > ptop)
    {
        uvec3 uk = uvec3(col1 * int(ontop.y) + int(ontop.z));
        prog.x |= ontop.x | ((uk.b >> 10) << 26);
        prog.y = uk.r | (uk.g << 11) | ((uk.b & 0x3FFu) << 22);
        return 1;
    }
    if (src.x > psec)
    {
        int effect, eva, evb;
        SelectEffect(alpha1, mask1, src.y << 8, specialcase, objsemi, winsel, effect, eva, evb);

        int a = 0, shift = 4;
        ivec3 k;
        if (effect == 1)
        {
            a = evb;
            k = (col1 * eva) + 0x8;
        }
        else if (effect == 4)
        {
            a = evb;
            k = (col1 * eva) + 0x10;
            shift = 5;
        }
        else
            k = ApplyEffect(col1, ivec3(0), effect, eva, evb) << 4;

        uvec3 uk = uvec3(k);
        prog.x |= (1u << 18) | (uint(a) << 20) | (uint(shift - 4) << 25) | ((uk.b >> 10) << 26);
        prog.y = uk.r | (uk.g << 11) | ((uk.b & 0x3FFu) << 22);
        return 2;
    }
    return 0;
}
#endif

void main()
{
#ifdef Compute
    ivec2 pixel = ivec2(gl_GlobalInvocationID.x, int(gl_GlobalInvocationID.y) + uYStart);
#else
    ivec2 pixel = ivec2(gl_FragCoord.xy);
#endif
    int xpos = pixel.x;
    int line = pixel.y;

    ivec4 misc = uLine[line * 6];
    uint flags = uFlags.x;

    int bgmosx = 0;
    int bgmossize = (misc.w >> 18) & 0xF;
    if (kMosaic && (bgmossize > 0))
        bgmosx = texelFetch(MosaicTex, ivec2(xpos, bgmossize), 0).r;

    vec4 objcol;
    ivec4 objflags;
    int objmossize = (misc.w >> 22) & 0xF;
    if (kMosaic && (objmossize > 0))
        SpriteMosaic(pixel, objmossize, objflags, objcol);
    else
    {
        objcol = texelFetch(OBJLayerTex, ivec3(xpos, line, 0), 0);
        objflags = ivec4(texelFetch(OBJLayerTex, ivec3(xpos, line, 1), 0) * 255.0);
    }

    // window: the region of each window decides through its window mask bit
    int r0 = int(xpos >= (misc.z & 0x1FF)) + int(xpos >= ((misc.z >> 9) & 0x1FF)) + 18;
    int r1 = int(xpos >= (misc.w & 0x1FF)) + int(xpos >= ((misc.w >> 9) & 0x1FF)) + 21;
    uint winregs = uint(misc.y);
    uint winsel = winregs;
    if (objflags.b > 0)
        winsel = winregs >> 8;
    if (((misc.z >> r1) & 1) != 0)
        winsel = winregs >> 16;
    if (((misc.z >> r0) & 1) != 0)
        winsel = winregs >> 24;

    // the two topmost layers: the backdrop and nothing to start with
    uint top = uint(misc.x);
    uint second = 0u;

#define PUSH(cand) \
    { \
        uint c_ = cand; \
        second = max(second, min(top, c_)); \
        top = max(top, c_); \
    }

    int objprio = objflags.a;
    bool objshown = ((flags & 0x10u) != 0u) && (uint(objprio) <= 3u) && (objcol.a > 0) && ((winsel & (1u << 4)) != 0u);
    // a capture sprite pixel is the source here, not a layer of its own
    bool sprsrc = kSprite && objshown && (objflags.r == 3);
    if (objshown && !sprsrc)
        PUSH((uint(30 - (objprio * 8)) << 18) | Pack18(objcol))

#define BG_LAYER(bg, fetch) \
    { \
        int mosx = (kMosaic && ((misc.z & (1 << (24 + bg))) != 0)) ? bgmosx : 0; \
        uint lc = fetch(xpos, line, mosx, TEXT_OFFSET(bg)); \
        PUSH((((winsel & (1u << bg)) != 0u) && ((lc & BG_OPAQUE) != 0u)) ? (uBGKey[bg] | (lc & 0x3FFFFu)) : 0u) \
    }

#define BG(bg) \
    if ((flags & (1u << bg)) != 0u) \
    { \
        if (kRot && ((flags & (0x100u << bg)) != 0u)) \
            BG_LAYER(bg, BG##bg##Rot) \
        else \
            BG_LAYER(bg, BG##bg##Text) \
    }

#ifdef Compute
    // with the result stores the compute shader is load/store bound: one
    // load for the four offsets
    uvec4 textoff = uvec4(uLine[line * 6 + 1]);
#define TEXT_OFFSET(bg) textoff[bg]
#else
    // a load per BG keeps fewer registers live (twice the threads in flight)
#define TEXT_OFFSET(bg) uint(uLine[line * 6 + 1][bg])
#endif
    BG(0)
    BG(1)
    BG(2)
    BG(3)
#undef BG
#undef TEXT_OFFSET
#undef BG_LAYER
#undef PUSH

    int ptop = int(top >> 18) - 2;
    int psec = int(second >> 18) - 2;
    ivec3 col1 = Unpack18(top);
    ivec3 col2 = Unpack18(second);
    int mask1 = LayerMask(ptop);
    int mask2 = LayerMask(psec) << 8;
    // only a sprite on top is special: BG0 is the 3D layer only as the
    // hi-res source, which is never stacked here
    bool specialcase = (mask1 == 0x10) && (objflags.r != 0);
    int alpha1 = int(objcol.a * 255.0) >> 3;

    int effect, eva, evb;
    SelectEffect(alpha1, mask1, mask2, specialcase, objflags.r, winsel, effect, eva, evb);
    ivec3 transcol = ApplyEffect(col1, col2, effect, eva, evb);

    uint prog0 = uint(transcol.r) | (uint(transcol.g) << 6) | (uint(transcol.b) << 12);
#ifdef Dual
    // Each source against the fixed layers. With both opaque the upper one
    // decides wherever it shows at all (the lower one is then neither of the
    // top two layers, or the upper one's program is that of a lone source);
    // only where both lie above every fixed layer they are the top two
    // layers themselves, which the reader blends from the two subpixels.
    uint topidx = uint((int(uFlags.y) & (mask1 << 8)) != 0) | (((winsel >> 4) & 2u));
    uvec2 proga, progb;
    int rolea = SourceProgram(uSrc, uSrcTop[topidx], ptop, psec, col1, alpha1, mask1, specialcase,
                              objflags.r, winsel, prog0, proga);
    int roleb = SourceProgram(uSrc2, uSrcTop2[topidx], ptop, psec, col1, alpha1, mask1, specialcase,
                              objflags.r, winsel, prog0, progb);
    if ((rolea == 1) && (roleb == 1))
        proga.x |= (1u << 27) | (((winsel >> 5) & 1u) << 28);
    oDual = uvec4(proga, progb);
#else
    uint prog1 = 0u;
    // k as prog1 packs it (nothing: the source does not matter)
    uvec3 uk = uvec3(0u);

    // where an opaque source lands; below the second layer it leaves the
    // same top two layers, masks and flags as a transparent one
    int role = 0;
    if (kSprite)
    {
        // the sprite's stack position (its window bit is in objshown)
        int sprpos = 28 - (objprio * 8);
        if (sprsrc)
            role = (sprpos > ptop) ? 1 : ((sprpos > psec) ? 2 : 0);
    }
    else if (kSource && ((winsel & uint(uSrc.y)) != 0u))
    {
        if (uSrc.x > ptop)
            role = 1;
        else if (uSrc.x > psec)
            role = 2;
    }

    if (role == 1)
    {
        // the source on top: the old top becomes the second layer, the
        // rest is the same for the whole draw (VKRenderer2D::BuildResolveTable)
        uint idx = uint((int(uFlags.y) & (mask1 << 8)) != 0) | (((winsel >> 4) & 2u));
        uvec4 e = uSrcTop[idx];
        if (kSprite && ((idx & 1u) != 0u))
        {
            // a bitmap sprite over a second target blends with its own
            // alpha (SelectEffect()): (s * eva + old top * (16 - eva) + 8) >> 4
            e = uvec4((1u << 18) | (uint(alpha1) << 20), uint(16 - alpha1), 0x8u, 0u);
        }
        uk = uvec3(col1 * int(e.y) + int(e.z));
        prog0 |= e.x | ((uk.b >> 10) << 26);
        prog1 = uk.r | (uk.g << 11) | ((uk.b & 0x3FFu) << 22);
    }
    else if (role == 2)
    {
        // the source as the second layer
        SelectEffect(alpha1, mask1, uSrc.y << 8, specialcase && !sprsrc, objflags.r, winsel, effect, eva, evb);

        // the program in the form the readers run per subpixel on the
        // source colour s (6 bits per channel, alpha 5 bits):
        //   mode 1: (s * a + k) >> shift, a and k fixed per DS pixel
        //   mode 2: 3D layer blending with the old top colour o = k,
        //           eva = s.alpha + 1: (s * eva + o * (32 - eva) + 16) >> 5
        // Each is the compositor's effect rewritten exactly (eva, evb and
        // EVY are 0..16): brightness up s + (((63 - s) * y + 8) >> 4) is
        // (s * (16 - y) + 63 * y + 8) >> 4, down s - ((s * y + 7) >> 4)
        // is (s * (16 - y) + 8) >> 4; with the source below another
        // layer, brightness and no effect do not depend on s (a = 0).
        // (The source on top is done the same way on the CPU.)
        int a = 0, shift = 4;
        ivec3 k;
        if (effect == 1)
        {
            a = evb;
            k = (col1 * eva) + 0x8;
        }
        else if (effect == 4)
        {
            a = evb;
            k = (col1 * eva) + 0x10;
            shift = 5;
        }
        else
            k = ApplyEffect(col1, ivec3(0), effect, eva, evb) << 4;

        // prog0: bits 0-17 transparent source colour, 18-19 mode,
        // 20-24 a, 25 shift 5, 26 k.b bit 10; prog1: k.r, k.g (11 bits
        // each), k.b bits 0-9
        uk = uvec3(k);
        prog0 |= (1u << 18) | (uint(a) << 20) | (uint(shift - 4) << 25) | ((uk.b >> 10) << 26);
        prog1 = uk.r | (uk.g << 11) | ((uk.b & 0x3FFu) << 22);
    }

    // exactly what the readers unpack from prog0 (6 bits per channel), the
    // colour << 2 per channel; the bits below the colour and the alpha hold
    // the head of the program, so the fused output pass can run most
    // programs from this texel and the source alone (FusedOutputFS):
    //   r bit 0: k is the transparent colour, bit 1: k is 0
    //   g bit 0: shift 5
    //   a bits 0-4: a, bits 5-6: mode (nonzero: the source matters)
    uvec3 c6 = uvec3(prog0, prog0 >> 6, prog0 >> 12) & 0x3Fu;
    uint mode = (prog0 >> 18) & 0x3u;
    uvec3 low = uvec3(uint(all(equal(uk, c6))) | (uint(all(equal(uk, uvec3(0u)))) << 1), (prog0 >> 25) & 1u, 0u);
    uint head = ((prog0 >> 20) & 0x1Fu) | (mode << 5);
    vec4 rescol = vec4(vec3((c6 << 2) | low) / 255.0, float(head) / 255.0);
#ifdef Compute
    imageStore(ResolveImg, pixel, uvec4(prog0, prog1, 0u, 0u));
    imageStore(ResolveColorImg, pixel, rescol);
#else
    oResolve = uvec2(prog0, prog1);
    oResolveColor = rescol;
#endif
#endif
}
