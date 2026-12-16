/*
    Copyright 2026 TheGammaSqueeze

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonds-nano is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonds-nano. If not, see http://www.gnu.org/licenses/.
*/

// The screen a DSi only game starts on when the player's DSi system files are not
// all there (DsiMode.h): in the in-game menu's look, the top panel lists each file
// the game needs as found or missing, the bottom one names the folder the way a file
// manager shows it ("Internal storage > RetroArch > system") and the two actions:
//   A          Check again: the folder is scanned again, the game starts once
//              everything is there (no relaunch)
//   B, Back    back to the home
// A touch on a hint does the same. The folder is made when it is missing, so the
// player finds it.
//
// It runs before the console's first frame, on the panels the unpack screen uses,
// with an input thread of its own (the game's starts after it). Test hooks: the
// menu_nav prop's accept / cancel, the shot prop (<prefix>_top.ppm, _bottom.ppm),
// and MELONDS_NANO_BIOS_SHOT=<prefix>: a capture a second in.

#ifndef MELONDS_NANO_BIOSSCREEN_H
#define MELONDS_NANO_BIOSSCREEN_H

#include <atomic>
#include <functional>
#include <string>

#include "DsiMode.h"
#include "UnpackScreen.h"

namespace MelonNano
{
namespace BiosScreen
{

enum class Outcome
{
    Ready,      // every required file is there now (files holds the scan)
    Home,       // the player went back
    Stopped,    // the run was asked to end
};

// The first DSi start: the player's NAND dump copied into the working NAND
// (Dsi::WorkingNand) on a thread of its own while the screen shows the game's name, a
// bar with the megabytes copied and a line saying the dump itself is not changed. A few
// seconds on most devices, once. False with *why when the copy failed.
bool Prepare(const UnpackScreen::Panels& p, const std::string& title, const std::string& dump,
             const std::atomic<bool>& stop, std::string* why);

// DSiWare started through the DSi's system menu (DsiMode.h, MenuStart): this screen
// ("Starting <title>") stays on the panels while step() runs the console's frames
// unseen (the DSi's logo, its health and safety screen, the menu and its launch), as fast
// as they go. step() runs some frames and says whether the title runs now; the screen
// goes once it does (true), or when step() gives up or the run is asked to end (false).
bool Starting(const UnpackScreen::Panels& p, const std::string& title, const std::function<int()>& step,
              const std::atomic<bool>& stop);

// title: the game's name as the screen shows it. problem: why the files that are there
// could not be used the last time ("" none), shown until the next check
Outcome Run(const UnpackScreen::Panels& p, const Dsi::Title& t, const std::string& title, Dsi::Files& files,
            const std::string& problem, const std::atomic<bool>& stop);

}
}

#endif // MELONDS_NANO_BIOSSCREEN_H
