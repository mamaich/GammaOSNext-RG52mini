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

// The LCD screen effects (the menu's "Shader" row, Settings::Key::Shader):
// the GammaOS one pass LCD set drastic-nano ships as .dfx shaders, the
// 2xPrescale family and the 4xLCD family, and the LCD set azahar-nano draws
// (LCD1x, LCD3x and Retro: azahar-nano's gammaos_lcd_shaders.h), drawn here
// by our own Vulkan passes and compiled into the binary (no files are read).
// Each looks as it does in drastic-nano or azahar-nano at the same panel
// size. No CRT effects.
//
// Every effect is a resampling of the screen to the panel (the prescale
// ones) times a factor that depends only on where the panel pixel is. The
// factors are worked out on the CPU, exactly as drastic-nano's shaders
// compute them, as small tiles that repeat over the screen
// (ScreenFxTile.h); the passes only fetch them. Three passes draw an effect:
//   - the renderer's fused output pass, as it writes the scanout image
//     (VKRenderer::SetOutputFx(): one factor, or a fetch of the tile): where
//     the panels show that image pixel for pixel (the RG DS Plus at 4x:
//     every effect), and where the planes scale it, for the 4xLCD family
//     when the panel has one cell per DS pixel (the RG DS: there the family
//     is one brightness factor and nothing else). No pass of its own;
//   - the copy pass (VkPresent, shaders/ScreenFxFS.glsl): at the panel's own
//     resolution, for every other effect where the planes would scale the
//     image (the RG DS at 3x and 4x: the RGB stripes, the prescale resampling
//     that is the whole of 2xPrescaleFast and 3xPrescaleFast, and the soft
//     grids and scanlines, whose edges a fraction of a panel pixel wide the
//     plane's filter would smear: drawn at 4x and shrunk they come out 8 to 21
//     levels of 255 off on average and change between the 4x and the 3x frames
//     of the dynamic resolution), and wherever the copy pass runs anyway.
//     There the renderer composes into a canvas at the panel grid's scale
//     (2x on the RG DS), the copy pass making the panel's pixels from it;
//   - the in-game menu's frozen game (MenuFS, the same factors worked out in
//     the shader for its one picture), so the menu draws over the game as it
//     looks.
// None costs nothing: the passes are exactly as without an effect.
//
// What the frontend draws over the game (RetroAchievements' cards, the pill,
// the badges, the performance box: the renderer's overlay) never gets an
// effect: the fused pass draws it after the effect's lines, and where the copy
// pass makes the panel's pixels the boxes go over its result at those pixels
// (VKRenderer::SetOverlayOnPanel(), VkPresent::PanelOverlays()). The menu's
// frozen game is the game alone.
//
// With Key::Shader unset the device's default is drawn: device data init sets
// from ro.gammaos.device as ro.gammaos.melonds_nano.default.shader
// (melonds-nano.rc, the user's decision of 11-14: 2xPrescaleFast_LCD on the RG
// DS, 4xLCD_Subpixel on the RG DS Plus), read by Settings as the key's default; a device
// without one draws None. The same rule on every device; the player's choice
// (None included), a per-game override and MELONDS_NANO_SHADER come first.

#ifndef MELONDS_NANO_SCREENFX_H
#define MELONDS_NANO_SCREENFX_H

#include <stdint.h>

#include <string>

namespace MelonNano
{
namespace ScreenFx
{

// the effects (ScreenFxTile.cpp and shaders/ScreenFxMask.glsl number them the same)
enum Id
{
    None = 0,
    PrescaleFastLcd,    // 2xPrescaleFast_LCD
    LcdLight,           // 2xPrescale_LCD_Light
    LcdStrong,          // 2xPrescale_LCD_Strong
    GridSoft,           // 2xPrescale_Grid_Soft
    GridStrong,         // 2xPrescale_Grid_Strong
    Hybrid,             // 2xPrescale_Hybrid
    Scanline,           // 2xPrescale_Scanline
    PrescaleFast,       // 2xPrescaleFast
    Prescale3Fast,      // 3xPrescaleFast
    Dot,                // 4xLCD_Dot
    GridLight,          // 4xLCD_Grid_Light
    GridMedium,         // 4xLCD_Grid_Medium
    GridHeavy,          // 4xLCD_Grid_Strong
    Subpixel,           // 4xLCD_Subpixel
    // azahar-nano's set (after the drastic-nano ones, so their numbers stay):
    // keyed to the DS pixels, fading out below 3 panel pixels per DS pixel
    Lcd1x,              // LCD1x: soft dark lines between the pixels both ways
    Lcd3x,              // LCD3x: soft dark rows and an R, G, B column split of every pixel
    Retro,              // Retro: each pixel a lit square with a thin dark gap
    Count
};

// the drastic-nano name ("None" for 0); "" out of range
const char* Name(int fx);
// the effect of that name (case as drastic-nano writes it, "" and "None" are
// None); -1 when it is not one of these
int FromName(const std::string& name);
// the menu's order: None, then the names sorted as drastic-nano's list shows
// them (byte by byte), azahar-nano's three last (their names sort after the
// drastic-nano ones the same way)
int MenuOrder(int i);

// The effect needs the panel's own pixels where the planes scale the image:
// every one but the 4xLCD family at one cell per DS pixel (see the top of
// this file; azahar-nano's set has soft edges a fraction of a panel pixel
// wide, as the grids do). Those go through the copy pass at the panel's resolution.
// MELONDS_NANO_FX_COPY=1 sends every effect there (tests), =0 keeps every
// effect that follows the DS pixels in the fused pass (grids, scanlines,
// dots: the look then follows the plane's filter)
bool NeedsPanelPixels(int fx, int cell);
// the prescale factor of the effect's resampling in the copy pass (2 or 3),
// 0 for the 4xLCD family and None (a nearest fetch)
int Prescale(int fx);

// Panel pixels per DS pixel as the 4xLCD family counts them for a DS screen
// shown w x h panel pixels big (drastic-nano's shaders take it from the
// screen space derivatives of the DS pixel position: the two axes summed)
int Cell(double w, double h);
// what the passes are given: the effect (bits 0-4) | its cell size << 5
// (bits 5-8; 0 for None). The menu adds kCodeTurned (MenuFS)
inline uint32_t Code(int fx, int cell)
{
    return fx > None && fx < Count ? (uint32_t)fx | ((uint32_t)(cell < 1 ? 1 : cell > 15 ? 15 : cell) << 5) : 0u;
}
constexpr uint32_t kCodeTurned = 0x200u;
static_assert(Count <= 32, "Code() holds the effect in five bits");

// The effect the settings choose (see the top of this file).
// MELONDS_NANO_SHADER=<name> wins over everything (tests and benches; a
// runtime knob, never written anywhere)
int Resolve();
// what Resolve() went by, for the log
std::string ResolveSource();

}
}

#endif // MELONDS_NANO_SCREENFX_H
