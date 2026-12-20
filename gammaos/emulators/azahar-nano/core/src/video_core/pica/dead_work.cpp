// Copyright 2026 GammaOS
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <fmt/format.h>
#include <xxhash.h>
#include "common/gammaos_tweak.h"
#include "common/logging/log.h"
#include "common/settings.h"
#include "video_core/host_gpu_lag.h"
#include "video_core/pica/dead_work.h"
#include "video_core/pica/regs_external.h"
#include "video_core/pica/regs_internal.h"
#ifdef ANDROID
#include <sys/system_properties.h>
#endif

namespace Pica {

namespace {

// Signature tokens for framebuffer addresses, which rotate from frame to frame.
constexpr u64 TOKEN_TOP_LEFT = 1ull << 40;
constexpr u64 TOKEN_TOP_RIGHT = 2ull << 40;
constexpr u64 TOKEN_BOTTOM = 3ull << 40;

constexpr u64 SIG_DRAW = 1, SIG_IMMEDIATE = 2, SIG_TRANSFER = 3, SIG_COPY = 4, SIG_FILL = 5,
              SIG_CPU_READ = 6;

constexpr u32 MAX_VIOLATIONS = 3;
// Frames of learning without a learned frame before resting, and the rest's length.
constexpr u32 LEARN_FRAMES = 300;
constexpr u32 DORMANT_FRAMES = 3600;

bool PropEnabled() {
#ifdef ANDROID
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("persist.gammaos.azahar_nano.dead_work", v);
        return v[0] != '0';
    }();
    return on;
#else
    return true;
#endif
}

template <typename T>
u64 Hash(u64 seed, const T& value) {
    return XXH3_64bits_withSeed(&value, sizeof(value), seed);
}

boost::icl::right_open_interval<u64, std::less> MakeRange(u64 addr, u64 size) {
    return boost::icl::right_open_interval<u64, std::less>(addr, addr + std::max<u64>(size, 1));
}

} // namespace

namespace {
// What the bookkeeping costs, for the log: time inside the vblank step and the number of
// draws that went through the hook, reported every 600 vblanks. (The hook itself is not
// timed: two clock reads a draw cost as much as the hook's own work, measured.)
u64 cost_vblank_ns = 0, cost_draws = 0, cost_vblanks = 0;
// The same span in game frames: draws the game issued, left out, cut to some of their rows
u64 span_frames = 0, span_draws = 0, span_left_out = 0, span_cut = 0;
struct CostTimer {
    explicit CostTimer(u64& sum_) : sum{sum_}, t0{std::chrono::steady_clock::now()} {}
    ~CostTimer() {
        sum += std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now() - t0)
                   .count();
    }
    u64& sum;
    std::chrono::steady_clock::time_point t0;
};
} // namespace

bool DeadWork::Enabled() const {
    // GammaOS: 3D shown on some panel (Settings::StereoShown), not the raw mode: a mode with no
    // panel named shows no 3D, so the right eye's work is still dead then.
    return PropEnabled() && !test_off && mode != Mode::Off && mode != Mode::Dormant &&
           Settings::values.disable_right_eye_render.GetValue() && !Settings::StereoShown() &&
           Settings::values.mono_render_option.GetValue() == Settings::MonoRenderOption::LeftEye;
}

static bool PhaseOn() {
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.dead_work_phase", v);
        return v[0] != '0';
    }();
    return on;
}

u64 DeadWork::Normalize(PAddr addr) const {
    for (std::size_t i = 0; i < fb_addrs.size(); i += 2) {
        if (fb_addrs[i] == addr) {
            return fb_addrs[i + 1];
        }
    }
    return addr;
}

void DeadWork::NoteBuffer(PAddr base, u64 row_bytes, u32 height) {
    for (KnownBuffer& known : known_buffers) {
        if (known.base == base) {
            known.row_bytes = row_bytes;
            known.height = height;
            return;
        }
    }
    known_buffers[known_next++ % known_buffers.size()] = KnownBuffer{base, row_bytes, height};
}

void DeadWork::AddTargets(const RegsInternal& regs, Op& op) {
    // A draw reads what it blends with and depth tests against. A buffer counts only when the
    // draw can touch it: games leave the scene's depth buffer bound for flat passes.
    const auto& fb = regs.framebuffer.framebuffer;
    const auto& om = regs.framebuffer.output_merger;
    const u64 area = static_cast<u64>(fb.GetWidth()) * fb.GetHeight();
    const bool shadow = regs.framebuffer.IsShadowRendering();
    const PAddr color = fb.GetColorBufferPhysicalAddress();
    const bool color_used = shadow || om.red_enable || om.green_enable || om.blue_enable ||
                            om.alpha_enable;
    // A draw touches only the rows of its viewport (triangles are clipped to it). A game that
    // keeps both eye images in one buffer, one above the other, and draws them turn by turn
    // (Xenoblade Chronicles 3D) then has draws that never reach the rows the displayed eye
    // is read from. Rows are stored from the top of the picture down: viewport line y is row
    // height - 1 - y of the buffer.
    const u64 width = fb.GetWidth();
    const u64 height = fb.GetHeight();
    u64 row_first = 0, row_end = height;
    {
        const auto viewport = regs.rasterizer.GetViewportRect();
        const s64 low = std::clamp<s64>(std::min(viewport.bottom, viewport.top), 0,
                                        static_cast<s64>(height));
        const s64 high = std::clamp<s64>(std::max(viewport.bottom, viewport.top), 0,
                                         static_cast<s64>(height));
        if (high > low) {
            // (buffers are stored in tiles of 8 by 8 pixels: whole bands of 8 rows)
            row_first = (height - static_cast<u64>(high)) & ~7ull;
            row_end = std::min<u64>(height, (height - static_cast<u64>(low) + 7) & ~7ull);
        }
    }
    op.target_height = static_cast<u32>(height);
    op.row_first = static_cast<u32>(row_first);
    {
        const auto viewport = regs.rasterizer.GetViewportRect();
        op.column_lo = std::min(viewport.left, viewport.right);
        op.column_hi = std::max(viewport.left, viewport.right);
    }
    op.alpha_tested = om.alpha_test.enable &&
                      om.alpha_test.func != FramebufferRegs::CompareFunc::Always;
    const auto rows = [&](PAddr base, u64 bytes_per_pixel) {
        return MakeRange(base + static_cast<PAddr>(row_first * width * bytes_per_pixel),
                         (row_end - row_first) * width * bytes_per_pixel);
    };
    if (color != 0 && color_used) {
        const auto r = shadow ? MakeRange(color, area * FramebufferRegs::BytesPerColorPixel(
                                                            fb.color_format))
                              : rows(color, FramebufferRegs::BytesPerColorPixel(fb.color_format));
        op.writes.push_back(r);
        if (shadow) {
            op.reads.push_back(r);
        } else {
            op.self_color = r;
            op.color_row_bytes = width * FramebufferRegs::BytesPerColorPixel(fb.color_format);
            NoteBuffer(color, op.color_row_bytes, static_cast<u32>(height));
        }
    }
    const PAddr depth = fb.GetDepthBufferPhysicalAddress();
    const bool depth_used = !shadow && (om.depth_test_enable || om.depth_write_enable ||
                                        (regs.framebuffer.HasStencil() && om.stencil_test.enable));
    if (depth != 0 && depth_used) {
        const auto r = rows(depth, FramebufferRegs::BytesPerDepthPixel(fb.depth_format));
        op.writes.push_back(r);
        op.self_depth = r;
        op.depth_row_bytes = width * FramebufferRegs::BytesPerDepthPixel(fb.depth_format);
        NoteBuffer(depth, op.depth_row_bytes, static_cast<u32>(height));
    }
}

namespace {
// Bytes a texel of a format that is stored pixel by pixel, 0 for the others.
u64 PlainTexelBytes(TexturingRegs::TextureFormat format) {
    using Format = TexturingRegs::TextureFormat;
    switch (format) {
    case Format::RGBA8:
        return 4;
    case Format::RGB8:
        return 3;
    case Format::RGB5A1:
    case Format::RGB565:
    case Format::RGBA4:
        return 2;
    default:
        return 0;
    }
}
constexpr PAddr VideoMemoryBegin = 0x18000000;
constexpr PAddr VideoMemoryEnd = 0x18600000;
} // namespace

bool DeadWork::WantsRowMap(const RegsInternal& regs, u32 num_vertices) const {
    if (num_vertices != 6 || !Enabled()) {
        return false;
    }
    const auto& tex = regs.texturing;
    const PAddr addr = tex.texture0.GetPhysicalAddress();
    return tex.main_config.texture0_enable && addr >= VideoMemoryBegin && addr < VideoMemoryEnd &&
           tex.texture0.type == TexturingRegs::TextureConfig::Texture2D &&
           PlainTexelBytes(tex.texture0_format) != 0;
}

bool DeadWork::OnDraw(const RegsInternal& regs, u32 num_vertices, bool is_indexed,
                      const RowMap* map) {
    restrict_pending = false;
    if (!Enabled()) {
        return false;
    }
    cost_draws++;
    const auto& fb = regs.framebuffer.framebuffer;
    const u64 area = static_cast<u64>(fb.GetWidth()) * fb.GetHeight();
    const PAddr color = fb.GetColorBufferPhysicalAddress();
    const PAddr depth = fb.GetDepthBufferPhysicalAddress();
    Op op{};
    u64 sig = Hash(SIG_DRAW, num_vertices | (is_indexed ? 1ull << 32 : 0));
    sig = Hash(sig, Normalize(color));
    sig = Hash(sig, Normalize(depth));
    sig = Hash(sig, area);
    {
        // (the rows it can reach are part of what the draw is: see AddTargets)
        const auto viewport = regs.rasterizer.GetViewportRect();
        sig = Hash(sig, (static_cast<u64>(static_cast<u32>(viewport.bottom)) << 32) |
                            static_cast<u32>(viewport.top));
    }
    AddTargets(regs, op);
    // The vertex arrays (and the index array) are read from memory. An indexed draw may reach
    // any vertex an index can name; every loader's range is taken up to that bound.
    {
        const auto& va = regs.pipeline.vertex_attributes;
        const PAddr base = va.GetPhysicalBaseAddress();
        const u64 count = is_indexed ? 65536 : static_cast<u64>(num_vertices);
        for (u32 i = 0; i < va.GetNumTotalAttributes() && i < 12; i++) {
            const auto& loader = va.attribute_loaders[i];
            if (loader.component_count == 0 || loader.byte_count == 0) {
                continue;
            }
            op.reads.push_back(MakeRange(base + loader.data_offset,
                                         static_cast<u64>(loader.byte_count) * count));
        }
        if (is_indexed) {
            op.reads.push_back(MakeRange(base + regs.pipeline.index_array.offset,
                                         static_cast<u64>(num_vertices) * 2));
        }
    }
    const auto& tex = regs.texturing;
    u32 unit = 0;
    for (const auto& t : tex.GetTextures()) {
        const u32 this_unit = unit++;
        if (!t.enabled) {
            continue;
        }
        // Over-estimated: 8 bytes a texel covers every format and its mipmaps.
        const u64 size = static_cast<u64>(t.config.width) * t.config.height * 8;
        const PAddr addr = t.config.GetPhysicalAddress();
        if (this_unit == 0 && map && map->valid && op.color_row_bytes != 0) {
            // Read line by line through the map: the analysis takes the texture rows under
            // the target rows that are needed.
            op.map = *map;
            op.map_base = addr;
            op.map_row_bytes = static_cast<u64>(t.config.width) * PlainTexelBytes(t.format);
            op.map_height = t.config.height;
            op.map_linear = t.config.mag_filter != TexturingRegs::TextureConfig::Nearest ||
                            t.config.min_filter != TexturingRegs::TextureConfig::Nearest;
            sig = Hash(sig, addr);
            continue;
        }
        op.reads.push_back(MakeRange(addr, size));
        sig = Hash(sig, addr);
    }
    if (tex.main_config.texture0_enable &&
        (tex.texture0.type == TexturingRegs::TextureConfig::TextureCube ||
         tex.texture0.type == TexturingRegs::TextureConfig::ShadowCube)) {
        const u64 size = static_cast<u64>(tex.texture0.width) * tex.texture0.height * 8;
        for (u32 face = 1; face < 6; face++) {
            const PAddr addr =
                tex.GetCubePhysicalAddress(static_cast<TexturingRegs::CubeFace>(face));
            op.reads.push_back(MakeRange(addr, size));
            sig = Hash(sig, addr);
        }
    }
    if (map && map->valid && map->full_width && op.color_row_bytes != 0) {
        using BlendFactor = FramebufferRegs::BlendFactor;
        using BlendEquation = FramebufferRegs::BlendEquation;
        const auto& om = regs.framebuffer.output_merger;
        const auto& blend = om.alpha_blending;
        const bool replaces =
            om.alphablend_enable
                ? (blend.blend_equation_rgb == BlendEquation::Add &&
                   blend.blend_equation_a == BlendEquation::Add &&
                   blend.factor_source_rgb == BlendFactor::One &&
                   blend.factor_dest_rgb == BlendFactor::Zero &&
                   blend.factor_source_a == BlendFactor::One &&
                   blend.factor_dest_a == BlendFactor::Zero)
                : om.logic_op == FramebufferRegs::LogicOp::Copy;
        // (a scissor that holds the whole viewport cuts nothing away; its corners are the
        // first and the last pixel kept)
        const auto& scissor = regs.rasterizer.scissor_test;
        const auto viewport = regs.rasterizer.GetViewportRect();
        const bool scissor_open =
            scissor.mode == RasterizerRegs::ScissorMode::Disabled ||
            (scissor.mode == RasterizerRegs::ScissorMode::Include &&
             static_cast<s32>(scissor.x1) <= std::min(viewport.left, viewport.right) &&
             static_cast<s32>(scissor.x2) + 1 >= std::max(viewport.left, viewport.right) &&
             static_cast<s32>(scissor.y1) <= std::min(viewport.bottom, viewport.top) &&
             static_cast<s32>(scissor.y2) + 1 >= std::max(viewport.bottom, viewport.top));
        const bool unconditional =
            !om.depth_test_enable && !om.stencil_test.enable &&
            (!om.alpha_test.enable || om.alpha_test.func == FramebufferRegs::CompareFunc::Always) &&
            om.red_enable && om.green_enable && om.blue_enable && om.alpha_enable &&
            regs.framebuffer.framebuffer.allow_color_write != 0 &&
            om.fragment_operation_mode == FramebufferRegs::FragmentOperationMode::Default &&
            scissor_open &&
            regs.rasterizer.cull_mode == RasterizerRegs::CullMode::KeepAll &&
            (!regs.rasterizer.clip_enable || map->clip_free);
        op.fill_why =
            (replaces ? 0 : 1) | (om.depth_test_enable ? 2 : 0) | (om.stencil_test.enable ? 4 : 0) |
            (om.alpha_test.enable && om.alpha_test.func != FramebufferRegs::CompareFunc::Always
                 ? 8 : 0) |
            (om.red_enable && om.green_enable && om.blue_enable && om.alpha_enable ? 0 : 16) |
            (regs.framebuffer.framebuffer.allow_color_write != 0 ? 0 : 32) |
            (om.fragment_operation_mode == FramebufferRegs::FragmentOperationMode::Default ? 0 : 64) |
            (scissor_open ? 0 : 128) |
            (regs.rasterizer.cull_mode == RasterizerRegs::CullMode::KeepAll ? 0 : 256) |
            (regs.rasterizer.clip_enable && !map->clip_free ? 512 : 0);
        if (replaces && unconditional) {
            op.fills_lines = true;
            op.fill_lo = static_cast<s32>(std::ceil(map->y_lo - 0.01f));
            op.fill_hi = static_cast<s32>(std::floor(map->y_hi + 0.01f));
        }
    }
    op.signature = sig;
    op.kind = 'D';
    return Process(std::move(op));
}

void DeadWork::OnImmediateDraw(const RegsInternal& regs) {
    if (!Enabled()) {
        return;
    }
    // Recorded like a draw that is never skipped, once per run of immediate triangles.
    const auto& fb = regs.framebuffer.framebuffer;
    const PAddr color = fb.GetColorBufferPhysicalAddress();
    const u64 sig = Hash(Hash(SIG_IMMEDIATE, Normalize(color)),
                         Normalize(fb.GetDepthBufferPhysicalAddress()));
    if (!current_sigs.empty() && current_sigs.back() == sig) {
        return;
    }
    Op op{};
    AddTargets(regs, op);
    for (const auto& t : regs.texturing.GetTextures()) {
        if (t.enabled) {
            op.reads.push_back(MakeRange(t.config.GetPhysicalAddress(),
                                         static_cast<u64>(t.config.width) * t.config.height * 8));
        }
    }
    op.signature = sig;
    op.kind = 'I';
    op.always_live = true;
    Process(std::move(op));
}

bool DeadWork::OnTransfer(const DisplayTransferConfig& config) {
    if (!Enabled()) {
        return false;
    }
    Op op{};
    const PAddr in = config.GetPhysicalInputAddress();
    const PAddr out = config.GetPhysicalOutputAddress();
    u64 sig;
    if (config.is_texture_copy) {
        const u64 size = config.texture_copy.size & ~0xFu;
        const u64 in_w = config.texture_copy.input_width * 16ull;
        const u64 in_gap = config.texture_copy.input_gap * 16ull;
        const u64 out_w = config.texture_copy.output_width * 16ull;
        const u64 out_gap = config.texture_copy.output_gap * 16ull;
        const bool in_packed = in_gap == 0 || in_w == 0 || in_w >= size;
        const bool out_packed = out_gap == 0 || out_w == 0 || out_w >= size;
        const u64 in_span = in_packed ? size : (size + in_w - 1) / in_w * (in_w + in_gap);
        const u64 out_span = out_packed ? size : (size + out_w - 1) / out_w * (out_w + out_gap);
        op.reads.push_back(MakeRange(in, in_span));
        if (out_packed) {
            op.kills.push_back(MakeRange(out, size));
        } else if (size / out_w <= 4096) {
            // With gaps only the lines are written; the bytes between them keep their content.
            for (u64 done = 0; done < size; done += out_w) {
                const u64 line = done / out_w;
                op.kills.push_back(
                    MakeRange(out + line * (out_w + out_gap), std::min(out_w, size - done)));
            }
        }
        // A copy writes exactly the bytes it overwrites (whole span if the lines are too many
        // to list, which only keeps more work).
        if (op.kills.empty()) {
            op.writes.push_back(MakeRange(out, out_span));
        } else {
            op.writes = op.kills;
        }
        sig = Hash(Hash(Hash(SIG_COPY, Normalize(in)), Normalize(out)),
                   (size << 32) ^ (config.texture_copy.input_size) ^
                       (static_cast<u64>(config.texture_copy.output_size) << 16));
    } else {
        const u64 in_size = static_cast<u64>(config.input_width.Value()) *
                            config.input_height.Value() * BytesPerPixel(config.input_format);
        const u64 out_size = static_cast<u64>(config.output_width.Value()) *
                             config.output_height.Value() * BytesPerPixel(config.output_format);
        // It reads as many lines as it writes (twice as many when it halves the height),
        // each the input width apart, in whole bands of 8 lines.
        const u64 lines = static_cast<u64>(config.output_height.Value()) *
                          (config.scaling == DisplayTransferConfig::ScaleXY ? 2 : 1);
        const u64 read_size =
            std::min<u64>(in_size, static_cast<u64>(config.input_width.Value()) *
                                       ((lines + 7) & ~7ull) * BytesPerPixel(config.input_format));
        op.reads.push_back(MakeRange(in, read_size));
        op.writes.push_back(MakeRange(out, out_size));
        op.kills.push_back(MakeRange(out, out_size));
        sig = Hash(Hash(Hash(SIG_TRANSFER, Normalize(in)), Normalize(out)),
                   (in_size << 32) ^ out_size ^ (static_cast<u64>(config.flags) << 20));
    }
    op.signature = sig;
    op.kind = config.is_texture_copy ? 'C' : 'T';
    return Process(std::move(op));
}

bool DeadWork::OnFill(const MemoryFillConfig& config, PAddr& start_out, PAddr& end_out) {
    restrict_pending = false;
    if (!Enabled() || config.GetStartAddress() == 0) {
        return false;
    }
    Op op{};
    const PAddr start = config.GetStartAddress();
    const PAddr end = config.GetEndAddress();
    op.writes.push_back(MakeRange(start, end > start ? end - start : 1));
    op.kills.push_back(op.writes.back());
    op.signature = Hash(Hash(SIG_FILL, Normalize(start)), static_cast<u64>(end - start));
    op.kind = 'F';
    // Whole rows of a buffer that draws go into: the fill then has rows like a draw (see
    // Op::self_color), and the analysis says which of them are ever seen. A game that keeps
    // both eye images in one buffer clears all of it every frame; only the shown eye's
    // rows have to be cleared, and the pass that follows covers half the area.
    PAddr base = 0;
    u64 row_bytes = 0;
    for (const KnownBuffer& known : known_buffers) {
        if (known.row_bytes == 0 || end <= start || start < known.base ||
            end > known.base + known.row_bytes * known.height) {
            continue;
        }
        if ((start - known.base) % known.row_bytes == 0 && (end - known.base) % known.row_bytes == 0) {
            base = known.base;
            row_bytes = known.row_bytes;
            op.self_color = op.writes.back();
            op.color_row_bytes = row_bytes;
            op.target_height = known.height;
            op.row_first = static_cast<u32>((start - known.base) / row_bytes);
            break;
        }
    }
    const u64 row_first = op.row_first, height = op.target_height;
    const bool dead = Process(std::move(op));
    if (!dead && restrict_pending && row_bytes != 0) {
        // (the same rows Process kept: bands of 8, inside the fill)
        const u64 keep_first =
            std::max<u64>(row_first, (height - static_cast<u64>(restrict_hi)) & ~7ull);
        const u64 keep_end =
            std::min<u64>(height, (height - static_cast<u64>(restrict_lo) + 7) & ~7ull);
        const PAddr cut_start = std::max<PAddr>(start, base + static_cast<PAddr>(keep_first * row_bytes));
        const PAddr cut_end = std::min<PAddr>(end, base + static_cast<PAddr>(keep_end * row_bytes));
        if (cut_end > cut_start) {
            start_out = cut_start;
            end_out = cut_end;
        }
    }
    restrict_pending = false;
    return dead;
}

bool DeadWork::WrittenRecently(const Range& r) const {
    // (the same answer as a walk over every written range of both frames' operations)
    return boost::icl::intersects(current_writes, r) ||
           boost::icl::intersects(previous_writes, r);
}

void DeadWork::OnCpuRead(PAddr addr, u32 size) {
    if (!Enabled()) {
        return;
    }
    const auto r = MakeRange(addr, size);
    if (!boost::icl::intersects(stale, r) && !WrittenRecently(r)) {
        return;
    }
    // A CPU read of GPU written memory is part of the sequence: what it reads stays live, and
    // a read that is not part of the learned frame is a divergence.
    Op op{};
    op.kind = 'R';
    op.always_live = true;
    op.reads.push_back(r);
    op.signature = Hash(Hash(SIG_CPU_READ, static_cast<u64>(addr)), static_cast<u64>(size));
    if (!current_sigs.empty() &&
        current_sigs.back() == (PhaseOn() ? Hash(op.signature, frame_transfers) : op.signature)) {
        return; // the same read again (block reads come in pieces)
    }
    if (boost::icl::intersects(stale, r)) {
        Violation("CPU read", r);
    }
    Process(std::move(op));
}

void DeadWork::OnCpuWrite(PAddr addr, u32 size) {
    if (!stale.empty()) {
        // What the CPU writes no longer holds the result of skipped work.
        stale -= MakeRange(addr, size);
    }
}

void DeadWork::Violation(const char* what, const Range& range) {
    ++violations;
    repeats_needed *= 2;
    LOG_WARNING(HW_GPU, "dead work: {} of {:08X}..{:08X} needs skipped work, relearning ({} of {}, "
                "after {} equal frames)", what, range.lower(), range.upper(), violations,
                MAX_VIOLATIONS, repeats_needed);
    // The stale memory stays known: what reads it later carries the taint on.
    mode = violations >= MAX_VIOLATIONS ? Mode::Off : Mode::Learn;
    repeats = 0;
    candidate_sigs.clear();
    diverged = true;
    if (mode == Mode::Off) {
        LOG_WARNING(HW_GPU, "dead work: off for this session");
    }
}

namespace {
// The edge rule (NOT exact, see Process): on by default since every measurement of the
// Duo Lite's Luigi's Mansion: Dark Moon and Xenoblade Chronicles 3D figures was taken with it;
// sys.gammaos.azahar_nano.dead_work_edge (tests) or persist.gammaos.azahar_nano.dead_work_edge
// set to 0 turns it off.
bool DropEdge() {
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.dead_work_edge", v);
        if (v[0] == '0' || v[0] == '1') {
            return v[0] == '1';
        }
        v[0] = 0;
        __system_property_get("persist.gammaos.azahar_nano.dead_work_edge", v);
        return v[0] != '0';
    }();
    return on;
}
} // namespace

// (test aid sys.gammaos.azahar_nano.dead_work_fblog=1: which framebuffer the display shows at
// each change, and every transfer and copy with its target and whether it was left out)
// (sys.gammaos.azahar_nano.dead_work_region_gain=0: rules by place keep the tracker from
// resting whatever they save, as before; see DeadWork::region_worth)
static bool RegionGainOn() {
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.dead_work_region_gain", v);
        return v[0] != '0';
    }();
    return on;
}

static int FbLogLevel() {
    // (asked on every operation: the property is looked at once in 4096, a few times a second;
    // once in 64 was half a percent of the GPU worker in Xenoblade Chronicles 3D)
    static u32 polls = 0;
    static int level = 0;
    if ((polls++ & 4095) == 0) {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.dead_work_fblog", v);
        level = v[0] >= '1' && v[0] <= '3' ? v[0] - '0' : 0;
    }
    return level;
}
static bool FbLog() {
    return FbLogLevel() != 0;
}

bool DeadWork::Process(Op&& op) {
    frame_has_ops = true;
    // Work that writes main memory is never left out, a framebuffer there included. The game's
    // own code can read main memory at any time, and no operation of the frame shows it: Ridge
    // Racer 3D copies its finished picture into main memory every frame (0x220DE880) and, once
    // its title is up, keeps its framebuffers there and reads the hidden eye's one; skipped as
    // never seen, they went stale for dozens of frames before a CPU read revealed it.
    // sys.gammaos.azahar_nano.dead_work_main_keep=0: as before.
    static const bool main_keep = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.dead_work_main_keep", v);
        return v[0] != '0';
    }();
    if (main_keep && !op.always_live) {
        constexpr u64 main_lo = 0x20000000, main_hi = 0x28000000; // (FCRAM, extended included)
        for (const auto& w : op.writes) {
            if (w.lower() < main_hi && w.upper() > main_lo) {
                op.always_live = true;
                break;
            }
        }
    }
    // A fill is never left out nor cut. A fill is learned dead when a later operation of the
    // frame covers it before anything reads it, but the later operation may not come: Ridge
    // Racer 3D issues four clears of its render target before the scene in most frames and two
    // in some; both left out as covered by the two that did not come, the scene was drawn over
    // the last frame's picture, banded, in the very frame the game copies into main memory.
    // A fill is the cheapest work there is (one clear on the host GPU); the draws, where the
    // savings are, keep the learned decisions. sys.gammaos.azahar_nano.dead_work_keep_fills=0:
    // as before.
    static const bool keep_fills = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.dead_work_keep_fills", v);
        return v[0] != '0';
    }();
    if (keep_fills && op.kind == 'F') {
        op.always_live = true;
    }
    // The signature holds how many transfers and copies came before the operation in its
    // frame: a game that draws both eyes into one render target issues the same draws twice,
    // the hidden eye's after the shown eye's transfer, alike in everything but the camera. A
    // frame with one operation more or fewer before them then matched the learned frame,
    // position for position, with the shown eye's draws on the hidden eye's decisions (Ridge
    // Racer 3D's title: pieces of the scene missing, garbage, on some launches). With the count
    // in it, such a frame no longer matches and is drawn in full.
    // sys.gammaos.azahar_nano.dead_work_phase=0: as before.
    if (PhaseOn()) {
        op.signature = Hash(op.signature, frame_transfers);
        if (op.kind == 'T' || op.kind == 'C') {
            ++frame_transfers;
        }
    }
    if (!frame_shows && (op.kind == 'T' || op.kind == 'C')) {
        for (const auto& w : op.writes) {
            frame_shows = frame_shows || boost::icl::intersects(roots, w);
        }
    }
    bool dead = false;
    if (mode == Mode::Skip && !diverged) {
        if (cursor < learned_sigs.size() && learned_sigs[cursor] == op.signature) {
            dead = learned_dead[cursor] && !op.always_live;
            // Test switch (sys.gammaos.azahar_nano.dead_work_edge=1, NOT exact): a draw of
            // which at most 16 lines are needed is left out whole. Those are the lines of
            // the other eye's picture that a linear filter reaches from the edge of the
            // shown one; the edge line of the shown picture then blends with what the
            // buffer held instead.
            const bool drop_edge = DropEdge();
            if (!dead && drop_edge && cursor < learned_lines.size() &&
                learned_lines[cursor].second != 0 && !op.always_live &&
                learned_lines[cursor].second - learned_lines[cursor].first <= 16) {
                dead = true;
            }
            if (!dead && cursor < learned_lines.size() && learned_lines[cursor].second != 0 &&
                op.color_row_bytes != 0) {
                // Only some of its lines are needed: the rest of its rows go stale.
                restrict_pending = true;
                restrict_lo = learned_lines[cursor].first;
                restrict_hi = learned_lines[cursor].second;
                const u64 h = op.target_height;
                const u64 keep_first =
                    std::max<u64>(op.row_first, (h - static_cast<u64>(restrict_hi)) & ~7ull);
                const u64 keep_end = std::min<u64>(h, (h - static_cast<u64>(restrict_lo) + 7) & ~7ull);
                const auto stale_outside = [&](const Range& self, u64 row_bytes) {
                    if (row_bytes == 0 || self.upper() <= self.lower()) {
                        return;
                    }
                    const u64 below = self.lower() + (keep_first - op.row_first) * row_bytes;
                    const u64 above = self.lower() + (keep_end - op.row_first) * row_bytes;
                    if (below > self.lower()) {
                        stale += Range(self.lower(), std::min<u64>(below, self.upper()));
                    }
                    if (above < self.upper()) {
                        stale += Range(std::max<u64>(above, self.lower()), self.upper());
                    }
                };
                stale_outside(op.self_color, op.color_row_bytes);
                stale_outside(op.self_depth, op.depth_row_bytes);
            }
            ++cursor;
            // The displayed framebuffers may have moved since the frame was learned.
            for (const auto& w : op.writes) {
                if (dead && boost::icl::intersects(roots, w)) {
                    dead = false;
                    diverged = true;
                }
            }
        } else {
            diverged = true;
        }
    } else if (mode != Mode::Skip && !rules.empty() && !op.always_live) {
        const u64 key = RegionKey(op);
        if (key != 0) {
            const auto it = std::lower_bound(rules.begin(), rules.end(), key,
                                             [](const Rule& r, u64 k) { return r.key < k; });
            if (it != rules.end() && it->key == key) {
                bool shown = false;
                for (const auto& w : op.writes) {
                    shown = shown || boost::icl::intersects(roots, w);
                }
                if (shown) {
                    // (a displayed framebuffer moved under the rule: drawn as it is)
                } else if (it->dead || (DropEdge() && it->hi - it->lo <= 16)) {
                    dead = true;
                    region_skipped++;
                } else if (op.color_row_bytes != 0) {
                    restrict_pending = true;
                    restrict_lo = it->lo;
                    restrict_hi = it->hi;
                    region_cut++;
                    const u64 h = op.target_height;
                    const u64 keep_first =
                        std::max<u64>(op.row_first, (h - static_cast<u64>(restrict_hi)) & ~7ull);
                    const u64 keep_end =
                        std::min<u64>(h, (h - static_cast<u64>(restrict_lo) + 7) & ~7ull);
                    const auto stale_outside = [&](const Range& self, u64 row_bytes) {
                        if (row_bytes == 0 || self.upper() <= self.lower()) {
                            return;
                        }
                        const u64 below = self.lower() + (keep_first - op.row_first) * row_bytes;
                        const u64 above = self.lower() + (keep_end - op.row_first) * row_bytes;
                        if (below > self.lower()) {
                            stale += Range(self.lower(), std::min<u64>(below, self.upper()));
                        }
                        if (above < self.upper()) {
                            stale += Range(std::max<u64>(above, self.lower()), self.upper());
                        }
                    };
                    stale_outside(op.self_color, op.color_row_bytes);
                    stale_outside(op.self_depth, op.depth_row_bytes);
                }
            }
        }
    }
    // A fill that is cut leaves the rows it does not fill as they were: stale, whatever the
    // fill as the game issued it says (the analysis goes on seeing the whole fill).
    boost::container::small_vector<Range, 2> fill_left_out;
    if (!dead && restrict_pending && op.kind == 'F' && op.color_row_bytes != 0) {
        const u64 h = op.target_height;
        const u64 keep_first = std::max<u64>(op.row_first, (h - static_cast<u64>(restrict_hi)) & ~7ull);
        const u64 keep_end = std::min<u64>(h, (h - static_cast<u64>(restrict_lo) + 7) & ~7ull);
        const u64 buffer = op.self_color.lower() - static_cast<u64>(op.row_first) * op.color_row_bytes;
        const u64 lo = std::max<u64>(op.self_color.lower(), buffer + keep_first * op.color_row_bytes);
        const u64 hi = std::min<u64>(op.self_color.upper(), buffer + keep_end * op.color_row_bytes);
        if (hi > lo) {
            if (lo > op.self_color.lower()) {
                fill_left_out.push_back(Range(op.self_color.lower(), lo));
            }
            if (hi < op.self_color.upper()) {
                fill_left_out.push_back(Range(hi, op.self_color.upper()));
            }
        }
    }
    if (dead) {
        for (const auto& w : op.writes) {
            stale += w;
        }
        ++skipped_ops;
    } else if (!stale.empty()) {
        // Memory that skipped work would have written is "stale". An operation reading it
        // passes the staleness on to what it writes; that is harmless while it only reaches
        // the right eye or gets overwritten, and an error once it reaches a displayed
        // framebuffer (checked here) or the CPU (OnCpuRead).
        bool reads_stale = false;
        for (const auto& r : op.reads) {
            if (boost::icl::intersects(stale, r)) {
                reads_stale = true;
                break;
            }
        }
        // A draw's own targets, pixel for pixel: the colour it writes where the depth it
        // tests is stale is stale too (the rows that were stale stay so by themselves).
        if (op.color_row_bytes != 0 && op.depth_row_bytes != 0 &&
            boost::icl::intersects(stale, op.self_depth)) {
            // (walked in place and gathered first: the set is not changed under the walk)
            boost::container::small_vector<Range, 8> stale_color;
            const auto span = stale.equal_range(op.self_depth);
            for (auto it = span.first; it != span.second; ++it) {
                const u64 part_lo = std::max<u64>(it->lower(), op.self_depth.lower());
                const u64 part_hi = std::min<u64>(it->upper(), op.self_depth.upper());
                if (part_hi <= part_lo) {
                    continue;
                }
                const u64 row_a = (part_lo - op.self_depth.lower()) / op.depth_row_bytes;
                const u64 row_b = (part_hi - op.self_depth.lower() + op.depth_row_bytes - 1) /
                                  op.depth_row_bytes;
                const u64 lo = op.self_color.lower() + row_a * op.color_row_bytes;
                const u64 hi = std::min<u64>(op.self_color.upper(),
                                             op.self_color.lower() + row_b * op.color_row_bytes);
                if (hi > lo) {
                    stale_color.push_back(Range(lo, hi));
                }
            }
            for (const auto& part : stale_color) {
                stale += part;
            }
        }
        for (const auto& k : op.kills) {
            stale -= k;
        }
        if (reads_stale) {
            bool shown = false;
            for (const auto& w : op.writes) {
                shown = shown || boost::icl::intersects(roots, w);
                stale += w;
            }
            if (shown && !frame_tainted) {
                // The frame is not shown (the renderer repeats the previous one).
                frame_tainted = true;
                LOG_WARNING(HW_GPU, "dead work: op {} ({}) shows skipped work, learned position "
                            "{}, {}; the frame is held back", current.size(), op.kind, cursor,
                            diverged ? "after a divergence" : "in sequence");
                Violation("display", op.writes.front());
            }
        }
    }
    for (const auto& left : fill_left_out) {
        stale += left;
    }
    if (op.kind == 'D') {
        span_draws++;
        span_left_out += dead;
        span_cut += !dead && restrict_pending;
    }
    current_sigs.push_back(op.signature);
    if (((op.kind == 'T' || op.kind == 'C') && FbLog()) || FbLogLevel() == 2) {
        const u64 to = op.writes.empty() ? 0ull : op.writes.front().lower();
        LOG_INFO(HW_GPU, "dead work fb: {} {:08X} -> {:08X}+{:X} token {:X} {}{}{} cur {} mode {}",
                 op.kind, op.reads.empty() ? 0ull : static_cast<u64>(op.reads.front().lower()), to,
                 op.writes.empty() ? 0ull : op.writes.front().upper() - to,
                 Normalize(static_cast<PAddr>(to)) >> 40, dead ? "LEFT OUT" : "done",
                 restrict_pending ? " CUT" : "", diverged ? " diverged" : "", cursor,
                 static_cast<int>(mode));
    }
    for (const auto& w : op.writes) {
        current_writes += w;
    }
    current.push_back(std::move(op));
    return dead;
}

void DeadWork::Analyze() {
    const std::size_t n = current.size();
    std::size_t dead_count = 0;
    std::size_t narrowed_count = 0;
    Dataflow(learned_dead, learned_lines, dead_count, narrowed_count);
    AnalyzeFinish(n, dead_count, narrowed_count);
}

void DeadWork::Dataflow(std::vector<bool>& learned_dead,
                        std::vector<std::pair<s32, s32>>& learned_lines, std::size_t& dead_count,
                        std::size_t& narrowed_count) {
    const std::size_t n = current.size();
    learned_dead.assign(n, false);
    learned_lines.assign(n, {0, 0});
    RangeSet live;
    live += Range(0, 1ull << 33);
    live -= right;
    live += roots;
    dead_count = 0;
    narrowed_count = 0;
    // An opaque rectangle ends the life of the rows it covers when nothing drawn into that
    // buffer in this frame reaches a column outside its own: every byte a draw can have
    // written there is then written again.
    for (std::size_t i = 0; i < n; i++) {
        Op& op = current[i];
        if (op.kind != 'D') {
            continue;
        }
        op.kills.clear();
        if (!op.fills_lines || op.color_row_bytes == 0) {
            continue;
        }
        const u64 buffer = op.self_color.lower() - static_cast<u64>(op.row_first) * op.color_row_bytes;
        const u64 buffer_end = buffer + static_cast<u64>(op.target_height) * op.color_row_bytes;
        bool widest = true;
        for (std::size_t j = 0; j < n && widest; j++) {
            const Op& other = current[j];
            if ((other.kind != 'D' && other.kind != 'I') || other.self_color.upper() <= buffer ||
                other.self_color.lower() >= buffer_end) {
                continue;
            }
            widest = other.kind == 'D' && other.column_lo >= op.column_lo &&
                     other.column_hi <= op.column_hi;
        }
        if (!widest) {
            continue;
        }
        // Whole bands of 8 rows inside the lines it fills.
        const s64 h = op.target_height;
        const s64 row_a = (std::clamp<s64>(h - op.fill_hi, 0, h) + 7) & ~7ll;
        const s64 row_b = std::clamp<s64>(h - op.fill_lo, 0, h) & ~7ll;
        if (row_b > row_a) {
            op.kills.push_back(Range(buffer + static_cast<u64>(row_a) * op.color_row_bytes,
                                     buffer + static_cast<u64>(row_b) * op.color_row_bytes));
        }
    }
    // The live set holds the displayed framebuffers at every step (they are put back after
    // each removal), so it is walked in place: the pieces of it inside one range.
    const auto pieces_in = [&live](const Range& self, const auto& fn) {
        const auto span = live.equal_range(self);
        for (auto it = span.first; it != span.second; ++it) {
            const u64 lo = std::max<u64>(it->lower(), self.lower());
            const u64 hi = std::min<u64>(it->upper(), self.upper());
            if (hi > lo) {
                fn(lo, hi);
            }
        }
    };
    // Two copies of the frame: the later one only carries liveness back to the frame
    // boundary (work overwritten early in the next frame is not needed by it).
    std::vector<Range> depth_needed;
    for (int pass = 0; pass < 2; pass++) {
        for (std::size_t i = n; i-- > 0;) {
            const Op& op = current[i];
            bool needed = op.always_live;
            for (const auto& w : op.writes) {
                if (needed) {
                    break;
                }
                needed = boost::icl::intersects(live, w);
            }
            if (pass == 1 && !needed) {
                learned_dead[i] = true;
                ++dead_count;
            }
            if (!needed) {
                continue;
            }
            // The rows of its own targets that are needed, as one stretch of buffer rows.
            u64 need_first = ~0ull, need_end = 0;
            const auto hull = [&](const Range& self, u64 row_bytes) {
                if (row_bytes == 0 || self.upper() <= self.lower()) {
                    return;
                }
                pieces_in(self, [&](u64 lo, u64 hi) {
                    need_first =
                        std::min<u64>(need_first, op.row_first + (lo - self.lower()) / row_bytes);
                    need_end = std::max<u64>(
                        need_end, op.row_first + (hi - self.lower() + row_bytes - 1) / row_bytes);
                });
            };
            hull(op.self_color, op.color_row_bytes);
            const u64 color_first = need_first, color_end = need_end;
            hull(op.self_depth, op.depth_row_bytes);
            if (op.color_row_bytes != 0 && need_end > need_first) {
                need_first &= ~7ull;
                need_end = std::min<u64>(op.target_height, (need_end + 7) & ~7ull);
                const u64 rows_all = (op.self_color.upper() - op.self_color.lower()) / op.color_row_bytes;
                // (test switch sys.gammaos.azahar_nano.dead_work_lines=0: an operation is kept
                // whole instead of cut to the rows that are seen)
                static const bool cut_lines = [] {
                    char v[PROP_VALUE_MAX] = {};
                    __system_property_get("sys.gammaos.azahar_nano.dead_work_lines", v);
                    return v[0] != '0';
                }();
                if (pass == 1 && cut_lines && !op.always_live && need_end - need_first < rows_all) {
                    learned_lines[i] = {static_cast<s32>(op.target_height - need_end),
                                        static_cast<s32>(op.target_height - need_first)};
                    ++narrowed_count;
                }
            }
            // A texture read through a row map: the texture rows under the needed target
            // rows (those whose colour is needed, or all needed ones when the alpha test
            // makes the depth depend on the texture too).
            if (op.map.valid && op.map_row_bytes != 0 && op.map.y_hi > op.map.y_lo) {
                const u64 use_first = op.alpha_tested ? need_first : color_first;
                const u64 use_end = op.alpha_tested ? need_end : color_end;
                if (use_end > use_first) {
                    const float h = static_cast<float>(op.target_height);
                    const float line_a = std::max(op.map.y_lo, h - static_cast<float>(use_end));
                    const float line_b = std::min(op.map.y_hi, h - static_cast<float>(use_first));
                    if (line_b > line_a) {
                        const auto texel = [&](float line) {
                            const float v = op.map.v_lo + (line - op.map.y_lo) *
                                                              (op.map.v_hi - op.map.v_lo) /
                                                              (op.map.y_hi - op.map.y_lo);
                            return v * static_cast<float>(op.map_height);
                        };
                        // Pixel centres of the first and the last line; half a texel more for
                        // a linear filter, and a little for rounding either way.
                        const float t0 = texel(line_a + 0.5f), t1 = texel(line_b - 0.5f);
                        const float reach = (op.map_linear ? 1.0f : 0.0f) + 0.51f;
                        const s64 lowest = static_cast<s64>(std::floor(std::min(t0, t1) - reach));
                        const s64 highest = static_cast<s64>(std::floor(std::max(t0, t1) + reach));
                        const s64 tex_h = op.map_height;
                        // (v runs up the picture, the rows run down)
                        s64 row_a = std::clamp<s64>(tex_h - 1 - highest, 0, tex_h);
                        s64 row_b = std::clamp<s64>(tex_h - lowest, 0, tex_h);
                        row_a &= ~7ll;
                        row_b = std::min<s64>(tex_h, (row_b + 7) & ~7ll);
                        if (row_b > row_a) {
                            live += Range(op.map_base + static_cast<u64>(row_a) * op.map_row_bytes,
                                          op.map_base + static_cast<u64>(row_b) * op.map_row_bytes);
                        }
                    }
                }
            }
            if (!op.kills.empty()) {
                for (const auto& k : op.kills) {
                    live -= k;
                }
                live += roots;
            }
            for (const auto& r : op.reads) {
                live += r;
            }
            // The depth it tests under the colour rows that are needed (see Op::self_color).
            if (op.color_row_bytes != 0 && op.depth_row_bytes != 0) {
                // (gathered first: the live set is not changed while it is walked)
                depth_needed.clear();
                pieces_in(op.self_color, [&](u64 part_lo, u64 part_hi) {
                    const u64 row_a = (part_lo - op.self_color.lower()) / op.color_row_bytes;
                    const u64 row_b = (part_hi - op.self_color.lower() + op.color_row_bytes - 1) /
                                      op.color_row_bytes;
                    const u64 lo = op.self_depth.lower() + row_a * op.depth_row_bytes;
                    const u64 hi = std::min<u64>(op.self_depth.upper(),
                                                 op.self_depth.lower() + row_b * op.depth_row_bytes);
                    if (hi > lo) {
                        depth_needed.push_back(Range(lo, hi));
                    }
                });
                for (const auto& d : depth_needed) {
                    live += d;
                }
            }
        }
    }
}

void DeadWork::AnalyzeFinish(std::size_t n, std::size_t dead_count, std::size_t narrowed_count) {
    learned_sigs = current_sigs;
    // GammaOS: following a learned frame costs about as much per operation as learning it
    // (Kirby: Planet Robobot relearns every few frames to skip 1 of 349 operations, 2.5 percent
    // of the emulation thread on the RG DS). Below one operation in 32 the skips do not pay for
    // the tracking: treat the frame as nothing learned, so the tracker rests after the learning
    // window. persist.gammaos.azahar_nano.dead_work_min=0 skips any amount; default Mali only.
    static const bool min_gain =
        Common::GammaOS::TweakEnabled("persist.gammaos.azahar_nano.dead_work_min");
    if (dead_count + narrowed_count == 0 ||
        (min_gain && (dead_count + narrowed_count) * 32 < n)) {
        // (test aid dead_work_fblog=3: a frame with nothing to leave out, its transfers, copies
        // and CPU reads listed once)
        static bool listed = false;
        if (FbLogLevel() == 3 && !listed && n > 200) {
            listed = true;
            LOG_INFO(HW_GPU, "dead work: frame of {} operations, nothing dead; its non-draws:", n);
            for (std::size_t i = 0; i < n && i < current.size(); i++) {
                const Op& op = current[i];
                if (op.kind == 'D') {
                    continue;
                }
                const u64 to = op.writes.empty() ? 0ull : op.writes.front().lower();
                const u64 from = op.reads.empty() ? 0ull : op.reads.front().lower();
                const u64 len = op.reads.empty() ? 0ull : op.reads.front().upper() - from;
                LOG_INFO(HW_GPU, "dead work op {:3} {} reads {:08X}+{:X} writes {:08X} token {:X}{}", i,
                         op.kind, from, len, to, Normalize(static_cast<PAddr>(to)) >> 40,
                         op.always_live ? " always live" : "");
            }
        }
        return;
    }
    mode = Mode::Skip;
    LOG_INFO(HW_GPU,
             "dead work: frame of {} operations learned, {} never seen are skipped, {} are cut to "
             "the lines that are seen",
             n, dead_count, narrowed_count);
#ifdef ANDROID
    static const bool trace_log = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("persist.gammaos.azahar_nano.dead_work_log", v);
        return v[0] == '1';
    }();
    static bool traced = false;
    // (sys.gammaos.azahar_nano.dead_work_trace=1: the next frame learned is written out, then
    // the switch clears itself: a frame of the game as it runs, where the setting above writes
    // only the first frame after the start)
    bool asked = false;
    {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.dead_work_trace", v);
        // (=2: the next frame learned whatever its size)
        if ((v[0] == '1' && n > 300) || v[0] == '2') {
            __system_property_set("sys.gammaos.azahar_nano.dead_work_trace", "");
            asked = true;
        }
    }
    if ((trace_log && !traced && n > 300) || asked) {
        traced = true;
        const auto fmt_ranges = [](const auto& rs) {
            std::string out;
            for (std::size_t k = 0; k < rs.size() && k < 4; k++) {
                out += fmt::format(" {:08X}+{:X}", rs[k].lower(), rs[k].upper() - rs[k].lower());
            }
            if (rs.size() > 4) {
                out += fmt::format(" ..({})", rs.size());
            }
            return out;
        };
        for (std::size_t i = 0; i < n; i++) {
            const Op& op = current[i];
            LOG_INFO(HW_GPU,
                     "dead work trace {:3} {} {} | w{} | k{} | r{} | lines {}..{} | map {} y "
                     "{:.1f}..{:.1f} v {:.4f}..{:.4f} of {} rows{} | wide {} fills {} {}..{} why {:X} "
                     "columns {}..{}",
                     i, op.kind, learned_dead[i] ? "DEAD" : "live", fmt_ranges(op.writes),
                     fmt_ranges(op.kills), fmt_ranges(op.reads), learned_lines[i].first,
                     learned_lines[i].second, op.map.valid ? "yes" : "no", op.map.y_lo,
                     op.map.y_hi, op.map.v_lo, op.map.v_hi, op.map_height,
                     op.map_linear ? " linear" : "", op.map.full_width, op.fills_lines,
                     op.fill_lo, op.fill_hi, op.fill_why, op.column_lo, op.column_hi);
        }
    }
#endif
    static u32 detail_logs = 0;
    if (detail_logs < 4) {
        ++detail_logs;
        for (std::size_t i = 0; i < n; i++) {
            if (learned_dead[i] && !current[i].writes.empty()) {
                LOG_INFO(HW_GPU, "dead work:   op {} writes {:08X}..{:08X}", i,
                         current[i].writes[0].lower(), current[i].writes[0].upper());
            }
        }
    }
}

u64 DeadWork::RegionKey(const Op& op) const {
    if (op.kind != 'D') {
        // (a transfer by what it is; a fill of whole rows of a known buffer likewise)
        return op.kind == 'T' || (op.kind == 'F' && op.color_row_bytes != 0) ? (op.signature | 1) : 0;
    }
    if (op.color_row_bytes == 0 && op.depth_row_bytes == 0) {
        return 0;
    }
    u64 key = Hash(Hash(SIG_DRAW, op.self_color.lower()), op.self_color.upper());
    key = Hash(Hash(key, op.self_depth.lower()), op.self_depth.upper());
    key = Hash(key, (static_cast<u64>(static_cast<u32>(op.column_lo)) << 32) |
                        static_cast<u32>(op.column_hi));
    return key | 1;
}

void DeadWork::RegionStep() {
    static const bool region_on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.dead_work_region", v);
        return v[0] != '0';
    }();
    if (!region_on || mode == Mode::Skip || current.empty()) {
        rules.clear();
        pending_rules.clear();
        rules_agreed = 0;
        return;
    }
    // While no rule is in use or waiting to be agreed and the analysis keeps finding nothing,
    // it runs on fewer frames: every 2nd, 4th, 8th, then every 16th, and on every frame again
    // as soon as one finds a place to leave out or cut. Run on every frame it took 1.8 ms of the
    // emulation thread a refresh in Luigi's Mansion: Dark Moon's first save (1000 draws a frame,
    // nothing ever found), a sixth of the thread in a stretch the thread held to 75-85 percent
    // speed. With a rule in use every frame is still analysed: the frame has to bear its rules
    // out (below). (sys.gammaos.azahar_nano.dead_work_backoff=0: every frame, as before)
    static const bool backoff_on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.dead_work_backoff", v);
        return v[0] != '0';
    }();
    // (not while a broken rule's hold counts down: that count is in analysed frames)
    const bool idle = rules.empty() && pending_rules.empty() && rules_hold == 0;
    if (backoff_on && idle && region_idle_skip != 0) {
        region_idle_skip--;
        return;
    }
    std::vector<bool> dead;
    std::vector<std::pair<s32, s32>> lines;
    std::size_t dead_count = 0, narrowed_count = 0;
    Dataflow(dead, lines, dead_count, narrowed_count);
    // One rule a place: never seen only when none of its operations is, else the lines any
    // of them is seen in (all of them as soon as one is seen whole).
    std::vector<Rule> fresh;
    for (std::size_t i = 0; i < current.size(); i++) {
        const Op& op = current[i];
        const u64 key = RegionKey(op);
        if (key == 0) {
            continue;
        }
        Rule mine{key, dead[i] && !op.always_live, lines[i].first, lines[i].second};
        if (op.always_live) {
            mine = {key, false, 0, 0};
        }
        auto it = std::find_if(fresh.begin(), fresh.end(),
                               [&](const Rule& r) { return r.key == key; });
        if (it == fresh.end()) {
            if (fresh.size() >= 64) {
                fresh.clear();
                break;
            }
            fresh.push_back(mine);
            continue;
        }
        if (mine.dead) {
            continue;
        }
        const bool mine_all = mine.hi == 0, theirs_all = !it->dead && it->hi == 0;
        if (it->dead) {
            *it = mine;
        } else if (mine_all || theirs_all) {
            *it = {key, false, 0, 0};
        } else {
            it->lo = std::min(it->lo, mine.lo);
            it->hi = std::max(it->hi, mine.hi);
        }
    }
    std::erase_if(fresh, [](const Rule& r) { return !r.dead && r.hi == 0; });
    std::sort(fresh.begin(), fresh.end(), [](const Rule& a, const Rule& b) { return a.key < b.key; });
    // Whether these rules pay for the analysis they need on every frame: a rule that cuts an
    // operation to the rows seen saves its pixels (Xenoblade Chronicles 3D's fills), rules that
    // only leave operations out pay from one operation in 32 (as the learned frames, see
    // AnalyzeFinish). Luigi's Mansion: Dark Moon's first save kept two rules leaving out 1.5 of
    // its 1000 operations a frame, so the tracker never rested and its analysis took 1.8 ms of
    // the emulation thread a refresh.
    {
        bool cuts = false;
        for (const Rule& r : fresh) {
            cuts = cuts || !r.dead;
        }
        std::size_t left_out = 0;
        if (!cuts && !fresh.empty()) {
            for (const Op& op : current) {
                const u64 key = RegionKey(op);
                const auto it = std::lower_bound(
                    fresh.begin(), fresh.end(), key,
                    [](const Rule& r, u64 k) { return r.key < k; });
                left_out += it != fresh.end() && it->key == key && it->dead && !op.always_live;
            }
        }
        region_worth = cuts || left_out * 32 >= current.size();
    }
    if (idle && fresh.empty()) {
        region_idle_interval = std::min<u32>(16, region_idle_interval * 2);
        region_idle_skip = region_idle_interval - 1;
    } else {
        region_idle_interval = 1;
        region_idle_skip = 0;
    }
    // What was applied to this frame has to be borne out by the frame itself.
    bool broken = false;
    for (const Rule& used : rules) {
        const auto it = std::find_if(fresh.begin(), fresh.end(),
                                     [&](const Rule& r) { return r.key == used.key; });
        const bool place_seen = std::any_of(current.begin(), current.end(), [&](const Op& op) {
            return RegionKey(op) == used.key;
        });
        if (!place_seen) {
            continue;
        }
        if (it == fresh.end() || (used.dead && !it->dead) ||
            (!used.dead && !it->dead && (it->lo < used.lo || it->hi > used.hi))) {
            broken = true;
            // What the place is, what the rule gave it and what the frame asked for.
            const auto op = std::find_if(current.begin(), current.end(), [&](const Op& o) {
                return RegionKey(o) == used.key;
            });
            LOG_WARNING(HW_GPU,
                        "dead work: place {} colour {:08X}..{:08X} depth {:08X}..{:08X} columns "
                        "{}..{}: rule {} lines {}..{}, the frame asks for {} lines {}..{}",
                        op->kind, op->self_color.lower(), op->self_color.upper(),
                        op->self_depth.lower(), op->self_depth.upper(), op->column_lo,
                        op->column_hi, used.dead ? "never seen" : "cut", used.lo, used.hi,
                        it == fresh.end() ? "all of it" : (it->dead ? "nothing" : "a cut"),
                        it == fresh.end() ? 0 : it->lo, it == fresh.end() ? 0 : it->hi);
            {
                // Who writes and who reads that buffer in this frame, for the log.
                const u64 lo = op->self_color.lower(), hi = op->self_color.upper();
                u32 writers = 0, fillers = 0, killers = 0, plain_readers = 0, mapped_readers = 0,
                    transfers = 0;
                std::string detail;
                for (std::size_t i = 0; i < current.size(); i++) {
                    const Op& o = current[i];
                    const bool writes_it = o.kind == 'D' && o.self_color.lower() < hi &&
                                           o.self_color.upper() > lo;
                    bool reads_plain = false;
                    for (const auto& r : o.reads) {
                        reads_plain = reads_plain || (r.lower() < hi && r.upper() > lo);
                    }
                    const bool reads_mapped =
                        o.map.valid && o.map_base < hi &&
                        o.map_base + static_cast<u64>(o.map_height) * o.map_row_bytes > lo;
                    writers += writes_it;
                    fillers += writes_it && o.fills_lines;
                    killers += writes_it && !o.kills.empty();
                    plain_readers += reads_plain;
                    mapped_readers += reads_mapped;
                    transfers += (o.kind == 'T' || o.kind == 'C') && reads_plain;
                    if ((writes_it || reads_plain || reads_mapped) && detail.size() < 400) {
                        detail += fmt::format(" [{} {}{}{}{}{} why {:X} cols {}..{}]", i, o.kind,
                                              writes_it ? " writes" : "",
                                              reads_plain ? " reads-all" : "",
                                              reads_mapped ? " reads-mapped" : "",
                                              o.kills.empty() ? "" : " kills", o.fill_why,
                                              o.column_lo, o.column_hi);
                    }
                }
                LOG_WARNING(HW_GPU,
                            "dead work:   that buffer in this frame of {} operations: {} draws "
                            "write it ({} as fills, {} ending its rows' life), read whole by {} "
                            "({} transfers or copies), through a row map by {}:{}",
                            current.size(), writers, fillers, killers, plain_readers, transfers,
                            mapped_readers, detail);
            }
            break;
        }
    }
    if (broken) {
        // The frame was drawn with less than it needed: it is not shown.
        frame_tainted = true;
        rules.clear();
        pending_rules.clear();
        rules_agreed = 0;
        rules_hold = std::min<u32>(600, rules_hold == 0 ? 8 : rules_hold * 2);
        region_broken++;
        LOG_WARNING(HW_GPU, "dead work: a rule by place was not borne out, frame held back; "
                            "no rules for {} frames", rules_hold);
        return;
    }
    if (fresh == pending_rules) {
        rules_agreed++;
    } else {
        pending_rules = fresh;
        rules_agreed = 0;
    }
    if (rules_hold != 0) {
        rules_hold--;
        return;
    }
    if (rules_agreed >= 2 && rules != fresh) {
        if (rules.empty() && !fresh.empty()) {
            LOG_INFO(HW_GPU, "dead work: {} rules by place in use", fresh.size());
        }
        rules = fresh;
    } else if (rules_agreed == 0 && rules != fresh) {
        // The frame asks for less than the rules give or for other places: still borne
        // out (checked above), the rules follow once two frames agree.
    }
    if ((++region_frames % 1800) == 0 && (region_skipped != 0 || region_cut != 0)) {
        LOG_INFO(HW_GPU,
                 "dead work by place, 1800 frames: {} operations left out, {} draws cut to the "
                 "lines seen, {} frames held back",
                 region_skipped, region_cut, region_broken);
        region_skipped = region_cut = region_broken = 0;
    }
}

void DeadWork::OnVBlank(const FramebufferConfig& top, const FramebufferConfig& bottom) {
    if (FbLog()) {
        static u32 last_top = 0, last_bottom = 0;
        const u32 shown_top = top.second_fb_active ? top.address_left2 : top.address_left1;
        const u32 shown_bottom =
            bottom.second_fb_active ? bottom.address_left2 : bottom.address_left1;
        if (shown_top != last_top || shown_bottom != last_bottom) {
            last_top = shown_top;
            last_bottom = shown_bottom;
            LOG_INFO(HW_GPU, "dead work fb: shown top {:08X} (left {:08X}/{:08X} right {:08X}/{:08X} active {}) bottom {:08X}, mode {}",
                     shown_top, top.address_left1, top.address_left2, top.address_right1,
                     top.address_right2, top.second_fb_active.Value(),
                     shown_bottom, static_cast<int>(mode));
        }
    }
    if (++cost_vblanks >= 600) {
        LOG_INFO(HW_GPU,
                 "dead work cost: {} vblanks, mode {}: {} draws through the hook, vblank step "
                 "{} ms; {} game frames: {:.0f} draws a frame issued, {:.0f} left out, {:.0f} cut, "
                 "{:.0f} carried out whole",
                 cost_vblanks, static_cast<int>(mode), cost_draws, cost_vblank_ns / 1000000,
                 span_frames, span_frames ? double(span_draws) / span_frames : 0.0,
                 span_frames ? double(span_left_out) / span_frames : 0.0,
                 span_frames ? double(span_cut) / span_frames : 0.0,
                 span_frames ? double(span_draws - span_left_out - span_cut) / span_frames : 0.0);
        cost_vblank_ns = cost_draws = cost_vblanks = 0;
        span_frames = span_draws = span_left_out = span_cut = 0;
    }
    CostTimer cost{cost_vblank_ns};
    {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.dead_work_test", v);
        const bool off = v[0] == '0';
        if (off != test_off) {
            test_off = off;
            rules.clear();
            pending_rules.clear();
            rules_agreed = 0;
        }
    }
    if (mode == Mode::Dormant) {
        present_tainted = false;
        if (++dormant_frames >= DORMANT_FRAMES) {
            mode = Mode::Learn;
            learn_frames = 0;
            repeats = 0;
            candidate_sigs.clear();
        }
        return;
    }
    if (!Enabled()) {
        if (mode == Mode::Skip) {
            mode = Mode::Learn;
        }
        stale.clear();
        current.clear();
        previous.clear();
        current_writes.clear();
        previous_writes.clear();
        current_sigs.clear();
        frame_transfers = 0;
        frame_has_ops = false;
        present_tainted = frame_tainted;
        frame_tainted = false;
        return;
    }
    // Displayed framebuffers stay live; right eye framebuffers are never displayed.
    recent_index = (recent_index + 1) % recent_roots.size();
    recent_roots[recent_index].clear();
    recent_right[recent_index].clear();
    const auto note = [this](PAddr addr, u64 size, u64 token, RangeSet& set) {
        if (addr == 0) {
            return;
        }
        set += MakeRange(addr, size);
        if (fb_addrs.size() < 128 &&
            std::find(fb_addrs.begin(), fb_addrs.end(), addr) == fb_addrs.end()) {
            fb_addrs.push_back(addr);
            fb_addrs.push_back(token);
        }
    };
    const u64 top_size = static_cast<u64>(top.stride) * top.height;
    const u64 bottom_size = static_cast<u64>(bottom.stride) * bottom.height;
    note(top.address_left1, top_size, TOKEN_TOP_LEFT, recent_roots[recent_index]);
    note(top.address_left2, top_size, TOKEN_TOP_LEFT, recent_roots[recent_index]);
    note(bottom.address_left1, bottom_size, TOKEN_BOTTOM, recent_roots[recent_index]);
    note(bottom.address_left2, bottom_size, TOKEN_BOTTOM, recent_roots[recent_index]);
    note(top.address_right1, top_size, TOKEN_TOP_RIGHT, recent_right[recent_index]);
    note(top.address_right2, top_size, TOKEN_TOP_RIGHT, recent_right[recent_index]);
    roots.clear();
    right.clear();
    for (std::size_t i = 0; i < recent_roots.size(); i++) {
        roots += recent_roots[i];
        right += recent_right[i];
    }
    right -= roots;

    if (!frame_has_ops) {
        return;
    }
    if (!frame_shows && ++open_vblanks < 8) {
        // The game is in the middle of a frame: its operations so far are kept.
        present_tainted = std::exchange(frame_tainted, false);
        return;
    }
    open_vblanks = 0;
    frame_shows = false;
    frame_has_ops = false;
    span_frames++;
    if (++frames % 1800 == 0 && skipped_ops != 0) {
        LOG_INFO(HW_GPU, "dead work: {} operations skipped in the last {} frames", skipped_ops,
                 1800);
        skipped_ops = 0;
    }
    RegionStep();
    if (mode == Mode::Skip) {
        if (diverged || cursor != learned_sigs.size()) {
            LOG_INFO(HW_GPU, "dead work: the frame changed ({} of {} operations matched, {} in "
                     "this frame), relearning", cursor, learned_sigs.size(), current.size());
            mode = Mode::Learn;
            repeats = 0;
        }
    }
    // Learning is work done for later: while the frame skip is on (the host behind) it rests,
    // unless rules that pay are already in use (a followed learned frame is in Skip mode, not
    // here). Luigi's Mansion: Dark Moon's heaviest second came right after a state load, with
    // the tracker learning and finding nothing worth keeping: its analysis and per-draw hooks,
    // ~9 percent of the emulation thread and ~8 of the worker, held that second at 90-96
    // percent, full speed with them off. (sys.gammaos.azahar_nano.dead_work_rest_behind=0: it
    // learns on, as before)
    static const bool rest_behind = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.dead_work_rest_behind", v);
        return v[0] != '0';
    }();
    if (mode == Mode::Learn && rest_behind &&
        VideoCore::FrameSkip::mode_on.load(std::memory_order_relaxed) &&
        (rules.empty() || !region_worth)) {
        mode = Mode::Dormant;
        dormant_frames = 0;
        stale.clear();
        rules.clear();
        pending_rules.clear();
        rules_agreed = 0;
        LOG_INFO(HW_GPU, "dead work: the host is behind (frame skip on), resting for {} frames",
                 DORMANT_FRAMES);
    }
    if (mode == Mode::Learn) {
        // (test aid dead_work_fblog=3: where a learning frame first differs from the one
        // before it, at most 40 times: its operation's kind, target and inputs)
        if (FbLogLevel() == 3 && current_sigs != candidate_sigs && current_sigs.size() > 200) {
            static u32 told = 0;
            if (told++ < 40) {
                std::size_t k = 0;
                while (k < current_sigs.size() && k < candidate_sigs.size() &&
                       current_sigs[k] == candidate_sigs[k]) {
                    k++;
                }
                if (k >= current.size()) {
                    LOG_INFO(HW_GPU, "dead work differs in length only: {} operations, {} before",
                             current_sigs.size(), candidate_sigs.size());
                } else {
                    const Op& op = current[k];
                    std::string rd;
                    for (std::size_t r = 0; r < op.reads.size() && r < 4; r++) {
                        rd += fmt::format(" {:08X}+{:X}", op.reads[r].lower(),
                                          op.reads[r].upper() - op.reads[r].lower());
                    }
                    const u64 to = op.writes.empty() ? 0ull : op.writes.front().lower();
                    const u64 was = k < previous.size() && !previous[k].reads.empty()
                                        ? previous[k].reads.front().lower()
                                        : 0ull;
                    LOG_INFO(HW_GPU,
                             "dead work differs at op {} of {} (before {}): {} -> {:08X} reads{} | "
                             "the frame before read {:08X} there",
                             k, current_sigs.size(), candidate_sigs.size(), op.kind, to, rd, was);
                }
            }
        }
        if (current_sigs == candidate_sigs) {
            ++repeats;
        } else {
            repeats = 0;
            candidate_sigs = current_sigs;
        }
        if (repeats + 1 >= repeats_needed) {
            Analyze();
            repeats = 0;
            candidate_sigs.clear();
        }
        if (mode == Mode::Skip) {
            learn_frames = 0;
        } else if ((!rules.empty() || !pending_rules.empty()) && (region_worth || !RegionGainOn())) {
            learn_frames = 0; // rules by place are at work: no rest
        } else if (++learn_frames >= LEARN_FRAMES) {
            // Nothing to skip in this scene: rest, the frames cost nothing meanwhile.
            mode = Mode::Dormant;
            dormant_frames = 0;
            stale.clear();
            previous.clear();
            previous_writes.clear();
            // (rules by place too little worth to keep: dropped, never applied while resting)
            rules.clear();
            pending_rules.clear();
            rules_agreed = 0;
            LOG_INFO(HW_GPU, "dead work: nothing learned in {} frames, resting for {}",
                     LEARN_FRAMES, DORMANT_FRAMES);
        }
    }
    std::swap(previous, current);
    current.clear();
    std::swap(previous_writes, current_writes);
    current_writes.clear();
    current_sigs.clear();
    cursor = 0;
    frame_transfers = 0;
    diverged = false;
    present_tainted = frame_tainted;
    frame_tainted = false;
}

} // namespace Pica
