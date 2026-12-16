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

#include "UserDirs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>

#include <android/log.h>

#include "NanoProps.h"

namespace MelonNano
{
namespace UserDirs
{

namespace
{

// media_rw: the owner of everything under /data/media, what the FUSE daemon expects
constexpr uid_t kMediaUid = 1023;
constexpr gid_t kMediaGid = 1023;

// where the builds before the private root kept their files
constexpr const char* kOldPrivate = "/data/local/tmp/melonds-nano";
// marks a private root that already took the old folder's records
constexpr const char* kSeedStamp = ".from_local_tmp";

std::string PrivateDir = kPrivateRoot;
std::string UserDir;        // backing path, set by Init
std::string UserSpelled;    // the configured spelling (/storage/...)
std::string Base;           // ROM file name minus its extension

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

bool IsDir(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool IsFile(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

// p is prefix itself or lies below it; *rest is where the part below starts
bool Under(const std::string& p, const char* prefix, size_t* rest = nullptr)
{
    const size_t n = strlen(prefix);
    if (p.compare(0, n, prefix) != 0 || (p.size() > n && p[n] != '/'))
        return false;
    if (rest)
        *rest = n;
    return true;
}

// The folder native code opens for a storage path. Internal storage is
// /data/media/<user> whatever Android has mounted; an SD card's /storage/<uuid> is
// /mnt/media_rw/<uuid> once vold has mounted it (until then the /storage spelling
// comes back unchanged, and the caller waits). Any other path is already one.
std::string Backing(const std::string& p)
{
    size_t n = 0;
    if (Under(p, "/sdcard", &n) || Under(p, "/storage/self/primary", &n))
        return "/data/media/0" + p.substr(n);
    if (Under(p, "/storage/emulated", &n))
    {
        const size_t userStart = n + 1;
        if (userStart >= p.size())
            return p;
        const size_t end = p.find('/', userStart);
        const std::string user = p.substr(userStart, end == std::string::npos ? std::string::npos : end - userStart);
        if (user.empty() || user.find_first_not_of("0123456789") != std::string::npos)
            return p;
        return "/data/media/" + user + (end == std::string::npos ? "" : p.substr(end));
    }
    if (Under(p, "/storage", &n) && p.size() > n + 1)
    {
        const size_t end = p.find('/', n + 1);
        const std::string vol = p.substr(n + 1, end == std::string::npos ? std::string::npos : end - n - 1);
        if (vol != "emulated" && vol != "self" && IsDir("/mnt/media_rw/" + vol))
            return "/mnt/media_rw/" + vol + (end == std::string::npos ? "" : p.substr(end));
    }
    return p;
}

// The way the user and Android spell a backing path.
std::string Spelled(const std::string& p)
{
    size_t n = 0;
    if (Under(p, "/data/media/0", &n))
        return "/storage/emulated/0" + p.substr(n);
    if (Under(p, "/mnt/media_rw", &n))
        return "/storage" + p.substr(n);
    return p;
}

// Still a /storage or /sdcard spelling after Backing(): the volume is not mounted,
// and anything written there would land in the placeholder Android mounts over.
bool NotMounted(const std::string& p)
{
    return Under(p, "/storage") || Under(p, "/sdcard");
}

std::string Trimmed(std::string p)
{
    while (p.size() > 1 && p.back() == '/')
        p.pop_back();
    return p;
}

bool CopyFile(const std::string& from, const std::string& to)
{
    const int in = open(from.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0)
        return false;
    const int out = open(to.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0660);
    if (out < 0)
    {
        close(in);
        return false;
    }
    char buf[64 * 1024];
    bool ok = true;
    for (;;)
    {
        const ssize_t got = read(in, buf, sizeof(buf));
        if (got == 0)
            break;
        if (got < 0)
        {
            if (errno == EINTR)
                continue;
            ok = false;
            break;
        }
        for (ssize_t done = 0; done < got;)
        {
            const ssize_t put = write(out, buf + done, (size_t)(got - done));
            if (put < 0 && errno == EINTR)
                continue;
            if (put <= 0)
            {
                ok = false;
                break;
            }
            done += put;
        }
        if (!ok)
            break;
    }
    if (ok && fsync(out) != 0)
        ok = false;
    if (close(out) != 0)
        ok = false;
    close(in);
    if (!ok)
        unlink(to.c_str());
    return ok;
}

// Moves a file, across file systems too (the ROM on an SD card, the folder on
// internal storage): a rename when it can, else a copy under a temporary name,
// synced, renamed into place, and then the source removed. Never replaces an
// existing destination (nothing else writes the user folder while a game starts).
// "moved", "copied" (the source could not be removed and stays) or "" when nothing
// changed (errno says why).
std::string MoveFile(const std::string& from, const std::string& to)
{
    if (access(to.c_str(), F_OK) == 0)
    {
        errno = EEXIST;
        return "";
    }
    if (rename(from.c_str(), to.c_str()) == 0)
        return "moved";
    // another file system (EXDEV), or a source folder we may read but not change
    const std::string tmp = to + ".part";
    if (!CopyFile(from, tmp))
        return "";
    if (rename(tmp.c_str(), to.c_str()) != 0)
    {
        const int err = errno;
        unlink(tmp.c_str());
        errno = err;
        return "";
    }
    return unlink(from.c_str()) == 0 ? "moved" : "copied";
}

void FixTree(const std::string& p, int depth)
{
    FixMedia(p);
    struct stat st;
    if (depth <= 0 || lstat(p.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
        return;
    DIR* d = opendir(p.c_str());
    if (!d)
        return;
    while (dirent* e = readdir(d))
    {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        FixTree(p + "/" + e->d_name, depth - 1);
    }
    closedir(d);
}

// The private root, and once the records the old folder held (the pipeline cache, the
// per-game warm and card records, the resident pages). They are copied, not moved:
// older test builds still run against the old folder.
bool SeedPrivate()
{
    if (!MakeDirs(PrivateDir) || !MakeDirs(PrivateDir + "/gpu_drivers"))
        return false;
    const std::string stamp = PrivateDir + "/" + kSeedStamp;
    if (IsFile(stamp))
        return true;
    int copied = 0;
    if (DIR* d = opendir(kOldPrivate))
    {
        while (dirent* e = readdir(d))
        {
            const std::string name = e->d_name;
            const std::string from = std::string(kOldPrivate) + "/" + name;
            const std::string to = PrivateDir + "/" + name;
            if (name[0] == '.' || !IsFile(from) || access(to.c_str(), F_OK) == 0)
                continue;
            if (CopyFile(from, to + ".part") && rename((to + ".part").c_str(), to.c_str()) == 0)
                copied++;
        }
        closedir(d);
    }
    if (copied)
        Note("folders: %d records of %s copied into %s", copied, kOldPrivate, PrivateDir.c_str());
    if (FILE* f = fopen(stamp.c_str(), "w"))
        fclose(f);
    return true;
}

}

InitResult Init(const std::string& romPath, int waitMs, const std::string& userFolderOverride)
{
    // this game's name for its files
    const size_t slash = romPath.find_last_of('/');
    Base = romPath.substr(slash == std::string::npos ? 0 : slash + 1);
    const size_t dot = Base.find_last_of('.');
    if (dot != std::string::npos && dot > 0)
        Base.resize(dot);

    SeedPrivate();

    // the user folder: the override, else an absolute prop value, else the default
    std::string want = userFolderOverride;
    if (want.empty())
    {
        want = GetProp(kDataDirProp, "");
        if (want.empty() || want[0] != '/')
            want = kUserDefault;
    }
    want = Trimmed(want);
    UserSpelled = want;
    std::string dir = Backing(want);
    for (int waited = 0; NotMounted(dir) && waited < waitMs; waited += 100)
    {
        usleep(100 * 1000);
        dir = Backing(want);
    }
    if (NotMounted(dir))
    {
        UserDir.clear();
        Note("folders: the user folder %s is on storage that is not mounted", want.c_str());
        return InitResult::UserFolderUnreachable;
    }
    UserDir = dir;
    for (const std::string& sub : {std::string(), std::string("/saves"), std::string("/savestates"),
                                   std::string("/cheats"), std::string("/overrides"), std::string("/gpu_drivers")})
    {
        if (!MakeDirs(UserDir + sub))
        {
            Note("folders: could not create %s%s: %s", UserDir.c_str(), sub.c_str(), strerror(errno));
            return InitResult::CannotCreate;
        }
    }
    Note("folders: user %s (set as %s), private %s, game \"%s\"", UserDir.c_str(), want.c_str(),
         PrivateDir.c_str(), Base.c_str());
    return InitResult::Ok;
}

const std::string& PrivateRoot() { return PrivateDir; }
const std::string& UserFolder() { return UserDir; }

std::string UserFolderShown()
{
    return UserDir.empty() ? UserSpelled : Spelled(UserDir);
}

std::string SavesDir() { return UserDir + "/saves"; }
std::string StatesDir() { return UserDir + "/savestates"; }
std::string CheatsDir() { return UserDir + "/cheats"; }
std::string OverridesDir() { return UserDir + "/overrides"; }
std::string GpuDriversDir() { return UserDir + "/gpu_drivers"; }

const std::string& RomBase() { return Base; }
std::string SavePath() { return GameFile(SavesDir(), ".sav"); }
std::string OverridePath() { return GameFile(OverridesDir(), ".cfg"); }

std::string SlotPath(int slot)
{
    if (slot < 0 || slot >= kSlots)
        return "";
    return GameFile(StatesDir(), "_" + std::to_string(slot) + ".mst");
}

std::string ThumbPath(int slot)
{
    if (slot < 0 || slot >= kSlots)
        return "";
    return GameFile(StatesDir(), "_" + std::to_string(slot) + ".png");
}

std::string GameFile(const std::string& dir, const std::string& suffix)
{
    return dir + "/" + Base + suffix;
}

std::string PrivateFile(const std::string& name)
{
    return PrivateDir + "/" + name;
}

std::string BackingPath(const std::string& path)
{
    return Backing(path);
}

void FixMedia(const std::string& path)
{
    // an SD card's file system has no owners; the private root and the rest are ours
    if (!Under(path, "/data/media"))
        return;
    struct stat st;
    if (lstat(path.c_str(), &st) != 0 || S_ISLNK(st.st_mode))
        return;
    if (st.st_uid != kMediaUid || st.st_gid != kMediaGid)
        lchown(path.c_str(), kMediaUid, kMediaGid);
    const mode_t want = S_ISDIR(st.st_mode) ? 0770 : 0660;
    if ((st.st_mode & 07777) != want)
        chmod(path.c_str(), want);
}

bool MakeDirs(const std::string& dir)
{
    if (dir.empty())
        return false;
    if (IsDir(dir))
        return true;
    for (size_t pos = 1;; pos++)
    {
        pos = dir.find('/', pos);
        const std::string part = dir.substr(0, pos);
        if (!IsDir(part))
        {
            if (mkdir(part.c_str(), 0770) != 0 && errno != EEXIST)
                return false;
            FixMedia(part);
        }
        if (pos == std::string::npos)
            break;
    }
    return IsDir(dir);
}

void FixUserFolder()
{
    if (UserDir.empty())
        return;
    // only what melonds-nano keeps there: the folder may be one the user also uses for
    // other things (even the root of the storage), which is not ours to walk
    FixMedia(UserDir);
    for (const char* sub : {"saves", "savestates", "cheats", "overrides", "gpu_drivers"})
        FixTree(UserDir + "/" + sub, 4);
}

namespace
{

// A save another DS emulator wrote as <game>.dsv: the cartridge's save memory followed by
// a text footer that starts with a "snip above here" line. What is before the footer is
// the same raw save melonds-nano keeps as .sav. Written to `to` (which must not exist);
// the .dsv itself stays where it is, the other emulator may still use it.
// "" on failure (errno set), else how many bytes of save were taken, as text.
std::string ImportDsv(const std::string& from, const std::string& to)
{
    if (access(to.c_str(), F_OK) == 0)
    {
        errno = EEXIST;
        return "";
    }
    FILE* f = fopen(from.c_str(), "rbe");
    if (!f)
        return "";
    std::string data;
    char buf[65536];
    size_t n;
    // (the largest DS save is 128 MB of NAND; nothing larger is a save)
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && data.size() <= (size_t)130 << 20)
        data.append(buf, n);
    const bool bad = ferror(f) != 0;
    fclose(f);
    if (bad || data.empty() || data.size() > (size_t)130 << 20)
    {
        errno = bad ? EIO : EINVAL;
        return "";
    }
    // the footer is short and at the very end: looked for in the last kilobyte only, so
    // save data that happens to hold the same bytes is never cut
    static const char kMark[] = "|<--Snip above here";
    const size_t tailFrom = data.size() > 1024 ? data.size() - 1024 : 0;
    const size_t mark = data.find(kMark, tailFrom);
    if (mark != std::string::npos)
        data.resize(mark);
    if (data.empty())
    {
        errno = EINVAL;
        return "";
    }
    const std::string tmp = to + ".part";
    FILE* o = fopen(tmp.c_str(), "wbe");
    if (!o)
        return "";
    const bool wrote = fwrite(data.data(), 1, data.size(), o) == data.size();
    const bool flushed = fflush(o) == 0 && fsync(fileno(o)) == 0;
    const int err = errno;
    fclose(o);
    if (!wrote || !flushed || rename(tmp.c_str(), to.c_str()) != 0)
    {
        const int e = (!wrote || !flushed) ? err : errno;
        unlink(tmp.c_str());
        errno = e;
        return "";
    }
    return std::to_string(data.size());
}

}

std::string MoveOldSave(const std::string& romPath)
{
    if (UserDir.empty() || Base.empty())
        return "";
    const std::string to = SavePath();
    // next to the ROM (<rom minus extension>.sav), then the copy the earlier builds
    // kept when the ROM folder was read only
    std::string nextToRom = romPath;
    const size_t slash = nextToRom.find_last_of('/');
    const size_t dot = nextToRom.find_last_of('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash + 1))
        nextToRom.resize(dot);
    nextToRom += ".sav";
    const std::string oldCopy = std::string(kOldPrivate) + "/saves/" + Base + ".sav";

    std::string what;
    for (const std::string& from : {nextToRom, oldCopy})
    {
        if (!IsFile(from) || from == to)
            continue;
        if (IsFile(to))
        {
            const std::string line = "save: " + from + " left where it is, " + to + " already exists";
            Note("%s", line.c_str());
            if (what.empty())
                what = line;
            continue;
        }
        const std::string done = MoveFile(from, to);
        if (done.empty())
        {
            const std::string line = "save: could not move " + from + " to " + to + ": " + strerror(errno);
            Note("%s", line.c_str());
            if (what.empty())
                what = line;
            continue;
        }
        FixMedia(to);
        const std::string line = "save: " + from + " " + done + " to " + to +
                                 (done == "copied" ? " (the original could not be removed and stays)" : "");
        Note("%s", line.c_str());
        what = line;
    }
    // A .dsv of another emulator, next to the ROM or dropped into the saves folder: taken
    // as this game's save when melonds-nano has none yet. With a save of our own already
    // there it is left alone, the player's progress here is never replaced.
    std::string dsvNextToRom = nextToRom;
    dsvNextToRom.replace(dsvNextToRom.size() - 4, 4, ".dsv");
    const std::string dsvInSaves = to.substr(0, to.size() - 4) + ".dsv";
    for (const std::string& from : {dsvInSaves, dsvNextToRom})
    {
        if (!IsFile(from))
            continue;
        if (IsFile(to))
        {
            const std::string line = "save: " + from + " not imported, " + to + " already exists (remove it to import)";
            Note("%s", line.c_str());
            if (what.empty())
                what = line;
            continue;
        }
        const std::string bytes = ImportDsv(from, to);
        if (bytes.empty())
        {
            const std::string line = "save: could not import " + from + ": " + strerror(errno);
            Note("%s", line.c_str());
            if (what.empty())
                what = line;
            continue;
        }
        FixMedia(to);
        const std::string line = "save: " + from + " imported as " + to + " (" + bytes + " bytes)";
        Note("%s", line.c_str());
        what = line;
    }
    return what;
}

}
}
