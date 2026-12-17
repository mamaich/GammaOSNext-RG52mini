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

// What the panels show while a game in an archive is unpacked for its first start
// (RomArchive.h): a large 7z takes tens of seconds on this CPU, and the home's launch
// effect is gone by then (the home has handed the panels over).
//
// The in-game menu's drawing layer (MenuGfx) draws it over black, in the pico look
// and the menu's colour: the game's name, a bar with the megabytes done and the time
// left on the top panel, a line on the bottom one, about 30 frames a second. The
// unpack runs on a thread of its own meanwhile. A failure stays up for a few seconds
// with what went wrong, then the run ends (a session goes back to the home). Without
// the menu's art the unpack runs all the same, with nothing new on the panels.
//
// The layer is made for this screen and released after it, so a run that never opens
// the menu still holds no menu memory. Its last frame goes into the last scanout
// image: the frame loop takes the lowest free one, so its first frames never draw
// into the image still on the panels.
//
// main() takes this in three calls in place of the two it makes for a plain ROM, and
// keeps its control flow as it was (its profile, pgo/, stays valid):
//   MapGame()    for NDSCart::MapROMFile(): a plain ROM, or the cached copy of an
//                archive's game, is mapped as before; an archive the cache does not
//                have yet gets a one byte stand-in and waits
//   Attach()     after VkPresent::WarmUp(): what the screen draws with
//   ParseGame()  for NDSCart::ParseROM(): unpacks the waiting archive with the screen
//                up, maps the result and parses it; null when the unpack failed (main
//                then ends the run as for a ROM it cannot parse)
//
// MELONDS_NANO_UNPACK_SHOT=<prefix>: the screen is also written as <prefix>_top.ppm
// and <prefix>_bottom.ppm a second after it comes up, and a failure's screen as
// <prefix>_failed_top.ppm and _bottom.ppm (tests).

#ifndef MELONDS_NANO_UNPACKSCREEN_H
#define MELONDS_NANO_UNPACKSCREEN_H

#include <atomic>
#include <memory>
#include <optional>
#include <string>

#include "NDSCart.h"
#include "RomArchive.h"
#include "VulkanSupport.h"

namespace melonDS { class VKRenderer; }

namespace MelonNano
{

class DrmScanout;
class VkPresent;

namespace UnpackScreen
{

struct Panels
{
    melonDS::Vulkan::Context* Ctx = nullptr;
    DrmScanout* Drm = nullptr;
    VkPresent* Present = nullptr;
    melonDS::VKRenderer* Vk = nullptr;
    bool Swapped = false;           // --swap-screens
    std::string MenuCacheDir;       // the menu's pipeline cache folder (the private root)
    int Colour = 0;                 // the menu colour setting (MenuStyle::Colours)
};

// Unpacks the archive into cacheDir with the screen up and returns how it went. title:
// the game's name as the screen shows it. stop: the run was asked to end (the unpack is
// stopped and comes back Cancelled).
RomArchive::Result Run(const std::string& archive, const std::string& cacheDir, const std::string& title,
                       const Panels& p, const std::atomic<bool>& stop);

// ---- main's three calls (see the top) ----
// path as given on the command line or by the home; the folders (UserDirs::Init) are set
melonDS::NDSCart::ROMBuffer MapGame(const std::string& path, melonDS::u32& len) noexcept;
// stop: set when the run is asked to end (the unpack then stops)
void Attach(melonDS::Vulkan::Context& ctx, DrmScanout& drm, VkPresent& present, melonDS::VKRenderer& vk,
            bool swapped, const std::atomic<bool>& stop) noexcept;
// main, between two runs in this process (DualStart.h): the run's panels and its stop flag are
// gone, nothing waits to be parsed
void StartOver() noexcept;
std::unique_ptr<melonDS::NDSCart::CartCommon> ParseGame(melonDS::NDSCart::ROMBuffer&& rom, melonDS::u32 len,
                                                        void* userdata,
                                                        std::optional<melonDS::NDSCart::NDSCartArgs>&& args);
// after ParseGame: the same game mapped again, for a second console in the process (a dual
// session, DualDs.h); the read marks and the card keep-awake stay with the first mapping
melonDS::NDSCart::ROMBuffer MapGameAgain(const std::string& path, melonDS::u32& len) noexcept;

}
}

#endif // MELONDS_NANO_UNPACKSCREEN_H
