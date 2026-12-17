// Helpers the menu's files share (Overlay.cpp, OverlayPages.cpp, OverlayDraw.cpp): number
// text, the keys of the menu, small string tools. Not part of the menu's interface.
#pragma once

#include <string>

#include "Overlay.h"

namespace azahar_nano {
namespace ovl {

std::string lowerCase(std::string s);
std::string trimmed(const std::string& s);
bool parseNumber(const std::string& s, double* out);
bool sameNumber(double a, double b);
// The text a number setting is stored as (see OverlayPages.cpp).
std::string numberText(double v, int decimals);
// The next value Left (dir -1) or Right (+1) gives a number row.
double nextNumber(const NumberSpec& n, int dir);
// A number row's value as the row shows it (in the system's language), with what the core
// runs for a stored value out of range.
std::string numberValue(const NumberSpec& n);
int64_t monoNs();

// the slots the Save state / Load state rows step through (1..kSlots, the core's numbers)
constexpr int kSlots = 10;

// Fixed page indices, so open() can put the page stack back as it was when the menu closed.
constexpr int kPageTop = 0, kPageDisplay = 1, kPageSound = 2, kPageSystem = 3, kPageControls = 4,
              kPageDrivers = 5, kPageConfirm = 6, kPageCheats = 7, kPageCheatRemove = 8,
              kPageAdvanced = 9, kPageAdvTiming = 10, kPageAdvRenderer = 11, kPageAdvLayout = 12,
              kPageAdvTextures = 13, kPageAdvSystem = 14, kPageAdvTweaks = 15, kPagePerformance = 16,
              kPageKeyboard = 17, kPageMapping = 18, kPageContent = 19, kPageContentFiles = 20,
              kPageContentWork = 21, kPageHotkeys = 22, kPageNet = 23;
constexpr int kPageCount = 24;

} // namespace ovl
} // namespace azahar_nano
