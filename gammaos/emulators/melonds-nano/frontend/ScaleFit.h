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

// The 3D scale against the memory of the device. The renderer's images grow
// with the square of the scale: 8x needs about four times what 4x needs,
// several hundred MB once every image a game can ask for is made, which a
// device with 1 GB of RAM does not have to spare. Graphics memory comes out
// of the same RAM and cannot be swapped, so a scale that does not fit is not
// tried: before the renderer is made, the most its images can take at once
// (Need()) is held against what the system has free, less a reserve, and a
// scale above 4x that does not fit is lowered to the highest one that does
// (never under 4x, the default, nor under the scale asked for when that is
// 4x or less). The frontend logs it and shows a notice.

#ifndef MELONDS_NANO_SCALEFIT_H
#define MELONDS_NANO_SCALEFIT_H

#include <stdint.h>

#include <functional>

namespace MelonNano
{
namespace ScaleFit
{

// the 3D scales the frontend offers
constexpr int kMinScale = 1, kMaxScale = 8, kDefaultScale = 4;

// MemAvailable and MemTotal from /proc/meminfo, in bytes (false: unreadable)
bool ReadMemInfo(uint64_t& available, uint64_t& total);

// The most the renderer's images take at once at a scale, in bytes, whatever
// the game does: the output and capture images, both capture sizes, the 2D
// and 3D buffers with their second set, the dynamic resolution's levels
// (dynres; the deep step's with deep), the kept full scale pictures, the
// in-game menu's frozen copy of the output and a savestate's read back of it
// (GPU and CPU copy); plus the part that does not grow with the scale
uint64_t RendererBytes(int scale, bool dynres, bool deep);

// the scanout images: slots of w x h RGBA8 (with the AFBC headers)
uint64_t ScanoutBytes(int slots, uint32_t w, uint32_t h);

// what is kept free for the rest of the system (from MemTotal)
uint64_t Reserve(uint64_t total);

struct Fit
{
    int Scale = 0;              // the scale to run at
    int Wanted = 0;             // the scale asked for
    uint64_t Need = 0;          // what Scale needs (bytes)
    uint64_t NeedWanted = 0;    // what Wanted would have needed
    uint64_t Budget = 0;        // MemAvailable less the reserve (0: not known)
    bool Known = false;         // /proc/meminfo was read
};

// The highest scale from `wanted` down to 4x whose need fits the budget;
// scanout(scale) gives the scanout images' bytes at a scale (they depend on
// whether the planes scale). A scale of 4x or less is always kept, as is
// everything when the memory cannot be read
// inUse: bytes the renderer and the scanout images hold now and give back
// before the new ones are made (a change of scale while the game runs)
Fit Choose(int wanted, bool dynres, bool deep, const std::function<uint64_t(int)>& scanout, uint64_t inUse = 0);

}
}

#endif // MELONDS_NANO_SCALEFIT_H
