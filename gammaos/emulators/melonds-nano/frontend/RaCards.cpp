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

#include "RaCards.h"

#include <math.h>
#include <stdio.h>
#include <time.h>

#include <algorithm>
#include <string.h>
#include <unordered_map>

#include "MenuLang.h"
#include "MenuPack.h"
#include "StateSlots.h"

namespace MelonNano
{
namespace RaCards
{

// (every text of the cards in the system's language: MenuLang.h)
using MenuLang::T;
using MenuLang::F;
using MenuLang::Count;

namespace
{

using MenuStyle::Ink;
using MenuStyle::Muted;

// the cards' ground: the drawer's air, a little darker so text reads over any game
constexpr uint32_t kAir = 0x0B1D42;
constexpr float kAirAlpha = 0.90f;

// the ground of a card: a light rim, the air inside at 90 %, the accent's
// wash from the left and its stripe (the focused row of the drawer).
// large: a card that fills a panel (the menu's lower panel, every frame it
// is open): one box and a rim of straight lines, a narrower wash, so it adds
// little to the frame's fill (the menu's frame must stay within a vblank).
// It is opaque: none of the game under it shows through
void Ground(MenuDrawList& L, float x, float y, float w, float h, float r, uint32_t accent, float alpha, bool stripe = true,
            bool large = false, bool solid = false)
{
    // (solid: the gameplay pictures, read over any game: nothing shows through)
    const float air = solid ? 1.0f : kAirAlpha;
    const float px = L.FromPx(1);
    float ix = x, iy = y, iw = w, ih = h, ir = r;     // the box the wash lies on
    if (large)
    {
        L.RoundBox(x, y, w, h, r, kAir, alpha);
        L.Fill(x + r, y, w - 2 * r, px, Muted, 0.30f * alpha);
        L.Fill(x + r, y + h - px, w - 2 * r, px, Muted, 0.18f * alpha);
    }
    else
    {
        L.RoundBox(x, y, w, h, r, Muted, 0.24f * alpha);
        ix = x + px;
        iy = y + px;
        iw = w - 2 * px;
        ih = h - 2 * px;
        ir = std::max(0.0f, r - px);
        L.RoundBox(ix, iy, iw, ih, ir, kAir, air * alpha);
    }
    if (!accent)
        return;
    // (to the box's edges and into its corners' curve, nothing past them)
    L.RoundBoxFade(ix, iy, large ? std::min(iw * 0.36f, 260.0f) : iw * 0.62f, ih, ir, accent, (41.0f / 256.0f) * alpha,
                   0.0f);
    if (stripe)
    {
        // the accent's lit edge down the whole left side, along the corners' curve
        // (the drawer's own edge, on the card's)
        L.Clip(x, y, 3.0f, h);
        L.RoundBox(x, y, std::min(w, 2.0f * r + 6.0f), h, r, accent, alpha);
        L.NoClip();
    }
}

// a square picture on a dark backing, or the icon in its place
void PicBox(MenuDrawList& L, float x, float y, float size, const std::shared_ptr<const Picture>& pic, MenuIcon icon,
            uint32_t accent, float alpha, bool dim = false)
{
    L.RoundBox(x - 2.0f, y - 2.0f, size + 4.0f, size + 4.0f, 7.0f, 0x000000, 0.35f * alpha);
    if (pic && !pic->Empty())
    {
        L.Bitmap(pic, x, y, size, size, alpha, dim ? 0x9A9A9A : 0xFFFFFF);
        return;
    }
    L.RoundBox(x, y, size, size, 6.0f, accent ? accent : Muted, 0.14f * alpha);
    const MenuIcon ic = icon != MenuIcon::Count ? icon : MenuIcon::TrophyLarge;
    const float s = size * (ic == MenuIcon::TrophyLarge ? 0.62f : 0.55f);
    L.IconScaled(ic, x + (size - s) * 0.5f, y + (size - s) * 0.5f, s, s, accent ? accent : Muted, alpha);
}

// a small tag: its width
float ChipW(const MenuDrawList& L, const std::string& t, MenuFont f = MenuFont::Tag11)
{
    return t.empty() ? 0.0f : L.TextW(f, T(t), 1.0f, true) + 16.0f;
}
// (f: Tag11 in the menu's pages; the gameplay cards' kChipFont, the pill as tall as its text)
float Chip(MenuDrawList& L, float x, float y, const std::string& t, uint32_t rgb, float alpha, MenuFont f = MenuFont::Tag11)
{
    if (t.empty())
        return 0.0f;
    const float w = ChipW(L, t, f);
    const float asc = L.Ascent(f), desc = L.Descent(f);
    const float h = f == MenuFont::Tag11 ? 19.0f : asc + desc + 6.0f;
    const float base = f == MenuFont::Tag11 ? 13.6f : 3.0f + asc;
    L.Pill(x, y, w, h, rgb, 0.20f * alpha);
    L.Text(f, x + 8.0f, y + base, T(t), rgb, alpha, MenuAlign::Start, 0, 1.0f, true);
    return w;
}

void Bar(MenuDrawList& L, float x, float y, float w, float h, float pct, uint32_t rgb, float alpha)
{
    L.Pill(x, y, w, h, Muted, 0.22f * alpha);
    const float f = std::clamp(pct, 0.0f, 100.0f) / 100.0f;
    if (f > 0.0f)
        L.Pill(x, y, std::max(h, w * f), h, rgb, alpha);
}

// (fmt: an English strftime format, in the language's own way and month names)
std::string When(int64_t t, const char* fmt)
{
    if (t <= 0)
        return "";
    return MenuLang::Date(fmt, t);
}

}

std::string Thousands(uint64_t v)
{
    std::string d = std::to_string(v), out;
    for (size_t i = 0; i < d.size(); i++)
    {
        if (i && (d.size() - i) % 3 == 0)
            out += ',';
        out += d[i];
    }
    return out;
}

std::vector<std::string> HardcoreRules(bool restart, const std::string& notice)
{
    std::vector<std::string> r;
    if (!notice.empty())
        r.push_back(notice);
    if (restart)
        r.push_back("Turning it on restarts the game from its beginning; turning it off is live.");
    r.push_back("No save state is loaded: loading one switches this session to softcore first. Saving stays.");
    r.push_back("No cheats, no slow motion and no frame stepping. Fast forward stays.");
    r.push_back("The game keeps running while the menu is open: hardcore never pauses it.");
    r.push_back("Leaderboards always submit: only their popups can be hidden.");
    return r;
}

std::string LowerFirst(const std::string& s)
{
    // (a name keeps its capital: any other capital in the first word, as in RetroAchievements or DS;
    // a translation is as it was written)
    std::string out = s;
    if (MenuLang::Code() != "en")
        return out;
    if (out.empty() || out[0] < 'A' || out[0] > 'Z')
        return out;
    for (size_t i = 1; i < out.size() && out[i] != ' '; i++)
        if (out[i] >= 'A' && out[i] <= 'Z')
            return out;
    out[0] = (char)(out[0] + 32);
    return out;
}

std::string PlayTime(uint32_t seconds)
{
    const uint32_t h = seconds / 3600, m = (seconds / 60) % 60;
    if (h)
        return F("%u h %u min", h, m);
    return F("%u min", std::max<uint32_t>(m, 1));
}

const char* ModeName(RaClient::Mode m)
{
    switch (m)
    {
        case RaClient::Mode::Hardcore: return "Hardcore";
        case RaClient::Mode::Softcore: return "Softcore";
        case RaClient::Mode::OfflineSoftcore: return "Offline softcore";
        default: return "";
    }
}

uint32_t ModeColour(RaClient::Mode m, uint32_t accent)
{
    switch (m)
    {
        case RaClient::Mode::Hardcore: return kGold;
        case RaClient::Mode::OfflineSoftcore: return kAmber;
        default: return accent;
    }
}

namespace
{
std::vector<std::string> WrapLines(const MenuDrawList& L, MenuFont f, const std::string& text, float maxW, int maxLines);
}

std::vector<std::string> Wrap(const MenuDrawList& L, MenuFont f, const std::string& text, float maxW, int maxLines)
{
    if (text.empty() || maxLines <= 0)
        return {};
    // A card asks for the same lines every frame it is drawn (the menu's lower
    // panel, sixty times a second): they are kept by what decides them, the
    // panel's units (its pack and scale), the font, the room and the text.
    // Per thread (the gameplay cards are laid out on a helper thread)
    thread_local std::unordered_map<std::string, std::vector<std::string>> made;
    const MenuUnits& u = L.Units();
    const int fi = (int)f;
    std::string key;
    key.reserve(sizeof(int) * 4 + sizeof(float) * 3 + text.size());
    auto put = [&key](const void* p, size_t n) { key.append((const char*)p, n); };
    put(&u.PxW, sizeof(u.PxW));
    put(&u.PxH, sizeof(u.PxH));
    put(&u.PxPerUnit, sizeof(u.PxPerUnit));
    put(&u.Boost, sizeof(u.Boost));
    put(&fi, sizeof(fi));
    put(&maxW, sizeof(maxW));
    put(&maxLines, sizeof(maxLines));
    key += text;
    if (const auto it = made.find(key); it != made.end())
        return it->second;
    std::vector<std::string> lines = WrapLines(L, f, text, maxW, maxLines);
    if (made.size() >= 256)
        made.clear();
    made.emplace(std::move(key), lines);
    return lines;
}

namespace
{
// a line may break after a Chinese or Japanese character (Korean is written with spaces)
bool BreaksAfter(uint32_t c)
{
    return (c >= 0x2E80 && c < 0xA000 && !(c >= 0x3130 && c < 0x3190)) || (c >= 0xF900 && c < 0xFB00) ||
           (c >= 0xFF00 && c < 0xFFF0);
}
// ... but not before its closing punctuation
bool NoLineStart(uint32_t c)
{
    return c == 0x3001 || c == 0x3002 || c == 0xFF0C || c == 0xFF0E || c == 0xFF1A || c == 0xFF1B || c == 0xFF01 ||
           c == 0xFF1F || c == 0x300D || c == 0x300F || c == 0xFF09 || c == 0x30FC || c == 0x3011 || c == ')' || c == ',' ||
           c == '.' || c == ':' || c == '!' || c == '?';
}

std::vector<std::string> WrapLines(const MenuDrawList& L, MenuFont f, const std::string& text, float maxW, int maxLines)
{
    std::vector<std::string> lines;
    std::string cur;
    size_t i = 0;
    bool full = false;      // the lines are used up
    auto flush = [&]()
    {
        lines.push_back(cur);
        cur.clear();
        full = (int)lines.size() >= maxLines;
    };
    while (i < text.size() && !full)
    {
        if (text[i] == '\n')
        {
            flush();
            i++;
            continue;
        }
        if (text[i] == ' ')
        {
            i++;
            continue;
        }
        // a word: up to the next space, or one Chinese or Japanese character (they
        // break anywhere, without spaces; a closing mark stays with the one before)
        size_t e = i;
        while (e < text.size() && text[e] != ' ' && text[e] != '\n')
        {
            const char* q = text.c_str() + e;
            const uint32_t c = MenuArt::NextCode(q);
            e = (size_t)(q - text.c_str());
            if (BreaksAfter(c))
            {
                while (e < text.size())
                {
                    const char* r = text.c_str() + e;
                    if (!NoLineStart(MenuArt::NextCode(r)))
                        break;
                    e = (size_t)(r - text.c_str());
                }
                break;
            }
        }
        const std::string word = text.substr(i, e - i);
        // (joined to the line with a space where the text had one)
        const bool spaced = i > 0 && (text[i - 1] == ' ' || text[i - 1] == '\n');
        const std::string trial = cur.empty() ? word : spaced ? cur + " " + word : cur + word;
        if (L.TextW(f, trial.c_str()) <= maxW)
        {
            cur = trial;
            i = e;
            continue;
        }
        if (!cur.empty())
        {
            flush();        // the word goes on the next line
            continue;
        }
        // a word wider than a whole line: the part of it that fits
        size_t n = word.size();
        while (n > 1 && L.TextW(f, word.substr(0, n).c_str()) > maxW)
        {
            n--;
            while (n > 1 && ((unsigned char)word[n] & 0xC0) == 0x80)
                n--;
        }
        cur = word.substr(0, n);
        flush();
        i += n;
    }
    // what is left (spaces aside) did not fit: the last line ends with an ellipsis
    bool rest = false;
    for (size_t k = i; k < text.size() && !rest; k++)
        rest = text[k] != ' ' && text[k] != '\n';
    if (!cur.empty() && !full)
        lines.push_back(cur);
    else if (!cur.empty())
        rest = true;
    if (rest && !lines.empty())
    {
        std::string last = lines.back();
        while (!last.empty() && L.TextW(f, (last + "\xE2\x80\xA6").c_str()) > maxW)
        {
            // (one code point off the end)
            size_t n = last.size() - 1;
            while (n > 0 && ((unsigned char)last[n] & 0xC0) == 0x80)
                n--;
            last.resize(n);
        }
        while (!last.empty() && last.back() == ' ')
            last.pop_back();
        lines.back() = last + "\xE2\x80\xA6";
    }
    return lines;
}
}

// ---- the gameplay pictures ----

namespace
{
CardLayout DrawCardShown(MenuDrawList& L, const Card& c, float maxW);
}

CardLayout DrawCard(MenuDrawList& L, const Card& c, float maxW)
{
    // (the card's words in the system's language: a game's or an achievement's name passes as it is)
    Card tc = c;
    tc.Header = T(c.Header);
    tc.Title = T(c.Title);
    tc.Line = T(c.Line);
    tc.Note = T(c.Note);
    return DrawCardShown(L, tc, maxW);
}

namespace
{
CardLayout DrawCardShown(MenuDrawList& L, const Card& c, float maxW)
{
    // the sizes: RaCards.h, "the gameplay pictures' text sizes"
    CardLayout lay;
    const bool big = c.Big;
    const bool hasLine = !c.Line.empty();
    const bool hasNote = !c.Note.empty();
    const float P = big ? 92.0f : 72.0f;
    const float x0 = 19.0f + P + 16.0f, right = 16.0f;
    const MenuFont headFont = kHeadFont, titleFont = kTitleFont, bodyFont = kBodyFont;
    const float headSp = 1.2f;

    const float chipW = ChipW(L, c.Chip, kChipFont);
    const float headW = L.TextW(headFont, c.Header.c_str(), headSp, true) + (big ? 28.0f : 0.0f);
    const float titleW = L.TextW(titleFont, c.Title.c_str());
    const float lineW = hasLine ? L.TextW(bodyFont, c.Line.c_str()) : 0.0f;
    const float noteW = hasNote ? L.TextW(bodyFont, c.Note.c_str()) : 0.0f;
    // (a card with a note may take a little more room: the note is read whole)
    if (hasNote)
        maxW *= 1.12f;
    const float need = std::max({headW + (chipW > 0 ? chipW + 12.0f : 0.0f), titleW, lineW, noteW}) + x0 + right;
    const float minW = big ? 400.0f : 320.0f;
    const float W = std::max(std::min(need, maxW), std::min(minW, maxW));
    const float colW = W - x0 - right;
    // the description on up to kBodyLines lines; longer, on the ticker on one line
    std::vector<std::string> bodyLines;
    bool lineTicker = false;
    if (hasLine)
    {
        bodyLines = Wrap(L, bodyFont, c.Line, colW, kBodyLines + 1);
        if ((int)bodyLines.size() > kBodyLines)
        {
            bodyLines.assign(1, c.Line);
            lineTicker = true;
        }
    }
    // the note is read whole: on as many lines as it needs (kNoteLines at most)
    const std::vector<std::string> noteLines = hasNote ? Wrap(L, bodyFont, c.Note, colW, kNoteLines) : std::vector<std::string>();

    // the rows from the top, each from its font's own height
    const float hA = L.Ascent(headFont), hD = L.Descent(headFont);
    const float tA = L.Ascent(titleFont), tD = L.Descent(titleFont);
    const float bA = L.Ascent(bodyFont), bD = L.Descent(bodyFont);
    const float bodyPitch = bA + bD + 2.0f;
    const float pad = big ? 16.0f : 13.0f;
    const float chipH = chipW > 0 ? L.Ascent(kChipFont) + L.Descent(kChipFont) + 6.0f : 0.0f;
    const float headBase = pad + std::max(hA, chipH > 0 ? chipH - 3.0f - L.Descent(kChipFont) : 0.0f);
    const float titleBase = headBase + hD + 5.0f + tA;
    float y = titleBase + tD;
    const float lineBase = y + 4.0f + bA;
    if (!bodyLines.empty())
        y = lineBase + bodyPitch * (float)(bodyLines.size() - 1) + bD;
    const float noteBase = y + 6.0f + bA;
    if (!noteLines.empty())
        y = noteBase + bodyPitch * (float)(noteLines.size() - 1) + bD;
    const float H = std::max(y + pad, P + 2.0f * 17.0f);
    lay.W = W;
    lay.H = H;

    Ground(L, 0, 0, W, H, big ? 16.0f : 13.0f, c.Accent, 1.0f, true, false, true);
    if (big)
    {
        // mastery: a second, warmer wash from the top (on Ground()'s inner box, into its corners)
        const float px = L.FromPx(1);
        L.RoundBoxFadeDown(px, px, W - 2 * px, H * 0.55f, 16.0f - px, c.Accent, 0.10f, 0.0f);
    }
    // (the picture centred on a short card, at the top of a tall one)
    PicBox(L, 19.0f, std::min((H - P) * 0.5f, 17.0f), P, c.Pic, c.Icon, c.Accent, 1.0f);
    for (size_t i = 0; i < noteLines.size(); i++)
        L.Text(bodyFont, x0, noteBase + bodyPitch * (float)i, noteLines[i].c_str(), kGold, 1.0f, MenuAlign::Start, colW);

    // the header (and the mastery crown), the tag at the right
    float hx = x0;
    if (big)
    {
        L.IconScaled(MenuIcon::Crown, x0, headBase - 17.0f, 20.0f, 20.0f, c.Accent, 1.0f);
        hx += 28.0f;
    }
    if (chipW > 0)
        Chip(L, W - right - chipW, headBase + L.Descent(kChipFont) + 3.0f - chipH, c.Chip,
             c.ChipColour ? c.ChipColour : c.Accent, 1.0f, kChipFont);
    L.Text(headFont, hx, headBase, c.Header.c_str(), c.Accent, 1.0f, MenuAlign::Start,
           std::max(20.0f, colW - (hx - x0) - (chipW > 0 ? chipW + 12.0f : 0.0f)), headSp, true);

    auto place = [&](CardText& t, const std::string& text, MenuFont f, uint32_t rgb, float base, float w, bool ticker)
    {
        t.Text = text;
        t.Font = f;
        t.Rgb = rgb;
        t.X = x0;
        t.Baseline = base;
        t.W = colW;
        t.TextW = w;
        t.Ticker = ticker;
        if (!t.Ticker && !text.empty())
            L.Text(f, x0, base, text.c_str(), rgb, 1.0f);
    };
    place(lay.Title, c.Title, titleFont, Ink, titleBase, titleW, titleW > colW + 0.5f);
    if (hasLine)
    {
        // (the ticker's line, or the first of the wrapped ones; the rest drawn here)
        place(lay.Line, bodyLines[0], bodyFont, MenuStyle::Ink, lineBase, lineTicker ? lineW : L.TextW(bodyFont, bodyLines[0].c_str()),
              lineTicker);
        for (size_t i = 1; i < bodyLines.size(); i++)
            L.Text(bodyFont, x0, lineBase + bodyPitch * (float)i, bodyLines[i].c_str(), MenuStyle::Ink, 1.0f);
    }
    return lay;
}
}

void DrawStrip(MenuDrawList& L, const CardText& t, float& w, float& h, float& baseline)
{
    const float asc = L.Ascent(t.Font), desc = L.Descent(t.Font);
    baseline = asc + 3.0f;
    h = asc + desc + 6.0f;
    w = t.TextW + 2.0f;
    L.Text(t.Font, 0, baseline, t.Text.c_str(), t.Rgb, 1.0f);
}

void DrawPill(MenuDrawList& L, std::shared_ptr<const Picture> pic, const std::string& value, float pct, uint32_t accent,
              float& w, float& h)
{
    h = 42.0f;
    const float P = 30.0f, tx = 7.0f + P + 11.0f;
    const float tw = L.TextW(kFigureFont, value.c_str());
    const float barW = 86.0f, bx = tx + tw + 14.0f;
    w = bx + barW + 18.0f;
    Ground(L, 0, 0, w, h, h * 0.5f, 0, 1.0f, false, false, true);
    PicBox(L, 7.0f, (h - P) * 0.5f, P, pic, MenuIcon::Trophy, accent, 1.0f);
    L.Text(kFigureFont, tx, 28.5f, value.c_str(), Ink, 1.0f);
    Bar(L, bx, h * 0.5f - 3.0f, barW, 6.0f, pct, accent, 1.0f);
}

void DrawChallenge(MenuDrawList& L, std::shared_ptr<const Picture> pic, int outcome, float& w, float& h)
{
    w = h = 58.0f;
    const uint32_t ring = outcome > 0 ? kGreen : outcome < 0 ? kRed : kGold;
    Ground(L, 0, 0, w, h, 11.0f, 0, 1.0f, false, false, true);
    L.RoundBox(3.0f, 3.0f, w - 6.0f, h - 6.0f, 9.0f, ring, 0.30f);
    PicBox(L, 9.0f, 9.0f, 40.0f, pic, MenuIcon::Trophy, kGold, 1.0f, outcome < 0);
    if (outcome)
    {
        L.Disc(w - 13.0f, h - 13.0f, 10.5f, ring, 1.0f);
        L.IconCentred(outcome > 0 ? MenuIcon::Tick : MenuIcon::Cross, w - 13.0f, h - 13.0f, kAir, 1.0f);
    }
}

void DrawTracker(MenuDrawList& L, const std::string& value, uint32_t accent, float& w, float& h)
{
    // the digits in cells of one width (the widest digit's), so a running time or
    // score stands still while it counts (RA asks for a fixed-width tracker)
    float cell = 0;
    for (char d = '0'; d <= '9'; d++)
    {
        const char s[2] = {d, 0};
        cell = std::max(cell, L.TextW(kFigureFont, s));
    }
    auto advance = [&](char c)
    {
        const char s[2] = {c, 0};
        return (c >= '0' && c <= '9') ? cell : L.TextW(kFigureFont, s);
    };
    float tw = 0;
    for (char c : value)
        tw += advance(c);
    h = 42.0f;
    w = 14.0f + 22.0f + 10.0f + tw + 18.0f;
    Ground(L, 0, 0, w, h, 11.0f, 0, 1.0f, false, false, true);
    L.Icon(MenuIcon::Timer, 14.0f, (h - L.IconH(MenuIcon::Timer)) * 0.5f, accent, 1.0f);
    float x = 46.0f;
    for (char c : value)
    {
        const char s[2] = {c, 0};
        const float a = advance(c);
        // (a digit centred in its cell)
        L.Text(kFigureFont, x + a * 0.5f, 28.5f, s, Ink, 1.0f, MenuAlign::Middle);
        x += a;
    }
}

// ---- the bottom panel ----

void DetailBox(const MenuDrawList& L, float& x, float& y, float& w, float& h)
{
    const MenuUnits& u = L.Units();
    x = 30.0f;
    y = 26.0f;
    w = u.W - 60.0f;
    h = u.H - y - 98.0f;
}

namespace
{
// the badge's square on a detail card, and where the text beside it starts
struct Head
{
    float X, Y, W, H, Pad, B, Tx, Tw;
};
Head HeadOf(const MenuDrawList& L)
{
    Head hd;
    DetailBox(L, hd.X, hd.Y, hd.W, hd.H);
    hd.Pad = 26.0f;
    hd.B = std::min({128.0f, hd.H * 0.30f, hd.W * 0.24f});
    hd.Tx = hd.X + hd.Pad + hd.B + 24.0f;
    hd.Tw = hd.X + hd.W - hd.Pad - hd.Tx;
    return hd;
}
// the title beside the badge (two lines at most) under a tag; returns the baseline of its last line
float TitleBlock(MenuDrawList& L, const Head& hd, const std::string& tag, uint32_t tagRgb, const std::string& title,
                 float alpha)
{
    float y = hd.Y + hd.Pad;
    if (!tag.empty())
    {
        Chip(L, hd.Tx, y, tag, tagRgb, alpha);
        y += 19.0f + 8.0f;
    }
    const std::vector<std::string> lines = Wrap(L, MenuFont::Title, T(title), hd.Tw, 2);
    float base = y + L.Ascent(MenuFont::Title);
    for (size_t i = 0; i < lines.size(); i++)
    {
        L.Text(MenuFont::Title, hd.Tx, base, lines[i].c_str(), Ink, alpha);
        if (i + 1 < lines.size())
            base += 34.0f;
    }
    return base;
}
}

void DrawAchievement(MenuDrawList& L, const RaClient::Achievement& a, std::shared_ptr<const Picture> pic, bool hardcore,
                     uint32_t accent, float alpha)
{
    const Head hd = HeadOf(L);
    using G = RaClient::Group;
    uint32_t tone = accent;
    const char* tag = "Locked";
    switch (a.In)
    {
        case G::WaitingToSync: tag = "Waiting to sync"; tone = kAmber; break;
        case G::ActiveChallenge: tag = "Active challenge"; tone = kGold; break;
        case G::AlmostThere: tag = "Almost there"; tone = accent; break;
        case G::Unlocked: tag = "Unlocked"; tone = kGreen; break;
        case G::Unsupported: tag = "Unsupported"; tone = kRed; break;
        case G::Unofficial: tag = "Unofficial"; tone = Muted; break;
        default: tag = a.Unlocked ? "Unlocked" : "Locked"; tone = a.Unlocked ? kGreen : Muted; break;
    }
    Ground(L, hd.X, hd.Y, hd.W, hd.H, 18.0f, tone == Muted ? accent : tone, alpha, true, true);
    PicBox(L, hd.X + hd.Pad, hd.Y + hd.Pad, hd.B, pic, MenuIcon::TrophyLarge, tone, alpha);

    float base = TitleBlock(L, hd, tag, tone, a.Title, alpha);
    // the points and what kind of achievement it is
    std::string meta = F(a.Points == 1 ? "%s point" : "%s points", Thousands(a.Points).c_str());
    static const char* const kTypes[4] = {"", "Missable", "Progression", "Win condition"};
    if (a.Type > 0 && a.Type < 4)
        meta += std::string(" \xC2\xB7 ") + T(kTypes[a.Type]);
    base += 30.0f;
    L.Text(MenuFont::Value, hd.Tx, base, meta.c_str(), Muted, alpha, MenuAlign::Start, hd.Tw);

    // the footer: the progress, then the date or how rare it is
    const bool measured = !a.Measured.empty() && !a.Unlocked;
    const float footBase = hd.Y + hd.H - hd.Pad;
    float textBottom = footBase - 34.0f;
    if (measured)
    {
        const float by = footBase - 42.0f;
        L.Text(MenuFont::Tag13, hd.X + hd.Pad, by - 12.0f, T("Progress"), Muted, alpha, MenuAlign::Start, 0, 1.5f, true);
        L.Text(MenuFont::Value, hd.X + hd.W - hd.Pad, by - 12.0f, a.Measured.c_str(), Ink, alpha, MenuAlign::End);
        Bar(L, hd.X + hd.Pad, by, hd.W - 2 * hd.Pad, 7.0f, a.MeasuredPercent,
            a.In == G::ActiveChallenge ? kGold : accent, alpha);
        textBottom = by - 40.0f;
    }
    std::string foot;
    if (a.Unlocked && a.UnlockTime > 0)
    {
        foot = F("Unlocked %s", When(a.UnlockTime, "%d %b %Y, %H:%M").c_str());
        if (a.Queued)
            foot += std::string(" \xC2\xB7 ") + T("waiting to sync");
        else if (hardcore)
            foot += std::string(" \xC2\xB7 ") + T("hardcore");
    }
    else if (a.Rarity > 0.0f)
    {
        if (a.RarityHardcore > 0.0f)
            foot = F("Unlocked by %.1f%% of players (%.1f%% in hardcore)", (double)a.Rarity, (double)a.RarityHardcore);
        else
            foot = F("Unlocked by %.1f%% of players", (double)a.Rarity);
    }
    if (!foot.empty())
        L.Text(MenuFont::Info, hd.X + hd.Pad, footBase, foot.c_str(), Muted, alpha, MenuAlign::Start, hd.W - 2 * hd.Pad);

    // the description under the badge, as many lines as there is room for
    const float descTop = std::max(hd.Y + hd.Pad + hd.B + 14.0f, base + 12.0f);
    const float pitch = 30.0f, asc = L.Ascent(MenuFont::Row);
    const int maxLines = std::max(0, (int)((textBottom - (descTop + asc)) / pitch) + 1);
    const std::vector<std::string> lines = Wrap(L, MenuFont::Row, a.Description, hd.W - 2 * hd.Pad, maxLines);
    for (size_t i = 0; i < lines.size(); i++)
        L.Text(MenuFont::Row, hd.X + hd.Pad, descTop + asc + pitch * (float)i, lines[i].c_str(), Ink, 0.92f * alpha);
}

void DrawSummary(MenuDrawList& L, const Summary& s, uint32_t accent, float alpha)
{
    const Head hd = HeadOf(L);
    using St = RaClient::State;
    std::string tag;
    uint32_t tone = accent;
    switch (s.State)
    {
        case St::Off: tag = "Off"; tone = Muted; break;
        case St::LoggedOut: tag = "Not signed in"; tone = Muted; break;
        case St::LoggingIn: tag = "Signing in"; break;
        case St::Offline: tag = "Offline"; tone = kAmber; break;
        case St::Error: tag = "No achievements"; tone = kRed; break;
        default:
            tag = ModeName(s.Game.SessionMode);
            tone = ModeColour(s.Game.SessionMode, accent);
            if (tag.empty())
                tag = "Online";
            break;
    }
    Ground(L, hd.X, hd.Y, hd.W, hd.H, 18.0f, tone == Muted ? accent : tone, alpha, true, true);
    PicBox(L, hd.X + hd.Pad, hd.Y + hd.Pad, hd.B, s.GamePic, MenuIcon::TrophyLarge, accent, alpha);
    const std::string title = s.Game.Loaded && !s.Game.Title.empty() ? s.Game.Title : s.GameTitle;
    float base = TitleBlock(L, hd, tag, tone, title, alpha);
    base += 30.0f;
    std::string who;
    if (s.User.LoggedIn)
    {
        const std::string& name = s.User.DisplayName.empty() ? s.User.Name : s.User.DisplayName;
        who = name + " \xC2\xB7 " + F("%s points", Thousands(s.User.Points).c_str());
        if (s.User.SoftcorePoints)
            who += " \xC2\xB7 " + F("%s softcore", Thousands(s.User.SoftcorePoints).c_str());
    }
    else
        who = T("Not signed in");
    if (s.User.LoggedIn && s.AvatarPic && !s.AvatarPic->Empty())
    {
        L.Bitmap(s.AvatarPic, hd.Tx, base - 17.0f, 22.0f, 22.0f, alpha);
        L.Text(MenuFont::Value, hd.Tx + 30.0f, base, who.c_str(), Muted, alpha, MenuAlign::Start, hd.Tw - 30.0f);
    }
    else
    {
        L.Icon(MenuIcon::User, hd.Tx - 2.0f, base - 17.0f, Muted, alpha);
        L.Text(MenuFont::Value, hd.Tx + 26.0f, base, who.c_str(), Muted, alpha, MenuAlign::Start, hd.Tw - 26.0f);
    }

    // softcore although hardcore is the setting: why
    if (!s.Game.ModeReason.empty())
    {
        base += 26.0f;
        L.Icon(MenuIcon::Lock, hd.Tx - 2.0f, base - 17.0f, kGold, alpha);
        L.Text(MenuFont::Value, hd.Tx + 26.0f, base, F("Softcore: %s", LowerFirst(T(s.Game.ModeReason)).c_str()).c_str(), kGold, alpha,
               MenuAlign::Start, hd.Tw - 26.0f);
    }
    float y = std::max(hd.Y + hd.Pad + hd.B + 22.0f, base + 22.0f);
    const float inner = hd.W - 2 * hd.Pad;
    const float footBase = hd.Y + hd.H - hd.Pad;
    if (s.Game.Loaded && s.Game.NumAchievements > 0)
    {
        const float pct = 100.0f * (float)s.Game.NumUnlocked / (float)s.Game.NumAchievements;
        char b[96];
        y += L.Ascent(MenuFont::Title);
        L.Text(MenuFont::Title, hd.X + hd.Pad, y, F("%u of %u unlocked", s.Game.NumUnlocked, s.Game.NumAchievements).c_str(),
               Ink, alpha);
        snprintf(b, sizeof(b), "%.0f%%", pct);
        L.Text(MenuFont::RowFocus, hd.X + hd.W - hd.Pad, y, b, tone == Muted ? accent : tone, alpha, MenuAlign::End);
        y += 18.0f;
        Bar(L, hd.X + hd.Pad, y, inner, 8.0f, pct, tone == Muted ? accent : tone, alpha);
        y += 8.0f + 30.0f;
        std::string pts = F("%s of %s points", Thousands(s.Game.PointsUnlocked).c_str(), Thousands(s.Game.Points).c_str());
        if (s.Game.NumLeaderboards)
            pts += " \xC2\xB7 " + Count((int)s.Game.NumLeaderboards, "%d leaderboard", "%d leaderboards");
        if (s.Game.NumUnsupported)
            pts += " \xC2\xB7 " + F("%d unsupported", (int)s.Game.NumUnsupported);
        L.Text(MenuFont::Value, hd.X + hd.Pad, y, pts.c_str(), Muted, alpha, MenuAlign::Start, inner);
        if (s.Game.CompletedTime > 0 || s.Game.BeatenTime > 0)
        {
            y += 28.0f;
            const std::string done = s.Game.CompletedTime > 0
                ? F(s.Game.SessionMode == RaClient::Mode::Hardcore ? "Mastered %s" : "Completed %s",
                    When(s.Game.CompletedTime, "%d %b %Y").c_str())
                : F("Beaten %s", When(s.Game.BeatenTime, "%d %b %Y").c_str());
            L.IconScaled(MenuIcon::Crown, hd.X + hd.Pad, y - 15.0f, 18.0f, 18.0f, kGold, alpha);
            L.Text(MenuFont::Value, hd.X + hd.Pad + 26.0f, y, done.c_str(), kGold, alpha, MenuAlign::Start, inner - 26.0f);
        }
    }
    else
    {
        // what there is to know instead
        std::string text;
        switch (s.State)
        {
            case St::LoggedOut:
                text = "Log in with your RetroAchievements account to earn achievements in this game. "
                       "You can make an account at retroachievements.org.";
                break;
            case St::Off:
                text = "Achievements are off. Turn them on to earn them in this game; your login stays.";
                break;
            case St::LoggingIn:
                text = s.Status.empty() ? "Signing in..." : s.Status;
                break;
            default:
                text = s.Status.empty() ? "This game has no achievements." : s.Status;
                break;
        }
        const float asc = L.Ascent(MenuFont::Row);
        const int maxLines = std::max(1, (int)((footBase - 40.0f - (y + asc)) / 30.0f) + 1);
        const std::vector<std::string> lines = Wrap(L, MenuFont::Row, T(text), inner, maxLines);
        for (size_t i = 0; i < lines.size(); i++)
            L.Text(MenuFont::Row, hd.X + hd.Pad, y + asc + 30.0f * (float)i, lines[i].c_str(), Ink, 0.92f * alpha);
    }

    // the footer: the connection and the queue
    std::string foot;
    uint32_t footRgb = Muted;
    MenuIcon footIcon = MenuIcon::Online;
    if (s.State == St::Offline || s.Queue.Waiting > 0)
    {
        footIcon = s.State == St::Offline ? MenuIcon::Offline : MenuIcon::Online;
        footRgb = kAmber;
        if (s.Queue.Waiting > 0)
            foot = Count(s.Queue.Waiting, "%d unlock waiting to sync", "%d unlocks waiting to sync");
        else
            foot = T("Offline: unlocks are kept and sent later");
        if (s.Queue.Syncing)
            foot += std::string(" \xC2\xB7 ") + T("sending now");
    }
    else if (s.State == St::Online)
    {
        foot = T("Online");
        if (s.Queue.LastSyncTime > 0)
            foot += " \xC2\xB7 " + F("last sync %s", When(s.Queue.LastSyncTime, "%d %b, %H:%M").c_str());
    }
    if (!s.Queue.Refusals.empty())
        foot += std::string(foot.empty() ? "" : " \xC2\xB7 ") + F("%d refused by the server", (int)s.Queue.Refusals.size());
    if (s.Queue.Damaged)
    {
        foot = T("The queue file failed its check and was set aside");
        footRgb = kRed;
    }
    if (!foot.empty())
    {
        L.Icon(footIcon, hd.X + hd.Pad - 2.0f, footBase - 16.0f, footRgb, alpha);
        L.Text(MenuFont::Info, hd.X + hd.Pad + 28.0f, footBase, foot.c_str(), footRgb, alpha, MenuAlign::Start,
               inner - 28.0f);
    }
}

void DrawNotice(MenuDrawList& L, const char* tag, uint32_t tagRgb, const std::string& title,
                const std::vector<std::string>& points, MenuIcon icon, uint32_t accent, float alpha)
{
    Head hd = HeadOf(L);
    hd.B = std::min(hd.B, 84.0f);
    hd.Tx = hd.X + hd.Pad + hd.B + 24.0f;
    hd.Tw = hd.X + hd.W - hd.Pad - hd.Tx;
    Ground(L, hd.X, hd.Y, hd.W, hd.H, 18.0f, tagRgb, alpha, true, true);
    PicBox(L, hd.X + hd.Pad, hd.Y + hd.Pad, hd.B, nullptr, icon, tagRgb, alpha);
    const float base = TitleBlock(L, hd, tag, tagRgb, title, alpha);
    const float inner = hd.W - 2 * hd.Pad;
    const float top = std::max(hd.Y + hd.Pad + hd.B + 18.0f, base + 18.0f);
    const float bottom = hd.Y + hd.H - hd.Pad + 6.0f;
    // every word of every point (the server's notice is read whole): the row size when all of
    // it fits, else the smaller one; only when even that overflows is each point cut at three lines
    struct Size
    {
        bool Small;
        int Cap;
    };
    static constexpr Size kSizes[3] = {{false, 16}, {true, 16}, {true, 3}};
    std::vector<std::vector<std::string>> wrapped;
    bool small = true;
    for (const Size& t : kSizes)
    {
        const MenuFont f = t.Small ? MenuFont::Value : MenuFont::Row;
        const float pitch = t.Small ? 23.0f : 30.0f, gap = t.Small ? 5.0f : 6.0f;
        wrapped.clear();
        float y = top + L.Ascent(f), last = y;
        for (const std::string& n : points)
        {
            wrapped.push_back(Wrap(L, f, T(n), inner - 22.0f, t.Cap));
            const float lines = (float)std::max<size_t>(1, wrapped.back().size());
            last = y + pitch * (lines - 1.0f);     // (its last line's baseline)
            y += pitch * lines + gap;
        }
        small = t.Small;
        if (last <= bottom)
            break;
    }
    const MenuFont font = small ? MenuFont::Value : MenuFont::Row;
    const float pitch = small ? 23.0f : 30.0f;
    float y = top + L.Ascent(font);
    for (const std::vector<std::string>& lines : wrapped)
    {
        if (y > bottom)
            break;
        L.Disc(hd.X + hd.Pad + 5.0f, y - (small ? 5.5f : 7.0f), small ? 2.5f : 3.0f, tagRgb, alpha);
        for (size_t i = 0; i < lines.size() && y <= bottom; i++, y += pitch)
            L.Text(font, hd.X + hd.Pad + 22.0f, y, lines[i].c_str(), Ink, 0.92f * alpha);
        y += lines.empty() ? pitch : 0.0f;
        y += small ? 5.0f : 6.0f;
    }
    (void)accent;
}

void DrawAbout(MenuDrawList& L, uint32_t accent, float alpha)
{
    Head hd = HeadOf(L);
    hd.B = std::min(hd.B, 84.0f);
    hd.Tx = hd.X + hd.Pad + hd.B + 24.0f;
    hd.Tw = hd.X + hd.W - hd.Pad - hd.Tx;
    Ground(L, hd.X, hd.Y, hd.W, hd.H, 18.0f, accent, alpha, true, true);
    PicBox(L, hd.X + hd.Pad, hd.Y + hd.Pad, hd.B, nullptr, MenuIcon::TrophyLarge, accent, alpha);
    float base = TitleBlock(L, hd, "Privacy", accent, "About RetroAchievements", alpha);
    base += 30.0f;
    L.Text(MenuFont::Value, hd.Tx, base, T("Optional, off until you log in"), Muted, alpha, MenuAlign::Start, hd.Tw);
    // (what PRIVACY.md says, in its words)
    static const char* const kNotes[5] = {
        "melonds-nano collects no telemetry and has no server of its own.",
        "Data goes only to RetroAchievements (retroachievements.org), and only after you log in.",
        "Your password is never stored: only a login token, on this device.",
        "Unlocks earned while offline are kept and sent later.",
        "Log out and delete all data removes everything melonds-nano keeps.",
    };
    const float inner = hd.W - 2 * hd.Pad;
    float y = std::max(hd.Y + hd.Pad + hd.B + 22.0f, base + 22.0f) + L.Ascent(MenuFont::Row);
    const float bottom = hd.Y + hd.H - hd.Pad;
    for (const char* n : kNotes)
    {
        const std::vector<std::string> lines = Wrap(L, MenuFont::Row, T(n), inner - 22.0f, 3);
        if (y > bottom)
            break;
        L.Disc(hd.X + hd.Pad + 5.0f, y - 7.0f, 3.0f, accent, alpha);
        for (size_t i = 0; i < lines.size() && y <= bottom; i++, y += 30.0f)
            L.Text(MenuFont::Row, hd.X + hd.Pad + 22.0f, y, lines[i].c_str(), Ink, 0.92f * alpha);
        y += 6.0f;
    }
    L.Text(MenuFont::Info, hd.X + hd.Pad, bottom, T("Privacy policy: PRIVACY.md in the melonds-nano source"), Muted, alpha,
           MenuAlign::Start, inner);
}

void DrawLeaderboard(MenuDrawList& L, const RaClient::Leaderboard& lb, const RaClient::Rankings* rank, uint32_t accent,
                     float alpha, float tickerT)
{
    Head hd = HeadOf(L);
    // a smaller picture: the stopwatch
    hd.B = std::min(hd.B, 84.0f);
    hd.Tx = hd.X + hd.Pad + hd.B + 24.0f;
    hd.Tw = hd.X + hd.W - hd.Pad - hd.Tx;
    Ground(L, hd.X, hd.Y, hd.W, hd.H, 18.0f, accent, alpha, true, true);
    PicBox(L, hd.X + hd.Pad, hd.Y + hd.Pad, hd.B, nullptr, MenuIcon::Timer, accent, alpha);
    static const char* const kFormats[3] = {"Time", "Score", "Value"};
    std::string tag = T(kFormats[lb.Format < 3 ? lb.Format : 2]);
    tag += std::string(" \xC2\xB7 ") + T(lb.LowerIsBetter ? "lower is better" : "higher is better");
    float base = TitleBlock(L, hd, lb.Unsupported ? "Unsupported" : tag, lb.Unsupported ? kRed : accent, lb.Title, alpha);
    const float inner = hd.W - 2 * hd.Pad;
    float y = std::max(hd.Y + hd.Pad + hd.B + 10.0f, base + 10.0f);
    const float asc = L.Ascent(MenuFont::Row);
    const std::vector<std::string> lines = Wrap(L, MenuFont::Row, lb.Description, inner, 2);
    for (size_t i = 0; i < lines.size(); i++)
        L.Text(MenuFont::Row, hd.X + hd.Pad, y + asc + 30.0f * (float)i, lines[i].c_str(), Ink, 0.92f * alpha);
    y += asc + 30.0f * (float)std::max<size_t>(lines.size(), 1) - 8.0f;
    if (lb.Tracking && !lb.Tracker.empty())
    {
        y += 6.0f;
        L.Icon(MenuIcon::Timer, hd.X + hd.Pad - 2.0f, y - 17.0f, kGold, alpha);
        L.Text(MenuFont::RowFocus, hd.X + hd.Pad + 28.0f, y, F("Running now: %s", lb.Tracker.c_str()).c_str(), kGold, alpha);
        y += 24.0f;
    }

    // the best entries
    y += 12.0f;
    L.Text(MenuFont::Tag13, hd.X + hd.Pad, y, T("Top entries"), Muted, alpha, MenuAlign::Start, 0, 1.5f, true);
    if (rank && rank->Total > 0)
        L.Text(MenuFont::Tag13, hd.X + hd.W - hd.Pad, y, F("%s entries", Thousands(rank->Total).c_str()).c_str(), Muted, alpha,
               MenuAlign::End);
    y += 10.0f;
    L.Fill(hd.X + hd.Pad, y, inner, L.FromPx(1), Muted, 0.20f * alpha);
    const float pitch = 30.0f;
    const float bottom = hd.Y + hd.H - hd.Pad + 6.0f;
    if (!rank || rank->LeaderboardId != lb.Id || rank->Loading)
    {
        L.Text(MenuFont::Value, hd.X + hd.Pad, y + pitch, T("Loading..."), Muted, alpha);
        return;
    }
    if (rank->Failed)
    {
        L.Text(MenuFont::Value, hd.X + hd.Pad, y + pitch,
               (std::string(T("Could not load them")) + (rank->Error.empty() ? std::string() : ": " + std::string(T(rank->Error)))).c_str(), kRed, alpha,
               MenuAlign::Start, inner);
        return;
    }
    if (rank->Entries.empty())
    {
        L.Text(MenuFont::Value, hd.X + hd.Pad, y + pitch, T("No entries yet"), Muted, alpha);
        return;
    }
    const float rankW = L.TextW(MenuFont::Value, "#9999") + 6.0f;
    for (size_t i = 0; i < rank->Entries.size(); i++)
    {
        const float rb = y + pitch * (float)(i + 1) - 6.0f;
        if (rb > bottom)
            break;
        const RaClient::Ranking& e = rank->Entries[i];
        if (e.Self)
            L.FillFade(hd.X + hd.Pad - 8.0f, rb - 21.0f, inner + 16.0f, 28.0f, accent, (41.0f / 256.0f) * alpha, 0.02f * alpha);
        const uint32_t rgb = e.Self ? accent : Ink;
        L.Text(MenuFont::Value, hd.X + hd.Pad + rankW - 6.0f, rb, ("#" + std::to_string(e.Rank)).c_str(),
               e.Rank <= 3 ? kGold : Muted, alpha, MenuAlign::End);
        const float sw = L.TextW(MenuFont::Value, e.Score.c_str());
        // (the player's own line, the list's highlighted one, runs a name too
        // long for it on the menu's ticker; the others are cut)
        if (e.Self)
            L.TickerText(MenuFont::Value, hd.X + hd.Pad + rankW + 8.0f, rb, inner - rankW - 8.0f - sw - 16.0f, e.User.c_str(),
                         rgb, alpha, tickerT);
        else
            L.Text(MenuFont::Value, hd.X + hd.Pad + rankW + 8.0f, rb, e.User.c_str(), rgb, alpha, MenuAlign::Start,
                   inner - rankW - 8.0f - sw - 16.0f);
        L.Text(MenuFont::Value, hd.X + hd.W - hd.Pad, rb, e.Score.c_str(), rgb, alpha, MenuAlign::End);
    }
}

}
}
