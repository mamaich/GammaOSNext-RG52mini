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

#include "RaOffline.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <functional>
#include <set>

#include <rc_api_runtime.h>
#include <rc_api_user.h>

extern "C" {
#include "md5.h"
}

namespace MelonNano
{

// ---- small file helpers ----

bool RaMakeDirs(const std::string& dir, int mode)
{
    if (dir.empty())
        return false;
    std::string cur;
    for (size_t i = 0; i < dir.size(); i++)
    {
        cur += dir[i];
        if ((dir[i] == '/' && i > 0) || i + 1 == dir.size())
        {
            if (mkdir(cur.c_str(), (mode_t)mode) != 0 && errno != EEXIST)
                return false;
        }
    }
    struct stat st {};
    return stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool RaWriteFileAtomic(const std::string& path, const std::string& data, int mode)
{
    const std::string tmp = path + ".part";
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, (mode_t)mode);
    if (fd < 0)
        return false;
    fchmod(fd, (mode_t)mode);
    bool ok = true;
    size_t done = 0;
    while (ok && done < data.size())
    {
        const ssize_t n = write(fd, data.data() + done, data.size() - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            ok = false;
        else
            done += (size_t)n;
    }
    if (ok && fsync(fd) != 0)
        ok = false;
    if (close(fd) != 0)
        ok = false;
    if (ok && rename(tmp.c_str(), path.c_str()) != 0)
        ok = false;
    if (!ok)
    {
        unlink(tmp.c_str());
        return false;
    }
    // the rename itself on disk
    const size_t slash = path.find_last_of('/');
    if (slash != std::string::npos)
    {
        const int dfd = open(path.substr(0, slash).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0)
        {
            fsync(dfd);
            close(dfd);
        }
    }
    return true;
}

bool RaReadFile(const std::string& path, std::string& out, size_t maxBytes)
{
    out.clear();
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char buf[16384];
    for (;;)
    {
        const ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        out.append(buf, (size_t)n);
        if (out.size() > maxBytes)
        {
            close(fd);
            out.clear();
            return false;
        }
    }
    close(fd);
    return true;
}

std::string RaSafeName(const std::string& s)
{
    // RetroAchievements names are letters and digits; anything else (and the case,
    // which the site ignores) never splits one account into two folders
    std::string out;
    for (char c : s)
    {
        const unsigned char u = (unsigned char)c;
        out += (isalnum(u) || c == '_' || c == '-') ? (char)tolower(u) : '_';
    }
    if (out.empty() || out[0] == '.')
        out = "_" + out;
    return out.substr(0, 64);
}

std::string RaMd5Hex(const std::string& s)
{
    md5_state_t st;
    md5_byte_t d[16];
    md5_init(&st);
    md5_append(&st, (const md5_byte_t*)s.data(), (int)s.size());
    md5_finish(&st, d);
    char hex[33];
    for (int i = 0; i < 16; i++)
        snprintf(hex + i * 2, 3, "%02x", d[i]);
    return std::string(hex, 32);
}

namespace
{

// a field of a record: no tab, no line break
std::string Clean(const std::string& s)
{
    std::string out = s;
    for (char& c : out)
        if (c == '\t' || c == '\n' || c == '\r')
            c = ' ';
    return out.substr(0, 200);
}

std::vector<std::string> SplitTabs(const std::string& line)
{
    std::vector<std::string> out;
    size_t at = 0;
    for (;;)
    {
        const size_t t = line.find('\t', at);
        if (t == std::string::npos)
        {
            out.push_back(line.substr(at));
            break;
        }
        out.push_back(line.substr(at, t - at));
        at = t + 1;
    }
    return out;
}

const std::string kZeroMac(32, '0');

// stands for the token in the cached login answer
constexpr const char* kTokenMark = "@gammaos-token@";

void ReplaceAll(std::string& s, const std::string& from, const std::string& to)
{
    if (from.empty())
        return;
    for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size()))
        s.replace(at, from.size(), to);
}

// every regular file under dir (recursively)
void ListFiles(const std::string& dir, std::vector<std::string>& out)
{
    DIR* d = opendir(dir.c_str());
    if (!d)
        return;
    while (dirent* e = readdir(d))
    {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        const std::string path = dir + "/" + e->d_name;
        struct stat st {};
        if (lstat(path.c_str(), &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode))
            ListFiles(path, out);
        else if (S_ISREG(st.st_mode))
            out.push_back(path);
    }
    closedir(d);
}

void RemoveTree(const std::string& dir, int& removed)
{
    std::vector<std::string> files;
    ListFiles(dir, files);
    for (const std::string& f : files)
        if (unlink(f.c_str()) == 0)
            removed++;
    // the folders, deepest first
    std::vector<std::string> dirs;
    std::function<void(const std::string&)> walk = [&](const std::string& p)
    {
        DIR* d = opendir(p.c_str());
        if (!d)
            return;
        while (dirent* e = readdir(d))
        {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
                continue;
            const std::string q = p + "/" + e->d_name;
            struct stat st {};
            if (lstat(q.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
                walk(q);
        }
        closedir(d);
        dirs.push_back(p);
    };
    walk(dir);
    for (const std::string& p : dirs)
        rmdir(p.c_str());
}

// A login answer cached by an earlier test build holds the token itself. From the first
// start of this build on, the marker stands for it there as well, so the token file keeps
// the one copy. Returns how many answers were changed.
int MarkCachedTokens(const std::string& root)
{
    std::vector<std::string> answers;
    if (DIR* d = opendir((root + "/cache").c_str()))
    {
        while (dirent* e = readdir(d))
            if (e->d_name[0] != '.')
                answers.push_back(root + "/cache/" + e->d_name + "/login.json");
        closedir(d);
    }
    int marked = 0;
    for (const std::string& f : answers)
    {
        std::string body;
        if (!RaReadFile(f, body, 1u << 20) || body.empty())
            continue;
        rc_api_server_response_t sr {};
        sr.body = body.c_str();
        sr.body_length = body.size();
        sr.http_status_code = 200;
        rc_api_login_response_t lr;
        std::string token;
        if (rc_api_process_login_server_response(&lr, &sr) == RC_OK && lr.api_token)
            token = lr.api_token;
        rc_api_destroy_login_response(&lr);
        if (token.empty() || token == kTokenMark)
            continue;
        ReplaceAll(body, token, kTokenMark);
        if (!RaWriteFileAtomic(f, body))
            unlink(f.c_str());      // never left holding the token
        marked++;
    }
    return marked;
}

}

// ---- clocks ----

std::string RaOffline::BootId()
{
    static std::string id = []
    {
        std::string s;
        RaReadFile("/proc/sys/kernel/random/boot_id", s, 128);
        while (!s.empty() && (s.back() == '\n' || s.back() == ' '))
            s.pop_back();
        return s.empty() ? std::string("unknown") : s;
    }();
    return id;
}

int64_t RaOffline::WallMs()
{
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int64_t RaOffline::BootMs()
{
    timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

uint32_t RaOffline::SecondsSince(const Unlock& u)
{
    int64_t ms;
    if (u.BootId == BootId() && u.BootMs > 0)
        ms = BootMs() - u.BootMs;       // the same boot: the clock nobody can set
    else
        ms = WallMs() - u.WallMs;
    if (ms < 0)
        ms = 0;
    const int64_t s = ms / 1000;
    return s > 0xFFFFFFFFll ? 0xFFFFFFFFu : (uint32_t)s;
}

// ---- setup, token ----

bool RaOffline::Init(const std::string& root)
{
    RootDir = root;
    const bool ok = RaMakeDirs(root) && RaMakeDirs(root + "/cache") && RaMakeDirs(root + "/queue") &&
                    RaMakeDirs(root + "/badges");
    chmod(root.c_str(), 0700);
    std::lock_guard<std::mutex> lock(Lock);
    LoadKey();
    if (const int marked = MarkCachedTokens(root))
        fprintf(stderr, "ra: %d cached login answer%s held the token: a marker stands for it now\n", marked,
                marked == 1 ? "" : "s");
    return ok;
}

bool RaOffline::ReadToken(std::string& user, std::string& token)
{
    std::string s;
    if (!RaReadFile(RootDir + "/token", s, 4096))
        return false;
    const size_t nl = s.find('\n');
    if (nl == std::string::npos)
        return false;
    user = s.substr(0, nl);
    std::string rest = s.substr(nl + 1);
    const size_t nl2 = rest.find('\n');
    token = nl2 == std::string::npos ? rest : rest.substr(0, nl2);
    return !user.empty() && !token.empty();
}

bool RaOffline::WriteToken(const std::string& user, const std::string& token)
{
    return RaWriteFileAtomic(RootDir + "/token", user + "\n" + token + "\n", 0600);
}

void RaOffline::DeleteToken()
{
    unlink((RootDir + "/token").c_str());
}

int RaOffline::Logout(const std::string& user, const std::string& token, bool deleteAll)
{
    std::lock_guard<std::mutex> lock(Lock);
    int removed = 0;
    if (unlink((RootDir + "/token").c_str()) == 0)
        removed++;
    const std::string mine = user.empty() ? std::string() : RootDir + "/cache/" + RaSafeName(user);
    if (!mine.empty() && unlink((mine + "/login.json").c_str()) == 0)
        removed++;
    if (deleteAll && !user.empty())
    {
        RemoveTree(mine, removed);
        const std::string q = RootDir + "/queue/";
        const std::string base = RaSafeName(user) + ".log";
        if (DIR* d = opendir(q.c_str()))
        {
            std::vector<std::string> gone;
            while (dirent* e = readdir(d))
                if (!strncmp(e->d_name, base.c_str(), base.size()))
                    gone.push_back(q + e->d_name);
            closedir(d);
            for (const std::string& f : gone)
                if (unlink(f.c_str()) == 0)
                    removed++;
        }
        if (LogUser == user)
            LogUser.clear();
        // the server's verdict on this client goes with it
        if (unlink((RootDir + "/approval").c_str()) == 0)
            removed++;
        // the pictures are the same for every user: they go only when no other user is left
        bool others = false;
        if (DIR* d = opendir((RootDir + "/cache").c_str()))
        {
            while (dirent* e = readdir(d))
                if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
                    others = true;
            closedir(d);
        }
        if (DIR* d = opendir(q.c_str()))
        {
            while (dirent* e = readdir(d))
                if (strstr(e->d_name, ".log"))
                    others = true;
            closedir(d);
        }
        if (!others)
        {
            std::vector<std::string> files;
            ListFiles(RootDir + "/badges", files);
            for (const std::string& f : files)
                if (unlink(f.c_str()) == 0)
                    removed++;
            if (unlink((q + ".key").c_str()) == 0)
                removed++;
            HaveKey = false;
        }
        else
        {
            // this user's avatar at least
            std::vector<std::string> files;
            ListFiles(RootDir + "/badges", files);
            const std::string pic = "userpic_" + RaSafeName(user) + ".";
            for (const std::string& f : files)
                if (f.find("/" + pic) != std::string::npos && unlink(f.c_str()) == 0)
                    removed++;
        }
    }
    // no other file under the root may hold the token (none should: the check costs little)
    if (token.size() >= 8)
    {
        std::vector<std::string> files;
        ListFiles(RootDir, files);
        for (const std::string& f : files)
        {
            std::string body;
            if (RaReadFile(f, body, 16u << 20) && body.find(token) != std::string::npos && unlink(f.c_str()) == 0)
            {
                removed++;
                fprintf(stderr, "ra: log out: a file that held the token was removed (%s)\n", f.c_str());
            }
        }
    }
    return removed;
}

// ---- the answers kept ----

std::string RaOffline::UserDir(const std::string& user)
{
    return RootDir + "/cache/" + RaSafeName(user);
}

void RaOffline::Store(Kind kind, const std::string& user, const std::string& hash, const std::string& body)
{
    if (user.empty() || body.empty() || (kind != Kind::Login && hash.empty()))
        return;
    std::lock_guard<std::mutex> lock(Lock);
    std::string dir = UserDir(user);
    if (kind != Kind::Login)
        dir += "/" + RaSafeName(hash);
    if (!RaMakeDirs(dir))
        return;
    const char* name = kind == Kind::Login ? "login.json" : kind == Kind::Sets ? "sets.json" : "session.json";
    std::string kept = body;
    if (kind == Kind::Login)
    {
        // the token stays in the token file only: here a marker stands for it
        rc_api_server_response_t sr {};
        sr.body = body.c_str();
        sr.body_length = body.size();
        sr.http_status_code = 200;
        rc_api_login_response_t lr;
        const bool ok = rc_api_process_login_server_response(&lr, &sr) == RC_OK && lr.response.succeeded && lr.api_token &&
                        lr.api_token[0];
        const std::string token = ok ? lr.api_token : "";
        rc_api_destroy_login_response(&lr);
        if (token.empty())
            return;     // not a login answer that can serve an offline start
        ReplaceAll(kept, token, kTokenMark);
    }
    if (!RaWriteFileAtomic(dir + "/" + name, kept))
        fprintf(stderr, "ra: could not keep %s for offline use\n", name);
}

bool RaOffline::Load(Kind kind, const std::string& user, const std::string& hash, std::string& body)
{
    if (user.empty() || (kind != Kind::Login && hash.empty()))
        return false;
    std::lock_guard<std::mutex> lock(Lock);
    std::string dir = UserDir(user);
    if (kind != Kind::Login)
        dir += "/" + RaSafeName(hash);
    const char* name = kind == Kind::Login ? "login.json" : kind == Kind::Sets ? "sets.json" : "session.json";
    if (!RaReadFile(dir + "/" + name, body) || body.empty())
        return false;
    if (kind == Kind::Login && body.find(kTokenMark) != std::string::npos)
    {
        // the token from its file, for this user only (logged out: no offline start)
        std::string fileUser, token;
        std::string t;
        if (!RaReadFile(RootDir + "/token", t, 4096))
            return false;
        const size_t nl = t.find('\n');
        fileUser = nl == std::string::npos ? "" : t.substr(0, nl);
        token = nl == std::string::npos ? "" : t.substr(nl + 1, t.find('\n', nl + 1) - nl - 1);
        if (token.empty() || RaSafeName(fileUser) != RaSafeName(user))
            return false;
        ReplaceAll(body, kTokenMark, token);
    }
    return true;
}

namespace
{

struct UnlockList
{
    std::map<uint32_t, int64_t> Hard, Soft;
};

// the lists out of a session answer ("" = none)
UnlockList ParseSession(const std::string& body)
{
    UnlockList l;
    if (body.empty())
        return l;
    rc_api_server_response_t sr {};
    sr.body = body.c_str();
    sr.body_length = body.size();
    sr.http_status_code = 200;
    rc_api_start_session_response_t resp;
    if (rc_api_process_start_session_server_response(&resp, &sr) == RC_OK && resp.response.succeeded)
    {
        for (uint32_t i = 0; i < resp.num_hardcore_unlocks; i++)
            l.Hard[resp.hardcore_unlocks[i].achievement_id] = (int64_t)resp.hardcore_unlocks[i].when;
        for (uint32_t i = 0; i < resp.num_unlocks; i++)
            l.Soft[resp.unlocks[i].achievement_id] = (int64_t)resp.unlocks[i].when;
    }
    rc_api_destroy_start_session_response(&resp);
    return l;
}

std::string SessionJson(const UnlockList& l)
{
    auto list = [](const std::map<uint32_t, int64_t>& m)
    {
        std::string s;
        for (const auto& e : m)
            s += (s.empty() ? "" : ",") + std::string("{\"ID\":") + std::to_string(e.first) + ",\"When\":" +
                 std::to_string((long long)e.second) + "}";
        return s;
    };
    return "{\"Success\":true,\"HardcoreUnlocks\":[" + list(l.Hard) + "],\"Unlocks\":[" + list(l.Soft) +
           "],\"ServerNow\":" + std::to_string((long long)time(nullptr)) + "}";
}

}

void RaOffline::NoteUnlock(const std::string& user, const std::string& hash, uint32_t id, bool hardcore, int64_t when)
{
    std::string body;
    if (!Load(Kind::Session, user, hash, body))
        return;     // no session kept: the next online start brings it
    UnlockList l = ParseSession(body);
    if (hardcore)
        l.Hard.emplace(id, when);
    l.Soft.emplace(id, when);
    Store(Kind::Session, user, hash, SessionJson(l));
}

std::string RaOffline::OfflineSession(const std::string& user, const std::string& hash)
{
    std::string body;
    Load(Kind::Session, user, hash, body);
    UnlockList l = ParseSession(body);
    for (const Unlock& u : Pending(user))
        if (u.Hash == hash)
            l.Soft.emplace(u.AchievementId, u.WallMs / 1000);
    return SessionJson(l);
}

bool RaOffline::MergeQueued(const std::string& body, const std::string& user, const std::string& hash, std::string& out)
{
    out.clear();
    std::vector<Unlock> mine;
    for (const Unlock& u : Pending(user))
        if (u.Hash == hash)
            mine.push_back(u);
    if (mine.empty())
        return false;
    UnlockList l = ParseSession(body);
    for (const Unlock& u : mine)
        l.Soft.emplace(u.AchievementId, u.WallMs / 1000);
    out = SessionJson(l);
    return true;
}

bool RaOffline::ReadApproval(int& verdict, int64_t& time, std::string& title, std::string& description)
{
    std::lock_guard<std::mutex> lock(Lock);
    std::string s;
    if (!RaReadFile(RootDir + "/approval", s, 4096))
        return false;
    std::vector<std::string> lines;
    size_t at = 0;
    while (at < s.size())
    {
        const size_t nl = s.find('\n', at);
        lines.push_back(s.substr(at, nl == std::string::npos ? std::string::npos : nl - at));
        if (nl == std::string::npos)
            break;
        at = nl + 1;
    }
    if (lines.size() < 2)
        return false;
    verdict = atoi(lines[0].c_str());
    time = strtoll(lines[1].c_str(), nullptr, 10);
    title = lines.size() > 2 ? lines[2] : "";
    description = lines.size() > 3 ? lines[3] : "";
    return verdict >= 0 && verdict <= 2;
}

void RaOffline::WriteApproval(int verdict, int64_t time, const std::string& title, const std::string& description,
                              const std::string& message)
{
    std::lock_guard<std::mutex> lock(Lock);
    RaWriteFileAtomic(RootDir + "/approval", std::to_string(verdict) + "\n" + std::to_string((long long)time) + "\n" +
                      Clean(title) + "\n" + Clean(description) + "\n" + Clean(message) + "\n", 0600);
}

bool RaOffline::ReadApprovalMessage(std::string& message)
{
    std::lock_guard<std::mutex> lock(Lock);
    std::string s;
    if (!RaReadFile(RootDir + "/approval", s, 4096))
        return false;
    size_t at = 0;
    for (int line = 0; line < 4; line++)
    {
        at = s.find('\n', at);
        if (at == std::string::npos)
            return false;
        at++;
    }
    const size_t nl = s.find('\n', at);
    message = s.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
    return true;
}

std::string RaOffline::SetWarningText(const std::string& s)
{
    // walk the top-level object; strings are skipped whole so a key inside one never counts
    int depth = 0;
    for (size_t i = 0; i < s.size(); i++)
    {
        const char ch = s[i];
        if (ch == '"')
        {
            size_t j = i + 1;
            std::string str;
            for (; j < s.size() && s[j] != '"'; j++)
            {
                if (s[j] == '\\' && j + 1 < s.size())
                {
                    const char e = s[++j];
                    if (e == 'n') str += '\n';
                    else if (e == 't') str += ' ';
                    else if (e == 'u' && j + 4 < s.size())
                    {
                        const unsigned cp = (unsigned)strtoul(s.substr(j + 1, 4).c_str(), nullptr, 16);
                        j += 4;
                        if (cp < 0x80) str += (char)cp;
                        else if (cp < 0x800) { str += (char)(0xC0 | (cp >> 6)); str += (char)(0x80 | (cp & 0x3F)); }
                        else { str += (char)(0xE0 | (cp >> 12)); str += (char)(0x80 | ((cp >> 6) & 0x3F)); str += (char)(0x80 | (cp & 0x3F)); }
                    }
                    else str += e;
                }
                else
                    str += s[j];
            }
            // a top-level key named Warning with a string value
            if (depth == 1 && str == "Warning")
            {
                size_t k = j + 1;
                while (k < s.size() && (s[k] == ' ' || s[k] == ':'))
                    k++;
                if (k < s.size() && s[k] == '"')
                {
                    std::string v;
                    for (size_t m = k + 1; m < s.size() && s[m] != '"'; m++)
                    {
                        if (s[m] == '\\' && m + 1 < s.size())
                        {
                            const char e = s[++m];
                            v += e == 'n' ? '\n' : e == '/' ? '/' : e;
                        }
                        else
                            v += s[m];
                    }
                    return v;
                }
                return "";
            }
            i = j;
            continue;
        }
        if (ch == '{' || ch == '[')
            depth++;
        else if (ch == '}' || ch == ']')
            depth--;
    }
    return "";
}

int RaOffline::SetWarning(const std::string& setsBody, std::string& title, std::string& description)
{
    int verdict = -1;
    rc_api_server_response_t sr {};
    sr.body = setsBody.c_str();
    sr.body_length = setsBody.size();
    sr.http_status_code = 200;
    rc_api_fetch_game_sets_response_t resp;
    if (rc_api_process_fetch_game_sets_server_response(&resp, &sr) == RC_OK && resp.response.succeeded)
    {
        bool real = false, warning = false;
        for (uint32_t s = 0; s < resp.num_sets; s++)
            for (uint32_t i = 0; i < resp.sets[s].num_achievements; i++)
            {
                const rc_api_achievement_definition_t& a = resp.sets[s].achievements[i];
                if (a.id >= 101000001u)
                {
                    if (!warning)
                    {
                        title = a.title ? a.title : "";
                        description = a.description ? a.description : "";
                    }
                    warning = true;
                }
                else
                    real = true;
            }
        verdict = warning ? 1 : real ? 0 : -1;
    }
    rc_api_destroy_fetch_game_sets_response(&resp);
    return verdict;
}

std::map<uint32_t, RaOffline::Definition> RaOffline::Definitions(const std::string& setsBody)
{
    std::map<uint32_t, Definition> out;
    rc_api_server_response_t sr {};
    sr.body = setsBody.c_str();
    sr.body_length = setsBody.size();
    sr.http_status_code = 200;
    rc_api_fetch_game_sets_response_t resp;
    if (rc_api_process_fetch_game_sets_server_response(&resp, &sr) == RC_OK && resp.response.succeeded)
    {
        for (uint32_t s = 0; s < resp.num_sets; s++)
            for (uint32_t i = 0; i < resp.sets[s].num_achievements; i++)
            {
                const rc_api_achievement_definition_t& a = resp.sets[s].achievements[i];
                Definition& d = out[a.id];
                d.Digest = RaMd5Hex(a.definition ? a.definition : "");
                d.Title = a.title ? a.title : "";
            }
    }
    rc_api_destroy_fetch_game_sets_response(&resp);
    return out;
}

// ---- the queue ----

bool RaOffline::LoadKey()
{
    const std::string path = RootDir + "/queue/.key";
    std::string k;
    if (RaReadFile(path, k, 64) && k.size() == sizeof(Key))
    {
        memcpy(Key, k.data(), sizeof(Key));
        HaveKey = true;
        return true;
    }
    uint8_t fresh[sizeof(Key)];
    if (getrandom(fresh, sizeof(fresh), 0) != (ssize_t)sizeof(fresh))
        return false;
    if (!RaWriteFileAtomic(path, std::string((const char*)fresh, sizeof(fresh)), 0600))
        return false;
    memcpy(Key, fresh, sizeof(Key));
    HaveKey = true;
    return true;
}

std::string RaOffline::Mac(const std::string& prev, const std::string& line) const
{
    // HMAC-MD5 keyed by the device secret over the previous record's MAC and this line
    uint8_t k[64] = {};
    memcpy(k, Key, sizeof(Key));
    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; i++)
    {
        ipad[i] = k[i] ^ 0x36;
        opad[i] = k[i] ^ 0x5c;
    }
    md5_state_t st;
    md5_byte_t inner[16], outer[16];
    md5_init(&st);
    md5_append(&st, ipad, 64);
    md5_append(&st, (const md5_byte_t*)prev.data(), (int)prev.size());
    md5_append(&st, (const md5_byte_t*)"\t", 1);
    md5_append(&st, (const md5_byte_t*)line.data(), (int)line.size());
    md5_finish(&st, inner);
    md5_init(&st);
    md5_append(&st, opad, 64);
    md5_append(&st, inner, 16);
    md5_finish(&st, outer);
    char hex[33];
    for (int i = 0; i < 16; i++)
        snprintf(hex + i * 2, 3, "%02x", outer[i]);
    return std::string(hex, 32);
}

std::string RaOffline::LogPath(const std::string& user)
{
    return RootDir + "/queue/" + RaSafeName(user) + ".log";
}

bool RaOffline::LoadLog(const std::string& user)
{
    if (LogUser == user && !user.empty())
        return true;
    LogUser = user;
    Records.clear();
    LastMac = kZeroMac;
    NextSeq = 1;
    if (!HaveKey && !LoadKey())
        return false;
    const std::string path = LogPath(user);
    std::string all;
    if (!RaReadFile(path, all))
        return true;    // none yet
    bool bad = false;
    std::vector<Record> recs;
    std::string prev = kZeroMac;
    uint64_t lastSeq = 0;
    size_t at = 0;
    while (at < all.size())
    {
        size_t nl = all.find('\n', at);
        if (nl == std::string::npos)
        {
            // a line cut short by a power cut while it was written: never synced, never told
            // to rc_client, so it carries nothing; the file is cut back to the last whole line
            if (truncate(path.c_str(), (off_t)at) != 0)
                bad = true;
            break;
        }
        const std::string line = all.substr(at, nl - at);
        at = nl + 1;
        const size_t lastTab = line.find_last_of('\t');
        if (lastTab == std::string::npos)
        {
            bad = true;
            break;
        }
        const std::string body = line.substr(0, lastTab), mac = line.substr(lastTab + 1);
        if (Mac(prev, body) != mac)
        {
            bad = true;
            break;
        }
        std::vector<std::string> f = SplitTabs(body);
        if (f.size() < 2 || f[1].size() != 1)
        {
            bad = true;
            break;
        }
        Record r;
        r.Seq = strtoull(f[0].c_str(), nullptr, 10);
        if (r.Seq != lastSeq + 1)
        {
            bad = true;
            break;
        }
        r.Type = f[1][0];
        r.F.assign(f.begin() + 2, f.end());
        recs.push_back(std::move(r));
        lastSeq = recs.back().Seq;
        prev = mac;
    }
    if (bad)
    {
        // set aside, never deleted: the user is told (Damaged) and the file stays for a look
        char aside[64];
        snprintf(aside, sizeof(aside), ".damaged-%lld", (long long)time(nullptr));
        rename(path.c_str(), (path + aside).c_str());
        fprintf(stderr, "ra: the offline queue of this account failed its check and was set aside (%s%s)\n",
                path.c_str(), aside);
        WasDamaged = true;
        return true;
    }
    Records = std::move(recs);
    LastMac = prev;
    NextSeq = lastSeq + 1;
    return true;
}

bool RaOffline::AppendRecord(const std::string& user, char type, const std::vector<std::string>& fields)
{
    if (!LoadLog(user))
        return false;
    std::string body = std::to_string((unsigned long long)NextSeq) + "\t" + type;
    for (const std::string& f : fields)
        body += "\t" + Clean(f);
    const std::string mac = Mac(LastMac, body);
    const std::string line = body + "\t" + mac + "\n";
    const std::string path = LogPath(user);
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    bool ok = true;
    size_t done = 0;
    while (ok && done < line.size())
    {
        const ssize_t n = write(fd, line.data() + done, line.size() - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            ok = false;
        else
            done += (size_t)n;
    }
    // on disk before anyone is told
    if (ok && fdatasync(fd) != 0)
        ok = false;
    close(fd);
    if (!ok)
    {
        // whatever part of the line landed is cut off at the next read (no line break)
        // or fails the check; the caller keeps the unlock with rc_client
        fprintf(stderr, "ra: the offline queue could not be written (%s)\n", strerror(errno));
        LogUser.clear();
        return false;
    }
    Record r;
    r.Seq = NextSeq++;
    r.Type = type;
    for (const std::string& f : fields)
        r.F.push_back(Clean(f));
    Records.push_back(std::move(r));
    LastMac = mac;
    return true;
}

bool RaOffline::Append(Unlock& u)
{
    std::lock_guard<std::mutex> lock(Lock);
    u.WallMs = WallMs();
    u.BootMs = BootMs();
    u.BootId = BootId();
    if (!LoadLog(u.User))
        return false;
    u.Seq = NextSeq;
    return AppendRecord(u.User, 'U',
                        {u.User, u.Hash, std::to_string(u.GameId), std::to_string(u.AchievementId),
                         std::to_string((long long)u.WallMs), u.BootId, std::to_string((long long)u.BootMs), u.Digest,
                         u.Title});
}

std::vector<RaOffline::Unlock> RaOffline::Pending(const std::string& user)
{
    std::lock_guard<std::mutex> lock(Lock);
    std::vector<Unlock> out;
    if (!LoadLog(user))
        return out;
    std::set<uint64_t> settled;
    for (const Record& r : Records)
        if (r.Type == 'D' && !r.F.empty())
            settled.insert(strtoull(r.F[0].c_str(), nullptr, 10));
    for (const Record& r : Records)
    {
        if (r.Type != 'U' || r.F.size() < 9 || settled.count(r.Seq))
            continue;
        Unlock u;
        u.Seq = r.Seq;
        u.User = r.F[0];
        u.Hash = r.F[1];
        u.GameId = (uint32_t)strtoul(r.F[2].c_str(), nullptr, 10);
        u.AchievementId = (uint32_t)strtoul(r.F[3].c_str(), nullptr, 10);
        u.WallMs = strtoll(r.F[4].c_str(), nullptr, 10);
        u.BootId = r.F[5];
        u.BootMs = strtoll(r.F[6].c_str(), nullptr, 10);
        u.Digest = r.F[7];
        u.Title = r.F[8];
        out.push_back(std::move(u));
    }
    return out;
}

bool RaOffline::Settle(const std::string& user, uint64_t seq, const std::string& outcome, const std::string& reason)
{
    std::lock_guard<std::mutex> lock(Lock);
    return AppendRecord(user, 'D', {std::to_string((unsigned long long)seq), outcome, reason});
}

std::vector<RaOffline::Refused> RaOffline::Refusals(const std::string& user)
{
    std::lock_guard<std::mutex> lock(Lock);
    std::vector<Refused> out;
    if (!LoadLog(user))
        return out;
    std::map<uint64_t, const Record*> unlocks;
    for (const Record& r : Records)
        if (r.Type == 'U')
            unlocks[r.Seq] = &r;
    for (const Record& r : Records)
    {
        if (r.Type == 'D' && r.F.size() >= 3 && r.F[1] == "refused")
        {
            auto it = unlocks.find(strtoull(r.F[0].c_str(), nullptr, 10));
            if (it == unlocks.end() || it->second->F.size() < 9)
                continue;
            Refused x;
            x.GameId = (uint32_t)strtoul(it->second->F[2].c_str(), nullptr, 10);
            x.AchievementId = (uint32_t)strtoul(it->second->F[3].c_str(), nullptr, 10);
            x.WallMs = strtoll(it->second->F[4].c_str(), nullptr, 10);
            x.Title = it->second->F[8];
            x.Reason = r.F[2];
            out.push_back(std::move(x));
        }
        else if (r.Type == 'R' && r.F.size() >= 5)
        {
            Refused x;
            x.AchievementId = (uint32_t)strtoul(r.F[0].c_str(), nullptr, 10);
            x.GameId = (uint32_t)strtoul(r.F[1].c_str(), nullptr, 10);
            x.WallMs = strtoll(r.F[2].c_str(), nullptr, 10);
            x.Title = r.F[3];
            x.Reason = r.F[4];
            out.push_back(std::move(x));
        }
    }
    std::reverse(out.begin(), out.end());
    return out;
}

void RaOffline::CompactIfSettled(const std::string& user)
{
    std::vector<Refused> keep;
    {
        std::lock_guard<std::mutex> lock(Lock);
        if (!LoadLog(user) || Records.empty())
            return;
        std::set<uint64_t> settled;
        for (const Record& r : Records)
            if (r.Type == 'D' && !r.F.empty())
                settled.insert(strtoull(r.F[0].c_str(), nullptr, 10));
        for (const Record& r : Records)
            if (r.Type == 'U' && !settled.count(r.Seq))
                return;     // something still waits
    }
    keep = Refusals(user);
    std::reverse(keep.begin(), keep.end());
    std::lock_guard<std::mutex> lock(Lock);
    // the settled unlocks leave the device: a fresh log with the refusals only
    const std::string path = LogPath(user);
    rename(path.c_str(), (path + ".old").c_str());
    LogUser.clear();
    LoadLog(user);
    for (const Refused& x : keep)
        AppendRecord(user, 'R', {std::to_string(x.AchievementId), std::to_string(x.GameId),
                                 std::to_string((long long)x.WallMs), x.Title, x.Reason});
    unlink((path + ".old").c_str());
}

void RaOffline::ForgetRefusals(const std::string& user)
{
    std::lock_guard<std::mutex> lock(Lock);
    if (!LoadLog(user) || Records.empty())
        return;
    // rewrite the log with the waiting unlocks only (a fresh chain)
    std::set<uint64_t> settled;
    for (const Record& r : Records)
        if (r.Type == 'D' && !r.F.empty())
            settled.insert(strtoull(r.F[0].c_str(), nullptr, 10));
    std::vector<Record> waiting;
    for (const Record& r : Records)
        if (r.Type == 'U' && !settled.count(r.Seq))
            waiting.push_back(r);
    const std::string path = LogPath(user);
    rename(path.c_str(), (path + ".old").c_str());
    LogUser.clear();
    LoadLog(user);
    for (const Record& r : waiting)
        AppendRecord(user, 'U', r.F);
    unlink((path + ".old").c_str());
}

}
