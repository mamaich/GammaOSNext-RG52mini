/*
 * Copyright (C) 2026 GammaOS
 *
 * See NanoResumeCopy.h. The folder, the description file and the copy's rules are those of
 * retroarch-nano's nano_resume_cache; the part that carries saves between folders is not here
 * because drastic-nano keeps none beside the ROM.
 */

#define LOG_TAG "DrasticNano"

#include "NanoResumeCopy.h"

#include <zlib.h>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <cutils/properties.h>
#include <utils/Log.h>

namespace android {
namespace drastic_resume {

namespace {

constexpr const char* kCacheRoot = "/data/system/nano_cache";
constexpr const char* kCacheDir  = "/data/system/nano_cache/qr";
constexpr const char* kMetaFile  = "/data/system/nano_cache/qr/meta";
constexpr const char* kKeptFile  = "/data/system/nano_cache/qr/kept";
// the largest ROM that is kept (persist.gammaos.nano.qr_cache_max_mb sets another), and the
// space the copy must leave free on /data
constexpr int64_t kBudgetMb = 1024;
constexpr int64_t kKeepFree = (int64_t)2 << 30;
// The copy starts this long into the session: the game's own start has the storage to itself,
// and a game that is only opened for a moment is not copied.
constexpr int kCopyDelayMs = 15000;

struct Meta {
    std::string rom;      // the game's own path
    int64_t size = 0;
    int64_t mtime = 0;
    uint32_t crc = 0;
};

Meta sMeta;                          // the copy this session runs on or keeps
std::string sRom;                    // the game of this session, in its own place
bool sOnCopy = false;                // the session runs on the copy
std::atomic<bool> sChanged{false};   // the real ROM turned out to differ from the copy
std::atomic<bool> sStop{false};
std::atomic<bool> sHurry{false};     // power off: the copy goes on at full speed
std::atomic<bool> sCopying{false};   // the worker is writing the copy right now
std::thread sWorker;

int64_t budgetBytes() {
    char v[PROPERTY_VALUE_MAX] = {};
    int64_t mb = kBudgetMb;
    if (property_get("persist.gammaos.nano.qr_cache_max_mb", v, "") > 0 && atoll(v) >= 0) mb = atoll(v);
    return mb << 20;
}

std::string baseName(const std::string& path) {
    const size_t s = path.rfind('/');
    return s == std::string::npos ? path : path.substr(s + 1);
}

std::string dirOf(const std::string& path) {
    const size_t s = path.rfind('/');
    return s == std::string::npos ? std::string(".") : (s == 0 ? std::string("/") : path.substr(0, s));
}

std::string copyPathOf(const Meta& m) { return std::string(kCacheDir) + "/" + baseName(m.rom); }

bool inCacheDir(const std::string& path) {
    const std::string pre = std::string(kCacheDir) + "/";
    return path.compare(0, pre.size(), pre) == 0;
}

bool endsWith(const std::string& s, const char* tail) {
    const size_t n = strlen(tail);
    return s.size() > n && s.compare(s.size() - n, n, tail) == 0;
}

// The path native code opens a card's file through, whether or not the card is mounted (the
// home hands over /storage/<volume>/... while the volume's folder is not there yet, and
// /mnt/media_rw/<volume>/... once it is: one game, two spellings).
std::string backingForm(const std::string& p) {
    if (p.compare(0, 9, "/storage/") != 0) return p;
    const size_t slash = p.find('/', 9);
    const std::string vol = p.substr(9, slash == std::string::npos ? std::string::npos : slash - 9);
    if (vol.empty() || vol == "emulated" || vol == "self") return p;
    return "/mnt/media_rw/" + vol + (slash == std::string::npos ? std::string() : p.substr(slash));
}

bool removable(const std::string& path) { return path.compare(0, 14, "/mnt/media_rw/") == 0; }

void syncDir(const char* dir) {
    const int fd = ::open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        fsync(fd);
        ::close(fd);
    }
}

// The worker never competes with the game: the process's threads inherit the render thread's
// real-time class and the service's real-time I/O class, so both are given up here.
void goSlow() {
    pthread_setname_np(pthread_self(), "dn-resume-copy");
    sched_param sp = {};
    sched_setscheduler(0, SCHED_OTHER, &sp);
    setpriority(PRIO_PROCESS, 0, 19);
    // ioprio_set(IOPRIO_WHO_PROCESS, this thread, idle class)
    syscall(SYS_ioprio_set, 1, 0, (3 << 13) | 7);
}

// Sleeps in short steps so a stop is noticed at once. False when stopped.
bool napMs(int ms) {
    for (int left = ms; left > 0 && !sStop.load(std::memory_order_acquire); left -= 100) usleep(100 * 1000);
    return !sStop.load(std::memory_order_acquire);
}

bool fileCrc(const std::string& path, uint32_t* crc) {
    std::vector<unsigned char> buf((size_t)1 << 20);
    uint32_t c = (uint32_t)crc32(0L, Z_NULL, 0);
    ssize_t n = -1;
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        while ((n = read(fd, buf.data(), buf.size())) > 0) c = (uint32_t)crc32(c, buf.data(), (uInt)n);
        ::close(fd);
    }
    *crc = c;
    return n == 0;
}

// ---- the description ----

bool metaRead(Meta* m) {
    *m = Meta();
    FILE* f = fopen(kMetaFile, "re");
    if (!f) return false;
    char line[4200];
    bool ok = false;
    if (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        m->rom = line;
        long long size = 0, mtime = 0;
        unsigned crc = 0;
        char word[16] = {};
        if (fgets(line, sizeof(line), f) &&
            sscanf(line, "%lld %lld %x %15s", &size, &mtime, &crc, word) == 4 &&
            !strcmp(word, "complete") && !m->rom.empty() && m->rom[0] == '/') {
            m->size = size;
            m->mtime = mtime;
            m->crc = crc;
            ok = true;
        }
    }
    fclose(f);
    return ok;
}

bool metaWrite(const Meta& m) {
    const std::string tmp = std::string(kMetaFile) + ".qr-tmp";
    FILE* f = fopen(tmp.c_str(), "we");
    if (!f) return false;
    bool ok = fprintf(f, "%s\n%lld %lld %08x complete\n", m.rom.c_str(), (long long)m.size,
                      (long long)m.mtime, (unsigned)m.crc) > 0;
    ok = fflush(f) == 0 && fsync(fileno(f)) == 0 && ok;
    fclose(f);
    if (ok) ok = rename(tmp.c_str(), kMetaFile) == 0;
    if (!ok) unlink(tmp.c_str());
    syncDir(kCacheDir);
    return ok;
}

// ---- what another emulator may have left in the folder ----

// retroarch-nano keeps a game's saves and states beside its copy and lists them in "kept" as
// "<time> <name>" when the console powers off. A file there that the list does not have with
// that time was written by a session on the copy and has not reached the game's own folder
// yet: retroarch-nano carries it over at its next start, and until then the folder is not ours
// to empty.
bool keptTime(const std::string& name, int64_t* t) {
    FILE* f = fopen(kKeptFile, "re");
    if (!f) return false;
    char line[4400];
    bool found = false;
    while (!found && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char* sp = strchr(line, ' ');
        if (sp && name == sp + 1) {
            *t = atoll(line);
            found = true;
        }
    }
    fclose(f);
    return found;
}

// Two files hold the same bytes (sizes first; a save or a state is a few megabytes at most).
bool sameContent(const std::string& a, const std::string& b) {
    struct stat sa {}, sb {};
    if (stat(a.c_str(), &sa) != 0 || stat(b.c_str(), &sb) != 0 || !S_ISREG(sb.st_mode) || sa.st_size != sb.st_size)
        return false;
    const int fa = ::open(a.c_str(), O_RDONLY | O_CLOEXEC), fb = ::open(b.c_str(), O_RDONLY | O_CLOEXEC);
    bool same = fa >= 0 && fb >= 0;
    std::vector<unsigned char> ba((size_t)1 << 16), bb((size_t)1 << 16);
    while (same) {
        const ssize_t na = read(fa, ba.data(), ba.size());
        if (na <= 0) { same = na == 0; break; }
        ssize_t got = 0;
        while (got < na) {
            const ssize_t nb = read(fb, bb.data() + got, (size_t)(na - got));
            if (nb <= 0) break;
            got += nb;
        }
        same = got == na && memcmp(ba.data(), bb.data(), (size_t)na) == 0;
    }
    if (fa >= 0) ::close(fa);
    if (fb >= 0) ::close(fb);
    return same;
}

// Files in the folder other than the copy, its description and the "kept" list. waiting: only
// those that still have to be carried to their game's folder: not the ones "kept" lists with
// their time, and not the ones the game's own folder (when its card is mounted) already holds
// byte for byte, as after a session on the copy that was killed once its saves had been
// carried. carried, when asked for, receives how many were found there that way. Nothing is
// ever written to the game's folder from here.
int otherFiles(const Meta& m, bool waiting, int* carried = nullptr) {
    DIR* d = opendir(kCacheDir);
    if (!d) return 0;
    const std::string romName = baseName(m.rom);
    const std::string realDir = dirOf(m.rom);
    const bool realThere = waiting && access(realDir.c_str(), R_OK) == 0;
    int n = 0;
    while (struct dirent* e = readdir(d)) {
        const std::string name = e->d_name;
        if (name == "." || name == ".." || name == "meta" || name == "kept" || name == romName ||
            endsWith(name, ".qr-tmp"))
            continue;
        struct stat st {};
        if (stat((std::string(kCacheDir) + "/" + name).c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        int64_t t = 0;
        if (waiting && keptTime(name, &t) && t == (int64_t)st.st_mtime) continue;
        if (realThere && sameContent(std::string(kCacheDir) + "/" + name, realDir + "/" + name)) {
            if (carried) (*carried)++;
            continue;
        }
        n++;
    }
    closedir(d);
    return n;
}

// Everything in the folder goes: the copy, its description, the list. Not when saves of a
// RetroArch session still wait in it (false).
bool dropAll(const char* why) {
    Meta m;
    if (metaRead(&m)) {
        int carried = 0;
        const int waiting = otherFiles(m, true, &carried);
        if (waiting > 0) {
            const bool realThere = access(dirOf(m.rom).c_str(), R_OK) == 0;
            ALOGW("resume copy: %d save file(s) of %s beside its copy %s, the folder is left alone (%s)",
                  waiting, m.rom.c_str(),
                  realThere ? "are missing from the game's folder or differ from the ones there"
                            : "still wait for their card (the game's folder cannot be read)",
                  why);
            return false;
        }
        if (carried > 0)
            ALOGI("resume copy: the %d save file(s) beside the copy of %s are in the game's folder already, byte for byte",
                  carried, m.rom.c_str());
    }
    DIR* d = opendir(kCacheDir);
    if (!d) return true;
    unlink(kMetaFile);   // first: without it the copy is not used, whatever else remains
    int n = 0;
    while (struct dirent* e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (unlink((std::string(kCacheDir) + "/" + e->d_name).c_str()) == 0) n++;
    }
    closedir(d);
    syncDir(kCacheDir);
    if (n) ALOGI("resume copy: dropped (%s)", why);
    return true;
}

// ---- the copy ----

// The copy is whole: its file is there with the size and, when asked, the CRC-32 its
// description gives.
bool copySound(const Meta& m, bool checkCrc) {
    struct stat st {};
    const std::string cp = copyPathOf(m);
    if (stat(cp.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || (int64_t)st.st_size != m.size) return false;
    uint32_t crc = 0;
    return !checkCrc || (fileCrc(cp, &crc) && crc == m.crc);
}

// The real ROM is the one that was copied (size and time; the CRC is of the copy).
bool realUnchanged(const Meta& m) {
    struct stat st {};
    return stat(m.rom.c_str(), &st) == 0 && (int64_t)st.st_size == m.size && (int64_t)st.st_mtime == m.mtime;
}

// src to dst through a temporary file that is synced, given src's time and renamed over dst.
// Slow on purpose while the game runs (about 50 MB/s at most, written out and dropped from the
// page cache as it goes so the game's own pages stay); sHurry lifts the limit.
bool copyRom(const std::string& src, const std::string& dst, uint32_t* crc) {
    constexpr size_t kChunk = (size_t)1 << 20;
    constexpr off_t kFlushEvery = (off_t)16 << 20;
    const std::string tmp = dst + ".qr-tmp";
    const int in = ::open(src.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0) return false;
    struct stat st {};
    int out = -1;
    if (fstat(in, &st) != 0 || (out = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0660)) < 0) {
        ::close(in);
        return false;
    }
    std::vector<unsigned char> buf(kChunk);
    uint32_t c = (uint32_t)crc32(0L, Z_NULL, 0);
    off_t done = 0, flushed = 0;
    ssize_t n = 0;
    while ((n = read(in, buf.data(), kChunk)) > 0) {
        if (sStop.load(std::memory_order_acquire) || write(out, buf.data(), (size_t)n) != n) {
            n = -1;
            break;
        }
        c = (uint32_t)crc32(c, buf.data(), (uInt)n);
        done += n;
        if (done - flushed >= kFlushEvery) {
            fdatasync(out);
            posix_fadvise(out, 0, done, POSIX_FADV_DONTNEED);
            posix_fadvise(in, 0, done, POSIX_FADV_DONTNEED);
            flushed = done;
        }
        if (!sHurry.load(std::memory_order_acquire)) usleep(20000);
    }
    bool ok = n == 0 && fsync(out) == 0;
    ::close(in);
    const struct timespec times[2] = {st.st_atim, st.st_mtim};
    futimens(out, times);
    ::close(out);
    if (ok) ok = rename(tmp.c_str(), dst.c_str()) == 0;
    if (!ok) unlink(tmp.c_str());
    else *crc = c;
    return ok;
}

// ---- the resume record ----

bool resumeArmed() {
    return property_get_bool("persist.gammaos.nano.quick_resume", false) &&
           property_get_bool("persist.gammaos.nano.qr_prepared", false);
}

// Quick Resume is on and armed for this game in this emulator.
bool resumeArmedFor(const std::string& rom) {
    if (!resumeArmed()) return false;
    char core[PROPERTY_VALUE_MAX] = {};
    property_get("persist.gammaos.nano.qr_core", core, "");
    if (strcmp(core, "drastic") != 0) return false;
    char line[4200] = {};
    if (FILE* f = fopen("/data/system/nano_qr_rom.txt", "re")) {
        if (!fgets(line, sizeof(line), f)) line[0] = '\0';
        fclose(f);
    }
    line[strcspn(line, "\r\n")] = '\0';
    // (the letters' case aside: a card's file system does not tell two spellings apart)
    return !line[0] || !strcasecmp(backingForm(line).c_str(), rom.c_str());
}

// ---- the workers ----

// A session on the copy: once the card is there, check the game on it against the description.
void watchMain() {
    goSlow();
    const std::string dir = dirOf(sMeta.rom);
    while (access(sMeta.rom.c_str(), R_OK) != 0) {
        // its folder is there (so its storage is mounted) and the game is not: it was deleted
        // or renamed while the console was off
        if (access(dir.c_str(), R_OK) == 0 && access(sMeta.rom.c_str(), R_OK) != 0) {
            ALOGW("resume copy: the card is here and %s is gone from its folder, the copy is dropped when the game stops",
                  sMeta.rom.c_str());
            sChanged.store(true, std::memory_order_release);
            return;
        }
        if (!napMs(500)) return;
    }
    if (!realUnchanged(sMeta)) {
        ALOGW("resume copy: the card is here and %s changed while the console was off, the copy is dropped when the game stops",
              sMeta.rom.c_str());
        sChanged.store(true, std::memory_order_release);
    } else {
        ALOGI("resume copy: the card is here, %s is the game that was copied", sMeta.rom.c_str());
    }
}

// A session on the real ROM: copy it.
void keepMain() {
    goSlow();
    // A session that started while Android was still booting (a game resumed at boot): the
    // game shares the processor and the storage with every boot service until ten seconds
    // after the boot completes, and the copy stays out of that.
    if (!property_get_bool("sys.boot_completed", false)) {
        while (!property_get_bool("sys.boot_completed", false))
            if (!napMs(500)) return;
        if (!napMs(10000)) return;
        ALOGI("resume copy: the boot window is over, the copy may start");
    }
    if (!napMs(kCopyDelayMs)) return;
    // Armed for this game by the home at launch. A launch that armed nothing counts too while
    // Quick Resume is on: drastic-nano arms the resume of the running game itself when the
    // console powers off, so this is the game the next boot starts.
    const bool quickResume = property_get_bool("persist.gammaos.nano.quick_resume", false);
    const bool armedHere = resumeArmedFor(sRom) || (quickResume && !resumeArmed());
    if (!armedHere || !removable(sRom)) {
        // No copy is made for this session. One an earlier game left has no use unless a resume
        // of that other game is still armed.
        Meta old;
        if (metaRead(&old) && (armedHere || !resumeArmed())) dropAll("no resume is armed for it");
        return;
    }
    struct stat st {};
    if (stat(sRom.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return;
    Meta m;
    m.rom = sRom;
    m.size = st.st_size;
    m.mtime = st.st_mtime;
    if (m.size > budgetBytes()) {
        ALOGI("resume copy: %s is %lld MB, over the %lld MB budget: not copied (the resume waits for the card)",
              m.rom.c_str(), (long long)(m.size >> 20), (long long)(budgetBytes() >> 20));
        dropAll("the game is over the budget");
        return;
    }
    mkdir(kCacheRoot, 0775);
    mkdir(kCacheDir, 0770);
    {
        Meta old;
        if (metaRead(&old) && old.rom == m.rom && old.size == m.size && old.mtime == m.mtime &&
            copySound(old, false)) {
            // Current already. A session on the real ROM begins: the "kept" mark of an earlier
            // power off is old from now on (it stays with files another emulator listed in it).
            if (otherFiles(old, false) == 0) unlink(kKeptFile);
            sMeta = old;
            ALOGI("resume copy: the copy of %s is current", m.rom.c_str());
            return;
        }
    }
    if (!dropAll("another game is armed")) return;
    struct statvfs vfs {};
    if (statvfs(kCacheDir, &vfs) != 0 || (int64_t)vfs.f_bavail * (int64_t)vfs.f_frsize < m.size + kKeepFree) {
        ALOGI("resume copy: not enough free space for %s (the resume waits for the card)", m.rom.c_str());
        return;
    }
    const std::string cp = copyPathOf(m);
    struct timespec t0 {};
    clock_gettime(CLOCK_MONOTONIC, &t0);
    sCopying.store(true, std::memory_order_release);
    const bool copied = copyRom(m.rom, cp, &m.crc);
    sCopying.store(false, std::memory_order_release);
    if (!copied) {
        if (!sStop.load(std::memory_order_acquire))
            ALOGW("resume copy: %s could not be copied (%s)", m.rom.c_str(), strerror(errno));
        else
            ALOGI("resume copy: the copy of %s was not finished when the game stopped", m.rom.c_str());
        return;
    }
    // the game on the card changed under the copy: no description, so no use
    if (!realUnchanged(m) || !metaWrite(m)) {
        unlink(cp.c_str());
        return;
    }
    sMeta = m;
    struct timespec t1 {};
    clock_gettime(CLOCK_MONOTONIC, &t1);
    ALOGI("resume copy: %s kept (%lld KB, crc %08x, %.1f s)", m.rom.c_str(), (long long)(m.size >> 10),
          (unsigned)m.crc, (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9);
}

void stopWorker() {
    sStop.store(true, std::memory_order_release);
    if (sWorker.joinable()) sWorker.join();
}

}  // namespace

void housekeeping() {
    if (access(kCacheDir, R_OK) != 0) return;
    Meta m;
    if (metaRead(&m)) return;
    // no description: a copy cut short, or one already dropped. Nothing of it is used.
    bool any = false;
    if (DIR* d = opendir(kCacheDir)) {
        while (struct dirent* e = readdir(d))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) any = true;
        closedir(d);
    }
    if (any) dropAll("no description");
}

std::string open(const std::string& rom) {
    Meta m;
    if (!metaRead(&m)) return {};
    // the home's own spelling of the game, or the copy's path itself
    const bool wanted = !strcasecmp(m.rom.c_str(), backingForm(rom).c_str()) ||
                        (inCacheDir(rom) && !strcasecmp(baseName(rom).c_str(), baseName(m.rom).c_str()));
    if (!wanted) return {};
    if (access(m.rom.c_str(), R_OK) == 0) return {};   // the game itself can be read: run it from its own place
    struct timespec t0 {};
    clock_gettime(CLOCK_MONOTONIC, &t0);
    if (!copySound(m, true)) {
        ALOGW("resume copy: the copy of %s is damaged, it is not used", m.rom.c_str());
        dropAll("the copy is damaged");
        return {};
    }
    struct timespec t1 {};
    clock_gettime(CLOCK_MONOTONIC, &t1);
    sMeta = m;
    sRom = m.rom;
    sOnCopy = true;
    ALOGI("resume copy: %s is not readable yet, the game runs on its copy (%lld KB checked in %.2f s)",
          m.rom.c_str(), (long long)(m.size >> 10),
          (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9);
    sStop.store(false, std::memory_order_release);
    sWorker = std::thread(watchMain);
    return copyPathOf(m);
}

bool onCopy() { return sOnCopy; }

const std::string& gamePath() {
    static const std::string none;
    return sOnCopy ? sMeta.rom : none;
}

void keep(const std::string& rom) {
    if (sOnCopy || sWorker.joinable()) return;
    const std::string own = backingForm(rom);
    if (inCacheDir(own)) return;
    sRom = own;
    sStop.store(false, std::memory_order_release);
    sWorker = std::thread(keepMain);
}

void stop() { stopWorker(); }

void close(Stop how, int hurryMs) {
    // A power off with the copy half written: it may finish, at full speed, within the time
    // the caller allows. The next boot then has it.
    if (how == Stop::PowerOff && sCopying.load(std::memory_order_acquire) && hurryMs > 0) {
        sHurry.store(true, std::memory_order_release);
        for (int waited = 0; waited < hurryMs && sCopying.load(std::memory_order_acquire); waited += 50) usleep(50 * 1000);
    }
    stopWorker();
    if (sRom.empty() || how == Stop::Relaunch) return;
    Meta m;
    if (!metaRead(&m) || strcasecmp(m.rom.c_str(), sRom.c_str()) != 0) return;   // nothing is kept for this game
    if (sOnCopy && sChanged.load(std::memory_order_acquire)) {
        dropAll("the game on the card is no longer the one that was copied");
        return;
    }
    if (how == Stop::PowerOff && property_get_bool("persist.gammaos.nano.quick_resume", false)) {
        // The home starts a game on its copy only with this mark beside it (for RetroArch it
        // lists the saves kept with the copy; drastic-nano's are in the user folder, so its
        // own mark lists nothing). One another emulator wrote for this same ROM stays.
        if (access(kKeptFile, F_OK) != 0) {
            const std::string tmp = std::string(kKeptFile) + ".qr-tmp";
            const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0660);
            if (fd >= 0) {
                fsync(fd);
                ::close(fd);
                if (rename(tmp.c_str(), kKeptFile) != 0) unlink(tmp.c_str());
            }
            syncDir(kCacheDir);
        }
        ALOGI("resume copy: the copy of %s stays for the next boot", m.rom.c_str());
        return;
    }
    dropAll("the game was left");
}

}  // namespace drastic_resume
}  // namespace android
