// Copyright 2026 GammaOS
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <array>
#include <utility>
#include <vector>
#include <boost/container/small_vector.hpp>
#include <boost/icl/interval_set.hpp>
#include "common/common_types.h"

namespace Pica {

struct RegsInternal;
struct DisplayTransferConfig;
struct MemoryFillConfig;
struct FramebufferConfig;

/**
 * GammaOS: leaves out GPU work whose result is never seen.
 *
 * With 3D off the right eye image is never displayed, yet games that render both eyes draw
 * by draw (Metroid: Samus Returns) still run whole post-processing chains whose only consumer
 * is the right eye framebuffer. Which work that is cannot be told from one operation, so this
 * learns the frame: it records every draw, transfer and fill between two vblanks as the
 * memory ranges it reads and writes. Once the same sequence repeats, a backward dataflow pass
 * over it (two frames, so that work of one frame overwritten early in the next counts) marks
 * the operations whose output is overwritten or only reaches the right eye framebuffer before
 * anything reads it. While the following frames repeat the sequence those operations are
 * skipped. The displayed framebuffers are always kept, reads are over-estimated and only
 * complete overwrites by transfers and fills end a range's life, so the analysis errs towards
 * keeping work. Any divergence stops skipping for the rest of the frame, and a read of memory
 * a skipped operation would have written (a sequence change, or a CPU read) relearns, and
 * turns the feature off for the session after three of them.
 *
 * Only active while the right eye is not displayed (Disable Right Eye Rendering on, 3D off,
 * mono left eye). persist.gammaos.azahar_nano.dead_work=0 turns it off.
 */
class DeadWork {
public:
    /// An upright rectangle drawn with texture unit 0 (a full screen effect pass): which line
    /// of the texture each line of the target takes. Target lines [y_lo, y_hi) in viewport
    /// coordinates; the texture's v coordinate at the y_lo edge and at the y_hi edge.
    struct RowMap {
        bool valid = false;
        float y_lo = 0, y_hi = 0;
        float v_lo = 0, v_hi = 0;
        bool full_width = false; ///< the rectangle spans the viewport from side to side
        bool clip_free = false;  ///< the clip plane, when one is on, cuts nothing of it away
    };
    /// Whether a row map is worth working out for the draw being set up (its unit 0 texture
    /// is video memory).
    bool WantsRowMap(const RegsInternal& regs, u32 num_vertices) const;
    /// Called for a DrawArrays draw. Returns true when the draw is to be skipped.
    bool OnDraw(const RegsInternal& regs, u32 num_vertices, bool is_indexed,
                const RowMap* map = nullptr);
    /// After OnDraw returned false: true when only the viewport lines [y_lo, y_hi) of the
    /// draw are needed (the caller cuts the draw to them with the scissor).
    bool TakeNeededLines(s32& y_lo, s32& y_hi) {
        if (!restrict_pending) {
            return false;
        }
        restrict_pending = false;
        y_lo = restrict_lo;
        y_hi = restrict_hi;
        return true;
    }
    /// Called for an immediate mode triangle (always performed).
    void OnImmediateDraw(const RegsInternal& regs);
    /// Called for a display transfer or texture copy. Returns true when it is to be skipped.
    bool OnTransfer(const DisplayTransferConfig& config);
    /// Called for a memory fill. Returns true when it is to be skipped.
    /// A fill is treated as a draw is: left out when nothing of it is seen (true), or cut to
    /// the rows of its buffer that are (`start` / `end` come back narrowed; the buffer's rows
    /// are known from the draws into it).
    bool OnFill(const MemoryFillConfig& config, PAddr& start, PAddr& end);
    /// Called when the CPU reads GPU written memory.
    void OnCpuRead(PAddr addr, u32 size);
    /// Called when the CPU writes memory the GPU may hold.
    void OnCpuWrite(PAddr addr, u32 size);
    /// Called at every vblank.
    void OnVBlank(const FramebufferConfig& top, const FramebufferConfig& bottom);
    /// Whether the frame about to be presented shows the result of skipped work (the
    /// sequence changed after the skip). The renderer keeps the previous frame on the panels.
    bool TakePresentTainted() {
        return std::exchange(present_tainted, false);
    }

private:
    using Range = boost::icl::right_open_interval<u64, std::less>;
    bool WrittenRecently(const Range& r) const;
    using RangeSet = boost::icl::interval_set<u64, std::less, Range>;

    struct Op {
        u64 signature;
        char kind;                   ///< D draw, I immediate, T transfer, C copy, F fill
        boost::container::small_vector<Range, 6> reads;
        boost::container::small_vector<Range, 2> writes; ///< every byte it may write
        boost::container::small_vector<Range, 2> kills;  ///< bytes it certainly overwrites
        bool always_live;    ///< never skipped (immediate mode draws)
        /// A draw's own targets. A pixel it writes depends on that pixel's old colour and
        /// depth only, never on a neighbour: what it reads of its targets is needed exactly
        /// where its colour is needed. So these are no entries of `reads`; the analysis
        /// takes the depth rows under the needed colour rows instead.
        Range self_color{0, 0};
        Range self_depth{0, 0};
        u64 color_row_bytes = 0, depth_row_bytes = 0;
        u32 target_height = 0;   ///< lines of the target buffer
        u32 row_first = 0;       ///< the buffer row self_color and self_depth begin at
        s32 column_lo = 0, column_hi = 0; ///< the viewport's columns
        /// An opaque rectangle from side to side of its viewport: the lines [fill_lo,
        /// fill_hi) of the target are written whatever was there. It ends the life of those
        /// rows when no draw of the frame reaches columns of that buffer outside its own
        /// (worked out in the analysis: `kills` is only filled there).
        bool fills_lines = false;
        u32 fill_why = 0; ///< trace: what kept it from counting as a fill, as bits
        s32 fill_lo = 0, fill_hi = 0;
        bool alpha_tested = false; ///< its depth writes depend on its textures too
        /// Unit 0 read through a row map (not an entry of `reads`).
        RowMap map{};
        u64 map_base = 0, map_row_bytes = 0;
        u32 map_height = 0;
        bool map_linear = false;
    };

    bool Enabled() const;
    void AddTargets(const RegsInternal& regs, Op& op);
    bool Process(Op&& op);
    void Violation(const char* what, const Range& range);
    void Analyze();
    /// The backward pass over `current`: which operations are never seen, which draws are
    /// seen in some of their lines only.
    void Dataflow(std::vector<bool>& dead, std::vector<std::pair<s32, s32>>& lines,
                  std::size_t& dead_count, std::size_t& narrowed_count);
    /// Rules by place (see `rules`): made from this frame, checked against it, at a vblank.
    void RegionStep();
    void AnalyzeFinish(std::size_t n, std::size_t dead_count, std::size_t narrowed_count);
    u64 RegionKey(const Op& op) const;
    u64 Normalize(PAddr addr) const;

    /// Dormant: nothing learned for a while, the tracker rests (no cost) before trying again.
    enum class Mode { Learn, Skip, Dormant, Off };
    Mode mode = Mode::Learn;

    std::vector<Op> current;          ///< this frame's operations
    std::vector<Op> previous;         ///< the previous frame's operations
    // What the operations of each of the two lists write, as one set each, kept in step with
    // the lists: WrittenRecently() is asked on every CPU read of cached memory, and walking
    // both lists there took a third of the emulation thread while the tracker learned (the
    // Luigi's Mansion remake in the dArkOS port: 40 fps for the 300 frames after a state
    // load; their patch 067).
    RangeSet current_writes;
    RangeSet previous_writes;
    u32 learn_frames = 0;             ///< frames spent learning since the last success
    u32 dormant_frames = 0;
    std::vector<u64> current_sigs;    ///< this frame's signatures
    std::vector<u64> candidate_sigs;  ///< the previous frame's signatures
    u32 repeats = 0;                  ///< frames in a row equal to the candidate
    u32 repeats_needed = 3;           ///< doubled after every violation

    std::vector<u64> learned_sigs;    ///< the learned frame (Skip mode)
    std::vector<bool> learned_dead;
    /// Viewport lines of a draw that are needed, when not all of them are ({0, 0}: all).
    std::vector<std::pair<s32, s32>> learned_lines;
    bool restrict_pending = false;
    s32 restrict_lo = 0, restrict_hi = 0;

    /// A learned frame only holds while the game repeats its operations one for one (a still
    /// screen). In play the count of draws changes every frame, but what is seen of each
    /// PLACE does not: every draw into the same rows and columns of the same buffers shares
    /// one fate (the other eye's half of a buffer both eyes are drawn into). So the analysis
    /// of each frame is also folded into rules by place: never seen, or seen in these lines
    /// only. Rules that two frames in a row agree on are applied to the next frame, whatever
    /// its sequence; every frame is analysed again as it was asked for, and a frame drawn
    /// with a rule its own analysis does not bear out is held back and the rules dropped.
    struct Rule {
        u64 key = 0;
        bool dead = false;
        s32 lo = 0, hi = 0; ///< lines seen ({0, 0} with dead false: all of them)
        bool operator==(const Rule&) const = default;
    };
    std::vector<Rule> rules;         ///< applied to the frame in progress
    std::vector<Rule> pending_rules; ///< what the last frame's analysis gave
    u32 rules_agreed = 0;
    u32 rules_hold = 0;              ///< frames without rules after one was not borne out
    u32 region_idle_interval = 1;    ///< frames between analyses while none finds anything
    u32 region_idle_skip = 0;        ///< frames left before the next of those analyses
    bool region_worth = false;       ///< the last analysis's rules cut or leave out enough to pay
    u64 region_skipped = 0, region_cut = 0, region_frames = 0, region_broken = 0;
    std::size_t cursor = 0;           ///< position in the learned frame
    /// Transfers and copies so far in this frame, part of every signature (see Process)
    u64 frame_transfers = 0;
    bool diverged = false;            ///< this frame left the learned sequence
    /// The colour and depth buffers draws went into lately: where each begins, the bytes of a
    /// row and the number of rows. A fill inside one of them can be cut to rows.
    struct KnownBuffer {
        PAddr base = 0;
        u64 row_bytes = 0;
        u32 height = 0;
    };
    std::array<KnownBuffer, 8> known_buffers{};
    u32 known_next = 0;
    void NoteBuffer(PAddr base, u64 row_bytes, u32 height);
    bool frame_has_ops = false;
    /// A frame is the game's, not the display's: a game running under the refresh rate
    /// spreads one frame's operations over two or three vblanks, never the same way twice.
    /// The operations are gathered until a vblank that finds something shown since the last
    /// one (a transfer or copy into a displayed framebuffer), eight vblanks at most. A game
    /// at the refresh rate shows something every vblank and is cut there as it always was,
    /// whatever it clears or starts after its transfers.
    bool frame_shows = false;
    u32 open_vblanks = 0;
    /// Test aid (sys.gammaos.azahar_nano.dead_work_test=0, read at every vblank): nothing
    /// is left out or cut while it is set, for picture comparisons inside one run.
    bool test_off = false;

    RangeSet stale;                   ///< memory that skipped work would have written
    bool frame_tainted = false;       ///< a displayed framebuffer took skipped work this frame
    bool present_tainted = false;
    RangeSet roots;                   ///< displayed framebuffers (always live)
    RangeSet right;                   ///< right eye framebuffers (never displayed)
    /// Framebuffer ranges of the last vblanks (games rotate through more buffers than the
    /// two the configuration names at a time).
    std::array<RangeSet, 8> recent_roots;
    std::array<RangeSet, 8> recent_right;
    std::size_t recent_index = 0;
    /// Every framebuffer address seen and its role token, in pairs, for signatures. 64-bit: the
    /// tokens sit above bit 40, and in a list of 32-bit addresses they were all cut to 0, so
    /// the top screen's eyes and the bottom screen all read as one framebuffer and a learned
    /// frame's decision for the hidden eye fell on the shown one where a game swaps its
    /// framebuffers every frame (Ridge Racer 3D's title: black and banded pictures).
    std::vector<u64> fb_addrs;

    u32 violations = 0;
    u64 skipped_ops = 0;
    u64 frames = 0;
};

} // namespace Pica
