// Copyright 2026 GammaOS
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <array>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <sys/system_properties.h>
#include <cstdint>

namespace VideoCore::HostGpuLag {

// GammaOS: how far the host GPU is behind the emulation, for the emulated GPU timing (the P3D
// interrupt delay, Pica::PicaCore). The renderer sets the source: the nanoseconds the oldest
// host GPU submission that has not finished yet has been pending, 0 when the host GPU is idle
// or caught up. Without a renderer that reports it the lag reads 0.
inline std::atomic<uint64_t (*)()> source{nullptr};

inline uint64_t Ns() {
    const auto f = source.load(std::memory_order_acquire);
    return f ? f() : 0;
}

// GammaOS: all the time the host GPU has spent on the emulator's work so far, in microseconds
// (render passes, presents, blits, copies, clears, uploads), as its timestamp queries measured
// it; stays 0 while the GPU timer is off. The frontend takes the difference over a second as
// the share of the GPU in use (azn_gpu_busy_us; Dynamic Resolution reads its headroom from it).
inline std::atomic<uint64_t> busy_us{0};

// GammaOS: emulated vertical blanks so far (59.83 a second of emulated time). The frontend
// takes the difference over a few tenths of a second as the emulation speed, sooner than the
// one-second statistics give it (azn_vblank_count).
inline std::atomic<uint64_t> vblanks{0};

// The GPU worker is parked on a command list that triggers itself: the game's ring tail, waiting
// for the CPU to link the next piece. Whoever waits for the worker to finish (GPU::AsyncDrain at
// each refresh) stops waiting once it has stayed parked for 100 ms, so the CPU can run and write
// that link; waiting on, the CPU never wrote it and the worker never finished (Luigi's Mansion:
// Dark Moon froze for good).
inline std::atomic<bool> walker_parked{false};
// Test aid (sys.gammaos.azahar_nano.hold_after=N, read when a save state is loaded): the
// emulation thread stops at the Nth frame after the load and stays there until the
// property is cleared, so that pictures of one exact frame can be compared.
inline std::atomic<int> hold_frames{0};

// GammaOS: the part of the lag the hold-back leaves uncharged at the moment (Pica's P3dDelay
// finds it; the GPU worker's early interrupts use the same value).
inline std::atomic<uint64_t> allowance_ns{0};

// GammaOS: what the command list that began at a given address with a given size cost the
// last time it was drawn (its rated time and its estimate, in microseconds), so that the GPU
// worker's early interrupt for the same list a frame or two later can be held by the same
// rule as a list drawn on the emulation thread. One word a slot: key, rated, estimate.
inline std::atomic<uint64_t> list_costs[64]{};
inline uint32_t ListKey(uint32_t addr, uint32_t size) {
    return (addr >> 3) ^ (size << 11) ^ (size >> 5) | 1u;
}
inline void NoteListCost(uint32_t key, uint64_t rated_ns, uint64_t estimate_ns) {
    const uint64_t r = rated_ns / 1000 > 0xFFFF ? 0xFFFF : rated_ns / 1000;
    const uint64_t e = estimate_ns / 1000 > 0xFFFF ? 0xFFFF : estimate_ns / 1000;
    list_costs[key & 63].store((uint64_t{key} << 32) | (r << 16) | e, std::memory_order_relaxed);
}
/// False when the list was not seen yet.
inline bool ListCost(uint32_t key, uint64_t& rated_ns, uint64_t& estimate_ns) {
    const uint64_t v = list_costs[key & 63].load(std::memory_order_relaxed);
    if (static_cast<uint32_t>(v >> 32) != key) {
        return false;
    }
    rated_ns = ((v >> 16) & 0xFFFF) * 1000;
    estimate_ns = (v & 0xFFFF) * 1000;
    return true;
}

} // namespace VideoCore::HostGpuLag

namespace VideoCore::FrameSkip {

// GammaOS: automatic frame skip (persist.gammaos.azahar_nano.frameskip, on unless 0). While the
// game runs under 98 % with the host behind, the host leaves out every other frame's GPU work
// whole: measured where the frame before copies its scene out and applied at the game's top
// screen swap, on the thread that draws, in order with the frame's work (GPU::SetBufferSwapNow,
// pending_skip), up to the next swap no draw, fill, transfer or copy,
// while every register write and interrupt is done, so game time and sound stay at full speed. A framebuffer whose last transfer was left out still holds an older picture (Luigi's
// Mansion: Dark Moon shows three in turn: one three or more frames old, or from before a cut),
// so while it is shown the screen's present is left out and the display keeps the last picture
// it showed (NoteTransferOut, OutOfDate). Chosen over the alternatives tried: leaving out only
// part of a frame's work (mixed frames, heavy menu glitches), doing the transfers of a left-out
// frame (menus that use one buffer for both screens showed the wrong one), showing another
// framebuffer in place of an out of date one (after a cut its memory may hold something else).
// Off after a second with the host caught up.
inline std::atomic<bool> skipping{false};
inline std::atomic<uint64_t> skipped{0};
// The emulation thread's wait at each frame's end for the host's recording of the frame before
// (RasterizerVulkan::TickFrame), averaged over the last few frames, in microseconds: when the
// host's own pipeline is the hold-up the work waits before it reaches the GPU, so the GPU's lag
// (HostGpuLag) reads 0 while this wait runs 10-36 ms a frame (Luigi's Mansion: Dark Moon).
inline std::atomic<uint32_t> tick_wait_us{0};
inline std::atomic<uint64_t> frames{0};

inline bool Skipping() {
    return skipping.load(std::memory_order_relaxed);
}

// Whether the frame skip is on (leaving frames out now and then, until a second without the need):
// the renderer's in-between pictures (RendererVulkan::RunSkipBlend) work only then.
inline std::atomic<bool> mode_on{false};

// A fixed pattern is chosen (the Frame Skip row's "Every 2nd Frame" or "Every 3rd Frame",
// frameskip=f1 or f2): one frame drawn, then one or two left out, all the time and whatever the
// load, so motion is even and the host GPU never runs behind (no pictures queued up, none of the
// input delay a backlog brings).
inline std::atomic<bool> fixed_pattern{false};

// The Frame Skip setting as it stands now (GPU::DecideFrameSkip reads it again every half
// second, so the menu's row acts on the running game): off, and the frames a fixed pattern
// leaves out after each drawn one (0: none chosen).
inline std::atomic<bool> setting_off{false};
inline std::atomic<uint32_t> fixed_out{0};

// Images the present path left out because every presentation frame was still with the display
// (RendererVulkan::RenderToWindow): the host GPU short of time for drawing and presenting both,
// which the frame skip reads as a reason to leave frames out.
inline std::atomic<uint64_t> images_left_out{0};

// Test record (sys.gammaos.azahar_nano.frameskip_ring=1): every step of the frame skip kept in
// memory, in the order it happened across the threads, written out only while the emulation is
// held (sys fs_dump=<file>, GPU::VBlankCallback): following a skipped frame through without the
// cost of a log line per step, which moved the timing enough to hide a one-frame glitch.
enum class RingKind : uint16_t { Draw = 1, Fill, TransferOut, TransferIn, Decide, Turn, Swap, Show };
struct RingEvent {
    uint64_t frame;
    uint32_t a;
    uint32_t b;
    uint16_t kind;
    uint16_t flag;
};
inline constexpr uint32_t kRingSize = 1u << 18;
inline RingEvent ring[kRingSize]{};
inline std::atomic<uint64_t> ring_next{0};
inline bool RingOn() {
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.frameskip_ring", v);
        return v[0] == '1';
    }();
    return on;
}
uint64_t RingFrame();
inline void Ring(RingKind kind, uint32_t a, uint32_t b, uint16_t flag) {
    if (!RingOn()) {
        return;
    }
    const uint64_t i = ring_next.fetch_add(1, std::memory_order_relaxed);
    ring[i % kRingSize] = {RingFrame(), a, b, static_cast<uint16_t>(kind), flag};
}

// Whether a draw or a fill was left out since the last decision (the drawing thread's): every
// transfer up to the next decision is left out too, so no transfer carries a buffer whose draws
// were left out onto the screen (a safeguard: with the decision at the swap, a frame's work all
// goes by one decision anyway).
inline std::atomic<bool> left_out_since_decision{false};

// The decision for the next frame, measured where the frame's scene is first copied out (the host
// is then as far behind as the frame's own work makes it) and applied at the next top screen swap
// (GPU::SetBufferSwapNow), where the frame after starts: measured at the swap itself the host read
// further behind and half again as many frames were left out. The drawing thread's only.
inline bool pending_skip = false;
inline bool pending_measured = false;
inline bool TransfersLeftOut() {
    return Skipping() || left_out_since_decision.load(std::memory_order_relaxed);
}

// The memory written by recent transfers and copies, with whether the latest one into it was
// left out (then it holds an older picture than the game means it to) and the frame it was.
// Written where the transfers run, read where the screens are drawn: a lock, a few calls a frame.
// Matched by range: a screen is shown from inside what a transfer wrote, not from its start
// (Luigi's Mansion: Dark Moon transfers 16 rows of padding ahead of the top screen's picture).
struct TransferOut {
    uint32_t addr;
    uint32_t end;
    bool left_out;
    uint64_t frame;
    uint64_t order; // the newest note covering an address decides
    bool transfer;  // a transfer or copy (the screens look only at these); else a fill or a draw
};
inline std::mutex transfer_out_lock;
// (room for a whole left-out frame: Luigi's Mansion: Dark Moon's frame writes about twenty
// ranges between its fills, draws and transfers)
inline TransferOut transfer_outs[48]{};
inline uint64_t transfer_out_order = 0;
inline std::atomic<uint32_t> shown_again{0};
// Test switch sys.gammaos.azahar_nano.frameskip_trace=1: every note and every choice below in
// logcat (tag azahar-fs), for following a skipped frame through to the screen.
inline bool TraceOn() {
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.frameskip_trace", v);
        return v[0] == '1';
    }();
    return on;
}
void TraceLine(const char* text);

/// A transfer or copy writing [addr, addr + size): done, or left out in a skipped frame (at this
/// frame). Also a fill or a draw (transfer false): only what transfers read looks at those.
inline void NoteTransferOut(uint32_t addr, uint32_t size, bool left_out, uint64_t frame,
                            bool transfer = true) {
    if (addr == 0 || size == 0) {
        return;
    }
    const uint32_t end = addr + size;
    if (transfer) {
        Ring(RingKind::TransferOut, addr, size, left_out ? 1 : 0);
    }
    if (TraceOn()) {
        char line[112];
        std::snprintf(line, sizeof(line), "out %08X..%08X %s at frame %llu", addr, end,
                      left_out ? "LEFT OUT" : "done", static_cast<unsigned long long>(frame));
        TraceLine(line);
    }
    std::lock_guard lock{transfer_out_lock};
    const uint64_t order = ++transfer_out_order;
    TransferOut* slot = nullptr;
    for (TransferOut& t : transfer_outs) {
        if (t.addr == addr && t.end == end && t.transfer == transfer) {
            slot = &t;
            break;
        }
    }
    if (!slot) {
        if (!left_out) {
            // (memory never left out needs no note: up to date unless a note says not; a note
            // over part of it is overruled by this newer one)
            bool overlaps = false;
            for (const TransferOut& t : transfer_outs) {
                if (t.left_out && t.addr < end && addr < t.end) {
                    overlaps = true;
                    break;
                }
            }
            if (!overlaps) {
                return;
            }
        }
        // the oldest note makes room
        slot = &transfer_outs[0];
        for (TransferOut& t : transfer_outs) {
            if (t.order < slot->order) {
                slot = &t;
            }
        }
    }
    *slot = {addr, end, left_out, frame, order, transfer};
}

// The frame (HostGpuLag::vblanks) the frame skip last left a frame out at, 0 before any.
inline std::atomic<uint64_t> last_left_out{0};

// Frames in a row whose screens showed memory a left-out frame did not update
// (RendererVulkan::PrepareRendertarget): the frame skip draws a few frames in a row when it grows.
inline std::atomic<uint32_t> held_frames{0};

// Transfers and copies left out because they read memory a left-out stretch should have written
// (ReadsLeftOut), counted for the log.
inline std::atomic<uint32_t> reads_left_out{0};

/// Whether memory a transfer or copy is about to read, [addr, addr + size), holds what a skipped
/// stretch left out in the last two frames, not written since. The game's chain of work for a
/// frame does not end at its swap, where the decision changes: Luigi's Mansion: Dark Moon at times
/// swaps between copying its scene into a work buffer and copying the work buffer into the top
/// screen, so after a left-out stretch the second copy, done, carried whatever the work buffer
/// last held onto the screen (a black frame at a cut). Such a transfer is left out as well and
/// noted like one, so what it would have written counts as out of date in turn and the screen
/// keeps its last picture. Two frames at most: memory never written again stops counting, a
/// screen is never held back for longer.
inline bool ReadsLeftOut(uint32_t addr, uint32_t size, uint64_t now) {
    if (addr == 0 || size == 0) {
        return false;
    }
    // Only within two frames of a frame really left out. A transfer left out for what it reads
    // is noted as left out at its own frame, so a game that copies its picture through a work
    // buffer every frame (Kirby: Planet Robobot) had each copy read what the one before it left
    // out: the chain never ended, every screen stayed out of date with no frame left out for
    // minutes and the display kept its last picture, black from the boot.
    const uint64_t last = last_left_out.load(std::memory_order_relaxed);
    if (last == 0 || now - last > 2) {
        return false;
    }
    const uint32_t end = addr + size;
    std::lock_guard lock{transfer_out_lock};
    for (const TransferOut& t : transfer_outs) {
        if (!t.left_out || now - t.frame > 2 || t.end <= addr || end <= t.addr) {
            continue;
        }
        // (a newer note that was done and covers the whole overlap overrules this one)
        const uint32_t from = addr > t.addr ? addr : t.addr;
        const uint32_t to = end < t.end ? end : t.end;
        bool written_since = false;
        for (const TransferOut& d : transfer_outs) {
            if (!d.left_out && d.order > t.order && d.addr <= from && to <= d.end) {
                written_since = true;
                break;
            }
        }
        if (!written_since) {
            return true;
        }
    }
    return false;
}

/// Whether the memory a screen is about to be shown from, [addr, addr + size), is out of date:
/// any transfer into part of it was left out in the last few frames, and not done since (each
/// note holds the latest of its own range). Part of it counts: Luigi's Mansion: Dark Moon builds
/// the top screen with two transfers into interleaved ranges, and where the decision changed
/// between them half the picture was never written. The screen's present is then left out too, so
/// the display keeps the last picture it really showed (no other memory stands in: after a cut the
/// memory of an earlier framebuffer may already hold something else, striped garbage on screen).
inline bool OutOfDate(uint32_t addr, uint32_t size, uint64_t now) {
    bool out_of_date = false;
    {
        const uint32_t end = addr + size;
        std::lock_guard lock{transfer_out_lock};
        for (const TransferOut& t : transfer_outs) {
            if (t.transfer && t.left_out && now - t.frame <= 8 && t.addr < end && addr < t.end) {
                out_of_date = true;
                break;
            }
        }
    }
    Ring(RingKind::Show, addr, size, out_of_date ? 1 : 0);
    if (TraceOn()) {
        char line[96];
        std::snprintf(line, sizeof(line), "show %08X %s at frame %llu", addr,
                      out_of_date ? "OUT OF DATE: present left out" : "up to date",
                      static_cast<unsigned long long>(now));
        TraceLine(line);
    }
    if (out_of_date) {
        shown_again.fetch_add(1, std::memory_order_relaxed);
    }
    return out_of_date;
}

// The colour buffers drawn into lately, one bit a frame (bit 0: this frame), on the drawing
// thread only. A buffer drawn into in each of the 8 frames before this one is "drawn anew each
// frame".
struct Target {
    uint32_t addr;
    uint32_t frames;
};
inline Target targets[32]{};

// Draws a skipped frame would leave out in a buffer not drawn into in any of the 8 frames before
// (a picture taken once at a cut or a scene change, read back in the frames after): counted for
// the log at the next swap, and done while sys.gammaos.azahar_nano.frameskip_keep_new is 1.
inline std::atomic<uint32_t> new_buffer_work{0};
inline std::atomic<uint32_t> new_buffer_addr{0};
inline bool KeepNewBuffers() {
    static const bool keep = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.frameskip_keep_new", v);
        return v[0] == '1';
    }();
    return keep;
}

/// The buffer's history before this frame: true when none of the 8 frames before drew into it.
inline bool NewBuffer(uint32_t addr) {
    for (const Target& t : targets) {
        if (t.addr == addr) {
            return ((t.frames >> 1) & 0xFFu) == 0;
        }
    }
    return true;
}

/// At each frame end (the drawing thread): every buffer's history moves on a frame.
inline void NextFrame() {
    for (Target& t : targets) {
        t.frames <<= 1;
        if (t.frames == 0) {
            t.addr = 0;
        }
    }
}

// Memory that draws have read as a texture lately (the drawing thread only). A game can draw a
// picture into a buffer and show it through other draws in the frames after: Luigi's Mansion:
// Dark Moon draws its bottom screen map into a 256x256 texture that the bottom screen's draws
// sample. A skipped frame left the map's drawing out (and its clear), so the shown frames
// sampled a buffer holding only its clear colour: the map was missing from the bottom screen
// all through the game. Drawing into (and filling) memory read as a texture in the last 10
// seconds is never left out. sys.gammaos.azahar_nano.frameskip_sampled=0 leaves it out as
// before (tests).
struct SampledRange {
    uint32_t addr;
    uint32_t end;
    uint64_t frame;
};
inline SampledRange sampled_ranges[16]{};
inline std::mutex sampled_lock;
inline std::atomic<uint32_t> sampled_kept{0};
inline bool KeepSampled() {
    static const bool keep = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.frameskip_sampled", v);
        return v[0] != '0';
    }();
    return keep;
}

/// A draw reads [addr, addr + size) as a texture (the drawing thread, every draw, skipped or not).
inline void NoteSampled(uint32_t addr, uint32_t size) {
    if (addr == 0 || size == 0) {
        return;
    }
    const uint64_t now = HostGpuLag::vblanks.load(std::memory_order_relaxed);
    std::lock_guard lock{sampled_lock};
    SampledRange* oldest = &sampled_ranges[0];
    for (SampledRange& r : sampled_ranges) {
        if (r.addr == addr) {
            r.end = addr + size;
            r.frame = now;
            return;
        }
        if (r.frame < oldest->frame) {
            oldest = &r;
        }
    }
    *oldest = {addr, addr + size, now};
}

/// Whether [addr, addr + size) overlaps memory read as a texture in the last 600 refreshes.
inline bool SampledOverlaps(uint32_t addr, uint32_t size) {
    if (addr == 0 || size == 0 || !KeepSampled()) {
        return false;
    }
    const uint64_t now = HostGpuLag::vblanks.load(std::memory_order_relaxed);
    const uint32_t end = addr + size;
    std::lock_guard lock{sampled_lock};
    for (const SampledRange& r : sampled_ranges) {
        if (r.end != 0 && r.addr < end && addr < r.end && now - r.frame < 600) {
            return true;
        }
    }
    return false;
}

/// Whether memory starting at addr was read as a texture in the last 600 refreshes.
inline bool Sampled(uint32_t addr) {
    return SampledOverlaps(addr, 1);
}

/// The pictures the game puts on a screen: the sources of its display transfers (the copy of a
/// finished frame into a screen's framebuffer). Frame skip leaves out only the drawing of these:
/// a picture drawn into any other buffer reaches the screen through draws that sample it, often
/// drawn once and shown for many frames after (the map of Luigi's Mansion: Dark Moon's bottom
/// screen, drawn into 183A8000 as the opening cutscene hands over to play: its memory had been
/// drawn every frame during the cutscene, so a skipped frame left the new map out and the bottom
/// screen showed its plain cyan background for good). sys.gammaos.azahar_nano.frameskip_screen_only=0:
/// any buffer drawn anew each frame, as before.
inline bool ScreenOnly() {
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.frameskip_screen_only", v);
        return v[0] != '0';
    }();
    return on;
}
struct ScreenSource {
    uint32_t addr;
    uint64_t frame;
};
inline std::array<ScreenSource, 16> screen_sources{};
inline std::mutex screen_sources_lock;

/// A display transfer read this address (the thread that runs GPU commands).
inline void NoteScreenSource(uint32_t addr) {
    if (addr == 0) {
        return;
    }
    const uint64_t now = HostGpuLag::vblanks.load(std::memory_order_relaxed);
    std::lock_guard lock{screen_sources_lock};
    ScreenSource* oldest = &screen_sources[0];
    for (ScreenSource& s : screen_sources) {
        if (s.addr == addr) {
            s.frame = now;
            return;
        }
        if (s.frame < oldest->frame) {
            oldest = &s;
        }
    }
    *oldest = {addr, now};
}

/// Whether a display transfer read this address in the last 120 refreshes.
inline bool ScreenSourceRecently(uint32_t addr) {
    const uint64_t now = HostGpuLag::vblanks.load(std::memory_order_relaxed);
    std::lock_guard lock{screen_sources_lock};
    for (const ScreenSource& s : screen_sources) {
        if (s.addr == addr && s.addr != 0 && now - s.frame < 120) {
            return true;
        }
    }
    return false;
}

/// The screens' framebuffers (from the game's buffer swaps): in a skipped frame only a transfer
/// into one of them is left out; a transfer anywhere else makes a picture the game keeps (a
/// texture, a map) and is done, as is the drawing of its source.
struct ScreenTarget {
    uint32_t addr;
    uint32_t end;
    uint64_t frame;
};
inline std::array<ScreenTarget, 8> screen_targets{};

/// A buffer swap named this framebuffer (the thread that runs GPU commands, in order with the
/// transfers).
inline void NoteScreenTarget(uint32_t addr, uint32_t size) {
    if (addr == 0 || size == 0) {
        return;
    }
    const uint64_t now = HostGpuLag::vblanks.load(std::memory_order_relaxed);
    std::lock_guard lock{screen_sources_lock};
    ScreenTarget* oldest = &screen_targets[0];
    for (ScreenTarget& t : screen_targets) {
        if (t.addr == addr) {
            t.end = addr + size;
            t.frame = now;
            return;
        }
        if (t.frame < oldest->frame) {
            oldest = &t;
        }
    }
    *oldest = {addr, addr + size, now};
}

/// Whether [addr, addr + size) overlaps a screen's framebuffer named in the last 120 refreshes.
inline bool ScreenTargetOverlaps(uint32_t addr, uint32_t size) {
    const uint64_t now = HostGpuLag::vblanks.load(std::memory_order_relaxed);
    const uint32_t end = addr + size;
    std::lock_guard lock{screen_sources_lock};
    for (const ScreenTarget& t : screen_targets) {
        if (t.addr != 0 && t.addr < end && addr < t.end && now - t.frame < 120) {
            return true;
        }
    }
    return false;
}

/// A draw into this colour buffer (the drawing thread): noted for this frame. True when it is
/// left out (a skipped frame and a buffer drawn anew each frame).
inline bool NoteDraw(uint32_t addr) {
    if (addr == 0) {
        return false;
    }
    Target* slot = nullptr;
    for (Target& t : targets) {
        if (t.addr == addr) {
            slot = &t;
            break;
        }
        if (!slot && t.addr == 0) {
            slot = &t;
        }
    }
    if (!slot) {
        return false;
    }
    const bool fresh = slot->addr != addr || ((slot->frames >> 1) & 0xFFu) == 0;
    slot->addr = addr;
    slot->frames |= 1u;
    if (RingOn()) {
        static uint32_t last_addr = 0;
        static bool last_out = false;
        const bool out = Skipping() && !(fresh && KeepNewBuffers());
        if (addr != last_addr || out != last_out) {
            Ring(RingKind::Draw, addr, 0, out ? 1 : 0);
            last_addr = addr;
            last_out = out;
        }
    }
    if (!Skipping()) {
        return false;
    }
    if (ScreenOnly() && !ScreenSourceRecently(addr)) {
        return false;
    }
    if (Sampled(addr)) {
        sampled_kept.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (fresh) {
        new_buffer_work.fetch_add(1, std::memory_order_relaxed);
        new_buffer_addr.store(addr, std::memory_order_relaxed);
        if (KeepNewBuffers()) {
            return false;
        }
    }
    left_out_since_decision.store(true, std::memory_order_relaxed);
    return true;
}

/// A fill starting at this address (the drawing thread): left out when it clears a buffer drawn
/// anew each frame in a skipped frame.
inline bool SkipsFill(uint32_t addr) {
    Ring(RingKind::Fill, addr, 0, Skipping() ? 1 : 0);
    if (!Skipping()) {
        return false;
    }
    // (fills are not counted: a depth buffer is cleared each frame and never drawn into as a
    // colour buffer, so it always reads as new; in keep mode a fill of a buffer without a recent
    // draw is done, cheap and harmless)
    if (addr != 0 && KeepNewBuffers() && NewBuffer(addr)) {
        return false;
    }
    if (ScreenOnly() && !ScreenSourceRecently(addr)) {
        return false;
    }
    if (Sampled(addr)) {
        return false;
    }
    left_out_since_decision.store(true, std::memory_order_relaxed);
    return true;
}

} // namespace VideoCore::FrameSkip
