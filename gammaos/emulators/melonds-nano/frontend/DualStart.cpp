/*
    Copyright 2026 GammaOS

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.
*/

// A two-player session by inputs started from the Netplay page, see DualStart.h.

#include "DualStart.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#include "UserDirs.h"
#include "frontend.h"

namespace MelonNano
{
namespace DualStart
{
namespace
{

constexpr uint32_t kMagic = 0x434E4447;   // "GDNC"
// what both ends of a card exchange must speak (raised with DualNet's protocol)
constexpr uint32_t kCardProtocol = 2;
constexpr int kPort = 7070;

enum MsgType : uint32_t
{
    Msg_Card = 1,
    Msg_Have = 2,           // u8: 1 the sender has the receiver's game, 2 it has not
    Msg_Start = 3,          // host: the two-player session starts now
    Msg_Wireless = 4,       // host: the session stays local wireless (more consoles joined)
};

long long NowMs()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

uint64_t Mix(uint64_t h, const void* data, size_t len)
{
    const uint8_t* p = (const uint8_t*)data;
    size_t i = 0;
    for (; i + 8 <= len; i += 8)
    {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    for (; i < len; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

struct Card
{
    uint32_t Protocol = 0;
    char Version[16] = {};
    bool Capable = false, Dsi = false;
    uint32_t Code = 0, Len = 0;
    uint64_t Print = 0, Bios = 0;
    char Name[32] = {};
    bool Heavy = false;     // its game's captures are too heavy for a session by inputs (HeavyCaptures)
};

std::vector<uint8_t> CardBody(const Card& c)
{
    std::vector<uint8_t> b(4 + 16 + 2 + 4 + 4 + 8 + 8 + 32 + 1);
    uint8_t* p = b.data();
    memcpy(p, &c.Protocol, 4); p += 4;
    memcpy(p, c.Version, 16); p += 16;
    *p++ = c.Capable ? 1 : 0;
    *p++ = c.Dsi ? 1 : 0;
    memcpy(p, &c.Code, 4); p += 4;
    memcpy(p, &c.Len, 4); p += 4;
    memcpy(p, &c.Print, 8); p += 8;
    memcpy(p, &c.Bios, 8); p += 8;
    memcpy(p, c.Name, 32); p += 32;
    *p = c.Heavy ? 1 : 0;
    return b;
}

bool ParseCard(const std::vector<uint8_t>& b, Card& c)
{
    if (b.size() < 78)
        return false;
    const uint8_t* p = b.data();
    memcpy(&c.Protocol, p, 4); p += 4;
    memcpy(c.Version, p, 16); p += 16;
    c.Version[15] = 0;
    c.Capable = *p++ != 0;
    c.Dsi = *p++ != 0;
    memcpy(&c.Code, p, 4); p += 4;
    memcpy(&c.Len, p, 4); p += 4;
    memcpy(&c.Print, p, 8); p += 8;
    memcpy(&c.Bios, p, 8); p += 8;
    memcpy(c.Name, p, 32);
    c.Name[31] = 0;
    p += 32;
    c.Heavy = b.size() >= 79 && *p != 0;
    return true;
}

bool SendAll(int fd, const void* data, size_t len)
{
    const uint8_t* p = (const uint8_t*)data;
    while (len > 0)
    {
        const ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

bool SendMsg(int fd, uint32_t type, const std::vector<uint8_t>& body)
{
    const uint32_t head[3] = {kMagic, type, (uint32_t)body.size()};
    return SendAll(fd, head, sizeof(head)) && (body.empty() || SendAll(fd, body.data(), body.size()));
}

bool RecvAll(int fd, void* data, size_t len, int timeoutMs)
{
    uint8_t* p = (uint8_t*)data;
    const long long until = NowMs() + timeoutMs;
    while (len > 0)
    {
        const long long left = until - NowMs();
        if (left <= 0)
            return false;
        pollfd pf {fd, POLLIN, 0};
        const int r = poll(&pf, 1, (int)left);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        const ssize_t n = recv(fd, p, len, 0);
        if (n < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (n <= 0)
            return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

bool RecvMsg(int fd, uint32_t& type, std::vector<uint8_t>& body)
{
    uint32_t head[3];
    if (!RecvAll(fd, head, sizeof(head), 3000) || head[0] != kMagic || head[2] > 4096)
        return false;
    type = head[1];
    body.resize(head[2]);
    return head[2] == 0 || RecvAll(fd, body.data(), head[2], 3000);
}

// One other console's side of the exchange
struct Peer
{
    int Fd = -1;
    unsigned Address = 0;           // host byte order
    bool HasCard = false;
    Card Their;
    int TheyHave = 0;               // 0 not said yet, 1 they have this console's game, 2 not
    int IHave = 0;                  // the same for theirs, here (FindGame, or the same game)
    std::string TheirPath;          // where theirs is on this console ("" the same game)
};

std::mutex sMu;
Game sGame;

// ---- what this console has seen of its game's captures (HeavyCaptures) ----
// One line a game in the private root: code, print, frames and frames that took a scene, in
// single play and in sessions
struct CaptureLoad
{
    uint64_t SoloFrames = 0, SoloHeavy = 0, SessFrames = 0, SessHeavy = 0;
};
CaptureLoad sLoad;          // this game's, as read at SetGame and counted since
bool sLoadRead = false, sLoadChanged = false;
bool sHeavy = false;        // (under sMu) HeavyCaptures, from sLoad

constexpr const char* kLoadFile = "capture_load.txt";
// single play counts after ten minutes, a session after one; the counts halve past an hour
constexpr uint64_t kSoloMin = 36000, kSessMin = 3600, kHalveAt = 216000;

bool HeavyFrom(const CaptureLoad& l)
{
    return (l.SessFrames >= kSessMin && l.SessHeavy * 2 >= l.SessFrames) || (l.SoloFrames >= kSoloMin && l.SoloHeavy * 2 >= l.SoloFrames);
}
bool sHosting = false;
bool sJoined = false;
unsigned sHostAddress = 0;
int sListen = -1;
std::vector<Peer> sPeers;
bool sStartCame = false;        // joiner: the host started the session
std::atomic<bool> sStartFlag {false};   // (the same, looked at once a frame without the lock)
bool sWirelessSaid = false;     // joiner: the host said the session stays local wireless
std::thread sThread;
std::atomic<bool> sRun {false};
int sWakePipe[2] = {-1, -1};

// the relaunch
bool sArmed = false;
std::vector<std::pair<std::string, std::string>> sSetEnv;   // value "" with unset: removed
std::vector<std::string> sUnsetEnv;

Card MyCard()
{
    Card c;
    c.Protocol = kCardProtocol;
    snprintf(c.Version, sizeof(c.Version), "%s", MELONDS_NANO_VERSION_STRING);
    c.Capable = Capable();
    c.Dsi = sGame.Dsi;
    c.Code = sGame.Code;
    c.Len = sGame.Len;
    c.Print = sGame.Print;
    c.Bios = sGame.BiosPrint;
    c.Heavy = sHeavy;
    // (the console's name: model and the end of the serial, as the Netplay page shows it)
    char model[PROP_VALUE_MAX] = {}, serial[PROP_VALUE_MAX] = {};
    __system_property_get("ro.product.vendor.model", model);
    if (!model[0])
        __system_property_get("ro.product.model", model);
    __system_property_get("ro.serialno", serial);
    const size_t n = strlen(serial);
    snprintf(c.Name, sizeof(c.Name), "%.15s%s%s", model[0] ? model : "GammaOS", n >= 4 ? " " : "", n >= 4 ? serial + n - 4 : "");
    return c;
}

// the other's game on this console: the same game, or found in the ROM folders (off the lock:
// the files are read)
void LookForTheirs(Peer& p)
{
    Card their;
    {
        std::lock_guard<std::mutex> lk(sMu);
        their = p.Their;
        if (their.Print == sGame.Print && their.Len == sGame.Len)
        {
            p.IHave = 1;
            p.TheirPath.clear();
            return;
        }
    }
    const std::string found = FindGame(their.Code, their.Print, their.Len);
    fprintf(stderr, "dualstart: the other console's game (%.4s): %s\n", (const char*)&their.Code,
            found.empty() ? "not on this console" : found.c_str());
    std::lock_guard<std::mutex> lk(sMu);
    p.IHave = found.empty() ? 2 : 1;
    p.TheirPath = found;
}

void ClosePeer(Peer& p)
{
    if (p.Fd >= 0)
        close(p.Fd);
    p.Fd = -1;
}

// a message from a peer (the thread, sMu not held)
void TakeMsg(Peer& p, uint32_t type, const std::vector<uint8_t>& body)
{
    if (type == Msg_Card)
    {
        Card c;
        if (!ParseCard(body, c))
            return;
        {
            std::lock_guard<std::mutex> lk(sMu);
            p.Their = c;
            p.HasCard = true;
        }
        LookForTheirs(p);
        uint8_t iHave;
        {
            std::lock_guard<std::mutex> lk(sMu);
            iHave = (uint8_t)p.IHave;
        }
        std::vector<uint8_t> have(1, iHave);
        // (the host answers a card with its own; both then say whether they have the other's game)
        if (sHosting)
            SendMsg(p.Fd, Msg_Card, CardBody(MyCard()));
        SendMsg(p.Fd, Msg_Have, have);
        fprintf(stderr, "dualstart: card of \"%s\": game %.4s, build %s, %s%s\n", c.Name, (const char*)&c.Code, c.Version,
                c.Capable ? "can run two DSes" : "cannot run two DSes", c.Dsi ? ", a DSi title" : "");
    }
    else if (type == Msg_Have && !body.empty())
    {
        std::lock_guard<std::mutex> lk(sMu);
        p.TheyHave = body[0] == 1 ? 1 : 2;
    }
    else if (type == Msg_Start)
    {
        std::lock_guard<std::mutex> lk(sMu);
        sStartCame = true;
        sStartFlag.store(true);
        fprintf(stderr, "dualstart: the host starts the two-player session\n");
    }
    else if (type == Msg_Wireless)
    {
        std::lock_guard<std::mutex> lk(sMu);
        sWirelessSaid = true;
    }
}

void Loop()
{
    pthread_setname_np(pthread_self(), "mn-dualstart");
    // (made by the emulation thread, real time: this one reads files and waits on sockets, an
    // ordinary thread on any core)
    {
        sched_param sp {};
        sched_setscheduler(0, SCHED_OTHER, &sp);
        cpu_set_t all;
        CPU_ZERO(&all);
        for (int c = 0; c < (int)sysconf(_SC_NPROCESSORS_CONF) && c < CPU_SETSIZE; c++)
            CPU_SET(c, &all);
        sched_setaffinity(0, sizeof(all), &all);
    }
    // the joiner reaches the host (it may be a moment before the host's listener is up)
    if (sJoined)
    {
        Peer p;
        {
            std::lock_guard<std::mutex> lk(sMu);
            p.Address = sHostAddress;
        }
        const long long until = NowMs() + 5000;
        while (sRun.load() && NowMs() < until)
        {
            const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
            sockaddr_in a {};
            a.sin_family = AF_INET;
            a.sin_port = htons(kPort);
            a.sin_addr.s_addr = htonl(p.Address);
            if (fd >= 0 && connect(fd, (const sockaddr*)&a, sizeof(a)) == 0)
            {
                p.Fd = fd;
                break;
            }
            if (fd >= 0)
                close(fd);
            usleep(200 * 1000);
        }
        if (p.Fd < 0)
        {
            fprintf(stderr, "dualstart: the host takes no cards (an older build, or no two-player sessions there)\n");
            std::lock_guard<std::mutex> lk(sMu);
            sWirelessSaid = true;
            return;
        }
        const int one = 1;
        setsockopt(p.Fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        SendMsg(p.Fd, Msg_Card, CardBody(MyCard()));
        {
            std::lock_guard<std::mutex> lk(sMu);
            sPeers.push_back(p);
        }
    }
    while (sRun.load())
    {
        std::vector<pollfd> pf;
        pf.push_back({sWakePipe[0], POLLIN, 0});
        if (sListen >= 0)
            pf.push_back({sListen, POLLIN, 0});
        std::vector<int> fds;
        {
            std::lock_guard<std::mutex> lk(sMu);
            for (const Peer& p : sPeers)
                if (p.Fd >= 0)
                {
                    pf.push_back({p.Fd, POLLIN, 0});
                    fds.push_back(p.Fd);
                }
        }
        if (poll(pf.data(), pf.size(), 500) < 0 && errno != EINTR)
            break;
        if (pf[0].revents & POLLIN)
        {
            char c[16];
            if (read(sWakePipe[0], c, sizeof(c)) < 0) {}
        }
        size_t at = 1;
        if (sListen >= 0)
        {
            if (pf[at].revents & POLLIN)
            {
                sockaddr_in a {};
                socklen_t len = sizeof(a);
                const int fd = accept4(sListen, (sockaddr*)&a, &len, SOCK_CLOEXEC);
                if (fd >= 0)
                {
                    const int one = 1;
                    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
                    Peer p;
                    p.Fd = fd;
                    p.Address = ntohl(a.sin_addr.s_addr);
                    std::lock_guard<std::mutex> lk(sMu);
                    sPeers.push_back(p);
                    // (more than one other console: a local wireless session for everybody)
                    if (sPeers.size() > 1)
                        for (Peer& q : sPeers)
                            if (q.Fd >= 0)
                                SendMsg(q.Fd, Msg_Wireless, {});
                }
            }
            at++;
        }
        for (size_t i = 0; i < fds.size(); i++, at++)
        {
            if (!(pf[at].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
            Peer* p = nullptr;
            {
                std::lock_guard<std::mutex> lk(sMu);
                for (Peer& q : sPeers)
                    if (q.Fd == fds[i])
                        p = &q;
            }
            if (!p)
                continue;
            uint32_t type = 0;
            std::vector<uint8_t> body;
            if (!RecvMsg(p->Fd, type, body))
            {
                std::lock_guard<std::mutex> lk(sMu);
                ClosePeer(*p);
                sPeers.erase(std::remove_if(sPeers.begin(), sPeers.end(), [](const Peer& q) { return q.Fd < 0; }), sPeers.end());
                continue;
            }
            TakeMsg(*p, type, body);
        }
    }
}

void Wake()
{
    if (sWakePipe[1] >= 0)
        if (write(sWakePipe[1], "w", 1) < 0) {}
}

void StopThread()
{
    sRun.store(false);
    Wake();
    if (sThread.joinable())
        sThread.join();
    std::lock_guard<std::mutex> lk(sMu);
    for (Peer& p : sPeers)
        ClosePeer(p);
    sPeers.clear();
    if (sListen >= 0)
        close(sListen);
    sListen = -1;
    sHosting = sJoined = false;
    sStartCame = sWirelessSaid = false;
    sStartFlag.store(false);
}

void StartThread()
{
    if (sWakePipe[0] < 0 && pipe2(sWakePipe, O_CLOEXEC | O_NONBLOCK) != 0)
        sWakePipe[0] = sWakePipe[1] = -1;
    sRun.store(true);
    sThread = std::thread(Loop);
}

bool EndsWithNds(const std::string& name)
{
    if (name.size() < 4)
        return false;
    std::string ext = name.substr(name.size() - 4);
    for (char& c : ext)
        c = (char)tolower((unsigned char)c);
    return ext == ".nds";
}

// The folders the home lists DS games from: the game's own folder first, then ROMs/<nds alias> on
// the internal storage and on every volume (SD cards), each with one level of sub-folders
void RomFolders(std::vector<std::string>& out)
{
    static const char* const kAliases[] = {"nds", "NDS", "ds", "DS", "ndsi", "nintendods", "Nintendo DS"};
    auto add = [&](const std::string& d)
    {
        struct stat st {};
        if (stat(d.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
            return;
        for (const std::string& o : out)
            if (o == d)
                return;
        out.push_back(d);
    };
    const size_t slash = sGame.Path.find_last_of('/');
    if (slash != std::string::npos)
        add(sGame.Path.substr(0, slash));
    for (const char* a : kAliases)
        add(std::string("/data/media/0/ROMs/") + a);
    const char* const kVolumes[] = {"/storage", "/mnt/media_rw"};
    for (const char* v : kVolumes)
    {
        DIR* d = opendir(v);
        if (!d)
            continue;
        while (dirent* e = readdir(d))
        {
            const std::string name = e->d_name;
            if (name == "." || name == ".." || name == "self" || name == "emulated")
                continue;
            const std::string base = std::string(v) + "/" + name;
            for (const char* a : kAliases)
            {
                add(base + "/ROMs/" + a);
                add(base + "/roms/" + a);
                add(base + "/" + a);
            }
        }
        closedir(d);
    }
    // (one level of sub-folders)
    const size_t top = out.size();
    for (size_t i = 0; i < top; i++)
    {
        DIR* d = opendir(out[i].c_str());
        if (!d)
            continue;
        while (dirent* e = readdir(d))
        {
            if (e->d_name[0] == '.')
                continue;
            if (e->d_type == DT_DIR)
                add(out[i] + "/" + e->d_name);
        }
        closedir(d);
    }
}

} // namespace

void SetGame(const Game& g)
{
    CaptureLoad l;
    bool found = false;
    if (FILE* f = fopen(UserDirs::PrivateFile(kLoadFile).c_str(), "r"))
    {
        char line[160];
        while (fgets(line, sizeof(line), f))
        {
            unsigned code = 0;
            unsigned long long print = 0, a = 0, b = 0, c = 0, d = 0;
            if (sscanf(line, "%x %llx %llu %llu %llu %llu", &code, &print, &a, &b, &c, &d) == 6 && code == g.Code && print == g.Print)
            {
                l = {a, b, c, d};
                found = true;
            }
        }
        fclose(f);
    }
    std::lock_guard<std::mutex> lk(sMu);
    sGame = g;
    sLoad = l;
    sLoadRead = true;
    sHeavy = HeavyFrom(l);
    if (found)
        fprintf(stderr, "dualstart: this game's captures: %llu of %llu frames alone, %llu of %llu in sessions took a scene%s\n",
                (unsigned long long)l.SoloHeavy, (unsigned long long)l.SoloFrames, (unsigned long long)l.SessHeavy,
                (unsigned long long)l.SessFrames, sHeavy ? ": two-player sessions stay local wireless" : "");
}

void NoteFrame(bool heavy)
{
    std::lock_guard<std::mutex> lk(sMu);
    sLoad.SoloFrames++;
    sLoad.SoloHeavy += heavy ? 1 : 0;
    if (sLoad.SoloFrames >= kHalveAt)
    {
        sLoad.SoloFrames /= 2;
        sLoad.SoloHeavy /= 2;
    }
    sLoadChanged = true;
    if (sLoad.SoloFrames % 3600 == 0)
        sHeavy = HeavyFrom(sLoad);
}

void NoteSession(uint64_t frames, uint64_t heavy)
{
    std::lock_guard<std::mutex> lk(sMu);
    sLoad.SessFrames += frames;
    sLoad.SessHeavy += std::min(heavy, frames);
    while (sLoad.SessFrames >= kHalveAt)
    {
        sLoad.SessFrames /= 2;
        sLoad.SessHeavy /= 2;
    }
    sLoadChanged = true;
    const bool was = sHeavy;
    sHeavy = HeavyFrom(sLoad);
    if (sHeavy != was)
        fprintf(stderr, "dualstart: this game's captures: %llu of %llu frames in sessions took a scene: from now on %s\n",
                (unsigned long long)sLoad.SessHeavy, (unsigned long long)sLoad.SessFrames,
                sHeavy ? "two-player sessions stay local wireless" : "two-player sessions by inputs again");
}

bool HeavyCaptures()
{
    std::lock_guard<std::mutex> lk(sMu);
    return sHeavy;
}

void SaveNotes()
{
    CaptureLoad l;
    Game g;
    {
        std::lock_guard<std::mutex> lk(sMu);
        if (!sLoadRead || !sLoadChanged)
            return;
        l = sLoad;
        g = sGame;
        sLoadChanged = false;
    }
    // (every other game's line kept as it is, this game's written anew)
    const std::string path = UserDirs::PrivateFile(kLoadFile);
    std::vector<std::string> keep;
    if (FILE* f = fopen(path.c_str(), "r"))
    {
        char line[160];
        while (fgets(line, sizeof(line), f) && keep.size() < 4096)
        {
            unsigned code = 0;
            unsigned long long print = 0;
            if (sscanf(line, "%x %llx", &code, &print) == 2 && !(code == g.Code && print == g.Print))
                keep.push_back(line);
        }
        fclose(f);
    }
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f)
        return;
    for (const std::string& k : keep)
        fputs(k.c_str(), f);
    fprintf(f, "%08x %016llx %llu %llu %llu %llu\n", g.Code, (unsigned long long)g.Print, (unsigned long long)l.SoloFrames,
            (unsigned long long)l.SoloHeavy, (unsigned long long)l.SessFrames, (unsigned long long)l.SessHeavy);
    const bool ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    fclose(f);
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0)
        unlink(tmp.c_str());
}

uint64_t Print(const uint8_t* rom, uint32_t len)
{
    uint64_t h = Mix(0xCBF29CE484222325ull, &len, sizeof(len));
    h = Mix(h, rom, std::min<uint32_t>(len, 0x200));
    for (uint32_t off = 0x1000; off < len; off += 0x100000)
        h = Mix(h, rom + off, std::min<uint32_t>(0x1000, len - off));
    return h;
}

bool PrintFile(const std::string& path, uint32_t len, uint64_t& print)
{
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    uint8_t buf[0x1000];
    uint64_t h = Mix(0xCBF29CE484222325ull, &len, sizeof(len));
    bool ok = true;
    const uint32_t head = std::min<uint32_t>(len, 0x200);
    ok = pread(fd, buf, head, 0) == (ssize_t)head;
    h = Mix(h, buf, head);
    for (uint32_t off = 0x1000; ok && off < len; off += 0x100000)
    {
        const uint32_t n = std::min<uint32_t>(0x1000, len - off);
        ok = pread(fd, buf, n, off) == (ssize_t)n;
        h = Mix(h, buf, n);
    }
    close(fd);
    print = h;
    return ok;
}

std::string FindGame(uint32_t code, uint64_t print, uint32_t len)
{
    std::vector<std::string> dirs;
    {
        std::lock_guard<std::mutex> lk(sMu);
        RomFolders(dirs);
    }
    for (const std::string& dir : dirs)
    {
        DIR* d = opendir(dir.c_str());
        if (!d)
            continue;
        while (dirent* e = readdir(d))
        {
            if (!EndsWithNds(e->d_name))
                continue;
            const std::string path = dir + "/" + e->d_name;
            struct stat st {};
            if (stat(path.c_str(), &st) != 0 || (uint64_t)st.st_size != len)
                continue;
            const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
            uint32_t fileCode = 0;
            const bool read = fd >= 0 && pread(fd, &fileCode, 4, 0x0C) == 4;
            if (fd >= 0)
                close(fd);
            if (!read || fileCode != code)
                continue;
            uint64_t p = 0;
            if (PrintFile(path, len, p) && p == print)
            {
                closedir(d);
                return path;
            }
        }
        closedir(d);
    }
    return "";
}

bool Capable()
{
    char v[PROP_VALUE_MAX] = {};
    __system_property_get("persist.gammaos.melonds_nano.net_inputs", v);
    if (v[0] == '0')
        return false;
    if (sysconf(_SC_NPROCESSORS_CONF) < 4)
        return false;
    // (two DSes and their code caches: a console with less than about 1.4 GB stays with one)
    long kb = 0;
    if (FILE* f = fopen("/proc/meminfo", "r"))
    {
        char line[128];
        while (fgets(line, sizeof(line), f))
            if (sscanf(line, "MemTotal: %ld kB", &kb) == 1)
                break;
        fclose(f);
    }
    return kb >= 1400 * 1024;
}

void Hosting(bool on)
{
    if (!on)
    {
        if (sHosting)
            StopThread();
        return;
    }
    StopThread();
    const int ls = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a {};
    a.sin_family = AF_INET;
    a.sin_port = htons(kPort);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (ls < 0 || bind(ls, (const sockaddr*)&a, sizeof(a)) != 0 || listen(ls, 4) != 0)
    {
        fprintf(stderr, "dualstart: no cards taken (port %d: %s): sessions stay local wireless\n", kPort, strerror(errno));
        if (ls >= 0)
            close(ls);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(sMu);
        sListen = ls;
        sHosting = true;
    }
    StartThread();
}

void Joined(unsigned hostAddress)
{
    StopThread();
    {
        std::lock_guard<std::mutex> lk(sMu);
        sJoined = true;
        sHostAddress = hostAddress;
    }
    StartThread();
}

void Ended()
{
    StopThread();
}

Mode Current()
{
    std::lock_guard<std::mutex> lk(sMu);
    if (!sHosting && !sJoined)
        return Mode::None;
    if (sWirelessSaid || sPeers.size() > 1)
        return Mode::LocalWireless;
    if (sPeers.empty())
        return sJoined ? Mode::Checking : Mode::None;
    const Peer& p = sPeers[0];
    if (!p.HasCard || !p.IHave || !p.TheyHave)
        return Mode::Checking;
    const Card& t = p.Their;
    const bool ok = t.Protocol == kCardProtocol && strcmp(t.Version, MELONDS_NANO_VERSION_STRING) == 0 && t.Capable && Capable() &&
                    !t.Dsi && !sGame.Dsi && t.Bios == sGame.BiosPrint && p.IHave == 1 && p.TheyHave == 1 && !t.Heavy && !sHeavy;
    return ok ? Mode::TwoPlayer : Mode::LocalWireless;
}

std::string Why()
{
    std::lock_guard<std::mutex> lk(sMu);
    if (sPeers.size() != 1 || sWirelessSaid)
        return "";
    const Peer& p = sPeers[0];
    if (!p.HasCard || !p.IHave || !p.TheyHave)
        return "";
    const Card& t = p.Their;
    if (t.Protocol != kCardProtocol || strcmp(t.Version, MELONDS_NANO_VERSION_STRING) != 0)
        return "The other console has another melonds-nano version.";
    if (!t.Capable)
        return "The other console cannot run two DSes.";
    if (!Capable())
        return "This console cannot run two DSes.";
    if (t.Dsi || sGame.Dsi)
        return "DSi titles play over local wireless.";
    if (t.Bios != sGame.BiosPrint)
        return "The other console has other DS BIOS files.";
    if (p.IHave != 1 || p.TheyHave != 1)
        return t.Code == sGame.Code ? "The other console has another version of this game."
                                    : p.TheyHave != 1 ? "The other console does not have this game."
                                                      : "This console does not have the other console's game.";
    if (t.Heavy || sHeavy)
        return "This game's 3D effects are too heavy for two DSes: it plays over local wireless.";
    return "";
}

bool StartIfReady()
{
    if (Current() != Mode::TwoPlayer)
        return false;
    std::string other;
    int fd;
    {
        std::lock_guard<std::mutex> lk(sMu);
        if (!sHosting || sPeers.size() != 1)
            return false;
        fd = sPeers[0].Fd;
        other = sPeers[0].TheirPath;
    }
    if (fd < 0 || !SendMsg(fd, Msg_Start, {}))
        return false;
    fprintf(stderr, "dualstart: the two-player session starts (host)%s%s\n", other.empty() ? "" : ", the other game: ", other.c_str());
    ArmSession(true, "", other);
    return true;
}

bool TakeStart()
{
    if (!sStartFlag.load(std::memory_order_relaxed))
        return false;
    std::string other;
    unsigned addr;
    {
        std::lock_guard<std::mutex> lk(sMu);
        sStartFlag.store(false);
        if (!sStartCame || sPeers.size() != 1)
            return false;
        sStartCame = false;
        other = sPeers[0].TheirPath;
        addr = sHostAddress;
    }
    in_addr a;
    a.s_addr = htonl(addr);
    char text[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a, text, sizeof(text));
    ArmSession(false, text, other);
    return true;
}

bool RelaunchArmed() { return sArmed; }

bool RelaunchIntoSession()
{
    if (!sArmed)
        return false;
    for (const auto& kv : sSetEnv)
        if (kv.first == "MELONDS_DUALNET")
            return true;
    return false;
}

void ArmSession(bool host, const std::string& hostAddress, const std::string& otherGame)
{
    sArmed = true;
    sSetEnv.clear();
    sUnsetEnv.clear();
    sSetEnv.push_back({"MELONDS_DUALNET", host ? std::string("host") : "join:" + hostAddress});
    sSetEnv.push_back({"MELONDS_DUALNET_MENU", "1"});
    if (!otherGame.empty())
        sSetEnv.push_back({"MELONDS_DUALNET_OTHERGAME", otherGame});
    else
        sUnsetEnv.push_back("MELONDS_DUALNET_OTHERGAME");
    sUnsetEnv.push_back("MELONDS_NANO_NOTICE");
}

void ArmAlone(const std::string& notice)
{
    sArmed = true;
    sSetEnv.clear();
    sUnsetEnv = {"MELONDS_DUALNET", "MELONDS_DUALNET_MENU", "MELONDS_DUALNET_OTHERGAME"};
    if (!notice.empty())
        sSetEnv.push_back({"MELONDS_NANO_NOTICE", notice});
    else
        sUnsetEnv.push_back("MELONDS_NANO_NOTICE");
}

void Relaunch()
{
    if (!sArmed)
        return;
    // (the card exchange's thread and its sockets: none of them belong to the next run)
    StopThread();
    for (const std::string& n : sUnsetEnv)
        unsetenv(n.c_str());
    for (const auto& [n, v] : sSetEnv)
        setenv(n.c_str(), v.c_str(), 1);
    fprintf(stderr, "melonds-nano: the game starts again in this process (%s)\n",
            getenv("MELONDS_DUALNET") ? getenv("MELONDS_DUALNET") : "alone");
    fflush(stdout);
    fflush(stderr);
    if (sWakePipe[0] >= 0)
        close(sWakePipe[0]);
    if (sWakePipe[1] >= 0)
        close(sWakePipe[1]);
    sWakePipe[0] = sWakePipe[1] = -1;
    std::lock_guard<std::mutex> lk(sMu);
    sGame = Game();
    sLoad = CaptureLoad();
    sLoadRead = sLoadChanged = false;
    sHeavy = false;
    sHostAddress = 0;
    sArmed = false;
    sSetEnv.clear();
    sUnsetEnv.clear();
}

std::string TakeNotice()
{
    const char* e = getenv("MELONDS_NANO_NOTICE");
    std::string n = e ? e : "";
    unsetenv("MELONDS_NANO_NOTICE");
    return n;
}

bool SessionRun()
{
    const char* e = getenv("MELONDS_DUALNET_MENU");
    return e && e[0] == '1';
}

}
}
