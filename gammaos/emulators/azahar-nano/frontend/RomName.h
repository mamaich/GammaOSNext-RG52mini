// The game's name azahar-nano shows (the in-game menu's title): the one the home showed for it,
// else the game's own title from its SMDH in the system's language, else its file name cleaned up.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace azahar_nano {

// A ROM file's name made readable: the folder and the extension go, and the tags dumps carry
// around the title: a leading 16 digit title id ("00040000000CCE00 "), a numbered set's prefix
// ("0177 - "), everything from a product code on ("CTR-P-AYTE v0.3.0 U.piratelegit ..."),
// version, region and dump marks ("v1.2.0", "(USA)", "[!]", "Decrypted", "Game-decrypted").
// The name as it is when nothing is left.
std::string cleanRomName(const std::string& path);

// The title in an SMDH (the 3DS icon file: "SMDH", its version, then 16 titles of 0x200 bytes,
// each a short title (0x80), a long title (0x100) and a publisher (0x80), UTF-16LE) for a language
// code: the long title, the full name the 3DS HOME menu shows on its top screen ("Donkey Kong
// Country Returns 3D" where the short one reads "DK Country Returns 3D"), line breaks as spaces,
// unless it reads as a description rather than a name (a sentence, or longer than a title runs,
// as homebrew fills it); then the short title. exact: that language's slot only, else English,
// else any slot with a title. "" when the data is no SMDH or holds no title.
std::string smdhTitle(const uint8_t* smdh, size_t size, const std::string& languageCode, bool exact);

// The title of the game in a 3DS ROM (smdhTitle of its ExeFS icon) in the language of the code
// ("en", "ja", "zh-tw", MenuLang::Code()), else in English, else any it has; "" when the ROM
// cannot be read (encrypted, not a 3DS ROM). The home's reader first, then the core's loader
// (setSmdhFallback) for a file only the core opens.
std::string romSmdhTitle(const std::string& romPath, const std::string& languageCode);
// ... in the language only ("" when the SMDH has none for it)
std::string romSmdhTitleExact(const std::string& romPath, const std::string& languageCode);

// The title id of a 3DS ROM file (its NCCH program id) read with the home's reader, without
// the core: 0 when that reader cannot open the file.
uint64_t romTitleId(const std::string& romPath);

// A second reader of a ROM's SMDH for the files the home's reader does not open (a bundle ROM,
// a format the core learns before the reader does): the core's own loader (azn_rom_smdh),
// handed over by main.cpp once the core is loaded. It fills at most cap bytes and returns the
// SMDH's size, 0 when it has none.
void setSmdhFallback(int (*reader)(const char* romPath, uint8_t* out, int cap));

}  // namespace azahar_nano
