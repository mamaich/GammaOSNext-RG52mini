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

// DS games kept in .zip and .7z archives.
//
// melonds-nano maps a ROM file instead of reading it (NDSCart::MapROMFile): the pages
// come in from storage as the game reads them and can be dropped again, so even a
// 512 MB game costs little memory. An archive cannot be mapped like that, so its game
// is unpacked once into a file of the private root, and that file is mapped exactly
// like a plain .nds. The unpack streams (ArchiveRead.h): the game is never held in
// memory, only the decoder's window and a read buffer.
//
// The unpacked games are a cache, <private root>/rom_cache:
//   <key>.nds   the game
//   <key>.txt   what it was unpacked from: the archive's path, size and modification
//               time (to the nanosecond) and the file inside; the key is a hash of
//               the first three, so another archive or a changed one never matches.
//               Its modification time is the game's last start (the order of eviction).
// A game is written as <key>.nds.part, synced, renamed into place, then its record
// the same way; leftovers of an unpack that did not finish are removed at the next.
// The cache holds at most kMaxGames games and at most kBudgetBytes, or a tenth of the
// file system when that is less (/data is shared with everything else), the games not
// started for the longest going first. A game larger than that budget still gets in,
// alone. Every unpack also leaves the free space Android itself wants
// (min(5 % of the file system, 512 MB), its low storage line) untouched: when even an
// empty cache would not leave it, nothing is removed and the unpack is refused.
//
// The game's files (saves, save states, the per-game override, cheats) are named after
// the archive (UserDirs::RomBase() of the archive's path), so a zipped game and the
// same game unpacked by hand share them.
//
// Thread safety: Cached() and Unpack() may run on any thread; two processes are kept
// apart by a lock file in the cache folder. Progress is read from another thread.

#ifndef MELONDS_NANO_ROMARCHIVE_H
#define MELONDS_NANO_ROMARCHIVE_H

#include <stdint.h>

#include <atomic>
#include <string>
#include <vector>

namespace MelonNano
{
namespace RomArchive
{

constexpr int kMaxGames = 8;
constexpr uint64_t kBudgetBytes = 2ull << 30;          // 2 GiB, four of the largest DS games
constexpr uint64_t kReserveMaxBytes = 512ull << 20;    // Android's low storage line, at most

// How an unpack ended.
enum class Status : uint8_t
{
    Ok,
    Damaged,        // the directory or the data is broken, or the game fails its checksum
    NoRom,          // no DS ROM (.nds, .dsi, .srl, .ids, .app, or a DSiWare download) in the archive
    Unsupported,    // packed with a method this reader does not have
    Encrypted,      // password protected
    NoSpace,        // too little free space for the unpacked game
    ReadError,      // the archive could not be read (a card pulled out, an I/O error)
    WriteError,     // the unpacked game could not be written
    Cancelled,      // the run was asked to stop while it unpacked
};

// Shared with the thread that shows the unpack.
struct Progress
{
    std::atomic<uint64_t> Done {0};     // bytes of the game written
    std::atomic<uint64_t> Total {0};    // the game's size, known once the directory is read
    std::atomic<bool> Cancel {false};   // set it to stop the unpack (it ends Cancelled)
};

struct Result
{
    Status Code = Status::Ok;
    std::string RomPath;    // the unpacked game, ready to map (Ok only)
    std::string Entry;      // the file inside the archive
    std::string Detail;     // what went wrong, in one line (not Ok)
    uint64_t Bytes = 0;     // the game's size
    double Ms = 0;          // the unpack's time, directory to the synced file
    bool Ok() const { return Code == Status::Ok; }
};

// The path names a .zip or a .7z (by its extension, any case).
bool IsArchive(const std::string& path);
// The cache folder under the private root.
std::string CacheDir(const std::string& privateRoot);

// The unpacked game of this archive when the cache has it ("" otherwise), its last
// start brought up to now. Cheap (a stat, a small file read): call it before anything
// slow, and Unpack() only when it comes back empty.
std::string Cached(const std::string& archive, const std::string& cacheDir);

// A session that reads its archive from the Quick Resume copy (ResumeRomCopy.h): the file
// at `copy` is, byte for byte, the archive called `name` that had this size and time on
// its card. The game the cache unpacked from the card's file then serves the copy as
// well, so a resume does not unpack it a second time. Set once, on the main thread,
// before the first Cached().
void SetStandIn(const std::string& copy, const std::string& name, uint64_t size, int64_t mtimeSec);
// main, between two runs in this process (DualStart.h): no copy stands in until set again
void ClearStandIn();

// Unpacks the archive's DS ROM into the cache, making room first, and returns where it
// is. Slow (seconds to a minute for a large 7z): run it away from the thread that
// draws. Every outcome is logged ("rom: ...").
Result Unpack(const std::string& archive, const std::string& cacheDir, Progress& progress);

// The title metadata unpacked with a DSiWare download's game (tmd.N next to its
// content, see PickRom), "" when the game has none. unpackedGame: Cached()'s or
// Unpack()'s path.
std::string TmdOf(const std::string& unpackedGame);

// The first `want` bytes of the archive's game (its header), and the title metadata
// when there is one, before the game is unpacked: the console it runs on is chosen
// before the unpack screen can be shown. Decodes at most the decoder's first step
// (a few MB); a game behind other files of a solid 7z block may not be reached, and
// then it is false. Logged ("rom: ...").
bool Peek(const std::string& archive, const std::string& cacheDir, std::vector<uint8_t>& head, size_t want,
          std::vector<uint8_t>* tmd);

// The screen's line for a failure ("The archive is damaged").
const char* Headline(Status s);

// ---- the rules, on their own for the host test ----

// Which file is the game: of the DS ROMs (by extension, .nds .dsi .srl .ids .app;
// macOS resource forks and files too small to hold a header left out) the one named
// like the archive (case ignored), else the largest, the first of equals. With none,
// a DSiWare download in Nintendo's layout: the largest file named by eight hex digits
// with no extension ("00000001") when a "tmd" or "tmd.<n>" sits in the archive too.
// -1 when there is none. *why says which rule.
int PickRom(const std::vector<std::string>& names, const std::vector<uint64_t>& sizes,
            const std::string& archiveBase, std::string* why);

struct CacheItem
{
    std::string Key;
    uint64_t Bytes = 0;
    int64_t LastUse = 0;    // seconds
};
struct RoomPlan
{
    std::vector<std::string> Evict;     // keys, the oldest first
    bool Fits = false;                  // false: nothing is to be removed, the game does not fit
    uint64_t Reserve = 0;               // the free space kept for the system
    uint64_t Budget = 0;                // the cache's size limit used
};
// What to remove so a game of `need` bytes fits (see the top of this file).
RoomPlan PlanRoom(std::vector<CacheItem> items, uint64_t need, uint64_t fsTotal, uint64_t fsFree);

}
}

#endif // MELONDS_NANO_ROMARCHIVE_H
