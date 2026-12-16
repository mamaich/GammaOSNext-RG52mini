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

// The words of the in-game menu (and of every screen drawn with its art: the
// DSi files and starting screens, the unpacking screen, the RetroAchievements
// cards) in the system's language.
//
// The language is the one the GammaOS home shows: persist.sys.locale (as the
// home's Settings > Language writes it), the language part of it, Chinese
// told apart by its region or script (zh-TW, zh-HK, zh-Hant: Traditional).
// MELONDS_NANO_LANG=<code> overrides it for tests (nothing is written). A
// language is shipped as three files in /system/etc/melonds-nano/menu/lang:
// <code>.json, English text -> its translation (menu/i18n, made from the
// home's own translations where the words are the same), and the glyphs its
// words need beyond the art packs' Latin, one pack per panel height
// (ui_<height>.<code>.pack). A language without its files is English.
//
// Every word the menu shows goes through T() with its English text as the
// key; English, and any text without an entry (a game's name, a cheat, a
// number), comes back as it is. Text with figures in it goes through F(): its
// English printf format is the key, the translation keeps the conversions in
// the same order.
//
// The table is read once, at the first T() of the run (the menu's helper
// thread reads it ahead at start, MenuLang::Prefetch(): a file of a few dozen
// kilobytes, a millisecond or two off the emulation thread), and never
// changes after that: T() is a lookup any thread may make. The language
// therefore stays the one the game started with (the home cannot change it
// while a game runs). In English the table is empty and T() returns at once;
// nothing of this runs while the menu is closed.

#ifndef MELONDS_NANO_MENULANG_H
#define MELONDS_NANO_MENULANG_H

#include <stdint.h>

#include <string>

namespace MelonNano
{
namespace MenuLang
{

// the translation of an English text (itself when there is none)
const char* T(const char* english);
inline const char* T(const std::string& english) { return T(english.c_str()); }
// printf with the translation of the format
std::string F(const char* englishFormat, ...) __attribute__((format(printf, 1, 2)));
// a count in its words: F(one, n) when n is 1, else F(many, n) (the English
// rule of one; a language without it says the same in both)
std::string Count(int n, const char* oneFormat, const char* manyFormat);   // (formats with one %d)
// strftime with the translation of the format; %b is the month's short name
// in the language (the C library's are English)
std::string Date(const char* englishFormat, int64_t when);

// the language in force: "en", "ja", "zh-cn", ... (read on the first call)
const std::string& Code();
// its text reads right to left (Arabic, Hebrew)
bool Rtl();
// capitals as Turkish writes them (i -> dotted I)
bool TurkishCaps();
// reads the language's table now (on the calling thread): IngameMenu::Init()
// calls it on its helper thread, so the first opening finds it ready
void Prefetch();

// Text as it is drawn, left to right: Arabic letters joined (each in the
// form its neighbours give it, lam alef as one), vowel marks left out, and a
// text with right to left letters put in the order the eye reads it (runs of
// Latin letters and figures keep theirs; brackets mirrored). Text without
// right to left letters is not touched (false, out not written)
bool Visual(const char* utf8, std::string& out);
// the text has letters of a right to left script
bool HasRtl(const char* utf8);

}
}

#endif // MELONDS_NANO_MENULANG_H
