// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <algorithm>
#include <cmath>
#include <compare>
#include "common/common_types.h"
#include "common/math_util.h"

namespace VideoCore {

/// GammaOS: an internal resolution scale in quarter steps of the native 3DS resolution: 0.25x is
/// 1, 1x is 4, 1.5x is 6, 6x is 24. A type of its own, not an integer factor, so nothing can
/// multiply it into a size or divide a size by it.
///
/// One rule maps the 3DS pixel grid onto a surface's pixel grid: edge x lands on
/// Edge(x) = floor(x * q / 4). It is applied to edges only, never to a size: the scaled size of
/// [lo, hi) is Edge(hi) - Edge(lo). Edge is monotonic, so rectangles that share an edge in 3DS
/// pixels share it after scaling (no gap, no overlap).
class ResScale {
public:
    static constexpr u16 kNative = 4;
    static constexpr u16 kMaxQuarters = 72;      // 18x, the setting's ceiling
    static constexpr u16 kFillQuarters = 0xFFFF; // fill surfaces match every scale

    constexpr ResScale() noexcept = default;

    static constexpr ResScale FromQuarters(u32 quarters) noexcept {
        ResScale s;
        s.q = static_cast<u16>(std::clamp<u32>(quarters, 1, kMaxQuarters));
        return s;
    }
    static constexpr ResScale FromWhole(u32 factor) noexcept {
        return FromQuarters(factor * 4);
    }
    /// factor must be finite and above 0; it rounds to the nearest quarter.
    static ResScale FromFactor(double factor) noexcept {
        return FromQuarters(static_cast<u32>(
            std::clamp(std::lround(factor * 4.0), 1L, static_cast<long>(kMaxQuarters))));
    }
    static constexpr ResScale Fill() noexcept {
        ResScale s;
        s.q = kFillQuarters;
        return s;
    }

    constexpr u16 Quarters() const noexcept {
        return q;
    }
    constexpr bool IsNative() const noexcept {
        return q == kNative;
    }
    constexpr bool IsWhole() const noexcept {
        return q % 4 == 0;
    }
    constexpr bool IsBelowNative() const noexcept {
        return q < kNative;
    }
    constexpr bool IsFill() const noexcept {
        return q == kFillQuarters;
    }
    constexpr float ToFloat() const noexcept {
        return static_cast<float>(q) / 4.0f;
    }

    /// The whole scale at or below this one, never below 1x (the whole-steps switch: what a core
    /// rendering whole factors only did with "1.5", and never slower than the value picked).
    constexpr ResScale FlooredWhole() const noexcept {
        return q <= kNative ? ResScale{} : FromQuarters(q / 4 * 4);
    }

    /// Surface-local edges (never negative). Never called on a fill.
    constexpr u32 Edge(u32 x) const noexcept {
        return static_cast<u32>((u64{x} * q) >> 2);
    }
    /// The same, rounding up: the far edge of a render area that must not lose a partly
    /// covered pixel.
    constexpr u32 EdgeCeil(u32 x) const noexcept {
        return static_cast<u32>((u64{x} * q + 3) >> 2);
    }
    /// Viewport edges can be negative: >> on a negative value floors (C++20).
    constexpr s32 EdgeSigned(s32 x) const noexcept {
        return static_cast<s32>((s64{x} * q) >> 2);
    }
    /// A scissor edge: the first scaled pixel whose centre lies at or past 3DS edge x (the
    /// scissor test compares pixel centres). Equal to EdgeSigned at whole and half steps.
    constexpr s32 EdgeCentre(s32 x) const noexcept {
        return static_cast<s32>((s64{x} * 2 * q + 3) >> 3);
    }
    constexpr Common::Rectangle<u32> Rect(const Common::Rectangle<u32>& r) const noexcept {
        return {Edge(r.left), Edge(r.top), Edge(r.right), Edge(r.bottom)};
    }
    /// True when Edge(x) needs no rounding.
    constexpr bool IsExactAt(u32 x) const noexcept {
        return (u64{x} * q) % 4 == 0;
    }

    constexpr auto operator<=>(const ResScale&) const noexcept = default;

private:
    u16 q = kNative;
};

/// GammaOS: the scale each 3DS screen renders at (per-screen resolution).
struct ScreenScales {
    ResScale top{};
    ResScale bottom{};
    constexpr ResScale Max() const noexcept {
        return std::max(top, bottom);
    }
    constexpr bool Split() const noexcept {
        return top != bottom;
    }
    constexpr bool operator==(const ScreenScales&) const noexcept = default;
};

static_assert(ResScale::FromQuarters(6).Edge(240u) == 360 &&
              ResScale::FromQuarters(6).Edge(400u) == 600);
static_assert(ResScale::FromQuarters(1).Edge(8u) == 2); // smallest tiled extent at 0.25x
static_assert(ResScale::FromQuarters(3).Edge(1u) == 0); // why linear surfaces stay at 1x or more
static_assert(ResScale::FromQuarters(8).Edge(123u) == 246);
static_assert(ResScale::FromQuarters(6).EdgeSigned(-3) == -5);
static_assert(ResScale::FromQuarters(6).EdgeCentre(-3) == ResScale::FromQuarters(6).EdgeSigned(-3));
static_assert(ResScale::FromQuarters(6).EdgeCentre(3) == ResScale::FromQuarters(6).EdgeSigned(3));
static_assert(ResScale::FromQuarters(3).EdgeCentre(1) == 1); // 0.75x: pixel 0's centre is outside
static_assert(ResScale::FromQuarters(8).EdgeCentre(5) == 10);
static_assert(ResScale::FromQuarters(6).FlooredWhole() == ResScale{});
static_assert(ResScale::FromQuarters(10).FlooredWhole() == ResScale::FromQuarters(8));
static_assert(ResScale::FromQuarters(2).FlooredWhole() == ResScale{});
static_assert(ResScale::Fill() > ResScale::FromQuarters(ResScale::kMaxQuarters));

} // namespace VideoCore
