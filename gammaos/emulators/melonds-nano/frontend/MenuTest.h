/*
    Copyright 2016-2026 melonDS team, GammaOS

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

// A check of the menu's drawing layer on the device, with no menu logic:
// MELONDS_NANO_MENU_TEST=<seconds> holds the game that long into the run and
// plays a fixed script over the frozen frame (the pico drawer opening with a
// known page of rows, the focus moving, a sub-page, slot thumbnails and a
// toast on the bottom panel, the drawer closing, the game going on), writing
// captures of both panels at fixed points when MELONDS_NANO_MENU_SHOT=<prefix>
// is set (<prefix>_<moment>_top.ppm / _bottom.ppm), then ends the run.
// Unset, nothing here runs.

#ifndef MELONDS_NANO_MENUTEST_H
#define MELONDS_NANO_MENUTEST_H

#include <stdint.h>

#include <string>

#include "MenuGfx.h"

namespace MelonNano
{

class MenuTest
{
public:
    // reads the switches; false: off
    bool Init(MenuGfx& gfx);
    bool On() const { return Active; }

    // before the frame's BeginFrame(): whether the menu opens with this frame
    // (it is shown then and the game is held from the next frame on)
    bool OpensNow(double runSeconds);
    // the game is held: the loop presents menu frames instead of emulating
    bool Holding() const { return Hold; }
    // one held frame: steps the script and fills the lists; false when the
    // script is over and the run is to end
    bool Frame(melonDS::VKRenderer& vk, int64_t nowUs);
    // a frame the game ran after the drawer closed; false once the run is to end
    bool AfterFrame(int64_t nowUs);

private:
    void Draw(melonDS::VKRenderer& vk);
    void Shot(const char* moment);

    MenuGfx* Gfx = nullptr;
    bool Active = false, Hold = false, Opened = false, Closed = false;
    double OpenAt = 0;
    std::string Prefix;
    int64_t T0 = 0, Last = 0, ClosedAt = 0;
    float T = 0;            // seconds since the opening
    // the pico menu's state, as IngameMenu keeps it
    float Show = 0, ShowTime = 0, PageT = 1, Hy = 0, Top = 0, ToastT = 99, NudgeT = 1;
    int Page = 0, From = 0, Dir = 1, Sel = 0, SelSub = 0;
    bool Closing = false;
    int Step = 0;
    MenuImage Thumbs[3] = {NoImage, NoImage, NoImage};
    // the held frames' pace (one per vblank when the menu frame is light enough)
    int Frames = 0, Slow = 0, Paced = 0;
    int SkipPace = 0;       // frames around a capture or a thumbnail read (they wait for the GPU) are not counted
    float SumMs = 0, MaxMs = 0;
};

}

#endif // MELONDS_NANO_MENUTEST_H
