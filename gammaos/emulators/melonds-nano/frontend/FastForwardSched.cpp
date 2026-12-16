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

#include "FastForwardSched.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <string>

#include "NanoProps.h"

namespace MelonNano
{

namespace
{

const char* const kRuntimePath = "/proc/sys/kernel/sched_rt_runtime_us";
const char* const kPeriodPath = "/proc/sys/kernel/sched_rt_period_us";
const char* const kSavedProp = "sys.gammaos.melonds_nano.rt_runtime_saved";

// The share as it was before the clamp, as text, for the fatal signal handler
// too (it may only call what is safe in a signal: open, write, close).
volatile sig_atomic_t ShareClamped = 0;
char SavedText[32] = {};

bool ReadLong(const char* path, long& v)
{
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char b[32] = {};
    const ssize_t n = read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n <= 0)
        return false;
    char* end = nullptr;
    v = strtol(b, &end, 10);
    return end != b;
}

// (safe in a signal handler)
bool WriteText(const char* path, const char* text)
{
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const size_t len = strlen(text);
    const bool ok = write(fd, text, len) == (ssize_t)len;
    close(fd);
    return ok;
}

void ClampShare(int pct)
{
    long period = 0, runtime = 0;
    if (!ReadLong(kPeriodPath, period) || !ReadLong(kRuntimePath, runtime) || period <= 0)
    {
        fprintf(stderr, "ff: the real time share cannot be read, left as it is\n");
        return;
    }
    const long want = period * pct / 100;
    // (only ever tightened: a share already within it stays)
    if (runtime >= 0 && runtime <= want)
        return;
    snprintf(SavedText, sizeof(SavedText), "%ld", runtime);
    // kept before the write: a run killed in between is undone by the next start
    SetProp(kSavedProp, SavedText);
    ShareClamped = 1;
    char text[32];
    snprintf(text, sizeof(text), "%ld", want);
    if (!WriteText(kRuntimePath, text))
    {
        fprintf(stderr, "ff: the real time share cannot be set: %s\n", strerror(errno));
        ShareClamped = 0;
        SetProp(kSavedProp, "");
        return;
    }
    fprintf(stderr, "ff: real time share %ld of %ld us (it was %ld)\n", want, period, runtime);
}

void RestoreShare()
{
    if (!ShareClamped)
        return;
    if (!WriteText(kRuntimePath, SavedText))
        fprintf(stderr, "ff: the real time share cannot be put back to %s: %s\n", SavedText, strerror(errno));
    ShareClamped = 0;
    SetProp(kSavedProp, "");
}

// every thread of the process at SCHED_FIFO level from (its policy flags kept) to level to
int MoveLevel(int from, int to)
{
    int n = 0;
    DIR* d = opendir("/proc/self/task");
    if (!d)
        return 0;
    while (dirent* e = readdir(d))
    {
        const pid_t tid = (pid_t)atoi(e->d_name);
        if (tid <= 0)
            continue;
        const int pol = sched_getscheduler(tid);
        sched_param cur {};
        if (pol < 0 || (pol & ~SCHED_RESET_ON_FORK) != SCHED_FIFO || sched_getparam(tid, &cur) != 0 || cur.sched_priority != from)
            continue;
        sched_param sp {};
        sp.sched_priority = to;
        if (sched_setscheduler(tid, pol, &sp) == 0)
            n++;
    }
    closedir(d);
    return n;
}

// The crash path: the share goes back, then the crash goes on to whatever
// handled the signal before (the debugger's, which writes the tombstone and
// ends the process the way the signal would have)
const int kFatalSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
constexpr int kNumFatal = sizeof(kFatalSignals) / sizeof(kFatalSignals[0]);
struct sigaction OldActions[kNumFatal];

void OnFatalSignal(int sig, siginfo_t* info, void* ctx)
{
    if (ShareClamped)
    {
        WriteText(kRuntimePath, SavedText);
        ShareClamped = 0;
        // (the property stays: the next start writes the same value again, harmless)
    }
    for (int i = 0; i < kNumFatal; i++)
    {
        if (kFatalSignals[i] != sig)
            continue;
        const struct sigaction& old = OldActions[i];
        if ((old.sa_flags & SA_SIGINFO) && old.sa_sigaction)
        {
            old.sa_sigaction(sig, info, ctx);
            return;
        }
        if (old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN && old.sa_handler)
        {
            old.sa_handler(sig);
            return;
        }
        break;
    }
    // nothing was there before: the signal's own action
    signal(sig, SIG_DFL);
    raise(sig);
}

}

FastForwardSched::FastForwardSched(int emuPrio) : EmuPrio(emuPrio)
{
    if (const char* m = getenv("MELONDS_NANO_FF_SCHED"))
        Step = !(!strcmp(m, "off") || !strcmp(m, "0"));
    if (const char* s = getenv("MELONDS_NANO_FF_RT_SHARE"))
        SharePct = atoi(s) > 0 ? std::min(atoi(s), 100) : 0;
    if (const char* b = getenv("MELONDS_NANO_FF_BREATH"))
    {
        int every = 0, us = 0;
        if (sscanf(b, "%d,%d", &every, &us) == 2 && every > 0 && us > 0)
        {
            BreathEveryUs = every;
            BreathUs = us;
        }
        else
            BreathEveryUs = BreathUs = 0;
    }
}

void FastForwardSched::StartOfRun()
{
    const std::string saved = GetProp(kSavedProp);
    if (!saved.empty())
    {
        // a run that ended inside a fast forward without putting the share back
        if (WriteText(kRuntimePath, saved.c_str()))
            fprintf(stderr, "ff: real time share put back to %s (an earlier run ended in a fast forward)\n", saved.c_str());
        SetProp(kSavedProp, "");
    }
    // (the handlers once a process: a run after another one in it keeps them, see GpuBusHold)
    static bool installed = false;
    if (installed)
        return;
    installed = true;
    struct sigaction sa {};
    sa.sa_sigaction = OnFatalSignal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int i = 0; i < kNumFatal; i++)
        sigaction(kFatalSignals[i], &sa, &OldActions[i]);
}

void FastForwardSched::Enter(double periodUs)
{
    if (On || EmuPrio <= 0)
        return;
    On = true;
    LastSwitches = -1;
    LastCallUs = 0;
    Ahead = 0.0;
    if (periodUs > 0.0)
        PeriodUs = periodUs;
    if (Step)
    {
        const int n = MoveLevel(EmuPrio, EmuPrio - 2);
        fprintf(stderr, "ff: %d threads from SCHED_FIFO %d to %d for the fast forward\n", n, EmuPrio, EmuPrio - 2);
    }
    if (SharePct > 0)
        ClampShare(SharePct);
}

void FastForwardSched::Exit()
{
    if (!On)
        return;
    On = false;
    if (Step)
    {
        // every thread at the stepped level goes back up: the ones moved and any
        // one of them started meanwhile (it took their level; nothing else uses 78)
        const int back = MoveLevel(EmuPrio - 2, EmuPrio);
        fprintf(stderr, "ff: %d threads back at SCHED_FIFO %d (%llu breaths)\n", back, EmuPrio, (unsigned long long)Breaths);
    }
    RestoreShare();
}

void FastForwardSched::Breathe()
{
    if (!On || BreathUs <= 0)
        return;
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const int64_t now = (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
    // a frame's real time at full speed less what this one took (a pass that
    // held the game, the menu or a slot, is no frame); a slow frame owes at
    // most one breath, so the next fast one makes up for it
    if (LastCallUs && now - LastCallUs < (int64_t)(4.0 * PeriodUs))
        Ahead = std::clamp(Ahead + PeriodUs - (double)(now - LastCallUs), -(double)BreathUs, 8.0 * BreathUs);
    LastCallUs = now;
    rusage ru {};
    getrusage(RUSAGE_THREAD, &ru);
    if (ru.ru_nvcsw != LastSwitches)
    {
        // it blocked since the last look: the core was given up then
        LastSwitches = ru.ru_nvcsw;
        LastBlockUs = now;
        return;
    }
    const int64_t ran = now - LastBlockUs;
    if (ran < BreathEveryUs || (Ahead < BreathUs && ran < 4 * BreathEveryUs))
        return;
    const timespec nap {0, (long)BreathUs * 1000};
    nanosleep(&nap, nullptr);
    Breaths++;
    getrusage(RUSAGE_THREAD, &ru);
    LastSwitches = ru.ru_nvcsw;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    LastBlockUs = (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
    Ahead -= (double)(LastBlockUs - now);
}

}
