#version 450
// Motion smoothing: each native pixel of the in-between picture picks its vector among
// those of the 3x3 blocks around its own and no motion: the one whose 3x3 window of
// A and B samples agrees best (a sample is measured against the other frame's colour
// range there, SmoothRangeCS). A pixel that no vector explains is a miss.
#include "SmoothCommon.glsl"
layout(local_size_x = 16, local_size_y = 16) in;

const int kT = 18;                      // the tile and a pixel around it
const int kCands = 18;                  // the 4x4 blocks around the tile's 2x2, zero and the screen's own vector
const int kOwnBias = 4 * 9 * 3 * 3;
shared int sErr[kT * kT];      // tolerant (the miss test)
shared ivec3 sDiff[kT * kT];   // the pair's colour difference (the choice, the sharp test)
shared ivec2 sVec[kCands];
shared bool sDup[kCands];       // the same vector as a later candidate: tried once

int RangeDist(ivec3 c, ivec2 p, int k, bool cur)
{
    const ivec2 q = ClampNat(p);
    vec3 lo, hi;
    if (cur)
    {
        lo = texelFetch(uRangeCurT, ivec3(q, k), 0).rgb;
        hi = texelFetch(uRangeCurT, ivec3(q, k + 2), 0).rgb;
    }
    else
    {
        lo = texelFetch(uRangeHistT, ivec3(q, k), 0).rgb;
        hi = texelFetch(uRangeHistT, ivec3(q, k + 2), 0).rgb;
    }
    const ivec3 l = ivec3(lo * 255.0 + 0.5), h = ivec3(hi * 255.0 + 0.5);
    const ivec3 d = max(l - c, ivec3(0)) + max(c - h, ivec3(0));
    return d.r + d.g + d.b;
}

// the tolerant error; the pair's difference into d
int Errs(ivec2 p, int k, ivec2 v, out ivec3 d)
{
    const ivec2 pa = p - Lo(v), pb = p + Hi(v);
    const ivec3 a = NatHist(pa, k), b = NatCur(pb, k);
    d = a - b;
    return min(RangeDist(a, pb, k, true), RangeDist(b, pa, k, false));
}

void main()
{
    const ivec2 o = ivec2(gl_WorkGroupID.xy) * 16;
    const int k = int(gl_WorkGroupID.z);
    if (PaintedScreen(k))
        return;     // (the painter's: SmoothPaintCS)
    const ivec2 lp = ivec2(gl_LocalInvocationID.xy);
    const int t = int(gl_LocalInvocationIndex);
    const ivec2 p = o + lp;
    const ivec2 b0 = o / kBlock - 1;
    if (t < kCands)
    {
        if (t == 16)
            sVec[t] = ivec2(0);
        else if (t == 17)
            sVec[t] = UnpackVec(St.Dominant[k]);
        else
        {
            const ivec2 b = clamp(b0 + ivec2(t % 4, t / 4), ivec2(0), ivec2(kBlocksX - 1, kBlocksY - 1));
            sVec[t] = UnpackVec(imageLoad(uField, ivec3(b, k)).r);
        }
    }
    barrier();
    if (t < kCands)
    {
        bool dup = false;
        for (int j = t + 1; j < kCands; j++)
            dup = dup || sVec[j] == sVec[t];
        sDup[t] = dup;
    }
    barrier();
    const ivec2 myBlk = p / kBlock;
    // (best: the choice's cost with the screen vector's head start; bestRaw: its plain
    // cost, what the exact vectors below must match)
    int best = 0x7FFFFFFF, bestRaw = 0x7FFFFFFF, bestTol = 0;
    bool bestSharp = false, stillPerfect = false;
    ivec2 bestV = ivec2(0);
    for (int c = kCands - 1; c >= 0; c--)
    {
        const ivec2 v = sVec[c];
        // (a vector met again later is tried there, with every block that has it allowed)
        if (sDup[c])
            continue;
        for (int i = t; i < kT * kT; i += 256)
        {
            ivec3 d;
            sErr[i] = Errs(o - 1 + ivec2(i % kT, i / kT), k, v, d);
            sDiff[i] = d;
        }
        barrier();
        // (a block next to the pixel's has the vector, or it is zero or the screen's own:
        // always allowed; those two are tried first and win a tie)
        bool allowed = c >= 16;
        for (int j = 0; j < 16 && !allowed; j++)
            allowed = sVec[j] == v && all(lessThanEqual(abs(b0 + ivec2(j % 4, j / 4) - myBlk), ivec2(1)));
        if (allowed)
        {
            // Chosen by the window's differences less their mean (a colour change the
            // window shares is no mismatch, a fade or a palette that brightens), not by
            // the tolerant error: that forgives a pixel of motion, and with it no motion
            // would win over a small real one. The vector chosen is a miss when neither
            // its tolerant error nor its own measure is small; sharp when the pixel's
            // own pair differs plainly from the window's mean (a pose that changes)
            ivec3 sum = ivec3(0);
            int tol = 0;
            for (int dy = 0; dy < 3; dy++)
                for (int dx = 0; dx < 3; dx++)
                {
                    sum += sDiff[(lp.y + dy) * kT + lp.x + dx];
                    tol += sErr[(lp.y + dy) * kT + lp.x + dx];
                }
            int e9 = 0;
            for (int dy = 0; dy < 3; dy++)
                for (int dx = 0; dx < 3; dx++)
                {
                    const ivec3 r = abs(sDiff[(lp.y + dy) * kT + lp.x + dx] * 9 - sum);
                    e9 += r.r + r.g + r.b;
                }
            const int e = (e9 + 4) / 9;
            // (the screen's own vector keeps a pan or a scroll in one piece: another one
            // must match clearly better to take a pixel from it, by about 3 levels a
            // channel over the window, so the in-between picture does not break up over
            // a surface where the motion could be read a little better several ways)
            const int cost = c == 17 ? max(0, e * 4 - kOwnBias) : e * 4 + (abs(v.x) + abs(v.y)) * 16;
            // (standing still explains the pixel within the miss limit: no polygon's move may override
            // that, whatever its pairing says; a 3D move only wins where the scene really moved)
            if (c == 16 && min(tol, e) <= uTau)
                stillPerfect = true;
            if (cost < best)
            {
                best = cost;
                bestRaw = e * 4;
                bestV = v;
                bestTol = min(tol, e);
                const ivec3 own = abs(sDiff[(lp.y + 1) * kT + lp.x + 1] * 9 - sum);
                bestSharp = own.r + own.g + own.b > 48 * 9;
            }
        }
        barrier();
    }
    // The line's scroll vectors (the 2D layers' offsets, MotionSmooth::SetLineScroll):
    // exact for a pixel of such a layer, so each is tried on its own line (3 pixels across,
    // the layer may move another way on the next line) and taken when it matches at least
    // as well as the best above (in the same units: a third of a 3x3 window)
    bool scroll = false, scene = false, jump = false, sprite = false;
    for (int j = 0; j < kRowVecs; j++)
    {
        const uint pv = RowVecAt(k, p.y, j);
        if (pv == 0u)
            break;
        const ivec2 v = UnpackVec(pv);
        ivec3 d[3];
        ivec3 sum = ivec3(0);
        int tol = 0;
        for (int dx = 0; dx < 3; dx++)
        {
            tol += Errs(p + ivec2(dx - 1, 0), k, v, d[dx]);
            sum += d[dx];
        }
        int e3 = 0;
        for (int dx = 0; dx < 3; dx++)
        {
            const ivec3 r = abs(d[dx] * 3 - sum);
            e3 += r.r + r.g + r.b;
        }
        // (a 3 pixel window: times three for the 9 pixel units above)
        const int e = e3;
        // (a tie goes to the scroll over the window's best, and among the line's own
        // vectors to the earlier one: the change from the frame just before)
        const int cost = e * 4;
        if (scroll ? cost < bestRaw : cost <= bestRaw)
        {
            best = cost;
            bestRaw = cost;
            bestV = v;
            bestTol = min(tol * 3, e);
            const ivec3 own = abs(d[1] * 3 - sum);
            bestSharp = own.r + own.g + own.b > 48 * 3;
            scroll = true;
        }
    }
    // The sprites' moves at this pixel (exact for a sprite's own pixels) and the 3D
    // layer's (its polygons' own moves): over the 3x3 window as the vectors above, taken
    // when better than all of them
    const bool sceneHere = ((uFlags >> 8) & 3) == k + 1;
    const uvec2 sceneMoves = sceneHere ? texelFetch(uScene, p, 0).rg : uvec2(0u);
    for (int j = 0; j < 4; j++)
    {
        const uint sv = j < 2 ? SpriteVecAt(k, p, j) : sceneMoves[j - 2];
        if (sv == 0u)
            continue;
        if (j < 2 && (sv & 0x20000u) != 0u)
        {
            jump = true;
            continue;
        }
        const ivec2 v = UnpackVec(sv);
        ivec3 d[9];
        ivec3 sum = ivec3(0);
        int tol = 0;
        for (int i = 0; i < 9; i++)
        {
            tol += Errs(p + ivec2(i % 3 - 1, i / 3 - 1), k, v, d[i]);
            sum += d[i];
        }
        int e9 = 0;
        for (int i = 0; i < 9; i++)
        {
            const ivec3 r = abs(d[i] * 9 - sum);
            e9 += r.r + r.g + r.b;
        }
        const int e = (e9 + 4) / 9;
        const int cost = e * 4;
        // (the exact mode, uFlags bit 13: a 3D polygon's own move wins wherever it explains the
        // pixel, a texture that repeats (a stair, a fence) matching another move as well or
        // better than the true one)
        // (only where it matches about as well as the best other move: a polygon whose texture is
        // see-through at its edge, a tree, also covers the ground behind it in the scene's raster)
        // (uFlags bit 16: with no margin, a polygon's move wins wherever it explains the pixel at all;
        // tests, MELONDS_NANO_SMOOTH_XTRUSTALL=1)
        const bool trusted = (uFlags & 16384) != 0 && j >= 2 && !stillPerfect && min(tol, e) <= uTau &&
                             ((uFlags & 65536) != 0 || cost <= bestRaw + uTau * 4);
        if (cost <= bestRaw || trusted)
        {
            best = cost;
            bestRaw = cost;
            bestV = v;
            bestTol = min(tol, e);
            const ivec3 own = abs(d[4] * 9 - sum);
            bestSharp = own.r + own.g + own.b > 48 * 9;
            scroll = true;
            scene = j >= 2;
            sprite = j < 2;
        }
    }
    uint flags = (scroll ? kFlagScroll : 0u) | (scene ? kFlagScene : 0u) | (jump ? kFlagJump : 0u) | (sprite ? kFlagSprite : 0u);
    if (bestTol > uTau)
        flags |= kFlagMiss;
    if (Sad3(NatHist(p, k), NatCur(p, k)) > 0)
        flags |= kFlagChanged;
    if (bestSharp)
        flags |= kFlagSharp;
    imageStore(uPickRaw, ivec3(p, k), uvec4(PackVec(bestV, flags)));
}
