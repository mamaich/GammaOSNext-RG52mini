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

// The autosave at launch: whether the game goes on from it, and the guard that keeps
// a bad autosave from stopping every start of its game.
//
// The autosave is save state slot 9 (StateSlots.h). Every way out of a game writes it,
// once the game has shown a frame: Exit game, Back held (in the game or the menu),
// "Restart game to apply", and a stop by a signal (SIGTERM: a shutdown, the system's
// low battery shutdown, init stopping the service). The game stopping itself (the DS
// powered off, the emulated CPU in a bad exception region) writes nothing, so a
// crashed game leaves the autosave before it in place. The write is a temporary file,
// synced, then renamed over the slot: a power cut mid-write keeps the old file.
//
// "Auto load state on launch" (System page, persist.gammaos.melonds_nano.autoload, on
// by default, per game like the other rows) has the next start go on from it. At the
// start of a session or a user layout run without --load-state, in this order:
//   1. nothing asked (the setting off, and no resume asked for by "Restart game to
//      apply", sys.gammaos.melonds_nano.resume_slot): a fresh boot, the slot left alone;
//   2. no autosave: a fresh boot;
//   3. hardcore (RetroAchievements: the session is hardcore or on its way,
//      RaClient::HardcoreGates() right after RaClient::Start): a fresh boot that stays
//      hardcore; the slot is left alone until this session's exit writes it again, and
//      the game start card says so. Only the resume the player picked in the hardcore
//      "Restart game to apply" dialog loads (the session then goes softcore with its
//      reason, as before);
//   4. the crash marker of the last start still there: that start loaded the state and
//      never put a frame of it on the panels (it crashed, hung or was killed): the slot
//      is set aside, a fresh boot, a card says so;
//   5. the file checked without loading it (CheckFile): damaged, it is set aside, a
//      fresh boot, a card; made in the other console mode (DS / DSi), a fresh boot with
//      a card and the slot left alone, as it is no damage;
//   6. the marker written, the state loaded; the marker goes once the first frame is on
//      the panels (or after a second of frames when no flip lands, a sleeping device).
//      A load that fails after the check: the console starts over from a fresh boot, the
//      slot is set aside, a card.
// Set aside: renamed to <base>_9.mst.bad, its picture to <base>_9.png.bad, never
// deleted (an older .bad of the slot is replaced). A later good autosave write takes
// a marker left over with it.
//
// Thread safety: main's emulation thread, except Slot::Written (the state writer's thread).

#ifndef MELONDS_NANO_AUTORESUME_H
#define MELONDS_NANO_AUTORESUME_H

#include <stdint.h>

#include <atomic>
#include <string>

namespace melonDS { class NDS; }

namespace MelonNano
{
namespace AutoResume
{

// what CheckFile found
enum class FileCheck : uint8_t
{
    Ok,
    Missing,        // no file (or an empty one)
    Unreadable,     // it cannot be opened or read
    TooSmall,       // shorter than a DS console's state can be
    BadHeader,      // not "MELN", another major version, a newer minor one, or a length that is not the file's
    BadSections,    // a section header outside the file or shorter than a header, or a gap at the end
    NoConsole,      // no console section ("NDSG")
    OtherConsole,   // the console section's word is another console mode's
};
const char* CheckName(FileCheck c);

// A state file read without loading it: its 16 byte header, each 16 byte section header
// along the chain, and the console section's first word. consoleWord: the word this
// launch's console saves with (ConsoleWord()); found, when given: the file's word
// (when it has one)
FileCheck CheckFile(const std::string& path, uint32_t consoleWord, uint32_t* found = nullptr);
// The same over bytes already in memory (the host test)
FileCheck CheckBytes(const uint8_t* data, size_t len, uint32_t consoleWord, uint32_t* found = nullptr);

// The console word melonDS writes into a state and checks at a load
// (NDS::GetSavestateConfig, which the frontend cannot call): DSi mode, and in DSi mode
// whether its DSP runs in HLE. It follows the console this launch made, so a DSi mode
// launch checks against DSi states with no change here
uint32_t ConsoleWord(melonDS::NDS& nds);
// "DS mode" / "DSi mode" for a word
const char* ConsoleName(uint32_t word);

// What the start does with the slot (the order in the comment at the top)
struct Inputs
{
    bool Allowed = false;       // a session or a user layout run, without --load-state
    bool Setting = true;        // Auto load state on launch
    bool ResumeAsked = false;   // resume_slot names this game's autosave
    bool Hardcore = false;      // RaClient::HardcoreGates() after Start
    bool Exists = false;        // the slot has a file
    bool MarkerLeft = false;    // the last start's crash marker is still there
    FileCheck Check = FileCheck::Missing;   // CheckFile() (read only once the others let it matter)
};
enum class Plan : uint8_t
{
    Fresh,              // nothing to do: a fresh boot
    FreshHardcore,      // a fresh boot, hardcore; the card says the autosave was not loaded
    Load,               // the marker, then the load
    SetAsideCrashed,    // the marker of the last start: set aside, fresh
    SetAsideDamaged,    // the check failed: set aside, fresh
    OtherConsole,       // the other console mode's: fresh, the slot left alone
    LoadFailed,         // (main, after a load that failed past the check) started over, set aside
};
// in.Check is looked at only when the plan depends on it (NeedsCheck)
Plan Decide(const Inputs& in);
// whether Decide would read in.Check for these inputs
bool NeedsCheck(const Inputs& in);
const char* PlanName(Plan p);

// the slot's files and the crash marker
class Slot
{
public:
    // state: <dir>/<base>_9.mst (StateSlots::StatePath), thumb: its picture
    void Init(const std::string& state, const std::string& thumb);
    const std::string& State() const { return StatePath; }
    const std::string& Marker() const { return MarkerPath; }
    bool Exists() const;
    bool MarkerLeft() const;

    // written (and synced) right before the launch load
    void Arm();
    // the first frame of the loaded state is on the panels: the marker goes
    void Disarm();
    bool Armed() const { return IsArmed.load(std::memory_order_relaxed); }
    // renamed aside (the picture with it, the marker removed); now: the name it has
    bool SetAside(std::string& now);
    // the state writer put a new file at path: when it is this slot, a marker left over goes
    void Written(const std::string& path);

private:
    std::string StatePath, ThumbPath, MarkerPath;
    std::atomic<bool> IsArmed {false};
};

// A notice card's words for a plan that is not a plain fresh boot or load ("" title: none)
struct Notice
{
    std::string Title, Line;
};
Notice NoticeFor(Plan p, const std::string& setAsideName, uint32_t fileWord, uint32_t consoleWord);
// the line the game start card adds in hardcore when an autosave was there and not loaded
constexpr const char* kHardcoreStartNote = "Hardcore: started fresh, the autosave was not loaded";

}
}

#endif // MELONDS_NANO_AUTORESUME_H
