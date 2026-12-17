#define LOG_TAG "azahar-nano"

#include "PadMap.h"

#include <string.h>
#include <string>

#include <cutils/properties.h>
#include <log/log.h>

#include "AzaharNanoApi.h"
#include "AzaharSettings.h"

namespace azahar_nano {
namespace padmap {

namespace {

struct PhysInfo {
    const char* name;
    const char* label;
};
constexpr PhysInfo kPhys[kPhysCount] = {
    {"south", "Bottom face button"}, {"east", "Right face button"}, {"north", "Top face button"},
    {"west", "Left face button"},    {"l1", "L1"},                  {"r1", "R1"},
    {"l2", "L2"},                    {"r2", "R2"},                  {"start", "START"},
    {"select", "SELECT"},            {"l3", "L3 (left stick click)"},
    {"r3", "R3 (right stick click)"}, {"home", "Home / Back"},
    {"up", "D-Pad Up"},              {"down", "D-Pad Down"},        {"left", "D-Pad Left"},
    {"right", "D-Pad Right"},
};

struct FuncInfo {
    const char* key;
    const char* label;
    int button;
    uint8_t phys;   // the default control (the face buttons: the Xbox layout's), kNoPhys: none
};
constexpr FuncInfo kFunc[kFuncCount] = {
    {"map_a", "A", AZN_BUTTON_A, kSouth},
    {"map_b", "B", AZN_BUTTON_B, kEast},
    {"map_x", "X", AZN_BUTTON_X, kNorth},
    {"map_y", "Y", AZN_BUTTON_Y, kWest},
    {"map_l", "L", AZN_TRIGGER_L, kL1},
    {"map_r", "R", AZN_TRIGGER_R, kR1},
    {"map_zl", "ZL", AZN_BUTTON_ZL, kL2},
    {"map_zr", "ZR", AZN_BUTTON_ZR, kR2},
    {"map_start", "START", AZN_BUTTON_START, kStart},
    {"map_select", "SELECT", AZN_BUTTON_SELECT, kSelect},
    {"map_up", "D-Pad Up", AZN_DPAD_UP, kUp},
    {"map_down", "D-Pad Down", AZN_DPAD_DOWN, kDown},
    {"map_left", "D-Pad Left", AZN_DPAD_LEFT, kLeft},
    {"map_right", "D-Pad Right", AZN_DPAD_RIGHT, kRight},
    {"map_menu", "Shortcut: Menu (hold to exit)", 0, kHome},
    {"map_ff", "Shortcut: Fast Forward", 0, kR3},
    {"map_save", "Shortcut: Save State", 0, kNoPhys},
    {"map_load", "Shortcut: Load State", 0, kNoPhys},
    {"map_layout", "Shortcut: Screen Layout", 0, kNoPhys},
};

int defaultPhys(int fn, bool nintendo) {
    if (nintendo) {
        // by position: east is A, south is B, north is X, west is Y
        switch (fn) {
        case kFnA: return kEast;
        case kFnB: return kSouth;
        case kFnX: return kNorth;
        case kFnY: return kWest;
        default: break;
        }
    }
    return kFunc[fn].phys;
}

std::string propOf(int fn) {
    return std::string(settings::kPrefix) + kFunc[fn].key;
}

bool nintendoLayout() {
    return settings::getBool("persist.gammaos.azahar_nano.nintendo_layout", false);
}

// What a button's property holds: a control, kNoPhys for "none", -1 for nothing stored (or a
// name no control has, which counts as nothing stored).
int stored(int fn) {
    char v[PROPERTY_VALUE_MAX] = {};
    if (settings::get(propOf(fn).c_str(), v, "") <= 0) return -1;
    if (!strcmp(v, "none")) return kNoPhys;
    for (int p = 0; p < kPhysCount; p++)
        if (!strcmp(v, kPhys[p].name)) return p;
    ALOGW("pad map: %s holds \"%s\", which is no control; the default applies", kFunc[fn].key, v);
    return -1;
}

void store(int fn, int phys) {
    settings::set(propOf(fn).c_str(), phys == kNoPhys ? "none" : kPhys[phys].name);
}

} // namespace

const char* physName(int phys) { return phys >= 0 && phys < kPhysCount ? kPhys[phys].name : "none"; }
const char* physLabel(int phys) { return phys >= 0 && phys < kPhysCount ? kPhys[phys].label : "Not bound"; }
const char* funcKey(int fn) { return fn >= 0 && fn < kFuncCount ? kFunc[fn].key : ""; }
const char* funcLabel(int fn) { return fn >= 0 && fn < kFuncCount ? kFunc[fn].label : ""; }
int funcButton(int fn) { return fn >= 0 && fn < kFuncCount ? kFunc[fn].button : 0; }

Table defaults(bool nintendo) {
    Table t;
    memset(t.fn, kFnNone, sizeof(t.fn));
    for (int f = 0; f < kFuncCount; f++) {
        const int p = defaultPhys(f, nintendo);
        if (p != kNoPhys) t.fn[p] = (uint8_t)f;
    }
    return t;
}

Table load() {
    const bool nintendo = nintendoLayout();
    Table t;
    memset(t.fn, kFnNone, sizeof(t.fn));
    int choice[kFuncCount];
    // the stored bindings first: a control two buttons name goes to the first of them
    for (int f = 0; f < kFuncCount; f++) {
        choice[f] = stored(f);
        if (choice[f] >= 0 && choice[f] != kNoPhys && t.fn[choice[f]] == kFnNone) t.fn[choice[f]] = (uint8_t)f;
    }
    // then the defaults of the buttons with nothing stored, where their control is still free
    for (int f = 0; f < kFuncCount; f++) {
        if (choice[f] >= 0) continue;
        const int p = defaultPhys(f, nintendo);
        if (p != kNoPhys && t.fn[p] == kFnNone) t.fn[p] = (uint8_t)f;
    }
    // the menu is never out of reach
    if (boundPhys(t, kFnMenu) == kNoPhys) t.fn[kHome] = kFnMenu;
    return t;
}

int boundPhys(const Table& t, int fn) {
    for (int p = 0; p < kPhysCount; p++)
        if (t.fn[p] == fn) return p;
    return kNoPhys;
}

bool bind(int fn, int phys) {
    if (fn < 0 || fn >= kFuncCount || phys < 0 || phys >= kPhysCount) return false;
    const Table t = load();
    const int old = boundPhys(t, fn);
    const int was = t.fn[phys];
    if (was == fn) return true;
    if (was == kFnMenu && old == kNoPhys) return false;
    store(fn, phys);
    if (was != kFnNone) store(was, old);
    ALOGI("pad map: %s on %s%s%s", kFunc[fn].key, kPhys[phys].name, was != kFnNone ? ", and " : "",
          was != kFnNone ? (std::string(kFunc[was].key) + " on " + physName(old)).c_str() : "");
    return true;
}

bool clear(int fn) {
    if (fn < 0 || fn >= kFuncCount || fn == kFnMenu) return false;
    store(fn, kNoPhys);
    ALOGI("pad map: %s on nothing", kFunc[fn].key);
    return true;
}

void resetAll() {
    for (int f = 0; f < kFuncCount; f++) settings::set(propOf(f).c_str(), "");
    ALOGI("pad map: every button on its default");
}

} // namespace padmap
} // namespace azahar_nano
