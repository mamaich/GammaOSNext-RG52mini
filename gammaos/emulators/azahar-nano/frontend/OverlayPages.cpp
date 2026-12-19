// The in-game menu's pages (Overlay.h): every row, what it shows and what it writes.
//
// The pages are arranged as melonds-nano arranges its equivalent ones: the top page (Resume,
// the save states, the pages, the per-game override, Restart game, Exit game), Display, Sound,
// Controls, Performance, System, then Advanced (the core's other options, this menu's own) and
// Cheats. Every row is built from the values the game runs with when the menu opens and again
// after each change (refreshPages), so rows that depend on each other never show stale values.
// Labels are English (the tests' row:<label> and the log name rows by them) and drawn in the
// system's language; the help of each row is put in it here (MenuLang::T / F).
#define LOG_TAG "azahar-nano"

#include "Overlay.h"
#include "OverlayInternal.h"

#include <cutils/properties.h>
#include <time.h>
#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdint>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <log/log.h>

#include "AzaharNanoApi.h"
#include "AzaharSettings.h"
#include "Brightness.h"
#include "GpuDriverPkg.h"
#include "MenuKeys.h"
#include "MenuLang.h"
#include "PadMap.h"

namespace azahar_nano {

using MenuLang::F;
using MenuLang::T;
using namespace ovl;

namespace ovl {

std::string lowerCase(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

std::string trimmed(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

// A setting's text as a number ("2", "2.50", " 0.85 "): the whole text must be one finite
// number. *out is only written on success.
bool parseNumber(const std::string& s, double* out) {
    const std::string t = trimmed(s);
    if (t.empty()) return false;
    char* end = nullptr;
    const double v = strtod(t.c_str(), &end);
    if (end != t.c_str() + t.size() || !std::isfinite(v)) return false;
    *out = v;
    return true;
}

bool sameNumber(double a, double b) {
    return std::fabs(a - b) <= 1e-9 * std::max(1.0, std::fabs(a));
}

// The text a number setting is stored as: whole numbers without a point ("2", "2590"), others
// with at most `decimals` digits after it and no trailing zeros ("1.5", "2.25"). The only writer
// of numeric text, so stored values stay canonical.
std::string numberText(double v, int decimals) {
    char buf[64];
    if (decimals <= 0) {
        const long long n = v >= 9.2e18 ? LLONG_MAX : v <= -9.2e18 ? LLONG_MIN : std::llround(v);
        snprintf(buf, sizeof(buf), "%lld", n);
        return buf;
    }
    snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    std::string s = buf;
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    if (s == "-0") s = "0";
    return s;
}

// The next value Left (dir -1) or Right (+1) gives a number row: back into the range first, then
// the next ladder value past the current one (the current one may be off the ladder), never
// wrapping.
double nextNumber(const NumberSpec& n, int dir) {
    const double v = n.value;
    if (v < n.min || v > n.max) return std::clamp(v, n.min, n.max);
    if (n.ladder.empty()) return std::clamp(v + dir * n.step, n.min, n.max);
    if (dir > 0) {
        for (double s : n.ladder)
            if (s > v && !sameNumber(s, v)) return std::clamp(s, n.min, n.max);
    } else {
        for (auto it = n.ladder.rbegin(); it != n.ladder.rend(); ++it)
            if (*it < v && !sameNumber(*it, v)) return std::clamp(*it, n.min, n.max);
    }
    return v;
}

std::string numberValue(const NumberSpec& n) {
    const auto show = [&n](double v) { return n.label ? n.label(v) : numberText(v, n.decimals); };
    std::string s = show(n.value);
    if (n.outOfRange) {
        s = n.runsAs ? F("%s (out of range, runs as %s)", s.c_str(), show(n.runsAs(n.value)).c_str())
                     : F("%s (out of range)", s.c_str());
    }
    return s;
}

int64_t monoNs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

} // namespace ovl

namespace {

// What the core runs for a u16 setting's stored number: the config reader parses a whole number,
// casts it to u16 (65536 wraps to 0) and the setting clamps it into its range.
std::function<double(double)> u16Runs(double lo, double hi) {
    return [lo, hi](double v) {
        const long long n = v >= 9.2e18 ? LLONG_MAX : v <= -9.2e18 ? LLONG_MIN : (long long)v;
        return std::clamp((double)(uint16_t)n, lo, hi);
    };
}

// A config value the way the core's integer reader takes it (strtol with any base prefix, def
// for text that is no number), as main.cpp's coreInteger.
long coreInteger(const std::string& v, long def) {
    char* end = nullptr;
    const long n = strtol(v.c_str(), &end, 0);
    return end != v.c_str() ? n : def;
}

// A boolean the way the core reads one: true/yes/on/1 and false/no/off/0, any case.
bool parseBool(const std::string& s, bool* out) {
    const std::string t = lowerCase(trimmed(s));
    if (t == "true" || t == "yes" || t == "on" || t == "1") { *out = true; return true; }
    if (t == "false" || t == "no" || t == "off" || t == "0") { *out = false; return true; }
    return false;
}

// Unix seconds as UTC wall time to the minute ("2030-06-15 12:00").
std::string utcText(double v) {
    const time_t t = (time_t)std::clamp(v, -1e12, 1e12);
    struct tm tmv {};
    if (!gmtime_r(&t, &tmv)) return numberText(v, 0);
    char buf[48];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d", tmv.tm_year + 1900, tmv.tm_mon + 1,
             tmv.tm_mday, tmv.tm_hour, tmv.tm_min);
    return buf;
}

// The Simulated Clock's number row (System/init_time, Unix seconds) as a date template. The 3DS
// clock in FixedTime mode is the stored seconds with no time zone (shared_page.cpp), so the
// template is UTC wall time. The core's own default, 1999-12-31 23:01:17, is the lowest value:
// it shows and commits unchanged, and an earlier date typed in 1999 is raised to it. Left/Right
// step a day.
NumberSpec clockSpec() {
    NumberSpec clock;
    clock.min = 946681277;          // the core's default, the earliest it uses
    clock.max = 4102444799;         // 2099-12-31 23:59:59
    clock.step = 86400;
    clock.fallback = 946681277;
    clock.mask = "0000-00-00 00:00";
    clock.range = T("UTC, 1999-12-31 to 2099-12-31");
    clock.label = utcText;
    clock.toText = utcText;
    clock.fromText = [](const std::string& t, double* out, std::string* err) {
        int y = 0, mo = 0, d = 0, h = 0, mi = 0;
        if (sscanf(t.c_str(), "%4d-%2d-%2d %2d:%2d", &y, &mo, &d, &h, &mi) != 5) {
            *err = T("Not a date");
            return false;
        }
        static const int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
        if (y < 1999 || y > 2099) {
            *err = T("The 3DS clock runs from 1999 to 2099");
            return false;
        }
        if (mo < 1 || mo > 12) {
            *err = F("No month %d", mo);
            return false;
        }
        const int dim = kDays[mo - 1] + (mo == 2 && leap ? 1 : 0);
        if (d < 1 || d > dim) {
            *err = F("No day %d in that month", d);
            return false;
        }
        if (h > 23 || mi > 59) {
            *err = T("Not a time of day");
            return false;
        }
        struct tm tmv {};
        tmv.tm_year = y - 1900;
        tmv.tm_mon = mo - 1;
        tmv.tm_mday = d;
        tmv.tm_hour = h;
        tmv.tm_min = mi;
        *out = (double)timegm(&tmv);
        return true;
    };
    return clock;
}

// A Resolution choice: the factor and the top screen's size at it ("2x (800x480)").
std::string scaleLabel(double f) {
    if (f == 1.0) return F("Native 1x (%dx%d)", 400, 240);
    char buf[64];
    snprintf(buf, sizeof(buf), "%gx (%ldx%ld)", f, std::lround(400.0 * f), std::lround(240.0 * f));
    return buf;
}

} // namespace

// The choice a setting's value selects. The stored value (the default when config.ini and the
// override leave it empty) is matched exactly, then as a boolean or a number, so "2", "2.0" and
// "2.50" find their choice and "1" finds On. A stored value no choice holds is shown as it is,
// as an extra choice in its sorted place (last in an unsorted list), and is kept until another
// one is picked; with allowCustom false the default's choice is shown instead. An empty value
// whose default is unknown shows the first choice, as before.
int Overlay::selectChoice(std::vector<Choice>& choices, const std::string& stored,
                          const std::string& def, const OtherLabel& otherLabel, bool allowCustom) {
    bool boolChoices = !choices.empty();
    for (const Choice& c : choices) boolChoices &= c.value == "true" || c.value == "false";
    const auto find = [&](const std::string& cur) {
        for (size_t i = 0; i < choices.size(); i++)
            if (choices[i].value == cur) return (int)i;
        bool b = false;
        if (boolChoices && parseBool(cur, &b)) {
            for (size_t i = 0; i < choices.size(); i++)
                if (choices[i].value == (b ? "true" : "false")) return (int)i;
        }
        double want = 0;
        if (parseNumber(cur, &want)) {
            for (size_t i = 0; i < choices.size(); i++) {
                double v = 0;
                if (parseNumber(choices[i].value, &v) && sameNumber(v, want)) return (int)i;
            }
        }
        return -1;
    };
    if (!stored.empty()) {
        const int i = find(stored);
        if (i >= 0) return i;
        if (allowCustom) {
            Choice extra{otherLabel ? otherLabel(stored) : F("Custom: %s", stored.c_str()), stored};
            size_t at = choices.size();
            double want = 0;
            bool ascending = parseNumber(stored, &want);
            double prev = -HUGE_VAL;
            for (const Choice& c : choices) {
                double v = 0;
                if (!ascending) break;
                ascending = parseNumber(c.value, &v) && v >= prev;
                prev = v;
            }
            if (ascending) {
                at = 0;
                double v = 0;
                while (at < choices.size() && parseNumber(choices[at].value, &v) && v < want) at++;
            }
            choices.insert(choices.begin() + at, extra);
            return (int)at;
        }
    }
    if (!def.empty()) {
        const int i = find(def);
        if (i >= 0) return i;
    }
    return 0;
}

// When a change reaches the game, said in a message; a change that waits for the game to restart
// also adds the "Restart game to apply" rows.
void Overlay::applyNote(Apply a) {
    if (a == Apply::Restart) {
        if (mA.restartGame) {
            mRestartPending = true;
            toast("Applies when the game restarts");
        } else {
            toast("Applies at the next launch");
        }
    } else if (a == Apply::Launch) {
        toast("Applies at the next launch");
    }
}

// The DRM panels were sized for the internal resolution and the panel layout at launch
// (main.cpp, native output): the picture changes at once, the panel buffers at the next launch.
void Overlay::panelSizeNote(Row& r) {
    auto inner = r.change;
    r.change = [this, inner](int i) {
        if (inner) inner(i);
        if (mA.nativeOutput && mA.nativeOutput()) toast("Applies now; the panels take the new size at the next launch");
    };
}

// A row that decides which screens are drawn at 1x next to a sharper one (Resolution,
// Resolution Applies To): the screen shaders follow at once, after the write.
void Overlay::screenShadersFollow(Row& r) {
    auto inner = r.change;
    r.change = [this, inner](int i) {
        if (inner) inner(i);
        if (mA.applyScreenShaders) mA.applyScreenShaders();
    };
}

// A config.ini backed choice row: the value the game runs with (override, config.ini, else the
// core's default) selects the choice (selectChoice).
Overlay::Row Overlay::configChoice(const char* label, const char* section, const char* key,
                                   std::vector<Choice> choices, const std::string& hint, Apply apply,
                                   OtherLabel otherLabel, bool allowCustom, const char* fallbackDef) {
    Row r;
    r.label = label;
    r.kind = ROW_CHOICE;
    r.choices = std::move(choices);
    const std::string stored = mA.getConfig ? mA.getConfig(section, key) : "";
    std::string def = mA.getConfigDefault ? mA.getConfigDefault(section, key) : "";
    if (def.empty() && fallbackDef) def = fallbackDef;
    r.sel = selectChoice(r.choices, stored, def, otherLabel, allowCustom);
    r.hint = hint;
    const std::string sec = section, k = key;
    mConfigKeys.emplace_back(sec, k);
    mKeyApply[sec + "/" + k].apply = apply;
    r.change = [this, sec, k, apply, chs = r.choices](int i) {
        if (i < 0 || i >= (int)chs.size()) return;
        if (mA.setConfig) mA.setConfig(sec.c_str(), k.c_str(), chs[i].value.c_str());
        if (mA.reloadSettings) mA.reloadSettings();
        applyNote(apply);
        mRefreshPages = true;
    };
    return r;
}

Overlay::Row Overlay::configToggle(const char* label, const char* section, const char* key,
                                   const std::string& hint, Apply apply, const char* fallbackDef) {
    return configChoice(label, section, key, {{"Off", "false"}, {"On", "true"}}, hint, apply,
                        nullptr, true, fallbackDef);
}

Overlay::Row Overlay::propChoice(const char* label, const char* prop, const char* def,
                                 std::vector<Choice> choices, const std::string& hint,
                                 std::function<void(const std::string&)> onChange, Apply apply) {
    Row r;
    r.label = label;
    r.kind = ROW_CHOICE;
    r.choices = std::move(choices);
    const std::string stored = mA.getProp ? mA.getProp(prop, def) : std::string(def ? def : "");
    r.sel = selectChoice(r.choices, stored, "", nullptr);
    r.hint = hint;
    const std::string p = prop;
    if (p.rfind(settings::kPrefix, 0) == 0) {
        const std::string shortKey = p.substr(strlen(settings::kPrefix));
        mPropKeys.push_back(shortKey);
        mKeyApply[shortKey] = KeyApply{apply, onChange, def ? def : ""};
    }
    r.change = [this, p, onChange, apply, chs = r.choices](int i) {
        if (i < 0 || i >= (int)chs.size()) return;
        if (mA.setProp) mA.setProp(p.c_str(), chs[i].value.c_str());
        if (onChange) onChange(chs[i].value);
        applyNote(apply);
        mRefreshPages = true;
    };
    return r;
}

// A config.ini backed number row (ROW_NUMBER). The value the game runs with is shown, the
// core's default (else spec.fallback) for an empty key; a stored value outside min..max is shown
// as it is with "(out of range)" and the first step brings it back. A write is clamped into
// min..max first: a u16 above 65535 would wrap in the core's cast before its own clamp.
Overlay::Row Overlay::configNumber(const char* label, const char* section, const char* key,
                                   NumberSpec spec, const std::string& hint, Apply apply) {
    Row r;
    r.label = label;
    r.kind = ROW_NUMBER;
    const std::string stored = mA.getConfig ? mA.getConfig(section, key) : "";
    const std::string def = mA.getConfigDefault ? mA.getConfigDefault(section, key) : "";
    double v = spec.fallback;
    if (!parseNumber(stored, &v) && !parseNumber(def, &v)) v = spec.fallback;
    spec.value = v;
    spec.outOfRange = v < spec.min || v > spec.max;
    if (!spec.label) {
        spec.label = [decimals = spec.decimals](double x) { return numberText(x, decimals); };
    }
    if (!spec.toText) {
        spec.toText = [width = (int)spec.mask.size(), decimals = spec.decimals](double x) {
            char buf[64];
            snprintf(buf, sizeof(buf), "%0*.*f", width, decimals, x);
            return std::string(buf);
        };
    }
    if (!spec.fromText) {
        spec.fromText = [](const std::string& t, double* out, std::string* err) {
            if (parseNumber(t, out)) return true;
            *err = T("Not a number");
            return false;
        };
    }
    r.num = std::move(spec);
    r.hint = hint;
    const std::string sec = section, k = key;
    mConfigKeys.emplace_back(sec, k);
    mKeyApply[sec + "/" + k].apply = apply;
    r.setNumber = [this, sec, k, apply, lo = r.num.min, hi = r.num.max,
                   decimals = r.num.decimals](double nv) {
        const std::string text = numberText(std::clamp(nv, lo, hi), decimals);
        if (mA.setConfig) mA.setConfig(sec.c_str(), k.c_str(), text.c_str());
        if (mA.reloadSettings) mA.reloadSettings();
        applyNote(apply);
        mRefreshPages = true;
    };
    return r;
}

// The Button Mapping page: a row for each 3DS button saying the control that presses it, the
// Hotkeys page the same for each shortcut of the frontend (the menu, fast forward, the states,
// the screen layout) with how fast forward runs. A waits for the next control pressed and binds
// it (what that control did before takes this button's old control), X takes the binding away,
// the last row of Button Mapping puts every button and shortcut back on its default. The table
// is PadMap's, stored like any other setting of the frontend: in the per-game override while one
// is active.
void Overlay::buildMappingPage() {
    Page& pg = mPages[kPageMapping];
    pg.title = "Button Mapping";
    Page& hk = mPages[kPageHotkeys];
    hk.title = "Hotkeys";
    const padmap::Table t = padmap::load();
    for (int fn = 0; fn < padmap::kFuncCount; fn++) {
        mPropKeys.push_back(padmap::funcKey(fn));
        const int phys = padmap::boundPhys(t, fn);
        Row r;
        r.label = padmap::funcLabel(fn);
        r.kind = ROW_ACTION;
        r.text = padmap::physLabel(phys);
        r.rawText = false;
        r.dim = phys == padmap::kNoPhys;
        r.valueShare = 0.6f;
        r.hint = fn == padmap::kFnMenu
            ? T("A: press the button that opens the menu (held, it exits the game). The menu always keeps a button")
            : fn == padmap::kFnFastForward
                ? T("A: press the button for fast forward (Fast Forward Mode: toggled or held). X: no button")
            : fn == padmap::kFnSaveState
                ? T("A: press the button that saves the game to the slot the Save state row shows. X: no button")
            : fn == padmap::kFnLoadState
                ? T("A: press the button that loads the slot the Load state row shows. X: no button")
            : fn == padmap::kFnLayout
                ? T("A: press the button that steps the top panel through its layouts (the Top Panel row of Display). X: no button")
                : T("A: press the button of the console for this 3DS button. X: no button");
        r.activate = [this, fn] { beginCapture(fn); };
        r.clear = [this, fn] {
            if (!padmap::clear(fn)) {
                toast("The menu always keeps a button");
                return;
            }
            if (mA.padMapChanged) mA.padMapChanged();
            toast("Not bound");
            mRefreshPages = true;
        };
        (fn >= padmap::kFnMenu ? hk : pg).rows.push_back(std::move(r));
        // fast forward's own rows follow its binding on the Hotkeys page
        if (fn != padmap::kFnFastForward) continue;
        hk.rows.push_back(propChoice("Fast Forward Mode", "persist.gammaos.azahar_nano.ff_mode", "toggle",
            {{"Toggle", "toggle"}, {"Hold", "hold"}},
            T("Toggle: a press turns fast forward on, the next one off. Hold: it runs while the button is held"),
            [this](const std::string&) { if (mA.padMapChanged) mA.padMapChanged(); }));
        // 110% to 500% of full speed, or as fast as the device goes (stored 0, the default)
        std::vector<Choice> speeds{{"Uncapped", "0"}};
        for (int pct = 110; pct <= 300; pct += 10) speeds.push_back({std::to_string(pct) + "%", std::to_string(pct)});
        for (int pct : {350, 400, 450, 500}) speeds.push_back({std::to_string(pct) + "%", std::to_string(pct)});
        Row sp = propChoice("Fast Forward Speed", "persist.gammaos.azahar_nano.ff_speed", "0", speeds,
            T("How fast fast forward runs, as a share of full speed; Uncapped runs as fast as the console can"),
            [this](const std::string&) { if (mA.fastForwardSpeedChanged) mA.fastForwardSpeedChanged(); });
        hk.rows.push_back(std::move(sp));
        hk.rows.push_back(propChoice("Mute in Fast Forward", "persist.gammaos.azahar_nano.ff_mute", "0",
            {{"Off", "0"}, {"On", "1"}},
            T("On: no sound while fast forward runs; it comes back when fast forward ends"),
            [this](const std::string&) { if (mA.fastForwardMuteChanged) mA.fastForwardMuteChanged(); }));
    }
    pg.rows.push_back(pageRow("Hotkeys", kPageHotkeys,
        T("The buttons of the menu, fast forward, the save state and load state shortcuts and the screen layout; how fast forward runs")));
    Row r;
    r.label = "Reset to Defaults";
    r.hint = T("Every button and hotkey back on its default control, by the Button Layout");
    r.activate = [this] {
        padmap::resetAll();
        if (mA.padMapChanged) mA.padMapChanged();
        toast("Button mapping reset");
        mRefreshPages = true;
    };
    pg.rows.push_back(std::move(r));
}

// Every settings page again from the current values, in place: the stack, the views and the
// cheat pages stay. The cheat pages are not rebuilt per change: the core copies its whole cheat
// list for every entry read.
void Overlay::refreshPages() {
    for (int p : mStack)
        if (p == kPageConfirm || p == kPageKeyboard) return;   // built only by their openers
    Page cheats = std::move(mPages[kPageCheats]);
    Page cheatRemove = std::move(mPages[kPageCheatRemove]);
    buildPages(/*withCheats=*/false);
    mPages[kPageCheats] = std::move(cheats);
    mPages[kPageCheatRemove] = std::move(cheatRemove);
    for (size_t i = 0; i < mPages.size(); i++) {
        View& v = mViews[i];
        v.focus = std::clamp(v.focus, 0, std::max(0, (int)mPages[i].rows.size() - 1));
        keepInView((int)i);
    }
}

// what the Save state / Load state rows say of a slot
std::string Overlay::slotText(int s) const {
    std::string t = F("Slot %d", s);
    if (s >= 1 && s <= kSlots && !mSlotInfo[s].used) t = F("%s (empty)", t.c_str());
    return t;
}

Overlay::Row Overlay::pageRow(const char* label, int page, const std::string& hint, MenuIcon icon) {
    Row r;
    r.label = label;
    r.kind = ROW_PAGE;
    r.page = page;
    r.hint = hint;
    r.icon = icon;
    return r;
}

// A change that waits for the game to restart: the row that restarts it, at the end of the page
// (melonds-nano's "Restart game to apply").
void Overlay::restartRows(Page& pg) {
    if (!mRestartPending || !mA.restartGame) return;
    Row r;
    r.label = "Restart game to apply";
    r.icon = &pg == &mPages[kPageTop] ? MenuIcon::Reset : MenuIcon::Count;
    r.hint = T("Start the game again from its title screen with the settings changed here");
    r.activate = [this] { requestClose(CloseRestart); };
    pg.rows.push_back(r);
}

void Overlay::buildPages(bool withCheats) {
    mPages.clear();
    mPages.resize(kPageCount);
    if (mViews.size() != (size_t)kPageCount) mViews.assign(kPageCount, View());
    mPropKeys.clear();
    mConfigKeys.clear();
    mKeyApply.clear();
    mCaps = mA.capabilities ? mA.capabilities() : 0;
    mPropKeys.push_back("gpu_driver");   // its row is built by hand below
    // (the cheats first: the top page counts the ones on)
    if (withCheats) readCheats();

    // ---- the top page (melonds-nano's: Resume, the states, the pages, the override, restart, exit) ----
    {
        Page& pg = mPages[kPageTop];
        pg.title = mGameName.empty() ? std::string("Azahar") : mGameName;
        pg.rawTitle = true;
        Row r;
        r.label = "Resume";
        r.icon = MenuIcon::Play;
        r.hint = T("Back to the game");
        r.activate = [this] { requestClose(CloseResume); };
        pg.rows.push_back(r);

        // the slot the two rows point at: Left/Right change it, A saves or loads
        r = Row();
        r.label = "Save state";
        r.icon = MenuIcon::Save;
        r.slotRow = true;
        r.text = slotText(mSlot);
        r.hint = T("Save the game to the selected slot; Left and Right pick the slot");
        r.activate = [this] {
            writeThumb(mSlot);
            requestClose(CloseSave, mSlot);
        };
        pg.rows.push_back(r);

        r = Row();
        r.label = "Load state";
        r.icon = MenuIcon::Load;
        r.slotRow = true;
        r.text = slotText(mSlot);
        r.hint = T("Load the selected slot; Left and Right pick the slot");
        r.activate = [this] {
            refreshSlots();
            if (!mSlotInfo[mSlot].used) {
                toast("No save state");
                return;
            }
            requestClose(CloseLoad, mSlot);
        };
        pg.rows.push_back(r);

        pg.rows.push_back(pageRow("Display", kPageDisplay,
            T("Resolution, screen layout, screen shaders, filters, 3D, brightness, the menu's colour"), MenuIcon::Display));
        pg.rows.push_back(pageRow("Sound", kPageSound, T("Volume, stretching, audio emulation"), MenuIcon::Sound));
        pg.rows.push_back(pageRow("Controls", kPageControls, T("Button layout, stick and d-pad"), MenuIcon::Controls));
        pg.rows.push_back(pageRow("Performance", kPagePerformance,
            T("Performance mode and fan, speed limit, native CPU, the renderer's speed-ups, the GPU driver"), MenuIcon::Performance));
        pg.rows.push_back(pageRow("System", kPageSystem,
            T("New 3DS mode, region, CPU clock, the console's user and language"), MenuIcon::System));
        pg.rows.push_back(pageRow("Advanced", kPageAdvanced,
            T("Timing fixes, renderer and shader options, layout details, textures, system clock, GammaOS tweaks"),
            MenuIcon::Speed));
        if (mA.cheatCount) {
            Row c = pageRow("Cheats", kPageCheats,
                T("Action Replay codes: the built-in database, search, your own cheats"), MenuIcon::Cheats);
            int on = 0;
            for (const CheatEntry& e : mCheats) on += e.enabled ? 1 : 0;
            if (on) c.text = F("%d on", on);
            pg.rows.push_back(c);
        }
        // local wireless play with another console (OverlayNet.cpp)
        if (netAvailable()) {
            Row n = pageRow("Netplay", kPageNet,
                T("Local wireless play with another console on the same Wi-Fi network: host or join a session"),
                MenuIcon::Play);
            n.text = mNet.state == AZN_NET_PLAYING ? T("Playing")
                     : mNet.state == AZN_NET_HOSTING ? T("Hosting") : std::string();
            pg.rows.push_back(n);
        }
        // the game's update and DLC, and installing them from .cia files (OverlayContent.cpp)
        if (contentAvailable()) {
            Row c = pageRow("Updates and DLC", kPageContent,
                T("This game's update and DLC: what is installed, installing from a .cia file, removing"), MenuIcon::Save);
            c.text = contentSummary();
            pg.rows.push_back(c);
        }

        // Per-game settings override (AzaharSettings.h). Create snapshots the current
        // settings into <user folder>/overrides/<rom>.cfg and makes that file the source of
        // truth for this game; every later change goes to the file and the global settings
        // are neither read nor written. Delete removes the file and re-applies the global
        // settings at once.
        if (!settings::overridePath().empty()) {
            r = Row();
            r.icon = MenuIcon::Override;
            if (settings::overrideUnreadable()) {
                r.label = "Per-Game Override";
                r.text = T("Unreadable");
                r.rawText = true;
                r.hint = F("Could not read %s (%s); the global settings are in use", settings::overridePath().c_str(),
                           settings::overrideError().c_str());
                r.activate = [this] {
                    openConfirm("Per-Game Override", false, "Yes, delete this game's override",
                                T("Delete the unreadable override; the global settings keep applying to this game"),
                                [this] { deletePerGameOverride(); });
                };
            } else if (settings::overrideActive()) {
                r.label = "Delete Per-Game Override";
                r.hint = F("This game uses its own settings from %s", settings::overridePath().c_str());
                r.activate = [this] {
                    openConfirm("Per-Game Override", false, "Yes, delete this game's override",
                                T("Delete this game's settings override; the global settings apply again at once"),
                                [this] { deletePerGameOverride(); });
                };
            } else {
                r.label = "Create Per-Game Override";
                r.hint = F("Keep separate settings for this game, stored in %s", settings::overridePath().c_str());
                r.activate = [this] {
                    openConfirm("Per-Game Override", false, "Yes, create one for this game",
                                T("Save this game's settings as its own; changes from now on apply to this game only"),
                                [this] { createPerGameOverride(); });
                };
            }
            pg.rows.push_back(r);
        }

        // Reset to Defaults: every setting of these pages back to what a new install runs with,
        // in the game's override while one is active (the game keeps its override, with the
        // default values), else in the global settings. The console's user (name, birthday) and
        // the GPU driver are not settings of a game and stay.
        if (mA.resetPropValue && mA.resetConfigValue) {
            r = Row();
            r.icon = MenuIcon::Reset;
            const bool game = settings::overrideActive();
            r.label = game ? "Reset This Game's Settings" : "Reset All Settings";
            r.hint = game ? T("Every setting of this game's override back to its default; the global settings stay as they are")
                          : T("Every setting back to its default, the button mapping included; per-game overrides stay as they are");
            r.activate = [this, game] {
                openConfirm(game ? "Reset This Game's Settings" : "Reset All Settings", false,
                            "Yes, reset to defaults",
                            game ? T("This game's settings go back to their defaults. The user name, birthday and GPU driver stay")
                                 : T("The global settings go back to their defaults. The user name, birthday and GPU driver stay"),
                            [this] { resetSettings(); });
            };
            pg.rows.push_back(r);
        }

        if (mA.restartGame) {
            r = Row();
            r.label = "Restart game";
            r.icon = MenuIcon::Reset;
            r.hint = T("Start the game again from its title screen");
            r.activate = [this] { requestClose(CloseRestart); };
            pg.rows.push_back(r);
        }
        r = Row();
        r.label = "Exit game";
        r.icon = MenuIcon::Exit;
        r.hint = T("Back to the home menu");
        r.activate = [this] { closeNow(); };
        pg.rows.push_back(r);
        restartRows(pg);
    }

    // ---- Display (melonds-nano's Display: the picture, the screens, brightness, the menu's colour) ----
    {
        Page& pg = mPages[kPageDisplay];
        pg.title = "Display";
        const bool fractional = (mCaps & AZN_CAP_FRACTIONAL_SCALE) != 0;
        const bool subNative = (mCaps & AZN_CAP_SUBNATIVE_SCALE) != 0;
        const bool scaledScreens = (mCaps & AZN_CAP_SCALED_SCREENS) != 0;
        const bool nativeOutput = mA.nativeOutput && mA.nativeOutput();
        // The internal resolution of the scaled screens, in the steps the core takes: 0.25x to
        // 0.75x with its sub-native capability, half steps from 1.5x with its fractional one,
        // else 1x to 6x as before. The stored value is matched as a number ("2.0" is 2x); one
        // off the ladder (a hand edit, or an override from a session with other steps) is shown
        // as it is, with the scale the core runs it at when that differs, and kept until another
        // one is picked. The labels give the top screen's size.
        {
            std::vector<double> steps;
            if (subNative) steps.insert(steps.end(), {0.25, 0.5, 0.75});
            steps.push_back(1.0);
            for (double f = fractional ? 1.5 : 2.0; f <= 6.0; f += fractional ? 0.5 : 1.0) steps.push_back(f);
            std::vector<Choice> res;
            for (double f : steps) res.push_back({scaleLabel(f), numberText(f, 2)});
            // "The scaled screens" only where Resolution Applies To exists to pick them.
            std::string hint = scaledScreens
                ? T("Internal 3DS render resolution of the scaled screens (sizes are the top screen's)")
                : T("Internal 3DS render resolution (sizes are the top screen's)");
            if (fractional) hint += std::string(" ") + T("4.5x draws the top screen at 1080 lines.");
            if (subNative) hint += std::string(" ") + T("Below 1x is experimental: faster only where the GPU is the limit, and softer.");
            if (fractional) hint += std::string(" ") + T("Pixel-art games look best at whole steps.");
            if (nativeOutput) hint += std::string(" ") + T("The panels take a new size at the next launch.");
            const auto custom = [this](const std::string& v) {
                double f = 0;
                const bool number = parseNumber(v, &f);
                if (number && f == 0.0) return std::string(T("Auto (window size)"));
                const std::string shown = trimmed(v) + (number ? "x" : "");
                const float runs = mA.scaleForValue ? mA.scaleForValue(v.c_str()) : -1.0f;
                if (runs >= 0.0f && (!number || !sameNumber(runs, f))) {
                    if (runs == 0.0f) return F("%s (custom, runs as Auto)", shown.c_str());
                    return F("%s (custom, runs as %sx)", shown.c_str(), numberText(runs, 2).c_str());
                }
                return F("%s (custom)", shown.c_str());
            };
            // An empty value is the core's default, 1x (said here too for a core that does not
            // report its defaults: the first choice may be 0.25x).
            Row r = configChoice("Resolution", "Renderer", "resolution_factor", res, hint, Apply::Live,
                                 custom, true, "1");
            r.rawChoices = true;
            panelSizeNote(r);
            screenShadersFollow(r);
            pg.rows.push_back(r);
        }
        // Which 3DS screens render at the resolution above (the core's per-screen resolution,
        // Renderer/gammaos_scaled_screens, seeded to the top screen); the setting names the 3DS
        // screen, not the panel. Offered only by a core that has it, but the key is part of every
        // per-game snapshot either way, so an override made where the row is hidden still keeps
        // the game's choice. A value outside 0..2 runs as the top screen in the core, and shows so.
        if (scaledScreens) {
            // The screen shader rule's switch, read as main.cpp's switchProp reads it: the
            // runtime sys. value first, then the persisted one.
            std::string sharpSet = mA.getProp ? mA.getProp("sys.gammaos.azahar_nano.native_screen_sharp", "") : "";
            if (sharpSet.empty() && mA.getProp)
                sharpSet = mA.getProp("persist.gammaos.azahar_nano.native_screen_sharp", "1");
            const bool sharp = sharpSet == "1";
            std::string hint = sharp
                ? T("The 3DS screens upscaled when the resolution above is over 1x; the other one is drawn at native 1x, with Sharp Bilinear when it has no screen shader of its own.")
                : T("The 3DS screens upscaled when the resolution above is over 1x; the other one is drawn at native 1x.");
            hint += std::string(" ") + T("At 1x and below both screens use the resolution above. A game that draws both screens into one image scales both.");
            if (nativeOutput) hint += std::string(" ") + T("The panels take the new size at the next launch.");
            Row r = configChoice("Resolution Applies To", "Renderer", "gammaos_scaled_screens",
                {{"Top Screen", "0"}, {"Bottom Screen", "1"}, {"Both Screens", "2"}}, hint,
                Apply::Live, nullptr, false, "0");
            panelSizeNote(r);
            screenShadersFollow(r);
            pg.rows.push_back(r);
        } else {
            mConfigKeys.emplace_back("Renderer", "gammaos_scaled_screens");
        }
        // What Dynamic Resolution does with this core (main.cpp, DynRes): half steps when the
        // core takes them and dynres_mid allows it, else whole ones; never below 1x.
        {
            const bool mid = mA.dynResMidRung && mA.dynResMidRung();
            std::string hint = mid
                ? T("Lowers the resolution half a step at a time while the game runs slow, until it runs at full speed, and raises it again a step at a time while it holds.")
                : T("Lowers the resolution one step at a time while the game runs slow, until it runs at full speed, and raises it again a step at a time while it holds.");
            hint += std::string(" ") + (subNative ? T("Does nothing at 1x or below.") : T("Does nothing at 1x."));
            hint += std::string(" ") + (scaledScreens
                ? T("Only the screens the resolution applies to change; one without a shader of its own gets Sharp Bilinear while lowered.")
                : T("A screen without a shader of its own gets Sharp Bilinear while lowered."));
            pg.rows.push_back(propChoice("Dynamic Resolution", "persist.gammaos.azahar_nano.dynres", "0",
                {{"Off", "0"}, {"On", "1"}}, hint));
        }
        // Hybrid is LayoutOption 4 in the core (Android builds have no SeparateWindows; 5 is
        // the Custom layout there).
        {
            Row r = configChoice("Top Panel", "Layout", "layout_option",
                {{"Top Screen", "1"}, {"Both Screens", "0"}, {"Large Screen", "2"}, {"Side by Side", "3"},
                 {"Hybrid", "4"}},
                T("What the top panel shows; the bottom panel keeps the other screen"));
            panelSizeNote(r);
            pg.rows.push_back(r);
        }
        {
            Row r = configChoice("Bottom Panel", "Layout", "secondary_display_layout",
                {{"Opposite Screen", "4"}, {"Bottom Screen", "2"}, {"Top Screen", "1"}, {"Both Screens", "5"},
                 {"Side by Side", "3"}, {"Hybrid", "6"}, {"Large Screen", "7"}},
                T("What the bottom panel shows"));
            panelSizeNote(r);
            pg.rows.push_back(r);
        }
        // No Swap Screens row: the core never reads [Layout] swap_screen (its config reader has no
        // read of it; only the stock app's native layer, which nano does not build, writes it), so
        // the row never swapped anything, and the panel sizes and LCD buffers follow the core's own
        // layout (main.cpp, panelScreen). Old swap_screen lines stay in the files and are ignored.
        // To bring it back: the core reads the key, old "true" values are migrated once, the bottom
        // screen's minimum size covers "Bottom Screen Only" with swap (emu_window.cpp), touch is
        // checked on both panels, and panelScreen gives the panels the swapped screens.
        pg.rows.push_back(configChoice("Aspect Ratio", "Layout", "aspect_ratio",
            {{"Default", "0"}, {"16:9", "1"}, {"4:3", "2"}, {"21:9", "3"}, {"16:10", "4"}, {"Stretch", "5"}},
            T("Default keeps the 3DS aspect ratio")));
        // LCD shaders per 3DS screen: one texture read each, drawn in the normal present pass.
        // A change goes through the frontend's screen shader rule, which gives a screen left Off
        // Sharp Bilinear while it is drawn at 1x on a larger area (applyScreenShaders).
        const std::vector<Choice> lcd = {{"Off", "0"},   {"LCD1x", "1"}, {"LCD3x", "2"},
                                         {"zfast LCD", "3"}, {"Retro", "4"}, {"Bevel", "5"},
                                         {"Sharp Bilinear", "6"}};
        for (int screen = 0; screen < 2; screen++) {
            Row r = propChoice(
                screen == 0 ? "Top Screen Shader" : "Bottom Screen Shader",
                screen == 0 ? "persist.gammaos.azahar_nano.lcd_top"
                            : "persist.gammaos.azahar_nano.lcd_bottom",
                "0", lcd, T("LCD effect drawn over the 3DS pixels at the panel's resolution"),
                [this, screen](const std::string& v) {
                    if (mA.applyScreenShaders) mA.applyScreenShaders();
                    else if (mA.setLcdShader) mA.setLcdShader(screen, atoi(v.c_str()));
                });
            r.valueShare = 0.6f;
            pg.rows.push_back(r);
        }
        // Where the LCD pattern lies (the Pico's Filter Alignment): on the 3DS pixels, or on the
        // panel's own, which keeps every line the same width where the scale is not whole.
        pg.rows.push_back(propChoice("Shader Alignment", "persist.gammaos.azahar_nano.lcd_align", "0",
            {{"Game Pixels", "0"}, {"Screen Pixels", "1"}},
            T("Where the LCD shader's lines fall: on the game's pixels, or on the screen's own pixels at its full resolution, every line the same width at any scale (can cost a little speed)"),
            nullptr, Apply::Launch));
        // A core with per-screen resolution decides Screen AA per screen: a screen drawn above 1x
        // is already supersampled and gets none.
        pg.rows.push_back(propChoice("Screen AA", "persist.gammaos.azahar_nano.screen_aa", "0",
            {{"Off", "0"}, {"On", "1"}},
            scaledScreens
                ? T("Smooths jagged edges on a screen drawn at native 1x or below (the screen the resolution does not apply to, every screen at 1x, or while Dynamic Resolution runs at 1x), with any screen shader. No effect on a screen drawn above 1x")
                : T("Smooths jagged edges at native 1x (also when Dynamic Resolution drops to 1x), with any screen shader"),
            [this](const std::string& v) {
                if (mA.setScreenAa) mA.setScreenAa(v == "1");
            }));
        pg.rows.push_back(configToggle("Linear Filtering", "Renderer", "filter_mode",
            T("Smooth the screens when scaled")));
        // xBRZ (4) is left out until it is proven on the devices (it renders, nothing crashes).
        pg.rows.push_back(configChoice("Texture Filter", "Renderer", "texture_filter",
            {{"None", "0"}, {"Anime4K", "1"}, {"Bicubic", "2"}, {"ScaleForce", "3"}, {"MMPX", "5"}},
            T("Texture upscaling filter, used above 1x only")));
        // Sharp Bilinear 2D with the game's own 3D filtering needs a core that knows mode 7
        // (an older one would read it as Game Controlled).
        std::vector<Choice> sampling = {{"Game Controlled", "0"}, {"Nearest Neighbor", "1"},
                                        {"Linear", "2"}, {"Nearest 2D, Linear 3D", "3"},
                                        {"Sharp Bilinear 2D, Linear 3D", "4"}};
        if (mCaps & AZN_CAP_SHARP_2D_GAME_3D) {
            sampling.push_back({"Sharp Bilinear 2D, Game 3D", "7"});
        }
        sampling.insert(sampling.end(), {{"Sharp Bilinear 2D and 3D", "5"},
                                         {"Sharp Bilinear 2D, Nearest 3D", "6"}});
        {
            Row r = configChoice("Texture Sampling", "Renderer", "texture_sampling", sampling,
                T("How textures are sampled; the 2D modes keep sprites and menus sharp, Game 3D leaves 3D exactly as the game filters it"));
            r.valueShare = 0.62f;
            pg.rows.push_back(r);
        }
        {
            // Stereoscopic 3D draws only on the panels render_3d_which_display names (Advanced,
            // Layout and 3D, "3D Shown On"), and the core leaves it off everywhere while that
            // names none, its default (EmuWindow::get3DMode). So picking a mode also picks the
            // top panel when no panel is set, and the row shows Off while no panel draws 3D.
            // While 3D shows, the core renders the right eye whatever Right Eye Rendering says
            // (Settings::StereoShown). Both keys are read as the core reads them: a whole number,
            // where text that is no number counts as 0.
            const auto effective = [this](const char* key) {
                std::string v = mA.getConfig ? mA.getConfig("Renderer", key) : "";
                if (v.empty() && mA.getConfigDefault) v = mA.getConfigDefault("Renderer", key);
                return v;
            };
            Row r = configChoice("Stereoscopic 3D", "Renderer", "render_3d",
                {{"Off", "0"}, {"Side by Side", "1"}, {"Anaglyph", "3"}, {"Interlaced", "4"},
                 {"Reverse Interlaced", "5"}},
                T("3D rendering mode. It shows on the panels picked under Advanced, Layout and 3D (the top panel when none is picked), with the right eye rendered while it shows"));
            if (coreInteger(effective("render_3d_which_display"), 0) == 0) {
                for (size_t i = 0; i < r.choices.size(); i++)
                    if (r.choices[i].value == "0") r.sel = (int)i;
            }
            r.change = [this, effective, chs = r.choices](int i) {
                if (i < 0 || i >= (int)chs.size() || !mA.setConfig) return;
                mA.setConfig("Renderer", "render_3d", chs[i].value.c_str());
                if (coreInteger(chs[i].value, 0) != 0 &&
                    coreInteger(effective("render_3d_which_display"), 0) == 0) {
                    mA.setConfig("Renderer", "render_3d_which_display", "2");
                }
                if (mA.reloadSettings) mA.reloadSettings();
                mRefreshPages = true;
            };
            pg.rows.push_back(r);
        }
        {
            std::vector<Choice> d;
            for (int v = 0; v <= 100; v += 10) d.push_back({std::to_string(v) + "%", std::to_string(v)});
            Row r = configChoice("3D Depth", "Renderer", "factor_3d", d, T("Depth of the 3D effect"));
            r.percent = true;
            r.stopAtEnds = true;
            r.rawChoices = true;
            pg.rows.push_back(r);
        }
        pg.rows.push_back(propChoice("FPS counter", "persist.gammaos.azahar_nano.fps_counter", "0",
            {{"Off", "0"}, {"On", "1"}}, T("Show the frame rate and speed on the top panel")));
        pg.rows.push_back(propChoice("Shader Notice", "persist.gammaos.azahar_nano.compile_notice", "1",
            {{"Off", "0"}, {"On", "1"}}, T("Show \"Compiling shaders\" while new shaders are built")));
        // Screen brightness, as drastic-nano's and melonds-nano's row: steps of 16 within 8..255,
        // applied at once, shown with its level bar.
        {
            Row b;
            b.label = "Brightness";
            b.kind = ROW_CHOICE;
            b.stopAtEnds = true;
            b.percent = true;
            b.rawChoices = true;
            for (int level = 8; level < 255; level += 16) {
                b.choices.push_back({std::to_string(level * 100 / 255) + "%", std::to_string(level)});
            }
            b.choices.push_back({"100%", "255"});
            const int cur = brightnessLevel();
            int best = 0;
            for (size_t i = 0; i < b.choices.size(); i++) {
                if (std::abs(atoi(b.choices[i].value.c_str()) - cur) <
                    std::abs(atoi(b.choices[best].value.c_str()) - cur)) {
                    best = (int)i;
                }
            }
            b.sel = best;
            b.hint = T("Screen brightness");
            b.change = [chs = b.choices](int i) {
                if (i >= 0 && i < (int)chs.size()) setBrightness(atoi(chs[i].value.c_str()));
            };
            pg.rows.push_back(b);
        }
        // the menu's colour: the pico's colours round the colour wheel from its blue, the two
        // greys last (the setting keeps each colour's place in the table), for every game
        {
            Row r;
            r.label = "Menu colour";
            r.kind = ROW_CHOICE;
            const int now = colour();
            for (int i = 0; i < MenuStyle::NumColours; i++) {
                const int c = MenuStyle::ColourOrder[i];
                r.choices.push_back({MenuStyle::Colours[c].Name, std::to_string(c)});
                if (c == now) r.sel = i;
            }
            r.hint = T("The accent of this menu, for every game");
            r.change = [this, chs = r.choices](int i) {
                if (i < 0 || i >= (int)chs.size()) return;
                if (mA.setProp) mA.setProp("persist.gammaos.azahar_nano.menu_colour", chs[i].value.c_str());
                mRefreshPages = true;
            };
            pg.rows.push_back(r);
        }
        restartRows(pg);
    }

    // ---- Sound ----
    {
        Page& pg = mPages[kPageSound];
        pg.title = "Sound";
        {
            // 0 to 100 percent in steps of 10. The stored value is a float matched as a number
            // ("0.8" and "0.80" are 80%); one between the steps (0.85) shows as its own
            // percentage and is kept until another one is picked. Empty is the core's 100%.
            std::vector<Choice> v;
            for (int p = 0; p <= 100; p += 10) v.push_back({std::to_string(p) + "%", numberText(p / 100.0, 2)});
            Row r = configChoice("Volume", "Audio", "volume", v, T("Game audio volume"), Apply::Live,
                [](const std::string& s) {
                    double f = 0;
                    return parseNumber(s, &f) ? numberText(f * 100.0, 1) + "%" : F("Custom: %s", s.c_str());
                },
                true, "1");
            r.percent = true;
            r.stopAtEnds = true;
            r.rawChoices = true;
            pg.rows.push_back(r);
        }
        pg.rows.push_back(configToggle("Audio Stretching", "Audio", "enable_audio_stretching",
            T("Stretch audio to match the emulation speed (fewer dropouts)")));
        pg.rows.push_back(configToggle("Realtime Audio", "Audio", "enable_realtime_audio",
            T("Scale audio by the real elapsed time")));
        pg.rows.push_back(configChoice("Audio Emulation", "Audio", "audio_emulation",
            {{"HLE (fast)", "0"}, {"LLE (accurate)", "1"}, {"LLE multithreaded", "2"}},
            T("DSP emulation method"), Apply::Launch));
        restartRows(pg);
    }

    // ---- Controls ----
    {
        Page& pg = mPages[kPageControls];
        pg.title = "Controls";
        Row r = propChoice("Button Layout", "persist.gammaos.azahar_nano.nintendo_layout", "0",
            {{"Follow System Setting", "0"}, {"Swap A/B and X/Y", "1"}},
            T("Follow System Setting: each 3DS button is the console's button the system names so. Swap A/B and X/Y: those two pairs trade places"),
            [this](const std::string& v) { if (mA.setNintendoLayout) mA.setNintendoLayout(v == "1"); });
        r.valueShare = 0.62f;
        pg.rows.push_back(r);
        pg.rows.push_back(propChoice("Swap Stick and D-Pad", "persist.gammaos.azahar_nano.stick_dpad_swap", "0",
            {{"Off", "0"}, {"On", "1"}},
            T("On: the left stick presses the d-pad and the d-pad moves the circle pad (the menu keeps the d-pad)"),
            [this](const std::string& v) { if (mA.setStickDpadSwap) mA.setStickDpadSwap(v == "1"); }));
        // RG52 Mini: no touchscreen - the right stick moves a cursor over the bottom screen.
        pg.rows.push_back(propChoice("Right Stick", "persist.gammaos.azahar_nano.right_stick", "auto",
            {{"Auto", "auto"}, {"Touch Cursor", "cursor"}, {"C-Stick + Cursor", "both"}, {"C-Stick", "cstick"}},
            T("Touch Cursor: the stick moves a pointer over the bottom screen, R3 touches it, Back + R3 fast forwards. Auto: the cursor without a touchscreen"),
            [this](const std::string& v) { if (mA.setRightStick) mA.setRightStick(v); }));
        pg.rows.push_back(pageRow("Button Mapping", kPageMapping,
            T("Which button of the console presses each 3DS button, opens the menu and toggles fast forward")));
        // The console's lid (a hall switch the frontend can hold, whatever the console is): the
        // 3DS closes with it at once and the console sleeps a moment later if it stays shut, as
        // drastic-nano's "Physical Lid Closes DS Lid" does. Off is what the system does by
        // itself: the console sleeps the moment the lid closes.
        if (mA.lidSwitch && mA.lidSwitch()) {
            pg.rows.push_back(propChoice("Physical Lid Closes 3DS Lid", "persist.gammaos.azahar_nano.phys_lid_close", "1",
                {{"Off", "0"}, {"On", "1"}},
                T("On: closing the lid closes the 3DS at once and the console sleeps a moment later if the lid stays shut; opened in time, the game just goes on. Off: the console sleeps as soon as the lid closes"),
                [this](const std::string& v) { if (mA.setLidDelay) mA.setLidDelay(v == "1"); }));
        }
    }
    buildMappingPage();

    // ---- Performance (melonds-nano's: the device's performance mode, then what costs speed here) ----
    {
        Page& pg = mPages[kPagePerformance];
        pg.title = "Performance";
        // Device performance and fan, the same system settings as drastic-nano and the home
        // menu: init applies each property as it changes (init.gammaos_power.rc,
        // init.gammaos_fan.rc). Performance also starts its clock service directly so picking
        // the current mode re-applies it. Both are the device's, for every game.
        // RG52 Mini: every mode of rg52-perf.sh, as in the nano menu (overclock is ours; the
        // 3D Games mode is gone, rg52-gpucap.sh does its work in stock, max and overclock).
        pg.rows.push_back(propChoice("Performance mode", "persist.gammaos.performance_mode", "max",
            {{"Max", "max"}, {"Stock", "stock"}, {"Powersave", "powersave"},
             {"Overclock", "overclock"}},
            T("CPU and GPU clocks: Max for full speed, Overclock above it, Powersave for battery. For every game"),
            [this](const std::string& v) {
                if (mA.setProp) mA.setProp("ctl.start", ("setclock_" + v).c_str());
            }));
        pg.rows.push_back(propChoice("Fan", "persist.gammaos.fan_mode", "auto",
            {{"Auto", "auto"}, {"Cool", "cool"}, {"Max", "max"}, {"Off", "off"}},
            T("Auto follows the temperature; Cool and Max run it all the time. For every game")));
        pg.rows.push_back(configChoice("Speed Limit", "Renderer", "frame_limit",
            {{"100%", "100"}, {"50%", "50"}, {"75%", "75"}, {"125%", "125"}, {"150%", "150"},
             {"200%", "200"}, {"Unlimited", "0"}},
            T("Emulation speed limit")));
        // The native CPU core (the game's code run on the console's own CPU instead of the
        // recompiler): on unless 0. Here with the speed settings, where it is looked for (it was
        // under Advanced, Renderer and Shaders). The clock row is its fallback for a game whose
        // timing goes wrong with it. Default names what this game runs with when the row is
        // unset: the console's default (settings::nceTitleDefault), else on.
        {
            const bool off = settings::nceDefault() == "0";
            Row r = propChoice("Native CPU (NCE)", "persist.gammaos.azahar_nano.nce", "",
                {{F("Default (%s)", T(off ? "Off" : "On")), ""}, {T("On"), "1"}, {T("Off"), "0"}},
                T("Runs the game's code directly on the console's CPU instead of recompiling it. Faster in some games, slower in others: turn it off for a game that runs slowly or hangs"),
                nullptr, Apply::Launch);
            r.rawChoices = true;
            pg.rows.push_back(r);
        }
        pg.rows.push_back(propChoice("Native Clock Reads", "persist.gammaos.azahar_nano.nce_clock", "",
            {{"Default (On)", ""}, {"On", "1"}, {"Off", "0"}},
            T("Answers the game's clock reads inside the native CPU core. Turn it off if a game shows few frames while the speed reads 100%"),
            nullptr, Apply::Launch));
        pg.rows.push_back(configToggle("Skip Duplicate Frames", "Renderer", "use_skip_duplicate_frames",
            T("Do not re-present a frame the game did not change")));
        pg.rows.push_back(configChoice("Right Eye Rendering", "Renderer", "disable_right_eye_render",
            {{"Off (faster)", "true"}, {"On", "false"}},
            T("Render the right eye image; off saves GPU time on a 2D screen")));
        pg.rows.push_back(propChoice("Half Precision Shaders",
            "persist.gammaos.azahar_nano.fs_mediump", "1", {{"On", "1"}, {"Off", "0"}},
            T("Faster 3D: lighting and color math in 16-bit (lower precision, can band). Applies the next time a game starts and rebuilds its shaders once")));
        // The core leaves out the present of a panel whose picture did not change (a 30 fps
        // game hands over the same framebuffer every other vblank). Read when a game starts.
        pg.rows.push_back(propChoice("Skip Unchanged Screens",
            "persist.gammaos.azahar_nano.same_panel", "1", {{"On", "1"}, {"Off", "0"}},
            T("Do not redraw a screen whose picture did not change since the last refresh: less GPU work and battery use in games that run at 30 frames a second, the same picture. Applies the next time a game starts")));
        // The core holds back the draws of a screen that the game then paints over completely
        // (a blacked-out touch screen during a story scene). Read when a game starts.
        pg.rows.push_back(propChoice("Skip Hidden Drawing",
            "persist.gammaos.azahar_nano.cover_skip", "1", {{"On", "1"}, {"Off", "0"}},
            T("Do not draw a screen that the game then covers completely, such as a touch screen blacked out during a story scene: faster in those scenes (Pokemon), the picture stays the same. Applies the next time a game starts")));
        // The core draws runs of solid lit draws depth first, then with color (DepthFirst in
        // pica_core.h). Read when a game starts; off unless a game is given it.
        pg.rows.push_back(propChoice("Depth First",
            "persist.gammaos.azahar_nano.depth_first", "0", {{"On", "1"}, {"Off", "0"}},
            T("Draw the solid parts of a 3D scene twice, depth first and then color, so that hidden surfaces are not lit: faster in games with many lights (Luigi's Mansion), the picture stays the same. Applies the next time a game starts")));
        // How the combiners' 8-bit rounding is done (the core's fs_grid levels, read when a game
        // starts and part of its shader cache version).
        pg.rows.push_back(propChoice("Color Rounding",
            "persist.gammaos.azahar_nano.fs_grid", "5",
            {{"Fast", "5"}, {"Balanced", "4"}, {"Exact", "1"}},
            T("How often colors are rounded to 8 bits while a pixel is computed. Fast rounds once at the end: quickest, a color can be one or two steps off. Balanced keeps more of the rounding. Exact matches the console bit for bit and is the slowest. Applies the next time a game starts and rebuilds its shaders once")));
        // GammaOS approximations for games that overload the GPU (Luigi's Mansion): both change
        // the picture, both are read by the core when a game starts.
        pg.rows.push_back(propChoice("Shadow Maps",
            "persist.gammaos.azahar_nano.no_shadow_map", "0", {{"On", "0"}, {"Off", "1"}},
            T("Off skips the hardware shadow map passes: faster in games that use them (Luigi's Mansion), no dynamic shadows. Applies the next time a game starts")));
        pg.rows.push_back(propChoice("Light Limit",
            "persist.gammaos.azahar_nano.light_max", "0",
            {{"All", "0"}, {"1 light", "1"}, {"2 lights", "2"}, {"4 lights", "4"}},
            T("Emulate only the first lights of a scene: much faster in heavily lit games, rooms lit by the dropped lights go dark. Applies the next time a game starts")));
        // RG52 Mini: the stereo switches the dArkOS port put in its core options (its patch
        // 013). Auto (unset) leaves them to the core's defaults by title ID
        // (vk_gammaos_game_prop.h: on for Castlevania: Lords of Shadow - Mirror of Fate).
        pg.rows.push_back(propChoice("Stereo Draw Skip",
            "persist.gammaos.azahar_nano.stereo_skip", "",
            {{"Auto", ""}, {"Off", "0"}, {"On", "1"}},
            T("Leaves out the right eye in games that draw both eyes draw by draw (Castlevania: Mirror of Fate, Metroid: Samus Returns): much faster with 3D off. Auto turns it on for the games known to need it. Applies the next time a game starts")));
        pg.rows.push_back(propChoice("GPU Flush Lag",
            "persist.gammaos.azahar_nano.async_gpu_flush_lag", "",
            {{"Auto", ""}, {"Off", "0"}, {"8 jobs", "8"}, {"24 jobs", "24"}},
            T("Lets the GPU stay jobs behind at the game's cache flushes instead of waiting for it: faster in games that flush often (Castlevania: Mirror of Fate). Auto sets 24 for the games known to need it. Applies the next time a game starts")));
        // The renderer takes this when the game boots (the Vulkan rasterizer latches it).
        pg.rows.push_back(configToggle("Async Shader Compilation", "Renderer", "async_shader_compilation",
            T("Compile shaders in the background (may show artefacts briefly)"), Apply::Restart));
        pg.rows.push_back(configToggle("Disk Shader Cache", "Renderer", "use_disk_shader_cache",
            T("Keep compiled shaders between sessions"), Apply::Launch));
        if (mA.clearShaderCache) {
            Row r;
            r.label = "Clear Shader Cache";
            r.kind = ROW_ACTION;
            r.hint = T("Delete this game's stored shaders. They are built again as you play, with short pauses the first time. Applies the next time the game starts");
            r.activate = [this] {
                const int gone = mA.clearShaderCache();
                toast(gone > 0 ? "Shader cache cleared" : "No shader cache to clear");
            };
            pg.rows.push_back(std::move(r));
        }
        pg.rows.push_back(configToggle("Hardware Shaders", "Renderer", "use_hw_shader",
            T("Run vertex shaders on the GPU"), Apply::Launch));
        // (no renderer choice: the frontend always runs Vulkan, see pushConfigOverrides in main.cpp)
        {
            Row r;
            r.label = "GPU Driver";
            r.kind = ROW_CHOICE;
            r.rawChoices = true;
            r.valueShare = 0.62f;
            const std::string def = gpudrv::defaultPackage();
            for (const auto& d : mDrivers) {
                r.choices.push_back({d.empty()        ? F("Default (%s)", def.empty() ? T("System") : def.c_str())
                                     : d == "system" ? std::string(T("System"))
                                                     : d,
                                     d});
            }
            const std::string cur = mA.getProp ? mA.getProp("persist.gammaos.azahar_nano.gpu_driver", "") : "";
            for (size_t i = 0; i < mDrivers.size(); i++) if (mDrivers[i] == cur) r.sel = (int)i;
            r.change = [this](int i) {
                if (i < 0 || i >= (int)mDrivers.size()) return;
                if (mA.setProp) mA.setProp("persist.gammaos.azahar_nano.gpu_driver", mDrivers[i].c_str());
                toast("GPU driver applies at the next launch");
                mRefreshPages = true;
            };
            r.hint = F("Default picks the driver bundled for this GPU; custom drivers are unpacked under %s",
                       (mDataDir + "/gpu_drivers").c_str());
            pg.rows.push_back(r);
        }
        pg.rows.push_back(pageRow("Import GPU Driver", kPageDrivers,
            T("Unpack a driver zip from the data folder, /sdcard or Download")));
        restartRows(pg);
    }

    // ---- System ----
    {
        Page& pg = mPages[kPageSystem];
        pg.title = "System";
        pg.rows.push_back(configToggle("New 3DS Mode", "System", "is_new_3ds",
            T("Emulate a New 3DS (more CPU power for games that use it)"), Apply::Launch));
        pg.rows.push_back(configChoice("Region", "System", "region_value",
            {{"Auto", "-1"}, {"Japan", "0"}, {"USA", "1"}, {"Europe", "2"}, {"Australia", "3"},
             {"China", "4"}, {"Korea", "5"}, {"Taiwan", "6"}},
            T("Console region"), Apply::Launch));
        {
            // An ordered ladder in 10 percent steps, so Left always lowers the clock by 10
            // percent and Right raises it by 10 percent; 100 percent is the starting point
            // when the config holds no value (the core's default). A value set outside the
            // ladder (an old 75 percent) shows as it is between its neighbours and is kept
            // until Left or Right picks one of them.
            std::vector<Choice> c;
            for (int v = 10; v <= 400; v += 10) c.push_back({std::to_string(v) + "%", std::to_string(v)});
            Row r = configChoice("CPU Clock", "Core", "cpu_clock_percentage", c,
                T("Emulated CPU speed (underclock for speed, overclock for stutter)"), Apply::Live, nullptr,
                true, "100");
            r.rawChoices = true;
            r.stopAtEnds = true;
            pg.rows.push_back(r);
        }
        pg.rows.push_back(configToggle("Adaptive CPU Clock", "Core", "gammaos_adaptive_clock",
            T("Lower the emulated clock while the game runs below full speed, hold it where the frame rate is reached")));
        pg.rows.push_back(configToggle("CPU JIT", "Core", "use_cpu_jit",
            T("Dynamic recompiler (turn off only for debugging)"), Apply::Launch));
        // The core reads the Plugin Loader under its setting label, plugin_loader (the key the
        // row wrote before, plugin_loader_enabled, is the C++ member name and never took effect).
        // Plugins are loaded when the game boots, so Restart Game applies it.
        pg.rows.push_back(configToggle("Plugin Loader", "System", "plugin_loader",
            T("Load 3GX plugins"), Apply::Restart));
        // The console's user profile, as drastic-nano's System page offers the DS one: the
        // name games greet the player with (the core's default is AZAHAR) and the birthday.
        // Applied to the config savegame when a title starts (azn_set_profile).
        {
            const std::string name = mA.getProp ? mA.getProp("persist.gammaos.azahar_nano.username", "") : "";
            Row r;
            r.label = "User name";
            r.kind = ROW_ACTION;
            r.text = name.empty() ? std::string("AZAHAR") : name;
            r.valueShare = 0.5f;
            r.hint = T("The name games call you (10 characters); applies when the game restarts");
            r.activate = [this, name]() { openKeyboard(KbUserName, name); };
            mPageSystemUserRow = (int)pg.rows.size();
            pg.rows.push_back(std::move(r));
            mPropKeys.push_back("username");
        }
        {
            std::vector<Choice> months = {{"Not set", "0"}};
            static const char* const kMonths[12] = {"January", "February", "March", "April", "May", "June",
                                                    "July", "August", "September", "October", "November", "December"};
            for (int m = 1; m <= 12; m++) months.push_back({kMonths[m - 1], std::to_string(m)});
            pg.rows.push_back(propChoice("Birthday month", "persist.gammaos.azahar_nano.birth_month", "0", months,
                                         T("Applies when the game restarts"), nullptr, Apply::Restart));
            std::vector<Choice> days = {{"Not set", "0"}};
            for (int d = 1; d <= 31; d++) days.push_back({std::to_string(d), std::to_string(d)});
            pg.rows.push_back(propChoice("Birthday day", "persist.gammaos.azahar_nano.birth_day", "0", days,
                                         T("Applies when the game restarts"), nullptr, Apply::Restart));
        }
        // The console's system language (Service::CFG::SystemLanguage order): games that ship
        // several languages pick theirs from it. English unless the user picks another.
        pg.rows.push_back(propChoice("Language", "persist.gammaos.azahar_nano.language", "1",
                                     {{"Japanese", "0"}, {"English", "1"}, {"French", "2"},
                                      {"German", "3"}, {"Italian", "4"}, {"Spanish", "5"},
                                      {"Simplified Chinese", "6"}, {"Korean", "7"}, {"Dutch", "8"},
                                      {"Portuguese", "9"}, {"Russian", "10"}, {"Traditional Chinese", "11"}},
                                     T("The console's language, which games that ship several pick theirs from; applies when the game restarts"),
                                     nullptr, Apply::Restart));
        {
            Row r;
            r.label = "Data folder";
            r.kind = ROW_INFO;
            r.text = mDataDir;
            r.valueShare = 0.6f;
            r.hint = F("Saves, save states, cheats, overrides and GPU drivers: %s", mDataDir.c_str());
            pg.rows.push_back(r);
        }
        restartRows(pg);
    }

    // ---- Import GPU Driver ----
    {
        Page& pg = mPages[kPageDrivers];
        pg.title = "Import GPU Driver";
        if (mDriverZips.empty()) {
            Row r;
            r.label = "No driver zips found";
            r.kind = ROW_INFO;
            r.hint = F("Copy a .adpkg.zip to %s, /sdcard or Download", (mDataDir + "/gpu_drivers").c_str());
            pg.rows.push_back(r);
        }
        for (const auto& zip : mDriverZips) {
            Row r;
            const size_t s = zip.find_last_of('/');
            r.label = s == std::string::npos ? zip : zip.substr(s + 1);
            r.raw = true;
            r.hint = zip;
            r.activate = [this, zip] {
                std::string err;
                const std::string name = gpudrv::importZip(zip, mDataDir, &err);
                if (name.empty()) {
                    toast(F("Import failed: %s", err.c_str()));
                    return;
                }
                if (mA.setProp) mA.setProp("persist.gammaos.azahar_nano.gpu_driver", name.c_str());
                toast(F("%s imported; applies at the next launch", name.c_str()));
                mRebuildDrivers = true;   // done after this callback returns (it owns us)
            };
            pg.rows.push_back(r);
        }
    }
    buildAdvancedPages();
    buildContentPages();
    buildNetPage();
    if (withCheats) buildCheatPages(false);
}

// The Advanced page: the core's other options and the GammaOS tweaks, on six sub-pages of two to
// eight rows each. Every row is built with the row helpers, or pushes its keys itself, so every
// key is part of a per-game override snapshot. When a change applies (Apply): Live rows at once
// (the core reads the value at every use, at the settings reload or when it rebuilds the
// layout); Restart rows when the game restarts (the core takes them when the game boots, and
// Restart Game boots it again with the menu's values); Launch rows at the next launch (the
// frontend reads them before the game starts, or the core reads them once per process).
// Empty values show the core's default (azn_config_default), else the row's fallback, which is
// the default the core's config reader uses for that key.
//
// Left out on purpose:
// - upright_screen, use_vsync and the swapchain and pacing members: the core sets them from the
//   frontend's calls after every settings load (ApplyFrontendOverrides), so a row never applies.
// - swap_screen: the core does not read it (see the Display page).
// - use_virtual_sd: off breaks SD saves.
// - [Debugging] LLE\<module>: the core keeps the value its first load read, so a per-game value
//   never applies, and the modules need a dump of the system files.
// - compress_cia_installs, apply_region_free_patch: nano runs ROM files and installs no titles.
// - enable_required_online_lle_modules, the network and web service keys,
//   use_artic_base_controller: online play and streaming, which nano does not offer.
// - output_type, output_device: the audio path stays on the platform output (AudioFlinger and
//   the audio HAL with its EQ).
// - input_device: a device by name; Microphone picks the source and Auto takes the device's own.
// - renderer_debug, record_frame_times, log_filter, use_gdbstub and the other debugging keys.
// - graphics_api: Vulkan is the only renderer the frontend runs (OpenGL ES shows no picture in
//   the DRM session); a stored OpenGL ES is overridden (main.cpp, pushConfigOverrides).
// - turbo_limit, preload_textures, use_gles: nothing in this core reads them (fast forward runs
//   unlimited).
// - pp_shader_name, anaglyph_shader_name: OpenGL post-processing only; nano has its own screen
//   shaders.
// - init_ticks_type, init_ticks_override: a fixed start tick count, for movies and determinism.
// - mono_render_option, init_time_offset, deterministic_async_operations,
//   delay_start_for_lle_modules: the core's config reader does not read them.
// - The custom layout rectangles, custom_second_layer_opacity and the portrait layout keys: the
//   Custom layout cannot be set up with a d-pad, and nano's windows are always landscape.
// - cardboard_screen_size, cardboard_x_shift, cardboard_y_shift: Cardboard VR.
// - use_frame_limit: false only makes the speed limit unlimited, which Speed Limit offers.
// - The camera engine keys: seeded "blank" (main.cpp, seedConfig); the other engines wait forever
//   for a camera these devices lack or for a picture picker nano does not have.
// - jit_ignore_monitor: an unsafe per-title switch with its own table; turning it on invites hangs.
// - Device tuning props (drm_*, pace_*, ubwc, render_scale_*, mali_pilots, emu_rt,
//   sleep_sink_swap, back_hold_ms): set for the device, not per game.
// - Measurement and debug props: they draw wrong pictures on purpose.
// - env, the driver environment (TU_DEBUG=sysmem for Turnip): a driver setting rather than a core
//   one, and a per-game Off needs the global value unset before the override's is exported.
// - Async Presentation (Renderer/async_presentation): held back until its Off has been run on the
//   Duo Lite and the RG DS, because it changes how frames reach the DRM presenter. Once Off then
//   Restart Game runs there with normal pacing, it goes on Renderer and Shaders after Shader JIT:
//   a configToggle with Apply::Restart, fallback "true", and a hint that starts "Vulkan:".
void Overlay::buildAdvancedPages() {
    {
        Page& pg = mPages[kPageAdvanced];
        pg.title = "Advanced";
        pg.rows.push_back(pageRow("Timing", kPageAdvTiming,
            T("Render thread delay and GPU timings, for games whose movement or speed is off")));
        pg.rows.push_back(pageRow("Renderer and Shaders", kPageAdvRenderer,
            T("Shader math, shader generation and compiling, the GPU thread")));
        pg.rows.push_back(pageRow("Layout and 3D", kPageAdvLayout,
            T("Large screen size and place, screen gap, integer scaling, background, 3D panels")));
        pg.rows.push_back(pageRow("Textures", kPageAdvTextures, T("Custom texture packs and texture dumping")));
        pg.rows.push_back(pageRow("System and Audio", kPageAdvSystem,
            T("System applets, file access, pedometer, 3DS clock, plugins, microphone, headphones")));
        pg.rows.push_back(pageRow("GammaOS Tweaks", kPageAdvTweaks,
            T("The GammaOS speed-ups and the shader loading screen")));
        restartRows(pg);
    }

    // ---- Timing ----
    // The render thread delay and the GPU timings sit together: a delay tip may have been tuned
    // with GPU timings off (stock Azahar's default), and a per-game override can match both.
    {
        Page& pg = mPages[kPageAdvTiming];
        pg.title = "Timing";
        // Microseconds of emulated time after each GPU submission (a u16 in the core, 0 to 65000,
        // read at every submission). The ladder holds the values tips give, 2250 (Captain
        // America: Super Soldier) and 2590 among them; A types any other one, which is kept until
        // changed.
        NumberSpec delay;
        delay.min = 0;
        delay.max = 65000;
        delay.ladder = {0, 500, 1000, 1500, 2000, 2250, 2500, 2590, 3000, 4000, 5000, 6000, 8000,
                        10000, 12000, 16000};
        delay.fallback = 0;
        delay.mask = "00000";
        delay.range = T("0 to 65000 us");
        delay.label = [](double v) { return v == 0.0 ? std::string(T("Off")) : numberText(v, 0) + " us"; };
        delay.runsAs = u16Runs(0, 65000);
        pg.rows.push_back(configNumber("Delay Game Render Thread", "Renderer", "delay_game_render_thread_us",
            delay,
            T("Holds the game's render thread after each GPU submission (emulated time). Fixes slow or too fast movement in the few games with a dynamic frame rate; tips give the value in us, try 2000 to 3000. A types an exact value")));
        pg.rows.push_back(configToggle("Simulate 3DS GPU Timings", "Renderer", "simulate_3ds_gpu_timings",
            T("Delays GPU completion like a real 3DS (on here, off in stock Azahar). Off can speed some games up but upsets the pacing of others; a render thread delay tip may have been tuned with this off"),
            Apply::Live, "true"));
        restartRows(pg);
    }

    // ---- Renderer and Shaders ----
    {
        Page& pg = mPages[kPageAdvRenderer];
        pg.title = "Renderer and Shaders";
        // These three are part of the profile every shader cache file stores: a change makes the
        // core rebuild the game's cache at its next boot (a long loading screen on an Adreno 610),
        // and a change made without a per-game override does that for every game.
        const std::string rebuilds = std::string(" ") +
            T("Rebuilds this game's shader cache each time it changes (every game's when changed without a per-game override).");
        pg.rows.push_back(configToggle("Accurate Multiplication", "Renderer", "shaders_accurate_mul",
            T("Exact 0 x infinity math in vertex shaders: fixes broken or white models in some games, costs speed.") + rebuilds,
            Apply::Restart, "false"));
        pg.rows.push_back(configToggle("SPIR-V Shader Generation", "Renderer", "spirv_shader_gen",
            T("Vulkan: build fragment shaders as SPIR-V (On) or through GLSL (Off); Off only to work around a driver bug.") + rebuilds,
            Apply::Restart, "true"));
        pg.rows.push_back(configChoice("SPIR-V Optimizer", "Renderer", "disable_spirv_optimizer",
            {{"Off", "true"}, {"On", "false"}},
            T("Vulkan: optimize the generated shaders: slightly faster shaders, longer compiles (more stutter).") + rebuilds,
            Apply::Restart, nullptr, true, "true"));
        pg.rows.push_back(configToggle("Shader JIT", "Renderer", "use_shader_jit",
            T("Compile the 3DS shaders that run on the CPU (geometry shaders, the software path). Off only for debugging"),
            Apply::Restart, "true"));
        // The core reads these three props once per process (sys. first, which main.cpp publishes
        // per launch with the game's value, then persist.), so they apply at the next launch.
        pg.rows.push_back(propChoice("Shader Compile Mode", "persist.gammaos.azahar_nano.hybrid", "1",
            {{"Skip draws until built", "1"}, {"Wait for every shader", "0"}},
            T("Vulkan: skip a draw whose shader is still compiling (an object may be missing briefly, no freeze) or wait for each one (complete frames, stutter)"),
            nullptr, Apply::Launch));
        pg.rows.push_back(propChoice("Shader Compile Threads", "persist.gammaos.azahar_nano.pipe_workers", "2",
            {{"1", "1"}, {"2", "2"}, {"3", "3"}, {"4", "4"}},
            T("Vulkan: threads that build shaders and pipelines. More finish a cold cache sooner but compete with the emulation (2 measured best)"),
            nullptr, Apply::Launch));
        pg.rows.push_back(propChoice("Hold Incomplete Frames", "persist.gammaos.azahar_nano.hold_incomplete", "6",
            {{"Off", "0"}, {"3 frames", "3"}, {"6 frames", "6"}, {"12 frames", "12"}},
            T("Vulkan: while draws are skipped for compiling shaders, keep the last complete frame on screen for up to this many frames"),
            nullptr, Apply::Launch));
        // An empty value runs this title's mode when it needs one (settings::asyncGpuTitleDefault),
        // else the core's default: all GPU work with early interrupts on every device
        // (GPU::AsyncModeFromProps in the core). Default names which.
        {
            const std::string d = settings::asyncGpuDefault();
            const char* name = d == "0"   ? "Off"
                               : d == "1" ? "Command Lists"
                               : d == "2" ? "All GPU Work"
                                          : "All, Early Interrupts";
            Row r = propChoice("Async GPU", "persist.gammaos.azahar_nano.async_gpu", "",
                {{F("Default (%s)", T(name)), ""}, {T("Off"), "0"}, {T("Command Lists"), "1"},
                 {T("All GPU Work"), "2"}, {T("All, Early Interrupts"), "3"}},
                T("Runs 3DS GPU work on its own thread. Change it per game only to fix glitches or hangs"),
                nullptr, Apply::Launch);
            r.rawChoices = true;
            pg.rows.push_back(r);
        }
        // The GX hold of All, Early Interrupts (System::GammaDecideGpuHold in the core): Auto is
        // on for the titles that need it and for a title once seen writing through null
        // pointers (the core then restarts it with the hold on and remembers it).
        pg.rows.push_back(propChoice("GPU Copy Sync", "persist.gammaos.azahar_nano.gpu_hold", "",
            {{"Auto", ""}, {"On", "1"}, {"Off", "0"}},
            T("All, Early Interrupts: make the game wait for GPU copies into its memory. Auto turns it on for the games known to need it and for a game seen writing through null pointers, which then restarts once. On slows light scenes in fast forward by up to a third"),
            nullptr, Apply::Launch));
        // The core's frame skip (VideoCore::FrameSkip): on unless this is 0. Default names
        // what this game runs with when the row is unset (settings::frameSkipDefault: the
        // titles that need it, else the console's own default).
        {
            const std::string def = settings::frameSkipDefault();
            const char* defName = def == "0" ? "Off" : def == "f1" ? "Every 2nd Frame"
                                  : def == "f2" ? "Every 3rd Frame" : "Auto";
            Row r = propChoice("Frame Skip", "persist.gammaos.azahar_nano.frameskip", "",
                {{F("Default (%s)", T(defName)), ""}, {T("Auto"), "1"},
                 {T("Every 2nd Frame"), "f1"}, {T("Every 3rd Frame"), "f2"}, {T("Off"), "0"}},
                T("Auto leaves frames out only while the game slows down. Every 2nd or 3rd Frame always draws one frame in two or three: even motion and the least input delay on a game the console cannot draw in full. Off draws every frame and lets the game slow down instead"),
                [](const std::string&) {
                    // at once, for the running game: what a launch would publish
                    property_set("sys.gammaos.azahar_nano.frameskip", settings::frameSkipResolved().c_str());
                }, Apply::Live);
            r.rawChoices = true;
            pg.rows.push_back(r);
        }
        // The renderer's in-between pictures for left-out frames (RendererVulkan::RunSkipBlend):
        // on unless this is 0.
        pg.rows.push_back(propChoice("Skipped Frames", "persist.gammaos.azahar_nano.frameskip_blend", "",
            {{"Default (Blend)", ""}, {"Blend", "1"}, {"Repeat", "0"}},
            T("While frames are skipped: show a mix of the frames either side (smoother, one frame later), or repeat the last frame"),
            nullptr, Apply::Launch));
        restartRows(pg);
    }

    // ---- Layout and 3D ----
    {
        Page& pg = mPages[kPageAdvLayout];
        pg.title = "Layout and 3D";
        // A ranged float in the core (1 to 16, clamped when read; the config reader's default is
        // 2.25), stored with up to two decimals.
        NumberSpec proportion;
        proportion.min = 1;
        proportion.max = 16;
        proportion.decimals = 2;
        proportion.ladder = {1.5, 2, 2.25, 2.5, 3, 3.5, 4, 5};
        proportion.fallback = 2.25;
        proportion.mask = "00.00";
        proportion.range = T("1 to 16");
        proportion.label = [](double v) { return numberText(v, 2); };
        proportion.runsAs = [](double v) { return std::clamp(v, 1.0, 16.0); };
        pg.rows.push_back(configNumber("Large Screen Proportion", "Layout", "large_screen_proportion",
            proportion,
            T("How much bigger the large screen is in the Large Screen layouts (Top Panel or Bottom Panel). A types an exact value")));
        pg.rows.push_back(configChoice("Small Screen Position", "Layout", "small_screen_position",
            {{"Top Right", "0"}, {"Middle Right", "1"}, {"Bottom Right", "2"}, {"Top Left", "3"},
             {"Middle Left", "4"}, {"Bottom Left", "5"}, {"Above", "6"}, {"Below", "7"}},
            T("Where the small screen sits in the Large Screen layouts"), Apply::Live, nullptr, true, "0"));
        // In 3DS pixels, added between the screens of every layout that shows both.
        NumberSpec gap;
        gap.min = 0;
        gap.max = 480;
        gap.ladder = {0, 4, 8, 16, 24, 32, 48, 64};
        gap.fallback = 0;
        gap.mask = "000";
        gap.range = T("0 to 480 px");
        gap.label = [](double v) { return v == 0.0 ? std::string(T("None")) : numberText(v, 0) + " px"; };
        pg.rows.push_back(configNumber("Screen Gap", "Layout", "screen_gap", gap,
            T("Space between the screens in the two screen layouts, in 3DS pixels. A types an exact value")));
        pg.rows.push_back(configToggle("Integer Scaling", "Renderer", "use_integer_scaling",
            T("Scale the screens by whole numbers only where the layout allows (sharp pixels, wider borders)"),
            Apply::Live, "false"));
        // Three keys behind one row: the preset whose three values all match the ones the game
        // runs with (each stored value, else the core's default 0) is shown. Three values no
        // preset holds show as Custom, which is kept until a preset is picked.
        {
            static const char* const kKeys[3] = {"bg_red", "bg_green", "bg_blue"};
            struct Preset {
                const char* label;
                double value;
            };
            static const Preset kPresets[] = {
                {"Black", 0.0}, {"Dark Grey", 0.1}, {"Grey", 0.25}, {"White", 1.0}};
            double cur[3] = {0.0, 0.0, 0.0};
            for (int c = 0; c < 3; c++) {
                const std::string stored = mA.getConfig ? mA.getConfig("Renderer", kKeys[c]) : "";
                const std::string def =
                    mA.getConfigDefault ? mA.getConfigDefault("Renderer", kKeys[c]) : "";
                if (!parseNumber(stored, &cur[c]) && !parseNumber(def, &cur[c])) cur[c] = 0.0;
                mConfigKeys.emplace_back("Renderer", kKeys[c]);
            }
            Row r;
            r.label = "Background Color";
            r.kind = ROW_CHOICE;
            r.sel = -1;
            for (const Preset& p : kPresets) {
                if (r.sel < 0 && sameNumber(cur[0], p.value) && sameNumber(cur[1], p.value) &&
                    sameNumber(cur[2], p.value)) {
                    r.sel = (int)r.choices.size();
                }
                r.choices.push_back({p.label, numberText(p.value, 2)});
            }
            if (r.sel < 0) {
                r.sel = (int)r.choices.size();
                r.choices.push_back({"Custom", ""});
            }
            r.hint = T("Color around and between the emulated screens");
            r.change = [this, chs = r.choices](int i) {
                if (i < 0 || i >= (int)chs.size() || chs[i].value.empty() || !mA.setConfig) return;
                for (const char* key : kKeys) mA.setConfig("Renderer", key, chs[i].value.c_str());
                if (mA.reloadSettings) mA.reloadSettings();
                mRefreshPages = true;
            };
            pg.rows.push_back(r);
        }
        // The panels Stereoscopic 3D (Display page) draws on. The primary window is the top panel.
        pg.rows.push_back(configChoice("3D Shown On", "Renderer", "render_3d_which_display",
            {{"Nowhere (3D off)", "0"}, {"Top Panel", "2"}, {"Bottom Panel", "3"}, {"Both Panels", "1"}},
            T("Which panels draw the Stereoscopic 3D mode picked on the Display page; picking a mode there sets Top Panel when none is set"),
            Apply::Live, nullptr, true, "0"));
        pg.rows.push_back(configToggle("Swap Eyes", "Renderer", "swap_eyes_3d",
            T("Swap the left and right eye images of Stereoscopic 3D"), Apply::Live, "false"));
        restartRows(pg);
    }

    // ---- Textures ----
    {
        Page& pg = mPages[kPageAdvTextures];
        pg.title = "Textures";
        // The pack is looked up again and the surface cache flushed at the next frame, so a
        // change applies at once; the dumper and the loader threads are made when the game boots.
        pg.rows.push_back(configToggle("Custom Textures", "Utility", "custom_textures",
            F("Replace textures with the PNG files in %s (texture packs)", (mDataDir + "/load/textures/<title id>/").c_str()),
            Apply::Live, "false"));
        pg.rows.push_back(configToggle("Async Texture Loading", "Utility", "async_custom_loading",
            T("Decode custom textures on background threads (less stutter while a pack loads)"),
            Apply::Restart, "true"));
        pg.rows.push_back(configToggle("Dump Textures", "Utility", "dump_textures",
            F("Save every texture the game uses as PNG to %s, for making packs (slow)",
              (mDataDir + "/dump/textures/<title id>/").c_str()),
            Apply::Restart, "false"));
        restartRows(pg);
    }

    // ---- System and Audio ----
    {
        Page& pg = mPages[kPageAdvSystem];
        pg.title = "System and Audio";
        pg.rows.push_back(configToggle("LLE Applets", "System", "lle_applets",
            T("Use the real system applets (keyboard, Mii picker) when they are installed in the emulated NAND, else the built-in ones"),
            Apply::Live, "true"));
        pg.rows.push_back(configToggle("Async File System", "Storage", "async_fs_operations",
            T("Read game files on worker threads while the game waits. Off only for a game that misbehaves"),
            Apply::Live, "true"));
        // A u16 in the core, not ranged: a value above 65535 would wrap in its cast.
        NumberSpec steps;
        steps.min = 0;
        steps.max = 65535;
        steps.ladder = {0, 100, 250, 500, 1000, 2000, 5000, 10000};
        steps.fallback = 0;
        steps.mask = "00000";
        steps.range = T("0 to 65535");
        steps.runsAs = u16Runs(0, 65535);
        pg.rows.push_back(configNumber("Pedometer Steps per Hour", "System", "steps_per_hour", steps,
            T("Steps the emulated pedometer reports each hour (Play Coins, walking games). A types an exact value")));
        // Only the two clocks the core has: any other value stops the core when the game boots
        // (UNREACHABLE in shared_page.cpp), so a stored one is never offered as a choice and the
        // row shows the default's.
        pg.rows.push_back(configChoice("Clock", "System", "init_clock",
            {{"Device Clock", "0"}, {"Simulated Clock", "1"}},
            T("The 3DS clock follows the device, or starts at the Simulated Clock time below"),
            Apply::Restart, nullptr, false, "0"));
        pg.rows.push_back(configNumber("Simulated Clock", "System", "init_time", clockSpec(),
            T("Start time of the Simulated Clock (UTC); Left/Right step a day. A edits it: Left/Right pick a digit, Up/Down change it"),
            Apply::Restart));
        pg.rows.push_back(configToggle("Allow Apps to Change Plugin Loader", "System", "allow_plugin_loader",
            T("Let homebrew turn the 3GX plugin loader on or off"), Apply::Live, "true"));
        // Auto takes the first real device the core has (Cubeb here).
        pg.rows.push_back(configChoice("Microphone", "Audio", "input_type",
            {{"Auto (device microphone)", "0"}, {"None", "1"}, {"Static Noise", "2"}},
            T("What the 3DS microphone hears: the device microphone, silence, or noise (for games you blow into)"),
            Apply::Live, nullptr, true, "0"));
        pg.rows.push_back(configToggle("Headphones Plugged In", "Audio", "simulate_headphones_plugged",
            T("Tell the game headphones are connected"), Apply::Live, "false"));
        restartRows(pg);
    }

    // ---- GammaOS Tweaks ----
    // Frontend props, read before the game starts (main.cpp: azn_set_tweaks and azn_set_tweak,
    // the DRM native output, the loading screen) through the per-game override layer.
    {
        Page& pg = mPages[kPageAdvTweaks];
        pg.title = "GammaOS Tweaks";
        const std::vector<Choice> offOn = {{"Off", "0"}, {"On", "1"}};
        pg.rows.push_back(propChoice("GammaOS Tweaks", "persist.gammaos.azahar_nano.tweaks", "1", offOn,
            T("Master switch for the tweaks below, the native output size and compressed panel buffers. Off runs the stock Azahar paths (slower)"),
            nullptr, Apply::Launch));
        pg.rows.push_back(propChoice("Vertex Depth", "persist.gammaos.azahar_nano.vertex_depth", "1", offOn,
            T("Vulkan: depth from the vertex shader so the GPU keeps early depth testing. Has its own shader cache files. Needs GammaOS Tweaks"),
            nullptr, Apply::Launch));
        pg.rows.push_back(propChoice("JIT Warm-up", "persist.gammaos.azahar_nano.jit_warmup", "1", offOn,
            T("Compile the game code the CPU JIT saw last time before the first frame (fewer early hitches). Needs GammaOS Tweaks"),
            nullptr, Apply::Launch));
        pg.rows.push_back(propChoice("Hardware Scissor", "persist.gammaos.azahar_nano.hw_scissor", "1", offOn,
            T("Vulkan: clip with the GPU scissor instead of a shader discard. Has its own shader cache files. Needs GammaOS Tweaks"),
            nullptr, Apply::Launch));
        pg.rows.push_back(propChoice("Fold Clears", "persist.gammaos.azahar_nano.fold_clears", "1", offOn,
            T("Vulkan: merge surface clears into the next render pass (less memory traffic). Needs GammaOS Tweaks"),
            nullptr, Apply::Launch));
        pg.rows.push_back(propChoice("Render Pass Clears", "persist.gammaos.azahar_nano.rp_clears", "1", offOn,
            T("Vulkan: clear whole surfaces inside a render pass (faster on tile based GPUs). Needs GammaOS Tweaks"),
            nullptr, Apply::Launch));
        pg.rows.push_back(propChoice("Shader Loading Screen", "persist.gammaos.azahar_nano.loading_screen", "1",
            offOn, T("Show the progress screen while a game's saved shaders are prepared at start"),
            nullptr, Apply::Launch));
    }
}

// ---- the cheats ----

void Overlay::readCheats() {
    mCheats.clear();
    if (!mA.cheatCount) return;
    const int count = mA.cheatCount();
    const int customCount = mA.cheatCustomCount ? std::min(mA.cheatCustomCount(), count) : 0;
    mCheats.reserve((size_t)std::max(0, count));
    for (int i = 0; i < count; i++) {
        CheatEntry e;
        if (!mA.cheatGet || !mA.cheatGet(i, &e.name, &e.comments, &e.enabled)) {
            e.name.clear();
        }
        e.custom = i < customCount;
        mCheats.push_back(std::move(e));
    }
}

// The cheats the Show filter and the search keep, one Off / On row each (the core's index in the
// row's change). The search matches a part of the name in any case.
void Overlay::cheatRows(std::vector<Row>& rows, const std::string& filter) {
    const std::string q = lowerCase(filter);
    for (int i = 0; i < (int)mCheats.size(); i++) {
        const CheatEntry& e = mCheats[i];
        if (e.name.empty()) continue;
        if (mCheatShow == 1 && !e.enabled) continue;
        if (mCheatShow == 2 && e.enabled) continue;
        if (mCheatShow == 3 && e.custom) continue;
        if (mCheatShow == 4 && !e.custom) continue;
        if (!q.empty() && lowerCase(e.name).find(q) == std::string::npos) continue;
        Row c;
        c.label = e.custom ? F("%s (custom)", e.name.c_str()) : e.name;
        c.raw = true;
        c.kind = ROW_CHOICE;
        c.choices = {{"Off", "0"}, {"On", "1"}};
        c.sel = e.enabled ? 1 : 0;
        std::string hint;
        for (char ch : e.comments) hint += ch == '\n' ? ' ' : ch;
        c.hint = hint.empty() ? std::string(T("A turns the cheat on or off; ZL and ZR skip ten rows")) : hint;
        c.change = [this, i](int sel) {
            if (i < (int)mCheats.size()) mCheats[i].enabled = sel == 1;
            if (mA.cheatSetEnabled) mA.cheatSetEnabled(i, sel == 1);
            mCheatsDirty = true;
            // the top page's count of the cheats on
            for (Row& t : mPages[kPageTop].rows) {
                if (t.label != "Cheats") continue;
                int on = 0;
                for (const CheatEntry& x : mCheats) on += x.enabled ? 1 : 0;
                t.text = on ? F("%d on", on) : std::string();
            }
        };
        rows.push_back(c);
    }
}

void Overlay::buildCheatPages(bool reread) {
    if (reread) readCheats();
    Page& pg = mPages[kPageCheats];
    pg = Page();
    pg.title = "Cheats";
    Page& rm = mPages[kPageCheatRemove];
    rm = Page();
    rm.title = "Remove Custom Cheat";
    if (!mA.cheatCount) return;
    int customCount = 0;
    for (const CheatEntry& e : mCheats) customCount += e.custom ? 1 : 0;

    // the search first (melonds-nano's): A opens the keyboard, the list filters as letters
    // are typed, the search stays on the page until Clear search
    Row r;
    r.label = "Search";
    r.text = mCheatFilter;
    r.valueShare = 0.62f;
    r.hint = mCheatFilter.empty() ? std::string(T("Type part of a cheat name to filter the list"))
                                  : std::string(T("Filtering by name; Clear search shows them all again"));
    r.activate = [this] { openKeyboard(KbSearch, mCheatFilter); };
    pg.rows.push_back(r);
    if (!mCheatFilter.empty()) {
        r = Row();
        r.label = "Clear search";
        r.hint = T("Show every cheat again");
        r.activate = [this] {
            // (the page is made again after this row's press: the row is part of it)
            mCheatFilter.clear();
            mViews[kPageCheats].focus = 0;
            mRebuildCheats = true;
        };
        pg.rows.push_back(r);
    }

    r = Row();
    r.label = "Show";
    r.kind = ROW_CHOICE;
    r.choices = {{"All", "0"}, {"Enabled", "1"}, {"Disabled", "2"}, {"Built-in", "3"}, {"Custom", "4"}};
    r.sel = mCheatShow;
    r.hint = T("Which cheats the list shows");
    r.change = [this](int i) {
        mCheatShow = i;
        mRebuildCheats = true;
    };
    pg.rows.push_back(r);

    r = Row();
    r.label = "Add Custom Cheat";
    r.hint = T("Type a name, then the code as pairs of 8 hex digits; it is kept in your custom cheat file");
    r.activate = [this] { openKeyboard(KbCheatName, ""); };
    pg.rows.push_back(r);

    if (customCount > 0) {
        r = Row();
        r.label = "Remove Custom Cheat";
        r.kind = ROW_PAGE;
        r.page = kPageCheatRemove;
        r.hint = T("Delete one of your own cheats from the custom file");
        pg.rows.push_back(r);
    }

    r = Row();
    r.label = "Cheat files";
    r.kind = ROW_INFO;
    r.hint = mA.cheatFilesHint ? mA.cheatFilesHint() : std::string();
    pg.rows.push_back(r);

    const size_t before = pg.rows.size();
    cheatRows(pg.rows, mCheatFilter);
    if (pg.rows.size() == before) {
        r = Row();
        r.kind = ROW_INFO;
        r.label = mCheats.empty() ? "No cheats for this game" : "No cheat matches";
        r.hint = mCheats.empty() ? std::string(T("Add your own above, or drop a file in the custom cheat folder"))
                                 : std::string(T("Change the search or the Show filter"));
        pg.rows.push_back(r);
    }
    for (int i = 0; i < (int)mCheats.size(); i++) {
        const CheatEntry& e = mCheats[i];
        if (!e.custom || e.name.empty()) continue;
        Row d;
        d.label = e.name;
        d.raw = true;
        std::string hint;
        for (char ch : e.comments) hint += ch == '\n' ? ' ' : ch;
        d.hint = hint.empty() ? std::string(T("Remove this cheat from your custom file")) : hint;
        const int customIndex = i;
        const std::string name = e.name;
        d.activate = [this, customIndex, name] {
            openConfirm(F("Remove %s?", name.c_str()), true, "Yes, remove it", T("Delete it from your custom cheat file"),
                        [this, customIndex, name] {
                            if (mA.cheatRemoveCustom && mA.cheatRemoveCustom(customIndex)) {
                                toast(F("Removed %s", name.c_str()));
                            } else {
                                toast(F("Could not remove %s", name.c_str()));
                            }
                        });
        };
        rm.rows.push_back(d);
    }
    if (rm.rows.empty()) {
        Row d;
        d.label = "No custom cheats";
        d.kind = ROW_INFO;
        rm.rows.push_back(d);
    }
    for (int p : {kPageCheats, kPageCheatRemove}) {
        mViews[p].focus = std::clamp(mViews[p].focus, 0, std::max(0, (int)mPages[p].rows.size() - 1));
        keepInView(p);
    }
}

// ---- the keyboard page: a field on the drawer, the keys on the lower panel ----

void Overlay::openKeyboard(KbPurpose purpose, const std::string& text) {
    mKbPurpose = purpose;
    mKbField.Wipe();
    mKbField.Text = text;
    mKbField.MaxBytes = purpose == KbCheatCode ? 400 : purpose == KbUserName ? 40 : 64;
    mKbField.Caret = (int)mKbField.Text.size();
    mKb.Reset();
    mPrevBottomDown = false;
    buildKeyboardPage();
    enter(kPageKeyboard);
}

void Overlay::buildKeyboardPage() {
    Page& pg = mPages[kPageKeyboard];
    pg = Page();
    static const char* const kTitles[4] = {"Search cheats", "New cheat name", "Cheat code", "User name"};
    pg.title = kTitles[mKbPurpose];
    Row f;
    f.kind = ROW_FIELD;
    f.label = mKbPurpose == KbSearch ? "Search" : mKbPurpose == KbCheatCode ? "Code" : "Name";
    f.text = mKbField.Text;
    f.caret = mKbField.Caret;
    f.valueShare = 0.66f;
    f.choices = {{mKbPurpose == KbSearch ? "Part of a name" : mKbPurpose == KbCheatCode ? "D3000000 14000000" : "Type here", ""}};
    pg.rows.push_back(f);
    if (mKbPurpose == KbSearch) {
        // what the search finds so far, live
        if (mKbField.Text.empty()) {
            Row h;
            h.kind = ROW_INFO;
            h.label = "Type part of a name";
            pg.rows.push_back(h);
        } else {
            const size_t before = pg.rows.size();
            cheatRows(pg.rows, mKbField.Text);
            if (pg.rows.size() == before) {
                Row none;
                none.kind = ROW_INFO;
                none.label = "No cheat matches";
                pg.rows.push_back(none);
            }
        }
    } else if (mKbPurpose == KbCheatCode) {
        Row h;
        h.kind = ROW_INFO;
        h.label = "Pairs of 8 hex digits";
        pg.rows.push_back(h);
    } else if (mKbPurpose == KbUserName) {
        Row h;
        h.kind = ROW_INFO;
        h.label = "At most 10 characters";
        pg.rows.push_back(h);
    }
}

void Overlay::keyboardResult(MenuKeyboard::Result r) {
    switch (r) {
    case MenuKeyboard::Result::Edited:
        buildKeyboardPage();
        break;
    case MenuKeyboard::Result::Cancel:
        if (mKbPurpose == KbSearch) {
            // (Cancel keeps the search as typed, as melonds-nano's search does)
            mCheatFilter = mKbField.Text;
            buildCheatPages(false);
        }
        back();
        break;
    case MenuKeyboard::Result::Action: {
        const std::string text = mKbField.Text;
        if (mKbPurpose == KbSearch) {
            mCheatFilter = text;
            buildCheatPages(false);
            back();
        } else if (mKbPurpose == KbCheatName) {
            if (trimmed(text).empty()) {
                toast("Not added: the cheat needs a name");
                back();
                break;
            }
            mNewCheatName = trimmed(text);
            // the code next, on the same page
            mKbPurpose = KbCheatCode;
            mKbField.Wipe();
            mKbField.MaxBytes = 400;
            mKb.Reset();
            buildKeyboardPage();
        } else if (mKbPurpose == KbCheatCode) {
            std::string err;
            if (mA.cheatAddCustom && mA.cheatAddCustom(mNewCheatName, text, &err)) {
                toast(F("Added %s", mNewCheatName.c_str()));
            } else {
                toast(F("Not added: %s", err.empty() ? T("no cheat support") : err.c_str()));
            }
            buildCheatPages(true);
            back();
        } else if (mKbPurpose == KbUserName) {
            size_t a = text.find_first_not_of(' ');
            size_t b = text.find_last_not_of(' ');
            std::string t = a == std::string::npos ? std::string() : text.substr(a, b - a + 1);
            // 10 code points, never split inside a UTF-8 sequence
            size_t cps = 0, cut = t.size();
            for (size_t i = 0; i < t.size(); i++) {
                if (((unsigned char)t[i] & 0xC0) == 0x80) continue;
                if (cps == 10) { cut = i; break; }
                cps++;
            }
            const bool shortened = cut < t.size();
            if (shortened) t.resize(cut);
            if (mA.setProp) mA.setProp("persist.gammaos.azahar_nano.username", t.c_str());
            // (applies when the game restarts, said with the message that fits)
            applyNote(Apply::Restart);
            if (shortened) toast("Name shortened to 10 characters");
            else if (t.empty()) toast("User name back to the default");
            back();
            refreshPages();
        }
        break;
    }
    default:
        break;
    }
}

// ---- the questions ----

void Overlay::openConfirm(const std::string& question, bool rawQuestion, const std::string& yesLabel,
                          const std::string& detail, std::function<void()> onYes) {
    Page& pg = mPages[kPageConfirm];
    pg = Page();
    pg.title = question;
    pg.rawTitle = rawQuestion;
    // (melonds-nano's: No first, the focus on it)
    Row no;
    no.label = "No";
    no.hint = detail;
    no.activate = [this] { back(); };
    pg.rows.push_back(no);
    Row yes;
    yes.label = yesLabel;
    yes.hint = detail;
    yes.activate = [this, onYes] {
        if (onYes) onYes();
        // (every row read again and back to the page that asked, after this press)
        mAfterConfirm = true;
    };
    pg.rows.push_back(yes);
    mViews[kPageConfirm] = View();
    enter(kPageConfirm);
}

void Overlay::createPerGameOverride() {
    // The snapshot reads the global properties and config.ini itself (never the
    // override); from here on every change this menu makes lands in the file. A config key
    // takes the value this game runs with: config.ini's, or the core's default when the file
    // leaves the key empty (an empty line would mean "not set", and the game would follow
    // later global changes of it). An older core reports no defaults: empty lines, as before.
    const bool ok = settings::create(mPropKeys, mConfigKeys, [this](const char* sec, const char* key) {
        std::string v = mA.getGlobalConfig ? mA.getGlobalConfig(sec, key) : std::string();
        if (v.empty() && mA.getConfigDefault) v = mA.getConfigDefault(sec, key);
        return v;
    });
    if (!ok) {
        toast("Could not create the override");
        return;
    }
    if (mA.overrideChanged) mA.overrideChanged();
    toast("Per-game override created");
}

void Overlay::deletePerGameOverride() {
    if (!settings::remove()) {
        toast("Could not delete the override");
        return;
    }
    if (mA.overrideChanged) mA.overrideChanged();
    toast("Per-game override deleted");
}

// Reset to Defaults (the top page's row, after its question): each setting the pages collected
// is written back to its default where the menu writes now (main.cpp says what that is: the
// system image's value of a property, the frontend's seed or the core's default of a config.ini
// key) and applied the way its row applies a change. The console's user and the GPU driver stay.
void Overlay::resetSettings() {
    static const char* const kKept[] = {"gpu_driver", "username", "birth_month", "birth_day"};
    bool restart = false, launch = false;
    int changed = 0;
    std::vector<std::string> seen;
    for (const std::string& key : mPropKeys) {
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
        seen.push_back(key);
        if (std::find_if(std::begin(kKept), std::end(kKept), [&](const char* k) { return key == k; }) != std::end(kKept))
            continue;
        const std::string full = std::string(settings::kPrefix) + key;
        const std::string want = mA.resetPropValue(full.c_str());
        const std::string had = mA.getProp ? mA.getProp(full.c_str(), "") : "";
        if (had == want) continue;
        if (mA.setProp) mA.setProp(full.c_str(), want.c_str());
        changed++;
        const auto it = mKeyApply.find(key);
        if (it == mKeyApply.end()) continue;
        if (it->second.onChange) it->second.onChange(want.empty() ? it->second.def : want);
        restart |= it->second.apply == Apply::Restart;
        launch |= it->second.apply == Apply::Launch;
    }
    std::vector<std::pair<std::string, std::string>> seenConfig;
    for (const auto& [sec, key] : mConfigKeys) {
        if (std::find(seenConfig.begin(), seenConfig.end(), std::make_pair(sec, key)) != seenConfig.end()) continue;
        seenConfig.emplace_back(sec, key);
        const std::string want = mA.resetConfigValue(sec.c_str(), key.c_str());
        const std::string had = mA.getConfig ? mA.getConfig(sec.c_str(), key.c_str()) : "";
        if (had == want) continue;
        if (mA.setConfig) mA.setConfig(sec.c_str(), key.c_str(), want.c_str());
        changed++;
        const auto it = mKeyApply.find(sec + "/" + key);
        if (it == mKeyApply.end()) continue;
        restart |= it->second.apply == Apply::Restart;
        launch |= it->second.apply == Apply::Launch;
    }
    ALOGI("menu: reset to defaults (%s): %d settings changed",
          settings::overrideActive() ? "this game's override" : "the global settings", changed);
    if (!changed) {
        toast("The settings already are at their defaults");
        return;
    }
    // what the frontend keeps live, again from the settings now (the button table, the lid, the
    // stick, the screen shaders and AA, Dynamic Resolution, the fast forward speed), and the core
    // reloads its own
    if (mA.overrideChanged) mA.overrideChanged();
    else if (mA.reloadSettings) mA.reloadSettings();
    if (mA.padMapChanged) mA.padMapChanged();
    if (restart && mA.restartGame) {
        mRestartPending = true;
        toast("Settings reset; some apply when the game restarts");
    } else if (restart || launch) {
        toast("Settings reset; some apply at the next launch");
    } else {
        toast("Settings reset to defaults");
    }
    mRefreshPages = true;
}

// ---- the digit editor ----

// The digit editor opens on the row's value (brought into range) with the cursor on the first
// digit. A template without digits opens nothing.
void Overlay::beginEdit(int page, int rowIndex) {
    if (page < 0 || page >= (int)mPages.size() || rowIndex < 0 ||
        rowIndex >= (int)mPages[page].rows.size()) {
        return;
    }
    const Row& row = mPages[page].rows[rowIndex];
    if (!row.num.toText) return;
    NumberEdit e;
    e.page = page;
    e.row = rowIndex;
    e.text = row.num.toText(std::clamp(row.num.value, row.num.min, row.num.max));
    e.original = e.text;
    e.pos = 0;
    while (e.pos < (int)e.text.size() && !isdigit((unsigned char)e.text[e.pos])) e.pos++;
    if (e.pos >= (int)e.text.size()) return;
    e.active = true;
    mEdit = e;
    mHelpT = 0;
}

// One press in the digit editor: Left/Right move to the previous or next digit, Up/Down change
// the digit under the cursor (0 to 9, wrapping), A sets the value (clamped into the row's range,
// unchanged text writes nothing), B cancels. A text the row cannot read keeps the editor open
// with the reason in a message.
void Overlay::editKey(uint32_t key) {
    if (mEdit.page < 0 || mEdit.page >= (int)mPages.size() || mEdit.row < 0 ||
        mEdit.row >= (int)mPages[mEdit.page].rows.size() || mEdit.pos < 0 ||
        mEdit.pos >= (int)mEdit.text.size()) {
        mEdit = NumberEdit();
        return;
    }
    Row& row = mPages[mEdit.page].rows[mEdit.row];
    const auto digit = [&](int i) {
        return i >= 0 && i < (int)mEdit.text.size() && isdigit((unsigned char)mEdit.text[i]);
    };
    char& c = mEdit.text[mEdit.pos];
    switch (key) {
    case kKeyLeft:
        for (int i = mEdit.pos - 1; i >= 0; i--) {
            if (digit(i)) { mEdit.pos = i; break; }
        }
        break;
    case kKeyRight:
        for (int i = mEdit.pos + 1; i < (int)mEdit.text.size(); i++) {
            if (digit(i)) { mEdit.pos = i; break; }
        }
        break;
    case kKeyUp:
        c = c == '9' ? '0' : (char)(c + 1);
        break;
    case kKeyDown:
        c = c == '0' ? '9' : (char)(c - 1);
        break;
    case kKeyA: {
        if (mEdit.text == mEdit.original && !row.num.outOfRange) {
            // The value as it was (the Simulated Clock's default keeps its seconds).
            mEdit = NumberEdit();
            break;
        }
        double v = 0;
        std::string err;
        if (!row.num.fromText || !row.num.fromText(mEdit.text, &v, &err)) {
            toast(err.empty() ? std::string(T("Not a value this setting takes")) : err);   // stays in the editor
            break;
        }
        const double set = std::clamp(v, row.num.min, row.num.max);
        const bool limited = !sameNumber(set, v);
        const bool changed = !sameNumber(set, row.num.value);
        mEdit = NumberEdit();
        const std::string shown = row.num.label ? row.num.label(set) : numberText(set, row.num.decimals);
        if (changed && row.setNumber) row.setNumber(set);
        if (limited) {
            toast(v > set ? F("Set to %s, the highest value", shown.c_str()) : F("Set to %s, the lowest value", shown.c_str()));
        }
        break;
    }
    case kKeyB:
        mEdit = NumberEdit();
        break;
    default:
        break;   // ZL/ZR and the rest do nothing while editing
    }
}

std::string Overlay::editHint() const {
    std::string range;
    if (mEdit.page >= 0 && mEdit.page < (int)mPages.size() && mEdit.row >= 0 &&
        mEdit.row < (int)mPages[mEdit.page].rows.size()) {
        range = mPages[mEdit.page].rows[mEdit.row].num.range;
    }
    const std::string h = T("Up/Down change the digit, Left/Right move to the next one, A sets it, B cancels");
    return range.empty() ? h : h + " (" + range + ")";
}

void Overlay::scanGpuDrivers() {
    mDrivers.clear();
    mDrivers.push_back("");
    mDrivers.push_back("system");
    for (const auto& n : gpudrv::allPackages(mDataDir)) mDrivers.push_back(n);
    mDriverZips = gpudrv::listZips(mDataDir);
}

} // namespace azahar_nano
