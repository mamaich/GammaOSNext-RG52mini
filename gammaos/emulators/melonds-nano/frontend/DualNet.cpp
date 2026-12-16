/*
    Copyright 2026 GammaOS

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.
*/

// Netplay by inputs between two consoles, see DualNet.h.

#include "DualNet.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "frontend.h"

using melonDS::u16;
using melonDS::u32;
using melonDS::u64;
using melonDS::u8;

namespace MelonNano
{
namespace DualNet
{
namespace
{

// what both ends must speak: raised whenever the messages or what the DSes compute change
constexpr u32 kProtocol = 2;
constexpr u32 kHelloMagic = 0x484E4447;   // "GDNH"
constexpr u32 kPacketMagic = 0x504E4447;  // "GDNP"
constexpr u32 kSideMagic = 0x534E4447;    // "GDNS"
constexpr int kDefaultPort = 7070;

enum MsgType : u32
{
    Msg_Hello = 1,
    Msg_Ready = 2,
    Msg_Go = 3,
    Msg_Refuse = 4,
    // during the frames, on the session's connection: both DSes' state from the host (a resync)
    Msg_Snapshot = 5,
    Msg_Bye = 6,
};

enum PacketKind : u8
{
    Packet_Frames = 1,
    Packet_Bye = 2,
};

// the rings of inputs and hashes, by frame (far more than two consoles in step are ever apart)
constexpr int kRing = 8192;
constexpr int kRingMask = kRing - 1;
// per packet at most (it stays inside one Ethernet frame: 64 + 100 * 6 + 48 * 16 bytes)
constexpr int kMaxInputs = 100;
constexpr int kMaxHashes = 48;
constexpr int kHeaderBytes = 64;
// a DS frame in system cycles (263 lines of 2130)
constexpr u64 kFrameCycles = 560190;
// the header's flags
constexpr u8 kFlagResync = 1;   // the sender's DSes are out of step: it wants the host's state
constexpr u8 kFlagMenu = 2;     // the sender's player has the menu open
constexpr u8 kFlagFollow = 4;   // the sender's stop only answers this console's
constexpr int kInputBytes = 6;
constexpr int kHashBytes = 16;
// what was not acknowledged goes again after this long without a packet sent
constexpr long long kResendUs = 6000;
// a packet at least this often, to say the console is still there
constexpr long long kKeepAliveUs = 100000;
// nothing from the other console for this long: it is gone (a session from the menu leaves it
// to the player: DualDs offers to wait or leave)
constexpr long long kLostUs = 15000000;

long long NowUs()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

int EnvInt(const char* name, int fallback)
{
    const char* e = getenv(name);
    return e && *e ? atoi(e) : fallback;
}

// ---- byte buffers for the messages (little endian, as both ends are) ----

struct Writer
{
    std::vector<u8> B;
    void Put(const void* p, size_t n) { B.insert(B.end(), (const u8*)p, (const u8*)p + n); }
    void U8(u8 v) { Put(&v, 1); }
    void U32(u32 v) { Put(&v, 4); }
    void U64(u64 v) { Put(&v, 8); }
    void I32(int v) { Put(&v, 4); }
    void Blob(const std::vector<u8>& v)
    {
        U32((u32)v.size());
        Put(v.data(), v.size());
    }
};

struct Reader
{
    const u8* P;
    size_t Left;
    bool Bad = false;
    void Get(void* out, size_t n)
    {
        if (n > Left)
        {
            Bad = true;
            memset(out, 0, n);
            return;
        }
        memcpy(out, P, n);
        P += n;
        Left -= n;
    }
    u8 U8() { u8 v; Get(&v, 1); return v; }
    u32 U32() { u32 v; Get(&v, 4); return v; }
    u64 U64() { u64 v; Get(&v, 8); return v; }
    int I32() { int v; Get(&v, 4); return v; }
    std::vector<u8> Blob()
    {
        const u32 n = U32();
        std::vector<u8> v;
        if (Bad || n > Left)
        {
            Bad = true;
            return v;
        }
        v.assign(P, P + n);
        P += n;
        Left -= n;
        return v;
    }
};

// ---- the session's connection (TCP) ----

bool SendAll(int fd, const void* data, size_t len)
{
    const u8* p = (const u8*)data;
    while (len > 0)
    {
        const ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

bool SendMsg(int fd, u32 type, const std::vector<u8>& body)
{
    const u32 head[2] = {type, (u32)body.size()};
    return SendAll(fd, head, sizeof(head)) && (body.empty() || SendAll(fd, body.data(), body.size()));
}

// waits up to timeoutMs for all of len
bool RecvAll(int fd, void* data, size_t len, int timeoutMs)
{
    u8* p = (u8*)data;
    const long long until = NowUs() + (long long)timeoutMs * 1000;
    while (len > 0)
    {
        const long long left = (until - NowUs()) / 1000;
        if (left <= 0)
            return false;
        pollfd pf {fd, POLLIN, 0};
        const int r = poll(&pf, 1, (int)std::min<long long>(left, 1000));
        if (r < 0 && errno != EINTR)
            return false;
        if (r <= 0)
            continue;
        const ssize_t n = recv(fd, p, len, 0);
        if (n == 0)
            return false;
        if (n < 0)
        {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

bool RecvMsg(int fd, u32& type, std::vector<u8>& body, int timeoutMs)
{
    u32 head[2];
    if (!RecvAll(fd, head, sizeof(head), timeoutMs))
        return false;
    if (head[1] > 64u * 1024 * 1024)
        return false;
    type = head[0];
    body.resize(head[1]);
    return head[1] == 0 || RecvAll(fd, body.data(), head[1], timeoutMs);
}

// ---- the session's state ----

struct HashSlot
{
    int Frame = 0;          // 0: empty
    u64 Hash = 0;
};

struct State
{
    std::mutex Lock;
    std::condition_variable Cv;

    int Udp = -1;
    int Tcp = -1;           // the session's connection, kept for the resyncs and the goodbye
    int WakeFd = -1;
    sockaddr_in Peer {};
    u32 SessionId = 0;
    int Local = 0;
    int Delay = 1;

    std::thread Thread;
    std::atomic<bool> Running {false};
    std::atomic<bool> LostFlag {false};
    std::atomic<bool> ByeFlag {false};
    bool ByeSeen = false;
    bool FromMenu = false;
    std::string PeerName;
    // standing still (SetStop) and the resyncs
    int LocalStop = 0, PeerStop = 0;
    bool LocalFollow = false, PeerFollow = false;
    u64 PeerSentUs = 0;      // the newest packet's send time whose stop and flags were taken
    // While a console stands, how far (emulated time, system cycles) its DS needs the other
    // console's DS to run: this console's from its DS's clock, the other's as it said. The other
    // console's inputs are sent ahead to cover it (DualDs.cpp Presample)
    const std::atomic<u64>* NeedClock = nullptr;
    u64 PeerNeed = 0;
    void (*PresampleHook)(u64) = nullptr;
    // the other console quiet for a second: told once a quiet spell (DualDs.cpp Quiet)
    void (*QuietHook)() = nullptr;
    bool QuietTold = false;
    bool MenuOpen = false, PeerMenu = false;
    bool WantResync = false, PeerResync = false;
    u32 Epoch = 0;
    // a snapshot from the host (joiner): taken in on the network thread
    std::atomic<bool> SnapComing {false};
    bool SnapReady = false;
    u32 SnapEpoch = 0;
    std::vector<u8> Snap;
    std::mutex SendLock;     // (the connection: a snapshot and a goodbye never mix)

    // this console's player's inputs: frames up to LocalTop are known; the other console has
    // all up to PeerAckIn
    Input LocalIn[kRing];
    int LocalTop = 0;
    int PeerAckIn = 0;
    // the other player's: all frames up to RemoteTop have come
    Input RemoteIn[kRing];
    int RemoteFrame[kRing] = {};
    int RemoteTop = 0;

    // hashes by logical DS: this console's (all frames up to LocalHashTop computed) and the
    // other's (all up to RemoteHashTop received); the other has ours up to PeerAckHash
    HashSlot LocalHash[2][kRing];
    HashSlot RemoteHash[2][kRing];
    int LocalHashTop[2] = {0, 0};
    int RemoteHashTop[2] = {0, 0};
    int PeerAckHash[2] = {0, 0};
    int Compared[2] = {0, 0};
    int FirstDesync[2] = {0, 0};
    int Desyncs[2] = {0, 0};
    int DesyncsSinceRebase = 0;

    // for the echo (round trip): the newest packet's send time, when it came
    u64 EchoUs = 0;
    long long EchoAtUs = 0;
    long long LastSendUs = 0;
    long long LastRecvUs = 0;

    // the tests' hiccups (MELONDS_DUALNET_DROP)
    std::vector<std::pair<int, int>> Drops;
    size_t DropNext = 0;
    long long DropUntilUs = 0;

    // counts (since the last StatLine, and in all)
    struct Count
    {
        u64 Sent = 0, Resent = 0, Recv = 0, Dropped = 0, BadPackets = 0;
        u64 RttSumUs = 0, RttN = 0, RttMaxUs = 0;
        u64 Waits = 0, WaitUs = 0, WaitMaxUs = 0;
    } Win, All;
    std::vector<u32> Rtts;    // every round trip, for the summary
    std::vector<u32> WaitsUs; // every wait for the other's input
};
State* sState = nullptr;

void NoteRtt(State& s, u64 us)
{
    s.Win.RttSumUs += us;
    s.Win.RttN++;
    s.Win.RttMaxUs = std::max(s.Win.RttMaxUs, us);
    s.All.RttSumUs += us;
    s.All.RttN++;
    s.All.RttMaxUs = std::max(s.All.RttMaxUs, us);
    if (s.Rtts.size() < 1000000)
        s.Rtts.push_back((u32)us);
}

bool Dropping(State& s, long long now)
{
    return now < s.DropUntilUs;
}

void PutU16(u8* p, u16 v) { memcpy(p, &v, 2); }
void PutU32(u8* p, u32 v) { memcpy(p, &v, 4); }
void PutI32(u8* p, int v) { memcpy(p, &v, 4); }
void PutU64(u8* p, u64 v) { memcpy(p, &v, 8); }
u16 GetU16(const u8* p) { u16 v; memcpy(&v, p, 2); return v; }
u32 GetU32(const u8* p) { u32 v; memcpy(&v, p, 4); return v; }
int GetI32(const u8* p) { int v; memcpy(&v, p, 4); return v; }
u64 GetU64(const u8* p) { u64 v; memcpy(&v, p, 8); return v; }

// a packet with everything the other console has not acknowledged yet (under Lock)
void SendFrames(State& s, bool resend, u8 kind = Packet_Frames)
{
    const long long now = NowUs();
    u8 buf[kHeaderBytes + kMaxInputs * kInputBytes + kMaxHashes * kHashBytes];
    int first = s.PeerAckIn + 1;
    int nIn = std::max(0, std::min(kMaxInputs, s.LocalTop - s.PeerAckIn));
    PutU32(buf + 0, kPacketMagic);
    PutU32(buf + 4, s.SessionId);
    buf[8] = kind;
    PutI32(buf + 12, first);
    PutI32(buf + 16, s.RemoteTop);
    PutI32(buf + 20, s.RemoteHashTop[0]);
    PutI32(buf + 24, s.RemoteHashTop[1]);
    PutU64(buf + 28, (u64)now);
    PutU64(buf + 36, s.EchoUs);
    PutU32(buf + 44, s.EchoUs ? (u32)std::min<long long>(now - s.EchoAtUs, 0xFFFFFFFF) : 0);
    PutI32(buf + 48, s.LocalStop);
    PutU32(buf + 52, s.Epoch);
    // (two frames past this console's DS's clock: the frame the other DS is in and the next)
    PutU64(buf + 56, s.LocalStop && s.NeedClock ? s.NeedClock->load(std::memory_order_relaxed) + 2 * kFrameCycles : 0);
    // (the other's stop as this console has it: its answer, see SetStop)
    buf[11] = (u8)((s.WantResync ? kFlagResync : 0) | (s.MenuOpen ? kFlagMenu : 0) | (s.LocalFollow ? kFlagFollow : 0));
    u8* p = buf + kHeaderBytes;
    for (int i = 0; i < nIn; i++, p += kInputBytes)
    {
        const Input& in = s.LocalIn[(first + i) & kRingMask];
        PutU16(p, in.Keys);
        p[2] = in.TouchX;
        p[3] = in.TouchY;
        p[4] = (u8)((in.Touching ? 1 : 0) | (in.Lid ? 2 : 0));
        p[5] = in.Mic;
    }
    int nHash = 0;
    for (int ds = 0; ds < 2; ds++)
    {
        const int room = ds == 0 ? kMaxHashes / 2 : kMaxHashes - nHash;
        for (int f = s.PeerAckHash[ds] + 1; f <= s.LocalHashTop[ds] && nHash < kMaxHashes && room > 0; f++)
        {
            if ((ds == 0 && nHash >= room))
                break;
            const HashSlot& h = s.LocalHash[ds][f & kRingMask];
            if (h.Frame != f)
                continue;
            p[0] = (u8)ds;
            p[1] = p[2] = p[3] = 0;
            PutI32(p + 4, f);
            PutU64(p + 8, h.Hash);
            p += kHashBytes;
            nHash++;
        }
    }
    buf[9] = (u8)nIn;
    buf[10] = (u8)nHash;
    s.LastSendUs = now;
    if (Dropping(s, now))
    {
        s.Win.Dropped++;
        s.All.Dropped++;
        return;
    }
    sendto(s.Udp, buf, (size_t)(p - buf), MSG_DONTWAIT, (const sockaddr*)&s.Peer, sizeof(s.Peer));
    s.Win.Sent++;
    s.All.Sent++;
    if (resend)
    {
        s.Win.Resent++;
        s.All.Resent++;
    }
}

void Compare(State& s, int ds, int frame)
{
    const HashSlot& a = s.LocalHash[ds][frame & kRingMask];
    const HashSlot& b = s.RemoteHash[ds][frame & kRingMask];
    if (a.Frame != frame || b.Frame != frame)
        return;
    s.Compared[ds]++;
    if (a.Hash == b.Hash)
        return;
    s.Desyncs[ds]++;
    s.DesyncsSinceRebase++;
    if (!s.FirstDesync[ds] || frame < s.FirstDesync[ds])
    {
        s.FirstDesync[ds] = frame;
        fprintf(stderr, "dualnet: DESYNC: DS %d differs at its frame %d (this console %016llx, the other %016llx)\n", ds, frame,
                (unsigned long long)a.Hash, (unsigned long long)b.Hash);
    }
}

// one packet from the other console (under Lock)
void TakePacket(State& s, const u8* buf, size_t len, long long now)
{
    if (len < (size_t)kHeaderBytes || GetU32(buf) != kPacketMagic || GetU32(buf + 4) != s.SessionId)
    {
        s.Win.BadPackets++;
        s.All.BadPackets++;
        return;
    }
    const int nIn = buf[9], nHash = buf[10];
    if (len < (size_t)(kHeaderBytes + nIn * kInputBytes + nHash * kHashBytes))
    {
        s.Win.BadPackets++;
        s.All.BadPackets++;
        return;
    }
    s.Win.Recv++;
    s.All.Recv++;
    s.LastRecvUs = now;
    if (buf[8] == Packet_Bye)
    {
        if (!s.ByeSeen)
            fprintf(stderr, "dualnet: the other console left the session\n");
        s.ByeSeen = true;
    }
    // (a packet of the time before a resync: its frames are of the DSes as they were)
    if (GetU32(buf + 52) != s.Epoch)
        return;
    // (UDP may bring an older packet after a newer one: its stop and flags are not the news)
    if (GetU64(buf + 28) >= s.PeerSentUs)
    {
        s.PeerSentUs = GetU64(buf + 28);
        s.PeerStop = GetI32(buf + 48);
        s.PeerResync = (buf[11] & kFlagResync) != 0;
        s.PeerMenu = (buf[11] & kFlagMenu) != 0;
        s.PeerFollow = (buf[11] & kFlagFollow) != 0;
        s.PeerNeed = GetU64(buf + 56);
    }
    // acknowledgements of ours
    s.PeerAckIn = std::max(s.PeerAckIn, GetI32(buf + 16));
    s.PeerAckHash[0] = std::max(s.PeerAckHash[0], GetI32(buf + 20));
    s.PeerAckHash[1] = std::max(s.PeerAckHash[1], GetI32(buf + 24));
    // the round trip: our packet's time it echoes, less how long it was held there
    const u64 sent = GetU64(buf + 28), echo = GetU64(buf + 36);
    const u32 hold = GetU32(buf + 44);
    if (echo && (long long)echo <= now)
    {
        const long long rtt = now - (long long)echo - (long long)hold;
        if (rtt >= 0)
            NoteRtt(s, (u64)rtt);
    }
    s.EchoUs = sent;
    s.EchoAtUs = now;
    // the other player's inputs
    const int first = GetI32(buf + 12);
    const u8* p = buf + kHeaderBytes;
    bool advanced = false;
    for (int i = 0; i < nIn; i++, p += kInputBytes)
    {
        const int f = first + i;
        if (f <= s.RemoteTop || f > s.RemoteTop + kRing / 2)
            continue;
        Input in;
        in.Keys = GetU16(p) & 0xFFF;
        in.TouchX = p[2];
        in.TouchY = p[3];
        in.Touching = (p[4] & 1) != 0;
        in.Lid = (p[4] & 2) != 0;
        in.Mic = p[5];
        s.RemoteIn[f & kRingMask] = in;
        s.RemoteFrame[f & kRingMask] = f;
    }
    while (s.RemoteFrame[(s.RemoteTop + 1) & kRingMask] == s.RemoteTop + 1)
    {
        s.RemoteTop++;
        advanced = true;
    }
    // the other console's hashes
    for (int i = 0; i < nHash; i++, p += kHashBytes)
    {
        const int ds = p[0] & 1;
        const int f = GetI32(p + 4);
        if (f <= s.RemoteHashTop[ds] || f > s.RemoteHashTop[ds] + kRing / 2)
            continue;
        HashSlot& h = s.RemoteHash[ds][f & kRingMask];
        if (h.Frame == f)
            continue;   // (sent again: compared already)
        h.Frame = f;
        h.Hash = GetU64(p + 8);
        Compare(s, ds, f);
    }
    for (int ds = 0; ds < 2; ds++)
        while (s.RemoteHash[ds][(s.RemoteHashTop[ds] + 1) & kRingMask].Frame == s.RemoteHashTop[ds] + 1)
            s.RemoteHashTop[ds]++;
    if (advanced)
        s.Cv.notify_all();
}

// The session's connection while the frames run: a snapshot from the host (a resync), the
// goodbye, or the connection closed (the other console's program ended): taken here
void TakeTcp(State& s)
{
    u32 type = 0;
    std::vector<u8> body;
    // (a snapshot is a few MB: it may take seconds over the Wi-Fi)
    s.SnapComing.store(true);
    const bool ok = RecvMsg(s.Tcp, type, body, 60000);
    s.SnapComing.store(false);
    std::lock_guard<std::mutex> lk(s.Lock);
    if (!ok || type == Msg_Bye)
    {
        if (!s.ByeSeen)
            fprintf(stderr, "dualnet: the other console %s\n", ok ? "left the session" : "closed the session's connection");
        s.ByeSeen = true;
        close(s.Tcp);
        s.Tcp = -1;
        return;
    }
    if (type == Msg_Snapshot && body.size() >= 4)
    {
        memcpy(&s.SnapEpoch, body.data(), 4);
        s.Snap.assign(body.begin() + 4, body.end());
        s.SnapReady = true;
        s.LastRecvUs = NowUs();
        fprintf(stderr, "dualnet: the host's state came (%zu bytes, resync %u)\n", s.Snap.size(), s.SnapEpoch);
        s.Cv.notify_all();
    }
}

void NetMain(State* sp, bool realTime)
{
    State& s = *sp;
    pthread_setname_np(pthread_self(), "mn-dualnet");
    if (realTime)
    {
        // (above the emulation threads and the renderer's workers, at the level of the input
        // thread: it runs for a few microseconds at a time and only ever waits in poll, and a
        // packet that waits for a core waits a whole frame on the other console. At 70 the
        // round trip went from 3.5 to 13..30 ms while both DSes captured)
        sched_param prm {};
        prm.sched_priority = 81;
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &prm) != 0)
            fprintf(stderr, "dualnet: SCHED_FIFO for the network thread denied: %s\n", strerror(errno));
    }
    u8 buf[2048];
    bool toldLost = false;
    while (s.Running.load(std::memory_order_acquire))
    {
        pollfd pf[3] = {{s.Udp, POLLIN, 0}, {s.WakeFd, POLLIN, 0}, {s.Tcp, POLLIN, 0}};
        const int r = poll(pf, s.Tcp >= 0 ? 3 : 2, 3);
        if (r < 0 && errno != EINTR)
            break;
        if (pf[1].revents & POLLIN)
        {
            u64 v;
            if (read(s.WakeFd, &v, sizeof(v)) < 0) {}
        }
        if (s.Tcp >= 0 && (pf[2].revents & (POLLIN | POLLHUP | POLLERR)))
            TakeTcp(s);
        // (the other console stands and needs this player's inputs further ahead: sent, off the lock)
        u64 need = 0;
        void (*hook)(u64) = nullptr;
        {
            std::lock_guard<std::mutex> lk(s.Lock);
            need = s.PeerNeed;
            hook = s.PresampleHook;
        }
        if (need && hook)
            hook(need);
        {
            void (*quiet)() = nullptr;
            {
                std::lock_guard<std::mutex> lk(s.Lock);
                const long long t = NowUs();
                if (s.LastRecvUs && t - s.LastRecvUs > 1000000 && !s.QuietTold)
                {
                    s.QuietTold = true;
                    quiet = s.QuietHook;
                }
                else if (s.LastRecvUs && t - s.LastRecvUs < 200000)
                    s.QuietTold = false;
            }
            if (quiet)
                quiet();
        }
        const long long now = NowUs();
        std::lock_guard<std::mutex> lk(s.Lock);
        if (pf[0].revents & POLLIN)
        {
            for (;;)
            {
                const ssize_t n = recv(s.Udp, buf, sizeof(buf), MSG_DONTWAIT);
                if (n <= 0)
                    break;
                if (Dropping(s, now))
                {
                    s.Win.Dropped++;
                    s.All.Dropped++;
                    continue;
                }
                TakePacket(s, buf, (size_t)n, now);
            }
        }
        const bool unacked = s.LocalTop > s.PeerAckIn || s.LocalHashTop[0] > s.PeerAckHash[0] || s.LocalHashTop[1] > s.PeerAckHash[1];
        if ((unacked && now - s.LastSendUs >= kResendUs) || now - s.LastSendUs >= kKeepAliveUs)
            SendFrames(s, unacked);
        if (!toldLost && !s.FromMenu && s.LastRecvUs && now - s.LastRecvUs > kLostUs)
        {
            toldLost = true;
            fprintf(stderr, "dualnet: nothing from the other console for %lld s: it is gone, the session ends\n", kLostUs / 1000000);
            s.LostFlag.store(true);
            s.Cv.notify_all();
            MelonNano::SignalStop();
        }
        if (s.ByeSeen && !s.LostFlag.load())
        {
            s.ByeFlag.store(true);
            s.LostFlag.store(true);
            s.Cv.notify_all();
            // (a session from the menu ends through the frame loop, which says so first)
            if (!s.FromMenu)
                MelonNano::SignalStop();
        }
    }
}

bool ParseTarget(bool& host, std::string& address, int& port)
{
    const char* e = getenv("MELONDS_DUALNET");
    if (!e || !*e)
        return false;
    std::string v = e;
    port = kDefaultPort;
    if (v.rfind("host", 0) == 0)
    {
        host = true;
        if (v.size() > 5 && v[4] == ':')
            port = atoi(v.c_str() + 5);
        return port > 0 && port < 65536;
    }
    if (v.rfind("join:", 0) == 0)
    {
        host = false;
        address = v.substr(5);
        const size_t colon = address.find(':');
        if (colon != std::string::npos)
        {
            port = atoi(address.c_str() + colon + 1);
            address.resize(colon);
        }
        return !address.empty() && port > 0 && port < 65536;
    }
    fprintf(stderr, "dualnet: MELONDS_DUALNET=%s is neither host[:port] nor join:<address>[:port]\n", e);
    return false;
}

std::vector<u8> HelloBody(const Offer& mine, bool host, int delay, u32 session)
{
    Writer w;
    w.U32(kHelloMagic);
    w.U32(kProtocol);
    char version[16] = {};
    snprintf(version, sizeof(version), "%s", MELONDS_NANO_VERSION_STRING);
    w.Put(version, sizeof(version));
    w.U64(mine.RomPrint);
    w.U32(mine.RomLen);
    w.U32(mine.GameCode);
    w.U64(mine.PeerRomPrint ? mine.PeerRomPrint : mine.RomPrint);
    w.U32(mine.PeerRomPrint ? mine.PeerRomLen : mine.RomLen);
    w.U64(mine.BiosPrint);
    w.U8(mine.Dsi ? 1 : 0);
    w.U8(host ? 1 : 0);
    w.U8(mine.Fast ? 1 : 0);
    w.U8((u8)delay);
    for (int i = 0; i < 6; i++)
        w.I32(mine.Rtc[i]);
    w.U32(session);
    {
        char name[32] = {};
        snprintf(name, sizeof(name), "%s", mine.Name.c_str());
        w.Put(name, sizeof(name));
    }
    w.Blob(mine.Firmware);
    w.Blob(mine.Save);
    return w.B;
}

struct Hello
{
    u32 Magic = 0, Protocol = 0;
    char Version[16] = {};
    u64 RomPrint = 0;
    u32 RomLen = 0;
    u32 GameCode = 0;
    u64 PeerRomPrint = 0;
    u32 PeerRomLen = 0;
    u64 BiosPrint = 0;
    bool Dsi = false, Host = false, Fast = true;
    int Delay = 1;
    int Rtc[6] = {};
    u32 Session = 0;
    char Name[32] = {};
    std::vector<u8> Firmware, Save;
};

bool ParseHello(const std::vector<u8>& body, Hello& h)
{
    Reader r {body.data(), body.size()};
    h.Magic = r.U32();
    h.Protocol = r.U32();
    r.Get(h.Version, sizeof(h.Version));
    h.Version[15] = 0;
    h.RomPrint = r.U64();
    h.RomLen = r.U32();
    h.GameCode = r.U32();
    h.PeerRomPrint = r.U64();
    h.PeerRomLen = r.U32();
    h.BiosPrint = r.U64();
    h.Dsi = r.U8() != 0;
    h.Host = r.U8() != 0;
    h.Fast = r.U8() != 0;
    h.Delay = r.U8();
    for (int i = 0; i < 6; i++)
        h.Rtc[i] = r.I32();
    h.Session = r.U32();
    r.Get(h.Name, sizeof(h.Name));
    h.Name[31] = 0;
    h.Firmware = r.Blob();
    h.Save = r.Blob();
    return !r.Bad && h.Magic == kHelloMagic;
}

// "" when the two can play together, else why not
std::string Mismatch(const Offer& mine, const Hello& other)
{
    if (other.Protocol != kProtocol || strcmp(other.Version, MELONDS_NANO_VERSION_STRING) != 0)
        return std::string("another melonds-nano version (") + other.Version + ")";
    // (each console runs both players' games: the other's game must be the one this console runs
    // for it, and this console's the one the other runs for this player)
    const u64 minePeer = mine.PeerRomPrint ? mine.PeerRomPrint : mine.RomPrint;
    const u32 minePeerLen = mine.PeerRomPrint ? mine.PeerRomLen : mine.RomLen;
    if (other.RomPrint != minePeer || other.RomLen != minePeerLen || other.PeerRomPrint != mine.RomPrint ||
        other.PeerRomLen != mine.RomLen)
        return "another game";
    if (other.BiosPrint != mine.BiosPrint)
        return "other DS BIOS files";
    if (other.Dsi || mine.Dsi)
        return "a DSi title";
    if (other.Firmware.size() < 0x200 || mine.Firmware.size() < 0x200)
        return "no firmware";
    return "";
}

int sTcp = -1;
State* MakeState() { return new State(); }
std::string sRefusal;
bool sGaveUp = false;
const std::string kNoName;

// the menu's words for why there is no session
std::string MenuWords(const std::string& why)
{
    if (why.rfind("another melonds-nano version", 0) == 0)
        return "The other console has another melonds-nano version.";
    if (why == "another game")
        return "The other console has another version of this game.";
    if (why == "other DS BIOS files")
        return "The other console has other DS BIOS files.";
    if (why == "a DSi title")
        return "DSi titles play over local wireless.";
    return "The two-player session could not start.";
}

} // namespace

// (the switches as this run found them in its environment: -1 not looked at yet)
std::atomic<int> sWantedEnv {-1}, sMenuEnv {-1};

bool Wanted()
{
    int on = sWantedEnv.load(std::memory_order_relaxed);
    if (on < 0)
    {
        const char* e = getenv("MELONDS_DUALNET");
        on = e && *e ? 1 : 0;
        sWantedEnv.store(on, std::memory_order_relaxed);
    }
    return on && !sGaveUp;
}

bool FromMenu()
{
    int on = sMenuEnv.load(std::memory_order_relaxed);
    if (on < 0)
    {
        on = EnvInt("MELONDS_DUALNET_MENU", 0) != 0 ? 1 : 0;
        sMenuEnv.store(on, std::memory_order_relaxed);
    }
    return on != 0;
}

void GiveUp() { sGaveUp = true; }

void StartOver()
{
    Close();
    sGaveUp = false;
    sRefusal.clear();
    sWantedEnv.store(-1);
    sMenuEnv.store(-1);
}

std::string Refusal() { return sRefusal; }

bool Connect(const Offer& mine, Agreed& out)
{
    bool host = false;
    std::string address;
    int port = kDefaultPort;
    if (!ParseTarget(host, address, port))
        return false;
    // (from the menu both consoles start their programs again at once: half a minute is plenty)
    const int waitS = std::max(5, EnvInt("MELONDS_DUALNET_WAIT", FromMenu() ? 30 : 120));
    sRefusal.clear();
    const int delay = std::clamp(EnvInt("MELONDS_DUALNET_DELAY", 1), 1, 8);
    sockaddr_in peer {};
    int fd = -1;
    if (host)
    {
        const int ls = socket(AF_INET, SOCK_STREAM, 0);
        const int one = 1;
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in a {};
        a.sin_family = AF_INET;
        a.sin_port = htons((u16)port);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (ls < 0 || bind(ls, (const sockaddr*)&a, sizeof(a)) != 0 || listen(ls, 1) != 0)
        {
            fprintf(stderr, "dualnet: cannot listen on port %d: %s\n", port, strerror(errno));
            if (ls >= 0)
                close(ls);
            return false;
        }
        fprintf(stderr, "dualnet: hosting on port %d, waiting up to %d s for the other console\n", port, waitS);
        pollfd pf {ls, POLLIN, 0};
        if (poll(&pf, 1, waitS * 1000) <= 0)
        {
            fprintf(stderr, "dualnet: nobody joined\n");
            close(ls);
            return false;
        }
        socklen_t len = sizeof(peer);
        fd = accept(ls, (sockaddr*)&peer, &len);
        close(ls);
        if (fd < 0)
        {
            fprintf(stderr, "dualnet: accept: %s\n", strerror(errno));
            return false;
        }
    }
    else
    {
        peer.sin_family = AF_INET;
        peer.sin_port = htons((u16)port);
        if (inet_pton(AF_INET, address.c_str(), &peer.sin_addr) != 1)
        {
            addrinfo hints {};
            hints.ai_family = AF_INET;
            addrinfo* res = nullptr;
            if (getaddrinfo(address.c_str(), nullptr, &hints, &res) != 0 || !res)
            {
                fprintf(stderr, "dualnet: no address for %s\n", address.c_str());
                return false;
            }
            peer.sin_addr = ((sockaddr_in*)res->ai_addr)->sin_addr;
            freeaddrinfo(res);
        }
        fprintf(stderr, "dualnet: joining %s port %d\n", address.c_str(), port);
    }
    const long long until = NowUs() + (long long)waitS * 1000000;
    // (a joiner: the host's program may still be on its way out of the run before, its page's
    // card exchange still taking connections on the same port, or not listening yet: a
    // connection that is refused, or that closes before the host's hello, is made again
    // until the wait is over)
    auto reachHost = [&]() -> bool
    {
        for (;;)
        {
            fd = socket(AF_INET, SOCK_STREAM, 0);
            if (fd >= 0 && connect(fd, (const sockaddr*)&peer, sizeof(peer)) == 0)
                return true;
            if (fd >= 0)
                close(fd);
            fd = -1;
            if (NowUs() > until)
            {
                fprintf(stderr, "dualnet: the host could not be reached\n");
                return false;
            }
            usleep(250000);
        }
    };
    // both say who they are and what their player's DS starts from; the host's choices win
    u32 session = 0;
    if (host)
    {
        timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        session = (u32)(t.tv_nsec ^ (t.tv_sec * 2654435761u) ^ getpid()) | 1u;
    }
    const std::vector<u8> mineBody = HelloBody(mine, host, delay, session);
    u32 type = 0;
    std::vector<u8> body;
    Hello other;
    for (;;)
    {
        if (!host && !reachHost())
            return false;
        {
            const int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        }
        const bool sent = SendMsg(fd, Msg_Hello, mineBody);
        type = 0;
        if (sent && RecvMsg(fd, type, body, 30000) && type == Msg_Hello && ParseHello(body, other))
            break;
        if (sent && type == Msg_Refuse)
        {
            fprintf(stderr, "dualnet: the other console refused: %.*s\n", (int)body.size(), (const char*)body.data());
            sRefusal = MenuWords(std::string((const char*)body.data(), body.size()));
            close(fd);
            return false;
        }
        close(fd);
        fd = -1;
        if (!host && NowUs() < until)
        {
            fprintf(stderr, "dualnet: the connection closed before the host's hello: trying again\n");
            usleep(250000);
            continue;
        }
        fprintf(stderr, sent ? "dualnet: no hello from the other console\n" : "dualnet: the other console did not take the hello\n");
        return false;
    }
    char peerName[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &peer.sin_addr, peerName, sizeof(peerName));
    if (other.Host == host)
    {
        fprintf(stderr, "dualnet: both consoles %s\n", host ? "host" : "join");
        close(fd);
        return false;
    }
    const std::string why = Mismatch(mine, other);
    if (!why.empty())
    {
        fprintf(stderr, "dualnet: no session: %s\n", why.c_str());
        sRefusal = MenuWords(why);
        SendMsg(fd, Msg_Refuse, std::vector<u8>(why.begin(), why.end()));
        close(fd);
        return false;
    }
    out = Agreed();
    out.Local = host ? 0 : 1;
    out.Delay = host ? delay : std::clamp(other.Delay, 1, 8);
    out.Fast = host ? mine.Fast : other.Fast;
    for (int i = 0; i < 6; i++)
        out.Rtc[i] = host ? mine.Rtc[i] : other.Rtc[i];
    out.Firmware[out.Local] = mine.Firmware;
    out.Save[out.Local] = mine.Save;
    out.Firmware[out.Local ^ 1] = std::move(other.Firmware);
    out.Save[out.Local ^ 1] = std::move(other.Save);
    out.PeerName = other.Name;
    if (!host)
        session = other.Session;
    fprintf(stderr,
            "dualnet: in a session with %s as %s (this console plays DS %d), input delay %d frames, %s, clock "
            "%04d-%02d-%02d %02d:%02d:%02d, saves %zu and %zu bytes\n",
            peerName, host ? "host" : "joiner", out.Local, out.Delay, out.Fast ? "fast" : "accurate", out.Rtc[0], out.Rtc[1],
            out.Rtc[2], out.Rtc[3], out.Rtc[4], out.Rtc[5], out.Save[0].size(), out.Save[1].size());

    // the frames' socket, on the same port number at both ends
    State* s = MakeState();
    s->FromMenu = FromMenu();
    s->PeerName = other.Name;
    s->SessionId = session;
    s->Local = out.Local;
    s->Delay = out.Delay;
    s->Udp = socket(AF_INET, SOCK_DGRAM, 0);
    {
        const int localPort = EnvInt("MELONDS_DUALNET_LOCALPORT", port);
        sockaddr_in a {};
        a.sin_family = AF_INET;
        a.sin_port = htons((u16)localPort);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        const int one = 1;
        setsockopt(s->Udp, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        // (small packets, sent at once: the default priority queue is fine, the buffer need not be big)
        if (s->Udp < 0 || bind(s->Udp, (const sockaddr*)&a, sizeof(a)) != 0)
        {
            fprintf(stderr, "dualnet: no frame socket on port %d: %s\n", localPort, strerror(errno));
            if (s->Udp >= 0)
                close(s->Udp);
            delete s;
            close(fd);
            return false;
        }
        const int tos = 0xB8;    // (expedited forwarding: Wi-Fi's voice queue where the network honours it)
        setsockopt(s->Udp, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
    }
    s->Peer = peer;
    s->Peer.sin_port = htons((u16)EnvInt("MELONDS_DUALNET_PEERPORT", port));
    // (frames 1 .. delay have no input from anybody: both start with nothing held)
    s->LocalTop = s->PeerAckIn = s->RemoteTop = out.Delay;
    for (int f = 1; f <= out.Delay; f++)
        s->RemoteFrame[f & kRingMask] = f;
    if (const char* d = getenv("MELONDS_DUALNET_DROP"); d && *d)
    {
        for (const char* p = d; p && *p;)
        {
            int frame = 0, ms = 0;
            if (sscanf(p, "%d:%d", &frame, &ms) == 2 && frame > 0 && ms > 0)
                s->Drops.push_back({frame, ms});
            p = strchr(p, ',');
            if (p)
                p++;
        }
        std::sort(s->Drops.begin(), s->Drops.end());
    }
    s->WakeFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    sState = s;
    sTcp = fd;
    return true;
}

bool Go()
{
    State* s = sState;
    if (!s || sTcp < 0)
        return false;
    // the host starts when the joiner is ready, the joiner when the host says so
    bool ok;
    u32 type = 0;
    std::vector<u8> body;
    if (s->Local == 0)
        ok = RecvMsg(sTcp, type, body, 60000) && type == Msg_Ready && SendMsg(sTcp, Msg_Go, {});
    else
        ok = SendMsg(sTcp, Msg_Ready, {}) && RecvMsg(sTcp, type, body, 60000) && type == Msg_Go;
    if (!ok)
    {
        close(sTcp);
        sTcp = -1;
        fprintf(stderr, "dualnet: the other console did not start\n");
        sRefusal = "The two-player session could not start.";
        return false;
    }
    // (the connection stays: a resync's state and the goodbye go over it)
    s->Tcp = sTcp;
    sTcp = -1;
    s->LastRecvUs = NowUs();
    s->Running.store(true);
    const bool realTime = EnvInt("MELONDS_NANO_RT", 1) != 0;
    s->Thread = std::thread(NetMain, s, realTime);
    fprintf(stderr, "dualnet: the frames start\n");
    return true;
}

bool Active() { return sState && sState->Running.load(std::memory_order_relaxed); }
int Delay() { return sState ? sState->Delay : 0; }
bool Lost() { return sState && sState->LostFlag.load(std::memory_order_relaxed); }
bool PeerLeft() { return sState && sState->ByeFlag.load(std::memory_order_relaxed); }
const std::string& PeerName() { return sState ? sState->PeerName : kNoName; }

long long PeerSilentUs()
{
    State* s = sState;
    if (!s || !s->Running.load())
        return 0;
    std::lock_guard<std::mutex> lk(s->Lock);
    return s->LastRecvUs ? NowUs() - s->LastRecvUs : 0;
}

void KeepWaiting()
{
    if (State* s = sState)
    {
        std::lock_guard<std::mutex> lk(s->Lock);
        s->LastRecvUs = NowUs();
    }
}

int RemoteTop()
{
    State* s = sState;
    if (!s)
        return 0;
    std::lock_guard<std::mutex> lk(s->Lock);
    return s->RemoteTop;
}

int Desyncs()
{
    State* s = sState;
    if (!s)
        return 0;
    std::lock_guard<std::mutex> lk(s->Lock);
    return s->DesyncsSinceRebase;
}

namespace
{
// (a change the other console must hear at once: sent now, not with the next input)
void SendNow(State& s)
{
    s.LastSendUs = 0;
    SendFrames(s, false);
}
}

void SetStop(int frame, bool follow)
{
    State* s = sState;
    if (!s)
        return;
    std::lock_guard<std::mutex> lk(s->Lock);
    if (s->LocalStop == frame && s->LocalFollow == follow)
        return;
    s->LocalStop = frame;
    s->LocalFollow = frame && follow;
    SendNow(*s);
}

void SetNeedClock(const std::atomic<u64>* clock, void (*presample)(u64), void (*quiet)())
{
    State* s = sState;
    if (!s)
        return;
    std::lock_guard<std::mutex> lk(s->Lock);
    s->NeedClock = clock;
    s->PresampleHook = presample;
    s->QuietHook = quiet;
}

bool PeerStopFollows()
{
    State* s = sState;
    if (!s)
        return false;
    std::lock_guard<std::mutex> lk(s->Lock);
    return s->PeerFollow;
}

int LocalStop()
{
    State* s = sState;
    if (!s)
        return 0;
    std::lock_guard<std::mutex> lk(s->Lock);
    return s->LocalStop;
}

int PeerStop()
{
    State* s = sState;
    if (!s)
        return 0;
    std::lock_guard<std::mutex> lk(s->Lock);
    return s->PeerStop;
}

bool StopAnswered()
{
    State* s = sState;
    if (!s)
        return false;
    std::lock_guard<std::mutex> lk(s->Lock);
    return s->PeerStop != 0;
}

void SetMenuOpen(bool open)
{
    State* s = sState;
    if (!s)
        return;
    std::lock_guard<std::mutex> lk(s->Lock);
    if (s->MenuOpen == open)
        return;
    s->MenuOpen = open;
    SendNow(*s);
}

bool PeerMenuOpen()
{
    State* s = sState;
    if (!s)
        return false;
    std::lock_guard<std::mutex> lk(s->Lock);
    return s->PeerMenu;
}

void SetWantResync(bool want)
{
    State* s = sState;
    if (!s)
        return;
    std::lock_guard<std::mutex> lk(s->Lock);
    if (s->WantResync == want)
        return;
    s->WantResync = want;
    SendNow(*s);
}

bool PeerWantsResync()
{
    State* s = sState;
    if (!s)
        return false;
    std::lock_guard<std::mutex> lk(s->Lock);
    return s->PeerResync;
}

bool WantsResync()
{
    State* s = sState;
    if (!s)
        return false;
    std::lock_guard<std::mutex> lk(s->Lock);
    return s->WantResync || s->DesyncsSinceRebase > 0;
}

u32 Epoch()
{
    State* s = sState;
    if (!s)
        return 0;
    std::lock_guard<std::mutex> lk(s->Lock);
    return s->Epoch;
}

int SideLink(int timeoutMs)
{
    State* s = sState;
    if (!s)
        return -1;
    bool host = false;
    std::string address;
    int port = kDefaultPort;
    if (!ParseTarget(host, address, port) || port + 1 >= 65536)
        return -1;
    sockaddr_in peer {};
    u32 session = 0;
    {
        std::lock_guard<std::mutex> lk(s->Lock);
        peer = s->Peer;
        session = s->SessionId;
    }
    const long long until = NowUs() + (long long)timeoutMs * 1000;
    int fd = -1;
    if (host)
    {
        const int ls = socket(AF_INET, SOCK_STREAM, 0);
        const int one = 1;
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in a {};
        a.sin_family = AF_INET;
        a.sin_port = htons((u16)(port + 1));
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (ls < 0 || bind(ls, (const sockaddr*)&a, sizeof(a)) != 0 || listen(ls, 1) != 0)
        {
            fprintf(stderr, "dualnet: no side link: cannot listen on port %d: %s\n", port + 1, strerror(errno));
            if (ls >= 0)
                close(ls);
            return -1;
        }
        // (only the other console of the session is taken)
        while (fd < 0)
        {
            const long long left = (until - NowUs()) / 1000;
            pollfd pf {ls, POLLIN, 0};
            if (left <= 0 || poll(&pf, 1, (int)left) <= 0)
                break;
            sockaddr_in from {};
            socklen_t len = sizeof(from);
            const int c = accept(ls, (sockaddr*)&from, &len);
            if (c >= 0 && from.sin_addr.s_addr == peer.sin_addr.s_addr)
                fd = c;
            else if (c >= 0)
                close(c);
        }
        close(ls);
    }
    else
    {
        peer.sin_family = AF_INET;
        peer.sin_port = htons((u16)(port + 1));
        while (fd < 0 && NowUs() < until)
        {
            fd = socket(AF_INET, SOCK_STREAM, 0);
            if (fd >= 0 && connect(fd, (const sockaddr*)&peer, sizeof(peer)) == 0)
                break;
            if (fd >= 0)
                close(fd);
            fd = -1;
            usleep(200000);
        }
    }
    if (fd < 0)
    {
        fprintf(stderr, "dualnet: no side link to the other console\n");
        return -1;
    }
    const int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    // (both say which session it is for)
    const u32 mine[2] = {kSideMagic, session};
    u32 theirs[2] = {};
    if (!SendAll(fd, mine, sizeof(mine)) || !RecvAll(fd, theirs, sizeof(theirs), 5000) || theirs[0] != kSideMagic || theirs[1] != session)
    {
        fprintf(stderr, "dualnet: the side link did not answer for this session\n");
        close(fd);
        return -1;
    }
    return fd;
}

bool SendSnapshot(u32 epoch, const std::vector<u8>& blob)
{
    State* s = sState;
    if (!s || s->Tcp < 0)
        return false;
    std::vector<u8> body(4 + blob.size());
    memcpy(body.data(), &epoch, 4);
    memcpy(body.data() + 4, blob.data(), blob.size());
    std::lock_guard<std::mutex> lk(s->SendLock);
    const long long t0 = NowUs();
    const bool ok = SendMsg(s->Tcp, Msg_Snapshot, body);
    fprintf(stderr, "dualnet: both DSes' state sent to the other console (%zu bytes, %.0f ms)%s\n", body.size(),
            (NowUs() - t0) / 1000.0, ok ? "" : ": FAILED");
    return ok;
}

bool TakeSnapshot(u32& epoch, std::vector<u8>& blob)
{
    State* s = sState;
    if (!s)
        return false;
    std::lock_guard<std::mutex> lk(s->Lock);
    if (!s->SnapReady)
        return false;
    s->SnapReady = false;
    epoch = s->SnapEpoch;
    blob = std::move(s->Snap);
    s->Snap.clear();
    return true;
}

bool SnapshotComing()
{
    State* s = sState;
    return s && (s->SnapComing.load() || s->SnapReady);
}

void Rebase(u32 epoch, int localFrame, int remoteFrame)
{
    State* s = sState;
    if (!s)
        return;
    std::lock_guard<std::mutex> lk(s->Lock);
    s->Epoch = epoch;
    const int d = s->Delay;
    s->LocalTop = s->PeerAckIn = localFrame + d;
    s->RemoteTop = remoteFrame + d;
    for (int i = 0; i < kRing; i++)
        s->RemoteFrame[i] = 0;
    for (int f = remoteFrame + 1; f <= remoteFrame + d; f++)
    {
        s->RemoteFrame[f & kRingMask] = f;
        s->RemoteIn[f & kRingMask] = Input();
    }
    for (int f = localFrame + 1; f <= localFrame + d; f++)
        s->LocalIn[f & kRingMask] = Input();
    // (the hashes start over at the frames as loaded)
    const int top[2] = {s->Local == 0 ? localFrame : remoteFrame, s->Local == 0 ? remoteFrame : localFrame};
    for (int ds = 0; ds < 2; ds++)
    {
        for (int i = 0; i < kRing; i++)
            s->LocalHash[ds][i] = s->RemoteHash[ds][i] = HashSlot();
        s->LocalHashTop[ds] = s->RemoteHashTop[ds] = s->PeerAckHash[ds] = top[ds];
    }
    s->DesyncsSinceRebase = 0;
    s->WantResync = s->PeerResync = false;
    s->LocalStop = s->PeerStop = 0;
    s->LocalFollow = s->PeerFollow = false;
    s->PeerSentUs = 0;
    s->PeerNeed = 0;
    s->LastRecvUs = NowUs();
    fprintf(stderr, "dualnet: resync %u: inputs start over after this console's frame %d and the other's %d\n", epoch, localFrame,
            remoteFrame);
    SendNow(*s);
}

void PutLocal(int frame, const Input& in)
{
    State* s = sState;
    if (!s)
        return;
    std::lock_guard<std::mutex> lk(s->Lock);
    // (the tests' hiccups start at this console's frame)
    const long long now = NowUs();
    while (s->DropNext < s->Drops.size() && frame - s->Delay >= s->Drops[s->DropNext].first)
    {
        s->DropUntilUs = now + (long long)s->Drops[s->DropNext].second * 1000;
        fprintf(stderr, "dualnet: test hiccup at frame %d: nothing in or out for %d ms\n", frame - s->Delay,
                s->Drops[s->DropNext].second);
        s->DropNext++;
    }
    if (frame != s->LocalTop + 1)
    {
        fprintf(stderr, "dualnet: input for frame %d after %d\n", frame, s->LocalTop);
        return;
    }
    s->LocalIn[frame & kRingMask] = in;
    s->LocalTop = frame;
    SendFrames(*s, false);
}

bool GetRemote(int frame, Input& out, const std::atomic<bool>& stop, long long* waitedUs, bool (*giveUp)())
{
    State* s = sState;
    if (waitedUs)
        *waitedUs = 0;
    if (!s)
        return false;
    std::unique_lock<std::mutex> lk(s->Lock);
    if (s->RemoteTop < frame)
    {
        const long long t0 = NowUs();
        while (s->RemoteTop < frame)
        {
            if (stop.load(std::memory_order_relaxed) || s->LostFlag.load() || !s->Running.load() || (giveUp && giveUp()))
                return false;
            s->Cv.wait_for(lk, std::chrono::milliseconds(2));
        }
        const u64 us = (u64)(NowUs() - t0);
        s->Win.Waits++;
        s->Win.WaitUs += us;
        s->Win.WaitMaxUs = std::max(s->Win.WaitMaxUs, us);
        s->All.Waits++;
        s->All.WaitUs += us;
        s->All.WaitMaxUs = std::max(s->All.WaitMaxUs, us);
        if (s->WaitsUs.size() < 1000000)
            s->WaitsUs.push_back((u32)us);
        if (waitedUs)
            *waitedUs = (long long)us;
    }
    out = s->RemoteIn[frame & kRingMask];
    return true;
}

void WakeAll()
{
    if (State* s = sState)
        s->Cv.notify_all();
}

void PutHash(int ds, int frame, u64 hash)
{
    State* s = sState;
    if (!s || ds < 0 || ds > 1)
        return;
    std::lock_guard<std::mutex> lk(s->Lock);
    HashSlot& h = s->LocalHash[ds][frame & kRingMask];
    h.Frame = frame;
    h.Hash = hash;
    if (frame == s->LocalHashTop[ds] + 1)
        s->LocalHashTop[ds] = frame;
    Compare(*s, ds, frame);
}

std::string StatLine()
{
    State* s = sState;
    if (!s)
        return "";
    std::lock_guard<std::mutex> lk(s->Lock);
    char line[512];
    const auto& w = s->Win;
    snprintf(line, sizeof(line),
             "net: sent %llu (%llu again) got %llu dropped %llu bad %llu | rtt %.1f max %.1f ms | waits %llu, %.1f ms, max %.1f | "
             "inputs here %d there %d | hashes compared %d/%d desyncs %d/%d",
             (unsigned long long)w.Sent, (unsigned long long)w.Resent, (unsigned long long)w.Recv, (unsigned long long)w.Dropped,
             (unsigned long long)w.BadPackets, w.RttN ? w.RttSumUs / 1000.0 / w.RttN : 0.0, w.RttMaxUs / 1000.0,
             (unsigned long long)w.Waits, w.WaitUs / 1000.0, w.WaitMaxUs / 1000.0, s->LocalTop, s->RemoteTop, s->Compared[0],
             s->Compared[1], s->Desyncs[0], s->Desyncs[1]);
    s->Win = State::Count();
    return line;
}

void Close()
{
    State* s = sState;
    if (sTcp >= 0)
    {
        close(sTcp);
        sTcp = -1;
    }
    if (!s)
        return;
    {
        std::lock_guard<std::mutex> lk(s->Lock);
        // (said three times: it may be lost like any packet)
        if (s->Running.load())
            for (int i = 0; i < 3; i++)
                SendFrames(*s, false, Packet_Bye);
    }
    {
        // (and on the session's connection, which cannot lose it)
        std::lock_guard<std::mutex> lk(s->SendLock);
        if (s->Tcp >= 0)
            SendMsg(s->Tcp, Msg_Bye, {});
    }
    s->Running.store(false);
    if (s->WakeFd >= 0)
    {
        const u64 one = 1;
        if (write(s->WakeFd, &one, sizeof(one)) < 0) {}
    }
    s->Cv.notify_all();
    if (s->Thread.joinable())
        s->Thread.join();
    {
        auto pct = [](std::vector<u32> v, double p) -> double
        {
            if (v.empty())
                return 0.0;
            std::sort(v.begin(), v.end());
            return v[std::min(v.size() - 1, (size_t)(v.size() * p))] / 1000.0;
        };
        const auto& a = s->All;
        fprintf(stderr,
                "dualnet summary net: packets sent %llu (%llu again), got %llu, dropped %llu, bad %llu | round trip avg %.2f p50 %.2f "
                "p99 %.2f max %.2f ms (%llu) | waits for the other's input %llu, %.1f ms in all, p50 %.2f p99 %.2f max %.2f ms | "
                "inputs here %d there %d\n",
                (unsigned long long)a.Sent, (unsigned long long)a.Resent, (unsigned long long)a.Recv, (unsigned long long)a.Dropped,
                (unsigned long long)a.BadPackets, a.RttN ? a.RttSumUs / 1000.0 / a.RttN : 0.0, pct(s->Rtts, 0.5), pct(s->Rtts, 0.99),
                a.RttMaxUs / 1000.0, (unsigned long long)a.RttN, (unsigned long long)a.Waits, a.WaitUs / 1000.0, pct(s->WaitsUs, 0.5),
                pct(s->WaitsUs, 0.99), a.WaitMaxUs / 1000.0, s->LocalTop, s->RemoteTop);
        for (int ds = 0; ds < 2; ds++)
            fprintf(stderr, "dualnet summary hashes DS %d: %d frames compared with the other console, %d differ%s\n", ds,
                    s->Compared[ds], s->Desyncs[ds],
                    s->FirstDesync[ds] ? (", the first at frame " + std::to_string(s->FirstDesync[ds])).c_str() : "");
    }
    close(s->Udp);
    if (s->Tcp >= 0)
        close(s->Tcp);
    if (s->WakeFd >= 0)
        close(s->WakeFd);
    sState = nullptr;
    delete s;
}

}
}
