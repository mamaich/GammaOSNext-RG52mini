#version 450
// Motion smoothing: the plan of this frame's two pictures (one thread), from what the
// passes before counted.
//
// A picture every DS frame (Mode 0): the first refresh of the frame shows the picture
// halfway from the frame before (A) to this one (B), the second shows B. A game that
// draws a new picture every second frame (Mode 1, entered after 12 frames that took
// turns, new and repeated): the history keeps the last new picture and the two frames
// of each picture show it at a quarter, a half, three quarters and whole on the way.
// Two new pictures in a row leave Mode 1 at once. Each screen keeps its own rate.
//
// A screen whose misses or seams cover more than a small part of what changed shows A
// whole instead: never a picture that could be worse than the repeated frame.
//
// The first refresh of a frame never shows B itself once there is a history: a frame
// with next to nothing new, or one shown whole, shows A there (phase 0). So every new
// picture reaches the panel at the same point of its frame, a refresh after the first,
// whether its frame was smoothed or not: no picture lands a refresh early now and then.
#include "SmoothCommon.glsl"
layout(local_size_x = 1) in;

const int kEnterHalfRate = 8;

// a frame repeats when next to nothing of the screen differs from the frame before: a
// blinking cursor or a counter drawn every frame over a 3D scene drawn every second one
// does not make it new (a hundredth of the screen)
const uint kRepeatPixels = 491u;

void main()
{
    const bool start = St.HaveHist == 0u || (uFlags & 2) != 0;
    const bool second = (uFlags & 4) != 0;
    uint whole = 0u, global = 0u;
    bool anyHalf = false, anySmooth = false, anyWhole = false;
    for (int k = 0; k < 2; k++)
    {
        const uint ch = St.Changed[k];
        // (uFrame: the share of the changed pixels, per mille, that may miss: 15 by default)
        const bool missMany = St.Missed[k] * 1000u > ch * uint(uFrame) && St.Missed[k] > 48u;
        // (tests: uFlags bit 10, MELONDS_NANO_SMOOTH_SEAMS=0, no screen is shown whole for its seams)
        const bool seamMany = (uFlags & 1024) == 0 && St.Seams[k] * 1000u > ch * 30u && St.Seams[k] > 48u;
        // (MELONDS_NANO_SMOOTH_GLOBAL=1, uFlags bit 12, tests: a screen whose field breaks
        // up is drawn along its own vector instead, where that is a move; off by default:
        // it blends whatever moves another way, a HUD that changes, a sprite's pose)
        if (missMany || (seamMany && ((uFlags & 4096) == 0 || (St.Dominant[k] & 0xFFFFu) == 0u)))
            whole |= 1u << k;
        else if (seamMany)
            global |= 1u << k;
        // (uFlags bits 20-21, 22-23, per screen: 2 where the renderer found the screen's 3D scene the one of the frame
        // before in a game whose scenes take turns, new and the same again. The frame repeats then whatever the 2D
        // layers over it do: a title fading in over a flyover is new pixels every frame, and counted as a new
        // picture each time it put the screen at a picture a frame, the scene's every other frame an estimate
        // between two pictures of the same scene that shimmered all over)
        const bool sceneAgain = ((uint(uFlags) >> (20 + 2 * k)) & 3u) == 2u;
        const bool same = sceneAgain || St.Differ[k] <= kRepeatPixels;
        int p1 = 1024, p2 = 1024;
        uint keep = 1u;
        if (start)
        {
            // nothing to go from: B twice, as without the smoothing
            St.Mode[k] = 0u;
            St.Alternate[k] = 0u;
        }
        else if (St.Mode[k] == 0u)
        {
            // (taking turns: this frame and the one before differ in being new)
            if ((same ? 0u : 1u) != St.LastNew[k])
                St.Alternate[k]++;
            else
                St.Alternate[k] = 0u;
            // (the half rate only once the frontend draws the second refresh from the
            // second image)
            if (!same && St.Alternate[k] >= uint(kEnterHalfRate) && second)
            {
                St.Mode[k] = 1u;
                St.StatSwitches++;
                p1 = 256;
                p2 = 512;
                keep = 0u;
            }
            else
                p1 = same ? 0 : 512;
        }
        else if (!second)
        {
            // (the frontend stopped drawing from the second image: one a frame again)
            St.Mode[k] = 0u;
            St.Alternate[k] = 0u;
            St.StatSwitches++;
            p1 = same ? 0 : 512;
        }
        else
        {
            if (!same && St.LastNew[k] == 0u)
            {
                p1 = 256;
                p2 = 512;
                keep = 0u;
            }
            else if (same && St.LastNew[k] != 0u)
                p1 = 768;
            else if (!same)
            {
                // two new pictures in a row: back to one a frame (this frame halfway)
                St.Mode[k] = 0u;
                St.Alternate[k] = 0u;
                St.StatSwitches++;
                p1 = 512;
            }
            else
                p1 = 0;     // (repeated again: the history, which is B too)
        }
        St.LastNew[k] = same ? 0u : 1u;
        St.Phase1[k] = p1;
        // (no second image: the second refresh is the source itself)
        St.Phase2[k] = second ? p2 : 1024;
        St.Keep[k] = keep;
        anyHalf = anyHalf || St.Mode[k] == 1u;
        if (p1 > 0 && p1 < 1024)
        {
            if ((whole & (1u << k)) == 0u)
                anySmooth = true;
            else
                anyWhole = true;
        }
    }
    St.Whole1 = whole;
    St.Whole2 = whole;
    St.Global = global;
    St.HaveHist = 1u;
    St.StatFrames++;
    if (anySmooth)
        St.StatSmoothed++;
    if (anyWhole)
        St.StatWhole++;
    if (anyHalf)
        St.StatHalfRate++;
    for (int k = 0; k < 2; k++)
    {
        St.LastCounts[k * 3] = St.Changed[k];
        St.LastCounts[k * 3 + 1] = St.Missed[k];
        St.LastCounts[k * 3 + 2] = St.Seams[k];
        St.LastCounts[6 + k] = St.Differ[k];
        St.LastCounts[8 + k] = St.Mode[k] * 100u + min(St.Alternate[k], 99u);
    }
    // the counts start again for the next frame
    St.Changed[0] = St.Changed[1] = 0u;
    St.Missed[0] = St.Missed[1] = 0u;
    St.Seams[0] = St.Seams[1] = 0u;
    St.Differ[0] = St.Differ[1] = 0u;
}
