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

#include "Session.h"

#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <thread>

#include <android/log.h>

#include "NanoProps.h"

namespace MelonNano
{
namespace Session
{

namespace
{

bool IsSession = false;
bool IsUserLayout = false;
std::atomic<bool> Relaunch {false};
std::atomic<bool> InPlace {false};
// 0 nothing, 1 power off, 2 reboot (AskPower)
std::atomic<int> Power {0};
// the shutdown watch fired; SavedForPowerOff() ran
std::atomic<bool> ShutdownSeen {false}, PowerOffSaved {false};
// the ROM as the home named it (RomFromHome)
std::string HomeRom;

// the name melonds-nano goes by in persist.gammaos.nano.qr_core
constexpr const char* kQrCore = "melonds-nano";

// A note for the first home of the next boot (its qrTakeEmulatorNote): the framework's
// shutdown of the images in the field can withdraw the resume after this process is gone,
// and the home then arms it again from the note.
static void LeaveResumeNote()
{
    static const char* kNote = "/data/system/nano_qr_kept";
    const std::string tmp = std::string(kNote) + ".tmp";
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return;
    const bool ok = write(fd, kQrCore, strlen(kQrCore)) == (ssize_t)strlen(kQrCore);
    fsync(fd);
    close(fd);
    if (!ok || rename(tmp.c_str(), kNote) != 0)
        unlink(tmp.c_str());
}
constexpr const char* kQrRomFile = "/data/system/nano_qr_rom.txt";

// The way the home spells a path in its resume record (/storage/...); the session's
// own file holds the backing path.
std::string HomeSpelling(const std::string& p)
{
    if (p.compare(0, 14, "/mnt/media_rw/") == 0)
        return "/storage/" + p.substr(14);
    if (p.compare(0, 14, "/data/media/0/") == 0)
        return "/storage/emulated/0/" + p.substr(14);
    return p;
}

// The resume record the home wrote when it started this game, written again for the
// game that runs now: the home's file can still name an earlier game when Quick Resume
// was turned on after this one started. The path file first (a temporary file, synced,
// renamed), the armed flag last.
void ArmQuickResume()
{
    if (HomeRom.empty())
        return;
    const std::string rom = HomeSpelling(HomeRom);
    const std::string tmp = std::string(kQrRomFile) + ".tmp";
    bool ok = false;
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd >= 0)
    {
        ok = write(fd, rom.c_str(), rom.size()) == (ssize_t)rom.size() && fsync(fd) == 0;
        close(fd);
        if (ok)
        {
            chmod(tmp.c_str(), 0666);
            ok = rename(tmp.c_str(), kQrRomFile) == 0;
        }
        if (!ok)
            unlink(tmp.c_str());
    }
    std::string name = rom.substr(rom.find_last_of('/') + 1);
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0)
        name.resize(dot);
    SetProp("persist.gammaos.nano.qr_rom", rom);
    SetProp("persist.gammaos.nano.qr_game_name", name);
    SetProp("persist.gammaos.nano.qr_core", kQrCore);
    SetProp("persist.gammaos.nano.qr_prepared", "1");
    LeaveResumeNote();
    __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "session: Quick Resume armed for %s%s", rom.c_str(),
                        ok ? "" : " (its path file could not be written)");
}

bool IsFile(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

}

bool Active() { return IsSession; }
bool UserLayout() { return IsUserLayout; }

// While a game runs Android's screen timeout must not fire: the pad is read here, Android
// sees no input and would dim the panels and put the console to sleep minutes into play.
// The system keeps the panels lit for as long as sys.gammaos.nano.media_playing is 1 (the
// home's own video player sets it for the same reason), so the session holds it up from
// its start to its end. The home writes the flag again when it comes back, which also
// clears it after a session that ended without getting here.
void KeepAwake(bool on)
{
    SetProp("sys.gammaos.nano.media_playing", on ? "1" : "0");
}

void Begin(bool session, bool userLayout)
{
    IsSession = session;
    IsUserLayout = session || userLayout;
    if (IsSession)
        KeepAwake(true);
}

std::string RomFromHome(int waitMs)
{
    std::string rom;
    if (FILE* f = fopen(kRomFile, "r"))
    {
        char line[4096];
        if (fgets(line, sizeof(line), f))
        {
            line[strcspn(line, "\r\n")] = '\0';
            rom = line;
        }
        fclose(f);
    }
    if (rom.empty())
        return "";
    HomeRom = rom;
    // a ROM on an SD card that vold has not mounted yet (a game resumed at boot)
    for (int waited = 0; !IsFile(rom) && waited < waitMs; waited += 100)
        usleep(100 * 1000);
    return rom;
}

void RequestRelaunch() { Relaunch.store(true); }
void KeepForRelaunchInPlace() { InPlace.store(true); }
bool RelaunchRequested() { return Relaunch.load(); }

void AskPower(bool reboot) { Power.store(reboot ? 2 : 1); }
bool PowerAsked() { return Power.load() != 0; }

namespace
{

// the system is powering off or restarting (retroarch-nano's shutdown_under_way)
bool SystemPoweringOff()
{
    return GetProp("sys.gammaos.nano.shutting_down") == "1" || !GetProp("sys.shutdown.requested").empty() ||
           !GetProp("sys.powerctl").empty();
}

// The resume the home armed at the launch stays for the next boot: armed again when
// Quick Resume is on, the record still names melonds-nano and the flag was withdrawn.
void KeepResumeForPowerOff()
{
    if (!GetPropBool("persist.gammaos.nano.quick_resume", false) || GetProp("persist.gammaos.nano.qr_core") != kQrCore)
        return;
    LeaveResumeNote();
    if (GetProp("persist.gammaos.nano.qr_prepared") == "1")
        return;
    SetProp("persist.gammaos.nano.qr_prepared", "1");
    __android_log_write(ANDROID_LOG_INFO, "melonds-nano", "session: Quick Resume kept for the next boot");
}

}

bool PoweringOff()
{
    return PowerAsked() || SystemPoweringOff();
}

void WatchShutdown(void (*onSeen)())
{
    if (!IsSession)
        return;
    // (once a process: a run that follows another one in it keeps the watch, DualStart.h)
    static std::atomic<bool> watching {false};
    if (watching.exchange(true))
        return;
    std::thread([onSeen]
    {
        pthread_setname_np(pthread_self(), "mn-shutdown");
        // (made by the main thread before it turns real time; an ordinary thread all the same)
        sched_param sp {};
        sched_setscheduler(0, SCHED_OTHER, &sp);
        while (!SystemPoweringOff())
            usleep(250 * 1000);
        __android_log_write(ANDROID_LOG_INFO, "melonds-nano", "session: the console is powering off: saving and closing the game");
        fprintf(stderr, "session: the console is powering off: saving and closing the game\n");
        ShutdownSeen = true;
        onSeen();
    }).detach();
}

bool PowerOffStop()
{
    return ShutdownSeen.load() || SystemPoweringOff();
}

void SavedForPowerOff()
{
    if (!IsSession || PowerOffSaved.exchange(true))
        return;
    KeepResumeForPowerOff();
    SetProp("sys.gammaos.melonds_nano.session", "0");
    SetProp("sys.gammaos.nano.native_session", "0");
}

void StartOver()
{
    // (a power off seen stays seen: no run follows one, see main)
    Relaunch.store(false);
    InPlace.store(false);
    Power.store(0);
    PowerOffSaved.store(false);
    HomeRom.clear();
}

bool TakeBootResume()
{
    if (!IsSession || GetProp("sys.gammaos.melonds_nano.qr_resume") != "1")
        return false;
    SetProp("sys.gammaos.melonds_nano.qr_resume", "0");
    return true;
}

void End()
{
    if (!IsSession)
        return;
    if (InPlace.load() && !PowerAsked() && !SystemPoweringOff() && !ShutdownSeen.load())
    {
        __android_log_write(ANDROID_LOG_INFO, "melonds-nano", "session: the game starts again in this process");
        return;
    }
    // (a game that starts again at once keeps the panels lit across the gap)
    if (!Relaunch.load())
        KeepAwake(false);
    if (const int power = Power.load())
    {
        // The session is closed without session_done: that would start the home, which
        // has no business over a console on its way down (init acts on the action at once).
        if (GetPropBool("persist.gammaos.nano.quick_resume", false))
            ArmQuickResume();
        SetProp("sys.gammaos.melonds_nano.session", "0");
        SetProp("sys.gammaos.nano.native_session", "0");
        SetProp("sys.gammaos.nano.drm_active", "0");
        __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "session: done, the console %s", power == 2 ? "reboots" : "powers off");
        // (tests: sys.gammaos.nano.power_hold_test=reboot restarts instead, for a console
        // that nobody can switch on again by hand)
        const bool restart = power == 2 || GetProp("sys.gammaos.nano.power_hold_test") == "reboot";
        SetProp("service.bootanim.nano_action", restart ? "reboot" : "shutdown");
        return;
    }
    if (PowerOffSaved.load())
    {
        SetProp("sys.gammaos.nano.drm_active", "0");
        __android_log_write(ANDROID_LOG_INFO, "melonds-nano", "session: done, the console is powering off (no home)");
        return;
    }
    if (SystemPoweringOff() || ShutdownSeen.load())
    {
        // The system powers the console off: no home is started over it, the panels
        // stay dark, and the session is closed so the rc's exit watchdog starts none either
        KeepResumeForPowerOff();
        SetProp("sys.gammaos.melonds_nano.session", "0");
        SetProp("sys.gammaos.nano.native_session", "0");
        SetProp("sys.gammaos.nano.drm_active", "0");
        __android_log_write(ANDROID_LOG_INFO, "melonds-nano", "session: done, the console is powering off (no home)");
        return;
    }
    if (Relaunch.load())
    {
        // melonds-nano.rc starts the service again once this process is gone. The
        // session is closed first so the exit watchdog does not bring the home back
        // in between; the rc opens it again when it starts the game.
        SetProp("sys.gammaos.melonds_nano.relaunch", "1");
        SetProp("sys.gammaos.melonds_nano.session", "0");
        __android_log_write(ANDROID_LOG_INFO, "melonds-nano", "session: starting the game again");
        return;
    }
    // The panels go back to the home: the same steps as the rc's exit watchdog and
    // its session_done rule. They are done here too because a session the home
    // started with ctl.start early in boot can end before init runs property
    // triggers; repeating them is harmless (ctl.start of a running home does nothing).
    SetProp("sys.gammaos.melonds_nano.session", "0");
    SetProp("sys.gammaos.nano.native_session", "0");
    SetProp("sys.gammaos.nano.drm_active", "0");
    // RG52 Mini: a session started from normal Android (host=app, MelonDsSf) has the
    // launcher under it already. Starting the home here brought gammaos-nano up, which
    // started the boot animation over Android and left it there (a black screen with
    // the logo); the rc starts nothing for such a session either
    if (GetProp("sys.gammaos.melonds_nano.host") == "app")
    {
        SetProp("sys.gammaos.melonds_nano.session_done", "1");
        __android_log_write(ANDROID_LOG_INFO, "melonds-nano", "session: done, back to Android (host app)");
        return;
    }
    // the rc sets force_drm before it starts the home; keep that order
    if (GetPropBool("persist.gammaos.nano.drm_home_resume", false))
        SetProp("sys.gammaos.nano.force_drm", "1");
    SetProp("sys.gammaos.melonds_nano.session_done", "1");
    SetProp("service.bootanim.exit", "0");
    SetProp("ctl.start", "gammaos-nano");
    __android_log_write(ANDROID_LOG_INFO, "melonds-nano", "session: done, back to the home");
}

}
}
