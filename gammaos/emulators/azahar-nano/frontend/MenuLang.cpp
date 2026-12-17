#define LOG_TAG "azahar-nano"

#include "MenuLang.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <vector>

#include <cutils/properties.h>
#include <log/log.h>

namespace azahar_nano
{
namespace MenuLang
{

namespace
{

// the shared words (melonds-nano's table), then azahar-nano's own
constexpr const char* kLangDirs[2] = {"/system/etc/melonds-nano/menu/lang", "/system/etc/azahar-nano/menu/lang"};

std::string GetProp(const char* name, const char* def = "")
{
    char v[PROPERTY_VALUE_MAX] = {};
    property_get(name, v, def);
    return v;
}

// the table: English -> translation, by the English text's hash
struct Entry
{
    uint64_t Hash;
    uint32_t Key, Value;        // offsets into Text
};

struct Table
{
    std::string Code = "en";
    bool Rtl = false, Turkish = false, LogMisses = false;
    std::vector<Entry> Entries;     // by Hash
    std::string Text;
};

Table& Tab()
{
    static Table t;
    return t;
}
std::once_flag LoadOnce;

uint64_t HashOf(const char* s)
{
    // FNV-1a, 64 bits
    uint64_t h = 14695981039346656037ull;
    for (; *s; s++)
        h = (h ^ (uint8_t)*s) * 1099511628211ull;
    return h;
}

std::string Lowered(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + 32);
    return s;
}

bool FileExists(const std::string& path)
{
    if (FILE* f = fopen(path.c_str(), "rb"))
    {
        fclose(f);
        return true;
    }
    return false;
}

// "ja-JP" -> "ja"; Chinese by its region or script; Hebrew's old code
std::string CodeOfLocale(const std::string& locale)
{
    std::string l = Lowered(locale);
    for (char& c : l)
        if (c == '_')
            c = '-';
    const size_t dash = l.find('-');
    const std::string lang = l.substr(0, dash);
    if (lang == "zh")
    {
        const std::string rest = dash == std::string::npos ? std::string() : l.substr(dash);
        const bool trad = rest.find("hant") != std::string::npos || rest.find("-tw") != std::string::npos ||
                          rest.find("-hk") != std::string::npos || rest.find("-mo") != std::string::npos;
        return trad ? "zh-tw" : "zh-cn";
    }
    if (lang == "iw")
        return "he";
    if (lang == "in")
        return "id";
    return lang.empty() ? "en" : lang;
}

// ---- the table's file: one JSON object of strings ----

struct JsonReader
{
    const char* P;
    const char* End;

    void Space()
    {
        while (P < End && (*P == ' ' || *P == '\t' || *P == '\n' || *P == '\r'))
            P++;
    }
    static void Put(std::string& out, uint32_t c)
    {
        if (c < 0x80)
            out += (char)c;
        else if (c < 0x800)
        {
            out += (char)(0xC0 | (c >> 6));
            out += (char)(0x80 | (c & 63));
        }
        else if (c < 0x10000)
        {
            out += (char)(0xE0 | (c >> 12));
            out += (char)(0x80 | ((c >> 6) & 63));
            out += (char)(0x80 | (c & 63));
        }
        else
        {
            out += (char)(0xF0 | (c >> 18));
            out += (char)(0x80 | ((c >> 12) & 63));
            out += (char)(0x80 | ((c >> 6) & 63));
            out += (char)(0x80 | (c & 63));
        }
    }
    bool Hex4(uint32_t& v)
    {
        if (End - P < 4)
            return false;
        v = 0;
        for (int i = 0; i < 4; i++, P++)
        {
            const char c = *P;
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool String(std::string& out)
    {
        Space();
        if (P >= End || *P != '"')
            return false;
        P++;
        while (P < End && *P != '"')
        {
            if (*P != '\\')
            {
                out += *P++;
                continue;
            }
            if (++P >= End)
                return false;
            const char e = *P++;
            switch (e)
            {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u':
                {
                    uint32_t c;
                    if (!Hex4(c))
                        return false;
                    // (a surrogate pair: the code point beyond the BMP)
                    if (c >= 0xD800 && c < 0xDC00 && End - P >= 6 && P[0] == '\\' && P[1] == 'u')
                    {
                        P += 2;
                        uint32_t lo;
                        if (!Hex4(lo))
                            return false;
                        c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    Put(out, c);
                    break;
                }
                default: out += e; break;     // \" \\ \/
            }
        }
        if (P >= End)
            return false;
        P++;
        return true;
    }
};

// the file's pairs added to `pairs` (a key given again later wins, MakeTable())
bool ReadPairs(const std::string& path, std::vector<std::pair<std::string, std::string>>& pairs)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    std::string b;
    char buf[16384];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        b.append(buf, n);
    fclose(f);
    JsonReader r {b.data(), b.data() + b.size()};
    r.Space();
    if (r.P >= r.End || *r.P != '{')
        return false;
    r.P++;
    for (;;)
    {
        r.Space();
        if (r.P < r.End && *r.P == '}')
            break;
        std::string k, v;
        if (!r.String(k))
            return false;
        r.Space();
        if (r.P >= r.End || *r.P != ':')
            return false;
        r.P++;
        if (!r.String(v))
            return false;
        // (a key starting with "//" is a note for translators; empty: not translated)
        if (!v.empty() && k.compare(0, 2, "//") != 0)
            pairs.emplace_back(std::move(k), std::move(v));
        r.Space();
        if (r.P < r.End && *r.P == ',')
        {
            r.P++;
            continue;
        }
        if (r.P < r.End && *r.P == '}')
            break;
        return false;
    }
    return true;
}

// the table from the pairs (a key given twice: its last text)
void MakeTable(const std::vector<std::pair<std::string, std::string>>& pairs, Table& t)
{
    t.Entries.clear();
    t.Text.clear();
    t.Entries.reserve(pairs.size());
    for (const auto& kv : pairs)
    {
        Entry e;
        e.Hash = HashOf(kv.first.c_str());
        e.Key = (uint32_t)t.Text.size();
        t.Text += kv.first;
        t.Text += '\0';
        e.Value = (uint32_t)t.Text.size();
        t.Text += kv.second;
        t.Text += '\0';
        t.Entries.push_back(e);
    }
    // (reversed, then a stable sort: of two entries of one key the later one,
    // azahar-nano's, comes first, and the lookup takes the first that matches)
    std::reverse(t.Entries.begin(), t.Entries.end());
    std::stable_sort(t.Entries.begin(), t.Entries.end(), [](const Entry& a, const Entry& b) { return a.Hash < b.Hash; });
}

void Load()
{
    const auto t0 = std::chrono::steady_clock::now();
    Table& t = Tab();
    std::string code;
    const std::string test = GetProp("sys.gammaos.azahar_nano.test_lang");
    if (!test.empty())
        code = CodeOfLocale(test);
    else
    {
        std::string loc = GetProp("persist.sys.locale");
        if (loc.empty())
            loc = GetProp("ro.product.locale", "en-US");
        code = CodeOfLocale(loc);
    }
    if (code != "en")
    {
        std::vector<std::pair<std::string, std::string>> pairs;
        int read = 0;
        std::vector<std::string> dirs(kLangDirs, kLangDirs + 2);
        // (tests: sys.gammaos.azahar_nano.menu_assets=<dir>, its lang/ read last, so it wins)
        const std::string test = GetProp("sys.gammaos.azahar_nano.menu_assets");
        if (!test.empty())
            dirs.push_back(test + "/lang");
        for (const std::string& dir : dirs)
        {
            const std::string path = dir + "/" + code + ".json";
            if (FileExists(path) && ReadPairs(path, pairs))
                read++;
        }
        if (!read)
        {
            ALOGI("menu: no menu text for the language %s: English", code.c_str());
            code = "en";
        }
        else
            MakeTable(pairs, t);
    }
    t.Code = code;
    t.LogMisses = GetProp("sys.gammaos.azahar_nano.lang_misses") == "1";
    t.Rtl = code == "ar" || code == "he" || code == "fa" || code == "ur";
    t.Turkish = code == "tr" || code == "az";
    ALOGI("menu: language %s%s, %zu texts, read in %.1f ms", code.c_str(), !test.empty() ? " (test_lang)" : "",
          t.Entries.size(), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

const Table& Ready()
{
    std::call_once(LoadOnce, Load);
    return Tab();
}

}

void Prefetch()
{
    Ready();
}

const char* T(const char* english)
{
    if (!english || !english[0])
        return english ? english : "";
    const Table& t = Ready();
    if (t.Entries.empty())
        return english;
    const uint64_t h = HashOf(english);
    auto it = std::lower_bound(t.Entries.begin(), t.Entries.end(), h, [](const Entry& e, uint64_t v) { return e.Hash < v; });
    for (; it != t.Entries.end() && it->Hash == h; ++it)
        if (strcmp(t.Text.c_str() + it->Key, english) == 0)
            return t.Text.c_str() + it->Value;
    if (t.LogMisses)
    {
        // (sys.gammaos.azahar_nano.lang_misses=1: each text the table lacks once, for the
        // translations' upkeep; names of games, cheats and paths show up here too)
        static std::mutex mu;
        static std::vector<uint64_t> told;
        std::lock_guard<std::mutex> lk(mu);
        if (std::find(told.begin(), told.end(), h) == told.end())
        {
            told.push_back(h);
            ALOGI("menu: no %s text for \"%s\"", t.Code.c_str(), english);
        }
    }
    return english;
}

static std::string FormatV(const char* fmt, va_list ap)
{
    char small[256];
    va_list ap2;
    va_copy(ap2, ap);
    const int n = vsnprintf(small, sizeof(small), fmt, ap);
    if (n < 0)
    {
        va_end(ap2);
        return std::string();
    }
    if ((size_t)n < sizeof(small))
    {
        va_end(ap2);
        return std::string(small, (size_t)n);
    }
    std::string out((size_t)n + 1, '\0');
    vsnprintf(&out[0], out.size(), fmt, ap2);
    va_end(ap2);
    out.resize((size_t)n);
    return out;
}

std::string F(const char* englishFormat, ...)
{
    va_list ap;
    va_start(ap, englishFormat);
    // (-Wformat-nonliteral: the translation keeps the English conversions, the
    // table's maker checks every one)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
    std::string s = FormatV(T(englishFormat), ap);
#pragma clang diagnostic pop
    va_end(ap);
    return s;
}

std::string Count(int n, const char* oneFormat, const char* manyFormat)
{
    const char* fmt = T(n == 1 ? oneFormat : manyFormat);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
    char b[256];
    snprintf(b, sizeof(b), fmt, n);
#pragma clang diagnostic pop
    return b;
}

std::string Date(const char* englishFormat, int64_t when)
{
    static const char* const kMonths[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const time_t tt = (time_t)when;
    struct tm tmv;
    localtime_r(&tt, &tmv);
    // %b by the table (the month's short name), the rest by strftime
    std::string fmt;
    for (const char* p = T(englishFormat); *p; p++)
    {
        if (p[0] == '%' && p[1] == 'b')
        {
            // (May's short name has a key of its own: "May" is the whole month's, the DS birthday's)
            const int mon = std::clamp(tmv.tm_mon, 0, 11);
            const char* m = mon == 4 ? T("May (short)") : T(kMonths[mon]);
            if (mon == 4 && strcmp(m, "May (short)") == 0)
                m = "May";
            for (; *m; m++)
            {
                fmt += *m;
                if (*m == '%')
                    fmt += '%';
            }
            p++;
            continue;
        }
        fmt += *p;
        if (p[0] == '%' && p[1])
            fmt += *++p;
    }
    char b[128];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
    const size_t n = strftime(b, sizeof(b), fmt.c_str(), &tmv);
#pragma clang diagnostic pop
    return std::string(b, n);
}

const std::string& Code()
{
    return Ready().Code;
}

bool Rtl()
{
    return Ready().Rtl;
}

bool TurkishCaps()
{
    return Ready().Turkish;
}

// ---- right to left text ----

namespace
{

uint32_t Next(const char*& s)
{
    const uint8_t* p = (const uint8_t*)s;
    const uint32_t c = p[0];
    if (c >= 0xC0 && c < 0xE0 && (p[1] & 0xC0) == 0x80)
    {
        s += 2;
        return ((c & 31) << 6) | (p[1] & 63);
    }
    if (c >= 0xE0 && c < 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80)
    {
        s += 3;
        return ((c & 15) << 12) | ((p[1] & 63) << 6) | (p[2] & 63);
    }
    if (c >= 0xF0 && c < 0xF8 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80)
    {
        s += 4;
        return ((c & 7) << 18) | ((p[1] & 63) << 12) | ((p[2] & 63) << 6) | (p[3] & 63);
    }
    s += 1;
    return c;
}

bool IsRtlLetter(uint32_t c)
{
    return (c >= 0x05D0 && c <= 0x05F4) ||     // Hebrew letters
           (c >= 0x0600 && c <= 0x06FF && !(c >= 0x0660 && c <= 0x0669) && !(c >= 0x06F0 && c <= 0x06F9)) ||
           (c >= 0x0750 && c <= 0x077F) || (c >= 0x08A0 && c <= 0x08FF) ||
           (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFC);
}

// vowel marks and the like: left out of menu text
bool IsMark(uint32_t c)
{
    return (c >= 0x0591 && c <= 0x05C7) || (c >= 0x0610 && c <= 0x061A) || (c >= 0x064B && c <= 0x065F) || c == 0x0670 ||
           (c >= 0x06D6 && c <= 0x06ED);
}

// Arabic letters: the first of their forms in Presentation Forms-B (isolated,
// final, initial, medial; letters that join only to the letter before have the
// first two), and whether they join the letter after them
struct ArabicLetter
{
    uint16_t Form;      // 0: not shaped
    bool Dual;          // joins both ways (else only to the right)
};

ArabicLetter LetterOf(uint32_t c)
{
    // 0x0621 .. 0x064A
    static const ArabicLetter kTable[] = {
        {0xFE80, false},    // 0621 hamza (does not join at all: handled below)
        {0xFE81, false}, {0xFE83, false}, {0xFE85, false}, {0xFE87, false},    // alef madda, alef hamza, waw hamza, alef hamza below
        {0xFE89, true},     // yeh hamza
        {0xFE8D, false},    // alef
        {0xFE8F, true},     // beh
        {0xFE93, false},    // teh marbuta
        {0xFE95, true}, {0xFE99, true}, {0xFE9D, true}, {0xFEA1, true}, {0xFEA5, true},   // teh theh jeem hah khah
        {0xFEA9, false}, {0xFEAB, false}, {0xFEAD, false}, {0xFEAF, false},                // dal thal reh zain
        {0xFEB1, true}, {0xFEB5, true}, {0xFEB9, true}, {0xFEBD, true},                     // seen sheen sad dad
        {0xFEC1, true}, {0xFEC5, true}, {0xFEC9, true}, {0xFECD, true},                     // tah zah ain ghain
        {0, false}, {0, false}, {0, false}, {0, false}, {0, false},                         // 063B..063F
        {0, true},          // 0640 tatweel: joins both ways, no forms
        {0xFED1, true}, {0xFED5, true}, {0xFED9, true}, {0xFEDD, true},                     // feh qaf kaf lam
        {0xFEE1, true}, {0xFEE5, true}, {0xFEE9, true},                                     // meem noon heh
        {0xFEED, false},    // waw
        {0xFEEF, false},    // alef maksura
        {0xFEF1, true},     // yeh
    };
    if (c >= 0x0621 && c <= 0x064A)
        return kTable[c - 0x0621];
    return {0, false};
}

bool Joins(uint32_t c)
{
    return c != 0x0621 && (LetterOf(c).Form != 0 || c == 0x0640);
}

// the letters joined: each in the form its neighbours give it (marks were left out)
void ShapeArabic(std::vector<uint32_t>& t)
{
    std::vector<uint32_t> out;
    out.reserve(t.size());
    const size_t n = t.size();
    for (size_t i = 0; i < n; i++)
    {
        const uint32_t c = t[i];
        if (!Joins(c) || c == 0x0640)
        {
            out.push_back(c);
            continue;
        }
        const ArabicLetter me = LetterOf(c);
        // the letter before joins to this one when it joins both ways
        const bool fromPrev = i > 0 && Joins(t[i - 1]) && LetterOf(t[i - 1]).Dual;
        const uint32_t next = i + 1 < n ? t[i + 1] : 0;
        // lam then an alef: one ligature
        if (c == 0x0644 && (next == 0x0622 || next == 0x0623 || next == 0x0625 || next == 0x0627))
        {
            const uint32_t base = next == 0x0622 ? 0xFEF5 : next == 0x0623 ? 0xFEF7 : next == 0x0625 ? 0xFEF9 : 0xFEFB;
            out.push_back(base + (fromPrev ? 1 : 0));
            i++;
            continue;
        }
        const bool toNext = me.Dual && Joins(next);
        int form;   // 0 isolated, 1 final, 2 initial, 3 medial
        if (fromPrev && toNext)
            form = 3;
        else if (fromPrev)
            form = 1;
        else if (toNext)
            form = 2;
        else
            form = 0;
        if (!me.Dual && form >= 2)
            form -= 2;
        out.push_back((uint32_t)me.Form + (uint32_t)form);
    }
    t.swap(out);
}

uint32_t Mirrored(uint32_t c)
{
    switch (c)
    {
        case '(': return ')';
        case ')': return '(';
        case '[': return ']';
        case ']': return '[';
        case '{': return '}';
        case '}': return '{';
        case '<': return '>';
        case '>': return '<';
        case 0xAB: return 0xBB;
        case 0xBB: return 0xAB;
        default: return c;
    }
}

// what direction a code point has: 1 right to left, 0 left to right (letters
// of other scripts, figures), -1 none of its own (spaces, punctuation)
int DirOf(uint32_t c)
{
    if (IsRtlLetter(c))
        return 1;
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7) ||
        (c >= 0x370 && c <= 0x58F) || (c >= 0x0660 && c <= 0x0669) || (c >= 0x06F0 && c <= 0x06F9) || (c >= 0x1100 && c < 0x2000) ||
        (c >= 0x2E80 && c < 0xFB1D) || c >= 0x10000)
        return 0;
    return -1;
}

void PutUtf8(std::string& out, uint32_t c)
{
    JsonReader::Put(out, c);
}

}

bool HasRtl(const char* utf8)
{
    if (!utf8)
        return false;
    // (a quick look at the lead bytes first: U+0590..U+07FF, U+08xx, U+FBxx..U+FExx)
    bool maybe = false;
    for (const uint8_t* p = (const uint8_t*)utf8; *p && !maybe; p++)
        maybe = (*p >= 0xD6 && *p <= 0xDF) || (*p == 0xE0 && (p[1] == 0xA2 || p[1] == 0xA3)) ||
                (*p == 0xEF && p[1] >= 0xAC && p[1] <= 0xBB);
    if (!maybe)
        return false;
    for (const char* s = utf8; *s;)
        if (IsRtlLetter(Next(s)))
            return true;
    return false;
}

bool Visual(const char* utf8, std::string& out)
{
    if (!HasRtl(utf8))
        return false;
    std::vector<uint32_t> t;
    for (const char* s = utf8; *s;)
    {
        const uint32_t c = Next(s);
        if (!IsMark(c))
            t.push_back(c);
    }
    ShapeArabic(t);
    const size_t n = t.size();
    // each code point's direction; the figures' own punctuation (a decimal
    // point or a separator between two figures, a percent after one) goes with them
    std::vector<int> d(n);
    for (size_t i = 0; i < n; i++)
        d[i] = DirOf(t[i]);
    auto digit = [&](size_t i) { return i < n && ((t[i] >= '0' && t[i] <= '9') || (t[i] >= 0x660 && t[i] <= 0x669)); };
    for (size_t i = 0; i < n; i++)
        if (d[i] < 0)
        {
            const bool after = i > 0 && digit(i - 1);
            if ((t[i] == '%' && after) ||
                ((t[i] == '.' || t[i] == ',' || t[i] == ':' || t[i] == '/') && after && digit(i + 1)))
                d[i] = 0;
        }
    // a paragraph in a right to left language, or one whose first letter is right to left, runs right to left
    int para = Rtl() ? 1 : 0;
    if (!para)
        for (size_t i = 0; i < n; i++)
            if (d[i] >= 0)
            {
                para = d[i];
                break;
            }
    // the spaces and the punctuation take the direction of the letters on both
    // sides when it is the same, else the paragraph's
    for (size_t i = 0; i < n;)
    {
        if (d[i] >= 0)
        {
            i++;
            continue;
        }
        size_t e = i;
        while (e < n && d[e] < 0)
            e++;
        const int before = i > 0 ? d[i - 1] : para;
        const int after = e < n ? d[e] : para;
        const int dir = before == after ? before : para;
        for (size_t k = i; k < e; k++)
            d[k] = dir;
        i = e;
    }
    // the order the eye reads: in a right to left paragraph the whole text is
    // reversed, then each left to right run back into its own order
    std::vector<uint32_t> v(n);
    std::vector<int> vd(n);
    if (para == 1)
    {
        for (size_t i = 0; i < n; i++)
        {
            v[i] = t[n - 1 - i];
            vd[i] = d[n - 1 - i];
        }
        for (size_t i = 0; i < n;)
        {
            if (vd[i] != 0)
            {
                i++;
                continue;
            }
            size_t e = i;
            while (e < n && vd[e] == 0)
                e++;
            std::reverse(v.begin() + (long)i, v.begin() + (long)e);
            i = e;
        }
    }
    else
    {
        v = t;
        vd = d;
        for (size_t i = 0; i < n;)
        {
            if (vd[i] != 1)
            {
                i++;
                continue;
            }
            size_t e = i;
            while (e < n && vd[e] == 1)
                e++;
            std::reverse(v.begin() + (long)i, v.begin() + (long)e);
            i = e;
        }
    }
    out.clear();
    out.reserve(n * 3);
    for (size_t i = 0; i < n; i++)
        PutUtf8(out, vd[i] == 1 ? Mirrored(v[i]) : v[i]);
    return true;
}

}
}
