// Overlay: the in-game menu of azahar-nano, the GammaOS pico "Current" drawer.
//
// It looks, moves and behaves like melonds-nano's in-game menu (its
// IngameMenu, whose layout, draw lists and motion this one is ported from;
// MenuGfx.h for the drawing): a short press of Back opens it over the frozen
// game (the core is paused, main.cpp), the drawer slides in from the left of
// the upper panel with the game blurred behind its glass, the lower panel
// shows the game dimmed with the button hints, the messages, the help of the
// focused row, and the save-state slots with their pictures while Save state
// or Load state has the focus.
//
// Pages hold rows of these kinds: a value (Left/Right or A change it), a
// number (Left/Right step it, A types an exact value into its digits), an
// action (A runs it), an information line, a link to a page. Up/Down move the
// focus and wrap; held, they repeat after 0.32 s every 0.07 s, Left and Right
// the same; ZL and ZR jump ten rows. A selects, B goes back a page or closes
// the menu on the top one. Keys already held when the menu opens are no
// presses, and input waits until the drawer is most of the way in. A finger on
// a row of the drawer focuses it, lifted on it selects it as A does; on the
// title of a sub-page it goes back. Text (the cheats' search, a cheat of the
// player's own, the console's user name) is typed on the on-screen keyboard
// of the lower panel, with the keys or by touch.
//
// The motion is the pico's: open 0.22 s and close 0.16 s (the drawer and its
// shadow slide, cubic ease out), the rows cascading in on the open, the focus
// and the scroll gliding, pages sliding 56 units over 0.24 s, a changed value
// nudged 12 units in over 0.16 s, the message rising in over 0.18 s and
// fading from 1.9 s to 2.2 s. Opened again, it comes back where it was left.
// The focused row runs a label or a value too long for its room on the
// title's bounce ticker; the other rows cut theirs with an ellipsis. The menu
// is drawn in the system's language (MenuLang.h).
//
// The rows map to config.ini keys of the Azahar core, written through the
// core's config writer and applied with a settings reload, or to the
// frontend's own properties (both through the per-game override when one is
// active, AzaharSettings.h). When a change reaches the game (Apply) is said in
// a message, and a change that waits for a restart adds "Restart game to
// apply" rows.
//
// Threads: the menu draws on a thread of its own while it is on screen (at
// the panel's rate while anything moves, otherwise only on a change or a new
// minute) and sleeps while it is closed: a closed menu costs the game nothing.
// Input arrives from the input thread and is taken by the next frame.
#pragma once

#include <EGL/egl.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

#include "MenuGfx.h"
#include "MenuKeyboard.h"

struct ANativeWindow;
struct AHardwareBuffer;

namespace azahar_nano {

// Why a .cia is not installed, or how its install ended (an azn_content_error), in the system's
// language (OverlayContent.cpp).
std::string contentErrorText(int error);

// Game updates and DLC (the core's azn_content_* calls, AzaharNanoApi.h): what a file holds, one
// title of the running game's content, and how far the install under way is.
struct ContentInfo {
    uint64_t titleId = 0;
    uint64_t size = 0;
    uint32_t version = 0;
    int kind = 0;                       // azn_content_kind
    int members = 1;
    bool compressed = false;
};
struct ContentEntry {
    uint64_t titleId = 0;
    uint64_t size = 0;
    uint32_t version = 0;
    uint32_t contents = 0;
    int kind = 0;
    bool fromBundle = false;            // carried by the bundle ROM, not installed
};
// Local wireless play with another console (azn_net_*): what the core says of the session.
struct NetStatus {
    int state = 0;                      // azn_net_state
    int note = 0;                       // azn_net_note, read once
    std::string noteName;
    std::vector<std::string> others;    // the other consoles in the session
};
// The way to the host of a session this console looks at or is in (azn_net_path).
struct NetPath {
    int heard = 0;                      // sessions of this game heard now
    bool inSession = false;             // joined to that host's session
    int rttMs = -1;                     // round trip to it, -1 not known
    int askedMs = 0, unansweredMs = 0;  // since it is asked about; since its last answer
    bool oneHop = false;                // in a Wi-Fi Direct group with it
    int slowMs = 14;                    // above this the way is too slow
    std::string address, door;          // its address; its network beside its router
    int doorMhz = 0;
};

struct NetFound {
    std::string name, game;
    uint64_t titleId = 0;
};

struct ContentProgress {
    int step = 0;                       // azn_content_step
    int error = 0;                      // azn_content_error
    uint64_t done = 0, total = 0;
    uint64_t titleId = 0;
    uint32_t version = 0;
    int kind = 0;
    int member = 0, members = 0;
};

struct OverlayActions {
    // Run once the close slide is over (the overlay windows are off the panels again), on the
    // menu's thread: the game goes on, after a save, a load or a restart where one was picked.
    std::function<void()> resume;
    std::function<void(int slot)> saveState;
    std::function<void(int slot)> loadState;
    std::function<void()> restartGame;   // reload the title from scratch (absent on an older core)
    std::function<void()> exitGame;      // at once, the menu left on screen while the session ends
    // config.ini access + live reload (azn_set_config_value / azn_reload_settings)
    std::function<std::string(const char* section, const char* key)> getConfig;
    std::function<void(const char* section, const char* key, const char* value)> setConfig;
    std::function<void()> reloadSettings;
    // persistent frontend properties (GPU driver, pad layout, counters)
    std::function<void(const char* prop, const char* value)> setProp;
    std::function<std::string(const char* prop, const char* def)> getProp;
    std::function<void(bool nintendo)> setNintendoLayout;
    // The button mapping (PadMap.h) was changed: the input thread takes the table again.
    std::function<void()> padMapChanged;
    std::function<void()> fastForwardSpeedChanged;   // Fast Forward Speed changed (applied live)
    std::function<void()> fastForwardMuteChanged;    // Mute in Fast Forward changed (applied live)
    // Reset to Defaults: what a setting is written back to, for where the menu writes now (the
    // game's override while one is active, else the globals). A property: the value the system
    // image ships for it, "" for none. A config.ini key: the value the frontend starts a new
    // config.ini with, else "" (the core's default) for the globals or the core's default itself
    // for an override (where an empty line would follow the globals).
    std::function<std::string(const char* prop)> resetPropValue;
    std::function<std::string(const char* section, const char* key)> resetConfigValue;
    // "Press a button": the next control pressed is handed to Overlay::onCapture and does
    // nothing else (on); the request taken back (off).
    std::function<void(bool on)> captureButton;
    // The console has a lid switch whose sleep the frontend can delay (absent or false: the
    // row is not shown), and the delay switched on or off.
    std::function<bool()> lidSwitch;
    std::function<void(bool on)> setLidDelay;
    std::function<void(bool on)> setStickDpadSwap;
    // RG52 Mini: persist.gammaos.azahar_nano.right_stick changed (auto, cursor, both, cstick).
    std::function<void(const std::string& mode)> setRightStick;
    std::function<void(int screen, int shader)> setLcdShader;  // 0 top, 1 bottom
    // Both screens' shaders by the frontend's rule (main.cpp, effectiveLcdShader): the user's
    // own, else Sharp Bilinear on a screen drawn smaller than the area it is shown on (lowered by
    // Dynamic Resolution, or held at 1x next to a sharper one), else none. Run after a change of
    // a screen shader, the resolution or the screens it applies to.
    std::function<void()> applyScreenShaders;
    std::function<void(bool on)> setScreenAa;                   // FXAA on both screens
    std::function<void(bool screen)> setLcdAlign;               // LCD pattern on the panel's pixels
    // Per-game override (AzaharSettings.h): config.ini as the file holds it (never the
    // override; Create lays the core's default over an empty value itself), and the hook
    // run after an override was created or deleted.
    std::function<std::string(const char* section, const char* key)> getGlobalConfig;
    std::function<void()> overrideChanged;
    // The core's default for a config.ini key (what it runs with when the file and the
    // override leave the key empty), "" when the core does not say (an older core).
    std::function<std::string(const char* section, const char* key)> getConfigDefault;
    // AZN_CAP_* of the running core, 0 for an older one (fixed for the session).
    std::function<int()> capabilities;
    // The scale the core renders a resolution_factor text at (its own parse, range and
    // switches; 0 is Auto). Absent on an older core.
    std::function<float(const char* value)> scaleForValue;
    // The DRM panels were sized for the internal resolution at launch (native output).
    std::function<bool()> nativeOutput;
    // Dynamic Resolution steps through 1.5x on its way down from a higher configured scale
    // (main.cpp, dynResMidRung: the core's quarter steps and live scale, dynres_mid not 0).
    std::function<bool()> dynResMidRung;
    // Cheats (CheatDb.h + the core's list): count and entries by the core's index, toggling,
    // saving the enabled marks, the user's own cheats (the first customCount entries) added
    // and removed through the custom file, and the paths shown on the Cheat files row.
    std::function<int()> cheatCount;
    std::function<bool(int index, std::string* name, std::string* comments, bool* enabled)> cheatGet;
    std::function<void(int index, bool enabled)> cheatSetEnabled;
    std::function<void()> cheatsSave;
    std::function<int()> cheatCustomCount;
    std::function<bool(const std::string& name, const std::string& code, std::string* err)> cheatAddCustom;
    std::function<bool(int customIndex)> cheatRemoveCustom;
    std::function<std::string()> cheatFilesHint;
    // Deletes the running game's disk shader cache (it is built again as the game is played);
    // returns the number of files deleted.
    std::function<int()> clearShaderCache;
    // A panel's overlay window on (it scans out in place of the game) or off (the game's
    // frames again). 0 top, 1 bottom.
    std::function<void(int panel, bool on)> setPanelOverlay;
    // The game's frame a panel shows now, acquired for the caller (AHardwareBuffer_release
    // after use); nullptr when the panel shows no game frame (the presenter has none, or the
    // backend composes the menu over the game).
    std::function<AHardwareBuffer*(int panel)> shownGameFrame;
    // RG52 Mini: the NATIVE_WINDOW_TRANSFORM_* of the frame shownGameFrame gave last (absent:
    // 0, the frame is scanned out as it is). SurfaceFlinger turns a pre-rotated Vulkan frame.
    std::function<uint32_t(int panel)> shownGameTransform;
    // A save-state slot's file (the core's own name for it), "" when unknown.
    std::function<std::string(int slot)> statePath;
    // The top panel's refresh period (ns), 0 when not measured yet.
    std::function<double()> framePeriodNs;
    // The paused core draws its frame again with the current presentation settings (absent: an
    // older core or a backend that composes the menu over the game), and the count of game
    // frames a panel got since the menu opened: a new one is frozen anew behind the menu.
    std::function<void()> redrawGame;
    std::function<uint64_t(int panel)> gameFrameSerial;
    // Game updates and DLC (absent on an older core: the page is not shown). Inspect reads a
    // file's headers and returns an azn_content_error; Install starts the core's install thread
    // and Progress follows it; List is the running game's update and DLC, installed or carried
    // by its bundle ROM; Remove takes an installed title out. None of them touches the running
    // game, and all may be called from any thread.
    std::function<int(const std::string& path, ContentInfo* out)> contentInspect;
    std::function<int(const std::string& path)> contentInstall;
    std::function<void(ContentProgress* out)> contentProgress;
    std::function<std::vector<ContentEntry>()> contentList;
    std::function<int(uint64_t titleId)> contentRemove;
    // Local wireless play (Netplay page; all set or none: a core without it shows no page).
    // Host opens a session under this console's name and announces it; Find starts or stops
    // listening for sessions on the local network and Found lists them; Join takes one of that
    // list. All return at once, Status follows what came of it.
    std::function<bool(const std::string& name, const std::string& game)> netHost;
    std::function<void(bool on)> netFind;
    std::function<std::vector<NetFound>()> netFound;
    std::function<bool(int index, const std::string& name)> netJoin;
    std::function<void()> netLeave;
    std::function<NetStatus()> netStatus;
    // (optional) what the game last asked of local wireless and how long ago (azn_net_intent),
    // and the session's state with no notice taken (azn_net_state)
    std::function<int(int* ageMs)> netIntent;
    std::function<int()> netState;
    // (optional) the way to the host looked at (azn_net_path), this console's own network told
    // with its session (azn_net_door), hosts over a router kept out of the game's list (azn_net_hold)
    std::function<bool(NetPath* out)> netPath;
    std::function<void(const std::string& name, int mhz)> netDoor;
    std::function<void(int ms)> netHold;
    // (optional) local wireless from the game's own menus: whether it is on, and turning it on
    // or off (kept in persist.gammaos.azahar_nano.net_auto)
    std::function<bool()> netAutoGet;
    std::function<void(bool on)> netAutoSet;
    std::function<std::string()> consoleName;   // this console's name in a session
    // The running game: its title id (0 when unknown) and its ROM file.
    std::function<uint64_t()> gameTitleId;
    std::function<std::string()> romPath;
};

// When a change made in the menu reaches the game. Every change is written and reloaded at once;
// a setting the core latches when the game boots takes effect on Restart Game (the system is torn
// down and loaded again with the menu's values), one the frontend or a static reads at launch on
// the next launch.
enum class Apply { Live, Restart, Launch };

// A number setting: Left/Right step along a ladder (or by `step`), A types an exact value into a
// digit template. The stored value is shown even off the ladder and kept until changed.
struct NumberSpec {
    double value = 0;               // what the row holds (the stored value, else the default)
    bool outOfRange = false;        // the stored value lies outside min..max
    double min = 0, max = 0;
    int decimals = 0;               // digits after the point in the stored text
    std::vector<double> ladder;     // Left/Right values, ascending; empty = steps of `step`
    double step = 1;
    double fallback = 0;            // shown when the core does not report its default
    std::string mask;               // editor template: '0' is a digit, anything else is fixed;
                                    // empty = no editor (A steps like Right)
    std::string range;              // for the editor's help line ("0 to 65000 us")
    std::function<std::string(double)> label;   // the value as the row shows it
    std::function<std::string(double)> toText;  // value to template text (default: zero padded)
    std::function<bool(const std::string&, double*, std::string*)> fromText;   // and back
    // What the core runs for a stored value outside min..max, shown next to it ("runs as");
    // empty = not shown. u16Runs() in Overlay.cpp gives the rule of a u16 setting the core
    // clamps.
    std::function<double(double)> runsAs;
};

class Overlay {
public:
    // Netplay: a step of joining a console's own network, for the frames of the game while
    // the menu is closed (OverlayNet.cpp): 0 nothing, 1 the session is being joined, 2 the other
    // console could not be reached.
    int netAutoStep();
    // Local wireless with no router between the consoles, done from the game's own menus: the
    // console whose game hosts brings up its own network once nobody has joined over Wi-Fi,
    // the console whose game looks for others joins such a network. Only when this console is
    // not on a router. 0 nothing to say, 1 own network up, 2 joining another console's.
    int netAirStep();

    // upright: a portrait buffer for a landscape picture (90 degrees); turn180: the panel
    // is mounted upside down and the plane cannot turn it, so the menu is drawn turned.
    bool init(ANativeWindow* win, int bufW, int bufH, bool upright, const OverlayActions& a,
              const std::string& dataDir, bool turn180 = false);
    // The bottom panel's overlay window: the menu's lower half (the dimmed game, the hints,
    // the slots, the keyboard).
    bool initBottom(ANativeWindow* win, int bufW, int bufH, bool upright, bool turn180 = false);
    void shutdown();
    // reads the art on the menu's thread now (after init and initBottom)
    void preloadArt();
    // where the menu's art is looked for, in order (the HUD draws with it too)
    static std::vector<std::string> artDirs();
    // the top page's title: the game's names as main.cpp found them, best first (RomName.h: the
    // home's, the game's own in the system's language and in English, its file name cleaned
    // up); the first one the menu's art can draw is shown
    void setGameNames(const std::vector<std::string>& names);

    // The drawer slides in over the frozen game (call with the core paused).
    void open();
    // ... and out; the game goes on (OverlayActions::resume) once it is gone.
    void close();
    // on screen: opening, open or closing (the game's input stays the menu's meanwhile)
    bool isOpen() const { return mVisible; }
    /// Destroys the window surfaces while nothing is shown (their buffers are freed); the next
    /// draw makes them again. Called when the menu has closed and when the loading screen ends.
    void releaseSurfaces();
    // the slot the Save state / Load state rows point at (the shortcuts use the same one)
    int stateSlot() const { return mSlot; }

    // AZN_* button codes; returns true when consumed (always while open).
    bool onButton(int button, bool pressed);
    // The control pressed for a "press a button" row (a padmap::Phys), from the input thread.
    void onCapture(int phys);
    // A touch on a panel as a fraction of it in the panel's scanout frame (NanoInput's): the
    // drawer's rows on the top panel, the keyboard on the bottom one. Returns true when consumed.
    bool onTouch(int panel, float nx, float ny, bool pressed);
    bool onTouchMove(int panel, float nx, float ny);
    // wakes the menu's thread for a new frame (the old on-demand draw)
    void render();
    // A test hook (sys.gammaos.azahar_nano.menu_nav): up, down, left, right, a / accept,
    // b / cancel, x, y, l, r, zl, zr, start, select, row:<label prefix> (the first row of the
    // page whose English label starts with it gets the focus), type:<text> (each character on
    // its key of the keyboard), tap:<x>,<y> (a touch on the lower panel, upright fractions),
    // tapt:<x>,<y> (on the upper one). Taken by the next frame; the log says where it left.
    void nav(const std::string& cmd);
    // the next frame drawn is also written as <prefix>_top.ppm / <prefix>_bottom.ppm
    // (upright, as the player sees it; test hook sys.gammaos.azahar_nano.menu_shot)
    void requestShot(const std::string& prefix);

    // The display colour transform for both overlay windows (DRM path).
    void setColorMatrix(const float top[12], const float bottom[12]);
    // A full-screen notice in the menu's look (melonds-nano's progress screens): on the top
    // panel the brand, the title, a line under it, a bar and the figures under the bar; on the
    // bottom panel the note and the button hints (with one panel, the note under the bar).
    struct Notice {
        std::string title;          // English (drawn in the system's language)
        std::string line;           // under the title (already in the system's language)
        float frac = -1.0f;         // the bar's share 0..1; < 0: none, or a sweep while sweep >= 0
        float sweep = -1.0f;        // the sweep's place 0..1 (an unknown length of work)
        std::string left, right;    // under the bar, at its ends
        std::string note;           // the lower panel's words
        bool skip = false;          // Start skips: its hint
    };
    void renderNotice(const Notice& n);
    // whether the notice draws on the bottom panel too (its overlay window must then be on)
    bool noticeOnBottom() const { return mHaveBottom; }

private:
    enum RowKind { ROW_ACTION, ROW_CHOICE, ROW_PAGE, ROW_NUMBER, ROW_INFO, ROW_FIELD };
    struct Choice {
        std::string label;   // English (drawn in the system's language), or as it is (rawChoices)
        std::string value;   // config / property value
    };
    struct Row {
        std::string label;                  // English: the tests' row:<label>, drawn translated
        bool raw = false;                   // ... but a name (a cheat, a file) as it is
        RowKind kind = ROW_ACTION;
        MenuIcon icon = MenuIcon::Count;    // the top page's icons
        std::vector<Choice> choices;        // ROW_CHOICE
        bool rawChoices = false;            // the choices are names: drawn as they are
        int sel = 0;
        bool stopAtEnds = false;            // ROW_CHOICE: no wrap (a level, not a list)
        bool percent = false;               // the value is "NN%": drawn with its level bar
        std::function<void()> activate;     // ROW_ACTION
        std::function<void()> clear;        // X on the row (a button's binding taken away)
        std::function<void(int)> change;    // ROW_CHOICE: new index
        std::string hint;                   // what the row does, in the system's language
        int page = -1;                      // ROW_PAGE target
        NumberSpec num;                         // ROW_NUMBER
        std::function<void(double)> setNumber;  // ROW_NUMBER: write a new value
        std::string text;                   // a value shown on an action, link, info or field row
        bool rawText = true;                // ... as it is (false: translated)
        bool slotRow = false;               // Left/Right change the slot (Save / Load state)
        bool dim = false;
        float valueShare = 0.55f;           // the most of the row its value may take
        int caret = -1;                     // a field: where the caret is in text (bytes)
    };
    struct Page {
        std::string title;                  // English, drawn translated
        bool rawTitle = false;              // ... or as it is (the game's name, a question)
        std::vector<Row> rows;
    };
    // where each page stands (kept across rebuilds of its rows)
    struct View {
        int focus = 0;
        float scroll = 0;                   // rows scrolled (glides to scrollTarget)
        int scrollTarget = 0;
        float focusY = 0;                   // units, glides to the focused row
        bool focusYSet = false;
        std::string leftOn;                 // the focused row's label when the menu closed
    };
    // A stored value no choice holds, as the row shows it (default "Custom: <value>").
    using OtherLabel = std::function<std::string(const std::string&)>;
    // Row builders. Every change writes, reloads, says when it applies (`apply`) and rebuilds
    // the pages (refreshPages), so rows that depend on each other never show stale values.
    Row configChoice(const char* label, const char* section, const char* key,
                     std::vector<Choice> choices, const std::string& hint,
                     Apply apply = Apply::Live, OtherLabel otherLabel = nullptr,
                     bool allowCustom = true, const char* fallbackDef = "");
    Row configToggle(const char* label, const char* section, const char* key,
                     const std::string& hint, Apply apply = Apply::Live,
                     const char* fallbackDef = "");
    Row propChoice(const char* label, const char* prop, const char* def, std::vector<Choice> choices,
                   const std::string& hint, std::function<void(const std::string&)> onChange = nullptr,
                   Apply apply = Apply::Live);
    Row configNumber(const char* label, const char* section, const char* key, NumberSpec spec,
                     const std::string& hint, Apply apply = Apply::Live);
    static int selectChoice(std::vector<Choice>& choices, const std::string& stored,
                            const std::string& def, const OtherLabel& otherLabel,
                            bool allowCustom = true);
    void applyNote(Apply a);
    void panelSizeNote(Row& r);
    void screenShadersFollow(Row& r);
    static Row pageRow(const char* label, int page, const std::string& hint, MenuIcon icon = MenuIcon::Count);
    void restartRows(Page& pg);
    void buildPages(bool withCheats = true);
    void buildAdvancedPages();
    void refreshPages();
    bool mRefreshPages = false;
    int mCaps = 0;
    // The digit editor on a ROW_NUMBER (A on a row with a template).
    struct NumberEdit {
        bool active = false;
        int page = -1, row = -1;
        std::string text;
        std::string original;
        int pos = 0;
    };
    NumberEdit mEdit;
    // "Press a button" on a row of the Button Mapping page: the button waiting for a control,
    // and the seconds left before the wait is given up.
    struct ButtonCapture {
        bool active = false;
        int fn = -1;
        float left = 0;
        int shown = 0;                  // the whole seconds the row says
    };
    ButtonCapture mCapture;
    void beginCapture(int fn);
    void endCapture();
    void captureFrame(float dt, bool touched);
    void buildMappingPage();
    void beginEdit(int page, int rowIndex);
    void editKey(uint32_t key);
    std::string editHint() const;
    void scanGpuDrivers();
    // A yes / no page: the question is its title, the detail the help of its rows; Yes runs onYes.
    void openConfirm(const std::string& question, bool rawQuestion, const std::string& yesLabel,
                     const std::string& detail, std::function<void()> onYes);
    void createPerGameOverride();
    void deletePerGameOverride();
    void resetSettings();

    // ---- Updates and DLC (OverlayContent.cpp) ----
    // What the running game has, read when the menu opens and after an install or a removal.
    std::vector<ContentEntry> mContent;
    // A file the picker or the search of the game's folder holds.
    struct ContentFile {
        std::string path;
        ContentInfo info;
        int error = 0;                  // azn_content_error of its inspection
    };
    // Installable files for this game found next to it (its folder and the folders "updates"
    // and "dlc" in it), searched on a thread of its own each time the menu opens.
    std::vector<ContentFile> mContentFound;
    std::thread mContentScan;
    std::mutex mContentScanMu;
    std::vector<ContentFile> mContentScanResult;
    bool mContentScanRunning = false;   // (under mContentScanMu, as the two below)
    bool mContentScanReady = false;
    bool mContentScanned = false;       // a search ended since the menu opened
    std::string mContentLast;           // the last install's or removal's result, in the system's language
    // The file picker: the folder it shows ("" is the list of places), the one it opened in,
    // and what the folder holds (read once per folder, folders first).
    struct PickItem {
        std::string name;
        bool dir = false;
        uint64_t size = 0;
    };
    std::string mPickDir, mPickStart;
    std::vector<PickItem> mPickItems;
    bool mPickUnreadable = false;
    // The install under way: its page takes the keys until the core's thread is done.
    struct ContentWork {
        bool active = false;
        std::string path, name;
        ContentInfo info;
        float seconds = 0;              // since it started (shown, so a slow step is seen to live)
        int shownStep = -1, shownPct = -1, shownSecs = -1;
    };
    ContentWork mWork;
    std::string mContentStart;          // a file whose install was confirmed: started after the press
    bool mRebuildContent = false;       // the content pages' rows changed
    // a folder picked on the picker: shown after the press (the row that asked is part of the
    // page that is made again)
    bool mPickGo = false;
    std::string mPickGoDir, mPickGoFocus;
    int mPickGoSlide = 1;
    void pickerGo(const std::string& dir, int slide, const std::string& focusName = std::string());
    std::string contentSummary() const;
    bool contentAvailable() const;
    void readContent();
    void startContentScan();
    void takeContentScan();
    void buildContentPages();
    // ---- Netplay (OverlayNet.cpp) ----
    bool netAvailable() const;
    void buildNetPage();
    void netFrame(float dt);            // every menu frame: follows the session
    void netMenuClosing();              // the menu closes: a search or an empty session ends
    NetStatus mNet;
    std::vector<NetFound> mNetFound;
    bool mNetFinding = false;
    float mNetPollIn = 0.0f;
    std::string mNetNote;               // the last thing that happened, under the rows
    // (no router: the host console's own Wi-Fi network, NetLink.h)
    bool mNetLinkWanted = false;        // host as soon as this console's network is up
    bool mNetAutoJoin = false;          // join the session found once on the other's network
    bool mNetAutoFresh = false;         // ... and the search was started again on that network
    long long mNetAutoSinceMs = 0;      // ... since when (given up after 20 s without a session)
    // (netAirStep's own: when it last looked, since when the game's wireless is on alone / off,
    // since when it looks for a console's network, since when it is in the one joined, since when
    // its game hosts on a router, since when the way to its host is slow; what it did about it)
    struct NetAir {
        long long at = 0, alone = 0, off = 0, lookFrom = 0, inAt = 0, hostSince = 0, slowSince = 0;
        long long doorAgainAt = 0, saidAt = 0;
        bool own = false, door = false, scanning = false, joined = false, told = false, held = false;
        std::string joinedName, doorSaid, lastWay;
        std::map<std::string, long long> shunned;
    } mAir;
    bool mNetLinkBusy = false;          // a network is starting or being joined
    std::vector<std::string> mNetLinks; // consoles' networks in range
    void buildPickerRows(Page& pg);
    void buildWorkRows(Page& pg);
    void pickerOpen();
    void pickerShow(const std::string& dir, int slide, const std::string& focusName = std::string());
    bool pickerBack();
    void pickerRead();
    void askInstall(const std::string& path);
    void beginContentWork();
    void contentWorkFrame(float dt, uint32_t pressed);
    void askRemove(const ContentEntry& e);
    std::string contentWhat(const ContentInfo& info) const;
    // the cheats as the core lists them, read once per (re)build
    struct CheatEntry {
        std::string name, comments;
        bool enabled = false;
        bool custom = false;
    };
    std::vector<CheatEntry> mCheats;
    void readCheats();
    // reread: the core's list read again (a cheat added or removed)
    void buildCheatPages(bool reread);
    void cheatRows(std::vector<Row>& rows, const std::string& filter);
    // the keyboard page: what is typed and what it is for
    enum KbPurpose { KbSearch, KbCheatName, KbCheatCode, KbUserName };
    KbPurpose mKbPurpose = KbSearch;
    TextField mKbField;
    MenuKeyboard mKb;
    std::string mNewCheatName;
    void openKeyboard(KbPurpose purpose, const std::string& text);
    void keyboardResult(MenuKeyboard::Result r);
    void buildKeyboardPage();
    int mPageSystemUserRow = -1;
    bool makeCurrent();
    bool makeCurrentBottom();
    bool loadArt();                      // the packs and the GL objects, once (the lock held, a context current)
    void drawNotice(const Notice& n);

    // ---- the menu's state (melonds-nano's IngameMenu) ----
    enum MenuState : uint8_t { StClosed, StShowing, StOpen, StHiding };
    enum CloseAction : uint8_t { CloseResume, CloseSave, CloseLoad, CloseRestart };
    void requestClose(CloseAction a, int slot = 0);
    void closeNow();            // gone without the slide (Exit game)
    void finishClose();
    void enter(int page);
    void back();
    void step(int dir);
    void keepInView(int page);
    void changeValue(int dir);
    void select();
    void noteWhereLeft();
    void comeBack();
    std::string placeText() const;
    std::string pageTitle(int page) const;      // as the drawer shows it
    const std::string& clockText();
    void readBattery(float dt);
    void toast(const std::string& english);
    void drawerTouch(bool down, bool tapped, float fx, float fy);
    // one frame: the motion, the keys and the touches
    void frame(float rawDt);
    bool animating() const;
    // ---- drawing ----
    uint32_t accentRgb() const;
    int colour() const;
    void draw();
    void drawDrawer(MenuDrawList& L);
    void drawRows(MenuDrawList& L, int pageId, const std::vector<Row>& rows, const View& v, float dx, float alpha,
                  float drawerX, float pwu, bool current);
    void drawBottom(MenuDrawList& L);
    void drawSlots(MenuDrawList& L, float alpha);
    void drawHelp(MenuDrawList& L, float alpha);
    void drawToast(MenuDrawList& L, float x0);
    void drawHints(MenuDrawList& L, float x0, float alpha);
    float hint(MenuDrawList& L, float x, const char* key, const char* what, float alpha);
    // the save-state slots and their pictures
    struct SlotInfo {
        bool used = false;
        int64_t when = 0;
        int64_t thumbWhen = -1;     // the picture shown is of this file time (-1 none read)
        MenuImage image = NoImage;
    };
    SlotInfo mSlotInfo[11];
    void refreshSlots();
    std::string slotText(int slot) const;
    void writeThumb(int slot);
    int mThumbW = 160, mThumbH = 0;

    OverlayActions mA;
    std::string mDataDir;
    std::string mGameName;
    std::vector<std::string> mGameNames; // the candidates (setGameNames)
    bool mGameNameChosen = false;
    void chooseGameName();               // the first drawable candidate, once the art is read
    std::vector<Page> mPages;
    std::vector<View> mViews;
    std::vector<int> mStack;             // page navigation stack (indices into mPages)
    std::atomic<int> mSlot{1};
    std::vector<std::string> mDrivers;
    std::vector<std::string> mDriverZips;
    // done after the press that asked for them (the row that asked is part of what is made again)
    bool mAfterConfirm = false;          // a question's Yes: every row read again, back to the asker
    bool mRebuildDrivers = false;        // a driver was imported
    bool mRebuildCheats = false;         // the Show filter or the search changed
    std::string mCheatFilter;            // the search (as typed)
    int mCheatShow = 0;                  // 0 all, 1 enabled, 2 disabled, 3 built-in, 4 custom
    bool mCheatsDirty = false;
    bool mRestartPending = false;        // a change waits for Restart Game
    std::vector<std::string> mPropKeys;
    std::vector<std::pair<std::string, std::string>> mConfigKeys;
    // How each row's setting applies, by key (the property's short key, or "Section/key"), and a
    // property row's live change: what Reset to Defaults does again for every value it changes.
    struct KeyApply {
        Apply apply = Apply::Live;
        std::function<void(const std::string&)> onChange;
        std::string def;   // the row's default, what an empty value runs as
    };
    std::map<std::string, KeyApply> mKeyApply;

    MenuState mState = StClosed;
    std::atomic<bool> mVisible{false};
    float mShow = 0, mShowTime = 0;
    CloseAction mCloseAction = CloseResume;
    int mCloseSlot = 0;
    uint32_t mPrevHeld = 0;
    uint32_t mRepeatKey = 0;
    float mRepeatHeld = 0, mRepeatNext = 0;
    bool mChanging = false;
    Page mLeftPage;
    View mLeftView;
    int mLeftPageId = 0;
    std::string mLeftTitle;
    int mChangeDir = 1;
    float mChangeT = 0;
    int mNudgeRow = -1, mNudgeDir = 0;
    float mNudgeT = 1;
    std::string mToastText;
    float mToastT = 10;
    float mTickerT = 0, mLeftTickerT = 0;
    float mRowTickerT = 0;
    int mRowTickerAt[3] = {-1, -1, -1};
    float mHelpT = 1;                    // the help card fading in for a new row
    std::string mHelpShown;
    std::vector<std::string> mHelpLines; // ... its words in lines, for this text and width
    std::string mHelpLinesFor;
    float mHelpLinesW = 0;
    int mColourNow = 0;                  // the menu's colour this frame
    float mSlotsShown = 0;
    float mSlotsAge = 0;                 // seconds since the slots' files were looked at
    int mViewRows = MenuStyle::RowsInView;
    float listBottom() const { return MenuStyle::RowY0 + (float)mViewRows * MenuStyle::RowPitch; }
    float mTime = 0;                     // seconds the menu is open (the caret, the keyboard)
    bool mTicked = false;                // the last frame ran a ticker
    int mBattery = -1;
    bool mCharging = false;
    float mBatteryAge = 100;
    std::string mClock;
    int64_t mClockMinute = -1;
    bool mClock12 = false;
    float mTimeScale = 1.0f;
    int mColourForced = -1;

    // ---- input (the input thread's, taken by each frame) ----
    std::mutex mInMu;
    uint32_t mHeld = 0, mLatched = 0;    // keys down now, keys pressed since the last frame
    struct Finger {
        bool down = false, pressedSince = false, tapped = false;
        float x = 0, y = 0;              // upright fractions of the panel
    };
    Finger mFinger[2];
    int mCaptured = -1;                  // the control a capture got (onCapture)
    std::vector<std::string> mNavQueue;
    std::string mShotPrefix;
    bool mTopFinger = false;
    int mTopFingerOn = -1;
    bool mPrevBottomDown = false;
    void takeInput(uint32_t& held, uint32_t& pressed, Finger (&f)[2], std::vector<std::string>& nav);
    void runNav(const std::string& cmd, uint32_t& pressed, uint32_t& fire);
    void toUpright(int panel, float nx, float ny, float& ux, float& uy) const;

    // ---- the drawing (EGL, the GLES2 layer, the menu's thread) ----
    bool mUpright = false;
    int mBufW = 0, mBufH = 0;
    float mRot[2][4] = {{1, 0, 0, 1}, {1, 0, 0, 1}};
    EGLDisplay mDpy = EGL_NO_DISPLAY;
    EGLSurface mSurf = EGL_NO_SURFACE;
    EGLContext mCtx = EGL_NO_CONTEXT;

    EGLSurface mSurfBottom = EGL_NO_SURFACE;
    int mBufWBottom = 0, mBufHBottom = 0;
    // The windows and the config the surfaces are made from: the surfaces go when the menu has
    // closed (their full-panel buffers are pinned GPU memory) and come back at the next draw.
    EGLConfig mCfg = nullptr;
    ANativeWindow* mWinTop = nullptr;
    ANativeWindow* mWinBottom = nullptr;
    bool mHaveBottom = false;
    MenuGles mMenu;
    bool mMenuTried = false, mMenuOk = false;
    float mCm[2][12] = {{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}, {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}};
    AHardwareBuffer* mGrab[2] = {nullptr, nullptr};    // the game's frames to freeze
    uint32_t mGrabTf[2] = {0, 0};                      // RG52 Mini: their transforms
    // a setting changed how the game is presented: the core's redraw awaited (seconds left) and
    // the panels' frame counts when it was asked for
    float mRefreezeLeft = 0;
    uint64_t mRefreezeSerial[2] = {0, 0};
    void requestRefreeze();
    void refreeze();
    bool mFreezePending = false;
    bool mPanelsOn = false;              // the overlay windows are on the panels
    // frame statistics of one opening (the log line at the close)
    int mFrames = 0;
    double mCpuSum = 0, mCpuMax = 0, mGpuSum = 0, mGpuMax = 0;
    bool mTiming = false;

    std::recursive_mutex mMu;            // the menu's state and the EGL context
    std::thread mThread;
    std::mutex mWakeMu;
    std::condition_variable mWakeCv;
    bool mWake = false, mStop = false;
    std::atomic<bool> mPreload{false};   // the menu's thread reads the art (init)
    void threadLoop();
    void wake();
    void renderFrame();
};

} // namespace azahar_nano
