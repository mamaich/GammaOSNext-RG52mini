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

// The executable for the CPU (build-core.sh builds two): melonds-nano is compiled for the
// Cortex-A55 (ARMv8.2) and uses its LSE atomics and RCpc loads throughout; on an ARMv8.0
// core without them (the Kryo 260 of the Retroid Pocket Duo Lite) its first such instruction
// stops it with SIGILL. Before anything else of the process runs (a .preinit_array entry:
// ahead of every constructor), a CPU whose hardware capabilities lack the atomics hands the
// process over to melonds-nano-armv80 next to it, with the same arguments and environment.
// A CPU that has them returns at once: the A55 build runs as it always did.
//
// This file is compiled for plain ARMv8.0 (frontend/CMakeLists.txt) and calls only the C
// library, so it runs on either kind of core. The ARMv8.0 build leaves it out
// (MELONDS_NANO_ARMV80).

#ifndef MELONDS_NANO_ARMV80

#include <android/log.h>
#include <asm/hwcap.h>
#include <string.h>
#include <sys/auxv.h>
#include <unistd.h>

namespace
{

void HandOverForCpu(int, char** argv, char** envp)
{
    if (getauxval(AT_HWCAP) & HWCAP_ATOMICS)
        return;
    static const char kSuffix[] = "-armv80";
    char path[1024];
    const ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - sizeof(kSuffix));
    if (n <= 0)
        return;
    memcpy(path + n, kSuffix, sizeof(kSuffix));
    execve(path, argv, envp);
    // (only on failure: this executable goes on and stops at its first atomic)
    static const char kMsg[] = "melonds-nano: the CPU has no LSE atomics and melonds-nano-armv80 could not be started\n";
    (void)!write(2, kMsg, sizeof(kMsg) - 1);
    __android_log_write(ANDROID_LOG_ERROR, "melonds-nano", kMsg);
}

}

__attribute__((section(".preinit_array"), used)) static void (*const kHandOverForCpu)(int, char**, char**) = HandOverForCpu;

#endif
