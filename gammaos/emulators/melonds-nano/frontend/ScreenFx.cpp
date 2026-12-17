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

#include "ScreenFx.h"

#include <math.h>
#include <stdlib.h>

#include <algorithm>

#include "NanoProps.h"
#include "Settings.h"

namespace MelonNano
{
namespace ScreenFx
{

namespace
{

// by Id
const char* const kNames[Count] = {
    "None",
    "2xPrescaleFast_LCD",
    "2xPrescale_LCD_Light",
    "2xPrescale_LCD_Strong",
    "2xPrescale_Grid_Soft",
    "2xPrescale_Grid_Strong",
    "2xPrescale_Hybrid",
    "2xPrescale_Scanline",
    "2xPrescaleFast",
    "3xPrescaleFast",
    "4xLCD_Dot",
    "4xLCD_Grid_Light",
    "4xLCD_Grid_Medium",
    "4xLCD_Grid_Strong",
    "4xLCD_Subpixel",
    "LCD1x",
    "LCD3x",
    "Retro",
};

// None, then drastic-nano's list order (its .dfx names sorted byte by byte),
// then azahar-nano's three in the same order: every name sorts after the
// one before it, so the list reads as one sorted list
const int kMenu[Count] = {
    None, PrescaleFast, PrescaleFastLcd, GridSoft, GridStrong, Hybrid, LcdLight, LcdStrong, Scanline,
    Prescale3Fast, Dot, GridLight, GridMedium, GridHeavy, Subpixel, Lcd1x, Lcd3x, Retro,
};

// the drastic-nano shader the device's vendor build.prop sets (the user's
// drastic-nano choice once made there)

std::string LastSource = "none";

}

const char* Name(int fx)
{
    return fx >= 0 && fx < Count ? kNames[fx] : "";
}

int FromName(const std::string& name)
{
    if (name.empty())
        return None;
    for (int i = 0; i < Count; i++)
        if (name == kNames[i])
            return i;
    return -1;
}

int MenuOrder(int i)
{
    return i >= 0 && i < Count ? kMenu[i] : None;
}

bool NeedsPanelPixels(int fx, int cell)
{
    static const int route = []
    {
        const char* e = getenv("MELONDS_NANO_FX_COPY");
        return e && e[0] ? (e[0] == '1' ? 1 : 0) : -1;
    }();
    if (fx <= None || fx >= Count)
        return false;
    if (route == 1)
        return true;
    // the stripes and dark rows of the panel, and a resampling of its own
    const bool panelLook = fx == PrescaleFastLcd || fx == LcdLight || fx == LcdStrong || fx == Hybrid ||
                           fx == PrescaleFast || fx == Prescale3Fast;
    if (route == 0)
        return panelLook;
    return fx < Dot || fx > Subpixel || cell > 1;
}

int Prescale(int fx)
{
    if (fx == Prescale3Fast)
        return 3;
    return fx > None && fx <= PrescaleFast ? 2 : 0;
}

int Cell(double w, double h)
{
    if (w <= 0 || h <= 0)
        return 1;
    // DS pixels per panel pixel, across plus down (each axis moves one of the
    // two DS coordinates), as the derivatives give it
    const double perPx = 256.0 / w + 192.0 / h;
    const double cell = floor(1.0 / std::max(perPx, 1.0e-4) + 0.5);
    return cell < 1.0 ? 1 : cell > 15.0 ? 15 : (int)cell;
}

int Resolve()
{
    if (const char* e = getenv("MELONDS_NANO_SHADER"); e && e[0])
    {
        const int fx = FromName(e);
        LastSource = std::string("MELONDS_NANO_SHADER") + (fx < 0 ? " (not one of the LCD set: None)" : "");
        return fx < 0 ? None : fx;
    }
    const std::string own = Settings::Get(Settings::Key::Shader);
    if (!own.empty())
    {
        const int fx = FromName(own);
        const std::string device = GetProp("ro.gammaos.melonds_nano.default.shader", "");
        const std::string saved = GetProp(std::string("persist.gammaos.melonds_nano.") + Settings::Key::Shader, "");
        LastSource = Settings::OverrideActive() ? "the setting (per-game override)"
                   : saved.empty() && own == device ? "the device default (ro.gammaos.melonds_nano.default.shader)"
                                                    : "the setting";
        if (fx < 0)
            LastSource += " (not one of the LCD set: None)";
        return fx < 0 ? None : fx;
    }
    // (the device's default, ro.gammaos.melonds_nano.default.shader, is the
    // key's default in Settings::Get() above: here neither is set)
    LastSource = "no setting, no device default";
    return None;
}

std::string ResolveSource()
{
    return LastSource;
}

}
}
