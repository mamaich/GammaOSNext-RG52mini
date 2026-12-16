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

// The in-game menu's RetroAchievements pages (IngameMenu.h):
//
//   Top page: "Achievements" (a trophy), its value "12/34", "Log in",
//   "Offline" or "Off".
//   Achievements: the account (A: log out, after a confirm) or "Log in";
//   Achievements On/Off; Hardcore (on: "Restart the game in hardcore?");
//   the connection (or "Sync now" while unlocks wait); Leaderboards; the
//   four popup settings; then the set with badges, by group (Waiting to
//   sync, Active challenges, Almost there, Locked, Unlocked, Unsupported),
//   a title, its points and how far it is per row. The lower panel shows
//   the focused achievement's card, or the game's summary for the other rows.
//   Leaderboards: one row each (its running value); the lower panel the
//   focused one's card with its best entries, asked for once the focus rests
//   on it. A opens its Rankings page.
//   Log in: the user name and the password (dots, Show on the keyboard) on
//   the upper panel, the keyboard (MenuKeyboard.h) on the lower one; then
//   "Signing in...", "Signed in as ..." and back to the Achievements page.
//
// The lists come from the session when a page opens and when its
// Generation() moves, never per frame; the menu runs while the game is
// paused (in hardcore between the game's frames), on the emulation thread.

#include "IngameMenu.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>

#include "Input.h"
#include "MenuLang.h"
#include "RaCards.h"
#include "RaUi.h"
#include "StateSlots.h"

namespace MelonNano
{

using MenuStyle::Muted;

namespace
{

// the focus rests this long on a leaderboard before its entries are asked for
constexpr float kRankRest = 0.4f;
// signed in: the page stays this long before it goes back
constexpr float kSignedInStay = 1.4f;
// the About row's Ref (its card is the privacy note), the Hardcore row's (what hardcore does)
constexpr int kAboutRow = -2;
constexpr int kHardcoreRow = -3;

// a count in its words, in the system's language (oneFormat / manyFormat hold one %d)
std::string Plural(int n, const char* oneFormat, const char* manyFormat)
{
    return MenuLang::Count(n, oneFormat, manyFormat);
}

using MenuLang::T;
using MenuLang::F;

}

RaSource* IngameMenu::RaSrc() const
{
    return E.Ra ? E.Ra->Source() : nullptr;
}

bool IngameMenu::RaGates() const
{
    RaSource* s = RaSrc();
    return s && s->HardcoreGates();
}

std::string IngameMenu::RaTitle(const PageRef& p) const
{
    switch (p.Id)
    {
        case PageAchievements: return "Achievements";
        case PageLeaderboards: return "Leaderboards";
        case PageRankings:
            return p.Arg >= 0 && p.Arg < (int)RaBoards.size() ? RaBoards[p.Arg].Title : "Rankings";
        case PageLogin: return "Log in";
        default: return "";
    }
}

void IngameMenu::RaRefresh(bool force)
{
    RaSource* s = RaSrc();
    if (!s)
        return;
    const uint32_t g = s->Generation();
    if (!force && RaHave && g == RaGenSeen)
        return;
    if (!RaHave)
    {
        // (what came before this opening is no news)
        RaSyncSeen = E.Ra->SyncGeneration();
    }
    RaGenSeen = g;
    RaHave = true;
    RaStateNow = s->GetState();
    RaStatus = s->StatusText();
    RaUser = s->User();
    RaGame = s->Game();
    RaQueue = s->Queue();
    RaPrefs = s->GetPrefs();
    RaHardcorePref = s->HardcorePreference();
    RaEnabledNow = s->Enabled();
    {
        const RaSource::ClientVerdict v = s->Verdict();
        RaNotice = ApprovalNotice(v, false);
        RaNoticeShort = ApprovalNotice(v, true);
    }
    // the lists, only while a page shows them
    bool ach = false, boards = false;
    for (const PageRef& p : Stack)
    {
        ach = ach || p.Id == PageAchievements;
        boards = boards || p.Id == PageLeaderboards || p.Id == PageRankings;
    }
    if (ach)
        RaAch = s->Achievements();
    if (boards)
        RaBoards = s->Leaderboards();
    RaRank = s->GetRankings();
}

void IngameMenu::RaFrame(float dt)
{
    RaTime += dt;
    RaSource* s = RaSrc();
    if (!s)
        return;
    // the events that came meanwhile (the cards keep theirs for later)
    E.Ra->Pump();
    RaRefresh(false);
    if (E.Ra->SyncGeneration() != RaSyncSeen)
    {
        RaSyncSeen = E.Ra->SyncGeneration();
        const int sent = E.Ra->SyncSent, refused = E.Ra->SyncRefused, left = E.Ra->SyncLeft;
        if (refused || left)
            Toast(Plural(sent, "%d unlock sent", "%d unlocks sent") + ", " + F("%d not", refused + left));
        else
            Toast(sent ? Plural(sent, "%d unlock sent", "%d unlocks sent") : std::string("Nothing waiting to sync"));
    }
    if (Stack.empty())
        return;
    PageRef& p = Stack.back();
    // the login's answer
    if (LoginBusy && E.Ra->LoginAnswer() != 0)
    {
        LoginBusy = false;
        if (E.Ra->LoginAnswer() > 0)
        {
            LoginMsg = F("Signed in as %s", E.Ra->LoginName().c_str());
            LoginMsgRgb = RaCards::kGreen;
            LoginDoneT = RaTime;
            fprintf(stderr, "menu: signed in\n");
        }
        else
        {
            LoginMsg = E.Ra->LoginError();
            LoginMsgRgb = RaCards::kRed;
            fprintf(stderr, "menu: the login failed (%s)\n", LoginMsg.c_str());
        }
        E.Ra->LoginShown();
    }
    if (LoginDoneT >= 0.0f && RaTime - LoginDoneT >= kSignedInStay)
    {
        LoginDoneT = -1.0f;
        if (LoginRestart)
        {
            // signed in with hardcore turned on: the game starts over in it
            LoginRestart = false;
            if (Pending.What == Request::None)
                Pending.What = Request::RestartGame;
            Close();
            return;
        }
        if (p.Id == PageLogin)
            Back();
        return;
    }
    // a leaderboard's entries: the focused one once the focus rests on it, a Rankings page's at once
    uint32_t want = 0;
    if (p.Id == PageLeaderboards)
    {
        // (the page's rows are the boards in their order, row i board i: BuildRaRows)
        if (p.Focus >= 0 && p.Focus < (int)RaBoards.size())
            want = RaBoards[p.Focus].Id;
    }
    else if (p.Id == PageRankings && p.Arg >= 0 && p.Arg < (int)RaBoards.size())
    {
        want = RaBoards[p.Arg].Id;
        RaRankRest = kRankRest;
    }
    if (want != RaRankWant)
    {
        RaRankWant = want;
        RaRankRest = p.Id == PageRankings ? kRankRest : 0.0f;
    }
    else
        RaRankRest += dt;
    if (want && want != RaRankAsked && RaRankRest >= kRankRest)
    {
        RaRankAsked = want;
        if (RaRank.LeaderboardId != want || RaRank.Failed)
            s->FetchRankings(want, 1, 25);
    }
}

void IngameMenu::RaTopRow(std::vector<Row>& rows)
{
    Row r;
    r.Kind = RowKind::Link;
    r.Label = "Achievements";
    r.Icon = MenuIcon::Trophy;
    r.Link = PageAchievements;
    if (!RaSrc())
        r.Text = "Off";
    else
    {
        using St = RaClient::State;
        switch (RaStateNow)
        {
            case St::Off: r.Text = "Off"; break;
            case St::LoggedOut: r.Text = "Log in"; break;
            case St::LoggingIn: r.Text = "Signing in"; break;
            case St::Offline: r.Text = "Offline"; break;
            case St::Error: r.Text = "None"; break;
            default:
                if (RaGame.Loaded && RaGame.NumAchievements)
                    r.Text = std::to_string(RaGame.NumUnlocked) + "/" + std::to_string(RaGame.NumAchievements);
                else
                    r.Text = "None";
                break;
        }
    }
    rows.push_back(std::move(r));
}

void IngameMenu::BuildRaRows(const PageRef& p, std::vector<Row>& rows)
{
    RaSource* s = RaSrc();
    auto info = [&](const std::string& label, const std::string& text, uint32_t rgb = 0) -> Row&
    {
        Row r;
        r.Kind = RowKind::Info;
        r.Label = label;
        r.Text = text;
        r.ValueRgb = rgb;
        rows.push_back(std::move(r));
        return rows.back();
    };
    auto action = [&](const std::string& label, int act, const std::string& text = "") -> Row&
    {
        Row r;
        r.Kind = RowKind::Action;
        r.Label = label;
        r.Action = act;
        r.Text = text;
        rows.push_back(std::move(r));
        return rows.back();
    };
    auto pref = [&](const char* label, bool on, bool RaClient::Prefs::*field)
    {
        Row r;
        r.Kind = RowKind::Value;
        r.Label = label;
        r.Choices = {"Off", "On"};
        r.Index = on ? 1 : 0;
        r.Change = [this, s, field](int)
        {
            RaClient::Prefs pr = s->GetPrefs();
            pr.*field = !(pr.*field);
            s->SetPrefs(pr);
            RaPrefs = pr;
        };
        rows.push_back(std::move(r));
    };
    if (!s)
    {
        if (p.Id == PageAchievements)
            info("RetroAchievements", "Not in this run");
        return;
    }
    const uint32_t accent = AccentRgb();
    using St = RaClient::State;
    switch (p.Id)
    {
        case PageAchievements:
        {
            // (the settings and a group name a few rows of the set apart: one allocation)
            rows.reserve(RaAch.size() + 24);
            if (RaStateNow == St::LoggedOut || (RaStateNow == St::LoggingIn && !RaUser.LoggedIn))
            {
                Row& r = action("Log in", ActRaLogin, RaStateNow == St::LoggingIn ? "Signing in..." : "RetroAchievements");
                r.Kind = RowKind::Action;
            }
            else
            {
                // the account: A logs out (after a confirm)
                Row& acc = action(RaUser.DisplayName.empty() ? RaUser.Name : RaUser.DisplayName, ActRaLogout,
                                  F("%s points", RaCards::Thousands(RaUser.Points).c_str()));
                acc.Badge = RaUser.AvatarUrl;
                acc.Raw = true;
                Row on;
                on.Kind = RowKind::Value;
                on.Label = "Achievements";
                on.Choices = {"Off", "On"};
                on.Index = RaEnabledNow ? 1 : 0;
                const bool now = RaEnabledNow;
                on.Change = [this, s, now](int)
                {
                    s->SetEnabled(!now);
                    Toast(now ? "Achievements off: your login stays" : "Achievements on");
                };
                rows.push_back(std::move(on));
                {
                    Row& hr = action("Hardcore", ActRaHardcore, RaHardcorePref ? "On" : "Off (softcore)");
                    hr.ValueRgb = RaHardcorePref ? RaCards::kGold : 0;
                    // (its card on the lower panel: what hardcore does)
                    hr.Ref = kHardcoreRow;
                }
                // softcore although hardcore is the setting (or was, until the server's verdict
                // turned a default off): the core's reason, the player's only explanation, whole
                // (a note under the Hardcore row, never focused)
                if (!RaGame.ModeReason.empty())
                {
                    Row note;
                    note.Kind = RowKind::Info;
                    note.Header = true;
                    note.Note = true;
                    note.Label = F("Softcore now: %s", RaCards::LowerFirst(T(RaGame.ModeReason)).c_str());
                    note.ValueRgb = RaCards::kAmber;
                    rows.push_back(std::move(note));
                }
                // the connection, or the unlocks waiting to be sent
                if (RaQueue.Waiting > 0 && RaStateNow == St::Online)
                    action("Sync now", ActRaSync, Plural(RaQueue.Waiting, "%d waiting", "%d waiting")).ValueRgb = RaCards::kAmber;
                else if (RaStateNow == St::Offline)
                    info("Status", RaQueue.Waiting > 0 ? F("Offline: %s", Plural(RaQueue.Waiting, "%d unlock waits",
                                                                                 "%d unlocks wait").c_str())
                                                       : std::string("Offline"), RaCards::kAmber);
                else if (RaStateNow == St::LoggingIn)
                    info("Status", RaStatus.empty() ? "Signing in..." : RaStatus);
                else if (RaStateNow == St::Error)
                    info("Status", RaStatus.empty() ? "No set for this game" : RaStatus, RaCards::kRed).ValueShare = 0.7f;
                else if (RaStateNow == St::Off)
                    info("Status", "Off");
                else
                    info("Status", RaGame.SessionMode == RaClient::Mode::Hardcore ? "Online, hardcore" : "Online");
                if (RaGame.Loaded && RaGame.NumLeaderboards)
                {
                    Row r;
                    r.Kind = RowKind::Link;
                    r.Label = "Leaderboards";
                    r.Link = PageLeaderboards;
                    r.Text = std::to_string(RaGame.NumLeaderboards);
                    rows.push_back(std::move(r));
                }
            }
            pref("Progress popups", RaPrefs.ProgressPopups, &RaClient::Prefs::ProgressPopups);
            pref("Challenge indicators", RaPrefs.ChallengeIndicators, &RaClient::Prefs::ChallengeIndicators);
            // (only what is shown: leaderboard entries are always sent)
            pref("Leaderboard popups", RaPrefs.LeaderboardTrackers, &RaClient::Prefs::LeaderboardTrackers);
            pref("Unlock sound", RaPrefs.UnlockSound, &RaClient::Prefs::UnlockSound);
            // the set, by group
            int groupAt = -1;
            for (size_t i = 0; i < RaAch.size(); i++)
            {
                const RaClient::Achievement& a = RaAch[i];
                if (a.Id >= RaCards::kServerWarningId)
                    continue;       // (the server's warning entry is no achievement)
                if ((int)a.In != groupAt)
                {
                    groupAt = (int)a.In;
                    int count = 0;
                    for (size_t k = i; k < RaAch.size() && RaAch[k].In == a.In; k++)
                        count += RaAch[k].Id < RaCards::kServerWarningId ? 1 : 0;
                    Row h;
                    h.Kind = RowKind::Info;
                    h.Header = true;
                    h.Label = RaClient::GroupName(a.In);
                    h.Text = std::to_string(count);
                    rows.push_back(std::move(h));
                }
                Row r;
                r.Kind = RowKind::Info;
                r.Label = a.Title;
                r.Raw = true;
                r.Badge = a.Unlocked ? a.BadgeUrl : (a.BadgeLockedUrl.empty() ? a.BadgeUrl : a.BadgeLockedUrl);
                const std::string pts = Plural((int)a.Points, "%d pt", "%d pts");
                if (!a.Measured.empty() && !a.Unlocked)
                {
                    r.Text = a.Measured + " \xC2\xB7 " + pts;
                    r.Progress = std::clamp(a.MeasuredPercent / 100.0f, 0.0f, 1.0f);
                }
                else
                    r.Text = pts;
                if (a.Queued)
                    r.ValueRgb = RaCards::kAmber;
                else if (a.In == RaClient::Group::ActiveChallenge)
                    r.ValueRgb = RaCards::kGold;
                r.Ref = (int)i;
                rows.push_back(std::move(r));
            }
            if (RaAch.empty() && RaUser.LoggedIn && RaStateNow != St::Off && !RaStatus.empty() && RaStateNow != St::Error)
                info("Achievements", RaStatus).ValueShare = 0.7f;
            // what is kept and sent (the lower panel's privacy note)
            info("About RetroAchievements", "").Ref = kAboutRow;
            break;
        }
        case PageLeaderboards:
        {
            for (size_t i = 0; i < RaBoards.size(); i++)
            {
                const RaClient::Leaderboard& b = RaBoards[i];
                Row r;
                r.Kind = RowKind::Link;
                r.Label = b.Title;
                r.Raw = true;
                r.Link = PageRankings;
                r.LinkArg = (int)i;
                r.Ref = (int)i;
                if (b.Tracking && !b.Tracker.empty())
                {
                    r.Text = b.Tracker;
                    r.ValueRgb = RaCards::kGold;
                }
                else if (b.Unsupported)
                    r.Text = "Unsupported";
                rows.push_back(std::move(r));
            }
            if (rows.empty())
                info("No leaderboards", "");
            break;
        }
        case PageRankings:
        {
            const uint32_t id = p.Arg >= 0 && p.Arg < (int)RaBoards.size() ? RaBoards[p.Arg].Id : 0;
            if (!id || RaRank.LeaderboardId != id || RaRank.Loading)
                info("Loading...", "");
            else if (RaRank.Failed)
                info("Could not load the entries", RaRank.Error, RaCards::kRed).ValueShare = 0.6f;
            else if (RaRank.Entries.empty())
                info("No entries yet", "");
            else
                for (size_t i = 0; i < RaRank.Entries.size(); i++)
                {
                    const RaClient::Ranking& e = RaRank.Entries[i];
                    Row& r = info("#" + std::to_string(e.Rank) + "  " + e.User, e.Score, e.Self ? accent : 0);
                    r.Raw = true;
                    r.Ref = (int)i;
                    r.ValueShare = 0.4f;
                }
            break;
        }
        case PageLogin:
        {
            Row u;
            u.Kind = RowKind::Field;
            u.Label = "User name";
            u.Text = LoginUser.Text;
            u.Choices = {"Your RetroAchievements name"};
            u.Caret = LoginField == 0 && !LoginBusy ? LoginUser.Caret : -1;
            u.ValueShare = 0.60f;
            rows.push_back(std::move(u));
            Row w;
            w.Kind = RowKind::Field;
            w.Label = "Password";
            w.Choices = {"Your password"};
            w.ValueShare = 0.60f;
            if (LoginReveal)
            {
                w.Text = LoginPass.Text;
                w.Caret = LoginPass.Caret;
            }
            else
            {
                // as dots: the caret counted in characters
                int chars = 0, before = 0;
                for (int i = 0; i < (int)LoginPass.Text.size(); i++)
                    if (((unsigned char)LoginPass.Text[i] & 0xC0) != 0x80)
                    {
                        chars++;
                        if (i < LoginPass.Caret)
                            before++;
                    }
                for (int i = 0; i < chars; i++)
                    w.Text += "\xE2\x80\xA2";
                w.Caret = before * 3;
            }
            if (LoginField != 1 || LoginBusy)
                w.Caret = -1;
            rows.push_back(std::move(w));
            // hardcore, on unless turned off (the keyboard's Hardcore button)
            Row hc;
            hc.Kind = RowKind::Info;
            hc.Label = "Hardcore";
            hc.Text = LoginHardcore ? "On, the game restarts" : "Off (softcore)";
            hc.ValueRgb = LoginHardcore ? RaCards::kGold : 0;
            hc.ValueShare = 0.60f;
            rows.push_back(std::move(hc));
            if (!RaNoticeShort.empty())
                info("Approval", RaNoticeShort, RaCards::kAmber).ValueShare = 0.66f;
            static const char* const kDots[4] = {"", ".", "..", "..."};
            action("Log in", ActRaLoginGo, LoginBusy ? std::string(T("Signing in")) + kDots[(int)(RaTime * 3.0f) & 3] : "");
            if (!LoginMsg.empty() && !LoginBusy)
            {
                Row& m = info(LoginMsg, "");
                m.ValueRgb = LoginMsgRgb;
                m.Label = LoginMsg;
            }
            else
                info("New here?", "retroachievements.org").ValueShare = 0.6f;
            break;
        }
        default:
            break;
    }
}

IngameMenu::Request IngameMenu::RaSelect(PageRef& p, Row& r)
{
    Request q;
    RaSource* s = RaSrc();
    const int act = r.Action;
    if (act == ActRaOffHardcore)
    {
        Toast("Load state is off in hardcore");
        return q;
    }
    if (act == ActRaOffCheats)
    {
        Toast("Cheats are off in hardcore");
        return q;
    }
    if (act == ActRaDeleteAll)
    {
        Enter(PageConfirm, ConfirmDeleteAll, 0);
        return q;
    }
    if (act == ActRaResumeSoft)
    {
        // the restart goes on from where the game is: the session is softcore after it
        // (main tells the core before the state loads, with the reason)
        q.What = Request::RestartToApply;
        CloseNow();
        return q;
    }
    if (act == ActRaSoftLoad)
    {
        if (E.Slots && !E.Slots->Get(SlotSel).Used)
            Toast("No save state");
        else
            Enter(PageConfirm, ConfirmSoftLoad, 0);
        return q;
    }
    if (!s)
        return q;
    switch (act)
    {
        case ActRaLogin:
            Enter(PageLogin, 0, 0);
            break;
        case ActRaLogout:
            Enter(PageConfirm, ConfirmLogout, 0);
            break;
        case ActRaHardcore:
            if (!RaHardcorePref)
                Enter(PageConfirm, ConfirmHardcore, 0);
            else
            {
                s->SetHardcore(false);
                RaRefresh(true);
                Toast("Hardcore off: softcore from now on");
            }
            break;
        case ActRaSync:
            s->SyncNow();
            Toast(Plural(RaQueue.Waiting, "Sending %d unlock...", "Sending %d unlocks..."));
            break;
        case ActRaLoginGo:
            RaSubmitLogin();
            break;
        case ActConfirmYes:
            if (p.Arg == ConfirmHardcore)
            {
                const RaClient::HardcoreChange ch = s->SetHardcore(true);
                Back();
                if (ch == RaClient::HardcoreChange::NeedsRestart)
                {
                    // the game starts over, in hardcore (main: RaClient::GameRestarted())
                    q.What = Request::RestartGame;
                    Close();
                }
                else
                    Toast("Hardcore on");
            }
            else if (p.Arg == ConfirmSoftLoad)
            {
                // softcore for this session (live, the setting stays on), then the state:
                // never one loaded in hardcore
                s->SwitchToSoftcore("A saved state was loaded");
                Back();
                if (s->HardcoreGates())
                    Toast("Hardcore could not be turned off");
                else
                {
                    q.What = Request::LoadState;
                    q.Slot = SlotSel;
                }
            }
            else if (p.Arg == ConfirmLogout)
            {
                // the token goes; the sets, pictures and waiting unlocks stay for the next login
                s->Logout(RaClient::LogoutKind::KeepUnsynced);
                LoginPass.Wipe();
                Back();
                Toast("Logged out");
            }
            else if (p.Arg == ConfirmRestartApply)
            {
                // a fresh boot: nothing resumed, the new session starts in hardcore
                q.What = Request::RestartToApplyFresh;
                CloseNow();
                return q;
            }
            else if (p.Arg == ConfirmDeleteAll)
            {
                s->Logout(RaClient::LogoutKind::DeleteAll);
                LoginPass.Wipe();
                Back();
                Back();
                Toast("Logged out, all data deleted");
            }
            RaRefresh(true);
            break;
        default:
            break;
    }
    return q;
}

void IngameMenu::RaLoginOpen()
{
    Kb.Reset();
    LoginField = LoginUser.Text.empty() ? 0 : 1;
    LoginPass.Wipe();
    LoginReveal = false;
    LoginBusy = false;
    LoginMsg.clear();
    LoginDoneT = -1.0f;
    PrevTouchDown = false;
    // the default the core reports (softcore until the server validates GammaOS);
    // what the player picks here is shown as picked
    LoginHardcore = RaSrc() && RaSrc()->HardcorePreference();
    LoginRestart = false;
    if (!Stack.empty())
        Stack.back().Focus = LoginField;
}

void IngameMenu::RaLoginLeave()
{
    LoginPass.Wipe();
    if (E.Ra && LoginBusy)
        E.Ra->LoginLeft();
    LoginBusy = false;
    LoginDoneT = -1.0f;
}

void IngameMenu::RaSubmitLogin()
{
    RaSource* s = RaSrc();
    if (!s || LoginBusy)
        return;
    if (LoginUser.Text.empty())
    {
        LoginField = 0;
        LoginMsg = "Type your user name first";
        LoginMsgRgb = RaCards::kRed;
    }
    else if (LoginPass.Text.empty())
    {
        LoginField = 1;
        LoginMsg = "Type your password";
        LoginMsgRgb = RaCards::kRed;
    }
    else
    {
        // the hardcore choice first, so the session starts the way it was chosen
        // (turned on, the game starts over once the login is through)
        LoginRestart = false;
        if (LoginHardcore != s->HardcorePreference())
            LoginRestart = s->SetHardcore(LoginHardcore) == RaClient::HardcoreChange::NeedsRestart;
        E.Ra->LoginAsked();
        s->Login(LoginUser.Text, LoginPass.Text);
        // (the session holds it for its one request; nothing of it stays here)
        LoginPass.Wipe();
        LoginBusy = true;
        LoginMsg.clear();
        fprintf(stderr, "menu: login sent\n");
    }
    if (!Stack.empty() && Stack.back().Id == PageLogin)
        Stack.back().Focus = LoginBusy ? 2 : LoginField;
}

void IngameMenu::RaKeyboardResult(MenuKeyboard::Result r)
{
    switch (r)
    {
        case MenuKeyboard::Result::Cancel:
            Back();
            return;
        case MenuKeyboard::Result::NextField:
            LoginField ^= 1;
            break;
        case MenuKeyboard::Result::Reveal:
            LoginReveal = !LoginReveal;
            break;
        case MenuKeyboard::Result::Hardcore:
            LoginHardcore = !LoginHardcore;
            break;
        case MenuKeyboard::Result::Action:
            if (LoginField == 0)
                LoginField = 1;
            else
                RaSubmitLogin();
            break;
        case MenuKeyboard::Result::Edited:
            if (!LoginBusy)
                LoginMsg.clear();
            break;
        default:
            break;
    }
    if (!Stack.empty() && Stack.back().Id == PageLogin && !LoginBusy)
        Stack.back().Focus = LoginField;
}

IngameMenu::Request IngameMenu::RaLoginFrame(uint32_t pressed, uint32_t fire, const MenuTouch& touch)
{
    TextField& f = LoginField ? LoginPass : LoginUser;
    if (LoginBusy || LoginDoneT >= 0.0f)
    {
        // waiting for the answer: B leaves, nothing else
        if (pressed & kKeyB)
            Back();
        return Request();
    }
    MenuKeyboard::Result r = Kb.Keys(f, pressed, fire, RaTime);
    if ((touch.Down || touch.Tapped || PrevTouchDown) && RaBottomUnits.W > 0)
    {
        const MenuKeyboard::Result t = Kb.Touch(f, touch.Down, touch.Tapped, touch.X * RaBottomUnits.W,
                                                touch.Y * RaBottomUnits.H, RaTime);
        if (t != MenuKeyboard::Result::None)
            r = t;
    }
    PrevTouchDown = touch.Down;
    RaKeyboardResult(r);
    return Request();
}

bool IngameMenu::RaNav(const std::string& cmd)
{
    if (Stack.empty() || Stack.back().Id != PageLogin)
        return false;
    TextField& f = LoginField ? LoginPass : LoginUser;
    if (cmd.compare(0, 5, "type:") == 0)
    {
        // (tests: each character on its key, as a press would)
        const std::string text = cmd.substr(5);
        for (size_t i = 0; i < text.size(); i++)
        {
            uint32_t cp = (unsigned char)text[i];
            if (cp >= 0x80)
                continue;
            if (!Kb.Type(LoginField ? LoginPass : LoginUser, cp, RaTime))
                fprintf(stderr, "menu: no key types '%c'\n", (char)cp);
        }
        RaKeyboardResult(MenuKeyboard::Result::Edited);
        return true;
    }
    if (cmd.compare(0, 4, "tap:") == 0)
    {
        float x = 0, y = 0;
        if (sscanf(cmd.c_str() + 4, "%f,%f", &x, &y) == 2 && RaBottomUnits.W > 0)
        {
            Kb.Touch(f, true, false, x * RaBottomUnits.W, y * RaBottomUnits.H, RaTime);
            RaKeyboardResult(Kb.Touch(f, false, false, x * RaBottomUnits.W, y * RaBottomUnits.H, RaTime));
            fprintf(stderr, "menu: tap %.3f,%.3f on the keyboard\n", x, y);
        }
        return true;
    }
    static const struct { const char* Name; uint32_t Press, Fire; } kKeys[] = {
        {"up", 0, kKeyUp}, {"down", 0, kKeyDown}, {"left", 0, kKeyLeft}, {"right", 0, kKeyRight},
        {"accept", kKeyA, 0}, {"a", kKeyA, 0}, {"cancel", kKeyB, 0}, {"b", kKeyB, 0}, {"x", kKeyX, 0},
        {"y", kKeyY, 0}, {"l", kKeyL, 0}, {"r", kKeyR, 0}, {"start", kKeyStart, 0}, {"select", kKeySelect, 0},
    };
    for (const auto& k : kKeys)
        if (cmd == k.Name)
        {
            const Request q = RaLoginFrame(k.Press, k.Fire, MenuTouch());
            if (q.What != Request::None && Pending.What == Request::None)
                Pending = q;
            fprintf(stderr, "menu: keyboard focus %s, field %d \"%s\"\n", Kb.FocusName().c_str(), LoginField,
                    LoginField ? "(hidden)" : LoginUser.Text.c_str());
            return true;
        }
    return false;
}

void IngameMenu::DrawRaRowExtras(MenuDrawList& L, const Row& r, float, float yy, float a, bool focused, float& labelX)
{
    if (r.Badge.empty() && !(r.Ref >= 0 && Stack.back().Id == PageAchievements && !r.Header))
        return;
    RaSource* s = RaSrc();
    const float size = 32.0f, y = yy + (44.0f - size) * 0.5f;
    std::shared_ptr<const Picture> pic;
    if (s && !r.Badge.empty() && s->Badge(r.Badge, pic) && pic && !pic->Empty())
        L.Bitmap(pic, labelX, y, size, size, a);
    else
    {
        // (still on its way)
        L.RoundBox(labelX, y, size, size, 5.0f, Muted, 0.14f * a);
        L.IconCentred(MenuIcon::Trophy, labelX + size * 0.5f, y + size * 0.5f, focused ? AccentRgb() : Muted, a);
    }
    labelX += size + 12.0f;
}

void IngameMenu::DrawRaBottom(MenuDrawList& L, float alpha, const std::vector<Row>& rows)
{
    RaBottomUnits = L.Units();
    if (Stack.empty())
        return;
    const PageRef& p = Stack.back();
    if (p.Id != PageAchievements && p.Id != PageLeaderboards && p.Id != PageRankings && p.Id != PageLogin &&
        !(p.Id == PageConfirm && (p.Arg == ConfirmHardcore || p.Arg == ConfirmLogout || p.Arg == ConfirmSoftLoad ||
                                  p.Arg == ConfirmDeleteAll || p.Arg == ConfirmRestartApply)))
        return;
    RaSource* s = RaSrc();
    if (!s)
        return;
    const uint32_t accent = AccentRgb();
    // the card fades with the page it belongs to
    const float a = alpha * (Changing ? MenuAnim::Smooth(ChangeT) : 1.0f);
    if (p.Id == PageLogin)
    {
        MenuKeyboard::Labels lab;
        lab.Field = LoginField ? "Password" : "User name";
        lab.ActionText = LoginField ? "Log in" : "Next";
        lab.ActionIcon = LoginField ? MenuIcon::Enter : MenuIcon::KeyRight;
        lab.Masked = LoginField == 1;
        lab.Revealed = LoginReveal;
        lab.Busy = LoginBusy;
        lab.Hardcore = LoginHardcore ? 1 : 0;
        Kb.Draw(L, LoginField ? LoginPass : LoginUser, lab, accent, a, RaTime);
        return;
    }
    // a confirm: what its Yes does
    if (p.Id == PageConfirm && p.Arg == ConfirmHardcore)
    {
        RaCards::DrawNotice(L, "Hardcore", RaCards::kGold, "Restart the game in hardcore?",
                            RaCards::HardcoreRules(true, RaNotice), MenuIcon::Lock, accent, a);
        return;
    }
    if (p.Id == PageConfirm && p.Arg == ConfirmSoftLoad)
    {
        RaCards::DrawNotice(L, "Hardcore", RaCards::kGold, "Switch to softcore and load?",
                            {"Loading a state ends hardcore for this session.",
                             "Unlocks from then on count as softcore.",
                             "Hardcore stays your setting: the next game starts in it again."},
                            MenuIcon::Lock, accent, a);
        return;
    }
    if (p.Id == PageConfirm && p.Arg == ConfirmRestartApply)
    {
        RaCards::DrawNotice(L, "Hardcore", RaCards::kGold, "Restart to apply the settings?",
                            {"Start over: the game restarts from the beginning and stays in hardcore. Progress since "
                             "your last in-game save is lost (a copy stays in the autosave slot: loading it switches "
                             "to softcore).",
                             "Resume here: the game goes on from where you are after the restart, and the session "
                             "switches to softcore (a resumed game cannot be hardcore)."},
                            MenuIcon::Reset, accent, a);
        return;
    }
    if (p.Id == PageConfirm && p.Arg == ConfirmDeleteAll)
    {
        std::vector<std::string> pts;
        if (RaQueue.Waiting > 0)
            pts.push_back(Plural(RaQueue.Waiting, "%d unlock has not been sent yet and will be lost.",
                                 "%d unlocks have not been sent yet and will be lost."));
        pts.push_back("Your login token and everything melonds-nano keeps for this account go: the sets, the pictures, "
                      "the unlocks waiting to sync.");
        pts.push_back("What already reached retroachievements.org stays there, under its own terms.");
        RaCards::DrawNotice(L, "Log out", RaCards::kRed, "Delete all data?", pts, MenuIcon::User, accent, a);
        return;
    }
    if (p.Id == PageConfirm && p.Arg == ConfirmLogout)
    {
        RaCards::DrawNotice(L, "Log out", accent, "Log out of RetroAchievements?",
                            {"Log out: the login token goes; the sets, the pictures and any unlocks still waiting "
                             "stay, and are sent at your next login.",
                             "Log out and delete all data: everything melonds-nano keeps for this account goes."},
                            MenuIcon::User, accent, a);
        return;
    }
    const Row* focus = p.Focus >= 0 && p.Focus < (int)rows.size() ? &rows[p.Focus] : nullptr;
    if (p.Id == PageAchievements && focus && focus->Ref == kAboutRow)
    {
        RaCards::DrawAbout(L, accent, a);
        return;
    }
    if (p.Id == PageAchievements && focus && focus->Ref == kHardcoreRow)
    {
        RaCards::DrawNotice(L, RaHardcorePref ? "Hardcore on" : "Hardcore off", RaCards::kGold,
                            RaHardcorePref ? "Hardcore: A turns it off" : "Hardcore: A turns it on",
                            RaCards::HardcoreRules(!RaHardcorePref, RaNotice), MenuIcon::Lock, accent, a);
        return;
    }
    if (p.Id == PageAchievements && focus && focus->Ref >= 0 && focus->Ref < (int)RaAch.size())
    {
        const RaClient::Achievement& ac = RaAch[focus->Ref];
        std::shared_ptr<const Picture> pic;
        s->Badge(focus->Badge, pic);
        RaCards::DrawAchievement(L, ac, pic, RaGame.SessionMode == RaClient::Mode::Hardcore, accent, a);
        return;
    }
    if (p.Id == PageLeaderboards || p.Id == PageRankings)
    {
        const int at = p.Id == PageRankings ? p.Arg : (focus ? focus->Ref : -1);
        if (at >= 0 && at < (int)RaBoards.size())
        {
            RaCards::DrawLeaderboard(L, RaBoards[at], &RaRank, accent, a, RowTickerT);
            return;
        }
    }
    // the game's summary
    RaCards::Summary sm;
    sm.State = RaStateNow;
    sm.Status = RaStatus;
    sm.User = RaUser;
    sm.Game = RaGame;
    sm.Queue = RaQueue;
    sm.GameTitle = GameName;
    if (!RaGame.BadgeUrl.empty())
        s->Badge(RaGame.BadgeUrl, sm.GamePic);
    if (!RaUser.AvatarUrl.empty())
        s->Badge(RaUser.AvatarUrl, sm.AvatarPic);
    RaCards::DrawSummary(L, sm, accent, a);
}

}
