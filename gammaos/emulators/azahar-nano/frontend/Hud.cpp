#define LOG_TAG "azahar-nano"

#include "Hud.h"

#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <android/native_window.h>
#include <cutils/properties.h>
#include <log/log.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "MenuLang.h"
#include "NanoLicenseBadge.h"
#include "NanoSliderHud.h"
#include "Overlay.h"

namespace azahar_nano {

namespace {
// the cards' dark blue (the menu's keyboard and help card)
constexpr uint32_t kDark = 0x0B1D42;

// melonds-nano's performance box (PerfOverlay, OverlayFS.glsl): rows of text in a 5x7 pixel
// font, each character a cell of 6x9 font pixels, on a black box at 60 % that leaves a 2 font
// pixel border before the text and 1 after it, 2 font pixels in from the screen's top left
// corner. Its colours, as the shader writes them: BLIT cyan, GAME green, red when the game runs
// short, amber in fast forward, ">>" amber.
constexpr int kBoxCols = 16, kBoxRows = 4;
constexpr uint32_t kBoxCyan = 0x4DCCFF, kBoxGreen = 0x33FF66, kBoxRed = 0xFF594D,
                   kBoxAmber = 0xFFB31A;
constexpr float kBoxDim = 0.6f;
// The DS screen is 256 pixels wide: a font pixel is as many panel pixels as a DS pixel would be
// on a screen shown this wide (melonds-nano's size for the same width), at least one.
constexpr float kDsWidth = 256.0f, kTopWidth = 400.0f;

// characters 32..95: rows 0..5 in the first word (5 bits each, row 0 lowest, bit 4 the left
// column), row 6 in the second (melonds-nano's table)
constexpr uint32_t kGlyphs[64][2] = {
    {0x00000000u, 0x00u},   // ' '
    {0x00000000u, 0x00u},   // '!'
    {0x00000000u, 0x00u},   // '"'
    {0x00000000u, 0x00u},   // '#'
    {0x00000000u, 0x00u},   // '$'
    {0x26820b38u, 0x03u},   // '%'
    {0x00000000u, 0x00u},   // '&'
    {0x00000000u, 0x00u},   // "'"
    {0x00000000u, 0x00u},   // '('
    {0x00000000u, 0x00u},   // ')'
    {0x00000000u, 0x00u},   // '*'
    {0x00000000u, 0x00u},   // '+'
    {0x00000000u, 0x00u},   // ','
    {0x000f8000u, 0x00u},   // '-'
    {0x18000000u, 0x0cu},   // '.'
    {0x20820821u, 0x10u},   // '/'
    {0x239ace2eu, 0x0eu},   // '0'
    {0x08421184u, 0x0eu},   // '1'
    {0x1041062eu, 0x1fu},   // '2'
    {0x2211105fu, 0x0eu},   // '3'
    {0x05f928c2u, 0x02u},   // '4'
    {0x2210fa1fu, 0x0eu},   // '5'
    {0x231f4106u, 0x0eu},   // '6'
    {0x1082083fu, 0x08u},   // '7'
    {0x2317462eu, 0x0eu},   // '8'
    {0x0417c62eu, 0x0cu},   // '9'
    {0x18c03180u, 0x00u},   // ':'
    {0x00000000u, 0x00u},   // ';'
    {0x00000000u, 0x00u},   // '<'
    {0x00000000u, 0x00u},   // '='
    {0x10411110u, 0x10u},   // '>'
    {0x00000000u, 0x00u},   // '?'
    {0x00000000u, 0x00u},   // '@'
    {0x231fc62eu, 0x11u},   // 'A'
    {0x231f463eu, 0x1eu},   // 'B'
    {0x2308422eu, 0x0eu},   // 'C'
    {0x2318c63eu, 0x1eu},   // 'D'
    {0x210f421fu, 0x1fu},   // 'E'
    {0x210f421fu, 0x10u},   // 'F'
    {0x231bc22eu, 0x0fu},   // 'G'
    {0x231fc631u, 0x11u},   // 'H'
    {0x0842108eu, 0x0eu},   // 'I'
    {0x24210847u, 0x0cu},   // 'J'
    {0x254c5251u, 0x11u},   // 'K'
    {0x21084210u, 0x1fu},   // 'L'
    {0x231ad771u, 0x11u},   // 'M'
    {0x233ae631u, 0x11u},   // 'N'
    {0x2318c62eu, 0x0eu},   // 'O'
    {0x210f463eu, 0x10u},   // 'P'
    {0x2558c62eu, 0x0du},   // 'Q'
    {0x254f463eu, 0x11u},   // 'R'
    {0x0217420fu, 0x1eu},   // 'S'
    {0x0842109fu, 0x04u},   // 'T'
    {0x2318c631u, 0x0eu},   // 'U'
    {0x1518c631u, 0x04u},   // 'V'
    {0x2b5ac631u, 0x0au},   // 'W'
    {0x22a22a31u, 0x11u},   // 'X'
    {0x08422a31u, 0x04u},   // 'Y'
    {0x2082083fu, 0x1fu},   // 'Z'
    {0x00000000u, 0x00u},   // '['
    {0x00000000u, 0x00u},   // '\\'
    {0x00000000u, 0x00u},   // ']'
    {0x00000000u, 0x00u},   // '^'
    {0x00000000u, 0x00u},   // '_'
};
}
bool Hud::init(ANativeWindow* win, int bufW, int bufH, bool upright, bool turn180) {
    mBufW = bufW;
    mBufH = bufH;
    mUpright = upright;
    mTurn180 = turn180;
    mWin = win;
    mDpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (mDpy == EGL_NO_DISPLAY || !eglInitialize(mDpy, nullptr, nullptr)) return false;
    const EGLint cfgAttrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE,
                               EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                               EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(mDpy, cfgAttrs, &cfg, 1, &n) || n < 1) return false;
    const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    mCtx = eglCreateContext(mDpy, cfg, EGL_NO_CONTEXT, ctxAttrs);
    mCfg = cfg;
    mSurf = eglCreateWindowSurface(mDpy, cfg, (EGLNativeWindowType)win, nullptr);
    if (mCtx == EGL_NO_CONTEXT || mSurf == EGL_NO_SURFACE) {
        ALOGE("hud: EGL context/surface failed 0x%x", eglGetError());
        return false;
    }
    // Same convention as the menu: the logical space is the panel as the user sees
    // it; the upright matrix maps it onto the portrait buffer, negated for a panel mounted
    // upside down (the presenter then scans the strips out from the opposite buffer edge).
    const int logicalW = upright ? bufH : bufW;
    const int logicalH = upright ? bufW : bufH;
    float rot[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    if (upright) { rot[0] = 0.0f; rot[1] = 1.0f; rot[2] = -1.0f; rot[3] = 0.0f; }
    if (turn180) { for (float& v : rot) v = -v; }
    mMenu.SetPanel(MenuPanel::Top, logicalW, logicalH, bufW, bufH, rot);
    mReady = true;
    ALOGI("hud: ready %dx%d logical %dx%d", bufW, bufH, logicalW, logicalH);
    return true;
}

bool Hud::makeCurrent() {
    if (mSurf == EGL_NO_SURFACE && mWin && mCfg) {
        mSurf = eglCreateWindowSurface(mDpy, mCfg, (EGLNativeWindowType)mWin, nullptr);
        if (mSurf == EGL_NO_SURFACE) {
            ALOGE("hud: EGL surface failed again 0x%x", eglGetError());
            return false;
        }
    }
    return eglMakeCurrent(mDpy, mSurf, mSurf, mCtx) == EGL_TRUE;
}

void Hud::releaseSurface() {
    if (mDpy == EGL_NO_DISPLAY || mSurf == EGL_NO_SURFACE) return;
    eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(mDpy, mSurf);
    mSurf = EGL_NO_SURFACE;
    mDrawW = mDrawH = 0;
    ALOGI("hud: window surface released while the HUD is off");
}

void Hud::shutdown() {
    if (mDpy == EGL_NO_DISPLAY) return;
    if (mArtOk && makeCurrent()) mMenu.ReleaseGl();   // (the badge's picture goes with it)
    mBadgeImg = NoImage;
    mBadgeColour = -1;
    mReady = mArtOk = false;
    eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (mSurf != EGL_NO_SURFACE) eglDestroySurface(mDpy, mSurf);
    if (mCtx != EGL_NO_CONTEXT) eglDestroyContext(mDpy, mCtx);
    mSurf = EGL_NO_SURFACE;
    mCtx = EGL_NO_CONTEXT;
    mDpy = EGL_NO_DISPLAY;
}

uint32_t Hud::render(const Frame& f) {
    if (!mReady || !makeCurrent()) return 0;
    // The buffer drawn into now: the whole panel, or the top strip alone (DrmWindows::setHudStrip).
    // The layout stays the panel's; a strip buffer is the panel buffer's part along the top edge
    // as the user sees it (the far edge when the HUD is drawn turned), so the drawing is shifted
    // by where that part lies.
    {
        EGLint w = 0, h = 0;
        eglQuerySurface(mDpy, mSurf, EGL_WIDTH, &w);
        eglQuerySurface(mDpy, mSurf, EGL_HEIGHT, &h);
        if (w > 0 && h > 0 && (w != mDrawW || h != mDrawH)) {
            mDrawW = w;
            mDrawH = h;
            int offX = 0, offY = 0;
            if (w < mBufW) offX = mTurn180 ? mBufW - w : 0;     // upright: the left columns
            if (h < mBufH) offY = mTurn180 ? 0 : mBufH - h;      // landscape: the top rows
            mMenu.SetTargetOffset(MenuPanel::Top, offX, offY);
            ALOGI("hud: drawing into %dx%d (panel buffer %dx%d, offset %d,%d)", w, h, mBufW, mBufH, offX, offY);
        }
    }
    if (!mArtTried) {
        mArtTried = true;
        mArtOk = mMenu.Load(Overlay::artDirs());
        if (!mArtOk) ALOGE("hud: no art: nothing is drawn");
    }
    MenuDrawList& L = mMenu.List(MenuPanel::Top);
    L.Clear();
    uint32_t reach = 0;
    if (mArtOk) {
        if (f.fps || f.ff || f.frameNo >= 0) reach = drawPerfBox(L, f);
        if (f.volumePct >= 0) reach = std::max(reach, drawVolume(L, f));
        // one notice at a time in the corner: a save in progress outranks the shader one
        if (f.stateFailAlpha > 0.0f || f.saveAlpha > 0.0f || f.toastAlpha > 0.0f) {
            char v[PROPERTY_VALUE_MAX] = {};
            property_get("persist.gammaos.azahar_nano.menu_colour", v, "0");
            const uint32_t accent = MenuStyle::Accent(std::clamp(atoi(v), 0, MenuStyle::NumColours - 1));
            if (f.stateFailAlpha > 0.0f) {
                const char* why = f.stateFailWhy == 1   ? "State not loaded: it needs New 3DS mode on"
                                  : f.stateFailWhy == 2 ? "State not loaded: it needs New 3DS mode off"
                                  : f.stateFailWhy == 3 ? "State not loaded: made by an older emulator version"
                                  : f.stateFailWhy == 10 ? "A console joined"
                                  : f.stateFailWhy == 11 ? "A console left."
                                  : f.stateFailWhy == 12 ? "The link to the session was lost."
                                  : f.stateFailWhy == 13 ? "Not during netplay"
                                  : f.stateFailWhy == 14 ? "You joined the session"
                                  : f.stateFailWhy == 15 ? "The other console could not be reached."
                                  : f.stateFailWhy == 20 ? "Restarting: this game needs GPU Copy Sync"
                                                        : "State not loaded";
                drawToast(L, std::min(f.stateFailAlpha, 1.0f), 0.0f, why, accent, false);
            }
            else if (f.saveAlpha > 0.0f) drawToast(L, std::min(f.saveAlpha, 1.0f), f.spin, "Saving", accent);
            else drawToast(L, std::min(f.toastAlpha, 1.0f), f.spin, "Compiling shaders", accent);
        }
        // the badge over everything else; its picture is given back once it is gone
        if (f.badge) drawBadge(L, f);
        else dropBadge();
    }
    if (f.cursor) drawCursor(L, f);
    mMenu.Render(MenuPanel::Top);
    eglSwapBuffers(mDpy, mSurf);
    eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    return reach;
}

// The unregistered badge: one picture, drawn texel for pixel where the shared rule has it at
// this time. The picture is made and uploaded only when the colour changes (at a turn, every
// few seconds); a frame in between is one textured rectangle.
void Hud::drawBadge(MenuDrawList& L, const Frame& f) {
    const MenuUnits& u = L.Units();
    const int panelShort = std::min(u.PxW, u.PxH);
    const int first = f.badgePanel * 3;
    // (the picture's size is the same in every colour: the first one tells where it turns)
    if (mBadgeImg == NoImage && !makeBadge(panelShort, first)) return;
    float x = 0.0f, y = 0.0f;
    int turns = 0;
    nano_license::badgePosition(f.badgeTime + f.badgePanel * 11.0, (float)u.PxW, (float)u.PxH,
                                (float)mBadgeW, (float)mBadgeH, &x, &y, &turns);
    const int colour = (first + turns) % nano_license::kBadgeColourCount;
    if (colour != mBadgeColour && !makeBadge(panelShort, colour)) return;
    L.Image(mBadgeImg, L.FromPx((int)lrintf(x)), L.FromPx((int)lrintf(y)), L.FromPx(mBadgeW),
            L.FromPx(mBadgeH), 1.0f, true);
}

bool Hud::makeBadge(int panelShort, int colour) {
    colour %= nano_license::kBadgeColourCount;
    int w = 0, h = 0;
    // straight alpha: the list blends it over the clear HUD like everything else it draws
    nano_license::badgePicture(panelShort, colour, false, &mBadgeRgba, &w, &h);
    if (mBadgeImg != NoImage) mMenu.RemoveImage(mBadgeImg);
    mBadgeImg = mMenu.AddImage(mBadgeRgba.data(), w, h);
    if (mBadgeImg == NoImage) {
        mBadgeColour = -1;
        return false;
    }
    mBadgeColour = colour;
    mBadgeW = w;
    mBadgeH = h;
    return true;
}

void Hud::dropBadge() {
    if (mBadgeImg == NoImage) return;
    mMenu.RemoveImage(mBadgeImg);
    mBadgeImg = NoImage;
    mBadgeColour = -1;
    std::vector<uint8_t>().swap(mBadgeRgba);
}

// RG52 Mini: the touch cursor - a white disc in a dark ring (reads over light and dark
// scenes), amber while R3 touches the screen, with a dot in the middle on the exact spot.
// Centre and radius come as fractions of the HUD's width (x, r) and height (y).
void Hud::drawCursor(MenuDrawList& L, const Frame& f) {
    const MenuUnits& u = L.Units();
    const float px = 1.0f / u.PxPerUnit;
    const float cx = f.cursorX * u.W, cy = f.cursorY * u.H;
    const float r = std::max(4.0f * px, f.cursorR * u.W);
    const float ri = r * 0.72f, rd = std::max(1.5f * px, r * 0.18f);
    L.Disc(cx, cy, r, 0x000000, 0.6f);
    if (f.cursorPressed) L.Disc(cx, cy, ri, 0xFFBF33, 0.9f);
    else L.Disc(cx, cy, ri, 0xFFFFFF, 0.75f);
    L.Disc(cx, cy, rd, 0x000000, 0.9f);
}

// The counter and the fast forward badge: melonds-nano's box, laid out in font pixels and drawn
// as whole panel pixel rectangles (the box, then a rectangle per run of lit font pixels in a
// glyph row), cut at the edges of the screen it sits on.
uint32_t Hud::drawPerfBox(MenuDrawList& L, const Frame& f) {
    char lines[kBoxRows][kBoxCols + 8];
    uint32_t tints[kBoxRows];
    int rows = 0;
    const int n = (int)sizeof(lines[0]);
    if (f.ff) {
        tints[rows] = kBoxAmber;
        snprintf(lines[rows++], n, ">>");
    }
    if (f.fps) {
        tints[rows] = kBoxCyan;
        if (f.haveNumbers) snprintf(lines[rows++], n, "BLIT %.1f", f.blitFps);
        else snprintf(lines[rows++], n, "BLIT --");
        tints[rows] = f.ff ? kBoxAmber : f.haveNumbers && f.slow ? kBoxRed : kBoxGreen;
        if (f.haveNumbers) snprintf(lines[rows++], n, "GAME %.1f", f.gameFps);
        else snprintf(lines[rows++], n, "GAME --");
    }
    if (f.frameNo >= 0) {
        tints[rows] = kBoxCyan;
        snprintf(lines[rows++], n, "FRAME %lld", f.frameNo);
    }
    if (rows == 0) return 0;
    int cols = 1;
    for (int r = 0; r < rows; r++) cols = std::max(cols, std::min((int)strlen(lines[r]), kBoxCols));

    // the screen in panel pixels (the panel as the user sees it), whole pixels inside it
    const MenuUnits& u = L.Units();
    const float pw = (float)u.PxW, ph = (float)u.PxH;
    float sx = 0.0f, sy = 0.0f, sw = pw, sh = ph;
    int screenPx = 400;
    if (f.screenW > 0.0f && f.screenH > 0.0f) {
        sx = f.screenX * pw;
        sy = f.screenY * ph;
        sw = f.screenW * pw;
        sh = f.screenH * ph;
        screenPx = std::max(f.screenPx, 1);
    } else {
        // unknown: the top screen fitted to the panel at its own shape, centred
        const float k = std::min(pw / kTopWidth, ph / 240.0f);
        sw = kTopWidth * k;
        sh = 240.0f * k;
        sx = (pw - sw) * 0.5f;
        sy = (ph - sh) * 0.5f;
    }
    const int x0 = (int)std::ceil(sx - 0.001f), y0 = (int)std::ceil(sy - 0.001f);
    const int x1 = std::min((int)std::floor(sx + sw + 0.001f), u.PxW);
    const int y1 = std::min((int)std::floor(sy + sh + 0.001f), u.PxH);
    if (x1 <= x0 || y1 <= y0) return 0;
    // the screen's width as a top screen at the same 3DS pixel size, in DS pixels
    const float dsPx = sw * (kTopWidth / (float)screenPx) / kDsWidth;
    const int unit = std::max(1, (int)std::floor(dsPx + 0.5f));

    // panel pixels to the list's units; every rectangle is cut at the screen's edges
    const float toUnits = 1.0f / u.PxPerUnit;
    auto fill = [&](int x, int y, int w, int h, uint32_t rgb, float alpha) {
        const int ax = std::max(x, x0), ay = std::max(y, y0);
        const int bx = std::min(x + w, x1), by = std::min(y + h, y1);
        if (bx <= ax || by <= ay) return;
        L.Fill((float)ax * toUnits, (float)ay * toUnits, (float)(bx - ax) * toUnits,
               (float)(by - ay) * toUnits, rgb, alpha);
    };
    const int bx = x0 + 2 * unit, by = y0 + 2 * unit;
    const int bw = (cols * 6 + 3) * unit, bh = (rows * 9 + 3) * unit;
    fill(bx, by, bw, bh, 0x000000, kBoxDim);
    for (int r = 0; r < rows; r++) {
        const int len = std::min((int)strlen(lines[r]), cols);
        for (int c = 0; c < len; c++) {
            char ch = lines[r][c];
            if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
            if (ch < 32 || ch > 95) continue;
            const uint32_t* g = kGlyphs[ch - 32];
            const int gx0 = bx + (2 + c * 6) * unit;
            for (int gy = 0; gy < 7; gy++) {
                const uint32_t bits = gy < 6 ? (g[0] >> (gy * 5)) & 0x1Fu : g[1];
                const int py = by + (2 + r * 9 + gy) * unit;
                // a run of lit pixels in this row: one rectangle
                for (int gx = 0; gx < 5;) {
                    if (!((bits >> (4 - gx)) & 1u)) { gx++; continue; }
                    int end = gx;
                    while (end < 5 && ((bits >> (4 - end)) & 1u)) end++;
                    fill(gx0 + gx * unit, py, (end - gx) * unit, unit, tints[r], 1.0f);
                    gx = end;
                }
            }
        }
    }
    return (uint32_t)std::max(0, std::min(by + bh, y1));
}

// The volume slider, as the home shows it: the shared layout (NanoSliderHud.h) drawn with this
// overlay's rectangles, over the screen the counter box sits on, with the percentage in the
// counter's own dot font.
uint32_t Hud::drawVolume(MenuDrawList& L, const Frame& f) {
    const MenuUnits& u = L.Units();
    const float pw = (float)u.PxW, ph = (float)u.PxH;
    float sx = 0.0f, sy = 0.0f, sw = pw, sh = ph;
    if (f.screenW > 0.0f && f.screenH > 0.0f) {
        sx = f.screenX * pw;
        sy = f.screenY * ph;
        sw = f.screenW * pw;
        sh = f.screenH * ph;
    } else {
        // unknown: the top screen fitted to the panel at its own shape, centred
        const float k = std::min(pw / kTopWidth, ph / 240.0f);
        sw = kTopWidth * k;
        sh = 240.0f * k;
        sx = (pw - sw) * 0.5f;
        sy = (ph - sh) * 0.5f;
    }
    if (sw <= 0.0f || sh <= 0.0f) return 0;
    struct Backend {
        MenuDrawList& L;
        float ox, oy, toUnits, bottom = 0.0f;
        void rect(float x, float y, float w, float h, float r, float g, float b, float a) {
            if (w <= 0.0f || h <= 0.0f) return;
            const uint32_t rgb = ((uint32_t)std::lround(r * 255.0f) << 16) |
                                 ((uint32_t)std::lround(g * 255.0f) << 8) | (uint32_t)std::lround(b * 255.0f);
            L.Fill((ox + x) * toUnits, (oy + y) * toUnits, w * toUnits, h * toUnits, rgb, a);
            bottom = std::max(bottom, oy + y + h);
        }
        // a dot of the percentage's characters: a whole number of panel pixels
        static float dot(float pxH) { return std::max(1.0f, std::floor(pxH / 7.0f)); }
        float measure(const char* s, float pxH) {
            const size_t n = strlen(s);
            return n ? dot(pxH) * (float)(n * 6 - 1) : 0.0f;
        }
        void text(const char* s, float x, float y, float pxH, float r, float g, float b, float a) {
            const float d = dot(pxH);
            const float top = std::floor(y + (pxH - d * 7.0f) * 0.5f);
            float left = std::floor(x);
            for (; *s; s++, left += d * 6.0f) {
                const char ch = *s;
                if (ch < 32 || ch > 95) continue;
                const uint32_t* gl = kGlyphs[ch - 32];
                for (int gy = 0; gy < 7; gy++) {
                    const uint32_t bits = gy < 6 ? (gl[0] >> (gy * 5)) & 0x1Fu : gl[1];
                    for (int gx = 0; gx < 5;) {
                        if (!((bits >> (4 - gx)) & 1u)) { gx++; continue; }
                        int end = gx;
                        while (end < 5 && ((bits >> (4 - end)) & 1u)) end++;
                        rect(left + (float)gx * d, top + (float)gy * d, (float)(end - gx) * d, d, r, g, b, a);
                        gx = end;
                    }
                }
            }
        }
    } be{L, std::floor(sx), std::floor(sy), 1.0f / u.PxPerUnit};
    nano_slider::draw(be, sw, sh, nano_slider::kVolume, std::min(f.volumePct, 100), 0);
    return (uint32_t)std::clamp((int)std::ceil(be.bottom), 0, u.PxH);
}

// A notice in the bottom left corner, the menu's message on a card: a ring of dots turning (the
// work goes on) and the words in the system's language.
void Hud::drawToast(MenuDrawList& L, float alpha, float spin, const char* label, uint32_t accent, bool spinner) {
    const float H = L.Units().H;
    const char* text = MenuLang::T(label);
    const float tw = L.TextW(MenuFont::Info, text);
    const float h = 34.0f, x = 18.0f, y = H - 18.0f - h;
    const float ring = 7.0f, cx = x + 17.0f + 2.0f, cy = y + h * 0.5f;
    L.Pill(x, y, 17.0f + ring * 2.0f + 12.0f + tw + 18.0f, h, kDark, 0.86f * alpha);
    constexpr int kDots = 8;
    constexpr float kTwoPi = 6.2831853f;
    const float head = spin - std::floor(spin);
    // (a notice of something that happened, not of work going on, has no ring: a single dot)
    if (!spinner) {
        L.Disc(cx, cy, 3.0f, accent, alpha);
        L.Text(MenuFont::Info, cx + ring + 12.0f, y + 22.0f, text, MenuStyle::Ink, alpha);
        return;
    }
    for (int i = 0; i < kDots; i++) {
        // dot i trails the head by i steps, the tail fading out
        const float ang = (head - (float)i / kDots) * kTwoPi - kTwoPi / 4.0f;
        const float fade = 1.0f - (float)i / kDots;
        L.Disc(cx + std::cos(ang) * ring, cy + std::sin(ang) * ring, 1.6f, accent, alpha * (0.15f + 0.85f * fade * fade));
    }
    L.Text(MenuFont::Info, cx + ring + 12.0f, y + 22.0f, text, MenuStyle::Ink, alpha);
}

} // namespace azahar_nano
