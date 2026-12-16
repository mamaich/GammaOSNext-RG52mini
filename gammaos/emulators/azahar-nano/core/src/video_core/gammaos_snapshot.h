// Copyright 2026 GammaOS
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <vector>
#include "common/common_types.h"

namespace VideoCore::GammaSnapshot {

/**
 * GammaOS async GPU mode 3: the vertex and index data a command list reads, copied when the
 * guest submitted the list. The guest gets the list's interrupt at submit and may reuse those
 * buffers before the worker runs the list; the worker's reads come from here instead.
 */
struct Range {
    PAddr addr;
    u32 size;
    const u8* data; ///< the copy, inside the snapshot's store
    /// What the bytes are (sys.gammaos.azahar_nano.vtx_keys=1, else 0): the same number as in an
    /// earlier snapshot of the same place and size when the bytes are the same, a new one
    /// whenever any of them changed (told by a sum taken while the copy is made).
    u64 version = 0;
};

/**
 * One block of memory that holds all of a snapshot's ranges, taken from a small pool of blocks
 * that were used before. Luigi's Mansion: Dark Moon copies about 230 MB a second into
 * snapshots (790 KB a list); a fresh zero-filled vector per range spent a quarter of the
 * emulation thread on clearing and first touching new pages rather than on the copy itself.
 */
class Store {
public:
    Store() = default;
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    Store(Store&& other) noexcept : block(other.block), capacity(other.capacity) {
        other.block = nullptr;
        other.capacity = 0;
    }
    Store& operator=(Store&& other) noexcept {
        if (this != &other) {
            Release();
            block = other.block;
            capacity = other.capacity;
            other.block = nullptr;
            other.capacity = 0;
        }
        return *this;
    }
    /// Room for `size` bytes (the contents are not cleared); nullptr when none could be had.
    u8* Reserve(std::size_t size);

private:
    void Release();
    u8* block = nullptr;
    std::size_t capacity = 0;
};

struct Snapshot {
    std::vector<Range> ranges; // sorted by addr, non-overlapping
    Store store;
    /// Ranges whose bytes are a kept copy of the same content seen at an earlier submit
    /// (sys.gammaos.azahar_nano.vtx_keys=2): held here until the snapshot is done with.
    std::vector<std::shared_ptr<const u8[]>> kept;
};

/// The snapshot of the list the current thread is running (worker only), or nullptr.
extern thread_local const Snapshot* t_active;
/// Keeps t_active's bytes alive: a copy of it in a deferred command (a vertex copy run on the
/// Vulkan worker thread) holds the snapshot until that command has run.
extern thread_local std::shared_ptr<const void> t_owner;

/// The range the last lookup on this thread found, and in which snapshot (looked at first: the
/// draws of a list read their vertex and index data mostly from the same range or the next one).
extern thread_local const Snapshot* t_last_snapshot;
extern thread_local std::size_t t_last_range;

/// The snapshot range that holds all of [addr, addr + size), or nullptr.
inline const Range* FindRange(PAddr addr, u32 size) {
    const Snapshot* s = t_active;
    if (!s || s->ranges.empty()) {
        return nullptr;
    }
    const auto holds = [addr, size](const Range& r) {
        return addr >= r.addr &&
               static_cast<u64>(addr) + size <= static_cast<u64>(r.addr) + r.size;
    };
    // (the last range found and the one after it, before the search: every vertex loader of
    // every draw looks its data up, and the search over a list's ranges was 4 percent of the
    // GPU worker in Luigi's Mansion: Dark Moon. A snapshot freed and a new one at the same
    // address is no harm: a range is used only when it holds the bytes.)
    if (s == t_last_snapshot) {
        const std::size_t n = s->ranges.size();
        for (std::size_t i = t_last_range; i < n && i < t_last_range + 2; i++) {
            if (holds(s->ranges[i])) {
                t_last_range = i;
                return &s->ranges[i];
            }
        }
    }
    auto it = std::upper_bound(s->ranges.begin(), s->ranges.end(), addr,
                               [](PAddr a, const Range& r) { return a < r.addr; });
    if (it == s->ranges.begin()) {
        return nullptr;
    }
    --it;
    if (holds(*it)) {
        t_last_snapshot = s;
        t_last_range = static_cast<std::size_t>(it - s->ranges.begin());
        return &*it;
    }
    return nullptr;
}

/// The snapshot bytes for [addr, addr + size) when the active snapshot holds them all.
inline const u8* Find(PAddr addr, u32 size) {
    const Range* r = FindRange(addr, size);
    return r ? r->data + (addr - r->addr) : nullptr;
}

} // namespace VideoCore::GammaSnapshot
