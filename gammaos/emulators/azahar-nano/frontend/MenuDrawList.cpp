// The menu's draw lists (MenuGfx.h): the commands, and what they measure
// with the pack of their panel (MenuPack.h). The pack's file is read here.
// Ported from melonds-nano's frontend (GammaOS's own code).

#define LOG_TAG "azahar-nano"

#include "MenuLang.h"
#include "MenuPack.h"

#include <stdio.h>

#include <log/log.h>
#include <zlib.h>

namespace azahar_nano
{

namespace MenuArt
{
bool UpperTurkish = false;
}

using namespace MenuArt;

bool Pack::AddLanguage(const std::string& path)
{
    Pack extra;
    if (!extra.Load(path))
        return false;
    if (extra.AtlasW != AtlasW || extra.Height != Height || (uint64_t)AtlasH + extra.AtlasH > kMaxAtlasH)
    {
        ALOGI("menu: %s does not go with the %d line pack", path.c_str(), Height);
        return false;
    }
    // the language's glyphs below the pack's own in one atlas (one texture, the
    // draws as before); a code point the pack has keeps its own glyph
    const uint16_t dy = (uint16_t)AtlasH;
    Atlas.insert(Atlas.end(), extra.Atlas.begin(), extra.Atlas.end());
    AtlasH += extra.AtlasH;
    size_t added = 0;
    for (int fi = 0; fi < (int)MenuFont::Count; fi++)
    {
        Font& f = Fonts[fi];
        const size_t had = f.Glyphs.size();
        for (Glyph g : extra.Fonts[fi].Glyphs)
        {
            auto it = std::lower_bound(f.Glyphs.begin(), f.Glyphs.begin() + (long)had, g.Code,
                                       [](const Glyph& a, uint32_t v) { return a.Code < v; });
            if (it != f.Glyphs.begin() + (long)had && it->Code == g.Code)
                continue;
            if (g.W && g.H)
                g.Y = (uint16_t)(g.Y + dy);
            f.Glyphs.push_back(g);
        }
        added += f.Glyphs.size() - had;
        std::sort(f.Glyphs.begin(), f.Glyphs.end(), [](const Glyph& a, const Glyph& b) { return a.Code < b.Code; });
        f.Question = -1;
        for (size_t g = 0; g < f.Glyphs.size(); g++)
            if (f.Glyphs[g].Code == '?')
                f.Question = (int)g;
    }
    ALOGI("menu: %s: %zu glyphs, the atlas now %ux%u", path.c_str(), added, AtlasW, AtlasH);
    return true;
}

// the pack's bytes: the file as it is, else its gzip copy (<path>.gz: azahar-nano ships its
// own packs compressed, the coverage atlases are mostly empty)
static bool ReadPackFile(const std::string& path, std::vector<uint8_t>& b)
{
    if (FILE* f = fopen(path.c_str(), "rb"))
    {
        fseek(f, 0, SEEK_END);
        long len = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (len > 32)
        {
            b.resize((size_t)len);
            if (fread(b.data(), 1, b.size(), f) != b.size())
                b.clear();
        }
        fclose(f);
        return !b.empty();
    }
    gzFile z = gzopen((path + ".gz").c_str(), "rb");
    if (!z)
        return false;
    gzbuffer(z, 1 << 16);
    char buf[1 << 16];
    int n;
    while ((n = gzread(z, buf, sizeof(buf))) > 0)
        b.insert(b.end(), buf, buf + n);
    const bool ok = n == 0;
    gzclose(z);
    if (!ok)
        b.clear();
    return !b.empty();
}

bool Pack::Exists(const std::string& path)
{
    for (const std::string& p : {path, path + ".gz"})
        if (FILE* f = fopen(p.c_str(), "rb"))
        {
            fclose(f);
            return true;
        }
    return false;
}

bool Pack::Load(const std::string& path)
{
    std::vector<uint8_t> b;
    if (!ReadPackFile(path, b))
        return false;
    if (b.size() < 32 || memcmp(b.data(), "MNUI", 4) != 0)
    {
        ALOGI("menu: %s is not a menu pack", path.c_str());
        return false;
    }
    uint32_t ver, height, aw, ah, nf, ni, aoff;
    Get(b, 4, ver); Get(b, 8, height); Get(b, 12, aw); Get(b, 16, ah); Get(b, 20, nf); Get(b, 24, ni); Get(b, 28, aoff);
    if (ver != 2 || !aw || !ah || (uint64_t)aoff + (uint64_t)aw * ah > b.size() || nf != (uint32_t)MenuFont::Count)
    {
        ALOGI("menu: %s: unknown version or layout", path.c_str());
        return false;
    }
    Height = (int)height;
    AtlasW = aw;
    AtlasH = ah;
    Atlas.assign(b.begin() + aoff, b.begin() + aoff + (size_t)aw * ah);
    size_t off = 32;
    for (uint32_t i = 0; i < nf; i++, off += 24)
    {
        uint8_t role;
        uint16_t px;
        int16_t asc, desc;
        uint32_t ng, nk, goff, koff;
        if (!Get(b, off, role) || !Get(b, off + 2, px) || !Get(b, off + 4, asc) || !Get(b, off + 6, desc) ||
            !Get(b, off + 8, ng) || !Get(b, off + 12, nk) || !Get(b, off + 16, goff) || !Get(b, off + 20, koff) ||
            role >= (uint8_t)MenuFont::Count || (uint64_t)goff + (uint64_t)ng * 20 > b.size() || (uint64_t)koff + (uint64_t)nk * 8 > b.size())
            return false;
        Font& fo = Fonts[role];
        fo.Px = px;
        fo.Ascent = asc;
        fo.Descent = desc;
        fo.Glyphs.resize(ng);
        for (uint32_t g = 0; g < ng; g++)
        {
            const size_t o = goff + (size_t)g * 20;
            Glyph& gl = fo.Glyphs[g];
            Get(b, o, gl.Code); Get(b, o + 4, gl.Xo); Get(b, o + 6, gl.Yo); Get(b, o + 8, gl.X); Get(b, o + 10, gl.Y);
            Get(b, o + 12, gl.W); Get(b, o + 14, gl.H); Get(b, o + 16, gl.Adv);
            if (gl.Code == '?')
                fo.Question = (int)g;
        }
        fo.Kern.resize(nk);
        for (uint32_t k = 0; k < nk; k++)
        {
            Get(b, koff + (size_t)k * 8, fo.Kern[k].first);
            Get(b, koff + (size_t)k * 8 + 4, fo.Kern[k].second);
        }
    }
    for (uint32_t i = 0; i < ni; i++, off += 12)
    {
        uint8_t id;
        IconRect r;
        if (!Get(b, off, id) || !Get(b, off + 2, r.X) || !Get(b, off + 4, r.Y) || !Get(b, off + 6, r.W) ||
            !Get(b, off + 8, r.H))
            return false;
        if (id < (uint8_t)MenuIcon::Count)
            Icons[id] = r;
    }
    return true;
}

// ---- MenuDrawList ----

namespace
{
const ListMetrics* M(const void* p) { return (const ListMetrics*)p; }
}

void MenuDrawList::Clear()
{
    Cmds.clear();
    Strings.clear();
    Pics.clear();
    ClipSet = false;
    Ticked = false;
}

static MenuDrawList::Cmd MakeCmd(uint8_t kind, uint32_t rgb, float alpha)
{
    MenuDrawList::Cmd c {};
    c.Kind = kind;
    c.Rgb = rgb;
    c.Alpha = alpha;
    return c;
}

void MenuDrawList::Fill(float x, float y, float w, float h, uint32_t rgb, float alpha)
{
    Cmd c = MakeCmd(CFill, rgb, alpha);
    c.F[0] = x; c.F[1] = y; c.F[2] = w; c.F[3] = h;
    Cmds.push_back(c);
}

void MenuDrawList::FillFade(float x, float y, float w, float h, uint32_t rgb, float a0, float a1)
{
    Cmd c = MakeCmd(CFade, rgb, 1);
    c.F[0] = x; c.F[1] = y; c.F[2] = w; c.F[3] = h; c.F[4] = a0; c.F[5] = a1;
    Cmds.push_back(c);
}

void MenuDrawList::Frame(float x, float y, float w, float h, float stroke, uint32_t rgb, float alpha)
{
    Cmd c = MakeCmd(CFrame, rgb, alpha);
    c.F[0] = x; c.F[1] = y; c.F[2] = w; c.F[3] = h; c.F[4] = stroke;
    Cmds.push_back(c);
}

void MenuDrawList::Line(float x0, float y0, float x1, float y1, float width, uint32_t rgb, float alpha)
{
    Cmd c = MakeCmd(CLine, rgb, alpha);
    c.F[0] = x0; c.F[1] = y0; c.F[2] = x1; c.F[3] = y1; c.F[4] = width;
    Cmds.push_back(c);
}

void MenuDrawList::Pill(float x, float y, float w, float h, uint32_t rgb, float alpha)
{
    Cmd c = MakeCmd(CPill, rgb, alpha);
    c.F[0] = x; c.F[1] = y; c.F[2] = w; c.F[3] = h;
    Cmds.push_back(c);
}

void MenuDrawList::RoundBox(float x, float y, float w, float h, float r, uint32_t rgb, float alpha)
{
    Cmd c = MakeCmd(CRound, rgb, alpha);
    c.F[0] = x; c.F[1] = y; c.F[2] = w; c.F[3] = h;
    c.F[4] = std::max(0.0f, std::min(r, std::min(w, h) * 0.5f));
    Cmds.push_back(c);
}

void MenuDrawList::RoundBoxFade(float x, float y, float w, float h, float r, uint32_t rgb, float a0, float a1)
{
    Cmd c = MakeCmd(CRoundFade, rgb, 1);
    c.F[0] = x; c.F[1] = y; c.F[2] = w; c.F[3] = h;
    c.F[4] = std::max(0.0f, std::min(r, std::min(w, h) * 0.5f));
    c.F[5] = a0; c.F[6] = a1;
    Cmds.push_back(c);
}

void MenuDrawList::RoundBoxFadeDown(float x, float y, float w, float h, float r, uint32_t rgb, float aTop, float aBottom)
{
    RoundBoxFade(x, y, w, h, r, rgb, aTop, aBottom);
    Cmds.back().Sub = 1;    // (top to bottom)
}

void MenuDrawList::Disc(float cx, float cy, float r, uint32_t rgb, float alpha)
{
    Cmd c = MakeCmd(CDisc, rgb, alpha);
    c.F[0] = cx; c.F[1] = cy; c.F[2] = r;
    Cmds.push_back(c);
}

void MenuDrawList::Ring(float cx, float cy, float r, float stroke, uint32_t rgb, float alpha)
{
    Cmd c = MakeCmd(CRing, rgb, alpha);
    c.F[0] = cx; c.F[1] = cy; c.F[2] = r; c.F[3] = stroke;
    Cmds.push_back(c);
}

void MenuDrawList::Dim(float alpha)
{
    Cmds.push_back(MakeCmd(CDim, 0, alpha));
}

void MenuDrawList::FillFadeDown(float x, float y, float w, float h, uint32_t rgb, float aTop, float aBottom)
{
    Cmd c = MakeCmd(CFadeV, rgb, 1);
    c.F[0] = x; c.F[1] = y; c.F[2] = w; c.F[3] = h; c.F[4] = aTop; c.F[5] = aBottom;
    Cmds.push_back(c);
}

void MenuDrawList::Scrim(float frac, float alpha)
{
    // the fade over the upper half of the band, the lower half even: the
    // hint row near the bottom sits on the full darkness (worked out in whole
    // pixels, so the two parts meet without a gap or an overlap)
    const int y0 = Px(U.H * (1.0f - frac)), mid = Px(U.H * (1.0f - frac * 0.5f));
    FillFadeDown(0, FromPx(y0), U.W, FromPx(mid - y0), 0, 0, alpha);
    Fill(0, FromPx(mid), U.W, FromPx(U.PxH - mid), 0, alpha);
}

void MenuDrawList::Icon(MenuIcon icon, float x, float y, uint32_t rgb, float alpha)
{
    Cmd c = MakeCmd(CIcon, rgb, alpha);
    c.Sub = (uint8_t)icon;
    c.F[0] = x; c.F[1] = y;
    Cmds.push_back(c);
}

void MenuDrawList::IconCentred(MenuIcon icon, float cx, float cy, uint32_t rgb, float alpha)
{
    Cmd c = MakeCmd(CIconMid, rgb, alpha);
    c.Sub = (uint8_t)icon;
    c.F[0] = cx; c.F[1] = cy;
    Cmds.push_back(c);
}

float MenuDrawList::IconW(MenuIcon icon) const
{
    const ListMetrics* m = M(Metrics);
    if (!m || !m->P || (int)icon >= (int)MenuIcon::Count)
        return 0;
    const float px = m->K == 1.0f ? (float)m->P->Icons[(int)icon].W : (float)Rnd(m->P->Icons[(int)icon].W * m->K);
    return px / m->S;
}

float MenuDrawList::IconH(MenuIcon icon) const
{
    const ListMetrics* m = M(Metrics);
    if (!m || !m->P || (int)icon >= (int)MenuIcon::Count)
        return 0;
    const float px = m->K == 1.0f ? (float)m->P->Icons[(int)icon].H : (float)Rnd(m->P->Icons[(int)icon].H * m->K);
    return px / m->S;
}

void MenuDrawList::Image(MenuImage img, float x, float y, float w, float h, float alpha, bool ownAlpha)
{
    if (img < 0)
        return;
    Cmd c = MakeCmd(CImage, 0xFFFFFF, alpha);
    c.Sub = ownAlpha ? 1 : 0;
    c.Arg = img;
    c.F[0] = x; c.F[1] = y; c.F[2] = w; c.F[3] = h;
    Cmds.push_back(c);
}

void MenuDrawList::Bitmap(std::shared_ptr<const Picture> pic, float x, float y, float w, float h, float alpha, uint32_t rgb)
{
    if (!pic)
        return;
    Cmd c = MakeCmd(CBitmap, rgb, alpha);
    c.Arg = (int32_t)Pics.size();
    c.F[0] = x; c.F[1] = y; c.F[2] = w; c.F[3] = h;
    Pics.push_back(std::move(pic));
    Cmds.push_back(c);
}

void MenuDrawList::IconScaled(MenuIcon icon, float x, float y, float w, float h, uint32_t rgb, float alpha)
{
    Cmd c = MakeCmd(CIconScaled, rgb, alpha);
    c.Sub = (uint8_t)icon;
    c.F[0] = x; c.F[1] = y; c.F[2] = w; c.F[3] = h;
    Cmds.push_back(c);
}

float MenuDrawList::TextW(MenuFont font, const char* utf8, float letterSpacing, bool upper) const
{
    const ListMetrics* m = M(Metrics);
    if (!m || !m->P || !utf8 || (int)font >= (int)MenuFont::Count)
        return 0;
    const Font& f = m->P->Fonts[(int)font];
    // (right to left text is measured as it is drawn: its letters joined, and
    // never spaced apart, which would break the joins)
    std::string vis;
    if (MenuLang::Visual(utf8, vis))
    {
        utf8 = vis.c_str();
        letterSpacing = 0;
    }
    return (float)WidthPx(*m, Width64(*m, f, utf8, LetterSpacingPack(*m, letterSpacing), upper)) / m->S;
}

// Fit() for text with right to left letters: joined letters change their
// widths with their neighbours, so each cut is measured as it is drawn (the
// ellipsis after the cut in reading order, at its left once drawn). Short
// texts, the menu's own words and names: a measure per cut
static std::string FitShaped(const MenuDrawList& L, MenuFont font, const std::string& s, float maxW, float ls, bool upper)
{
    if (L.TextW(font, s.c_str(), ls, upper) <= maxW)
        return s;
    size_t n = s.size();
    while (n > 0)
    {
        n--;
        while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80)
            n--;
        size_t k = n;
        while (k > 0 && s[k - 1] == ' ')
            k--;
        const std::string cut = s.substr(0, k) + "\xE2\x80\xA6";
        if (L.TextW(font, cut.c_str(), ls, upper) <= maxW)
            return cut;
    }
    return std::string("\xE2\x80\xA6");
}

std::string MenuDrawList::Fit(MenuFont font, const char* utf8, float maxW, float letterSpacing, bool upper) const
{
    const ListMetrics* m = M(Metrics);
    std::string s = utf8 ? utf8 : "";
    if (!m || !m->P || (int)font >= (int)MenuFont::Count)
        return s;
    if (MenuLang::HasRtl(s.c_str()))
        return FitShaped(*this, font, s, maxW, letterSpacing, upper);
    const Font& f = m->P->Fonts[(int)font];
    const int maxPx = Rnd(maxW * m->S);
    const int ls = LetterSpacingPack(*m, letterSpacing);
    if (WidthPx(*m, Width64(*m, f, s.c_str(), ls, upper)) <= maxPx)
        return s;
    // whole characters off the end, an ellipsis after what is left, until it fits.
    // A width is the sum over the code points (advance, the kerning after the one
    // before, the spacing), so every cut is measured from the widths of the text's
    // own beginnings, walked once, and the ellipsis after them: the same sums as
    // measuring each cut whole, without going over the text again for each
    const char* base = s.c_str();
    std::vector<int64_t> upTo(s.size() + 1, -1);    // by byte offset: the width of the text before it
    std::vector<uint32_t> lastAt(s.size() + 1, 0);  // ... and the code point before it
    {
        int64_t w = 0;
        uint32_t prev = 0;
        const char* q = base;
        upTo[0] = 0;
        while (*q)
        {
            uint32_t c = NextCode(q);
            if (upper)
                c = Upper(c);
            const Glyph* g = m->P->Find(f, c);
            w += (g ? g->Adv : 0) + m->P->KernOf(f, prev, c) + (int64_t)ls * 64;
            prev = c;
            upTo[(size_t)(q - base)] = w;
            lastAt[(size_t)(q - base)] = c;
        }
    }
    const uint32_t ell = upper ? Upper(0x2026) : 0x2026;
    const Glyph* ge = m->P->Find(f, ell);
    size_t n = s.size();
    std::string cut;
    while (n > 0)
    {
        n--;
        while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80)
            n--;
        int64_t w64;
        if (upTo[n] >= 0)
            w64 = upTo[n] + (ge ? ge->Adv : 0) + m->P->KernOf(f, lastAt[n], ell) + (int64_t)ls * 64;
        else
        {
            // (not a boundary of the walk: text that is not UTF-8 there, measured whole)
            cut = s.substr(0, n) + "\xE2\x80\xA6";
            w64 = Width64(*m, f, cut.c_str(), ls, upper);
        }
        if (WidthPx(*m, w64) <= maxPx)
            break;
    }
    return n > 0 ? s.substr(0, n) + "\xE2\x80\xA6" : std::string("\xE2\x80\xA6");
}

float MenuDrawList::Text(MenuFont font, float x, float baseline, const char* utf8, uint32_t rgb, float alpha,
                         MenuAlign align, float maxW, float letterSpacing, bool upper)
{
    const ListMetrics* m = M(Metrics);
    if (!utf8 || !m || !m->P || (int)font >= (int)MenuFont::Count)
        return 0;
    if (letterSpacing != 0 && MenuLang::HasRtl(utf8))
        letterSpacing = 0;      // (joined letters are never spaced apart)
    std::string s = maxW > 0 ? Fit(font, utf8, maxW, letterSpacing, upper) : std::string(utf8);
    Cmd c = MakeCmd(CText, rgb, alpha);
    c.Sub = (uint8_t)font;
    c.Flags = (uint8_t)align | (upper ? FUpper : 0);
    c.F[0] = x; c.F[1] = baseline; c.F[2] = letterSpacing;
    c.Arg = (int32_t)Strings.size();
    // (the list holds the text as it is drawn: right to left text in the order
    // the eye reads it, its letters joined; everything else as it is)
    std::string vis;
    if (MenuLang::Visual(s.c_str(), vis))
        s.swap(vis);
    Strings += s;
    Strings.push_back('\0');
    Cmds.push_back(c);
    const ListMetrics& lm = *m;
    return (float)WidthPx(lm, Width64(lm, lm.P->Fonts[(int)font], s.c_str(), LetterSpacingPack(lm, letterSpacing), upper)) / lm.S;
}

float MenuDrawList::Ascent(MenuFont font) const
{
    const ListMetrics* m = M(Metrics);
    if (!m || !m->P || (int)font >= (int)MenuFont::Count)
        return 0;
    return (float)m->P->Fonts[(int)font].Ascent * m->K / m->S;
}

float MenuDrawList::Descent(MenuFont font) const
{
    const ListMetrics* m = M(Metrics);
    if (!m || !m->P || (int)font >= (int)MenuFont::Count)
        return 0;
    return (float)m->P->Fonts[(int)font].Descent * m->K / m->S;
}

void MenuDrawList::Glass(float x, float drawerW, int colour)
{
    Cmd c = MakeCmd(CGlass, 0, 1);
    c.Sub = (uint8_t)std::clamp(colour, 0, MenuStyle::NumColours - 1);
    c.F[0] = x; c.F[1] = drawerW;
    Cmds.push_back(c);
}

void MenuDrawList::Clip(float x, float y, float w, float h)
{
    Cmd c = MakeCmd(CClip, 0, 1);
    c.F[0] = x; c.F[1] = y; c.F[2] = w; c.F[3] = h;
    Cmds.push_back(c);
    ClipBox[0] = x; ClipBox[1] = y; ClipBox[2] = w; ClipBox[3] = h;
    ClipSet = true;
}

void MenuDrawList::ClipFade(float x, float y, float w, float h, float fadeLeft, float fadeRight)
{
    Cmd c = MakeCmd(CClipFade, 0, 1);
    c.F[0] = x; c.F[1] = y; c.F[2] = w; c.F[3] = h;
    c.F[4] = fadeLeft < 0 ? 0 : fadeLeft;
    c.F[5] = fadeRight < 0 ? 0 : fadeRight;
    Cmds.push_back(c);
}

void MenuDrawList::NoClip()
{
    Cmds.push_back(MakeCmd(CNoClip, 0, 1));
    ClipSet = false;
}

float MenuDrawList::TickerText(MenuFont font, float x, float baseline, float boxW, const char* utf8, uint32_t rgb,
                               float alpha, float t)
{
    const float w = TextW(font, utf8);
    if (w <= boxW)
    {
        Text(font, x, baseline, utf8, rgb, alpha);
        return w;
    }
    // (right to left text begins at its right end: the ticker starts there and runs the other way)
    Ticked = true;
    const float excess = w - boxW;
    const float shift = MenuLang::HasRtl(utf8) ? excess - MenuAnim::TickerShift(excess, t) : MenuAnim::TickerShift(excess, t);
    const float asc = Ascent(font), desc = Descent(font);
    const bool had = ClipSet;
    const float keep[4] = {ClipBox[0], ClipBox[1], ClipBox[2], ClipBox[3]};
    ClipFade(x, baseline - asc - 2.0f, boxW, asc + desc + 4.0f, std::min(MenuAnim::TickerFade, shift),
             std::min(MenuAnim::TickerFade, excess - shift));
    Text(font, x - shift, baseline, utf8, rgb, alpha);
    if (had)
        Clip(keep[0], keep[1], keep[2], keep[3]);
    else
        NoClip();
    return boxW;
}

void MenuDrawList::Translate(float dx)
{
    Cmd c = MakeCmd(CTranslate, 0, 1);
    c.F[0] = dx;
    Cmds.push_back(c);
}

}
