// azahar-nano core C ABI.
//
// A JNI-free entry point into the Azahar 3DS core for the GammaOS Nano frontend
// (frontend/ of the azahar-nano repository). The frontend dlopens libazahar_nano_core.so,
// hands it two ANativeWindows (top screen, bottom screen) that it owns, drives
// input, and runs the emulation loop on its own thread. Everything else (user
// directory, config.ini, GPU driver, disk shader cache) works exactly as it does
// in the Azahar Android app, because this is the app's native layer with the
// JVM callbacks replaced by plain function pointers.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ANativeWindow;

#define AZN_ABI_VERSION 1

// Mirrors Core::System::ResultStatus (only the values the frontend acts on).
enum azn_result {
    AZN_OK = 0,
    AZN_ERROR_LOADER = 1,
    AZN_ERROR_SYSTEM_FILES = 2,
    AZN_ERROR_SAVESTATE = 3,
    AZN_SHUTDOWN_REQUESTED = 4,
    // Not an error: the title needs the GX hold and is restarted with it (on_core_error).
    AZN_NOTICE_GPU_HOLD = 5,
    AZN_ERROR_OTHER = 100,
};

// Mirrors VideoCore::LoadCallbackStage.
enum azn_load_stage {
    // Same values as VideoCore::LoadCallbackStage (passed through unchanged).
    AZN_LOAD_PREPARE = 0,
    AZN_LOAD_PRELOAD = 1,
    AZN_LOAD_DECOMPILE = 2,
    AZN_LOAD_BUILD = 3,
    AZN_LOAD_COMPLETE = 4,
};

// Button ids are the Azahar Android InputManager::ButtonType values.
enum azn_button {
    AZN_BUTTON_A = 700,
    AZN_BUTTON_B = 701,
    AZN_BUTTON_X = 702,
    AZN_BUTTON_Y = 703,
    AZN_BUTTON_START = 704,
    AZN_BUTTON_SELECT = 705,
    AZN_BUTTON_HOME = 706,
    AZN_BUTTON_ZL = 707,
    AZN_BUTTON_ZR = 708,
    AZN_DPAD_UP = 709,
    AZN_DPAD_DOWN = 710,
    AZN_DPAD_LEFT = 711,
    AZN_DPAD_RIGHT = 712,
    AZN_CIRCLEPAD = 713,
    AZN_STICK_C = 718,
    AZN_TRIGGER_L = 773,
    AZN_TRIGGER_R = 774,
};

struct azn_perf_stats {
    double system_fps;
    double game_fps;
    double emulation_speed;
    double time_vblank_interval;
    double time_hle_svc;
    double time_hle_ipc;
    double time_gpu;
    double time_swap;
    double time_remaining;
};

struct azn_callbacks {
    void* user;
    // Return true to keep running after a recoverable core error, false to stop.
    bool (*on_core_error)(void* user, int result, const char* details);
    // Disk shader cache progress (prepare/decompile/build/complete).
    void (*on_load_progress)(void* user, int stage, int progress, int max);
    // The core asked for the session to end (HOME menu exit, fatal error).
    void (*on_shutdown)(void* user, int result);
    // Microphone permission query; return true to allow.
    bool (*on_mic_permission)(void* user);
    // Log line from the core (level 0..5 trace..critical).
    void (*on_log)(void* user, int level, const char* cls, const char* msg);
};

// Must be the first call. user_dir is the Azahar user directory (config/, nand/,
// sdmc/, sysdata/, shaders/, gpu_drivers/ live under it).
int azn_abi_version(void);
int azn_init(const char* user_dir, const struct azn_callbacks* callbacks);
void azn_shutdown_library(void);

// Vulkan driver selection, call before azn_run. hook_lib_dir holds the
// libadrenotools hook libraries; custom_driver_dir/name select an unpacked
// adrenotools driver (meta.json libraryName), empty name = system driver.
void azn_set_gpu_driver(const char* hook_lib_dir, const char* custom_driver_dir,
                        const char* custom_driver_name, const char* file_redirect_dir);

// Windows for the two screens. The frontend keeps ownership; the core takes a
// reference while it renders. secondary may be NULL (single window layout).
// May be called again while running to swap surfaces.
void azn_set_windows(struct ANativeWindow* primary, struct ANativeWindow* secondary);

// Layout override: -1 = follow config.ini, 0/1 = force upright_screen off/on.
// Set before azn_run; the DRM backend uses it for a portrait primary panel.
void azn_set_upright(int upright);

// The primary panel is mounted turned by this many degrees (0 or 180) and the display
// plane cannot turn it back: the primary window is drawn turned. Set before azn_run.
void azn_set_primary_turn(int degrees);

// Presentation override: vsync -1 = follow config.ini, 0/1 = force the FIFO
// (vsync) swapchain off/on; swapchain_extra_images = images above the surface
// minimum (1 = stock; the DRM backend tunes the present queue depth with it).
void azn_set_present_mode(int vsync, int swapchain_extra_images);

// Relocatable user data folder (saves, save states, cheats, dumps, mods); the
// private root from azn_init keeps config, nand, system files and caches. Call
// after azn_init and before azn_run; the subfolders are created.
void azn_set_user_folder(const char* dir);

// RG52 Mini: the cheats folder on its own (the <title id>.txt files and their custom/),
// after azn_set_user_folder; created when missing.
void azn_set_cheats_folder(const char* dir);
// The emulated console's user profile (the name games greet the player with, the
// birthday): applied to the config savegame once the title has loaded, before it runs,
// and saved there. username is UTF-8, at most 10 UTF-16 units kept; month/day 0 = leave.
void azn_set_profile(const char* username, int birth_month, int birth_day);

// The console's system language (Service::CFG::SystemLanguage, 0 JP .. 11 TW; -1 leaves the
// config savegame as it is): applied with the profile once the title has loaded.
void azn_set_language(int language);

// Frame limiter mode: 1 = pace every emulated frame onto a fixed wall-clock
// schedule (even swap cadence for a scanout presenter), 0 = stock limiter.
void azn_set_deadline_pacing(int enabled);
// Deadline pacing period scale = panel period / emulated period (1.0 nominal), so
// the swap cadence matches a panel that is not exactly 60 Hz.
void azn_set_pace_scale(double scale);
// GammaOS renderer tweaks; vertex_depth: Z-buffered depth from the vertex stage
// (no measured gain on Super Mario 3D Land, off by default). Call before azn_run.
void azn_set_tweaks(int enabled, int vertex_depth);
// Individual GammaOS renderer tweak by name ("renderpass_clears"), 0/1.
void azn_set_tweak(const char* name, int value);

/// Stops waiting for the boot shader precompile (the game starts; queued builds continue in
/// the background). Safe to call from any thread.
void azn_skip_preload(void);

/// Shader and pipeline compile jobs queued or running right now (0 when idle).
int azn_compiles_pending(void);

/// 1 when this session is rebuilding the game's disk shader cache (it was stale or unreadable,
/// typically after an emulator update), so the long compiles are a one-off; 0 otherwise.
int azn_shader_cache_rebuilding(void);

// Blocking: boots the ROM and runs the emulation loop on the calling thread
// until azn_stop or a shutdown request. Returns an azn_result.
int azn_run(const char* rom_path);
void azn_stop(void);
// Restarts the running title from scratch (shutdown and reload on the core thread), as the
// console's power-cycle would; the user profile is applied to the fresh system again.
void azn_reset(void);
void azn_pause(bool paused);
// Physical lid state -> emulated 3DS shell (ptm:u GetShellState). 1 = open.
void azn_set_shell_open(int open);
bool azn_is_running(void);
bool azn_is_paused(void);

// Device sleep: while asleep the DSP outputs through the null sink so no platform audio
// stream stays open (an open stream keeps AudioFlinger's mixer awake, which holds the
// AudioMix wakelock and blocks suspend). Takes effect inside the pause, so azn_pause(true)
// first; the platform sink comes back on azn_sleep(false). Audio only, nothing else changes.
void azn_sleep(bool asleep);

// Re-read config.ini and apply (video/audio settings changed by the overlay). While a game
// runs the load happens on the emulation thread at its next safe point (the top of its loop,
// or inside the pause the menu holds) and this returns at once; requests made before that
// make one load. Before a game runs it happens on the calling thread, as it always does with
// the reload_on_emu=0 property (sys.gammaos.azahar_nano. or persist.gammaos.azahar_nano.).
void azn_reload_settings(void);
// GammaOS: while the game is paused, the frame on the screens drawn to the windows again with the
// current presentation settings (screen shaders, screen AA, layout), after a settings load asked
// for before it. Optional (newer cores).
void azn_redraw(void);

// Write one "key = value" into [section] of the user's config.ini (replace or
// append), for the overlay menu. The file is replaced in one step (written to
// config.ini.tmp, synced, renamed), so a reader never sees it half written.
// Returns an azn_result.
int azn_set_config_value(const char* section, const char* key, const char* value);

// GammaOS per-game settings: "Section/key=value" lines laid over config.ini for every
// following load of the settings (azn_run, azn_reload_settings). An empty string removes
// them. config.ini is never written by this.
void azn_set_config_overrides(const char* lines);

// The default the core falls back to for a config.ini key that config.ini and the overrides
// leave empty, as text ("0", "true", "2.25"), as the last settings load asked for it. Returns
// its length, or -1 when the core never read that key. Optional (newer cores).
// GammaOS: out (out_cap bytes) always ends with a NUL; a default longer than out_cap - 1 is cut
// and the length of the copy is returned. Any thread, also before a game runs (azn_init loads
// the settings once).
int azn_config_default(const char* section, const char* key, char* out, int out_cap);

// Input. Returns true when the core consumed the event.
bool azn_button(int button, bool pressed);
bool azn_joystick(int axis_button, float x, float y);
bool azn_analog_button(int axis_button, float value);
bool azn_touch(float x, float y, bool pressed);
void azn_touch_moved(float x, float y);
bool azn_secondary_touch(float x, float y, bool pressed);
void azn_secondary_touch_moved(float x, float y);

// Save states (asynchronous, handled on the core thread).
void azn_save_state(int slot);
void azn_load_state(int slot);

void azn_get_perf_stats(struct azn_perf_stats* out);
// All the time the host GPU has spent on the emulator's work since the start, in microseconds
// (0 while its timer is off: it is on with Dynamic Resolution or persist...gputime=1 at the
// game's start). The frontend takes the difference over a second as the share of the GPU in
// use at the current resolution.
uint64_t azn_gpu_busy_us(void);
/* Finished pictures left out so far because the display was still busy with the ones before
 * (the host GPU short of time for drawing and showing both). Dynamic Resolution steps down on
 * them: the game keeps full speed meanwhile, so its speed alone does not show it. */
uint64_t azn_images_left_out(void);
// Emulated vertical blanks since the start (59.83 a second at full speed): the emulation
// speed over any stretch of time, without waiting for the one-second statistics.
uint64_t azn_vblank_count(void);
uint64_t azn_running_title_id(void);
// The title id of a ROM file without booting it (0 when unreadable), for the cheat file
// the frontend prepares before azn_run.
uint64_t azn_rom_title_id(const char* rom_path);

// Cheats (Gateway / Action Replay codes): the core loads <user>/cheats/<TID>.txt when the game
// boots and keeps the list in memory; these read and change that list. Indices follow the file
// order. azn_cheats_save writes the list (with the enabled marks) back to the file,
// azn_cheats_reload re-reads the file (after the frontend rewrote it).
int azn_cheat_count(void);
// name/comments are copied out (truncated to their capacities); returns false past the end.
bool azn_cheat_get(int index, char* name, int name_cap, char* comments, int comments_cap,
                   bool* enabled);
void azn_cheat_set_enabled(int index, bool enabled);
void azn_cheats_save(void);
void azn_cheats_reload(void);

// Temporary frame limit override for fast forward (percent, 0 = unlimited).
void azn_set_temporary_frame_limit(int percent);
void azn_disable_temporary_frame_limit(void);

// Fast forward on/off: unlimited speed at most at native internal resolution (a lower one
// stays) with linear screen filtering. The settings are never written for it, so nothing has to
// be put back when it is turned off.
void azn_set_fast_forward(int on);

// LCD screen shader for one 3DS screen (0 top, 1 bottom): 0 off, 1 LCD1x, 2 LCD3x,
// 3 zfast LCD, 4 Retro, 5 Bevel, 6 Sharp Bilinear, 7 Sharp Bilinear + AA. Applies from the
// next frame.
void azn_set_lcd_shader(int screen, int shader);
/// Screen AA: FXAA on the emulated screens in the present pass, combined with whatever screen
/// shader each screen has (0/1). Applies live.
void azn_set_screen_aa(int enabled);
/// LCD shader alignment: 0 the pattern follows the 3DS pixels, 1 the panel's own pixels (even
/// lines at any scale). Applies live.
void azn_set_lcd_align(int screen_pixels);
/// The display colour transform for one window (0 the primary / top panel, 1 the secondary /
/// bottom panel): LiveDisplay's matrix times that screen's calibration, twelve values,
/// column-major 3x3 then the offset column, applied to every presented pixel. count < 12 (or
/// null) restores the identity.
void azn_set_color_matrix(int window, const float* m, int count);

// The frontend changed a window's buffer size (same window): relayout and rebuild the
// swapchain at the new size.
void azn_windows_resized(void);

// Internal resolution for the running game, live, without touching config.ini (dynamic
// resolution). A whole factor 1..10 (others are ignored), kept as the live value of
// azn_set_resolution_scale.
void azn_set_resolution(int factor);

// GammaOS: what this core can do, for the menu and the panel sizes (AZN_CAP_* bits). Computed
// from the core's switches and the graphics API in effect, and fixed once the game's windows
// exist. Optional (newer cores).
#define AZN_CAP_FRACTIONAL_SCALE 0x1   // resolution_factor in quarter steps at 1x and above
#define AZN_CAP_SCALED_SCREENS 0x2     // [Renderer] gammaos_scaled_screens picks the scaled screens
#define AZN_CAP_SUBNATIVE_SCALE 0x4    // resolution_factor 0.25, 0.5 and 0.75
#define AZN_CAP_SHARP_2D_GAME_3D 0x8   // texture_sampling 7, Sharp Bilinear 2D, Game Controlled 3D
int azn_capabilities(void);

// The scale the core renders a resolution_factor text at, before the per-screen choice and
// fast forward: its own parse (text that is no number is 1x), range, quarter steps and
// switches. 0 is Auto. Any thread. Optional (newer cores).
float azn_scale_for_value(const char* value);

// Dynamic resolution's live internal resolution: 0 returns to the configured one, (0, 10] is
// rounded to the nearest quarter step, anything else is ignored. Kept across settings reloads
// and fast forward (which still caps it); applies from the next frame. A settings reload that
// changes the configured resolution_factor clears it. Optional (newer cores).
void azn_set_resolution_scale(float scale);

// The internal resolution the renderer took at its last frame (live value or setting, fast
// forward and switches applied); 0 while no game runs. Optional (newer cores).
float azn_get_resolution_scale(void);

// GammaOS: where a 3DS screen sits in a window's current layout, as the player sees it (an
// upright layout, drawn turned into a portrait window, is read back as the landscape picture the
// panel shows; a window drawn turned by 180 degrees for its panel's mount reads as the layout
// itself). window: 0 primary, 1 secondary; screen: 0 top, 1 bottom. out[0..3] are the screen's
// left, top, right and bottom edges and out[4..5] the layout's width and height, in the layout's
// pixels. Returns 1 when that screen is shown in that window, 0 when it is not (out still holds
// where the layout keeps it), -1 when the window has no layout yet or is being laid out right
// now (out untouched: ask again later). Never waits. Any thread. Optional (newer cores).
int azn_get_screen_rect(int window, int screen, int out[6]);

// ---- Installed content: game updates and DLC ----
//
// Updates and DLC come as .cia files (also Z3DS compressed, .zcia, and several in one bundle,
// .bcia). The core installs them into the emulated SD card, where the game finds them the next
// time it boots: an update replaces the game's code and data, DLC is listed to the game by the
// AM service. Only decrypted files install: the core refuses a CIA with encrypted content
// whatever keys are present. None of these calls needs a running game, and none touches the
// running game's state, so they may be used while the menu holds the game paused.
// Optional (newer cores).

// What a title is, from its title id.
enum azn_content_kind {
    AZN_CONTENT_OTHER = 0,    // a system title, a demo, anything else
    AZN_CONTENT_GAME = 1,     // an application (title id 00040000........)
    AZN_CONTENT_UPDATE = 2,   // a game update (0004000E........)
    AZN_CONTENT_DLC = 3,      // add-on content (0004008C........)
    AZN_CONTENT_SYSTEM_DATA = 4,   // one of the console's data archives, such as a shared font
                                   // (0004001B, 0004009B, 000400DB........): installed into the
                                   // console's internal storage (newer cores)
};

// Why a file cannot be installed, or how an install ended.
enum azn_content_error {
    AZN_CONTENT_OK = 0,
    AZN_CONTENT_NOT_FOUND = 1,   // the file is missing or cannot be opened
    AZN_CONTENT_NOT_CIA = 2,     // not a CIA (or a bundle holding no CIA)
    AZN_CONTENT_ENCRYPTED = 3,   // the CIA's content is encrypted
    AZN_CONTENT_DAMAGED = 4,     // cut short, or its data does not match its own checksums
    AZN_CONTENT_NO_SPACE = 5,    // the emulated SD card's storage has too little room
    AZN_CONTENT_WRITE = 6,       // writing to the emulated SD card failed
    AZN_CONTENT_BUSY = 7,        // another install or removal is running
    AZN_CONTENT_NOT_INSTALLED = 8,   // azn_content_remove: no such installed title
};

// What a file holds. For a bundle of several CIAs the fields describe its first one and
// `members` counts them all.
struct azn_content_info {
    uint64_t title_id;
    uint64_t size;        // bytes its content takes once installed
    uint32_t version;     // the title version as the TMD holds it (major << 10 | minor << 4 | micro)
    int32_t kind;         // azn_content_kind
    int32_t members;      // CIAs in the file (1 unless a bundle)
    int32_t compressed;   // 1 for a Z3DS compressed file
};

// Reads what a file is without changing anything. Returns an azn_content_error; *out is
// filled whenever the file could be read as a CIA (also for an encrypted one). Reads only the
// file's headers, so it is quick; a damaged body is found by the install's check.
int azn_content_inspect(const char* path, struct azn_content_info* out);

// The progress of the install started last.
enum azn_content_step {
    AZN_CONTENT_IDLE = 0,        // nothing was started
    AZN_CONTENT_CHECKING = 1,    // reading the whole file and comparing it with its checksums
    AZN_CONTENT_INSTALLING = 2,  // writing to the emulated SD card
    AZN_CONTENT_FINISHING = 3,   // checking what was written and committing it
    AZN_CONTENT_DONE = 4,        // ended: see error
};
struct azn_content_progress {
    int32_t step;          // azn_content_step
    int32_t error;         // azn_content_error, valid at AZN_CONTENT_DONE
    uint64_t done;         // bytes of the current step handled so far
    uint64_t total;        // ... of this many (0 while unknown)
    uint64_t title_id;     // the title being installed (the last one of a bundle)
    uint32_t version;
    int32_t kind;          // azn_content_kind
    int32_t member;        // which CIA of a bundle is at work, from 1
    int32_t members;
};

// Starts installing a file on a thread of the core's own and returns at once: AZN_CONTENT_OK
// when it started, AZN_CONTENT_BUSY while another one runs. Follow it with
// azn_content_poll. The file is first read whole and compared with the checksums it
// carries, so a damaged file changes nothing; the title then on the SD card (an older update,
// DLC already installed) is set aside and comes back if the install fails or the process dies
// before it ends, and is replaced in one step when it succeeds. DLC contents the new file does
// not carry are kept. The game must be restarted to see what was installed.
int azn_content_install(const char* path);
void azn_content_poll(struct azn_content_progress* out);

// One title of the content a game has.
struct azn_content_entry {
    uint64_t title_id;
    uint64_t size;         // bytes of its contents
    uint32_t version;
    uint32_t contents;     // how many content files it has (the DLC count for DLC)
    int32_t kind;          // azn_content_kind
    int32_t from_bundle;   // 1: carried by the bundle ROM at rom_path, not installed (it cannot
                           // be removed); 0: installed on the emulated SD card
};

// The update and the DLC of the game with this title id: what is installed on the emulated SD
// card, and, when rom_path names a bundle ROM (.bcci, .bcxi), what that bundle carries. An
// installed update takes precedence over a bundle's when the game boots, as the loader has it.
// Writes at most cap entries and returns how many there are (which may be more than cap).
// rom_path may be NULL.
int azn_content_list(uint64_t game_title_id, const char* rom_path, struct azn_content_entry* out,
                     int cap);

// Removes an installed update or DLC title (its content and its ticket; the game's save data
// is not touched), on the caller's thread: a rename takes the title out in one step and the
// files are deleted after it. Returns an azn_content_error. Only titles of the kinds
// AZN_CONTENT_UPDATE and AZN_CONTENT_DLC are removed.
int azn_content_remove(uint64_t title_id);

// The file an installed game boots from: a game whose .cia was installed onto the emulated SD
// card (azn_content_install of a file of the kind AZN_CONTENT_GAME). Writes its path (as the
// kernel knows it, for azn_run) into out, NUL ended and cut at cap - 1, and the installed
// version into *version (may be NULL). Returns the path's length, or 0 when no such game is
// installed. Optional (newer cores).
int azn_content_app_path(uint64_t title_id, char* out, int cap, uint32_t* version);

// The SMDH (icon file: titles in 16 languages and the icons) of a ROM in any format the core
// loads, bundles and compressed files included, without booting it. Copies at most cap bytes
// and returns the SMDH's size (0x36C0), or 0 when the file has none or cannot be read.
int azn_rom_smdh(const char* rom_path, uint8_t* out, int cap);

// Makes a bundle ROM (.bcci for a .cci or .3ds game, .bcxi for a .cxi): one file that carries
// the game together with update and DLC CIAs, which then apply when the bundle is started,
// with no install. The core's own bundler writes it (the game first, then each CIA, in an
// uncompressed tar archive). The game and the CIAs must be decrypted and not bundles
// themselves. Runs on the caller's thread and may take as long as copying the files does.
// Returns an azn_result. Do not call it while azn_content_install runs.
int azn_rom_bundle(const char* out_path, const char* game_path, const char* const* content_paths,
                   int content_count);

// ---- Local wireless play between consoles on one network (GammaOS) ----
// The 3DS local wireless a game uses is carried through a room one console hosts and the others
// join; a host announces itself on the local network so nothing has to be typed. Every call
// returns at once; azn_net_poll tells what came of it. A game must be running.

enum azn_net_state {
    AZN_NET_IDLE = 0,
    AZN_NET_HOSTING = 1, // the room is open, nobody else in it yet
    AZN_NET_JOINING = 2,
    AZN_NET_PLAYING = 3, // in a room with at least one other console
};

enum azn_net_note {
    AZN_NET_NOTE_NONE = 0,
    AZN_NET_NOTE_JOINED = 1,      // a console joined (name)
    AZN_NET_NOTE_LEFT = 2,        // a console left (name)
    AZN_NET_NOTE_UNREACHABLE = 3, // the host could not be reached
    AZN_NET_NOTE_LOST = 4,        // the link to the host was lost
    AZN_NET_NOTE_FAILED = 5,      // the session could not start
    AZN_NET_NOTE_FULL = 6,        // the session is full
};

struct azn_net_status {
    int32_t state;      // azn_net_state
    int32_t note;       // azn_net_note: the oldest one not yet read, taken by this call
    char note_name[32]; // the console the note is about
    int32_t others;     // consoles in the session besides this one
    char other_names[7][32];
};

struct azn_net_session {
    char name[32];  // the host console's name
    char game[64];  // the game it plays
    uint64_t title_id;
};

// Opens a session under this console's name (letters, digits, space, '.', '_', '-'; made to fit
// when it does not) and announces it on the local network. AZN_OK when it started.
int azn_net_host(const char* name, const char* game, uint64_t title_id);
// Starts (1) or stops (0) listening for sessions announced on the local network.
void azn_net_find(int on);
// The sessions heard in the last three seconds, at most max; returns how many.
int azn_net_found(struct azn_net_session* out, int max);
// Joins the session at that place of the last azn_net_found list, under this console's name.
int azn_net_join(int index, const char* name);
// Leaves the session, or stops hosting.
void azn_net_leave(void);
// Automatic sessions on (1) or off (0): with them on, a session is opened when the running game
// starts a local wireless network and found and joined when it looks for one, under that
// console name, for that game. Nothing is set up until the game asks.
void azn_net_auto(int on, const char* name, const char* game, uint64_t title_id);
// What the running game last asked of local wireless while automatic sessions are on, and how
// long ago (ms): the frontend brings up or joins a console's own network on it when there is
// no router between the consoles.
enum { AZN_NET_INTENT_NONE = 0, AZN_NET_INTENT_HOST = 1, AZN_NET_INTENT_SCAN = 2, AZN_NET_INTENT_STOP = 3 };
int azn_net_intent(int* age_ms);
void azn_net_poll(struct azn_net_status* out);
// The session's state alone (azn_net_state), with nothing taken: for the checks made while a
// game runs (no state loaded, no fast forward during a session).
int azn_net_state(void);
// 1 while a state load or fast forward would put this console's game out of step with another's:
// in a session with another console, joining one, or hosting one from the Netplay page. A
// session the running game opened by itself counts only while another console is in it: a game
// that hosts again and again in the background (Pokemon Sun out of doors) is not held.
// Optional (newer cores).
int azn_net_busy(void);
// The way to a session's host (GammaOS netplay without a shared router, azahar-nano's NetLink):
// what a console that looks for this game's sessions, or is in one, knows of the host it would
// link with. azn_net_path fills it and returns 1 when there is such a host.
struct azn_net_path {
    int32_t heard;          // sessions of this game heard now
    int32_t in_session;     // 1: in a session as a joined console, the host below is its host
    int32_t rtt_ms;         // round trip to the host (middle of the last ones), -1 not known
    int32_t asked_ms;       // since when the host is asked about
    int32_t unanswered_ms;  // since its last answer (or since it was first asked)
    int32_t one_hop;        // 1: its address is in a Wi-Fi Direct group with this console
    int32_t slow_ms;        // a round trip above this is too slow for local play
    char address[16];       // its address
    char door[48];          // the network it has up beside its router for its session, "" none
    int32_t door_mhz;
};
int azn_net_path(struct azn_net_path* out);
// This console's own network beside its router while it hosts ("" none), said with the session.
void azn_net_door(const char* name, int mhz);
// Hosts over a router are kept out of the game's list for that long (ms): this console moves into
// a host's door meanwhile (0 ends it).
void azn_net_hold(int ms);

#ifdef __cplusplus
}
#endif
