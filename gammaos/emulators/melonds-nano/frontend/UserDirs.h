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

// Where melonds-nano keeps its files.
//
// Two folders, the same model as drastic-nano:
//
//   private root  /data/system/melonds-nano, never moves. What only the emulator
//                 reads: the Vulkan pipeline cache, the per-game warm and card
//                 records, the resident page list, the copies of GPU driver
//                 packages taken from the user folder.
//                 Seeded (created, old files brought over) on every launch.
//
//   user folder   persist.gammaos.melonds.data_dir, an absolute path, or the
//                 default /storage/emulated/0/melonds-nano when the prop is empty
//                 or not absolute. The home's "melonDS Data Folder" row moves the
//                 files and then writes the prop. Holds what the user owns:
//                   saves/        <rom base>.sav
//                   savestates/   <rom base>_<slot>.mst and its thumbnail
//                   cheats/       per-game cheat files
//                   overrides/    <rom base>.cfg, the per-game settings (Settings.h)
//                   gpu_drivers/  driver packages the user added
//
// Native code never writes through /storage: before Android mounts the FUSE view
// /storage/emulated/0 is an empty placeholder and anything written there is lost.
// The user folder is resolved once per session to its backing path
// (/data/media/<user> for internal storage, /mnt/media_rw/<uuid> for an SD card),
// waiting for an SD card to mount when the folder is on one. Every path this
// header returns is a backing path, ready to open. Files created there by this
// root process must be handed to media_rw (FixMedia) so apps and the home see them.
//
// <rom base> is the ROM's file name without its last extension
// ("/x/Pokemon White 2.nds" -> "Pokemon White 2").
//
// Thread safety: Init runs once on the main thread before anything else uses a
// path; after that every getter is read only and safe from any thread.

#ifndef MELONDS_NANO_USERDIRS_H
#define MELONDS_NANO_USERDIRS_H

#include <string>

namespace MelonNano
{
namespace UserDirs
{

constexpr const char* kPrivateRoot = "/data/system/melonds-nano";
constexpr const char* kUserDefault = "/storage/emulated/0/melonds-nano";
// Not under the persist.gammaos.melonds_nano. settings prefix on purpose: a per-game
// override never holds it, and the home writes it (like persist.gammaos.drastic.data_dir).
constexpr const char* kDataDirProp = "persist.gammaos.melonds.data_dir";

// Save state slots: 0-8 are the user's, 9 is the autosave taken on exit.
constexpr int kSlots = 10;
constexpr int kAutoSlot = 9;

// Result of Init.
enum class InitResult
{
    Ok,
    // The user folder is on storage that never became reachable within the wait
    // (an SD card that is not inserted or not mounted). Nothing was written; the
    // session must not start, or its saves would land in the placeholder.
    UserFolderUnreachable,
    // A folder could not be created (read only storage, no space, permissions).
    CannotCreate,
};

// Once per launch, before any other call. romPath is the ROM as given on the
// command line (absolute or relative). Seeds the private root, resolves the user
// folder to its backing path (waiting up to waitMs for an SD card to mount) and makes
// the subfolders with media_rw ownership. userFolderOverride, when not empty, replaces
// the prop for this run (tests); it is resolved and created the same way. The old save
// is not touched here: main calls MoveOldSave in the user layout only (Session.h).
InitResult Init(const std::string& romPath, int waitMs = 45000, const std::string& userFolderOverride = "");

// ---- folders (backing paths, no trailing slash) ----
const std::string& PrivateRoot();
const std::string& UserFolder();
// The user folder the way the user and the home spell it (/storage/emulated/0/...),
// for display (the menu's read only "Data folder" row).
std::string UserFolderShown();
std::string SavesDir();
std::string StatesDir();
std::string CheatsDir();
std::string OverridesDir();
std::string GpuDriversDir();

// ---- this game's files ----
const std::string& RomBase();
std::string SavePath();             // saves/<rom base>.sav
std::string OverridePath();         // overrides/<rom base>.cfg
std::string SlotPath(int slot);     // savestates/<rom base>_<slot>.mst, slot 0..9; "" out of range
// The slot's thumbnail next to the state: savestates/<rom base>_<slot>.png ("" out
// of range). Written by the menu's slot code (StateSlots); this only fixes the name
// so the home, a file manager and the menu agree on it.
std::string ThumbPath(int slot);
// <dir>/<rom base><suffix>, for any other per-game file (cheats: CheatsDir()).
std::string GameFile(const std::string& dir, const std::string& suffix);

// ---- private root files ----
std::string PrivateFile(const std::string& name);   // <private root>/<name>

// The path native code opens for a /sdcard or /storage spelling (/data/media/<user>/...,
// /mnt/media_rw/<uuid>/... once mounted); any other path as it is. The home writes
// backing paths, a command line may not: the ROM cache keys on this, so both find the
// same unpacked game (RomArchive.h).
std::string BackingPath(const std::string& path);

// ---- ownership ----
// Gives a file or folder this root process created under /data/media the owner
// and mode the FUSE daemon expects (media_rw, 0660 files, 0770 folders). Call it
// after a write lands (after the rename of a temp file). A no-op outside
// /data/media (SD cards have no owners, the private root is ours).
void FixMedia(const std::string& path);
// mkdir -p; under /data/media every folder created gets media_rw ownership.
bool MakeDirs(const std::string& dir);
// FixMedia over melonds-nano's subfolders of the user folder (a few levels deep).
// Run at exit, off any time critical path, as a safety net for files written by code
// that forgot.
void FixUserFolder();

// ---- the old save next to the ROM ----
// When saves/<rom base>.sav does not exist and <rom without
// extension>.sav sits next to the ROM, the file is moved into saves/ (rename, or
// copy + fsync + unlink across file systems). An existing saves/ file is never
// overwritten: the old file is then left where it is. A save the earlier builds
// kept under /data/local/tmp/melonds-nano/saves (ROM folder read only) is brought
// over the same way. Every decision is logged on stderr ("save: ...").
// Returns a one-line description of what happened (empty when there was nothing to do).
std::string MoveOldSave(const std::string& romPath);

}
}

#endif // MELONDS_NANO_USERDIRS_H
