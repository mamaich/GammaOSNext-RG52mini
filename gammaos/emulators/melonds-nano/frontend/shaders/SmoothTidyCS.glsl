#version 450
// Motion smoothing: a block takes the screen's own vector (SmoothVoteCS) where it
// matches the block nearly as well as its own (flat or repeating areas, where the
// search's choice is one of many), so the field holds together over a surface
#include "SmoothCommon.glsl"
layout(local_size_x = 8, local_size_y = 8) in;

int BlockSad(ivec2 blk, int k, ivec2 v)
{
    // (as SmoothMatchCS: the pairs' differences less their mean, in two rounds)
    const ivec2 lo = Lo(v), hi = Hi(v);
    ivec3 sum = ivec3(0);
    for (int y = 0; y < kBlock; y++)
        for (int x = 0; x < kBlock; x++)
        {
            const ivec2 p = blk * kBlock + ivec2(x, y);
            sum += NatHist(p - lo, k) - NatCur(p + hi, k);
        }
    int sad = 0;
    for (int y = 0; y < kBlock; y++)
        for (int x = 0; x < kBlock; x++)
        {
            const ivec2 p = blk * kBlock + ivec2(x, y);
            const ivec3 e = abs((NatHist(p - lo, k) - NatCur(p + hi, k)) * 64 - sum);
            sad += e.r + e.g + e.b;
        }
    return (sad + 32) / 64;
}

void main()
{
    const ivec2 blk = ivec2(gl_GlobalInvocationID.xy);
    const int k = int(gl_GlobalInvocationID.z);
    if (PaintedScreen(k))
        return;     // (the painter's: SmoothPaintCS)
    if (blk.x >= kBlocksX || blk.y >= kBlocksY)
        return;
    const ivec2 own = UnpackVec(imageLoad(uFieldRaw, ivec3(blk, k)).r);
    const int ownSad = BlockSad(blk, k, own);
    ivec2 bestV = own;
    int bestSad = ownSad;
    // (the screen's own vector first: kept wherever it matches nearly as well)
    const ivec2 dom = UnpackVec(St.Dominant[k]);
    if (dom != own)
    {
        const int sad = BlockSad(blk, k, dom);
        if (sad <= ownSad + 128)
        {
            imageStore(uField, ivec3(blk, k), uvec4(PackVec(dom, 0u)));
            return;
        }
    }
    // (the neighbours' vectors are tried per pixel after this: SmoothPickCS)
    imageStore(uField, ivec3(blk, k), uvec4(PackVec(bestV, 0u)));
}
