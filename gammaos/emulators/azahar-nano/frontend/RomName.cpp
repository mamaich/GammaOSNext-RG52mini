// The game's name (RomName.h): the file name cleaned up, and the title an SMDH holds. No Android
// dependency (a host test builds it alone); reading the SMDH out of a ROM is RomTitle.cpp.
#include "RomName.h"

#include <cctype>
#include <cstring>
#include <vector>

namespace azahar_nano {

namespace {

bool isHex(const std::string& s) {
    for (char c : s)
        if (!isxdigit((unsigned char)c)) return false;
    return !s.empty();
}

// "CTR-P-AYTE", "KTR-N-AABC": the cartridge's product code
bool isProductCode(const std::string& t) {
    return t.size() == 10 && (t.compare(0, 4, "CTR-") == 0 || t.compare(0, 4, "KTR-") == 0) && t[5] == '-' &&
           isalpha((unsigned char)t[4]);
}

// "v0.3.0", "v1", "V1.2": a version
bool isVersion(const std::string& t) {
    if (t.size() < 2 || (t[0] != 'v' && t[0] != 'V') || !isdigit((unsigned char)t[1])) return false;
    for (size_t i = 1; i < t.size(); i++)
        if (!isdigit((unsigned char)t[i]) && t[i] != '.') return false;
    return true;
}

std::string lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// what a dump adds after the title: "decrypted", "Game-decrypted", "U.piratelegit", "W.standard",
// and, in a name that carries a title id or a product code, a lone region letter ("U"; never in
// a plain name: "Pokemon X")
bool isDumpMark(const std::string& t, bool dumpStyle) {
    const std::string l = lower(t);
    if (l == "decrypted" || l == "encrypted" || l == "game-decrypted" || l == "game-encrypted" || l == "trimmed")
        return true;
    if (l.find(".piratelegit") != std::string::npos || l.find(".standard") != std::string::npos) return true;
    return dumpStyle && t.size() == 1 && isupper((unsigned char)t[0]);
}

void trimSpaces(std::string& s) {
    while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
    size_t a = 0;
    while (a < s.size() && isspace((unsigned char)s[a])) a++;
    s.erase(0, a);
}

// a UTF-16LE field of the SMDH (size bytes, 0 ended) as UTF-8, its line breaks as spaces
std::string utf8Of(const uint8_t* p, size_t size) {
    std::string out;
    for (size_t i = 0; i + 1 < size; i += 2) {
        uint32_t c = (uint32_t)p[i] | ((uint32_t)p[i + 1] << 8);
        if (!c) break;
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < size) {
            const uint32_t lo = (uint32_t)p[i + 2] | ((uint32_t)p[i + 3] << 8);
            if (lo >= 0xDC00 && lo < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                i += 2;
            }
        }
        if (c == '\n' || c == '\r') c = ' ';
        if (c < 0x80) {
            out += (char)c;
        } else if (c < 0x800) {
            out += (char)(0xC0 | (c >> 6));
            out += (char)(0x80 | (c & 63));
        } else if (c < 0x10000) {
            out += (char)(0xE0 | (c >> 12));
            out += (char)(0x80 | ((c >> 6) & 63));
            out += (char)(0x80 | (c & 63));
        } else {
            out += (char)(0xF0 | (c >> 18));
            out += (char)(0x80 | ((c >> 12) & 63));
            out += (char)(0x80 | ((c >> 6) & 63));
            out += (char)(0x80 | (c & 63));
        }
    }
    // (no doubled or trailing spaces where a line was broken)
    std::string t;
    for (char ch : out)
        if (!(ch == ' ' && (t.empty() || t.back() == ' '))) t += ch;
    while (!t.empty() && t.back() == ' ') t.pop_back();
    return t;
}

// the SMDH's language slot of a MenuLang code (its file order: Japanese, English, French, German,
// Italian, Spanish, Simplified Chinese, Korean, Dutch, Portuguese, Russian, Traditional Chinese)
int slotOf(const std::string& code) {
    static const char* const kCodes[12] = {"ja", "en", "fr", "de", "it", "es", "zh-cn", "ko", "nl", "pt", "ru", "zh-tw"};
    for (int k = 0; k < 12; k++)
        if (code == kCodes[k]) return k;
    return 1;
}


}  // namespace

std::string cleanRomName(const std::string& path) {
    std::string s = path;
    const size_t slash = s.find_last_of('/');
    if (slash != std::string::npos) s = s.substr(slash + 1);
    const size_t dot = s.find_last_of('.');
    if (dot != std::string::npos && dot > 0) s = s.substr(0, dot);
    const std::string whole = s;
    for (char& c : s)
        if (c == '_') c = ' ';
    trimSpaces(s);
    // a leading title id ("00040000000CCE00 ") and a numbered set's prefix ("0177 - ")
    bool dumpStyle = false;
    if (s.size() > 17 && isHex(s.substr(0, 16)) && s[16] == ' ') {
        s = s.substr(17);
        dumpStyle = true;
    }
    {
        size_t i = 0;
        while (i < s.size() && isdigit((unsigned char)s[i])) i++;
        if (i > 0 && i + 3 <= s.size() && s.compare(i, 3, " - ") == 0) s = s.substr(i + 3);
    }
    // the words; from a product code on everything is a tag
    std::vector<std::string> words;
    {
        size_t i = 0;
        while (i < s.size()) {
            while (i < s.size() && s[i] == ' ') i++;
            size_t j = i;
            while (j < s.size() && s[j] != ' ') j++;
            if (j > i) words.push_back(s.substr(i, j - i));
            i = j;
        }
    }
    for (size_t k = 0; k < words.size(); k++)
        if (isProductCode(words[k])) {
            words.resize(k);
            dumpStyle = true;
            break;
        }
    // then from the end: versions, dump marks and bracketed groups ("(USA)", "(En,Fr,Es)", "[!]")
    for (;;) {
        if (words.empty()) break;
        const std::string& t = words.back();
        if (isVersion(t) || isDumpMark(t, dumpStyle)) {
            words.pop_back();
            continue;
        }
        if (!t.empty() && (t.back() == ')' || t.back() == ']')) {
            // the group may hold spaces ("(En, Fr)"): the words back to its opening bracket
            const char open = t.back() == ')' ? '(' : '[';
            size_t k = words.size();
            while (k > 0 && words[k - 1].find(open) == std::string::npos) k--;
            if (k == 0 || (k == 1 && words[0][0] == open)) break;   // the whole name is a group: keep it
            words.resize(k - 1);
            continue;
        }
        break;
    }
    std::string out;
    for (const std::string& w : words) out += (out.empty() ? "" : " ") + w;
    trimSpaces(out);
    return out.empty() ? whole : out;
}

std::string smdhTitle(const uint8_t* smdh, size_t size, const std::string& languageCode, bool exact) {
    if (!smdh || size < 8 + 16 * 0x200 || memcmp(smdh, "SMDH", 4) != 0) return std::string();
    auto titleOf = [&](int slot) {
        const uint8_t* entry = smdh + 8 + slot * 0x200;
        const std::string longTitle = utf8Of(entry + 0x80, 0x100);
        const bool sentence = !longTitle.empty() &&
            (longTitle.back() == '.' || longTitle.find(". ") != std::string::npos);
        if (!longTitle.empty() && longTitle.size() <= 64 && !sentence) return longTitle;
        return utf8Of(entry, 0x80);
    };
    std::string t = titleOf(slotOf(languageCode));
    if (exact) return t;
    if (t.empty()) t = titleOf(1);
    for (int k = 0; t.empty() && k < 16; k++) t = titleOf(k);
    return t;
}

}  // namespace azahar_nano
