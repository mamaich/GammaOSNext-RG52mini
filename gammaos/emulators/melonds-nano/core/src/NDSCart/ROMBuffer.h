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

#ifndef NDSCART_ROMBUFFER_H
#define NDSCART_ROMBUFFER_H

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "../types.h"

namespace melonDS::NDSCart
{

// A cart ROM is either a heap copy or a private mapping of the ROM file.
// The mapping is paged in from storage on demand, so a 512 MB ROM costs only
// the pages the game reads; writes (secure area encryption) stay private.
struct ROMDeleter
{
    size_t MapLen = 0;  // 0: heap (delete[]), otherwise the mapped length
    void operator()(u8* p) const noexcept;
};

using ROMBuffer = std::unique_ptr<u8[], ROMDeleter>;

ROMBuffer CopyToROMBuffer(const u8* data, u32 len) noexcept;
ROMBuffer ToROMBuffer(std::unique_ptr<u8[]>&& data) noexcept;

// Maps the ROM file at path, rounded up to a power of two with zero padding
// like PadToPowerOf2. Returns nullptr on failure; len gets the file size.
// The mapping becomes the one the card read marks, the read ahead and the card
// keep-awake follow; track = false leaves them with the one they have (the same
// game mapped again for a second console in the process).
ROMBuffer MapROMFile(const std::string& path, u32& len, bool track = true) noexcept;

// The card reads of a mapped ROM, remembered from one run to the next. A
// game that loads from the card reads the mapping a few hundred bytes per
// card command, scattered over its archives; pages that are not in the page
// cache (the first visit of a scene after a start, or dropped since under
// memory pressure) come from storage one page per fault, on the emulation
// thread: measured on the RG DS Plus, about 2 ms per fault and 10 to 15
// faults per frame while a scene loads, frames of 30 to 50 ms. Reading ahead
// of the card as it goes does not help (tried: the reads jump around, each
// jump is a read nothing could foresee, and it then waits behind the read
// ahead). What helps is knowing the places beforehand: every card read
// command marks its 64 KB piece of the ROM (ROMReadMark), the frontend
// stores the marked pieces when the game stops (ROMReadRecord) and hands
// them back at the next start (ROMReadAhead), where a helper thread reads
// them into the page cache while the game starts up. Nothing the emulated
// machine can see changes: the same bytes are read at the same emulated
// time, they are only in memory already.
struct ROMReadMarks
{
    static constexpr u32 kShift = 16;           // 64 KB pieces
    static constexpr u32 kPieces = 8192;        // 512 MB, the largest card
    const u8* Base = nullptr;                   // the mapped ROM (nullptr: none)
    u64 Bits[kPieces / 64] {};
};
extern ROMReadMarks ROMMarks;

// Frames the emulated machine ran (NDS::RunFrame): the card keep-awake (NDSCart.cpp,
// CardAwakeHelper) reads the card only while this moves, so a paused game (the menu),
// a sleeping console or an exited game lets the card power down as before
extern std::atomic<u32> ROMFramesRun;

// a card read command starts at addr of rom (its data may run on into the
// next piece)
inline void ROMReadMark(const u8* rom, u32 addr) noexcept
{
    if (rom != ROMMarks.Base || !rom)
        return;
    const u32 a = (addr >> ROMReadMarks::kShift) & (ROMReadMarks::kPieces - 1);
    const u32 b = ((addr + 0x3FFF) >> ROMReadMarks::kShift) & (ROMReadMarks::kPieces - 1);
    ROMMarks.Bits[a >> 6] |= 1ull << (a & 63);
    ROMMarks.Bits[b >> 6] |= 1ull << (b & 63);
}

// The pieces marked in this run as text (one "first last" pair of piece
// numbers per line, hexadecimal). The pieces of the record the run started
// from are kept as long as both together stay within 96 MB, so a short visit
// does not forget the places of the long one before it; beyond that the
// record starts again from this run alone.
std::string ROMReadRecord(const std::string& previous);
// Reads the pieces of a record into the page cache on a helper thread at low
// priority, 256 KB per request (a read of the game itself waits for one such
// request at most). MELONDS_ROM_AHEAD=0: not at all.
void ROMReadAhead(const std::string& record);

}

#endif
