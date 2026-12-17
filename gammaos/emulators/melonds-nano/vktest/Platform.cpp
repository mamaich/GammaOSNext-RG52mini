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

// Minimal Platform implementation for the headless Vulkan test tool: stdio
// files, std::thread based threading, logging to stderr. Multiplayer, network,
// camera, microphone, AAC, add-ons and dynamic libraries are not available,
// like a frontend built without those features.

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
#include "vktest.h"

namespace melonDS::Platform
{

void SignalStop(StopReason reason, void* userdata)
{
    fprintf(stderr, "[vktest] emulator stopped, reason %d\n", (int)reason);
    VKTest_SignalStop();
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
    if (level == LogLevel::Debug && !VKTest_Verbose())
        return;

    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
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
    const std::string& path = VKTest_SavePath();
    if (path.empty() || !savedata || savelen == 0)
        return;

    // the whole save is rewritten, the core hands us the complete buffer
    FILE* f = fopen(path.c_str(), "wb");
    if (!f)
    {
        fprintf(stderr, "[vktest] could not write save %s\n", path.c_str());
        return;
    }
    fwrite(savedata, 1, savelen, f);
    fclose(f);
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

void MP_Begin(void* userdata) {}
void MP_End(void* userdata) {}
int MP_SendPacket(u8* data, int len, u64 timestamp, void* userdata) { return 0; }
int MP_RecvPacket(u8* data, u64* timestamp, void* userdata) { return 0; }
int MP_SendCmd(u8* data, int len, u64 timestamp, void* userdata) { return 0; }
int MP_SendReply(u8* data, int len, u64 timestamp, u16 aid, void* userdata) { return 0; }
int MP_SendAck(u8* data, int len, u64 timestamp, void* userdata) { return 0; }
int MP_RecvHostPacket(u8* data, u64* timestamp, void* userdata) { return 0; }
u16 MP_RecvReplies(u8* data, u64 timestamp, u16 aidmask, void* userdata) { return 0; }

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

void Mic_Start(void* userdata) {}
void Mic_Stop(void* userdata) {}
int Mic_ReadInput(s16* data, int maxlength, void* userdata) { return 0; }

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
