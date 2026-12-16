/*
    GammaOS: pairing the polygons of two 3D scenes (the motion smoothing's moves and its scenes drawn
    between the frames)
*/

#ifndef GPU3D_SCENEPAIRS_H
#define GPU3D_SCENEPAIRS_H

#include <cstdint>
#include <vector>

#include "types.h"

namespace melonDS
{

// a polygon as the pairing sees it: its vertices on the screen (pixels), depth, texture
// coordinates (texels) and W, and its look (texture and attributes)
struct ScenePairPoly
{
    int N = 0;
    float X[10], Y[10], Z[10];
    float S[10], T[10];     // texture coordinates (texels)
    float W[10];            // the vertices' W (perspective: what is affine on the screen is s/w, t/w, 1/w)
    uint32_t Key = 0;
};

// how far a is from the earlier polygon b (pixels; 1e9: not the same polygon), and the earlier loop's start taken
// (*otherTex: the start taken has other texture coordinates, 24 of the pixels returned stand for that)
float ScenePairFit(const ScenePairPoly& a, const ScenePairPoly& b, int* rot, bool* otherTex = nullptr);
// which polygon of the earlier list each of this one's is (-1: none)
// (rots: for each pair the earlier loop's start that fits)
// (commonMove: also the pass that settles look-alikes by the scene's common move, for the scenes drawn between)
void PairScenePolys(const std::vector<ScenePairPoly>& now, const std::vector<ScenePairPoly>& then, std::vector<int>& out,
                    std::vector<uint8_t>& rots, bool commonMove, const std::vector<float>* thenMoves = nullptr,
                    std::vector<float>* nowMoves = nullptr);
// (thenMoves: each earlier polygon's move from the frame before it, two numbers a polygon, 1e6 where it had none;
// nowMoves: the same for this frame's polygons, for the next call)

}

#endif
