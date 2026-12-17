#version 450
// Motion smoothing: the vector most of a screen's blocks found (a scroll, a camera pan),
// one workgroup a screen. Over a repeating pattern (stripes, a zigzag, tiles) several
// vectors match a block equally, and neighbouring blocks would take different ones that
// break the pattern up between them; the passes after this one try the screen's own
// first and keep it wherever it matches nearly as well.
#include "SmoothCommon.glsl"
layout(local_size_x = 256) in;

const int kSpan = 16;                   // vectors up to 16 each way are counted
const int kSide = 2 * kSpan + 1;
shared uint sBins[kSide * kSide];
shared uint sBest;

void main()
{
    const int k = int(gl_WorkGroupID.z);
    const int t = int(gl_LocalInvocationIndex);
    for (int i = t; i < kSide * kSide; i += 256)
        sBins[i] = 0u;
    if (t == 0)
        sBest = 0u;
    barrier();
    for (int i = t; i < kBlocksX * kBlocksY; i += 256)
    {
        const ivec2 v = UnpackVec(imageLoad(uFieldRaw, ivec3(i % kBlocksX, i / kBlocksX, k)).r);
        if (max(abs(v.x), abs(v.y)) <= kSpan)
            atomicAdd(sBins[(v.y + kSpan) * kSide + v.x + kSpan], 1u);
    }
    barrier();
    for (int i = t; i < kSide * kSide; i += 256)
        if (sBins[i] != 0u)
            atomicMax(sBest, (sBins[i] << 12) | uint(i));
    barrier();
    if (t == 0)
    {
        const int i = int(sBest & 4095u);
        St.Dominant[k] = sBest == 0u ? PackVec(ivec2(0), 0u) : PackVec(ivec2(i % kSide - kSpan, i / kSide - kSpan), 0u);
    }
}
