/*
    Copyright 2026 GammaOS

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.
*/

// Display captures in a dual session, see DualCapture.h.

#include "DualCapture.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <sys/socket.h>
#include <zlib.h>

#include "DualNet.h"
#include "NDS.h"
#include "GPU.h"
#include "GPU_ColorOp.h"
#include "GPU_Soft.h"
#include "GPU2D_Soft.h"
#include "GPU3D_Soft.h"

using melonDS::NDS;
using melonDS::s16;
using melonDS::s32;
using melonDS::u16;
using melonDS::u32;
using melonDS::u64;
using melonDS::u8;

namespace MelonNano
{
namespace DualCapture
{
namespace
{

long long NowNs()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000000ll + t.tv_nsec;
}

// ---- one line of a capture, as melonDS's software renderer computes it ----

// engine A's colour effects for one pixel (SoftRenderer2D::ColorComposite) with the registers
// as they were at the line
u32 Composite(u32 val1, u32 val2, u8 win, u16 blendCnt, u8 regEVA, u8 regEVB, u8 regEVY)
{
    u32 coloreffect = 0;
    u32 eva = 0, evb = 0;
    u32 flag1 = val1 >> 24;
    const u32 flag2 = val2 >> 24;
    u32 target2;
    if (flag2 & 0x80)
        target2 = 0x1000;
    else if (flag2 & 0x40)
        target2 = 0x0100;
    else
        target2 = flag2 << 8;

    if ((flag1 & 0x80) && (blendCnt & target2))
    {
        // sprite blending
        coloreffect = 1;
        if (flag1 & 0x40)
        {
            eva = flag1 & 0x1F;
            evb = 16 - eva;
        }
        else
        {
            eva = regEVA;
            evb = regEVB;
        }
    }
    else if ((flag1 & 0x40) && (blendCnt & target2))
    {
        // 3D layer blending
        coloreffect = 4;
    }
    else
    {
        if (flag1 & 0x80)
            flag1 = 0x10;
        else if (flag1 & 0x40)
            flag1 = 0x01;
        if ((blendCnt & flag1) && (win & 0x20))
        {
            coloreffect = (blendCnt >> 6) & 0x3;
            if (coloreffect == 1)
            {
                if (blendCnt & target2)
                {
                    eva = regEVA;
                    evb = regEVB;
                }
                else
                    coloreffect = 0;
            }
        }
    }
    switch (coloreffect)
    {
        case 0: return val1;
        case 1: return melonDS::ColorBlend4(val1, val2, eva, evb);
        case 2: return melonDS::ColorBrightnessUp(val1, regEVY, 0x8);
        case 3: return melonDS::ColorBrightnessDown(val1, regEVY, 0x7);
        case 4: return melonDS::ColorBlend5(val1, val2);
    }
    return val1;
}

// a captured line (SoftRenderer::DoCapture's arithmetic): srcA engine A's output or the 3D
// layer, srcB the VRAM or FIFO line (nullptr: none), into dst (width halfwords)
void CaptureLine(u32 cnt, const u32* srcA, const u16* srcB, u16* dst, u32 width)
{
    switch ((cnt >> 29) & 0x3)
    {
    case 0: // source A
        for (u32 i = 0; i < width; i++)
        {
            const u32 val = srcA[i];
            const u32 r = (val >> 1) & 0x1F;
            const u32 g = (val >> 9) & 0x1F;
            const u32 b = (val >> 17) & 0x1F;
            const u32 a = ((val >> 24) != 0) ? 0x8000 : 0;
            dst[i] = (u16)(r | (g << 5) | (b << 10) | a);
        }
        break;
    case 1: // source B
        if (srcB)
            memcpy(dst, srcB, width * 2);
        else
            memset(dst, 0, width * 2);
        break;
    case 2: // sources A+B
    case 3:
    {
        u32 eva = cnt & 0x1F;
        u32 evb = (cnt >> 8) & 0x1F;
        if (eva > 16)
            eva = 16;
        if (evb > 16)
            evb = 16;
        for (u32 i = 0; i < width; i++)
        {
            u32 val = srcA[i];
            const u32 rA = (val >> 1) & 0x1F;
            const u32 gA = (val >> 9) & 0x1F;
            const u32 bA = (val >> 17) & 0x1F;
            const u32 aA = ((val >> 24) != 0) ? 1 : 0;
            u32 rD, gD, bD, aD;
            if (srcB)
            {
                val = srcB[i];
                const u32 rB = val & 0x1F;
                const u32 gB = (val >> 5) & 0x1F;
                const u32 bB = (val >> 10) & 0x1F;
                const u32 aB = val >> 15;
                rD = ((rA * aA * eva) + (rB * aB * evb) + 8) >> 4;
                gD = ((gA * aA * eva) + (gB * aB * evb) + 8) >> 4;
                bD = ((bA * aA * eva) + (bB * aB * evb) + 8) >> 4;
                aD = (eva > 0 ? aA : 0) | (evb > 0 ? aB : 0);
                if (rD > 0x1F) rD = 0x1F;
                if (gD > 0x1F) gD = 0x1F;
                if (bD > 0x1F) bD = 0x1F;
            }
            else
            {
                rD = ((rA * aA * eva) + 8) >> 4;
                gD = ((gA * aA * eva) + 8) >> 4;
                bD = ((bA * aA * eva) + 8) >> 4;
                aD = (eva > 0 ? aA : 0);
            }
            dst[i] = (u16)(rD | (gD << 5) | (bD << 10) | (aD << 15));
        }
        break;
    }
    }
}

// ---- a kept 3D scene ----

struct SceneJob;

struct Scene
{
    u32 DispCnt = 0;
    u8 AlphaRef = 0;
    u16 Toon[32] {};
    u16 Edge[8] {};
    u32 FogColor = 0, FogOffset = 0, FogShift = 0;
    u8 FogDensity[34] {};
    u32 Clear1 = 0, Clear2 = 0;
    std::vector<melonDS::Polygon> Polys;    // (their vertices point into Verts)
    std::vector<u16> VIdx;              // the polygons' vertices, 10 a polygon
    std::vector<melonDS::Vertex> Verts;
    std::unique_ptr<u8[]> Tex, TexPal;  // texture memory and texture palettes, flat
    u32 TexZero = 0, TexPalZero = 0;    // their slots known to hold zeros
    int Refs = 0;
    u64 Serial = 0;
    // drawn in bands (below): no shadow polygons, none above the screen
    bool Bandable = false;
    // (bands) a polygon has a line on the screen: the scene ends with the previous polygon no
    // shadow mask (SoftRenderer3D::BandsDrewAny, known without drawing it)
    bool AnyLine = false;
    // a band job draws it (the slot is not taken again until it is done)
    std::atomic<bool> Busy {false};
    std::shared_ptr<SceneJob> Job;
    // the drawn scene's lines (256 a line), once a job drew it; OutAny: a polygon's line drawn
    std::unique_ptr<u32[]> Out;
    bool OutReady = false, OutAny = false;
};

// a flat copy of what a GPU mapping shows (GPU::CopyLinearVRAM over every block); zeroed:
// the slots of dst known to hold zeros (an unmapped slot is not cleared again)
template <typename Read>
void FlatCopy(const melonDS::GPU& g, u8* dst, const u32* maps, u32 slots, u32 slotSize, u32& zeroed, Read slow)
{
    for (u32 s = 0; s < slots; s++)
    {
        const u32 base = s * slotSize;
        if (!maps[s])
        {
            if (!(zeroed & (1u << s)))
                memset(dst + base, 0, slotSize);
            zeroed |= 1u << s;
            continue;
        }
        zeroed &= ~(1u << s);
        if (const u8* p = g.GetUniqueBankPtr(maps[s], base))
        {
            memcpy(dst + base, p, slotSize);
            continue;
        }
        for (u32 i = 0; i < slotSize; i += 8)
            *(u64*)&dst[base + i] = slow(base + i);
    }
}

// ---- kept scenes drawn on spare cores ----
//
// A kept scene a capture will most likely need (the game read one of its captures in the last
// frames) is drawn as soon as it is kept, by the band workers (mn-cap3d: ordinary threads, they
// take the time the emulation threads leave), in bands of lines (SoftRenderer3D::PrepareBands);
// a DS thread that needs a scene takes the bands nobody has started and then waits for the rest.
// Drawn early or late, on one thread or four, a scene gives the same bytes: only the time a
// capture takes depends on this. A scene with shadow polygons is not drawn in bands (their
// stencil runs on from line to line and from scene to scene): the DS thread draws it line by line
// when it is needed, as before.

constexpr int kBandLines = 12;
constexpr int kBands = 192 / kBandLines;
// renderers a DS has for its band jobs: two of its scenes can be drawn at once (the next one is
// kept before the last one is needed)
constexpr int kJobRenderers = 2;

enum JobState { JobQueued, JobPreparing, JobDrawing, JobFinishing, JobDone };

// a DS's renderers for band jobs (CaptureShadow)
struct BandOwner
{
    std::unique_ptr<melonDS::GPU3D> G3[kJobRenderers];
    std::unique_ptr<melonDS::SoftRenderer3D> R3[kJobRenderers];
    bool Taken[kJobRenderers] = {};     // (under the pool's lock)
};

struct SceneJob
{
    Scene* Sc = nullptr;
    BandOwner* Owner = nullptr;
    // (under the pool's lock)
    int State = JobQueued;
    int Slot = -1;                      // the owner's renderer drawing it
    int NextDraw = 0, Drawn = 0, NextFinish = 0, Finished = 0;
    // (for the counts: when it was queued, set up, drawn, done; ns)
    long long TQueued = 0, TStart = 0, TDrawn = 0, TDone = 0;
    long long CpuDraw = 0;      // thread CPU time in the bands' drawing
};

long long ThreadCpuNs()
{
    timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (long long)t.tv_sec * 1000000000ll + t.tv_nsec;
}

// the scene's polygons pointed at the scene's own vertices
void LinkVertices(Scene& sc)
{
    for (size_t i = 0; i < sc.Polys.size(); i++)
        for (u32 k = 0; k < sc.Polys[i].NumVertices && k < 10; k++)
            sc.Polys[i].Vertices[k] = &sc.Verts[sc.VIdx[i * 10 + k]];
}

// a scene into a GPU3D a renderer for kept scenes draws from: its rendering registers, and its
// polygons where they are (the textures at the scene's flat copies)
void LoadSceneInto(Scene& sc, melonDS::GPU3D& g, melonDS::SoftRenderer3D& r3)
{
    g.RenderDispCnt = sc.DispCnt;
    g.RenderAlphaRef = sc.AlphaRef;
    memcpy(g.RenderToonTable, sc.Toon, sizeof(sc.Toon));
    memcpy(g.RenderEdgeTable, sc.Edge, sizeof(sc.Edge));
    g.RenderFogColor = sc.FogColor;
    g.RenderFogOffset = sc.FogOffset;
    g.RenderFogShift = sc.FogShift;
    memcpy(g.RenderFogDensityTable, sc.FogDensity, sizeof(sc.FogDensity));
    g.RenderClearAttr1 = sc.Clear1;
    g.RenderClearAttr2 = sc.Clear2;
    g.AbortFrame = false;
    const u32 n = (u32)sc.Polys.size();
    for (u32 i = 0; i < n; i++)
        g.RenderPolygonRAM[i] = &sc.Polys[i];
    g.RenderNumPolygons = n;
    r3.TexFlat = sc.Tex.get();
    r3.TexPalFlat = sc.TexPal.get();
}

class BandPool
{
public:
    static BandPool& Get()
    {
        // (never destroyed: its threads wait for work until Stop, or the process ends)
        static BandPool* pool = new BandPool();
        return *pool;
    }

    // The workers end (the run that had the session is over, the next one starts in this
    // process: DualStart.h). Every owner has gone by then, so no job is left; the next session
    // starts them again, the per-thread band memory with them.
    void Stop()
    {
        std::vector<std::thread> ending;
        {
            std::lock_guard<std::mutex> lk(M);
            if (!Up)
                return;
            Quit = true;
            Cv.notify_all();
            ending.swap(Threads);
        }
        for (std::thread& t : ending)
            t.join();
        std::lock_guard<std::mutex> lk(M);
        Jobs.clear();
        Quit = false;
        Up = false;
    }

    int Workers() const { return NWorkers; }

    // the workers started now (a session's start), not at the first scene a capture waits for
    void Prewarm() { StartWorkers(); }

    // a job queued; urgent: ahead of its owner's jobs nobody has started
    void Submit(const std::shared_ptr<SceneJob>& job, bool urgent)
    {
        StartWorkers();
        std::lock_guard<std::mutex> lk(M);
        auto at = Jobs.end();
        if (urgent)
            for (auto it = Jobs.begin(); it != Jobs.end(); ++it)
                if ((*it)->Owner == job->Owner && (*it)->State == JobQueued)
                {
                    at = it;
                    break;
                }
        job->TQueued = NowNs();
        Jobs.insert(at, job);
        Cv.notify_all();
    }

    // the calling thread works on its owner's jobs (this one first) until this one is done
    void Help(const std::shared_ptr<SceneJob>& job)
    {
        std::unique_lock<std::mutex> lk(M);
        while (job->State != JobDone)
        {
            if (!RunOne(lk, job->Owner, job.get()))
                Cv.wait(lk);
        }
    }

    // the owner's jobs nobody has started dropped, those under way finished (its owner goes or
    // forgets its scenes)
    void Forget(const BandOwner* owner)
    {
        std::unique_lock<std::mutex> lk(M);
        for (auto it = Jobs.begin(); it != Jobs.end();)
        {
            if ((*it)->Owner == owner && (*it)->State == JobQueued)
            {
                (*it)->Sc->Busy.store(false, std::memory_order_release);
                (*it)->State = JobDone;
                it = Jobs.erase(it);
            }
            else
                ++it;
        }
        for (;;)
        {
            bool left = false;
            for (auto& j : Jobs)
                left |= j->Owner == owner;
            if (!left)
                break;
            if (!RunOne(lk, owner, nullptr))
                Cv.wait(lk);
        }
    }

private:
    BandPool()
    {
        const char* e = getenv("MELONDS_DUALCAP_WORKERS");
        NWorkers = std::clamp(e ? atoi(e) : 3, 0, 4);
    }

    void StartWorkers()
    {
        std::lock_guard<std::mutex> lk(M);
        if (Up)
            return;
        Up = true;
        for (int i = 0; i < NWorkers; i++)
            Threads.emplace_back([this] { WorkerMain(); });
        if (NWorkers)
            fprintf(stderr, "dualcapture: %d band workers draw kept scenes ahead\n", NWorkers);
    }

    void WorkerMain()
    {
        pthread_setname_np(pthread_self(), "mn-cap3d");
        Work();
        // (an ordinary thread: started from a DS thread it would inherit its real time level)
        sched_param sp {};
        sched_setscheduler(0, SCHED_OTHER, &sp);
        // (and on every core: a DS thread that starts it is held to the emulation cores)
        cpu_set_t all;
        CPU_ZERO(&all);
        const int ncpu = (int)sysconf(_SC_NPROCESSORS_CONF);
        for (int c = 0; c < ncpu && c < CPU_SETSIZE; c++)
            CPU_SET(c, &all);
        sched_setaffinity(0, sizeof(all), &all);
        std::unique_lock<std::mutex> lk(M);
        while (!Quit)
            if (!RunOne(lk, nullptr, nullptr))
                Cv.wait(lk);
    }

    static melonDS::SoftRenderer3D::BandWork& Work()
    {
        thread_local std::unique_ptr<melonDS::SoftRenderer3D::BandWork> w;
        if (!w)
            w = std::make_unique<melonDS::SoftRenderer3D::BandWork>();
        return *w;
    }

    // what a job has to give now: 0 its set up (it takes a free renderer of its owner), 1 a band
    // to draw, 2 a band to finish; -1 nothing. A queued job starts only after its owner's jobs
    // queued before it. Under the lock.
    int Claim(SceneJob& j, bool earlierQueued, int& band)
    {
        if (j.State == JobQueued)
        {
            if (earlierQueued)
                return -1;
            for (int r = 0; r < kJobRenderers; r++)
                if (!j.Owner->Taken[r])
                {
                    j.Owner->Taken[r] = true;
                    j.Slot = r;
                    j.State = JobPreparing;
                    j.TStart = NowNs();
                    return 0;
                }
            return -1;
        }
        if (j.State == JobDrawing && j.NextDraw < kBands)
        {
            band = j.NextDraw++;
            return 1;
        }
        if (j.State == JobFinishing && j.NextFinish < kBands)
        {
            band = j.NextFinish++;
            return 2;
        }
        return -1;
    }

    // One piece of work: of the job first (when given), else of the owner's jobs (when given),
    // else of any job, in the order they were queued. Called and returns with the lock held;
    // false: nothing to take now.
    bool RunOne(std::unique_lock<std::mutex>& lk, const BandOwner* owner, SceneJob* first)
    {
        std::shared_ptr<SceneJob> job;
        int what = -1, band = 0;
        for (int pass = first ? 0 : 1; pass < 2 && what < 0; pass++)
        {
            for (size_t i = 0; i < Jobs.size() && what < 0; i++)
            {
                SceneJob& j = *Jobs[i];
                if ((pass == 0 && &j != first) || (owner && j.Owner != owner))
                    continue;
                bool earlierQueued = false;
                for (size_t k = 0; k < i; k++)
                    earlierQueued |= Jobs[k]->Owner == j.Owner && Jobs[k]->State == JobQueued;
                what = Claim(j, earlierQueued, band);
                if (what >= 0)
                    job = Jobs[i];
            }
        }
        if (what < 0)
            return false;
        lk.unlock();
        SceneJob& j = *job;
        melonDS::SoftRenderer3D& r3 = *j.Owner->R3[j.Slot];
        bool banded = true;
        long long cpu = 0;
        if (what == 0)
        {
            LoadSceneInto(*j.Sc, *j.Owner->G3[j.Slot], r3);
            banded = r3.PrepareBands();
        }
        else if (what == 1)
        {
            cpu = ThreadCpuNs();
            r3.DrawBand(Work(), band * kBandLines, band * kBandLines + kBandLines);
            cpu = ThreadCpuNs() - cpu;
        }
        else
        {
            const int y0 = band * kBandLines;
            r3.FinishBand(y0, y0 + kBandLines);
            for (int y = y0; y < y0 + kBandLines; y++)
                memcpy(&j.Sc->Out[y * 256], r3.SceneLine(y), 256 * 4);
        }
        lk.lock();
        bool done = false;
        if (what == 0)
        {
            if (banded)
                j.State = JobDrawing;
            else
                done = true;
        }
        else if (what == 1)
        {
            j.CpuDraw += cpu;
            if (++j.Drawn == kBands)
            {
                j.State = JobFinishing;
                j.TDrawn = NowNs();
            }
        }
        else if (++j.Finished == kBands)
        {
            j.Sc->OutReady = true;
            j.Sc->OutAny = r3.BandsDrewAny;
            done = true;
        }
        if (done)
        {
            j.TDone = NowNs();
            j.State = JobDone;
            j.Owner->Taken[j.Slot] = false;
            j.Sc->Busy.store(false, std::memory_order_release);
            Jobs.erase(std::find(Jobs.begin(), Jobs.end(), job));
        }
        Cv.notify_all();
        return true;
    }

    std::mutex M;
    std::condition_variable Cv;
    std::deque<std::shared_ptr<SceneJob>> Jobs;
    // (under M) the workers are there; Stop asks them to end
    bool Up = false, Quit = false;
    std::vector<std::thread> Threads;
    int NWorkers = 0;
};

// ---- finished captures shared between the two consoles of a session ----
//
// Each console of a session computes both DSes' captures, so a game that reads a capture back
// every frame costs each console two software scenes a frame. But the DS a console shows is the
// DS the other console keeps hidden, and both compute the very same bytes for it. So each console
// sends the captures its shown DS finishes (the finished lines, XOR'd with the lines it sent last
// and packed with zlib: a few KB) over the session's side link (DualNet::SideLink), and the other
// console's hidden DS, when it comes to the same capture, takes those lines instead of drawing
// the scene itself. A capture whose lines do not come in time, or that do not have the shape of
// its own, is drawn as before: the same bytes either way, only the time differs. Captures of a
// scene with shadow polygons are not shared (their stencil runs on from one scene drawn to the
// next, so the hidden DS draws them itself).

// one finished capture as sent: the lines in the order the record kept them
struct SharedRec
{
    u32 Epoch = 0;
    int Frame = 0;
    std::vector<u32> Meta;      // per line: bank | line << 2 | (256 wide) << 10 | first halfword << 16
    std::vector<u16> Lines;     // 256 halfwords a line
};

u32 LineMeta(u32 bank, u32 line, u32 width, u32 dst)
{
    return bank | (line << 2) | ((width == 256 ? 1u : 0u) << 10) | (dst << 16);
}

constexpr u32 kShareMagic = 0x434E4447;     // "GDNC"
constexpr u32 kShareHello = 0x484E4447;     // "GDNH"
constexpr int kShareKept = 32;              // captures kept for the hidden DS
constexpr int kShareWaitMs = 150;           // how long the hidden DS waits for one

class ShareLink
{
public:
    static ShareLink& Get()
    {
        // (never destroyed: Stop ends its threads)
        static ShareLink* link = new ShareLink();
        return *link;
    }

    // The session started: the side link is set up on a thread of its own; until it is there
    // nothing is shared. shownClock: the frame of the DS this console shows (what it shares from)
    void Start(const std::atomic<int>* shownClock, bool realTime)
    {
        const char* e = getenv("MELONDS_DUALCAP_SHARE");
        if (e && e[0] == '0')
        {
            fprintf(stderr, "dualcapture: captures not shared with the other console (MELONDS_DUALCAP_SHARE=0)\n");
            return;
        }
        std::lock_guard<std::mutex> lk(M);
        if (Started)
            return;
        Started = true;
        Clock = shownClock;
        RealTime = realTime;
        Connector = std::thread([this] { ConnectMain(); });
    }

    void Stop()
    {
        {
            std::lock_guard<std::mutex> lk(M);
            if (!Started)
                return;
            Stopping = true;
            if (Fd >= 0)
                shutdown(Fd, SHUT_RDWR);
            Cv.notify_all();
        }
        if (Connector.joinable())
            Connector.join();
        if (Sender.joinable())
            Sender.join();
        if (Receiver.joinable())
            Receiver.join();
        std::lock_guard<std::mutex> lk(M);
        if (Fd >= 0)
            close(Fd);
        Fd = -1;
        Up = false;
        fprintf(stderr, "dualcapture: captures shared: %llu sent (%.1f KB a capture), %llu came (%llu taken, %llu late or unused)\n",
                (unsigned long long)SentRecs, SentRecs ? SentBytes / 1024.0 / SentRecs : 0.0, (unsigned long long)CameRecs,
                (unsigned long long)TakenRecs, (unsigned long long)(CameRecs - TakenRecs));
        // (as it was before the session: a session in a later run of this process starts afresh)
        Started = Stopping = false;
        MyFrom = PeerFrom = 0;
        Clock = nullptr;
        Out.clear();
        In.clear();
        SentRecs = SentBytes = CameRecs = TakenRecs = 0;
    }

    // this console sends its shown DS's capture of that frame (the link is up and it said it would)
    bool Sending(int frame)
    {
        std::lock_guard<std::mutex> lk(M);
        return Up && frame >= MyFrom;
    }

    void Send(SharedRec&& r)
    {
        std::lock_guard<std::mutex> lk(M);
        if (!Up)
            return;
        Out.push_back(std::move(r));
        Cv.notify_all();
    }

    // the other console sends its capture of that frame of its DS (this console's hidden one)
    bool Expect(int frame)
    {
        std::lock_guard<std::mutex> lk(M);
        return Up && PeerFrom > 0 && frame >= PeerFrom;
    }

    // the other console's capture of that frame, waited for up to timeoutMs
    bool Take(u32 epoch, int frame, SharedRec& out, int timeoutMs)
    {
        std::unique_lock<std::mutex> lk(M);
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        for (;;)
        {
            for (auto it = In.begin(); it != In.end(); ++it)
                if (it->Frame == frame && it->Epoch == epoch)
                {
                    out = std::move(*it);
                    In.erase(it);
                    TakenRecs++;
                    return true;
                }
            if (!Up || Stopping)
                return false;
            if (Cv.wait_until(lk, until) == std::cv_status::timeout)
                return false;
        }
    }

private:
    void Level(const char* name)
    {
        pthread_setname_np(pthread_self(), name);
        // (just under the emulation threads: they wait for these lines)
        sched_param sp {};
        sp.sched_priority = 70;
        if (!RealTime || pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0)
        {
            sp.sched_priority = 0;
            sched_setscheduler(0, SCHED_OTHER, &sp);
        }
    }

    void ConnectMain()
    {
        Level("mn-capshare");
        const int fd = DualNet::SideLink(30000);
        if (fd < 0)
            return;
        // (this console shares its shown DS's captures from two frames on: every capture of
        // those is finished after this point; the other says from where it shares its own)
        const u32 from = (u32)(Clock->load() + 2);
        const u32 hello[2] = {kShareHello, from};
        u32 theirs[2] = {};
        if (!SendBytes(fd, hello, sizeof(hello)) || !RecvBytes(fd, theirs, sizeof(theirs)) || theirs[0] != kShareHello)
        {
            fprintf(stderr, "dualcapture: the side link gave no greeting, captures not shared\n");
            close(fd);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(M);
            if (Stopping)
            {
                close(fd);
                return;
            }
            Fd = fd;
            MyFrom = (int)from;
            PeerFrom = (int)theirs[1];
            Up = true;
        }
        fprintf(stderr, "dualcapture: captures shared with the other console from frame %u (the other's from %u)\n", from, theirs[1]);
        Sender = std::thread([this] { SendMain(); });
        Receiver = std::thread([this] { RecvMain(); });
    }

    static bool SendBytes(int fd, const void* p, size_t n)
    {
        const u8* b = (const u8*)p;
        while (n > 0)
        {
            const ssize_t k = send(fd, b, n, MSG_NOSIGNAL);
            if (k < 0 && errno == EINTR)
                continue;
            if (k <= 0)
                return false;
            b += k;
            n -= (size_t)k;
        }
        return true;
    }

    static bool RecvBytes(int fd, void* p, size_t n)
    {
        u8* b = (u8*)p;
        while (n > 0)
        {
            const ssize_t k = recv(fd, b, n, 0);
            if (k < 0 && errno == EINTR)
                continue;
            if (k <= 0)
                return false;
            b += k;
            n -= (size_t)k;
        }
        return true;
    }

    void Down(const char* why)
    {
        std::lock_guard<std::mutex> lk(M);
        if (Up)
            fprintf(stderr, "dualcapture: the side link is gone (%s): captures no longer shared\n", why);
        Up = false;
        if (Fd >= 0)
            shutdown(Fd, SHUT_RDWR);
        Cv.notify_all();
    }

    void SendMain()
    {
        Level("mn-capsend");
        std::vector<u16> prev(192 * 256, 0), x;
        std::vector<u8> z, msg;
        u32 prevEpoch = ~0u;
        for (;;)
        {
            SharedRec r;
            {
                std::unique_lock<std::mutex> lk(M);
                Cv.wait(lk, [this] { return !Out.empty() || !Up || Stopping; });
                if (!Up || Stopping)
                    return;
                r = std::move(Out.front());
                Out.pop_front();
            }
            const u32 n = (u32)r.Meta.size();
            // (each resync starts the XOR afresh)
            if (r.Epoch != prevEpoch)
                std::fill(prev.begin(), prev.end(), 0);
            prevEpoch = r.Epoch;
            x.resize(n * 256);
            for (u32 i = 0; i < n * 256; i++)
            {
                x[i] = r.Lines[i] ^ prev[i];
                prev[i] = r.Lines[i];
            }
            uLongf zlen = compressBound(n * 512);
            z.resize(zlen);
            if (compress2(z.data(), &zlen, (const Bytef*)x.data(), n * 512, 1) != Z_OK)
            {
                Down("could not pack");
                return;
            }
            const u32 head[2] = {kShareMagic, (u32)(12 + n * 4 + zlen)};
            const u32 info[3] = {r.Epoch, (u32)r.Frame, n};
            msg.resize(8 + 12 + n * 4 + zlen);
            memcpy(msg.data(), head, 8);
            memcpy(msg.data() + 8, info, 12);
            memcpy(msg.data() + 20, r.Meta.data(), n * 4);
            memcpy(msg.data() + 20 + n * 4, z.data(), zlen);
            if (!SendBytes(Fd, msg.data(), msg.size()))
            {
                Down("send");
                return;
            }
            std::lock_guard<std::mutex> lk(M);
            SentRecs++;
            SentBytes += msg.size();
        }
    }

    void RecvMain()
    {
        Level("mn-caprecv");
        std::vector<u16> prev(192 * 256, 0);
        std::vector<u8> body;
        u32 prevEpoch = ~0u;
        for (;;)
        {
            u32 head[2];
            if (!RecvBytes(Fd, head, 8) || head[0] != kShareMagic || head[1] < 12 || head[1] > 1024 * 1024)
            {
                Down("receive");
                return;
            }
            body.resize(head[1]);
            if (!RecvBytes(Fd, body.data(), body.size()))
            {
                Down("receive");
                return;
            }
            u32 info[3];
            memcpy(info, body.data(), 12);
            const u32 n = info[2];
            if (n > 192 || 12 + n * 4 > body.size())
            {
                Down("a capture of another shape");
                return;
            }
            SharedRec r;
            r.Epoch = info[0];
            r.Frame = (int)info[1];
            r.Meta.resize(n);
            memcpy(r.Meta.data(), body.data() + 12, n * 4);
            r.Lines.resize(n * 256);
            uLongf len = n * 512;
            if (uncompress((Bytef*)r.Lines.data(), &len, body.data() + 12 + n * 4, body.size() - 12 - n * 4) != Z_OK || len != n * 512)
            {
                Down("could not unpack");
                return;
            }
            if (r.Epoch != prevEpoch)
                std::fill(prev.begin(), prev.end(), 0);
            prevEpoch = r.Epoch;
            for (u32 i = 0; i < n * 256; i++)
            {
                r.Lines[i] ^= prev[i];
                prev[i] = r.Lines[i];
            }
            std::lock_guard<std::mutex> lk(M);
            CameRecs++;
            // (kept for a while: the hidden DS comes to it a frame or two later)
            while ((int)In.size() >= kShareKept)
                In.pop_front();
            In.push_back(std::move(r));
            Cv.notify_all();
        }
    }

    std::mutex M;
    std::condition_variable Cv;
    bool Started = false, Stopping = false, Up = false, RealTime = false;
    int Fd = -1;
    int MyFrom = 0, PeerFrom = 0;
    const std::atomic<int>* Clock = nullptr;
    std::deque<SharedRec> Out, In;
    std::thread Connector, Sender, Receiver;
    u64 SentRecs = 0, SentBytes = 0, CameRecs = 0, TakenRecs = 0;
};

// ---- tests: kept scenes written to files, and drawn again from them ----
//
// MELONDS_DUALCAP_DUMP=<dir>:<every>:<max>   every <every>-th scene drawn (both DSes counted
//                                            together) written to <dir>/scene_<k>.bin, at most <max>
// MELONDS_DUALCAP_BENCH=<reps>:<file>,...    at the session's start: each file's scene drawn
//                                            <reps> times, timed (and the ways of drawing it
//                                            compared), then the program ends

constexpr u32 kSceneMagic = 0x3153534D; // "MSS1"

template <typename T>
bool PutRaw(FILE* f, const T* p, size_t n) { return fwrite(p, sizeof(T), n, f) == n; }
template <typename T>
bool GetRaw(FILE* f, T* p, size_t n) { return fread(p, sizeof(T), n, f) == n; }

bool WriteScene(const char* path, const Scene& sc, const u8* stencil, bool prev)
{
    FILE* f = fopen(path, "wb");
    if (!f)
        return false;
    const u32 head[3] = {kSceneMagic, (u32)sc.Polys.size(), (u32)sc.Verts.size()};
    const u8 prevByte = prev ? 1 : 0;
    bool ok = PutRaw(f, head, 3) && PutRaw(f, &sc.DispCnt, 1) && PutRaw(f, &sc.AlphaRef, 1) && PutRaw(f, sc.Toon, 32)
        && PutRaw(f, sc.Edge, 8) && PutRaw(f, &sc.FogColor, 1) && PutRaw(f, &sc.FogOffset, 1) && PutRaw(f, &sc.FogShift, 1)
        && PutRaw(f, sc.FogDensity, 34) && PutRaw(f, &sc.Clear1, 1) && PutRaw(f, &sc.Clear2, 1)
        && PutRaw(f, sc.Polys.data(), sc.Polys.size()) && PutRaw(f, sc.VIdx.data(), sc.Polys.size() * 10)
        && PutRaw(f, sc.Verts.data(), sc.Verts.size()) && PutRaw(f, sc.Tex.get(), 512 * 1024)
        && PutRaw(f, sc.TexPal.get(), 128 * 1024) && PutRaw(f, stencil, 512) && PutRaw(f, &prevByte, 1);
    ok = (fclose(f) == 0) && ok;
    return ok;
}

bool ReadScene(const char* path, Scene& sc, u8* stencil, bool& prev)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return false;
    u32 head[3];
    u8 prevByte = 0;
    bool ok = GetRaw(f, head, 3) && head[0] == kSceneMagic && head[1] <= 2048 && head[2] <= 6144 * 2;
    if (ok)
    {
        sc.Polys.resize(head[1]);
        sc.VIdx.resize(head[1] * 10);
        sc.Verts.resize(head[2]);
        sc.Tex = std::make_unique<u8[]>(512 * 1024);
        sc.TexPal = std::make_unique<u8[]>(128 * 1024);
        ok = GetRaw(f, &sc.DispCnt, 1) && GetRaw(f, &sc.AlphaRef, 1) && GetRaw(f, sc.Toon, 32) && GetRaw(f, sc.Edge, 8)
            && GetRaw(f, &sc.FogColor, 1) && GetRaw(f, &sc.FogOffset, 1) && GetRaw(f, &sc.FogShift, 1)
            && GetRaw(f, sc.FogDensity, 34) && GetRaw(f, &sc.Clear1, 1) && GetRaw(f, &sc.Clear2, 1)
            && GetRaw(f, sc.Polys.data(), head[1]) && GetRaw(f, sc.VIdx.data(), head[1] * 10)
            && GetRaw(f, sc.Verts.data(), head[2]) && GetRaw(f, sc.Tex.get(), 512 * 1024)
            && GetRaw(f, sc.TexPal.get(), 128 * 1024) && GetRaw(f, stencil, 512) && GetRaw(f, &prevByte, 1);
    }
    fclose(f);
    prev = prevByte != 0;
    // (the vertex indices are checked: a polygon never points outside the scene's vertices)
    for (size_t i = 0; ok && i < sc.Polys.size(); i++)
        for (u32 k = 0; k < sc.Polys[i].NumVertices && k < 10; k++)
            ok = sc.VIdx[i * 10 + k] < sc.Verts.size();
    if (ok)
        LinkVertices(sc);
    return ok;
}

void DumpScene(const Scene& sc, const u8* stencil, bool prev)
{
    static const char* dir = nullptr;
    static int every = 0, most = 0;
    static std::atomic<int> seen {0}, written {0};
    static const bool on = [] {
        const char* e = getenv("MELONDS_DUALCAP_DUMP");
        if (!e || !*e)
            return false;
        static std::string d(e);
        const size_t c = d.find(':');
        every = 1;
        most = 16;
        if (c != std::string::npos)
        {
            sscanf(d.c_str() + c + 1, "%d:%d", &every, &most);
            d.resize(c);
        }
        dir = d.c_str();
        return every > 0;
    }();
    if (!on)
        return;
    const int k = seen.fetch_add(1);
    if (k % every != 0 || written.load() >= most)
        return;
    const int w = written.fetch_add(1);
    char path[512];
    snprintf(path, sizeof(path), "%s/scene_%d.bin", dir, w);
    fprintf(stderr, "dualcapture: scene %d (%zu polygons) written to %s: %s\n", k, sc.Polys.size(), path,
            WriteScene(path, sc, stencil, prev) ? "ok" : "FAILED");
}

// MELONDS_DUALCAP_DUMPLINES=<file>:<records>  (tests) the finished lines of the first records
// appended to file, 512 bytes a line
void DumpLine(const u16* out, u32 width, bool first)
{
    static FILE* f = nullptr;
    static int left = 0;
    static const bool on = [] {
        const char* e = getenv("MELONDS_DUALCAP_DUMPLINES");
        if (!e || !*e)
            return false;
        std::string d(e);
        const size_t c = d.find(':');
        left = c == std::string::npos ? 60 : atoi(d.c_str() + c + 1);
        if (c != std::string::npos)
            d.resize(c);
        f = fopen(d.c_str(), "wb");
        return f != nullptr;
    }();
    if (!on || !f)
        return;
    if (first && --left < 0)
    {
        fclose(f);
        f = nullptr;
        return;
    }
    u16 line[256] = {};
    memcpy(line, out, std::min<u32>(width, 256) * 2);
    fwrite(line, 2, 256, f);
}

// ---- a capture's kept lines ----

struct LineRec
{
    u32 Below[512];     // engine A's two layers under the 3D layer (SoftRenderer2D::BGOBJLine)
    u32 After[512];     // the two drawn above it (kDeferMark: none)
    u8 Win[256];
    u16 SrcB[256];
    u32 Cnt = 0;
    u16 BlendCnt = 0;
    u8 EVA = 0, EVB = 0, EVY = 0;
    u16 XPos = 0;
    bool Abort = false;
    bool ThreeDOnly = false;
    bool HaveSrcB = false;
    u8 Bank = 0;
    u8 Line = 0;
    u16 Dst = 0;        // the line's first halfword in the bank
    u16 Width = 0;
};

struct Pending
{
    LineRec Lines[192];
    int N = 0;
    int Owned = 0;      // pieces of VRAM still waiting for one of its lines
    int SceneIdx = -1;
    int Frame = 0;      // the DS's frame it was taken in (DualDs's numbers)
    bool Open = false;  // its frame is still being drawn
    bool InUse = false;
};

constexpr int kMaxPending = 8;
constexpr int kPieceBytes = 256;
constexpr int kPieces = 0x20000 / kPieceBytes;

enum Why { Why_Read, Why_Mapped, Why_SourceB, Why_Texture, Why_Eager, Why_Full, Why_State, Why_Count };
const char* const kWhyName[Why_Count] = {"read", "mapped", "source B", "texture", "frame end", "full", "state"};

class CaptureShadow : public melonDS::SoftRenderer
{
public:
    explicit CaptureShadow(NDS& nds)
        : SoftRenderer(nds), ResolveG3(std::make_unique<melonDS::GPU3D>(nds.GPU))
    {
        melonDS::RendererSettings s {};
        s.ScaleFactor = 1;
        s.Threaded = false;
        SoftRenderer::SetRenderSettings(s);
        ResolveR3 = std::make_unique<melonDS::SoftRenderer3D>(*ResolveG3, *this);
        ResolveR3->Reset();
        // (the shadow stencil a scene drawn line by line starts from: as the renderer has it)
        memcpy(CarryStencil, ResolveR3->Stencil(), sizeof(CarryStencil));
        CarryPrev = ResolveR3->PrevShadowMask();
        const char* async = getenv("MELONDS_DUALCAP_ASYNC");
        Async = !(async && async[0] == '0');
        if (Async)
            BandPool::Get().Prewarm();
        if (Async)
            for (int r = 0; r < kJobRenderers; r++)
            {
                Jobs.G3[r] = std::make_unique<melonDS::GPU3D>(nds.GPU);
                Jobs.R3[r] = std::make_unique<melonDS::SoftRenderer3D>(*Jobs.G3[r], *this);
                Jobs.R3[r]->Reset();
            }
        // (the 3D layer is never drawn into a line here: a black one in case)
        memset(ZeroLine, 0, sizeof(ZeroLine));
        Output3D = ZeroLine;
        VStamp.assign(6144 * 2, 0);
        VMap.assign(6144 * 2, 0);
        Eager = getenv("MELONDS_DUALDS_CAPEAGER") && getenv("MELONDS_DUALDS_CAPEAGER")[0] == '1';
        for (auto& b : Own)
            for (auto& p : b)
                p = {-1, -1};
    }

    ~CaptureShadow() override
    {
        // (no band job of this DS may run on: its renderers go)
        if (Async)
            BandPool::Get().Forget(&Jobs);
    }

    void SetRenderSettings(melonDS::RendererSettings&) override {}

    // ---- the GPU's calls (SessionRenderer) ----

    void Line(u32 line)
    {
        if (line == 0)
            BeginFrame();
        if (!Capturing)
            return;
        const long long t0 = NowNs();
        DoLine();
        Ns2D += NowNs() - t0;
    }

    void Sprites(u32 line)
    {
        // (line 0's sprites are drawn at the end of the frame before, line 262)
        if (line == 0)
        {
            SpritesZero = (GPU.CaptureCnt & (1u << 31)) != 0;
            if (SpritesZero)
                SpritesA(0);
            return;
        }
        if (Capturing)
            SpritesA(line);
    }

    // VCount 215: the scene latched at the VBlank is the next frame's; kept now when that
    // frame captures (melonDS's software renderer draws it here)
    void Start3D()
    {
        Unref(NextScene);
        NextScene = -1;
        if (GPU.CaptureCnt & (1u << 31))
            NextScene = TakeScene();
    }

    // VBlank: the capture's frame is drawn
    void FrameEnd()
    {
        Capturing = false;
        if (Cur < 0)
            return;
        Pending& p = *Pool[Cur];
        p.Open = false;
        const int idx = Cur;
        Cur = -1;
        if (p.N == 0 || p.Owned == 0)
            Free(idx);
        else if (Eager)
            Finish(idx, Why_Eager);
    }

    // the GPU's SyncVRAMCapture: the capture in blocks start.. of bank is about to be read or
    // overwritten
    void Resolve(u32 bank, u32 start, u32 size)
    {
        if (bank > 3 || !OwnedPieces[bank])
            return;
        const u32 blocks = size == 0 ? 1 : size;
        for (u32 i = 0; i < blocks; i++)
        {
            const u32 block = (start + i) & 3;
            SettlePieces(bank, block * 128, 128, Why_Read);
        }
    }

    // every kept line finished (a savestate is written)
    void ResolveAll(Why why)
    {
        for (int i = 0; i < (int)Pool.size(); i++)
            if (Pool[i] && Pool[i]->InUse && Pool[i]->Owned)
                Finish(i, why);
    }

    // everything forgotten (the console reset, a state loaded: VRAM is new)
    void Drop()
    {
        if (Async)
            BandPool::Get().Forget(&Jobs);
        for (auto& b : Own)
            for (auto& p : b)
                p = {-1, -1};
        for (int& n : OwnedPieces)
            n = 0;
        for (auto& p : Pool)
            if (p)
            {
                p->InUse = false;
                p->N = p->Owned = 0;
                p->SceneIdx = -1;
            }
        for (auto& s : Scenes)
            if (s)
                s->Refs = 0;
        Cur = -1;
        NextScene = -1;
        Capturing = false;
        RenderedScene = 0;
        RenderedLines = false;
        CurOut = nullptr;
    }

    void PrintCounts(const char* who) const
    {
        const double n = CaptureFrames ? (double)CaptureFrames : 1.0;
        fprintf(stderr,
                "dualcapture %s: %llu frames with a capture, %llu lines kept for their 3D, %llu written at once | scenes kept %llu, "
                "drawn %llu | per capture frame: lines %.2f ms, sprites %.2f ms, scene copies %.2f ms (textures %.2f, %.0f polygons "
                "%.0f vertices); finishing %.2f ms in all\n",
                who, (unsigned long long)CaptureFrames, (unsigned long long)LinesKept, (unsigned long long)LinesNow,
                (unsigned long long)ScenesTaken, (unsigned long long)ScenesDrawn, Ns2D / 1e6 / n, NsObj / 1e6 / n, NsTake / 1e6 / n,
                NsTakeTex / 1e6 / n, PolysTaken / (double)std::max<u64>(1, ScenesTaken), VertsTaken / (double)std::max<u64>(1, ScenesTaken),
                NsFinish / 1e6);
        std::string why;
        for (int i = 0; i < Why_Count; i++)
            if (Finished[i])
                why += std::string(why.empty() ? "" : ", ") + kWhyName[i] + " " + std::to_string(Finished[i]);
        std::string cnts;
        for (int i = 0; i < CntsSeen; i++)
        {
            char b[16];
            snprintf(b, sizeof(b), "%s%08x", i ? " " : "", Cnts[i]);
            cnts += b;
        }
        fprintf(stderr, "dualcapture %s: captures finished: %s; capture settings %s\n", who, why.empty() ? "none" : why.c_str(),
                cnts.empty() ? "none" : cnts.c_str());
        fprintf(stderr, "dualcapture %s: scenes drawn in bands: %llu ahead (%llu of them used), %llu when needed; %llu line by line; "
                "waited %.2f ms a capture frame for scenes\n", who, (unsigned long long)ScenesAhead, (unsigned long long)JobsUsed,
                (unsigned long long)JobsNow, (unsigned long long)ScenesInLines, NsWait / 1e6 / n);
        if (Role != ShareNone)
            fprintf(stderr, "dualcapture %s: captures %s the other console: %llu sent, %llu taken, %llu late, %llu of another shape; "
                    "waited %.2f ms a capture frame for them\n", who, Role == ShareSend ? "for" : "from", (unsigned long long)SharedSent,
                    (unsigned long long)SharedTaken, (unsigned long long)SharedLate, (unsigned long long)SharedOdd, NsShareWait / 1e6 / n);
        if (JobCount)
            fprintf(stderr, "dualcapture %s: band jobs on average: %.2f ms queued, %.2f set up and drawn, %.2f finished; needed %.2f ms after "
                    "queued; %llu of %llu waited for; the bands' drawing took %.2f ms of CPU a scene\n", who, JobStats[0] / 1e6 / JobCount, JobStats[1] / 1e6 / JobCount,
                    JobStats[2] / 1e6 / JobCount, JobStats[3] / 1e6 / JobCount, (unsigned long long)JobStats[4], (unsigned long long)JobCount,
                    JobStats[5] / 1e6 / JobCount);
    }

private:
    struct Piece
    {
        s16 Rec, Line;
    };

    // ---- a frame with a capture ----

    void BeginFrame()
    {
        Capturing = GPU.CaptureEnable;
        if (!Capturing)
        {
            Unref(NextScene);
            NextScene = -1;
            return;
        }
        CaptureFrames++;
        if (!SpritesZero)
            SpritesA(0);
        Cur = Alloc();
        Pending& p = *Pool[Cur];
        p.Open = true;
        p.Frame = FrameNo.load(std::memory_order_relaxed);
        p.SceneIdx = NextScene;
        NextScene = -1;
        if (p.SceneIdx < 0 && Needs3D())
            p.SceneIdx = TakeScene();
    }

    // the capture takes the 3D scene: source A is in it and is the 3D alone or engine A's
    // output with the scene on BG0
    bool Needs3D() const
    {
        const u32 cnt = GPU.CaptureCnt;
        if (((cnt >> 29) & 0x3) == 1)
            return false;
        if (cnt & (1u << 24))
            return true;
        return (GPU.GPU2D_A.DispCnt & (1u << 3)) != 0;
    }

    void DoLine()
    {
        const u32 vline = GPU.VCount;
        if (vline >= 192)
            return;
        const u32 cnt = GPU.CaptureCnt;
        const u32 sz = (cnt >> 20) & 0x3;
        const u32 width = sz == 0 ? 128 : 256;
        const u32 height = sz == 0 ? 128 : 64 * sz;
        if (vline >= height)
            return;
        const u32 bank = (cnt >> 16) & 0x3;
        if (!(GPU.VRAMMap_LCDC & (1u << bank)))
            return;
        NoteCnt(cnt);
        const u32 dst = ((((cnt >> 18) & 0x3) << 14) + vline * width) & 0xFFFF;
        const u32 mode = (cnt >> 29) & 0x3;

        // what the line reads must be final: engine A's BG and OBJ memory, source B
        SettleMapped();
        u16 srcB[256];
        bool haveB = false;
        if (mode != 0)
        {
            if (cnt & (1u << 25))
            {
                memcpy(srcB, GPU.DispFIFOBuffer, sizeof(srcB));
                haveB = true;
            }
            else
            {
                const u32 dispcnt = GPU.GPU2D_A.DispCnt;
                const u32 srcvram = (dispcnt >> 18) & 0x3;
                if (GPU.VRAMMap_LCDC & (1u << srcvram))
                {
                    u32 offset = vline * 256;
                    if (((dispcnt >> 16) & 0x3) != 2)
                        offset += ((cnt >> 26) & 0x3) << 14;
                    offset &= 0xFFFF;
                    SettlePieces(srcvram, (offset * 2) / kPieceBytes, (width * 2 + kPieceBytes - 1) / kPieceBytes, Why_SourceB);
                    memcpy(srcB, (const u16*)GPU.VRAM[srcvram] + offset, width * 2);
                    haveB = true;
                }
            }
        }

        Pending* p = Cur >= 0 ? Pool[Cur].get() : nullptr;
        LineRec* rec = p && p->N < 192 ? &p->Lines[p->N] : nullptr;
        bool later = false;
        bool threeDOnly = false;
        const u32* srcA = Output2D[0];
        if (mode != 1)
        {
            if (cnt & (1u << 24))
                later = threeDOnly = true;
            else
            {
                auto& a = static_cast<melonDS::SoftRenderer2D&>(*Rend2D_A);
                a.Defer3DBelow = rec ? rec->Below : nullptr;
                a.Deferred3D = false;
                a.DrawScanline(vline);
                a.Defer3DBelow = nullptr;
                if (a.Deferred3D)
                {
                    later = true;
                    memcpy(rec->After, a.LayerLine(), sizeof(rec->After));
                    memcpy(rec->Win, a.WindowLine(), sizeof(rec->Win));
                }
                else if (!rec)
                {
                    // (no room to keep a line: drawn with the scene now, see below)
                }
            }
        }
        if (later && !rec)
        {
            // never: a capture has at most 192 lines and one record a frame
            fprintf(stderr, "dualcapture: no room for line %u\n", vline);
            return;
        }
        if (!later)
        {
            u16* out = (u16*)GPU.VRAM[bank] + dst;
            CaptureLine(cnt, srcA, haveB ? srcB : nullptr, out, width);
            MarkWritten(bank, (dst * 2) / melonDS::VRAMDirtyGranularity);
            SetOwner(bank, dst, width, -1, -1);
            LinesNow++;
            return;
        }
        // kept: finished with the frame's scene when something reads it
        rec->Cnt = cnt;
        rec->BlendCnt = GPU.GPU2D_A.BlendCnt;
        rec->EVA = GPU.GPU2D_A.EVA;
        rec->EVB = GPU.GPU2D_A.EVB;
        rec->EVY = GPU.GPU2D_A.EVY;
        rec->XPos = GPU.GPU3D.RenderXPos;
        rec->Abort = GPU.GPU3D.AbortFrame;
        rec->ThreeDOnly = threeDOnly;
        rec->HaveSrcB = haveB;
        if (haveB)
            memcpy(rec->SrcB, srcB, width * 2);
        rec->Bank = (u8)bank;
        rec->Line = (u8)vline;
        rec->Dst = (u16)dst;
        rec->Width = (u16)width;
        if (p->SceneIdx < 0)
            p->SceneIdx = TakeScene();
        SetOwner(bank, dst, width, (s16)Cur, (s16)p->N);
        p->N++;
        LinesKept++;
    }

    // the capture settings seen (for the counts at the end)
    void NoteCnt(u32 cnt)
    {
        for (int i = 0; i < CntsSeen; i++)
            if (Cnts[i] == cnt)
                return;
        if (CntsSeen < 8)
            Cnts[CntsSeen++] = cnt;
    }

    void SpritesA(u32 line)
    {
        const long long t0 = NowNs();
        Rend2D_A->DrawSprites(line);
        NsObj += NowNs() - t0;
    }

    // ---- what reads VRAM: the kept lines it would read finished first ----

    // the banks engine A shows as BG or OBJ, or the 3D takes as textures
    void SettleMapped()
    {
        if (!OwnedBankMask())
            return;
        if (MapsSeen != GPU.VRAMMapWrites)
        {
            MapsSeen = GPU.VRAMMapWrites;
            u32 m = 0, t = 0;
            for (u32 v : GPU.VRAMMap_ABG)
                m |= v;
            for (u32 v : GPU.VRAMMap_AOBJ)
                m |= v;
            for (u32 v : GPU.VRAMMap_Texture)
                t |= v;
            Mapped2D = m & 0xF;
            MappedTex = t & 0xF;
        }
        const u32 hit = OwnedBankMask() & Mapped2D;
        for (u32 b = 0; b < 4; b++)
            if (hit & (1u << b))
                SettlePieces(b, 0, kPieces, Why_Mapped);
    }

    u32 OwnedBankMask() const
    {
        u32 m = 0;
        for (u32 b = 0; b < 4; b++)
            if (OwnedPieces[b])
                m |= 1u << b;
        return m;
    }

    void SettlePieces(u32 bank, u32 first, u32 count, Why why)
    {
        if (!OwnedPieces[bank])
            return;
        for (u32 i = first; i < first + count && i < (u32)kPieces; i++)
        {
            const s16 rec = Own[bank][i].Rec;
            if (rec >= 0)
                Finish(rec, why);
        }
    }

    void SetOwner(u32 bank, u32 dst, u32 width, s16 rec, s16 line)
    {
        const u32 first = (dst * 2) / kPieceBytes;
        const u32 n = (width * 2) / kPieceBytes;
        for (u32 i = first; i < first + n; i++)
        {
            Piece& pc = Own[bank][i & (kPieces - 1)];
            if (pc.Rec >= 0)
            {
                Pending& old = *Pool[pc.Rec];
                OwnedPieces[bank]--;
                if (--old.Owned == 0 && !old.Open)
                    Free(pc.Rec);
            }
            pc = {rec, line};
            if (rec >= 0)
            {
                Pool[rec]->Owned++;
                OwnedPieces[bank]++;
            }
        }
    }

    // every line of a record that still waits: drawn with its scene, into VRAM
    void Finish(int idx, Why why)
    {
        Pending& p = *Pool[idx];
        if (!p.InUse || !p.Owned)
            return;
        const long long t0 = NowNs();
        Finished[why]++;
        // (captures read in frames one after the other: a game that does so every frame)
        if (CaptureFrames != LastFinishFrame)
            ReadStreak = (CaptureFrames == LastFinishFrame + 1) ? ReadStreak + 1 : 1;
        LastFinishFrame = CaptureFrames;
        Scene* sc = p.SceneIdx >= 0 ? Scenes[p.SceneIdx].get() : nullptr;
        ScenesNeeded += sc ? 1 : 0;
        // (the hidden DS: the lines the other console's shown DS finished for this capture; a
        // savestate or a test finishes it here)
        if (sc && Role == ShareTake && sc->Bandable && why != Why_State && why != Why_Eager && TakeShared(idx, *sc))
        {
            NsFinish += NowNs() - t0;
            if (p.Owned == 0 && !p.Open)
                Free(idx);
            return;
        }
        if (sc)
            DrawScene(*sc);
        // (the shown DS: every line of it for the other console, which keeps this DS hidden)
        const bool send = sc && Role == ShareSend && sc->Bandable && ShareLink::Get().Sending(p.Frame);
        SharedRec rec;
        if (send)
        {
            rec.Epoch = DualNet::Epoch();
            rec.Frame = p.Frame;
            rec.Meta.resize(p.N);
            rec.Lines.assign(p.N * 256, 0);
        }
        u32 line3D[256];
        u32 srcA[256];
        u16 out[256];
        for (int k = 0; k < p.N && (p.Owned > 0 || send); k++)
        {
            const LineRec& r = p.Lines[k];
            const u32 first = (r.Dst * 2) / kPieceBytes;
            const u32 n = (r.Width * 2) / kPieceBytes;
            bool any = false;
            for (u32 i = first; i < first + n; i++)
            {
                const Piece& pc = Own[r.Bank][i & (kPieces - 1)];
                any |= pc.Rec == idx && pc.Line == k;
            }
            if (!any && !send)
                continue;
            SceneLine3D(r, p.SceneIdx >= 0, line3D);
            const u32* a = line3D;
            if (!r.ThreeDOnly)
            {
                for (int i = 0; i < 256; i++)
                {
                    u32 top = r.Below[i], second = r.Below[256 + i];
                    const u32 c = line3D[i];
                    if ((c >> 24) != 0 && (r.Win[i] & 0x01))
                    {
                        second = top;
                        top = c | 0x40000000;
                    }
                    const u32 a1 = r.After[i], a2 = r.After[256 + i];
                    if (a1 != melonDS::SoftRenderer2D::kDeferMark)
                    {
                        if (a2 != melonDS::SoftRenderer2D::kDeferMark)
                        {
                            top = a1;
                            second = a2;
                        }
                        else
                        {
                            second = top;
                            top = a1;
                        }
                    }
                    srcA[i] = Composite(top, second, r.Win[i], r.BlendCnt, r.EVA, r.EVB, r.EVY);
                }
                a = srcA;
            }
            CaptureLine(r.Cnt, a, r.HaveSrcB ? r.SrcB : nullptr, out, r.Width);
            DumpLine(out, r.Width, k == 0);
            if (send)
            {
                rec.Meta[k] = LineMeta(r.Bank, r.Line, r.Width, r.Dst);
                memcpy(&rec.Lines[k * 256], out, r.Width * 2);
            }
            u16* vram = (u16*)GPU.VRAM[r.Bank];
            for (u32 i = first; i < first + n; i++)
            {
                Piece& pc = Own[r.Bank][i & (kPieces - 1)];
                if (pc.Rec != idx || pc.Line != k)
                    continue;
                const u32 hw = (i & (kPieces - 1)) * (kPieceBytes / 2);
                memcpy(vram + hw, out + (i - first) * (kPieceBytes / 2), kPieceBytes);
                MarkWritten(r.Bank, (hw * 2) / melonDS::VRAMDirtyGranularity);
                pc = {-1, -1};
                OwnedPieces[r.Bank]--;
                p.Owned--;
            }
        }
        if (send)
        {
            ShareLink::Get().Send(std::move(rec));
            SharedSent++;
        }
        NsFinish += NowNs() - t0;
        if (p.Owned == 0 && !p.Open)
            Free(idx);
    }

    // The other console's lines for this capture of the hidden DS, put where its own would go.
    // False: none came in time (or not of this capture's shape): it is drawn here as before.
    bool TakeShared(int idx, Scene& sc)
    {
        Pending& p = *Pool[idx];
        if (!ShareLink::Get().Expect(p.Frame))
            return false;
        SharedRec got;
        const long long t0 = NowNs();
        const bool ok = ShareLink::Get().Take(DualNet::Epoch(), p.Frame, got, kShareWaitMs);
        NsShareWait += NowNs() - t0;
        if (!ok)
        {
            SharedLate++;
            return false;
        }
        bool same = (int)got.Meta.size() == p.N;
        for (int k = 0; same && k < p.N; k++)
        {
            const LineRec& r = p.Lines[k];
            same = got.Meta[k] == LineMeta(r.Bank, r.Line, r.Width, r.Dst);
        }
        if (!same)
        {
            if (!SharedOdd++)
                fprintf(stderr, "dualcapture: the other console's capture of frame %d has another shape: drawn here\n", p.Frame);
            return false;
        }
        // (the scene counts as drawn, for the stencil that runs on from scene to scene, as
        // DrawScene has it for a scene of bands; its lines are not at hand)
        if (RenderedScene != sc.Serial)
        {
            if (sc.AnyLine)
                CarryPrev = false;
            RenderedScene = sc.Serial;
            RenderedLines = false;
        }
        for (int k = 0; k < p.N && p.Owned > 0; k++)
        {
            const LineRec& r = p.Lines[k];
            const u32 first = (r.Dst * 2) / kPieceBytes;
            const u32 n = (r.Width * 2) / kPieceBytes;
            u16* vram = (u16*)GPU.VRAM[r.Bank];
            for (u32 i = first; i < first + n; i++)
            {
                Piece& pc = Own[r.Bank][i & (kPieces - 1)];
                if (pc.Rec != idx || pc.Line != k)
                    continue;
                const u32 hw = (i & (kPieces - 1)) * (kPieceBytes / 2);
                memcpy(vram + hw, &got.Lines[k * 256 + (i - first) * (kPieceBytes / 2)], kPieceBytes);
                MarkWritten(r.Bank, (hw * 2) / melonDS::VRAMDirtyGranularity);
                pc = {-1, -1};
                OwnedPieces[r.Bank]--;
                p.Owned--;
            }
        }
        SharedTaken++;
        return true;
    }

public:
    // DualDs: the frame the DS runs next; whether its captures go to the other console or come
    // from it
    std::atomic<int> FrameNo {0};
    u64 ScenesNeeded = 0;   // captures finished with their scene (the session's load, DualStart.h)
    enum ShareRole { ShareNone, ShareSend, ShareTake };
    ShareRole Role = ShareNone;

private:

    // the scene's line as SoftRenderer3D::GetLine gives it (X scroll, an aborted frame black)
    void SceneLine3D(const LineRec& r, bool haveScene, u32* out) const
    {
        if (r.Abort || !haveScene)
        {
            memset(out, 0, 256 * 4);
            return;
        }
        const u32* raw = CurOut ? CurOut + r.Line * 256 : ResolveR3->SceneLine(r.Line);
        const u16 xpos = r.XPos;
        if (xpos == 0)
        {
            memcpy(out, raw, 256 * 4);
            return;
        }
        if (xpos & 0x100)
        {
            int i = 0, j = xpos;
            for (; j < 512; i++, j++)
                out[i] = 0;
            for (j = 0; i < 256; i++, j++)
                out[i] = raw[j];
        }
        else
        {
            int i = 0, j = xpos;
            for (; j < 256; i++, j++)
                out[i] = raw[j];
            for (; i < 256; i++)
                out[i] = 0;
        }
    }

    // ---- kept scenes ----

    int TakeScene()
    {
        const long long t0 = NowNs();
        // (textures in a bank with kept lines: those finished first)
        if (OwnedBankMask())
        {
            u32 t = 0;
            for (u32 v : GPU.VRAMMap_Texture)
                t |= v;
            const u32 hit = OwnedBankMask() & t & 0xF;
            for (u32 b = 0; b < 4; b++)
                if (hit & (1u << b))
                    SettlePieces(b, 0, kPieces, Why_Texture);
        }
        int idx = -1;
        for (int i = 0; i < (int)Scenes.size(); i++)
            if (Scenes[i]->Refs == 0 && !Scenes[i]->Busy.load(std::memory_order_acquire))
            {
                idx = i;
                break;
            }
        if (idx < 0)
        {
            Scenes.push_back(std::make_unique<Scene>());
            idx = (int)Scenes.size() - 1;
            Scenes[idx]->Tex = std::make_unique<u8[]>(512 * 1024);
            Scenes[idx]->TexPal = std::make_unique<u8[]>(128 * 1024);
        }
        Scene& sc = *Scenes[idx];
        sc.Refs = 1;
        sc.Serial = ++SceneSerial;
        sc.Job = nullptr;
        sc.OutReady = false;
        bool bandable = true, anyLine = false;
        const melonDS::GPU3D& g3 = GPU.GPU3D;
        sc.DispCnt = g3.RenderDispCnt;
        sc.AlphaRef = g3.RenderAlphaRef;
        memcpy(sc.Toon, g3.RenderToonTable, sizeof(sc.Toon));
        memcpy(sc.Edge, g3.RenderEdgeTable, sizeof(sc.Edge));
        sc.FogColor = g3.RenderFogColor;
        sc.FogOffset = g3.RenderFogOffset;
        sc.FogShift = g3.RenderFogShift;
        memcpy(sc.FogDensity, g3.RenderFogDensityTable, sizeof(sc.FogDensity));
        sc.Clear1 = g3.RenderClearAttr1;
        sc.Clear2 = g3.RenderClearAttr2;
        const u32 n = std::min<u32>(g3.RenderNumPolygons, 2048);
        sc.Polys.resize(n);
        sc.VIdx.resize(n * 10);
        sc.Verts.clear();
        if (++VGen == 0)
        {
            std::fill(VStamp.begin(), VStamp.end(), 0);
            VGen = 1;
        }
        const melonDS::Vertex* vbase = g3.VertexRAM;
        const size_t vcount = sizeof(g3.VertexRAM) / sizeof(g3.VertexRAM[0]);
        // (the polygons and their vertices are scattered over polygon and vertex memory and mostly
        // no longer in the cache by line 215: asked for a few polygons ahead)
        for (u32 i = 0; i < n && i < 8; i++)
            PrefetchPolygon(g3.RenderPolygonRAM[i]);
        for (u32 i = 0; i < n; i++)
        {
            if (i + 8 < n)
                PrefetchPolygon(g3.RenderPolygonRAM[i + 8]);
            if (i + 4 < n)
            {
                const melonDS::Polygon* q = g3.RenderPolygonRAM[i + 4];
                for (u32 k = 0; k < q->NumVertices && k < 10; k++)
                    __builtin_prefetch(q->Vertices[k]);
            }
            const melonDS::Polygon* poly = g3.RenderPolygonRAM[i];
            sc.Polys[i] = *poly;
            // (as SoftRenderer3D::PrepareBands decides)
            if (!poly->Degenerate && (poly->IsShadowMask || poly->IsShadow || poly->YTop < 0))
                bandable = false;
            if (!poly->Degenerate)
            {
                const s32 first = std::max<s32>(poly->YTop, 0);
                s32 end = (poly->YBottom > poly->YTop) ? poly->YBottom : (poly->YBottom == poly->YTop) ? poly->YTop + 1 : poly->YTop;
                end = std::min<s32>(end, 192);
                anyLine |= end > first;
            }
            for (u32 k = 0; k < poly->NumVertices && k < 10; k++)
            {
                const melonDS::Vertex* v = poly->Vertices[k];
                const size_t at = (size_t)(v - vbase);
                u16 slot;
                if (v >= vbase && at < vcount)
                {
                    if (VStamp[at] != VGen)
                    {
                        VStamp[at] = VGen;
                        VMap[at] = (u16)sc.Verts.size();
                        sc.Verts.push_back(*v);
                    }
                    slot = VMap[at];
                }
                else
                {
                    slot = (u16)sc.Verts.size();
                    sc.Verts.push_back(*v);
                }
                sc.VIdx[i * 10 + k] = (u16)std::min<size_t>(slot, vcount - 1);
            }
        }
        LinkVertices(sc);
        const long long t1 = NowNs();
        FlatCopy(GPU, sc.Tex.get(), GPU.VRAMMap_Texture, 4, 0x20000, sc.TexZero,
                 [this](u32 a) { return GPU.ReadVRAM_Texture<u64>(a); });
        FlatCopy(GPU, sc.TexPal.get(), GPU.VRAMMap_TexPal, 8, 0x4000, sc.TexPalZero,
                 [this](u32 a) { return GPU.ReadVRAM_TexPal<u64>(a); });
        NsTakeTex += NowNs() - t1;
        PolysTaken += n;
        VertsTaken += sc.Verts.size();
        ScenesTaken++;
        sc.Bandable = bandable;
        sc.AnyLine = anyLine;
        // (captures were read in frames one after the other up to the last two frames: this one
        // most likely will be too; unless the other console sends this DS's captures. A capture
        // read now and then is drawn when it is read)
        const bool shared = Role == ShareTake && ShareLink::Get().Expect(FrameNo.load(std::memory_order_relaxed));
        if (Async && bandable && !shared && BandPool::Get().Workers() > 0 && ReadStreak >= 2 && CaptureFrames - LastFinishFrame <= 2)
        {
            SubmitJob(sc, false);
            ScenesAhead++;
        }
        NsTake += NowNs() - t0;
        return idx;
    }

    static void PrefetchPolygon(const melonDS::Polygon* p)
    {
        const char* c = (const char*)p;
        for (size_t o = 0; o < sizeof(melonDS::Polygon); o += 64)
            __builtin_prefetch(c + o);
    }

    void Unref(int idx)
    {
        if (idx >= 0 && Scenes[idx]->Refs > 0)
            Scenes[idx]->Refs--;
    }

    // the scene into the renderer that draws kept scenes, and drawn (once per scene)
    //
    // The shadow stencil runs on from one scene drawn here to the next (CarryStencil,
    // CarryPrev), in the order the scenes are drawn here, whoever draws them: a scene of bands
    // leaves the stencil as it was and ends with the previous polygon no shadow mask when it drew
    // a polygon's line; a scene with shadow polygons is drawn line by line from the stencil as
    // the scenes before left it.
    void DrawScene(Scene& sc)
    {
        if (RenderedScene == sc.Serial && RenderedLines)
            return;
        DumpScene(sc, CarryStencil, CarryPrev);
        if (Async && sc.Bandable)
        {
            const long long t0 = NowNs();
            if (sc.Job)
                JobsUsed++;
            else
            {
                SubmitJob(sc, true);
                JobsNow++;
            }
            BandPool::Get().Help(sc.Job);
            NsWait += NowNs() - t0;
            {
                const SceneJob& j = *sc.Job;
                JobStats[0] += j.TStart - j.TQueued;
                JobStats[1] += j.TDrawn - j.TStart;
                JobStats[2] += j.TDone - j.TDrawn;
                JobStats[3] += t0 - j.TQueued;      // from queued to needed
                JobStats[4] += NowNs() - t0 > 50000 ? 1 : 0;
                JobStats[5] += j.CpuDraw;
                JobCount++;
            }
            if (sc.OutReady)
            {
                if (sc.OutAny)
                    CarryPrev = false;
                CurOut = sc.Out.get();
                RenderedScene = sc.Serial;
                RenderedLines = true;
                ScenesDrawn++;
                return;
            }
        }
        memcpy(ResolveR3->Stencil(), CarryStencil, sizeof(CarryStencil));
        ResolveR3->PrevShadowMask() = CarryPrev;
        LoadScene(sc);
        ResolveR3->RenderSceneNow();
        memcpy(CarryStencil, ResolveR3->Stencil(), sizeof(CarryStencil));
        CarryPrev = ResolveR3->PrevShadowMask();
        CurOut = nullptr;
        RenderedScene = sc.Serial;
        RenderedLines = true;
        ScenesDrawn++;
        ScenesInLines++;
    }

    void SubmitJob(Scene& sc, bool urgent)
    {
        if (!sc.Out)
            sc.Out = std::make_unique<u32[]>(256 * 192);
        auto job = std::make_shared<SceneJob>();
        job->Sc = &sc;
        job->Owner = &Jobs;
        sc.Job = job;
        sc.OutReady = false;
        sc.Busy.store(true, std::memory_order_release);
        BandPool::Get().Submit(job, urgent);
    }

public:
    // the scene into the GPU3D the renderer for kept scenes draws from
    void LoadScene(Scene& sc) { LoadSceneInto(sc, *ResolveG3, *ResolveR3); }
    melonDS::SoftRenderer3D& Resolver() { return *ResolveR3; }

private:

    // ---- records ----

    int Alloc()
    {
        int idx = -1;
        for (int i = 0; i < (int)Pool.size(); i++)
            if (!Pool[i]->InUse)
            {
                idx = i;
                break;
            }
        if (idx < 0 && (int)Pool.size() < kMaxPending)
        {
            Pool.push_back(std::make_unique<Pending>());
            idx = (int)Pool.size() - 1;
        }
        if (idx < 0)
        {
            // (all records wait: the oldest closed one is finished; which one depends only on
            // the emulation, and finishing early gives the same bytes)
            for (int i = 0; i < (int)Pool.size() && idx < 0; i++)
                if (!Pool[i]->Open)
                {
                    Finish(i, Why_Full);
                    if (!Pool[i]->InUse)
                        idx = i;
                }
        }
        Pending& p = *Pool[idx];
        p.InUse = true;
        p.N = p.Owned = 0;
        p.SceneIdx = -1;
        p.Open = false;
        return idx;
    }

    void Free(int idx)
    {
        Pending& p = *Pool[idx];
        if (!p.InUse)
            return;
        Unref(p.SceneIdx);
        p.SceneIdx = -1;
        p.InUse = false;
        p.N = 0;
    }

    // ---- sharing the GPU with the Vulkan renderer ----

    // The Vulkan renderer of the shown DS draws from a copy of the display state of its own
    // and takes VRAM changes from GPU::VRAMWritten; the GPU's dirty marks and tracking sets
    // (VRAMTrackingSet::DeriveState) are this path's alone. What this path writes into VRAM
    // is marked in both, so the Vulkan renderer's copy follows it.
    void MarkWritten(u32 bank, u32 granule)
    {
        GPU.VRAMDirty[bank][granule] = true;
        GPU.VRAMWritten[bank][granule] = true;
    }

    u32 Cnts[8] = {};
    int CntsSeen = 0;
    bool Async = false;
    BandOwner Jobs;     // the renderers of this DS's band jobs
    u8 CarryStencil[512];
    bool CarryPrev = false;
    const u32* CurOut = nullptr;    // the lines of the scene drawn last, when a job drew it
    bool RenderedLines = false;     // the lines of RenderedScene are at hand (not taken from the other console)
    u64 LastFinishFrame = 0;
    int ReadStreak = 0;
    bool Eager = false;
    bool Capturing = false;
    bool SpritesZero = false;
    int Cur = -1;           // the record of the frame being drawn
    int NextScene = -1;     // the next frame's scene, kept at line 215
    std::vector<std::unique_ptr<Pending>> Pool;
    std::vector<std::unique_ptr<Scene>> Scenes;
    u64 SceneSerial = 0, RenderedScene = 0;
    Piece Own[4][kPieces];
    int OwnedPieces[4] = {0, 0, 0, 0};
    u32 MapsSeen = ~0u, Mapped2D = 0, MappedTex = 0;
    std::vector<u32> VStamp;
    std::vector<u16> VMap;
    u32 VGen = 0;
    std::unique_ptr<melonDS::GPU3D> ResolveG3;
    std::unique_ptr<melonDS::SoftRenderer3D> ResolveR3;
    u32 ZeroLine[256];

public:
    u64 CaptureFrames = 0, LinesKept = 0, LinesNow = 0, ScenesTaken = 0, ScenesDrawn = 0;
    u64 ScenesAhead = 0, JobsUsed = 0, JobsNow = 0, ScenesInLines = 0;
    long long NsWait = 0, NsShareWait = 0;
    u64 SharedSent = 0, SharedTaken = 0, SharedLate = 0, SharedOdd = 0;
    long long JobStats[6] = {};
    u64 JobCount = 0;
    u64 Finished[Why_Count] {};
    long long Ns2D = 0, NsObj = 0, NsTake = 0, NsTakeTex = 0, NsFinish = 0;
    u64 PolysTaken = 0, VertsTaken = 0;
};

// ---- the renderer of a DS in a session ----

class SessionRenderer : public melonDS::Renderer
{
public:
    SessionRenderer(NDS& nds, std::unique_ptr<melonDS::Renderer> shown)
        : Renderer(nds.GPU), Shown(std::move(shown)), Cap(std::make_unique<CaptureShadow>(nds))
    {
        Black.assign(256 * 192, 0xFF000000);
    }

    bool Init() override { return Shown ? Shown->Init() : true; }
    void Reset() override
    {
        if (Shown)
            Shown->Reset();
        Cap->Reset();
        Cap->Drop();
    }
    void Stop() override
    {
        if (Shown)
            Shown->Stop();
    }
    void PreSavestate() override
    {
        Cap->ResolveAll(Why_State);
        if (Shown)
            Shown->PreSavestate();
    }
    void PostSavestate() override
    {
        Cap->Drop();
        if (Shown)
            Shown->PostSavestate();
    }
    void SetRenderSettings(melonDS::RendererSettings& s) override
    {
        if (Shown)
            Shown->SetRenderSettings(s);
    }
    void DrawScanline(u32 line) override
    {
        if (Shown)
            Shown->DrawScanline(line);
        Cap->Line(line);
    }
    void DrawSprites(u32 line) override
    {
        if (Shown)
            Shown->DrawSprites(line);
        Cap->Sprites(line);
    }
    void Start3DRendering() override
    {
        if (Shown)
            Shown->Start3DRendering();
        Cap->Start3D();
    }
    void Finish3DRendering() override
    {
        if (Shown)
            Shown->Finish3DRendering();
    }
    void Restart3DRendering() override
    {
        if (Shown)
            Shown->Restart3DRendering();
    }
    void VBlank() override
    {
        if (Shown)
            Shown->VBlank();
        Cap->FrameEnd();
    }
    void VBlankEnd() override
    {
        if (Shown)
            Shown->VBlankEnd();
    }
    void PolygonsFinal(melonDS::Polygon* bank, u32 num, u32 dispcnt) override
    {
        if (Shown)
            Shown->PolygonsFinal(bank, num, dispcnt);
    }
    void AllocCapture(u32 bank, u32 start, u32 len) override
    {
        if (Shown)
            Shown->AllocCapture(bank, start, len);
    }
    // the bytes come from the software capture; the Vulkan renderer's copy is for the picture
    void SyncVRAMCapture(u32 bank, u32 start, u32 len, bool) override { Cap->Resolve(bank, start, len); }
    bool HoldVRAMCapture(u32, u32, u32) override { return false; }
    bool GetFramebuffers(void** top, void** bottom) override
    {
        if (Shown)
            return Shown->GetFramebuffers(top, bottom);
        *top = Black.data();
        *bottom = Black.data();
        return true;
    }
    void SwapBuffers() override
    {
        if (Shown)
            Shown->SwapBuffers();
    }
    void FrameReturned() override
    {
        if (Shown)
            Shown->FrameReturned();
    }
    bool NeedsShaderCompile() override { return Shown && Shown->NeedsShaderCompile(); }
    void ShaderCompileStep(int& current, int& count) override
    {
        if (Shown)
            Shown->ShaderCompileStep(current, count);
    }

    std::unique_ptr<melonDS::Renderer> Shown;
    std::unique_ptr<CaptureShadow> Cap;
    std::vector<u32> Black;
};

// ---- the step-1 path: melonDS's software renderer on the frames with a capture ----

class EagerRenderer : public melonDS::SoftRenderer
{
public:
    explicit EagerRenderer(NDS& nds) : SoftRenderer(nds)
    {
        melonDS::RendererSettings s {};
        s.ScaleFactor = 1;
        s.Threaded = false;
        SoftRenderer::SetRenderSettings(s);
    }
    void SetRenderSettings(melonDS::RendererSettings&) override {}
    void DrawScanline(u32 line) override
    {
        if (line == 0)
            StartFrame();
        if (Capturing)
            SoftRenderer::DrawScanline(line);
    }
    void DrawSprites(u32 line) override
    {
        if (line == 0)
        {
            SpritesZero = (GPU.CaptureCnt & (1u << 31)) != 0;
            if (SpritesZero)
                SoftRenderer::DrawSprites(0);
            return;
        }
        if (Capturing)
            SoftRenderer::DrawSprites(line);
    }
    void Start3DRendering() override
    {
        PrevSceneDrawn = SceneDrawn;
        SceneDrawn = false;
        if (GPU.CaptureCnt & (1u << 31))
            Draw3D();
    }
    void Finish3DRendering() override {}
    void Restart3DRendering() override
    {
        SceneDrawn = false;
        PrevSceneDrawn = false;
    }
    u64 CaptureFrames = 0, Scenes3D = 0;

private:
    void StartFrame()
    {
        Capturing = GPU.CaptureEnable;
        if (!Capturing)
            return;
        CaptureFrames++;
        if (!SpritesZero)
            SoftRenderer::DrawSprites(0);
        if (!SceneDrawn && Needs3D())
            Draw3D();
    }
    bool Needs3D() const
    {
        const u32 cnt = GPU.CaptureCnt;
        if (((cnt >> 29) & 0x3) == 1)
            return false;
        if (cnt & (1u << 24))
            return true;
        return (GPU.GPU2D_A.DispCnt & (1u << 3)) != 0;
    }
    void Draw3D()
    {
        if (!PrevSceneDrawn)
            GPU.GPU3D.RenderFrameIdentical = false;
        Rend3D->RenderFrame();
        Rend3D->FinishRendering();
        SceneDrawn = true;
        Scenes3D++;
    }
    bool Capturing = false;
    bool SpritesZero = false;
    bool SceneDrawn = false;
    bool PrevSceneDrawn = false;
};

} // namespace

// MELONDS_DUALCAP_BENCH (above): the scenes drawn as a kept scene is drawn, timed, then the
// program ends
void RunBench(CaptureShadow& cap, const char* spec)
{
    int reps = 1;
    const char* files = strchr(spec, ':');
    sscanf(spec, "%d", &reps);
    files = files ? files + 1 : "";
    std::string list(files);
    melonDS::SoftRenderer3D& r3 = cap.Resolver();
    std::vector<u32> ref(melonDS::SoftRenderer3D::kBufferWords);
    const int kHalf = melonDS::SoftRenderer3D::kBufferWords / 2;
    std::vector<u32> refZ(kHalf), refA(kHalf);
    // (MELONDS_DUALCAP_BENCHT=<n>: bands on 1..n threads only, the line-by-line drawing once)
    const int maxThreads = std::clamp(getenv("MELONDS_DUALCAP_BENCHT") ? atoi(getenv("MELONDS_DUALCAP_BENCHT")) : 4, 1, 4);
    std::unique_ptr<melonDS::SoftRenderer3D::BandWork> works[4];
    for (auto& w : works)
        w = std::make_unique<melonDS::SoftRenderer3D::BandWork>();
    size_t at = 0;
    int bad = 0;
    double total = 0;
    int scenes = 0;
    while (at < list.size())
    {
        size_t end = list.find(',', at);
        if (end == std::string::npos)
            end = list.size();
        const std::string path = list.substr(at, end - at);
        at = end + 1;
        Scene sc;
        u8 stencil[512];
        bool prev = false;
        if (!ReadScene(path.c_str(), sc, stencil, prev))
        {
            fprintf(stderr, "dualcapture bench: cannot read %s\n", path.c_str());
            bad++;
            continue;
        }
        cap.LoadScene(sc);
        const int plainReps = maxThreads < 4 ? 1 : reps;
        long long best = 1ll << 62, sum = 0;
        for (int i = 0; i < plainReps; i++)
        {
            memcpy(r3.Stencil(), stencil, 512);
            r3.PrevShadowMask() = prev;
            const long long t0 = NowNs();
            r3.RenderSceneNow();
            const long long dt = NowNs() - t0;
            sum += dt;
            best = std::min(best, dt);
        }
        memcpy(ref.data(), r3.Buffer(0), ref.size() * 4);
        const bool prevAfter = r3.PrevShadowMask();
        // the same scene in bands: on this thread, then on 2..4 threads; layer 0 (what a
        // capture reads) compared with the line-by-line drawing, layer 1 left with junk first
        auto layer0Same = [&]() {
            for (int b = 0; b < 3; b++)
                if (memcmp(r3.Buffer(b), b == 0 ? ref.data() : b == 1 ? refZ.data() : refA.data(), kHalf * 4) != 0)
                    return false;
            return true;
        };
        memcpy(refZ.data(), r3.Buffer(1), kHalf * 4);
        memcpy(refA.data(), r3.Buffer(2), kHalf * 4);
        std::string bandsNote;
        for (int threads = 1; threads <= maxThreads; threads++)
        {
            long long bbest = 1ll << 62, bPrep = 0, bDraw = 0, tDrawEnd = 0;
            bool same = true, banded = true;
            for (int i = 0; i < reps; i++)
            {
                for (int b = 0; b < 3; b++)
                    memset((void*)(r3.Buffer(b) + kHalf), 0x5A + i, kHalf * 4);
                memcpy(r3.Stencil(), stencil, 512);
                r3.PrevShadowMask() = prev;
                const long long t0 = NowNs();
                if (!r3.PrepareBands())
                {
                    banded = false;
                    break;
                }
                const long long tPrep = NowNs() - t0;
                std::atomic<int> next {0}, drawn {0}, finished {0};
                const int nb = 12;
                auto work = [&](melonDS::SoftRenderer3D::BandWork& w) {
                    for (int b; (b = next.fetch_add(1)) < nb;)
                    {
                        r3.DrawBand(w, b * 16, b * 16 + 16);
                        drawn.fetch_add(1);
                    }
                    while (drawn.load() < nb)
                        ;
                    if (&w == works[0].get())
                        tDrawEnd = NowNs();
                    for (int b; (b = finished.fetch_add(1)) < nb;)
                        r3.FinishBand(b * 16, b * 16 + 16);
                };
                std::vector<std::thread> pool;
                for (int t = 1; t < threads; t++)
                    pool.emplace_back([&, t] { work(*works[t]); });
                work(*works[0]);
                for (auto& th : pool)
                    th.join();
                const long long dt = NowNs() - t0;
                if (dt < bbest)
                {
                    bPrep = tPrep;
                    bDraw = tDrawEnd - t0 - tPrep;
                }
                bbest = std::min(bbest, dt);
                same &= layer0Same();
                same &= r3.PrevShadowMask() == prevAfter;
            }
            char note[160];
            if (!banded)
                snprintf(note, sizeof(note), " | bands: not for this scene");
            else
                snprintf(note, sizeof(note), " | %d thread%s %.2f ms (set up %.2f, lines %.2f) %s", threads, threads > 1 ? "s" : "", bbest / 1e6,
                         bPrep / 1e6, bDraw / 1e6, same ? "same" : "DIFFERS");
            bandsNote += note;
            bad += banded && !same;
            if (!banded)
                break;
        }
        u32 shadow = 0, masks = 0;
        for (const auto& p : sc.Polys)
        {
            shadow += p.IsShadow;
            masks += p.IsShadowMask;
        }
        u64 h = 1469598103934665603ull;
        for (int y = 0; y < 192; y++)
            for (int x = 0; x < 256; x++)
                h = (h ^ r3.SceneLine(y)[x]) * 1099511628211ull;
        fprintf(stderr, "dualcapture bench: %s: %zu polygons (%u shadow, %u masks), dispcnt %04x: plain %.2f ms best, %.2f avg, out %016llx%s\n",
                path.c_str(), sc.Polys.size(), shadow, masks, sc.DispCnt, best / 1e6, sum / 1e6 / plainReps, (unsigned long long)h, bandsNote.c_str());
        total += sum / 1e6 / plainReps;
        scenes++;
    }
    fprintf(stderr, "dualcapture bench: %d scenes, %.2f ms a scene on average, %d unreadable\n", scenes,
            scenes ? total / scenes : 0.0, bad);
    fflush(stderr);
    _exit(bad ? 1 : 0);
}

std::unique_ptr<melonDS::Renderer> Make(NDS& nds, std::unique_ptr<melonDS::Renderer> shown)
{
    auto r = std::make_unique<SessionRenderer>(nds, std::move(shown));
    if (const char* b = getenv("MELONDS_DUALCAP_BENCH"); b && *b)
        RunBench(*r->Cap, b);
    return r;
}

void SetFrame(melonDS::Renderer& r, int frame)
{
    if (auto* s = dynamic_cast<SessionRenderer*>(&r))
        s->Cap->FrameNo.store(frame, std::memory_order_relaxed);
}

void StartShare(melonDS::Renderer& shown, melonDS::Renderer& hidden, bool realTime)
{
    auto* a = dynamic_cast<SessionRenderer*>(&shown);
    auto* b = dynamic_cast<SessionRenderer*>(&hidden);
    if (!a || !b)
        return;
    a->Cap->Role = CaptureShadow::ShareSend;
    b->Cap->Role = CaptureShadow::ShareTake;
    ShareLink::Get().Start(&a->Cap->FrameNo, realTime);
}

void StopShare()
{
    ShareLink::Get().Stop();
}

void StartOver()
{
    ShareLink::Get().Stop();
    BandPool::Get().Stop();
}

u64 ScenesNeeded(melonDS::Renderer& r)
{
    auto* s = dynamic_cast<SessionRenderer*>(&r);
    return s ? s->Cap->ScenesNeeded : 0;
}

melonDS::Renderer* Shown(melonDS::Renderer& r)
{
    auto* s = dynamic_cast<SessionRenderer*>(&r);
    return s ? s->Shown.get() : nullptr;
}

std::unique_ptr<melonDS::Renderer> MakeEager(NDS& nds)
{
    return std::make_unique<EagerRenderer>(nds);
}

void PrintCounts(melonDS::Renderer& r, const char* who)
{
    if (auto* s = dynamic_cast<SessionRenderer*>(&r))
        s->Cap->PrintCounts(who);
    else if (auto* e = dynamic_cast<EagerRenderer*>(&r))
        fprintf(stderr, "dualcapture %s: eager software path, %llu frames with a capture, %llu 3D scenes\n", who,
                (unsigned long long)e->CaptureFrames, (unsigned long long)e->Scenes3D);
}

}
}
