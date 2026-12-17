// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <chrono>
#include <string>
#include <fmt/format.h>
#include "common/logging/log.h"
#include "video_core/rasterizer_cache/screen_attribution.h"

namespace VideoCore {

namespace {

using Attr = ScreenAttribution;

/// The class of a framebuffer by its size, in PICA orientation (the width is the screen's short
/// side): the top screen's 240x400 and its wide or downscaled variants, the bottom screen's
/// 240x320 and its downscaled variants (480 wide: transferred through a display transfer that
/// halves it). Anything else has no prior.
u8 PriorFor(u32 width, u32 height) {
    if ((width == 240 || width == 480) && (height == 400 || height == 800)) {
        return Attr::kTop;
    }
    if ((width == 240 && height == 320) || (width == 480 && (height == 320 || height == 640))) {
        return Attr::kBottom;
    }
    return 0;
}

const char* ClassName(u8 cls) {
    switch (cls) {
    case Attr::kTop:
        return "top";
    case Attr::kBottom:
        return "bottom";
    case Attr::kTop | Attr::kBottom:
        return "top+bottom";
    default:
        return "none";
    }
}

/// Sorts spans and joins the ones that overlap or touch.
template <typename Vec>
void Coalesce(Vec& spans) {
    std::sort(spans.begin(), spans.end(),
              [](const AttrIv& a, const AttrIv& b) { return a.lo < b.lo; });
    std::size_t out = 0;
    for (std::size_t i = 0; i < spans.size(); ++i) {
        if (spans[i].Empty()) {
            continue;
        }
        if (out > 0 && spans[i].lo <= spans[out - 1].hi) {
            spans[out - 1].hi = std::max(spans[out - 1].hi, spans[i].hi);
        } else {
            spans[out++] = spans[i];
        }
    }
    spans.resize(out);
}

u64 Mix(u64 x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

} // namespace

/// attr_log only: catches two calls that overlap (the threading assumption broken, which a
/// thread id comparison cannot tell from the legitimate hand-over between the emulation thread
/// and the GPU worker) and times the calls for the summary. Nothing at all without attr_log.
class ScreenAttribution::Guard {
public:
    explicit Guard(ScreenAttribution& attr_) : attr{attr_}, on{attr_.opt.log} {
        if (!on) {
            return;
        }
        if (attr.busy.exchange(true, std::memory_order_acquire)) {
            nested = true;
            if (!attr.reentry_logged) {
                attr.reentry_logged = true;
                LOG_ERROR(Render, "attr: entered twice at the same time");
            }
            return;
        }
        start = std::chrono::steady_clock::now();
    }
    ~Guard() {
        if (!on || nested) {
            return;
        }
        attr.time_ns += static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now() - start)
                                             .count());
        attr.busy.store(false, std::memory_order_release);
    }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

private:
    ScreenAttribution& attr;
    bool on;
    bool nested = false;
    std::chrono::steady_clock::time_point start{};
};

ScreenAttribution::ScreenAttribution() {
    // Never reallocated: records are referenced across NewRecord calls.
    records.reserve(kMaxRecords);
    sorted.reserve(kMaxRecords * kMaxSpans);
    edges.reserve(kMaxEdges);
}

void ScreenAttribution::SetOptions(const Options& options) {
    opt = options;
}

void ScreenAttribution::SetSurfaceProbe(SurfaceProbe surface_probe) {
    probe = std::move(surface_probe);
}

void ScreenAttribution::Configure(const ScreenScales& new_scales) {
    Guard guard{*this};
    const bool was_active = active;
    const ScreenScales old_scales = scales;
    scales = new_scales;
    active = scales.Split();
    ResetFrame();
    // GammaOS: no surface exists after the full unregister that comes with this call, so every
    // target record takes the scale it wants at once, without the demotion wait. What was learned
    // stays (the clock did not run while inactive). Uses count from now: a long stretch at one
    // scale must not age the records and links out at the first active frame (R-pc F5).
    for (Record& r : records) {
        if (!r.used) {
            continue;
        }
        r.last_used = clock;
        r.pending_demote.reset();
        r.lower_since = 0;
        r.uniform_pending = false;
        r.changing = false;
        r.scale = r.target ? WantScale(r) : scales.Max();
    }
    for (Link& l : links) {
        l.last_used = clock;
    }
    ++epoch;
    if (active && (!was_active || old_scales != scales)) {
        LOG_INFO(Render,
                 "attr: on, top {}x bottom {}x, prior {} tex {}, depth scaling {}, {} records",
                 scales.top.ToFloat(), scales.bottom.ToFloat(), opt.prior ? 1 : 0,
                 opt.tex_edges ? 1 : 0, opt.depth_path, used_records);
    } else if (!active && was_active) {
        LOG_INFO(Render, "attr: off, every screen at {}x", scales.top.ToFloat());
    }
}

void ScreenAttribution::SetCanScaleDepth(bool can) {
    if (can == opt.can_scale_depth) {
        return;
    }
    opt.can_scale_depth = can;
    if (can) {
        return;
    }
    opt.depth_path = "none";
    for (Record& r : records) {
        if (r.used && r.has_depth) {
            r.no_low = true;
        }
    }
    LOG_WARNING(Render, "attr: depth scaling none from now on (a scaled depth blit failed): "
                        "records with depth stay at the higher scale");
}

template <typename F>
void ScreenAttribution::ForEachOverlap(AttrIv iv, F&& f) {
    if (iv.Empty()) {
        return;
    }
    if (++visit_stamp == 0) {
        for (Record& r : records) {
            r.visit = 0;
        }
        visit_stamp = 1;
    }
    const u32 stamp = visit_stamp;
    const auto visit = [&](u16 id) {
        Record& r = records[id];
        if (!r.used || r.visit == stamp) {
            return;
        }
        r.visit = stamp;
        f(id, r);
    };
    // Disjoint and sorted by lo, so hi rises too: the first span ending past iv.lo, then every
    // span starting before iv.hi.
    auto it = std::partition_point(sorted.begin(), sorted.end(),
                                   [&](const auto& e) { return e.first.hi <= iv.lo; });
    for (; it != sorted.end() && it->first.lo < iv.hi; ++it) {
        visit(it->second);
    }
    for (const auto& [span, id] : fresh) {
        if (span.Overlaps(iv)) {
            visit(id);
        }
    }
}

void ScreenAttribution::CollectOverlaps(AttrIv iv, IdList& out) {
    ForEachOverlap(iv, [&](u16 id, Record&) {
        if (std::find(out.begin(), out.end(), id) == out.end()) {
            out.push_back(id);
        }
    });
}

std::optional<u16> ScreenAttribution::NewRecord(bool may_evict_targets) {
    if (used_records >= kMaxRecords && !EvictOne(may_evict_targets)) {
        Overflow("records");
        return std::nullopt;
    }
    std::optional<u16> id;
    for (u16 i = 0; i < records.size(); ++i) {
        if (!records[i].used) {
            id = i;
            break;
        }
    }
    if (!id) {
        if (records.size() >= kMaxRecords) {
            Overflow("records");
            return std::nullopt;
        }
        records.emplace_back();
        id = static_cast<u16>(records.size() - 1);
    }
    Record& r = records[*id];
    r = Record{};
    r.used = true;
    r.last_used = clock;
    r.scale = scales.Max();
    ++used_records;
    peak_records = std::max(peak_records, used_records);
    return id;
}

void ScreenAttribution::InsertSorted(AttrIv iv, u16 id) {
    const auto it = std::lower_bound(sorted.begin(), sorted.end(), iv.lo,
                                     [](const auto& e, PAddr lo) { return e.first.lo < lo; });
    sorted.insert(it, {iv, id});
}

void ScreenAttribution::AddSpan(u16 id, AttrIv iv) {
    Record& r = records[id];
    for (const AttrIv& s : r.spans) {
        if (s.Contains(iv)) {
            return;
        }
    }
    r.filled_mask = 0;
    if (r.spans.size() < kMaxSpans) {
        r.spans.push_back(iv);
    } else {
        // No room: the nearest span grows over it. Covering more memory only makes lookups pick
        // the higher scale there, the safe direction; the record stays high from now on.
        std::size_t best = 0;
        u64 best_gap = ~0ull;
        for (std::size_t i = 0; i < r.spans.size(); ++i) {
            const AttrIv& s = r.spans[i];
            const u64 gap =
                s.hi <= iv.lo ? u64{iv.lo} - s.hi : (iv.hi <= s.lo ? u64{s.lo} - iv.hi : 0);
            if (gap < best_gap) {
                best_gap = gap;
                best = i;
            }
        }
        r.spans[best] = {std::min(r.spans[best].lo, iv.lo), std::max(r.spans[best].hi, iv.hi)};
        iv = r.spans[best];
        r.pinned = true;
    }
    fresh.push_back({iv, id});
    fold_needed = true;
}

void ScreenAttribution::Evict(u16 id, const char* why) {
    Record& r = records[id];
    if (opt.log) {
        LOG_INFO(Render,
                 "attr: record {} evicted ({}, {}, {:08X}-{:08X}, {} spans, unused {} frames)", id,
                 why, r.target ? "target" : "passive", r.spans.empty() ? 0 : r.spans[0].lo,
                 r.spans.empty() ? 0 : r.spans[0].hi, r.spans.size(), clock - r.last_used);
    }
    std::erase_if(sorted, [id](const auto& e) { return e.second == id; });
    fresh.erase(
        std::remove_if(fresh.begin(), fresh.end(), [id](const auto& e) { return e.second == id; }),
        fresh.end());
    r.used = false;
    r.spans.clear();
    --used_records;
    if (request_record == id) {
        request_record.reset();
    }
}

bool ScreenAttribution::Evictable(const Record& r) const {
    if (r.changing) {
        return false;
    }
    if (!r.target) {
        return true;
    }
    // GammaOS: a target record whose surfaces sit below the higher scale must stay: a new record
    // would ask for the higher scale, miss those surfaces and make siblings to blit up (R-pd F12).
    if (probe) {
        for (const AttrIv& s : r.spans) {
            if (probe(s, scales.Max())) {
                return false;
            }
        }
    }
    return true;
}

bool ScreenAttribution::EvictOne(bool may_evict_targets) {
    // Passive records first (LCD buffers, copy intermediates, sampled memory), then target
    // records without surfaces at a scale of their own, the least recently used of each.
    for (const bool targets : {false, true}) {
        if (targets && !may_evict_targets) {
            break;
        }
        std::optional<u16> oldest;
        for (u16 i = 0; i < records.size(); ++i) {
            const Record& r = records[i];
            if (!r.used || r.target != targets || r.last_used == clock || r.changing) {
                continue;
            }
            if (oldest && records[*oldest].last_used <= r.last_used) {
                continue;
            }
            if (targets && !Evictable(r)) {
                continue;
            }
            oldest = i;
        }
        if (oldest) {
            Evict(*oldest, "at the cap");
            return true;
        }
    }
    return false;
}

void ScreenAttribution::Overflow(const char* what) {
    if (!overflowed && opt.log) {
        LOG_INFO(Render, "attr: {} cap reached in frame {}: no demotion this frame", what, clock);
    }
    overflowed = true;
}

u8 ScreenAttribution::LiveBits(const Record& r) const {
    u8 bits = 0;
    for (u32 i = 0; i < 2; ++i) {
        if (r.seen[i] != 0 && clock - r.seen[i] < kBitLifeFrames) {
            bits |= static_cast<u8>(1u << i);
        }
    }
    return bits;
}

u8 ScreenAttribution::EffectiveClass(const Record& r) const {
    const u8 live = LiveBits(r);
    return live ? live : r.last_class;
}

ResScale ScreenAttribution::ScaleOf(u8 cls) const {
    switch (cls) {
    case kTop:
        return scales.top;
    case kBottom:
        return scales.bottom;
    default:
        return scales.Max();
    }
}

bool ScreenAttribution::Ambiguous(const Record& r) const {
    return r.ambiguous_frame != 0 && clock - r.ambiguous_frame < kBitLifeFrames;
}

ResScale ScreenAttribution::WantScale(Record& r) {
    const u8 live = LiveBits(r);
    if (live) {
        r.last_class = live;
    }
    if (r.pinned || r.no_low || Ambiguous(r)) {
        return scales.Max();
    }
    const u8 cls = live ? live : (r.last_class ? r.last_class : (opt.prior ? r.prior : 0));
    return ScaleOf(cls);
}

ResScale ScreenAttribution::ScaleForTarget(AttrIv color, AttrIv depth, u32 width, u32 height,
                                           bool shadow) {
    Guard guard{*this};
    ++lookups;
    touched.count = 0;
    touched.clock = clock;
    request_record.reset();
    if (color.Empty() && depth.Empty()) {
        return scales.Max();
    }
    const u8 prior = PriorFor(width, height);
    const bool with_depth = !depth.Empty();
    const auto touch = [&](u16 id) {
        Record& r = records[id];
        r.requested_frame = clock;
        r.filled_mask = 0;
        r.last_used = clock;
        if (touched.count < touched.ids.size()) {
            touched.ids[touched.count++] = id;
        }
    };
    const auto new_target = [&](std::span<const AttrIv> spans) -> std::optional<u16> {
        boost::container::small_vector<AttrIv, 8> joined(spans.begin(), spans.end());
        Coalesce(joined);
        if (joined.empty()) {
            return std::nullopt;
        }
        const auto id = NewRecord(false);
        if (!id) {
            return std::nullopt;
        }
        Record& r = records[*id];
        r.target = true;
        r.prior = prior;
        r.has_depth = with_depth;
        r.no_low = shadow || (with_depth && !opt.can_scale_depth);
        for (const AttrIv& s : joined) {
            if (r.spans.size() < kMaxSpans) {
                // These overlap no record (nothing covered them), so the sorted spans stay
                // disjoint.
                r.spans.push_back(s);
                InsertSorted(s, *id);
            } else {
                AddSpan(*id, s);
            }
        }
        return id;
    };

    IdList hit;
    CollectOverlaps(color, hit);
    CollectOverlaps(depth, hit);
    ResScale s = scales.Max();
    if (hit.empty()) {
        const std::array<AttrIv, 2> spans{color, depth};
        if (const auto id = new_target(spans)) {
            Record& r = records[*id];
            // GammaOS: memory never seen starts at the higher scale; the size prior is only an
            // ambiguity test unless attr_prior=1 (R-pd F5).
            r.scale = opt.prior && prior != 0 && !r.no_low ? ScaleOf(prior) : scales.Max();
            s = r.scale;
            touch(*id);
            request_record = *id;
            if (opt.log) {
                LOG_INFO(Render,
                         "attr: record {} new {:08X}-{:08X} (+depth {:08X}-{:08X}) {}x{} prior {}: "
                         "{}x{}",
                         *id, color.lo, color.hi, depth.lo, depth.hi, width, height,
                         ClassName(prior), s.ToFloat(), r.no_low ? " (stays high)" : "");
            }
        }
    } else {
        s = records[hit[0]].scale;
        const u8 cls = EffectiveClass(records[hit[0]]);
        bool two_classes = false;
        for (const u16 id : hit) {
            s = std::max(s, records[id].scale);
            two_classes = two_classes || EffectiveClass(records[id]) != cls;
        }
        // The parts of the request no record covers.
        boost::container::small_vector<AttrIv, 8> uncovered;
        for (const AttrIv& iv : {color, depth}) {
            if (iv.Empty()) {
                continue;
            }
            boost::container::small_vector<AttrIv, 16> cover;
            for (const u16 id : hit) {
                for (const AttrIv& span : records[id].spans) {
                    if (span.Overlaps(iv)) {
                        cover.push_back(span);
                    }
                }
            }
            Coalesce(cover);
            PAddr pos = iv.lo;
            for (const AttrIv& c : cover) {
                if (c.lo > pos) {
                    uncovered.push_back({pos, std::min(c.lo, iv.hi)});
                }
                pos = std::max(pos, c.hi);
                if (pos >= iv.hi) {
                    break;
                }
            }
            if (pos < iv.hi) {
                uncovered.push_back({pos, iv.hi});
            }
        }
        const bool single_screen = !two_classes && (cls == kTop || cls == kBottom);
        const bool prior_disagrees = prior != 0 && single_screen && cls != prior;
        // GammaOS: a request whose own evidence disagrees with the memory it lands on (memory
        // reused for the other screen at a scene change, a depth buffer shared by both screens,
        // a target grown past its record) takes the higher scale, and the records stay there
        // for a while: the worst case is today's scale, never a soft upscaled screen (R-pd F5).
        const bool ambiguous = !uncovered.empty() || two_classes || prior_disagrees;
        if (ambiguous) {
            s = scales.Max();
        }
        // The records hit are marked used before a new record is made below, so the eviction a
        // full table makes room with never takes one of them.
        for (const u16 id : hit) {
            Record& r = records[id];
            if (ambiguous) {
                if (opt.log && !Ambiguous(r)) {
                    LOG_INFO(Render,
                             "attr: record {} ambiguous at {:08X}-{:08X} {}x{} ({}{}{}): {}x", id,
                             color.lo, color.hi, width, height,
                             uncovered.empty() ? "" : "uncovered memory ",
                             two_classes ? "two classes " : "",
                             prior_disagrees ? "prior disagrees" : "", s.ToFloat());
                }
                r.ambiguous_frame = clock;
            }
            r.target = true;
            if (shadow) {
                r.no_low = true;
            }
            if (with_depth) {
                // A record drawn with depth moves only where the depth can follow (R-pc F6).
                r.has_depth = true;
                if (!opt.can_scale_depth) {
                    r.no_low = true;
                }
            }
            touch(id);
        }
        request_record = hit[0];
        if (ambiguous && !uncovered.empty()) {
            // The uncovered parts become a new record (merged at the higher scale in EndFrame
            // where it overlaps another), never grafted onto one of the records it touches.
            Coalesce(uncovered);
            if (const auto id =
                    new_target(std::span<const AttrIv>(uncovered.data(), uncovered.size()))) {
                Record& r = records[*id];
                r.scale = scales.Max();
                r.ambiguous_frame = clock;
                touch(*id);
            }
        }
    }

    // Kept for the conflict check once the surfaces it returns are known (NoteTargetSurfaces).
    FlushRequest();
    pending_request = Request{{color, depth, AttrIv{}, AttrIv{}}, s};
    return s;
}

void ScreenAttribution::FlushRequest() {
    if (!pending_request) {
        return;
    }
    const Request q = *pending_request;
    pending_request.reset();
    // GammaOS: only distinct requests matter to the conflict check. With the framebuffer memo off
    // (stereo twins) every draw asks again, so a 64-entry open-addressing set per frame keeps the
    // list to distinct requests in constant time (R-pd F9).
    u64 key = Mix(q.scale.Quarters());
    for (const AttrIv& iv : q.ivs) {
        key = Mix(key ^ (u64{iv.lo} << 32 | iv.hi));
    }
    if (!SeenThisFrame(request_set, request_set_clock, key)) {
        if (requests.size() < kMaxRequests) {
            requests.push_back(q);
        } else {
            Overflow("requests");
        }
    }
}

bool ScreenAttribution::SeenThisFrame(std::array<u64, 64>& keys, std::array<u32, 64>& clocks,
                                      u64 key) {
    u32 slot = static_cast<u32>(key) & 63;
    for (u32 probe_count = 0; probe_count < keys.size(); ++probe_count) {
        if (clocks[slot] != clock) {
            clocks[slot] = clock;
            keys[slot] = key;
            return false;
        }
        if (keys[slot] == key) {
            return true;
        }
        slot = (slot + 1) & 63;
    }
    return false; // full: no dedupe for the rest of the frame
}

void ScreenAttribution::NoteTargetSurfaces(AttrIv color_surface, AttrIv depth_surface) {
    Guard guard{*this};
    if (!request_record) {
        return;
    }
    // GammaOS: the cache may hand back a surface larger than the framebuffer (an enclosing one).
    // Its memory joins the record, so two records whose framebuffers share one surface overlap,
    // merge at the higher scale and have their conflicts seen (R-pc F3).
    for (const AttrIv& iv : {color_surface, depth_surface}) {
        if (!iv.Empty()) {
            AddSpan(*request_record, iv);
        }
    }
    if (pending_request) {
        // A surface that is exactly the framebuffer adds nothing to the conflict check.
        Request& q = *pending_request;
        q.ivs[2] = color_surface == q.ivs[0] ? AttrIv{} : color_surface;
        q.ivs[3] = depth_surface == q.ivs[1] ? AttrIv{} : depth_surface;
        FlushRequest();
    }
}

void ScreenAttribution::Touch(Touched& memo_touched) {
    if (memo_touched.clock == clock) {
        return;
    }
    Guard guard{*this};
    memo_touched.clock = clock;
    for (u32 i = 0; i < memo_touched.count; ++i) {
        Record& r = records[memo_touched.ids[i]];
        if (!r.used) {
            continue;
        }
        r.requested_frame = clock;
        r.filled_mask = 0;
        r.last_used = clock;
    }
}

void ScreenAttribution::TextureEdge(AttrIv producer) {
    Guard guard{*this};
    if (!has_target || producer.Empty()) {
        return;
    }
    const AttrIv consumer = !cur_color.Empty() ? cur_color : cur_depth;
    if (consumer.Overlaps(producer)) {
        return; // a draw sampling its own target carries nothing
    }
    const Edge e{consumer, producer};
    if (e.consumer == last_edge.consumer && e.producer == last_edge.producer) {
        return;
    }
    last_edge = e;
    // GammaOS: a draw-heavy title samples the same producers draw after draw (the bind memo
    // misses whenever the cache epoch moved): a 64-entry open-addressing set per frame keeps the
    // edge list to distinct edges in constant time (R-pd F9).
    const u64 key =
        Mix((u64{consumer.lo} << 32 | consumer.hi) ^ Mix(u64{producer.lo} << 32 | producer.hi));
    if (SeenThisFrame(edge_set, edge_set_clock, key)) {
        return;
    }
    ++edges_seen;
    if (edges.size() >= kMaxEdges) {
        Overflow("edges");
        return;
    }
    edges.push_back(e);
}

void ScreenAttribution::Group(std::span<const AttrIv> faces) {
    Guard guard{*this};
    std::array<AttrIv, 6> group{};
    std::copy_n(faces.begin(), std::min<std::size_t>(faces.size(), group.size()), group.begin());
    if (groups.size() < 16) {
        groups.push_back(group);
        fold_needed = true;
    }
}

void ScreenAttribution::Copy(AttrIv dst, AttrIv src) {
    Guard guard{*this};
    if (dst.Empty() || src.Empty()) {
        return;
    }
    // The persisted link, walked back from the screens at every vblank.
    auto it = std::find_if(links.begin(), links.end(), [&](const Link& l) { return l.dst == dst; });
    if (it != links.end()) {
        it->src = src;
        it->last_used = clock;
    } else {
        if (links.size() >= kMaxLinks) {
            Overflow("links");
            // Links into intermediate memory go before links into a shown screen: a static
            // screen's link is refreshed once per vblank, so it is the oldest when 32 copies
            // follow each other within a frame.
            const auto lcd = [&](const Link& l) {
                return l.lcd_frame != 0 && clock - l.lcd_frame < kBitLifeFrames;
            };
            auto victim = links.end();
            for (const bool want_lcd : {false, true}) {
                for (auto l = links.begin(); l != links.end(); ++l) {
                    if (lcd(*l) == want_lcd &&
                        (victim == links.end() || l->last_used < victim->last_used)) {
                        victim = l;
                    }
                }
                if (victim != links.end()) {
                    break;
                }
            }
            if (opt.log) {
                LOG_INFO(Render, "attr: link {:08X}-{:08X} from {:08X}-{:08X} evicted (at the cap)",
                         victim->dst.lo, victim->dst.hi, victim->src.lo, victim->src.hi);
            }
            links.erase(victim);
        }
        links.push_back(Link{dst, src, clock, 0});
    }
    // This frame's propagation: the destination consumes the source.
    if (!opt.tex_edges) {
        return;
    }
    ++edges_seen;
    if (edges.size() >= kMaxEdges) {
        Overflow("edges");
        return;
    }
    edges.push_back(Edge{dst, src});
}

void ScreenAttribution::Root(u8 bit, AttrIv lcd) {
    Guard guard{*this};
    if (lcd.Empty() || (bit != kTop && bit != kBottom)) {
        return;
    }
    for (const auto& [b, iv] : roots) {
        if (b == bit && iv == lcd) {
            return;
        }
    }
    if (roots.size() < 12) {
        roots.push_back({bit, lcd});
    }
}

void ScreenAttribution::NoteDownscale(AttrIv span) {
    Guard guard{*this};
    ++downscale_copies;
    ForEachOverlap(span, [](u16, Record& r) { r.downscaled_this_frame = true; });
}

void ScreenAttribution::NoteFill(AttrIv fill) {
    Guard guard{*this};
    ForEachOverlap(fill, [&](u16 id, Record& r) {
        for (u32 i = 0; i < r.spans.size(); ++i) {
            if (fill.Contains(r.spans[i])) {
                r.filled_mask |= static_cast<u8>(1u << i);
            }
        }
        if (!r.pending_demote || !FilledSinceUse(r) || r.requested_frame == clock) {
            return;
        }
        // GammaOS: every span of the record was filled since its last use, and nothing drew into
        // it yet this frame: the fill dropped its surfaces, the next draw makes them at the lower
        // scale and clears them from the fill. No blit, nothing resampled down (R-pd F11).
        CommitDemotion(id, r, fmt::format("at a fill ({:08X}-{:08X})", fill.lo, fill.hi));
    });
}

bool ScreenAttribution::FilledSinceUse(const Record& r) const {
    return !r.spans.empty() && r.filled_mask == (1u << r.spans.size()) - 1;
}

void ScreenAttribution::CommitDemotion(u16 id, Record& r, std::string_view where) {
    const ResScale from = r.scale;
    r.scale = *r.pending_demote;
    r.pending_demote.reset();
    r.lower_since = 0;
    r.demoted_before = true;
    r.uniform_pending = false;
    ++epoch;
    ++change_count;
    if (opt.log) {
        LOG_INFO(Render, "attr: record {} demoted {}x to {}x {}", id, from.ToFloat(),
                 r.scale.ToFloat(), where);
    }
}

std::span<const ScreenAttribution::Change> ScreenAttribution::EndFrame() {
    Guard guard{*this};
    FlushRequest();
    changes.clear();
    for (Record& r : records) {
        r.changing = false;
    }
    Fold();
    ProcessRoots();
    Propagate();
    FindConflicts();
    Decide();
    Housekeeping();
    ++clock;
    if (clock == 0) {
        clock = 1;
    }
    return changes;
}

std::span<const AttrIv> ScreenAttribution::SpansOf(u16 record) const {
    const Record& r = records[record];
    return {r.spans.data(), r.spans.size()};
}

void ScreenAttribution::Commit(const Change& change, u32 replaced, u64 bytes) {
    Guard guard{*this};
    Record& r = records[change.record];
    if (!r.used) {
        return;
    }
    const bool promotion = change.to > r.scale;
    r.scale = change.to;
    r.changing = false;
    r.uniform_pending = false;
    r.pending_demote.reset();
    r.lower_since = 0;
    // GammaOS: the replacement made surfaces at the new scale that no fill has dropped yet, so
    // fills seen before it no longer clear the way for a demotion.
    r.filled_mask = 0;
    if (promotion && r.demoted_before) {
        // A flip: demoted, then wanted higher again. The demotion wait doubles with each one, and
        // after kPinFlips the record stays at the higher scale.
        r.demoted_before = false;
        ++r.flips;
        if (r.flips >= kPinFlips && !r.pinned) {
            r.pinned = true;
            if (opt.log) {
                LOG_INFO(Render, "attr: record {} pinned at the higher scale after {} flips",
                         change.record, r.flips);
            }
        }
    }
    ++epoch;
    ++change_count;
    replaced_count += replaced;
    if (opt.log) {
        LOG_INFO(Render, "attr: record {} {}x to {}x ({}), replaced {} surfaces ({:.1f} MiB)",
                 change.record, change.from.ToFloat(), change.to.ToFloat(),
                 ClassName(EffectiveClass(r)), replaced,
                 static_cast<double>(bytes) / (1024.0 * 1024.0));
    }
}

void ScreenAttribution::ResetFrame() {
    Fold();
    roots.clear();
    edges.clear();
    requests.clear();
    groups.clear();
    edge_set_clock.fill(0);
    request_set_clock.fill(0);
    pending_request.reset();
    last_edge = {};
    request_record.reset();
    touched.count = 0;
    has_target = false;
    overflowed = false;
    for (Record& r : records) {
        r.downscaled_this_frame = false;
    }
}

void ScreenAttribution::SetSpans(Record& r, std::span<const AttrIv> in) {
    boost::container::small_vector<AttrIv, 2 * kMaxSpans> spans(in.begin(), in.end());
    Coalesce(spans);
    if (spans.size() > kMaxSpans) {
        // Too many pieces: join the closest neighbours (the record covers the gap between them
        // and stays at the higher scale from now on).
        while (spans.size() > kMaxSpans) {
            std::size_t best = 0;
            for (std::size_t i = 1; i + 1 < spans.size(); ++i) {
                if (spans[i + 1].lo - spans[i].hi < spans[best + 1].lo - spans[best].hi) {
                    best = i;
                }
            }
            spans[best].hi = spans[best + 1].hi;
            spans.erase(spans.begin() + static_cast<std::ptrdiff_t>(best) + 1);
        }
        r.pinned = true;
    }
    r.spans.assign(spans.begin(), spans.end());
    r.filled_mask = 0;
}

void ScreenAttribution::MergeInto(u16 into_id, u16 from_id) {
    Record& a = records[into_id];
    Record& b = records[from_id];
    boost::container::small_vector<AttrIv, 2 * kMaxSpans> spans(a.spans.begin(), a.spans.end());
    spans.insert(spans.end(), b.spans.begin(), b.spans.end());
    SetSpans(a, std::span<const AttrIv>(spans.data(), spans.size()));
    if (a.target && b.target) {
        if (a.scale != b.scale || b.uniform_pending) {
            // GammaOS: the merged memory was looked up at two scales. Lookups return the higher
            // one from now on; the surfaces of the lower part are replaced at the next tick
            // (a change to the record's own scale), without hysteresis.
            const ResScale low = std::min({a.uniform_pending ? a.merged_from : a.scale,
                                           b.uniform_pending ? b.merged_from : b.scale});
            a.merged_from = low;
            a.uniform_pending = true;
        }
        a.scale = std::max(a.scale, b.scale);
    } else if (b.target) {
        a.scale = b.scale;
        a.uniform_pending = b.uniform_pending;
        a.merged_from = b.merged_from;
    }
    for (u32 i = 0; i < 2; ++i) {
        a.seen[i] = std::max(a.seen[i], b.seen[i]);
    }
    a.last_class |= b.last_class;
    a.prior |= b.prior;
    a.target = a.target || b.target;
    a.pinned = a.pinned || b.pinned;
    a.has_depth = a.has_depth || b.has_depth;
    a.no_low = a.no_low || b.no_low || (a.has_depth && !opt.can_scale_depth);
    a.flips = std::max(a.flips, b.flips);
    a.downscale_frames = std::max(a.downscale_frames, b.downscale_frames);
    a.downscaled_this_frame = a.downscaled_this_frame || b.downscaled_this_frame;
    a.classified_before = a.classified_before || b.classified_before;
    a.demoted_before = a.demoted_before || b.demoted_before;
    a.last_used = std::max(a.last_used, b.last_used);
    a.requested_frame = std::max(a.requested_frame, b.requested_frame);
    a.ambiguous_frame = std::max(a.ambiguous_frame, b.ambiguous_frame);
    a.lower_since = 0;
    a.pending_demote.reset();
    if (opt.log) {
        LOG_INFO(Render, "attr: records {} and {} merged ({}), at {}x", into_id, from_id,
                 ClassName(EffectiveClass(a)), a.scale.ToFloat());
    }
    if (request_record == from_id) {
        request_record = into_id;
    }
    b.used = false;
    b.spans.clear();
    --used_records;
}

void ScreenAttribution::RebuildSorted() {
    sorted.clear();
    for (u16 id = 0; id < records.size(); ++id) {
        if (!records[id].used) {
            continue;
        }
        for (const AttrIv& s : records[id].spans) {
            sorted.push_back({s, id});
        }
    }
    std::sort(sorted.begin(), sorted.end(),
              [](const auto& a, const auto& b) { return a.first.lo < b.first.lo; });
    fresh.clear();
}

void ScreenAttribution::Fold() {
    if (!fold_needed && groups.empty()) {
        return;
    }
    // GammaOS: step 1 of EndFrame: records whose spans overlap (spans added this frame, or a span
    // that grew) and the faces of one cube become one record. Joining a record's spans to stay
    // within kMaxSpans can make it overlap another one, so this repeats until nothing joins
    // (each round with a join removes a record).
    std::vector<u16> parent(records.size());
    const auto find = [&](u16 x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    };
    const auto unite = [&](u16 x, u16 y) {
        x = find(x);
        y = find(y);
        if (x == y) {
            return false;
        }
        parent[std::max(x, y)] = std::min(x, y);
        return true;
    };
    std::vector<std::pair<AttrIv, u16>> all;
    for (u32 round = 0; round <= kMaxRecords; ++round) {
        for (u16 i = 0; i < parent.size(); ++i) {
            parent[i] = i;
        }
        all.clear();
        for (u16 id = 0; id < records.size(); ++id) {
            if (records[id].used) {
                for (const AttrIv& s : records[id].spans) {
                    all.push_back({s, id});
                }
            }
        }
        std::sort(all.begin(), all.end(),
                  [](const auto& a, const auto& b) { return a.first.lo < b.first.lo; });
        bool united = false;
        PAddr cur_hi = 0;
        std::optional<u16> cur;
        for (const auto& [span, id] : all) {
            if (cur && span.lo < cur_hi) {
                united = unite(*cur, id) || united;
                cur_hi = std::max(cur_hi, span.hi);
            } else {
                cur = id;
                cur_hi = span.hi;
            }
        }
        if (round == 0) {
            for (const auto& group : groups) {
                std::optional<u16> first;
                for (const AttrIv& face : group) {
                    for (const auto& [span, id] : all) {
                        if (!span.Overlaps(face)) {
                            continue;
                        }
                        if (first) {
                            united = unite(*first, id) || united;
                        } else {
                            first = id;
                        }
                    }
                }
            }
        }
        if (!united) {
            break;
        }
        for (u16 id = 0; id < records.size(); ++id) {
            if (records[id].used && find(id) != id) {
                MergeInto(find(id), id);
            }
        }
    }
    // A span added this frame may overlap or touch one of its own record's: join them, so the
    // sorted spans are disjoint (joining covers no new memory, so no record overlaps another).
    for (Record& r : records) {
        if (!r.used) {
            continue;
        }
        boost::container::static_vector<AttrIv, kMaxSpans> spans = r.spans;
        Coalesce(spans);
        if (spans.size() != r.spans.size()) {
            SetSpans(r, std::span<const AttrIv>(spans.data(), spans.size()));
        }
    }
    RebuildSorted();
    groups.clear();
    fold_needed = false;
}

void ScreenAttribution::Stamp(AttrIv iv, u32 bit_index, u32 value, u32 hop) {
    // hop: links walked back from the shown memory, kEdgeHop for a texture or copy edge.
    const auto how = [&] {
        return hop == kEdgeHop ? std::string("an edge") : fmt::format("hop {}", hop);
    };
    IdList ids;
    CollectOverlaps(iv, ids);
    if (ids.empty()) {
        // A passive record, so the walk and the propagation can pass through this memory.
        const auto id = NewRecord(true);
        if (!id) {
            return;
        }
        Record& r = records[*id];
        r.spans.push_back(iv);
        r.seen[bit_index] = value;
        InsertSorted(iv, *id);
        if (opt.log) {
            LOG_INFO(Render, "attr: record {} passive {:08X}-{:08X} reached by the {} screen ({})",
                     *id, iv.lo, iv.hi, bit_index == 0 ? "top" : "bottom", how());
        }
        return;
    }
    for (const u16 id : ids) {
        Record& r = records[id];
        r.last_used = clock;
        if (r.seen[bit_index] >= value) {
            continue;
        }
        const bool was_live = r.seen[bit_index] != 0 && clock - r.seen[bit_index] < kBitLifeFrames;
        r.seen[bit_index] = value;
        if (opt.log && !was_live && r.target) {
            LOG_INFO(Render, "attr: the {} screen reaches record {} through {:08X}-{:08X} ({})",
                     bit_index == 0 ? "top" : "bottom", id, iv.lo, iv.hi, how());
        }
    }
}

void ScreenAttribution::ProcessRoots() {
    // GammaOS: step 2: every record a shown screen's memory overlaps gets that screen's bit, and
    // so does the memory the persisted copy links say it was written from, up to kMaxHops back.
    // The walk starts from what is shown, so a static screen keeps its targets stamped and any
    // number of rotating buffers is fine.
    for (const auto& [bit, lcd] : roots) {
        const u32 bi = bit == kTop ? 0 : 1;
        Stamp(lcd, bi, clock, 0);
        boost::container::small_vector<AttrIv, 8> frontier{lcd};
        boost::container::small_vector<AttrIv, 8> next;
        u32 visited = 0;
        for (u32 hop = 1; hop <= kMaxHops && !frontier.empty(); ++hop) {
            next.clear();
            for (u32 k = 0; k < links.size(); ++k) {
                if ((visited & (1u << k)) != 0) {
                    continue;
                }
                Link& l = links[k];
                const bool reached =
                    std::any_of(frontier.begin(), frontier.end(),
                                [&](const AttrIv& f) { return f.Overlaps(l.dst); });
                if (!reached) {
                    continue;
                }
                visited |= 1u << k;
                l.last_used = clock;
                if (hop == 1) {
                    l.lcd_frame = clock;
                }
                const AttrIv src = l.src;
                Stamp(src, bi, clock, hop);
                next.push_back(src);
            }
            std::swap(frontier, next);
        }
    }
}

void ScreenAttribution::Propagate() {
    // GammaOS: step 3: a producer sampled by a draw into (or copied into) memory that feeds a
    // screen feeds it too. The edges are walked newest first (a producer is drawn before the
    // draws that sample it, so one pass reaches shadow map, scene target, screen), twice for
    // edges recorded out of order. Edges only add bits.
    if (!opt.tex_edges || edges.empty()) {
        return;
    }
    for (u32 pass = 0; pass < 2; ++pass) {
        for (auto it = edges.rbegin(); it != edges.rend(); ++it) {
            std::array<u32, 2> best{};
            ForEachOverlap(it->consumer, [&](u16, Record& r) {
                for (u32 i = 0; i < 2; ++i) {
                    if (r.seen[i] != 0 && clock - r.seen[i] < kBitLifeFrames) {
                        best[i] = std::max(best[i], r.seen[i]);
                    }
                }
            });
            for (u32 i = 0; i < 2; ++i) {
                if (best[i] != 0) {
                    Stamp(it->producer, i, best[i], kEdgeHop);
                }
            }
        }
    }
}

void ScreenAttribution::FindConflicts() {
    // GammaOS: step 4: one memory requested at two scales in one frame (surfaces at both, a blit
    // between them at every use) pins every record it touches at the higher scale.
    conflict_items.clear();
    for (const Request& q : requests) {
        for (const AttrIv& iv : q.ivs) {
            if (!iv.Empty()) {
                conflict_items.push_back({iv, q.scale});
            }
        }
    }
    std::sort(conflict_items.begin(), conflict_items.end(),
              [](const auto& a, const auto& b) { return a.first.lo < b.first.lo; });
    const std::size_t n = conflict_items.size();
    for (std::size_t i = 0; i < n;) {
        std::size_t j = i;
        PAddr hi = conflict_items[i].first.hi;
        ResScale low = conflict_items[i].second;
        ResScale high = low;
        while (j + 1 < n && conflict_items[j + 1].first.lo < hi) {
            ++j;
            hi = std::max(hi, conflict_items[j].first.hi);
            low = std::min(low, conflict_items[j].second);
            high = std::max(high, conflict_items[j].second);
        }
        if (low != high) {
            boost::container::small_vector<AttrIv, 16> pin;
            if (j - i + 1 > 64) {
                pin.push_back({conflict_items[i].first.lo, hi});
            } else {
                for (std::size_t a = i; a <= j; ++a) {
                    for (std::size_t b = a + 1; b <= j; ++b) {
                        if (conflict_items[a].second != conflict_items[b].second &&
                            conflict_items[a].first.Overlaps(conflict_items[b].first)) {
                            pin.push_back(conflict_items[a].first);
                            pin.push_back(conflict_items[b].first);
                        }
                    }
                }
            }
            for (const AttrIv& iv : pin) {
                ForEachOverlap(iv, [&](u16 id, Record& r) {
                    if (r.pinned) {
                        return;
                    }
                    r.pinned = true;
                    if (opt.log) {
                        LOG_INFO(Render,
                                 "attr: conflict {:08X}-{:08X} at {}x and {}x in frame {}: record "
                                 "{} pinned at the higher scale",
                                 iv.lo, iv.hi, low.ToFloat(), high.ToFloat(), clock, id);
                    }
                });
            }
        }
        i = j + 1;
    }
    // A render target refilled from a higher scale frame after frame: the same memory is produced
    // at two scales (churn).
    for (u16 id = 0; id < records.size(); ++id) {
        Record& r = records[id];
        if (!r.used) {
            continue;
        }
        if (!r.downscaled_this_frame) {
            r.downscale_frames = 0;
            continue;
        }
        r.downscaled_this_frame = false;
        if (++r.downscale_frames >= kDownscalePinFrames && !r.pinned) {
            r.pinned = true;
            if (opt.log) {
                LOG_INFO(Render,
                         "attr: record {} refilled from a higher scale {} frames in a row, "
                         "pinned at the higher scale",
                         id, r.downscale_frames);
            }
        }
    }
}

void ScreenAttribution::Decide() {
    // GammaOS: step 5. Promotion at once (quality first), demotion after the wait and then at the
    // next fill that covers the record (NoteFill), or below when fills already covered it after
    // its last use.
    for (u16 id = 0; id < records.size(); ++id) {
        Record& r = records[id];
        if (!r.used) {
            continue;
        }
        const ResScale want = WantScale(r);
        if (!r.target) {
            continue;
        }
        const u8 cls = EffectiveClass(r);
        if (opt.log && cls != r.logged_class) {
            r.logged_class = cls;
            LOG_INFO(Render, "attr: record {} class {}{}, wants {}x (at {}x)", id, ClassName(cls),
                     r.pinned ? " (pinned)" : (r.no_low ? " (stays high)" : ""), want.ToFloat(),
                     r.scale.ToFloat());
        }
        bool blocked = false;
        if (want > r.scale) {
            r.pending_demote.reset();
            r.lower_since = 0;
            changes.push_back(Change{id, r.scale, want});
            r.changing = true;
        } else {
            if (r.uniform_pending) {
                changes.push_back(Change{id, r.merged_from, r.scale});
                r.changing = true;
            }
            if (want < r.scale) {
                // None for a record's first classification (it started at the higher scale only
                // because nothing was known), else 60 frames doubling with every flip. A frame
                // whose evidence overflowed a cap decides no demotion (R-pc F10).
                const u32 wait =
                    r.classified_before ? (kDemoteFrames << std::min<u32>(r.flips, 5)) : 0;
                if (r.lower_since == 0) {
                    r.lower_since = clock;
                }
                blocked = overflowed;
                if (clock - r.lower_since >= wait && !overflowed &&
                    (!r.pending_demote || *r.pending_demote != want)) {
                    r.pending_demote = want;
                    if (opt.log) {
                        LOG_INFO(Render,
                                 "attr: record {} to be demoted {}x to {}x at its next fill "
                                 "(wanted for {} frames)",
                                 id, r.scale.ToFloat(), want.ToFloat(), clock - r.lower_since);
                    }
                }
                // GammaOS: a game that clears its targets after the frame's last draw into them
                // (the fills for the next frame at the end of this one) has every span filled
                // after the record's last use, but the record was used in that frame, so NoteFill
                // held the demotion back: committed there, a later draw of the same frame would
                // have asked for the other scale. No draw follows the end of the frame, and the
                // fills dropped the surfaces, so it is committed here. Without this such a game
                // never got a demotion: the next frame's first draw clears the fill marks again.
                if (r.pending_demote && !r.changing && FilledSinceUse(r)) {
                    CommitDemotion(id, r, "at the end of the frame (filled after its last use)");
                }
            } else {
                r.lower_since = 0;
                r.pending_demote.reset();
            }
        }
        // A first classification an overflow kept from acting stays the first one.
        if (!blocked && (cls != 0 || (opt.prior && r.prior != 0))) {
            r.classified_before = true;
        }
    }
}

void ScreenAttribution::Housekeeping() {
    // GammaOS: step 6. Records and links unused for kEvictFrames go (a target record only while
    // nothing of it sits at a scale of its own), and a few slots stay free so a new target never
    // waits for one.
    for (u16 id = 0; id < records.size(); ++id) {
        const Record& r = records[id];
        if (r.used && clock - r.last_used >= kEvictFrames && Evictable(r)) {
            Evict(id, "unused");
        }
    }
    links.erase(std::remove_if(links.begin(), links.end(),
                               [&](const Link& l) {
                                   if (clock - l.last_used < kEvictFrames) {
                                       return false;
                                   }
                                   // GammaOS: every eviction is logged (R-pd F12).
                                   if (opt.log) {
                                       LOG_INFO(Render,
                                                "attr: link {:08X}-{:08X} from {:08X}-{:08X} "
                                                "evicted (unused {} frames)",
                                                l.dst.lo, l.dst.hi, l.src.lo, l.src.hi,
                                                clock - l.last_used);
                                   }
                                   return true;
                               }),
                links.end());
    constexpr u32 Headroom = 8;
    while (used_records > kMaxRecords - Headroom && EvictOne(true)) {
    }
    roots.clear();
    edges.clear();
    requests.clear();
    groups.clear();
    last_edge = {};
    request_record.reset();
    overflowed = false;
    if (opt.log && ++summary_frames >= kSummaryFrames) {
        LogSummary();
    }
}

void ScreenAttribution::LogSummary() {
    u32 top = 0, bottom = 0, both = 0, none = 0, passive = 0, pinned = 0, ambiguous = 0;
    for (const Record& r : records) {
        if (!r.used) {
            continue;
        }
        if (!r.target) {
            ++passive;
            continue;
        }
        switch (EffectiveClass(r)) {
        case kTop:
            ++top;
            break;
        case kBottom:
            ++bottom;
            break;
        case kTop | kBottom:
            ++both;
            break;
        default:
            ++none;
            break;
        }
        pinned += r.pinned ? 1 : 0;
        ambiguous += Ambiguous(r) ? 1 : 0;
    }
    const u32 frames = std::max<u32>(summary_frames, 1);
    LOG_INFO(
        Render,
        "attr: summary {} frames: {} records (top {}, bottom {}, both {}, none {}, passive {}), "
        "pinned {}, ambiguous {}, changes {}, replaced {}, downscale copies {}, edges "
        "{}/frame, lookups {}/frame, {} us/frame, peak records {}, links {}",
        frames, used_records, top, bottom, both, none, passive, pinned, ambiguous, change_count,
        replaced_count, downscale_copies, edges_seen / frames, lookups / frames,
        time_ns / 1000 / frames, peak_records, links.size());
    summary_frames = 0;
    change_count = 0;
    replaced_count = 0;
    downscale_copies = 0;
    edges_seen = 0;
    lookups = 0;
    time_ns = 0;
}

std::optional<ResScale> ScreenAttribution::RecordScale(u16 id) const {
    if (id >= records.size() || !records[id].used) {
        return std::nullopt;
    }
    return records[id].scale;
}

std::optional<u16> ScreenAttribution::RecordAt(PAddr addr) {
    std::optional<u16> found;
    ForEachOverlap(AttrIv{addr, addr + 1}, [&](u16 id, Record&) {
        if (!found) {
            found = id;
        }
    });
    return found;
}

bool ScreenAttribution::Pinned(u16 id) const {
    return id < records.size() && records[id].used && records[id].pinned;
}

bool ScreenAttribution::HasPendingDemotion(u16 id) const {
    return id < records.size() && records[id].used && records[id].pending_demote.has_value();
}

const char* ScreenAttribution::CheckInvariants() const {
    u32 used = 0;
    for (const Record& r : records) {
        if (!r.used) {
            continue;
        }
        ++used;
        if (r.spans.empty() || r.spans.size() > kMaxSpans) {
            return "a record has no spans or too many";
        }
        for (const AttrIv& s : r.spans) {
            if (s.Empty()) {
                return "a record has an empty span";
            }
        }
        if (r.target && r.scale != scales.top && r.scale != scales.bottom) {
            return "a target record is at neither screen's scale";
        }
    }
    if (used != used_records) {
        return "used_records is off";
    }
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        const auto& [span, id] = sorted[i];
        if (id >= records.size() || !records[id].used) {
            return "a sorted span names a record that is gone";
        }
        if (i + 1 < sorted.size() && span.hi > sorted[i + 1].first.lo) {
            return "the sorted spans overlap or are out of order";
        }
        const auto& spans = records[id].spans;
        if (std::none_of(spans.begin(), spans.end(),
                         [&](const AttrIv& s) { return s.Contains(span); })) {
            return "a sorted span is outside its record";
        }
    }
    for (const auto& [span, id] : fresh) {
        if (id >= records.size() || !records[id].used) {
            return "a fresh span names a record that is gone";
        }
    }
    // Every span of every record can be found: by the sorted spans and this frame's together.
    for (u16 id = 0; id < records.size(); ++id) {
        if (!records[id].used) {
            continue;
        }
        for (const AttrIv& s : records[id].spans) {
            boost::container::small_vector<AttrIv, 16> cover;
            for (const auto& [span, owner] : sorted) {
                if (owner == id && span.Overlaps(s)) {
                    cover.push_back(span);
                }
            }
            for (const auto& [span, owner] : fresh) {
                if (owner == id && span.Overlaps(s)) {
                    cover.push_back(span);
                }
            }
            Coalesce(cover);
            if (cover.size() != 1 || !cover[0].Contains(s)) {
                return "a record span cannot be found";
            }
        }
    }
    return nullptr;
}

} // namespace VideoCore
