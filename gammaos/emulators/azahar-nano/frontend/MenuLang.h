// The words of the in-game menu in the system's language. Ported from
// melonds-nano's frontend (MenuLang.h there, GammaOS's own code): the same
// tables and the same right to left drawing, so a word both menus show reads
// the same in both.
//
// The language is the one the GammaOS home shows: persist.sys.locale (as the
// home's Settings > Language writes it), the language part of it, Chinese
// told apart by its region or script (zh-TW, zh-HK, zh-Hant: Traditional).
// sys.gammaos.azahar_nano.test_lang=<code> overrides it for tests (a runtime
// property, read when the table is read; nothing is written). A language is
// two tables: melonds-nano's (/system/etc/melonds-nano/menu/lang/<code>.json,
// the words the two menus share) and azahar-nano's own
// (/system/etc/azahar-nano/menu/lang/<code>.json, the 3DS settings and their
// help), English text -> its translation; an entry of the second wins. The
// glyphs its words need beyond the art packs' Latin come with each table, one
// pack per panel height (lang/ui_<height>.<code>.pack, MenuGles.cpp). A
// language without a table is English. (Tests: sys.gammaos.azahar_nano.menu_assets=<dir>
// adds <dir>/lang/<code>.json last, and its packs first.)
//
// Every word the menu shows goes through T() with its English text as the
// key; English, and any text without an entry (a game's name, a cheat, a
// number), comes back as it is. Text with figures in it goes through F(): its
// English printf format is the key, the translation keeps the conversions in
// the same order.
//
// The tables are read once, at the first T() of the run (the menu's start
// reads them ahead on a helper thread, MenuLang::Prefetch()), and never change
// after that: T() is a lookup any thread may make. The language therefore
// stays the one the game started with (the home cannot change it while a game
// runs). In English the table is empty and T() returns at once.

#ifndef AZAHAR_NANO_MENULANG_H
#define AZAHAR_NANO_MENULANG_H

#include <stdint.h>

#include <string>

namespace azahar_nano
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

#endif // AZAHAR_NANO_MENULANG_H
