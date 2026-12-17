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

#include "GpuBusHold.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atomic>

#include "NanoProps.h"

namespace MelonNano
{
namespace GpuBusHold
{

namespace
{

constexpr const char* kNode = "/sys/class/kgsl/kgsl-3d0/bus_split";
constexpr const char* kRestoreProp = "sys.gammaos.nano.kgsl_bus_split_restore";

// the value found, as written back (digits and a newline); a signal handler reads it
char Found[16] = {};
size_t FoundLen = 0;
std::atomic<bool> Held {false};
bool Checked = false, Absent = false;
struct sigaction PrevAction[NSIG];

bool WriteNode(const char* text, size_t len)
{
    const int fd = open(kNode, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const bool ok = write(fd, text, len) == (ssize_t)len;
    close(fd);
    return ok;
}

void OnFatal(int sig, siginfo_t* info, void* ctx)
{
    // (only open, write and close here: async signal safe)
    if (Held.exchange(false))
        WriteNode(Found, FoundLen);
    // the handler that was there runs as for any crash: put back, and the fault taken again
    // (or the abort raised again) reaches it
    sigaction(sig, &PrevAction[sig], nullptr);
    if ((PrevAction[sig].sa_flags & SA_SIGINFO) && PrevAction[sig].sa_sigaction)
        PrevAction[sig].sa_sigaction(sig, info, ctx);
    else if (!(PrevAction[sig].sa_flags & SA_SIGINFO) && PrevAction[sig].sa_handler != SIG_DFL &&
             PrevAction[sig].sa_handler != SIG_IGN)
        PrevAction[sig].sa_handler(sig);
}

}

void Acquire()
{
    if (Held.load() || Absent)
        return;
    if (!Checked)
    {
        Checked = true;
        const char* e = getenv("MELONDS_NANO_BUS_SPLIT");
        if (e && !strcmp(e, "keep"))
        {
            Absent = true;
            return;
        }
        if (access(kNode, F_OK) != 0)
        {
            Absent = true;
            return;
        }
    }
    char buf[16] = {};
    const int fd = open(kNode, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        fprintf(stderr, "gpu bus: %s cannot be read: %s\n", kNode, strerror(errno));
        Absent = true;
        return;
    }
    const ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return;
    const int value = atoi(buf);
    if (value == 0)
        return;     // (off already: nothing to put back)
    FoundLen = (size_t)snprintf(Found, sizeof(Found), "%d\n", value);
    // the home's copy first: a kill right after the write still finds it
    SetProp(kRestoreProp, std::to_string(value));
    if (!WriteNode("0\n", 2))
    {
        fprintf(stderr, "gpu bus: %s cannot be written: %s\n", kNode, strerror(errno));
        SetProp(kRestoreProp, "");
        Absent = true;
        return;
    }
    Held.store(true);
    static bool told = false;
    if (!told)
    {
        told = true;
        fprintf(stderr, "gpu bus: the split bus vote off while the game runs (bus_split %d -> 0)\n", value);
    }
}

void Release()
{
    if (!Held.exchange(false))
        return;
    if (!WriteNode(Found, FoundLen))
        fprintf(stderr, "gpu bus: %s could not be put back: %s\n", kNode, strerror(errno));
    SetProp(kRestoreProp, "");
}

void InstallCrashRestore()
{
    // (once a process: a second install would take this handler for the one before it, and a
    // crash would then never reach the system's)
    static bool installed = false;
    if (installed)
        return;
    installed = true;
    for (int sig : {SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE})
    {
        struct sigaction sa {};
        sa.sa_sigaction = OnFatal;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&sa.sa_mask);
        sigaction(sig, &sa, &PrevAction[sig]);
    }
}

}
}
