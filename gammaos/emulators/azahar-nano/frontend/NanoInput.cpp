#define LOG_TAG "azahar-nano"

#include "NanoInput.h"

#include <algorithm>
#include <utility>
#include "AzaharNanoApi.h"
#include "AzaharSettings.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <string.h>
#include <sys/inotify.h>
#include <time.h>
#include <unistd.h>

#include <cutils/properties.h>
#include <log/log.h>

namespace azahar_nano {

std::atomic<int64_t> gLatPressNs{0}, gLatReadNs{0};
bool latProbeOn() {
    static int sOn = -1;
    static int64_t sRead = 0;
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    const int64_t now = (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
    if (sOn < 0 || now - sRead > 1000000000LL) { sRead = now; sOn = property_get_int32("sys.gammaos.azahar_nano.lat_probe", 0); }
    return sOn > 0;
}


namespace {

int64_t nowNs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

bool testBit(const unsigned long* bits, int bit) {
    return (bits[bit / (8 * sizeof(long))] >> (bit % (8 * sizeof(long)))) & 1UL;
}

// Back held this long exits, as in drastic-nano: the system long-press timeout (Settings.Secure
// long_press_timeout, 400 ms by default) unless persist.gammaos.azahar_nano.back_hold_ms is set.
// The framework's own hold-Back exit uses the same timeout. A shorter press opens the menu.
int64_t backHoldNs() {
    int64_t ms = property_get_int64("persist.gammaos.azahar_nano.back_hold_ms", 0);
    if (ms <= 0) {
        if (FILE* pf = popen("settings get secure long_press_timeout 2>/dev/null", "r")) {
            char b[32] = {0};
            if (fgets(b, sizeof(b), pf)) ms = atol(b);
            pclose(pf);
        }
    }
    if (ms < 250 || ms > 5000) ms = 400;
    ALOGI("azahar-nano: back hold to exit = %lld ms", (long long)ms);
    return ms * 1000000LL;
}

} // namespace

bool NanoInput::start(const InputCallbacks& cb, bool dualPanel, int defaultPanel) {
    mCb = cb;
    memset(mHeldFn, padmap::kFnNone, sizeof(mHeldFn));
    applyMap();
    // How long the lid stays shut before the console sleeps (setLidDelay), 2.5 s unless set.
    const int delayMs = settings::getInt("persist.gammaos.azahar_nano.lid_sleep_delay_ms", 2500);
    mLidDelayNs = (int64_t)std::clamp(delayMs, 0, 60000) * 1000000LL;
    mSwapStickDpad = settings::getBool("persist.gammaos.azahar_nano.stick_dpad_swap", false);
    mDualPanel = dualPanel;
    mDefaultPanel = defaultPanel;
    char v[PROPERTY_VALUE_MAX] = {};
    property_get("persist.gammaos.nano.cc.touchdev", v, "");
    mBottomTouchName = v;
    mInotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (mInotify >= 0) {
        inotify_add_watch(mInotify, "/dev/input", IN_CREATE | IN_DELETE | IN_ATTRIB);
    }
    scan();
    mRun = true;
    mThread = std::thread([this] { loop(); });
    return true;
}

void NanoInput::stop() {
    mRun = false;
    if (mThread.joinable()) mThread.join();
    for (auto& n : mNodes) {
        if (n.fd >= 0) close(n.fd);
    }
    mNodes.clear();
    if (mInotify >= 0) {
        close(mInotify);
        mInotify = -1;
    }
}

void NanoInput::scan() {
    for (auto& n : mNodes) {
        if (n.fd >= 0) close(n.fd);
    }
    mNodes.clear();
    bool lidOnly = false;
    DIR* d = opendir("/dev/input");
    if (!d) return;
    while (dirent* e = readdir(d)) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        std::string p = std::string("/dev/input/") + e->d_name;
        int fd = open(p.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        unsigned long ev[(EV_MAX + 1) / (8 * sizeof(long)) + 1] = {};
        unsigned long key[(KEY_MAX + 1) / (8 * sizeof(long)) + 1] = {};
        unsigned long abs[(ABS_MAX + 1) / (8 * sizeof(long)) + 1] = {};
        ioctl(fd, EVIOCGBIT(0, sizeof(ev)), ev);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key)), key);
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs);
        unsigned long sw[(SW_MAX + 1) / (8 * sizeof(long)) + 1] = {};
        ioctl(fd, EVIOCGBIT(EV_SW, sizeof(sw)), sw);
        char name[128] = {};
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        Node n;
        n.fd = fd;
        n.path = p;
        const bool hasKeys = testBit(ev, EV_KEY);
        const bool hasAbs = testBit(ev, EV_ABS);
        n.pad = hasKeys && (testBit(key, BTN_SOUTH) || testBit(key, BTN_GAMEPAD) ||
                            testBit(key, BTN_START));
        n.touch = hasAbs && (testBit(abs, ABS_MT_POSITION_X) ||
                             (testBit(abs, ABS_X) && testBit(key, BTN_TOUCH) && !n.pad));
        // Back/menu-only devices (adc keys) count as pads for the exit key.
        if (!n.pad && hasKeys && (testBit(key, KEY_BACK) || testBit(key, KEY_HOMEPAGE))) {
            n.pad = true;
        }
        // The lid switch (hall sensor) is its own node on most devices; it may share a node
        // with the pad on others, so it is a flag of its own.
        n.lid = testBit(ev, EV_SW) && testBit(sw, SW_LID);
        // A node that is the lid switch and nothing else can be held without taking any key
        // away from the system (on some consoles the switch rides on the volume keys' node).
        n.lidOnly = n.lid && !hasKeys && !hasAbs;
        for (int b = 0; b <= SW_MAX && n.lidOnly; b++)
            if (b != SW_LID && testBit(sw, b)) n.lidOnly = false;   // (another switch rides on it)
        n.keyL2 = hasKeys && testBit(key, BTN_TL2);
        n.keyR2 = hasKeys && testBit(key, BTN_TR2);
        if (n.lid) {
            unsigned long swState[(SW_MAX + 1) / (8 * sizeof(long)) + 1] = {};
            if (ioctl(fd, EVIOCGSW(sizeof(swState)), swState) >= 0) {
                const bool closed = testBit(swState, SW_LID);
                if (closed != mLidClosed || !mLidKnown) {
                    mLidClosed = closed;
                    mLidKnown = true;
                    if (mCb.lid) mCb.lid(closed);
                }
            }
        }
        if (n.lidOnly) lidOnly = true;
        if (!n.pad && !n.touch && !n.lid) {
            close(fd);
            continue;
        }
        for (int a = 0; a < 64 && a <= ABS_MAX; a++) {
            if (!testBit(abs, a)) continue;
            input_absinfo ai{};
            if (ioctl(fd, EVIOCGABS(a), &ai) == 0) {
                n.hasAbs[a] = true;
                n.absMin[a] = ai.minimum;
                n.absMax[a] = ai.maximum;
            }
        }
        // Which panel a digitizer sits on: on a two-panel device the bottom one is named by
        // the control centre's touchdev prop and any other is the top panel's.
        n.panel = mDefaultPanel;
        if (n.touch && mDualPanel && !mBottomTouchName.empty()) {
            n.panel = (mBottomTouchName == name) ? 1 : 0;
        }
        ALOGI("input node %s '%s' pad=%d touch=%d panel=%d", p.c_str(), name, n.pad, n.touch,
              n.panel);
        // RG52 Mini: gammapad's touchscreen (mouse and screen map modes) is no digitizer.
        if (n.touch && strcmp(name, "GammaOS Virtual Touchscreen") != 0) mHasTouch = true;
        mNodes.push_back(n);
    }
    closedir(d);
    mLidSwitchOnly.store(lidOnly);
    holdLid();
}

// The lid switch held or let go, as setLidDelay asks, on the nodes that are only the switch.
// The wish is taken with the lid open only: the system then has the same state we have, on
// both sides of the change. A node opened again by a rescan is held again whatever the lid
// does (the sleep of a shut lid is ours until it opens). A node closed at exit, or by a crash,
// lets go by itself.
void NanoInput::holdLid() {
    const bool want = mLidDelay.load();
    if (want != mLidHold && !(mLidKnown && mLidClosed)) {
        mLidHold = want;
        if (!want) mLidSleepDueNs = 0;
    }
    for (auto& n : mNodes) {
        if (!n.lidOnly || n.held == mLidHold) continue;
        if (ioctl(n.fd, EVIOCGRAB, mLidHold ? 1 : 0) != 0) {
            // (asked again at the next rescan, not every turn of the loop)
            ALOGW("lid: %s cannot be %s (%s)", n.path.c_str(), mLidHold ? "held" : "let go", strerror(errno));
            n.lidOnly = false;
            continue;
        }
        n.held = mLidHold;
        ALOGI("lid: %s %s", n.path.c_str(),
              mLidHold ? "held: closing it closes the 3DS, the console sleeps after the delay"
                       : "let go: the system sleeps the console when it closes");
    }
}

// The lid moved: the emulated shell follows at once. While the switch is held the console's
// sleep is ours: armed by the close, dropped by an open in time, and an open wakes it.
void NanoInput::lidChanged(bool closed) {
    if (closed == mLidClosed && mLidKnown) return;
    mLidClosed = closed;
    mLidKnown = true;
    if (mCb.lid) mCb.lid(closed);
    bool held = false;
    for (const auto& n : mNodes) held |= n.held;
    if (!held) return;
    if (closed) {
        mLidSleepDueNs = nowNs() + mLidDelayNs;
    } else {
        mLidSleepDueNs = 0;
        if (mCb.lidWake) mCb.lidWake();
    }
}

// The table again from the settings (start, and after reloadMap). A trigger whose travel was
// going to the core under the old table is let go there first.
void NanoInput::applyMap() {
    mMap = padmap::load();
    mDefMap = padmap::defaults(settings::getBool("persist.gammaos.azahar_nano.nintendo_layout", false));
    char mode[PROPERTY_VALUE_MAX] = {};
    settings::get("persist.gammaos.azahar_nano.ff_mode", mode, "toggle");
    mFfHold = strcmp(mode, "hold") == 0;
    for (int side = 0; side < 2; side++) {
        const int fn = mMap.fn[side == 0 ? padmap::kL2 : padmap::kR2];
        const int code = (fn == padmap::kFnZL || fn == padmap::kFnZR) ? padmap::funcButton(fn) : 0;
        if (mTrigSent[side] && mTrigSent[side] != code && mCb.analogButton) mCb.analogButton(mTrigSent[side], 0.0f);
        if (mTrigSent[side] != code) mTrigSent[side] = 0;
    }
}

namespace {
constexpr int kDirButton[4] = {AZN_DPAD_LEFT, AZN_DPAD_RIGHT, AZN_DPAD_UP, AZN_DPAD_DOWN};
} // namespace

void NanoInput::setRightStickMode(int mode) {
    if (mode < kRightStickCStick || mode > kRightStickBoth) mode = kRightStickCStick;
    // The C-stick no longer follows the stick: leave it centred, not at the last deflection.
    if (mode == kRightStickCursor && mRightStick.exchange(mode) != kRightStickCursor) {
        if (mCb.joystick) mCb.joystick(AZN_STICK_C, 0.0f, 0.0f);
    }
    mRightStick = mode;
}

// RG52 Mini: the right stick feeds the C-stick, the touch cursor or both (setRightStickMode).
void NanoInput::rightStick() {
    const int mode = mRightStick.load();
    if (mode != kRightStickCStick && mCb.cursorStick) mCb.cursorStick(mRx, mRy);
    if (mode != kRightStickCursor && mCb.joystick) mCb.joystick(AZN_STICK_C, mRx, -mRy);
}

// The swap applies while the menu is closed. A change (menu opened or closed, the option
// switched) first releases whatever was held under the old mapping, so nothing sticks.
bool NanoInput::swapActive() {
    const bool active = mSwapStickDpad && !(mCb.menuOpen && mCb.menuOpen());
    if (active != mSwapApplied) {
        for (int d = 0; d < 4; d++) {
            if (mStickDir[d] && mCb.button) mCb.button(kDirButton[d], false);
            mStickDir[d] = false;
            if (mDpadHeld[d] && mCb.button) mCb.button(kDirButton[d], false);
        }
        if (mCb.joystick) mCb.joystick(AZN_CIRCLEPAD, 0.0f, 0.0f);
        mSwapApplied = active;
        // Re-send what is held now under the new mapping.
        if (active) {
            leftStick();
            const float x = (mDpadHeld[kRight] ? 1.0f : 0.0f) - (mDpadHeld[kLeft] ? 1.0f : 0.0f);
            const float y = (mDpadHeld[kUp] ? 1.0f : 0.0f) - (mDpadHeld[kDown] ? 1.0f : 0.0f);
            if (mCb.joystick && (x != 0.0f || y != 0.0f)) mCb.joystick(AZN_CIRCLEPAD, x, y);
        } else {
            for (int d = 0; d < 4; d++) {
                if (mDpadHeld[d] && mCb.button) mCb.button(kDirButton[d], true);
            }
            if (mCb.joystick) mCb.joystick(AZN_CIRCLEPAD, mLx, -mLy);
        }
    }
    return active;
}

void NanoInput::sendDir(Dir d, bool pressed) {
    if (mCb.button) mCb.button(kDirButton[d], pressed);
}

// A physical d-pad direction (button or hat): the d-pad, or the circle pad when swapped.
void NanoInput::physicalDpad(Dir d, bool pressed) {
    if (mDpadHeld[d] == pressed) return;
    mDpadHeld[d] = pressed;
    if (!swapActive()) {
        sendDir(d, pressed);
        return;
    }
    const float x = (mDpadHeld[kRight] ? 1.0f : 0.0f) - (mDpadHeld[kLeft] ? 1.0f : 0.0f);
    const float y = (mDpadHeld[kUp] ? 1.0f : 0.0f) - (mDpadHeld[kDown] ? 1.0f : 0.0f);
    // A diagonal stays on the unit circle like a real stick at full tilt.
    const float k = (x != 0.0f && y != 0.0f) ? 0.70710678f : 1.0f;
    if (mCb.joystick) mCb.joystick(AZN_CIRCLEPAD, x * k, y * k);
}

// The left stick moved: the circle pad, or d-pad presses when swapped (pressed past half
// way, released below a third, so a stick resting near the threshold does not chatter).
void NanoInput::leftStick() {
    // While the menu is open the stick steps through it like the d-pad (one step per push).
    const bool menu = mCb.menuOpen && mCb.menuOpen();
    if (menu != mStickInMenu) {
        // Directions held when the menu opened or closed are dropped, not carried over.
        for (int d = 0; d < 4; d++) {
            if (mStickDir[d] && !mStickInMenu) sendDir((Dir)d, false);
            mStickDir[d] = false;
        }
        mStickInMenu = menu;
    }
    if (!menu && !swapActive()) {
        if (mCb.joystick) mCb.joystick(AZN_CIRCLEPAD, mLx, -mLy);
        return;
    }
    const float v[4] = {-mLx, mLx, -mLy, mLy};
    for (int d = 0; d < 4; d++) {
        const bool on = mStickDir[d] ? v[d] > 0.33f : v[d] > 0.5f;
        if (on != mStickDir[d]) {
            mStickDir[d] = on;
            sendDir((Dir)d, on);
        }
    }
}

// sys.gammaos.azahar_nano.log_input=1: every 20th right-stick sample, to see the C-stick leave
// the frontend (a tester's Circle Pad Pro did nothing in Resident Evil Revelations), and every
// control going down or up with what the table made of it (physEvent).
void NanoInput::logCStick() {
    static int n = 0;
    if ((n++ % 20) != 0) return;
    if (mTraceOn.load(std::memory_order_relaxed)) ALOGI("input: right stick -> C-stick %.2f %.2f", mRx, -mRy);
}

// What a function of the table does when its control goes down or up.
void NanoInput::act(int fn, bool pressed) {
    switch (fn) {
    case padmap::kFnUp: physicalDpad(kUp, pressed); return;
    case padmap::kFnDown: physicalDpad(kDown, pressed); return;
    case padmap::kFnLeft: physicalDpad(kLeft, pressed); return;
    case padmap::kFnRight: physicalDpad(kRight, pressed); return;
    case padmap::kFnFastForward:
        // R3 by default. Toggle mode: each press turns it on or off. Hold mode: it runs while the
        // control is held (the release always arrives: the control's press was taken as this).
        if (mFfHold) {
            if (mCb.fastForwardHold) mCb.fastForwardHold(pressed);
        } else if (pressed && mCb.fastForwardToggle) {
            mCb.fastForwardToggle();
        }
        return;
    case padmap::kFnSaveState: if (pressed && mCb.saveState) mCb.saveState(); return;
    case padmap::kFnLoadState: if (pressed && mCb.loadState) mCb.loadState(); return;
    case padmap::kFnLayout: if (pressed && mCb.cycleLayout) mCb.cycleLayout(); return;
    case padmap::kFnMenu:
        if (pressed) {
            mBackDownNs = nowNs();
            mBackLongFired = false;
            mBackCombo = false;
        } else {
            if (!mBackLongFired && mCb.menuToggle) mCb.menuToggle();
            mBackDownNs = 0;
        }
        return;
    case padmap::kFnNone:
        return;
    default:
        if (mCb.button) mCb.button(padmap::funcButton(fn), pressed);
        return;
    }
}

// A control went down or up. Down, it is looked up in the table; up, it lets go of what it
// was pressed as, whatever the table says by then. While the menu is open the menu is driven
// by the default table (so no mapping can lock the player out of it), and the control bound
// to the menu still closes it.
void NanoInput::physEvent(int phys, bool pressed) {
    int fn;
    if (pressed) {
        if (mCapture.load(std::memory_order_relaxed)) {
            mCapture.store(false);
            mHeldFn[phys] = padmap::kFnNone;
            if (mCb.captured) mCb.captured(phys);
            return;
        }
        fn = mMap.fn[phys];
        if (mCb.menuOpen && mCb.menuOpen() && fn != padmap::kFnMenu) {
            fn = mDefMap.fn[phys];
            if (fn >= padmap::kFnMenu) fn = padmap::kFnNone;
        }
        mHeldFn[phys] = (uint8_t)fn;
    } else {
        fn = mHeldFn[phys];
        mHeldFn[phys] = padmap::kFnNone;
    }
    if (mTraceOn.load(std::memory_order_relaxed))
        ALOGI("input: %s %s -> %s", padmap::physName(phys), pressed ? "down" : "up",
              fn == padmap::kFnNone ? "nothing" : padmap::funcKey(fn) + 4);
    act(fn, pressed);
}

// A trigger's travel (0..1). To the core as ZL / ZR travel while the trigger is ZL or ZR, as
// it always was. A trigger that reports no key of its own also presses its control past half
// way (let go below a third), for any other binding and for the menu's capture.
void NanoInput::trigger(Node& n, int side, float unit) {
    const int phys = side == 0 ? padmap::kL2 : padmap::kR2;
    const int fn = mMap.fn[phys];
    const bool travel = fn == padmap::kFnZL || fn == padmap::kFnZR;
    if (travel) {
        mTrigSent[side] = padmap::funcButton(fn);
        if (mCb.analogButton) mCb.analogButton(mTrigSent[side], unit);
    }
    if (side == 0 ? n.keyL2 : n.keyR2) return;
    const bool on = mTrigOn[side] ? unit > 0.33f : unit > 0.5f;
    if (on == mTrigOn[side]) return;
    mTrigOn[side] = on;
    if (!on || !travel || mCapture.load(std::memory_order_relaxed)) physEvent(phys, on);
}

void NanoInput::handlePad(Node& n, uint16_t type, uint16_t code, int32_t value) {
    if (type == EV_KEY) {
        const bool pressed = value != 0;
        int phys;
        switch (code) {
        // The pad reports each button under its label's kernel code (BTN_A = south,
        // BTN_B = east, BTN_X = BTN_NORTH, BTN_Y = BTN_WEST), so by default the labelled X
        // and Y are X and Y; the Nintendo-layout option maps by position instead (east =
        // A, south = B, north = X, west = Y), the same as drastic-nano. Both are the
        // table's defaults (PadMap.h).
        case BTN_SOUTH: phys = padmap::kSouth; break;
        case BTN_EAST: phys = padmap::kEast; break;
        case BTN_NORTH: phys = padmap::kNorth; break;
        case BTN_WEST: phys = padmap::kWest; break;
        case BTN_TL: phys = padmap::kL1; break;
        case BTN_TR: phys = padmap::kR1; break;
        case BTN_TL2: phys = padmap::kL2; break;
        case BTN_TR2: phys = padmap::kR2; break;
        case BTN_START: phys = padmap::kStart; break;
        case BTN_SELECT: phys = padmap::kSelect; break;
        case BTN_DPAD_UP: phys = padmap::kUp; break;
        case BTN_DPAD_DOWN: phys = padmap::kDown; break;
        case BTN_DPAD_LEFT: phys = padmap::kLeft; break;
        case BTN_DPAD_RIGHT: phys = padmap::kRight; break;
        case BTN_THUMBL: phys = padmap::kL3; break;
        case BTN_THUMBR: phys = padmap::kR3; break;
        case BTN_MODE:
        case KEY_BACK:
        case KEY_HOMEPAGE: phys = padmap::kHome; break;
        default:
            return;
        }
        // RG52 Mini: with the right stick as the touch cursor R3 is the touch whatever the
        // mapping gives it, and Back + R3 toggles fast forward instead. A capture for the
        // Button Mapping page still takes R3.
        if (phys == padmap::kR3 && mRightStick.load() != kRightStickCStick &&
            !mCapture.load(std::memory_order_relaxed)) {
            if (pressed && consumeBackHeld()) {
                if (mCb.fastForwardToggle) mCb.fastForwardToggle();
            } else if (pressed || mR3Touch) {
                mR3Touch = pressed;
                if (mCb.cursorPress) mCb.cursorPress(pressed);
            }
            return;
        }
        physEvent(phys, pressed);
        return;
    }
    if (type != EV_ABS || code >= 64 || !n.hasAbs[code]) return;
    const float range = (float)(n.absMax[code] - n.absMin[code]);
    const float norm = range > 0 ? ((value - n.absMin[code]) / range) * 2.0f - 1.0f : 0.0f;
    const float unit = range > 0 ? (value - n.absMin[code]) / range : 0.0f;
    switch (code) {
    case ABS_X: mLx = norm; leftStick(); break;
    case ABS_Y: mLy = norm; leftStick(); break;
    // Some pads report the triggers on ABS_Z / ABS_RZ. RG52 Mini: gammapad's pad ("Xbox
    // Wireless Controller") has its right stick there (signed range) and the triggers on
    // ABS_BRAKE / ABS_GAS; read as triggers, the stick pressed ZL and ZR and never moved the
    // C-stick or the touch cursor. Z / RZ are triggers only when their range starts at 0.
    case ABS_RX:
    case ABS_Z:
        if (code == ABS_Z && !n.hasAbs[ABS_RX] && n.absMin[ABS_Z] >= 0) {
            trigger(n, 0, unit);
            break;
        }
        mRx = norm; logCStick(); rightStick(); break;
    case ABS_RY:
    case ABS_RZ:
        if (code == ABS_RZ && !n.hasAbs[ABS_RY] && n.absMin[ABS_RZ] >= 0) {
            trigger(n, 1, unit);
            break;
        }
        mRy = norm; logCStick(); rightStick(); break;
    case ABS_BRAKE: trigger(n, 0, unit); break;
    case ABS_GAS: trigger(n, 1, unit); break;
    case ABS_HAT0X:
        if (mHatX != value) {
            if (mHatX < 0) physEvent(padmap::kLeft, false);
            if (mHatX > 0) physEvent(padmap::kRight, false);
            if (value < 0) physEvent(padmap::kLeft, true);
            if (value > 0) physEvent(padmap::kRight, true);
        }
        mHatX = value;
        break;
    case ABS_HAT0Y:
        if (mHatY != value) {
            if (mHatY < 0) physEvent(padmap::kUp, false);
            if (mHatY > 0) physEvent(padmap::kDown, false);
            if (value < 0) physEvent(padmap::kUp, true);
            if (value > 0) physEvent(padmap::kDown, true);
        }
        mHatY = value;
        break;
    default:
        break;
    }
}

void NanoInput::handleTouch(Node& n, uint16_t type, uint16_t code, int32_t value) {
    // Report the node's position as a fraction of its panel.
    const auto report = [&](bool edge) {
        const float x = n.tx, y = n.ty;
        if (edge) {
            if (mCb.touch) mCb.touch(n.panel, x, y, n.down);
        } else if (mCb.touchMoved) {
            mCb.touchMoved(n.panel, x, y);
        }
    };
    // a press or a lift: the state at once, the report at the end of the packet (a contact that
    // comes and goes within one packet changes nothing)
    const auto noteContact = [&](bool down) {
        if (down == n.down) return;
        n.down = down;
        n.edge = !n.edge;
    };
    if (type == EV_ABS) {
        if (code == ABS_MT_POSITION_X || code == ABS_X) {
            const float r = (float)(n.absMax[code] - n.absMin[code]);
            n.tx = r > 0 ? (value - n.absMin[code]) / r : 0.0f;
            n.dirty = true;
        } else if (code == ABS_MT_POSITION_Y || code == ABS_Y) {
            const float r = (float)(n.absMax[code] - n.absMin[code]);
            n.ty = r > 0 ? (value - n.absMin[code]) / r : 0.0f;
            n.dirty = true;
        } else if (code == ABS_MT_TRACKING_ID) {
            noteContact(value >= 0);
        }
    } else if (type == EV_KEY && code == BTN_TOUCH) {
        noteContact(value != 0);
    } else if (type == EV_SYN && code == SYN_REPORT) {
        // A packet is whole at its SYN_REPORT. The contact's id (and BTN_TOUCH) comes before its
        // position in a packet, so a press is reported here, with the position of the same
        // packet: reported at the id it carried the previous touch's position, and the menu's
        // keyboard typed the key touched before (one letter behind), the game saw a touch where
        // the last one had been.
        if (n.edge) report(true);
        else if (n.down && n.dirty) report(false);
        n.edge = false;
        n.dirty = false;
    }
}

void NanoInput::loop() {
    // read here, off the start up path (the settings command takes a few hundred ms)
    mBackHoldNs.store(backHoldNs());
    while (mRun) {
        std::vector<pollfd> fds;
        for (auto& n : mNodes) fds.push_back({n.fd, POLLIN, 0});
        if (mInotify >= 0) fds.push_back({mInotify, POLLIN, 0});
        const int r = poll(fds.data(), fds.size(), 50);
        const bool parked = mParked.load();
        if (parked != mParkedSeen) {
            mParkedSeen = parked;
            // a Back down that crosses the sleep is forgotten either way: its release must not
            // open the menu, and its hold must not exit the game
            mBackDownNs = 0;
            mBackLongFired = false;
            mBackCombo = false;
            ALOGI("azahar-nano: input %s", parked ? "parked for the sleep" : "live again");
        }
        // What another thread asked for, before any event is looked at: the table again, the
        // lid switch held or let go. The input trace's switch is read here once a second, so
        // a press never reads a property.
        if (mMapDirty.exchange(false)) applyMap();
        holdLid();
        const int64_t loopNs = nowNs();
        if (loopNs - mTraceReadNs > 1000000000LL) {
            mTraceReadNs = loopNs;
            mTraceOn.store(property_get_bool("sys.gammaos.azahar_nano.log_input", false));
        }
        // The lid is still shut after the delay: the console sleeps (the switch is held, so
        // the system would never do it).
        if (mLidSleepDueNs && loopNs >= mLidSleepDueNs) {
            mLidSleepDueNs = 0;
            if (mLidClosed && mCb.lidSleep) mCb.lidSleep();
        }
        // Long press of the menu's control -> exit.
        if (!parked && mBackDownNs && !mBackLongFired && nowNs() - mBackDownNs > mBackHoldNs.load()) {
            mBackLongFired = true;
            if (mCb.exitRequest) mCb.exitRequest();
        }
        if (r <= 0) continue;
        bool rescan = false;
        for (size_t i = 0; i < fds.size(); i++) {
            if (!(fds[i].revents & (POLLIN | POLLERR | POLLHUP))) continue;
            if (mInotify >= 0 && fds[i].fd == mInotify) {
                char buf[1024];
                while (read(mInotify, buf, sizeof(buf)) > 0) {
                }
                rescan = true;
                continue;
            }
            if (fds[i].revents & (POLLERR | POLLHUP)) {
                rescan = true;
                continue;
            }
            Node& n = mNodes[i];
            input_event evs[32];
            ssize_t got;
            while ((got = read(n.fd, evs, sizeof(evs))) > 0) {
                const size_t cnt = got / sizeof(input_event);
                for (size_t k = 0; k < cnt; k++) {
                    if (parked) {
                        // only key releases pass while asleep (a button let go under the
                        // sleep must not stay pressed); the lid still reaches the shell
                        const bool release = evs[k].type == EV_KEY && evs[k].value == 0;
                        if (!release && !(n.lid && evs[k].type == EV_SW)) continue;
                        if (release && n.pad) handlePad(n, evs[k].type, evs[k].code, evs[k].value);
                        if (release) continue;
                    }
                    if (n.pad) {
                        // Latency probe (sys.gammaos.azahar_nano.lat_probe): a button press or a
                        // d-pad hat movement, timed by its kernel event time moved onto the
                        // monotonic clock (the event time is CLOCK_REALTIME), so the wait in the
                        // kernel queue counts too.
                        const bool press = (evs[k].type == EV_KEY && evs[k].value == 1) ||
                                           (evs[k].type == EV_ABS && (evs[k].code == ABS_HAT0X || evs[k].code == ABS_HAT0Y) && evs[k].value != 0);
                        if (press && latProbeOn()) {
                            struct timespec rt, mt;
                            clock_gettime(CLOCK_REALTIME, &rt);
                            clock_gettime(CLOCK_MONOTONIC, &mt);
                            const int64_t rtNs = (int64_t)rt.tv_sec * 1000000000LL + rt.tv_nsec;
                            const int64_t mtNs = (int64_t)mt.tv_sec * 1000000000LL + mt.tv_nsec;
                            const int64_t evNs = (int64_t)evs[k].time.tv_sec * 1000000000LL + (int64_t)evs[k].time.tv_usec * 1000LL;
                            gLatReadNs.store(mtNs);
                            gLatPressNs.store(mtNs - (rtNs - evNs));
                        }
                        handlePad(n, evs[k].type, evs[k].code, evs[k].value);
                    }
                    if (n.touch) {
                        // latency probe: a touch down (BTN_TOUCH, or a new contact on the MT protocol)
                        const bool down = (evs[k].type == EV_KEY && evs[k].code == BTN_TOUCH && evs[k].value == 1) ||
                                          (evs[k].type == EV_ABS && evs[k].code == ABS_MT_TRACKING_ID && evs[k].value >= 0);
                        if (down && latProbeOn()) {
                            struct timespec rt, mt;
                            clock_gettime(CLOCK_REALTIME, &rt);
                            clock_gettime(CLOCK_MONOTONIC, &mt);
                            const int64_t rtNs = (int64_t)rt.tv_sec * 1000000000LL + rt.tv_nsec;
                            const int64_t mtNs = (int64_t)mt.tv_sec * 1000000000LL + mt.tv_nsec;
                            const int64_t evNs = (int64_t)evs[k].time.tv_sec * 1000000000LL + (int64_t)evs[k].time.tv_usec * 1000LL;
                            gLatReadNs.store(mtNs);
                            gLatPressNs.store(mtNs - (rtNs - evNs));
                        }
                        handleTouch(n, evs[k].type, evs[k].code, evs[k].value);
                    }
                    if (n.lid && evs[k].type == EV_SW && evs[k].code == SW_LID)
                        lidChanged(evs[k].value != 0);
                }
            }
        }
        if (rescan) {
            usleep(200 * 1000);
            scan();
        }
    }
}

} // namespace azahar_nano
