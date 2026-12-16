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

#include "Cheats.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <map>

#include <zlib.h>

#include "NDS.h"

namespace MelonNano
{

namespace
{

constexpr size_t kDbHeader = 0x100;
constexpr size_t kGameInfo = 0x20;
constexpr uint32_t kFolderFlag = 0x10000000u;
const char kDbMagic[] = "R4 CheatCode";
const char* const kSystemDb = "/system/etc/drastic-nano/usrcheat.dat";

uint32_t Le32(const uint8_t* p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool ReadAt(int fd, uint64_t off, void* buf, size_t len)
{
    uint8_t* p = (uint8_t*)buf;
    size_t done = 0;
    while (done < len)
    {
        const ssize_t n = pread(fd, p + done, len - done, (off_t)(off + done));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        done += (size_t)n;
    }
    return true;
}

// a walk over one game's block, which never reads past its end
struct BlockReader
{
    const std::vector<uint8_t>& B;
    size_t P = 0;
    bool Bad = false;
    explicit BlockReader(const std::vector<uint8_t>& b) : B(b) {}
    uint32_t Word()
    {
        if (P + 4 > B.size()) { Bad = true; return 0; }
        const uint32_t v = Le32(&B[P]);
        P += 4;
        return v;
    }
    std::string Text()
    {
        size_t e = P;
        while (e < B.size() && B[e]) e++;
        if (e >= B.size()) { Bad = true; P = B.size(); return {}; }
        std::string s((const char*)&B[P], e - P);
        P = e + 1;
        return s;
    }
    void Align() { P = (P + 3) & ~(size_t)3; }
};

std::string Trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

// names in the database are often padded or carry line breaks
std::string Clean(const std::string& s)
{
    std::string out;
    for (char c : s)
        out += (c == '\r' || c == '\n' || c == '\t') ? ' ' : c;
    return Trim(out);
}

}

bool Cheats::ParseCode(const std::string& text, std::vector<uint32_t>& words, std::string* why)
{
    words.clear();
    std::string digits;
    auto flush = [&]() -> bool
    {
        if (digits.empty())
            return true;
        if (digits.size() != 8)
        {
            if (why) *why = "a word is not 8 hex digits: " + digits;
            return false;
        }
        words.push_back((uint32_t)strtoul(digits.c_str(), nullptr, 16));
        digits.clear();
        return true;
    };
    for (char c : text)
    {
        if (isxdigit((unsigned char)c))
            digits += c;
        else if (isspace((unsigned char)c) || c == ',' || c == ':')
        {
            if (!flush())
                return false;
        }
        else
        {
            if (why) *why = std::string("not a hex digit: ") + c;
            return false;
        }
    }
    if (!flush())
        return false;
    if (words.empty() || (words.size() & 1))
    {
        if (why) *why = words.empty() ? "no code" : "an odd number of words";
        return false;
    }
    return true;
}

Cheats::~Cheats()
{
    JoinPrefetch();
}

void Cheats::JoinPrefetch()
{
    if (Prefetch.joinable())
        Prefetch.join();
}

void Cheats::Init(const uint8_t* header, const std::string& dir, const std::string& base)
{
    // (a read still going belongs to the game before)
    JoinPrefetch();
    Prefetched = DbPart();
    Dir = dir;
    Base = base;
    // (no folder: a run without the user layout keeps what is on for itself)
    UserFile = dir.empty() ? std::string() : dir + "/" + base + ".txt";
    Items.clear();
    FolderList.clear();
    PendingOn.clear();
    DbTried = Dirty = false;
    GameTitle.clear();
    memset(Code4, 0, sizeof(Code4));
    Crc = 0;
    if (header)
    {
        memcpy(Code4, header + 0x0C, 4);
        for (char& c : Code4)
            if (c && !isprint((unsigned char)c)) c = '?';
        Crc = (uint32_t)crc32(0L, header, 0x200) ^ 0xFFFFFFFFu;
    }
    ReadUserFile(PendingOn);
    // a database cheat that is on must run from the first frame: its codes now
    if (!PendingOn.empty())
        LoadDatabase();
    MarkOn(PendingOn);
}

std::string Cheats::GameId() const
{
    char b[32];
    snprintf(b, sizeof(b), "%.4s %08x", Code4, Crc);
    return b;
}

void Cheats::PrefetchDatabase()
{
    if (DbTried || Prefetch.joinable() || !Code4[0])
        return;
    Prefetch = std::thread([this]()
    {
        // (an ordinary thread whatever its caller runs at: the menu's is the
        // emulation thread, at a real time priority)
        pthread_setname_np(pthread_self(), "mn-cheat-db");
        sched_param sp {};
        sched_setscheduler(0, SCHED_OTHER, &sp);
        Prefetched = ReadDatabase();
    });
}

Cheats::DbPart Cheats::ReadDatabase() const
{
    // the user's own database first, then the one drastic-nano ships
    DbPart d;
    if (!Dir.empty() && ReadFrom(Dir + "/usrcheat.dat", d))
        return d;
    d = DbPart();
    ReadFrom(kSystemDb, d);
    return d;
}

bool Cheats::LoadDatabase()
{
    if (DbTried)
        return !GameTitle.empty();
    DbTried = true;
    if (!Code4[0])
        return false;
    DbPart d;
    if (Prefetch.joinable())
    {
        Prefetch.join();
        d = std::move(Prefetched);
        Prefetched = DbPart();
    }
    else
        d = ReadDatabase();
    const bool found = d.Found;
    if (found)
    {
        GameTitle = d.Title;
        // the database's cheats ahead of the player's codes (read before, at Init)
        std::vector<Cheat> custom;
        for (Cheat& c : Items)
            if (c.Custom)
                custom.push_back(std::move(c));
        Items = std::move(d.List);
        for (Cheat& c : custom)
            Items.push_back(std::move(c));
        FolderList = std::move(d.Folders);
    }
    fprintf(stderr, "cheats: %s %s in the database%s%s\n", GameId().c_str(), found ? "found" : "not",
            found ? ": " : "", found ? GameTitle.c_str() : "");
    // the player's codes stay behind the database's
    std::stable_partition(Items.begin(), Items.end(), [](const Cheat& c) { return !c.Custom; });
    MarkOn(PendingOn);
    return found;
}

bool Cheats::ReadFrom(const std::string& dbPath, DbPart& out) const
{
    int fd = open(dbPath.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    uint8_t head[kDbHeader];
    if (fstat(fd, &st) != 0 || (uint64_t)st.st_size < kDbHeader + 16 || !ReadAt(fd, 0, head, sizeof(head)) ||
        memcmp(head, kDbMagic, sizeof(kDbMagic) - 1) != 0)
    {
        close(fd);
        return false;
    }
    const uint64_t size = (uint64_t)st.st_size;
    // the table, read in pieces, up to its entry of zeros; every offset is kept
    // so the game's block ends where the next one (by offset) starts
    std::vector<uint64_t> offsets;
    uint64_t exact = 0, byCode = 0;
    bool haveExact = false, haveCode = false;
    uint8_t chunk[16 * 256];
    for (uint64_t pos = kDbHeader; pos + 16 <= size;)
    {
        const size_t want = (size_t)std::min<uint64_t>(sizeof(chunk), (size - pos) / 16 * 16);
        if (!ReadAt(fd, pos, chunk, want))
            break;
        bool end = false;
        for (size_t i = 0; i + 16 <= want; i += 16)
        {
            const uint8_t* e = chunk + i;
            if (!e[0] && !e[1] && !e[2] && !e[3])
            {
                end = true;
                break;
            }
            const uint32_t crc = Le32(e + 4);
            const uint64_t off = Le32(e + 8) | ((uint64_t)Le32(e + 12) << 32);
            offsets.push_back(off);
            if (!memcmp(e, Code4, 4))
            {
                if (crc == Crc && !haveExact) { exact = off; haveExact = true; }
                if (!haveCode) { byCode = off; haveCode = true; }
            }
        }
        if (end)
            break;
        pos += want;
    }
    if (!haveExact && !haveCode)
    {
        close(fd);
        return false;
    }
    const uint64_t start = haveExact ? exact : byCode;
    uint64_t stop = size;
    for (uint64_t o : offsets)
        if (o > start && o < stop)
            stop = o;
    if (start >= size || stop - start > (16u << 20))
    {
        close(fd);
        return false;
    }
    std::vector<uint8_t> block((size_t)(stop - start));
    const bool ok = ReadAt(fd, start, block.data(), block.size());
    close(fd);
    if (!ok)
        return false;

    BlockReader r(block);
    std::string title = Clean(r.Text());
    r.Align();
    const uint32_t count = r.Word() & 0x0FFFFFFFu;
    r.P += kGameInfo;
    if (r.Bad || r.P > block.size())
        return false;
    std::vector<Cheat> found;
    std::vector<CheatFolder> folders;
    std::map<std::string, int> seen;    // the same name twice gets a number in its key
    auto keyFor = [&](const std::string& folder, const std::string& name)
    {
        std::string k = folder.empty() ? name : folder + "/" + name;
        const int n = seen[k]++;
        return n ? k + " #" + std::to_string(n + 1) : k;
    };
    auto readCheat = [&](uint32_t hdr, int folder) -> bool
    {
        Cheat c;
        c.Name = Clean(r.Text());
        c.Note = Clean(r.Text());
        r.Align();
        const uint32_t n = r.Word();
        if (r.Bad || n > 0x10000)
            return false;
        c.Code.reserve(n);
        for (uint32_t i = 0; i < n; i++)
            c.Code.push_back(r.Word());
        if (r.Bad)
            return false;
        (void)hdr;
        c.Folder = folder;
        c.Key = keyFor(folder >= 0 ? folders[folder].Name : std::string(), c.Name);
        // (an empty or odd code would run off its end in the engine)
        if (!c.Code.empty() && !(c.Code.size() & 1))
            found.push_back(std::move(c));
        return true;
    };
    uint32_t seenRecords = 0;
    while (seenRecords < count && !r.Bad)
    {
        const uint32_t hdr = r.Word();
        if (r.Bad)
            break;
        if (hdr & kFolderFlag)
        {
            CheatFolder f;
            f.Name = Clean(r.Text());
            f.Note = Clean(r.Text());
            r.Align();
            f.OneAtATime = (hdr >> 24) & 1;
            const uint32_t children = hdr & 0xFFFF;
            folders.push_back(f);
            const int idx = (int)folders.size() - 1;
            for (uint32_t i = 0; i < children && !r.Bad; i++)
            {
                const uint32_t ch = r.Word();
                if (r.Bad || (ch & kFolderFlag) || !readCheat(ch, idx))
                {
                    r.Bad = true;
                    break;
                }
            }
            seenRecords += 1 + children;
        }
        else
        {
            if (!readCheat(hdr, -1))
                break;
            seenRecords++;
        }
    }
    if (r.Bad)
        fprintf(stderr, "cheats: %s: the block of %s ends early, %zu cheats read\n", dbPath.c_str(), GameId().c_str(), found.size());
    out.Found = true;
    out.Title = title;
    out.List = std::move(found);
    out.Folders = std::move(folders);
    return true;
}

void Cheats::ReadUserFile(std::vector<std::string>& onKeys)
{
    if (UserFile.empty())
        return;
    FILE* f = fopen(UserFile.c_str(), "r");
    if (!f)
        return;
    char line[1024];
    Cheat* cur = nullptr;
    std::string codeText;
    auto endCode = [&]()
    {
        if (!cur)
            return;
        std::string why;
        if (!ParseCode(codeText, cur->Code, &why))
        {
            fprintf(stderr, "cheats: %s: code \"%s\" left out: %s\n", UserFile.c_str(), cur->Name.c_str(), why.c_str());
            Items.pop_back();
        }
        cur = nullptr;
        codeText.clear();
    };
    while (fgets(line, sizeof(line), f))
    {
        const std::string l = Trim(line);
        if (cur)
        {
            if (l == "end")
                endCode();
            else if (!l.empty() && l[0] != '#')
                codeText += l + "\n";
            continue;
        }
        if (l.empty() || l[0] == '#')
            continue;
        if (l.compare(0, 3, "on ") == 0)
            onKeys.push_back(Trim(l.substr(3)));
        else if (l.compare(0, 5, "code ") == 0)
        {
            std::string rest = Trim(l.substr(5));
            Cheat c;
            c.Custom = true;
            c.On = rest.compare(0, 3, "on ") == 0 || rest == "on";
            if (rest.compare(0, 3, "on ") == 0) rest = Trim(rest.substr(3));
            else if (rest.compare(0, 4, "off ") == 0) rest = Trim(rest.substr(4));
            c.Name = rest.empty() ? "Code" : rest;
            c.Key = "code:" + c.Name;
            Items.push_back(std::move(c));
            cur = &Items.back();
        }
    }
    endCode();
    fclose(f);
}

void Cheats::MarkOn(const std::vector<std::string>& onKeys)
{
    std::vector<std::string> left;
    for (const std::string& k : onKeys)
    {
        bool hit = false;
        for (Cheat& c : Items)
            if (!c.Custom && c.Key == k)
            {
                c.On = hit = true;
                break;
            }
        if (!hit)
            left.push_back(k);
    }
    // keys the database did not have (yet) are kept, so a save does not drop them
    PendingOn = left;
}

int Cheats::OnCount() const
{
    int n = 0;
    for (const Cheat& c : Items)
        n += c.On ? 1 : 0;
    return n;
}

void Cheats::Toggle(int index)
{
    if (index < 0 || index >= (int)Items.size())
        return;
    Cheat& c = Items[index];
    c.On = !c.On;
    if (c.On && c.Folder >= 0 && c.Folder < (int)FolderList.size() && FolderList[c.Folder].OneAtATime)
        for (int i = 0; i < (int)Items.size(); i++)
            if (i != index && !Items[i].Custom && Items[i].Folder == c.Folder)
                Items[i].On = false;
    Dirty = true;
}

bool Cheats::Save()
{
    if (!Dirty || UserFile.empty())
        return true;
    std::string out = "# melonds-nano cheats for " + (GameTitle.empty() ? Base : GameTitle) + " (" + GameId() + ")\n"
                      "# on <folder>/<name>: a cheat of the database that is on\n"
                      "# code on|off <name>, the hex words, end: your own Action Replay code\n";
    for (const Cheat& c : Items)
        if (!c.Custom && c.On)
            out += "on " + c.Key + "\n";
    for (const std::string& k : PendingOn)
        out += "on " + k + "\n";
    for (const Cheat& c : Items)
    {
        if (!c.Custom)
            continue;
        out += std::string("code ") + (c.On ? "on " : "off ") + c.Name + "\n";
        for (size_t i = 0; i + 1 < c.Code.size(); i += 2)
        {
            char b[24];
            snprintf(b, sizeof(b), "%08X %08X\n", c.Code[i], c.Code[i + 1]);
            out += b;
        }
        out += "end\n";
    }
    mkdir(Dir.c_str(), 0777);
    const std::string tmp = UserFile + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    bool ok = f && fwrite(out.data(), 1, out.size(), f) == out.size();
    if (f)
    {
        ok = fflush(f) == 0 && ok;
        fsync(fileno(f));
        ok = fclose(f) == 0 && ok;
    }
    ok = ok && rename(tmp.c_str(), UserFile.c_str()) == 0;
    if (!ok)
    {
        unlink(tmp.c_str());
        fprintf(stderr, "cheats: could not write %s: %s\n", UserFile.c_str(), strerror(errno));
        return false;
    }
    Dirty = false;
    return true;
}

void Cheats::Apply(melonDS::NDS& nds) const
{
    std::vector<melonDS::ARCode> codes;
    for (const Cheat& c : Items)
    {
        if (!c.On || c.Code.empty() || (c.Code.size() & 1))
            continue;
        melonDS::ARCode a {};
        a.Parent = nullptr;
        a.Name = c.Name;
        a.Enabled = true;
        a.Code = c.Code;
        codes.push_back(std::move(a));
    }
    if (!codes.empty() || !nds.AREngine.Cheats.empty())
        fprintf(stderr, "cheats: %zu on\n", codes.size());
    nds.AREngine.Cheats = std::move(codes);
}

void Cheats::Reload()
{
    std::vector<Cheat> db;
    for (Cheat& c : Items)
        if (!c.Custom)
        {
            c.On = false;
            db.push_back(std::move(c));
        }
    Items = std::move(db);
    std::vector<std::string> on;
    ReadUserFile(on);
    MarkOn(on);
    Dirty = false;
}

}
