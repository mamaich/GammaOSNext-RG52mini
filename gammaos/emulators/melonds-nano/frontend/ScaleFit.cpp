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

#include "ScaleFit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>

#include "GPU3D_Vulkan.h"

namespace MelonNano
{
namespace ScaleFit
{

namespace
{

constexpr uint64_t kMiB = 1024ull * 1024ull;

// bytes of each kind of image at 1x (multiply by the square of the image's
// own scale)
constexpr uint64_t kScreen = 256 * 192 * 4;     // one DS screen, RGBA8
constexpr uint64_t kOutputAt1x =
    2 * 2 * kScreen +                           // the renderer's output, two layers, front and back
    256 * 256 * 4 * 4 + 128 * 128 * 4 * 16 +    // the capture images, 256 wide (4 layers) and 128 wide (16)
    2 * 256 * 256 * 4 +                         // the copy of a capture bank, the rows kept for the display
    2 * kScreen +                               // the 2D engines' outputs
    2 * kScreen +                               // the kept full scale pictures (the exact read)
    3 * 2 * kScreen;                            // the menu's frozen copy, a savestate's read back (GPU and CPU)
// the 3D buffers of one level, with their second set for kept frames:
// colour, depth (D24S8), attributes, the one byte attribute ID and the
// W-buffer depth, twice
constexpr uint64_t kLevelAt1x = 2 * 256 * 192 * (4 + 4 + 4 + 1 + 4);
// what does not grow with the scale: the 1x capture layers and their
// readback copies, the texture cache's first images, the stream ring, the
// menu's art and panels, the scanout warm-up passes (measured on the Mali-G52
// at 1x, then a margin)
constexpr uint64_t kFixed = 64 * kMiB;

}

bool ReadMemInfo(uint64_t& available, uint64_t& total)
{
    available = total = 0;
    FILE* f = fopen("/proc/meminfo", "r");
    if (!f)
        return false;
    char line[128];
    bool haveAvail = false, haveTotal = false;
    while (fgets(line, sizeof(line), f))
    {
        unsigned long long kb = 0;
        if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1)
        {
            available = (uint64_t)kb * 1024;
            haveAvail = true;
        }
        else if (sscanf(line, "MemTotal: %llu kB", &kb) == 1)
        {
            total = (uint64_t)kb * 1024;
            haveTotal = true;
        }
    }
    fclose(f);
    return haveAvail && haveTotal;
}

uint64_t RendererBytes(int scale, bool dynres, bool deep)
{
    const uint64_t s = (uint64_t)std::max(scale, 1);
    uint64_t bytes = s * s * (kOutputAt1x + kLevelAt1x);
    // the dynamic resolution's levels under the full scale (VKRenderer3D's
    // chain: the lower scale from 3x on, the deep step's from 4x on)
    if (dynres && scale >= 3)
    {
        int level = melonDS::VKRenderer3D::DynChainNext(scale);
        bytes += (uint64_t)level * (uint64_t)level * kLevelAt1x;
        while (deep && scale >= 4 && level > 2)
        {
            level = melonDS::VKRenderer3D::DynChainNext(level);
            bytes += (uint64_t)level * (uint64_t)level * kLevelAt1x;
        }
    }
    // (the driver rounds images up to its tiles: a few per cent)
    return bytes + bytes / 32 + kFixed;
}

uint64_t ScanoutBytes(int slots, uint32_t w, uint32_t h)
{
    // AFBC: a 16 byte header per 16 x 16 block, the blocks at their
    // uncompressed size at most, as VkPresent allocates them
    const uint64_t blocks = ((uint64_t)(w + 15) / 16) * ((uint64_t)(h + 15) / 16);
    const uint64_t one = ((blocks * 16 + 4095) & ~4095ull) + blocks * 1024 + 65536;
    return (uint64_t)std::max(slots, 1) * one;
}

uint64_t Reserve(uint64_t total)
{
    return std::clamp<uint64_t>(total / 8, 128 * kMiB, 384 * kMiB);
}

Fit Choose(int wanted, bool dynres, bool deep, const std::function<uint64_t(int)>& scanout, uint64_t inUse)
{
    Fit f;
    f.Wanted = wanted;
    f.Scale = wanted;
    f.Need = f.NeedWanted = RendererBytes(wanted, dynres, deep) + scanout(wanted);
    uint64_t available = 0, total = 0;
    f.Known = ReadMemInfo(available, total);
    if (!f.Known)
        return f;
    const uint64_t reserve = Reserve(total);
    available += inUse;
    f.Budget = available > reserve ? available - reserve : 0;
    // (4x and less as always; MELONDS_NANO_SCALEFIT=0, for measurements:
    // the scale asked for whatever the memory says)
    const char* env = getenv("MELONDS_NANO_SCALEFIT");
    if (wanted <= kDefaultScale || (env && env[0] == '0'))
        return f;
    for (int s = wanted; s > kDefaultScale; s--)
    {
        const uint64_t need = RendererBytes(s, dynres, deep) + scanout(s);
        if (need <= f.Budget)
        {
            f.Scale = s;
            f.Need = need;
            return f;
        }
    }
    f.Scale = kDefaultScale;
    f.Need = RendererBytes(kDefaultScale, dynres, deep) + scanout(kDefaultScale);
    return f;
}

}
}
