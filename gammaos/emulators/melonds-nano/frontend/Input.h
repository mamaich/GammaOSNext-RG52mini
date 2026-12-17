/*
    Copyright 2016-2026 melonDS team, GammaOS

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

// evdev input: a real time thread reads every gamepad and the bottom panel's
// digitizer the moment events arrive (drastic-nano dn-fastin, azahar-nano
// NanoInput), and the emulator samples the result right before each frame.
// A press or a touch that comes and goes between two samples is still seen
// for one frame.
//
// Back, Mode (Guide) and Home: a short press toggles the in-game menu, a
// hold of the system long-press time exits (persist.gammaos.melonds_nano.
// back_hold_ms, else Settings.Secure long_press_timeout, 400 ms by default,
// as drastic-nano and azahar-nano time it). gammapad's virtual pad sends the
// Guide button as KEY_ALL_APPLICATIONS where persist.gammaos.gamepad.
// remap_btn maps it so (316:204 on the RG DS): that code counts as Mode.
// While the menu is open the game
// sees no button and no touch (the touch is the menu's then: the on-screen
// keyboard); the buttons held when it closes stay away from the game until
// they are released.
//
// Every other button goes through the button mapping (InputMap.h): a table
// says which DS keys each control of the pad presses and which controls fire
// a shortcut (fast forward on R2, the screen swap on L2, the save state
// combo, ...). The shortcuts are counted here as presses, none while the menu
// is open. The menu itself is driven by the built-in mapping whatever the
// player bound, so it can always be worked. The test hooks (sys.gammaos.
// melonds_nano.menu / menu_nav / save_state / load_state / shot / ff /
// ff_limit) are read on this thread too, so the frame loop only sees one
// more flag in the sample.

#ifndef MELONDS_NANO_INPUT_H
#define MELONDS_NANO_INPUT_H

#include <stdint.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "InputMap.h"

struct prop_info;

namespace MelonNano
{

// DS key bits as NDS::SetKeyMask takes them (inverted there); the menu reads
// the same bits from InputSample::Held
enum : uint32_t
{
    kKeyA = 1u << 0, kKeyB = 1u << 1, kKeySelect = 1u << 2, kKeyStart = 1u << 3,
    kKeyRight = 1u << 4, kKeyLeft = 1u << 5, kKeyUp = 1u << 6, kKeyDown = 1u << 7,
    kKeyR = 1u << 8, kKeyL = 1u << 9, kKeyX = 1u << 10, kKeyY = 1u << 11,
};

struct InputSample
{
    uint32_t KeyMask = 0xFFF;   // NDS::SetKeyMask format, active low
    bool Touching = false;
    uint16_t TouchX = 0, TouchY = 0;
    bool Exit = false;
    // a short press of Back, Mode or Home since the last sample
    bool MenuToggle = false;
    // one physical panel (SetSinglePanelKeys()): short presses of Back (the other DS screen)
    // and long ones (one screen / side by side) since the last sample
    int ScreenToggles = 0;
    int LayoutToggles = 0;
    // a test hook waits in TakeHooks()
    bool Hook = false;
    // presses of the fast forward shortcut (R2 unless bound elsewhere) since
    // the last sample; none while the menu is open. A press that comes less
    // than 30 ms after the last release is the same press (a contact bounce:
    // the joypad driver does not debounce), so one press never toggles twice
    int FastForwardToggles = 0;
    // when the last of those presses happened (CLOCK_MONOTONIC us, the time
    // the kernel stamped on the event), 0 without one
    int64_t FastForwardPressUs = 0;
    // presses of every shortcut since the last sample, by InputMap::Action
    // less kFirstHotkey (the fast forward's are the count above; Menu's come
    // as MenuToggle); none while the menu is open, the same bounce guard
    // (eight bytes, so the frame loop tests them all as one word)
    uint8_t Hotkeys[8] {};
    static_assert(InputMap::kNumHotkeys <= 8, "InputSample::Hotkeys holds eight shortcuts");
    // the DS keys held or tapped since the last sample by the built-in
    // mapping, whether the game sees them or not (bit set = pressed): what
    // the menu reads
    uint32_t Held = 0;
    // the pad's controls (InputMap::Control bits) held or tapped since the
    // last sample: what the menu's "press a button" reads
    uint32_t Controls = 0;
    // the touch screen while the menu is open (only then; the game sees none
    // of it): where on the lower panel, as fractions of it upright (the Touch
    // rotation applied, as for the game), a finger on it now, and a touch
    // that came and went since the last sample
    bool MenuTouchDown = false, MenuTouchTapped = false;
    float MenuTouchX = 0, MenuTouchY = 0;
    // the same for the upper panel, on a device with a digitizer there too (the
    // RG DS): fractions of it upright, through the shared nano calibration
    bool MenuTopTouchDown = false, MenuTopTouchTapped = false;
    float MenuTopTouchX = 0, MenuTopTouchY = 0;
};

// one test hook: Name is the prop's last part (menu, menu_nav, save_state,
// load_state, shot, ff, ff_limit), Value what it was set to
struct InputHook
{
    std::string Name, Value;
};

class InputThread
{
public:
    // panelW, panelH, mountDeg: the lower panel, the one its digitizer sits on
    // (the menu's lower panel, where its keyboard is). touch false: the DS
    // bottom screen is not on it (the screens swapped): the game takes the
    // upper panel's digitizer then, when there is one (SetUpperPanel()), else
    // no touch; the menu always takes both panels'.
    //
    // Every touch node is read by its own range. With more than one, the lower
    // panel's is the one named by persist.gammaos.nano.cc.touchdev ("gt9xx-0"
    // when unset, as the nano home has it) and the others are the upper
    // panel's: theirs go through the shared nano calibration
    // (persist.gammaos.nano.osk_touch_swap / flipx / flipy, as drastic-nano and
    // the home read them). The lower one keeps the game's own mapping: the
    // Touch rotation (auto by the digitizer's and the panel's shapes) and the
    // panel's mount.
    bool Start(uint32_t panelW, uint32_t panelH, int mountDeg, bool realTime, bool touch = true);
    // the upper panel's size, for a DS bottom screen shown there (the screens swapped)
    void SetUpperPanel(uint32_t panelW, uint32_t panelH);
    // the per-screen scale (VkPresent::ScreenFraction()): a touch maps through the DS
    // screen's drawn rectangle, centred in its fit, on each panel
    void SetTouchFraction(float lower, float upper)
    {
        LowerFraction = lower;
        UpperFraction = upper;
    }
    // a digitizer sits on the upper panel too (known once Start() scanned the nodes)
    bool HasUpperDigitizer() const { return UpperDigitizer; }
    void Stop();
    InputSample Sample();
    // a button or the touch screen is down or was tapped since the last
    // sample (takes nothing: the next Sample() still sees the tap)
    bool AnyDown();

    // The menu is open: the game gets no buttons and no touch. Closed again,
    // whatever is still held then is kept from the game until released, and
    // nothing pressed while it was open reaches the game as a tap
    void SetMenuOpen(bool open);
    // the test hooks that came in, oldest first
    void TakeHooks(std::vector<InputHook>& out);
    // the fast forward presses Sample() would report next, taken now (and the
    // time of the last of them in pressUs): a fast forward looks again right
    // after each frame, so its end does not wait for the next frame's sample
    int TakeFastForwardToggles(int64_t& pressUs);
    // settings the menu changes while the game runs:
    // the button mapping (InputMap::Load()) and the built-in one the menu is
    // driven by (InputMap::Defaults()). What is held when it changes stays
    // away from the game until it is released
    void SetMap(const InputMap::Table& game, const InputMap::Table& menu);
    void SetStickDpad(bool on);
    void SetTouchRot(int deg);      // -1 auto, else 0, 90, 180, 270
    // the screens changed places while the game runs: the panel the digitizer
    // maps to (Start()'s panelW, panelH, mountDeg) and whether a touch is the
    // DS touch screen (false: the DS bottom screen is not under the digitizer:
    // the game gets none, the menu still does)
    void SetTouchPanel(uint32_t panelW, uint32_t panelH, int mountDeg, bool touch);
    // how long Back is held to exit, in microseconds
    int64_t BackHoldUs() const;
    // One physical panel shows the DS screens (DrmScanout::SinglePhysical()): Back and Home
    // are two keys then. Back: a short press shows the other DS screen, a long one switches
    // between one screen and both side by side. Home (and Mode, the Guide): a short press is
    // the menu, a long one exits, what Back does with two panels. Before Start()
    void SetSinglePanelKeys(bool on) { SplitKeys = on; }
    // One physical panel has no digitizer under the DS bottom screen (RG52 Mini has none at
    // all): the right stick moves a touch cursor over it and R3 held is the stylus down.
    // The cursor in DS pixels, whether the stylus is down, and when it last moved or touched
    // (CLOCK_MONOTONIC us; the frame loop shows it for a while after that). Sample() moves it
    void Cursor(float& x, float& y, bool& down, int64_t& activeUs);

private:
    struct Node
    {
        int Fd = -1;
        std::string Path, Name;
        bool Pad = false, Touch = false;
        bool Upper = false;         // a digitizer on the upper panel
        int AbsMin[64] {}, AbsMax[64] {};
        bool HasAbs[64] {};
        // the controls (InputMap::Control bits) held through this node: its keys,
        // hat and left stick, and its analog triggers and right stick
        uint32_t Held = 0, AxisHeld = 0;
        // ABS_Z and ABS_RZ are the triggers (a pad with ABS_RX / ABS_RY sticks) or
        // the right stick (a pad without them); neither on a pad that has only one
        bool TriggersOnZ = false, StickOnZ = false;
        int HatX = 0, HatY = 0;
        float TX = 0, TY = 0;
        bool Down = false;
        // multitouch: every contact by slot, the stylus follows one of them
        struct Contact { int Id = -1; float X = 0, Y = 0; };
        static constexpr int kSlots = 16;
        Contact Slots[kSlots];
        int CurSlot = 0;
        int Follow = -1;            // slot the stylus follows, -1 = none
        bool BtnTouch = false;
        bool BackDown = false;
        bool HomeDown = false;      // Home, Mode, the Guide: one physical panel only (SplitKeys)
        float RsX = 0, RsY = 0;     // the right stick, -1 to 1 (the touch cursor, SplitKeys)
        // the kernel dropped events of this node (SYN_DROPPED: our queue
        // overflowed): the rest of that packet is skipped and the node's
        // whole state read back at its end (Resync())
        bool Dropped = false;
    };

    void Scan();
    void Loop();
    void HandlePad(Node& n, uint16_t type, uint16_t code, int32_t value);
    void HandleTouch(Node& n, uint16_t type, uint16_t code, int32_t value);
    // after SYN_DROPPED: the keys, axes and contacts as the kernel holds them
    // now, so no press or release lost with the dropped events stays wrong
    void Resync(Node& n);
    // eventUs: the kernel's time of the packet (0: now)
    void Publish(int64_t eventUs = 0);
    // the Back hold, timed here and in Sample() (the pad sends nothing while it is held)
    void CheckBackHold();
    void PollHooks();

    std::vector<Node> Nodes;
    int Inotify = -1;
    std::thread Thread;
    std::atomic<bool> Run {false};
    bool RealTime = true;
    std::atomic<bool> StickDpad {true};
    std::atomic<bool> LayoutChanged {false};
    std::atomic<uint32_t> PanelW {0}, PanelH {0};   // (SetTouchPanel() while the game runs)
    std::atomic<int> MountDeg {0};
    std::atomic<int> TouchRot {-1};     // -1 auto
    std::atomic<bool> GameTouch {true}; // the DS bottom screen is on the lower panel (not swapped)
    std::atomic<uint32_t> UpperW {0}, UpperH {0};   // the upper panel (SetUpperPanel())
    // the DS screen's drawn size over its aspect fit on the lower and the upper panel
    // (SetTouchFraction(): the per-screen scale; 1 without it)
    std::atomic<float> LowerFraction {1.0f}, UpperFraction {1.0f};
    std::atomic<bool> UpperDigitizer {false};       // a digitizer sits on it
    bool CalSwap = false, CalFlipX = false, CalFlipY = false;   // the upper digitizer's calibration

    std::mutex Mu;
    // (all under Mu) the mapping in force and the menu's own
    InputMap::Table Map, MenuMap;
    uint32_t CtlAll = 0;        // the controls held on any node
    uint32_t CtlTapped = 0;     // ... pressed since the last sample
    uint32_t CtlHoldBack = 0;   // ... kept from the shortcuts until released (the menu closed with them down)
    uint32_t HeldAll = 0;       // the DS keys held, by the mapping in force
    uint32_t Tapped = 0;        // pressed since the last sample
    uint32_t MenuHeldAll = 0, MenuTapped = 0;   // the same by the menu's mapping
    bool TouchDown = false, TouchTapped = false;     // the lower panel's touch
    float TouchFX = 0, TouchFY = 0;
    bool UpperDown = false, UpperTapped = false;     // the upper panel's
    float UpperFX = 0, UpperFY = 0;
    bool BackDownAll = false;   // Back, Mode or Home down on any node
    int64_t BackSinceUs = 0;
    bool BackLongFired = false;
    // one physical panel (SetSinglePanelKeys()): Home on its own, Back's presses counted
    bool SplitKeys = false;
    bool HomeDownAll = false;
    int64_t HomeSinceUs = 0;
    bool HomeLongFired = false;
    int ScreenToggles = 0, LayoutToggles = 0;
    // the touch cursor (SetSinglePanelKeys(), Cursor()): DS pixels, the last move, the stylus
    float CurX = 128, CurY = 96;
    int64_t CurPrevUs = 0, CurActiveUs = 0;
    bool CurDown = false;
    int MenuToggles = 0;        // short presses not sampled yet
    // each shortcut: its controls are all down, its presses not sampled yet (not
    // counted while the menu is open), its last release (event time, for the bounce
    // guard) and its last counted press (event time)
    struct Hotkey
    {
        bool Down = false;
        int Presses = 0;
        int64_t UpUs = 0, PressUs = 0;
    };
    Hotkey Hotkeys[InputMap::kNumHotkeys];
    uint32_t Resyncs = 0;       // SYN_DROPPED recoveries (input thread)
    bool UserSeen = false;      // a control or a touch was down once this session (input thread)
    static void UserIsThere();
    bool ExitReq = false;
    bool MenuOpen = false;
    uint32_t HoldBack = 0;      // keys kept from the game until released (the menu closed with them down)
    bool TouchHoldBack = false, UpperHoldBack = false;
    bool DsTouching = false;    // the game had a touch at the last sample (the log's edge)

    // test hooks (input thread; the queue under Mu)
    struct HookProp
    {
        const char* Name = nullptr;
        const prop_info* Info = nullptr;
        uint32_t Serial = 0;
    };
    HookProp HookProps[9];
    int64_t HookFindUs = 0;
    std::deque<InputHook> Hooks;
};

}

#endif // MELONDS_NANO_INPUT_H
