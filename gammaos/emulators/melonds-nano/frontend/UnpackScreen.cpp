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

#include "UnpackScreen.h"
#include "MenuLang.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include <algorithm>
#include <thread>
#include <vector>

#include "DrmScanout.h"
#include "GPU_Vulkan.h"
#include "MenuGfx.h"
#include "Settings.h"
#include "UserDirs.h"
#include "VkPresent.h"

namespace MelonNano
{
namespace UnpackScreen
{

namespace
{

constexpr int64_t kFrameUs = 33333;             // about 30 frames a second
constexpr int64_t kFailureUs = 4000000;         // a failure stays up this long
constexpr int64_t kShotAfterUs = 1000000;       // MELONDS_NANO_UNPACK_SHOT: a second in
constexpr int64_t kShotWaitUs = 2000000;        // and at most this long for it to be written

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

std::string Megabytes(uint64_t bytes)
{
    char s[32];
    snprintf(s, sizeof(s), "%.0f", (double)bytes / (1024.0 * 1024.0));
    return s;
}

// "About 12 s left", "About 2 min left"
std::string TimeLeft(double seconds)
{
    if (seconds < 90.0)
        return MenuLang::F("About %d s left", std::max(1, (int)(seconds + 0.5)));
    return MenuLang::F("About %d min left", (int)(seconds / 60.0 + 0.5));
}

struct Look
{
    std::string Title;
    int Colour = 0;
    // the unpack
    uint64_t Done = 0, Total = 0;
    float Bar = 0;              // the bar as drawn, following the real share
    std::string Left;           // the time left ("" until it can be told)
    // or how it failed
    const RomArchive::Result* Failure = nullptr;
    int SecondsToGo = 0;
};

void Draw(MenuGfx& gfx, const Look& k)
{
    using namespace MenuStyle;
    MenuDrawList& top = gfx.List(MenuPanel::Top);
    MenuDrawList& bottom = gfx.List(MenuPanel::Bottom);
    top.Clear();
    bottom.Clear();
    const uint32_t accent = Accent(k.Colour);

    // the top panel: black, a little of the menu's tint falling from the top, the brand
    const MenuUnits& u = top.Units();
    const float cx = u.W * 0.5f, textW = u.W - 96.0f;
    top.Fill(0.0f, 0.0f, u.W, u.H, 0x000000, 1.0f);
    top.FillFadeDown(0.0f, 0.0f, u.W, u.H * 0.6f, Recolour(0x10284A, k.Colour), 0.9f, 0.0f);
    top.Icon(MenuIcon::Gamma, 30.0f, 28.0f, Ink, 1.0f);
    const float bw = top.Text(MenuFont::Brand, 61.0f, 47.0f, "GammaOS", Ink, 1.0f);
    top.Text(MenuFont::Sub, 61.0f + bw + 7.0f, 47.0f, "melonDS", Muted, 1.0f);
    const float y = u.H * 0.42f;

    const MenuUnits& b = bottom.Units();
    bottom.Fill(0.0f, 0.0f, b.W, b.H, 0x000000, 1.0f);

    if (k.Failure)
    {
        top.Text(MenuFont::Title, cx, y, MenuLang::T(RomArchive::Headline(k.Failure->Code)), Ink, 1.0f, MenuAlign::Middle, textW);
        top.Text(MenuFont::Info, cx, y + 40.0f, k.Title.c_str(), Muted, 1.0f, MenuAlign::Middle, textW);
        top.Text(MenuFont::Info, cx, y + 66.0f, k.Failure->Detail.c_str(), Muted, 0.8f, MenuAlign::Middle, textW);
        const std::string back = MenuLang::F("Back to the home in %d s", std::max(1, k.SecondsToGo));
        bottom.Text(MenuFont::Info, b.W * 0.5f, b.H * 0.5f, back.c_str(), Muted, 1.0f, MenuAlign::Middle, b.W - 64.0f);
        return;
    }

    top.Text(MenuFont::Title, cx, y, k.Title.c_str(), Ink, 1.0f, MenuAlign::Middle, textW);
    top.Text(MenuFont::Info, cx, y + 36.0f, MenuLang::T(k.Total ? "Unpacking the game for its first start" : "Opening the archive"),
             Muted, 1.0f, MenuAlign::Middle, textW);
    // the bar, and under it the megabytes on the left and the time left on the right
    const float barW = std::min(u.W * 0.62f, 560.0f), barH = 6.0f;
    const float bx = cx - barW * 0.5f, by = y + 64.0f;
    top.Pill(bx, by, barW, barH, Muted, 0.22f);
    if (k.Bar > 0.0f)
        top.Pill(bx, by, std::max(barH, barW * std::min(k.Bar, 1.0f)), barH, accent, 1.0f);
    if (k.Total)
    {
        const std::string mb = MenuLang::F("%s of %s MB", Megabytes(k.Done).c_str(), Megabytes(k.Total).c_str());
        top.Text(MenuFont::Value, bx, by + 32.0f, mb.c_str(), Muted, 1.0f, MenuAlign::Start);
        if (!k.Left.empty())
            top.Text(MenuFont::Value, bx + barW, by + 32.0f, k.Left.c_str(), Muted, 1.0f, MenuAlign::End);
    }
    bottom.Text(MenuFont::Info, b.W * 0.5f, b.H * 0.5f, MenuLang::T("The unpacked game is kept, so the next start is quick"), Muted,
                0.9f, MenuAlign::Middle, b.W - 64.0f);
}

}

RomArchive::Result Run(const std::string& archive, const std::string& cacheDir, const std::string& title,
                       const Panels& p, const std::atomic<bool>& stop)
{
    RomArchive::Progress progress;
    RomArchive::Result result;
    std::atomic<bool> finished {false};
    // the unpack: not real time, the screen and the system come first
    std::thread worker([&]()
    {
        pthread_setname_np(pthread_self(), "mn-unpack");
        result = RomArchive::Unpack(archive, cacheDir, progress);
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
    if (!drawn)
        fprintf(stderr, "rom: the unpack screen cannot be drawn, unpacking without it\n");
    const char* shotPrefix = getenv("MELONDS_NANO_UNPACK_SHOT");
    const bool shots = shotPrefix && shotPrefix[0];
    // a capture a second in, and one of a failure (<prefix>_failed)
    bool shotAsked = !shots, failShotAsked = !shots;

    Look look;
    look.Title = title;
    look.Colour = p.Colour;
    int shownSlot = -1, frame = 0;
    std::vector<FlipResult> flips;
    // one frame into slot, shown at the next vblank; back once it is on the panels
    const int lastSlot = p.Present->NumSlots() - 1;
    auto present = [&](int slot)
    {
        Draw(gfx, look);
        p.Present->Present(*p.Vk, slot, frame++, [drm = p.Drm, vp = p.Present, slot](int fence, const VkPresent::PresentTiming&)
        {
            FlipResult t;
            t.FrameStartUs = NowUs();
            drm->Queue(slot, vp->Buffer(slot), fence, t);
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
    int64_t failedAt = 0, started = 0, last = t0, shotAt = 0;
    for (;;)
    {
        const int64_t now = NowUs();
        if (stop.load(std::memory_order_relaxed))
            progress.Cancel.store(true, std::memory_order_relaxed);
        if (finished.load(std::memory_order_acquire))
        {
            const bool show = drawn && !result.Ok() && result.Code != RomArchive::Status::Cancelled;
            if (show && !failedAt)
            {
                failedAt = now;
                look.Failure = &result;
            }
            if (show && !failShotAsked && !gfx.ShotPending())
            {
                // (drawn by the next frame)
                gfx.RequestShot(std::string(shotPrefix) + "_failed");
                failShotAsked = true;
                shotAt = now;
            }
            const bool shotBusy = shots && gfx.ShotPending() && now - shotAt < kShotWaitUs;
            const bool holding = show && now - failedAt < kFailureUs && !stop.load(std::memory_order_relaxed);
            if (!holding && !shotBusy && (shotAsked || look.Failure || !drawn))
                break;
            look.SecondsToGo = (int)((kFailureUs - (now - failedAt) + 999999) / 1000000);
        }
        if (!drawn)
        {
            SleepUntil(now + 100000);
            continue;
        }

        // the share done, and the time left once the rate has settled
        look.Total = progress.Total.load(std::memory_order_relaxed);
        look.Done = progress.Done.load(std::memory_order_relaxed);
        if (look.Total && !started)
            started = now;
        const float share = look.Total ? (float)((double)look.Done / (double)look.Total) : 0.0f;
        look.Bar = MenuAnim::Follow(look.Bar, share, std::min((float)(now - last) / 1e6f, MenuAnim::MaxDt), 0.001f, 10.0f);
        last = now;
        const double spent = (double)(now - started) / 1e6;
        if (started && spent > 1.5 && share > 0.03f && look.Done < look.Total)
            look.Left = TimeLeft(spent * (1.0 - share) / share);
        else if (look.Done >= look.Total)
            look.Left.clear();
        if (!shotAsked && !look.Failure && now - t0 >= kShotAfterUs)
        {
            gfx.RequestShot(shotPrefix);
            shotAsked = true;
            shotAt = now;
        }

        // the last two images only, the last one last (see UnpackScreen.h)
        present(shownSlot == lastSlot ? lastSlot - 1 : lastSlot);
        SleepUntil(now + kFrameUs);
    }
    worker.join();
    if (drawn)
    {
        if (frame && shownSlot != lastSlot)
            present(lastSlot);
        gfx.Hide();
        p.Present->SetMenu(nullptr);
        gfx.Shutdown(&p.Vk->GetScheduler());
        fprintf(stderr, "rom: the unpack screen was up %.1f s, %d frames\n", (double)(NowUs() - t0) / 1e6, frame);
    }
    return result;
}

namespace
{
std::string Waiting;            // the archive MapGame left for ParseGame
Panels Attached;
const std::atomic<bool>* StopFlag = nullptr;
}

melonDS::NDSCart::ROMBuffer MapGame(const std::string& path, melonDS::u32& len) noexcept
{
    len = 0;
    try
    {
        Waiting.clear();
        if (!RomArchive::IsArchive(path))
            return melonDS::NDSCart::MapROMFile(path, len);
        const std::string archive = UserDirs::BackingPath(path);
        const std::string cached = RomArchive::Cached(archive, RomArchive::CacheDir(UserDirs::PrivateRoot()));
        if (!cached.empty())
            return melonDS::NDSCart::MapROMFile(cached, len);
        // not unpacked yet: a stand-in until ParseGame(), when the panels are up
        Waiting = archive;
        static const melonDS::u8 kStandIn = 0;
        return melonDS::NDSCart::CopyToROMBuffer(&kStandIn, 1);
    }
    catch (...)
    {
        return nullptr;
    }
}

melonDS::NDSCart::ROMBuffer MapGameAgain(const std::string& path, melonDS::u32& len) noexcept
{
    len = 0;
    try
    {
        if (!RomArchive::IsArchive(path))
            return melonDS::NDSCart::MapROMFile(path, len, false);
        // (ParseGame unpacked it into the cache)
        const std::string archive = UserDirs::BackingPath(path);
        const std::string cached = RomArchive::Cached(archive, RomArchive::CacheDir(UserDirs::PrivateRoot()));
        if (cached.empty())
            return nullptr;
        return melonDS::NDSCart::MapROMFile(cached, len, false);
    }
    catch (...)
    {
        return nullptr;
    }
}

void Attach(melonDS::Vulkan::Context& ctx, DrmScanout& drm, VkPresent& present, melonDS::VKRenderer& vk,
            bool swapped, const std::atomic<bool>& stop) noexcept
{
    Attached.Ctx = &ctx;
    Attached.Drm = &drm;
    Attached.Present = &present;
    Attached.Vk = &vk;
    Attached.Swapped = swapped;
    StopFlag = &stop;
}

void StartOver() noexcept
{
    Attached = Panels();
    StopFlag = nullptr;
    Waiting.clear();
}

std::unique_ptr<melonDS::NDSCart::CartCommon> ParseGame(melonDS::NDSCart::ROMBuffer&& rom, melonDS::u32 len,
                                                        void* userdata,
                                                        std::optional<melonDS::NDSCart::NDSCartArgs>&& args)
{
    if (Waiting.empty())
        return melonDS::NDSCart::ParseROM(std::move(rom), len, userdata, std::move(args));
    rom.reset();
    const std::string archive = Waiting;
    Waiting.clear();
    if (!Attached.Vk || !StopFlag)
    {
        fprintf(stderr, "rom: %s was not unpacked (no panels to show it on)\n", archive.c_str());
        return nullptr;
    }
    Attached.MenuCacheDir = UserDirs::PrivateRoot();
    Attached.Colour = Settings::GetInt(Settings::Key::MenuAccent, 0);
    const RomArchive::Result r =
        Run(archive, RomArchive::CacheDir(UserDirs::PrivateRoot()), UserDirs::RomBase(), Attached, *StopFlag);
    if (!r.Ok())
        return nullptr;
    melonDS::u32 romlen = 0;
    melonDS::NDSCart::ROMBuffer mapped = melonDS::NDSCart::MapROMFile(r.RomPath, romlen);
    if (!mapped)
    {
        fprintf(stderr, "could not read ROM %s\n", r.RomPath.c_str());
        return nullptr;
    }
    return melonDS::NDSCart::ParseROM(std::move(mapped), romlen, userdata, std::move(args));
}

}
}
