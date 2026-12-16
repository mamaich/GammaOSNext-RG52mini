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

#include "BiosScreen.h"
#include "MenuLang.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pthread.h>

#include <algorithm>
#include <cmath>
#include <thread>
#include <vector>

#include "DrmScanout.h"
#include "GPU_Vulkan.h"
#include "Input.h"
#include "MenuGfx.h"
#include "VkPresent.h"

#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace MelonNano
{
namespace BiosScreen
{

// (the screens' words in the system's language, MenuLang.h)
using MenuLang::T;
using MenuLang::F;

namespace
{

constexpr int64_t kFrameUs = 33333;             // about 30 frames a second
constexpr int64_t kShotAfterUs = 1000000;       // MELONDS_NANO_BIOS_SHOT: a second in
constexpr int64_t kNoteUs = 3500000;            // "Still missing" stays this long
constexpr int64_t kReadyHoldUs = 700000;        // "Found everything" before the game starts

void Note(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Note(const char* fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", line);
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_INFO, "melonds-nano", line);
#endif
}

void SleepUntil(int64_t us)
{
    const int64_t now = NowUs();
    if (us <= now)
        return;
    timespec ts;
    ts.tv_sec = (us - now) / 1000000;
    ts.tv_nsec = ((us - now) % 1000000) * 1000;
    nanosleep(&ts, nullptr);
}

std::string FileOnly(const std::string& path)
{
    const size_t s = path.find_last_of('/');
    return s == std::string::npos ? path : path.substr(s + 1);
}

struct Look
{
    std::string Title;
    int Colour = 0;
    std::vector<Dsi::Need> Needs;
    std::string Status;         // under the folder: what the last check found
    bool Ready = false;
};

constexpr float kRingSize = 16.6f * 1.4f;

// a button hint as the menu draws them: the letter in a ring, then what it does;
// returns where the next one starts and the box it covers (for a touch)
float Hint(MenuDrawList& L, float x, float baseline, const char* key, const char* what, float box[4])
{
    using namespace MenuStyle;
    const float ring = kRingSize;
    L.IconCentred(MenuIcon::HintRing, x + ring * 0.5f, baseline - 6.0f, Muted, 1.0f);
    L.Text(MenuFont::HintKey, x + ring * 0.5f, baseline - 2.0f, key, Ink, 1.0f, MenuAlign::Middle);
    const float lw = L.Text(MenuFont::Value, x + ring + 10.0f, baseline, T(what), Ink, 1.0f);
    box[0] = x - 12.0f;
    box[1] = baseline - 34.0f;
    box[2] = ring + 10.0f + lw + 24.0f;
    box[3] = 48.0f;
    return x + ring + 10.0f + lw + 40.0f;
}

// the width Hint() takes
float HintW(const MenuDrawList& L, const char* what)
{
    return kRingSize + 10.0f + L.TextW(MenuFont::Value, T(what)) + 40.0f;
}

struct Boxes
{
    float Check[4] {}, Home[4] {};
    float W = 1, H = 1;
};

void Draw(MenuGfx& gfx, const Look& k, Boxes& boxes)
{
    using namespace MenuStyle;
    MenuDrawList& top = gfx.List(MenuPanel::Top);
    MenuDrawList& bottom = gfx.List(MenuPanel::Bottom);
    top.Clear();
    bottom.Clear();
    const uint32_t accent = Accent(k.Colour);

    // the top panel: what the game needs, file by file
    const MenuUnits& u = top.Units();
    top.Fill(0.0f, 0.0f, u.W, u.H, 0x000000, 1.0f);
    top.FillFadeDown(0.0f, 0.0f, u.W, u.H * 0.6f, Recolour(0x10284A, k.Colour), 0.9f, 0.0f);
    top.Icon(MenuIcon::Gamma, 30.0f, 28.0f, Ink, 1.0f);
    const float bw = top.Text(MenuFont::Brand, 61.0f, 47.0f, "GammaOS", Ink, 1.0f);
    top.Text(MenuFont::Sub, 61.0f + bw + 7.0f, 47.0f, "melonDS", Muted, 1.0f);
    const float cx = u.W * 0.5f, textW = u.W - 96.0f;
    float y = u.H * 0.2f;
    top.Text(MenuFont::Title, cx, y, k.Title.c_str(), Ink, 1.0f, MenuAlign::Middle, textW);
    top.Text(MenuFont::Info, cx, y + 36.0f,
             T(k.Ready ? "Found everything, starting the game" : "This DSi game needs files from your own DSi"),
             Muted, 1.0f, MenuAlign::Middle, textW);
    const float left = std::max(48.0f, cx - 330.0f), right = std::min(u.W - 48.0f, cx + 330.0f);
    y += 100.0f;
    for (const Dsi::Need& n : k.Needs)
    {
        const bool found = !n.Found.empty();
        top.Text(MenuFont::Row, left, y, T(n.What), Ink, 1.0f, MenuAlign::Start, (right - left) * 0.6f);
        const char* state = T(found ? "Found" : (n.Required ? "Missing" : "Not needed"));
        top.Text(MenuFont::RowFocus, right, y, state, found ? accent : (n.Required ? Ink : Muted), 1.0f, MenuAlign::End);
        const std::string sub = found ? FileOnly(n.Found) : n.Names;
        top.Text(MenuFont::Info, left, y + 26.0f, sub.c_str(), Muted, 0.85f, MenuAlign::Start, right - left);
        top.Fill(left, y + 40.0f, right - left, 1.0f, Muted, 0.18f);
        y += 72.0f;
    }

    // the bottom panel: where they go, and the two actions
    const MenuUnits& b = bottom.Units();
    bottom.Fill(0.0f, 0.0f, b.W, b.H, 0x000000, 1.0f);
    bottom.FillFadeDown(0.0f, 0.0f, b.W, b.H * 0.5f, Recolour(0x10284A, k.Colour), 0.6f, 0.0f);
    const float bx = b.W * 0.5f, bTextW = b.W - 64.0f;
    const float by = b.H * 0.22f;
    bottom.Text(MenuFont::Info, bx, by, T("Copy them into this folder"), Muted, 1.0f, MenuAlign::Middle, bTextW);
    bottom.Text(MenuFont::Title, bx, by + 50.0f, T(Dsi::BiosDirShown()), Ink, 1.0f, MenuAlign::Middle, bTextW);
    bottom.Text(MenuFont::Info, bx, by + 92.0f, T("Any file names work: each file is recognised by what is in it"), Muted, 0.9f,
                MenuAlign::Middle, bTextW);
    if (!k.Status.empty())
    {
        const float tw = std::min(bottom.TextW(MenuFont::Info, k.Status.c_str()), bTextW - 40.0f);
        bottom.Pill(bx - tw * 0.5f - 18.0f, by + 140.0f, tw + 36.0f, 34.0f, accent, 0.18f);
        bottom.Text(MenuFont::Info, bx, by + 162.0f, k.Status.c_str(), Ink, 1.0f, MenuAlign::Middle, bTextW - 40.0f);
    }
    // the hints, centred together
    const float hy = b.H - 70.0f;
    const float w1 = HintW(bottom, "Check again"), w2 = HintW(bottom, "Back to the home");
    const float x0 = bx - (w1 + w2 - 40.0f) * 0.5f;
    const float x1 = Hint(bottom, x0, hy, "A", "Check again", boxes.Check);
    Hint(bottom, x1, hy, "B", "Back to the home", boxes.Home);
    boxes.W = b.W;
    boxes.H = b.H;
}

// the copy of the NAND (Prepare)
void DrawCopy(MenuGfx& gfx, const std::string& title, int colour, uint64_t done, uint64_t total, float bar)
{
    using namespace MenuStyle;
    MenuDrawList& top = gfx.List(MenuPanel::Top);
    MenuDrawList& bottom = gfx.List(MenuPanel::Bottom);
    top.Clear();
    bottom.Clear();
    const MenuUnits& u = top.Units();
    top.Fill(0.0f, 0.0f, u.W, u.H, 0x000000, 1.0f);
    top.FillFadeDown(0.0f, 0.0f, u.W, u.H * 0.6f, Recolour(0x10284A, colour), 0.9f, 0.0f);
    top.Icon(MenuIcon::Gamma, 30.0f, 28.0f, Ink, 1.0f);
    const float bw = top.Text(MenuFont::Brand, 61.0f, 47.0f, "GammaOS", Ink, 1.0f);
    top.Text(MenuFont::Sub, 61.0f + bw + 7.0f, 47.0f, "melonDS", Muted, 1.0f);
    const float cx = u.W * 0.5f, textW = u.W - 96.0f, y = u.H * 0.42f;
    top.Text(MenuFont::Title, cx, y, title.c_str(), Ink, 1.0f, MenuAlign::Middle, textW);
    top.Text(MenuFont::Info, cx, y + 36.0f, T("Setting up DSi mode for its first start"), Muted, 1.0f, MenuAlign::Middle, textW);
    const float barW = std::min(u.W * 0.62f, 560.0f), barH = 6.0f, bx = cx - barW * 0.5f, by = y + 64.0f;
    top.Pill(bx, by, barW, barH, Muted, 0.22f);
    if (bar > 0.0f)
        top.Pill(bx, by, std::max(barH, barW * std::min(bar, 1.0f)), barH, Accent(colour), 1.0f);
    if (total)
    {
        const std::string mb = F("%.0f of %.0f MB", (double)done / 1048576.0, (double)total / 1048576.0);
        top.Text(MenuFont::Value, bx, by + 32.0f, mb.c_str(), Muted, 1.0f, MenuAlign::Start);
    }
    const MenuUnits& b = bottom.Units();
    bottom.Fill(0.0f, 0.0f, b.W, b.H, 0x000000, 1.0f);
    bottom.Text(MenuFont::Info, b.W * 0.5f, b.H * 0.45f, T("Copying your DSi NAND: the game's saves go in this copy"), Muted, 1.0f,
                MenuAlign::Middle, b.W - 64.0f);
    bottom.Text(MenuFont::Info, b.W * 0.5f, b.H * 0.45f + 30.0f, T("Your own NAND file is not changed"), Muted, 1.0f,
                MenuAlign::Middle, b.W - 64.0f);
}

// the launch through the system menu (Starting)
void DrawStarting(MenuGfx& gfx, const std::string& title, int colour, float spin)
{
    using namespace MenuStyle;
    MenuDrawList& top = gfx.List(MenuPanel::Top);
    MenuDrawList& bottom = gfx.List(MenuPanel::Bottom);
    top.Clear();
    bottom.Clear();
    const MenuUnits& u = top.Units();
    top.Fill(0.0f, 0.0f, u.W, u.H, 0x000000, 1.0f);
    top.FillFadeDown(0.0f, 0.0f, u.W, u.H * 0.6f, Recolour(0x10284A, colour), 0.9f, 0.0f);
    top.Icon(MenuIcon::Gamma, 30.0f, 28.0f, Ink, 1.0f);
    const float bw = top.Text(MenuFont::Brand, 61.0f, 47.0f, "GammaOS", Ink, 1.0f);
    top.Text(MenuFont::Sub, 61.0f + bw + 7.0f, 47.0f, "melonDS", Muted, 1.0f);
    const float cx = u.W * 0.5f, textW = u.W - 96.0f, y = u.H * 0.42f;
    top.Text(MenuFont::Title, cx, y, title.c_str(), Ink, 1.0f, MenuAlign::Middle, textW);
    top.Text(MenuFont::Info, cx, y + 36.0f, T("Starting the game"), Muted, 1.0f, MenuAlign::Middle, textW);
    // a short bar sweeping under it while the console starts the title
    const float barW = std::min(u.W * 0.62f, 560.0f), barH = 6.0f, bx = cx - barW * 0.5f, by = y + 64.0f;
    top.Pill(bx, by, barW, barH, Muted, 0.22f);
    const float seg = barW * 0.25f, pos = (barW - seg) * (0.5f - 0.5f * std::cos(spin));
    top.Pill(bx + pos, by, seg, barH, Accent(colour), 1.0f);
    const MenuUnits& b = bottom.Units();
    bottom.Fill(0.0f, 0.0f, b.W, b.H, 0x000000, 1.0f);
    bottom.Text(MenuFont::Info, b.W * 0.5f, b.H * 0.5f, T("Through the DSi's own menu, so the game finds its saves"), Muted, 1.0f,
                MenuAlign::Middle, b.W - 64.0f);
}

bool Inside(const float box[4], float x, float y)
{
    return x >= box[0] && x <= box[0] + box[2] && y >= box[1] && y <= box[1] + box[3];
}

}

bool Prepare(const UnpackScreen::Panels& p, const std::string& title, const std::string& dump,
             const std::atomic<bool>& stop, std::string* why)
{
    std::atomic<uint64_t> done {0}, total {0};
    std::atomic<bool> finished {false};
    std::string result, problem;
    // the copy: not real time, the screen and the system come first
    std::thread worker([&]()
    {
        pthread_setname_np(pthread_self(), "mn-nandcopy");
        result = Dsi::WorkingNand(dump, &problem, &done, &total);
        finished.store(true, std::memory_order_release);
    });
    MenuGfx gfx;
    bool drawn = gfx.Init(*p.Ctx, *p.Drm, p.Swapped, "", p.MenuCacheDir);
    if (drawn)
    {
        p.Present->SetMenu(&gfx);
        gfx.Show();
        drawn = gfx.Shown();
        if (!drawn)
            p.Present->SetMenu(nullptr);
    }
    const char* shotEnv = getenv("MELONDS_NANO_BIOS_SHOT");
    bool shotAsked = !(shotEnv && shotEnv[0]);
    int shownSlot = -1, frame = 0;
    std::vector<FlipResult> flips;
    const int lastSlot = p.Present->NumSlots() - 1;
    float bar = 0.0f;
    const int64_t t0 = NowUs();
    int64_t last = t0;
    auto present = [&](int slot)
    {
        DrawCopy(gfx, title, p.Colour, done.load(std::memory_order_relaxed), total.load(std::memory_order_relaxed), bar);
        p.Present->Present(*p.Vk, slot, frame++, [drm = p.Drm, vp = p.Present, slot](int fence, const VkPresent::PresentTiming&)
        {
            FlipResult r;
            r.FrameStartUs = NowUs();
            drm->Queue(slot, vp->Buffer(slot), fence, r);
        });
        p.Present->WaitQueued(*p.Vk);
        p.Drm->WaitOutstanding(0);
        flips.clear();
        p.Drm->TakeResults(flips);
        for (const FlipResult& r : flips)
            if (r.Ok)
                shownSlot = r.Slot;
    };
    while (!finished.load(std::memory_order_acquire))
    {
        const int64_t now = NowUs();
        if (!drawn)
        {
            SleepUntil(now + 100000);
            continue;
        }
        const uint64_t tot = total.load(std::memory_order_relaxed);
        const float share = tot ? (float)((double)done.load(std::memory_order_relaxed) / (double)tot) : 0.0f;
        bar = MenuAnim::Follow(bar, share, std::min((float)(now - last) / 1e6f, MenuAnim::MaxDt), 0.001f, 10.0f);
        last = now;
        if (!shotAsked && now - t0 >= kShotAfterUs)
        {
            gfx.RequestShot(std::string(shotEnv) + "_copy");
            shotAsked = true;
        }
        present(shownSlot == lastSlot ? lastSlot - 1 : lastSlot);
        SleepUntil(now + kFrameUs);
    }
    worker.join();
    (void)stop;
    if (drawn)
    {
        for (int i = 0; i < 60 && gfx.ShotPending(); i++)
        {
            present(shownSlot == lastSlot ? lastSlot - 1 : lastSlot);
            SleepUntil(NowUs() + kFrameUs);
        }
        if (frame && shownSlot != lastSlot)
            present(lastSlot);
        gfx.Hide();
        p.Present->SetMenu(nullptr);
        gfx.Shutdown(&p.Vk->GetScheduler());
    }
    Note("dsi: the NAND copy screen was up %.1f s", (double)(NowUs() - t0) / 1e6);
    if (result.empty())
        *why = problem;
    return !result.empty();
}

bool Starting(const UnpackScreen::Panels& p, const std::string& title, const std::function<int()>& step,
              const std::atomic<bool>& stop)
{
    MenuGfx gfx;
    bool drawn = gfx.Init(*p.Ctx, *p.Drm, p.Swapped, "", p.MenuCacheDir);
    if (drawn)
    {
        p.Present->SetMenu(&gfx);
        gfx.Show();
        drawn = gfx.Shown();
        if (!drawn)
            p.Present->SetMenu(nullptr);
    }
    const char* shotEnv = getenv("MELONDS_NANO_BIOS_SHOT");
    bool shotAsked = !(shotEnv && shotEnv[0]);
    int shownSlot = -1, frame = 0;
    std::vector<FlipResult> flips;
    const int lastSlot = p.Present->NumSlots() - 1;
    float spin = 0.0f;
    auto present = [&](int slot)
    {
        DrawStarting(gfx, title, p.Colour, spin);
        p.Present->Present(*p.Vk, slot, frame++, [drm = p.Drm, vp = p.Present, slot](int fence, const VkPresent::PresentTiming&)
        {
            FlipResult r;
            r.FrameStartUs = NowUs();
            drm->Queue(slot, vp->Buffer(slot), fence, r);
        });
        p.Present->WaitQueued(*p.Vk);
        p.Drm->WaitOutstanding(0);
        flips.clear();
        p.Drm->TakeResults(flips);
        for (const FlipResult& r : flips)
            if (r.Ok)
                shownSlot = r.Slot;
    };
    const int64_t t0 = NowUs();
    int64_t last = t0;
    int result = 0;
    while (!stop.load(std::memory_order_relaxed))
    {
        // the console's frames for a while, then the screen once (about 30 times a second)
        result = step();
        if (result != 0)
            break;
        const int64_t now = NowUs();
        spin += (float)(now - last) / 1e6f * 3.0f;
        last = now;
        if (drawn)
        {
            if (!shotAsked && now - t0 >= 500000)
            {
                gfx.RequestShot(std::string(shotEnv) + "_starting");
                shotAsked = true;
            }
            present(shownSlot == lastSlot ? lastSlot - 1 : lastSlot);
        }
    }
    if (drawn)
    {
        for (int i = 0; i < 60 && gfx.ShotPending(); i++)
            present(shownSlot == lastSlot ? lastSlot - 1 : lastSlot);
        gfx.Hide();
        p.Present->SetMenu(nullptr);
        gfx.Shutdown(&p.Vk->GetScheduler());
    }
    Note("dsi: the starting screen was up %.1f s", (double)(NowUs() - t0) / 1e6);
    return result > 0;
}

Outcome Run(const UnpackScreen::Panels& p, const Dsi::Title& t, const std::string& title, Dsi::Files& files,
            const std::string& problem, const std::atomic<bool>& stop)
{
    Dsi::MakeBiosDir();
    Look look;
    look.Title = title;
    look.Colour = p.Colour;
    look.Needs = Dsi::DsiNeeds(files, t);
    look.Status = problem;
    Note("dsi: the missing files screen is up: %s needs %s in %s (%s)", title.c_str(), Dsi::MissingList(files, t).c_str(),
         Dsi::BiosDir().c_str(), Dsi::BiosDirShown().c_str());

    MenuGfx gfx;
    bool drawn = gfx.Init(*p.Ctx, *p.Drm, p.Swapped, "", p.MenuCacheDir);
    if (drawn)
    {
        p.Present->SetMenu(&gfx);
        gfx.Show();
        drawn = gfx.Shown();
        if (!drawn)
            p.Present->SetMenu(nullptr);
    }
    if (!drawn)
    {
        // nothing to show it with: the log says what is missing, the game does not start
        Note("dsi: the missing files screen cannot be drawn");
        return Outcome::Home;
    }

    // an input thread of its own, the menu's way: every press is the screen's
    InputThread input;
    {
        const DrmPanel& bp = p.Drm->Panel(p.Swapped ? p.Drm->TopPanel() : p.Drm->BottomPanel());
        const DrmPanel& up = p.Drm->Panel(p.Swapped ? p.Drm->BottomPanel() : p.Drm->TopPanel());
        input.SetUpperPanel(up.QuarterTurn() ? up.Height : up.Width, up.QuarterTurn() ? up.Width : up.Height);
        input.Start(bp.Width, bp.Height, bp.MountDeg, false, !p.Swapped);
        input.SetMenuOpen(true);
    }
    const char* shotEnv = getenv("MELONDS_NANO_BIOS_SHOT");
    bool shotAsked = !(shotEnv && shotEnv[0]);

    int shownSlot = -1, frame = 0;
    std::vector<FlipResult> flips;
    const int lastSlot = p.Present->NumSlots() - 1;
    Boxes boxes;
    auto present = [&](int slot)
    {
        Draw(gfx, look, boxes);
        p.Present->Present(*p.Vk, slot, frame++, [drm = p.Drm, vp = p.Present, slot](int fence, const VkPresent::PresentTiming&)
        {
            FlipResult r;
            r.FrameStartUs = NowUs();
            drm->Queue(slot, vp->Buffer(slot), fence, r);
        });
        p.Present->WaitQueued(*p.Vk);
        p.Drm->WaitOutstanding(0);
        flips.clear();
        p.Drm->TakeResults(flips);
        for (const FlipResult& r : flips)
            if (r.Ok)
                shownSlot = r.Slot;
    };

    Outcome out = Outcome::Home;
    const int64_t t0 = NowUs();
    int64_t noteUntil = 0, readyAt = 0;
    std::vector<InputHook> hooks;
    for (;;)
    {
        const int64_t now = NowUs();
        if (stop.load(std::memory_order_relaxed))
        {
            out = Outcome::Stopped;
            break;
        }
        if (readyAt && now - readyAt >= kReadyHoldUs)
        {
            out = Outcome::Ready;
            break;
        }
        bool check = false, home = false;
        const InputSample s = input.Sample();
        if (!readyAt)
        {
            check = (s.Held & kKeyA) != 0;
            home = (s.Held & kKeyB) != 0 || s.Exit || s.MenuToggle;
            if (s.MenuTouchTapped && boxes.W > 0)
            {
                const float x = s.MenuTouchX * boxes.W, y = s.MenuTouchY * boxes.H;
                check = check || Inside(boxes.Check, x, y);
                home = home || Inside(boxes.Home, x, y);
            }
        }
        hooks.clear();
        input.TakeHooks(hooks);
        for (const InputHook& h : hooks)
        {
            if (h.Name == "menu_nav" && h.Value == "accept")
                check = true;
            else if (h.Name == "menu_nav" && h.Value == "cancel")
                home = true;
            else if (h.Name == "shot" && !h.Value.empty() && h.Value != "0")
                gfx.RequestShot(h.Value == "1" ? "/data/local/tmp/melonds_bios" : h.Value);
        }
        if (home && !readyAt)
        {
            Note("dsi: the missing files screen: back to the home");
            out = Outcome::Home;
            break;
        }
        if (check && !readyAt)
        {
            files = Dsi::Scan(Dsi::BiosDir());
            look.Needs = Dsi::DsiNeeds(files, t);
            if (Dsi::DsiReady(files, t))
            {
                look.Ready = true;
                look.Status = T("Found everything");
                readyAt = now;
                Note("dsi: Check again: every file is there now");
            }
            else
            {
                look.Status = F("Still missing: %s", Dsi::MissingList(files, t).c_str());
                noteUntil = now + kNoteUs;
                Note("dsi: Check again: %s", look.Status.c_str());
            }
        }
        if (noteUntil && now > noteUntil && !readyAt)
        {
            look.Status.clear();
            noteUntil = 0;
        }
        if (!shotAsked && now - t0 >= kShotAfterUs)
        {
            gfx.RequestShot(shotEnv);
            shotAsked = true;
        }
        present(shownSlot == lastSlot ? lastSlot - 1 : lastSlot);
        SleepUntil(now + kFrameUs);
    }
    // a capture still on its way lands first
    for (int i = 0; i < 60 && gfx.ShotPending(); i++)
    {
        present(shownSlot == lastSlot ? lastSlot - 1 : lastSlot);
        SleepUntil(NowUs() + kFrameUs);
    }
    input.Stop();
    if (frame && shownSlot != lastSlot)
        present(lastSlot);
    gfx.Hide();
    p.Present->SetMenu(nullptr);
    gfx.Shutdown(&p.Vk->GetScheduler());
    Note("dsi: the missing files screen was up %.1f s", (double)(NowUs() - t0) / 1e6);
    return out;
}

}
}
