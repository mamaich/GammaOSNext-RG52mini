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

// RetroAchievements for melonds-nano.
//
// rc_client (rcheevos, the official RetroAchievements library, MIT, used unmodified
// from frameworks/base/cmds/gammaos-nano/rcheevos) owns the achievement runtime, the
// server protocol, hardcore, rich presence and the session. This class wires it into
// the emulator:
//
//   - memory: the RetroAchievements flat DS map. 0x000000..0x3FFFFF is the console's
//     4 MB main RAM (NDS::MainRAM), 0x1000000..0x1003FFF the ARM9's 16 KB data TCM
//     buffer, served whether the game has the TCM switched on or not (so the check of
//     the set's addresses at load never depends on boot timing). Every other address
//     reads 0 bytes, so rc_client marks what uses it unsupported.
//
//   - frames: DoFrame() runs rc_client_do_frame on the emulation thread right after
//     every NDS::RunFrame(), the frames of a fast forward included; never skipped,
//     never two at once. Active() is false (and nothing runs per frame) while RA is
//     off, logged out, or the game has no set to evaluate.
//
//   - threads: a helper thread (SCHED_OTHER, idle I/O) logs in, hashes the ROM, loads
//     the game and takes the server's answers; the HTTP worker runs the device's curl
//     (RaTransport.h). Every rc_client call is made under one lock that the emulation
//     thread takes only while Active(); the frame never waits for the network. While
//     the game is paused (the menu, a slot), the helper calls rc_client_idle about
//     once a second.
//
//   - offline: RaOffline.h. Every good answer to the login, the set and the session
//     start is kept on disk; with no network the session starts from those (always
//     softcore, the UI is told), unlocks earned meanwhile go into a queue on disk
//     (written and synced before rc_client hears "done") and are sent later with the
//     time since the unlock.
//
// Who calls what:
//   main (emulation thread): Start, Stop, Active, DoFrame, SetPaused, the hardcore
//     gates, TakeRestart, GameRestarted, SaveProgress / LoadProgress, TakeFrameCost.
//   the UI (the in-game menu and the gameplay cards, also on the emulation thread):
//     everything under "for the UI". Calls that build lists from rc_client take the
//     lock: call them from the menu (game paused) or between frames, never from
//     another thread while the game runs.
//
// Files: <private root>/ra/ (/data/system/melonds-nano/ra): token (user and token,
// 0600; melonds-nano's own login, not drastic-nano's), cache/, queue/, badges/.
// The password is only ever held in memory, for the one login request.
//
// Settings (real properties, outside the per-game override prefix):
//   persist.gammaos.melonds_nano_ra.enabled              1: run when logged in [1]
//   persist.gammaos.melonds_nano_ra.hardcore             [unset: follows the server's verdict on this
//                                                         client, see Approval(): hardcore once validated]
//   persist.gammaos.melonds_nano_ra.progress_popups      [1]
//   persist.gammaos.melonds_nano_ra.challenge_indicators [1]
//   persist.gammaos.melonds_nano_ra.lb_trackers          [1]
//   persist.gammaos.melonds_nano_ra.unlock_sound         [1]
//
// Test hooks (sys.gammaos.melonds_nano., read on the helper thread twice a second, cleared
// after use; a value set before the run started is no request, except ra_login and
// ra_test_net):
//   ra_test_unlock=1      an unlock card for the first locked achievement (nothing is sent)
//   ra_test_indicator=1|0 a challenge badge and a "23/50" progress pill on / off
//   ra_test_hardcore=1|0  hardcore on (the game restarts) / off, as the menu does
//   ra_login=user:pass    a login as the menu does it (volatile, cleared at once)
//   ra_test_net=0|1       0: every request fails as if the network were down
//   ra_test_sync=1        SyncNow()
//   ra_test_logout=1|2    Logout() / Logout(LogoutKind::DeleteAll)
//   ra_test_rank=<id>     FetchRankings(id)
//   ra_test_dump=1        the session, the list, the leaderboards, the queue on stderr
//   ra_test_softcore=1|<reason>  SwitchToSoftcore (what the menu does before a load in hardcore)
//   ra_test_requeue=<id>  an achievement of the loaded game that the account ALREADY has
//                         (softcore) goes into the offline queue again and the queue is sent:
//                         the replay meets the real server with no new credit possible
// While the hardcore gates hold, ra_test_unlock, ra_test_indicator, ra_test_hardcore,
// ra_test_rank and ra_test_requeue do nothing (and say so); logout, sync, dump, net, login
// and softcore (it only lowers the mode, which RA allows) still work. In
// main, the load_state hook does nothing in hardcore. A session started with a developer switch that changes
// the emulation's timing or reads its memory for a user (RaClient.cpp, kDeveloperSwitches)
// runs softcore.
// and for runs from a shell only (environment, never set by the service):
//   MELONDS_NANO_RA=0         RA off for this run (A/B)
//   MELONDS_NANO_RA=1         RA on in a plain command-line run too (tests, benches)
//   MELONDS_NANO_RA_FAKE=1    a local fake server with a synthetic set (the GammaOS
//                             test ROM, ratest), nothing goes to the network; its
//                             login, cache and queue live apart in <private root>/ra-fake
//   MELONDS_NANO_RA_HOST=h    another server host (a bogus one tests the offline start)
//   MELONDS_NANO_RA_LOG=1     every card event on stderr

#ifndef MELONDS_NANO_RACLIENT_H
#define MELONDS_NANO_RACLIENT_H

#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace melonDS { class NDS; }

namespace MelonNano
{

struct Picture;     // StateSlots.h: RGBA8, rows top to bottom

class RaClient
{
public:
    RaClient();
    ~RaClient();
    RaClient(const RaClient&) = delete;
    RaClient& operator=(const RaClient&) = delete;

    // ======================= for the UI =======================

    // where the session stands
    enum class State : uint8_t
    {
        Off,            // the On/Off row is off (the login is kept)
        LoggedOut,      // no melonds-nano login: the "Log in" row
        LoggingIn,      // a login or the game's load is on its way ("Signing in...")
        Online,         // logged in, the server answers
        Offline,        // logged in from the cache: offline softcore, unlocks queued
        Error,          // logged in, but this game has no set to run (StatusText says why)
    };
    State GetState() const;
    // one line for the status row and the summary card: "Signing in...", "Offline: 3
    // unlocks waiting", "Connect once to download this game's achievements", "This game
    // has no achievements", the server's error...; "" when there is nothing to say
    std::string StatusText() const;

    enum class Mode : uint8_t
    {
        None,               // no set loaded
        Hardcore,
        Softcore,
        OfflineSoftcore,    // started from the cache, or the network went away in softcore
    };

    struct UserInfo
    {
        bool LoggedIn = false;
        std::string Name;           // the account the token belongs to
        std::string DisplayName;
        uint32_t Points = 0;        // hardcore points
        uint32_t SoftcorePoints = 0;
        std::string AvatarUrl;      // for Badge()
    };
    UserInfo User() const;

    struct GameInfo
    {
        bool Loaded = false;        // a set is loaded and evaluated
        uint32_t Id = 0;
        std::string Title;
        std::string BadgeUrl;       // the game's icon, for Badge()
        std::string Hash;           // the ROM's RetroAchievements hash ("" before it is known)
        uint32_t NumAchievements = 0;   // core achievements
        uint32_t NumUnlocked = 0;       // in the current mode
        uint32_t NumUnsupported = 0;
        uint32_t NumUnofficial = 0;
        uint32_t Points = 0;            // of the core achievements
        uint32_t PointsUnlocked = 0;
        uint32_t NumLeaderboards = 0;
        bool HasRichPresence = false;
        Mode SessionMode = Mode::None;
        int64_t BeatenTime = 0;         // unix seconds, 0 not yet
        int64_t CompletedTime = 0;
        // (added for mnracore_2) why this session is not hardcore although hardcore is the
        // setting: "The game resumed where it was left", "A saved state was loaded", "No
        // connection: hardcore needs the server", "A developer switch is set (MELONDS_...)";
        // "" when it runs in hardcore or hardcore is off in the settings
        std::string ModeReason;
        // (added for mnracore_2) the loaded set has the server's "Warning: Unknown Emulator"
        // entry: RetroAchievements does not know this client's user agent yet
        bool ServerWarnsUnknownClient = false;
    };
    GameInfo Game() const;

    // ---- achievements ----
    // the list's groups, in the order the page shows them
    enum class Group : uint8_t
    {
        WaitingToSync,      // unlocked offline, in the queue (or rc_client still sending)
        ActiveChallenge,
        AlmostThere,
        Locked,
        Unlocked,
        Unsupported,
        Unofficial,
        Count
    };
    static const char* GroupName(Group g);  // "Waiting to sync", "Active challenges", ...

    struct Achievement
    {
        uint32_t Id = 0;
        std::string Title, Description;
        uint32_t Points = 0;
        std::string BadgeUrl;           // colour badge
        std::string BadgeLockedUrl;     // grey badge
        Group In = Group::Locked;
        bool Unlocked = false;          // in the current mode (a queued one counts)
        bool RecentlyUnlocked = false;  // this session
        bool Queued = false;            // earned offline, waiting in the queue
        std::string Measured;           // "23/50", "" when not measured
        float MeasuredPercent = 0;      // 0..100
        int64_t UnlockTime = 0;         // unix seconds, 0 locked
        float Rarity = 0;               // % of players (softcore), 0 unknown
        float RarityHardcore = 0;
        uint8_t Type = 0;               // 0 standard, 1 missable, 2 progression, 3 win condition
    };
    // the whole set, grouped (Group order, rc_client's order inside a group); built
    // from rc_client under the lock (a few hundred microseconds): call it when the page
    // opens and when Generation() moved, not per frame
    std::vector<Achievement> Achievements();

    // ---- leaderboards ----
    struct Leaderboard
    {
        uint32_t Id = 0;
        std::string Title, Description;
        std::string Tracker;            // the live value while an attempt runs, else ""
        bool Tracking = false;          // an attempt is running
        bool Unsupported = false;
        uint8_t Format = 0;             // 0 time, 1 score, 2 value
        bool LowerIsBetter = false;
    };
    std::vector<Leaderboard> Leaderboards();    // like Achievements(): from the menu

    struct Ranking
    {
        uint32_t Rank = 0;
        std::string User;
        std::string Score;              // formatted as the leaderboard says
        bool Self = false;              // the logged in user
    };
    struct Rankings
    {
        uint32_t LeaderboardId = 0;     // 0: none asked for yet
        bool Loading = false;
        bool Failed = false;
        std::string Error;
        uint32_t Total = 0;             // entries the leaderboard has
        std::vector<Ranking> Entries;
    };
    // asks the server (async); GetRankings() has them once Loading is false
    void FetchRankings(uint32_t leaderboardId, uint32_t first = 1, uint32_t count = 25);
    Rankings GetRankings() const;

    // ---- the offline queue ----
    struct Refusal
    {
        uint32_t AchievementId = 0;
        uint32_t GameId = 0;
        std::string Title;
        std::string Reason;             // the server's words, "the achievement changed since", ...
        int64_t UnlockTime = 0;         // unix seconds
    };
    struct QueueInfo
    {
        int Waiting = 0;                // unlocks not sent yet (all games of this user)
        int WaitingThisGame = 0;
        int Held = 0;                   // held back: their achievement changed since the unlock
        bool Syncing = false;
        int64_t LastSyncTime = 0;       // unix seconds of the last sync that reached the server, 0 never
        int LastSent = 0;               // of that sync
        int LastRefused = 0;
        std::vector<Refusal> Refusals;  // what the server refused, newest first (kept until log out)
        bool Damaged = false;           // the queue file failed its check and was set aside (never deleted)
        int HardcoreUnsent = 0;         // hardcore unlocks rc_client is still trying to send
    };
    QueueInfo Queue() const;

    // ---- requests ----
    // a login with the password (held in memory for that one request only); the answer
    // comes as LoginOk / LoginFailed
    void Login(const std::string& user, const std::string& password);
    // the token goes, the game is unloaded (that user's queue stays on disk)
    void Logout();
    // (added for mnracore_2) the account row's two choices. KeepUnsynced (= Logout()): the
    // token and the cached login answer go; the public set data, the pictures and that
    // user's unsynced unlocks stay (sent at that user's next login). DeleteAll: everything
    // of that user under ra/ goes too (cached sets, the queue with its refusals and any
    // unsynced unlocks, the avatar; the pictures when no other user is left). Before
    // DeleteAll the UI says how many unlocks would be lost (Queue().Waiting).
    enum class LogoutKind : uint8_t { KeepUnsynced, DeleteAll };
    void Logout(LogoutKind kind);
    // the On/Off row: off unloads the game and stops every frame's work (the login stays)
    void SetEnabled(bool on);
    bool Enabled() const;
    // Hardcore. Turning it on restarts the game: the menu asks first ("Restart the game
    // in hardcore?"), then calls SetHardcore(true) and gets NeedsRestart; it returns
    // IngameMenu::Request::RestartGame and the core turns hardcore on as the game starts
    // over (rc_client_reset). Turning it off is Live. None: nothing changed.
    enum class HardcoreChange : uint8_t { None, Live, NeedsRestart };
    HardcoreChange SetHardcore(bool on);
    bool HardcorePreference() const;    // the setting
    bool HardcoreActive() const;        // this session runs in hardcore now
    // (added for mnracore_2) Hardcore to softcore for this session only, live (RA allows that
    // mid-session; the setting stays on, the next session starts in hardcore again). The menu
    // calls it when the player confirms "Switch to softcore and load this state?" and then
    // returns Request::LoadState; main calls it before a resumed state loads at launch.
    // reason: shown with the mode (Event::Reason, GameInfo::ModeReason). True when the
    // session was, or was about to be, hardcore. The way back is SetHardcore(true): a restart.
    bool SwitchToSoftcore(const std::string& reason);
    // (added for mnracore_2) the User-Agent this build sends ("GammaOS-MelonDSNano/<version>
    // (Android <release>) rcheevos/<version>"), for the menu's about line and the tests
    std::string UserAgent() const;
    // (added for mnracore_2) Approval().Is == NotValidated: the server counts hardcore unlocks
    // as softcore for this client. Where hardcore is offered or shown, the UI says so with the
    // server's own words (Approval().Title / Description)
    bool HardcoreCountsAsSoftcore() const;

    // (added for mnracore_2) what the server says about this client (its user agent), read from
    // every online answer to a game's set: for a client it does not recognise, the server puts a
    // "warning" entry into the set (id 101000001 and up; today "Warning: Unknown Emulator",
    // "Hardcore unlocks cannot be earned using this emulator."). That entry is never listed,
    // counted or carded as an achievement. The last online verdict is kept on disk (ra/approval),
    // so the login card and offline sessions show it; it changes the moment the server's answer
    // does, with no release. An unset hardcore setting follows it (hardcore once validated, from
    // the next game start); a choice the player made is never changed.
    struct ClientApproval
    {
        enum class Verdict : uint8_t { Unknown, NotValidated, Validated };
        Verdict Is = Verdict::Unknown;      // Unknown: no online answer to a set seen yet
        std::string Title, Description;     // the server's warning entry (NotValidated)
        int64_t Time = 0;                   // unix seconds of the answer it came from
        // (added for mnracore_2) the set answer's own top-level "Warning" text, shown as the
        // server words it ("" when it sends none)
        std::string Message;
    };
    ClientApproval Approval() const;
    // sends the queue now (and the hardcore unlocks rc_client still holds); the
    // result comes as a SyncResult event
    void SyncNow();

    // the popup settings (persist.gammaos.melonds_nano_ra.*)
    struct Prefs
    {
        bool ProgressPopups = true;
        bool ChallengeIndicators = true;
        bool LeaderboardTrackers = true;
        bool UnlockSound = true;
    };
    Prefs GetPrefs() const;
    void SetPrefs(const Prefs& p);

    // moves whenever something the pages show changed (login, game load, an unlock,
    // the queue, the rankings; not a badge decoded, see Badge()): compare with the
    // value seen last
    uint32_t Generation() const { return Gen.load(std::memory_order_acquire); }

    // ---- events for the cards (emulation thread) ----
    struct Event
    {
        enum Kind : uint8_t
        {
            LoginOk,            // Title = display name, Points = hardcore points, BadgeUrl = avatar;
                                // Success: a login the user just typed (the welcome card), else
                                // the stored login at the start
            LoginFailed,        // Text = why
            GameStart,          // Title, BadgeUrl = game icon, Unlocked of Total achievements,
                                // Points = the points unlocked, Value = the set's points (text),
                                // SessionMode; Text: "This game has no achievements" (Total 0) or
                                // the offline note ("No connection: offline softcore")
            Unlock,             // Id, Title, Text = description, Points, BadgeUrl; Success: hardcore
            Mastery,            // Title = game, BadgeUrl = game icon, Points = the set's points,
                                // Text "Mastered" (hardcore) or "Completed"
            ProgressShow,       // Id, Title, Value "23/50", Percent, BadgeUrl
            ProgressUpdate,     // same
            ProgressHide,
            ChallengeShow,      // Id, BadgeUrl, Title
            ChallengeHide,      // Id; Success: it ended in its unlock (a tick), else a cross
            LeaderboardStarted, // Id, Title
            LeaderboardFailed,  // Id, Title
            LeaderboardSubmitted, // Id, Title, Value = the score sent
            LeaderboardResult,  // Id, Title, Value = submitted, Best = the player's best,
                                // Rank of Total (the server's answer to a submission)
            TrackerShow,        // Id (tracker), Value
            TrackerUpdate,      // Id, Value
            TrackerHide,        // Id
            Offline,            // Text: why ("No connection, offline softcore")
            Reconnected,        // the server answers again (the queue goes next)
            ServerError,        // Text
            SyncResult,         // Sent, Refused, Left; Success: nothing refused or left
            HardcoreChanged,    // Success = on now
            LoggedOut,
            // (added for mnracore_2) the server's verdict on this client changed (Approval()):
            // Success = validated now; Title / Text = its warning entry's words when not validated
            ApprovalChanged,
        };
        Kind What = LoginOk;
        uint32_t Id = 0;
        uint32_t Points = 0;
        std::string Title, Text, BadgeUrl, Value, Best;
        float Percent = 0;
        uint32_t Rank = 0, Total = 0, Unlocked = 0;
        Mode SessionMode = Mode::None;
        bool Success = false;
        int Sent = 0, Refused = 0, Left = 0;
        // (added for mnracore_2)
        // GameStart, HardcoreChanged: why the session runs softcore although hardcore is the
        // setting (GameInfo::ModeReason), "" otherwise. The game start card shows it under
        // the mode chip ("Softcore: the game resumed where it was left")
        std::string Reason;
        // Mastery: the player's display name and the time played this session (seconds),
        // which RA asks the mastery card to show
        std::string User;
        uint32_t PlaySeconds = 0;
    };
    // how many wait (one atomic load: the gameplay layer tests it every frame)
    uint32_t PendingEvents() const { return EventCount.load(std::memory_order_acquire); }
    // the oldest one; false when none
    bool TakeEvent(Event& out);

    // ---- images: badges, the avatar, the game icon ----
    // By URL. True with the decoded picture when it is ready (memory, then the disk cache
    // badges/, then the network, decoded on the helper thread); false while it loads or
    // when it cannot be had. Ask again while drawing (the menu, every frame): Generation()
    // does not move for a picture. Never blocks.
    bool Badge(const std::string& url, std::shared_ptr<const Picture>& out);

    // ======================= for main =======================

    struct StartArgs
    {
        melonDS::NDS* Nds = nullptr;
        std::string RomPath;            // the game as launched (hashed from the file: a .zip/.7z by its unpacked copy)
        bool Allowed = true;            // false: a plain command-line run (benches) runs no RA
        bool StateLoadedAtLaunch = false;   // --load-state / the resume slot: softcore this session
        std::string SoftcoreReason;         // (added for mnracore_2) the words for it, "" = a default
        // (added for mnracore_2) a developer command-line option that changes the speed or the
        // timing (--free-run, --validation): the session is softcore, the option named
        std::string DeveloperOption;
    };
    // once the console runs the game (after its first Reset/Start and any launch state)
    void Start(const StartArgs& args);
    // at exit, before the console goes: threads joined, a running curl killed
    void Stop();

    // evaluated this frame: one relaxed load
    bool Active() const { return Running.load(std::memory_order_relaxed); }
    // right after NDS::RunFrame() (both call sites), when Active()
    void DoFrame();
    // the game stands still (the menu in softcore, slots, sleep; in hardcore the menu
    // runs the game on and never calls this): the helper idles rc_client once a second
    void SetPaused(bool paused);

    // hardcore restrictions in force: this session is hardcore, or will be once the
    // login and the load finish. While true: no state loads (menu, hooks, launch
    // resume), no cheats, no speed below 100 %; fast forward stays allowed.
    bool HardcoreGates() const { return Gates.load(std::memory_order_relaxed); }
    // a hardcore enable (menu or hook) wants the game to start over: true once
    bool TakeRestart() { return RestartWanted.exchange(false, std::memory_order_acq_rel); }
    // main restarted the game (any restart): rc_client starts over with it
    void GameRestarted();

    // savestates: the progress (hit counts) taken with a state, between frames.
    // False (and nothing in out) when no set is loaded
    bool SaveProgress(std::vector<uint8_t>& out);
    // after a state was loaded: its progress, or nullptr / 0 when the state has none
    // (every achievement starts over)
    void LoadProgress(const uint8_t* data, size_t len);

    // the time rc_client_do_frame took on the emulation thread since the last call
    struct FrameCost
    {
        uint64_t Frames = 0;
        double AvgUs = 0, MaxUs = 0;
    };
    FrameCost TakeFrameCost();

private:
    struct Impl;
    std::unique_ptr<Impl> I;

    std::atomic<bool> Running {false};
    std::atomic<bool> Gates {false};
    std::atomic<bool> RestartWanted {false};
    std::atomic<uint32_t> EventCount {0};
    std::atomic<uint32_t> Gen {0};
    friend struct Impl;
};

}

#endif // MELONDS_NANO_RACLIENT_H
