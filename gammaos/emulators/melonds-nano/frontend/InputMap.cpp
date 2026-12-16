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

#include "InputMap.h"

#include <ctype.h>
#include <string.h>

#include "Input.h"
#include "Settings.h"

namespace MelonNano
{
namespace InputMap
{

namespace
{

struct ControlInfo
{
    const char* Stored;     // in a setting's value
    const char* Shown;      // in the menu
};

// in Control's order
const ControlInfo kControls[kNumControls] = {
    {"a", "A"}, {"b", "B"}, {"x", "X"}, {"y", "Y"}, {"l1", "L1"}, {"r1", "R1"}, {"l2", "L2"}, {"r2", "R2"},
    {"l3", "L3"}, {"r3", "R3"}, {"start", "START"}, {"select", "SELECT"},
    {"up", "Up"}, {"down", "Down"}, {"left", "Left"}, {"right", "Right"},
    {"rs_up", "RS Up"}, {"rs_down", "RS Down"}, {"rs_left", "RS Left"}, {"rs_right", "RS Right"},
};

struct ActionInfo
{
    const char* Key;
    const char* Label;
    uint32_t DsKey;         // 0: a shortcut
    uint32_t Default;       // the controls bound when the setting is unset
};

// in Action's order
const ActionInfo kActions[kNumActions] = {
    {"map_a",       "A",                kKeyA,      Bit(CtlA)},
    {"map_b",       "B",                kKeyB,      Bit(CtlB)},
    {"map_x",       "X",                kKeyX,      Bit(CtlX)},
    {"map_y",       "Y",                kKeyY,      Bit(CtlY)},
    {"map_l",       "L",                kKeyL,      Bit(CtlL1)},
    {"map_r",       "R",                kKeyR,      Bit(CtlR1)},
    {"map_start",   "START",            kKeyStart,  Bit(CtlStart)},
    {"map_select",  "SELECT",           kKeySelect, Bit(CtlSelect)},
    {"map_up",      "D-pad Up",         kKeyUp,     Bit(CtlUp)},
    {"map_down",    "D-pad Down",       kKeyDown,   Bit(CtlDown)},
    {"map_left",    "D-pad Left",       kKeyLeft,   Bit(CtlLeft)},
    {"map_right",   "D-pad Right",      kKeyRight,  Bit(CtlRight)},
    {"hk_menu",     "Menu",             0,          0},
    {"hk_ff",       "Fast Forward",     0,          Bit(CtlR2)},
    {"hk_swap",     "Swap Screens",     0,          Bit(CtlL2)},
    {"hk_save",     "Save State",       0,          Bit(CtlL1) | Bit(CtlR1) | Bit(CtlSelect)},
    {"hk_load",     "Load State",       0,          0},
    {"hk_lid",      "Close Lid",        0,          0},
    {"hk_overlay",  "FPS Counter Level", 0,         Bit(CtlSelect) | Bit(CtlStart) | Bit(CtlL1)},
};

bool Known(int action) { return action >= 0 && action < kNumActions; }

// a stored value into its controls; false: it names nothing known (or is empty)
bool Parse(const std::string& value, uint32_t& controls)
{
    if (value == "none")
    {
        controls = 0;
        return true;
    }
    uint32_t out = 0;
    size_t at = 0;
    while (at <= value.size())
    {
        size_t end = value.find('+', at);
        if (end == std::string::npos)
            end = value.size();
        std::string name;
        for (size_t i = at; i < end; i++)
            if (!isspace((unsigned char)value[i]))
                name += (char)tolower((unsigned char)value[i]);
        int found = -1;
        for (int c = 0; c < kNumControls; c++)
            if (name == kControls[c].Stored)
                found = c;
        if (found < 0)
            return false;
        out |= Bit(found);
        at = end + 1;
    }
    controls = out;
    return out != 0;
}

// the table of a mapping given each action's controls
template <typename BindingOf> Table Make(BindingOf bindingOf)
{
    Table t;
    for (int a = 0; a < kNumActions; a++)
    {
        const uint32_t controls = bindingOf(a) & kAllControls;
        if (IsHotkey(a))
        {
            t.Combo[a - kFirstHotkey] = controls;
            continue;
        }
        for (uint32_t c = controls; c; c &= c - 1)
            t.Keys[__builtin_ctz(c)] |= kActions[a].DsKey;
    }
    return t;
}

}

const char* Key(int action) { return Known(action) ? kActions[action].Key : ""; }
const char* Label(int action) { return Known(action) ? kActions[action].Label : ""; }
uint32_t DsKey(int action) { return Known(action) ? kActions[action].DsKey : 0; }
const char* ControlName(int control) { return control >= 0 && control < kNumControls ? kControls[control].Shown : ""; }

uint32_t DefaultBinding(int action, bool nintendoLayout)
{
    if (!Known(action))
        return 0;
    if (nintendoLayout)
    {
        // by position: the DS's A is the right hand button, labelled B on these pads
        switch (action)
        {
            case ActA: return Bit(CtlB);
            case ActB: return Bit(CtlA);
            case ActX: return Bit(CtlY);
            case ActY: return Bit(CtlX);
            default: break;
        }
    }
    return kActions[action].Default;
}

uint32_t Binding(int action)
{
    if (!Known(action))
        return 0;
    uint32_t controls = 0;
    if (Parse(Settings::Get(kActions[action].Key), controls))
        return controls;
    return DefaultBinding(action, Settings::GetBool(Settings::Key::NintendoLayout, false));
}

void Bind(int action, uint32_t controls)
{
    if (Known(action))
        Settings::Set(kActions[action].Key, Stored(controls & kAllControls));
}

void Reset(int action)
{
    // (a setting that was never set is left alone: no property is made for it)
    if (Known(action) && !Settings::Get(kActions[action].Key).empty())
        Settings::Set(kActions[action].Key, "");
}

std::string Stored(uint32_t controls)
{
    std::string out;
    for (int c = 0; c < kNumControls; c++)
        if (controls & Bit(c))
        {
            if (!out.empty())
                out += '+';
            out += kControls[c].Stored;
        }
    return out.empty() ? "none" : out;
}

std::string Shown(uint32_t controls)
{
    std::string out;
    for (int c = 0; c < kNumControls; c++)
        if (controls & Bit(c))
        {
            if (!out.empty())
                out += " + ";
            out += kControls[c].Shown;
        }
    return out.empty() ? "None" : out;
}

Table Load()
{
    return Make([](int action) { return Binding(action); });
}

Table Defaults(bool nintendoLayout)
{
    return Make([nintendoLayout](int action) { return DefaultBinding(action, nintendoLayout); });
}

}
}
