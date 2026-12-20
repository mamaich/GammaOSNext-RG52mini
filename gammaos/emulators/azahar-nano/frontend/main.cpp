/*
 * azahar-nano: the GammaOS Nano frontend for the Azahar 3DS core.
 *
 * Session shape (mirrors drastic-nano):
 *   1. gammaos-nano writes the ROM path to /data/system/nano_azahar_nano_rom.txt
 *      and sets sys.gammaos.azahar_nano.start=1; init stops the home and starts
 *      this service as root.
 *   2. We dlopen the core (libazahar-nano-core.so, Azahar's Android native layer
 *      behind a C ABI), bring up the panels, hand the core one ANativeWindow per
 *      screen, start the evdev input thread and run the core on this thread.
 *   3. On exit (long press of Back, HOME menu close, crash) we tear the panels
 *      down and set sys.gammaos.azahar_nano.session_done=1; init restarts the
 *      home. SurfaceFlinger is never stopped.
 *
 * Backends: persist.gammaos.azahar_nano.backend = drm (default) | sf; drm falls
 * back to sf when no DRM panel comes up. User directory: persist.gammaos.azahar_nano.user_dir
 * (default /sdcard/azahar-nano) holds config/, nand/, sdmc/, sysdata/, shaders/,
 * gpu_drivers/ exactly like the Azahar app's user directory.
 */

#define LOG_TAG "azahar-nano"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <cmath>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <functional>
#include <thread>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <algorithm>
#include <vector>

#include <cutils/properties.h>

#include "NanoColorMatrix.h"
#include <log/log.h>

#include "AzaharNanoApi.h"
#include "AzaharSettings.h"
#include "CheatDb.h"
#include "NanoInput.h"
#include "SfWindows.h"
#include "DrmWindows.h"
#include "NetLink.h"
#include "Overlay.h"
#include "MenuLang.h"
#include "RomName.h"
#include "Hud.h"
#include "TouchCursor.h"
#include "Brightness.h"
#include "GpuBusHold.h"
#include "NanoBacklight.h"
#include "NanoLicenseState.h"
#include "NanoStoragePath.h"
#include "NanoSessionHw.h"
#include <sys/system_properties.h>
#include "GpuDriverPkg.h"
#include "SwapBoost.h"

namespace {

constexpr const char* kRomPathFile = "/data/system/nano_azahar_nano_rom.txt";
constexpr const char* kSessionDoneProp = "sys.gammaos.azahar_nano.session_done";
constexpr const char* kCoreLibDefault = "/system/lib64/libazahar-nano-core.so";
constexpr const char* kUserDirDefault = "/data/system/azahar-nano";   // private root
constexpr const char* kDataDirDefault = "/sdcard/azahar-nano";        // relocatable user folder
// RG52 Mini: the cheats folder shared with dArkOS on a dual-boot card (its RetroArch Azahar core
// reads and writes the same <TID>.txt and custom/); persist.gammaos.azahar_nano.cheats_dir.
constexpr const char* kCheatsDirDefault = "/sdcard/ROMs/cheats/3ds/azahar";
// How long a ROM that is not readable yet is waited for (a launch early in boot, an SD card
// still mounting), the same as drastic-nano.
constexpr int kRomWaitMs = 45000;

struct CoreApi {
    void* handle = nullptr;
    int (*abi_version)() = nullptr;
    int (*init)(const char*, const azn_callbacks*) = nullptr;
    void (*set_gpu_driver)(const char*, const char*, const char*, const char*) = nullptr;
    void (*set_windows)(ANativeWindow*, ANativeWindow*) = nullptr;
    int (*run)(const char*) = nullptr;
    void (*stop)() = nullptr;
    void (*pause)(bool) = nullptr;
    void (*sleep)(bool) = nullptr;   // optional (azn_sleep)
    void (*setShellOpen)(int) = nullptr;   // optional (azn_set_shell_open)
    bool (*is_running)() = nullptr;
    bool (*button)(int, bool) = nullptr;
    bool (*joystick)(int, float, float) = nullptr;
    bool (*analog_button)(int, float) = nullptr;
    bool (*touch)(float, float, bool) = nullptr;
    void (*touch_moved)(float, float) = nullptr;
    bool (*secondary_touch)(float, float, bool) = nullptr;
    void (*secondary_touch_moved)(float, float) = nullptr;
    void (*save_state)(int) = nullptr;
    void (*load_state)(int) = nullptr;
    void (*reset)() = nullptr;                    // optional (older cores)
    void (*get_perf_stats)(azn_perf_stats*) = nullptr;
    void (*reload_settings)() = nullptr;
    void (*redraw)() = nullptr;                   // optional (azn_redraw: newer cores)
    void (*set_upright)(int) = nullptr;
    void (*set_primary_turn)(int) = nullptr;   // optional (newer cores)
    void (*set_present_mode)(int, int) = nullptr;
    void (*set_deadline_pacing)(int) = nullptr;
    void (*set_pace_scale)(double) = nullptr;
    void (*set_tweaks)(int, int) = nullptr;
    void (*set_tweak)(const char*, int) = nullptr;
    void (*skip_preload)() = nullptr;   // optional (newer cores)
    int (*compiles_pending)() = nullptr;   // optional (newer cores)
    uint64_t (*gpu_busy_us)() = nullptr;   // optional (newer cores)
    uint64_t (*images_left_out)() = nullptr;   // optional (newer cores)
    uint64_t (*vblank_count)() = nullptr;  // optional (newer cores)
    // cheats (optional, newer cores): see CheatDb.h for the files around them
    uint64_t (*rom_title_id)(const char*) = nullptr;
    int (*cheat_count)() = nullptr;
    bool (*cheat_get)(int, char*, int, char*, int, bool*) = nullptr;
    void (*cheat_set_enabled)(int, bool) = nullptr;
    void (*cheats_save)() = nullptr;
    void (*cheats_reload)() = nullptr;
    void (*set_fast_forward)(int) = nullptr;   // optional (newer cores)
    void (*set_temporary_frame_limit)(int) = nullptr;   // optional: the fast forward speed
    void (*set_lcd_shader)(int, int) = nullptr;  // optional (newer cores)
    void (*windows_resized)() = nullptr;          // optional (newer cores)
    void (*set_resolution)(int) = nullptr;        // optional (newer cores)
    // Fractional and per-screen resolution (AzaharNanoApi.h); all optional (newer cores).
    void (*set_resolution_scale)(float) = nullptr;
    float (*get_resolution_scale)() = nullptr;
    float (*scale_for_value)(const char*) = nullptr;
    int (*capabilities)() = nullptr;
    int (*config_default)(const char*, const char*, char*, int) = nullptr;
    int (*shader_cache_rebuilding)() = nullptr;   // optional (newer cores)
    void (*set_screen_aa)(int) = nullptr;         // optional (newer cores)
    void (*set_lcd_align)(int) = nullptr;         // optional (newer cores)
    void (*set_color_matrix)(int, const float*, int) = nullptr;   // optional (newer cores)
    int (*get_screen_rect)(int, int, int*) = nullptr;   // optional (newer cores)
    // game updates and DLC, and the SMDH of any ROM the core loads; all optional (newer cores)
    int (*content_inspect)(const char*, azn_content_info*) = nullptr;
    int (*content_install)(const char*) = nullptr;
    void (*content_progress)(azn_content_progress*) = nullptr;
    int (*content_list)(uint64_t, const char*, azn_content_entry*, int) = nullptr;
    int (*content_remove)(uint64_t) = nullptr;
    int (*content_app_path)(uint64_t, char*, int, uint32_t*) = nullptr;   // optional (newer cores)
    int (*rom_smdh)(const char*, uint8_t*, int) = nullptr;
    void (*set_user_folder)(const char*) = nullptr;
    void (*set_cheats_folder)(const char*) = nullptr;      // optional (newer cores)
    void (*set_profile)(const char*, int, int) = nullptr;   // optional (older cores)
    void (*set_language)(int) = nullptr;                  // optional (older cores)
    void (*set_config_overrides)(const char*) = nullptr;   // optional (older cores)
    int (*set_config_value)(const char*, const char*, const char*) = nullptr;
    // optional (a core without local wireless play: no Netplay page)
    int (*net_host)(const char*, const char*, uint64_t) = nullptr;
    void (*net_find)(int) = nullptr;
    int (*net_found)(azn_net_session*, int) = nullptr;
    int (*net_join)(int, const char*) = nullptr;
    void (*net_leave)() = nullptr;
    void (*net_auto)(int, const char*, const char*, uint64_t) = nullptr;   // optional (older cores)
    void (*net_poll)(azn_net_status*) = nullptr;
    int (*net_state)() = nullptr;
    int (*net_busy)() = nullptr;   // optional (older cores: any session counts)
    int (*net_intent)(int*) = nullptr;   // optional (older cores)
    int (*net_path)(struct azn_net_path*) = nullptr;       // optional: the way to a host (GammaOS)
    void (*net_door)(const char*, int) = nullptr;
    void (*net_hold)(int) = nullptr;
};

CoreApi gCore;

bool netBusy() {
    if (gCore.net_busy) return gCore.net_busy() != 0;
    return gCore.net_state && gCore.net_state() != AZN_NET_IDLE;
}

// Latest frame rate counter values, written by the perf thread for the HUD thread.
std::atomic<float> sHudBlitFps{0.0f}, sHudGameFps{0.0f};
// The figures the counter shows (sHudShownBlit/Game, sHudSlow): a second short of the game's
// own rate is shown only as part of a slowdown, from the second such second in a row until a
// second is back at full rate; a single short second keeps the last full rate second's figures
// (melonds-nano's rule: a dip under a second is not worth a red counter). The raw values above
// and the perf log stay as measured.
std::atomic<float> sHudShownBlit{0.0f}, sHudShownGame{0.0f};
// Emulated frames per second (the game may present none while it loads; a shader compile
// stall blocks the emulation itself, so this one drops to 0 as well).
std::atomic<float> sSystemFps{0.0f};
std::atomic<bool> sHudSlow{false};
std::atomic<bool> sHudHaveNumbers{false};   // the perf thread has counted a second
std::atomic<bool> sFastForward{false};   // fast forward state (its shortcut, R3 by default)
std::string gUserDir;                     // config.ini folder, for readers outside main()
// Bumped after every config.ini write the frontend asks for (seeds, the menu): a cached parse
// of the file is never used across one of them (configValue).
std::atomic<uint64_t> gConfigGen{0};
// AZN_CAP_* of the core, read once per launch after the game's override reached it (the
// graphics API is pinned for the session, so they cannot change while the game runs).
int sCaps = 0;
// The DRM panels were sized for the internal resolution at launch (native output).
bool sNativeOutput = false;
uint64_t gCheatTitleId = 0;               // the running ROM's title id (cheat files)
std::string gCheatsDir;                   // where <TID>.txt and custom/ live (CheatDb.h)
int gCheatCustomCount = 0;                // the user's own cheats lead the merged cheat file

// Dynamic resolution (persist.gammaos.azahar_nano.dynres=1): while the game cannot hold full
// speed it steps the resolution down half a step at a time (3x, 2.5x, 2x ... never below 1x;
// whole steps with a core that takes no fractions or with dynres_mid=0), and stops at the first
// one that holds. It reads the emulation speed and the host GPU's busy time from the core ten
// times a second (azn_vblank_count, azn_gpu_busy_us): half a second under 90% speed with the
// GPU hard at work and the step down is taken, before a slow second has even been counted;
// two slow seconds in a row do it too (and are all an older core offers), unless the GPU had
// little to do in them (loading, or the CPU: lowering the resolution would not help). The second after a
// switch is not judged (the switch itself costs a hitch). The way back up follows the same
// measure: the step above is expected to cost at most the share of the GPU in use now times
// the ratio of the pixel counts. When that fits, the step above is taken after five steady
// seconds, and the next one five seconds later, up to the configured resolution; when it
// clearly does not fit, nothing is tried (no dip for the player); in between, and without the
// measure, it is tried on a timer that starts at 60 s and doubles each time the step does not
// hold (up to 5 min). A step on trial that does not hold is left again at once. Only the
// screens the resolution applies to change; a lowered one without a shader of its own gets
// Sharp Bilinear (effectiveLcdShader). The core keeps the lowered value across settings
// reloads and fast forward (azn_set_resolution_scale); an older core takes whole factors only
// (azn_set_resolution). Called once a second from the perf thread with the measured emulation
// speed (dynResTick).
struct DynRes {
    bool on = false;             // the rungs below were built for a running ladder
    bool mid = false;            // half steps (dynResMidRung), else whole ones
    double cfg = -1.0;           // the configured scale the rungs were built for
    std::string cfgText;         // the resolution_factor text it came from
    std::string screens;         // the gammaos_scaled_screens text they were built for
    std::vector<double> rungs;   // [0] the configured scale, then each step below it down to 1x
    size_t rung = 0;             // the rung running now
    bool probing = false;        // entered by a probe up, on trial
    int slowSecs = 0;            // consecutive slow seconds on this rung
    int nearSecs = 0;            // consecutive seconds just under full speed with the GPU full
    int settle = 0;              // seconds to ignore after a switch (scale change hitch)
    int heldSecs = 0;            // seconds the rung on trial has held
    int steadySecs = 0;          // judged seconds on this rung since the last switch
    double busyAvg = 0.0;        // share of the GPU in use, over the last judged seconds
    int fastBusy = 0;            // tenths of a second in a row with the GPU fully busy
    int fastSettle = 0;          // tenths of a second the fast check waits after a switch
    bool menuOpen = false;       // as the last one-second tick saw it
    std::vector<int> backoff;    // per rung: seconds there before probing the rung above
    int64_t nextProbeS = 0;
};
std::atomic<uint64_t> sHudStatsSeq{0};
// Seconds Dynamic Resolution ignores the speed after something that stalls the emulation on
// purpose (boot, a save state load, a resume from the menu or from sleep, the end of fast
// forward): those seconds read slow without the resolution being at fault.
std::atomic<int> gDynResSettle{8};
// Dynamic Resolution runs below the configured resolution: the screens it lowered are drawn
// at the lower scale on the area sized for the configured one (effectiveLcdShader).
std::atomic<bool> gDynResLowered{false};
// The console is not registered (the home's verdict, common/src/NanoLicenseState.h): the HUD
// shows the "UNREGISTERED DEVICE" badge and the game is presented without screen shaders and
// Screen AA. The settings are not touched, they are only not applied, and apply again as soon
// as the console is registered. Read at the start, then kept by the HUD thread, the only one
// that asks (nano_license::registered() keeps its last answer without a lock).
std::atomic<bool> gUnregistered{false};
// Set when the per-game override changed (the core reloaded with or without its keys and the
// screen shaders were re-applied) and when the menu writes the resolution or the screens it
// applies to (the core drops its live value at that reload): Dynamic Resolution starts over at
// the configured resolution.
std::atomic<bool> gDynResReset{false};
// The 3DS screen each DRM panel shows on its own (0 top, 1 bottom, -1 both), from the layout
// at launch: the panel sizes and the live LCD buffer switch both follow it (panelScreen).
int sPanelScreen[2] = {-1, -1};

// Where the HUD's counter box goes: the 3DS screen the top panel shows (the top screen, else
// the bottom one), as the core's layout has it right now (azn_get_screen_rect), so the box
// follows every layout, aspect ratio and panel. Asked each time the HUD draws (about once a
// second while the box is up, never while it is off); the last answer stays while the core is
// busy laying the window out. An older core has no answer: the box takes the panel's corner
// of a fitted top screen (Hud::drawPerfBox).
struct HudScreen {
    bool known = false;
    int rect[6] = {};   // left, top, right, bottom, layout width, layout height
    int screen = 0;     // 0 top, 1 bottom
    void place(azahar_nano::Hud::Frame& f) {
        if (gCore.get_screen_rect) {
            int r[6];
            int s = 0;
            int got = gCore.get_screen_rect(0, 0, r);
            if (got == 0) {
                int b[6];
                if (gCore.get_screen_rect(0, 1, b) == 1) {
                    memcpy(r, b, sizeof(r));
                    s = 1;
                    got = 1;
                }
            }
            if (got == 1 && r[4] > 0 && r[5] > 0 && r[2] > r[0] && r[3] > r[1]) {
                if (!known || s != screen || memcmp(r, rect, sizeof(r)) != 0) {
                    ALOGI("hud: the box sits on the %s screen at %d,%d %dx%d of a %dx%d layout",
                          s == 0 ? "top" : "bottom", r[0], r[1], r[2] - r[0], r[3] - r[1], r[4], r[5]);
                }
                memcpy(rect, r, sizeof(rect));
                screen = s;
                known = true;
            }
        }
        if (!known) return;
        f.screenX = (float)rect[0] / (float)rect[4];
        f.screenY = (float)rect[1] / (float)rect[5];
        f.screenW = (float)(rect[2] - rect[0]) / (float)rect[4];
        f.screenH = (float)(rect[3] - rect[1]) / (float)rect[5];
        f.screenPx = screen == 0 ? 400 : 320;
    }
};
// The slot a low memory exit saves the game to: the menu's last one (OverlayInternal.h kSlots).
constexpr int kLowMemorySlot = 10;
// The overlay's actions, shared with the test hooks and the screen shader rule.
azahar_nano::OverlayActions sOa;
std::atomic<bool> gExitRequested{false};
std::atomic<bool> gSessionDoneSent{false};
// RG52 Mini: сеанс запущен из обычного Android (Daijishō через AzaharSf,
// sys.gammaos.azahar_nano.host=app), а не из оболочки nano. Экран держит SurfaceFlinger,
// подсветкой и яркостью управляет Android.
bool gHostApp = false;

// RG52 Mini: жив ли процесс прокладки AzaharSf, номер которого она пишет в
// sys.gammaos.azahar_nano.host_pid перед запуском сеанса. Без номера (прокладка без этой
// записи) считаем живым. Имя сверяем, чтобы не принять за неё процесс, получивший тот же номер.
bool hostAlive() {
    char v[PROPERTY_VALUE_MAX] = {};
    property_get("sys.gammaos.azahar_nano.host_pid", v, "");
    const int pid = atoi(v);
    if (pid <= 0) return true;
    std::ifstream f("/proc/" + std::to_string(pid) + "/cmdline");
    std::string name;
    std::getline(f, name, '\0');
    return name == "com.gammaos.azaharsf";
}

template <typename T>
bool sym(T& out, const char* name) {
    out = reinterpret_cast<T>(dlsym(gCore.handle, name));
    if (!out) ALOGE("missing core symbol %s", name);
    return out != nullptr;
}

bool loadCore(const std::string& path) {
    gCore.handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!gCore.handle) {
        ALOGE("dlopen %s failed: %s", path.c_str(), dlerror());
        return false;
    }
    bool ok = true;
    ok &= sym(gCore.abi_version, "azn_abi_version");
    ok &= sym(gCore.init, "azn_init");
    ok &= sym(gCore.set_gpu_driver, "azn_set_gpu_driver");
    ok &= sym(gCore.set_windows, "azn_set_windows");
    ok &= sym(gCore.run, "azn_run");
    ok &= sym(gCore.stop, "azn_stop");
    ok &= sym(gCore.pause, "azn_pause");
    sym(gCore.sleep, "azn_sleep");   // optional: an older core keeps its stream through the sleep
    sym(gCore.setShellOpen, "azn_set_shell_open");   // optional: lid -> emulated shell state
    sym(gCore.rom_title_id, "azn_rom_title_id");     // optional: cheats (newer cores)
    // optional: updates and DLC, the title of a bundle ROM (an older core has none of them, and
    // says so once here: the menu then leaves its Updates and DLC page out)
    gCore.content_inspect = reinterpret_cast<decltype(gCore.content_inspect)>(dlsym(gCore.handle, "azn_content_inspect"));
    gCore.content_install = reinterpret_cast<decltype(gCore.content_install)>(dlsym(gCore.handle, "azn_content_install"));
    gCore.content_progress = reinterpret_cast<decltype(gCore.content_progress)>(dlsym(gCore.handle, "azn_content_poll"));
    gCore.content_list = reinterpret_cast<decltype(gCore.content_list)>(dlsym(gCore.handle, "azn_content_list"));
    gCore.content_remove = reinterpret_cast<decltype(gCore.content_remove)>(dlsym(gCore.handle, "azn_content_remove"));
    gCore.content_app_path = reinterpret_cast<decltype(gCore.content_app_path)>(dlsym(gCore.handle, "azn_content_app_path"));
    gCore.net_host = reinterpret_cast<decltype(gCore.net_host)>(dlsym(gCore.handle, "azn_net_host"));
    gCore.net_find = reinterpret_cast<decltype(gCore.net_find)>(dlsym(gCore.handle, "azn_net_find"));
    gCore.net_found = reinterpret_cast<decltype(gCore.net_found)>(dlsym(gCore.handle, "azn_net_found"));
    gCore.net_join = reinterpret_cast<decltype(gCore.net_join)>(dlsym(gCore.handle, "azn_net_join"));
    gCore.net_leave = reinterpret_cast<decltype(gCore.net_leave)>(dlsym(gCore.handle, "azn_net_leave"));
    gCore.net_auto = reinterpret_cast<decltype(gCore.net_auto)>(dlsym(gCore.handle, "azn_net_auto"));
    gCore.net_poll = reinterpret_cast<decltype(gCore.net_poll)>(dlsym(gCore.handle, "azn_net_poll"));
    gCore.net_state = reinterpret_cast<decltype(gCore.net_state)>(dlsym(gCore.handle, "azn_net_state"));
    gCore.net_busy = reinterpret_cast<decltype(gCore.net_busy)>(dlsym(gCore.handle, "azn_net_busy"));
    gCore.net_intent = reinterpret_cast<decltype(gCore.net_intent)>(dlsym(gCore.handle, "azn_net_intent"));
    gCore.net_path = reinterpret_cast<decltype(gCore.net_path)>(dlsym(gCore.handle, "azn_net_path"));
    gCore.net_door = reinterpret_cast<decltype(gCore.net_door)>(dlsym(gCore.handle, "azn_net_door"));
    gCore.net_hold = reinterpret_cast<decltype(gCore.net_hold)>(dlsym(gCore.handle, "azn_net_hold"));
    gCore.rom_smdh = reinterpret_cast<decltype(gCore.rom_smdh)>(dlsym(gCore.handle, "azn_rom_smdh"));
    if (!gCore.content_install) ALOGI("the core has no updates and DLC install (an older core)");
    azahar_nano::setSmdhFallback(gCore.rom_smdh);
    sym(gCore.cheat_count, "azn_cheat_count");
    sym(gCore.cheat_get, "azn_cheat_get");
    sym(gCore.cheat_set_enabled, "azn_cheat_set_enabled");
    sym(gCore.cheats_save, "azn_cheats_save");
    sym(gCore.cheats_reload, "azn_cheats_reload");
    sym(gCore.set_cheats_folder, "azn_set_cheats_folder");
    ok &= sym(gCore.is_running, "azn_is_running");
    ok &= sym(gCore.button, "azn_button");
    ok &= sym(gCore.joystick, "azn_joystick");
    ok &= sym(gCore.analog_button, "azn_analog_button");
    ok &= sym(gCore.touch, "azn_touch");
    ok &= sym(gCore.touch_moved, "azn_touch_moved");
    ok &= sym(gCore.secondary_touch, "azn_secondary_touch");
    ok &= sym(gCore.secondary_touch_moved, "azn_secondary_touch_moved");
    ok &= sym(gCore.save_state, "azn_save_state");
    ok &= sym(gCore.load_state, "azn_load_state");
    ok &= sym(gCore.get_perf_stats, "azn_get_perf_stats");
    ok &= sym(gCore.reload_settings, "azn_reload_settings");
    // optional: the frame drawn again while paused, so the menu shows a presentation change
    gCore.redraw = reinterpret_cast<decltype(gCore.redraw)>(dlsym(gCore.handle, "azn_redraw"));
    ok &= sym(gCore.set_upright, "azn_set_upright");
    sym(gCore.set_primary_turn, "azn_set_primary_turn");   // optional
    ok &= sym(gCore.set_present_mode, "azn_set_present_mode");
    ok &= sym(gCore.set_deadline_pacing, "azn_set_deadline_pacing");
    ok &= sym(gCore.set_pace_scale, "azn_set_pace_scale");
    ok &= sym(gCore.set_tweaks, "azn_set_tweaks");
    ok &= sym(gCore.set_tweak, "azn_set_tweak");
    // Optional: older cores do not have it (no skip on the loading screen then).
    gCore.skip_preload =
        reinterpret_cast<void (*)()>(dlsym(gCore.handle, "azn_skip_preload"));
    gCore.compiles_pending =
        reinterpret_cast<int (*)()>(dlsym(gCore.handle, "azn_compiles_pending"));
    gCore.gpu_busy_us =
        reinterpret_cast<uint64_t (*)()>(dlsym(gCore.handle, "azn_gpu_busy_us"));
    gCore.images_left_out =
        reinterpret_cast<uint64_t (*)()>(dlsym(gCore.handle, "azn_images_left_out"));
    gCore.vblank_count =
        reinterpret_cast<uint64_t (*)()>(dlsym(gCore.handle, "azn_vblank_count"));
    gCore.set_fast_forward =
        reinterpret_cast<void (*)(int)>(dlsym(gCore.handle, "azn_set_fast_forward"));
    gCore.set_temporary_frame_limit =
        reinterpret_cast<void (*)(int)>(dlsym(gCore.handle, "azn_set_temporary_frame_limit"));
    gCore.set_lcd_shader =
        reinterpret_cast<void (*)(int, int)>(dlsym(gCore.handle, "azn_set_lcd_shader"));
    gCore.windows_resized =
        reinterpret_cast<void (*)()>(dlsym(gCore.handle, "azn_windows_resized"));
    gCore.set_resolution =
        reinterpret_cast<void (*)(int)>(dlsym(gCore.handle, "azn_set_resolution"));
    // Optional: an older core renders whole factors only, scales both screens and reports no
    // defaults (the menu and Dynamic Resolution keep their old forms then).
    gCore.set_resolution_scale =
        reinterpret_cast<void (*)(float)>(dlsym(gCore.handle, "azn_set_resolution_scale"));
    gCore.get_resolution_scale =
        reinterpret_cast<float (*)()>(dlsym(gCore.handle, "azn_get_resolution_scale"));
    gCore.scale_for_value =
        reinterpret_cast<float (*)(const char*)>(dlsym(gCore.handle, "azn_scale_for_value"));
    gCore.capabilities = reinterpret_cast<int (*)()>(dlsym(gCore.handle, "azn_capabilities"));
    gCore.config_default = reinterpret_cast<int (*)(const char*, const char*, char*, int)>(
        dlsym(gCore.handle, "azn_config_default"));
    gCore.shader_cache_rebuilding =
        reinterpret_cast<int (*)()>(dlsym(gCore.handle, "azn_shader_cache_rebuilding"));
    gCore.set_screen_aa =
        reinterpret_cast<void (*)(int)>(dlsym(gCore.handle, "azn_set_screen_aa"));
    gCore.set_lcd_align =
        reinterpret_cast<void (*)(int)>(dlsym(gCore.handle, "azn_set_lcd_align"));
    gCore.set_color_matrix = reinterpret_cast<void (*)(int, const float*, int)>(
        dlsym(gCore.handle, "azn_set_color_matrix"));
    gCore.get_screen_rect =
        reinterpret_cast<int (*)(int, int, int*)>(dlsym(gCore.handle, "azn_get_screen_rect"));
    ok &= sym(gCore.set_user_folder, "azn_set_user_folder");
    ok &= sym(gCore.set_config_value, "azn_set_config_value");
    gCore.set_config_overrides =
        reinterpret_cast<void (*)(const char*)>(dlsym(gCore.handle, "azn_set_config_overrides"));
    gCore.set_profile =
        reinterpret_cast<void (*)(const char*, int, int)>(dlsym(gCore.handle, "azn_set_profile"));
    gCore.set_language = reinterpret_cast<void (*)(int)>(dlsym(gCore.handle, "azn_set_language"));
    gCore.reset = reinterpret_cast<void (*)()>(dlsym(gCore.handle, "azn_reset"));
    if (ok && gCore.abi_version() != AZN_ABI_VERSION) {
        ALOGE("core ABI %d, expected %d", gCore.abi_version(), AZN_ABI_VERSION);
        ok = false;
    }
    return ok;
}

void sessionDone() {
    // (the GPU bus vote setting back first: GpuBusHold.h; also from the crash handler)
    azahar_nano::gpuBusReleaseNow();
    if (gSessionDoneSent.exchange(true)) return;
    property_set(kSessionDoneProp, "1");
    // RG52 Mini: a session from normal Android (AzaharSf, host=app) has the launcher under
    // it. Starting the home here brought gammaos-nano up, and with it the boot animation over
    // Android (the logo on a black screen); the rc starts nothing for such a session either
    if (gHostApp) {
        property_set("sys.gammaos.azahar_nano.session", "0");
        return;
    }
    // Also do the work of azahar-nano.rc's session_done action: a session started with
    // ctl.start early in boot can end before init enables property triggers, and the
    // home would only come back when the queued trigger fires. Same steps as the rc
    // (and drastic-nano's returnToHome), so running both is harmless; ctl.start of a
    // running gammaos-nano is a no-op. Atomic property writes only (crash handler).
    if (property_get_bool("persist.gammaos.nano.drm_home_resume", false))
        property_set("sys.gammaos.nano.force_drm", "1");
    property_set("sys.gammaos.azahar_nano.session", "0");
    property_set("service.bootanim.exit", "0");
    property_set("ctl.start", "gammaos-nano");
}

// SIGTERM (init stopping the service, pkill): leave through the normal exit path so
// the panels are released and session_done fires; a second SIGTERM kills outright.
void onTerm(int) {
    static std::atomic<int> count{0};
    if (count.fetch_add(1) == 0) {
        gExitRequested = true;
        if (gCore.stop) gCore.stop();
        return;
    }
    sessionDone();
    _exit(0);
}

// The handlers that were in place before ours (debuggerd's, installed by the
// linker): restored before re-raising so a crash still leaves a tombstone.
struct sigaction gPrevCrashAction[NSIG];

void crashCleanup(int sig, siginfo_t* info, void* ctx) {
    ALOGE("crash signal %d (code %d, addr %p) on thread %d, returning to the home", sig,
          info ? info->si_code : 0, info ? info->si_addr : nullptr, gettid());
    android::nano_session_hw::releaseClusterCores();
    android::nano_session_hw::dpClkRestore();
    sessionDone();
    // Hand the original signal to debuggerd's handler so the tombstone shows the
    // real fault (re-raising would record our own tgkill instead).
    if (sig > 0 && sig < NSIG) {
        const struct sigaction& prev = gPrevCrashAction[sig];
        sigaction(sig, &prev, nullptr);
        if ((prev.sa_flags & SA_SIGINFO) && prev.sa_sigaction) {
            prev.sa_sigaction(sig, info, ctx);
            return;
        }
        if (prev.sa_handler != SIG_DFL && prev.sa_handler != SIG_IGN && prev.sa_handler) {
            prev.sa_handler(sig);
            return;
        }
    } else {
        signal(sig, SIG_DFL);
    }
    raise(sig);
}

void installCrashHandlers() {
    // A dynarmic fastmem handler installed later chains back to this one for
    // faults outside the JIT, so it must be in place before the core runs.
    for (int sig : {SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE}) {
        struct sigaction sa{};
        sa.sa_sigaction = crashCleanup;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigaction(sig, &sa, &gPrevCrashAction[sig]);
    }
}

std::string readRomPath(int argc, char** argv) {
    if (argc > 1 && argv[1][0]) return argv[1];
    std::ifstream f(kRomPathFile);
    std::string p;
    std::getline(f, p);
    while (!p.empty() && (p.back() == '\n' || p.back() == '\r' || p.back() == ' ')) p.pop_back();
    return p;
}

// The name the home showed for the game it launched: the ROM path file's second line, written
// with the path (gammaos-nano setAzaharNanoRomPath), so it belongs to that path. "" when the file
// has none (an older home, a shell launch) or names another ROM than the one starting.
std::string readHomeTitle(const std::string& romArg) {
    std::ifstream f(kRomPathFile);
    std::string p, name;
    std::getline(f, p);
    std::getline(f, name);
    auto trim = [](std::string& s) {
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    };
    trim(p);
    trim(name);
    if (p.empty() || p != romArg) return std::string();
    return name;
}

// One value out of config.ini ([section] key = value), "" when absent. The file is parsed once
// per change (its inode, size or modification time moved, or gConfigGen did): the menu reads
// every key of its pages after each change, Dynamic Resolution a few a second. Within a section
// the first line of a key wins, as before.
std::string configValue(const std::string& userDir, const char* section, const char* key) {
    static std::mutex mu;
    static std::string cachedPath;
    static struct stat cachedSt {};
    static uint64_t cachedGen = ~0ull;
    static std::map<std::string, std::string> values;   // "[Section]\nkey" -> value
    const std::string path = userDir + "/config/config.ini";
    std::lock_guard<std::mutex> lk(mu);
    struct stat st {};
    if (stat(path.c_str(), &st) != 0) {
        values.clear();
        cachedPath.clear();
        return "";
    }
    const uint64_t gen = gConfigGen.load();
    if (path != cachedPath || gen != cachedGen || st.st_ino != cachedSt.st_ino ||
        st.st_size != cachedSt.st_size || st.st_mtim.tv_sec != cachedSt.st_mtim.tv_sec ||
        st.st_mtim.tv_nsec != cachedSt.st_mtim.tv_nsec) {
        values.clear();
        std::ifstream f(path);
        std::string line, cur;
        while (std::getline(f, line)) {
            if (!line.empty() && line[0] == '[') {
                cur = line;
                continue;
            }
            if (cur.empty()) continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            std::string v = line.substr(eq + 1);
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(0, 1);
            while (!v.empty() && (v.back() == ' ' || v.back() == '\r')) v.pop_back();
            values.emplace(cur + "\n" + k, v);   // emplace keeps the first one
        }
        cachedPath = path;
        cachedSt = st;
        cachedGen = gen;
    }
    const auto it = values.find(std::string("[") + section + "]\n" + key);
    return it == values.end() ? "" : it->second;
}

// Every config.ini write the frontend makes (seeds, the menu without an override): the core's
// writer, then the cached parse is dropped. Returns the core's azn_result.
int writeGlobalConfig(const char* section, const char* key, const char* value) {
    const int r = gCore.set_config_value(section, key, value);
    gConfigGen++;
    if (r != AZN_OK) ALOGE("config.ini: writing [%s] %s = %s failed (%d)", section, key, value, r);
    return r;
}

// Every frontend setting read goes through the per-game override layer (AzaharSettings.h):
// an azahar_nano key the game's override holds comes from the file.
std::string prop(const char* name, const char* def) {
    char v[PROPERTY_VALUE_MAX] = {};
    azahar_nano::settings::get(name, v, def);
    return v;
}

// The settings GammaOS is tuned and tested with on a console model, read from the test consoles
// on 2026-12-11 ("" = unset, the core's own default). They are what a new install starts with
// and what Reset to Defaults goes back to, whatever the vendor image of the day says, and what
// the one-time move (migrateModelOnce) sets. A row marked as the player's choice (the look,
// the controls, the notices) is a default only: the move leaves what the player has.
// Property rows are persist.gammaos.azahar_nano.<name>, config rows config.ini's Section/key.
struct ModelValue {
    const char* name;
    const char* value;
    bool choice;
};
struct ModelSetup {
    const char* model;   // ro.product.vendor.model
    int move;            // the number persist.gammaos.azahar_nano.migrated holds once moved
    const ModelValue* props;
    size_t propCount;
    const ModelValue* config;
    size_t configCount;
};
constexpr ModelValue kDuoLiteProps[] = {
    {"async_gpu", "", false},
    {"async_gpu_chain_copy", "", false},
    {"async_small", "", false},
    {"backend", "drm", false},
    {"build_order", "lifo", false},
    {"compile_burst", "", false},
    {"cover_skip", "", false},
    {"dead_work", "", false},
    {"dead_work_edge", "", false},
    {"drm_blocking", "0", false},
    {"drm_core_extra", "", false},
    {"drm_core_tight", "0", false},
    {"drm_deadline", "1", false},
    {"drm_fifo", "0", false},
    {"drm_nofence", "0", false},
    {"drm_postflip_us", "0", false},
    {"drm_upright", "1", false},
    {"drm_waitfence", "1", false},
    {"dynres", "1", false},
    {"eye_scan_skip", "", false},
    {"fallback_budget", "", false},
    {"fold_clears", "", false},
    {"frame_hold", "", false},
    {"frameskip", "", false},
    {"frameskip_blend", "", false},
    {"fs_grid", "", false},
    {"fs_mediump", "1", false},
    {"gpl", "", false},
    {"gpu_driver", "gammaos-turnip-adreno-610", false},
    {"gpu_split", "", false},
    {"hold_incomplete", "6", false},
    {"hybrid", "1", false},
    {"jit_save_bg", "1", false},
    {"jit_unsafe", "0", false},
    {"jit_warmup", "", false},
    {"light_max", "", false},
    {"light_skip", "", false},
    {"lut_ssbo", "0", false},
    {"nce", "", false},
    {"no_shadow_map", "", false},
    {"pace_offset", "1", false},
    {"pipe_noopt", "0", false},
    {"pipe_workers", "2", false},
    {"render_scale_bottom", "100", false},
    {"render_scale_top", "100", false},
    {"resolution_factor", "1.5", false},
    {"same_panel", "1", false},
    {"shadow_gather", "1", false},
    {"stereo_skip", "0", false},
    {"stream_cached", "", false},
    {"tick_wait", "", false},
    {"tweaks", "1", false},
    {"uber_strip", "0", false},
    {"ubwc", "0", false},
    {"vertex_depth", "", false},
    {"vs_trace", "", false},
    {"vtx_cache", "", false}};
constexpr ModelValue kDuoLiteConfig[] = {
    {"Audio/enable_audio_stretching", "true", true},
    {"Audio/enable_realtime_audio", "true", true},
    {"Camera/camera_inner_name", "blank", true},
    {"Camera/camera_outer_left_name", "blank", true},
    {"Camera/camera_outer_right_name", "blank", true},
    {"Core/gammaos_adaptive_clock", "true", false},
    {"Layout/layout_option", "1", true},
    {"Renderer/async_shader_compilation", "true", false},
    {"Renderer/disable_right_eye_render", "true", false},
    {"Renderer/filter_mode", "true", true},
    {"Renderer/frame_limit", "100", false},
    {"Renderer/gammaos_scaled_screens", "0", false},
    {"Renderer/resolution_factor", "1.5", false},
    {"Renderer/texture_sampling", "0", false},
    {"Renderer/use_disk_shader_cache", "true", false},
    {"Renderer/use_hw_shader", "true", false},
    {"Renderer/use_skip_duplicate_frames", "true", false},
    {"System/is_new_3ds", "true", false}};
constexpr ModelValue kDsPlusProps[] = {
    {"async_gpu", "3", false},
    {"async_gpu_chain_copy", "", false},
    {"async_small", "", false},
    {"backend", "drm", false},
    {"build_order", "", false},
    {"compile_burst", "", false},
    {"compile_notice", "1", true},
    {"cover_skip", "", false},
    {"dead_work", "", false},
    {"dead_work_edge", "", false},
    {"drm_blocking", "", false},
    {"drm_core_extra", "", false},
    {"drm_core_tight", "", false},
    {"drm_deadline", "", false},
    {"drm_fifo", "", false},
    {"drm_nofence", "", false},
    {"drm_postflip_us", "", false},
    {"drm_upright", "", false},
    {"drm_waitfence", "", false},
    {"dynres", "0", false},
    {"eye_scan_skip", "", false},
    {"fallback_budget", "", false},
    {"fold_clears", "", false},
    {"fps_counter", "0", true},
    {"frame_hold", "", false},
    {"frameskip", "", false},
    {"frameskip_blend", "", false},
    {"fs_grid", "", false},
    {"fs_mediump", "1", false},
    {"gpl", "", false},
    {"gpu_driver", "", false},
    {"gpu_split", "", false},
    {"hold_incomplete", "", false},
    {"hybrid", "1", false},
    {"jit_save_bg", "", false},
    {"jit_unsafe", "", false},
    {"jit_warmup", "", false},
    {"lcd_bottom", "0", true},
    {"lcd_top", "0", true},
    {"light_max", "0", false},
    {"light_skip", "", false},
    {"lut_ssbo", "", false},
    {"mali_eds", "1", false},
    {"map_ff", "r2", true},
    {"map_zr", "none", true},
    {"nce", "1", false},
    {"nce_ns_per_kilotick", "3000", false},
    {"no_shadow_map", "", false},
    {"pace_offset", "", false},
    {"pipe_noopt", "", false},
    {"pipe_workers", "2", false},
    {"render_scale_bottom", "", false},
    {"render_scale_top", "", false},
    {"resolution_factor", "1", false},
    {"same_panel", "1", false},
    {"screen_aa", "0", true},
    {"shadow_gather", "", false},
    {"stereo_skip", "", false},
    {"stick_dpad_swap", "0", true},
    {"stream_cached", "", false},
    {"tick_wait", "", false},
    {"tweaks", "1", false},
    {"uber_strip", "", false},
    {"ubwc", "", false},
    {"vertex_depth", "", false},
    {"vs_bool_spec", "1", false},
    {"vs_trace", "2", false},
    {"vtx_cache", "", false}};
constexpr ModelValue kDsPlusConfig[] = {
    {"Audio/enable_audio_stretching", "true", true},
    {"Audio/enable_realtime_audio", "true", true},
    {"Camera/camera_inner_name", "blank", true},
    {"Camera/camera_outer_left_name", "blank", true},
    {"Camera/camera_outer_right_name", "blank", true},
    {"Core/cpu_clock_percentage", "100", false},
    {"Core/gammaos_adaptive_clock", "true", false},
    {"Layout/aspect_ratio", "0", true},
    {"Layout/layout_option", "1", true},
    {"Renderer/async_shader_compilation", "true", false},
    {"Renderer/delay_game_render_thread_us", "0", false},
    {"Renderer/disable_right_eye_render", "true", false},
    {"Renderer/filter_mode", "false", true},
    {"Renderer/gammaos_scaled_screens", "0", false},
    {"Renderer/resolution_factor", "1", false},
    {"Renderer/simulate_3ds_gpu_timings", "true", false},
    {"Renderer/use_disk_shader_cache", "true", false},
    {"Renderer/use_hw_shader", "true", false},
    {"Renderer/use_skip_duplicate_frames", "true", false},
    {"System/is_new_3ds", "false", false}};
constexpr ModelSetup kModelSetups[] = {
    {"Retroid Pocket Duo Lite", 1, kDuoLiteProps, std::size(kDuoLiteProps), kDuoLiteConfig, std::size(kDuoLiteConfig)},
    // (2: a console that ran azahar-nano 1.0.4 holds 1 without having been moved)
    {"RG DS Plus", 2, kDsPlusProps, std::size(kDsPlusProps), kDsPlusConfig, std::size(kDsPlusConfig)},
};

const ModelSetup* modelSetup() {
    static const ModelSetup* const found = []() -> const ModelSetup* {
        char model[PROPERTY_VALUE_MAX] = {};
        property_get("ro.product.vendor.model", model, "");
        for (const ModelSetup& m : kModelSetups)
            if (strcmp(m.model, model) == 0) return &m;
        return nullptr;
    }();
    return found;
}

// The model's value of a property (full name) or a config key, nullptr when it has none.
const char* modelPropDefault(const char* fullName) {
    const ModelSetup* m = modelSetup();
    const size_t n = strlen(azahar_nano::settings::kPrefix);
    if (!m || strncmp(fullName, azahar_nano::settings::kPrefix, n) != 0) return nullptr;
    for (size_t i = 0; i < m->propCount; i++)
        if (strcmp(m->props[i].name, fullName + n) == 0) return m->props[i].value;
    return nullptr;
}
const char* modelConfigDefault(const char* section, const char* key) {
    const ModelSetup* m = modelSetup();
    if (!m) return nullptr;
    const std::string name = std::string(section) + "/" + key;
    for (size_t i = 0; i < m->configCount; i++)
        if (name == m->config[i].name) return m->config[i].value;
    return nullptr;
}

// One-time move of a console to its model's settings, whatever it has now. A console could be
// left on an earlier bundled GPU driver by name (Reset to Defaults keeps the driver), and vendor
// images shipped values that differ from the tested ones (the Duo Lite's of 1.5.0 and 1.5.1
// turned the GPU thread off and the lighting skip on; the RG DS Plus started at 2x with the
// New 3DS mode on). Every engine and performance row takes the tested value, in the
// properties and, once the core is up, in config.ini (sMoveConfig, used after seedConfig).
// The same property rows of every per-game override are cleared, so each game follows the
// console's value again; a resolution chosen for one game stays.
// Done once: persist.gammaos.azahar_nano.migrated holds the number of the last move made.
static bool sMoveConfig = false;

// The setup of a pinned title (settings::isPinnedTitle) in its per-game override: native
// resolution, Dynamic Resolution off, frame skip on. A file that is not there is made with
// those three lines; in one that is, a line left empty takes the value, and with force
// (the one-time move) each of the three is set whatever it holds.
void pinTitleOverride(const std::string& path, uint64_t title, bool force) {
    static const std::pair<const char*, const char*> kPins[] = {
        {"Renderer/resolution_factor", "1"}, {"dynres", "0"}, {"frameskip", "1"}};
    std::vector<std::string> lines;
    {
        std::ifstream in(path);
        std::string line;
        while (in && std::getline(in, line)) lines.push_back(line);
    }
    bool changed = false;
    if (lines.empty()) {
        char id[32];
        snprintf(id, sizeof(id), "# title %016llX", (unsigned long long)title);
        lines = {"# azahar-nano per-game settings override. This file is the source of truth",
                 "# for this game while it exists; the global settings are not read.",
                 "# Section/key lines are config.ini keys, the others are frontend settings.", id};
        changed = true;
    }
    for (const auto& [key, value] : kPins) {
        const std::string head = std::string(key) + "=";
        bool found = false;
        for (std::string& line : lines) {
            if (line.compare(0, head.size(), head) != 0) continue;
            found = true;
            if ((force || line.size() == head.size()) && line != head + value) {
                line = head + value;
                changed = true;
            }
        }
        if (!found) {
            lines.push_back(head + value);
            changed = true;
        }
    }
    if (!changed) return;
    const std::string tmp = path + ".tmp";
    std::ofstream w(tmp, std::ios::trunc);
    for (const std::string& line : lines) w << line << "\n";
    w.close();
    if (w && rename(tmp.c_str(), path.c_str()) == 0) {
        chmod(path.c_str(), 0664);
        ALOGI("per-game override: the pinned setup of title %016llX written to %s%s",
              (unsigned long long)title, path.c_str(), force ? " (one-time move)" : "");
    } else {
        unlink(tmp.c_str());
    }
}
void migrateModelOnce(const std::string& dataDir) {
    constexpr const char* kDone = "persist.gammaos.azahar_nano.migrated";
    const ModelSetup* setup = modelSetup();
    if (!setup) return;
    char done[PROPERTY_VALUE_MAX] = {};
    property_get(kDone, done, "0");
    if (atoi(done) >= setup->move) return;
    std::vector<std::pair<std::string, std::string>> kValues;
    for (size_t i = 0; i < setup->propCount; i++) {
        if (!setup->props[i].choice) kValues.emplace_back(setup->props[i].name, setup->props[i].value);
    }
    for (const auto& [key, value] : kValues) {
        property_set((std::string("persist.gammaos.azahar_nano.") + key).c_str(), value.c_str());
    }
    int files = 0;
    const std::string dir = dataDir + "/overrides";
    if (DIR* d = opendir(dir.c_str())) {
        while (const dirent* e = readdir(d)) {
            const std::string name = e->d_name;
            if (name.size() < 5 || name.compare(name.size() - 4, 4, ".cfg") != 0) continue;
            const std::string path = dir + "/" + name;
            std::ifstream in(path);
            if (!in) continue;
            std::string line, out;
            bool changed = false;
            while (std::getline(in, line)) {
                for (const auto& [key, value] : kValues) {
                    const std::string head = key + "=";
                    if (line.compare(0, head.size(), head) == 0 && line.size() > head.size()) {
                        line = head;
                        changed = true;
                    }
                }
                out += line + "\n";
            }
            in.close();
            if (!changed) continue;
            const std::string tmp = path + ".tmp";
            std::ofstream w(tmp, std::ios::trunc);
            w << out;
            w.close();
            if (w && rename(tmp.c_str(), path.c_str()) == 0) files++;
            else unlink(tmp.c_str());
        }
        closedir(d);
    }
    // (the pinned titles' overrides get their setup back, whatever they held)
    for (uint64_t title : azahar_nano::settings::pinnedTitles()) {
        const std::string pinned = azahar_nano::settings::findForTitle(dir, title);
        if (!pinned.empty()) pinTitleOverride(pinned, title, true);
    }
    sMoveConfig = true;
    property_set(kDone, std::to_string(setup->move).c_str());
    ALOGI("settings moved to the tested values of the %s, once (%zu settings); %d per-game overrides "
          "cleared of them", setup->model, kValues.size(), files);
}

// The Fast Forward Speed (persist.gammaos.azahar_nano.ff_speed, per game like the other rows):
// a percentage of full speed from 110 to 500, 0 or empty for as fast as the device goes. Given
// to the core as the frame limit of the fast forward that runs; anything else is uncapped.
int fastForwardSpeed() {
    const std::string v = prop("persist.gammaos.azahar_nano.ff_speed", "0");
    char* end = nullptr;
    const long pct = strtol(v.c_str(), &end, 10);
    if (end == v.c_str() || *end != '\0' || pct < 110 || pct > 500) return 0;
    return (int)pct;
}

// Mute in Fast Forward (the Hotkeys page): the core fades the sound out while fast forward runs.
void applyFastForwardMute() {
    if (gCore.set_tweak)
        gCore.set_tweak("ff_mute", prop("persist.gammaos.azahar_nano.ff_mute", "0") == "1" ? 1 : 0);
}
void applyFastForwardSpeed() {
    if (!sFastForward.load() || !gCore.set_temporary_frame_limit) return;
    const int pct = fastForwardSpeed();
    gCore.set_temporary_frame_limit(pct);
    ALOGI("fast forward speed %s", pct ? (std::to_string(pct) + "%").c_str() : "uncapped");
}

// A frontend kill switch (persist.gammaos.azahar_nano.<key>, no menu row): the runtime-only
// sys.gammaos.azahar_nano.<key> wins while it is set, so a test flips it without touching the
// user's settings, as the core reads its own switches; else the persisted one through prop().
std::string switchProp(const char* key, const char* def) {
    const std::string runtime = prop((std::string("sys.gammaos.azahar_nano.") + key).c_str(), "");
    if (!runtime.empty()) return runtime;
    return prop((std::string(azahar_nano::settings::kPrefix) + key).c_str(), def);
}

// A config.ini value as the running game sees it: the per-game override first, then the
// file. seedConfig and the override snapshot read the file itself (configValue).
std::string configGet(const char* section, const char* key) {
    std::string v;
    if (azahar_nano::settings::configLookup(section, key, &v)) return v;
    return configValue(gUserDir, section, key);
}

// The core's default for a config.ini key (what it runs with when the file and the override
// leave the key empty), "" when the core does not say (an older core, or a key it never read).
std::string configDefault(const char* section, const char* key) {
    if (!gCore.config_default) return "";
    char buf[256] = {};
    return gCore.config_default(section, key, buf, sizeof(buf)) >= 0 ? std::string(buf) : "";
}

// A config value as the running game sees it: configGet, else the core's default.
std::string configEffective(const char* section, const char* key) {
    std::string v = configGet(section, key);
    return v.empty() ? configDefault(section, key) : v;
}

// A config value the way the core's integer reader takes it (strtol with any base prefix, def
// for text that is no number), so the frontend's reading of a hand edit matches the core's.
long coreInteger(const std::string& v, long def) {
    char* end = nullptr;
    const long n = strtol(v.c_str(), &end, 0);
    return end != v.c_str() ? n : def;
}

// The 3DS screen a panel shows on its own (0 top, 1 bottom), or -1 for a panel that shows both:
// the core's own layout, both keys read as its integer reader reads them. The primary window
// shows the top screen alone in the single screen layout (1; the core's default is Large Screen,
// 2); the secondary one follows secondary_display_layout the way AndroidSecondaryLayout
// (framebuffer_layout.cpp) does, where None and every value it does not name fall back to the
// opposite screen. The core does not read swap_screen, so neither does this.
int panelScreen(int panel) {
    if (panel == 0) return coreInteger(configEffective("Layout", "layout_option"), 2) == 1 ? 0 : -1;
    switch (coreInteger(configEffective("Layout", "secondary_display_layout"), 0)) {
    case 1: return 0;                            // Top Screen Only
    case 3: case 5: case 6: case 7: return -1;   // Side by Side, Original, Hybrid, Large Screen
    default: return 1;                           // Bottom Screen Only, Opposite Screen, None
    }
}

double configuredScale();

// True when 3DS screen s (0 top, 1 bottom) renders at the resolution factor: the twin of the
// core's RendererBase::GetScreenScales (same key, same default, the core's switch through its
// capability bit). A core without per-screen resolution renders both at the factor, and so does
// one below 1x: a lower resolution is for speed, so it applies to both screens.
bool screenFollowsResolution(int s) {
    if (!(sCaps & AZN_CAP_SCALED_SCREENS)) return true;
    const double n = configuredScale();
    if (n > 0.0 && n < 1.0) return true;
    const long mode = coreInteger(configEffective("Renderer", "gammaos_scaled_screens"), 0);
    if (mode == 2) return true;
    return mode == 1 ? s == 1 : s == 0;   // 0 and anything unknown: the top screen
}

// The scale the core renders a resolution_factor text at, before the per-screen choice, fast
// forward and Dynamic Resolution: the core's own parse and switches (azn_scale_for_value), 0 for
// Auto. An older core reads the text as a whole number (its default 1x for text that is no
// number); a negative value counts as Auto here, which leaves the panels at full size.
double scaleForText(const std::string& v) {
    if (gCore.scale_for_value) return gCore.scale_for_value(v.c_str());
    const long n = coreInteger(v, 1);
    return n < 0 ? 0.0 : (double)std::min<long>(n, 18);
}

// The same for the configured value the running game sees (override, config.ini, default).
double configuredScale() {
    return scaleForText(configEffective("Renderer", "resolution_factor"));
}

// Dynamic Resolution steps in halves (3x, 2.5x, 2x, 1.5x, 1x): the core renders quarter steps
// (AZN_CAP_FRACTIONAL_SCALE) and takes a live scale (azn_set_resolution_scale), and dynres_mid
// (sys. or persist., switchProp) is not 0. Without it the steps are whole ones.
bool dynResMidRung() {
    return (sCaps & AZN_CAP_FRACTIONAL_SCALE) && gCore.set_resolution_scale != nullptr &&
           switchProp("dynres_mid", "1") != "0";
}

// A scale for the log ("1.5x", "3x"; 0 is Auto).
std::string fmtScale(double s) {
    if (s <= 0.0) return "Auto";
    char b[32];
    snprintf(b, sizeof(b), "%gx", s);
    return b;
}

// The screen shader a 3DS screen is presented with: the user's own; else Sharp Bilinear while
// the screen is shown larger than it renders, because Dynamic Resolution lowered it (to 1.5x or
// 1x) or because only the other screen renders above 1x (Resolution Applies To); else none.
// Sharp Bilinear keeps the smaller image crisp where the panel or the present pass magnifies it
// (the Duo Lite bottom panel scans out at its full 1280x960, DrmWindows.cpp).
// native_screen_sharp=0 (sys. or persist., switchProp) keeps a screen held at 1x by Resolution
// Applies To on plain (Linear) filtering.
// A console that is not registered (gUnregistered) gets no LCD effect: where one is set, the
// screen is presented with Sharp Bilinear in its place, which only scales. (Not with none: a
// panel set up for an effect is scanned out from the shader pass's picture, and without the
// pass the Retroid Duo's bottom panel would need a plane upscale it cannot do, so the game
// never showed a frame.)
int effectiveLcdShader(int screen) {
    const int user = atoi(prop(screen == 0 ? "persist.gammaos.azahar_nano.lcd_top"
                                           : "persist.gammaos.azahar_nano.lcd_bottom", "0").c_str());
    if (user > 0) return gUnregistered.load() ? 6 : user;
    const bool lowered = gDynResLowered.load() && screenFollowsResolution(screen);
    const bool heldNative = switchProp("native_screen_sharp", "1") == "1" &&
                            !screenFollowsResolution(screen) && configuredScale() > 1.0;
    return lowered || heldNative ? 6 : 0;
}

// Serialises every switch of the screen shaders and the panels' LCD buffer sizes (the menu, the
// override hook, Dynamic Resolution and the lcd test hook run on different threads, and
// DrmWindows::setLcdOutput changes a panel's buffer size without a lock of its own).
std::mutex gScreenShaderMu;

// Screen AA as it is applied: the setting, off on a console that is not registered.
bool effectiveScreenAa() {
    return !gUnregistered.load() && prop("persist.gammaos.azahar_nano.screen_aa", "0") == "1";
}

// Both screens' shaders by that rule, through the overlay's action (which also switches the
// panel showing the screen to its LCD buffer size).
void applyScreenShaders() {
    static int shown[2] = {-1, -1};
    std::lock_guard<std::mutex> lk(gScreenShaderMu);
    if (!sOa.setLcdShader) return;
    int shader[2];
    for (int screen = 0; screen < 2; screen++) {
        shader[screen] = effectiveLcdShader(screen);
        sOa.setLcdShader(screen, shader[screen]);
    }
    if (shader[0] != shown[0] || shader[1] != shown[1]) {
        ALOGI("screen shaders: top %d bottom %d", shader[0], shader[1]);
        shown[0] = shader[0];
        shown[1] = shader[1];
    }
}

// The core lays the override's config.ini keys over config.ini whenever it loads its
// settings; hand it the current set (empty when no override is active).
// The renderer is always Vulkan: OpenGL ES draws nothing in the DRM session, so a stored choice
// of it (config.ini or a per-game override from an older build) would leave a black screen. The
// line goes last and wins over the override's own (the core keeps the last value of a key);
// config.ini and the override file are not rewritten.
constexpr const char* kRendererLine = "Renderer/graphics_api=2\n";

void pushConfigOverrides() {
    if (gCore.set_config_overrides) {
        std::string lines = azahar_nano::settings::overridesText();
        std::string stored;
        if (azahar_nano::settings::configLookup("Renderer", "graphics_api", &stored) && stored != "2") {
            ALOGW("per-game override asks for graphics_api %s: Vulkan is used", stored.c_str());
        }
        lines += kRendererLine;
        gCore.set_config_overrides(lines.c_str());
    }
}

// RG52 Mini: подключён ли HDMI (sysfs DRM, card*-HDMI-A-*/status) - как nanoHdmiConnected().
bool hdmiConnected() {
    DIR* d = opendir("/sys/class/drm");
    if (d == nullptr) return false;
    bool connected = false;
    while (dirent* e = readdir(d)) {
        if (strstr(e->d_name, "-HDMI-A-") == nullptr) continue;
        std::ifstream f(std::string("/sys/class/drm/") + e->d_name + "/status");
        std::string s;
        if (f >> s && s == "connected") {
            connected = true;
            break;
        }
    }
    closedir(d);
    return connected;
}

// Re-assert the user's clock policy (persist.gammaos.performance_mode) through the
// vendor setclock_* services, exactly like drastic-nano: the boot trigger can race
// or never fire when the home was stopped, and this session then ran on the
// powersave governor at 650 MHz (measured: 2-9 fps instead of 60).
void retriggerPowerProfile() {
    const std::string mode = prop("persist.gammaos.performance_mode", "max");
    // RG52 Mini: у rg52-perf.sh ещё режимы 3d_game и overclock со своими службами
    // setclock_<режим> (device/rg52mini/rg52-perf.rc); без них сеанс сбрасывал их на max.
    // 3d_game из меню убран, оставшееся значение rg52-perf.sh применяет как stock.
    const char* svc = mode == "stock" ? "setclock_stock"
                    : mode == "powersave" ? "setclock_powersave"
                    : mode == "3d_game" ? "setclock_3d_game"
                    : mode == "overclock" ? "setclock_overclock" : "setclock_max";
    property_set("ctl.start", svc);
    ALOGI("power profile %s (mode=%s)", svc, mode.c_str());
}

// First run: the private root has no config.ini yet. Seed the two values a
// dual-panel handheld needs (the top window shows the top screen only; the bottom
// panel gets the secondary layout by default) and a 2x internal resolution.
static bool copyFileTo(const std::string& from, const std::string& to) {
    const int in = open(from.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0) return false;
    const std::string tmp = to + ".part";
    const int out = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0664);
    if (out < 0) { close(in); return false; }
    char buf[1 << 16];
    bool ok = true;
    for (;;) {
        const ssize_t n = read(in, buf, sizeof(buf));
        if (n < 0) { ok = false; break; }
        if (n == 0) break;
        for (ssize_t off = 0; off < n;) {
            const ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w <= 0) { ok = false; break; }
            off += w;
        }
        if (!ok) break;
    }
    if (fsync(out) != 0) ok = false;
    close(in);
    close(out);
    if (!ok || rename(tmp.c_str(), to.c_str()) != 0) { unlink(tmp.c_str()); return false; }
    // Keep the original time so newer/older comparisons stay meaningful.
    struct stat st{};
    if (stat(from.c_str(), &st) == 0) {
        struct timespec ts[2] = {st.st_atim, st.st_mtim};
        utimensat(AT_FDCWD, to.c_str(), ts, 0);
    }
    return true;
}

// Earlier builds handed the core the user folder as a bare absolute path, which
// its file layer resolves under the private root: saves, save states and cheats
// landed in <private><dataDir>/ instead of <dataDir>/. Move anything stranded
// there into the real folder. A file that already exists in the user folder is
// kept unless the stranded copy is newer; then the old one is kept beside it as
// <name>.bak so nothing is ever lost. Returns the number of files moved.
static int moveTree(const std::string& from, const std::string& to) {
    int moved = 0;
    DIR* d = opendir(from.c_str());
    if (!d) return 0;
    nano_storage::mkdirsMedia(to);
    while (dirent* e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        const std::string src = from + "/" + e->d_name;
        const std::string dst = to + "/" + e->d_name;
        struct stat ss{};
        if (lstat(src.c_str(), &ss) != 0) continue;
        if (S_ISDIR(ss.st_mode)) {
            moved += moveTree(src, dst);
            rmdir(src.c_str());   // only succeeds once emptied
            continue;
        }
        if (!S_ISREG(ss.st_mode)) continue;
        struct stat ds{};
        if (stat(dst.c_str(), &ds) == 0) {
            if (ds.st_mtime >= ss.st_mtime) {
                // The user folder copy is as new or newer: keep it, park ours.
                const std::string park = src + ".stale";
                rename(src.c_str(), park.c_str());
                continue;
            }
            const std::string bak = dst + ".bak";
            if (!copyFileTo(dst, bak)) {
                ALOGE("migrate: cannot back up %s, leaving %s in place", dst.c_str(), src.c_str());
                continue;
            }
        }
        // rename() fails across filesystems (/data -> sdcard FUSE): copy then unlink.
        if (rename(src.c_str(), dst.c_str()) != 0) {
            if (!copyFileTo(src, dst)) {
                ALOGE("migrate: copy %s -> %s failed", src.c_str(), dst.c_str());
                continue;
            }
            unlink(src.c_str());
        }
        ALOGI("migrate: %s -> %s", src.c_str(), dst.c_str());
        moved++;
    }
    closedir(d);
    return moved;
}

// The data folder must not live inside a ROM folder (<volume>/ROMs/<system>/...): the
// emulator's tree (sdmc, states, cheats, dumps, mods) would sit among the games and be
// scanned, copied and deleted with them. When the setting points there, its contents move
// to the default folder (newer copy wins, the other is kept as .bak), the setting is
// cleared and the default folder is used from now on. Returns the folder to use.
static std::string relocateDataFromRomFolder(const std::string& dataDir) {
    const std::string def = nano_storage::directPath(kDataDirDefault);
    std::string p = dataDir;
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    auto lower = [](std::string s) { for (char& c : s) c = (char)tolower((unsigned char)c); return s; };
    const std::string lp = lower(p);
    const bool inRomFolder = lp.find("/roms/") != std::string::npos;
    if (!inRomFolder || p == def) return dataDir;
    struct stat st{};
    const bool hasTree = stat((p + "/sdmc").c_str(), &st) == 0 || stat((p + "/states").c_str(), &st) == 0 ||
                         stat((p + "/cheats").c_str(), &st) == 0;
    int moved = 0;
    if (hasTree) {
        nano_storage::mkdirsMedia(def);   // the destination tree is built under it as the files move
        // the user folder's own subfolders go to their place in the default folder
        for (const char* sub : {"sdmc", "states", "cheats", "dump", "load", "overrides", "gpu_drivers", "mods"}) {
            const std::string from = p + "/" + sub;
            if (stat(from.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
            moved += moveTree(from, def + "/" + sub);
            rmdir(from.c_str());
        }
        // private root material an old test layout left there (the private root has its own
        // copies) is parked under legacy/ rather than deleted: nothing of the user's is lost
        for (const char* sub : {"nand", "sysdata", "config", "shaders", "log"}) {
            const std::string from = p + "/" + sub;
            if (stat(from.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
            nano_storage::mkdirsMedia(def + "/legacy");
            moved += moveTree(from, def + "/legacy/" + sub);
            rmdir(from.c_str());
        }
    }
    property_set("persist.gammaos.azahar.data_dir", "");
    ALOGW("data folder %s is inside a ROM folder: %d file(s) moved to %s, setting cleared", p.c_str(), moved,
          def.c_str());
    return def;
}

// configured is the folder as the setting names it (the form those builds handed the core),
// dataDir the path it is opened through.
static void migrateStrandedUserFolder(const std::string& userDir, const std::string& configured,
                                      const std::string& dataDir) {
    if (configured.empty() || configured[0] != '/') return;
    std::string root = userDir;
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    const std::string stranded = root + configured;   // e.g. /data/system/azahar-nano/sdcard/ROMs/3ds
    struct stat st{};
    if (stat(stranded.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return;
    const int n = moveTree(stranded, dataDir);
    // Remove the now empty chain up to the private root.
    for (std::string p = stranded; p.size() > root.size(); p = p.substr(0, p.find_last_of('/'))) {
        if (rmdir(p.c_str()) != 0) break;
    }
    ALOGI("migrate: %d file(s) from %s into %s", n, stranded.c_str(), dataDir.c_str());
}

// The files this process (root) wrote under internal storage, the core's saves and states
// included, get the media_rw ownership the FUSE daemon expects, so the user's apps and a
// later Android session see them. Only what root made is touched: the files MediaProvider
// owns stay as they are. Symlinks are not followed. A no-op outside /data/media.
//
// The group must be able to write as well: file managers, MTP and sync apps reach these
// folders as members of media_rw, and the core makes its folders without group write (the
// title and save folders under sdmc/, states/, cheats/, load/mods). Such a folder could be
// read but nothing could be copied into it or deleted from it. Whatever lacks the group's
// rights gets them, whoever owns it; nothing else about it changes.
static void fixMediaTree(const std::string& dir) {
    if (dir.compare(0, 11, "/data/media") != 0) return;   // vfat/exfat SD cards have no owners
    struct stat st{};
    if (lstat(dir.c_str(), &st) != 0 || S_ISLNK(st.st_mode)) return;
    if (st.st_uid == 0 || st.st_gid != nano_storage::kMediaRwGid) {
        nano_storage::fixMediaOwner(dir);
    } else {
        const mode_t group = S_ISDIR(st.st_mode) ? 0070 : 0060;
        if ((st.st_mode & group) != group) {
            // (this service has no CAP_FOWNER: the mode of a file can only be set by its
            // owner, so it is root's for the moment and goes back to whose it was)
            lchown(dir.c_str(), 0, (gid_t)-1);
            chmod(dir.c_str(), (st.st_mode & 07777) | group);
            lchown(dir.c_str(), st.st_uid, st.st_gid);
        }
    }
    if (!S_ISDIR(st.st_mode)) return;
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        fixMediaTree(dir + "/" + e->d_name);
    }
    closedir(d);
}

// Before a slot is overwritten, keep the previous file under states/backup/ as
// <name>.<YYYYmmdd-HHMMSS>, the last kStateBackups per slot. A bad save (wrong
// scene, a crash mid-write) then never costs the player their only copy.
constexpr int kStateBackups = 5;
static std::string sStatesDir;

// The disk shader cache of one title: the files under <private root>/shaders/vulkan whose
// names begin with its title id (the driver's pipeline cache and the four lists of shaders
// and pipelines). A file the running core still has open goes on being written to by it and
// is gone with the game: the next start begins with an empty cache.
static std::string sShaderRoot;
static int clearShaderCache(uint64_t titleId) {
    if (sShaderRoot.empty() || titleId == 0) return 0;
    char tid[24];
    snprintf(tid, sizeof(tid), "%016llX", (unsigned long long)titleId);
    int gone = 0;
    for (const char* sub : {"/pipeline", "/transferable"}) {
        const std::string dir = sShaderRoot + sub;
        DIR* d = opendir(dir.c_str());
        if (!d) continue;
        while (dirent* e = readdir(d)) {
            if (strncmp(e->d_name, tid, 16) == 0 && unlink((dir + "/" + e->d_name).c_str()) == 0) gone++;
        }
        closedir(d);
    }
    return gone;
}
// A start that did not get through: the mark is written before the core reads the cache and
// taken away once the game has run for a while, or ended in the ordinary way. A mark found at
// a start means the start before it died on the way (a cache file cut short by a crash or a
// power cut stops the game at every start from then on): that title's cache is dropped and
// built again as the game is played.
static std::string sShaderStartMark;
static std::atomic<bool> sShaderStartMarked{false};
static void shaderStartBegin(uint64_t titleId) {
    if (sShaderRoot.empty() || titleId == 0) return;
    char tid[24];
    snprintf(tid, sizeof(tid), "%016llX", (unsigned long long)titleId);
    sShaderStartMark = sShaderRoot + "/" + tid + ".starting";
    if (access(sShaderStartMark.c_str(), F_OK) == 0) {
        const int gone = clearShaderCache(titleId);
        ALOGW("shader cache: the last start of %s did not get through, %d cache file(s) dropped", tid, gone);
    }
    const int fd = open(sShaderStartMark.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0664);
    if (fd >= 0) {
        close(fd);
        sShaderStartMarked = true;
    }
}
// A session that did not end in the ordinary way (the emulator died in play, or was killed):
// the mark below stays, with the number of such ends in a row. The second in a row drops the
// title's shader cache: a game that keeps dying may have a cache entry that takes it down each
// time the scene that needs it comes up, and players had no way out but to turn the cache off.
// Each such end also leaves a report in the user folder (crash-reports/), the newest five
// kept: the system's record of the crash, what the low memory killer did, and the end of the
// core's log of that session, so a report can be attached where the problem is described.
static std::string sSessionMark;
static std::string sPrivateRoot;   // (for the previous session's log, log/azahar_log.old.txt)
static std::string sSessionDataDir; // the user folder, where the reports go
static void writeCrashReport(const char* tid, int inARow) {
    if (sSessionDataDir.empty()) return;
    const std::string dir = sSessionDataDir + "/crash-reports";
    mkdir(dir.c_str(), 0775);
    char stamp[32];
    const time_t now = time(nullptr);
    struct tm tmv {};
    localtime_r(&now, &tmv);
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tmv);
    const std::string path = dir + "/" + stamp + "-" + tid + ".txt";
    FILE* out = fopen(path.c_str(), "we");
    if (!out) return;
    char core[PROPERTY_VALUE_MAX] = {}, model[PROPERTY_VALUE_MAX] = {}, build[PROPERTY_VALUE_MAX] = {};
    property_get("ro.product.model", model, "");
    property_get("ro.build.display.id", build, "");
    fprintf(out, "azahar-nano: the last session of title %s did not end in the ordinary way (%d in a row)\n", tid, inARow);
    fprintf(out, "written %s, console %s, system %s\n", stamp, model, build);
    auto section = [&](const char* title, const char* cmd) {
        fprintf(out, "\n==== %s ====\n", title);
        if (FILE* p = popen(cmd, "r")) {
            char line[1024];
            int n = 0;
            while (fgets(line, sizeof(line), p) && n++ < 600) fputs(line, out);
            pclose(p);
        }
    };
    section("the system's crash record", "logcat -d -b crash -t 300 2>/dev/null");
    section("low memory killer", "logcat -d -b main,system,kernel -t 4000 2>/dev/null | grep -i -E 'lowmemorykiller|lmkd|Out of memory|oom-kill' | tail -40");
    section("memory now", "grep -E 'MemTotal|MemAvailable|SwapTotal|SwapFree' /proc/meminfo; df -h /data 2>/dev/null | tail -1");
    {
        const std::string log = sPrivateRoot + "/log/azahar_log.old.txt";
        const std::string cmd = "tail -n 400 '" + log + "' 2>/dev/null";
        section("the end of the core's log of that session", cmd.c_str());
    }
    fclose(out);
    fixMediaTree(dir);
    // the newest five stay
    std::vector<std::string> names;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d))
            if (e->d_name[0] != '.') names.push_back(e->d_name);
        closedir(d);
    }
    std::sort(names.begin(), names.end());
    for (size_t i = 0; i + 5 < names.size(); i++) unlink((dir + "/" + names[i]).c_str());
    ALOGW("session: the last one of %s did not end in the ordinary way, report in %s", tid, path.c_str());
}
static void sessionBegin(uint64_t titleId) {
    if (sShaderRoot.empty() || titleId == 0) return;
    char tid[24];
    snprintf(tid, sizeof(tid), "%016llX", (unsigned long long)titleId);
    sSessionMark = sShaderRoot + "/" + tid + ".session";
    int inARow = 0;
    if (FILE* f = fopen(sSessionMark.c_str(), "re")) {
        if (fscanf(f, "%d", &inARow) != 1) inARow = 0;
        fclose(f);
        inARow++;
        writeCrashReport(tid, inARow);
        if (inARow >= 2) {
            const int gone = clearShaderCache(titleId);
            ALOGW("shader cache: %d sessions of %s in a row did not end in the ordinary way, %d cache file(s) dropped",
                  inARow, tid, gone);
            inARow = 0;
        }
    }
    if (FILE* f = fopen(sSessionMark.c_str(), "we")) {
        fprintf(f, "%d\n", inARow);
        fclose(f);
    }
}
static void sessionEnd() {
    if (!sSessionMark.empty()) unlink(sSessionMark.c_str());
}

static void shaderStartDone() {
    if (sShaderStartMarked.exchange(false)) unlink(sShaderStartMark.c_str());
}

static void backupStateSlot(int slot) {
    if (sStatesDir.empty() || slot <= 0) return;
    char suffix[16];
    snprintf(suffix, sizeof(suffix), ".%02d.cst", slot);
    const std::string backupDir = sStatesDir + "/backup";
    DIR* d = opendir(sStatesDir.c_str());
    if (!d) return;
    std::vector<std::string> slotFiles;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        if (n.size() > strlen(suffix) && n.compare(n.size() - strlen(suffix), strlen(suffix), suffix) == 0)
            slotFiles.push_back(n);
    }
    closedir(d);
    if (slotFiles.empty()) return;
    nano_storage::mkdirsMedia(backupDir);
    char stamp[32];
    const time_t now = time(nullptr);
    struct tm tmv{};
    localtime_r(&now, &tmv);
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tmv);
    for (const auto& n : slotFiles) {
        const std::string dst = backupDir + "/" + n + "." + stamp;
        if (copyFileTo(sStatesDir + "/" + n, dst)) {
            nano_storage::fixMediaOwner(dst);
            ALOGI("state backup: %s", dst.c_str());
        }
        else ALOGE("state backup of %s failed", n.c_str());
        // Prune: keep the newest kStateBackups for this file name.
        std::vector<std::string> olds;
        if (DIR* b = opendir(backupDir.c_str())) {
            while (dirent* e = readdir(b)) {
                const std::string bn = e->d_name;
                if (bn.rfind(n + ".", 0) == 0) olds.push_back(bn);
            }
            closedir(b);
        }
        std::sort(olds.begin(), olds.end());   // the stamp sorts by time
        for (size_t i = 0; i + kStateBackups < olds.size(); i++) unlink((backupDir + "/" + olds[i]).c_str());
    }
}

// The internal resolution a fresh config.ini starts at: the device's vendor default
// persist.gammaos.azahar_nano.resolution_factor (the Duo Lite ships 1.5x, which its 1080-line top
// panel shows at an exact 3x), else 2x. Read as the vendor set it, not through prop(): at seed time
// a per-game override is already loaded, and this is the global starting value, not a game's.
// Quarter steps from 0.25x to 10x (the core's live range); anything else gives 2x.
std::string defaultResolutionText() {
    char v[PROPERTY_VALUE_MAX] = {};
    property_get("persist.gammaos.azahar_nano.resolution_factor", v, "");
    char* end = nullptr;
    const double f = strtod(v, &end);
    if (v[0] == '\0' || end == v || *end != '\0' || !std::isfinite(f) || f < 0.25 || f > 10.0) {
        if (v[0] != '\0') {
            ALOGW("seed: vendor resolution_factor \"%s\" is not usable, starting at 2x", v);
        }
        return "2";
    }
    char out[16];
    snprintf(out, sizeof(out), "%g", std::lround(f * 4.0) / 4.0);
    return out;
}

// The values the frontend starts a config.ini with, where the core's own default does not suit a
// handheld (seedConfig) and what Reset to Defaults writes back:
// - Layout/layout_option 1: the top panel shows the top screen alone.
// - Renderer/resolution_factor: the device's default (defaultResolutionText).
// - Renderer/gammaos_scaled_screens 0: only the top screen renders at the resolution factor
//   unless the user picks the bottom one or both (Resolution Applies To); the bottom screen at
//   native 1x is a quarter of its pixels at 2x. Seeded so a per-game override snapshots a value.
// - no right-eye render (no 3D screen here) and background shader compilation.
// - skip duplicate frames, the disk shader cache, hardware vertex shaders, audio stretching,
//   realtime audio, the adaptive CPU clock and New 3DS mode on (the titles that use the extra CPU
//   power expect it on a device this fast).
// - the cameras blank (a black picture): the Android default "ndk" finds no camera on these
//   devices and falls back to the still image engine, whose file picker lives in the Java app
//   that nano does not have, so a title opening its camera (Ridge Racer 3D's photo mode) waited
//   forever.
// Every one stays switchable in the menu. "" for a key the frontend leaves to the core.
struct ConfigSeed {
    const char* section;
    const char* key;
    const char* value;   // nullptr: the device's resolution
};
constexpr ConfigSeed kConfigSeeds[] = {
    {"Layout", "layout_option", "1"},
    {"Renderer", "resolution_factor", nullptr},
    {"Renderer", "gammaos_scaled_screens", "0"},
    {"Renderer", "disable_right_eye_render", "true"},
    {"Renderer", "async_shader_compilation", "true"},
    {"Renderer", "use_skip_duplicate_frames", "true"},
    {"Renderer", "use_disk_shader_cache", "true"},
    {"Renderer", "use_hw_shader", "true"},
    {"Audio", "enable_audio_stretching", "true"},
    {"Audio", "enable_realtime_audio", "true"},
    {"Core", "gammaos_adaptive_clock", "true"},
    {"System", "is_new_3ds", "true"},
    {"Camera", "camera_outer_right_name", "blank"},
    {"Camera", "camera_outer_left_name", "blank"},
    {"Camera", "camera_inner_name", "blank"},
};

std::string seedValue(const ConfigSeed& sd) {
    if (const char* model = modelConfigDefault(sd.section, sd.key)) return model;
    // RG52 Mini: one screen and no touchscreen - the device gives the layout that shows both
    // 3DS screens at once and its internal resolution (Native, the owner's choice of
    // 19.10.2026: faster on the Mali-G52): ro.gammaos.azahar_nano.layout_option and
    // ro.gammaos.azahar_nano.resolution_factor.
    if (strcmp(sd.key, "layout_option") == 0 || strcmp(sd.key, "resolution_factor") == 0) {
        char v[PROPERTY_VALUE_MAX] = {};
        if (property_get((std::string("ro.gammaos.azahar_nano.") + sd.key).c_str(), v, "") > 0) return v;
    }
    return sd.value ? std::string(sd.value) : defaultResolutionText();
}

std::string seededDefault(const char* section, const char* key) {
    for (const ConfigSeed& sd : kConfigSeeds) {
        if (strcmp(sd.section, section) == 0 && strcmp(sd.key, key) == 0) return seedValue(sd);
    }
    if (const char* model = modelConfigDefault(section, key)) return model;
    return "";
}

void seedConfig(const std::string& userDir) {
    // The core writes a config.ini with empty (default) values on its first load,
    // so seed on empty values rather than on a missing file; a value the user set
    // is never touched.
    bool changed = false;
    for (const ConfigSeed& sd : kConfigSeeds) {
        if (!configValue(userDir, sd.section, sd.key).empty()) continue;
        const std::string v = seedValue(sd);
        writeGlobalConfig(sd.section, sd.key, v.c_str());
        if (strcmp(sd.key, "resolution_factor") == 0) {
            ALOGI("seed: internal resolution %sx (the device default)", v.c_str());
        }
        changed = true;
    }
    // (the model's rows that are not among the seeds above)
    if (const ModelSetup* setup = modelSetup()) {
        for (size_t i = 0; i < setup->configCount; i++) {
            const std::string name = setup->config[i].name;
            const size_t cut = name.find('/');
            const std::string sec = name.substr(0, cut), key = name.substr(cut + 1);
            if (!configValue(userDir, sec.c_str(), key.c_str()).empty()) continue;
            writeGlobalConfig(sec.c_str(), key.c_str(), setup->config[i].value);
            changed = true;
        }
    }
    if (changed) {
        ALOGI("seeded config.ini defaults in %s", userDir.c_str());
        gCore.reload_settings();
    }
}

// The value the system image gives a property (the build.prop files, read once, in the order
// init loads them: a later file wins), "" when none sets it. What Reset to Defaults puts a
// frontend setting back to: the device's own defaults live there (the Duo Lite's Dynamic
// Resolution, LCD shaders, renderer switches), not in the menu's rows.
std::string imagePropDefault(const char* name) {
    if (const char* model = modelPropDefault(name)) return model;
    static std::once_flag once;
    static std::map<std::string, std::string> values;
    std::call_once(once, [] {
        static const char* const kFiles[] = {
            "/system/etc/prop.default", "/system/build.prop", "/system_ext/etc/build.prop",
            "/vendor/default.prop", "/vendor/build.prop", "/vendor_dlkm/etc/build.prop",
            "/odm/etc/build.prop", "/vendor/odm/etc/build.prop", "/odm_dlkm/etc/build.prop",
            "/product/etc/build.prop",
        };
        for (const char* path : kFiles) {
            std::ifstream f(path);
            std::string line;
            while (std::getline(f, line)) {
                const size_t start = line.find_first_not_of(" \t");
                if (start == std::string::npos || line[start] == '#') continue;
                const size_t eq = line.find('=', start);
                if (eq == std::string::npos) continue;
                std::string k = line.substr(start, eq - start);
                while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
                if (k.rfind(azahar_nano::settings::kPrefix, 0) != 0) continue;
                std::string v = line.substr(eq + 1);
                while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
                values[k] = v;
            }
        }
    });
    const auto it = values.find(name);
    return it == values.end() ? "" : it->second;
}

// Core callbacks.
// A save state the core refused to load (the game runs on as it was): the HUD's "State not
// loaded" notice from this time.
std::atomic<int64_t> gStateFailSinceNs{0};
// ... and why, when the player can do something about it: 1 the state was made with New 3DS mode
// on (the game now runs with it off), 2 with it off; 3 it was made by an emulator core built on
// another Azahar (its layout differs, so it is refused); 0 any other reason
std::atomic<int> gStateFailWhy{0};
int64_t monoNs();
// The same notice says what a local wireless session does (Hud.cpp): 10 a console joined, 11 it
// left, 12 the link was lost, 13 "Not during netplay" (a state load or fast forward asked for),
// 14 this console joined the other's session, 15 the other console could not be reached.
// This console's name and the game's, as automatic sessions were told them (the Netplay page's
// row turns them on and off again with the same).
std::string sNetAutoName, sNetAutoGame;

void netNotice(int why) {
    ALOGI("netplay notice %d", why);
    gStateFailWhy.store(why);
    gStateFailSinceNs.store(monoNs());
}
// In a local wireless session, or hosting one: the game's time must run as the other console's.
bool netBusy();

bool onCoreError(void*, int result, const char* details) {
    ALOGE("core error %d: %s", result, details ? details : "");
    if (result == AZN_ERROR_SAVESTATE) {
        const std::string d = details ? details : "";
        gStateFailWhy.store(d.find("New 3DS mode on") != std::string::npos    ? 1
                            : d.find("New 3DS mode off") != std::string::npos ? 2
                            : d.find("another version of the emulator") != std::string::npos ? 3
                                                                              : 0);
        gStateFailSinceNs.store(monoNs());
    }
    if (result == AZN_NOTICE_GPU_HOLD) {
        gStateFailWhy.store(20);
        gStateFailSinceNs.store(monoNs());
    }
    // Keep running for recoverable errors; the user can exit from the menu.
    return result != AZN_ERROR_SYSTEM_FILES;
}
// Loading screen: set once the overlay is ready; the core reports shader
// cache progress from its load (before the first game frame).
azahar_nano::Overlay* gLoadOverlay = nullptr;
// Shows or hides the overlay's output on a panel: the DRM presenter switches the
// panel's source, the SurfaceFlinger backend shows or hides the overlay layer.
std::function<void(int panel, bool active)> gSetOverlayActive;
// How far the HUD's box reached down at its last frame (panel rows): sizes its strip buffer.
uint32_t sHudLastReach = 0;
std::atomic<bool> gLoadScreenOn{false};
// The game waits on shader compiles (no game frames): the stall screen is up. Shares the
// overlay plane with the loading screen and the menu.
std::atomic<bool> gStallScreenOn{false};
// The core is paused for a device sleep (the menu pause is overlay.isOpen()).
std::atomic<bool> gSleepPaused{false};
// The shortcuts a control asked for (NanoInput), done by the hooks' loop.
enum : int { kShortcutSave = 1, kShortcutLoad = 2, kShortcutLayout = 4 };
std::atomic<int> gShortcuts{0};
std::atomic<int64_t> gSavingSinceNs{0};   // a save state was requested at this time (HUD "Saving" notice)

// RG52 Mini: HDMI делит видеопорт со встроенным экраном, и вывод (DRM на встроенный экран или
// SurfaceFlinger на HDMI) выбирается при запуске. Вставили или вынули HDMI посреди игры - игра
// сохраняется в служебный слот, эмулятор перезапускается тем же процессом (exec: init, nano и
// прокладка AzaharSf видят тот же сеанс) и загружает слот уже на новом выводе.
constexpr int kHdmiSlot = 11;   // последний слот ядра (SaveStateSlotCount); в меню слоты 1..10
constexpr char kHdmiResumeEnv[] = "AZAHAR_NANO_HDMI_RESUME";
bool gHdmiWatch = false;        // сеанс следит за HDMI (общий порт)
bool gHdmiAtStart = false;      // HDMI при запуске - по нему выбран вывод
bool gHdmiResume = false;       // запуск после такого перезапуска: загрузить слот
bool gHdmiRestart = false;      // слот записан, после выхода ядра - exec

std::string hdmiSlotPath() {
    char name[40];
    snprintf(name, sizeof(name), "/%016llX.%02d.cst", (unsigned long long)gCheatTitleId, kHdmiSlot);
    return sStatesDir + name;
}

// Дескрипторы не переходят в новый образ (DRM, binder, ввод он открывает сам).
void restartForHdmi(const std::string& rom) {
    // Вынули HDMI: если HWC его так и не отпустил (видеопорт остался за «телевизором»,
    // встроенный экран чёрный - так бывает, когда разъём меняли, пока экраном владел DRM-вывод),
    // лечит служба устройства (ro.gammaos.hdmi_unplug_rescue, у RG52 rg52_hdmi_nano; когда HWC
    // справился сам, она выходит). Лечение действует, только пока экран ничей: старый вывод
    // уже закрыт, новый ещё не открыт.
    const std::string rescue = prop("ro.gammaos.hdmi_unplug_rescue", "");
    if (!gHostApp && !rescue.empty() && !hdmiConnected()) {
        const std::string state = "init.svc." + rescue;
        property_set("ctl.start", rescue.c_str());
        for (int i = 0; i < 20 && prop(state.c_str(), "") != "running"; i++) usleep(100 * 1000);
        for (int i = 0; i < 300 && prop(state.c_str(), "") == "running"; i++) usleep(100 * 1000);
        ALOGI("HDMI restart: %s finished", rescue.c_str());
    }
    ALOGI("HDMI restart: starting again on the new output");
    if (DIR* d = opendir("/proc/self/fd")) {
        while (dirent* e = readdir(d)) {
            const int fd = atoi(e->d_name);
            if (fd > 2 && fd != dirfd(d)) fcntl(fd, F_SETFD, FD_CLOEXEC);
        }
        closedir(d);
    }
    setenv(kHdmiResumeEnv, "1", 1);
    fflush(nullptr);
    execl("/proc/self/exe", "azahar-nano", rom.c_str(), (char*)nullptr);
    ALOGE("HDMI restart: exec failed: %s", strerror(errno));
}

bool shaderCacheRebuilding() {
    return gCore.shader_cache_rebuilding && gCore.shader_cache_rebuilding() != 0;
}

// What the user reads while shaders compile (English: the notice draws them in the system's
// language). A rebuilt cache (the emulator was updated or the cache did not match) is a one-off
// per game; otherwise these are shaders this game has not needed before.
const char* kRebuildNote =
    "This game's saved shaders no longer match the emulator (it was updated), "
    "so they are being rebuilt. This happens once per game.";
const char* kStartNote =
    "The game builds its first shaders as it starts; after a shader cache clear "
    "this takes longer. They are saved, so later starts are quick.";
const char* kFirstUseNote =
    "This scene needs shaders this game has not used before. "
    "They are saved, so this only happens the first time.";
const char* kPreparedNote = "Shaders this game used before are prepared up front.";

// The notice's panels (its overlay windows): the top one, and the bottom one where the notice
// draws there too.
void setNoticePanels(bool on) {
    if (!gSetOverlayActive) return;
    gSetOverlayActive(0, on);
    if (gLoadOverlay && gLoadOverlay->noticeOnBottom()) gSetOverlayActive(1, on);
    // A notice that leaves the panels keeps no full-panel buffers for the rest of the session
    // (the boot notice drew into the menu's windows: five buffers held until the menu's first close).
    if (!on && gLoadOverlay) gLoadOverlay->releaseSurfaces();
}
int64_t gLoadLastDrawNs = 0;

int64_t monoNs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

// A game that comes as a .cia file. The console installs such a file before it can be played,
// and so does the core: the first start installs it onto the emulated SD card with its progress
// on the screens, every later start boots the installed game at once (also when the file is a
// newer version than the one installed: that one is installed over it). Returns true with
// `rom` naming the file the core boots; false when there is nothing to run, after a notice
// that says why has been up for a few seconds.
bool romIsCia(const std::string& rom) {
    const size_t dot = rom.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = rom.substr(dot);
    for (char& c : ext) c = (char)tolower((unsigned char)c);
    return ext == ".cia" || ext == ".zcia";
}
void ciaNotice(const azahar_nano::Overlay::Notice& n, int holdMs) {
    if (!gLoadOverlay || !gSetOverlayActive) return;
    if (!gLoadScreenOn.exchange(true)) {
        gStallScreenOn = false;
        setNoticePanels(true);
    }
    const int64_t until = monoNs() + (int64_t)holdMs * 1000000LL;
    do {
        gLoadOverlay->renderNotice(n);
        if (holdMs > 0) usleep(100 * 1000);
    } while (monoNs() < until);
}
void ciaNoticeDone() {
    if (gLoadScreenOn.exchange(false)) setNoticePanels(false);
}
bool ciaGameToApp(std::string& rom) {
    using azahar_nano::MenuLang::T;
    const size_t slash = rom.find_last_of('/');
    const std::string file = slash == std::string::npos ? rom : rom.substr(slash + 1);
    auto fail = [&](const std::string& why, const std::string& note) {
        ALOGW("cia: %s is not started: %s", rom.c_str(), why.c_str());
        azahar_nano::Overlay::Notice n;
        n.title = "This game cannot be started";
        n.line = file;
        n.left = why;
        n.note = note;
        ciaNotice(n, 6000);
        ciaNoticeDone();
        return false;
    };
    if (!gCore.content_inspect || !gCore.content_install || !gCore.content_progress || !gCore.content_app_path)
        return fail(T("This version of the emulator does not install .cia games"), std::string());
    azn_content_info info{};
    const int seen = gCore.content_inspect(rom.c_str(), &info);
    if (seen != AZN_CONTENT_OK) return fail(azahar_nano::contentErrorText(seen), std::string());
    if (info.kind != AZN_CONTENT_GAME)
        return fail(T("This file is an update or DLC, not a game"),
                    T("Start the game it belongs to and install it there: Updates and DLC in the game's menu."));
    char path[1024] = {};
    uint32_t have = 0;
    if (gCore.content_app_path(info.title_id, path, sizeof(path), &have) > 0 && have >= info.version) {
        ALOGI("cia: %s is installed (version %u), booting %s", file.c_str(), have, path);
        rom = path;
        return true;
    }
    ALOGI("cia: installing %s (title %016llX version %u, %llu bytes)", file.c_str(),
          (unsigned long long)info.title_id, info.version, (unsigned long long)info.size);
    const int started = gCore.content_install(rom.c_str());
    if (started != AZN_CONTENT_OK) return fail(azahar_nano::contentErrorText(started), std::string());
    azn_content_progress p{};
    for (;;) {
        gCore.content_progress(&p);
        if (p.step == AZN_CONTENT_DONE) break;
        azahar_nano::Overlay::Notice n;
        n.title = "Installing game";
        n.line = file;
        n.frac = p.step == AZN_CONTENT_FINISHING ? 1.0f : p.total > 0 ? (float)((double)p.done / (double)p.total) : -1.0f;
        if (n.frac < 0.0f) n.sweep = (float)((monoNs() / 20000000LL) % 100) / 100.0f;
        n.left = T(p.step == AZN_CONTENT_INSTALLING ? "Installing"
                   : p.step == AZN_CONTENT_FINISHING ? "Finishing" : "Checking the file");
        if (p.total > 0 && p.step != AZN_CONTENT_FINISHING)
            n.right = std::to_string((int)((double)p.done * 100.0 / (double)p.total)) + "%";
        n.note = T("A game that comes as a .cia file is installed onto the emulated SD card the first time it is "
                   "started. Later starts are quick, and the .cia file is not needed any more.");
        ciaNotice(n, 0);
        usleep(50 * 1000);
    }
    if (p.error != AZN_CONTENT_OK) return fail(azahar_nano::contentErrorText(p.error), std::string());
    if (gCore.content_app_path(info.title_id, path, sizeof(path), &have) <= 0)
        return fail(azahar_nano::contentErrorText(AZN_CONTENT_NOT_INSTALLED), std::string());
    ciaNoticeDone();
    ALOGI("cia: %s installed, booting %s", file.c_str(), path);
    rom = path;
    return true;
}

void onLoadProgress(void*, int stage, int progress, int max) {
    if (stage == AZN_LOAD_COMPLETE || (progress % 50) == 0) {
        ALOGI("shader cache stage %d %d/%d", stage, progress, max);
    }
    if (!gLoadOverlay || !gSetOverlayActive) return;
    if (stage == AZN_LOAD_COMPLETE) {
        if (gLoadScreenOn.exchange(false)) {
            setNoticePanels(false);
            ALOGI("loading screen closed");
        }
        return;
    }
    // Only worth showing when there is real work (a long pipeline build list).
    if (max < 20) return;
    const int64_t now = monoNs();
    const bool last = progress + 1 >= max;
    if (gLoadScreenOn && !last && now - gLoadLastDrawNs < 50000000LL) return;
    gLoadLastDrawNs = now;
    const bool rebuild = shaderCacheRebuilding();
    azahar_nano::Overlay::Notice n;
    n.title = rebuild ? "Rebuilding shader cache" : stage == AZN_LOAD_BUILD ? "Preparing shaders" : "Loading shader cache";
    n.line = azahar_nano::MenuLang::T(kPreparedNote);
    n.frac = max > 0 ? (float)(progress + 1) / (float)max : -1.0f;
    n.left = azahar_nano::MenuLang::F("%d of %d", progress + 1, max);
    n.note = azahar_nano::MenuLang::T(rebuild ? kRebuildNote : "They are saved, so later starts are quick.");
    n.skip = gCore.skip_preload != nullptr;
    if (!gLoadScreenOn.exchange(true)) {
        gStallScreenOn = false;   // the loading screen takes the plane over
        setNoticePanels(true);
        ALOGI("loading screen open (stage %d, %d items, rebuild %d)", stage, max, rebuild);
    }
    gLoadOverlay->renderNotice(n);
}
void onShutdown(void*, int result) {
    ALOGI("core shutdown request %d", result);
}
bool onMicPermission(void*) {
    return true;
}
void onLog(void*, int level, const char* cls, const char* msg) {
    __android_log_print(level >= 4 ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, "azahar-core",
                        "[%s] %s", cls ? cls : "", msg ? msg : "");
}

} // namespace

// Dynamic Resolution's waits, in seconds: before a lowered step first tries the one above, how
// long a step on trial has to hold, and how soon after that the next one up is tried.
constexpr int kDynResFirstTryS = 60;
constexpr int kDynResHoldS = 10;
constexpr int kDynResNextUpS = 5;

static DynRes sDynRes;   // touched by the perf thread only

// Runs the current rung: no live value on the top rung (the configured resolution itself, so a
// later settings change applies at once), and the screen shaders by the rule
// (effectiveLcdShader: the user's own stay, a lowered screen without one gets Sharp Bilinear,
// which keeps the smaller image crisp on the panel; Screen AA follows its own setting).
static void dynResApply(DynRes& d) {
    const double s = d.rungs[d.rung];
    if (gCore.set_resolution_scale) gCore.set_resolution_scale(d.rung == 0 ? 0.0f : (float)s);
    else gCore.set_resolution((int)s);
    gDynResLowered = d.rung > 0;
    applyScreenShaders();
}

// A tenth of a second of Dynamic Resolution: the quick way down. The emulation speed and the
// GPU's share over the last three tenths, from the core's counters (emulated vertical blanks,
// GPU time): five readings in a row under 90% speed with the GPU hard at work (half a second
// and more of a GPU that cannot keep up) step down without waiting for the one-second
// statistics. A slow stretch with an idle GPU is loading or the CPU, not the resolution.
static void dynResFast() {
    DynRes& d = sDynRes;
    if (!gCore.gpu_busy_us || !gCore.vblank_count) return;
    static uint64_t sBusy[4] = {}, sBlanks[4] = {};
    static int64_t sAtNs[4] = {};
    static uint64_t sLeftOut[4] = {};
    static int sHead = 0;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const int64_t nowNs = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
    const uint64_t busyNow = gCore.gpu_busy_us();
    const uint64_t blanksNow = gCore.vblank_count();
    const int oldest = (sHead + 1) % 4;   // three samples back
    const uint64_t busyWas = sBusy[oldest], blanksWas = sBlanks[oldest];
    const int64_t wasNs = sAtNs[oldest];
    sHead = (sHead + 1) % 4;
    sBusy[sHead] = busyNow;
    sBlanks[sHead] = blanksNow;
    const uint64_t leftNow = gCore.images_left_out ? gCore.images_left_out() : 0;
    const uint64_t leftWas = sLeftOut[oldest];
    sLeftOut[sHead] = leftNow;
    sAtNs[sHead] = nowNs;
    if (!d.on || d.rung + 1 >= d.rungs.size() || wasNs == 0 || busyNow <= busyWas ||
        blanksNow < blanksWas) {
        d.fastBusy = 0;
        return;
    }
    if (d.fastSettle > 0) {
        d.fastSettle--;
        d.fastBusy = 0;
        return;
    }
    const int pending = gCore.compiles_pending ? gCore.compiles_pending() : 0;
    if (gDynResSettle > 0 || d.menuOpen || sFastForward || gLoadScreenOn || pending > 0) {
        d.fastBusy = 0;
        return;
    }
    constexpr double k3dsBlanksPerS = 268111856.0 / 4481136.0;
    const double wallS = (double)(nowNs - wasNs) / 1e9;
    const double share = std::min(1.0, (double)(busyNow - busyWas) / 1e6 / wallS);
    const double speed = (double)(blanksNow - blanksWas) / (wallS * k3dsBlanksPerS);
    // (under 40% is a stall, shaders being built or a scene loading, not a resolution a step
    // too high: that costs 10 to 40%)
    // Pictures left out at the display with the GPU hard at work count like a slow game: the
    // game holds its speed then while a third or more of its pictures never show (Kirby:
    // Planet Robobot at 3x showed 20 a second at full speed, and nothing stepped down).
    const double leftPerS = leftNow >= leftWas ? (double)(leftNow - leftWas) / wallS : 0.0;
    const bool slow = speed >= 0.40 && speed < 0.90;
    const bool dropping = speed >= 0.40 && leftPerS >= 8.0;
    d.fastBusy = (slow || dropping) && share >= 0.80 ? d.fastBusy + 1 : 0;
    if (d.fastBusy < 5) return;
    const size_t below = d.rung + 1;
    d.backoff[below] = d.probing ? std::min(d.backoff[below] * 2, 300) : kDynResFirstTryS;
    const double from = d.rungs[d.rung];
    d.rung = below;
    d.probing = false;
    d.slowSecs = 0;
    d.nearSecs = 0;
    d.heldSecs = 0;
    d.steadySecs = 0;
    d.settle = 1;
    d.fastBusy = 0;
    d.fastSettle = 8;
    d.nextProbeS = ts.tv_sec + d.backoff[below];
    dynResApply(d);
    ALOGI("dynres: %.0f%% speed, %.0f pictures a second left out, with %.0f%% of the GPU in use at %s, down to %s (screen shaders "
          "kept, sharp bilinear where none), next try in %d s", speed * 100.0, leftPerS, share * 100.0,
          fmtScale(from).c_str(), fmtScale(d.rungs[d.rung]).c_str(), d.backoff[below]);
}

// One second of Dynamic Resolution (see DynRes).
static void dynResTick(double speed, bool menuOpen) {
    DynRes& d = sDynRes;
    d.menuOpen = menuOpen;
    // The share of the last second the host GPU worked for the emulator (-1 when the core does
    // not say or its timer is off).
    double busy = -1.0;
    if (gCore.gpu_busy_us) {
        static uint64_t sLastBusyUs = 0;
        static struct timespec sLastAt = {};
        struct timespec at;
        clock_gettime(CLOCK_MONOTONIC, &at);
        const uint64_t total = gCore.gpu_busy_us();
        const double wall = (at.tv_sec - sLastAt.tv_sec) + (at.tv_nsec - sLastAt.tv_nsec) / 1e9;
        if (sLastAt.tv_sec != 0 && wall > 0.2 && total > sLastBusyUs) {
            busy = std::clamp((total - sLastBusyUs) / 1e6 / wall, 0.0, 1.0);
        }
        sLastBusyUs = total;
        sLastAt = at;
    }
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const int64_t nowS = ts.tv_sec;
    // Test hook: sys.gammaos.azahar_nano.dynres_test_speed=<percent> stands in for the measured
    // speed (scripted checks of the ladder); empty = the real reading. Logged when it changes.
    {
        static std::string sLastTest;
        const std::string t = prop("sys.gammaos.azahar_nano.dynres_test_speed", "");
        char* end = nullptr;
        const double pct = t.empty() ? 0.0 : strtod(t.c_str(), &end);
        const bool valid = !t.empty() && end != t.c_str() && *end == '\0' && std::isfinite(pct);
        if (valid) speed = pct / 100.0;
        if (t != sLastTest) {
            if (valid) ALOGI("hook: Dynamic Resolution reads %g%% speed in place of the measured one", pct);
            else if (!t.empty()) ALOGW("hook: dynres_test_speed \"%s\" is not a number, ignored", t.c_str());
            else ALOGI("hook: Dynamic Resolution reads the measured speed again");
            sLastTest = t;
        }
    }
    // What the rungs are built for, as the running game sees it. The core clears its live value
    // when a settings reload changes either key, comparing the value before its switches (with
    // whole steps forced, 2.5 to 2 is a change there but the same 2x here), so any change of the
    // texts starts over as well: both sides then run the configured resolution.
    const std::string cfgText = configEffective("Renderer", "resolution_factor");
    const std::string screens = configEffective("Renderer", "gammaos_scaled_screens");
    const double cfg = scaleForText(cfgText);
    const bool scaleCall = gCore.set_resolution_scale != nullptr;
    // An older core takes whole factors 1..10 only (azn_set_resolution): it can be sent back to a
    // configured value only when that is one of them.
    const auto wholeCall = [](double s) {
        return gCore.set_resolution != nullptr && s >= 1.0 && s <= 10.0 && s == std::floor(s);
    };
    // sys.gammaos.azahar_nano.dynres=0|1 overrides the setting at run time (scripted measurements
    // at a fixed resolution); switchProp reads it before the persist one.
    const bool enabled = switchProp("dynres", "0") == "1";
    const bool on = enabled && cfg > 1.0 && (scaleCall || wholeCall(cfg));
    // Half steps or whole ones (dynres_mid can be flipped at run time, so the rungs follow it).
    const bool mid = on && dynResMidRung();
    const auto apply = [&] { dynResApply(d); };
    // Start over at the configured resolution: Dynamic Resolution turned on or off, the
    // resolution or the screens it applies to changed, the 1.5x rung came or went, or the
    // per-game override changed.
    const bool reset = gDynResReset.exchange(false);
    if (on != d.on || (on && d.rungs.empty()) || reset || cfg != d.cfg || cfgText != d.cfgText ||
        screens != d.screens || mid != d.mid) {
        if (d.rung > 0) {
            // The live value goes (the core may have cleared it at the settings reload already);
            // an older core gets the configured factor back when it can take it (a settings
            // reload restored it otherwise).
            if (scaleCall) gCore.set_resolution_scale(0.0f);
            else if (wholeCall(cfg)) gCore.set_resolution((int)cfg);
            gDynResLowered = false;
            applyScreenShaders();
            ALOGI("dynres: %s, back to the configured %s", !on ? "off" : "settings changed",
                  fmtScale(cfg).c_str());
        } else if (d.on && !on) {
            ALOGI("dynres: off%s", !enabled ? ""
                  : cfg <= 0.0 ? " (Auto resolution)"
                  : cfg <= 1.0 ? " (nothing to lower at the configured resolution)"
                               : " (the core cannot return to the configured resolution)");
        }
        const bool was = d.cfg >= 0.0;
        d = DynRes{};
        d.on = on;
        d.mid = mid;
        d.cfg = cfg;
        d.cfgText = cfgText;
        d.screens = screens;
        if (!on) return;
        // The configured scale, then every half (or whole) step below it down to 1x.
        d.rungs.push_back(cfg);
        {
            const double step = mid ? 0.5 : 1.0;
            double r = std::ceil(cfg / step) * step - step;
            for (; r > 1.0 + 1e-6; r -= step) d.rungs.push_back(r);
            d.rungs.push_back(1.0);
        }
        d.backoff.assign(d.rungs.size(), kDynResFirstTryS);
        if (was) d.settle = 2;
        std::string list;
        for (const double r : d.rungs) list += " " + fmtScale(r);
        ALOGI("dynres: on, rungs%s", list.c_str());
    }
    if (!d.on) return;
    const int pending = gCore.compiles_pending ? gCore.compiles_pending() : 0;
    if (gDynResSettle > 0) {
        gDynResSettle--;
        d.slowSecs = 0;
        d.nearSecs = 0;
        return;
    }
    // Not a game speed reading: menu (paused), fast forward, the loading screen, or shader
    // compiles (their stalls are not the resolution's fault). Above 150% is catching up after a
    // stall.
    if (menuOpen || sFastForward || gLoadScreenOn || pending > 0 || speed < 0.05 || speed > 1.5) {
        d.slowSecs = 0;
        d.nearSecs = 0;
        return;
    }
    if (d.settle > 0) {
        d.settle--;
        d.steadySecs = 0;
        return;
    }
    if (busy >= 0.0) {
        d.busyAvg = d.steadySecs == 0 ? busy : (d.busyAvg * 2.0 + busy) / 3.0;
    }
    if (d.rung + 1 < d.rungs.size()) {
        // Two seconds in a row under 95% (three with a GPU that is not hard at work): a game that
        // runs at 96-100% with the odd dip (Metroid: Samus Returns at 2x) keeps its resolution,
        // and so does one slow second of loading.
        // (a slow second with little for the GPU to do is loading or the CPU: no step for it)
        d.slowSecs = speed < 0.95 && !(busy >= 0.0 && busy < 0.50) ? d.slowSecs + 1 : 0;
        // (three when the GPU is known not to be hard at work: a two-second dip of a game that
        // otherwise holds its speed, Super Mario 3D Land's intro, is left alone)
        // The core holds a game back in emulated time while the GPU is behind (its command
        // lists queue up), so a GPU that is too slow for the resolution can show as 93-97%
        // for good instead of a clear drop (Ridge Racer 3D at 3x). Five such seconds in a row
        // with the GPU measured full are a step too.
        d.nearSecs = speed < 0.975 && busy >= 0.90 ? d.nearSecs + 1 : 0;
        if (d.slowSecs >= (busy >= 0.0 && busy < 0.80 ? 3 : 2) || d.nearSecs >= 5) {
            const size_t below = d.rung + 1;
            // A step that was on trial and did not hold waits twice as long before its next
            // try; a first drop starts at the short wait.
            d.backoff[below] = d.probing ? std::min(d.backoff[below] * 2, 300) : kDynResFirstTryS;
            const double from = d.rungs[d.rung];
            d.rung = below;
            d.probing = false;
            d.slowSecs = 0;
            d.nearSecs = 0;
            d.heldSecs = 0;
            d.steadySecs = 0;
            d.settle = 1;
            d.fastBusy = 0;
            d.fastSettle = 8;
            d.nextProbeS = nowS + d.backoff[below];
            apply();
            ALOGI("dynres: %.0f%% speed at %s, down to %s (screen shaders kept, sharp bilinear "
                  "where none), next try in %d s", speed * 100.0, fmtScale(from).c_str(),
                  fmtScale(d.rungs[d.rung]).c_str(), d.backoff[below]);
            return;
        }
    }
    if (d.probing) {
        // The step on trial held: the one below starts over at the short wait, and the next
        // step up is tried soon, so the way back up is quick while there is room.
        // (with the GPU's share known and some of it to spare, five steady seconds are proof
        // enough)
        const int need = busy >= 0.0 && d.busyAvg <= 0.92 ? kDynResNextUpS : kDynResHoldS;
        if (++d.heldSecs >= need) {
            d.probing = false;
            if (d.rung + 1 < d.backoff.size()) d.backoff[d.rung + 1] = kDynResFirstTryS;
            d.nextProbeS = nowS + kDynResNextUpS;
            ALOGI("dynres: %s holds", fmtScale(d.rungs[d.rung]).c_str());
        }
        return;
    }
    if (d.rung > 0) {
        // What the step above is expected to use of the GPU: the share in use now, times the
        // ratio of the pixel counts (an upper bound: work that does not depend on the
        // resolution does not grow). Averaged over the last judged seconds.
        const double up = d.rungs[d.rung - 1] / d.rungs[d.rung];
        const double expect = busy >= 0.0 ? d.busyAvg * up * up : -1.0;
        d.steadySecs++;
        const bool fits = expect >= 0.0 && expect <= 0.90 && d.steadySecs >= kDynResNextUpS;
        const bool hopeless = expect > 1.15;
        if (fits || (!hopeless && nowS >= d.nextProbeS)) {
            d.rung--;
            d.probing = true;
            d.heldSecs = 0;
            d.slowSecs = 0;
            d.nearSecs = 0;
            d.steadySecs = 0;
            d.settle = 1;
            d.fastBusy = 0;
            d.fastSettle = 8;
            apply();
            if (expect >= 0.0) {
                ALOGI("dynres: trying %s again (%.0f%% of the GPU in use now, %.0f%% expected)",
                      fmtScale(d.rungs[d.rung]).c_str(), d.busyAvg * 100.0, expect * 100.0);
            } else {
                ALOGI("dynres: trying %s again", fmtScale(d.rungs[d.rung]).c_str());
            }
        }
    }
}

// persist.gammaos.azahar_nano.env = "NAME=value[,NAME=value]" is exported before any
// driver loads (for example TU_DEBUG for Turnip). Read through the settings layer, so a
// per-game override can carry it too (env=TU_DEBUG=sysmem: Luigi's Mansion renders 10 to
// 25 percent faster with Turnip forced to system memory rendering).
static void exportEnvProp() {
    const std::string all = prop("persist.gammaos.azahar_nano.env", "");
    size_t pos = 0;
    while (pos < all.size()) {
        const size_t comma = all.find(',', pos);
        const std::string kv = all.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        const size_t eq = kv.find('=');
        if (eq != std::string::npos && eq > 0) {
            setenv(kv.substr(0, eq).c_str(), kv.substr(eq + 1).c_str(), 1);
            ALOGI("env %s", kv.c_str());
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
}

// The Arm Mali driver reads its own options from MALI_ prefixed environment variables (and
// from a config file named by vendor.mali.platform.config). Its speculative "pilot" shader
// variants compete with the emulation thread for the four A55 cores while the shader caches
// are cold. Measured on the RG DS at fast forward (3D Land, Kirby, Mario Kart 7, cold and
// warm): about a third less time per pipeline build (58 to 70 ms against 100), better
// minimum and p10 fps in five of six pairs, averages within noise, GPU busy 6 to 10 points
// higher where the GPU has headroom. Mali only (Adreno devices have the kgsl node);
// persist.gammaos.azahar_nano.mali_pilots=1 restores the driver default. A value already
// present from the env property above wins.
static void exportMaliEnv() {
    if (access("/sys/class/kgsl/kgsl-3d0", F_OK) == 0 || access("/dev/mali0", F_OK) != 0) return;
    if (prop("persist.gammaos.azahar_nano.mali_pilots", "0") == "1") return;
    setenv("MALI_DFC_ALLOW_PILOTS", "OFF", 0);
    ALOGI("env MALI_DFC_ALLOW_PILOTS=%s (mali_pilots=1 restores the driver default)",
          getenv("MALI_DFC_ALLOW_PILOTS"));
}

// RG52 Mini: deadline pacing (persist.gammaos.azahar_nano.drm_deadline, DRM path) lands the
// swaps of a game that keeps up one panel period apart, but a game that cannot keep up pays
// for it: Castlevania: Mirror of Fate (GPU-bound, ~17 fps) ran 4% faster without it (three
// alternating pairs, 25.10.2026), the idea from the dArkOS port. So it goes off after 5 s in a
// row below 90% speed and back on after 5 s at 98% or more. Speed, not the game's frame rate:
// a 30 fps game at full speed must keep it. persist.gammaos.azahar_nano.deadline_auto=0 leaves
// it as configured.
static bool gDeadlineAuto = false;

static void deadlineAutoTick(double speed, bool menuOpen) {
    static bool on = true;
    static int slow = 0, fast = 0;
    if (!gDeadlineAuto || !gCore.set_deadline_pacing) return;
    const int pending = gCore.compiles_pending ? gCore.compiles_pending() : 0;
    // Not a game speed reading (as in dynResTick), or the device sleeping.
    if (menuOpen || sFastForward || gLoadScreenOn || gSleepPaused || pending > 0 ||
        speed < 0.05 || speed > 1.5) {
        slow = fast = 0;
        return;
    }
    if (on) {
        slow = speed < 0.90 ? slow + 1 : 0;
        if (slow >= 5) {
            on = false;
            slow = 0;
            gCore.set_deadline_pacing(0);
            ALOGI("pacing: speed %.0f%%, below 90%% for 5 s: deadline pacing off", speed * 100.0);
        }
    } else {
        fast = speed >= 0.98 ? fast + 1 : 0;
        if (fast >= 5) {
            on = true;
            fast = 0;
            gCore.set_deadline_pacing(1);
            ALOGI("pacing: speed %.0f%% for 5 s: deadline pacing back on", speed * 100.0);
        }
    }
}

int main(int argc, char** argv) {
    // (init, after an emulator killed in a Netplay session without a router: azahar-nano.rc)
    if (argc > 1 && !strcmp(argv[1], "--net-restore")) {
        azahar_nano::netlink::restoreAfterKill();
        return 0;
    }
    // (init, when the emulator has gone: the second zram device of a low memory console)
    if (argc > 1 && !strcmp(argv[1], "--swap-restore")) {
        azahar_nano::swapboost::restoreAfterExit();
        return 0;
    }
    // The session is ours from here: the crash watchdog in azahar-nano.rc keys on it, and set by
    // the home before the start it met the service still stopped from the previous game.
    property_set("sys.gammaos.azahar_nano.session", "1");
    azahar_nano::swapboost::add();
    exportEnvProp();
    exportMaliEnv();
    installCrashHandlers();
    signal(SIGTERM, onTerm);
    signal(SIGINT, onTerm);
    umask(0002);

    const std::string romArg = readRomPath(argc, argv);
    if (romArg.empty()) {
        ALOGE("no ROM path (argv[1] or %s)", kRomPathFile);
        sessionDone();
        return 1;
    }
    // The ROM is opened on its backing path (NanoStoragePath.h): early in boot /sdcard is
    // still the empty placeholder while /data/media/0 is already readable. A ROM that is not
    // readable yet (the CE unlock or an SD card mount still running) is waited for; the
    // backing path is looked up again each time, since an SD card only maps once mounted.
    std::string rom = nano_storage::directPath(romArg);
    if (access(rom.c_str(), R_OK) != 0) {
        ALOGI("waiting for ROM %s", rom.c_str());
        int waited = 0;
        while (waited < kRomWaitMs && access(rom.c_str(), R_OK) != 0) {
            usleep(100 * 1000);
            waited += 100;
            rom = nano_storage::directPath(romArg);
        }
        if (access(rom.c_str(), R_OK) != 0) {
            ALOGE("ROM still not readable after %d ms: %s", waited, rom.c_str());
            sessionDone();
            return 2;
        }
    }
    const std::string coreLib = prop("persist.gammaos.azahar_nano.core", kCoreLibDefault);
    const std::string userDir = prop("persist.gammaos.azahar_nano.user_dir", kUserDirDefault);
    gUserDir = userDir;
    // Saves, save states, cheats, dumps and mods live in the user folder (the Game
    // Settings "Azahar Data Folder" row, persist.gammaos.azahar.data_dir); everything
    // else stays in the private root. When both point at the same place (a user who
    // keeps a whole Azahar user directory, e.g. the stock app's) nothing moves.
    // The folder is used through its backing path (NanoStoragePath.h), resolved once here: the
    // core, the overlay, cheats, overrides and GPU drivers are all handed this path, so nothing
    // is written into the /sdcard placeholder a session early in boot would otherwise see.
    const std::string dataDirSetting = prop("persist.gammaos.azahar.data_dir", kDataDirDefault);
    std::string dataDir = nano_storage::directPath(dataDirSetting);
    // A user folder that was pointed at a ROM folder (early test builds kept their data in
    // /sdcard/ROMs/3ds) is brought back to the default folder once: the files move, the
    // setting is cleared. The ROM folder is for ROMs; a folder the user picks on purpose
    // anywhere else is respected as it is.
    dataDir = relocateDataFromRomFolder(dataDir);
    // Folders an earlier session (or an earlier build) left without the group's write
    // right are put right now, not only when this game ends: the player may be copying a
    // save in from another device while it runs. Off the launch path, on its own thread.
    std::thread([dataDir]() {
        pthread_setname_np(pthread_self(), "az-fixmedia");
        fixMediaTree(dataDir);
    }).detach();
    // Per-game settings override (AzaharSettings.h): <user folder>/overrides/<rom base>.cfg.
    // When it exists it is the source of truth for every setting it holds from here on;
    // the global properties and config.ini are neither read for those keys nor written.
    {
        const size_t slash = rom.find_last_of('/');
        std::string base = slash == std::string::npos ? rom : rom.substr(slash + 1);
        const size_t dot = base.find_last_of('.');
        if (dot != std::string::npos && dot > 0) base = base.substr(0, dot);
        // The file named after the ROM; when there is none, the one that names this game's
        // title (the same game under another file name: repacked as a bundle, compressed).
        migrateModelOnce(dataDir);
        std::string overrideFile = dataDir + "/overrides/" + base + ".cfg";
        const uint64_t overrideTitle = azahar_nano::romTitleId(rom);
        azahar_nano::settings::setTitle(overrideTitle);
        if (overrideTitle && access(overrideFile.c_str(), F_OK) != 0) {
            const std::string byTitle = azahar_nano::settings::findForTitle(dataDir + "/overrides", overrideTitle);
            if (!byTitle.empty()) {
                ALOGI("per-game override: none named %s.cfg, the one of title %016llX is used: %s", base.c_str(),
                      (unsigned long long)overrideTitle, byTitle.c_str());
                overrideFile = byTitle;
            }
        }
        if (azahar_nano::settings::isPinnedTitle(overrideTitle)) {
            pinTitleOverride(overrideFile, overrideTitle, false);
        }
        azahar_nano::settings::setOverridePath(overrideFile);
        if (!azahar_nano::settings::load()) {
            if (azahar_nano::settings::overrideUnreadable()) {
                ALOGW("per-game override for %s is unreadable (%s), global settings apply this session",
                      base.c_str(), azahar_nano::settings::overrideError().c_str());
            } else {
                ALOGI("no per-game override for %s, global settings apply", base.c_str());
            }
        }
        // The override may carry a driver environment of its own.
        exportEnvProp();
        // Core switches the override may carry (the lighting approximations, Async GPU and the
        // Vulkan shader compile props of the Advanced menu): the core reads
        // sys.gammaos.azahar_nano.<key> first and the persist prop second (GammaGameProp), so
        // the value this game runs with is published per launch without touching the global
        // persist props: the override's, else the global one, else the core's own default. An
        // empty value would let the core fall back to the global persist prop, and an override
        // made while the global was unset (an empty line) would then follow later global
        // changes. Every launch is a new process that publishes all of them, so a value never
        // carries over to the next game. The defaults are the core's: light_max and
        // no_shadow_map off, color rounding level 5 (fs_grid), hybrid on (ApplyHybridProp), 2 pipeline workers and up to 6 held
        // incomplete frames; for each of them an empty value runs the same as the default.
        // async_gpu is the exception: GPU::AsyncModeFromProps runs an empty value as 3 on a Mali
        // GPU (the same test as Common::GammaOS::IsMaliDevice) and 0 elsewhere, but the Vulkan
        // rasterizer's vertex cache and hash memo test the text itself for 1 to 3
        // (vk_rasterizer.cpp), so a published "3" would turn the vertex cache off on the RG DS,
        // where an unset value keeps it on. An unset async_gpu is therefore published empty
        // while the global prop is empty too (the core then falls back to that empty prop, as
        // before); only when the global prop holds a value this game must not take is the
        // chip's mode published. The global prop is read directly (not through the override)
        // because it is what the core itself would fall back to.
        const bool mali = access("/sys/class/kgsl/kgsl-3d0", F_OK) != 0 && access("/dev/mali0", F_OK) == 0;
        const std::pair<const char*, const char*> kCoreProps[] = {
            {"light_max", "0"}, {"no_shadow_map", "0"}, {"async_gpu", ""}, {"fs_grid", "5"}, {"same_panel", "1"},
            {"cover_skip", "1"},    {"depth_first", "0"},
            {"hybrid", "1"},    {"pipe_workers", "2"},  {"hold_incomplete", "6"},
            {"frameskip", ""},  {"frameskip_blend", ""}, {"nce", ""}, {"nce_clock", ""},
            // RG52 Mini: the stereo switches (empty: the core's defaults by title ID)
            {"stereo_skip", ""}, {"async_gpu_flush_lag", ""},
            // the GX hold (empty: the core decides by title, see System::GammaDecideGpuHold)
            {"gpu_hold", ""}};
        std::string published;
        for (const auto& [key, def] : kCoreProps) {
            const std::string name = std::string("persist.gammaos.azahar_nano.") + key;
            std::string v = prop(name.c_str(), def);
            // unset: this game's default (the titles that need it, else the console's)
            if (strcmp(key, "frameskip") == 0) v = azahar_nano::settings::frameSkipResolved();
            // (unset: the mode this title needs, when it needs one)
            if (v.empty() && strcmp(key, "async_gpu") == 0) {
                v = azahar_nano::settings::asyncGpuTitleDefault(azahar_nano::romTitleId(rom));
            }
            // (unset: the console's default)
            if (v.empty() && strcmp(key, "nce") == 0) {
                v = azahar_nano::settings::nceTitleDefault(azahar_nano::romTitleId(rom));
            }
            if (v.empty() && strcmp(key, "async_gpu") == 0) {
                char global[PROPERTY_VALUE_MAX] = {};
                // (the core's default is 3 on every chip)
                if (property_get(name.c_str(), global, "") > 0) v = "3";
            }
            property_set((std::string("sys.gammaos.azahar_nano.") + key).c_str(), v.c_str());
            published += std::string(published.empty() ? "" : " ") + key + "=" + v;
        }
        ALOGI("core props for this game: %s", published.c_str());
    }
    // DRM direct by default (the presenter that paces both panels at 60 flips a second);
    // the SurfaceFlinger backend takes over below when the DRM panels do not come up.
    std::string backend = prop("persist.gammaos.azahar_nano.backend", "drm");
    gHostApp = prop("sys.gammaos.azahar_nano.host", "") == "app";
    if (gHostApp) {
        ALOGI("started from Android (AzaharSf): SurfaceFlinger backend");
        backend = "sf";
    }
    // RG52 Mini: встроенный экран и HDMI сидят на одном видеопорту (мост rk628), и пока HDMI
    // подключён, встроенный экран погашен. DRM-вывод занял бы порт под встроенный экран,
    // поэтому с HDMI сеанс идёт через SurfaceFlinger - на телевизор (SfWindows).
    if (property_get_bool("ro.gammaos.hdmi_shares_panel_port", false)) {
        gHdmiWatch = prop("persist.gammaos.azahar_nano.hdmi_restart", "1") == "1";
        gHdmiAtStart = hdmiConnected();
        if (backend == "drm" && gHdmiAtStart) {
            ALOGI("HDMI connected on the panel's video port: SurfaceFlinger backend");
            backend = "sf";
        }
    }
    gHdmiResume = getenv(kHdmiResumeEnv) != nullptr;
    unsetenv(kHdmiResumeEnv);
    ALOGI("rom=%s core=%s user=%s backend=%s", rom.c_str(), coreLib.c_str(), userDir.c_str(),
          backend.c_str());

    retriggerPowerProfile();
    // Every core online for the session (NanoSessionHw.h): with 2 of the 4 big cores paused by
    // core_ctl the emulation thread waited behind its own workers.
    android::nano_session_hw::holdClusterCores("sys.gammaos.azahar_nano.core_ctl_hold");
    if (!loadCore(coreLib)) {
        android::nano_session_hw::releaseClusterCores();
        sessionDone();
        return 1;
    }

    azn_callbacks cb{};
    cb.on_core_error = onCoreError;
    cb.on_load_progress = onLoadProgress;
    cb.on_shutdown = onShutdown;
    cb.on_mic_permission = onMicPermission;
    cb.on_log = onLog;
    mkdir(userDir.c_str(), 0775);
    if (gCore.init(userDir.c_str(), &cb) != AZN_OK) {
        ALOGE("core init failed");
        android::nano_session_hw::releaseClusterCores();
        sessionDone();
        return 1;
    }
    if (dataDir != userDir) {
        if (nano_storage::isMediaPath(dataDir)) nano_storage::mkdirsMedia(dataDir);
        else mkdir(dataDir.c_str(), 0775);
        migrateStrandedUserFolder(userDir, dataDirSetting, dataDir);
        gCore.set_user_folder(dataDir.c_str());
    }
    ALOGI("private root %s, user folder %s", userDir.c_str(), dataDir.c_str());
    // RG52 Mini: cheats in the folder shared with dArkOS (kCheatsDirDefault). A core without
    // azn_set_cheats_folder keeps <user folder>/cheats, and CheatDb follows it there.
    gCheatsDir = dataDir + "/cheats";
    if (gCore.set_cheats_folder) {
        const std::string shared = prop("persist.gammaos.azahar_nano.cheats_dir", kCheatsDirDefault);
        if (!shared.empty()) {
            gCore.set_cheats_folder(shared.c_str());
            gCheatsDir = shared;
        }
    }
    ALOGI("cheats folder %s", gCheatsDir.c_str());
    sShaderRoot = userDir + "/shaders/vulkan";
    sPrivateRoot = userDir;
    sSessionDataDir = dataDir;
    // GammaOS tweaks (persist.gammaos.azahar_nano.tweaks, default on): renderer side.
    gCore.set_tweaks(prop("persist.gammaos.azahar_nano.tweaks", "1") == "1" ? 1 : 0,
                     prop("persist.gammaos.azahar_nano.vertex_depth", "1") == "1" ? 1 : 0);
    {
        const bool tweaks = prop("persist.gammaos.azahar_nano.tweaks", "1") == "1";
        applyFastForwardMute();
        gCore.set_tweak("jit_warmup",
                        tweaks && prop("persist.gammaos.azahar_nano.jit_warmup", "1") == "1" ? 1 : 0);
        gCore.set_tweak("hw_scissor",
                        tweaks && prop("persist.gammaos.azahar_nano.hw_scissor", "1") == "1" ? 1 : 0);
        gCore.set_tweak("fold_clears",
                        tweaks && prop("persist.gammaos.azahar_nano.fold_clears", "1") == "1" ? 1 : 0);
        gCore.set_tweak("fs_mediump",
                        prop("persist.gammaos.azahar_nano.fs_mediump", "1") == "1" ? 1 : 0);
        gCore.set_tweak("renderpass_clears",
                        tweaks && prop("persist.gammaos.azahar_nano.rp_clears", "1") == "1" ? 1 : 0);
        // input sampled right before each emulated frame (sys.gammaos.azahar_nano.fresh_input
        // overrides for an A/B)
        {
            std::string fresh = prop("sys.gammaos.azahar_nano.fresh_input", "");
            if (fresh.empty()) fresh = prop("persist.gammaos.azahar_nano.fresh_input", "1");
            gCore.set_tweak("fresh_input", fresh == "1" ? 1 : 0);
        }
    }
    sStatesDir = dataDir + "/states";
    seedConfig(userDir);
    if (sMoveConfig) {
        sMoveConfig = false;
        const ModelSetup* setup = modelSetup();
        int rows = 0;
        for (size_t i = 0; setup && i < setup->configCount; i++) {
            const ModelValue& v = setup->config[i];
            if (v.choice) continue;
            const std::string name = v.name;
            const size_t cut = name.find('/');
            writeGlobalConfig(name.substr(0, cut).c_str(), name.substr(cut + 1).c_str(), v.value);
            rows++;
        }
        gCore.reload_settings();
        ALOGI("settings moved: %d rows of config.ini set", rows);
    }
    // The game's per-game override reaches the core before anything asks the core about this
    // game: the panel sizes and the menu follow its settings and capabilities, which depend on
    // the overridden Graphics API. No game runs yet, so the load happens here and now.
    pushConfigOverrides();
    gCore.reload_settings();
    sCaps = gCore.capabilities ? gCore.capabilities() : 0;
    ALOGI("core capabilities 0x%x (fractional %d, scaled screens %d, sub-native %d)%s", sCaps,
          (sCaps & AZN_CAP_FRACTIONAL_SCALE) ? 1 : 0, (sCaps & AZN_CAP_SCALED_SCREENS) ? 1 : 0,
          (sCaps & AZN_CAP_SUBNATIVE_SCALE) ? 1 : 0, gCore.capabilities ? "" : ", an older core");

    // GPU driver: the adrenotools hook libraries ship next to the core; a custom
    // driver is an unpacked adrenotools package under <user>/gpu_drivers/<name>/.
    // The package lives in the user's data folder (zips are imported there by the
    // menu) but the sdcard is mounted noexec, so the chosen package is staged
    // under the private root and loaded from there.
    const std::string hookDir = coreLib.substr(0, coreLib.find_last_of('/'));
    // persist.gammaos.azahar_nano.gpu_driver: empty = the default for this chip (the
    // bundled driver made for it, else the system one), "system" = the vendor driver,
    // anything else = a package by name (the user's, else a bundled one).
    const std::string driverChoice = prop("persist.gammaos.azahar_nano.gpu_driver", "");
    const std::string driverName = driverChoice.empty()      ? azahar_nano::gpudrv::defaultPackage()
                                   : driverChoice == "system" ? std::string()
                                                              : driverChoice;
    ALOGI("gpu driver: %s (setting \"%s\")", driverName.empty() ? "system" : driverName.c_str(),
          driverChoice.c_str());
    std::string driverDir, driverLib;
    if (!driverName.empty()) {
        driverDir = azahar_nano::gpudrv::stage(dataDir, userDir, driverName);
        if (!driverDir.empty()) {
            driverLib = azahar_nano::gpudrv::libraryName(driverDir);
            // adrenotools joins dir + name with no separator (the app passes a
            // trailing slash too).
            driverDir += "/";
        }
        if (driverDir.empty() || driverLib.empty()) {
            ALOGW("gpu driver %s unavailable, using the system driver", driverName.c_str());
            driverDir.clear();
            driverLib.clear();
        }
    }
    gCore.set_gpu_driver(hookDir.c_str(), driverDir.c_str(), driverLib.c_str(), "");
    // "Sharp Bilinear + AA" (7) became Sharp Bilinear (6) plus the separate Screen AA option.
    for (const char* key : {"persist.gammaos.azahar_nano.lcd_top",
                            "persist.gammaos.azahar_nano.lcd_bottom"}) {
        if (prop(key, "0") == "7") {
            property_set(key, "6");
            property_set("persist.gammaos.azahar_nano.screen_aa", "1");
            ALOGI("%s: Sharp Bilinear + AA is now Sharp Bilinear with Screen AA on", key);
        }
    }
    // The home's verdict on this console's registration, before the first use of the screen
    // shader rule, which follows it.
    gUnregistered = !nano_license::registered();
    if (gUnregistered) ALOGI("this console is not registered: the badge is shown, no screen shaders");
    // The screen shaders by the frontend's rule (effectiveLcdShader); the panels do not exist
    // yet, so straight to the core (the DRM sizing below starts each panel in the matching size).
    if (gCore.set_lcd_shader) {
        const int top = effectiveLcdShader(0), bottom = effectiveLcdShader(1);
        gCore.set_lcd_shader(0, top);
        gCore.set_lcd_shader(1, bottom);
        ALOGI("screen shaders: top %d bottom %d", top, bottom);
    }
    if (gCore.set_screen_aa) gCore.set_screen_aa(effectiveScreenAa() ? 1 : 0);
    if (gCore.set_lcd_align) gCore.set_lcd_align(prop("persist.gammaos.azahar_nano.lcd_align", "0") == "1" ? 1 : 0);
    // The display colour transform (LiveDisplay calibration, reading mode, Night Light,
    // saturation): the DRM path never passes through SurfaceFlinger, so the core applies the
    // matrix the framework publishes in its present pass. Followed live by the perf thread.
    {
        android::colormatrix::Matrix top, bottom;
        android::colormatrix::pollScreen(android::colormatrix::kTop, &top);
        android::colormatrix::pollScreen(android::colormatrix::kBottom, &bottom);
        if (gCore.set_color_matrix) { gCore.set_color_matrix(0, top.m, 12); gCore.set_color_matrix(1, bottom.m, 12); }
    }

    // Panels. DRM backend: our own BufferQueues flipped straight onto the panels.
    // SurfaceFlinger backend: one opaque layer per physical display.
    azahar_nano::SfWindows sf;
    azahar_nano::DrmWindows drm;
    const bool useDrm = backend == "drm";
    int panels = 0;
    // The screen each panel shows on its own, from the layout this game starts with: the panel
    // sizes below and the live LCD buffer switch (oa.setLcdShader) both follow it.
    sPanelScreen[0] = panelScreen(0);
    sPanelScreen[1] = panelScreen(1);
    if (useDrm) {
        // GammaOS tweaks (persist.gammaos.azahar_nano.tweaks, default on): native output.
        // The game buffers get the emulated screen height at the internal resolution of the
        // screen the panel shows (240 px times its factor) so the image is drawn 1:1 and the
        // display plane does the single upscale to the panel. Only for the default
        // one-screen-per-panel layout, where the top panel shows exactly one 3DS screen (the
        // single screen layout: panelScreen gives panel 0 the top screen only then).
        if (prop("persist.gammaos.azahar_nano.tweaks", "1") == "1" && sPanelScreen[0] == 0) {
            // The scale the core renders the configured value at (its own parse and switches).
            const double n = configuredScale();
            // A panel whose screen has an LCD shader (Sharp Bilinear from the screen shader rule
            // included) draws at least 3 output pixels per 3DS pixel (720 short side) so the
            // grid lands on whole pixels before the plane's upscale. Full panel resolution cost
            // ~8 fps on the Duo Lite top panel (memory bandwidth), 720 costs nothing
            // measurable, 960 cost ~4 fps.
            const bool lcd[2] = {effectiveLcdShader(0) > 0, effectiveLcdShader(1) > 0};
            // Auto (0) and values above 10 keep the full panel size, as before.
            if (n > 0.0 && n <= 10.0) {
                for (int panel = 0; panel < 2; panel++) {
                    const int screen = sPanelScreen[panel];
                    // A panel showing both screens keeps the size rule it always had: the
                    // screen of its own index at the resolution factor.
                    const int sized = screen < 0 ? panel : screen;
                    // The factor of the screen the panel shows (1x for a screen the resolution
                    // does not apply to), never below 1x: the screens are shown from surfaces
                    // of 1x or more, and a sub-native screen is drawn up to the 1x buffer in the
                    // present pass. Quarter steps of 240, 320 and 400 are whole pixels.
                    const double f = std::max(1.0, screen < 0 || screenFollowsResolution(screen) ? n : 1.0);
                    const uint32_t w = (uint32_t)std::lround((sized == 0 ? 400.0 : 320.0) * f);
                    const uint32_t h = (uint32_t)std::lround(240.0 * f);
                    // The emulated screen at that resolution; the presenter sizes the buffer so
                    // the screen fits it 1:1 at the panel's aspect ratio (a 4:3 panel holds the
                    // 5:3 top screen only at a taller buffer).
                    drm.setOutputScreen(panel, w, h);
                    // Both sizes are verified at create; the menu switches live.
                    // persist.gammaos.azahar_nano.lcd_short_side raises that floor on a device
                    // with the bandwidth for it: at 720 the RP Duo's 1080-line top panel
                    // stretched the LCD grid 1.5x into visibly big cells. Default 720.
                    uint32_t lcdShort = (uint32_t)std::max(
                            0, atoi(prop("persist.gammaos.azahar_nano.lcd_short_side", "720").c_str()));
                    if (lcdShort < 240u || lcdShort > 2160u) lcdShort = 720u;
                    // Shader Alignment on the screen's pixels: the LCD buffer at the panel's own
                    // size, so the pattern is drawn on the pixels the panel shows (a smaller
                    // buffer is scaled up by the plane afterwards, which stretched the grid 1.5x
                    // into uneven cells on the Duo Lite's top panel). Costs memory bandwidth.
                    if (prop("persist.gammaos.azahar_nano.lcd_align", "0") == "1") lcdShort = 2160u;
                    // persist.gammaos.azahar_nano.lcd_exact_short: the LCD buffer's short side
                    // exactly, for a panel whose native size is not a whole multiple of the 3DS
                    // screen (RP Duo: 960 = 4 x 240 on the 1080-line top panel; the plane scales
                    // the rest). Unset = the floor above, as before.
                    const int exactShort = atoi(prop("persist.gammaos.azahar_nano.lcd_exact_short", "0").c_str());
                    if (exactShort >= 240 && exactShort <= 2160)
                        drm.setLcdShortSide(panel, (uint32_t)exactShort, lcd[sized], true);
                    else
                        drm.setLcdShortSide(panel, std::max(h, lcdShort), lcd[sized]);
                    ALOGI("tweaks: panel %d native output for the %s screen at %gx (%ux%u)", panel,
                          screen == 0 ? "top" : screen == 1 ? "bottom" : "both", f, w, h);
                }
                sNativeOutput = true;
            }
        }
        panels = drm.create();
        if (panels == 0) ALOGE("DRM backend failed, falling back to SurfaceFlinger");
    }
    sf.setWaitExternal(gHdmiAtStart);
    if (panels == 0) panels = sf.create();
    const bool drmActive = useDrm && drm.count() > 0;
    if (panels == 0) {
        ALOGE("no panels");
        android::nano_session_hw::releaseClusterCores();
        sessionDone();
        return 1;
    }
    auto winAt = [&](int i) -> ANativeWindow* { return drmActive ? drm.window(i) : sf.window(i); };
    auto widthAt = [&](int i) { return drmActive ? drm.width(i) : sf.width(i); };
    auto heightAt = [&](int i) { return drmActive ? drm.height(i) : sf.height(i); };
    ANativeWindow* top = winAt(0);
    ANativeWindow* bottom = panels >= 2 ? winAt(1) : nullptr;
    // No window to draw the game into: the core would wait for one for ever (its window has no
    // surface) with the home gone. End the session instead, so the home comes back.
    if (top == nullptr) {
        ALOGE("no window for the top panel (%s backend): ending the session",
              drmActive ? "DRM" : "SurfaceFlinger");
        if (drmActive) drm.teardown();
        else sf.teardown();
        android::nano_session_hw::releaseClusterCores();
        sessionDone();
        // (the core's threads are up: a plain return would run exit() over them, see the end)
        _exit(1);
    }
    // A DRM top panel that is physically landscape but scans out portrait (the
    // Duo Lite DSI, install rotation 90) gets the layout rendered upright. The
    // SurfaceFlinger backend hands the core the already-rotated logical window.
    static int sCoreUpright = -1;   // RG52 Mini: what the touch cursor lays out (-1: config.ini)
    if (drmActive) {
        const bool upright = drm.isPortrait(0) &&
                             prop("persist.gammaos.azahar_nano.drm_upright", "1") == "1";
        gCore.set_upright(upright ? 1 : 0);
        sCoreUpright = upright ? 1 : 0;
        // A top panel mounted upside down (persist.gsf.rot.<port>=180, the RG DS) whose
        // plane does not rotate: the core draws the primary window turned, the way the
        // home turns its own frames there.
        if (gCore.set_primary_turn) {
            gCore.set_primary_turn(drm.mountRotationDeg(0));
        } else if (drm.mountRotationDeg(0)) {
            ALOGW("core without azn_set_primary_turn: the top panel stays turned by %d degrees",
                  drm.mountRotationDeg(0));
        }
        // FIFO mode: the presenter takes frames in order and the queue paces the
        // core (vsync swapchain, shortest queue). Mailbox mode: the core runs on
        // its own frame limiter and the presenter scans out the newest frame at
        // each panel's vblank, so the two panels never pace the emulator in series.
        const bool fifo = prop("persist.gammaos.azahar_nano.drm_core_fifo", "1") == "1";
        const int extra = atoi(prop("persist.gammaos.azahar_nano.drm_core_extra", "1").c_str());
        gCore.set_present_mode(fifo ? 1 : 0, extra);
        // Even swap cadence: the scanout presenter shows one frame per vblank, so
        // the emulator's swaps must land one frame period apart.
        {
            const bool deadline = prop("persist.gammaos.azahar_nano.drm_deadline", "1") == "1";
            gCore.set_deadline_pacing(deadline ? 1 : 0);
            gDeadlineAuto = deadline && prop("persist.gammaos.azahar_nano.deadline_auto", "1") == "1";
        }
        // Pace to the panel's exact refresh (the DSI runs 59.8 Hz, not 60): one
        // emulated frame per real vblank, so no frame is dropped every few seconds.
        // The mode timings are nominal (the DSI reports 60.000 while it flips at
        // 59.9), so the scale follows the measured flip interval (perf thread).
        ALOGI("top panel mode %.3f Hz (nominal); pacing follows the measured vblank", drm.refreshHz(0));
        ALOGI("top panel %ux%u, upright=%d", drm.width(0), drm.height(0), upright);
    }
    gCore.set_windows(top, bottom);

    // Frame rate counter: a strip on an alpha blended plane over the top panel.
    static azahar_nano::Hud hud;
    static bool sHudReady = false;
    // The bottom panel's HUD, which shows only the unregistered badge. Its window is taken at
    // the start with the top one's (the presenter's planes are not picked while it runs); the
    // drawer itself is made by the HUD thread the first time the badge is needed, so a
    // registered console never has its context, its art or a buffer.
    static azahar_nano::Hud hudBottom;
    static ANativeWindow* sHudBottomWin = nullptr;
    static int sHudBottomW = 0, sHudBottomH = 0;
    static bool sHudBottomUpright = false, sHudBottomTurn = false;
    // In-game menu: shown on both panels in place of the game (the DRM presenter switches
    // the panels' source, SurfaceFlinger shows the menu layers over the game).
    static azahar_nano::Overlay overlay;
    static azahar_nano::NanoInput* sInput = nullptr;
    static azahar_nano::DrmWindows* sDrm = nullptr;
    static azahar_nano::SfWindows* sSf = nullptr;
    static bool sOverlayReady = false;
    // RG52 Mini: the touch cursor on the right stick (TouchCursor.h) and the hook that applies
    // persist.gammaos.azahar_nano.right_stick (set up with the input below).
    static azahar_nano::TouchCursor sCursor;
    static std::function<void(const std::string&)> sApplyRightStick;
    {
        if (drmActive) {
            sDrm = &drm;
            gSetOverlayActive = [](int panel, bool active) { sDrm->setOverlayActive(panel, active); };
        } else {
            sSf = &sf;
            gSetOverlayActive = [](int panel, bool active) { sSf->setOverlayActive(panel, active); };
        }
        azahar_nano::OverlayActions oa;
        // The menu runs these once its close slide is over and its windows are off the panels
        // (Exit game at once, the menu left on screen): the game goes on.
        oa.resume = [] {
            gCore.pause(false);
            gDynResSettle = 5;
        };
        oa.saveState = [](int slot) {
            gSavingSinceNs.store(monoNs());   // the HUD's "Saving" notice
            backupStateSlot(slot);
            // The request is processed by the emulation loop, so unpause first.
            gCore.pause(false);
            gDynResSettle = 5;
            gCore.save_state(slot);
        };
        oa.loadState = [](int slot) {
            // (a loaded state would put this console's game somewhere the other's is not)
            if (netBusy()) {
                gCore.pause(false);
                netNotice(13);
                return;
            }
            gCore.pause(false);
            gDynResSettle = 5;
            gCore.load_state(slot);
            gDynResSettle = 5;
        };
        // Only a core with azn_reset can restart the game: without it the menu has no Restart
        // Game row and says a setting the core takes at boot applies at the next launch.
        if (gCore.reset) {
            oa.restartGame = [] {
                ALOGI("restart requested from the menu");
                // The request is processed by the emulation loop, so unpause first.
                gCore.pause(false);
                gDynResSettle = 5;
                gCore.reset();
            };
        }
        oa.exitGame = [] {
            ALOGI("exit requested from the menu");
            gExitRequested = true;
            gCore.pause(false);
            gDynResSettle = 5;
            gCore.stop();
        };
        oa.setConfig = [](const char* sec, const char* key, const char* val) {
            // Every write from the menu goes to the log: on 20.12.2026 the owner's region had
            // become Japan (a European game then hung on a black screen), and nothing showed
            // when or from which row.
            ALOGI("menu: [%s] %s = \"%s\"%s", sec, key, val,
                  azahar_nano::settings::overrideActive() ? " (game override)" : "");
            // With an override active the value goes to the override file, never to
            // config.ini; the core sees it at the reload that follows.
            if (azahar_nano::settings::setConfig(sec, key, val)) pushConfigOverrides();
            else writeGlobalConfig(sec, key, val);
            // The core drops Dynamic Resolution's live value at the reload after a change of the
            // resolution or the screens it applies to. The ladder starts over with it even when
            // the value is back where it was before its next tick reads it (Right then Left
            // within a second), else it would go on believing the game runs lowered.
            if (strcmp(sec, "Renderer") == 0 &&
                (strcmp(key, "resolution_factor") == 0 || strcmp(key, "gammaos_scaled_screens") == 0))
                gDynResReset = true;
        };
        oa.reloadSettings = [] { gCore.reload_settings(); };
        oa.setProp = [](const char* p, const char* v) { azahar_nano::settings::set(p, v); };
        oa.getProp = [](const char* p, const char* d) { return prop(p, d); };
        static std::string sUserDir;
        sUserDir = userDir;
        oa.getConfig = [](const char* sec, const char* key) { return configGet(sec, key); };
        oa.getGlobalConfig = [](const char* sec, const char* key) {
            return configValue(sUserDir, sec, key);
        };
        oa.getConfigDefault = [](const char* sec, const char* key) { return configDefault(sec, key); };
        oa.capabilities = [] { return sCaps; };
        if (gCore.scale_for_value) {
            oa.scaleForValue = [](const char* v) { return gCore.scale_for_value(v); };
        }
        oa.nativeOutput = [] { return sNativeOutput; };
        oa.dynResMidRung = [] { return dynResMidRung(); };
        oa.overrideChanged = [] {
            // An override was created or deleted: the core reloads its settings with (or
            // without) the override's config keys, and the frontend side re-applies what
            // it keeps live.
            pushConfigOverrides();
            gCore.reload_settings();
            if (sInput) {
                // (the Button Layout, the button mapping and the lid option are the override's now)
                sInput->reloadMap();
                sInput->setLidDelay(
                    azahar_nano::settings::getBool("persist.gammaos.azahar_nano.phys_lid_close", true));
                sInput->setStickDpadSwap(
                    azahar_nano::settings::getBool("persist.gammaos.azahar_nano.stick_dpad_swap", false));
            }
            if (sApplyRightStick) sApplyRightStick(prop("persist.gammaos.azahar_nano.right_stick", "auto"));
            // The screen shaders by the rule, which reads the override's shaders, resolution
            // and scaled screens.
            applyScreenShaders();
            if (sOa.setScreenAa) sOa.setScreenAa(effectiveScreenAa());
            if (sOa.setLcdAlign) sOa.setLcdAlign(prop("persist.gammaos.azahar_nano.lcd_align", "0") == "1");
            // Dynamic Resolution starts over at the configured resolution the game now has.
            gDynResReset = true;
            gDynResSettle = 5;
            applyFastForwardSpeed();
        };
        oa.setNintendoLayout = [](bool) { if (sInput) sInput->reloadMap(); };
        oa.padMapChanged = [] { if (sInput) sInput->reloadMap(); };
        oa.fastForwardSpeedChanged = [] { applyFastForwardSpeed(); };
        oa.fastForwardMuteChanged = [] { applyFastForwardMute(); };
        oa.resetPropValue = [](const char* p) { return imagePropDefault(p); };
        oa.resetConfigValue = [](const char* sec, const char* key) {
            // the globals: the seed, else empty (the core's default, and a later core's new one);
            // an override holds a real value, an empty line there would follow the globals
            std::string v = seededDefault(sec, key);
            if (v.empty() && azahar_nano::settings::overrideActive()) v = configDefault(sec, key);
            return v;
        };
        oa.captureButton = [](bool on) { if (sInput) sInput->captureNext(on); };
        oa.lidSwitch = [] { return sInput && sInput->lidSwitchOnly(); };
        oa.setLidDelay = [](bool on) { if (sInput) sInput->setLidDelay(on); };
        oa.setStickDpadSwap = [](bool on) { if (sInput) sInput->setStickDpadSwap(on); };
        oa.setRightStick = [](const std::string& v) { if (sApplyRightStick) sApplyRightStick(v); };
        oa.setPanelOverlay = [](int panel, bool on) { gSetOverlayActive(panel, on); };
        // the frozen game behind the drawer: the frames the panels show (the DRM presenter's;
        // SurfaceFlinger composes the menu over the game itself)
        if (drmActive) oa.shownGameFrame = [](int panel) { return sDrm ? sDrm->shownGameFrame(panel) : nullptr; };
        // RG52 Mini: the menu layer is opaque on SurfaceFlinger too (SfWindows::overlayWindow),
        // so without a frozen picture the panel showed black beside the drawer (a session from
        // normal Android always runs this backend): the core's last queued frame, turned the
        // way SurfaceFlinger turns it.
        else {
            oa.shownGameFrame = [](int panel) { return sSf ? sSf->shownGameFrame(panel) : nullptr; };
            oa.shownGameTransform = [](int panel) { return sSf ? sSf->lastFrameTransform(panel) : 0u; };
        }
        oa.framePeriodNs = [] { return sDrm ? sDrm->measuredPeriodNs(0) : 0.0; };
        // a presentation change (screen shader, AA, layout) shown behind the open menu: the paused
        // core draws its frame again, which the presenter keeps for the menu to freeze
        if (drmActive && gCore.redraw) {
            oa.redrawGame = [] { gCore.redraw(); };
            oa.gameFrameSerial = [](int panel) { return sDrm ? sDrm->gameFrameSerial(panel) : (uint64_t)0; };
        }
        // the core's save-state files: <user folder>/states/<title id>.<slot>.cst
        oa.statePath = [](int slot) {
            if (sStatesDir.empty() || !gCheatTitleId) return std::string();
            char name[48];
            snprintf(name, sizeof(name), "/%016llX.%02d.cst", (unsigned long long)gCheatTitleId, slot);
            return sStatesDir + name;
        };
        // Updates and DLC (the core's azn_content_* calls): the menu's page lists, installs and
        // removes them. The game is the one named by its ROM's title id, as the save states are.
        static std::string sRomPath;
        sRomPath = rom;
        oa.romPath = [] { return sRomPath; };
        oa.gameTitleId = [] { return (uint64_t)gCheatTitleId; };
        // Netplay (the core's azn_net_* calls): the session is the core's, the menu asks and shows.
        if (gCore.net_host && gCore.net_find && gCore.net_found && gCore.net_join && gCore.net_leave &&
            gCore.net_poll) {
            oa.netHost = [](const std::string& name, const std::string& game) {
                return gCore.net_host(name.c_str(), game.c_str(), (uint64_t)gCheatTitleId) == AZN_OK;
            };
            oa.netFind = [](bool on) { gCore.net_find(on ? 1 : 0); };
            oa.netFound = [] {
                azn_net_session f[8] = {};
                const int n = gCore.net_found(f, 8);
                std::vector<azahar_nano::NetFound> out;
                for (int i = 0; i < n; i++) out.push_back({f[i].name, f[i].game, f[i].title_id});
                return out;
            };
            oa.netJoin = [](int index, const std::string& name) {
                return gCore.net_join(index, name.c_str()) == AZN_OK;
            };
            oa.netLeave = [] { gCore.net_leave(); };
            if (gCore.net_auto) {
                oa.netAutoGet = [] {
                    char v[PROP_VALUE_MAX] = {};
                    __system_property_get("persist.gammaos.azahar_nano.net_auto", v);
                    return v[0] != '0';
                };
                oa.netAutoSet = [](bool on) {
                    __system_property_set("persist.gammaos.azahar_nano.net_auto", on ? "1" : "0");
                    gCore.net_auto(on ? 1 : 0, sNetAutoName.c_str(), sNetAutoGame.c_str(), (uint64_t)gCheatTitleId);
                };
            }
            if (gCore.net_intent && gCore.net_state) {
                oa.netIntent = [](int* age) { return gCore.net_intent(age); };
                oa.netState = [] { return gCore.net_state(); };
            }
            if (gCore.net_path && gCore.net_door && gCore.net_hold) {
                oa.netPath = [](azahar_nano::NetPath* out) {
                    struct azn_net_path p = {};
                    const bool have = gCore.net_path(&p) != 0;
                    out->heard = p.heard;
                    out->inSession = p.in_session != 0;
                    out->rttMs = p.rtt_ms;
                    out->askedMs = p.asked_ms;
                    out->unansweredMs = p.unanswered_ms;
                    out->oneHop = p.one_hop != 0;
                    out->slowMs = p.slow_ms;
                    out->address = p.address;
                    out->door = p.door;
                    out->doorMhz = p.door_mhz;
                    return have;
                };
                oa.netDoor = [](const std::string& name, int mhz) { gCore.net_door(name.c_str(), mhz); };
                oa.netHold = [](int ms) { gCore.net_hold(ms); };
            }
            oa.netStatus = [] {
                azn_net_status st = {};
                gCore.net_poll(&st);
                azahar_nano::NetStatus out;
                out.state = st.state;
                out.note = st.note;
                out.noteName = st.note_name;
                for (int i = 0; i < st.others && i < 7; i++) out.others.push_back(st.other_names[i]);
                return out;
            };
            // (the console's model and the end of its serial number: two of one model differ)
            oa.consoleName = [] {
                char model[PROP_VALUE_MAX] = {}, serial[PROP_VALUE_MAX] = {};
                __system_property_get("ro.product.vendor.model", model);
                if (!model[0]) __system_property_get("ro.product.model", model);
                __system_property_get("ro.serialno", serial);
                std::string name = model[0] ? model : "GammaOS";
                if (name.size() > 15) name.resize(15);
                while (!name.empty() && name.back() == ' ') name.pop_back();
                const size_t n = strlen(serial);
                if (n >= 4) name += std::string(" ") + (serial + n - 4);
                return name;
            };
        }
        if (gCore.content_inspect && gCore.content_install && gCore.content_progress && gCore.content_list &&
            gCore.content_remove) {
            oa.contentInspect = [](const std::string& path, azahar_nano::ContentInfo* out) {
                azn_content_info info{};
                const int error = gCore.content_inspect(path.c_str(), &info);
                if (out) {
                    out->titleId = info.title_id;
                    out->size = info.size;
                    out->version = info.version;
                    out->kind = info.kind;
                    out->members = info.members;
                    out->compressed = info.compressed != 0;
                }
                return error;
            };
            oa.contentInstall = [](const std::string& path) { return gCore.content_install(path.c_str()); };
            oa.contentProgress = [](azahar_nano::ContentProgress* out) {
                azn_content_progress p{};
                gCore.content_progress(&p);
                out->step = p.step;
                out->error = p.error;
                out->done = p.done;
                out->total = p.total;
                out->titleId = p.title_id;
                out->version = p.version;
                out->kind = p.kind;
                out->member = p.member;
                out->members = p.members;
            };
            oa.contentList = [] {
                std::vector<azahar_nano::ContentEntry> out;
                if (!gCheatTitleId) return out;
                azn_content_entry entries[8]{};
                const int n = gCore.content_list(gCheatTitleId, sRomPath.c_str(), entries, 8);
                for (int i = 0; i < n && i < 8; i++) {
                    azahar_nano::ContentEntry e;
                    e.titleId = entries[i].title_id;
                    e.size = entries[i].size;
                    e.version = entries[i].version;
                    e.contents = entries[i].contents;
                    e.kind = entries[i].kind;
                    e.fromBundle = entries[i].from_bundle != 0;
                    out.push_back(e);
                }
                return out;
            };
            oa.contentRemove = [](uint64_t titleId) { return gCore.content_remove(titleId); };
        }
        // Cheats: the core keeps the list; the files around it are CheatDb's (the user's own
        // cheats come first in the merged file, so the first customCount indices are theirs).
        static std::string sCheatsDir;
        sCheatsDir = gCheatsDir;
        if (gCore.cheat_count && gCore.cheat_get && gCore.cheat_set_enabled && gCore.cheats_save &&
            gCore.cheats_reload) {
            oa.cheatCount = [] { return gCore.cheat_count(); };
            oa.cheatGet = [](int i, std::string* name, std::string* comments, bool* enabled) {
                char n[256] = {}, c[1024] = {};
                bool en = false;
                if (!gCore.cheat_get(i, n, sizeof(n), c, sizeof(c), &en)) return false;
                *name = n;
                *comments = c;
                *enabled = en;
                return true;
            };
            oa.cheatSetEnabled = [](int i, bool on) { gCore.cheat_set_enabled(i, on); };
            oa.cheatsSave = [] { gCore.cheats_save(); };
            oa.cheatCustomCount = [] { return gCheatCustomCount; };
            oa.cheatAddCustom = [](const std::string& name, const std::string& code, std::string* err) {
                // the core's enabled marks go to the file first, so the re-merge keeps them
                gCore.cheats_save();
                if (!azahar_nano::cheatdb::addCustom(sCheatsDir, gCheatTitleId, name, code, err)) return false;
                gCheatCustomCount = azahar_nano::cheatdb::prepare(sCheatsDir, gCheatTitleId);
                gCore.cheats_reload();
                return true;
            };
            oa.cheatRemoveCustom = [](int customIndex) {
                gCore.cheats_save();
                if (!azahar_nano::cheatdb::removeCustom(sCheatsDir, gCheatTitleId, customIndex)) return false;
                gCheatCustomCount = azahar_nano::cheatdb::prepare(sCheatsDir, gCheatTitleId);
                gCore.cheats_reload();
                return true;
            };
            oa.clearShaderCache = [] { return clearShaderCache(gCheatTitleId); };
            oa.cheatFilesHint = [] {
                char tid[24];
                snprintf(tid, sizeof(tid), "%016llX", (unsigned long long)gCheatTitleId);
                // shown in the form the user's file manager uses, not the backing path
                return "Title " + std::string(tid) + ": your cheats in " +
                       nano_storage::appPath(azahar_nano::cheatdb::customFile(sCheatsDir, gCheatTitleId)) +
                       ", the merged list in " +
                       nano_storage::appPath(azahar_nano::cheatdb::cheatFile(sCheatsDir, gCheatTitleId)) +
                       ", the database " +
                       azahar_nano::cheatdb::databasePath();
            };
        }
        oa.setLcdAlign = [](bool screen) {
            if (gCore.set_lcd_align) gCore.set_lcd_align(screen ? 1 : 0);
        };
        oa.setScreenAa = [](bool on) {
            // (the menu's row hands over the setting: not applied on an unregistered console)
            if (gCore.set_screen_aa) gCore.set_screen_aa(on && !gUnregistered.load() ? 1 : 0);
        };
        oa.setLcdShader = [](int screen, int shader) {
            if (gCore.set_lcd_shader) gCore.set_lcd_shader(screen, shader);
            // The panel that shows this screen (as its buffers were sized at launch, a panel
            // showing both by the screen of its own index) switches to its LCD (or plain)
            // buffer size now.
            if (!sDrm) return;
            bool resized = false;
            for (int panel = 0; panel < sDrm->count() && panel < 2; panel++) {
                const int sized = sPanelScreen[panel] < 0 ? panel : sPanelScreen[panel];
                if (sized == screen && sDrm->setLcdOutput(panel, shader > 0)) resized = true;
            }
            if (resized && gCore.windows_resized) gCore.windows_resized();
        };
        oa.applyScreenShaders = [] { applyScreenShaders(); };
        // The SurfaceFlinger windows are the framework's logical (already turned) space,
        // so only a DRM portrait panel draws the menu and the HUD upright by itself.
        const bool upright = drmActive && drm.isPortrait(0);
        const bool turn180 = drmActive && drm.mountRotationDeg(0) == 180;
        ANativeWindow* ovWin = drmActive ? drm.overlayWindow(0) : sf.overlayWindow(0);
        sOverlayReady = ovWin && overlay.init(ovWin, (int)widthAt(0), (int)heightAt(0), upright, oa, dataDir,
                                              turn180);
        if (!sOverlayReady) {
            ALOGE("overlay unavailable");
        } else {
            // The game's name as the home shows it (the name it handed over with the path), else
            // the game's own title in the system's language, then in English, else its file name
            // cleaned up; the menu shows the first of them its art can draw.
            std::vector<std::string> names;
            const std::string home = readHomeTitle(romArg);
            const std::string own = azahar_nano::romSmdhTitleExact(rom, azahar_nano::MenuLang::Code());
            const std::string english = azahar_nano::romSmdhTitle(rom, "en");
            const std::string file = azahar_nano::cleanRomName(rom);
            for (const std::string* n : {&home, &own, &english, &file}) names.push_back(*n);
            ALOGI("game title: the home \"%s\", its SMDH \"%s\" / \"%s\", its file \"%s\"", home.c_str(),
                  own.c_str(), english.c_str(), file.c_str());
            overlay.setGameNames(names);
            // Local wireless without the menu: the core opens a session when this game starts
            // one and joins one when it looks (azn_net_auto). On unless
            // persist.gammaos.azahar_nano.net_auto is 0; it costs nothing until the game asks.
            if (gCore.net_auto && oa.consoleName) {
                char v[PROP_VALUE_MAX] = {};
                __system_property_get("persist.gammaos.azahar_nano.net_auto", v);
                std::string shown;
                for (const std::string& n : names) {
                    if (!n.empty()) {
                        shown = n;
                        break;
                    }
                }
                sNetAutoName = oa.consoleName();
                sNetAutoGame = shown;
                gCore.net_auto(v[0] != '0', sNetAutoName.c_str(), sNetAutoGame.c_str(), (uint64_t)gCheatTitleId);
            }
        }
        // the menu's lower half: the bottom panel, when the device has it
        const bool haveBottom = drmActive ? drm.count() > 1 : sf.count() > 1;
        if (sOverlayReady && haveBottom) {
            ANativeWindow* botWin = drmActive ? drm.overlayWindow(1) : sf.overlayWindow(1);
            const bool botUpright = drmActive && drm.isPortrait(1);
            const bool botTurn = drmActive && drm.mountRotationDeg(1) == 180;
            if (botWin) overlay.initBottom(botWin, (int)widthAt(1), (int)heightAt(1), botUpright, botTurn);
        }
        if (sOverlayReady) overlay.preloadArt();
        if (sOverlayReady && prop("persist.gammaos.azahar_nano.loading_screen", "1") == "1") {
            gLoadOverlay = &overlay;
        }
        sOa = oa;
        uint32_t hw = 0, hh = 0;
        ANativeWindow* hudWin = drmActive ? drm.hudWindow(0, &hw, &hh) : sf.hudWindow(0, &hw, &hh);
        if (hudWin) sHudReady = hud.init(hudWin, (int)hw, (int)hh, upright, turn180);
        if (!sHudReady) ALOGW("fps counter unavailable (no HUD plane)");
        if (sHudReady && haveBottom) {
            uint32_t bw = 0, bh = 0;
            sHudBottomWin = drmActive ? drm.hudWindow(1, &bw, &bh) : sf.hudWindow(1, &bw, &bh);
            sHudBottomW = (int)bw;
            sHudBottomH = (int)bh;
            sHudBottomUpright = drmActive && drm.isPortrait(1);
            sHudBottomTurn = drmActive && drm.mountRotationDeg(1) == 180;
            if (!sHudBottomWin) ALOGW("no HUD plane on the bottom panel: an unregistered badge shows on the top one only");
        }
    }

    // Input: pad to the core, touch to the bottom screen window.
    azahar_nano::NanoInput input;
    sInput = &input;
    azahar_nano::InputCallbacks icb;
    // Fast forward (R3 unless bound elsewhere), while the menu is closed: each press toggles it,
    // or in Hold mode it runs while the control is held. Turning it off is always taken (a hold
    // let go after the menu opened, or during the loading screen, still ends it).
    static auto setFastForward = [](bool on, const char* why) {
        if (!gCore.set_fast_forward || on == sFastForward.load()) return;
        if (on && (gLoadScreenOn || overlay.isOpen())) return;
        if (on && netBusy()) {
            netNotice(13);
            return;
        }
        sFastForward = on;
        gCore.set_fast_forward(on ? 1 : 0);
        // The speed it runs at (Fast Forward Speed): the core's fast forward is unlimited, a
        // capped speed is a frame limit over it while it lasts (azn_set_fast_forward(0) drops it).
        if (on) applyFastForwardSpeed();
        // Back from fast forward the core returns to the full internal resolution (the scale
        // change hitch reads as slow seconds): Dynamic Resolution waits that out.
        if (!on) gDynResSettle = 5;
        sHudStatsSeq++;
        ALOGI("fast forward %s (%s)", on ? "on" : "off", why);
    };
    static auto toggleFastForward = [] {
        if (!gCore.set_fast_forward || gLoadScreenOn || overlay.isOpen()) return;
        // A bouncing switch: one toggle per 250 ms at most.
        static int64_t lastToggleNs = 0;
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        const int64_t now = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
        if (now - lastToggleNs < 250000000LL) return;
        lastToggleNs = now;
        setFastForward(!sFastForward.load(), "its shortcut");
    };
    icb.fastForwardHold = [](bool on) { setFastForward(on, "its shortcut, held"); };
    icb.fastForwardToggle = [] { toggleFastForward(); };
    // The other shortcuts write files and talk to the core: the input thread only notes them,
    // the hooks' loop below does them within a tenth of a second.
    icb.saveState = [] { gShortcuts.fetch_or(kShortcutSave); };
    icb.loadState = [] { gShortcuts.fetch_or(kShortcutLoad); };
    icb.cycleLayout = [] { gShortcuts.fetch_or(kShortcutLayout); };
    icb.menuOpen = [] { return overlay.isOpen(); };
    icb.button = [](int b, bool p) {
        // Start on the shader loading screen skips the rest of the precompile.
        if (gLoadScreenOn && p && b == AZN_BUTTON_START) {
            if (gCore.skip_preload) {
                ALOGI("loading screen: Start pressed, skipping the shader precompile");
                gCore.skip_preload();
            }
            return true;
        }
        if (overlay.isOpen()) {
            overlay.onButton(b, p);
            return true;
        }
        return gCore.button(b, p);
    };
    icb.joystick = [](int a, float x, float y) { return gCore.joystick(a, x, y); };
    icb.analogButton = [](int a, float v) { return gCore.analog_button(a, v); };
    // Touch arrives as a fraction of the panel it was made on. Each panel's touches go to the
    // window on that panel (the top one included: on the RP Duo Lite every touch used to land
    // on the bottom screen, the top panel's turned by 90 degrees), in window (buffer) pixels:
    // the panel size times its current render scale (an LCD shader switch changes it live).
    static uint32_t sPanelW[2] = {widthAt(0), bottom ? widthAt(1) : 0};
    static uint32_t sPanelH[2] = {heightAt(0), bottom ? heightAt(1) : 0};
    static auto toWindow = [](int panel, float& x, float& y) {
        const float k = sDrm ? sDrm->renderScale(panel) : 1.0f;
        x *= sPanelW[panel] * k;
        y *= sPanelH[panel] * k;
    };
    icb.touch = [](int panel, float x, float y, bool p) {
        if (overlay.isOpen()) {
            // the drawer's rows on the top panel, the menu's keyboard on the bottom one
            overlay.onTouch(panel, x, y, p);
            return;
        }
        toWindow(panel, x, y);
        if (panel == 1) gCore.secondary_touch(x, y, p);
        else gCore.touch(x, y, p);
    };
    icb.touchMoved = [](int panel, float x, float y) {
        if (overlay.isOpen()) {
            overlay.onTouchMove(panel, x, y);
            return;
        }
        toWindow(panel, x, y);
        if (panel == 1) gCore.secondary_touch_moved(x, y);
        else gCore.touch_moved(x, y);
    };
    icb.menuToggle = [] {
        if (!sOverlayReady) {
            ALOGW("menu toggle ignored: overlay not ready");
            return;
        }
        if (gLoadScreenOn) {
            ALOGW("menu toggle ignored: loading screen up");
            return;
        }
        if (overlay.isOpen()) {
            // the drawer slides out; the game goes on once it is gone (OverlayActions::resume)
            ALOGI("menu close");
            overlay.close();
            return;
        }
        ALOGI("menu open");
        if (gStallScreenOn.exchange(false)) ALOGI("stall screen closed for the menu");
        sCursor.release();   // RG52 Mini: no touch stays down behind the menu
        gCore.pause(true);
        // (the menu's thread puts its windows on the panels before its first frame)
        overlay.open();
    };
    icb.exitRequest = [] {
        ALOGI("exit requested");
        gExitRequested = true;
        gCore.stop();
    };
    // Physical lid -> emulated 3DS shell: the game sees the shell state the way it would on
    // hardware. Who sleeps the console is the "Physical Lid Closes 3DS Lid" option
    // (persist.gammaos.azahar_nano.phys_lid_close, on by default, per game like any setting).
    // On, where the lid switch is a node of its own, the input thread holds the switch, so the
    // system does not see it: the 3DS closes at once and the console only sleeps when the lid
    // is still shut after the delay (lidSleep, about 2.5 s, lid_sleep_delay_ms); an open in
    // time just opens the 3DS again. Off, or where the switch shares its node with keys the
    // system needs, the system sleeps the console the moment the lid closes, as before.
    // Either way the sleep itself is PowerManager's and sys.screen.state pauses us (below).
    icb.lid = [](bool closed) {
        ALOGI("lid %s -> shell %s", closed ? "closed" : "open", closed ? "closed" : "open");
        if (gCore.setShellOpen) gCore.setShellOpen(closed ? 0 : 1);
    };
    // RG52 Mini: the right stick as the touch cursor. Nothing moves or touches behind the menu
    // or the loading screen.
    icb.cursorStick = [](float x, float y) {
        if (overlay.isOpen() || gLoadScreenOn) sCursor.setStick(0.0f, 0.0f);
        else sCursor.setStick(x, y);
    };
    icb.cursorPress = [](bool p) {
        if (p && (overlay.isOpen() || gLoadScreenOn)) return;
        sCursor.setPressed(p);
    };
    // persist.gammaos.azahar_nano.right_stick: auto (the cursor when no touchscreen was found),
    // cursor, both (cursor and C-stick) or cstick.
    sApplyRightStick = [](const std::string& v) {
        int mode = azahar_nano::kRightStickCStick;
        if (v == "cursor") mode = azahar_nano::kRightStickCursor;
        else if (v == "both") mode = azahar_nano::kRightStickBoth;
        else if (v != "cstick" && !(sInput && sInput->hasTouchscreen())) mode = azahar_nano::kRightStickCursor;
        // An upright window is turned back by the cursor. A panel mounted turned by 180 degrees
        // needs nothing more: the core draws the window turned (azn_set_primary_turn) and the
        // HUD draws turned too, so both cancel the mount and the player sees the upright layout.
        if (mode != azahar_nano::kRightStickCStick && !sCursor.running()) {
            azahar_nano::TouchCursor::Hooks h;
            h.touch = [](float x, float y, bool p) { gCore.touch(x, y, p); };
            h.touchMoved = [](float x, float y) { gCore.touch_moved(x, y); };
            // The core's window is the panel times its render scale (toWindow above).
            h.sizes = [](uint32_t* ww, uint32_t* wh, uint32_t* pw, uint32_t* ph) {
                const float k = sDrm ? sDrm->renderScale(0) : 1.0f;
                *pw = sPanelW[0];
                *ph = sPanelH[0];
                *ww = (uint32_t)std::lround(sPanelW[0] * k);
                *wh = (uint32_t)std::lround(sPanelH[0] * k);
            };
            // (as the game sees them: the config, else the core's default)
            h.config = [](const char* s, const char* k) { return configEffective(s, k); };
            h.upright = [] {
                return sCoreUpright >= 0 ? sCoreUpright == 1
                                         : configGet("Layout", "upright_screen") == "true";
            };
            if (!sCursor.start(gCore.handle, h)) mode = azahar_nano::kRightStickCStick;
        } else if (mode == azahar_nano::kRightStickCStick) {
            sCursor.stop();
        }
        if (sInput) sInput->setRightStickMode(mode);
        ALOGI("right stick: %s -> %s", v.c_str(),
              mode == azahar_nano::kRightStickCursor ? "touch cursor"
              : mode == azahar_nano::kRightStickBoth ? "C-stick and touch cursor" : "C-stick");
    };
    // The sleep and the wake of a held lid switch go through the home's sleep services
    // (sys.gammaos.nano.dosleep / dowake: init sends PowerManager the sleep or the wake key),
    // the way the other emulators sleep their sessions.
    static std::atomic<bool> sLidSlept{false};
    icb.lidSleep = [] {
        if (prop("sys.screen.state", "") == "off") {
            ALOGI("lid: still shut after the delay, the console sleeps already");
            return;
        }
        ALOGI("lid: still shut after the delay, the console sleeps");
        sLidSlept = true;
        property_set("sys.gammaos.nano.dowake", "0");
        property_set("sys.gammaos.nano.dosleep", "1");
    };
    icb.lidWake = [] {
        // (opened within the delay: nothing sleeps, the game just goes on)
        if (!sLidSlept.exchange(false) && prop("sys.screen.state", "") != "off") return;
        ALOGI("lid: open, the console wakes");
        property_set("sys.gammaos.nano.dosleep", "0");
        property_set("sys.gammaos.nano.dowake", "1");
    };
    icb.captured = [](int phys) { overlay.onCapture(phys); };
    input.setLidDelay(azahar_nano::settings::getBool("persist.gammaos.azahar_nano.phys_lid_close", true));
    input.start(icb, bottom != nullptr, bottom ? 1 : 0);
    sApplyRightStick(prop("persist.gammaos.azahar_nano.right_stick", "auto"));

    // Core performance stats every 2 s while running (persist.gammaos.azahar_nano.perf_log=1
    // or always during bring-up).
    static azahar_nano::InputCallbacks* sIcb = nullptr;
    sIcb = &icb;
    static bool sPaceToPanel = false;
    static double sPaceScale = 1.0;
    sPaceToPanel = prop("persist.gammaos.azahar_nano.pace_to_panel", "1") == "1";
    // Sleep: in the DRM session the framework owns the power key and the lid and puts the device
    // to sleep, but the panels are ours: without this the 3DS kept emulating, playing audio and
    // lighting both panels behind a sleeping device. Follow sys.screen.state (PowerManager keeps
    // it in step with wakefulness in nano mode): pause the core and turn the backlights off, then
    // relight at the saved level and resume what we paused.
    std::thread sleepWatch([] {
        const prop_info* pi = nullptr;
        while (!pi && !gExitRequested) {
            pi = __system_property_find("sys.screen.state");
            if (!pi) usleep(500 * 1000);
        }
        uint32_t serial = 0;
        bool asleep = false, pausedForSleep = false, sinkSwapped = false;
        while (!gExitRequested) {
            char v[PROP_VALUE_MAX] = {};
            __system_property_read(pi, nullptr, v);
            const bool off = strcmp(v, "off") == 0;
            if (off && !asleep) {
                asleep = true;
                sCursor.release();   // RG52 Mini: no touch stays down through the sleep
                pausedForSleep = !overlay.isOpen();
                if (pausedForSleep) {
                    gSleepPaused = true;
                    gCore.pause(true);
                }
                azahar_nano::gpuBusRelease();   // (the perf loop holds it again once the game runs)
                // The menu's pause or ours: either way the core sits in its pause loop, where
                // the sleep flag swaps the audio sink out so no stream blocks the suspend.
                // The core's sleep swaps the AAudio sink for the null sink inside the pause and
                // stops the real microphone a game samples: a paused core's streams still run,
                // AudioFlinger holds its AudioMix and AudioIn wakelocks for them and keeps the
                // speaker amplifier on, and the device does not suspend. (It was off while
                // audioserver was stopped for the sleep; that stop is gone: the framework's own
                // waits on audioserver restarted system_server.)
                // persist.gammaos.azahar_nano.sleep_sink_swap=0 leaves the streams running.
                sinkSwapped = gCore.sleep &&
                        prop("persist.gammaos.azahar_nano.sleep_sink_swap", "1") != "0";
                if (sinkSwapped) gCore.sleep(true);
                if (sInput) sInput->setParked(true);   // a Back held under the sleep must not exit
                // Из Android подсветку гасит и возвращает сам Android, а уровень nano
                // (persist.gammaos.nano.brightness) сбил бы яркость системы.
                if (!gHostApp) android::nanobl::nanoBacklightSet(0);
                android::nano_session_hw::releaseClusterCores();   // the cores may sleep with the device
                android::nano_session_hw::dpClkRestore();
                ALOGI("sleep: screen off, core %s, backlights off",
                      pausedForSleep ? "paused" : "left as the menu has it");
            } else if (!off && asleep) {
                asleep = false;
                if (!gHostApp) android::nanobl::nanoBacklightSet(azahar_nano::brightnessLevel());
                if (sInput) sInput->setParked(false);
                android::nano_session_hw::holdClusterCores("sys.gammaos.azahar_nano.core_ctl_hold");
                if (sinkSwapped) gCore.sleep(false);
                sinkSwapped = false;
                if (pausedForSleep) {
                    gCore.pause(false);
                    gDynResSettle = 5;
                    gSleepPaused = false;
                }
                pausedForSleep = false;
                ALOGI("sleep: screen on, backlights restored");
            }
            // Wakes on the next change of the property (1 s cap so exit is noticed).
            timespec ts = {1, 0};
            __system_property_wait(pi, serial, &serial, &ts);
        }
    });
    sleepWatch.detach();

    std::thread perfThread([] {
        uint64_t lastFlips = 0;
        int64_t lastFlipNs = 0;
        float blitFps = 0.0f;
        int hostGone = 0;
        while (!gExitRequested) {
            for (int i = 0; i < 10 && !gExitRequested; i++) {
                usleep(100 * 1000);
                // sys.gammaos.azahar_nano.quit=1: leave through the normal exit path (the
                // save of the running state and session_done), as long-press Back does.
                // AzaharSf sets it when its activity goes away mid-session.
                // RG52 Mini: only once the game runs. Before that gCore.stop() does nothing,
                // the game would start anyway and this thread would stop watching; a quit
                // set while the game loads waits for it. A stale one from a killed session
                // is cleared by azahar-nano.rc when the next session starts.
                if (gCore.is_running() && prop("sys.gammaos.azahar_nano.quit", "") == "1") {
                    property_set("sys.gammaos.azahar_nano.quit", "");
                    ALOGI("quit requested");
                    gExitRequested = true;
                    if (gCore.stop) gCore.stop();   // the core runs until told, as in onTerm
                    break;
                }
                // RG52 Mini: перезапуск при смене HDMI (см. kHdmiSlot). После перезапуска -
                // загрузка слота через секунду после старта игры.
                if (gHdmiResume && gCore.is_running()) {
                    static int sWait = 0;
                    if (++sWait >= 10) {
                        gHdmiResume = false;
                        ALOGI("HDMI restart: loading slot %d", kHdmiSlot);
                        if (sOa.loadState) sOa.loadState(kHdmiSlot);
                    }
                }
                if (gHdmiWatch && !gHdmiResume && gCheatTitleId && gCore.is_running() &&
                    !gSleepPaused) {
                    static int sPoll = 0, sChanged = 0;
                    if (++sPoll >= 5) {
                        sPoll = 0;
                        sChanged = hdmiConnected() != gHdmiAtStart ? sChanged + 1 : 0;
                    }
                    // 1,5 с подряд в новом состоянии: дребезг разъёма игру не перезапускает.
                    if (sChanged >= 3) {
                        sChanged = 0;
                        ALOGI("HDMI %s mid-game: saving to slot %d to restart on the new output",
                              gHdmiAtStart ? "disconnected" : "connected", kHdmiSlot);
                        // Новый файл слота (ядро пишет его под временным именем и
                        // переименовывает) - знак, что сохранение готово.
                        const std::string path = hdmiSlotPath();
                        unlink(path.c_str());
                        if (overlay.isOpen()) overlay.close();
                        gSetOverlayActive(0, false);
                        gCore.pause(false);
                        gDynResSettle = 5;
                        gCore.save_state(kHdmiSlot);
                        bool saved = false;
                        for (int t = 0; t < 300 && !gExitRequested && !saved; t++) {
                            usleep(100 * 1000);
                            saved = access(path.c_str(), F_OK) == 0;
                        }
                        if (saved) {
                            gHdmiRestart = true;
                            gExitRequested = true;
                            if (gCore.stop) gCore.stop();
                            break;
                        }
                        // Без сохранения не перезапускаем: игра идёт дальше, как есть.
                        ALOGE("HDMI restart: slot %d was not written, staying on this output",
                              kHdmiSlot);
                        gHdmiWatch = false;
                    }
                }
                dynResFast();
                {
                    static bool sFirst = true;
                    android::colormatrix::Matrix top, bottom;
                    const bool t = android::colormatrix::pollScreen(android::colormatrix::kTop, &top);
                    const bool b = android::colormatrix::pollScreen(android::colormatrix::kBottom, &bottom);
                    if (t || b || sFirst) {
                        sFirst = false;
                        if (gCore.set_color_matrix) { gCore.set_color_matrix(0, top.m, 12); gCore.set_color_matrix(1, bottom.m, 12); }
                        // the HUD and overlay are their own DRM planes: no compositor corrects them
                        if (sDrm) { hud.setColorMatrix(top.m); overlay.setColorMatrix(top.m, bottom.m); }
                    }
                }
                // The shortcuts bound in Button Mapping. They do what the menu's own rows do,
                // through the same actions: Save state and Load state on the slot those rows
                // show (the save with the HUD's "Saving" notice and the slot's backup), the
                // layout as the Top Panel row of Display writes it (config.ini or the game's
                // override, then a settings reload). Not while the menu or the loading screen
                // is up, nor asleep, where the menu's rows cannot be reached either.
                if (const int asked = gShortcuts.exchange(0)) {
                    if (!gCore.is_running() || overlay.isOpen() || gLoadScreenOn || gSleepPaused) {
                        ALOGI("shortcut: ignored (the menu or the loading screen is up, or the game sleeps)");
                    } else {
                        const int slot = overlay.stateSlot();
                        const std::string state = sOa.statePath ? sOa.statePath(slot) : std::string();
                        if ((asked & kShortcutSave) && sOa.saveState) {
                            // (the slot's picture is the menu's frozen game: there is none to
                            // take here, and the old one would show another moment)
                            if (!state.empty()) unlink((state + ".thumb").c_str());
                            ALOGI("shortcut: save state, slot %d", slot);
                            sOa.saveState(slot);
                        } else if ((asked & kShortcutLoad) && sOa.loadState) {
                            struct stat st {};
                            if (state.empty() || stat(state.c_str(), &st) != 0 || st.st_size <= 0) {
                                ALOGI("shortcut: load state, slot %d holds no save state", slot);
                            } else {
                                ALOGI("shortcut: load state, slot %d", slot);
                                sOa.loadState(slot);
                            }
                        }
                        if ((asked & kShortcutLayout) && sOa.setConfig && sOa.reloadSettings) {
                            // the Top Panel row's choices, in its order
                            static const struct { const char* value; const char* name; } kLayouts[] = {
                                {"1", "Top Screen"}, {"0", "Both Screens"}, {"2", "Large Screen"},
                                {"3", "Side by Side"}, {"4", "Hybrid"}};
                            std::string cur = sOa.getConfig ? sOa.getConfig("Layout", "layout_option") : std::string();
                            if (cur.empty() && sOa.getConfigDefault) cur = sOa.getConfigDefault("Layout", "layout_option");
                            int at = -1;
                            for (int i = 0; i < 5; i++) if (cur == kLayouts[i].value) at = i;
                            const int next = (at + 1) % 5;
                            ALOGI("shortcut: screen layout %s -> %s", at >= 0 ? kLayouts[at].name : cur.c_str(), kLayouts[next].name);
                            sOa.setConfig("Layout", "layout_option", kLayouts[next].value);
                            sOa.reloadSettings();
                        }
                    }
                }
                // Test hooks (adb): sys.gammaos.azahar_nano.menu=1 toggles the menu,
                // sys.gammaos.azahar_nano.menu_nav=up|down|left|right|a|b presses a key.
                if (prop("sys.gammaos.azahar_nano.menu", "") == "1") {
                    property_set("sys.gammaos.azahar_nano.menu", "");
                    if (sIcb && sIcb->menuToggle) sIcb->menuToggle();
                }
                // The power key held: the framework answers it by asking the home for its power
                // menu (sys.gammaos.nano.nav=powermenu, PhoneWindowManager), and the home is not
                // running while a game has the panels, so nothing happened and the request was
                // still there for the home to open when the game ended. This game's own menu is
                // what a held power key opens here (its last rows leave the game or power the
                // console off); held again with the menu open, it closes it.
                if (prop("sys.gammaos.nano.nav", "") == "powermenu") {
                    property_set("sys.gammaos.nano.nav", "");
                    if (sIcb && sIcb->menuToggle) sIcb->menuToggle();
                }
                // sys.gammaos.azahar_nano.ff=1|0: fast forward on or off (what its shortcut
                // does), at the Fast Forward Speed, for speed measurements from a script.
                const std::string ffReq = prop("sys.gammaos.azahar_nano.ff", "");
                if (!ffReq.empty()) {
                    property_set("sys.gammaos.azahar_nano.ff", "");
                    setFastForward(ffReq == "1", "test hook");
                }
                // sys.gammaos.azahar_nano.load_state=N / save_state=N: direct slot
                // access for scripted tests (the request runs on the emulation loop).
                const std::string ld = prop("sys.gammaos.azahar_nano.load_state", "");
                if (!ld.empty()) {
                    property_set("sys.gammaos.azahar_nano.load_state", "");
                    const int slot = atoi(ld.c_str());
                    if (slot > 0 && sOa.loadState) { ALOGI("hook: load state %d", slot); sOa.loadState(slot); }
                }
                // sys.gammaos.azahar_nano.save_at="FRAME:SLOT[,FRAME:SLOT...]": save state SLOT once
                // the emulated frame number (the counter's FRAME row) reaches FRAME, for states
                // made just before a moment seen in a screen recording. Read when it changes;
                // checked every pass (100 ms, about 6 frames). SLOT 0 saves nothing and only logs
                // the moment (tests that measure between two points of emulated time).
                {
                    static std::string sSaveAtText;
                    static std::vector<std::pair<uint64_t, int>> sSaveAt;
                    const std::string at = prop("sys.gammaos.azahar_nano.save_at", "");
                    if (at != sSaveAtText) {
                        sSaveAtText = at;
                        sSaveAt.clear();
                        size_t p0 = 0;
                        while (p0 < at.size()) {
                            const size_t comma = at.find(',', p0);
                            const std::string one = at.substr(p0, comma == std::string::npos ? std::string::npos : comma - p0);
                            const size_t colon = one.find(':');
                            if (colon != std::string::npos) {
                                const uint64_t frame = strtoull(one.substr(0, colon).c_str(), nullptr, 10);
                                const int slot = atoi(one.substr(colon + 1).c_str());
                                if (frame > 0 && slot >= 0) sSaveAt.push_back({frame, slot});
                            }
                            if (comma == std::string::npos) break;
                            p0 = comma + 1;
                        }
                        ALOGI("hook: %zu saves by frame number asked", sSaveAt.size());
                    }
                    if (!sSaveAt.empty() && gCore.vblank_count && gCore.is_running()) {
                        const uint64_t now = gCore.vblank_count();
                        for (auto it = sSaveAt.begin(); it != sSaveAt.end();) {
                            if (now < it->first) { ++it; continue; }
                            if (it->second == 0) {
                                ALOGI("hook: frame %llu reached (%llu) at %.3f s", (unsigned long long)it->first,
                                      (unsigned long long)now, monoNs() * 1e-9);
                                it = sSaveAt.erase(it);
                                continue;
                            }
                            ALOGI("hook: frame %llu reached (%llu): save state %d", (unsigned long long)it->first,
                                  (unsigned long long)now, it->second);
                            if (sOa.saveState) sOa.saveState(it->second);
                            else if (gCore.save_state) { gSavingSinceNs.store(monoNs()); gCore.save_state(it->second); }
                            it = sSaveAt.erase(it);
                        }
                    }
                }
                const std::string sv = prop("sys.gammaos.azahar_nano.save_state", "");
                if (!sv.empty()) {
                    property_set("sys.gammaos.azahar_nano.save_state", "");
                    const int slot = atoi(sv.c_str());
                    if (slot > 0 && sOa.saveState) { ALOGI("hook: save state %d", slot); sOa.saveState(slot); }
                    else if (slot > 0 && gCore.save_state) { gSavingSinceNs.store(monoNs()); gCore.save_state(slot); }
                }
                // sys.gammaos.azahar_nano.pause=1/0: freeze the game for screenshot
                // comparisons (no menu drawn).
                const std::string pz = prop("sys.gammaos.azahar_nano.pause", "");
                if (!pz.empty()) {
                    property_set("sys.gammaos.azahar_nano.pause", "");
                    ALOGI("hook: pause %s", pz.c_str());
                    gCore.pause(pz == "1");
                }
                // sys.gammaos.azahar_nano.lcd="<top> <bottom>": switch the LCD shaders and the
                // panels' LCD buffer sizes to exactly these (scripted tests; the settings and the
                // screen shader rule are not involved, the next menu change applies the rule).
                const std::string lcdSet = prop("sys.gammaos.azahar_nano.lcd", "");
                if (!lcdSet.empty()) {
                    property_set("sys.gammaos.azahar_nano.lcd", "");
                    int t = 0, b = 0;
                    if (gUnregistered.load()) {
                        ALOGI("hook: lcd ignored, the console is not registered");
                    } else if (sscanf(lcdSet.c_str(), "%d %d", &t, &b) == 2 && sOa.setLcdShader) {
                        ALOGI("hook: lcd %d %d", t, b);
                        std::lock_guard<std::mutex> lk(gScreenShaderMu);
                        sOa.setLcdShader(0, t);
                        sOa.setLcdShader(1, b);
                    }
                }
                // sys.gammaos.azahar_nano.res_scale=<factor>: the core's live internal resolution,
                // as Dynamic Resolution sets it (0 back to the configured one), for scripted
                // checks of the scale paths. config.ini is not touched.
                const std::string resScale = prop("sys.gammaos.azahar_nano.res_scale", "");
                if (!resScale.empty()) {
                    property_set("sys.gammaos.azahar_nano.res_scale", "");
                    char* end = nullptr;
                    const double f = strtod(resScale.c_str(), &end);
                    if (!gCore.set_resolution_scale) {
                        ALOGW("hook: res_scale %s ignored, the core has no live resolution scale",
                              resScale.c_str());
                    } else if (end == resScale.c_str() || *end != '\0' || !std::isfinite(f)) {
                        ALOGW("hook: res_scale \"%s\" is not a number", resScale.c_str());
                    } else {
                        ALOGI("hook: live resolution %gx%s", f, f == 0.0 ? " (the configured one)" : "");
                        gCore.set_resolution_scale((float)f);
                    }
                }
                // sys.gammaos.azahar_nano.menu_nav=<command> (Overlay::nav: up, down, left, right,
                // a, b, x, y, l, r, zl, zr, start, select, row:<label>, type:<text>, tap:<x>,<y>,
                // tapt:<x>,<y>), and menu_shot=<prefix>: the next menu frame of both panels as PPM.
                const std::string nav = prop("sys.gammaos.azahar_nano.menu_nav", "");
                if (!nav.empty()) {
                    property_set("sys.gammaos.azahar_nano.menu_nav", "");
                    if (overlay.isOpen()) overlay.nav(nav);
                }
                const std::string menuShot = prop("sys.gammaos.azahar_nano.menu_shot", "");
                if (!menuShot.empty()) {
                    property_set("sys.gammaos.azahar_nano.menu_shot", "");
                    // (the menu's next frame, or the next notice: the loading or the stall screen)
                    overlay.requestShot(menuShot);
                }
            }
            // Low memory on a console with little RAM (ro.config.low_ram): an RG DS Plus (1 GB)
            // resets outright when a heavy game runs it out of memory, and everything since
            // the last save is lost. With MemAvailable under the limit for three seconds in a
            // row the game is saved to the last state slot (the slot's old state goes to
            // states/backup as with any save) and closed with a notice instead.
            // persist.gammaos.azahar_nano.lowmem_exit=0 turns it off, lowmem_exit_mb sets the
            // limit (45), sys.gammaos.azahar_nano.lowmem_test=1 runs it once now.
            {
                static const bool sWatch = property_get_bool("ro.config.low_ram", false) &&
                                           prop("persist.gammaos.azahar_nano.lowmem_exit", "1") != "0";
                static const long sLimitKb =
                    1024L * std::max(16, atoi(prop("persist.gammaos.azahar_nano.lowmem_exit_mb", "45").c_str()));
                static int sLowSeconds = 0;
                bool test = false;
                if (prop("sys.gammaos.azahar_nano.lowmem_test", "") == "1") {
                    property_set("sys.gammaos.azahar_nano.lowmem_test", "");
                    test = true;
                }
                long availKb = -1;
                if (sWatch || test) {
                    if (FILE* f = fopen("/proc/meminfo", "re")) {
                        char line[128];
                        while (fgets(line, sizeof(line), f)) {
                            if (sscanf(line, "MemAvailable: %ld kB", &availKb) == 1) break;
                        }
                        fclose(f);
                    }
                }
                const bool playing = gCore.is_running() && !gExitRequested && !gLoadScreenOn && !gSleepPaused;
                if (sWatch && playing && availKb >= 0 && availKb < sLimitKb) sLowSeconds++;
                else sLowSeconds = 0;
                if (playing && (test || sLowSeconds >= 3)) {
                    ALOGW("low memory: %ld kB available (limit %ld kB), saving to slot %d and closing the game",
                          availKb, sLimitKb, kLowMemorySlot);
                    sLowSeconds = 0;
                    const int slot = kLowMemorySlot;
                    const std::string path = sOa.statePath ? sOa.statePath(slot) : std::string();
                    struct stat before {};
                    const bool had = !path.empty() && stat(path.c_str(), &before) == 0;
                    bool saved = false;
                    // (no state while a local wireless session runs: the other console's game goes on)
                    if (!path.empty() && sOa.saveState && !netBusy()) {
                        if (overlay.isOpen()) gCore.pause(false);
                        sOa.saveState(slot);
                        // The emulation loop writes it; done when the file is new and has stopped growing.
                        off_t lastSize = -1;
                        for (int i = 0; i < 200 && !saved; i++) {   // 20 s at most
                            usleep(100 * 1000);
                            struct stat now {};
                            if (stat(path.c_str(), &now) != 0 || now.st_size == 0) continue;
                            const bool fresh = !had || now.st_mtim.tv_sec != before.st_mtim.tv_sec ||
                                               now.st_mtim.tv_nsec != before.st_mtim.tv_nsec;
                            if (fresh && now.st_size == lastSize) saved = true;
                            lastSize = now.st_size;
                        }
                        if (saved) fixMediaTree(sStatesDir);
                    }
                    ALOGW("low memory: state %s", saved ? "saved" : "not saved");
                    gCore.pause(true);
                    if (gLoadOverlay) {
                        azahar_nano::Overlay::Notice n;
                        n.title = "Low memory";
                        n.line = azahar_nano::MenuLang::T("The game was closed to keep the console running.");
                        n.note = saved ? azahar_nano::MenuLang::F("Your game was saved to state slot %d.", slot)
                                       : azahar_nano::MenuLang::T("The game could not be saved to a state.");
                        gStallScreenOn = false;
                        gLoadScreenOn = true;   // the notice has the panels, as the loading screen does
                        setNoticePanels(true);
                        // (5 s by the clock: a frame of the notice can take a second
                        // while the console is this short of memory)
                        const int64_t until = monoNs() + 5000000000LL;
                        do {
                            gLoadOverlay->renderNotice(n);
                            usleep(100 * 1000);
                        } while (monoNs() < until);
                    }
                    gExitRequested = true;
                    gCore.pause(false);
                    gCore.stop();
                }
            }
            // RG52 Mini: сеанс из Android держит прокладка AzaharSf. Если её процесс убит
            // (обновление пакета, нехватка памяти), onDestroy с quit не приходит, и слой игры
            // остался бы поверх лаунчера, а клавиши уходили бы ему. Два промаха подряд
            // (около 2 с) - выход тем же путём, что и quit; как и quit, только когда игра уже
            // идёт (до этого gCore.stop() ничего не делает).
            if (gHostApp && !gExitRequested && gCore.is_running()) {
                if (hostAlive()) {
                    hostGone = 0;
                } else if (++hostGone >= 2) {
                    ALOGW("host AzaharSf is gone, quitting");
                    gExitRequested = true;
                    if (gCore.stop) gCore.stop();
                }
            }
            if (gExitRequested || !gCore.is_running()) continue;
            // Pace the emulator to the top panel's real refresh: one emulated frame
            // per vblank, so no frame is dropped or repeated every few seconds.
            if (sDrm && sPaceToPanel) {
                const double periodNs = sDrm->measuredPeriodNs(0);
                // Timing steer (persist.gammaos.azahar_nano.pace_offset, off unless the device turns it
                // on: the RP Duo Lite vendor sets 1): the rate
                // match above keeps one emulated frame per vblank but leaves the vblank offset where it
                // happens to be, so a finished frame waited 0 to 16 ms (8 to 11 ms median) for
                // its vblank. Trim the scale by at most pace_offset_max_ppm (10000 = 10 ms of offset
                // a second, quick enough to win back a stall within 2 s; audio stretching covers the
                // brief speed change) until the median ready -> scanout wait sits at the target
                // (pace_offset_target_us, 7000 to start, adapted below).
                static int sOffsetOn = -1, sMaxPpm = 10000;
                static double sTargetUs = -1.0;
                static int sCleanSecs = 0;
                static std::vector<int32_t> sWaits;
                if (sOffsetOn < 0) {
                    sOffsetOn = prop("persist.gammaos.azahar_nano.pace_offset", "0") == "1" ? 1 : 0;
                    sMaxPpm = atoi(prop("persist.gammaos.azahar_nano.pace_offset_max_ppm", "10000").c_str());
                    sTargetUs = atof(prop("persist.gammaos.azahar_nano.pace_offset_target_us", "7000").c_str());
                }
                double steer = 0.0;
                sDrm->takeReadyWaits(0, sWaits);
                static std::vector<int32_t> sWaits1;   // the bottom panel's, this second
                {
                    // Every 10 s per panel: how long shown frames waited between their GPU fence and
                    // the scanout (p10/p50/p90, the frame-ready-to-visible latency the presenter adds)
                    // and the flip gaps over 20 ms (a repeated frame).
                    static std::vector<int32_t> sWin[2];
                    static uint64_t sWinGaps[2] = {0, 0};
                    static int sWinSecs = 0;
                    sWin[0].insert(sWin[0].end(), sWaits.begin(), sWaits.end());
                    if (sDrm->count() > 1) {
                        sWaits1.clear();
                        sDrm->takeReadyWaits(1, sWaits1);
                        sWin[1].insert(sWin[1].end(), sWaits1.begin(), sWaits1.end());
                    }
                    if (++sWinSecs >= 10) {
                        sWinSecs = 0;
                        for (int k = 0; k < sDrm->count() && k < 2; k++) {
                            std::vector<int32_t>& w = sWin[k];
                            const uint64_t gaps = sDrm->longGapCount(k);
                            if (!w.empty()) {
                                std::sort(w.begin(), w.end());
                                ALOGI("latency: panel %d ready->scanout p10 %d p50 %d p90 %d us (n=%zu), flip gaps over 20 ms %llu in 10 s",
                                      k, w[w.size() / 10], w[w.size() / 2], w[w.size() * 9 / 10], w.size(),
                                      (unsigned long long)(gaps - sWinGaps[k]));
                            }
                            sWinGaps[k] = gaps;
                            w.clear();
                        }
                    }
                }
                {
                    // DP phase lock (RP Duo Lite, NanoSessionHw.h): each panel flips a frame as soon as
                    // it is ready, so a panel's ready -> scanout wait is set by where its vblank sits
                    // after the frames finish. The DP's vblank drifts freely against the DSI's, which
                    // put the bottom panel anywhere from level with the top to a whole period behind.
                    // Trim the DP pixel clock until the bottom panel's median wait matches the top's:
                    // both panels then show each frame together and the timing steer (pace_offset) shortens
                    // both. A wait over a period is never wrapped, as in the timing steer: the bottom
                    // panel is then a whole frame behind (each frame waits for the previous flip), and
                    // only an earlier DP vblank carries it out of that (the wrapped version slowed the
                    // DP instead and took ~40 s to settle on Mario Kart 7).
                    // sys.gammaos.azahar_nano.dp_phase_lock=0 disables it.
                    static int sDpLock = -1;
                    namespace hw = android::nano_session_hw;
                    if (sDpLock < 0 && sDrm->count() > 1) {
                        sDpLock = prop("sys.gammaos.azahar_nano.dp_phase_lock", "1") == "1" && hw::dpClkReady() ? 1 : 0;
                        if (sDpLock) ALOGI("DP phase lock on (DP pixel clock base %ld kHz)", hw::gDpClkBase);
                    }
                    if (sDpLock > 0 && periodNs > 0.0 && sWaits.size() >= 30 && sWaits1.size() >= 30) {
                        std::vector<int32_t> top(sWaits), bot(sWaits1);
                        std::nth_element(top.begin(), top.begin() + top.size() / 2, top.end());
                        std::nth_element(bot.begin(), bot.begin() + bot.size() / 2, bot.end());
                        const int t = top[top.size() / 2], b = bot[bot.size() / 2];
                        const int err = b - t;   // > 0: the DP vblank must come earlier
                        static hw::DpClkLock sClk;
                        const int trim = sClk.step(err);
                        hw::dpClkTrim(trim);
                        static int sDpLog = 0;
                        if (sDpLog++ % 10 == 0)
                            ALOGI("DP phase lock: ready -> scanout median top %d bottom %d us, trim %+d kHz (clock %ld)",
                                  t, b, trim, hw::gDpClkSet);
                    }
                }
                const int fixedPpmNow = atoi(prop("sys.gammaos.azahar_nano.pace_offset_fixed_ppm", "0").c_str());
                if ((sOffsetOn || fixedPpmNow != 0) && periodNs > 0.0 && sWaits.size() >= 30) {
                    // Measured on the RP Duo Lite (Kirby, fixed drift sweep): the wait is a
                    // sawtooth over the vblank offset, falling steadily from ~28 ms to a floor of ~4.5 ms
                    // (the presenter keeps one commit in flight) and jumping back up past it.
                    // Later always lowers the wait: below a period straight to the target, above
                    // it through one repeated frame (see the error below). The target
                    // adapts to misses (below).
                    const double perUs = periodNs / 1000.0;
                    std::sort(sWaits.begin(), sWaits.end());
                    const double med = sWaits[sWaits.size() / 2];
                    size_t miss = 0;
                    for (int32_t w : sWaits) if (w > perUs) miss++;
                    if (sTargetUs < 0) sTargetUs = 7000.0;
                    // Misses decide the margin. A second with more than 2 frames past a period while the
                    // lock holds (median within 1.5 ms of the target), or straight after a locked second
                    // (the first miss puts every later frame a period behind, so that second no longer
                    // reads as locked), means the tail crosses the edge: the target rises 1 ms, to 12 ms
                    // at most. 60 clean locked seconds lower it 0.5 ms, to 6 ms at least. Seconds spent
                    // steering (after a load or an emulator stall) say nothing about the margin, and
                    // neither do the fastest frames: the shortest wait the panel allows is ~4.5-5 ms, so a
                    // held lock always has a p10 near it (the older p10 < 5 ms rule pinned the target at
                    // 12.5 ms). Measured on Mario Kart 7: at a fixed 6 ms target, GPU jitter crossed the
                    // edge several times a minute, each a repeated frame.
                    static bool sWasLocked = false;
                    const bool locked = std::fabs(med - sTargetUs) < 1500.0;
                    const bool tailMiss = miss > 2 && (locked || sWasLocked);
                    sWasLocked = locked && miss <= 2;
                    if (tailMiss) {
                        if (sTargetUs < 12000.0) sTargetUs += 1000.0;
                        sCleanSecs = 0;
                    } else if (locked && miss == 0 && ++sCleanSecs >= 60) {
                        sCleanSecs = 0;
                        if (sTargetUs > 6000.0) sTargetUs -= 500.0;
                    }
                    // > 0: later, < 0: earlier. A wait over a period is never wrapped: it is a frame that
                    // became ready while the previous flip was still in flight (one frame just missed its
                    // vblank), and from then on every frame does the same, a whole period of extra latency
                    // at any offset. Moving earlier keeps that state; moving later carries the frames past
                    // the vblank, one repeated frame drops the extra period, and the wait then settles on
                    // the target (the older wrap held Kirby at 20-31 ms waits, missed 60 of 60).
                    const double err = med - sTargetUs;
                    steer = err / 2.0 / 1e6;
                    const double lim = sMaxPpm / 1e6;
                    if (steer > lim) steer = lim;
                    if (steer < -lim) steer = -lim;
                    // Sweep diagnostic: a fixed drift walks the offset through whole periods.
                    const int fixedPpm = atoi(prop("sys.gammaos.azahar_nano.pace_offset_fixed_ppm", "0").c_str());
                    if (fixedPpm != 0) steer = fixedPpm / 1e6;
                    else if (!sOffsetOn) steer = 0.0;
                    static uint64_t sLastGaps = 0;
                    const uint64_t gaps = sDrm->longGapCount(0);
                    static int sLog = 0;
                    if (fixedPpm != 0 || sLog++ % 5 == 0)
                        ALOGI("pace offset: ready->scanout p10 %d p50 %.0f p90 %d us (n=%zu, missed %zu, gaps %llu), target %.0f, steer %+.0f ppm",
                              sWaits[sWaits.size() / 10], med, sWaits[sWaits.size() * 9 / 10], sWaits.size(), miss,
                              (unsigned long long)(gaps - sLastGaps), sTargetUs, steer * 1e6);
                    sLastGaps = gaps;
                }
                if (periodNs > 0.0) {
                    // The emulated frame is the 3DS's, 4481136 ARM11 cycles at 268111856 Hz (59.8261
                    // a second), not a 60th of a second: scaling by the panel period over 1/60 s left
                    // the emulator at 59.83 frames a second on a 60.000 Hz panel, a repeated frame
                    // every ~6 s (10-14 flip gaps a minute in Kirby and Mario Kart 7 on the RP Duo
                    // Lite). Audio stretching absorbs the 0.29% speed-up.
                    constexpr double k3dsFrameNs = 1e9 * 4481136.0 / 268111856.0;
                    // A panel faster than the 3DS (RP Duo: 120 Hz) shows each emulated frame for a
                    // whole number of refreshes: pace against that many periods, or the scale put the
                    // emulator at the panel rate (double speed at 120 Hz). Rounds to 1 on the 60 Hz
                    // panels, where nothing changes.
                    const double perFrame = std::max(1.0, std::round(k3dsFrameNs / periodNs));
                    const double scale = periodNs * perFrame / k3dsFrameNs * (1.0 + steer);
                    if (std::fabs(scale - sPaceScale) > 2e-6) {
                        const bool logIt = steer == 0.0;
                        sPaceScale = scale;
                        gCore.set_pace_scale(scale);
                        if (logIt) ALOGI("pace: top panel %.3f Hz measured, scale %.5f", 1e9 / periodNs, scale);
                    }
                }
            }
            azn_perf_stats st{};
            gCore.get_perf_stats(&st);
            ALOGI("perf: game %.1f fps, system %.1f fps, speed %.0f%%, vblank %.2f ms, gpu %.2f ms, shown %.1f",
                  st.game_fps, st.system_fps, st.emulation_speed * 100.0,
                  st.time_vblank_interval * 1000.0, st.time_gpu * 1000.0, (double)sHudBlitFps.load());
            // (ten seconds of the game running: this start got through, see shaderStartBegin)
            {
                static int ranSeconds = 0;
                if (!gLoadScreenOn && st.game_fps > 1.0 && ++ranSeconds == 10) shaderStartDone();
            }
            // Frame rate counter values for the HUD thread.
            {
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                const int64_t now = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
                const uint64_t flips = sDrm ? sDrm->flipCount(0) : 0;
                if (lastFlipNs > 0 && now > lastFlipNs) {
                    const float r = (float)(flips - lastFlips) * 1e9f / (float)(now - lastFlipNs);
                    blitFps = blitFps > 0.0f ? blitFps * 0.5f + r * 0.5f : r;
                }
                lastFlips = flips;
                lastFlipNs = now;
                sHudBlitFps = blitFps;
                sHudGameFps = (float)st.game_fps;
                sSystemFps = (float)st.system_fps;
                // Full rate is the game's own (the emulation speed against real time, so a game
                // that targets 30 fps runs at full rate at 30), with the tolerance of a clean
                // second. Fast forward starts the count over both ways: its seconds are no full
                // rate figures to hold, and the seconds after it are not a slowdown of their own.
                {
                    static int shortRun = 0;
                    static bool held = false, lastFf = false;
                    static float heldBlit = 0.0f, heldGame = 0.0f;
                    const bool ffNow = sFastForward.load();
                    if (ffNow != lastFf) { shortRun = 0; held = false; lastFf = ffNow; }
                    const bool shortSecond = !ffNow && st.emulation_speed < 0.92;
                    shortRun = shortSecond ? shortRun + 1 : 0;
                    if (!shortSecond && !ffNow) {
                        heldBlit = blitFps;
                        heldGame = (float)st.game_fps;
                        held = true;
                    }
                    const bool hold = shortRun == 1 && held;
                    sHudShownBlit = hold ? heldBlit : blitFps;
                    sHudShownGame = hold ? heldGame : (float)st.game_fps;
                    if (hold) ALOGI("hud: a short second (speed %.0f%%) shows the last full rate one", st.emulation_speed * 100.0);
                    if ((shortRun >= 2) != sHudSlow.load())
                        ALOGI("hud: %s", shortRun >= 2 ? "a slowdown: the counter shows it" : "back at full rate");
                    sHudSlow = shortRun >= 2;
                }
                sHudHaveNumbers = true;
                sHudStatsSeq++;
            }
            dynResTick(st.emulation_speed, overlay.isOpen());
            deadlineAutoTick(st.emulation_speed, overlay.isOpen());
        }
    });

    // HUD drawer: the frame rate counter (menu toggle persist.gammaos.azahar_nano.fps_counter)
    // and the "Compiling shaders" notice (persist.gammaos.azahar_nano.compile_notice), which
    // fades in while the core has compile jobs and out once they are done. Redraws at about
    // 30 Hz while something animates, otherwise only when the counter changes. Nothing is
    // drawn while the menu is open: the core is paused, no game frame flips and the HUD
    // queue would fill up.
    // It also keeps the console's registration (gUnregistered): while the console is not
    // registered the badge is drawn on both panels at the panel's rate, over the whole panel.
    std::thread hudThread([] {
        if (!sHudReady) return;
        bool hudOn = false;
        bool bottomTried = false, bottomReady = false, bottomOn = false;
        HudScreen hudScreen;
        uint32_t lastRegions = 0;
        uint64_t lastSeq = ~0ull;
        uint64_t lastCursorSeq = ~0ull;
        // The volume slider: Android changes the level from the volume keys and publishes it
        // (persist.gammaos.nano.volume / volmax) also while a game holds the panels; a change
        // shows the home's slider for a second and a half. One look at the property's serial
        // per pass.
        const prop_info* volInfo = __system_property_find("persist.gammaos.nano.volume");
        uint32_t volSerial = 0;
        if (volInfo)
            __system_property_read_callback(volInfo,
                [](void* c, const char*, const char*, uint32_t serial) { *static_cast<uint32_t*>(c) = serial; },
                &volSerial);
        int64_t volFindNs = 0, volUntilNs = 0;
        int volPct = -1, lastVolPct = -1;
        float toast = 0.0f, spin = 0.0f;
        int64_t stallSinceNs = 0;
        bool gameFrameSeen = false;   // the game has drawn a frame since it started
        int64_t idleSinceNs = 0;
        int64_t lastNs = 0;
        int propTick = 0;
        bool wantFps = false, wantNotice = true, stallPreview = false;
        // (the frame number row, switch frame_counter: sys for a test, persist to keep it)
        bool wantFrame = false;
        long long lastFrameNo = -1;
        while (!gExitRequested) {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            const int64_t now = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
            const float dt = lastNs ? std::min((float)(now - lastNs) * 1e-9f, 0.1f) : 0.0f;
            lastNs = now;
            if (propTick-- <= 0) {
                propTick = 15;
                // (sys.gammaos.azahar_nano.fps_counter wins while set: tests show the counter
                // without touching the setting)
                wantFps = switchProp("fps_counter", "0") == "1";
                wantFrame = switchProp("frame_counter", "0") == "1" && gCore.vblank_count != nullptr;
                wantNotice = prop("persist.gammaos.azahar_nano.compile_notice", "1") == "1";
                // Debug: show the stall screen without a real stall (screenshots, layout checks).
                stallPreview = prop("sys.gammaos.azahar_nano.stall_preview", "0") == "1";
            }
            const bool live = gCore.is_running() && !overlay.isOpen() && !gLoadScreenOn;
            // The home's verdict (one property read a second at most). A change while the game
            // runs takes the screen shaders and Screen AA off, or puts the player's back.
            const bool unregistered = !nano_license::registered();
            if (unregistered != gUnregistered.load()) {
                gUnregistered = unregistered;
                ALOGI("this console is %s", unregistered ? "not registered: the badge is shown, no screen shaders"
                                                         : "registered: no badge, the screen shaders are back");
                applyScreenShaders();
                if (sOa.setScreenAa) sOa.setScreenAa(effectiveScreenAa());
            }
            const bool badge = live && unregistered;
            // the split GPU bus vote off while the game's frames run (GpuBusHold.h): back for
            // the menu, the loading screen and a sleep
            if (live && !gSleepPaused) azahar_nano::gpuBusHold();
            else azahar_nano::gpuBusRelease();
            // Stall screen: emulation has stopped (no emulated frame in the last second) while
            // shader jobs are pending, so the game is waiting on them. The HUD plane only
            // reaches the panel with game frames, so the toast and the frame counter would just
            // freeze; the overlay plane presents on its own. Opens after 1.5 s of that and only
            // while jobs are queued; closes as soon as emulation runs again.
            // Start screen: until the game has drawn its first frame the panels show black
            // (the presenter flips the core's empty frames while the game boots and its first
            // shaders build, up to half a minute after a cache clear), so the same screen
            // covers that window too, whether or not the core counts compile jobs yet.
            {
                const int jobs = gCore.compiles_pending ? gCore.compiles_pending() : 0;
                if (sHudGameFps.load() > 0.5f) gameFrameSeen = true;
                const bool starting = live && !gameFrameSeen;
                const bool emuStopped = sSystemFps.load() < 0.5f;
                if (live && !gSleepPaused && ((emuStopped && (jobs > 0 || gStallScreenOn)) || starting)) {
                    if (stallSinceNs == 0) stallSinceNs = now;
                } else {
                    stallSinceNs = 0;
                }
                if (stallPreview && live && stallSinceNs == 0) stallSinceNs = now - 1500000000LL;
                const bool wantStall = stallSinceNs && now - stallSinceNs >= 1500000000LL &&
                                       (jobs > 0 || gStallScreenOn || stallPreview || starting) &&
                                       sOverlayReady && gLoadOverlay && gSetOverlayActive;
                if (wantStall && !overlay.isOpen() && !gLoadScreenOn) {
                    if (!gStallScreenOn.exchange(true)) {
                        setNoticePanels(true);
                        ALOGI("stall screen open (%d compile jobs, rebuild %d)", jobs,
                              shaderCacheRebuilding());
                    }
                    const bool rebuild = shaderCacheRebuilding();
                    const int secs = (int)((now - stallSinceNs) / 1000000000LL);
                    azahar_nano::Overlay::Notice n;
                    n.title = rebuild ? "Rebuilding shader cache"
                                      : starting && jobs == 0 ? "Starting the game" : "Compiling shaders";
                    n.line = azahar_nano::MenuLang::T("The game continues by itself");
                    n.sweep = (float)((now / 1000000LL) % 1600) / 1600.0f;
                    if (!(starting && jobs == 0)) n.left = azahar_nano::MenuLang::F("%d compiling", jobs);
                    char clock[16];
                    snprintf(clock, sizeof(clock), "%d:%02d", secs / 60, secs % 60);
                    n.right = clock;
                    n.note = azahar_nano::MenuLang::T(rebuild ? kRebuildNote : starting ? kStartNote : kFirstUseNote);
                    gLoadOverlay->renderNotice(n);
                } else if (!wantStall && gStallScreenOn.exchange(false)) {
                    if (!overlay.isOpen() && !gLoadScreenOn) setNoticePanels(false);
                    ALOGI("stall screen closed");
                }
            }
            // The notice stays up through short gaps between jobs (no flicker) and
            // fades out 0.4 s after the queue drained.
            const int pending = gCore.compiles_pending ? gCore.compiles_pending() : 0;
            if (pending > 0) idleSinceNs = 0;
            else if (idleSinceNs == 0) idleSinceNs = now;
            const bool compiling = pending > 0 || (idleSinceNs && now - idleSinceNs < 400000000LL);
            const float target = live && wantNotice && compiling ? 1.0f : 0.0f;
            const float step = dt / 0.25f;   // 250 ms fades
            toast = target > toast ? std::min(target, toast + step) : std::max(target, toast - step);
            if (toast > 0.0f) spin += dt * 1.1f;
            else spin = 0.0f;
            // "Saving": up from the save state request for 1.2 s (the write and its frame drop
            // happen right then), then the same 250 ms fade as the shader notice
            float saving = 0.0f;
            {
                const int64_t since = gSavingSinceNs.load();
                if (since > 0 && live) {
                    const int64_t age = now - since;
                    if (age < 1200000000LL) saving = 1.0f;
                    else if (age < 1450000000LL) saving = 1.0f - (float)(age - 1200000000LL) / 250000000.0f;
                    else {
                        gSavingSinceNs.store(0);
                        // The state was written while the notice showed: give it its owner.
                        fixMediaTree(sStatesDir);
                    }
                }
                if (saving > 0.0f && toast <= 0.0f) spin += dt * 1.1f;
            }
            const bool fps = live && wantFps;
            const bool frameRow = live && wantFrame;
            const long long frameNo = frameRow ? (long long)gCore.vblank_count() : -1;
            const bool ff = live && sFastForward.load();
            // Local wireless play while the menu is closed (open, the Netplay page reads these): a
            // console joining or leaving is said over the game, twice a second at most.
            if (gCore.net_poll && !overlay.isOpen()) {
                static int64_t sNetPollAt = 0;
                if (now - sNetPollAt > 500000000LL) {
                    sNetPollAt = now;
                    azn_net_status st = {};
                    gCore.net_poll(&st);
                    // (a console came into a session the game had opened by itself: fast
                    // forward ends there)
                    if (sFastForward.load() && netBusy()) {
                        setFastForward(false, "a netplay session");
                        netNotice(13);
                    }
                    if (st.note == AZN_NET_NOTE_JOINED) netNotice(10);
                    else if (st.note == AZN_NET_NOTE_LEFT) netNotice(11);
                    else if (st.note == AZN_NET_NOTE_LOST) netNotice(12);
                    // (a join of another console's own network, begun in the menu, carried on)
                    const int joined = overlay.netAutoStep();
                    if (joined == 1) netNotice(14);
                    else if (joined == 2) netNotice(15);
                    // (no router between the consoles: a network of a console's own, from the
                    // game's own menus)
                    const int air = overlay.netAirStep();
                    if (air) ALOGI("netplay: %s", air == 1 ? "this console's network brought up for its game" : "joining a console's network for this game");
                }
            }
            // "State not loaded": 2.5 s from the core's refusal, then the 250 ms fade
            float stateFail = 0.0f;
            {
                const int64_t since = gStateFailSinceNs.load();
                if (since > 0 && live) {
                    const int64_t age = now - since;
                    if (age < 2500000000LL) stateFail = 1.0f;
                    else if (age < 2750000000LL) stateFail = 1.0f - (float)(age - 2500000000LL) / 250000000.0f;
                    else gStateFailSinceNs.store(0);
                }
            }
            {
                bool changed = false;
                if (!volInfo && now - volFindNs > 1000000000LL) {
                    // (a console whose volume was never touched has no such property yet)
                    volFindNs = now;
                    volInfo = __system_property_find("persist.gammaos.nano.volume");
                    changed = volInfo != nullptr;
                }
                if (volInfo) {
                    uint32_t serial = volSerial;
                    __system_property_read_callback(volInfo,
                        [](void* c, const char*, const char*, uint32_t sr) { *static_cast<uint32_t*>(c) = sr; },
                        &serial);
                    if (serial != volSerial) {
                        volSerial = serial;
                        changed = true;
                    }
                }
                if (changed && live) {
                    const int max = std::max(1, (int)property_get_int32("persist.gammaos.nano.volmax", 15));
                    const int level = std::clamp((int)property_get_int32("persist.gammaos.nano.volume", 0), 0, max);
                    volPct = level * 100 / max;
                    volUntilNs = now + 1500000000LL;
                }
                if (volPct >= 0 && (now >= volUntilNs || !live)) volPct = -1;
            }
            const bool volume = volPct >= 0;
            // RG52 Mini: the touch cursor goes anywhere, so the whole HUD shows while it does.
            const azahar_nano::TouchCursor::State cur = sCursor.state();
            const bool cursorOn = live && cur.visible && cur.winW && cur.winH;
            const bool want = fps || frameRow || ff || toast > 0.0f || saving > 0.0f || stateFail > 0.0f || badge || volume || cursorOn;
            // (the badge goes anywhere on the panel: both strips, which is the whole HUD)
            const uint32_t regions = badge || cursorOn ? azahar_nano::kHudTop | azahar_nano::kHudBottom
                                     : (fps || frameRow || ff || volume ? azahar_nano::kHudTop : 0u) |
                                       (toast > 0.0f || saving > 0.0f || stateFail > 0.0f ? azahar_nano::kHudBottom : 0u);
            const uint64_t seq = sHudStatsSeq.load();
            const bool animating = toast > 0.0f || saving > 0.0f || stateFail > 0.0f || badge;
            if (want && (animating || seq != lastSeq || regions != lastRegions || volPct != lastVolPct || !hudOn ||
                         frameNo != lastFrameNo || (cursorOn && cur.seq != lastCursorSeq))) {
                lastFrameNo = frameNo;
                azahar_nano::Hud::Frame f;
                f.fps = fps;
                f.haveNumbers = sHudHaveNumbers.load();
                f.blitFps = sHudShownBlit.load();
                f.gameFps = sHudShownGame.load();
                f.slow = sHudSlow.load();
                f.frameNo = frameNo;
                f.ff = ff;
                f.toastAlpha = toast;
                f.saveAlpha = saving;
                f.stateFailAlpha = stateFail;
                f.stateFailWhy = gStateFailWhy.load();
                f.spin = spin;
                f.badge = badge;
                f.badgeTime = (double)now * 1e-9;
                f.volumePct = volPct;
                lastVolPct = volPct;
                if (fps || ff || volume) hudScreen.place(f);
                // The HUD's buffers: the top strip alone while that is all it shows (the counter,
                // fast forward, the volume), the whole panel for a notice or the badge. Sized from
                // the box's reach with room to spare, in steps of 64 rows (no new buffers for a
                // row more or less); full-panel buffers were 3 MB each of pinned GPU memory on the
                // RG DS Plus for a strip of about 150 rows.
                if (sDrm) {
                    const uint32_t strip = regions == azahar_nano::kHudTop
                                               ? ((std::max<uint32_t>(sHudLastReach + 64, 256) + 63) & ~63u)
                                               : 0u;
                    sDrm->setHudStrip(0, strip);
                }
                if (cursorOn) {
                    f.cursor = true;
                    f.cursorPressed = cur.pressed;
                    f.cursorX = cur.x / (float)cur.winW;
                    f.cursorY = cur.y / (float)cur.winH;
                    f.cursorR = cur.radius / (float)cur.winW;
                }
                lastCursorSeq = cur.seq;
                const uint32_t reach = hud.render(f);
                sHudLastReach = reach;
                if (sDrm) {
                    sDrm->setHudRegions(0, regions, reach);
                    if (!hudOn) sDrm->setHudActive(0, true);
                } else if (sSf && !hudOn) {
                    sSf->setHudActive(0, true);
                }
                hudOn = true;
                lastSeq = seq;
                lastRegions = regions;
            } else if (!want && hudOn) {
                if (sDrm) sDrm->setHudActive(0, false);
                else if (sSf) sSf->setHudActive(0, false);
                // (nothing shown: the buffers are given back until the next thing to show)
                if (sDrm) hud.releaseSurface();
                hudOn = false;
                lastRegions = 0;
            }
            // The bottom panel's badge, on its own HUD window.
            if (badge && sHudBottomWin) {
                if (!bottomTried) {
                    bottomTried = true;
                    bottomReady = hudBottom.init(sHudBottomWin, sHudBottomW, sHudBottomH, sHudBottomUpright,
                                                 sHudBottomTurn);
                    if (!bottomReady) ALOGW("no HUD on the bottom panel: the badge shows on the top one only");
                }
                if (bottomReady) {
                    azahar_nano::Hud::Frame f;
                    f.badge = true;
                    f.badgeTime = (double)now * 1e-9;
                    f.badgePanel = 1;
                    hudBottom.render(f);
                    if (!bottomOn) {
                        if (sDrm) {
                            sDrm->setHudRegions(1, azahar_nano::kHudTop | azahar_nano::kHudBottom);
                            sDrm->setHudActive(1, true);
                        } else if (sSf) {
                            sSf->setHudActive(1, true);
                        }
                        bottomOn = true;
                    }
                }
            } else if (bottomOn) {
                if (sDrm) sDrm->setHudActive(1, false);
                else if (sSf) sSf->setHudActive(1, false);
                if (sDrm && bottomReady) hudBottom.releaseSurface();
                bottomOn = false;
            }
            // (the badge moves every frame the panel shows; the notices at half that)
            // RG52 Mini: the touch cursor follows the stick at the panel rate too.
            usleep(badge || frameRow || sCursor.running() ? 16 * 1000 : animating || gStallScreenOn ? 33 * 1000 : 100 * 1000);
        }
    });

    // The emulation runs on this thread; its frame deadlines are what the panels
    // show, so keep it ahead of the core's own worker threads in the scheduler.
    if (setpriority(PRIO_PROCESS, 0, -10) != 0) ALOGW("setpriority failed: %s", strerror(errno));
    // (a game that comes as a .cia: installed at its first start, the installed game is what runs)
    const bool nothingToRun = romIsCia(rom) && !ciaGameToApp(rom);
    ALOGI("running %s on %d panel(s) via %s", rom.c_str(), panels, drmActive ? "drm" : "sf");
    pushConfigOverrides();
    // The cheat file the core loads at boot: the user's own cheats + the database.
    if (gCore.rom_title_id) {
        gCheatTitleId = gCore.rom_title_id(rom.c_str());
        if (gCheatTitleId) gCheatCustomCount = azahar_nano::cheatdb::prepare(gCheatsDir, gCheatTitleId);
        else ALOGW("cheats: no title id for %s", rom.c_str());
        shaderStartBegin(gCheatTitleId);
        sessionBegin(gCheatTitleId);
    }
    // The console's user profile (the in-game menu's System page): the name games greet the
    // player with and the birthday, applied to the config savegame once the title loads.
    if (gCore.set_profile) {
        char name[PROPERTY_VALUE_MAX] = {};
        azahar_nano::settings::get("persist.gammaos.azahar_nano.username", name, "");
        const int month = azahar_nano::settings::getInt("persist.gammaos.azahar_nano.birth_month", 0);
        const int day = azahar_nano::settings::getInt("persist.gammaos.azahar_nano.birth_day", 0);
        if (name[0] || (month > 0 && day > 0)) gCore.set_profile(name, month, day);
    }
    // The console's system language (the System page), English unless the user picked another.
    if (gCore.set_language) {
        const int language = azahar_nano::settings::getInt("persist.gammaos.azahar_nano.language", 1);
        if (language >= 0) gCore.set_language(language);
    }
    azahar_nano::netlink::forgetStale();
    const int result = nothingToRun ? AZN_SHUTDOWN_REQUESTED : gCore.run(rom.c_str());
    shaderStartDone();   // (ended in the ordinary way)
    sessionEnd();
    // (a Wi-Fi network opened or joined for Netplay does not outlive the game)
    azahar_nano::netlink::restoreNow();
    gExitRequested = true;
    sCursor.stop();
    perfThread.join();
    hudThread.join();
    ALOGI("core returned %d", result);

    input.stop();
    if (sOverlayReady) overlay.shutdown();
    if (sHudReady) hud.shutdown();
    hudBottom.shutdown();
    gCore.set_windows(nullptr, nullptr);
    if (drmActive) drm.teardown();
    else sf.teardown();
    azahar_nano::settings::flush();
    // Everything the session wrote into the data folder (3DS saves, states, cheats,
    // overrides) gets its media_rw owner before the home comes back.
    if (dataDir != userDir) fixMediaTree(dataDir);
    android::nano_session_hw::releaseClusterCores();
    android::nano_session_hw::dpClkRestore();
    if (gHdmiRestart) restartForHdmi(rom);   // возвращается, только если exec не удался
    sessionDone();
    // Leave without running static destructors: a library thread can still be running at
    // this point (the core's audio backend, log and worker threads), and destroying a
    // still-joinable std::thread during exit() aborts the process (tombstones after
    // "save state then quit"). Everything that matters is already torn down above.
    fflush(nullptr);
    _exit(0);
}

// (DrmWindows.cpp's panel probe) the emulated frame number now, -1 without a core that reports it.
long long GammaEmuFrame() {
    return gCore.vblank_count ? static_cast<long long>(gCore.vblank_count()) : -1;
}
