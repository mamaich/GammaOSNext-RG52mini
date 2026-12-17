/*
    Copyright 2026 GammaOS

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.
*/

// The emulated-time wireless link between the two DSes of a dual session, see DualLink.h.

#include "DualLink.h"

#include <linux/futex.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <vector>

#include "NDS.h"
#include "Wifi.h"

using melonDS::u16;
using melonDS::u32;
using melonDS::u64;
using melonDS::u8;

namespace MelonNano
{
namespace DualLink
{
namespace
{

// the DS's system clock (33.513982 MHz), what the stamps count
constexpr u64 kSysHz = 33513982;
constexpr u64 kNotWaiting = ~0ull;
// the largest frame melonDS's local wireless passes (LocalMP kMaxFrameSize), and the room a
// host has for each of its clients' replies (Wifi::MPClientReplies)
constexpr int kMaxFrame = 0x948;
constexpr int kReplyRoom = 1024;

enum FrameType : u32
{
    Type_Regular = 0,
    Type_Cmd = 1,
    Type_Reply = 2,
    Type_Ack = 3,
    // not frames: the sender's radio went on (Begin) or off (End), in order with its frames
    Type_On = 0x100,
    Type_Off = 0x101,
};

struct Frame
{
    u64 Stamp = 0;          // the sender's emulated time (system cycles)
    u64 WifiStamp = 0;      // the sender's wireless clock (us) when it sent
    u32 Type = 0;
    u16 Aid = 0;
    std::vector<u8> Data;
};

// A wait, as the other DS sees it: (the time it needs the other's clock to pass << 1) | kind
constexpr u64 kKindReceive = 1;    // a receive (CheckRX): never decides on the other being stuck
                                   // against a host waiting for its replies
constexpr u64 kKindReplies = 0;    // a host waiting for the replies to its command

struct alignas(64) Side
{
    // written by this DS's thread, read by the other's: its published time (NDS::LinkClock,
    // stored by the emulation at its slice ends) and the wait it is in
    std::atomic<u64>* Time = nullptr;
    alignas(64) std::atomic<u64> Wait {kNotWaiting};
    alignas(64) std::atomic<u32> WakeSeq {0};
    std::atomic<u32> Sleeping {0};
    // the frames sent to this DS (the other DS adds, this one takes)
    alignas(64) std::mutex Lock;
    std::deque<Frame> Frames;       // regular frames, commands, acknowledgements, radio on/off
    std::deque<Frame> Replies;      // replies to this DS's commands
    // how many Frames holds (set under Lock): a look with nothing queued takes no lock (a
    // joined DS looks for its host's frames at every 8 us of emulated time)
    std::atomic<u32> Queued {0};

    // this DS's own (its thread only)
    melonDS::NDS* Nds = nullptr;
    bool PeerOn = false;            // the other's radio, as far as this DS has seen
    bool HostSeen = false;          // a command came from the other (it is this DS's host)
    u64 AcceptFrom = 0;             // frames stamped before this DS's radio went on are not seen
    u64 CmdStamp = 0;               // this DS's last command: older replies are stale
    Counters Count;
    // held between frames on the way to a resync (Release)
    std::atomic<bool> Held {false};
};

Side gSide[2];
std::atomic<bool> gOpen {false};
std::atomic<bool> gAbort {false};
std::atomic<bool> gRelease {false};
u64 gDelay = 0;          // LinkDelay, system cycles
u64 gWindow = 0;         // ReplyWindow, system cycles
long long gSpinNs = 0;   // how long a wait spins before it sleeps

long long NowNs()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000000ll + t.tv_nsec;
}

u64 EnvUs(const char* name, u64 fallback)
{
    const char* e = getenv(name);
    if (!e || !*e)
        return fallback;
    return strtoull(e, nullptr, 0);
}

u64 UsToCycles(u64 us)
{
    return (us * kSysHz + 999999) / 1000000;
}

void Wake(Side& s)
{
    s.WakeSeq.fetch_add(1, std::memory_order_seq_cst);
    if (s.Sleeping.load(std::memory_order_seq_cst))
        syscall(SYS_futex, &s.WakeSeq, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
}

// this DS's time, published: it waits or decides at it, and sends nothing stamped earlier
u64 PublishNow(Side& me)
{
    const u64 now = me.Nds->GetSysTimestamp();
    if (now > me.Time->load(std::memory_order_relaxed))
        me.Time->store(now, std::memory_order_release);
    return now;
}

// The other DS is stuck: it waits for this DS's clock to pass a time this DS is not past
// (this DS waits too, so it will not move), and has nothing in its queue that would end the
// wait. A receive takes that only from another receive (two at the very same time); a host
// waiting for replies takes it from any wait.
bool PeerStuck(Side& me, Side& peer, bool replies)
{
    // (on the way to a resync: a DS held between frames will not move, see Release)
    if (gRelease.load(std::memory_order_acquire) && peer.Held.load(std::memory_order_acquire))
        return true;
    const u64 w = peer.Wait.load(std::memory_order_seq_cst);
    if (w == kNotWaiting)
        return false;
    const u64 need = w >> 1;
    const u64 kind = w & 1;
    if (need < me.Time->load(std::memory_order_relaxed))
        return false;
    if (!replies && kind == kKindReplies)
        return false;
    std::lock_guard<std::mutex> lk(peer.Lock);
    // (a frame or reply it could take still wakes it: not stuck yet)
    const std::deque<Frame>& q = kind == kKindReplies ? peer.Replies : peer.Frames;
    return q.empty() || q.front().Stamp > need;
}

void Report(Side& me, Side& peer)
{
    auto line = [](const char* who, Side& s)
    {
        const u64 w = s.Wait.load();
        size_t frames, replies;
        u64 front = 0;
        {
            std::lock_guard<std::mutex> lk(s.Lock);
            frames = s.Frames.size();
            replies = s.Replies.size();
            if (!s.Frames.empty())
                front = s.Frames.front().Stamp;
        }
        fprintf(stderr, "dualnet: %s time %llu sys %llu wait %s %llu, %zu frames (first %llu), %zu replies, peer on %d host %d\n", who,
                (unsigned long long)s.Time->load(), (unsigned long long)s.Nds->GetSysTimestamp(),
                w == kNotWaiting ? "none" : (w & 1) ? "receive" : "replies", (unsigned long long)(w == kNotWaiting ? 0 : w >> 1),
                frames, (unsigned long long)front, replies, s.PeerOn ? 1 : 0, s.HostSeen ? 1 : 0);
    };
    fprintf(stderr, "dualnet: a wait over 2 s\n");
    line(&me == &gSide[0] ? "A (waiting)" : "B (waiting)", me);
    line(&peer == &gSide[0] ? "A" : "B", peer);
}

// The wait itself: spins (a DS's core is its own), then sleeps in short slices; anything
// sent to this DS, the other's frame start or end, and the other starting a wait wake it.
class Waiting
{
public:
    Waiting(Side& me, Side& peer, u64 need, u64 kind) : Me(me), Peer(peer)
    {
        Me.Wait.store((need << 1) | kind, std::memory_order_seq_cst);
        // (the other may be waiting for this DS to be stuck)
        Wake(Peer);
        Start = NowNs();
    }
    ~Waiting()
    {
        Me.Wait.store(kNotWaiting, std::memory_order_release);
        const u64 ns = (u64)(NowNs() - Start);
        Me.Count.WaitNs += ns;
        Me.Count.WaitMaxNs = std::max(Me.Count.WaitMaxNs, ns);
        Me.Count.Waits++;
    }
    // (before the looks at the queue and the other's clock: what a wake after them changes)
    u32 Mark() const { return Me.WakeSeq.load(std::memory_order_seq_cst); }
    void Pause(u32 mark)
    {
        if (++Spins < 64 || NowNs() - Start < gSpinNs)
        {
            asm volatile("yield");
            return;
        }
        if (!Told && NowNs() - Start > 2000000000ll)
        {
            // (a wait this long is a fault: what both sides are at)
            Told = true;
            Report(Me, Peer);
        }
        Me.Sleeping.store(1, std::memory_order_seq_cst);
        if (Me.WakeSeq.load(std::memory_order_seq_cst) == mark)
        {
            const timespec slice {0, 100 * 1000};
            syscall(SYS_futex, &Me.WakeSeq, FUTEX_WAIT_PRIVATE, mark, &slice, nullptr, 0);
        }
        Me.Sleeping.store(0, std::memory_order_relaxed);
    }

private:
    Side& Me;
    Side& Peer;
    long long Start = 0;
    u32 Spins = 0;
    bool Told = false;
};

// The next frame in this DS's queue stamped up to limit, radio marks taken on the way. 1: a
// frame (out), 0: none up to limit, -1: none, and the other DS (this DS's host) went off.
int TakeFrame(Side& me, u64 limit, Frame& out, bool hostCall)
{
    if (me.Queued.load(std::memory_order_acquire) == 0)
        return (hostCall && me.HostSeen && !me.PeerOn) ? -1 : 0;
    std::lock_guard<std::mutex> lk(me.Lock);
    struct Count
    {
        Side& S;
        ~Count() { S.Queued.store((u32)S.Frames.size(), std::memory_order_release); }
    } count {me};
    while (!me.Frames.empty() && me.Frames.front().Stamp <= limit)
    {
        Frame& f = me.Frames.front();
        if (f.Type == Type_On || f.Type == Type_Off)
        {
            me.PeerOn = f.Type == Type_On;
            me.Frames.pop_front();
            continue;
        }
        if (f.Stamp < me.AcceptFrom)
        {
            me.Frames.pop_front();
            continue;
        }
        out = std::move(f);
        me.Frames.pop_front();
        if (out.Type == Type_Cmd)
            me.HostSeen = true;
        return 1;
    }
    // (melonDS's local wireless: a joined DS hears its host is gone when it next looks for it)
    if (hostCall && me.HostSeen && !me.PeerOn)
        return -1;
    return 0;
}

// a frame handed to the wireless: its data and the sender's clock as of now (see DualLink.h)
int Deliver(const Frame& f, u64 now, u8* data, u64* timestamp)
{
    const int len = std::min((int)f.Data.size(), kMaxFrame);
    if (len)
        memcpy(data, f.Data.data(), len);
    if (timestamp)
    {
        const u64 airUs = ((now - f.Stamp) * 1000000 / kSysHz) & ~(u64)7;
        *timestamp = f.WifiStamp + airUs;
    }
    return len;
}

// a receive at this DS's time, frames seen up to that time - delay
int Receive(int inst, u8* data, u64* timestamp, u64 delay, bool hostCall)
{
    if (!gOpen.load(std::memory_order_acquire))
        return 0;
    Side& me = gSide[inst & 1];
    Side& peer = gSide[(inst & 1) ^ 1];
    const u64 now = PublishNow(me);
    const u64 limit = now >= delay ? now - delay : 0;
    Frame f;
    int got = TakeFrame(me, limit, f, hostCall);
    if (got == 0 && peer.Time->load(std::memory_order_acquire) <= limit)
    {
        // the other DS may still send something stamped up to limit: wait until it is past
        Waiting w(me, peer, limit, kKindReceive);
        for (;;)
        {
            const u32 mark = w.Mark();
            got = TakeFrame(me, limit, f, hostCall);
            if (got != 0 || gAbort.load(std::memory_order_relaxed))
                break;
            if (peer.Time->load(std::memory_order_acquire) > limit)
            {
                got = TakeFrame(me, limit, f, hostCall);
                break;
            }
            if (PeerStuck(me, peer, false))
            {
                got = TakeFrame(me, limit, f, hostCall);
                if (got == 0)
                    me.Count.Stuck++;
                break;
            }
            w.Pause(mark);
        }
    }
    if (got <= 0)
        return got;
    return Deliver(f, now, data, timestamp);
}

int Send(int inst, u32 type, const u8* data, int len, u64 timestamp, u16 aid)
{
    if (!gOpen.load(std::memory_order_acquire))
        return 0;
    if (len < 0 || len > kMaxFrame)
        return 0;
    Side& me = gSide[inst & 1];
    Side& peer = gSide[(inst & 1) ^ 1];
    Frame f;
    f.Stamp = me.Nds->GetSysTimestamp();
    f.WifiStamp = timestamp;
    f.Type = type;
    f.Aid = aid;
    if (len && data)
        f.Data.assign(data, data + len);
    if (type == Type_Cmd)
    {
        me.CmdStamp = f.Stamp;
        me.Count.Commands++;
    }
    if (type != Type_On && type != Type_Off)
        me.Count.Sent++;
    {
        std::lock_guard<std::mutex> lk(peer.Lock);
        if (type == Type_Reply)
            peer.Replies.push_back(std::move(f));
        else
        {
            peer.Frames.push_back(std::move(f));
            peer.Queued.store((u32)peer.Frames.size(), std::memory_order_release);
        }
    }
    // (the frame is in before any later store of this DS's clock: the other DS, seeing the
    // clock past the frame's stamp, finds it in its queue. The emulation stores the clock
    // without ordering of its own, NDS::RunSystem)
    std::atomic_thread_fence(std::memory_order_release);
    Wake(peer);
    return len;
}

} // namespace

void Open(melonDS::NDS& a, melonDS::NDS& b)
{
    gDelay = UsToCycles(EnvUs("MELONDS_DUALNET_DELAYUS", 1024));
    gWindow = UsToCycles(EnvUs("MELONDS_DUALNET_REPLYUS", 1024));
    gSpinNs = (long long)EnvUs("MELONDS_DUALNET_SPINUS", 300) * 1000;
    if (gDelay == 0)
        gDelay = 1;     // (two receives at one time would wait for each other, see DualLink.h)
    melonDS::NDS* n[2] = {&a, &b};
    for (int i = 0; i < 2; i++)
    {
        Side& s = gSide[i];
        {
            std::lock_guard<std::mutex> lk(s.Lock);
            s.Frames.clear();
            s.Replies.clear();
            s.Queued.store(0);
        }
        s.Nds = n[i];
        s.PeerOn = false;
        s.HostSeen = false;
        s.AcceptFrom = 0;
        s.CmdStamp = 0;
        s.Count = Counters();
        s.Wait.store(kNotWaiting);
        s.Time = &n[i]->LinkClock;
        s.Time->store(n[i]->GetSysTimestamp(), std::memory_order_release);
        n[i]->Wifi.SetEmulatedLink(true);
    }
    gAbort.store(false);
    gRelease.store(false);
    gOpen.store(true, std::memory_order_release);
    fprintf(stderr, "dualnet: link in emulated time, regular frames %llu cycles (%.0f us) late, replies within %llu cycles (%.0f us)\n",
            (unsigned long long)gDelay, gDelay * 1e6 / kSysHz, (unsigned long long)gWindow, gWindow * 1e6 / kSysHz);
}

void Abort()
{
    gAbort.store(true);
    Wake(gSide[0]);
    Wake(gSide[1]);
}

void Close()
{
    Abort();
    gOpen.store(false, std::memory_order_release);
    for (Side& s : gSide)
    {
        if (s.Nds)
            s.Nds->Wifi.SetEmulatedLink(false);
        s.Nds = nullptr;
        s.Time = nullptr;
        std::lock_guard<std::mutex> lk(s.Lock);
        s.Frames.clear();
        s.Replies.clear();
        s.Queued.store(0);
    }
}

bool Active() { return gOpen.load(std::memory_order_relaxed); }

void Nudge(int inst) { Wake(gSide[inst & 1]); }

void Begin(int inst)
{
    if (!gOpen.load(std::memory_order_acquire))
        return;
    Side& me = gSide[inst & 1];
    // (melonDS's local wireless: what was sent before a console's radio went on is not seen)
    me.AcceptFrom = me.Nds->GetSysTimestamp();
    Send(inst, Type_On, nullptr, 0, 0, 0);
}

void End(int inst)
{
    Send(inst, Type_Off, nullptr, 0, 0, 0);
}

int SendPacket(int inst, const u8* data, int len, u64 timestamp) { return Send(inst, Type_Regular, data, len, timestamp, 0); }
int SendCmd(int inst, const u8* data, int len, u64 timestamp) { return Send(inst, Type_Cmd, data, len, timestamp, 0); }
int SendAck(int inst, const u8* data, int len, u64 timestamp) { return Send(inst, Type_Ack, data, len, timestamp, 0); }
int SendReply(int inst, const u8* data, int len, u64 timestamp, u16 aid)
{
    // (an empty reply says this console has nothing: the host stops waiting for it)
    return Send(inst, Type_Reply, data, len, timestamp, aid);
}

int RecvPacket(int inst, u8* data, u64* timestamp) { return Receive(inst, data, timestamp, gDelay, false); }
int RecvHostPacket(int inst, u8* data, u64* timestamp) { return Receive(inst, data, timestamp, 0, true); }

u16 RecvReplies(int inst, u8* data, u64 timestamp, u16 aidmask)
{
    if (!gOpen.load(std::memory_order_acquire))
        return 0;
    Side& me = gSide[inst & 1];
    Side& peer = gSide[(inst & 1) ^ 1];
    const u64 now = PublishNow(me);
    // (melonDS's local wireless: no wait when no other console's radio is on)
    if (!me.PeerOn)
    {
        me.Count.RepliesMissed++;
        return 0;
    }
    const u64 deadline = now + gWindow;
    // 1: a reply taken (ret), 0: none yet
    u16 ret = 0;
    auto take = [&]() -> bool
    {
        std::lock_guard<std::mutex> lk(me.Lock);
        // (replies to an earlier command are stale)
        while (!me.Replies.empty() && me.Replies.front().Stamp < me.CmdStamp)
            me.Replies.pop_front();
        if (me.Replies.empty() || me.Replies.front().Stamp > deadline)
            return false;
        Frame& f = me.Replies.front();
        if (!f.Data.empty() && f.Aid >= 1 && f.Aid <= 15)
        {
            memcpy(&data[(f.Aid - 1) * kReplyRoom], f.Data.data(), std::min((int)f.Data.size(), kReplyRoom));
            ret |= (u16)(1 << f.Aid);
        }
        me.Count.ReplyLateMax = std::max(me.Count.ReplyLateMax, f.Stamp > now ? f.Stamp - now : 0);
        me.Replies.pop_front();
        return true;
    };
    bool got = take();
    if (!got)
    {
        Waiting w(me, peer, deadline, kKindReplies);
        for (;;)
        {
            const u32 mark = w.Mark();
            if ((got = take()) || gAbort.load(std::memory_order_relaxed))
                break;
            if (peer.Time->load(std::memory_order_acquire) > deadline)
            {
                got = take();
                break;
            }
            if (PeerStuck(me, peer, true))
            {
                got = take();
                if (!got)
                    me.Count.Stuck++;
                break;
            }
            w.Pause(mark);
        }
    }
    if (got)
        me.Count.RepliesGot++;
    else
        me.Count.RepliesMissed++;
    (void)aidmask;
    (void)timestamp;
    return ret;
}

Counters Take(int inst)
{
    Side& s = gSide[inst & 1];
    Counters c = s.Count;
    s.Count = Counters();
    return c;
}

void Release(bool on)
{
    gRelease.store(on, std::memory_order_release);
    if (!on)
        for (Side& s : gSide)
            s.Held.store(false);
    Wake(gSide[0]);
    Wake(gSide[1]);
}

bool InWait(int inst)
{
    return gSide[inst & 1].Wait.load(std::memory_order_acquire) != kNotWaiting;
}

void SetHeld(int inst, bool held)
{
    gSide[inst & 1].Held.store(held, std::memory_order_release);
    Wake(gSide[(inst & 1) ^ 1]);
}

namespace
{

void PutRaw(std::vector<u8>& out, const void* p, size_t n)
{
    out.insert(out.end(), (const u8*)p, (const u8*)p + n);
}

bool GetRaw(const std::vector<u8>& in, size_t& at, void* p, size_t n)
{
    if (at + n > in.size())
        return false;
    memcpy(p, in.data() + at, n);
    at += n;
    return true;
}

void PutFrames(std::vector<u8>& out, const std::deque<Frame>& q)
{
    const u32 n = (u32)q.size();
    PutRaw(out, &n, 4);
    for (const Frame& f : q)
    {
        PutRaw(out, &f.Stamp, 8);
        PutRaw(out, &f.WifiStamp, 8);
        PutRaw(out, &f.Type, 4);
        PutRaw(out, &f.Aid, 2);
        const u32 len = (u32)f.Data.size();
        PutRaw(out, &len, 4);
        PutRaw(out, f.Data.data(), len);
    }
}

bool GetFrames(const std::vector<u8>& in, size_t& at, std::deque<Frame>& q)
{
    u32 n = 0;
    if (!GetRaw(in, at, &n, 4) || n > 100000)
        return false;
    q.clear();
    for (u32 i = 0; i < n; i++)
    {
        Frame f;
        u32 len = 0;
        if (!GetRaw(in, at, &f.Stamp, 8) || !GetRaw(in, at, &f.WifiStamp, 8) || !GetRaw(in, at, &f.Type, 4) ||
            !GetRaw(in, at, &f.Aid, 2) || !GetRaw(in, at, &len, 4) || len > (u32)kMaxFrame * 2 || at + len > in.size())
            return false;
        f.Data.assign(in.data() + at, in.data() + at + len);
        at += len;
        q.push_back(std::move(f));
    }
    return true;
}

}

std::vector<u8> SaveState(int dsA)
{
    std::vector<u8> out;
    const u32 magic = 0x4B4C4447;   // "GDLK"
    PutRaw(out, &magic, 4);
    // (DS 0's side first: the other console shows the other DS)
    for (int ds = 0; ds < 2; ds++)
    {
        Side& s = gSide[ds == dsA ? 0 : 1];
        std::lock_guard<std::mutex> lk(s.Lock);
        PutFrames(out, s.Frames);
        PutFrames(out, s.Replies);
        const u8 flags = (s.PeerOn ? 1 : 0) | (s.HostSeen ? 2 : 0);
        PutRaw(out, &flags, 1);
        PutRaw(out, &s.AcceptFrom, 8);
        PutRaw(out, &s.CmdStamp, 8);
    }
    return out;
}

bool LoadState(const std::vector<u8>& data, int dsA)
{
    size_t at = 0;
    u32 magic = 0;
    if (!GetRaw(data, at, &magic, 4) || magic != 0x4B4C4447)
        return false;
    for (int ds = 0; ds < 2; ds++)
    {
        Side& s = gSide[ds == dsA ? 0 : 1];
        std::lock_guard<std::mutex> lk(s.Lock);
        u8 flags = 0;
        if (!GetFrames(data, at, s.Frames) || !GetFrames(data, at, s.Replies) || !GetRaw(data, at, &flags, 1) ||
            !GetRaw(data, at, &s.AcceptFrom, 8) || !GetRaw(data, at, &s.CmdStamp, 8))
            return false;
        s.PeerOn = (flags & 1) != 0;
        s.HostSeen = (flags & 2) != 0;
        s.Queued.store((u32)s.Frames.size(), std::memory_order_release);
    }
    return true;
}

void Republish()
{
    for (Side& s : gSide)
        if (s.Nds && s.Time)
            s.Time->store(s.Nds->GetSysTimestamp(), std::memory_order_release);
}

u64 LinkDelay() { return gDelay; }
u64 ReplyWindow() { return gWindow; }

}
}
