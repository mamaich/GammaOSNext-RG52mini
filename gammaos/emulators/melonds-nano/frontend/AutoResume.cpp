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

#include "AutoResume.h"
#include "MenuLang.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <vector>

#ifndef MELONDS_NANO_AUTORESUME_HOST_TEST
#include "DSi.h"
#include "NDS.h"
#endif
#include "Savestate.h"

namespace MelonNano
{
namespace AutoResume
{

namespace
{

// every state holds the DS's 4 MB of main RAM at least (melonDS keeps the whole 16 MB block)
constexpr uint64_t kMinStateBytes = 4u * 1024u * 1024u;
constexpr size_t kHeaderBytes = 16, kSectionHeaderBytes = 16;

uint32_t Le32(const uint8_t* p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}
uint16_t Le16(const uint8_t* p)
{
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}

// the bytes at off, from memory or from the file
struct Reader
{
    const uint8_t* Mem = nullptr;
    int Fd = -1;
    uint64_t Len = 0;
    bool Read(uint64_t off, void* out, size_t n) const
    {
        if (off > Len || n > Len - off)
            return false;
        if (Mem)
        {
            memcpy(out, Mem + off, n);
            return true;
        }
        size_t done = 0;
        while (done < n)
        {
            const ssize_t r = pread(Fd, (uint8_t*)out + done, n - done, (off_t)(off + done));
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                return false;
            done += (size_t)r;
        }
        return true;
    }
};

FileCheck Walk(const Reader& rd, uint32_t consoleWord, uint32_t* found, bool& readFailed)
{
    readFailed = false;
    if (rd.Len < kMinStateBytes)
        return FileCheck::TooSmall;
    uint8_t h[kHeaderBytes];
    if (!rd.Read(0, h, sizeof(h)))
    {
        readFailed = true;
        return FileCheck::Unreadable;
    }
    if (memcmp(h, "MELN", 4) != 0 || Le16(h + 4) != SAVESTATE_MAJOR || Le16(h + 6) > SAVESTATE_MINOR || Le32(h + 8) != rd.Len)
        return FileCheck::BadHeader;
    // the sections, one after the other up to the end the header gives
    bool console = false;
    uint64_t off = kHeaderBytes;
    int guard = 0;
    while (off < rd.Len)
    {
        uint8_t s[kSectionHeaderBytes];
        if (rd.Len - off < kSectionHeaderBytes || ++guard > 4096)
            return FileCheck::BadSections;
        if (!rd.Read(off, s, sizeof(s)))
        {
            readFailed = true;
            return FileCheck::Unreadable;
        }
        const uint32_t len = Le32(s + 4);
        if (len < kSectionHeaderBytes || len > rd.Len - off)
            return FileCheck::BadSections;
        if (memcmp(s, "NDSG", 4) == 0 && !console)
        {
            // its first word: the console the state was made on (NDS::DoSavestate)
            uint8_t w[4];
            if (len < kSectionHeaderBytes + 4)
                return FileCheck::BadSections;
            if (!rd.Read(off + kSectionHeaderBytes, w, sizeof(w)))
            {
                readFailed = true;
                return FileCheck::Unreadable;
            }
            console = true;
            if (found)
                *found = Le32(w);
            if (Le32(w) != consoleWord)
                return FileCheck::OtherConsole;
        }
        off += len;
    }
    return console ? FileCheck::Ok : FileCheck::NoConsole;
}

}

const char* CheckName(FileCheck c)
{
    switch (c)
    {
        case FileCheck::Ok: return "fine";
        case FileCheck::Missing: return "missing";
        case FileCheck::Unreadable: return "unreadable";
        case FileCheck::TooSmall: return "too short";
        case FileCheck::BadHeader: return "a bad header";
        case FileCheck::BadSections: return "a broken section chain";
        case FileCheck::NoConsole: return "no console section";
        case FileCheck::OtherConsole: return "made in the other console mode";
    }
    return "?";
}

FileCheck CheckBytes(const uint8_t* data, size_t len, uint32_t consoleWord, uint32_t* found)
{
    if (!data || !len)
        return FileCheck::Missing;
    Reader rd;
    rd.Mem = data;
    rd.Len = len;
    bool readFailed = false;
    return Walk(rd, consoleWord, found, readFailed);
}

FileCheck CheckFile(const std::string& path, uint32_t consoleWord, uint32_t* found)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0)
        return errno == ENOENT ? FileCheck::Missing : FileCheck::Unreadable;
    if (!S_ISREG(st.st_mode))
        return FileCheck::Unreadable;
    if (st.st_size <= 0)
        return FileCheck::Missing;
    Reader rd;
    rd.Fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (rd.Fd < 0)
        return FileCheck::Unreadable;
    rd.Len = (uint64_t)st.st_size;
    bool readFailed = false;
    const FileCheck c = Walk(rd, consoleWord, found, readFailed);
    close(rd.Fd);
    return c;
}

#ifndef MELONDS_NANO_AUTORESUME_HOST_TEST
uint32_t ConsoleWord(melonDS::NDS& nds)
{
    // (NDS::GetSavestateConfig and DSi::GetSavestateConfig, which are protected)
    uint32_t word = 0;
    if (nds.ConsoleType == 1)
    {
        word |= SC_Console_DSi;
        if (static_cast<melonDS::DSi&>(nds).DSP.GetDSPHLE())
            word |= SC_DSi_DSPHLE;
    }
    return word;
}
#endif

const char* ConsoleName(uint32_t word)
{
    return (word & SC_Console_DSi) ? "DSi mode" : "DS mode";
}

bool NeedsCheck(const Inputs& in)
{
    return in.Allowed && (in.Setting || in.ResumeAsked) && in.Exists && !(in.Hardcore && !in.ResumeAsked) &&
           !in.MarkerLeft;
}

Plan Decide(const Inputs& in)
{
    if (!in.Allowed || !(in.Setting || in.ResumeAsked) || !in.Exists)
        return Plan::Fresh;
    // hardcore boots fresh and stays hardcore; the resume the player picked in the
    // hardcore restart dialog is that player's choice of softcore
    if (in.Hardcore && !in.ResumeAsked)
        return Plan::FreshHardcore;
    if (in.MarkerLeft)
        return Plan::SetAsideCrashed;
    switch (in.Check)
    {
        case FileCheck::Ok: return Plan::Load;
        case FileCheck::Missing: return Plan::Fresh;
        case FileCheck::OtherConsole: return Plan::OtherConsole;
        default: return Plan::SetAsideDamaged;
    }
}

const char* PlanName(Plan p)
{
    switch (p)
    {
        case Plan::Fresh: return "fresh";
        case Plan::FreshHardcore: return "fresh (hardcore)";
        case Plan::Load: return "load";
        case Plan::SetAsideCrashed: return "set aside (its last start crashed), fresh";
        case Plan::SetAsideDamaged: return "set aside (damaged), fresh";
        case Plan::OtherConsole: return "fresh (the other console mode's)";
        case Plan::LoadFailed: return "the load failed: set aside, started over";
    }
    return "?";
}

// ---- the slot ----

void Slot::Init(const std::string& state, const std::string& thumb)
{
    StatePath = state;
    ThumbPath = thumb;
    // <dir>/<base>_9.mst -> <dir>/<base>_9.loading
    const size_t dot = state.rfind('.');
    const size_t slash = state.rfind('/');
    MarkerPath = (dot != std::string::npos && (slash == std::string::npos || dot > slash) ? state.substr(0, dot) : state) +
                 ".loading";
    IsArmed.store(false, std::memory_order_relaxed);
}

bool Slot::Exists() const
{
    struct stat st;
    return !StatePath.empty() && stat(StatePath.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

bool Slot::MarkerLeft() const
{
    return !MarkerPath.empty() && access(MarkerPath.c_str(), F_OK) == 0;
}

void Slot::Arm()
{
    // synced: a kernel that goes down mid-load (a hang held on the power key) keeps it too
    const int fd = open(MarkerPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
    {
        fprintf(stderr, "autosave: the marker %s could not be made (%s)\n", MarkerPath.c_str(), strerror(errno));
        return;
    }
    static const char kText[] = "melonds-nano loads the autosave from this start; a start that finds this file\n"
                                "sets the autosave aside (its load never showed a frame)\n";
    if (write(fd, kText, sizeof(kText) - 1) < 0) {}
    fsync(fd);
    close(fd);
    IsArmed.store(true, std::memory_order_relaxed);
}

void Slot::Disarm()
{
    if (!IsArmed.exchange(false, std::memory_order_relaxed))
        return;
    if (unlink(MarkerPath.c_str()) != 0 && errno != ENOENT)
        fprintf(stderr, "autosave: the marker %s could not be removed (%s)\n", MarkerPath.c_str(), strerror(errno));
}

bool Slot::SetAside(std::string& now)
{
    const std::string bad = StatePath + ".bad";
    now = bad;
    const bool ok = rename(StatePath.c_str(), bad.c_str()) == 0;
    if (!ok)
        fprintf(stderr, "autosave: %s could not be set aside (%s)\n", StatePath.c_str(), strerror(errno));
    if (!ThumbPath.empty() && access(ThumbPath.c_str(), F_OK) == 0)
        rename(ThumbPath.c_str(), (ThumbPath + ".bad").c_str());
    unlink(MarkerPath.c_str());
    IsArmed.store(false, std::memory_order_relaxed);
    return ok;
}

void Slot::Written(const std::string& path)
{
    // a marker this run never armed (a hardcore start left the slot and its marker
    // alone): the new file replaced the state it was about
    if (path == StatePath && !IsArmed.load(std::memory_order_relaxed) && access(MarkerPath.c_str(), F_OK) == 0)
    {
        unlink(MarkerPath.c_str());
        fprintf(stderr, "autosave: the new autosave replaced the one a start had marked\n");
    }
}

// ---- the cards ----

Notice NoticeFor(Plan p, const std::string& setAsideName, uint32_t fileWord, uint32_t consoleWord)
{
    Notice n;
    std::string kept = setAsideName;
    const size_t slash = kept.rfind('/');
    if (slash != std::string::npos)
        kept = kept.substr(slash + 1);
    switch (p)
    {
        case Plan::SetAsideCrashed:
            n.Title = "Started fresh";
            n.Line = MenuLang::F("The autosave stopped the last start of this game. It is kept as %s", kept.c_str());
            break;
        case Plan::SetAsideDamaged:
            n.Title = "Started fresh";
            n.Line = MenuLang::F("The autosave is damaged. It is kept as %s", kept.c_str());
            break;
        case Plan::LoadFailed:
            n.Title = "Started fresh";
            n.Line = MenuLang::F("The autosave could not be loaded. It is kept as %s", kept.c_str());
            break;
        case Plan::OtherConsole:
            n.Title = "Started fresh";
            n.Line = MenuLang::F("The autosave is from %s, the game runs in %s", MenuLang::T(ConsoleName(fileWord)),
                                 MenuLang::T(ConsoleName(consoleWord)));
            break;
        default:
            break;
    }
    return n;
}

}
}
