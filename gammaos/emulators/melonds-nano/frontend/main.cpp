/*
    Copyright 2016-2026 melonDS team, GammaOS

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

// melonds-nano: melonDS with the Vulkan renderer, presenting both DS screens
// straight to the two panels through DRM/KMS.
//
// Frame loop (one emulated frame per panel refresh):
//   pick the vblank the frame will be shown on, start emulating as late as
//   the measured work allows (input sampled right before RunFrame), have the
//   renderer compose the frame straight into a free scanout image at VBlank
//   (or copy its output there when that is not possible, see VkPresent.h),
//   submit, and hand the frame
//   with its render fence to the flip thread, which commits both panels in
//   one atomic commit. The work estimate is the recent maximum of the time
//   from the start of a frame to its render fence, so the start time tracks
//   the game's load and a frame is shown on the first vblank it can make.
//
// --stats columns, per presented frame (avg/max over the window, ms):
//   emu    RunFrame on the emulation thread (FrameStart -> EmuDone)
//   queue  EmuDone -> the frame's last vkQueueSubmit2 returned on the render
//          worker: recording the frame's commands still queued for the worker
//          plus the present copy (none when composing directly). The
//          emulation thread does not wait for
//          this, it runs the next frame meanwhile
//   gpu    that submission -> render fence signalled: GPU execution of what
//          was still outstanding, including any earlier frame queued ahead
//   work   FrameStart -> render fence = emu + queue + gpu (pacing estimate)
// Before the present moved to the render worker the emulation thread blocked
// until the worker drained and took the submit time after that, so gpu
// covered the same span (last submit -> fence) and emu + queue matches the
// old emu + the old blocked drain. Compare old and new runs on gpu and work.
// The columns mean the same with the fused output pass on or off
// (MELONDS_VK_FUSED=0) and with direct composition on or off
// (MELONDS_VK_DIRECT=0), so those runs compare on every column.
//
// Uncapped (MELONDS_NANO_UNCAPPED=1, a throughput measurement): frames run back
// to back with no vblank pacing and no audio (the samples are dropped). A frame
// goes to the panels only when nothing is on its way there (the newest frame
// wins, frames are never queued for a vblank); the others are rendered in full
// and not shown. The emulation thread runs at most two frames ahead of the GPU,
// so the rate counts finished GPU frames too. --stats then reports per second:
//   fps      emulated frames
//   shown    frames that reached the panels
//   emu      input sample -> RunFrame returned
//   gpuwait  the wait for the GPU to finish the frame two back (GPU bound when
//            it is a large part of the frame)
// The normal mode is untouched by it.
//
// Fast forward (R2, see FastForwardState in main()): the frames run at the
// Fast Forward Speed (or flat out), each vblank shows the last frame that could
// be done for it, the frames between compose nothing, the sound plays in pieces
// at its own pitch (AudioOut::SetFastForward()), the emulator leaves room for
// the threads that bring the keys in (FastForwardSched.h) and an amber
// ">>" sits at the top left; the emulation is the same as at full speed.
//
// Buttons and shortcuts go through the button mapping (InputMap.h, Controls > Button
// Mapping and Hotkeys in the menu). Unbound, the DS buttons sit on the controls of
// the same name, R2 toggles the fast forward, L2 swaps the screens, L1 + R1 + Select
// saves a state and Select + Start + L1 steps the overlay. The lid closing closes
// the emulated DS's lid before the console sleeps (PowerSleep.h).
//
// usage: melonds-nano <rom.nds | .zip | .7z> [--scale N] [--frames N | --seconds N] [--stats]
//                     [--slots N] [--lead-us N] [--guard-us N] [--audio-ms N]
//                     [--no-audio] [--no-rt] [--free-run] [--swap-screens]
//                     [--allow-smart] [--modifier 0xM] [--screen-shader file.spv]
//                     [--frame-log] [--validation] [--verbose]
//                     [--user-layout | --user-folder DIR]
//        melonds-nano --session      (the service: the game the home asked for)
//
// Settings: persist.gammaos.melonds_nano.* and the per-game override file (Settings.h)
// set the 3D scale, the screen swap, the audio latency, the overlay and the rest when
// the command line or a MELONDS_* switch does not; folders and the session in
// UserDirs.h and Session.h; games in .zip and .7z archives in UnpackScreen.h and
// RomArchive.h.

#include <dirent.h>
#include <dlfcn.h>
#include <ctype.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <android/log.h>

#include <algorithm>
#include <climits>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <array>
#include <vector>

#include "SmoothScan.h"
#include "SmoothAudit.h"

// (tests: the emulated frame, for the renderer's log lines; GPU3D_Vulkan.cpp)
namespace melonDS { extern std::atomic<long> gSmoothLogFrame; }
using melonDS::gSmoothLogFrame;
#include "NDS.h"
#include "DSi.h"
#include "NDSCart.h"
#include "Args.h"
#include "GPU.h"
#include "GPU_Vulkan.h"
#include "Platform.h"
#include "SPU.h"
#include "Savestate.h"

#include "Audio.h"
#include "AutoResume.h"
#include "Cheats.h"
#include "DrmScanout.h"
#include "FastForwardSched.h"
#include "GpuDriver.h"
#include "IngameMenu.h"
#include "Netplay.h"
#include "DualDs.h"
#include "DualCapture.h"
#include "DualNet.h"
#include "DualStart.h"
#include "NetLink.h"
#include "RaUi.h"
#include "WirelessIdentity.h"
#include "Input.h"
#include "BiosScreen.h"
#include "DsiMode.h"
#include "NanoProps.h"
#include "PerfOverlay.h"
#include "LicenseBadge.h"
#include "VolumeHud.h"
#include "PowerSleep.h"
#include "GpuBusHold.h"
#include "MicIn.h"
#include "MenuGfx.h"
#include "RaClient.h"
#include "ScaleFit.h"
#include "MenuTest.h"
#include "Session.h"
#include "ScreenFx.h"
#include "ScreenFxTile.h"
#include "Settings.h"
#include "StateSlots.h"
#include "ResumeRomCopy.h"
#include "RomArchive.h"
#include "UnpackScreen.h"
#include "UserDirs.h"
#include "VkPresent.h"
#include "frontend.h"

// how a game resumed at boot ran until Android had started (nano_boot_window.h): its one
// line goes to the log, a session has no console
#define NANO_BOOT_WINDOW_LOG(text) (fprintf(stderr, "%s\n", text), __android_log_write(ANDROID_LOG_INFO, "melonds-nano", text))
#include "nano_boot_window.h"

using namespace melonDS;
using MelonNano::NowUs;

namespace
{

std::atomic<bool> StopRequested {false};
// why the frame loop stopped: a signal (SIGTERM from a shutdown or init, SIGINT, SIGHUP)
// or the emulated console itself (the DS powered off, a bad exception region): the
// autosave is written for a signal only, never over a console that stopped on its own
std::atomic<int> StopSignal {0};
std::atomic<bool> ConsoleStopped {false};
bool VerboseLog = false;

// SCHED_FIFO levels, as drastic-nano: the emulation thread and the render
// worker that feeds its commands to the GPU at 80 (equal levels never
// preempt each other; they run on different cores), the frame hand over
// (the VkPresent waiter, when the sync file export is unavailable) and the
// flip thread at 81 with the input reader, so a frame that is done reaches
// the display engine even with every core busy at 80, audio at 82
constexpr int kPrioEmu = 80;
constexpr int kPrioHandOver = 81;

void SetFifo(const char* name, int prio)
{
    sched_param sp {};
    sp.sched_priority = prio;
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0)
        fprintf(stderr, "%s: SCHED_FIFO %d denied: %s\n", name, prio, strerror(errno));
}

// the renderer's own threads (the render worker) at the emulator's level
void RendererThreadRt(const char* name)
{
    SetFifo(name, kPrioEmu);
}

// The sound of a frame on its way out: blip's band-limited steps, the
// resampling to the stream rate and AudioOut::Feed (stretch, ring, drift
// control) run here instead of on the emulation thread, which only queues the
// final sample steps (SPU::SetDeferredOutput). One wake per frame, posted right
// after RunFrame with the queue position at the frame's end, so every Feed
// gets exactly the samples it got on the emulation thread, in the same order
// with the same skew, no later than before (the emulation thread used to feed
// after the hand over). Frame ends wait in a list and are applied one frame at
// a time, so a late wake never runs several frames into the output ring before
// a Feed (that ring only holds about two frames and would drop the overflow).
// MELONDS_AUDIO_THREAD=0 keeps it all on the emulation thread.
// SetSink(true) (a fast forward with its sound off, MELONDS_NANO_FF_SOUND=0,
// the stream paused): each frame's samples are still made, so the output picks
// up where it was, and dropped instead of fed.
class AudioFeeder
{
public:
    ~AudioFeeder() { Stop(); }

    void Start(melonDS::NDS& nds, MelonNano::AudioOut& out, int prio)
    {
        Nds = &nds;
        Out = &out;
        nds.SPU.SetDeferredOutput(true);
        T = std::thread([this, prio]()
        {
            pthread_setname_np(pthread_self(), "mn-audiofeed");
            if (prio > 0)
                SetFifo("audio feed", prio);
            std::unique_lock<std::mutex> lk(M);
            for (;;)
            {
                Cv.wait(lk, [this]() { return !Marks.empty() || Quit; });
                if (Marks.empty() && Quit)
                    break;
                const uint32_t mark = Marks.front();
                Marks.pop_front();
                Feeding = true;
                lk.unlock();
                {
                    std::lock_guard<std::mutex> work(Nds->SPU.OutputWork);
                    Nds->SPU.ProcessDeferredOutput(mark);
                    if (Sink.load(std::memory_order_relaxed))
                        Nds->SPU.DrainOutput();
                    else
                        Out->Feed(*Nds);
                }
                lk.lock();
                Feeding = false;
                // (only a Drain() waits for this; nobody is woken otherwise)
                if (Draining && Marks.empty())
                    Idle.notify_all();
            }
        });
    }

    // the game stops: every frame posted so far has gone out to the stream
    void Drain()
    {
        if (!T.joinable())
            return;
        std::unique_lock<std::mutex> lk(M);
        Draining = true;
        Idle.wait(lk, [this]() { return Marks.empty() && !Feeding; });
        Draining = false;
    }

    bool Running() const { return T.joinable(); }
    // (set between Drain() and the next Post(), see the top)
    void SetSink(bool on) { Sink.store(on, std::memory_order_relaxed); }

    // emulation thread, after RunFrame: the frame's samples go out
    void Post()
    {
        const uint32_t mark = Nds->SPU.HandDeferredMark();
        {
            std::lock_guard<std::mutex> lk(M);
            Marks.push_back(mark);
        }
        Cv.notify_one();
    }

    void Stop()
    {
        if (!T.joinable())
            return;
        {
            std::lock_guard<std::mutex> lk(M);
            Quit = true;
        }
        Cv.notify_one();
        T.join();
        Nds->SPU.SetDeferredOutput(false);
    }

private:
    melonDS::NDS* Nds = nullptr;
    MelonNano::AudioOut* Out = nullptr;
    std::thread T;
    std::mutex M;
    std::condition_variable Cv, Idle;
    std::deque<uint32_t> Marks;    // frame ends not applied yet, oldest first
    std::atomic<bool> Sink {false};
    bool Quit = false;
    bool Feeding = false, Draining = false;
};

// Opt-in thread placement (MELONDS_NANO_CORES), e.g. "mn-emu=3,*=0-2": each rule is
// <thread name>=<cpu list>, "*" covers every thread no other rule names (Mali and
// AAudio threads included). Off when unset. Driver threads start lazily, and threads
// inherit the mask of the thread that creates them, so this runs at start and again
// once the frame loop is going.
struct CoreRule
{
    std::string Name;
    cpu_set_t Set;
};

bool ParseCpuList(const char* s, size_t len, cpu_set_t& set)
{
    CPU_ZERO(&set);
    const int ncpu = (int)sysconf(_SC_NPROCESSORS_CONF);
    std::string str(s, len);
    size_t i = 0;
    bool any = false;
    while (i < str.size())
    {
        char* end;
        const long a = strtol(str.c_str() + i, &end, 10);
        if (end == str.c_str() + i)
            return false;
        long b = a;
        i = end - str.c_str();
        if (i < str.size() && str[i] == '-')
        {
            const char* q = str.c_str() + i + 1;
            b = strtol(q, &end, 10);
            if (end == q)
                return false;
            i = end - str.c_str();
        }
        if (a < 0 || b < a || b >= ncpu)
            return false;
        for (long c = a; c <= b; c++)
            CPU_SET((int)c, &set);
        any = true;
        if (i < str.size())
        {
            if (str[i] != ':')
                return false;
            i++;
        }
    }
    return any;
}

std::vector<CoreRule> ParseCores(const char* spec)
{
    std::vector<CoreRule> rules;
    if (!spec || !*spec)
        return rules;
    const char* p = spec;
    while (*p)
    {
        const char* comma = strchr(p, ',');
        const size_t len = comma ? (size_t)(comma - p) : strlen(p);
        const char* eq = (const char*)memchr(p, '=', len);
        CoreRule r;
        if (!eq || eq == p || !ParseCpuList(eq + 1, len - (eq + 1 - p), r.Set))
        {
            fprintf(stderr, "cores: bad rule '%.*s' in MELONDS_NANO_CORES (want name=cpus, cpus like 3 or 0-2 or 0:2), placement off\n",
                    (int)len, p);
            return {};
        }
        r.Name.assign(p, eq - p);
        rules.push_back(r);
        p += len;
        if (*p == ',')
            p++;
    }
    return rules;
}

void ApplyCores(const std::vector<CoreRule>& rules, bool print)
{
    if (rules.empty())
        return;
    const CoreRule* other = nullptr;
    for (const CoreRule& r : rules)
        if (r.Name == "*")
            other = &r;
    DIR* d = opendir("/proc/self/task");
    if (!d)
        return;
    while (dirent* e = readdir(d))
    {
        const int tid = atoi(e->d_name);
        if (tid <= 0)
            continue;
        char path[64], name[32] = {};
        snprintf(path, sizeof(path), "/proc/self/task/%d/comm", tid);
        FILE* f = fopen(path, "r");
        if (!f)
            continue;
        if (!fgets(name, sizeof(name), f))
            name[0] = 0;
        fclose(f);
        name[strcspn(name, "\n")] = 0;
        const CoreRule* hit = other;
        for (const CoreRule& r : rules)
            if (r.Name == name)
                hit = &r;
        if (!hit)
            continue;
        if (sched_setaffinity(tid, sizeof(cpu_set_t), &hit->Set) != 0)
            fprintf(stderr, "cores: %d %s: %s\n", tid, name, strerror(errno));
        else if (print)
        {
            char cpus[64] = {};
            size_t n = 0;
            for (int c = 0; c < CPU_SETSIZE && n + 4 < sizeof(cpus); c++)
                if (CPU_ISSET(c, &hit->Set))
                    n += snprintf(cpus + n, sizeof(cpus) - n, n ? ",%d" : "%d", c);
            fprintf(stderr, "cores: %6d %-16s -> cpu %s\n", tid, name, cpus);
        }
    }
    closedir(d);
}

// The CPU that takes the GPU's interrupts (most of them, from /proc/interrupts),
// or -1 when they are spread or the table is unreadable. The emulation thread
// ran about 7% slower there (Pokemon White 2, RG DS Plus: 8.5 ms to VBlank on
// CPU 0, 7.95 on CPUs 1-3, where the GPU's interrupts are not handled).
int GpuIrqCpu()
{
    FILE* f = fopen("/proc/interrupts", "r");
    if (!f)
        return -1;
    char line[512];
    int ncpu = 0;
    if (fgets(line, sizeof(line), f))
        for (const char* p = line; (p = strstr(p, "CPU")); p += 3)
            ncpu++;
    std::vector<unsigned long long> count(ncpu, 0);
    while (ncpu > 1 && fgets(line, sizeof(line), f))
    {
        // (Mali: "<addr>.gpu" / "mali"; Adreno: "kgsl_3d0_irq")
        if (!strstr(line, ".gpu") && !strstr(line, "mali") && !strstr(line, "kgsl"))
            continue;
        char* p = strchr(line, ':');
        if (!p)
            continue;
        p++;
        for (int c = 0; c < ncpu; c++)
            count[c] += strtoull(p, &p, 10);
    }
    fclose(f);
    unsigned long long total = 0;
    int best = -1;
    for (int c = 0; c < ncpu; c++)
    {
        total += count[c];
        if (best < 0 || count[c] > count[best])
            best = c;
    }
    return (best >= 0 && total > 0 && count[best] * 4 >= total * 3) ? best : -1;
}

// The CPUs of the highest capacity when the cores are not alike (the kernel's
// cpu_capacity: 572 for the Duo Lite's Kryo 260 Silver cores 0-3, 1024 for its Gold
// cores 4-7), nothing when every core reports the same or none reports at all.
std::vector<int> FastCpus()
{
    const int ncpu = (int)sysconf(_SC_NPROCESSORS_CONF);
    std::vector<long> cap(ncpu, -1);
    long lo = LONG_MAX, hi = -1;
    for (int c = 0; c < ncpu; c++)
    {
        char path[80];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", c);
        FILE* f = fopen(path, "r");
        if (!f)
            return {};
        if (fscanf(f, "%ld", &cap[c]) != 1)
            cap[c] = -1;
        fclose(f);
        if (cap[c] < 0)
            return {};
        lo = std::min(lo, cap[c]);
        hi = std::max(hi, cap[c]);
    }
    std::vector<int> fast;
    if (hi > lo)
        for (int c = 0; c < ncpu; c++)
            if (cap[c] == hi)
                fast.push_back(c);
    return fast;
}

// The Mali driver hands every vkQueueSubmit2 to the GPU from its own thread
// (mali-cmar-backe, SCHED_OTHER as the driver creates it). With the emulator,
// the render worker and the flip thread real time, that thread waits whenever
// they hold the core it woke on: a submission then reached the GPU up to 7 ms
// late and the frame missed its vblank. At the lowest real time level it runs
// ahead of every normal thread but still behind ours, so it never takes a core
// from the emulator. The driver starts it lazily: called again later in the run.
// Returns how many threads were raised.
int RaiseDriverThreads(int prio)
{
    if (prio <= 0)
        return 0;
    DIR* d = opendir("/proc/self/task");
    if (!d)
        return 0;
    int raised = 0;
    while (dirent* e = readdir(d))
    {
        const int tid = atoi(e->d_name);
        if (tid <= 0)
            continue;
        char path[64], name[32] = {};
        snprintf(path, sizeof(path), "/proc/self/task/%d/comm", tid);
        FILE* f = fopen(path, "r");
        if (!f)
            continue;
        if (!fgets(name, sizeof(name), f))
            name[0] = 0;
        fclose(f);
        if (strncmp(name, "mali-cmar", 9) != 0 || sched_getscheduler(tid) != SCHED_OTHER)
            continue;
        sched_param sp {};
        sp.sched_priority = prio;
        if (sched_setscheduler(tid, SCHED_FIFO, &sp) != 0)
            fprintf(stderr, "driver: thread %d SCHED_FIFO %d denied: %s\n", tid, prio, strerror(errno));
        else
            raised++;
    }
    closedir(d);
    return raised;
}

// The kernel side of the Mali driver finishes every GPU job on a workqueue
// (unbound, high priority): when a job completes, a kworker of that pool
// resolves the atoms that waited for it and writes the next one to its slot.
// Every pass is a vertex job and a fragment job that waits for it, so each pass
// makes that round trip through a kworker. Those kworkers are normal threads:
// woken from the GPU interrupt they land on a core where the emulator or the
// render worker runs real time and sit there until the next balance tick (4 ms
// at HZ 250) or until that thread sleeps, with the GPU idle the whole time. In
// frame logs one pass of an otherwise normal frame took 2.5-4 ms instead of
// 0.3-1 ms, and every such pass had one of these kworkers runnable but not
// running inside it. At a low real time level they wake straight onto a core
// without real time work and get pushed to one the moment a thread of ours
// wakes on theirs, and they still never take a core from the emulator. The
// pool also serves the other unbound high priority workqueues (short work).
// kworkers come and go (idle ones leave after minutes, new ones start at the
// normal policy), so a helper thread at the normal policy looks again every
// few seconds; the scan reads /proc and stays off the emulation thread. Stop()
// puts the kworkers it changed back.
class GpuJobWorkers
{
public:
    ~GpuJobWorkers() { Stop(); }

    // raises the pool now and keeps looking for new kworkers until Stop()
    int Start(int prio)
    {
        const int n = Raise(prio);
        if (prio <= 0)
            return n;
        Helper = std::thread([this, prio]()
        {
            pthread_setname_np(pthread_self(), "mn-gpuwork");
            sched_param sp {};
            sched_setscheduler(0, SCHED_OTHER, &sp);
            setpriority(PRIO_PROCESS, 0, 10);
            std::unique_lock<std::mutex> lk(M);
            while (!Quit)
            {
                if (Cv.wait_for(lk, std::chrono::seconds(5), [this]() { return Quit; }))
                    break;
                lk.unlock();
                const int more = Raise(prio);
                if (more)
                    fprintf(stderr, "gpu workers: %d more kernel job worker%s at SCHED_FIFO %d\n", more, more == 1 ? "" : "s", prio);
                lk.lock();
            }
        });
        return n;
    }

    void Stop()
    {
        if (Helper.joinable())
        {
            {
                std::lock_guard<std::mutex> lk(M);
                Quit = true;
            }
            Cv.notify_all();
            Helper.join();
        }
        Restore();
    }

    // raises the pool's kworkers that are still at the normal policy; returns how many
    int Raise(int prio)
    {
        if (prio <= 0)
            return 0;
        DIR* d = opendir("/proc");
        if (!d)
            return 0;
        std::lock_guard<std::mutex> lk(ListM);
        int raised = 0;
        while (dirent* e = readdir(d))
        {
            const int pid = atoi(e->d_name);
            if (pid <= 0)
                continue;
            char path[64], name[40] = {};
            snprintf(path, sizeof(path), "/proc/%d/comm", pid);
            FILE* f = fopen(path, "r");
            if (!f)
                continue;
            if (!fgets(name, sizeof(name), f))
                name[0] = 0;
            fclose(f);
            // the unbound high priority pool: kworker/uN:M threads at nice -20
            if (strncmp(name, "kworker/u", 9) != 0)
                continue;
            errno = 0;
            if (getpriority(PRIO_PROCESS, pid) != -20 || errno != 0)
                continue;
            if (sched_getscheduler(pid) != SCHED_OTHER)
                continue;
            sched_param sp {};
            sp.sched_priority = prio;
            if (sched_setscheduler(pid, SCHED_FIFO, &sp) != 0)
            {
                fprintf(stderr, "gpu workers: %d SCHED_FIFO %d denied: %s\n", pid, prio, strerror(errno));
                continue;
            }
            Raised.push_back(pid);
            raised++;
        }
        closedir(d);
        Prio = prio;
        return raised;
    }

    // back to the normal policy for every kworker this raised that still exists
    // at that level (the nice value stays as the kernel set it)
    void Restore()
    {
        std::lock_guard<std::mutex> lk(ListM);
        for (int pid : Raised)
        {
            sched_param cur {};
            if (sched_getscheduler(pid) != SCHED_FIFO || sched_getparam(pid, &cur) != 0 || cur.sched_priority != Prio)
                continue;
            sched_param sp {};
            sched_setscheduler(pid, SCHED_OTHER, &sp);
        }
        Raised.clear();
    }

private:
    std::vector<int> Raised;
    std::mutex ListM;
    int Prio = 0;
    std::thread Helper;
    std::mutex M;
    std::condition_variable Cv;
    bool Quit = false;
};

// A game resumed at boot shares the processor with every service Android starts until the
// boot is complete. Its emulation, render, flip and audio threads are real time from the
// first frame, as in any session, so no boot service ever takes a core from them; what the
// boot can still take is the cores themselves, where the kernel's core control (core_ctl, the
// Qualcomm consoles) parks cores of a cluster it judges idle and brings them back a tick
// late. For the boot window only (nano_boot_window.h: until ten seconds after the boot is
// complete) every cluster keeps all its cores online, as drastic-nano's sessions hold them
// (NanoSessionHw.h); the value found is put back when the window closes or the game ends.
// No governor, frequency, voltage or thermal setting is touched. A console without
// core_ctl has nothing to hold.
class BootCoreHold
{
public:
    ~BootCoreHold() { Release(); }

    // returns how many clusters are held
    int Hold()
    {
        if (Held)
            return Held;
        for (int cpu = 0; cpu < kCpus; cpu++)
        {
            Saved[cpu] = -1;
            const long mn = Read(cpu, "min_cpus"), mx = Read(cpu, "max_cpus");
            if (mn < 0 || mx <= mn || !Write(cpu, mx))
                continue;   // no core_ctl on this cpu, or nothing to hold
            Saved[cpu] = mn;
            Held++;
        }
        return Held;
    }

    int Release()
    {
        const int was = Held;
        for (int cpu = 0; cpu < kCpus && Held; cpu++)
        {
            if (Saved[cpu] < 0)
                continue;
            Write(cpu, Saved[cpu]);
            Saved[cpu] = -1;
        }
        Held = 0;
        return was;
    }

private:
    static constexpr int kCpus = 16;
    long Saved[kCpus];
    int Held = 0;

    static std::string Path(int cpu, const char* file)
    {
        return "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/core_ctl/" + file;
    }
    static long Read(int cpu, const char* file)
    {
        long v = -1;
        if (FILE* f = fopen(Path(cpu, file).c_str(), "re"))
        {
            if (fscanf(f, "%ld", &v) != 1)
                v = -1;
            fclose(f);
        }
        return v;
    }
    static bool Write(int cpu, long v)
    {
        const int fd = open(Path(cpu, "min_cpus").c_str(), O_WRONLY | O_CLOEXEC);
        if (fd < 0)
            return false;
        const std::string t = std::to_string(v);
        const bool ok = write(fd, t.c_str(), t.size()) == (ssize_t)t.size();
        close(fd);
        return ok;
    }
};

// the boot window's line asks for the audio stream's underruns when it closes: AAudio's
// own count of the stream as it is then, -1 while there is none
MelonNano::AudioOut* BootWindowAudio = nullptr;
int BootWindowUnderruns()
{
    if (!BootWindowAudio)
        return -1;
    const std::string d = BootWindowAudio->Describe();
    const size_t at = d.find("xruns ");
    return at == std::string::npos ? -1 : atoi(d.c_str() + at + 6);
}

// While a game runs the cores are asked to stay out of the deep idle state
// (cpu-sleep: the core is powered down, 220 us exit latency in the device tree
// and its L1 caches are lost). The emulation thread blocks two or three times a
// frame for a few milliseconds on the GPU, and the render worker, the driver's
// submission thread and the kernel's GPU job workers hand each pass to one
// another across cores that have just gone idle; each of those wake ups paid
// the power up. The request is the kernel's PM QoS file: it holds for as long
// as the file stays open and ends with the process, whatever way it exits.
// MELONDS_NANO_IDLE_US sets the latency allowed (default 0: WFI only; a
// negative value leaves the cores alone).
class IdleLatencyHold
{
public:
    ~IdleLatencyHold() { Stop(); }

    bool Start(int us)
    {
        if (us < 0 || Fd >= 0)
            return Fd >= 0;
        Fd = open("/dev/cpu_dma_latency", O_WRONLY | O_CLOEXEC);
        if (Fd < 0)
        {
            fprintf(stderr, "idle: /dev/cpu_dma_latency: %s\n", strerror(errno));
            return false;
        }
        const int32_t v = us;
        if (write(Fd, &v, sizeof(v)) != (ssize_t)sizeof(v))
        {
            fprintf(stderr, "idle: latency request refused: %s\n", strerror(errno));
            Stop();
            return false;
        }
        return true;
    }

    void Stop()
    {
        if (Fd >= 0)
            close(Fd);
        Fd = -1;
    }

private:
    int Fd = -1;
};

// every thread of the process: name, policy, priority and the CPU time it used
// so far (utime + stime). Driver threads (Mali, AAudio) start lazily, so this
// runs once the frame loop is going and again at the end
struct ThreadCpu
{
    int Tid;
    std::string Name;
    double CpuMs;
};

std::vector<ThreadCpu> ReadThreads(bool print, const char* tag, const std::vector<ThreadCpu>* since = nullptr, double secs = 0)
{
    std::vector<ThreadCpu> out;
    DIR* d = opendir("/proc/self/task");
    if (!d)
        return out;
    const double tick = 1000.0 / (double)sysconf(_SC_CLK_TCK);
    while (dirent* e = readdir(d))
    {
        const int tid = atoi(e->d_name);
        if (tid <= 0)
            continue;
        char path[64];
        snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
        FILE* f = fopen(path, "r");
        if (!f)
            continue;
        char buf[1024];
        const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = 0;
        // the name is in parentheses and may hold spaces; the fields follow the last ')'
        char* lp = strchr(buf, '(');
        char* rp = strrchr(buf, ')');
        if (!lp || !rp || rp < lp)
            continue;
        std::string name(lp + 1, rp - lp - 1);
        // fields from 3 (state) on
        std::vector<long long> fld;
        char* p = rp + 2;
        fld.push_back(0); fld.push_back(0); fld.push_back(0);   // 0..2 unused
        while (*p)
        {
            char* end;
            if (*p == ' ') { p++; continue; }
            long long v = strtoll(p, &end, 10);
            if (end == p) { v = 0; while (*end && *end != ' ') end++; }
            fld.push_back(v);
            p = end;
        }
        if (fld.size() < 42)
            continue;
        const double cpu = (fld[14] + fld[15]) * tick;
        out.push_back(ThreadCpu {tid, name, cpu});
        if (print)
        {
            const long long policy = fld[41], rtprio = fld[40], nice = fld[19];
            const char* pol = policy == SCHED_FIFO ? "FIFO" : policy == SCHED_RR ? "RR" : policy == SCHED_OTHER ? "OTHER"
                            : policy == SCHED_BATCH ? "BATCH" : policy == SCHED_IDLE ? "IDLE" : "?";
            double used = cpu;
            if (since)
                for (const ThreadCpu& t : *since)
                    if (t.Tid == tid) { used = cpu - t.CpuMs; break; }
            if (since && secs > 0)
                fprintf(stderr, "threads %s: %6d %-16s %-5s prio %2lld nice %3lld cpu %8.0f ms %5.1f%%\n", tag, tid,
                        name.c_str(), pol, rtprio, nice, used, used / (secs * 10.0));
            else
                fprintf(stderr, "threads %s: %6d %-16s %-5s prio %2lld nice %3lld cpu %8.0f ms\n", tag, tid,
                        name.c_str(), pol, rtprio, nice, used);
        }
    }
    closedir(d);
    return out;
}

struct Options
{
    std::string RomPath;
    int Scale = 4;
    int Frames = 0;
    double Seconds = 0;
    bool Stats = false;
    int Slots = 4;
    int LeadUs = 2000;
    bool LeadGiven = false;
    int GuardUs = -1;           // -1: picked by DrmScanout::Init from the kernel
    int AudioMs = 4;
    bool Audio = true;
    bool RealTime = true;
    bool FreeRun = false;
    bool SwapScreens = false;
    bool AllowSmart = false;
    uint64_t Modifier = ~0ull;
    std::string ScreenShader;
    bool FrameLog = false;
    bool Validation = false;
    std::string LoadState;
    std::string StateDir;       // empty: the user folder's savestates/
    bool Session = false;       // started by the home (Session.h)
    bool UserLayout = false;    // a command-line run with the session's folders
    std::string UserFolder;     // replaces persist.gammaos.melonds.data_dir for this run
    // given on the command line: the setting of the same name does not apply
    bool ScaleGiven = false;
    bool AudioMsGiven = false;
    bool SwapGiven = false;
    std::string DsiTitle;       // --dsi-title: a title of the player's DSi NAND (DsiMode.h)
};

void Usage()
{
    fprintf(stderr,
        "usage: melonds-nano <rom.nds | game.zip | game.7z> [options]\n"
        "       melonds-nano --session [options]\n"
        "  --scale N          internal resolution (1..8, default 4; above 4 only as far as the memory allows)\n"
        "  --frames N         stop after N frames\n"
        "  --seconds N        stop after N seconds\n"
        "  --stats            print a stats line every second\n"
        "  --slots N          scanout images (3..6, default 4: on screen, committing,\n"
        "                     waiting for its fence, rendering)\n"
        "  --lead-us N        fence to vblank margin the pacer starts from and then learns\n"
        "                     (default 2000, never below the guard)\n"
        "  --guard-us N       commits never issued closer than this to a vblank (default 700\n"
        "                     on a kernel that latches both panels of a commit together,\n"
        "                     2500 otherwise; raised at run time when the panels still latch apart)\n"
        "  --audio-ms N       audio cushion beyond two bursts (default 4)\n"
        "  --no-audio         no audio output\n"
        "  --no-rt            no SCHED_FIFO threads\n"
        "  --free-run         start every frame at once (no late start, more latency)\n"
        "  --swap-screens     show the DS top screen on the other panel\n"
        "  --allow-smart      fall back to the linear planes (screens a frame apart)\n"
        "  --modifier 0xM     force this DRM format modifier\n"
        "  --screen-shader F  SPIR-V fragment shader for the screen pass\n"
        "  --frame-log        one line per presented frame\n"
        "  --validation       Vulkan validation layer\n"
        "  --load-state F     load the savestate F after boot\n"
        "  --state-dir D      where L+R+Select saves states (default the user folder's savestates/)\n"
        "  --verbose          debug log of the core\n"
        "  --session          the home's game: the ROM from /data/system/nano_melonds_nano_rom.txt\n"
        "  --net-restore      put the console's Wi-Fi back after a Netplay session that ended with the\n"
        "                     emulator killed, then exit (run by init)\n"
        "                     (or the ROM given), the user folder, the per-game override, the\n"
        "                     home back at the end\n"
        "  --user-layout      a command-line run with the session's folders and override\n"
        "  --user-folder D    the same, with D as the user folder\n"
        "  --dsi-title T      start title T (16 hex digits) of the DSi NAND in the BIOS folder;\n"
        "                     menu: the DSi starts from its NAND into its system menu\n"
        "Without --scale, --audio-ms or --swap-screens the settings (persist.gammaos.melonds_nano.*)\n"
        "decide them.\n");
}

bool ParseInt(const char* s, int& out)
{
    char* end = nullptr;
    long v = strtol(s, &end, 0);
    if (!end || *end || end == s)
        return false;
    out = (int)v;
    return true;
}

bool ParseOptions(int argc, char** argv, Options& o)
{
    if (argc < 2)
        return false;
    int first = 1;
    if (strncmp(argv[1], "--", 2) != 0)
    {
        o.RomPath = argv[1];
        first = 2;
    }
    for (int i = first; i < argc; i++)
    {
        const char* a = argv[i];
        auto needInt = [&](int& dst, int lo, int hi) -> bool
        {
            if (i + 1 >= argc || !ParseInt(argv[i + 1], dst) || dst < lo || dst > hi)
            {
                fprintf(stderr, "%s needs a number in %d..%d\n", a, lo, hi);
                return false;
            }
            i++;
            return true;
        };
        if (!strcmp(a, "--scale")) { if (!needInt(o.Scale, MelonNano::ScaleFit::kMinScale, MelonNano::ScaleFit::kMaxScale)) return false; o.ScaleGiven = true; }
        else if (!strcmp(a, "--frames")) { if (!needInt(o.Frames, 1, 1 << 30)) return false; }
        else if (!strcmp(a, "--seconds"))
        {
            int s = 0;
            if (!needInt(s, 1, 1 << 20)) return false;
            o.Seconds = s;
        }
        else if (!strcmp(a, "--stats")) o.Stats = true;
        else if (!strcmp(a, "--slots")) { if (!needInt(o.Slots, 3, 6)) return false; }
        else if (!strcmp(a, "--lead-us")) { if (!needInt(o.LeadUs, 0, 16000)) return false; o.LeadGiven = true; }
        else if (!strcmp(a, "--guard-us")) { if (!needInt(o.GuardUs, 0, 8000)) return false; }
        else if (!strcmp(a, "--audio-ms")) { if (!needInt(o.AudioMs, 0, 100)) return false; o.AudioMsGiven = true; }
        else if (!strcmp(a, "--no-audio")) o.Audio = false;
        else if (!strcmp(a, "--no-rt")) o.RealTime = false;
        else if (!strcmp(a, "--free-run")) o.FreeRun = true;
        else if (!strcmp(a, "--swap-screens")) { o.SwapScreens = true; o.SwapGiven = true; }
        else if (!strcmp(a, "--allow-smart")) o.AllowSmart = true;
        else if (!strcmp(a, "--modifier"))
        {
            if (i + 1 >= argc) return false;
            o.Modifier = strtoull(argv[++i], nullptr, 0);
        }
        else if (!strcmp(a, "--screen-shader"))
        {
            if (i + 1 >= argc) return false;
            o.ScreenShader = argv[++i];
        }
        else if (!strcmp(a, "--frame-log")) o.FrameLog = true;
        else if (!strcmp(a, "--validation")) o.Validation = true;
        else if (!strcmp(a, "--load-state") && i + 1 < argc) o.LoadState = argv[++i];
        else if (!strcmp(a, "--state-dir") && i + 1 < argc) o.StateDir = argv[++i];
        else if (!strcmp(a, "--verbose")) VerboseLog = true;
        else if (!strcmp(a, "--session")) o.Session = true;
        else if (!strcmp(a, "--net-restore"))
        {
            // (init, after an emulator killed in a Netplay session without a router: melonds-nano.rc)
            MelonNano::NetLink::RestoreAfterKill();
            exit(0);
        }
        else if (!strcmp(a, "--user-layout")) o.UserLayout = true;
        else if (!strcmp(a, "--dsi-title") && i + 1 < argc) o.DsiTitle = argv[++i];
        else if (!strcmp(a, "--user-folder") && i + 1 < argc)
        {
            o.UserFolder = argv[++i];
            o.UserLayout = true;
        }
        else
        {
            fprintf(stderr, "unknown option '%s'\n", a);
            return false;
        }
    }
    // a ROM, or the session's ROM from the home, or a title of the DSi NAND
    return !o.RomPath.empty() || o.Session || !o.DsiTitle.empty();
}

// The settings fill in what the command line left open (Settings.h); a MELONDS_*
// switch set by hand wins too. Read once, here: nothing in the frame loop asks.
void ApplySettings(Options& o)
{
    namespace S = MelonNano::Settings;
    if (!o.ScaleGiven)
    {
        const int scale = S::GetInt(S::Key::Scale, MelonNano::ScaleFit::kDefaultScale);
        o.Scale = scale >= MelonNano::ScaleFit::kMinScale && scale <= MelonNano::ScaleFit::kMaxScale ? scale
                                                                                                  : MelonNano::ScaleFit::kDefaultScale;
    }
    if (!o.SwapGiven)
        o.SwapScreens = S::GetBool(S::Key::SwapScreens, false);
    if (!o.AudioMsGiven)
        o.AudioMs = std::clamp(S::GetInt(S::Key::AudioLatency, 4), 0, 100);
    // the dynamic 3D resolution is always on (user 11-13: no setting; a
    // persist.gammaos.melonds_nano.dynres left from before is not read); the
    // renderer's MELONDS_VK_DYNRES switch stays for tests and benches
    fprintf(stderr, "settings: scale %d%s, swap screens %d%s, audio cushion %d ms%s, dynamic resolution %s%s\n",
            o.Scale, o.ScaleGiven ? " (command line)" : "", o.SwapScreens ? 1 : 0, o.SwapGiven ? " (command line)" : "",
            o.AudioMs, o.AudioMsGiven ? " (command line)" : "",
            getenv("MELONDS_VK_DYNRES") ? getenv("MELONDS_VK_DYNRES") : "on",
            MelonNano::Settings::OverrideActive() ? ", per-game override" : "");
}

// UTF-8 to the firmware's UTF-16 (the nickname); anything malformed becomes '?'.
std::u16string Utf16(const std::string& s)
{
    std::u16string out;
    for (size_t i = 0; i < s.size();)
    {
        const unsigned char c = (unsigned char)s[i];
        int extra = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        uint32_t cp = extra == 0 ? c : extra == 1 ? (c & 0x1F) : extra == 2 ? (c & 0x0F) : (c & 0x07);
        bool ok = extra >= 0 && i + (size_t)extra < s.size();
        for (int k = 1; ok && k <= extra; k++)
        {
            const unsigned char cc = (unsigned char)s[i + k];
            ok = (cc & 0xC0) == 0x80;
            cp = (cp << 6) | (cc & 0x3F);
        }
        i += ok ? (size_t)extra + 1 : 1;
        if (!ok || cp > 0xFFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            cp = '?';
        out.push_back((char16_t)cp);
    }
    return out;
}

// The console owner's settings (System page): nickname, language, birthday and
// favourite colour, written into both user setting copies of the generated firmware
// so whichever the firmware picks carries them. Read at boot by direct boot and by
// the games.
void ApplyFirmwareSettings(melonDS::Firmware& fw)
{
    namespace S = MelonNano::Settings;
    std::u16string nick = Utf16(S::Get(S::Key::FwNickname));
    if (nick.size() > 10)
        nick.resize(10);
    const int lang = std::clamp(S::GetInt(S::Key::FwLanguage, 1), 0, 5);
    const int month = std::clamp(S::GetInt(S::Key::FwBirthMonth, 1), 1, 12);
    static const int kDays[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const int day = std::clamp(S::GetInt(S::Key::FwBirthDay, 1), 1, kDays[month - 1]);
    const int colour = std::clamp(S::GetInt(S::Key::FwColor, 0), 0, 15);
    for (melonDS::Firmware::UserData& u : fw.GetUserData())
    {
        if (!nick.empty())
        {
            memset(u.Nickname, 0, sizeof(u.Nickname));
            memcpy(u.Nickname, nick.data(), nick.size() * sizeof(char16_t));
            u.NameLength = (u16)nick.size();
        }
        u.Settings = (u16)((u.Settings & ~0x7u) | (unsigned)lang);
        if (u.ExtendedSettings.Unknown0 == 0x01)
            u.ExtendedSettings.ExtendedLanguage = (melonDS::Firmware::Language)lang;
        u.BirthdayMonth = (u8)month;
        u.BirthdayDay = (u8)day;
        u.FavoriteColor = (u8)colour;
        u.UpdateChecksum();
    }
    // The console's wireless address: every generated firmware carried the same one, and two
    // consoles in a local wireless session must differ. Its last three bytes come from the
    // console's serial number (the first three stay the maker's).
    {
        char serial[PROP_VALUE_MAX] = {};
        __system_property_get("ro.serialno", serial);
        if (serial[0])
        {
            uint32_t h = 2166136261u;
            for (const char* c = serial; *c; c++)
                h = (h ^ (uint8_t)*c) * 16777619u;
            melonDS::MacAddress mac = fw.GetHeader().MacAddr;
            mac[3] = (u8)(h >> 16);
            mac[4] = (u8)(h >> 8);
            mac[5] = (u8)h;
            fw.GetHeader().MacAddr = mac;
            fw.UpdateChecksums();
            fprintf(stderr, "settings: wireless address %02X:%02X:%02X:%02X:%02X:%02X\n", mac[0], mac[1], mac[2], mac[3],
                    mac[4], mac[5]);
        }
    }
    fprintf(stderr, "settings: firmware nickname %zu characters, language %d, birthday %d/%d, colour %d\n",
            nick.size(), lang, month, day, colour);
}

bool ReadWholeFile(const std::string& path, std::unique_ptr<u8[]>& data, u32& len)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    fseeko(f, 0, SEEK_END);
    off_t size = ftello(f);
    fseeko(f, 0, SEEK_SET);
    if (size <= 0 || size > 0x40000000)
    {
        fclose(f);
        return false;
    }
    data = std::make_unique<u8[]>((size_t)size);
    size_t got = fread(data.get(), 1, (size_t)size, f);
    fclose(f);
    if (got != (size_t)size)
        return false;
    len = (u32)size;
    return true;
}

bool MakeDirs(const std::string& path)
{
    std::string cur;
    for (size_t i = 0; i <= path.size(); i++)
    {
        if ((i == path.size() || path[i] == '/') && !cur.empty())
        {
            struct stat st;
            if (stat(cur.c_str(), &st) != 0 && mkdir(cur.c_str(), 0755) != 0)
                return false;
        }
        if (i < path.size())
            cur += path[i];
    }
    return true;
}

// ---- saves: written off the emulator thread, coalesced ----

class SaveWriter
{
public:
    ~SaveWriter() { Stop(); }
    // known: the bytes the file already holds (the save loaded at start), so a
    // save the game writes back unchanged (a savestate load restores the whole
    // save memory and hands it over) costs no write and no fsync
    void Start(const std::string& path, const u8* known, u32 knownLen)
    {
        Path = path;
        if (known && knownLen)
            Written.assign(known, known + knownLen);
        T = std::thread([this] { Loop(); });
    }
    // as new, for a run that follows another one in this process (main's StartOver; the run
    // before stopped it)
    void StartOver()
    {
        Path.clear();
        Pending.clear();
        Written.clear();
        Dirty = Quit = false;
    }
    void Queue(const u8* data, u32 len)
    {
        {
            std::lock_guard<std::mutex> lk(M);
            Pending.assign(data, data + len);
            Dirty = true;
        }
        CV.notify_all();
    }
    void Stop()
    {
        {
            std::lock_guard<std::mutex> lk(M);
            Quit = true;
        }
        CV.notify_all();
        if (T.joinable())
            T.join();
        // (stopped early for a power off, StopForPowerOff in main: what the game still
        // handed over after that is written here, by the caller, when it stops for good)
        if (Dirty)
        {
            Dirty = false;
            Write(Pending);
        }
    }

private:
    void Loop()
    {
        pthread_setname_np(pthread_self(), "mn-save");
        std::unique_lock<std::mutex> lk(M);
        for (;;)
        {
            CV.wait(lk, [this] { return Dirty || Quit; });
            if (Dirty && !Quit)
            {
                // a game writes its save in many small pieces: let it finish
                CV.wait_for(lk, std::chrono::milliseconds(500), [this] { return Quit; });
            }
            if (Dirty)
            {
                std::vector<u8> data;
                data.swap(Pending);
                Dirty = false;
                lk.unlock();
                Write(data);
                lk.lock();
            }
            if (Quit && !Dirty)
                return;
        }
    }
    void Write(const std::vector<u8>& data)
    {
        if (data == Written)
            return;
        std::string tmp = Path + ".tmp";
        FILE* f = fopen(tmp.c_str(), "wb");
        if (!f)
        {
            fprintf(stderr, "save: could not write %s: %s\n", tmp.c_str(), strerror(errno));
            return;
        }
        bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
        ok = (fflush(f) == 0) && ok;
        fsync(fileno(f));
        ok = (fclose(f) == 0) && ok;
        if (ok && rename(tmp.c_str(), Path.c_str()) == 0)
        {
            Written = data;
            MelonNano::UserDirs::FixMedia(Path);    // apps and the home see it (user folder)
            fprintf(stderr, "save: %s (%zu bytes)\n", Path.c_str(), data.size());
        }
        else
            fprintf(stderr, "save: writing %s failed\n", Path.c_str());
    }

    std::string Path;
    std::thread T;
    std::mutex M;
    std::condition_variable CV;
    std::vector<u8> Pending;
    std::vector<u8> Written;    // what the file holds, only touched by the writer thread after Start
    bool Dirty = false;
    bool Quit = false;
};

SaveWriter Saves;
bool SavesOn = false;

// ---- GPU driver code: read ahead, kept once used, its working set made resident ----

// The GPU driver (libGLES_mali.so: 47 MB of code and read only data on the
// compressed erofs /vendor, of which the render worker runs 10-17 MB) is paged in
// on demand. After a large process ran on this 1 GB device, or with zram full and
// pages going to the eMMC swap, its pages are gone from the page cache, and the
// render worker faulted them back one cluster at a time while building the first
// frame: a 640 ms first frame was 110 ms on the CPU (most of it LZ4 decompressing
// driver pages in the fault path) and 390 ms waiting for driver page reads, 100 ms
// for its own swapped memory. Later in a run the cache kept shrinking the
// driver's pages (17 MB resident after 3 s, 10 MB after 30 s), every fault back a
// stall of a frame or more.
// So the driver's file is read into the page cache once, sequentially, on a
// helper thread while the cartridge and the savestate load, and the read only
// mappings of every shared library (the driver and what it runs on: libc++,
// the graphics HAL libraries, libc) are locked on fault: a page the process has
// run stays resident for the session (its working set, not the whole library),
// pages it never runs are reclaimed as usual. Locking needs CAP_IPC_LOCK or a
// large enough memlock rlimit, without it only the read ahead is left.
//
// The read ahead alone does not keep the first frames from faulting: a start
// right after the screen woke up (the system paging back in everywhere, the
// eMMC queue full) dropped the pages read ahead again before the render worker
// ran them, and the worker sat 280 ms in driver and libc++ page faults on the
// first frame, the emulation thread waiting for it: one 350 ms hole in the
// first second of the benchmark. Now the pages the libraries had mapped at the
// end of the last run (their working set, from /proc/self/pagemap) are recorded
// in the data folder, and the helper thread faults exactly those pages in (and
// so locks them) before the frame loop starts, which waits for it. A library
// whose size or modification time changed since the record is skipped.
namespace Resident
{
struct Range
{
    uintptr_t Lo, Hi;
    uint64_t Off;       // file offset of Lo
};

struct MappedFile
{
    std::string Path;
    std::vector<Range> Ranges;      // its readable, not writable mappings
};

bool WantedPath(const std::string& p)
{
    // shared libraries only: never the mapped ROM (writable private mapping
    // anyway) or other data files
    return p.find(".so") != std::string::npos;
}

std::vector<MappedFile> Mappings()
{
    std::vector<MappedFile> out;
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f)
        return out;
    char line[1024];
    while (fgets(line, sizeof(line), f))
    {
        unsigned long lo = 0, hi = 0;
        unsigned long long off = 0;
        char perms[8] = {};
        int pathAt = 0;
        if (sscanf(line, "%lx-%lx %7s %llx %*s %*s %n", &lo, &hi, perms, &off, &pathAt) < 4 || !pathAt)
            continue;
        std::string p(line + pathAt);
        while (!p.empty() && (p.back() == '\n' || p.back() == ' '))
            p.pop_back();
        if (p.empty() || p[0] != '/' || perms[0] != 'r' || perms[1] == 'w' || !WantedPath(p))
            continue;
        MappedFile* m = nullptr;
        for (MappedFile& e : out)
            if (e.Path == p) { m = &e; break; }
        if (!m)
        {
            out.push_back({p, {}});
            m = &out.back();
        }
        m->Ranges.push_back({(uintptr_t)lo, (uintptr_t)hi, (uint64_t)off});
    }
    fclose(f);
    return out;
}

// identity of a library file for the record: size and modification time
std::string FileKey(const std::string& path)
{
    struct stat st {};
    if (stat(path.c_str(), &st) != 0)
        return "";
    char buf[96];
    snprintf(buf, sizeof(buf), "%lld %lld.%09ld", (long long)st.st_size, (long long)st.st_mtim.tv_sec, (long)st.st_mtim.tv_nsec);
    return buf;
}

// the record: path -> (key, sorted file page indices as [first, last] runs)
struct FileSet
{
    std::string Key;
    std::vector<std::pair<uint64_t, uint64_t>> Runs;
};
using Record = std::vector<std::pair<std::string, FileSet>>;

// format, one library per two lines:
//   F <key: size mtime> <path>
//   R <first>-<last> <first>-<last> ...
Record Load(const std::string& file)
{
    Record rec;
    FILE* f = fopen(file.c_str(), "r");
    if (!f)
        return rec;
    char* line = nullptr;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) > 0)
    {
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            line[--n] = 0;
        if (line[0] == 'F' && line[1] == ' ')
        {
            long long size = 0;
            char mtime[40] = {};
            int pathAt = 0;
            if (sscanf(line + 2, "%lld %39s %n", &size, mtime, &pathAt) < 2 || !pathAt)
                continue;
            FileSet fs;
            fs.Key = std::to_string(size) + " " + mtime;
            rec.push_back({std::string(line + 2 + pathAt), fs});
        }
        else if (line[0] == 'R' && !rec.empty())
        {
            const char* p = line + 1;
            for (;;)
            {
                unsigned long long a = 0, b = 0;
                int used = 0;
                if (sscanf(p, " %llu-%llu%n", &a, &b, &used) < 2 || used <= 0)
                    break;
                if (b >= a)
                    rec.back().second.Runs.push_back({a, b});
                p += used;
            }
        }
    }
    free(line);
    fclose(f);
    return rec;
}

const long kPage = sysconf(_SC_PAGESIZE);

// Lock the mappings on fault and fault the recorded pages of the given files in.
// Returns the number of pages touched.
size_t Warm(const std::vector<MappedFile>& files, const Record& rec)
{
    size_t touched = 0;
    for (const MappedFile& m : files)
    {
        const FileSet* fs = nullptr;
        for (const auto& r : rec)
            if (r.first == m.Path) { fs = &r.second; break; }
        if (!fs || fs->Runs.empty() || fs->Key != FileKey(m.Path))
            continue;
        for (const Range& r : m.Ranges)
        {
            const uint64_t first = r.Off / kPage, last = (r.Off + (r.Hi - r.Lo)) / kPage;  // [first, last)
            for (const auto& run : fs->Runs)
            {
                const uint64_t a = std::max(run.first, first), b = std::min(run.second + 1, last);
                if (a >= b)
                    continue;
                const uintptr_t lo = r.Lo + (uintptr_t)((a - first) * kPage);
                const uintptr_t hi = r.Lo + (uintptr_t)((b - first) * kPage);
                // one read request for the run, then the faults find the pages cached
                madvise((void*)lo, hi - lo, MADV_WILLNEED);
                uint32_t sink = 0;
                for (uintptr_t p = lo; p < hi; p += kPage)
                    sink += *(volatile const uint8_t*)p;
                (void)sink;
                touched += (size_t)(b - a);
            }
        }
    }
    return touched;
}

bool LockOnFault(const std::vector<MappedFile>& files, size_t* span)
{
    bool ok = true;
    for (const MappedFile& m : files)
        for (const Range& r : m.Ranges)
        {
            *span += r.Hi - r.Lo;
            if (syscall(__NR_mlock2, (void*)r.Lo, r.Hi - r.Lo, 1 /* MLOCK_ONFAULT */) != 0)
                ok = false;
        }
    return ok;
}

struct State
{
    bool On = false;
    std::string RecordPath;
    std::vector<std::string> Seen;      // libraries locked and warmed so far
    std::thread Helper;
    std::atomic<size_t> Touched {0};
    std::atomic<int64_t> HelperUs {0};
    ~State()
    {
        // an early return from main() after Begin(): the helper ends on its own
        if (Helper.joinable())
            Helper.join();
    }
} S;

// (not inlined: main() keeps the control flow its profile was taken on)
__attribute__((noinline)) void Begin(const std::string& dataDir)
{
    const char* e = getenv("MELONDS_NANO_KEEP_DRIVER");
    if (e && e[0] == '0')
        return;
    S.On = true;
    S.RecordPath = dataDir + "/resident_pages.txt";
    std::vector<MappedFile> files = Mappings();
    size_t span = 0, driverSpan = 0;
    const bool locked = !files.empty() && LockOnFault(files, &span);
    std::vector<std::string> driverPaths;
    for (const MappedFile& m : files)
    {
        S.Seen.push_back(m.Path);
        if (m.Path.find("libGLES_mali") != std::string::npos)
        {
            driverPaths.push_back(m.Path);
            for (const Range& r : m.Ranges)
                driverSpan += r.Hi - r.Lo;
        }
    }
    fprintf(stderr, "driver: %zu KB of GPU driver code, %zu KB of library code in all %s\n", driverSpan / 1024, span / 1024,
            locked ? "locked as it runs" : "not locked (no CAP_IPC_LOCK)");

    S.Helper = std::thread([driverPaths, files]()
    {
        pthread_setname_np(pthread_self(), "mn-readahead");
        const int64_t t0 = MelonNano::NowUs();
        size_t bytes = 0;
        std::vector<char> buf(1 << 20);
        for (const std::string& p : driverPaths)
        {
            int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0)
                continue;
            posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
            ssize_t n;
            while ((n = read(fd, buf.data(), buf.size())) > 0)
                bytes += (size_t)n;
            close(fd);
        }
        const int64_t t1 = MelonNano::NowUs();
        fprintf(stderr, "driver: read %zu KB ahead in %.1f ms\n", bytes / 1024, (t1 - t0) / 1000.0);
        S.Touched += Warm(files, Load(S.RecordPath));
        S.HelperUs = MelonNano::NowUs() - t1;
    });
}

// before the frame loop: wait for the helper, then lock and warm the libraries
// loaded since Begin() (the renderer's set up loads some)
__attribute__((noinline)) void Finish()
{
    if (!S.On)
        return;
    const int64_t t0 = MelonNano::NowUs();
    if (S.Helper.joinable())
        S.Helper.join();
    const int64_t waited = MelonNano::NowUs() - t0;
    std::vector<MappedFile> late;
    for (MappedFile& m : Mappings())
        if (std::find(S.Seen.begin(), S.Seen.end(), m.Path) == S.Seen.end())
        {
            S.Seen.push_back(m.Path);
            late.push_back(std::move(m));
        }
    size_t span = 0;
    if (!late.empty())
    {
        LockOnFault(late, &span);
        S.Touched += Warm(late, Load(S.RecordPath));
    }
    fprintf(stderr, "driver: working set of the last run resident, %zu KB faulted in (%.1f ms on the helper), "
            "waited %.1f ms, %zu KB of libraries loaded since locked, %.1f ms in all here\n",
            S.Touched.load() * kPage / 1024, S.HelperUs.load() / 1000.0, waited / 1000.0, span / 1024,
            (MelonNano::NowUs() - t0) / 1000.0);
}

// after the frame loop: the pages each library has mapped now are its working set
__attribute__((noinline)) void Save()
{
    if (!S.On)
        return;
    if (S.Helper.joinable())
        S.Helper.join();
    const int64_t t0 = MelonNano::NowUs();
    int pm = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    if (pm < 0)
        return;
    std::string tmp = S.RecordPath + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f)
    {
        close(pm);
        return;
    }
    size_t pages = 0;
    std::vector<uint64_t> ent;
    for (const MappedFile& m : Mappings())
    {
        const std::string key = FileKey(m.Path);
        if (key.empty())
            continue;
        std::vector<uint64_t> idx;
        for (const Range& r : m.Ranges)
        {
            const size_t n = (r.Hi - r.Lo) / kPage;
            ent.resize(n);
            const off_t at = (off_t)(r.Lo / kPage) * 8;
            if (pread(pm, ent.data(), n * 8, at) != (ssize_t)(n * 8))
                continue;
            for (size_t i = 0; i < n; i++)
                if (ent[i] >> 63)       // present
                    idx.push_back(r.Off / kPage + i);
        }
        if (idx.empty())
            continue;
        std::sort(idx.begin(), idx.end());
        idx.erase(std::unique(idx.begin(), idx.end()), idx.end());
        pages += idx.size();
        fprintf(f, "F %s %s\nR", key.c_str(), m.Path.c_str());
        for (size_t i = 0; i < idx.size();)
        {
            size_t j = i;
            while (j + 1 < idx.size() && idx[j + 1] == idx[j] + 1)
                j++;
            fprintf(f, " %llu-%llu", (unsigned long long)idx[i], (unsigned long long)idx[j]);
            i = j + 1;
        }
        fprintf(f, "\n");
    }
    close(pm);
    const bool ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    fclose(f);
    if (ok && rename(tmp.c_str(), S.RecordPath.c_str()) == 0)
        fprintf(stderr, "driver: working set of %zu KB recorded in %.1f ms\n", pages * kPage / 1024, (MelonNano::NowUs() - t0) / 1000.0);
    else
        unlink(tmp.c_str());
}
// a run that follows another one in this process (main's StartOver): everything mapped is
// locked and warmed again from its start (locking a page already locked does nothing)
void StartOver()
{
    if (S.Helper.joinable())
        S.Helper.join();
    S.On = false;
    S.RecordPath.clear();
    S.Seen.clear();
    S.Touched = 0;
    S.HelperUs = 0;
}

} // namespace Resident

// ---- per game records in the data folder ----

// a file name from the ROM's name: letters, digits, dot, dash and underscore only
std::string FileSafeName(const std::string& name)
{
    std::string out;
    for (char c : name)
        out += (isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_') ? c : '_';
    return out;
}

std::string ReadTextFile(const std::string& path)
{
    std::string out;
    FILE* f = fopen(path.c_str(), "r");
    if (!f)
        return out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        out.append(buf, n);
    fclose(f);
    return out;
}

// written whole, then renamed over the old file
bool WriteTextFile(const std::string& path, const std::string& text)
{
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f)
        return false;
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size() && fflush(f) == 0 && fsync(fileno(f)) == 0;
    fclose(f);
    if (ok && rename(tmp.c_str(), path.c_str()) == 0)
        return true;
    unlink(tmp.c_str());
    return false;
}

// ---- stats ----

struct Accum
{
    double Sum = 0, Max = 0, Min = 1e30;
    uint64_t N = 0;
    void Add(double v) { Sum += v; Max = std::max(Max, v); Min = std::min(Min, v); N++; }
    double Avg() const { return N ? Sum / N : 0; }
    double Lo() const { return N ? Min : 0; }
    void Reset() { *this = Accum {}; }
};

struct Window
{
    Accum Emu, Queue, Gpu, Work, CommitFlip, InputFlip, FlipDt, Skew;
    uint64_t Flips = 0, Missed = 0, Repeats = 0, Guard = 0, Failed = 0;
    // every emulated frame (the game rate; Flips is the blit rate: flips that
    // showed a new frame)
    uint64_t Frames = 0;
    // of those, the frames the auto frameskip ran without showing them
    uint64_t CatchUps = 0;
    // uncapped mode: the run time of each frame and its wait for the GPU
    Accum Run, GpuWait;
    // rc_client_do_frame on the emulation thread (RaClient::DoFrame): frames, sum, max (us)
    uint64_t RaFrames = 0;
    double RaSum = 0, RaMax = 0;
    void AddRa(const MelonNano::RaClient::FrameCost& c)
    {
        RaFrames += c.Frames;
        RaSum += c.AvgUs * (double)c.Frames;
        RaMax = std::max(RaMax, c.MaxUs);
    }
};

// recent maximum over a fixed number of samples (monotonic deque)
class RunningMax
{
public:
    explicit RunningMax(size_t n) : Len(n) {}
    void Add(double v)
    {
        while (!Q.empty() && Q.back().second <= v) Q.pop_back();
        Q.emplace_back(Count, v);
        while (Q.front().first + Len <= Count) Q.pop_front();
        Count++;
    }
    double Get(double def) const { return Q.empty() ? def : Q.front().second; }
private:
    size_t Len;
    uint64_t Count = 0;
    std::deque<std::pair<uint64_t, double>> Q;
};

// When the GPU finished given submissions (renderer timeline ticks), seen
// from a thread that waits for each in turn: the pacer learns from it how
// long the GPU stays busy after a frame's fence with the work submitted
// behind it (the display capture, the next frame's 3D scene), work no fence
// of a presented frame covers
class GpuClock
{
public:
    void Start(VkDevice dev, VkSemaphore timeline)
    {
        Dev = dev;
        Timeline = timeline;
        if (Dev && Timeline)
            Thread = std::thread([this]() { Run(); });
    }
    void Stop()
    {
        {
            std::lock_guard<std::mutex> lk(M);
            Quit = true;
        }
        CV.notify_all();
        if (Thread.joinable())
            Thread.join();
    }
    bool Running() const { return Thread.joinable(); }
    // stamps `tick` once it completed (ticks are tracked in increasing order)
    void Track(uint64_t tick)
    {
        if (!Running() || !tick)
            return;
        {
            std::lock_guard<std::mutex> lk(M);
            if (tick <= LastTracked)
                return;
            LastTracked = tick;
            Pending.push_back(tick);
        }
        CV.notify_one();
    }
    // the time a tracked tick was seen complete, 0 while it is not (or was
    // never tracked)
    int64_t DoneUs(uint64_t tick)
    {
        std::lock_guard<std::mutex> lk(M);
        for (const Stamp& st : Done)
            if (st.Tick == tick)
                return st.Us;
        return 0;
    }
    // blocks until `tick` completed or the clock reached `untilUs`; true when it completed
    bool WaitDone(uint64_t tick, int64_t untilUs) const
    {
        const int64_t left = untilUs - MelonNano::NowUs();
        if (left <= 0 || !tick)
            return IsDone(tick);
        VkSemaphoreWaitInfo wi {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wi.semaphoreCount = 1;
        wi.pSemaphores = &Timeline;
        wi.pValues = &tick;
        return melonDS::Vulkan::vkWaitSemaphores(Dev, &wi, (uint64_t)left * 1000ull) == VK_SUCCESS;
    }
    // the tick completed by now
    bool IsDone(uint64_t tick) const
    {
        uint64_t val = 0;
        return !tick || (melonDS::Vulkan::vkGetSemaphoreCounterValue(Dev, Timeline, &val) == VK_SUCCESS && val >= tick);
    }
private:
    struct Stamp { uint64_t Tick = 0; int64_t Us = 0; };
    void Run()
    {
        std::unique_lock<std::mutex> lk(M);
        while (!Quit)
        {
            if (Pending.empty())
            {
                CV.wait(lk);
                continue;
            }
            uint64_t tick = Pending.front();
            lk.unlock();
            VkSemaphoreWaitInfo wi {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
            wi.semaphoreCount = 1;
            wi.pSemaphores = &Timeline;
            wi.pValues = &tick;
            // bounded, so Stop() never waits long for a tick nobody signals
            melonDS::Vulkan::vkWaitSemaphores(Dev, &wi, 50 * 1000 * 1000ull);
            const int64_t now = MelonNano::NowUs();
            uint64_t val = 0;
            if (melonDS::Vulkan::vkGetSemaphoreCounterValue(Dev, Timeline, &val) != VK_SUCCESS)
                val = 0;
            lk.lock();
            while (!Pending.empty() && Pending.front() <= val)
            {
                Done[DonePos] = {Pending.front(), now};
                DonePos = (DonePos + 1) % kDone;
                Pending.pop_front();
            }
        }
    }
    static constexpr int kDone = 32;
    VkDevice Dev = VK_NULL_HANDLE;
    VkSemaphore Timeline = VK_NULL_HANDLE;
    std::thread Thread;
    std::mutex M;
    std::condition_variable CV;
    std::deque<uint64_t> Pending;
    uint64_t LastTracked = 0;
    Stamp Done[kDone];
    int DonePos = 0;
    bool Quit = false;
};

// A series can be started over (Renew(), see scaleGpu in the frame loop): the
// samples taken before still count until kRenewMin new ones are in, from then
// on only the new ones do. Without a Renew() nothing changes.
constexpr size_t kRenewMin = 4;
constexpr size_t kNotRenewed = SIZE_MAX;

// percentiles over the last N samples (a ring; N is small, a selection per query)
class RunningPercentile
{
public:
    explicit RunningPercentile(size_t n) : Ring(n), Scratch(n) {}
    void Add(double v)
    {
        Ring[Pos] = v;
        Pos = (Pos + 1) % Ring.size();
        if (Count < Ring.size()) Count++;
        if (Since != kNotRenewed && Since < Ring.size()) Since++;
    }
    void Renew() { Since = 0; }
    // the median of the last three samples: a level the recent frames share
    // (one stalled frame does not make it, two in a row do)
    double Recent(double def) const
    {
        if (Count < 3) return def;
        const size_t n = Ring.size();
        double a = Ring[(Pos + n - 1) % n], b = Ring[(Pos + n - 2) % n], c = Ring[(Pos + n - 3) % n];
        return std::max(std::min(a, b), std::min(std::max(a, b), c));
    }
    // the p-th percentile (0..1) of the samples, def while there are none
    double Get(double p, double def) const
    {
        if (!Count) return def;
        const size_t m = Since != kNotRenewed && Since >= kRenewMin ? std::min(Since, Count) : Count;
        if (m == Count)
            std::copy(Ring.begin(), Ring.begin() + Count, Scratch.begin());
        else
        {
            // the newest m samples
            const size_t n = Ring.size();
            for (size_t i = 0; i < m; i++)
                Scratch[i] = Ring[(Pos + n - 1 - i) % n];
        }
        size_t k = std::min(m - 1, (size_t)(p * m));
        std::nth_element(Scratch.begin(), Scratch.begin() + k, Scratch.begin() + m);
        return Scratch[k];
    }
private:
    std::vector<double> Ring;
    mutable std::vector<double> Scratch;
    size_t Pos = 0, Count = 0;
    size_t Since = kNotRenewed;     // samples added since the last Renew()
};

// RunningPercentile over the samples of the last Span frames only, for a
// series that gets a sample on some frames (a kind of frame every second
// frame): a ring of 120 such samples would reach back 240 frames and keep a
// scene that just got lighter on the old level twice as long as the mixed series
class FramePercentile
{
public:
    FramePercentile(size_t n, int64_t span) : Ring(n), Scratch(n), Span(span) {}
    void Add(int64_t frame, double v)
    {
        Ring[Pos] = {frame, v};
        Pos = (Pos + 1) % Ring.size();
        if (Count < Ring.size()) Count++;
        if (Since != kNotRenewed && Since < Ring.size()) Since++;
    }
    void Clear()
    {
        Pos = Count = 0;
        Since = kNotRenewed;
    }
    // (as RunningPercentile::Renew(); Fresh() still counts the samples from
    // before, only the figures follow the new ones)
    void Renew() { Since = 0; }
    // the samples taken within Span frames of frame (newest first)
    size_t Fresh(int64_t frame) const
    {
        size_t m = 0;
        const size_t n = Ring.size();
        while (m < Count && Ring[(Pos + n - 1 - m) % n].first > frame - Span)
            m++;
        return m;
    }
    double Get(int64_t frame, double p, double def) const
    {
        size_t m = Fresh(frame);
        if (!m) return def;
        if (Since != kNotRenewed && Since >= kRenewMin)
            m = std::min(m, Since);
        const size_t n = Ring.size();
        for (size_t i = 0; i < m; i++)
            Scratch[i] = Ring[(Pos + n - 1 - i) % n].second;
        const size_t k = std::min(m - 1, (size_t)(p * m));
        std::nth_element(Scratch.begin(), Scratch.begin() + k, Scratch.begin() + m);
        return Scratch[k];
    }
    // the median of the last three fresh samples (def with fewer)
    double Recent(int64_t frame, double def) const
    {
        if (Fresh(frame) < 3) return def;
        const size_t n = Ring.size();
        double a = Ring[(Pos + n - 1) % n].second, b = Ring[(Pos + n - 2) % n].second, c = Ring[(Pos + n - 3) % n].second;
        return std::max(std::min(a, b), std::min(std::max(a, b), c));
    }
private:
    std::vector<std::pair<int64_t, double>> Ring;
    mutable std::vector<double> Scratch;
    size_t Pos = 0, Count = 0;
    int64_t Span;
    size_t Since = kNotRenewed;     // samples added since the last Renew()
};

void OnSignal(int sig)
{
    // (lock-free atomics only: a signal handler)
    StopSignal.store(sig, std::memory_order_relaxed);
    StopRequested = true;
}

}

// Savestates taken with L+R+Select. The pad combo only asks for one; the emulation
// thread takes it at the top of the next pass of the frame loop, between two frames,
// by copying the console state into a buffer that lives across saves (the helper maps
// it and faults its first 8 MB in at the first request, so no save takes page faults).
// The 12 MB of main RAM a DS cannot reach is not copied (see NDS::DoSavestate) and the
// renderer is not reset after the save. A helper thread that only runs on otherwise
// idle cores writes the file under a temporary name in slices, syncs it, renames it
// into place and reports; a request while a write is still going is refused with a
// message, a failed write is reported with its cause. The file is the same, byte for
// byte, as the old path writes for that frame. MELONDS_SAVE_ASYNC=0 keeps the old path
// (state built and written on the emulation thread at the input point).
// RetroAchievements progress in a state (RaClient::SaveProgress: rc_client's hit
// counts and the like, a few KB): a "GORA" section of its own ahead of the console's,
// u32 version 1, u32 length, the bytes. Only while a set is loaded; a state without it
// is byte for byte what it was. Other builds skip the section (sections are found by
// their tag). NDS::DoSavestate finishes the state, so the section goes first.
static void PutRaSection(melonDS::Savestate& st, MelonNano::RaClient* ra)
{
    std::vector<uint8_t> progress;
    if (!ra || !ra->SaveProgress(progress) || progress.empty())
        return;
    st.Section("GORA");
    u32 version = 1, len = (u32)progress.size();
    st.Var32(&version);
    st.Var32(&len);
    st.VarArray(progress.data(), len);
}

// that section in a state file's bytes, read without the Savestate class (which counts
// a missing section as an error); false when the state has none or it is not whole
static bool FindRaSection(const std::vector<u8>& buf, std::vector<uint8_t>& out)
{
    out.clear();
    if (buf.size() < 0x10 || memcmp(buf.data(), "MELN", 4) != 0)
        return false;
    u32 stateLen = 0;
    memcpy(&stateLen, buf.data() + 8, 4);
    const size_t end = stateLen && stateLen <= buf.size() ? stateLen : buf.size();
    for (size_t off = 0x10; off + 16 <= end;)
    {
        u32 len = 0;
        memcpy(&len, buf.data() + off + 4, 4);
        if (len < 16 || off + len > end)
            return false;
        if (memcmp(buf.data() + off, "GORA", 4) == 0)
        {
            u32 version = 0, n = 0;
            if (len < 24)
                return false;
            memcpy(&version, buf.data() + off + 16, 4);
            memcpy(&n, buf.data() + off + 20, 4);
            if (version != 1 || 24 + (size_t)n > len)
                return false;
            out.assign(buf.data() + off + 24, buf.data() + off + 24 + n);
            return true;
        }
        off += len;
    }
    return false;
}

class StateSaver
{
public:
    static constexpr uint32_t Capacity = 32u * 1024u * 1024u;
    // the progress of RetroAchievements goes into every state taken (PutRaSection)
    MelonNano::RaClient* Ra = nullptr;
    // a state file is in place (on the writer's thread for a background write)
    std::function<void(const std::string&)> Written;

    // the old path: the state built and written here, on the emulation thread (under a
    // temporary name, synced, then renamed into place as the background write does, so a
    // power cut or a kill mid-write keeps the file there was)
    static bool SaveNow(melonDS::NDS& nds, const char* path, MelonNano::RaClient* ra = nullptr,
                        const std::function<void(const std::string&)>* written = nullptr)
    {
        const int64_t t0 = MelonNano::NowUs();
        melonDS::Savestate st;
        PutRaSection(st, ra);
        if (nds.DoSavestate(&st) && !st.Error)
        {
            const int64_t t1 = MelonNano::NowUs();
            const std::string tmp = std::string(path) + ".part";
            FILE* f = fopen(tmp.c_str(), "wb");
            bool ok = f && fwrite(st.Buffer(), 1, st.Length(), f) == st.Length();
            if (f && fflush(f) != 0) ok = false;
            if (f && fsync(fileno(f)) != 0) ok = false;
            if (f && fclose(f) != 0) ok = false;
            if (ok && rename(tmp.c_str(), path) != 0) ok = false;
            if (!ok)
                unlink(tmp.c_str());
            if (ok)
                MelonNano::UserDirs::FixMedia(path);
            if (ok && written && *written)
                (*written)(path);
            fprintf(stderr, "savestate: %s %s (%u bytes)\n", ok ? "saved" : "FAILED to save", path, st.Length());
            fprintf(stderr, "savestate: state taken in %.2f ms, written in %.1f ms on the emulation thread\n",
                    (t1 - t0) / 1000.0, (MelonNano::NowUs() - t1) / 1000.0);
            return ok;
        }
        fprintf(stderr, "savestate: FAILED to create\n");
        return false;
    }

    // The game is paused (the in-game menu, a slot save): the state is taken
    // right now, after a write still going has ended, into the buffer (made
    // ready first when this is the run's first save) and written in the
    // background; built and written here only when the buffer cannot be had.
    // TakeResult() then tells how the write went
    void TakeNow(melonDS::NDS& nds, const std::string& path)
    {
        static const bool async = [] {
            const char* e = getenv("MELONDS_SAVE_ASYNC");
            return !(e && e[0] == '0');
        }();
        for (int i = 0; i < 4000 && Busy(); i++)
            usleep(1000);
        Wanted = false;
        if (async && BufferState.load(std::memory_order_acquire) == Buffer_None)
        {
            // the first save of the run: the helper maps the buffer and faults its
            // first part in (a few ms) while the game is paused anyway
            BufferState.store(Buffer_Preparing, std::memory_order_release);
            {
                std::lock_guard<std::mutex> lock(Lock);
                PrepareJob = true;
                StartWorker();
            }
            Wake.notify_one();
        }
        for (int i = 0; async && i < 1000 && BufferState.load(std::memory_order_acquire) == Buffer_Preparing; i++)
            usleep(1000);
        double snapMs = 0.0;
        if (async && BufferState.load(std::memory_order_acquire) == Buffer_Ready && !Busy())
        {
            Path = path;
            if (Snapshot(nds, snapMs))
            {
                fprintf(stderr, "savestate: state taken in %.2f ms, writing %s\n", snapMs, path.c_str());
                return;
            }
        }
        const bool ok = SaveNow(nds, path.c_str(), Ra, &Written);
        Result.store(ok ? 1 : -1, std::memory_order_release);
    }
    // how the last save written ended, once: 1 written, -1 failed, 0 nothing new
    int TakeResult() { return Result.exchange(0, std::memory_order_acq_rel); }
    // A write still going ends as fast as it can: the writer leaves the idle level now,
    // set from here, because on a busy system (a shutdown) the writer itself may not get
    // a core for a long time to find out that it is waited for
    void Hurry()
    {
        Urgent.store(true, std::memory_order_release);
        if (Worker.joinable())
        {
            sched_param normal = {};
            pthread_setschedparam(Worker.native_handle(), SCHED_OTHER, &normal);
        }
    }
    bool Busy() const { return Writing.load(std::memory_order_acquire); }

    // L+R+Select seen (input point of the frame loop): the state is taken at the
    // top of the next pass of the loop
    void Request(const char* path)
    {
        if (Wanted)
            return;
        if (Busy())
        {
            fprintf(stderr, "savestate: the previous save is still being written, %s not taken\n", path);
            return;
        }
        Path = path;
        Wanted = true;
        WaitedPasses = 0;
        if (BufferState.load(std::memory_order_acquire) == Buffer_None)
        {
            // the first save: the helper maps the buffer and faults in its first
            // part now, so the copy in the frame loop takes no page faults either
            BufferState.store(Buffer_Preparing, std::memory_order_release);
            std::lock_guard<std::mutex> lock(Lock);
            PrepareJob = true;
            StartWorker();
            Wake.notify_one();
        }
    }

    // Top of the frame loop: the frame before is complete and the next one not
    // started, ahead of the wait for a scanout slot and of the pacer's sleep, so
    // the copy uses time the loop would wait anyway
    void TakeRequested(melonDS::NDS& nds)
    {
        if (!Wanted)
            return;
        const int state = BufferState.load(std::memory_order_acquire);
        if (state == Buffer_Preparing && ++WaitedPasses < kMaxWaitPasses)
            return;     // taken at a later pass, once the buffer is ready
        Wanted = false;
        double snapMs = 0.0;
        if (state == Buffer_Ready && Snapshot(nds, snapMs))
            fprintf(stderr, "savestate: state taken in %.2f ms, writing %s\n", snapMs, Path.c_str());
        else
        {
            const bool ok = SaveNow(nds, Path.c_str(), Ra, &Written);
            Result.store(ok ? 1 : -1, std::memory_order_release);
        }
    }

    // before the console goes away: a save asked for is taken and every write ends
    // (the exit waits for it: a write still going leaves the idle level and its pauses,
    // which a busy shutdown would otherwise stretch past init's patience)
    void Finish(melonDS::NDS& nds)
    {
        for (int i = 0; Wanted && i < 2000 && BufferState.load(std::memory_order_acquire) == Buffer_Preparing; i++)
            usleep(1000);
        WaitedPasses = kMaxWaitPasses;
        TakeRequested(nds);
        Hurry();
        if (!Worker.joinable())
            return;
        {
            std::lock_guard<std::mutex> lock(Lock);
            Quit = true;
        }
        Wake.notify_one();
        Worker.join();
    }

    ~StateSaver()
    {
        if (Worker.joinable())
        {
            {
                std::lock_guard<std::mutex> lock(Lock);
                Quit = true;
            }
            Wake.notify_one();
            Worker.join();
        }
        if (Buffer)
            munmap(Buffer, Capacity);
    }

private:

    // False when the state does not fit or the buffer cannot be mapped (the
    // caller then takes the old path)
    bool Snapshot(melonDS::NDS& nds, double& snapMs)
    {
        const int64_t t0 = MelonNano::NowUs();
        uint32_t len = 0;
        {
            melonDS::Savestate st(Buffer, Capacity, true);
            st.AllowDeferred = true;
            st.KeepRenderer = true;
            PutRaSection(st, Ra);
            if (st.Error || !nds.DoSavestate(&st) || st.Error)
                return false;
            len = st.Length();
            Tail = st.Deferred;
        }
        snapMs = (MelonNano::NowUs() - t0) / 1000.0;
        {
            std::lock_guard<std::mutex> lock(Lock);
            WritePath = Path;
            Length = len;
            Writing.store(true, std::memory_order_release);
            Pending = true;
            StartWorker();
        }
        Wake.notify_one();
        return true;
    }

    void StartWorker()
    {
        if (!Worker.joinable())
            Worker = std::thread([this] { Run(); });
    }

    // the buffer, with the part every state fills faulted in (the 4 MB of main RAM
    // and the rest of a DS state; the deferred block is never written to it)
    void Prepare()
    {
        void* p = mmap(nullptr, Capacity, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED)
        {
            fprintf(stderr, "savestate: no memory for the save buffer (%s), saving on the emulation thread\n", strerror(errno));
            BufferState.store(Buffer_Failed, std::memory_order_release);
            return;
        }
        memset(p, 0, PrefaultBytes);
        Buffer = static_cast<uint8_t*>(p);
        BufferState.store(Buffer_Ready, std::memory_order_release);
    }

    void Run()
    {
        pthread_setname_np(pthread_self(), "melonds-statesave");
        // only when a core is otherwise idle: the frame loop and the GPU workers go first
        sched_param idle = {};
        if (sched_setscheduler(0, SCHED_IDLE, &idle) != 0)
            setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 19);
        std::unique_lock<std::mutex> lock(Lock);
        for (;;)
        {
            Wake.wait(lock, [this] { return Pending || PrepareJob || Quit; });
            if (PrepareJob)
            {
                PrepareJob = false;
                lock.unlock();
                Prepare();
                lock.lock();
                continue;
            }
            if (!Pending) return;
            Pending = false;
            const std::string path = WritePath;
            const uint32_t len = Length;
            lock.unlock();
            WriteOut(path, len);
            Writing.store(false, std::memory_order_release);
            lock.lock();
        }
    }

    // the state as three pieces: the buffer up to the deferred block, the block
    // straight from the console's memory, the rest of the buffer
    void WriteOut(const std::string& path, uint32_t len)
    {
        const int64_t t0 = MelonNano::NowUs();
        const std::string tmp = path + ".part";
        const char* fail = nullptr;
        int err = 0;
        int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
        if (fd < 0) { fail = "create"; err = errno; }
        const uint32_t tailEnd = Tail.Source ? Tail.Offset + Tail.Length : 0;
        uint32_t done = 0;
        while (!fail && done < len)
        {
            const uint8_t* from = Buffer + done;
            uint32_t want = len - done;
            if (Tail.Source && done < Tail.Offset)
                want = Tail.Offset - done;
            else if (Tail.Source && done < tailEnd)
            {
                from = Tail.Source + (done - Tail.Offset);
                want = tailEnd - done;
            }
            // in slices with a pause between them, so the copy into the page
            // cache and the file system work never take a whole core for long
            // (the run is ending and waits for it: at the normal level, no pause)
            if (want > Slice) want = Slice;
            const bool urgent = Urgent.load(std::memory_order_acquire);
            if (urgent && !Hurried)
            {
                Hurried = true;
                sched_param normal = {};
                sched_setscheduler(0, SCHED_OTHER, &normal);
                setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 0);
            }
            if (done && SlicePauseUs && !urgent) usleep(SlicePauseUs);
            const ssize_t n = write(fd, from, want);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { fail = "write"; err = n < 0 ? errno : ENOSPC; break; }
            done += (uint32_t)n;
        }
        if (!fail && fsync(fd) != 0) { fail = "sync"; err = errno; }
        if (fd >= 0 && close(fd) != 0 && !fail) { fail = "close"; err = errno; }
        if (!fail && rename(tmp.c_str(), path.c_str()) != 0) { fail = "rename"; err = errno; }
        if (fail)
        {
            unlink(tmp.c_str());
            fprintf(stderr, "savestate: FAILED to save %s (%s: %s)\n", path.c_str(), fail, strerror(err));
            Result.store(-1, std::memory_order_release);
            return;
        }
        MelonNano::UserDirs::FixMedia(path);
        if (Written)
            Written(path);
        Result.store(1, std::memory_order_release);
        fprintf(stderr, "savestate: saved %s (%u bytes)\n", path.c_str(), len);
        fprintf(stderr, "savestate: written in the background in %.1f ms\n", (MelonNano::NowUs() - t0) / 1000.0);
    }

    enum { Buffer_None, Buffer_Preparing, Buffer_Ready, Buffer_Failed };
    static constexpr uint32_t PrefaultBytes = 8u * 1024u * 1024u;
    static constexpr int kMaxWaitPasses = 60;       // a second: then the old path
    static constexpr uint32_t Slice = 256u * 1024u;
    static constexpr uint32_t SlicePauseUs = 2000;
    uint8_t* Buffer = nullptr;
    melonDS::Savestate::DeferredBlock Tail;
    std::thread Worker;
    std::mutex Lock;
    std::condition_variable Wake;
    std::atomic<bool> Writing{false};
    std::atomic<bool> Urgent{false};    // Finish(): the run waits for the write
    bool Hurried = false;               // (the writer's own: it left the idle level)
    std::atomic<int> Result{0};
    bool Pending = false;
    bool Quit = false;
    std::atomic<int> BufferState{Buffer_None};
    bool PrepareJob = false;
    bool Wanted = false;
    int WaitedPasses = 0;
    std::string Path;
    std::string WritePath;
    uint32_t Length = 0;
};

namespace MelonNano
{
void SignalStop()
{
    ConsoleStopped.store(true, std::memory_order_relaxed);
    StopRequested = true;
}
bool Verbose() { return VerboseLog; }
void QueueSave(const u8* data, u32 len)
{
    if (SavesOn && data && len)
        Saves.Queue(data, len);
}
}

// A savestate file into the console: the whole console restored (the JIT keeps
// the code that still matches, the renderer starts over, see NDS::DoSavestate).
// The load at start (--load-state) and the menu's slots both come here. raProgress,
// when given, gets the state's RetroAchievements section (empty when it has none)
static bool LoadStateFile(melonDS::NDS& nds, const std::string& path, std::vector<uint8_t>* raProgress = nullptr)
{
    // a state of the other console (DS or DSi, System > Console) is never loaded: melonDS
    // would refuse it too, this says why
    if (const int held = MelonNano::Dsi::StateConsole(path); held >= 0 && held != (nds.ConsoleType == 1 ? 1 : 0))
    {
        fprintf(stderr, "savestate: %s holds a %s state, this game runs on a %s: not loaded\n", path.c_str(),
                held == 1 ? "DSi" : "DS", nds.ConsoleType == 1 ? "DSi" : "DS");
        return false;
    }
    FILE* f = fopen(path.c_str(), "rb");
    std::vector<u8> buf;
    if (f)
    {
        fseek(f, 0, SEEK_END);
        long len = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (len > 0)
        {
            buf.resize((size_t)len);
            if (fread(buf.data(), 1, buf.size(), f) != buf.size())
                buf.clear();
        }
        fclose(f);
    }
    bool ok = false;
    if (!buf.empty())
    {
        if (raProgress)
            FindRaSection(buf, *raProgress);
        melonDS::Savestate st(buf.data(), (u32)buf.size(), false);
        ok = !st.Error && nds.DoSavestate(&st) && !st.Error;
    }
    fprintf(stderr, "savestate: %s %s\n", ok ? "loaded" : "FAILED to load", path.c_str());
    // (a state saved on another console: this console's own wireless address, WirelessIdentity.h)
    if (ok)
        MelonNano::WirelessIdentity::KeepConsoleAddress(nds);
    return ok;
}

// The game's own title from its cartridge banner, for the menu, named exactly
// as the home names the game (gammaos-nano reads the same banner the same way,
// so the list and the menu agree). Nothing when the cartridge header's CRC or
// its logo CRC is wrong, the banner lies outside the ROM, its version is not
// 1 to 3, or its CRC is wrong: the menu then shows the file's name. The
// titles are tried in the order English, Japanese, French, German, Italian,
// Spanish, the first that gives a name wins. A banner title is the name, often
// a second line that goes on with it, and the publisher on the last line: the
// lines are trimmed, empty ones left out, the last one dropped when there are
// several, the rest joined by a space, and the name cut at 120 bytes
static std::string BannerTitle(const melonDS::NDSCart::CartCommon* cart)
{
    constexpr u32 kHeader = 0x200, kBanner = 0x840, kMaxOffset = 512u << 20;
    const u8* rom = cart ? cart->GetROM() : nullptr;
    const u32 len = cart ? cart->GetROMLength() : 0;
    if (!rom || len < kHeader + kBanner)
        return "";
    // the DS checksum: CRC-16, the reflected 0x8005 polynomial, from 0xFFFF
    auto crc16 = [](const u8* p, u32 n)
    {
        u16 c = 0xFFFF;
        for (u32 i = 0; i < n; i++)
        {
            c ^= p[i];
            for (int b = 0; b < 8; b++)
                c = (c & 1) ? (u16)((c >> 1) ^ 0xA001) : (u16)(c >> 1);
        }
        return c;
    };
    auto le16 = [](const u8* p) { return (u16)(p[0] | (p[1] << 8)); };
    if (le16(rom + 0x15E) != crc16(rom, 0x15E) || le16(rom + 0x15C) != 0xCF56)
        return "";
    const u32 off = rom[0x68] | (rom[0x69] << 8) | (rom[0x6A] << 16) | ((u32)rom[0x6B] << 24);
    if (off < kHeader || off > kMaxOffset || (u64)off + kBanner > len)
        return "";
    const u8* banner = rom + off;
    const int version = le16(banner) & 0xFF;
    if (version < 1 || version > 3 || le16(banner + 2) != crc16(banner + 0x20, 0x820))
        return "";
    static const int order[6] = {1, 0, 2, 3, 4, 5};
    for (int lang : order)
    {
        // the title as UTF-8, up to its first zero (a surrogate without its pair is left out)
        const u8* t = banner + 0x240 + lang * 0x100;
        std::string text;
        for (int i = 0; i + 1 < 0x100; i += 2)
        {
            uint32_t c = le16(t + i);
            if (c == 0)
                break;
            if (c >= 0xD800 && c <= 0xDBFF && i + 3 < 0x100)
            {
                const uint32_t low = le16(t + i + 2);
                if (low < 0xDC00 || low > 0xDFFF)
                    continue;
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                i += 2;
            }
            else if (c >= 0xDC00 && c <= 0xDFFF)
                continue;
            if (c < 0x80)
                text += (char)c;
            else if (c < 0x800)
            {
                text += (char)(0xC0 | (c >> 6));
                text += (char)(0x80 | (c & 0x3F));
            }
            else if (c < 0x10000)
            {
                text += (char)(0xE0 | (c >> 12));
                text += (char)(0x80 | ((c >> 6) & 0x3F));
                text += (char)(0x80 | (c & 0x3F));
            }
            else
            {
                text += (char)(0xF0 | (c >> 18));
                text += (char)(0x80 | ((c >> 12) & 0x3F));
                text += (char)(0x80 | ((c >> 6) & 0x3F));
                text += (char)(0x80 | (c & 0x3F));
            }
        }
        // its lines, trimmed, the empty ones left out
        std::vector<std::string> lines;
        std::string cur;
        auto keep = [&]()
        {
            size_t a = 0, b = cur.size();
            while (a < b && (unsigned char)cur[a] <= ' ')
                a++;
            while (b > a && (unsigned char)cur[b - 1] <= ' ')
                b--;
            if (b > a)
                lines.push_back(cur.substr(a, b - a));
            cur.clear();
        };
        for (char ch : text)
        {
            if (ch == '\n')
                keep();
            else if (ch != '\r')
                cur += ch;
        }
        keep();
        if (lines.empty())
            continue;
        if (lines.size() >= 2)
            lines.pop_back();
        std::string name;
        for (size_t i = 0; i < lines.size(); i++)
            name += (i ? " " : "") + lines[i];
        if (name.size() > 120)
            name.resize(120);
        return name;
    }
    return "";
}

// ---- DSi mode (DsiMode.h) ----
// stderr for command-line runs, and the log, where a session's lines go (it has no console)
static void ConsoleNote(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void ConsoleNote(const char* fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", line);
    __android_log_write(ANDROID_LOG_INFO, "melonds-nano", line);
}

// What the launch decides about the console before it is made: a DS as always, or a
// DSi for a title that needs one (System > Console), and the player's files for it
struct ConsolePlan
{
    MelonNano::Dsi::Title Title;            // the header's (Valid false: not known before the unpack)
    MelonNano::Dsi::Choice Choice = MelonNano::Dsi::Choice::Auto;
    bool Dsi = false;                       // the console is a DSi
    bool FilesReady = false;                // DSi: every file the title needs is there
    bool Loaded = false;                    // DSi: the console holds them (MakeDsiConsole, DsiStart)
    std::string Problem;                    // DSi: why the files that are there could not be used
    bool MenuBoot = false;                  // DSi: DSiWare started through the system menu (DsiMode.h, MenuStart)
    bool DsBios = false;                    // DS: the player's BIOS files (System > DS BIOS files)
    bool DsBiosAsked = false;               // the setting itself, whether or not the files were there
    MelonNano::Dsi::Files Files;
    std::string Notice;                     // the overlay's: a DSi asked for, a DS running
};

static MelonNano::Dsi::OwnerFn OwnerSettings(bool userLayout)
{
    if (!userLayout)
        return {};
    return [](melonDS::Firmware& fw) { ApplyFirmwareSettings(fw); };
}

// rom, romlen: the game as MapGame() gave it (an archive not unpacked yet: a stand-in,
// whose header is looked at inside the archive)
static ConsolePlan PlanConsole(const std::string& romPath, const u8* rom, u32 romlen)
{
    namespace Dsi = MelonNano::Dsi;
    ConsolePlan plan;
    plan.Choice = Dsi::ReadChoice();
    if (rom && romlen >= 0x240)
        plan.Title = Dsi::ReadTitle(rom, romlen);
    else if (MelonNano::RomArchive::IsArchive(romPath))
    {
        std::vector<uint8_t> head, tmd;
        const std::string archive = MelonNano::UserDirs::BackingPath(romPath);
        MelonNano::RomArchive::Peek(archive, MelonNano::RomArchive::CacheDir(MelonNano::UserDirs::PrivateRoot()), head, 0x240,
                                    &tmd);
        if (head.size() >= 0x240)
            plan.Title = Dsi::ReadTitle(head.data(), head.size());
        else if (tmd.size() >= 0x194 && ((tmd[0x18C] << 24) | (tmd[0x18D] << 16) | (tmd[0x18E] << 8) | tmd[0x18F]) == 0x00030004)
        {
            // a DSiWare download whose content the first step did not reach: its title metadata says enough
            plan.Title.Valid = true;
            plan.Title.UnitCode = 0x03;
            plan.Title.TidHigh = 0x00030004;
            plan.Title.TidLow = (uint32_t)((tmd[0x190] << 24) | (tmd[0x191] << 16) | (tmd[0x192] << 8) | tmd[0x193]);
        }
    }
    plan.Dsi = Dsi::WantsDsi(plan.Choice, plan.Title);
    // (MELONDS_NANO_DS_BIOS=0|1 in place of the setting: tests)
    const char* dsBiosEnv = getenv("MELONDS_NANO_DS_BIOS");
    const bool dsBios = dsBiosEnv && dsBiosEnv[0] ? dsBiosEnv[0] == '1'
                                                  : MelonNano::Settings::GetBool(MelonNano::Settings::Key::DsBios, false);
    if (plan.Dsi || dsBios)
    {
        Dsi::MakeBiosDir();
        plan.Files = Dsi::Scan(Dsi::BiosDir());
    }
    if (plan.Dsi)
    {
        plan.FilesReady = Dsi::DsiReady(plan.Files, plan.Title);
        if (!plan.FilesReady && !plan.Title.DsiOnly())
        {
            // DSi asked for a game a DS runs: it runs on a DS, and says why
            ConsoleNote("console: DSi mode asked for, but %s missing from %s: running in DS mode",
                    Dsi::MissingList(plan.Files, plan.Title).c_str(), Dsi::BiosDir().c_str());
            plan.Dsi = false;
            plan.Notice = "NO DSI FILES:\nRUNNING AS DS";
        }
    }
    // DSiWare starts through the system menu (DsiMode.h): only so does it reach its saves.
    // MELONDS_NANO_DSI_DIRECT=1 (tests) boots it directly instead, and says its saves are
    // not kept then, so no progress is lost unknowingly
    if (plan.Dsi && plan.Title.DsiWare())
    {
        const char* direct = getenv("MELONDS_NANO_DSI_DIRECT");
        plan.MenuBoot = !(direct && direct[0] == '1');
        if (!plan.MenuBoot)
        {
            plan.Notice = "DSIWARE SAVES\nNOT KEPT YET";
            ConsoleNote("console: DSiWare started directly: it does not reach its saves in the NAND, progress is not kept");
        }
    }
    plan.DsBios = !plan.Dsi && dsBios && !plan.Files.Bios9.empty() && !plan.Files.Bios7.empty();
    plan.DsBiosAsked = dsBios;
    if (!plan.Dsi && dsBios && !plan.DsBios)
        ConsoleNote("console: DS BIOS files asked for, but the pair is not in %s: the built-in BIOS runs",
                Dsi::BiosDir().c_str());
    static const char* const kChoice[3] = {"Auto", "DS", "DSi"};
    ConsoleNote("console: %s (System > Console %s; %s unit code %d, title %08x%08x%s)%s", plan.Dsi ? "DSi" : "DS",
            kChoice[(int)plan.Choice], plan.Title.Valid ? plan.Title.Code.c_str() : "header not known,",
            plan.Title.UnitCode, plan.Title.TidHigh, plan.Title.TidLow, plan.Title.DsiWare() ? ", DSiWare" : "",
            plan.Dsi && !plan.FilesReady ? ", files missing: the screen asks for them" : "");
    return plan;
}

// The DSi console. Without the player's files (the screen asks for them before the
// first frame, DsiStart) it is made on the built-in DSi BIOS and a generated firmware,
// which nothing runs on
static std::unique_ptr<NDS> MakeDsiConsole(ConsolePlan& plan, double sampleRate, bool userLayout)
{
    DSiArgs args {};
#ifdef JIT_ENABLED
    args.JIT = JITArgs();
    if (const char* fm = getenv("MELONDS_FASTMEM"); fm && fm[0] == '0')
        args.JIT->FastMemory = false;
#else
    args.JIT = std::nullopt;
#endif
    args.OutputSampleRate = sampleRate;
    // the DSi's DSP: melonDS's high level versions of the programs games load into it
    // (AAC, G711, graphics), the low level emulation of the DSP for any other (melonDS's
    // own default; MELONDS_NANO_DSI_DSP=lle: always the low level one, tests)
    const char* dspEnv = getenv("MELONDS_NANO_DSI_DSP");
    args.DSPHLE = !(dspEnv && !strcmp(dspEnv, "lle"));
    // (the first DSi start copies the NAND dump: on its screen, DsiStart, not here)
    const bool copyFirst = !plan.Files.Nand.empty() && !MelonNano::Dsi::WorkingNandMade(plan.Files.Nand);
    if (plan.FilesReady && !copyFirst)
    {
        plan.Loaded = MelonNano::Dsi::LoadDsiFiles(plan.Files, plan.Title, args, OwnerSettings(userLayout), &plan.Problem);
        if (!plan.Loaded)
        {
            ConsoleNote("console: the DSi files could not be used: %s", plan.Problem.c_str());
            plan.FilesReady = false;
        }
    }
    if (!plan.Loaded)
    {
        args.ARM9iBIOS = std::make_unique<DSiBIOSImage>(FreeBIOSGetTwlArm9());
        args.ARM7iBIOS = std::make_unique<DSiBIOSImage>(FreeBIOSGetTwlArm7());
        args.Firmware = Firmware(1);
    }
    return std::make_unique<DSi>(std::move(args), nullptr);
}

// Between the cartridge's parse and its insertion: the DSi's missing files asked for
// (their screen), DSiWare installed into the NAND. False: the game does not start.
static bool DsiStart(NDS& nds, const NDSCart::CartCommon& cart, ConsolePlan& plan,
                     const MelonNano::UnpackScreen::Panels& panels, const std::string& romPath, bool userLayout)
{
    namespace Dsi = MelonNano::Dsi;
    const Dsi::Title real = Dsi::ReadTitle(cart.GetROM(), cart.GetROMLength());
    if (nds.ConsoleType != 1)
    {
        if (!plan.Title.Valid && Dsi::WantsDsi(plan.Choice, real))
        {
            // (its header could not be read inside the archive before it was unpacked)
            ConsoleNote("console: %s turns out to need a DSi now that it is unpacked: start it again",
                    real.Code.c_str());
            return false;
        }
        return true;
    }
    DSi& dsi = static_cast<DSi&>(nds);
    std::string shown = BannerTitle(&cart);
    if (shown.empty())
        shown = MelonNano::UserDirs::RomBase();
    while (!plan.Loaded)
    {
        // the files asked for while one is missing (or could not be used)
        if (!plan.FilesReady)
        {
            if (MelonNano::BiosScreen::Run(panels, real, shown, plan.Files, plan.Problem, StopRequested) !=
                MelonNano::BiosScreen::Outcome::Ready)
                return false;
            plan.FilesReady = true;
        }
        // the first DSi start: the NAND dump copied, its progress on the screen
        if (!plan.Files.Nand.empty() && !Dsi::WorkingNandMade(plan.Files.Nand) &&
            !MelonNano::BiosScreen::Prepare(panels, shown, plan.Files.Nand, StopRequested, &plan.Problem))
        {
            ConsoleNote("console: the NAND could not be copied: %s", plan.Problem.c_str());
            plan.FilesReady = false;
            continue;
        }
        plan.Loaded = Dsi::PutDsiFiles(dsi, plan.Files, real, OwnerSettings(userLayout), &plan.Problem);
        if (!plan.Loaded)
        {
            ConsoleNote("console: the DSi files could not be used: %s", plan.Problem.c_str());
            plan.FilesReady = false;
        }
    }
    if (real.Valid)
        plan.Title = real;
    if (real.DsiWare())
    {
        const std::string backing = MelonNano::UserDirs::BackingPath(romPath);
        const bool archived = MelonNano::RomArchive::IsArchive(backing);
        const std::string game = archived ? MelonNano::RomArchive::Cached(backing, MelonNano::RomArchive::CacheDir(
                                                                                    MelonNano::UserDirs::PrivateRoot()))
                                          : backing;
        // (the title metadata kept next to the game: an archive's tmd.N, a NAND title's own)
        const std::string tmd = MelonNano::RomArchive::TmdOf(game);
        std::string why;
        bool madeTmd = false;
        if (game.empty() || !Dsi::InstallTitle(dsi, game, tmd, real, &why, &madeTmd))
        {
            ConsoleNote("console: DSiWare %s cannot start: %s", real.Code.c_str(),
                    game.empty() ? "its unpacked game is not in the cache" : why.c_str());
            return false;
        }
        // through the system menu, its cursor on the title (DsiMode.h); never for a title
        // installed with title metadata made here (the menu would not list it, and A would
        // start whatever its cursor is on)
        if (plan.MenuBoot && madeTmd)
        {
            ConsoleNote("console: %s was installed without its own title metadata: started directly, its saves not reached",
                        real.Code.c_str());
            plan.MenuBoot = false;
        }
        if (plan.MenuBoot && !(Dsi::HasSystemMenu(dsi) && Dsi::PointMenuAt(dsi, real)))
        {
            ConsoleNote("console: the NAND has no system menu to start %s through: started directly, its saves not reached",
                        real.Code.c_str());
            plan.MenuBoot = false;
        }
    }
    else
        plan.MenuBoot = false;
    return true;
}

// The check that a slot saved and loaded goes on exactly as the run it was
// saved from (MELONDS_NANO_STATEHASH=<frames>): after each of that many
// frames following a slot save or load (or a state loaded at the start), one
// line of hashes, region by region, so a mismatch names where it is: "ram"
// (main RAM) and "vram" (banks A-D) as before, then main RAM in 16 parts of
// 256 KB (mc), shared WRAM, ARM7 WRAM, the ARM9's ITCM and DTCM, each VRAM
// bank A-I, palette, OAM, both CPUs' registers, the interrupt registers, the
// timers' reload and control, the cartridge's save memory and the cheats
// the Action Replay engine runs. A display capture the core still holds back
// is hashed as it will land, without landing it (the run is not changed)
static uint64_t HashBytes(uint64_t h, const void* data, size_t len)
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

// A game's print for a dual session over the network (DualNet.h): its length, its header and
// 4 KB of every MB, enough to tell two dumps or two hacks of a game apart without reading it all
// (DualStart::Print: the file search for the other game of a pair reads the same pieces)
static uint64_t RomPrint(const u8* rom, u32 len)
{
    return MelonNano::DualStart::Print(rom, len);
}

static void PrintStateHash(melonDS::NDS& nds, const char* what, int k)
{
    constexpr uint64_t seed = 0xCBF29CE484222325ull;
    u32 hoff = 0, hlen = 0;
    // (a dual session hashes its second DS on that DS's thread)
    static thread_local std::vector<u8> held, under;
    const bool peek = nds.GPU.PeekCaptureHold(hoff, hlen, held);
    if (peek)
    {
        under.assign(nds.MainRAM + hoff, nds.MainRAM + hoff + hlen);
        memcpy(nds.MainRAM + hoff, held.data(), hlen);
    }
    const size_t mainLen = (size_t)nds.MainRAMMask + 1;
    const uint64_t ram = HashBytes(seed, nds.MainRAM, mainLen);
    uint32_t parts[16];
    for (int i = 0; i < 16; i++)
        parts[i] = (uint32_t)HashBytes(seed, nds.MainRAM + mainLen / 16 * i, mainLen / 16);
    if (peek)
        memcpy(nds.MainRAM + hoff, under.data(), hlen);
    melonDS::GPU& g = nds.GPU;
    uint64_t vram = seed;
    vram = HashBytes(vram, g.VRAM_A, sizeof(g.VRAM_A));
    vram = HashBytes(vram, g.VRAM_B, sizeof(g.VRAM_B));
    vram = HashBytes(vram, g.VRAM_C, sizeof(g.VRAM_C));
    vram = HashBytes(vram, g.VRAM_D, sizeof(g.VRAM_D));
    auto h32 = [&](const void* d, size_t n) { return (uint32_t)HashBytes(seed, d, n); };
    struct Regs { u32 R9[17], R7[17]; u32 Irq[8]; u16 Tmr[16]; } regs {};
    memcpy(regs.R9, nds.ARM9.R, sizeof(nds.ARM9.R));
    regs.R9[16] = nds.ARM9.CPSR;
    memcpy(regs.R7, nds.ARM7.R, sizeof(nds.ARM7.R));
    regs.R7[16] = nds.ARM7.CPSR;
    regs.Irq[0] = nds.IME[0]; regs.Irq[1] = nds.IME[1]; regs.Irq[2] = nds.IE[0]; regs.Irq[3] = nds.IE[1];
    regs.Irq[4] = nds.IF[0]; regs.Irq[5] = nds.IF[1]; regs.Irq[6] = nds.IE2; regs.Irq[7] = nds.IF2;
    for (int i = 0; i < 8; i++)
    {
        regs.Tmr[i * 2] = nds.Timers[i].Reload;
        regs.Tmr[i * 2 + 1] = nds.Timers[i].Cnt;
    }
    uint64_t cheat = seed;
    for (const melonDS::ARCode& c : nds.AREngine.Cheats)
    {
        const uint8_t on = c.Enabled ? 1 : 0;
        cheat = HashBytes(cheat, &on, 1);
        cheat = HashBytes(cheat, c.Code.data(), c.Code.size() * sizeof(u32));
    }
    const u8* sav = nds.NDSCartSlot.GetSaveMemory();
    const u32 savLen = nds.NDSCartSlot.GetSaveMemoryLength();
    char mc[16 * 5 + 1];
    for (int i = 0; i < 16; i++)
        snprintf(mc + i * 5, 6, "%04x%s", parts[i] & 0xFFFF, i < 15 ? "," : "");
    printf("statehash %s +%d ram %016llx vram %016llx | mc %s sw %08x a7 %08x itcm %08x dtcm %08x"
           " vA %08x vB %08x vC %08x vD %08x vE %08x vF %08x vG %08x vH %08x vI %08x pal %08x oam %08x"
           " cpu9 %08x cpu7 %08x irq %08x tmr %08x sav %08x cht %08x n%zu\n",
           what, k, (unsigned long long)ram, (unsigned long long)vram, mc,
           h32(nds.SharedWRAM, nds.SharedWRAMSize), h32(nds.ARM7WRAM, nds.ARM7WRAMSize),
           h32(nds.ARM9.ITCM, melonDS::ITCMPhysicalSize), h32(nds.ARM9.DTCM, melonDS::DTCMPhysicalSize),
           h32(g.VRAM_A, sizeof(g.VRAM_A)), h32(g.VRAM_B, sizeof(g.VRAM_B)), h32(g.VRAM_C, sizeof(g.VRAM_C)),
           h32(g.VRAM_D, sizeof(g.VRAM_D)), h32(g.VRAM_E, sizeof(g.VRAM_E)), h32(g.VRAM_F, sizeof(g.VRAM_F)),
           h32(g.VRAM_G, sizeof(g.VRAM_G)), h32(g.VRAM_H, sizeof(g.VRAM_H)), h32(g.VRAM_I, sizeof(g.VRAM_I)),
           h32(g.Palette, sizeof(g.Palette)), h32(g.OAM, sizeof(g.OAM)),
           h32(regs.R9, sizeof(regs.R9)), h32(regs.R7, sizeof(regs.R7)), h32(regs.Irq, sizeof(regs.Irq)),
           h32(regs.Tmr, sizeof(regs.Tmr)), sav && savLen ? h32(sav, savLen) : 0u, (uint32_t)cheat,
           nds.AREngine.Cheats.size());
    if (nds.ConsoleType == 1)
    {
        // a DSi's own memory, on a line of its own so a DS's lines stay as they were:
        // its new shared WRAM, banks A, B and C
        melonDS::DSi& dsi = static_cast<melonDS::DSi&>(nds);
        printf("statehash %s +%d dsi nwA %08x nwB %08x nwC %08x ram16 %016llx\n", what, k, h32(dsi.NWRAM_A, dsi.NWRAMSize),
               h32(dsi.NWRAM_B, dsi.NWRAMSize), h32(dsi.NWRAM_C, dsi.NWRAMSize),
               (unsigned long long)HashBytes(seed, nds.MainRAM, melonDS::MainRAMMaxSize));
    }
}

// The frame about to run takes a display capture that has its 3D and, as source B, the very
// bank it writes: the capture of the frame before (DualStart.h NoteFrame: a game that does so
// most of the time is too heavy for a session by inputs)
static bool CaptureOverCapture(melonDS::NDS& nds)
{
    const u32 cnt = nds.GPU.CaptureCnt;
    if (!(cnt & (1u << 31)))
        return false;
    const u32 mode = (cnt >> 29) & 0x3;
    const u32 dispcnt = nds.GPU.GPU2D_A.DispCnt;
    const bool threeD = mode != 1 && ((cnt & (1u << 24)) || (dispcnt & (1u << 3)));
    const bool fromVram = mode != 0 && !(cnt & (1u << 25));
    return threeD && fromVram && ((dispcnt >> 18) & 0x3) == ((cnt >> 16) & 0x3);
}

// The run that ends asked for the next one in this process (a two-player session from the
// Netplay page begins or ends, DualStart.h), and the console is not powering off
static bool NextRunInPlace()
{
    return MelonNano::DualStart::RelaunchArmed() && !MelonNano::Session::PoweringOff() && !MelonNano::Session::PowerOffStop();
}

// One run of the game, from the options to the teardown: what a launch of the program does.
// main runs it again in this process when the run asked for that (NextRunInPlace).
static int RunGame(int argc, char** argv)
{
    // (the time to the first frame on the panels is told from here)
    const int64_t tProcessUs = MelonNano::NowUs();
    Options opt;
    if (!ParseOptions(argc, argv, opt))
    {
        Usage();
        return 1;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);

    // throughput measurement: no pacing, no audio, the newest frame shown (see the top)
    const char* uncappedEnv = getenv("MELONDS_NANO_UNCAPPED");
    const bool uncapped = uncappedEnv && uncappedEnv[0] == '1';
    if (uncapped)
    {
        fprintf(stderr, "melonds-nano: uncapped, frames run back to back, audio dropped, the newest frame shown\n");
        opt.Audio = false;
    }

    signal(SIGINT, OnSignal);
    signal(SIGTERM, OnSignal);
    signal(SIGHUP, OnSignal);
    // (a crash puts the GPU bus vote setting back first: GpuBusHold.h)
    MelonNano::GpuBusHold::InstallCrashRestore();
    // (a share a killed fast forward left clamped goes back; a crash in one puts it back)
    MelonNano::FastForwardSched::StartOfRun();

    // ---- session, folders, settings ----
    MelonNano::Session::Begin(opt.Session, opt.UserLayout);
    // (a session: the system's power off stops the game as SIGTERM does, autosave and all)
    MelonNano::Session::WatchShutdown([]
    {
        StopSignal.store(SIGTERM, std::memory_order_relaxed);
        StopRequested = true;
    });
    // RG52 Mini: the normal-Android host (MelonDsSf, a system app that cannot signal this root
    // process) asks for the same stop, autosave and all, with sys.gammaos.melonds_nano.quit=1
    // when the system takes it away mid-game. Once a process, like the shutdown watch.
    if (opt.Session)
    {
        static std::atomic<bool> quitWatch {false};
        if (!quitWatch.exchange(true))
            std::thread([]
            {
                pthread_setname_np(pthread_self(), "mn-quit");
                sched_param sp {};
                sched_setscheduler(0, SCHED_OTHER, &sp);
                for (;;)
                {
                    usleep(250 * 1000);
                    if (MelonNano::GetProp("sys.gammaos.melonds_nano.quit") != "1")
                        continue;
                    MelonNano::SetProp("sys.gammaos.melonds_nano.quit", "0");
                    fprintf(stderr, "session: the host asked to quit: saving and closing the game\n");
                    StopSignal.store(SIGTERM, std::memory_order_relaxed);
                    StopRequested = true;
                }
            }).detach();
    }
    const bool userLayout = MelonNano::Session::UserLayout();
    // However main ends from here on: the settings on disk, the performance mode put
    // back, every file the user folder got visible to apps, and a session's panels
    // handed back to the home (last, once everything else is released).
    struct EndOfRun
    {
        bool UserLayout;
        ~EndOfRun()
        {
            MelonNano::Settings::Flush();
            if (UserLayout)
            {
                MelonNano::Perf::RestoreGlobal();
                MelonNano::UserDirs::FixUserFolder();
            }
            // the Quick Resume copy of the ROM (ResumeRomCopy.h): kept for a power off, dropped otherwise
            MelonNano::ResumeRomCopy::Close(MelonNano::Session::PoweringOff(),
                                            MelonNano::Session::RelaunchRequested() || MelonNano::DualStart::RelaunchArmed());
            // (the next run starts in this process: the session goes on, the panels stay lit, nothing
            // told to the home)
            if (MelonNano::DualStart::RelaunchArmed())
                MelonNano::Session::KeepForRelaunchInPlace();
            MelonNano::Session::End();
        }
    } endOfRun {userLayout};
    if (!opt.DsiTitle.empty())
    {
        // a title the player's DSi NAND holds: its .app stands in for the ROM (DsiMode.h)
        std::string why;
        opt.RomPath = MelonNano::Dsi::ExportNandTitle(opt.DsiTitle, &why);
        if (opt.RomPath.empty())
        {
            fprintf(stderr, "dsi: title %s: %s\n", opt.DsiTitle.c_str(), why.c_str());
            return 1;
        }
    }
    // The file the ROM is read from. It is the game's own path, except in a session
    // resumed at boot before its SD card is mounted, which reads the copy kept on the
    // console (ResumeRomCopy.h). Everything named after the game (the save, the states,
    // the cheats, the override, the records) goes on using opt.RomPath.
    std::string romFile;
    if (opt.RomPath.empty())
    {
        opt.RomPath = MelonNano::Session::RomFromHome(0);
        if (!opt.RomPath.empty() && !MelonNano::ResumeRomCopy::Open(opt.RomPath, romFile))
            opt.RomPath = MelonNano::Session::RomFromHome(45000);
        if (opt.RomPath.empty())
        {
            fprintf(stderr, "session: no ROM named in %s\n", MelonNano::Session::kRomFile);
            return 1;
        }
    }
    if (romFile.empty())
        romFile = opt.RomPath;
    // the user folder resolved (a session waits for an SD card), the private root seeded
    const bool userFolderOk = MelonNano::UserDirs::Init(opt.RomPath, opt.Session ? 45000 : 0, opt.UserFolder) ==
                              MelonNano::UserDirs::InitResult::Ok;
    if (userLayout && !userFolderOk)
    {
        // its saves would be lost: refuse rather than play into a folder that goes away
        fprintf(stderr, "melonds-nano: the user folder cannot be used, the game is not started\n");
        return 1;
    }
    MelonNano::Settings::Init(userLayout ? MelonNano::UserDirs::OverridePath() : std::string());
    if (userLayout)
        MelonNano::Perf::ApplyAtLaunch();
    ApplySettings(opt);

    // the ROM file is mapped, not read: pages come in from storage as the game reads them
    // (a game in an archive: its unpacked copy, or later, see UnpackScreen.h)
    u32 romlen = 0;
    melonDS::NDSCart::ROMBuffer rom = MelonNano::UnpackScreen::MapGame(romFile, romlen);
    if (!rom)
    {
        fprintf(stderr, "could not read ROM %s\n", romFile.c_str());
        return 1;
    }
    // (a session's ROM on a card, read from its own place: its Quick Resume copy is made meanwhile)
    if (MelonNano::Session::Active() && opt.DsiTitle.empty())
        MelonNano::ResumeRomCopy::Keep(opt.RomPath);
    // the console it runs on (DsiMode.h): its header decides, and System > Console
    ConsolePlan plan = PlanConsole(romFile, rom.get(), romlen);
    MelonNano::Dsi::MenuStart menuStart;

    // The save: in the user layout saves/<rom base>.sav (an old one next to the ROM
    // moved there the first time); on a plain command line next to the ROM as it always
    // was, or in a writable copy under the private root when that folder is read only.
    std::string base = opt.RomPath;
    std::string romName = base.substr(base.find_last_of('/') == std::string::npos ? 0 : base.find_last_of('/') + 1);
    size_t dot = base.find_last_of('.');
    size_t slash = base.find_last_of('/');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
        base = base.substr(0, dot);
    std::string savePath = base + ".sav";
    const std::string dataDir = MelonNano::UserDirs::PrivateRoot();
    if (userLayout)
    {
        MelonNano::UserDirs::MoveOldSave(opt.RomPath);
        savePath = MelonNano::UserDirs::SavePath();
    }
    std::unique_ptr<u8[]> save;
    u32 savelen = 0;
    bool haveSave = ReadWholeFile(savePath, save, savelen);
    if (!userLayout && !Platform::CheckFileWritable(savePath))
    {
        MakeDirs(dataDir + "/saves");
        std::string stem = base.substr(slash == std::string::npos ? 0 : slash + 1);
        std::string alt = dataDir + "/saves/" + stem + ".sav";
        std::unique_ptr<u8[]> altSave;
        u32 altLen = 0;
        if (ReadWholeFile(alt, altSave, altLen))
        {
            save = std::move(altSave);
            savelen = altLen;
            haveSave = true;
        }
        fprintf(stderr, "save: %s is not writable, using %s\n", savePath.c_str(), alt.c_str());
        savePath = alt;
    }
    if (haveSave)
        fprintf(stderr, "save: loaded %s (%u bytes)\n", savePath.c_str(), savelen);
    Saves.Start(savePath, haveSave ? save.get() : nullptr, haveSave ? savelen : 0);
    SavesOn = true;

    // ---- display ----
    MelonNano::DrmScanout drm;
    drm.GuardUs = opt.GuardUs;
    if (const char* e = getenv("MELONDS_NANO_HOLD_US"))
        drm.HoldUs = atoi(e);
    // the paired write checked, not assumed (DrmScanout::PairCheck)
    drm.PairCheck = !(getenv("MELONDS_NANO_PAIRCHECK") && getenv("MELONDS_NANO_PAIRCHECK")[0] == '0');
    drm.RealTime = opt.RealTime;
    // the render worker and the frame hand over threads real time too
    // (MELONDS_NANO_PRIO=0 leaves them as they were before: worker and waiter
    // SCHED_OTHER, flip thread at the emulator's level, for comparisons)
    const char* prioEnv = getenv("MELONDS_NANO_PRIO");
    const bool rtHelpers = opt.RealTime && !(prioEnv && prioEnv[0] == '0');
    drm.FlipPrio = rtHelpers ? kPrioHandOver : kPrioEmu;
    int topIndex = -1;
    if (opt.SwapScreens)
    {
        int def = atoi(MelonNano::GetProp("persist.gammaos.nano.primary_display", "0").c_str());
        topIndex = def == 1 ? 0 : 1;
    }
    if (!drm.Init(topIndex, opt.AllowSmart))
    {
        Saves.Stop();
        return 2;
    }
    // (motion smoothing: panels at a whole multiple of the DS rate, see applySmooth)
    const bool smoothOffered = drm.Stride() >= 2;

    // ---- Vulkan ----
    // the system driver or a driver package (persist.gammaos.melonds_nano.gpu_driver, see GpuDriver.h)
    // (a driver that cannot drive the scanout path gives way to one that can: GpuDriver.h)
    MelonNano::GpuDriver::Loaded driver;
    Vulkan::Context ctx;
    const bool vkReady = MelonNano::GpuDriver::OpenUsable(
        dataDir, MelonNano::VkPresent::DeviceExtensions(),
        [&](const MelonNano::GpuDriver::Loaded& d)
        { return ctx.InitOwned(d.GetInstanceProcAddr, {}, MelonNano::VkPresent::DeviceExtensions(), opt.Validation); },
        [&] { ctx.Destroy(); }, driver);
    void* vklib = driver.Handle;
    if (!vkReady)
    {
        fprintf(stderr, "vk: device creation failed (the scanout path needs dma-buf export and DRM modifiers)\n");
        ctx.Destroy();
        drm.Shutdown();
        Saves.Stop();
        return 3;
    }
    // On a driver package (malisx2) a queue submission is cheap, so the frame is
    // handed to the GPU in 64-line chunks instead of the 96 that suit the system
    // driver's submit cost; MELONDS_VK_CHUNK set by hand still wins. On the
    // system driver the chunk size follows the GPU's share of the frame, see
    // chunkAuto below.
    const bool chunkByHand = getenv("MELONDS_VK_CHUNK") != nullptr;
    if (driver.Name != "system" && !chunkByHand)
        setenv("MELONDS_VK_CHUNK", "64", 1);
    // the driver is loaded now: read its code ahead and fault the working set of the
    // last run in while the cartridge and the savestate load
    Resident::Begin(dataDir);
    fprintf(stderr, "vk: %s, API %u.%u.%u\n", ctx.Props.deviceName, VK_API_VERSION_MAJOR(ctx.Props.apiVersion),
            VK_API_VERSION_MINOR(ctx.Props.apiVersion), VK_API_VERSION_PATCH(ctx.Props.apiVersion));

    // Panels smaller than the scaled DS screens (the RG DS: 640x480 at 4x,
    // 1024x768): the planes scale the screens down instead of a GPU pass
    // that samples the renderer's output into panel sized images (about
    // 1 ms of GPU per frame there), and the renderer composes straight into
    // the scanout images (VkPresent::DirectPossible()). Both panels 4:3,
    // upright or turned, and the composition going straight to them. Never
    // with an output stage on the panel's pixels (a screen shader, later
    // LCD / scanline filters: VkPresent::OutputUsesPanelPixels()), which
    // must see the panel resolution and runs in the present pass.
    // Above 4x the planes reduce by more (8x, 2048x1536 a screen: 2:1 on
    // 1024x768, 3.2:1 on 640x480), as far as each plane says it can
    // (DrmScanout::PlaneTakes(): a quarter across and down at most on the
    // RK3568 Cluster planes); beyond that the images are of the panel size
    // and the present pass filters the renderer's output down into them.
    // MELONDS_NANO_PLANESCALE=0: images of the panel size.
    auto planesScale = [&](int scale) -> bool
    {
        const char* env = getenv("MELONDS_NANO_PLANESCALE");
        const char* fused = getenv("MELONDS_VK_FUSED");
        const char* direct = getenv("MELONDS_VK_DIRECT");
        const uint32_t sw = 256u * (uint32_t)scale, sh = 192u * (uint32_t)scale;
        bool ok = !(env && env[0] == '0') && !(fused && fused[0] == '0') && !(direct && direct[0] == '0') &&
                  !MelonNano::VkPresent::OutputUsesPanelPixels(opt.ScreenShader) && drm.NumPanels() == 2;
        for (int i = 0; i < drm.NumPanels() && ok; i++)
        {
            const MelonNano::DrmPanel& p = drm.Panel(i);
            ok = p.Width * 3 == p.Height * 4 && p.Width < sw && p.Height < sh &&
                 (p.MountDeg == 0 || p.MountDeg == 180) && drm.PlaneTakes(i, sw, sh);
        }
        return ok;
    };
    // each panel's part of the scanout image at a scale: the scaled screens
    // where the planes scale them (planesScale()), else the panel's own size
    // (0, 0). Here at the start and again when the 3D resolution changes while
    // the game runs (applyDisplay below)
    auto scanFor = [&](int scale) -> std::pair<uint32_t, uint32_t>
    {
        if (!planesScale(scale))
            return {0u, 0u};
        return {256u * (uint32_t)scale, 192u * (uint32_t)scale};
    };
    // the 3D scale against the device's memory (ScaleFit.h): a scale above
    // 4x whose images would not fit goes down to the highest one that does
    // (inUse: what the images of the scale in force hold, given back first)
    const char* dynEnv = getenv("MELONDS_VK_DYNRES");
    const char* deepEnv = getenv("MELONDS_VK_DYNRES_DEEP");
    const bool fitDynres = !(dynEnv && dynEnv[0] == '0'), fitDeep = !(deepEnv && deepEnv[0] == '0');
    auto fitScale = [&](int wanted, uint64_t inUse) -> MelonNano::ScaleFit::Fit
    {
        const uint32_t panelW = std::max(drm.Panel(0).Width, drm.Panel(1).Width);
        const uint32_t panelH = drm.Panel(0).Height + drm.Panel(1).Height;
        auto scanout = [&](int scale) -> uint64_t
        {
            return planesScale(scale) ? MelonNano::ScaleFit::ScanoutBytes(opt.Slots, 256u * scale, 384u * scale)
                                      : MelonNano::ScaleFit::ScanoutBytes(opt.Slots, panelW, panelH);
        };
        return MelonNano::ScaleFit::Choose(wanted, fitDynres, fitDeep, scanout, inUse);
    };
    // The screens composed at the panels' own scale under a lower 3D
    // resolution. Panels that show a whole scale of the DS screens 1:1 (the
    // RG DS Plus: 1024x768, 4x) take the renderer's composition straight into
    // the scanout images at that scale, the LCD effect drawn as each pixel is
    // written, while the emulation runs. At a lower scale the screens are not
    // the panels' size: they were composed small, then a pass over every
    // panel pixel enlarged them with the effect once the frame was done
    // (Sonic Rush at 3x on the Plus: 6.3 ms more GPU a frame, at the end of
    // it, 1.7 lost vblanks a second against 0.4 at 4x). Instead the renderer
    // runs at the panels' scale and draws every 3D scene at the player's
    // (VKRenderer::SetSceneScale(), a step of the dynamic resolution's
    // chain, as its lower steps are drawn and shown at 4x), so only the 3D
    // costs by the player's choice and the screens go to the panels as at
    // their own scale. A frame that captures draws its scene at the
    // renderer's scale, as at that scale (the capture rule). Where that is
    // not possible (no such step, the memory, the renderer's images) the
    // renderer runs at the player's scale as before.
    // MELONDS_NANO_PANEL_SCALE=0: never. Returns the renderer's scale for
    // the player's (inUse: as fitScale())
    auto panelScaleFor = [&](int scale, uint64_t inUse) -> int
    {
        const char* env = getenv("MELONDS_NANO_PANEL_SCALE");
        const char* fused = getenv("MELONDS_VK_FUSED");
        const char* direct = getenv("MELONDS_VK_DIRECT");
        if ((env && env[0] == '0') || (fused && fused[0] == '0') || (direct && direct[0] == '0') || !fitDynres ||
            !opt.ScreenShader.empty() || drm.NumPanels() != 2 || scale < 2)
            return scale;
        const MelonNano::DrmPanel& p0 = drm.Panel(0);
        if (p0.Width % 256 != 0)
            return scale;
        const int grid = (int)(p0.Width / 256);
        for (int i = 0; i < 2; i++)
        {
            const MelonNano::DrmPanel& p = drm.Panel(i);
            if (p.Width != 256u * (uint32_t)grid || p.Height != 192u * (uint32_t)grid || (p.MountDeg != 0 && p.MountDeg != 180))
                return scale;
        }
        if (grid <= scale || fitScale(grid, inUse).Scale != grid)
            return scale;
        return grid;
    };
    std::string scaleNotice;
    {
        const MelonNano::ScaleFit::Fit fit = fitScale(opt.Scale, 0);
        const double mb = 1024.0 * 1024.0;
        fprintf(stderr, "scale: %dx needs %.0f MB at most, %s\n", fit.Wanted, (double)fit.NeedWanted / mb,
                fit.Known ? ("the memory leaves " + std::to_string((long long)((double)fit.Budget / mb + 0.5)) + " MB for it").c_str()
                          : "the free memory is not known");
        if (fit.Scale != fit.Wanted)
        {
            fprintf(stderr, "scale: %dx does not fit in memory, %dx instead (%.0f MB)\n", fit.Wanted, fit.Scale, (double)fit.Need / mb);
            scaleNotice = "RAM TOO LOW FOR\n" + std::to_string(fit.Wanted) + "X: RUNNING " + std::to_string(fit.Scale) + "X";
            opt.Scale = fit.Scale;
        }
    }
    for (int i = 0; i < drm.NumPanels(); i++)
        fprintf(stderr, "drm: panel %d %ux%u, its plane reduces %u:1 at most, from %ux%u at most (0: not said)\n", i,
                drm.Panel(i).Width, drm.Panel(i).Height, drm.Panel(i).MaxReduce, drm.Panel(i).MaxInW, drm.Panel(i).MaxInH);
    if (const auto [sw, sh] = scanFor(opt.Scale); sw)
    {
        drm.SetScanSize(sw, sh);
        fprintf(stderr, "drm: the planes scale %ux%u screens to the panels\n", sw, sh);
    }

    MelonNano::VkPresent present;
    present.SetPipelineCacheFile(dataDir + "/present_pipelines.bin");
    if (!present.Init(ctx, driver.GetInstanceProcAddr, drm, opt.Slots, opt.ScreenShader, opt.Modifier))
    {
        present.Shutdown(nullptr);
        ctx.Destroy();
        drm.Shutdown();
        Saves.Stop();
        return 4;
    }

    // ---- audio ----
    MelonNano::AudioOut audio;
    audio.RealTime = opt.RealTime;
    if (const char* e = getenv("MELONDS_AUDIO_GENTLE"))
        audio.Gentle = e[0] != '0';
    if (const char* e = getenv("MELONDS_AUDIO_CUSHION"))
        audio.Cushion = e[0] != '0';
    if (const char* e = getenv("MELONDS_AUDIO_DUMP"))
    {
        if (*e)
            audio.StartCapture(e, 150);
    }
    bool audioOn = opt.Audio && audio.Init(opt.AudioMs);
    if (opt.Audio && !audioOn)
        fprintf(stderr, "audio: no output, running silent\n");
    if (audioOn)
        audio.SetVolume(MelonNano::Settings::GetInt(MelonNano::Settings::Key::Volume, 100));

    // ---- the DS microphone (MicIn.h): the device's, while the game listens ----
    // MELONDS_NANO_MIC=0: none, the game hears silence (as before)
    MelonNano::MicIn mic;
    {
        const char* e = getenv("MELONDS_NANO_MIC");
        // (a dual session: no microphone, both DSes hear silence, DualDs.h)
        // (a dual session: its level is an input of the player's DS, DualDs.h)
        mic.Init(!(e && e[0] == '0'), audioOn ? &audio : nullptr, opt.RealTime);
        MelonNano::SetMicIn(&mic);
    }

    // ---- console ----
    NDSArgs args {};
#ifdef JIT_ENABLED
    args.JIT = JITArgs();
    // MELONDS_FASTMEM=0 turns the JIT fast memory off (A/B measurements)
    if (const char* fm = getenv("MELONDS_FASTMEM"); fm && fm[0] == '0')
        args.JIT->FastMemory = false;
#else
    args.JIT = std::nullopt;
#endif
    args.OutputSampleRate = audioOn ? (double)audio.SampleRate() : 48000.0;
    // System > DS BIOS files (off by default): the player's BIOS pair, and firmware
    bool firmwareDump = false;
    if (plan.DsBios)
        MelonNano::Dsi::LoadDsFiles(plan.Files, args, OwnerSettings(userLayout), &firmwareDump);
    // the owner's settings in the firmware; a plain command line keeps the generated
    // defaults, so its runs stay byte for byte what they were
    if (userLayout && !firmwareDump)
        ApplyFirmwareSettings(args.Firmware);
    // what this console plays, for a two-player session the Netplay page may start (DualStart.h)
    const uint64_t biosPrint = HashBytes(HashBytes(0xCBF29CE484222325ull, args.ARM9BIOS->data(), args.ARM9BIOS->size()),
                                         args.ARM7BIOS->data(), args.ARM7BIOS->size());
    {
        MelonNano::DualStart::Game g;
        g.Path = opt.RomPath;
        if (romlen >= 0x10)
            memcpy(&g.Code, rom.get() + 0x0C, 4);
        g.Print = RomPrint(rom.get(), romlen);
        g.Len = romlen;
        g.BiosPrint = biosPrint;
        g.Dsi = plan.Dsi;
        MelonNano::DualStart::SetGame(g);
    }
    // a notice this run starts with: a two-player session that ended, or could not start
    std::string startNotice = MelonNano::DualStart::TakeNotice();
    // the other player's game when it is another one (the pair of a two-version game), DualStart.h
    std::string dualOtherGame;
    if (const char* og = getenv("MELONDS_DUALNET_OTHERGAME"); og && *og && MelonNano::DualNet::Wanted())
        dualOtherGame = og;
    // a dual session (DualDs.h): DS B is DS A's machine (the same BIOS and JIT). DS 0's and
    // DS 1's firmware and save: over the network (DualNet.h) each player's own, from the
    // console that plays it; else this console's, DS 1's wireless address one apart. DS A is
    // the one this console shows. A DS only (no DSi).
    std::unique_ptr<NDS> dualB;
    MelonNano::DualNet::Agreed dualAgreed;
    bool dualNet = false;
    if (MelonNano::DualNet::Wanted() && !plan.Dsi)
    {
        MelonNano::DualNet::Offer offer;
        offer.RomPrint = RomPrint(rom.get(), romlen);
        offer.RomLen = romlen;
        if (romlen >= 0x10)
            memcpy(&offer.GameCode, rom.get() + 0x0C, 4);
        offer.BiosPrint = biosPrint;
        offer.Dsi = plan.Dsi;
        offer.Name = MelonNano::Netplay::ConsoleName();
        // (the other player's game, another one of a pair: its print, read from the file)
        if (!dualOtherGame.empty())
        {
            struct stat st {};
            uint64_t print = 0;
            if (stat(dualOtherGame.c_str(), &st) == 0 && MelonNano::DualStart::PrintFile(dualOtherGame, (u32)st.st_size, print))
            {
                offer.PeerRomPrint = print;
                offer.PeerRomLen = (u32)st.st_size;
                fprintf(stderr, "dualnet: the other player's game here: %s\n", dualOtherGame.c_str());
            }
            else
            {
                fprintf(stderr, "dualnet: the other player's game %s cannot be read\n", dualOtherGame.c_str());
                dualOtherGame.clear();
            }
        }
        // (the player's own firmware dump never leaves the console: a generated one with the
        // player's settings goes instead, and this DS starts from it too)
        if (firmwareDump)
        {
            args.Firmware = melonDS::Firmware(0);
            if (userLayout)
                ApplyFirmwareSettings(args.Firmware);
        }
        offer.Firmware.assign(args.Firmware.Buffer(), args.Firmware.Buffer() + args.Firmware.Length());
        // (tests, MELONDS_DUALNET_SAVEFILE=<file>: that save instead of the game's, for this DS too)
        if (const char* sf = getenv("MELONDS_DUALNET_SAVEFILE"); sf && *sf)
        {
            std::unique_ptr<u8[]> other;
            u32 otherLen = 0;
            if (ReadWholeFile(sf, other, otherLen))
            {
                save = std::move(other);
                savelen = otherLen;
                fprintf(stderr, "dualnet: the save of %s (%u bytes) for this player's DS\n", sf, savelen);
            }
            else
                fprintf(stderr, "dualnet: no save %s\n", sf);
        }
        if (save && savelen)
            offer.Save.assign(save.get(), save.get() + savelen);
        // (the host's choices: the clock both DSes start at, the accuracy)
        {
            int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
            if (const char* t = getenv("MELONDS_DUALDS_RTC"); t && sscanf(t, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &se) == 6)
            {
                const int v[6] = {y, mo, d, h, mi, se};
                memcpy(offer.Rtc, v, sizeof(v));
            }
            else
            {
                const time_t now = time(nullptr);
                struct tm local {};
                localtime_r(&now, &local);
                const int v[6] = {local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec};
                memcpy(offer.Rtc, v, sizeof(v));
            }
            offer.Fast = MelonNano::Netplay::FastInSession() ||
                         MelonNano::Settings::Get(MelonNano::Settings::Key::Accuracy) == "fast";
        }
        const bool connected = MelonNano::DualNet::Connect(offer, dualAgreed);
        if (!connected && MelonNano::DualNet::FromMenu())
        {
            // (started from the menu: the game runs alone, the player is told why)
            fprintf(stderr, "dualnet: no session, the game runs alone\n");
            startNotice = MelonNano::DualNet::Refusal().empty() ? "The two-player session could not start." : MelonNano::DualNet::Refusal();
            MelonNano::DualNet::GiveUp();
            dualOtherGame.clear();
        }
        else if (!connected)
        {
            fprintf(stderr, "dualnet: no session, nothing runs\n");
            present.Shutdown(nullptr);
            ctx.Destroy();
            drm.Shutdown();
            if (audioOn)
                audio.Shutdown();
            Saves.Stop();
            dlclose(vklib);
            return 6;
        }
        else
        {
            dualNet = true;
            MelonNano::DualDs::SetShownDs(dualAgreed.Local);
            MelonNano::DualDs::SetAgreedFast(dualAgreed.Fast);
        }
    }
    if (MelonNano::DualDs::Wanted() && !plan.Dsi)
    {
        melonDS::Firmware fw[2] = {args.Firmware, args.Firmware};
        if (dualNet)
        {
            for (int i = 0; i < 2; i++)
                fw[i] = melonDS::Firmware(dualAgreed.Firmware[i].data(), (u32)dualAgreed.Firmware[i].size());
        }
        // (two DSes in one wireless group must differ in address: DS 1's moved one on when the
        // two are the same, the same on both consoles)
        if (fw[0].GetHeader().MacAddr == fw[1].GetHeader().MacAddr)
        {
            melonDS::MacAddress mac = fw[1].GetHeader().MacAddr;
            mac[5] ^= 0x01;
            fw[1].GetHeader().MacAddr = mac;
            fw[1].UpdateChecksums();
        }
        const int shown = MelonNano::DualDs::ShownDs();
        args.Firmware = fw[shown];
        NDSArgs b {};
        b.JIT = args.JIT;
        b.OutputSampleRate = args.OutputSampleRate;
        b.ARM9BIOS = std::make_unique<ARM9BIOSImage>(*args.ARM9BIOS);
        b.ARM7BIOS = std::make_unique<ARM7BIOSImage>(*args.ARM7BIOS);
        b.Firmware = fw[shown ^ 1];
        dualB = std::make_unique<NDS>(std::move(b), MelonNano::DualDs::BTag());
        dualB->SetRenderer(MelonNano::DualDs::MakeRenderer(*dualB));
        fprintf(stderr, "dualds: this console shows DS %d\n", shown);
    }
    else if (MelonNano::DualDs::Wanted())
        fprintf(stderr, "dualds: a DSi title, no dual session\n");
    // a DS as it always was, or a DSi for a title that needs one (PlanConsole)
    std::unique_ptr<NDS> nds = plan.Dsi ? MakeDsiConsole(plan, args.OutputSampleRate, userLayout)
                                        : std::make_unique<NDS>(std::move(args), nullptr);

    // the render worker starts in the renderer's Init: at the emulator's level
    melonDS::Vulkan::SetThreadStartHook(rtHelpers ? RendererThreadRt : nullptr);
    present.WaiterPrio = rtHelpers ? kPrioHandOver : 0;

    auto renderer = std::make_unique<VKRenderer>(*nds, ctx);
    renderer->SetPipelineCachePath(dataDir + "/vk_pipelines.bin");
    // (a dual session: the display captures from software, the picture from Vulkan, DualCapture.h)
    // (MELONDS_DUALDS_APLAIN=1, tests: DS A's captures from Vulkan as before, not the same on two consoles)
    const bool dualPlainA = getenv("MELONDS_DUALDS_APLAIN") && getenv("MELONDS_DUALDS_APLAIN")[0] == '1';
    if (dualB && !dualPlainA)
        nds->SetRenderer(MelonNano::DualDs::WrapShown(*nds, std::move(renderer)));
    else
        nds->SetRenderer(std::move(renderer));
    VKRenderer* vk = dynamic_cast<VKRenderer*>(dualB && !dualPlainA ? MelonNano::DualCapture::Shown(nds->GetRenderer()) : &nds->GetRenderer());
    if (!vk)
    {
        fprintf(stderr, "vk: VKRenderer::Init failed\n");
        present.Shutdown(nullptr);
        nds.reset();
        ctx.Destroy();
        drm.Shutdown();
        if (audioOn)
            audio.Shutdown();
        Saves.Stop();
        dlclose(vklib);
        return 5;
    }
    RendererSettings rs {};
    rs.ScaleFactor = opt.Scale;
    rs.Threaded = false;
    rs.HiresCoordinates = false;
    rs.BetterPolygons = false;
    // (the screens at the panels' scale over the player's 3D scale: panelScaleFor())
    const int renderScale = panelScaleFor(opt.Scale, 0);
    if (renderScale != opt.Scale)
    {
        rs.ScaleFactor = renderScale;
        vk->SetSceneScale(opt.Scale);
    }
    vk->SetRenderSettings(rs);
    // (Display > Close Polygon Seams; taken up live with the other display settings)
    vk->SetSeamJoins(MelonNano::Settings::GetBool(MelonNano::Settings::Key::SeamJoin, true));
    if (renderScale != opt.Scale)
    {
        if (rs.ScaleFactor == renderScale && vk->HeldSceneScale() == opt.Scale)
            fprintf(stderr, "scale: %dx 3D, the screens composed at the panels' %dx\n", opt.Scale, renderScale);
        else
        {
            fprintf(stderr, "scale: %dx 3D under %dx screens not possible, %dx throughout\n", opt.Scale, renderScale, opt.Scale);
            vk->SetSceneScale(0);
            rs.ScaleFactor = opt.Scale;
            vk->SetRenderSettings(rs);
        }
    }
    // (images the driver would not make: the renderer runs at a lower scale,
    // the scanout images of the scale asked for take its output by the
    // present pass)
    if (!vk->HeldSceneScale() && rs.ScaleFactor != opt.Scale)
    {
        fprintf(stderr, "scale: the renderer's images for %dx could not be made, it runs at %dx\n", opt.Scale, rs.ScaleFactor);
        scaleNotice = "NO IMAGES FOR " + std::to_string(opt.Scale) + "X\nRUNNING " + std::to_string(rs.ScaleFactor) + "X";
        opt.Scale = rs.ScaleFactor;
    }
    // the scanout images and what the last run of this game created, before
    // the first frame (the GPU does the clears while the cartridge loads)
    present.WarmUp(*vk);
    {
        uint64_t scanout = 0;
        for (int i = 0; i < present.NumSlots(); i++)
            scanout += present.Buffer(i).Size;
        fprintf(stderr, "vk: %.1f MB of renderer images at %dx, %.1f MB of scanout images\n",
                (double)melonDS::Vulkan::DeviceBytes.load() / (1024.0 * 1024.0), opt.Scale, (double)scanout / (1024.0 * 1024.0));
    }
    // (what a game still to be unpacked shows its progress with, at ParseGame below)
    MelonNano::UnpackScreen::Attach(ctx, drm, present, *vk, opt.SwapScreens, StopRequested);
    const std::string warmPath = dataDir + "/gpu_" + FileSafeName(romName) + ".txt";
    vk->WarmFromRecord(ReadTextFile(warmPath));
    // and where the last run of this game read its card: into the page cache
    // while the game starts
    const std::string cardPath = dataDir + "/card_" + FileSafeName(romName) + ".txt";
    melonDS::NDSCart::ROMReadAhead(ReadTextFile(cardPath));

    // the performance overlay: Select+Start+L cycles off / fps / full,
    // MELONDS_OVERLAY=1 starts with the full page on, MELONDS_OVERLAY=fps
    // with the fps line only
    MelonNano::PerfOverlay overlay;
    overlay.Init(ctx);
    {
        std::string tags;
        auto tag = [&](const char* env, const char* name)
        {
            const char* v = getenv(env);
            if (v && v[0] && v[0] != '0')
                tags += tags.empty() ? name : (std::string(" ") + name);
        };
        tag("MELONDS_COARSE", "COARSE");
        tag("MELONDS_NANO_UNCAPPED", "UNCAP");
        overlay.SetTags(tags);
        const char* ov = getenv("MELONDS_OVERLAY");
        if (ov && !strcmp(ov, "fps"))
            overlay.SetLevel(*vk, MelonNano::PerfOverlay::Fps);
        else if (ov && atoi(ov) > 0)
            overlay.SetLevel(*vk, MelonNano::PerfOverlay::Full);
        else if (!ov)
        {
            // the FPS counter setting: 1 the fps line, 2 the full page
            const int level = MelonNano::Settings::GetInt(MelonNano::Settings::Key::FpsCounter, 0);
            if (level == 1)
                overlay.SetLevel(*vk, MelonNano::PerfOverlay::Fps);
            else if (level >= 2)
                overlay.SetLevel(*vk, MelonNano::PerfOverlay::Full);
        }
    }
    // a 3D scale lowered for want of memory: a notice on the top screen for
    // the first seconds (the overlay's box, whatever its level)
    if (!plan.Notice.empty())
        scaleNotice = scaleNotice.empty() ? plan.Notice : scaleNotice + "\n" + plan.Notice;
    if (!scaleNotice.empty())
        overlay.SetNotice(*vk, scaleNotice, 8);

    // (a dual session: DS B's copy of the save; over the network the other player's)
    std::unique_ptr<u8[]> dualSave;
    u32 dualSaveLen = 0;
    if (dualB && dualNet)
    {
        const std::vector<u8>& other = dualAgreed.Save[dualAgreed.Local ^ 1];
        if (!other.empty())
        {
            dualSaveLen = (u32)other.size();
            dualSave = std::make_unique<u8[]>(dualSaveLen);
            memcpy(dualSave.get(), other.data(), dualSaveLen);
        }
    }
    else if (dualB && save && savelen)
    {
        dualSaveLen = savelen;
        dualSave = std::make_unique<u8[]>(savelen);
        memcpy(dualSave.get(), save.get(), savelen);
    }
    {
        NDSCart::NDSCartArgs cartargs {};
        if (save && savelen)
        {
            cartargs.SRAM = std::move(save);
            cartargs.SRAMLength = savelen;
        }
        auto cart = MelonNano::UnpackScreen::ParseGame(std::move(rom), romlen, nullptr, std::move(cartargs));
        // DSi mode: the files a DSi only title waits for on its screen, DSiWare into the NAND
        const MelonNano::UnpackScreen::Panels dsiPanels {&ctx, &drm, &present, vk, opt.SwapScreens, dataDir,
                                                         MelonNano::Settings::GetInt(MelonNano::Settings::Key::MenuAccent, 0)};
        if (!cart || !DsiStart(*nds, *cart, plan, dsiPanels, romFile, userLayout))
        {
            if (!cart)
                fprintf(stderr, "failed to parse ROM %s\n", opt.RomPath.c_str());
            vk->SetOverlay(nullptr);
            present.Shutdown(&vk->GetScheduler());
            overlay.Shutdown();
            nds.reset();
            ctx.Destroy();
            drm.Shutdown();
            if (audioOn)
                audio.Shutdown();
            Saves.Stop();
            dlclose(vklib);
            return 1;
        }
        // --dsi-title menu: the DSi starts from its NAND as from its power button, into
        // the system menu (no cartridge: the menu's .app only names the run)
        const bool nandBoot = (opt.DsiTitle == "menu" || plan.MenuBoot) && nds->ConsoleType == 1;
        if (nandBoot && plan.MenuBoot)
        {
            menuStart.Arm(plan.Title);
            ConsoleNote("console: %s starts through the system menu", plan.Title.Code.c_str());
        }
        if (!nandBoot)
            nds->SetNDSCart(std::move(cart));
        nds->Reset();
        // the DS clock at the device's local time (System > Use system time); a plain
        // command line keeps the clock it always started with
        if (userLayout && MelonNano::Settings::GetBool(MelonNano::Settings::Key::RtcSystemTime, true))
        {
            const time_t now = time(nullptr);
            struct tm local {};
            localtime_r(&now, &local);
            nds->RTC.SetDateTime(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour,
                                 local.tm_min, local.tm_sec);
        }
        // a dual session: both DSes' clock at one time (MELONDS_DUALDS_RTC, the session's), else
        // DS A's
        if (dualB)
        {
            int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
            if (dualNet)
            {
                y = dualAgreed.Rtc[0];
                mo = dualAgreed.Rtc[1];
                d = dualAgreed.Rtc[2];
                h = dualAgreed.Rtc[3];
                mi = dualAgreed.Rtc[4];
                se = dualAgreed.Rtc[5];
                nds->RTC.SetDateTime(y, mo, d, h, mi, se);
            }
            else if (const char* t = getenv("MELONDS_DUALDS_RTC");
                t && sscanf(t, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &se) == 6)
                nds->RTC.SetDateTime(y, mo, d, h, mi, se);
            else
                nds->RTC.GetDateTime(y, mo, d, h, mi, se);
            // DS B: the same game, mapped again, its own copy of the save
            u32 blen = 0;
            // (the other player's game when it is another one of a pair, else this one again)
            const std::string bFile = dualOtherGame.empty() ? romFile : dualOtherGame;
            melonDS::NDSCart::ROMBuffer brom = MelonNano::UnpackScreen::MapGameAgain(bFile, blen);
            NDSCart::NDSCartArgs bargs {};
            if (dualSave)
            {
                bargs.SRAM = std::move(dualSave);
                bargs.SRAMLength = dualSaveLen;
            }
            auto bcart = brom ? melonDS::NDSCart::ParseROM(std::move(brom), blen, MelonNano::DualDs::BTag(), std::move(bargs))
                              : nullptr;
            if (!bcart || nandBoot)
            {
                fprintf(stderr, "dualds: DS B has no cartridge, no dual session\n");
                dualB.reset();
            }
            else
            {
                dualB->SetNDSCart(std::move(bcart));
                dualB->Reset();
                dualB->RTC.SetDateTime(y, mo, d, h, mi, se);
                dualB->SetupDirectBoot(dualOtherGame.empty() ? romName : bFile.substr(bFile.find_last_of('/') + 1));
                fprintf(stderr, "dualds: both DSes' clock at %04d-%02d-%02d %02d:%02d:%02d\n", y, mo, d, h, mi, se);
            }
        }
        if (!nandBoot)
            nds->SetupDirectBoot(romName);
        else if (const char* ab = getenv("MELONDS_NANO_DSI_AUTOBOOT"); ab && strlen(ab) == 16)
        {
            // (tests) the title the system menu starts by itself once it is up: its ID at 02FFD204
            const uint64_t tid = strtoull(ab, nullptr, 16);
            nds->ARM9Write32(0x02FFD204, (u32)tid);
            nds->ARM9Write32(0x02FFD208, (u32)(tid >> 32));
            ConsoleNote("console: the system menu is asked to start %s", ab);
        }
        // (a DSiWare title: the device list the DSi's menu would hand it, DsiMode.h)
        if (nds->ConsoleType == 1)
            if (const melonDS::NDSCart::CartCommon* c = nds->GetNDSCart())
                MelonNano::Dsi::WriteDeviceList(static_cast<melonDS::DSi&>(*nds), c->GetROM(), c->GetROMLength());
        nds->Start();
        // DSiWare through the system menu: the console's frames run unseen behind
        // melonds-nano's own screen, as fast as they go, until the title runs (A pressed for
        // the player, no key or touch of the player's, every key released after; DsiMode.h).
        // RetroAchievements, the savestate at launch and the auto load all come after it,
        // so they see the game, never the menu
        if (menuStart.Active())
        {
            const int64_t t0 = NowUs();
            uint64_t ticks[2] = {0, 0};
            int frames = 0;
            auto step = [&]() -> int
            {
                const int64_t until = NowUs() + 25000;
                while (NowUs() < until)
                {
                    const u32 mask = menuStart.Mask(*nds);
                    if (!menuStart.Active())
                        return menuStart.Started() ? 1 : -1;
                    // (never more than two frames ahead of the GPU, as the fast forward)
                    if (const uint64_t back = ticks[frames & 1]; back && !vk->GetScheduler().IsDone(back))
                        vk->GetScheduler().Wait(back);
                    nds->SetKeyMask(mask);
                    nds->ReleaseScreen();
                    vk->SetFrameShown(false, false);
                    vk->SetDirectTarget(nullptr, 0, 0);
                    vk->SetOutputFollowsLayer(false);
                    nds->RunFrame();
                    static s16 sink[1024 * 2];
                    while (nds->SPU.GetOutputSize() > 0 && nds->SPU.ReadOutput(sink, 1024) > 0) {}
                    ticks[frames & 1] = vk->GetScheduler().CurrentTick() - 1;
                    frames++;
                }
                return 0;
            };
            std::string shown = BannerTitle(cart.get());
            if (shown.empty())
                shown = MelonNano::UserDirs::RomBase();
            const bool runs = MelonNano::BiosScreen::Starting(dsiPanels, shown, step, StopRequested);
            nds->SetKeyMask(0xFFF);
            vk->SetFrameShown(true, true);
            if (const uint64_t last = vk->GetScheduler().CurrentTick() - 1; last && !vk->GetScheduler().IsDone(last))
                vk->GetScheduler().Wait(last);
            ConsoleNote("console: %s %s after %d frames of the system menu, %.1f s", plan.Title.Code.c_str(),
                        runs ? "runs" : "did not start: the system menu is left to the player", frames,
                        (double)(NowUs() - t0) / 1e6);
            if (!runs)
                overlay.SetNotice(*vk, "START THE GAME\nFROM THE MENU", 10);
        }
    }
    rom.reset();

    // a state saved with L+R+Select or the menu (or by melonDS) restores the whole console
    // (its RetroAchievements progress waits for the set: RaClient::LoadProgress below; the
    // session is softcore, RetroAchievements' rule for a resumed session)
    std::vector<uint8_t> launchRaProgress;
    bool launchStateLoaded = false;
    // (not in a dual session: both DSes start cold, the same on both consoles)
    if (!opt.LoadState.empty() && !dualB)
        launchStateLoaded = LoadStateFile(*nds, opt.LoadState, &launchRaProgress);

    // ---- input ----
    MelonNano::InputThread input;
    // (one physical panel: Back shows the other DS screen or both side by side, Home is the
    // menu and exit, see InputThread::SetSinglePanelKeys())
    input.SetSinglePanelKeys(drm.SinglePhysical());
    {
        // the lower panel's digitizer sits on the panel that shows the DS bottom screen without
        // the swap; swapped, the game takes the upper panel's digitizer when there is one
        // (the RG DS), none otherwise. The menu takes each panel's for what is drawn on it
        const MelonNano::DrmPanel& bp = drm.Panel(opt.SwapScreens ? drm.TopPanel() : drm.BottomPanel());
        const MelonNano::DrmPanel& up = drm.Panel(opt.SwapScreens ? drm.BottomPanel() : drm.TopPanel());
        input.SetUpperPanel(up.QuarterTurn() ? up.Height : up.Width, up.QuarterTurn() ? up.Width : up.Height);
        input.Start(bp.Width, bp.Height, bp.MountDeg, opt.RealTime, !opt.SwapScreens);
        if (opt.SwapScreens)
            fprintf(stderr, "input: the screens swapped: the game's touch is the upper panel's digitizer (%s)\n",
                    input.HasUpperDigitizer() ? "there is one" : "none: no touch for the game");
    }
    // the power key, the lid and the display off and on (PowerSleep.h)
    MelonNano::PowerWatch power;
    power.Start();
    uint64_t commitErrorsSeen = 0;

    // ---- RetroAchievements (RaClient.h): started below, once the game is on its way ----
    MelonNano::RaClient ra;
    // ... and on screen (RaUi.h): the menu's pages and the gameplay cards, made once
    // the menu's art and the renderer are up (below)
    MelonNano::RaUi raUi;
    std::string raGameTitle;

    // ---- the in-game menu (IngameMenu.h), its save state slots and cheats ----
    // The slots go where L+R+Select always saved: --state-dir, else the user
    // folder's savestates/. The per-game cheat file is read in the user layout
    // only: a plain command-line run (every bench) runs no cheat
    MelonNano::StateSlots slots;
    MelonNano::Cheats cheats;
    MelonNano::IngameMenu menu;
    MelonNano::FrameGrab grab;
    // the autosave at launch and its crash marker (AutoResume.h); the cards it gives
    // wait for the card layer (raUi.Init below)
    MelonNano::AutoResume::Slot autoSlot;
    MelonNano::AutoResume::Notice autoNotice;
    std::string autoStartNote;
    bool autoLoaded = false;
    {
        const std::string base = MelonNano::UserDirs::RomBase();
        const std::string statesDir = !opt.StateDir.empty() ? opt.StateDir
                                    : userFolderOk         ? MelonNano::UserDirs::StatesDir()
                                                           : MelonNano::UserDirs::PrivateFile("savestates");
        const std::string cheatsDir = userLayout ? MelonNano::UserDirs::CheatsDir() : std::string();
        slots.Init(statesDir, base);
        if (userLayout)
            slots.Landed = [](const std::string& path) { MelonNano::UserDirs::FixMedia(path); };
        const melonDS::NDSCart::CartCommon* cart = nds->GetNDSCart();
        cheats.Init(cart && cart->GetROMLength() >= 0x200 ? cart->GetROM() : nullptr, cheatsDir, base);
        cheats.Apply(*nds);
        MelonNano::IngameMenu::Env env;
        env.Slots = &slots;
        env.CheatList = &cheats;
        env.GameTitle = BannerTitle(cart);
        env.FileName = base;
        fprintf(stderr, "menu: the game's title %s%s%s\n", env.GameTitle.empty() ? "is not in its banner, the file's name stands in" : "\"",
                env.GameTitle.c_str(), env.GameTitle.empty() ? "" : "\"");
        env.DataFolder = userLayout ? MelonNano::UserDirs::UserFolderShown() : statesDir;
        env.Ra = &raUi;
        env.Console = nds->ConsoleType == 1 ? 1 : 0;
        env.DsBiosAsked = plan.DsBiosAsked;
        env.AutoDsi = plan.Title.Valid ? plan.Title.DsiOnly()
                                       : cart && MelonNano::Dsi::ReadTitle(cart->GetROM(), cart->GetROMLength()).DsiOnly();
        raGameTitle = !env.GameTitle.empty() ? env.GameTitle : base;
        env.SmoothOffered = smoothOffered;
        env.HasLid = power.On() && MelonNano::PowerWatch::HasLidSwitch();
        env.PowerRows = MelonNano::Session::Active();
        menu.Init(env);
        // RetroAchievements: the login and the game's set come on its helper threads while
        // the game runs; a session (or MELONDS_NANO_RA=1) only, never a plain command line.
        // A state loaded at launch makes the session softcore
        {
            MelonNano::RaClient::StartArgs a;
            a.Nds = nds.get();
            a.RomPath = romFile;
            a.Allowed = userLayout;
            a.StateLoadedAtLaunch = launchStateLoaded;
            a.SoftcoreReason = "A saved state was loaded at launch";
            // (developer options that change the speed: never hardcore)
            if (opt.FreeRun)
                a.DeveloperOption = "--free-run";
            else if (opt.Validation)
                a.DeveloperOption = "--validation";
            ra.Start(a);
            if (launchStateLoaded)
                ra.LoadProgress(launchRaProgress.data(), launchRaProgress.size());
        }
        // The autosave at launch (AutoResume.h, the order there): "Auto load state on
        // launch" in a session or a user layout run, or the resume "Restart game to apply"
        // asked for (the home's session started this game again: only that game, only
        // then), has the game go on from it. A hardcore start boots fresh and stays
        // hardcore, the slot left alone (the resume the player picked in the hardcore
        // restart dialog is that player's choice of softcore). A resumed session is
        // softcore (RetroAchievements' rule): the session drops to it before the state
        // loads, and the game start card says why. The slot is checked before the load and
        // guarded by a marker while it loads, so a bad autosave never stops every start
        autoSlot.Init(slots.StatePath(MelonNano::kAutosaveSlot), slots.ThumbPath(MelonNano::kAutosaveSlot));
        {
            namespace AR = MelonNano::AutoResume;
            AR::Inputs in;
            in.Allowed = userLayout && opt.LoadState.empty() && !dualB;
            if (MelonNano::Session::Active() && opt.LoadState.empty())
            {
                const std::string resume = MelonNano::GetProp("sys.gammaos.melonds_nano.resume_slot");
                const std::string mine = base + "|" + std::to_string(MelonNano::kAutosaveSlot);
                if (!resume.empty())
                    MelonNano::SetProp("sys.gammaos.melonds_nano.resume_slot", "");
                in.ResumeAsked = resume == mine;
            }
            // "Restart game to apply" from the beginning (the console or its BIOS changed, or a
            // hardcore restart): this one start of this game leaves the autosave alone
            {
                const std::string fresh = MelonNano::GetProp("sys.gammaos.melonds_nano.fresh_start");
                if (!fresh.empty())
                {
                    MelonNano::SetProp("sys.gammaos.melonds_nano.fresh_start", "");
                    if (fresh == base && in.Allowed)
                    {
                        in.Allowed = false;
                        ConsoleNote("autosave: not loaded, the game was restarted from its beginning");
                    }
                }
            }
            in.Setting = MelonNano::Settings::GetBool(MelonNano::Settings::Key::AutoLoad, true);
            // (a game the home resumed at boot goes on from its autosave whatever the setting says)
            if (opt.LoadState.empty() && MelonNano::Session::TakeBootResume())
            {
                ConsoleNote("autosave: resumed at boot by the home%s", in.Setting ? "" : " (Auto load state on launch is off: loaded all the same)");
                in.Setting = true;
            }
            in.Hardcore = ra.HardcoreGates();
            in.Exists = autoSlot.Exists();
            in.MarkerLeft = in.Exists && autoSlot.MarkerLeft();
            const uint32_t consoleWord = AR::ConsoleWord(*nds);
            uint32_t fileWord = consoleWord;
            if (AR::NeedsCheck(in))
                in.Check = AR::CheckFile(autoSlot.State(), consoleWord, &fileWord);
            AR::Plan plan = AR::Decide(in);
            if (in.Allowed)
                fprintf(stderr, "autosave: %s at launch (the setting %s%s%s%s%s%s)\n", AR::PlanName(plan),
                        in.Setting ? "on" : "off", in.ResumeAsked ? ", resume asked" : "", in.Hardcore ? ", hardcore" : "",
                        in.Exists ? "" : ", no autosave", in.MarkerLeft ? ", the last start's marker there" : "",
                        AR::NeedsCheck(in) ? (std::string(", the file ") + AR::CheckName(in.Check)).c_str() : "");
            std::string aside;
            switch (plan)
            {
                case AR::Plan::Load:
                    ra.SwitchToSoftcore("The game resumed where it was left");
                    autoSlot.Arm();
                    if (LoadStateFile(*nds, autoSlot.State(), &launchRaProgress))
                    {
                        ra.LoadProgress(launchRaProgress.data(), launchRaProgress.size());
                        autoLoaded = true;
                        // (in the log too: a session has no console, and a game resumed at boot is told by this line)
                        ConsoleNote("autosave: loaded at launch, the game goes on from %s", autoSlot.State().c_str());
                    }
                    else
                    {
                        // the console may hold part of the state: it starts over, as at a fresh boot
                        autoSlot.SetAside(aside);
                        nds->Reset();
                        if (MelonNano::Settings::GetBool(MelonNano::Settings::Key::RtcSystemTime, true))
                        {
                            const time_t now = time(nullptr);
                            struct tm local {};
                            localtime_r(&now, &local);
                            nds->RTC.SetDateTime(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour,
                                                 local.tm_min, local.tm_sec);
                        }
                        nds->SetupDirectBoot(romName);
                        nds->Start();
                        ra.GameRestarted();
                        plan = AR::Plan::LoadFailed;
                        fprintf(stderr, "autosave: it did not load, set aside as %s, the game starts fresh\n", aside.c_str());
                    }
                    break;
                case AR::Plan::SetAsideCrashed:
                case AR::Plan::SetAsideDamaged:
                    autoSlot.SetAside(aside);
                    fprintf(stderr, "autosave: set aside as %s\n", aside.c_str());
                    break;
                case AR::Plan::FreshHardcore:
                    autoStartNote = AR::kHardcoreStartNote;
                    break;
                default:
                    break;
            }
            if (plan != AR::Plan::Load)
                slots.Forget(MelonNano::kAutosaveSlot);
            autoNotice = AR::NoticeFor(plan, aside, fileWord, consoleWord);
        }
        // hardcore (or on its way): no cheat runs
        if (ra.HardcoreGates() && !nds->AREngine.Cheats.empty())
        {
            nds->AREngine.Cheats.clear();
            fprintf(stderr, "ra: hardcore, the cheats are off\n");
        }
    }

    // SurfaceFlinger's GammaOS composition gate: nothing else presents while we own the panels
    const std::string prevDrmActive = MelonNano::GetProp("sys.gammaos.nano.drm_active");
    MelonNano::SetProp("sys.gammaos.nano.drm_active", "1");

    // the libraries' working set is resident before the first frame
    Resident::Finish();

    pthread_setname_np(pthread_self(), "mn-emu");
    if (opt.RealTime)
        SetFifo("emu", kPrioEmu);   // the emulator at drastic-nano's emulator level
    // (asked again when the boot window of a resumed game closes: the interrupts have
    // their final cores only once the system is up)
    auto planCores = [&]() -> std::vector<CoreRule>
    {
        std::vector<CoreRule> coreRules = ParseCores(getenv("MELONDS_NANO_CORES"));
        if (!coreRules.empty())
            fprintf(stderr, "cores: MELONDS_NANO_CORES=%s\n", getenv("MELONDS_NANO_CORES"));
        else if (!getenv("MELONDS_NANO_CORES"))
        {
            // without a placement of their own the emulation threads stay off the CPU
            // that handles the GPU's interrupts (MELONDS_NANO_CORES= with nothing
            // after it leaves every thread where the scheduler puts it)
            const int irqCpu = GpuIrqCpu();
            const int ncpu = (int)sysconf(_SC_NPROCESSORS_CONF);
            const std::vector<int> fast = FastCpus();
            if (fast.size() >= 2)
            {
                // Cores that are not alike: the emulation threads on the fastest ones. Left to the
                // scheduler they ran mostly on the slow cores, where the system binds its interrupt
                // threads (msm_irqbalance keeps them on the Duo Lite's cores 0-3), and the emulator,
                // above those threads' level, held one off its core for 9 to 13 ms: the DDR bandwidth
                // monitor's handler, which owns the bus vote the GPU driver takes when the GPU wakes,
                // so the render worker's next submission waited in the kernel just as long and the
                // frame missed its vblank (all 12 traced late frames, about one in 6 to 10 s). The
                // emulator also keeps off the core that takes the GPU's interrupts while two others
                // remain. (The render worker stays where the scheduler puts it: on the fast cores as
                // well it measured no better, 42 late frames in 3 minutes of Pokemon against 20)
                CoreRule emu;
                emu.Name = "mn-emu";
                CPU_ZERO(&emu.Set);
                int nemu = 0;
                for (int c : fast)
                    if (c != irqCpu)
                    {
                        CPU_SET(c, &emu.Set);
                        nemu++;
                    }
                if (nemu < 2)
                {
                    CPU_ZERO(&emu.Set);
                    for (int c : fast)
                        CPU_SET(c, &emu.Set);
                }
                coreRules.push_back(emu);
                fprintf(stderr, "cores: emulation threads on the fastest cores (cpu %d-%d of %d)%s\n", fast.front(), fast.back(), ncpu,
                        nemu >= 2 && irqCpu >= 0 ? ", off the GPU's interrupt core" : "");
            }
            else if (irqCpu >= 0 && ncpu >= 3)
            {
                CoreRule r;
                r.Name = "mn-emu";
                CPU_ZERO(&r.Set);
                for (int c = 0; c < ncpu && c < CPU_SETSIZE; c++)
                    if (c != irqCpu)
                        CPU_SET(c, &r.Set);
                coreRules.push_back(r);
                fprintf(stderr, "cores: emulation threads off cpu %d (GPU interrupts)\n", irqCpu);
            }
        }
        return coreRules;
    };
    std::vector<CoreRule> coreRules = planCores();
    ApplyCores(coreRules, false);
    // MELONDS_NANO_DRIVER_PRIO: the level of the driver's submission thread (default 1, 0 leaves it alone)
    const char* drvPrioEnv = getenv("MELONDS_NANO_DRIVER_PRIO");
    const int driverPrio = opt.RealTime ? std::clamp(drvPrioEnv ? atoi(drvPrioEnv) : 1, 0, 99) : 0;
    // MELONDS_NANO_GPU_WORKER_PRIO: the level of the kernel's GPU job workers (default 2, 0 leaves them alone)
    const char* gpuWorkerEnv = getenv("MELONDS_NANO_GPU_WORKER_PRIO");
    const int gpuWorkerPrio = opt.RealTime ? std::clamp(gpuWorkerEnv ? atoi(gpuWorkerEnv) : 2, 0, 99) : 0;
    IdleLatencyHold idleHold;
    {
        const char* idleEnv = getenv("MELONDS_NANO_IDLE_US");
        const int idleUs = idleEnv ? atoi(idleEnv) : 0;
        if (idleHold.Start(idleUs))
            fprintf(stderr, "idle: cores kept within %d us of running while the game runs\n", idleUs);
    }
    GpuJobWorkers gpuWorkers;
    int gpuWorkersRaised = 0;
    if (gpuWorkerPrio)
    {
        const int n = gpuWorkersRaised = gpuWorkers.Start(gpuWorkerPrio);
        fprintf(stderr, "gpu workers: %d kernel job worker%s at SCHED_FIFO %d\n", n, n == 1 ? "" : "s", gpuWorkerPrio);
    }
    // ---- a game resumed at boot ----
    // It runs while Android is still starting. Everything a session applies for its
    // threads is applied by here, before the first frame, in a boot session as in any
    // other: none of it waits for a service of the system (the audio callback's level is
    // set by its own first callback, whenever the stream comes). The boot window adds the
    // core hold (BootCoreHold) and keeps the ROM copy from starting (ResumeRomCopy.cpp);
    // when it closes, the hold goes and the core placement is planned again.
    const bool bootSession = MelonNano::Session::Active() && !MelonNano::GetPropBool("sys.boot_completed", false);
    bool bootWindow = bootSession, bootWindowClosed = false;
    BootCoreHold bootCores;
    if (bootSession)
    {
        BootWindowAudio = audioOn ? &audio : nullptr;
        const int clusters = bootCores.Hold();
        std::string cpus;
        for (const CoreRule& r : coreRules)
            if (r.Name == "mn-emu")
                for (int c = 0; c < CPU_SETSIZE; c++)
                    if (CPU_ISSET(c, &r.Set))
                        cpus += (cpus.empty() ? "" : ",") + std::to_string(c);
        ConsoleNote("boot priority: a game resumed before the boot is complete: emulation and render threads SCHED_FIFO %d%s%s, "
                    "flip, frame hand over and input threads %d, audio feed %d, audio callback %d once its stream is there, "
                    "GPU driver thread %d from frame 2, %d kernel GPU workers at %d (looked for every 5 s), cores out of deep idle, "
                    "GPU bus hold while frames run, I/O class real time; for the boot window: %d core_ctl cluster%s keep%s all cores, "
                    "the ROM copy waits",
                    opt.RealTime ? kPrioEmu : 0, cpus.empty() ? "" : " on cpu ", cpus.c_str(), opt.RealTime ? kPrioHandOver : 0,
                    opt.RealTime ? kPrioEmu - 1 : 0, 82, driverPrio, gpuWorkersRaised, gpuWorkerPrio, clusters,
                    clusters == 1 ? "" : "s", clusters == 1 ? "s" : "");
    }

    // ---- frame loop ----
    // the split GPU bus vote off while the frames run (GpuBusHold.h): put back by every
    // pause that stands the game, and by the end of the frame loop however it ends
    MelonNano::GpuBusHold::Acquire();
    struct BusHoldEnd
    {
        ~BusHoldEnd() { MelonNano::GpuBusHold::Release(); }
    } busHoldEnd;
    const int nslots = present.NumSlots();
    std::vector<bool> slotBusy(nslots, false);
    int onScreen = -1;
    std::vector<MelonNano::FlipResult> results;
    RunningMax workMax(120);
    // The pacer (MELONDS_NANO_PACE=0: the running maximum planner from before).
    // A frame's fence is modelled as start + cpu + tail:
    // cpu: frame start to its last submission (emulation up to VBlank, hand over);
    // tail: that submission, or the previous frame's fence when that came later,
    //   to its fence.
    // The GPU runs the frames in order, so the time a frame waits behind its
    // predecessor is not its own work; counting it (the running maximum of start
    // to fence, as before) made the planner start ever earlier once the GPU fell
    // behind, the frames queued up and the latency grew by whole periods (Sonic
    // Rush at 4x: input to flip 36 ms, work 30..40 ms of which half was waiting).
    // When the GPU needs more than a period per frame, frames now miss now and
    // then and the vblank is dropped instead of queueing (the previous fence is
    // not chained into the plan on purpose: with a just in time start that
    // turned every frame of such a scene into a two period frame).
    // margin: fence to vblank, learnt from the flips that missed or made their target
    RunningPercentile cpuPct(120), tailPct(120);
    int64_t prevFenceUs = 0;        // fence of the last frame reported
    const char* paceEnv = getenv("MELONDS_NANO_PACE");
    // Motion smoothing's exact mode (sys.gammaos.melonds_nano.smooth_mode "exact", the smoothing on
    // where it is offered) plans by the running maximum as well: its in-between pictures add GPU work
    // behind every frame, and the latency the opt-in accepts buys the frames their room (Sonic Rush:
    // 58.7 -> 59.7 fps, input to the full picture 31 -> 44 ms). MELONDS_NANO_PACE=1: the pacer anyway
    const bool exactSmoothAtStart = [&]
    {
        if (!smoothOffered)
            return false;
        const char* se = getenv("MELONDS_NANO_SMOOTH");
        const bool on = se && se[0] ? se[0] == '1' : MelonNano::Settings::GetBool(MelonNano::Settings::Key::MotionSmooth, false);
        const char* me = getenv("MELONDS_NANO_SMOOTH_MODE");
        const std::string mode = me ? std::string(me) : MelonNano::GetProp("sys.gammaos.melonds_nano.smooth_mode", "");
        return on && mode == "exact";
    }();
    const bool pacer = paceEnv && paceEnv[0] == '1' ? true : !(paceEnv && paceEnv[0] == '0') && !exactSmoothAtStart;
    if (exactSmoothAtStart && !pacer)
        fprintf(stderr, "pacer: motion smoothing's exact mode: frames planned by the running maximum\n");
    // (the exact mode: 9 ms of lead unless asked otherwise. Its first picture of a frame goes on the panel
    // a refresh before the frame itself, so the frame's work has a refresh less: at 2 ms the Zelda intro's
    // ship scene lost 1370 vblanks of 2160, at 5 ms Sonic Rush's attract mode 1700 in two minutes, at 9 ms
    // 40 (input to the full picture the same 37.8 ms); at 11 ms the plan gets no better)
    if (exactSmoothAtStart && !opt.LeadGiven)
        opt.LeadUs = 9000;
    // The GPU work submitted after a frame's present (the display capture, the
    // deferred 2D of engine A, the next frame's 3D scene) is no fence's work,
    // but the next frame's commands queue behind it. With the GPU clock the
    // model is fence = max(start + cpu, ready) + own:
    // ready: the GPU done with everything submitted before the frame started,
    //   predicted as the previous frame's fence plus post, the time that work
    //   kept the GPU busy after it (or known, when it is done by the start);
    // own: from max(last submission, ready) to the fence.
    // tail above lumps the two together relative to the last submission, so
    // a frame started later than the ones it learnt from ran into GPU work
    // still queued and missed its vblank. In a scene the GPU cannot do in a
    // period a frame starts when the GPU gets to it instead, so the GPU never
    // waits for the CPU (still one frame in flight at most, input still read
    // right before the frame runs). MELONDS_NANO_GPUREADY=0: tail as before.
    const char* readyEnv = getenv("MELONDS_NANO_GPUREADY");
    GpuClock gpuClock;
    if (pacer && !uncapped && !(readyEnv && readyEnv[0] == '0'))
        gpuClock.Start(vk->GetScheduler().Ctx.Device, vk->GetScheduler().TimelineSemaphore());
    RunningPercentile postPct(120), ownPct(120);
    // A margin floor for scenes with little headroom. Pokemon White 2 in the
    // city has a whole 3D scene and a capture queued in front of every frame
    // and ends each frame 1.3 to 2.5 ms before its vblank; the frames that
    // take a few tenths longer (three to nine a minute) flip a period late.
    // While the median time between commit and flip of the last 120 frames is
    // under 3 ms and the frames wait for the GPU's queue (post above 0.4
    // periods), the plan's margin is raised by 1 ms, less where that would put
    // the median input to flip over 15 ms; it stays raised until the headroom
    // without it is over 4.5 ms. MELONDS_NANO_SLACKFLOOR_US=0: off
    const double slackFloorUs = getenv("MELONDS_NANO_SLACKFLOOR_US") ? atof(getenv("MELONDS_NANO_SLACKFLOOR_US")) : 1000.0;
    RunningPercentile slackPct(120), inflPct(120);
    double slackPost = 0.0;
    uint64_t slackFrames = 0, slackPlans = 0;
    bool slackEngaged = false;
    // post by kind: what the work queued between a frame's hand over and the
    // next frame's start holds is known when that frame is planned (the
    // renderer counts the 3D scenes and hi-res display captures it was given).
    // A game that draws its 3D scene every second frame (Golden Sun Dark Dawn
    // later on: 3D frames 20 ms of GPU, the ones between 4..8 ms) had every
    // frame planned with the 3D frames' post (the 90th percentile and the
    // median of the last three of the mixed samples both land on it): the
    // light frames slept 7..15 ms for GPU work that was not queued, then
    // missed the vblank the 3D frame behind them needed. Each frame is now
    // planned with the post of the frames whose queue held the same kinds of
    // work (the mixed samples while a kind has too few of its own). It only
    // shortens the wait of frames whose queue is lighter; nothing is queued
    // and input is still read right before the frame runs.
    // MELONDS_NANO_POSTKIND=0: one post for every frame, as before.
    const char* postKindEnv = getenv("MELONDS_NANO_POSTKIND");
    const bool postKind = !(postKindEnv && postKindEnv[0] == '0');
    constexpr int kPostKinds = 8;          // bit 0: a 3D scene, bit 1: a hi-res capture, bit 2: that scene drawn whole
    // A scene drawn whole and a scene drawn again in part are different work.
    // Pokemon White 2 standing draws a part of its scene every second frame
    // (0.5 to 3 ms of GPU); with the first step every second frame carries the
    // whole scene at 4x, 9 to 14 ms. Both were one kind: the frames behind the
    // first whole scenes were planned with the standing figures, five of them
    // missed their vblank and the next ones flipped a period late until the
    // percentiles had moved (0.25 to 0.45 s, 5 to 14 vblanks at every start
    // from standing, input to flip up to 32 ms). The renderer says which of
    // the two it recorded, the frame behind it is of its own kind, and what
    // was measured for whole scenes does not age while none is drawn: the
    // next start is planned with the last walk's figures. Before a kind with
    // a whole scene has its 16 samples it is planned with the longest wait
    // for the GPU seen behind a whole scene so far, or behind any frame since
    // the start when there was none (never less than the figure for all).
    // MELONDS_NANO_WHOLEKIND=0: one kind for both
    const bool wholeKind = !(getenv("MELONDS_NANO_WHOLEKIND") && getenv("MELONDS_NANO_WHOLEKIND")[0] == '0');
    uint32_t wholeAtHandOver = 0;
    double wholeSeed = 0.0, postWorst = 0.0;
    // GPU times by the 3D scale. The 3D renderer draws its scenes one scale
    // lower while they do not fit (its dynamic resolution), and a scene's GPU
    // time goes with its pixels: Solatorobo's clouds after a state load, 17.5
    // to 19 ms of post at 4x, 11 to 12 at 3x, the frame's own part 3.8 -> 2.
    // The post and own above are percentiles of the last 120 frames, so for
    // about 100 frames behind the step down they still said 4x: post and own
    // added came over a period, the plan took the GPU for the limit and
    // started each frame where the 4x scene would have ended (the previous
    // fence plus 17.6 ms, less the CPU part), 18 to 19 ms after the frame
    // before while the GPU was idle for 6 of them. The frames walked later
    // against the vblanks by 2 ms each and lost one in eight: 9 to 13 vblanks
    // in the two seconds after the step on every device. Each frame now carries
    // the scale of the 3D layer it composed (the scene the GPU drew in front
    // of its own work), and at the first frame of another scale the GPU
    // figures (post, own, start to fence, the post by kind and the seeds of
    // the whole scenes) start over: the samples from before still count until
    // four of the new scale are in (a renewed series, kRenewMin), then only
    // the new ones. A run without a change of scale is planned as before.
    // MELONDS_NANO_SCALEGPU=0: one series across scales, as before
    const bool scaleGpu = !(getenv("MELONDS_NANO_SCALEGPU") && getenv("MELONDS_NANO_SCALEGPU")[0] == '0');
    int gpuScale = 0;                       // the scale of the frames the GPU figures were last fed by
    uint64_t scaleRenews = 0;
    uint64_t wholeFrames = 0, wholeSeeded = 0;
    // The first frames of such a run. The kinds of the frames ahead are read
    // from the last eight frames, so for the first eight frames of a walk the
    // plan cannot see that every second frame now waits for a whole scene:
    // the light frames still ran just in time for their own vblank, the frame
    // behind each scene then started 1.5 ms before that vblank at the
    // earliest, slept 7 to 8 ms more on a wait for the GPU measured with
    // another cadence, was done 0.2 ms after the next vblank and flipped a
    // period late: three or four vblanks lost at every start. For the first
    // kWholeBridge frames after whole scenes begin, the frame behind one
    // starts at once: 9 to 12 ms of work from
    // 1.5 ms before a vblank makes the next one. Nothing is queued; those few
    // frames read their input up to the sleep not taken earlier (7 ms).
    constexpr int kWholeBridge = 12, kWholeGap = 3, kWholeQuiet = 120;
    int wholeGap = kWholeGap, wholeRun = kWholeBridge;
    bool wholeBridge = false, wholeLast = false;
    uint64_t wholeStarts = 0, wholeBridged = 0;
    constexpr size_t kPostKindMin = 16;    // samples a kind needs before its own post is used
    std::vector<FramePercentile> postKindPct(kPostKinds, FramePercentile(120, 120));   // the last 120 frames' samples
    for (int kd = 4; kd < kPostKinds; kd++)
        postKindPct[kd] = FramePercentile(120, (int64_t)1 << 40);                        // (whole scenes: the last 120 samples)
    uint32_t scenesAtHandOver = 0, capturesAtHandOver = 0;
    // The kinds of the frames ahead, for the chain below: a scene that draws
    // its 3D every n-th frame repeats its kinds with period n; the shortest
    // period (1..4) the last 8 frames follow is played forward (none: the
    // post of all frames). Their post is the GPU work each frame ahead queues
    // in front of its own, so a frame that starts late also delays the GPU
    // work of the frames after it (the 3D scene its tail submits)
    constexpr int kKindHist = 8;
    int kindHist[kKindHist] {};
    int kindHistCount = 0;
    // the post by kind and the chain of the frames ahead only while the last
    // kKindHist frames held different kinds of work: a scene whose frames all
    // hold the same kind is planned exactly as with MELONDS_NANO_POSTKIND=0
    // (same post, same samples, same decisions)
    bool kindsMixed = false;
    // Kinds by position: a scene whose frames all queue the same kinds of work
    // can still alternate a light and a heavy frame (Golden Sun's two 3D
    // screens before the renderer told a drawn scene from a kept one: a 3.7 ms
    // and a 21 ms post in turn, every frame kind 3; the title's city and sky,
    // 7.6 and 12.5 ms). One post for all of them is the heavy frames' post
    // (the 90th percentile of the two levels), so once the emulation fits a
    // period the light frames slept ~14 ms for GPU work that was not queued
    // and the scene ran 2 frames per 3 vblanks. While the kinds do not differ,
    // the post series itself is searched for a repeat of 2..4 frames (the
    // levels of the positions at least 3 ms apart and three times their own
    // spread, over the last 24 samples); the positions are then the classes
    // the post by kind and the chain work with, numbered by level so a repeat
    // that shifts by a frame keeps its samples. MELONDS_NANO_REPEATKIND=0: off.
    const char* repeatKindEnv = getenv("MELONDS_NANO_REPEATKIND");
    const bool repeatKinds = postKind && !(repeatKindEnv && repeatKindEnv[0] == '0');
    struct PostSample { int64_t FrameNo, Presented; double Post; int Scale; };
    std::deque<PostSample> postRing;       // the last 120 post samples, oldest first
    struct RepeatClasses
    {
        int Per = 0;            // frames in the repeat, 0: none found
        int Rank[4] {};         // class of each position (frame number modulo Per), 0: the lightest
        bool operator==(const RepeatClasses& o) const { return Per == o.Per && !memcmp(Rank, o.Rank, sizeof(Rank)); }
    } repeat;
    uint64_t repeatFrames = 0;
    auto repeatDetect = [&](bool keep) -> RepeatClasses
    {
        RepeatClasses out;
        constexpr size_t kLook = 24;
        const size_t n = std::min(postRing.size(), kLook);
        if (n < 16)
            return out;
        // a repeat in use is kept on looser terms than a new one is taken on
        const double gapMin = keep ? 1800.0 : 3000.0, ratio = keep ? 1.8 : 3.0;
        for (int per = 2; per <= 4; per++)
        {
            double v[4][kLook];
            int cnt[4] {};
            for (size_t i = postRing.size() - n; i < postRing.size(); i++)
            {
                const int pos = (int)(postRing[i].FrameNo % per);
                v[pos][cnt[pos]++] = postRing[i].Post;
            }
            double med[4], spread = 0.0;
            bool enough = true;
            for (int p = 0; p < per && enough; p++)
            {
                if (cnt[p] < 4)
                {
                    enough = false;
                    break;
                }
                std::sort(v[p], v[p] + cnt[p]);
                med[p] = v[p][cnt[p] / 2];
                double dev[kLook];
                for (int i = 0; i < cnt[p]; i++)
                    dev[i] = std::abs(v[p][i] - med[p]);
                std::sort(dev, dev + cnt[p]);
                spread = std::max(spread, dev[std::min(cnt[p] - 1, cnt[p] * 3 / 4)]);
            }
            if (!enough)
                continue;
            const double gap = *std::max_element(med, med + per) - *std::min_element(med, med + per);
            if (gap < gapMin || gap < ratio * spread)
                continue;
            // positions on about the same level share a class
            int order[4] = {0, 1, 2, 3};
            std::sort(order, order + per, [&](int a, int b) { return med[a] < med[b]; });
            const double step = std::max(gapMin * 0.5, ratio * spread * 0.5);
            int cls = 0;
            for (int j = 0; j < per; j++)
            {
                if (j && med[order[j]] - med[order[j - 1]] > step)
                    cls++;
                out.Rank[order[j]] = cls;
            }
            out.Per = per;
            return out;
        }
        return out;
    };
    int64_t planFrameNo = 0;        // the frame being planned
    auto kindAheadByRepeat = [&](int i) -> int
    {
        if (repeat.Per)
            return repeat.Rank[(planFrameNo + i) % repeat.Per];
        const int n = std::min(kindHistCount, kKindHist);
        auto at = [&](int j) { return kindHist[(kindHistCount - 1 - j + kKindHist * 2) % kKindHist]; };   // j frames back
        for (int per = 1; per <= 4; per++)
        {
            if (n < per * 2)
                break;
            bool ok = true;
            for (int j = 0; j + per < n && ok; j++)
                ok = at(j) == at(j + per);
            if (ok)
                return at((per - i % per) % per);
        }
        return -1;
    };
    // (the scenes of a run are drawn the way its newest one was: the frames
    // of a walk that has just begun still repeat the kinds of standing in the
    // history, and the light frame in front of the second whole scene was
    // planned for a scene drawn in part)
    auto kindAhead = [&](int i) -> int
    {
        // (the first frames of a walk: the two kinds seen last take turns, see
        // kWholeBridge; the light frame in front of each whole scene is then
        // capped by the chain as it is once the history shows the pattern)
        if (wholeKind && !repeat.Per && wholeRun < kWholeBridge && kindHistCount >= 2)
            return kindHist[(kindHistCount - 1 - (i & 1) + kKindHist * 2) % kKindHist];
        int kd = kindAheadByRepeat(i);
        if (wholeKind && !repeat.Per && kd >= 0 && (kd & 1) && !(kd & 4))
        {
            const int n = std::min(kindHistCount, kKindHist);
            for (int j = 0; j < n; j++)
            {
                const int was = kindHist[(kindHistCount - 1 - j + kKindHist * 2) % kKindHist];
                if (was & 1)
                {
                    kd |= was & 4;
                    break;
                }
            }
        }
        return kd;
    };
    // Playing the frames ahead: see the plan. MELONDS_NANO_PLAYAHEAD=0: off.
    const char* playAheadEnv = getenv("MELONDS_NANO_PLAYAHEAD");
    const bool playAhead = !(playAheadEnv && playAheadEnv[0] == '0');
    uint64_t playMoved = 0, playBehind = 0;
    // Fence wake: a frame planned while the frame in flight is still on the GPU
    // takes that frame's planned fence (high percentiles) for its floor and for
    // the GPU's queue ahead. When the fence lands sooner the frame in flight
    // flips a vblank earlier than planned and this one, asleep for the later
    // vblank, hands its own queued work (the next 3D scene) over that much late:
    // in Golden Sun's in-game scenes about every tenth frame slept ~10 ms this
    // way and the frame behind it lost its vblank. The same with the rest of
    // the queue ahead: a frame of the heavy kind whose queue was light this
    // time (Golden Sun's second in-game scene draws the same screen twice in a
    // row now and then) slept 17 ms for a GPU that was idle after 4. The sleep
    // now ends when that fence lands, then when the GPU is done with the queue
    // ahead, and the frame is planned again from what is then known (twice at
    // most); the new plan is taken only when it aims at an earlier vblank, or
    // starts earlier because the frames behind need it.
    // MELONDS_NANO_FENCEWAKE=0: sleeps on the first plan
    const char* fenceWakeEnv = getenv("MELONDS_NANO_FENCEWAKE");
    const bool fenceWake = !(fenceWakeEnv && fenceWakeEnv[0] == '0');
    uint64_t fenceWakes = 0, fenceWakeMoves = 0;
    // Late start: a frame whose own GPU work waits behind work queued before
    // it started (the heavy frame of an alternating scene behind its 20 ms 3D
    // scene) AND whose emulation then blocks on the GPU (the capture read back
    // at the frame's end) gains nothing from the time before: started later by
    // less than both waits it hands over, flips and ends when it would have,
    // with its input read that much later. Both waits are measured, not
    // predicted: the GPU's queue ahead by ready minus the frame's submission,
    // the block by the renderer's wait clock around the frame. Each class of
    // frame keeps a delay that follows the smaller of the two, less 1.5 ms kept
    // as proof that the frame still waits (half the error a frame, a quick step
    // back when the wait is gone). Only scenes with frames of different kinds;
    // no frame is queued by it. MELONDS_NANO_LATESTART=0: off
    // What the loop top of a tight scene (below) waits for before it counts the
    // frames outstanding at the flip thread: only the hand over of the last
    // frame (counted where the render worker passes it on), not the whole
    // render worker. The worker may still be recording the next frame's 3D
    // scene then (with that scene built off the emulation thread: 2.2 ms
    // before every second frame of the title), which the next frame's
    // emulation does not need: its own commands queue behind as they always
    // did. Scenes whose work fits a period wait for the idle worker as before.
    // MELONDS_NANO_HANDWAIT=0: every scene waits for the idle worker
    const char* handWaitEnv = getenv("MELONDS_NANO_HANDWAIT");
    const bool handWait = !(handWaitEnv && handWaitEnv[0] == '0');
    std::mutex handedMu;
    std::condition_variable handedCv;
    uint64_t handedCount = 0;           // hand overs passed on to the flip thread
    // Tight scenes: when a frame's own work (CPU part and GPU part, with the
    // smallest margin) does not fit a period, the plan aims every frame at the
    // second vblank after its start while the frames really flip at the first
    // one their fence makes; plan and panel then disagree by a vblank, and
    // every sleep planned against the later vblank can cost the earlier one
    // (the title once its loop came under a period: a 9-11 ms sleep before
    // every second city frame). Such a scene is paced by what is measured
    // instead. The mean loop of the last 32 frames (a frame's start to the
    // next plan, all of it but the waits for frames ahead to flip: a wait for
    // the render worker counts) says whether the emulation
    // keeps up at all: when it does not, every frame starts at once. When it
    // does, a frame sleeps what the loop leaves of a period (the time a frame
    // gains on the vblanks when nothing sleeps) plus a part (0.4) of what the
    // tightest of the last six frames had left between its commit and its
    // flip beyond a reserve (less than the gain while that is under the
    // reserve), so the spare time settles at the reserve; the reserve
    // (2.5 ms at first) grows by 0.4 ms when a vblank is lost within two
    // frames of one that slept this way and shrinks by 1 us with every such
    // frame that is not (about one lost vblank in 400 frames at the worst).
    // Nothing is queued, no frame is held back once it is done.
    // MELONDS_NANO_TIGHT=0: the plan as before
    const char* tightEnv = getenv("MELONDS_NANO_TIGHT");
    const bool tightPace = pacer && !uncapped && !(tightEnv && tightEnv[0] == '0');
    constexpr int kLoopRecent = 32;
    double loopRecent[kLoopRecent] {};
    int loopRecentCount = 0;
    constexpr int kLeadRecent = 6;
    double leadRecent[kLeadRecent] {};      // commit to flip of the last frames, us
    int leadRecentCount = 0;
    // A scene cut: the busy time of the loop steps up from one frame to the
    // next (Golden Sun's prologue from the clouds to the landscape: 9 ms to
    // 15 ms), and what was measured over the last 32 frames belongs to the
    // scene before. Paced by that mean the first frames of the new scene slept
    // 7 ms each and the sleep came down over the next 30 frames only (five to
    // six vblanks lost within the second after the cut on both devices). When
    // the last two loops are both 3 ms above the mean of the others, the mean
    // restarts from those two and the spare times measured so far are dropped
    // (no paced sleep until six frames of the new scene have flipped). And a
    // single loop 3 ms above the others has the next two frames start at once
    // instead of just in time: the frame behind a long one was planned with the
    // cost of the frames before it and with the long frame's late flip as its
    // floor, slept up to 19 ms and missed by the 1.5 ms the new scene took more.
    // An early start costs such a frame up to a period between its end and its
    // flip; in steady scenes (in play) the rule does not fire: 0 to 3 times in
    // 25 s of the Pokemon, Golden Sun and Sonic scenes we measure with.
    // Off unless MELONDS_NANO_STEP=1: the restart also fires at the start of
    // Sonic's bonus course, a scene in play, in the middle of its walk back
    // from a period late, and input to flip there rose by 0.4 to 1.5 ms on
    // the RG DS Plus (same binary, rule off and on, three pairs). Limited to
    // frames the tight pacing slept and to a vblank lost within the last 8
    // flips it still fired there and kept only a fifth of the gain at the cut.
    const char* stepEnv = getenv("MELONDS_NANO_STEP");
    const bool stepPace = stepEnv && stepEnv[0] == '1';
    constexpr double kStepUs = 3000.0;
    int stepHold = 0;                       // frames left that start at once behind a long loop
    bool stepFrame = false;                 // the frame being planned is one of them
    uint64_t stepResets = 0, stepFrames = 0;
    // The sleep of a tight scene by position, not by the mean: a scene whose
    // load repeats over several frames (Golden Sun's prologue: one light frame
    // and four heavy ones, 13 / 15 / 17 / 17 / 16 ms of loop, now and then four
    // heavy frames more before the next light one) slept the mean gain of the
    // last 32 loops, 2 to 3 ms, before every frame. Each heavy frame of a run
    // then started that much later against the vblanks than the one before,
    // the time between commit and flip went 8 -> 6 -> 3 -> 2 ms within a cycle
    // and under the guard in a stretched one: 22 to 30 vblanks lost in 75 s of
    // a scene the emulation thread has 11 ms to spare in per cycle. And the
    // walk back behind every lost vblank slept on spare times measured two
    // frames ago and lost a second one ten frames later.
    // The frames of a tight scene now start a period apart: each one sleeps
    // what is left of the period since the planned start of the one before (a
    // light frame's gain right behind it, nothing behind a heavy one; a frame
    // that overran is caught up by the next), moved by the same part (0.4) of
    // the spare time beyond the reserve as before, less what the frames not
    // flipped yet were already moved by, and by all of a shortfall at once.
    // The reserve shrinks by 0.25 us a frame instead of 1.
    // Prologue cutscene, 75 s: vblanks lost 22-45 -> 9-19 (RG DS Plus) and
    // 23-25 -> 8-10 (RG DS), input to flip 23.6 -> 22.2 ms.
    // MELONDS_NANO_GRID=0: the mean as before
    const char* gridEnv = getenv("MELONDS_NANO_GRID");
    const bool gridPace = !(gridEnv && gridEnv[0] == '0');
    int64_t gridRef = 0;                    // the planned start of the tight frame before
    // The reserve of the pacing by spare time holds for the longest frame of
    // the last ten seconds. A standing Pokemon White 2 scene keeps its 3D
    // layer for most frames (no GPU time, 3.5 ms from start to fence) and is
    // paced so that 4 ms are left between commit and flip, measured on the
    // last six frames; when something is drawn again (2.5 ms of GPU, 0.5 ms
    // more in the queue and in the emulation: 7 ms) the frame ends 0.1 to
    // 1.5 ms after its vblank and the frames behind it flip a period late
    // until the pacing has walked back. Nothing tells before the frame which
    // of the two it will be (the 3D frames the renderer draws for are not the
    // dear ones), so the reserve grows by what the longest frame of the last
    // 600 frames took more, from start to fence, than the frames the spare
    // time was measured on (frames over 8 ms left out: those are single long
    // frames, not the scene's drawn ones). A screen that draws nothing for
    // ten seconds is paced as before; scenes that are not paced by spare time
    // are not touched. Input to flip rises by the hold while it is up: 0.3 to
    // 0.5 ms on average in the scenes it acts in.
    // MELONDS_NANO_HOLDWORK=0: off; MELONDS_NANO_HOLDWORK_FRAMES, _CAP (us)
    const bool holdWork = !(getenv("MELONDS_NANO_HOLDWORK") && getenv("MELONDS_NANO_HOLDWORK")[0] == '0');
    constexpr int kHoldBuckets = 10;
    const double kHoldCapUs = getenv("MELONDS_NANO_HOLDWORK_CAP") ? atof(getenv("MELONDS_NANO_HOLDWORK_CAP")) : 8000.0;
    const int kHoldSpan = std::max(1, (getenv("MELONDS_NANO_HOLDWORK_FRAMES") ? atoi(getenv("MELONDS_NANO_HOLDWORK_FRAMES")) : 600) / kHoldBuckets);
    double holdMax[kHoldBuckets] {};        // the longest start to fence of each tenth of the window, us
    int64_t holdBucket = -1;
    constexpr int kLeadWork = 6;            // (as kLeadRecent)
    double leadWork[kLeadWork] {};          // start to fence of the frames in leadRecent, us
    uint64_t holdFrames = 0;
    double holdUs = 0.0;
    // Scenes nobody plays give their sleep away. A frame's sleep is planned
    // from the frames before it, and a fade, a cut or a camera flight is where
    // the next frame is not like them: the vblanks lost in Golden Sun's
    // prologue and at its cut, on the way into a battle in both games and on
    // Pokemon White 2's title were all a sleep in front of a frame that then
    // took longer. While one of these holds, a frame starts at once (not in a
    // tight scene or within 600 frames of one of its frames: those are paced
    // a period apart and lose more started at once). Its input is
    // read that much earlier: up to two periods from input to flip instead of
    // under one, in scenes with nothing to react to.
    //  fade: a master brightness register changed within the last 30 frames,
    //   whatever the pad does for the first 240 frames of such a stretch (a
    //   battle starts with a direction held), with 90 frames without input
    //   after that (a prologue that fades for minutes ends on a press);
    //  camera: the camera moved in 8 of the last 32 frames and nothing was
    //   held or pressed for 300 frames; in play it moves with the pad. The
    //   first press ends it.
    // MELONDS_NANO_CONCEDE=0: never; 1 fade only; 2 camera only (3: both)
    const int concede = getenv("MELONDS_NANO_CONCEDE") ? atoi(getenv("MELONDS_NANO_CONCEDE")) : 3;
    int concIdle = 0, concBrightAge = 1000, concBrightRun = 0;
    uint16_t concBA = 0, concBB = 0;
    bool concBrightKnown = false;
    uint32_t concMovSeen = 0, concMovBits = 0;
    bool concedeFrame = false;
    int concTightAge = 100000;
    // (for the frame log: f fade, c camera, - neither; then y the start was
    // moved to now, k the same in a stretch that turned tight after it began,
    // n there was no sleep to give, t a tight scene kept it)
    char concClass = '-', concDone = '-';
    const bool concBlank = !(getenv("MELONDS_NANO_CONCEDE_BLANK") && getenv("MELONDS_NANO_CONCEDE_BLANK")[0] == '0');
    const int concLatch = getenv("MELONDS_NANO_CONCEDE_LATCH") ? atoi(getenv("MELONDS_NANO_CONCEDE_LATCH")) : 1;
    const int concLoadFrames = getenv("MELONDS_NANO_CONCEDE_LOAD") ? atoi(getenv("MELONDS_NANO_CONCEDE_LOAD")) : 180;
    bool concStretchOn = false, concApply = false;
    uint64_t concStretches = 0, concKept = 0;
    int concStretchLen = 0;
    const bool concFence = !(getenv("MELONDS_NANO_CONCEDE_FENCE") && getenv("MELONDS_NANO_CONCEDE_FENCE")[0] == '0');
    // a fast forward's end and the menu's close count as a press (see ffExit);
    // MELONDS_NANO_CONCEDE_PLAYER=0: the count goes on across them, as before
    const bool concPlayer = !(getenv("MELONDS_NANO_CONCEDE_PLAYER") && getenv("MELONDS_NANO_CONCEDE_PLAYER")[0] == '0');
    const bool concEdge = !(getenv("MELONDS_NANO_CONCEDE_EDGE") && getenv("MELONDS_NANO_CONCEDE_EDGE")[0] == '0');
    bool concPressed = false, concWasDown = false;
    const bool concHand = !(getenv("MELONDS_NANO_CONCEDE_HAND") && getenv("MELONDS_NANO_CONCEDE_HAND")[0] == '0');
    bool concPrev = false;
    uint64_t concHanded = 0;
    uint64_t concFade = 0, concCam = 0, concMoved = 0;
    // A tight scene, not a tight frame. The plan's CPU figure takes the CPU
    // part of the frame handed over last as it is (see freshCpu), so the one
    // frame behind a single long frame is called tight by that frame alone.
    // Solatorobo's cuts each have one: the game reads the display capture
    // two frames after its fade ends (12 to 15 ms of emulation at 4x, 30 to
    // 43 ms at 3x where the exact read draws the layer again), and every
    // such frame kept the fade and camera stretch behind the cut paced for
    // 600 frames: 72 % of the frames the concession was for, in the opening's
    // 310 s, and a vblank at almost every cut (the game's 11 ms frame eight
    // frames after the read, slept in front of on a 5 ms figure; the first
    // moving scene after the cut; a 47 ms sleep behind the second read).
    // Every one of those was a single tight frame. A tight scene is tight two
    // frames in a row: Golden Sun's title (one run of 1400 tight frames) and
    // the two long frames of Sonic Rush's result screen still count, one
    // frame later than before. The plan and its tight pacing are unchanged;
    // only the concession's count of frames since a tight scene is.
    // MELONDS_NANO_CONCTIGHT=0: any tight frame holds the concession back, as before
    const bool concTight = !(getenv("MELONDS_NANO_CONCTIGHT") && getenv("MELONDS_NANO_CONCTIGHT")[0] == '0');
    uint64_t concLoneTight = 0;             // tight frames of no tight scene (the concession went on)
    bool concTightPrev = false;             // the frame planned before was tight
    // Composition a step lower (VkPresent::SetComposeDrop()), by the frames that
    // miss, apart from the 3D's own scale. Where the display planes enlarge (the
    // RG DS Plus at 4x), a frame whose 3D the renderer drew a step lower may be
    // composed at that step as well and enlarged by the plane: 3 ms less of the
    // Plus's GPU in Phantom Hourglass at 4x, but softer, so only while frames at
    // the full scale miss their vblank for the GPU. Each shown frame's GPU time
    // (the work queued ahead of it since the fence before plus its own, the
    // pacer's post and own) is kept apart by the scale it was composed at. Down:
    // 3 vblanks or more lost in the last 60 frames, with the median of the last
    // 8 frames at the full scale at 85 % of the period or more (the GPU, not
    // the emulation). Up: the median of the last 8 frames at the lower step plus
    // what the step saved when it was taken (0.5 ms at least) comes within the
    // period less 1.2 ms for 30 frames in a row, or, failing that, a try at the
    // full scale after 300 frames, ended at once by 3 vblanks lost in 60 frames
    // (the next try waits twice as long, up to a minute; a try that holds 120
    // frames keeps the full scale). At least 30 frames between two changes, so
    // it never flaps; frames at the full scale are composed exactly as before.
    // MELONDS_NANO_COMPOSE_DROP=0: never
    const bool composeDropOn = !(getenv("MELONDS_NANO_COMPOSE_DROP") && getenv("MELONDS_NANO_COMPOSE_DROP")[0] == '0');
    bool composeLow = false, composeDeltaKnown = false;
    double composeFull[8] {}, composeLowG[8] {};
    int composeNFull = 0, composeNLow = 0, composeFit = 0, composeSince = 0;
    double composeAtDrop = 0.0, composeDelta = 500.0;
    int composeScaleOf[64] {};              // the frame was composed a step lower (1)
    int composeLost[60] {}, composeLostPos = 0, composeTryWait = 300;
    bool composeTrying = false;
    // Motion smoothing's exact mode (its painter) costs more GPU time than the estimating
    // passes alone, a screen at 30 fps painted at quarter pixels the most. Where it makes a
    // frame's work (its start to its fence) run past its period, so that vblanks are lost,
    // the estimating passes take its place: the frames stay on time and every refresh
    // still shows an in-between picture. Back to the painter once the frame's work with the
    // estimating passes plus the painter's measured extra fits the period for a second, else
    // a try after a wait that doubles each time a step back loses vblanks again (from 10 s up
    // to 2 minutes; one that holds 3 s resets it). Judged from the 30th frame shown on.
    bool smoothExactWanted = false, smoothExactLow = false, smoothExactTrying = false, smoothExactDeltaKnown = false;
    double smoothExactWork[8] {}, smoothClassicWork[8] {}, smoothExactDelta = 0.0;
    int smoothExactN = 0, smoothClassicN = 0, smoothExactSince = 0, smoothExactFit = 0, smoothExactTryWait = 600;
    // (a step back that loses vblanks again within 3 s: the next needs twice as long a fit
    // and waits twice as long for a try; 3 s held resets both)
    int smoothExactFitNeed = 60;
    double smoothSafeWork = 0.0;
    bool smoothSafeLight = false;
    bool smoothExactProbation = false;
    // (tests, MELONDS_NANO_SMOOTH_GOVERN=0: the painter whatever it costs)
    const bool smoothGovern = !(getenv("MELONDS_NANO_SMOOTH_GOVERN") && getenv("MELONDS_NANO_SMOOTH_GOVERN")[0] == '0');
    int smoothExactLost[60] {}, smoothExactOver[60] {}, smoothExactPos = 0, smoothExactDowns = 0;
    // (the renderer's cuts: a heavy scene behind a fade it built a step lower
    // before any frame was late, VKRenderer::CutDowns(). Its composition goes
    // the step lower with it at once, as the lost vblanks would have it a few
    // frames later; the way back up is the usual one)
    uint64_t composeCuts = 0;
    uint64_t composeFramesSeen = 0, composeLowFrames = 0, composeStretches = 0, composeLongest = 0, composeRun = 0, composeDowns = 0;
    double tightReserve = 2500.0;
    int64_t tightLastSlept = -10;           // the last frame that slept this way
    bool lastTight = false;                 // the frame planned last was paced this way
    bool lastTightZone = false;             // ... because its work does not fit a period
    int tightTail = 0;                      // frames left behind a paced stretch that tell the margins nothing
    // A period late at 60: a scene can make every vblank and still flip each
    // frame one period later than it could. The plan starts frames by the
    // GPU's queue ahead (its start is tied to the previous frame, not to the
    // vblank), the loop runs a little under a period, every frame starts a
    // little earlier against the vblanks than the one before until the one
    // frame in flight stops it, and from then on each frame is done most of a
    // period before its flip with the input long read (Sonic's bonus course
    // after the load: 10 ms of work, input to flip 26-33 ms for seconds). No
    // margin or model sees it: nothing is ever late. When the tightest of the
    // last six frames had more than 8 ms between commit and flip and no vblank
    // was lost among them, the frames are paced by the measured spare time as
    // the tight scenes are (with 4 ms left between commit and flip, what the
    // plan leaves in such scenes when it is right), which walks the start back
    // until the frames take the first vblank their fence makes. Back to the
    // plan once it starts frames where the pacing does (see there), or when two
    // vblanks are lost in one stretch (then not again for 120 frames: a scene
    // that loses vblanks whatever the start is gains nothing here). The frames
    // paced this way and the eight behind a stretch carry no target (the plan
    // and the panel disagree around the change): no miss of theirs moves a margin.
    // MELONDS_NANO_SPARE=0: the plan as before
    const char* spareEnv = getenv("MELONDS_NANO_SPARE");
    const bool sparePace = !(spareEnv && spareEnv[0] == '0');
    constexpr int64_t kSpareQueued = 1000;      // us a paced frame may be submitted ahead of the GPU
    int spareHeld = 0;
    bool spareOn = false, spareNewLost = false;
    int spareCool = 0, spareSane = 0, spareLost = 0, spareSame = 0;
    const double kSpareReserve = getenv("MELONDS_NANO_SPARE_US") ? atof(getenv("MELONDS_NANO_SPARE_US")) : 4000.0;
    // The reserve counts from the commit, and was set for the paired write,
    // whose hold is at most the 0.7 ms guard. Where the flip thread holds a
    // longer guard (a kernel that writes port by port: 2.5 ms) a frame that
    // took 1.5 ms more than the ones the spare time was measured on was held
    // for the vblank after: a light scene that paces this way lost one every
    // few seconds (the parade of Mario vs. Donkey Kong: 5 to 8 in 40 s). The
    // reserve stays that far beyond the hold. MELONDS_NANO_SPAREGUARD=0: as before
    const bool spareGuard = !(getenv("MELONDS_NANO_SPAREGUARD") && getenv("MELONDS_NANO_SPAREGUARD")[0] == '0');
    auto spareReserve = [&]() -> double
    {
        return kSpareReserve + (spareGuard ? (double)std::max(0, drm.CurrentHoldUs() - MelonNano::DrmScanout::PairedLatchGuardUs) : 0.0);
    };
    // A margin floor for light scenes. Paced just in time, a frame has the
    // learnt margin alone between its fence and the edge, and the margin is
    // learnt from how late fences came before: guard + 0.3 ms until it has 120
    // samples, the 99.8th percentile of the lateness after. The frame that took
    // a few milliseconds more than the ones before it (a game frame that unpacks
    // the next part of a scene, 3.4 -> 7.6 ms of emulation; a layer the GPU
    // starts drawing, 0.3 -> 2.9 ms) lost its vblank and the frame before it
    // showed twice, a flicker in every effect a game draws by alternating
    // frames (Mario vs. Donkey Kong's parade: one to three in 40 s on every
    // device, at the same frames). A frame whose model (CPU and GPU parts) and
    // guard leave at least 2 ms of kLightCapUs (13 ms) now starts no later
    // than its model, the guard and lightSpare before the vblank it aims at,
    // and never more than 13 ms before it (at once when that is past). The
    // vblank aimed at is the same, nothing is queued; heavy scenes, tight
    // scenes and the spare time pacing are as before (a spare time reserve of
    // the same size raised the FFTA2 classroom's input to flip p90 from 14.5 to
    // 16.1 ms on the Plus for one vblank in two minutes of the parade). Input to
    // flip in a light scene rises by what the floor adds to the learnt margin
    // and never past 13 ms. Everywhere it raised input to flip in gameplay (the
    // Pokemon walk 11.3 -> 13.4 ms on the RG DS units), so it only holds while
    // nobody plays: on a frame of the fade or camera class of the concession
    // below, or after lightIdle frames with nothing held or pressed (90, the
    // fade class's own count). Gameplay keeps its start; the first press
    // after such a stretch is read by a frame that started up to the floor
    // earlier, the frames after it are planned without it. Not within 600
    // frames of a tight scene, as the concession: a scene that goes in and out
    // of the tight pacing (Golden Sun's title, its fades) lost more with some
    // of its frames started differently (three in a row at a fade's end).
    // Where nobody plays latency has no bar, so the floor takes what the cap
    // leaves: the parade's bursts of first-run JIT compiles (105 to 419 new
    // blocks in one frame, 25 us each: 10.7 to 12.9 ms of work against 6.8)
    // need the whole 13 ms.
    // MELONDS_NANO_LIGHTSPARE=<us> (default 6000; 0: off), MELONDS_NANO_LIGHTIDLE=
    // <frames> (default 90; 0: every frame of a light scene, as an opt-in before)
    const double lightSpare = getenv("MELONDS_NANO_LIGHTSPARE") ? atof(getenv("MELONDS_NANO_LIGHTSPARE")) : 6000.0;
    const int lightIdle = getenv("MELONDS_NANO_LIGHTIDLE") ? atoi(getenv("MELONDS_NANO_LIGHTIDLE")) : 90;
    constexpr double kLightCapUs = 13000.0, kLightMinUs = 2000.0;
    uint64_t lightFrames = 0;
    double spareAhead = 0.0;                // the paced start minus the plan's, smoothed
    int flipsSinceLost = 0;
    double spareExtra[64] {};               // by frame number: sleep beyond the loop's gain while pacing such a stretch
    int64_t leadNewestFrame = -1;           // the newest frame whose flip is in leadRecent
    uint64_t spareEntries = 0, spareFrames = 0;
    bool tightSlept[64] {};                 // by frame number: slept on the measured spare time
    uint64_t tightFrames = 0, tightSleeps = 0;
    const char* lateStartEnv = getenv("MELONDS_NANO_LATESTART");
    const bool lateStart = pacer && !uncapped && !(lateStartEnv && lateStartEnv[0] == '0');
    double lateDelay[kPostKinds] {};
    int lateClass = -1;                 // the class of the frame run last (-1: not planned by class)
    uint64_t lateBlocked0 = 0, lateBlockedUs = 0, latePreTick = 0;
    uint64_t lateFrames = 0;
    double lateSum = 0.0;
    bool prevSampled = false;       // the last frame reported fed the model
    uint64_t lastPresentTick = 0;   // the submission of the last frame handed over
    int64_t lastPlanFence = 0;
    // (the margin never goes below the flip thread's guard and a little: a fence
    // inside the guard waits for the vblank after)
    auto marginMin = [&]() { return drm.CurrentGuardUs() + 300.0; };
    const double marginMax = 10000.0;
    double margin = std::clamp((double)opt.LeadUs, marginMin(), marginMax);
    // The margin as a step up of 0.5 ms on a miss and 2 us down on every frame
    // that made its vblank came back down until the next miss, whatever the
    // load: it settled at one miss in about 250 frames by its own design (43 of
    // the ~52 repeated vblanks in 180 s of Pokemon White 2, the same count in
    // Sonic Rush), and most of them were fences 0.4 to 0.9 ms later than
    // planned, inside the guard. The margin now comes from how late the fences
    // really land against their plan: the 99.8th percentile of fence minus
    // planned fence over the last 2400 frames (stalls past a quarter period
    // left out, no margin buys those), plus the guard and the flip thread's
    // wake up, capped at 3.5 ms. A miss still adds 0.5 ms on top for the scene
    // that just got heavier, and that part fades at 5 us a frame, so a run
    // settles near one miss in 500 frames or fewer instead of aiming at one in
    // 250. MELONDS_NANO_MARGIN_PCT=0: the step controller alone, as before.
    const char* marginPctEnv = getenv("MELONDS_NANO_MARGIN_PCT");
    const bool marginPct = !(marginPctEnv && marginPctEnv[0] == '0');
    RunningPercentile latePct(2400);
    double lateLevel = -1.0;            // the percentile, refreshed every 32 samples (-1: too few yet)
    int lateSamples = 0;
    double marginBump = 0.0;
    // The loop: a frame's start to the next frame's plan (RunFrame and the
    // hand over, the waits for a free slot left out), the earliest the next
    // frame can start. In a scene whose emulation alone takes about a period
    // (Pokemon White 2 at 4x on the RK3568: 14..19 ms) a frame that misses its
    // vblank by a fraction of a millisecond is planned just in time for the
    // vblank after, so it sleeps most of a period; that sleep makes the next
    // frame miss its own vblank by a fraction again, and the run locks into
    // 30..40 fps (flips 33.3 ms apart, the CPU idle half the time) or not,
    // depending only on how the first frames fell. The start is capped so it
    // delays no flip the frames after it can make (chainCap below): the CPU
    // never idles when the frames behind need the time. Nothing is queued by
    // it (one frame in flight, input still read right before each frame); only
    // frames the cap moves start earlier, and when the loop fits a period with
    // room to spare it moves none. MELONDS_NANO_CHAIN=0: no cap, as before.
    RunningPercentile loopPct(120);
    const char* chainEnv = getenv("MELONDS_NANO_CHAIN");
    const bool chain = !(chainEnv && chainEnv[0] == '0');
    // the loop the chain is played with: a high percentile (MELONDS_NANO_CHAIN_PCT,
    // default 0.75) so the frames ahead are not planned on the lucky loops
    const char* chainPctEnv = getenv("MELONDS_NANO_CHAIN_PCT");
    const double chainPct = chainPctEnv ? std::clamp(atof(chainPctEnv), 0.0, 1.0) : 0.75;
    constexpr int kChainFrames = 6;
    // MELONDS_NANO_REPLAN=0: a frame keeps the vblank planned before its sleep
    // even when the frame in flight took it meanwhile (for comparisons)
    const char* replanEnv = getenv("MELONDS_NANO_REPLAN");
    const bool replan = !(replanEnv && replanEnv[0] == '0');
    uint64_t replans = 0;
    // Reach: the model above plans each frame from the 90th percentiles of the
    // CPU and the GPU part, added, plus the learnt margin. Two 90th
    // percentiles added describe a rarer frame than really occurs, and the
    // margin covers both their tails again after every miss, so the planner
    // often skipped a vblank the frame would have made started right away
    // (Pokemon White 2: 65 of 66 planned skips were reachable, Sonic Rush 342
    // of 345). When the GPU is not the limit the frame is also tested against
    // the time its whole work really takes (start to fence of the frames the
    // GPU took up at once: one sample for CPU and GPU together) and the reach
    // margin, which only covers the commit and adapts both ways quickly.
    // If that makes an earlier vblank the frame aims at it. Its start is never
    // later than the full model's start (so the GPU waits no longer than
    // before) and never before now (nothing queued, input still read right
    // before the frame runs): a frame that makes the earlier vblank has the
    // shorter input to flip, one that misses flips at the vblank the full
    // model would have chosen. MELONDS_NANO_REACH=0: as before.
    const char* reachEnv = getenv("MELONDS_NANO_REACH");
    const bool reach = pacer && !uncapped && !(reachEnv && reachEnv[0] == '0');
    RunningPercentile jointPct(120);
    // A tight scene's frame is started inside a window tied to the vblanks.
    // The frames of a tight scene are paced a period apart from the planned
    // start of the one before (gridPace), moved by a part of the spare time
    // the last six flips measured. Both lag the vblanks: behind a light frame
    // the next one started early by what that frame gained and, done before
    // the frame in flight had flipped, took the vblank after, most of a
    // period early; every frame behind it was then a period late (input to
    // flip 33 ms) until the spare time pacing walked the start back, which
    // leaves a vblank without a new frame. And walking later on spare times
    // measured frames ago, the start slid 3 ms a frame past the point the
    // frame could still make its vblank and the plan gave that vblank up.
    // Sonic Rush on the RG DS Plus (9 to 14 ms of work, called tight by a few
    // tenths of a millisecond) did one or the other every two seconds: 0.4 to
    // 0.6 lost vblanks a second at 3x and 4x, input to flip p90 31 to 33 ms.
    // Now the start the pacing chose is held inside two bounds, both counted
    // back from V, the first vblank the frame can take (the one after the
    // flip of the frame in flight):
    //   latest:   V less the frame's own model (the plan's CPU part and GPU
    //             part) and the tight reserve: a start past it is predicted to
    //             miss V, so the frame starts there instead (earlier, only
    //             because it would miss). Where even a start now is predicted
    //             to miss, the pacing's choice stays (its measured spare time
    //             knows such scenes better than the model).
    //   earliest: the flip before V less the shortest recent work (the 10th
    //             percentile of start to fence): a start before it would end
    //             before that flip and land a period early (later, only so
    //             that it does not wait out a whole period done).
    // When the two cross, the latest wins (a vblank kept over a frame that
    // waits). A frame moved this way leaves the pacing's own reference where
    // the frame really started. Nothing is queued; the vblank model is
    // drm.NextVblankAfter(), so the bounds follow whatever vblank grid the
    // panels run. MELONDS_NANO_TIGHTBOUND=0: as before
    const bool tightBoundOn = !(getenv("MELONDS_NANO_TIGHTBOUND") && getenv("MELONDS_NANO_TIGHTBOUND")[0] == '0');
    RunningPercentile workPct(120);         // start to fence of every sampled frame (see tightBoundOn)
    uint64_t tightBoundEarly = 0, tightBoundLate = 0;
    double reachMargin = 0.0;           // set to the floor on first use
    uint64_t reachTried = 0, reachMade = 0;
    // Last chance: when the plan (the reach test included) gives up the next
    // vblank the frame could make and aims a period later, the frame sleeps
    // most of a period and that vblank shows the previous frame again (Pokemon
    // White 2: a RunFrame of 16.5 ms instead of 14.7 left 12 ms for a frame the
    // 90th percentiles put at 14; it took 10.5 to 11.5. Sonic Rush, GPU bound
    // scenes: model 19 ms, frames 12.5). The frame then starts at once and aims
    // at the earlier vblank whenever the median work (CPU part, the GPU's queue
    // ahead of it, its own GPU part) plus the commit floor makes it. Made, the
    // repeat is gone and its input is younger than the plan's; missed, it flips
    // at the vblank the plan chose, only with its input sampled earlier. No
    // frame is queued and the margins learn nothing from it. It is for the rare
    // skip of a game that otherwise keeps up: in one that cannot (Golden Sun
    // Dark Dawn, 53 fps at 4x) every other frame qualified, the emulation ran
    // back to back and input to flip rose 1 ms on average, so a frame takes it
    // only with a token, one earned every 60 frames, three at most.
    // MELONDS_NANO_LASTCHANCE=0: as before.
    const char* lastChanceEnv = getenv("MELONDS_NANO_LASTCHANCE");
    const bool lastChance = pacer && !uncapped && !(lastChanceEnv && lastChanceEnv[0] == '0');
    uint64_t lastChanceTried = 0, lastChanceMade = 0;
    double lastChanceTokens = 3.0;
    int64_t lastFrameStartUs = 0;
    int64_t dbgCap = 0;
    // The floor (the earliest vblank a frame may aim at) is the vblank after the
    // one the frame in flight is expected to flip at: frames flip as soon as
    // their fence and the frame before allow, so the vblank planned for the
    // frame in flight (the floor before) was often a period later than its
    // flip, and the frames behind kept aiming a period further out than needed
    // and slept for it (Sonic Rush: flips a period before their targets,
    // 7..10 ms sleeps, input to flip 24 ms instead of 14..17). The expected
    // flip comes from the flip thread's queue and the frame's fence (its
    // signal time when the GPU is done, else the planned one).
    // MELONDS_NANO_FLOOR=0: the vblank planned for the frame in flight, as before.
    const char* cpuBusyEnv = getenv("MELONDS_NANO_CPUBUSY");
    const bool cpuBusy = !(cpuBusyEnv && cpuBusyEnv[0] == '0');
    uint64_t cpuBusyFrames = 0;
    const char* fenceFromNowEnv = getenv("MELONDS_NANO_FENCEFROMNOW");
    const bool fenceFromNow = !(fenceFromNowEnv && fenceFromNowEnv[0] == '0');
    const char* floorEnv = getenv("MELONDS_NANO_FLOOR");
    const bool flipFloor = !(floorEnv && floorEnv[0] == '0');
    // The CPU part (start to last submission) of the frame handed over last,
    // written by the render worker when it submits. Its flip result comes a
    // frame or two later (later still behind a miss), so when the emulation
    // got heavier from one frame to the next the frames after it were still
    // planned with the light frames' CPU time and missed one after another
    // (Pokemon White 2 leaving a menu: 3.7 -> 7.5 ms, three misses in a row).
    // The planner takes it at once, like the latest sample of the percentile.
    // MELONDS_NANO_FRESHCPU=0: only the samples of the frames that flipped.
    const char* freshEnv = getenv("MELONDS_NANO_FRESHCPU");
    const bool freshCpu = !(freshEnv && freshEnv[0] == '0');
    std::atomic<int64_t> handedStartUs {0}, handedCpuUs {0};
    Window win, total;
    std::vector<double> latencies;     // input -> flip, every frame, for the summary percentiles
    latencies.reserve(1 << 16);
    // panels on clocks of their own (DrmScanout::FreeRunning()): the upper panel's input -> flip
    // and the upper minus the lower panel's flip of each frame, for the summary too
    std::vector<double> latenciesTop, panelOffsets, doneFlipTop, doneFlipBottom;
    int64_t lastTarget = 0;
    int64_t lastFlip = 0;
    const int64_t tStart = NowUs();
    int64_t tWin = tStart;
    bool firstFlipTold = false;
    int frame = 0, presented = 0;
    int overlayFrame0 = 0;     // the frame count at the start of the stats window
    // the post (90th percentile, or the level of the last frames when higher)
    // and the median post for a frame whose queue holds work of this kind
    auto postFor = [&](int kind, double p, bool high) -> double
    {
        if (kindsMixed && kind >= 0 && postKindPct[kind].Fresh(presented) >= kPostKindMin)
        {
            const FramePercentile& k = postKindPct[kind];
            return high ? std::max(k.Get(presented, p, 0.0), k.Recent(presented, 0.0)) : k.Get(presented, p, 0.0);
        }
        // (a whole scene's kind without its samples yet, see wholeKind)
        if (kind >= 4 && kind < kPostKinds)
        {
            const double all = high ? std::max(postPct.Get(p, 0.0), postPct.Recent(0)) : postPct.Get(p, 0.0);
            return presented < kWholeQuiet ? all : std::max(all, wholeSeed > 0.0 ? wholeSeed : postWorst);
        }
        return high ? std::max(postPct.Get(p, 0.0), postPct.Recent(0)) : postPct.Get(p, 0.0);
    };
    int64_t presentedStarted = 0, presentedReported = 0;   // frames handed over / reported by the flip thread
    // (applyDisplay moves them when the screens change places)
    int bottom = drm.BottomPanel(), top = drm.TopPanel();

    // Auto frameskip (on; MELONDS_NANO_AUTOSKIP=0: off). A frame that flips a
    // vblank late leaves the game a frame behind the clock for good: that
    // vblank shows the frame before again, every frame after it is shown a
    // period later than it was meant to be, and the sound runs a frame's worth
    // short, which the output makes up by lengthening it. A catch-up frame runs
    // the emulation of one frame without showing it, so the next shown frame is
    // the one the clock is at again: SetFrameShown() as for a fast forward's
    // unseen frames, no output composed and the 2D engines idle unless the
    // frame captures, and its 3D scene not drawn either. That scene is drawn at
    // line 215 of the frame in front of it, so the frame in front is chosen in
    // the plan: it runs with SetFrameShown(true, false), and its line 215
    // passes the scene over unless a display capture is likely (the renderer's
    // CaptureLikely(); a capture or a show after all draws it at line 0, as for
    // a fast forward). What the game can read (captures, VRAM, the geometry
    // engine, every register) is made as always; only a picture nobody sees is
    // not drawn. The frame behind a late one waits about a period more than
    // usual (it aims at the vblank after the one the late frame took: the
    // Pokemon White 2 title 15.5 ms instead of 2, Solatorobo's clouds 10 ms in
    // the slot wait); the frame in front starts as early as it and the catch-up
    // frame need to be done before the next shown frame's start, never more
    // than a period earlier than its plan (its input is read that much
    // earlier), and the next shown frame keeps its plan: its start, its vblank,
    // its input. The catch-up frame samples no input (the keys and the touch of
    // the frame before), nothing is queued, its sound goes out with the next
    // frame's feed. Only for minor dips: the game at most kSkipMaxDeficit frames
    // behind the vblanks since the last frame on time, not for longer than a
    // second (then it stays behind, as before), not while more than kSkipLostMax
    // vblanks were lost in the last 60 (a sustained slowdown: no run of
    // catch-ups), at most kSkipPerSec catch-ups in 60 frames with kSkipGap
    // frames between two (never two in a row), not in a tight scene, and only
    // when the CPU time is there (the 90th percentiles of a shown frame and of
    // a catch-up frame and a safety). A scene drawn after all for a capture is
    // GPU work no frame planned for: then the GPU must also draw two scenes and
    // a frame's own part in one period. The frame behind a catch-up is planned
    // with kSkipLeadUs more margin and teaches the pacer nothing. How late the
    // game is comes from the flips seen (the anchor moves on those only) and
    // from the newest frame's flip as the flip thread expects it.
    // MELONDS_NANO_AUTOSKIP_FORCE=<n>: a test pattern, every n-th frame is a
    // catch-up frame whatever the timing (the game state must not change);
    // MELONDS_NANO_AUTOSKIP_RATE, _GAP, _DEFICIT, _LOST, _SAFETY_US: the limits
    auto envInt = [](const char* name, int def) { const char* e = getenv(name); return e && e[0] ? atoi(e) : def; };
    const int autoSkipForce = envInt("MELONDS_NANO_AUTOSKIP_FORCE", 0);
    const int testSpeedPct = envInt("MELONDS_NANO_TEST_SPEED", 0);
    int64_t testSpeedT0 = 0;
    int64_t testSpeedFrames = 0;
    const bool autoSkip = pacer && !uncapped && !opt.FreeRun && (envInt("MELONDS_NANO_AUTOSKIP", 1) != 0 || autoSkipForce > 0);
    constexpr int kSkipWindow = 60;                 // the rolling second, in frames and in vblanks
    // (not const: a two-player session sets its own, see dualNetOn)
    int kSkipPerSec = std::max(1, envInt("MELONDS_NANO_AUTOSKIP_RATE", 3));
    int kSkipGap = std::max(2, envInt("MELONDS_NANO_AUTOSKIP_GAP", 3));
    int kSkipMaxDeficit = std::max(1, envInt("MELONDS_NANO_AUTOSKIP_DEFICIT", 2));
    int kSkipLostMax = envInt("MELONDS_NANO_AUTOSKIP_LOST", 3);
    const double kSkipSafetyUs = (double)envInt("MELONDS_NANO_AUTOSKIP_SAFETY_US", 1500);
    // The frame behind a catch-up frame runs a little slower than its plan says
    // (the GPU draws the extra scene beside it: on the Pokemon White 2 title 1.4 ms
    // more of CPU, and it lost its vblank by 0.4 ms). It is planned with this much
    // more margin, taken out of the room the catch-up needs: at most this much
    // more input to flip, on that one frame (MELONDS_NANO_AUTOSKIP_LEAD_US)
    const double kSkipLeadUs = (double)envInt("MELONDS_NANO_AUTOSKIP_LEAD_US", 1000);
    bool skipAnchored = false;              // the game was on time at skipAnchorUs with frame skipAnchorFrame
    int64_t skipAnchorUs = 0;
    int skipAnchorFrame = 0;
    int skipBehind = 0;                     // decisions in a row with the game behind
    int64_t skipFlipFrame = -1;             // the frame number of the last flip seen (lastFlip)
    int64_t skipLastFrame = -1000;          // the last catch-up frame
    int64_t skipRecent[8] {};               // the frame numbers of the last catch-ups
    int skipRecentPos = 0;
    int lostRing[kSkipWindow] {}, lostPos = 0, lostSum = 0;     // lost vblanks of the last 60 flips
    bool catchUpBehind[64] {};              // by frame number: the shown frame right behind a catch-up
    bool catchUpAfter[64] {};               // ... and the one after it
    RunningPercentile runPct(120);          // a shown frame's run time on the emulation thread, us
    RunningPercentile skipCostPct(32);      // a catch-up frame's, us
    int skipCostCount = 0;
    Accum skipCost, skipEarlyMs;            // the catch-up frames' run time; how much earlier the frame in front started, ms
    int64_t skipPreFrame = -1;              // the frame in front of the catch-up frame to come
    uint64_t skipPreScenes = 0;             // the renderer's count of scenes passed over when it started
    int64_t skipPreNextStart = 0, skipPreNextVbl = 0, skipPreTarget = 0;
    int64_t skipCaptureFrame = -100000;     // the last frame whose queue held a display capture
    bool skipScene = false;                 // the last catch-up frame's scene was drawn (a capture)
    uint64_t skipNoRoom = 0, skipNoGpu = 0, skipRate = 0, skipTight = 0, skipForgiven = 0, skipSustained = 0;
    uint64_t skipPres = 0, skipScenesDrawn = 0, skipCancelGpu = 0, skipCancelLate = 0, skipCancelOther = 0, skipCancelOnTime = 0, skipFollowLost = 0;
    for (int i = 0; i < 8; i++)
        skipRecent[i] = -1000;
    if (autoSkip)
        fprintf(stderr, "melonds-nano: auto frameskip on%s\n", autoSkipForce > 0 ? " (test pattern)" : "");

    // the chunk size on the system driver (MELONDS_NANO_CHUNK_AUTO=0: the fixed
    // 96 lines), see process(). The thresholds are ratios of the GPU's part
    // after the hand over (as for 96-line chunks) to the emulation time
    const char* chunkAutoEnv = getenv("MELONDS_NANO_CHUNK_AUTO");
    const bool chunkAuto = !chunkByHand && driver.Name == "system" && !(chunkAutoEnv && chunkAutoEnv[0] == '0');
    const double chunkHi = getenv("MELONDS_NANO_CHUNK_HI") ? atof(getenv("MELONDS_NANO_CHUNK_HI")) : 0.6;
    const double chunkLo = getenv("MELONDS_NANO_CHUNK_LO") ? atof(getenv("MELONDS_NANO_CHUNK_LO")) : 0.35;
    // with the 64-line chunks each chunk also goes out in two submissions
    // (VKRenderer::SetChunkSplit(); MELONDS_NANO_CHUNK_SPLIT=0: never)
    const bool chunkSplit = !(getenv("MELONDS_NANO_CHUNK_SPLIT") && getenv("MELONDS_NANO_CHUNK_SPLIT")[0] == '0');
    double chunkGpuAvg = -1.0, chunkEmuAvg = 0.0;
    int chunkFrames = 0;
    // (tests) MELONDS_NANO_BAR_TRACE=1 with the GammaOS sync test ROM (drastic-nano/tests/
    // nds-synctest): when a frame lands, the frame number its picture carries (the ROM's
    // barcode, read from the scanout image on the lower panel) against the counter the ROM
    // is at in DS RAM then (SyncCtrl.frame9, the frame it prepares): how many frames the
    // emulation is past what the panels show, nothing else changed
    const bool barTrace = getenv("MELONDS_NANO_BAR_TRACE") && getenv("MELONDS_NANO_BAR_TRACE")[0] == '1';
    std::vector<uint8_t*> barMaps;
    std::map<int, int> barGaps;
    int barBad = 0;
    auto barNote = [&](const MelonNano::FlipResult& r, int lower)
    {
        // (every 16th frame: reading the scanout image back costs the frame loop a few ms)
        if (r.Slot < 0 || r.Slot >= present.NumSlots() || (presentedReported & 15) != 0)
            return;
        const MelonNano::DrmBuffer& b = present.Buffer(r.Slot);
        const MelonNano::DrmPanel& lp = drm.Panel(lower);
        if (lp.Quarters() != 0 || b.DmaBufFd < 0 || !b.Size)
            return;
        barMaps.resize(present.NumSlots(), nullptr);
        uint8_t*& map = barMaps[r.Slot];
        if (!map)
        {
            void* m = mmap(nullptr, b.Size, PROT_READ, MAP_SHARED, b.DmaBufFd, 0);
            if (m == MAP_FAILED)
                return;
            map = (uint8_t*)m;
        }
        const float sc = std::min(lp.ScanW / 256.0f, lp.ScanH / 192.0f);
        const int ox = (int)floorf((lp.ScanW - 256.0f * sc) * 0.5f), oy = (int)floorf((lp.ScanH - 192.0f * sc) * 0.5f);
        const int y = (int)drm.PanelRow(lower) + oy + (int)(61.5f * sc);
        uint32_t code = 0;
        dma_buf_sync sy {DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
        ioctl(b.DmaBufFd, DMA_BUF_IOCTL_SYNC, &sy);
        for (int i = 0; i < 24; i++)
        {
            const int x = ox + (int)((36 + 8 * i) * sc);
            const uint8_t* px = map + (size_t)y * b.Pitch + (size_t)x * 4;
            code = (code << 1) | ((px[0] + px[1] + px[2]) > 384 ? 1u : 0u);
        }
        sy.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
        ioctl(b.DmaBufFd, DMA_BUF_IOCTL_SYNC, &sy);
        const uint32_t f = code >> 4;
        if (((f ^ (f >> 4) ^ (f >> 8) ^ (f >> 12) ^ (f >> 16)) & 0xF) != (code & 0xF))
        {
            barBad++;
            return;
        }
        const uint32_t live = *(const uint32_t*)&nds->MainRAM[0x0230001C & nds->MainRAMMask & ~3u];
        const int gap = (int)((live - f) & 0xFFFFF);
        barGaps[gap]++;
        if (barGaps[gap] == 1 || (presentedReported % 320) == 0)
            fprintf(stderr, "bar: frame %lld landed showing ROM frame %u, the ROM prepares %u (%d past what is shown)\n",
                    (long long)r.FrameNo, f, live & 0xFFFFF, gap);
    };
    // Motion smoothing (MotionSmooth.h): the second commit of each smoothed frame, the
    // frame's own picture a panel refresh after its in-between one: when the full picture
    // is up (input -> follow), how far after the lead it landed (one refresh, else a
    // missed refresh), the ones that could not be made
    struct SmoothFollowStats
    {
        std::vector<double> InputFull;      // input sampled -> the frame's own picture up, ms
        uint64_t Follows = 0, Skipped = 0, OffRefresh = 0, Leads = 0;
        int64_t LastLeadFlip = 0;
    } smoothStats;
    auto smoothFollow = [&](const MelonNano::FlipResult& r)
    {
        smoothStats.Follows++;
        if (r.FollowSkipped || !r.Ok)
        {
            smoothStats.Skipped++;
            return;
        }
        if (!r.HasFlipTime)
            return;
        const int64_t flip = r.FlipUs[bottom];
        if (r.FrameStartUs && flip > r.FrameStartUs)
            smoothStats.InputFull.push_back((flip - r.FrameStartUs) / 1000.0);
        // (one panel refresh after the lead's flip, within a quarter of one)
        const double per = drm.PanelPeriodUs();
        if (smoothStats.LastLeadFlip && std::abs((double)(flip - smoothStats.LastLeadFlip) - per) > per * 0.25)
            smoothStats.OffRefresh++;
    };

    // (tests) MELONDS_NANO_SMOOTH_DUMP=FIRST:COUNT[:DIR]: the scanout images of COUNT shown
    // frames from the FIRST-th on, written as they reached the panels: <DIR>/f<n>_a.ppm the
    // frame's in-between image (motion smoothing on) and f<n>_b.ppm its own, whole buffers
    // (both panels' parts as they scan). The writes stall the frame loop: capture runs only
    int smoothDumpFirst = -1, smoothDumpCount = 0;
    std::string smoothDumpDir = "/data/local/tmp";
    if (const char* e = getenv("MELONDS_NANO_SMOOTH_DUMP"); e && *e)
    {
        smoothDumpFirst = atoi(e);
        if (const char* c = strchr(e, ':'))
        {
            smoothDumpCount = atoi(c + 1);
            if (const char* d = strchr(c + 1, ':'))
                smoothDumpDir = d + 1;
        }
    }
    auto smoothDump = [&](const MelonNano::DrmBuffer& b, const std::string& path)
    {
        if (b.DmaBufFd < 0 || !b.Size || !b.Pitch)
            return;
        void* m = mmap(nullptr, b.Size, PROT_READ, MAP_SHARED, b.DmaBufFd, 0);
        if (m == MAP_FAILED)
            return;
        dma_buf_sync sy {DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
        ioctl(b.DmaBufFd, DMA_BUF_IOCTL_SYNC, &sy);
        // (MELONDS_NANO_SMOOTH_DUMP_HALF=1: half the size each way, each pixel the mean of its 2 x 2, for
        // captures of 30 s and more)
        static const bool half = getenv("MELONDS_NANO_SMOOTH_DUMP_HALF") && getenv("MELONDS_NANO_SMOOTH_DUMP_HALF")[0] == '1';
        if (FILE* f = half ? fopen(path.c_str(), "wb") : nullptr)
        {
            fprintf(f, "P6\n%u %u\n255\n", b.Width / 2, b.Height / 2);
            std::vector<uint8_t> row((size_t)(b.Width / 2) * 3);
            for (uint32_t y = 0; y + 1 < b.Height; y += 2)
            {
                const uint8_t* p0 = (const uint8_t*)m + b.Offset + (size_t)y * b.Pitch;
                const uint8_t* p1 = p0 + b.Pitch;
                for (uint32_t x = 0; x + 1 < b.Width; x += 2)
                    for (int c = 0; c < 3; c++)
                        row[(x / 2) * 3 + c] = (uint8_t)((p0[x * 4 + c] + p0[x * 4 + 4 + c] + p1[x * 4 + c] + p1[x * 4 + 4 + c] + 2) / 4);
                fwrite(row.data(), 1, row.size(), f);
            }
            fclose(f);
        }
        else if (FILE* f = fopen(path.c_str(), "wb"))
        {
            fprintf(f, "P6\n%u %u\n255\n", b.Width, b.Height);
            std::vector<uint8_t> row((size_t)b.Width * 3);
            for (uint32_t y = 0; y < b.Height; y++)
            {
                const uint8_t* px = (const uint8_t*)m + b.Offset + (size_t)y * b.Pitch;
                for (uint32_t x = 0; x < b.Width; x++)
                {
                    row[x * 3 + 0] = px[x * 4 + 0];
                    row[x * 3 + 1] = px[x * 4 + 1];
                    row[x * 3 + 2] = px[x * 4 + 2];
                }
                fwrite(row.data(), 1, row.size(), f);
            }
            fclose(f);
        }
        sy.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
        ioctl(b.DmaBufFd, DMA_BUF_IOCTL_SYNC, &sy);
        munmap(m, b.Size);
    };
    // (tests, MELONDS_NANO_SMOOTH_SCAN=FIRST:COUNT[:DIR]: each in-between checked as the game runs, SmoothScan.h)
    MelonNano::SmoothScan smoothScan;
    smoothScan.Init();
    // (tests, MELONDS_NANO_SMOOTH_AUDIT_REF / _AUDIT: every picture against the real frames of the same play, SmoothAudit.h)
    MelonNano::SmoothAudit smoothAudit;
    smoothAudit.Init();
    auto smoothScanFeed = [&](const MelonNano::FlipResult& r)
    {
        const MelonNano::DrmBuffer& real = present.Buffer(r.Slot);
        const MelonNano::DrmBuffer* lead = present.Lead(r.Slot);
        if (real.DmaBufFd < 0 || !real.Size || !real.Pitch)
            return;
        auto map = [](const MelonNano::DrmBuffer& b) -> uint8_t*
        {
            void* m = mmap(nullptr, b.Size, PROT_READ, MAP_SHARED, b.DmaBufFd, 0);
            if (m == MAP_FAILED)
                return nullptr;
            dma_buf_sync sy {DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
            ioctl(b.DmaBufFd, DMA_BUF_IOCTL_SYNC, &sy);
            return (uint8_t*)m;
        };
        auto unmap = [](const MelonNano::DrmBuffer& b, uint8_t* m)
        {
            if (!m)
                return;
            dma_buf_sync sy {DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ};
            ioctl(b.DmaBufFd, DMA_BUF_IOCTL_SYNC, &sy);
            munmap(m, b.Size);
        };
        uint8_t* mr = map(real);
        const bool leadOk = lead && lead->DmaBufFd >= 0 && lead->Size == real.Size && lead->Pitch == real.Pitch;
        uint8_t* ml = leadOk ? map(*lead) : nullptr;
        if (mr && smoothScan.Wants(presented))
            smoothScan.Feed(presented, ml ? ml + lead->Offset : nullptr, mr + real.Offset, real.Width, real.Height, real.Pitch);
        if (mr && smoothAudit.On())
            smoothAudit.Feed(presented, (long)r.FrameNo, ml ? ml + lead->Offset : nullptr, mr + real.Offset, real.Width, real.Height, real.Pitch);
        unmap(real, mr);
        if (ml)
            unmap(*lead, ml);
    };
    auto process = [&](const MelonNano::FlipResult& r)
    {
        if (r.Ok && r.Slot >= 0 && (smoothScan.Wants(presented) || smoothAudit.On())) [[unlikely]]
            smoothScanFeed(r);
        if (smoothDumpFirst >= 0 && r.Ok && r.Slot >= 0 && presented >= smoothDumpFirst &&
            presented < smoothDumpFirst + smoothDumpCount) [[unlikely]]
            fprintf(stderr, "smooth: dump: frame %d\n", (int)presented);
        if (smoothDumpFirst >= 0 && r.Ok && r.Slot >= 0 && presented >= smoothDumpFirst &&
            presented < smoothDumpFirst + smoothDumpCount) [[unlikely]]
        {
            char n[48];
            snprintf(n, sizeof(n), "/f%05d", presented);
            if (const MelonNano::DrmBuffer* lead = present.Lead(r.Slot))
                smoothDump(*lead, smoothDumpDir + n + "_a.ppm");
            smoothDump(present.Buffer(r.Slot), smoothDumpDir + n + "_b.ppm");
        }
        const double P = drm.PeriodUs();
        presentedReported++;
        if (!r.Ok)
        {
            slotBusy[r.Slot] = false;
            win.Failed++;
            total.Failed++;
            return;
        }
        if (onScreen >= 0 && onScreen != r.Slot)
            slotBusy[onScreen] = false;
        onScreen = r.Slot;
        presented++;
        // a game resumed at boot: every game frame shown until Android has started (nano_boot_window.h)
        if (bootWindow) [[unlikely]]
        {
            nano_boot_window_frame((float)(1e6 / P), BootWindowUnderruns);
            bootWindow = nano_boot_window_open() != 0;
            bootWindowClosed = !bootWindow;
        }
        if (!r.HasFlipTime)
        {
            // no flip time for this commit: keep it out of the pacing stats and the latencies
            lastFlip = 0;
            return;
        }

        const int64_t flip = r.FlipUs[bottom];
        if (r.Lead) [[unlikely]]
        {
            smoothStats.Leads++;
            smoothStats.LastLeadFlip = flip;
            // (tests: MELONDS_NANO_SMOOTH_LOG=N, the GPU's counts every N-th smoothed frame)
            static const int every = getenv("MELONDS_NANO_SMOOTH_LOG") ? atoi(getenv("MELONDS_NANO_SMOOTH_LOG")) : 0;
            if (every > 0 && smoothStats.Leads % every == 0)
            {
                const MelonNano::MotionSmooth::Stats st = present.SmoothStats();
                fprintf(stderr, "smooth: frame %lld plan %u smoothed %u whole %u | top changed %u missed %u seams %u differ %u mode %u | "
                                "bottom changed %u missed %u seams %u differ %u mode %u | painted %u %u, check misses %u %u\n",
                        (long long)r.FrameNo, st.Frames, st.Smoothed,
                        st.Whole, st.Last[0], st.Last[1], st.Last[2], st.Last[6], st.Last[8], st.Last[3], st.Last[4], st.Last[5],
                        st.Last[7], st.Last[9], st.Painted[0], st.Painted[1], st.PaintMissLast[0], st.PaintMissLast[1]);
            }
        }
        // (the frame behind a catch-up frame, see autoSkip: its queue held one
        // 3D scene more than its kind says, nothing of it is a sample)
        bool learn = true, afterCatchUp = false;
        if (r.FrameNo >= 0 && catchUpBehind[r.FrameNo & 63]) [[unlikely]]
        {
            catchUpBehind[r.FrameNo & 63] = false;
            catchUpAfter[(r.FrameNo + 1) & 63] = true;
            learn = false;
        }
        else if (r.FrameNo >= 0 && catchUpAfter[r.FrameNo & 63]) [[unlikely]]
        {
            catchUpAfter[r.FrameNo & 63] = false;
            afterCatchUp = true;
        }
        if (!firstFlipTold)
        {
            firstFlipTold = true;
            fprintf(stderr, "melonds-nano: first frame on the panels %.1f ms after the start, %.1f ms into the frame loop\n",
                    (flip - tProcessUs) / 1000.0, (flip - tStart) / 1000.0);
        }
        const double emu = (r.EmuDoneUs - r.FrameStartUs) / 1000.0;
        const double queue = (r.SubmitUs - r.EmuDoneUs) / 1000.0;
        const double gpu = (r.FenceUs - r.SubmitUs) / 1000.0;
        if (chunkAuto && r.FenceUs > r.SubmitUs)
        {
            // A third chunk costs the emulation thread a little (more with its
            // split submissions) and takes a third of the 2D work off the GPU's
            // part after the hand over: worth it while the GPU's share of the
            // frame is large next to the emulation's (Sonic Rush ~1, light
            // scenes too; Pokemon White 2 and Golden Sun ~0.25, where the extra
            // emulation time only moves misses closer). The GPU part counts as
            // the 96-line chunk would have it (it scales with the lines handed
            // over at VBlank), so the measure does not depend on the chunk size
            // it chooses and the hysteresis is real. Averages of the last ~32
            // frames, nothing decided in the first 120 (the start is no sample)
            const int lines = vk->GetChunkLines();
            const int atVBlank = 192 - (191 / std::max(lines, 1)) * lines;
            const double gpu96 = gpu * 96.0 / std::max(atVBlank, 1);
            if (chunkGpuAvg < 0.0)
            {
                chunkGpuAvg = gpu96;
                chunkEmuAvg = emu;
            }
            chunkGpuAvg += (gpu96 - chunkGpuAvg) / 32.0;
            chunkEmuAvg += (emu - chunkEmuAvg) / 32.0;
            const double share = chunkGpuAvg / std::max(chunkEmuAvg, 0.5);
            if (++chunkFrames > 120)
            {
                if (lines == 96 && share > chunkHi)
                {
                    vk->SetChunkLines(64);
                    vk->SetChunkSplit(chunkSplit);
                }
                else if (lines == 64 && share < chunkLo)
                {
                    vk->SetChunkLines(96);
                    vk->SetChunkSplit(false);
                }
            }
        }
        const double work = (r.FenceUs - r.FrameStartUs) / 1000.0;
        const double cf = (flip - r.CommitUs) / 1000.0;
        const double inf = (flip - r.FrameStartUs) / 1000.0;
        const double skew = r.FlipUs[top] && r.FlipUs[bottom] ? std::abs((double)(r.FlipUs[top] - r.FlipUs[bottom])) : 0;
        workMax.Add((double)(r.FenceUs - r.FrameStartUs));
        // the first frame is no sample of the game's load: it compiles the code the
        // JIT has not seen and creates the renderer's first pipelines (50 ms of
        // emulation and 50 ms of recording on Pokemon White 2). As the 90th
        // percentile of the first ten frames it had the pacer plan 60 ms ahead
        // until frame 12 and then wait out the targets planned that far ahead:
        // a 50 ms hole in the first second of every run
        // Nor is the time the GPU kept busy after the first frame's fence
        // (what it submitted after its hand over: the first touch of the
        // images the game creates, 20 to 30 ms) a post sample: as the 90th
        // percentile of the first ten it had the pacer plan 30 ms ahead and
        // drop every other vblank until frame 13. A post sample needs the
        // fence of a sampled frame before it; the second frame's own
        // samples are what the third frame is planned with.
        const int64_t ready = gpuClock.Running() ? gpuClock.DoneUs(r.PreTick) : 0;
        auto behindPrev = [&](const MelonNano::FlipResult& f) { return prevFenceUs > f.SubmitUs; };
        // the first frame of another 3D scale: its GPU figures start over (see scaleGpu)
        if (scaleGpu && r.SceneScale > 0)
        {
            if (gpuScale && r.SceneScale != gpuScale)
            {
                postPct.Renew();
                ownPct.Renew();
                jointPct.Renew();
                tailPct.Renew();
                for (FramePercentile& t : postKindPct)
                    t.Renew();
                // (the seeds of the whole scenes are the longest waits seen: at the
                // other scale they belong to other work; the new samples set them)
                wholeSeed = 0.0;
                postWorst = 0.0;
                scaleRenews++;
                if (opt.FrameLog)
                    printf("pacer scale: frame %d composed at %dx after %dx, the GPU figures start over\n", presented, r.SceneScale, gpuScale);
            }
            gpuScale = r.SceneScale;
        }
        bool sampled = false;
        double gpuFrameUs = -1.0;       // (see composeDropOn)
        if (learn && presented > 1 && r.SubmitUs >= r.FrameStartUs && r.FenceUs >= r.SubmitUs)
        {
            sampled = true;
            cpuPct.Add((double)(r.SubmitUs - r.FrameStartUs));
            workPct.Add((double)(r.FenceUs - r.FrameStartUs));
            // the GPU took this frame's work up at once: start to fence is its whole cost
            if (ready && ready <= r.SubmitUs && !behindPrev(r))
                jointPct.Add((double)(r.FenceUs - r.FrameStartUs));
            tailPct.Add((double)(r.FenceUs - std::max(r.SubmitUs, prevFenceUs)));
            if (ready)
            {
                ownPct.Add((double)std::max<int64_t>(0, r.FenceUs - std::max(r.SubmitUs, ready)));
                if (prevFenceUs && prevSampled)
                {
                    const double post = (double)std::max<int64_t>(0, ready - prevFenceUs);
                    gpuFrameUs = post + (double)std::max<int64_t>(0, r.FenceUs - std::max(r.SubmitUs, ready));
                    postPct.Add(post);
                    postWorst = std::max(postWorst, std::min(post, 20000.0));
                    if (r.PostKind >= 4 && r.PostKind < kPostKinds)
                        wholeSeed = std::max(wholeSeed * 0.98, std::min(post, 20000.0));
                    if (r.FrameNo >= 0)
                    {
                        postRing.push_back({r.FrameNo, presented, post, r.SceneScale});
                        if (postRing.size() > 120)
                            postRing.pop_front();
                    }
                    if (repeat.Per && r.FrameNo >= 0)
                        postKindPct[repeat.Rank[r.FrameNo % repeat.Per]].Add(presented, post);
                    else if (r.PostKind >= 0 && r.PostKind < kPostKinds)
                        postKindPct[r.PostKind].Add(presented, post);
                }
            }
        }
        prevSampled = sampled;
        // the GPU was still on the previous frame when this one was submitted
        const bool behind = prevFenceUs > r.SubmitUs;
        prevFenceUs = r.FenceUs;

        bool missed = r.TargetUs && flip > r.TargetUs + (int64_t)(P * 0.5);
        if (!learn)
        {
            // (behind a catch-up frame: no margin learns from it)
        }
        else if (r.TargetUs && r.LastChance)
        {
            // a last chance frame's miss flips at the vblank the plan gave up on
            // anyway; it tells neither margin
            lastChanceTried++;
            lastChanceMade += missed ? 0 : 1;
        }
        else if (r.TargetUs && r.Reach)
        {
            // a reach frame's miss is the vblank the full model would have taken:
            // it tells the reach margin, never the model's own margin. Misses
            // behind a frame that took the vblank say nothing about this one
            const bool cascade = lastFlip && lastFlip >= r.TargetUs - (int64_t)(P * 0.5);
            reachTried++;
            if (!missed)
            {
                reachMade++;
                reachMargin = std::max(marginMin(), reachMargin - 10.0);
            }
            else if (!cascade)
                reachMargin = std::min(marginMax, reachMargin + 400.0);
        }
        else if (r.TargetUs)
        {
            // The margin covers the commit and the frame to frame jitter beyond the
            // percentiles: a miss with the fence on time or a little late widens it
            // quickly, every frame that made its vblank narrows it slowly (it settles
            // near one such miss in 250 frames). A fence far later than planned is a
            // stall no margin is meant to cover, a frame the GPU only got to late
            // missed for the GPU's throughput (a margin does not buy that, the drop
            // is the right answer), and a miss behind a previous frame that took the
            // vblank says nothing about this frame.
            const bool cascade = lastFlip && lastFlip >= r.TargetUs - (int64_t)(P * 0.5);
            const bool jitter = r.PlanFenceUs && r.FenceUs <= r.PlanFenceUs + (int64_t)(P * 0.25);
            if (marginPct)
            {
                if (r.PlanFenceUs && r.FenceUs <= r.PlanFenceUs + (int64_t)(P * 0.25))
                {
                    latePct.Add((double)(r.FenceUs - r.PlanFenceUs));
                    if (++lateSamples >= 120 && (lateSamples & 31) == 0)
                        lateLevel = latePct.Get(0.998, 0.0);
                }
                if (missed && !cascade && !behind && jitter)
                    marginBump = std::min(marginMax, marginBump + 500.0);
                else if (!missed)
                    marginBump = std::max(0.0, marginBump - 5.0);
                const double level = lateLevel < 0.0 ? (double)opt.LeadUs
                                                      : drm.CurrentGuardUs() + 200.0 + std::min(lateLevel, 3500.0);
                margin = std::clamp(level + marginBump, marginMin(), marginMax);
                if (opt.FrameLog && missed && !cascade && !behind && jitter)
                    printf("margin up: fence-plan %.2f target-fence %.2f commit->target %.2f guard %d level %.0f bump %.0f\n",
                           (r.FenceUs - r.PlanFenceUs) / 1000.0, (r.TargetUs - r.FenceUs) / 1000.0, (r.TargetUs - r.CommitUs) / 1000.0,
                           r.GuardHold ? 1 : 0, level, marginBump);
            }
            else if (missed && !cascade && !behind && jitter)
            {
                margin = std::min(marginMax, margin + 500.0);
                if (opt.FrameLog)
                    printf("margin up: fence-plan %.2f target-fence %.2f commit->target %.2f guard %d\n", (r.FenceUs - r.PlanFenceUs) / 1000.0,
                           (r.TargetUs - r.FenceUs) / 1000.0, (r.TargetUs - r.CommitUs) / 1000.0, r.GuardHold ? 1 : 0);
            }
            else if (!missed)
                margin = std::max(marginMin(), margin - 2.0);
        }
        if (learn && !r.TargetUs && r.PlanFenceUs && marginPct && r.FenceUs <= r.PlanFenceUs + (int64_t)(P * 0.25))
        {
            // a frame paced by the measured spare time: no vblank to miss, but how
            // late its fence came against the plan still belongs to the picture
            // the margin is taken from
            latePct.Add((double)(r.FenceUs - r.PlanFenceUs));
            if (++lateSamples >= 120 && (lateSamples & 31) == 0)
                lateLevel = latePct.Get(0.998, 0.0);
        }
        int64_t repeats = 0;
        double dt = 0;
        if (lastFlip)
        {
            dt = (flip - lastFlip) / 1000.0;
            int64_t periods = (int64_t)((flip - lastFlip) / P + 0.5);
            repeats = std::max<int64_t>(0, periods - 1);
        }
        lastFlip = flip;
        skipFlipFrame = r.FrameNo;
        // (a lost vblank at the two flips behind a catch-up frame: one it may have caused)
        if (!learn || afterCatchUp)
            skipFollowLost += (uint64_t)repeats;
        // (the lost vblanks of the last 60 flips, see autoSkip)
        lostSum += (int)std::min<int64_t>(repeats, 60) - lostRing[lostPos];
        lostRing[lostPos] = (int)std::min<int64_t>(repeats, 60);
        lostPos = (lostPos + 1) % kSkipWindow;
        // (see composeDropOn)
        if (composeDropOn && r.FrameNo >= 0)
        {
            const bool lowFrame = composeScaleOf[r.FrameNo & 63] != 0;
            composeFramesSeen++;
            if (lowFrame)
            {
                composeLowFrames++;
                composeStretches += composeRun == 0 ? 1 : 0;
                composeRun++;
                composeLongest = std::max(composeLongest, composeRun);
            }
            else
                composeRun = 0;
            if (gpuFrameUs >= 0.0)
            {
                if (lowFrame)
                    composeLowG[composeNLow++ & 7] = gpuFrameUs;
                else
                    composeFull[composeNFull++ & 7] = gpuFrameUs;
            }
            auto median8 = [](const double* v)
            {
                double t[8];
                std::copy(v, v + 8, t);
                std::nth_element(t, t + 4, t + 8);
                return t[4];
            };
            composeSince++;
            composeLost[composeLostPos] = (int)std::min<int64_t>(repeats, 8);
            composeLostPos = (composeLostPos + 1) % 60;
            int lostIn60 = 0;
            for (int v : composeLost)
                lostIn60 += v;
            const double budget = P - 400.0;
            const uint64_t cuts = vk->CutDowns();
            if (cuts != composeCuts)
            {
                composeCuts = cuts;
                const double predicted = (double)vk->CutPredictedUs();
                if (!composeLow && predicted > budget && present.DropPossible())
                {
                    composeLow = true;
                    composeTrying = false;
                    composeAtDrop = predicted;
                    // (the renderer's figure is its scene and output alone, not
                    // the frame's whole GPU time: no step back up by it, only by
                    // the try at the full scale, as after a drop whose saving is
                    // not known)
                    composeDelta = budget;
                    composeDeltaKnown = true;
                    composeNLow = 0;
                    composeSince = composeFit = 0;
                    composeDowns++;
                    if (opt.FrameLog)
                        printf("compose: frame %lld on, a step lower with the 3D at a cut (%.2f ms a frame predicted at the full scale)\n",
                               (long long)r.FrameNo, predicted / 1000.0);
                }
            }
            if (!composeLow)
            {
                // (a try at the full scale that loses vblanks again ends at once,
                // and the next try waits twice as long)
                if (composeTrying && lostIn60 >= 3)
                {
                    composeLow = true;
                    composeTrying = false;
                    composeTryWait = std::min(composeTryWait * 2, 3600);
                    composeNLow = 0;
                    composeSince = composeFit = 0;
                    composeDowns++;
                    if (opt.FrameLog)
                        printf("compose: frame %lld on, a step lower again (the try lost %d vblanks)\n", (long long)r.FrameNo, lostIn60);
                }
                else if (composeTrying && composeSince >= 120)
                {
                    composeTrying = false;
                    composeTryWait = 300;
                }
                else if (!composeTrying && composeNFull >= 8 && composeSince >= 30 && lostIn60 >= 3 && median8(composeFull) > budget * 0.85 &&
                         present.DropPossible())
                {
                    composeLow = true;
                    composeAtDrop = median8(composeFull);
                    composeDeltaKnown = false;
                    composeNLow = 0;
                    composeSince = composeFit = 0;
                    composeDowns++;
                    if (opt.FrameLog)
                        printf("compose: frame %lld on, a step lower while the 3D is (GPU %.2f ms a frame at the full scale)\n",
                               (long long)r.FrameNo, composeAtDrop / 1000.0);
                }
            }
            else
            {
                if (!composeDeltaKnown && composeNLow >= 8)
                {
                    composeDelta = std::max(500.0, composeAtDrop - median8(composeLowG));
                    composeDeltaKnown = true;
                }
                if (composeDeltaKnown && composeNLow >= 8)
                    composeFit = median8(composeLowG) + composeDelta <= budget - 800.0 ? composeFit + 1 : 0;
                const bool tryNow = composeSince >= composeTryWait;
                if ((composeFit >= 30 || tryNow) && composeSince >= 30)
                {
                    composeLow = false;
                    composeTrying = tryNow && composeFit < 30;
                    composeNFull = 0;
                    composeSince = composeFit = 0;
                    if (opt.FrameLog)
                        printf("compose: frame %lld on, the full scale again (%.2f + %.2f ms)\n", (long long)r.FrameNo,
                               median8(composeLowG) / 1000.0, composeDelta / 1000.0);
                }
            }
            present.SetComposeDrop(composeLow);
        }
        // (see smoothExactLow)
        if (smoothGovern && smoothExactWanted && present.Smoothing() && presented > 30 && r.FrameStartUs && r.FenceUs > r.FrameStartUs)
        {
            auto median8 = [](const double* v)
            {
                double t[8];
                std::copy(v, v + 8, t);
                std::nth_element(t, t + 4, t + 8);
                return t[4];
            };
            const double workUs = (double)(r.FenceUs - r.FrameStartUs);
            const double room = P - 600.0;
            // (a lost vblank counts only behind a frame whose work came near its period:
            // one the emulation or the system lost is no reason to leave the painter)
            smoothExactLost[smoothExactPos] = workUs > P - 2500.0 ? (int)std::min<int64_t>(repeats, 8) : 0;
            // (planned by the running maximum, the exact mode's own planner: a frame's work runs past
            // its period by design while the frames overlap; only lost vblanks count)
            smoothExactOver[smoothExactPos] = pacer && workUs > room ? 1 : 0;
            smoothExactPos = (smoothExactPos + 1) % 60;
            int lost = 0, over = 0;
            for (int i = 0; i < 60; i++)
            {
                lost += smoothExactLost[i];
                over += smoothExactOver[i];
            }
            smoothExactSince++;
            auto toLow = [&](const char* why)
            {
                smoothExactLow = true;
                if (smoothExactProbation)
                {
                    smoothExactTryWait = std::min(smoothExactTryWait * 2, 7200);
                    // (planned by the running maximum the fit is only "no vblank lost lately", which a
                    // painter too heavy for the game passes every time: its tries wait 10 s, then longer)
                    smoothExactFitNeed = pacer ? std::min(smoothExactFitNeed * 2, 1920) : std::min(std::max(smoothExactFitNeed * 2, 600), 1800);
                }
                smoothExactProbation = false;
                smoothExactTrying = false;
                smoothExactDeltaKnown = false;
                smoothClassicN = 0;
                smoothExactSince = smoothExactFit = 0;
                smoothExactDowns++;
                std::fill(std::begin(smoothExactLost), std::end(smoothExactLost), 0);
                std::fill(std::begin(smoothExactOver), std::end(smoothExactOver), 0);
                fprintf(stderr, "smooth: frame %lld, the painter is held back (%s, work %.2f ms a frame)\n",
                        (long long)r.FrameNo, why, (smoothExactN >= 8 ? median8(smoothExactWork) : workUs) / 1000.0);
            };
            if (!smoothExactLow)
            {
                smoothExactWork[smoothExactN++ & 7] = workUs;
                // (a try gives up at the first sign, within its first frames)
                // (planned by the running maximum: a vblank lost now and then is the game's or the
                // planner's own (Sonic Rush loses a few a minute with the painter held too); the painter
                // is held back for a run of them, 4 in a second, 2 while it tries)
                const int lostLimit = pacer ? (smoothExactTrying ? 1 : 2) : (smoothExactTrying ? 2 : 4);
                if (smoothExactTrying ? (smoothExactSince >= 4 && (lost >= lostLimit || over >= 2))
                                      : (smoothExactSince >= 20 && (lost >= lostLimit || over >= 6)))
                    toLow(lost >= 1 ? "vblanks lost" : "frames past their period");
                else if (smoothExactProbation && smoothExactSince >= 180)
                {
                    smoothExactProbation = smoothExactTrying = false;
                    smoothExactTryWait = 600;
                    smoothExactFitNeed = 60;
                }
            }
            else
            {
                smoothClassicWork[smoothClassicN++ & 7] = workUs;
                if (!smoothExactDeltaKnown && smoothClassicN >= 8 && smoothExactN >= 8)
                {
                    smoothExactDelta = std::max(500.0, median8(smoothExactWork) - median8(smoothClassicWork));
                    smoothExactDeltaKnown = true;
                }
                if (!pacer)
                    smoothExactFit = lost == 0 ? smoothExactFit + 1 : 0;
                else if (smoothExactDeltaKnown)
                    smoothExactFit = median8(smoothClassicWork) + smoothExactDelta <= P - 1500.0 ? smoothExactFit + 1 : 0;
                const bool tryNow = smoothExactSince >= smoothExactTryWait;
                if ((smoothExactFit >= smoothExactFitNeed || tryNow) && smoothExactSince >= 30)
                {
                    smoothExactLow = false;
                    smoothExactTrying = tryNow && smoothExactFit < smoothExactFitNeed;
                    smoothExactProbation = true;
                    smoothExactN = 0;
                    std::fill(std::begin(smoothExactLost), std::end(smoothExactLost), 0);
                    std::fill(std::begin(smoothExactOver), std::end(smoothExactOver), 0);
                    smoothExactSince = smoothExactFit = 0;
                    fprintf(stderr, "smooth: frame %lld, the painter again (%s)\n", (long long)r.FrameNo,
                            smoothExactTrying ? "a try" : "its extra fits");
                }
            }
            present.SetSmoothPainterHeld(smoothExactLow);
            // (with the painter held: the last look's thorough check while the frames have room, the
            // light one while they run within 1.2 ms of the period; back at 3 ms of room)
            if (smoothExactLow && !pacer)
                smoothSafeLight = lost > 0;     // (the running maximum's frames: by the vblanks lost in the last 60)
            else if (smoothExactLow)
            {
                smoothSafeWork = smoothSafeWork * 0.9 + workUs * 0.1;
                if (!smoothSafeLight && smoothSafeWork > P - 2000.0)
                    smoothSafeLight = true;
                else if (smoothSafeLight && smoothSafeWork < P - 3500.0)
                    smoothSafeLight = false;
            }
            present.SetSmoothSafeLight(smoothExactLow && smoothSafeLight);
        }

        for (Window* w : {&win, &total})
        {
            w->Emu.Add(emu);
            w->Queue.Add(queue);
            w->Gpu.Add(gpu);
            w->Work.Add(work);
            w->CommitFlip.Add(cf);
            w->InputFlip.Add(inf);
            if (dt > 0) w->FlipDt.Add(dt);
            w->Skew.Add(skew);
            w->Flips++;
            w->Missed += missed ? 1 : 0;
            w->Repeats += repeats;
            w->Guard += r.GuardHold ? 1 : 0;
        }
        latencies.push_back(inf);
        if (barTrace) [[unlikely]]
            barNote(r, bottom);
        if (drm.FreeRunning() && r.FlipUs[top] && r.FlipUs[bottom]) [[unlikely]]
        {
            latenciesTop.push_back((r.FlipUs[top] - r.FrameStartUs) / 1000.0);
            panelOffsets.push_back((r.FlipUs[top] - r.FlipUs[bottom]) / 1000.0);
            // (as drastic-nano's VISLAT: the emulated frame done -> its flip on each panel)
            doneFlipTop.push_back((r.FlipUs[top] - r.EmuDoneUs) / 1000.0);
            doneFlipBottom.push_back((r.FlipUs[bottom] - r.EmuDoneUs) / 1000.0);
        }
        slackPct.Add(cf * 1000.0);
        inflPct.Add(inf * 1000.0);
        {
            // (see holdWork)
            const double workUs = (double)std::max<int64_t>(0, r.FenceUs - r.FrameStartUs);
            leadWork[leadRecentCount % kLeadWork] = workUs;
            if (holdWork && presented > 30)
            {
                const int64_t b = presented / kHoldSpan;
                if (b != holdBucket)
                {
                    holdBucket = b;
                    holdMax[b % kHoldBuckets] = 0.0;
                }
                if (workUs < kHoldCapUs)
                    holdMax[b % kHoldBuckets] = std::max(holdMax[b % kHoldBuckets], workUs);
            }
        }
        leadRecent[leadRecentCount++ % kLeadRecent] = cf * 1000.0;
        if (r.FrameNo >= 0)
            leadNewestFrame = r.FrameNo;
        if (repeats > 0)
        {
            flipsSinceLost = 0;
            spareNewLost = true;
        }
        else
            flipsSinceLost++;
        if (r.FrameNo >= 0)
        {
            const bool slept = tightSlept[r.FrameNo & 63];
            tightSlept[r.FrameNo & 63] = false;
            if (slept)
                tightLastSlept = r.FrameNo;
            if (repeats > 0 && r.FrameNo - tightLastSlept <= 2)
                tightReserve = std::min(6000.0, tightReserve + 400.0);
            else if (slept)
                tightReserve = std::max(marginMin() + 500.0, tightReserve - (gridPace ? 0.25 : 1.0));
        }
        melonDS::Vulkan::Trace::Event(melonDS::Vulkan::Trace::Flip, r.FrameStartUs, r.SubmitUs, r.FenceUs, r.CommitUs, flip, r.TargetUs);
        if (opt.FrameLog)
            printf("frame %d: target-flip %.2f emu %.2f queue %.2f gpu %.2f work %.2f commit->flip %.2f input->flip %.2f dt %.2f skew %.0f us ready %.2f%s%s%s%s\n",
                   presented, r.TargetUs ? (flip - r.TargetUs) / 1000.0 : 0.0, emu, queue, gpu, work, cf, inf, dt, skew,
                   ready ? (ready - r.FrameStartUs) / 1000.0 : 0.0, missed ? " MISSED" : "", r.GuardHold ? " guard" : "", r.Reach ? " reach" : "",
                   learn ? "" : " behind-catchup");
        if (opt.FrameLog && drm.FreeRunning() && r.FlipUs[top]) [[unlikely]]
            // (panels on clocks of their own: the time since the frame loop began, the upper panel's flip after the lower one's)
            printf("frame %d panels: t %.3f top-bottom %.2f\n", presented, (flip - tStart) / 1e6, (r.FlipUs[top] - flip) / 1000.0);
    };

    // ---- fast forward (R2; test hooks sys.gammaos.melonds_nano.ff=1/0, ff_limit=<percent>) ----
    // R2 toggles it (Input.h); the menu holds it and it goes on when the menu
    // closes. While it runs the frames go back to back, each started no
    // earlier than its real clock deadline (1/60 s at the panel's rate times
    // 100 / the Fast Forward Speed percent, Settings ff_limit; Uncapped: none),
    // and the panels show one new frame per vblank: of the frames that can be
    // done for a vblank, the last one to start. Only that one is composed
    // (VKRenderer::SetFrameShown(): the others compose no output and draw the
    // 3D scene only when a shown or capturing frame needs it, see there), so the
    // panels show the same frame on both screens as always while the emulation
    // runs every frame exactly as at full speed. The sound plays on in pieces at
    // its own pitch (AudioOut::SetFastForward(); MELONDS_NANO_FF_SOUND=0: it fades
    // out and the samples are dropped, as before), the emulator makes room for
    // the threads that bring the keys in (FastForwardSched.h),
    // an amber ">>" sits at the top left (PerfOverlay). The pacer, the dynamic
    // resolution and the stats learn nothing from these frames (their flips only
    // free the scanout images, as the menu's do); when it ends, the threads are
    // back at their levels, the pacing starts afresh from the next frame, as
    // behind the menu, and the sound is in time again at once. Off, the frame
    // loop only tests ff.On and ff.Want once per frame.
    struct FastForwardState
    {
        bool Want = false;          // R2 / the hook; kept through the menu
        bool On = false;
        int SettingLimit = 300;     // ff_limit (live: read again when the menu closes)
        int HookLimit = -1;         // the ff_limit hook (-1: none, the setting rules)
        double StepUs = 0.0;        // a frame's real time at the cap (0: uncapped)
        double Due = 0.0;           // the earliest start of the next frame
        bool ShowNext = true;       // the next frame goes to the panels (decided a frame ahead)
        int64_t NextAim = 0;        // ... and the vblank it was chosen for
        int64_t ShownVbl = 0;       // the vblank the last shown frame aims at (flipped at, once known)
        int ShownNo = -1;           // the frame number of the last shown frame
        int64_t PrevStart = 0;
        double LoopUs = 0.0;        // a frame's start to the next one's, before any wait (smoothed)
        double ReadyUs = 0.0;       // a shown frame's start to its fence (smoothed)
        uint64_t Tick[2] = {0, 0};  // the last submission of the last two frames
        uint64_t Frames = 0, Shown = 0, Entries = 0;
        uint64_t WinFrames = 0, WinShown = 0;
        int64_t WinStart = 0;
        double WinEmuUs = 0.0;
        int64_t PressUs = 0;        // when the R2 press that asked for the change happened (0: the hook)
        bool Sound = true;          // the sound plays in a fast forward (MELONDS_NANO_FF_SOUND=0: muted)
    } ff;
    ff.Sound = !(getenv("MELONDS_NANO_FF_SOUND") && getenv("MELONDS_NANO_FF_SOUND")[0] == '0');
    MelonNano::FastForwardSched ffSched(opt.RealTime ? kPrioEmu : 0);
    // a flip of a fast forward frame: its scanout image goes back, its times
    // feed only the choice of the frames to show
    auto ffProcess = [&](const MelonNano::FlipResult& r)
    {
        presentedReported++;
        if (!r.Ok)
        {
            slotBusy[r.Slot] = false;
            return;
        }
        if (onScreen >= 0 && onScreen != r.Slot)
            slotBusy[onScreen] = false;
        onScreen = r.Slot;
        ff.Shown++;
        ff.WinShown++;
        if (!r.HasFlipTime)
            return;
        // (the last shown frame flipped: the next shown one aims past where it
        // really went, earlier or later than it aimed)
        if (r.FrameNo == ff.ShownNo)
            ff.ShownVbl = r.FlipUs[bottom];
        else
            ff.ShownVbl = std::max(ff.ShownVbl, r.FlipUs[bottom]);
        if (r.FenceUs > r.FrameStartUs)
        {
            const double ready = (double)(r.FenceUs - r.FrameStartUs);
            ff.ReadyUs = ff.ReadyUs > 0.0 ? ff.ReadyUs + (ready - ff.ReadyUs) / 8.0 : ready;
        }
    };

    // the cap in force: the hook's, else the setting's; 0 uncapped, else 110..1000 %
    // (a stored 1..109 counts as 110, as drastic-nano's)
    auto ffLimitNow = [&]() -> int
    {
        const int pct = ff.HookLimit >= 0 ? ff.HookLimit : ff.SettingLimit;
        return pct <= 0 ? 0 : std::clamp(pct, 110, 1000);
    };
    // the deadlines from now, at the cap in force
    auto ffRetime = [&]()
    {
        const int pct = ffLimitNow();
        const double P = drm.PeriodUs() > 0.0 ? drm.PeriodUs() : 1e6 / 60.0;
        ff.StepUs = pct ? P * 100.0 / pct : 0.0;
        ff.Due = (double)NowUs();
    };

    auto collect = [&]()
    {
        results.clear();
        drm.TakeResults(results);
        for (const MelonNano::FlipResult& r : results)
        {
            if (r.Follow) [[unlikely]]
            {
                smoothFollow(r);
                continue;
            }
            if (ff.On) [[unlikely]]
                ffProcess(r);
            else
                process(r);
        }
    };

    auto printWindow = [&](const char* tag, const Window& w, double secs)
    {
        if (uncapped)
        {
            // fps first, as in the paced line: emulated frames, not flips
            printf("%s: %.2f fps | uncapped, shown %.2f fps | emu %.2f/%.2f | gpuwait %.2f/%.2f | loop %.2f ms\n", tag,
                   secs > 0 ? w.Frames / secs : 0.0, secs > 0 ? w.Flips / secs : 0.0, w.Run.Avg(), w.Run.Max, w.GpuWait.Avg(),
                   w.GpuWait.Max, w.Frames ? secs * 1000.0 / w.Frames : 0.0);
            return;
        }
        MelonNano::AudioOut::Stats as {};
        if (audioOn)
        {
            std::lock_guard<std::mutex> work(nds->SPU.OutputWork);
            as = audio.TakeStats();
        }
        // fps is the blit rate (flips that showed a new frame), game the rate
        // of emulated frames. Paced, every emulated frame is flipped once, so
        // the two agree but for the frames in flight at the window's edges;
        // game runs ahead of fps when a commit fails (the frame is emulated
        // and never shown) and in uncapped mode, which has its own line.
        printf("%s: %.2f fps | game %.2f | emu %.2f/%.2f | queue %.2f/%.2f | gpu %.2f/%.2f | work %.2f/%.2f | commit->flip %.2f/%.2f | "
               "input->flip %.2f/%.2f | flip dt %.2f..%.2f | missed %llu repeats %llu guard %llu fail %llu | "
               "skew max %.0f us",
               tag, secs > 0 ? w.Flips / secs : 0.0, secs > 0 ? w.Frames / secs : 0.0, w.Emu.Avg(), w.Emu.Max, w.Queue.Avg(), w.Queue.Max, w.Gpu.Avg(), w.Gpu.Max, w.Work.Avg(),
               w.Work.Max, w.CommitFlip.Avg(), w.CommitFlip.Max, w.InputFlip.Avg(), w.InputFlip.Max, w.FlipDt.Lo(),
               w.FlipDt.Max, (unsigned long long)w.Missed, (unsigned long long)w.Repeats,
               (unsigned long long)w.Guard, (unsigned long long)w.Failed, w.Skew.Max);
        // (the frames the auto frameskip ran unseen, when it is on)
        if (autoSkip)
            printf(" | autoskip %llu", (unsigned long long)w.CatchUps);
        if (audioOn)
            printf(" | audio fill %d..%d skew %.5f underruns %llu xruns %d bridged %llu in %llu queued %.2f ms stretched %llu squeezed %llu spare %d late %llu pace %.2f %% paced %llu cost %.0f/%d us", as.FillMin, as.FillMax,
                   as.Skew, (unsigned long long)as.Underruns, as.XRuns, (unsigned long long)as.Bridged, (unsigned long long)as.Bridges,
                   as.QueuedMs, (unsigned long long)as.Stretched, (unsigned long long)as.Squeezed, as.Spare, (unsigned long long)as.Late,
                   as.Pace * 100.0, (unsigned long long)as.Paced, as.GentleUsAvg, as.GentleUsMax);
        // (only while the game listened to the microphone in the window)
        if (const MelonNano::MicIn::Stats ms = mic.TakeStats(); ms.Active)
            printf(" | mic captured %llu in %llu callbacks (burst %d) fill %.1f ms aim %.1f ms stretch %+.3f %% underruns %llu bends %llu trims %llu "
                   "drops %llu fed %llu peak %d channel %s headroom %.1f ms age %.1f/%.1f ms",
                   (unsigned long long)ms.Captured, (unsigned long long)ms.Callbacks, ms.BurstMax, ms.FillMs, ms.TargetMs, ms.StretchPct,
                   (unsigned long long)ms.Underruns, (unsigned long long)ms.Bends, (unsigned long long)ms.Trims, (unsigned long long)ms.Drops, (unsigned long long)ms.Fed,
                   ms.Peak, ms.Channel == 1 ? "left" : ms.Channel == 2 ? "right" : "both", ms.HeadroomMs, ms.AgeMs, ms.AgeMaxMs);
        // (only when a RetroAchievements set ran in the window)
        if (w.RaFrames)
            printf(" | ra %.1f/%.1f us", w.RaSum / (double)w.RaFrames, w.RaMax);
        printf("\n");
    };

    fprintf(stderr, "melonds-nano: running %s at %dx, panel period %.1f us, %d slots, lead %d us, guard %d us%s\n",
            romName.c_str(), opt.Scale, drm.PeriodUs(), nslots, opt.LeadUs, drm.CurrentGuardUs(),
            opt.FreeRun ? ", free run" : "");

    // The frame is handed over at its VBlank (VKRenderer::SetVBlankCallback):
    // the output is complete and submitted there, the scanlines after VBlank
    // only emulate towards the next frame (and record its 3D scene, which the
    // GPU then works on behind this frame's composition). The fence of this
    // frame no longer waits for the next frame's 3D, and the flip goes out
    // while the CPU runs the rest of the frame. MELONDS_NANO_VBLANK_PRESENT=0
    // hands over after RunFrame() as before, for comparisons.
    struct PendingFrame
    {
        bool Armed = false;
        int Slot = -1;
        MelonNano::FlipResult Timing;
    } pending;
    auto presentPending = [&]()
    {
        pending.Armed = false;
        const int slot = pending.Slot;
        // (in the VBlank callback: the scale of the 3D layer the frame just composed, see scaleGpu)
        pending.Timing.SceneScale = vk->LayerScaleShown();
        MelonNano::FlipResult timing = pending.Timing;
        timing.EmuDoneUs = pending.Timing.EmuDoneUs = NowUs();
        melonDS::Vulkan::Trace::Event(melonDS::Vulkan::Trace::HandOver, frame);
        // the flip is queued from the render worker once the frame is on the
        // GPU queue, the emulation thread goes straight on
        slotBusy[slot] = true;
        presentedStarted++;
        present.SetSmoothHold(ff.On || uncapped);
        present.Present(*vk, slot, frame,
                        [&drm, &present, &handedStartUs, &handedCpuUs, &handedMu, &handedCv, &handedCount, slot, timing](int fence, const MelonNano::VkPresent::PresentTiming& t) mutable
        {
            timing.SubmitUs = t.SubmitUs;
            timing.FenceUs = t.DoneUs;
            if (t.SubmitUs >= timing.FrameStartUs)
            {
                handedCpuUs.store(t.SubmitUs - timing.FrameStartUs, std::memory_order_relaxed);
                handedStartUs.store(timing.FrameStartUs, std::memory_order_release);
            }
            drm.Queue(slot, present.Buffer(slot), fence, timing, present.Lead(slot));
            {
                std::lock_guard<std::mutex> lk(handedMu);
                handedCount++;
            }
            handedCv.notify_all();
        });
        // (see composeDropOn: the scale the frame was composed at)
        if (pending.Timing.FrameNo >= 0)
            composeScaleOf[pending.Timing.FrameNo & 63] = present.DroppedLast() ? 1 : 0;
        // the frame's fence is this submission's
        lastPresentTick = vk->GetScheduler().CurrentTick() - 1;
        gpuClock.Track(lastPresentTick);
        scenesAtHandOver = vk->ScenesSubmitted();
        wholeAtHandOver = vk->WholeScenesSubmitted();
        capturesAtHandOver = vk->CapturesSubmitted();
    };
    {
        const char* e = getenv("MELONDS_NANO_VBLANK_PRESENT");
        const bool atVBlank = !(e && e[0] == '0');
        fprintf(stderr, "melonds-nano: frames handed over at %s\n", atVBlank ? "VBlank" : "the end of RunFrame");
        if (uncapped)
        {
            // a frame that is not shown still goes to the GPU at its VBlank,
            // the way a shown one does
            vk->SetVBlankCallback([&]()
            {
                if (pending.Armed)
                    presentPending();
                else if (vk->GetScheduler().HasRecorded())
                    vk->GetScheduler().Submit();
            });
        }
        else if (atVBlank)
            vk->SetVBlankCallback([&]() { if (pending.Armed) presentPending(); });
    }
    // uncapped: the last submission of each of the last two frames
    uint64_t uncappedTick[2] = {0, 0};
    std::vector<ThreadCpu> threadsMid;
    int64_t tThreadsMid = 0;
    std::thread chores;     // the thread housekeeping below, off the emulation thread
    AudioFeeder feeder;
    if (audioOn)
    {
        const char* fe = getenv("MELONDS_AUDIO_THREAD");
        if (!(fe && fe[0] == '0'))
            feeder.Start(*nds, audio, opt.RealTime ? kPrioEmu - 1 : 0);
    }

    const char* traceFromEnv = getenv("MELONDS_VK_TRACE_FROM");
    const double traceFrom = traceFromEnv ? atof(traceFromEnv) : 0.0;
    if (traceFrom > 0) melonDS::Vulkan::Trace::On = false;
    StateSaver stateSaver;      // L+R+Select savestates
    stateSaver.Ra = &ra;
    // (a new autosave takes a crash marker a hardcore start left alone with it)
    stateSaver.Written = [&autoSlot](const std::string& path) { autoSlot.Written(path); };
    // the in-game menu's drawing layer (shown only while the menu is open;
    // its GPU side is made at the first opening)
    MelonNano::MenuGfx menuGfx;
    if (menuGfx.Init(ctx, drm, opt.SwapScreens, "", dataDir))
        present.SetMenu(&menuGfx);
    MelonNano::MenuTest menuTest;   // MELONDS_NANO_MENU_TEST: a check of that layer
    menuTest.Init(menuGfx);
    // RetroAchievements on screen: with the menu's art (its fonts draw the cards)
    if (menuGfx.Ready())
        raUi.Init(&ra, menuGfx, *vk, audioOn ? &audio : nullptr, raGameTitle);
    // the badge of a console that is not registered (LicenseBadge.h): nothing is made
    // for a registered one
    MelonNano::LicenseBadge licenseBadge;
    licenseBadge.Init(menuGfx, *vk);
    // the volume slider over the game (VolumeHud.h): one look at a property a frame
    MelonNano::VolumeHud volumeHud;
    volumeHud.Init(menuGfx, *vk);
    // what the autosave's start had to say (AutoResume.h): a card, and in hardcore a line
    // on the game start card
    if (!autoNotice.Title.empty())
    {
        fprintf(stderr, "autosave: card \"%s\": %s\n", autoNotice.Title.c_str(), autoNotice.Line.c_str());
        raUi.Notice("Autosave", autoNotice.Title, autoNotice.Line);
    }
    if (!autoStartNote.empty())
    {
        fprintf(stderr, "autosave: the game start card says \"%s\"\n", autoStartNote.c_str());
        raUi.SetStartNote(autoStartNote);
    }

    // ---- the pause: the in-game menu, a slot saved or loaded, a shot ----
    // Asked for at the input point (a short Back / Mode / Home press, a held
    // Back, L+R+Select, a test hook): that frame runs on the copy path, so the
    // renderer's own output holds it (VkPresent::BeginFrame is skipped for it;
    // with the menu, MenuGfx::Show() does the same), and the game stops at
    // the top of the next pass of the loop. There the frames still on their
    // way flip with their stats, the 3D scene thread lets go of the
    // renderer's scheduler (VKRenderer::PreSavestate(), as a save does) and
    // the frame is copied to host memory for the slot pictures. The menu then
    // runs one frame per vblank: the frozen game with the menu over it,
    // presented through VkPresent::Present() into free scanout images; their
    // flips only free the images, the pacer never sees them. When the game
    // goes on, the pacer's measures of the loop, the flips and the GPU's
    // queue start over from the next frame (none of them learns the pause),
    // the stats window starts anew, the sound fades in.
    // Closed, all of this is one test of the sample's MenuToggle/Hook/Exit
    // flags and of pauseArmed per frame.
    //
    // In hardcore the menu does not hold the game (RetroAchievements: a
    // paused hardcore game is limited by rc_client_can_pause; melonds-nano
    // pauses none at all). While RaClient::HardcoreGates() holds, menuLoop
    // runs the game on behind the drawer, one frame per vblank with up to two
    // more waiting for their flips: rc_client_do_frame after each as in play,
    // the sound playing, the game seeing nothing held and no touch (Input
    // gives the menu every button and both panels), MenuGfx taking each new
    // frame as its picture. A fast forward ends for the menu and starts again
    // after it (ff.Want stays). The mode follows the gates at every menu
    // frame: the game stops from the frame "Switch to softcore and load" (or
    // hardcore off) ends hardcore, and runs on once a session turns hardcore
    // with the menu open (a login with hardcore chosen). menuLive is true
    // while the game runs behind the open menu; soundHeld while a pause has
    // the game's sound faded out. MELONDS_NANO_MENU_LIVE=1 (tests): the menu
    // runs the game on outside hardcore too, to measure that on any scene
    bool menuLive = false, soundHeld = false;
    // the microphone's capture stopped by a pause (runPause, or menuLoop's setLive
    // when the game stops under the menu); resumed only from there, as a Resume()
    // also starts the game's queue over from the newest audio
    bool micHeld = false;
    static const bool menuLiveTest = getenv("MELONDS_NANO_MENU_LIVE") && getenv("MELONDS_NANO_MENU_LIVE")[0] == '1';
    // While the game runs behind the menu its 3D scenes are drawn at 2x (the fast
    // forward's scale, through the dynamic resolution: a capture still gets the
    // scale its bytes need), the full scale again the moment it stands or the
    // menu closes: the game is mostly covered and nobody plays it then, and the
    // menu's frame over it must fit the vblank too. MELONDS_NANO_MENU_LIVE_CAP=0
    // keeps the full scale (comparisons)
    static const bool menuLiveCap = !(getenv("MELONDS_NANO_MENU_LIVE_CAP") && getenv("MELONDS_NANO_MENU_LIVE_CAP")[0] == '0');
    bool liveCapped = false;
    auto liveCap = [&](bool on)
    {
        on = on && menuLiveCap;
        if (on == liveCapped)
            return;
        liveCapped = on;
        vk->SetFastForward(on);
        fprintf(stderr, "menu: the game's 3D %s\n", on ? "at 2x while it runs behind the menu" : "back at its scale");
    };
    auto menuRunsGame = [&]() { return menuLiveTest || ra.HardcoreGates(); };
    struct PauseWant
    {
        bool Menu = false, MenuHook = false, Exit = false, Shot = false;
        int Save = -1, Load = -1;
        bool Swap = false;      // the Swap Screens shortcut: the setting is changed, the pause's end applies it
        int Sleep = 0;          // 1: the session's power key or lid, 2: the system turned the screen off
        bool Relight = false;   // the panels went dark with the screen on (PowerSleep.h)
        std::string ExitWhy;    // (with Exit) "" Back held, else what stopped the game
        std::string ShotPrefix;
        std::vector<std::string> Nav;   // menu_nav hooks for the menu once it is open
    } want;
    bool pauseArmed = false;
    uint32_t liveGen = ~0u, fxGen = ~0u;
    // the verdict the screen effect in force was chosen under (applyFx)
    bool fxUnregistered = false;
    // The emulated DS's lid: shut while the Close Lid shortcut holds it shut or, with
    // "Physical Lid Closes DS Lid" on, while the console's own lid is (PowerSleep.h).
    // The game sees the lid as a DS game does and pauses itself; opened, it gets the
    // DS's lid interrupt (NDS::SetLidClosed()). Set again after anything that makes
    // the console anew (a restart, a state loaded)
    bool lidKey = false, lidSwitch = false, lidFollowsSwitch = false;
    auto lidApply = [&]()
    {
        const bool shut = lidKey || lidSwitch;
        // (a dual session: the lid is an input like the keys, DS A takes it in its frame hook)
        if (dualB || MelonNano::DualDs::Active())
        {
            MelonNano::DualDs::SetLocalLid(shut);
            return;
        }
        if (nds->IsLidClosed() == shut)
            return;
        nds->SetLidClosed(shut);
        fprintf(stderr, "lid: the DS's lid %s (%s), frame %llu\n", shut ? "closes" : "opens",
                lidSwitch ? "the console's lid" : lidKey ? "the shortcut" : "nothing holds it shut", (unsigned long long)frame);
    };
    // Sleep and wake (PowerSleep.h): what the watcher saw, or flips that
    // failed since the last look. 1 the session's own sleep, 2 the screen was
    // turned off by the system, 3 dark panels with the screen on, 4 the power
    // key was held for the power off, 0 nothing.
    // Only called when one of the two moved (two relaxed loads a frame)
    int64_t lastDisplayCheckUs = 0;
    // (the power key held a second and a half: the in-game menu, taken with the hooks below)
    bool powerMenuAsked = false;
    auto displayCheck = [&]() -> int
    {
        const int seen = power.Take();
        if (seen & MelonNano::PowerWatch::MenuHold)
            powerMenuAsked = true;
        if (seen & MelonNano::PowerWatch::LidMoved)
        {
            // the console's lid moved (or a sleep ended): the DS's lid with it
            lidSwitch = lidFollowsSwitch && power.LidShut();
            lidApply();
        }
        const uint64_t errs = drm.CommitErrors();
        const bool failing = errs != commitErrorsSeen;
        commitErrorsSeen = errs;
        // (the power key held 5 s: the game is saved and ended, the session's end powers the console off)
        if ((seen & MelonNano::PowerWatch::PowerOffHold) && MelonNano::Session::Active())
        {
            MelonNano::Session::AskPower(false);
            return 4;
        }
        if (seen & (MelonNano::PowerWatch::SleepPress | MelonNano::PowerWatch::LidClosed))
            return 1;
        if (!failing && !(seen & MelonNano::PowerWatch::Resumed))
            return 0;
        // (a run of failed flips is looked at every 50 ms, not at each one)
        const int64_t now = NowUs();
        if (failing && !(seen & MelonNano::PowerWatch::Resumed) && now - lastDisplayCheckUs < 50000)
            return 0;
        lastDisplayCheckUs = now;
        if (MelonNano::PowerWatch::ScreenOff())
            return 2;
        fprintf(stderr, "sleep: %s with the screen on: the panels are relit\n",
                failing ? "flips failed" : "a suspend the session did not run");
        return 3;
    };
    // the LCD screen effect (ScreenFx.h): at the start, when the menu closes,
    // and while the menu is open, so its frozen game shows a change at once
    // (the game is paused then: the canvas may be made). While the game runs on
    // behind the menu (hardcore) no effect is drawn: the effect's pass over a
    // running game under the menu costs more than the vblank leaves on the
    // larger panels, and the menu covers most of the game anyway; it is back
    // the moment the game stands or the menu closes (setLive and applyLive
    // call this again).
    // A console that is not registered gets no effect at all, only its badge
    // (LicenseBadge.h): the setting is read as ever and stays as it is, it is
    // just not drawn until the console is registered
    auto applyFx = [&]()
    {
        const uint32_t g = MelonNano::Settings::Generation();
        const bool unregistered = licenseBadge.Unregistered();
        if (g == fxGen && unregistered == fxUnregistered)
            return;
        MelonNano::ScreenFxTile::SetScreenAligned(MelonNano::Settings::GetBool(MelonNano::Settings::Key::ShaderAlign, false));
        fxGen = g;
        fxUnregistered = unregistered;
        const int chosen = MelonNano::ScreenFx::Resolve();
        const int fx = menuLive || unregistered ? (int)MelonNano::ScreenFx::None : chosen;
        if (fx != present.Fx())
            fprintf(stderr, "settings: screen effect %s (%s)\n", MelonNano::ScreenFx::Name(fx),
                    unregistered ? (std::string("the console is not registered; ") + MelonNano::ScreenFx::Name(chosen) + " is set").c_str()
                                 : MelonNano::ScreenFx::ResolveSource().c_str());
        present.SetFx(*vk, fx);
        menuGfx.SetFx(present.Fx());
    };
    // The 3D resolution and the screens' places, live (the Display page): at a
    // frame boundary with nothing in flight, in the menu's loop and when the
    // pause ends. The scale the setting asks for against the memory
    // (fitScale(), the images of the scale in force counted as given back),
    // the renderer's images at it (VKRenderer::SetRenderSettings(), as a
    // melonDS frontend changes the scale), each panel's part of the scanout
    // image for it as at the start (scanFor()), the panel that shows the DS top
    // screen; the planes take the new layout at the next flip
    // (DrmScanout::Reshape()), the scanout images, canvas and factors are made
    // again when the parts change size (VkPresent::Rebuild()), the menu, the
    // touch panel and the pacer's reference panel follow. A --scale or
    // --swap-screens on the command line holds until the setting changes.
    // Nothing of it touches the emulated console
    int scaleSetting = MelonNano::Settings::GetInt(MelonNano::Settings::Key::Scale, MelonNano::ScaleFit::kDefaultScale);
    bool swapSetting = MelonNano::Settings::GetBool(MelonNano::Settings::Key::SwapScreens, false);
    uint32_t displayGen = MelonNano::Settings::Generation();
    auto applyDisplay = [&]()
    {
        const uint32_t g = MelonNano::Settings::Generation();
        if (g == displayGen)
            return;
        displayGen = g;
        namespace K = MelonNano::Settings::Key;
        vk->SetSeamJoins(MelonNano::Settings::GetBool(K::SeamJoin, true));
        const int wantScale = std::clamp(MelonNano::Settings::GetInt(K::Scale, MelonNano::ScaleFit::kDefaultScale),
                                         MelonNano::ScaleFit::kMinScale, MelonNano::ScaleFit::kMaxScale);
        const bool wantSwap = MelonNano::Settings::GetBool(K::SwapScreens, false);
        const bool scaleMoved = wantScale != scaleSetting && wantScale != opt.Scale;
        const bool swapMoved = wantSwap != swapSetting && wantSwap != opt.SwapScreens;
        scaleSetting = wantScale;
        swapSetting = wantSwap;
        if (!scaleMoved && !swapMoved)
            return;
        const int64_t t0 = NowUs();
        present.WaitQueued(*vk);
        drm.WaitOutstanding(0);
        // (the renderer's images may be made again: the smoothing's sets name them)
        present.SmoothForget(*vk);
        int newTop = drm.TopPanel();
        if (swapMoved)
        {
            const int def = atoi(MelonNano::GetProp("persist.gammaos.nano.primary_display", "0").c_str());
            newTop = wantSwap ? (def == 1 ? 0 : 1) : (def == 1 ? 1 : 0);
            opt.SwapScreens = wantSwap;
        }
        std::string notice;
        int newScale = opt.Scale;
        if (scaleMoved)
        {
            const MelonNano::ScaleFit::Fit fit =
                fitScale(wantScale, MelonNano::ScaleFit::RendererBytes(vk->GetScaleFactor(), fitDynres, fitDeep));
            if (fit.Scale != fit.Wanted)
                notice = "RAM TOO LOW FOR\n" + std::to_string(fit.Wanted) + "X: RUNNING " + std::to_string(fit.Scale) + "X";
            newScale = fit.Scale;
        }
        const int oldScale = opt.Scale;
        // (the renderer's scale and the scenes' as they were: the way back below)
        const int oldRender = vk->GetScaleFactor(), oldHeld = vk->HeldSceneScale();
        // (the screens at the panels' scale over the player's 3D scale: panelScaleFor())
        // (only when the scale moved: a swap alone keeps both)
        const int newRender =
            scaleMoved ? panelScaleFor(newScale, MelonNano::ScaleFit::RendererBytes(oldRender, fitDynres, fitDeep)) : oldRender;
        const int newHeld = scaleMoved ? (newRender != newScale ? newScale : 0) : oldHeld;
        if (newRender != oldRender || newHeld != oldHeld)
        {
            vk->SetSceneScale(newHeld);
            rs.ScaleFactor = newRender;
            vk->SetRenderSettings(rs);
            if (newHeld && (rs.ScaleFactor != newRender || vk->HeldSceneScale() != newHeld))
            {
                fprintf(stderr, "scale: %dx 3D under %dx screens not possible, %dx throughout\n", newHeld, newRender, newHeld);
                vk->SetSceneScale(0);
                rs.ScaleFactor = newScale;
                vk->SetRenderSettings(rs);
            }
            menuGfx.KeepFrozen(*vk);
            const int got = vk->HeldSceneScale() ? vk->HeldSceneScale() : rs.ScaleFactor;
            if (got != newScale)
                notice = "NO IMAGES FOR " + std::to_string(newScale) + "X\nRUNNING " + std::to_string(got) + "X";
            newScale = got;
        }
        const auto [sw, sh] = scanFor(newScale);
        const MelonNano::DrmPanel& p0 = drm.Panel(0);
        const bool resized = (sw ? sw : p0.Width) != p0.ScanW || (sh ? sh : p0.Height) != p0.ScanH;
        drm.Reshape(sw, sh, newTop);
        if (resized && !present.Rebuild(*vk) && newScale != oldScale)
        {
            // (no scanout images for it: the scale in force stays, with its layout)
            vk->SetSceneScale(oldHeld);
            rs.ScaleFactor = oldRender;
            vk->SetRenderSettings(rs);
            menuGfx.KeepFrozen(*vk);
            notice = "NO IMAGES FOR " + std::to_string(newScale) + "X\nRUNNING " + std::to_string(oldScale) + "X";
            newScale = oldScale;
        }
        else if (!resized)
            present.ScreensMoved(*vk);
        opt.Scale = newScale;
        top = drm.TopPanel();
        bottom = drm.BottomPanel();
        menuGfx.Relayout(opt.SwapScreens);
        // each digitizer stays on its own panel, so their geometry stays; swapped, the
        // game takes the upper panel's digitizer when there is one, none otherwise
        // (Input::Sample), and the menu each panel's for what is drawn on it
        const int unswappedTop = atoi(MelonNano::GetProp("persist.gammaos.nano.primary_display", "0").c_str()) == 1 ? 1 : 0;
        const MelonNano::DrmPanel& dp = drm.Panel(unswappedTop ^ 1);
        input.SetTouchPanel(dp.Width, dp.Height, dp.MountDeg, !opt.SwapScreens);
        if (ff.On || liveCapped)
            vk->SetFastForward(true);
        if (!notice.empty())
            overlay.SetNotice(*vk, notice, 8);
        fprintf(stderr, "display: %dx (asked %dx), the DS top screen on panel %d%s, %.1f ms\n", opt.Scale, wantScale,
                drm.TopPanel(), opt.SwapScreens ? " (swapped)" : "", (NowUs() - t0) / 1000.0);
    };
    // the live settings (Settings::Generation() moved): at the start and when the menu closes
    uint32_t screenGen = ~0u;
    // the per-screen scale (Settings ScreenFit / TopScale / BottomScale): before the effect
    // (its cells follow the screens' size), and after a layout change the rectangles the menu's
    // frozen game takes and the touch mapping. Both when the menu closes (applyLive) and while
    // it is open (the frame loop of the menu), so a row's change shows behind the menu at once
    auto applyScreenScale = [&]()
    {
        if (const uint32_t g = MelonNano::Settings::Generation(); g != screenGen)
        {
            screenGen = g;
            namespace K = MelonNano::Settings::Key;
            const bool fit = MelonNano::Settings::GetBool(K::ScreenFit, false);
            const float tp = (float)atof(MelonNano::Settings::Get(K::TopScale).c_str());
            const float bp = (float)MelonNano::Settings::GetInt(K::BottomScale, 100);
            if (present.SetScreenScale(fit, tp, bp))
                fxGen = ~0u;    // (the effect's factors are made again for the new size)
        }
    };
    float sentW[2] {}, sentH[2] {};
    bool rectsSent = false;
    // touchToo: the touch mapping as well, every time (the menu closing: a swap may have
    // taken effect); the menu's own frames send it only when a rectangle moved
    auto applyScreenRects = [&](bool touchToo)
    {
        // the menu's frozen game at the rectangles gameplay draws (0 x 0 with the setting
        // off: the plain fit, nothing sent), again only when one moved (a scale row, a swap)
        bool moved = false;
        float w[2] {}, h[2] {};
        for (int k = 0; k < drm.NumPanels() && k < 2; k++)
        {
            if (!present.ScreenSize(k, w[k], h[k]))
                w[k] = h[k] = 0.0f;
            moved = moved || w[k] != sentW[k] || h[k] != sentH[k];
        }
        if (moved || !rectsSent)
        {
            rectsSent = true;
            for (int k = 0; k < 2; k++)
            {
                sentW[k] = w[k];
                sentH[k] = h[k];
                menuGfx.SetScreenSize(k, w[k], h[k]);
            }
            if (moved)
                menuGfx.Relayout(opt.SwapScreens);
        }
        if (!moved && !touchToo)
            return;
        // a touch through the screen's drawn rectangle on each digitizer's own panel
        // (the lower panel's, the upper one's)
        const int unswappedTop = atoi(MelonNano::GetProp("persist.gammaos.nano.primary_display", "0").c_str()) == 1 ? 1 : 0;
        input.SetTouchFraction(present.ScreenFraction(unswappedTop ^ 1), present.ScreenFraction(unswappedTop));
    };
    // Motion smoothing (MotionSmooth.h, the Display page's row): offered only where both
    // panels refresh a whole number of times per DS frame (DrmScanout::Stride(), measured
    // from the panels' mode, no device list); MELONDS_NANO_SMOOTH=0/1 (tests) wins over the
    // setting for the run and writes nothing
    const char* smoothEnv = getenv("MELONDS_NANO_SMOOTH");
    auto applySmooth = [&]()
    {
        if (!smoothOffered)
            return;
        // (not on a console that is not registered: it gets no effect but its badge, see applyFx;
        // the setting stays as it is)
        const bool want = (smoothEnv && smoothEnv[0] ? smoothEnv[0] == '1'
                                                     : MelonNano::Settings::GetBool(MelonNano::Settings::Key::MotionSmooth, false)) &&
                          !licenseBadge.Unregistered();
        if (want != present.Smoothing())
        {
            present.WaitQueued(*vk);
            drm.WaitOutstanding(0);
            present.SetSmoothing(*vk, want);
        }
        // the exact mode (MotionSmooth::SetExact()): MELONDS_NANO_SMOOTH_MODE (tests), else
        // the runtime property sys.gammaos.melonds_nano.smooth_mode, "exact"; anything else
        // keeps the smoothing as it was
        const char* modeEnv = getenv("MELONDS_NANO_SMOOTH_MODE");
        const std::string mode = modeEnv ? std::string(modeEnv) : MelonNano::GetProp("sys.gammaos.melonds_nano.smooth_mode", "");
        smoothExactWanted = mode == "exact";
        present.SetSmoothExact(smoothExactWanted);
        present.SetSmoothPainterHeld(smoothExactWanted && smoothExactLow);
    };
    auto applyLive = [&]()
    {
        applyScreenScale();
        applyFx();
        applyDisplay();
        applySmooth();
        applyScreenRects(true);
        const uint32_t g = MelonNano::Settings::Generation();
        if (g == liveGen)
            return;
        liveGen = g;
        namespace K = MelonNano::Settings::Key;
        // the button mapping as the settings have it now, and the menu's own
        input.SetMap(MelonNano::InputMap::Load(), MelonNano::InputMap::Defaults(MelonNano::Settings::GetBool(K::NintendoLayout, false)));
        input.SetStickDpad(MelonNano::Settings::GetBool(K::StickDpad, true));
        // the lid closes the DS's lid first where the console has a lid switch, unless
        // turned off (Controls); the console sleeps when it stays shut for the delay
        lidFollowsSwitch = power.On() && MelonNano::Settings::GetBool(K::PhysLidClose, MelonNano::PowerWatch::HasLidSwitch());
        power.SetLidDelay(lidFollowsSwitch ? std::clamp(MelonNano::Settings::GetInt(K::LidSleepMs, 2500), 1, 60000) : 0);
        if (!lidFollowsSwitch && lidSwitch)
        {
            lidSwitch = false;
            lidApply();
        }
        input.SetTouchRot(MelonNano::Settings::GetInt(K::TouchRotation, -1));
        if (audioOn)
            audio.SetVolume(MelonNano::Settings::GetInt(K::Volume, 100));
        mic.ApplySettings();
        ff.SettingLimit = MelonNano::Settings::GetInt(K::FfLimit, 300);
        if (ff.On)
            ffRetime();
        // (MELONDS_OVERLAY, the benches' switch, wins over the setting)
        if (!getenv("MELONDS_OVERLAY"))
        {
            const int fps = MelonNano::Settings::GetInt(K::FpsCounter, 0);
            const MelonNano::PerfOverlay::Level want = fps >= 2 ? MelonNano::PerfOverlay::Full : fps == 1 ? MelonNano::PerfOverlay::Fps
                                                                                                     : MelonNano::PerfOverlay::Off;
            if (overlay.GetLevel() != want)
                overlay.SetLevel(*vk, want);
        }
    };
    applyLive();
    // the frames the game runs behind the menu (menuLive): a line a second with --stats
    struct MenuLiveWindow
    {
        int Frames = 0, Flips = 0, Lost = 0, GpuN = 0;
        double EmuSum = 0, EmuMax = 0, MenuSum = 0, MenuMax = 0, GpuSum = 0, GpuMax = 0;
        int64_t Start = 0, LastFlip = 0;
    } liveWin;
    // the flips of menu frames: their scanout images are free again, nothing else
    // (behind the menu in hardcore also the window's flips, vblanks lost and GPU times)
    auto takeMenuFlips = [&]()
    {
        results.clear();
        drm.TakeResults(results);
        for (const MelonNano::FlipResult& r : results)
        {
            if (!r.Ok)
            {
                slotBusy[r.Slot] = false;
                continue;
            }
            if (onScreen >= 0 && onScreen != r.Slot)
                slotBusy[onScreen] = false;
            onScreen = r.Slot;
            if (menuLive && r.HasFlipTime)
            {
                const int64_t flip = r.FlipUs[bottom];
                const double P = drm.PeriodUs();
                if (liveWin.LastFlip && P > 0.0)
                    liveWin.Lost += std::max(0, (int)((double)(flip - liveWin.LastFlip) / P + 0.5) - 1);
                liveWin.LastFlip = flip;
                liveWin.Flips++;
                if (r.SubmitUs && r.FenceUs > r.SubmitUs)
                {
                    const double gpu = (r.FenceUs - r.SubmitUs) / 1000.0;
                    liveWin.GpuSum += gpu;
                    liveWin.GpuMax = std::max(liveWin.GpuMax, gpu);
                    liveWin.GpuN++;
                }
            }
        }
    };
    // (MELONDS_NANO_STATEHASH, see PrintStateHash; a state loaded at the start counts too)
    const int hashFrames = getenv("MELONDS_NANO_STATEHASH") ? atoi(getenv("MELONDS_NANO_STATEHASH")) : 0;
    int hashLeft = opt.LoadState.empty() && !autoLoaded ? 0 : hashFrames, hashDone = 0;
    std::string hashWhat = "start";
    // a slot written from the paused game: the state, then its picture
    int savingSlot = -1;
    // (with the check on: what the capture hold and the 3D scale were at a slot save or load)
    auto hashNote = [&](const char* what, int n)
    {
        if (hashFrames > 0)
            printf("statenote %s:%d caphold %d carried %d scale %d direct %d menu %d\n", what, n, nds->GPU.CapHold.Active ? 1 : 0,
                   nds->GPU.CapHold.Carried ? 1 : 0, vk->LayerScaleShown(), vk->DirectScale(), menuGfx.Shown() ? 1 : 0);
    };
    // The JIT starts cold after a slot save and after a slot load. A compiled
    // block keeps what its first run found (see ARMJIT::BeginStateLoad), so the
    // way a game runs on depends on the code compiled before: a run that went
    // on from a save, the same state loaded later in the session, and the
    // state loaded at the start of a fresh process (always cold, and exact run
    // to run) parted in the RAM, the TCMs and the registers within frames.
    // Cold after both, the three are one: the game resumes from a slot exactly
    // as it went on from the save, in this session or any other. The cost is
    // the compiling of the first frames after it, as at a start.
    // MELONDS_NANO_SLOTCOLD=0 keeps the compiled code (as before, for comparisons)
    static const bool slotCold = !(getenv("MELONDS_NANO_SLOTCOLD") && getenv("MELONDS_NANO_SLOTCOLD")[0] == '0');
    auto saveSlot = [&](int n)
    {
        // (a dual session: a state of one DS on one console only, never taken)
        if (MelonNano::DualDs::Active())
        {
            menu.Toast("Not during netplay");
            return;
        }
        // (the game runs behind the menu: the picture of the frame the state is taken after)
        if (menuLive)
        {
            vk->PreSavestate();
            grab.Start(*vk);
        }
        hashNote("save", n);
        stateSaver.TakeNow(*nds, slots.StatePath(n));
#ifdef JIT_ENABLED
        if (slotCold)
            nds->JIT.Reset();
#endif
        if (hashFrames > 0)
        {
            hashLeft = hashFrames;
            hashDone = 0;
            hashWhat = "save:" + std::to_string(n);
        }
        savingSlot = n;
        MelonNano::Picture pic;
        if (grab.Finish(*vk, true) && grab.Thumbnail(pic))
            slots.PutThumb(n, pic);
        menu.SlotChanged(n);
    };
    // Every way out of the game writes the autosave (AutoResume.h): Exit game, Back held,
    // "Restart game to apply", a stop by a signal. Only once the game has been on the
    // panels (gameShown, frameChores): a start that never got there (it failed, or the
    // launch load is still unproven) leaves the autosave before it in place
    bool gameShown = false, exitSaved = false;
    // A two-player session over the network (DualDs.h, set once it started) and its stands
    // (DualDs::Hold): this console's menu asked for (it opens at the stop both consoles agree
    // on), a menu the stand opened by itself, the frame composed as the frozen picture of a
    // stand to come, a stand the menu was shown for
    bool dualNetOn = false;
    bool dualMenuAsked = false, dualMenuHook = false, dualAutoMenu = false, dualFrozen = false, dualHoldShown = false;
    // (a frame was run without the other console to give the menu its picture: it opens at once)
    bool dualBroke = false;
    auto exitSave = [&](const char* why)
    {
        if (!gameShown)
        {
            fprintf(stderr, "autosave: not written (%s): the game never reached the panels\n", why);
            return;
        }
        if (MelonNano::DualDs::Active())
        {
            fprintf(stderr, "autosave: not written (%s): a dual session\n", why);
            return;
        }
        fprintf(stderr, "autosave: written on the way out (%s)\n", why);
        saveSlot(MelonNano::kAutosaveSlot);
        exitSaved = true;
    };
    // The two-player session ends on this console (left from the menu, or the other console
    // gone): DS B goes and the other console is told, the player's DS is kept in the autosave as
    // on any way out (its save has what the session wrote), and the program starts again alone
    // with a notice (DualStart.h)
    auto endTwoPlayer = [&](const std::string& notice)
    {
        MelonNano::DualDs::Stop();
        exitSave("the two-player session ended");
        MelonNano::DualStart::ArmAlone(notice);
    };
    // how the background write of a slot ended, as a message in the menu
    auto saveToast = [&](bool block)
    {
        if (savingSlot < 0)
            return;
        for (int i = 0; block && i < 4000 && stateSaver.Busy(); i++)
            usleep(1000);
        const int r = stateSaver.TakeResult();
        if (!r)
            return;
        menu.Toast(r > 0 ? (savingSlot == MelonNano::kAutosaveSlot ? "Saved in the autosave slot" : "State saved") : "Save failed");
        menu.SlotChanged(savingSlot);
        savingSlot = -1;
    };
    auto loadSlot = [&](int n) -> bool
    {
        if (MelonNano::DualDs::Active())
        {
            menu.Toast("Not during netplay");
            return false;
        }
        if (!slots.Get(n).Used)
        {
            menu.Toast("No save state");
            return false;
        }
        // (the menu dims the row; every other way in stops here)
        if (ra.HardcoreGates())
        {
            fprintf(stderr, "ra: hardcore, slot %d is not loaded\n", n);
            menu.Toast("Load state is off in hardcore");
            return false;
        }
        // (a slot of the other console: the menu marks it, the load says why it does not go)
        if (const int held = MelonNano::Dsi::StateConsole(slots.StatePath(n)); held >= 0 && held != (nds->ConsoleType == 1 ? 1 : 0))
        {
            LoadStateFile(*nds, slots.StatePath(n));
            menu.Toast(held == 1 ? "This state is of DSi mode" : "This state is of DS mode");
            return false;
        }
        hashNote("load", n);
        std::vector<uint8_t> raProgress;
        const bool ok = LoadStateFile(*nds, slots.StatePath(n), &raProgress);
        if (ok)
            ra.LoadProgress(raProgress.data(), raProgress.size());
#ifdef JIT_ENABLED
        if (slotCold)
            nds->JIT.Reset();
#endif
        menu.Toast(ok ? "State loaded" : "Load failed");
        if (ok && hashFrames > 0)
        {
            hashLeft = hashFrames;
            hashDone = 0;
            hashWhat = "load:" + std::to_string(n);
        }
        return ok;
    };
    auto shot = [&](const std::string& prefix)
    {
        MelonNano::Picture top, bottom;
        const std::string p = prefix.empty() ? "/data/local/tmp/melonds_nano_shot" : prefix;
        if (menuLive)
        {
            vk->PreSavestate();
            grab.Start(*vk);
        }
        if (grab.Finish(*vk, true) && grab.Screens(top, bottom))
            slots.PutShot(p, std::move(top), std::move(bottom));
        else
            fprintf(stderr, "shot: no frame to write\n");
        // with the menu on screen also what the panels show (MenuGfx draws it again into readable images)
        if (menuGfx.Shown())
            menuGfx.RequestShot(p + "_menu");
        // MELONDS_NANO_SHOT_FX (tests): the panels' pixels of this frame with
        // LCD effects ("all", "current" for the one in force, or names joined
        // with ','), through the copy pass
        if (const char* e = getenv("MELONDS_NANO_SHOT_FX"); e && e[0])
        {
            std::vector<int> fxs;
            if (!strcmp(e, "all"))
            {
                for (int i = 0; i < MelonNano::ScreenFx::Count; i++)
                    fxs.push_back(i);
            }
            else if (!strcmp(e, "current"))
                fxs.push_back(present.Fx());
            else
            {
                std::string list = e;
                for (size_t at = 0; at <= list.size();)
                {
                    size_t end = list.find(',', at);
                    if (end == std::string::npos)
                        end = list.size();
                    const int fx = MelonNano::ScreenFx::FromName(list.substr(at, end - at));
                    if (fx >= 0)
                        fxs.push_back(fx);
                    at = end + 1;
                }
            }
            if (!present.ShotPanels(*vk, p, fxs))
                fprintf(stderr, "shot: the panels' pictures could not be written\n");
        }
        // MELONDS_NANO_SHOT_SCANOUT=1 (tests): the scanout image on the panels now, read back
        // (what the pictures above cannot show: the panels' colour matrices, the menu, the boxes)
        if (const char* e = getenv("MELONDS_NANO_SHOT_SCANOUT"); e && e[0] == '1')
        {
            if (!present.ShotScanout(*vk, p))
                fprintf(stderr, "shot: the scanout image could not be read\n");
        }
    };
    // the game from its start, the cartridge and its save as they are
    auto restartGame = [&]()
    {
        nds->Reset();
        nds->SetupDirectBoot(romName);
        nds->Start();
        // RetroAchievements starts over with it (and turns hardcore on when that was asked
        // for); in hardcore no cheat runs
        ra.GameRestarted();
        if (ra.HardcoreGates() && !nds->AREngine.Cheats.empty())
        {
            nds->AREngine.Cheats.clear();
            fprintf(stderr, "ra: hardcore, the cheats are off\n");
        }
        fprintf(stderr, "melonds-nano: the game starts over\n");
        // (a console that starts over has its lid open: shut again when ours is)
        lidApply();
    };
    // the requests of the test hooks; true when the game should end
    auto takeHooks = [&](bool menuOpen)
    {
        std::vector<MelonNano::InputHook> hooks;
        input.TakeHooks(hooks);
        // The power key held: the menu opens (it is not closed by a hold: held on, the
        // console powers off at five seconds as before).
        if (powerMenuAsked)
        {
            powerMenuAsked = false;
            if (!menuOpen)
                want.Menu = want.MenuHook = true;
        }
        for (const MelonNano::InputHook& h : hooks)
        {
            if (h.Name == "menu")
            {
                if (h.Value != "0")
                {
                    if (menuOpen)
                        menu.Close();
                    else
                        want.Menu = want.MenuHook = true;
                }
            }
            else if (h.Name == "menu_nav")
            {
                if (menuOpen)
                    menu.Nav(h.Value);
                else
                    want.Nav.push_back(h.Value);
            }
            else if (h.Name == "load_state" && ra.HardcoreGates())
                fprintf(stderr, "ra: hardcore, the load_state hook does nothing\n");
            else if (h.Name == "load_state" && (MelonNano::Netplay::Active() || MelonNano::DualDs::Active()))
                fprintf(stderr, "netplay: in a session, the load_state hook does nothing\n");
            else if (h.Name == "save_state" || h.Name == "load_state")
            {
                const int n = atoi(h.Value.c_str());
                if (n >= 0 && n < MelonNano::kStateSlots && !h.Value.empty() && isdigit((unsigned char)h.Value[0]))
                    (h.Name[0] == 's' ? want.Save : want.Load) = n;
            }
            else if (h.Name == "shot")
            {
                want.Shot = true;
                want.ShotPrefix = h.Value.size() > 1 && h.Value[0] == '/' ? h.Value : std::string();
            }
            else if (h.Name == "ff")
            {
                ff.Want = h.Value != "0" && !uncapped && !MelonNano::DualDs::Active();
                ff.PressUs = 0;
            }
            else if ((h.Name == "mic_cue" || h.Name == "ram_dump") && ra.HardcoreGates())
                fprintf(stderr, "ra: hardcore, the %s hook does nothing\n", h.Name.c_str());
            else if (h.Name == "mic_cue" && audioOn)
            {
                // (tests: a tone through the game's own output, for the microphone to
                // hear) "<Hz>,<ms>[,<dBFS>[,<hex DS address of a word to log>[,<end Hz>]]]",
                // an end frequency makes it a linear sweep
                static std::vector<int16_t> cue;
                double hz = 1000, ms = 500, db = -12, hz2 = 0;
                unsigned addr = 0;
                sscanf(h.Value.c_str(), "%lf,%lf,%lf,%x,%lf", &hz, &ms, &db, &addr, &hz2);
                if (hz2 <= 0)
                    hz2 = hz;
                const int rate = audio.SampleRate();
                const int n = std::clamp((int)(ms * rate / 1000.0), 1, rate * 10);
                cue.assign((size_t)n, 0);
                const double amp = 32767.0 * pow(10.0, db / 20.0);
                const int ramp = std::min(n / 2, rate / 500);   // 2 ms ends
                for (int i = 0; i < n; i++)
                {
                    const double env = std::min({1.0, (i + 1.0) / (ramp + 1.0), (n - i) / (ramp + 1.0)});
                    const double t = (double)i / rate;
                    cue[i] = (int16_t)lrint(amp * env * sin(2.0 * M_PI * (hz * t + (hz2 - hz) * t * t * rate / (2.0 * n))));
                }
                const uint32_t word = addr ? *(const uint32_t*)&nds->MainRAM[(addr & nds->MainRAMMask) & ~3u] : 0;
                audio.PlayCue(cue.data(), n);
                fprintf(stderr, "test: cue %.0f..%.0f Hz %.0f ms %.1f dBFS at t %.6f, frame %d, word 0x%08x = %u\n", hz, hz2, ms, db,
                        NowUs() / 1e6, frame, addr, word);
            }
            else if (h.Name == "ram_dump")
            {
                // (tests) "<hex DS address>,<hex length>,<file>": main RAM as it is now
                unsigned addr = 0, len = 0;
                char path[256] = {0};
                if (sscanf(h.Value.c_str(), "%x,%x,%255s", &addr, &len, path) == 3 && len > 0 && len <= nds->MainRAMMask + 1)
                {
                    std::vector<u8> buf(len);
                    for (unsigned i = 0; i < len; i++)
                        buf[i] = nds->MainRAM[(addr + i) & nds->MainRAMMask];
                    FILE* f = fopen(path, "wb");
                    if (f)
                    {
                        fwrite(buf.data(), 1, len, f);
                        fclose(f);
                    }
                    fprintf(stderr, "test: ram 0x%08x + 0x%x %s %s, frame %d, t %.6f\n", addr, len, f ? "written to" : "could not be written to",
                            path, frame, NowUs() / 1e6);
                }
            }
            else if (h.Name == "ff_limit")
            {
                // (a percent, 0 uncapped; -1 or "default": the setting again; never stored)
                ff.HookLimit = (h.Value == "-1" || h.Value == "default") ? -1 : std::max(0, atoi(h.Value.c_str()));
                fprintf(stderr, "ff: speed %d %% (0: uncapped) by the hook\n", ffLimitNow());
                if (ff.On)
                    ffRetime();
            }
        }
    };
    // (the menu in hardcore runs game frames and ends a fast forward: two pieces of the
    // frame loop, defined with it below)
    std::function<void()> menuFrameChores, menuFfExit;
    // the menu, one frame per vblank, until it is closed; false: the game ends.
    // opensLive: runPause held nothing for it (it opened in hardcore)
    auto menuLoop = [&](bool opensLive) -> bool
    {
        input.SetMenuOpen(true);
        // (a two-player session's stand opens it on the Netplay page by itself)
        if (dualAutoMenu)
            menu.OpenNetplay(input.Sample().Held);
        else
            menu.Open(input.Sample().Held);
        for (const std::string& n : want.Nav)
            menu.Nav(n);
        want.Nav.clear();
        bool keep = true, restart = false;
        int64_t prev = NowUs();
        // (the menu's own pace, told when it closes: one frame per vblank)
        int64_t lastShown = 0;
        int shown = 0, over20 = 0;
        double gapSum = 0.0, gapMax = 0.0;
        uint64_t liveFrames = 0;
        uint32_t volumeGen = MelonNano::Settings::Generation();
        // The game behind the menu runs (menuLive, hardcore) or stands (the
        // pause). A change waits for the frames on their way; running, rc_client
        // gets its frames again and a sound the pause faded out comes back;
        // standing, it is a pause from here as if the menu had opened now:
        // rc_client idles, the sound fades out, the frame shown becomes the
        // menu's frozen picture and the picture of the slots
        auto setLive = [&](bool on, bool force = false)
        {
            if (on == menuLive && !force)
                return;
            present.WaitQueued(*vk);
            drm.WaitOutstanding(0);
            takeMenuFlips();
            menuLive = on;
            // (the effect off while the game runs behind the menu, back when it stands)
            fxGen = ~0u;
            applyFx();
            menuGfx.SetLive(*vk, on);
            liveCap(on);
            if (on)
            {
                ra.SetPaused(false);
                if (soundHeld)
                {
                    audio.Resume();
                    soundHeld = false;
                }
                if (micHeld)
                {
                    mic.Resume();
                    micHeld = false;
                }
                liveWin = MenuLiveWindow {};
                liveWin.Start = NowUs();
            }
            else
            {
                ra.SetPaused(true);
                if (!micHeld)
                {
                    mic.Pause(false);
                    micHeld = true;
                }
                if (audioOn && !soundHeld)
                {
                    if (feeder.Running())
                        feeder.Drain();
                    audio.Pause();
                    soundHeld = true;
                }
                vk->PreSavestate();
                grab.Start(*vk);
            }
            lastShown = 0;
            fprintf(stderr, "menu: %s, frame %llu\n", !on ? "the game stands behind the menu"
                                                     : ra.HardcoreGates() ? "hardcore, the game runs on behind the menu"
                                                                          : "the game runs on behind the menu (MELONDS_NANO_MENU_LIVE)",
                    (unsigned long long)frame);
        };
        // (opened in hardcore and the gates went meanwhile, e.g. during a sleep
        // taken first: the pause runPause did not take, from here)
        if (menuRunsGame())
            setLive(true);
        else if (opensLive)
            setLive(false, true);
        while (menu.Visible() && !StopRequested)
        {
            const int64_t tIter = NowUs();
            // (the run's length holds while the game runs)
            if (menuLive && ((opt.Seconds > 0 && tIter - tStart >= (int64_t)(opt.Seconds * 1e6)) || (opt.Frames && frame >= opt.Frames)))
            {
                menu.CloseNow();
                break;
            }
            // (a "Shader" change shows on the frozen game at once, and so do
            // the 3D resolution's layout and a swap; with the game running the
            // frames on their way flip first)
            if (const uint32_t g = MelonNano::Settings::Generation(); menuLive && (g != fxGen || g != displayGen || g != volumeGen))
            {
                present.WaitQueued(*vk);
                drm.WaitOutstanding(0);
                takeMenuFlips();
                // (its sound plays: the volume as the slider moves)
                volumeGen = g;
                if (audioOn)
                    audio.SetVolume(MelonNano::Settings::GetInt(MelonNano::Settings::Key::Volume, 100));
            }
            applyScreenScale();
            applyFx();
            applyDisplay();
            applyScreenRects(false);
            const int64_t now = NowUs();
            const float dt = (float)(now - prev) / 1e6f;
            prev = now;
            MelonNano::InputSample s = input.Sample();
            if ((power.Pending() || drm.CommitErrors() != commitErrorsSeen) && power.On()) [[unlikely]]
            {
                // the sleep with the menu open: it is open again after the wake
                if (const int d = displayCheck(); d != 0)
                {
                    if (d == 4)
                    {
                        fprintf(stderr, "melonds-nano: power off requested (the power key held in the menu)\n");
                        exitSave("the power key held in the menu");
                        menu.CloseNow();
                        keep = false;
                        break;
                    }
                    present.WaitQueued(*vk);
                    drm.WaitOutstanding(0);
                    takeMenuFlips();
                    if (d == 3)
                        MelonNano::PowerWatch::RelightPanels(drm, StopRequested);
                    else
                    {
                        // (a game running behind the menu stands while the device sleeps, as in play)
                        const bool wasLive = menuLive;
                        if (wasLive)
                        {
                            ra.SetPaused(true);
                            if (audioOn)
                            {
                                if (feeder.Running())
                                    feeder.Drain();
                                audio.Pause();
                            }
                        }
                        mic.Pause(true);    // (stopped for the menu or running behind it: closed for the sleep)
                        if (audioOn)
                            audio.Hold(true);
                        power.SleepUntilWake(drm, d == 1, opt.RealTime ? kPrioEmu : 0, StopRequested);
                        if (audioOn)
                            audio.Hold(false);
                        concIdle = 0;
                        if (wasLive)
                        {
                            if (audioOn)
                                audio.Resume();
                            ra.SetPaused(false);
                            mic.Resume();
                        }
                    }
                    commitErrorsSeen = drm.CommitErrors();
                    prev = NowUs();
                    lastShown = 0;
                    liveWin.LastFlip = 0;
                    continue;
                }
            }
            if (s.Exit)
            {
                // Back held: out of the game from the menu too, autosaved
                fprintf(stderr, "melonds-nano: exit requested (Back held)\n");
                exitSave("Back held in the menu");
                menu.CloseNow();
                keep = false;
                break;
            }
            if (s.MenuToggle)
                menu.Close();
            if (s.Hook)
            {
                want = PauseWant();
                takeHooks(true);
                if (want.Save >= 0)
                    saveSlot(want.Save);
                if (want.Load >= 0)
                    loadSlot(want.Load);
                if (want.Shot)
                    shot(want.ShotPrefix);
                want = PauseWant();
            }
            // (a two-player session behind the menu: its steps go on (the other console's stops,
            // a resync), a menu its stand opened closes by itself when the session goes on and
            // the player pressed nothing, and becomes the player's own stop once they did)
            if (dualNetOn)
            {
                MelonNano::DualDs::Service();
                if (dualAutoMenu && menu.Untouched() && MelonNano::DualDs::Holding() == MelonNano::DualDs::Hold::None &&
                    !menu.Closing())
                    menu.Close();
                else if (dualAutoMenu && !menu.Untouched() && !dualMenuAsked)
                {
                    MelonNano::DualDs::AskStop(true);
                    dualMenuAsked = true;
                }
                if (MelonNano::DualNet::FromMenu() && MelonNano::DualDs::Holding() == MelonNano::DualDs::Hold::Ended)
                {
                    const std::string why = MelonNano::DualNet::PeerLeft() ? "The other console left." : "The link to the session was lost.";
                    fprintf(stderr, "dualnet: %s The game goes on alone.\n", why.c_str());
                    endTwoPlayer(why);
                    menu.CloseNow();
                    keep = false;
                    break;
                }
            }
            // (a session joined from the Netplay page that its host started as a two-player one)
            if (!MelonNano::DualDs::Active() && MelonNano::DualStart::TakeStart())
            {
                exitSave("a two-player session starts");
                menu.CloseNow();
                keep = false;
                break;
            }
            const MelonNano::IngameMenu::Request q =
                menu.Frame(dt, s.Held, MelonNano::MenuTouch {s.MenuTouchDown, s.MenuTouchTapped, s.MenuTouchX, s.MenuTouchY},
                                                                    MelonNano::MenuTouch {s.MenuTopTouchDown, s.MenuTopTouchTapped, s.MenuTopTouchX, s.MenuTopTouchY},
                           s.Controls);
            // The game behind the menu follows the gates, after the menu's own
            // choices of this frame ("Switch to softcore and load" stops it before
            // the state loads). A restart (the Restart row, or hardcore turned on:
            // rc_client wants the game to start over) is taken at once while the
            // game runs; asked while it stands, the game stands until the restart
            // after the menu, as before (the softcore game is not run on into it)
            {
                const bool raRestart = ra.TakeRestart();
                const bool restartAsked = q.What == MelonNano::IngameMenu::Request::RestartGame || raRestart;
                if (restartAsked && !menuLive)
                    restart = true;
                setLive(menuRunsGame() && !restart);
                if (restartAsked && menuLive)
                    restartGame();
                else if (restartAsked)
                    restart = true;
            }
            switch (q.What)
            {
                case MelonNano::IngameMenu::Request::SaveState:
                    saveSlot(q.Slot);
                    break;
                case MelonNano::IngameMenu::Request::LoadState:
                    loadSlot(q.Slot);
                    break;
                case MelonNano::IngameMenu::Request::LeaveTwoPlayer:
                    fprintf(stderr, "dualnet: this player left the session\n");
                    endTwoPlayer("");
                    keep = false;
                    break;
                case MelonNano::IngameMenu::Request::ExitGame:
                    exitSave("Exit game");
                    keep = false;
                    break;
                case MelonNano::IngameMenu::Request::RestartToApply:
                    // the game goes on from where it is once it has started again
                    exitSave("Restart game to apply");
                    if (MelonNano::Session::Active())
                        MelonNano::SetProp("sys.gammaos.melonds_nano.resume_slot",
                                           slots.Base() + "|" + std::to_string(MelonNano::kAutosaveSlot));
                    MelonNano::Session::RequestRelaunch();
                    keep = false;
                    break;
                case MelonNano::IngameMenu::Request::RestartToApplyFresh:
                    // (hardcore) the game starts again from its beginning: saved in the autosave
                    // slot as always, but nothing resumes it, so the session stays hardcore
                    // (a resume asked earlier and never taken would make it softcore: dropped)
                    exitSave("Restart game to apply, fresh");
                    MelonNano::SetProp("sys.gammaos.melonds_nano.resume_slot", "");
                    // (and Auto load state on launch does not bring the autosave back at this one
                    // start: it is a state of the console or the BIOS the game is leaving)
                    MelonNano::SetProp("sys.gammaos.melonds_nano.fresh_start", slots.Base());
                    MelonNano::Session::RequestRelaunch();
                    keep = false;
                    break;
                case MelonNano::IngameMenu::Request::PowerOff:
                case MelonNano::IngameMenu::Request::Reboot:
                    // the game saved as for Exit game; the session's end has init power the console off or reboot it
                    exitSave(q.What == MelonNano::IngameMenu::Request::Reboot ? "Reboot" : "Power Off");
                    MelonNano::Session::AskPower(q.What == MelonNano::IngameMenu::Request::Reboot);
                    keep = false;
                    break;
                case MelonNano::IngameMenu::Request::OverrideCreate:
                    menu.Toast(MelonNano::Settings::CreateOverride() ? "Per-game override created" : "Could not create the override");
                    break;
                case MelonNano::IngameMenu::Request::OverrideDelete:
                    menu.Toast(MelonNano::Settings::DeleteOverride() ? "Per-game override deleted" : "Could not delete the override");
                    break;
                case MelonNano::IngameMenu::Request::CheatsChanged:
                    // (kept in the file; in hardcore none runs, nor in a two-player session: a code on
                    // one console's DS only would part the two)
                    if (ra.HardcoreGates() || MelonNano::DualDs::Active())
                        nds->AREngine.Cheats.clear();
                    else
                        cheats.Apply(*nds);
                    if (userLayout)
                        MelonNano::UserDirs::FixMedia(cheats.FilePath());
                    break;
                default:
                    break;
            }
            saveToast(false);
            if (!keep || !menu.Visible())
                break;
            if (menuGfx.Shown() || menuLive)
            {
                // the game (frozen, or its next frame) and the menu into a free scanout image
                if (menuGfx.Shown())
                    menu.Draw(menuGfx);
                int slot = -1;
                for (;;)
                {
                    for (int i = 0; i < nslots; i++)
                        if (!slotBusy[i] && i != onScreen) { slot = i; break; }
                    if (slot >= 0 || StopRequested)
                        break;
                    present.WaitQueued(*vk);
                    if (!drm.WaitOutstanding(std::max(0, drm.Outstanding() - 1)))
                        break;
                    takeMenuFlips();
                }
                if (slot < 0)
                    break;
                double menuMs = (NowUs() - tIter) / 1000.0;
                if (menuLive)
                {
                    // one frame of the game behind the menu: nothing held, no touch (the
                    // player let go when the menu opened), composed into the renderer's
                    // own output (MenuGfx takes it as its picture), its sound out, then
                    // rc_client_do_frame as after any frame
                    present.BeginFrame(*vk, slot);
                    if (MelonNano::DualDs::Controlled())
                        MelonNano::DualDs::SetLocalInput(0xFFF, false, 0, 0);
                    else
                    {
                        nds->SetKeyMask(0xFFF);
                        nds->ReleaseScreen();
                    }
                    const int64_t t0 = NowUs();
                    mic.BeforeFrame(*nds, ff.On, ra.HardcoreGates());
                    if (!MelonNano::DualDs::Active())
                        MelonNano::DualStart::NoteFrame(CaptureOverCapture(*nds));
                    melonDS::Vulkan::Trace::Event(melonDS::Vulkan::Trace::FrameStart, frame);
                    nds->RunFrame();
                    melonDS::Vulkan::Trace::Event(melonDS::Vulkan::Trace::RunFrameEnd, frame);
                    const double emuMs = (NowUs() - t0) / 1000.0;
                    if (feeder.Running())
                        feeder.Post();
                    else if (audioOn)
                        audio.Feed(*nds);
                    else
                    {
                        static s16 sink[1024 * 2];
                        while (nds->SPU.GetOutputSize() > 0 && nds->SPU.ReadOutput(sink, 1024) > 0) {}
                    }
                    if (ra.Active())
                        ra.DoFrame();
                    if (hashLeft > 0)
                    {
                        hashLeft--;
                        PrintStateHash(*nds, hashWhat.c_str(), ++hashDone);
                    }
                    frame++;
                    if (menuFrameChores)
                        menuFrameChores();
                    liveFrames++;
                    liveWin.Frames++;
                    liveWin.EmuSum += emuMs;
                    liveWin.EmuMax = std::max(liveWin.EmuMax, emuMs);
                }
                const int64_t tRec = NowUs();
                slotBusy[slot] = true;
                present.Present(*vk, slot, frame, [&drm, &present, slot](int fence, const MelonNano::VkPresent::PresentTiming& pt)
                {
                    MelonNano::FlipResult t;
                    t.FrameStartUs = NowUs();
                    t.SubmitUs = pt.SubmitUs;
                    drm.Queue(slot, present.Buffer(slot), fence, t);
                });
                // standing, the next menu frame starts once this one is on the
                // panels; running, once the one two back is: two frames may wait
                // for their flips while the next is emulated, so the GPU, which
                // starts on a frame's menu only when the frame has run, always has
                // the next one queued (a long frame of the game costs no vblank;
                // the menu's own input shows two frames later, the game has none)
                menuMs += (NowUs() - tRec) / 1000.0;
                present.WaitQueued(*vk);
                drm.WaitOutstanding(menuLive ? 2 : 0);
                takeMenuFlips();
                if (present.HasRetired())
                    present.ReleaseRetired();
                if (menuLive)
                {
                    liveWin.MenuSum += menuMs;
                    liveWin.MenuMax = std::max(liveWin.MenuMax, menuMs);
                    const int64_t tw = NowUs();
                    if (tw - liveWin.Start >= 1000000)
                    {
                        const double secs = (tw - liveWin.Start) / 1e6;
                        const MelonNano::RaClient::FrameCost raCost = ra.TakeFrameCost();
                        total.AddRa(raCost);
                        if (opt.Stats)
                        {
                            const int n = std::max(1, liveWin.Frames);
                            printf("menu-live: %.2f fps | game %.2f | lost %d | emu %.2f/%.2f | menu %.2f/%.2f | gpu %.2f/%.2f", liveWin.Flips / secs,
                                   liveWin.Frames / secs, liveWin.Lost, liveWin.EmuSum / n, liveWin.EmuMax, liveWin.MenuSum / n, liveWin.MenuMax,
                                   liveWin.GpuN ? liveWin.GpuSum / liveWin.GpuN : 0.0, liveWin.GpuMax);
                            if (audioOn)
                            {
                                MelonNano::AudioOut::Stats as {};
                                {
                                    std::lock_guard<std::mutex> work(nds->SPU.OutputWork);
                                    as = audio.TakeStats();
                                }
                                printf(" | audio fill %d..%d underruns %llu", as.FillMin, as.FillMax, (unsigned long long)as.Underruns);
                            }
                            if (raCost.Frames)
                                printf(" | ra %llu frames %.1f/%.1f us", (unsigned long long)raCost.Frames, raCost.AvgUs, raCost.MaxUs);
                            printf(" | frame %llu\n", (unsigned long long)frame);
                        }
                        else if (audioOn)
                        {
                            std::lock_guard<std::mutex> work(nds->SPU.OutputWork);
                            audio.TakeStats();
                        }
                        const int64_t lastFlip = liveWin.LastFlip;
                        liveWin = MenuLiveWindow {};
                        liveWin.Start = tw;
                        liveWin.LastFlip = lastFlip;
                    }
                }
                const int64_t t = NowUs();
                if (lastShown)
                {
                    const double gap = (t - lastShown) / 1000.0;
                    gapSum += gap;
                    gapMax = std::max(gapMax, gap);
                    over20 += gap > 20.0 ? 1 : 0;
                }
                lastShown = t;
                shown++;
            }
            else
            {
                // nothing to draw with: the frozen frame stays on the panels
                const int64_t next = drm.NextVblankAfter(NowUs());
                timespec ts;
                ts.tv_sec = next / 1000000;
                ts.tv_nsec = (next % 1000000) * 1000;
                clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
            }
        }
        saveToast(true);
        if (shown > 1)
            fprintf(stderr, "menu: %d frames shown, %.2f ms apart on average, longest %.2f ms, %d over 20 ms\n", shown,
                    gapSum / (shown - 1), gapMax, over20);
        if (liveFrames)
            fprintf(stderr, "menu: the game ran %llu frames behind it, frame %llu\n", (unsigned long long)liveFrames,
                    (unsigned long long)frame);
        if (restart)
            restartGame();
        return keep && !StopRequested;
    };
    // the game stops at the top of the loop (see above); false: it ends
    auto runPause = [&]() -> bool
    {
        // (hardcore: the menu holds nothing, the game runs on behind it: menuLive)
        const bool liveMenu = want.Menu && menuRunsGame() && (menuGfx.Shown() || want.MenuHook);
        // (no frame runs: RetroAchievements idles on its helper thread meanwhile, and the
        // GPU bus vote setting goes back to the system's: GpuBusHold.h)
        if (!liveMenu || want.Sleep)
        {
            ra.SetPaused(true);
            MelonNano::GpuBusHold::Release();
        }
        struct Resume
        {
            MelonNano::RaClient& Ra;
            ~Resume() { Ra.SetPaused(false); }
        } raResume {ra};
        // (a fast forward stops for the pause too: its threads back at their levels,
        // its sound, which plays, faded out; both as they were after it. Behind the
        // menu in hardcore the game runs at its own speed: the fast forward ends,
        // and ff.Want, which stays, starts it again after the menu)
        bool ffPaused = ff.On;
        if (ffPaused && liveMenu)
        {
            menuFfExit();
            ffPaused = false;
        }
        else if (ffPaused)
        {
            ffSched.Exit();
            if (audioOn && ff.Sound)
            {
                if (feeder.Running())
                    feeder.Drain();
                audio.Pause();
            }
        }
        present.WaitQueued(*vk);
        drm.WaitOutstanding(0);
        collect();
        // no capture while the game stands (a sleep closes the microphone's stream).
        // Keyed to the game standing, not to the menu being open: a menu that runs the
        // game on (RetroAchievements hardcore) skips this and the Resume() below
        // (menuLoop's setLive starts and stops it when the game does under the menu)
        if (!liveMenu || want.Sleep)
        {
            mic.Pause(want.Sleep != 0);
            micHeld = true;
        }
        // the sound fades out for the menu and for a load (a save or a shot is too short to hear;
        // in a fast forward it is out already; behind the menu in hardcore it plays on)
        const bool quiet = (!(want.Menu && !liveMenu) && want.Load < 0 && !want.Exit && !want.Sleep) || ff.On;
        soundHeld = audioOn && !quiet;
        if (soundHeld)
        {
            if (feeder.Running())
                feeder.Drain();
            audio.Pause();
        }
        vk->PreSavestate();
        grab.Start(*vk);
        bool keep = true;
        if (want.Exit)
        {
            const std::string why = want.ExitWhy.empty() ? std::string("Back held") : want.ExitWhy;
            fprintf(stderr, "melonds-nano: exit requested (%s)\n", why.c_str());
            exitSave(why.c_str());
            keep = false;
        }
        else
        {
            if (want.Sleep)
            {
                if (audioOn)
                    audio.Hold(true);
                power.SleepUntilWake(drm, want.Sleep == 1, opt.RealTime ? kPrioEmu : 0, StopRequested);
                if (audioOn)
                    audio.Hold(false);
                // (the press that woke it is the player's: the pacer plays tight from here)
                concIdle = 0;
            }
            else if (want.Relight)
                MelonNano::PowerWatch::RelightPanels(drm, StopRequested);
            // (the flips that failed while the panels were off are the sleep's)
            if (want.Sleep || want.Relight)
                commitErrorsSeen = drm.CommitErrors();
            if (want.Save >= 0)
                saveSlot(want.Save);
            if (want.Load >= 0)
                loadSlot(want.Load);
            if (want.Shot)
                shot(want.ShotPrefix);
            // (a menu that could not be drawn is not opened by a press: the game goes
            // on instead of standing frozen under nothing; the test hook opens it anyway)
            if (want.Menu && (menuGfx.Shown() || want.MenuHook))
                keep = menuLoop(liveMenu);
            else if (want.Menu)
                fprintf(stderr, "menu: it could not be drawn, the game goes on\n");
        }
        // (the menu is the player's: Back and its own keys never reach the frame
        // loop's count of frames with nothing pressed, see ffExit)
        if (want.Menu && concPlayer)
        {
            concIdle = 0;
            concBrightKnown = false;
        }
        // (the effect the game ran behind the menu without comes back with applyLive)
        if (menuLive)
            fxGen = ~0u;
        menuLive = false;
        // (a state loaded brings its console's lid with it: ours again)
        lidApply();
        want = PauseWant();
        if (menuGfx.Shown())
            menuGfx.Hide();
        // the menu's frames flip before the game's
        present.WaitQueued(*vk);
        drm.WaitOutstanding(0);
        takeMenuFlips();
        liveCap(false);
        grab.Release(*vk);
        input.SetMenuOpen(false);
        raUi.MenuClosed();
        if (!keep)
            return false;
        // nothing of the pause is a sample of the game's frames
        lastFrameStartUs = 0;
        lastFlip = 0;
        prevFenceUs = 0;
        prevSampled = false;
        gridRef = 0;
        win = Window {};
        tWin = NowUs();
        overlayFrame0 = frame;
        applyLive();
        // (the capture comes back when the game stood; a game that ran on behind the
        // menu to its end never stopped hearing it)
        if (micHeld)
        {
            mic.Resume();
            micHeld = false;
        }
        if (soundHeld)
            audio.Resume();
        soundHeld = false;
        if (ffPaused)
        {
            if (audioOn && ff.Sound)
                audio.Resume();
            ffSched.Enter(drm.PeriodUs() > 0.0 ? drm.PeriodUs() : 1e6 / 60.0);
        }
        // the frames run again
        MelonNano::GpuBusHold::Acquire();
        return true;
    };

    // once a frame, right after frame++
    auto frameChores = [&]()
    {
        // the first frame on the panels (or a second of frames when no flip lands, a
        // sleeping device): the game is up, and the crash marker of a launch load goes
        if (!gameShown) [[unlikely]]
        {
            if (presented > 0 || frame >= 60)
            {
                gameShown = true;
                if (autoSlot.Armed())
                {
                    autoSlot.Disarm();
                    fprintf(stderr, "autosave: the loaded state reached the panels (frame %d), its marker is gone\n", frame);
                }
            }
        }
        // RetroAchievements on screen: one test a frame while nothing is up or on its way
        if (raUi.Wanted()) [[unlikely]]
            raUi.Frame(*vk, ff.On);
        // The badge of a console that is not registered: one test a frame on a registered
        // one. The verdict changed while the game runs: the game stops for a moment after
        // this frame, as for a save, and the pause's end takes the screen effect away or
        // brings it back (applyFx)
        // the volume keys: the slider for a second and a half after a change
        if (volumeHud.Wanted()) [[unlikely]]
            volumeHud.Frame(*vk);
        if (licenseBadge.Wanted()) [[unlikely]]
        {
            licenseBadge.Frame(*vk);
            if (licenseBadge.Unregistered() != fxUnregistered)
                pauseArmed = true;
        }
        // The thread housekeeping of frames 2, 60 and 300 (the driver's
        // submission thread raised, the core placement, the per thread CPU
        // baseline and its report) reads /proc for every thread and prints a
        // line per thread: about 3 ms on the emulation thread, which made frame
        // 301 start late and lose its vblank in every run. It runs on a helper
        // thread at normal priority now; nothing in the frame waits for it.
        // The boot window of a resumed game closed: the normal policy from here. The core
        // hold goes, the core placement is planned again as a session started now would
        // plan it, and the driver's thread is looked for once more (off this thread, as below)
        if (bootWindowClosed) [[unlikely]]
        {
            bootWindowClosed = false;
            if (chores.joinable())
                chores.join();
            chores = std::thread([&]()
            {
                pthread_setname_np(pthread_self(), "mn-chores");
                sched_param sp {};
                sched_setscheduler(0, SCHED_OTHER, &sp);
                const int clusters = bootCores.Release();
                coreRules = planCores();
                ApplyCores(coreRules, false);
                const int raised = RaiseDriverThreads(driverPrio);
                ConsoleNote("boot priority: the boot window is over, the normal policy from here: %d core_ctl cluster%s released, "
                            "the core placement planned again (%zu rule%s), %d more GPU driver thread%s raised, the ROM copy may start",
                            clusters, clusters == 1 ? "" : "s", coreRules.size(), coreRules.size() == 1 ? "" : "s", raised,
                            raised == 1 ? "" : "s");
            });
        }
        if ((driverPrio && (frame == 2 || frame == 60)) || frame == 300)
        {
            if (chores.joinable())
                chores.join();
            const bool mid = frame == 300;
            chores = std::thread([&, mid]()
            {
                pthread_setname_np(pthread_self(), "mn-chores");
                sched_param sp {};
                sched_setscheduler(0, SCHED_OTHER, &sp);    // not the emulator's real time level it was created at
                if (driverPrio)
                {
                    const int n = RaiseDriverThreads(driverPrio);
                    if (n)
                        fprintf(stderr, "driver: %d submission thread%s at SCHED_FIFO %d\n", n, n == 1 ? "" : "s", driverPrio);
                }
                if (!mid)
                    return;
                ApplyCores(coreRules, true);
                threadsMid = ReadThreads(true, "start");
                tThreadsMid = NowUs();
                if (audioOn)
                {
                    const int cs = audio.CallbackSched.load();
                    fprintf(stderr, "audio: callback thread policy %d prio %d%s%s\n", cs < 0 ? -1 : cs >> 8, cs < 0 ? -1 : cs & 0xFF,
                            audio.BoostErrno.load() ? ", boost denied: " : "", audio.BoostErrno.load() ? strerror(audio.BoostErrno.load()) : "");
                }
            });
        }
    };
    menuFrameChores = frameChores;

    // Netplay without a router (NetLink.h): a console's network left up or saved by a session
    // that ended with the emulator killed is put away now, and whatever this session opens or
    // joins is put back when the game ends, however it ends from here.
    // (a two-player session started from the Netplay page keeps the network it was started on:
    // the run after it, alone again, puts it away)
    if (!MelonNano::DualStart::SessionRun())
        MelonNano::NetLink::ForgetStale();
    // (local wireless from the game's own menus, see Netplay.h AutoStart)
    // (not in a dual session: its DSes are linked to each other, DualDs.h)
    const bool dualOn = dualB != nullptr;
    if (const melonDS::NDSCart::CartCommon* cart = nds->NDSCartSlot.GetCart(); cart && !dualOn)
    {
        MelonNano::Netplay::AutoStart(cart->GetHeader().GameCodeAsU32());
        // (a state loaded at launch may have the game's wireless on already: it was powered before
        // the automatic link was there to hear it, and is told now, as when the game powers it)
        if (nds->Wifi.IsPoweredOn())
            melonDS::Platform::MP_Begin(nds->UserData);
    }
    struct NetplayEnd
    {
        ~NetplayEnd()
        {
            MelonNano::Netplay::Leave();
            // (the program starts again in a two-player session on this network: it stays)
            if (!MelonNano::DualStart::RelaunchIntoSession())
                MelonNano::NetLink::RestoreNow();
        }
    } netplayEnd;

    // The emulation's accuracy (System > Accuracy, Settings.h Key::Accuracy): Accurate or Fast
    // (melonDS::NDS::SetFastMode), from the next frame on. A Netplay session (Netplay::Active(),
    // opened by hand or from the game's own menus) runs Fast unless the Netplay page says the
    // game's setting (Netplay::FastInSession), and the game's setting is back when it ends;
    // hardcore runs Accurate. Looked at once a frame, before the frame's input (applyInput);
    // the setting is read again only when a setting changed (Settings::Generation())
    uint32_t accuracyGen = MelonNano::Settings::Generation() - 1;
    bool accuracyFastSetting = false;
    int accuracyNow = -1;
    auto applyAccuracy = [&]()
    {
        const uint32_t g = MelonNano::Settings::Generation();
        if (g != accuracyGen)
        {
            accuracyGen = g;
            accuracyFastSetting = MelonNano::Settings::Get(MelonNano::Settings::Key::Accuracy) == "fast";
        }
        // (a dual session takes its accuracy once, before the first frame, for both DSes:
        // it never changes for one alone)
        if (dualOn && accuracyNow >= 0)
            return;
        const bool session = MelonNano::Netplay::Active() || dualOn;
        bool wanted = !ra.HardcoreGates() &&
                      ((session && MelonNano::Netplay::FastInSession()) || accuracyFastSetting);
        // (over the network: what the host said, the same on both consoles)
        if (dualOn)
            MelonNano::DualDs::AgreedFast(wanted);
        if ((int)wanted == accuracyNow)
            return;
        const bool fast = nds->SetFastMode(wanted);
        if (accuracyNow < 0 || (int)fast != accuracyNow)
            fprintf(stderr, "accuracy: %s%s\n", fast ? "fast" : "accurate",
                    fast != wanted ? " (MELONDS_COARSE)" : session && fast && !accuracyFastSetting ? " (netplay session)" : "");
        accuracyNow = wanted;
    };
    applyAccuracy();

    // a dual session: DS B joins DS A before its first frame (DualDs.h), and stops before
    // DS A goes, however the frame loop ends
    if (dualB)
        MelonNano::DualDs::Start(*nds, std::move(dualB), opt.RealTime,
                                 [](melonDS::NDS& n, const char* what, int k) { PrintStateHash(n, what, k); });
    struct DualEnd
    {
        ~DualEnd() { MelonNano::DualDs::Stop(); }
    } dualEnd;
    // a session over the network: DS A's state for a resync, saved and loaded between frames
    // with the renderer made ready for it as for a savestate (DualDs.h)
    dualNetOn = dualOn && MelonNano::DualNet::Active();
    // The auto frameskip in a two-player session: catch-up frames for every lost vblank, not only
    // for a minor dip. Two consoles that pace to their own vblanks wait for each other's input:
    // a frame one console lost and never made up leaves it a frame behind, the other waits for
    // it, and over a few such frames both lose the union of their misses (Diddy Kong Racing's
    // intro: 55.4 frames shown a second on both against 58.6 alone). Made up at once, each
    // console keeps its own pace and the other never waits. The input delay is the same (a
    // catch-up frame takes the input sampled for it, DualDs.cpp AHook), the picture skipped is
    // one the panel had no vblank for anyway. (MELONDS_NANO_AUTOSKIP_* still set them for tests)
    // (tests, MELONDS_DUALNET_ABTEST=<s>: every s seconds the session goes from these limits and
    // the wider slack between the DSes, DualDs.cpp kNetBehind, to step 2's (the single player's
    // limits, a slack of 3) and back, so the two can be compared inside one run, under one
    // Wi-Fi; the log says which from which frame)
    const int abSingle[4] = {kSkipLostMax, kSkipPerSec, kSkipGap, kSkipMaxDeficit};
    const int abTestS = dualNetOn ? std::max(0, envInt("MELONDS_DUALNET_ABTEST", 0)) : 0;
    int64_t abNextUs = 0;
    bool abNew = true;
    if (dualNetOn)
    {
        if (!getenv("MELONDS_NANO_AUTOSKIP_LOST"))
            kSkipLostMax = 60;
        if (!getenv("MELONDS_NANO_AUTOSKIP_RATE"))
            kSkipPerSec = 12;
        if (!getenv("MELONDS_NANO_AUTOSKIP_GAP"))
            kSkipGap = 2;
        if (!getenv("MELONDS_NANO_AUTOSKIP_DEFICIT"))
            kSkipMaxDeficit = 3;
        fprintf(stderr, "melonds-nano: a two-player session: catch-up frames for every lost vblank (up to %d a second)\n", kSkipPerSec);
    }
    if (dualNetOn)
        MelonNano::DualDs::SetStateHooks(
            [&](std::vector<u8>& out) -> bool
            {
                present.WaitQueued(*vk);
                drm.WaitOutstanding(0);
                vk->PreSavestate();
                melonDS::Savestate st;
                const bool ok = nds->DoSavestate(&st) && !st.Error;
                if (ok)
                    out.assign((const u8*)st.Buffer(), (const u8*)st.Buffer() + st.Length());
                return ok;
            },
            [&](const std::vector<u8>& in) -> bool
            {
                present.WaitQueued(*vk);
                drm.WaitOutstanding(0);
                vk->PreSavestate();
                melonDS::Savestate st((void*)in.data(), (u32)in.size(), false);
                return !st.Error && nds->DoSavestate(&st) && !st.Error;
            });


    // What the test hooks below keep (MELONDS_NANO_TEST_WALK, _SHOTS, _KEYS, _TOUCH, MELONDS_NANO_KEY_LOG):
    // read and played from the start of each run, by its emulated frames
    struct FrameTests
    {
        int WalkStart = -1, WalkHalf = 0;
        bool WalkRead = false;
        std::vector<int> ShotFrames;
        std::string ShotPrefix;
        bool ShotsRead = false;
        size_t ShotsAt = 0;
        std::vector<std::array<int, 4>> KeysPlay;
        bool KeysRead = false;
        size_t KeysAt = 0;
        int KeysX = 0, KeysY = 0, KeysHeld = 0;
        uint32_t KeyLogged = 0xFFF;
        int TouchStart = -1, TouchHalf = 0, TouchP[4] = {};
        bool TouchRead = false;
        bool ToldNoArt = false;
    } tests;
    // The frame's input, sampled as late as possible (the frame loop and the
    // fast forward call it right before RunFrame()): the pause requests, the
    // shortcuts (InputMap.h: the fast forward toggle, the screen swap, the states, the
    // lid, the overlay), the keys and the touch
    auto applyInput = [&]()
    {
        // (local wireless play: the session's sockets served once a frame, see Netplay.h)
        MelonNano::Netplay::Frame();
        // (a session that started or ended takes its accuracy from the next frame on)
        applyAccuracy();
        // (what happens in the session while the game is played is said on a card)
        switch (MelonNano::Netplay::TakeNote())
        {
            case 1: raUi.Notice("Netplay", "A console joined", ""); break;
            case 2: raUi.Notice("Netplay", "A console left.", ""); break;
            case 4: raUi.Notice("Netplay", "The other console could not be reached.", ""); break;
            case 5: raUi.Notice("Netplay", "You joined the session", ""); break;
            case 3:
                raUi.Notice("Netplay", "The link to the session was lost.", "");
                // (the other console's own network, joined for the session, is left with it)
                MelonNano::NetLink::Restore();
                break;
            default: break;
        }
        // (the notice this run started with: a two-player session that ended or did not start)
        if (!startNotice.empty() && gameShown) [[unlikely]]
        {
            raUi.Notice("Netplay", startNotice, "");
            startNotice.clear();
        }
        // (a session joined from the Netplay page that the host started as a two-player one: the
        // game ends here as for Exit game and starts again in it, DualStart.h)
        if (!dualOn && MelonNano::DualStart::TakeStart()) [[unlikely]]
        {
            want.Exit = true;
            want.ExitWhy = "a two-player session starts";
            pauseArmed = true;
        }
        MelonNano::InputSample in = input.Sample();
        // one physical panel: a short Back shows the other DS screen (side by side: the screens
        // change sides), a long one switches between one screen and both side by side; the
        // choice is kept for the next game
        if ((in.ScreenToggles || in.LayoutToggles) && drm.SinglePhysical()) [[unlikely]]
        {
            int layout = drm.SingleLayout(), shown = drm.SingleShown();
            if (in.LayoutToggles & 1)
                layout ^= 1;
            if (in.ScreenToggles & 1)
                shown ^= 1;
            drm.SetSingleLayout(layout, shown);
            MelonNano::SetProp("persist.gammaos.melonds_nano.single_layout", layout ? "1" : "0");
            MelonNano::SetProp("persist.gammaos.melonds_nano.single_shown", shown ? "1" : "0");
        }
        // the touch cursor over the DS bottom screen (one physical panel): shown while the right
        // stick moves it or the stylus is down, and 2.5 s after
        if (drm.HasCursor()) [[unlikely]]
        {
            float cx = 0, cy = 0;
            bool cdown = false;
            int64_t cact = 0;
            input.Cursor(cx, cy, cdown, cact);
            const bool vis = cdown || (cact && MelonNano::NowUs() - cact < 2500000);
            drm.SetCursor(vis, cx / 255.0f, cy / 191.0f, cdown, present.ScreenFraction(drm.BottomPanel()));
        }
        // (no fast forward in a session: this console's time must run as the other's)
        if (MelonNano::Netplay::Active() || dualOn)
        {
            in.FastForwardToggles = 0;
            ff.Want = false;
        }
        // (R2, or what Fast Forward is bound to, toggles it; it starts or ends at the top of the next pass)
        if ((in.FastForwardToggles & 1) && !uncapped)
        {
            ff.Want = !ff.Want;
            ff.PressUs = in.FastForwardPressUs;
        }
        if (in.MenuToggle || in.Hook || in.Exit)
        {
            // the game stops after this frame (see the pause above)
            if (in.Hook)
                takeHooks(false);
            // (without its art the menu cannot be drawn: a press then leaves the game
            // running instead of freezing it under nothing; the test hook still opens it)
            bool& toldNoArt = tests.ToldNoArt;
            if (in.MenuToggle && !menuGfx.Ready() && !toldNoArt)
            {
                toldNoArt = true;
                fprintf(stderr, "menu: no menu art (/system/etc/melonds-nano/menu), Back does not open it\n");
            }
            // (in hardcore it opens over the running game: see menuLive)
            want.Menu = want.Menu || (in.MenuToggle && menuGfx.Ready());
            want.Exit = want.Exit || in.Exit;
            pauseArmed = want.Menu || want.Exit || want.Shot || want.Swap || want.Save >= 0 || want.Load >= 0;
            // (a two-player session: both consoles stop at a frame they agree on, and the menu
            // opens with that frame, see dualStep)
            if (dualNetOn && want.Menu)
            {
                if (!dualMenuAsked)
                    MelonNano::DualDs::AskStop();
                dualMenuAsked = true;
                dualMenuHook = dualMenuHook || want.MenuHook;
                want.Menu = want.MenuHook = false;
                pauseArmed = want.Exit || want.Shot || want.Swap || want.Save >= 0 || want.Load >= 0;
            }
            if (want.Menu)
            {
                // (the frame the menu opens on gets no game input)
                in.KeyMask = 0xFFF;
                in.Touching = false;
                // (nor any card: that frame is the menu's first picture; the cards wait for its close)
                raUi.MenuOpening(*vk);
            }
        }
        // (tests, MELONDS_NANO_TEST_WALK=START:HALF: from emulated frame START on, Down held for HALF
        // frames, then Up for HALF, over and over; by the emulator's own frames, so every run
        // walks the same)
        {
            int& walkStart = tests.WalkStart;
            int& walkHalf = tests.WalkHalf;
            bool& walkRead = tests.WalkRead;
            if (!walkRead)
            {
                walkRead = true;
                if (const char* e = getenv("MELONDS_NANO_TEST_WALK"))
                    if (sscanf(e, "%d:%d", &walkStart, &walkHalf) != 2 || walkHalf <= 0)
                        walkStart = -1;
            }
            if (walkStart >= 0 && frame >= walkStart)
            {
                // (MELONDS_NANO_TEST_WALK_AXIS=x: Right then Left instead, =l: Left then Right)
                static const char* axis = getenv("MELONDS_NANO_TEST_WALK_AXIS");
                static const bool sideways = axis && (axis[0] == 'x' || axis[0] == 'l');
                static const bool leftFirst = axis && axis[0] == 'l';
                const bool first = ((frame - walkStart) / walkHalf) % 2 == 0;
                in.KeyMask &= ~(1u << (sideways ? (first != leftFirst ? 4 : 5) : (first ? 7 : 6)));
            }
        }
        // (tests, MELONDS_NANO_TEST_SHOTS=PREFIX:FRAME,FRAME,...: the shot hook's pictures of those emulated frames,
        // PREFIX_FRAME_top.ppm and _bot.ppm, frames in rising order; by the emulator's own frames, so two runs, or the
        // two accuracy settings, are compared picture for picture)
        {
            std::vector<int>& shotFrames = tests.ShotFrames;
            std::string& shotPrefix = tests.ShotPrefix;
            bool& shotsRead = tests.ShotsRead;
            size_t& shotsAt = tests.ShotsAt;
            if (!shotsRead)
            {
                shotsRead = true;
                if (const char* e = getenv("MELONDS_NANO_TEST_SHOTS"); e && strchr(e, ':'))
                {
                    const char* colon = strchr(e, ':');
                    shotPrefix.assign(e, colon - e);
                    for (const char* p = colon + 1; *p;)
                    {
                        char* end = nullptr;
                        const long f = strtol(p, &end, 10);
                        if (end == p)
                            break;
                        shotFrames.push_back((int)f);
                        p = *end == ',' ? end + 1 : end;
                    }
                }
            }
            if (shotsAt < shotFrames.size() && frame >= shotFrames[shotsAt] && !shotPrefix.empty())
            {
                want.Shot = true;
                want.ShotPrefix = shotPrefix + "_" + std::to_string(frame);
                pauseArmed = true;
                shotsAt++;
            }
        }
        // (tests, MELONDS_NANO_TEST_KEYS=FILE: a recorded play of the direction pad, one "frame x y" a line (x -1 left,
        // 1 right; y -1 up, 1 down), held from that emulated frame on until the next line; by the emulator's own
        // frames, so every run plays the same)
        {
            std::vector<std::array<int, 4>>& keysPlay = tests.KeysPlay;
            bool& keysRead = tests.KeysRead;
            size_t& keysAt = tests.KeysAt;
            int& keysX = tests.KeysX;
            int& keysY = tests.KeysY;
            int& keysHeld = tests.KeysHeld;
            if (!keysRead)
            {
                keysRead = true;
                if (const char* e = getenv("MELONDS_NANO_TEST_KEYS"))
                    if (FILE* f = fopen(e, "r"))
                    {
                        // (a fourth number, optional: the DS buttons held, as bits of the key mask: 1 A, 2 B, ...)
                        char line[96];
                        while (fgets(line, sizeof(line), f))
                        {
                            int fr, x, y, held = 0;
                            if (sscanf(line, "%d %d %d %d", &fr, &x, &y, &held) >= 3)
                                keysPlay.push_back({fr, x, y, held});
                        }
                        fclose(f);
                        fprintf(stderr, "test keys: %zu changes from %s\n", keysPlay.size(), e);
                    }
            }
            if (!keysPlay.empty())
            {
                while (keysAt < keysPlay.size() && frame >= keysPlay[keysAt][0])
                {
                    keysX = keysPlay[keysAt][1];
                    keysY = keysPlay[keysAt][2];
                    keysHeld = keysPlay[keysAt][3];
                    keysAt++;
                }
                if (keysX > 0)
                    in.KeyMask &= ~(1u << 4);
                if (keysX < 0)
                    in.KeyMask &= ~(1u << 5);
                if (keysY < 0)
                    in.KeyMask &= ~(1u << 6);
                if (keysY > 0)
                    in.KeyMask &= ~(1u << 7);
                in.KeyMask &= ~((u32)keysHeld & 0xFFFu);
            }
        }
        gSmoothLogFrame.store(frame, std::memory_order_relaxed);
        // (tests, MELONDS_NANO_KEY_LOG=1: a line whenever the DS buttons the game gets change, as bits
        // of the key mask: 1 A, 2 B, 4 Select, 8 Start, 10 Right, 20 Left, 40 Up, 80 Down, 100 R, 200 L,
        // 400 X, 800 Y)
        {
            static const bool keyLog = getenv("MELONDS_NANO_KEY_LOG") != nullptr;
            uint32_t& keyLogged = tests.KeyLogged;
            if (keyLog && in.KeyMask != keyLogged) [[unlikely]]
            {
                keyLogged = in.KeyMask;
                fprintf(stderr, "keys: frame %d, the game gets 0x%03x\n", frame, ~in.KeyMask & 0xFFFu);
            }
        }
        // (a dual session over the network or from a replay: DS A takes them in its frame hook)
        const bool dualControlled = MelonNano::DualDs::Controlled();
        if (dualControlled)
            MelonNano::DualDs::SetLocalInput(in.KeyMask, in.Touching, (u16)in.TouchX, (u16)in.TouchY);
        else
            nds->SetKeyMask(in.KeyMask);

        // The shortcuts pressed since the last sample (InputMap.h; the input thread counted
        // the presses, none while the menu is open): one test of the whole set a frame
        if (const uint64_t any = [&in] { uint64_t v; memcpy(&v, in.Hotkeys, sizeof(v)); return v; }()) [[unlikely]]
        {
            namespace IM = MelonNano::InputMap;
            auto pressed = [&in](int action) { return in.Hotkeys[action - IM::kFirstHotkey] != 0; };
            // Save State (L1 + R1 + Select unless bound elsewhere): the whole console state,
            // into the slot the menu's Save state row points at, with its picture
            if (pressed(IM::ActSaveState))
            {
                want.Save = menu.Slot();
                pauseArmed = true;
            }
            // Load State: that slot back (never in hardcore, as the menu's row)
            if (pressed(IM::ActLoadState))
            {
                if (ra.HardcoreGates())
                    fprintf(stderr, "ra: hardcore, the Load State shortcut does nothing\n");
                else if (MelonNano::Netplay::Active() || MelonNano::DualDs::Active())
                    raUi.Notice("Netplay", "Not during netplay", "");
                else
                {
                    want.Load = menu.Slot();
                    pauseArmed = true;
                }
            }
            // Swap Screens (L2 unless bound elsewhere): the Display page's setting changed
            // over from what the panels show; the game stops for it after this frame as
            // for a save, and the pause's end moves the screens (applyDisplay)
            if (in.Hotkeys[IM::ActSwapScreens - IM::kFirstHotkey] & 1)
            {
                swapSetting = opt.SwapScreens;
                MelonNano::Settings::SetBool(MelonNano::Settings::Key::SwapScreens, !opt.SwapScreens);
                want.Swap = true;
                pauseArmed = true;
                fprintf(stderr, "display: the Swap Screens shortcut, swap %d\n", opt.SwapScreens ? 0 : 1);
            }
            // Close Lid: the emulated DS's lid shut, and open again at the next press
            if (in.Hotkeys[IM::ActLid - IM::kFirstHotkey] & 1)
            {
                lidKey = !lidKey;
                lidApply();
            }
            // FPS Counter Level (Select + Start + L1 unless bound elsewhere): the next overlay level
            if (pressed(IM::ActOverlay))
            {
                overlay.Cycle(*vk);
                fprintf(stderr, "overlay: level %d\n", (int)overlay.GetLevel());
            }
        }
        // (tests, MELONDS_NANO_TEST_TOUCH=START:HALF:X1:Y1:X2:Y2: from emulated frame START on, the
        // stylus held at X1,Y1 for HALF frames, then at X2,Y2 for HALF, over and over; a game moved by
        // the stylus walks there and back the same in every run)
        {
            int& touchStart = tests.TouchStart;
            int& touchHalf = tests.TouchHalf;
            int (&touchP)[4] = tests.TouchP;
            bool& touchRead = tests.TouchRead;
            if (!touchRead)
            {
                touchRead = true;
                if (const char* e = getenv("MELONDS_NANO_TEST_TOUCH"))
                    if (sscanf(e, "%d:%d:%d:%d:%d:%d", &touchStart, &touchHalf, &touchP[0], &touchP[1],
                               &touchP[2], &touchP[3]) != 6 || touchHalf <= 0)
                        touchStart = -1;
            }
            if (touchStart >= 0 && frame >= touchStart && !in.Touching)
            {
                const int w = ((frame - touchStart) / touchHalf) % 2;
                in.Touching = true;
                in.TouchX = std::clamp(touchP[w * 2], 0, 255);
                in.TouchY = std::clamp(touchP[w * 2 + 1], 0, 191);
            }
        }
        if (dualControlled)
            MelonNano::DualDs::SetLocalInput(in.KeyMask, in.Touching, (u16)in.TouchX, (u16)in.TouchY);
        else if (in.Touching)
            nds->TouchScreen(in.TouchX, in.TouchY);
        else
            nds->ReleaseScreen();
    };

    // ---- fast forward on and off, and one of its frames (see FastForwardState) ----
    // MELONDS_NANO_FF_SKIP=0: every frame of a fast forward is composed and draws
    // its scene, as at full speed (for comparisons)
    const bool ffSkip = !(getenv("MELONDS_NANO_FF_SKIP") && getenv("MELONDS_NANO_FF_SKIP")[0] == '0');
    auto ffEnter = [&]()
    {
        // the frames still on their way flip with their stats (they were paced)
        present.WaitQueued(*vk);
        drm.WaitOutstanding(0);
        collect();
        ff.On = true;
        ff.Entries++;
        ffRetime();
        ff.ShowNext = true;
        ff.NextAim = ff.ShownVbl = 0;
        ff.ShownNo = -1;
        ff.PrevStart = 0;
        ff.LoopUs = ff.ReadyUs = 0.0;
        ff.Tick[0] = ff.Tick[1] = 0;
        ff.WinFrames = ff.WinShown = 0;
        ff.WinEmuUs = 0.0;
        ff.WinStart = NowUs();
        if (audioOn && ff.Sound)
            audio.SetFastForward(true);     // the sound goes on, in pieces
        else if (audioOn)
        {
            // the queue fades out over 5 ms, then the samples go nowhere
            if (feeder.Running())
                feeder.Drain();
            audio.Pause();
            feeder.SetSink(true);
        }
        vk->SetFastForward(true);
        overlay.SetFastForward(*vk, true);
        ffSched.Enter(drm.PeriodUs() > 0.0 ? drm.PeriodUs() : 1e6 / 60.0);
        const int pct = ffLimitNow();
        const int64_t now = NowUs();
        if (pct)
            fprintf(stderr, "ff: on at %d %%, t %.6f, press %.6f\n", pct, now / 1e6, ff.PressUs / 1e6);
        else
            fprintf(stderr, "ff: on, uncapped, t %.6f, press %.6f\n", now / 1e6, ff.PressUs / 1e6);
    };
    auto ffExit = [&]()
    {
        // the threads at their levels again before anything waits
        ffSched.Exit();
        const int64_t asked = NowUs();
        // its last frames flip first (nothing of them reaches the pacer)
        present.WaitQueued(*vk);
        drm.WaitOutstanding(0);
        collect();
        ff.On = false;
        vk->SetFastForward(false);
        overlay.SetFastForward(*vk, false);
        // nothing of the fast forward is a sample of the game's frames (as behind the pause)
        lastFrameStartUs = 0;
        lastFlip = 0;
        prevFenceUs = 0;
        prevSampled = false;
        gridRef = 0;
        lastTarget = 0;
        lateClass = -1;
        std::fill(std::begin(tightSlept), std::end(tightSlept), false);
        std::fill(std::begin(spareExtra), std::end(spareExtra), 0.0);
        // The R2 presses that start and end it are the player's, as a wake's
        // press is: the idle concession counts from here (see concede). R2 is
        // no game key, so the frame loop's count never saw them, and the fast
        // forward's frames are not counted either: the count from before it
        // went on, and in a scene with a moving camera (Pokemon White 2's
        // title) the frames after it started at once, input to flip two
        // periods (33 ms) from the first frame until the next key press. The
        // master brightness is taken afresh as well: a change across the fast
        // forward is no fade the frames after it are in.
        if (concPlayer)
        {
            concIdle = 0;
            concBrightKnown = false;
        }
        scenesAtHandOver = vk->ScenesSubmitted();
        wholeAtHandOver = vk->WholeScenesSubmitted();
        capturesAtHandOver = vk->CapturesSubmitted();
        win = Window {};
        tWin = NowUs();
        overlayFrame0 = frame;
        if (audioOn && ff.Sound)
        {
            // every frame of it in the queue, then back to the usual level at once
            if (feeder.Running())
                feeder.Drain();
            audio.SetFastForward(false);
            audio.TakeStats();      // (the next window starts clean)
        }
        else if (audioOn)
        {
            feeder.SetSink(false);
            audio.Resume();
        }
        fprintf(stderr, "ff: off, %llu frames run and %llu shown since the start, t %.6f, press %.6f\n", (unsigned long long)ff.Frames,
                (unsigned long long)ff.Shown, asked / 1e6, ff.PressUs / 1e6);
    };
    menuFfExit = ffExit;
    // one frame of a fast forward; false: the game ends
    auto ffFrame = [&]() -> bool
    {
        const double P = drm.PeriodUs() > 0.0 ? drm.PeriodUs() : 1e6 / 60.0;
        int64_t now = NowUs();
        // (a pass that held the game, the menu or a slot, is no loop)
        if (ff.PrevStart && now - ff.PrevStart < (int64_t)(4.0 * P))
        {
            const double loop = (double)(now - ff.PrevStart);
            ff.LoopUs = ff.LoopUs > 0.0 ? ff.LoopUs + (loop - ff.LoopUs) / 8.0 : loop;
        }
        // never more than two frames ahead of the GPU (as uncapped): the frame two back is done
        if (const uint64_t back = ff.Tick[frame & 1]; back && !vk->GetScheduler().IsDone(back))
            vk->GetScheduler().Wait(back);
        // the real clock deadline of the cap (a frame behind it by more than two
        // steps starts the count again from now: no burst to catch up)
        if (ff.StepUs > 0.0)
        {
            now = NowUs();
            if (ff.Due < (double)now - 2.0 * ff.StepUs)
                ff.Due = (double)now;
            const int64_t due = (int64_t)ff.Due;
            if (due > now + 100)
            {
                timespec ts;
                ts.tv_sec = due / 1000000;
                ts.tv_nsec = (due % 1000000) * 1000;
                clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
            }
            ff.Due += ff.StepUs;
        }
        // a free scanout image for a shown frame (the frames ahead flip one per vblank)
        const bool show = ff.ShowNext;
        int slot = -1;
        if (show)
        {
            for (;;)
            {
                for (int i = 0; i < nslots; i++)
                    if (!slotBusy[i]) { slot = i; break; }
                if (slot >= 0 || StopRequested)
                    break;
                present.WaitQueued(*vk);
                if (!drm.WaitOutstanding(std::max(0, drm.Outstanding() - 1)))
                    break;
                collect();
            }
            if (slot < 0)
                return false;
        }
        // Which frames are shown: every vblank gets one of the last frames that
        // can be done for it. The next frame aims at the first vblank it can
        // make with a margin m that comes after the last shown frame's, and is
        // shown when the frame after it would be done less than h before that
        // vblank. The margin and h keep a frame that starts a little late or
        // takes a little longer on its vblank (picking the very last frame that
        // makes it lost about three vblanks a second uncapped, in a model of
        // these times with their spread). A shown frame aims at that vblank, or
        // later when it started too late. And never while two frames are on
        // their way to the panels: shown frames faster than the panels would
        // fill the scanout images and tie the frames to the vblanks (Sonic at
        // 110 % ran at 100 % so).
        // Decided a frame ahead: this frame's line 215 draws the next frame's 3D
        // scene only when that frame is shown (VKRenderer::SetFrameShown())
        {
            const int64_t start = NowUs();
            const double step = std::max(ff.LoopUs > 0.0 ? ff.LoopUs : P, ff.StepUs);
            const double ready = (ff.ReadyUs > 0.0 ? ff.ReadyUs : P * 0.75) + drm.CurrentGuardUs() + 500.0;
            const double m = std::max(1500.0, 0.25 * step);
            auto after = [&](int64_t vbl) { return vbl ? drm.NextVblankAfter(vbl + (int64_t)(P * 0.5)) : (int64_t)0; };
            if (show)
            {
                ff.ShownVbl = std::max({ff.NextAim, drm.NextVblankAfter(start + (int64_t)ready), after(ff.ShownVbl)});
                ff.ShownNo = frame;
            }
            const int64_t t1 = start + (int64_t)step, t2 = t1 + (int64_t)step;
            const int64_t aim = std::max(drm.NextVblankAfter(t1 + (int64_t)(ready + m)), after(ff.ShownVbl));
            const double h = std::min(std::max(1000.0, 0.5 * step), 0.3 * P);
            ff.ShowNext = t2 + (int64_t)(ready + m + h) > aim && drm.Outstanding() + (show ? 1 : 0) <= 2;
            ff.NextAim = ff.ShowNext ? aim : 0;
        }

        // (a moment off its core when it ran long without one, after every wait
        // of the frame so far: one of them may have given the core up already;
        // FastForwardSched.h)
        ffSched.Breathe();
        applyInput();

        pending.Timing = MelonNano::FlipResult {};
        pending.Timing.FrameStartUs = NowUs();
        pending.Timing.FrameNo = frame;
        pending.Slot = slot;
        pending.Armed = show;
        ff.PrevStart = pending.Timing.FrameStartUs;
        if (pauseArmed)
        {
            // the frame the game stops on is composed (the frozen picture, a
            // shot), and so is the scene of the frame after it
            vk->SetFrameShown(true, true);
            ff.ShowNext = true;
            ff.NextAim = 0;
            if (want.Menu && menuGfx.Ready())
                menuGfx.Show();
            if (menuGfx.Shown() && show)
                present.BeginFrame(*vk, slot);
            else
            {
                vk->SetDirectTarget(nullptr, 0, 0);
                vk->SetOutputFollowsLayer(false);
            }
        }
        else if (show)
        {
            vk->SetFrameShown(true, ff.ShowNext || !ffSkip);
            present.BeginFrame(*vk, slot);
        }
        else
        {
            vk->SetFrameShown(!ffSkip, ff.ShowNext || !ffSkip);
            vk->SetDirectTarget(nullptr, 0, 0);
            vk->SetOutputFollowsLayer(false);
        }
        // (frames are not one per vblank: nothing in the renderer may count on it)
        vk->SetDisplayPeriodUs(0);
        mic.BeforeFrame(*nds, true, ra.HardcoreGates());
        melonDS::Vulkan::Trace::Event(melonDS::Vulkan::Trace::FrameStart, frame);
        nds->RunFrame();
        melonDS::Vulkan::Trace::Event(melonDS::Vulkan::Trace::RunFrameEnd, frame);
        if (feeder.Running())
            feeder.Post();
        else if (audioOn && ff.Sound)
            audio.Feed(*nds);
        else
        {
            // (the samples of a fast forward are dropped, see FastForwardState)
            static s16 sink[1024 * 2];
            while (nds->SPU.GetOutputSize() > 0 && nds->SPU.ReadOutput(sink, 1024) > 0) {}
        }
        // a frame without a VBlank (none in RunFrame) is handed over here
        if (pending.Armed)
            presentPending();
        // RetroAchievements on every emulated frame, the fast forward's too
        if (ra.Active())
            ra.DoFrame();
        ff.Tick[frame & 1] = vk->GetScheduler().CurrentTick() - 1;
        ff.Frames++;
        ff.WinFrames++;
        ff.WinEmuUs += (double)(NowUs() - pending.Timing.FrameStartUs);
        // (an R2 press made while this frame ran ends the fast forward right here)
        {
            int64_t pressUs = 0;
            if ((input.TakeFastForwardToggles(pressUs) & 1) && !uncapped)
            {
                ff.Want = !ff.Want;
                ff.PressUs = pressUs;
            }
        }
        if (hashLeft > 0)
        {
            hashLeft--;
            PrintStateHash(*nds, hashWhat.c_str(), ++hashDone);
        }
        frame++;
        frameChores();

        // once a second: the overlay's GAME (emulated frames) and BLIT (shown)
        // rates and the stats line
        now = NowUs();
        if (now - ff.WinStart >= 1000000)
        {
            const double secs = (now - ff.WinStart) / 1e6;
            const double game = ff.WinFrames / secs, blit = ff.WinShown / secs;
            const double emu = ff.WinFrames ? ff.WinEmuUs / ff.WinFrames / 1000.0 : 0.0;
            const MelonNano::RaClient::FrameCost raCost = ra.TakeFrameCost();
            total.AddRa(raCost);
            if (opt.Stats)
            {
                printf("ff: %.2f fps (%.0f %%) | shown %.2f fps | emu %.2f ms | loop %.2f ms | ready %.2f ms | cap %d %%", game,
                       game * P / 1e4, blit, emu, ff.LoopUs / 1000.0, ff.ReadyUs / 1000.0, ffLimitNow());
                if (raCost.Frames)
                    printf(" | ra %.1f/%.1f us", raCost.AvgUs, raCost.MaxUs);
                if (audioOn && ff.Sound)
                {
                    const MelonNano::AudioOut::Stats as = audio.TakeStats();
                    printf(" | audio fill %d-%d, %llu underruns, %llu joints, %.0f %% skipped", as.FillMin, as.FillMax,
                           (unsigned long long)as.Underruns, (unsigned long long)as.FfJoints,
                           game > 0 ? 100.0 * as.FfDropped / (secs * audio.SampleRate() * game * P / 1e6) : 0.0);
                }
                printf("\n");
            }
            if (overlay.GetLevel() != MelonNano::PerfOverlay::Off)
            {
                MelonNano::PerfOverlay::Numbers n;
                n.GameFps = game;
                n.BlitFps = blit;
                n.EmuMs = emu;
                overlay.Update(*vk, n);
            }
            ff.WinFrames = ff.WinShown = 0;
            ff.WinEmuUs = 0.0;
            ff.WinStart = now;
        }
        return true;
    };

    // ---- auto frameskip: is a catch-up frame due, and does the wait hold it (see autoSkip) ----
    // (the anchor: a frame number and the vblank the game was on time at with it.
    // It moves on facts only, a flip seen with its frame number, or when a dip is
    // left behind; never on a prediction, which may turn out late)
    auto skipAnchor = [&](int64_t at, int64_t frameNo)
    {
        skipAnchored = true;
        skipAnchorUs = at;
        skipAnchorFrame = (int)frameNo;
        skipBehind = 0;
    };
    // How many frames the game is behind the vblanks: from the facts (the last flip
    // seen against the anchor, less the catch-up frames run since that flip) and
    // from the newest frame's flip as the flip thread expects it (a fence that
    // landed late tells of a lost vblank before the flip does). 0: on time, not
    // known yet (the start of a run, the newest frame not at the flip thread), or
    // a dip the limits leave behind (kSkipMaxDeficit, kSkipLostMax, a second)
    // newest: when the flip thread has the newest frame, its expected flip alone
    // (the frame in front of a catch-up frame, started early, may take a vblank
    // earlier than it aimed at and pay the dip back itself: then a catch-up frame
    // puts the game a frame ahead and costs a repeat of its own, as it did twice
    // in the Pokemon walk's first seconds)
    auto skipDeficit = [&](bool newest) -> int
    {
        const double P = drm.PeriodUs();
        if (P <= 0.0 || !drm.LastVblankUs())
            return 0;
        // the start of a run and the first frames behind the menu, a slot, sleep or a
        // fast forward: nothing from before them is owed
        if (!lastFrameStartUs || presented < 120 || !lastFlip || skipFlipFrame < 0)
        {
            skipAnchored = false;
            return 0;
        }
        if (!skipAnchored)
        {
            skipAnchor(lastFlip, skipFlipFrame);
            return 0;
        }
        int dFact = 0;
        if (skipFlipFrame > skipAnchorFrame)
        {
            dFact = (int)llround((double)(lastFlip - skipAnchorUs) / P) - (int)(skipFlipFrame - skipAnchorFrame);
            if (dFact <= 0)
            {
                skipAnchor(lastFlip, skipFlipFrame);
                dFact = 0;
            }
        }
        for (int64_t f : skipRecent)
            dFact -= f > skipFlipFrame && f >= skipAnchorFrame ? 1 : 0;
        const int64_t now = NowUs();
        const int64_t inFlight = presentedStarted - presentedReported;
        bool handed = true;
        {
            std::lock_guard<std::mutex> lk(handedMu);
            handed = handedCount >= (uint64_t)presentedStarted;
        }
        int64_t fence = 0, flipAt = 0;
        if (inFlight <= 0)
            flipAt = lastFlip;
        else if (handed)
        {
            // (its fence when the GPU is done with it, else its plan)
            fence = gpuClock.Running() ? gpuClock.DoneUs(lastPresentTick) : 0;
            if (!fence)
                fence = std::max(now, lastPlanFence);
            flipAt = drm.ExpectedQueuedFlipUs(now, fence);
        }
        const int dPred = flipAt ? (int)llround((double)(flipAt - skipAnchorUs) / P) - ((frame - 1) - skipAnchorFrame) : 0;
        const int deficit = newest && flipAt ? dPred : std::max(dFact, dPred);
        if (opt.FrameLog && (deficit > 0 || dFact != dPred))
            printf("as %d: facts %d (flip of %lld %+.2f ms), newest %d (%s, %+.2f ms), in flight %lld, anchor %d\n", frame, dFact,
                   (long long)skipFlipFrame, (lastFlip - now) / 1000.0, dPred, !flipAt ? "not handed" : fence ? "fence" : "flipped",
                   flipAt ? (flipAt - now) / 1000.0 : 0.0, (long long)inFlight, skipAnchorFrame);
        if (deficit <= 0)
        {
            skipBehind = 0;
            return 0;
        }
        // a dip that is no minor one keeps today's behaviour: the game stays behind
        if (lostSum > kSkipLostMax || deficit > kSkipMaxDeficit || ++skipBehind > kSkipWindow)
        {
            skipSustained += lostSum > kSkipLostMax ? 1 : 0;
            skipForgiven++;
            if (opt.FrameLog)
                printf("autoskip %d: left behind, deficit %d, %d lost in 60, behind %d\n", frame, deficit, lostSum, skipBehind);
            if (flipAt)
                skipAnchor(flipAt, frame - 1);
            else
                skipAnchored = false;
            return 0;
        }
        return deficit;
    };
    // (a frame that captured the display lately: the scene of a catch-up frame
    // may be drawn after all, see CaptureLikely() in the renderer)
    auto skipCapturing = [&]() { return frame - skipCaptureFrame < 120; };
    // A catch-up frame whose scene is drawn after all (a display capture) puts
    // one 3D scene more than usual on the GPU: from `from` on (when the frame in
    // front's own part can start) the GPU has that own part, the catch-up frame's
    // scene, the next frame's scene and own part to draw before the next frame's
    // vblank, and the backlog must be gone by the frame after (one scene and own
    // part more, a period later), each with the margin and the safety. A dip that
    // is the CPU's leaves the GPU no idle period to draw the extra scene in: on the
    // Pokemon White 2 title (a scene 11 ms of GPU, a frame's own part 1.7 of 16.7)
    // the backlog took three frames to work off, and two of five catch-up frames
    // that drew their scene were followed by a lost vblank of their own
    auto skipGpuRoom = [&](int64_t from, int64_t nextVbl, double P) -> bool
    {
        if (!gpuClock.Running() || ownPct.Get(0.5, -1.0) < 0.0)
            return true;
        const double post = std::max(postPct.Get(0.90, 0.0), postPct.Recent(0));
        const double own = std::max(ownPct.Get(0.90, P * 0.25), ownPct.Recent(0));
        const double tail = margin + kSkipSafetyUs;
        return (double)from + 2.0 * own + 2.0 * post + tail <= (double)nextVbl &&
               (double)from + 3.0 * own + 3.0 * post + tail <= (double)nextVbl + P;
    };
    // what a catch-up frame costs on the emulation thread: the 90th percentile of the
    // last ones, a shown frame's until four were run
    auto skipCostUs = [&](double P) -> double
    {
        if (skipCostCount >= 4)
            return std::max(skipCostPct.Get(0.90, P), skipCostPct.Recent(0));
        return std::max(runPct.Get(0.90, P), runPct.Recent(0));
    };
    // one catch-up frame: emulated in full, not shown; it reads no input (the
    // keys and the touch stay those of the frame before). scene: the frame in
    // front of it drew its 3D scene after all (a capture was likely)
    auto catchUpFrame = [&](bool scene)
    {
        const int64_t t0 = NowUs();
        // (counted for a Netplay session's log line: a frame of the game its count does not see)
        MelonNano::Netplay::NoteCatchUp();
        skipScene = scene;
        skipScenesDrawn += scene ? 1 : 0;
        pending.Armed = false;
        vk->SetFrameShown(false, true);
        vk->SetDirectTarget(nullptr, 0, 0);
        vk->SetOutputFollowsLayer(false);
        // (not one frame per vblank: the 3D renderer's rules must not count on it)
        vk->SetDisplayPeriodUs(0);
        melonDS::Vulkan::Trace::Event(melonDS::Vulkan::Trace::FrameStart, frame);
        nds->RunFrame();
        melonDS::Vulkan::Trace::Event(melonDS::Vulkan::Trace::RunFrameEnd, frame);
        vk->SetFrameShown(true, true);
        // (its sound goes out with the next frame's, in one feed: the output
        // then finds the queue where the clock says it should be. Fed on its
        // own, right behind the late frame's, the queue would look a frame too
        // full and be shortened, and the next feed a frame short and lengthened.
        // The SPU's queues hold both frames: 2048 output frames, 1600 used)
        win.Frames++;
        total.Frames++;
        win.CatchUps++;
        total.CatchUps++;
        // RetroAchievements on every emulated frame, the catch-up frames too
        if (ra.Active())
            ra.DoFrame();
        // (its cost, the state hash of the tests left out)
        const double runUs = (double)(NowUs() - t0);
        skipCostPct.Add(runUs);
        skipCostCount++;
        skipCost.Add(runUs / 1000.0);
        if (hashLeft > 0)
        {
            hashLeft--;
            PrintStateHash(*nds, hashWhat.c_str(), ++hashDone);
        }
        // (what it queued for the GPU belongs to the frame after it, as a hand over's)
        scenesAtHandOver = vk->ScenesSubmitted();
        wholeAtHandOver = vk->WholeScenesSubmitted();
        capturesAtHandOver = vk->CapturesSubmitted();
        skipLastFrame = frame;
        skipRecent[skipRecentPos++ % 8] = frame;
        frame++;
        frameChores();
        if (opt.FrameLog)
            printf("catchup %d: %.2f ms%s\n", frame - 1, runUs / 1000.0, scene ? ", its scene drawn (capture)" : "");
    };

    // A two-player session over the network, between DS A's frames (DualDs.h): the session's
    // steps (the other console's stops answered, a resync), then whether DS A's frame runs (0),
    // the loop waits a moment and asks again (1), or the run ends (2). While the session stands
    // the picture of the last frame stays; after a second the menu opens on the Netplay page by
    // itself and says why (the other player's menu, the other console quiet, both put back in
    // step). The menu needs that last frame composed as its frozen picture (LastBeforeHold): a
    // stand nobody announced gets it from one frame run without the other console's input,
    // after which the two are out of step until the host's state puts them back (a resync).
    auto dualStep = [&]() -> int
    {
        using Hold = MelonNano::DualDs::Hold;
        MelonNano::DualDs::Service();
        if (MelonNano::DualDs::Holding() == Hold::Ended)
        {
            if (!MelonNano::DualNet::FromMenu())
                return 2;
            const std::string why = MelonNano::DualNet::PeerLeft() ? "The other console left." : "The link to the session was lost.";
            fprintf(stderr, "dualnet: %s The game goes on alone.\n", why.c_str());
            endTwoPlayer(why);
            return 2;
        }
        if (abTestS > 0 && NowUs() >= abNextUs) [[unlikely]]
        {
            if (abNextUs)
                abNew = !abNew;
            abNextUs = NowUs() + (int64_t)abTestS * 1000000;
            if (abNew)
            {
                kSkipLostMax = 60;
                kSkipPerSec = 12;
                kSkipGap = 2;
                kSkipMaxDeficit = 3;
                MelonNano::DualDs::SetBehind(8);
            }
            else
            {
                kSkipLostMax = abSingle[0];
                kSkipPerSec = abSingle[1];
                kSkipGap = abSingle[2];
                kSkipMaxDeficit = abSingle[3];
                MelonNano::DualDs::SetBehind(3);
            }
            fprintf(stderr, "abtest: %s from frame %d\n", abNew ? "new" : "old", frame);
        }
        if (MelonNano::DualDs::MayRunFrame())
        {
            // (a stand that did not come after all: the frames go to the panels again. Not the
            // frame run without the other console, which is about to become the frozen picture)
            if (!dualBroke)
            {
                if (dualFrozen && !dualMenuAsked && menuGfx.Shown())
                    menuGfx.Hide();
                dualFrozen = false;
                dualHoldShown = false;
            }
            return 0;
        }
        // (the menu's key while the session stands: the player's own stop from here)
        {
            MelonNano::InputSample in = input.Sample();
            if (in.Hook)
                takeHooks(false);
            // (a picture asked for meanwhile: the frame on the panels)
            if (want.Shot)
            {
                shot(want.ShotPrefix);
                want.Shot = false;
            }
            if ((in.MenuToggle && menuGfx.Ready()) || want.Menu)
            {
                if (!dualMenuAsked)
                    MelonNano::DualDs::AskStop(true);
                dualMenuAsked = true;
                dualMenuHook = dualMenuHook || want.MenuHook;
                want.Menu = want.MenuHook = false;
            }
        }
        const int64_t held = MelonNano::DualDs::HeldUs();
        if (dualMenuAsked || (!dualHoldShown && (held > 1000000 || MelonNano::DualDs::Broken() || (dualBroke && dualFrozen))))
        {
            if (dualFrozen && menuGfx.Shown())
            {
                want.Menu = true;
                want.MenuHook = dualMenuHook;
                dualAutoMenu = !dualMenuAsked;
                dualHoldShown = true;
                fprintf(stderr, "dualnet: the session stands (%s), the menu opens%s\n",
                        MelonNano::DualDs::Holding() == Hold::PeerMenu ? "the other player's menu"
                        : MelonNano::DualDs::Holding() == Hold::Resync ? "a resync" : MelonNano::DualDs::Holding() == Hold::OwnStop ? "this player's menu" : "waiting for the other console",
                        dualAutoMenu ? " by itself" : "");
                const bool keep = runPause();
                if (dualMenuAsked)
                    MelonNano::DualDs::EndStop();
                dualMenuAsked = dualMenuHook = dualAutoMenu = dualFrozen = dualBroke = false;
                return keep ? 1 : 2;
            }
            // (no frozen picture: the stand came unannounced, or this player's stop was not
            // answered; a moment's grace for an answer on its way)
            if ((held > (dualMenuAsked ? 300000 : 1000000) || MelonNano::DualDs::Broken()) && !dualBroke)
            {
                MelonNano::DualDs::BreakStep();
                dualBroke = true;
            }
        }
        usleep(2000);
        return 1;
    };

    while (!StopRequested)
    {
        if (opt.Frames && frame >= opt.Frames)
            break;
        if (traceFrom > 0 && !melonDS::Vulkan::Trace::On && melonDS::Vulkan::Trace::Enabled && NowUs() - tStart >= (int64_t)(traceFrom * 1e6))
            melonDS::Vulkan::Trace::On = true;
        if (opt.Seconds > 0 && NowUs() - tStart >= (int64_t)(opt.Seconds * 1e6))
            break;

        collect();
        stateSaver.TakeRequested(*nds);
        // (rc_client asked for the game to start over: hardcore came on)
        if (ra.Active() && ra.TakeRestart()) [[unlikely]]
            restartGame();
        // (the scanout images a layout change replaced, once the panels show a new one)
        if (present.HasRetired()) [[unlikely]]
            present.ReleaseRetired();
        if ((power.Pending() || drm.CommitErrors() != commitErrorsSeen) && power.On()) [[unlikely]]
        {
            const int d = displayCheck();
            if (d == 1 || d == 2)
                want.Sleep = d;
            else if (d == 3)
                want.Relight = true;
            else if (d == 4)
            {
                want.Exit = true;
                want.ExitWhy = "the power key held";
            }
            pauseArmed = pauseArmed || d != 0;
        }
        if (pauseArmed)
        {
            // the frame the game stops on has run: the pause (see above)
            pauseArmed = false;
            const bool ownMenu = want.Menu && dualNetOn;
            if (!runPause())
                break;
            // (a two-player session: this player's stop ends with the menu)
            if (ownMenu || dualMenuAsked)
            {
                MelonNano::DualDs::EndStop();
                dualMenuAsked = dualMenuHook = dualAutoMenu = dualFrozen = false;
            }
            // (the host of a session from the Netplay page back in its game: when the session is
            // one for a two-player session by inputs, it starts now, DualStart.h)
            if (!dualOn && MelonNano::Netplay::IsHost() && MelonNano::Netplay::GetState() == MelonNano::Netplay::State::Playing &&
                MelonNano::DualStart::StartIfReady())
            {
                exitSave("a two-player session starts");
                break;
            }
            // (a session joined from the page whose host started it while the menu was open)
            if (MelonNano::DualStart::RelaunchArmed())
                break;
            continue;
        }
        if (dualNetOn) [[unlikely]]
        {
            const int d = dualStep();
            if (d == 2)
                break;
            if (d == 1)
                continue;
        }
        // (R2 or the hook asked for it: the fast forward starts or ends here, see FastForwardState)
        if (ff.Want != ff.On) [[unlikely]]
        {
            if (ff.Want)
                ffEnter();
            else
                ffExit();
        }
        if (ff.On) [[unlikely]]
        {
            if (!ffFrame())
                break;
            continue;
        }
        // (the catch-up frame planned with the frame before, see autoSkip; before
        // the slot wait, which it may take the place of: it needs no scanout image)
        int64_t catchUpUs = 0;
        bool skipPreNow = false;            // this frame goes in front of a catch-up frame (decided in the plan)
        if (skipPreFrame >= 0) [[unlikely]]
        {
            const int64_t pre = skipPreFrame;
            skipPreFrame = -1;
            // (did the frame in front pass the scene over, as asked, or draw it for a capture)
            const bool scene = vk->GetSkipCounts().Scenes == skipPreScenes;
            bool go = pre == frame - 1 && lastFrameStartUs && !menuTest.On() && !(opt.Frames && frame + 1 >= opt.Frames);
            const char* why = go ? "" : "the run paused or ended";
            // (a two-player session: not the frame before a stand, not one the session holds)
            if (go && dualNetOn && (!MelonNano::DualDs::MayRunFrame() || MelonNano::DualDs::LastBeforeHold()))
            {
                go = false;
                why = "the two-player session stands";
            }
            if (go && autoSkipForce <= 0)
            {
                const double P = drm.PeriodUs();
                // (the frame in front at the flip thread first: where it flips is then known)
                {
                    std::unique_lock<std::mutex> lk(handedMu);
                    handedCv.wait_for(lk, std::chrono::milliseconds(8), [&] { return handedCount >= (uint64_t)presentedStarted; });
                }
                // (the frame in front's fence, or its plan; the scene drawn for this frame behind it)
                int64_t from = gpuClock.Running() ? gpuClock.DoneUs(lastPresentTick) : 0;
                if (!from)
                    from = std::max(NowUs(), lastPlanFence);
                const double own = std::max(ownPct.Get(0.90, P * 0.25), ownPct.Recent(0));
                if (skipDeficit(true) <= 0)
                {
                    go = false;
                    why = "the game is on time again";
                    skipCancelOnTime++;
                }
                else if (scene && !skipGpuRoom(std::max(from, NowUs()) - (int64_t)own, skipPreNextVbl, P))
                {
                    go = false;
                    why = "its scene was drawn (a capture) and the GPU has no room for it";
                    skipCancelGpu++;
                }
                else if ((double)NowUs() + skipCostUs(P) > (double)skipPreNextStart)
                {
                    go = false;
                    why = "the frame in front ran long";
                    skipCancelLate++;
                }
            }
            else if (!go)
                skipCancelOther++;
            if (go)
            {
                const int64_t c0 = NowUs();
                if (dualNetOn)
                    MelonNano::DualDs::FrameStarting();
                catchUpFrame(scene);
                catchUpUs = NowUs() - c0;
            }
            else
            {
                // (shown after all: a scene passed over is drawn at its line 0, as it would be)
                vk->SetFrameShown(true, true);
                if (opt.FrameLog)
                    printf("autoskip %d: catch-up not run, %s\n", frame, why);
            }
        }
        // (a two-player session: the catch-up frame may have been the last one before a stand)
        if (dualNetOn && catchUpUs && !MelonNano::DualDs::MayRunFrame()) [[unlikely]]
            continue;
        const int64_t tLoop0 = NowUs();     // --frame-log timing of the loop
        int64_t tSlot = 0, tSleep = 0;
        int64_t flipWaitUs = 0;             // of the slot wait: waiting for frames ahead to flip

        // a free scanout image (not on screen, not queued)
        int slot = -1;
        bool show = true;
        if (uncapped)
        {
            // shown only when no frame is on its way to the panels (handed over
            // and not flipped yet): the newest frame wins, nothing waits here.
            // The GPU may still be on the frame two back: wait for it, so the
            // emulation never runs further ahead of the GPU than that
            if (presentedStarted == presentedReported)
                for (int i = 0; i < nslots; i++)
                    if (!slotBusy[i]) { slot = i; break; }
            show = slot >= 0;
            const uint64_t back = uncappedTick[frame & 1];
            if (back && !vk->GetScheduler().IsDone(back))
            {
                const int64_t w0 = NowUs();
                vk->GetScheduler().Wait(back);
                const double waited = (NowUs() - w0) / 1000.0;
                win.GpuWait.Add(waited);
                total.GpuWait.Add(waited);
            }
            else
            {
                win.GpuWait.Add(0);
                total.GpuWait.Add(0);
            }
        }
        else
        {
            for (;;)
            {
                for (int i = 0; i < nslots; i++)
                    if (!slotBusy[i]) { slot = i; break; }
                if (slot >= 0 || StopRequested)
                    break;
                // a frame the worker did not hand to the flip thread yet is not outstanding there
                present.WaitQueued(*vk);
                const int out = drm.Outstanding();
                const int64_t w0 = NowUs();
                const bool ok = drm.WaitOutstanding(std::max(0, out - 1));
                flipWaitUs += NowUs() - w0;
                if (!ok)
                    break;
                collect();
            }
            if (slot < 0)
                break;
        }
        // never more than the one frame ahead of this one between hand over and flip:
        // a frame starts only when the frame before the previous one is on screen,
        // so the work never turns into a queue of frames waiting for vblanks
        if (pacer && !opt.FreeRun && !uncapped)
        {
            // (the frame handed over last must have reached the flip thread before
            // the frames outstanding there are counted)
            if (handWait && lastTightZone)
            {
                std::unique_lock<std::mutex> lk(handedMu);
                handedCv.wait(lk, [&] { return handedCount >= (uint64_t)presentedStarted; });
            }
            else
                present.WaitQueued(*vk);
            if (drm.Outstanding() > 1)
            {
                const int64_t w0 = NowUs();
                const bool ok = drm.WaitOutstanding(1);
                flipWaitUs += NowUs() - w0;
                if (!ok)
                    break;
            }
            collect();
        }
        tSlot = NowUs();

        // the menu check holds the game: the frame shows the frozen picture
        // with the drawer, nothing is emulated
        if (menuTest.Holding())
        {
            if (!menuTest.Frame(*vk, tSlot))
                break;
            pending.Timing = MelonNano::FlipResult {};
            pending.Timing.FrameStartUs = NowUs();
            pending.Timing.FrameNo = frame;
            pending.Slot = slot;
            pending.Armed = true;
            presentPending();
            continue;
        }

        // late start: aim at the first vblank this frame can make given the
        // recent work, one frame per vblank, and start just in time for it
        int64_t target = 0, planFence = 0;
        bool reachFrame = false, lastChanceFrame = false;
        int64_t dbgCpu = 0, dbgTail = 0, dbgReady = 0, dbgPost = 0, dbgOwn = 0, dbgPlay = 0, dbgLate = 0, dbgTight = -1;
        int64_t wokeFenceUs = 0;
        struct { int64_t Target, Start, Fence; bool Reach; int64_t DbgPlay, DbgLate; bool DbgBehind, Light; } keptPlan {};
        bool lightFrame = false;        // the light floor moved this frame's start (see lightSpare)
        bool readyPlanned = false;      // the plan waits for a predicted end of the GPU's queue ahead
        bool dbgFloor = false, dbgBehind = false;
        uint64_t preTick = vk->GetScheduler().CurrentTick() - 1;
        // the kinds of GPU work handed over since the last frame's hand over
        // (no emulation runs between here and the frame start)
        const int frameKind = (vk->ScenesSubmitted() != scenesAtHandOver ? 1 : 0)
                            | (vk->CapturesSubmitted() != capturesAtHandOver ? 2 : 0)
                            | (wholeKind && vk->WholeScenesSubmitted() != wholeAtHandOver ? 4 : 0);
        wholeFrames += frameKind & 4 ? 1 : 0;
        if (frameKind & 2)
            skipCaptureFrame = frame;       // (see skipCapturing)
        if (frameKind & 4)
        {
            // (a run begins after three frames without one, or when the scene
            // before this one was drawn in part: a walk that turns round stands for
            // a few frames, and the history of kinds is as broken as at the first step)
            if (wholeGap >= kWholeGap || !wholeLast)
            {
                wholeRun = 0;
                wholeStarts++;
            }
            wholeGap = 0;
        }
        else if (wholeGap < kWholeGap)
            wholeGap++;
        if (frameKind & 1)
            wholeLast = (frameKind & 4) != 0;
        // (not in the first two seconds of a run: the frames behind a state load
        // are no start of a walk, and the pacer is still finding the scene's level;
        // Sonic's bonus course lost 4 to 11 vblanks in its first 15 s instead of 2 to 5)
        if (presented < kWholeQuiet)
            wholeRun = kWholeBridge;
        wholeBridge = (frameKind & 4) && wholeRun < kWholeBridge;
        if (wholeRun < kWholeBridge)
            wholeRun++;
        wholeBridged += wholeBridge ? 1 : 0;
        wholeSeeded += (frameKind & 4) && postKindPct[frameKind].Fresh(presented) < kPostKindMin ? 1 : 0;
        kindHist[kindHistCount++ % kKindHist] = frameKind;
        kindsMixed = false;
        if (postKind && kindHistCount >= kKindHist)
            for (int j = 1; j < kKindHist && !kindsMixed; j++)
                kindsMixed = kindHist[j] != kindHist[0];
        // the kinds do not tell the frames apart: classes from a repeat in the
        // post series, when there is one (the tables then hold the classes'
        // samples; they start over when the classes change or end)
        planFrameNo = frame;
        int planKind = frameKind;
        {
            RepeatClasses found;
            if (repeatKinds && !kindsMixed && kindHistCount >= kKindHist && !uncapped)
                found = repeatDetect(repeat.Per != 0);
            if (!(found == repeat))
            {
                repeat = found;
                for (FramePercentile& t : postKindPct)
                    t.Clear();
                std::fill(std::begin(lateDelay), std::end(lateDelay), 0.0);
                lateClass = -1;
                if (repeat.Per)
                    for (const PostSample& ps : postRing)
                        if (!scaleGpu || ps.Scale == gpuScale)     // (only the samples of the scale drawn now, see scaleGpu)
                            postKindPct[repeat.Rank[ps.FrameNo % repeat.Per]].Add(ps.Presented, ps.Post);
            }
            if (repeat.Per)
            {
                planKind = repeat.Rank[planFrameNo % repeat.Per];
                kindsMixed = true;
                repeatFrames++;
            }
        }
        // late start: what the frame run last waited for
        if (lateStart && lateClass >= 0 && gpuClock.Running())
        {
            double wait = 0.0;
            const int64_t readyAt = gpuClock.DoneUs(latePreTick);
            if (readyAt && lastFrameStartUs && handedStartUs.load(std::memory_order_acquire) == lastFrameStartUs)
            {
                const int64_t submitAt = lastFrameStartUs + handedCpuUs.load(std::memory_order_relaxed);
                wait = std::min((double)std::max<int64_t>(0, readyAt - submitAt), (double)lateBlockedUs);
            }
            double& d = lateDelay[lateClass];
            d += 0.5 * (wait - 1500.0);
            if (wait < 750.0)
                d -= 1000.0;
            d = std::clamp(d, 0.0, drm.PeriodUs());
        }
        lateClass = -1;
        if (!kindsMixed)
            std::fill(std::begin(lateDelay), std::end(lateDelay), 0.0);     // the classes ended
        if (uncapped)
        {
            // no plan, no sleep
        }
        else if (pacer && !opt.FreeRun && drm.LastVblankUs())
        // (planned a second time when the fence of the frame in flight lands during the sleep: fenceWake)
        for (int pass = 0, again = 1; again; pass++)
        {
            again = 0;
            readyPlanned = false;
            lightFrame = false;
            reachFrame = lastChanceFrame = false;
            dbgPlay = dbgLate = 0;
            dbgBehind = false;
            // Aim at the first vblank this frame can make (the fence model above, from
            // the 90th percentiles of the last 120 frames, so rare stalls do not count,
            // or the level of the last frames when the scene just got heavier; plus
            // the learnt margin) and start just in time for it.
            const double P = drm.PeriodUs();
            const int64_t now = NowUs();
            if (lastFrameStartUs && pass == 0)
            {
                // (a catch-up frame run since is no part of the loop, see autoSkip)
                loopPct.Add((double)(now - lastFrameStartUs - (tSlot - tLoop0) - catchUpUs));
                // (for the tight scenes: all of it but the waits for frames ahead to flip)
                loopRecent[loopRecentCount++ % kLoopRecent] = (double)(now - lastFrameStartUs - flipWaitUs - catchUpUs);
                // (see concede)
                {
                    const bool down = input.AnyDown();
                    if (down && concIdle >= 90 && opt.FrameLog)
                        printf("press %d: after %d frames with nothing down\n", frame, concIdle);
                    concIdle = down ? 0 : std::min(concIdle + 1, 100000);
                    const uint16_t ba = nds->GPU.MasterBrightnessA, bb = nds->GPU.MasterBrightnessB;
                    const bool changed = concBrightKnown && (ba != concBA || bb != concBB);
                    concBA = ba;
                    concBB = bb;
                    concBrightKnown = true;
                    concBrightAge = changed ? 0 : std::min(concBrightAge + 1, 1000);
                    // (both screens faded out all the way, to black or to white: the
                    // stretch goes on, however long the registers then stand still)
                    const auto fadedOut = [](uint16_t v) { return ((v >> 14) == 1 || (v >> 14) == 2) && (v & 0x1F) >= 16; };
                    const bool fading = concBrightAge < 30 || (concBlank && fadedOut(ba) && fadedOut(bb));
                    concBrightRun = fading ? std::min(concBrightRun + 1, 100000) : 0;
                    const uint32_t mv = vk->MovingScenesSeen();
                    concMovBits = (concMovBits << 1) | (mv != concMovSeen ? 1u : 0u);
                    concMovSeen = mv;
                    // (a press out of nothing held inside the stretch is somebody
                    // playing through it, a level that fades to white and back
                    // while it runs: from there on only the 90 frames without
                    // input count. A direction held since before the fade is the
                    // way into a battle. The registers do not tell the two apart)
                    if (!fading)
                        concPressed = false;
                    else if (concEdge && down && !concWasDown)
                        concPressed = true;
                    concWasDown = down;
                    const bool fadeNow = (concede & 1) && fading && ((concBrightRun <= 240 && !concPressed) || concIdle >= 90);
                    const bool camNow = (concede & 2) && concIdle >= 300 && __builtin_popcount(concMovBits) >= 8;
                    concedeFrame = frame > 60 && (fadeNow || camNow);
                    concClass = !concedeFrame ? '-' : fadeNow ? 'f' : 'c';
                    concDone = '-';
                    concFade += concedeFrame && fadeNow ? 1 : 0;
                    concCam += concedeFrame && !fadeNow ? 1 : 0;
                }
                // a scene cut (see stepPace)
                stepFrame = false;
                if (stepPace && tightPace && loopRecentCount >= kLoopRecent / 2)
                {
                    int n = std::min(loopRecentCount, kLoopRecent);
                    double sum = 0.0;
                    for (int i = 0; i < n; i++)
                        sum += loopRecent[i];
                    const double newest = loopRecent[(loopRecentCount - 1) % kLoopRecent];
                    const double before = loopRecent[(loopRecentCount - 2) % kLoopRecent];
                    if (std::min(newest, before) > (sum - newest - before) / (n - 2) + kStepUs)
                    {
                        n = kLoopRecent / 2;
                        for (int i = 0; i < n; i++)
                            loopRecent[i] = (newest + before) / 2.0;
                        loopRecentCount = n;
                        leadRecentCount = 0;
                        stepResets++;
                    }
                    else if (newest > (sum - newest) / (n - 1) + kStepUs)
                        stepHold = 2;
                    if (stepHold > 0)
                    {
                        stepHold--;
                        stepFrame = true;
                    }
                }
            }
            // when the GPU was done with the frame in flight (0: it is not); the
            // second plan knows it from its own wait
            auto lastFenceDone = [&]() -> int64_t
            {
                const int64_t done = gpuClock.DoneUs(lastPresentTick);
                return done || pass == 0 ? done : wokeFenceUs;
            };
            // The latest start of this frame that delays none of the flips the
            // frames after it can make (0 when nothing caps it). Forwards, the best
            // the next H frames can do: each starts as soon as the one before is
            // done (a loop later) and flips at the first vblank its work makes, one
            // flip per vblank. Backwards, frame k must start by its flip minus its
            // work, so this frame by that minus k loops. When the loop fits a
            // period with room to spare this is the just in time start; when it is
            // about a period or longer it is close to now, so the CPU never idles
            // at the cost of a later flip. (Playing the frames ahead with just in
            // time starts of their own predicted the very drops their sleeps cause.)
            // aheadPost (post by kind only): the post of each frame ahead; its GPU
            // work then also chains: frame i's fence comes no sooner than this
            // frame's fence plus the post and own of the frames up to i, so this
            // frame starts by frame i's flip minus all of that (readyAt: when
            // the GPU gets to this frame's own work at the earliest)
            int64_t aheadPost[kChainFrames + 1] {};
            int64_t chainReadyAt = 0;
            bool aheadKnown = false;
            auto chainCap = [&](int64_t tgt, int64_t start0, int64_t gpuPart, int64_t cpuPart) -> int64_t
            {
                if (!chain || loopPct.Get(0.5, -1.0) < 0.0)
                    return 0;
                const int64_t loop = (int64_t)std::min(std::max(loopPct.Get(chainPct, 0.0), loopPct.Recent(0)), P * 2.0);
                const int64_t k = (int64_t)margin + gpuPart + cpuPart;
                const int64_t fence0 = std::max(now + cpuPart, chainReadyAt) + gpuPart;
                int64_t t = tgt, cap = start0, gpuSum = 0;
                for (int i = 1; i <= kChainFrames; i++)
                {
                    int64_t earliest = now + i * loop + k;
                    if (aheadKnown)
                    {
                        gpuSum += aheadPost[i] + gpuPart;
                        earliest = std::max(earliest, fence0 + gpuSum + (int64_t)margin);
                    }
                    t = drm.NextVblankAfter(std::max(earliest, t + (int64_t)(P * 0.5)));
                    cap = std::min(cap, t - k - i * loop);
                    if (aheadKnown)
                        cap = std::min(cap, t - (int64_t)margin - gpuSum - gpuPart - cpuPart);
                }
                return cap;
            };
            dbgCap = 0;
            // the frame handed over last, when the worker submitted it already
            // (it has: the hand over was waited for above)
            double cpuNow = 0.0;
            if (freshCpu && lastFrameStartUs && handedStartUs.load(std::memory_order_acquire) == lastFrameStartUs)
                cpuNow = (double)handedCpuUs.load(std::memory_order_relaxed);
            const int64_t cpu = (int64_t)std::clamp(std::max({cpuPct.Get(0.90, P * 0.5), cpuPct.Recent(0), cpuNow}), 500.0, P * 3.0);
            const int64_t tail = (int64_t)std::clamp(std::max(tailPct.Get(0.90, P * 0.25), tailPct.Recent(0)), 500.0, P * 3.0);
            margin = std::max(margin, marginMin());
            // (see slackFloorUs; the raise already in the measured figures is taken off them)
            double slackMore = 0.0;
            {
                const double slackMed = slackPct.Get(0.5, -1.0), inflMed = inflPct.Get(0.5, 0.0);
                const bool was = slackEngaged;
                const double base = was ? slackFloorUs : 0.0;
                slackEngaged = slackFloorUs > 0.0 && !uncapped && slackMed >= 0.0 && slackMed - base < (was ? 4500.0 : 3000.0) && slackPost > P * 0.4;
                if (slackEngaged)
                    slackMore = std::clamp(15000.0 - (inflMed - base), 0.0, slackFloorUs);
                if (pass == 0)
                {
                    slackPlans++;
                    slackFrames += slackMore > 0.0 ? 1 : 0;
                }
            }
            // (behind a catch-up frame: kSkipLeadUs more, see there)
            const int64_t m = (int64_t)(margin + slackMore + (catchUpUs ? kSkipLeadUs : 0.0));
            // after the vblank the frame in flight is expected to flip at (flipFloor
            // above; the vblank aimed at for it with MELONDS_NANO_FLOOR=0), and after
            // the last flip that landed (a frame that missed its vblank moved the ones
            // behind it on: the frames still in flight land a period apart at least
            // after the last flip seen)
            const int64_t inFlight = presentedStarted - presentedReported;
            int64_t floorBase = lastTarget;
            if (flipFloor)
            {
                int64_t inFlightFence = lastPlanFence;
                if (gpuClock.Running())
                    if (const int64_t done = lastFenceDone())
                        inFlightFence = done;
                floorBase = inFlight > 0 ? drm.ExpectedQueuedFlipUs(now, inFlightFence) : 0;
            }
            const int64_t floorT = std::max(floorBase, lastFlip ? lastFlip + inFlight * (int64_t)P : 0) + (int64_t)(P * 0.5);
            int64_t fence, start, capGpu = 0;
            int64_t planReady = 0;      // when the plan expects the GPU done with the queue ahead (0: it is)
            preTick = vk->GetScheduler().CurrentTick() - 1;
            gpuClock.Track(preTick);
            if (gpuClock.Running() && ownPct.Get(0.5, -1.0) >= 0.0)
            {
                const int64_t own = (int64_t)std::clamp(std::max(ownPct.Get(0.90, P * 0.25), ownPct.Recent(0)), 500.0, P * 3.0);
                const int64_t post = (int64_t)std::clamp(postFor(planKind, 0.90, true), 0.0, P * 3.0);
                // when the GPU will be done with the work queued ahead of this frame
                int64_t ready = 0;
                if (!gpuClock.IsDone(preTick))
                {
                    int64_t prevFence = lastFenceDone();
                    if (!prevFence)
                        prevFence = std::max(now, lastPlanFence);
                    // (behind a catch-up frame that drew its scene after all two scenes
                    // are queued: that one and the one it drew for this frame, see autoSkip)
                    ready = std::max(now, prevFence + post + (catchUpUs && skipScene ? post : 0));
                }
                if (kindsMixed)
                {
                    double byKind[kPostKinds + 1];
                    for (int kd = 0; kd < kPostKinds; kd++)
                        byKind[kd] = postKindPct[kd].Fresh(presented) >= kPostKindMin ? postKindPct[kd].Get(presented, 0.75, 0.0)
                                   : kd >= 4 && presented >= kWholeQuiet && (wholeSeed > 0.0 || postWorst > 0.0) ? std::max(postPct.Get(0.5, 0.0), wholeSeed > 0.0 ? wholeSeed : postWorst) : -1.0;
                    byKind[kPostKinds] = postPct.Get(0.5, 0.0);
                    for (int i = 1; i <= kChainFrames; i++)
                    {
                        const int kd = kindAhead(i);
                        const double v = kd >= 0 && byKind[kd] >= 0.0 ? byKind[kd] : byKind[kPostKinds];
                        aheadPost[i] = (int64_t)std::clamp(v, 0.0, P * 3.0);
                    }
                    aheadKnown = true;
                    chainReadyAt = ready;
                }
                fence = std::max(now + cpu, ready) + own;
                target = drm.NextVblankAfter(std::max(fence + m, floorT));
                // the latest start that still makes it
                start = target - m - own - cpu;
                // the GPU would wait for this frame: when it cannot do a frame per
                // period anyway (post and own, the GPU time of a frame, above a
                // period), every such wait is lost for the frames after it, so
                // keep the GPU busy; otherwise start just in time
                if (ready && start + cpu > ready && post + own > (int64_t)P)
                    start = ready - cpu;
                if (const int64_t cap = chainCap(target, start, own, cpu); cap && start > cap)
                {
                    dbgCap = start - std::max(now, cap);
                    start = cap;
                }
                dbgPost = post;
                slackPost = (double)post;
                dbgOwn = own;
                capGpu = own;
                readyPlanned = ready != 0;
                planReady = ready;
                // (a start the cap or the busy GPU moved into the past is now:
                // planning the fence from that earlier start had back to back
                // frames land up to a loop's overrun later than planned, and
                // those samples raised the margin for the next 2400 frames.
                // MELONDS_NANO_FENCEFROMNOW=0: from the planned start, as before)
                fence = std::max((fenceFromNow ? std::max(now, start) : start) + cpu, ready) + own;
                dbgReady = ready ? ready - std::max(now, start) : 0;
                // reach: an earlier vblank from the joint sample, only when the GPU
                // keeps up with a frame per period (when it does not, the start
                // above keeps it busy and stays as it is)
                if (reach && jointPct.Get(0.5, -1.0) >= 0.0 && post + own <= (int64_t)(P * 0.9))
                {
                    reachMargin = std::clamp(reachMargin, marginMin(), (double)m);
                    const int64_t joint = (int64_t)std::clamp(std::max(jointPct.Get(0.90, P * 0.5), jointPct.Recent(0)), 500.0, P * 3.0);
                    const int64_t fenceR = std::max(now + joint, (ready ? ready : now) + own);
                    const int64_t rm = (int64_t)reachMargin;
                    const int64_t tR = drm.NextVblankAfter(std::max(fenceR + rm, floorT));
                    const int64_t taken = drm.EarliestQueuedFlipUs(now);
                    if (tR < target - (int64_t)(P * 0.5) && !(taken && tR < taken + (int64_t)(P * 0.5)))
                    {
                        const int64_t sR = std::max(now, std::min(start, tR - rm - (fenceR - now)));
                        fence = std::max(sR + joint, ready ? ready + own : 0);
                        start = sR;
                        target = tR;
                        reachFrame = true;
                    }
                }
                if (pass == 0)
                    lastChanceTokens = std::min(3.0, lastChanceTokens + 1.0 / 60.0);
                // (not behind the first whole scenes of a run: their wait for the GPU
                // is long and spreads by 4 to 6 ms, the median is no bet there; at the
                // start of a walk three such bets in a row were lost, a vblank each)
                if (lastChance && pass == 0 && !reachFrame && lastChanceTokens >= 1.0 && cpuPct.Get(0.5, -1.0) >= 0.0 && !(planKind >= 4 && !repeat.Per && wholeRun < kWholeBridge))
                {
                    const int64_t cpu50 = (int64_t)cpuPct.Get(0.5, 0.0);
                    const int64_t own50 = (int64_t)ownPct.Get(0.5, 0.0);
                    int64_t ready50 = 0;
                    if (!gpuClock.IsDone(preTick))
                    {
                        int64_t prevFence = lastFenceDone();
                        if (!prevFence)
                            prevFence = std::max(now, lastPlanFence);
                        ready50 = std::max(now, prevFence + (int64_t)postFor(planKind, 0.5, false));
                    }
                    const int64_t fenceC = std::max(now + cpu50, ready50) + own50;
                    const int64_t floorC = (int64_t)marginMin();
                    const int64_t tC = drm.NextVblankAfter(std::max(fenceC + floorC, floorT));
                    const int64_t taken = drm.EarliestQueuedFlipUs(now);
                    if (tC < target - (int64_t)(P * 0.5) && !(taken && tC < taken + (int64_t)(P * 0.5)))
                    {
                        start = now;
                        fence = fenceC;
                        target = tC;
                        reachFrame = true;
                        lastChanceFrame = true;
                        lastChanceTokens -= 1.0;
                    }
                }
                // The frames ahead, played forward. With frames of different
                // kinds a frame's sleep is on the path to a later frame's fence
                // in ways the caps above do not see: the light frame's tail is
                // what hands the heavy frame's 3D scene to the GPU, so its just
                // in time start (and the heavy frame's start just in time for the
                // GPU) delays that scene, and each sleep is planned against a
                // vblank the frames behind then lose: Golden Sun's in-game scenes
                // slept before every frame and showed 4 frames per 5 vblanks (2
                // per 3 with one post for all) with the emulation thread idle
                // half the time. This frame and the six behind it are played
                // with the model (start, CPU part, the GPU's queue ahead by the
                // kind of each frame, its own GPU part; the next frame a loop
                // later and not before the frame two back is on screen), once
                // started now. When that keeps up (no vblank without a frame),
                // the start is the latest one that moves none of those flips.
                // When it does not, the scene is behind and a sleep planned
                // against a vblank only gives away what is left: the start is
                // then the latest one that moves none of those FENCES (a frame
                // still waits out the GPU's queue ahead of it, nothing else), so
                // no stable cadence of sleeps and lost vblanks can form while
                // the work fits. The plan's start is only ever moved earlier
                // (never before now), nothing is queued, the input is read right
                // before the frame runs. MELONDS_NANO_PLAYAHEAD=0: as before
                if (playAhead && aheadKnown && !reachFrame && start > now + 100 && loopPct.Get(0.5, -1.0) >= 0.0)
                {
                    const int64_t loop = (int64_t)std::min(std::max(loopPct.Get(chainPct, 0.0), loopPct.Recent(0)), P * 2.0);
                    const int64_t taken = inFlight > 0 ? drm.EarliestQueuedFlipUs(now) : 0;
                    struct Played { int64_t Fence[kChainFrames + 1], Flip[kChainFrames + 1]; };
                    auto play = [&](int64_t st, Played& out)
                    {
                        int64_t fencePrev = 0, flipPrev = 0;
                        for (int i = 0; i <= kChainFrames; i++)
                        {
                            const int64_t rdy = i == 0 ? ready : fencePrev + aheadPost[i];
                            const int64_t f = std::max(st + cpu, rdy) + own;
                            const int64_t t = drm.NextVblankAfter(std::max(f + m, i == 0 ? floorT : flipPrev + (int64_t)(P * 0.5)));
                            out.Fence[i] = f;
                            out.Flip[i] = t;
                            int64_t next = st + loop;
                            if (i >= 1)
                                next = std::max(next, out.Flip[i - 1]);
                            else if (inFlight > 0)
                                next = std::max(next, taken ? taken : now);
                            st = next;
                            fencePrev = f;
                            flipPrev = t;
                        }
                    };
                    Played base;
                    play(now, base);
                    bool behindNow = base.Flip[0] > drm.NextVblankAfter(floorT) + (int64_t)(P * 0.5);
                    for (int i = 1; i <= kChainFrames && !behindNow; i++)
                        behindNow = base.Flip[i] - base.Flip[i - 1] > (int64_t)(P * 1.5);
                    if (!behindNow)
                    {
                        // No vblank lost within these frames, but one repeat of the
                        // kinds adds more to the fences than its vblanks last: the
                        // scene falls behind a little with every repeat, and a sleep
                        // now (right after a lost vblank there is a period of slack)
                        // only brings the next lost vblank closer
                        int per = 3;
                        for (int p = 1; p <= 2; p++)
                        {
                            bool same = true;
                            for (int i = 1; i + p <= kChainFrames && same; i++)
                                same = kindAhead(i) == kindAhead(i + p);
                            if (same)
                            {
                                per = p;
                                break;
                            }
                        }
                        behindNow = base.Fence[kChainFrames] - base.Fence[kChainFrames - per] > (int64_t)(P * per) + 300;
                    }
                    auto keeps = [&](int64_t st) -> bool
                    {
                        Played p;
                        play(st, p);
                        for (int i = 0; i <= kChainFrames; i++)
                            if (behindNow ? p.Fence[i] > base.Fence[i] + 150 : p.Flip[i] > base.Flip[i])
                                return false;
                        return true;
                    };
                    int64_t latest = base.Flip[0] - m - own - cpu;
                    if (behindNow && ready)
                        latest = std::min(latest, std::max(ready - cpu, now));
                    latest = std::min(latest, start);
                    if (latest > now && !keeps(latest))
                    {
                        int64_t lo = now, hi = latest;
                        for (int it = 0; it < 12; it++)
                        {
                            const int64_t mid = lo + (hi - lo) / 2;
                            if (keeps(mid))
                                lo = mid;
                            else
                                hi = mid;
                        }
                        latest = lo;
                    }
                    latest = std::max(latest, now);
                    playBehind += behindNow && pass == 0 ? 1 : 0;
                    dbgBehind = behindNow;
                    if (latest < start - 100)
                    {
                        dbgPlay = start - latest;
                        start = latest;
                        fence = std::max(start + cpu, ready) + own;
                        playMoved += pass == 0 ? 1 : 0;
                    }
                }
            }
            else
            {
                fence = now + cpu + tail;
                target = drm.NextVblankAfter(std::max(fence + m, floorT));
                // the latest start that still makes it
                start = target - m - tail - cpu;
                if (const int64_t cap = chainCap(target, start, tail, cpu); cap && start > cap)
                {
                    dbgCap = start - std::max(now, cap);
                    start = cap;
                }
                fence = std::max(now, start) + cpu + tail;
                capGpu = tail;
            }
            // The CPU cannot do a frame per period anyway (the loop, a frame's
            // start to the next frame's plan without the waits, above a period
            // at the median: Golden Sun's title and intro, 19-22 ms): every
            // sleep is lost for the frames after it, the chain cap above only
            // keeps the next few flips, and the frames behind miss by what the
            // sleeps took. Keep the CPU busy, as the GPU is kept busy when it
            // cannot keep up. MELONDS_NANO_CPUBUSY=0: sleep as planned
            if (cpuBusy && loopPct.Get(0.5, 0.0) > P && start > now)
            {
                start = now;
                cpuBusyFrames += pass == 0 ? 1 : 0;
            }
            if (wholeBridge && start > now)
            {
                start = now;
                if (lastChanceFrame)
                    lastChanceTokens += 1.0;
                reachFrame = lastChanceFrame = false;
            }
            if (stepFrame && start > now)
            {
                start = now;
                stepFrames += pass == 0 ? 1 : 0;
            }
            bool tightFrame = false, tightZone = false;
            int64_t tightD = 0;
            if (tightPace && !stepFrame && pass == 0 && capGpu && gpuClock.Running() && ownPct.Get(0.5, -1.0) >= 0.0 && loopRecentCount >= kLoopRecent / 2)
            {
                const int n = std::min(loopRecentCount, kLoopRecent);
                double mean = 0.0;
                for (int i = 0; i < n; i++)
                    mean += loopRecent[i];
                mean /= n;
                const double lead = leadRecentCount >= kLeadRecent ? *std::min_element(leadRecent, leadRecent + kLeadRecent) : 0.0;
                tightZone = cpu + capGpu + (int64_t)marginMin() > (int64_t)P;
                int64_t& d = tightD;
                spareExtra[frame & 63] = 0.0;
                if (tightZone)
                {
                    if (mean < P && leadRecentCount >= kLeadRecent)
                    {
                        if (gridPace)
                        {
                            // (see gridPace)
                            double pendingExtra = 0.0;
                            for (int64_t f = std::max<int64_t>(leadNewestFrame + 1, frame - 8); f < frame; f++)
                                pendingExtra += spareExtra[f & 63];
                            const double over = lead - pendingExtra - tightReserve;
                            const double adj = (over > 0.0 ? 0.4 : 1.0) * over;
                            if (!gridRef || now - gridRef > (int64_t)(P * 1.5))
                                gridRef = now - (int64_t)P;
                            const int64_t want = gridRef + (int64_t)P + (int64_t)adj;
                            d = std::max<int64_t>(0, want - now);
                            gridRef = std::max(want, now - (int64_t)(P * 0.5));
                            spareExtra[frame & 63] = std::clamp(adj, 0.0, (double)d);
                        }
                        else
                            d = (int64_t)std::max(0.0, (P - mean) + 0.4 * (lead - tightReserve));
                    }
                    tightFrame = true;
                }
                else if (sparePace)
                {
                    // a period late at 60 (see sparePace)
                    if (spareCool > 0)
                        spareCool--;
                    if (!spareOn && !spareCool && lead > 8000.0 && flipsSinceLost >= kLeadRecent)
                    {
                        spareOn = true;
                        spareSane = spareLost = spareSame = 0;
                        spareAhead = 3000.0;
                        spareEntries++;
                    }
                    if (spareOn)
                    {
                        // (what the frames still in flight slept beyond the loop's gain
                        // is not in the measured spare time yet)
                        double pendingExtra = 0.0;
                        for (int64_t f = std::max<int64_t>(leadNewestFrame + 1, frame - 8); f < frame; f++)
                            pendingExtra += spareExtra[f & 63];
                        // (a quarter of the surplus a frame, all of a shortfall at once)
                        // (the reserve holds for the longest frame of the window, see holdWork)
                        double holdMore = 0.0;
                        if (holdWork)
                        {
                            holdMore = std::max(0.0, *std::max_element(holdMax, holdMax + kHoldBuckets) - *std::max_element(leadWork, leadWork + kLeadWork));
                            if (holdMore > 100.0)
                            {
                                holdFrames++;
                                holdUs += holdMore;
                            }
                        }
                        const double over = lead - pendingExtra - spareReserve() - holdMore;
                        // (the first frame behind a stretch started at once takes the
                        // whole surplus: it is a period late because its start was
                        // given away, not because the scene drifted, and it may be
                        // the frame of the press that ended the stretch. Walked back
                        // a quarter a frame, a press in a battle's menu took 23.6 ms
                        // to its flip, then 21.7, 19.4, 17.5, where the menu without
                        // the camera class has 12.5)
                        const bool handBack = concHand && (pass == 0 ? concApply : concPrev) && !concedeFrame;
                        concHanded += handBack && pass == 0 ? 1 : 0;
                        if (mean < P)
                            d = (int64_t)std::max(0.0, (P - mean) + (over > 0.0 && !handBack ? 0.25 : 1.0) * over);
                        // Never earlier than the GPU can take the frame up. Where the queue
                        // ahead keeps the GPU busy until then, the fence follows the fence
                        // before it and not the start: a shortfall answered with an earlier
                        // start changed nothing between commit and flip, so the next frame
                        // started earlier again, until each one sat most of a period in the
                        // queue with its input read (Sonic's bonus course on the slower of two
                        // RG DS units, where the GPU work of a frame is about a period: input
                        // to flip 16 ms walked up to 31 within 15 frames and the measured GPU
                        // time, 21 ms then, kept it there as a tight scene).
                        if (planReady && d < planReady - cpu - kSpareQueued - now)
                        {
                            d = planReady - cpu - kSpareQueued - now;
                            spareHeld++;
                        }
                        spareExtra[frame & 63] = mean < P ? (double)d - (P - mean) : 0.0;
                        // Back to the plan when it would start these frames about where the
                        // pacing does. With frames of different kinds the plan is the better
                        // of the two (it plans each kind, the pacing keeps the tightest of them
                        // at the reserve): there the difference is averaged over the kinds and
                        // 0.7 ms is close enough. With one kind of frame only a plan that has
                        // been within 1 ms for 30 frames in a row takes over: handed back
                        // sooner it drifts a period late again within a few frames, and every
                        // walk back risks a vblank.
                        spareSane++;
                        spareAhead += ((double)(now + d - std::max(start, now)) - spareAhead) / 8.0;
                        spareSame = start >= now + d - 1000 ? spareSame + 1 : 0;
                        spareLost += spareNewLost ? 1 : 0;
                        if ((aheadKnown ? spareSane >= 16 && spareAhead < 700.0 : spareSame >= 30) || spareLost >= 2)
                        {
                            spareOn = false;
                            if (spareLost >= 2)
                                spareCool = 120;
                        }
                    }
                    spareNewLost = false;
                    if (!spareOn)
                        spareExtra[frame & 63] = 0.0;
                    tightFrame = spareOn;
                    spareFrames += spareOn ? 1 : 0;
                }
            }
            // (see tightBoundOn)
            if (tightFrame && tightBoundOn && pass == 0 && capGpu && workPct.Get(0.5, -1.0) >= 0.0)
            {
                const int64_t V = drm.NextVblankAfter(floorT);
                const int64_t latest = V - (int64_t)tightReserve - capGpu - cpu;
                const int64_t earliest = inFlight > 0 ? V - (int64_t)P - (int64_t)workPct.Get(0.10, 0.0) : 0;
                const int64_t was = now + tightD;
                int64_t at = was;
                if (earliest && at < earliest)
                    at = earliest;
                if (latest >= now && at > latest)
                    at = latest;
                if (at != was)
                {
                    (at > was ? tightBoundLate : tightBoundEarly)++;
                    tightD = std::max<int64_t>(0, at - now);
                    spareExtra[frame & 63] = 0.0;
                    if (gridPace && tightZone)
                        gridRef = now + tightD;
                }
            }
            if (tightFrame)
            {
                const int64_t d = tightD;
                if (lastChanceFrame)
                    lastChanceTokens += 1.0;        // not taken after all
                reachFrame = lastChanceFrame = false;
                start = now + d;
                fence = std::max(start + cpu, planReady) + capGpu;
                tightFrames++;
                tightSleeps += d > 300 ? 1 : 0;
                tightSlept[frame & 63] = tightZone && d > 300;      // (the reserve is the tight scenes')
                dbgTight = d;
            }
            // (not in a tight scene, nor for ten seconds behind one of its frames:
            // a scene whose frames go in and out of the tight pacing loses more
            // with some of them started at once than it did before. The first
            // frames of a run are the load, not a scene, and the plan's CPU
            // figure, the slowest of 120 frames, still holds them until frame
            // 180: a battle entered right behind a savestate load was called
            // tight by it, with frames that slept 3 to 10 ms.
            // The answer is given once for a stretch of such frames: with
            // it asked every frame, a cut that turns heavy halfway was started at
            // once for its first frames and paced for the rest, and lost more
            // than either way alone. A stretch that began behind a tight scene
            // is taken up once that scene is ten seconds old, and then kept)
            bool concedeNow = false;
            if (pass == 0)
            {
                // (one tight frame alone is no tight scene, see concTight)
                const bool lone = concTight && tightZone && !concTightPrev;
                concTightPrev = tightZone;
                concLoneTight += lone && frame > concLoadFrames ? 1 : 0;
                const bool tightNow = tightZone && !lone && frame > concLoadFrames;
                concTightAge = tightNow ? 0 : std::min(concTightAge + 1, 100000);
                // (kept only by a fade that has been started at once for two
                // seconds: Golden Sun's title turns tight 19 frames into a fade
                // and is paced from there, as before)
                const bool keeps = concStretchLen >= 120 && (concLatch == 2 || (concLatch == 1 && concClass == 'f'));
                if (!concedeFrame)
                    concStretchOn = false;
                else if (concTightAge >= 600)
                {
                    concStretches += concStretchOn ? 0 : 1;
                    concStretchOn = true;
                }
                else if (!keeps)
                    concStretchOn = false;
                concStretchLen = concStretchOn ? std::min(concStretchLen + 1, 100000) : 0;
                concedeNow = concedeFrame && concStretchOn;
                concKept += concedeNow && concTightAge < 600 ? 1 : 0;
                concPrev = concApply;
                concApply = concedeNow;
                if (concedeFrame)
                    concDone = !concedeNow ? 't' : start > now ? (concTightAge < 600 ? 'k' : 'y') : 'n';
            }
            else
                concedeNow = concApply;
            if (concedeNow && start > now)
            {
                concMoved += pass == 0 && start > now + 300 ? 1 : 0;
                // (the plan's fence moves with the start. Left where the sleep
                // would have put it, every frame started at once came in far
                // ahead of its plan, and how late fences come, which the margin
                // is taken from, was measured as nothing through a whole
                // transition: the battle behind it was planned with half the
                // margin and lost the first long frame)
                if (concFence)
                    fence = capGpu ? std::max(now + cpu, planReady) + capGpu : fence - (start - now);
                start = now;
                if (lastChanceFrame)
                    lastChanceTokens += 1.0;
                reachFrame = lastChanceFrame = false;
                if (tightFrame)
                {
                    tightFrame = false;
                    spareExtra[frame & 63] = 0.0;
                    dbgTight = 0;
                    // (the grid such a frame was placed on is not kept: a stretch
                    // that stays started at once in a tight scene would move it
                    // on by a period and its correction every frame, and the first
                    // paced frame behind the stretch would sleep until it)
                    gridRef = 0;
                }
            }
            if (pass == 0)
            {
                // (the frames right behind a paced stretch still count as paced for the margins)
                if (tightFrame)
                    tightTail = 8;
                else if (tightTail > 0)
                    tightTail--;
                lastTight = tightFrame;
                lastTightZone = tightZone && tightFrame;
            }
            // a light scene (see lightSpare): its model, the guard and lightSpare before the vblank
            if (lightSpare > 0.0 && !tightFrame && !uncapped && target && capGpu && concTightAge >= 600 &&
                (lightIdle <= 0 || concClass != '-' || concIdle >= lightIdle))
            {
                const double need = (double)(fence - std::max(now, start)) + drm.CurrentGuardUs();
                const double lead = std::min(need + lightSpare, kLightCapUs);
                if (need + kLightMinUs <= kLightCapUs && start > target - (int64_t)lead)
                {
                    start = std::max(now, target - (int64_t)lead);
                    fence = std::max(start + cpu, planReady) + capGpu;
                    lightFrames += pass == 0 ? 1 : 0;
                    lightFrame = true;
                }
            }
            // late start, after everything that may have moved the start to now:
            // the delay is a wait this class of frame was measured to sit out
            if (lateStart && aheadKnown && planKind >= 0 && planKind < kPostKinds)
            {
                lateClass = planKind;
                const int64_t d = (int64_t)lateDelay[planKind];
                if (d > 200 && !reachFrame)
                {
                    start = std::max(start, now) + d;
                    fence = std::max(fence, start + cpu + capGpu);
                    dbgLate = d;
                    if (pass == 0)
                    {
                        lateFrames++;
                        lateSum += (double)d;
                    }
                }
            }
            if (pass > 0)
            {
                // a later plan counts only when it aims at an earlier vblank, or
                // starts earlier because the frames behind need it (the same
                // vblank from an earlier start would only be older input)
                if (target < keptPlan.Target - (int64_t)(P * 0.5) || (dbgBehind && start < keptPlan.Start))
                    fenceWakeMoves++;
                else
                {
                    target = keptPlan.Target;
                    start = keptPlan.Start;
                    fence = keptPlan.Fence;
                    reachFrame = keptPlan.Reach;
                    dbgPlay = keptPlan.DbgPlay;
                    dbgLate = keptPlan.DbgLate;
                    dbgBehind = keptPlan.DbgBehind;
                    lightFrame = keptPlan.Light;
                }
            }
            if (fenceWake && pass < 2 && !tightFrame && !lastChanceFrame && start > NowUs() + 500 && gpuClock.Running())
            {
                // first the fence of the frame in flight, then the rest of the
                // queue ahead when the plan waits for it
                uint64_t wakeTick = 0;
                if (inFlight > 0 && !gpuClock.IsDone(lastPresentTick))
                    wakeTick = lastPresentTick;
                else if (readyPlanned && !gpuClock.IsDone(preTick))
                    wakeTick = preTick;
                if (wakeTick && gpuClock.WaitDone(wakeTick, start - 300))
                {
                    wokeFenceUs = NowUs();
                    keptPlan = {target, start, fence, reachFrame, dbgPlay, dbgLate, dbgBehind, lightFrame};
                    fenceWakes++;
                    again = 1;
                    continue;
                }
            }
            // Auto frameskip: this frame goes in front of a catch-up frame (see
            // autoSkip). Its line 215 passes the hidden frame's 3D scene over (drawn
            // after all when a capture is likely), and it starts as early as the two
            // of them need to be done by the next shown frame's start, never more
            // than a period earlier than planned (its input is read that much earlier)
            skipPreNow = false;
            if (autoSkip && !pauseArmed && !menuTest.On() && !(opt.Frames && frame + 2 >= opt.Frames)) [[unlikely]]
            {
                if (autoSkipForce > 0)
                    skipPreNow = presented > 0 && frame % autoSkipForce == autoSkipForce - 2 && frame + 1 - skipLastFrame >= 3;
                else if (const int deficit = skipDeficit(false); deficit > 0)
                {
                    int recent = 0;
                    for (int64_t f : skipRecent)
                        recent += frame + 1 - f < kSkipWindow ? 1 : 0;
                    const int64_t nowS = NowUs();
                    // (the next shown frame: the vblank after this one's, started just in time)
                    const int64_t next = drm.NextVblankAfter(target + (int64_t)(P * 0.5));
                    const int64_t nextStart = next - m - (int64_t)kSkipLeadUs - capGpu - cpu;
                    const double cost = std::max(runPct.Get(0.90, P), runPct.Recent(0)), catchCost = skipCostUs(P);
                    const int64_t latest = nextStart - (int64_t)(kSkipSafetyUs + catchCost + cost);
                    const int64_t planned = std::max(start, nowS);
                    const char* why = nullptr;
                    if (frame + 1 - skipLastFrame < kSkipGap || recent >= kSkipPerSec)
                    {
                        why = "limits";
                        skipRate++;
                    }
                    else if (tightFrame || lastTightZone)
                    {
                        why = "a tight scene";
                        skipTight++;
                    }
                    else if (latest < nowS || planned - latest > (int64_t)P)
                    {
                        why = "no room";
                        skipNoRoom++;
                    }
                    else if (skipCapturing() && !skipGpuRoom(std::max<int64_t>(planReady ? planReady : nowS, std::min(planned, std::max(latest, nowS)) + cpu), next, P))
                    {
                        why = "capturing, no GPU room for one scene more";
                        skipNoGpu++;
                    }
                    else
                    {
                        skipPreNow = true;
                        skipPreNextStart = nextStart;
                        skipPreNextVbl = next;
                        skipPreTarget = target;
                        const int64_t early = latest < planned ? planned - std::max(latest, nowS) : 0;
                        skipEarlyMs.Add(early / 1000.0);
                        if (latest < start)
                        {
                            start = std::max(latest, nowS);
                            fence = std::max(start + cpu, planReady) + capGpu;
                        }
                    }
                    if (opt.FrameLog)
                        printf("autoskip %d: deficit %d, %.2f ms to the next start for %.2f + %.2f, %s\n", frame, deficit, (nextStart - nowS) / 1000.0,
                               cost / 1000.0, catchCost / 1000.0, why ? why : "the next frame is a catch-up");
                }
            }
            if (start > now + 100)
            {
                timespec ts;
                ts.tv_sec = start / 1000000;
                ts.tv_nsec = (start % 1000000) * 1000;
                // (a joined console in a Netplay session starts its frame as soon as its host is
                // past the frame this one finished, if that comes before the planned start: see
                // Netplay.h SleepBesideHost. The vblank aimed at stays; the frame waits for it.)
                bool besideHost = false;
                if (nds->Wifi.InGroupAsClient())
                    besideHost = MelonNano::Netplay::SleepBesideHost(start, nds->Wifi.EmulatedTimeUs());
                else
                    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
                // The frame in flight may have lost the vblank it aimed at while this
                // one slept (its fence landed inside the guard or later): it flips at
                // this frame's vblank then, and this frame could only follow a period
                // later, after starting a period early. Move this frame to the vblank
                // after the one the frame in flight takes and start it that much
                // later: the same flips, a frame later input and one miss instead of two
                if (replan && !lastTight && !besideHost)
                {
                    const int64_t woke = NowUs();
                    const int64_t taken = drm.EarliestQueuedFlipUs(woke);
                    if (taken && target < taken + (int64_t)(P * 0.5))
                    {
                        const int64_t t2 = drm.NextVblankAfter(taken + (int64_t)(P * 0.5));
                        int64_t s2 = start + (t2 - target);
                        if (const int64_t cap = chainCap(t2, s2, capGpu, cpu); cap && s2 > cap)
                            s2 = std::max(start, cap);
                        fence += s2 - start;
                        start = s2;
                        target = t2;
                        replans++;
                        if (start > woke + 100)
                        {
                            ts.tv_sec = start / 1000000;
                            ts.tv_nsec = (start % 1000000) * 1000;
                            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
                        }
                    }
                }
            }
            // (moved a vblank on while it slept: the catch-up behind it no longer fits as planned)
            if (skipPreNow && target != skipPreTarget && autoSkipForce <= 0)
            {
                skipPreNow = false;
                skipCancelLate++;
            }
            melonDS::Vulkan::Trace::Event(melonDS::Vulkan::Trace::Sleep, start, target, fence);
            planFence = fence;
            lastPlanFence = fence;
            dbgCpu = cpu; dbgTail = tail; dbgFloor = floorT > fence + m;
            lastTarget = target;
        }
        else if (!opt.FreeRun && drm.LastVblankUs())
        {
            const double P = drm.PeriodUs();
            const int64_t work = (int64_t)std::clamp(workMax.Get(P * 0.75) + 500.0, 2000.0, P * 4.0);
            const int64_t now = NowUs();
            target = drm.NextVblankAfter(now + work + opt.LeadUs);
            if (lastTarget && target <= lastTarget + (int64_t)(P * 0.5))
                target = drm.NextVblankAfter(lastTarget + (int64_t)(P * 0.5));
            const int64_t start = target - work - opt.LeadUs;
            if (start > now + 100)
            {
                timespec ts;
                ts.tv_sec = start / 1000000;
                ts.tv_nsec = (start % 1000000) * 1000;
                clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
            }
            lastTarget = target;
        }
        tSleep = NowUs();

        // input, sampled as late as possible
        applyInput();
        // (a two-player session: the frame that is the last before the session stands is
        // composed as the frozen picture, and the menu asked for opens with it, see dualStep)
        bool dualFreezeNow = false;
        if (dualNetOn) [[unlikely]]
        {
            dualFreezeNow = MelonNano::DualDs::LastBeforeHold() && menuGfx.Ready() && !menuGfx.Shown();
            if (dualFreezeNow && dualMenuAsked)
            {
                want.Menu = true;
                want.MenuHook = dualMenuHook;
                pauseArmed = true;
                raUi.MenuOpening(*vk);
            }
            MelonNano::DualDs::FrameStarting();
        }

        pending.Timing = MelonNano::FlipResult {};
        pending.Timing.FrameStartUs = NowUs();
        lastFrameStartUs = pending.Timing.FrameStartUs;
        // (a frame paced by the measured spare time has no vblank it was planned
        // against: its flip tells the margins nothing)
        pending.Timing.TargetUs = lastTight || tightTail > 0 ? 0 : target;
        // (a frame the light floor started early has its fence planned far from
        // the edge and comes later against that plan than a frame started just in
        // time: such samples set the 99.8th percentile the margin is taken from,
        // and the gameplay after the stretch inherited that margin, +0.5 ms input to
        // flip in the Pokemon walk on the Plus. Its flip tells the margins nothing,
        // as for the frames paced by the spare time)
        // (nor does one started early in front of a catch-up frame, see autoSkip)
        pending.Timing.PlanFenceUs = lightFrame || skipPreNow ? 0 : planFence;
        pending.Timing.Reach = reachFrame;
        pending.Timing.LastChance = lastChanceFrame;
        pending.Timing.PreTick = preTick;
        pending.Timing.PostKind = frameKind;
        pending.Timing.FrameNo = frame;
        catchUpBehind[frame & 63] = catchUpUs != 0;
        latePreTick = preTick;
        lateBlocked0 = vk->GetScheduler().BlockedUs();
        pending.Slot = slot;
        pending.Armed = show;
        // (the menu check opens the menu with this frame: it is composed into
        // the renderer's own output and becomes the frozen picture)
        if (menuTest.On())
            menuTest.OpensNow((NowUs() - tStart) / 1e6);
        // (in front of a catch-up frame: the hidden frame's scene is passed over at
        // line 215; not for the frame the game stops on, the frame after it is shown)
        if (skipPreNow && !pauseArmed) [[unlikely]]
        {
            vk->SetFrameShown(true, false);
            skipPreFrame = frame;
            skipPreScenes = vk->GetSkipCounts().Scenes;
            skipPres++;
        }
        // the frame's VBlank may compose straight into this slot
        if (pauseArmed || dualFreezeNow)
        {
            // the frame the game stops on: composed into the renderer's own
            // output (the frozen picture), shown through the copy pass
            if ((want.Menu || dualFreezeNow) && menuGfx.Ready())
                menuGfx.Show();
            dualFrozen = dualFrozen || dualFreezeNow;
            if (menuGfx.Shown() && show)
                present.BeginFrame(*vk, slot);
            else
            {
                vk->SetDirectTarget(nullptr, 0, 0);
                vk->SetOutputFollowsLayer(false);
            }
        }
        else if (show)
            present.BeginFrame(*vk, slot);
        else
            vk->SetDirectTarget(nullptr, 0, 0);    // composed into the renderer's own output
        // (a two-player session: only the microphone's level, an input of the player's DS)
        if (dualNetOn)
            MelonNano::DualDs::SetLocalMic(mic.FrameLevel(ra.HardcoreGates()));
        else
            mic.BeforeFrame(*nds, false, ra.HardcoreGates());
        melonDS::Vulkan::Trace::Event(melonDS::Vulkan::Trace::FrameStart, frame);
        nds->RunFrame();
        melonDS::Vulkan::Trace::Event(melonDS::Vulkan::Trace::RunFrameEnd, frame);
        if (feeder.Running())
            feeder.Post();
        // (test hook, MELONDS_NANO_TEST_SPEED=<percent>: the emulator held below full
        // speed as a slow scene would hold it, a frame now and then taking a display
        // period longer, so the sound can be checked at 97, 95, 90 %. Pass
        // MELONDS_NANO_AUTOSKIP=0 too, or the catch-up frames make the time up)
        if (testSpeedPct > 0 && testSpeedPct < 100)
        {
            // (ahead of the speed asked for since the hook's first frame: this frame
            // takes a display period more)
            const int64_t now = NowUs();
            if (testSpeedT0 == 0)
                testSpeedT0 = now;
            const double P = drm.PeriodUs() > 0.0 ? drm.PeriodUs() : 1e6 / 60.0;
            testSpeedFrames++;
            if (testSpeedFrames > (now - testSpeedT0) / P * testSpeedPct / 100.0 + 1.0)
                usleep((useconds_t)P);
        }
        win.Frames++;
        total.Frames++;
        if (uncapped)
        {
            const double run = (NowUs() - pending.Timing.FrameStartUs) / 1000.0;
            win.Run.Add(run);
            total.Run.Add(run);
        }
        // a frame without a VBlank (none in RunFrame) is handed over here
        const int64_t tVbl = pending.Armed ? 0 : pending.Timing.EmuDoneUs;
        if (pending.Armed)
            presentPending();
        if (menuTest.On() && !menuTest.AfterFrame(NowUs()))
            break;
        const int64_t tRunEnd = NowUs();
        lateBlockedUs = vk->GetScheduler().BlockedUs() - lateBlocked0;
        if (opt.FrameLog)
            printf("loop %d: slotwait %.2f sleep %.2f pre %.2f tail %.2f target+%.2f vblphase %.2f margin %.0f model %.1f/%.1f ready+%.2f post %.1f k%d own %.1f cap %.2f%s rm %.0f%s play %.2f%s c%d late %.2f blocked %.2f tight %.2f conc %c%c ta %d br %d idle %d mb %04x %04x\n", frame,
                   (tSlot - tLoop0) / 1000.0, (tSleep - tSlot) / 1000.0,
                   tVbl ? (tVbl - pending.Timing.FrameStartUs) / 1000.0 : -1.0,
                   tVbl ? (tRunEnd - tVbl) / 1000.0 : -1.0,
                   target ? (target - pending.Timing.FrameStartUs) / 1000.0 : 0.0,
                   drm.LastVblankUs() ? (double)((pending.Timing.FrameStartUs - drm.LastVblankUs()) % (int64_t)drm.PeriodUs()) / 1000.0 : 0.0, margin,
                   dbgCpu / 1000.0, dbgTail / 1000.0, dbgReady / 1000.0, dbgPost / 1000.0, pending.Timing.PostKind, dbgOwn / 1000.0, dbgCap / 1000.0, dbgFloor ? " floor" : "", reachMargin, pending.Timing.Reach ? " reach" : "",
                   dbgPlay / 1000.0, dbgBehind ? " behind" : "", repeat.Per ? repeat.Rank[planFrameNo % repeat.Per] : -1, dbgLate / 1000.0,
                   lateBlockedUs / 1000.0, dbgTight / 1000.0, concClass, concDone, concTightAge, concBrightRun, concIdle, concBA, concBB);
        if (audioOn)
        {
            if (!feeder.Running())
                audio.Feed(*nds);
        }
        else
        {
            static s16 sink[1024 * 2];
            while (nds->SPU.GetOutputSize() > 0 && nds->SPU.ReadOutput(sink, 1024) > 0) {}
        }

        // RetroAchievements: rc_client_do_frame on this frame's memory, before the next
        // input is read (the frame is on its way to the panels already; this only takes
        // from the sleep before the next one). Off, logged out or no set: one load
        if (ra.Active())
            ra.DoFrame();
        // (what a catch-up frame is expected to cost, see autoSkip)
        if (autoSkip)
            runPct.Add((double)(NowUs() - lastFrameStartUs));
        if (uncapped)
            uncappedTick[frame & 1] = vk->GetScheduler().CurrentTick() - 1;
        if (hashLeft > 0)
        {
            hashLeft--;
            PrintStateHash(*nds, hashWhat.c_str(), ++hashDone);
        }
        frame++;
        frameChores();

        const int64_t now = NowUs();
        if (now - tWin >= 1000000)
        {
            {
                const MelonNano::RaClient::FrameCost raCost = ra.TakeFrameCost();
                win.AddRa(raCost);
                total.AddRa(raCost);
                // (hardcore turned on by the test hook while no set ran yet)
                if (ra.TakeRestart())
                    restartGame();
            }
            if (opt.Stats)
                printWindow("stats", win, (now - tWin) / 1e6);
            else if (audioOn)
            {
                std::lock_guard<std::mutex> work(nds->SPU.OutputWork);
                audio.TakeStats();
            }
            if (overlay.GetLevel() != MelonNano::PerfOverlay::Off)
            {
                MelonNano::PerfOverlay::Numbers n;
                n.GameFps = (frame - overlayFrame0) * 1e6 / (double)(now - tWin);
                n.BlitFps = win.Flips * 1e6 / (double)(now - tWin);
                // Paced, the window ends wherever this loop happens to stand
                // inside a refresh period, and that point moves by up to a
                // period when a frame's sleep changes: one second then holds
                // 59 or 61 frames with no vblank repeated, and the counter
                // swung between 58.5 and 61 on a picture that was whole. The
                // flips carry the exact count instead: every vblank of the
                // window either showed a new frame or repeated the last one.
                const double periodUs = drm.PeriodUs();
                const uint64_t vblanks = win.Flips + win.Repeats;
                if (!uncapped && vblanks > 0 && periodUs > 0)
                {
                    const double refresh = 1e6 / periodUs;
                    n.BlitFps = refresh * (double)win.Flips / (double)vblanks;
                    n.GameFps = refresh * (double)(win.Flips + win.Failed + win.CatchUps) / (double)vblanks;
                    // (what a clean second reads: the box hides dips shorter than that, PerfOverlay.h)
                    n.FullFps = refresh;
                }
                n.Lost = (unsigned)win.Repeats;
                n.EmuMs = uncapped ? win.Run.Avg() : win.Emu.Avg();
                n.GpuMs = win.Gpu.Avg();
                n.InputFlipMs = win.InputFlip.Avg();
                overlay.Update(*vk, n);
            }
            // (a notice counts its seconds down)
            overlay.Second(*vk);
            overlayFrame0 = frame;
            win = Window {};
            tWin = now;
        }
    }

    // The console is powering off (the shutdown watch, or SIGTERM with a shutdown under
    // way): init kills what is still there about three seconds after its SIGTERM, and the
    // teardown below can take longer than that on a system that is going down (the
    // RetroAchievements threads and the state writer wait for a core, the audio server and
    // the network are being stopped under the calls that close them). So everything the
    // next boot needs happens here first, on this thread, and nothing of it waits for
    // audio, the GPU, the network or the menu: the autosave built and written here and
    // synced (the frame loop has ended between two frames, the point a state is taken at
    // in play: the last frame ran to its end and no other is begun), the battery save,
    // the resume kept armed with its note, the resume copy's mark, and the session closed
    // with no home to come. The teardown after it changes none of that; when it does not
    // end in time the process leaves it to the kernel (the panels go dark either way).
    if (StopRequested && StopSignal.load(std::memory_order_relaxed) != 0 && MelonNano::Session::Active() &&
        MelonNano::Session::PowerOffStop())
    {
        const int64_t t0 = NowUs();
        const char* autosave = "not written, the emulated console had stopped by itself";
        if (exitSaved)
            autosave = "written before";
        else if (!gameShown)
            autosave = "not written, the game never reached the panels";
        else if (!ConsoleStopped.load(std::memory_order_relaxed))
        {
            // (a state still on its way to its file ends first: the same temporary file, perhaps)
            stateSaver.Hurry();
            for (int i = 0; i < 1000 && stateSaver.Busy(); i++)
                usleep(1000);
            if (stateSaver.Busy())
                autosave = "not written, an earlier state was still being written";
            else
            {
                const bool ok = StateSaver::SaveNow(*nds, slots.StatePath(MelonNano::kAutosaveSlot).c_str(), &ra, &stateSaver.Written);
                autosave = ok ? "written" : "FAILED";
                exitSaved = true;
            }
        }
        const int64_t t1 = NowUs();
        if (SavesOn)
            Saves.Stop();
        MelonNano::ResumeRomCopy::Close(true, false);
        MelonNano::Session::SavedForPowerOff();
        ConsoleNote("session: saved for the power off in %lld ms (autosave %s, %lld ms; signal %d)", (long long)((NowUs() - t0) / 1000),
                    autosave, (long long)((t1 - t0) / 1000), StopSignal.load(std::memory_order_relaxed));
        // (the rest is housekeeping: two seconds for it, then the process ends by itself, so the
        // shutdown does not wait for init's kill)
        std::thread([]
        {
            pthread_setname_np(pthread_self(), "mn-leave");
            usleep(2000 * 1000);
            __android_log_write(ANDROID_LOG_INFO, "melonds-nano", "session: the teardown did not end in 2 s, the process ends here");
            _exit(0);
        }).detach();
    }

    // A stop by a signal (SIGTERM: a shutdown, the system's low battery shutdown, init
    // stopping the service; SIGINT, SIGHUP) is a way out too: the autosave as for Back
    // held, in a session or a user layout run, before RetroAchievements stops (its
    // progress goes into the state). Never when the console stopped itself (the DS
    // powered off, a bad exception region: nothing to go on from), nor a second time
    if (StopRequested && StopSignal.load(std::memory_order_relaxed) != 0 && !ConsoleStopped.load(std::memory_order_relaxed) &&
        userLayout && !exitSaved)
    {
        want = PauseWant();
        want.Exit = true;
        want.ExitWhy = "stopped by signal " + std::to_string(StopSignal.load(std::memory_order_relaxed));
        runPause();
    }
    else if (ConsoleStopped.load(std::memory_order_relaxed) && userLayout)
        fprintf(stderr, "autosave: not written: the emulated console stopped by itself\n");

    // ---- teardown ----
    // RetroAchievements first: its threads read the console's memory (a softcore unlock
    // still on its way is queued on disk here)
    ra.Stop();
    if (total.RaFrames)
        printf("summary: ra do_frame %llu frames, %.1f us on average, %.1f us at most\n",
               (unsigned long long)total.RaFrames, total.RaSum / (double)total.RaFrames, total.RaMax);
    if (chores.joinable())
        chores.join();
    feeder.Stop();
    gpuClock.Stop();
    vk->SetVBlankCallback(nullptr);
    if (tThreadsMid)
        ReadThreads(true, "run", &threadsMid, (NowUs() - tThreadsMid) / 1e6);
    present.WaitQueued(*vk);
    drm.WaitOutstanding(0);
    collect();
    const double secs = (NowUs() - tStart) / 1e6;
    fprintf(stderr, "vk: renderer images %.1f MB at the end, %.1f MB at most (%dx)\n",
            (double)melonDS::Vulkan::DeviceBytes.load() / (1024.0 * 1024.0),
            (double)melonDS::Vulkan::DeviceBytesPeak.load() / (1024.0 * 1024.0), opt.Scale);
    Resident::Save();
    {
        // what the game had the renderer create, for the next run's start
        const std::string rec = vk->WarmRecord();
        if (rec != ReadTextFile(warmPath) && !WriteTextFile(warmPath, rec))
            fprintf(stderr, "warm: could not write %s\n", warmPath.c_str());
    }
    {
        // and where it read its card
        const std::string before = ReadTextFile(cardPath);
        const std::string rec = melonDS::NDSCart::ROMReadRecord(before);
        if (rec != before && !WriteTextFile(cardPath, rec))
            fprintf(stderr, "card: could not write %s\n", cardPath.c_str());
    }

    input.Stop();
    power.Stop();
    // (a dual session's DS B goes before DS A, see dualEnd)
    MelonNano::DualDs::Stop();
    nds->Stop();
    Saves.Stop();
    SavesOn = false;
    // a DSiWare title's saves live in the NAND: a copy of them for the player (DsiMode.h)
    if (nds->ConsoleType == 1 && userLayout)
        MelonNano::Dsi::CopySavesOut(static_cast<melonDS::DSi&>(*nds), plan.Title, MelonNano::UserDirs::SavesDir(),
                                     MelonNano::UserDirs::RomBase());
    vk->SavePipelineCache();

    smoothScan.Finish();
    smoothAudit.Finish();
    printf("summary: %d frames emulated, %d presented in %.1f s\n", frame, presented, secs);
    if (autoSkip)
    {
        printf("summary: auto frameskip %llu catch-up frames (%.2f ms on average, %.2f at most; %llu drew their scene for a capture), "
               "%llu lost vblanks at the two flips behind them; the frame in front started %.2f ms earlier on average, %.2f at most\n",
               (unsigned long long)total.CatchUps, skipCost.Avg(), skipCost.Max, (unsigned long long)skipScenesDrawn,
               (unsigned long long)skipFollowLost, skipEarlyMs.Avg(), skipEarlyMs.Max);
        printf("summary: auto frameskip not taken: no room %llu, capturing without GPU room %llu, limits %llu, tight %llu; planned and "
               "not run: %llu (on time again %llu, GPU %llu, ran long %llu, other %llu); dips left behind %llu (%llu of them sustained)\n",
               (unsigned long long)skipNoRoom, (unsigned long long)skipNoGpu, (unsigned long long)skipRate, (unsigned long long)skipTight,
               (unsigned long long)(skipPres - total.CatchUps), (unsigned long long)skipCancelOnTime, (unsigned long long)skipCancelGpu, (unsigned long long)skipCancelLate,
               (unsigned long long)skipCancelOther, (unsigned long long)skipForgiven, (unsigned long long)skipSustained);
    }
    if (power.Sleeps || drm.Relights())
        printf("summary: %d sleeps (%d the system's), panels relit %d times\n", power.Sleeps, power.ExternalSleeps, drm.Relights());
    if (ff.Entries)
    {
        const melonDS::VKRenderer::SkipCounts sc = vk->GetSkipCounts();
        printf("summary: fast forward %llu times, %llu frames run and %llu shown; %llu outputs not composed, "
               "%llu 3D scenes passed over, %llu of them drawn at the next line 0; 2D engine A idle %llu frames, B %llu "
               "(VRAM derived anew %llu / %llu times)\n",
               (unsigned long long)ff.Entries, (unsigned long long)ff.Frames, (unsigned long long)ff.Shown,
               (unsigned long long)sc.Outputs, (unsigned long long)sc.Scenes, (unsigned long long)sc.LateScenes,
               (unsigned long long)sc.Idle2D[0], (unsigned long long)sc.Idle2D[1],
               (unsigned long long)sc.Rederive2D[0], (unsigned long long)sc.Rederive2D[1]);
    }
    if (reachTried)
        fprintf(stderr, "pacer: %llu frames aimed a vblank earlier than the full model, %llu made it\n",
                (unsigned long long)reachTried, (unsigned long long)reachMade);
    if (lastChanceTried)
        fprintf(stderr, "pacer: %llu frames took a last chance at the vblank the plan skipped, %llu made it\n",
                (unsigned long long)lastChanceTried, (unsigned long long)lastChanceMade);
    if (cpuBusyFrames)
        fprintf(stderr, "pacer: %llu frames started at once, the CPU behind a frame per period\n", (unsigned long long)cpuBusyFrames);
    if (playMoved || playBehind)
        fprintf(stderr, "pacer: %llu frames started earlier for the frames behind them, %llu planned with the scene behind\n",
                (unsigned long long)playMoved, (unsigned long long)playBehind);
    if (tightFrames)
        fprintf(stderr, "pacer: %llu frames paced by the measured spare time, %llu of them slept; %llu of them in %llu stretches a period late (%d held for the GPU)\n",
                (unsigned long long)tightFrames, (unsigned long long)tightSleeps, (unsigned long long)spareFrames, (unsigned long long)spareEntries, spareHeld);
    if (tightBoundEarly || tightBoundLate)
        fprintf(stderr, "pacer: %llu tight frames started earlier to make their vblank, %llu later to end after the flip ahead\n",
                (unsigned long long)tightBoundEarly, (unsigned long long)tightBoundLate);
    if (wholeFrames)
        fprintf(stderr, "pacer: %llu frames behind a scene drawn whole, %llu of them planned before the kind had its samples; %llu runs of them began, %llu frames started at once there\n",
                (unsigned long long)wholeFrames, (unsigned long long)wholeSeeded, (unsigned long long)wholeStarts, (unsigned long long)wholeBridged);
    if (holdFrames)
        fprintf(stderr, "pacer: the spare time reserve held %.2f ms more on %llu frames for the longest frame of the window\n",
                holdUs / holdFrames / 1000.0, (unsigned long long)holdFrames);
    if (slackFloorUs > 0.0)
        fprintf(stderr, "pacer: margin floor of %.0f us engaged on %llu of %llu frames (%.1f%%)\n", slackFloorUs,
                (unsigned long long)slackFrames, (unsigned long long)slackPlans, slackPlans ? 100.0 * slackFrames / slackPlans : 0.0);
    if (concFade || concCam)
        fprintf(stderr, "pacer: %llu frames in a fade and %llu with the camera moving by itself were nobody's to play, %llu sleeps over 0.3 ms not taken, "
                "%llu stretches started at once, %llu of their frames after they turned tight, %llu handed back at once\n",
                (unsigned long long)concFade, (unsigned long long)concCam, (unsigned long long)concMoved, (unsigned long long)concStretches,
                (unsigned long long)concKept, (unsigned long long)concHanded);
    if (concLoneTight)
        fprintf(stderr, "pacer: %llu single tight frames held no concession back\n", (unsigned long long)concLoneTight);
    if (composeDropOn && composeFramesSeen)
        fprintf(stderr, "pacer: %llu of %llu frames composed a step lower (%.1f %%), %llu stretches, the longest %llu frames, %llu times turned on\n",
                (unsigned long long)composeLowFrames, (unsigned long long)composeFramesSeen, 100.0 * composeLowFrames / composeFramesSeen,
                (unsigned long long)composeStretches, (unsigned long long)composeLongest, (unsigned long long)composeDowns);
    if (stepResets || stepFrames)
        fprintf(stderr, "pacer: %llu scene cuts restarted the measured loop, %llu frames started at once behind a long one\n",
                (unsigned long long)stepResets, (unsigned long long)stepFrames);
    if (fenceWakes)
        fprintf(stderr, "pacer: %llu sleeps ended by the GPU finishing the work ahead, %llu frames planned earlier from there\n",
                (unsigned long long)fenceWakes, (unsigned long long)fenceWakeMoves);
    if (lateFrames)
        fprintf(stderr, "pacer: %llu frames started later inside their wait for the GPU, %.2f ms on average\n",
                (unsigned long long)lateFrames, lateSum / (double)lateFrames / 1000.0);
    if (repeatFrames)
        fprintf(stderr, "pacer: %llu frames planned by their position in a repeat of the GPU's queue\n", (unsigned long long)repeatFrames);
    if (scaleRenews)
        fprintf(stderr, "pacer: the GPU figures started over at %llu changes of the 3D scale\n", (unsigned long long)scaleRenews);
    if (replans)
        fprintf(stderr, "pacer: %llu frames moved a vblank on behind a frame that lost its vblank\n", (unsigned long long)replans);
    printWindow("summary", total, secs);
    if (smoothStats.Leads || present.Smoothing())
    {
        // (motion smoothing: input -> the frame's own picture, and what the GPU decided)
        std::vector<double>& v = smoothStats.InputFull;
        std::sort(v.begin(), v.end());
        auto at = [&](double q) { return v.empty() ? 0.0 : v[std::min(v.size() - 1, (size_t)(q * v.size()))]; };
        double sum = 0.0;
        for (double x : v)
            sum += x;
        const MelonNano::MotionSmooth::Stats st = present.SmoothStats();
        printf("summary: smoothing %llu frames with an in-between image, input->full picture mean %.2f p50 %.2f p90 %.2f "
               "max %.2f ms, second commits %llu (%llu skipped, %llu not one refresh after), GPU plan: %u frames, %u "
               "smoothed, %u with a screen shown whole, %u at half rate, %u rate switches\n",
               (unsigned long long)smoothStats.Leads, v.empty() ? 0.0 : sum / v.size(), at(0.5), at(0.9),
               v.empty() ? 0.0 : v.back(), (unsigned long long)smoothStats.Follows, (unsigned long long)smoothStats.Skipped,
               (unsigned long long)smoothStats.OffRefresh, st.Frames, st.Smoothed, st.Whole, st.HalfRate, st.Switches);
    }
    if (!latencies.empty())
    {
        std::sort(latencies.begin(), latencies.end());
        auto pct = [&](double p) { return latencies[std::min(latencies.size() - 1, (size_t)(p * latencies.size()))]; };
        printf("summary: input->flip p50 %.2f p90 %.2f p99 %.2f max %.2f ms, period %.2f us (%.4f Hz), "
               "modifier 0x%llx (%s), commit errors %llu\n",
               pct(0.5), pct(0.9), pct(0.99), latencies.back(), drm.PeriodUs(), 1e6 / drm.PeriodUs(),
               (unsigned long long)present.Modifier(), drm.UsingCluster() ? "Cluster planes, one buffer" : "linear planes",
               (unsigned long long)drm.CommitErrors());
        auto spread = [](std::vector<double>& v, const char* what)
        {
            if (v.empty())
                return;
            std::sort(v.begin(), v.end());
            double sum = 0.0;
            for (double x : v)
                sum += x;
            auto at = [&](double q) { return v[std::min(v.size() - 1, (size_t)(q * v.size()))]; };
            printf("summary: %s mean %.2f p10 %.2f p50 %.2f p90 %.2f min %.2f max %.2f ms (%zu frames)\n", what,
                   sum / v.size(), at(0.1), at(0.5), at(0.9), v.front(), v.back(), v.size());
        };
        if (barTrace)
        {
            std::string g;
            for (const auto& [gap, n] : barGaps)
                g += " " + std::to_string(gap) + ":" + std::to_string(n);
            printf("summary: bar trace, frames the ROM is past the picture that landed (gap:count):%s, %d unreadable\n",
                   g.c_str(), barBad);
        }
        spread(latenciesTop, "input->flip of the upper panel");
        spread(panelOffsets, "upper minus lower panel flip");
        spread(doneFlipTop, "frame done -> flip of the upper panel");
        spread(doneFlipBottom, "frame done -> flip of the lower panel");
        printf("summary: panels %s, guard %d us, hold %d us, longest commit %.2f ms of CPU, light scene frames %llu\n",
               !drm.Paired ? "written port by port (kernel)" : !drm.PairCheck ? "paired (kernel parameter, not checked)"
               : drm.PairStateNow() == MelonNano::DrmScanout::PairSeen ? "paired (one write seen)"
               : drm.PairStateNow() == MelonNano::DrmScanout::PairMissing ? "written port by port (seen)" : "not checked yet",
               drm.CurrentGuardUs(), drm.CurrentHoldUs(), drm.CommitCostMaxUs() / 1000.0, (unsigned long long)lightFrames);
    }

    stateSaver.Finish(*nds);     // (the renderer is still up for a save asked for last)
    slots.Flush();               // (the slot pictures and shots asked for last)
    vk->SetOverlay(nullptr);
    volumeHud.Shutdown(*vk);
    licenseBadge.Shutdown(*vk);
    raUi.Shutdown(*vk);
    present.SetMenu(nullptr);
    menuGfx.Shutdown(&vk->GetScheduler());
    present.Shutdown(&vk->GetScheduler());
    overlay.Shutdown();
    gpuWorkers.Stop();
    nds.reset();
    mic.Shutdown();
    MelonNano::SetMicIn(nullptr);
    ctx.Destroy();
    drm.Shutdown();
    if (audioOn)
        audio.Shutdown();
    MelonNano::SetProp("sys.gammaos.nano.drm_active", prevDrmActive.empty() ? "0" : prevDrmActive);
    // (kept loaded for the next run when it starts in this process)
    MelonNano::GpuDriver::Release(driver, NextRunInPlace());
    return 0;
}

// What a run leaves in this process put back as a new process has it, for the next run (the
// panels, the GPU device, the audio stream, the DSes and their threads went at the run's end)
static void StartOver()
{
    StopRequested = false;
    StopSignal.store(0);
    ConsoleStopped.store(false);
    BootWindowAudio = nullptr;
    Saves.StartOver();
    SavesOn = false;
    Resident::StartOver();
    melonDS::Vulkan::DeviceBytesPeak.store(melonDS::Vulkan::DeviceBytes.load());
    MelonNano::DualDs::StartOver();
    MelonNano::DualCapture::StartOver();
    MelonNano::DualNet::StartOver();
    MelonNano::Netplay::StartOver();
    MelonNano::NetLink::StartOver();
    MelonNano::ResumeRomCopy::StartOver();
    MelonNano::RomArchive::ClearStandIn();
    MelonNano::UnpackScreen::StartOver();
    MelonNano::Session::StartOver();
    // (last: the environment of the next run, as the run that ended armed it)
    MelonNano::DualStart::Relaunch();
}

// A two-player session from the Netplay page starts, and ends, as a new run in this same
// process (DualStart.h): no program is executed again for it
int main(int argc, char** argv)
{
    for (;;)
    {
        const int rc = RunGame(argc, argv);
        // (what this run saw of its game's captures, DualStart.h)
        MelonNano::DualStart::SaveNotes();
        if (!NextRunInPlace())
            return rc;
        StartOver();
    }
}
