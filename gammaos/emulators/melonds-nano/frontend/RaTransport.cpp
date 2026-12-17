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

#include "RaTransport.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>

#include "StateSlots.h"

namespace MelonNano
{

namespace
{

constexpr const char* kCurl = "/system/bin/curl";
// what curl prints after the body: a line with the HTTP status (000 when nothing answered)
constexpr const char* kStatusMark = "\n@gammaos-http@";

int64_t MonoMs()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int HexVal(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string UrlDecode(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++)
    {
        if (s[i] == '+')
            out += ' ';
        else if (s[i] == '%' && i + 2 < s.size() && HexVal(s[i + 1]) >= 0 && HexVal(s[i + 2]) >= 0)
        {
            out += (char)(HexVal(s[i + 1]) * 16 + HexVal(s[i + 2]));
            i += 2;
        }
        else
            out += s[i];
    }
    return out;
}

// a string as a JSON string literal
std::string Json(const std::string& s)
{
    std::string out = "\"";
    for (char c : s)
    {
        switch (c)
        {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if ((unsigned char)c < 0x20)
                {
                    char b[8];
                    snprintf(b, sizeof(b), "\\u%04x", (unsigned)(unsigned char)c);
                    out += b;
                }
                else
                    out += c;
        }
    }
    return out + "\"";
}

// writes all of data to fd (a pipe)
bool WriteAll(int fd, const char* data, size_t len)
{
    while (len)
    {
        const ssize_t n = write(fd, data, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        data += n;
        len -= (size_t)n;
    }
    return true;
}

// wipes a string that held a secret before its memory goes back
void Wipe(std::string& s)
{
    volatile char* p = s.empty() ? nullptr : &s[0];
    for (size_t i = 0; p && i < s.size(); i++)
        p[i] = 0;
    s.clear();
}

}

// ---- RaForm ----

RaForm RaForm::Parse(const std::string& body)
{
    RaForm f;
    size_t at = 0;
    while (at <= body.size())
    {
        size_t end = body.find('&', at);
        if (end == std::string::npos)
            end = body.size();
        const std::string pair = body.substr(at, end - at);
        const size_t eq = pair.find('=');
        if (eq != std::string::npos)
            f.Fields[UrlDecode(pair.substr(0, eq))] = UrlDecode(pair.substr(eq + 1));
        else if (!pair.empty())
            f.Fields[UrlDecode(pair)] = "";
        at = end + 1;
    }
    return f;
}

std::string RaForm::Get(const std::string& key) const
{
    auto it = Fields.find(key);
    return it == Fields.end() ? std::string() : it->second;
}

uint32_t RaForm::GetU32(const std::string& key) const
{
    return (uint32_t)strtoul(Get(key).c_str(), nullptr, 10);
}

// ---- RaTransport ----

RaTransport::RaTransport() = default;
RaTransport::~RaTransport() { Abort(); }

void RaTransport::Init(const std::string& userAgent, const std::string& fakeDir)
{
    UserAgent = userAgent;
    if (!fakeDir.empty())
        FakeServer = std::make_unique<RaFakeServer>(fakeDir);
}

void RaTransport::Abort()
{
    Aborted.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(ChildLock);
    for (pid_t pid : Children)
        kill(pid, SIGKILL);
}

bool RaTransport::RunCurl(const std::vector<std::string>& args, const std::string* stdinData, std::string& out,
                          int& exitCode)
{
    exitCode = -1;
    out.clear();
    int outPipe[2] = {-1, -1}, inPipe[2] = {-1, -1};
    if (pipe2(outPipe, O_CLOEXEC) != 0)
        return false;
    if (stdinData && pipe2(inPipe, O_CLOEXEC) != 0)
    {
        close(outPipe[0]);
        close(outPipe[1]);
        return false;
    }
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const std::string& a : args)
        argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (stdinData)
        posix_spawn_file_actions_adddup2(&fa, inPipe[0], 0);
    else
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, outPipe[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    // vfork: no copy of this process; every descriptor above stderr closed in curl; no
    // signal blocked; normal scheduling (these helper threads are not real time, but say so).
    // (The handlers this process installed go back to default in the child by themselves;
    // POSIX_SPAWN_SETSIGDEF over every signal would fail on SIGKILL and end the child.)
    short flags = POSIX_SPAWN_USEVFORK | POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK |
                  POSIX_SPAWN_SETSCHEDULER;
    if (posix_spawnattr_setflags(&attr, flags) != 0)
    {
        // an older libc without the close-on-exec default: every descriptor this process
        // opens itself is O_CLOEXEC already; the rest is what the old platform allows
        flags &= (short)~POSIX_SPAWN_CLOEXEC_DEFAULT;
        posix_spawnattr_setflags(&attr, flags);
    }
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attr, &none);
    sched_param sp {};
    posix_spawnattr_setschedpolicy(&attr, SCHED_OTHER);
    posix_spawnattr_setschedparam(&attr, &sp);

    pid_t pid = -1;
    int err = 0;
    {
        // started and recorded under the lock Abort takes, so no curl outlives an Abort
        std::lock_guard<std::mutex> lock(ChildLock);
        if (Aborted.load(std::memory_order_acquire))
            err = ECANCELED;
        else
        {
            err = posix_spawn(&pid, kCurl, &fa, &attr, argv.data(), environ);
            if (err == 0)
                Children.insert(pid);
        }
    }
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    close(outPipe[1]);
    if (stdinData)
        close(inPipe[0]);
    if (err != 0)
    {
        close(outPipe[0]);
        if (stdinData)
            close(inPipe[1]);
        fprintf(stderr, "ra: curl could not be started: %s\n", strerror(err));
        return false;
    }
    if (stdinData)
    {
        // (bodies are small: login, award and session requests are well under a pipe's buffer)
        WriteAll(inPipe[1], stdinData->data(), stdinData->size());
        close(inPipe[1]);
    }
    char buf[16384];
    for (;;)
    {
        const ssize_t n = read(outPipe[0], buf, sizeof(buf));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        out.append(buf, (size_t)n);
        if (out.size() > (64u << 20))
        {
            // no answer of this API is that large: something is wrong, stop it
            kill(pid, SIGKILL);
            break;
        }
    }
    close(outPipe[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    {
        // reaped: the pid may be reused from here on, Abort must not see it
        std::lock_guard<std::mutex> lock(ChildLock);
        Children.erase(pid);
    }
    if (WIFEXITED(status))
        exitCode = WEXITSTATUS(status);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

void RaTransport::Exchange(const RaHttpRequest& req, RaHttpResponse& out)
{
    out = RaHttpResponse {};
    if (Aborted.load(std::memory_order_acquire))
    {
        out.Error = "stopped";
        return;
    }
    if (!NetworkAllowed())
    {
        out.Error = "network off (ra_test_net=0)";
        return;
    }
    if (FakeServer)
    {
        FakeServer->Answer(req, out);
        return;
    }
    const std::string timeout = std::to_string(std::max(5, req.TimeoutS));
    std::vector<std::string> args = {
        kCurl, "-s", "-L", "--proto", "=https", "--proto-redir", "=https", "--connect-timeout", "10", "--max-time", timeout,
        "-A", UserAgent, "-w", std::string(kStatusMark) + "%{http_code}",
    };
    std::string post;
    const bool isPost = !req.Post.empty();
    if (isPost)
    {
        args.push_back("-H");
        args.push_back("Content-Type: " + (req.ContentType.empty() ? std::string("application/x-www-form-urlencoded")
                                                                  : req.ContentType));
        // the body from stdin: credentials never sit on a command line
        args.push_back("--data-binary");
        args.push_back("@-");
        post = req.Post;
    }
    args.push_back("--");
    args.push_back(req.Url);
    std::string raw;
    int code = -1;
    const int64_t t0 = MonoMs();
    const bool exited = RunCurl(args, isPost ? &post : nullptr, raw, code);
    Wipe(post);
    const size_t mark = raw.rfind(kStatusMark);
    int status = 0;
    if (mark != std::string::npos)
    {
        status = atoi(raw.c_str() + mark + strlen(kStatusMark));
        raw.resize(mark);
    }
    if (exited && status > 0)
    {
        out.Reached = true;
        out.Status = status;
        out.Body = std::move(raw);
    }
    else
    {
        char why[112];
        snprintf(why, sizeof(why), "curl exit %d%s, http %03d, %lld ms", code, code == 127 ? " (not started)" : "", status,
                 (long long)(MonoMs() - t0));
        out.Error = why;
    }
}

std::vector<bool> RaTransport::FetchFiles(const std::vector<std::string>& urls, const std::vector<std::string>& paths,
                                          int timeoutS)
{
    std::vector<bool> ok(urls.size(), false);
    if (urls.empty() || urls.size() != paths.size() || Aborted.load(std::memory_order_acquire) || !NetworkAllowed())
        return ok;
    if (FakeServer)
    {
        for (size_t i = 0; i < urls.size(); i++)
            ok[i] = FakeServer->WriteImage(urls[i], paths[i]);
        return ok;
    }
    std::vector<std::string> args = {
        kCurl, "-s", "-L", "--proto", "=https", "--proto-redir", "=https", "--fail", "--connect-timeout", "10", "--max-time",
        std::to_string(std::max(10, timeoutS)), "-A", UserAgent,
    };
    for (size_t i = 0; i < urls.size(); i++)
    {
        unlink(paths[i].c_str());
        args.push_back("-o");
        args.push_back(paths[i]);
        args.push_back(urls[i]);
    }
    std::string raw;
    int code = -1;
    if (!RunCurl(args, nullptr, raw, code))
        fprintf(stderr, "ra: pictures: curl exit %d%s\n", code, code == 127 ? " (not started)" : "");
    for (size_t i = 0; i < paths.size(); i++)
    {
        // a picture, not an error page or half a file
        unsigned char head[8] = {};
        const int fd = open(paths[i].c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            continue;
        const ssize_t n = read(fd, head, sizeof(head));
        struct stat st {};
        fstat(fd, &st);
        close(fd);
        const bool png = n == 8 && head[0] == 0x89 && head[1] == 'P' && head[2] == 'N' && head[3] == 'G';
        const bool jpeg = n >= 3 && head[0] == 0xFF && head[1] == 0xD8 && head[2] == 0xFF;
        ok[i] = (png || jpeg) && st.st_size > 32;
        if (!ok[i])
            unlink(paths[i].c_str());
    }
    return ok;
}

// ---- the fake server ----

namespace
{

constexpr uint32_t kFakeGameId = 9100000;
constexpr const char* kFakeToken = "gammaosfaketoken0001";
constexpr const char* kMedia = "https://media.retroachievements.org";

struct FakeAchievement
{
    uint32_t Id;
    uint32_t Points;
    const char* Title;
    const char* Description;
    const char* MemAddr;
    const char* Type;
};

// The GammaOS RA test ROM (ratest) runs a 600 frame cycle and writes its tick (its frame within the cycle)
// into main RAM every frame (flat addresses, see ratest/arm9.c):
//   0x200000 u32 frame count    0x200004 u8 pulse, 1 only on tick 300
//   0x200008 u8 tick / 6       0x20000C u8 1 on ticks 100-199, 0x20000D 1 on tick 199
//   0x20000E u8 1 on 400-449    0x20000F u8 never 1
//   0x200010 u8 1 on tick 200, 2 on tick 260    0x200014 u32 the cycle's score
//   0x200018 u32 the cycle      data TCM 0x100 (flat 0x1000100) 0x5A from tick 50
const FakeAchievement kFakeSet[] = {
    {9100001, 5, "One frame pulse", "The pulse that lasts one frame", "0xH200004=1", ""},
    {9100002, 5, "Rising edge", "The pulse seen against the frame before it", "d0xH200004=0_0xH200004=1", ""},
    {9100003, 10, "Three pulses", "The pulse three times (hit count)", "0xH200004=1.3.", ""},
    {9100004, 10, "Count to 90", "The counter reaches 90 (measured)", "M:0xH200008>=90", "progression"},
    {9100005, 10, "Challenge won", "A primed challenge that ends in its unlock", "0xH20000C=1_T:0xH20000D=1", ""},
    {9100006, 10, "Challenge lost", "A primed challenge that never unlocks", "0xH20000E=1_T:0xH20000F=1", "missable"},
    {9100007, 5, "Data TCM", "A value only the data TCM holds", "0xH1000100=90", ""},
    {9100008, 5, "Unsupported address", "Reads an address the DS map does not back", "0xH500000=1", ""},
    {9100009, 25, "Five pulses", "The pulse five times (for the offline queue)", "0xH200004=1.5.", "win_condition"},
};
constexpr uint32_t kFakeBoard = 9100101;

bool FakeValidated()
{
    const char* e = getenv("MELONDS_NANO_RA_FAKE_VALIDATED");
    return e && e[0] == '1';
}

std::string FakeBadgeUrl(uint32_t id, bool locked)
{
    char b[96];
    snprintf(b, sizeof(b), "%s/Badge/%05u%s.png", kMedia, id % 100000, locked ? "_lock" : "");
    return b;
}

std::string Now14()
{
    return std::to_string((long long)time(nullptr));
}

}

RaFakeServer::RaFakeServer(const std::string& dir) : Dir(dir)
{
    mkdir(Dir.c_str(), 0700);
    if (const char* e = getenv("MELONDS_NANO_RA_FAKE_REFUSE"))
    {
        std::string list = e;
        for (size_t at = 0; at < list.size();)
        {
            size_t end = list.find(',', at);
            if (end == std::string::npos)
                end = list.size();
            const uint32_t id = (uint32_t)strtoul(list.substr(at, end - at).c_str(), nullptr, 10);
            if (id)
                Refuse.insert(id);
            at = end + 1;
        }
    }
    Load();
    fprintf(stderr, "ra fake: the fake server answers (state in %s, %zu softcore and %zu hardcore unlocks)\n",
            Dir.c_str(), Softcore.size(), Hardcore.size());
}

void RaFakeServer::Load()
{
    FILE* f = fopen((Dir + "/state").c_str(), "r");
    if (!f)
    {
        Score = 100;
        SoftcoreScore = 40;
        return;
    }
    char line[256];
    while (fgets(line, sizeof(line), f))
    {
        unsigned a = 0, b = 0;
        char user[64] = {};
        int s = 0;
        if (sscanf(line, "s %u", &a) == 1)
            Softcore.insert(a);
        else if (sscanf(line, "h %u", &a) == 1)
            Hardcore.insert(a);
        else if (sscanf(line, "score %u %u", &a, &b) == 2)
        {
            Score = a;
            SoftcoreScore = b;
        }
        else if (sscanf(line, "lb %u %63s %d", &a, user, &s) == 3)
            Boards[a].push_back({user, s});
    }
    fclose(f);
}

void RaFakeServer::Save()
{
    const std::string path = Dir + "/state", tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f)
        return;
    fprintf(f, "score %u %u\n", Score, SoftcoreScore);
    for (uint32_t id : Softcore)
        fprintf(f, "s %u\n", id);
    for (uint32_t id : Hardcore)
        fprintf(f, "h %u\n", id);
    for (auto& b : Boards)
        for (auto& e : b.second)
            fprintf(f, "lb %u %s %d\n", b.first, e.first.c_str(), e.second);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    rename(tmp.c_str(), path.c_str());
}

std::string RaFakeServer::SetJson()
{
    std::string ach;
    for (const FakeAchievement& a : kFakeSet)
    {
        char badge[16];
        snprintf(badge, sizeof(badge), "%05u", a.Id % 100000);
        if (!ach.empty())
            ach += ",";
        // (MELONDS_NANO_RA_FAKE_CHANGE=id: that achievement's logic as if it was edited since)
        std::string mem = a.MemAddr;
        if (const char* ch = getenv("MELONDS_NANO_RA_FAKE_CHANGE"); ch && strtoul(ch, nullptr, 10) == a.Id)
            mem += "_0xH20000F=0";
        ach += "{\"ID\":" + std::to_string(a.Id) + ",\"Title\":" + Json(a.Title) + ",\"Description\":" +
               Json(a.Description) + ",\"Flags\":3,\"Points\":" + std::to_string(a.Points) + ",\"MemAddr\":" +
               Json(mem) + ",\"Author\":\"GammaOS\",\"BadgeName\":\"" + badge +
               "\",\"Created\":1763078400,\"Modified\":1763078400,\"Type\":" + Json(a.Type) +
               ",\"Rarity\":42.5,\"RarityHardcore\":12.5,\"BadgeURL\":" + Json(FakeBadgeUrl(a.Id, false)) +
               ",\"BadgeLockedURL\":" + Json(FakeBadgeUrl(a.Id, true)) + "}";
    }
    // like the real server for a client it does not know: its warning entry in the set
    // (MELONDS_NANO_RA_FAKE_VALIDATED=1: a validated client, no such entry)
    if (!FakeValidated())
        ach += ",{\"ID\":101000001,\"Title\":\"Warning: Unknown Emulator\",\"Description\":"
               "\"Hardcore unlocks cannot be earned using this emulator.\",\"Flags\":3,\"Points\":0,"
               "\"MemAddr\":\"1=1.300.\",\"Author\":\"\",\"BadgeName\":\"00000\",\"Created\":1763078400,"
               "\"Modified\":1763078400,\"Type\":\"\",\"Rarity\":0,\"RarityHardcore\":0,\"BadgeURL\":" +
               Json(FakeBadgeUrl(0, false)) + ",\"BadgeLockedURL\":" + Json(FakeBadgeUrl(0, true)) + "}";
    const std::string board = "{\"ID\":" + std::to_string(kFakeBoard) +
                              ",\"Title\":\"Cycle race\",\"Description\":\"The score of a cycle\","
                              "\"Mem\":\"STA:0xH200010=1::CAN:0xH20000F=1::SUB:0xH200010=2::VAL:0xX200014\","
                              "\"Format\":\"SCORE\",\"LowerIsBetter\":false,\"Hidden\":false}";
    const std::string icon = std::string(kMedia) + "/Images/091000.png";
    const std::string rp = "Format:Num\nFormatType=VALUE\n\nDisplay:\nGammaOS RA test, cycle @Num(0xX200018)\n";
    return "{\"Success\":true,\"GameId\":" + std::to_string(kFakeGameId) +
           ",\"Title\":\"GammaOS RA test\",\"ConsoleId\":18,\"ImageIconUrl\":" + Json(icon) +
           ",\"RichPresenceGameId\":" + std::to_string(kFakeGameId) + ",\"RichPresencePatch\":" + Json(rp) +
           ",\"Sets\":[{\"AchievementSetId\":" + std::to_string(kFakeGameId) + ",\"GameId\":" +
           std::to_string(kFakeGameId) + ",\"Title\":\"GammaOS RA test\",\"Type\":\"core\",\"ImageIconUrl\":" +
           Json(icon) + ",\"Achievements\":[" + ach + "],\"Leaderboards\":[" + board + "]}]}";
}

void RaFakeServer::Answer(const RaHttpRequest& req, RaHttpResponse& out)
{
    std::lock_guard<std::mutex> lock(Lock);
    out.Reached = true;
    out.Status = 200;
    // (a little like the network: the server takes its time)
    usleep(40000);
    if (req.Url.find("dorequest.php") == std::string::npos)
    {
        out.Status = 404;
        out.Body = "not found";
        return;
    }
    const RaForm f = RaForm::Parse(req.Post);
    const std::string r = f.Get("r"), user = f.Get("u");
    auto pointsOf = [](uint32_t id) -> uint32_t
    {
        for (const FakeAchievement& a : kFakeSet)
            if (a.Id == id)
                return a.Points;
        return 0;
    };
    if (r == "login2")
    {
        const bool good = !f.Get("p").empty() || f.Get("t") == kFakeToken;
        if (!good)
        {
            out.Status = 401;
            out.Body = "{\"Success\":false,\"Error\":\"Invalid User/Password combination. Please try again\",\"Code\":\"invalid_credentials\"}";
            return;
        }
        out.Body = "{\"Success\":true,\"User\":" + Json(user) + ",\"Token\":\"" + kFakeToken + "\",\"Score\":" +
                   std::to_string(Score) + ",\"SoftcoreScore\":" + std::to_string(SoftcoreScore) +
                   ",\"Messages\":0,\"AvatarUrl\":" + Json(std::string(kMedia) + "/UserPic/" + user + ".png") + "}";
    }
    else if (r == "achievementsets")
        out.Body = SetJson();
    else if (r == "startsession")
    {
        std::string hc, sc;
        const std::string when = Now14();
        for (uint32_t id : Hardcore)
            hc += (hc.empty() ? "" : ",") + std::string("{\"ID\":") + std::to_string(id) + ",\"When\":" + when + "}";
        for (uint32_t id : Softcore)
            sc += (sc.empty() ? "" : ",") + std::string("{\"ID\":") + std::to_string(id) + ",\"When\":" + when + "}";
        // (the real server lists its warning entry among the softcore unlocks)
        if (!FakeValidated())
            sc += (sc.empty() ? "" : ",") + std::string("{\"ID\":101000001,\"When\":") + when + "}";
        out.Body = "{\"Success\":true,\"HardcoreUnlocks\":[" + hc + "],\"Unlocks\":[" + sc + "],\"ServerNow\":" + when + "}";
    }
    else if (r == "ping")
        out.Body = "{\"Success\":true}";
    else if (r == "awardachievement")
    {
        const uint32_t id = f.GetU32("a");
        const bool hard = f.GetU32("h") != 0;
        const uint32_t offset = f.GetU32("o");
        fprintf(stderr, "ra fake: award %u hardcore %d seconds since %u\n", id, hard ? 1 : 0, offset);
        if (FILE* lf = fopen((Dir + "/awards.log").c_str(), "a"))
        {
            fprintf(lf, "%lld award %u h%d o%u\n", (long long)time(nullptr), id, hard ? 1 : 0, offset);
            fclose(lf);
        }
        auto remaining = [&]()
        {
            uint32_t n = 0;
            for (const FakeAchievement& a : kFakeSet)
                n += (hard ? Hardcore.count(a.Id) : Softcore.count(a.Id)) ? 0 : 1;
            return n;
        };
        if (!pointsOf(id) || Refuse.count(id))
        {
            out.Body = "{\"Success\":false,\"Error\":\"Unpromoted achievements cannot be unlocked.\",\"Code\":\"access_denied\"}";
            out.Status = Refuse.count(id) ? 403 : 404;
            return;
        }
        const bool had = hard ? Hardcore.count(id) != 0 : Softcore.count(id) != 0;
        if (!had)
        {
            if (hard)
            {
                Hardcore.insert(id);
                Score += pointsOf(id);
            }
            Softcore.insert(id);
            if (!hard)
                SoftcoreScore += pointsOf(id);
            Save();
        }
        out.Body = std::string("{\"Success\":") + (had ? "false,\"Error\":\"User already has this achievement unlocked.\"" : "true") +
                   ",\"Score\":" + std::to_string(Score) + ",\"SoftcoreScore\":" + std::to_string(SoftcoreScore) +
                   ",\"AchievementID\":" + std::to_string(id) + ",\"AchievementsRemaining\":" + std::to_string(remaining()) + "}";
    }
    else if (r == "submitlbentry")
    {
        const uint32_t id = f.GetU32("i");
        const int32_t score = (int32_t)strtol(f.Get("s").c_str(), nullptr, 10);
        fprintf(stderr, "ra fake: leaderboard %u score %d\n", id, score);
        auto& entries = Boards[id];
        if (entries.empty())
            entries = {{"alpha", 1000}, {"beta", 140}, {"gamma", 14}};
        int32_t best = score;
        bool found = false;
        for (auto& e : entries)
            if (e.first == user)
            {
                e.second = std::max(e.second, score);
                best = e.second;
                found = true;
            }
        if (!found)
            entries.push_back({user, score});
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        Save();
        uint32_t rank = 1;
        std::string top;
        for (size_t i = 0; i < entries.size(); i++)
        {
            if (entries[i].first == user)
                rank = (uint32_t)i + 1;
            if (i < 3)
                top += (top.empty() ? "" : ",") + std::string("{\"User\":") + Json(entries[i].first) + ",\"Rank\":" +
                       std::to_string(i + 1) + ",\"Score\":" + std::to_string(entries[i].second) + "}";
        }
        out.Body = "{\"Success\":true,\"Response\":{\"Score\":" + std::to_string(score) + ",\"BestScore\":" +
                   std::to_string(best) + ",\"RankInfo\":{\"Rank\":" + std::to_string(rank) + ",\"NumEntries\":\"" +
                   std::to_string(entries.size()) + "\"},\"TopEntries\":[" + top + "]}}";
    }
    else if (r == "lbinfo")
    {
        const uint32_t id = f.GetU32("i"), skip = f.GetU32("o"), count = std::max(1u, f.GetU32("c"));
        auto& entries = Boards[id];
        if (entries.empty())
            entries = {{"alpha", 1000}, {"beta", 140}, {"gamma", 14}};
        std::string list;
        for (uint32_t i = skip; i < entries.size() && i < skip + count; i++)
            list += (list.empty() ? "" : ",") + std::string("{\"User\":") + Json(entries[i].first) + ",\"Rank\":" +
                    std::to_string(i + 1) + ",\"Index\":" + std::to_string(i + 1) + ",\"Score\":" +
                    std::to_string(entries[i].second) + ",\"DateSubmitted\":1763078400}";
        out.Body = "{\"Success\":true,\"LeaderboardData\":{\"LBID\":" + std::to_string(id) +
                   ",\"LBFormat\":\"SCORE\",\"LowerIsBetter\":0,\"LBTitle\":\"Cycle race\",\"LBDesc\":\"The score of a cycle\","
                   "\"LBMem\":\"\",\"GameID\":" + std::to_string(kFakeGameId) +
                   ",\"LBAuthor\":\"GammaOS\",\"LBCreated\":\"2026-11-14 00:00:00\",\"LBUpdated\":\"2026-11-14 00:00:00\","
                   "\"Entries\":[" + list + "],\"TotalEntries\":" + std::to_string(entries.size()) + "}}";
    }
    else
    {
        out.Body = "{\"Success\":false,\"Error\":\"Unknown request\"}";
        out.Status = 400;
    }
}

bool RaFakeServer::WriteImage(const std::string& url, const std::string& path)
{
    // a 64x64 badge: a colour from the file's name, a darker frame
    uint32_t h = 2166136261u;
    for (char c : url)
        h = (h ^ (uint8_t)c) * 16777619u;
    Picture pic;
    pic.W = pic.H = 64;
    pic.Rgba.resize(64 * 64 * 4);
    const bool locked = url.find("_lock") != std::string::npos;
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++)
        {
            uint8_t* p = &pic.Rgba[(y * 64 + x) * 4];
            const bool edge = x < 4 || y < 4 || x >= 60 || y >= 60;
            const bool mark = ((x / 8) + (y / 8)) % 2 == 0;
            uint8_t r = (uint8_t)(h & 0xFF), g = (uint8_t)((h >> 8) & 0xFF), b = (uint8_t)((h >> 16) & 0xFF);
            if (locked)
                r = g = b = (uint8_t)((r + g + b) / 3);
            const int k = edge ? 2 : mark ? 1 : 0;
            p[0] = (uint8_t)(r >> k);
            p[1] = (uint8_t)(g >> k);
            p[2] = (uint8_t)(b >> k);
            p[3] = 255;
        }
    return WritePng(path, pic);
}

}
