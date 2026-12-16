#version 450
// Motion smoothing: one vector per 8x8 block of the in-between picture. Every vector
// up to 6 pixels each way is tried (A read at p - Lo(v), B at p + Hi(v), the block
// centred between the two), and the vectors the block and its four neighbours had at
// the frame before (motion larger than the search, kept up): the smallest sum of colour
// differences wins, short vectors first where several match alike (a flat area).
#include "SmoothCommon.glsl"
layout(local_size_x = 64) in;

const int kR = 12;
const int kSide = 2 * kR + 1;
const int kCoarse = 7;                  // 7 x 7 vectors 4 apart: -12, -8 .. 12
const int kTemporal = 5;
const int kTile = 24;                   // the block and 8 pixels around it
// (the tiles' brightness: the search looks at it alone, a third of the work of colour)
shared int tA[kTile * kTile];
shared int tB[kTile * kTile];
shared ivec2 tVec[kTemporal];
shared uint tBest;

// brightness in 0..1020 (r + 2g + b)
int Luma(ivec3 c) { return c.r + 2 * c.g + c.b; }


// The block's match along a vector, blind to a change of colour the whole block shares
// (a fade, a palette that brightens): the differences of its 64 pixel pairs, less their
// mean, summed. A colour that changes evenly costs nothing; what moves does.
// (sixteenths: the mean is kept in 1/64ths, the sum stays integer)

// the block's cost along v, from the tiles (|Lo|, |Hi| up to 8)
int TileCost(ivec2 v)
{
    const ivec2 lo = Lo(v), hi = Hi(v);
    int sum = 0;
    for (int y = 0; y < kBlock; y++)
        for (int x = 0; x < kBlock; x++)
        {
            const ivec2 pa = ivec2(x, y) + 8 - lo, pb = ivec2(x, y) + 8 + hi;
            sum += tA[pa.y * kTile + pa.x] - tB[pb.y * kTile + pb.x];
        }
    int sad = 0;
    for (int y = 0; y < kBlock; y++)
        for (int x = 0; x < kBlock; x++)
        {
            const ivec2 pa = ivec2(x, y) + 8 - lo, pb = ivec2(x, y) + 8 + hi;
            sad += abs((tA[pa.y * kTile + pa.x] - tB[pb.y * kTile + pb.x]) * 64 - sum);
        }
    // (brightness counts each colour step about once: the same units as a colour sum)
    return (sad + 32) / 64;
}

uint Score(int sad, ivec2 v, int code)
{
    // (a pixel of vector length costs as much as one level of difference over the block:
    // over a repeating texture a far vector that matches as well does not win)
    return ((uint(sad) * 16u + uint(abs(v.x) + abs(v.y)) * 16u) << 8) | uint(code);
}

void main()
{
    const ivec2 blk = ivec2(gl_WorkGroupID.xy);
    const int k = int(gl_WorkGroupID.z);
    if (PaintedScreen(k))
        return;     // (the painter's: SmoothPaintCS)
    const int t = int(gl_LocalInvocationIndex);
    const ivec2 org = blk * kBlock - 8;
    for (int i = t; i < kTile * kTile; i += 64)
    {
        const ivec2 q = org + ivec2(i % kTile, i / kTile);
        tA[i] = Luma(NatHist(q, k));
        tB[i] = Luma(NatCur(q, k));
    }
    if (t < kTemporal)
    {
        const ivec2 nb[kTemporal] = ivec2[](ivec2(0, 0), ivec2(-1, 0), ivec2(1, 0), ivec2(0, -1), ivec2(0, 1));
        const ivec2 b = clamp(blk + nb[t], ivec2(0), ivec2(kBlocksX - 1, kBlocksY - 1));
        tVec[t] = (St.HaveHist != 0u && (uFlags & 2) == 0) ? UnpackVec(imageLoad(uFieldHist, ivec3(b, k)).r) : ivec2(0);
    }
    if (t == 0)
        tBest = 0xFFFFFFFFu;
    barrier();

    // Every fourth vector up to 12 each way first (7 x 7: the coarse grid) and the ones
    // kept up from the frame before, then the 24 around the best of them
    uint best = 0xFFFFFFFFu;
    if (t < kCoarse * kCoarse)
    {
        const ivec2 v = ivec2(t % kCoarse, t / kCoarse) * 4 - kR;
        best = Score(TileCost(v), v, t);
    }
    else if (t >= 56 && t < 56 + kTemporal)
    {
        const ivec2 v = tVec[t - 56];
        {
            const ivec2 lo = Lo(v), hi = Hi(v);
            int sum = 0;
            for (int y = 0; y < kBlock; y++)
                for (int x = 0; x < kBlock; x++)
                {
                    const ivec2 p = blk * kBlock + ivec2(x, y);
                    sum += Luma(NatHist(p - lo, k)) - Luma(NatCur(p + hi, k));
                }
            int sad = 0;
            for (int y = 0; y < kBlock; y++)
                for (int x = 0; x < kBlock; x++)
                {
                    const ivec2 p = blk * kBlock + ivec2(x, y);
                    sad += abs((Luma(NatHist(p - lo, k)) - Luma(NatCur(p + hi, k))) * 64 - sum);
                }
            best = Score((sad + 32) / 64, v, t);
        }
    }
    atomicMin(tBest, best);
    barrier();
    const uint coarse = tBest;
    barrier();
    {
        const int c = int(coarse & 255u);
        const bool temporal = c >= 56;
        const ivec2 v0 = temporal ? tVec[c - 56] : ivec2(c % kCoarse, c / kCoarse) * 4 - kR;
        if (!temporal && t < 25 && t != 12)
        {
            const ivec2 v = v0 + ivec2(t % 5 - 2, t / 5 - 2);
            if (max(abs(v.x), abs(v.y)) <= 15)
                atomicMin(tBest, Score(TileCost(v), v, 64 + t));
        }
    }
    barrier();
    if (t == 0)
    {
        const int c = int(tBest & 255u);
        ivec2 v;
        if (c >= 64)
        {
            const int c0 = int(coarse & 255u);
            v = ivec2(c0 % kCoarse, c0 / kCoarse) * 4 - kR + ivec2((c - 64) % 5 - 2, (c - 64) / 5 - 2);
        }
        else if (c >= 56)
            v = tVec[c - 56];
        else
            v = ivec2(c % kCoarse, c / kCoarse) * 4 - kR;
        imageStore(uFieldRaw, ivec3(blk, k), uvec4(PackVec(v, 0u)));
    }
}
