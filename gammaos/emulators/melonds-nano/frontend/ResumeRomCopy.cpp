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

#include "ResumeRomCopy.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <android/log.h>
#include <zlib.h>

#include "NanoProps.h"
#include "RomArchive.h"
#include "UserDirs.h"

namespace MelonNano
{
namespace ResumeRomCopy
{

namespace
{

constexpr const char* kRoot = "/data/system/nano_cache";
constexpr const char* kDir = "/data/system/nano_cache/qr";
constexpr const char* kMeta = "/data/system/nano_cache/qr/meta";
constexpr const char* kKept = "/data/system/nano_cache/qr/kept";
constexpr const char* kTmpTail = ".qr-tmp";
// the largest ROM that is kept (persist.gammaos.nano.qr_cache_max_mb sets another), and
// the space the copy must leave free on /data
constexpr int64_t kBudgetMb = 1024;
constexpr int64_t kKeepFree = (int64_t)2 << 30;
constexpr size_t kChunk = 1 << 20;
// the name melonds-nano goes by in persist.gammaos.nano.qr_core
constexpr const char* kCoreName = "melonds-nano";
// the path of the game a resume is armed for, as the home wrote it
constexpr const char* kQrRomFile = "/data/system/nano_qr_rom.txt";

struct Meta
{
    std::string Rom;    // the game's own path
    int64_t Size = 0;
    int64_t Mtime = 0;
    uint32_t Crc = 0;
};

Meta Cur;                           // the copy this session runs on or keeps
bool IsOnCopy = false;
std::atomic<bool> Changed {false};  // the real ROM turned out to differ from the copy, or is gone
std::atomic<bool> Stop {false};
std::thread Worker;
// Cur between the worker (which fills it in when its copy is described) and Close()
std::mutex CurLock;

// stderr for command-line runs, the log for a session (the service has no console)
void Note(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Note(const char* fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", line);
    __android_log_write(ANDROID_LOG_INFO, "melonds-nano", line);
}

int64_t ClockUs()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

std::string FileName(const std::string& path)
{
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string FolderOf(const std::string& path)
{
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? "." : slash == 0 ? "/" : path.substr(0, slash);
}

bool EndsWith(const std::string& s, const char* tail)
{
    const size_t n = strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

std::string CopyPath(const Meta& m)
{
    return std::string(kDir) + "/" + FileName(m.Rom);
}

bool Removable(const std::string& path)
{
    return path.compare(0, 14, "/mnt/media_rw/") == 0;
}

// The way the home spells a path (/storage/...), whichever spelling came in: a card's
// path is /storage/<uuid> until the card is mounted and /mnt/media_rw/<uuid> after.
std::string Spelled(const std::string& p)
{
    if (p.compare(0, 14, "/mnt/media_rw/") == 0)
        return "/storage/" + p.substr(14);
    if (p.compare(0, 14, "/data/media/0/") == 0)
        return "/storage/emulated/0/" + p.substr(14);
    if (p.compare(0, 8, "/sdcard/") == 0)
        return "/storage/emulated/0/" + p.substr(8);
    return p;
}

// (the letters' case aside: a card's file system does not tell the two apart, and the
// home may hold the path as an older launch spelled it)
bool SameGame(const std::string& a, const std::string& b)
{
    return strcasecmp(Spelled(a).c_str(), Spelled(b).c_str()) == 0;
}

int64_t BudgetBytes()
{
    const std::string v = GetProp("persist.gammaos.nano.qr_cache_max_mb");
    int64_t mb = kBudgetMb;
    if (!v.empty() && atoll(v.c_str()) >= 0)
        mb = atoll(v.c_str());
    return mb << 20;
}

void SyncDir(const char* dir)
{
    const int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0)
    {
        fsync(fd);
        close(fd);
    }
}

// src to dst through a temporary file that is synced, given src's time and renamed over
// dst. crc receives the CRC-32 of what was written. stop ends the copy early. After
// every megabyte it rests, so the game keeps the storage (about 50 MB a second at most).
bool CopyFile(const std::string& src, const std::string& dst, uint32_t& crc, const std::atomic<bool>& stop)
{
    const std::string tmp = dst + kTmpTail;
    const int in = open(src.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0)
        return false;
    struct stat st;
    int out = -1;
    if (fstat(in, &st) != 0 || (out = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0660)) < 0)
    {
        const int err = errno;
        close(in);
        errno = err;
        return false;
    }
    std::unique_ptr<unsigned char[]> buf(new (std::nothrow) unsigned char[kChunk]);
    uint32_t c = (uint32_t)crc32(0L, Z_NULL, 0);
    bool ok = false;
    int err = 0;
    if (buf)
    {
        ssize_t n;
        for (;;)
        {
            n = read(in, buf.get(), kChunk);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                break;
            if (stop.load(std::memory_order_relaxed))
            {
                n = -1;
                errno = ECANCELED;
                break;
            }
            ssize_t done = 0;
            while (done < n)
            {
                const ssize_t put = write(out, buf.get() + done, (size_t)(n - done));
                if (put < 0 && errno == EINTR)
                    continue;
                if (put <= 0)
                    break;
                done += put;
            }
            if (done != n)
            {
                n = -1;
                break;
            }
            c = (uint32_t)crc32(c, buf.get(), (uInt)n);
            usleep(20000);
        }
        ok = n == 0 && fsync(out) == 0;
        err = errno;
        // (the pages of the copy are of no use to this run: the game reads the card's file)
        if (ok)
            posix_fadvise(out, 0, 0, POSIX_FADV_DONTNEED);
    }
    else
        err = ENOMEM;
    close(in);
    timeval tv[2];
    tv[0].tv_sec = st.st_atime;
    tv[0].tv_usec = 0;
    tv[1].tv_sec = st.st_mtime;
    tv[1].tv_usec = 0;
    futimes(out, tv);
    close(out);
    if (ok && rename(tmp.c_str(), dst.c_str()) != 0)
    {
        err = errno;
        ok = false;
    }
    if (!ok)
        unlink(tmp.c_str());
    else
        crc = c;
    errno = err;
    return ok;
}

bool FileCrc(const std::string& path, uint32_t& crc)
{
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
    std::unique_ptr<unsigned char[]> buf(new (std::nothrow) unsigned char[kChunk]);
    uint32_t c = (uint32_t)crc32(0L, Z_NULL, 0);
    ssize_t n = -1;
    while (buf)
    {
        n = read(fd, buf.get(), kChunk);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        c = (uint32_t)crc32(c, buf.get(), (uInt)n);
    }
    close(fd);
    crc = c;
    return n == 0;
}

// ---- the description ----

bool MetaRead(Meta& m)
{
    m = Meta();
    FILE* f = fopen(kMeta, "re");
    if (!f)
        return false;
    char line[4200];
    bool ok = false;
    if (fgets(line, sizeof(line), f))
    {
        line[strcspn(line, "\r\n")] = '\0';
        m.Rom = line;
        long long size = 0, mtime = 0;
        unsigned crc = 0;
        char word[16] = {};
        if (fgets(line, sizeof(line), f) && sscanf(line, "%lld %lld %x %15s", &size, &mtime, &crc, word) == 4 &&
            !strcmp(word, "complete") && !m.Rom.empty() && m.Rom[0] == '/')
        {
            m.Size = size;
            m.Mtime = mtime;
            m.Crc = crc;
            ok = true;
        }
    }
    fclose(f);
    return ok;
}

bool MetaWrite(const Meta& m)
{
    const std::string tmp = std::string(kMeta) + kTmpTail;
    FILE* f = fopen(tmp.c_str(), "we");
    if (!f)
        return false;
    bool ok = fprintf(f, "%s\n%lld %lld %08x complete\n", m.Rom.c_str(), (long long)m.Size, (long long)m.Mtime, (unsigned)m.Crc) > 0;
    ok = fflush(f) == 0 && fsync(fileno(f)) == 0 && ok;
    fclose(f);
    if (ok)
        ok = rename(tmp.c_str(), kMeta) == 0;
    if (!ok)
        unlink(tmp.c_str());
    SyncDir(kDir);
    return ok;
}

// two files hold the same bytes (the sizes first)
bool SameBytes(const std::string& a, const std::string& b)
{
    struct stat sa, sb;
    if (stat(a.c_str(), &sa) != 0 || stat(b.c_str(), &sb) != 0 || !S_ISREG(sa.st_mode) || !S_ISREG(sb.st_mode) ||
        sa.st_size != sb.st_size)
        return false;
    const int fa = open(a.c_str(), O_RDONLY | O_CLOEXEC), fb = open(b.c_str(), O_RDONLY | O_CLOEXEC);
    bool same = fa >= 0 && fb >= 0;
    std::vector<unsigned char> ba(64 * 1024), bb(64 * 1024);
    off_t done = 0;
    while (same && done < sa.st_size)
    {
        const ssize_t na = read(fa, ba.data(), ba.size());
        if (na < 0 && errno == EINTR)
            continue;
        if (na <= 0)
        {
            same = false;
            break;
        }
        // (the same count from the other file, however its reads are cut)
        ssize_t got = 0;
        while (got < na)
        {
            const ssize_t nb = read(fb, bb.data() + got, (size_t)(na - got));
            if (nb < 0 && errno == EINTR)
                continue;
            if (nb <= 0)
                break;
            got += nb;
        }
        same = got == na && memcmp(ba.data(), bb.data(), (size_t)na) == 0;
        done += na;
    }
    if (fa >= 0)
        close(fa);
    if (fb >= 0)
        close(fb);
    return same;
}

// The folder is retroarch-nano's too, and its sessions keep a game's saves and states
// beside the copy until the card is there to take them. Anything that is not the copy,
// its description, the power off mark or a cut short write is such a file: it is the
// player's, and only retroarch-nano carries it home. A session that was killed leaves
// them here even when the game's real folder has them already; so each one is compared
// with the file of its name in that folder (the folder of the description's path), and
// one that is there byte for byte has been carried. True when a file still waits: it is
// missing there or differs, or the folder cannot be read (the card is not mounted).
// Nothing is ever written to the real folder from here, and nothing is removed here.
bool OthersFilesWait(const Meta& m)
{
    DIR* d = opendir(kDir);
    if (!d)
        return false;
    const std::string copy = FileName(m.Rom);
    const std::string real = FolderOf(m.Rom);
    const bool realThere = access(real.c_str(), R_OK | X_OK) == 0;
    int beside = 0, carried = 0;
    std::string waiting;
    while (dirent* e = readdir(d))
    {
        const std::string n = e->d_name;
        if (n == "." || n == ".." || n == "meta" || n == "kept" || n == copy || EndsWith(n, kTmpTail))
            continue;
        beside++;
        if (realThere && SameBytes(std::string(kDir) + "/" + n, real + "/" + n))
            carried++;
        else if (waiting.empty())
            waiting = n;
    }
    closedir(d);
    if (!beside)
        return false;
    if (!realThere)
        Note("resume copy: %d file(s) of %s lie beside its copy and %s cannot be read (no card): they wait", beside, m.Rom.c_str(),
             real.c_str());
    else if (carried < beside)
        Note("resume copy: %d of %d file(s) beside the copy of %s are not in %s as they are here (%s): they wait", beside - carried,
             beside, m.Rom.c_str(), real.c_str(), waiting.c_str());
    else
        Note("resume copy: the %d file(s) beside the copy of %s are in %s already, byte for byte: nothing waits", beside,
             m.Rom.c_str(), real.c_str());
    return carried < beside;
}

// everything in the folder goes: the copy, its description, the power off mark
void DropAll(const char* why)
{
    DIR* d = opendir(kDir);
    if (!d)
        return;
    unlink(kMeta);  // first: without it the copy is not used, whatever else remains
    int n = 0;
    while (dirent* e = readdir(d))
    {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        if (unlink((std::string(kDir) + "/" + e->d_name).c_str()) == 0)
            n++;
    }
    closedir(d);
    SyncDir(kDir);
    if (n)
        Note("resume copy: dropped (%s)", why);
}

// The copy described by m goes, unless files of another emulator's game still wait
// beside it (false: nothing was touched).
bool DropCopy(const Meta& m, const char* why)
{
    if (OthersFilesWait(m))
    {
        Note("resume copy: saves of %s still wait for their card beside its copy, it is left alone", m.Rom.c_str());
        return false;
    }
    DropAll(why);
    return true;
}

// the copy is whole: its file is there with the size, and when asked the CRC-32, its description gives
bool CopySound(const Meta& m, bool checkCrc)
{
    const std::string cp = CopyPath(m);
    struct stat st;
    if (stat(cp.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || (int64_t)st.st_size != m.Size)
        return false;
    uint32_t crc = 0;
    return !checkCrc || (FileCrc(cp, crc) && crc == m.Crc);
}

// the real ROM is the one that was copied (size and time; the CRC is of the copy)
bool RealUnchanged(const Meta& m)
{
    struct stat st;
    return stat(m.Rom.c_str(), &st) == 0 && (int64_t)st.st_size == m.Size && (int64_t)st.st_mtime == m.Mtime;
}

// the power off mark the home looks for (retroarch-nano lists the saves it kept in it;
// nothing of a DS game is kept here, so it is empty)
bool WriteKept()
{
    const int fd = open(kKept, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0660);
    if (fd < 0)
        return false;
    const bool ok = fsync(fd) == 0;
    close(fd);
    SyncDir(kDir);
    return ok;
}

// ---- the threads ----

// The copy and the wait for the card never take time from the game: an ordinary thread
// (the threads that make them may be real time) at the lowest priority, its reads and
// writes behind everyone else's (the service's own I/O class is real time), and where
// the cores are not alike on the slower ones, which the emulation threads leave alone.
void GoSlow(const char* name)
{
    pthread_setname_np(pthread_self(), name);
    sched_param sp {};
    sched_setscheduler(0, SCHED_OTHER, &sp);
    setpriority(PRIO_PROCESS, 0, 19);
    // ioprio_set(IOPRIO_WHO_PROCESS, this thread, the idle class)
    syscall(SYS_ioprio_set, 1, 0, 3 << 13);
    const int ncpu = (int)sysconf(_SC_NPROCESSORS_CONF);
    std::vector<long> cap((size_t)std::max(ncpu, 0), -1);
    long hi = -1;
    for (int c = 0; c < ncpu; c++)
    {
        char path[80];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", c);
        FILE* f = fopen(path, "re");
        if (!f)
            return;
        if (fscanf(f, "%ld", &cap[c]) != 1)
            cap[c] = -1;
        fclose(f);
        if (cap[c] < 0)
            return;
        hi = std::max(hi, cap[c]);
    }
    cpu_set_t set;
    CPU_ZERO(&set);
    int slow = 0;
    for (int c = 0; c < ncpu && c < CPU_SETSIZE; c++)
        if (cap[c] < hi)
        {
            CPU_SET(c, &set);
            slow++;
        }
    if (slow)
        sched_setaffinity(0, sizeof(set), &set);
}

// a session on the copy: once the card is there, is its ROM still the game that was copied
void WatchMain()
{
    GoSlow("mn-romwatch");
    // (its own copy of the description: Close() does not wait for this thread at a power off)
    Meta me;
    {
        std::lock_guard<std::mutex> lk(CurLock);
        me = Cur;
    }
    const std::string folder = FolderOf(me.Rom);
    while (!Stop.load(std::memory_order_relaxed) && access(me.Rom.c_str(), R_OK) != 0)
    {
        // its folder is there (so its storage is mounted) and the game is not: it was
        // deleted or renamed while the console was off
        if (access(folder.c_str(), R_OK) == 0 && access(me.Rom.c_str(), R_OK) != 0)
        {
            Note("resume copy: the card is here and %s is gone from its folder, the copy is dropped when the game stops",
                 me.Rom.c_str());
            Changed = true;
            return;
        }
        usleep(500000);
    }
    if (Stop.load(std::memory_order_relaxed))
        return;
    if (!RealUnchanged(me))
    {
        Note("resume copy: the card is here and %s changed while the console was off, the copy is dropped when the game stops",
             me.Rom.c_str());
        Changed = true;
    }
    else
        Note("resume copy: the card is here, %s is the game that was copied", me.Rom.c_str());
}

// a session on the real ROM: copy it
void KeepMain(const std::string rom)
{
    GoSlow("mn-romcopy");
    // A game resumed at boot from its real place (a ROM on the console's own storage is
    // never copied, but a card can be there early): nothing is copied while Android is
    // still starting, the game has little enough of the storage then. The copy starts ten
    // seconds after the boot is complete, as the boot window of the game ends.
    if (!GetPropBool("sys.boot_completed", false))
    {
        Note("resume copy: the boot is not complete, the copy waits");
        while (!Stop.load(std::memory_order_relaxed) && !GetPropBool("sys.boot_completed", false))
            usleep(500000);
        for (int i = 0; i < 100 && !Stop.load(std::memory_order_relaxed); i++)
            usleep(100000);
        if (Stop.load(std::memory_order_relaxed))
            return;
    }
    struct stat st;
    if (stat(rom.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return;
    Meta m;
    m.Rom = rom;
    m.Size = st.st_size;
    m.Mtime = st.st_mtime;
    Meta old;
    const bool haveOld = MetaRead(old);
    if (haveOld && old.Rom == m.Rom && old.Size == m.Size && old.Mtime == m.Mtime && CopySound(old, false))
    {
        // (a session on the real ROM begins: the mark of an earlier power off is old from
        // now on, as in retroarch-nano; this session's own power off writes it again)
        unlink(kKept);
        SyncDir(kDir);
        Note("resume copy: %s is kept already (%lld KB, crc %08x)", m.Rom.c_str(), (long long)(m.Size >> 10), (unsigned)old.Crc);
        std::lock_guard<std::mutex> lk(CurLock);
        Cur = old;
        return;
    }
    if (haveOld && OthersFilesWait(old))
    {
        Note("resume copy: saves of %s still wait for their card beside its copy, no new copy for now", old.Rom.c_str());
        return;
    }
    if (m.Size > BudgetBytes())
    {
        Note("resume copy: %s is %lld MB, over the %lld MB budget: not copied (the resume waits for the card)", m.Rom.c_str(),
             (long long)(m.Size >> 20), (long long)(BudgetBytes() >> 20));
        DropAll("the game is over the budget");
        return;
    }
    mkdir(kRoot, 0775);
    mkdir(kDir, 0770);
    DropAll("a new copy is made");
    struct statvfs vfs;
    if (statvfs(kDir, &vfs) != 0 || (int64_t)vfs.f_bavail * (int64_t)vfs.f_frsize < m.Size + kKeepFree)
    {
        Note("resume copy: not enough free space for %s (the resume waits for the card)", m.Rom.c_str());
        return;
    }
    const std::string cp = CopyPath(m);
    const int64_t t0 = ClockUs();
    if (!CopyFile(m.Rom, cp, m.Crc, Stop))
    {
        if (!Stop.load(std::memory_order_relaxed))
            Note("resume copy: %s could not be copied (%s)", m.Rom.c_str(), strerror(errno));
        return;
    }
    // the game on the card changed under the copy: no description, so no use
    if (!RealUnchanged(m) || !MetaWrite(m))
    {
        unlink(cp.c_str());
        Note("resume copy: %s changed while it was copied, or its description could not be written: not kept", m.Rom.c_str());
        return;
    }
    if (Stop.load(std::memory_order_relaxed))
        return;     // (the session is over: the copy is whole and described, nobody waits for more)
    {
        std::lock_guard<std::mutex> lk(CurLock);
        Cur = m;
    }
    Note("resume copy: %s kept (%lld KB, crc %08x, %.1f s)", m.Rom.c_str(), (long long)(m.Size >> 10), (unsigned)m.Crc,
         (double)(ClockUs() - t0) / 1e6);
}

// a resume is armed for this game: the setting, the home's record, its core and its ROM
bool ArmedFor(const std::string& rom)
{
    if (GetProp("persist.gammaos.nano.quick_resume") != "1" || GetProp("persist.gammaos.nano.qr_prepared") != "1" ||
        GetProp("persist.gammaos.nano.qr_core") != kCoreName)
        return false;
    std::string armed;
    if (FILE* f = fopen(kQrRomFile, "re"))
    {
        char line[4200];
        if (fgets(line, sizeof(line), f))
        {
            line[strcspn(line, "\r\n")] = '\0';
            armed = line;
        }
        fclose(f);
    }
    if (armed.empty())
        armed = GetProp("persist.gammaos.nano.qr_rom");
    if (!armed.empty() && !SameGame(armed, rom))
    {
        Note("resume copy: the resume is armed for %s, not for this game: no copy", armed.c_str());
        return false;
    }
    return true;
}

// At every start: a copy with no description (cut short, or already dropped) goes, and
// so does what a cut short write left.
void Housekeeping()
{
    DIR* d = opendir(kDir);
    if (!d)
        return;
    Meta m;
    const bool described = MetaRead(m);
    bool any = false;
    std::vector<std::string> cutShort;
    while (dirent* e = readdir(d))
    {
        const std::string n = e->d_name;
        if (n == "." || n == "..")
            continue;
        any = true;
        if (EndsWith(n, kTmpTail))
            cutShort.push_back(n);
    }
    closedir(d);
    if (!described)
    {
        if (any)
            DropAll("no description");
        return;
    }
    for (const std::string& n : cutShort)
        unlink((std::string(kDir) + "/" + n).c_str());
}

}

bool OnCopy() { return IsOnCopy; }

bool Open(const std::string& rom, std::string& file)
{
    Housekeeping();
    Meta m;
    if (!MetaRead(m) || !SameGame(m.Rom, UserDirs::BackingPath(rom)))
        return false;
    // the game itself can be read: it runs from its own place
    if (access(m.Rom.c_str(), R_OK) == 0 || access(rom.c_str(), R_OK) == 0)
        return false;
    const int64_t t0 = ClockUs();
    if (!CopySound(m, true))
    {
        Note("resume copy: the copy of %s is damaged, it is not used (the game waits for its card)", m.Rom.c_str());
        DropCopy(m, "the copy is damaged");
        return false;
    }
    Cur = m;
    IsOnCopy = true;
    file = CopyPath(m);
    Note("resume copy: %s is not readable yet, the game runs from its copy %s (%lld KB, crc %08x checked in %lld ms)",
         m.Rom.c_str(), file.c_str(), (long long)(m.Size >> 10), (unsigned)m.Crc, (long long)((ClockUs() - t0) / 1000));
    // an archive: the game unpacked from the card's file is the copy's game too
    if (RomArchive::IsArchive(file))
        RomArchive::SetStandIn(file, FileName(m.Rom), (uint64_t)m.Size, m.Mtime);
    Stop = false;
    Worker = std::thread(WatchMain);
    return true;
}

void Keep(const std::string& romAsGiven)
{
    if (IsOnCopy || Worker.joinable())
        return;
    const std::string rom = UserDirs::BackingPath(romAsGiven);
    if (rom.compare(0, strlen(kDir) + 1, std::string(kDir) + "/") == 0)
        return;
    if (!Removable(rom) || !ArmedFor(rom))
    {
        // no resume is armed for a game on a card: a copy an earlier game left has no use
        Meta m;
        if (MetaRead(m))
            DropCopy(m, "no resume is armed for it");
        return;
    }
    Cur = Meta();
    Cur.Rom = rom;
    Stop = false;
    Worker = std::thread(KeepMain, rom);
}

void Close(bool forPowerOff, bool keepForRelaunch)
{
    Stop = true;
    // A power off does not wait for the worker: at the lowest priority on a system that
    // is going down it may not get a core for seconds to see that it should stop. What
    // counts is on storage already (a copy is described last, when it is whole), so the
    // mark is written at once and the worker is left to end by itself or with the process.
    if (Worker.joinable())
    {
        if (forPowerOff)
            Worker.detach();
        else
            Worker.join();
    }
    Meta mine;
    {
        std::lock_guard<std::mutex> lk(CurLock);
        mine = Cur;
        Cur = Meta();
    }
    if (mine.Rom.empty())
        return;
    if (IsOnCopy)
    {
        if (Changed.load())
        {
            DropCopy(mine, "the game on the card is no longer the one that was copied");
            return;
        }
    }
    else
    {
        Meta m;
        if (!MetaRead(m) || m.Rom != mine.Rom)
            return;     // nothing was kept for this game
    }
    if (forPowerOff)
    {
        if (WriteKept())
            Note("resume copy: the console is powering off, the copy of %s stays for the next boot", mine.Rom.c_str());
        else
            Note("resume copy: the power off mark could not be written (%s), the next boot waits for the card", strerror(errno));
    }
    else if (keepForRelaunch)
        Note("resume copy: the game starts again, its copy stays");
    else
        DropCopy(mine, "the game was left");
}

void StartOver()
{
    Stop = true;
    if (Worker.joinable())
        Worker.join();
    std::lock_guard<std::mutex> lk(CurLock);
    Cur = Meta();
    IsOnCopy = false;
    Changed = false;
    Stop = false;
}

}
}
