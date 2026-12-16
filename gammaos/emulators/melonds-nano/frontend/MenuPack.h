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

// The in-game menu's art pack (menu/make_menu_pack.py: Inter glyphs and the
// icons, as coverage in one atlas, for one panel height) and what a draw
// list measures text with. Shared by the draw list (MenuDrawList.cpp), the
// Vulkan layer (MenuGfx.cpp) and the drawing in memory (MenuCanvas.cpp);
// nothing here is part of the menu's interface.

#ifndef MELONDS_NANO_MENUPACK_H
#define MELONDS_NANO_MENUPACK_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "MenuGfx.h"

namespace MelonNano
{
namespace MenuArt
{

// ---- the art pack (menu/make_menu_pack.py) ----

struct Glyph
{
    uint32_t Code;
    int16_t Xo, Yo;         // from the pen on the baseline to the top left, px
    uint16_t X, Y, W, H;     // in the atlas
    int32_t Adv;            // 1/64 px
};

struct Font
{
    int Px = 0, Ascent = 0, Descent = 0;
    std::vector<Glyph> Glyphs;          // by code
    std::vector<std::pair<uint32_t, int32_t>> Kern;
    int Question = -1;                  // what a missing code point shows
};

struct IconRect
{
    uint16_t X = 0, Y = 0, W = 0, H = 0;
};

struct Pack
{
    int Height = 0;
    uint32_t AtlasW = 0, AtlasH = 0;
    std::vector<uint8_t> Atlas;
    Font Fonts[(int)MenuFont::Count];
    IconRect Icons[(int)MenuIcon::Count];

    bool Load(const std::string& path);
    // a language's glyphs (ui_<height>.<code>.pack, MenuLang.h) added to the
    // pack's fonts, their atlas below its own; false (the pack unchanged) when
    // it cannot be read or is not for this pack
    bool AddLanguage(const std::string& path);
    static constexpr uint32_t kMaxAtlasH = 8192;
    const Glyph* Find(const Font& f, uint32_t c) const
    {
        auto it = std::lower_bound(f.Glyphs.begin(), f.Glyphs.end(), c, [](const Glyph& g, uint32_t v) { return g.Code < v; });
        if (it != f.Glyphs.end() && it->Code == c)
            return &*it;
        return f.Question >= 0 ? &f.Glyphs[f.Question] : nullptr;
    }
    int KernOf(const Font& f, uint32_t a, uint32_t b) const
    {
        if (a > 0x7E || b > 0x7E || !a)
            return 0;
        const uint32_t key = (a << 16) | b;
        auto it = std::lower_bound(f.Kern.begin(), f.Kern.end(), key,
                                   [](const std::pair<uint32_t, int32_t>& k, uint32_t v) { return k.first < v; });
        return (it != f.Kern.end() && it->first == key) ? it->second : 0;
    }
};

template <typename T>
inline bool Get(const std::vector<uint8_t>& b, size_t off, T& out)
{
    if (off + sizeof(T) > b.size())
        return false;
    memcpy(&out, b.data() + off, sizeof(T));
    return true;
}

// what a draw list measures and draws with
struct ListMetrics
{
    const Pack* P = nullptr;
    float S = 1;        // panel px per unit
    float K = 1;        // panel px per pack px (1 when the pack is this panel's own)
};

inline int Rnd(float v) { return (int)floorf(v + 0.5f); }

// the next code point of UTF-8 text (a byte that does not start a sequence reads as Latin-1)
inline uint32_t NextCode(const char*& s)
{
    const uint8_t* p = (const uint8_t*)s;
    uint32_t c = p[0];
    if (c >= 0xC0 && c < 0xE0 && (p[1] & 0xC0) == 0x80)
    {
        s += 2;
        return ((c & 31) << 6) | (p[1] & 63);
    }
    if (c >= 0xE0 && c < 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80)
    {
        s += 3;
        return ((c & 15) << 12) | ((p[1] & 63) << 6) | (p[2] & 63);
    }
    if (c >= 0xF0 && c < 0xF8 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80)
    {
        s += 4;
        return ((c & 7) << 18) | ((p[1] & 63) << 12) | ((p[2] & 63) << 6) | (p[3] & 63);
    }
    s += 1;
    return c;
}

// capitals as Turkish writes them (i -> U+0130), set once from the language (MenuLang::TurkishCaps())
extern bool UpperTurkish;

// capitals for the letters the packs carry (ASCII, Latin-1, Latin Extended-A,
// and with a language's glyphs Greek and Cyrillic)
inline uint32_t Upper(uint32_t c)
{
    if (c < 0x80)
    {
        if (c == 'i' && UpperTurkish)
            return 0x130;
        return c >= 'a' && c <= 'z' ? c - 32 : c;
    }
    if (c == 0x131)     // dotless i
        return 'I';
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2)     // Greek
        return c - 32;
    if (c >= 0x430 && c <= 0x44F)                   // Cyrillic
        return c - 32;
    if (c >= 0x450 && c <= 0x45F)
        return c - 80;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7)
        return c - 32;
    if (c == 0xFF)
        return 0x178;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177))
        return c & ~1u;
    if (((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) && !(c & 1))
        return c - 1;
    return c;
}

// the width of text in pack 1/64 px (the pico text_w before its rounding)
inline int64_t Width64(const ListMetrics& m, const Font& f, const char* s, int lsPack, bool upper)
{
    int64_t w = 0;
    uint32_t prev = 0;
    while (*s)
    {
        uint32_t c = NextCode(s);
        if (upper)
            c = Upper(c);
        const Glyph* g = m.P->Find(f, c);
        w += (g ? g->Adv : 0) + m.P->KernOf(f, prev, c) + (int64_t)lsPack * 64;
        prev = c;
    }
    return w;
}

// whole panel pixels of a pack 1/64 px width
inline int WidthPx(const ListMetrics& m, int64_t w64)
{
    const int packPx = (int)((w64 + 32) >> 6);
    return m.K == 1.0f ? packPx : Rnd((float)packPx * m.K);
}

inline int LetterSpacingPack(const ListMetrics& m, float ls)
{
    return ls != 0.0f ? Rnd(ls * m.S / m.K) : 0;
}

// the list's commands
enum CmdKind : uint8_t
{
    CFill, CFade, CFrame, CLine, CPill, CDisc, CRing, CDim, CIcon, CIconMid, CImage, CText, CGlass, CClip, CNoClip,
    CTranslate, CFadeV, CClipFade, CRound, CBitmap, CIconScaled, CRoundFade,
};
enum AlignFlags : uint8_t { FAlignMask = 3, FUpper = 4 };

}
}

#endif // MELONDS_NANO_MENUPACK_H
