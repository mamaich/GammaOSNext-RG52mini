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

// How a run of melonds-nano starts and ends.
//
// A session is a game the home started: melonds-nano.rc runs "melonds-nano --session",
// the ROM comes from /data/system/nano_melonds_nano_rom.txt (the home writes its
// backing path there), the user folder layout and the per-game override apply, and
// at the end the panels go back to the home (sys.gammaos.melonds_nano.session_done=1,
// the same hand back drastic-nano does; the rc's exit watchdog stays as the safety
// net for a crash or a kill).
//
// A command-line run (a ROM path as the first argument: benches, tests) keeps the
// old behaviour: the save next to the ROM, no override, nothing told to the home.
// --user-layout (or --user-folder DIR) gives such a run the session's folder layout
// and override without the hand back.
//
// Thread safety: Begin runs once at the start of each run (a two-player session from the Netplay
// page starts a run again in this process, DualStart.h); the rest may be called from any thread.

#ifndef MELONDS_NANO_SESSION_H
#define MELONDS_NANO_SESSION_H

#include <string>

namespace MelonNano
{
namespace Session
{

constexpr const char* kRomFile = "/data/system/nano_melonds_nano_rom.txt";

// Started by the home (--session).
bool Active();
// The user folder layout applies (a session, or --user-layout / --user-folder).
bool UserLayout();

// main: once at launch, after the options are read.
void Begin(bool session, bool userLayout);
// A session's ROM: the first line of kRomFile, waiting up to waitMs for the file it
// names to appear (an SD card still mounting). "" when there is none.
std::string RomFromHome(int waitMs);
// main: the very last step, after the panels, the GPU and the audio are released.
// A session hands the panels back to the home, or has the rc start the game again
// after RequestRelaunch(); a command-line run does nothing.
void End();

// Ask for the game to start again once this run has ended (a setting that applies at
// launch changed: "Restart game to apply"). The menu then stops the frame loop the
// usual way (SignalStop in frontend.h). In a session the service is started again by
// the rc without the home coming back in between; a command-line run just ends.
void RequestRelaunch();
bool RelaunchRequested();
// The program starts again in this same process (a two-player session from the Netplay page
// begins or ends, DualStart.h): End() leaves the session open, the panels lit and the home
// alone, as the run that follows goes on with them
void KeepForRelaunchInPlace();
// main, between two runs in this process: nothing asked of the next run's end (the shutdown
// watch, made once a process, stays)
void StartOver();

// The console itself is asked to power off or reboot once this run has ended: the
// power key held 5 s in the game, or the menu's Power Off and Reboot rows, as in
// drastic-nano. The frame loop is stopped the usual way with the autosave written;
// End() then arms Quick Resume for this game when the setting is on (the record the
// home wrote at the launch: persist.gammaos.nano.qr_prepared, qr_core, qr_rom and
// /data/system/nano_qr_rom.txt, so the next boot goes on from the autosave), hands
// the power action to init (service.bootanim.nano_action) and does not bring the home
// back. Only a session powers the console off: a command-line run just ends.
void AskPower(bool reboot);
bool PowerAsked();
// The console is powering off or rebooting: asked here, or by the system (the
// framework's shutdown, the home's power menu, init's sys.powerctl).
bool PoweringOff();
// The system's power off is not told to a native program: the framework's shutdown
// sets sys.gammaos.nano.shutting_down and waits a few seconds for the service to stop,
// and init's SIGTERM comes only after that. In a session a thread looks for it four
// times a second (a property read each, nothing of the game's threads) and calls
// onSeen once, from that thread, when a power off or restart shows; main stops the
// frame loop there as for SIGTERM, so the autosave is written. End() then leaves the
// home alone (nothing is started over a shutdown), keeps the resume the home armed at
// the launch (armed again when Quick Resume is on and it was withdrawn meanwhile) and
// the process ends, which is what the shutdown waits for. A session that ends by
// SIGTERM while a power off is under way ends the same way.
void WatchShutdown(void (*onSeen)());
// The stop is for a power off: the watch fired, or a shutdown is under way now.
bool PowerOffStop();
// main, right after the frame loop of a power-off stop, once the autosave and the
// battery save are on storage: the resume kept armed (with the home's note) and the
// session closed with no home to come, at once, before any teardown. End() then has
// nothing left to do but say so, and a process killed before End() has lost nothing.
void SavedForPowerOff();

// The home resumed this game at boot (it sets sys.gammaos.melonds_nano.qr_resume=1
// before it starts the service): read once and cleared. The autosave is then loaded
// even with "Auto load state on launch" off, as drastic-nano's qr_resume does.
bool TakeBootResume();

}
}

#endif // MELONDS_NANO_SESSION_H
