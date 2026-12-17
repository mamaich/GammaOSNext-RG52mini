/*
    Copyright 2026 GammaOS

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.
*/

// Dual DS sessions, see DualDs.h.

#include "DualDs.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/system_properties.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "NDS.h"
#include "GPU.h"
#include "Savestate.h"
#include "GPU_Soft.h"
#include "DualCapture.h"
#include "DualStart.h"
#include "DualLink.h"
#include "DualNet.h"
#include "frontend.h"

using melonDS::NDS;
using melonDS::s16;
using melonDS::u16;
using melonDS::u32;
using melonDS::u64;
using melonDS::u8;

namespace MelonNano
{
namespace DualDs
{
namespace
{

int sTagByte = 0;
std::atomic<bool> sActive {false};
bool sNoSave = false;
int sShown = -1;
int sAgreedFast = -1;
std::atomic<bool> sLocalLid {false};
// the player's keys (SetKeyMask's) and touch (bit 31 touching, x << 16 | y) for DS A's hook
std::atomic<u32> sLocalKeys {0xFFF};
std::atomic<u32> sLocalTouch {0};
// the player's microphone level for DS A's next frame (SetLocalMic)
std::atomic<int> sLocalMic {0};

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

// nothing drawn, no capture written (MELONDS_DUALDS_RENDER=blank)
class BlankRenderer : public melonDS::Renderer
{
public:
    explicit BlankRenderer(melonDS::GPU& gpu) : Renderer(gpu) { memset(Black, 0, sizeof(Black)); }
    bool Init() override { return true; }
    void Reset() override {}
    void Stop() override {}
    void SetRenderSettings(melonDS::RendererSettings&) override {}
    void DrawScanline(u32) override {}
    void DrawSprites(u32) override {}
    void Start3DRendering() override {}
    void Finish3DRendering() override {}
    void Restart3DRendering() override {}
    void VBlank() override {}
    void VBlankEnd() override {}
    void AllocCapture(u32, u32, u32) override {}
    void SyncVRAMCapture(u32, u32, u32, bool) override {}
    bool GetFramebuffers(void** top, void** bottom) override
    {
        *top = Black;
        *bottom = Black;
        return true;
    }

private:
    u32 Black[256 * 192];
};

// ---- inputs by frame ----

struct Input
{
    u32 Keys = 0xFFF;       // SetKeyMask's: a bit clear is a key held
    u16 TouchX = 0, TouchY = 0xFFF;
    bool Lid = false;
    u8 Mic = 0;
    bool operator==(const Input& o) const
    {
        return Keys == o.Keys && TouchX == o.TouchX && TouchY == o.TouchY && Lid == o.Lid && Mic == o.Mic;
    }
};

Input ReadInput(NDS& nds)
{
    Input in;
    in.Keys = (nds.KeyInput & 0x3FF) | (((nds.KeyInput >> 16) & 0x3) << 10);
    nds.SPI.GetTSC()->GetTouchCoords(in.TouchX, in.TouchY);
    in.Lid = nds.IsLidClosed();
    return in;
}

void ApplyInput(NDS& nds, const Input& in)
{
    nds.SetKeyMask(in.Keys);
    if (in.TouchY == 0xFFF)
        nds.ReleaseScreen();
    else
        nds.TouchScreen(in.TouchX, in.TouchY);
    if (nds.IsLidClosed() != in.Lid)
        nds.SetLidClosed(in.Lid);
}

DualNet::Input ToNet(const Input& in)
{
    DualNet::Input n;
    n.Keys = (u16)(in.Keys & 0xFFF);
    n.Touching = in.TouchY != 0xFFF;
    n.TouchX = n.Touching ? (u8)std::min<u16>(in.TouchX, 255) : 0;
    n.TouchY = n.Touching ? (u8)std::min<u16>(in.TouchY, 191) : 0;
    n.Lid = in.Lid;
    n.Mic = in.Mic;
    return n;
}

Input FromNet(const DualNet::Input& n)
{
    Input in;
    in.Keys = n.Keys & 0xFFF;
    in.TouchX = n.Touching ? n.TouchX : 0;
    in.TouchY = n.Touching ? n.TouchY : 0xFFF;
    in.Lid = n.Lid;
    in.Mic = n.Mic;
    return in;
}

// the inputs of a replay for one DS: from each listed frame on, until the next
struct Track
{
    std::map<int, Input> At;
    bool Of(int frame, Input& out) const
    {
        auto it = At.upper_bound(frame);
        if (it == At.begin())
            return false;
        out = std::prev(it)->second;
        return true;
    }
};
Track sReplay[2];
bool sReplaying = false;
// a network session's scripted player (MELONDS_DUALNET_SCRIPT): this console's player's inputs
// from a recording, sampled like the player's (tests: both consoles driven by one recording)
Track sScript;
bool sScripted = false;
FILE* sRecord = nullptr;
std::mutex sRecordLock;
Input sRecorded[2];
bool sRecordedAny[2] = {false, false};

// (by DS: A is DS 0, B DS 1, whichever this console shows)
void Record(int ds, int frame, const Input& in)
{
    if (!sRecord)
        return;
    if (sRecordedAny[ds] && sRecorded[ds] == in)
        return;
    sRecorded[ds] = in;
    sRecordedAny[ds] = true;
    std::lock_guard<std::mutex> lk(sRecordLock);
    fprintf(sRecord, "%c %d %03x %u %u %d\n", ds ? 'B' : 'A', frame, in.Keys, in.TouchX, in.TouchY, in.Lid ? 1 : 0);
    fflush(sRecord);
}

bool LoadReplay(const char* path)
{
    FILE* f = fopen(path, "r");
    if (!f)
    {
        fprintf(stderr, "dualds: no replay %s: %s\n", path, strerror(errno));
        return false;
    }
    char line[128];
    int n = 0;
    while (fgets(line, sizeof(line), f))
    {
        char who = 0;
        int frame = 0, lid = 0;
        unsigned keys = 0, tx = 0, ty = 0;
        if (sscanf(line, " %c %d %x %u %u %d", &who, &frame, &keys, &tx, &ty, &lid) != 6 || (who != 'A' && who != 'B'))
            continue;
        Input in;
        in.Keys = keys & 0xFFF;
        in.TouchX = (u16)tx;
        in.TouchY = (u16)ty;
        in.Lid = lid != 0;
        sReplay[who == 'B' ? 1 : 0].At[frame] = in;
        n++;
    }
    fclose(f);
    fprintf(stderr, "dualds: replay %s, %d input changes (DS 0 %zu, DS 1 %zu)\n", path, n, sReplay[0].At.size(), sReplay[1].At.size());
    return true;
}

// DS B's keys for tests without a replay: the property, read at the start of its frames
Input PropInput(const Input& last)
{
    Input in = last;
    char v[PROP_VALUE_MAX] = {};
    __system_property_get("debug.dualds.keys", v);
    in.Keys = ~(u32)strtoul(v, nullptr, 16) & 0xFFF;
    in.TouchX = 0;
    in.TouchY = 0xFFF;
    return in;
}

// ---- the per-frame hash (the one a network session compares) ----
//
// A cheap look at a DS after its frame: both CPUs' registers, palette and OAM every frame,
// and a slice of the rest that moves on every frame (main RAM in 64 KB pieces, VRAM in 16 KB
// pieces, shared and ARM7 WRAM in 4 KB pieces), so a difference in any byte shows within
// 64 frames, one in the registers at once.
u64 Mix(u64 h, const void* data, size_t len)
{
    const u8* p = (const u8*)data;
    size_t i = 0;
    for (; i + 8 <= len; i += 8)
    {
        u64 v;
        memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
    }
    for (; i < len; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

u64 QuickHash(NDS& nds, int frame)
{
    u64 h = 0xCBF29CE484222325ull ^ (u64)frame;
    u32 regs[36];
    memcpy(regs, nds.ARM9.R, 16 * 4);
    regs[16] = nds.ARM9.CPSR;
    memcpy(regs + 17, nds.ARM7.R, 16 * 4);
    regs[33] = nds.ARM7.CPSR;
    regs[34] = nds.IF[0];
    regs[35] = nds.IF[1];
    h = Mix(h, regs, sizeof(regs));
    melonDS::GPU& g = nds.GPU;
    h = Mix(h, g.Palette, sizeof(g.Palette));
    h = Mix(h, g.OAM, sizeof(g.OAM));
    const u32 mainLen = nds.MainRAMMask + 1;
    const u32 mainPieces = std::max<u32>(1, mainLen / 0x10000);
    h = Mix(h, nds.MainRAM + (u32)(frame % mainPieces) * 0x10000, std::min<u32>(mainLen, 0x10000));
    // VRAM A to I as one run of 16 KB pieces
    static const u32 kBankLen[9] = {0x20000, 0x20000, 0x20000, 0x20000, 0x10000, 0x4000, 0x4000, 0x8000, 0x4000};
    u32 piece = (u32)frame % 41;
    for (int b = 0; b < 9; b++)
    {
        const u32 n = kBankLen[b] / 0x4000;
        if (piece < n)
        {
            h = Mix(h, g.VRAM[b] + piece * 0x4000, 0x4000);
            break;
        }
        piece -= n;
    }
    const u32 wram = (u32)frame % 24;
    if (wram < 8)
        h = Mix(h, nds.SharedWRAM + wram * 0x1000, std::min<u32>(0x1000, nds.SharedWRAMSize));
    else
        h = Mix(h, nds.ARM7WRAM + ((wram - 8) * 0x1000) % std::max<u32>(0x1000, nds.ARM7WRAMSize), 0x1000);
    return h;
}

// ---- the counters, one record per frame and DS ----

struct FrameRec
{
    int RunUs = 0;          // the whole RunFrame
    int WaitUs = 0;         // waiting on the link inside it
    int WaitMaxUs = 0;
    int GateUs = 0;         // waiting before it (DS A: for DS B behind; DS B: for its inputs)
    int NetUs = 0;          // of that, for the other console's input (DS B)
    u32 Waits = 0, Cmds = 0, Got = 0, Missed = 0, Stuck = 0, Sent = 0;
    int LateUs = 0;
};

struct Stats
{
    std::mutex Lock;
    std::vector<FrameRec> All[2];
    size_t Printed[2] = {0, 0};
};
Stats sStats;
bool sFrameLog = false;

FrameRec Finish(int inst, long long runUs, int gateUs)
{
    const DualLink::Counters c = DualLink::Take(inst);
    FrameRec r;
    r.RunUs = (int)runUs;
    r.WaitUs = (int)(c.WaitNs / 1000);
    r.WaitMaxUs = (int)(c.WaitMaxNs / 1000);
    r.GateUs = gateUs;
    r.Waits = c.Waits;
    r.Cmds = c.Commands;
    r.Got = c.RepliesGot;
    r.Missed = c.RepliesMissed;
    r.Stuck = c.Stuck;
    r.Sent = c.Sent;
    r.LateUs = (int)(c.ReplyLateMax * 1000000 / 33513982);
    return r;
}

int Pct(std::vector<int> v, double p)
{
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, (size_t)(v.size() * p))];
}

void PrintWindow(const std::string& extra)
{
    FrameRec sum[2] {};
    int maxRun[2] = {0, 0}, maxWait[2] = {0, 0}, n[2] = {0, 0};
    {
        std::lock_guard<std::mutex> lk(sStats.Lock);
        for (int i = 0; i < 2; i++)
        {
            const std::vector<FrameRec>& all = sStats.All[i];
            for (size_t k = sStats.Printed[i]; k < all.size(); k++)
            {
                const FrameRec& r = all[k];
                sum[i].RunUs += r.RunUs;
                sum[i].WaitUs += r.WaitUs;
                sum[i].GateUs += r.GateUs;
                sum[i].NetUs += r.NetUs;
                sum[i].Waits += r.Waits;
                sum[i].Cmds += r.Cmds;
                sum[i].Got += r.Got;
                sum[i].Missed += r.Missed;
                sum[i].Stuck += r.Stuck;
                sum[i].Sent += r.Sent;
                sum[i].LateUs = std::max(sum[i].LateUs, r.LateUs);
                maxRun[i] = std::max(maxRun[i], r.RunUs);
                maxWait[i] = std::max(maxWait[i], r.WaitUs);
                n[i]++;
            }
            sStats.Printed[i] = all.size();
        }
    }
    auto avg = [](int v, int k) { return k ? v / 1000.0 / k : 0.0; };
    const std::string net = (DualNet::Active() ? " | " + DualNet::StatLine() : "") + extra;
    fprintf(stderr,
            "dualnet: A %d frames run %.2f max %.2f ms, own %.2f, link wait %.2f max %.2f ms (%u waits), gate %.2f | "
            "B %d frames run %.2f max %.2f ms, own %.2f, link wait %.2f max %.2f ms (%u waits), gate %.2f (net %.2f) | "
            "A sent %u cmds %u replies %u/%u stuck %u late %.0f us | B sent %u cmds %u replies %u/%u stuck %u late %.0f us%s\n",
            n[0], avg(sum[0].RunUs, n[0]), maxRun[0] / 1000.0, avg(sum[0].RunUs - sum[0].WaitUs, n[0]), avg(sum[0].WaitUs, n[0]),
            maxWait[0] / 1000.0, sum[0].Waits, avg(sum[0].GateUs, n[0]),
            n[1], avg(sum[1].RunUs, n[1]), maxRun[1] / 1000.0, avg(sum[1].RunUs - sum[1].WaitUs, n[1]), avg(sum[1].WaitUs, n[1]),
            maxWait[1] / 1000.0, sum[1].Waits, avg(sum[1].GateUs, n[1]), avg(sum[1].NetUs, n[1]),
            sum[0].Sent, sum[0].Cmds, sum[0].Got, sum[0].Got + sum[0].Missed, sum[0].Stuck, (double)sum[0].LateUs,
            sum[1].Sent, sum[1].Cmds, sum[1].Got, sum[1].Got + sum[1].Missed, sum[1].Stuck, (double)sum[1].LateUs, net.c_str());
}

void PrintSummary()
{
    std::lock_guard<std::mutex> lk(sStats.Lock);
    for (int i = 0; i < 2; i++)
    {
        std::vector<FrameRec> v = sStats.All[i];
        // (the first 10 s: start up, the JIT warming up)
        if (v.size() > 600)
            v.erase(v.begin(), v.begin() + 600);
        if (v.empty())
            continue;
        std::vector<int> run, own, wait, gate;
        long long sRun = 0, sOwn = 0, sWait = 0, sGate = 0, sNet = 0;
        int netFrames = 0;
        for (const FrameRec& r : v)
        {
            run.push_back(r.RunUs);
            own.push_back(r.RunUs - r.WaitUs);
            wait.push_back(r.WaitUs);
            gate.push_back(r.GateUs);
            sRun += r.RunUs;
            sOwn += r.RunUs - r.WaitUs;
            sWait += r.WaitUs;
            sGate += r.GateUs;
            sNet += r.NetUs;
            netFrames += r.NetUs > 0;
        }
        const double k = (double)v.size() * 1000.0;
        fprintf(stderr,
                "dualnet summary %c: %zu frames | run avg %.2f p50 %.2f p99 %.2f max %.2f | own avg %.2f p99 %.2f max %.2f | "
                "link wait avg %.2f p99 %.2f max %.2f | gate avg %.2f p99 %.2f max %.2f ms | waited for the network in %d frames, "
                "%.2f ms a frame\n",
                i ? 'B' : 'A', v.size(), sRun / k, Pct(run, 0.5) / 1000.0, Pct(run, 0.99) / 1000.0, Pct(run, 1.0) / 1000.0,
                sOwn / k, Pct(own, 0.99) / 1000.0, Pct(own, 1.0) / 1000.0, sWait / k, Pct(wait, 0.99) / 1000.0,
                Pct(wait, 1.0) / 1000.0, sGate / k, Pct(gate, 0.99) / 1000.0, Pct(gate, 1.0) / 1000.0, netFrames, sNet / k);
    }
}

// ---- the session ----

struct Session
{
    NDS* A = nullptr;
    std::unique_ptr<NDS> B;
    int DsA = 0, DsB = 1;   // the DS each is (0 the host's, 1 the joiner's)
    std::thread Thread;
    HashFn Hash;
    int HashFrom = 0, HashCount = 0, HashStep = 1;
    int QuickEvery = 0;
    // (atomic: the frame loop may set them while DS B's thread reads them, SetBehind)
    std::atomic<int> Behind {3};
    std::atomic<u64> BehindCycles {0};   // Behind frames of emulated time (560190 system cycles each)
    bool Told = false;
    bool Net = false;
    int Delay = 0;
    // the frame pairing
    std::mutex Lock;
    std::condition_variable Cv;
    int AStarted = 0;       // frames DS A has started
    int BDone = 0;          // frames DS B has finished
    bool Stopping = false;
    std::atomic<bool> StopFlag {false};
    // the link was cut (the session ends): a frame run from here on did not run as on the other
    // console (its wireless waits returned at once), so it is neither hashed nor compared
    std::atomic<bool> LinkCut {false};
    // DS A's frame under way (its thread only)
    long long AFrameStartUs = 0;
    int AGateUs = 0;
    u32 ARestoreKeyInput = 0;
    bool ARestoreValid = false;
    // the player's own inputs over the network (DS A's thread only): sampled at frame n for
    // frame n + Delay; when each was sampled and when its frame started, for the added delay
    std::vector<Input> LocalIn;
    std::vector<long long> SampledUs;
    Input LastSampled;
    std::vector<int> AddedUs;
    // the highest frame the player's input was sampled and sent for (under Lock): sampled at the
    // start of DS A's frame n for frame n + Delay, or ahead of that while the other console
    // stands and needs it (Presample); a frame sampled ahead keeps that input
    int PresampledTop = 0;
    // the microphone: each DS's level for its frame under way (by instance: 0 DS A, 1 DS B),
    // the frame, and the samples read in it (MicRead)
    std::atomic<int> MicLevel[2] {{0}, {0}};
    int MicFrame[2] = {0, 0};
    u32 MicPos[2] = {0, 0};
    // standing still (MayRunFrame): this console's own stop (its menu), a stop that answers the
    // other's, since when the frames stand and why
    bool OwnStop = false;
    bool Following = false;
    long long HeldSinceUs = 0;
    // (for the log: stands since the last window line, and in all)
    std::atomic<int> Holds {0}, HoldsAll {0};
    std::atomic<long long> HeldUsWin {0}, HeldUsAll {0};
    // the other console left or the link is gone (a session from the menu: the frame loop
    // says so, then the game goes on alone)
    std::atomic<bool> Ended {false};
    // DS B held between frames (a resync, a frame run without the other console): it parks at
    // the top of its loop, and runs a task given to it there (its state saved or loaded)
    std::atomic<bool> ParkWanted {false};
    bool BParked = false;
    std::function<void()> BTask;
    bool BTaskDone = false;
    // out of step: a frame ran without the other console (BreakStep), AllowOne frames may
    // still run so; the resync under way (host: started; both: DS B parked, the link released)
    std::atomic<bool> Broken {false};
    int AllowOne = 0;
    bool Resyncing = false;
    bool Prepared = false;
    bool ResyncStop = false;    // the host's stop for the resync (not the menu's)
    int Resyncs = 0;
    long long ResyncStartUs = 0;
    std::function<bool(std::vector<u8>&)> SaveA;
    std::function<bool(const std::vector<u8>&)> LoadA;
    // tests: MELONDS_DUALNET_TESTDESYNC=<frame>: a byte of DS A's main RAM changed at that frame
    int TestDesyncAt = 0;
};
Session* sSession = nullptr;

void HashIfWanted(Session& s, NDS& nds, int ds, int frame)
{
    if (s.LinkCut.load(std::memory_order_acquire))
        return;
    if (s.Hash && s.HashCount > 0 && frame >= s.HashFrom && frame < s.HashFrom + s.HashCount &&
        (frame - s.HashFrom) % s.HashStep == 0)
        s.Hash(nds, ds ? "dsB" : "dsA", frame);
    if (s.Net || s.QuickEvery > 0)
    {
        const u64 h = QuickHash(nds, frame);
        // (frames run out of step, see BreakStep, are not compared: the resync replaces them)
        if (s.Net && !s.Broken && !s.ParkWanted.load(std::memory_order_relaxed))
            DualNet::PutHash(ds, frame, h);
        if (s.QuickEvery > 0 && frame % s.QuickEvery == 0)
            fprintf(stderr, "dualhash %d %d %016llx\n", ds, frame, (unsigned long long)h);
    }
}

constexpr int kLocalRing = 4096;

// The other console stands and its DS needs this console's DS (its DS B) to run up to `need`
// (emulated time): the player's input is sampled now for the frames up to there and sent, as
// AHook would at their frames (DualNet::SetNeedClock). Frame numbers of the two DSes drift apart
// in emulated time (a joined DS's frames are lengthened as its game lines its picture up with
// its host's), so a stop at one frame number on both consoles left the other's DS waiting inside
// a frame for an input this console never sent. On the network thread.
Input LiveInput();
void Presample(u64 need);
void Quiet();
// How far (frames of emulated time) one DS may run ahead of the other in a session over the
// network. The two consoles pace to their own vblanks and each loses one now and then (Diddy Kong
// Racing's intro: 1 to 2 a second each); how far apart that leaves them wanders like a coin's
// walk, and every time it passes the slack the console in front waits for the other and loses a
// vblank of its own. Wider, that seldom happens (the frame loop's catch-up frames meanwhile make
// each console's own losses up). Locally (tests) it stays 3.
constexpr int kNetBehind = 8;

// DS A's frame hook (on DS A's thread, inside its RunFrame)
Input LiveInput()
{
    Input live;
    live.Keys = sLocalKeys.load(std::memory_order_relaxed) & 0xFFF;
    const u32 touch = sLocalTouch.load(std::memory_order_relaxed);
    live.TouchX = (touch & 0x80000000u) ? (u16)((touch >> 16) & 0xFF) : 0;
    live.TouchY = (touch & 0x80000000u) ? (u16)(touch & 0xFF) : 0xFFF;
    live.Lid = sLocalLid.load(std::memory_order_relaxed);
    live.Mic = (u8)sLocalMic.load(std::memory_order_relaxed);
    return live;
}

void Presample(u64 need)
{
    Session* sp = sSession;
    if (!sp || !sp->Net)
        return;
    Session& s = *sp;
    std::lock_guard<std::mutex> lk(s.Lock);
    const u64 clock = s.A->LinkClock.load(std::memory_order_acquire);
    // (DS A's frames from its current one on, a frame of emulated time each, and one more)
    const int frames = need > clock ? (int)((need - clock + 560189) / 560190) + 1 : 1;
    const int top = s.AStarted + std::min(frames, 16) + s.Delay;
    while (s.PresampledTop < top)
    {
        const int target = ++s.PresampledTop;
        Input live = LiveInput();
        if (sScripted && !sScript.Of(target, live))
            live = Input();
        s.LocalIn[target % kLocalRing] = live;
        s.SampledUs[target % kLocalRing] = 0;
        s.LastSampled = live;
        DualNet::PutLocal(target, ToNet(live));
    }
}

// The other console has been quiet for a second. DS A waiting inside a frame for DS B (a
// wireless exchange), which waits for that console's input, would hold the frame loop as long as
// the quiet lasts, with no notice for the player: DS B is parked and DS A's wait decided at once
// (DualLink::Release), the frame ends, and the session is out of step until the host's state
// puts both consoles back (a resync). Between frames the frame loop sees to it itself. On the
// network thread.
void Quiet()
{
    Session* sp = sSession;
    if (!sp || !sp->Net || sp->Broken.load() || sp->Ended.load())
        return;
    Session& s = *sp;
    if (!DualLink::InWait(0))
        return;
    fprintf(stderr, "dualnet: the other console is quiet and DS A waits inside its frame %d: out of step until a resync\n", s.AStarted);
    s.Broken.store(true);
    s.ParkWanted.store(true);
    DualLink::Release(true);
    DualNet::SetWantResync(true);
    DualNet::WakeAll();
    std::lock_guard<std::mutex> lk(s.Lock);
    s.Cv.notify_all();
}

void AHook(NDS& a, bool after, void* ctx)
{
    Session& s = *static_cast<Session*>(ctx);
    if (!after)
    {
        int frame;
        int gateUs = 0;
        {
            std::unique_lock<std::mutex> lk(s.Lock);
            frame = ++s.AStarted;
            s.Cv.notify_all();
            DualCapture::SetFrame(a.GetRenderer(), frame);
            // DS B no more than Behind frames' worth of emulated time behind. In emulated time,
            // not in frames: a game in a wireless group moves a joined DS's VCOUNT to match its
            // host's picture, so the two DSes' frames n cover different times, and a bound in
            // frames had DS A wait for a frame of DS B's that waited on the link for DS A. In
            // time it never can: DS B waits on the link only for times DS A is not yet past.
            const u64 need = a.GetSysTimestamp() > s.BehindCycles ? a.GetSysTimestamp() - s.BehindCycles : 0;
            // (a parked DS B does not come: a frame run then is out of step anyway, see BreakStep)
            auto caughtUp = [&]
            { return s.B->LinkClock.load(std::memory_order_acquire) >= need || s.Stopping || s.ParkWanted.load(); };
            if (!caughtUp())
            {
                const long long t0 = NowUs();
                while (!s.Cv.wait_for(lk, std::chrono::milliseconds(1), caughtUp))
                    if (NowUs() - t0 > 2000000 && !s.Told)
                    {
                        s.Told = true;
                        fprintf(stderr, "dualds: DS A at frame %d waits over 2 s for DS B (done %d)\n", frame, s.BDone);
                    }
                gateUs = (int)(NowUs() - t0);
            }
        }
        DualLink::Nudge(1);
        // the frame's inputs: the player's as the frontend set them, the replay's, or (over the
        // network) the player's from Delay frames ago, those sent to the other console then.
        // DS A's key register goes from the last frame's keys to this frame's, as on the
        // other console where this DS takes its keys only here
        Input in;
        if (s.Net)
        {
            Input live;
            live.Keys = sLocalKeys.load(std::memory_order_relaxed) & 0xFFF;
            const u32 touch = sLocalTouch.load(std::memory_order_relaxed);
            live.TouchX = (touch & 0x80000000u) ? (u16)((touch >> 16) & 0xFF) : 0;
            live.TouchY = (touch & 0x80000000u) ? (u16)(touch & 0xFF) : 0xFFF;
            live.Lid = sLocalLid.load(std::memory_order_relaxed);
            live.Mic = (u8)sLocalMic.load(std::memory_order_relaxed);
            const long long now = NowUs();
            const int target = frame + s.Delay;
            // (a scripted player: what the recording has for the frame the sample is for, so
            // the session plays the recording's frames as a replay of it would)
            if (sScripted && !sScript.Of(target, live))
                live = Input();
            {
                // (a frame sampled ahead while the other console stood keeps its input)
                std::lock_guard<std::mutex> lk(s.Lock);
                if (target > s.PresampledTop)
                {
                    s.PresampledTop = target;
                    s.LocalIn[target % kLocalRing] = live;
                    s.SampledUs[target % kLocalRing] = live == s.LastSampled ? 0 : now;
                    s.LastSampled = live;
                    DualNet::PutLocal(target, ToNet(live));
                }
                in = frame <= s.Delay ? Input() : s.LocalIn[frame % kLocalRing];
            }
            if (frame > s.Delay && s.SampledUs[frame % kLocalRing] && s.AddedUs.size() < 100000)
                s.AddedUs.push_back((int)(now - s.SampledUs[frame % kLocalRing]));
        }
        else if (sReplaying)
        {
            if (!sReplay[s.DsA].Of(frame, in))
                in = Input();
        }
        if (s.Net || sReplaying)
        {
            if (s.ARestoreValid)
                a.KeyInput = s.ARestoreKeyInput;
            ApplyInput(a, in);
            s.ARestoreKeyInput = a.KeyInput;
            s.ARestoreValid = true;
            s.MicLevel[0].store(in.Mic, std::memory_order_relaxed);
            s.MicFrame[0] = frame;
            s.MicPos[0] = 0;
            if (s.TestDesyncAt && frame == s.TestDesyncAt)
            {
                a.MainRAM[0x100000] ^= 0x5A;
                fprintf(stderr, "dualnet: test: a byte of DS A's main RAM changed at its frame %d\n", frame);
            }
        }
        else
        {
            const bool lid = sLocalLid.load(std::memory_order_relaxed);
            if (a.IsLidClosed() != lid)
                a.SetLidClosed(lid);
        }
        in = ReadInput(a);
        Record(s.DsA, frame, in);
        s.AGateUs = gateUs;
        DualLink::Take(0);
        s.AFrameStartUs = NowUs();
        return;
    }
    const long long runUs = NowUs() - s.AFrameStartUs;
    const FrameRec r = Finish(0, runUs, s.AGateUs);
    int frame;
    {
        std::lock_guard<std::mutex> lk(s.Lock);
        frame = s.AStarted;
    }
    DualLink::Nudge(1);
    if (sFrameLog)
        fprintf(stderr, "dualf A %d run %.2f wait %.2f (%u) gate %.2f\n", frame, r.RunUs / 1000.0, r.WaitUs / 1000.0, r.Waits,
                r.GateUs / 1000.0);
    bool print = false;
    {
        std::lock_guard<std::mutex> lk(sStats.Lock);
        sStats.All[0].push_back(r);
        print = sStats.All[0].size() % 60 == 0;
    }
    if (print)
    {
        std::string extra;
        if (s.Net)
        {
            char h[96];
            snprintf(h, sizeof(h), " | stands %d, %.1f ms", s.Holds.exchange(0), s.HeldUsWin.exchange(0) / 1000.0);
            extra = h;
        }
        PrintWindow(extra);
    }
    HashIfWanted(s, a, s.DsA, frame);
}

void BMain(Session* sp, int cpu, bool realTime)
{
    Session& s = *sp;
    pthread_setname_np(pthread_self(), "mn-dualb");
    if (cpu >= 0)
    {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(cpu, &set);
        if (sched_setaffinity(0, sizeof(set), &set) != 0)
            fprintf(stderr, "dualds: DS B's thread not held to cpu %d: %s\n", cpu, strerror(errno));
        else
            fprintf(stderr, "dualds: DS B's thread on cpu %d\n", cpu);
    }
    if (realTime)
    {
        // (the emulation thread's level, main.cpp kPrioEmu)
        sched_param sp {};
        sp.sched_priority = 80;
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0)
            fprintf(stderr, "dualds: SCHED_FIFO for DS B denied: %s\n", strerror(errno));
    }
    NDS& b = *s.B;
    std::vector<s16> sink(1024 * 2);
    Input last;
    for (;;)
    {
        int frame;
        int gateUs = 0;
        {
            std::unique_lock<std::mutex> lk(s.Lock);
            // (held between frames: the resync's tasks run here, on this DS's own thread)
            while (s.ParkWanted.load() && !s.Stopping)
            {
                if (!s.BParked)
                {
                    s.BParked = true;
                    DualLink::SetHeld(1, true);
                    s.Cv.notify_all();
                }
                if (s.BTask)
                {
                    std::function<void()> task = std::move(s.BTask);
                    s.BTask = nullptr;
                    lk.unlock();
                    task();
                    lk.lock();
                    s.BTaskDone = true;
                    s.Cv.notify_all();
                    continue;
                }
                s.Cv.wait_for(lk, std::chrono::milliseconds(2));
            }
            if (s.BParked)
            {
                s.BParked = false;
                DualLink::SetHeld(1, false);
            }
            if (s.Stopping)
                return;
            frame = s.BDone + 1;
            // (DS B no more than Behind frames' worth of emulated time ahead of DS A, the bound
            // DS A has the other way: when DS A stops, for its menu or a pause, DS B stops soon
            // after; in time, not frames, see AHook)
            const u64 need = b.GetSysTimestamp() > s.BehindCycles ? b.GetSysTimestamp() - s.BehindCycles : 0;
            auto caughtUp = [&]
            { return s.A->LinkClock.load(std::memory_order_acquire) >= need || s.Stopping || s.ParkWanted.load(); };
            if (!caughtUp())
            {
                const long long t0 = NowUs();
                while (!s.Cv.wait_for(lk, std::chrono::milliseconds(1), caughtUp)) {}
                gateUs = (int)(NowUs() - t0);
            }
            if (s.Stopping)
                return;
            if (s.ParkWanted.load())
                continue;
        }
        Input in;
        long long netUs = 0;
        if (s.Net)
        {
            // the other console's player's input for this frame: waited for, never guessed
            DualNet::Input n;
            if (!DualNet::GetRemote(frame, n, s.StopFlag, &netUs, [] { return sSession && sSession->ParkWanted.load(); }))
            {
                // (parked for a resync: back to the top, the frame not run)
                if (s.ParkWanted.load() && !s.StopFlag.load() && !DualNet::Lost())
                    continue;
                // (DS A may be waiting on the link for this DS: the link is cut and the run
                // ends, or DS A would wait for it for ever. A session from the menu ends
                // through the frame loop, which tells the player first)
                fprintf(stderr, "dualds: DS B stops at frame %d: the session ended\n", frame);
                s.LinkCut.store(true, std::memory_order_release);
                s.Ended.store(true);
                DualLink::Abort();
                if (!DualNet::FromMenu())
                    MelonNano::SignalStop();
                // (parked from here on: a resync never comes, the frame loop ends the session)
                std::unique_lock<std::mutex> lk(s.Lock);
                while (!s.Stopping)
                    s.Cv.wait_for(lk, std::chrono::milliseconds(20));
                return;
            }
            in = FromNet(n);
            gateUs += (int)netUs;
        }
        else if (sReplaying)
        {
            if (!sReplay[s.DsB].Of(frame, in))
                in = Input();
        }
        else
            in = PropInput(last);
        ApplyInput(b, in);
        last = in;
        s.MicLevel[1].store(in.Mic, std::memory_order_relaxed);
        s.MicFrame[1] = frame;
        s.MicPos[1] = 0;
        Record(s.DsB, frame, ReadInput(b));
        DualLink::Take(1);
        DualCapture::SetFrame(b.GetRenderer(), frame);
        const long long t0 = NowUs();
        b.RunFrame();
        const long long runUs = NowUs() - t0;
        // (its sound is never heard; the sound chip ran, its capture into RAM included)
        while (b.SPU.GetOutputSize() > 0 && b.SPU.ReadOutput(sink.data(), 1024) > 0) {}
        FrameRec r = Finish(1, runUs, gateUs);
        r.NetUs = (int)netUs;
        {
            std::lock_guard<std::mutex> lk(s.Lock);
            s.BDone = frame;
            s.Cv.notify_all();
        }
        DualLink::Nudge(0);
        if (sFrameLog)
            fprintf(stderr, "dualf B %d run %.2f wait %.2f (%u) gate %.2f net %.2f\n", frame, r.RunUs / 1000.0, r.WaitUs / 1000.0,
                    r.Waits, r.GateUs / 1000.0, netUs / 1000.0);
        {
            std::lock_guard<std::mutex> lk(sStats.Lock);
            sStats.All[1].push_back(r);
        }
        HashIfWanted(s, b, s.DsB, frame);
    }
}

} // namespace

// (MELONDS_DUALDS and MELONDS_DUALDS_REPLAY as this run found them: -1 not looked at yet)
std::atomic<int> sDualEnv {-1}, sReplayEnv {-1};

bool Wanted()
{
    // (DualNet::Wanted() turns false when a session from the menu could not start)
    int env = sDualEnv.load(std::memory_order_relaxed);
    if (env < 0)
    {
        env = EnvInt("MELONDS_DUALDS", 0) != 0 ? 1 : 0;
        sDualEnv.store(env, std::memory_order_relaxed);
    }
    return env || DualNet::Wanted();
}

void* BTag() { return &sTagByte; }
bool IsB(void* userdata) { return userdata == &sTagByte; }
int Inst(void* userdata) { return IsB(userdata) ? 1 : 0; }
bool Active() { return sActive.load(std::memory_order_relaxed); }

bool DropSave(void* userdata)
{
    if (!Wanted())
        return false;
    return IsB(userdata) || sNoSave;
}

int ShownDs()
{
    if (sShown < 0)
        sShown = EnvInt("MELONDS_DUALDS_SHOW", 0) ? 1 : 0;
    return sShown;
}

void SetShownDs(int ds) { sShown = ds ? 1 : 0; }

bool AgreedFast(bool& fast)
{
    if (sAgreedFast < 0)
        return false;
    fast = sAgreedFast != 0;
    return true;
}

void SetAgreedFast(bool fast) { sAgreedFast = fast ? 1 : 0; }

void SetLocalLid(bool shut) { sLocalLid.store(shut, std::memory_order_relaxed); }

bool Controlled()
{
    if (!Active())
        return false;
    int replay = sReplayEnv.load(std::memory_order_relaxed);
    if (replay < 0)
    {
        replay = getenv("MELONDS_DUALDS_REPLAY") && *getenv("MELONDS_DUALDS_REPLAY") ? 1 : 0;
        sReplayEnv.store(replay, std::memory_order_relaxed);
    }
    return DualNet::Wanted() || replay;
}

void SetLocalInput(u32 keyMask, bool touching, u16 x, u16 y)
{
    sLocalKeys.store(keyMask & 0xFFF, std::memory_order_relaxed);
    sLocalTouch.store(touching ? (0x80000000u | ((u32)std::min<u16>(x, 255) << 16) | std::min<u16>(y, 191)) : 0,
                      std::memory_order_relaxed);
}

std::unique_ptr<melonDS::Renderer> MakeRenderer(NDS& b)
{
    const char* e = getenv("MELONDS_DUALDS_RENDER");
    const std::string mode = e && *e ? e : "capture";
    if (mode == "soft")
    {
        fprintf(stderr, "dualds: DS B draws every line in software\n");
        return std::make_unique<melonDS::SoftRenderer>(b);
    }
    if (mode == "blank")
    {
        fprintf(stderr, "dualds: DS B draws nothing (no display capture)\n");
        return std::make_unique<BlankRenderer>(b.GPU);
    }
    if (mode == "eager")
    {
        fprintf(stderr, "dualds: DS B draws its display captures in full, in software\n");
        return DualCapture::MakeEager(b);
    }
    fprintf(stderr, "dualds: DS B draws only its display captures, its 3D when they are read\n");
    return DualCapture::Make(b, nullptr);
}

std::unique_ptr<melonDS::Renderer> WrapShown(NDS& a, std::unique_ptr<melonDS::Renderer> shown)
{
    fprintf(stderr, "dualds: DS A's display captures in software as DS B's, its picture from the Vulkan renderer\n");
    return DualCapture::Make(a, std::move(shown));
}

void Start(NDS& a, std::unique_ptr<NDS> b, bool realTime, HashFn hash)
{
    if (sSession)
        return;
    // (a save taken from elsewhere for a test is never written over the game's)
    sNoSave = EnvInt("MELONDS_DUALDS_NOSAVE", 0) != 0 || (getenv("MELONDS_DUALNET_SAVEFILE") && *getenv("MELONDS_DUALNET_SAVEFILE"));
    sFrameLog = EnvInt("MELONDS_DUALDS_FRAMELOG", 0) != 0;
    const bool net = DualNet::Wanted();
    if (!net)
        if (const char* r = getenv("MELONDS_DUALDS_REPLAY"); r && *r)
            sReplaying = LoadReplay(r);
    if (net)
        if (const char* r = getenv("MELONDS_DUALNET_SCRIPT"); r && *r && LoadReplay(r))
        {
            sScript = sReplay[ShownDs()];
            sReplay[0] = sReplay[1] = Track();
            sScripted = true;
            fprintf(stderr, "dualnet: this console's player follows the recording %s (DS %d, %zu changes)\n", r, ShownDs(),
                    sScript.At.size());
        }
    if (const char* r = getenv("MELONDS_DUALDS_RECORD"); r && *r)
    {
        sRecord = fopen(r, "w");
        if (!sRecord)
            fprintf(stderr, "dualds: no record %s: %s\n", r, strerror(errno));
    }
    Session* s = new Session();
    s->A = &a;
    s->B = std::move(b);
    s->DsA = ShownDs();
    s->DsB = s->DsA ^ 1;
    s->Hash = std::move(hash);
    s->QuickEvery = std::max(0, EnvInt("MELONDS_DUALDS_QUICKHASH", 0));
    s->Behind = std::max(1, EnvInt("MELONDS_DUALDS_BEHIND", net ? kNetBehind : 3));
    s->BehindCycles = (u64)s->Behind * 560190;
    if (const char* h = getenv("MELONDS_DUALDS_HASH"); h && *h)
    {
        s->HashFrom = atoi(h);
        const char* c = strchr(h, ':');
        s->HashCount = c ? atoi(c + 1) : 1;
        const char* st = c ? strchr(c + 1, ':') : nullptr;
        s->HashStep = st ? std::max(1, atoi(st + 1)) : 1;
    }
    if (a.NumFrames != 0)
        fprintf(stderr, "dualds: DS A has run %u frames already: the two are not in step\n", a.NumFrames);
    // (the accuracy DS A has now, the session's: both set before the first frame)
    s->B->SetFastMode(a.FastParts() != 0);
    if (s->B->FastParts() != a.FastParts())
        fprintf(stderr, "dualds: DS B's accuracy %#x is not DS A's %#x\n", s->B->FastParts(), a.FastParts());
    // (cheats would change one DS on one console only: none in a session)
    if (!a.AREngine.Cheats.empty())
    {
        fprintf(stderr, "dualds: %zu cheats off for the session\n", a.AREngine.Cheats.size());
        a.AREngine.Cheats.clear();
    }
    if (net)
    {
        s->Net = true;
        s->TestDesyncAt = EnvInt("MELONDS_DUALNET_TESTDESYNC", 0);
        s->Delay = DualNet::Delay();
        s->LocalIn.assign(kLocalRing, Input());
        s->SampledUs.assign(kLocalRing, 0);
        s->PresampledTop = s->Delay;
        // both consoles have made their DSes: the frames start together
        if (!DualNet::Go())
        {
            // (DS B finds no input and stops, the run ends)
            fprintf(stderr, "dualds: the other console did not start, no session\n");
            s->StopFlag = true;
            DualNet::Close();
            MelonNano::SignalStop();
        }
    }
    s->B->Start();
    DualLink::Open(a, *s->B);
    if (s->Net)
        DualNet::SetNeedClock(&a.LinkClock, Presample, Quiet);
    // (the captures each console's shown DS finishes go to the other, which keeps it hidden)
    if (s->Net && !s->StopFlag)
        DualCapture::StartShare(a.GetRenderer(), s->B->GetRenderer(), realTime);
    a.FrameHookCtx = s;
    a.FrameHook = AHook;
    sSession = s;
    sActive = true;
    const int cpu = EnvInt("MELONDS_DUALDS_CPU", -1);
    s->Thread = std::thread(BMain, s, cpu, realTime);
    fprintf(stderr, "dualds: DS B started (this console shows DS %d, accuracy %#x, at most %d frames behind DS A%s%s%s)\n", s->DsA,
            a.FastParts(), s->Behind.load(), s->Net ? ", inputs over the network" : "", sReplaying ? ", inputs from the replay" : "",
            sRecord ? ", inputs recorded" : "");
}

void Stop()
{
    Session* s = sSession;
    if (!s)
        return;
    {
        std::lock_guard<std::mutex> lk(s->Lock);
        s->Stopping = true;
        s->Cv.notify_all();
    }
    s->StopFlag = true;
    s->ParkWanted = false;
    DualLink::Release(false);
    DualNet::WakeAll();
    // (a hidden DS waiting for the other console's capture goes on at once)
    DualCapture::StopShare();
    // (a DS waiting in the link goes on at once and runs out its frame)
    s->LinkCut.store(true, std::memory_order_release);
    DualLink::Abort();
    if (s->Thread.joinable())
        s->Thread.join();
    s->A->FrameHook = nullptr;
    s->A->FrameHookCtx = nullptr;
    DualLink::Close();
    if (s->Net)
    {
        std::vector<int> v = s->AddedUs;
        long long sum = 0;
        for (int x : v)
            sum += x;
        fprintf(stderr,
                "dualnet summary input delay: %zu changes of this player's input, from its sampling to its frame avg %.2f p50 %.2f "
                "p99 %.2f max %.2f ms (%d frames of delay)\n",
                v.size(), v.empty() ? 0.0 : sum / 1000.0 / v.size(), Pct(v, 0.5) / 1000.0, Pct(v, 0.99) / 1000.0, Pct(v, 1.0) / 1000.0,
                s->Delay);
    }
    if (s->Net)
        fprintf(stderr, "dualnet summary stands: %d, %.1f ms in all; resyncs: %d\n", s->HoldsAll.load(), s->HeldUsAll.load() / 1000.0,
                s->Resyncs);
    DualNet::Close();
    // (how often this player's DS needed a capture's 3D drawn: DualStart.h NoteSession)
    if (s->Net)
    {
        int frames;
        {
            std::lock_guard<std::mutex> lk(s->Lock);
            frames = s->AStarted;
        }
        DualStart::NoteSession((u64)std::max(frames, 0), DualCapture::ScenesNeeded(s->A->GetRenderer()));
        DualStart::SaveNotes();
    }
    PrintSummary();
    DualCapture::PrintCounts(s->A->GetRenderer(), "A");
    DualCapture::PrintCounts(s->B->GetRenderer(), "B");
    s->B->Stop();
    s->B.reset();
    sSession = nullptr;
    sActive = false;
    if (sRecord)
    {
        fclose(sRecord);
        sRecord = nullptr;
    }
    delete s;
}

void StartOver()
{
    Stop();
    sNoSave = false;
    sShown = -1;
    sAgreedFast = -1;
    sLocalLid.store(false);
    sLocalKeys.store(0xFFF);
    sLocalTouch.store(0);
    sLocalMic.store(0);
    sReplay[0] = sReplay[1] = Track();
    sReplaying = false;
    sScript = Track();
    sScripted = false;
    {
        std::lock_guard<std::mutex> lk(sRecordLock);
        sRecorded[0] = sRecorded[1] = Input();
        sRecordedAny[0] = sRecordedAny[1] = false;
    }
    {
        std::lock_guard<std::mutex> lk(sStats.Lock);
        for (int i = 0; i < 2; i++)
        {
            std::vector<FrameRec>().swap(sStats.All[i]);
            sStats.Printed[i] = 0;
        }
    }
    sFrameLog = false;
    sDualEnv.store(-1);
    sReplayEnv.store(-1);
}


// ---- a session over the network, as the frame loop sees it ----

namespace
{

// The frame DS A may run up to (0: no limit) and whether it is final (the other console's
// answer came; a stop of this console's own may still move on to the other's)
int StopLimit(bool& final_)
{
    const int l = DualNet::LocalStop(), p = DualNet::PeerStop();
    const bool pf = DualNet::PeerStopFollows();
    final_ = true;
    if (l)
    {
        final_ = p != 0 || (sSession && sSession->Following);
        return std::max(l, p);
    }
    // (a stop of the other's own: this console answers it in Service; one that only answers
    // this console's is nothing to wait for once this console's own is gone)
    if (p && !pf)
        return p;
    return 0;
}

int NextFrame(Session& s)
{
    std::lock_guard<std::mutex> lk(s.Lock);
    return s.AStarted + 1;
}

// may DS A run its next frame, without the side effects of MayRunFrame
bool MayRun(Session& s)
{
    if (s.Ended.load())
        return false;
    if (s.AllowOne > 0)
        return true;
    if (s.Broken || s.Prepared)
        return false;
    const int next = NextFrame(s);
    bool final_ = true;
    const int lim = StopLimit(final_);
    if (lim && (next > lim || !final_))
    {
        // (a stop of this console's own not answered yet: up to it, then the answer is waited for)
        if (!final_ && next <= DualNet::LocalStop())
            ;
        else
            return false;
    }
    // (the other console quiet or far behind: DS A stops between frames before DS B, which
    // waits for that console's input, would hold it inside one. The slack is the frames of
    // emulated time DS A may be ahead of DS B anyway (Behind): two consoles a frame or two
    // apart, as in any heavy scene, never stop here)
    if (DualNet::RemoteTop() < next - s.Behind)
        return false;
    return true;
}

bool IsHost(Session& s) { return s.DsA == 0; }

// DS B parked and the link released (the way to a resync): asked; true once DS B is parked
bool Prepare(Session& s)
{
    if (!s.Prepared)
    {
        s.Prepared = true;
        DualLink::Release(true);
        DualLink::SetHeld(0, true);
        s.ParkWanted.store(true);
        DualNet::WakeAll();
        DualLink::Nudge(1);
        {
            std::lock_guard<std::mutex> lk(s.Lock);
            s.Cv.notify_all();
        }
        fprintf(stderr, "dualnet: the session stands for a resync (DS A at frame %d)\n", NextFrame(s) - 1);
    }
    std::lock_guard<std::mutex> lk(s.Lock);
    return s.BParked;
}

void Unprepare(Session& s)
{
    s.ParkWanted.store(false);
    DualLink::SetHeld(0, false);
    DualLink::Release(false);
    s.Prepared = false;
    std::lock_guard<std::mutex> lk(s.Lock);
    s.Cv.notify_all();
}

// a task on DS B's thread while it is parked; false when it could not run
bool RunOnB(Session& s, std::function<void()> task)
{
    std::unique_lock<std::mutex> lk(s.Lock);
    if (!s.BParked)
        return false;
    s.BTaskDone = false;
    s.BTask = std::move(task);
    s.Cv.notify_all();
    const long long t0 = NowUs();
    while (!s.BTaskDone)
    {
        s.Cv.wait_for(lk, std::chrono::milliseconds(2));
        if (NowUs() - t0 > 20000000)
            return false;
    }
    return true;
}

void PutBlob(std::vector<u8>& out, const std::vector<u8>& b)
{
    const u32 n = (u32)b.size();
    out.insert(out.end(), (const u8*)&n, (const u8*)&n + 4);
    out.insert(out.end(), b.begin(), b.end());
}

bool GetBlob(const std::vector<u8>& in, size_t& at, std::vector<u8>& b)
{
    u32 n = 0;
    if (at + 4 > in.size())
        return false;
    memcpy(&n, in.data() + at, 4);
    at += 4;
    if (at + n > in.size())
        return false;
    b.assign(in.begin() + at, in.begin() + at + n);
    at += n;
    return true;
}

constexpr u32 kSnapMagic = 0x53534447;   // "GDSS"

// both consoles go on from here: the inputs start over (DualNet::Rebase), the session's own
// records of the frames to come with them
void AfterResync(Session& s, u32 epoch)
{
    int a, b;
    {
        std::lock_guard<std::mutex> lk(s.Lock);
        a = s.AStarted;
        b = s.BDone;
        s.Cv.notify_all();
    }
    for (int f = a + 1; f <= a + s.Delay; f++)
    {
        s.LocalIn[f % kLocalRing] = Input();
        s.SampledUs[f % kLocalRing] = 0;
    }
    {
        std::lock_guard<std::mutex> lk(s.Lock);
        s.PresampledTop = a + s.Delay;
    }
    s.LastSampled = Input();
    s.ARestoreValid = false;
    DualNet::Rebase(epoch, a, b);
    s.Broken = false;
    s.AllowOne = 0;
    s.Resyncing = false;
    s.ResyncStop = false;
    s.Resyncs++;
    // (this console's menu is still open: its stop stands, here where both are now)
    if (s.OwnStop)
        DualNet::SetStop(a, false);
    s.Following = false;
    Unprepare(s);
    fprintf(stderr, "dualnet: resync %u done in %.0f ms: DS A at frame %d, DS B at frame %d\n", epoch,
            (NowUs() - s.ResyncStartUs) / 1000.0, a, b);
}

void LoadState(Session& s, u32 epoch, const std::vector<u8>& blob);

// host: both DSes' state, the link's, and their frames, compressed, to the other console; then
// both of the host's own DSes take it as well, exactly as the other console's do (what a load
// starts afresh, the renderers' copies of VRAM and the like, starts afresh on both consoles)
void SendState(Session& s)
{
    std::vector<u8> stA, stB;
    if (!s.SaveA || !s.SaveA(stA))
    {
        fprintf(stderr, "dualnet: resync: DS A's state could not be taken\n");
        return;
    }
    bool okB = false;
    RunOnB(s, [&]
    {
        melonDS::Savestate st;
        okB = s.B->DoSavestate(&st) && !st.Error;
        if (okB)
            stB.assign((const u8*)st.Buffer(), (const u8*)st.Buffer() + st.Length());
    });
    if (!okB)
    {
        fprintf(stderr, "dualnet: resync: DS B's state could not be taken\n");
        return;
    }
    const u32 epoch = DualNet::Epoch() + 1;
    std::vector<u8> raw;
    int frames[2];
    {
        std::lock_guard<std::mutex> lk(s.Lock);
        frames[0] = s.AStarted;     // (the host shows DS 0)
        frames[1] = s.BDone;
    }
    raw.insert(raw.end(), (const u8*)&kSnapMagic, (const u8*)&kSnapMagic + 4);
    raw.insert(raw.end(), (const u8*)frames, (const u8*)frames + 8);
    PutBlob(raw, stA);
    PutBlob(raw, stB);
    PutBlob(raw, DualLink::SaveState(s.DsA));
    uLongf packed = compressBound(raw.size());
    std::vector<u8> blob(8 + packed);
    const u64 rawLen = raw.size();
    memcpy(blob.data(), &rawLen, 8);
    if (compress2(blob.data() + 8, &packed, raw.data(), raw.size(), 1) != Z_OK)
    {
        fprintf(stderr, "dualnet: resync: the state could not be packed\n");
        return;
    }
    blob.resize(8 + packed);
    fprintf(stderr, "dualnet: resync %u: DS 0 at frame %d, DS 1 at frame %d, %zu bytes packed into %zu\n", epoch, frames[0],
            frames[1], raw.size(), blob.size());
    if (!DualNet::SendSnapshot(epoch, blob))
        return;
    LoadState(s, epoch, blob);
}

// joiner: the host's state in, for both DSes
void LoadState(Session& s, u32 epoch, const std::vector<u8>& blob)
{
    u64 rawLen = 0;
    if (blob.size() < 8)
        return;
    memcpy(&rawLen, blob.data(), 8);
    if (rawLen > 256u * 1024 * 1024)
        return;
    std::vector<u8> raw(rawLen);
    uLongf got = rawLen;
    if (uncompress(raw.data(), &got, blob.data() + 8, blob.size() - 8) != Z_OK || got != rawLen)
    {
        fprintf(stderr, "dualnet: resync: the host's state could not be unpacked\n");
        return;
    }
    size_t at = 0;
    u32 magic = 0;
    int frames[2];
    std::vector<u8> st0, st1, link;
    if (raw.size() < 12)
        return;
    memcpy(&magic, raw.data(), 4);
    memcpy(frames, raw.data() + 4, 8);
    at = 12;
    if (magic != kSnapMagic || !GetBlob(raw, at, st0) || !GetBlob(raw, at, st1) || !GetBlob(raw, at, link))
    {
        fprintf(stderr, "dualnet: resync: the host's state is not whole\n");
        return;
    }
    // (this console shows DS s.DsA: its DS A takes that DS's state, DS B the other's)
    const std::vector<u8>& mineA = s.DsA == 0 ? st0 : st1;
    std::vector<u8>& mineB = s.DsA == 0 ? st1 : st0;
    if (!s.LoadA || !s.LoadA(mineA))
    {
        fprintf(stderr, "dualnet: resync: DS A did not take the host's state\n");
        return;
    }
    bool okB = false;
    RunOnB(s, [&]
    {
        melonDS::Savestate st(mineB.data(), (u32)mineB.size(), false);
        okB = !st.Error && s.B->DoSavestate(&st) && !st.Error;
    });
    if (!okB || !DualLink::LoadState(link, s.DsA))
    {
        fprintf(stderr, "dualnet: resync: DS B or the link did not take the host's state\n");
        return;
    }
    DualLink::Republish();
    {
        std::lock_guard<std::mutex> lk(s.Lock);
        s.AStarted = frames[s.DsA];
        s.BDone = frames[s.DsB];
    }
    AfterResync(s, epoch);
}

void ResyncStep(Session& s)
{
    const bool host = IsHost(s);
    if (host)
    {
        if (!s.Resyncing)
        {
            // (with the other console quiet the state would only wait in a buffer: later)
            if (DualNet::PeerSilentUs() > 300000)
                return;
            s.Resyncing = true;
            s.ResyncStartUs = NowUs();
            DualNet::SetWantResync(true);
            if (!DualNet::LocalStop())
            {
                s.ResyncStop = true;
                DualNet::SetStop(NextFrame(s) + 1, false);
            }
            fprintf(stderr, "dualnet: resync: the host stops both consoles (%s)\n",
                    s.Broken ? "a frame ran without the other console" : DualNet::Desyncs() ? "a desync" : "the other console asked");
        }
        if (MayRun(s))
            return;
        if (!Prepare(s))
            return;
        SendState(s);
        return;
    }
    // the joiner: it says it wants one (its flag) and waits for the host's state
    DualNet::SetWantResync(true);
    if (!s.ResyncStartUs || !s.Prepared)
        s.ResyncStartUs = s.ResyncStartUs ? s.ResyncStartUs : NowUs();
    if (!DualNet::PeerWantsResync() && !DualNet::SnapshotComing())
        return;
    if (MayRun(s) && !s.Prepared)
        return;
    if (!Prepare(s))
        return;
    u32 epoch = 0;
    std::vector<u8> blob;
    if (DualNet::TakeSnapshot(epoch, blob))
    {
        if (epoch > DualNet::Epoch())
            LoadState(s, epoch, blob);
        s.ResyncStartUs = 0;
    }
}

} // namespace

bool MayRunFrame()
{
    Session* sp = sSession;
    if (!sp || !sp->Net)
        return true;
    Session& s = *sp;
    const bool may = MayRun(s);
    if (may && s.HeldSinceUs)
    {
        const long long us = NowUs() - s.HeldSinceUs;
        s.Holds++;
        s.HoldsAll++;
        s.HeldUsWin += us;
        s.HeldUsAll += us;
        s.HeldSinceUs = 0;
    }
    else if (!may && !s.HeldSinceUs)
        s.HeldSinceUs = NowUs();
    return may;
}

void FrameStarting()
{
    Session* sp = sSession;
    if (!sp || !sp->Net)
        return;
    if (sp->AllowOne > 0)
        sp->AllowOne--;
    // (running: no longer held between frames for the other DS's waits)
    if (!sp->Prepared)
        DualLink::SetHeld(0, false);
}

bool LastBeforeHold()
{
    Session* sp = sSession;
    if (!sp || !sp->Net)
        return false;
    Session& s = *sp;
    if (s.AllowOne > 0)
        return true;
    bool final_ = true;
    const int lim = StopLimit(final_);
    return lim && final_ && NextFrame(s) == lim;
}

Hold Holding()
{
    Session* sp = sSession;
    if (!sp || !sp->Net)
        return Hold::None;
    Session& s = *sp;
    if (s.Ended.load() || DualNet::Lost())
        return Hold::Ended;
    if (s.Broken || s.Resyncing || s.Prepared || DualNet::PeerWantsResync())
        return DualNet::PeerSilentUs() > 1000000 ? Hold::Waiting : Hold::Resync;
    if (MayRun(s))
        return Hold::None;
    if (s.OwnStop)
        return Hold::OwnStop;
    if (DualNet::PeerStop() && !DualNet::PeerStopFollows() && DualNet::PeerMenuOpen())
        return Hold::PeerMenu;
    return Hold::Waiting;
}

long long HeldUs()
{
    Session* sp = sSession;
    return sp && sp->HeldSinceUs ? NowUs() - sp->HeldSinceUs : 0;
}

void Service()
{
    Session* sp = sSession;
    if (!sp || !sp->Net)
        return;
    Session& s = *sp;
    if (DualNet::Lost() && !s.Ended.load())
    {
        s.Ended.store(true);
        fprintf(stderr, "dualnet: the session ended: %s\n", DualNet::PeerLeft() ? "the other console left" : "the link was lost");
    }
    if (s.Ended.load())
        return;
    // (between frames: a DS B waiting on the link for DS A's clock may count DS A as held)
    // the other console's stop is answered with this console's own frame (it may be ahead)
    const int p = DualNet::PeerStop();
    const bool pf = DualNet::PeerStopFollows();
    if (p && !pf && !s.OwnStop && !s.ResyncStop && !s.Following)
    {
        // (one frame on at least: the frame this console runs last becomes its menu's frozen
        // picture, which a frame already run cannot)
        s.Following = true;
        DualNet::SetStop(std::max(p, NextFrame(s)), true);
        fprintf(stderr, "dualnet: the other console stops after its frame %d, this one after %d\n", p, DualNet::LocalStop());
    }
    else if (s.Following && (!p || pf))
    {
        s.Following = false;
        if (!s.OwnStop && !s.ResyncStop)
            DualNet::SetStop(0, false);
        fprintf(stderr, "dualnet: the other console goes on (this one at frame %d)\n", NextFrame(s) - 1);
    }
    if (s.Broken || s.Resyncing || s.Prepared || DualNet::WantsResync() || DualNet::PeerWantsResync() || DualNet::SnapshotComing())
        ResyncStep(s);
}

void AskStop(bool here)
{
    Session* sp = sSession;
    if (!sp || !sp->Net)
        return;
    Session& s = *sp;
    s.OwnStop = true;
    // (two frames on: the other console, a frame or so apart, hears it in time to stop at the
    // same frame between two of its own; see DualNet::SetStop)
    const int at = std::max(here ? NextFrame(s) - 1 : NextFrame(s) + 1, std::max(DualNet::LocalStop(), DualNet::PeerStop()));
    s.Following = false;
    DualNet::SetStop(at, false);
    DualNet::SetMenuOpen(true);
    fprintf(stderr, "dualnet: this console stops after its frame %d (its menu)\n", at);
}

void EndStop()
{
    Session* sp = sSession;
    if (!sp || !sp->Net)
        return;
    Session& s = *sp;
    s.OwnStop = false;
    DualNet::SetMenuOpen(false);
    if (!s.ResyncStop && !s.Prepared)
        DualNet::SetStop(0, false);
}

bool StopReached()
{
    Session* sp = sSession;
    if (!sp || !sp->Net || !sp->OwnStop)
        return false;
    bool final_ = true;
    const int lim = StopLimit(final_);
    return lim && final_ && NextFrame(*sp) > lim;
}

void BreakStep()
{
    Session* sp = sSession;
    if (!sp || !sp->Net || sp->Ended.load())
        return;
    Session& s = *sp;
    if (!s.Broken)
        fprintf(stderr, "dualnet: a frame runs without the other console's input (DS A at frame %d): out of step until a resync\n",
                NextFrame(s) - 1);
    s.Broken = true;
    s.AllowOne = 1;
    DualNet::SetWantResync(true);
    // (DS B parked: its frame start waits for an input that is not coming; DS A's waits on it
    // are decided at once)
    s.ParkWanted.store(true);
    DualLink::Release(true);
    DualNet::WakeAll();
    std::lock_guard<std::mutex> lk(s.Lock);
    s.Cv.notify_all();
}

bool Broken()
{
    Session* sp = sSession;
    return sp && sp->Net && sp->Broken.load();
}

bool OutOfStep()
{
    Session* sp = sSession;
    return sp && sp->Net && (sp->Broken || sp->Resyncing || sp->Prepared);
}

void SetStateHooks(std::function<bool(std::vector<u8>&)> save, std::function<bool(const std::vector<u8>&)> load)
{
    if (Session* sp = sSession)
    {
        sp->SaveA = std::move(save);
        sp->LoadA = std::move(load);
    }
}

int Resyncs() { return sSession ? sSession->Resyncs : 0; }

void SetBehind(int frames)
{
    if (Session* sp = sSession)
    {
        sp->Behind = std::max(1, frames);
        sp->BehindCycles = (u64)std::max(1, frames) * 560190;
        std::lock_guard<std::mutex> lk(sp->Lock);
        sp->Cv.notify_all();
    }
}

void SetLocalMic(u8 level) { sLocalMic.store(level, std::memory_order_relaxed); }

// A DS's microphone in a dual session: noise at the level its player's microphone had over the
// frame (an input, the same on every console), made from the frame and the sample's place in
// it alone, so the bytes the game reads are the same wherever and whenever it reads them. The
// core asks for as many samples as it wants and gets them all (silence at level 0).
int MicRead(void* userdata, s16* data, int maxLength)
{
    Session* sp = sSession;
    if (maxLength <= 0)
        return 0;
    const int inst = Inst(userdata);
    const int level = sp ? sp->MicLevel[inst].load(std::memory_order_relaxed) : 0;
    if (!sp || level == 0)
    {
        memset(data, 0, sizeof(s16) * (size_t)maxLength);
        if (sp)
            sp->MicPos[inst] += (u32)maxLength;
        return maxLength;
    }
    Session& s = *sp;
    const u32 frame = (u32)s.MicFrame[inst];
    u32 pos = s.MicPos[inst];
    const int amp = level * 120;   // (255: about three quarters of full scale)
    for (int i = 0; i < maxLength; i++, pos++)
    {
        u32 h = frame * 0x9E3779B1u ^ pos * 0x85EBCA6Bu;
        h ^= h >> 15;
        h *= 0x2C1B3C6Du;
        h ^= h >> 12;
        h *= 0x297A2D39u;
        h ^= h >> 15;
        data[i] = (s16)(((int)(h & 0xFFFF) - 0x8000) * amp / 0x8000);
    }
    s.MicPos[inst] = pos;
    return maxLength;
}
}
}
