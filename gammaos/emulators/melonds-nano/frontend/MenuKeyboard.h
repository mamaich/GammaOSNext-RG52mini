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

// The in-game menu's on-screen keyboard, drawn on the lower panel (the one
// with the touch screen) while a text field on the upper panel is filled in
// (the RetroAchievements login).
//
// The keys are GammaOS's own tables of the nano home's keyboard
// (frameworks/base/cmds/gammaos-nano NanoOskLayouts.h: the QWERTY page and
// its symbols page, made from the Leanback keyboards), laid out by their
// fractions over the room the panel has, so any panel size gets the same
// proportions. Beside them a column of large buttons: the field's action
// (Next, Log in), Show / Hide for a password, Cancel.
//
// Buttons: the d-pad moves the focus (the nearest key in that direction;
// Right past a row's end reaches the buttons), A presses the focused key,
// B deletes the character before the caret (on an empty field it leaves),
// Y is Shift (twice quickly: caps lock), X the symbols page, L and R move
// the caret, Select goes to the next field, Start does the action.
// Touch: a finger on a key lights it, the key is pressed when the finger
// lifts on it (sliding to another key before that is fine); a touch on the
// field's text puts the caret at the nearest gap between its characters.

#ifndef MELONDS_NANO_MENUKEYBOARD_H
#define MELONDS_NANO_MENUKEYBOARD_H

#include <stdint.h>

#include <string>
#include <vector>

#include "MenuGfx.h"

namespace MelonNano
{

// a text being typed: its bytes (UTF-8) and the caret (a byte offset)
struct TextField
{
    std::string Text;
    int Caret = 0;
    size_t MaxBytes = 128;
    // wipes the text (a password: the bytes are overwritten before they go)
    void Wipe();
};

class MenuKeyboard
{
public:
    enum class Result : uint8_t
    {
        None,
        Edited,         // the text or the caret changed
        Action,         // Start, or the action button: next field / log in
        Cancel,         // B on an empty field, or the Cancel button
        NextField,      // Select
        Reveal,         // the Show / Hide button
        Hardcore,       // the Hardcore button
    };

    // what the button column says, the field shown in the header
    struct Labels
    {
        std::string Field;          // "Username"
        std::string ActionText;     // "Next", "Log in"
        MenuIcon ActionIcon = MenuIcon::Enter;
        bool Masked = false;        // a password
        bool Revealed = false;      // ... shown as it is
        bool Busy = false;          // the action runs ("Signing in..."): its button is dimmed
        int Hardcore = -1;          // a Hardcore choice: -1 none, 0 off, 1 on
        std::string Placeholder;    // shown in an empty field ("": the login's own words)
    };

    // the letters page, Shift off, the focus on the first letter row
    void Reset();
    // one menu frame: pressed = keys pressed since the last frame, fire =
    // the direction that fired (held keys repeat, IngameMenu's timing)
    Result Keys(TextField& f, uint32_t pressed, uint32_t fire, float now);
    // the touch on the lower panel in its units: down while a finger is on
    // it; tapped: it touched and lifted since the last frame
    Result Touch(TextField& f, bool down, bool tapped, float x, float y, float now);
    // the keyboard over the lower panel's list (it fills the panel above the
    // hints); t: seconds, for the caret's blink and the press flash
    void Draw(MenuDrawList& L, const TextField& f, const Labels& lab, uint32_t accent, float alpha, float t);
    // the box the keys and the buttons stand on (units of the panel)
    void Ground(const MenuUnits& u, float& x, float& y, float& w, float& h) const;
    // the focused key's label (tests, the log)
    std::string FocusName() const;
    // (tests) the key of a character pressed: the focus goes to it, the page
    // and Shift as it needs; false when no key has it
    bool Type(TextField& f, uint32_t cp, float now);

private:
    struct Box
    {
        float X = 0, Y = 0, W = 0, H = 0;
    };
    struct Geometry
    {
        Box Head;               // the field's name and its text
        Box Grid;               // the keys
        Box Buttons[4];         // action, show/hide, cancel, hardcore
        float Gap = 0;
    };
    Geometry Layout(const MenuUnits& u) const;
    Box KeyBox(const Geometry& g, int row, int col) const;
    const void* Board() const;  // the page's OskKeyboard
    int Rows() const;
    int Cols(int row) const;
    void Clamp();
    void Move(int dir);         // 0 up, 1 down, 2 left, 3 right
    Result Press(TextField& f, int row, int col, float now);
    Result PressButton(TextField& f, int b, float now);
    void Insert(TextField& f, uint32_t cp);
    void Backspace(TextField& f);
    void ShiftKey(float now);
    // what is under a point: 0 nothing, 1 a key (row, col), 2 a button (row = which),
    // 3 the field's text
    int Hit(float x, float y, int& row, int& col) const;
    // the caret to the gap nearest to x (units of the panel) in the field's text
    void CaretAt(TextField& f, float x) const;

    bool Symbols = false;
    int Shift = 0;              // 0 off, 1 the next letter, 2 locked
    float ShiftAt = -10;
    int Row = 1, Col = 0;
    int Button = -1;            // >= 0: the focus is on a button
    float WantX = -1;           // the column kept across the space bar
    bool Masked = false;        // (what the last Draw() showed: Show / Hide is a button then)
    bool HardcoreButton = false;    // (... and the Hardcore button)
    // the touch: a finger is down, and on what
    bool Finger = false;
    int FingerHit = 0, FingerRow = 0, FingerCol = 0;
    float FlashT = -10;         // a press, for its flash
    int FlashRow = -1, FlashCol = -1, FlashButton = -1;
    MenuUnits LastUnits;
    // the field as the last Draw() put it: its box, where its text's first
    // character starts (the text slides left with a far caret), and the gaps
    // between its characters (byte offset, units from the start; a password's
    // as its dots when they are shown)
    float HeadX = 0, HeadY = 0, HeadW = 0, HeadH = 0, HeadOrigin = 0;
    std::vector<std::pair<int, float>> Gaps;
};

}

#endif // MELONDS_NANO_MENUKEYBOARD_H
