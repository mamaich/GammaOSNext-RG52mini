/*
    Copyright 2026 TheGammaSqueeze

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonds-nano is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonds-nano. If not, see http://www.gnu.org/licenses/.
*/

// The look of the LCD screen effects (ScreenFx.h) as factor tiles. Every
// effect multiplies the screen's colour by a factor that depends only on the
// panel pixel: the RGB stripes and dark rows on the panel's own pixels, the
// grids, scanlines, dots and azahar-nano's LCD set on where in its DS pixel
// the panel pixel lies. At a given screen size on the panel both repeat after
// a few pixels (5 at 2.5 panel pixels per DS pixel, 4 at 4), so the factors of
// one period, worked out here exactly as drastic-nano's shaders of these names
// (and azahar-nano's present pass, for its set) compute them, are
// all a pass needs: one fetch of a small tile that repeats over the screen
// and a multiply, where a pixel's own maths would cost the Mali-G52 tens of
// instructions over a million pixels a frame.

#ifndef MELONDS_NANO_SCREENFXTILE_H
#define MELONDS_NANO_SCREENFXTILE_H

#include <stdint.h>

#include <vector>

namespace MelonNano
{
namespace ScreenFxTile
{

// The effect's factor at one panel pixel (red, green, blue). px, py: the
// pixel in the panel's scan order (from the top left of its part of the
// image); ux, uy: the pixel on the upright screen, whose rectangle is w x h
// panel pixels; cell: ScreenFx::Cell(). The DS position is worked out in
// integers (a pixel centre on a DS pixel's edge belongs to the pixel on its
// right or below, as exact arithmetic has it). Unclamped: the target clamps
void Factor(int fx, int cell, int px, int py, int ux, int uy, int w, int h, float out[3]);

// What a pass is given for one screen: nothing (the effect has no factor),
// one factor for every pixel, or a tile of W x H factors repeating from the
// rectangle's top left
struct Tile
{
    enum Kind { None = 0, Uniform = 1, Repeat = 2 };
    int Mode = None;
    float Gain[3] {1.0f, 1.0f, 1.0f};
    int W = 0, H = 0;
    std::vector<float> Rgb;    // W x H x 3, rows top to bottom
};

// The tile of one screen drawn as a w x h rectangle whose top left is at
// x0, y0 of its panel part, turned by 180 degrees in the part when `turned`.
// The tile repeats from the rectangle's top left; it is as small as the
// effect's period allows (at most maxSide across and down, else the whole
// rectangle, not repeating)
Tile Build(int fx, int cell, int x0, int y0, int w, int h, bool turned, int maxSide = 1024);

// the same tile resampled onto a W x H grid (a whole number of periods each
// way, W and H multiples of t.W and t.H), for passes that share one size
void Spread(const Tile& t, int W, int H, std::vector<float>& rgb);

// The fused pass's factors (VKRenderer::SetOutputFx()): each DS screen
// composed into the scanout image at scale 1 to 4 from its part's top left,
// turned by 180 degrees when its panel is mounted upside down: n x n tiles
// of RGBA factors, layer screen * 4 + scale - 1 (n a whole number of periods at every
// scale: 12). Mode 0 when the effect has no factor, 1 when it is one factor
// everywhere (gain, no tiles), else 2
void InPass(int fx, int cell, const bool turned[2], int n, int& mode, float gain[3], std::vector<float>& tiles);
// Where the effects that follow the DS pixels (the grids, scanlines, dots and azahar-nano's
// set) lay their pattern (Settings::Key::ShaderAlign). Off: on the DS pixels, each line on a
// DS pixel's edge, which leaves the lines of unequal widths where the scale is not whole (the
// RP Duo Lite's panels show a DS pixel 5.625 and 3.75 panel pixels big). On: on the panel's
// own pixels, a cell of the scale rounded to whole panel pixels (2 at least) counted from the
// screen's edge, as the GammaOS Pico's Filter Alignment does: every line and cell the same
// width; the colour still comes from the DS pixel under the panel pixel. The RGB stripes
// follow the panel's pixels either way. Read by Factor() and Build(); the tiles are made
// again when it changes (VkPresent::SetFx()).
void SetScreenAligned(bool on);
bool ScreenAligned();

// the factors as RGBA (A = 1) half floats for an RGBA16F image: 11 bits of
// mantissa, a factor off by at most 1/2048 of itself (an eighth of a level of
// 255 on white), half the bytes per texel of RGBA32F
void ToRgba(const std::vector<float>& rgb, std::vector<uint16_t>& rgba);

}
}

#endif // MELONDS_NANO_SCREENFXTILE_H
