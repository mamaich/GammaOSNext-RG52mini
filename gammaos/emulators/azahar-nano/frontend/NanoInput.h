// NanoInput: evdev gamepad and touch input for azahar-nano.
//
// Reads every /dev/input node that looks like a gamepad (the GammaOS virtual
// pad gammapad publishes, or a raw joypad) and forwards 3DS buttons, the circle
// pad, the C stick and the triggers to the core through the C ABI. Touch on the
// bottom panel's touchscreen is forwarded as bottom-screen touch. A long press
// of the menu's control (Home / Back unless it was bound elsewhere) requests exit.
// Which control presses which 3DS button or shortcut is PadMap's table, looked up
// here per press.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "PadMap.h"

namespace azahar_nano {

// Latency probe (sys.gammaos.azahar_nano.lat_probe): the latest pad press, on CLOCK_MONOTONIC (ns),
// and when the input thread read it.
extern std::atomic<int64_t> gLatPressNs, gLatReadNs;
bool latProbeOn();

struct InputCallbacks {
    std::function<bool(int button, bool pressed)> button;
    std::function<bool(int axisButton, float x, float y)> joystick;
    std::function<bool(int axisButton, float value)> analogButton;
    // Touch as a 0..1 fraction of the panel it was made on (0 top, 1 bottom), in the panel's
    // own scanout frame: the digitizers are wired to the panels' native (unrotated) axes and
    // azahar-nano scans its buffers out unrotated, so no rotation applies.
    std::function<void(int panel, float x, float y, bool pressed)> touch;
    std::function<void(int panel, float x, float y)> touchMoved;
    std::function<void()> menuToggle;   // short press of the menu's control
    std::function<void()> exitRequest;  // long press of the menu's control
    std::function<void()> fastForwardToggle;   // the fast forward shortcut (R3 by default), Toggle mode
    // The same shortcut in Hold mode (persist.gammaos.azahar_nano.ff_mode=hold): true while the
    // control is held, false when it is let go.
    std::function<void(bool on)> fastForwardHold;
    // The save state, load state and screen layout shortcuts (no control by default). They
    // only leave a request here: the work is done off the input thread.
    std::function<void()> saveState;
    std::function<void()> loadState;
    std::function<void()> cycleLayout;
    // True while the menu is open: the d-pad then always navigates it (no stick swap).
    std::function<bool()> menuOpen;
    // The device's physical lid (EV_SW SW_LID): reported at start and on every change.
    std::function<void(bool closed)> lid;
    // RG52 Mini: the right stick as the touchscreen cursor (setRightStickMode, TouchCursor.h):
    // the stick position -1..1 and R3 (the touch).
    std::function<void(float x, float y)> cursorStick;
    std::function<void(bool pressed)> cursorPress;
    // Only while the frontend holds the lid switch (setLidDelay): the lid stayed shut for the
    // delay, the console is to sleep now; and the lid opened, the console is to wake if it
    // sleeps. The system does neither by itself then, it does not see the switch.
    std::function<void()> lidSleep;
    std::function<void()> lidWake;
    // The control pressed while a capture was asked for (captureNext), a padmap::Phys.
    std::function<void(int phys)> captured;
};

// What the right stick drives (persist.gammaos.azahar_nano.right_stick).
enum RightStickMode { kRightStickCStick = 0, kRightStickCursor = 1, kRightStickBoth = 2 };

class NanoInput {
public:
    // dualPanel: touch digitizers sit on two panels (the bottom one named by
    // persist.gammaos.nano.cc.touchdev); otherwise every touch belongs to defaultPanel.
    bool start(const InputCallbacks& cb, bool dualPanel, int defaultPanel);
    void stop();
    // The Button Layout or the button mapping changed (the menu, a per-game override made or
    // deleted): the input thread reads the table again before its next event.
    void reloadMap() { mMapDirty.store(true); }
    // The next press of a control is handed to InputCallbacks::captured in place of what it
    // does (the menu's "press a button"); off again takes the request back.
    void captureNext(bool on) { mCapture.store(on); }
    // The console has a lid switch on a node of its own, which the frontend can hold.
    bool lidSwitchOnly() const { return mLidSwitchOnly.load(); }
    // On: the frontend holds the lid switch, so closing the lid only closes the 3DS at once
    // and the console sleeps (InputCallbacks::lidSleep) when it is still shut after the delay.
    // Off: the system sees the switch and sleeps the console at once, as it always did.
    void setLidDelay(bool on) { mLidDelay.store(on); }
    // Left stick and d-pad swapped: the stick presses the d-pad and the d-pad moves the
    // circle pad (at full deflection). Switchable live from the menu.
    void setStickDpadSwap(bool on) { mSwapStickDpad = on; }
    // RG52 Mini: the right stick drives the C-stick, the touch cursor or both (RightStickMode);
    // in a cursor mode R3 touches and Back + R3 toggles fast forward. Switchable live.
    void setRightStickMode(int mode);
    // A touchscreen digitizer was found (the "auto" right stick mode picks the cursor without).
    bool hasTouchscreen() const { return mHasTouch.load(); }
    // From a button callback: true when Back is held, and that Back press then no longer
    // opens the menu or fires its long press (it was used as a combo modifier).
    // Device asleep: presses and touches are dropped (releases still go through so nothing
    // stays held), and a Back held across the sleep neither exits nor opens the menu.
    void setParked(bool on) { mParked.store(on); }
    bool consumeBackHeld() {
        if (mBackDownNs == 0) return false;
        if (mBackLongFired && !mBackCombo) return false;
        mBackLongFired = true;
        mBackCombo = true;
        return true;
    }

private:
    struct Node {
        int fd = -1;
        std::string path;
        bool pad = false;
        bool touch = false;
        bool lid = false;       // reports SW_LID
        bool lidOnly = false;   // ... and nothing else: the frontend may hold it
        bool held = false;      // held (EVIOCGRAB): the system does not see its events
        bool keyL2 = false, keyR2 = false;   // the triggers report as keys too
        int panel = 0;          // touch: the panel this digitizer sits on
        float tx = 0, ty = 0;   // touch: last position, 0..1 of the panel
        bool down = false, dirty = false;
        // touch: a press or a lift seen in the packet being read, reported at its SYN_REPORT
        bool edge = false;
        int absMin[64] = {};
        int absMax[64] = {};
        bool hasAbs[64] = {};
    };
    void scan();
    void loop();
    void handlePad(Node& n, uint16_t type, uint16_t code, int32_t value);
    void applyMap();
    void physEvent(int phys, bool pressed);
    void act(int fn, bool pressed);
    void trigger(Node& n, int side, float unit);
    void holdLid();
    void lidChanged(bool closed);
    void handleTouch(Node& n, uint16_t type, uint16_t code, int32_t value);
    enum Dir { kLeft, kRight, kUp, kDown };
    bool swapActive();
    void logCStick();
    void physicalDpad(Dir d, bool pressed);
    void leftStick();
    void rightStick();
    void sendDir(Dir d, bool pressed);

    InputCallbacks mCb;
    bool mLidClosed = false, mLidKnown = false;
    std::vector<Node> mNodes;
    std::thread mThread;
    std::atomic<bool> mRun{false};
    std::atomic<bool> mParked{false};
    bool mParkedSeen = false;           // the loop's view of mParked (hold state cleared on park)
    int mInotify = -1;
    bool mDualPanel = false;
    int mDefaultPanel = 0;
    std::string mBottomTouchName;
    // The table (PadMap.h) and the one of the defaults, which the menu is driven with while
    // it is open. Both are the input thread's; another thread asks for a reload (mMapDirty).
    padmap::Table mMap{}, mDefMap{};
    std::atomic<bool> mMapDirty{false};
    // The fast forward shortcut runs while held (ff_mode=hold) instead of toggling; read with the
    // table.
    bool mFfHold = false;
    std::atomic<bool> mCapture{false};
    uint8_t mHeldFn[padmap::kPhysCount];    // what each held control was pressed as
    bool mTrigOn[2] = {};               // a trigger without a key, past half way
    int mTrigSent[2] = {};              // the AZN_* code a trigger's travel was last sent as
    std::atomic<bool> mTraceOn{false};  // sys.gammaos.azahar_nano.log_input, read once a second
    int64_t mTraceReadNs = 0;
    std::atomic<bool> mLidSwitchOnly{false};
    std::atomic<bool> mLidDelay{false};
    bool mLidHold = false;              // the switch is held (the input thread's view of mLidDelay)
    int64_t mLidSleepDueNs = 0;         // the lid closed: the console sleeps then, if still shut
    int64_t mLidDelayNs = 2500LL * 1000000LL;
    std::atomic<bool> mSwapStickDpad{false};
    bool mSwapApplied = false;          // the swap state the held inputs were sent under
    bool mDpadHeld[4] = {};             // physical d-pad (buttons or hat)
    bool mStickDir[4] = {};             // d-pad presses the stick has sent (swap or menu)
    bool mStickInMenu = false;          // the stick is stepping through the menu
    // per-pad state
    float mLx = 0, mLy = 0, mRx = 0, mRy = 0;
    int mHatX = 0, mHatY = 0;
    int64_t mBackDownNs = 0;
    std::atomic<int64_t> mBackHoldNs{400LL * 1000000LL};   // see backHoldNs (NanoInput.cpp)
    bool mBackLongFired = false;
    bool mBackCombo = false;  // this Back press was used as a combo modifier
    std::atomic<int> mRightStick{kRightStickCStick};
    std::atomic<bool> mHasTouch{false};
    bool mR3Touch = false;    // the R3 press went to the cursor (its release goes there too)
};

} // namespace azahar_nano
