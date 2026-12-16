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

// HTTPS for RetroAchievements: the device's curl (/system/bin/curl, BoringSSL and the
// system CA store, the same transport drastic-nano uses), so no TLS code lives in
// melonds-nano.
//
// curl is started with posix_spawn in vfork mode: this process maps a large address
// space (the JIT's fast memory, Vulkan, the savestate buffer, the mapped ROM), and a
// fork would copy its page tables under the mmap lock and leave every private page
// copy-on-write for the emulation thread afterwards. With vfork nothing is copied. The
// child keeps only stdin, stdout and stderr (every other descriptor is closed on exec),
// gets an empty signal mask and normal scheduling.
//
// A POST body (it carries the password or the token) goes to curl through a pipe on
// its stdin, never on its command line or in a file; the answer comes back on its
// stdout followed by the HTTP status. Every call has a connect timeout and an overall
// one, and Abort() ends a running curl at once (game exit).
//
// Calls block: they are made on melonds-nano's RA helper threads, never on the
// emulation thread.
//
// Test switches: sys.gammaos.melonds_nano.ra_test_net=0 makes every call fail as a
// network failure (no curl runs); the fake server (MELONDS_NANO_RA_FAKE=1) answers
// dorequest.php calls locally with a synthetic set for the GammaOS RA test ROM
// (ratest, see its arm9.c) and keeps its own state under <private root>/ra/fake.

#ifndef MELONDS_NANO_RATRANSPORT_H
#define MELONDS_NANO_RATRANSPORT_H

#include <sys/types.h>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace MelonNano
{

struct RaHttpRequest
{
    std::string Url;
    std::string Post;           // empty: a GET
    std::string ContentType;
    int TimeoutS = 30;          // the whole transfer
};

struct RaHttpResponse
{
    bool Reached = false;       // a server answered (any HTTP status)
    int Status = 0;             // the HTTP status, 0 when nothing answered
    std::string Body;
    std::string Error;          // why nothing answered (for the log)
};

// the parameters of a dorequest.php body ("r=login2&u=...")
struct RaForm
{
    std::map<std::string, std::string> Fields;
    static RaForm Parse(const std::string& body);
    std::string Get(const std::string& key) const;
    uint32_t GetU32(const std::string& key) const;
};

class RaFakeServer;

class RaTransport
{
public:
    RaTransport();
    ~RaTransport();

    // userAgent: the full User-Agent header. fakeDir: not empty = the fake server
    // answers everything, keeping its state in that folder
    void Init(const std::string& userAgent, const std::string& fakeDir);
    bool Fake() const { return FakeServer != nullptr; }

    // one request, on the calling helper thread
    void Exchange(const RaHttpRequest& req, RaHttpResponse& out);

    // Downloads files with one curl (one connection for the lot): urls[i] into
    // paths[i]. ok[i] tells which arrived whole (a PNG or JPEG, not an error page)
    std::vector<bool> FetchFiles(const std::vector<std::string>& urls, const std::vector<std::string>& paths,
                                 int timeoutS);

    // ends a running curl and refuses every call from now on
    void Abort();

    // sys.gammaos.melonds_nano.ra_test_net=0: the network is "down"
    void SetNetworkAllowed(bool allowed) { NetAllowed.store(allowed, std::memory_order_relaxed); }
    bool NetworkAllowed() const { return NetAllowed.load(std::memory_order_relaxed); }

private:
    // runs curl with args; stdinData (when not null) is written to its stdin; its
    // stdout lands in out. False when it could not be started or did not exit 0
    bool RunCurl(const std::vector<std::string>& args, const std::string* stdinData, std::string& out,
                 int& exitCode);

    std::string UserAgent;
    std::unique_ptr<RaFakeServer> FakeServer;
    std::atomic<bool> NetAllowed {true};
    std::atomic<bool> Aborted {false};
    std::mutex ChildLock;           // the running children, so Abort can end them
    std::set<pid_t> Children;
};

// The fake server: a stand-in for retroachievements.org for the tests. Answers login2
// (any password, a fixed token), achievementsets (the synthetic set below, for any
// hash), startsession, ping, awardachievement (remembers unlocks, says "User already
// has" for a repeat, refuses ids in MELONDS_NANO_RA_FAKE_REFUSE=id,id), submitlbentry
// (a rank among a few made up entries), lbinfo, and images (a generated PNG badge).
// Its unlocks and scores live in <dir>/state, so a replay in a later run meets them;
// Like the real server for a client it does not know, the set carries the warning entry
// 101000001 "Warning: Unknown Emulator" (MELONDS_NANO_RA_FAKE_VALIDATED=1: a validated client,
// no entry). MELONDS_NANO_RA_FAKE_CHANGE=id serves that achievement with changed logic (held back
// at a replay). The fake runs keep their login, cache and queue in <private root>/ra-fake.
class RaFakeServer
{
public:
    explicit RaFakeServer(const std::string& dir);
    void Answer(const RaHttpRequest& req, RaHttpResponse& out);
    // a badge picture for a file download
    bool WriteImage(const std::string& url, const std::string& path);
    static std::string SetJson();      // the synthetic set (also used by the tests on the host)

private:
    void Load();
    void Save();
    std::string Dir;
    std::mutex Lock;
    std::set<uint32_t> Softcore, Hardcore;
    std::map<uint32_t, std::vector<std::pair<std::string, int32_t>>> Boards;
    uint32_t Score = 0, SoftcoreScore = 0;
    std::set<uint32_t> Refuse;
};

}

#endif // MELONDS_NANO_RATRANSPORT_H
