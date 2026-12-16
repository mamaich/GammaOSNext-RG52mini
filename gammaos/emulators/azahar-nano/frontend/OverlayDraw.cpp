// The in-game menu's drawing (Overlay.h): both panels' draw lists for a frame, in the pico
// design units. Ported from melonds-nano's IngameMenu drawing (DrawDrawer, DrawRows,
// DrawBottom, DrawSlots, DrawToast, DrawHints): the same layout, the same constants, so the two
// menus put the same things in the same places. What only this menu has: the number editor in
// its row, the help card of the focused row on the lower panel, and the hints and messages on
// the drawer itself on a device with one panel (the pico's own places for them).
#define LOG_TAG "azahar-nano"

#include "Overlay.h"
#include "OverlayInternal.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <algorithm>
#include <cmath>

#include <log/log.h>

#include "MenuLang.h"

namespace azahar_nano {

using MenuLang::F;
using MenuLang::T;
using namespace MenuStyle;
using namespace ovl;

namespace {

// the rows cascading in on the open: each 0.035 s after the one above, 0.2 s
// long, from 26 units to the right, while the open is younger than 0.6 s
constexpr float kCascadeStep = 0.035f, kCascadeS = 0.2f, kCascadeDx = 26.0f, kCascadeUntil = 0.6f;
// the message: in over 0.18 s rising 10 units, out from 1.9 s to 2.2 s
constexpr float kToastIn = 0.18f, kToastHold = 1.9f, kToastOut = 0.3f, kToastRise = 10.0f;
// the layout (units; the pico's)
constexpr float kRowX = 18.0f, kRowPad = 14.0f, kRowH = 44.0f, kIconSize = 22.0f;
constexpr float kListTop = RowY0;
// the cards' dark blue (MenuKeyboard's)
constexpr uint32_t kDark = 0x0B1D42;

constexpr float A256(int v) { return (float)v / 256.0f; }

// the text in lines of at most maxW units: whole words where they fit, a word wider than a line
// (a path) cut between its letters, and text that does not part its words with spaces (Chinese,
// Japanese) broken between any two letters; at most maxLines, the last one ending in an ellipsis
// when the text goes on
std::vector<std::string> wrapText(const MenuDrawList& L, MenuFont font, const std::string& text, float maxW, int maxLines) {
    auto cpLen = [&](size_t i) {
        const unsigned char c = (unsigned char)text[i];
        const size_t n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        return std::min(n, text.size() - i);
    };
    // a letter of a script written without spaces between words (CJK; not Hangul, which has them)
    auto unspaced = [&](size_t i, size_t n) {
        if (n < 3) return false;
        const unsigned char c = (unsigned char)text[i], d = (unsigned char)text[i + 1];
        if (c == 0xE2 || c == 0xEF) return false;           // punctuation, symbols, presentation forms
        if (c == 0xEA && d >= 0xB0) return false;           // Hangul syllables
        if (c == 0xEB || c == 0xEC || (c == 0xED && d < 0x9F)) return false;
        return true;
    };
    std::vector<std::string> pieces;
    {
        std::string cur;
        for (size_t i = 0; i < text.size();) {
            const size_t n = cpLen(i);
            if (unspaced(i, n)) {
                if (!cur.empty()) pieces.push_back(cur);
                cur.clear();
                pieces.push_back(text.substr(i, n));
            } else {
                cur += text.substr(i, n);
                if (text[i] == ' ') {
                    pieces.push_back(cur);
                    cur.clear();
                }
            }
            i += n;
        }
        if (!cur.empty()) pieces.push_back(cur);
    }
    auto width = [&](const std::string& s) {
        std::string b = s;
        while (!b.empty() && b.back() == ' ') b.pop_back();
        return L.TextW(font, b.c_str());
    };
    std::vector<std::string> lines;
    std::string line;
    bool more = false;
    auto flush = [&]() {
        while (!line.empty() && line.back() == ' ') line.pop_back();
        if (!line.empty()) lines.push_back(line);
        line.clear();
    };
    for (size_t k = 0; k < pieces.size(); k++) {
        const std::string& p = pieces[k];
        if ((int)lines.size() >= maxLines) {
            more = true;
            break;
        }
        if (width(line + p) <= maxW) {
            line += p;
            continue;
        }
        flush();
        if (width(p) <= maxW) {
            line = p;
            continue;
        }
        // a piece wider than a line, by its letters
        std::string chunk;
        for (size_t i = 0; i < p.size();) {
            const unsigned char c = (unsigned char)p[i];
            const size_t n = std::min<size_t>(c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4, p.size() - i);
            const std::string cp = p.substr(i, n);
            if (!chunk.empty() && width(chunk + cp) > maxW) {
                lines.push_back(chunk);
                chunk.clear();
            }
            chunk += cp;
            i += n;
        }
        line = chunk;
    }
    if (!more) flush();
    if ((int)lines.size() > maxLines) {
        lines.resize((size_t)maxLines);
        more = true;
    }
    if (more && !lines.empty()) lines.back() = L.Fit(font, (lines.back() + " \xE2\x80\xA6").c_str(), maxW);
    return lines;
}

}

int Overlay::colour() const {
    if (mColourForced >= 0) return mColourForced;
    const std::string v = mA.getProp ? mA.getProp("persist.gammaos.azahar_nano.menu_colour", "0") : "0";
    return std::clamp(atoi(v.c_str()), 0, NumColours - 1);
}

uint32_t Overlay::accentRgb() const {
    return MenuStyle::Accent(mColourNow);
}

void Overlay::drawRows(MenuDrawList& L, int pageId, const std::vector<Row>& rows, const View& v, float dx, float alpha,
                       float drawerX, float pwu, bool current) {
    const uint32_t accent = accentRgb();
    const float rowX = drawerX + kRowX + dx;
    const float rowW = pwu - 2 * kRowX;
    const float rowRight = rowX + rowW;
    const bool icons = pageId == kPageTop;
    const int n = (int)rows.size();
    const int first = (int)v.scroll;
    const float ph = kRowH;

    // the focus: a wash fading to the right and a bar on the left edge
    if (current && v.focus >= 0 && v.focus < n) {
        const float y = kListTop + v.focusY - v.scroll * RowPitch;
        if (y + ph * 0.5f >= kListTop && y + ph * 0.5f <= listBottom()) {
            const float h = ph - L.FromPx(std::max(1, L.Px(2.0f)));
            L.FillFade(rowX, y, rowW * 0.86f, h, accent, A256(41) * alpha, A256(6) * alpha);
            L.FillFade(rowX + rowW * 0.86f, y, rowW * 0.14f, h, accent, A256(6) * alpha, 0.0f);
            const float barW = std::max(2.5f, L.FromPx(2));
            L.Fill(rowX, y + 9.0f, barW, ph - 20.0f, accent, alpha);
        }
    }
    for (int i = 0; i < n; i++) {
        const Row& r = rows[i];
        const float yy = kListTop + ((float)i - v.scroll) * RowPitch;
        const float centre = yy + ph * 0.5f;
        if (centre < kListTop || centre > listBottom()) continue;   // culled by the centre, as the pico does
        float a = alpha, cx = 0;
        // the open's cascade
        if (current && mShowTime < kCascadeUntil && mState != StHiding) {
            const float start = kCascadeStep * (float)(i - first);
            const float e = MenuAnim::Ease((mShowTime - start) / kCascadeS);
            cx = kCascadeDx * (1.0f - e);
            a *= e;
        }
        if (a <= 0.003f) continue;
        const bool focused = current && i == v.focus;
        const uint32_t ink = focused ? Ink : Muted;
        float x = rowX + kRowPad + cx;
        if (icons && r.icon != MenuIcon::Count) {
            L.Icon(r.icon, x, yy + (ph - kIconSize) * 0.5f, focused ? accent : Muted, a);
            x += kIconSize + kRowPad;
        }
        const float right = rowRight + cx;

        // the value side: at most 55 % of the row (less the arrows; a row with long values may
        // take more, Row::valueShare), and the label gets what the value leaves free
        const char* label = r.raw ? r.label.c_str() : T(r.label);
        const bool editing = current && mEdit.active && mEdit.page == pageId && mEdit.row == i;
        std::string value;
        if (r.kind == ROW_CHOICE && !r.choices.empty()) {
            const Choice& c = r.choices[std::clamp(r.sel, 0, (int)r.choices.size() - 1)];
            value = r.rawChoices ? c.label : std::string(T(c.label));
        } else if (r.kind == ROW_NUMBER) {
            value = numberValue(r.num);
        } else {
            value = r.rawText ? r.text : std::string(T(r.text));
        }
        const bool changeable = (r.kind == ROW_CHOICE && r.change) || (r.kind == ROW_NUMBER && r.setNumber) || r.slotRow;
        const bool arrows = focused && changeable && !editing;
        const float chevW = L.IconW(MenuIcon::Chev);
        const float maxValue = rowW * r.valueShare - (arrows ? 2.0f * chevW + 12.0f : 0.0f);
        // the focused row runs a label or a value that does not fit on the title's ticker (from
        // its start again whenever the focus moves); every other row cuts them with an ellipsis
        const bool tick = focused && current;
        const bool valueTicks = tick && !editing && !value.empty() && L.TextW(MenuFont::Value, value.c_str()) > maxValue;
        if (!value.empty() && !valueTicks) value = L.Fit(MenuFont::Value, value.c_str(), maxValue);
        float room = 40.0f;
        if (r.kind == ROW_FIELD)
            room = rowW * r.valueShare + 14.0f;
        else if (editing)
            room = L.TextW(MenuFont::Value, mEdit.text.c_str()) + 40.0f;
        else if (!value.empty())
            room = (valueTicks ? maxValue : L.TextW(MenuFont::Value, value.c_str())) + 28.0f +
                   (arrows ? 2.0f * chevW + 12.0f : 0.0f) + (r.kind == ROW_PAGE ? chevW + 6.0f : 0.0f);
        else if (r.kind == ROW_PAGE)
            room = chevW + 16.0f;
        const float labelW = std::max(20.0f, right - x - room);
        const MenuFont labelFont = focused ? MenuFont::RowFocus : MenuFont::Row;
        if (tick && r.kind != ROW_FIELD)
            L.TickerText(labelFont, x, yy + ph * 0.63f, labelW, label, ink, r.dim ? a * 0.6f : a, mRowTickerT);
        else
            L.Text(labelFont, x, yy + ph * 0.63f, label, r.dim && !focused ? Muted : ink, r.dim ? a * 0.6f : a,
                   MenuAlign::Start, labelW);
        if (r.kind == ROW_FIELD) {
            // a text field: a box with the text in it and the caret while it is typed into
            const float fw = rowW * r.valueShare, fx = right - kRowPad - fw;
            const float fy = yy + 7.0f, fh = ph - 14.0f;
            L.RoundBox(fx, fy, fw, fh, 6.0f, focused ? accent : Muted, (focused ? 0.16f : 0.10f) * a);
            const float tx = fx + 10.0f, tw = fw - 20.0f;
            const float caretX = r.caret >= 0 ? L.TextW(MenuFont::Value, r.text.substr(0, (size_t)r.caret).c_str()) : 0.0f;
            const float shift = std::max(0.0f, caretX + 4.0f - tw);
            L.Clip(fx + 2.0f, fy, fw - 4.0f, fh);
            if (r.text.empty() && !r.choices.empty())
                L.Text(MenuFont::Value, tx, yy + ph * 0.61f, T(r.choices[0].label), Muted, 0.6f * a);
            else
                L.Text(MenuFont::Value, tx - shift, yy + ph * 0.61f, r.text.c_str(), Ink, a);
            if (r.caret >= 0 && fmodf(mTime, 1.06f) < 0.53f)
                L.Fill(tx - shift + caretX + 1.0f, fy + 6.0f, std::max(2.0f, L.FromPx(2)), fh - 12.0f, accent, a);
            L.Clip(drawerX, kListTop - 8.0f, pwu, listBottom() - kListTop + 8.0f);
            if (i + 1 < n) L.Fill(rowX + kRowPad + cx, yy + ph - L.FromPx(1), rowW - kRowPad, L.FromPx(1), Muted, A256(36) * a);
            continue;
        }
        float textRight = right - kRowPad;
        if (editing) {
            // the digit editor: the template with the digit under the cursor lit
            const std::string pre = mEdit.text.substr(0, (size_t)mEdit.pos);
            const std::string cur = mEdit.text.substr((size_t)mEdit.pos, 1);
            const std::string post = mEdit.text.substr((size_t)mEdit.pos + 1);
            const float wPre = L.TextW(MenuFont::Value, pre.c_str()), wCur = L.TextW(MenuFont::Value, cur.c_str());
            const float wPost = L.TextW(MenuFont::Value, post.c_str());
            float tx = textRight - (wPre + wCur + wPost);
            const float base = yy + ph * 0.61f;
            L.Text(MenuFont::Value, tx, base, pre.c_str(), Ink, a);
            tx += wPre;
            // (the lit box as wide as a digit's widest, the digit in its middle)
            const float boxW = std::max(wCur, L.TextW(MenuFont::Value, "0")) + 6.0f;
            L.RoundBox(tx + wCur * 0.5f - boxW * 0.5f, yy + 9.0f, boxW, ph - 18.0f, 4.0f, accent, 0.92f * a);
            L.Text(MenuFont::Value, tx, base, cur.c_str(), kDark, a);
            L.Text(MenuFont::Value, tx + wCur, base, post.c_str(), Ink, a);
            if (i + 1 < n) L.Fill(rowX + kRowPad + cx, yy + ph - L.FromPx(1), rowW - kRowPad, L.FromPx(1), Muted, A256(36) * a);
            continue;
        }
        if ((focused && changeable) || r.kind == ROW_PAGE) {
            // ">" at the right edge, the value left of it
            const float cw = L.IconW(MenuIcon::Chev);
            L.Icon(MenuIcon::Chev, textRight - cw, yy + (ph - L.IconH(MenuIcon::Chev)) * 0.5f, r.kind == ROW_PAGE ? ink : Ink, a);
            textRight -= cw + 6.0f;
        }
        if (!value.empty()) {
            float va = a, vx = 0;
            if (current && i == mNudgeRow && mNudgeT < 1.0f) {
                const float e = MenuAnim::Ease(mNudgeT);
                vx = (1.0f - e) * 12.0f * (float)mNudgeDir;
                va *= 0.35f + 0.65f * e;
            }
            const float w = valueTicks
                ? L.TickerText(MenuFont::Value, textRight + vx - maxValue, yy + ph * 0.61f, maxValue, value.c_str(),
                               ink, r.dim ? va * 0.7f : va, mRowTickerT)
                : L.Text(MenuFont::Value, textRight + vx, yy + ph * 0.61f, value.c_str(), ink, r.dim ? va * 0.7f : va,
                         MenuAlign::End);
            const float textLeft = textRight - w + vx;
            if (focused && changeable)
                L.Icon(MenuIcon::Back, textLeft - 6.0f - L.IconW(MenuIcon::Back), yy + (ph - L.IconH(MenuIcon::Back)) * 0.5f, Ink, va);
            if (r.percent) {
                // the level bar: 64 units, right end 32 (focused) or 14 units left of the text
                const int pct = atoi(value.c_str());
                const float bw = 64.0f, bh = std::max(2.5f, L.FromPx(2));
                const float bx = textLeft - (focused ? 32.0f : 14.0f) - bw, by = yy + ph * 0.5f - bh * 0.5f;
                L.Fill(bx, by, bw, bh, Muted, A256(70) * a);
                L.Fill(bx, by, bw * (float)std::clamp(pct, 0, 100) / 100.0f, bh, focused ? accent : Muted, a);
            }
        }
        // the separator under the row, but the last
        if (i + 1 < n) L.Fill(rowX + kRowPad + cx, yy + ph - L.FromPx(1), rowW - kRowPad, L.FromPx(1), Muted, A256(36) * a);
    }
}

void Overlay::drawDrawer(MenuDrawList& L) {
    const float pwu = L.Units().DrawerW();
    const float ext = pwu + ShadowW;
    // everything on the drawer slides with it by the same whole pixels
    L.Translate(MenuAnim::DrawerX(mShow, ext));
    const float x0 = 0.0f;
    const uint32_t accent = accentRgb();
    L.Glass(x0, pwu, mColourNow);
    // nothing of the drawer spills over its edge
    L.Clip(x0, 0.0f, pwu, L.Units().H);

    // the brand line, the battery and the time
    L.Icon(MenuIcon::Gamma, x0 + 30.0f, 28.0f, Ink, 1.0f);
    const float bw = L.Text(MenuFont::Brand, x0 + 61.0f, 47.0f, "GammaOS", Ink, 1.0f);
    const float sw = L.Text(MenuFont::Sub, x0 + 61.0f + bw + 7.0f, 47.0f, "Azahar", Muted, 1.0f);
    float clockRight = x0 + pwu - 30.0f;    // (where the battery's figure goes, when there is none)
    if (mBattery >= 0) {
        const std::string pct = std::to_string(mBattery) + "%";
        const float tw = L.Text(MenuFont::Realm, x0 + pwu - 30.0f, 46.0f, pct.c_str(), Ink, 1.0f, MenuAlign::End);
        const float ox = x0 + pwu - 30.0f - tw - 37.0f;
        L.Frame(ox, 34.0f, 25.0f, 11.0f, std::max(1.25f, L.FromPx(1)), Muted, 1.0f);
        L.Fill(ox + 3.0f, 37.0f, 19.0f * (float)std::clamp(mBattery, 0, 100) / 100.0f, 5.0f, mCharging ? accent : Muted, 1.0f);
        L.Fill(ox + 26.0f, 37.0f, 2.0f, 5.0f, Muted, 1.0f);
        clockRight = ox - 14.0f;
    }
    // the time of day, muted, 14 units left of the battery. On a panel where the widest 12 hour
    // time next to the widest battery figure would come closer than 14 units to "Azahar", the
    // 12 hour time goes without its AM / PM (melonds-nano's rule), the same at every hour
    {
        std::string clock = clockText();
        const size_t sp = clock.rfind(' ');
        if (mClock12 && sp != std::string::npos) {
            const float widest = mBattery >= 0 ? x0 + pwu - 30.0f - L.TextW(MenuFont::Realm, "100%") - 37.0f - 14.0f : clockRight;
            if (widest - L.TextW(MenuFont::Realm, "12:00 PM") < x0 + 61.0f + bw + 7.0f + sw + 14.0f) clock.erase(sp);
        }
        L.Text(MenuFont::Realm, clockRight, 46.0f, clock.c_str(), Muted, 1.0f, MenuAlign::End);
    }
    // the system line
    L.Text(MenuFont::Tag13, x0 + 30.0f, 106.0f, "Nintendo 3DS", Muted, 1.0f, MenuAlign::Start, pwu - 60.0f, 2.0f, true);

    // the titles: the page left slides out, the new one in
    const int cur = mStack.back();
    const float k = mChanging ? MenuAnim::Smooth(mChangeT) : 1.0f;
    auto title = [&](int pageId, const std::string& text, float dx, float a, float tickerT) {
        float tx = x0 + 30.0f + dx;
        if (pageId != kPageTop) {
            const float backW = L.IconW(MenuIcon::Back);
            L.Icon(MenuIcon::Back, x0 + 27.0f + dx, 132.5f - L.IconH(MenuIcon::Back) * 0.5f, Ink, a);
            tx += backW + 8.0f;
        }
        const float box = x0 + pwu - 30.0f + dx - tx;
        // wider than its box: on the ticker, inside the box, soft at the edges where text is hidden
        L.TickerText(MenuFont::Title, tx, 143.0f, box, text.c_str(), Ink, a, tickerT);
    };
    if (mChanging) title(mLeftPageId, mLeftTitle, MenuAnim::SlideOut(k, mChangeDir, 40.0f), 1.0f - k, mLeftTickerT);
    title(cur, pageTitle(cur), mChanging ? MenuAnim::SlideIn(k, mChangeDir, 40.0f) : 0.0f, k, mTickerT);

    // the divider
    L.Fill(x0 + 30.0f, 162.0f, pwu - 60.0f, L.FromPx(1), Muted, A256(50));

    // the rows
    L.Clip(x0, kListTop - 8.0f, pwu, listBottom() - kListTop + 8.0f);
    if (mChanging) drawRows(L, mLeftPageId, mLeftPage.rows, mLeftView, MenuAnim::SlideOut(k, mChangeDir, 56.0f), 1.0f - k, x0, pwu, false);
    drawRows(L, cur, mPages[cur].rows, mViews[cur], mChanging ? MenuAnim::SlideIn(k, mChangeDir, 56.0f) : 0.0f, k, x0, pwu, true);
    L.Clip(x0, 0.0f, pwu, L.Units().H);

    // the scroll marks: more above, more below
    const float rowRight = x0 + pwu - kRowX;
    const View& v = mViews[cur];
    if (v.scroll > 0.01f) L.Disc(rowRight - 6.0f, 171.0f, 2.3f, Muted, 0.75f);
    if (v.scroll + (float)mViewRows < (float)mPages[cur].rows.size() - 0.01f)
        L.Disc(rowRight - 6.0f, listBottom() + 6.0f, 2.3f, Muted, 0.75f);
    // one panel only: the messages and the hints on the drawer, where the pico has them
    if (!mHaveBottom) {
        drawToast(L, x0);
        drawHints(L, x0, 1.0f);
    }
    L.NoClip();
    L.Translate(0.0f);
}

void Overlay::drawToast(MenuDrawList& L, float x0) {
    if (mToastText.empty() || mToastT >= kToastHold + kToastOut) return;
    const float e = MenuAnim::Ease(mToastT / kToastIn);
    float a = e;
    if (mToastT > kToastHold) a *= 1.0f - (mToastT - kToastHold) / kToastOut;
    if (a <= 0.0f) return;
    const float y = L.Units().H - 82.0f + kToastRise * (1.0f - e);
    // (a message wider than the panel is cut: the toast is one line)
    const float maxW = (mHaveBottom ? L.Units().W : L.Units().DrawerW()) - 30.0f - 36.0f - 16.0f;
    const std::string text = L.Fit(MenuFont::Info, mToastText.c_str(), maxW);
    const float tw = L.TextW(MenuFont::Info, text.c_str());
    const uint32_t accent = accentRgb();
    L.Pill(x0 + 30.0f, y, tw + 36.0f, 34.0f, accent, A256(46) * a);
    L.Disc(x0 + 30.0f + 17.0f, y + 17.0f, 3.0f, accent, a);
    L.Text(MenuFont::Info, x0 + 30.0f + 28.0f, y + 22.0f, text.c_str(), Ink, a);
}

float Overlay::hint(MenuDrawList& L, float x, const char* key, const char* what, float alpha) {
    const float ring = 16.6f, H = L.Units().H;
    float kw = ring;
    if (strlen(key) == 1) {
        L.IconCentred(MenuIcon::HintRing, x + ring * 0.5f, H - 27.0f, Muted, alpha);
        L.Text(MenuFont::HintKey, x + ring * 0.5f, H - 22.9f, key, Ink, alpha, MenuAlign::Middle);
    } else {
        // Start, Select, ZL / ZR: the word in a pill
        kw = L.TextW(MenuFont::HintKey, key, 0.5f, true) + 12.0f;
        L.Pill(x, H - 35.3f, kw, 16.6f, Muted, 0.28f * alpha);
        L.Text(MenuFont::HintKey, x + 6.0f, H - 22.9f, key, Ink, alpha, MenuAlign::Start, 0, 0.5f, true);
    }
    const float lw = L.Text(MenuFont::Hint, x + kw + 8.0f, H - 22.0f, T(what), Muted, alpha);
    return x + kw + 8.0f + lw + 16.0f;
}

void Overlay::drawHints(MenuDrawList& L, float x0, float alpha) {
    const bool top = mStack.size() <= 1;
    float x = x0 + 30.0f;
    if (!mStack.empty() && mStack.back() == kPageKeyboard) {
        // the keyboard's buttons
        x = hint(L, x, "A", "Type", alpha);
        x = hint(L, x, "B", mKbPurpose == KbSearch ? "Done" : "Delete", alpha);
        x = hint(L, x, "Y", "Shift", alpha);
        x = hint(L, x, "X", "Symbols", alpha);
        if (mKbPurpose != KbSearch) hint(L, x, "Start", mKbPurpose == KbCheatName ? "Next" : "Done", alpha);
        return;
    }
    if (mEdit.active) {
        x = hint(L, x, "A", "Set", alpha);
        hint(L, x, "B", "Cancel", alpha);
        return;
    }
    // (while a row waits for a button no key is the menu's: the row and its help say so)
    if (mCapture.active) return;
    x = hint(L, x, "A", "Select", alpha);
    x = hint(L, x, "B", top ? "Resume" : "Back", alpha);
    {
        // (a row whose binding X takes away)
        const int p = mStack.empty() ? -1 : mStack.back();
        const int fo = p >= 0 ? mViews[p].focus : -1;
        if (p >= 0 && fo >= 0 && fo < (int)mPages[p].rows.size() && mPages[p].rows[fo].clear)
            x = hint(L, x, "X", "Clear", alpha);
    }
    // (a long list: the shoulders jump ten rows)
    if (!mStack.empty() && (int)mPages[mStack.back()].rows.size() > mViewRows * 2 && x + 140.0f < L.Units().W)
        hint(L, x, "ZL ZR", "10 rows", alpha);
}

void Overlay::drawSlots(MenuDrawList& L, float alpha) {
    const float W = L.Units().W;
    // five slots a row, two rows; each picture both panels, top over bottom
    const float aspect = mThumbH > 0 ? (float)mThumbH / (float)mThumbW : 1.5f;
    const float gap = 16.0f, labelH = 30.0f, top = 28.0f, bottomEdge = L.Units().H - 100.0f;
    float cw = (W - 60.0f - 4.0f * gap) / 5.0f;
    float ch = cw * aspect;
    const float maxCh = (bottomEdge - top - gap - 2.0f * labelH) / 2.0f;
    if (ch > maxCh) {
        ch = maxCh;
        cw = ch / aspect;
    }
    const float gridW = 5.0f * cw + 4.0f * gap;
    const float gx = (W - gridW) * 0.5f;
    const uint32_t accent = accentRgb();
    for (int s = 1; s <= kSlots; s++) {
        const int col = (s - 1) % 5, row = (s - 1) / 5;
        const float x = gx + (float)col * (cw + gap);
        const float y = top + (float)row * (ch + labelH + gap);
        SlotInfo& info = mSlotInfo[s];
        // the picture, read the first time it is shown and after the slot changed
        if (info.used && info.thumbWhen != info.when) {
            if (info.image != NoImage) mMenu.RemoveImage(info.image);
            info.image = NoImage;
            info.thumbWhen = info.when;
            const std::string path = mA.statePath ? mA.statePath(s) + ".thumb" : std::string();
            struct stat st {};
            // (a picture older than its state by more than a moment is of another save: none)
            if (!path.empty() && stat(path.c_str(), &st) == 0 && (int64_t)st.st_mtime + 60 >= info.when) {
                if (FILE* f = fopen(path.c_str(), "rb")) {
                    int w = 0, h = 0, mx = 0;
                    if (fscanf(f, "P6 %d %d %d", &w, &h, &mx) == 3 && fgetc(f) != EOF && w > 0 && h > 0 && w <= 1024 &&
                        h <= 1024 && mx == 255) {
                        std::vector<uint8_t> rgb((size_t)w * h * 3), rgba((size_t)w * h * 4, 255);
                        if (fread(rgb.data(), 1, rgb.size(), f) == rgb.size()) {
                            for (size_t i = 0; i < (size_t)w * h; i++) memcpy(&rgba[i * 4], &rgb[i * 3], 3);
                            info.image = mMenu.AddImage(rgba.data(), w, h);
                        }
                    }
                    fclose(f);
                }
            }
        }
        L.Fill(x, y, cw, ch, 0x000000, 0.45f * alpha);
        if (info.used && info.image != NoImage)
            L.Image(info.image, x, y, cw, ch, alpha);
        else
            L.Text(MenuFont::Info, x + cw * 0.5f, y + ch * 0.5f + 5.0f, T(info.used ? "No picture" : "Empty"), Muted, alpha,
                   MenuAlign::Middle, cw - 8.0f);
        const bool sel = s == mSlot;
        L.Frame(x, y, cw, ch, sel ? 2.5f : 1.0f, sel ? accent : Muted, (sel ? 1.0f : 0.5f) * alpha);
        const std::string label = F("Slot %d", s);
        const MenuFont labelFont = sel ? MenuFont::RowFocus : MenuFont::Value;
        const float lw = L.Text(labelFont, x, y + ch + 21.0f, label.c_str(), sel ? Ink : Muted, alpha, MenuAlign::Start, cw);
        if (info.used) {
            // the time it was saved in what the cell has left beside the label
            const float room = cw - lw - 8.0f;
            std::string when = MenuLang::Date("%d %b %H:%M", info.when);
            if (L.TextW(MenuFont::Tag11, when.c_str()) > room) when = MenuLang::Date("%H:%M", info.when);
            if (L.TextW(MenuFont::Tag11, when.c_str()) <= room)
                L.Text(MenuFont::Tag11, x + cw, y + ch + 21.0f, when.c_str(), Muted, alpha, MenuAlign::End);
        }
    }
}

// The focused row's help (azahar-nano's rows say what they do and when a change applies): a card
// on the lower panel above the messages, the row's name over its words, fading in for each new
// row. Not while the slots or the keyboard take the panel.
void Overlay::drawHelp(MenuDrawList& L, float alpha) {
    if (mHelpShown.empty() || mStack.empty() || mStack.back() == kPageKeyboard) return;
    const float a = alpha * MenuAnim::Ease(mHelpT) * (1.0f - MenuAnim::Smooth(mSlotsShown));
    if (a <= 0.003f) return;
    const float W = L.Units().W, H = L.Units().H;
    const float x = 30.0f, w = W - 60.0f, pad = 20.0f;
    // (wrapped once per text and width: the card is drawn every frame it is up)
    if (mHelpLinesFor != mHelpShown || mHelpLinesW != w) {
        mHelpLines = wrapText(L, MenuFont::Info, mHelpShown, w - 2 * pad, 7);
        mHelpLinesFor = mHelpShown;
        mHelpLinesW = w;
    }
    const std::vector<std::string>& lines = mHelpLines;
    if (lines.empty()) return;
    const float lineH = 22.0f;
    const float cardH = 22.0f + 18.0f + 10.0f + lineH * (float)lines.size() + 4.0f;
    const float e = MenuAnim::Ease(mHelpT);
    const float y = H - 100.0f - cardH + kToastRise * (1.0f - e);
    const uint32_t accent = accentRgb();
    L.RoundBox(x, y, w, cardH, 16.0f, kDark, 0.86f * a);
    L.Fill(x + 16.0f, y, w - 32.0f, L.FromPx(1), accent, 0.45f * a);
    // the row's name (the editor's: its row)
    std::string name;
    {
        const int p = mEdit.active ? mEdit.page : mStack.back();
        const int fo = mEdit.active ? mEdit.row : mViews[p].focus;
        if (p >= 0 && p < (int)mPages.size() && fo >= 0 && fo < (int)mPages[p].rows.size()) {
            const Row& r = mPages[p].rows[fo];
            name = r.raw ? r.label : std::string(T(r.label));
        }
    }
    L.Text(MenuFont::Tag13, x + pad, y + 32.0f, name.c_str(), accent, a, MenuAlign::Start, w - 2 * pad, 1.5f, true);
    for (size_t i = 0; i < lines.size(); i++)
        L.Text(MenuFont::Info, x + pad, y + 32.0f + 28.0f + lineH * (float)i, lines[i].c_str(), Ink, 0.92f * a);
}

void Overlay::drawBottom(MenuDrawList& L) {
    const float e = MenuAnim::Ease(mShow);
    // the game dimmed: first in the list, so it goes into the frozen game's own colour
    L.Dim(BottomDim * e);
    // a dark band along the bottom under the messages and the hints, so they read over any game
    L.Scrim(ScrimFrac, ScrimAlpha * e);
    if (mSlotsShown > 0.0f) drawSlots(L, MenuAnim::Smooth(mSlotsShown) * e);
    drawHelp(L, e);
    if (!mStack.empty() && mStack.back() == kPageKeyboard) {
        MenuKeyboard::Labels lab;
        lab.Field = mKbPurpose == KbSearch ? "Search" : mKbPurpose == KbCheatCode ? "Code" : "Name";
        lab.ActionText = mKbPurpose == KbCheatName ? "Next" : mKbPurpose == KbCheatCode ? "Add" : "Done";
        lab.ActionIcon = MenuIcon::Enter;
        lab.Placeholder = mKbPurpose == KbSearch ? "Type a cheat name" : mKbPurpose == KbCheatCode ? "Pairs of 8 hex digits"
                        : mKbPurpose == KbCheatName ? "Type the cheat's name" : "Type your user name";
        // (the keyboard fades in with its page)
        mKb.Draw(L, mKbField, lab, accentRgb(), e * (mChanging ? MenuAnim::Smooth(mChangeT) : 1.0f), mTime);
    }
    drawToast(L, 0.0f);
    drawHints(L, 0.0f, e);
}

// A notice (melonds-nano's progress screens: UnpackScreen, the DSi mode's start): the top panel
// black with a little of the menu's tint falling from its top and the brand, the title in the
// middle, a line under it, the bar (a sweep while the length of the work is unknown) and its
// figures; the bottom panel black with the note and the button hints. With one panel the note
// goes under the bar and the hints to the top panel's bottom.
void Overlay::drawNotice(const Notice& n) {
    MenuDrawList& top = mMenu.List(MenuPanel::Top);
    MenuDrawList& bottom = mMenu.List(MenuPanel::Bottom);
    top.Clear();
    bottom.Clear();
    const uint32_t accent = accentRgb();
    const MenuUnits& u = top.Units();
    const float cx = u.W * 0.5f, textW = u.W - 96.0f;
    top.Fill(0.0f, 0.0f, u.W, u.H, 0x000000, 1.0f);
    top.FillFadeDown(0.0f, 0.0f, u.W, u.H * 0.6f, Recolour(0x10284A, mColourNow), 0.9f, 0.0f);
    top.Icon(MenuIcon::Gamma, 30.0f, 28.0f, Ink, 1.0f);
    const float bw = top.Text(MenuFont::Brand, 61.0f, 47.0f, "GammaOS", Ink, 1.0f);
    top.Text(MenuFont::Sub, 61.0f + bw + 7.0f, 47.0f, "Azahar", Muted, 1.0f);
    const float y = u.H * 0.42f;
    top.Text(MenuFont::Title, cx, y, T(n.title), Ink, 1.0f, MenuAlign::Middle, textW);
    if (!n.line.empty()) top.Text(MenuFont::Info, cx, y + 36.0f, n.line.c_str(), Muted, 1.0f, MenuAlign::Middle, textW);
    const float barW = std::min(u.W * 0.62f, 560.0f), barH = 6.0f;
    const float bx = cx - barW * 0.5f, by = y + 64.0f;
    if (n.frac >= 0.0f || n.sweep >= 0.0f) {
        top.Pill(bx, by, barW, barH, Muted, 0.22f);
        if (n.frac >= 0.0f) {
            if (n.frac > 0.0f) top.Pill(bx, by, std::max(barH, barW * std::min(n.frac, 1.0f)), barH, accent, 1.0f);
        } else {
            // the sweep: a quarter of the track crossing it, cut at its ends
            const float seg = barW * 0.25f;
            const float p = n.sweep - floorf(n.sweep);
            const float x0 = bx + p * (barW + seg) - seg;
            const float a = std::max(x0, bx), b = std::min(x0 + seg, bx + barW);
            if (b - a > barH * 0.5f) top.Pill(a, by, std::max(barH, b - a), barH, accent, 1.0f);
        }
    }
    if (!n.left.empty()) top.Text(MenuFont::Value, bx, by + 32.0f, n.left.c_str(), Muted, 1.0f, MenuAlign::Start);
    if (!n.right.empty()) top.Text(MenuFont::Value, bx + barW, by + 32.0f, n.right.c_str(), Muted, 1.0f, MenuAlign::End);
    MenuDrawList& L = mHaveBottom ? bottom : top;
    if (mHaveBottom) {
        const MenuUnits& b = bottom.Units();
        bottom.Fill(0.0f, 0.0f, b.W, b.H, 0x000000, 1.0f);
    }
    if (!n.note.empty()) {
        // the note in lines, centred on the lower panel (under the figures with one panel)
        const float w = L.Units().W - 64.0f;
        const std::vector<std::string> lines = wrapText(L, MenuFont::Info, n.note, w, 4);
        const float lh = 24.0f;
        float ly = mHaveBottom ? L.Units().H * 0.5f - lh * (float)(lines.size() - 1) * 0.5f + 5.0f : by + 72.0f;
        for (const std::string& l : lines) {
            L.Text(MenuFont::Info, L.Units().W * 0.5f, ly, l.c_str(), Muted, 0.9f, MenuAlign::Middle, w);
            ly += lh;
        }
    }
    if (n.skip) hint(L, 30.0f, "Start", "Skip", 1.0f);
}

void Overlay::draw() {
    MenuDrawList& top = mMenu.List(MenuPanel::Top);
    MenuDrawList& bottom = mMenu.List(MenuPanel::Bottom);
    top.Clear();
    bottom.Clear();
    if (mStack.empty()) return;
    mColourNow = colour();
    // the rows the top panel has room for (fewer on a small panel, where the whole layout is
    // larger): the pages keep their focus in view with it
    if (const int nv = mMenu.Units(MenuPanel::Top).RowsInView(); nv != mViewRows) {
        mViewRows = std::max(1, nv);
        for (int p : mStack) keepInView(p);
    }
    drawDrawer(top);
    if (mHaveBottom) drawBottom(bottom);
    mTicked = top.Ticked || bottom.Ticked;
}

} // namespace azahar_nano
