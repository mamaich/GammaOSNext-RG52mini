#version 450
// Motion smoothing, exact mode, the 3D scene's screen: each pixel of the frame (B) taken to
// where it is at each in-between picture's moment along its own move, the nearest surface
// kept where several land on one pixel. The warp pass then draws each pixel of the
// in-between picture with the move of what lands there, not with the move of what B shows
// at that place: at the edge of a near object passing a far one, the object's own pixels
// cover the background they move over and the background they leave shows again (from A),
// instead of either breaking up.
//
// What lands where: per screen and picture (uSplat layer k * 2 + 0 the first, + 1 the
// second) the smallest of depth << 16 | the pixel's place (y * 256 + x). A pixel of the 3D
// layer takes its polygon's depth (the scene's raster, Smooth3DFS: bits 17-31 of its move);
// one in front of it (a 2D layer, the HUD over the scene: its move is not the polygon's),
// and one with no polygon, depth 0, in front of every surface. Cleared by SmoothEdgeCS.
#include "SmoothCommon.glsl"
layout(local_size_x = 16, local_size_y = 12) in;

void main()
{
    const ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    const int k = int(gl_GlobalInvocationID.z);
    if (p.x >= kNatW || p.y >= kNatH || ((uFlags >> 8) & 3) != k + 1 || PaintedScreen(k))
        return;
    const uint pick = imageLoad(uPick, ivec3(p, k)).r;
    if (((pick >> 16) & kFlagMiss) != 0u)
        return;
    const ivec2 v = UnpackVec(pick);
    // (the polygon's depth where the pixel took one of the polygon's own moves)
    const uvec2 sm = texelFetch(uScene, p, 0).rg;
    // (a pixel that took no polygon's move: still, the HUD over the scene, in front of it; moving
    // another way, the ground behind a see-through edge, behind every surface)
    uint depth = v == ivec2(0) ? 0u : 0x7FFFu;
    if ((sm.r & 0x10000u) != 0u && UnpackVec(sm.r) == v)
        depth = sm.r >> 17;
    else if ((sm.g & 0x10000u) != 0u && UnpackVec(sm.g) == v)
        depth = sm.g >> 17;
    const uint me = (depth << 16) | uint(p.y * kNatW + p.x);
    const int phases[2] = int[](St.Phase1[k], St.Phase2[k]);
    for (int i = 0; i < 2; i++)
    {
        const int ph = phases[i];
        if (ph <= 0 || ph >= 1024 || (i == 1 && (uFlags & 4) == 0))
            continue;
        // (where this pixel is at the moment: its move undone by the part of the way left)
        const vec2 back = vec2(v) * (1.0 - float(ph) / 1024.0);
        const ivec2 at = p - ivec2(floor(back + 0.5));
        if (at.x < 0 || at.y < 0 || at.x >= kNatW || at.y >= kNatH)
            continue;
        imageAtomicMin(uSplat, ivec3(at, k * 2 + i), me);
    }
}
