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

#include "DsiMode.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <optional>

#ifdef __ANDROID__
#include <android/log.h>
#endif

#include "CRC32.h"
#include "DSi.h"
#include "DSi_NAND.h"
#include "DSi_TMD.h"
#include "FATStorage.h"
#include "FreeBIOS.h"
#include "MemConstants.h"
#include "NDS.h"
#include "Platform.h"
#include "SPI_Firmware.h"
#include "Settings.h"
#include "UserDirs.h"

namespace MelonNano
{
namespace Dsi
{

namespace
{

// the folder every GammaOS system's BIOS files go in: RetroArch's system folder, which
// the image's first boot sets up for all the RetroArch cores (melonDS's among them
// looks there for the same DS and DSi files); melonds-nano's own bios/ next to its
// saves is looked in too
constexpr const char* kBiosFolder = "/storage/emulated/0/RetroArch/system";
constexpr const char* kBiosFolderShown = "Internal storage > RetroArch > system";

constexpr uint32_t kDsFirmwareSize = 0x40000;
constexpr uint32_t kDsiFirmwareSize = 0x20000;
constexpr uint64_t kNandMin = 0x0F000000ull;            // 240 MB, the smallest DSi eMMC
constexpr uint64_t kNandMax = 0x10000000ull + 0x40;     // 256 MB and the footer
constexpr const char* kNandFooter = "DSi eMMC CID/CPU";

// stderr for command-line runs, the log for a session (the service has no console)
void Note(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Note(const char* fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", line);
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_INFO, "melonds-nano", line);
#endif
}

uint32_t Le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

std::string Hex16(uint64_t v)
{
    char s[24];
    snprintf(s, sizeof(s), "%016llx", (unsigned long long)v);
    return s;
}

std::string LowerName(const std::string& path)
{
    std::string n = path.substr(path.find_last_of('/') + 1);
    for (char& c : n)
        c = (char)tolower((unsigned char)c);
    return n;
}

bool ReadAt(int fd, uint64_t off, void* buf, size_t n)
{
    uint8_t* p = (uint8_t*)buf;
    while (n)
    {
        const ssize_t r = pread(fd, p, n, (off_t)off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        p += r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return true;
}

bool ReadFile(const std::string& path, std::vector<uint8_t>& out, size_t max)
{
    out.clear();
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (uint64_t)st.st_size <= max;
    if (ok)
    {
        out.resize((size_t)st.st_size);
        ok = out.empty() || ReadAt(fd, 0, out.data(), out.size());
    }
    close(fd);
    if (!ok)
        out.clear();
    return ok;
}

// The NAND dump's footer: the eMMC CID and the console ID ("" when it has none)
bool NandFooter(int fd, uint64_t size, uint64_t* consoleId)
{
    uint8_t f[0x40];
    for (uint64_t at : {size >= 0x40 ? size - (uint64_t)0x40 : (uint64_t)0, (uint64_t)0x000FF800})
    {
        if (at + sizeof(f) > size || !ReadAt(fd, at, f, sizeof(f)))
            continue;
        if (memcmp(f, kNandFooter, 16) == 0)
        {
            uint64_t id = 0;
            memcpy(&id, f + 32, 8);
            if (consoleId)
                *consoleId = id;
            return true;
        }
    }
    return false;
}

// A firmware image's console type (its byte 0x1D), -1 when it is not one: a DS's carries
// "MAC" at 8 (its identifier); a DSi's has its boot code pointers zero, so its first 0x1D
// bytes are zero, its console type 0x57
int FirmwareConsole(const uint8_t* p, size_t n)
{
    if (n < 0x200)
        return -1;
    if (p[8] == 'M' && p[9] == 'A' && p[10] == 'C')
        return p[0x1D];
    for (int i = 0; i < 0x1D; i++)
        if (p[i])
            return -1;
    return p[0x1D] == 0x57 ? 0x57 : -1;
}

bool NameHas(const std::string& lower, const char* what) { return lower.find(what) != std::string::npos; }

// For two files of the same kind the one with the more usual name wins, then the
// shorter path: the choice does not depend on the folder's order.
int NameRank(const std::string& lower, std::initializer_list<const char*> usual)
{
    int i = 0;
    for (const char* u : usual)
    {
        if (lower == u)
            return i;
        i++;
    }
    return i;
}

void Keep(std::string& slot, int& slotRank, const std::string& path, int rank)
{
    if (slot.empty() || rank < slotRank || (rank == slotRank && path.size() < slot.size()))
    {
        slot = path;
        slotRank = rank;
    }
}

struct Ranks
{
    int Bios9 = 1 << 20, Bios7 = 1 << 20, Firmware = 1 << 20, Bios9i = 1 << 20, Bios7i = 1 << 20,
        DsiFirmware = 1 << 20, Nand = 1 << 20, Sd = 1 << 20;
};

void Look(const std::string& path, Files& f, Ranks& r)
{
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return;
    const uint64_t size = (uint64_t)st.st_size;
    const std::string n = LowerName(path);
    const bool small = size == melonDS::ARM9BIOSSize || size == melonDS::ARM7BIOSSize ||
                       size == melonDS::DSiBIOSSize || size == kDsiFirmwareSize || size == kDsFirmwareSize ||
                       size == 2 * kDsFirmwareSize;
    const bool nandSized = size >= kNandMin && size <= kNandMax;
    const bool sdNamed = n == "dsisd.bin" || n == "dsi_sd_card.bin" || n == "dsi_sd.bin" || n == "sd.bin";
    if (!small && !nandSized && !sdNamed)
        return;
    if (sdNamed && !nandSized)
    {
        Keep(f.Sd, r.Sd, path, NameRank(n, {"dsi_sd_card.bin", "dsisd.bin", "dsi_sd.bin", "sd.bin"}));
        return;
    }
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    if (nandSized)
    {
        uint64_t id = 0;
        if (NandFooter(fd, size, &id))
        {
            Keep(f.Nand, r.Nand, path, NameRank(n, {"nand.bin", "dsi_nand.bin", "dsinand.bin"}));
            Note("dsi: %s is a DSi NAND dump (console %s, %.0f MB)", path.c_str(), Hex16(id).c_str(),
                 (double)size / (1024.0 * 1024.0));
        }
        close(fd);
        return;
    }
    std::vector<uint8_t> d((size_t)size);
    const bool read = ReadAt(fd, 0, d.data(), d.size());
    close(fd);
    if (!read)
        return;
    if (size == melonDS::ARM9BIOSSize)
    {
        const bool known = melonDS::CRC32(d.data(), (melonDS::u32)size) == melonDS::ARM9BIOSCRC32;
        Keep(f.Bios9, r.Bios9, path, (known ? 0 : 100) + NameRank(n, {"bios9.bin", "biosnds9.bin", "nds_bios9.bin"}));
        Note("dsi: %s is the DS ARM9 BIOS%s", path.c_str(), known ? "" : " (not the usual dump)");
    }
    else if (size == melonDS::ARM7BIOSSize)
    {
        const bool known = melonDS::CRC32(d.data(), (melonDS::u32)size) == melonDS::ARM7BIOSCRC32;
        Keep(f.Bios7, r.Bios7, path, (known ? 0 : 100) + NameRank(n, {"bios7.bin", "biosnds7.bin", "nds_bios7.bin"}));
        Note("dsi: %s is the DS ARM7 BIOS%s", path.c_str(), known ? "" : " (not the usual dump)");
    }
    else if (size == melonDS::DSiBIOSSize)
    {
        // the first 32 KB of each DSi boot ROM are always the same (the rest is
        // locked away on the console and is zero or garbage in many dumps)
        const uint32_t low = melonDS::CRC32(d.data(), 0x8000), full = melonDS::CRC32(d.data(), (melonDS::u32)size);
        int which = 0;
        if (low == melonDS::ARM9iBIOSLowCRC32 || full == melonDS::ARM9iBIOSCRC32)
            which = 9;
        else if (low == melonDS::ARM7iBIOSLowCRC32 || full == melonDS::ARM7iBIOSCRC32)
            which = 7;
        else if (NameHas(n, "9"))
            which = -9;
        else if (NameHas(n, "7"))
            which = -7;
        if (which == 9 || which == -9)
            Keep(f.Bios9i, r.Bios9i, path, (which > 0 ? 0 : 100) + NameRank(n, {"bios9i.bin", "biosdsi9.bin", "dsi_bios9.bin"}));
        else if (which == 7 || which == -7)
            Keep(f.Bios7i, r.Bios7i, path, (which > 0 ? 0 : 100) + NameRank(n, {"bios7i.bin", "biosdsi7.bin", "dsi_bios7.bin"}));
        if (which)
            Note("dsi: %s is the DSi ARM%d BIOS (%s, %s)", path.c_str(), which > 0 ? which : -which,
                 which > 0 ? "its boot ROM matches" : "by its name, the content is not one known",
                 full == (which == 9 || which == -9 ? melonDS::ARM9iBIOSCRC32 : melonDS::ARM7iBIOSCRC32)
                     ? "complete" : "the usual partial dump");
    }
    else
    {
        const int console = FirmwareConsole(d.data(), d.size());
        if (size == kDsiFirmwareSize && console == 0x57)
        {
            Keep(f.DsiFirmware, r.DsiFirmware, path, NameRank(n, {"dsi_firmware.bin", "dsifirmware.bin", "firmware_dsi.bin"}));
            Note("dsi: %s is a DSi firmware", path.c_str());
        }
        else if ((size == kDsFirmwareSize || size == 2 * kDsFirmwareSize) &&
                 (console == 0xFF || console == 0x20 || console == 0x43 || console == 0x63))
        {
            Keep(f.Firmware, r.Firmware, path, NameRank(n, {"firmware.bin", "dsfirmware.bin", "nds_firmware.bin"}));
            Note("dsi: %s is a DS firmware (console type %02x)", path.c_str(), console);
        }
    }
}

void LookIn(const std::string& dir, Files& f, Ranks& r, int depth)
{
    DIR* d = opendir(dir.c_str());
    if (!d)
        return;
    std::vector<std::string> names;
    while (dirent* e = readdir(d))
        if (e->d_name[0] != '.')
            names.push_back(e->d_name);
    closedir(d);
    std::sort(names.begin(), names.end());
    for (const std::string& n : names)
    {
        const std::string p = dir + "/" + n;
        struct stat st;
        if (stat(p.c_str(), &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode))
        {
            if (depth > 0)
                LookIn(p, f, r, depth - 1);
        }
        else
            Look(p, f, r);
    }
}

template <size_t N>
bool LoadImage(const std::string& path, std::array<uint8_t, N>& out)
{
    std::vector<uint8_t> d;
    if (path.empty() || !ReadFile(path, d, N) || d.size() != N)
        return false;
    memcpy(out.data(), d.data(), N);
    return true;
}

std::optional<melonDS::Firmware> LoadFirmware(const std::string& path)
{
    if (path.empty())
        return std::nullopt;
    // read into memory once: the emulated console's firmware writes stay in it, the
    // player's file is not written
    melonDS::Platform::FileHandle* fh = melonDS::Platform::OpenFile(path, melonDS::Platform::FileMode::Read);
    if (!fh)
        return std::nullopt;
    melonDS::Firmware fw(fh);
    melonDS::Platform::CloseFile(fh);
    if (!fw.Buffer())
        return std::nullopt;
    return std::optional<melonDS::Firmware>(std::move(fw));
}

std::u16string Utf16Name(const std::string& s)
{
    std::u16string out;
    for (size_t i = 0; i < s.size() && out.size() < 10;)
    {
        const unsigned char c = (unsigned char)s[i];
        const int extra = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : -1;
        uint32_t cp = extra == 0 ? c : extra == 1 ? (c & 0x1F) : (c & 0x0F);
        bool ok = extra >= 0 && i + (size_t)extra < s.size();
        for (int k = 1; ok && k <= extra; k++)
        {
            ok = ((unsigned char)s[i + k] & 0xC0) == 0x80;
            cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
        }
        i += ok ? (size_t)extra + 1 : 1;
        out.push_back(ok ? (char16_t)cp : u'?');
    }
    return out;
}

// The NAND's system settings: the touch screen's calibration as melonDS's touch
// screen reports it (the console's own values would put every touch off), and the
// System page's owner settings when asked. Written through melonDS's NAND code, only
// when something differs.
bool PatchNandSettings(melonDS::DSi_NAND::NANDImage& nand, bool ownerSettings, std::string* why)
{
    melonDS::DSi_NAND::NANDMount mount(nand);
    if (!mount)
    {
        *why = "the NAND could not be mounted";
        return false;
    }
    melonDS::DSi_NAND::DSiFirmwareSystemSettings s {};
    if (!mount.ReadUserData(s))
    {
        *why = "the NAND's system settings could not be read";
        return false;
    }
    melonDS::DSi_NAND::DSiFirmwareSystemSettings want = s;
    want.TouchCalibrationADC1 = {0, 0};
    want.TouchCalibrationPixel1 = {0, 0};
    want.TouchCalibrationADC2 = {255 << 4, 191 << 4};
    want.TouchCalibrationPixel2 = {255, 191};
    if (ownerSettings)
    {
        // the NAND carries the player's own DSi profile: a System page setting replaces
        // its value only once the player has set it (another value than the built-in one)
        namespace S = Settings;
        auto changed = [](const char* key)
        {
            const S::KeyInfo* k = S::Find(key);
            return k && S::Get(key) != k->Default;
        };
        if (changed(S::Key::FwNickname))
        {
            const std::u16string nick = Utf16Name(S::Get(S::Key::FwNickname));
            memset(want.Nickname, 0, sizeof(want.Nickname));
            memcpy(want.Nickname, nick.data(), nick.size() * sizeof(char16_t));
        }
        if (changed(S::Key::FwLanguage))
            want.Language = (melonDS::Firmware::Language)std::clamp(S::GetInt(S::Key::FwLanguage, 1), 0, 5);
        if (changed(S::Key::FwBirthMonth))
            want.BirthdayMonth = (melonDS::u8)std::clamp(S::GetInt(S::Key::FwBirthMonth, 1), 1, 12);
        if (changed(S::Key::FwBirthDay))
            want.BirthdayDay = (melonDS::u8)std::clamp(S::GetInt(S::Key::FwBirthDay, 1), 1, 31);
        if (changed(S::Key::FwColor))
            want.FavoriteColor = (melonDS::u8)std::clamp(S::GetInt(S::Key::FwColor, 0), 0, 15);
    }
    want.UpdateHash();
    if (memcmp(want.Bytes, s.Bytes, sizeof(s.Bytes)) == 0)
        return true;
    if (!mount.ApplyUserData(want))
    {
        *why = "the NAND's system settings could not be written";
        return false;
    }
    Note("dsi: the NAND's system settings updated (touch calibration%s)", ownerSettings ? ", the System page's owner settings the player set" : "");
    return true;
}

std::optional<melonDS::DSi_NAND::NANDImage> OpenNand(const std::string& working, const std::array<melonDS::u8, melonDS::DSiBIOSSize>& bios7i,
                                                     bool ownerSettings, std::string* why)
{
    melonDS::Platform::FileHandle* fh = melonDS::Platform::OpenFile(working, melonDS::Platform::FileMode::ReadWriteExisting);
    if (!fh)
    {
        *why = "the working NAND " + working + " could not be opened";
        return std::nullopt;
    }
    // (the image takes the handle, and closes it when it fails)
    melonDS::DSi_NAND::NANDImage nand(fh, &bios7i[0x8308]);
    if (!nand)
    {
        *why = "the NAND dump has no console footer";
        return std::nullopt;
    }
    if (!PatchNandSettings(nand, ownerSettings, why))
        return std::nullopt;
    return std::optional<melonDS::DSi_NAND::NANDImage>(std::move(nand));
}

std::optional<melonDS::FATStorage> OpenSd(const std::string& path)
{
    if (path.empty())
        return std::nullopt;
    // its size from its index or the file; an image that does not mount is left
    // alone rather than formatted (melonDS would format it)
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size == 0)
        return std::nullopt;
    if (access((path + ".idx").c_str(), F_OK) != 0 && st.st_size < (1 << 20))
    {
        Note("dsi: the SD card image %s is too small to be one, not used", path.c_str());
        return std::nullopt;
    }
    melonDS::FATStorageArgs a {path, 0, false, std::nullopt};
    return melonDS::FATStorage(a);
}

// dsi/titles_<console>.txt: "<title id> installing" before an install, "<title id>
// installed" after it
std::string TitlesRecord(uint64_t consoleId)
{
    return UserDirs::PrivateRoot() + "/dsi/titles_" + Hex16(consoleId) + ".txt";
}

std::map<std::string, std::string> ReadTitles(const std::string& path)
{
    std::map<std::string, std::string> out;
    if (FILE* f = fopen(path.c_str(), "re"))
    {
        char line[256];
        while (fgets(line, sizeof(line), f))
        {
            char id[64] = {}, what[64] = {};
            if (sscanf(line, "%63s %63s", id, what) == 2)
                out[id] = what;
        }
        fclose(f);
    }
    return out;
}

bool WriteTitles(const std::string& path, const std::map<std::string, std::string>& titles)
{
    const std::string part = path + ".part";
    const int fd = open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    FILE* f = fd >= 0 ? fdopen(fd, "w") : nullptr;
    if (!f)
    {
        if (fd >= 0)
            close(fd);
        return false;
    }
    for (const auto& [id, what] : titles)
        fprintf(f, "%s %s\n", id.c_str(), what.c_str());
    bool ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = fclose(f) == 0 && ok;
    return ok && rename(part.c_str(), path.c_str()) == 0;
}

void PutBe(uint8_t* p, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        p[i] = (uint8_t)(v >> (8 * (n - 1 - i)));
}

}

Title ReadTitle(const uint8_t* rom, size_t len)
{
    Title t;
    if (!rom || len < 0x240)
        return t;
    t.Valid = true;
    t.UnitCode = rom[0x12];
    t.TidLow = Le32(rom + 0x230);
    t.TidHigh = Le32(rom + 0x234);
    for (int i = 0; i < 4; i++)
        t.Code += (rom[0x0C + i] >= 0x20 && rom[0x0C + i] < 0x7F) ? (char)rom[0x0C + i] : '?';
    for (int i = 0; i < 12 && rom[i]; i++)
        t.Name += (rom[i] >= 0x20 && rom[i] < 0x7F) ? (char)rom[i] : '?';
    return t;
}

Choice ReadChoice()
{
    // MELONDS_NANO_CONSOLE=auto|ds|dsi (tests and benches): the setting is not read
    const char* env = getenv("MELONDS_NANO_CONSOLE");
    const std::string v = env && env[0] ? std::string(env) : Settings::Get(Settings::Key::Console);
    if (v == "ds")
        return Choice::Ds;
    if (v == "dsi")
        return Choice::Dsi;
    return Choice::Auto;
}

bool WantsDsi(Choice c, const Title& t)
{
    // a DSi only title runs on a DSi whatever was picked: a DS cannot start it
    if (t.Valid && t.DsiOnly())
        return true;
    return c == Choice::Dsi;
}

std::string BiosDir()
{
    // (tests: MELONDS_NANO_BIOS_DIR=<dir> looks there alone, the player's folders untouched)
    if (const char* e = getenv("MELONDS_NANO_BIOS_DIR"); e && e[0])
        return e;
    return UserDirs::BackingPath(kBiosFolder);
}
std::string BiosDirShown() { return kBiosFolderShown; }

void MakeBiosDir()
{
    const std::string d = BiosDir();
    struct stat st;
    if (stat(d.c_str(), &st) == 0)
        return;
    if (UserDirs::MakeDirs(d))
        Note("dsi: made the BIOS folder %s", d.c_str());
}

Files Scan(const std::string& dir)
{
    Files f;
    Ranks r;
    // RetroArch's folder as it is (its subfolders hold the arcade cores' sets), then
    // melonds-nano's own bios/ and one level below it
    LookIn(dir, f, r, 0);
    const char* testDir = getenv("MELONDS_NANO_BIOS_DIR");
    if (!UserDirs::UserFolder().empty() && !(testDir && testDir[0]))
        LookIn(UserDirs::UserFolder() + "/bios", f, r, 1);
    return f;
}

std::vector<Need> DsiNeeds(const Files& f, const Title& t)
{
    // a DSiWare title keeps its saves in the NAND; a card boots without one
    const bool nandNeeded = t.DsiWare();
    std::vector<Need> n;
    n.push_back({"DSi ARM9 BIOS", "bios9i.bin / biosdsi9.bin / dsi_bios9.bin", f.Bios9i, true});
    n.push_back({"DSi ARM7 BIOS", "bios7i.bin / biosdsi7.bin / dsi_bios7.bin", f.Bios7i, true});
    n.push_back({"DSi firmware", "dsi_firmware.bin / dsifirmware.bin", f.DsiFirmware, true});
    n.push_back({"DSi NAND", "nand.bin / dsinand.bin / dsi_nand.bin", f.Nand, nandNeeded});
    return n;
}

bool DsiReady(const Files& f, const Title& t)
{
    for (const Need& n : DsiNeeds(f, t))
        if (n.Required && n.Found.empty())
            return false;
    return true;
}

std::string MissingList(const Files& f, const Title& t)
{
    std::string s;
    for (const Need& n : DsiNeeds(f, t))
        if (n.Required && n.Found.empty())
            s += (s.empty() ? "" : ", ") + n.What;
    return s;
}

bool LoadDsFiles(const Files& f, melonDS::NDSArgs& args, const OwnerFn& owner, bool* firmwareLoaded)
{
    auto b9 = std::make_unique<melonDS::ARM9BIOSImage>();
    auto b7 = std::make_unique<melonDS::ARM7BIOSImage>();
    if (!LoadImage(f.Bios9, *b9) || !LoadImage(f.Bios7, *b7))
        return false;
    args.ARM9BIOS = std::move(b9);
    args.ARM7BIOS = std::move(b7);
    *firmwareLoaded = false;
    if (std::optional<melonDS::Firmware> fw = LoadFirmware(f.Firmware))
    {
        if (owner)
            owner(*fw);
        args.Firmware = std::move(*fw);
        *firmwareLoaded = true;
    }
    Note("dsi: DS mode with the BIOS files %s, %s and %s", f.Bios9.c_str(), f.Bios7.c_str(),
         *firmwareLoaded ? f.Firmware.c_str() : "the generated firmware");
    return true;
}

bool WorkingNandMade(const std::string& dump)
{
    const int in = open(dump.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0)
        return false;
    struct stat st, ws;
    uint64_t id = 0;
    const bool footer = fstat(in, &st) == 0 && NandFooter(in, (uint64_t)st.st_size, &id);
    close(in);
    const std::string working = UserDirs::PrivateRoot() + "/dsi/nand_" + Hex16(id) + ".bin";
    return footer && stat(working.c_str(), &ws) == 0 && S_ISREG(ws.st_mode) && ws.st_size == st.st_size;
}

std::string WorkingNand(const std::string& dump, std::string* why, std::atomic<uint64_t>* done,
                        std::atomic<uint64_t>* total)
{
    const int in = open(dump.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0)
    {
        *why = "the NAND dump " + dump + " could not be opened: " + strerror(errno);
        return "";
    }
    struct Closer { int Fd; ~Closer() { close(Fd); } } inCloser {in};
    struct stat st;
    uint64_t id = 0;
    if (fstat(in, &st) != 0 || !NandFooter(in, (uint64_t)st.st_size, &id))
    {
        *why = "the NAND dump " + dump + " has no console footer";
        return "";
    }
    const uint64_t size = (uint64_t)st.st_size;
    const std::string dir = UserDirs::PrivateRoot() + "/dsi";
    mkdir(dir.c_str(), 0700);
    const std::string working = dir + "/nand_" + Hex16(id) + ".bin";
    struct stat ws;
    if (stat(working.c_str(), &ws) == 0 && S_ISREG(ws.st_mode) && (uint64_t)ws.st_size == size)
        return working;
    if (stat(working.c_str(), &ws) == 0)
    {
        // a copy of another size is never cut or replaced: it may hold saves
        *why = "the working NAND " + working + " is " + std::to_string((long long)ws.st_size) + " bytes, the dump " +
               std::to_string((unsigned long long)size);
        return "";
    }
    // room: the copy and the free space Android itself keeps (as the ROM cache does)
    struct statvfs vfs {};
    if (statvfs(dir.c_str(), &vfs) == 0)
    {
        const uint64_t total = (uint64_t)vfs.f_blocks * vfs.f_frsize, avail = (uint64_t)vfs.f_bavail * vfs.f_frsize;
        const uint64_t reserve = std::min<uint64_t>(total / 20, 512ull << 20);
        if (avail < size + reserve)
        {
            char s[160];
            snprintf(s, sizeof(s), "the working NAND needs %.0f MB, %.0f MB is free and %.0f MB stays free for the system",
                     (double)size / 1048576.0, (double)avail / 1048576.0, (double)reserve / 1048576.0);
            *why = s;
            return "";
        }
    }
    const std::string part = working + ".part";
    if (total)
        total->store(size, std::memory_order_relaxed);
    const auto t0 = std::chrono::steady_clock::now();
    const int out = open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (out < 0)
    {
        *why = "cannot create " + part + ": " + strerror(errno);
        return "";
    }
    std::vector<uint8_t> buf(4u << 20);
    uint64_t copied = 0;
    bool ok = true;
    while (ok && copied < size)
    {
        const size_t want = (size_t)std::min<uint64_t>(buf.size(), size - copied);
        ok = ReadAt(in, copied, buf.data(), want);
        for (size_t w = 0; ok && w < want;)
        {
            const ssize_t n = write(out, buf.data() + w, want - w);
            if (n < 0 && errno == EINTR)
                continue;
            ok = n > 0;
            w += ok ? (size_t)n : 0;
        }
        // what is written goes to storage and out of the page cache as the copy goes,
        // so 240 MB of it never crowd a 1 GB device's memory: this piece is started
        // on its way, the one before it waited for and dropped
        if (ok)
        {
            sync_file_range(out, (off_t)copied, (off_t)want, SYNC_FILE_RANGE_WRITE);
            if (copied >= buf.size())
            {
                const off_t prev = (off_t)(copied - buf.size());
                sync_file_range(out, prev, (off_t)buf.size(), SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE |
                                                               SYNC_FILE_RANGE_WAIT_AFTER);
                posix_fadvise(out, prev, (off_t)buf.size(), POSIX_FADV_DONTNEED);
            }
            posix_fadvise(in, (off_t)copied, (off_t)want, POSIX_FADV_DONTNEED);
        }
        copied += want;
        if (done)
            done->store(copied, std::memory_order_relaxed);
    }
    ok = ok && fsync(out) == 0;
    ok = close(out) == 0 && ok;
    ok = ok && rename(part.c_str(), working.c_str()) == 0;
    if (!ok)
    {
        *why = std::string("copying the NAND dump failed: ") + strerror(errno);
        unlink(part.c_str());
        return "";
    }
    if (const int d = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); d >= 0)
    {
        fsync(d);
        close(d);
    }
    Note("dsi: the NAND dump %s copied to %s (%.0f MB in %.0f ms); the dump itself is never written", dump.c_str(),
         working.c_str(), (double)size / 1048576.0,
         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return working;
}

bool LoadDsiFiles(const Files& f, const Title& t, melonDS::DSiArgs& args, const OwnerFn& owner, std::string* why)
{
    const bool ownerSettings = (bool)owner;
    auto b9i = std::make_unique<melonDS::DSiBIOSImage>();
    auto b7i = std::make_unique<melonDS::DSiBIOSImage>();
    if (!LoadImage(f.Bios9i, *b9i) || !LoadImage(f.Bios7i, *b7i))
    {
        *why = "the DSi BIOS files could not be read";
        return false;
    }
    std::optional<melonDS::Firmware> fw = LoadFirmware(f.DsiFirmware);
    if (!fw)
    {
        *why = "the DSi firmware " + f.DsiFirmware + " could not be read";
        return false;
    }
    if (owner)
        owner(*fw);
    // the DS pair the DSi carries for DS games: the player's when there is one
    auto b9 = std::make_unique<melonDS::ARM9BIOSImage>();
    auto b7 = std::make_unique<melonDS::ARM7BIOSImage>();
    const bool dsPair = LoadImage(f.Bios9, *b9) && LoadImage(f.Bios7, *b7);
    if (dsPair)
    {
        args.ARM9BIOS = std::move(b9);
        args.ARM7BIOS = std::move(b7);
    }
    std::optional<melonDS::DSi_NAND::NANDImage> nand;
    std::string working;
    if (!f.Nand.empty())
    {
        working = WorkingNand(f.Nand, why);
        if (working.empty())
            return false;
        nand = OpenNand(working, *b7i, ownerSettings, why);
        if (!nand)
            return false;
    }
    else if (t.DsiWare())
    {
        *why = "DSiWare needs the DSi NAND";
        return false;
    }
    args.ARM9iBIOS = std::move(b9i);
    args.ARM7iBIOS = std::move(b7i);
    args.Firmware = std::move(*fw);
    args.NANDImage = std::move(nand);
    args.DSiSDCard = OpenSd(f.Sd);
    Note("dsi: DSi mode: BIOS %s and %s, firmware %s, %s%s, DS BIOS %s, SD card %s", f.Bios9i.c_str(), f.Bios7i.c_str(),
         f.DsiFirmware.c_str(), working.empty() ? "no NAND" : "NAND ", working.c_str(), dsPair ? "the player's" : "built in",
         args.DSiSDCard ? f.Sd.c_str() : "none");
    return true;
}

bool PutDsiFiles(melonDS::DSi& dsi, const Files& f, const Title& t, const OwnerFn& owner, std::string* why)
{
    melonDS::DSiArgs a {};
    if (!LoadDsiFiles(f, t, a, owner, why))
        return false;
    dsi.ARM9iBIOS = *a.ARM9iBIOS;
    dsi.ARM7iBIOS = *a.ARM7iBIOS;
    dsi.SetARM9BIOS(*a.ARM9BIOS);
    dsi.SetARM7BIOS(*a.ARM7BIOS);
    dsi.SetFirmware(std::move(a.Firmware));
    dsi.SetNAND(std::move(a.NANDImage));
    dsi.SetSDCard(std::move(a.DSiSDCard));
    return true;
}

bool InstallTitle(melonDS::DSi& dsi, const std::string& gamePath, const std::string& tmdPath, const Title& t,
                  std::string* why, bool* madeTmd)
{
    if (madeTmd)
        *madeTmd = false;
    using namespace melonDS;
    DSi_NAND::NANDImage* image = dsi.SDMMC.GetNAND();
    if (!image || !*image)
    {
        *why = "there is no NAND to install the title into";
        return false;
    }
    char tid[24];
    snprintf(tid, sizeof(tid), "%08x%08x", t.TidHigh, t.TidLow);
    const std::string recordPath = TitlesRecord(image->GetConsoleID());
    std::map<std::string, std::string> titles = ReadTitles(recordPath);
    DSi_NAND::NANDMount mount(*image);
    if (!mount)
    {
        *why = "the NAND could not be mounted";
        return false;
    }
    const bool exists = mount.TitleExists(t.TidHigh, t.TidLow);
    std::string state = titles.count(tid) ? titles[tid] : "";
    // MELONDS_NANO_DSI_REINSTALL=1 (tests of the install on a NAND that has the title):
    // the working copy's title goes and is installed again, its saves with it
    if (const char* e = getenv("MELONDS_NANO_DSI_REINSTALL"); e && e[0] == '1' && exists)
    {
        Note("dsi: title %s installed again (MELONDS_NANO_DSI_REINSTALL=1): its saves in the working NAND are reset", tid);
        state = "installing";
    }
    if (exists && state != "installing")
    {
        if (madeTmd)
            *madeTmd = state == "installed-made";
        Note("dsi: title %s is in the NAND (%s), its saves are there", tid,
             state.compare(0, 9, "installed") == 0 ? "installed by melonds-nano" : "it came with the dump");
        return true;
    }
    if (exists)
    {
        // an install of ours that did not finish: no game ever ran on it, so nothing
        // of the player's is in it
        mount.DeleteTitle(t.TidHigh, t.TidLow);
        Note("dsi: title %s: an earlier install did not finish, installing it again", tid);
    }

    DSi_TMD::TitleMetadata tmd {};
    bool haveTmd = false;
    if (!tmdPath.empty())
    {
        std::vector<uint8_t> d;
        if (ReadFile(tmdPath, d, 1u << 20) && d.size() >= sizeof(tmd))
        {
            memcpy(&tmd, d.data(), sizeof(tmd));
            haveTmd = tmd.GetCategory() == t.TidHigh && tmd.GetID() == t.TidLow;
            if (!haveTmd)
                Note("dsi: the title metadata %s is for %08x%08x, not this title: one is made from the header",
                     tmdPath.c_str(), tmd.GetCategory(), tmd.GetID());
        }
    }
    if (!haveTmd)
    {
        // what ImportTitle reads of it: the title ID and the content's ID (the .app's name)
        memset(&tmd, 0, sizeof(tmd));
        PutBe(tmd.TitleId, ((uint64_t)t.TidHigh << 32) | t.TidLow, 8);
        struct stat st;
        const uint64_t size = stat(gamePath.c_str(), &st) == 0 ? (uint64_t)st.st_size : 0;
        PutBe(tmd.Contents.ContentType, 1, 2);
        PutBe(tmd.Contents.ContentSize, size, 8);
        tmd.NumberOfContents = 0x0100;  // one, big endian
    }

    const auto t0 = std::chrono::steady_clock::now();
    titles[tid] = "installing";
    if (!WriteTitles(recordPath, titles))
    {
        *why = "the install record " + recordPath + " could not be written";
        return false;
    }
    if (!mount.ImportTitle(gamePath.c_str(), tmd, false) || !mount.TitleExists(t.TidHigh, t.TidLow))
    {
        *why = "melonDS could not install the title into the NAND (is it full?)";
        return false;
    }
    // (a title metadata made here from the header: recorded, the system menu would not list it)
    titles[tid] = haveTmd ? "installed" : "installed-made";
    WriteTitles(recordPath, titles);
    if (madeTmd)
        *madeTmd = !haveTmd;
    Note("dsi: title %s installed into the NAND in %.0f ms (%s title metadata, content %08x)", tid,
         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(),
         haveTmd ? "the archive's" : "made from the header", tmd.Contents.GetVersion());
    return true;
}

void WriteDeviceList(melonDS::DSi& dsi, const uint8_t* header, size_t len)
{
    using namespace melonDS;
    // a DSiWare title, or one of the system's own apps (00030005, 0003000F, 00030015,
    // 00030017): what the system menu starts from the NAND
    const Title t = ReadTitle(header, len);
    if (len < 0x240 || !(t.UnitCode & 0x02) || (t.TidHigh >> 16) != 0x0003 || (t.TidHigh & 0xFFFF) < 4)
        return;
    // The eMMC's AES key, as the system menu leaves it: its key Y's last word, the one
    // the boot code writes (the console's own key X and the rest of key Y are set at
    // reset). Without it the AES engine's eMMC key is never made, so the title's own
    // reads and writes of the NAND come out garbled: its saves "corrupted" or not
    // created at all. (MELONDS_NANO_DSI_EMMCKEY=0 leaves it out: tests)
    if (const char* e = getenv("MELONDS_NANO_DSI_EMMCKEY"); !(e && e[0] == '0'))
        dsi.AES.WriteKeyY(3, 0xC, 0xE1A00005, 0xFFFFFFFF);
    else
        Note("dsi: the eMMC key is left unmade (MELONDS_NANO_DSI_EMMCKEY=0)");
    if (const char* e = getenv("MELONDS_NANO_DSI_DEVLIST"); e && e[0] == '0')
    {
        Note("dsi: no device list (MELONDS_NANO_DSI_DEVLIST=0)");
        return;
    }
    const u32 at = Le32(header + 0x1D4);
    if ((at >> 24) != 0x03 || (at & 3))
    {
        Note("dsi: the header asks for the device list at %08x: not written", at);
        return;
    }
    // the content's ID names the .app (the installed title's, from the NAND)
    u32 version = 0;
    {
        DSi_NAND::NANDImage* image = dsi.SDMMC.GetNAND();
        if (!image || !*image)
            return;
        DSi_NAND::NANDMount mount(*image);
        NDSHeader h {};
        if (mount)
            mount.GetTitleInfo(t.TidHigh, t.TidLow, version, &h, nullptr);
        if (!mount || version == 0xFFFFFFFF)
            version = 0;
    }
    const u32 permissions = Le32(header + 0x1B4);
    const bool emmc = (permissions >> 4) & 1, sd = (permissions >> 3) & 1;
    // the whole eMMC is open (A, B) to the system's own titles only (title ID bit 4)
    const uint8_t whole = (t.TidHigh & 0x10) ? 0x06 : 0x00;
    const u32 pub = Le32(header + 0x238), prv = Le32(header + 0x23C);
    char title[64];
    snprintf(title, sizeof(title), "nand:/title/%08x/%08x", t.TidHigh, t.TidLow);

    // 11 entries of 54h bytes (drive letter, flags, access, zero, name 10h, path 40h),
    // zero to 3C0h, the .app's path in 40h bytes
    uint8_t list[0x400] = {};
    int n = 0;
    auto entry = [&](char letter, uint8_t flags, uint8_t access, const char* name, const std::string& path)
    {
        if (n >= 11)
            return;
        uint8_t* e = list + n * 0x54;
        e[0] = (uint8_t)letter;
        e[1] = flags;
        e[2] = access;
        strncpy((char*)e + 4, name, 0x10);
        strncpy((char*)e + 0x14, path.c_str(), 0x40);
        n++;
    };
    // flags: bit 0 the eMMC, bits 3-4 0 a drive 1 a file 2 a folder, bit 5 the second
    // partition, bit 7 encrypted; access: bit 1 write, bit 2 read (gbatek, "DSi SD/MMC
    // Device List")
    // A to H only with eMMC access (header 1B4h bit 4), the saves only for a title of the
    // NAND (title ID bit 2) that has them, I only with SD access (1B4h bit 3)
    if (emmc)
    {
        entry('A', 0x81, whole, "nand", "/");
        entry('B', 0xA1, whole, "nand2", "/");
        entry('D', 0x11, 0x04, "shared1", "nand:/shared1");
        entry('E', 0x11, 0x06, "shared2", "nand:/shared2");
        entry('F', 0x31, 0x06, "photo", "nand2:/photo");
        if (prv && (t.TidHigh & 0x04))
            entry('G', 0x09, 0x06, "dataPrv", std::string(title) + "/data/private.sav");
        if (pub && (t.TidHigh & 0x04))
            entry('H', 0x09, 0x06, "dataPub", std::string(title) + "/data/public.sav");
    }
    if (sd)
        entry('I', 0x00, 0x06, "sdmc", "/");
    char app[0x40];
    snprintf(app, sizeof(app), "%s/content/%08x.app", title, version);
    strncpy((char*)list + 0x3C0, app, 0x40);
    for (u32 i = 0; i < sizeof(list); i += 4)
        dsi.ARM7Write32(at + i, Le32(list + i));
    Note("dsi: the eMMC key made, the device list at %08x: %d drives, %s", at, n, app);
}

void CopySavesOut(melonDS::DSi& dsi, const Title& t, const std::string& savesDir, const std::string& base)
{
    using namespace melonDS;
    DSi_NAND::NANDImage* image = dsi.SDMMC.GetNAND();
    if (!t.DsiWare() || !image || !*image || savesDir.empty())
        return;
    DSi_NAND::NANDMount mount(*image);
    if (!mount)
        return;
    const u32 mask = mount.GetTitleDataMask(t.TidHigh, t.TidLow);
    static const struct { int Type; const char* Suffix; } kinds[] = {
        {DSi_NAND::TitleData_PublicSav, ".public.sav"},
        {DSi_NAND::TitleData_PrivateSav, ".private.sav"},
    };
    for (const auto& k : kinds)
    {
        if (!(mask & (1u << k.Type)))
            continue;
        const std::string out = savesDir + "/" + base + k.Suffix;
        const std::string part = out + ".part";
        std::vector<uint8_t> d;
        if (!mount.ExportTitleData(t.TidHigh, t.TidLow, k.Type, part.c_str()) || !ReadFile(part, d, 64u << 20) ||
            rename(part.c_str(), out.c_str()) != 0)
        {
            unlink(part.c_str());
            Note("dsi: the title's %s could not be copied out of the NAND", k.Suffix + 1);
            continue;
        }
        UserDirs::FixMedia(out);
        Note("dsi: the title's %s copied out of the NAND to %s (%zu bytes, crc %08x)", k.Suffix + 1, out.c_str(), d.size(),
             melonDS::CRC32(d.data(), (melonDS::u32)d.size()));
    }
}

std::string ExportNandTitle(const std::string& titleId, std::string* why)
{
    using namespace melonDS;
    const bool menu = titleId == "menu";
    if (!menu && (titleId.size() != 16 || titleId.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos))
    {
        *why = "a title ID is 16 hex digits (00030005484e4945), or menu";
        return "";
    }
    u32 cat = menu ? 0x00030017u : (u32)strtoul(titleId.substr(0, 8).c_str(), nullptr, 16);
    u32 id = menu ? 0u : (u32)strtoul(titleId.substr(8).c_str(), nullptr, 16);
    const Files f = Scan(BiosDir());
    auto b7i = std::make_unique<DSiBIOSImage>();
    if (f.Nand.empty() || !LoadImage(f.Bios7i, *b7i))
    {
        *why = "the DSi NAND and the DSi ARM7 BIOS are needed in " + BiosDir();
        return "";
    }
    const std::string working = WorkingNand(f.Nand, why);
    if (working.empty())
        return "";
    // read only: nothing of the NAND changes here
    Platform::FileHandle* fh = Platform::OpenFile(working, Platform::FileMode::Read);
    if (!fh)
    {
        *why = "the working NAND could not be opened";
        return "";
    }
    DSi_NAND::NANDImage nand(fh, &(*b7i)[0x8308]);
    if (!nand)
    {
        *why = "the NAND dump has no console footer";
        return "";
    }
    DSi_NAND::NANDMount mount(nand);
    if (!mount)
    {
        *why = "the NAND could not be mounted";
        return "";
    }
    for (u32 c : {0x00030004u, 0x00030005u, 0x0003000Fu, 0x00030015u, 0x00030017u})
    {
        std::vector<u32> list;
        mount.ListTitles(c, list);
        for (u32 t : list)
        {
            u32 version = 0;
            NDSHeader header {};
            mount.GetTitleInfo(c, t, version, &header, nullptr);
            char name[13] = {};
            memcpy(name, header.GameTitle, 12);
            Note("dsi: the NAND holds %08x%08x %s (content %08x)", c, t, name, version);
        }
    }
    if (menu)
    {
        // the system menu: the NAND's only title of 00030017
        std::vector<u32> list;
        mount.ListTitles(cat, list);
        if (list.empty())
        {
            *why = "the NAND has no system menu";
            return "";
        }
        id = list[0];
    }
    u32 version = 0;
    NDSHeader header {};
    mount.GetTitleInfo(cat, id, version, &header, nullptr);
    if (version == 0xFFFFFFFF)
    {
        *why = "the NAND has no title " + titleId;
        return "";
    }
    char path[96];
    snprintf(path, sizeof(path), "0:/title/%08x/%08x/content/%08x.app", cat, id, version);
    char tidText[24];
    snprintf(tidText, sizeof(tidText), "%08x%08x", cat, id);
    const std::string out = UserDirs::PrivateRoot() + "/dsi/app_" + (menu ? std::string("menu") : std::string(tidText)) + ".nds";
    const std::string part = out + ".part";
    if (!mount.ExportFile(path, part.c_str()) || rename(part.c_str(), out.c_str()) != 0)
    {
        unlink(part.c_str());
        *why = std::string("the title's ") + path + " could not be exported";
        return "";
    }
    // its own title metadata next to it (RomArchive::TmdOf), for an install again
    char tmdIn[96];
    snprintf(tmdIn, sizeof(tmdIn), "0:/title/%08x/%08x/content/title.tmd", cat, id);
    const std::string tmdOut = out.substr(0, out.size() - 4) + ".tmd";
    if (!mount.ExportFile(tmdIn, tmdOut.c_str()))
        unlink(tmdOut.c_str());
    Note("dsi: title %s exported from the NAND to %s", tidText, out.c_str());
    return out;
}

bool HasSystemMenu(melonDS::DSi& dsi)
{
    using namespace melonDS;
    DSi_NAND::NANDImage* image = dsi.SDMMC.GetNAND();
    if (!image || !*image)
        return false;
    DSi_NAND::NANDMount mount(*image);
    if (!mount)
        return false;
    std::vector<u32> list;
    mount.ListTitles(0x00030017, list);
    return !list.empty();
}

bool PointMenuAt(melonDS::DSi& dsi, const Title& t)
{
    using namespace melonDS;
    DSi_NAND::NANDImage* image = dsi.SDMMC.GetNAND();
    if (!image || !*image)
        return false;
    DSi_NAND::NANDMount mount(*image);
    DSi_NAND::DSiFirmwareSystemSettings s {};
    if (!mount || !mount.ReadUserData(s))
        return false;
    const uint64_t tid = ((uint64_t)t.TidHigh << 32) | t.TidLow;
    uint64_t now = 0;
    memcpy(&now, &s.SystemMenuMostRecentTitleID, sizeof(now));
    if (now == tid)
        return true;
    memcpy(&s.SystemMenuMostRecentTitleID, &tid, sizeof(tid));
    s.UpdateHash();
    if (!mount.ApplyUserData(s))
        return false;
    Note("dsi: the system menu's cursor set on %08x%08x", t.TidHigh, t.TidLow);
    return true;
}

void MenuStart::Arm(const Title& t)
{
    Code = 0;
    for (int i = 0; i < 4 && i < (int)t.Code.size(); i++)
        Code |= (uint32_t)(uint8_t)t.Code[i] << (8 * i);
    Frames = 0;
    Armed = true;
}

uint32_t MenuStart::Mask(melonDS::NDS& nds)
{
    if (!Armed)
        return 0xFFF;
    uint32_t code = 0;
    memcpy(&code, nds.MainRAM + (0x02FFFE0Cu & nds.MainRAMMask), 4);
    if (code == Code || Frames >= 1200)
    {
        Armed = false;
        Runs = code == Code;
        Note("dsi: %s after %d frames of the system menu", code == Code ? "the title runs" : "the title did not start, the menu stays",
             Frames);
        return 0xFFF;
    }
    Frames++;
    return Frames % 20 < 2 ? 0xFFF & ~1u : 0xFFF;
}

int StateConsole(const std::string& statePath)
{
    const int fd = open(statePath.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    uint8_t head[0x200];
    const ssize_t n = pread(fd, head, sizeof(head), 0);
    close(fd);
    if (n < 0x20 || memcmp(head, "MELN", 4) != 0)
        return -1;
    // the first section is NDSG: its magic, length, 8 reserved bytes, then the config word
    for (ssize_t i = 0x10; i + 20 <= n; i += 4)
        if (memcmp(head + i, "NDSG", 4) == 0)
            return (Le32(head + i + 16) & 1) ? 1 : 0;
    return -1;
}

}
}
