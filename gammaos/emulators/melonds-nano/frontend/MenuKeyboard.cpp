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

#include "MenuKeyboard.h"
#include "MenuLang.h"

#include <math.h>
#include <string.h>

#include <algorithm>

#include "Input.h"

// GammaOS's keyboard tables (generated from the Leanback keyboards, Apache 2.0,
// frameworks/base/cmds/gammaos-nano): included here only, read as they are
#include "NanoOskLayouts.h"

namespace MelonNano
{

namespace
{

using MenuStyle::Ink;
using MenuStyle::Muted;
using android::OskKey;
using android::OskKeyboard;
using android::OskRow;

// the cards' dark blue: the text on a lit key
constexpr uint32_t kDark = 0x0B1D42;
// Shift twice within this: caps lock
constexpr float kDoubleShift = 0.30f;
// a press lights the key this long
constexpr float kFlashS = 0.14f;
// the key grid: one key cell and the step to the next (fractions of the
// tables' box), across and down
constexpr float kCellX = 0.065421f, kStepX = 0.093458f;
constexpr float kCellY = 0.162791f, kStepY = 0.209302f;

const OskKeyboard& Page(bool symbols)
{
    return android::kOskKb[symbols ? android::OSK_KB_SYM_US : android::OSK_KB_QWERTY_US];
}

std::string Utf8(uint32_t cp)
{
    std::string s;
    if (cp < 0x80)
        s += (char)cp;
    else if (cp < 0x800)
    {
        s += (char)(0xC0 | (cp >> 6));
        s += (char)(0x80 | (cp & 0x3F));
    }
    else if (cp < 0x10000)
    {
        s += (char)(0xE0 | (cp >> 12));
        s += (char)(0x80 | ((cp >> 6) & 0x3F));
        s += (char)(0x80 | (cp & 0x3F));
    }
    else
    {
        s += (char)(0xF0 | (cp >> 18));
        s += (char)(0x80 | ((cp >> 12) & 0x3F));
        s += (char)(0x80 | ((cp >> 6) & 0x3F));
        s += (char)(0x80 | (cp & 0x3F));
    }
    return s;
}

int PrevChar(const std::string& s, int at)
{
    int i = std::max(0, at - 1);
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80)
        i--;
    return i;
}

int NextChar(const std::string& s, int at)
{
    int i = std::min((int)s.size(), at + 1);
    while (i < (int)s.size() && ((unsigned char)s[i] & 0xC0) == 0x80)
        i++;
    return i;
}

// a password as dots, one a character
std::string Dots(const std::string& s, int upTo = -1)
{
    std::string out;
    const int end = upTo < 0 ? (int)s.size() : std::min(upTo, (int)s.size());
    for (int i = 0; i < end; i++)
        if (((unsigned char)s[i] & 0xC0) != 0x80)
            out += "\xE2\x80\xA2";
    return out;
}

}

void TextField::Wipe()
{
    // (the bytes themselves, so no copy of a password stays in this buffer)
    volatile char* p = Text.empty() ? nullptr : &Text[0];
    for (size_t i = 0; p && i < Text.size(); i++)
        p[i] = 0;
    Text.clear();
    Caret = 0;
}

const void* MenuKeyboard::Board() const
{
    return &Page(Symbols);
}

int MenuKeyboard::Rows() const
{
    return Page(Symbols).rowCount;
}

int MenuKeyboard::Cols(int row) const
{
    const OskKeyboard& kb = Page(Symbols);
    return row >= 0 && row < kb.rowCount ? kb.rows[row].keyCount : 0;
}

void MenuKeyboard::Reset()
{
    Symbols = false;
    Shift = 0;
    ShiftAt = -10;
    Row = 1;
    Col = 0;
    Button = -1;
    WantX = -1;
    Finger = false;
    FlashT = -10;
}

void MenuKeyboard::Clamp()
{
    Row = std::clamp(Row, 0, Rows() - 1);
    Col = std::clamp(Col, 0, std::max(0, Cols(Row) - 1));
}

MenuKeyboard::Geometry MenuKeyboard::Layout(const MenuUnits& u) const
{
    Geometry g;
    const float W = u.W > 0 ? u.W : 960.0f, H = u.W > 0 ? u.H : 720.0f;
    const float side = 26.0f;
    g.Gap = 12.0f;
    g.Head = {side, 18.0f, W - 2 * side, 56.0f};
    const float buttonsH = 58.0f;
    const float bottom = H - 96.0f;
    const float top = g.Head.Y + g.Head.H + 14.0f;
    const float gridW = W - 2 * side;
    // keys a little taller than wide, the most the room allows
    const float avail = bottom - buttonsH - g.Gap - top;
    const float gridH = std::max(40.0f, std::min(avail, gridW / android::kOskBoxAspect * 1.55f));
    g.Grid = {side, top + (avail - gridH) * 0.5f, gridW, gridH};
    const float by = bottom - buttonsH;
    // left to right: Cancel, Show / Hide (a password), Hardcore (a login), the action,
    // sharing the width by their weights
    int order[4], n = 0;
    order[n++] = 2;
    if (Masked)
        order[n++] = 1;
    if (HardcoreButton)
        order[n++] = 3;
    order[n++] = 0;
    static const float kWeight[4] = {1.6f, 0.8f, 0.8f, 1.3f};
    float sum = 0;
    for (int i = 0; i < n; i++)
        sum += kWeight[order[i]];
    const float all = W - 2 * side - g.Gap * (float)(n - 1);
    float x = side;
    for (int b = 0; b < 4; b++)
        g.Buttons[b] = {0, 0, 0, 0};
    for (int i = 0; i < n; i++)
    {
        const float w = all * kWeight[order[i]] / sum;
        g.Buttons[order[i]] = {x, by, w, buttonsH};
        x += w + g.Gap;
    }
    return g;
}

MenuKeyboard::Box MenuKeyboard::KeyBox(const Geometry& g, int row, int col) const
{
    const OskKeyboard& kb = Page(Symbols);
    Box b;
    if (row < 0 || row >= kb.rowCount || col < 0 || col >= kb.rows[row].keyCount)
        return b;
    const OskRow& r = kb.rows[row];
    const OskKey& k = r.keys[col];
    // the tables' cells in a box inset by half a gap all round, each key
    // grown back by half a gap less a small margin: the keys at the edges
    // meet the grid's edges and every key is the same size
    const float gx = (kStepX - kCellX) * g.Grid.W, gy = (kStepY - kCellY) * g.Grid.H;
    const float ix = g.Grid.X + gx * 0.5f, iw = g.Grid.W - gx;
    const float iy = g.Grid.Y + gy * 0.5f, ih = g.Grid.H - gy;
    const float m = 3.0f;
    b.X = ix + k.fx * iw - gx * 0.5f + m;
    b.W = k.fw * iw + gx - 2 * m;
    b.Y = iy + r.fy * ih - gy * 0.5f + m;
    b.H = r.fh * ih + gy - 2 * m;
    return b;
}

void MenuKeyboard::Move(int dir)
{
    const Geometry g = Layout(LastUnits);
    if (Button >= 0)
    {
        // along the buttons (Cancel, Show / Hide, Hardcore, the action, left to right)
        int order[4], n = 0;
        order[n++] = 2;
        if (Masked)
            order[n++] = 1;
        if (HardcoreButton)
            order[n++] = 3;
        order[n++] = 0;
        int at = 0;
        for (int i = 0; i < n; i++)
            if (order[i] == Button)
                at = i;
        if (dir == 2 || dir == 3)
            Button = order[(at + (dir == 3 ? 1 : n - 1)) % n];
        else if (dir == 0)
        {
            // back to the keys: the bottom row, under the button's middle
            const Box& b = g.Buttons[Button];
            const float cx = b.X + b.W * 0.5f;
            Row = Rows() - 1;
            int best = 0;
            float bestD = 1e9f;
            for (int c = 0; c < Cols(Row); c++)
            {
                const Box k = KeyBox(g, Row, c);
                const float d = cx < k.X ? k.X - cx : cx > k.X + k.W ? cx - (k.X + k.W) : 0.0f;
                if (d < bestD)
                {
                    bestD = d;
                    best = c;
                }
            }
            Col = best;
            Button = -1;
        }
        return;
    }
    Clamp();
    if (dir == 2 || dir == 3)
    {
        // along the row, round at its ends
        const int n = Cols(Row);
        Col = (Col + (dir == 3 ? 1 : n - 1)) % n;
        const Box k = KeyBox(g, Row, Col);
        WantX = k.X + k.W * 0.5f;
        return;
    }
    const Box cur = KeyBox(g, Row, Col);
    const OskKeyboard& kb = Page(Symbols);
    const bool space = kb.rows[Row].keys[Col].code == 32;
    const float px = (space && WantX >= 0) ? WantX : cur.X + cur.W * 0.5f;
    const int to = Row + (dir == 1 ? 1 : -1);
    if (to < 0)
        return;
    if (to >= Rows())
    {
        // under the keys: the button below
        int best = 0;
        float bestD = 1e9f;
        for (int b = 0; b < 4; b++)
        {
            const Box& bb = g.Buttons[b];
            if (bb.W <= 0)
                continue;
            const float d = px < bb.X ? bb.X - px : px > bb.X + bb.W ? px - (bb.X + bb.W) : 0.0f;
            if (d < bestD)
            {
                bestD = d;
                best = b;
            }
        }
        Button = best;
        return;
    }
    int best = 0;
    float bestD = 1e9f;
    for (int c = 0; c < Cols(to); c++)
    {
        const Box k = KeyBox(g, to, c);
        const float d = px < k.X ? k.X - px : px > k.X + k.W ? px - (k.X + k.W) : 0.0f;
        if (d < bestD)
        {
            bestD = d;
            best = c;
        }
    }
    Row = to;
    Col = best;
    if (kb.rows[Row].keys[Col].code != 32)
    {
        const Box k = KeyBox(g, Row, Col);
        WantX = k.X + k.W * 0.5f;
    }
    else if (WantX < 0)
        WantX = px;
}

void MenuKeyboard::Insert(TextField& f, uint32_t cp)
{
    const std::string enc = Utf8(cp);
    if (f.Text.size() + enc.size() > f.MaxBytes)
        return;
    f.Caret = std::clamp(f.Caret, 0, (int)f.Text.size());
    f.Text.insert((size_t)f.Caret, enc);
    f.Caret += (int)enc.size();
}

void MenuKeyboard::Backspace(TextField& f)
{
    f.Caret = std::clamp(f.Caret, 0, (int)f.Text.size());
    if (f.Caret <= 0)
        return;
    const int start = PrevChar(f.Text, f.Caret);
    // (overwritten first: a password's bytes do not linger in the buffer's spare room)
    for (int i = start; i < f.Caret; i++)
        f.Text[i] = 0;
    f.Text.erase((size_t)start, (size_t)(f.Caret - start));
    f.Caret = start;
}

void MenuKeyboard::ShiftKey(float now)
{
    if (now - ShiftAt < kDoubleShift && Shift == 1)
        Shift = 2;
    else
        Shift = Shift ? 0 : 1;
    ShiftAt = now;
}

MenuKeyboard::Result MenuKeyboard::Press(TextField& f, int row, int col, float now)
{
    const OskKeyboard& kb = Page(Symbols);
    if (row < 0 || row >= kb.rowCount || col < 0 || col >= kb.rows[row].keyCount)
        return Result::None;
    FlashT = now;
    FlashRow = row;
    FlashCol = col;
    FlashButton = -1;
    const OskKey& k = kb.rows[row].keys[col];
    switch (k.code)
    {
        case android::OSK_SHIFT:
            ShiftKey(now);
            return Result::None;
        case android::OSK_CAPS_LOCK:
            Shift = Shift == 2 ? 0 : 2;
            return Result::None;
        case android::OSK_MODE_CHANGE:
            Symbols = !Symbols;
            Clamp();
            return Result::None;
        case android::OSK_LEFT:
            f.Caret = PrevChar(f.Text, std::clamp(f.Caret, 0, (int)f.Text.size()));
            return Result::Edited;
        case android::OSK_RIGHT:
            f.Caret = NextChar(f.Text, std::clamp(f.Caret, 0, (int)f.Text.size()));
            return Result::Edited;
        case android::OSK_DELETE:
            Backspace(f);
            return Result::Edited;
        default:
            break;
    }
    if (k.code <= 0)
        return Result::None;
    uint32_t cp = (uint32_t)k.code;
    if (k.caseFoldable && Shift && cp >= 'a' && cp <= 'z')
        cp -= 32;
    Insert(f, cp);
    if (Shift == 1)
        Shift = 0;
    return Result::Edited;
}

MenuKeyboard::Result MenuKeyboard::PressButton(TextField&, int b, float now)
{
    FlashT = now;
    FlashButton = b;
    FlashRow = FlashCol = -1;
    switch (b)
    {
        case 0: return Result::Action;
        case 1: return Masked ? Result::Reveal : Result::None;
        case 2: return Result::Cancel;
        case 3: return HardcoreButton ? Result::Hardcore : Result::None;
        default: return Result::None;
    }
}

MenuKeyboard::Result MenuKeyboard::Keys(TextField& f, uint32_t pressed, uint32_t fire, float now)
{
    Result r = Result::None;
    auto take = [&r](Result x)
    {
        // (the one that asks for most wins: an action over an edit)
        if (x != Result::None && (r == Result::None || r == Result::Edited))
            r = x;
    };
    if (fire & kKeyUp)
        Move(0);
    else if (fire & kKeyDown)
        Move(1);
    else if (fire & kKeyLeft)
        Move(2);
    else if (fire & kKeyRight)
        Move(3);
    if (pressed & kKeyA)
    {
        if (Button >= 0)
            take(PressButton(f, Button, now));
        else
            take(Press(f, Row, Col, now));
    }
    if (pressed & kKeyB)
    {
        if (f.Text.empty())
            take(Result::Cancel);
        else
        {
            Backspace(f);
            take(Result::Edited);
        }
    }
    if (pressed & kKeyY)
        ShiftKey(now);
    if (pressed & kKeyX)
    {
        Symbols = !Symbols;
        Clamp();
    }
    if (pressed & kKeyL)
    {
        f.Caret = PrevChar(f.Text, std::clamp(f.Caret, 0, (int)f.Text.size()));
        take(Result::Edited);
    }
    if (pressed & kKeyR)
    {
        f.Caret = NextChar(f.Text, std::clamp(f.Caret, 0, (int)f.Text.size()));
        take(Result::Edited);
    }
    if (pressed & kKeySelect)
        take(Result::NextField);
    if (pressed & kKeyStart)
        take(Result::Action);
    return r;
}

int MenuKeyboard::Hit(float x, float y, int& row, int& col) const
{
    const Geometry g = Layout(LastUnits);
    const OskKeyboard& kb = Page(Symbols);
    // (the keys' margins count as the key: no dead lines between them)
    const float gx = (kStepX - kCellX) * g.Grid.W * 0.5f, gy = (kStepY - kCellY) * g.Grid.H * 0.5f;
    for (int r = 0; r < kb.rowCount; r++)
        for (int c = 0; c < kb.rows[r].keyCount; c++)
        {
            const Box k = KeyBox(g, r, c);
            if (x >= k.X - gx * 0.5f && x < k.X + k.W + gx * 0.5f && y >= k.Y - gy * 0.5f && y < k.Y + k.H + gy * 0.5f)
            {
                row = r;
                col = c;
                return 1;
            }
        }
    for (int b = 0; b < 4; b++)
    {
        const Box& bb = g.Buttons[b];
        if (bb.W > 0 && x >= bb.X && x < bb.X + bb.W && y >= bb.Y && y < bb.Y + bb.H)
        {
            row = b;
            col = 0;
            return 2;
        }
    }
    if (HeadW > 0 && x >= HeadX && x < HeadX + HeadW && y >= HeadY && y < HeadY + HeadH)
    {
        row = col = 0;
        return 3;
    }
    return 0;
}

void MenuKeyboard::CaretAt(TextField& f, float x) const
{
    // (the gaps are the text's as last drawn; the field's own text is newer
    // only between a key and the next frame: then the caret goes to its end)
    const float want = x - HeadOrigin;
    int best = (int)f.Text.size();
    float bestD = 1e9f;
    for (const auto& g : Gaps)
        if (g.first <= (int)f.Text.size() && fabsf(g.second - want) < bestD)
        {
            bestD = fabsf(g.second - want);
            best = g.first;
        }
    f.Caret = best;
}

MenuKeyboard::Result MenuKeyboard::Touch(TextField& f, bool down, bool tapped, float x, float y, float now)
{
    int r = 0, c = 0;
    const int h = Hit(x, y, r, c);
    // (a press waits for the lift, the time of the press is the menu's)
    if (down)
    {
        Finger = true;
        FingerHit = h;
        FingerRow = r;
        FingerCol = c;
        if (h == 1)
        {
            Button = -1;
            Row = r;
            Col = c;
        }
        else if (h == 2)
            Button = r;
        return Result::None;
    }
    if (Finger)
    {
        Finger = false;
        if (FingerHit == 1)
            return Press(f, FingerRow, FingerCol, now);
        if (FingerHit == 2)
            return PressButton(f, FingerRow, now);
        if (FingerHit == 3 && h == 3)
        {
            CaretAt(f, x);
            return Result::Edited;
        }
        return Result::None;
    }
    if (tapped)
    {
        if (h == 1)
        {
            Button = -1;
            Row = r;
            Col = c;
            return Press(f, r, c, now);
        }
        if (h == 2)
        {
            Button = r;
            return PressButton(f, r, now);
        }
        if (h == 3)
        {
            CaretAt(f, x);
            return Result::Edited;
        }
    }
    return Result::None;
}

void MenuKeyboard::Ground(const MenuUnits& u, float& x, float& y, float& w, float& h) const
{
    const Geometry g = Layout(u);
    const float m = 8.0f;
    x = g.Grid.X - m;
    y = g.Grid.Y - m;
    w = g.Grid.W + 2 * m;
    h = g.Buttons[0].Y + g.Buttons[0].H + m - y;
}

bool MenuKeyboard::Type(TextField& f, uint32_t cp, float now)
{
    const bool upper = cp >= 'A' && cp <= 'Z';
    const uint32_t want = upper ? cp + 32 : cp;
    for (int page = 0; page < 2; page++)
    {
        const bool sym = page == 1 ? !Symbols : Symbols;
        const OskKeyboard& kb = Page(sym);
        for (int r = 0; r < kb.rowCount; r++)
            for (int c = 0; c < kb.rows[r].keyCount; c++)
            {
                const OskKey& k = kb.rows[r].keys[c];
                if (k.code <= 0 || (uint32_t)k.code != want || (upper && !k.caseFoldable))
                    continue;
                Symbols = sym;
                Button = -1;
                Row = r;
                Col = c;
                if (upper && !Shift)
                    Shift = 1;
                else if (!upper && k.caseFoldable && Shift)
                    Shift = 0;
                Press(f, r, c, now);
                return true;
            }
    }
    return false;
}

std::string MenuKeyboard::FocusName() const
{
    static const char* const kButtons[4] = {"action", "reveal", "cancel", "hardcore"};
    if (Button >= 0 && Button < 4)
        return kButtons[Button];
    const OskKeyboard& kb = Page(Symbols);
    if (Row < 0 || Row >= kb.rowCount || Col < 0 || Col >= kb.rows[Row].keyCount)
        return "";
    return kb.rows[Row].keys[Col].label;
}

void MenuKeyboard::Draw(MenuDrawList& L, const TextField& f, const Labels& lab, uint32_t accent, float alpha, float t)
{
    LastUnits = L.Units();
    Masked = lab.Masked;
    HardcoreButton = lab.Hardcore >= 0;
    if ((!Masked && Button == 1) || (!HardcoreButton && Button == 3))
        Button = 0;
    Clamp();
    const Geometry g = Layout(LastUnits);
    const float flash = (t - FlashT) < kFlashS ? 1.0f - (t - FlashT) / kFlashS : 0.0f;

    // ---- the field: its name, its text and the caret ----
    {
        const Box& b = g.Head;
        L.RoundBox(b.X, b.Y, b.W, b.H, 12.0f, kDark, 0.92f * alpha);
        L.Fill(b.X + 12.0f, b.Y, b.W - 24.0f, L.FromPx(1), accent, 0.45f * alpha);
        const float tagW = L.Text(MenuFont::Tag13, b.X + 18.0f, b.Y + b.H * 0.5f + 5.0f, MenuLang::T(lab.Field), accent, alpha,
                                  MenuAlign::Start, 0, 1.5f, true);
        const float tx = b.X + 18.0f + tagW + 18.0f, tw = b.X + b.W - 18.0f - tx;
        const bool dots = lab.Masked && !lab.Revealed;
        const std::string shown = dots ? Dots(f.Text) : f.Text;
        const std::string before = dots ? Dots(f.Text, f.Caret) : f.Text.substr(0, (size_t)std::clamp(f.Caret, 0, (int)f.Text.size()));
        const float caretAt = L.TextW(MenuFont::RowFocus, before.c_str());
        // the text slides left when the caret would leave the box
        const float shift = std::max(0.0f, caretAt + 4.0f - tw);
        const float base = b.Y + b.H * 0.5f + 8.0f;
        // (where a touch finds the gaps between the characters: anywhere on the
        // field, its name too, which is left of the first gap)
        HeadX = b.X;
        HeadY = b.Y;
        HeadW = b.W;
        HeadH = b.H;
        HeadOrigin = tx - shift;
        // (each frame the keyboard is up, a handful of measures: no copy of
        // the text is kept for it, a password's included)
        Gaps.clear();
        for (int at = 0;; at = NextChar(f.Text, at))
        {
            const std::string upTo = dots ? Dots(f.Text, at) : f.Text.substr(0, (size_t)at);
            Gaps.emplace_back(at, L.TextW(MenuFont::RowFocus, upTo.c_str()));
            if (at >= (int)f.Text.size())
                break;
        }
        L.Clip(tx, b.Y + 4.0f, tw, b.H - 8.0f);
        L.Text(MenuFont::RowFocus, tx - shift, base, shown.c_str(), Ink, alpha);
        if (fmodf(t, 1.06f) < 0.53f)
            L.Fill(tx - shift + caretAt + 1.0f, base - 19.0f, std::max(2.0f, L.FromPx(2)), 24.0f, accent, alpha);
        L.NoClip();
        if (f.Text.empty())
            L.Text(MenuFont::Row, tx + 8.0f, base,
                   MenuLang::T(!lab.Placeholder.empty() ? lab.Placeholder.c_str() : lab.Masked ? "Type your password" : "Type your user name"),
                   Muted, 0.55f * alpha, MenuAlign::Start, tw - 8.0f);
    }

    // ---- the keys, on a dark ground so they read over any game ----
    {
        // (the buttons under the keys stand on it too)
        // (one box: the menu's frame must stay within a vblank; opaque: none of
        // the game shows through it)
        const float px = L.FromPx(1);
        float gx, gy, gw, gh;
        Ground(LastUnits, gx, gy, gw, gh);
        L.RoundBox(gx, gy, gw, gh, 16.0f, kDark, alpha);
        L.Fill(gx + 16.0f, gy, gw - 32.0f, px, Muted, 0.26f * alpha);
    }
    const OskKeyboard& kb = Page(Symbols);
    for (int r = 0; r < kb.rowCount; r++)
        for (int c = 0; c < kb.rows[r].keyCount; c++)
        {
            const OskKey& k = kb.rows[r].keys[c];
            const Box b = KeyBox(g, r, c);
            const bool focus = Button < 0 && r == Row && c == Col;
            const bool special = k.code < 0 || k.code == 32;
            const bool lit = (k.code == android::OSK_SHIFT && Shift) || (k.code == android::OSK_MODE_CHANGE && Symbols);
            uint32_t fill = special ? Muted : Ink;
            float fa = special ? 0.16f : 0.09f;
            uint32_t ink = Ink;
            if (focus)
            {
                fill = accent;
                fa = 0.92f;
                ink = kDark;
            }
            else if (lit)
            {
                fill = accent;
                fa = 0.30f;
            }
            L.RoundBox(b.X, b.Y, b.W, b.H, 9.0f, fill, fa * alpha);
            if (flash > 0.0f && FlashButton < 0 && r == FlashRow && c == FlashCol)
                L.RoundBox(b.X, b.Y, b.W, b.H, 9.0f, Ink, 0.45f * flash * alpha);
            const float cx = b.X + b.W * 0.5f, cy = b.Y + b.H * 0.5f;
            MenuIcon icon = MenuIcon::Count;
            switch (k.glyph)
            {
                case android::GLYPH_DELETE: icon = MenuIcon::Backspace; break;
                case android::GLYPH_SHIFT_OFF:
                case android::GLYPH_SHIFT_ON:
                case android::GLYPH_SHIFT_LOCK:
                    icon = Shift == 2 ? MenuIcon::CapsLock : Shift == 1 ? MenuIcon::ShiftOn : MenuIcon::Shift;
                    break;
                case android::GLYPH_SPACE: icon = MenuIcon::Space; break;
                case android::GLYPH_LEFT: icon = MenuIcon::KeyLeft; break;
                case android::GLYPH_RIGHT: icon = MenuIcon::KeyRight; break;
                default: break;
            }
            if (icon != MenuIcon::Count)
            {
                L.IconCentred(icon, cx, cy, ink, alpha);
                continue;
            }
            std::string label;
            MenuFont font = MenuFont::Title;
            if (k.glyph == android::GLYPH_SYMBOLS || k.glyph == android::GLYPH_ALPHABET)
            {
                label = k.glyph == android::GLYPH_SYMBOLS ? "?!#" : "ABC";
                font = MenuFont::Value;
            }
            else
            {
                uint32_t cp = k.code > 0 ? (uint32_t)k.code : 0;
                if (k.caseFoldable && Shift && cp >= 'a' && cp <= 'z')
                    cp -= 32;
                label = cp ? Utf8(cp) : std::string(k.label);
            }
            const float asc = L.Ascent(font);
            L.Text(font, cx, cy + asc * 0.36f, label.c_str(), ink, alpha, MenuAlign::Middle);
        }

    // ---- the buttons ----
    for (int bi = 0; bi < 4; bi++)
    {
        const Box& b = g.Buttons[bi];
        if (b.W <= 0)
            continue;
        const bool focus = Button == bi;
        const bool action = bi == 0;
        const bool dim = action && lab.Busy;
        uint32_t fill = action ? accent : Ink;
        float fa = action ? 0.24f : 0.09f;
        uint32_t ink = action ? accent : Ink;
        if (focus && !dim)
        {
            fill = accent;
            fa = 0.92f;
            ink = kDark;
        }
        L.RoundBox(b.X, b.Y, b.W, b.H, 12.0f, fill, fa * alpha * (dim ? 0.5f : 1.0f));
        if (flash > 0.0f && FlashButton == bi)
            L.RoundBox(b.X, b.Y, b.W, b.H, 12.0f, Ink, 0.45f * flash * alpha);
        std::string text;
        MenuIcon icon = MenuIcon::Count;
        if (bi == 0)
        {
            text = lab.Busy ? "Signing in..." : lab.ActionText;
            icon = lab.Busy ? MenuIcon::Count : lab.ActionIcon;
        }
        else if (bi == 1)
        {
            text = lab.Revealed ? "Hide" : "Show";
            icon = lab.Revealed ? MenuIcon::EyeOff : MenuIcon::Eye;
        }
        else if (bi == 3)
        {
            // the choice in the hardcore gold while it is on
            text = lab.Hardcore > 0 ? "Hardcore on" : "Hardcore off";
            icon = MenuIcon::Lock;
            if (!focus && lab.Hardcore > 0)
            {
                ink = 0xFFD36B;
                L.RoundBox(b.X, b.Y, b.W, b.H, 12.0f, 0xFFD36B, 0.16f * alpha);
            }
        }
        else
            text = "Cancel";
        // (in the system's language, cut to the button when a translation is long)
        const float iw = icon != MenuIcon::Count ? L.IconW(icon) + 10.0f : 0.0f;
        text = L.Fit(MenuFont::RowFocus, MenuLang::T(text), std::max(10.0f, b.W - iw - 16.0f));
        const float tw = L.TextW(MenuFont::RowFocus, text.c_str());
        const float x0 = b.X + (b.W - tw - iw) * 0.5f, cy = b.Y + b.H * 0.5f;
        if (icon != MenuIcon::Count)
            L.Icon(icon, x0, cy - L.IconH(icon) * 0.5f, ink, alpha * (dim ? 0.5f : 1.0f));
        L.Text(MenuFont::RowFocus, x0 + iw, cy + 7.5f, text.c_str(), ink, alpha * (dim ? 0.6f : 1.0f));
    }
}

}
