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

// melonds-nano settings: persist.gammaos.melonds_nano.* properties and the
// per-game override file.
//
// A setting is named by its short key (Key:: below, the property name without
// the prefix). Its value, from lowest to highest priority:
//   1. the built-in default (the table in Settings.cpp, listed in Key::), or the
//      device's own: ro.gammaos.melonds_nano.default.<key>, device data init sets
//      from ro.gammaos.device (melonds-nano.rc; today the Shader of the RG DS and
//      the RG DS Plus, the user's decision of 11-14),
//      the same logic on every device,
//   2. the vendor default: a persist.gammaos.melonds_nano.<key> line in a build.prop
//      (Android loads it as the property's value at boot),
//   3. the saved value: the same property set by the user (Android keeps it in
//      /data and it replaces the build.prop value),
//   4. the per-game override file, overrides/<rom base>.cfg in the user folder,
//      when this game has one.
// An empty property means "unset": the level below applies. A key the override file
// holds with an empty value reads as the built-in default (the file never falls back
// to the global property for a key it holds).
//
// The override file is one "key=value" line per setting, short keys, '#' lines are
// comments; the same format drastic-nano and azahar-nano use. While it is loaded it
// is the source of truth for this game: a key it holds is read from it, and every
// write of a persist.gammaos.melonds_nano key goes to it, never to the property, so
// the global settings are never touched while an override is active (a crash or a
// power cut can never leave another game running on this game's values). Keys the
// file does not hold read through to the properties.
//
// Writes never block the caller: Set() records the value in a shadow that every
// Get() reads first, so a menu row shows its new value at once, and a single worker
// thread writes the property (a round trip to init's property service, 15 ms and
// more) or the file (written whole: temp file, fsync, rename; bursts of changes
// coalesce into one write), in the order the changes were made.
//
// Nothing here is meant for the frame loop: main reads what it needs once at launch,
// the menu reads and writes while the game is paused.
//
// Thread safety: every function may be called from any thread.

#ifndef MELONDS_NANO_SETTINGS_H
#define MELONDS_NANO_SETTINGS_H

#include <stdint.h>

#include <string>
#include <vector>

namespace MelonNano
{
namespace Settings
{

constexpr const char* kPrefix = "persist.gammaos.melonds_nano.";

// Every user-facing setting. The value in brackets is the built-in default; "restart"
// marks a setting that takes effect at the next launch of the game (the menu shows
// "Restart game to apply" for those, see RestartPending()); "live" ones are read again
// by whoever applies them when the menu closes (see Generation()).
namespace Key
{
// Display
constexpr const char* Scale          = "scale";            // 3D resolution, 1..8 (above 4 as far as the memory allows) [4], live
constexpr const char* SwapScreens    = "swap_screens";     // DS top screen on the other panel, 0 | 1 [0], live
// above 1x, polygons joined where a corner of one lies on an edge of another, so no lines of
// background show between ground tiles (VKRenderer3D::FindSeamJoins()); costs a little CPU time
constexpr const char* SeamJoin       = "seam_join";        // 0 | 1 [1], live
// Per-screen scale (drastic-nano's Per-Screen Scale, Top / Bottom Screen Scale rows): each DS
// screen drawn at its own size inside its panel's aspect fit, centred: a percent of the fit
// (the top one in tenths, "93.9", so a larger panel can match the other's physical size;
// the bottom one in steps of 5), or 0: the largest whole multiple of 256x192 that fits
constexpr const char* ScreenFit      = "screen_fit";       // 0 | 1 [0], live
constexpr const char* TopScale       = "top_scale";        // 0 integer | 50.0 .. 100.0 [100], live
constexpr const char* BottomScale    = "bottom_scale";     // 0 integer | 50 .. 100 [100], live
// in-between pictures on panels at a whole multiple of the DS rate (MotionSmooth.h), adds latency
constexpr const char* MotionSmooth   = "motion_smooth";    // 0 | 1 [0], live
constexpr const char* FpsCounter     = "fps_counter";      // 0 off | 1 fps line | 2 full page [0], live
constexpr const char* FfLimit        = "ff_limit";         // fast forward speed, % of full speed 110..300, 0 uncapped [300], live
constexpr const char* MenuAccent     = "menu_accent";      // in-game menu accent colour, index into the pico accents [0], live
constexpr const char* Shader         = "shader";           // LCD screen effect, a drastic-nano name or None ["" = the device's, ScreenFx.h], live
constexpr const char* ShaderAlign    = "shader_align";     // where the effect's lines fall: 0 the DS pixels, 1 the panel's own pixels [0], live (ScreenFxTile.h)
// Sound
constexpr const char* Volume         = "volume";           // 0..100 % [100], live
constexpr const char* AudioLatency   = "audio_latency";    // ms of cushion beyond two bursts, 0..100 [4], restart
constexpr const char* Mic            = "mic";              // the DS microphone hears the device's, 0 | 1 [1], live
constexpr const char* MicLevel       = "mic_level";        // its level: 0 half | 1 unity | 2 double [1], live
constexpr const char* MicGate        = "mic_gate";         // noise gate: 0 off | 1 low | 2 medium | 3 high [0], live
// Controls
constexpr const char* NintendoLayout = "nintendo_layout";  // A/B and X/Y by position (Nintendo layout), 0 | 1 [0], live
constexpr const char* StickDpad      = "stick_dpad";       // the left stick drives the d-pad, 0 | 1 [1], live
constexpr const char* TouchRotation  = "touch_rot";        // digitizer turn, -1 auto | 0 | 90 | 180 | 270 [-1], live
constexpr const char* BackHoldMs     = "back_hold_ms";     // Back held this long exits, ms ["" = the system long_press_timeout]
// the lid closing closes the emulated DS's lid first and the console sleeps only when it
// stays shut (PowerSleep.h), 0 | 1 ["" = on where the console has a lid switch], live
constexpr const char* PhysLidClose   = "phys_lid_close";
constexpr const char* LidSleepMs     = "lid_sleep_ms";     // ... for this long, ms [2500], live (no menu row)
// The button mapping, one key per DS button and per shortcut: map_a .. map_right and
// hk_menu .. hk_overlay (InputMap.h has the list and the values), "" = the default, live
// Performance
constexpr const char* PerformanceMode = "performance_mode"; // max | stock | powersave ["" = the device setting]; see Perf below
// System: the console a game runs on and its files (DsiMode.h), restart
constexpr const char* Console        = "console";          // auto | ds | dsi [auto]: Auto is a DSi for a DSi only title only
constexpr const char* DsBios         = "ds_bios";          // DS mode with the player's BIOS and firmware files, 0 | 1 [0]
// System (the console's firmware user settings and its clock), restart
constexpr const char* FwNickname     = "fw_nick";          // up to 10 characters ["melonDS"]
constexpr const char* FwLanguage     = "fw_language";      // 0 Japanese 1 English 2 French 3 German 4 Italian 5 Spanish [1]
constexpr const char* FwBirthMonth   = "fw_bday_month";    // 1..12 [1]
constexpr const char* FwBirthDay     = "fw_bday_day";      // 1..31 [1]
constexpr const char* FwColor        = "fw_color";         // favourite colour 0..15 [0]
constexpr const char* RtcSystemTime  = "rtc_system_time";  // the DS clock starts at the device's local time, 0 | 1 [1]
// Graphics driver (GpuDriver.h), restart
constexpr const char* GpuDriver      = "gpu_driver";       // "" default for this GPU | system | <package name> [""]
// The autosave (AutoResume.h), on the System page: read at launch, so a change needs no restart
constexpr const char* AutoLoad       = "autoload";         // the game goes on from its autosave at launch, 0 | 1 [1]
// The emulation's timing (melonDS::NDS::SetFastMode), on the System page: accurate is melonDS's
// own; fast lets the ARM9 run longer turns while the ARM7 has nothing to do and gives the divider
// and square root results at once, for speed (a game may then run slightly differently, as on
// another console). A Netplay session runs fast unless the
// Netplay page says otherwise (Netplay::FastInSession). Hardcore runs accurate.
constexpr const char* Accuracy       = "accuracy";         // accurate | fast [accurate], live
}

struct KeyInfo
{
    const char* Key;        // short key
    const char* Default;    // built-in default ("" none)
    bool PerGame;           // a per-game override snapshots it (CreateOverride)
    bool Restart;           // takes effect at the next launch of the game
};

// The table behind Key:: (every SPEC setting, in menu order, then the button mapping's).
const std::vector<KeyInfo>& AllKeys();
// nullptr for a key that is not in the table (still readable and writable, with no default).
const KeyInfo* Find(const std::string& key);

// ---- session ----
// Once at launch, before the first Get (main does this). overridePath is this game's
// override file (UserDirs::OverridePath()); empty = no per-game override this run
// (plain command-line runs). Loads the file when it exists and records the launch
// value of every key (RestartPending).
void Init(const std::string& overridePath);
// Every pending write is on disk / in the property service (main calls it at exit).
void Flush();

// ---- persist.gammaos.melonds_nano.<key> ----
// The effective value: shadow, override file, property, built-in default.
std::string Get(const std::string& key);
// Get as a number / a switch; the built-in default when the value does not parse
// (and def when the key has none either).
int GetInt(const std::string& key, int def = 0);
bool GetBool(const std::string& key, bool def = false);
// Shadow now, write on the worker (into the override while one is active).
// An empty value makes the key unset.
void Set(const std::string& key, const std::string& value);
void SetInt(const std::string& key, int value);
void SetBool(const std::string& key, bool value);
// The value the session started with (what main applied at launch).
std::string LaunchValue(const std::string& key);

// ---- other properties (no prefix: persist.gammaos.performance_mode,
// persist.gammaos.nano.brightness, ...) ----
// Same shadow and worker, but always the real property: never the override file.
std::string GetGlobal(const std::string& name, const std::string& def = "");
void SetGlobal(const std::string& name, const std::string& value);

// ---- per-game override ----
std::string OverridePath();     // "" when the run has none
bool OverrideActive();          // the file is loaded and is the source of truth
// The file exists but could not be read (permissions, I/O error, nothing usable in
// it): the game runs on the globals and the menu says so instead of offering Create.
bool OverrideUnreadable();
std::string OverrideError();    // why, for the menu
// Create: the effective value of every PerGame key (with the writes still on their
// way) goes into a new file, which becomes active; the performance mode in force
// becomes the game's own. Delete: the file goes, the globals apply at once, the
// parked performance mode comes back. Both run on the caller's thread (a few ms of
// file I/O, the game is paused under the menu). Delete also clears an unreadable file.
bool CreateOverride();
bool DeleteOverride();

// ---- for the menu and the code that applies settings ----
// A Restart key's effective value differs from the one the session started with.
bool RestartPending();
// Moves on every Set / SetGlobal / CreateOverride / DeleteOverride: whoever applies a
// live setting compares it with the value it saw last (once, when the menu closes).
uint32_t Generation();

}

// The per-game performance mode (same model as drastic-nano's). The device-wide mode
// is persist.gammaos.performance_mode (max / stock / powersave, applied by the
// setclock_* services). A game whose override holds Key::PerformanceMode runs in that
// mode: the global value is parked in persist.gammaos.melonds.perf_restore (a real
// property, outside the settings prefix, so the home can still read it after the
// game is gone) and put back at exit; the home restores it too after a session that
// ended without doing it (a crash).
namespace Perf
{

constexpr const char* kGlobalProp  = "persist.gammaos.performance_mode";
constexpr const char* kRestoreProp = "persist.gammaos.melonds.perf_restore";

bool ValidMode(const std::string& mode);
// The mode in force right now (the global property, "stock" when unset).
std::string Current();
// At launch, after Settings::Init: the override's mode, when it has one.
void ApplyAtLaunch();
// The menu row: with an override active the game's mode changes (the global stays
// parked), otherwise the device-wide setting does.
void Set(const std::string& mode);
// Put the parked global mode back (a no-op when nothing is parked).
void RestoreGlobal();

}
}

#endif // MELONDS_NANO_SETTINGS_H
