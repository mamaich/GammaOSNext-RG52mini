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

#include "PowerSleep.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>

#include <linux/input.h>

#include "DrmScanout.h"
#include "EvdevCaps.h"
#include "NanoProps.h"

namespace MelonNano
{

namespace
{

// a power key held this long is no sleep press (drastic-nano's hold time)
constexpr int64_t kHoldUs = 1500000;
// the power key held this long powers the console off (drastic-nano's kPowerOffHoldMs)
constexpr int64_t kPowerOffHoldUs = 5000000;

bool TestBit(const unsigned long* bits, int bit)
{
    return (bits[bit / (8 * sizeof(long))] >> (bit % (8 * sizeof(long)))) & 1UL;
}

long ReadSuspendCount()
{
    const int fd = open("/sys/power/suspend_stats/success", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    char b[32] {};
    const ssize_t n = read(fd, b, sizeof(b) - 1);
    close(fd);
    return n > 0 ? atol(b) : -1;
}

void SetPolicy(int fifoPrio)
{
    sched_param sp {};
    sp.sched_priority = fifoPrio;
    if (sched_setscheduler(0, fifoPrio > 0 ? SCHED_FIFO : SCHED_OTHER, &sp) != 0 && fifoPrio > 0)
        fprintf(stderr, "sleep: SCHED_FIFO %d again denied: %s\n", fifoPrio, strerror(errno));
}

void SleepMs(int ms)
{
    usleep((useconds_t)ms * 1000);
}

}

bool PowerWatch::HasLidSwitch()
{
    static const bool has = []
    {
        bool found = false;
        if (DIR* d = opendir("/sys/class/input"))
        {
            while (dirent* e = readdir(d))
            {
                EvdevCaps caps;
                if (strncmp(e->d_name, "event", 5) == 0 && caps.FromSysfs(e->d_name) && caps.HasSw(SW_LID))
                    found = true;
            }
            closedir(d);
        }
        return found;
    }();
    return has;
}

bool PowerWatch::Start()
{
    const char* env = getenv("MELONDS_NANO_SLEEP");
    if (env && env[0] == '0')
    {
        fprintf(stderr, "sleep: off (MELONDS_NANO_SLEEP=0)\n");
        return false;
    }
    Enabled = true;
    OpenNodes(true);
    // nodes that come and go (Loop): a game resumed early in boot starts before
    // every input device is there
    Inotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (Inotify >= 0)
        inotify_add_watch(Inotify, "/dev/input", IN_CREATE | IN_DELETE | IN_ATTRIB);
    if (pipe2(QuitPipe, O_CLOEXEC | O_NONBLOCK) != 0)
        QuitPipe[0] = QuitPipe[1] = -1;
    SuspendCount = ReadSuspendCount();
    Thread = std::thread([this] { Loop(); });
    return true;
}

// first: the start (the lid as it stands is read); later: a node appeared or went, the
// set is opened afresh
void PowerWatch::OpenNodes(bool first)
{
    for (int fd : Fds)
        close(fd);
    Fds.clear();
    // the nodes with the power key or the lid switch (the pads and the
    // touch screen stay with the input thread), chosen by what sysfs says
    // they have: only those are opened (EvdevCaps.h: a node opened to be
    // asked and closed again held the start up for an RCU grace period)
    if (DIR* d = opendir("/dev/input"))
    {
        while (dirent* e = readdir(d))
        {
            if (strncmp(e->d_name, "event", 5) != 0)
                continue;
            EvdevCaps caps;
            if (caps.FromSysfs(e->d_name) && !caps.HasKey(KEY_POWER) && !caps.HasSw(SW_LID))
                continue;
            const std::string path = std::string("/dev/input/") + e->d_name;
            const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0)
                continue;
            // (the node's own answer decides)
            caps.FromNode(fd);
            const bool power = caps.HasKey(KEY_POWER);
            const bool lid = caps.HasSw(SW_LID);
            if (!power && !lid)
            {
                close(fd);
                continue;
            }
            char name[128] {};
            ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
            if (lid && first)
            {
                unsigned long now[(SW_MAX + 1) / (8 * sizeof(long)) + 1] {};
                if (ioctl(fd, EVIOCGSW(sizeof(now)), now) >= 0 && TestBit(now, SW_LID))
                    LidShutNow = true;
            }
            fprintf(stderr, "sleep: %s '%s'%s%s\n", path.c_str(), name, power ? " power key" : "", lid ? " lid" : "");
            Fds.push_back(fd);
        }
        closedir(d);
    }
}

void PowerWatch::Stop()
{
    if (Thread.joinable())
    {
        if (QuitPipe[1] >= 0 && write(QuitPipe[1], "q", 1) < 0) {}
        Thread.join();
    }
    for (int fd : Fds)
        close(fd);
    Fds.clear();
    if (Inotify >= 0)
        close(Inotify);
    Inotify = -1;
    for (int& p : QuitPipe)
    {
        if (p >= 0)
            close(p);
        p = -1;
    }
}

void PowerWatch::Wake(const char* why)
{
    std::lock_guard<std::mutex> lk(M);
    if (!Asleep || WakeSeen)
        return;
    WakeSeen = true;
    fprintf(stderr, "sleep: woken by %s\n", why);
    Cv.notify_all();
}

// the power key is down on one of the nodes right now (asked of the nodes themselves: a
// release lost with a suspend must not count as a hold)
bool PowerWatch::PowerKeyDown() const
{
    for (int fd : Fds)
    {
        unsigned long keys[KEY_MAX / (8 * sizeof(long)) + 1] {};
        if (ioctl(fd, EVIOCGKEY(sizeof(keys)), keys) >= 0 && TestBit(keys, KEY_POWER))
            return true;
    }
    return false;
}

void PowerWatch::Loop()
{
    pthread_setname_np(pthread_self(), "mn-power");
    // (created by the emulation thread at its real time level: this one only waits)
    sched_param sp {};
    sched_setscheduler(0, SCHED_OTHER, &sp);
    // the nodes, then the folder's watch, then the quit pipe
    std::vector<pollfd> fds;
    auto listFds = [&]()
    {
        fds.clear();
        for (int fd : Fds)
            fds.push_back({fd, POLLIN, 0});
        if (Inotify >= 0)
            fds.push_back({Inotify, POLLIN, 0});
        if (QuitPipe[0] >= 0)
            fds.push_back({QuitPipe[0], POLLIN, 0});
    };
    listFds();
    for (;;)
    {
        // The lid stayed shut for the delay: the console sleeps now. Looked at here, with
        // every event read: a lid opened meanwhile (the events of a console that was
        // suspended through the delay arrive together) has called the sleep off
        if (LidSleepAtUs && NowUs() >= LidSleepAtUs)
        {
            LidSleepAtUs = 0;
            bool asleep;
            {
                std::lock_guard<std::mutex> lk(M);
                asleep = Asleep;
            }
            if (LidShutNow && !asleep)
            {
                fprintf(stderr, "sleep: the lid stayed shut, the console sleeps\n");
                Flags.fetch_or(LidClosed, std::memory_order_acq_rel);
            }
        }
        // The power key down for a second and a half: the in-game menu. Once a press, while
        // the key is still held and the session awake.
        if (PowerDownUs && !MenuHoldFired && NowUs() - PowerDownUs >= kHoldUs)
        {
            MenuHoldFired = true;
            bool asleep;
            {
                std::lock_guard<std::mutex> lk(M);
                asleep = Asleep;
            }
            if (!asleep && PowerKeyDown())
            {
                fprintf(stderr, "sleep: the power key was held %.1f s, the menu\n", (NowUs() - PowerDownUs) / 1e6);
                Flags.fetch_or(MenuHold, std::memory_order_acq_rel);
            }
        }
        // The power key stayed down for the hold: the console powers off. Reported once,
        // while the key is still held, and only when the node says it is down
        if (PowerDownUs && !PowerOffFired && NowUs() - PowerDownUs >= kPowerOffHoldUs)
        {
            PowerOffFired = true;
            bool asleep;
            {
                std::lock_guard<std::mutex> lk(M);
                asleep = Asleep;
            }
            if (!asleep && PowerKeyDown())
            {
                fprintf(stderr, "sleep: the power key was held %.1f s, the console powers off\n", (NowUs() - PowerDownUs) / 1e6);
                Flags.fetch_or(PowerOffHold, std::memory_order_acq_rel);
            }
            else
                PowerDownUs = 0;
        }
        // (a lid waiting for its sleep: woken when the delay is over)
        int waitMs = 1000;
        if (LidSleepAtUs)
            waitMs = (int)std::clamp<int64_t>((LidSleepAtUs - NowUs()) / 1000 + 1, 0, 1000);
        // (the power key down: woken when its hold is over)
        if (PowerDownUs && !PowerOffFired)
            waitMs = (int)std::clamp<int64_t>((PowerDownUs + (MenuHoldFired ? kPowerOffHoldUs : kHoldUs) - NowUs()) / 1000 + 1, 0, waitMs);
        const int r = poll(fds.data(), fds.size(), waitMs);
        // the suspend count about once a second: a resume the session did not run
        const int64_t now = NowUs();
        if (now >= NextCountUs)
        {
            NextCountUs = now + 1000000;
            const long c = ReadSuspendCount();
            const long seen = SuspendCount.exchange(c >= 0 ? c : SuspendCount.load());
            if (c >= 0 && seen >= 0 && c != seen)
            {
                fprintf(stderr, "sleep: the device was suspended (count %ld -> %ld)\n", seen, c);
                Flags.fetch_or(Resumed, std::memory_order_acq_rel);
            }
        }
        if (r <= 0)
            continue;
        if (QuitPipe[0] >= 0 && (fds.back().revents & POLLIN))
            return;
        // A node appeared or went (the folder's watch, or a node that hung up): the
        // set is opened afresh once the events at hand are read
        bool rescan = false;
        if (Inotify >= 0 && (fds[Fds.size()].revents & POLLIN))
        {
            char buf[1024];
            while (read(Inotify, buf, sizeof(buf)) > 0) {}
            rescan = true;
        }
        for (size_t i = 0; i < Fds.size(); i++)
        {
            if (fds[i].revents & (POLLERR | POLLHUP))
                rescan = true;
            if (!(fds[i].revents & POLLIN))
                continue;
            input_event evs[32];
            ssize_t got;
            while ((got = read(Fds[i], evs, sizeof(evs))) > 0)
            {
                for (size_t k = 0; k < (size_t)got / sizeof(input_event); k++)
                {
                    const input_event& e = evs[k];
                    bool asleep;
                    {
                        std::lock_guard<std::mutex> lk(M);
                        asleep = Asleep;
                    }
                    if (e.type == EV_KEY && e.code == KEY_POWER)
                    {
                        if (asleep)
                        {
                            if (e.value == 1)
                                Wake("the power key");
                            PowerDownUs = 0;
                            continue;
                        }
                        if (e.value == 1)
                        {
                            PowerDownUs = now;
                            PowerOffFired = false;
                            MenuHoldFired = false;
                        }
                        else if (e.value == 0 && PowerDownUs)
                        {
                            if (NowUs() - PowerDownUs < kHoldUs)
                                Flags.fetch_or(SleepPress, std::memory_order_acq_rel);
                            PowerDownUs = 0;
                        }
                    }
                    else if (e.type == EV_SW && e.code == SW_LID)
                    {
                        const bool shut = e.value != 0;
                        if (shut == LidShutNow)
                            continue;
                        LidShutNow = shut;
                        const int delayMs = LidDelayMs.load(std::memory_order_relaxed);
                        if (asleep)
                        {
                            LidSleepAtUs = 0;
                            if (!shut)
                                Wake("the lid");
                        }
                        else if (shut && delayMs > 0)
                        {
                            // the emulated DS's lid first, the sleep when it stays shut
                            fprintf(stderr, "sleep: the lid closed, the console sleeps in %d ms unless it opens\n", delayMs);
                            LidSleepAtUs = NowUs() + (int64_t)delayMs * 1000;
                            Flags.fetch_or(LidMoved, std::memory_order_acq_rel);
                        }
                        else if (shut)
                            Flags.fetch_or(LidClosed, std::memory_order_acq_rel);
                        else
                        {
                            if (LidSleepAtUs)
                                fprintf(stderr, "sleep: the lid opened before the delay was over, no sleep\n");
                            LidSleepAtUs = 0;
                            if (delayMs > 0)
                                Flags.fetch_or(LidMoved, std::memory_order_acq_rel);
                        }
                    }
                }
            }
        }
        if (rescan)
        {
            // (the node is a moment in the making; the same wait as the input thread's)
            usleep(200 * 1000);
            OpenNodes(false);
            listFds();
        }
    }
}

bool PowerWatch::ScreenOff()
{
    return GetProp("sys.screen.state") == "off";
}

namespace
{

void WriteLevel(const std::string& node, int v)
{
    const int fd = open(node.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    char b[16];
    const int n = snprintf(b, sizeof(b), "%d", v);
    if (write(fd, b, n) < 0) {}
    close(fd);
}

}

std::vector<PowerWatch::Level> PowerWatch::ReadBacklights()
{
    std::vector<Level> out;
    DIR* d = opendir("/sys/class/backlight");
    if (!d)
        return out;
    while (dirent* e = readdir(d))
    {
        if (e->d_name[0] == '.')
            continue;
        const std::string node = std::string("/sys/class/backlight/") + e->d_name + "/brightness";
        if (FILE* f = fopen(node.c_str(), "r"))
        {
            int v = -1;
            if (fscanf(f, "%d", &v) == 1 && v >= 0)
                out.push_back({node, v});
            fclose(f);
        }
    }
    closedir(d);
    return out;
}

void PowerWatch::RestoreBacklights(const std::vector<Level>& levels)
{
    for (const Level& l : levels)
        if (l.Value > 0)
            WriteLevel(l.Node, l.Value);
}

void PowerWatch::LightPanelsTheSystemLeftDark()
{
    pthread_setname_np(pthread_self(), "mn-lights");
    // The system turns the lights on again with the screen; where a panel's light goes
    // through the display composer, which cannot reach the panels while the session holds
    // them (the Duo Lite's top panel: its bottom one's light goes through its own
    // controller and comes back), that panel stays dark. Once the system lit one light, a
    // light still at 0 a second later gets the same level, in its own range. Where the
    // system lights every panel (the RG DS line) nothing is left dark and nothing is written
    auto maxOf = [](const std::string& node) -> int
    {
        int maxv = 255;
        const std::string path = node.substr(0, node.rfind('/')) + "/max_brightness";
        if (FILE* f = fopen(path.c_str(), "r"))
        {
            if (fscanf(f, "%d", &maxv) != 1 || maxv <= 0)
                maxv = 255;
            fclose(f);
        }
        return maxv;
    };
    int64_t litAt = 0;
    for (int i = 0; i < 40; i++)
    {
        const std::vector<Level> now = ReadBacklights();
        const Level* lit = nullptr;
        bool dark = false;
        for (const Level& l : now)
        {
            if (l.Value > 0 && !lit)
                lit = &l;
            dark = dark || l.Value == 0;
        }
        if (lit && !dark)
            return;
        if (lit && !litAt)
            litAt = NowUs();
        if (lit && NowUs() - litAt >= 1000000)
        {
            const int litMax = maxOf(lit->Node);
            for (const Level& l : now)
            {
                if (l.Value != 0)
                    continue;
                const int v = std::max(1, (int)((int64_t)lit->Value * maxOf(l.Node) / litMax));
                WriteLevel(l.Node, v);
                fprintf(stderr, "sleep: %s stayed dark after the wake, lit at %d as %s\n", l.Node.c_str(), v,
                        lit->Node.c_str());
            }
            return;
        }
        SleepMs(100);
    }
}

void PowerWatch::BacklightsOff()
{
    for (const Level& l : ReadBacklights())
        WriteLevel(l.Node, 0);
}

int PowerWatch::RelightPanels(DrmScanout& drm, const std::atomic<bool>& stop)
{
    // (the bridge or the panel can take a moment after its power-down: retried)
    const int64_t t0 = NowUs();
    int dark = drm.Relight();
    while (dark > 0 && !stop && NowUs() - t0 < 3000000)
    {
        SleepMs(250);
        dark = drm.Relight();
    }
    if (dark > 0)
        fprintf(stderr, "sleep: %d panel(s) did not come back\n", dark);
    return dark;
}

void PowerWatch::SleepUntilWake(DrmScanout& drm, bool ownKey, int fifoPrio, const std::atomic<bool>& stop)
{
    const int64_t t0 = NowUs();
    Sleeps++;
    ExternalSleeps += ownKey ? 0 : 1;
    fprintf(stderr, "sleep: %s, the game sleeps\n", ownKey ? "the session's own key or lid" : "the system turned the screen off");
    {
        std::lock_guard<std::mutex> lk(M);
        Asleep = true;
        WakeSeen = false;
    }
    // both panels off, and (the session's own sleep) their lights, each level
    // kept to give back at the wake; the system's sleep turned its lights off
    // itself and turns them on again
    std::vector<Level> levels;
    if (ownKey)
    {
        levels = ReadBacklights();
        for (const Level& l : levels)
            fprintf(stderr, "sleep: %s was %d\n", l.Node.c_str(), l.Value);
        BacklightsOff();
    }
    drm.PanelsOff();
    // waiting is all this thread does now: no real time task in the freeze
    SetPolicy(0);
    const bool pmSleep = ownKey && GetPropBool("sys.boot_completed", false);
    if (pmSleep)
        SetProp("sys.gammaos.nano.dosleep", "1");

    // a power press or the lid (the watcher), or the screen on again after it
    // was seen off: PowerManager woke for its own reason (an injected key)
    bool sawOff = !ownKey || ScreenOff();
    for (;;)
    {
        std::unique_lock<std::mutex> lk(M);
        if (Cv.wait_for(lk, std::chrono::milliseconds(200), [this] { return WakeSeen; }) || stop)
            break;
        lk.unlock();
        const bool off = ScreenOff();
        if (off)
            sawOff = true;
        else if (sawOff)
        {
            fprintf(stderr, "sleep: woken by the system (the screen is on)\n");
            break;
        }
    }
    {
        std::lock_guard<std::mutex> lk(M);
        Asleep = false;
    }
    const int64_t tWake = NowUs();
    if (pmSleep)
    {
        SetProp("sys.gammaos.nano.dosleep", "0");
        SetProp("sys.gammaos.nano.dowake", "1");
    }
    // the composer turns the CRTCs on again with the screen: relight after it
    for (int i = 0; i < 40 && ScreenOff() && !stop; i++)
        SleepMs(50);
    SleepMs(150);
    RelightPanels(drm, stop);
    // the levels the lights had before (a node that was off already, the
    // system's power key handling first, is the system's to turn on)
    RestoreBacklights(levels);
    // (on a thread of its own: the game goes on at once, as before)
    std::thread([] { LightPanelsTheSystemLeftDark(); }).detach();
    SetPolicy(fifoPrio);
    // a suspend while asleep is this sleep's: the watcher's flags of it go
    SuspendCount = ReadSuspendCount();
    Flags.fetch_and(~(int)Resumed, std::memory_order_acq_rel);
    // (the emulated DS's lid follows the lid as it stands now)
    if (LidDelayMs.load(std::memory_order_relaxed) > 0)
        Flags.fetch_or(LidMoved, std::memory_order_acq_rel);
    fprintf(stderr, "sleep: awake after %.1f s asleep, panels back %.0f ms after the wake\n", (tWake - t0) / 1e6,
            (NowUs() - tWake) / 1000.0);
}

}
