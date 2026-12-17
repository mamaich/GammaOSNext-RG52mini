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

// Sleep and wake, the way drastic-nano sleeps its DRM session.
//
// What happened without it: a short power press reaches PowerManager too, which
// turns the screen off; the composer switches both CRTCs off and, when the
// screen comes on again (or the device resumes from suspend), back on with
// their mode but no plane. Every flip from then on failed (EINVAL) behind
// black panels, and with nothing pacing it the game ran at about 70 fps.
//
// Now:
//   - the power key held for 5 s powers the console off, as in drastic-nano: the
//     watcher reports it while the key is still down (PowerOffHold), the frame loop
//     writes the autosave and ends the game, and the session's end arms Quick Resume
//     and has init power the console off (Session::AskPower()). At 1.5 s of the
//     hold the in-game menu opens, as in drastic-nano (its rows power the console off
//     or restart it); held on to 5 s the console powers off as said;
//   - a short press of the power key (released within 1.5 s) or the lid
//     closing puts the game to sleep: the frames on their way flip, the game
//     and the sound pause, both panels go off (DrmScanout::PanelsOff()), the
//     backlights to 0, PowerManager is asked to sleep (sys.gammaos.nano.dosleep,
//     which a real suspend follows when nothing holds the device awake), and
//     the emulation thread waits at normal priority;
//   - with "Physical Lid Closes DS Lid" on (Controls; the default on a console with
//     a lid switch, drastic-nano's option), the lid closing closes the emulated
//     DS's lid at once (the game pauses itself, as on a DS) and the console only
//     goes to sleep when the lid is still shut after the delay (SetLidDelay(),
//     2.5 s); opened before that, the DS lid opens and the game goes on with
//     no sleep and no wake in between;
//   - the screen turned off by anything else (the system's own sleep, an
//     injected power key) shows as failed flips with sys.screen.state off: the
//     same sleep, without asking PowerManager;
//   - a power press, the lid opening, or the screen coming back on (after it
//     was seen off) wakes it: PowerManager is woken (sys.gammaos.nano.dowake),
//     once the screen is on the panels are relit (DrmScanout::Relight(), the
//     modeset and both planes in one commit, retried while the panels take
//     it), each backlight goes back to the level it had before the sleep (read
//     from its node, whoever set it; a node that was off already is left to
//     the system, which turns it on with the screen), the real time level
//     comes back, and the game
//     goes on where it was (an open menu stays open) with the pacer, the
//     vblank model and the sound started afresh;
//   - any other cycle the session did not start (a resume behind its back:
//     the suspend count moved; flips failing with the screen on) relights the
//     panels the same way. The backlights of a cycle the session did not start
//     are the system's: it turned them off and turns them on again, nothing
//     here writes them. Nothing here writes the brightness setting or its prop.
// The power key and lid nodes are found again whenever /dev/input changes (a game
// resumed at boot starts before every input device is there), as the input thread
// does for the pads and the digitizers.
// Awake this costs the frame loop two relaxed atomic loads (the watcher's flags
// and the commit error count); the watcher thread sleeps in poll() on the power
// key and lid nodes and reads the suspend count once a second.
// MELONDS_NANO_SLEEP=0: none of it (the session as before, for comparisons).

#ifndef MELONDS_NANO_POWERSLEEP_H
#define MELONDS_NANO_POWERSLEEP_H

#include <stdint.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace MelonNano
{

class DrmScanout;

class PowerWatch
{
public:
    // what the watcher saw since the last Take()
    enum : int
    {
        SleepPress = 1,     // a short power press, awake
        LidClosed = 2,      // the lid closed, awake: the console sleeps (with a delay set: it stayed shut that long)
        Resumed = 4,        // the suspend count moved (a suspend the session did not run)
        // the lid switch moved while awake, or a sleep ended: LidShut() says how it
        // stands (reported only with a delay set: the emulated DS's lid follows it)
        LidMoved = 8,
        PowerOffHold = 16,  // the power key was held for 5 s, awake: the console powers off
        MenuHold = 32,      // the power key has been down 1.5 s, awake: the in-game menu (drastic-nano's stage)
    };

    // opens the power key and lid nodes and starts the watcher (false: switched off)
    bool Start();
    void Stop();
    bool On() const { return Enabled; }
    // a node with a lid switch (SW_LID) exists on this console (asked of sysfs once)
    static bool HasLidSwitch();
    // ms > 0: the lid closing is reported as LidMoved at once and as LidClosed only
    // when it is still shut ms later; 0: LidClosed at once (the console sleeps)
    void SetLidDelay(int ms) { LidDelayMs.store(ms, std::memory_order_relaxed); }
    // the lid switch as the watcher last saw it
    bool LidShut() const { return LidShutNow.load(std::memory_order_relaxed); }
    // (the frame loop, once a frame: a relaxed load)
    bool Pending() const { return Flags.load(std::memory_order_relaxed) != 0; }
    int Take() { return Flags.exchange(0, std::memory_order_acq_rel); }

    // The sleep itself, on the emulation thread with no frame outstanding and
    // the sound paused, until a wake has relit the panels. ownKey: the
    // session's own key or lid (PowerManager is asked to sleep and woken);
    // otherwise the system turned the screen off. fifoPrio: the thread's real
    // time level to go back to (0: none). stop: the session ends (SIGTERM)
    void SleepUntilWake(DrmScanout& drm, bool ownKey, int fifoPrio, const std::atomic<bool>& stop);
    // panels dark with the screen on (a cycle the session did not see):
    // relit, retried for up to 3 s (the backlights are left as they are).
    // Returns the panels still dark
    static int RelightPanels(DrmScanout& drm, const std::atomic<bool>& stop);

    // sys.screen.state says off
    static bool ScreenOff();
    // every backlight node's level now (/sys/class/backlight/*/brightness)
    struct Level { std::string Node; int Value; };
    static std::vector<Level> ReadBacklights();
    // writes each node's level back (the ones read above 0)
    static void RestoreBacklights(const std::vector<Level>& levels);
    // every backlight node off
    static void BacklightsOff();
    // after a wake: a light the system left at 0 while it lit another (see PowerSleep.cpp)
    static void LightPanelsTheSystemLeftDark();

    // what the stats print at the end
    int Sleeps = 0, ExternalSleeps = 0;

private:
    void Loop();
    void OpenNodes(bool first);
    int Inotify = -1;           // /dev/input: nodes that appear or go while the game runs
    void Wake(const char* why);
    bool Enabled = false;
    std::vector<int> Fds;
    int QuitPipe[2] = {-1, -1};
    std::thread Thread;
    std::atomic<int> Flags {0};
    std::atomic<long> SuspendCount {-1};    // the watcher's, set again at a wake
    int64_t NextCountUs = 0;
    // the power key: down since, a hold past kHoldUs is no sleep press
    int64_t PowerDownUs = 0;
    // (the hold was reported: nothing more of this press)
    bool PowerOffFired = false;
    bool MenuHoldFired = false;
    bool PowerKeyDown() const;
    std::atomic<bool> LidShutNow {false};
    std::atomic<int> LidDelayMs {0};
    int64_t LidSleepAtUs = 0;   // the lid closed with a delay set: when the console sleeps (0: not armed)
    // asleep (SleepUntilWake()): a press or the lid opening wakes it
    std::mutex M;
    std::condition_variable Cv;
    bool Asleep = false, WakeSeen = false;
};

}

#endif // MELONDS_NANO_POWERSLEEP_H
