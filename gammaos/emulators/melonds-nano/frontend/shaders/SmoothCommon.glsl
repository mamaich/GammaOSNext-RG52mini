// Motion smoothing (MotionSmooth.h): what every pass of it shares.
//
// Two DS frames, the one kept from before (the history, "A") and the one just
// composed (the source, "B"), are looked at in the DS's own pixels (256 x 192
// a screen, the source averaged down), where every motion of the game is a
// whole number of pixels or close to it. The in-between pictures are drawn at
// the source's own resolution, from A and B moved along the motion found.
//
// Layers of the small images: one per DS screen (0 top, 1 bottom); the range
// images keep each screen's 3x3 minimum in its layer and maximum in layer + 2.

layout(push_constant) uniform SmoothParams
{
    // where each DS screen is in the source: x, y of its top left, its layer, its scale
    ivec4 uRegion[2];
    // ... and in the history and the in-between images (their own scale: at most what
    // the panels show, so a source finer than the panels is not carried at its own size)
    ivec4 uOut[2];
    int uTau;           // a pixel's matching error above this is a miss (3x3 sum, 0..255 units)
    int uFrame;         // the share of a screen's changed pixels that may miss before it is shown whole, per mille
    // bit 0: show the vectors (tests); bit 1: start over (no history); bit 2: the second
    // refresh is drawn from the second image (else from the source itself: the second
    // image is not written, and the half rate is not entered)
    int uFlags;
    int uPad;
    // the painter of the exact mode (SmoothPaintCS): B's small block, the large block (first
    // words), the step, bit 0 of w: sprites follow only with the same tile and palette
    ivec4 uPaint;
    // the exact mode's scenes drawn between the frames (SmoothRedrawCS), x: 4 bits each for layers 0 to
    // 2 of uRedraw (1: drawn, 2: for screen 1, 4 * quarter of the way); bits 12 and 13: layer 3 or 4
    // holds that screen's real frame's 3D colour buffer; y: the frame's stamp (uRedrawMask)
    ivec4 uRedrawTags;
};

layout(set = 0, binding = 0) uniform sampler2DArray uSrc;
layout(set = 0, binding = 1, rgba8) uniform image2DArray uHist;
layout(set = 0, binding = 2, rgba8) uniform image2DArray uMid1;
layout(set = 0, binding = 3, rgba8) uniform image2DArray uMid2;
layout(set = 0, binding = 4, rgba8) uniform image2DArray uNatCur;
layout(set = 0, binding = 5, rgba8) uniform image2DArray uNatHist;
layout(set = 0, binding = 6, rgba8) uniform image2DArray uRangeCur;
layout(set = 0, binding = 7, rgba8) uniform image2DArray uRangeHist;
layout(set = 0, binding = 8, r32ui) uniform uimage2DArray uFieldRaw;
layout(set = 0, binding = 9, r32ui) uniform uimage2DArray uField;
layout(set = 0, binding = 10, r32ui) uniform uimage2DArray uFieldHist;
layout(set = 0, binding = 11, r32ui) uniform uimage2DArray uPickRaw;
layout(set = 0, binding = 12, r32ui) uniform uimage2DArray uPick;
layout(set = 0, binding = 14, rgba8) uniform image2DArray uNatPrev;
// each line's scroll vectors (MotionSmooth::SetLineScroll): kRowVecs a line, packed as
// PackVec with flag 1 when present; uPad picks the frame's part of the ring
layout(set = 0, binding = 15, std430) readonly buffer SmoothRows
{
    uint RowVec[];
};
const int kRowVecs = 8;
// the same small images read through the texture path (faster than storage loads on
// some GPUs): this frame's and the history's native pixels and ranges
// each pixel's sprite moves (MotionSmooth::SetSprites): two a pixel, packed as PackVec
// with flag 1 when present, the ring part as for the lines
layout(set = 0, binding = 20, std430) readonly buffer SmoothSprites
{
    uint SpriteVec[];
};
// the 3D layer's moves per pixel (Smooth3DVS/FS: the frame before, the one before that)
// on the screen uFlags bits 8-9 name (1 top, 2 bottom, 0 none)
layout(set = 0, binding = 21) uniform usampler2D uScene;
// the exact mode's splat of the 3D scene's screen (SmoothSplatCS): layer k * 2 + picture
layout(set = 0, binding = 24, r32ui) uniform uimage2DArray uSplat;
// the exact mode's painter: its copy of the frame's 3D layer (RGBA8 at uPaint.w bits 12-15 times
// the DS's size: colour << 2, alpha << 3), MotionSmooth::Copy3D
layout(set = 0, binding = 25) uniform sampler2D uLayer3D;
layout(set = 0, binding = 26) uniform sampler2DArray uRedraw;
layout(set = 0, binding = 27, r32ui) uniform uimage2DArray uRedrawMask;

// the layer of uRedraw holding screen k's scene drawn `phase` 1024ths of the way between its frames
// (uRedrawTags.x, SmoothRedrawCS), -1: none
int RedrawLayerAt(int k, int phase)
{
    for (int i = 0; i < 3; i++)
    {
        const int tag = (uRedrawTags.x >> (i * 4)) & 15;
        if ((tag & 1) != 0 && ((tag >> 1) & 1) == k && ((tag >> 2) & 3) * 256 == phase)
            return i;
    }
    return -1;
}
layout(set = 0, binding = 16) uniform sampler2DArray uNatCurT;
layout(set = 0, binding = 17) uniform sampler2DArray uNatHistT;
layout(set = 0, binding = 18) uniform sampler2DArray uRangeCurT;
layout(set = 0, binding = 19) uniform sampler2DArray uRangeHistT;
const uint kFlagScroll = 8u;
// (the exact mode: the pixel's move is a 3D polygon's, SmoothPickCS; kFlagScroll is set too)
const uint kFlagScene = 16u;
// (the exact mode: a sprite whose look changes as it moves fast is here: the frame's own picture)
const uint kFlagJump = 32u;
// (the pixel's move is a sprite's own, SmoothPickCS: a sprite may change its look as it moves)
const uint kFlagSprite = 64u;


// counts the passes gather and the plan the decision pass makes from them
layout(set = 0, binding = 13, std430) buffer SmoothState
{
    // per screen: pixels that changed, of those the misses, the seams
    uint Changed[2];
    uint Missed[2];
    uint Seams[2];
    // the decision's memory, per screen: each screen has its own rate (a game may draw
    // its 3D screen at 30 and the other one at 60)
    uint Mode[2];       // 0: a picture every DS frame, 1: a new picture every second frame
    uint HaveHist;      // the history holds a frame
    uint LastNew[2];    // the frame before changed
    uint Alternate[2];  // frames in a row that took turns, new and repeated
    // the plan for this frame, per screen: each in-between image's place between A (0)
    // and B (1024); per screen whether it is drawn whole from A or B (bit 0 screen 0,
    // bit 1 screen 1); whether the history takes this frame
    int Phase1[2], Phase2[2];
    uint Whole1, Whole2;
    uint Keep[2];
    // what was decided, for the frontend's statistics (read back a few frames later)
    uint StatFrames, StatSmoothed, StatWhole, StatHalfRate, StatSwitches;
    // per screen: pixels that differ from the frame just before (not the history): the
    // repeated frames of a game that draws every second frame have (next to) none
    uint Differ[2];
    // the last frame's counts (changed, missed, seams per screen), for the statistics
    uint LastCounts[10];    // (and the pixels differing from the frame before, the screens' modes)
    // per screen the vector most blocks found (a scroll, a pan: SmoothVoteCS), packed
    uint Dominant[2];
    // per screen (bit k): the field breaks up but the screen's own vector explains it (a
    // pan over water whose ripples change, a perspective plane): drawn along that vector
    // alone, the still pixels still
    uint Global;
    // the painter of the exact mode (SmoothPaintCS), per screen: the pixels its check found
    // different this frame; the history's small block (its first word + 1, 0: none); the
    // frames it drew; the last frame's count
    uint PaintMiss[2];
    uint PaintHist[2];
    uint StatPaint[2];
    uint PaintLastMiss[2];
} St;

// the exact mode's painter took screen k this frame (its check found the frame exactly; uPaint.w
// bit 3: the painter runs): the estimating passes leave it alone, the painter draws its pictures
// the layer of uRedraw with screen k's real frame's 3D (uRedrawTags.x bits 16 and 17: 5 + k, else 3 + k)
int RedrawFrameLayer(int k)
{
    return ((uRedrawTags.x >> (16 + k)) & 1) != 0 ? 5 + k : 3 + k;
}

bool PaintedScreen(int k)
{
    return (uPaint.w & 8) != 0 && St.PaintMiss[k] == 0u;
}

const int kNatW = 256, kNatH = 192;
const int kBlock = 8;
const int kBlocksX = kNatW / kBlock, kBlocksY = kNatH / kBlock;

uint SpriteVecAt(int k, ivec2 p, int j)
{
    return SpriteVec[(((uPad * 2 + k) * kNatH + p.y) * kNatW + p.x) * 2 + j];
}

uint RowVecAt(int k, int y, int j)
{
    return RowVec[((uPad * 2 + k) * kNatH + y) * kRowVecs + j];
}

// a vector packed into 32 bits: x and y as signed 8 bit, flag bits above
uint PackVec(ivec2 v, uint flags)
{
    return (uint(v.x) & 0xFFu) | ((uint(v.y) & 0xFFu) << 8) | (flags << 16);
}

ivec2 UnpackVec(uint p)
{
    return ivec2(int(p << 24) >> 24, int(p << 16) >> 24);
}

// kFlagSharp: the two samples along the vector differ plainly (a pose that changes in
// place, an edge half a pixel off): one of them, the nearer in time, not a blend of both
const uint kFlagMiss = 1u, kFlagChanged = 2u, kFlagSharp = 4u;

ivec2 ClampNat(ivec2 p)
{
    return clamp(p, ivec2(0), ivec2(kNatW - 1, kNatH - 1));
}

// the source at out-image pixel q of screen k (its centre mapped to the source's scale,
// filtered when the scales differ), offset by d out pixels
vec4 SrcAtOut(vec2 q, int k)
{
    const ivec4 r = uRegion[k], o = uOut[k];
    const vec2 size = vec2(textureSize(uSrc, 0).xy);
    const vec2 lim = vec2(kNatW, kNatH) * float(o.w);
    const vec2 c = clamp(q + 0.5, vec2(0.5), lim - 0.5) * (float(r.w) / float(o.w));
    return textureLod(uSrc, vec3((vec2(r.xy) + c) / size, float(r.z)), 0.0);
}

// a native pixel as 0..255 integers
ivec3 NatCur(ivec2 p, int layer)
{
    return ivec3(texelFetch(uNatCurT, ivec3(ClampNat(p), layer), 0).rgb * 255.0 + 0.5);
}

ivec3 NatHist(ivec2 p, int layer)
{
    return ivec3(texelFetch(uNatHistT, ivec3(ClampNat(p), layer), 0).rgb * 255.0 + 0.5);
}

int Sad3(ivec3 a, ivec3 b)
{
    ivec3 d = abs(a - b);
    return d.r + d.g + d.b;
}

// the bilateral split of a vector: A is read at p - Lo(v), B at p + Hi(v)
ivec2 Lo(ivec2 v)
{
    return v >> 1;
}

ivec2 Hi(ivec2 v)
{
    return v - (v >> 1);
}
