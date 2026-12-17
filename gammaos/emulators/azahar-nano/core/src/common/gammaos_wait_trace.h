// GammaOS: what the threads of a game wait on, in emulated time, for the frames that take
// longer than they should. Every stretch a thread spends off its core (from the switch away
// from it to the switch back) is kept in a ring with what it waited on; the GPU side adds its
// own marks (a list submitted, an interrupt held and delivered, a refresh) and asks for the
// ring to be written out when a list came three or more refreshes after the one before.
// Switched on by sys.gammaos.azahar_nano.wait_trace=N (that many long frames are written);
// costs nothing otherwise. Emulation thread only.
#pragma once

#include <array>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include "common/common_types.h"
#include "common/logging/log.h"

namespace GammaWaitTrace {

struct Entry {
    s64 at;
    s64 len;
    u32 thread;
    u32 core;
    char what[88];
};

struct Left {
    s64 at;
    std::string what;
};

struct State {
    std::array<Entry, 2048> ring{};
    u64 count = 0;
    u32 frames_left = 0;
    std::unordered_map<u32, Left> left;
};

inline State g;

inline bool On() {
    return g.frames_left != 0;
}

inline double Ms(s64 ticks) {
    return static_cast<double>(ticks) / 268111.856;
}

inline void Add(s64 at, s64 len, u32 thread, u32 core, std::string_view what) {
    Entry& e = g.ring[g.count++ % g.ring.size()];
    e.at = at;
    e.len = len;
    e.thread = thread;
    e.core = core;
    const std::size_t n = std::min(what.size(), sizeof(e.what) - 1);
    std::memcpy(e.what, what.data(), n);
    e.what[n] = 0;
}

/// A thread leaves its core: remembered until it comes back.
inline void Leave(u32 thread, s64 now, std::string what) {
    g.left[thread] = Left{now, std::move(what)};
}

/// A thread is back on its core: the stretch is kept if it was 0.2 ms or longer.
inline void Back(u32 thread, u32 core, s64 now) {
    const auto it = g.left.find(thread);
    if (it == g.left.end()) {
        return;
    }
    if (now - it->second.at >= 53'000) {
        Add(it->second.at, now - it->second.at, thread, core, it->second.what);
    }
    g.left.erase(it);
}

/// Writes out what the ring holds from `since` on, oldest first.
inline void Write(s64 since, s64 now, u32 refreshes) {
    LOG_INFO(Kernel, "wait trace: a list {} refreshes ({:.1f} ms) after the one before:", refreshes,
             Ms(now - since));
    const u64 held = std::min<u64>(g.count, g.ring.size());
    u32 lines = 0;
    for (u64 i = g.count - held; i < g.count && lines < 700; i++) {
        const Entry& e = g.ring[i % g.ring.size()];
        if (e.at + e.len < since) {
            continue;
        }
        lines++;
        if (e.core == 8) {
            LOG_INFO(Kernel, "wait trace  {:+7.2f} ms: thread {} made ready", Ms(e.at - since),
                     e.thread);
        } else if (e.core == 9) {
            if (e.len != 0) {
                LOG_INFO(Kernel, "wait trace  {:+7.2f} ms: {} for {:.2f} ms", Ms(e.at - since),
                         e.what, Ms(e.len));
            } else {
                LOG_INFO(Kernel, "wait trace  {:+7.2f} ms: {}", Ms(e.at - since), e.what);
            }
        } else {
            LOG_INFO(Kernel, "wait trace  {:+7.2f} ms: thread {} (core {}) off for {:.2f} ms: {}",
                     Ms(e.at - since), e.thread, e.core, Ms(e.len), e.what);
        }
    }
    if (--g.frames_left == 0) {
        g.left.clear();
    }
}

} // namespace GammaWaitTrace
