// azahar-nano settings lookup with an optional per-game override file.
//
// The frontend's settings are persist.gammaos.azahar_nano.* properties and the
// core's config.ini keys ([Section] key = value). A game may have an override file
// (<user folder>/overrides/<rom base>.cfg, or, when no file of that name exists, the file in
// that folder whose "# title" line names the game's title id): one "key=value" line per setting, a
// property by its short key (lcd_top=4) and a config.ini key as Section/key
// (Renderer/resolution_factor=2). While an override is loaded, that file is the
// source of truth for every key it holds: reads of those keys come from the file,
// never from the global properties or config.ini, and writes of any azahar_nano
// property or any config.ini key go to the file. The global properties and
// config.ini are never modified while an override is active, so a crash or a
// sudden power loss can never leave the globals holding one game's values. The
// config.ini part reaches the core through azn_set_config_overrides (the core lays
// it over config.ini whenever it loads its settings).
//
// Same design as drastic-nano's DrasticSettings.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace azahar_nano {
namespace settings {

constexpr const char* kPrefix = "persist.gammaos.azahar_nano.";

// Property-API replacements. Same contract as property_get / property_get_bool /
// property_get_int32 / property_set from libcutils; an empty override value reads
// as "unset" (the default), exactly like an empty property. Keys outside the
// prefix pass straight through.
int  get(const char* key, char* out, const char* def);
bool getBool(const char* key, bool def);
int  getInt(const char* key, int def);
void set(const char* key, const char* val);

// config.ini keys. configLookup is true when the override holds a value for the
// key (then *out is it); setConfig is true when the override took the write (the
// caller does not touch config.ini then). A key load() would not accept back is
// refused (logged, nothing stored) but still reported as taken.
bool configLookup(const char* section, const char* key, std::string* out);
bool setConfig(const char* section, const char* key, const char* value);
// "Section/key=value" lines of every config key the override holds, for the core
// (empty when no override is active).
std::string overridesText();

// Override file lifecycle (see DrasticSettings.h): setOverridePath names this
// session's file; load() activates it when it exists; create() snapshots the
// current global value of every listed key into a new file and activates it;
// remove() deletes the file and deactivates it. Writes are coalesced on a worker
// thread; flush() completes a pending write (session exit).
// create() takes the config keys through readConfig, which must read config.ini
// itself (never the override) and give the value the game runs with: the core's
// default where config.ini leaves the key empty, because an empty line means "not
// set" and the game would follow later global changes of that key.
void setOverridePath(const std::string& path);
// The game's title id (0 when it is not known). An override file names its game in a comment
// line ("# title 00040000000CCE00"), written whenever the file is, and added to a file made
// before the line existed the first time that file is loaded with the title known.
void setTitle(uint64_t titleId);
// Frame skip's default for the running game, the value an unset setting runs with: "1" for
// the titles that need it to hold their speed (Luigi's Mansion and Luigi's Mansion: Dark Moon,
// every region), whatever the console's own default; else the console's
// (ro.gammaos.azahar_nano.default.frameskip, set by a vendor image); else "" (the core's own:
// on). With a per-game override open, the global setting comes before the console's default:
// it is what an unset row of the override runs with. A value chosen for this game is never
// replaced by it; the global setting is, for the titles that need the frame skip (a global Off
// left Luigi's Mansion at 70 percent speed while its row read "Default (Auto)").
std::string frameSkipDefault();
// The titles GammaOS pins a setup for (the Luigi's Mansion games: native resolution, Dynamic
// Resolution off, frame skip on, the setup they hold their speed with on every console).
bool isPinnedTitle(uint64_t title);
// The Async GPU mode a title starts with while its row is unset, "" for the core's default.
// Monster Hunter XX: its hunter flickered dark with the interrupts raised at submit (mode 3),
// and is steady with all GPU work on the thread and the interrupts in their place (mode 2).
// Luigi's Mansion (the 2018 remake, every region): off. With the GPU work on its own thread, what
// the game finds in memory at the end of its boot depends on how far that thread got in host time;
// when the game's code runs fast (native CPU, or the JIT warm-up's precompiled blocks) it takes
// another path, lays its GPU buffers out at address 0, writes through a null pointer 2356 times and
// the screen stays black. With the GPU work on the emulation thread it plays, native CPU or not
// (RG52 Mini, 18.12.2026).
const char* asyncGpuTitleDefault(uint64_t title);
// asyncGpuTitleDefault for the running game (setTitle): what the menu's Async GPU row names as
// its default.
std::string asyncGpuDefault();
// Native CPU (NCE) for a title while its row is unset: the console's default
// (ro.gammaos.azahar_nano.default.nce, set by a device's image), else "" (the core's own: on).
std::string nceTitleDefault(uint64_t title);
// nceTitleDefault for the running game (setTitle): what the menu's Native CPU row names as its
// default.
std::string nceDefault();
std::vector<uint64_t> pinnedTitles();
// What this game launches with: its own value when one is set, else frameSkipDefault for the
// titles that need it, else the global setting, else the console's default.
std::string frameSkipResolved();
// The override in dir that names this title, "" when there is none: how a game started from
// another file name (repacked as a bundle, compressed, renamed) finds the settings it had.
std::string findForTitle(const std::string& dir, uint64_t titleId);
std::string overridePath();
bool overrideActive();
bool overrideUnreadable();
std::string overrideError();
bool load();
bool create(const std::vector<std::string>& propKeys,
            const std::vector<std::pair<std::string, std::string>>& configKeys,
            const std::function<std::string(const char*, const char*)>& readConfig);
bool remove();
void flush();

}  // namespace settings
}  // namespace azahar_nano
