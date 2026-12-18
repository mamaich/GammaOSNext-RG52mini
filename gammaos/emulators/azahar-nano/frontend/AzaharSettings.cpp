#define LOG_TAG "azahar-nano"

#include "AzaharSettings.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <map>
#include <mutex>
#include <strings.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

#include <cutils/properties.h>
#include <log/log.h>

namespace azahar_nano {
namespace settings {

namespace {

std::mutex gMu;                                   // guards everything below
std::mutex gFileMu;                               // serialises writeFile (writer thread vs flush)
std::string gPath;                                // this session's override file
bool gActive = false;                             // the file is the source of truth
bool gUnreadable = false;                         // the file exists but could not be read
std::string gError;                               // why (for the menu)
std::map<std::string, std::string> gValues;       // short key or Section/key -> value
bool gDirty = false;                              // a save is pending
bool gWriterStarted = false;
std::condition_variable gCv;
uint64_t gTitle = 0;                              // the game's title id (setTitle), 0 = unknown

// "# title 00040000000CCE00": the comment line of an override file that names its game. The
// title id it holds, 0 when the line is not one.
uint64_t titleOfLine(const char* line) {
    static const char kMark[] = "# title ";
    if (strncmp(line, kMark, sizeof(kMark) - 1) != 0) return 0;
    char* end = nullptr;
    const unsigned long long id = strtoull(line + sizeof(kMark) - 1, &end, 16);
    return end == line + sizeof(kMark) - 1 + 16 ? (uint64_t)id : 0;
}

// The title an override file names (its "# title" line), 0 when it has none or cannot be read.
uint64_t titleOfFile(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return 0;
    uint64_t id = 0;
    char line[256];
    // (the line is among the comments at the top; the settings follow them)
    for (int n = 0; n < 8 && !id && fgets(line, sizeof(line), f); n++) id = titleOfLine(line);
    fclose(f);
    return id;
}

constexpr size_t kPrefixLen = 28;   // strlen("persist.gammaos.azahar_nano.")
static_assert(sizeof("persist.gammaos.azahar_nano.") - 1 == kPrefixLen, "prefix length");

bool hasPrefix(const char* key) {
    return key && strncmp(key, kPrefix, kPrefixLen) == 0 && key[kPrefixLen] != '\0';
}

std::string configKey(const char* section, const char* key) {
    return std::string(section ? section : "") + "/" + (key ? key : "");
}

bool mkdirs(const std::string& path) {
    std::string cur;
    for (size_t i = 1; i <= path.size(); i++) {
        if (i == path.size() || path[i] == '/') {
            cur = path.substr(0, i);
            if (mkdir(cur.c_str(), 0775) != 0 && errno != EEXIST) return false;
        }
    }
    return true;
}

// Write the table to the file atomically (temp + rename). Caller holds no lock;
// the snapshot was taken under gMu. title: the game's title id for the "# title" line, 0 for
// none.
bool writeFile(const std::string& path, const std::map<std::string, std::string>& values, uint64_t title) {
    std::lock_guard<std::mutex> fl(gFileMu);
    const size_t slash = path.find_last_of('/');
    if (slash != std::string::npos) mkdirs(path.substr(0, slash));
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f) {
        ALOGE("azahar_settings: cannot write %s: %s", tmp.c_str(), strerror(errno));
        return false;
    }
    fputs("# azahar-nano per-game settings override. This file is the source of truth\n"
          "# for this game while it exists; the global settings are not read.\n"
          "# Section/key lines are config.ini keys, the others are frontend settings.\n", f);
    // The game this file belongs to: a ROM of the same title under another file name (the game
    // repacked as a bundle or compressed) finds its override by this line (findForTitle).
    if (title) fprintf(f, "# title %016llX\n", (unsigned long long)title);
    for (const auto& kv : values) {
        fputs(kv.first.c_str(), f);
        fputc('=', f);
        fputs(kv.second.c_str(), f);
        fputc('\n', f);
    }
    const bool ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    fclose(f);
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        ALOGE("azahar_settings: cannot commit %s: %s", path.c_str(), strerror(errno));
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

void writerMain() {
    for (;;) {
        std::string path;
        std::map<std::string, std::string> snapshot;
        uint64_t title = 0;
        {
            std::unique_lock<std::mutex> lk(gMu);
            gCv.wait(lk, [] { return gDirty; });
            gDirty = false;
            if (!gActive) continue;
            path = gPath;
            snapshot = gValues;
            title = gTitle;
        }
        writeFile(path, snapshot, title);
    }
}

// Caller holds gMu.
void scheduleSave() {
    gDirty = true;
    if (!gWriterStarted) {
        gWriterStarted = true;
        std::thread(writerMain).detach();
    }
    gCv.notify_one();
}

// Caller holds gMu. True when the override holds this short key; *val is its
// value (possibly empty = unset).
bool lookupShort(const std::string& shortKey, std::string* val) {
    if (!gActive) return false;
    auto it = gValues.find(shortKey);
    if (it == gValues.end()) return false;
    *val = it->second;
    return true;
}

// A line's key: a frontend setting's short key ([A-Za-z0-9_.]), or a config.ini key as
// Section/key where the section may hold spaces ("Data Storage") and the key a backslash
// ("LLE\FS"), the way the core names them.
bool keyOk(const std::string& k) {
    if (k.empty() || k.front() == ' ' || k.back() == ' ') return false;
    const size_t slash = k.find('/');
    for (size_t i = 0; i < k.size(); i++) {
        const unsigned char c = (unsigned char)k[i];
        if (isalnum(c) || c == '_' || c == '.') continue;
        if (i == slash) continue;
        if (c == ' ' && slash != std::string::npos && i < slash) continue;
        if (c == '\\' && slash != std::string::npos && i > slash) continue;
        return false;
    }
    return slash == std::string::npos ||
           (slash > 0 && slash + 1 < k.size() && k.find('/', slash + 1) == std::string::npos);
}

}  // namespace

int get(const char* key, char* out, const char* def) {
    std::string v;
    bool hit = false;
    if (hasPrefix(key)) {
        std::lock_guard<std::mutex> lk(gMu);
        hit = lookupShort(key + kPrefixLen, &v);
    }
    if (!hit) return property_get(key, out, def);
    if (v.empty()) {
        // Same contract as property_get on an unset property.
        if (def) {
            strlcpy(out, def, PROPERTY_VALUE_MAX);
            return (int)strlen(out);
        }
        out[0] = '\0';
        return 0;
    }
    strlcpy(out, v.c_str(), PROPERTY_VALUE_MAX);
    return (int)strlen(out);
}

bool getBool(const char* key, bool def) {
    char v[PROPERTY_VALUE_MAX] = {};
    if (get(key, v, nullptr) <= 0) return def;
    if (!strcmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "y") ||
        !strcasecmp(v, "yes") || !strcasecmp(v, "on")) return true;
    if (!strcmp(v, "0") || !strcasecmp(v, "false") || !strcasecmp(v, "n") ||
        !strcasecmp(v, "no") || !strcasecmp(v, "off")) return false;
    return def;
}

int getInt(const char* key, int def) {
    char v[PROPERTY_VALUE_MAX] = {};
    if (get(key, v, nullptr) <= 0) return def;
    char* end = nullptr;
    errno = 0;
    const long n = strtol(v, &end, 10);
    if (end == v || *end != '\0' || errno == ERANGE) return def;
    return (int)n;
}

void set(const char* key, const char* val) {
    const char* v = val ? val : "";
    {
        std::lock_guard<std::mutex> lk(gMu);
        if (gActive && hasPrefix(key)) {
            gValues[key + kPrefixLen] = v;
            scheduleSave();
            return;
        }
    }
    property_set(key, v);
}

bool configLookup(const char* section, const char* key, std::string* out) {
    std::lock_guard<std::mutex> lk(gMu);
    if (!gActive) return false;
    auto it = gValues.find(configKey(section, key));
    if (it == gValues.end() || it->second.empty()) return false;   // empty = unset
    *out = it->second;
    return true;
}

bool setConfig(const char* section, const char* key, const char* value) {
    std::lock_guard<std::mutex> lk(gMu);
    if (!gActive) return false;
    const std::string k = configKey(section, key);
    if (!keyOk(k)) {
        // load() would drop this line at the next launch, so the value would hold for this
        // session only. Refused, and still "taken": a write must never fall through to
        // config.ini while the override is active.
        ALOGE("azahar_settings: %s cannot be kept in an override file, not changed", k.c_str());
        return true;
    }
    gValues[k] = value ? value : "";
    scheduleSave();
    return true;
}

std::string overridesText() {
    std::lock_guard<std::mutex> lk(gMu);
    std::string out;
    if (!gActive) return out;
    for (const auto& kv : gValues) {
        if (kv.first.find('/') == std::string::npos || kv.second.empty()) continue;
        out += kv.first;
        out += '=';
        out += kv.second;
        out += '\n';
    }
    return out;
}

void setOverridePath(const std::string& path) {
    std::lock_guard<std::mutex> lk(gMu);
    gPath = path;
}

void setTitle(uint64_t titleId) {
    std::lock_guard<std::mutex> lk(gMu);
    gTitle = titleId;
}

// Title ids of the retail releases (hShop's listing; the two Japanese ones from 3dsdb).
static const uint64_t kFrameSkipTitles[] = {
    0x0004000000055F00ull,   // Luigi's Mansion: Dark Moon, America
    0x0004000000076500ull,   // Luigi's Mansion 2, Europe
    0x0004000000076400ull,   // Luigi Mansion 2, Japan
    0x00040000000CFF00ull,   // Luigi's Mansion: Dark Moon, Korea
    0x00040000000D0000ull,   // Luigi's Mansion 2, Taiwan
    0x00040000001D1900ull,   // Luigi's Mansion, America
    0x00040000001D1A00ull,   // Luigi's Mansion, Europe
    0x00040000001D1800ull,   // Luigi Mansion, Japan
    0x00040000001D4F00ull,   // Luigi's Mansion, Korea
};

const char* asyncGpuTitleDefault(uint64_t title) {
    static const uint64_t kNoEarlyInterrupts[] = {
        0x0004000000197100ull,   // Monster Hunter XX, Japan
        0x00040000001B8100ull,   // Monster Hunter XX (the title this was measured with)
    };
    for (uint64_t t : kNoEarlyInterrupts)
        if (title == t) return "2";
    static const uint64_t kNoAsyncGpu[] = {
        0x00040000001D1900ull,   // Luigi's Mansion, America
        0x00040000001D1A00ull,   // Luigi's Mansion, Europe (the release this was measured with)
        0x00040000001D1800ull,   // Luigi Mansion, Japan
        0x00040000001D4F00ull,   // Luigi's Mansion, Korea
    };
    for (uint64_t t : kNoAsyncGpu)
        if (title == t) return "0";
    return "";
}

std::string asyncGpuDefault() {
    uint64_t title;
    {
        std::lock_guard<std::mutex> lk(gMu);
        title = gTitle;
    }
    return asyncGpuTitleDefault(title);
}

std::string nceTitleDefault(uint64_t) {
    char v[PROPERTY_VALUE_MAX] = {};
    property_get("ro.gammaos.azahar_nano.default.nce", v, "");
    return v;
}

std::string nceDefault() {
    uint64_t title;
    {
        std::lock_guard<std::mutex> lk(gMu);
        title = gTitle;
    }
    return nceTitleDefault(title);
}

bool isPinnedTitle(uint64_t title) {
    for (uint64_t t : kFrameSkipTitles)
        if (title == t) return true;
    return false;
}

std::vector<uint64_t> pinnedTitles() {
    return std::vector<uint64_t>(std::begin(kFrameSkipTitles), std::end(kFrameSkipTitles));
}

std::string frameSkipDefault() {
    uint64_t title;
    {
        std::lock_guard<std::mutex> lk(gMu);
        title = gTitle;
    }
    for (uint64_t t : kFrameSkipTitles)
        if (title == t) return "1";
    char v[PROPERTY_VALUE_MAX] = {};
    // With an override open, an unset row follows the global setting first.
    if (overrideActive()) {
        property_get("persist.gammaos.azahar_nano.frameskip", v, "");
        if (v[0]) return v;
    }
    property_get("ro.gammaos.azahar_nano.default.frameskip", v, "");
    return v;
}

std::string frameSkipResolved() {
    std::string own;
    bool hit;
    {
        std::lock_guard<std::mutex> lk(gMu);
        hit = lookupShort("frameskip", &own);
    }
    if (hit && !own.empty()) return own;
    const std::string def = frameSkipDefault();
    if (def == "1" || overrideActive()) return def;
    // no override: the global setting, unless this title needs the frame skip
    char v[PROPERTY_VALUE_MAX] = {};
    property_get("persist.gammaos.azahar_nano.frameskip", v, "");
    return v[0] ? std::string(v) : def;
}

std::string findForTitle(const std::string& dir, uint64_t titleId) {
    if (!titleId) return std::string();
    std::vector<std::string> names;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            const std::string n = e->d_name;
            if (n.size() > 4 && n.compare(n.size() - 4, 4, ".cfg") == 0) names.push_back(n);
        }
        closedir(d);
    }
    std::sort(names.begin(), names.end());
    for (const std::string& n : names)
        if (titleOfFile(dir + "/" + n) == titleId) return dir + "/" + n;
    return std::string();
}

std::string overridePath() {
    std::lock_guard<std::mutex> lk(gMu);
    return gPath;
}

bool overrideActive() {
    std::lock_guard<std::mutex> lk(gMu);
    return gActive;
}

bool overrideUnreadable() {
    std::lock_guard<std::mutex> lk(gMu);
    return gUnreadable;
}

std::string overrideError() {
    std::lock_guard<std::mutex> lk(gMu);
    return gError;
}

bool load() {
    std::string path;
    {
        std::lock_guard<std::mutex> lk(gMu);
        path = gPath;
        gUnreadable = false;
        gError.clear();
    }
    if (path.empty()) return false;
    struct stat st;
    if (stat(path.c_str(), &st) != 0) {
        if (errno == ENOENT) return false;   // no override for this game
        const std::string err = strerror(errno);
        std::lock_guard<std::mutex> lk(gMu);
        gUnreadable = true;
        gError = err;
        ALOGE("azahar_settings: cannot stat override %s: %s", path.c_str(), err.c_str());
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        std::lock_guard<std::mutex> lk(gMu);
        gUnreadable = true;
        gError = "not a regular file";
        ALOGE("azahar_settings: override %s is not a regular file", path.c_str());
        return false;
    }
    FILE* f = fopen(path.c_str(), "r");
    if (!f) {
        const std::string err = strerror(errno);
        std::lock_guard<std::mutex> lk(gMu);
        gUnreadable = true;
        gError = err;
        ALOGE("azahar_settings: cannot open override %s: %s", path.c_str(), err.c_str());
        return false;
    }
    std::map<std::string, std::string> values;
    size_t badLines = 0;
    uint64_t fileTitle = 0;
    char line[PROPERTY_VALUE_MAX + 256];
    while (fgets(line, sizeof(line), f)) {
        char* s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '#' && !fileTitle) fileTitle = titleOfLine(s);
        if (*s == '#' || *s == '\n' || *s == '\0') continue;
        char* nl = strpbrk(s, "\r\n");
        if (nl) *nl = '\0';
        char* eq = strchr(s, '=');
        if (!eq) { badLines++; continue; }
        *eq = '\0';
        std::string k(s);
        while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
        if (!keyOk(k)) { badLines++; continue; }
        std::string v(eq + 1);
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(0, 1);
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
        if (v.size() >= PROPERTY_VALUE_MAX) v.resize(PROPERTY_VALUE_MAX - 1);
        values[k] = v;
    }
    const bool readErr = ferror(f) != 0;
    const std::string err = readErr ? strerror(errno) : std::string();
    fclose(f);
    if (readErr) {
        std::lock_guard<std::mutex> lk(gMu);
        gUnreadable = true;
        gError = err;
        ALOGE("azahar_settings: error reading override %s: %s", path.c_str(), err.c_str());
        return false;
    }
    if (values.empty()) {
        std::lock_guard<std::mutex> lk(gMu);
        gUnreadable = true;
        gError = badLines ? "file is corrupt" : "file is empty";
        ALOGE("azahar_settings: override %s holds no settings (%zu bad lines)", path.c_str(), badLines);
        return false;
    }
    size_t count;
    {
        std::lock_guard<std::mutex> lk(gMu);
        gValues = std::move(values);
        gActive = true;
        gDirty = false;
        count = gValues.size();
        // A file made before the title line existed gets it now (written with the same
        // settings), so the game is found under another file name from then on.
        if (gTitle && fileTitle != gTitle) scheduleSave();
    }
    if (badLines) ALOGW("azahar_settings: override %s: skipped %zu unreadable lines", path.c_str(), badLines);
    ALOGI("azahar_settings: per-game override %s active (%zu keys)", path.c_str(), count);
    return true;
}

bool create(const std::vector<std::string>& propKeys,
            const std::vector<std::pair<std::string, std::string>>& configKeys,
            const std::function<std::string(const char*, const char*)>& readConfig) {
    std::string path;
    uint64_t title = 0;
    {
        std::lock_guard<std::mutex> lk(gMu);
        path = gPath;
        title = gTitle;
        if (path.empty()) return false;
        gActive = false;   // the reads below must see the globals
    }
    std::map<std::string, std::string> values;
    for (const std::string& k : propKeys) {
        char v[PROPERTY_VALUE_MAX] = {};
        property_get((std::string(kPrefix) + k).c_str(), v, "");
        values[k] = v;
    }
    for (const auto& sk : configKeys) {
        const std::string k = configKey(sk.first.c_str(), sk.second.c_str());
        if (!keyOk(k)) {
            // the same rule as setConfig: never write a line the next load() drops
            ALOGE("azahar_settings: %s cannot be kept in an override file, left out", k.c_str());
            continue;
        }
        values[k] = readConfig ? readConfig(sk.first.c_str(), sk.second.c_str()) : "";
    }
    if (!writeFile(path, values, title)) return false;
    const size_t count = values.size();
    {
        std::lock_guard<std::mutex> lk(gMu);
        gValues = std::move(values);
        gActive = true;
        gUnreadable = false;
        gError.clear();
        gDirty = false;
    }
    ALOGI("azahar_settings: created per-game override %s (%zu keys)", path.c_str(), count);
    return true;
}

bool remove() {
    std::string path;
    {
        std::lock_guard<std::mutex> lk(gMu);
        path = gPath;
        gActive = false;
        gUnreadable = false;
        gError.clear();
        gDirty = false;
        gValues.clear();
    }
    if (path.empty()) return false;
    unlink((path + ".tmp").c_str());
    const bool ok = unlink(path.c_str()) == 0 || errno == ENOENT;
    if (!ok) ALOGE("azahar_settings: cannot delete %s: %s", path.c_str(), strerror(errno));
    else ALOGI("azahar_settings: per-game override %s removed, global settings apply", path.c_str());
    return ok;
}

void flush() {
    std::string path;
    std::map<std::string, std::string> snapshot;
    uint64_t title = 0;
    {
        std::lock_guard<std::mutex> lk(gMu);
        if (!gActive || !gDirty) return;
        gDirty = false;
        path = gPath;
        snapshot = gValues;
        title = gTitle;
    }
    writeFile(path, snapshot, title);
}

}  // namespace settings
}  // namespace azahar_nano
