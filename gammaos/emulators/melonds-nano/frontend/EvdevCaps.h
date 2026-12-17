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

// What an input node offers (its event types and the codes of each), read
// before the node is opened.
//
// The kernel lists every node's capabilities in sysfs, as words of its own
// unsigned long in hex, the most significant first:
//   /sys/class/input/eventN/device/capabilities/{ev,key,abs,sw}
// A scan that opened every /dev/input node to ask it (EVIOCGBIT) and closed
// the ones it did not keep paid for each of those closes: an evdev close()
// waits for an RCU grace period, 16 to 39 ms each on the RG DS and the RG DS
// Plus kernels, about 0.1 s for each scan at the start with 8 to 10 nodes.
// With the capabilities from sysfs a scan opens only the nodes it keeps.
//
// The bits land where EVIOCGBIT puts them, so the same tests read either.
// FromNode() asks an open node itself (the scans do that for the nodes they
// open, and for a node sysfs cannot tell about).

#ifndef MELONDS_NANO_EVDEVCAPS_H
#define MELONDS_NANO_EVDEVCAPS_H

#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <string>

#include <linux/input.h>

namespace MelonNano
{

struct EvdevCaps
{
    static constexpr int kLongBits = 8 * sizeof(long);
    unsigned long Ev[EV_MAX / kLongBits + 1] {};
    unsigned long Key[KEY_MAX / kLongBits + 1] {};
    unsigned long Abs[ABS_MAX / kLongBits + 1] {};
    unsigned long Sw[SW_MAX / kLongBits + 1] {};

    static bool Bit(const unsigned long* bits, int bit)
    {
        return (bits[bit / kLongBits] >> (bit % kLongBits)) & 1UL;
    }
    bool HasType(int type) const { return Bit(Ev, type); }
    bool HasKey(int code) const { return HasType(EV_KEY) && Bit(Key, code); }
    bool HasAbs(int code) const { return HasType(EV_ABS) && Bit(Abs, code); }
    bool HasSw(int code) const { return HasType(EV_SW) && Bit(Sw, code); }

    // node: "event3". False when sysfs does not tell (no such files, a word
    // that does not read as hex): the caller asks the node itself
    bool FromSysfs(const char* node)
    {
        const std::string dir = std::string("/sys/class/input/") + node + "/device/capabilities/";
        return ReadWords((dir + "ev").c_str(), Ev, sizeof(Ev) / sizeof(long)) &&
               ReadWords((dir + "key").c_str(), Key, sizeof(Key) / sizeof(long)) &&
               ReadWords((dir + "abs").c_str(), Abs, sizeof(Abs) / sizeof(long)) &&
               ReadWords((dir + "sw").c_str(), Sw, sizeof(Sw) / sizeof(long));
    }

    // the open node's own answer
    void FromNode(int fd)
    {
        memset(Ev, 0, sizeof(Ev));
        memset(Key, 0, sizeof(Key));
        memset(Abs, 0, sizeof(Abs));
        memset(Sw, 0, sizeof(Sw));
        ioctl(fd, EVIOCGBIT(0, sizeof(Ev)), Ev);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(Key)), Key);
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(Abs)), Abs);
        ioctl(fd, EVIOCGBIT(EV_SW, sizeof(Sw)), Sw);
    }

private:
    // how wide the kernel's words are: a 64-bit process runs on a 64-bit
    // kernel; a 32-bit one may too (its machine name then says so)
    static int KernelLongBits()
    {
        static const int bits = []
        {
            if (sizeof(long) == 8)
                return 64;
            utsname u {};
            if (uname(&u) == 0 && (strstr(u.machine, "64") || !strncmp(u.machine, "armv8", 5)))
                return 64;
            return 32;
        }();
        return bits;
    }

    // one capabilities file into bits[words]
    static bool ReadWords(const char* path, unsigned long* bits, size_t words)
    {
        memset(bits, 0, words * sizeof(long));
        const int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            return false;
        char buf[1024];
        size_t len = 0;
        for (;;)
        {
            const ssize_t got = read(fd, buf + len, sizeof(buf) - 1 - len);
            if (got <= 0)
                break;
            len += (size_t)got;
            if (len >= sizeof(buf) - 1)
                break;
        }
        close(fd);
        buf[len] = 0;
        // the words from the last (bits 0 up) to the first
        const int kbits = KernelLongBits();
        size_t end = len;
        for (int word = 0;; word++)
        {
            while (end > 0 && (buf[end - 1] == ' ' || buf[end - 1] == '\n'))
                end--;
            if (end == 0)
                return word > 0;
            size_t start = end;
            while (start > 0 && buf[start - 1] != ' ' && buf[start - 1] != '\n')
                start--;
            if (end - start > (size_t)kbits / 4)
                return false;
            uint64_t v = 0;
            for (size_t i = start; i < end; i++)
            {
                const char ch = buf[i];
                const int d = ch >= '0' && ch <= '9' ? ch - '0'
                            : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                            : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
                if (d < 0)
                    return false;
                v = (v << 4) | (uint64_t)d;
            }
            for (int b = 0; b < kbits; b++)
            {
                if (!((v >> b) & 1))
                    continue;
                const size_t bit = (size_t)word * kbits + b;
                if (bit / kLongBits < words)
                    bits[bit / kLongBits] |= 1UL << (bit % kLongBits);
            }
            end = start;
        }
    }
};

}

#endif // MELONDS_NANO_EVDEVCAPS_H
