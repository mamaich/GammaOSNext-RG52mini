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

// The button mapping: which control of the pad presses which DS button, and which
// control (or controls held together) fires which shortcut.
//
// A control is a button of the pad as the kernel reports it (Control below): the
// face buttons by their label's code, the shoulders, the triggers (a key or an
// analog axis, Input.cpp), the stick clicks, Start, Select, the d-pad and the right
// stick's four ways. The left stick is no control of its own: with Stick as d-pad
// on it presses the d-pad's controls. Back, Mode and Home are not controls either:
// they always open the menu (held: out of the game), so no mapping can lock the
// player out of the menu that changes it.
//
// An action is a DS button or a shortcut (Action below). Each has one setting,
// persist.gammaos.melonds_nano.<key> (the keys in the table of InputMap.cpp:
// map_a .. map_right for the DS buttons, hk_menu .. hk_overlay for the shortcuts),
// read and written through Settings, so a game with a per-game override has its
// own mapping in its file and the other games keep the global one. The value:
//   ""        the default (below),
//   "none"    nothing bound,
//   names joined by '+' ("b", "l1+r1+select"): for a shortcut the controls that
//             fire it when they are all down (one name: that button alone); for a
//             DS button every control named presses it (the menu binds one).
// The names: a b x y l1 r1 l2 r2 l3 r3 start select up down left right rs_up
// rs_down rs_left rs_right.
//
// The defaults are what the frontend always did: each DS button on the control of
// the same name (A and B, X and Y changed over while Nintendo button layout is
// on), fast forward on R2, save state on L1 + R1 + Select, the overlay's next
// level on Select + Start + L1; and L2 swaps the screens. Menu (beyond Back),
// Load State and Close Lid have none.
//
// A shortcut's controls still press their DS buttons (L + R + Select always
// reached the game too). No shortcut fires while the menu is open.
//
// The input thread holds the mapping as a Table: per control the DS keys it
// presses, per shortcut the controls of its combo. It is made here when the game
// starts and when the menu closes (Load()); a key event costs the input thread one
// table entry per control held, the frame loop nothing.

#ifndef MELONDS_NANO_INPUTMAP_H
#define MELONDS_NANO_INPUTMAP_H

#include <stdint.h>

#include <string>

namespace MelonNano
{
namespace InputMap
{

enum Control : int
{
    CtlA, CtlB, CtlX, CtlY, CtlL1, CtlR1, CtlL2, CtlR2, CtlL3, CtlR3, CtlStart, CtlSelect,
    CtlUp, CtlDown, CtlLeft, CtlRight, CtlRsUp, CtlRsDown, CtlRsLeft, CtlRsRight,
    kNumControls,
};

constexpr uint32_t Bit(int control) { return 1u << control; }
constexpr uint32_t kAllControls = (1u << kNumControls) - 1;

enum Action : int
{
    // the DS buttons, in the menu's order
    ActA, ActB, ActX, ActY, ActL, ActR, ActStart, ActSelect, ActUp, ActDown, ActLeft, ActRight,
    // the shortcuts
    ActMenu, ActFastForward, ActSwapScreens, ActSaveState, ActLoadState, ActLid, ActOverlay,
    kNumActions,
};
constexpr int kFirstHotkey = ActMenu;
constexpr int kNumHotkeys = kNumActions - kFirstHotkey;
constexpr bool IsHotkey(int action) { return action >= kFirstHotkey; }

struct Table
{
    // the DS keys (Input.h kKey*) each control presses
    uint32_t Keys[kNumControls] {};
    // the controls that fire each shortcut when all of them are down (0: none)
    uint32_t Combo[kNumHotkeys] {};

    // the DS keys a set of controls presses
    uint32_t KeysOf(uint32_t controls) const
    {
        uint32_t keys = 0;
        for (; controls; controls &= controls - 1)
            keys |= Keys[__builtin_ctz(controls)];
        return keys;
    }
};

// the setting's short key ("map_a", "hk_swap"), the row's label ("A", "Swap Screens")
const char* Key(int action);
const char* Label(int action);
// the DS key bit of a DS button action (0 for a shortcut)
uint32_t DsKey(int action);

// the controls an action is bound to: by default, and now (the setting, the default
// when it is unset or names nothing known)
uint32_t DefaultBinding(int action, bool nintendoLayout);
uint32_t Binding(int action);
// binds it (0: nothing bound, stored as "none") or gives it its default back
void Bind(int action, uint32_t controls);
void Reset(int action);

// a set of controls as the setting stores it ("l1+r1+select", "none") and as the
// menu shows it ("L1 + R1 + Select", "None")
std::string Stored(uint32_t controls);
std::string Shown(uint32_t controls);
const char* ControlName(int control);

// the mapping in force (the settings) and the built-in one (what the menu itself
// is driven by, whatever the player bound)
Table Load();
Table Defaults(bool nintendoLayout);

}
}

#endif // MELONDS_NANO_INPUTMAP_H
