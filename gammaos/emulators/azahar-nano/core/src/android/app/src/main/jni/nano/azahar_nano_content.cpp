// azahar-nano core: game updates and DLC (azahar_nano.h, "Installed content").
//
// A CIA is installed with the core's own writer (Service::AM::CIAFile, the one the emulated AM
// service installs with), into the emulated SD card. What this file adds around it:
//
// - The file is read whole first and every content compared with the SHA-256 its title
//   metadata holds, so a file cut short or damaged is refused before anything is written.
// - The install is all or nothing. The title's content folder, when there is one (an older
//   update, DLC installed before), is renamed aside before the writer starts, and a small
//   journal file says so. When the install succeeds the journal is deleted (that is the
//   commit) and the folder set aside goes; when it fails, or the process dies on the way, the
//   new folder is deleted and the old one renamed back, at once or by RecoverContentJournal
//   the next time the core starts.
// - DLC contents the new file does not carry are moved over from the folder set aside (a DLC
//   CIA may hold only some of a title's contents), as installing on top would have kept them.
// - Removal renames the content folder away first, so a title is never left half deleted.
//
// The work runs on a thread of its own (azn_content_install) or on the caller's
// (azn_content_inspect, azn_content_list, azn_content_remove): never on the emulation thread,
// and nothing here reads or changes the running game.

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <vector>

#include <android/log.h>
#include <cryptopp/sha.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "common/android_utils.h"
#include "common/common_paths.h"
#include "common/file_util.h"
#include "common/logging/log.h"
#include "common/settings.h"
#include "common/swap.h"
#include "common/tar_file.h"
#include "common/zstd_compression.h"
#include "core/core.h"
#include "core/file_sys/cia_container.h"
#include "core/file_sys/title_metadata.h"
#include "core/hle/service/am/am.h"
#include "core/hle/service/fs/archive.h"
#include "core/loader/loader.h"
#include "core/loader/smdh.h"

#include "jni/nano/azahar_nano.h"

#define AZN_TAG "azahar-nano-core"

namespace {

namespace fs = std::filesystem;
using Service::FS::MediaType;

constexpr u32 kHighGame = 0x00040000;
constexpr u32 kHighUpdate = 0x0004000E;
constexpr u32 kHighDlc = 0x0004008C;
// The console's own data archives (shared fonts, among them the Korean, Chinese and Taiwanese
// ones a game of another region asks for; system data; the system's own data titles). They
// live in the console's internal storage, not on the SD card.
constexpr u32 kHighSystemData[] = {0x0004001B, 0x0004009B, 0x000400DB};

// Next to a title's content folder while an install or a removal is under way.
constexpr const char* kPreviousName = "content.gammaos-previous";
constexpr const char* kRemovedName = "content.gammaos-removed";
// The ticket a title had, next to it while a newer one is installed over it.
constexpr const char* kTicketKeptSuffix = ".gammaos-previous";

int KindOf(u64 title_id) {
    switch (static_cast<u32>(title_id >> 32)) {
    case kHighGame:
        return AZN_CONTENT_GAME;
    case kHighUpdate:
        return AZN_CONTENT_UPDATE;
    case kHighDlc:
        return AZN_CONTENT_DLC;
    default:
        for (const u32 high : kHighSystemData) {
            if (static_cast<u32>(title_id >> 32) == high) {
                return AZN_CONTENT_SYSTEM_DATA;
            }
        }
        return AZN_CONTENT_OTHER;
    }
}

// Where a title that may be installed belongs: a system data archive in the internal storage,
// everything else on the SD card.
MediaType MediaOf(u64 title_id) {
    return KindOf(title_id) == AZN_CONTENT_SYSTEM_DATA ? MediaType::NAND : MediaType::SDMC;
}

// The file layer's rule (azn_run): an absolute path is marked native with '!'.
std::string CorePath(const char* path) {
    std::string p = path ? path : "";
    if (!p.empty() && p[0] == '/') {
        p = "!" + p;
    }
    return p;
}

// A path of the file layer as the kernel knows it.
std::string HostPath(const std::string& core_path) {
    return AndroidUtils::TranslateFilePath(core_path);
}

std::string TitleDir(u64 title_id) {
    return HostPath(Service::AM::GetTitlePath(MediaOf(title_id), title_id));
}

std::string JournalPath() {
    return HostPath(FileUtil::GetUserPath(FileUtil::UserPath::SysDataDir)) +
           "content-install.journal";
}

void SyncDirOf(const std::string& file) {
    const std::string dir = fs::path(file).parent_path().string();
    const int fd = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        fsync(fd);
        close(fd);
    }
}

// What was written to the storage that holds a folder reaches it before the caller goes on.
void SyncStorageOf(const std::string& dir) {
    const int fd = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        syncfs(fd);
        close(fd);
    }
}

// The journal: one line per fact, written whole and renamed into place, so it is either the
// old one, the new one or absent, never half a file.
struct Journal {
    std::string op;          // "install" or "remove"
    std::string title_dir;   // the title's folder on the host, with its trailing slash
    std::string ticket;      // the ticket file this install writes, "" when unknown
    bool ticket_existed = false;
};

bool WriteJournal(const Journal& j) {
    const std::string path = JournalPath();
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f) {
        return false;
    }
    fprintf(f, "op=%s\ntitle_dir=%s\nticket=%s\nticket_existed=%d\n", j.op.c_str(),
            j.title_dir.c_str(), j.ticket.c_str(), j.ticket_existed ? 1 : 0);
    const bool ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    fclose(f);
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    SyncDirOf(path);
    return true;
}

bool ReadJournal(Journal& j) {
    FILE* f = fopen(JournalPath().c_str(), "r");
    if (!f) {
        return false;
    }
    char line[4096];
    while (fgets(line, sizeof(line), f)) {
        std::string s = line;
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) {
            s.pop_back();
        }
        const auto eq = s.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = s.substr(0, eq), value = s.substr(eq + 1);
        if (key == "op") {
            j.op = value;
        } else if (key == "title_dir") {
            j.title_dir = value;
        } else if (key == "ticket") {
            j.ticket = value;
        } else if (key == "ticket_existed") {
            j.ticket_existed = value == "1";
        }
    }
    fclose(f);
    return true;
}

void DropJournal() {
    const std::string path = JournalPath();
    unlink(path.c_str());
    SyncDirOf(path);
}

// A title folder this file may delete in: one below a "title" folder, nothing else. A journal
// is a file on disk, and a damaged one must never point a recursive delete anywhere else.
bool IsTitleDir(const std::string& dir) {
    return dir.size() > 20 && dir.back() == '/' && dir.find("/title/") != std::string::npos;
}

// Folders an install made and left empty go again, up to the "title" folder, so a title that
// was installed and removed leaves the tree as it found it.
void PruneEmptyDirs(const std::string& title_dir) {
    std::error_code ec;
    fs::path p = fs::path(title_dir).parent_path();   // (title_dir ends with a slash)
    for (int up = 0; up < 2; up++) {
        if (!fs::is_directory(p, ec) || !fs::is_empty(p, ec)) {
            return;
        }
        fs::remove(p, ec);
        p = p.parent_path();
    }
}

// Puts a title back as it was before an install that did not finish.
void RollBackInstall(const Journal& j) {
    if (!IsTitleDir(j.title_dir)) {
        return;
    }
    std::error_code ec;
    const fs::path content = j.title_dir + "content";
    const fs::path previous = j.title_dir + kPreviousName;
    fs::remove_all(content, ec);
    if (fs::exists(previous, ec)) {
        fs::rename(previous, content, ec);
    }
    if (!j.ticket.empty()) {
        // the ticket the title had comes back; one the install brought goes
        const fs::path kept = j.ticket + kTicketKeptSuffix;
        if (j.ticket_existed && fs::exists(kept, ec)) {
            fs::rename(kept, j.ticket, ec);
        } else if (!j.ticket_existed) {
            fs::remove(j.ticket, ec);
        }
    }
    PruneEmptyDirs(j.title_dir);
}

std::mutex s_recover_mutex;

// Finishes what a journal left by a process that died says: an install is rolled back, a
// removal completed.
void RecoverContentJournalLocked() {
    Journal j;
    if (!ReadJournal(j)) {
        return;
    }
    if (j.op == "install") {
        __android_log_print(ANDROID_LOG_WARN, AZN_TAG,
                            "content: an install into %s did not finish, the title is put back "
                            "as it was",
                            j.title_dir.c_str());
        RollBackInstall(j);
    } else if (j.op == "remove" && IsTitleDir(j.title_dir)) {
        __android_log_print(ANDROID_LOG_WARN, AZN_TAG,
                            "content: the removal of %s did not finish, completing it",
                            j.title_dir.c_str());
        std::error_code ec;
        fs::remove_all(j.title_dir + kRemovedName, ec);
        PruneEmptyDirs(j.title_dir);
    }
    DropJournal();
}

// One CIA, opened: the file (through the Z3DS reader when it is compressed) and its parsed
// headers.
struct OpenedCia {
    std::unique_ptr<FileUtil::IOFileBase> file;
    FileSys::CIAContainer container;
    bool compressed = false;
};

// The first words of a file read as a CIA header that can be one: the header's own size, and
// section sizes a real CIA can have that fit in the file. The container reader allocates what
// those sizes say before it reads, so a file that is something else (its first bytes are then
// arbitrary numbers, up to 4 GiB each) must never reach it: one such file in a folder the menu
// searched took the whole process past 3 GiB.
bool PlausibleCiaHeader(FileUtil::IOFileBase& file) {
    struct Start {
        u32_le header_size;
        u16_le type;
        u16_le version;
        u32_le cert_size;
        u32_le tik_size;
        u32_le tmd_size;
        u32_le meta_size;
        u64_le content_size;
    } start{};
    static_assert(sizeof(Start) == 0x20);
    if (file.ReadAtBytes(reinterpret_cast<u8*>(&start), sizeof(start), 0) != sizeof(start)) {
        return false;
    }
    const u64 file_size = file.GetSize();
    // a ticket is under 1 KiB, the certificates 2.5 KiB, a title metadata of the most contents
    // a title can have about 3 MiB, the meta section 15 KiB
    constexpr u32 small = 0x10000, tmd_most = 0x400000;
    return start.header_size == FileSys::CIA_HEADER_SIZE && start.cert_size <= small &&
           start.tik_size >= 0x140 && start.tik_size <= small && start.tmd_size >= 0xB04 &&
           start.tmd_size <= tmd_most && start.meta_size <= small &&
           static_cast<u64>(start.cert_size) + start.tik_size + start.tmd_size + FileSys::CIA_HEADER_SIZE <=
               file_size;
}

// AZN_CONTENT_OK, AZN_CONTENT_ENCRYPTED (the headers are still filled) or AZN_CONTENT_NOT_CIA.
int OpenCia(std::unique_ptr<FileUtil::IOFileBase> file, OpenedCia& out) {
    if (!file || !file->IsGood()) {
        return AZN_CONTENT_NOT_FOUND;
    }
    out.compressed =
        FileUtil::Z3DSReadIOFile::GetUnderlyingFileMagic(file.get()) != std::nullopt;
    if (out.compressed) {
        file = std::make_unique<FileUtil::Z3DSReadIOFile>(std::move(file));
    }
    out.file = std::move(file);
    if (!PlausibleCiaHeader(*out.file)) {
        return AZN_CONTENT_NOT_CIA;
    }
    out.file->Seek(0, SEEK_SET);
    if (out.container.Load(out.file.get()) != Loader::ResultStatus::Success) {
        return AZN_CONTENT_NOT_CIA;
    }
    const FileSys::TitleMetadata& tmd = out.container.GetTitleMetadata();
    if (tmd.GetContentCount() == 0) {
        return AZN_CONTENT_NOT_CIA;
    }
    if (tmd.HasEncryptedContent(out.container.GetHeader())) {
        return AZN_CONTENT_ENCRYPTED;
    }
    return AZN_CONTENT_OK;
}

// The CIAs a file holds: itself, or the .cia and .zcia members of a bundle (a tar archive).
// `open` is called for each in order and stops the walk by returning false. Returns how many
// CIAs the file holds, 0 for a bundle without any (or one that holds something else: a bundle
// ROM is a game, not installable content).
int ForEachCia(const std::string& core_path,
               const std::function<bool(std::unique_ptr<FileUtil::IOFileBase>, int index,
                                        int count)>& open) {
    if (auto tar = FileUtil::TarArchive::OpenTarArchive(core_path)) {
        std::vector<std::string> names;
        for (const auto& f : tar->GetFileList()) {
            if (f.name.ends_with(".cia") || f.name.ends_with(".zcia")) {
                names.push_back(f.name);
            } else if (f.name != "metadata") {
                return 0;
            }
        }
        int index = 0;
        for (const std::string& name : names) {
            if (!open(tar->OpenSubFile(name), ++index, static_cast<int>(names.size()))) {
                break;
            }
        }
        return static_cast<int>(names.size());
    }
    open(std::make_unique<FileUtil::IOFile>(core_path, "rb"), 1, 1);
    return 1;
}

void FillInfo(OpenedCia& cia, azn_content_info& info) {
    const FileSys::TitleMetadata& tmd = cia.container.GetTitleMetadata();
    info.title_id = tmd.GetTitleID();
    info.size = tmd.GetCombinedContentSize(cia.container.GetHeader());
    info.version = tmd.GetTitleVersion();
    info.kind = KindOf(info.title_id);
    info.compressed = cia.compressed ? 1 : 0;
}

// ---- the install ----

struct InstallState {
    std::mutex mutex;
    azn_content_progress progress{};
    std::thread worker;
    bool running = false;
};
InstallState s_install;

void SetStep(int step, u64 total) {
    std::scoped_lock lock{s_install.mutex};
    s_install.progress.step = step;
    s_install.progress.done = 0;
    s_install.progress.total = total;
}

void SetDone(u64 done) {
    std::scoped_lock lock{s_install.mutex};
    s_install.progress.done = done;
}

// Reads every content the CIA carries and compares it with the size and the SHA-256 its
// title metadata gives. The contents are plain data here (an encrypted CIA never gets this
// far), which is what the hash is of.
int CheckCiaData(OpenedCia& cia) {
    const FileSys::TitleMetadata& tmd = cia.container.GetTitleMetadata();
    const FileSys::CIAHeader* header = cia.container.GetHeader();
    const u64 file_size = cia.file->GetSize();
    u64 total = 0;
    for (std::size_t i = 0; i < tmd.GetContentCount(); i++) {
        total += cia.container.GetContentSize(i);
    }
    SetStep(AZN_CONTENT_CHECKING, total);
    std::vector<u8> buffer(1 << 20);
    u64 done = 0;
    for (std::size_t i = 0; i < tmd.GetContentCount(); i++) {
        if (!header->IsContentPresent(i)) {
            continue;
        }
        const u64 offset = cia.container.GetContentOffset(i);
        const u64 size = tmd.GetContentSizeByIndex(i);
        if (offset > file_size || size > file_size - offset) {
            LOG_ERROR(Service_AM, "content: content {} runs past the end of the file", i);
            return AZN_CONTENT_DAMAGED;
        }
        CryptoPP::SHA256 sha;
        u64 at = 0;
        while (at < size) {
            const std::size_t want = static_cast<std::size_t>(std::min<u64>(buffer.size(), size - at));
            if (cia.file->ReadAtBytes(buffer.data(), want, offset + at) != want) {
                LOG_ERROR(Service_AM, "content: content {} cannot be read to its end", i);
                return AZN_CONTENT_DAMAGED;
            }
            if (at == 0 && want >= 0x200) {
                // An NCCH without the NoCrypto flag (bit 2 of its flag byte 7, at 0x18F) is
                // encrypted inside, whatever the title metadata says of the CIA's own layer.
                const bool ncch = std::memcmp(buffer.data() + 0x100, "NCCH", 4) == 0;
                const bool plain = (buffer[0x188 + 7] & 0x4) != 0;
                if (ncch && !plain) {
                    return AZN_CONTENT_ENCRYPTED;
                }
            }
            sha.Update(buffer.data(), want);
            at += want;
            done += want;
            SetDone(done);
        }
        std::array<u8, CryptoPP::SHA256::DIGESTSIZE> digest{};
        sha.Final(digest.data());
        if (digest != tmd.GetContentHashByIndex(i)) {
            LOG_ERROR(Service_AM, "content: content {} does not match its checksum", i);
            return AZN_CONTENT_DAMAGED;
        }
    }
    return AZN_CONTENT_OK;
}

// Room on the storage that holds the emulated SD card for `need` more bytes (and a margin for
// the folders and the metadata).
bool HasRoomFor(const std::string& title_dir, u64 need) {
    fs::path p = title_dir;
    std::error_code ec;
    while (!p.empty() && !fs::exists(p, ec)) {
        p = p.parent_path();
    }
    struct statvfs vfs {};
    if (p.empty() || statvfs(p.c_str(), &vfs) != 0) {
        return true;   // unknown: the write itself will say
    }
    const u64 free_bytes = static_cast<u64>(vfs.f_bavail) * vfs.f_frsize;
    constexpr u64 margin = 16ull << 20;
    return free_bytes >= need + margin;
}

// Contents the new title metadata lists but the new CIA did not carry come over from the
// folder set aside (the files keep their names: a content's file is named by its content id).
void KeepEarlierContents(const std::string& title_dir, const FileSys::TitleMetadata& tmd) {
    std::unordered_set<std::string> wanted;
    for (std::size_t i = 0; i < tmd.GetContentCount(); i++) {
        char name[32];
        snprintf(name, sizeof(name), "%08x.app", tmd.GetContentIDByIndex(i));
        wanted.insert(name);
    }
    const fs::path previous = title_dir + kPreviousName;
    const fs::path content = title_dir + "content";
    std::error_code ec;
    // (listed first, moved after: the folder is not changed while it is walked)
    std::vector<fs::path> earlier;
    for (fs::recursive_directory_iterator it(previous, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec) && wanted.contains(it->path().filename().string())) {
            earlier.push_back(it->path());
        }
    }
    int kept = 0;
    for (const fs::path& from : earlier) {
        const fs::path target = content / fs::relative(from, previous, ec);
        if (ec || fs::exists(target, ec)) {
            continue;
        }
        fs::create_directories(target.parent_path(), ec);
        fs::rename(from, target, ec);
        if (!ec) {
            kept++;
        }
    }
    if (kept) {
        LOG_INFO(Service_AM, "content: {} earlier content file(s) kept", kept);
    }
}

// What the install wrote is all there: the title metadata reads back and every content the
// CIA carried has its file (of the size the metadata gives, unless installs are compressed).
bool InstalledWhole(u64 title_id, OpenedCia& cia) {
    const FileSys::TitleMetadata& tmd = cia.container.GetTitleMetadata();
    FileSys::TitleMetadata installed;
    const MediaType media = MediaOf(title_id);
    if (installed.Load(Service::AM::GetTitleMetadataPath(media, title_id)) !=
            Loader::ResultStatus::Success ||
        installed.GetTitleID() != title_id) {
        return false;
    }
    for (std::size_t i = 0; i < tmd.GetContentCount(); i++) {
        if (!cia.container.GetHeader()->IsContentPresent(i)) {
            continue;
        }
        const std::string path = Service::AM::GetTitleContentPath(media, title_id, i);
        if (!FileUtil::Exists(path)) {
            return false;
        }
        if (!Settings::values.compress_cia_installs &&
            FileUtil::GetSize(path) != tmd.GetContentSizeByIndex(i)) {
            return false;
        }
    }
    return true;
}

// One CIA into the emulated SD card, all or nothing.
int InstallOne(OpenedCia& cia) {
    const FileSys::TitleMetadata& tmd = cia.container.GetTitleMetadata();
    const u64 title_id = tmd.GetTitleID();
    // What belongs on the SD card is installed (a game, its update, its DLC), and of the
    // console's internal storage only its data archives (a font a game of another region
    // needs): never a system program, which could stop every game from starting.
    const MediaType media = MediaOf(title_id);
    if (Service::AM::GetTitleMediaType(title_id) != media) {
        LOG_ERROR(Service_AM, "content: title {:016X} is neither an SD card title nor a system data archive", title_id);
        return AZN_CONTENT_NOT_CIA;
    }
    const std::string title_dir = TitleDir(title_id);
    if (!IsTitleDir(title_dir)) {
        return AZN_CONTENT_WRITE;
    }
    // Room first (it costs nothing to ask), then the file read whole against its checksums.
    const u64 size = tmd.GetCombinedContentSize(cia.container.GetHeader());
    if (!HasRoomFor(title_dir, size)) {
        return AZN_CONTENT_NO_SPACE;
    }
    const int checked = CheckCiaData(cia);
    if (checked != AZN_CONTENT_OK) {
        return checked;
    }

    std::error_code ec;
    Journal journal;
    journal.op = "install";
    journal.title_dir = title_dir;
    journal.ticket = HostPath(Service::AM::GetTicketPath(
        cia.container.GetTicket().GetTitleID(), cia.container.GetTicket().GetTicketID()));
    journal.ticket_existed = fs::exists(journal.ticket, ec);
    // (a folder and a ticket copy left by an install that was committed but not tidied up:
    // nothing refers to them)
    fs::remove_all(title_dir + kPreviousName, ec);
    fs::remove(journal.ticket + kTicketKeptSuffix, ec);
    if (!WriteJournal(journal)) {
        return AZN_CONTENT_WRITE;
    }
    if (journal.ticket_existed) {
        fs::copy_file(journal.ticket, journal.ticket + kTicketKeptSuffix,
                      fs::copy_options::overwrite_existing, ec);
    }
    const bool had_content = fs::exists(title_dir + "content", ec);
    if (had_content) {
        fs::rename(title_dir + "content", title_dir + kPreviousName, ec);
        if (ec) {
            DropJournal();
            return AZN_CONTENT_WRITE;
        }
    }

    // The core's CIA writer takes the file from its first byte to its last, as the AM service
    // feeds it.
    SetStep(AZN_CONTENT_INSTALLING, cia.file->GetSize());
    bool written = true;
    {
        Service::AM::CIAFile writer(Core::System::GetInstance(), media);
        std::vector<u8> buffer(1 << 18);
        const u64 file_size = cia.file->GetSize();
        u64 at = 0;
        while (at < file_size && written) {
            const std::size_t want =
                static_cast<std::size_t>(std::min<u64>(buffer.size(), file_size - at));
            if (cia.file->ReadAtBytes(buffer.data(), want, at) != want) {
                written = false;
                break;
            }
            const auto result = writer.Write(at, want, true, false, buffer.data());
            if (result.Failed()) {
                LOG_ERROR(Service_AM, "content: the CIA writer stopped at {} with {:08X}", at,
                          result.Code().raw);
                written = false;
                break;
            }
            at += want;
            SetDone(at);
        }
        if (written) {
            writer.Close();
        } else {
            writer.Cancel();
        }
        for (const auto& r : writer.GetInstallResults()) {
            written = written && r.result.IsSuccess();
        }
    }

    SetStep(AZN_CONTENT_FINISHING, 0);
    if (written && !InstalledWhole(title_id, cia)) {
        LOG_ERROR(Service_AM, "content: title {:016X} is not whole after the install", title_id);
        written = false;
    }
    if (!written) {
        // (out of room is the one write failure the player can do something about)
        const bool full = !HasRoomFor(title_dir, 0);
        RollBackInstall(journal);
        DropJournal();
        return full ? AZN_CONTENT_NO_SPACE : AZN_CONTENT_WRITE;
    }
    if (had_content) {
        KeepEarlierContents(title_dir, tmd);
    }
    SyncStorageOf(title_dir);
    DropJournal();   // the commit: from here the new title is the title
    fs::remove_all(title_dir + kPreviousName, ec);
    fs::remove(journal.ticket + kTicketKeptSuffix, ec);
    return AZN_CONTENT_OK;
}

void InstallThread(std::string core_path) {
    int error = AZN_CONTENT_OK;
    int members = 0;
    try {
        if (!FileUtil::Exists(core_path)) {
            error = AZN_CONTENT_NOT_FOUND;
        } else {
            members = ForEachCia(core_path, [&](std::unique_ptr<FileUtil::IOFileBase> file,
                                                int index, int count) {
                OpenedCia cia;
                error = OpenCia(std::move(file), cia);
                if (error == AZN_CONTENT_OK || error == AZN_CONTENT_ENCRYPTED) {
                    azn_content_info info{};
                    FillInfo(cia, info);
                    std::scoped_lock lock{s_install.mutex};
                    s_install.progress.title_id = info.title_id;
                    s_install.progress.version = info.version;
                    s_install.progress.kind = info.kind;
                    s_install.progress.member = index;
                    s_install.progress.members = count;
                }
                if (error == AZN_CONTENT_OK) {
                    error = InstallOne(cia);
                }
                return error == AZN_CONTENT_OK;
            });
            if (members == 0) {
                error = AZN_CONTENT_NOT_CIA;
            }
        }
    } catch (const std::exception& e) {
        LOG_ERROR(Service_AM, "content: the install stopped: {}", e.what());
        std::scoped_lock recover{s_recover_mutex};
        RecoverContentJournalLocked();
        error = AZN_CONTENT_WRITE;
    }
    std::scoped_lock lock{s_install.mutex};
    s_install.progress.step = AZN_CONTENT_DONE;
    s_install.progress.error = error;
    s_install.running = false;
    __android_log_print(error == AZN_CONTENT_OK ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, AZN_TAG,
                        "content: install of %s ended with %d (title %016llX version %u)",
                        core_path.c_str(), error,
                        static_cast<unsigned long long>(s_install.progress.title_id),
                        s_install.progress.version);
}

// ---- the list ----

// Bytes and files of the contents a title metadata lists that are on the SD card.
void MeasureInstalled(u64 title_id, const FileSys::TitleMetadata& tmd, azn_content_entry& e) {
    for (std::size_t i = 0; i < tmd.GetContentCount(); i++) {
        const std::string path = Service::AM::GetTitleContentPath(MediaType::SDMC, title_id, i);
        if (!path.empty() && FileUtil::Exists(path)) {
            e.size += FileUtil::GetSize(path);
            e.contents++;
        }
    }
}

bool InstalledEntry(u64 title_id, azn_content_entry& e) {
    const std::string tmd_path = Service::AM::GetTitleMetadataPath(MediaType::SDMC, title_id);
    if (tmd_path.empty() || !FileUtil::Exists(tmd_path)) {
        return false;
    }
    FileSys::TitleMetadata tmd;
    if (tmd.Load(tmd_path) != Loader::ResultStatus::Success) {
        return false;
    }
    e = {};
    e.title_id = title_id;
    e.version = tmd.GetTitleVersion();
    e.kind = KindOf(title_id);
    MeasureInstalled(title_id, tmd, e);
    return e.contents > 0;
}

} // namespace

// Called by azn_init and azn_set_user_folder (azahar_nano.cpp): before anything reads the
// emulated SD card.
void RecoverContentJournal() {
    std::scoped_lock lock{s_recover_mutex};
    RecoverContentJournalLocked();
}

extern "C" {

int azn_content_inspect(const char* path, struct azn_content_info* out) {
    azn_content_info info{};
    int error = AZN_CONTENT_NOT_FOUND;
    const std::string core_path = CorePath(path);
    if (!core_path.empty() && FileUtil::Exists(core_path) && !FileUtil::IsDirectory(core_path)) {
        error = AZN_CONTENT_NOT_CIA;
        try {
            int worst = AZN_CONTENT_OK;
            bool first = true;
            info.members = ForEachCia(core_path, [&](std::unique_ptr<FileUtil::IOFileBase> file,
                                                     int, int) {
                OpenedCia cia;
                const int r = OpenCia(std::move(file), cia);
                if (first && (r == AZN_CONTENT_OK || r == AZN_CONTENT_ENCRYPTED)) {
                    FillInfo(cia, info);
                }
                first = false;
                if (r != AZN_CONTENT_OK && worst == AZN_CONTENT_OK) {
                    worst = r;
                }
                return true;
            });
            error = info.members == 0 ? AZN_CONTENT_NOT_CIA : worst;
        } catch (const std::exception& e) {
            LOG_ERROR(Service_AM, "content: {} cannot be read: {}", core_path, e.what());
            error = AZN_CONTENT_NOT_CIA;
        }
    }
    if (out) {
        *out = info;
    }
    return error;
}

int azn_content_install(const char* path) {
    std::scoped_lock lock{s_install.mutex};
    if (s_install.running) {
        return AZN_CONTENT_BUSY;
    }
    if (s_install.worker.joinable()) {
        s_install.worker.join();   // (the one before ended: running is false)
    }
    s_install.progress = {};
    s_install.progress.step = AZN_CONTENT_CHECKING;
    s_install.running = true;
    s_install.worker = std::thread(InstallThread, CorePath(path));
    return AZN_CONTENT_OK;
}

void azn_content_poll(struct azn_content_progress* out) {
    if (!out) {
        return;
    }
    std::scoped_lock lock{s_install.mutex};
    *out = s_install.progress;
}

int azn_content_list(uint64_t game_title_id, const char* rom_path, struct azn_content_entry* out,
                     int cap) {
    std::vector<azn_content_entry> found;
    const u64 low = game_title_id & 0xFFFFFFFFull;
    try {
        for (const u32 high : {kHighUpdate, kHighDlc}) {
            azn_content_entry e{};
            if (InstalledEntry((static_cast<u64>(high) << 32) | low, e)) {
                found.push_back(e);
            }
        }
        // What the bundle ROM carries, read from the file itself (the running game's own
        // handler belongs to the emulation thread).
        const std::string core_path = CorePath(rom_path);
        if (!core_path.empty() && FileUtil::TarArchive::OpenTarArchive(core_path)) {
            Service::AM::BundleCIAHandler bundle;
            if (bundle.RegisterBundle(core_path)) {
                for (const auto& [title_id, media] : bundle.List()) {
                    const int kind = KindOf(title_id);
                    if ((kind != AZN_CONTENT_UPDATE && kind != AZN_CONTENT_DLC) ||
                        (title_id & 0xFFFFFFFFull) != low) {
                        continue;
                    }
                    const FileSys::TitleMetadata* tmd = bundle.GetTitleMetadata(title_id, media);
                    if (!tmd) {
                        continue;
                    }
                    azn_content_entry e{};
                    e.title_id = title_id;
                    e.version = tmd->GetTitleVersion();
                    e.kind = kind;
                    e.from_bundle = 1;
                    for (std::size_t i = 0; i < tmd->GetContentCount(); i++) {
                        if (bundle.HasContent(title_id, media, i)) {
                            e.size += tmd->GetContentSizeByIndex(i);
                            e.contents++;
                        }
                    }
                    found.push_back(e);
                }
            }
        }
    } catch (const std::exception& e) {
        LOG_ERROR(Service_AM, "content: the list stopped: {}", e.what());
    }
    for (int i = 0; out && i < cap && i < static_cast<int>(found.size()); i++) {
        out[i] = found[i];
    }
    return static_cast<int>(found.size());
}

int azn_content_app_path(uint64_t title_id, char* out, int cap, uint32_t* version) {
    if (out && cap > 0) {
        out[0] = '\0';
    }
    if (KindOf(title_id) != AZN_CONTENT_GAME) {
        return 0;
    }
    azn_content_entry e{};
    if (!InstalledEntry(title_id, e)) {
        return 0;
    }
    const std::string core_path = Service::AM::GetTitleContentPath(MediaType::SDMC, title_id);
    if (core_path.empty() || !FileUtil::Exists(core_path)) {
        return 0;
    }
    const std::string host = HostPath(core_path);
    if (version) {
        *version = e.version;
    }
    if (out && cap > 0) {
        std::snprintf(out, static_cast<std::size_t>(cap), "%s", host.c_str());
    }
    return static_cast<int>(host.size());
}

int azn_content_remove(uint64_t title_id) {
    const int kind = KindOf(title_id);
    if (kind != AZN_CONTENT_UPDATE && kind != AZN_CONTENT_DLC) {
        return AZN_CONTENT_NOT_INSTALLED;
    }
    {
        std::scoped_lock lock{s_install.mutex};
        if (s_install.running) {
            return AZN_CONTENT_BUSY;
        }
    }
    std::scoped_lock recover{s_recover_mutex};
    const std::string title_dir = TitleDir(title_id);
    std::error_code ec;
    if (!IsTitleDir(title_dir) || !fs::exists(title_dir + "content", ec)) {
        return AZN_CONTENT_NOT_INSTALLED;
    }
    Journal journal;
    journal.op = "remove";
    journal.title_dir = title_dir;
    if (!WriteJournal(journal)) {
        return AZN_CONTENT_WRITE;
    }
    fs::remove_all(title_dir + kRemovedName, ec);
    fs::rename(title_dir + "content", title_dir + kRemovedName, ec);
    if (ec) {
        DropJournal();
        return AZN_CONTENT_WRITE;
    }
    // (the title is gone from here on; what follows only frees the space)
    fs::remove_all(title_dir + kRemovedName, ec);
    // its tickets: <title id>.<ticket id>.tik
    {
        const fs::path sample = HostPath(Service::AM::GetTicketPath(title_id, 0));
        char prefix[24];
        snprintf(prefix, sizeof(prefix), "%016llX.", static_cast<unsigned long long>(title_id));
        std::error_code tec;
        for (fs::directory_iterator it(sample.parent_path(), tec), end; !tec && it != end;
             it.increment(tec)) {
            if (it->path().filename().string().starts_with(prefix)) {
                fs::remove(it->path(), ec);
            }
        }
    }
    PruneEmptyDirs(title_dir);
    DropJournal();
    __android_log_print(ANDROID_LOG_INFO, AZN_TAG, "content: title %016llX removed",
                        static_cast<unsigned long long>(title_id));
    return AZN_CONTENT_OK;
}

int azn_rom_smdh(const char* rom_path, uint8_t* out, int cap) {
    const std::string core_path = CorePath(rom_path);
    if (core_path.empty()) {
        return 0;
    }
    try {
        std::unique_ptr<Loader::AppLoader> loader = Loader::GetLoader(core_path);
        std::vector<u8> icon;
        if (!loader || loader->ReadIcon(icon, false) != Loader::ResultStatus::Success ||
            icon.size() < sizeof(Loader::SMDH)) {
            return 0;
        }
        if (out && cap > 0) {
            std::memcpy(out, icon.data(), std::min<std::size_t>(icon.size(), static_cast<std::size_t>(cap)));
        }
        return static_cast<int>(icon.size());
    } catch (const std::exception&) {
        return 0;
    }
}

int azn_rom_bundle(const char* out_path, const char* game_path, const char* const* content_paths,
                   int content_count) {
    const std::string out = CorePath(out_path), game = CorePath(game_path);
    if (out.empty() || game.empty()) {
        return AZN_ERROR_OTHER;
    }
    std::vector<std::string> contents;
    for (int i = 0; content_paths && i < content_count; i++) {
        contents.push_back(CorePath(content_paths[i]));
    }
    try {
        const Loader::ResultStatus result =
            Loader::CreateBundleFile(out, game, contents, [](std::size_t, std::size_t) {});
        if (result != Loader::ResultStatus::Success) {
            LOG_ERROR(Loader, "bundle: {} was not made ({})", out, static_cast<int>(result));
            return AZN_ERROR_LOADER;
        }
    } catch (const std::exception& e) {
        LOG_ERROR(Loader, "bundle: {} was not made: {}", out, e.what());
        return AZN_ERROR_OTHER;
    }
    return AZN_OK;
}

} // extern "C"
