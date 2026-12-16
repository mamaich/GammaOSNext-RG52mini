#version 450
// Motion smoothing, exact mode: the last look at each in-between picture. A DS pixel of it (its
// block of the out image, averaged) whose look is in neither real frame around it within 3 DS
// pixel is something the picture made up: a broken edge, a texture pulled from the wrong place,
// a doubled crown. Its block takes the real frame nearer in time instead, a short stand at that
// place rather than a picture the game never drew. Screens the painter took (exact) and screens
// shown whole are left alone. (MotionSmooth::Record, after the warp and the painter)
#include "SmoothCommon.glsl"
layout(local_size_x = 16, local_size_y = 12) in;

const int kSearch = 1;
const float kSame = 30.0 / 255.0;     // (the sum of the three channels' differences)

// (four samples across the DS pixel's block, a quarter and three quarters of the way)
vec3 MidAvg(int which, ivec2 p, ivec4 o)
{
    vec3 s = vec3(0.0);
    const int a = o.w / 4, b = (o.w * 3) / 4;
    for (int i = 0; i < 4; i++)
    {
        const ivec3 at = ivec3(o.xy + p * o.w + ivec2((i & 1) != 0 ? b : a, (i & 2) != 0 ? b : a), o.z);
        s += (which == 1 ? imageLoad(uMid1, at) : imageLoad(uMid2, at)).rgb;
    }
    return s * 0.25;
}

bool FoundIn(vec3 c, ivec2 p, int k, bool hist)
{
    // (the same place first: where most pixels are)
    {
        const vec3 d = abs(c - (hist ? imageLoad(uNatHist, ivec3(p, k)).rgb : imageLoad(uNatCur, ivec3(p, k)).rgb));
        if (d.r + d.g + d.b <= kSame)
            return true;
    }
    for (int dy = -kSearch; dy <= kSearch; dy++)
        for (int dx = -kSearch; dx <= kSearch; dx++)
        {
            const ivec3 at = ivec3(ClampNat(p + ivec2(dx, dy)), k);
            const vec3 d = abs(c - (hist ? imageLoad(uNatHist, at).rgb : imageLoad(uNatCur, at).rgb));
            if (d.r + d.g + d.b <= kSame)
                return true;
        }
    return false;
}

void main()
{
    const ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    const int k = int(gl_GlobalInvocationID.z);
    if (p.x >= kNatW || p.y >= kNatH)
        return;
    // (tests, MELONDS_NANO_SMOOTH_PAINT_MISSMAP: the painter check's misses, magenta, green with the 3D on top)
    if ((uPaint.w & (1 << 23)) != 0)
    {
        const uint mm = imageLoad(uRedrawMask, ivec3(p, k * 2 + 1)).r;
        imageStore(uRedrawMask, ivec3(p, k * 2 + 1), uvec4(0u));
        if (mm == 1u || mm == 2u)
        {
            const ivec4 oo = uOut[k];
            for (int j = 0; j < oo.w * oo.w; j++)
                imageStore(uMid1, ivec3(oo.xy + p * oo.w + ivec2(j % oo.w, j / oo.w), oo.z), mm == 2u ? vec4(0, 1, 0, 1) : vec4(1, 0, 1, 1));
            return;
        }
    }
    if (PaintedScreen(k))
        return;
    // (a pixel whose neighbours all move as it does, none of them missed, is a whole piece of the
    // frames moved: made-up looks come where the moves part or miss)
    const uint own = imageLoad(uPick, ivec3(p, k)).r;
    // (a pixel the same in both frames must show that colour: a move from next to it can still
    // pull another one in, a polygon's edge into the black under a scene drawn short of the screen)
    const bool still = ((own >> 16) & kFlagChanged) == 0u;
    if (!still)
    {
        // (only a move taken from what the hardware drew, a layer's scroll, a sprite's or a polygon's
        // own: a searched one can be wrong all over a repeating texture)
        // (light, uFlags bit 19, frames running tight: a sprite's own move counts as exact too)
        const uint mask = (uFlags & 524288) != 0 ? (kFlagMiss | kFlagScroll | kFlagScene) : (kFlagMiss | kFlagScroll | kFlagScene | kFlagSprite);
        bool even = ((own >> 16) & mask) == kFlagScroll;
        const ivec2 v = UnpackVec(own);
        for (int i = 0; i < 4 && even; i++)
        {
            const ivec2 n = ClampNat(p + ivec2(i == 0 ? -1 : (i == 1 ? 1 : 0), i == 2 ? -1 : (i == 3 ? 1 : 0)));
            const uint nb = imageLoad(uPick, ivec3(n, k)).r;
            even = UnpackVec(nb) == v && ((nb >> 16) & kFlagMiss) == 0u;
        }
        if (even)
            return;
    }
    const ivec4 o = uOut[k];
    for (int which = 1; which <= 2; which++)
    {
        if (which == 2 && (uFlags & 4) == 0)
            break;
        const int phase = which == 1 ? St.Phase1[k] : St.Phase2[k];
        const bool whole = ((which == 1 ? St.Whole1 : St.Whole2) & (1u << k)) != 0u;
        if (phase <= 0 || phase >= 1024 || whole)
            continue;
        // (a pixel the scene drawn between the frames took, SmoothRedrawCS: drawn, not made up)
        if (uRedrawTags.x != 0 && imageLoad(uRedrawMask, ivec3(p, k * 2 + which - 1)).r == uint(uRedrawTags.y))
            continue;
        const vec3 c = MidAvg(which, p, o);
        if (still)
        {
            const vec3 d = abs(c - imageLoad(uNatHist, ivec3(p, k)).rgb);
            if (d.r + d.g + d.b <= kSame)
                continue;
        }
        else if (FoundIn(c, p, k, true) || FoundIn(c, p, k, false))
            continue;
        for (int y = 0; y < o.w; y++)
            for (int x = 0; x < o.w; x++)
            {
                const ivec2 q = p * o.w + ivec2(x, y);
                vec4 v = phase < 512 ? imageLoad(uHist, ivec3(o.xy + q, o.z)) : SrcAtOut(vec2(q), k);
                // (tests, MELONDS_NANO_SMOOTH_XSAFE=2: what it replaces, magenta)
                if ((uFlags & 262144) != 0)
                    v = vec4(1.0, 0.0, 1.0, 1.0);
                if (which == 1)
                    imageStore(uMid1, ivec3(o.xy + q, o.z), v);
                else
                    imageStore(uMid2, ivec3(o.xy + q, o.z), v);
            }
    }
}
