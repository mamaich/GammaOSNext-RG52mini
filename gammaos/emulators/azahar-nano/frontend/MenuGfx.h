// The in-game menu's drawing layer: the GammaOS pico "Current" drawer drawn
// with GLES2 over the frozen game, on both panels.
//
// Ported from melonds-nano's frontend (MenuGfx.h there, GammaOS's own code):
// the look (MenuStyle), the motion curves (MenuAnim), the font roles and the
// icons, the design units and the draw list are the same, so the two menus
// look and move alike; only the layer that turns a list into pixels is this
// program's own (GLES2 here, Vulkan in melonds-nano).
//
// The menu code (Overlay) fills one draw list per panel every frame it draws,
// in the pico design units: on a panel of 700 lines and more the panel is
// 720 units tall and as many units wide as its aspect gives, the pico layout
// exactly. Smaller panels get the whole layout larger (the readability rule
// of the home's dialogs: x1.0 at 700 lines, ramping to x1.3 at 480 and below,
// MenuStyle::TextBoost()): a unit is that much larger, so the panel is fewer
// units tall (Units(panel).H, 720 / boost) and the text, the icons, the row
// pitch and the drawer all grow together. Lay everything out against
// Units(panel) (H for what sits at the bottom, DrawerW(), RowsInView()), never
// against a literal 720. The lists are turned into pixels at the panel's own
// resolution with fonts rasterised for that size (Inter, one pack per panel
// height: menu/make_azahar_packs.py, melonds-nano's packs for the heights it
// has), so the text is as sharp as the panel allows.
//
// While the menu is shown each panel's overlay window scans out in place of
// the game (DrmWindows::setOverlayActive): its frames are the last game frame
// of that panel (copied once when the menu opens, Freeze()) with the panel's
// list drawn over it. Hidden, nothing of this runs and the frozen pictures are
// freed (Unfreeze()).
//
// Threads: every call needs the menu's EGL context current on the calling
// thread (Overlay serialises them under its lock).

#ifndef AZAHAR_NANO_MENUGFX_H
#define AZAHAR_NANO_MENUGFX_H

#include <math.h>
#include <stdint.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include <GLES2/gl2.h>

struct AHardwareBuffer;

namespace azahar_nano
{

// ---- the pico look -----------------------------------------------------------------------
namespace MenuStyle
{
// the layout grid: every panel is this many units tall
constexpr float DesignH = 720.0f;

// text and icon colours (0xRRGGBB); every one is drawn fully opaque in the
// pico design, faded only by the animations
constexpr uint32_t Ink = 0xF4F8FF;      // focused labels, titles, figures
constexpr uint32_t Muted = 0xBDCEE4;    // unfocused labels, values, icons, lines

// the "Menu colour" choices: the accent, and the 3x3 matrix (1024 = 1.0)
// the drawer's tint and mist go through for it (0 = the design's blue, no change)
struct Colour
{
    const char* Name;
    uint32_t Accent;
    int16_t M[9];
};
// (the setting stores the index here: a colour is only ever added at the end)
constexpr int NumColours = 13;
constexpr Colour Colours[NumColours] = {
    {"Blue",     0x98E8FF, {1024, 0, 0, 0, 1024, 0, 0, 0, 1024}},
    {"Violet",   0xD4BBFF, {595, -302, 731, 181, 1034, -191, -527, 786, 764}},
    {"Crimson",  0xFFB4C0, {-450, 606, 868, 468, 665, -109, -283, 1760, -453}},
    {"Amber",    0xFFD49A, {-610, 1355, 279, 454, 463, 106, 322, 1559, -857}},
    {"Emerald",  0xA2F2C6, {637, 1250, -863, 20, 669, 335, 940, -165, 248}},
    {"Graphite", 0xE2E6EC, {299, 659, 66, 196, 761, 66, 196, 659, 169}},
    {"Indigo",   0xADB8FF, {928, -179, 275, 51, 1053, -80, -221, 240, 1005}},
    {"Orchid",   0xF8ADFF, {293, -209, 939, 280, 968, -224, -613, 1165, 473}},
    {"Rose",     0xFFADD9, {-99, 98, 1026, 391, 838, -205, -554, 1550, 28}},
    {"Coral",    0xFFBEAD, {-577, 951, 650, 481, 565, -21, -35, 1744, -685}},
    {"Lime",     0xD6F0A8, {-251, 1765, -490, 288, 417, 319, 909, 810, -695}},
    {"Teal",     0xA7F1E7, {860, 910, -746, -27, 783, 268, 752, -288, 560}},
    {"Sepia",    0xF0D9B5, {389, 857, 86, 314, 692, 69, 224, 494, 50}},
};
// the order the Menu colour row steps through them: round the colour wheel
// from the design's blue, then the two greys (the pico's order)
constexpr int ColourOrder[NumColours] = {0, 6, 1, 7, 8, 2, 9, 3, 10, 4, 11, 12, 5};
inline uint32_t Accent(int colour) { return Colours[(colour >= 0 && colour < NumColours) ? colour : 0].Accent; }
// a tint colour through the colour's matrix
uint32_t Recolour(uint32_t rgb, int colour);

// The size of the whole layout on a panel: 1.0 when its smaller side has 700
// pixels or more (the pico sizes), 1.3 at 480 and below, linear between
// (the home's ps3DlgFontBoost curve)
inline float TextBoost(int pxW, int pxH)
{
    const float d = (float)(pxW < pxH ? pxW : pxH);
    if (d >= 700.0f) return 1.0f;
    if (d <= 480.0f) return 1.30f;
    return 1.0f + (700.0f - d) / (700.0f - 480.0f) * 0.30f;
}

// the drawer: 42 % of the panel's width, at most 470 units, and its shadow
// (on a boosted panel use MenuUnits::DrawerW(): the drawer grows with the text)
constexpr float DrawerFrac = 0.42f;
constexpr float DrawerMaxW = 470.0f;
constexpr float ShadowW = 34.0f;
inline float DrawerW(float panelUnitsW) { return panelUnitsW * DrawerFrac < DrawerMaxW ? panelUnitsW * DrawerFrac : DrawerMaxW; }

// the list (units): first row, pitch, rows in view (on a 720 unit panel;
// MenuUnits::RowsInView() for any)
constexpr float RowY0 = 180.0f;
constexpr float RowPitch = 44.0f;
constexpr int RowsInView = (int)((DesignH - 64.0f - RowY0) / RowPitch);   // 10

// the bottom panel behind the menu: the game dimmed by BottomDim, and a dark
// band along the bottom (MenuDrawList::Scrim()) so the hints and toasts read
// over any game
constexpr float BottomDim = 0.60f;
constexpr float ScrimFrac = 0.12f;      // of the panel's height
constexpr float ScrimAlpha = 0.70f;
}

// ---- animation helpers (the pico curves) -------------------------------------------------
namespace MenuAnim
{
inline float Clamp01(float t) { return t <= 0.0f ? 0.0f : t >= 1.0f ? 1.0f : t; }
// cubic ease out: 1 - (1 - t)^3
inline float Ease(float t) { t = Clamp01(t); const float u = 1.0f - t; return 1.0f - u * u * u; }
// smoothstep: t * t * (3 - 2t)
inline float Smooth(float t) { t = Clamp01(t); return t * t * (3.0f - 2.0f * t); }
// the share of the remaining distance an exponential follow covers in dt
// seconds at `rate` (the pico glide: rate 18, settled in about 0.1 s)
inline float FollowStep(float dt, float rate = 18.0f)
{
    const float k = dt * rate;
    return k / (1.0f + k + k * k * 0.5f) * (1.0f + k * 0.5f);
}
// value moved towards target by one follow step; within `snap` it lands on
// target (pico: 0.05 units for the focus wash, 0.01 rows for the scroll)
inline float Follow(float value, float target, float dt, float snap, float rate = 18.0f)
{
    value += (target - value) * FollowStep(dt, rate);
    if (value - target < snap && target - value < snap)
        value = target;
    return value;
}
// the drawer's left edge in units for show 0..1 (open: show += dt / 0.22,
// close: show -= dt / 0.16): a slide from beyond the left edge, the shadow
// with it, no fade. ext = drawer width + MenuStyle::ShadowW
inline float DrawerX(float show, float ext) { return -(1.0f - Ease(show)) * ext; }
// a page change, k = Smooth(page_t) with page_t += dt / 0.24; dir +1
// deeper, -1 back. The page left moves and fades out, the new one comes in:
// offsets in units for the rows (dist 56) or the titles (dist 40)
inline float SlideOut(float k, int dir, float dist) { return -(float)dir * dist * k; }
inline float SlideIn(float k, int dir, float dist) { return (float)dir * dist * (1.0f - k); }
// the dt every animation steps by: the frame time, at most 0.05 s
constexpr float MaxDt = 0.05f;
// The bounce ticker of a text wider than its box (the home's marquee in
// time): 1.5 s still at its start, then 30 units a second until its end
// shows, 1.5 s still there, back the same way, over and over. How far the
// text is moved left t seconds after the ticker started (MenuDrawList::TickerText())
inline float TickerShift(float excess, float t)
{
    if (excess <= 0.0f)
        return 0.0f;
    constexpr float hold = 1.5f, speed = 30.0f;
    const float travel = excess / speed;
    t = fmodf(t, 2.0f * (hold + travel));
    if (t < hold)
        return 0.0f;
    if (t < hold + travel)
        return (t - hold) * speed;
    if (t < 2.0f * hold + travel)
        return excess;
    return std::max(0.0f, excess - (t - 2.0f * hold - travel) * speed);
}
// a ticker's soft edges (units): each side fades as text is hidden behind
// it, growing with the hidden part up to this
constexpr float TickerFade = 16.0f;
}

// ---- what can be drawn -------------------------------------------------------------------
// the font roles of the pico menu (Inter; size in units, weight)
enum class MenuFont : uint8_t
{
    Brand,      // 16 SemiBold: "GammaOS"
    Sub,        // 15 Light: "Pico" after the brand
    Realm,      // 15 Medium: the battery figure
    Tag11,      // 11 SemiBold
    Tag13,      // 13 SemiBold: the system line, upper case, spaced
    Row,        // 21 Regular: an unfocused row label
    RowFocus,   // 21 Medium: the focused row label
    Value,      // 16 Regular: a row's value
    Title,      // 29 Regular: the game or page title
    Info,       // 15 Regular: toasts, notes
    Hint,       // 13 Medium: a button hint's label
    HintKey,    // 10 SemiBold: the letter in a hint ring
    Count
};

// icons, alpha masks tinted at draw time, at their design size (units)
enum class MenuIcon : uint8_t
{
    Gamma,          // 26: the brand mark
    Play,           // 22: row icons of the top page
    Save,
    Load,
    Display,
    Sound,
    Controls,       // (new for the DS tree)
    Performance,    // (new)
    System,
    Cheats,         // (new)
    Override,       // (new: per-game override)
    Reset,
    Exit,
    Speed,          // (pico's Gameplay gauge, kept for completeness)
    Chev,           // 16: ">"
    Back,           // 16: "<"
    HintRing,       // 16.6 across, 1.2 stroke: the ring of a button hint
    // RetroAchievements and the on-screen keyboard (packs made before them
    // lack these: they draw nothing there)
    Trophy,         // 22: the Achievements row
    TrophyLarge,    // 48: a card's picture while its badge is not there
    Backspace,      // 30: the keyboard's keys
    Shift,
    ShiftOn,        //     (filled: the next letter is a capital)
    CapsLock,       //     (filled, with a bar: every letter)
    Space,
    Enter,
    Eye,            // 22: the password shown / hidden
    EyeOff,
    Tick,           // 16: a challenge that ended in its unlock
    Cross,          // 16: ... that failed
    Offline,        // 22: a cloud struck through
    Online,         // 22: a cloud
    Lock,           // 22: hardcore
    Timer,          // 22: a leaderboard's attempt
    Crown,          // 22: mastery
    User,           // 22: the account
    KeyLeft,        // 30: the keyboard's caret keys
    KeyRight,
    Count
};

enum class MenuAlign : uint8_t { Start, Middle, End };

// the two panels: Top is the device's upper (primary) display whichever DS
// screen it shows, Bottom the other one
enum class MenuPanel : uint8_t { Top = 0, Bottom = 1 };

// a panel in design units
struct MenuUnits
{
    float W = 0, H = MenuStyle::DesignH;    // 720 / Boost: 720 on a panel of 700 lines and more
    float PxPerUnit = 1;                    // panel height / 720 * Boost
    float Boost = 1;                        // MenuStyle::TextBoost() of the panel
    int PxW = 0, PxH = 0;                   // the panel in pixels

    // the drawer's width: the pico width (42 % of the panel at the pico
    // scale, at most 470 units) grown with the boost like everything on it
    float DrawerW() const { return MenuStyle::DrawerW(W * Boost); }
    // whole rows between the first row and the hints
    int RowsInView() const { return (int)((H - 64.0f - MenuStyle::RowY0) / MenuStyle::RowPitch); }
};

// an uploaded RGBA picture (a save-state slot thumbnail)
using MenuImage = int;
constexpr MenuImage NoImage = -1;

// an RGBA8 picture in memory, rows top to bottom (MenuDrawList::Bitmap())
struct Picture
{
    int W = 0, H = 0;
    std::vector<uint8_t> Rgba;
    bool Empty() const { return W <= 0 || H <= 0 || Rgba.size() < (size_t)W * (size_t)H * 4; }
};

// ---- one panel's draw list ---------------------------------------------------------------
// Coordinates are units from the panel's top left (upright, as the player
// sees it); y of text is its baseline. Positions and sizes are rounded to
// whole pixels the way the pico menu rounds them (U(v) = (int)(v * s + 0.5)),
// text pen positions per glyph. Colours are 0xRRGGBB with an alpha 0..1 (the
// pico op / 256). Drawn in the order given, blended over what is there.
class MenuDrawList
{
public:
    void Clear();
    bool Empty() const { return Cmds.empty(); }

    // ---- shapes ----
    void Fill(float x, float y, float w, float h, uint32_t rgb, float alpha);
    // a fill whose alpha goes from a0 at the left edge to a1 at the right
    // (the focus wash is two of these: 41/256 -> 6/256 over 86 % of the
    // row, 6/256 -> 0 over the rest)
    void FillFade(float x, float y, float w, float h, uint32_t rgb, float a0, float a1);
    // ... from aTop at the top edge to aBottom at the bottom
    void FillFadeDown(float x, float y, float w, float h, uint32_t rgb, float aTop, float aBottom);
    // a one pixel wide outline of the box, `stroke` units thick (at least one pixel)
    void Frame(float x, float y, float w, float h, float stroke, uint32_t rgb, float alpha);
    // a line `width` units thick (<= 0: one pixel), antialiased when not
    // horizontal or vertical
    void Line(float x0, float y0, float x1, float y1, float width, uint32_t rgb, float alpha);
    // a stadium: the box with ends of radius h / 2 (antialiased)
    void Pill(float x, float y, float w, float h, uint32_t rgb, float alpha);
    // the box with corners of radius r (antialiased; r at most h / 2 and w / 2)
    void RoundBox(float x, float y, float w, float h, float r, uint32_t rgb, float alpha);
    // ... its colour fading from a0 at the left edge to a1 at the right (a wash
    // that keeps to the corners of the box it lies on)
    void RoundBoxFade(float x, float y, float w, float h, float r, uint32_t rgb, float a0, float a1);
    // ... from aTop at the top edge to aBottom at the bottom
    void RoundBoxFadeDown(float x, float y, float w, float h, float r, uint32_t rgb, float aTop, float aBottom);
    void Disc(float cx, float cy, float r, uint32_t rgb, float alpha);
    // a circle outline of outer radius r, `stroke` thick
    void Ring(float cx, float cy, float r, float stroke, uint32_t rgb, float alpha);
    // the whole panel darkened: black at alpha over everything drawn before
    // (first in the list, it is drawn into the frozen game's colour: no
    // layer of its own)
    void Dim(float alpha);
    // the dark band along the bottom of the panel behind the hints: black
    // rising from nothing at `frac` of the height above the bottom to `alpha`
    // halfway down, then even to the bottom (MenuStyle::ScrimFrac/ScrimAlpha)
    void Scrim(float frac = MenuStyle::ScrimFrac, float alpha = MenuStyle::ScrimAlpha);

    // ---- icons and pictures ----
    // the icon's top left at x, y at its design size (IconSize())
    void Icon(MenuIcon icon, float x, float y, uint32_t rgb, float alpha);
    // centred on cx, cy
    void IconCentred(MenuIcon icon, float cx, float cy, uint32_t rgb, float alpha);
    // the icon's size in units, as drawn on this panel (whole pixels / scale)
    float IconW(MenuIcon icon) const;
    float IconH(MenuIcon icon) const;
    // an uploaded picture into the box (bilinear), faded by alpha. ownAlpha: the picture's
    // alpha channel counts too (straight alpha: a shape on a clear ground); without it the
    // picture is drawn as a solid box, whatever its alpha channel holds
    void Image(MenuImage img, float x, float y, float w, float h, float alpha, bool ownAlpha = false);
    // a picture in memory into the box (box filtered when shrunk), its colours
    // times rgb, faded by alpha: kept alive by the list until Clear(). On a
    // panel it is uploaded the first time it is drawn and kept while it is
    // drawn (a few dozen at most). A badge, a game's icon
    void Bitmap(std::shared_ptr<const Picture> pic, float x, float y, float w, float h, float alpha,
                uint32_t rgb = 0xFFFFFF);
    // an icon at another size than its own (w x h units; bilinear from the pack's mask)
    void IconScaled(MenuIcon icon, float x, float y, float w, float h, uint32_t rgb, float alpha);

    // ---- text ----
    // UTF-8 text; returns its width in units. maxW > 0 cuts it with an
    // ellipsis to fit (the pico text_fit). letterSpacing in units between
    // letters (the pico tag13 line uses 2); upper: drawn in capitals.
    // Code points the font lacks show as '?'
    float Text(MenuFont font, float x, float baseline, const char* utf8, uint32_t rgb, float alpha,
               MenuAlign align = MenuAlign::Start, float maxW = 0, float letterSpacing = 0, bool upper = false);
    float TextW(MenuFont font, const char* utf8, float letterSpacing = 0, bool upper = false) const;
    // the text as it fits in maxW units: itself, or cut with an ellipsis
    // (U+2026); measured with the letter spacing and the capitals it is drawn with
    std::string Fit(MenuFont font, const char* utf8, float maxW, float letterSpacing = 0, bool upper = false) const;
    // the font's line metrics in units (ascent above the baseline, descent below)
    float Ascent(MenuFont font) const;
    float Descent(MenuFont font) const;
    // the text in a box boxW units wide at x: as it is when it fits, else on
    // the bounce ticker (MenuAnim::TickerShift(), t seconds since it started)
    // inside the box, fading at the edges where text is hidden; the clip in
    // force before is in force again after. Returns the width it takes
    float TickerText(MenuFont font, float x, float baseline, float boxW, const char* utf8, uint32_t rgb, float alpha,
                     float t);

    // ---- the glass drawer (top panel) ----
    // The frosted drawer and its shadow, its left edge at x units (0 = open,
    // MenuAnim::DrawerX() while it slides), drawerW wide (Units().DrawerW())
    // plus MenuStyle::ShadowW of shadow: the frozen game behind it blurred
    // (cells of 16 px at the pico's 640 lines, 1/40 of the panel height, whatever the boost), 70 % of the tint
    // gradient over it, the mist in its top corner, the accent lit edge on
    // its last column, the falling-off shadow beyond. The blur is taken where
    // each pixel is on the panel, so it stays put while the drawer slides and
    // fills in under its edge as it comes across; the tint, the mist and the
    // lit edge are the drawer's own and travel with it (the pico's glass).
    // colour: MenuStyle::Colours index
    void Glass(float x, float drawerW, int colour);

    // ---- clipping and moving ----
    // later commands only draw inside the box (units), until NoClip()
    void Clip(float x, float y, float w, float h);
    // the same inside the clip already in force, and what is drawn fades out
    // towards the box's left and right edges over fadeLeft and fadeRight
    // units (0: a hard edge), so text that runs past the box (a title on its
    // ticker) leaves it softly. Ended by NoClip() or another Clip()
    void ClipFade(float x, float y, float w, float h, float fadeLeft, float fadeRight);
    void NoClip();
    // later commands (the glass included) are moved dx units across, rounded
    // to whole pixels once: the pico drawer's slide, where everything on the
    // drawer moves by the same number of pixels. Translate(0) ends it
    void Translate(float dx);

    // ---- the panel ----
    const MenuUnits& Units() const { return U; }
    // pixel rounding as the pico does it: (int)(v * PxPerUnit + 0.5), in pixels
    int Px(float units) const { return (int)(units * U.PxPerUnit + 0.5f); }
    // the unit value of a whole number of pixels
    float FromPx(int px) const { return (float)px / U.PxPerUnit; }

    // (internal: what MenuGles turns into vertices)
    struct Cmd
    {
        uint8_t Kind;
        uint8_t Sub;            // font, icon, align, colour index...
        uint8_t Flags;
        uint8_t Pad;
        float F[8];
        uint32_t Rgb;
        float Alpha;
        int32_t Arg;            // text offset in Strings, image id
    };
    std::vector<Cmd> Cmds;
    std::string Strings;
    std::vector<std::shared_ptr<const Picture>> Pics;   // Bitmap()'s, by Arg
    // a TickerText() moved its text this frame: the menu draws the next one too
    bool Ticked = false;

private:
    friend class MenuGles;
    MenuUnits U;
    // the last Clip() (TickerText() puts it back), none after NoClip()
    float ClipBox[4] = {0, 0, 0, 0};
    bool ClipSet = false;
    const void* Metrics = nullptr;      // the font and icon metrics of this panel's pack
};

// ---- the GLES2 layer -----------------------------------------------------------------------
class MenuGles
{
public:
    MenuGles();
    ~MenuGles();

    // A panel as the menu draws on it: its upright (logical) size, the size of
    // the window's buffers and the 2x2 matrix (column-major) that turns the
    // upright picture into the buffer's (90 degrees for a portrait buffer
    // showing a landscape picture, negated for a panel mounted upside down).
    // Before Load(); the bottom panel is optional
    void SetPanel(MenuPanel p, int logicalW, int logicalH, int bufW, int bufH, const float rot[4]);
    // The window's buffer as a part of the panel's buffer (bufW x bufH): its lower left corner
    // at (offX, offY) there, in GL pixels. 0, 0 (the default) when the window holds the whole
    // buffer; the HUD draws its top strip alone into a buffer the strip's size.
    void SetTargetOffset(MenuPanel p, int offX, int offY);
    bool HasPanel(MenuPanel p) const;
    // Reads the art: for each panel the pack made for its size (its pixels per
    // unit), else the nearest larger, else the largest, looked up in the
    // folders in order (a file of the first folder that has it wins), with the
    // glyphs of the system's language (lang/ui_<height>.<code>.pack in every
    // folder, added in turn). Makes the GL objects. The context current; once
    bool Load(const std::vector<std::string>& dirs);
    bool Ready() const;

    MenuDrawList& List(MenuPanel p) { return Lists[(int)p]; }
    const MenuUnits& Units(MenuPanel p) const { return Lists[(int)p].Units(); }

    // ---- the frozen game ----
    // The panel's last game frame (a buffer of the game's queue, any size: it is
    // scanned out over the whole panel) copied into the menu's own picture, at
    // the window's size, so the game's buffer is no longer needed. nullptr: no
    // picture (the panel shows black behind the menu, or the game where the
    // window is composed over it). The top panel's picture also makes the
    // glass's blur grid.
    // RG52 Mini: transform is the buffer's NATIVE_WINDOW_TRANSFORM_* as its queue was told
    // (SurfaceFlinger turns the buffer by it onto the panel: a pre-rotated Vulkan frame); 0
    // for the DRM presenter's frames, which are scanned out as they are.
    bool Freeze(MenuPanel p, AHardwareBuffer* game, uint32_t transform = 0);
    // the frozen pictures and the grid freed (the menu closed)
    void Unfreeze();
    bool Frozen(MenuPanel p) const;

    // the display colour transform for what the menu draws on a panel (the
    // frozen game has it already): 3x3 column-major and the offset
    void SetColorMatrix(MenuPanel p, const float m[12]);

    // ---- pictures (save-state thumbnails) ----
    // an RGBA8 picture for MenuDrawList::Image() (at most 16 at a time)
    MenuImage AddImage(const uint8_t* rgba, int w, int h);
    void RemoveImage(MenuImage img);
    // Both frozen pictures, each scaled to w pixels across (box filtered), the
    // top one over the bottom one, as RGBA8 rows top to bottom: a save state's
    // thumbnail. false while the top panel has no frozen picture
    bool ReadThumb(int w, std::vector<uint8_t>& rgba, int& h);

    // Draws the panel's list over its frozen picture into the current surface
    // (the panel's window), the whole buffer
    void Render(MenuPanel p);
    // the buffer just rendered, upright as the player sees it, as binary PPM
    bool Shot(MenuPanel p, const std::string& path);

    // the GL objects go (the context is current), the art stays in memory
    void ReleaseGl();

    // every letter of the text has a glyph in the panel's art for the font (a name in a
    // script the language's pack does not carry would show '?'); after Load()
    bool CanDraw(MenuPanel p, MenuFont font, const std::string& utf8) const;

    struct Impl;

private:
    std::unique_ptr<Impl> P;
    MenuDrawList Lists[2];
};

}

#endif // AZAHAR_NANO_MENUGFX_H
