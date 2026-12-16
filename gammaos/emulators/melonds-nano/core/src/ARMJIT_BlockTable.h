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

#ifndef ARMJIT_BLOCKTABLE_H
#define ARMJIT_BLOCKTABLE_H

#include <stdlib.h>
#include <string.h>

#include "types.h"

namespace melonDS
{

// A table from a 32 bit key (a block's start address, the instruction hash of
// a block kept to be restored, the entry offset exits are linked to) to a
// pointer. It replaces node based maps on the JIT's compile and invalidate
// paths: one flat array of key/pointer pairs, searched from the key's home
// slot onwards, so a lookup touches one or two cache lines instead of a
// bucket array and a node somewhere else in memory, and adding or dropping
// an entry allocates nothing.
//
// An empty slot holds null (null is never stored). Dropping an entry moves
// later entries of the same run back into the hole, so a search always stops
// at the first empty slot and no deleted markers pile up. The table doubles
// when it gets more than half full and never shrinks; each key is held once.
template <typename T>
class JitBlockTable
{
public:
    JitBlockTable() noexcept { Allocate(MinSlots); }
    ~JitBlockTable() noexcept { free(Slots); }
    JitBlockTable(const JitBlockTable&) = delete;
    JitBlockTable& operator=(const JitBlockTable&) = delete;

    u32 Size() const noexcept { return Count; }

    // what is held for key, or null
    T* Get(u32 key) const noexcept
    {
        for (u32 i = Home(key);; i = (i + 1) & Mask)
        {
            const Slot& s = Slots[i];
            if (!s.Value)
                return nullptr;
            if (s.Key == key)
                return s.Value;
        }
    }

    // holds value (not null) for key; returns what was held for it before, or null
    T* Put(u32 key, T* value) noexcept
    {
        u32 i = Home(key);
        for (;; i = (i + 1) & Mask)
        {
            Slot& s = Slots[i];
            if (!s.Value)
                break;
            if (s.Key == key)
            {
                T* old = s.Value;
                s.Value = value;
                return old;
            }
        }
        Slots[i] = {key, value};
        if (++Count * 2 > Mask + 1)
            Grow();
        return nullptr;
    }

    // drops key; returns what was held for it, or null
    T* Take(u32 key) noexcept
    {
        u32 i = Home(key);
        for (;; i = (i + 1) & Mask)
        {
            if (!Slots[i].Value)
                return nullptr;
            if (Slots[i].Key == key)
                break;
        }
        T* taken = Slots[i].Value;
        Count--;
        // close the hole: an entry further on in the run moves into it, unless
        // its home slot lies cyclically after the hole (then it must stay put
        // to remain reachable from its home)
        u32 hole = i;
        for (u32 j = (i + 1) & Mask; Slots[j].Value; j = (j + 1) & Mask)
        {
            const u32 home = Home(Slots[j].Key);
            if (((j - home) & Mask) < ((j - hole) & Mask))
                continue;
            Slots[hole] = Slots[j];
            hole = j;
        }
        Slots[hole] = {0, nullptr};
        return taken;
    }

    // calls f(key, value) for every entry; the table must not change meanwhile
    template <typename F>
    void ForEach(F&& f) const noexcept
    {
        for (u32 i = 0; i <= Mask; i++)
        {
            if (Slots[i].Value)
                f(Slots[i].Key, Slots[i].Value);
        }
    }

    void Clear() noexcept
    {
        if (Count)
            memset(Slots, 0, (size_t)(Mask + 1) * sizeof(Slot));
        Count = 0;
    }

private:
    struct Slot
    {
        u32 Key;
        T* Value;
    };
    static constexpr u32 MinSlots = 1024;

    Slot* Slots = nullptr;
    u32 Mask = 0;
    u32 Shift = 0;
    u32 Count = 0;

    u32 Home(u32 key) const noexcept
    {
        // multiplicative hashing: neighbouring keys land far apart
        return (key * 0x9E3779B1u) >> Shift;
    }

    void Allocate(u32 slots) noexcept
    {
        Slots = (Slot*)calloc(slots, sizeof(Slot));
        if (!Slots)
            abort();
        Mask = slots - 1;
        Shift = 32 - __builtin_ctz(slots);
        Count = 0;
    }

    void Grow() noexcept
    {
        Slot* old = Slots;
        const u32 oldSlots = Mask + 1;
        Allocate(oldSlots * 2);
        for (u32 i = 0; i < oldSlots; i++)
        {
            if (!old[i].Value)
                continue;
            u32 j = Home(old[i].Key);
            while (Slots[j].Value)
                j = (j + 1) & Mask;
            Slots[j] = old[i];
            Count++;
        }
        free(old);
    }
};

}

#endif
