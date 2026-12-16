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

#include "WirelessIdentity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include "NDS.h"
#include "NDSCart.h"
#include "Wifi.h"

namespace MelonNano::WirelessIdentity
{

namespace
{

using melonDS::u8;

constexpr int kAddrLen = 6;

// How much around a found address is compared with the save, and how much of it must be the
// same for the place to count as the game's copy of its save. A copy of the save matches all
// but a few bytes (the ones the game changed since it read its save); any other place that
// merely sits among zeros, as the wireless structures do, matched at most 102 of 134 in the
// states looked at.
constexpr int kBefore = 64, kAfter = 64 + kAddrLen;
constexpr int kSameForSave = 124;

std::vector<size_t> FindAll(const u8* mem, size_t len, const u8* addr)
{
    std::vector<size_t> at;
    if (!mem || len < (size_t)kAddrLen)
        return at;
    const u8* p = mem;
    const u8* end = mem + len;
    while ((p = (const u8*)memmem(p, end - p, addr, kAddrLen)) != nullptr)
    {
        at.push_back(p - mem);
        p++;
    }
    return at;
}

// the bytes around mem[at] that equal the bytes around save[s], for the best s
int BestSaveLikeness(const u8* mem, size_t len, size_t at, const u8* save, size_t saveLen,
                     const std::vector<size_t>& inSave)
{
    int best = 0;
    for (size_t s : inSave)
    {
        int same = 0;
        for (int k = -kBefore; k < kAfter; k++)
        {
            const long m = (long)at + k, v = (long)s + k;
            if (m >= 0 && v >= 0 && (size_t)m < len && (size_t)v < saveLen && mem[m] == save[v])
                same++;
        }
        if (same > best)
            best = same;
    }
    return best;
}

// The address put back in one memory; copies of the save are counted and left alone
void Replace(u8* mem, size_t len, const u8* from, const u8* to, const u8* save, size_t saveLen,
             const std::vector<size_t>& inSave, int& replaced, int& keptSave)
{
    for (size_t at : FindAll(mem, len, from))
    {
        if (!inSave.empty() && BestSaveLikeness(mem, len, at, save, saveLen, inSave) >= kSameForSave)
        {
            keptSave++;
            continue;
        }
        memcpy(mem + at, to, kAddrLen);
        replaced++;
    }
}

}

void KeepConsoleAddress(melonDS::NDS& nds)
{
    // (tests that compare runs from states taken by older builds, whose address was the same on
    // every console: MELONDS_NANO_STATE_ADDRESS=keep loads them exactly as they are)
    if (const char* keep = getenv("MELONDS_NANO_STATE_ADDRESS"); keep && !strcmp(keep, "keep"))
        return;
    u8 own[kAddrLen], held[kAddrLen];
    memcpy(own, nds.GetFirmware().GetHeader().MacAddr.data(), kAddrLen);
    memcpy(held, nds.Wifi.GetMAC(), kAddrLen);
    static const u8 kZero[kAddrLen] = {};
    if (!memcmp(held, kZero, kAddrLen) || !memcmp(held, own, kAddrLen) || !memcmp(own, kZero, kAddrLen))
        return;

    const u8* save = nds.NDSCartSlot.GetSaveMemory();
    const size_t saveLen = save ? nds.NDSCartSlot.GetSaveMemoryLength() : 0;
    const std::vector<size_t> inSave = FindAll(save, saveLen, held);

    int ram = 0, keptSave = 0;
    Replace(nds.MainRAM, (size_t)nds.MainRAMMask + 1, held, own, save, saveLen, inSave, ram, keptSave);
    const int chip = nds.Wifi.ReplaceAddress(held, own);

    fprintf(stderr,
            "savestate: the state was saved with the wireless address %02X:%02X:%02X:%02X:%02X:%02X, this console's "
            "own %02X:%02X:%02X:%02X:%02X:%02X put back (%d places in main RAM, %d in the wireless chip; %d copies of "
            "the game's save and %d in the cartridge's save left as they were)\n",
            held[0], held[1], held[2], held[3], held[4], held[5], own[0], own[1], own[2], own[3], own[4], own[5], ram,
            chip, keptSave, (int)inSave.size());
}

}
