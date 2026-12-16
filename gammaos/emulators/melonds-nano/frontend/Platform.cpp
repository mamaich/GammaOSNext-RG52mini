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

// Platform implementation of melonds-nano: stdio files, std::thread based
// threading, logging to stderr, saves written by a background thread so a
// save flush never stalls a frame. The microphone is the device's (MicIn.h).
// Multiplayer, network, camera, AAC, add-ons and dynamic libraries are not
// available.

#include <android/log.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include "Platform.h"
#include "SPI_Firmware.h"
#include "MPInterface.h"
#include "Netplay.h"
#include "frontend.h"
#include "MicIn.h"
#include "DualDs.h"
#include "DualLink.h"

namespace melonDS::Platform
{

void SignalStop(StopReason reason, void* userdata)
{
    // (a dual session's second DS: nothing of it is shown, the session goes on)
    if (MelonNano::DualDs::IsB(userdata))
    {
        fprintf(stderr, "dualds: DS B stopped, reason %d\n", (int)reason);
        return;
    }
    fprintf(stderr, "melonds-nano: emulator stopped, reason %d\n", (int)reason);
    MelonNano::SignalStop();
}

static std::string GetModeString(FileMode mode, bool exists)
{
    std::string mstr;

    if (mode & FileMode::Read)
    {
        if (mode & FileMode::Write)
        {
            if ((mode & FileMode::Preserve) && exists)
                mstr = "r+";
            else
                mstr = "w+";
        }
        else
            mstr = "r";
    }
    else if (mode & FileMode::Write)
    {
        if (mode & FileMode::Append)
            mstr = "a";
        else if ((mode & FileMode::Preserve) && exists)
            mstr = "r+";
        else
            mstr = "w";
    }

    if (!(mode & FileMode::Text))
        mstr += "b";

    return mstr;
}

std::string GetLocalFilePath(const std::string& filename)
{
    return filename;
}

FileHandle* OpenFile(const std::string& path, FileMode mode)
{
    if ((mode & FileMode::ReadWrite) == FileMode::None)
        return nullptr;

    bool exists = access(path.c_str(), F_OK) == 0;

    // a file that must already exist
    if (!exists)
    {
        if (!(mode & FileMode::Write))
            return nullptr;
        if (mode & FileMode::NoCreate)
            return nullptr;
    }

    std::string mstr = GetModeString(mode, exists);
    FILE* f = fopen(path.c_str(), mstr.c_str());
    return reinterpret_cast<FileHandle*>(f);
}

FileHandle* OpenLocalFile(const std::string& path, FileMode mode)
{
    return OpenFile(GetLocalFilePath(path), mode);
}

bool FileExists(const std::string& name)
{
    return access(name.c_str(), F_OK) == 0;
}

bool LocalFileExists(const std::string& name)
{
    return FileExists(GetLocalFilePath(name));
}

bool CheckFileWritable(const std::string& filepath)
{
    if (access(filepath.c_str(), F_OK) == 0)
        return access(filepath.c_str(), W_OK) == 0;

    // does not exist yet: writable if it can be created
    FILE* f = fopen(filepath.c_str(), "ab");
    if (!f)
        return false;
    fclose(f);
    remove(filepath.c_str());
    return true;
}

bool CheckLocalFileWritable(const std::string& filepath)
{
    return CheckFileWritable(GetLocalFilePath(filepath));
}

bool CloseFile(FileHandle* file)
{
    return fclose(reinterpret_cast<FILE*>(file)) == 0;
}

bool IsEndOfFile(FileHandle* file)
{
    return feof(reinterpret_cast<FILE*>(file)) != 0;
}

bool FileReadLine(char* str, int count, FileHandle* file)
{
    return fgets(str, count, reinterpret_cast<FILE*>(file)) != nullptr;
}

u64 FilePosition(FileHandle* file)
{
    return (u64)ftello(reinterpret_cast<FILE*>(file));
}

bool FileSeek(FileHandle* file, s64 offset, FileSeekOrigin origin)
{
    int stdorigin;
    switch (origin)
    {
        case FileSeekOrigin::Start: stdorigin = SEEK_SET; break;
        case FileSeekOrigin::Current: stdorigin = SEEK_CUR; break;
        case FileSeekOrigin::End: stdorigin = SEEK_END; break;
        default: return false;
    }

    return fseeko(reinterpret_cast<FILE*>(file), offset, stdorigin) == 0;
}

void FileRewind(FileHandle* file)
{
    rewind(reinterpret_cast<FILE*>(file));
}

u64 FileRead(void* data, u64 size, u64 count, FileHandle* file)
{
    return fread(data, size, count, reinterpret_cast<FILE*>(file));
}

bool FileFlush(FileHandle* file)
{
    return fflush(reinterpret_cast<FILE*>(file)) == 0;
}

u64 FileWrite(const void* data, u64 size, u64 count, FileHandle* file)
{
    return fwrite(data, size, count, reinterpret_cast<FILE*>(file));
}

u64 FileWriteFormatted(FileHandle* file, const char* fmt, ...)
{
    if (fmt == nullptr)
        return 0;

    va_list args;
    va_start(args, fmt);
    int ret = vfprintf(reinterpret_cast<FILE*>(file), fmt, args);
    va_end(args);
    return ret < 0 ? 0 : (u64)ret;
}

u64 FileLength(FileHandle* file)
{
    FILE* f = reinterpret_cast<FILE*>(file);
    off_t pos = ftello(f);
    fseeko(f, 0, SEEK_END);
    off_t len = ftello(f);
    fseeko(f, pos, SEEK_SET);
    return len < 0 ? 0 : (u64)len;
}

void Log(LogLevel level, const char* fmt, ...)
{
    if (fmt == nullptr)
        return;
    if (level == LogLevel::Debug && !MelonNano::Verbose())
        return;

    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    // (the local wireless link's own lines, which say what it did and why, also go to the system log:
    // there are few of them, one when something changes)
    if (level >= LogLevel::Info && strncmp(fmt, "LAN: ", 5) == 0)
    {
        va_start(args, fmt);
        __android_log_vprint(ANDROID_LOG_INFO, "melonds-nano", fmt, args);
        va_end(args);
    }
}

struct Thread
{
    std::thread T;
};

Thread* Thread_Create(std::function<void()> func)
{
    Thread* t = new Thread;
    t->T = std::thread(std::move(func));
    return t;
}

void Thread_Free(Thread* thread)
{
    if (!thread)
        return;
    // matches the Qt frontend, which terminates a running thread: here the
    // thread is detached so the process does not abort on destruction
    if (thread->T.joinable())
        thread->T.detach();
    delete thread;
}

void Thread_Wait(Thread* thread)
{
    if (thread && thread->T.joinable())
        thread->T.join();
}

struct Semaphore
{
    std::mutex M;
    std::condition_variable CV;
    int Count = 0;
};

Semaphore* Semaphore_Create()
{
    return new Semaphore;
}

void Semaphore_Free(Semaphore* sema)
{
    delete sema;
}

void Semaphore_Reset(Semaphore* sema)
{
    std::lock_guard<std::mutex> lock(sema->M);
    sema->Count = 0;
}

void Semaphore_Wait(Semaphore* sema)
{
    std::unique_lock<std::mutex> lock(sema->M);
    sema->CV.wait(lock, [sema] { return sema->Count > 0; });
    sema->Count--;
}

bool Semaphore_TryWait(Semaphore* sema, int timeout_ms)
{
    std::unique_lock<std::mutex> lock(sema->M);
    if (timeout_ms <= 0)
    {
        if (sema->Count <= 0)
            return false;
    }
    else if (!sema->CV.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                [sema] { return sema->Count > 0; }))
    {
        return false;
    }
    sema->Count--;
    return true;
}

void Semaphore_Post(Semaphore* sema, int count)
{
    {
        std::lock_guard<std::mutex> lock(sema->M);
        sema->Count += count;
    }
    if (count == 1)
        sema->CV.notify_one();
    else
        sema->CV.notify_all();
}

struct Mutex
{
    std::mutex M;
};

Mutex* Mutex_Create()
{
    return new Mutex;
}

void Mutex_Free(Mutex* mutex)
{
    delete mutex;
}

void Mutex_Lock(Mutex* mutex)
{
    mutex->M.lock();
}

void Mutex_Unlock(Mutex* mutex)
{
    mutex->M.unlock();
}

bool Mutex_TryLock(Mutex* mutex)
{
    return mutex->M.try_lock();
}

void Sleep(u64 usecs)
{
    std::this_thread::sleep_for(std::chrono::microseconds(usecs));
}

static const auto StartTime = std::chrono::steady_clock::now();

u64 GetMSCount()
{
    return (u64)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - StartTime).count();
}

u64 GetUSCount()
{
    return (u64)std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - StartTime).count();
}

void WriteNDSSave(const u8* savedata, u32 savelen, u32 writeoffset, u32 writelen, void* userdata)
{
    // (a dual session's second DS keeps its save in its memory, see DualDs.h)
    if (MelonNano::DualDs::DropSave(userdata))
        return;
    // the core hands over the complete save; the writer thread persists it
    MelonNano::QueueSave(savedata, savelen);
}

void WriteGBASave(const u8* savedata, u32 savelen, u32 writeoffset, u32 writelen, void* userdata)
{
    // no GBA cartridge is ever inserted
}

void WriteFirmware(const Firmware& firmware, u32 writeoffset, u32 writelen, void* userdata)
{
    // the generated firmware is not persisted
}

void WriteDateTime(int year, int month, int day, int hour, int minute, int second, void* userdata)
{
}

// Local wireless: melonDS's multiplayer interface (src/net/MPInterface), a dummy until a
// session is opened on the Netplay page, then its LAN mode. One console, one instance: 0.
// In a dual session (DualDs.h) the two DSes of the process are linked in emulated time
// instead (DualLink.h), whatever the Netplay page has.
namespace
{
inline bool Linked() { return MelonNano::DualLink::Active(); }
inline int LinkInst(void* userdata) { return MelonNano::DualDs::Inst(userdata); }
}
void MP_Begin(void* userdata)
{
    if (Linked())
        return MelonNano::DualLink::Begin(LinkInst(userdata));
    MPInterface::Get().Begin(0);
}
void MP_End(void* userdata)
{
    if (Linked())
        return MelonNano::DualLink::End(LinkInst(userdata));
    MPInterface::Get().End(0);
}
namespace
{
long long MpNowUs()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

// The wait for the other console's frame, for one direction (the host's for the replies, a
// joined console's for the host). melonDS waits its full time at every call, answered or not:
// a console whose game has left the wireless group for a moment (games do, between a lobby
// and the play) leaves the other waiting that long a dozen times a frame, at one to three
// frames a second, and too slow to be there when the first comes back. A real console hears
// nothing and goes on. So: after a few calls in a row with no answer the wait is dropped, and
// one call in a while still waits in full to hear the other console when it answers again.
// The wait is dropped only once the other console has not answered for kQuietAfterUs: an
// emulated console also stands still for a moment now and then (code compiled, a shader
// built, the storage slow: 150 to 700 ms at Diddy Kong Racing's race start), and a console
// that stopped waiting for it at once repeated its command at full speed meanwhile, a hundred
// times and more, every one of them reported to the other as unanswered: the other gave up
// ("lost connection to host"). Waiting for it, this console goes on at a crawl and repeats a
// few times. A game that has left the group says so (a goodbye, its radio off), and LAN.cpp
// no longer waits for it then.
struct MpWait
{
    int Misses = 0;
    bool Quiet = false;
    long long ProbeUs = 0;
    long long HeardUs = 0;

    // (before a call: the wait to use, in ms)
    int Before(int fullMs)
    {
        if (!Quiet)
            return fullMs;
        const long long now = MpNowUs();
        if (now - ProbeUs >= kProbeEveryUs)
        {
            ProbeUs = now;
            return fullMs;
        }
        return 0;
    }
    void After(bool got)
    {
        const long long now = MpNowUs();
        if (!HeardUs)
            HeardUs = now;
        if (got)
        {
            Misses = 0;
            Quiet = false;
            HeardUs = now;
        }
        else if (!Quiet && ++Misses >= kMissesToQuiet && now - HeardUs >= kQuietAfterUs)
        {
            Quiet = true;
            ProbeUs = now;
        }
    }

    static constexpr int kMissesToQuiet = 4;
    static constexpr long long kQuietAfterUs = 1500 * 1000;
    static constexpr long long kProbeEveryUs = 400 * 1000;
};
MpWait sReplyWait, sHostWait;
int sFullWaitMs = 0;

// An association response (the frame by which a host lets a console into its group): the
// wireless frame's control field is at 12.
bool IsAssocResponse(const u8* data, int len)
{
    return data && len >= 14 && data[12] == 0x10 && data[13] == 0x00;
}

// (the interface's wait as the session set it; read once per session, see Netplay.cpp)
int FullWaitMs()
{
    return sFullWaitMs > 0 ? sFullWaitMs : 25;
}
} // namespace

// (what MelonNano::Netplay::SetExchangeWait does, defined at the end of this file)
void MpSetFullWait(int ms)
{
    sFullWaitMs = ms;
    sReplyWait = MpWait();
    sHostWait = MpWait();
}

int MP_SendPacket(u8* data, int len, u64 timestamp, void* userdata)
{
    if (Linked())
        return MelonNano::DualLink::SendPacket(LinkInst(userdata), data, len, timestamp);
    // (the host's time frame, see Wifi.cpp USTimer: sent only while the session wants it)
    if (len == 16 && data[0] == 'G' && data[1] == 'T' && data[2] == 'I' && data[3] == 'M')
    {
        if (!MelonNano::Netplay::HostTimeWanted())
            return len;
        return MPInterface::Get().SendPacket(0, data, len, timestamp);
    }
    MelonNano::Netplay::NoteExchange(2, 0, true);
    // (a console is let into the group: its replies are waited for in full again from the
    // first command on. A wait still dropped from the console that left before it would lose
    // the new one's first replies, and a game that forms its group again counts on them)
    if (IsAssocResponse(data, len))
        sReplyWait = MpWait();
    return MPInterface::Get().SendPacket(0, data, len, timestamp);
}
int MP_RecvPacket(u8* data, u64* timestamp, void* userdata)
{
    if (Linked())
        return MelonNano::DualLink::RecvPacket(LinkInst(userdata), data, timestamp);
    const int got = MPInterface::Get().RecvPacket(0, data, timestamp);
    // (this console is let into a group: the host's frames are waited for in full again)
    if (got > 0 && IsAssocResponse(data, got))
        sHostWait = MpWait();
    return got;
}
int MP_SendCmd(u8* data, int len, u64 timestamp, void* userdata)
{
    if (Linked())
        return MelonNano::DualLink::SendCmd(LinkInst(userdata), data, len, timestamp);
    MelonNano::Netplay::NoteExchange(2, 0, true);
    return MPInterface::Get().SendCmd(0, data, len, timestamp);
}
int MP_SendReply(u8* data, int len, u64 timestamp, u16 aid, void* userdata)
{
    if (Linked())
        return MelonNano::DualLink::SendReply(LinkInst(userdata), data, len, timestamp, aid);
    MelonNano::Netplay::NoteExchange(2, 0, true);
    return MPInterface::Get().SendReply(0, data, len, timestamp, aid);
}
int MP_SendAck(u8* data, int len, u64 timestamp, void* userdata)
{
    if (Linked())
        return MelonNano::DualLink::SendAck(LinkInst(userdata), data, len, timestamp);
    return MPInterface::Get().SendAck(0, data, len, timestamp);
}
int MP_RecvHostPacket(u8* data, u64* timestamp, void* userdata)
{
    if (Linked())
        return MelonNano::DualLink::RecvHostPacket(LinkInst(userdata), data, timestamp);
    MPInterface::Get().SetRecvTimeout(sHostWait.Before(FullWaitMs()));
    const long long t0 = MpNowUs();
    const int got = MPInterface::Get().RecvHostPacket(0, data, timestamp);
    sHostWait.After(got > 0);
    MelonNano::Netplay::NoteExchange(1, MpNowUs() - t0, got > 0);
    return got;
}
u16 MP_RecvReplies(u8* data, u64 timestamp, u16 aidmask, void* userdata)
{
    if (Linked())
        return MelonNano::DualLink::RecvReplies(LinkInst(userdata), data, timestamp, aidmask);
    MPInterface::Get().SetRecvTimeout(sReplyWait.Before(FullWaitMs()));
    const long long t0 = MpNowUs();
    const u16 got = MPInterface::Get().RecvReplies(0, data, timestamp, aidmask);
    sReplyWait.After(got != 0);
    MelonNano::Netplay::NoteExchange(0, MpNowUs() - t0, got != 0);
    return got;
}

int Net_SendPacket(u8* data, int len, void* userdata) { return 0; }
int Net_RecvPacket(u8* data, void* userdata) { return 0; }

void Camera_Start(int num, void* userdata) {}
void Camera_Stop(int num, void* userdata) {}

void Camera_CaptureFrame(int num, u32* frame, int width, int height, bool yuv, void* userdata)
{
    // black frame, in the requested format
    if (!frame)
        return;
    if (yuv)
    {
        // Y=0, U=V=128 per pixel pair
        for (int i = 0; i < (width * height) / 2; i++)
            frame[i] = 0x80008000;
    }
    else
    {
        for (int i = 0; i < width * height; i++)
            frame[i] = 0xFF000000;
    }
}

// the device's microphone (MicIn.h); none: the game hears silence. In a dual session the
// microphone is an input (DualDs.h): the device's is opened when this console's player's DS
// (DS A) listens and only its level goes to the frame's input; each DS reads noise of its
// player's level, the same on every console
void Mic_Start(void* userdata)
{
    if (MelonNano::DualDs::Wanted() && MelonNano::DualDs::IsB(userdata))
        return;
    if (MelonNano::MicIn* mic = MelonNano::GetMicIn())
        mic->GameStart();
}

void Mic_Stop(void* userdata)
{
    if (MelonNano::DualDs::Wanted() && MelonNano::DualDs::IsB(userdata))
        return;
    if (MelonNano::MicIn* mic = MelonNano::GetMicIn())
        mic->GameStop();
}

int Mic_ReadInput(s16* data, int maxlength, void* userdata)
{
    if (MelonNano::DualDs::Wanted())
        return MelonNano::DualDs::MicRead(userdata, data, maxlength);
    MelonNano::MicIn* mic = MelonNano::GetMicIn();
    return mic ? mic->Read(data, maxlength) : 0;
}

AACDecoder* AAC_Init() { return nullptr; }
void AAC_DeInit(AACDecoder* dec) {}
bool AAC_Configure(AACDecoder* dec, int frequency, int channels) { return false; }
bool AAC_DecodeFrame(AACDecoder* dec, const void* input, int inputlen, void* output, int outputlen) { return false; }

bool Addon_KeyDown(KeyType type, void* userdata) { return false; }
void Addon_RumbleStart(u32 len, void* userdata) {}
void Addon_RumbleStop(void* userdata) {}

float Addon_MotionQuery(MotionQueryType type, void* userdata)
{
    // a console lying flat: gravity along Z
    if (type == MotionAccelerationZ)
        return 9.80665f;
    return 0.0f;
}

DynamicLibrary* DynamicLibrary_Load(const char* lib) { return nullptr; }
void DynamicLibrary_Unload(DynamicLibrary* lib) {}
void* DynamicLibrary_LoadFunction(DynamicLibrary* lib, const char* name) { return nullptr; }

}

void MelonNano::Netplay::SetExchangeWait(int ms)
{
    melonDS::Platform::MpSetFullWait(ms);
}
