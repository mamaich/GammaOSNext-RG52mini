// GammaOS: where the emulation thread's host time goes between two refreshes, for the line
// written when a refresh comes late (sys.gammaos.azahar_nano.svc_stats=1). Emulation thread only.
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include "common/common_types.h"

namespace GammaLedger {

struct Sums {
    u64 cores_ns = 0;   ///< inside the emulated cores' run calls (holds the three below)
    u64 native_ns = 0;  ///< of that: waiting for stretches of guest code on the host CPU
    u64 calls_ns = 0;   ///< of that: system calls made from native execution
    u64 slept_ns = 0;   ///< the frame limiter's sleeps
    u64 loop_ns = 0;    ///< inside the system's run loop calls (holds the cores)
    u32 loops = 0;
    u32 core_runs = 0;
    u64 recompiler_ns = 0; ///< recompiler runs after a native stop
    u64 bind_ns = 0;       ///< bringing the helper's view up to date
    u32 recompiler_runs = 0;
    u32 stretches = 0;
    u32 calls = 0;
};

inline Sums g;
/// The sums of the refreshes since the last two second report (core.cpp's 'emulated time' line).
inline Sums total;

inline void AddToTotal(const Sums& s) {
    total.cores_ns += s.cores_ns;
    total.native_ns += s.native_ns;
    total.calls_ns += s.calls_ns;
    total.slept_ns += s.slept_ns;
    total.loop_ns += s.loop_ns;
    total.loops += s.loops;
    total.core_runs += s.core_runs;
    total.recompiler_ns += s.recompiler_ns;
    total.bind_ns += s.bind_ns;
    total.recompiler_runs += s.recompiler_runs;
    total.stretches += s.stretches;
    total.calls += s.calls;
}

/// Emulated time each guest thread ran (ticks, by thread id) and each core ran a thread,
/// summed between two statistics lines: the same view as azahar-rf's frame log gives
/// ("emulated cores busy", "threads <id> <ms>").
inline std::array<u64, 128> thread_ticks{};
inline std::array<u64, 4> core_busy_ticks{};

inline void NoteSlice(u32 core, u32 thread_id, s64 ticks) {
    if (ticks > 0) {
        thread_ticks[thread_id & 127] += static_cast<u64>(ticks);
        core_busy_ticks[core & 3] += static_cast<u64>(ticks);
    }
}

/// A word of the guest's memory followed for the statistics (sys.gammaos.azahar_nano.watch_word,
/// hex; 0: none): when it last changed, on the emulated clock, and how often.
inline u32 watch_address = 0, watch_value = 0, watch_changes = 0;
inline s64 watch_changed_at = 0;

/// Until when (emulated ticks of the core that noted it) the cores take turns in short slices:
/// set when a thread starts waiting for a mutex that a running thread of another core holds.
/// On the console the two run side by side and the wait lasts as long as the holder keeps the
/// mutex; with the cores taking turns in slices of up to 4.27 ms it lasted a slice or several.
inline s64 short_turns_until = 0;
inline u32 short_turns_asked = 0;
/// When (emulated ticks) a core last used up its whole turn in guest code without a system
/// call: computing, or spinning on something another core is to deliver.
inline s64 whole_turn_at = 0;
inline bool on = false;
/// (diagnostic, sys.gammaos.azahar_nano.retry_log=1: set around the flush of a page made current
/// for a native fault, so the rasterizer cache logs which dirty regions and surfaces it writes back)
inline std::atomic<bool> flush_log{false};

inline u64 Now() {
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
}

} // namespace GammaLedger
