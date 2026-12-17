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

#include "Settings.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

#include <android/log.h>

#include "InputMap.h"
#include "NanoProps.h"
#include "UserDirs.h"

namespace MelonNano
{
namespace Settings
{

namespace
{

const std::vector<KeyInfo> kTable = []
{
    std::vector<KeyInfo> table = {
    //  key                    default     per game  restart
    {Key::Scale,               "4",        true,     false},
    {Key::SwapScreens,         "0",        true,     false},
    {Key::SeamJoin,            "1",        true,     false},
    {Key::ScreenFit,           "0",        true,     false},
    {Key::TopScale,            "100",      true,     false},
    {Key::BottomScale,         "100",      true,     false},
    {Key::MotionSmooth,        "0",        true,     false},
    {Key::FpsCounter,          "0",        true,     false},
    {Key::FfLimit,             "300",      true,     false},
    {Key::MenuAccent,          "0",        false,    false},
    {Key::Shader,              "",         true,     false},
    {Key::Volume,              "100",      true,     false},
    {Key::AudioLatency,        "4",        true,     true},
    {Key::Mic,                 "1",        true,     false},
    {Key::MicLevel,            "1",        true,     false},
    {Key::MicGate,             "0",        true,     false},
    {Key::NintendoLayout,      "0",        true,     false},
    {Key::StickDpad,           "1",        true,     false},
    {Key::TouchRotation,       "-1",       true,     false},
    {Key::BackHoldMs,          "",         false,    false},
    {Key::PhysLidClose,        "",         true,     false},
    {Key::LidSleepMs,          "2500",     true,     false},
    {Key::PerformanceMode,     "",         true,     false},
    {Key::Console,             "auto",     true,     true},
    {Key::DsBios,              "0",        true,     true},
    {Key::FwNickname,          "melonDS",  true,     true},
    {Key::FwLanguage,          "1",        true,     true},
    {Key::FwBirthMonth,        "1",        true,     true},
    {Key::FwBirthDay,          "1",        true,     true},
    {Key::FwColor,             "0",        true,     true},
    {Key::RtcSystemTime,       "1",        true,     true},
    {Key::GpuDriver,           "",         true,     true},
    {Key::AutoLoad,            "1",        true,     false},
    {Key::Accuracy,            "accurate", true,     false},
    };
    // the button mapping: every DS button's and every shortcut's key, unset by default
    // (InputMap.h gives the unset ones their controls)
    for (int a = 0; a < InputMap::kNumActions; a++)
        table.push_back({InputMap::Key(a), "", true, false});
    return table;
}();

// A value the worker has not written yet. Seq tells two writes of the same name
// apart: the worker drops the entry only when the write it finished is the last one.
struct Pending
{
    std::string Value;
    uint64_t Seq;
};

// What the worker thread touches is made once and never destroyed: the worker is
// detached and may still be waiting on it while the process exits.
std::mutex& Mu = *new std::mutex;                       // everything below
std::condition_variable& WorkCv = *new std::condition_variable;
std::condition_variable& IdleCv = *new std::condition_variable;
std::deque<std::function<void()>>& Jobs = *new std::deque<std::function<void()>>;
bool WorkerUp = false;
bool Busy = false;                                      // the worker is running a job or writing the file
uint64_t NextSeq = 0;
// full property name -> value on its way
std::unordered_map<std::string, Pending>& Shadow = *new std::unordered_map<std::string, Pending>;

std::string& FilePath = *new std::string;               // this game's override file ("" none)
bool Active = false;                                    // the file is the source of truth
bool Unreadable = false;
std::string Error;
// short key -> value
std::map<std::string, std::string>& FileValues = *new std::map<std::string, std::string>;
bool FileDirty = false;
std::unordered_map<std::string, std::string> Launch;    // short key -> value at Init
std::atomic<uint32_t> Gen {0};

void Log(int prio, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void Log(int prio, const char* fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", line);
    __android_log_write(prio, "melonds-nano", line);
}

std::string Full(const std::string& key) { return std::string(kPrefix) + key; }

bool IsPrefixed(const std::string& name)
{
    const size_t n = strlen(kPrefix);
    return name.size() > n && name.compare(0, n, kPrefix) == 0;
}

// The built-in default, or the device's own where init set one
// (ro.gammaos.melonds_nano.default.<key>, see Settings.h)
std::string TableDefault(const std::string& key)
{
    const std::string device = GetProp(std::string("ro.gammaos.melonds_nano.default.") + key, "");
    if (!device.empty())
        return device;
    const KeyInfo* k = Find(key);
    return k ? k->Default : "";
}

// A short key is a property-name fragment: letters, digits, '_' and '.'.
bool KeyOk(const std::string& k)
{
    if (k.empty())
        return false;
    for (char c : k)
        if (!(isalnum((unsigned char)c) || c == '_' || c == '.'))
            return false;
    return true;
}

// The whole table into the file: a temporary file, synced, renamed over the old one.
bool WriteFile(const std::string& path, const std::map<std::string, std::string>& values)
{
    const size_t slash = path.find_last_of('/');
    if (slash != std::string::npos)
        UserDirs::MakeDirs(path.substr(0, slash));
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f)
    {
        Log(ANDROID_LOG_ERROR, "settings: cannot write %s: %s", tmp.c_str(), strerror(errno));
        return false;
    }
    fputs("# melonds-nano settings for this game. While this file exists it is the\n"
          "# source of truth for the game; the global settings are neither read for the\n"
          "# keys below nor changed. Delete it (or use Delete Per-Game Override in the\n"
          "# game's menu) to go back to the global settings.\n", f);
    for (const auto& kv : values)
        fprintf(f, "%s=%s\n", kv.first.c_str(), kv.second.c_str());
    bool ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0)
    {
        Log(ANDROID_LOG_ERROR, "settings: cannot save %s: %s", path.c_str(), strerror(errno));
        unlink(tmp.c_str());
        return false;
    }
    UserDirs::FixMedia(path);
    return true;
}

void WorkerMain()
{
    pthread_setname_np(pthread_self(), "mn-settings");
    // never at the real time level of the thread that started it
    sched_param sp {};
    sched_setscheduler(0, SCHED_OTHER, &sp);
    setpriority(PRIO_PROCESS, 0, 5);
    std::unique_lock<std::mutex> lk(Mu);
    for (;;)
    {
        WorkCv.wait(lk, [] { return !Jobs.empty() || (FileDirty && Active); });
        Busy = true;
        if (!Jobs.empty())
        {
            std::function<void()> job = std::move(Jobs.front());
            Jobs.pop_front();
            lk.unlock();
            job();
            lk.lock();
        }
        else
        {
            // the file is written whole, so a burst of changes is one write
            FileDirty = false;
            const std::string path = FilePath;
            const std::map<std::string, std::string> snapshot = FileValues;
            lk.unlock();
            WriteFile(path, snapshot);
            lk.lock();
        }
        Busy = false;
        if (Jobs.empty() && !(FileDirty && Active))
            IdleCv.notify_all();
    }
}

// Caller holds Mu.
void StartWorker()
{
    if (!WorkerUp)
    {
        WorkerUp = true;
        std::thread(WorkerMain).detach();
    }
    WorkCv.notify_one();
}

// Caller holds Mu. Shadows the property value and queues its write.
void QueueProp(const std::string& name, const std::string& value)
{
    const uint64_t seq = ++NextSeq;
    Shadow[name] = Pending {value, seq};
    Jobs.push_back([name, value, seq]
    {
        __system_property_set(name.c_str(), value.c_str());
        std::lock_guard<std::mutex> lk(Mu);
        auto it = Shadow.find(name);
        if (it != Shadow.end() && it->second.Seq == seq)
            Shadow.erase(it);
    });
    StartWorker();
}

// Queues any other piece of work behind the writes already queued.
void PostJob(std::function<void()> job)
{
    std::lock_guard<std::mutex> lk(Mu);
    Jobs.push_back(std::move(job));
    StartWorker();
}

// Caller holds Mu. Every queued write done and the file current.
void WaitIdle(std::unique_lock<std::mutex>& lk)
{
    if (!WorkerUp)
        return;
    IdleCv.wait(lk, [] { return Jobs.empty() && !Busy && !(FileDirty && Active); });
}

// Caller holds Mu. The value from the property level and below: shadow, property,
// built-in default.
std::string GlobalValue(const std::string& key)
{
    const std::string name = Full(key);
    auto it = Shadow.find(name);
    std::string v = it != Shadow.end() ? it->second.Value : GetProp(name, "");
    return v.empty() ? TableDefault(key) : v;
}

// Caller holds Mu.
std::string Effective(const std::string& key)
{
    if (Active)
    {
        auto it = FileValues.find(key);
        if (it != FileValues.end())
            return it->second.empty() ? TableDefault(key) : it->second;
    }
    return GlobalValue(key);
}

// Reads the file into FileValues and activates it. Caller holds no lock.
bool LoadFile(const std::string& path)
{
    struct stat st;
    auto unreadable = [&](const std::string& why)
    {
        std::lock_guard<std::mutex> lk(Mu);
        Unreadable = true;
        Error = why;
        Log(ANDROID_LOG_ERROR, "settings: override %s cannot be used: %s", path.c_str(), why.c_str());
        return false;
    };
    if (stat(path.c_str(), &st) != 0)
    {
        if (errno == ENOENT)
            return false;     // this game has no override
        return unreadable(strerror(errno));
    }
    if (!S_ISREG(st.st_mode))
        return unreadable("not a regular file");
    FILE* f = fopen(path.c_str(), "r");
    if (!f)
        return unreadable(strerror(errno));
    std::map<std::string, std::string> values;
    int bad = 0;
    char line[PROP_VALUE_MAX + 256];
    while (fgets(line, sizeof(line), f))
    {
        char* s = line;
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s == '#' || *s == '\n' || *s == '\r' || *s == '\0')
            continue;
        s[strcspn(s, "\r\n")] = '\0';
        char* eq = strchr(s, '=');
        if (!eq)
        {
            bad++;
            continue;
        }
        std::string k(s, eq - s);
        while (!k.empty() && (k.back() == ' ' || k.back() == '\t'))
            k.pop_back();
        if (!KeyOk(k))
        {
            bad++;
            continue;
        }
        std::string v(eq + 1);
        if (v.size() >= PROP_VALUE_MAX)
            v.resize(PROP_VALUE_MAX - 1);
        values[k] = v;
    }
    const bool readError = ferror(f) != 0;
    const int err = errno;
    fclose(f);
    if (readError)
        return unreadable(strerror(err));
    if (values.empty())
        return unreadable(bad ? "the file is corrupt" : "the file is empty");
    std::lock_guard<std::mutex> lk(Mu);
    FileValues = std::move(values);
    Active = true;
    Unreadable = false;
    Error.clear();
    FileDirty = false;
    Log(ANDROID_LOG_INFO, "settings: per-game override %s (%zu settings%s)", path.c_str(), FileValues.size(),
        bad ? ", some lines skipped" : "");
    return true;
}

}

const std::vector<KeyInfo>& AllKeys() { return kTable; }

const KeyInfo* Find(const std::string& key)
{
    for (const KeyInfo& k : kTable)
        if (key == k.Key)
            return &k;
    return nullptr;
}

void Init(const std::string& overridePath)
{
    {
        std::lock_guard<std::mutex> lk(Mu);
        FilePath = overridePath;
        Active = false;
        Unreadable = false;
        Error.clear();
        FileValues.clear();
    }
    if (!overridePath.empty())
        LoadFile(overridePath);
    std::lock_guard<std::mutex> lk(Mu);
    Launch.clear();
    for (const KeyInfo& k : kTable)
        Launch[k.Key] = Effective(k.Key);
}

void Flush()
{
    std::unique_lock<std::mutex> lk(Mu);
    WaitIdle(lk);
}

std::string Get(const std::string& key)
{
    std::lock_guard<std::mutex> lk(Mu);
    return Effective(key);
}

int GetInt(const std::string& key, int def)
{
    auto parse = [](const std::string& s, int& out)
    {
        if (s.empty())
            return false;
        char* end = nullptr;
        errno = 0;
        const long v = strtol(s.c_str(), &end, 10);
        if (*end != '\0' || errno == ERANGE)
            return false;
        out = (int)v;
        return true;
    };
    int v = def;
    if (parse(Get(key), v) || parse(TableDefault(key), v))
        return v;
    return def;
}

bool GetBool(const std::string& key, bool def)
{
    auto parse = [](const std::string& s, bool& out)
    {
        for (const char* yes : {"1", "true", "y", "yes", "on"})
            if (!strcasecmp(s.c_str(), yes)) { out = true; return true; }
        for (const char* no : {"0", "false", "n", "no", "off"})
            if (!strcasecmp(s.c_str(), no)) { out = false; return true; }
        return false;
    };
    bool v = def;
    if (parse(Get(key), v) || parse(TableDefault(key), v))
        return v;
    return def;
}

void Set(const std::string& key, const std::string& value)
{
    if (!KeyOk(key))
        return;
    std::string v = value;
    if (v.size() >= PROP_VALUE_MAX)
        v.resize(PROP_VALUE_MAX - 1);
    std::lock_guard<std::mutex> lk(Mu);
    Gen.fetch_add(1, std::memory_order_relaxed);
    if (Active)
    {
        // the override holds every melonds_nano write while it is active
        FileValues[key] = v;
        FileDirty = true;
        StartWorker();
        return;
    }
    QueueProp(Full(key), v);
}

void SetInt(const std::string& key, int value) { Set(key, std::to_string(value)); }
void SetBool(const std::string& key, bool value) { Set(key, value ? "1" : "0"); }

std::string LaunchValue(const std::string& key)
{
    std::lock_guard<std::mutex> lk(Mu);
    auto it = Launch.find(key);
    return it != Launch.end() ? it->second : std::string();
}

std::string GetGlobal(const std::string& name, const std::string& def)
{
    {
        std::lock_guard<std::mutex> lk(Mu);
        auto it = Shadow.find(name);
        if (it != Shadow.end())
            return it->second.Value.empty() ? def : it->second.Value;
    }
    return GetProp(name, def);
}

void SetGlobal(const std::string& name, const std::string& value)
{
    if (name.empty())
        return;
    std::lock_guard<std::mutex> lk(Mu);
    Gen.fetch_add(1, std::memory_order_relaxed);
    // a melonds_nano name goes through Set's rules (the override while one is active)
    if (IsPrefixed(name) && Active)
    {
        FileValues[name.substr(strlen(kPrefix))] = value;
        FileDirty = true;
        StartWorker();
        return;
    }
    QueueProp(name, value);
}

std::string OverridePath()
{
    std::lock_guard<std::mutex> lk(Mu);
    return FilePath;
}

bool OverrideActive()
{
    std::lock_guard<std::mutex> lk(Mu);
    return Active;
}

bool OverrideUnreadable()
{
    std::lock_guard<std::mutex> lk(Mu);
    return Unreadable;
}

std::string OverrideError()
{
    std::lock_guard<std::mutex> lk(Mu);
    return Error;
}

bool CreateOverride()
{
    std::unique_lock<std::mutex> lk(Mu);
    if (FilePath.empty())
        return false;
    if (Active)
        return true;
    // the writes on their way land first, so the globals are settled
    WaitIdle(lk);
    std::map<std::string, std::string> values;
    for (const KeyInfo& k : kTable)
        if (k.PerGame)
            values[k.Key] = GlobalValue(k.Key);
    // the performance mode in force becomes this game's own, so it keeps it whatever
    // the device setting is changed to later
    {
        auto it = Shadow.find(Perf::kGlobalProp);
        std::string mode = it != Shadow.end() ? it->second.Value : GetProp(Perf::kGlobalProp, "");
        values[Key::PerformanceMode] = Perf::ValidMode(mode) ? mode : "stock";
    }
    const std::string path = FilePath;
    lk.unlock();
    if (!WriteFile(path, values))
        return false;
    lk.lock();
    FileValues = std::move(values);
    Active = true;
    Unreadable = false;
    Error.clear();
    FileDirty = false;
    Gen.fetch_add(1, std::memory_order_relaxed);
    Log(ANDROID_LOG_INFO, "settings: per-game override %s created (%zu settings)", path.c_str(), FileValues.size());
    return true;
}

bool DeleteOverride()
{
    std::unique_lock<std::mutex> lk(Mu);
    if (FilePath.empty())
        return false;
    // a coalesced write still on its way must not bring the file back
    WaitIdle(lk);
    const bool wasActive = Active;
    Active = false;
    Unreadable = false;
    Error.clear();
    FileValues.clear();
    FileDirty = false;
    Gen.fetch_add(1, std::memory_order_relaxed);
    const std::string path = FilePath;
    lk.unlock();
    unlink((path + ".tmp").c_str());
    const bool ok = unlink(path.c_str()) == 0 || errno == ENOENT;
    if (!ok)
        Log(ANDROID_LOG_ERROR, "settings: cannot delete %s: %s", path.c_str(), strerror(errno));
    else
        Log(ANDROID_LOG_INFO, "settings: per-game override %s deleted, the global settings apply", path.c_str());
    if (wasActive)
        Perf::RestoreGlobal();
    return ok;
}

bool RestartPending()
{
    std::lock_guard<std::mutex> lk(Mu);
    for (const KeyInfo& k : kTable)
    {
        if (!k.Restart)
            continue;
        auto it = Launch.find(k.Key);
        if (it != Launch.end() && it->second != Effective(k.Key))
            return true;
    }
    return false;
}

uint32_t Generation() { return Gen.load(std::memory_order_relaxed); }

}

namespace Perf
{

namespace
{

const char* ServiceFor(const std::string& mode)
{
    if (mode == "max")
        return "setclock_max";
    if (mode == "powersave")
        return "setclock_powersave";
    return "setclock_stock";
}

// Synchronous: the device in this mode now, the global choice parked the first time.
void ApplyForGame(const std::string& mode)
{
    if (!ValidMode(mode))
        return;
    const std::string cur = GetProp(kGlobalProp, "stock");
    if (cur == mode)
        return;
    const std::string parked = GetProp(kRestoreProp, "");
    if (parked.empty())
        SetProp(kRestoreProp, cur);
    SetProp(kGlobalProp, mode);
    SetProp("ctl.start", ServiceFor(mode));
    __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "performance: %s for this game (device setting %s parked)",
                        mode.c_str(), parked.empty() ? cur.c_str() : parked.c_str());
}

}

bool ValidMode(const std::string& mode)
{
    return mode == "max" || mode == "stock" || mode == "powersave";
}

std::string Current()
{
    const std::string m = Settings::GetGlobal(kGlobalProp, "stock");
    return ValidMode(m) ? m : "stock";
}

void ApplyAtLaunch()
{
    // a mode parked by a run that never put it back (killed): the device setting first
    if (!GetProp(kRestoreProp, "").empty())
        RestoreGlobal();
    if (!Settings::OverrideActive())
        return;
    const std::string want = Settings::Get(Settings::Key::PerformanceMode);
    if (!want.empty())
        ApplyForGame(want);
}

void Set(const std::string& mode)
{
    if (!ValidMode(mode))
        return;
    if (Settings::OverrideActive())
    {
        Settings::Set(Settings::Key::PerformanceMode, mode);
        // off the caller's thread like every other write, after the ones before it
        Settings::PostJob([mode] { ApplyForGame(mode); });
        return;
    }
    Settings::SetGlobal(kGlobalProp, mode);
    Settings::PostJob([mode] { SetProp("ctl.start", ServiceFor(mode)); });
}

void RestoreGlobal()
{
    const std::string parked = GetProp(kRestoreProp, "");
    if (parked.empty())
        return;
    SetProp(kGlobalProp, parked);
    SetProp("ctl.start", ServiceFor(parked));
    SetProp(kRestoreProp, "");
    __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "performance: device setting %s restored", parked.c_str());
}

}
}
