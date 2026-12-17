// Hud: the frame rate counter, the fast forward badge and the short notices on the top panel,
// drawn into the DRM presenter's HUD window (an alpha blended plane over the game; only the
// strips along the panel's top and bottom edges are scanned out). The counter and the badge are
// melonds-nano's performance box (PerfOverlay): its 5x7 pixel font on a dimmed box at the top
// left of the 3DS screen the panel shows, each font pixel a whole number of panel pixels. The
// notices are cards in the in-game menu's look (MenuGfx.h: Inter, its colours). Drawn only when
// something on it changes or moves; the menu's art is read at the first frame that shows
// something.
//
// On a console that is not registered (common/src/NanoLicenseState.h) the HUD also carries the
// "UNREGISTERED DEVICE" badge, which drifts over the whole panel; the bottom panel then has a
// Hud of its own that draws nothing else.
#pragma once

#include <EGL/egl.h>
#include <cstdint>
#include <string>
#include <vector>

#include "MenuGfx.h"

struct ANativeWindow;

namespace azahar_nano {

class Hud {
public:
    // win: the HUD window; bufW/bufH its buffer size; upright: the strip is the
    // left columns of a portrait buffer (drawn rotated like the menu).
    bool init(ANativeWindow* win, int bufW, int bufH, bool upright, bool turn180 = false);
    void shutdown();
    struct Frame {
        // The counter rows (BLIT = panel flips/s, GAME = emulated frames/s, the same two
        // lines as melonds-nano and drastic-nano); "--" until the first second is counted.
        bool fps = false;
        bool haveNumbers = false;
        float blitFps = 0.0f, gameFps = 0.0f;
        // the game runs short of its own rate (GAME in red)
        bool slow = false;
        // The emulated frame number (vertical blanks since the game started) as a "FRAME n"
        // row, redrawn every frame: a recording of the screen then names the exact frame of
        // anything seen (switch frame_counter). < 0: no row.
        long long frameNo = -1;
        // Fast forward: an amber ">>" row heads the box (the box holds only that row with the
        // counter off) and GAME turns amber.
        bool ff = false;
        // The 3DS screen the box sits on, as fractions of the panel as the user sees it
        // (left, top, width, height) and that screen's width in 3DS pixels (400 top, 320
        // bottom). screenW <= 0: unknown, the box goes to the panel's top left corner.
        float screenX = 0.0f, screenY = 0.0f, screenW = 0.0f, screenH = 0.0f;
        int screenPx = 400;
        // "Compiling shaders" notice in the bottom left corner: opacity 0..1 (the
        // caller fades it) and the spinner angle in turns.
        float toastAlpha = 0.0f;
        float spin = 0.0f;
        // RG52 Mini: the touch cursor (TouchCursor.h) - centre and radius as fractions of the
        // HUD's width (x, r) and height (y); amber while R3 touches.
        bool cursor = false, cursorPressed = false;
        float cursorX = 0.0f, cursorY = 0.0f, cursorR = 0.0f;
        // "Saving" notice in the same corner (a save state is being written: the frame
        // drop it brings has a reason on screen); opacity 0..1, faded by the caller.
        float saveAlpha = 0.0f;
        // "State not loaded" in the same corner (a save state the core refused: the game
        // goes on as it was); opacity 0..1, faded by the caller. Outranks the other two.
        float stateFailAlpha = 0.0f;
        // why, when it is the console model (main.cpp gStateFailWhy): 1 the state needs New 3DS
        // mode on, 2 off, 0 not said
        int stateFailWhy = 0;
        // The unregistered badge: the shared picture (NanoLicenseBadge.h) shown at its own
        // size, where the shared rule (nano_license::badgePosition) puts it at badgeTime
        // seconds, in a new colour after every turn at an edge. badgePanel: 0 the top panel,
        // 1 the bottom one, which runs 11 s ahead and three colours on, as in the home, so
        // the two badges never move as one.
        bool badge = false;
        double badgeTime = 0.0;
        int badgePanel = 0;
        // The volume slider (the home's, laid out by the shared NanoSliderHud.h) at the top
        // centre of the screen the box sits on: the level in percent, -1 for no slider.
        int volumePct = -1;
    };
    // Draws the frame and presents it. Returns how far the box reaches down from the panel's
    // top edge in panel pixels (0 without a box): the top strip the presenter has to scan out.
    uint32_t render(const Frame& f);
    /// Destroys the window surface while the HUD is off (its buffers are freed); the next
    /// render makes it again.
    void releaseSurface();
    // The display colour transform for the HUD strip (DRM path: no compositor corrects it).
    void setColorMatrix(const float m[12]) { mMenu.SetColorMatrix(MenuPanel::Top, m); }
    bool ready() const { return mReady; }

private:
    bool makeCurrent();
    // the volume slider; returns its lowest panel row + 1
    uint32_t drawVolume(MenuDrawList& L, const Frame& f);
    void drawToast(MenuDrawList& L, float alpha, float spin, const char* label, uint32_t accent, bool spinner = true);
    // the counter and fast forward box; returns its lowest panel row + 1
    uint32_t drawPerfBox(MenuDrawList& L, const Frame& f);
    void drawBadge(MenuDrawList& L, const Frame& f);
    // makes the badge's picture in this colour and uploads it in place of the last one
    bool makeBadge(int panelShort, int colour);
    void dropBadge();
    // RG52 Mini: the touch cursor (TouchCursor.h)
    void drawCursor(MenuDrawList& L, const Frame& f);
    EGLDisplay mDpy = EGL_NO_DISPLAY;
    EGLSurface mSurf = EGL_NO_SURFACE;
    EGLContext mCtx = EGL_NO_CONTEXT;
    MenuGles mMenu;
    bool mArtTried = false, mArtOk = false;
    bool mReady = false;
    int mBufW = 0, mBufH = 0;
    bool mUpright = false;
    bool mTurn180 = false;
    // what the surface is made from (it is destroyed while the HUD is off)
    EGLConfig mCfg = nullptr;
    ANativeWindow* mWin = nullptr;
    // the size of the buffer last drawn into (the presenter may hand out the top strip alone)
    int mDrawW = 0, mDrawH = 0;
    // the badge's picture as uploaded: made again only when its colour changes
    MenuImage mBadgeImg = NoImage;
    int mBadgeColour = -1, mBadgeW = 0, mBadgeH = 0;
    std::vector<uint8_t> mBadgeRgba;
};

} // namespace azahar_nano
