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

// The Quick Resume copy of the running game's ROM.
//
// A game on an SD card cannot be resumed at boot before the card is mounted, which is
// long after everything else the game needs is there. So while a session runs with
// Quick Resume armed for its game, the ROM file (a plain ROM or an archive, as it is)
// is copied into the console's own storage, and the next boot runs the game from that
// copy while the card is still away. The folder and its files are the ones
// retroarch-nano keeps (nano_resume_cache), so the home's check of a kept copy
// (qrKeptCopyOf) reads both the same way:
//
//   /data/system/nano_cache/qr      one game at a time
//     <the ROM's file name>         the copy
//     meta                          its description, written last and atomically: the
//                                   ROM's own path, then "<size> <mtime> <crc32> complete"
//     kept                          written when the console powers off with the copy
//                                   in place, removed when a session on the real ROM
//                                   begins: the home starts a resume on a copy only
//                                   when it is there
//
// A copy without its description, or one that does not match it, is not used. The
// largest ROM kept is 1 GiB (persist.gammaos.nano.qr_cache_max_mb sets another), and
// the copy leaves 2 GiB of /data free.
//
// Nothing of the player's is kept here: the saves, save states, cheats and per-game
// settings live in the user folder and are named after the ROM's file name
// (UserDirs.h), which the copy keeps, and the session goes on naming everything after
// the game's own path. Only the file the ROM is read from differs.
//
// Open(), Keep() and Close() are the main thread's. The copy is made by a thread of
// its own at the lowest priority (nice 19, idle I/O class, the slower cores where the
// cores are not alike, a pause after every megabyte), and a session on the copy has a
// thread that waits for the card.

#ifndef MELONDS_NANO_RESUMEROMCOPY_H
#define MELONDS_NANO_RESUMEROMCOPY_H

#include <string>

namespace MelonNano
{
namespace ResumeRomCopy
{

// At the start of a session, with the game the home named. Tidies the folder (a copy
// with no description goes). When the game cannot be read yet and a sound copy of it
// is kept (its size and CRC-32 as described), file receives the copy's path and the
// session reads the ROM from there (true). Otherwise file is left alone.
bool Open(const std::string& rom, std::string& file);
// the session reads its ROM from the copy
bool OnCopy();

// The game started from its real place: with Quick Resume on and armed for it, and the
// ROM on a card, its copy is made in the background (nothing when the copy is current).
// A copy no armed resume needs any more is dropped.
void Keep(const std::string& rom);

// The session ends. forPowerOff: the console is powering off or rebooting, the copy
// stays for the next boot; otherwise it is dropped. keepForRelaunch: the game starts
// again at once ("Restart game to apply"): the copy is left as it is.
void Close(bool forPowerOff, bool keepForRelaunch);
// main, between two runs in this process (DualStart.h), after Close: the next run starts as a
// new process does, on no copy
void StartOver();

}
}

#endif // MELONDS_NANO_RESUMEROMCOPY_H
