// PadMap: which physical control of the pad presses which 3DS button or shortcut.
//
// The physical controls are the pad's buttons by where they sit (the kernel codes the pads
// report: BTN_SOUTH, BTN_TL, the hat or the d-pad keys, the Home / Back key). Each 3DS button
// and each shortcut of the frontend (the menu, fast forward, save state, load state, the
// screen layout) holds at most one of them; a
// control does one thing. The input thread keeps the table the other way round (control ->
// what it does) and looks a press up in it, nothing more.
//
// Stored one property per button, persist.gammaos.azahar_nano.map_<button> = the control's
// name ("south", "l1", "home"), "none" for a button nothing presses, empty for the default.
// The defaults are what the frontend did before the table existed: the face buttons by the
// Button Layout option, L1/R1 = L/R, L2/R2 = ZL/ZR, Start, Select, the d-pad, Home / Back
// opens the menu (held: exits the game) and R3 toggles fast forward; the save state, load
// state and screen layout shortcuts have no control until one is bound. Read through
// AzaharSettings, so a per-game override holds its own table.
#pragma once

#include <stdint.h>

namespace azahar_nano {
namespace padmap {

enum Phys : uint8_t {
    kSouth, kEast, kNorth, kWest, kL1, kR1, kL2, kR2, kStart, kSelect, kL3, kR3, kHome,
    kUp, kDown, kLeft, kRight,
    kPhysCount,
    kNoPhys = 0xff,
};

// The 3DS buttons first, then the shortcuts (kFnMenu on).
enum Func : uint8_t {
    kFnA, kFnB, kFnX, kFnY, kFnL, kFnR, kFnZL, kFnZR, kFnStart, kFnSelect,
    kFnUp, kFnDown, kFnLeft, kFnRight,
    kFnMenu, kFnFastForward, kFnSaveState, kFnLoadState, kFnLayout,
    kFuncCount,
    kFnNone = 0xff,
};

// What each control does, by control.
struct Table {
    uint8_t fn[kPhysCount];
};

// The name a control is stored under and the one the menu shows (English).
const char* physName(int phys);
const char* physLabel(int phys);
// A button's short key (the property is settings::kPrefix + it) and its row label (English).
const char* funcKey(int fn);
const char* funcLabel(int fn);
// The AZN_* code of a 3DS button (0 for a shortcut).
int funcButton(int fn);

// The table with nothing stored, for a Button Layout.
Table defaults(bool nintendo);
// The table as stored (the override's while one is active), over the defaults of the Button
// Layout in force. The menu always keeps a control: without one, Home / Back opens it.
Table load();
// The control a button holds in a table (kNoPhys: none).
int boundPhys(const Table& t, int fn);

// A button takes a control. What that control did before takes the button's old control (the
// two swap), so no button is lost by binding another. False when it would leave the menu
// without a control (nothing written).
bool bind(int fn, int phys);
// A button with no control. False for the menu, which always keeps one (nothing written).
bool clear(int fn);
// Every button back to its default.
void resetAll();

} // namespace padmap
} // namespace azahar_nano
