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

#include "RomArchive.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <map>

#ifdef __ANDROID__
#include <android/log.h>
#endif

#include "ArchiveRead.h"

namespace MelonNano
{
namespace RomArchive
{

namespace
{

constexpr const char* kRecordHead = "melonds-nano unpacked rom 1";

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
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_INFO, "melonds-nano", line);
#endif
}

double Mb(uint64_t bytes) { return (double)bytes / (1024.0 * 1024.0); }

bool EndsWithNoCase(const std::string& s, const char* tail)
{
    const size_t n = strlen(tail);
    return s.size() >= n && strcasecmp(s.c_str() + s.size() - n, tail) == 0;
}

// the file name without its folders (either slash)
std::string FileName(const std::string& path)
{
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// the file name without its last extension
std::string BaseName(const std::string& path)
{
    std::string name = FileName(path);
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0)
        name.resize(dot);
    return name;
}

bool IsRomName(const std::string& name)
{
    // a macOS archive's resource forks: "__MACOSX/..." and "._Game.nds"
    if (name.compare(0, 9, "__MACOSX/") == 0 || FileName(name).compare(0, 2, "._") == 0)
        return false;
    for (const char* ext : {".nds", ".dsi", ".srl", ".ids", ".app"})
        if (EndsWithNoCase(name, ext))
            return true;
    return false;
}

// Nintendo's own download layout of a DSiWare title: the content named by its ID,
// eight hex digits and no extension ("00000001"), next to the title metadata, "tmd"
// or "tmd.<version>"
bool IsContentName(const std::string& name)
{
    const std::string n = FileName(name);
    if (n.size() != 8 || name.compare(0, 9, "__MACOSX/") == 0)
        return false;
    for (char c : n)
        if (!isxdigit((unsigned char)c))
            return false;
    return true;
}

// the version of a "tmd.<n>" (0 for a plain "tmd"), -1 when the name is not one
long TmdVersion(const std::string& name)
{
    const std::string n = FileName(name);
    if (strcasecmp(n.c_str(), "tmd") == 0)
        return 0;
    if (n.size() < 5 || strncasecmp(n.c_str(), "tmd.", 4) != 0)
        return -1;
    char* end = nullptr;
    const long v = strtol(n.c_str() + 4, &end, 10);
    return end && !*end && v >= 0 ? v : -1;
}

// the title metadata among the files: the plain "tmd" (the newest), else the highest
// "tmd.<n>"; -1 when there is none of a sensible size
int PickTmd(const std::vector<std::string>& names, const std::vector<uint64_t>& sizes)
{
    int best = -1;
    long bestVersion = -1;
    for (size_t i = 0; i < names.size() && i < sizes.size(); i++)
    {
        const long v = TmdVersion(names[i]);
        if (v < 0 || sizes[i] < 0x208 || sizes[i] > 0x10000)
            continue;
        const long rank = v == 0 ? 0x7FFFFFFF : v;
        if (rank > bestVersion)
        {
            bestVersion = rank;
            best = (int)i;
        }
    }
    return best;
}

// What the cache knows an archive by.
struct Identity
{
    std::string Path;       // absolute, links resolved
    uint64_t Size = 0;
    int64_t MtimeSec = 0;
    long MtimeNsec = 0;
    std::string Key;        // 16 hex digits

    std::string Lines() const
    {
        char s[64];
        snprintf(s, sizeof(s), "%lld.%09ld", (long long)MtimeSec, MtimeNsec);
        return std::string(kRecordHead) + "\narchive=" + Path + "\nsize=" + std::to_string(Size) + "\nmtime=" + s + "\n";
    }
};

bool IdentityOf(const std::string& archive, Identity& id)
{
    char real[PATH_MAX];
    id.Path = realpath(archive.c_str(), real) ? std::string(real) : archive;
    struct stat st;
    if (stat(id.Path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    id.Size = (uint64_t)st.st_size;
    id.MtimeSec = (int64_t)st.st_mtim.tv_sec;
    id.MtimeNsec = st.st_mtim.tv_nsec;
    // FNV-1a over the three lines that say which archive this is
    uint64_t h = 0xCBF29CE484222325ull;
    for (unsigned char c : id.Lines())
        h = (h ^ c) * 0x100000001B3ull;
    char key[17];
    snprintf(key, sizeof(key), "%016llx", (unsigned long long)h);
    id.Key = key;
    return true;
}

std::string ReadSmall(const std::string& path)
{
    std::string out;
    if (FILE* f = fopen(path.c_str(), "re"))
    {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && out.size() < 64 * 1024)
            out.append(buf, n);
        fclose(f);
    }
    return out;
}

// the value of "name=" in a record ("" when missing)
std::string Field(const std::string& record, const char* name)
{
    const std::string want = std::string("\n") + name + "=";
    const size_t at = record.find(want);
    if (at == std::string::npos)
        return "";
    const size_t from = at + want.size();
    const size_t end = record.find('\n', from);
    return record.substr(from, end == std::string::npos ? std::string::npos : end - from);
}

bool FileSize(const std::string& path, uint64_t& size, int64_t* mtime = nullptr)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    size = (uint64_t)st.st_size;
    if (mtime)
        *mtime = (int64_t)st.st_mtim.tv_sec;
    return true;
}

// The cached game for this identity: its record names the same archive, size and time,
// and the game file has the size the record gives.
bool Matches(const std::string& dir, const Identity& id, std::string* entry = nullptr)
{
    const std::string record = ReadSmall(dir + "/" + id.Key + ".txt");
    if (record.compare(0, id.Lines().size(), id.Lines()) != 0)
        return false;
    uint64_t have = 0;
    const std::string rom = Field(record, "rom");
    if (rom.empty() || !FileSize(dir + "/" + id.Key + ".nds", have) || have != strtoull(rom.c_str(), nullptr, 10))
        return false;
    if (entry)
        *entry = Field(record, "entry");
    return true;
}

void Touch(const std::string& path)
{
    utimensat(AT_FDCWD, path.c_str(), nullptr, 0);
}

bool SyncDir(const std::string& dir)
{
    const int fd = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const bool ok = fsync(fd) == 0;
    close(fd);
    return ok;
}

// A small file written whole: a temporary name, synced, renamed into place.
bool WriteWhole(const std::string& path, const std::string& text)
{
    const std::string part = path + ".part";
    const int fd = open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    bool ok = true;
    for (size_t done = 0; ok && done < text.size();)
    {
        const ssize_t n = write(fd, text.data() + done, text.size() - done);
        if (n < 0 && errno == EINTR)
            continue;
        ok = n > 0;
        done += ok ? (size_t)n : 0;
    }
    ok = ok && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    ok = ok && rename(part.c_str(), path.c_str()) == 0;
    if (!ok)
        unlink(part.c_str());
    return ok;
}

// Leftovers of an unpack that did not finish, and halves of an entry whose other half
// is gone. Under the lock.
void Tidy(const std::string& dir)
{
    DIR* d = opendir(dir.c_str());
    if (!d)
        return;
    std::vector<std::string> names;
    while (dirent* e = readdir(d))
        names.push_back(e->d_name);
    closedir(d);
    for (const std::string& n : names)
    {
        const std::string path = dir + "/" + n;
        if (EndsWithNoCase(n, ".part"))
        {
            unlink(path.c_str());
            Note("rom: cache: removed %s, left by an unpack that did not finish", n.c_str());
            continue;
        }
        if (EndsWithNoCase(n, ".tmd"))
        {
            // the title metadata kept with an unpacked DSiWare title
            if (access((dir + "/" + n.substr(0, n.size() - 4) + ".nds").c_str(), F_OK) != 0)
                unlink(path.c_str());
            continue;
        }
        const bool game = EndsWithNoCase(n, ".nds"), record = EndsWithNoCase(n, ".txt");
        if (!game && !record)
            continue;
        const std::string other = dir + "/" + n.substr(0, n.size() - 4) + (game ? ".txt" : ".nds");
        if (access(other.c_str(), F_OK) != 0)
        {
            unlink(path.c_str());
            Note("rom: cache: removed %s, its %s is gone", n.c_str(), game ? "record" : "game");
        }
    }
}

std::vector<CacheItem> Items(const std::string& dir)
{
    std::vector<CacheItem> out;
    DIR* d = opendir(dir.c_str());
    if (!d)
        return out;
    while (dirent* e = readdir(d))
    {
        const std::string n = e->d_name;
        if (!EndsWithNoCase(n, ".txt"))
            continue;
        CacheItem it;
        it.Key = n.substr(0, n.size() - 4);
        if (!FileSize(dir + "/" + it.Key + ".nds", it.Bytes))
            continue;
        uint64_t recordSize = 0;
        FileSize(dir + "/" + n, recordSize, &it.LastUse);
        out.push_back(it);
    }
    closedir(d);
    return out;
}

// Holds the cache's lock file while alive (another melonds-nano waits).
class CacheLock
{
public:
    explicit CacheLock(const std::string& dir)
    {
        Fd = open((dir + "/.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (Fd >= 0)
            while (flock(Fd, LOCK_EX) != 0 && errno == EINTR) {}
    }
    ~CacheLock()
    {
        if (Fd >= 0)
            close(Fd);
    }

private:
    int Fd = -1;
};

Result Failed(Status code, std::string detail, const std::string& archive)
{
    Result r;
    r.Code = code;
    r.Detail = std::move(detail);
    if (code != Status::Cancelled)
        Note("rom: %s: %s (%s)", archive.c_str(), Headline(code), r.Detail.c_str());
    else
        Note("rom: %s: the unpack was stopped", archive.c_str());
    return r;
}

}

bool IsArchive(const std::string& path)
{
    return EndsWithNoCase(path, ".zip") || EndsWithNoCase(path, ".7z");
}

std::string CacheDir(const std::string& privateRoot)
{
    return privateRoot + "/rom_cache";
}

const char* Headline(Status s)
{
    switch (s)
    {
    case Status::Ok: return "Unpacked";
    case Status::Damaged: return "The archive is damaged";
    case Status::NoRom: return "There is no DS game in this archive";
    case Status::Unsupported: return "This archive is packed in a way melonDS cannot unpack";
    case Status::Encrypted: return "This archive is password protected";
    case Status::NoSpace: return "Not enough free space to unpack the game";
    case Status::ReadError: return "The archive could not be read";
    case Status::WriteError: return "The unpacked game could not be written";
    case Status::Cancelled: return "Stopped";
    }
    return "";
}

int PickRom(const std::vector<std::string>& names, const std::vector<uint64_t>& sizes,
            const std::string& archiveBase, std::string* why)
{
    std::vector<int> roms;
    for (size_t i = 0; i < names.size() && i < sizes.size(); i++)
        if (IsRomName(names[i]) && sizes[i] >= 0x200)
            roms.push_back((int)i);
    if (roms.empty() && PickTmd(names, sizes) >= 0)
    {
        // a DSiWare download (see IsContentName): its largest content is the title
        int best = -1;
        for (size_t i = 0; i < names.size() && i < sizes.size(); i++)
            if (IsContentName(names[i]) && sizes[i] >= 0x200 && (best < 0 || sizes[i] > sizes[(size_t)best]))
                best = (int)i;
        if (best >= 0)
            *why = "the title's content, next to its title metadata (a DSiWare download)";
        return best;
    }
    if (roms.empty())
        return -1;
    if (roms.size() == 1)
    {
        *why = "the only DS ROM in it";
        return roms[0];
    }
    for (int i : roms)
    {
        if (strcasecmp(BaseName(names[i]).c_str(), archiveBase.c_str()) == 0)
        {
            *why = "named like the archive, of " + std::to_string(roms.size()) + " DS ROMs";
            return i;
        }
    }
    int best = roms[0];
    for (int i : roms)
        if (sizes[i] > sizes[best])
            best = i;
    *why = "the largest of " + std::to_string(roms.size()) + " DS ROMs";
    return best;
}

RoomPlan PlanRoom(std::vector<CacheItem> items, uint64_t need, uint64_t fsTotal, uint64_t fsFree)
{
    RoomPlan plan;
    plan.Reserve = std::min<uint64_t>(fsTotal / 20, kReserveMaxBytes);
    plan.Budget = std::max(std::min<uint64_t>(kBudgetBytes, fsTotal / 10), need);
    std::stable_sort(items.begin(), items.end(),
                     [](const CacheItem& a, const CacheItem& b) { return a.LastUse < b.LastUse; });
    size_t count = items.size();
    uint64_t bytes = 0, freed = 0;
    for (const CacheItem& it : items)
        bytes += it.Bytes;
    for (const CacheItem& it : items)
    {
        const bool tooMany = count + 1 > (size_t)kMaxGames;
        const bool tooLarge = bytes + need > plan.Budget;
        const bool tooFull = fsFree + freed < need + plan.Reserve;
        if (!tooMany && !tooLarge && !tooFull)
            break;
        plan.Evict.push_back(it.Key);
        count--;
        bytes -= it.Bytes;
        freed += it.Bytes;
    }
    plan.Fits = fsFree + freed >= need + plan.Reserve;
    if (!plan.Fits)
        plan.Evict.clear();     // a game that cannot fit anyway costs the others nothing
    return plan;
}

namespace
{

// the Quick Resume copy this session reads its archive from (SetStandIn)
struct
{
    std::string Copy, Name;
    uint64_t Size = 0;
    int64_t MtimeSec = 0;
} StandIn;

// The cached game of the archive the copy was made from ("" when the cache has none):
// its record names an archive of the copy's name with the size and the time (to the
// second, all the copy's description keeps) the copy was made from.
std::string StandInGame(const std::string& archive, const std::string& cacheDir)
{
    if (StandIn.Copy.empty() || archive != StandIn.Copy)
        return "";
    const std::string time = std::to_string(StandIn.MtimeSec) + ".";
    for (const CacheItem& it : Items(cacheDir))
    {
        const std::string record = ReadSmall(cacheDir + "/" + it.Key + ".txt");
        const std::string rom = Field(record, "rom");
        if (strcasecmp(FileName(Field(record, "archive")).c_str(), StandIn.Name.c_str()) != 0 ||
            Field(record, "size") != std::to_string(StandIn.Size) || Field(record, "mtime").compare(0, time.size(), time) != 0 ||
            rom.empty() || it.Bytes != strtoull(rom.c_str(), nullptr, 10))
            continue;
        Touch(cacheDir + "/" + it.Key + ".txt");
        const std::string game = cacheDir + "/" + it.Key + ".nds";
        Note("rom: %s is the resume copy of an archive unpacked before (%s), using %s", archive.c_str(),
             Field(record, "entry").c_str(), game.c_str());
        return game;
    }
    return "";
}

}

void SetStandIn(const std::string& copy, const std::string& name, uint64_t size, int64_t mtimeSec)
{
    StandIn.Copy = copy;
    StandIn.Name = name;
    StandIn.Size = size;
    StandIn.MtimeSec = mtimeSec;
}

void ClearStandIn()
{
    StandIn.Copy.clear();
    StandIn.Name.clear();
    StandIn.Size = 0;
    StandIn.MtimeSec = 0;
}

std::string Cached(const std::string& archive, const std::string& cacheDir)
{
    if (std::string game = StandInGame(archive, cacheDir); !game.empty())
        return game;
    Identity id;
    if (!IdentityOf(archive, id))
        return "";
    std::string entry;
    if (!Matches(cacheDir, id, &entry))
        return "";
    Touch(cacheDir + "/" + id.Key + ".txt");
    const std::string game = cacheDir + "/" + id.Key + ".nds";
    Note("rom: %s was unpacked before (%s), using %s", archive.c_str(), entry.c_str(), game.c_str());
    return game;
}

Result Unpack(const std::string& archive, const std::string& cacheDir, Progress& progress)
{
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    if (mkdir(cacheDir.c_str(), 0700) != 0 && errno != EEXIST)
        return Failed(Status::WriteError, "could not create " + cacheDir + ": " + strerror(errno), archive);
    CacheLock lock(cacheDir);
    Tidy(cacheDir);

    Identity id;
    if (!IdentityOf(archive, id))
        return Failed(Status::ReadError, std::string("cannot open it: ") + strerror(errno), archive);
    // another run may have unpacked it while this one waited for the lock
    std::string entryName;
    if (Matches(cacheDir, id, &entryName))
    {
        Touch(cacheDir + "/" + id.Key + ".txt");
        Result r;
        r.RomPath = cacheDir + "/" + id.Key + ".nds";
        r.Entry = entryName;
        FileSize(r.RomPath, r.Bytes);
        Note("rom: %s was unpacked meanwhile, using %s", archive.c_str(), r.RomPath.c_str());
        return r;
    }

    const int fd = open(id.Path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return Failed(Status::ReadError, std::string("cannot open it: ") + strerror(errno), archive);
    struct Closer { int Fd; ~Closer() { close(Fd); } } closer {fd};

    Archive::Fail why;
    std::unique_ptr<Archive::Reader> reader = Archive::Open(fd, id.Size, &why);
    if (!reader)
        return Failed(why.Code, why.Detail, archive);

    // the game among the files
    const std::vector<Archive::Entry>& files = reader->Entries();
    std::vector<std::string> names;
    std::vector<uint64_t> sizes;
    for (const Archive::Entry& e : files)
    {
        names.push_back(e.Name);
        sizes.push_back(e.Size);
    }
    std::string rule;
    const int pick = PickRom(names, sizes, BaseName(id.Path), &rule);
    if (pick < 0)
        return Failed(Status::NoRom,
                      "no .nds file among its " + std::to_string(files.size()) + " file" + (files.size() == 1 ? "" : "s"),
                      archive);
    const Archive::Entry& e = files[(size_t)pick];
    Note("rom: %s is a %s holding %s (%.1f MB, %s), %s", archive.c_str(), reader->Format(), e.Name.c_str(), Mb(e.Size),
         reader->MethodOf(e).c_str(), rule.c_str());
    if (Archive::Fail f = reader->Check(e); f.Failed())
        return Failed(f.Code, f.Detail, archive);
    if (e.Size > 0x7FFFFFFFull)
        return Failed(Status::Unsupported, "a ROM of " + std::to_string(e.Size) + " bytes is larger than a DS game can be",
                      archive);
    progress.Total.store(e.Size, std::memory_order_relaxed);

    // an earlier copy of this archive (it has changed since): nothing will use it again
    for (const CacheItem& it : Items(cacheDir))
    {
        const std::string record = ReadSmall(cacheDir + "/" + it.Key + ".txt");
        if (it.Key == id.Key || Field(record, "archive") != id.Path)
            continue;
        unlink((cacheDir + "/" + it.Key + ".nds").c_str());
        unlink((cacheDir + "/" + it.Key + ".txt").c_str());
        unlink((cacheDir + "/" + it.Key + ".tmd").c_str());
        Note("rom: cache: removed the copy of an earlier version of %s (%.1f MB)", id.Path.c_str(), Mb(it.Bytes));
    }

    // room for it
    const uint64_t scratch = reader->ScratchBytes(e);
    const uint64_t need = e.Size + scratch;
    struct statvfs vfs {};
    if (statvfs(cacheDir.c_str(), &vfs) != 0)
        return Failed(Status::WriteError, std::string("cannot read the free space: ") + strerror(errno), archive);
    const uint64_t fsTotal = (uint64_t)vfs.f_blocks * vfs.f_frsize, fsFree = (uint64_t)vfs.f_bavail * vfs.f_frsize;
    const std::vector<CacheItem> items = Items(cacheDir);
    const RoomPlan plan = PlanRoom(items, need, fsTotal, fsFree);
    if (!plan.Fits)
    {
        uint64_t cached = 0;
        for (const CacheItem& it : items)
            cached += it.Bytes;
        char s[192];
        snprintf(s, sizeof(s), "it needs %.0f MB, %.0f MB is free (%.0f MB in unpacked games) and %.0f MB stays free for the system",
                 Mb(need), Mb(fsFree), Mb(cached), Mb(plan.Reserve));
        return Failed(Status::NoSpace, s, archive);
    }
    for (const std::string& key : plan.Evict)
    {
        const std::string record = ReadSmall(cacheDir + "/" + key + ".txt");
        uint64_t bytes = 0;
        FileSize(cacheDir + "/" + key + ".nds", bytes);
        unlink((cacheDir + "/" + key + ".nds").c_str());
        unlink((cacheDir + "/" + key + ".txt").c_str());
        unlink((cacheDir + "/" + key + ".tmd").c_str());
        Note("rom: cache: removed %s (%.1f MB) to make room", Field(record, "archive").c_str(), Mb(bytes));
    }

    // the game, under a temporary name until it is complete and on storage
    const std::string game = cacheDir + "/" + id.Key + ".nds";
    const std::string part = game + ".part";
    const int out = open(part.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (out < 0)
        return Failed(Status::WriteError, "cannot create " + part + ": " + strerror(errno), archive);
    auto drop = [&](Status code, std::string detail)
    {
        close(out);
        unlink(part.c_str());
        return Failed(code, std::move(detail), archive);
    };
    // the blocks are taken now: a full file system shows here, not as a fault halfway
    if (fallocate(out, 0, 0, (off_t)e.Size) != 0)
    {
        if (errno == ENOSPC)
            return drop(Status::NoSpace, "the file system refused " + std::to_string((unsigned long long)(e.Size >> 20)) + " MB");
        if (ftruncate(out, (off_t)e.Size) != 0)
            return drop(Status::WriteError, std::string("cannot size the unpacked game: ") + strerror(errno));
    }
    void* map = mmap(nullptr, (size_t)e.Size, PROT_READ | PROT_WRITE, MAP_SHARED, out, 0);
    if (map == MAP_FAILED)
        return drop(Status::WriteError, std::string("cannot map the unpacked game: ") + strerror(errno));
    const auto tDecode = Clock::now();
    Archive::Fail f;
    {
        Archive::MapGuard guard(map, (size_t)e.Size);
        Archive::Target t;
        t.Base = (uint8_t*)map;
        t.Size = e.Size;
        t.Fd = out;
        t.ScratchDir = cacheDir;
        t.Done = &progress.Done;
        t.Cancel = &progress.Cancel;
        f = reader->Unpack(e, t);
        if (!f.Failed() && Archive::MapFaulted())
            f = Archive::Fail {Status::WriteError, "storage failed under the unpacked game (full, or an I/O error)"};
        munmap(map, (size_t)e.Size);
    }
    if (f.Failed())
        return drop(f.Code, f.Detail);
    const auto tDecoded = Clock::now();
    if (fsync(out) != 0)
        return drop(Status::WriteError, std::string("cannot sync the unpacked game: ") + strerror(errno));
    if (close(out) != 0)
    {
        unlink(part.c_str());
        return Failed(Status::WriteError, std::string("cannot close the unpacked game: ") + strerror(errno), archive);
    }
    if (rename(part.c_str(), game.c_str()) != 0)
    {
        unlink(part.c_str());
        return Failed(Status::WriteError, std::string("cannot rename the unpacked game: ") + strerror(errno), archive);
    }
    // a DSiWare download's title metadata, kept next to the game (the NAND install
    // reads it, DsiMode.h); small, so unpacked into memory
    std::string tmdName;
    if (const int t = PickTmd(names, sizes); t >= 0)
    {
        const Archive::Entry& te = files[(size_t)t];
        std::vector<uint8_t> tmd((size_t)te.Size);
        Archive::Target tt;
        tt.Base = tmd.data();
        tt.Size = te.Size;
        Archive::Fail tf = reader->Check(te);
        if (!tf.Failed())
            tf = reader->Unpack(te, tt);
        if (tf.Failed())
            tmd.clear();
        const std::string text(tmd.begin(), tmd.end());
        if (!tmd.empty() && WriteWhole(cacheDir + "/" + id.Key + ".tmd", text))
        {
            tmdName = te.Name;
            Note("rom: kept the title metadata %s (%zu bytes)", te.Name.c_str(), tmd.size());
        }
        else
            Note("rom: the title metadata %s could not be unpacked", te.Name.c_str());
    }
    // the game is the thing the record vouches for: it goes in after the game
    std::string record = id.Lines() + "entry=" + e.Name + "\nrom=" + std::to_string(e.Size) + "\n";
    if (!tmdName.empty())
        record += "tmd=" + tmdName + "\n";
    if (e.HasCrc)
    {
        char crc[24];
        snprintf(crc, sizeof(crc), "crc=%08x\n", e.Crc);
        record += crc;
    }
    if (!WriteWhole(cacheDir + "/" + id.Key + ".txt", record))
    {
        unlink(game.c_str());
        return Failed(Status::WriteError, std::string("cannot write its cache record: ") + strerror(errno), archive);
    }
    SyncDir(cacheDir);

    Result r;
    r.RomPath = game;
    r.Entry = e.Name;
    r.Bytes = e.Size;
    const auto t1 = Clock::now();
    r.Ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double decodeMs = std::chrono::duration<double, std::milli>(tDecoded - tDecode).count();
    const double syncMs = std::chrono::duration<double, std::milli>(t1 - tDecoded).count();
    Note("rom: unpacked %s from %s in %.0f ms (%.1f MB/s; decoding %.0f ms, the last write to storage %.0f ms)%s",
         e.Name.c_str(), archive.c_str(), r.Ms, Mb(e.Size) / (r.Ms / 1000.0), decodeMs, syncMs,
         scratch ? ", through a window file" : "");
    return r;
}

std::string TmdOf(const std::string& unpackedGame)
{
    if (!EndsWithNoCase(unpackedGame, ".nds"))
        return "";
    const std::string tmd = unpackedGame.substr(0, unpackedGame.size() - 4) + ".tmd";
    return access(tmd.c_str(), F_OK) == 0 ? tmd : "";
}

bool Peek(const std::string& archive, const std::string& cacheDir, std::vector<uint8_t>& head, size_t want,
          std::vector<uint8_t>* tmd)
{
    head.clear();
    if (tmd)
        tmd->clear();
    mkdir(cacheDir.c_str(), 0700);
    const int fd = open(archive.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct Closer { int Fd; ~Closer() { close(Fd); } } closer {fd};
    struct stat st;
    if (fstat(fd, &st) != 0)
        return false;
    Archive::Fail why;
    std::unique_ptr<Archive::Reader> reader = Archive::Open(fd, (uint64_t)st.st_size, &why);
    if (!reader)
        return false;
    const std::vector<Archive::Entry>& files = reader->Entries();
    std::vector<std::string> names;
    std::vector<uint64_t> sizes;
    for (const Archive::Entry& e : files)
    {
        names.push_back(e.Name);
        sizes.push_back(e.Size);
    }
    if (tmd)
    {
        if (const int t = PickTmd(names, sizes); t >= 0)
        {
            const Archive::Entry& te = files[(size_t)t];
            tmd->resize((size_t)te.Size);
            Archive::Target tt;
            tt.Base = tmd->data();
            tt.Size = te.Size;
            Archive::Fail tf = reader->Check(te);
            if (!tf.Failed())
                tf = reader->Unpack(te, tt);
            if (tf.Failed())
                tmd->clear();
        }
    }
    std::string rule;
    const int pick = PickRom(names, sizes, BaseName(archive), &rule);
    if (pick < 0)
        return false;
    const Archive::Entry& e = files[(size_t)pick];
    if (reader->Check(e).Failed() || e.Size > 0x7FFFFFFFull)
        return false;
    // The decoder writes the whole file, so it gets address space for all of it but
    // only the pages it touches are ever backed; it is told to stop at once and looks
    // at that after its first step of output (a few MB), which holds the header
    void* map = mmap(nullptr, (size_t)e.Size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (map == MAP_FAILED)
        return false;
    std::atomic<uint64_t> done {0};
    const std::atomic<bool> stop {true};
    Archive::Target t;
    t.Base = (uint8_t*)map;
    t.Size = e.Size;
    t.ScratchDir = cacheDir;
    t.Done = &done;
    t.Cancel = &stop;
    reader->Unpack(e, t);
    const size_t have = (size_t)std::min<uint64_t>(done.load(), want);
    head.assign((uint8_t*)map, (uint8_t*)map + have);
    munmap(map, (size_t)e.Size);
    Note("rom: %s: looked at the first %zu bytes of %s before unpacking it", archive.c_str(), have, e.Name.c_str());
    return have >= want;
}

}
}
