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

// The zip and 7z readers that take a DS ROM out of an archive (RomArchive.h is the
// part the frontend uses).
//
// Both read the archive's directory first, then stream one file of it into a target:
// a shared mapping of the file the game goes to. Nothing the size of the game is ever
// held in memory:
//   zip  stored, deflate (zlib), LZMA
//   7z   copy, LZMA, LZMA2, deflate, each optionally behind one branch filter (x86,
//        ARM, ARM Thumb, PowerPC, SPARC, Itanium) or a delta filter
// A decoder writes straight into the target when the file starts its packed stream and
// no filter sits in between (every zip, and a 7z holding one file per block). Otherwise
// (a file behind others in a solid 7z block, or a filter) the LZMA history is a ring the
// size of the dictionary, in a deleted scratch file next to the target when it is large,
// and the file's bytes are copied out of it. As the unpack goes, the part of the target
// the decoder no longer looks back at is pushed to storage and dropped from the page
// cache, so the cache holds the decoder's window and a few tens of MB, not the game.
//
// LZMA, LZMA2 and the filters come from the LZMA SDK (public domain) in AOSP's
// external/lzma, compiled where it lies (CMakeLists.txt). A build without it
// (MELONDS_NANO_HAVE_LZMA unset) reports those methods as not supported.
//
// Thread safety: a Reader is used by one thread at a time. The storage fault guard
// (MapGuard) is process wide and meant for one unpack at a time.

#ifndef MELONDS_NANO_ARCHIVEREAD_H
#define MELONDS_NANO_ARCHIVEREAD_H

#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "RomArchive.h"

namespace MelonNano
{
namespace Archive
{

using RomArchive::Status;

// Why something stopped (Code Ok: it did not).
struct Fail
{
    Status Code = Status::Ok;
    std::string Detail;     // one line for the log
    bool Failed() const { return Code != Status::Ok; }
};

// One file of an archive.
struct Entry
{
    std::string Name;       // as stored, folders included ("Game/Game.nds")
    uint64_t Size = 0;      // unpacked
    uint32_t Crc = 0;       // CRC-32 of the unpacked file, when HasCrc
    bool HasCrc = false;
    uint64_t Where = 0;     // zip: its local header's offset; 7z: its offset in its block's stream
    uint64_t Packed = 0;    // zip: its packed size
    uint32_t Block = 0;     // 7z: the block (folder) holding it
    uint16_t Method = 0;    // zip: the method number
    uint16_t Flags = 0;     // zip: the general purpose flags
};

// Where an entry's bytes go.
struct Target
{
    uint8_t* Base = nullptr;    // writable memory of Size bytes (a shared file mapping)
    uint64_t Size = 0;
    int Fd = -1;                // the file mapped at Base (-1: plain memory, nothing to flush)
    std::string ScratchDir;     // where a large LZMA ring may be put (a file deleted at once)
    std::atomic<uint64_t>* Done = nullptr;          // bytes written so far (may be null)
    const std::atomic<bool>* Cancel = nullptr;      // stop when set (may be null)
};

class Reader
{
public:
    virtual ~Reader() = default;
    // every file of the archive (folders and empty files left out), in archive order
    const std::vector<Entry>& Entries() const { return Files; }
    virtual const char* Format() const = 0;
    // how the entry is packed, for the log ("deflate", "LZMA2 + ARM")
    virtual std::string MethodOf(const Entry& e) const = 0;
    // why the entry cannot be unpacked (encrypted, a method this reader lacks);
    // nothing failed when it can. Cheap, before anything is written.
    virtual Fail Check(const Entry& e) const = 0;
    // space the unpack needs on the scratch folder's file system besides the target
    // (a large LZMA ring), so the free space check can count it
    virtual uint64_t ScratchBytes(const Entry& e) const = 0;
    // the entry into t (t.Size must be e.Size), its CRC checked when the archive has one
    virtual Fail Unpack(const Entry& e, Target& t) = 0;

protected:
    std::vector<Entry> Files;
};

// Reads the directory of the archive open as fd (fileSize bytes); zip or 7z by its
// first bytes, whatever its name says. Null with *why filled when it cannot.
std::unique_ptr<Reader> Open(int fd, uint64_t fileSize, Fail* why);

// While one lives, a fault on [base, base + len) that storage raises (SIGBUS: a block
// that could not be written or read back) does not end the process: a blank page goes
// over the address and MapFaulted() turns true; the unpack checks it and fails cleanly.
class MapGuard
{
public:
    MapGuard(void* base, size_t len);
    ~MapGuard();
    MapGuard(const MapGuard&) = delete;
    MapGuard& operator=(const MapGuard&) = delete;

private:
    int Slot = -1;
};
bool MapFaulted();

}
}

#endif // MELONDS_NANO_ARCHIVEREAD_H
