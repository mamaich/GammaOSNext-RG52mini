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

// The drawer drawn here follows the pico "Current" in-game menu's layout
// formula for formula (the header, the system line and title, the divider,
// the rows with the focus wash and bar, values with their arrows and level
// bars, the scroll marks, the page slide), so the captures can be held
// against those formulas. Pixel rounding is the pico's: every position is
// worked out in whole pixels and handed to the list as units.

#include "MenuTest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <algorithm>
#include <vector>

#include "GPU_Vulkan.h"

namespace MelonNano
{

namespace
{

int64_t Now()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

enum RowKind { RAction, RSlot, RLink, RValue };
struct Row
{
    const char* Label;
    MenuIcon Icon;
    RowKind Kind;
    const char* Value;
};

const Row kTop[] = {
    {"Resume", MenuIcon::Play, RAction, nullptr},
    {"Save state", MenuIcon::Save, RSlot, "Slot 0"},
    {"Load state", MenuIcon::Load, RSlot, "Slot 0"},
    {"Display", MenuIcon::Display, RLink, nullptr},
    {"Sound", MenuIcon::Sound, RLink, nullptr},
    {"Controls", MenuIcon::Controls, RLink, nullptr},
    {"Performance", MenuIcon::Performance, RLink, nullptr},
    {"System", MenuIcon::System, RLink, nullptr},
    {"Cheats", MenuIcon::Cheats, RLink, nullptr},
    {"Create Per-Game Override", MenuIcon::Override, RAction, nullptr},
    {"Restart game", MenuIcon::Reset, RAction, nullptr},
    {"Exit game", MenuIcon::Exit, RAction, nullptr},
};
const Row kDisplay[] = {
    {"3D resolution", MenuIcon::Count, RValue, "4x"},
    {"Dynamic resolution", MenuIcon::Count, RValue, "On"},
    {"Swap screens", MenuIcon::Count, RValue, "Off"},
    {"FPS counter", MenuIcon::Count, RValue, "Off"},
    {"Brightness", MenuIcon::Count, RValue, "80%"},
    {"Menu colour", MenuIcon::Count, RValue, "Blue"},
};
const char* const kPageName[2] = {"", "Display"};
const char* const kTitle = "Solatorobo: Red the Hunter";

const Row* RowsOf(int page, int& n)
{
    if (page == 1)
    {
        n = (int)(sizeof(kDisplay) / sizeof(kDisplay[0]));
        return kDisplay;
    }
    n = (int)(sizeof(kTop) / sizeof(kTop[0]));
    return kTop;
}

// pixels <-> units on one list, the pico's U()
struct Grid
{
    MenuDrawList& L;
    int U(float v) const { return L.Px(v); }
    float F(int px) const { return L.FromPx(px); }
    int IconW(MenuIcon i) const { return L.Px(L.IconW(i)); }
    int IconH(MenuIcon i) const { return L.Px(L.IconH(i)); }
    int TextW(MenuFont f, const char* s, float ls = 0, bool up = false) const { return L.Px(L.TextW(f, s, ls, up)); }
};

}

bool MenuTest::Init(MenuGfx& gfx)
{
    const char* e = getenv("MELONDS_NANO_MENU_TEST");
    if (!e || !e[0] || !gfx.Ready())
        return false;
    Gfx = &gfx;
    OpenAt = atof(e);
    if (const char* s = getenv("MELONDS_NANO_MENU_SHOT"))
        Prefix = s;
    Active = true;
    fprintf(stderr, "menu test: the drawer opens at %.1f s%s%s\n", OpenAt, Prefix.empty() ? "" : ", captures to ",
            Prefix.c_str());
    return true;
}

bool MenuTest::OpensNow(double runSeconds)
{
    if (!Active || Opened || runSeconds < OpenAt)
        return false;
    Opened = true;
    Hold = true;
    Gfx->Show();
    T0 = Last = Now();
    return true;
}

void MenuTest::Shot(const char* moment)
{
    if (!Prefix.empty())
        Gfx->RequestShot(Prefix + "_" + moment);
    SkipPace = 4;
    fprintf(stderr, "menu test: %.2f s %s\n", T, moment);
}

bool MenuTest::Frame(melonDS::VKRenderer& vk, int64_t nowUs)
{
    (void)nowUs;
    const int64_t now = Now();
    if (Frames++ > 0 && SkipPace == 0)
    {
        const float ms = (float)(now - Last) / 1000.0f;
        SumMs += ms;
        MaxMs = std::max(MaxMs, ms);
        Slow += ms > 20.0f ? 1 : 0;
        Paced++;
    }
    else if (SkipPace > 0)
        SkipPace--;
    const float dt = std::min((float)(now - Last) / 1e6f, MenuAnim::MaxDt);
    Last = now;
    T = (float)(now - T0) / 1e6f;

    // the script
    struct Ev { float At; int Id; };
    static const Ev kScript[] = {{0.10f, 0}, {1.00f, 1}, {1.20f, 2}, {1.40f, 3}, {1.80f, 4}, {2.00f, 5},
                                 {2.60f, 6}, {2.80f, 7}, {3.05f, 8}, {3.40f, 9}};
    while (Step < (int)(sizeof(kScript) / sizeof(kScript[0])) && T >= kScript[Step].At && !Gfx->ShotPending())
    {
        switch (kScript[Step].Id)
        {
        case 0: Shot("slide"); break;
        case 1: Shot("open"); break;
        case 2: Sel = 1; break;
        case 3:
        {
            // slot 0 holds this frame; slots 1 and 2 are empty
            std::vector<uint8_t> px;
            if (Gfx->ReadScreens(vk, 256, 192, px))
                Thumbs[0] = Gfx->AddImage(px.data(), 256, 384);
            fprintf(stderr, "menu test: thumbnail %s\n", Thumbs[0] != NoImage ? "read" : "FAILED");
            SkipPace = 4;
            break;
        }
        case 4: Shot("save"); break;
        case 5: From = Page; Page = 1; Dir = 1; PageT = 0; SelSub = 4; break;
        case 6: Shot("display"); break;
        case 7: From = Page; Page = 0; Dir = -1; PageT = 0; ToastT = 0; break;
        case 8: Shot("toast"); break;
        case 9: Closing = true; break;
        }
        Step++;
    }
    // the animations (the pico menu's steps)
    ShowTime += dt;
    if (Closing)
    {
        Show -= dt / 0.16f;
        if (Show <= 0)
        {
            Show = 0;
            Gfx->Hide();
            for (MenuImage& im : Thumbs)
                if (im != NoImage) { Gfx->RemoveImage(im); im = NoImage; }
            Gfx->List(MenuPanel::Top).Clear();
            Gfx->List(MenuPanel::Bottom).Clear();
            Hold = false;
            Closed = true;
            ClosedAt = now;
            fprintf(stderr, "menu test: closed at %.2f s, the game goes on; %d held frames, %.2f ms apart on "
                    "average, longest %.2f ms, %d over 20 ms (%d frames around captures not counted)\n", T, Frames,
                    Paced ? SumMs / Paced : 0.0f, MaxMs, Slow, Frames - 1 - Paced);
            return true;
        }
    }
    else if (Show < 1)
        Show = std::min(1.0f, Show + dt / 0.22f);
    if (PageT < 1) PageT = std::min(1.0f, PageT + dt / 0.24f);
    if (NudgeT < 1) NudgeT = std::min(1.0f, NudgeT + dt / 0.16f);
    if (ToastT < 9) ToastT += dt;
    {
        int n;
        RowsOf(Page, n);
        const int sel = Page == 0 ? Sel : SelSub;
        float want = Top;
        if (sel < (int)(want + 0.5f)) want = (float)sel;
        const int nv = Gfx->Units(MenuPanel::Top).RowsInView();
        if (sel > (int)(want + 0.5f) + nv - 1) want = (float)(sel - nv + 1);
        if (want < 0) want = 0;
        Top = MenuAnim::Follow(Top, want, dt, 0.01f);
        Hy = MenuAnim::Follow(Hy, (sel - Top) * MenuStyle::RowPitch, dt, 0.05f);
    }
    Draw(vk);
    return true;
}

bool MenuTest::AfterFrame(int64_t nowUs)
{
    (void)nowUs;
    if (!Closed)
        return true;
    return Now() - ClosedAt < 1500000;
}

void MenuTest::Draw(melonDS::VKRenderer& vk)
{
    (void)vk;
    MenuDrawList& L = Gfx->List(MenuPanel::Top);
    MenuDrawList& B = Gfx->List(MenuPanel::Bottom);
    L.Clear();
    B.Clear();
    const Grid g {L};
    const uint32_t ink = MenuStyle::Ink, muted = MenuStyle::Muted, accent = MenuStyle::Accent(0);
    const float pwu = L.Units().DrawerW();
    const float ext = (float)(g.U(pwu) + g.U(MenuStyle::ShadowW));
    const float e = MenuAnim::Ease(Show);
    const float op = e > 0 ? 1.0f : 0.0f;

    if (op > 0)
    {
        // the drawer slides in from beyond the edge, its shadow with it (whole pixels)
        const int ox = -(int)((1 - e) * ext + 0.5f);
        L.Translate(g.F(ox));
        L.Glass(0, pwu, 0);
        // everything on the drawer stays on it
        L.Clip(0, 0, g.F(g.U(pwu)), L.Units().H);

        // the header: the brand, the battery
        {
            const int x = g.U(30);
            L.Icon(MenuIcon::Gamma, g.F(x), g.F(g.U(28)), ink, op);
            const int w = g.U(L.Text(MenuFont::Brand, g.F(x + g.U(31)), g.F(g.U(47)), "GammaOS", ink, op));
            L.Text(MenuFont::Sub, g.F(x + g.U(31) + w + g.U(7)), g.F(g.U(47)), "melonDS", muted, op);
            const int pct = 87;
            const int tx = g.U(pwu - 30);
            const int tw = g.U(L.Text(MenuFont::Realm, g.F(tx), g.F(g.U(46)), "87%", ink, op, MenuAlign::End));
            const int bx = tx - tw - g.U(37), r = std::max(g.U(1.25f), 1);
            L.Fill(g.F(bx), g.F(g.U(34)), g.F(g.U(25)), g.F(r), muted, op);
            L.Fill(g.F(bx), g.F(g.U(45) - r), g.F(g.U(25)), g.F(r), muted, op);
            L.Fill(g.F(bx), g.F(g.U(34)), g.F(r), g.F(g.U(11)), muted, op);
            L.Fill(g.F(bx + g.U(25) - r), g.F(g.U(34)), g.F(r), g.F(g.U(11)), muted, op);
            L.Fill(g.F(bx + g.U(3)), g.F(g.U(37)), g.F((g.U(19) * pct) / 100), g.F(g.U(5)), muted, op);
            L.Fill(g.F(bx + g.U(26)), g.F(g.U(37)), g.F(g.U(2)), g.F(g.U(5)), muted, op);
        }
        // the system, and the game or the page
        {
            const float k = MenuAnim::Smooth(PageT);
            L.Text(MenuFont::Tag13, g.F(g.U(30)), g.F(g.U(106)), "NINTENDO DS", muted, op, MenuAlign::Start, 0, 2, true);
            const int w = g.U(pwu - 60);
            const int backW = g.IconW(MenuIcon::Back), backH = g.IconH(MenuIcon::Back);
            auto title = [&](int page, float x, float o)
            {
                int bx = g.U(x);
                if (page != 0)
                {
                    L.Icon(MenuIcon::Back, g.F(g.U(x) - g.U(3)), g.F(g.U(143 - 10.5f) - backH / 2), muted, o);
                    bx += backW + g.U(8);
                }
                L.Text(MenuFont::Title, g.F(bx), g.F(g.U(143)), page == 0 ? kTitle : kPageName[page], ink, o,
                       MenuAlign::Start, g.F(w));
            };
            if (k < 1 && From != Page)
            {
                if (op * (1 - k) > 0)
                    title(From, 30 - Dir * 40 * k, op * (1 - k));
                title(Page, 30 + Dir * 40 * (1 - k), op * k);
            }
            else
                title(Page, 30, op);
            L.Fill(g.F(g.U(30)), g.F(g.U(162)), g.F(g.U(pwu - 60)), g.F(1), muted, op * 50 / 256);
        }
        // the rows: the page, and while it changes the one it came from
        auto rows = [&](int page, float dx, float o, bool wash)
        {
            int n;
            const Row* ln = RowsOf(page, n);
            const int nv = L.Units().RowsInView(), sel = page == 0 ? Sel : SelSub;
            const float rx = 18 + dx, rw = pwu - 36, top = page == Page ? Top : 0;
            const int first = (int)top, xi = g.U(rx), wi = g.U(rw), ph = g.U(MenuStyle::RowPitch);
            if (o <= 0)
                return;
            if (wash)
            {
                // the accent wash fading out to the right, and its bar
                const int yy = g.U(MenuStyle::RowY0 + Hy);
                const int w86 = wi * 860 / 1000;
                L.FillFade(g.F(xi), g.F(yy), g.F(w86), g.F(ph - g.U(2)), accent, o * 41 / 256, o * 6 / 256);
                L.FillFade(g.F(xi + w86), g.F(yy), g.F(wi - w86), g.F(ph - g.U(2)), accent, o * 6 / 256, 0);
                L.Fill(g.F(xi), g.F(yy + g.U(9)), g.F(std::max(g.U(2.5f), 2)), g.F(ph - g.U(20)), accent, o);
            }
            const int chevW = g.IconW(MenuIcon::Chev), chevH = g.IconH(MenuIcon::Chev);
            const int backW = g.IconW(MenuIcon::Back), backH = g.IconH(MenuIcon::Back);
            for (int i = first; i < n && i <= first + nv; i++)
            {
                const float ry = MenuStyle::RowY0 + (i - top) * MenuStyle::RowPitch;
                if (ry < MenuStyle::RowY0 - MenuStyle::RowPitch * 0.5f ||
                    ry > MenuStyle::RowY0 + (nv - 0.5f) * MenuStyle::RowPitch)
                    continue;
                float rdx = 0, rop = o;
                if (!Closing && ShowTime < 0.6f && page == Page)
                {
                    // the opening: the rows arrive one after another
                    const float ee = MenuAnim::Ease((ShowTime - 0.035f * (i - first)) / 0.2f);
                    rdx = (1 - ee) * 26;
                    rop = o * ee;
                    if (rop <= 0)
                        continue;
                }
                const bool f = i == sel;
                const int yy = g.U(ry);
                int lx = g.U(rx + rdx) + g.U(14);
                if (ln[i].Icon != MenuIcon::Count && page == 0)
                {
                    const int ih = g.IconH(ln[i].Icon);
                    L.Icon(ln[i].Icon, g.F(lx), g.F(yy + (ph - ih) / 2), f ? accent : muted, rop);
                    lx += g.IconW(ln[i].Icon) + g.U(14);
                }
                int vx = g.U(rx + rw + rdx) - g.U(14);
                const char* v = ln[i].Kind == RLink ? nullptr : ln[i].Value;
                const bool arrows = f && v && (ln[i].Kind == RValue || ln[i].Kind == RSlot);
                std::string vs = v ? v : "";
                int room = ln[i].Kind == RLink ? chevW + g.U(16) : g.U(40);
                if (v)
                {
                    vs = L.Fit(MenuFont::Value, v, g.F(g.U(rw) * 55 / 100 - (arrows ? 2 * chevW + g.U(12) : 0)));
                    room = g.TextW(MenuFont::Value, vs.c_str()) + g.U(28) + (arrows ? 2 * chevW + g.U(12) : 0);
                }
                L.Text(f ? MenuFont::RowFocus : MenuFont::Row, g.F(lx), g.F(yy + (int)(ph * 0.63f)), ln[i].Label,
                       f ? ink : muted, rop, MenuAlign::Start, g.F(g.U(rx + rw) - lx - room));
                if (ln[i].Kind == RLink)
                    L.Icon(MenuIcon::Chev, g.F(vx - chevW), g.F(yy + (ph - chevH) / 2), f ? ink : muted, rop);
                else if (v)
                {
                    if (arrows)
                    {
                        L.Icon(MenuIcon::Chev, g.F(vx - chevW), g.F(yy + (ph - chevH) / 2), ink, rop);
                        vx -= chevW + g.U(6);
                    }
                    const int w = g.TextW(MenuFont::Value, vs.c_str());
                    L.Text(MenuFont::Value, g.F(vx), g.F(yy + (int)(ph * 0.61f)), vs.c_str(), f ? ink : muted, rop,
                           MenuAlign::End);
                    if (arrows)
                        L.Icon(MenuIcon::Back, g.F(vx - w - g.U(6) - backW), g.F(yy + (ph - backH) / 2), ink, rop);
                    const size_t len = vs.size();
                    if (len >= 2 && vs[len - 1] == '%' && vs[0] >= '0' && vs[0] <= '9')
                    {
                        // a level: its bar
                        const int pct = std::min(100, atoi(vs.c_str()));
                        const int bw = g.U(64), bh = std::max(g.U(2.5f), 2);
                        const int bx = vx - w - g.U(f ? 32 : 14) - bw;
                        L.Fill(g.F(bx), g.F(yy + ph / 2), g.F(bw), g.F(bh), muted, rop * 70 / 256);
                        L.Fill(g.F(bx), g.F(yy + ph / 2), g.F(bw * pct / 100), g.F(bh), f ? accent : muted, rop);
                    }
                }
                if (i + 1 < n)
                    L.Fill(g.F(g.U(rx + rdx) + g.U(14)), g.F(yy + ph - 1), g.F(wi - g.U(14)), g.F(1), muted,
                           rop * 36 / 256);
            }
            if (first > 0)
                L.Disc(g.F(g.U(rx + rw) - g.U(6)), MenuStyle::RowY0 - 9, 2.3f, muted, o * 3 / 4);
            if (first + nv < n)
                L.Disc(g.F(g.U(rx + rw) - g.U(6)), MenuStyle::RowY0 + nv * MenuStyle::RowPitch + 6, 2.3f, muted,
                       o * 3 / 4);
        };
        {
            const float k = MenuAnim::Smooth(PageT);
            if (k < 1 && From != Page)
            {
                rows(From, MenuAnim::SlideOut(k, Dir, 56), op * (1 - k), false);
                rows(Page, MenuAnim::SlideIn(k, Dir, 56), op * k, true);
            }
            else
                rows(Page, 0, op, true);
        }
        L.NoClip();
        L.Translate(0);
    }

    // the bottom panel: the game dimmed, the slots, the dark band along the
    // bottom, a toast, the hints
    {
        const Grid b {B};
        B.Dim(MenuStyle::BottomDim * e);
        const float W = B.Units().W, Hb = B.Units().H;
        if (Sel == 1 || Sel == 2)
        {
            // three slots, the first with what was frozen, centred above the band
            const float room = Hb * (1.0f - MenuStyle::ScrimFrac);
            const float th = std::min(150.0f, (room - 120.0f) * 0.5f), tw = th * 4.0f / 3.0f, gap = 24;
            const float x0 = (W - (3 * tw + 2 * gap)) * 0.5f, y0 = (room - th * 2) * 0.5f + 20.0f;
            for (int s = 0; s < 3; s++)
            {
                const float x = x0 + s * (tw + gap);
                char label[16];
                snprintf(label, sizeof(label), "Slot %d", s);
                B.Text(MenuFont::Value, x, y0 - 14, label, s == 0 ? ink : muted, e);
                if (Thumbs[s] != NoImage)
                    B.Image(Thumbs[s], x, y0, tw, th * 2, e);
                else
                {
                    B.Fill(x, y0, tw, th * 2, 0x0A1C40, 0.6f * e);
                    B.Text(MenuFont::Info, x + tw / 2, y0 + th, "Empty", muted, e, MenuAlign::Middle);
                }
                B.Frame(x, y0, tw, th * 2, 1.5f, s == 0 ? accent : muted, (s == 0 ? 1.0f : 0.4f) * e);
            }
        }
        B.Scrim(MenuStyle::ScrimFrac, MenuStyle::ScrimAlpha * e);
        if (ToastT < 2.2f)
        {
            // a note: up and in, then out
            const float in = MenuAnim::Ease(ToastT / 0.18f), out = ToastT > 1.9f ? 1 - (ToastT - 1.9f) / 0.3f : 1;
            const float o = e * in * std::max(out, 0.0f);
            const char* msg = "State saved";
            const int tw = b.TextW(MenuFont::Info, msg), ty = b.U(Hb - 82) + (int)((1 - in) * b.U(10));
            if (o > 0)
            {
                B.Pill(b.F(b.U(30)), b.F(ty), b.F(tw + b.U(36)), b.F(b.U(34)), accent, o * 46 / 256);
                B.Disc(b.F(b.U(30) + b.U(17)), b.F(ty + b.U(17)), 3, accent, o);
                B.Text(MenuFont::Info, b.F(b.U(30) + b.U(28)), b.F(ty + b.U(22)), msg, ink, o);
            }
        }
        // the hints
        {
            const char* codes[2] = {"A", "B"};
            const char* labels[2] = {"Select", Page == 0 ? "Resume" : "Back"};
            int xx = b.U(30);
            const int cy = b.U(Hb - 27), rad = b.U(8.3f), ringH = b.IconH(MenuIcon::HintRing);
            for (int i = 0; i < 2; i++)
            {
                B.Icon(MenuIcon::HintRing, b.F(xx), b.F(cy - ringH / 2), muted, e);
                B.Text(MenuFont::HintKey, b.F(xx + rad), b.F(b.U(Hb - 22.9f)), codes[i], ink, e, MenuAlign::Middle);
                xx += 2 * rad + b.U(8);
                xx += b.U(B.Text(MenuFont::Hint, b.F(xx), b.F(b.U(Hb - 22)), labels[i], muted, e)) + b.U(16);
            }
        }
    }
}

}
