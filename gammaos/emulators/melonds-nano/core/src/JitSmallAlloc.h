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

#ifndef MELONDS_JITSMALLALLOC_H
#define MELONDS_JITSMALLALLOC_H

#include <stddef.h>
#include <new>

#include "types.h"

namespace melonDS
{

// Memory for the JIT's small bookkeeping objects (blocks, the lists of blocks
// in a code range). A game loading new code makes and drops them by the
// thousand in one frame, each through the general allocator before. Here a
// size is rounded up to 16 bytes, a dropped object goes on the list for its
// rounded size and the next object of that size takes it from there; new
// memory is cut from 64 KiB chunks one after the other. Chunks are kept for
// the life of the process (the lists hand their memory out again). Larger
// sizes go to the general allocator.
//
// The lists and the chunk being cut belong to the thread: each emulated
// console makes and drops these objects on the thread running it, and two
// consoles in one process (two threads) must never share a list, which has
// no lock. An object dropped on another thread than the one that made it
// just goes on that thread's list. When a thread ends, what is on its lists
// is not handed out again (a second console's thread, once per session).
class JitSmallAlloc
{
public:
    static constexpr size_t Granule = 16;
    static constexpr size_t MaxSize = 1024;

    static void* Allocate(size_t size)
    {
        if (size > MaxSize)
            return ::operator new(size);
        const size_t cls = ClassOf(size);
        if (FreeObject* free = Free[cls])
        {
            Free[cls] = free->Next;
            return free;
        }
        const size_t bytes = (cls + 1) * Granule;
        if ((size_t)(ChunkEnd - ChunkAt) < bytes)
        {
            ChunkAt = static_cast<u8*>(::operator new(ChunkSize));
            ChunkEnd = ChunkAt + ChunkSize;
        }
        void* mem = ChunkAt;
        ChunkAt += bytes;
        return mem;
    }

    // size is the one the memory was allocated with
    static void Release(void* mem, size_t size)
    {
        if (!mem)
            return;
        if (size > MaxSize)
        {
            ::operator delete(mem);
            return;
        }
        const size_t cls = ClassOf(size);
        FreeObject* free = static_cast<FreeObject*>(mem);
        free->Next = Free[cls];
        Free[cls] = free;
    }

private:
    static constexpr size_t ChunkSize = 64 * 1024;
    static constexpr size_t Classes = MaxSize / Granule;

    struct FreeObject
    {
        FreeObject* Next;
    };

    static size_t ClassOf(size_t size) { return size ? (size - 1) / Granule : 0; }

    // (initial-exec: the executable's own thread local block, one load from the thread
    // pointer, no call to look the variable up)
    [[gnu::tls_model("initial-exec")]] static inline thread_local FreeObject* Free[Classes] {};
    [[gnu::tls_model("initial-exec")]] static inline thread_local u8* ChunkAt = nullptr;
    [[gnu::tls_model("initial-exec")]] static inline thread_local u8* ChunkEnd = nullptr;
};

}

#endif
