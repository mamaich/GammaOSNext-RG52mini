// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <vector>
#include <boost/container/small_vector.hpp>
#include <boost/container/static_vector.hpp>
#include "common/common_types.h"
#include "video_core/rasterizer_cache/res_scale.h"

namespace VideoCore {

/// GammaOS: a span of guest physical memory, [lo, hi).
struct AttrIv {
    PAddr lo = 0;
    PAddr hi = 0;

    constexpr bool Empty() const noexcept {
        return hi <= lo;
    }
    constexpr bool Overlaps(const AttrIv& o) const noexcept {
        return lo < o.hi && o.lo < hi && !Empty() && !o.Empty();
    }
    constexpr bool Contains(const AttrIv& o) const noexcept {
        return lo <= o.lo && o.hi <= hi;
    }
    constexpr bool operator==(const AttrIv&) const noexcept = default;
};

/// GammaOS: per-screen resolution. Learns which guest memory feeds which 3DS screen, so a render
/// target that only feeds the screen at the lower scale is drawn at that scale (Top Screen mode:
/// the bottom screen at native 1x while the top renders at the resolution factor).
///
/// Records are memory spans with screen bits. A screen's bit comes from the memory it shows at
/// each vblank (Root, read from the renderer's registers, so the walk starts from what is shown
/// whatever the game rotates), walked back through the display transfers, texture copies and
/// tiled byte copies recorded as links (Copy), and carried from a draw's target to the GPU-written
/// memory it samples (TextureEdge). One screen's memory takes that screen's scale; memory shared
/// by both screens, never reached, requested ambiguously, pinned, a shadow map, or drawn with a
/// depth buffer the GPU cannot resample takes the higher of the two scales. Every guard fails
/// towards the higher scale, which is what every screen rendered at before.
///
/// A target is promoted at once, by replacing its surfaces in the frame tick (EndFrame returns the
/// changes, the cache replaces the surfaces and calls Commit), at most 32 MiB of new scaled images
/// per tick and whole records only. A demotion waits (none for a record's first classification,
/// else 60 frames, doubling with every flip, pinned at the higher scale after 4 flips) and is then
/// committed lazily by the first memory fill that covers every span of the record (NoteFill), or
/// at the end of a frame whose fills covered it after its last use: the fill drops the surfaces,
/// the next draw creates them at the new scale and clears them, so a demotion costs no blit and
/// never resamples data down. A target that is never refilled stays high.
///
/// Every scale change bumps Epoch(), which the cache's framebuffer memo keys on. A scale change
/// compiles no shader or pipeline (no scale enters a pipeline key) and leaves the disk shader
/// cache alone.
///
/// Memory: a surface above 1x keeps its Base image at 1x plus its Scaled one, so a 240x320 RGBA8
/// bottom target at 1x is 307,200 bytes against 3,072,000 at 3x.
///
/// Inactive (Active() false) while both screens render at one scale: then no hook runs and
/// nothing is learned or spent. The attribution counts only the frames it is active in, so a
/// round trip through one scale (fast forward, Dynamic Resolution's 1x rung) ages nothing and
/// relearns nothing.
///
/// Threads: draws, fills, transfers and copies reach the cache from one thread at a time (the
/// emulation thread, the async GPU worker or the gpu_split draw thread), and the vblank drains
/// them before the renderer notes the roots and ticks the cache, so no lock is needed. attr_log
/// checks it: an atomic guard logs "attr: entered twice at the same time" if two calls overlap.
/// No backend types: this compiles once and is tested on the host.
class ScreenAttribution {
public:
    static constexpr u8 kTop = 1;
    static constexpr u8 kBottom = 2;
    static constexpr u32 kBitLifeFrames = 300; ///< a screen bit counts while seen this recently
    static constexpr u32 kDemoteFrames = 60;   ///< frames a lower scale is wanted before demoting
    static constexpr u32 kPinFlips = 4;        ///< demote-promote cycles before a record stays high
    static constexpr u32 kEvictFrames = 600;   ///< unused records and copy links age out
    static constexpr u32 kMaxRecords = 128;
    static constexpr u32 kMaxSpans = 8;
    static constexpr u32 kMaxLinks = 32;
    static constexpr u32 kMaxEdges = 512;     ///< per frame
    static constexpr u32 kMaxRequests = 4096; ///< per frame
    static constexpr u32 kMaxHops = 3;        ///< LCD, copy, copy, render target
    static constexpr u32 kEdgeHop = ~0u;      ///< a bit carried by an edge, for the log
    static constexpr u32 kDownscalePinFrames = 4;
    static constexpr u32 kSummaryFrames = 300; ///< about 5 s
    static constexpr u64 kReplaceBudgetBytes = u64{32} << 20;

    struct Options {
        bool prior = false;          ///< attr_prior: the size prior is never-seen memory's class
        bool tex_edges = true;       ///< attr_tex: texture-edge propagation
        bool log = false;            ///< attr_log
        bool can_scale_depth = true; ///< the GPU resamples depth and stencil between scales
        const char* depth_path = ""; ///< how, for the log: "by blit", "by stencil export", "none"
    };

    /// A record whose surfaces move to another scale (promotions and the evening out of merged
    /// records: demotions are committed at fills).
    struct Change {
        u16 record;
        ResScale from;
        ResScale to;
    };

    /// The records one framebuffer lookup touched, kept by the cache's framebuffer memo so a memo
    /// hit in a later frame still counts as a use of them (Touch).
    struct Touched {
        std::array<u16, 4> ids{};
        u8 count = 0;
        u32 clock = 0;
    };

    /// True when registered render-target surfaces overlapping the span sit at a scale other than
    /// the given one (the cache answers it). A target record with such surfaces is never evicted:
    /// a new record would take the higher scale and miss them.
    using SurfaceProbe = std::function<bool(AttrIv span, ResScale scale)>;

    ScreenAttribution();

    void SetOptions(const Options& options);
    void SetSurfaceProbe(SurfaceProbe probe);

    /// At construction and after every full unregister (a scale, mode, filter or custom texture
    /// change): takes the screen scales, sets every target record to the scale it wants at once
    /// (no surface exists any more, so nothing waits), keeps what was learned, bumps the epoch.
    void Configure(const ScreenScales& scales);

    bool Active() const noexcept {
        return active;
    }
    u64 Epoch() const noexcept {
        return epoch;
    }

    /// Becomes false for the session when a scaled depth blit failed (OpenGL ES drivers): records
    /// with depth then stay at the higher scale.
    void SetCanScaleDepth(bool can);

    /// Hook 1, a framebuffer lookup (memo miss): the scale for both attachments, frozen for the
    /// frame. width and height are the framebuffer registers (the size prior).
    ResScale ScaleForTarget(AttrIv color, AttrIv depth, u32 width, u32 height, bool shadow);
    /// After the lookups: the memory of the surfaces actually returned joins the request and its
    /// record, so records sharing a surface merge and their conflicts are seen.
    void NoteTargetSurfaces(AttrIv color_surface, AttrIv depth_surface);
    const Touched& LastTouched() const noexcept {
        return touched;
    }
    /// A framebuffer memo hit: refreshes the records the stored lookup touched, once per frame.
    void Touch(Touched& memo_touched);

    /// Hook 2: the target the texture lookups of the draw in progress are sampled into.
    void SetCurrentTarget(AttrIv color, AttrIv depth) noexcept {
        cur_color = color;
        cur_depth = depth;
        has_target = active && !(color.Empty() && depth.Empty());
    }
    void ClearCurrentTarget() noexcept {
        has_target = false;
    }
    bool WantsTextureEdges() const noexcept {
        return has_target && opt.tex_edges;
    }
    /// Hook 4: a draw samples GPU-written memory (or a render target).
    void TextureEdge(AttrIv producer);
    /// Cube faces share one scale.
    void Group(std::span<const AttrIv> faces);
    /// Hook 5: dst was just written from src (display transfer, texture copy, tiled byte copy).
    void Copy(AttrIv dst, AttrIv src);
    /// Hook 6: a screen shows lcd at this vblank (kTop for both eyes, kBottom).
    void Root(u8 bit, AttrIv lcd);
    /// A render target was filled by a blit from a higher scale.
    void NoteDownscale(AttrIv span);
    /// A memory fill covered fill: commits pending demotions (see the class comment).
    void NoteFill(AttrIv fill);

    /// End of an active frame: learn, decide. The cache replaces surfaces for each change it can
    /// afford and calls Commit for it; the others are decided again at the next frame.
    std::span<const Change> EndFrame();
    std::span<const AttrIv> SpansOf(u16 record) const;
    void Commit(const Change& change, u32 replaced, u64 bytes);

    /// Save state load: drops the per-frame lists, keeps the records.
    void ResetFrame();

    /// For logs and tests.
    bool Logging() const noexcept {
        return opt.log;
    }
    u32 Clock() const noexcept {
        return clock;
    }
    u32 RecordCount() const noexcept {
        return used_records;
    }
    /// For tests: the scale a record id is at, if it exists.
    std::optional<ResScale> RecordScale(u16 id) const;
    /// For tests: the record holding memory at addr, if any (sorted spans and this frame's).
    std::optional<u16> RecordAt(PAddr addr);
    /// For tests: checks the internal invariants, returns a description of the first broken one.
    const char* CheckInvariants() const;
    bool Pinned(u16 id) const;
    bool HasPendingDemotion(u16 id) const;

private:
    struct Record {
        boost::container::static_vector<AttrIv, kMaxSpans> spans;
        std::array<u32, 2> seen{}; ///< clock a top / bottom root last reached it (0 = never)
        ResScale scale{};          ///< in use, frozen within a frame
        ResScale merged_from{};    ///< the lowest scale merged in while uniform_pending
        std::optional<ResScale> pending_demote;
        u32 lower_since = 0; ///< first frame a lower scale was wanted (hysteresis)
        u32 last_used = 0;
        u32 requested_frame = 0;
        u32 ambiguous_frame = 0; ///< last frame a request over it was ambiguous (0 = never)
        u32 visit = 0;           ///< lookup dedupe stamp
        u8 last_class = 0;       ///< last non-empty class, kept when the bits age out
        u8 logged_class = 0xFF;
        u8 prior = 0;       ///< size prior class
        u8 filled_mask = 0; ///< bit i: span i fully covered by a fill since the last request
        u8 flips = 0;       ///< promotions after a demotion
        u8 downscale_frames = 0;
        bool used = false;
        bool target = false; ///< requested as a framebuffer (only these get a scale)
        bool pinned = false;
        bool no_low = false; ///< shadow target, or depth without a scale path
        bool has_depth = false;
        bool classified_before = false;
        bool demoted_before = false;
        bool downscaled_this_frame = false;
        bool uniform_pending = false; ///< merged from records at different scales
        bool changing = false;        ///< has a change in this frame's list
    };
    struct Link {
        AttrIv dst;
        AttrIv src;
        u32 last_used = 0;
        u32 lcd_frame = 0; ///< last frame dst was a shown screen
    };
    struct Edge {
        AttrIv consumer;
        AttrIv producer;
    };
    struct Request {
        std::array<AttrIv, 4> ivs; ///< colour, depth, colour surface, depth surface
        ResScale scale;
    };
    using IdList = boost::container::small_vector<u16, 8>;

    class Guard;

    template <typename F>
    void ForEachOverlap(AttrIv iv, F&& f);
    void CollectOverlaps(AttrIv iv, IdList& out);
    std::optional<u16> NewRecord(bool may_evict_targets);
    void InsertSorted(AttrIv iv, u16 id);
    void AddSpan(u16 id, AttrIv iv);
    void Evict(u16 id, const char* why);
    bool Evictable(const Record& r) const;
    bool EvictOne(bool may_evict_targets);
    void Fold();
    void MergeInto(u16 into, u16 from);
    void SetSpans(Record& r, std::span<const AttrIv> spans);
    void RebuildSorted();
    void Stamp(AttrIv iv, u32 bit_index, u32 value, u32 hop);
    void ProcessRoots();
    void Propagate();
    void FindConflicts();
    void Decide();
    void Housekeeping();
    ResScale WantScale(Record& r);
    u8 LiveBits(const Record& r) const;
    u8 EffectiveClass(const Record& r) const;
    ResScale ScaleOf(u8 cls) const;
    bool Ambiguous(const Record& r) const;
    /// Every span of the record was covered by a fill since its last use (its surfaces are gone).
    bool FilledSinceUse(const Record& r) const;
    /// The record takes its pending lower scale now (NoteFill, or the end of the frame).
    void CommitDemotion(u16 id, Record& r, std::string_view where);
    void Overflow(const char* what);
    void LogSummary();
    void FlushRequest();
    /// A 64-entry open-addressing set per frame (entries of other frames count as empty): true
    /// when key was added before in this frame.
    bool SeenThisFrame(std::array<u64, 64>& keys, std::array<u32, 64>& clocks, u64 key);

    std::vector<Record> records;
    u32 used_records = 0;
    u32 peak_records = 0;
    std::vector<std::pair<AttrIv, u16>> sorted;                       ///< disjoint, sorted by lo
    boost::container::small_vector<std::pair<AttrIv, u16>, 16> fresh; ///< may overlap (this frame)
    boost::container::static_vector<Link, kMaxLinks> links;
    std::vector<Edge> edges;
    std::array<u64, 64> edge_set{}; ///< open addressing, entries of other frames are empty
    std::array<u32, 64> edge_set_clock{};
    Edge last_edge{};
    boost::container::small_vector<std::pair<u8, AttrIv>, 6> roots;
    std::vector<Request> requests;
    std::optional<Request> pending_request; ///< the lookup in progress, until its surfaces
    std::array<u64, 64> request_set{};
    std::array<u32, 64> request_set_clock{};
    std::vector<std::array<AttrIv, 6>> groups;
    std::vector<Change> changes;
    std::vector<std::pair<AttrIv, ResScale>> conflict_items;
    std::optional<u16> request_record; ///< the record NoteTargetSurfaces adds to
    Touched touched;
    AttrIv cur_color;
    AttrIv cur_depth;
    bool has_target = false;
    ScreenScales scales{};
    bool active = false;
    bool overflowed = false;
    bool fold_needed = false; ///< spans were added or grown this frame (EndFrame merges them)
    u64 epoch = 1;
    u32 clock = 1;
    u32 visit_stamp = 0;
    Options opt;
    SurfaceProbe probe;
    // attr_log: the re-entrancy guard and the 5 s summary.
    std::atomic<bool> busy{false};
    bool reentry_logged = false;
    u64 time_ns = 0;
    u32 lookups = 0;
    u32 edges_seen = 0;
    u32 change_count = 0;
    u32 replaced_count = 0;
    u32 downscale_copies = 0;
    u32 summary_frames = 0;
};

} // namespace VideoCore
