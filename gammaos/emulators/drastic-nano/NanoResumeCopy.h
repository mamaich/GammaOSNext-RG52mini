/*
 * Copyright (C) 2026 GammaOS
 *
 * NanoResumeCopy: the Quick Resume copy of the running game.
 *
 * A game on an SD card cannot be resumed at boot before the card is mounted, which is long
 * after everything else the game needs is there. So while a game runs from a card with Quick
 * Resume armed for it, its ROM file is copied, as it is, into the console's own storage
 * (/data/system/nano_cache/qr, one game at a time, within a size budget). At the next boot the
 * home starts drastic-nano with the game's own path while the card is still missing, and the
 * session runs on the copy.
 *
 * The folder and its files are the ones retroarch-nano's nano_resume_cache keeps, so the home
 * checks either emulator's copy the same way: the copy under the ROM's own file name, a "meta"
 * file written last and atomically (the ROM's own path, then "<size> <mtime> <crc-32> complete")
 * and a "kept" file written when the console powers off. A copy without its description, or
 * one that does not match it, is not used.
 *
 * Unlike RetroArch's, drastic-nano's saves, save states, cheats and per-game settings are not
 * beside the ROM: they live in the user folder and are named after the ROM's file name, which
 * the copy keeps. Nothing is carried between folders, and nothing here ever writes a save.
 */

#pragma once

#include <string>

namespace android {
namespace drastic_resume {

// At every start, before the ROM is looked for: drops what a cut-short copy left behind.
void housekeeping();

// rom is the game the home asked for. When it cannot be read and a sound copy of it is kept
// (size and CRC-32 checked), returns the copy's path and the session runs on the copy; a
// watcher then waits for the card and checks the game there against the description.
// Otherwise returns an empty string.
std::string open(const std::string& rom);

// The session runs on the copy.
bool onCopy();

// The game's own path (on its card) of a session on the copy; empty otherwise.
const std::string& gamePath();

// The game started from its real place: with Quick Resume on, the game on removable storage
// and the resume armed for it (or nothing armed: drastic-nano arms the running game itself at
// a power off), copy its ROM in the background (a no-op when the copy is current). A copy no
// armed resume needs any more is dropped.
void keep(const std::string& rom);

enum class Stop {
    PowerOff,   // the console powers off or reboots with Quick Resume on: the copy stays
    Relaunch,   // the same game starts again at once (Restart Game, a settings change)
    Leave,      // the game was left: the copy is dropped
};
// The game stopped. hurryMs: how long a copy still being written may go on, at full speed,
// before a power off (it is abandoned after that).
void close(Stop how, int hurryMs);

// Stops the worker thread and nothing else (any way out of the program that did not go
// through close()).
void stop();

}  // namespace drastic_resume
}  // namespace android
