/*
    GammaOS: pairing the polygons of two 3D scenes (the motion smoothing's moves and its scenes drawn
    between the frames)
*/

#include "GPU3D_ScenePairs.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <unordered_map>

namespace melonDS
{

// How far polygon a is from the earlier polygon b, as the pairing counts it: the largest of their vertices'
// distances in pixels, the earlier loop taken from the start that fits best (the same polygon may come with its loop
// started at another vertex; *rot is that start). Two things tell a polygon from a look-alike beside it, another
// part of the same model with the same texture:
//  - its texture coordinates: a start whose coordinates are not the polygon's counts 24 pixels further (a sheet
//    of pictures stepped through changes them for every candidate alike, so the order among those stays);
//  - its shape: between two frames a polygon moves, it hardly changes shape. Where the vertices' moves differ from
//    their mean by more than 2 pixels and 15% of the polygon's size, it is another polygon: 1e9.
float ScenePairFit(const ScenePairPoly& a, const ScenePairPoly& b, int* rot, bool* otherTex);

// A pair made over the walk's head, by where a polygon should be: only the very polygon will do. The same texture
// coordinates corner for corner, and the same shape within a pixel and a half and a tenth of its size. Two faces of
// one thing share a texture and a middle, a vent's top and its body on a roof: by its middle alone the small face took
// the large one's earlier self and grew out of it in the pictures between (Black 2's flyover)
static bool SamePolygon(const ScenePairPoly& a, const ScenePairPoly& b, int& rot)
{
    // (first, cheaply: b has a corner with a's first corner's texture coordinates at all. A sea whose texture runs
    // has other coordinates on every polygon every frame; fitted in full against all its neighbours, each one, that
    // cost a Zelda scene its frame rate)
    {
        bool any = false;
        for (int w = 0; w < b.N && !any; w++)
            any = std::abs(a.S[0] - b.S[w]) <= 0.5f && std::abs(a.T[0] - b.T[w]) <= 0.5f;
        if (!any)
            return false;
    }

    bool other = false;
    if (ScenePairFit(a, b, &rot, &other) >= 1e9f || other)
        return false;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, mx = 0.0f, my = 0.0f;
    for (int v = 0; v < a.N; v++)
    {
        const int w = (v + rot) % a.N;
        x0 = std::min(x0, a.X[v]);
        x1 = std::max(x1, a.X[v]);
        y0 = std::min(y0, a.Y[v]);
        y1 = std::max(y1, a.Y[v]);
        mx += a.X[v] - b.X[w];
        my += a.Y[v] - b.Y[w];
    }
    mx /= (float)a.N;
    my /= (float)a.N;
    const float may = 1.5f + 0.1f * std::max(x1 - x0, y1 - y0);
    for (int v = 0; v < a.N; v++)
    {
        const int w = (v + rot) % a.N;
        if (std::abs(a.X[v] - b.X[w] - mx) > may || std::abs(a.Y[v] - b.Y[w] - my) > may)
            return false;
    }
    return true;
}

// (tests' count; one thread's when timed)
static long gFits = 0;
float ScenePairFit(const ScenePairPoly& a, const ScenePairPoly& b, int* rot, bool* otherTex)
{
    gFits++;
    bool other = false;
    float bend = -1.0f;     // (found when first needed)
    float best = 1e9f;
    int bestRot = 0;
    // one loop start of b measured against a: the cost, 1e9 when it cannot beat `limit` or the shape differs
    auto fit = [&](int r, bool sameTex, float limit)
    {
        float d = 0.0f, mx = 0.0f, my = 0.0f;
        const float most = limit - (sameTex ? 0.0f : 24.0f);
        for (int v = 0; v < a.N; v++)
        {
            const int w = v + r < a.N ? v + r : v + r - a.N;
            const float dx = a.X[v] - b.X[w], dy = a.Y[v] - b.Y[w];
            d = std::max(d, std::max(std::abs(dx), std::abs(dy)));
            if (d >= most)
                return 1e9f;
            mx += dx;
            my += dy;
        }
        if (bend < 0.0f)
        {
            float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
            for (int v = 0; v < a.N; v++)
            {
                x0 = std::min(x0, a.X[v]);
                x1 = std::max(x1, a.X[v]);
                y0 = std::min(y0, a.Y[v]);
                y1 = std::max(y1, a.Y[v]);
            }
            bend = 2.0f + 0.15f * std::max(x1 - x0, y1 - y0);
        }
        mx /= (float)a.N;
        my /= (float)a.N;
        // (and half of how far it moved: a polygon rushing at the camera changes shape as fast as it moves. Held
        // to the still limit, a race track's polygons found no pair at all, each one searched for far and wide,
        // and the pairing cost frames)
        const float give = bend + 0.5f * d;
        for (int v = 0; v < a.N; v++)
        {
            const int w = v + r < a.N ? v + r : v + r - a.N;
            if (std::abs(a.X[v] - b.X[w] - mx) > give || std::abs(a.Y[v] - b.Y[w] - my) > give)
                return 1e9f;
        }
        return d + (sameTex ? 0.0f : 24.0f);
    };
    // The loop start is the one whose corners lie nearest, by place alone. Texture coordinates do not say which corner
    // is which: a fan spinning on a roof has its coordinates go round its corners frame by frame, and matched by them
    // its corners crossed over, the polygon folding up and vanishing in the pictures between (Black 2's flyover).
    // They only count against the pair, 24 pixels, where at that start they are not the polygon's
    for (int r = 0; r < a.N; r++)
    {
        const float c = fit(r, true, std::min(best, 64.5f));
        if (c < best)
        {
            best = c;
            bestRot = r;
        }
    }
    if (best < 1e9f)
    {
        bool same = true;
        for (int v = 0; v < a.N && same; v++)
        {
            const int w = v + bestRot < a.N ? v + bestRot : v + bestRot - a.N;
            same = std::abs(a.S[v] - b.S[w]) <= 0.5f && std::abs(a.T[v] - b.T[w]) <= 0.5f;
        }
        if (!same)
        {
            other = true;
            best += 24.0f;
            if (best > 64.5f)
                best = 1e9f;
        }
    }
    if (otherTex)
        *otherTex = other;
    if (rot)
        *rot = bestRot;
    return best;
}

static void PairScenePolysWalk(const std::vector<ScenePairPoly>& now, const std::vector<ScenePairPoly>& then, std::vector<int>& out)
{
    out.assign(now.size(), -1);
    constexpr int kWindow = 8;
    std::vector<uint8_t> taken(then.size(), 0);
    // (the largest of the vertices' distances with the earlier polygon's vertices taken from the
    // place in its loop that fits best: the same polygon may come with its loop started at
    // another vertex)
    auto dist = [](const ScenePairPoly& a, const ScenePairPoly& b)
    {
        float best = 1e9f;
        // (the loop as it is first: within 16 pixels that is the polygon, no other start is tried)
        {
            float d = 0.0f;
            for (int v = 0; v < a.N; v++)
                d = std::max(d, std::max(std::abs(a.X[v] - b.X[v]), std::abs(a.Y[v] - b.Y[v])));
            if (d <= 16.0f)
                return d;
            best = d;
        }
        for (int r = 1; r < a.N; r++)
        {
            float d = 0.0f;
            for (int v = 0; v < a.N && d < best; v++)
            {
                const int w = (v + r) % a.N;
                d = std::max(d, std::max(std::abs(a.X[v] - b.X[w]), std::abs(a.Y[v] - b.Y[w])));
            }
            best = std::min(best, d);
        }
        return best;
    };
    int off = 0;
    std::vector<float> dists;
    std::unordered_map<u64, std::vector<int>> byKey;     // (made when a polygon needs it)
    const int nThen = (int)then.size();
    for (int i = 0; i < (int)now.size(); i++)
    {
        const ScenePairPoly& p = now[i];
        if (p.N < 3)
            continue;
        int b = -1;
        float bd = 1e9f, nd = 1e9f;
        const int c0 = std::max(0, i + off - kWindow), c1 = std::min(nThen - 1, i + off + kWindow);
        for (int c = c0; c <= c1; c++)
        {
            const ScenePairPoly& q = then[c];
            if (taken[c] || q.Key != p.Key || q.N != p.N)
                continue;
            const float d = dist(p, q);
            // (nearer, or as near and where the offset expects it)
            if (d < bd || (d == bd && c == i + off))
            {
                nd = std::min(nd, bd);
                bd = d;
                b = c;
            }
            else
                nd = std::min(nd, d);
        }
        // (nothing near within the window: the polygon may have moved in the list more than 8 places,
        // a game that sorts its polygons anew each frame; every polygon of its look is tried)
        if (b < 0 || bd > 12.0f)
        {
            // (by look and by where the first vertex is, in cells of 16 pixels: the 3 x 3 cells around
            // it, a partner within 16 pixels; made once, when a polygon first needs it)
            auto cellKey = [](const ScenePairPoly& q, int cx, int cy)
            {
                return ((u64)q.Key << 24) ^ ((u64)(q.N & 15) << 20) ^ ((u64)(cx & 0x3FF) << 10) ^ (u64)(cy & 0x3FF);
            };
            auto cellOf = [](float v) { return (int)floorf(v / 16.0f) + 64; };
            if (byKey.empty())
                for (int j = 0; j < nThen; j++)
                    if (then[j].N >= 3)
                        byKey[cellKey(then[j], cellOf(then[j].X[0]), cellOf(then[j].Y[0]))].push_back(j);
            b = -1;
            bd = nd = 1e9f;
            const int cx = cellOf(p.X[0]), cy = cellOf(p.Y[0]);
            int looked = 0;     // (48 at most: a crowd of one look, a character's model, costs no more)
            for (int dy = -1; dy <= 1 && looked < 48; dy++)
                for (int dx = -1; dx <= 1; dx++)
                {
                    const auto it = byKey.find(cellKey(p, cx + dx, cy + dy));
                    if (it == byKey.end())
                        continue;
                    for (int c : it->second)
                    {
                        if (taken[c] || then[c].Key != p.Key || then[c].N != p.N)
                            continue;
                        if (++looked > 48)
                            break;
                        const float d = dist(p, then[c]);
                        if (d < bd)
                        {
                            nd = std::min(nd, bd);
                            bd = d;
                            b = c;
                        }
                        else
                            nd = std::min(nd, d);
                    }
                }
        }
        if (b < 0 || bd > 64.0f || (nd < 1e9f && nd < bd + 2.0f && nd < bd * 1.5f))
            continue;
        out[i] = b;
        taken[b] = 1;
        off = b - i;
        dists.push_back(bd);
    }
    // (a pair much further apart than the scene's pairs are as a rule is a look-alike, another tree
    // of the same model a little way off, where the polygon's own earlier self is not in the list:
    // further than three times the median and 6 pixels, dropped)
    if (dists.size() >= 8)
    {
        std::vector<float> d = dists;
        std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
        const float limit = d[d.size() / 2] * 3.0f + 6.0f;
        for (int i = 0; i < (int)now.size(); i++)
            if (out[i] >= 0 && dist(now[i], then[out[i]]) > limit)
                out[i] = -1;
    }
}

// Which polygon of an earlier frame's list each polygon of this frame's is (-1: none). A game
// sends its polygons in about the same order every frame; where the camera turns, polygons
// come into the list and leave it, so the same polygon sits a few places further on or back.
// The two lists are walked together with that offset: each polygon looks at the earlier
// list's polygons within 8 places of where the offset puts it, takes the one with the same
// look (texture, attributes) and as many vertices whose vertices are nearest (the largest of
// their distances, within 64 pixels) when no other of them is about as near (a row of the same
// tile), and the offset follows what it took. Each earlier polygon is taken once at most
void PairScenePolys(const std::vector<ScenePairPoly>& now, const std::vector<ScenePairPoly>& then, std::vector<int>& out,
                    std::vector<uint8_t>& rots, bool commonMove, const std::vector<float>* thenMoves, std::vector<float>* nowMoves)
{
    // (tests, MELONDS_NANO_SMOOTH_PAIR_TIME=1: the parts' times and the fits made; MELONDS_NANO_SMOOTH_PAIR_OLD=1:
    // the walk alone, without the common move)
    static const bool timed = getenv("MELONDS_NANO_SMOOTH_PAIR_TIME") != nullptr;
    static const bool walkOnly = getenv("MELONDS_NANO_SMOOTH_PAIR_OLD") != nullptr;
    static double tPart[6] = {};
    static long tCalls = 0, tFits[6] = {};
    auto tNow = [] { return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    double t0 = timed ? tNow() : 0.0;
    long f0 = gFits;
    auto lap = [&](int part)
    {
        if (!timed)
            return;
        const double t1 = tNow();
        tPart[part] += t1 - t0;
        tFits[part] += gFits - f0;
        t0 = t1;
        f0 = gFits;
    };
    // the walk through the two lists, by nearness
    PairScenePolysWalk(now, then, out);
    const int nThen = (int)then.size();
    // (the earlier loop's start that lies nearest, for a pair the common move below does not settle)
    rots.assign(now.size(), 0);
    auto nearestStart = [](const ScenePairPoly& p, const ScenePairPoly& q)
    {
        float best = 1e9f;
        int at = 0;
        for (int r = 0; r < p.N; r++)
        {
            float d = 0.0f;
            for (int v = 0; v < p.N && d < best; v++)
            {
                const int w = v + r < p.N ? v + r : v + r - p.N;
                d = std::max(d, std::max(std::abs(p.X[v] - q.X[w]), std::abs(p.Y[v] - q.Y[w])));
            }
            if (d < best)
            {
                best = d;
                at = r;
            }
        }
        return at;
    };
    lap(0);
    // Each polygon goes on as it went. The pair of frames before gave every earlier polygon its move (thenMoves, two
    // numbers a polygon, 1e6 where it had no pair); between two frames a thing's move changes little. So the earlier
    // polygon of the same look that, moved on by its own move, lands where this polygon is, is this polygon, however
    // many look-alikes stand nearer: a wood of the same tree under a camera sweeping over it, where the nearest
    // earlier trunk is the neighbour's and the trees tore into each other. A pair the walk made that goes on as before
    // is kept; one that does not gives way to a candidate that does; one far off its move with no such candidate is
    // dropped (tests, MELONDS_NANO_SMOOTH_PAIR_KEEP=0: off)
    // (OFF unless MELONDS_NANO_SMOOTH_PAIR_KEEP=1: written against trees tearing, whose cause was another; it kept
    // nearly every pair as it was, mended nothing that was measured, and cost most of the passes' time, 0.7 ms a scene
    // in Zelda)
    static const bool keepOff = !(getenv("MELONDS_NANO_SMOOTH_PAIR_KEEP") && getenv("MELONDS_NANO_SMOOTH_PAIR_KEEP")[0] == '1');
    // (the earlier polygons sorted by look, and their middles: one index for all the passes below, made when the first
    // of them needs it. Each pass building a table of its own cost half a millisecond a scene, and a Zelda scene
    // already at the limit of its frame fell from 59 to 40)
    static thread_local std::vector<u64> tlKeys;
    static thread_local std::vector<int> tlNext, tlTable;
    static thread_local std::vector<float> tlMids;
    static thread_local std::vector<int> tlCand;
    std::vector<u64>& lookKeys = tlKeys;
    std::vector<int>& lookNext = tlNext;
    std::vector<int>& lookTable = tlTable;
    std::vector<float>& midAll = tlMids;
    std::vector<int>& cand = tlCand;
    bool looksMade = false;
    constexpr int kTableBits = 12;
    // (by look and by the 16 pixel cell its middle lies in)
    auto lookCell = [](u32 look, float x, float y)
    {
        const int cx = std::clamp((int)floorf(x / 16.0f) + 8, 0, 255), cy = std::clamp((int)floorf(y / 16.0f) + 8, 0, 255);
        return ((u64)look << 16) | ((u64)cx << 8) | (u64)cy;
    };
    auto slotOf = [](u64 key) { return (int)((key * 0x9E3779B97F4A7C15ull) >> (64 - kTableBits)); };
    // (a table of chains, made in one walk through the earlier list: sorting them cost as much as the passes saved)
    auto makeLooks = [&]
    {
        if (looksMade)
            return;
        looksMade = true;
        lookKeys.assign(then.size(), 0);
        lookNext.assign(then.size(), -1);
        lookTable.assign((size_t)1 << kTableBits, -1);
        midAll.assign(then.size() * 2, 0.0f);
        for (int j = nThen - 1; j >= 0; j--)
        {
            const ScenePairPoly& q = then[j];
            if (q.N < 3)
                continue;
            for (int v = 0; v < q.N; v++)
            {
                midAll[j * 2] += q.X[v];
                midAll[j * 2 + 1] += q.Y[v];
            }
            midAll[j * 2] /= (float)q.N;
            midAll[j * 2 + 1] /= (float)q.N;
            lookKeys[j] = lookCell(q.Key ^ ((u32)q.N << 28), midAll[j * 2], midAll[j * 2 + 1]);
            const int slot = slotOf(lookKeys[j]);
            lookNext[j] = lookTable[slot];
            lookTable[slot] = j;
        }
    };
    // the earlier polygons of one look whose middles lie in the 3 x 3 cells around a place (within 16 pixels of it
    // at least), into `cand`: a sea of one texture is hundreds of polygons, and each pass going through all of them
    // for every polygon was what the passes cost
    auto nearOf = [&](u32 look, float x, float y)
    {
        cand.clear();
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
            {
                const u64 key = lookCell(look, x + 16.0f * dx, y + 16.0f * dy);
                // (the clamp at the borders may name a cell twice: taken once)
                if ((dx != 0 && key == lookCell(look, x, y + 16.0f * dy)) || (dy != 0 && key == lookCell(look, x + 16.0f * dx, y)))
                    continue;
                for (int j = lookTable[slotOf(key)]; j >= 0; j = lookNext[j])
                    if (lookKeys[j] == key)
                        cand.push_back(j);
            }
    };
    if (!walkOnly && commonMove && !keepOff && thenMoves && thenMoves->size() == then.size() * 2)
    {
        const float* tm = thenMoves->data();
        makeLooks();
        const std::vector<float>& midT = midAll;
        std::vector<int> owner(then.size(), -1);
        for (int i = 0; i < (int)now.size(); i++)
            if (out[i] >= 0)
                owner[out[i]] = i;
        // how far polygon i is from where earlier polygon c would be now, and how much that may be
        auto offMove = [&](float px, float py, int c, float& may)
        {
            const float mx = tm[c * 2], my = tm[c * 2 + 1];
            may = 2.0f + 0.15f * std::max(std::abs(mx), std::abs(my));
            return std::max(std::abs(px - (midT[c * 2] + mx)), std::abs(py - (midT[c * 2 + 1] + my)));
        };
        std::vector<uint8_t> settled(now.size(), 0);
        long kKept = 0, kMoved = 0, kDropped = 0, kUnknown = 0;
        for (int round = 0; round < 2; round++)
            for (int i = 0; i < (int)now.size(); i++)
            {
                const ScenePairPoly& p = now[i];
                if (p.N < 3 || settled[i])
                    continue;
                float px = 0.0f, py = 0.0f;
                for (int v = 0; v < p.N; v++)
                {
                    px += p.X[v];
                    py += p.Y[v];
                }
                px /= (float)p.N;
                py /= (float)p.N;
                float may = 0.0f;
                const int cw = out[i];
                const bool known = cw >= 0 && tm[cw * 2] < 1e5f;
                const float offNow = known ? offMove(px, py, cw, may) : 1e9f;
                if (known && offNow <= may)
                {
                    kKept++;
                    settled[i] = 1;
                    continue;
                }
                nearOf(p.Key ^ ((u32)p.N << 28), px, py);
                int best = -1, bestRot = 0;
                float bestOff = 1e9f, next = 1e9f;
                    for (const int c : cand)
                    {
                        // (only one with a move from the frame before)
                        if (tm[c * 2] > 1e5f)
                            continue;
                        float m2;
                        const float o = offMove(px, py, c, m2);
                        if (o > m2)
                            continue;
                        const int ow = owner[c];
                        if (ow >= 0 && ow != i && settled[ow])
                            continue;
                        int r = 0;
                        if (!SamePolygon(p, then[c], r))
                            continue;
                        if (o < bestOff)
                        {
                            next = bestOff;
                            bestOff = o;
                            best = c;
                            bestRot = r;
                        }
                        else
                            next = std::min(next, o);
                    }
                // (two that fit about as well: left as the walk had it)
                if (best >= 0 && next < bestOff + 1.0f)
                    best = -1;
                if (best >= 0 && best != cw)
                {
                    if (cw >= 0)
                        owner[cw] = -1;
                    if (const int ow = owner[best]; ow >= 0)
                        out[ow] = -1;
                    out[i] = best;
                    owner[best] = i;
                    rots[i] = (uint8_t)bestRot;
                    settled[i] = 1;
                    kMoved++;
                }
                else if (best < 0 && known && offNow > 8.0f && offNow > may * 3.0f && round == 1)
                {
                    // (far off its move and nothing better: a look-alike, not the polygon)
                    owner[cw] = -1;
                    out[i] = -1;
                    kDropped++;
                }
                else if (round == 1 && !known)
                    kUnknown++;
            }
        if (timed)
        {
            static long calls = 0;
            if ((++calls % 30) == 0)
                fprintf(stderr, "pairs: going on as before: %ld kept, %ld paired anew, %ld dropped, %ld without a move before (%zu polygons)\n",
                        kKept, kMoved, kDropped, kUnknown, now.size());
        }
    }
    else if (timed && commonMove)
    {
        static long calls = 0;
        if ((++calls % 30) == 0)
            fprintf(stderr, "pairs: no moves from the pair before (%zu then, %zu numbers)\n", then.size(), thenMoves ? thenMoves->size() : 0);
    }
    lap(2);
    // (this frame's moves, for the next pairing)
    auto giveMoves = [&]
    {
        if (!nowMoves)
            return;
        nowMoves->assign(now.size() * 2, 1e6f);
        for (size_t i = 0; i < now.size(); i++)
        {
            if (out[i] < 0)
                continue;
            const ScenePairPoly& p = now[i];
            const ScenePairPoly& q = then[out[i]];
            if (p.N != q.N || p.N < 3)
                continue;
            float mx = 0.0f, my = 0.0f;
            for (int v = 0; v < p.N; v++)
            {
                const int w = (v + rots[i]) % p.N;
                mx += p.X[v] - q.X[w];
                my += p.Y[v] - q.Y[w];
            }
            (*nowMoves)[i * 2] = mx / (float)p.N;
            (*nowMoves)[i * 2 + 1] = my / (float)p.N;
        }
    };
    if (walkOnly || !commonMove)
    {
        for (size_t i = 0; i < now.size(); i++)
            if (out[i] >= 0)
                rots[i] = (uint8_t)nearestStart(now[i], then[out[i]]);
        giveMoves();
        return;
    }
    // The scene's common move settles what nearness cannot. A round thing is a ring of the same segment, the same
    // texture coordinates and shape a few pixels apart: when the scene moves about half that far, a segment is as
    // near its neighbour's earlier self as its own, and pairs with it; drawn between, the ring's parts then move
    // against each other (a bucket's sides, flickering). Most polygons of a scene move alike, the camera's move: the
    // median of the pairs' moves. A polygon whose pair moves otherwise, or that has none, takes the candidate of its
    // look whose move is the common one within 3/4 pixel, if there is one; a thing really moving on its own has no
    // such candidate and keeps its pair
    {
        auto moveOf = [](const ScenePairPoly& a, const ScenePairPoly& b, float& mx, float& my, int& r)
        {
            if (ScenePairFit(a, b, &r) >= 1e9f)
                return false;
            mx = my = 0.0f;
            for (int v = 0; v < a.N; v++)
            {
                const int w = (v + r) % a.N;
                mx += a.X[v] - b.X[w];
                my += a.Y[v] - b.Y[w];
            }
            mx /= (float)a.N;
            my /= (float)a.N;
            return true;
        };
        // (the move of a pair the walk made, the cheap way: the loops as they are where every corner is within 16
        // pixels, as the walk took them, else the start that lies nearest. The full fit for each of a thousand pairs
        // was half a millisecond a scene, and a Zelda scene at the limit of its frame fell from 59 to 50)
        auto walkMove = [&](const ScenePairPoly& a, const ScenePairPoly& b, float& mx, float& my, int& r)
        {
            float d = 0.0f;
            mx = my = 0.0f;
            for (int v = 0; v < a.N; v++)
            {
                const float dx = a.X[v] - b.X[v], dy = a.Y[v] - b.Y[v];
                d = std::max(d, std::max(std::abs(dx), std::abs(dy)));
                mx += dx;
                my += dy;
            }
            r = 0;
            if (d > 16.0f)
            {
                r = nearestStart(a, b);
                mx = my = 0.0f;
                for (int v = 0; v < a.N; v++)
                {
                    const int w = (v + r) % a.N;
                    mx += a.X[v] - b.X[w];
                    my += a.Y[v] - b.Y[w];
                }
            }
            mx /= (float)a.N;
            my /= (float)a.N;
            return true;
        };
        std::vector<float> xs, ys;
        std::vector<float> mvx(now.size(), 0.0f), mvy(now.size(), 0.0f);
        for (int i = 0; i < (int)now.size(); i++)
            if (out[i] < 0)
                continue;
            else if (int r = 0; !walkMove(now[i], then[out[i]], mvx[i], mvy[i], r))
            {
                // (a pair the fit refuses, its shape changed or its texture coordinates: kept as the walk made it,
                // and counted as not moving the common way)
                rots[i] = (uint8_t)nearestStart(now[i], then[out[i]]);
                mvx[i] = mvy[i] = 1e6f;
            }
            else
            {
                rots[i] = (uint8_t)r;
                xs.push_back(mvx[i]);
                ys.push_back(mvy[i]);
            }
        if (xs.size() >= 16)
        {
            std::nth_element(xs.begin(), xs.begin() + xs.size() / 2, xs.end());
            std::nth_element(ys.begin(), ys.begin() + ys.size() / 2, ys.end());
            const float cx = xs[xs.size() / 2], cy = ys[ys.size() / 2];
            auto common = [&](float mx, float my) { return std::abs(mx - cx) <= 0.75f && std::abs(my - cy) <= 0.75f; };
            // (only where the common move is the scene's: seven in ten of the pairs have it)
            size_t agree = 0;
            for (int i = 0; i < (int)now.size(); i++)
                agree += out[i] >= 0 && common(mvx[i], mvy[i]);
            if (agree * 10 > xs.size() * 7)
            {
                const std::vector<float>& thenMid = midAll;
                std::vector<int> owner(then.size(), -1);
                for (int i = 0; i < (int)now.size(); i++)
                    if (out[i] >= 0)
                        owner[out[i]] = i;
                long budget = 0;
                for (int round = 0; round < 2; round++)
                    for (int i = 0; i < (int)now.size(); i++)
                    {
                        const ScenePairPoly& p = now[i];
                        if (p.N < 3 || (out[i] >= 0 && common(mvx[i], mvy[i])))
                            continue;
                        makeLooks();
                        float pmx = 0.0f, pmy = 0.0f;
                        for (int v = 0; v < p.N; v++)
                        {
                            pmx += p.X[v];
                            pmy += p.Y[v];
                        }
                        pmx /= (float)p.N;
                        pmy /= (float)p.N;
                        nearOf(p.Key ^ ((u32)p.N << 28), pmx - cx, pmy - cy);
                        if (cand.empty())
                            continue;
                        int best = -1;
                        float bestOff = 1e9f, bx = 0.0f, by = 0.0f;
                        int tried = 0, bestRot = 0, rotNow = 0;
                        for (const int c : cand)
                        {
                            // (near where the common move puts it: the first vertices within 24 pixels)
                            // (its middle where the common move puts this polygon's, within a pixel and a half:
                            // the few that can be it, so hardly a fit is made in vain)
                            if (std::abs(pmx - cx - thenMid[c * 2]) > 1.5f || std::abs(pmy - cy - thenMid[c * 2 + 1]) > 1.5f)
                                continue;
                            // (a bounded search: 24 candidates a polygon, and no more in all than four a polygon of
                            // the scene. A scene with no common move, a race track rushing by, cost frames here)
                            if (++tried > 24 || ++budget > (long)now.size() * 4)
                                break;
                            // (free, or held by a polygon whose own move is not the common one)
                            const int o = owner[c];
                            if (o >= 0 && o != i && common(mvx[o], mvy[o]))
                                continue;
                            // (the very polygon first, which most candidates fail at their first corner; then its
                            // move by the loop start that gave)
                            float mx = 0.0f, my = 0.0f;
                            int r = 0;
                            if (!SamePolygon(p, then[c], r))
                                continue;
                            for (int v = 0; v < p.N; v++)
                            {
                                const int w = (v + r) % p.N;
                                mx += p.X[v] - then[c].X[w];
                                my += p.Y[v] - then[c].Y[w];
                            }
                            mx /= (float)p.N;
                            my /= (float)p.N;
                            if (!common(mx, my))
                                continue;
                            bestRot = r;
                            const float offBy = std::max(std::abs(mx - cx), std::abs(my - cy));
                            if (offBy < bestOff)
                            {
                                rotNow = bestRot;
                                bestOff = offBy;
                                best = c;
                                bx = mx;
                                by = my;
                            }
                        }
                        if (best < 0 || best == out[i])
                            continue;
                        if (out[i] >= 0)
                            owner[out[i]] = -1;
                        if (const int o = owner[best]; o >= 0)
                            out[o] = -1;
                        out[i] = best;
                        rots[i] = (uint8_t)rotNow;
                        owner[best] = i;
                        mvx[i] = bx;
                        mvy[i] = by;
                    }
            }
        }
    }
    lap(3);
    // The same by the polygons around it in the list, where the scene has no one move: a camera flying over a
    // landscape moves every thing its own way, yet a thing's polygons come together in the list and move together.
    // A polygon whose pair moves otherwise than its 32 neighbours in the list do (their median, where six in ten of
    // them agree), or that has none, takes the candidate of its look that moves their way: a lamp's globe and a
    // bin's side, rings of one segment, flickered where a segment had paired with its neighbour's earlier self
    // (tests, MELONDS_NANO_SMOOTH_PAIR_NEAR=0: off)
    {
        // (tests, MELONDS_NANO_SMOOTH_PAIR_NEAR=0: off. It was off for a night, for the time it cost a game with 3D on
        // both screens, which no longer runs these passes: in a room scrolling under a walk it left 14 polygons a scene
        // without a pair where it leaves 4, the pieces of a rug's pattern each moved by guess, lines opening between
        // them for the pictures between)
        static const bool nearOff = getenv("MELONDS_NANO_SMOOTH_PAIR_NEAR") && getenv("MELONDS_NANO_SMOOTH_PAIR_NEAR")[0] == '0';
        const int n = (int)now.size();
        std::vector<float> mx(n, 1e6f), my(n, 1e6f);
        int fitted = 0;
        for (int i = 0; i < n && !nearOff; i++)
        {
            if (out[i] < 0)
                continue;
            const ScenePairPoly& p = now[i];
            const ScenePairPoly& q = then[out[i]];
            if (p.N != q.N || p.N < 3)
                continue;
            float ax = 0.0f, ay = 0.0f;
            for (int v = 0; v < p.N; v++)
            {
                const int w = (v + rots[i]) % p.N;
                ax += p.X[v] - q.X[w];
                ay += p.Y[v] - q.Y[w];
            }
            mx[i] = ax / (float)p.N;
            my[i] = ay / (float)p.N;
            fitted++;
        }
        if (fitted >= 16)
        {
            std::unordered_map<u32, std::vector<int>> look;
            std::vector<float> midT;
            std::vector<int> owner(then.size(), -1);
            for (int i = 0; i < n; i++)
                if (out[i] >= 0)
                    owner[out[i]] = i;
            constexpr int kNear = 16;
            float wx[2 * kNear + 1], wy[2 * kNear + 1];
            long budget = 0;
            // (the neighbours' move for polygon i: false where too few have a pair or they do not agree)
            auto around = [&](int i, float& cx, float& cy)
            {
                int k = 0;
                for (int j = std::max(0, i - kNear); j <= std::min(n - 1, i + kNear); j++)
                    if (j != i && mx[j] < 1e5f)
                    {
                        wx[k] = mx[j];
                        wy[k] = my[j];
                        k++;
                    }
                if (k < 8)
                    return false;
                std::nth_element(wx, wx + k / 2, wx + k);
                std::nth_element(wy, wy + k / 2, wy + k);
                cx = wx[k / 2];
                cy = wy[k / 2];
                int agree = 0;
                for (int j = std::max(0, i - kNear); j <= std::min(n - 1, i + kNear); j++)
                    agree += j != i && mx[j] < 1e5f && std::abs(mx[j] - cx) <= 0.75f && std::abs(my[j] - cy) <= 0.75f;
                return agree * 10 >= k * 6;
            };
            for (int i = 0; i < n; i++)
            {
                const ScenePairPoly& p = now[i];
                if (p.N < 3)
                    continue;
                float cx, cy;
                if (!around(i, cx, cy))
                    continue;
                if (mx[i] < 1e5f && std::abs(mx[i] - cx) <= 0.75f && std::abs(my[i] - cy) <= 0.75f)
                    continue;
                if (look.empty())
                {
                    midT.assign(then.size() * 2, 0.0f);
                    for (int j = 0; j < nThen; j++)
                        if (then[j].N >= 3)
                        {
                            look[then[j].Key ^ ((u32)then[j].N << 28)].push_back(j);
                            for (int v = 0; v < then[j].N; v++)
                            {
                                midT[j * 2] += then[j].X[v];
                                midT[j * 2 + 1] += then[j].Y[v];
                            }
                            midT[j * 2] /= (float)then[j].N;
                            midT[j * 2 + 1] /= (float)then[j].N;
                        }
                }
                const auto it = look.find(p.Key ^ ((u32)p.N << 28));
                if (it == look.end())
                    continue;
                float px = 0.0f, py = 0.0f;
                for (int v = 0; v < p.N; v++)
                {
                    px += p.X[v];
                    py += p.Y[v];
                }
                px /= (float)p.N;
                py /= (float)p.N;
                int best = -1, bestRot = 0;
                float bestOff = 1e9f;
                for (int c : it->second)
                {
                    const float o = std::max(std::abs(px - cx - midT[c * 2]), std::abs(py - cy - midT[c * 2 + 1]));
                    if (o > 1.0f || o >= bestOff)
                        continue;
                    // (free, or held by a polygon that does not move its own neighbours' way either)
                    if (const int ow = owner[c]; ow >= 0 && ow != i)
                    {
                        float ox, oy;
                        if (!around(ow, ox, oy) || (std::abs(mx[ow] - ox) <= 0.75f && std::abs(my[ow] - oy) <= 0.75f))
                            continue;
                    }
                    if (++budget > (long)n * 2)
                        break;
                    int r = 0;
                    if (!SamePolygon(p, then[c], r))
                        continue;
                    bestOff = o;
                    best = c;
                    bestRot = r;
                }
                if (best < 0 || best == out[i])
                    continue;
                if (out[i] >= 0)
                    owner[out[i]] = -1;
                if (const int ow = owner[best]; ow >= 0)
                {
                    out[ow] = -1;
                    mx[ow] = my[ow] = 1e6f;
                }
                out[i] = best;
                owner[best] = i;
                rots[i] = (uint8_t)bestRot;
                mx[i] = px - midT[best * 2];
                my[i] = py - midT[best * 2 + 1];
            }
        }
    }
    lap(1);
    // Two small faces side by side taken for each other: a lamp's globe is rows of little quads with the same texture,
    // three pixels apart, and where the scene moves two pixels the walk gives a row its neighbour's earlier self. The
    // texture coordinates tell: a pair whose corners inside the screen have other coordinates, while an earlier
    // polygon of its look within 8 pixels has the very same ones and the same shape, takes that one (a figure
    // stepping through its sheet of pictures has no such other and keeps its pair). The globe showed a sliver across
    // it for a picture now and then (Black 2's flyover) (tests, MELONDS_NANO_SMOOTH_PAIR_TEX=0: off)
    {
        static const bool texOff = getenv("MELONDS_NANO_SMOOTH_PAIR_TEX") && getenv("MELONDS_NANO_SMOOTH_PAIR_TEX")[0] == '0';
        auto inside = [](float x, float y) { return x > 0.01f && x < 255.0f && y > 0.01f && y < 191.0f; };
        auto otherTex = [&](int i)
        {
            const ScenePairPoly& p = now[i];
            const ScenePairPoly& q = then[out[i]];
            if (p.N != q.N || p.N < 3)
                return false;
            for (int v = 0; v < p.N; v++)
            {
                const int w = (v + rots[i]) % p.N;
                if (inside(p.X[v], p.Y[v]) && inside(q.X[w], q.Y[w]) && (std::abs(p.S[v] - q.S[w]) > 1.0f || std::abs(p.T[v] - q.T[w]) > 1.0f))
                    return true;
            }
            return false;
        };
        const std::vector<float>& midT = midAll;
        std::vector<int> owner;
        for (int round = 0; round < 2 && !texOff; round++)
            for (int i = 0; i < (int)now.size(); i++)
            {
                if (out[i] < 0 || !otherTex(i))
                    continue;
                const ScenePairPoly& p = now[i];
                if (owner.empty())
                {
                    makeLooks();
                    owner.assign(then.size(), -1);
                    for (int j = 0; j < (int)now.size(); j++)
                        if (out[j] >= 0)
                            owner[out[j]] = j;
                }
                float px = 0.0f, py = 0.0f;
                for (int v = 0; v < p.N; v++)
                {
                    px += p.X[v];
                    py += p.Y[v];
                }
                px /= (float)p.N;
                py /= (float)p.N;
                nearOf(p.Key ^ ((u32)p.N << 28), px, py);
                if (cand.empty())
                    continue;
                int best = -1, bestRot = 0;
                float bestOff = 8.0f;
                for (const int c : cand)
                {
                    if (c == out[i])
                        continue;
                    const float o = std::max(std::abs(px - midT[c * 2]), std::abs(py - midT[c * 2 + 1]));
                    if (o >= bestOff)
                        continue;
                    // (free, or held by a polygon whose own coordinates are not that one's either)
                    if (const int ow = owner[c]; ow >= 0 && ow != i && !otherTex(ow))
                        continue;
                    int r = 0;
                    if (!SamePolygon(p, then[c], r))
                        continue;
                    bestOff = o;
                    best = c;
                    bestRot = r;
                }
                if (best < 0)
                    continue;
                owner[out[i]] = -1;
                if (const int ow = owner[best]; ow >= 0)
                    out[ow] = -1;
                out[i] = best;
                owner[best] = i;
                rots[i] = (uint8_t)bestRot;
            }
    }
    lap(4);
    // Last, a pair that cannot be one polygon is undone: a corner inside the screen with other texture coordinates AND
    // its shape changed by more than a pixel and a half. A polygon the screen's edge cuts keeps the coordinates of the
    // corners inside the screen; a figure stepping through its sheet of pictures keeps its shape; only two different
    // polygons differ in both. A handrail's two faces, the same texture one over the other and cut by the screen's top,
    // took each other's earlier selves where the cut gave them other numbers of corners, and the rail showed as a
    // plank for a moment (Black 2's flyover). Without a pair the polygon moves with those around it
    // (tests, MELONDS_NANO_SMOOTH_PAIR_UNDO=0: off)
    {
        static const bool undoOff = getenv("MELONDS_NANO_SMOOTH_PAIR_UNDO") && getenv("MELONDS_NANO_SMOOTH_PAIR_UNDO")[0] == '0';
        for (size_t i = 0; i < now.size() && !undoOff; i++)
        {
            if (out[i] < 0)
                continue;
            const ScenePairPoly& p = now[i];
            const ScenePairPoly& q = then[out[i]];
            if (p.N != q.N || p.N < 3)
                continue;
            // (only corners inside the screen in both frames count: one the screen's edge made has other coordinates
            // every frame as the cut moves along the polygon, a floor's under a camera flying over it. Counted, that
            // floor lost its pair every frame and was moved by guess, rough under the bin and the bench standing on it)
            auto inside = [](float x, float y) { return x > 0.01f && x < 255.0f && y > 0.01f && y < 191.0f; };
            int other = 0;
            float mx = 0.0f, my = 0.0f;
            for (int v = 0; v < p.N; v++)
            {
                const int w = (v + rots[i]) % p.N;
                other += inside(p.X[v], p.Y[v]) && inside(q.X[w], q.Y[w]) &&
                         (std::abs(p.S[v] - q.S[w]) > 1.0f || std::abs(p.T[v] - q.T[w]) > 1.0f);
                mx += p.X[v] - q.X[w];
                my += p.Y[v] - q.Y[w];
            }
            if (other == 0)
                continue;
            mx /= (float)p.N;
            my /= (float)p.N;
            float bent = 0.0f;
            for (int v = 0; v < p.N; v++)
            {
                const int w = (v + rots[i]) % p.N;
                bent = std::max(bent, std::max(std::abs(p.X[v] - q.X[w] - mx), std::abs(p.Y[v] - q.Y[w] - my)));
            }
            if (bent > 1.5f)
                out[i] = -1;
        }
    }
    giveMoves();
    lap(5);
    if (timed && (++tCalls % 120) == 0)
    {
        fprintf(stderr, "pairs: a call: walk %.0f | going on %.0f us %ld fits | common move %.0f us %ld fits | near %.0f | texture %.0f us %ld fits | undo and moves %.0f (%zu polygons)\n",
                tPart[0] / 120, tPart[2] / 120, tFits[2] / 120, tPart[3] / 120, tFits[3] / 120, tPart[1] / 120, tPart[4] / 120, tFits[4] / 120, tPart[5] / 120, now.size());
        for (int i = 0; i < 6; i++)
        {
            tPart[i] = 0.0;
            tFits[i] = 0;
        }
    }
}

}
