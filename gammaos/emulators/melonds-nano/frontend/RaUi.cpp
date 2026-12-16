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

// The gameplay layer (see RaUi.h).
//
// The boxes are the renderer's overlay slots 1 and up (slot 0 is the
// performance overlay's):
//   1 the card, 2 its title on the ticker, 3 its line on the ticker,
//   4 the progress pill, 5..10 the challenge badges, 11..13 leaderboard boxes.
// Each shows one of the renderer's overlay pictures: a card's three in two
// sets (the card on screen and the next one, drawn while the first is up),
// then one for the pill, one per challenge badge and per leaderboard box.
// A picture is drawn by the worker into memory at the top panel's pixels
// (MenuGfx::Raster()), handed to the renderer between frames, and the box
// maps it onto the render at its scale (texel for pixel where the render is
// the panel's size, the Plus at 4x).
//
// The motion: a card slides in from the right over 0.24 s (cubic ease out),
// stays 6 s (3 s while more wait), slides and fades out over 0.32 s; the
// pill rises 10 units in over 0.18 s and fades from 2 s after its last
// change over 0.3 s; a challenge badge fades in over 0.2 s, shows its tick
// or cross for 1.4 s when it ends and fades over 0.3 s, the ones below it
// gliding up; a leaderboard's box fades in and out over 0.2 s. A title or a
// line wider than its card runs on the menu's bounce ticker.

#include "RaUi.h"
#include "PanelColour.h"
#include "MenuLang.h"

#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>

#include <algorithm>
#include <chrono>
#include <map>

#include "Audio.h"
#include "GPU_Vulkan.h"
#include "NanoProps.h"
#include "RaCards.h"
#include "LicenseBadge.h"
#include "Settings.h"
#include "StateSlots.h"

namespace MelonNano
{

using namespace melonDS;
using namespace melonDS::Vulkan;

static const u32 kRaOverlayVS_spv[] =
#include "frontend_shaders/OverlayVS.spv.inc"
;
static const u32 kRaCardFS_spv[] =
#include "frontend_shaders/RaCardFS.spv.inc"
;
// (with the panel's colour matrix, shaders/PanelColour.glsl)
static const u32 kRaCardColourFS_spv[] =
#include "frontend_shaders/RaCardFS_Colour.spv.inc"
;

namespace
{

double NowS()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// the overlay slots and pictures (see the top)
constexpr int kSlotCard = 1, kSlotTitle = 2, kSlotLine = 3, kSlotPill = 4, kSlotChallenge = 5, kSlotTracker = 11;
constexpr int kMaxChallenges = 6, kMaxTrackers = 3;
constexpr int kPicCard = 0;         // + set * 3 + part (0 card, 1 title, 2 line), two sets
constexpr int kPicPill = 6, kPicChallenge = 7, kPicTracker = 13;
// the boxes and pictures after these are not this layer's (the last of each is the
// unregistered badge's, LicenseBadge.h): Clear() and Shutdown() leave them alone
constexpr int kSlotEnd = kSlotTracker + kMaxTrackers, kPicEnd = kPicTracker + kMaxTrackers;
static_assert(kSlotEnd <= LicenseBadge::kSlot && kPicEnd <= LicenseBadge::kPicture, "the badge's box and picture are its own");

// the motion (seconds)
constexpr float kCardIn = 0.24f, kCardOut = 0.32f, kCardHold = 6.0f, kCardHoldBusy = 3.0f;
constexpr float kPillIn = 0.18f, kPillHold = 2.0f, kPillOut = 0.3f, kPillRise = 10.0f;
constexpr float kBadgeIn = 0.2f, kBadgeEnd = 1.4f, kBadgeOut = 0.3f;
constexpr float kTrackerFade = 0.2f;
// a card waits this long for its badge before it shows without it
constexpr float kBadgeWait = 1.5f;
// the margins of the layer on the top screen (units)
constexpr float kMargin = 14.0f, kBottomMargin = 18.0f;

// the push constants of RaCardFS
struct CardPush
{
    u32 Flags;
    float Alpha;
    float Sharp[2];
    float Src[4];
    float Fade[4];
};
static_assert(sizeof(CardPush) <= sizeof(VKRenderer::OverlayDraw::Push), "card push constants");

// the menu's bounce ticker (IngameMenu.cpp): 1.5 s still, 30 units a second
// to the end, 1.5 s still, back
float Ticker(float excess, float t)
{
    if (excess <= 0.0f)
        return 0.0f;
    constexpr float hold = 1.5f, speed = 30.0f;
    const float travel = excess / speed;
    t = fmodf(std::max(t, 0.0f), 2.0f * (hold + travel));
    if (t < hold)
        return 0.0f;
    if (t < hold + travel)
        return (t - hold) * speed;
    if (t < 2.0f * hold + travel)
        return excess;
    return std::max(0.0f, excess - (t - 2.0f * hold - travel) * speed);
}

// ---- the session as RaClient has it ----
class ClientSource : public RaSource
{
public:
    explicit ClientSource(RaClient& r) : R(r) {}
    RaClient::State GetState() const override { return R.GetState(); }
    std::string StatusText() const override { return R.StatusText(); }
    RaClient::UserInfo User() const override { return R.User(); }
    RaClient::GameInfo Game() const override { return R.Game(); }
    std::vector<RaClient::Achievement> Achievements() override { return R.Achievements(); }
    std::vector<RaClient::Leaderboard> Leaderboards() override { return R.Leaderboards(); }
    void FetchRankings(uint32_t id, uint32_t first, uint32_t count) override { R.FetchRankings(id, first, count); }
    RaClient::Rankings GetRankings() const override { return R.GetRankings(); }
    RaClient::QueueInfo Queue() const override { return R.Queue(); }
    void Login(const std::string& u, const std::string& p) override { R.Login(u, p); }
    void Logout() override { R.Logout(); }
    void Logout(RaClient::LogoutKind kind) override { R.Logout(kind); }
    void SetEnabled(bool on) override { R.SetEnabled(on); }
    bool Enabled() const override { return R.Enabled(); }
    RaClient::HardcoreChange SetHardcore(bool on) override { return R.SetHardcore(on); }
    bool HardcorePreference() const override { return R.HardcorePreference(); }
    bool HardcoreActive() const override { return R.HardcoreActive(); }
    bool HardcoreGates() const override { return R.HardcoreGates(); }
    bool SwitchToSoftcore(const std::string& reason) override { return R.SwitchToSoftcore(reason); }
    std::string UserAgent() const override { return R.UserAgent(); }
    void SyncNow() override { R.SyncNow(); }
    RaClient::Prefs GetPrefs() const override { return R.GetPrefs(); }
    void SetPrefs(const RaClient::Prefs& p) override { R.SetPrefs(p); }
    uint32_t Generation() const override { return R.Generation(); }
    uint32_t PendingEvents() const override { return R.PendingEvents(); }
    bool TakeEvent(RaClient::Event& out) override { return R.TakeEvent(out); }
    bool Badge(const std::string& url, std::shared_ptr<const Picture>& out) override { return R.Badge(url, out); }
    ClientVerdict Verdict() const override
    {
        // (the server's last online answer to a set, kept by the core: RaClient::Approval())
        const RaClient::ClientApproval a = R.Approval();
        ClientVerdict v;
        v.State = a.Is == RaClient::ClientApproval::Verdict::NotValidated ? ClientVerdict::NotValidated
                : a.Is == RaClient::ClientApproval::Verdict::Validated    ? ClientVerdict::Validated
                                                                           : ClientVerdict::Unknown;
        v.Title = a.Title;
        v.Text = a.Description;
        v.Message = a.Message;
        return v;
    }

private:
    RaClient& R;
};

// ---- the UI test mode's made up session (MELONDS_NANO_RAUI_FAKE=1) ----
// A user, this game with a set of 24 (every group), 4 leaderboards with
// rankings, an offline queue of 2; its badges drawn here. The login works
// with any name (a password "wrong" fails). Cards on
// sys.gammaos.melonds_nano.ra_ui_test = start | welcome | unlock | mastery |
// progress | challenge | challenge_ok | challenge_fail | tracker |
// tracker_off | lb | offline | online | sync | error | all,
// unlock_file:<path> (an unlock with the title, description and points of
// that file's three lines), and
// hardcore | softcore (the session's mode, no restart)
class FakeSource : public RaSource
{
public:
    FakeSource(std::atomic<uint32_t>& count, const std::string& title) : Count(count), Title(title.empty() ? "Test game" : title)
    {
        static const char* const kNames[24] = {
            "First Steps", "Ring Collector", "Speed Demon", "Untouchable", "Boss Rush", "Explorer",
            "Hidden Path", "Perfectionist", "Combo Master", "Treasure Hunter", "Night Owl", "Marathon",
            "No Damage Run", "Secret Ending", "Pacifist", "Completionist", "Sharp Shooter", "Collector",
            "Early Bird", "Lucky Seven", "High Roller", "Chain Reaction", "Last Stand", "True Ending"};
        for (int i = 0; i < 24; i++)
        {
            RaClient::Achievement a;
            a.Id = 1000 + i;
            a.Title = kNames[i];
            a.Description = i == 1 ? "Collect 50 rings in one act without losing them to a hit or a fall."
                                   : "Reach the end of the level the hard way, as the test set says.";
            a.Points = (uint32_t)(i % 5 == 0 ? 25 : i % 3 == 0 ? 10 : 5);
            a.BadgeUrl = "fake:" + std::to_string(i);
            a.BadgeLockedUrl = "fake:" + std::to_string(i) + ":lock";
            a.Rarity = 4.0f + (float)((i * 37) % 60);
            a.RarityHardcore = a.Rarity * 0.6f;
            a.Type = (uint8_t)(i % 7 == 3 ? 1 : i % 9 == 4 ? 2 : 0);
            using G = RaClient::Group;
            if (i < 2)
            {
                a.In = G::WaitingToSync;
                a.Unlocked = a.Queued = true;
                a.UnlockTime = time(nullptr) - 600 * (i + 1);
            }
            else if (i == 2)
                a.In = G::ActiveChallenge;
            else if (i < 5)
            {
                a.In = G::AlmostThere;
                a.Measured = i == 3 ? "23/50" : "4/5";
                a.MeasuredPercent = i == 3 ? 46.0f : 80.0f;
            }
            else if (i < 15)
                a.In = G::Locked;
            else if (i < 23)
            {
                a.In = G::Unlocked;
                a.Unlocked = true;
                a.UnlockTime = time(nullptr) - 86400 * (i - 14);
            }
            else
                a.In = G::Unsupported;
            Ach.push_back(a);
        }
        static const char* const kBoards[4] = {"Act 1 Time Attack", "Act 2 Time Attack", "High Score", "Most Rings"};
        for (int i = 0; i < 4; i++)
        {
            RaClient::Leaderboard l;
            l.Id = 500 + i;
            l.Title = kBoards[i];
            l.Description = i < 2 ? "Fastest time to clear the act from its start" : "The best score in one run";
            l.Format = i < 2 ? 0 : 1;
            l.LowerIsBetter = i < 2;
            Boards.push_back(l);
        }
    }
    RaClient::State GetState() const override
    {
        if (!LoggedIn)
            return LoggingIn ? RaClient::State::LoggingIn : RaClient::State::LoggedOut;
        if (!On)
            return RaClient::State::Off;
        return Offline ? RaClient::State::Offline : RaClient::State::Online;
    }
    std::string StatusText() const override
    {
        if (LoggingIn)
            return "Signing in...";
        if (Offline)
            return "Offline: 2 unlocks waiting";
        return "";
    }
    RaClient::UserInfo User() const override
    {
        RaClient::UserInfo u;
        u.LoggedIn = LoggedIn;
        u.Name = u.DisplayName = LoggedIn ? Name : "";
        u.Points = LoggedIn ? 12345 : 0;
        u.SoftcorePoints = LoggedIn ? 678 : 0;
        u.AvatarUrl = LoggedIn ? "fake:avatar" : "";
        return u;
    }
    RaClient::GameInfo Game() const override
    {
        RaClient::GameInfo g;
        if (!LoggedIn || !On)
            return g;
        g.Loaded = true;
        g.Id = 1;
        g.Title = Title;
        g.BadgeUrl = "fake:game";
        g.NumAchievements = 23;
        g.NumUnofficial = 0;
        g.NumUnsupported = 1;
        g.NumUnlocked = 10;
        g.Points = 230;
        g.PointsUnlocked = 95;
        g.NumLeaderboards = 4;
        g.SessionMode = Offline ? RaClient::Mode::OfflineSoftcore : Hardcore ? RaClient::Mode::Hardcore : RaClient::Mode::Softcore;
        g.ModeReason = Hardcore ? "" : Reason;
        return g;
    }
    std::vector<RaClient::Achievement> Achievements() override
    {
        return LoggedIn && On ? Ach : std::vector<RaClient::Achievement>();
    }
    std::vector<RaClient::Leaderboard> Leaderboards() override
    {
        std::vector<RaClient::Leaderboard> b = LoggedIn && On ? Boards : std::vector<RaClient::Leaderboard>();
        if (!b.empty() && Tracking)
        {
            b[0].Tracking = true;
            b[0].Tracker = "0:42.17";
        }
        return b;
    }
    void FetchRankings(uint32_t id, uint32_t, uint32_t) override
    {
        RankId = id;
        RankAsked = NowS();
        Gen++;
    }
    RaClient::Rankings GetRankings() const override
    {
        RaClient::Rankings r;
        r.LeaderboardId = RankId;
        if (!RankId)
            return r;
        if (NowS() - RankAsked < 0.6)
        {
            r.Loading = true;
            return r;
        }
        static const char* const kUsers[12] = {"SpeedRunner", "BlueBlur", "TailsFan", "RingQueen", "Zoner", "Knux99",
                                               "AmyRose", "Cream", "ShadowX", "Metal", "Blaze", "Silver"};
        r.Total = 345;
        for (int i = 0; i < 25; i++)
        {
            RaClient::Ranking e;
            e.Rank = (uint32_t)(i + 1);
            const bool self = i == 7;
            e.User = self ? Name : std::string(kUsers[i % 12]) + (i >= 12 ? std::to_string(i) : "");
            e.Self = self;
            char b[32];
            if (RankId < 502)
                snprintf(b, sizeof(b), "1:%02d.%02d", 5 + i, (i * 37) % 100);
            else
                snprintf(b, sizeof(b), "%d", 99000 - i * 1730);
            e.Score = b;
            r.Entries.push_back(e);
        }
        return r;
    }
    RaClient::QueueInfo Queue() const override
    {
        RaClient::QueueInfo q;
        if (!LoggedIn)
            return q;
        q.Waiting = Synced ? 0 : 2;
        q.WaitingThisGame = q.Waiting;
        q.LastSyncTime = time(nullptr) - 3600;
        q.LastSent = 3;
        return q;
    }
    void Login(const std::string& u, const std::string& p) override
    {
        LoggingIn = true;
        PendingLogin = !u.empty() && p != "wrong";
        PendingName = u;
        LoginAt = NowS() + 1.2;
        Gen++;
    }
    void Logout() override { Logout(RaClient::LogoutKind::KeepUnsynced); }
    void Logout(RaClient::LogoutKind kind) override
    {
        LoggedIn = false;
        if (kind == RaClient::LogoutKind::DeleteAll)
            Synced = true;      // (the queue goes with the rest)
        Gen++;
        RaClient::Event e = MakeEvent(RaClient::Event::LoggedOut);
        e.Success = kind == RaClient::LogoutKind::DeleteAll;
        Push(e);
    }
    void SetEnabled(bool on) override
    {
        On = on;
        Gen++;
    }
    bool Enabled() const override { return On; }
    RaClient::HardcoreChange SetHardcore(bool on) override
    {
        if (on == Hardcore)
            return RaClient::HardcoreChange::None;
        Hardcore = on;
        Gen++;
        return on ? RaClient::HardcoreChange::NeedsRestart : RaClient::HardcoreChange::Live;
    }
    bool HardcorePreference() const override { return Hardcore; }
    bool HardcoreActive() const override { return Hardcore && LoggedIn && On; }
    bool HardcoreGates() const override { return HardcoreActive(); }
    bool SwitchToSoftcore(const std::string& reason) override
    {
        if (!Hardcore)
            return false;
        Hardcore = false;
        Reason = reason;
        Gen++;
        RaClient::Event e = MakeEvent(RaClient::Event::HardcoreChanged);
        e.Reason = reason;
        Push(e);
        return true;
    }
    std::string UserAgent() const override { return "GammaOS-MelonDSNano/1.0.0 (Android 14) rcheevos/12.3"; }
    ClientVerdict Verdict() const override { return V; }
    ClientVerdict V {ClientVerdict::NotValidated, "Warning: Unknown Emulator",
                     "Hardcore unlocks cannot be earned using this emulator."};
    void SyncNow() override
    {
        Synced = true;
        Gen++;
        RaClient::Event e = MakeEvent(RaClient::Event::SyncResult);
        e.Sent = 2;
        e.Success = true;
        Push(e);
    }
    RaClient::Prefs GetPrefs() const override { return P; }
    void SetPrefs(const RaClient::Prefs& p) override
    {
        P = p;
        Gen++;
    }
    uint32_t Generation() const override { return Gen; }
    uint32_t PendingEvents() const override { return (uint32_t)Events.size(); }
    bool TakeEvent(RaClient::Event& out) override
    {
        if (Events.empty())
            return false;
        out = Events.front();
        Events.pop_front();
        Count.store((uint32_t)Events.size(), std::memory_order_relaxed);
        return true;
    }
    bool Badge(const std::string& url, std::shared_ptr<const Picture>& out) override
    {
        auto it = Pics.find(url);
        if (it != Pics.end())
        {
            out = it->second;
            return true;
        }
        // made up: a gradient with a shape, grey for a locked one
        unsigned h = 2166136261u;
        for (char c : url)
            h = (h ^ (unsigned char)c) * 16777619u;
        const bool grey = url.find(":lock") != std::string::npos;
        auto p = std::make_shared<Picture>();
        p->W = p->H = 64;
        p->Rgba.resize(64 * 64 * 4);
        const int shape = (int)(h % 3);
        const uint32_t a = 0x404040 | (h & 0x9F9F9F), b = 0xA0A0A0 | ((h >> 7) & 0x5F5F5F);
        for (int y = 0; y < 64; y++)
            for (int x = 0; x < 64; x++)
            {
                uint8_t* o = &p->Rgba[(y * 64 + x) * 4];
                const float t = (float)(x + y) / 126.0f;
                for (int c = 0; c < 3; c++)
                {
                    const float ca = (float)((a >> (16 - 8 * c)) & 255), cb = (float)((b >> (16 - 8 * c)) & 255);
                    o[c] = (uint8_t)(ca + (cb - ca) * t);
                }
                const float dx = (float)x - 31.5f, dy = (float)y - 31.5f;
                const bool in = shape == 0 ? dx * dx + dy * dy < 324.0f : shape == 1 ? fabsf(dx) + fabsf(dy) < 22.0f
                                                                                    : fabsf(dx) < 15.0f && fabsf(dy) < 15.0f;
                if (in)
                    o[0] = o[1] = o[2] = 245;
                if (grey)
                {
                    const uint8_t l = (uint8_t)((o[0] * 3 + o[1] * 6 + o[2]) / 10 * 0.6f);
                    o[0] = o[1] = o[2] = l;
                }
                o[3] = 255;
            }
        Pics[url] = p;
        out = p;
        return true;
    }

    // the time goes on: a login's answer
    void Tick()
    {
        if (LoggingIn && NowS() >= LoginAt)
        {
            LoggingIn = false;
            if (PendingLogin)
            {
                LoggedIn = true;
                Name = PendingName;
                RaClient::Event e = MakeEvent(RaClient::Event::LoginOk);
                e.Title = Name;
                e.Points = 12345;
                e.BadgeUrl = "fake:avatar";
                Push(e);
                Push(StartEvent());
            }
            else
            {
                RaClient::Event e = MakeEvent(RaClient::Event::LoginFailed);
                e.Text = "Wrong user name or password";
                Push(e);
            }
            Gen++;
        }
    }
    void Fire(const std::string& what);

    RaClient::Event MakeEvent(RaClient::Event::Kind k) const
    {
        RaClient::Event e;
        e.What = k;
        return e;
    }
    RaClient::Event StartEvent() const
    {
        RaClient::Event e = MakeEvent(RaClient::Event::GameStart);
        const RaClient::GameInfo g = Game();
        e.Title = Title;
        e.BadgeUrl = "fake:game";
        e.Unlocked = g.NumUnlocked;
        e.Total = g.NumAchievements;
        e.Points = g.PointsUnlocked;
        e.Value = std::to_string(g.Points);
        e.SessionMode = g.SessionMode;
        e.Reason = g.ModeReason;
        return e;
    }
    void Push(const RaClient::Event& e)
    {
        Events.push_back(e);
        Count.store((uint32_t)Events.size(), std::memory_order_relaxed);
    }

    std::atomic<uint32_t>& Count;
    std::string Title;
    std::string Name = "GammaTester", PendingName;
    bool LoggedIn = true, LoggingIn = false, PendingLogin = false, On = true, Offline = false, Hardcore = false;
    bool Synced = false, Tracking = false, RestartRow = false;
    std::string Reason;
    double LoginAt = 0, RankAsked = 0;
    uint32_t RankId = 0;
    uint32_t Gen = 1;
    RaClient::Prefs P;
    std::vector<RaClient::Achievement> Ach;
    std::vector<RaClient::Leaderboard> Boards;
    std::deque<RaClient::Event> Events;
    std::map<std::string, std::shared_ptr<const Picture>> Pics;
};

void FakeSource::Fire(const std::string& what)
{
    using E = RaClient::Event;
    const bool all = what == "all";
    if (what == "start" || all)
        Push(StartEvent());
    if (what == "welcome")
    {
        E e = MakeEvent(E::LoginOk);
        e.Title = Name;
        e.Points = 12345;
        e.BadgeUrl = "fake:avatar";
        Push(e);
    }
    if (what == "unlock" || all)
    {
        E e = MakeEvent(E::Unlock);
        e.Id = Ach[3].Id;
        e.Title = Ach[3].Title;
        e.Text = "Clear the first act in under a minute and a half without taking a single hit from anything";
        e.Points = 25;
        e.BadgeUrl = Ach[3].BadgeUrl;
        e.Success = Hardcore;
        Push(e);
    }
    // (unlock_file:<path>: an unlock with the words of that file, its title, its
    // description and its points on three lines; captures of a real set's long texts)
    if (what.rfind("unlock_file:", 0) == 0)
    {
        std::string body;
        if (FILE* f = fopen(what.c_str() + 12, "rb"))
        {
            char buf[1024];
            const size_t n = fread(buf, 1, sizeof(buf), f);
            body.assign(buf, n);
            fclose(f);
        }
        std::string lines[3];
        size_t at = 0;
        for (int k = 0; k < 3 && at <= body.size(); k++)
        {
            size_t end = body.find('\n', at);
            if (end == std::string::npos)
                end = body.size();
            lines[k] = body.substr(at, end - at);
            at = end + 1;
        }
        E e = MakeEvent(E::Unlock);
        e.Id = Ach[3].Id;
        e.Title = lines[0];
        e.Text = lines[1];
        e.Points = (uint32_t)atoi(lines[2].c_str());
        e.BadgeUrl = Ach[3].BadgeUrl;
        e.Success = Hardcore;
        Push(e);
    }
    if (what == "progress" || all)
    {
        static int n = 23;
        E e = MakeEvent(E::ProgressUpdate);
        e.Id = Ach[1].Id;
        e.Title = Ach[1].Title;
        e.Value = std::to_string(n) + "/50";
        e.Percent = (float)n * 2.0f;
        e.BadgeUrl = Ach[1].BadgeUrl;
        n = n >= 49 ? 23 : n + 1;
        Push(e);
    }
    if (what == "challenge" || all)
    {
        for (int i = 0; i < 2; i++)
        {
            E e = MakeEvent(E::ChallengeShow);
            e.Id = Ach[2 + i * 4].Id;
            e.Title = Ach[2 + i * 4].Title;
            e.BadgeUrl = Ach[2 + i * 4].BadgeUrl;
            Push(e);
        }
    }
    if (what == "challenge_ok" || what == "challenge_fail")
    {
        E e = MakeEvent(E::ChallengeHide);
        e.Id = Ach[what == "challenge_ok" ? 2 : 6].Id;
        e.Success = what == "challenge_ok";
        Push(e);
    }
    if (what == "tracker" || all)
    {
        Tracking = true;
        E e = MakeEvent(E::TrackerShow);
        e.Id = 1;
        e.Value = "0:42.17";
        Push(e);
    }
    if (what == "tracker_off")
    {
        Tracking = false;
        E e = MakeEvent(E::TrackerHide);
        e.Id = 1;
        Push(e);
    }
    if (what == "lb" || all)
    {
        E e = MakeEvent(E::LeaderboardResult);
        e.Id = 500;
        e.Title = Boards[0].Title;
        e.Value = "1:24.10";
        e.Best = "1:23.45";
        e.Rank = 12;
        e.Total = 345;
        Push(e);
    }
    if (what == "mastery" || all)
    {
        E e = MakeEvent(E::Mastery);
        e.Title = Title;
        e.BadgeUrl = "fake:game";
        e.Points = 230;
        e.Text = Hardcore ? "Mastered" : "Completed";
        e.User = Name;
        e.PlaySeconds = 3 * 3600 + 12 * 60;
        Push(e);
    }
    if (what == "offline" || all)
    {
        Offline = true;
        E e = MakeEvent(E::Offline);
        e.Text = "No connection, offline softcore";
        Push(e);
    }
    if (what == "online")
    {
        Offline = false;
        Push(MakeEvent(E::Reconnected));
    }
    if (what == "sync")
        SyncNow();
    if (what == "error")
    {
        E e = MakeEvent(E::ServerError);
        e.Text = "The server did not answer (HTTP 503)";
        Push(e);
    }
    if (what == "hardcore" || what == "softcore")
        Hardcore = what == "hardcore";
    if (what == "restartrow")
        RestartRow = true;
    // the server's verdict: warning (with its words), warning with no words, validated, unknown
    if (what == "warn")
        V = {ClientVerdict::NotValidated, "Warning: Unknown Emulator", "Hardcore unlocks cannot be earned using this emulator."};
    if (what == "warn_plain")
        V = {ClientVerdict::NotValidated, "", ""};
    if (what == "validated")
        V = {ClientVerdict::Validated, "", ""};
    if (what == "unknown")
        V = {ClientVerdict::Unknown, "", ""};
    if (what == "resumed")
    {
        // a session that went softcore at its start, with the core's reason
        Hardcore = false;
        Reason = "The game resumed where it was left";
        Push(StartEvent());
    }
    Gen++;
}

}

std::string ApprovalNotice(const RaSource::ClientVerdict& v, bool shortForm)
{
    if (v.State != RaSource::ClientVerdict::NotValidated)
        return "";
    // (the server's words in the system's language where the table knows them, as they came otherwise)
    using MenuLang::T;
    if (shortForm)
        return T(!v.Title.empty() ? v.Title.c_str() : RaCards::kNotApprovedShort);
    std::string out;
    if (!v.Text.empty())
        out = v.Title.empty() ? std::string(T(v.Text)) : std::string(T(v.Title)) + ": " + T(v.Text);
    if (!v.Message.empty())
        out += (out.empty() ? "" : " ") + std::string(T(v.Message));
    return out.empty() ? std::string(T(RaCards::kNotApproved)) + "." : out;
}

// ---- the layer ----

struct RaUi::Impl
{
    RaUi* Owner = nullptr;
    MenuGfx* Gfx = nullptr;
    AudioOut* Audio = nullptr;
    Context* Ctx = nullptr;
    MenuPanel Panel = MenuPanel::Top;
    int GameX = 0, GameY = 0, GameW = 1, GameH = 1;     // the DS top screen on its panel (px)
    float S = 1;                                        // the panel's px per unit
    float UnitsW = 0;                                   // the DS screen's width in units
    bool ArtOk = false;

    // the pipeline (made on a helper thread at Init, like PerfOverlay's)
    std::thread Builder;
    bool Built = false;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkShaderModule VS = VK_NULL_HANDLE, FS = VK_NULL_HANDLE;
    VkDescriptorSetLayout PicLayout = VK_NULL_HANDLE;
    // the pictures drawn with the panel's colour matrix (PanelColour.h): made only when a
    // matrix is in force while a picture is drawn over a copy pass's result
    VkPipelineLayout ColourLayout = VK_NULL_HANDLE;
    VkPipeline ColourPipeline = VK_NULL_HANDLE;
    VkShaderModule ColourFS = VK_NULL_HANDLE;
    bool Ready()
    {
        if (Builder.joinable())
            Builder.join();
        return Built && Pipeline;
    }

    // ---- pictures, drawn by the worker ----
    struct Job
    {
        uint64_t Tag = 0;
        std::function<void(MenuDrawList&, float& w, float& h)> Draw;
        // a card: laid out here, with its strips (a title or a line wider
        // than its room, for the ticker) drawn as pictures of their own
        bool Card = false;
        RaCards::Card Spec;
        float MaxW = 0;
    };
    struct Raster
    {
        std::vector<uint8_t> Rgba;
        int W = 0, H = 0;           // px, with the margin
        float Tw = 0, Th = 0;       // the picture itself (texels)
    };
    struct Done : Raster
    {
        uint64_t Tag = 0;
        bool Card = false;
        RaCards::CardLayout Lay;
        Raster Strip[2];
        float StripBase[2] {};      // the strip's baseline (units from its top)
    };
    std::thread Worker;
    std::mutex Mu;
    std::condition_variable Cv;
    std::deque<Job> Jobs;
    std::vector<Done> Results;
    bool Quit = false;
    uint64_t NextTag = 1;
    void WorkerMain();
    uint64_t Submit(std::function<void(MenuDrawList&, float&, float&)> draw)
    {
        Job j;
        j.Tag = NextTag++;
        j.Draw = std::move(draw);
        return Submit(std::move(j));
    }
    uint64_t SubmitCard(const RaCards::Card& spec, float maxW)
    {
        Job j;
        j.Tag = NextTag++;
        j.Card = true;
        j.Spec = spec;
        j.MaxW = maxW;
        return Submit(std::move(j));
    }
    uint64_t Submit(Job j)
    {
        const uint64_t tag = j.Tag;
        {
            std::lock_guard<std::mutex> lk(Mu);
            Jobs.push_back(std::move(j));
        }
        Cv.notify_one();
        return tag;
    }
    // a list drawn into a picture: w x h units at the panel's pixels
    void Draw(const MenuDrawList& L, float w, float h, Raster& out) const
    {
        out.Tw = w * S;
        out.Th = h * S;
        // a pixel of nothing right and below: the edge filters into it,
        // never into what an earlier, larger picture left in the image
        out.W = std::max(1, (int)ceilf(out.Tw) + 1);
        out.H = std::max(1, (int)ceilf(out.Th) + 1);
        MenuGfx::Raster(L, out.W, out.H, out.Rgba);
    }
    // a picture as the renderer holds it
    struct Pic
    {
        float Tw = 0, Th = 0;       // texels of the picture (no margin)
        bool Ready = false;
    };
    Pic Pics[VKRenderer::kOverlayPictures];
    bool Upload(VKRenderer& vk, int id, const Raster& d)
    {
        if (!vk.SetOverlayPicture(id, d.Rgba.data(), d.W, d.H))
            return false;
        Pics[id].Tw = d.Tw;
        Pics[id].Th = d.Th;
        Pics[id].Ready = true;
        return true;
    }

    // ---- the cards ----
    struct CardItem
    {
        int Kind = -1;              // the event it tells (RaClient::Event::Kind)
        RaCards::Card Spec;
        std::string BadgeUrl;
        bool Chime = false;
        double Since = 0;           // came, or reached the front
        bool Front = false;
        uint64_t Tag = 0;           // its pictures on the way
        bool Drawn = false;         // the pictures are there
        bool HasBadge = false;
        RaCards::CardLayout Lay;
        int Set = 0;                // its pictures: set 0 or 1
        int Strips = 0;             // bit 0 title, bit 1 line
        float StripBase[2] {};
        double Start = 0, End = 0;  // on screen
        double BadgeAsk = 0;
    };
    std::deque<CardItem> Cards;     // the front one may be on screen
    std::string StartNote;          // SetStartNote: the game start card's last words
    bool CardUp = false;
    int NextSet = 0;

    // the pill
    struct PillState
    {
        bool On = false;
        uint32_t Id = 0;
        std::string Value, BadgeUrl;
        float Percent = 0;
        double Start = 0, Changed = 0, HideAt = 0;
        bool Dirty = false, HasBadge = false;
        double DrawnAt = 0;
        uint64_t Tag = 0;
    } Pill;

    struct Badge
    {
        uint32_t Id = 0;
        std::string Url;
        int Outcome = 0;
        double Start = 0, EndAt = 0;
        int Pic = -1;
        uint64_t Tag = 0;
        bool Dirty = true, HasBadge = false;
        float Y = -1;               // units below the column's top, gliding
    };
    std::vector<Badge> Challenges;

    struct TrackerBox
    {
        uint32_t Id = 0;
        std::string Value;
        double Start = 0, HideAt = 0;
        int Pic = -1;
        uint64_t Tag = 0;
        bool Dirty = true;
        double DrawnAt = 0;
    };
    std::vector<TrackerBox> Trackers;

    // a leaderboard sent, its result awaited a little (Submitted, then Result)
    struct Sent
    {
        uint32_t Id = 0;
        std::string Title, Value;
        double At = 0;
    };
    std::vector<Sent> Submitted;

    // what was told once already
    std::vector<std::string> ToldErrors;
    bool ToldOffline = false;
    bool LastLoginFailed = false;
    std::string LastLoginError;

    // the menu: time stands still
    bool Paused = false;
    double PausedAt = 0;

    // the chime, at the stream's rate (made on the pipeline's helper thread:
    // ChimeMade says it is there)
    std::vector<int16_t> Chime;
    std::atomic<bool> ChimeMade {false};
    bool FastForward = false;

    // the test mode's hook
    const prop_info* TestProp = nullptr;
    uint32_t TestSerial = 0;
    double TestCheck = 0;

    // the menu colour: read at the start and when the menu closes (never per frame)
    uint32_t Accent = MenuStyle::Accent(0);
    uint32_t AccentNow() const;
    void ReadAccent();
    void Event(const RaClient::Event& e, RaSource& src);
    void QueueCard(CardItem c);
    void Step(VKRenderer& vk, RaSource& src, double now);
    void Clear(VKRenderer& vk);
    void MakeChime(int rate);
    bool BadgeOf(RaSource& src, const std::string& url, std::shared_ptr<const Picture>& out)
    {
        if (url.empty())
            return false;
        return src.Badge(url, out) && out && !out->Empty();
    }
    // a box of the picture at panel px (x, y relative to the DS screen's corner)
    void Box(VKRenderer& vk, int slot, int pic, float px, float py, float alpha, float srcX = 0, float srcW = -1,
             float fadeL = 0, float fadeR = 0, float boxW = -1);
};

uint32_t RaUi::Impl::AccentNow() const
{
    return Accent;
}

void RaUi::Impl::ReadAccent()
{
    Accent = MenuStyle::Accent(std::clamp(Settings::GetInt(Settings::Key::MenuAccent, 0), 0, MenuStyle::NumColours - 1));
}

void RaUi::Impl::WorkerMain()
{
    pthread_setname_np(pthread_self(), "mn-racards");
    // (made by the emulation thread: not at its real time level)
    sched_param sp {};
    sched_setscheduler(0, SCHED_OTHER, &sp);
    std::unique_lock<std::mutex> lk(Mu);
    for (;;)
    {
        Cv.wait(lk, [this] { return Quit || !Jobs.empty(); });
        if (Quit)
            return;
        Job j = std::move(Jobs.front());
        Jobs.pop_front();
        lk.unlock();
        Done d;
        d.Tag = j.Tag;
        d.Card = j.Card;
        MenuDrawList L;
        if (Gfx && Gfx->CanvasList(Panel, L))
        {
            if (j.Card)
            {
                d.Lay = RaCards::DrawCard(L, j.Spec, j.MaxW);
                Draw(L, d.Lay.W, d.Lay.H, d);
                for (int part = 0; part < 2; part++)
                {
                    const RaCards::CardText& t = part ? d.Lay.Line : d.Lay.Title;
                    if (!t.Ticker || !Gfx->CanvasList(Panel, L))
                        continue;
                    float w, h;
                    RaCards::DrawStrip(L, t, w, h, d.StripBase[part]);
                    Draw(L, w, h, d.Strip[part]);
                }
            }
            else if (j.Draw)
            {
                float w = 0, h = 0;
                j.Draw(L, w, h);
                Draw(L, w, h, d);
            }
        }
        lk.lock();
        Results.push_back(std::move(d));
    }
}

void RaUi::Impl::MakeChime(int rate)
{
    // four rising notes of a bell (C6 E6 G6 C7) 75 ms apart, the last a
    // little later, each a tone and its octave dying away; 0.62 s in all
    if (rate <= 0)
        return;
    static const float kNotes[4] = {1046.50f, 1318.51f, 1567.98f, 2093.00f};
    static const float kStarts[4] = {0.0f, 0.075f, 0.150f, 0.245f};
    const int n = (int)(0.62f * (float)rate);
    Chime.assign((size_t)n, 0);
    std::vector<float> mix((size_t)n, 0.0f);
    for (int k = 0; k < 4; k++)
    {
        const int s0 = (int)(kStarts[k] * (float)rate);
        for (int i = s0; i < n; i++)
        {
            const float t = (float)(i - s0) / (float)rate;
            const float env = expf(-7.0f * t) * std::min(1.0f, t * 400.0f);
            const float w = 2.0f * 3.14159265f * kNotes[k] * t;
            mix[(size_t)i] += (sinf(w) * 0.6f + sinf(2.0f * w) * 0.18f) * env;
        }
    }
    // the tail fades to nothing over the last 40 ms
    const int tail = std::max(1, (int)(0.04f * (float)rate));
    for (int i = 0; i < n; i++)
    {
        float v = mix[(size_t)i] * 0.32f;
        if (i > n - tail)
            v *= (float)(n - i) / (float)tail;
        Chime[(size_t)i] = (int16_t)std::clamp((int)(v * 32767.0f), -32767, 32767);
    }
}

void RaUi::Impl::QueueCard(CardItem c)
{
    if (Cards.size() >= 32)
    {
        // (a burst far beyond what can be read: the oldest waiting one goes)
        Cards.erase(Cards.begin() + (CardUp ? 1 : 0));
    }
    c.Since = NowS();
    Cards.push_back(std::move(c));
}

void RaUi::Impl::Event(const RaClient::Event& e, RaSource& src)
{
    using E = RaClient::Event;
    const RaClient::Prefs prefs = src.GetPrefs();
    const uint32_t accent = AccentNow();
    const double now = NowS();
    CardItem c;
    c.Kind = (int)e.What;
    RaCards::Card& k = c.Spec;
    k.Accent = accent;
    switch (e.What)
    {
        case E::LoginOk:
            Owner->LoginResult = 1;
            Owner->LoginWho = e.Title;
            Owner->MenuGen++;
            LastLoginFailed = false;
            // (a log out not shown yet is old news now)
            for (size_t i = (CardUp ? 1 : 0); i < Cards.size();)
                if (Cards[i].Kind == (int)E::LoggedOut || Cards[i].Kind == (int)E::LoginFailed)
                    Cards.erase(Cards.begin() + (long)i);
                else
                    i++;
            // the menu that asked shows it itself
            if (Owner->LoginFromMenu)
            {
                Owner->LoginFromMenu = false;
                return;
            }
            k.Accent = RaCards::kGreen;
            k.Header = "Signed in";
            k.Title = MenuLang::F("Welcome back, %s", e.Title.c_str());
            k.Line = MenuLang::F("%s points", RaCards::Thousands(e.Points).c_str());
            k.Icon = MenuIcon::User;
            c.BadgeUrl = e.BadgeUrl;
            break;
        case E::LoginFailed:
            Owner->LoginResult = -1;
            Owner->LoginWhy = e.Text.empty() ? "The login did not work" : e.Text;
            Owner->MenuGen++;
            if (Owner->LoginFromMenu)
            {
                Owner->LoginFromMenu = false;
                return;
            }
            // (a session whose stored login fails says so once, not at every retry)
            if (LastLoginFailed && LastLoginError == e.Text)
                return;
            LastLoginFailed = true;
            LastLoginError = e.Text;
            k.Accent = RaCards::kRed;
            k.Header = "RetroAchievements";
            k.Title = "Sign-in failed";
            k.Line = e.Text;
            k.Icon = MenuIcon::User;
            break;
        case E::GameStart:
        {
            k.Header = "RetroAchievements";
            k.Title = e.Title;
            if (e.Total > 0)
            {
                k.Line = MenuLang::F("%u of %u unlocked", (unsigned)e.Unlocked, (unsigned)e.Total);
                if (!e.Value.empty())
                    k.Line += " \xC2\xB7 " + MenuLang::F("%s of %s points", RaCards::Thousands(e.Points).c_str(), e.Value.c_str());
            }
            else
                k.Line = e.Text.empty() ? "This game has no achievements" : e.Text;
            k.Chip = RaCards::ModeName(e.SessionMode);
            k.ChipColour = RaCards::ModeColour(e.SessionMode, accent);
            // (while the server has not validated GammaOS: hardcore unlocks count as softcore, and the card says so)
            if (e.SessionMode == RaClient::Mode::Hardcore)
                k.Note = ApprovalNotice(src.Verdict(), true);
            // softcore although hardcore is the setting: why
            if (!e.Reason.empty())
                k.Note = MenuLang::F("Softcore: %s", RaCards::LowerFirst(MenuLang::T(e.Reason)).c_str());
            // (the autosave a hardcore start left alone)
            if (!StartNote.empty())
                k.Note = k.Note.empty() ? std::string(MenuLang::T(StartNote)) : MenuLang::T(k.Note) + std::string(". ") + MenuLang::T(StartNote);
            k.Icon = MenuIcon::TrophyLarge;
            c.BadgeUrl = e.BadgeUrl;
            if (e.SessionMode == RaClient::Mode::OfflineSoftcore && !ToldOffline)
            {
                // started from the cache: the offline card follows the game's (once, until back online)
                QueueCard(std::move(c));
                ToldOffline = true;
                CardItem o;
                o.Kind = (int)E::Offline;
                o.Spec.Accent = RaCards::kAmber;
                o.Spec.Header = "Offline";
                o.Spec.Title = "Offline softcore";
                o.Spec.Line = (!e.Text.empty() && e.Total > 0) ? e.Text : "No connection: unlocks are kept and sent later";
                o.Spec.Icon = MenuIcon::Offline;
                QueueCard(std::move(o));
                return;
            }
            break;
        }
        case E::Unlock:
            // (the server's warning entry is no achievement)
            if (e.Id >= RaCards::kServerWarningId)
                return;
            k.Accent = RaCards::kGold;
            k.Header = e.Success ? "Hardcore unlock" : "Achievement unlocked";
            k.Title = e.Title;
            k.Line = e.Text;
            k.Chip = "+" + std::to_string(e.Points);
            k.Icon = MenuIcon::TrophyLarge;
            c.BadgeUrl = e.BadgeUrl;
            c.Chime = prefs.UnlockSound;
            Owner->MenuGen++;
            break;
        case E::Mastery:
        {
            k.Accent = RaCards::kGold;
            k.Big = true;
            const bool mastered = e.Text == "Mastered";
            k.Header = mastered ? "Game mastered" : "Game completed";
            k.Title = e.Title;
            const RaClient::GameInfo g = src.Game();
            k.Line = (g.NumAchievements ? MenuLang::Count((int)g.NumAchievements, "%d achievement", "%d achievements") +
                                              " \xC2\xB7 " : std::string()) +
                     MenuLang::F("%s points", RaCards::Thousands(e.Points).c_str());
            k.Chip = mastered ? "Hardcore" : "Softcore";
            k.ChipColour = mastered ? RaCards::kGold : accent;
            // the player and the time played, as RA asks of a mastery card
            if (!e.User.empty() || e.PlaySeconds)
            {
                k.Note = e.User;
                if (e.PlaySeconds)
                    k.Note += (k.Note.empty() ? "" : " \xC2\xB7 ") + RaCards::PlayTime(e.PlaySeconds);
            }
            k.Icon = MenuIcon::Crown;
            c.BadgeUrl = e.BadgeUrl;
            c.Chime = prefs.UnlockSound;
            break;
        }
        case E::ProgressShow:
        case E::ProgressUpdate:
            if (!prefs.ProgressPopups)
                return;
            if (!Pill.On)
            {
                Pill.Start = now;
                Pill.On = true;
            }
            if (Pill.Id != e.Id || Pill.BadgeUrl != e.BadgeUrl)
                Pill.HasBadge = false;
            Pill.Id = e.Id;
            Pill.Value = e.Value;
            Pill.Percent = e.Percent;
            Pill.BadgeUrl = e.BadgeUrl;
            Pill.Changed = now;
            Pill.HideAt = 0;
            Pill.Dirty = true;
            return;
        case E::ProgressHide:
            if (Pill.On && !Pill.HideAt)
                Pill.HideAt = std::max(now, Pill.Changed + 0.6);
            return;
        case E::ChallengeShow:
        {
            if (!prefs.ChallengeIndicators)
                return;
            for (Badge& b : Challenges)
                if (b.Id == e.Id && !b.EndAt)
                    return;
            if ((int)Challenges.size() >= kMaxChallenges)
                return;
            Badge b;
            b.Id = e.Id;
            b.Url = e.BadgeUrl;
            b.Start = now;
            Challenges.push_back(b);
            return;
        }
        case E::ChallengeHide:
            for (Badge& b : Challenges)
                if (b.Id == e.Id && !b.EndAt)
                {
                    b.Outcome = e.Success ? 1 : -1;
                    b.EndAt = now + kBadgeEnd;
                    b.Dirty = true;
                }
            return;
        case E::TrackerShow:
        case E::TrackerUpdate:
        {
            if (!prefs.LeaderboardTrackers)
                return;
            TrackerBox* t = nullptr;
            for (TrackerBox& x : Trackers)
                if (x.Id == e.Id)
                    t = &x;
            if (!t)
            {
                if ((int)Trackers.size() >= kMaxTrackers)
                    return;
                Trackers.push_back(TrackerBox {});
                t = &Trackers.back();
                t->Id = e.Id;
                t->Start = now;
            }
            if (t->Value != e.Value)
                t->Dirty = true;
            t->Value = e.Value;
            t->HideAt = 0;
            return;
        }
        case E::TrackerHide:
            for (TrackerBox& t : Trackers)
                if (t.Id == e.Id && !t.HideAt)
                    t.HideAt = now;
            return;
        case E::LeaderboardStarted:
            return;
        case E::LeaderboardFailed:
            if (!prefs.LeaderboardTrackers)
                return;
            k.Header = "Leaderboard";
            k.Title = "Attempt failed";
            k.Line = e.Title;
            k.Icon = MenuIcon::Timer;
            k.Accent = RaCards::kRed;
            break;
        case E::LeaderboardSubmitted:
            // (the entry is sent whatever the setting: it only says whether it is shown)
            if (prefs.LeaderboardTrackers)
                Submitted.push_back(Sent {e.Id, e.Title, e.Value, now});
            return;
        case E::LeaderboardResult:
        {
            if (!prefs.LeaderboardTrackers)
                return;
            Submitted.erase(std::remove_if(Submitted.begin(), Submitted.end(), [&](const Sent& s) { return s.Id == e.Id; }),
                            Submitted.end());
            k.Header = "Leaderboard";
            k.Title = e.Title;
            if (e.Rank)
                k.Line = e.Total ? MenuLang::F("Rank %s of %s", RaCards::Thousands(e.Rank).c_str(), RaCards::Thousands(e.Total).c_str())
                                 : MenuLang::F("Rank %s", RaCards::Thousands(e.Rank).c_str());
            if (!e.Best.empty())
                k.Line += k.Line.empty() ? MenuLang::F("Best %s", e.Best.c_str()) : " \xC2\xB7 " + MenuLang::F("best %s", e.Best.c_str());
            k.Chip = e.Value;
            k.ChipColour = accent;
            k.Icon = MenuIcon::Timer;
            break;
        }
        case E::Offline:
            Owner->MenuGen++;
            if (ToldOffline)
                return;
            ToldOffline = true;
            k.Accent = RaCards::kAmber;
            k.Header = "Offline";
            k.Title = "Offline softcore";
            k.Line = e.Text.empty() ? "No connection: unlocks are kept and sent later" : e.Text;
            k.Icon = MenuIcon::Offline;
            break;
        case E::Reconnected:
            Owner->MenuGen++;
            if (!ToldOffline)
                return;
            ToldOffline = false;
            k.Accent = RaCards::kGreen;
            k.Header = "Back online";
            k.Title = "Connected to RetroAchievements";
            k.Line = "What was kept offline is sent now";
            k.Icon = MenuIcon::Online;
            break;
        case E::ServerError:
            if (std::find(ToldErrors.begin(), ToldErrors.end(), e.Text) != ToldErrors.end())
                return;
            ToldErrors.push_back(e.Text);
            k.Accent = RaCards::kRed;
            k.Header = "RetroAchievements";
            k.Title = "Server error";
            k.Line = e.Text;
            k.Icon = MenuIcon::Offline;
            break;
        case E::SyncResult:
        {
            Owner->MenuGen++;
            Owner->SyncSent = e.Sent;
            Owner->SyncRefused = e.Refused;
            Owner->SyncLeft = e.Left;
            Owner->SyncGen++;
            if (!e.Sent && !e.Refused && !e.Left)
                return;
            k.Accent = e.Success ? RaCards::kGreen : RaCards::kAmber;
            k.Header = "Synced";
            k.Title = MenuLang::Count(e.Sent, "%d unlock sent", "%d unlocks sent");
            if (e.Refused || e.Left)
            {
                k.Line = (e.Refused ? MenuLang::F("%d refused", e.Refused) : std::string()) +
                         (e.Refused && e.Left ? " \xC2\xB7 " : "") + (e.Left ? MenuLang::F("%d still waiting", e.Left) : std::string());
            }
            k.Icon = MenuIcon::Online;
            break;
        }
        case E::ApprovalChanged:
            // (the notice follows the verdict wherever it is drawn: the pages refresh, no card)
            Owner->MenuGen++;
            return;
        case E::HardcoreChanged:
            Owner->MenuGen++;
            if (e.Success || Paused)
                return;     // (on: the game starts over and its card says so; from the menu: its toast)
            k.Header = "Hardcore off";
            k.Title = "Softcore from now on";
            if (!e.Reason.empty())
                k.Line = e.Reason;
            k.Icon = MenuIcon::Lock;
            break;
        case E::LoggedOut:
            Owner->MenuGen++;
            // (from the menu: it says so itself)
            if (Paused)
                return;
            k.Header = "RetroAchievements";
            k.Title = "Logged out";
            k.Icon = MenuIcon::User;
            break;
        default:
            return;
    }
    QueueCard(std::move(c));
}

void RaUi::Impl::Box(VKRenderer& vk, int slot, int pic, float px, float py, float alpha, float srcX, float srcW, float fadeL,
                     float fadeR, float boxW)
{
    const Pic& p = Pics[pic];
    if (!p.Ready || alpha <= 0.003f || !Pipeline)
    {
        vk.SetOverlay(slot, nullptr);
        return;
    }
    // panel px -> the render's px at its scale
    const float k = 256.0f * (float)std::max(vk.GetScaleFactor(), 1) / (float)GameW;
    const float sw = srcW < 0 ? p.Tw : srcW;
    const float bw = boxW < 0 ? sw : boxW;
    VKRenderer::OverlayDraw d;
    d.Pipeline = Pipeline;
    d.Layout = Layout;
    d.Pic = pic;
    d.X = (int)lrintf(px * k);
    d.Y = (int)lrintf(py * k);
    d.W = std::max(1, (int)lrintf(bw * k));
    d.H = std::max(1, (int)lrintf(p.Th * k));
    // (on a panel picture made by the copy pass: the panel's own pixels, texel for pixel)
    d.PanelX = px;
    d.PanelY = py;
    d.PanelW = bw;
    d.PanelH = p.Th;
    d.PanelRef = (float)GameW;
    CardPush c {};
    c.Alpha = std::min(1.0f, alpha);
    c.Sharp[0] = (float)d.W / std::max(sw, 1.0f);
    c.Sharp[1] = (float)d.H / std::max(p.Th, 1.0f);
    c.Src[0] = srcX;
    c.Src[1] = 0;
    c.Src[2] = sw;
    c.Src[3] = p.Th;
    c.Fade[0] = fadeL;
    c.Fade[1] = fadeR;
    // (quantised: the line keys see a change only when the picture moves visibly)
    c.Alpha = floorf(c.Alpha * 255.0f + 0.5f) / 255.0f;
    d.PushBytes = sizeof(c);
    memcpy(d.Push, &c, sizeof(c));
    vk.SetOverlay(slot, &d);
}

void RaUi::Impl::Clear(VKRenderer& vk)
{
    for (int s = kSlotCard; s < kSlotEnd; s++)
        vk.SetOverlay(s, nullptr);
}

void RaUi::Impl::Step(VKRenderer& vk, RaSource& src, double now)
{
    // ---- the pictures the worker finished ----
    std::vector<Done> done;
    {
        std::lock_guard<std::mutex> lk(Mu);
        done.swap(Results);
    }
    for (Done& d : done)
    {
        if (!Cards.empty() && Cards.front().Tag == d.Tag)
        {
            CardItem& c = Cards.front();
            const int base = kPicCard + c.Set * 3;
            Upload(vk, base, d);
            c.Lay = d.Lay;
            c.Strips = 0;
            for (int part = 0; part < 2; part++)
                if (!d.Strip[part].Rgba.empty() && Upload(vk, base + 1 + part, d.Strip[part]))
                {
                    c.Strips |= 1 << part;
                    c.StripBase[part] = d.StripBase[part];
                }
            c.Drawn = true;
            c.Tag = 0;
            continue;
        }
        if (Pill.Tag == d.Tag)
        {
            Upload(vk, kPicPill, d);
            Pill.Tag = 0;
            continue;
        }
        for (Badge& b : Challenges)
            if (b.Tag == d.Tag)
            {
                Upload(vk, b.Pic, d);
                b.Tag = 0;
            }
        for (TrackerBox& t : Trackers)
            if (t.Tag == d.Tag)
            {
                Upload(vk, t.Pic, d);
                t.Tag = 0;
            }
    }

    const float S = this->S;
    // (the card's room: RaCards.h, the gameplay pictures' sizes)
    const float maxW = std::min(UnitsW * RaCards::kCardFrac, RaCards::kCardMaxW);
    const uint32_t accent = AccentNow();

    // ---- the card ----
    while (!Cards.empty())
    {
        CardItem& c = Cards.front();
        if (!c.Front)
        {
            c.Front = true;
            c.Since = now;
            c.Set = NextSet;
            NextSet ^= 1;
        }
        if (!c.Drawn && !c.Tag)
        {
            // its picture: once the badge is there, or after a short wait without it
            std::shared_ptr<const Picture> pic;
            const bool have = BadgeOf(src, c.BadgeUrl, pic);
            if (have || c.BadgeUrl.empty() || now - c.Since >= kBadgeWait)
            {
                c.Spec.Pic = pic;
                c.HasBadge = have;
                c.Tag = SubmitCard(c.Spec, maxW);
            }
        }
        break;
    }
    // the front card goes up once its pictures are all there
    if (!Cards.empty())
    {
        CardItem& c = Cards.front();
        if (!CardUp && c.Drawn)
        {
            CardUp = true;
            c.Start = now;
            c.End = 0;
            if (c.Chime && Audio && !FastForward && ChimeMade.load(std::memory_order_acquire) && !Chime.empty())
                Audio->PlayCue(Chime.data(), (int)Chime.size());
        }
        if (CardUp)
        {
            // its time: 6 s, 3 s while others wait
            const double hold = Cards.size() > 1 ? kCardHoldBusy : kCardHold;
            if (!c.End || (Cards.size() > 1 && c.End > c.Start + kCardHoldBusy))
                c.End = c.Start + std::max(hold, (double)(kCardIn + kCardOut));
            // a badge late for a card already up: drawn again with it
            if (!c.HasBadge && !c.BadgeUrl.empty() && !c.Tag && now - c.BadgeAsk > 0.25)
            {
                c.BadgeAsk = now;
                std::shared_ptr<const Picture> pic;
                if (BadgeOf(src, c.BadgeUrl, pic))
                {
                    c.HasBadge = true;
                    c.Spec.Pic = pic;
                    c.Tag = SubmitCard(c.Spec, maxW);
                }
            }
            const float t = (float)(now - c.Start);
            if (now >= c.End)
            {
                Cards.pop_front();
                CardUp = false;
                vk.SetOverlay(kSlotCard, nullptr);
                vk.SetOverlay(kSlotTitle, nullptr);
                vk.SetOverlay(kSlotLine, nullptr);
            }
            else
            {
                float vis = MenuAnim::Ease(t / kCardIn);
                vis = std::min(vis, MenuAnim::Clamp01((float)(c.End - now) / kCardOut));
                const int base = kPicCard + c.Set * 3;
                const float cw = Pics[base].Tw;
                const float restX = (float)GameW - kMargin * S - cw;
                const float x = restX + (1.0f - vis) * (cw + kMargin * S);
                const float y = kMargin * S;
                Box(vk, kSlotCard, base, x, y, vis);
                for (int part = 0; part < 2; part++)
                {
                    const int slot = part ? kSlotLine : kSlotTitle;
                    const RaCards::CardText& tx = part ? c.Lay.Line : c.Lay.Title;
                    if (!(c.Strips & (1 << part)) || !Pics[base + 1 + part].Ready)
                    {
                        vk.SetOverlay(slot, nullptr);
                        continue;
                    }
                    const float excess = tx.TextW - tx.W;
                    const float shift = Ticker(excess, t - kCardIn);
                    const float fl = std::min(16.0f, shift) / tx.W, fr = std::min(16.0f, excess - shift) / tx.W;
                    Box(vk, slot, base + 1 + part, x + tx.X * S, y + (tx.Baseline - c.StripBase[part]) * S, vis,
                        shift * S, tx.W * S, fl, fr);
                }
            }
        }
    }
    // a leaderboard sent with no answer from the server: the score alone
    for (size_t i = 0; i < Submitted.size();)
    {
        if (now - Submitted[i].At < 3.0)
        {
            i++;
            continue;
        }
        CardItem c;
        c.Spec.Accent = accent;
        c.Spec.Header = "Leaderboard";
        c.Spec.Title = Submitted[i].Title;
        c.Spec.Line = "Submitted";
        c.Spec.Chip = Submitted[i].Value;
        c.Spec.ChipColour = accent;
        c.Spec.Icon = MenuIcon::Timer;
        QueueCard(std::move(c));
        Submitted.erase(Submitted.begin() + (long)i);
    }

    // ---- the pill ----
    if (Pill.On)
    {
        if (!Pill.HasBadge && !Pill.BadgeUrl.empty())
        {
            std::shared_ptr<const Picture> pic;
            if (BadgeOf(src, Pill.BadgeUrl, pic))
            {
                Pill.HasBadge = true;
                Pill.Dirty = true;
            }
        }
        // (a value that moves every frame is drawn at most ten times a second)
        if (Pill.Dirty && !Pill.Tag && now - Pill.DrawnAt >= 0.1)
        {
            Pill.Dirty = false;
            Pill.DrawnAt = now;
            std::shared_ptr<const Picture> pic;
            BadgeOf(src, Pill.BadgeUrl, pic);
            const std::string value = Pill.Value;
            const float pct = Pill.Percent;
            Pill.Tag = Submit([pic, value, pct, accent](MenuDrawList& l, float& w, float& h)
            {
                RaCards::DrawPill(l, pic, value, pct, accent, w, h);
            });
        }
        const double end = Pill.HideAt ? Pill.HideAt : Pill.Changed + kPillHold;
        if (now >= end + kPillOut)
        {
            Pill.On = false;
            Pill.Id = 0;
            vk.SetOverlay(kSlotPill, nullptr);
        }
        else
        {
            const float e = MenuAnim::Ease((float)(now - Pill.Start) / kPillIn);
            float a = e;
            if (now > end)
                a *= 1.0f - (float)(now - end) / kPillOut;
            const Pic& p = Pics[kPicPill];
            const float x = ((float)GameW - p.Tw) * 0.5f;
            const float y = (float)GameH - kBottomMargin * S - p.Th + kPillRise * S * (1.0f - e);
            Box(vk, kSlotPill, kPicPill, x, y, a);
        }
    }

    // ---- the challenge badges ----
    {
        float yUnits = 0;
        int i = 0;
        for (auto it = Challenges.begin(); it != Challenges.end();)
        {
            Badge& b = *it;
            if (b.EndAt && now >= b.EndAt + kBadgeOut)
            {
                if (b.Pic >= 0)
                    Pics[b.Pic].Ready = false;
                it = Challenges.erase(it);
                continue;
            }
            ++it;
        }
        // the pictures in the column's order
        bool used[kMaxChallenges] {};
        for (Badge& b : Challenges)
            if (b.Pic >= 0)
                used[b.Pic - kPicChallenge] = true;
        for (Badge& b : Challenges)
        {
            if (b.Pic < 0)
                for (int k = 0; k < kMaxChallenges; k++)
                    if (!used[k])
                    {
                        used[k] = true;
                        b.Pic = kPicChallenge + k;
                        Pics[b.Pic].Ready = false;
                        break;
                    }
            if (!b.HasBadge && !b.Url.empty())
            {
                std::shared_ptr<const Picture> pic;
                if (BadgeOf(src, b.Url, pic))
                {
                    b.HasBadge = true;
                    b.Dirty = true;
                }
            }
            if (b.Dirty && !b.Tag && b.Pic >= 0)
            {
                b.Dirty = false;
                std::shared_ptr<const Picture> pic;
                BadgeOf(src, b.Url, pic);
                const int outcome = b.Outcome;
                b.Tag = Submit([pic, outcome](MenuDrawList& l, float& w, float& h)
                {
                    RaCards::DrawChallenge(l, pic, outcome, w, h);
                });
            }
        }
        for (Badge& b : Challenges)
        {
            const int slot = kSlotChallenge + i;
            i++;
            if (b.Pic < 0)
            {
                vk.SetOverlay(slot, nullptr);
                continue;
            }
            const Pic& p = Pics[b.Pic];
            // glide to its place in the column
            const float target = yUnits;
            b.Y = b.Y < 0 ? target : MenuAnim::Follow(b.Y, target, 1.0f / 60.0f, 0.05f);
            yUnits += (p.Th > 0 ? p.Th / S : 58.0f) + 8.0f;
            float a = MenuAnim::Ease((float)(now - b.Start) / kBadgeIn);
            if (b.EndAt && now > b.EndAt)
                a *= 1.0f - (float)(now - b.EndAt) / kBadgeOut;
            Box(vk, slot, b.Pic, 12.0f * S, (float)GameH * 0.16f + b.Y * S, a);
        }
        for (; i < kMaxChallenges; i++)
            vk.SetOverlay(kSlotChallenge + i, nullptr);
    }

    // ---- the leaderboard boxes ----
    {
        for (auto it = Trackers.begin(); it != Trackers.end();)
        {
            if (it->HideAt && now >= it->HideAt + kTrackerFade)
            {
                if (it->Pic >= 0)
                    Pics[it->Pic].Ready = false;
                it = Trackers.erase(it);
            }
            else
                ++it;
        }
        bool used[kMaxTrackers] {};
        for (TrackerBox& t : Trackers)
            if (t.Pic >= 0)
                used[t.Pic - kPicTracker] = true;
        float yUp = kBottomMargin * S;
        int i = 0;
        for (TrackerBox& t : Trackers)
        {
            if (t.Pic < 0)
                for (int k = 0; k < kMaxTrackers; k++)
                    if (!used[k])
                    {
                        used[k] = true;
                        t.Pic = kPicTracker + k;
                        Pics[t.Pic].Ready = false;
                        break;
                    }
            // (a running time changes every frame: drawn at most 30 times a second)
            if (t.Dirty && !t.Tag && t.Pic >= 0 && now - t.DrawnAt >= 1.0 / 30.0)
            {
                t.Dirty = false;
                t.DrawnAt = now;
                const std::string v = t.Value;
                t.Tag = Submit([v, accent](MenuDrawList& l, float& w, float& h)
                {
                    RaCards::DrawTracker(l, v, accent, w, h);
                });
            }
            const int slot = kSlotTracker + i;
            i++;
            if (t.Pic < 0)
            {
                vk.SetOverlay(slot, nullptr);
                continue;
            }
            const Pic& p = Pics[t.Pic];
            float a = MenuAnim::Clamp01((float)(now - t.Start) / kTrackerFade);
            if (t.HideAt)
                a = std::min(a, 1.0f - MenuAnim::Clamp01((float)(now - t.HideAt) / kTrackerFade));
            yUp += p.Th;
            Box(vk, slot, t.Pic, (float)GameW - kMargin * S - p.Tw, (float)GameH - yUp, a);
            yUp += 8.0f * S;
        }
        for (; i < kMaxTrackers; i++)
            vk.SetOverlay(kSlotTracker + i, nullptr);
    }
}

// ---- RaUi ----

RaUi::RaUi() : I(new Impl) {}

RaUi::~RaUi()
{
    if (I && I->Worker.joinable())
    {
        {
            std::lock_guard<std::mutex> lk(I->Mu);
            I->Quit = true;
        }
        I->Cv.notify_all();
        I->Worker.join();
    }
    if (I && I->Builder.joinable())
        I->Builder.join();
}

void RaUi::Init(RaClient* ra, MenuGfx& gfx, VKRenderer& vk, AudioOut* audio, const std::string& gameTitle)
{
    Impl& M = *I;
    M.Owner = this;
    M.Gfx = &gfx;
    M.Audio = audio;
    const char* fake = getenv("MELONDS_NANO_RAUI_FAKE");
    if (fake && fake[0] == '1')
    {
        auto* f = new FakeSource(FakeEvents, gameTitle);
        Src.reset(f);
        Ra = nullptr;
        // the session's opening cards
        f->Push(f->MakeEvent(RaClient::Event::LoginOk));
        f->Events.back().Title = f->Name;
        f->Events.back().Points = 12345;
        f->Events.back().BadgeUrl = "fake:avatar";
        f->Push(f->StartEvent());
        fprintf(stderr, "ra-ui: the test mode's made up session (MELONDS_NANO_RAUI_FAKE=1), cards on sys.gammaos.melonds_nano.ra_ui_test\n");
    }
    else if (ra)
    {
        Ra = ra;
        Src.reset(new ClientSource(*ra));
    }
    else
        return;

    // the DS top screen's panel and where on it
    M.Panel = gfx.PanelOfScreen(0);
    gfx.GameRect(M.Panel, M.GameX, M.GameY, M.GameW, M.GameH);
    M.GameW = std::max(M.GameW, 1);
    M.GameH = std::max(M.GameH, 1);
    const MenuUnits& u = gfx.Units(M.Panel);
    M.S = u.PxPerUnit > 0 ? u.PxPerUnit : 1.0f;
    M.UnitsW = (float)M.GameW / M.S;
    M.ReadAccent();

    // the chime and the pipeline, off the frame path (the chime's few
    // milliseconds of sines were the start's)
    M.Ctx = &vk.GetScheduler().Ctx;
    M.PicLayout = vk.OverlayPictureLayout();
    const int chimeRate = audio ? audio->SampleRate() : 0;
    M.Builder = std::thread([&M, chimeRate]()
    {
        pthread_setname_np(pthread_self(), "mn-racardpipe");
        sched_param sp {};
        sched_setscheduler(0, SCHED_OTHER, &sp);
        M.MakeChime(chimeRate);
        M.ChimeMade.store(true, std::memory_order_release);
        VkDevice dev = M.Ctx->Device;
        if (!M.PicLayout)
            return;
        VkPushConstantRange range {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(CardPush)};
        VkPipelineLayoutCreateInfo pl {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &M.PicLayout;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &range;
        if (vkCreatePipelineLayout(dev, &pl, nullptr, &M.Layout) != VK_SUCCESS)
            return;
        M.VS = CreateShaderModule(*M.Ctx, ShaderBlob {kRaOverlayVS_spv, sizeof(kRaOverlayVS_spv)});
        M.FS = CreateShaderModule(*M.Ctx, ShaderBlob {kRaCardFS_spv, sizeof(kRaCardFS_spv)});
        if (!M.VS || !M.FS)
            return;
        PipelineDesc pd;
        pd.VS = M.VS;
        pd.FS = M.FS;
        pd.Layout = M.Layout;
        pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
        BlendState b;
        b.Enable = true;
        // (premultiplied pictures)
        b.SrcColor = VK_BLEND_FACTOR_ONE;
        b.DstColor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        // the image's alpha stays what the frame wrote (the planes may blend with it)
        b.WriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
        pd.Blend = {b};
        M.Pipeline = CreateGraphicsPipeline(*M.Ctx, VK_NULL_HANDLE, pd);
        M.Built = M.Pipeline != VK_NULL_HANDLE;
        if (!M.Built)
            fprintf(stderr, "ra-ui: the cards' pipeline could not be made\n");
        // the same pictures with the panel's colour matrix, should one ever be in force:
        // the matrix's set after the picture's
        if (M.Built)
            PanelColour::Register(M.Pipeline, [&M, pd, range](VkDescriptorSetLayout colourSet, PanelColour::Variant& out)
            {
                VkDevice dev = M.Ctx->Device;
                const VkDescriptorSetLayout sets[2] = {M.PicLayout, colourSet};
                VkPipelineLayoutCreateInfo pl {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
                pl.setLayoutCount = 2;
                pl.pSetLayouts = sets;
                pl.pushConstantRangeCount = 1;
                pl.pPushConstantRanges = &range;
                if (vkCreatePipelineLayout(dev, &pl, nullptr, &M.ColourLayout) != VK_SUCCESS)
                    return false;
                M.ColourFS = CreateShaderModule(*M.Ctx, ShaderBlob {kRaCardColourFS_spv, sizeof(kRaCardColourFS_spv)});
                if (!M.ColourFS)
                    return false;
                PipelineDesc cd = pd;
                cd.FS = M.ColourFS;
                cd.Layout = M.ColourLayout;
                M.ColourPipeline = CreateGraphicsPipeline(*M.Ctx, VK_NULL_HANDLE, cd);
                out.Pipeline = M.ColourPipeline;
                out.Layout = M.ColourLayout;
                out.SetIndex = 1;
                return M.ColourPipeline != VK_NULL_HANDLE;
            });
    });
    M.Worker = std::thread([&M]() { M.WorkerMain(); });
    // the art is read by the worker now, not by the first card
    M.Submit([](MenuDrawList&, float& w, float& h) { w = h = 0; });
    M.ArtOk = true;
}

void RaUi::Shutdown(VKRenderer& vk)
{
    if (!I)
        return;
    Impl& M = *I;
    if (M.Worker.joinable())
    {
        {
            std::lock_guard<std::mutex> lk(M.Mu);
            M.Quit = true;
        }
        M.Cv.notify_all();
        M.Worker.join();
    }
    if (M.Builder.joinable())
        M.Builder.join();
    if (!M.Ctx)
        return;
    M.Clear(vk);
    for (int p = 0; p < kPicEnd; p++)
        vk.DropOverlayPicture(p);
    VkDevice dev = M.Ctx->Device;
    vk.GetScheduler().WaitIdle();
    PanelColour::Unregister(M.Pipeline);
    if (M.ColourPipeline) vkDestroyPipeline(dev, M.ColourPipeline, nullptr);
    if (M.ColourFS) vkDestroyShaderModule(dev, M.ColourFS, nullptr);
    if (M.ColourLayout) vkDestroyPipelineLayout(dev, M.ColourLayout, nullptr);
    M.ColourPipeline = VK_NULL_HANDLE;
    M.ColourFS = VK_NULL_HANDLE;
    M.ColourLayout = VK_NULL_HANDLE;
    if (M.Pipeline) vkDestroyPipeline(dev, M.Pipeline, nullptr);
    if (M.VS) vkDestroyShaderModule(dev, M.VS, nullptr);
    if (M.FS) vkDestroyShaderModule(dev, M.FS, nullptr);
    if (M.Layout) vkDestroyPipelineLayout(dev, M.Layout, nullptr);
    M.Pipeline = VK_NULL_HANDLE;
    M.VS = M.FS = VK_NULL_HANDLE;
    M.Layout = VK_NULL_HANDLE;
    M.Ctx = nullptr;
    Busy = false;
}

void RaUi::Pump()
{
    if (!Src)
        return;
    Impl& M = *I;
    if (Fake())
        static_cast<FakeSource*>(Src.get())->Tick();
    RaClient::Event e;
    int n = 0;
    while (n < 64 && Src->PendingEvents() && Src->TakeEvent(e))
    {
        if (getenv("MELONDS_NANO_RA_LOG"))
            fprintf(stderr, "ra-ui: event %d \"%s\" \"%s\"\n", (int)e.What, e.Title.c_str(), e.Text.c_str());
        M.Event(e, *Src);
        n++;
    }
    if (n)
        Busy = true;
}

bool RaUi::TestRestartRow() const
{
    return Fake() && static_cast<const FakeSource*>(Src.get())->RestartRow;
}

void RaUi::LoginAsked()
{
    LoginFromMenu = true;
    LoginResult = 0;
    LoginWhy.clear();
}

void RaUi::Frame(VKRenderer& vk, bool fastForward)
{
    if (!Src || !I->ArtOk)
    {
        // (no session to show: what waits is taken and dropped)
        if (Src)
        {
            RaClient::Event e;
            while (Src->PendingEvents() && Src->TakeEvent(e)) {}
        }
        Busy = false;
        return;
    }
    Impl& M = *I;
    M.FastForward = fastForward;
    if (M.Paused)
        return;
    const double now = NowS();
    if (Fake())
    {
        // the test mode's hook, four times a second
        if (now - M.TestCheck >= 0.25)
        {
            M.TestCheck = now;
            if (!M.TestProp)
                M.TestProp = __system_property_find("sys.gammaos.melonds_nano.ra_ui_test");
            if (M.TestProp)
            {
                uint32_t serial = M.TestSerial;
                const timespec none {0, 0};
                if (!M.TestSerial || __system_property_wait(M.TestProp, M.TestSerial, &serial, &none))
                {
                    const std::string v = GetProp("sys.gammaos.melonds_nano.ra_ui_test");
                    M.TestSerial = serial ? serial : 1;
                    if (!v.empty())
                    {
                        SetProp("sys.gammaos.melonds_nano.ra_ui_test", "");
                        fprintf(stderr, "ra-ui: test %s\n", v.c_str());
                        static_cast<FakeSource*>(Src.get())->Fire(v);
                    }
                }
            }
        }
    }
    Pump();
    M.Step(vk, *Src, now);
    bool jobs;
    {
        std::lock_guard<std::mutex> lk(M.Mu);
        jobs = !M.Jobs.empty() || !M.Results.empty();
    }
    Busy = Fake() || !M.Cards.empty() || M.Pill.On || !M.Challenges.empty() || !M.Trackers.empty() ||
           !M.Submitted.empty() || jobs;
    if (!Busy)
        M.Clear(vk);
}

void RaUi::Notice(const std::string& header, const std::string& title, const std::string& line)
{
    Impl& M = *I;
    // (no card layer in this run: the log has it)
    if (!Src)
        return;
    Impl::CardItem c;
    RaCards::Card& k = c.Spec;
    k.Accent = RaCards::kAmber;
    k.Header = header;
    k.Title = title;
    k.Line = line;
    k.Icon = MenuIcon::Load;
    M.QueueCard(std::move(c));
    Busy = true;
}

void RaUi::SetStartNote(const std::string& note)
{
    I->StartNote = note;
}

void RaUi::MenuOpening(VKRenderer& vk)
{
    if (!I->Ctx)
        return;
    I->Clear(vk);
    I->Paused = true;
    I->PausedAt = NowS();
}

void RaUi::MenuClosed()
{
    Impl& M = *I;
    if (!M.Paused)
        return;
    M.Paused = false;
    // every time on screen moves on by the pause
    const double d = NowS() - M.PausedAt;
    for (Impl::CardItem& c : M.Cards)
    {
        c.Since += d;
        if (c.Start)
            c.Start += d;
        if (c.End)
            c.End += d;
    }
    M.Pill.Start += d;
    M.Pill.Changed += d;
    if (M.Pill.HideAt)
        M.Pill.HideAt += d;
    for (Impl::Badge& b : M.Challenges)
    {
        b.Start += d;
        if (b.EndAt)
            b.EndAt += d;
    }
    for (Impl::TrackerBox& t : M.Trackers)
    {
        t.Start += d;
        if (t.HideAt)
            t.HideAt += d;
    }
    for (Impl::Sent& s : M.Submitted)
        s.At += d;
    M.ReadAccent();
    Busy = true;
}

}
