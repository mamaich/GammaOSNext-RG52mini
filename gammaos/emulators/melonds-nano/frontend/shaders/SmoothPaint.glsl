// Motion smoothing, exact mode (MotionSmooth.h, the painter): a DS screen's 2D picture
// painted again from what its 2D engine draws it from, at a moment between the frame the
// history holds (A) and this one (B). The engine's memory is B's (VRAM, palettes, extended
// palettes, sprite memory, as the frame left them); what moves is taken from both frames'
// registers per line and their sprite entries: every text layer's scroll, every affine
// layer's reference point and matrix, every sprite that is the same entry in both frames,
// each that far along from B back towards A. Painted at the in-between images' scale, so a
// layer half a DS pixel along is two output pixels along at 4x.
//
// The check comes first (uPaint.z 0): B painted at its own moment, at the DS's pixels,
// against the frame the renderer showed; a screen is painted for its in-between pictures
// (uPaint.z 1 and 2) only when not one pixel differed. Then uPaint.z 3 (one thread a
// screen): the history's frame for the next one, the statistics, the counts cleared.
//
// The engine's rules, per pixel: the backdrop, then the layers by priority (within one,
// BG3 down to BG0, then the sprites of that priority), the two topmost kept; the windows
// (0, 1, the sprite window, outside) choose the layers and whether effects apply; the
// colour effects (blending of the two topmost, brightness up and down, semi-transparent
// and bitmap sprites); the master brightness. Colours are 6 bits a channel as the engine
// keeps them; what the renderer writes is that times 4.

#include "SmoothCommon.glsl"
layout(local_size_x = 16, local_size_y = 16) in;

// the frames' painting data (MotionSmooth::FillPaint): a ring of small blocks (the lines'
// registers, the sprite entries, the rows each sprite may cover) and one of large ones (the
// engine's memory, B's only), in words
// (read through the texture path where the GPU takes a texel buffer of the whole ring:
// SmoothPaintCS; else as a storage buffer: SmoothPaintSbCS)
#ifdef PAINT_TEXEL
layout(set = 0, binding = 23) uniform usamplerBuffer uPaintData;
uint PDW(int i) { return texelFetch(uPaintData, i).r; }
#else
layout(set = 0, binding = 22, std430) readonly buffer SmoothPaintData
{
    uint PD[];
};
uint PDW(int i) { return PD[i]; }
#endif

// a small block
const int kLineWords = 24;
const int kSLines = 0;                              // [screen][192][kLineWords]
const int kSOAM = kSLines + 2 * 192 * kLineWords;   // [screen][256]: the screen's engine's 1 KB
const int kSRows = kSOAM + 2 * 256;                 // [screen][192][4]: the sprites (bit per number) that may cover the row
const int kSLooks = kSRows + 2 * 192 * 4;           // [screen][128]: the sprite's graphics as in the frame one back (bit 0), two back (bit 1)
const int kSMatch = kSLooks + 2 * 128;              // [screen][128]: the sprite's entry one frame back (bits 0-6, bit 7 set when it has one), two back (bits 8-15)
const int kSStill = kSMatch + 2 * 128;              // [screen]: nothing this painter places moved since the frame one back (bit 0), two back (bit 1)
const int kSmallWords = kSStill + 2;                // (MotionSmooth::kPaintSmallWords: the blocks follow each other in the ring)
// a large block
const int kBPal = 0;                                // [screen][256]: BG 512 bytes, then OBJ 512 bytes
const int kBBGExt = kBPal + 2 * 256;                // [screen][8192]
const int kBOBJExt = kBBGExt + 2 * 8192;            // [screen][2048]
const int kBBGVRAM = kBOBJExt + 2 * 2048;           // [screen][131072] (engine B: the first 128 KB)
const int kBOBJVRAM = kBBGVRAM + 2 * 131072;        // [screen][65536] (engine B: the first 128 KB)

// a line's words
const int LDispCnt = 0, LBGCnt01 = 1, LBGCnt23 = 2;
const int LOff = 3;         // [bg][2]: text: the scroll x, the scroll y plus the line (16 bits); affine: the reference point (8.8)
const int LRot = 11;        // [2][2]: BG2, BG3: A | B << 16, C | D << 16
const int LWinRegs = 15;    // the layers and effects per window: outside, sprite window, 1, 0 (a byte each)
const int LWinMask = 16;    // inside window 0 before, between, after its two edges (bits 0-2); window 1 (bits 3-5)
const int LWinPos01 = 17, LWinPos23 = 18;   // the edges (16 bits each; 256: none)
const int LBack = 19, LFlags = 20, LBlend = 21, LBright = 22;
const int LKinds = 23;      // per BG 4 bits: 0 none, 1 text, 2 affine, 3 extended tiles, 4 bitmap, 5 direct colour bitmap, 6 large bitmap, 7 the 3D layer
// LFlags: LayerEnable (bits 0-4), OBJEnable (5), forced blank (6), the engine on (7), the
// display off (8), the line was journalled and is one this painter draws (9), engine B
// (10), a sprite mosaic size is set (11)
// LBlend: BLDCNT | EVA << 16 | EVB << 21 | EVY << 26

int gB, gA, gL;             // B's small block, A's (-1: none), the large block
int gK;                     // the screen
int gAge = 0;               // how many frames back A is (1 or 2; 0: not known)
int gPhase = 0;             // the picture's moment, 1024ths of the way from A (the pictures between)
uint gTopFlags = 0u;        // the last Compose()'s top layer's flags
uint gMasterBright = 0u;    // and its line's master brightness
int gFadeY = 0;             // and the brightness effect's step where the last Compose() applied one (2 up, 3 down)
bool gGap3D = false;        // the 3D layer was looked at for the last Compose()'s pixel and had nothing there
ivec3 gDbgTop, gDbgUnder, gDbgFlags;   // (tests: the last Compose()'s two layers and flags, PAINT_STACK)
bool gCheck = false;        // the check (uPaint.z 0): B at the DS's own pixels

uint LineMemB(int line, int w) { return PDW(gB + (gK * 192 + line) * kLineWords + w); }
uint LineMemA(int line, int w) { return PDW(gA + (gK * 192 + line) * kLineWords + w); }

// the lines a workgroup paints, kept in shared memory (LoadLines): B's words, and per BG how
// far A had it from B (LayerBack) and A's affine matrices
const int kMaxLines = 16;
shared uint sLine[kMaxLines * kLineWords];
shared vec2 sBack[kMaxLines * 4];
shared uint sRotA[kMaxLines * 4];
int gL0;
// (tests, MELONDS_NANO_SMOOTH_PAINT_FORCE=3: what moved at the pixel, a layer 1, a sprite 2)
int gMoved = 0;
uint LineB(int line, int w) { return sLine[(line - gL0) * kLineWords + w]; }

uint ByteAt(int region, uint mask, uint addr)
{
    const uint a = addr & mask;
    return (PDW(region + int(a >> 2)) >> ((a & 3u) * 8u)) & 0xFFu;
}

uint HalfAt(int region, uint mask, uint addr)
{
    const uint a = addr & mask & ~1u;
    return (PDW(region + int(a >> 2)) >> ((a & 2u) * 8u)) & 0xFFFFu;
}

int BGVram() { return gL + kBBGVRAM + gK * 131072; }
int OBJVram() { return gL + kBOBJVRAM + gK * 65536; }

uint BGPal(uint i) { return HalfAt(gL + kBPal + gK * 256, 0x3FFu, i * 2u); }
uint OBJPal(uint i) { return HalfAt(gL + kBPal + gK * 256, 0x3FFu, 0x200u + i * 2u); }
uint BGExt(uint slot, uint pal, uint i) { return HalfAt(gL + kBBGExt + gK * 8192, 0x7FFFu, slot * 0x2000u + pal * 0x200u + i * 2u); }
uint OBJExt(uint i) { return HalfAt(gL + kBOBJExt + gK * 2048, 0x1FFFu, i * 2u); }

uint OAMB(int i) { return (PDW(gB + kSOAM + gK * 256 + (i >> 1)) >> ((i & 1) * 16)) & 0xFFFFu; }
uint OAMA(int i) { return (PDW(gA + kSOAM + gK * 256 + (i >> 1)) >> ((i & 1) * 16)) & 0xFFFFu; }

int S16(uint v) { return int(v << 16) >> 16; }

// a 15 bit colour (and bit 15) to the engine's 6 bits a channel
ivec3 Col6(uint c)
{
    return ivec3(int((c & 0x1Fu) << 1), int(((c & 0x3E0u) >> 4) | ((c >> 15) & 1u)), int((c & 0x7C00u) >> 9));
}

// a layer pixel: its colour, the engine's flags of it (BG n: 1 << n; backdrop 0x20;
// sprite 0x10, semi-transparent 0x80, bitmap 0xC0 | alpha), whether it is there
struct Pix { ivec3 c; uint flags; bool on; };

// a text BG at BG coordinates (x, y)
Pix TextBG(int bg, uint dispcnt, uint bgcnt, int x, int y, bool engB)
{
    Pix r;
    r.on = false;
    r.flags = 1u << uint(bg);
    r.c = ivec3(0);
    const uint vmask = engB ? 0x1FFFFu : 0x7FFFFu;
    uint tileset = (bgcnt & 0x3Cu) << 12, tilemap = (bgcnt & 0x1F00u) << 3;
    if (!engB)
    {
        tileset += (dispcnt & 0x07000000u) >> 8;
        tilemap += (dispcnt & 0x38000000u) >> 11;
    }
    const uint ux = uint(x) & 0x1FFu, uy = uint(y) & 0x1FFu;
    // (32 x 32 tile screens: a 512 wide map has its right screen after the left one, a
    // 512 tall one its lower screens after the upper ones)
    if ((bgcnt & 0x8000u) != 0u)
        tilemap += ((uy & 0x1F8u) << 3) + ((bgcnt & 0x4000u) != 0u ? ((uy & 0x100u) << 3) : 0u);
    else
        tilemap += (uy & 0xF8u) << 3;
    const uint widex = (bgcnt & 0x4000u) != 0u ? 0x100u : 0u;
    const uint tile = HalfAt(BGVram(), vmask, tilemap + ((ux & 0xF8u) >> 2) + ((ux & widex) << 3));
    const uint tx = (tile & 0x400u) != 0u ? 7u - (ux & 7u) : (ux & 7u);
    const uint ty = (tile & 0x800u) != 0u ? 7u - (uy & 7u) : (uy & 7u);
    if ((bgcnt & 0x80u) != 0u)
    {
        const uint ci = ByteAt(BGVram(), vmask, tileset + ((tile & 0x3FFu) << 6) + (ty << 3) + tx);
        if (ci == 0u)
            return r;
        if ((dispcnt & 0x40000000u) != 0u)
            r.c = Col6(BGExt((bg < 2 && (bgcnt & 0x2000u) != 0u) ? uint(bg + 2) : uint(bg), tile >> 12, ci));
        else
            r.c = Col6(BGPal(ci));
    }
    else
    {
        uint ci = ByteAt(BGVram(), vmask, tileset + ((tile & 0x3FFu) << 5) + (ty << 2) + (tx >> 1));
        ci = (tx & 1u) != 0u ? (ci >> 4) : (ci & 0xFu);
        if (ci == 0u)
            return r;
        r.c = Col6(BGPal(((tile >> 12) << 4) + ci));
    }
    r.on = true;
    return r;
}

// an affine BG (kind 2..6) at texture coordinates (fx, fy) in 8.8
Pix AffineBG(int bg, uint dispcnt, uint bgcnt, int fx, int fy, uint kind, bool engB)
{
    Pix r;
    r.on = false;
    r.flags = 1u << uint(bg);
    r.c = ivec3(0);
    const uint vmask = engB ? 0x1FFFFu : 0x7FFFFu;
    const uint sz = (bgcnt >> 14) & 3u;
    const bool wrap = (bgcnt & 0x2000u) != 0u;
    const uint ux = uint(fx), uy = uint(fy);
    if (kind == 2u || kind == 3u)
    {
        const uint coordmask = ((0x8000u << sz) - 1u) & ~0x7FFu;     // (0x07800 for 128 pixels .. 0x3F800 for 1024)
        const uint yshift = 4u + sz;
        if (!wrap && ((ux | uy) & ~(coordmask | 0x7FFu)) != 0u)
            return r;
        uint tileset = (bgcnt & 0x3Cu) << 12, tilemap = (bgcnt & 0x1F00u) << 3;
        if (!engB)
        {
            tileset += (dispcnt & 0x07000000u) >> 8;
            tilemap += (dispcnt & 0x38000000u) >> 11;
        }
        const uint cell = (((uy & coordmask) >> 11) << yshift) + ((ux & coordmask) >> 11);
        uint tx = (ux >> 8) & 7u, ty = (uy >> 8) & 7u;
        if (kind == 2u)
        {
            const uint tile = ByteAt(BGVram(), vmask, tilemap + cell);
            const uint ci = ByteAt(BGVram(), vmask, tileset + (tile << 6) + (ty << 3) + tx);
            if (ci == 0u)
                return r;
            r.c = Col6(BGPal(ci));
        }
        else
        {
            const uint tile = HalfAt(BGVram(), vmask, tilemap + (cell << 1));
            if ((tile & 0x400u) != 0u) tx = 7u - tx;
            if ((tile & 0x800u) != 0u) ty = 7u - ty;
            const uint ci = ByteAt(BGVram(), vmask, tileset + ((tile & 0x3FFu) << 6) + (ty << 3) + tx);
            if (ci == 0u)
                return r;
            r.c = Col6((dispcnt & 0x40000000u) != 0u ? BGExt(uint(bg), tile >> 12, ci) : BGPal(ci));
        }
        r.on = true;
        return r;
    }
    // the bitmaps: the extended BGs' (by size) and the large one's
    uint xmask, ymask, yshift;
    if (kind == 6u)
    {
        xmask = sz == 1u ? 0x3FFFFu : 0x1FFFFu;
        ymask = sz == 0u ? 0x3FFFFu : (sz == 2u ? 0x0FFFFu : 0x1FFFFu);
        yshift = sz == 1u ? 10u : 9u;
    }
    else
    {
        xmask = sz == 0u ? 0x07FFFu : (sz == 1u ? 0x0FFFFu : 0x1FFFFu);
        ymask = sz == 0u ? 0x07FFFu : (sz == 3u ? 0x1FFFFu : 0x0FFFFu);
        yshift = sz == 0u ? 7u : (sz == 1u ? 8u : 9u);
    }
    if (!wrap && ((ux & ~xmask) != 0u || (uy & ~ymask) != 0u))
        return r;
    const uint base = kind == 6u ? 0u : ((bgcnt & 0x1F00u) << 6);
    const uint at = (((uy & ymask) >> 8) << yshift) + ((ux & xmask) >> 8);
    if (kind == 5u)
    {
        const uint c = HalfAt(BGVram(), vmask, base + (at << 1));
        if ((c & 0x8000u) == 0u)
            return r;
        r.c = Col6(c & 0x7FFFu);
    }
    else
    {
        const uint ci = ByteAt(BGVram(), vmask, base + at);
        if (ci == 0u)
            return r;
        r.c = Col6(BGPal(ci));
    }
    r.on = true;
    return r;
}

// the sprites at a pixel: the one the engine keeps (its colour bits and flags), the
// sprite window there
const uint kOpaque = 1u << 18, kStdPal = 1u << 12, kDirect = 1u << 15;
struct ObjPix { uint pixel; bool opaque; uint prio; bool window; bool unsure; };

// sizes by shape + size * 4 (shape 3 draws as 8 x 8)
const int kSprW[16] = int[](8, 16, 8, 8, 16, 32, 8, 8, 32, 32, 16, 8, 64, 64, 32, 8);
const int kSprH[16] = int[](8, 8, 16, 8, 16, 8, 32, 8, 32, 16, 32, 8, 64, 32, 64, 8);

// how far a sprite of B is from where it was in A (A minus B, DS pixels): the entry of A that
// is the same object (MotionSmooth::MatchSprites: the same look, each the other's clear
// nearest; a game may hand its objects other entries every frame), not further than 64
// pixels away
ivec2 SpriteBack(int num, uint a0, uint a1, uint a2, out bool moves)
{
    moves = false;
    if (gA < 0)
        return ivec2(0);
    const int age = ((gB - gA) / kSmallWords + 8) % 8;
    if (age < 1 || age > 2)
        return ivec2(0);
    const uint m = (PDW(gB + kSMatch + gK * 128 + num) >> uint(8 * (age - 1))) & 0xFFu;
    if ((m & 0x80u) == 0u)
        return ivec2(0);
    const int an = int(m & 0x7Fu);
    const uint b0 = OAMA(an * 4), b1 = OAMA(an * 4 + 1), b2 = OAMA(an * 4 + 2);
    if ((b0 & 0xFF00u) != (a0 & 0xFF00u) || (b1 & 0xC000u) != (a1 & 0xC000u) || (b2 & 0x0C00u) != (a2 & 0x0C00u))
        return ivec2(0);
    // (only a sprite that looks the same in both frames can be placed between them exactly: the
    // same tile and palette, an affine one the same matrix; one that changes its look, a pose of
    // an animation, a part of a character drawn from several, shows as in B, where B has it.
    // Tests, MELONDS_NANO_SMOOTH_PAINT_TILE=0 (uPaint.w bit 0 clear): moved whatever its look)
    if ((uPaint.w & 1) != 0)
    {
        if (((b2 ^ a2) & 0xF3FFu) != 0u || ((b1 ^ a1) & 0x3E00u) != 0u)
            return ivec2(0);
        // (its graphics and colours as in A's frame: A one or two frames back, the same engine)
        if (((LineMemA(0, LFlags) ^ LineMemB(0, LFlags)) & (1u << 10)) != 0u ||
            (PDW(gB + kSLooks + gK * 128 + num) & (1u << uint(age - 1))) == 0u)
            return ivec2(0);
        if ((a0 & 0x100u) != 0u)
        {
            const int g = int((a1 >> 9) & 0x1Fu);
            for (int j = 0; j < 4; j++)
                if (OAMA(g * 16 + 3 + j * 4) != OAMB(g * 16 + 3 + j * 4))
                    return ivec2(0);
        }
    }
    const int dx = ((int(b1 & 0x1FFu) - int(a1 & 0x1FFu) + 256 + 512) & 0x1FF) - 256;
    const int dy = ((int(b0 & 0xFFu) - int(a0 & 0xFFu) + 128 + 256) & 0xFF) - 128;
    if (abs(dx) > 64 || abs(dy) > 64)
        return ivec2(0);
    moves = true;
    return ivec2(dx, dy);
}

// the sprites that may cover any pixel of this workgroup's part of the screen (TileSprites), and of
// each of those its attributes and its way back to A (SpriteBack(): x and y, 16 bits each), found once for the workgroup instead of at every pixel
shared uint sSpr[4];
shared uvec4 sSprAttr[128];

// Which sprites may cover the DS pixels x0 <= x < x1 of lines y0 <= y < y1 at this moment:
// those the rows' lists have on one of the lines, at the place between the frames that
// reaches into the columns. All threads of the workgroup take part
void TileSprites(int x0, int x1, int y0, int y1, float back)
{
    const int t = int(gl_LocalInvocationIndex);
    if (t < 4)
        sSpr[t] = 0u;
    barrier();
    if (t < 128)
    {
        const int base = gB + kSRows + gK * 192 * 4 + (t >> 5);
        const uint bit = 1u << uint(t & 31);
        bool on = false;
        for (int y = max(y0, 0); y < min(y1, 192) && !on; y++)
            on = (PDW(base + y * 4) & bit) != 0u;
        if (on)
        {
            const uint a0 = OAMB(t * 4), a1 = OAMB(t * 4 + 1), a2 = OAMB(t * 4 + 2);
            const int si = int((a0 >> 14) | ((a1 >> 12) & 0xCu));
            const int bw = ((a0 >> 8) & 3u) == 3u ? kSprW[si] * 2 : kSprW[si];
            bool moves;
            const ivec2 d = SpriteBack(t, a0, a1, a2, moves);
            sSprAttr[t] = uvec4(a0, a1, a2, (uint(d.x) & 0xFFFFu) | (uint(d.y) << 16));
            const float px = float(int(a1 << 23) >> 23) + float(d.x) * back;
            if (px - 1.0 < float(x1) && px + float(bw) + 1.0 > float(x0))
                atomicOr(sSpr[t >> 5], bit);
        }
    }
    barrier();
}

ObjPix Sprites(int line, uint dispcnt, uint flags, vec2 f, float back, bool engB)
{
    ObjPix o = ObjPix(0u, false, 0u, false, false);
    const uint vmask = engB ? 0x1FFFFu : 0x3FFFFu;
    for (int wi = 0; wi < 4; wi++)
    {
        uint bits = sSpr[wi];
        while (bits != 0u)
        {
            const int bit = findLSB(bits);
            bits &= bits - 1u;
            const int num = wi * 32 + bit;
            const uvec4 sa = sSprAttr[num];
            const uint a0 = sa.x, a1 = sa.y, a2 = sa.z;
            const uint type = (a0 >> 8) & 3u;
            if (type == 2u)
                continue;
            const bool win = ((a0 >> 10) & 3u) == 2u;
            const int si = int((a0 >> 14) | ((a1 >> 12) & 0xCu));
            const int width = kSprW[si], height = kSprH[si];
            const int bw = type == 3u ? width * 2 : width, bh = type == 3u ? height * 2 : height;
            const ivec2 d = ivec2(int(sa.w << 16) >> 16, int(sa.w) >> 16);
            const vec2 at = f - vec2(d) * back;
            if (d != ivec2(0))
                gMoved |= 2;
            const int ypos = (int(floor(at.y)) - int(a0 & 0xFFu)) & 0xFF;
            if (ypos >= bh)
                continue;
            const int xoff = int(floor(at.x)) - (int(a1 << 23) >> 23);
            if (xoff < 0 || xoff >= bw)
                continue;
            if (!win && (a0 & 0x1000u) != 0u && (flags & (1u << 11)) != 0u)
            {
                o.unsure = true;        // (sprite mosaic: not drawn here)
                return o;
            }
            uint attr = ((a2 & 0x0C00u) << 6) | kOpaque;
            const uint tilenum = a2 & 0x3FFu;
            const uint mode = win ? 0u : ((a0 >> 10) & 3u);
            int u, v;
            if ((type & 1u) != 0u)
            {
                // affine: its group's matrix, about the middle of its box, at the place itself (not the
                // DS pixel's corner: the renderer draws these at its own scale, each of its pixels
                // through the matrix at its middle; the check at the middle of the DS pixel, where the
                // frame was sampled)
                const int g = int((a1 >> 9) & 0x1Fu);
                const int pa = S16(OAMB(g * 16 + 3)), pb = S16(OAMB(g * 16 + 7));
                const int pc = S16(OAMB(g * 16 + 11)), pd = S16(OAMB(g * 16 + 15));
                const vec2 here = gCheck ? at + vec2(0.5) : at;
                const float relx = here.x - float(int(a1 << 23) >> 23) - float(bw) * 0.5;
                float rely = here.y - float(int(a0 & 0xFFu)) - float(bh) * 0.5;
                rely = mod(rely + float(bh) * 0.5, 256.0) - float(bh) * 0.5;
                const vec2 tex = vec2(relx * float(pa) + rely * float(pb), relx * float(pc) + rely * float(pd)) / 256.0 +
                                 vec2(float(width), float(height)) * 0.5;
                if (tex.x < 0.0 || tex.y < 0.0 || tex.x >= float(width) || tex.y >= float(height))
                    continue;
                u = int(floor(tex.x));
                v = int(floor(tex.y));
            }
            else
            {
                u = (a1 & 0x1000u) != 0u ? width - 1 - xoff : xoff;
                v = (a1 & 0x2000u) != 0u ? height - 1 - ypos : ypos;
            }
            bool opaque = false;
            uint cbits = 0u;
            if (mode == 3u)
            {
                // a bitmap sprite: direct colours, its own alpha
                const uint alpha = a2 >> 12;
                if (alpha == 0u || (dispcnt & 0x60u) == 0x60u)
                    continue;
                uint addr;
                int stride;
                if ((dispcnt & 0x40u) != 0u)
                {
                    addr = tilenum << (7u + ((dispcnt >> 22) & 1u));
                    stride = width * 2;
                }
                else if ((dispcnt & 0x20u) != 0u)
                {
                    addr = ((tilenum & 0x1Fu) << 4) + ((tilenum & 0x3E0u) << 7);
                    stride = 512;
                }
                else
                {
                    addr = ((tilenum & 0xFu) << 4) + ((tilenum & 0x3F0u) << 7);
                    stride = 256;
                }
                const uint c = HalfAt(OBJVram(), vmask, addr + uint(v * stride) + uint(u << 1));
                opaque = (c & 0x8000u) != 0u;
                cbits = (c & 0x7FFFu) | kDirect;
                attr |= 0xC0000000u | ((alpha + 1u) << 24);
            }
            else
            {
                const bool c256 = (a0 & 0x2000u) != 0u;
                uint addr = tilenum;
                int rowstride;
                if ((dispcnt & 0x10u) != 0u)
                {
                    addr <<= (dispcnt >> 20) & 3u;
                    rowstride = (width >> 3) * (c256 ? 64 : 32);
                }
                else
                    rowstride = 32 * 32;
                addr <<= 5;
                attr |= mode == 1u ? 0x80000000u : 0x10000000u;
                uint ci;
                if (c256)
                {
                    ci = ByteAt(OBJVram(), vmask, addr + uint((v >> 3) * rowstride + ((v & 7) << 3) + (u >> 3) * 64 + (u & 7)));
                    attr |= (dispcnt & 0x80000000u) == 0u ? kStdPal : ((a2 & 0xF000u) >> 4);
                }
                else
                {
                    ci = ByteAt(OBJVram(), vmask, addr + uint((v >> 3) * rowstride + ((v & 7) << 2) + (u >> 3) * 32 + ((u & 7) >> 1)));
                    ci = (u & 1) != 0 ? (ci >> 4) : (ci & 0xFu);
                    attr |= kStdPal | ((a2 & 0xF000u) >> 8);
                }
                opaque = ci != 0u;
                cbits = ci;
            }
            if (win)
            {
                o.window = o.window || opaque;
                continue;
            }
            // (the first opaque sprite stays unless a later one has a lower priority number)
            const uint prio = (a2 >> 10) & 3u;
            if (opaque && (!o.opaque || prio < o.prio))
            {
                o.pixel = cbits | attr;
                o.opaque = true;
                o.prio = prio;
            }
        }
    }
    return o;
}

Pix SpriteColour(ObjPix o)
{
    Pix r;
    r.on = true;
    uint c;
    if ((o.pixel & kDirect) != 0u)
        c = o.pixel & 0x7FFFu;
    else if ((o.pixel & kStdPal) != 0u)
        c = OBJPal(o.pixel & 0xFFu);
    else
        c = OBJExt(o.pixel & 0xFFFu);
    r.c = Col6(c);
    r.flags = o.pixel >> 24;
    return r;
}

ivec3 MasterBright(ivec3 c, uint mb)
{
    const int mode = int(mb >> 14), f = min(int(mb & 0x1Fu), 16);
    if (mode == 1)
        c += ((63 - c) * f) >> 4;
    else if (mode == 2)
        c -= (c * f + 15) >> 4;
    return c;
}

// how far a text layer's scroll (or an affine layer's reference point, in 8.8) on the line
// was in A from B's: none where A has no line or the layer is another one there (its
// kind, its control register); a jump of more than 64 pixels is a cut, not a move
vec2 LayerBack(int line, int bg, uint kind, uint bgcnt)
{
    if (gA < 0)
        return vec2(0.0);
    const uint fa = LineMemA(line, LFlags);
    if ((fa & (1u << 9)) == 0u || ((fa ^ LineMemB(line, LFlags)) & (1u << 10)) != 0u)
        return vec2(0.0);
    if (((LineMemA(line, LKinds) >> (bg * 4)) & 0xFu) != kind)
        return vec2(0.0);
    const uint ca = (LineMemA(line, bg < 2 ? LBGCnt01 : LBGCnt23) >> ((bg & 1) * 16)) & 0xFFFFu;
    if (ca != bgcnt)
        return vec2(0.0);
    const int ax = int(LineMemA(line, LOff + bg * 2)), ay = int(LineMemA(line, LOff + bg * 2 + 1));
    const int bx = int(LineMemB(line, LOff + bg * 2)), by = int(LineMemB(line, LOff + bg * 2 + 1));
    vec2 d;
    if (kind == 1u)
    {
        d = vec2(float(((ax - bx + 256 + 512) & 0x1FF) - 256), float(((ay - by + 256 + 512) & 0x1FF) - 256));
        if (abs(d.x) > 64.0 || abs(d.y) > 64.0)
            return vec2(0.0);
    }
    else
    {
        d = vec2(float(ax - bx), float(ay - by));
        if (abs(d.x) > 64.0 * 256.0 || abs(d.y) > 64.0 * 256.0)
            return vec2(0.0);
    }
    return d;
}

// The 3D layer at f between the frames: the frame's own picture of it (MotionSmooth::Copy3D,
// at its scale) where the surface that is at f at this moment is in B, its polygon's move from
// A to B (the scene's raster, Smooth3DFS) that part of the way on; BG0's scroll moves it
// sideways. Its pixel flags: BG0, the 3D layer (0x100) and its alpha (bits 9-13)
Pix Layer3DAt(int line, vec2 f, float back)
{
    Pix r;
    r.on = false;
    r.flags = 0x101u;
    r.c = ivec3(0);
    // (uPaint.w bit 16: the 3D layer from the scenes drawn between the frames, uRedraw: the check takes
    // the frame's own scene, a picture the scene drawn at its moment, as it is)
    if ((uPaint.w & 0x10000) != 0)
    {
        // (B itself, the check or the tests' PAINT_FORCE=2: the real frame's scene)
        const bool own = gCheck || gPhase > 1024;
        const int layer = own ? RedrawFrameLayer(gK) : RedrawLayerAt(gK, gPhase);
        if (layer < 0 || (own && ((uRedrawTags.x >> (12 + gK)) & 1) == 0))
            return r;
        const int offx3 = int(LineB(line, LOff) << 23) >> 23;
        vec2 at3 = vec2(f.x + float(offx3), f.y);
        if (gCheck)
            at3 += vec2(0.5);
        if (at3.x < 0.0 || at3.x >= 256.0 || at3.y < 0.0 || at3.y >= 192.0)
            return r;
        const ivec2 size = textureSize(uRedraw, 0).xy;
        const ivec2 tc = ivec2(at3 * vec2(size) / vec2(256.0, 192.0));
        vec4 t3 = texelFetch(uRedraw, ivec3(tc, layer), 0);
        // (the scene drawn between has a see-through clear plane, so its gaps show: there the real frame's 3D, the
        // game's own clear colour where nothing is drawn, an opaque black behind a room)
        // (the scene drawn between has its clear plane at the least alpha, GPU3D_Vulkan.cpp: where no polygon is,
        // the game's own opaque clear colour, a room's black surround. The real frame's pixel there instead left a
        // sliver of the floor where its edge had moved on)
        if (!own && t3.a > 0.0 && t3.a < 0.06)
        {
            t3.a = 1.0;
            // (tests, MELONDS_NANO_SMOOTH_GAP_SHOW=1, uPaint.w bit 24: those gaps in magenta)
            if ((uPaint.w & (1 << 24)) != 0)
                t3 = vec4(1.0, 0.0, 1.0, 1.0);
        }
        // (as the renderer's compositor reads the 3D layer: truncated, 6 bit colour and 5 bit alpha)
        const ivec4 c3 = ivec4(t3 * 255.0) >> ivec4(2, 2, 2, 3);
        const int a3 = c3.a;
        if (a3 == 0)
        {
            gGap3D = true;
            return r;
        }
        r.c = c3.rgb;
        r.flags = 0x101u | (uint(a3) << 9);
        r.on = true;
        return r;
    }
    const int s3 = (uPaint.w >> 12) & 0xF;
    const int offx = int(LineB(line, LOff) << 23) >> 23;
    vec2 m = vec2(0.0);
    if (back > 0.0 && gAge >= 1)
    {
        const ivec2 np = clamp(ivec2(floor(f)), ivec2(0), ivec2(255, 191));
        const uvec2 sm = texelFetch(uScene, np, 0).rg;
        const uint mv = gAge == 2 ? sm.g : sm.r;
        if ((mv & 0x10000u) != 0u)
            m = vec2(UnpackVec(mv));
    }
    vec2 at = vec2(f.x + float(offx), f.y) + m * back;
    // (the check: the renderer samples the 3D layer at the middle of each DS pixel)
    if (gCheck)
        at += vec2(0.5);
    if (at.x < 0.0 || at.x >= 256.0 || at.y < 0.0 || at.y >= 192.0)
        return r;
    const vec4 t = texelFetch(uLayer3D, ivec2(at * float(s3)), 0);
    const int a = int(t.a * 255.0 + 0.5) >> 3;
    if (a == 0)
        return r;
    r.c = ivec3(t.rgb * 255.0 + 0.5) >> 2;
    r.flags = 0x101u | (uint(a) << 9);
    r.on = true;
    return r;
}

// The lines l0 <= line < l0 + n (n at most kMaxLines) into shared memory, by all the
// workgroup's threads: B's words, each BG's way back to A, A's affine matrices
void LoadLines(int l0, int n)
{
    gL0 = l0;
    const int t = int(gl_LocalInvocationIndex);
    for (int i = t; i < n * kLineWords; i += 256)
    {
        const int line = l0 + i / kLineWords;
        if (line < 192)
            sLine[i] = LineMemB(line, i % kLineWords);
    }
    if (t < n * 4)
    {
        const int line = l0 + t / 4, bg = t % 4;
        vec2 d = vec2(0.0);
        uint ra = 0u;
        if (line < 192)
        {
            const uint kind = (LineMemB(line, LKinds) >> (bg * 4)) & 0xFu;
            const uint bgcnt = (LineMemB(line, bg < 2 ? LBGCnt01 : LBGCnt23) >> ((bg & 1) * 16)) & 0xFFFFu;
            if (kind >= 1u && kind <= 6u)
                d = LayerBack(line, bg, kind, bgcnt);
            ra = LineMemB(line, LRot + bg);
        }
        sBack[t] = d;
        sRotA[t] = ra;
    }
    barrier();
    // (the matrices: A's for an affine layer that moves, word w of LRot is layer 2 + w / 2's)
    if (t < n * 4)
    {
        const int line = l0 + t / 4, w = t % 4;
        if (line < 192 && gA >= 0 && sBack[(t / 4) * 4 + 2 + w / 2] != vec2(0.0))
            sRotA[t] = LineMemA(line, LRot + w);
    }
    barrier();
}

// the composed pixel at f (DS pixels, fractions kept), the line's registers those of
// `line`, `back` the share of the way from B back to A; `ok` false where this painter
// does not draw what the engine shows (the line not journalled, mosaic, the 3D layer)
ivec3 Compose(int line, vec2 f, float back, out bool ok)
{
    ok = true;
    const uint flags = LineB(line, LFlags);
    const bool engB = (flags & (1u << 10)) != 0u;
    if ((flags & (1u << 9)) == 0u)
    {
        ok = false;
        return ivec3(0);
    }
    if ((flags & (1u << 8)) != 0u)
        return ivec3(63);                                       // (the display off: white)
    const uint mb = LineB(line, LBright);
    gMasterBright = mb;
    gGap3D = false;
    if ((flags & 0x80u) == 0u)
        return MasterBright(engB ? ivec3(63) : ivec3(0), mb);  // (the engine off: A black, B white)
    if ((flags & 0x40u) != 0u)
        return MasterBright(ivec3(63), mb);                     // (forced blank)
    const uint dispcnt = LineB(line, LDispCnt);
    const uint w01 = LineB(line, LBGCnt01), w23 = LineB(line, LBGCnt23);
    const uint bgcnt[4] = uint[](w01 & 0xFFFFu, w01 >> 16, w23 & 0xFFFFu, w23 >> 16);
    const uint kinds = LineB(line, LKinds);
    const uint layers = flags & 0x1Fu;
    const int ix = int(floor(f.x));

    // the sprites first: the sprite window decides the window of the pixel
    ObjPix obj = ObjPix(0u, false, 0u, false, false);
    if ((layers & 0x10u) != 0u && (flags & 0x20u) != 0u)
    {
        obj = Sprites(line, dispcnt, flags, f, back, engB);
        if (obj.unsure)
        {
            ok = false;
            return ivec3(0);
        }
    }
    const uint winregs = LineB(line, LWinRegs);
    const int winmask = int(LineB(line, LWinMask));
    const uint p01 = LineB(line, LWinPos01), p23 = LineB(line, LWinPos23);
    const bool in0 = ix < int(p01 & 0xFFFFu) ? (winmask & 1) != 0 : (ix < int(p01 >> 16) ? (winmask & 2) != 0 : (winmask & 4) != 0);
    const bool in1 = ix < int(p23 & 0xFFFFu) ? (winmask & 8) != 0 : (ix < int(p23 >> 16) ? (winmask & 16) != 0 : (winmask & 32) != 0);
    uint sel = winregs & 0xFFu;
    if (obj.window && (dispcnt & 0x8000u) != 0u)
        sel = (winregs >> 8) & 0xFFu;
    if (in1)
        sel = (winregs >> 16) & 0xFFu;
    if (in0)
        sel = (winregs >> 24) & 0xFFu;

    // the layers front to back (at a priority the sprite first, then BG0 to BG3), the first two that
    // show at the pixel kept, the backdrop under them all: the layers under those two are not read
    Pix top = Pix(ivec3(0), 0u, false);
    Pix under = Pix(ivec3(0), 0u, false);
    int got = 0;
    for (int prio = 0; prio <= 3 && got < 2; prio++)
    {
        if (obj.opaque && obj.prio == uint(prio) && (sel & 0x10u) != 0u)
        {
            if (got == 0)
                top = SpriteColour(obj);
            else
                under = SpriteColour(obj);
            got++;
        }
        for (int bg = 0; bg <= 3 && got < 2; bg++)
        {
            const uint kind = (kinds >> (bg * 4)) & 0xFu;
            if (kind == 0u || (bgcnt[bg] & 3u) != uint(prio) || (layers & (1u << uint(bg))) == 0u)
                continue;
            if (kind == 7u)
            {
                // (the 3D layer: from the frame's own picture of it where the painter has one,
                // and not under mosaic; else not this painter's)
                if ((((uPaint.w >> 12) & 0xF) == 0 && (uPaint.w & 0x10000) == 0) || (bgcnt[0] & 0x40u) != 0u)
                {
                    ok = false;
                    return ivec3(0);
                }
                if ((sel & 1u) == 0u)
                    continue;
                const Pix p3 = Layer3DAt(line, f, back);
                if (p3.on)
                {
                    if (got == 0)
                        top = p3;
                    else
                        under = p3;
                    got++;
                }
                continue;
            }
            if ((sel & (1u << uint(bg))) == 0u)
                continue;
            const vec2 d = sBack[(line - gL0) * 4 + bg] * back;
            if (d != vec2(0.0))
                gMoved |= 1;
            Pix p;
            if (kind == 1u)
            {
                // text: the line's scroll (its y with the line in it), the part of the way
                // back to A's, and the place inside the DS pixel
                const int offx = int(LineB(line, LOff + bg * 2)), offy = int(LineB(line, LOff + bg * 2 + 1));
                p = TextBG(bg, dispcnt, bgcnt[bg], int(floor(f.x + float(offx) + d.x)),
                           int(floor(f.y - float(line) + float(offy) + d.y)), engB);
            }
            else
            {
                // affine: the line's reference point moved back by the part of the way, then
                // the matrix's steps to the place in the line (at a DS pixel's top left corner
                // the engine's own reference plus x times (A, C), the same texel over the pixel
                // where the matrix is 1); the matrix between the two frames' where both have
                // the layer
                const int a = bg - 2;
                const uint r0 = LineB(line, LRot + a * 2), r1 = LineB(line, LRot + a * 2 + 1);
                vec4 m = vec4(float(S16(r0)), float(S16(r0 >> 16)), float(S16(r1)), float(S16(r1 >> 16)));
                {
                    // (A's matrix where the layer moves, else B's: LoadLines)
                    const uint q0 = sRotA[(line - gL0) * 4 + a * 2], q1 = sRotA[(line - gL0) * 4 + a * 2 + 1];
                    const vec4 ma = vec4(float(S16(q0)), float(S16(q0 >> 16)), float(S16(q1)), float(S16(q1 >> 16)));
                    m += (ma - m) * back;
                }
                const vec2 off = vec2(f.x, f.y - float(line));
                const int fx = int(LineB(line, LOff + bg * 2)) + int(floor(d.x + off.x * m.x + off.y * m.y));
                const int fy = int(LineB(line, LOff + bg * 2 + 1)) + int(floor(d.y + off.x * m.z + off.y * m.w));
                p = AffineBG(bg, dispcnt, bgcnt[bg], fx, fy, kind, engB);
            }
            if (p.on)
            {
                if (got == 0)
                    top = p;
                else
                    under = p;
                got++;
            }
        }
    }
    {
        const Pix back6 = Pix(Col6(LineB(line, LBack)), 0x20u, true);
        if (got == 0)
            top = back6;
        else if (got == 1)
            under = back6;
    }

    // the colour effects, by the two topmost layers' flags and the window's effect bit
    const uint bl = LineB(line, LBlend);
    const uint blendcnt = bl & 0xFFFFu;
    const int eva0 = int((bl >> 16) & 0x1Fu), evb0 = int((bl >> 21) & 0x1Fu), evy = min(int((bl >> 26) & 0x1Fu), 16);
    const uint f1 = top.flags, f2 = under.flags;
    const uint target2 = (f2 & 0x80u) != 0u ? 0x1000u : ((f2 & 0x40u) != 0u ? 0x0100u : ((f2 & 0x3Fu) << 8));
    int effect = 0, eva = 0, evb = 0;
    if ((f1 & 0x100u) != 0u && (blendcnt & target2) != 0u)
    {
        // (the 3D layer over a second target: blended by its own alpha, in 32nds)
        effect = 4;
        eva = int((f1 >> 9) & 0x1Fu) + 1;
    }
    else if ((f1 & 0x80u) != 0u && (blendcnt & target2) != 0u)
    {
        effect = 1;
        eva = (f1 & 0x40u) != 0u ? int(f1 & 0x1Fu) : eva0;
        evb = (f1 & 0x40u) != 0u ? 16 - eva : evb0;
    }
    else
    {
        const uint t1 = (f1 & 0x80u) != 0u ? 0x10u : ((f1 & 0x40u) != 0u ? 0x01u : (f1 & 0x3Fu));
        if ((blendcnt & t1) != 0u && (sel & 0x20u) != 0u)
        {
            effect = int((blendcnt >> 6) & 3u);
            if (effect == 1)
            {
                if ((blendcnt & target2) != 0u)
                {
                    eva = eva0;
                    evb = evb0;
                }
                else
                    effect = 0;
            }
        }
    }
    ivec3 c = top.c;
    if (effect == 4)
        c = (top.c * eva + under.c * (32 - eva) + 16) >> 5;
    else if (effect == 1)
        c = min((top.c * eva + under.c * evb + 8) >> 4, ivec3(63));
    else if (effect == 2)
        c += ((63 - c) * evy + 8) >> 4;
    else if (effect == 3)
        c -= (c * evy + 7) >> 4;
    // (tests, MELONDS_NANO_SMOOTH_PAINT_STACK, uPaint.w bits 20-21: 1 the top layer's colour, 2 the one under it,
    // 3 the two layers' flags (low byte red and green) and the effect (blue, 16 a step))
    const int stackShow = (uPaint.w >> 20) & 3;
    gDbgTop = top.c;
    gDbgUnder = under.c;
    gTopFlags = f1;
    gDbgFlags = ivec3(int(f1 & 0xFFu) >> 2, int(f2 & 0xFFu) >> 2, effect * 4 + (int(f1 >> 8) & 1) * 32);
    gFadeY = evy;
    if (stackShow == 1)
        return top.c;
    if (stackShow == 2)
        return under.c;
    return MasterBright(c, mb);
}

shared uint sMiss;

void Store(int mode, ivec3 at, vec4 c)
{
    if (mode == 1)
        imageStore(uMid1, at, c);
    else
        imageStore(uMid2, at, c);
}

void main()
{
    const int k = int(gl_GlobalInvocationID.z);
    gK = k;
    gB = uPaint.x;
    gL = uPaint.y;
    gA = int(St.PaintHist[k]) - 1;
    gAge = gA < 0 ? 0 : ((gB - gA) / kSmallWords + 8) % 8;
    const int mode = uPaint.z;
    if (mode == 3)
    {
        // (one thread a screen: this frame's count to the statistics, the history's frame
        // for the next one, the count cleared)
        if (gl_GlobalInvocationID.x != 0u || gl_GlobalInvocationID.y != 0u)
            return;
        St.PaintLastMiss[k] = St.PaintMiss[k];
        if (St.PaintMiss[k] == 0u && St.Phase1[k] > 0 && St.Phase1[k] < 1024)
            St.StatPaint[k]++;
        if (St.Keep[k] != 0u)
            St.PaintHist[k] = uint(gB + 1);
        St.PaintMiss[k] = 0u;
        return;
    }
    const ivec2 g0 = ivec2(gl_WorkGroupID.xy) * 16;
    if (mode == 0)
    {
        // a screen on which nothing the painter places moved since A: left to the
        // estimating passes (counted as a miss), which show it as well for far less
        const int age = gAge;
        gCheck = true;
        // (a screen whose 3D comes from the scenes drawn between, bit 3: the 3D moves even where nothing else does)
        const uint stillBits = PDW(gB + kSStill + k);
        if ((stillBits & 4u) != 0u || ((stillBits & 8u) == 0u && age >= 1 && age <= 2 && (stillBits & (1u << uint(age - 1))) != 0u))
        {
            if (gl_LocalInvocationIndex == 0u && gl_WorkGroupID.x == 0u && gl_WorkGroupID.y == 0u)
                atomicAdd(St.PaintMiss[k], 1u);
            return;
        }
        // the check: B painted at the DS's pixels (at their top left corners, where every
        // layer gives the engine's own texel) against what the renderer showed there (its
        // pixel at the middle of each DS pixel's square)
        if (gl_LocalInvocationIndex == 0u)
            sMiss = 0u;
        TileSprites(g0.x, g0.x + 16, g0.y, g0.y + 16, 0.0);
        LoadLines(g0.y, 16);
        const ivec2 p = ivec2(gl_GlobalInvocationID.xy);
        bool ok;
        const ivec3 c = Compose(p.y, vec2(p), 0.0, ok);
        const ivec4 r = uRegion[k];
        const ivec3 s = ivec3(texelFetch(uSrc, ivec3(r.xy + p * r.w + r.w / 2, r.z), 0).rgb * 255.0 + 0.5);
        // (a pixel with the 3D layer on top: the real frame's 3D as copied, maybe scaled from the renderer's lower
        // scale of the moment, matches within a few levels, not exactly)
        const bool top3D = (gDbgFlags.z & 32) != 0;
        const ivec3 dd = abs(s - c * 4);
        if (!ok || (top3D ? dd.r + dd.g + dd.b > 24 : s != c * 4))
        {
            atomicAdd(sMiss, 1u);
            // (tests, uPaint.w bit 23, MELONDS_NANO_SMOOTH_PAINT_MISSMAP=1: the check's misses in magenta over the
            // first picture, green where the 3D layer is on top)
            if ((uPaint.w & (1 << 23)) != 0)
                imageStore(uRedrawMask, ivec3(p, k * 2 + 1), uvec4(top3D ? 2u : 1u));
        }
        barrier();
        if (gl_LocalInvocationIndex == 0u && sMiss != 0u)
            atomicAdd(St.PaintMiss[k], sMiss);
        return;
    }
    // the pictures of a screen whose check found nothing different (the estimating passes
    // left it alone, the warp pass copied B where the plan has B): painted between the frames. Painted
    // at the scale uPaint.w bits 8-11 gives (half DS pixels for the halfway picture, quarters
    // for the half rate's), each pixel a block of the out image's
    // (tests, MELONDS_NANO_SMOOTH_PAINT_FORCE: 1 paints whatever the check found, uPaint.w
    // bit 1; 2 also paints B itself as the first picture, bit 2, to compare with the frame)
    int phase = mode == 1 ? St.Phase1[k] : St.Phase2[k];
    if ((uPaint.w & 4) != 0 && mode == 1)
        phase = 0x10000;
    else if (St.PaintMiss[k] != 0u && (uPaint.w & 2) == 0)
        return;
    const ivec4 o = uOut[k];
    const int ps = max((uPaint.w >> 8) & 0xF, 1);
    const int bs = max(o.w / ps, 1);
    const ivec2 q = ivec2(gl_GlobalInvocationID.xy);
    if (phase == 1024 || phase == 0)
        return;     // (B or A itself: the warp pass copied it)
    // (a screen with 3D whose scene was not drawn for this picture's moment: the warp's picture stays)
    if ((PDW(gB + kSStill + k) & 8u) != 0u && phase < 1024 && RedrawLayerAt(k, phase) < 0)
        return;
    const float back = phase > 1024 ? 0.0 : 1.0 - float(phase) / 1024.0;
    gPhase = phase;
    TileSprites(g0.x / ps, (g0.x + 16 + ps - 1) / ps, g0.y / ps, (g0.y + 16 + ps - 1) / ps, back);
    LoadLines(g0.y / ps, min((16 + ps - 1) / ps + 1, kMaxLines));
    if (q.x >= 256 * ps || q.y >= 192 * ps)
        return;
    const vec2 f = (vec2(q) + 0.5) / float(ps);
    bool ok;
    const ivec3 c = Compose(min(int(f.y), 191), f, back, ok);
    // (cannot fail after a clean check: the same lines; tests: magenta)
    vec4 col = ok ? vec4(vec3(c * 4) / 255.0, 1.0) : vec4(1.0, 0.0, 1.0, 1.0);
    if ((uPaint.w & 16) != 0 && gMoved != 0)
        col = vec4((gMoved & 1) != 0 ? 1.0 : 0.0, (gMoved & 2) != 0 ? 1.0 : 0.0, 0.0, 1.0);
    if (!ok && (uPaint.w & 6) == 0)
        return;
    // (the 3D of a scene drawn between, at the renderer's scale and its 8 bits a channel: each pixel of the block
    // looks at the scene's own pixel there. Painted as one colour a block, the 3D came out at half the scale and 6
    // bits on these pictures only, and its edges, textures and outlines against the surround flickered.
    //  - the block shows the plain 3D on top: the scene's pixel, or where the scene has none there (the block's
    //    middle is on a polygon, this pixel beside it) the layer under it;
    //  - the block shows the backdrop, nothing over it: the scene's pixel where it has one (the polygon's edge
    //    reaches into the block);
    //  - anything else, a 2D layer or a sprite on top or a blend: the block's colour)
    const bool fineOn = ok && bs >= 2 && phase < 1024 && (uPaint.w & 0x10000) != 0 && (uPaint.w & ((3 << 20) | 16)) == 0;
    // (the plain 3D, or the 3D under the brightness effect, a game's fade to black or white over its scene: the
    // scene's pixel takes the same step. Left to the block's colour, three pictures of four through a fade were the
    // 3D at the DS's own size and the fourth, the real frame, at the renderer's: every texture went soft and sharp
    // in turn)
    const int topEffect = (gDbgFlags.z >> 2) & 7;
    const bool fade3D = (gDbgFlags.z & 32) != 0 && (topEffect == 2 || topEffect == 3);
    const int fadeY = gFadeY;
    const bool top3D = (gDbgFlags.z & 32) != 0 && topEffect == 0;
    // (only where the screen had the 3D layer at this pixel and it was empty: where the game hides its 3D, a window
    // or the layer off for those lines, the backdrop is all there is. Zelda's black side borders took the sea)
    const bool topBack = gGap3D && (gTopFlags & 0x1FFu) == 0x20u && ((gDbgFlags.z >> 2) & 7) == 0;
    const int fineLayer = fineOn && (top3D || topBack || fade3D) ? RedrawLayerAt(k, phase) : -1;
    const int fineOff = fineLayer >= 0 ? int(LineB(min(int(f.y), 191), LOff) << 23) >> 23 : 0;
    const vec4 underCol = vec4(vec3(MasterBright(gDbgUnder, gMasterBright) * 4) / 255.0, 1.0);
    for (int j = 0; j < bs * bs; j++)
    {
        if (fineLayer >= 0)
        {
            const vec2 at = (vec2(q * bs + ivec2(j % bs, j / bs)) + 0.5) / float(o.w) + vec2(float(fineOff), 0.0);
            vec4 t = texelFetch(uRedraw, ivec3(ivec2(at * vec2(textureSize(uRedraw, 0).xy) / vec2(256.0, 192.0)), fineLayer), 0);
            // (opaque, or the game's opaque clear plane at its least alpha, GPU3D_Vulkan.cpp; or an outline's pixel,
            // whose alpha the renderer's antialiasing lowers: in a block that shows the plain 3D, no blend, the
            // screen shows its colour as it is. Left to the block's colour those pixels lost the outline's mix with
            // what is behind it, and every edge differed from the real frames')
            // A crack: where two polygons of the scene drawn between do not quite meet (one moved with its pair, its
            // neighbour had none), a line of nothing runs between them and the backdrop showed through it, a black
            // line along a floor's edge. A pixel with nothing that has the scene's own pixels on both sides of it,
            // left and right or above and below, the two no more than 15 of the scene's pixels apart, takes the
            // nearer one's. An
            // outline against the backdrop has the scene on one side only and stays
            // (tests, MELONDS_NANO_SMOOTH_CRACKS=0, uPaint.w bit 27: off)
            // (nothing: no pixel at all, or the clear plane's at its least alpha, whose colour is what showed)
            if (t.a < 0.06 && (uPaint.w & (1 << 27)) == 0)
            {
                const ivec2 size = textureSize(uRedraw, 0).xy;
                const ivec2 tc = ivec2(at * vec2(size) / vec2(256.0, 192.0));
                // (each side on its own, up to 12 of the scene's pixels away in steps of 3: a crack is seldom entered
                // at its middle)
                for (int axis = 0; axis < 2 && t.a < 0.06; axis++)
                {
                    const ivec2 dir = axis == 0 ? ivec2(1, 0) : ivec2(0, 1);
                    vec4 ta = vec4(0.0), tb = vec4(0.0);
                    int da = 99, db = 99;
                    for (int d = 3; d <= 12 && da == 99; d += 3)
                    {
                        ta = texelFetch(uRedraw, ivec3(clamp(tc - dir * d, ivec2(0), size - 1), fineLayer), 0);
                        if (ta.a > 0.99)
                            da = d;
                    }
                    if (da == 99)
                        continue;
                    for (int d = 3; d <= 15 - da && db == 99; d += 3)
                    {
                        tb = texelFetch(uRedraw, ivec3(clamp(tc + dir * d, ivec2(0), size - 1), fineLayer), 0);
                        if (tb.a > 0.99)
                            db = d;
                    }
                    if (db != 99)
                        t = da <= db ? ta : tb;
                }
            }
            const bool inside = at.x >= 0.0 && at.x < 256.0;
            const bool soft = t.a >= 0.5 && t.a <= 0.99 && inside;
            const bool has = (t.a > 0.99 || (t.a > 0.0 && t.a < 0.06)) && inside;
            // (a see-through 3D pixel, a shadow's or a bucket's inside, is neither: the block's own mix stays)
            // (tests, MELONDS_NANO_SMOOTH_RAW_SHOW, uPaint.w bits 25-26: 1 the scene's pixel as it is, 2 its alpha)
            if (((uPaint.w >> 25) & 3) != 0)
            {
                Store(mode, ivec3(o.xy + q * bs + ivec2(j % bs, j / bs), o.z), ((uPaint.w >> 25) & 3) == 1 ? vec4(t.rgb, 1.0) : vec4(vec3(t.a), 1.0));
                continue;
            }
            if (has || (top3D && (t.a == 0.0 || soft)) || (fade3D && soft))
            {
                // (the 3D's colour as the screen shows it in a real frame: the compositor's 6 bits a channel. With all
                // 8 the scenes drawn between had smooth shades where the frames have bands, and textures shimmered)
                // (and under the screen's master brightness, a fade: without it these pictures stayed at full
                // colour through a fade to white)
                ivec3 c6 = ivec3(t.rgb * 255.0) >> 2;
                if (fade3D)
                    c6 = topEffect == 2 ? c6 + (((63 - c6) * fadeY + 8) >> 4) : c6 - ((c6 * fadeY + 7) >> 4);
                const vec3 shown = vec3(MasterBright(c6, gMasterBright) * 4) / 255.0;
                vec4 cf = has || soft ? vec4(shown, 1.0) : underCol;
                // (tests, MELONDS_NANO_SMOOTH_GAP_SHOW=1: these pixels tinted)
                if ((uPaint.w & (1 << 24)) != 0)
                    cf.rgb = has ? vec3(1.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
                Store(mode, ivec3(o.xy + q * bs + ivec2(j % bs, j / bs), o.z), cf);
                continue;
            }
        }
        // (tests, PAINT_STACK=3 with uPaint.w bit 22: each pixel's block, left top the picture, right top
        // the top layer, left bottom the one under it, right bottom the flags; all from one frame)
        vec4 cj = col;
        if ((uPaint.w & (1 << 22)) != 0 && bs >= 2)
        {
            const ivec2 sub = ivec2(j % bs, j / bs) * 2 / bs;
            if (sub == ivec2(1, 0))
                cj = vec4(vec3(gDbgTop * 4) / 255.0, 1.0);
            else if (sub == ivec2(0, 1))
                cj = vec4(vec3(gDbgUnder * 4) / 255.0, 1.0);
            else if (sub == ivec2(1, 1))
                cj = vec4(vec3(gDbgFlags * 4) / 255.0, 1.0);
        }
        Store(mode, ivec3(o.xy + q * bs + ivec2(j % bs, j / bs), o.z), cj);
    }
}
