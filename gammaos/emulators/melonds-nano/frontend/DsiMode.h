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

// DSi mode: which console a game runs on, the player's system files, and DSiWare.
//
// The console. Every game runs on a DS exactly as before unless it cannot: a title
// whose header says DSi only (unit code 3, which every DSiWare title has) runs on a
// DSi. "NDSi Enhanced" cards (unit code 2) run in DS mode, at DS speed, unless the
// player picks DSi for that game (System > Console: Auto / DS / DSi, a per-game
// setting, Settings::Key::Console). Auto shows what it picked: "Auto (DS)".
//
// The system files. A DSi needs the player's own dumps, found by size and content in
// one folder, whatever their names (BiosDir(); the folder is made when missing):
//   ARM9i BIOS   64 KB, its first 32 KB the known DSi ARM9 boot ROM   (bios9i.bin, biosdsi9.bin, dsi_bios9.bin...)
//   ARM7i BIOS   64 KB, its first 32 KB the known DSi ARM7 boot ROM   (bios7i.bin, biosdsi7.bin, dsi_bios7.bin...)
//   firmware     128 KB, console type 0x57 in its header                (dsi_firmware.bin, dsifirmware.bin...)
//   NAND         about 240 MB, the no$gba footer "DSi eMMC CID/CPU"     (nand.bin, dsinand.bin, dsi_nand.bin...)
// and optionally a DSi SD card image, by name (dsisd.bin, dsi_sd_card.bin, sd.bin).
// A DSiWare title needs all four; a DSi only card the BIOS pair and the firmware,
// the NAND when there is one. The same folder may hold the DS BIOS pair (4 KB, 16 KB)
// and a DS firmware (256 KB): DS mode uses them only when the player turns on
// System > DS BIOS files (Settings::Key::DsBios, off by default: the built-in BIOS
// and generated firmware stay the default, so DS mode, its speed and its states are
// what they always were).
//
// The NAND. The player's dump is never written. On the first DSi start it is copied
// into the private root (dsi/nand_<console id>.bin, the size of the dump, 240 MB) and
// that working copy is what the console opens read-write, through melonDS's own NAND
// code. A new dump of the same console keeps the copy (and the saves in it); another
// console's dump gets a copy of its own.
//
// DSiWare. A DSiWare title keeps its saves in the NAND (title/00030004/<id>/data/
// public.sav, private.sav). On its first start melonds-nano installs it into the
// working NAND with melonDS's NANDMount::ImportTitle: the title metadata from the
// archive (Nintendo's own download layout: an extension-less content file such as
// 00000001 next to tmd.N, see RomArchive), or, for a bare .nds/.dsi/.srl/.app, one
// made from the header. The install is recorded (dsi/titles_<console id>.txt): a title
// the dump already had is used as it is (its saves too), one whose install did not
// finish is installed again. The game then boots directly with the NAND mounted, and
// with what the system menu leaves for a title it starts (the eMMC's AES key completed,
// the device list naming its save files: WriteDeviceList), so it reads and writes its
// saves; the DSi menu is not shown. The content must be decrypted
// (what Nintendo's download layout holds once the title key was applied): an
// encrypted one fails the header check and is refused with a message. The title key
// is never needed here and nothing is ever sent anywhere.
//
// Thread safety: everything runs on the main thread before the console starts.

#ifndef MELONDS_NANO_DSIMODE_H
#define MELONDS_NANO_DSIMODE_H

#include <stdint.h>

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "Args.h"

namespace melonDS { class DSi; class NDS; class Firmware; }

namespace MelonNano
{
namespace Dsi
{

// What the cartridge header says (the ROM's first 0x200 bytes).
struct Title
{
    bool Valid = false;
    uint8_t UnitCode = 0;           // 0 DS, 2 DSi enhanced, 3 DSi only
    uint32_t TidHigh = 0, TidLow = 0;
    std::string Code;               // the four letter game code
    std::string Name;               // the header's 12 character title
    bool DsiWare() const { return (UnitCode & 0x02) && TidHigh == 0x00030004; }
    bool DsiOnly() const { return UnitCode == 0x03 || DsiWare(); }
};
Title ReadTitle(const uint8_t* rom, size_t len);

// System > Console (MELONDS_NANO_CONSOLE=auto|ds|dsi in place of the setting: tests)
enum class Choice { Auto, Ds, Dsi };
Choice ReadChoice();
// Auto: DSi for a DSi only title, DS for everything else; a DSi only title is a DSi
// whatever was picked (a DS cannot start it)
bool WantsDsi(Choice c, const Title& t);

// ---- the system files ----
// The folder the player puts them in: the backing path (ready to open), and the way
// a file manager shows it ("Internal storage > BIOS").
std::string BiosDir();
std::string BiosDirShown();
// mkdir -p of BiosDir() with the user folder's ownership rules (UserDirs::MakeDirs)
void MakeBiosDir();

struct Files
{
    // DS
    std::string Bios9, Bios7, Firmware;
    // DSi
    std::string Bios9i, Bios7i, DsiFirmware, Nand, Sd;
};
// Every file of the folder and its first level of subfolders, by size and content.
// Logs each match ("dsi: ...").
Files Scan(const std::string& dir);

// One line of the missing-files screen and of the log.
struct Need
{
    std::string What;               // "DSi ARM9 BIOS"
    std::string Names;              // the usual names ("bios9i.bin or biosdsi9.bin")
    std::string Found;              // the file used, "" when missing
    bool Required = true;
};
std::vector<Need> DsiNeeds(const Files& f, const Title& t);
bool DsiReady(const Files& f, const Title& t);
// "DSi ARM7 BIOS, DSi NAND" (the missing required ones)
std::string MissingList(const Files& f, const Title& t);

// ---- the console's files ----
// The System page's owner settings into a firmware image (main's ApplyFirmwareSettings);
// empty on a plain command line, which keeps every file as it is. Set, the ones the
// player has changed from their built-in values also go into the NAND's system settings
// (the rest of the player's DSi profile stays; written only when something differs).
using OwnerFn = std::function<void(melonDS::Firmware&)>;

// DS mode with the player's BIOS pair (System > DS BIOS files): both BIOS images into
// args, and the DS firmware dump when there is one (else the generated firmware
// stays). False when the pair is not there (args untouched).
bool LoadDsFiles(const Files& f, melonDS::NDSArgs& args, const OwnerFn& owner, bool* firmwareLoaded);

// DSi: the BIOS images (both DSi ones, the DS pair when there is one, else the
// built-in one), the DSi firmware, the working NAND and the SD card image into
// args. False with *why when something required could not be read.
bool LoadDsiFiles(const Files& f, const Title& t, melonDS::DSiArgs& args, const OwnerFn& owner, std::string* why);

// The same into a DSi console made before the files were there (the missing-files
// screen's Check again): BIOS images, firmware, NAND, SD card. Before its Reset.
bool PutDsiFiles(melonDS::DSi& dsi, const Files& f, const Title& t, const OwnerFn& owner, std::string* why);

// The working copy of the player's NAND dump (made on the first call; see the top).
// "" with *why when it cannot be made (no space, the dump unreadable). done / total,
// when given, follow the copy (bytes) for a screen on another thread.
std::string WorkingNand(const std::string& dump, std::string* why, std::atomic<uint64_t>* done = nullptr,
                        std::atomic<uint64_t>* total = nullptr);
// The working copy of this dump is there already (no copy on the next WorkingNand()).
bool WorkingNandMade(const std::string& dump);

// DSiWare: the title installed into the console's NAND once (see the top). gamePath
// is the game file as mapped (an archive's unpacked copy), tmdPath its title
// metadata ("" when there is none: one is made from the header). False with *why
// when the title cannot be installed; the game must not start then (it would run
// without its saves).
// *madeTmd (when given): the title is in the NAND with title metadata made here from the
// header (installed so now or before, per the install record), not its own signed one.
bool InstallTitle(melonDS::DSi& dsi, const std::string& gamePath, const std::string& tmdPath, const Title& t,
                  std::string* why, bool* madeTmd = nullptr);

// After the direct boot of a DSiWare title (or a system app of the NAND, --dsi-title),
// before it starts: the eMMC's AES key completed as the boot code leaves it (key slot 3,
// the last word of key Y), and the device list the DSi's
// system menu hands every title it starts (its drives: nand, nand2, shared1, shared2,
// photo, dataPrv, dataPub, sdmc as the title's header allows them, and the path of its
// .app), written where the header asks for it (its 1D4h, in ARM7 RAM). The title's
// file system finds its save files through it. MELONDS_NANO_DSI_DEVLIST=0 leaves it
// out (tests). Logged.
void WriteDeviceList(melonDS::DSi& dsi, const uint8_t* header, size_t len);

// At exit: a DSiWare title's save files copied out of the NAND into the user folder,
// <savesDir>/<base>.public.sav and .private.sav (the ones the title has), for the
// player's backups. The game always reads its saves from the NAND; these copies are
// never read back. Logs each file's size and CRC.
void CopySavesOut(melonDS::DSi& dsi, const Title& t, const std::string& savesDir, const std::string& base);

// A title the player's NAND holds, as a game file (--dsi-title <title id, 16 hex digits>,
// or "menu": the system menu, which main then boots from the NAND as the console's power
// button would, no cartridge, no direct boot):
// its .app exported from the working NAND into <private root>/dsi/app_<title id>.nds (each
// start; small), so a title the NAND came with (the camera, the system menu) starts
// directly like any game. Logs every title the NAND holds. "" with *why when it is not
// there or the files to read the NAND are missing.
std::string ExportNandTitle(const std::string& titleId, std::string* why);

// DSiWare is started the way the DSi itself starts it: the console boots from its NAND
// into the system menu, whose cursor sits on the title (the system settings' most recent
// title, PointMenuAt), and A is pressed for the player until the title runs
// (MenuStart), all of it behind melonds-nano's own "Starting" screen (BiosScreen::
// Starting) at the speed the console runs; its health and safety screen takes the same
// A. Started so, the title reaches its save files exactly as on a DSi: the direct boot
// does not give it a working NAND (its save reads as damaged and a new one cannot be
// made; melonDS's own direct boot does the same, without anything of melonds-nano's).
// The NAND has a system menu (a title of 00030017)
bool HasSystemMenu(melonDS::DSi& dsi);
// The system menu's cursor on this title at its next start (written only when it differs)
bool PointMenuAt(melonDS::DSi& dsi, const Title& t);
class MenuStart
{
public:
    // from the console's first frame: A for the title whose four letter code is this
    void Arm(const Title& t);
    bool Active() const { return Armed; }
    // it ended because the title runs (not for want of it)
    bool Started() const { return Runs; }
    // the key mask (NDS::SetKeyMask's form) for the next frame: A down for 2 frames of
    // every 20 until the title runs (its header in RAM, at 02FFFE00, names it), at most
    // 1200 frames (20 s): then the player has the menu as it is
    uint32_t Mask(melonDS::NDS& nds);

private:
    bool Armed = false;
    bool Runs = false;
    uint32_t Code = 0;
    int Frames = 0;
};

// The DSi console's savestate config word (melonDS writes it after "NDSG"): reads a
// state file's, so a slot says which console it holds. -1 when it cannot be read,
// 0 DS, 1 DSi.
int StateConsole(const std::string& statePath);

}
}

#endif // MELONDS_NANO_DSIMODE_H
