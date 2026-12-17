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

#include "RaClient.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include <rc_api_runtime.h>
#include <rc_api_user.h>
#include <rc_client.h>
#include <rc_consoles.h>
#include <rc_hash.h>

#include "NDS.h"
#include "MenuLang.h"
#include "NanoProps.h"
#include "RaOffline.h"
#include "RaTransport.h"
#include "RomArchive.h"
#include "Settings.h"
#include "StateSlots.h"
#include "UserDirs.h"

namespace MelonNano
{

namespace
{

// settings (real properties, not under the per-game override prefix)
constexpr const char* kPropEnabled = "persist.gammaos.melonds_nano_ra.enabled";
constexpr const char* kPropHardcore = "persist.gammaos.melonds_nano_ra.hardcore";
constexpr const char* kPropProgress = "persist.gammaos.melonds_nano_ra.progress_popups";
constexpr const char* kPropChallenge = "persist.gammaos.melonds_nano_ra.challenge_indicators";
constexpr const char* kPropTrackers = "persist.gammaos.melonds_nano_ra.lb_trackers";
constexpr const char* kPropSound = "persist.gammaos.melonds_nano_ra.unlock_sound";

// the RetroAchievements flat DS map (a DSi's: its 16 MB of main RAM in the same place,
// RC_CONSOLE_NINTENDO_DSI's regions, the DTCM after it in both)
constexpr uint32_t kMainRamSize = 0x400000;
constexpr uint32_t kDsiMainRamSize = 0x1000000;
constexpr uint32_t kDtcmStart = 0x1000000;
constexpr uint32_t kDtcmSize = 0x4000;

// rc_client's pseudo achievement for an emulator the server does not know yet
constexpr uint32_t kWarningId = 101000001;

constexpr size_t kMaxEvents = 128;
constexpr size_t kMaxBadges = 96;

// The version in the User-Agent: one number for melonds-nano, set in
// frontend/CMakeLists.txt (MELONDS_NANO_VERSION), numeric, raised for every
// release build (RetroAchievements tells clients apart by it)
#ifndef MELONDS_NANO_VERSION_STRING
#error "MELONDS_NANO_VERSION_STRING comes from frontend/CMakeLists.txt"
#endif
constexpr const char* kProduct = "GammaOS-MelonDSNano";


// Developer switches (environment, shell runs only: the service starts melonds-nano with
// none) that change the emulation's timing away from what ships, or read the console's
// memory out for a user. A session started with one of them runs softcore, whatever the
// setting says. Everything else of melonds-nano's MELONDS_* switches only changes the
// pacing, the renderer, the sound output or the logs (see RETROACHIEVEMENTS.md).
// Every name that starts with one of these: the coarse timing mode (games run ahead), the
// display capture hold, the renderer's capture routes (what a capture writes to video memory),
// the JIT's test modes
const char* const kDeveloperSwitchFamilies[] = {
    "MELONDS_COARSE", "MELONDS_CAPHOLD", "MELONDS_VK_CAP", "MELONDS_JIT_",
};
// and these: event batching other than what ships, the memory hash, a scripted pause
const char* const kDeveloperSwitches[] = {
    "MELONDS_CARD_BATCH", "MELONDS_SPU_BATCH", "MELONDS_SPU_CHANMAJOR", "MELONDS_DMA_BATCH", "MELONDS_DMA_SPAN",
    "MELONDS_FASTMEM", "MELONDS_VK_SKIPSCENES", "MELONDS_VK_PLAINCAP",
    "MELONDS_NANO_STATEHASH", "MELONDS_NANO_MENU_TEST",
    "MELONDS_NANO_UNCAPPED",    // frames back to back with no pacing: a speed change that is not fast forward
};

// the first developer switch set in this process ("" none)
std::string DeveloperSwitchSet()
{
    for (const char* name : kDeveloperSwitches)
        if (getenv(name))
            return name;
    for (char** e = environ; e && *e; e++)
        for (const char* family : kDeveloperSwitchFamilies)
            if (!strncmp(*e, family, strlen(family)))
                return std::string(*e, strcspn(*e, "="));
    return "";
}

int64_t NowMs()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int64_t NowUsec()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

std::string Str(const char* s) { return s ? s : ""; }

bool SameUser(const std::string& a, const std::string& b)
{
    return a.size() == b.size() && strncasecmp(a.c_str(), b.c_str(), a.size()) == 0;
}

// a helper thread: normal scheduling (threads made by the emulation thread inherit its
// real time level), the lowest I/O priority, a name
void HelperThreadSetup(const char* name)
{
    pthread_setname_np(pthread_self(), name);
    sched_param sp {};
    sched_setscheduler(0, SCHED_OTHER, &sp);
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
    // IOPRIO_CLASS_IDLE: the ROM's pages and the saves go first
    syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS */, 0, (3 << 13) | 0);
}

// the answer says it worked
bool Succeeded(const std::string& body)
{
    return body.find("\"Success\":true") != std::string::npos;
}

// where a picture lives in badges/: its path on the media host, else an MD5 of the URL
std::string BadgeFile(const std::string& url)
{
    const char* host = "retroachievements.org/";
    const size_t at = url.find(host);
    std::string name = at == std::string::npos ? RaMd5Hex(url) + ".png" : url.substr(at + strlen(host));
    for (char& c : name)
        if (c == '/' || c == '?' || c == '&' || c == '=')
            c = '_';
    return RaSafeName(name.substr(0, name.rfind('.'))) + (name.rfind('.') == std::string::npos ? ".png" : name.substr(name.rfind('.')));
}

}

// ---------------------------------------------------------------------------

struct RaClient::Impl
{
    explicit Impl(RaClient& owner) : O(owner) {}
    RaClient& O;

    // ---- rc_client: every call under Lock. rc_client's callbacks (memory, server
    // calls, events, login and load results) run inside such a call, so they never
    // take Lock themselves ----
    std::mutex Lock;
    rc_client_t* Client = nullptr;
    bool InFrame = false;               // inside do_frame on the emulation thread
    bool InRestart = false;             // GameRestarted's own reset
    std::vector<Event> FrameEvents;     // raised inside do_frame, published after it

    const uint8_t* Ram = nullptr;
    const uint8_t* Dtcm = nullptr;
    std::string RomPath;
    uint32_t ConsoleId = RC_CONSOLE_NINTENDO_DS;    // RC_CONSOLE_NINTENDO_DSI on a DSi

    // ---- what the UI reads, under DataLock ----
    mutable std::mutex DataLock;
    State St = State::LoggedOut;
    std::string Status;
    UserInfo UserCopy;
    GameInfo GameCopy;
    Rankings RankCopy;
    QueueInfo QueueCopy;
    std::set<uint32_t> QueuedIds;       // this game's achievements waiting in the queue
    std::string UserName, Token;        // the session's login
    std::string Hash;                   // the ROM's RA hash
    uint32_t GameId = 0;
    std::string ModeReason;             // why softcore although hardcore is the setting
    ClientApproval ApprovalCopy;        // the server's last verdict on this client
    bool HardcoreExplicit = false;      // the player chose (the property is set); else the verdict decides
    std::string DevSwitch;              // a developer switch is set (hardcore cannot come on)
    std::string UserAgentLine;          // what goes to the server

    // ---- flags ----
    std::atomic<bool> Started {false};
    std::atomic<bool> Stopping {false};
    std::atomic<bool> Paused {false};
    std::atomic<bool> Enabled {true};
    std::atomic<bool> HardcorePref {false};
    std::atomic<bool> HardcoreNow {false};      // this session evaluates in hardcore
    std::atomic<bool> PendingHardcore {false};  // turned on: applied at the restart
    std::atomic<bool> ForcedSoftcore {false};   // this session is softcore (a state loaded, a switch, the player)
    std::atomic<bool> VerdictDrop {false};      // hardcore by default, dropped at the load: the server does not validate this client
    std::atomic<bool> Offline {false};          // the server could not be reached
    std::atomic<bool> StartedOffline {false};   // the login came from the cache
    std::atomic<bool> LoggedIn {false};
    std::atomic<bool> Loading {false};          // login or load on its way
    std::atomic<bool> GameLoaded {false};
    bool LoadInFlight = false, LoginInFlight = false;   // under Lock
    bool UiLogin = false;                               // under Lock
    bool MirrorsDirty = false;                          // under Lock: an event outside a frame changed them
    bool QueueDirty = false;                            // under Lock: the helper refreshes the queue view after it

    bool NoCacheForGame = false;                        // under DataLock: offline, never loaded online
    int64_t RetryLoginAt = 0, RetryLoadAt = 0;          // helper thread
    std::vector<uint8_t> PendingProgress;               // a launch state's progress, under Lock
    bool HavePendingProgress = false;

    // ---- events ----
    std::mutex EventLock;
    std::deque<Event> Events;
    std::set<std::string> ServerErrorsTold;

    // ---- the helper thread: rc_client's answers, requests, retries, idle, hooks ----
    std::thread Helper;
    std::mutex WakeLock;
    std::condition_variable Wake;
    struct Request
    {
        enum Kind { Login, Logout, Enable, Disable, HardcoreOff, Rankings };
        Kind What;
        std::string A, B;
        uint32_t Id = 0, First = 1, Count = 25;
        bool DeleteAll = false;
    };
    std::deque<Request> Requests;
    struct Done
    {
        rc_client_server_callback_t Cb = nullptr;
        void* Data = nullptr;
        int Status = 0;
        std::string Body;
        uint32_t SynthAward = 0;    // build a success answer for this award under the lock
    };
    std::deque<Done> Dones;

    // ---- the API worker: rc_client's requests, the offline answers, the sync ----
    std::thread ApiThread;
    std::mutex ApiLock;
    std::condition_variable ApiWake;
    struct ApiJob
    {
        enum Kind { Rc, Sync, Requeue };
        Kind What = Rc;
        RaHttpRequest Req;
        rc_client_server_callback_t Cb = nullptr;
        void* Data = nullptr;
        bool Explicit = false;      // a sync the user asked for
        uint32_t AchievementId = 0; // Requeue (test only): an unlock the account already has
    };
    std::deque<ApiJob> ApiJobs;
    std::set<std::string> FreshSets;                            // API worker only
    std::map<std::string, std::map<uint32_t, RaOffline::Definition>> Defs;   // API worker only
    std::mutex HcLock;
    std::map<uint32_t, int64_t> HcPending;      // hardcore unlocks rc_client still sends: id -> unix time
    bool AuthToldInSync = false;                // API worker only

    // ---- pictures ----
    std::thread ImgThread;
    std::mutex ImgLock;
    std::condition_variable ImgWake;
    struct ImgJob
    {
        std::vector<std::string> Urls;
        bool Decode = false;        // one picture for the UI, else a prefetch into the disk cache
    };
    std::deque<ImgJob> ImgJobs;
    struct BadgeSlot
    {
        std::shared_ptr<const Picture> Pic;
        bool Asked = false, Failed = false;
        uint64_t Used = 0;
    };
    std::mutex BadgeLock;
    std::map<std::string, BadgeSlot> Badges;
    uint64_t BadgeClock = 0;

    // ---- the frame cost, emulation thread only ----
    uint64_t CostN = 0;
    double CostSum = 0, CostMax = 0;
    int64_t GameStartMs = 0;            // the set began to run (the mastery card's play time)
    std::atomic<uint32_t> IdleWhilePaused {0};  // rc_client_idle calls of the current pause

    RaTransport Net;
    RaOffline Disk;
    std::string Host;
    bool TestLog = false;       // MELONDS_NANO_RA_LOG=1: every event on stderr
    bool TestRom = false;       // the fake server's runs (the GammaOS test ROM): its frame counter goes with each event

    // ---- test hooks ----
    struct Hook
    {
        const char* Name;
        const prop_info* Info = nullptr;
        uint32_t Serial = 0;
        bool Seen = false;          // read once: a later change is a request
        bool MadeLater = false;     // did not exist at the first look: its first value is a request
    };
    Hook Hooks[11] = {{"ra_test_unlock"}, {"ra_test_indicator"}, {"ra_test_hardcore"}, {"ra_login"},
                      {"ra_test_net"}, {"ra_test_sync"}, {"ra_test_dump"}, {"ra_test_logout"}, {"ra_test_rank"},
                      {"ra_test_softcore"}, {"ra_test_requeue"}};
    int64_t HookScanAt = 0;
    bool HooksLooked = false;

    // ======== rc_client callbacks ========

    static Impl* From(const rc_client_t* c) { return static_cast<Impl*>(rc_client_get_userdata(c)); }

    // Called for every memory reference of the set on every frame (a few thousand times
    // in a large set): kept to a bounds check and a load of the size asked for. One
    // client per process, so the memory comes from a plain pointer, not the userdata
    static const uint8_t* s_Ram;
    static const uint8_t* s_Dtcm;
    static uint32_t s_RamSize;      // kMainRamSize on a DS, kDsiMainRamSize on a DSi
    static inline uint32_t CopyOut(const uint8_t* p, uint8_t* buf, uint32_t n)
    {
        switch (n)
        {
            case 1: buf[0] = p[0]; return 1;
            case 2: memcpy(buf, p, 2); return 2;
            case 4: memcpy(buf, p, 4); return 4;
            default: memcpy(buf, p, n); return n;
        }
    }
    static uint32_t ReadMemory(uint32_t a, uint8_t* buf, uint32_t n, rc_client_t*)
    {
        if (a < s_RamSize)
        {
            if (n > s_RamSize - a || !s_Ram)
                return 0;
            return CopyOut(s_Ram + a, buf, n);
        }
        const uint32_t off = a - kDtcmStart;
        if (off < kDtcmSize)
        {
            if (n > kDtcmSize - off || !s_Dtcm)
                return 0;
            return CopyOut(s_Dtcm + off, buf, n);
        }
        return 0;
    }

    static void ServerCall(const rc_api_request_t* req, rc_client_server_callback_t cb, void* data, rc_client_t* c)
    {
        Impl* m = From(c);
        ApiJob j;
        j.Req.Url = Str(req->url);
        j.Req.Post = Str(req->post_data);
        j.Req.ContentType = Str(req->content_type);
        j.Cb = cb;
        j.Data = data;
        m->QueueApi(std::move(j), false);
    }

    static void LogMessage(const char* msg, const rc_client_t*)
    {
        fprintf(stderr, "ra: rc_client: %s\n", msg ? msg : "");
    }

    static void EventHandler(const rc_client_event_t* e, rc_client_t* c) { From(c)->OnEvent(e); }
    static void LoginDone(int result, const char* err, rc_client_t* c, void*) { From(c)->OnLogin(result, err); }
    static void LoadDone(int result, const char* err, rc_client_t* c, void*) { From(c)->OnLoad(result, err); }
    static void RankingsDone(int result, const char* err, rc_client_leaderboard_entry_list_t* list, rc_client_t* c,
                             void* ud)
    {
        From(c)->OnRankings(result, err, list, (uint32_t)(uintptr_t)ud);
    }

    // ======== small helpers ========

    void Bump() { O.Gen.fetch_add(1, std::memory_order_acq_rel); }

    void Push(const Event& e)
    {
        if (TestLog)
        {
            // the test ROM counts its frames in main RAM at 0x02200000; any other game keeps its
            // own data there, so the counter is printed for the fake server's runs only
            char frame[40] = "";
            uint32_t romFrame = 0;
            if (TestRom && Ram)
            {
                memcpy(&romFrame, Ram + 0x200000, 4);
                snprintf(frame, sizeof(frame), " (test ROM frame %u)", romFrame);
            }
            fprintf(stderr, "ra event: %d id %u \"%s\" value \"%s\" best \"%s\" rank %u/%u success %d mode %d sent %d refused %d left %d "
                            "text \"%s\" reason \"%s\"%s\n", (int)e.What, e.Id, e.Title.c_str(), e.Value.c_str(), e.Best.c_str(),
                    e.Rank, e.Total, e.Success ? 1 : 0, (int)e.SessionMode, e.Sent, e.Refused, e.Left, e.Text.c_str(),
                    e.Reason.c_str(), frame);
        }
        {
            std::lock_guard<std::mutex> lock(EventLock);
            if (Events.size() >= kMaxEvents)
                Events.pop_front();
            Events.push_back(e);
            O.EventCount.store((uint32_t)Events.size(), std::memory_order_release);
        }
    }

    void SetState(State s, const std::string& status)
    {
        {
            std::lock_guard<std::mutex> lock(DataLock);
            St = s;
            Status = status;
        }
        Bump();
    }

    Mode CurrentMode() const
    {
        if (!GameLoaded.load())
            return Mode::None;
        if (HardcoreNow.load())
            return Mode::Hardcore;
        return Offline.load() || StartedOffline.load() ? Mode::OfflineSoftcore : Mode::Softcore;
    }

    void WakeHelper() { Wake.notify_all(); }

    void QueueApi(ApiJob&& j, bool front)
    {
        {
            std::lock_guard<std::mutex> lock(ApiLock);
            if (front)
                ApiJobs.push_front(std::move(j));
            else
                ApiJobs.push_back(std::move(j));
        }
        ApiWake.notify_one();
    }

    void PushDone(Done&& d)
    {
        {
            std::lock_guard<std::mutex> lock(WakeLock);
            Dones.push_back(std::move(d));
        }
        WakeHelper();
    }

    void PushRequest(Request&& r)
    {
        {
            std::lock_guard<std::mutex> lock(WakeLock);
            Requests.push_back(std::move(r));
        }
        WakeHelper();
    }

    std::string SessionUser()
    {
        std::lock_guard<std::mutex> lock(DataLock);
        return UserName;
    }

    // the gates: hardcore now, or on its way (logged in or logging in, hardcore wanted, no
    // state loaded at launch, not offline)
    void UpdateGates()
    {
        bool g;
        if (!Enabled.load() || !LoggedInOrLogging())
            g = false;
        else if (GameLoaded.load())
            g = HardcoreNow.load() || PendingHardcore.load();
        else
            g = (HardcorePref.load() && !ForcedSoftcore.load() && !StartedOffline.load()) || PendingHardcore.load();
        O.Gates.store(g, std::memory_order_relaxed);
    }
    bool LoggedInOrLogging() const { return LoggedIn.load() || Loading.load(); }
    // a softcore session says why while hardcore is the setting, or after the verdict's drop
    bool ReasonShown() const { return HardcorePref.load() || VerdictDrop.load(); }

    // ======== state mirrors (under Lock) ========

    void RefreshMirrors()
    {
        const rc_client_user_t* u = Client ? rc_client_get_user_info(Client) : nullptr;
        const rc_client_game_t* g = Client ? rc_client_get_game_info(Client) : nullptr;
        const bool loaded = Client && rc_client_is_game_loaded(Client) && g && g->id != 0;
        rc_client_user_game_summary_t s {};
        if (loaded)
            rc_client_get_user_game_summary(Client, &s);
        const bool processing = loaded && rc_client_is_processing_required(Client);
        const bool hard = loaded && processing && rc_client_get_hardcore_enabled(Client);
        HardcoreNow.store(hard);
        GameLoaded.store(loaded);
        {
            std::lock_guard<std::mutex> lock(DataLock);
            UserCopy = UserInfo {};
            if (u)
            {
                UserCopy.LoggedIn = true;
                UserCopy.Name = Str(u->username);
                UserCopy.DisplayName = Str(u->display_name);
                UserCopy.Points = u->score;
                UserCopy.SoftcorePoints = u->score_softcore;
                UserCopy.AvatarUrl = Str(u->avatar_url);
            }
            const uint32_t boards = GameCopy.NumLeaderboards;
            GameCopy = GameInfo {};
            GameCopy.Hash = Hash;
            if (loaded)
            {
                GameCopy.Loaded = true;
                GameCopy.Id = g->id;
                GameCopy.Title = Str(g->title);
                GameCopy.BadgeUrl = Str(g->badge_url);
                GameCopy.NumAchievements = s.num_core_achievements;
                GameCopy.NumUnlocked = s.num_unlocked_achievements;
                GameCopy.NumUnsupported = s.num_unsupported_achievements;
                GameCopy.NumUnofficial = s.num_unofficial_achievements;
                GameCopy.Points = s.points_core;
                GameCopy.PointsUnlocked = s.points_unlocked;
                GameCopy.NumLeaderboards = boards;
                GameCopy.HasRichPresence = rc_client_has_rich_presence(Client) != 0;
                GameCopy.BeatenTime = (int64_t)s.beaten_time;
                GameCopy.CompletedTime = (int64_t)s.completed_time;
                // the server's own sign that it does not know this client yet
                GameCopy.ServerWarnsUnknownClient = rc_client_get_achievement_info(Client, kWarningId) != nullptr;
            }
            GameCopy.SessionMode = CurrentMode();
            GameCopy.ModeReason = ReasonShown() && !hard ? ModeReason : std::string();
        }
        O.Running.store(loaded && processing && Enabled.load() && !Stopping.load(), std::memory_order_release);
        UpdateGates();
        Bump();
    }

    void RefreshQueueInfo()
    {
        const std::string user = SessionUser();
        QueueInfo q;
        std::set<uint32_t> ids;
        std::string hash;
        {
            std::lock_guard<std::mutex> lock(DataLock);
            q.Syncing = QueueCopy.Syncing;
            q.LastSyncTime = QueueCopy.LastSyncTime;
            q.LastSent = QueueCopy.LastSent;
            q.LastRefused = QueueCopy.LastRefused;
            q.Held = QueueCopy.Held;
            hash = Hash;
        }
        if (!user.empty())
        {
            for (const RaOffline::Unlock& u : Disk.Pending(user))
            {
                q.Waiting++;
                if (u.Hash == hash)
                {
                    q.WaitingThisGame++;
                    ids.insert(u.AchievementId);
                }
            }
            for (const RaOffline::Refused& r : Disk.Refusals(user))
            {
                Refusal x;
                x.AchievementId = r.AchievementId;
                x.GameId = r.GameId;
                x.Title = r.Title;
                x.Reason = r.Reason;
                x.UnlockTime = r.WallMs / 1000;
                q.Refusals.push_back(std::move(x));
            }
        }
        q.Damaged = Disk.Damaged();
        {
            std::lock_guard<std::mutex> lock(HcLock);
            q.HardcoreUnsent = (int)HcPending.size();
        }
        {
            std::lock_guard<std::mutex> lock(DataLock);
            QueueCopy = std::move(q);
            QueuedIds = std::move(ids);
            if (St == State::Offline || St == State::Online)
                Status = StatusLine();
        }
        Bump();
    }

    // the status row for a loaded session (DataLock held)
    std::string StatusLine() const
    {
        // (in the system's language: the menu shows it as it is)
        if (St == State::Offline)
        {
            if (QueueCopy.Waiting)
                return MenuLang::Count(QueueCopy.Waiting, "Offline: %d unlock waiting", "Offline: %d unlocks waiting");
            return "Offline";
        }
        if (GameCopy.Loaded && GameCopy.NumAchievements == 0)
            return "This game has no achievements";
        if (QueueCopy.Waiting)
            return MenuLang::Count(QueueCopy.Waiting, "%d unlock waiting to sync", "%d unlocks waiting to sync");
        return "";
    }

    // ======== going offline and back ========

    void GoOffline(const std::string& why)
    {
        if (Stopping.load() || Offline.exchange(true))
            return;
        fprintf(stderr, "ra: offline (%s)\n", why.c_str());
        const bool loaded = GameLoaded.load();
        {
            std::lock_guard<std::mutex> lock(DataLock);
            if (St == State::Online || St == State::LoggingIn)
                St = loaded || LoggedIn.load() ? State::Offline : St;
            GameCopy.SessionMode = CurrentMode();
            Status = StatusLine();
        }
        // a session that started online says so once; one that starts offline says it
        // with its game start card
        if (loaded)
        {
            Event e;
            e.What = Event::Offline;
            e.SessionMode = CurrentMode();
            e.Text = HardcoreNow.load() ? "No connection: hardcore unlocks are kept until it is back"
                                        : "No connection: unlocks are kept and sent later";
            Push(e);
        }
        Bump();
    }

    void GoOnline()
    {
        if (!Offline.exchange(false))
            return;
        fprintf(stderr, "ra: the server answers again\n");
        {
            std::lock_guard<std::mutex> lock(DataLock);
            if (St == State::Offline)
                St = State::Online;
            GameCopy.SessionMode = CurrentMode();
            Status = StatusLine();
        }
        if (GameLoaded.load())
        {
            Event e;
            e.What = Event::Reconnected;
            e.SessionMode = CurrentMode();
            Push(e);
        }
        Bump();
        // the queue goes next (behind this answer)
        ApiJob j;
        j.What = ApiJob::Sync;
        QueueApi(std::move(j), false);
    }

    // ======== the server's verdict on this client ========

    // from an online answer to a game's set: the warning entry there or not (a set without
    // achievements says nothing)
    void NoteVerdict(const std::string& setsBody)
    {
        std::string title, description;
        const int w = RaOffline::SetWarning(setsBody, title, description);
        const std::string message = RaOffline::SetWarningText(setsBody);
        if (w < 0)
            return;
        const ClientApproval::Verdict v = w ? ClientApproval::Verdict::NotValidated : ClientApproval::Verdict::Validated;
        bool changed;
        ClientApproval a;
        {
            std::lock_guard<std::mutex> lock(DataLock);
            changed = ApprovalCopy.Is != v || ApprovalCopy.Title != title || ApprovalCopy.Description != description ||
                      ApprovalCopy.Message != message;
            ApprovalCopy.Is = v;
            ApprovalCopy.Title = title;
            ApprovalCopy.Description = description;
            ApprovalCopy.Message = message;
            ApprovalCopy.Time = (int64_t)time(nullptr);
            a = ApprovalCopy;
        }
        Disk.WriteApproval((int)a.Is, a.Time, a.Title, a.Description, a.Message);
        fprintf(stderr, "ra: the server %s this client%s%s\n", w ? "does not validate" : "validates",
                w ? ": " : "", w ? title.c_str() : "");
        if (!changed)
            return;
        Event e;
        e.What = Event::ApprovalChanged;
        e.Success = !w;
        e.Title = title;
        e.Text = description;
        Push(e);
        Bump();
    }

    // ======== the API worker ========

    void ApiMain()
    {
        HelperThreadSetup("mn-ra-net");
        for (;;)
        {
            ApiJob j;
            {
                std::unique_lock<std::mutex> lock(ApiLock);
                ApiWake.wait(lock, [&] { return !ApiJobs.empty() || Stopping.load(); });
                if (ApiJobs.empty())
                    return;     // stopping, nothing left
                j = std::move(ApiJobs.front());
                ApiJobs.pop_front();
            }
            if (j.What == ApiJob::Sync)
            {
                if (!Stopping.load())
                    RunSync(j.Explicit);
                continue;
            }
            if (j.What == ApiJob::Requeue)
            {
                if (!Stopping.load())
                    RequeueEarned(j.AchievementId);
                continue;
            }
            HandleRc(j);
        }
    }

    const std::map<uint32_t, RaOffline::Definition>& DefsFor(const std::string& user, const std::string& hash)
    {
        auto it = Defs.find(hash);
        if (it != Defs.end())
            return it->second;
        std::string body;
        Disk.Load(RaOffline::Kind::Sets, user, hash, body);
        return Defs[hash] = RaOffline::Definitions(body);
    }

    void HandleRc(ApiJob& j)
    {
        const RaForm f = RaForm::Parse(j.Req.Post);
        const std::string api = f.Get("r");
        const bool award = api == "awardachievement";
        const bool hard = f.GetU32("h") != 0;
        const uint32_t awardId = award ? f.GetU32("a") : 0;
        std::string user = f.Get("u");
        if (user.empty())
            user = SessionUser();
        std::string hash = api == "ping" ? std::string() : f.Get("m");
        if (hash.empty() && (award || api == "startsession"))
        {
            std::lock_guard<std::mutex> lock(DataLock);
            hash = Hash;
        }
        Done d;
        d.Cb = j.Cb;
        d.Data = j.Data;
        // Offline, the answers kept are served without trying the network; a ping does try
        // (rc_client sends one every two minutes: it is the probe that brings us back)
        const bool offline = Offline.load();
        const bool tryNet = !Stopping.load() && (!offline || api == "ping" || api == "lbinfo");
        RaHttpResponse r;
        if (tryNet)
        {
            j.Req.TimeoutS = api == "achievementsets" ? 60 : 30;
            Net.Exchange(j.Req, r);
        }
        if (r.Reached)
        {
            if (offline)
                GoOnline();
            if (r.Status == 200 && Succeeded(r.Body))
            {
                if (api == "login2")
                    Disk.Store(RaOffline::Kind::Login, user, "", r.Body);
                else if (api == "achievementsets" && !hash.empty())
                {
                    Disk.Store(RaOffline::Kind::Sets, user, hash, r.Body);
                    FreshSets.insert(hash);
                    Defs[hash] = RaOffline::Definitions(r.Body);
                    NoteVerdict(r.Body);
                }
                else if (api == "startsession" && !hash.empty())
                {
                    Disk.Store(RaOffline::Kind::Session, user, hash, r.Body);
                    // what this game still has in the queue counts as unlocked in this session
                    // (the sync sends it next), so rc_client does not unlock it a second time
                    std::string merged;
                    if (Disk.MergeQueued(r.Body, user, hash, merged))
                        r.Body = std::move(merged);
                }
            }
            if (award)
            {
                rc_api_server_response_t sr {};
                sr.body = r.Body.c_str();
                sr.body_length = r.Body.size();
                sr.http_status_code = r.Status;
                rc_api_award_achievement_response_t ar;
                const bool good = rc_api_process_award_achievement_server_response(&ar, &sr) == RC_OK &&
                                  ar.response.succeeded;
                rc_api_destroy_award_achievement_response(&ar);
                if (good)
                {
                    Disk.NoteUnlock(user, hash, awardId, hard, (int64_t)time(nullptr));
                    std::lock_guard<std::mutex> lock(HcLock);
                    HcPending.erase(awardId);
                }
            }
            if (api == "login2" && r.Status == 200 && !Succeeded(r.Body))
                fprintf(stderr, "ra: the server refused the login (HTTP %d)\n", r.Status);
            d.Status = r.Status;
            d.Body = std::move(r.Body);
            PushDone(std::move(d));
            return;
        }
        // nothing answered
        if (tryNet && !Stopping.load())
            fprintf(stderr, "ra: %s: no answer from the server (%s)\n", api.c_str(), r.Error.c_str());
        if (!Stopping.load())
            GoOffline(r.Error.empty() ? std::string("offline") : r.Error);
        std::string body;
        if (api == "login2" && !f.Get("t").empty() && Disk.Load(RaOffline::Kind::Login, user, "", body))
        {
            // the token login, from the last good answer (a password login needs the server)
            fprintf(stderr, "ra: login from the cache (offline)\n");
            StartedOffline.store(!GameLoaded.load());
            {
                std::lock_guard<std::mutex> lock(DataLock);
                if (ModeReason.empty())
                    ModeReason = "No connection: hardcore needs the server";
            }
            d.Status = 200;
            d.Body = std::move(body);
        }
        else if (api == "achievementsets" && Disk.Load(RaOffline::Kind::Sets, user, hash, body))
        {
            fprintf(stderr, "ra: the game's set from the cache (offline)\n");
            d.Status = 200;
            d.Body = std::move(body);
        }
        else if (api == "startsession" && Disk.Load(RaOffline::Kind::Sets, user, hash, body))
        {
            d.Status = 200;
            d.Body = Disk.OfflineSession(user, hash);
        }
        else if (award && !hard && awardId && awardId < kWarningId && !user.empty())
        {
            // into the queue, on disk before rc_client hears "done"
            RaOffline::Unlock u;
            u.User = user;
            u.Hash = hash;
            {
                std::lock_guard<std::mutex> lock(DataLock);
                u.GameId = GameId;
            }
            u.AchievementId = awardId;
            const auto& defs = DefsFor(user, hash);
            auto it = defs.find(awardId);
            if (it != defs.end())
            {
                u.Digest = it->second.Digest;
                u.Title = it->second.Title;
            }
            if (Disk.Append(u))
            {
                fprintf(stderr, "ra: unlock %u queued for later (offline)\n", awardId);
                d.Status = 200;
                d.SynthAward = awardId;
                RefreshQueueInfo();
            }
            else
                d.Status = RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
        }
        else if (award && hard)
        {
            // hardcore is never queued on disk: rc_client keeps trying while the game runs
            {
                std::lock_guard<std::mutex> lock(HcLock);
                HcPending.emplace(awardId, (int64_t)time(nullptr));
            }
            RefreshQueueInfo();
            d.Status = RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
        }
        else if (api == "ping")
        {
            d.Status = 200;
            d.Body = "{\"Success\":true}";
        }
        else
            d.Status = RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
        if (api == "achievementsets" && d.Status != 200)
        {
            std::lock_guard<std::mutex> lock(DataLock);
            NoCacheForGame = true;
        }
        PushDone(std::move(d));
    }

    // ra_test_requeue (test only, API worker): an unlock this account ALREADY has goes into the
    // queue again, written as an offline unlock is, and the queue is sent. The server can only
    // answer "already has" (no new credit is possible), which settles the record: a check of
    // the signed replay, seconds_since_unlock and the answer's handling against the real server.
    void RequeueEarned(uint32_t id)
    {
        RaOffline::Unlock u;
        u.User = SessionUser();
        {
            std::lock_guard<std::mutex> lock(DataLock);
            u.Hash = Hash;
            u.GameId = GameId;
        }
        if (u.User.empty() || u.Hash.empty())
            return;
        u.AchievementId = id;
        const auto& defs = DefsFor(u.User, u.Hash);
        auto it = defs.find(id);
        if (it != defs.end())
        {
            u.Digest = it->second.Digest;
            u.Title = it->second.Title;
        }
        if (!Disk.Append(u))
        {
            fprintf(stderr, "ra: test: the queue could not be written\n");
            return;
        }
        fprintf(stderr, "ra: test: unlock %u queued again (the account has it already: no new credit)\n", id);
        RefreshQueueInfo();
        RunSync(true);
    }

    // the queue to the server: in unlock order, each request built fresh with the
    // seconds since its unlock (they are part of its signature)
    void RunSync(bool explicitly)
    {
        std::string user, token, host;
        {
            std::lock_guard<std::mutex> lock(DataLock);
            user = UserName;
            token = Token;
            QueueCopy.Syncing = true;
        }
        host = Host;
        if (user.empty() || token.empty())
        {
            if (!Disk.ReadToken(user, token))
            {
                std::lock_guard<std::mutex> lock(DataLock);
                QueueCopy.Syncing = false;
                return;
            }
        }
        Bump();
        rc_api_host_t h {host.empty() ? nullptr : host.c_str(), nullptr};
        int sent = 0, refused = 0, held = 0, left = 0;
        bool reached = false, stop = false;
        std::vector<RaOffline::Unlock> pending = Disk.Pending(user);
        for (size_t i = 0; i < pending.size() && !stop && !Stopping.load(); i++)
        {
            const RaOffline::Unlock& u = pending[i];
            // the set as the server has it now: once per game and process
            if (!FreshSets.count(u.Hash))
            {
                rc_api_fetch_game_sets_request_t p {};
                p.username = user.c_str();
                p.api_token = token.c_str();
                p.game_hash = u.Hash.c_str();
                rc_api_request_t req;
                if (rc_api_init_fetch_game_sets_request_hosted(&req, &p, &h) == RC_OK)
                {
                    RaHttpRequest hr {Str(req.url), Str(req.post_data), Str(req.content_type), 60};
                    RaHttpResponse r;
                    Net.Exchange(hr, r);
                    if (!r.Reached)
                    {
                        stop = true;
                        rc_api_destroy_request(&req);
                        break;
                    }
                    reached = true;
                    if (r.Status == 200 && Succeeded(r.Body))
                    {
                        Disk.Store(RaOffline::Kind::Sets, user, u.Hash, r.Body);
                        Defs[u.Hash] = RaOffline::Definitions(r.Body);
                        FreshSets.insert(u.Hash);
                    }
                }
                rc_api_destroy_request(&req);
            }
            const auto& defs = DefsFor(user, u.Hash);
            auto it = defs.find(u.AchievementId);
            if (FreshSets.count(u.Hash) && it == defs.end())
            {
                Disk.Settle(user, u.Seq, "refused", "the achievement is no longer in the game's set");
                refused++;
                continue;
            }
            if (it != defs.end() && !u.Digest.empty() && it->second.Digest != u.Digest)
            {
                // its logic changed since the unlock: held back, not sent
                held++;
                continue;
            }
            rc_api_award_achievement_request_t p {};
            p.username = user.c_str();
            p.api_token = token.c_str();
            p.achievement_id = u.AchievementId;
            p.hardcore = 0;
            p.game_hash = u.Hash.c_str();
            p.seconds_since_unlock = RaOffline::SecondsSince(u);
            rc_api_request_t req;
            if (rc_api_init_award_achievement_request_hosted(&req, &p, &h) != RC_OK)
            {
                rc_api_destroy_request(&req);
                continue;
            }
            RaHttpRequest hr {Str(req.url), Str(req.post_data), Str(req.content_type), 30};
            rc_api_destroy_request(&req);
            RaHttpResponse r;
            Net.Exchange(hr, r);
            if (!r.Reached)
            {
                stop = true;
                break;
            }
            reached = true;
            rc_api_server_response_t sr {};
            sr.body = r.Body.c_str();
            sr.body_length = r.Body.size();
            sr.http_status_code = r.Status;
            rc_api_award_achievement_response_t ar;
            const int rc = rc_api_process_award_achievement_server_response(&ar, &sr);
            const bool good = rc == RC_OK && ar.response.succeeded;
            const std::string msg = Str(ar.response.error_message), code = Str(ar.response.error_code);
            rc_api_destroy_award_achievement_response(&ar);
            if (good)
            {
                Disk.Settle(user, u.Seq, msg.empty() ? "sent" : "already", msg);
                Disk.NoteUnlock(user, u.Hash, u.AchievementId, false, u.WallMs / 1000);
                fprintf(stderr, "ra: queued unlock %u %s (%u s after it)\n", u.AchievementId,
                        msg.empty() ? "sent" : "already on the server", p.seconds_since_unlock);
                sent++;
            }
            else if (r.Status == 401 || code == "invalid_credentials" || code == "expired_token" ||
                     msg.find("token") != std::string::npos)
            {
                // the login is not good any more: keep everything for the next one, say it once
                fprintf(stderr, "ra: the server refused the login while sending the queue\n");
                if (!AuthToldInSync)
                {
                    AuthToldInSync = true;
                    Event e;
                    e.What = Event::LoginFailed;
                    e.Text = "Your login has expired: log in again (the queued unlocks are kept)";
                    Push(e);
                }
                stop = true;
            }
            else if (r.Status >= 500 || rc == RC_INVALID_JSON)
            {
                // the server is in trouble: try again later
                stop = true;
            }
            else
            {
                Disk.Settle(user, u.Seq, "refused", msg.empty() ? ("HTTP " + std::to_string(r.Status)) : msg);
                fprintf(stderr, "ra: queued unlock %u refused: %s\n", u.AchievementId, msg.c_str());
                refused++;
            }
        }
        // what rc_client still holds of hardcore (it would retry on its own, later)
        if (!stop && !Stopping.load())
        {
            std::map<uint32_t, int64_t> hc;
            std::string hash;
            {
                std::lock_guard<std::mutex> lock(HcLock);
                hc = HcPending;
            }
            {
                std::lock_guard<std::mutex> lock(DataLock);
                hash = Hash;
            }
            for (const auto& e : hc)
            {
                rc_api_award_achievement_request_t p {};
                p.username = user.c_str();
                p.api_token = token.c_str();
                p.achievement_id = e.first;
                p.hardcore = 1;
                p.game_hash = hash.c_str();
                const int64_t ago = (int64_t)time(nullptr) - e.second;
                p.seconds_since_unlock = ago > 0 ? (uint32_t)ago : 0;
                rc_api_request_t req;
                if (rc_api_init_award_achievement_request_hosted(&req, &p, &h) != RC_OK)
                {
                    rc_api_destroy_request(&req);
                    continue;
                }
                RaHttpRequest hr {Str(req.url), Str(req.post_data), Str(req.content_type), 30};
                rc_api_destroy_request(&req);
                RaHttpResponse r;
                Net.Exchange(hr, r);
                if (!r.Reached)
                    break;
                reached = true;
                rc_api_server_response_t sr {};
                sr.body = r.Body.c_str();
                sr.body_length = r.Body.size();
                sr.http_status_code = r.Status;
                rc_api_award_achievement_response_t ar;
                const bool good = rc_api_process_award_achievement_server_response(&ar, &sr) == RC_OK &&
                                  ar.response.succeeded;
                rc_api_destroy_award_achievement_response(&ar);
                if (good)
                {
                    std::lock_guard<std::mutex> lock(HcLock);
                    HcPending.erase(e.first);
                    sent++;
                }
            }
        }
        if (reached)
            GoOnline();
        else if (stop)
            GoOffline("the queue could not be sent");
        left = (int)Disk.Pending(user).size() - held;
        if (left < 0)
            left = 0;
        if (!stop)
            Disk.CompactIfSettled(user);
        {
            std::lock_guard<std::mutex> lock(DataLock);
            QueueCopy.Syncing = false;
            QueueCopy.Held = held;
            if (reached)
            {
                QueueCopy.LastSyncTime = (int64_t)time(nullptr);
                QueueCopy.LastSent = sent;
                QueueCopy.LastRefused = refused;
            }
        }
        RefreshQueueInfo();
        if (sent || refused || explicitly)
        {
            Event e;
            e.What = Event::SyncResult;
            e.Sent = sent;
            e.Refused = refused;
            e.Left = left + held;
            e.Success = !refused && !left && !held && !stop;
            if (stop && !reached)
                e.Text = "No connection";
            Push(e);
            fprintf(stderr, "ra: sync: %d sent, %d refused, %d held back, %d left\n", sent, refused, held, left);
        }
    }

    // ======== pictures ========

    void ImgMain()
    {
        HelperThreadSetup("mn-ra-img");
        for (;;)
        {
            ImgJob j;
            {
                std::unique_lock<std::mutex> lock(ImgLock);
                ImgWake.wait(lock, [&] { return !ImgJobs.empty() || Stopping.load(); });
                if (Stopping.load())
                    return;
                j = std::move(ImgJobs.front());
                ImgJobs.pop_front();
            }
            const std::string dir = Disk.Root() + "/badges/";
            std::vector<std::string> urls, tmps, paths;
            for (const std::string& u : j.Urls)
            {
                const std::string path = dir + BadgeFile(u);
                if (access(path.c_str(), R_OK) == 0)
                    continue;
                urls.push_back(u);
                paths.push_back(path);
                tmps.push_back(path + ".part");
            }
            size_t got = 0;
            const int64_t t0 = NowMs();
            for (size_t at = 0; at < urls.size() && !Stopping.load(); at += 24)
            {
                // a few dozen per curl (one connection each time)
                const size_t n = std::min<size_t>(24, urls.size() - at);
                std::vector<std::string> u(urls.begin() + at, urls.begin() + at + n),
                                         t(tmps.begin() + at, tmps.begin() + at + n);
                const std::vector<bool> ok = Net.FetchFiles(u, t, 30 + 2 * (int)n);
                for (size_t i = 0; i < n; i++)
                    if (ok[i] && rename(t[i].c_str(), paths[at + i].c_str()) == 0)
                    {
                        chmod(paths[at + i].c_str(), 0600);
                        got++;
                    }
            }
            if (!urls.empty())
                fprintf(stderr, "ra: pictures: %zu of %zu fetched (%lld ms)\n", got, urls.size(), (long long)(NowMs() - t0));
            if (!j.Decode)
                continue;
            for (const std::string& u : j.Urls)
            {
                auto pic = std::make_shared<Picture>();
                const bool ok = ReadPng(dir + BadgeFile(u), *pic) && !pic->Empty();
                {
                    std::lock_guard<std::mutex> lock(BadgeLock);
                    BadgeSlot& s = Badges[u];
                    if (ok)
                        s.Pic = std::move(pic);
                    else
                        s.Failed = true;
                    s.Used = ++BadgeClock;
                    // the least recently asked for go first
                    while (Badges.size() > kMaxBadges)
                    {
                        auto oldest = Badges.begin();
                        for (auto it = Badges.begin(); it != Badges.end(); ++it)
                            if (it->second.Used < oldest->second.Used)
                                oldest = it;
                        Badges.erase(oldest);
                    }
                }
                // (no Bump(): a picture is no news for the snapshot the menu takes
                // when the generation moves, which it would take again for every
                // badge that comes in; Badge() hands it out from the next ask on)
            }
        }
    }

    void Prefetch(std::vector<std::string>&& urls)
    {
        if (urls.empty())
            return;
        {
            std::lock_guard<std::mutex> lock(ImgLock);
            ImgJob j;
            j.Urls = std::move(urls);
            ImgJobs.push_back(std::move(j));
        }
        ImgWake.notify_one();
    }

    // ======== events ========

    void OnEvent(const rc_client_event_t* ev)
    {
        Event e;
        e.SessionMode = CurrentMode();
        const rc_client_achievement_t* a = ev->achievement;
        switch (ev->type)
        {
            case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
                // the server's warning entry is no achievement: no card, no chime
                if (a->id >= kWarningId)
                {
                    fprintf(stderr, "ra: the server's warning entry %u (\"%s\") went off: no card\n", a->id,
                            Str(a->title).c_str());
                    return;
                }
                e.What = Event::Unlock;
                e.Id = a->id;
                e.Title = Str(a->title);
                e.Text = Str(a->description);
                e.Points = a->points;
                e.BadgeUrl = Str(a->badge_url);
                e.Success = HardcoreNow.load();
                fprintf(stderr, "ra: unlocked %u \"%s\" (%u points)%s\n", a->id, e.Title.c_str(), a->points,
                        InFrame ? "" : " (not in a frame)");
                break;
            case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW:
                e.What = Event::ChallengeShow;
                e.Id = a->id;
                e.Title = Str(a->title);
                e.BadgeUrl = Str(a->badge_url);
                break;
            case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_HIDE:
                e.What = Event::ChallengeHide;
                e.Id = a->id;
                e.BadgeUrl = Str(a->badge_url);
                break;
            case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW:
            case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_UPDATE:
                e.What = ev->type == RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW ? Event::ProgressShow
                                                                                        : Event::ProgressUpdate;
                e.Id = a->id;
                e.Title = Str(a->title);
                e.Value = a->measured_progress;
                e.Percent = a->measured_percent;
                e.BadgeUrl = Str(a->badge_url);
                break;
            case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_HIDE:
                e.What = Event::ProgressHide;
                break;
            case RC_CLIENT_EVENT_LEADERBOARD_STARTED:
            case RC_CLIENT_EVENT_LEADERBOARD_FAILED:
            case RC_CLIENT_EVENT_LEADERBOARD_SUBMITTED:
                e.What = ev->type == RC_CLIENT_EVENT_LEADERBOARD_STARTED  ? Event::LeaderboardStarted
                       : ev->type == RC_CLIENT_EVENT_LEADERBOARD_FAILED   ? Event::LeaderboardFailed
                                                                          : Event::LeaderboardSubmitted;
                if (ev->leaderboard)
                {
                    e.Id = ev->leaderboard->id;
                    e.Title = Str(ev->leaderboard->title);
                    e.Value = Str(ev->leaderboard->tracker_value);
                }
                fprintf(stderr, "ra: leaderboard %u %s\n", e.Id,
                        e.What == Event::LeaderboardStarted ? "started" : e.What == Event::LeaderboardFailed ? "failed" : "submitted");
                break;
            case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_SHOW:
            case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_UPDATE:
            case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_HIDE:
                e.What = ev->type == RC_CLIENT_EVENT_LEADERBOARD_TRACKER_SHOW   ? Event::TrackerShow
                       : ev->type == RC_CLIENT_EVENT_LEADERBOARD_TRACKER_UPDATE ? Event::TrackerUpdate
                                                                                : Event::TrackerHide;
                if (ev->leaderboard_tracker)
                {
                    e.Id = ev->leaderboard_tracker->id;
                    e.Value = ev->leaderboard_tracker->display;
                }
                break;
            case RC_CLIENT_EVENT_LEADERBOARD_SCOREBOARD:
                e.What = Event::LeaderboardResult;
                if (ev->leaderboard_scoreboard)
                {
                    e.Id = ev->leaderboard_scoreboard->leaderboard_id;
                    e.Value = ev->leaderboard_scoreboard->submitted_score;
                    e.Best = ev->leaderboard_scoreboard->best_score;
                    e.Rank = ev->leaderboard_scoreboard->new_rank;
                    e.Total = ev->leaderboard_scoreboard->num_entries;
                }
                if (ev->leaderboard)
                    e.Title = Str(ev->leaderboard->title);
                fprintf(stderr, "ra: leaderboard %u: rank %u of %u\n", e.Id, e.Rank, e.Total);
                break;
            case RC_CLIENT_EVENT_RESET:
                // hardcore came on: the game has to start over (GameRestarted does its own)
                if (!InRestart)
                    O.RestartWanted.store(true, std::memory_order_release);
                return;
            case RC_CLIENT_EVENT_GAME_COMPLETED:
            case RC_CLIENT_EVENT_SUBSET_COMPLETED:
            {
                e.What = Event::Mastery;
                const rc_client_game_t* g = rc_client_get_game_info(Client);
                rc_client_user_game_summary_t s {};
                rc_client_get_user_game_summary(Client, &s);
                e.Title = ev->type == RC_CLIENT_EVENT_SUBSET_COMPLETED && ev->subset ? Str(ev->subset->title)
                                                                                     : g ? Str(g->title) : "";
                e.BadgeUrl = ev->type == RC_CLIENT_EVENT_SUBSET_COMPLETED && ev->subset ? Str(ev->subset->badge_url)
                                                                                        : g ? Str(g->badge_url) : "";
                e.Points = s.points_core;
                e.Total = s.num_core_achievements;
                e.Success = HardcoreNow.load();
                e.Text = e.Success ? "Mastered" : "Completed";
                if (const rc_client_user_t* u = rc_client_get_user_info(Client))
                    e.User = Str(u->display_name);
                e.PlaySeconds = GameStartMs ? (uint32_t)((NowMs() - GameStartMs) / 1000) : 0;
                fprintf(stderr, "ra: %s %s\n", e.Text.c_str(), e.Title.c_str());
                break;
            }
            case RC_CLIENT_EVENT_SERVER_ERROR:
            {
                e.What = Event::ServerError;
                e.Text = ev->server_error ? Str(ev->server_error->error_message) : "";
                fprintf(stderr, "ra: server error (%s): %s\n",
                        ev->server_error ? Str(ev->server_error->api).c_str() : "", e.Text.c_str());
                std::lock_guard<std::mutex> lock(EventLock);
                if (!ServerErrorsTold.insert(e.Text).second)
                    return;     // said once
                break;
            }
            case RC_CLIENT_EVENT_DISCONNECTED:
                fprintf(stderr, "ra: rc_client is holding unlocks until the server answers\n");
                return;
            case RC_CLIENT_EVENT_RECONNECTED:
                fprintf(stderr, "ra: rc_client sent the unlocks it held\n");
                {
                    std::lock_guard<std::mutex> lock(HcLock);
                    HcPending.clear();
                }
                return;
            default:
                return;
        }
        if (InFrame)
            FrameEvents.push_back(std::move(e));
        else
        {
            Push(e);
            // (refreshed once the rc_client call that raised it returns)
            if (e.What == Event::Unlock || e.What == Event::Mastery)
                MirrorsDirty = true;
        }
    }

    // the events one do_frame raised: a challenge that ended in its unlock is told so
    void PublishFrameEvents()
    {
        bool unlocked = false;
        for (Event& e : FrameEvents)
        {
            if (e.What == Event::ChallengeHide)
                for (const Event& u : FrameEvents)
                    if (u.What == Event::Unlock && u.Id == e.Id)
                        e.Success = true;
            unlocked = unlocked || e.What == Event::Unlock || e.What == Event::Mastery;
        }
        for (const Event& e : FrameEvents)
            Push(e);
        FrameEvents.clear();
        if (unlocked)
            RefreshMirrors();
    }

    // ======== login and load (inside rc_client calls, Lock held) ========

    void BeginTokenLogin()
    {
        std::string user, token;
        if (!Disk.ReadToken(user, token))
        {
            LoggedIn.store(false);
            Loading.store(false);
            SetState(State::LoggedOut, "");
            UpdateGates();
            return;
        }
        {
            std::lock_guard<std::mutex> lock(DataLock);
            UserName = user;
        }
        LoginInFlight = true;
        UiLogin = false;
        Loading.store(true);
        UpdateGates();
        SetState(State::LoggingIn, "Signing in...");
        rc_client_begin_login_with_token(Client, user.c_str(), token.c_str(), LoginDone, nullptr);
        std::fill(token.begin(), token.end(), 0);
    }

    void BeginLoad()
    {
        if (LoadInFlight || GameLoaded.load() || !LoggedIn.load())
            return;
        std::string hash;
        {
            std::lock_guard<std::mutex> lock(DataLock);
            hash = Hash;
            NoCacheForGame = false;
        }
        if (hash.empty())
        {
            SetState(State::Error, "This game could not be identified");
            Loading.store(false);
            UpdateGates();
            return;
        }
        // hardcore for this session: wanted, no state loaded at launch, not from the cache
        const bool hard = (HardcorePref.load() || PendingHardcore.load()) && !ForcedSoftcore.load() &&
                          !StartedOffline.load() && !Offline.load();
        rc_client_set_hardcore_enabled(Client, hard ? 1 : 0);
        PendingHardcore.store(false);
        LoadInFlight = true;
        Loading.store(true);
        UpdateGates();
        SetState(State::LoggingIn, "Loading achievements...");
        rc_client_begin_load_game(Client, hash.c_str(), LoadDone, nullptr);
    }

    void OnLogin(int result, const char* err)
    {
        LoginInFlight = false;
        const bool ui = UiLogin;
        UiLogin = false;
        if (result != RC_OK)
        {
            LoggedIn.store(false);
            Loading.store(false);
            const std::string why = Str(err);
            fprintf(stderr, "ra: login failed (%d): %s\n", result, why.c_str());
            const bool definitive = result == RC_INVALID_CREDENTIALS || result == RC_EXPIRED_TOKEN ||
                                    result == RC_ACCESS_DENIED || result == RC_INVALID_JSON;
            if (ui || definitive)
            {
                Event e;
                e.What = Event::LoginFailed;
                e.Text = ui ? (why.empty() ? std::string("Login failed") : why)
                            : std::string("Your login has expired: log in again");
                Push(e);
            }
            if (!ui && definitive)
            {
                // the token is not good any more (the queue stays for this account)
                Disk.DeleteToken();
                SetState(State::LoggedOut, "Your login has expired: log in again");
            }
            else if (ui)
                SetState(State::LoggedOut, why.empty() ? "Login failed" : why);
            else
            {
                // no network and nothing kept: try again in a while
                RetryLoginAt = NowMs() + 15000;
                SetState(State::LoggingIn, "No connection, retrying");
            }
            UpdateGates();
            RefreshMirrors();
            return;
        }
        LoggedIn.store(true);
        const rc_client_user_t* u = rc_client_get_user_info(Client);
        if (u && u->username && u->token)
        {
            {
                std::lock_guard<std::mutex> lock(DataLock);
                UserName = u->username;
                Token = u->token;
            }
            std::string user, token;
            if (!StartedOffline.load() && (!Disk.ReadToken(user, token) || user != u->username || token != u->token))
                Disk.WriteToken(u->username, u->token);
        }
        fprintf(stderr, "ra: logged in as %s (%u points)%s\n", u ? Str(u->display_name).c_str() : "?",
                u ? u->score : 0, StartedOffline.load() ? ", from the cache" : "");
        Event e;
        e.What = Event::LoginOk;
        e.Title = u ? Str(u->display_name) : "";
        e.Points = u ? u->score : 0;
        e.BadgeUrl = u ? Str(u->avatar_url) : "";
        e.Success = ui;
        Push(e);
        RefreshMirrors();
        QueueDirty = true;
        if (u && u->avatar_url)
            Prefetch({Str(u->avatar_url)});
        // whatever waits in this user's queue goes now (any game's: a game without a set
        // would never start the sync of its own)
        if (!StartedOffline.load() && !Offline.load())
        {
            ApiJob j;
            j.What = ApiJob::Sync;
            QueueApi(std::move(j), false);
        }
        if (Enabled.load())
            BeginLoad();
    }

    void OnLoad(int result, const char* err)
    {
        LoadInFlight = false;
        Loading.store(false);
        if (result != RC_OK)
        {
            const std::string why = Str(err);
            fprintf(stderr, "ra: the game's set could not be loaded (%d): %s\n", result, why.c_str());
            bool noCache;
            {
                std::lock_guard<std::mutex> lock(DataLock);
                noCache = NoCacheForGame;
            }
            if (result == RC_NO_GAME_LOADED || why.find("Unknown game") != std::string::npos)
                SetState(State::Error, "This game is not known to RetroAchievements");
            else if (Offline.load() && noCache)
            {
                SetState(State::Error, "Connect once to download this game's achievements");
                RetryLoadAt = NowMs() + 30000;
            }
            else if (result == RC_NO_RESPONSE || Offline.load())
            {
                SetState(State::Error, "No connection, retrying");
                RetryLoadAt = NowMs() + 30000;
            }
            else
                SetState(State::Error, why.empty() ? std::string("The achievements could not be loaded") : why);
            RefreshMirrors();
            return;
        }
        const rc_client_game_t* g = rc_client_get_game_info(Client);
        {
            std::lock_guard<std::mutex> lock(DataLock);
            GameId = g ? g->id : 0;
        }
        // hardcore by default (the player chose nothing) but the server's answer just now says it
        // does not validate this client: softcore for this session, live (always allowed)
        {
            bool notValidated;
            {
                std::lock_guard<std::mutex> lock(DataLock);
                notValidated = ApprovalCopy.Is == ClientApproval::Verdict::NotValidated;
            }
            if (!HardcoreExplicit && notValidated && rc_client_get_hardcore_enabled(Client))
            {
                // the default follows the verdict from now on; the reason stays with this session
                rc_client_set_hardcore_enabled(Client, 0);
                HardcorePref.store(false);
                VerdictDrop.store(true);
                std::lock_guard<std::mutex> lock(DataLock);
                ModeReason = "RetroAchievements does not validate this client yet";
                fprintf(stderr, "ra: softcore for this session: %s\n", ModeReason.c_str());
            }
        }
        // no achievements, leaderboards or rich presence: hardcore means nothing here (the
        // setting is not touched: the next game starts in it again)
        if (!rc_client_is_processing_required(Client))
        {
            rc_client_set_hardcore_enabled(Client, 0);
            std::lock_guard<std::mutex> lock(DataLock);
            if (ModeReason.empty())
                ModeReason = "This game has no achievements";
        }
        uint32_t boards = 0;
        if (rc_client_leaderboard_list_t* list = rc_client_create_leaderboard_list(Client, RC_CLIENT_LEADERBOARD_LIST_GROUPING_NONE))
        {
            for (uint32_t b = 0; b < list->num_buckets; b++)
                boards += list->buckets[b].num_leaderboards;
            rc_client_destroy_leaderboard_list(list);
        }
        {
            std::lock_guard<std::mutex> lock(DataLock);
            GameCopy.NumLeaderboards = boards;
        }
        if (HavePendingProgress)
        {
            // the progress of a state loaded before the set was here
            rc_client_deserialize_progress_sized(Client, PendingProgress.empty() ? nullptr : PendingProgress.data(),
                                                 PendingProgress.size());
            HavePendingProgress = false;
            PendingProgress.clear();
        }
        RefreshMirrors();
        QueueDirty = true;
        rc_client_user_game_summary_t s {};
        rc_client_get_user_game_summary(Client, &s);
        const Mode mode = CurrentMode();
        fprintf(stderr, "ra: game %u \"%s\" hash %s: %u achievements (%u unlocked, %u unsupported), %u leaderboards, %s%s%s\n",
                g ? g->id : 0, g ? Str(g->title).c_str() : "", Hash.c_str(), s.num_core_achievements,
                s.num_unlocked_achievements, s.num_unsupported_achievements, boards,
                mode == Mode::Hardcore ? "hardcore" : mode == Mode::OfflineSoftcore ? "offline softcore" : "softcore",
                mode != Mode::Hardcore && ReasonShown() ? ": " : "",
                mode != Mode::Hardcore && ReasonShown() ? ModeReason.c_str() : "");
        SetState(Offline.load() || StartedOffline.load() ? State::Offline : State::Online, "");
        {
            std::lock_guard<std::mutex> lock(DataLock);
            Status = StatusLine();
        }
        Event e;
        e.What = Event::GameStart;
        e.Title = g ? Str(g->title) : "";
        e.BadgeUrl = g ? Str(g->badge_url) : "";
        e.Unlocked = s.num_unlocked_achievements;
        e.Total = s.num_core_achievements;
        e.Points = s.points_unlocked;
        e.Value = std::to_string(s.points_core);
        e.SessionMode = mode;
        if (mode != Mode::Hardcore && ReasonShown())
        {
            std::lock_guard<std::mutex> lock(DataLock);
            e.Reason = ModeReason;
        }
        GameStartMs = NowMs();
        if (s.num_core_achievements == 0)
            e.Text = "This game has no achievements";
        else if (mode == Mode::OfflineSoftcore)
            e.Text = HardcorePref.load() ? "No connection: offline softcore (hardcore needs a connection)"
                                         : "No connection: offline softcore";
        Push(e);
        // the pictures for later (offline too, when they were fetched once)
        std::vector<std::string> urls;
        if (g && g->badge_url)
            urls.push_back(g->badge_url);
        if (rc_client_achievement_list_t* list = rc_client_create_achievement_list(
                Client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE))
        {
            for (uint32_t b = 0; b < list->num_buckets; b++)
                for (uint32_t i = 0; i < list->buckets[b].num_achievements; i++)
                    if (list->buckets[b].achievements[i]->badge_url)
                        urls.push_back(list->buckets[b].achievements[i]->badge_url);
            rc_client_destroy_achievement_list(list);
        }
        Prefetch(std::move(urls));
        // back online at the start: whatever waits goes now
        if (!Offline.load())
        {
            ApiJob j;
            j.What = ApiJob::Sync;
            QueueApi(std::move(j), false);
        }
    }

    void OnRankings(int result, const char* err, rc_client_leaderboard_entry_list_t* list, uint32_t id)
    {
        Rankings r;
        r.LeaderboardId = id;
        std::string me;
        {
            std::lock_guard<std::mutex> lock(DataLock);
            me = UserName;
        }
        if (result == RC_OK && list)
        {
            r.Total = list->total_entries;
            for (uint32_t i = 0; i < list->num_entries; i++)
            {
                Ranking x;
                x.Rank = list->entries[i].rank;
                x.User = Str(list->entries[i].user);
                x.Score = list->entries[i].display;
                x.Self = SameUser(x.User, me);
                r.Entries.push_back(std::move(x));
            }
        }
        else
        {
            r.Failed = true;
            r.Error = Offline.load() ? "No connection" : (err && *err ? err : "The rankings could not be loaded");
        }
        if (list)
            rc_client_destroy_leaderboard_entry_list(list);
        {
            std::lock_guard<std::mutex> lock(DataLock);
            if (RankCopy.LeaderboardId == id)
                RankCopy = std::move(r);
        }
        Bump();
    }

    // ======== the helper thread ========

    void HelperMain()
    {
        HelperThreadSetup("mn-ra");
        // The ROM's hash first, outside every lock, from the file: the cartridge in memory
        // is not the file any more once the game runs (the direct boot decrypts the secure
        // area, where the ARM9 code the hash covers starts, in place). An archive's game is
        // its unpacked copy in the cache
        {
            char hash[33] = {};
            const int64_t t0 = NowMs();
            std::string path = UserDirs::BackingPath(RomPath);
            if (RomArchive::IsArchive(path))
                path = RomArchive::Cached(path, RomArchive::CacheDir(UserDirs::PrivateRoot()));
            if (!path.empty() && rc_hash_generate_from_file(hash, ConsoleId, path.c_str()))
            {
                std::lock_guard<std::mutex> lock(DataLock);
                Hash = hash;
                GameCopy.Hash = Hash;
            }
            fprintf(stderr, "ra: ROM hash %s (%lld ms)\n", hash[0] ? hash : "not made", (long long)(NowMs() - t0));
        }
        {
            std::lock_guard<std::mutex> lock(Lock);
            if (!Enabled.load())
                SetState(State::Off, "");
            else
                BeginTokenLogin();
        }
        int64_t lastIdle = NowMs();
        for (;;)
        {
            std::deque<Done> dones;
            std::deque<Request> reqs;
            {
                std::unique_lock<std::mutex> lock(WakeLock);
                Wake.wait_for(lock, std::chrono::milliseconds(500),
                              [&] { return Stopping.load() || !Dones.empty() || !Requests.empty(); });
                if (Stopping.load())
                    return;
                dones.swap(Dones);
                reqs.swap(Requests);
            }
            // rc_client's answers
            for (Done& d : dones)
            {
                std::lock_guard<std::mutex> lock(Lock);
                if (d.SynthAward)
                    d.Body = SynthAwardBody(d.SynthAward);
                rc_api_server_response_t r {};
                r.body = d.Body.c_str();
                r.body_length = d.Body.size();
                r.http_status_code = d.Status;
                if (d.Cb)
                    d.Cb(&r, d.Data);
                if (MirrorsDirty)
                {
                    MirrorsDirty = false;
                    RefreshMirrors();
                }
            }
            for (Request& q : reqs)
                Handle(q);
            // (the queue's file is read here, never under the lock DoFrame takes)
            bool queueDirty = false;
            {
                std::lock_guard<std::mutex> lock(Lock);
                queueDirty = QueueDirty;
                QueueDirty = false;
            }
            if (queueDirty)
                RefreshQueueInfo();
            const int64_t now = NowMs();
            {
                std::lock_guard<std::mutex> lock(Lock);
                if (Enabled.load() && RetryLoginAt && now >= RetryLoginAt && !LoginInFlight && !LoggedIn.load())
                {
                    RetryLoginAt = 0;
                    BeginTokenLogin();
                }
                if (Enabled.load() && RetryLoadAt && now >= RetryLoadAt && !LoadInFlight && LoggedIn.load() &&
                    !GameLoaded.load())
                {
                    RetryLoadAt = 0;
                    BeginLoad();
                }
                // rc_client_idle about once a second while the frames do not run it
                const bool idle = (Paused.load() || !O.Running.load()) && rc_client_is_game_loaded(Client);
                if (idle && now - lastIdle >= 1000)
                {
                    lastIdle = now;
                    rc_client_idle(Client);
                    if (Paused.load())
                        IdleWhilePaused.fetch_add(1);
                }
            }
            if (now >= HookScanAt)
            {
                HookScanAt = now + 500;
                if (!HooksLooked)
                {
                    // the ones that do not exist yet: created later, their first value is a request
                    HooksLooked = true;
                    for (Hook& h : Hooks)
                        if (!__system_property_find((std::string("sys.gammaos.melonds_nano.") + h.Name).c_str()))
                            h.MadeLater = true;
                }
                PollHooks();
            }
        }
    }

    std::string SynthAwardBody(uint32_t id)
    {
        // what the server would say: the scores rc_client already counted, what is left
        const rc_client_user_t* u = rc_client_get_user_info(Client);
        rc_client_user_game_summary_t s {};
        rc_client_get_user_game_summary(Client, &s);
        const uint32_t left = s.num_core_achievements > s.num_unlocked_achievements
                                  ? s.num_core_achievements - s.num_unlocked_achievements : 0;
        return "{\"Success\":true,\"Score\":" + std::to_string(u ? u->score : 0) + ",\"SoftcoreScore\":" +
               std::to_string(u ? u->score_softcore : 0) + ",\"AchievementID\":" + std::to_string(id) +
               ",\"AchievementsRemaining\":" + std::to_string(left) + "}";
    }

    void Handle(Request& q)
    {
        std::lock_guard<std::mutex> lock(Lock);
        switch (q.What)
        {
            case Request::Login:
            {
                // (rc_client ends a login or load on its way without calling back)
                if (rc_client_get_user_info(Client) || LoginInFlight || LoadInFlight)
                    rc_client_logout(Client);
                LoadInFlight = false;
                LoggedIn.store(false);
                GameLoaded.store(false);
                O.Running.store(false);
                StartedOffline.store(false);
                {
                    std::lock_guard<std::mutex> dl(DataLock);
                    UserName = q.A;
                    Token.clear();
                }
                LoginInFlight = true;
                UiLogin = true;
                Loading.store(true);
                UpdateGates();
                SetState(State::LoggingIn, "Signing in...");
                rc_client_begin_login_with_password(Client, q.A.c_str(), q.B.c_str(), LoginDone, nullptr);
                break;
            }
            case Request::Logout:
            {
                std::string user, token;
                {
                    std::lock_guard<std::mutex> dl(DataLock);
                    user = UserName;
                    token = Token;
                }
                std::string fileUser, fileToken;
                if (Disk.ReadToken(fileUser, fileToken))
                {
                    if (user.empty())
                        user = fileUser;
                    if (token.empty())
                        token = fileToken;
                }
                rc_client_logout(Client);
                LoginInFlight = LoadInFlight = false;
                RetryLoginAt = RetryLoadAt = 0;
                // every copy of the token on disk; with DeleteAll every file of this user
                const int n = Disk.Logout(user, token, q.DeleteAll);
                if (!q.DeleteAll && !user.empty())
                    Disk.ForgetRefusals(user);
                std::fill(token.begin(), token.end(), 0);
                std::fill(fileToken.begin(), fileToken.end(), 0);
                fprintf(stderr, "ra: log out%s: %d files removed\n", q.DeleteAll ? " and delete all data" : "", n);
                LoggedIn.store(false);
                Loading.store(false);
                GameLoaded.store(false);
                O.Running.store(false);
                StartedOffline.store(false);
                {
                    std::lock_guard<std::mutex> dl(DataLock);
                    UserName.clear();
                    Token.clear();
                    QueueCopy = QueueInfo {};
                    QueuedIds.clear();
                    if (q.DeleteAll)
                        ApprovalCopy = ClientApproval {};
                }
                RefreshMirrors();
                SetState(State::LoggedOut, "");
                Event e;
                e.What = Event::LoggedOut;
                e.Success = q.DeleteAll;
                Push(e);
                fprintf(stderr, "ra: logged out\n");
                break;
            }
            case Request::Disable:
                rc_client_unload_game(Client);
                LoadInFlight = false;
                RetryLoadAt = 0;
                O.Running.store(false);
                GameLoaded.store(false);
                RefreshMirrors();
                SetState(State::Off, "");
                break;
            case Request::Enable:
                if (LoggedIn.load())
                    BeginLoad();
                else
                    BeginTokenLogin();
                break;
            case Request::HardcoreOff:
                if (rc_client_get_hardcore_enabled(Client))
                    rc_client_set_hardcore_enabled(Client, 0);
                RefreshMirrors();
                break;
            case Request::Rankings:
                rc_client_begin_fetch_leaderboard_entries(Client, q.Id, q.First, q.Count, RankingsDone,
                                                          (void*)(uintptr_t)q.Id);
                break;
        }
        // (the strings that carried a password)
        std::fill(q.B.begin(), q.B.end(), 0);
    }

    // ======== test hooks (sys.gammaos.melonds_nano.ra_*) ========

    // a property's value and its serial (the serial moves on every write)
    static std::string ReadHook(const prop_info* pi, uint32_t& serial)
    {
        struct Out
        {
            std::string Value;
            uint32_t Serial = 0;
        } out;
        __system_property_read_callback(pi,
            [](void* cookie, const char*, const char* value, uint32_t s)
            {
                Out* o = static_cast<Out*>(cookie);
                o->Value = value ? value : "";
                o->Serial = s;
            }, &out);
        serial = out.Serial;
        return out.Value;
    }

    void PollHooks()
    {
        for (Hook& h : Hooks)
        {
            const std::string full = std::string("sys.gammaos.melonds_nano.") + h.Name;
            if (!h.Info)
            {
                h.Info = __system_property_find(full.c_str());
                if (!h.Info)
                    continue;
            }
            uint32_t serial = 0;
            std::string v = ReadHook(h.Info, serial);
            if (h.Seen && serial == h.Serial)
                continue;
            // the value a prop had before this run is no request (one made since is)
            const bool first = !h.Seen && !h.MadeLater;
            h.Seen = true;
            h.Serial = serial;
            if (v.empty())
                continue;
            if (!strcmp(h.Name, "ra_test_net"))
            {
                // read at the start too: a run can begin "offline"
                Net.SetNetworkAllowed(v != "0");
                fprintf(stderr, "ra: test: network %s\n", v != "0" ? "on" : "off");
                continue;
            }
            if (first && strcmp(h.Name, "ra_login"))
                continue;   // a value left from before this run is no request (a login is)
            if (!strcmp(h.Name, "ra_login"))
            {
                SetProp(full, "");
                const size_t colon = v.find(':');
                if (colon != std::string::npos && colon > 0)
                {
                    fprintf(stderr, "ra: test: login hook\n");
                    O.Login(v.substr(0, colon), v.substr(colon + 1));
                }
                std::fill(v.begin(), v.end(), 0);
                continue;
            }
            // nothing that shows, changes or fetches achievement state for a test while the
            // hardcore gates hold (logout, sync, dump, net and login stay)
            const bool gated = !strcmp(h.Name, "ra_test_unlock") || !strcmp(h.Name, "ra_test_indicator") ||
                               !strcmp(h.Name, "ra_test_hardcore") || !strcmp(h.Name, "ra_test_rank") ||
                               !strcmp(h.Name, "ra_test_requeue");
            if (gated && O.HardcoreGates())
            {
                fprintf(stderr, "ra: test: %s=%s does nothing in hardcore\n", h.Name, v.c_str());
                SetProp(full, "");
                continue;
            }
            fprintf(stderr, "ra: test: %s=%s\n", h.Name, v.c_str());
            if (!strcmp(h.Name, "ra_test_unlock") && v == "1")
                TestUnlock();
            else if (!strcmp(h.Name, "ra_test_indicator"))
                TestIndicator(v == "1");
            else if (!strcmp(h.Name, "ra_test_hardcore"))
            {
                if (O.SetHardcore(v == "1") == HardcoreChange::NeedsRestart)
                    O.RestartWanted.store(true, std::memory_order_release);
            }
            else if (!strcmp(h.Name, "ra_test_sync") && v == "1")
                O.SyncNow();
            else if (!strcmp(h.Name, "ra_test_logout") && (v == "1" || v == "2"))
                O.Logout(v == "2" ? LogoutKind::DeleteAll : LogoutKind::KeepUnsynced);
            else if (!strcmp(h.Name, "ra_test_rank"))
                O.FetchRankings((uint32_t)strtoul(v.c_str(), nullptr, 10));
            else if (!strcmp(h.Name, "ra_test_dump") && v == "1")
                Dump();
            else if (!strcmp(h.Name, "ra_test_softcore"))
                O.SwitchToSoftcore(v == "1" ? std::string("A saved state was loaded") : v);
            else if (!strcmp(h.Name, "ra_test_requeue"))
                TestRequeue((uint32_t)strtoul(v.c_str(), nullptr, 10));
            if (strcmp(h.Name, "ra_test_net"))
                SetProp(full, "");
        }
    }

    void TestUnlock()
    {
        std::lock_guard<std::mutex> lock(Lock);
        if (!rc_client_is_game_loaded(Client))
            return;
        const rc_client_achievement_t* pick = nullptr;
        if (rc_client_achievement_list_t* list = rc_client_create_achievement_list(
                Client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE))
        {
            Event e;
            for (uint32_t b = 0; b < list->num_buckets && !pick; b++)
                if (list->buckets[b].bucket_type == RC_CLIENT_ACHIEVEMENT_BUCKET_LOCKED && list->buckets[b].num_achievements &&
                    list->buckets[b].achievements[0]->id < kWarningId)
                    pick = list->buckets[b].achievements[0];
            if (!pick && list->num_buckets && list->buckets[0].num_achievements)
                pick = list->buckets[0].achievements[0];
            if (pick)
            {
                e.What = Event::Unlock;
                e.Id = pick->id;
                e.Title = Str(pick->title);
                e.Text = Str(pick->description);
                e.Points = pick->points;
                e.BadgeUrl = Str(pick->badge_url);
                e.SessionMode = CurrentMode();
                Push(e);
            }
            rc_client_destroy_achievement_list(list);
        }
    }

    // ra_test_requeue=<id>: only an achievement this account has unlocked (softcore) already
    void TestRequeue(uint32_t id)
    {
        bool earned = false;
        {
            std::lock_guard<std::mutex> lock(Lock);
            const rc_client_achievement_t* a =
                id && id < kWarningId && rc_client_is_game_loaded(Client) ? rc_client_get_achievement_info(Client, id) : nullptr;
            earned = a && (a->unlocked & RC_CLIENT_ACHIEVEMENT_UNLOCKED_SOFTCORE);
        }
        if (!earned)
        {
            fprintf(stderr, "ra: test: %u is not an unlock this account has: nothing queued\n", id);
            return;
        }
        ApiJob j;
        j.What = ApiJob::Requeue;
        j.AchievementId = id;
        QueueApi(std::move(j), false);
    }

    void TestIndicator(bool on)
    {
        std::lock_guard<std::mutex> lock(Lock);
        if (!rc_client_is_game_loaded(Client))
            return;
        const rc_client_achievement_t* pick = nullptr;
        if (rc_client_achievement_list_t* list = rc_client_create_achievement_list(
                Client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE))
        {
            if (list->num_buckets && list->buckets[0].num_achievements)
                pick = list->buckets[0].achievements[0];
            Event c, p;
            c.What = on ? Event::ChallengeShow : Event::ChallengeHide;
            p.What = on ? Event::ProgressShow : Event::ProgressHide;
            if (pick)
            {
                c.Id = p.Id = pick->id;
                c.Title = p.Title = Str(pick->title);
                c.BadgeUrl = p.BadgeUrl = Str(pick->badge_url);
            }
            p.Value = "23/50";
            p.Percent = 46.0f;
            c.SessionMode = p.SessionMode = CurrentMode();
            Push(c);
            Push(p);
            rc_client_destroy_achievement_list(list);
        }
    }

    // ra_test_dump=1: the session as the UI sees it, on stderr (tests)
    void Dump()
    {
        const UserInfo u = O.User();
        const GameInfo g = O.Game();
        const QueueInfo q = O.Queue();
        fprintf(stderr, "ra dump: state %d \"%s\" user %s (%u/%u) game %u \"%s\" %u/%u, %u points of %u, mode %d, "
                        "gates %d, active %d, queue %d (this game %d, held %d, hardcore %d), refusals %zu\n",
                (int)O.GetState(), O.StatusText().c_str(), u.Name.c_str(), u.Points, u.SoftcorePoints, g.Id,
                g.Title.c_str(), g.NumUnlocked, g.NumAchievements, g.PointsUnlocked, g.Points, (int)g.SessionMode,
                O.HardcoreGates() ? 1 : 0, O.Active() ? 1 : 0, q.Waiting, q.WaitingThisGame, q.Held, q.HardcoreUnsent,
                q.Refusals.size());
        const ClientApproval ap = O.Approval();
        fprintf(stderr, "ra dump: hardcore setting %d (%s), active %d, reason \"%s\", counts as softcore %d (set warning %d), "
                        "verdict %d at %lld \"%s\" \"%s\" message \"%s\", User-Agent \"%s\"\n",
                O.HardcorePreference() ? 1 : 0, HardcoreExplicit ? "chosen" : "default", O.HardcoreActive() ? 1 : 0,
                g.ModeReason.c_str(), O.HardcoreCountsAsSoftcore() ? 1 : 0, g.ServerWarnsUnknownClient ? 1 : 0,
                (int)ap.Is, (long long)ap.Time, ap.Title.c_str(), ap.Description.c_str(), ap.Message.c_str(),
                O.UserAgent().c_str());
        for (const Achievement& a : O.Achievements())
            fprintf(stderr, "ra dump:   %u [%s]%s%s \"%s\" %u pts%s%s\n", a.Id, GroupName(a.In), a.Unlocked ? " unlocked" : "",
                    a.Queued ? " queued" : "", a.Title.c_str(), a.Points, a.Measured.empty() ? "" : " measured ",
                    a.Measured.c_str());
        for (const Leaderboard& l : O.Leaderboards())
            fprintf(stderr, "ra dump:   leaderboard %u \"%s\"%s %s\n", l.Id, l.Title.c_str(), l.Tracking ? " tracking" : "",
                    l.Tracker.c_str());
        for (const Refusal& r : q.Refusals)
            fprintf(stderr, "ra dump:   refused %u \"%s\": %s\n", r.AchievementId, r.Title.c_str(), r.Reason.c_str());
        // the pictures as the UI gets them (the first ask fetches, a later dump shows them)
        {
            std::vector<std::string> urls = {g.BadgeUrl, u.AvatarUrl};
            std::vector<Achievement> list = O.Achievements();
            if (!list.empty())
                urls.push_back(list.front().BadgeUrl);
            for (const std::string& url : urls)
            {
                std::shared_ptr<const Picture> pic;
                const bool have = O.Badge(url, pic);
                fprintf(stderr, "ra dump:   picture %s: %s\n", url.c_str(),
                        have ? (std::to_string(pic->W) + "x" + std::to_string(pic->H)).c_str() : "not yet");
            }
        }
        const Rankings rk = O.GetRankings();
        for (const Ranking& r : rk.Entries)
            fprintf(stderr, "ra dump:   rank %u %s %s%s\n", r.Rank, r.User.c_str(), r.Score.c_str(), r.Self ? " (me)" : "");
    }
};

const uint8_t* RaClient::Impl::s_Ram = nullptr;
const uint8_t* RaClient::Impl::s_Dtcm = nullptr;
uint32_t RaClient::Impl::s_RamSize = kMainRamSize;

// ---------------------------------------------------------------------------

RaClient::RaClient() : I(std::make_unique<Impl>(*this)) {}

RaClient::~RaClient() { Stop(); }

const char* RaClient::GroupName(Group g)
{
    switch (g)
    {
        case Group::WaitingToSync: return "Waiting to sync";
        case Group::ActiveChallenge: return "Active challenges";
        case Group::AlmostThere: return "Almost there";
        case Group::Locked: return "Locked";
        case Group::Unlocked: return "Unlocked";
        case Group::Unsupported: return "Unsupported";
        case Group::Unofficial: return "Unofficial";
        default: return "";
    }
}

void RaClient::Start(const StartArgs& args)
{
    Impl& m = *I;
    if (m.Started.load())
        return;
    const char* env = getenv("MELONDS_NANO_RA");
    const bool forced = env && env[0] == '1';
    if ((env && env[0] == '0') || (!args.Allowed && !forced) || !args.Nds)
    {
        fprintf(stderr, "ra: off for this run%s\n", env && env[0] == '0' ? " (MELONDS_NANO_RA=0)" : "");
        return;
    }
    m.Ram = Impl::s_Ram = args.Nds->MainRAM;
    m.Dtcm = Impl::s_Dtcm = args.Nds->ARM9.DTCM;
    // a DSi: its own console for the hash and its 16 MB map (rcheevos' Nintendo DSi)
    m.ConsoleId = args.Nds->ConsoleType == 1 ? RC_CONSOLE_NINTENDO_DSI : RC_CONSOLE_NINTENDO_DS;
    Impl::s_RamSize = args.Nds->ConsoleType == 1 ? kDsiMainRamSize : kMainRamSize;
    m.RomPath = args.RomPath;
    m.Enabled.store(Settings::GetGlobal(kPropEnabled, "1") != "0");
    m.ForcedSoftcore.store(args.StateLoadedAtLaunch);
    if (args.StateLoadedAtLaunch)
        m.ModeReason = args.SoftcoreReason.empty() ? "A saved state was loaded at launch" : args.SoftcoreReason;
    m.DevSwitch = !args.DeveloperOption.empty() ? args.DeveloperOption : DeveloperSwitchSet();
    if (!m.DevSwitch.empty())
    {
        m.ForcedSoftcore.store(true);
        m.ModeReason = std::string("A developer ") + (args.DeveloperOption.empty() ? "switch" : "option") +
                       " is set (" + m.DevSwitch + ")";
    }
    // (the fake server's runs keep everything apart: never the real login, cache or queue)
    const char* fake = getenv("MELONDS_NANO_RA_FAKE");
    const bool isFake = fake && fake[0] == '1';
    const std::string root = UserDirs::PrivateRoot() + (isFake ? "/ra-fake" : "/ra");
    if (!m.Disk.Init(root))
        fprintf(stderr, "ra: %s could not be made\n", root.c_str());
    m.TestLog = getenv("MELONDS_NANO_RA_LOG") && getenv("MELONDS_NANO_RA_LOG")[0] == '1';
    m.TestRom = isFake;

    // (after the store's root is known)
    // the server's last verdict on this client (the last online answer to a set, kept on disk)
    {
        int v = 0;
        int64_t t = 0;
        std::string title, description;
        if (m.Disk.ReadApproval(v, t, title, description))
        {
            m.ApprovalCopy.Is = (ClientApproval::Verdict)v;
            m.ApprovalCopy.Time = t;
            m.ApprovalCopy.Title = title;
            m.ApprovalCopy.Description = description;
            m.Disk.ReadApprovalMessage(m.ApprovalCopy.Message);
        }
    }
    // the player's choice; unset: hardcore only once the server has validated this client
    {
        const std::string v = Settings::GetGlobal(kPropHardcore, "");
        m.HardcoreExplicit = !v.empty();
        m.HardcorePref.store(m.HardcoreExplicit ? v == "1" : m.ApprovalCopy.Is == ClientApproval::Verdict::Validated);
    }


    // the network switch of the tests holds from the start
    m.Net.SetNetworkAllowed(GetProp("sys.gammaos.melonds_nano.ra_test_net", "1") != "0");
    if (const char* host = getenv("MELONDS_NANO_RA_HOST"); host && *host)
        m.Host = host;

    m.Client = rc_client_create(Impl::ReadMemory, Impl::ServerCall);
    if (!m.Client)
    {
        fprintf(stderr, "ra: rc_client_create failed\n");
        return;
    }
    rc_client_set_userdata(m.Client, &m);
    rc_client_enable_logging(m.Client, RC_CLIENT_LOG_LEVEL_INFO, Impl::LogMessage);
    rc_client_set_event_handler(m.Client, Impl::EventHandler);
    if (!m.Host.empty())
        rc_client_set_host(m.Client, m.Host.c_str());
    {
        // "<product>/<version> (<system>) <rcheevos>": the product RetroAchievements knows melonds-nano by
        char clause[64] = {};
        rc_client_get_user_agent_clause(m.Client, clause, sizeof(clause));
        const std::string release = GetProp("ro.build.version.release", "14");
        const std::string ua = std::string(kProduct) + "/" + MELONDS_NANO_VERSION_STRING + " (Android " + release + ") " + clause;
        m.UserAgentLine = ua;
        m.Net.Init(ua, isFake ? root + "/server" : std::string());
        fprintf(stderr, "ra: User-Agent %s%s%s\n", ua.c_str(), isFake ? ", FAKE SERVER" : "",
                m.Host.empty() ? "" : (", host " + m.Host).c_str());
    }
    m.Started.store(true);
    m.Loading.store(m.Enabled.load() && access((m.Disk.Root() + "/token").c_str(), R_OK) == 0);
    m.UpdateGates();
    m.ApiThread = std::thread([&m] { m.ApiMain(); });
    m.ImgThread = std::thread([&m] { m.ImgMain(); });
    m.Helper = std::thread([&m] { m.HelperMain(); });
    fprintf(stderr, "ra: started (%s, hardcore %s%s%s)\n", m.Enabled.load() ? "on" : "off",
            m.HardcorePref.load() ? "wanted" : "off", m.ForcedSoftcore.load() ? ", softcore: " : "",
            m.ForcedSoftcore.load() ? m.ModeReason.c_str() : "");
}

void RaClient::Stop()
{
    Impl& m = *I;
    if (!m.Started.exchange(false))
        return;
    Running.store(false);
    m.Stopping.store(true);
    m.Net.Abort();
    m.WakeHelper();
    m.ApiWake.notify_all();
    m.ImgWake.notify_all();
    if (m.Helper.joinable())
        m.Helper.join();
    if (m.ImgThread.joinable())
        m.ImgThread.join();
    // the API worker answers what is left at once (no network now): a softcore unlock
    // still on its way lands in the queue on disk
    if (m.ApiThread.joinable())
        m.ApiThread.join();
    {
        std::lock_guard<std::mutex> lock(m.Lock);
        rc_client_destroy(m.Client);
        m.Client = nullptr;
        Impl::s_Ram = Impl::s_Dtcm = nullptr;
    }
    if (m.CostN)
        fprintf(stderr, "ra: stopped\n");
}

void RaClient::DoFrame()
{
    Impl& m = *I;
    const int64_t t0 = NowUsec();
    {
        std::lock_guard<std::mutex> lock(m.Lock);
        m.InFrame = true;
        rc_client_do_frame(m.Client);
        m.InFrame = false;
        if (!m.FrameEvents.empty())
            m.PublishFrameEvents();
    }
    const double us = (double)(NowUsec() - t0);
    m.CostN++;
    m.CostSum += us;
    if (us > m.CostMax)
        m.CostMax = us;
}

RaClient::FrameCost RaClient::TakeFrameCost()
{
    Impl& m = *I;
    FrameCost c;
    c.Frames = m.CostN;
    c.AvgUs = m.CostN ? m.CostSum / (double)m.CostN : 0.0;
    c.MaxUs = m.CostMax;
    m.CostN = 0;
    m.CostSum = m.CostMax = 0;
    return c;
}

void RaClient::SetPaused(bool paused)
{
    Impl& m = *I;
    if (!m.Started.load() || m.Paused.exchange(paused) == paused)
        return;
    if (!paused)
    {
        const uint32_t n = m.IdleWhilePaused.exchange(0);
        if (m.TestLog && n)
            fprintf(stderr, "ra: %u rc_client_idle calls during the pause\n", n);
    }
    m.WakeHelper();
}

void RaClient::GameRestarted()
{
    Impl& m = *I;
    if (!m.Started.load())
        return;
    const bool turnOn = m.PendingHardcore.exchange(false);
    {
        std::lock_guard<std::mutex> lock(m.Lock);
        m.InRestart = true;
        if (rc_client_is_game_loaded(m.Client))
        {
            if (turnOn && !m.StartedOffline.load() && !m.Offline.load() && m.DevSwitch.empty())
            {
                m.ForcedSoftcore.store(false);
                {
                    std::lock_guard<std::mutex> dl(m.DataLock);
                    m.ModeReason.clear();
                }
                rc_client_set_hardcore_enabled(m.Client, 1);
            }
            rc_client_reset(m.Client);
            m.RefreshMirrors();
        }
        else if (turnOn && m.DevSwitch.empty())
        {
            // the set is not here yet: it loads in hardcore
            m.ForcedSoftcore.store(false);
            {
                std::lock_guard<std::mutex> dl(m.DataLock);
                m.ModeReason.clear();
            }
            m.PendingHardcore.store(true);
        }
        m.InRestart = false;
        m.HavePendingProgress = false;
        m.PendingProgress.clear();
    }
    m.UpdateGates();
    if (turnOn)
    {
        Event e;
        e.What = Event::HardcoreChanged;
        e.Success = m.HardcoreNow.load() || m.PendingHardcore.load();
        e.SessionMode = m.CurrentMode();
        m.Push(e);
        fprintf(stderr, "ra: the game started over in %s\n", e.Success ? "hardcore" : "softcore");
    }
}

bool RaClient::SaveProgress(std::vector<uint8_t>& out)
{
    Impl& m = *I;
    out.clear();
    if (!m.Started.load())
        return false;
    std::lock_guard<std::mutex> lock(m.Lock);
    if (!rc_client_is_game_loaded(m.Client))
        return false;
    const size_t n = rc_client_progress_size(m.Client);
    if (!n)
        return false;
    out.resize(n);
    if (rc_client_serialize_progress_sized(m.Client, out.data(), out.size()) != RC_OK)
    {
        out.clear();
        return false;
    }
    return true;
}

void RaClient::LoadProgress(const uint8_t* data, size_t len)
{
    Impl& m = *I;
    if (!m.Started.load())
        return;
    std::lock_guard<std::mutex> lock(m.Lock);
    if (rc_client_is_game_loaded(m.Client))
    {
        // none: every achievement starts over (rc_client resets them)
        const int r = rc_client_deserialize_progress_sized(m.Client, len ? data : nullptr, len);
        if (r != RC_OK)
            rc_client_reset(m.Client);
        fprintf(stderr, "ra: progress %s\n", len ? (r == RC_OK ? "restored from the state" : "unreadable, started over")
                                                  : "started over (the state has none)");
    }
    else
    {
        m.PendingProgress.assign(data, data + len);
        m.HavePendingProgress = true;
    }
}

// ---- for the UI ----

RaClient::State RaClient::GetState() const
{
    std::lock_guard<std::mutex> lock(I->DataLock);
    return I->Started.load() || I->St == State::Off ? I->St : State::Off;
}

std::string RaClient::StatusText() const
{
    std::lock_guard<std::mutex> lock(I->DataLock);
    return I->Status;
}

RaClient::UserInfo RaClient::User() const
{
    std::lock_guard<std::mutex> lock(I->DataLock);
    return I->UserCopy;
}

RaClient::GameInfo RaClient::Game() const
{
    std::lock_guard<std::mutex> lock(I->DataLock);
    return I->GameCopy;
}

RaClient::QueueInfo RaClient::Queue() const
{
    std::lock_guard<std::mutex> lock(I->DataLock);
    return I->QueueCopy;
}

std::vector<RaClient::Achievement> RaClient::Achievements()
{
    Impl& m = *I;
    std::vector<Achievement> out;
    if (!m.Started.load())
        return out;
    std::set<uint32_t> queued, held;
    {
        std::lock_guard<std::mutex> lock(m.DataLock);
        queued = m.QueuedIds;
    }
    {
        // (hardcore unlocks rc_client is still sending)
        std::lock_guard<std::mutex> lock(m.HcLock);
        for (const auto& e : m.HcPending)
            held.insert(e.first);
    }
    std::lock_guard<std::mutex> lock(m.Lock);
    if (!rc_client_is_game_loaded(m.Client))
        return out;
    rc_client_achievement_list_t* list = rc_client_create_achievement_list(
        m.Client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE_AND_UNOFFICIAL, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_PROGRESS);
    if (!list)
        return out;
    const bool hard = rc_client_get_hardcore_enabled(m.Client) != 0;
    for (uint32_t b = 0; b < list->num_buckets; b++)
    {
        const rc_client_achievement_bucket_t& bk = list->buckets[b];
        for (uint32_t i = 0; i < bk.num_achievements; i++)
        {
            const rc_client_achievement_t* a = bk.achievements[i];
            if (a->id >= kWarningId)
                continue;
            Achievement x;
            x.Id = a->id;
            x.Title = Str(a->title);
            x.Description = Str(a->description);
            x.Points = a->points;
            x.BadgeUrl = Str(a->badge_url);
            x.BadgeLockedUrl = Str(a->badge_locked_url);
            x.Unlocked = (a->unlocked & (hard ? RC_CLIENT_ACHIEVEMENT_UNLOCKED_HARDCORE : RC_CLIENT_ACHIEVEMENT_UNLOCKED_SOFTCORE)) != 0;
            x.Measured = a->measured_progress;
            x.MeasuredPercent = a->measured_percent;
            x.UnlockTime = (int64_t)a->unlock_time;
            x.Rarity = a->rarity;
            x.RarityHardcore = a->rarity_hardcore;
            x.Type = a->type;
            x.Queued = queued.count(a->id) != 0;
            switch (bk.bucket_type)
            {
                case RC_CLIENT_ACHIEVEMENT_BUCKET_UNSYNCED: x.In = Group::WaitingToSync; break;
                case RC_CLIENT_ACHIEVEMENT_BUCKET_ACTIVE_CHALLENGE: x.In = Group::ActiveChallenge; break;
                case RC_CLIENT_ACHIEVEMENT_BUCKET_ALMOST_THERE: x.In = Group::AlmostThere; break;
                case RC_CLIENT_ACHIEVEMENT_BUCKET_UNLOCKED: x.In = Group::Unlocked; break;
                case RC_CLIENT_ACHIEVEMENT_BUCKET_RECENTLY_UNLOCKED:
                    x.In = Group::Unlocked;
                    x.RecentlyUnlocked = true;
                    break;
                case RC_CLIENT_ACHIEVEMENT_BUCKET_UNSUPPORTED: x.In = Group::Unsupported; break;
                case RC_CLIENT_ACHIEVEMENT_BUCKET_UNOFFICIAL: x.In = Group::Unofficial; break;
                default: x.In = Group::Locked; break;
            }
            if (x.Queued)
            {
                x.In = Group::WaitingToSync;
                x.Unlocked = true;
            }
            else if (held.count(a->id) && x.Unlocked)
                x.In = Group::WaitingToSync;
            out.push_back(std::move(x));
        }
    }
    rc_client_destroy_achievement_list(list);
    std::stable_sort(out.begin(), out.end(), [](const Achievement& a, const Achievement& b) { return a.In < b.In; });
    return out;
}

std::vector<RaClient::Leaderboard> RaClient::Leaderboards()
{
    Impl& m = *I;
    std::vector<Leaderboard> out;
    if (!m.Started.load())
        return out;
    std::lock_guard<std::mutex> lock(m.Lock);
    if (!rc_client_is_game_loaded(m.Client))
        return out;
    rc_client_leaderboard_list_t* list = rc_client_create_leaderboard_list(m.Client, RC_CLIENT_LEADERBOARD_LIST_GROUPING_NONE);
    if (!list)
        return out;
    for (uint32_t b = 0; b < list->num_buckets; b++)
        for (uint32_t i = 0; i < list->buckets[b].num_leaderboards; i++)
        {
            const rc_client_leaderboard_t* l = list->buckets[b].leaderboards[i];
            Leaderboard x;
            x.Id = l->id;
            x.Title = Str(l->title);
            x.Description = Str(l->description);
            x.Tracking = l->state == RC_CLIENT_LEADERBOARD_STATE_TRACKING;
            x.Tracker = x.Tracking ? Str(l->tracker_value) : "";
            x.Unsupported = l->state == RC_CLIENT_LEADERBOARD_STATE_DISABLED;
            x.Format = l->format;
            x.LowerIsBetter = l->lower_is_better != 0;
            out.push_back(std::move(x));
        }
    rc_client_destroy_leaderboard_list(list);
    return out;
}

void RaClient::FetchRankings(uint32_t leaderboardId, uint32_t first, uint32_t count)
{
    Impl& m = *I;
    if (!m.Started.load() || !leaderboardId)
        return;
    {
        std::lock_guard<std::mutex> lock(m.DataLock);
        m.RankCopy = Rankings {};
        m.RankCopy.LeaderboardId = leaderboardId;
        m.RankCopy.Loading = true;
    }
    m.Bump();
    Impl::Request r;
    r.What = Impl::Request::Rankings;
    r.Id = leaderboardId;
    r.First = std::max(1u, first);
    r.Count = std::max(1u, std::min(count, 100u));
    m.PushRequest(std::move(r));
}

RaClient::Rankings RaClient::GetRankings() const
{
    std::lock_guard<std::mutex> lock(I->DataLock);
    return I->RankCopy;
}

void RaClient::Login(const std::string& user, const std::string& password)
{
    Impl& m = *I;
    if (!m.Started.load() || user.empty() || password.empty())
        return;
    Impl::Request r;
    r.What = Impl::Request::Login;
    r.A = user;
    r.B = password;
    m.PushRequest(std::move(r));
}

void RaClient::Logout()
{
    Logout(LogoutKind::KeepUnsynced);
}

void RaClient::Logout(LogoutKind kind)
{
    Impl& m = *I;
    if (!m.Started.load())
        return;
    Impl::Request r;
    r.What = Impl::Request::Logout;
    r.DeleteAll = kind == LogoutKind::DeleteAll;
    m.PushRequest(std::move(r));
}

void RaClient::SetEnabled(bool on)
{
    Impl& m = *I;
    Settings::SetGlobal(kPropEnabled, on ? "1" : "0");
    if (m.Enabled.exchange(on) == on || !m.Started.load())
        return;
    if (!on)
        Running.store(false);
    Impl::Request r;
    r.What = on ? Impl::Request::Enable : Impl::Request::Disable;
    m.PushRequest(std::move(r));
    m.UpdateGates();
}

bool RaClient::Enabled() const { return I->Enabled.load(); }

RaClient::HardcoreChange RaClient::SetHardcore(bool on)
{
    Impl& m = *I;
    const bool was = m.HardcorePref.exchange(on);
    Settings::SetGlobal(kPropHardcore, on ? "1" : "0");
    m.HardcoreExplicit = true;
    m.VerdictDrop.store(false);     // the player's choice from here on
    if (!m.Started.load())
        return was == on ? HardcoreChange::None : HardcoreChange::Live;
    if (!on)
    {
        m.PendingHardcore.store(false);
        if (!m.HardcoreNow.load())
        {
            m.UpdateGates();
            return was ? HardcoreChange::Live : HardcoreChange::None;
        }
        Impl::Request r;
        r.What = Impl::Request::HardcoreOff;
        m.PushRequest(std::move(r));
        // the gates lift at once (the helper turns rc_client's hardcore off right after)
        m.HardcoreNow.store(false);
        m.UpdateGates();
        Event e;
        e.What = Event::HardcoreChanged;
        e.Success = false;
        e.SessionMode = Mode::Softcore;
        m.Push(e);
        return HardcoreChange::Live;
    }
    if (m.HardcoreNow.load())
        return HardcoreChange::None;
    if (!m.DevSwitch.empty())
    {
        Event e;
        e.What = Event::HardcoreChanged;
        e.Success = false;
        e.Reason = "A developer switch is set (" + m.DevSwitch + ")";
        e.SessionMode = m.CurrentMode();
        m.Push(e);
        return HardcoreChange::None;
    }
    if (!m.LoggedInOrLogging() || !m.Enabled.load())
        return HardcoreChange::Live;    // the next session starts in it
    if (m.Offline.load() || m.StartedOffline.load())
    {
        Event e;
        e.What = Event::Offline;
        e.Text = "Hardcore needs a connection: it starts with the next online session";
        e.SessionMode = m.CurrentMode();
        m.Push(e);
        return HardcoreChange::Live;
    }
    // the game starts over in hardcore (GameRestarted); the gates hold from now
    m.PendingHardcore.store(true);
    m.UpdateGates();
    return HardcoreChange::NeedsRestart;
}

bool RaClient::HardcorePreference() const { return I->HardcorePref.load(); }

bool RaClient::SwitchToSoftcore(const std::string& reason)
{
    Impl& m = *I;
    if (!m.Started.load())
        return false;
    const bool was = Gates.load(std::memory_order_relaxed);
    m.ForcedSoftcore.store(true);
    m.PendingHardcore.store(false);
    {
        std::lock_guard<std::mutex> lock(m.DataLock);
        m.ModeReason = reason;
    }
    {
        // at once, on this thread: whatever follows (a state load) already meets softcore
        std::lock_guard<std::mutex> lock(m.Lock);
        if (m.Client && rc_client_get_hardcore_enabled(m.Client))
            rc_client_set_hardcore_enabled(m.Client, 0);
        if (m.Client)
            m.RefreshMirrors();
    }
    m.UpdateGates();
    // (before the set is loaded the game start card says it: no card of its own)
    if (was && m.GameLoaded.load())
    {
        Event e;
        e.What = Event::HardcoreChanged;
        e.Success = false;
        e.Reason = reason;
        e.SessionMode = m.CurrentMode();
        m.Push(e);
    }
    if (was)
        fprintf(stderr, "ra: softcore for this session: %s\n", reason.c_str());
    return was;
}

std::string RaClient::UserAgent() const
{
    return I->UserAgentLine;
}

bool RaClient::HardcoreCountsAsSoftcore() const
{
    std::lock_guard<std::mutex> lock(I->DataLock);
    return I->ApprovalCopy.Is == ClientApproval::Verdict::NotValidated;
}

RaClient::ClientApproval RaClient::Approval() const
{
    std::lock_guard<std::mutex> lock(I->DataLock);
    return I->ApprovalCopy;
}
bool RaClient::HardcoreActive() const { return I->HardcoreNow.load(); }

void RaClient::SyncNow()
{
    Impl& m = *I;
    if (!m.Started.load())
        return;
    Impl::ApiJob j;
    j.What = Impl::ApiJob::Sync;
    j.Explicit = true;
    m.QueueApi(std::move(j), false);
}

RaClient::Prefs RaClient::GetPrefs() const
{
    Prefs p;
    p.ProgressPopups = Settings::GetGlobal(kPropProgress, "1") != "0";
    p.ChallengeIndicators = Settings::GetGlobal(kPropChallenge, "1") != "0";
    p.LeaderboardTrackers = Settings::GetGlobal(kPropTrackers, "1") != "0";
    p.UnlockSound = Settings::GetGlobal(kPropSound, "1") != "0";
    return p;
}

void RaClient::SetPrefs(const Prefs& p)
{
    Settings::SetGlobal(kPropProgress, p.ProgressPopups ? "1" : "0");
    Settings::SetGlobal(kPropChallenge, p.ChallengeIndicators ? "1" : "0");
    Settings::SetGlobal(kPropTrackers, p.LeaderboardTrackers ? "1" : "0");
    Settings::SetGlobal(kPropSound, p.UnlockSound ? "1" : "0");
    I->Bump();
}

bool RaClient::TakeEvent(Event& out)
{
    Impl& m = *I;
    std::lock_guard<std::mutex> lock(m.EventLock);
    if (m.Events.empty())
        return false;
    out = std::move(m.Events.front());
    m.Events.pop_front();
    EventCount.store((uint32_t)m.Events.size(), std::memory_order_release);
    return true;
}

bool RaClient::Badge(const std::string& url, std::shared_ptr<const Picture>& out)
{
    Impl& m = *I;
    if (url.empty() || !m.Started.load())
        return false;
    bool ask = false;
    {
        std::lock_guard<std::mutex> lock(m.BadgeLock);
        Impl::BadgeSlot& s = m.Badges[url];
        s.Used = ++m.BadgeClock;
        if (s.Pic)
        {
            out = s.Pic;
            return true;
        }
        if (!s.Asked && !s.Failed)
        {
            s.Asked = true;
            ask = true;
        }
    }
    if (ask)
    {
        {
            std::lock_guard<std::mutex> lock(m.ImgLock);
            Impl::ImgJob j;
            j.Urls.push_back(url);
            j.Decode = true;
            // the UI waits for it: ahead of the prefetch
            m.ImgJobs.push_front(std::move(j));
        }
        m.ImgWake.notify_one();
    }
    return false;
}

}
