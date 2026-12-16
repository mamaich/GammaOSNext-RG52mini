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

#include "ScreenFxTile.h"

#include <math.h>
#include <string.h>

#include <algorithm>
#include <numeric>

namespace MelonNano
{
namespace ScreenFxTile
{

namespace
{

// the effects' numbers (ScreenFx.h)
enum
{
    PrescaleFastLcd = 1, LcdLight, LcdStrong, GridSoft, GridStrong, Hybrid, Scanline, PrescaleFast, Prescale3Fast,
    Dot, GridLight, GridMedium, GridHeavy, Subpixel, Lcd1x, Lcd3x, Retro
};

constexpr float kPi = 3.141592654f;

// the GLSL built-ins the shaders use, in float like the GPU
float SmoothStep(float e0, float e1, float x)
{
    float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float Mix(float a, float b, float t)
{
    return a * (1.0f - t) + b * t;
}

// RGB stripes one panel pixel wide (the other two channels at `off`), every
// other panel row darkened by `dark`, all of it lifted by `gain`
void Stripes(int px, int py, float off, float dark, float gain, float out[3])
{
    const float row = 1.0f - dark * (float)(py & 1);
    for (int c = 0; c < 3; c++)
        out[c] = (c == px % 3 ? 1.0f : off) * row * gain;
}

// how far into the soft line on the right and bottom edge of its DS pixel the
// pixel lies (0 inside, 1 on the edge); the line is `width` DS pixels wide
float EdgeLine(float fx, float fy, float width)
{
    return std::max(SmoothStep(1.0f - width, 1.0f, fx), SmoothStep(1.0f - width, 1.0f, fy));
}

// the fraction of the way through its DS pixel of a pixel centre: the centre
// of pixel u of n across s DS pixels is (2u + 1) s / 2n, in integers
float DsFraction(int u, int n, int s)
{
    const long num = (2L * u + 1) * s, den = 2L * n;
    return (float)(num % den) / (float)den;
}

bool gScreenAligned = false;

// panel pixels per pattern cell with the pattern on the panel's pixels: n panel pixels across
// s DS pixels, rounded, 2 at least
int AlignedCell(int n, int s)
{
    return std::max(2, (2 * n + s) / (2 * s));
}

// the fraction of the way through its cell of pixel u's centre, the cell counted from the edge
float CellFraction(int u, int n, int s)
{
    const int c = AlignedCell(n, s);
    return (float)(2 * (u % c) + 1) / (float)(2 * c);
}

bool HasStripes(int fx)
{
    return fx == PrescaleFastLcd || fx == LcdLight || fx == LcdStrong || fx == Hybrid;
}

bool HasDsPart(int fx)
{
    return fx == GridSoft || fx == GridStrong || fx == Hybrid || fx == Scanline || (fx >= Dot && fx <= Retro);
}

// azahar-nano's LCD set (gammaos_lcd_shaders.h: lcd1x and lcd3x by Gigaherz,
// lcd1x tweaked by jdgleaver, retro-v2 by Hyllian), as its present pass draws
// it on a 3DS screen, here on the DS screen shown w x h panel pixels big: the
// factor at a panel pixel whose centre is fxr, fyr of the way through its DS
// pixel. The look is keyed to the DS pixels and fades in with the scale: none
// at 1.5 panel pixels per DS pixel or less, full from 3 (azahar-nano's
// strength, from the smaller of the two axes' scales)
void AzaharLcd(int fx, float fxr, float fyr, int w, int h, float out[3])
{
    const float perDs = std::max(0.001f, std::min((float)w / 256.0f, (float)h / 192.0f));
    const float k = std::clamp((perDs - 1.5f) / 1.5f, 0.0f, 1.0f);
    if (fx == Lcd1x)
    {
        // a sine across and one down, their dark troughs on the DS pixels'
        // edges; the rows' dip is a quarter of the columns'
        const float down = (16.0f + sinf(2.0f * kPi * (fyr - 0.25f))) / 17.0f;
        const float across = (4.0f + sinf(2.0f * kPi * (fxr - 0.25f))) / 5.0f;
        out[0] = out[1] = out[2] = Mix(1.0f, down * across, k);
        return;
    }
    if (fx == Lcd3x)
    {
        // the rows as LCD1x's but crested a quarter pixel up; across, one sine per
        // channel, each a third of a DS pixel on from the one before, so red,
        // green and blue peak in turn from the left of the pixel to its right
        const float down = (16.0f + sinf(2.0f * kPi * fyr)) / 17.0f;
        const float shift[3] = {0.5f * kPi, (0.5f - 2.0f / 3.0f) * kPi, (0.5f - 4.0f / 3.0f) * kPi};
        for (int c = 0; c < 3; c++)
            out[c] = Mix(1.0f, down * (4.0f + sinf(2.0f * kPi * fxr + shift[c])) / 5.0f, k);
        return;
    }
    // Retro: the last 0.16 of each DS pixel across and down is the gap (0.36
    // of the light), its edge antialiased over one panel pixel; the square
    // itself brightens towards its bottom right. Worked out on light (the
    // square of the colour), so the colour's factor is the square root
    // (one panel pixel in DS pixels; with the pattern on the panel's pixels, in cells)
    const float px = gScreenAligned ? 1.0f / (float)AlignedCell(w, 256) : 1.0f / perDs;
    const float gx = std::clamp(std::clamp(fxr + 0.5f * px, 0.0f, 1.0f) - 0.84f, 0.0f, px) / px;
    const float gy = std::clamp(std::clamp(fyr + 0.5f * px, 0.0f, 1.0f) - 0.84f, 0.0f, px) / px;
    const float gap = std::max(gx, gy) * k;
    const float light = Mix(Mix(1.0f, 1.04f + fxr * fyr, k), 0.36f, gap);
    out[0] = out[1] = out[2] = sqrtf(light);
}

}

void Factor(int fx, int cell, int px, int py, int ux, int uy, int w, int h, float out[3])
{
    out[0] = out[1] = out[2] = 1.0f;
    if (fx == PrescaleFastLcd) { Stripes(px, py, 0.70f, 0.2f, 1.03f, out); return; }
    if (fx == LcdLight) { Stripes(px, py, 0.84f, 0.10f, 1.02f, out); return; }
    if (fx == LcdStrong) { Stripes(px, py, 0.58f, 0.30f, 1.08f, out); return; }
    if (!HasDsPart(fx))
        return;
    const float fxr = gScreenAligned ? CellFraction(ux, w, 256) : DsFraction(ux, w, 256);
    const float fyr = gScreenAligned ? CellFraction(uy, h, 192) : DsFraction(uy, h, 192);
    if (fx >= Lcd1x)
    {
        AzaharLcd(fx, fxr, fyr, w, h, out);
        return;
    }
    if (fx == GridSoft || fx == GridStrong)
    {
        const float k = fx == GridSoft ? Mix(1.04f, 0.70f, EdgeLine(fxr, fyr, 0.28f)) : Mix(1.08f, 0.45f, EdgeLine(fxr, fyr, 0.32f));
        out[0] = out[1] = out[2] = k;
        return;
    }
    if (fx == Hybrid)
    {
        Stripes(px, py, 0.86f, 0.0f, 1.0f, out);
        const float k = Mix(1.06f, 0.62f, EdgeLine(fxr, fyr, 0.28f));
        for (int c = 0; c < 3; c++)
            out[c] *= k;
        return;
    }
    if (fx == Scanline)
    {
        out[0] = out[1] = out[2] = Mix(1.05f, 0.60f, SmoothStep(1.0f - 0.35f, 1.0f, fyr));
        return;
    }
    // the 4xLCD family: where in its DS pixel the pixel lies, in cells
    const float n = (float)cell;
    const float qx = floorf(fxr * n), qy = floorf(fyr * n);
    const bool edge = n > 1.0f && (qx >= n - 1.0f || qy >= n - 1.0f);
    float k = 1.0f;
    if (fx == Dot)
    {
        const float c = (n - 1.0f) * 0.5f - 0.5f;
        const float d = sqrtf((qx - c) * (qx - c) + (qy - c) * (qy - c)) / std::max(n * 0.5f, 1.0f);
        k = edge ? 0.50f : (1.12f - 0.22f * d);
    }
    else if (fx == GridLight)
        k = edge ? 0.78f : 1.0f;
    else if (fx == GridMedium)
        k = edge ? 0.58f : 1.06f;
    else if (fx == GridHeavy)
        k = edge ? 0.40f : 1.10f - 0.08f * ((qx + qy) / std::max(n - 2.0f, 1.0f));
    else
    {
        // Subpixel: from four cells across an RGB triple and a gap per DS
        // pixel, a plain grid below that
        float m[3];
        if (n >= 4.0f)
        {
            if (qx < 1.0f) { m[0] = 1.00f; m[1] = 0.72f; m[2] = 0.72f; }
            else if (qx < 2.0f) { m[0] = 0.72f; m[1] = 1.00f; m[2] = 0.72f; }
            else if (qx < 3.0f) { m[0] = 0.72f; m[1] = 0.72f; m[2] = 1.00f; }
            else { m[0] = m[1] = m[2] = 0.45f; }
            if (qy >= n - 1.0f)
                for (float& v : m)
                    v *= 0.55f;
        }
        else
            m[0] = m[1] = m[2] = edge ? 0.75f : 1.0f;
        for (int c = 0; c < 3; c++)
            out[c] = m[c] * 1.08f;
        return;
    }
    out[0] = out[1] = out[2] = k;
}

Tile Build(int fx, int cell, int x0, int y0, int w, int h, bool turned, int maxSide)
{
    Tile t;
    if (w <= 0 || h <= 0 || (!HasStripes(fx) && !HasDsPart(fx)))
        return t;
    // the period across and down: the DS pixel fraction repeats after
    // w / gcd(w, 256) pixels (and h / gcd(h, 192)), the stripes after 3, the
    // dark rows after 2
    // (with the pattern on the panel's pixels: one cell)
    const int dsW = gScreenAligned ? AlignedCell(w, 256) : w / std::gcd(w, 256);
    const int dsH = gScreenAligned ? AlignedCell(h, 192) : h / std::gcd(h, 192);
    int tw = 1, th = 1;
    if (HasDsPart(fx))
    {
        tw = dsW;
        th = dsH;
    }
    if (HasStripes(fx))
    {
        tw = std::lcm(tw, 3);
        th = std::lcm(th, 2);
    }
    if (tw > maxSide || th > maxSide)
    {
        tw = w;
        th = h;
    }
    t.W = tw;
    t.H = th;
    t.Rgb.resize((size_t)tw * th * 3);
    for (int ly = 0; ly < th; ly++)
        for (int lx = 0; lx < tw; lx++)
        {
            const int ux = turned ? w - 1 - lx : lx, uy = turned ? h - 1 - ly : ly;
            Factor(fx, cell, x0 + lx, y0 + ly, ux, uy, w, h, &t.Rgb[((size_t)ly * tw + lx) * 3]);
        }
    // one factor everywhere (the 4xLCD family at one cell per DS pixel): no tile
    bool same = true;
    for (size_t i = 3; i < t.Rgb.size() && same; i++)
        same = t.Rgb[i] == t.Rgb[i % 3];
    if (same)
    {
        memcpy(t.Gain, t.Rgb.data(), sizeof(t.Gain));
        t.Mode = (t.Gain[0] == 1.0f && t.Gain[1] == 1.0f && t.Gain[2] == 1.0f) ? Tile::None : Tile::Uniform;
        t.Rgb.clear();
        t.W = t.H = 0;
        return t;
    }
    t.Mode = Tile::Repeat;
    return t;
}

void Spread(const Tile& t, int W, int H, std::vector<float>& rgb)
{
    rgb.assign((size_t)W * H * 3, 1.0f);
    if (t.Mode != Tile::Repeat || t.W <= 0 || t.H <= 0)
        return;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            memcpy(&rgb[((size_t)y * W + x) * 3], &t.Rgb[((size_t)(y % t.H) * t.W + (x % t.W)) * 3], 3 * sizeof(float));
}

void InPass(int fx, int cell, const bool turned[2], int n, int& mode, float gain[3], std::vector<float>& tiles)
{
    mode = Tile::None;
    gain[0] = gain[1] = gain[2] = 1.0f;
    tiles.assign((size_t)8 * n * n * 4, 1.0f);
    bool anyTile = false, oneGain = true, haveGain = false;
    std::vector<float> rgb;
    for (int screen = 0; screen < 2; screen++)
        for (int k = 1; k <= 4; k++)
        {
            Tile t = Build(fx, cell, 0, 0, 256 * k, 192 * k, turned[screen], n);
            if (t.Mode == Tile::Repeat && (n % t.W != 0 || n % t.H != 0))
                t.Mode = Tile::None;    // (never at these scales)
            if (t.Mode == Tile::Repeat)
            {
                anyTile = true;
                Spread(t, n, n, rgb);
            }
            else
            {
                rgb.assign((size_t)n * n * 3, 1.0f);
                for (size_t p = 0; p < rgb.size(); p++)
                    rgb[p] = t.Gain[p % 3];
                if (haveGain && memcmp(gain, t.Gain, 3 * sizeof(float)) != 0)
                    oneGain = false;
                memcpy(gain, t.Gain, 3 * sizeof(float));
                haveGain = true;
            }
            float* to = &tiles[(size_t)(screen * 4 + k - 1) * n * n * 4];
            for (size_t px = 0; px < (size_t)n * n; px++)
            {
                to[px * 4 + 0] = rgb[px * 3 + 0];
                to[px * 4 + 1] = rgb[px * 3 + 1];
                to[px * 4 + 2] = rgb[px * 3 + 2];
                to[px * 4 + 3] = 1.0f;
            }
        }
    if (!anyTile && oneGain)
    {
        tiles.clear();
        mode = (gain[0] == 1.0f && gain[1] == 1.0f && gain[2] == 1.0f) ? Tile::None : Tile::Uniform;
        return;
    }
    if (!oneGain && !anyTile)
        gain[0] = gain[1] = gain[2] = 1.0f;
    mode = Tile::Repeat;
}

namespace
{
// IEEE half float, round to nearest even (the factors are between 0.1 and 2)
uint16_t Half(float f)
{
    uint32_t x;
    memcpy(&x, &f, sizeof(x));
    const uint32_t sign = (x >> 16) & 0x8000u;
    const int exp = (int)((x >> 23) & 0xFF) - 127 + 15;
    const uint32_t mant = x & 0x7FFFFFu;
    if (exp <= 0)
        return (uint16_t)sign;
    if (exp >= 31)
        return (uint16_t)(sign | 0x7C00u);
    uint32_t h = sign | ((uint32_t)exp << 10) | (mant >> 13);
    const uint32_t rest = mant & 0x1FFFu;
    if (rest > 0x1000u || (rest == 0x1000u && (h & 1u)))
        h++;
    return (uint16_t)h;
}
}

void ToRgba(const std::vector<float>& rgb, std::vector<uint16_t>& rgba)
{
    const size_t n = rgb.size() / 3;
    rgba.resize(n * 4);
    for (size_t i = 0; i < n; i++)
    {
        rgba[i * 4 + 0] = Half(rgb[i * 3 + 0]);
        rgba[i * 4 + 1] = Half(rgb[i * 3 + 1]);
        rgba[i * 4 + 2] = Half(rgb[i * 3 + 2]);
        rgba[i * 4 + 3] = 0x3C00u;     // 1.0
    }
}

void SetScreenAligned(bool on)
{
    gScreenAligned = on;
}

bool ScreenAligned()
{
    return gScreenAligned;
}

}
}
