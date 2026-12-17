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

#include "IngameMenu.h"
#include "Netplay.h"
#include "NetLink.h"
#include "DualDs.h"
#include "DualNet.h"
#include "DualStart.h"
#include "ScreenFx.h"

#include <ctype.h>
#include <math.h>
#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "Cheats.h"
#include "Input.h"
#include "InputMap.h"
#include "MenuLang.h"
#include "NanoProps.h"
#include "RaCards.h"
#include "RaUi.h"
#include "Settings.h"
#include "StateSlots.h"

namespace MelonNano
{

namespace
{

using namespace MenuStyle;
using MenuLang::T;
using MenuLang::F;

// the pico's key repeat: the first after 0.32 s, then every 0.07 s
constexpr float kRepeatFirst = 0.32f, kRepeatEvery = 0.07f;
// the open, the close, a page change, a value nudge (seconds)
constexpr float kOpenS = 0.22f, kCloseS = 0.16f, kPageS = 0.24f, kNudgeS = 0.16f;
// input waits until the drawer is this far in
constexpr float kInputFrom = 0.6f;
// the rows cascading in on the open: each 0.035 s after the one above, 0.2 s
// long, from 26 units to the right, while the open is younger than 0.6 s
constexpr float kCascadeStep = 0.035f, kCascadeS = 0.2f, kCascadeDx = 26.0f, kCascadeUntil = 0.6f;
// the message: in over 0.18 s rising 10 units, out from 1.9 s to 2.2 s
constexpr float kToastIn = 0.18f, kToastHold = 1.9f, kToastOut = 0.3f, kToastRise = 10.0f;
// a mapping row waits this long for a press
constexpr float kCaptureS = 5.0f;
// the layout (units; the pico's)
constexpr float kRowX = 18.0f, kRowPad = 14.0f, kRowH = 44.0f, kIconSize = 22.0f;
constexpr float kListTop = RowY0;

constexpr float A256(int v) { return (float)v / 256.0f; }

std::string Lower(std::string s)
{
    for (char& c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

// "0177 - Sonic Rush (USA) (En,Ja)" -> "Sonic Rush"
std::string CleanName(const std::string& in)
{
    std::string s = in;
    size_t i = 0;
    while (i < s.size() && isdigit((unsigned char)s[i]))
        i++;
    if (i > 0 && i + 3 <= s.size() && s.compare(i, 3, " - ") == 0)
        s = s.substr(i + 3);
    for (;;)
    {
        while (!s.empty() && isspace((unsigned char)s.back()))
            s.pop_back();
        if (s.empty() || (s.back() != ')' && s.back() != ']'))
            break;
        const char open = s.back() == ')' ? '(' : '[';
        const size_t at = s.rfind(open);
        if (at == std::string::npos || at == 0)
            break;
        s.erase(at);
    }
    while (!s.empty() && isspace((unsigned char)s.back()))
        s.pop_back();
    return s.empty() ? in : s;
}

// the brightness the menu sets: the backlight now, the shared setting and the
// system's own value on a worker (a property write and the settings command
// take long), only the newest of several quick changes
class Backlight
{
public:
    static Backlight& Get()
    {
        static Backlight b;
        return b;
    }
    // 8..255, as persist.gammaos.nano.brightness holds it
    void Set(int level)
    {
        level = std::clamp(level, 8, 255);
        WriteNodes(level);
        Settings::SetGlobal("persist.gammaos.nano.brightness", std::to_string(level));
        std::lock_guard<std::mutex> lk(M);
        Wanted = level;
        if (!Worker.joinable())
            Worker = std::thread([this] { Run(); });
        Cv.notify_one();
    }
    ~Backlight()
    {
        {
            std::lock_guard<std::mutex> lk(M);
            Quit = true;
        }
        Cv.notify_one();
        if (Worker.joinable())
            Worker.join();
    }

private:
    // every backlight of the device (both panels of a dual screen one), scaled to each node's range
    static void WriteNodes(int level)
    {
        DIR* d = opendir("/sys/class/backlight");
        if (!d)
            return;
        while (dirent* e = readdir(d))
        {
            if (e->d_name[0] == '.')
                continue;
            const std::string base = std::string("/sys/class/backlight/") + e->d_name;
            int maxv = 255;
            if (FILE* f = fopen((base + "/max_brightness").c_str(), "r"))
            {
                if (fscanf(f, "%d", &maxv) != 1 || maxv <= 0)
                    maxv = 255;
                fclose(f);
            }
            const int v = std::max(1, level * maxv / 255);
            const int fd = open((base + "/brightness").c_str(), O_WRONLY | O_CLOEXEC);
            if (fd >= 0)
            {
                char b[16];
                const int n = snprintf(b, sizeof(b), "%d", v);
                if (write(fd, b, n) < 0) {}
                close(fd);
            }
        }
        closedir(d);
    }
    void Run()
    {
        pthread_setname_np(pthread_self(), "mn-backlight");
        sched_param sp {};
        sched_setscheduler(0, SCHED_OTHER, &sp);    // (the settings command must not inherit a real time level)
        std::unique_lock<std::mutex> lk(M);
        for (;;)
        {
            Cv.wait(lk, [this] { return Wanted >= 0 || Quit; });
            if (Quit)
                return;
            const int level = Wanted;
            Wanted = -1;
            lk.unlock();
            // the system's screen brightness, which it sets the panels to again after the game
            const pid_t pid = fork();
            if (pid == 0)
            {
                char v[16];
                snprintf(v, sizeof(v), "%d", level);
                execl("/system/bin/settings", "settings", "put", "system", "screen_brightness", v, (char*)nullptr);
                _exit(127);
            }
            if (pid > 0)
                waitpid(pid, nullptr, 0);
            lk.lock();
        }
    }
    std::mutex M;
    std::condition_variable Cv;
    std::thread Worker;
    int Wanted = -1;
    bool Quit = false;
};

const char* const kMonths[12] = {"January", "February", "March", "April", "May", "June", "July", "August",
                                 "September", "October", "November", "December"};
const char* const kLanguages[6] = {"Japanese", "English", "French", "German", "Italian", "Spanish"};
// the DS's 16 favourite colours, in its order
const char* const kDsColours[16] = {"Grey", "Brown", "Red", "Pink", "Orange", "Yellow", "Lime", "Green",
                                    "Dark green", "Sea green", "Turquoise", "Blue", "Dark blue", "Purple",
                                    "Violet", "Magenta"};

}

void IngameMenu::Init(const Env& env)
{
    E = env;
    // the game's own title (from its banner) as it is, else the file's name cleaned up
    GameName = !env.GameTitle.empty() ? env.GameTitle : CleanName(env.FileName);
    for (int i = 0; i < 10; i++)
    {
        SlotImage[i] = NoImage;
        SlotImageStale[i] = true;
    }
    // the capture switches (see IngameMenu.h), read once
    if (const char* s = getenv("MELONDS_NANO_MENU_SLOW"); s && atof(s) > 1.0)
        TimeScale = 1.0f / (float)atof(s);
    if (const char* c = getenv("MELONDS_NANO_MENU_COLOUR"); c && isdigit((unsigned char)c[0]))
        ColourForced = std::clamp(atoi(c), 0, NumColours - 1);
    if (TimeScale != 1.0f || ColourForced >= 0)
        fprintf(stderr, "menu: captures: the motion at x%.3f, colour %d (-1: the setting's)\n", TimeScale, ColourForced);
    // The header's clock: the first time turned into local time reads the time
    // zone from the system's files (8-10 ms on the RG DS Plus), which made the
    // menu's first frame late. Read once now, on a helper thread of its own
    std::thread([]()
    {
        pthread_setname_np(pthread_self(), "mn-menu-tz");
        sched_param sp {};
        sched_setscheduler(0, SCHED_OTHER, &sp);
        const time_t now = time(nullptr);
        struct tm t;
        localtime_r(&now, &t);
        // (and the menu's words in the system's language, MenuLang.h)
        MenuLang::Prefetch();
    }).detach();
}

int IngameMenu::Colour() const
{
    if (ColourForced >= 0)
        return ColourForced;
    return std::clamp(Settings::GetInt(Settings::Key::MenuAccent, 0), 0, NumColours - 1);
}

uint32_t IngameMenu::AccentRgb() const
{
    return MenuStyle::Accent(Colour());
}

void IngameMenu::OpenNetplay(uint32_t held)
{
    Open(held);
    // (the Netplay page over whatever was left open, as a friend joining brings it up on a Pico)
    if (Stack.empty() || Stack.back().Id != PageNetplay)
    {
        PageRef p;
        p.Id = PageNetplay;
        Stack.push_back(p);
    }
    AutoOpened = true;
    AutoTouched = false;
}

void IngameMenu::Open(uint32_t held)
{
    AutoOpened = AutoTouched = false;
    State = StShowing;
    Show = 0;
    ShowTime = 0;
    TickerT = 0;
    TickerTold = false;
    PrevHeld = held;
    RepeatKey = 0;
    Changing = false;
    NudgeRow = -1;
    NudgeT = 1;
    ToastT = 10;
    SlotsShown = 0;
    Pending = Request();
    CaptureAction = -1;
    RaHave = false;
    RaTime = 0;
    BatteryAge = 100;
    ClockMinute = -1;
    RowTickerT = 0;
    // the cheat database is read meanwhile on a helper thread: the Cheats page
    // then comes in at once (reading it there took a frame and more)
    if (E.CheatList && !RaGates())
        E.CheatList->PrefetchDatabase();
    // it opens where it was left (the page, every page's row), with no slide
    ComeBack();
    fprintf(stderr, "menu: opens on %s\n", PlaceText().c_str());
}

void IngameMenu::Close()
{
    // (a search runs only while the menu is open, and a session nobody joined ends with it:
    // a start never comes over a game being played)
    // (but a join of another console's own network goes on with the menu closed: it takes
    // up to a minute, and how it ended is said on a card)
    const bool joining = Netplay::Joining();
    if (NetFinding)
    {
        if (!joining)
            Netplay::Find(false);
        NetLink::Scan(false);
        NetFinding = false;
        NetLinks.clear();
    }
    if (Netplay::GetState() == Netplay::State::Hosting)
        Netplay::Leave();
    // (a network started for a session that is not there goes too)
    if (Netplay::GetState() != Netplay::State::Playing && !joining)
    {
        NetLinkWanted = false;
        NetLink::Restore();
    }
    // (Back while a mapping row waits for a press: the row stays as it was)
    if (CaptureAction >= 0)
    {
        fprintf(stderr, "menu: mapping %s: left as it was (Back)\n", InputMap::Label(CaptureAction));
        CaptureAction = -1;
        return;
    }
    if (State == StShowing || State == StOpen)
        State = StHiding;
}

void IngameMenu::CloseNow()
{
    CaptureAction = -1;
    if (State != StClosed)
        NoteWhereLeft();
    State = StClosed;
    Show = 0;
}

void IngameMenu::NoteWhereLeft()
{
    for (PageRef& p : Stack)
    {
        const std::vector<Row> rows = BuildRows(p);
        p.LeftOn = p.Focus >= 0 && p.Focus < (int)rows.size() ? rows[p.Focus].Label : std::string();
    }
}

void IngameMenu::ComeBack()
{
    if (Stack.empty())
        Stack.push_back(PageRef());
    // a question (a confirm page), the login or the search's keyboard is not
    // come back to: the page that asked is (the login's half typed password
    // goes, as when it is left; the search stays on the Cheats page)
    while (Stack.size() > 1 && (Stack.back().Id == PageConfirm || Stack.back().Id == PageLogin ||
                                Stack.back().Id == PageCheatSearch || Stack.back().Id == PageNickname))
    {
        if (Stack.back().Id == PageLogin)
            RaLoginLeave();
        Stack.pop_back();
    }
    // (hardcore keeps the cheats closed: not even a page of them left open before)
    if (RaGates())
        for (size_t i = 1; i < Stack.size(); i++)
            if (Stack[i].Id == PageCheats || Stack[i].Id == PageCheatFolder)
            {
                Stack.resize(i);
                break;
            }
    // the achievement lists as they are now (the first frame would take them
    // anyway): an unlock meanwhile moves a row, found again by its label below
    RaRefresh(true);
    for (PageRef& p : Stack)
    {
        const std::vector<Row> rows = BuildRows(p);
        const int n = (int)rows.size();
        // the row left, found by its label when the list changed under it (the
        // one of that name nearest to where it was), else the place it had
        if (!p.LeftOn.empty() && (p.Focus < 0 || p.Focus >= n || rows[p.Focus].Label != p.LeftOn))
        {
            int best = -1;
            for (int i = 0; i < n; i++)
                if (!rows[i].Header && rows[i].Label == p.LeftOn && (best < 0 || abs(i - p.Focus) < abs(best - p.Focus)))
                    best = i;
            if (best >= 0)
                p.Focus = best;
        }
        p.Focus = std::clamp(p.Focus, 0, std::max(0, n - 1));
        // (a group's name takes no focus: the row under it does)
        while (p.Focus + 1 < n && rows[p.Focus].Header)
            p.Focus++;
        KeepInView(p, n);
        // the focus and the scroll stand where they are, no glide
        p.FocusYSet = false;
    }
}

std::string IngameMenu::PlaceText() const
{
    if (Stack.empty())
        return "nothing";
    return "\"" + Title(Stack.back()) + "\", row " + std::to_string(Stack.back().Focus) + " \"" + FocusLabel() + "\"";
}

const std::string& IngameMenu::ClockText()
{
    const time_t now = time(nullptr);
    const int64_t minute = (int64_t)now / 60;
    if (minute != ClockMinute)
    {
        ClockMinute = minute;
        // the home's 12 / 24 hour choice (its mirror of the system setting, 1 = 12 hour)
        Clock12 = GetProp("persist.gammaos.nano.clock12", "0") == "1";
        struct tm t;
        localtime_r(&now, &t);
        char b[48];     // (room for the AM / PM of any language)
        if (Clock12)
            snprintf(b, sizeof(b), "%d:%02d %s", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min, T(t.tm_hour < 12 ? "AM" : "PM"));
        else
            snprintf(b, sizeof(b), "%02d:%02d", t.tm_hour, t.tm_min);
        Clock = b;
    }
    return Clock;
}

void IngameMenu::Toast(const std::string& text)
{
    // (an English message in the system's language; one made with MenuLang::F() is already)
    ToastText = T(text);
    ToastT = 0;
}

void IngameMenu::SlotChanged(int slot)
{
    if (slot >= 0 && slot < 10)
        SlotImageStale[slot] = true;
}

std::string IngameMenu::Title(const PageRef& p) const
{
    switch (p.Id)
    {
        case PageTop: return GameName;
        case PageDisplay: return "Display";
        case PageSound: return "Sound";
        case PageControls: return "Controls";
        case PagePerformance: return "Performance";
        case PageSystem: return "System";
        case PageCheats: return "Cheats";
        case PageCheatFolder:
            if (p.Arg == -2)
                return "Your codes";
            if (E.CheatList && p.Arg >= 0 && p.Arg < (int)E.CheatList->Folders().size())
                return E.CheatList->Folders()[p.Arg].Name;
            return "Cheats";
        case PageConfirm:
            if (p.Arg == ConfirmPowerOff || p.Arg == ConfirmReboot)
                return p.Arg == ConfirmPowerOff ? "Power Off" : "Reboot";
            return p.Arg == ConfirmHardcore ? "Hardcore" : p.Arg == ConfirmLogout ? "Log out"
                 : p.Arg == ConfirmSoftLoad ? "Load state" : p.Arg == ConfirmDeleteAll ? "Delete all data"
                 : p.Arg == ConfirmRestartApply || p.Arg == ConfirmConsoleRestart ? "Restart to apply" : "Per-Game Override";
        case PageCheatSearch: return "Search cheats";
        case PageNickname: return "Nickname";
        case PageMapButtons: return "Button Mapping";
        case PageMapHotkeys: return "Hotkeys";
        case PageNetplay: return "Netplay";
        default: return RaTitle(p);
    }
}

std::string IngameMenu::TitleShown(const PageRef& p) const
{
    // the game's, a cheat folder's and a leaderboard's own names as they are
    if (p.Id == PageTop || (p.Id == PageCheatFolder && p.Arg != -2) || p.Id == PageRankings)
        return Title(p);
    return T(Title(p));
}

bool IngameMenu::ConsoleChanges() const
{
    // (a DSi only title is a DSi whatever the row says, DsiMode.h)
    const std::string v = Settings::Get(Settings::Key::Console);
    const int wanted = E.AutoDsi || v == "dsi" ? 1 : 0;
    return wanted != E.Console;
}

bool IngameMenu::BiosChanges() const
{
    return Settings::GetBool(Settings::Key::DsBios, false) != E.DsBiosAsked;
}

std::vector<IngameMenu::Row> IngameMenu::BuildRows(const PageRef& p)
{
    std::vector<Row> rows;
    auto action = [&](const char* label, int act, MenuIcon icon = MenuIcon::Count)
    {
        Row r;
        r.Kind = RowKind::Action;
        r.Label = label;
        r.Action = act;
        r.Icon = icon;
        rows.push_back(std::move(r));
        return &rows.back();
    };
    auto link = [&](const char* label, int page, MenuIcon icon = MenuIcon::Count, int arg = 0)
    {
        Row r;
        r.Kind = RowKind::Link;
        r.Label = label;
        r.Link = page;
        r.LinkArg = arg;
        r.Icon = icon;
        rows.push_back(std::move(r));
        return &rows.back();
    };
    auto info = [&](const char* label, const std::string& text)
    {
        Row r;
        r.Kind = RowKind::Info;
        r.Label = label;
        r.Text = text;
        rows.push_back(std::move(r));
        return &rows.back();
    };
    // a setting from a list of choices; a stored value not in the list is shown as it is
    auto choice = [&](const char* label, const char* key, std::vector<std::string> shown,
                      std::vector<std::string> stored, bool restart)
    {
        Row r;
        r.Kind = RowKind::Value;
        r.Label = label;
        r.Restart = restart;
        const std::string now = Settings::Get(key);
        int idx = -1;
        for (size_t i = 0; i < stored.size(); i++)
            if (stored[i] == now)
                idx = (int)i;
        if (idx < 0)
        {
            // (not one of the choices: a value set by hand, kept until changed)
            shown.push_back(now.empty() ? "Default" : now);
            stored.push_back(now);
            idx = (int)stored.size() - 1;
        }
        r.Choices = shown;
        r.Index = idx;
        const std::string k = key;
        r.Change = [k, stored, idx](int dir)
        {
            const int n = (int)stored.size();
            const int next = ((idx + dir) % n + n) % n;
            Settings::Set(k, stored[next]);
        };
        rows.push_back(std::move(r));
        return &rows.back();
    };
    auto toggle = [&](const char* label, const char* key, bool restart)
    {
        Row r;
        r.Kind = RowKind::Value;
        r.Label = label;
        r.Restart = restart;
        const bool on = Settings::GetBool(key);
        r.Choices = {"Off", "On"};
        r.Index = on ? 1 : 0;
        const std::string k = key;
        r.Change = [k, on](int) { Settings::SetBool(k, !on); };
        rows.push_back(std::move(r));
        return &rows.back();
    };
    // a percentage in steps of 5, its ends not wrapping
    auto percent = [&](const char* label, int pct, std::function<void(int)> set)
    {
        Row r;
        r.Kind = RowKind::Value;
        r.Label = label;
        r.Percent = true;
        r.Wrap = false;
        pct = std::clamp(pct, 0, 100);
        r.Text = std::to_string(pct) + "%";
        r.Change = [pct, set](int dir)
        {
            const int next = std::clamp((pct + dir * 5) / 5 * 5, 0, 100);
            if (next != pct)
                set(next);
        };
        rows.push_back(std::move(r));
        return &rows.back();
    };
    auto restartRow = [&]()
    {
        if (Settings::RestartPending() || (E.Ra && E.Ra->TestRestartRow()))
            action("Restart game to apply", ActRestartApply, p.Id == PageTop ? MenuIcon::Reset : MenuIcon::Count);
    };

    switch (p.Id)
    {
        case PageTop:
        {
            action("Resume", ActResume, MenuIcon::Play);
            auto slotText = [this](int s)
            {
                std::string t = s == 9 ? std::string(T("Auto")) : F("Slot %d", s);
                const StateSlots::Info in = E.Slots ? E.Slots->Get(s) : StateSlots::Info {};
                if (E.Slots && !in.Used)
                    t = F("%s (empty)", t.c_str());
                else if (in.Console >= 0 && in.Console != E.Console)
                    t += in.Console == 1 ? " (DSi)" : " (DS)";
                return t;
            };
            Row* r = action("Save state", ActSave, MenuIcon::Save);
            r->SlotRow = true;
            r->Text = slotText(SlotSel);
            r = action("Load state", ActLoad, MenuIcon::Load);
            r->SlotRow = true;
            r->Text = slotText(SlotSel);
            if (RaGates())
            {
                // hardcore: no state is loaded in it; A asks to go softcore first
                r->Action = ActRaSoftLoad;
                if (!E.Slots || E.Slots->Get(SlotSel).Used)
                    r->Text = slotText(SlotSel) + " \xC2\xB7 " + T("ends hardcore");
            }
            RaTopRow(rows);
            link("Display", PageDisplay, MenuIcon::Display);
            link("Sound", PageSound, MenuIcon::Sound);
            link("Controls", PageControls, MenuIcon::Controls);
            link("Performance", PagePerformance, MenuIcon::Performance);
            link("System", PageSystem, MenuIcon::System);
            r = link("Netplay", PageNetplay, MenuIcon::Play);
            if (Netplay::GetState() == Netplay::State::Playing || (DualDs::Active() && DualNet::Active()))
                r->Text = T("Playing");
            else if (Netplay::GetState() == Netplay::State::Hosting)
                r->Text = T("Hosting");
            r = link("Cheats", PageCheats, MenuIcon::Cheats);
            if (E.CheatList && E.CheatList->OnCount() > 0)
                r->Text = F("%d on", E.CheatList->OnCount());
            if (RaGates())
            {
                // hardcore: no cheat runs, the page stays closed
                r->Kind = RowKind::Action;
                r->Action = ActRaOffCheats;
                r->Dim = true;
                r->Text = "Off in hardcore";
            }
            if (Settings::OverrideUnreadable())
            {
                r = action("Per-Game Override", ActOverride, MenuIcon::Override);
                r->Text = "Unreadable";
            }
            else
                action(Settings::OverrideActive() ? "Delete Per-Game Override" : "Create Per-Game Override", ActOverride,
                       MenuIcon::Override);
            action("Restart game", ActRestart, MenuIcon::Reset);
            action("Exit game", ActExit, MenuIcon::Exit);
            restartRow();
            break;
        }
        case PageDisplay:
        {
            choice("3D resolution", Settings::Key::Scale, {"1x", "2x", "3x", "4x", "5x", "6x", "7x", "8x"},
                   {"1", "2", "3", "4", "5", "6", "7", "8"}, false);
            toggle("Swap screens", Settings::Key::SwapScreens, false);
            // no lines between the polygons of a game's ground above 1x (Settings.h Key::SeamJoin)
            toggle("Close Polygon Seams", Settings::Key::SeamJoin, false);
            // an in-between picture on the refresh between two DS frames (MotionSmooth.h):
            // only where the panels refresh a whole number of times a DS frame
            if (E.SmoothOffered)
                toggle("Motion Smoothing (Experimental)", Settings::Key::MotionSmooth, false);
            // each DS screen at its own size on its panel (drastic-nano's rows and steps)
            toggle("Per-Screen Scale", Settings::Key::ScreenFit, false);
            if (Settings::GetBool(Settings::Key::ScreenFit))
            {
                {
                    // the top screen in tenths of a percent, Integer first, wrapping
                    Row r;
                    r.Kind = RowKind::Value;
                    r.Label = "Top Screen Scale";
                    const double pct = atof(Settings::Get(Settings::Key::TopScale).c_str());
                    r.Text = pct <= 0.0 ? std::string(T("Integer")) : F("%.1f%%", pct);
                    r.Change = [pct](int dir)
                    {
                        constexpr int kSteps = 501;     // Integer, 50.0 .. 100.0
                        int pos = pct <= 0.0 ? 0 : std::clamp((int)lround((pct - 50.0) * 10.0) + 1, 1, kSteps - 1 + 1);
                        pos = ((pos + dir) % (kSteps + 1) + kSteps + 1) % (kSteps + 1);
                        char b[24];
                        if (pos == 0)
                            snprintf(b, sizeof(b), "0");
                        else
                            snprintf(b, sizeof(b), "%.1f", 50.0 + (pos - 1) / 10.0);
                        Settings::Set(Settings::Key::TopScale, b);
                    };
                    rows.push_back(std::move(r));
                }
                std::vector<std::string> shown {"Integer"}, stored {"0"};
                for (int pct = 50; pct <= 100; pct += 5)
                {
                    shown.push_back(std::to_string(pct) + "%");
                    stored.push_back(std::to_string(pct));
                }
                choice("Bottom Screen Scale", Settings::Key::BottomScale, shown, stored, false);
            }
            {
                // the LCD screen effect (ScreenFx.h): the one in force (None while none is
                // chosen), the names in drastic-nano's order, live. Its
                // short label and wide value keep drastic-nano's long names readable
                Row r;
                r.Kind = RowKind::Value;
                r.Label = "Shader";
                r.ValueShare = 0.74f;
                const int now = ScreenFx::Resolve();
                for (int i = 0; i < ScreenFx::Count; i++)
                {
                    r.Choices.push_back(ScreenFx::Name(ScreenFx::MenuOrder(i)));
                    if (ScreenFx::MenuOrder(i) == now)
                        r.Index = i;
                }
                r.Change = [idx = r.Index](int dir)
                {
                    const int n = ScreenFx::Count;
                    Settings::Set(Settings::Key::Shader, ScreenFx::Name(ScreenFx::MenuOrder(((idx + dir) % n + n) % n)));
                };
                rows.push_back(std::move(r));
            }
            // where the shader's lines fall (ScreenFxTile.h): on the DS pixels, or on the screen's
            // own pixels, every line the same width at any scale
            choice("Shader Alignment", Settings::Key::ShaderAlign, {"Game Pixels", "Screen Pixels"}, {"0", "1"}, false);
            choice("FPS counter", Settings::Key::FpsCounter, {"Off", "FPS", "Full"}, {"0", "1", "2"}, false);
            {
                // how fast R2's fast forward runs: 110 % to 300 % in steps of 10, or
                // as fast as the device goes (stored 0), as drastic-nano's row
                std::vector<std::string> shown, stored;
                for (int pct = 110; pct <= 300; pct += 10)
                {
                    shown.push_back(std::to_string(pct) + "%");
                    stored.push_back(std::to_string(pct));
                }
                shown.push_back("Uncapped");
                stored.push_back("0");
                choice("Fast Forward Speed", Settings::Key::FfLimit, shown, stored, false);
            }
            {
                // the same row as drastic-nano's: persist.gammaos.nano.brightness on its
                // 0..255 scale (128 when unset) shown as level * 100 / 255 percent, a
                // press 16 levels, never below 8, the backlights set at once
                const int level = std::clamp(atoi(Settings::GetGlobal("persist.gammaos.nano.brightness", "128").c_str()), 0, 255);
                Row r;
                r.Kind = RowKind::Value;
                r.Label = "Brightness";
                r.Percent = true;
                r.Wrap = false;
                r.Text = std::to_string(level * 100 / 255) + "%";
                r.Change = [level](int dir)
                {
                    const int next = std::clamp(level + 16 * dir, 8, 255);
                    if (next != level)
                        Backlight::Get().Set(next);
                };
                rows.push_back(std::move(r));
            }
            // the pico's colours round the colour wheel from its blue, the two
            // greys last (the setting keeps each colour's place in the table)
            std::vector<std::string> names, idx;
            for (int i = 0; i < NumColours; i++)
            {
                const int c = ColourOrder[i];
                names.push_back(Colours[c].Name);
                idx.push_back(std::to_string(c));
            }
            choice("Menu colour", Settings::Key::MenuAccent, names, idx, false);
            // The power controls, as in drastic-nano's menu: the home is stopped while a
            // game holds the panels, so its own power menu cannot be reached from here.
            // The game is saved in the autosave slot first (and Quick Resume armed when on)
            if (E.PowerRows)
            {
                action("Power Off", ActPowerOff);
                action("Reboot", ActReboot);
            }
            restartRow();
            break;
        }
        case PageSound:
        {
            percent("Volume", Settings::GetInt(Settings::Key::Volume, 100), [](int pct)
            {
                Settings::SetInt(Settings::Key::Volume, pct);
            });
            choice("Audio latency", Settings::Key::AudioLatency,
                   {"2 ms", "4 ms", "6 ms", "8 ms", "12 ms", "16 ms", "24 ms", "32 ms"},
                   {"2", "4", "6", "8", "12", "16", "24", "32"}, true);
            // the DS microphone (MicIn.h), live: drastic-nano's three rows, its levels
            // (0 half, 1 unity, 2 double) and its noise gate
            toggle("Microphone", Settings::Key::Mic, false);
            choice("Mic Level", Settings::Key::MicLevel, {"0", "1", "2"}, {"0", "1", "2"}, false)->Wrap = false;
            choice("Mic Noise Gate", Settings::Key::MicGate, {"Off", "Low", "Medium", "High"}, {"0", "1", "2", "3"}, false);
            restartRow();
            break;
        }
        case PageControls:
        {
            toggle("Nintendo button layout", Settings::Key::NintendoLayout, false);
            toggle("Stick as d-pad", Settings::Key::StickDpad, false);
            choice("Touch rotation", Settings::Key::TouchRotation, {"Auto", "0", "90", "180", "270"},
                   {"-1", "0", "90", "180", "270"}, false);
            if (E.HasLid)
            {
                // drastic-nano's row: the lid closes the DS's lid first, the console sleeps
                // when it stays shut (PowerSleep.h); on unless turned off
                Row r;
                r.Kind = RowKind::Value;
                r.Label = "Physical Lid Closes DS Lid";
                r.ValueShare = 0.3f;
                const bool on = Settings::GetBool(Settings::Key::PhysLidClose, true);
                r.Choices = {"Off", "On"};
                r.Index = on ? 1 : 0;
                r.Change = [on](int) { Settings::SetBool(Settings::Key::PhysLidClose, !on); };
                rows.push_back(std::move(r));
            }
            link("Button Mapping", PageMapButtons);
            link("Hotkeys", PageMapHotkeys);
            break;
        }
        case PageMapButtons:
        case PageMapHotkeys:
        {
            // a row per DS button or per shortcut: what it is bound to, or that it waits for a press
            const bool hotkeys = p.Id == PageMapHotkeys;
            const int first = hotkeys ? InputMap::kFirstHotkey : 0;
            const int end = hotkeys ? InputMap::kNumActions : InputMap::kFirstHotkey;
            for (int a = first; a < end; a++)
            {
                Row* r = action(InputMap::Label(a), ActMapBind);
                r->MapAction = a;
                if (a == CaptureAction)
                {
                    r->Text = hotkeys ? "Press a button or a combo" : "Press a button";
                    r->ValueRgb = AccentRgb();
                }
                else
                    r->Text = InputMap::Shown(InputMap::Binding(a));
            }
            action("Reset to defaults", ActMapReset);
            info("Applies to", Settings::OverrideActive() ? "This game" : "Every game");
            break;
        }
        case PagePerformance:
        {
            static const char* const modes[3] = {"max", "stock", "powersave"};
            static const char* const shown[3] = {"Max", "Stock", "Powersave"};
            Row r;
            r.Kind = RowKind::Value;
            r.Label = "Performance mode";
            const std::string now = Perf::Current();
            int idx = 1;
            for (int i = 0; i < 3; i++)
                if (now == modes[i])
                    idx = i;
            r.Choices = {shown[0], shown[1], shown[2]};
            r.Index = idx;
            r.Change = [idx](int dir) { Perf::Set(modes[((idx + dir) % 3 + 3) % 3]); };
            rows.push_back(std::move(r));
            info("Applies to", Settings::OverrideActive() ? "This game" : "Every game");
            {
                // The device's fan, the same setting as azahar-nano, drastic-nano and the home
                // (init applies persist.gammaos.fan_mode as it changes): a fan turned on for a
                // 3DS game can be turned off again here. Always the device's, for every game.
                static const char* const kFan[4] = {"auto", "cool", "max", "off"};
                static const char* const kFanShown[4] = {"Auto", "Cool", "Max", "Off"};
                Row f;
                f.Kind = RowKind::Value;
                f.Label = "Fan";
                const std::string cur = GetProp("persist.gammaos.fan_mode", "auto");
                int fi = 0;
                for (int i = 0; i < 4; i++)
                    if (cur == kFan[i])
                        fi = i;
                f.Choices = {kFanShown[0], kFanShown[1], kFanShown[2], kFanShown[3]};
                f.Index = fi;
                f.Change = [fi](int dir) { SetProp("persist.gammaos.fan_mode", kFan[((fi + dir) % 4 + 4) % 4]); };
                rows.push_back(std::move(f));
            }
            break;
        }
        case PageSystem:
        {
            if (E.AutoDsi)
            {
                // a DSi only title: a DSi whatever is picked (DsiMode.h), nothing to choose
                info("Console", "DSi (this game needs one)");
            }
            else
            {
                // the console the game runs on (DsiMode.h): Auto says what it picks. It is this
                // game's alone: without a per-game override one is made first, so a DSi asked
                // for here never reaches the other games
                static const char* const kStored[3] = {"auto", "ds", "dsi"};
                Row r;
                r.Kind = RowKind::Value;
                r.Label = "Console";
                r.Restart = true;
                r.Choices = {"Auto (DS)", "DS", "DSi"};
                const std::string now = Settings::Get(Settings::Key::Console);
                r.Index = now == "ds" ? 1 : now == "dsi" ? 2 : 0;
                r.Change = [this, idx = r.Index](int dir)
                {
                    if (!Settings::OverrideActive())
                    {
                        if (!Settings::CreateOverride())
                        {
                            Toast("The per-game override cannot be written");
                            return;
                        }
                        Toast("Per-game override created");
                    }
                    Settings::Set(Settings::Key::Console, kStored[((idx + dir) % 3 + 3) % 3]);
                };
                rows.push_back(r);
            }
            toggle("DS BIOS files", Settings::Key::DsBios, true);
            // the emulation's timing (Settings.h Key::Accuracy): taken up when the menu closes,
            // no restart. Hardcore runs accurate whatever is set
            if (RaGates())
                info("Accuracy", "Accurate in hardcore");
            else
                choice("Accuracy", Settings::Key::Accuracy, {"Accurate", "Fast"}, {"accurate", "fast"}, false);
            {
                // (A opens the keyboard; the name goes to the game at its next start)
                Row* nick = action("Nickname", ActNickname);
                nick->Text = Settings::Get(Settings::Key::FwNickname);
                nick->ValueShare = 0.62f;
            }
            std::vector<std::string> names, vals;
            for (int i = 0; i < 6; i++)
            {
                names.push_back(kLanguages[i]);
                vals.push_back(std::to_string(i));
            }
            choice("Language", Settings::Key::FwLanguage, names, vals, true);
            names.clear();
            vals.clear();
            for (int i = 0; i < 12; i++)
            {
                names.push_back(kMonths[i]);
                vals.push_back(std::to_string(i + 1));
            }
            choice("Birthday month", Settings::Key::FwBirthMonth, names, vals, true);
            names.clear();
            vals.clear();
            for (int i = 1; i <= 31; i++)
            {
                names.push_back(std::to_string(i));
                vals.push_back(std::to_string(i));
            }
            choice("Birthday day", Settings::Key::FwBirthDay, names, vals, true);
            names.clear();
            vals.clear();
            for (int i = 0; i < 16; i++)
            {
                names.push_back(kDsColours[i]);
                vals.push_back(std::to_string(i));
            }
            choice("Favourite colour", Settings::Key::FwColor, names, vals, true);
            toggle("Use system time", Settings::Key::RtcSystemTime, true);
            // the next start of the game goes on from its autosave (AutoResume.h): read at
            // launch, so no restart; the label takes the room its short value leaves
            toggle("Auto load state on launch", Settings::Key::AutoLoad, false)->ValueShare = 0.3f;
            info("Data folder", E.DataFolder);
            restartRow();
            break;
        }
        case PageCheats:
        {
            Cheats* c = E.CheatList;
            if (c && !c->DatabaseLoaded())
            {
                c->LoadDatabase();
                CheatHitsMade = false;  // (a new list: the search's matches are made again)
            }
            // the Search row first; while a search is on, its matches are the page
            if (CheatSearchRows(p, rows))
                break;
            int shownCheats = 0;
            if (c)
            {
                const std::vector<Cheat>& list = c->List();
                for (int i = 0; i < (int)list.size(); i++)
                {
                    const Cheat& ch = list[i];
                    if (ch.Custom || ch.Folder >= 0)
                        continue;
                    Row r;
                    r.Kind = RowKind::Value;
                    r.Label = ch.Name;
                    r.Raw = true;
                    r.Choices = {"Off", "On"};
                    r.Index = ch.On ? 1 : 0;
                    r.Change = [this, c, i](int)
                    {
                        c->Toggle(i);
                        c->Save();
                        if (Pending.What == Request::None)
                            Pending.What = Request::CheatsChanged;
                    };
                    rows.push_back(std::move(r));
                    shownCheats++;
                }
                // each folder's cheats and how many are on, counted in one pass over
                // the list (a database of a thousand and more cheats in dozens of folders)
                const int nf = (int)c->Folders().size();
                std::vector<int> inFolder(nf, 0), onInFolder(nf, 0);
                for (const Cheat& ch : list)
                    if (!ch.Custom && ch.Folder >= 0 && ch.Folder < nf)
                    {
                        inFolder[ch.Folder]++;
                        onInFolder[ch.Folder] += ch.On ? 1 : 0;
                    }
                for (int f = 0; f < nf; f++)
                {
                    if (!inFolder[f])
                        continue;
                    Row* r = link(c->Folders()[f].Name.c_str(), PageCheatFolder, MenuIcon::Count, f);
                    r->Raw = true;
                    if (onInFolder[f])
                        r->Text = F("%d on", onInFolder[f]);
                    shownCheats++;
                }
                int custom = 0, customOn = 0;
                for (const Cheat& ch : list)
                    if (ch.Custom)
                    {
                        custom++;
                        customOn += ch.On ? 1 : 0;
                    }
                if (custom)
                {
                    Row* r = link("Your codes", PageCheatFolder, MenuIcon::Count, -2);
                    if (customOn)
                        r->Text = F("%d on", customOn);
                    shownCheats++;
                }
            }
            if (!shownCheats)
                info("No cheats for this game", "");
            if (c && !c->FilePath().empty())
            {
                // the player's own codes live in a text file of the user folder
                action("Read your codes again", ActCheatsReload);
                const std::string& path = c->FilePath();
                const size_t at = path.rfind("/cheats/");
                info("Your codes", at == std::string::npos ? path : path.substr(at + 1));
            }
            break;
        }
        case PageCheatFolder:
        {
            Cheats* c = E.CheatList;
            if (!c)
                break;
            const std::vector<Cheat>& list = c->List();
            for (int i = 0; i < (int)list.size(); i++)
            {
                const Cheat& ch = list[i];
                if (p.Arg == -2 ? !ch.Custom : (ch.Custom || ch.Folder != p.Arg))
                    continue;
                Row r;
                r.Kind = RowKind::Value;
                r.Label = ch.Name;
                r.Raw = true;
                r.Choices = {"Off", "On"};
                r.Index = ch.On ? 1 : 0;
                r.Change = [this, c, i](int)
                {
                    c->Toggle(i);
                    c->Save();
                    if (Pending.What == Request::None)
                        Pending.What = Request::CheatsChanged;
                };
                rows.push_back(std::move(r));
            }
            if (rows.empty())
                info("Nothing here", "");
            break;
        }
        case PageConfirm:
        {
            action("No", ActConfirmNo);
            switch (p.Arg)
            {
                case ConfirmOverrideDelete: action("Yes, delete this game's override", ActConfirmYes); break;
                case ConfirmHardcore: action("Yes, restart in hardcore", ActConfirmYes); break;
                case ConfirmLogout:
                    // (the sets, pictures and waiting unlocks stay for the next login)
                    action("Log out", ActConfirmYes);
                    action("Log out and delete all data", ActRaDeleteAll);
                    break;
                case ConfirmConsoleRestart:
                {
                    // a state of one console never runs on the other (DsiMode.h): no resume
                    Row note;
                    note.Kind = RowKind::Info;
                    note.Header = true;
                    // (short enough for the drawer: the note and the action read as one sentence,
                    // "starts from the beginning: restart in DSi mode")
                    note.Label = "Starts from the beginning";
                    rows.insert(rows.begin(), note);
                    // (the BIOS changes and the console stays: the row's own words)
                    action(!ConsoleChanges() ? "Restart game to apply"
                                             : E.Console == 1 ? "Restart in DS mode" : "Restart in DSi mode", ActConfirmYes);
                    break;
                }
                case ConfirmRestartApply:
                {
                    // (labels short enough for the drawer, the mode each one leads to at its right;
                    // the lower panel's card spells both out)
                    Row* fresh = action("Start over", ActConfirmYes);
                    fresh->Text = RaCards::ModeName(RaClient::Mode::Hardcore);
                    fresh->ValueRgb = RaCards::ModeColour(RaClient::Mode::Hardcore, AccentRgb());
                    Row* resume = action("Resume here", ActRaResumeSoft);
                    resume->Text = RaCards::ModeName(RaClient::Mode::Softcore);
                    resume->ValueRgb = RaCards::ModeColour(RaClient::Mode::Softcore, AccentRgb());
                    break;
                }
                case ConfirmDeleteAll:
                {
                    Row note;
                    note.Kind = RowKind::Info;
                    note.Header = true;
                    note.Label = RaQueue.Waiting > 0 ? MenuLang::Count(RaQueue.Waiting, "%d unsent unlock will be lost",
                                                                       "%d unsent unlocks will be lost")
                                                     : std::string("Everything kept for it goes");
                    rows.insert(rows.begin(), note);
                    action("Yes, delete all data", ActConfirmYes);
                    break;
                }
                case ConfirmSoftLoad:
                {
                    Row note;
                    note.Kind = RowKind::Info;
                    note.Label = "Ends hardcore for this session";
                    note.Header = true;
                    rows.insert(rows.begin(), note);
                    action("Yes, load as softcore", ActConfirmYes);
                    break;
                }
                case ConfirmPowerOff: action("Yes, power off", ActConfirmYes); break;
                case ConfirmReboot: action("Yes, reboot", ActConfirmYes); break;
                default: action("Yes, create one for this game", ActConfirmYes); break;
            }
            break;
        }
        case PageCheatSearch:
            CheatSearchRows(p, rows);
            break;
        case PageNetplay:
        {
            // Local wireless play with another console on the same Wi-Fi network, in the way
            // of a GammaOS Pico's Netplay page
            const Netplay::State st = Netplay::GetState();
            // (what the two-player session by inputs has to say, DualStart.h: over the last note)
            std::string twoNote;
            if (DualDs::Active() && DualNet::Active())
            {
                // a two-player session: both consoles run both DSes
                action("Leave the Session", ActNetLeaveTwo);
                info("Playing With", DualNet::PeerName())->Raw = false;
                switch (DualDs::Holding())
                {
                    case DualDs::Hold::PeerMenu: twoNote = "The other player has the menu open."; break;
                    case DualDs::Hold::Resync: twoNote = "Putting both consoles back in step..."; break;
                    case DualDs::Hold::Ended:
                        twoNote = DualNet::PeerLeft() ? "The other console left." : "The link to the session was lost.";
                        break;
                    case DualDs::Hold::Waiting:
                        twoNote = DualNet::PeerSilentUs() > 15000000 ? "The other console has not answered for 15 s."
                                                                     : "Waiting for the other console...";
                        break;
                    default: break;
                }
                if (DualNet::PeerSilentUs() > 15000000 && DualDs::Holding() != DualDs::Hold::Ended)
                    action("Keep Waiting", ActNetKeepWaiting);
            }
            else if (st == Netplay::State::Playing)
            {
                action("Leave the Session", ActNetLeave);
                std::string with;
                for (const std::string& o : Netplay::Others())
                    with += (with.empty() ? "" : ", ") + o;
                info("Playing With", with)->Raw = false;
                switch (DualStart::Current())
                {
                    case DualStart::Mode::TwoPlayer:
                        twoNote = Netplay::IsHost() ? "Back to the game to start. It starts again on both consoles."
                                                    : "Waiting for the other console to start...";
                        break;
                    case DualStart::Mode::LocalWireless: twoNote = DualStart::Why(); break;
                    default: break;
                }
            }
            else if (st == Netplay::State::Hosting)
            {
                action("Stop Hosting", ActNetStop);
                info("Waiting for a friend...", "");
            }
            else if (Netplay::Joining())
            {
                // (another console's own network being joined, then its session: it goes on
                // with the menu closed)
                info("Joining...", "");
                action("Cancel", ActNetCancel);
            }
            else if (NetLinkBusy || NetLinkWanted)
            {
                // (the console's own network coming up)
                info("Starting this console's network...", "");
            }
            else
            {
                action("Host a Session", ActNetHost);
                if (!NetFinding)
                {
                    action("Host Without a Router", ActNetHostOwn);
                    action("Join a Session", ActNetFind);
                }
                else
                {
                    const std::vector<Netplay::Found> found = Netplay::FoundList();
                    if (found.empty() && NetLinks.empty())
                        info("Join", T("Looking..."));
                    for (int i = 0; i < (int)found.size(); i++)
                    {
                        Row* j = action(found[i].Name.c_str(), ActNetJoin);
                        j->Raw = true;
                        j->Ref = i;
                    }
                    // (consoles hosting without a router: their own networks, seen in the Wi-Fi scan)
                    for (int i = 0; i < (int)NetLinks.size(); i++)
                    {
                        // (a Wi-Fi Direct group is shown by the console's name alone)
                        const std::string& link = NetLinks[i];
                        Row* j = action(link.compare(0, 10, "DIRECT-Gm-") == 0 ? link.c_str() + 10 : link.c_str(),
                                        ActNetJoinOwn);
                        j->Raw = true;
                        j->Ref = i;
                        j->Text = T("No router");
                    }
                }
            }
            if (!NetNote.empty() || !twoNote.empty())
            {
                // (the last thing that happened, across the row, never focused)
                Row note;
                note.Kind = RowKind::Info;
                note.Header = true;
                note.Note = true;
                note.NoLock = true;
                note.Label = twoNote.empty() ? NetNote : twoNote;
                rows.push_back(std::move(note));
            }
            {
                // local wireless from the game's own menus (Netplay.cpp "Automatic"), on by default
                Row a;
                a.Kind = RowKind::Value;
                a.Label = "From the Game's Menu";
                a.Choices = {"Off", "On"};
                const bool on = Netplay::AutoEnabled();
                a.Index = on ? 1 : 0;
                a.Change = [on](int) { Netplay::SetAutoEnabled(!on); };
                rows.push_back(std::move(a));
            }
            {
                // a session's accuracy (Netplay.h FastInSession): Fast by default, or the game's
                // own System > Accuracy; taken up as the session starts and ends
                Row f;
                f.Kind = RowKind::Value;
                f.Label = "Accuracy in a Session";
                f.Choices = {"Fast", "Game's Setting"};
                const bool fast = Netplay::FastInSession();
                f.Index = fast ? 0 : 1;
                f.Change = [fast](int) { Netplay::SetFastInSession(!fast); };
                rows.push_back(std::move(f));
            }
            info("This Console", Netplay::ConsoleName())->Dim = true;
            break;
        }
        case PageNickname:
        {
            // the field (typed into from the keyboard below)
            Row f;
            f.Kind = RowKind::Field;
            f.Label = "Nickname";
            f.Text = NickField.Text;
            f.Caret = NickField.Caret;
            f.Choices = {"Nickname"};
            f.ValueShare = 0.66f;
            rows.push_back(std::move(f));
            break;
        }
        default:
            BuildRaRows(p, rows);
            break;
    }
    return rows;
}

void IngameMenu::KeepInView(PageRef& p, int rows)
{
    const int nv = ViewRows;
    if (p.Focus < p.ScrollTarget)
        p.ScrollTarget = p.Focus;
    else if (p.Focus >= p.ScrollTarget + nv)
        p.ScrollTarget = p.Focus - nv + 1;
    p.ScrollTarget = std::clamp(p.ScrollTarget, 0, std::max(0, rows - nv));
}

void IngameMenu::Step(PageRef& p, const std::vector<Row>& rows, int dir)
{
    const int n = (int)rows.size();
    if (n <= 0)
        return;
    // (past a list's group names, which take no focus)
    for (int i = 0; i < n; i++)
    {
        p.Focus = ((p.Focus + dir) % n + n) % n;
        if (!rows[p.Focus].Header)
            break;
    }
    KeepInView(p, n);
    // the group name above the first row of a list stays in view with it
    if (p.Focus > 0 && rows[p.Focus - 1].Header && p.ScrollTarget == p.Focus)
        p.ScrollTarget = p.Focus - 1;
}

void IngameMenu::Enter(int page, int arg, int focus)
{
    if (Stack.empty())
        Stack.push_back(PageRef());
    LeftPage = Stack.back();
    LeftRows = BuildRows(LeftPage);
    LeftTitle = TitleShown(LeftPage);
    PageRef p;
    p.Id = page;
    p.Arg = arg;
    p.Focus = focus;
    Stack.push_back(p);
    LeftTickerT = TickerT;
    TickerT = 0;
    TickerTold = false;
    if (page == PageLogin)
        RaLoginOpen();
    RaRefresh(true);
    {
        // (a list's first row may be a group's name: the focus goes below it)
        const std::vector<Row> rows = BuildRows(Stack.back());
        PageRef& np = Stack.back();
        while (np.Focus < (int)rows.size() - 1 && rows[np.Focus].Header)
            np.Focus++;
        KeepInView(np, (int)rows.size());
    }
    Changing = true;
    ChangeDir = 1;
    ChangeT = 0;
    NudgeRow = -1;
}

void IngameMenu::Back()
{
    if (Stack.size() <= 1)
    {
        Close();
        return;
    }
    if (Stack.back().Id == PageLogin)
        RaLoginLeave();
    LeftPage = Stack.back();
    LeftRows = BuildRows(LeftPage);
    LeftTitle = TitleShown(LeftPage);
    Stack.pop_back();
    LeftTickerT = TickerT;
    TickerT = 0;
    TickerTold = false;
    Stack.back().FocusYSet = false;
    Changing = true;
    ChangeDir = -1;
    ChangeT = 0;
    NudgeRow = -1;
    // (the page gone back to shows the session as it is now)
    RaRefresh(true);
}

void IngameMenu::ChangeValue(PageRef& p, std::vector<Row>& rows, int dir)
{
    if (p.Focus < 0 || p.Focus >= (int)rows.size())
        return;
    Row& r = rows[p.Focus];
    if (r.SlotRow)
    {
        SlotSel = ((SlotSel + dir) % 10 + 10) % 10;
    }
    else if (r.Kind == RowKind::Link)
    {
        if (dir > 0)
            Enter(r.Link, r.LinkArg);
        return;
    }
    else if (r.Kind == RowKind::Value && r.Change)
    {
        if (!r.Wrap && !r.Percent && ((dir < 0 && r.Index == 0) || (dir > 0 && r.Index + 1 >= (int)r.Choices.size())))
            return;
        r.Change(dir);
    }
    else
        return;
    NudgeRow = p.Focus;
    NudgeDir = dir;
    NudgeT = 0;
}

IngameMenu::Request IngameMenu::Select(PageRef& p, std::vector<Row>& rows)
{
    if (p.Focus < 0 || p.Focus >= (int)rows.size())
        return Request();
    Row& r = rows[p.Focus];
    Request q;
    switch (r.Kind)
    {
        case RowKind::Link:
            Enter(r.Link, r.LinkArg);
            break;
        case RowKind::Value:
            ChangeValue(p, rows, +1);
            break;
        case RowKind::Info:
        case RowKind::Field:
            break;
        case RowKind::Action:
            switch (r.Action)
            {
                case ActResume:
                    Close();
                    break;
                case ActSave:
                    q.What = Request::SaveState;
                    q.Slot = SlotSel;
                    break;
                case ActLoad:
                    // (a loaded state would put this console's game where the other's is not)
                    if (Netplay::Active())
                        Toast("Not during netplay");
                    else
                    if (E.Slots && !E.Slots->Get(SlotSel).Used)
                        Toast("No save state");
                    else
                    {
                        q.What = Request::LoadState;
                        q.Slot = SlotSel;
                    }
                    break;
                case ActRestart:
                    // (one DS started again on one console: the two-player session would part)
                    if (DualDs::Active())
                    {
                        Toast("Not during netplay");
                        break;
                    }
                    q.What = Request::RestartGame;
                    Close();
                    break;
                case ActExit:
                    q.What = Request::ExitGame;
                    CloseNow();
                    break;
                case ActRestartApply:
                    // the console changes (System > Console), or the BIOS under the game (System >
                    // DS BIOS files): from the beginning, said first. The autosave is a state of
                    // the machine the game runs on now, and resumed on the other it can stand still
                    if (ConsoleChanges() || BiosChanges())
                    {
                        Enter(PageConfirm, ConfirmConsoleRestart, 0);
                        break;
                    }
                    // hardcore: resuming would make the session softcore; the player chooses
                    if (RaGates())
                    {
                        Enter(PageConfirm, ConfirmRestartApply, 0);
                        break;
                    }
                    q.What = Request::RestartToApply;
                    CloseNow();
                    break;
                case ActOverride:
                    Enter(PageConfirm, (Settings::OverrideActive() || Settings::OverrideUnreadable()) ? ConfirmOverrideDelete
                                                                                                     : ConfirmOverrideCreate, 0);
                    break;
                case ActPowerOff:
                    Enter(PageConfirm, ConfirmPowerOff, 0);
                    break;
                case ActReboot:
                    Enter(PageConfirm, ConfirmReboot, 0);
                    break;
                case ActConfirmYes:
                    if (p.Arg == ConfirmPowerOff || p.Arg == ConfirmReboot)
                    {
                        q.What = p.Arg == ConfirmPowerOff ? Request::PowerOff : Request::Reboot;
                        CloseNow();
                        break;
                    }
                    if (p.Arg == ConfirmConsoleRestart)
                    {
                        // (the autosave is still taken; nothing resumes it)
                        q.What = Request::RestartToApplyFresh;
                        CloseNow();
                        break;
                    }
                    if (p.Arg == ConfirmHardcore || p.Arg == ConfirmLogout || p.Arg == ConfirmSoftLoad ||
                        p.Arg == ConfirmDeleteAll || p.Arg == ConfirmRestartApply)
                    {
                        q = RaSelect(p, r);
                        break;
                    }
                    q.What = p.Arg == ConfirmOverrideDelete ? Request::OverrideDelete : Request::OverrideCreate;
                    Back();
                    break;
                case ActConfirmNo:
                    Back();
                    break;
                case ActCheatsReload:
                    if (E.CheatList)
                    {
                        E.CheatList->Reload();
                        CheatHitsMade = false;  // (names may differ at the same count)
                        q.What = Request::CheatsChanged;
                        Toast("Your codes were read again");
                    }
                    break;
                case ActCheatSearch:
                    CheatSearchOpen();
                    break;
                case ActNickname:
                    NicknameOpen();
                    break;
                case ActNetHost:
                    if (NetFinding)
                        NetLink::Scan(false);
                    NetFinding = false;
                    NetNote = Netplay::Host() ? "" : "The session could not start.";
                    break;
                case ActNetStop:
                case ActNetLeave:
                    Netplay::Leave();
                    NetLink::Restore();
                    NetNote = r.Action == ActNetLeave ? "You left the session" : "";
                    break;
                case ActNetFind:
                    NetFinding = Netplay::Find(true);
                    if (NetFinding)
                        NetLink::Scan(true);
                    NetNote = NetFinding ? "" : "The search could not start.";
                    break;
                case ActNetHostOwn:
                    NetLink::StartHosting();
                    NetLinkWanted = NetLinkBusy = true;
                    NetNote.clear();
                    break;
                case ActNetCancel:
                    Netplay::CancelJoin();
                    NetNote.clear();
                    break;
                case ActNetLeaveTwo:
                    // (the frame loop ends the session and the game goes on alone)
                    q.What = Request::LeaveTwoPlayer;
                    CloseNow();
                    break;
                case ActNetKeepWaiting:
                    DualNet::KeepWaiting();
                    break;
                case ActNetJoinOwn:
                    if (r.Ref >= 0 && r.Ref < (int)NetLinks.size())
                    {
                        Netplay::JoinOwn(NetLinks[r.Ref]);
                        NetLink::Scan(false);
                        NetFinding = false;
                        NetNote.clear();
                    }
                    break;
                case ActNetJoin:
                {
                    const std::vector<Netplay::Found> found = Netplay::FoundList();
                    NetFinding = false;
                    NetLink::Scan(false);
                    if (r.Ref < 0 || r.Ref >= (int)found.size() || !Netplay::Join(found[r.Ref]))
                    {
                        NetNote = "The other console could not be reached.";
                        Netplay::Find(false);
                    }
                    else
                        NetNote.clear();
                    break;
                }
                case ActMapBind:
                    CaptureStart(r.MapAction);
                    break;
                case ActMapReset:
                {
                    const bool hotkeys = p.Id == PageMapHotkeys;
                    for (int a = hotkeys ? InputMap::kFirstHotkey : 0; a < (hotkeys ? InputMap::kNumActions : InputMap::kFirstHotkey); a++)
                        InputMap::Reset(a);
                    fprintf(stderr, "menu: mapping: the %s back at their defaults\n", hotkeys ? "shortcuts" : "DS buttons");
                    Toast("Defaults restored");
                    break;
                }
                case ActCheatClear:
                    CheatQuery.Wipe();
                    p.Focus = 0;
                    KeepInView(p, (int)BuildRows(p).size());
                    break;
                default:
                    q = RaSelect(p, r);
                    break;
            }
            break;
    }
    return q;
}

void IngameMenu::Nav(const std::string& cmd)
{
    if (!Visible() || Stack.empty())
        return;
    // (the hooks are the tests' hands: where each one leaves the menu goes to
    // the log; typed text is not written out)
    struct Told
    {
        IngameMenu& M;
        const std::string& Cmd;
        ~Told()
        {
            const std::string shown = Cmd.compare(0, 5, "type:") == 0 ? std::string("type:...") : Cmd;
            fprintf(stderr, "menu: nav %s: %s\n", shown.c_str(), M.PlaceText().c_str());
        }
    } told {*this, cmd};
    if (RaNav(cmd) || CheatSearchNav(cmd) || NicknameNav(cmd))
        return;
    PageRef& p = Stack.back();
    std::vector<Row> rows = BuildRows(p);
    Request q;
    if (cmd == "up")
        Step(p, rows, -1);
    else if (cmd == "down")
        Step(p, rows, +1);
    else if (cmd == "left")
        ChangeValue(p, rows, -1);
    else if (cmd == "right")
        ChangeValue(p, rows, +1);
    else if (cmd == "accept" || cmd == "a")
        q = Select(p, rows);
    else if (cmd == "cancel" || cmd == "b")
        Back();
    else if (cmd == "x")
        MapClear(p, rows);
    else if (cmd.compare(0, 4, "row:") == 0)
    {
        const std::string want = Lower(cmd.substr(4));
        for (int i = 0; i < (int)rows.size(); i++)
            if (Lower(rows[i].Label).compare(0, want.size(), want) == 0)
            {
                p.Focus = i;
                KeepInView(p, (int)rows.size());
                break;
            }
    }
    if (q.What != Request::None && Pending.What == Request::None)
        Pending = q;
}

std::string IngameMenu::FocusLabel() const
{
    if (Stack.empty())
        return "";
    std::vector<Row> rows = const_cast<IngameMenu*>(this)->BuildRows(Stack.back());
    const int f = Stack.back().Focus;
    return f >= 0 && f < (int)rows.size() ? rows[f].Label : "";
}

std::string IngameMenu::PageTitle() const
{
    return Stack.empty() ? "" : Title(Stack.back());
}

void IngameMenu::ReadBattery(float dt)
{
    BatteryAge += dt;
    if (BatteryAge < 20.0f)
        return;
    BatteryAge = 0;
    DIR* d = opendir("/sys/class/power_supply");
    if (!d)
        return;
    while (dirent* e = readdir(d))
    {
        if (e->d_name[0] == '.')
            continue;
        const std::string base = std::string("/sys/class/power_supply/") + e->d_name;
        char type[32] = {};
        if (FILE* f = fopen((base + "/type").c_str(), "r"))
        {
            if (!fgets(type, sizeof(type), f))
                type[0] = 0;
            fclose(f);
        }
        if (strncmp(type, "Battery", 7) != 0)
            continue;
        int cap = -1;
        if (FILE* f = fopen((base + "/capacity").c_str(), "r"))
        {
            if (fscanf(f, "%d", &cap) != 1)
                cap = -1;
            fclose(f);
        }
        char status[32] = {};
        if (FILE* f = fopen((base + "/status").c_str(), "r"))
        {
            if (!fgets(status, sizeof(status), f))
                status[0] = 0;
            fclose(f);
        }
        Battery = cap;
        Charging = strncmp(status, "Charging", 8) == 0 || strncmp(status, "Full", 4) == 0;
        break;
    }
    closedir(d);
}

void IngameMenu::CaptureStart(int action)
{
    if (action < 0 || action >= InputMap::kNumActions)
        return;
    CaptureAction = action;
    CaptureArmed = false;
    CaptureControls = 0;
    CaptureT = 0;
    fprintf(stderr, "menu: mapping %s: waiting for a press\n", InputMap::Label(action));
}

void IngameMenu::CaptureFrame(float dt, uint32_t controls)
{
    // (the press that started it is no answer: every control let go first)
    if (!CaptureArmed)
    {
        CaptureArmed = controls == 0;
        return;
    }
    if (!controls && !CaptureControls)
    {
        CaptureT += dt;
        if (CaptureT >= kCaptureS)
        {
            fprintf(stderr, "menu: mapping %s: left as it was (no press)\n", InputMap::Label(CaptureAction));
            CaptureAction = -1;
        }
        return;
    }
    const int action = CaptureAction;
    if (!InputMap::IsHotkey(action))
    {
        // a DS button: the first control pressed (one of several at once: the first in the table)
        CaptureAction = -1;
        MapBind(action, controls & (~controls + 1));
        return;
    }
    // a shortcut: every control that was down together, taken when all are let go
    CaptureControls |= controls;
    if (!controls)
    {
        CaptureAction = -1;
        MapBind(action, CaptureControls);
    }
}

void IngameMenu::MapBind(int action, uint32_t controls)
{
    // a control bound alone does one thing: whatever else had it alone lets go of it
    std::string freed;
    if (controls && !(controls & (controls - 1)))
        for (int a = 0; a < InputMap::kNumActions; a++)
            if (a != action && InputMap::Binding(a) == controls)
            {
                InputMap::Bind(a, 0);
                if (freed.empty())
                    freed = InputMap::Label(a);
            }
    InputMap::Bind(action, controls);
    fprintf(stderr, "menu: mapping %s: %s%s%s\n", InputMap::Label(action), InputMap::Shown(controls).c_str(),
            freed.empty() ? "" : ", taken from ", freed.c_str());
    if (!freed.empty())
        Toast(F("%s is now unbound", T(freed)));
}

void IngameMenu::MapClear(const PageRef& p, const std::vector<Row>& rows)
{
    if (p.Focus < 0 || p.Focus >= (int)rows.size() || rows[p.Focus].MapAction < 0)
        return;
    const int action = rows[p.Focus].MapAction;
    InputMap::Bind(action, 0);
    fprintf(stderr, "menu: mapping %s: cleared\n", InputMap::Label(action));
    NudgeRow = p.Focus;
    NudgeDir = 1;
    NudgeT = 0;
}

IngameMenu::Request IngameMenu::DrawerTouch(const MenuTouch& t, PageRef& p, std::vector<Row>& rows)
{
    Request q;
    const bool wasDown = TopFinger;
    TopFinger = t.Down;
    if (TopUnits.W <= 0 || (!t.Down && !t.Tapped && !wasDown))
        return q;
    // where the finger is: a row of the list, the title of a sub-page (its "<"
    // goes back), or nothing (beside the drawer, between the rows' areas)
    const float x = t.X * TopUnits.W, y = t.Y * TopUnits.H;
    int on = -1;
    if (x >= 0.0f && x < TopUnits.DrawerW())
    {
        if (y >= kListTop && y < ListBottom())
        {
            const int i = (int)floorf((y - kListTop) / RowPitch + p.Scroll);
            if (i >= 0 && i < (int)rows.size() && !rows[i].Header)
                on = i;
        }
        else if (y >= kListTop - 90.0f && y < kListTop - 8.0f && Stack.size() > 1)
            on = -2;
    }
    // (the keyboard pages take their keys from the lower panel: only the title here)
    if ((p.Id == PageLogin || p.Id == PageCheatSearch || p.Id == PageNickname) && on >= 0)
        on = -1;
    const bool tap = t.Tapped && !t.Down && !wasDown;
    if (t.Down && !wasDown)
        TopFingerOn = on;
    if (t.Down)
    {
        // the focus follows the finger along the row it went down on
        if (on >= 0 && on == TopFingerOn && p.Focus != on)
            p.Focus = on;
        return q;
    }
    // lifted (or a tap that came and went between two frames): on the row or
    // the title it went down on, it acts
    const int was = tap ? on : TopFingerOn;
    TopFingerOn = -1;
    if (on != was || on == -1)
        return q;
    fprintf(stderr, "menu: touch on %s\n", on == -2 ? "the title: back" : ("row " + std::to_string(on) + " \"" + rows[on].Label + "\"").c_str());
    if (on == -2)
    {
        Back();
        return q;
    }
    p.Focus = on;
    return Select(p, rows);
}

IngameMenu::Request IngameMenu::Frame(float dt, uint32_t held, const MenuTouch& touch, const MenuTouch& topTouch,
                                      uint32_t controls)
{
    dt = std::clamp(dt, 0.0f, MenuAnim::MaxDt) * TimeScale;
    if (State != StClosed)
    {
        // (the session's sockets are served while the game is paused behind the menu, and what
        // happens in it is said here)
        const Netplay::State netBefore = Netplay::GetState();
        Netplay::Frame();
        switch (Netplay::TakeNote())
        {
            case 1: NetNote = "A console joined"; Toast(NetNote); break;
            case 2: NetNote = "A console left."; Toast(NetNote); break;
            case 3: NetNote = "The link to the session was lost."; Toast(NetNote); break;
            case 4: NetNote = "The other console could not be reached."; Toast(NetNote); break;
            case 5: NetNote.clear(); break;
            default: break;
        }
        // the console's own network: the session asked for with it opens when it is up
        NetLinks = NetFinding ? NetLink::Found() : std::vector<std::string>();
        const NetLink::State link = NetLink::GetState();
        NetLinkBusy = link == NetLink::State::Starting || link == NetLink::State::Joining;
        if (link == NetLink::State::Failed && NetLinkWanted)
        {
            NetNote = "This console's network could not start.";
            NetLinkWanted = false;
            NetLink::Restore();
        }
        else if (NetLinkWanted && link == NetLink::State::Hosting)
        {
            NetLinkWanted = false;
            if (!Netplay::Host())
                NetNote = "The session could not start.";
        }
        // (a session over, by either console: the network made for it goes with it)
        if (netBefore != Netplay::State::Idle && Netplay::GetState() == Netplay::State::Idle && !NetLinkWanted && !Netplay::Joining())
            NetLink::Restore();
    }
    if (State == StClosed)
    {
        // gone at once (Exit game, Restart game to apply) by a test hook between
        // two frames: its request still goes out, as it does from a press
        const Request out = Pending;
        Pending = Request();
        return out;
    }
    switch (State)
    {
        case StShowing:
            Show += dt / kOpenS;
            ShowTime += dt;
            if (Show >= 1.0f)
            {
                Show = 1.0f;
                State = StOpen;
            }
            break;
        case StOpen:
            ShowTime += dt;
            break;
        case StHiding:
            Show -= dt / kCloseS;
            if (Show <= 0.0f)
            {
                Show = 0.0f;
                State = StClosed;
                // where the next opening comes back to
                NoteWhereLeft();
            }
            break;
        default:
            break;
    }
    ToastT += dt;
    TickerT += dt;
    NudgeT = std::min(1.0f, NudgeT + dt / kNudgeS);
    if (Changing)
    {
        ChangeT += dt / kPageS;
        if (ChangeT >= 1.0f)
        {
            ChangeT = 1.0f;
            Changing = false;
            LeftRows.clear();
        }
    }
    ReadBattery(dt);
    if (Stack.empty())
        Stack.push_back(PageRef());
    RaFrame(dt);

    PageRef& p = Stack.back();
    std::vector<Row> rows = BuildRows(p);
    if (p.Focus >= (int)rows.size())
        p.Focus = std::max(0, (int)rows.size() - 1);
    // the slot preview shows while a Save / Load row has the focus
    const bool slotRow = p.Focus >= 0 && p.Focus < (int)rows.size() && rows[p.Focus].SlotRow;
    SlotsShown = std::clamp(SlotsShown + (slotRow ? dt : -dt) / 0.15f, 0.0f, 1.0f);

    // the glides
    const float focusY = (float)p.Focus * RowPitch;
    if (!p.FocusYSet)
    {
        p.FocusY = focusY;
        p.Scroll = (float)p.ScrollTarget;
        p.FocusYSet = true;
    }
    p.FocusY = MenuAnim::Follow(p.FocusY, focusY, dt, 0.05f);
    p.Scroll = MenuAnim::Follow(p.Scroll, (float)p.ScrollTarget, dt, 0.01f);

    // keys: not while the drawer is still coming in, nor while it leaves
    if (State == StHiding || State == StClosed || (State == StShowing && Show < kInputFrom))
    {
        PrevHeld = held;
        RepeatKey = 0;
        // (a finger already on the drawer is not a touch on a row)
        TopFinger = topTouch.Down;
        TopFingerOn = -1;
        CaptureAction = -1;
    }
    else if (CaptureAction >= 0)
    {
        // a mapping row waits for the pad: no key is the menu's meanwhile, nor a press once it has its answer
        CaptureFrame(dt, controls);
        PrevHeld = held;
        RepeatKey = 0;
        TopFinger = topTouch.Down;
        TopFingerOn = -1;
    }
    else
    {
        const uint32_t pressed = held & ~PrevHeld;
        PrevHeld = held;
        if (pressed || touch.Tapped || topTouch.Tapped)
            AutoTouched = true;
        const uint32_t dirs = kKeyUp | kKeyDown | kKeyLeft | kKeyRight;
        uint32_t fire = 0;
        if (pressed & dirs)
        {
            // the newest direction leads; it repeats while held
            RepeatKey = (pressed & kKeyUp) ? kKeyUp : (pressed & kKeyDown) ? kKeyDown : (pressed & kKeyLeft) ? kKeyLeft : kKeyRight;
            RepeatHeld = 0;
            RepeatNext = kRepeatFirst;
            fire = RepeatKey;
        }
        else if (RepeatKey && (held & RepeatKey))
        {
            RepeatHeld += dt;
            if (RepeatHeld >= RepeatNext)
            {
                RepeatNext += kRepeatEvery;
                fire = RepeatKey;
            }
        }
        else
            RepeatKey = 0;
        Request q;
        if (Stack.back().Id == PageLogin && !Changing)
            q = RaLoginFrame(pressed, fire, touch);
        else if (Stack.back().Id == PageCheatSearch)
        {
            // (the keys are the keyboard's once the page is in; none while it slides)
            if (!Changing)
                q = CheatSearchFrame(pressed, fire, touch);
        }
        else if (Stack.back().Id == PageNickname)
        {
            if (!Changing)
                q = NicknameFrame(pressed, fire, touch);
        }
        else
        {
        if (fire == kKeyUp)
            Step(p, rows, -1);
        else if (fire == kKeyDown)
            Step(p, rows, +1);
        else if (fire == kKeyLeft)
            ChangeValue(Stack.back(), rows, -1);
        else if (fire == kKeyRight)
            ChangeValue(Stack.back(), rows, +1);
        if (pressed & kKeyA)
            q = Select(Stack.back(), rows);
        else if (pressed & kKeyB)
            Back();
        else if (pressed & kKeyX)
            MapClear(Stack.back(), rows);
        }
        if (q.What == Request::None && !Changing)
            q = DrawerTouch(topTouch, Stack.back(), rows);
        else
            TopFinger = topTouch.Down;
        if (q.What != Request::None && Pending.What == Request::None)
            Pending = q;
    }
    // the focused row's ticker starts from the left again whenever the focus
    // moves (a key, a page in or back, a test hook between two frames)
    if (!Stack.empty())
    {
        const PageRef& f = Stack.back();
        const int at[4] = {(int)Stack.size(), f.Id, f.Arg, f.Focus};
        if (memcmp(at, RowTickerAt, sizeof(at)) != 0)
        {
            memcpy(RowTickerAt, at, sizeof(at));
            RowTickerT = 0;
        }
        else
            RowTickerT += dt;
    }
    const Request out = Pending;
    Pending = Request();
    return out;
}

// ---- drawing ----

void IngameMenu::DrawRows(MenuDrawList& L, const PageRef& p, const std::vector<Row>& rows, float dx, float alpha,
                          float drawerX, float pwu, bool current)
{
    const uint32_t accent = AccentRgb();
    const float rowX = drawerX + kRowX + dx;
    const float rowW = pwu - 2 * kRowX;
    const float rowRight = rowX + rowW;
    const bool icons = p.Id == PageTop;
    const int n = (int)rows.size();
    const int first = (int)p.Scroll;
    const float ph = kRowH;

    // the focus: a wash fading to the right and a bar on the left edge
    if (current && p.Focus >= 0 && p.Focus < n)
    {
        const float y = kListTop + p.FocusY - p.Scroll * RowPitch;
        if (y + ph * 0.5f >= kListTop && y + ph * 0.5f <= ListBottom())
        {
            const float h = ph - L.FromPx(std::max(1, L.Px(2.0f)));
            L.FillFade(rowX, y, rowW * 0.86f, h, accent, A256(41) * alpha, A256(6) * alpha);
            L.FillFade(rowX + rowW * 0.86f, y, rowW * 0.14f, h, accent, A256(6) * alpha, 0.0f);
            const float barW = std::max(2.5f, L.FromPx(2));
            L.Fill(rowX, y + 9.0f, barW, ph - 20.0f, accent, alpha);
        }
    }
    for (int i = 0; i < n; i++)
    {
        const Row& r = rows[i];
        const float yy = kListTop + ((float)i - p.Scroll) * RowPitch;
        const float centre = yy + ph * 0.5f;
        if (centre < kListTop || centre > ListBottom())
            continue;       // culled by the centre, as the pico does
        float a = alpha, cx = 0;
        // the open's cascade
        if (current && ShowTime < kCascadeUntil && State != StHiding)
        {
            const float start = kCascadeStep * (float)(i - first);
            const float e = MenuAnim::Ease((ShowTime - start) / kCascadeS);
            cx = kCascadeDx * (1.0f - e);
            a *= e;
        }
        if (a <= 0.003f)
            continue;
        const bool focused = current && i == p.Focus;
        const uint32_t ink = focused ? Ink : Muted;
        float x = rowX + kRowPad + cx;
        if (r.Header && r.Note)
        {
            // a note (no focus): a lock (unless it is a plain notice) and its words across the
            // whole row, on two lines when long
            const uint32_t rgb = r.ValueRgb ? r.ValueRgb : Muted;
            if (!r.NoLock)
                L.Icon(MenuIcon::Lock, x - 2.0f, yy + (ph - kIconSize) * 0.5f, rgb, a);
            const float tx = r.NoLock ? x : x + kIconSize + 6.0f;
            const std::vector<std::string> lines = RaCards::Wrap(L, MenuFont::Value, r.Raw ? r.Label : std::string(T(r.Label)),
                                                                 rowRight + cx - kRowPad - tx, 2);
            if (lines.size() == 1)
                L.Text(MenuFont::Value, tx, yy + ph * 0.62f, lines[0].c_str(), rgb, a);
            else
                for (size_t k = 0; k < lines.size(); k++)
                    L.Text(MenuFont::Value, tx, yy + 19.0f + 19.0f * (float)k, lines[k].c_str(), rgb, a);
            continue;
        }
        if (r.Header)
        {
            // a group's name: small capitals, its count at the right, no focus
            L.Text(MenuFont::Tag13, x, yy + ph * 0.66f, r.Raw ? r.Label.c_str() : T(r.Label), accent, a, MenuAlign::Start,
                   rowW - 80.0f, 1.5f, true);
            if (!r.Text.empty())
                L.Text(MenuFont::Tag13, rowRight + cx - kRowPad, yy + ph * 0.66f, T(r.Text), Muted, a, MenuAlign::End);
            continue;
        }
        if (icons && r.Icon != MenuIcon::Count)
        {
            L.Icon(r.Icon, x, yy + (ph - kIconSize) * 0.5f, focused ? accent : Muted, a);
            x += kIconSize + kRowPad;
        }
        DrawRaRowExtras(L, r, rowX + cx, yy, a, focused, x);
        const float right = rowRight + cx;

        // the value side: at most 55 % of the row (less the arrows; a row with
        // long values may take more, Row::ValueShare), and the label gets what
        // the value leaves free
        // (the label and the value in the system's language; a field's text as typed)
        const char* label = r.Raw ? r.Label.c_str() : T(r.Label);
        std::string value;
        if (r.Kind == RowKind::Value && !r.Choices.empty())
            value = T(r.Choices[std::clamp(r.Index, 0, (int)r.Choices.size() - 1)]);
        else
            value = r.Kind == RowKind::Field ? r.Text : std::string(T(r.Text));
        const bool changeable = (r.Kind == RowKind::Value && r.Change) || r.SlotRow;
        const bool arrows = focused && changeable;
        const float chevW = L.IconW(MenuIcon::Chev);
        const float maxValue = rowW * r.ValueShare - (arrows ? 2.0f * chevW + 12.0f : 0.0f);
        // the focused row runs a label or a value that does not fit on the
        // title's ticker (from its start again whenever the focus moves);
        // every other row cuts them with an ellipsis
        const bool tick = focused && current;
        const bool valueTicks = tick && !value.empty() && L.TextW(MenuFont::Value, value.c_str()) > maxValue;
        if (!value.empty() && !valueTicks)
            value = L.Fit(MenuFont::Value, value.c_str(), maxValue);
        float room = 40.0f;
        if (r.Kind == RowKind::Field)
            room = rowW * r.ValueShare + 14.0f;
        else if (!value.empty())
            room = (valueTicks ? maxValue : L.TextW(MenuFont::Value, value.c_str())) + 28.0f +
                   (arrows ? 2.0f * chevW + 12.0f : 0.0f) + (r.Kind == RowKind::Link ? chevW + 6.0f : 0.0f);
        else if (r.Kind == RowKind::Link)
            room = chevW + 16.0f;
        const float labelW = std::max(20.0f, right - x - room);
        const MenuFont labelFont = focused ? MenuFont::RowFocus : MenuFont::Row;
        if (tick && r.Kind != RowKind::Field)
            L.TickerText(labelFont, x, yy + ph * 0.63f, labelW, label, ink, r.Dim ? a * 0.6f : a, RowTickerT);
        else
            L.Text(labelFont, x, yy + ph * 0.63f, label, r.Dim && !focused ? Muted : ink, r.Dim ? a * 0.6f : a,
                   MenuAlign::Start, labelW);
        if (r.Progress >= 0.0f)
        {
            // a measured achievement: how far, under its title
            const float bw = labelW, bh = std::max(2.0f, L.FromPx(2));
            L.Fill(x, yy + ph - 8.0f, bw, bh, Muted, A256(50) * a);
            L.Fill(x, yy + ph - 8.0f, bw * std::clamp(r.Progress, 0.0f, 1.0f), bh, focused ? accent : Muted, a);
        }
        if (r.Kind == RowKind::Field)
        {
            // a text field: a box with the text in it (the caret while it is typed into)
            const float fw = rowW * r.ValueShare, fx = right - kRowPad - fw;
            const float fy = yy + 7.0f, fh = ph - 14.0f;
            L.RoundBox(fx, fy, fw, fh, 6.0f, focused ? accent : Muted, (focused ? 0.16f : 0.10f) * a);
            const float tx = fx + 10.0f, tw = fw - 20.0f;
            const float caretX = r.Caret >= 0 ? L.TextW(MenuFont::Value, r.Text.substr(0, (size_t)r.Caret).c_str()) : 0.0f;
            const float shift = std::max(0.0f, caretX + 4.0f - tw);
            L.Clip(fx + 2.0f, fy, fw - 4.0f, fh);
            if (r.Text.empty() && !r.Choices.empty())
                L.Text(MenuFont::Value, tx, yy + ph * 0.61f, T(r.Choices[0]), Muted, 0.6f * a);
            else
                L.Text(MenuFont::Value, tx - shift, yy + ph * 0.61f, r.Text.c_str(), Ink, a);
            if (r.Caret >= 0 && fmodf(RaTime, 1.06f) < 0.53f)
                L.Fill(tx - shift + caretX + 1.0f, fy + 6.0f, std::max(2.0f, L.FromPx(2)), fh - 12.0f, accent, a);
            L.Clip(drawerX, kListTop - 8.0f, pwu, ListBottom() - kListTop + 8.0f);
            if (i + 1 < n)
                L.Fill(rowX + kRowPad + cx, yy + ph - L.FromPx(1), rowW - kRowPad, L.FromPx(1), Muted, A256(36) * a);
            continue;
        }
        float textRight = right - kRowPad;
        if ((focused && changeable) || r.Kind == RowKind::Link)
        {
            // ">" at the right edge, the value left of it
            const float cw = L.IconW(MenuIcon::Chev);
            L.Icon(MenuIcon::Chev, textRight - cw, yy + (ph - L.IconH(MenuIcon::Chev)) * 0.5f, r.Kind == RowKind::Link ? ink : Ink, a);
            textRight -= cw + 6.0f;
        }
        if (!value.empty())
        {
            float va = a, vx = 0;
            if (current && i == NudgeRow && NudgeT < 1.0f)
            {
                const float e = MenuAnim::Ease(NudgeT);
                vx = (1.0f - e) * 12.0f * (float)NudgeDir;
                va *= 0.35f + 0.65f * e;
            }
            const float w = valueTicks
                ? L.TickerText(MenuFont::Value, textRight + vx - maxValue, yy + ph * 0.61f, maxValue, value.c_str(),
                               r.ValueRgb ? r.ValueRgb : ink, r.Dim ? va * 0.7f : va, RowTickerT)
                : L.Text(MenuFont::Value, textRight + vx, yy + ph * 0.61f, value.c_str(), r.ValueRgb ? r.ValueRgb : ink,
                         r.Dim ? va * 0.7f : va, MenuAlign::End);
            const float textLeft = textRight - w + vx;
            if (focused && changeable)
                L.Icon(MenuIcon::Back, textLeft - 6.0f - L.IconW(MenuIcon::Back), yy + (ph - L.IconH(MenuIcon::Back)) * 0.5f, Ink, va);
            if (r.Percent)
            {
                // the level bar: 64 units, right end 32 (focused) or 14 units left of the text
                const int pct = atoi(value.c_str());
                const float bw = 64.0f, bh = std::max(2.5f, L.FromPx(2));
                const float bx = textLeft - (focused ? 32.0f : 14.0f) - bw, by = yy + ph * 0.5f - bh * 0.5f;
                L.Fill(bx, by, bw, bh, Muted, A256(70) * a);
                L.Fill(bx, by, bw * (float)std::clamp(pct, 0, 100) / 100.0f, bh, focused ? accent : Muted, a);
            }
        }
        // the separator under the row, but the last
        if (i + 1 < n)
            L.Fill(rowX + kRowPad + cx, yy + ph - L.FromPx(1), rowW - kRowPad, L.FromPx(1), Muted, A256(36) * a);
    }
}

void IngameMenu::DrawDrawer(MenuDrawList& L, const std::vector<Row>& rows)
{
    const float pwu = L.Units().DrawerW();
    const float ext = pwu + ShadowW;
    // everything on the drawer slides with it by the same whole pixels
    L.Translate(MenuAnim::DrawerX(Show, ext));
    const float x0 = 0.0f;
    const uint32_t accent = AccentRgb();
    L.Glass(x0, pwu, Colour());
    // nothing of the drawer spills over its edge
    L.Clip(x0, 0.0f, pwu, L.Units().H);

    // the brand line, the battery and the time
    L.Icon(MenuIcon::Gamma, x0 + 30.0f, 28.0f, Ink, 1.0f);
    const float bw = L.Text(MenuFont::Brand, x0 + 61.0f, 47.0f, "GammaOS", Ink, 1.0f);
    const float sw = L.Text(MenuFont::Sub, x0 + 61.0f + bw + 7.0f, 47.0f, "melonDS", Muted, 1.0f);
    float clockRight = x0 + pwu - 30.0f;    // (where the battery's figure goes, when there is none)
    if (Battery >= 0)
    {
        const std::string pct = std::to_string(Battery) + "%";
        const float tw = L.Text(MenuFont::Realm, x0 + pwu - 30.0f, 46.0f, pct.c_str(), Ink, 1.0f, MenuAlign::End);
        const float ox = x0 + pwu - 30.0f - tw - 37.0f;
        L.Frame(ox, 34.0f, 25.0f, 11.0f, std::max(1.25f, L.FromPx(1)), Muted, 1.0f);
        L.Fill(ox + 3.0f, 37.0f, 19.0f * (float)std::clamp(Battery, 0, 100) / 100.0f, 5.0f, Charging ? accent : Muted, 1.0f);
        L.Fill(ox + 26.0f, 37.0f, 2.0f, 5.0f, Muted, 1.0f);
        clockRight = ox - 14.0f;
    }
    // the time of day, muted, 14 units left of the battery. "melonDS" is longer
    // than the pico's "Pico": on a panel where the widest 12 hour time next to
    // the widest battery figure would come closer than 14 units to it, the 12
    // hour time goes without its AM / PM (as the home's fixed layout and the
    // system's status bar show it), the same at every battery level and hour
    {
        std::string clock = ClockText();
        const size_t sp = clock.rfind(' ');
        if (Clock12 && sp != std::string::npos)
        {
            const float widest = Battery >= 0 ? x0 + pwu - 30.0f - L.TextW(MenuFont::Realm, "100%") - 37.0f - 14.0f : clockRight;
            if (widest - L.TextW(MenuFont::Realm, "12:00 PM") < x0 + 61.0f + bw + 7.0f + sw + 14.0f)
                clock.erase(sp);
        }
        L.Text(MenuFont::Realm, clockRight, 46.0f, clock.c_str(), Muted, 1.0f, MenuAlign::End);
    }
    // the system line
    L.Text(MenuFont::Tag13, x0 + 30.0f, 106.0f, "Nintendo DS", Muted, 1.0f, MenuAlign::Start, pwu - 60.0f, 2.0f, true);

    // the titles: the page left slides out, the new one in
    const PageRef& cur = Stack.back();
    const float k = Changing ? MenuAnim::Smooth(ChangeT) : 1.0f;
    auto title = [&](const PageRef& p, const std::string& text, float dx, float a, float tickerT)
    {
        float tx = x0 + 30.0f + dx;
        if (p.Id != PageTop)
        {
            const float backW = L.IconW(MenuIcon::Back);
            L.Icon(MenuIcon::Back, x0 + 27.0f + dx, 132.5f - L.IconH(MenuIcon::Back) * 0.5f, Ink, a);
            tx += backW + 8.0f;
        }
        const float box = x0 + pwu - 30.0f + dx - tx;
        // wider than its box: on the ticker, inside the box, soft at the edges
        // where text is hidden
        const float w = L.TextW(MenuFont::Title, text.c_str());
        if (w > box && &p == &Stack.back() && !TickerTold)
        {
            TickerTold = true;
            fprintf(stderr, "menu: the title \"%s\" is %.0f units over its box of %.0f: on the ticker, %.2f s a round trip\n",
                    text.c_str(), w - box, box, 2.0f * (1.5f + (w - box) / 30.0f));
        }
        L.TickerText(MenuFont::Title, tx, 143.0f, box, text.c_str(), Ink, a, tickerT);
    };
    if (Changing)
        title(LeftPage, LeftTitle, MenuAnim::SlideOut(k, ChangeDir, 40.0f), 1.0f - k, LeftTickerT);
    title(cur, TitleShown(cur), Changing ? MenuAnim::SlideIn(k, ChangeDir, 40.0f) : 0.0f, k, TickerT);

    // the divider
    L.Fill(x0 + 30.0f, 162.0f, pwu - 60.0f, L.FromPx(1), Muted, A256(50));

    // the rows
    L.Clip(x0, kListTop - 8.0f, pwu, ListBottom() - kListTop + 8.0f);
    if (Changing)
        DrawRows(L, LeftPage, LeftRows, MenuAnim::SlideOut(k, ChangeDir, 56.0f), 1.0f - k, x0, pwu, false);
    DrawRows(L, cur, rows, Changing ? MenuAnim::SlideIn(k, ChangeDir, 56.0f) : 0.0f, k, x0, pwu, true);
    L.Clip(x0, 0.0f, pwu, L.Units().H);

    // the scroll marks: more above, more below
    const float rowRight = x0 + pwu - kRowX;
    if (cur.Scroll > 0.01f)
        L.Disc(rowRight - 6.0f, 171.0f, 2.3f, Muted, 0.75f);
    if (cur.Scroll + (float)ViewRows < (float)rows.size() - 0.01f)
        L.Disc(rowRight - 6.0f, ListBottom() + 6.0f, 2.3f, Muted, 0.75f);
    L.NoClip();
    L.Translate(0.0f);
}

void IngameMenu::DrawToast(MenuDrawList& L, float x0)
{
    if (ToastText.empty() || ToastT >= kToastHold + kToastOut)
        return;
    const float e = MenuAnim::Ease(ToastT / kToastIn);
    float a = e;
    if (ToastT > kToastHold)
        a *= 1.0f - (ToastT - kToastHold) / kToastOut;
    if (a <= 0.0f)
        return;
    const float y = L.Units().H - 82.0f + kToastRise * (1.0f - e);
    const float tw = L.TextW(MenuFont::Info, ToastText.c_str());
    const uint32_t accent = AccentRgb();
    L.Pill(x0 + 30.0f, y, tw + 36.0f, 34.0f, accent, A256(46) * a);
    L.Disc(x0 + 30.0f + 17.0f, y + 17.0f, 3.0f, accent, a);
    L.Text(MenuFont::Info, x0 + 30.0f + 28.0f, y + 22.0f, ToastText.c_str(), Ink, a);
}

float IngameMenu::Hint(MenuDrawList& L, float x, const char* key, const char* what, float alpha)
{
    const float ring = 16.6f, H = L.Units().H;
    float kw = ring;
    if (strlen(key) == 1)
    {
        L.IconCentred(MenuIcon::HintRing, x + ring * 0.5f, H - 27.0f, Muted, alpha);
        L.Text(MenuFont::HintKey, x + ring * 0.5f, H - 22.9f, key, Ink, alpha, MenuAlign::Middle);
    }
    else
    {
        // Start, Select: the word in a pill
        kw = L.TextW(MenuFont::HintKey, key, 0.5f, true) + 12.0f;
        L.Pill(x, H - 35.3f, kw, 16.6f, Muted, 0.28f * alpha);
        L.Text(MenuFont::HintKey, x + 6.0f, H - 22.9f, key, Ink, alpha, MenuAlign::Start, 0, 0.5f, true);
    }
    const float lw = L.Text(MenuFont::Hint, x + kw + 8.0f, H - 22.0f, T(what), Muted, alpha);
    return x + kw + 8.0f + lw + 16.0f;
}

void IngameMenu::DrawHints(MenuDrawList& L, float x0, float alpha)
{
    const bool top = Stack.size() <= 1;
    float x = x0 + 30.0f;
    if (!Stack.empty() && Stack.back().Id == PageLogin)
    {
        // the keyboard's buttons
        x = Hint(L, x, "A", "Type", alpha);
        x = Hint(L, x, "B", "Delete", alpha);
        x = Hint(L, x, "Y", "Shift", alpha);
        x = Hint(L, x, "X", "Symbols", alpha);
        if (x + 150.0f < L.Units().W)
            x = Hint(L, x, "Select", "Next field", alpha);
        Hint(L, x, "Start", LoginField == 0 ? "Next" : "Log in", alpha);
        return;
    }
    if (!Stack.empty() && Stack.back().Id == PageNickname)
    {
        // the nickname's keyboard: Start (or Done) keeps the name, B leaves it as it was
        x = Hint(L, x, "A", "Type", alpha);
        x = Hint(L, x, "B", "Cancel", alpha);
        x = Hint(L, x, "Y", "Shift", alpha);
        if (x + 150.0f < L.Units().W)
            x = Hint(L, x, "X", "Symbols", alpha);
        Hint(L, x, "Start", "Done", alpha);
        return;
    }
    if (!Stack.empty() && Stack.back().Id == PageCheatSearch)
    {
        // the search's keyboard: B keeps what was typed
        x = Hint(L, x, "A", "Type", alpha);
        x = Hint(L, x, "B", "Done", alpha);
        x = Hint(L, x, "Y", "Shift", alpha);
        Hint(L, x, "X", "Symbols", alpha);
        return;
    }
    if (!Stack.empty() && (Stack.back().Id == PageMapButtons || Stack.back().Id == PageMapHotkeys))
    {
        // the mapping pages: A waits for the press that is bound, X clears
        x = Hint(L, x, "A", "Bind", alpha);
        x = Hint(L, x, "X", "Clear", alpha);
        Hint(L, x, "B", "Back", alpha);
        return;
    }
    x = Hint(L, x, "A", "Select", alpha);
    Hint(L, x, "B", top ? "Resume" : "Back", alpha);
}

void IngameMenu::DrawSlots(MenuDrawList& L, MenuGfx& gfx, float alpha)
{
    if (!E.Slots)
        return;
    const float W = L.Units().W;
    // five slots a row, two rows; each picture both screens, top over bottom (2:3)
    const float gap = 16.0f, labelH = 30.0f, top = 28.0f, bottomEdge = L.Units().H - 100.0f;
    float cw = (W - 60.0f - 4.0f * gap) / 5.0f;
    float ch = cw * 1.5f;
    const float maxCh = (bottomEdge - top - gap - 2.0f * labelH) / 2.0f;
    if (ch > maxCh)
    {
        ch = maxCh;
        cw = ch / 1.5f;
    }
    const float gridW = 5.0f * cw + 4.0f * gap;
    const float gx = (W - gridW) * 0.5f;
    const uint32_t accent = AccentRgb();
    for (int s = 0; s < 10; s++)
    {
        const int col = s % 5, row = s / 5;
        const float x = gx + (float)col * (cw + gap);
        const float y = top + (float)row * (ch + labelH + gap);
        const StateSlots::Info info = E.Slots->Get(s);
        // the picture, uploaded the first time it is shown and after the slot changed
        if (info.Used && (SlotImage[s] == NoImage || SlotImageStale[s]))
        {
            // (a slot just written has its new picture in the slots' cache already)
            if (SlotImage[s] != NoImage)
                gfx.RemoveImage(SlotImage[s]);
            SlotImage[s] = NoImage;
            const Picture& pic = E.Slots->Thumb(s);
            if (!pic.Empty())
                SlotImage[s] = gfx.AddImage(pic.Rgba.data(), pic.W, pic.H);
            SlotImageStale[s] = false;
        }
        L.Fill(x, y, cw, ch, 0x000000, 0.45f * alpha);
        if (info.Used && SlotImage[s] != NoImage)
            L.Image(SlotImage[s], x, y, cw, ch, alpha);
        else
            L.Text(MenuFont::Info, x + cw * 0.5f, y + ch * 0.5f + 5.0f, T(info.Used ? "No picture" : "Empty"), Muted, alpha,
                   MenuAlign::Middle, cw - 8.0f);
        const bool sel = s == SlotSel;
        L.Frame(x, y, cw, ch, sel ? 2.5f : 1.0f, sel ? accent : Muted, (sel ? 1.0f : 0.5f) * alpha);
        std::string label = s == 9 ? std::string(T("Auto")) : F("Slot %d", s);
        const MenuFont labelFont = sel ? MenuFont::RowFocus : MenuFont::Value;
        const float lw = L.Text(labelFont, x, y + ch + 21.0f, label.c_str(), sel ? Ink : Muted, alpha, MenuAlign::Start, cw);
        if (info.Used)
        {
            // the time it was saved in what the cell has left beside the
            // label (narrow cells, as on a small panel's larger layout: the
            // time of day alone, or nothing)
            const float room = cw - lw - 8.0f;
            std::string when = MenuLang::Date("%d %b %H:%M", (int64_t)info.When);
            if (L.TextW(MenuFont::Tag11, when.c_str()) > room)
                when = MenuLang::Date("%H:%M", (int64_t)info.When);
            if (L.TextW(MenuFont::Tag11, when.c_str()) <= room)
                L.Text(MenuFont::Tag11, x + cw, y + ch + 21.0f, when.c_str(), Muted, alpha, MenuAlign::End);
        }
    }
}

void IngameMenu::DrawBottom(MenuDrawList& L, MenuGfx& gfx, const std::vector<Row>& rows)
{
    const float e = MenuAnim::Ease(Show);
    // the game dimmed: first in the list, so MenuGfx draws it into the frozen
    // game's own colour, with no layer over the panel of its own (a card or
    // the keyboard on its ground costs no more than that fill, its page
    // fading in or not)
    L.Dim(BottomDim * e);
    // a dark band along the bottom under the messages and the hints, so they
    // read over any game
    L.Scrim(ScrimFrac, ScrimAlpha * e);
    if (SlotsShown > 0.0f)
        DrawSlots(L, gfx, MenuAnim::Smooth(SlotsShown) * e);
    // the Achievements pages: the focused row's card, the keyboard
    DrawRaBottom(L, e, rows);
    DrawCheatSearchBottom(L, e);
    DrawNicknameBottom(L, e);
    DrawToast(L, 0.0f);
    DrawHints(L, 0.0f, e);
}

void IngameMenu::Draw(MenuGfx& gfx)
{
    MenuDrawList& top = gfx.List(MenuPanel::Top);
    MenuDrawList& bottom = gfx.List(MenuPanel::Bottom);
    top.Clear();
    bottom.Clear();
    if (State == StClosed || Stack.empty())
        return;
    TopUnits = gfx.Units(MenuPanel::Top);
    // the rows the top panel has room for (fewer on a small panel, where the
    // whole layout is larger): the pages keep their focus in view with it
    if (const int nv = gfx.Units(MenuPanel::Top).RowsInView(); nv != ViewRows)
    {
        ViewRows = std::max(1, nv);
        for (PageRef& p : Stack)
            KeepInView(p, (int)BuildRows(p).size());
    }
    // the page in view's rows, once for both panels
    const std::vector<Row> rows = BuildRows(Stack.back());
    DrawDrawer(top, rows);
    DrawBottom(bottom, gfx, rows);
}

// ---- the console's nickname ----
// The DS firmware keeps ten characters. The field starts from the name in force and the
// setting changes only on Done (the keyboard's action key, or Start); B leaves it as it was.
namespace
{
constexpr size_t kNicknameMax = 10;
}

void IngameMenu::NicknameOpen()
{
    NickField.Text = Settings::Get(Settings::Key::FwNickname);
    if (NickField.Text.size() > kNicknameMax)
        NickField.Text.resize(kNicknameMax);
    NickField.MaxBytes = kNicknameMax;
    NickField.Caret = (int)NickField.Text.size();
    Kb.Reset();
    PrevTouchDown = false;
    Enter(PageNickname, 0, 0);
}

void IngameMenu::NicknameResult(MenuKeyboard::Result r)
{
    switch (r)
    {
        case MenuKeyboard::Result::Action:
        {
            // (a name of spaces only is no name)
            const size_t first = NickField.Text.find_first_not_of(' ');
            if (first == std::string::npos)
            {
                Toast("Type your user name first");
                break;
            }
            const size_t last = NickField.Text.find_last_not_of(' ');
            const std::string name = NickField.Text.substr(first, last - first + 1);
            if (name != Settings::Get(Settings::Key::FwNickname))
            {
                Settings::Set(Settings::Key::FwNickname, name);
                fprintf(stderr, "menu: nickname set (%d characters)\n", (int)name.size());
            }
            Back();
            break;
        }
        case MenuKeyboard::Result::Cancel:
            Back();
            break;
        default:
            break;
    }
}

IngameMenu::Request IngameMenu::NicknameFrame(uint32_t pressed, uint32_t fire, const MenuTouch& touch)
{
    if (pressed & kKeyB)
    {
        Back();
        return Request();
    }
    if (pressed & kKeyStart)
    {
        NicknameResult(MenuKeyboard::Result::Action);
        return Request();
    }
    MenuKeyboard::Result r = Kb.Keys(NickField, pressed, fire, RaTime);
    if ((touch.Down || touch.Tapped || PrevTouchDown) && RaBottomUnits.W > 0)
    {
        const MenuKeyboard::Result t = Kb.Touch(NickField, touch.Down, touch.Tapped, touch.X * RaBottomUnits.W,
                                                touch.Y * RaBottomUnits.H, RaTime);
        if (t != MenuKeyboard::Result::None)
            r = t;
    }
    PrevTouchDown = touch.Down;
    NicknameResult(r);
    return Request();
}

bool IngameMenu::NicknameNav(const std::string& cmd)
{
    if (Stack.empty() || Stack.back().Id != PageNickname)
        return false;
    if (cmd.compare(0, 5, "type:") == 0)
    {
        // (tests: each character on its key, as a press would)
        for (const char ch : cmd.substr(5))
            if ((unsigned char)ch < 0x80 && !Kb.Type(NickField, (unsigned char)ch, RaTime))
                fprintf(stderr, "menu: no key types '%c'\n", ch);
        return true;
    }
    static const struct { const char* Name; uint32_t Press, Fire; } kKeys[] = {
        {"up", 0, kKeyUp}, {"down", 0, kKeyDown}, {"left", 0, kKeyLeft}, {"right", 0, kKeyRight},
        {"accept", kKeyA, 0}, {"a", kKeyA, 0}, {"cancel", kKeyB, 0}, {"b", kKeyB, 0}, {"x", kKeyX, 0},
        {"y", kKeyY, 0}, {"start", kKeyStart, 0},
    };
    for (const auto& k : kKeys)
        if (cmd == k.Name)
        {
            NicknameFrame(k.Press, k.Fire, MenuTouch());
            return true;
        }
    return false;
}

void IngameMenu::DrawNicknameBottom(MenuDrawList& L, float alpha)
{
    if (Stack.empty() || Stack.back().Id != PageNickname)
        return;
    MenuKeyboard::Labels lab;
    lab.Field = "Nickname";
    lab.ActionText = "Done";
    lab.ActionIcon = MenuIcon::Enter;
    lab.Placeholder = "Nickname";
    Kb.Draw(L, NickField, lab, AccentRgb(), alpha * (Changing ? MenuAnim::Smooth(ChangeT) : 1.0f), RaTime);
}

}
