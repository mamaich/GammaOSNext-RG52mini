// The in-game menu's Updates and DLC pages (Overlay.h).
//
// Three pages, built from the same rows as every other page:
//
// - Updates and DLC: what the running game has (its update and its DLC, installed on the
//   emulated SD card or carried by the bundle ROM it was started from), the installable files
//   found next to the game, the file picker, and the last result. A on an installed title asks
//   whether to remove it; content of a bundle is listed and cannot be removed, because it is not
//   installed.
// - The file picker: one folder at a time, folders first, then the files the core installs
//   (.cia, .zcia, .bcia), each list in the order of their names. It opens in the game's
//   folder; Up one folder climbs, Places lists the game's folder, the ROMs folders and the
//   storage roots. A folder slides in from the right and its parent from the left, as a page
//   and the one before it do; B climbs a folder at a time, as far as the folder the picker
//   opened in or the place the folder belongs to, and leaves the picker from there.
// - The install: the step it is at, its share done on the level bar, the seconds it has taken, the
//   file. It holds the keys until the core's thread has ended (the game stays paused behind
//   it), then gives way to the page it came from with the result in a message and on the
//   Updates and DLC page.
//
// The zero step path: an update or DLC file put in the game's own folder, or in a folder named
// "updates" or "dlc" inside it, is offered on the page without browsing. The folders are
// searched on a thread of their own each time the menu opens (only names are read, and the
// headers of the .cia files), and only files for the running game's title that are not
// installed already are offered.
//
// Nothing here runs on the emulation thread or the input thread: the pages are built and the
// folders read on the menu's thread, the search on its own, the install on the core's.
#define LOG_TAG "azahar-nano"

#include "Overlay.h"
#include "OverlayInternal.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <algorithm>
#include <cctype>

#include <log/log.h>

#include "AzaharNanoApi.h"
#include "MenuKeys.h"
#include "MenuLang.h"
#include "NanoStoragePath.h"

namespace azahar_nano {

using MenuLang::F;
using MenuLang::T;
using namespace ovl;

namespace {

// the most files of a folder the search reads the headers of
constexpr int kScanMost = 200;
// the most entries of a folder the picker lists
constexpr size_t kPickMost = 2000;

std::string baseName(const std::string& path) {
    const size_t s = path.find_last_of('/');
    return s == std::string::npos ? path : path.substr(s + 1);
}

std::string dirName(const std::string& path) {
    const size_t s = path.find_last_of('/');
    if (s == std::string::npos) return std::string();
    return s == 0 ? std::string("/") : path.substr(0, s);
}

// a file the core installs, by its name
bool installableName(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return false;
    const std::string ext = lowerCase(name.substr(dot));
    return ext == ".cia" || ext == ".zcia" || ext == ".bcia";
}

bool isDir(const std::string& path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// names as a person orders them: without regard to case, runs of digits by their value
bool nameBefore(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (isdigit((unsigned char)a[i]) && isdigit((unsigned char)b[j])) {
            size_t ia = i, jb = j;
            while (ia < a.size() && a[ia] == '0') ia++;
            while (jb < b.size() && b[jb] == '0') jb++;
            size_t ea = ia, eb = jb;
            while (ea < a.size() && isdigit((unsigned char)a[ea])) ea++;
            while (eb < b.size() && isdigit((unsigned char)b[eb])) eb++;
            if (ea - ia != eb - jb) return ea - ia < eb - jb;
            const int c = a.compare(ia, ea - ia, b, jb, eb - jb);
            if (c != 0) return c < 0;
            i = ea;
            j = eb;
            continue;
        }
        const int ca = tolower((unsigned char)a[i]), cb = tolower((unsigned char)b[j]);
        if (ca != cb) return ca < cb;
        i++;
        j++;
    }
    return a.size() - i < b.size() - j;
}

// "1.2.0" of a title version (major in the bits from 10 up, minor in 6 bits, micro in 4)
std::string versionText(uint32_t v) {
    char t[32];
    snprintf(t, sizeof(t), "%u.%u.%u", (v >> 10) & 0x3F, (v >> 4) & 0x3F, v & 0xF);
    return t;
}

std::string sizeText(uint64_t bytes) {
    if (bytes >= (1ull << 30)) return F("%.1f GB", (double)bytes / (double)(1ull << 30));
    if (bytes >= (1ull << 20)) return F("%.0f MB", (double)bytes / (double)(1ull << 20));
    return F("%.0f KB", std::max(1.0, (double)bytes / 1024.0));
}

std::string titleText(uint64_t id) {
    char t[24];
    snprintf(t, sizeof(t), "%016llX", (unsigned long long)id);
    return t;
}

// the same game: an update and DLC carry the game's own number in the low half of their id
bool sameGame(uint64_t a, uint64_t b) {
    return a != 0 && b != 0 && (uint32_t)a == (uint32_t)b;
}

// why a file is not installed, or how its install ended
std::string errorText(int error) {
    switch (error) {
    case AZN_CONTENT_NOT_FOUND: return T("The file cannot be opened");
    case AZN_CONTENT_NOT_CIA: return T("Not a CIA file");
    case AZN_CONTENT_ENCRYPTED: return T("Encrypted: only decrypted CIA files install");
    case AZN_CONTENT_DAMAGED: return T("Damaged: the file is cut short or fails its own checksums");
    case AZN_CONTENT_NO_SPACE: return T("Not enough free space");
    case AZN_CONTENT_WRITE: return T("Could not write to the emulated SD card");
    case AZN_CONTENT_BUSY: return T("Another install is running");
    case AZN_CONTENT_NOT_INSTALLED: return T("It is not installed");
    default: return T("Failed");
    }
}

// the places the picker starts from: the storage roots and their ROMs folders
struct Place {
    const char* label;      // English
    std::string path;
};

std::vector<Place> storagePlaces() {
    std::vector<Place> out;
    const std::string internal = nano_storage::directPath("/sdcard");
    if (isDir(internal + "/ROMs")) out.push_back({"ROMs on internal storage", internal + "/ROMs"});
    std::vector<std::string> cards;
    if (DIR* d = opendir("/mnt/media_rw")) {
        while (dirent* e = readdir(d)) {
            if (e->d_name[0] == '.') continue;
            const std::string p = std::string("/mnt/media_rw/") + e->d_name;
            if (isDir(p)) cards.push_back(p);
        }
        closedir(d);
    }
    std::sort(cards.begin(), cards.end());
    for (const std::string& c : cards)
        if (isDir(c + "/ROMs")) out.push_back({"ROMs on the SD card", c + "/ROMs"});
    if (isDir(internal)) out.push_back({"Internal storage", internal});
    for (const std::string& c : cards) out.push_back({"SD card", c});
    return out;
}

// a storage root as its place's name, in English ("Internal storage", not the "0" its folder
// is called); "" for any other folder
std::string storageRootLabel(const std::string& dir) {
    for (const Place& p : storagePlaces())
        if (p.path == dir && strncmp(p.label, "ROMs", 4) != 0) return p.label;
    return std::string();
}

bool isPlace(const std::string& dir) {
    for (const Place& p : storagePlaces())
        if (p.path == dir) return true;
    return false;
}

}  // namespace

// (for the install of a game that comes as a .cia, which runs before the menu exists: main.cpp)
std::string contentErrorText(int error) { return errorText(error); }

bool Overlay::contentAvailable() const {
    return mA.contentInspect && mA.contentInstall && mA.contentProgress && mA.contentList && mA.contentRemove;
}

// "Update 1.1.0 for this game, 85 MB", "DLC for another game (title 0004008C000EDF00), 12 MB"
std::string Overlay::contentWhat(const ContentInfo& info) const {
    const uint64_t game = mA.gameTitleId ? mA.gameTitleId() : 0;
    const std::string size = sizeText(info.size);
    std::string what;
    if (info.kind == AZN_CONTENT_UPDATE) what = F("Update %s", versionText(info.version).c_str());
    else if (info.kind == AZN_CONTENT_DLC) what = T("DLC");
    else if (info.kind == AZN_CONTENT_GAME) what = T("A game");
    else if (info.kind == AZN_CONTENT_SYSTEM_DATA) {
        // (not a game's: a font or other data of the console itself, used once games restart)
        what = F("%s (title %s), %s", T("System data such as a font"), titleText(info.titleId).c_str(), size.c_str());
        if (info.members > 1) what = F("%s, and %d more in the file", what.c_str(), info.members - 1);
        return what;
    }
    else what = T("Another kind of title");
    if (sameGame(info.titleId, game)) what = F("%s for this game, %s", what.c_str(), size.c_str());
    else what = F("%s for another game (title %s), %s", what.c_str(), titleText(info.titleId).c_str(), size.c_str());
    if (info.members > 1) what = F("%s, and %d more in the file", what.c_str(), info.members - 1);
    return what;
}

// what the top page's row says: the update's version, the DLC, the files waiting
std::string Overlay::contentSummary() const {
    if (!mContentFound.empty())
        return MenuLang::Count((int)mContentFound.size(), "%d file found", "%d files found");
    std::string text;
    for (const ContentEntry& e : mContent) {
        if (e.kind == AZN_CONTENT_UPDATE) text = versionText(e.version) + (text.empty() ? "" : " + " + text);
        else if (e.kind == AZN_CONTENT_DLC && text.find(T("DLC")) == std::string::npos)
            text += (text.empty() ? "" : " + ") + std::string(T("DLC"));
    }
    return text;
}

void Overlay::readContent() {
    mContent = contentAvailable() ? mA.contentList() : std::vector<ContentEntry>();
}

// The search of the game's folder, on its own thread: started when the menu opens (once per
// opening, never two at a time), its result taken by a later frame.
void Overlay::startContentScan() {
    if (!contentAvailable() || !mA.romPath || !mA.gameTitleId) return;
    const std::string rom = mA.romPath();
    const uint64_t game = mA.gameTitleId();
    if (rom.empty() || !game) return;
    {
        std::lock_guard<std::mutex> lk(mContentScanMu);
        if (mContentScanRunning) return;
        mContentScanRunning = true;
        mContentScanReady = false;
    }
    if (mContentScan.joinable()) mContentScan.join();
    mContentScanned = false;
    const auto inspect = mA.contentInspect;
    mContentScan = std::thread([this, rom, game, inspect] {
        std::vector<ContentFile> found;
        const std::string dir = dirName(rom);
        int read = 0;
        for (const std::string& folder : {dir, dir + "/updates", dir + "/dlc"}) {
            DIR* d = opendir(folder.c_str());
            if (!d) continue;
            std::vector<std::string> names;
            while (dirent* e = readdir(d)) {
                if (e->d_name[0] != '.' && installableName(e->d_name)) names.push_back(e->d_name);
            }
            closedir(d);
            std::sort(names.begin(), names.end(), nameBefore);
            for (const std::string& n : names) {
                if (read++ >= kScanMost) break;
                ContentFile f;
                f.path = folder + "/" + n;
                f.error = inspect(f.path, &f.info);
                const bool wanted = f.info.kind == AZN_CONTENT_UPDATE || f.info.kind == AZN_CONTENT_DLC;
                if (f.error == AZN_CONTENT_OK && wanted && sameGame(f.info.titleId, game)) found.push_back(f);
            }
        }
        std::lock_guard<std::mutex> lk(mContentScanMu);
        mContentScanResult = std::move(found);
        mContentScanReady = true;
        mContentScanRunning = false;
        wake();
    });
}

// a frame's look at the search: its files, less what is installed already, become rows
void Overlay::takeContentScan() {
    std::vector<ContentFile> found;
    {
        std::lock_guard<std::mutex> lk(mContentScanMu);
        if (!mContentScanReady) return;
        mContentScanReady = false;
        found = mContentScanResult;
    }
    mContentScanned = true;
    mContentFound.clear();
    for (const ContentFile& f : found) {
        bool have = false;
        for (const ContentEntry& e : mContent) {
            // an update at this version or a later one; DLC of this version
            if (e.titleId != f.info.titleId) continue;
            have = f.info.kind == AZN_CONTENT_UPDATE ? e.version >= f.info.version : e.version == f.info.version;
            if (have) break;
        }
        if (!have) mContentFound.push_back(f);
    }
    ALOGI("menu: %zu installable file(s) for this game found next to it, %zu not installed", found.size(),
          mContentFound.size());
    mRebuildContent = true;
}

void Overlay::buildContentPages() {
    // ---- Updates and DLC ----
    {
        Page& pg = mPages[kPageContent];
        pg = Page();
        pg.title = "Updates and DLC";
        if (!contentAvailable()) return;
        const uint64_t game = mA.gameTitleId ? mA.gameTitleId() : 0;
        if (!mContentLast.empty()) {
            Row r;
            r.label = "Last result";
            r.kind = ROW_INFO;
            r.text = mContentLast;
            r.valueShare = 0.66f;
            r.hint = mContentLast;
            pg.rows.push_back(r);
        }
        // what the game has
        bool any = false;
        for (const ContentEntry& e : mContent) {
            any = true;
            Row r;
            r.label = e.kind == AZN_CONTENT_UPDATE ? "Update" : "DLC";
            const std::string size = sizeText(e.size);
            if (e.kind == AZN_CONTENT_UPDATE) r.text = F("%s, %s", versionText(e.version).c_str(), size.c_str());
            else r.text = F("%s, %s", MenuLang::Count((int)e.contents, "%d file", "%d files").c_str(), size.c_str());
            r.valueShare = 0.62f;
            if (e.fromBundle) {
                r.kind = ROW_INFO;
                r.dim = true;
                r.text = F("%s, in the bundle", r.text.c_str());
                r.hint = F("Title %s. It comes with the bundle this game was started from: it applies without "
                           "an install and cannot be removed here.", titleText(e.titleId).c_str());
            } else {
                r.hint = F("Title %s, installed on the emulated SD card. A removes it.", titleText(e.titleId).c_str());
                r.activate = [this, e] { askRemove(e); };
            }
            pg.rows.push_back(r);
        }
        if (!any) {
            Row r;
            r.label = game ? "No update or DLC installed" : "The game's title is not known";
            r.kind = ROW_INFO;
            r.dim = true;
            r.hint = T("Updates and DLC are installed from .cia files, into the emulated SD card");
            pg.rows.push_back(r);
        }
        // the files found next to the game
        if (!mContentFound.empty()) {
            Row r;
            r.label = "Found for this game";
            r.kind = ROW_INFO;
            r.text = MenuLang::Count((int)mContentFound.size(), "%d file", "%d files");
            r.hint = T("Files in the game's folder, or in a folder named updates or dlc inside it");
            pg.rows.push_back(r);
            for (const ContentFile& f : mContentFound) {
                Row fr;
                fr.label = baseName(f.path);
                fr.raw = true;
                fr.text = f.info.kind == AZN_CONTENT_UPDATE ? F("Update %s", versionText(f.info.version).c_str())
                                                            : std::string(T("DLC"));
                fr.valueShare = 0.42f;
                fr.hint = F("%s. A installs it.", f.path.c_str());
                const std::string path = f.path;
                fr.activate = [this, path] { askInstall(path); };
                pg.rows.push_back(fr);
            }
        }
        {
            Row r;
            r.label = "Install from a file";
            r.hint = T("Pick a .cia file from storage: an update or DLC, for this game or another");
            r.activate = [this] { pickerOpen(); };
            pg.rows.push_back(r);
        }
        if (mRestartPending) {
            Row r;
            r.label = "Applies after a restart";
            r.kind = ROW_INFO;
            r.dim = true;
            r.hint = T("An update or DLC is read when the game starts: restart it to use what was installed or removed");
            pg.rows.push_back(r);
        }
        restartRows(pg);
    }
    // ---- the file picker ----
    {
        Page& pg = mPages[kPageContentFiles];
        pg = Page();
        buildPickerRows(pg);
    }
    // ---- the install under way ----
    {
        Page& pg = mPages[kPageContentWork];
        pg = Page();
        pg.title = "Installing";
        if (mWork.active) buildWorkRows(pg);
    }
}

// ---- the file picker ----

void Overlay::pickerRead() {
    mPickItems.clear();
    mPickUnreadable = false;
    if (mPickDir.empty()) return;
    DIR* d = opendir(mPickDir.c_str());
    if (!d) {
        mPickUnreadable = true;
        return;
    }
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        if (mPickItems.size() >= kPickMost) break;
        PickItem it;
        it.name = e->d_name;
        struct stat st{};
        if (stat((mPickDir + "/" + it.name).c_str(), &st) != 0) continue;
        it.dir = S_ISDIR(st.st_mode);
        if (!it.dir && (!S_ISREG(st.st_mode) || !installableName(it.name))) continue;
        it.size = it.dir ? 0 : (uint64_t)st.st_size;
        mPickItems.push_back(it);
    }
    closedir(d);
    std::sort(mPickItems.begin(), mPickItems.end(), [](const PickItem& a, const PickItem& b) {
        if (a.dir != b.dir) return a.dir;
        return nameBefore(a.name, b.name);
    });
}

void Overlay::buildPickerRows(Page& pg) {
    if (mPickDir.empty()) {
        // the places
        pg.title = "Places";
        const std::string rom = mA.romPath ? mA.romPath() : std::string();
        if (!rom.empty()) {
            Row r;
            r.label = "This game's folder";
            r.kind = ROW_PAGE;
            r.hint = dirName(rom);
            const std::string dir = dirName(rom);
            r.activate = [this, dir] { pickerGo(dir, +1); };
            pg.rows.push_back(r);
        }
        for (const Place& p : storagePlaces()) {
            Row r;
            r.label = p.label;
            r.kind = ROW_PAGE;
            r.hint = p.path;
            const std::string dir = p.path;
            r.activate = [this, dir] { pickerGo(dir, +1); };
            pg.rows.push_back(r);
        }
        return;
    }
    const std::string rootLabel = storageRootLabel(mPickDir);
    pg.title = !rootLabel.empty() ? rootLabel : mPickDir == "/" ? mPickDir : baseName(mPickDir);
    pg.rawTitle = rootLabel.empty();
    {
        Row r;
        r.label = "Places";
        r.hint = T("The game's folder, the ROMs folders and the storage roots");
        r.activate = [this] { pickerGo(std::string(), -1); };
        pg.rows.push_back(r);
    }
    const std::string parent = dirName(mPickDir);
    // (the roots of the storage are as high as the picker climbs)
    const bool atRoot = parent.empty() || mPickDir == "/" || !rootLabel.empty();
    if (!atRoot) {
        Row r;
        r.label = "Up one folder";
        const std::string parentLabel = storageRootLabel(parent);
        r.text = !parentLabel.empty() ? std::string(T(parentLabel)) : baseName(parent);
        r.valueShare = 0.5f;
        r.hint = parent;
        const std::string here = baseName(mPickDir);
        r.activate = [this, parent, here] { pickerGo(parent, -1, here); };
        pg.rows.push_back(r);
    }
    if (mPickUnreadable) {
        Row r;
        r.label = "This folder cannot be read";
        r.kind = ROW_INFO;
        r.dim = true;
        r.hint = mPickDir;
        pg.rows.push_back(r);
        return;
    }
    bool files = false;
    for (const PickItem& it : mPickItems) {
        Row r;
        r.label = it.name;
        r.raw = true;
        const std::string path = mPickDir == "/" ? "/" + it.name : mPickDir + "/" + it.name;
        r.hint = path;
        if (it.dir) {
            r.kind = ROW_PAGE;
            r.activate = [this, path] { pickerGo(path, +1); };
        } else {
            files = true;
            r.text = sizeText(it.size);
            r.valueShare = 0.3f;
            r.activate = [this, path] { askInstall(path); };
        }
        pg.rows.push_back(r);
    }
    if (!files) {
        Row r;
        r.label = "No installable files here";
        r.kind = ROW_INFO;
        r.dim = true;
        r.hint = T("The picker shows folders and .cia, .zcia and .bcia files");
        pg.rows.push_back(r);
    }
}

// The picker opens in the game's folder (the places when the game's file is not known).
void Overlay::pickerOpen() {
    const std::string rom = mA.romPath ? mA.romPath() : std::string();
    mPickDir = rom.empty() ? std::string() : dirName(rom);
    if (!mPickDir.empty() && !isDir(mPickDir)) mPickDir.clear();
    mPickStart = mPickDir;
    pickerRead();
    Page& pg = mPages[kPageContentFiles];
    pg = Page();
    buildPickerRows(pg);
    mViews[kPageContentFiles] = View();
    // (the first folder or file has the focus, not the rows that lead away)
    for (size_t i = 0; i < pg.rows.size(); i++)
        if (pg.rows[i].raw) {
            mViews[kPageContentFiles].focus = (int)i;
            break;
        }
    enter(kPageContentFiles);
}

// A row asks for another folder: shown by the frame once the press is over (the row is part of
// the page that is made again).
void Overlay::pickerGo(const std::string& dir, int slide, const std::string& focusName) {
    mPickGo = true;
    mPickGoDir = dir;
    mPickGoSlide = slide;
    mPickGoFocus = focusName;
}

// Another folder on the picker's page: it slides in as a page does (from the right when the
// folder is deeper, from the left when it is the parent), the focus on focusName when a row of
// that name is there (the folder just left).
void Overlay::pickerShow(const std::string& dir, int slide, const std::string& focusName) {
    if (mStack.empty() || mStack.back() != kPageContentFiles) return;
    mLeftPageId = kPageContentFiles;
    mLeftPage = mPages[kPageContentFiles];
    mLeftView = mViews[kPageContentFiles];
    mLeftTitle = pageTitle(kPageContentFiles);
    mPickDir = dir;
    pickerRead();
    Page& pg = mPages[kPageContentFiles];
    pg = Page();
    buildPickerRows(pg);
    View& v = mViews[kPageContentFiles];
    v = View();
    for (size_t i = 0; i < pg.rows.size(); i++) {
        const bool wanted = focusName.empty() ? pg.rows[i].raw : pg.rows[i].raw && pg.rows[i].label == focusName;
        if (wanted) {
            v.focus = (int)i;
            break;
        }
    }
    keepInView(kPageContentFiles);
    mLeftTickerT = mTickerT;
    mTickerT = 0;
    mChanging = true;
    mChangeDir = slide;
    mChangeT = 0;
    mNudgeRow = -1;
    ALOGI("menu: picker shows %s (%zu entries)", mPickDir.empty() ? "the places" : mPickDir.c_str(), mPickItems.size());
}

// B on the picker: up a folder, as far as the folder it opened in or the place the folder
// belongs to; false once there, and on the list of places (the page is left).
bool Overlay::pickerBack() {
    if (mPickDir.empty() || mPickDir == mPickStart || mPickDir == "/" || isPlace(mPickDir)) return false;
    pickerShow(dirName(mPickDir), -1, baseName(mPickDir));
    return true;
}

// ---- installing ----

// A on a file: what it is, then the question. A file that cannot be installed says why.
void Overlay::askInstall(const std::string& path) {
    if (!contentAvailable()) return;
    ContentInfo info;
    const int error = mA.contentInspect(path, &info);
    const std::string name = baseName(path);
    if (error != AZN_CONTENT_OK) {
        mContentLast = F("%s: %s", name.c_str(), errorText(error).c_str());
        ALOGI("menu: %s is not installable (%d)", path.c_str(), error);
        toast(errorText(error));
        mRebuildContent = true;
        return;
    }
    // (a system data archive, a font for one, goes into the console's internal storage)
    if (info.kind != AZN_CONTENT_UPDATE && info.kind != AZN_CONTENT_DLC && info.kind != AZN_CONTENT_SYSTEM_DATA) {
        mContentLast = F("%s: %s", name.c_str(), T("Not an update or DLC"));
        ALOGI("menu: %s holds title %016llX, neither an update nor DLC", path.c_str(), (unsigned long long)info.titleId);
        toast("Not an update or DLC");
        mRebuildContent = true;
        return;
    }
    const std::string what = contentWhat(info);
    openConfirm("Install this file?", false, "Yes, install it", F("%s: %s", name.c_str(), what.c_str()),
                [this, path, info, name] {
                    mWork = ContentWork();
                    mWork.path = path;
                    mWork.name = name;
                    mWork.info = info;
                    mContentStart = path;
                });
}

// The confirmed install: the core's thread is started and its page takes over.
void Overlay::beginContentWork() {
    const std::string path = mContentStart;
    mContentStart.clear();
    const int started = mA.contentInstall(path);
    if (started != AZN_CONTENT_OK) {
        toast(errorText(started));
        return;
    }
    ALOGI("menu: installing %s", path.c_str());
    mWork.active = true;
    mWork.seconds = 0;
    mWork.shownStep = mWork.shownPct = mWork.shownSecs = -1;
    Page& pg = mPages[kPageContentWork];
    pg = Page();
    pg.title = "Installing";
    buildWorkRows(pg);
    mViews[kPageContentWork] = View();
    enter(kPageContentWork);
}

void Overlay::buildWorkRows(Page& pg) {
    const std::string wait = T("The game stays paused until this is done. Do not turn the console off.");
    Row r;
    r.label = "Checking the file";
    r.kind = ROW_INFO;
    r.text = "0%";
    r.percent = true;
    r.hint = wait;
    pg.rows.push_back(r);
    r = Row();
    r.label = "Time";
    r.kind = ROW_INFO;
    r.text = "0:00";
    r.hint = wait;
    pg.rows.push_back(r);
    r = Row();
    r.label = mWork.name;
    r.raw = true;
    r.kind = ROW_INFO;
    r.dim = true;
    r.hint = F("%s: %s", mWork.name.c_str(), contentWhat(mWork.info).c_str());
    pg.rows.push_back(r);
}

// A frame of the install's page: the keys do nothing but say so, the rows follow the core's
// thread, and its end brings the result.
void Overlay::contentWorkFrame(float dt, uint32_t pressed) {
    mWork.seconds += dt;
    if (pressed & (kKeyA | kKeyB)) toast("Wait for the install to finish");
    ContentProgress p;
    mA.contentProgress(&p);
    std::vector<Row>& rows = mPages[kPageContentWork].rows;
    if (rows.size() >= 2 && p.step != AZN_CONTENT_DONE) {
        const int pct = p.total ? (int)std::min<uint64_t>(100, p.done * 100 / p.total) : 0;
        const int secs = (int)mWork.seconds;
        if (p.step != mWork.shownStep) {
            mWork.shownStep = p.step;
            rows[0].label = p.step == AZN_CONTENT_INSTALLING ? "Installing"
                            : p.step == AZN_CONTENT_FINISHING ? "Finishing" : "Checking the file";
        }
        if (pct != mWork.shownPct || p.step == AZN_CONTENT_FINISHING) {
            mWork.shownPct = pct;
            rows[0].text = p.step == AZN_CONTENT_FINISHING ? std::string("100%") : std::to_string(pct) + "%";
        }
        if (secs != mWork.shownSecs) {
            mWork.shownSecs = secs;
            char t[16];
            snprintf(t, sizeof(t), "%d:%02d", secs / 60, secs % 60);
            rows[1].text = t;
        }
        return;
    }
    if (p.step != AZN_CONTENT_DONE) return;
    // ended: the result, the lists read again, and back to the page the install was asked from
    mWork.active = false;
    ContentInfo done = mWork.info;
    if (p.titleId) {
        done.titleId = p.titleId;
        done.version = p.version;
        done.kind = p.kind;
    }
    const uint64_t game = mA.gameTitleId ? mA.gameTitleId() : 0;
    if (p.error == AZN_CONTENT_OK) {
        mContentLast = F("Installed %s", contentWhat(done).c_str());
        if (sameGame(done.titleId, game)) {
            mRestartPending = true;
            toast("Installed; restart the game to use it");
        } else {
            toast(F("Installed for another game (title %s)", titleText(done.titleId).c_str()));
        }
    } else {
        mContentLast = F("%s: %s", mWork.name.c_str(), errorText(p.error).c_str());
        toast(F("Not installed: %s", errorText(p.error).c_str()));
    }
    ALOGI("menu: install of %s ended with %d after %.1f s", mWork.path.c_str(), p.error, mWork.seconds);
    readContent();
    // (a file just installed is no longer one to offer)
    mContentFound.erase(std::remove_if(mContentFound.begin(), mContentFound.end(),
                                       [&](const ContentFile& f) { return p.error == AZN_CONTENT_OK && f.path == mWork.path; }),
                        mContentFound.end());
    if (!mStack.empty() && mStack.back() == kPageContentWork) back();
    // (the result is the first row of the page: the focus goes to it)
    mViews[kPageContent].focus = 0;
    mViews[kPageContent].scrollTarget = 0;
    mRebuildContent = true;
}

// A on an installed title: the question, then the removal (a rename takes the title out at
// once; freeing its files follows on this thread, the menu's).
void Overlay::askRemove(const ContentEntry& e) {
    const bool update = e.kind == AZN_CONTENT_UPDATE;
    const std::string what = update ? F("Update %s, %s", versionText(e.version).c_str(), sizeText(e.size).c_str())
                                    : F("DLC, %s", sizeText(e.size).c_str());
    openConfirm(update ? "Remove this update?" : "Remove this DLC?", false, "Yes, remove it",
                F("%s. The game's save data is kept. The file it was installed from is not touched.", what.c_str()),
                [this, e, update] {
                    const int r = mA.contentRemove(e.titleId);
                    ALOGI("menu: removal of title %016llX ended with %d", (unsigned long long)e.titleId, r);
                    if (r == AZN_CONTENT_OK) {
                        mContentLast = update ? F("Removed update %s", versionText(e.version).c_str())
                                              : std::string(T("Removed the DLC"));
                        mRestartPending = true;
                        toast("Removed; restart the game to apply");
                    } else {
                        mContentLast = F("Not removed: %s", errorText(r).c_str());
                        toast(F("Not removed: %s", errorText(r).c_str()));
                    }
                    readContent();
                    // (the files next to the game may be offered again: looked for anew)
                    startContentScan();
                });
}

}  // namespace azahar_nano
