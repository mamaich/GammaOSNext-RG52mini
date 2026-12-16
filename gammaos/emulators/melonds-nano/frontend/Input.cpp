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

#include "Input.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <thread>
#include <stdlib.h>
#include <sys/system_properties.h>

#include <android/log.h>

#include "DrmScanout.h"
#include "EvdevCaps.h"
#include "NanoProps.h"
#include "Session.h"
#include "Settings.h"

namespace MelonNano
{

namespace
{

// the pad's controls (InputMap.h), as bits
enum : uint32_t
{
    kA = InputMap::Bit(InputMap::CtlA), kB = InputMap::Bit(InputMap::CtlB),
    kX = InputMap::Bit(InputMap::CtlX), kY = InputMap::Bit(InputMap::CtlY),
    kL1 = InputMap::Bit(InputMap::CtlL1), kR1 = InputMap::Bit(InputMap::CtlR1),
    kL2 = InputMap::Bit(InputMap::CtlL2), kR2 = InputMap::Bit(InputMap::CtlR2),
    kL3 = InputMap::Bit(InputMap::CtlL3), kR3 = InputMap::Bit(InputMap::CtlR3),
    kStart = InputMap::Bit(InputMap::CtlStart), kSelect = InputMap::Bit(InputMap::CtlSelect),
    kUp = InputMap::Bit(InputMap::CtlUp), kDown = InputMap::Bit(InputMap::CtlDown),
    kLeft = InputMap::Bit(InputMap::CtlLeft), kRight = InputMap::Bit(InputMap::CtlRight),
    kRsUp = InputMap::Bit(InputMap::CtlRsUp), kRsDown = InputMap::Bit(InputMap::CtlRsDown),
    kRsLeft = InputMap::Bit(InputMap::CtlRsLeft), kRsRight = InputMap::Bit(InputMap::CtlRsRight),
};

// the test hooks, under sys.gammaos.melonds_nano.
const char* const kHookNames[] = {"menu", "menu_nav", "save_state", "load_state", "shot", "ff", "ff_limit", "mic_cue", "ram_dump"};
constexpr int kNumHooks = 9;

// a shortcut pressed this soon after its release is the same press bouncing (see Input.h)
constexpr int64_t kBounceUs = 30000;

// the pad keys HandlePad() maps, for Resync()
const uint16_t kPadKeys[] = {
    BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_START, BTN_SELECT,
    BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT, BTN_TL2, BTN_TR2, BTN_THUMBL, BTN_THUMBR,
    BTN_MODE, KEY_ALL_APPLICATIONS, KEY_BACK, KEY_HOMEPAGE,
};

int64_t EventUs(const input_event& e)
{
    return (int64_t)e.input_event_sec * 1000000 + e.input_event_usec;
}

// how long Back is held to exit: persist.gammaos.melonds_nano.back_hold_ms, else
// the system long-press time (Settings.Secure long_press_timeout, which the
// framework's own hold-Back uses), 400 ms when neither gives a sane value
// The time Back is held to exit, asked once a process (ReadBackHoldUs runs the settings command, a
// program of its own: not again for each run of the game in this process, DualStart.h); 400 ms
// until it is known
std::atomic<int64_t> sBackHoldUs {400000};
std::once_flag sBackHoldAsked;

int64_t ReadBackHoldUs()
{
    long ms = Settings::GetInt(Settings::Key::BackHoldMs, 0);
    if (ms <= 0)
    {
        if (FILE* pf = popen("settings get secure long_press_timeout 2>/dev/null", "r"))
        {
            char b[32] = {};
            if (fgets(b, sizeof(b), pf))
                ms = atol(b);
            pclose(pf);
        }
    }
    if (ms < 250 || ms > 5000)
        ms = 400;
    return (int64_t)ms * 1000;
}

// a prop's value and its serial (which moves on every write)
std::string ReadPropInfo(const prop_info* pi, uint32_t* serial = nullptr)
{
    struct Got { std::string Value; uint32_t Serial = 0; } got;
    __system_property_read_callback(pi,
        [](void* cookie, const char*, const char* value, uint32_t serial)
        {
            Got* g = static_cast<Got*>(cookie);
            g->Value = value ? value : "";
            g->Serial = serial;
        }, &got);
    if (serial)
        *serial = got.Serial;
    return got.Value;
}

bool TestBit(const unsigned long* bits, int bit)
{
    return (bits[bit / (8 * sizeof(long))] >> (bit % (8 * sizeof(long)))) & 1UL;
}

}

bool InputThread::Start(uint32_t panelW, uint32_t panelH, int mountDeg, bool realTime, bool touch)
{
    GameTouch = touch;
    PanelW = panelW;
    PanelH = panelH;
    MountDeg = mountDeg;
    RealTime = realTime;
    // the button mapping (InputMap.h). Unbound it is by label (the pad reports each
    // button under its label's code) unless the Nintendo layout maps by position, the
    // same option drastic-nano/azahar-nano have; the menu is always driven that way
    Map = InputMap::Load();
    MenuMap = InputMap::Defaults(Settings::GetBool(Settings::Key::NintendoLayout, false));
    TouchRot = Settings::GetInt(Settings::Key::TouchRotation, -1);
    StickDpad = Settings::GetBool(Settings::Key::StickDpad, true);
    // the upper panel's digitizer into that panel's frame: the calibration the
    // nano home and drastic-nano use for it
    CalSwap = GetPropBool("persist.gammaos.nano.osk_touch_swap", false);
    CalFlipX = GetPropBool("persist.gammaos.nano.osk_touch_flipx", false);
    CalFlipY = GetPropBool("persist.gammaos.nano.osk_touch_flipy", false);
    // the test hooks: values left from an earlier session are no requests
    for (int i = 0; i < kNumHooks; i++)
    {
        HookProp& h = HookProps[i];
        h.Name = kHookNames[i];
        const std::string full = std::string("sys.gammaos.melonds_nano.") + h.Name;
        h.Info = __system_property_find(full.c_str());
        if (h.Info)
        {
            if (!ReadPropInfo(h.Info).empty())
                SetProp(full, "");
            ReadPropInfo(h.Info, &h.Serial);
        }
    }
    HookFindUs = NowUs();
    Inotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (Inotify >= 0)
        inotify_add_watch(Inotify, "/dev/input", IN_CREATE | IN_DELETE | IN_ATTRIB);
    Scan();
    Run = true;
    Thread = std::thread([this] { Loop(); });
    // the system long-press time comes from the settings command (a few hundred
    // ms): read on a thread of its own at normal priority, so neither the start
    // nor the real time input thread waits for it (400 ms until it is known)
    std::call_once(sBackHoldAsked, []
    {
        std::thread([]
        {
            pthread_setname_np(pthread_self(), "mn-backhold");
            sched_param sp {};
            sched_setscheduler(0, SCHED_OTHER, &sp);
            const int64_t us = ReadBackHoldUs();
            sBackHoldUs.store(us, std::memory_order_relaxed);
            fprintf(stderr, "input: Back held %lld ms exits, a shorter press opens the menu\n", (long long)(us / 1000));
        }).detach();
    });
    return true;
}

int64_t InputThread::BackHoldUs() const
{
    return sBackHoldUs.load(std::memory_order_relaxed);
}

void InputThread::Stop()
{
    Run = false;
    if (Thread.joinable())
        Thread.join();
    for (Node& n : Nodes)
        if (n.Fd >= 0) close(n.Fd);
    Nodes.clear();
    if (Inotify >= 0)
        close(Inotify);
    Inotify = -1;
}

void InputThread::Scan()
{
    for (Node& n : Nodes)
        if (n.Fd >= 0) close(n.Fd);
    Nodes.clear();
    DIR* d = opendir("/dev/input");
    if (!d)
        return;
    // a pad (or a node with the Back / Home keys), a digitizer
    auto kind = [](const EvdevCaps& c, bool& pad, bool& touch)
    {
        pad = c.HasKey(BTN_SOUTH) || c.HasKey(BTN_GAMEPAD) || c.HasKey(BTN_START);
        touch = c.HasAbs(ABS_MT_POSITION_X) || (c.HasAbs(ABS_X) && EvdevCaps::Bit(c.Key, BTN_TOUCH) && !pad);
        if (!pad && (c.HasKey(KEY_BACK) || c.HasKey(KEY_HOMEPAGE) || c.HasKey(KEY_ALL_APPLICATIONS)))
            pad = true;
    };
    while (dirent* e = readdir(d))
    {
        if (strncmp(e->d_name, "event", 5) != 0)
            continue;
        // (only the nodes kept are opened, chosen by what sysfs says they
        // have: EvdevCaps.h, a node opened to be asked and closed again held
        // the start up for an RCU grace period)
        EvdevCaps caps;
        bool pad = false, touch = false;
        if (caps.FromSysfs(e->d_name))
        {
            kind(caps, pad, touch);
            if (!pad && !touch)
                continue;
        }
        std::string path = std::string("/dev/input/") + e->d_name;
        int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        // (the node's own answer decides)
        caps.FromNode(fd);
        const unsigned long* abs = caps.Abs;
        char name[128] {};
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);

        // event times on the clock NowUs() reads (the R2 bounce guard, the press times)
        int clk = CLOCK_MONOTONIC;
        ioctl(fd, EVIOCSCLOCKID, &clk);

        Node n;
        n.Fd = fd;
        n.Path = path;
        n.Name = name;
        kind(caps, n.Pad, n.Touch);
        // ABS_Z / ABS_RZ: the analog triggers of a pad whose right stick is ABS_RX /
        // ABS_RY, the right stick of a pad without those (its triggers are ABS_BRAKE /
        // ABS_GAS, or keys only)
        const bool rxy = caps.HasAbs(ABS_RX) && caps.HasAbs(ABS_RY);
        n.TriggersOnZ = rxy;
        n.StickOnZ = !rxy && caps.HasAbs(ABS_Z) && caps.HasAbs(ABS_RZ);
        if (!n.Pad && !n.Touch)
        {
            close(fd);
            continue;
        }
        for (int a = 0; a < 64 && a <= ABS_MAX; a++)
        {
            if (!TestBit(abs, a))
                continue;
            input_absinfo ai {};
            if (ioctl(fd, EVIOCGABS(a), &ai) == 0)
            {
                n.HasAbs[a] = true;
                n.AbsMin[a] = ai.minimum;
                n.AbsMax[a] = ai.maximum;
            }
        }
        Nodes.push_back(n);
    }
    closedir(d);
    // more than one digitizer: the lower panel's is named by the home's
    // setting, the others sit on the upper panel (when none has that name,
    // every one counts as the lower panel's, as with one)
    int touches = 0;
    bool named = false;
    const std::string lower = GetProp("persist.gammaos.nano.cc.touchdev", "gt9xx-0");
    for (const Node& n : Nodes)
        if (n.Touch)
        {
            touches++;
            named = named || n.Name == lower;
        }
    bool upper = false;
    for (Node& n : Nodes)
    {
        n.Upper = n.Touch && touches > 1 && named && n.Name != lower;
        upper = upper || n.Upper;
        fprintf(stderr, "input: %s '%s'%s%s\n", n.Path.c_str(), n.Name.c_str(), n.Pad ? " pad" : "",
                n.Touch ? (n.Upper ? " touch (upper panel)" : " touch") : "");
    }
    UpperDigitizer = upper;
    if (upper)
        fprintf(stderr, "input: two panels with a digitizer: the upper one's calibration swap %d, flip x %d, flip y %d\n",
                CalSwap ? 1 : 0, CalFlipX ? 1 : 0, CalFlipY ? 1 : 0);
    Publish();
}

void InputThread::SetUpperPanel(uint32_t panelW, uint32_t panelH)
{
    UpperW = panelW;
    UpperH = panelH;
}

void InputThread::HandlePad(Node& n, uint16_t type, uint16_t code, int32_t value)
{
    if (type == EV_KEY)
    {
        uint32_t bit = 0;
        switch (code)
        {
            case BTN_SOUTH: bit = kA; break;
            case BTN_EAST:  bit = kB; break;
            case BTN_NORTH: bit = kX; break;
            case BTN_WEST:  bit = kY; break;
            case BTN_TL: bit = kL1; break;
            case BTN_TR: bit = kR1; break;
            case BTN_TL2: bit = kL2; break;
            case BTN_TR2: bit = kR2; break;
            case BTN_THUMBL: bit = kL3; break;
            case BTN_THUMBR: bit = kR3; break;
            case BTN_START: bit = kStart; break;
            case BTN_SELECT: bit = kSelect; break;
            case BTN_DPAD_UP: bit = kUp; break;
            case BTN_DPAD_DOWN: bit = kDown; break;
            case BTN_DPAD_LEFT: bit = kLeft; break;
            case BTN_DPAD_RIGHT: bit = kRight; break;
            case BTN_MODE:
            case KEY_ALL_APPLICATIONS:  // the Guide button remapped by gammapad (see Input.h)
            case KEY_HOMEPAGE:
                // (one physical panel: Home is a key of its own, see SetSinglePanelKeys())
                if (SplitKeys)
                    n.HomeDown = value != 0;
                else
                    n.BackDown = value != 0;
                return;
            case KEY_BACK:
                n.BackDown = value != 0;
                return;
            default:
                return;
        }
        if (value) n.Held |= bit;
        else n.Held &= ~bit;
        return;
    }
    if (type != EV_ABS || code >= 64 || !n.HasAbs[code])
        return;
    auto setDir = [&](uint32_t neg, uint32_t pos, int v)
    {
        n.Held &= ~(neg | pos);
        if (v < 0) n.Held |= neg;
        if (v > 0) n.Held |= pos;
    };
    // an axis from -1 to 1 over its range
    auto norm = [&]()
    {
        const float range = (float)(n.AbsMax[code] - n.AbsMin[code]);
        return range > 0 ? ((value - n.AbsMin[code]) / range) * 2.0f - 1.0f : 0.0f;
    };
    // a stick's axis as two buttons: on past half way, off below a third
    auto stick = [&](uint32_t& held, uint32_t neg, uint32_t pos)
    {
        const float v = norm();
        const bool negOn = (held & neg) ? v < -0.33f : v < -0.5f;
        const bool posOn = (held & pos) ? v > 0.33f : v > 0.5f;
        held &= ~(neg | pos);
        if (negOn) held |= neg;
        if (posOn) held |= pos;
    };
    // an analog trigger as a button: on past half of its travel, off below a third
    auto trigger = [&](uint32_t bit)
    {
        const float v = (norm() + 1.0f) * 0.5f;
        if ((n.AxisHeld & bit) ? v > 0.33f : v > 0.5f)
            n.AxisHeld |= bit;
        else
            n.AxisHeld &= ~bit;
    };
    switch (code)
    {
        case ABS_HAT0X: n.HatX = value; setDir(kLeft, kRight, value); break;
        case ABS_HAT0Y: n.HatY = value; setDir(kUp, kDown, value); break;
        case ABS_X:
        case ABS_Y:
        {
            // the left stick as a d-pad
            const int hat = code == ABS_X ? n.HatX : n.HatY;
            if (hat != 0)
                break;  // the hat owns those directions while held
            if (!StickDpad.load(std::memory_order_relaxed))
                break;  // the stick is not a d-pad (Controls > Stick as d-pad)
            stick(n.Held, code == ABS_X ? kLeft : kUp, code == ABS_X ? kRight : kDown);
            break;
        }
        case ABS_RX: n.RsX = norm(); stick(n.AxisHeld, kRsLeft, kRsRight); break;
        case ABS_RY: n.RsY = norm(); stick(n.AxisHeld, kRsUp, kRsDown); break;
        case ABS_Z:
            if (n.TriggersOnZ)
                trigger(kL2);
            else if (n.StickOnZ)
            {
                n.RsX = norm();
                stick(n.AxisHeld, kRsLeft, kRsRight);
            }
            break;
        case ABS_RZ:
            if (n.TriggersOnZ)
                trigger(kR2);
            else if (n.StickOnZ)
            {
                n.RsY = norm();
                stick(n.AxisHeld, kRsUp, kRsDown);
            }
            break;
        case ABS_BRAKE: trigger(kL2); break;
        case ABS_GAS: trigger(kR2); break;
        default:
            break;
    }
}

void InputThread::HandleTouch(Node& n, uint16_t type, uint16_t code, int32_t value)
{
    auto norm = [&](int axis, int32_t v) {
        const float r = (float)(n.AbsMax[axis] - n.AbsMin[axis]);
        return r > 0 ? (v - n.AbsMin[axis]) / r : 0.0f;
    };
    const bool mt = n.HasAbs[ABS_MT_POSITION_X] && n.HasAbs[ABS_MT_POSITION_Y];
    // slot tracking needs protocol B (ABS_MT_SLOT). The RG DS / DS Plus gt9xx sends
    // tracking ids without slots and never a -1 on lift, so like drastic-nano it is
    // down while BTN_TOUCH is held, at the latest reported position
    const bool mtIds = mt && n.HasAbs[ABS_MT_TRACKING_ID] && n.HasAbs[ABS_MT_SLOT];
    if (mt && !mtIds && type == EV_ABS && code == ABS_MT_TRACKING_ID && value < 0)
        n.BtnTouch = false;

    if (type == EV_ABS && mt)
    {
        Node::Contact& c = n.Slots[n.CurSlot];
        switch (code)
        {
            case ABS_MT_SLOT:
                n.CurSlot = (value >= 0 && value < Node::kSlots) ? value : Node::kSlots - 1;
                break;
            case ABS_MT_TRACKING_ID: c.Id = value; break;
            case ABS_MT_POSITION_X: c.X = norm(ABS_MT_POSITION_X, value); break;
            case ABS_MT_POSITION_Y: c.Y = norm(ABS_MT_POSITION_Y, value); break;
            default: break;  // ABS_X/ABS_Y pointer emulation is ignored on MT panels
        }
    }
    else if (type == EV_ABS)
    {
        if (code == ABS_X && n.HasAbs[ABS_X]) n.TX = norm(ABS_X, value);
        else if (code == ABS_Y && n.HasAbs[ABS_Y]) n.TY = norm(ABS_Y, value);
    }
    else if (type == EV_KEY && code == BTN_TOUCH)
        n.BtnTouch = value != 0;

    if (!mt)
    {
        n.Down = n.BtnTouch;
        return;
    }
    if (!mtIds)
    {
        // protocol A style panel without tracking ids: slot 0 and BTN_TOUCH
        n.TX = n.Slots[0].X;
        n.TY = n.Slots[0].Y;
        n.Down = n.BtnTouch;
        return;
    }
    // keep following the contact that went down first until it lifts, then the lowest slot still down
    if (n.Follow < 0 || n.Slots[n.Follow].Id < 0)
    {
        n.Follow = -1;
        for (int i = 0; i < Node::kSlots; i++)
            if (n.Slots[i].Id >= 0) { n.Follow = i; break; }
    }
    n.Down = n.Follow >= 0;
    if (n.Down)
    {
        n.TX = n.Slots[n.Follow].X;
        n.TY = n.Slots[n.Follow].Y;
    }
}

// The kernel's own copy of the node's state replayed through HandlePad() and
// HandleTouch() as if each key, axis and contact had just been reported, so
// it lands exactly as the events would have. A query that fails counts as
// released: a key may be missed until it is pressed again, never held on.
void InputThread::Resync(Node& n)
{
    Resyncs++;
    unsigned long keys[(KEY_MAX + 1) / (8 * sizeof(long)) + 1] {};
    if (ioctl(n.Fd, EVIOCGKEY(sizeof(keys)), keys) < 0)
        memset(keys, 0, sizeof(keys));
    auto absValue = [&](int code, int32_t& v)
    {
        input_absinfo ai {};
        if (code >= 64 || !n.HasAbs[code] || ioctl(n.Fd, EVIOCGABS(code), &ai) != 0)
            return false;
        v = ai.value;
        return true;
    };
    if (n.Pad)
    {
        n.Held = n.AxisHeld = 0;
        n.HatX = n.HatY = 0;
        n.BackDown = false;
        n.HomeDown = false;
        for (const uint16_t code : kPadKeys)
            if (TestBit(keys, code))
                HandlePad(n, EV_KEY, code, 1);
        // the hats first: the stick leaves the directions alone while a hat holds them
        for (const int code : {ABS_HAT0X, ABS_HAT0Y, ABS_X, ABS_Y, ABS_RX, ABS_RY, ABS_Z, ABS_RZ, ABS_BRAKE, ABS_GAS})
        {
            int32_t v = 0;
            if (absValue(code, v))
                HandlePad(n, EV_ABS, (uint16_t)code, v);
        }
    }
    if (n.Touch)
    {
        const bool mt = n.HasAbs[ABS_MT_POSITION_X] && n.HasAbs[ABS_MT_POSITION_Y];
        if (mt && n.HasAbs[ABS_MT_SLOT])
        {
            // every slot's contact, then the slot the next events address
            struct { uint32_t Code; int32_t Values[Node::kSlots]; } slots[3] {};
            const uint16_t codes[3] = {ABS_MT_TRACKING_ID, ABS_MT_POSITION_X, ABS_MT_POSITION_Y};
            bool ok = true;
            for (int k = 0; k < 3; k++)
            {
                slots[k].Code = codes[k];
                ok = ok && ioctl(n.Fd, EVIOCGMTSLOTS(sizeof(slots[k])), &slots[k]) >= 0;
            }
            for (int i = 0; i < Node::kSlots; i++)
            {
                HandleTouch(n, EV_ABS, ABS_MT_SLOT, i);
                HandleTouch(n, EV_ABS, ABS_MT_TRACKING_ID, ok ? slots[0].Values[i] : -1);
                if (ok)
                {
                    HandleTouch(n, EV_ABS, ABS_MT_POSITION_X, slots[1].Values[i]);
                    HandleTouch(n, EV_ABS, ABS_MT_POSITION_Y, slots[2].Values[i]);
                }
            }
            int32_t cur = 0;
            absValue(ABS_MT_SLOT, cur);
            HandleTouch(n, EV_ABS, ABS_MT_SLOT, cur);
        }
        else
        {
            for (const int code : {ABS_MT_POSITION_X, ABS_MT_POSITION_Y, ABS_X, ABS_Y})
            {
                int32_t v = 0;
                if (absValue(code, v))
                    HandleTouch(n, EV_ABS, (uint16_t)code, v);
            }
        }
        // (last: it settles the contact the stylus follows and whether it is down)
        HandleTouch(n, EV_KEY, BTN_TOUCH, TestBit(keys, BTN_TOUCH) ? 1 : 0);
    }
    fprintf(stderr, "input: %s dropped events (SYN_DROPPED), state read back: controls 0x%05x%s%s (%u so far)\n", n.Path.c_str(),
            n.Held | n.AxisHeld, n.BackDown ? " Back" : "", n.Down ? " touch" : "", Resyncs);
}

// The home counts the boots in a row that resumed a game (persist.gammaos.nano.qr_chain)
// and stops resuming at the third, so a resume that cannot be played or left never holds
// the console. The first button, direction or touch of a session shows this one is not
// such a resume: the count ends, once. A property write takes milliseconds, so a thread
// of its own makes it, an ordinary one (this thread is real time).
void InputThread::UserIsThere()
{
    if (!Session::Active())
        return;
    std::thread([]
    {
        pthread_setname_np(pthread_self(), "mn-qrchain");
        sched_param sp {};
        sched_setscheduler(0, SCHED_OTHER, &sp);
        const std::string count = GetProp("persist.gammaos.nano.qr_chain");
        if (!count.empty() && count != "0")
        {
            SetProp("persist.gammaos.nano.qr_chain", "0");
            fprintf(stderr, "input: the first input of the session, the Quick Resume count (%s) ends\n", count.c_str());
            __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "input: the first input of the session, the Quick Resume count (%s) ends",
                                count.c_str());
        }
    }).detach();
}

void InputThread::Publish(int64_t eventUs)
{
    uint32_t ctl = 0;
    bool down = false, back = false, home = false, upDown = false;
    float fx = 0, fy = 0, ux = 0, uy = 0;
    for (const Node& n : Nodes)
    {
        ctl |= n.Held | n.AxisHeld;
        back = back || n.BackDown;
        home = home || n.HomeDown;
        if (n.Touch && n.Upper && n.Down && !upDown)
        {
            // the upper panel's digitizer: its own range (already in TX, TY), then
            // the shared nano calibration into that panel's frame
            upDown = true;
            ux = n.TX;
            uy = n.TY;
            if (CalSwap)
                std::swap(ux, uy);
            if (CalFlipX)
                ux = 1.0f - ux;
            if (CalFlipY)
                uy = 1.0f - uy;
        }
        else if (n.Touch && !n.Upper && n.Down && !down)
        {
            down = true;
            // digitizer fraction -> panel fraction: auto turns a digitizer whose
            // long axis is the panel's short one, then the panel mount turn
            int rot = TouchRot.load(std::memory_order_relaxed);
            if (rot < 0)
            {
                const int ax = n.HasAbs[ABS_MT_POSITION_X] ? ABS_MT_POSITION_X : ABS_X;
                const int ay = n.HasAbs[ABS_MT_POSITION_Y] ? ABS_MT_POSITION_Y : ABS_Y;
                const bool digLand = (n.AbsMax[ax] - n.AbsMin[ax]) >= (n.AbsMax[ay] - n.AbsMin[ay]);
                const bool panLand = PanelW >= PanelH;
                rot = (digLand == panLand) ? 0 : 90;
            }
            rot = (rot + MountDeg) % 360;
            float x = n.TX, y = n.TY;
            switch (rot)
            {
                case 90: fx = y; fy = 1.0f - x; break;
                case 180: fx = 1.0f - x; fy = 1.0f - y; break;
                case 270: fx = 1.0f - y; fy = x; break;
                default: fx = x; fy = y; break;
            }
        }
    }

    if ((ctl || down || upDown || back) && !UserSeen) [[unlikely]]
    {
        UserSeen = true;
        UserIsThere();
    }
    if (down != TouchDown)
        fprintf(stderr, "input: touch %s (%.3f, %.3f)\n", down ? "down" : "up", fx, fy);
    if (upDown != UpperDown)
        fprintf(stderr, "input: upper panel touch %s (%.3f, %.3f)\n", upDown ? "down" : "up", ux, uy);

    std::lock_guard<std::mutex> lk(Mu);
    // the controls into DS keys: by the mapping for the game, by the built-in one for the menu
    const uint32_t held = ctl == CtlAll ? HeldAll : Map.KeysOf(ctl);
    const uint32_t menuHeld = ctl == CtlAll ? MenuHeldAll : MenuMap.KeysOf(ctl);
    CtlTapped |= ctl & ~CtlAll;
    CtlAll = ctl;
    CtlHoldBack &= ctl;
    Tapped |= held & ~HeldAll;
    HeldAll = held;
    HoldBack &= held;           // a key kept from the game is its own again once released
    MenuTapped |= menuHeld & ~MenuHeldAll;
    MenuHeldAll = menuHeld;
    if (down)
    {
        if (!TouchDown)
            TouchTapped = true;
        TouchFX = fx;
        TouchFY = fy;
    }
    else
        TouchHoldBack = false;
    TouchDown = down;
    if (upDown)
    {
        if (!UpperDown)
            UpperTapped = true;
        UpperFX = ux;
        UpperFY = uy;
    }
    else
        UpperHoldBack = false;
    UpperDown = upDown;
    if (back && !BackDownAll)
    {
        BackSinceUs = NowUs();
        BackLongFired = false;
    }
    else if (!back && BackDownAll)
    {
        // released before the hold time: the menu (one physical panel: the other DS screen)
        if (!BackLongFired)
        {
            if (SplitKeys)
                ScreenToggles++;
            else
                MenuToggles++;
        }
        BackSinceUs = 0;
    }
    BackDownAll = back;
    if (home && !HomeDownAll)
    {
        HomeSinceUs = NowUs();
        HomeLongFired = false;
    }
    else if (!home && HomeDownAll)
    {
        if (!HomeLongFired)
            MenuToggles++;
        HomeSinceUs = 0;
    }
    HomeDownAll = home;
    // the shortcuts: a press is the moment the last control of its combo goes down
    // (a press made while the menu is open is the menu's, not a shortcut; one
    // right after a release is that press bouncing, see Input.h)
    const int64_t at = eventUs > 0 ? eventUs : NowUs();
    const uint32_t live = ctl & ~CtlHoldBack;
    for (int k = 0; k < InputMap::kNumHotkeys; k++)
    {
        Hotkey& h = Hotkeys[k];
        const uint32_t combo = Map.Combo[k];
        const bool on = combo && (live & combo) == combo;
        if (on && !h.Down && !MenuOpen && (h.UpUs == 0 || at - h.UpUs >= kBounceUs))
        {
            // (Menu bound to a control of its own: a press of it is a short press of Back)
            if (k == InputMap::ActMenu - InputMap::kFirstHotkey)
                MenuToggles++;
            else
                h.Presses++;
            h.PressUs = at;
        }
        else if (!on && h.Down)
            h.UpUs = at;
        h.Down = on;
    }
    CheckBackHold();
}

void InputThread::Cursor(float& x, float& y, bool& down, int64_t& activeUs)
{
    std::lock_guard<std::mutex> lk(Mu);
    x = CurX;
    y = CurY;
    down = CurDown;
    activeUs = CurActiveUs;
}

void InputThread::CheckBackHold()
{
    if (BackSinceUs && !BackLongFired && NowUs() - BackSinceUs >= sBackHoldUs.load(std::memory_order_relaxed))
    {
        BackLongFired = true;
        // (one physical panel: a long Back switches the layout, a long Home exits)
        if (SplitKeys)
            LayoutToggles++;
        else
            ExitReq = true;
    }
    if (HomeSinceUs && !HomeLongFired && NowUs() - HomeSinceUs >= sBackHoldUs.load(std::memory_order_relaxed))
    {
        HomeLongFired = true;
        ExitReq = true;
    }
}

void InputThread::SetMenuOpen(bool open)
{
    std::lock_guard<std::mutex> lk(Mu);
    MenuOpen = open;
    if (!open)
    {
        HoldBack = HeldAll;
        CtlHoldBack = CtlAll;
        TouchHoldBack = TouchDown;
        UpperHoldBack = UpperDown;
    }
    Tapped = 0;
    MenuTapped = 0;
    CtlTapped = 0;
    TouchTapped = false;
    UpperTapped = false;
    for (Hotkey& h : Hotkeys)
        h.Presses = 0;
}

void InputThread::SetMap(const InputMap::Table& game, const InputMap::Table& menu)
{
    std::lock_guard<std::mutex> lk(Mu);
    Map = game;
    MenuMap = menu;
    // what is held now by the new mapping, none of it a press: the game and the
    // shortcuts get it once it was released
    HeldAll = Map.KeysOf(CtlAll);
    MenuHeldAll = MenuMap.KeysOf(CtlAll);
    HoldBack |= HeldAll;
    CtlHoldBack |= CtlAll;
    for (int k = 0; k < InputMap::kNumHotkeys; k++)
        Hotkeys[k].Down = false;
}

void InputThread::TakeHooks(std::vector<InputHook>& out)
{
    std::lock_guard<std::mutex> lk(Mu);
    for (InputHook& h : Hooks)
        out.push_back(std::move(h));
    Hooks.clear();
}

int InputThread::TakeFastForwardToggles(int64_t& pressUs)
{
    std::lock_guard<std::mutex> lk(Mu);
    Hotkey& ff = Hotkeys[InputMap::ActFastForward - InputMap::kFirstHotkey];
    const int n = MenuOpen ? 0 : ff.Presses;
    pressUs = n ? ff.PressUs : 0;
    ff.Presses = 0;
    return n;
}

void InputThread::SetStickDpad(bool on)
{
    if (StickDpad.exchange(on) != on)
        LayoutChanged = true;
}

void InputThread::SetTouchPanel(uint32_t panelW, uint32_t panelH, int mountDeg, bool touch)
{
    std::lock_guard<std::mutex> lk(Mu);
    PanelW = panelW;
    PanelH = panelH;
    MountDeg = mountDeg;
    GameTouch = touch;
    // (a touch held across the change is not one on the new screen)
    TouchHoldBack = TouchDown;
    UpperHoldBack = UpperDown;
}

void InputThread::SetTouchRot(int deg)
{
    TouchRot = (deg == 0 || deg == 90 || deg == 180 || deg == 270) ? deg : -1;
}

// A hook prop set to a value is one request; it is taken and cleared here.
// Each prop is found once (or every second until it exists) and then only
// its serial is read, so this costs next to nothing while nothing is set
void InputThread::PollHooks()
{
    const int64_t now = NowUs();
    const bool refind = now - HookFindUs >= 1000000;
    if (refind)
        HookFindUs = now;
    for (HookProp& h : HookProps)
    {
        const std::string full = std::string("sys.gammaos.melonds_nano.") + h.Name;
        if (!h.Info)
        {
            if (!refind || !(h.Info = __system_property_find(full.c_str())))
                continue;
            h.Serial = 0;   // created since the start: its value is a request
        }
        // (a wait that does not wait: true only when the serial moved)
        uint32_t serial = h.Serial;
        const timespec none {0, 0};
        if (h.Serial && !__system_property_wait(h.Info, h.Serial, &serial, &none))
            continue;
        const std::string v = ReadPropInfo(h.Info, &h.Serial);
        if (v.empty())
            continue;
        SetProp(full, "");
        fprintf(stderr, "input: hook %s=%s\n", h.Name, v.c_str());
        std::lock_guard<std::mutex> lk(Mu);
        Hooks.push_back({h.Name, v});
    }
    // The power key held: the framework answers it by asking the home for its power menu
    // (sys.gammaos.nano.nav=powermenu), and the home is not running while a game has the
    // panels, so the request stayed and the home opened its power menu when the game ended.
    // It is dropped here. The key is this session's own (PowerSleep.h: a short press sleeps,
    // five seconds power off), and the framework's hold falls inside the short press, so the
    // request cannot stand for the in-game menu as it does in azahar-nano and retroarch-nano.
    if (refind && GetProp("sys.gammaos.nano.nav") == "powermenu")
        SetProp("sys.gammaos.nano.nav", "");
}

bool InputThread::AnyDown()
{
    std::lock_guard<std::mutex> lk(Mu);
    return (CtlAll | CtlTapped) != 0 || TouchDown || TouchTapped || UpperDown || UpperTapped;
}

InputSample InputThread::Sample()
{
    std::lock_guard<std::mutex> lk(Mu);
    // a Back hold is timed here too, the pad sends no events while it is held
    CheckBackHold();
    InputSample s;
    s.Held = MenuHeldAll | MenuTapped;
    s.Controls = CtlAll | CtlTapped;
    // (the menu open: nothing for the game; closed: not the keys it closed with)
    s.KeyMask = MenuOpen ? 0xFFFu : 0xFFF & ~((HeldAll | Tapped) & ~HoldBack);
    Tapped = 0;
    MenuTapped = 0;
    CtlTapped = 0;
    // the DS touch screen is the panel that shows the DS bottom screen: the
    // lower one, or the upper one while the screens are swapped when it has a
    // digitizer (none then on a device with one)
    const bool lowerGame = GameTouch, upperGame = !GameTouch && UpperDigitizer;
    const bool touching = !MenuOpen && ((lowerGame && !TouchHoldBack && (TouchDown || TouchTapped)) ||
                                        (upperGame && !UpperHoldBack && (UpperDown || UpperTapped)));
    if (MenuOpen)
    {
        // the menu: each panel's touch, for what is drawn on that panel
        s.MenuTouchDown = TouchDown;
        s.MenuTouchTapped = TouchTapped && !TouchDown;
        s.MenuTouchX = TouchFX;
        s.MenuTouchY = TouchFY;
        s.MenuTopTouchDown = UpperDown;
        s.MenuTopTouchTapped = UpperTapped && !UpperDown;
        s.MenuTopTouchX = UpperFX;
        s.MenuTopTouchY = UpperFY;
    }
    TouchTapped = false;
    UpperTapped = false;
    if (MenuToggles > 0)
    {
        MenuToggles--;
        s.MenuToggle = true;
    }
    s.ScreenToggles = ScreenToggles;
    s.LayoutToggles = LayoutToggles;
    ScreenToggles = LayoutToggles = 0;
    s.Hook = !Hooks.empty();
    for (int k = 0; k < InputMap::kNumHotkeys; k++)
    {
        Hotkey& h = Hotkeys[k];
        if (h.Presses == 0) [[likely]]
            continue;
        if (!MenuOpen)
        {
            if (k == InputMap::ActFastForward - InputMap::kFirstHotkey)
            {
                s.FastForwardToggles = h.Presses;
                s.FastForwardPressUs = h.PressUs;
            }
            else
                s.Hotkeys[k] = (uint8_t)std::min(h.Presses, 255);
        }
        h.Presses = 0;
    }
    if (SplitKeys && !MenuOpen)
    {
        // the touch cursor (one physical panel): the right stick moves it, faster the further
        // it is pushed; R3 held is the stylus down where it is
        float rx = 0, ry = 0;
        for (const Node& n : Nodes)
        {
            if (std::fabs(n.RsX) > std::fabs(rx)) rx = n.RsX;
            if (std::fabs(n.RsY) > std::fabs(ry)) ry = n.RsY;
        }
        const int64_t now = NowUs();
        const float dt = CurPrevUs ? std::min((now - CurPrevUs) / 1e6f, 0.05f) : 0.0f;
        CurPrevUs = now;
        auto speed = [](float v)
        {
            constexpr float kDead = 0.18f, kMax = 300.0f;   // DS pixels a second at full tilt
            const float a = std::fabs(v);
            if (a <= kDead)
                return 0.0f;
            const float t = (a - kDead) / (1.0f - kDead);
            return (v < 0 ? -1.0f : 1.0f) * t * t * kMax;
        };
        const float vx = speed(rx), vy = speed(ry);
        if (vx != 0.0f || vy != 0.0f)
        {
            CurX = std::clamp(CurX + vx * dt, 0.0f, 255.0f);
            CurY = std::clamp(CurY + vy * dt, 0.0f, 191.0f);
            CurActiveUs = now;
        }
        CurDown = (CtlAll & (1u << InputMap::CtlR3)) != 0;
        if (CurDown)
        {
            CurActiveUs = now;
            if (!touching)
            {
                s.Touching = true;
                s.TouchX = (uint16_t)CurX;
                s.TouchY = (uint16_t)CurY;
            }
        }
    }
    if (touching)
    {
        // the DS screen fills the panel (4:3 on a 4:3 panel); aspect fit otherwise
        const float W = lowerGame ? (float)PanelW : (float)UpperW, H = lowerGame ? (float)PanelH : (float)UpperH;
        const float FX = lowerGame ? TouchFX : UpperFX, FY = lowerGame ? TouchFY : UpperFY;
        const float sx = W / 256.0f, sy = H / 192.0f;
        float sc = std::min(sx, sy);
        if (const float frac = (lowerGame ? LowerFraction : UpperFraction).load(std::memory_order_relaxed); frac != 1.0f) [[unlikely]]
            sc *= frac;
        const float ox = (W - 256.0f * sc) * 0.5f, oy = (H - 192.0f * sc) * 0.5f;
        const float px = (FX * W - ox) / sc, py = (FY * H - oy) / sc;
        s.Touching = true;
        s.TouchX = (uint16_t)std::clamp((int)px, 0, 255);
        s.TouchY = (uint16_t)std::clamp((int)py, 0, 191);
        // (once a touch: where the DS gets it, for the log)
        if (!DsTouching)
            fprintf(stderr, "input: DS touch at (%d, %d) from the %s panel\n", s.TouchX, s.TouchY, lowerGame ? "lower" : "upper");
    }
    DsTouching = touching;
    s.Exit = ExitReq;
    return s;
}

void InputThread::Loop()
{
    pthread_setname_np(pthread_self(), "mn-input");
    if (RealTime)
    {
        // above the emulator and the flip thread (80), below audio (82), as drastic-nano
        sched_param sp {};
        sp.sched_priority = 81;
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0)
            fprintf(stderr, "input: SCHED_FIFO denied: %s\n", strerror(errno));
    }
    while (Run)
    {
        std::vector<pollfd> fds;
        for (Node& n : Nodes)
            fds.push_back({n.Fd, POLLIN, 0});
        if (Inotify >= 0)
            fds.push_back({Inotify, POLLIN, 0});
        int r = poll(fds.data(), fds.size(), 50);
        PollHooks();
        if (LayoutChanged.exchange(false))
        {
            // the stick maps anew: nothing held keeps a direction of the old setting
            for (Node& n : Nodes)
                n.Held = 0;
            Publish();
        }
        if (r <= 0)
        {
            // a Back hold ends in a timeout here when nothing else moves
            std::lock_guard<std::mutex> lk(Mu);
            CheckBackHold();
            continue;
        }
        bool rescan = false;
        for (size_t i = 0; i < fds.size(); i++)
        {
            if (!(fds[i].revents & (POLLIN | POLLERR | POLLHUP)))
                continue;
            if (Inotify >= 0 && fds[i].fd == Inotify)
            {
                char buf[1024];
                while (read(Inotify, buf, sizeof(buf)) > 0) {}
                rescan = true;
                continue;
            }
            if (fds[i].revents & (POLLERR | POLLHUP))
            {
                rescan = true;
                continue;
            }
            Node& n = Nodes[i];
            input_event evs[64];
            ssize_t got;
            while ((got = read(n.Fd, evs, sizeof(evs))) > 0)
            {
                for (size_t k = 0; k < (size_t)got / sizeof(input_event); k++)
                {
                    const input_event& e = evs[k];
                    // Our queue overflowed and the kernel dropped events (a
                    // release among them would leave a key held): the rest of
                    // the packet is skipped, then the node's state is read back
                    if (e.type == EV_SYN && e.code == SYN_DROPPED)
                    {
                        n.Dropped = true;
                        continue;
                    }
                    if (n.Dropped)
                    {
                        if (e.type == EV_SYN && e.code == SYN_REPORT)
                        {
                            n.Dropped = false;
                            Resync(n);
                            Publish(EventUs(e));
                        }
                        continue;
                    }
                    if (n.Pad)
                        HandlePad(n, e.type, e.code, e.value);
                    if (n.Touch)
                        HandleTouch(n, e.type, e.code, e.value);
                    // each packet on its own: a press and its release read together
                    // are both seen (the release does not hide the press)
                    if (e.type == EV_SYN && e.code == SYN_REPORT)
                        Publish(EventUs(e));
                }
            }
        }
        if (rescan)
        {
            usleep(200 * 1000);
            Scan();
        }
    }
}

}
