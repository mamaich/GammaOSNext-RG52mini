/*
    Copyright 2016-2026 melonDS team, GammaOS

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

// The menu's draw lists drawn into memory (MenuGfx::Raster()).
//
// The gameplay cards (RaUi) are pictures made once and then only moved and
// faded by the renderer's overlay, so they are drawn here, on the CPU, off
// the emulation thread. The geometry is the panels' (MenuGfx.cpp, Build()):
// units become pixels with the same rounding, text and icons are the pack's
// coverage put on whole pixels (texel for pixel at the pack's own size,
// bilinear when scaled), the round shapes get the same coverage at pixel
// centres, and the fades the same ramps. So a card looks as the menu's own
// drawing would draw it on that panel. The result is premultiplied RGBA:
// the overlay lays it over the game with "one, one minus source alpha".

#include "MenuPack.h"

#include <math.h>
#include <string.h>

#include <algorithm>

#include "StateSlots.h"

namespace MelonNano
{

using namespace MenuArt;

namespace
{

// what is drawn: premultiplied RGBA in floats while the list is drawn
struct Canvas
{
    int W = 0, H = 0;
    std::vector<float> Px;
    // the clip in force (px), and a ClipFade()'s soft edges
    int X0 = 0, Y0 = 0, X1 = 0, Y1 = 0;
    bool FadeOn = false;
    float FadeX0 = 0, FadeX1 = 0, FadeL = 0, FadeR = 0;

    void NoClip()
    {
        X0 = Y0 = 0;
        X1 = W;
        Y1 = H;
        FadeOn = false;
    }
    float Ramp(int x) const
    {
        if (!FadeOn)
            return 1.0f;
        const float c = (float)x + 0.5f;
        float f = 1.0f;
        if (FadeL > 0)
            f *= std::clamp((c - FadeX0) / FadeL, 0.0f, 1.0f);
        if (FadeR > 0)
            f *= std::clamp((FadeX1 - c) / FadeR, 0.0f, 1.0f);
        return f;
    }
    // straight colour rgb (0..1) at alpha a over what is there
    void Put(int x, int y, const float* rgb, float a)
    {
        if (x < X0 || x >= X1 || y < Y0 || y >= Y1 || a <= 0.0f)
            return;
        a = std::min(a, 1.0f) * Ramp(x);
        float* d = &Px[((size_t)y * W + x) * 4];
        const float k = 1.0f - a;
        d[0] = rgb[0] * a + d[0] * k;
        d[1] = rgb[1] * a + d[1] * k;
        d[2] = rgb[2] * a + d[2] * k;
        d[3] = a + d[3] * k;
    }
};

struct Colour
{
    float Rgb[3];
    float A;
};

// the colour as the panels get it: eight bits a channel (MenuGfx Pack8())
Colour MakeColour(uint32_t rgb, float alpha)
{
    Colour c;
    c.Rgb[0] = (float)((rgb >> 16) & 255) / 255.0f;
    c.Rgb[1] = (float)((rgb >> 8) & 255) / 255.0f;
    c.Rgb[2] = (float)(rgb & 255) / 255.0f;
    const float a = std::clamp(alpha, 0.0f, 1.0f);
    c.A = (float)(int)(a * 255.0f + 0.5f) / 255.0f;
    return c;
}

void FillRect(Canvas& cv, int x, int y, int w, int h, const Colour& c)
{
    const int x0 = std::max(x, cv.X0), y0 = std::max(y, cv.Y0);
    const int x1 = std::min(x + w, cv.X1), y1 = std::min(y + h, cv.Y1);
    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++)
            cv.Put(px, py, c.Rgb, c.A);
}

// coverage over the pixels of a box, cov(u, v) at the pixel centre from the box's corner
template <typename F>
void Cover(Canvas& cv, float bx0, float by0, float bx1, float by1, const Colour& c, F cov)
{
    const int x0 = std::max((int)floorf(bx0), cv.X0), y0 = std::max((int)floorf(by0), cv.Y0);
    const int x1 = std::min((int)ceilf(bx1), cv.X1), y1 = std::min((int)ceilf(by1), cv.Y1);
    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++)
        {
            const float cx = (float)px + 0.5f, cy = (float)py + 0.5f;
            if (cx < bx0 || cx >= bx1 || cy < by0 || cy >= by1)
                continue;
            const float a = cov(cx, cy);
            if (a > 0.0f)
                cv.Put(px, py, c.Rgb, c.A * std::min(a, 1.0f));
        }
}

float Clamp01(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }

// the atlas's coverage at texel coordinates (u, v), bilinear (0 outside)
float AtlasLinear(const Pack& pk, float u, float v)
{
    const float fx = u - 0.5f, fy = v - 0.5f;
    const int ix = (int)floorf(fx), iy = (int)floorf(fy);
    const float tx = fx - (float)ix, ty = fy - (float)iy;
    auto at = [&](int x, int y) -> float
    {
        x = std::clamp(x, 0, (int)pk.AtlasW - 1);
        y = std::clamp(y, 0, (int)pk.AtlasH - 1);
        return (float)pk.Atlas[(size_t)y * pk.AtlasW + x];
    };
    const float a = at(ix, iy) * (1 - tx) + at(ix + 1, iy) * tx;
    const float b = at(ix, iy + 1) * (1 - tx) + at(ix + 1, iy + 1) * tx;
    return (a * (1 - ty) + b * ty) / 255.0f;
}

// a part of the atlas (sx, sy, sw, sh texels) as a mask over the box (px):
// texel for pixel when the sizes match, bilinear otherwise
void Mask(Canvas& cv, const Pack& pk, int sx, int sy, int sw, int sh, float x, float y, float w, float h,
          const Colour& c, bool linear)
{
    if (sw <= 0 || sh <= 0 || w <= 0 || h <= 0)
        return;
    const bool exact = !linear && w == (float)sw && h == (float)sh && x == floorf(x) && y == floorf(y);
    Cover(cv, x, y, x + w, y + h, c, [&](float cx, float cy) -> float
    {
        const float u = (float)sx + (cx - x) / w * (float)sw;
        const float v = (float)sy + (cy - y) / h * (float)sh;
        if (exact || !linear)
        {
            const int tx = std::clamp((int)floorf(u), 0, (int)pk.AtlasW - 1);
            const int ty = std::clamp((int)floorf(v), 0, (int)pk.AtlasH - 1);
            return (float)pk.Atlas[(size_t)ty * pk.AtlasW + tx] / 255.0f;
        }
        return AtlasLinear(pk, u, v);
    });
}

// a picture's texel (straight RGBA, 0..1), clamped to its edge, bilinear
void PicLinear(const Picture& p, float u, float v, float* out)
{
    const float fx = u - 0.5f, fy = v - 0.5f;
    const int ix = (int)floorf(fx), iy = (int)floorf(fy);
    const float tx = fx - (float)ix, ty = fy - (float)iy;
    const float wts[4] = {(1 - tx) * (1 - ty), tx * (1 - ty), (1 - tx) * ty, tx * ty};
    const int xs[4] = {ix, ix + 1, ix, ix + 1}, ys[4] = {iy, iy, iy + 1, iy + 1};
    out[0] = out[1] = out[2] = out[3] = 0;
    for (int i = 0; i < 4; i++)
    {
        const int x = std::clamp(xs[i], 0, p.W - 1), y = std::clamp(ys[i], 0, p.H - 1);
        const uint8_t* t = &p.Rgba[((size_t)y * p.W + x) * 4];
        for (int ch = 0; ch < 4; ch++)
            out[ch] += wts[i] * (float)t[ch] / 255.0f;
    }
}

// a picture into the box, as MenuFS Picture() draws it: n x n bilinear taps
// a pixel where it is shrunk n times or more, its colour times the colour's,
// its alpha times the colour's
void DrawPicture(Canvas& cv, const Picture& p, int x, int y, int w, int h, const Colour& c)
{
    if (p.W <= 0 || p.H <= 0 || w <= 0 || h <= 0 || p.Rgba.size() < (size_t)p.W * p.H * 4)
        return;
    const float rx = (float)p.W / (float)w, ry = (float)p.H / (float)h;
    const int nx = std::clamp((int)ceilf(rx - 0.001f), 1, 8), ny = std::clamp((int)ceilf(ry - 0.001f), 1, 8);
    const int x0 = std::max(x, cv.X0), y0 = std::max(y, cv.Y0);
    const int x1 = std::min(x + w, cv.X1), y1 = std::min(y + h, cv.Y1);
    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++)
        {
            const float u = ((float)(px - x) + 0.5f) * rx, v = ((float)(py - y) + 0.5f) * ry;
            float sum[4] = {0, 0, 0, 0};
            for (int j = 0; j < ny; j++)
                for (int i = 0; i < nx; i++)
                {
                    const float ou = (((float)i + 0.5f) / (float)nx - 0.5f) * rx;
                    const float ov = (((float)j + 0.5f) / (float)ny - 0.5f) * ry;
                    float t[4];
                    PicLinear(p, u + ou, v + ov, t);
                    for (int ch = 0; ch < 4; ch++)
                        sum[ch] += t[ch];
                }
            const float n = (float)(nx * ny);
            const float rgb[3] = {sum[0] / n * c.Rgb[0], sum[1] / n * c.Rgb[1], sum[2] / n * c.Rgb[2]};
            cv.Put(px, py, rgb, c.A * sum[3] / n);
        }
}

}

void MenuGfx::Raster(const MenuDrawList& list, int w, int h, std::vector<uint8_t>& rgba)
{
    rgba.assign((size_t)std::max(w, 0) * std::max(h, 0) * 4, 0);
    const ListMetrics* m = (const ListMetrics*)list.Metrics;
    if (w <= 0 || h <= 0 || !m || !m->P)
        return;
    Canvas cv;
    cv.W = w;
    cv.H = h;
    cv.Px.assign((size_t)w * h * 4, 0.0f);
    cv.NoClip();
    const float S = m->S, K = m->K;
    const Pack* pk = m->P;
    int ox = 0;     // Translate(), px
    auto U = [&](float v) { return Rnd(v * S); };

    for (const MenuDrawList::Cmd& c : list.Cmds)
    {
        const Colour col = MakeColour(c.Rgb, c.Alpha);
        switch (c.Kind)
        {
        case CFill:
            if (c.Alpha > 0)
                FillRect(cv, U(c.F[0]) + ox, U(c.F[1]), U(c.F[2]), U(c.F[3]), col);
            break;
        case CFade:
        case CFadeV:
        {
            // the alpha from one edge to the other, at pixel centres (the
            // vertex colours' interpolation)
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), bw = U(c.F[2]), bh = U(c.F[3]);
            if (bw <= 0 || bh <= 0)
                break;
            const float a0 = MakeColour(c.Rgb, c.F[4]).A, a1 = MakeColour(c.Rgb, c.F[5]).A;
            const bool across = c.Kind == CFade;
            Cover(cv, (float)x, (float)y, (float)(x + bw), (float)(y + bh), MakeColour(c.Rgb, 1.0f),
                  [&](float cx, float cy)
            {
                const float t = across ? (cx - (float)x) / (float)bw : (cy - (float)y) / (float)bh;
                return a0 + (a1 - a0) * t;
            });
            break;
        }
        case CFrame:
        {
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), bw = U(c.F[2]), bh = U(c.F[3]);
            const int r = std::max(U(c.F[4]), 1);
            FillRect(cv, x, y, bw, r, col);
            FillRect(cv, x, y + bh - r, bw, r, col);
            FillRect(cv, x, y + r, r, bh - 2 * r, col);
            FillRect(cv, x + bw - r, y + r, r, bh - 2 * r, col);
            break;
        }
        case CLine:
        {
            const float x0 = c.F[0] * S + (float)ox, y0 = c.F[1] * S, x1 = c.F[2] * S + (float)ox, y1 = c.F[3] * S;
            const float wpx = c.F[4] > 0 ? std::max(c.F[4] * S, 1.0f) : 1.0f;
            if (x0 == x1 || y0 == y1)
            {
                const int t = std::max(1, Rnd(wpx));
                if (y0 == y1)
                    FillRect(cv, Rnd(std::min(x0, x1)), Rnd(y0 - wpx * 0.5f), Rnd(fabsf(x1 - x0)), t, col);
                else
                    FillRect(cv, Rnd(x0 - wpx * 0.5f), Rnd(std::min(y0, y1)), t, Rnd(fabsf(y1 - y0)), col);
                break;
            }
            // slanted: the band along it, a pixel of fringe, no caps
            const float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
            const float ux = dx / len, uy = dy / len, hw = wpx * 0.5f;
            Cover(cv, std::min(x0, x1) - hw - 1, std::min(y0, y1) - hw - 1, std::max(x0, x1) + hw + 1,
                  std::max(y0, y1) + hw + 1, col, [&](float cx, float cy)
            {
                const float px = cx - x0, py = cy - y0;
                const float along = px * ux + py * uy;
                if (along < 0.0f || along > len)
                    return 0.0f;
                const float across = fabsf(-px * uy + py * ux);
                return Clamp01(hw + 0.5f - across);
            });
            break;
        }
        case CPill:
        case CRound:
        {
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), bw = U(c.F[2]), bh = U(c.F[3]);
            if (bw <= 0 || bh <= 0)
                break;
            const float fw = (float)bw, fh = (float)bh;
            if (c.Kind == CPill)
            {
                const float r = fh * 0.5f;
                Cover(cv, (float)x, (float)y, (float)(x + bw), (float)(y + bh), col, [&](float cx, float cy)
                {
                    const float u = cx - (float)x, v = cy - (float)y;
                    const float mx = std::clamp(u, r, fw - r);
                    return Clamp01(r - hypotf(u - mx, v - r) + 0.5f);
                });
            }
            else
            {
                const float r = std::max(std::min(c.F[4] * S, std::min(fw, fh) * 0.5f), 0.001f);
                Cover(cv, (float)x, (float)y, (float)(x + bw), (float)(y + bh), col, [&](float cx, float cy)
                {
                    const float qx = fabsf(cx - (float)x - fw * 0.5f) - (fw * 0.5f - r);
                    const float qy = fabsf(cy - (float)y - fh * 0.5f) - (fh * 0.5f - r);
                    const float d = hypotf(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - r;
                    return Clamp01(0.5f - d);
                });
            }
            break;
        }
        case CRoundFade:
        {
            // the round box's coverage times the alpha from the left edge to the
            // right (at pixel centres, as the vertex colours interpolate)
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), bw = U(c.F[2]), bh = U(c.F[3]);
            if (bw <= 0 || bh <= 0)
                break;
            const float fw = (float)bw, fh = (float)bh;
            const float r = std::max(std::min(c.F[4] * S, std::min(fw, fh) * 0.5f), 0.001f);
            const float a0 = MakeColour(c.Rgb, c.F[5]).A, a1 = MakeColour(c.Rgb, c.F[6]).A;
            const bool down = c.Sub == 1;
            Cover(cv, (float)x, (float)y, (float)(x + bw), (float)(y + bh), MakeColour(c.Rgb, 1.0f),
                  [&](float cx, float cy)
            {
                const float qx = fabsf(cx - (float)x - fw * 0.5f) - (fw * 0.5f - r);
                const float qy = fabsf(cy - (float)y - fh * 0.5f) - (fh * 0.5f - r);
                const float d = hypotf(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - r;
                const float t = down ? (cy - (float)y) / fh : (cx - (float)x) / fw;
                return Clamp01(0.5f - d) * (a0 + (a1 - a0) * t);
            });
            break;
        }
        case CDisc:
        case CRing:
        {
            const float cx0 = (float)(U(c.F[0]) + ox), cy0 = (float)U(c.F[1]);
            const float r = c.Kind == CDisc ? (float)U(c.F[2]) : c.F[2] * S;
            const float s = c.Kind == CRing ? c.F[3] * S : 0.0f;
            const float bx = floorf(cx0 - r - 1), by = floorf(cy0 - r - 1), n = floorf(r * 2 + 3);
            const bool disc = c.Kind == CDisc;
            Cover(cv, bx, by, bx + n, by + n, col, [&](float cx, float cy)
            {
                const float d = hypotf(cx - cx0, cy - cy0);
                return disc ? Clamp01(r - d + 0.5f) : Clamp01(r - d + 0.5f) - Clamp01(r - s - d + 0.5f);
            });
            break;
        }
        case CDim:
            FillRect(cv, 0, 0, w, h, MakeColour(0, c.Alpha));
            break;
        case CIcon:
        case CIconMid:
        case CIconScaled:
        {
            if (c.Sub >= (uint8_t)MenuIcon::Count)
                break;
            const IconRect& ir = pk->Icons[c.Sub];
            if (!ir.W)
                break;
            if (c.Kind == CIconScaled)
            {
                const int x = U(c.F[0]) + ox, y = U(c.F[1]), bw = U(c.F[2]), bh = U(c.F[3]);
                Mask(cv, *pk, ir.X, ir.Y, ir.W, ir.H, (float)x, (float)y, (float)bw, (float)bh, col, true);
                break;
            }
            const float iw = K == 1.0f ? (float)ir.W : (float)Rnd(ir.W * K);
            const float ih = K == 1.0f ? (float)ir.H : (float)Rnd(ir.H * K);
            float x, y;
            if (c.Kind == CIcon)
            {
                x = (float)(U(c.F[0]) + ox);
                y = (float)U(c.F[1]);
            }
            else
            {
                x = (float)(U(c.F[0]) + ox - (int)iw / 2);
                y = (float)(U(c.F[1]) - (int)ih / 2);
            }
            Mask(cv, *pk, ir.X, ir.Y, ir.W, ir.H, x, y, iw, ih, col, K != 1.0f);
            break;
        }
        case CBitmap:
        {
            if (c.Arg < 0 || c.Arg >= (int)list.Pics.size() || !list.Pics[c.Arg])
                break;
            DrawPicture(cv, *list.Pics[c.Arg], U(c.F[0]) + ox, U(c.F[1]), U(c.F[2]), U(c.F[3]), col);
            break;
        }
        case CText:
        {
            if (c.Sub >= (uint8_t)MenuFont::Count || c.Arg < 0 || (size_t)c.Arg >= list.Strings.size())
                break;
            const Font& f = pk->Fonts[c.Sub];
            const char* s = list.Strings.c_str() + c.Arg;
            const bool upper = c.Flags & FUpper;
            const int ls = LetterSpacingPack(*m, c.F[2]);
            const int tw = WidthPx(*m, Width64(*m, f, s, ls, upper));
            int x = U(c.F[0]) + ox;
            const int align = c.Flags & FAlignMask;
            if (align == (int)MenuAlign::Middle)
                x -= tw / 2;
            else if (align == (int)MenuAlign::End)
                x -= tw;
            const int base = U(c.F[1]);
            int64_t pen = 0;
            uint32_t prev = 0;
            while (*s)
            {
                uint32_t code = NextCode(s);
                if (upper)
                    code = Upper(code);
                pen += pk->KernOf(f, prev, code);
                const Glyph* g = pk->Find(f, code);
                if (g)
                {
                    if (g->W && g->H)
                    {
                        const int gxPack = (int)((pen + 32) >> 6) + g->Xo;
                        if (K == 1.0f)
                            Mask(cv, *pk, g->X, g->Y, g->W, g->H, (float)(x + gxPack), (float)(base + g->Yo), g->W, g->H,
                                 col, false);
                        else
                            Mask(cv, *pk, g->X, g->Y, g->W, g->H, (float)x + gxPack * K, (float)base + g->Yo * K, g->W * K,
                                 g->H * K, col, true);
                    }
                    pen += g->Adv;
                }
                pen += (int64_t)ls * 64;
                prev = code;
            }
            break;
        }
        case CClip:
        {
            int x = U(c.F[0]) + ox, y = U(c.F[1]), bw = U(c.F[2]), bh = U(c.F[3]);
            const int x1 = std::min(x + bw, w), y1 = std::min(y + bh, h);
            x = std::max(x, 0);
            y = std::max(y, 0);
            cv.X0 = x;
            cv.Y0 = y;
            cv.X1 = std::max(x, x1);
            cv.Y1 = std::max(y, y1);
            cv.FadeOn = false;
            break;
        }
        case CClipFade:
        {
            const int bx = U(c.F[0]) + ox, by = U(c.F[1]), bw = U(c.F[2]), bh = U(c.F[3]);
            cv.X0 = std::max(bx, cv.X0);
            cv.Y0 = std::max(by, cv.Y0);
            cv.X1 = std::max(cv.X0, std::min(bx + bw, cv.X1));
            cv.Y1 = std::max(cv.Y0, std::min(by + bh, cv.Y1));
            cv.FadeX0 = (float)bx;
            cv.FadeX1 = (float)(bx + bw);
            cv.FadeL = c.F[4] * S;
            cv.FadeR = c.F[5] * S;
            cv.FadeOn = cv.FadeL > 0 || cv.FadeR > 0;
            break;
        }
        case CNoClip:
            cv.NoClip();
            break;
        case CTranslate:
            ox = U(c.F[0]);
            break;
        default:
            // (the glass and the GPU's pictures are the panels' only)
            break;
        }
    }
    for (size_t i = 0; i < (size_t)w * h * 4; i++)
        rgba[i] = (uint8_t)std::clamp((int)(cv.Px[i] * 255.0f + 0.5f), 0, 255);
}

}
