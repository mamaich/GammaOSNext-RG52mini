// The in-game menu (Overlay.h): its windows and thread, the input, and each frame's motion and
// keys (melonds-nano's IngameMenu::Frame(), the pico's timings). The rows are OverlayPages.cpp,
// the drawing OverlayDraw.cpp.
#define LOG_TAG "azahar-nano"

#include "Overlay.h"
#include "OverlayInternal.h"

#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>

#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <cutils/properties.h>
#include <log/log.h>

#include "AzaharNanoApi.h"
#include "MenuKeys.h"
#include "PadMap.h"
#include "MenuLang.h"


namespace azahar_nano {

using MenuLang::F;
using MenuLang::T;
using namespace ovl;

namespace {

// the pico's key repeat: the first after 0.32 s, then every 0.07 s
constexpr float kRepeatFirst = 0.32f, kRepeatEvery = 0.07f;
// the open, the close, a page change, a value nudge (seconds)
constexpr float kOpenS = 0.22f, kCloseS = 0.16f, kPageS = 0.24f, kNudgeS = 0.16f;
// input waits until the drawer is this far in
constexpr float kInputFrom = 0.6f;
// the rows cascading in on the open (OverlayDraw.cpp), while the open is younger than this
constexpr float kCascadeUntil = 0.6f;
// the message: in, then out from 1.9 s to 2.2 s
constexpr float kToastHold = 1.9f, kToastOut = 0.3f;
// the help card fading in for a new row
constexpr float kHelpIn = 0.18f;
// a menu that does not move redraws at least this often (the clock's minute, the battery)
constexpr int64_t kIdleWakeNs = 500000000LL;
// the art: this program's packs (the panel heights melonds-nano has none for, the 3DS words),
// then melonds-nano's (the shared Inter packs and words)
const char* const kArtDirs[2] = {"/system/etc/azahar-nano/menu", "/system/etc/melonds-nano/menu"};

uint32_t KeyOf(int button) {
    switch (button) {
    case AZN_BUTTON_A: return kKeyA;
    case AZN_BUTTON_B: return kKeyB;
    case AZN_BUTTON_X: return kKeyX;
    case AZN_BUTTON_Y: return kKeyY;
    case AZN_BUTTON_START: return kKeyStart;
    case AZN_BUTTON_SELECT: return kKeySelect;
    case AZN_DPAD_UP: return kKeyUp;
    case AZN_DPAD_DOWN: return kKeyDown;
    case AZN_DPAD_LEFT: return kKeyLeft;
    case AZN_DPAD_RIGHT: return kKeyRight;
    case AZN_TRIGGER_L: return kKeyL;
    case AZN_TRIGGER_R: return kKeyR;
    case AZN_BUTTON_ZL: return kKeyZL;
    case AZN_BUTTON_ZR: return kKeyZR;
    default: return 0;
    }
}

}

// ---- the windows ----

bool Overlay::init(ANativeWindow* win, int bufW, int bufH, bool upright, const OverlayActions& a,
                   const std::string& dataDir, bool turn180) {
    mA = a;
    mDataDir = dataDir;
    mBufW = bufW;
    mBufH = bufH;
    mUpright = upright;

    mDpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (mDpy == EGL_NO_DISPLAY || !eglInitialize(mDpy, nullptr, nullptr)) {
        ALOGE("overlay: eglInitialize failed 0x%x", eglGetError());
        return false;
    }
    const EGLint cfgAttrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE,
                               EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                               EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(mDpy, cfgAttrs, &cfg, 1, &n) || n < 1) {
        ALOGE("overlay: no EGL config");
        return false;
    }
    const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    mCtx = eglCreateContext(mDpy, cfg, EGL_NO_CONTEXT, ctxAttrs);
    mCfg = cfg;
    mWinTop = win;
    mSurf = eglCreateWindowSurface(mDpy, cfg, (EGLNativeWindowType)win, nullptr);
    if (mCtx == EGL_NO_CONTEXT || mSurf == EGL_NO_SURFACE) {
        ALOGE("overlay: EGL context/surface failed 0x%x", eglGetError());
        return false;
    }
    if (!makeCurrent()) return false;
    // Logical layout space: the panel as the user sees it, and the 2x2 clip-space matrix (column
    // major) that turns it into the buffer: 90 degrees for the upright (portrait buffer) panel,
    // whose top edge is the buffer's left edge; a panel mounted upside down (turn180) gets the
    // same picture turned, the matrix negated. The loading screen and the menu share it.
    const int logicalW = upright ? bufH : bufW;
    const int logicalH = upright ? bufW : bufH;
    float rot[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    if (upright) { rot[0] = 0.0f; rot[1] = 1.0f; rot[2] = -1.0f; rot[3] = 0.0f; }
    if (turn180) { for (float& v : rot) v = -v; }
    for (int i = 0; i < 4; i++) mRot[0][i] = rot[i];
    mMenu.SetPanel(MenuPanel::Top, logicalW, logicalH, bufW, bufH, rot);
    eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    mViews.assign(kPageCount, View());
    scanGpuDrivers();
    buildPages();
    // The menu's words in the system's language, read now off the game's start (the first
    // T() would read them on the menu's first frame).
    std::thread([] {
        pthread_setname_np(pthread_self(), "az-menu-lang");
        MenuLang::Prefetch();
        // (the first local time reads the time zone files)
        const time_t now = time(nullptr);
        struct tm t;
        localtime_r(&now, &t);
    }).detach();
    mThread = std::thread([this] { threadLoop(); });
    ALOGI("overlay: ready %dx%d upright=%d turn180=%d logical %dx%d", bufW, bufH, upright, turn180,
          logicalW, logicalH);
    return true;
}

bool Overlay::makeCurrent() {
    if (mSurf == EGL_NO_SURFACE && mWinTop && mCfg) {
        mSurf = eglCreateWindowSurface(mDpy, mCfg, (EGLNativeWindowType)mWinTop, nullptr);
        if (mSurf == EGL_NO_SURFACE) ALOGE("overlay: top EGL surface failed again 0x%x", eglGetError());
    }
    if (!eglMakeCurrent(mDpy, mSurf, mSurf, mCtx)) {
        ALOGE("overlay: eglMakeCurrent failed 0x%x", eglGetError());
        return false;
    }
    return true;
}

bool Overlay::makeCurrentBottom() {
    if (mSurfBottom == EGL_NO_SURFACE && mWinBottom && mCfg) {
        mSurfBottom = eglCreateWindowSurface(mDpy, mCfg, (EGLNativeWindowType)mWinBottom, nullptr);
        if (mSurfBottom == EGL_NO_SURFACE) ALOGE("overlay: bottom EGL surface failed again 0x%x", eglGetError());
    }
    return mSurfBottom != EGL_NO_SURFACE && eglMakeCurrent(mDpy, mSurfBottom, mSurfBottom, mCtx);
}

void Overlay::releaseSurfaces() {
    std::lock_guard<std::recursive_mutex> lock(mMu);
    if (mDpy == EGL_NO_DISPLAY || !mCfg || mVisible) return;
    if (mSurf == EGL_NO_SURFACE && mSurfBottom == EGL_NO_SURFACE) return;
    eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (mSurf != EGL_NO_SURFACE) eglDestroySurface(mDpy, mSurf);
    if (mSurfBottom != EGL_NO_SURFACE) eglDestroySurface(mDpy, mSurfBottom);
    mSurf = mSurfBottom = EGL_NO_SURFACE;
    ALOGI("overlay: window surfaces released while nothing is shown");
}

bool Overlay::initBottom(ANativeWindow* win, int bufW, int bufH, bool upright, bool turn180) {
    std::lock_guard<std::recursive_mutex> lock(mMu);
    if (!win || mDpy == EGL_NO_DISPLAY || mCtx == EGL_NO_CONTEXT) return false;
    const EGLint cfgAttrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE,
                               EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                               EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(mDpy, cfgAttrs, &cfg, 1, &n) || n < 1) return false;
    mWinBottom = win;
    mSurfBottom = eglCreateWindowSurface(mDpy, cfg, (EGLNativeWindowType)win, nullptr);
    if (mSurfBottom == EGL_NO_SURFACE) {
        ALOGE("overlay: bottom EGL surface failed 0x%x", eglGetError());
        return false;
    }
    mBufWBottom = bufW;
    mBufHBottom = bufH;
    const int logicalW = upright ? bufH : bufW;
    const int logicalH = upright ? bufW : bufH;
    float rot[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    if (upright) { rot[0] = 0.0f; rot[1] = 1.0f; rot[2] = -1.0f; rot[3] = 0.0f; }
    if (turn180) { for (float& v : rot) v = -v; }
    for (int i = 0; i < 4; i++) mRot[1][i] = rot[i];
    mMenu.SetPanel(MenuPanel::Bottom, logicalW, logicalH, bufW, bufH, rot);
    mHaveBottom = true;
    ALOGI("overlay: bottom panel %dx%d upright=%d turn180=%d (logical %dx%d)", bufW, bufH, upright, turn180,
          logicalW, logicalH);
    return true;
}

// the art read now on the menu's thread (the first notice comes a few seconds into the game's
// start and is drawn on the core's thread: it finds the art ready), once both panels are known
void Overlay::preloadArt() {
    mPreload = true;
    wake();
}

void Overlay::setGameNames(const std::vector<std::string>& names) {
    std::lock_guard<std::recursive_mutex> lock(mMu);
    mGameNames.clear();
    for (const std::string& n : names)
        if (!n.empty()) mGameNames.push_back(n);
    mGameName = mGameNames.empty() ? std::string() : mGameNames.front();
    mGameNameChosen = false;
    if (!mPages.empty()) mPages[kPageTop].title = mGameName;
}

// The first name the art draws whole (the language's pack carries the menu's own words: a name
// in another script, a Japanese title on a German system, would show '?'), else the first.
void Overlay::chooseGameName() {
    if (mGameNameChosen || !mMenuOk) return;
    mGameNameChosen = true;
    for (const std::string& n : mGameNames) {
        if (mMenu.CanDraw(MenuPanel::Top, MenuFont::Title, n)) {
            if (n != mGameName) ALOGI("game title \"%s\" drawn instead of \"%s\" (letters the art lacks)", n.c_str(), mGameName.c_str());
            mGameName = n;
            break;
        }
    }
    if (!mPages.empty()) mPages[kPageTop].title = mGameName;
}

void Overlay::setColorMatrix(const float top[12], const float bottom[12]) {
    std::lock_guard<std::recursive_mutex> lock(mMu);
    for (int i = 0; i < 12; i++) {
        mCm[0][i] = top[i];
        mCm[1][i] = bottom[i];
    }
    mMenu.SetColorMatrix(MenuPanel::Top, mCm[0]);
    mMenu.SetColorMatrix(MenuPanel::Bottom, mCm[1]);
    wake();
}

void Overlay::shutdown() {
    {
        std::lock_guard<std::mutex> lk(mWakeMu);
        mStop = true;
    }
    mWakeCv.notify_all();
    if (mThread.joinable()) mThread.join();
    if (mContentScan.joinable()) mContentScan.join();
    std::lock_guard<std::recursive_mutex> lock(mMu);
    for (AHardwareBuffer*& g : mGrab) {
        if (g) AHardwareBuffer_release(g);
        g = nullptr;
    }
    if (mDpy == EGL_NO_DISPLAY) return;
    if (makeCurrent()) {
        if (mMenuOk) mMenu.ReleaseGl();
        mMenuOk = false;
    }
    eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (mSurfBottom != EGL_NO_SURFACE) eglDestroySurface(mDpy, mSurfBottom);
    mSurfBottom = EGL_NO_SURFACE;
    if (mSurf != EGL_NO_SURFACE) eglDestroySurface(mDpy, mSurf);
    if (mCtx != EGL_NO_CONTEXT) eglDestroyContext(mDpy, mCtx);
    mSurf = EGL_NO_SURFACE;
    mCtx = EGL_NO_CONTEXT;
    mDpy = EGL_NO_DISPLAY;
}

// ---- opening and closing ----

void Overlay::open() {
    std::lock_guard<std::recursive_mutex> lock(mMu);
    if (mVisible) return;
    // the game's frames as the panels show them now (the core is paused): frozen by the
    // menu's thread before its first frame
    for (int p = 0; p < 2; p++) {
        if (mGrab[p]) AHardwareBuffer_release(mGrab[p]);
        mGrab[p] = nullptr;
        if (mA.shownGameFrame && (p == 0 || mHaveBottom)) mGrab[p] = mA.shownGameFrame(p);
        mGrabTf[p] = mGrab[p] && mA.shownGameTransform ? mA.shownGameTransform(p) : 0;
    }
    mFreezePending = true;
    // the capture switches (tests): the motion N times slower, the menu in colour N, the GPU
    // time of each frame measured (a glFinish per frame)
    {
        const std::string slow = mA.getProp ? mA.getProp("sys.gammaos.azahar_nano.menu_slow", "") : "";
        mTimeScale = atof(slow.c_str()) > 1.0 ? 1.0f / (float)atof(slow.c_str()) : 1.0f;
        const std::string col = mA.getProp ? mA.getProp("sys.gammaos.azahar_nano.menu_colour_test", "") : "";
        mColourForced = !col.empty() && isdigit((unsigned char)col[0]) ? std::clamp(atoi(col.c_str()), 0, MenuStyle::NumColours - 1) : -1;
        mTiming = mA.getProp && mA.getProp("sys.gammaos.azahar_nano.menu_timing", "0") == "1";
    }
    mState = StShowing;
    mShow = 0;
    mShowTime = 0;
    mTickerT = 0;
    {
        // keys already held are no presses (their presses came while the menu was closed, so
        // they are not counted as held either: only a new press is)
        std::lock_guard<std::mutex> lk(mInMu);
        mHeld = mLatched = 0;
        mPrevHeld = 0;
        mNavQueue.clear();
        for (Finger& f : mFinger) f.pressedSince = f.tapped = false;
    }
    mTopFinger = mFinger[0].down;
    mTopFingerOn = -1;
    mRepeatKey = 0;
    mChanging = false;
    mNudgeRow = -1;
    mNudgeT = 1;
    mToastT = 10;
    mSlotsShown = 0;
    mBatteryAge = 100;
    mClockMinute = -1;
    mRowTickerT = 0;
    mHelpT = 1;
    mHelpShown.clear();
    mTime = 0;
    mEdit = NumberEdit();
    mRefreshPages = mAfterConfirm = mRebuildDrivers = mRebuildCheats = false;
    mCloseAction = CloseResume;
    mFrames = 0;
    mCpuSum = mCpuMax = mGpuSum = mGpuMax = 0;
    refreshSlots();
    scanGpuDrivers();
    // the game's update and DLC as they are now, and the files next to the game looked for
    // again (on a thread of their own: the rows come when it is done)
    mRebuildContent = false;
    mContentStart.clear();
    readContent();
    startContentScan();
    if (!mPickDir.empty()) pickerRead();
    buildPages();
    // it opens where it was left (the page, every page's row), with no slide
    comeBack();
    mVisible = true;
    ALOGI("menu: opens on %s", placeText().c_str());
    wake();
}

void Overlay::close() {
    std::lock_guard<std::recursive_mutex> lock(mMu);
    // (an install holds the menu open: the game stays paused until the core's thread is done)
    if (mWork.active) {
        toast("Wait for the install to finish");
        wake();
        return;
    }
    endCapture();
    netMenuClosing();
    if (mState == StShowing || mState == StOpen) {
        mState = StHiding;
        wake();
    }
}

void Overlay::requestClose(CloseAction a, int slot) {
    mCloseAction = a;
    mCloseSlot = slot;
    close();
}

// Exit game: gone at once, the panels keep the menu while the session ends.
void Overlay::closeNow() {
    endCapture();
    noteWhereLeft();
    if (mCheatsDirty) {
        mCheatsDirty = false;
        if (mA.cheatsSave) mA.cheatsSave();
    }
    mState = StClosed;
    mShow = 0;
    mVisible = false;
    ALOGI("menu: exit game");
    if (mA.exitGame) mA.exitGame();
}

// after the close slide's last frame: the windows off the panels, the frozen pictures freed, the
// game goes on (with the save, the load or the restart picked)
void Overlay::finishClose() {
    CloseAction act = mCloseAction;
    int slot = mCloseSlot;
    {
        std::lock_guard<std::recursive_mutex> lock(mMu);
        if (mA.setPanelOverlay) {
            mA.setPanelOverlay(0, false);
            if (mHaveBottom) mA.setPanelOverlay(1, false);
        }
        mPanelsOn = false;
        if (makeCurrent()) {
            mMenu.Unfreeze();
            for (SlotInfo& s : mSlotInfo) {
                if (s.image != NoImage) mMenu.RemoveImage(s.image);
                s.image = NoImage;
                s.thumbWhen = -1;
            }
            eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        if (mCheatsDirty) {
            mCheatsDirty = false;
            if (mA.cheatsSave) mA.cheatsSave();
        }
        if (mFrames > 0) {
            ALOGI("menu: closed after %d frames, cpu avg %.2f max %.2f ms%s", mFrames, mCpuSum / mFrames, mCpuMax,
                  mTiming ? "" : " (gpu not timed: sys.gammaos.azahar_nano.menu_timing=1)");
            if (mTiming) ALOGI("menu: gpu avg %.2f max %.2f ms", mGpuSum / mFrames, mGpuMax);
        }
        mVisible = false;
        mCloseAction = CloseResume;
        if (act == CloseRestart) mRestartPending = false;
    }
    // The panels are back on the game: the menu's full-panel buffers are not kept while closed.
    releaseSurfaces();
    switch (act) {
    case CloseSave: if (mA.saveState) mA.saveState(slot); break;
    case CloseLoad: if (mA.loadState) mA.loadState(slot); break;
    case CloseRestart: if (mA.restartGame) mA.restartGame(); break;
    default: if (mA.resume) mA.resume(); break;
    }
}

void Overlay::noteWhereLeft() {
    for (int p : mStack) {
        View& v = mViews[p];
        const std::vector<Row>& rows = mPages[p].rows;
        v.leftOn = v.focus >= 0 && v.focus < (int)rows.size() ? rows[v.focus].label : std::string();
    }
}

void Overlay::comeBack() {
    if (mStack.empty()) mStack.assign(1, kPageTop);
    // a question, the keyboard or an install's page is not come back to: the page that asked is
    while (mStack.size() > 1 && (mStack.back() == kPageConfirm || mStack.back() == kPageKeyboard ||
                                 mStack.back() == kPageContentWork))
        mStack.pop_back();
    for (int p : mStack) {
        View& v = mViews[p];
        const std::vector<Row>& rows = mPages[p].rows;
        const int n = (int)rows.size();
        // the row left, found by its label when the list changed under it (the one of that name
        // nearest to where it was), else the place it had
        if (!v.leftOn.empty() && (v.focus < 0 || v.focus >= n || rows[v.focus].label != v.leftOn)) {
            int best = -1;
            for (int i = 0; i < n; i++)
                if (rows[i].label == v.leftOn && (best < 0 || abs(i - v.focus) < abs(best - v.focus))) best = i;
            if (best >= 0) v.focus = best;
        }
        v.focus = std::clamp(v.focus, 0, std::max(0, n - 1));
        keepInView(p);
        // the focus and the scroll stand where they are, no glide
        v.focusYSet = false;
    }
}

std::string Overlay::placeText() const {
    if (mStack.empty() || mPages.empty()) return "nothing";
    const int p = mStack.back();
    const View& v = mViews[p];
    const std::vector<Row>& rows = mPages[p].rows;
    const std::string label = v.focus >= 0 && v.focus < (int)rows.size() ? rows[v.focus].label : std::string();
    return "\"" + mPages[p].title + "\", row " + std::to_string(v.focus) + " \"" + label + "\"";
}

std::string Overlay::pageTitle(int page) const {
    const Page& pg = mPages[page];
    return pg.rawTitle ? pg.title : std::string(T(pg.title));
}

// ---- the pages and the focus ----

void Overlay::keepInView(int page) {
    View& v = mViews[page];
    const int rows = (int)mPages[page].rows.size();
    const int nv = mViewRows;
    if (v.focus < v.scrollTarget) v.scrollTarget = v.focus;
    else if (v.focus >= v.scrollTarget + nv) v.scrollTarget = v.focus - nv + 1;
    v.scrollTarget = std::clamp(v.scrollTarget, 0, std::max(0, rows - nv));
}

void Overlay::step(int dir) {
    const int p = mStack.back();
    const int n = (int)mPages[p].rows.size();
    if (n <= 0) return;
    View& v = mViews[p];
    v.focus = ((v.focus + dir) % n + n) % n;
    keepInView(p);
}

void Overlay::enter(int page) {
    if (mStack.empty()) mStack.assign(1, kPageTop);
    mLeftPageId = mStack.back();
    mLeftPage = mPages[mLeftPageId];
    mLeftView = mViews[mLeftPageId];
    mLeftTitle = pageTitle(mLeftPageId);
    mStack.push_back(page);
    mLeftTickerT = mTickerT;
    mTickerT = 0;
    View& v = mViews[page];
    // (a page opened fresh starts at its top, but one come back to keeps its place)
    if (page == kPageConfirm || page == kPageKeyboard) v = View();
    v.focus = std::clamp(v.focus, 0, std::max(0, (int)mPages[page].rows.size() - 1));
    keepInView(page);
    v.focusYSet = false;
    mChanging = true;
    mChangeDir = 1;
    mChangeT = 0;
    mNudgeRow = -1;
    mEdit = NumberEdit();
}

void Overlay::back() {
    if (mStack.size() <= 1) {
        close();
        return;
    }
    // (the file picker climbs to the folder it opened in before its page is left)
    if (mStack.back() == kPageContentFiles && pickerBack()) return;
    mLeftPageId = mStack.back();
    mLeftPage = mPages[mLeftPageId];
    mLeftView = mViews[mLeftPageId];
    mLeftTitle = pageTitle(mLeftPageId);
    mStack.pop_back();
    mLeftTickerT = mTickerT;
    mTickerT = 0;
    mViews[mStack.back()].focusYSet = false;
    mChanging = true;
    mChangeDir = -1;
    mChangeT = 0;
    mNudgeRow = -1;
    mEdit = NumberEdit();
}

void Overlay::changeValue(int dir) {
    const int p = mStack.back();
    View& v = mViews[p];
    std::vector<Row>& rows = mPages[p].rows;
    if (v.focus < 0 || v.focus >= (int)rows.size()) return;
    Row& r = rows[v.focus];
    if (r.slotRow) {
        mSlot = ((mSlot - 1 + dir) % kSlots + kSlots) % kSlots + 1;
        // the two rows say the new slot
        for (Row& s : mPages[kPageTop].rows)
            if (s.slotRow) s.text = slotText(mSlot);
    } else if (r.kind == ROW_PAGE) {
        if (dir > 0 && r.page >= 0) enter(r.page);
        else if (dir > 0 && r.activate) r.activate();   // (a folder of the file picker)
        return;
    } else if (r.kind == ROW_CHOICE && !r.choices.empty()) {
        const int n = (int)r.choices.size();
        if (r.stopAtEnds) {
            const int next = r.sel + dir;
            if (next < 0 || next >= n) return;
            r.sel = next;
        } else {
            r.sel = ((r.sel + dir) % n + n) % n;
        }
        if (r.change) r.change(r.sel);
    } else if (r.kind == ROW_NUMBER) {
        const double nv = nextNumber(r.num, dir);
        if (sameNumber(nv, r.num.value) || !r.setNumber) return;
        r.setNumber(nv);
    } else {
        return;
    }
    mNudgeRow = v.focus;
    mNudgeDir = dir;
    mNudgeT = 0;
}

void Overlay::select() {
    const int p = mStack.back();
    View& v = mViews[p];
    std::vector<Row>& rows = mPages[p].rows;
    if (v.focus < 0 || v.focus >= (int)rows.size()) return;
    Row& r = rows[v.focus];
    switch (r.kind) {
    case ROW_PAGE:
        if (r.page >= 0) enter(r.page);
        else if (r.activate) r.activate();   // (a folder of the file picker)
        break;
    case ROW_CHOICE:
        changeValue(+1);
        break;
    case ROW_NUMBER:
        // A types an exact value into the row's template; a row without one steps like Right.
        if (!r.num.mask.empty()) beginEdit(p, v.focus);
        else changeValue(+1);
        break;
    case ROW_ACTION:
        if (r.activate) r.activate();
        break;
    default:
        break;
    }
}

void Overlay::toast(const std::string& english) {
    mToastText = T(english);
    mToastT = 0;
}

// ---- the save-state slots ----

// which slots hold a state, from when (the core writes the files; a picture next to each)
void Overlay::refreshSlots() {
    for (int s = 1; s <= kSlots; s++) {
        SlotInfo& in = mSlotInfo[s];
        const std::string path = mA.statePath ? mA.statePath(s) : std::string();
        struct stat st {};
        in.used = !path.empty() && stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
        in.when = in.used ? (int64_t)st.st_mtime : 0;
    }
}

// The slot's picture, both panels' frozen pictures scaled to mThumbW across, written next to
// the state file before the save is made (binary PPM, <state file>.thumb): the picture the
// Save state / Load state rows show for it.
void Overlay::writeThumb(int slot) {
    const std::string path = mA.statePath ? mA.statePath(slot) : std::string();
    if (path.empty() || !mMenuOk || !makeCurrent()) return;
    std::vector<uint8_t> rgba;
    int h = 0;
    if (!mMenu.ReadThumb(mThumbW, rgba, h)) return;
    const std::string tmp = path + ".thumb.tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) {
        ALOGW("menu: the slot's picture %s cannot be written", tmp.c_str());
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", mThumbW, h);
    std::vector<uint8_t> row((size_t)mThumbW * 3);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < mThumbW; x++)
            memcpy(&row[(size_t)x * 3], &rgba[((size_t)y * mThumbW + x) * 4], 3);
        fwrite(row.data(), 1, row.size(), f);
    }
    const bool ok = fflush(f) == 0;
    fclose(f);
    if (!ok || rename(tmp.c_str(), (path + ".thumb").c_str()) != 0) {
        unlink(tmp.c_str());
        return;
    }
    ALOGI("menu: slot %d picture %dx%d", slot, mThumbW, h);
}

// ---- the battery and the clock ----

void Overlay::readBattery(float dt) {
    mBatteryAge += dt;
    if (mBatteryAge < 20.0f) return;
    mBatteryAge = 0;
    DIR* d = opendir("/sys/class/power_supply");
    if (!d) return;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        const std::string base = std::string("/sys/class/power_supply/") + e->d_name;
        char type[32] = {};
        if (FILE* f = fopen((base + "/type").c_str(), "r")) {
            if (!fgets(type, sizeof(type), f)) type[0] = 0;
            fclose(f);
        }
        if (strncmp(type, "Battery", 7) != 0) continue;
        int cap = -1;
        if (FILE* f = fopen((base + "/capacity").c_str(), "r")) {
            if (fscanf(f, "%d", &cap) != 1) cap = -1;
            fclose(f);
        }
        char status[32] = {};
        if (FILE* f = fopen((base + "/status").c_str(), "r")) {
            if (!fgets(status, sizeof(status), f)) status[0] = 0;
            fclose(f);
        }
        mBattery = cap;
        mCharging = strncmp(status, "Charging", 8) == 0 || strncmp(status, "Full", 4) == 0;
        break;
    }
    closedir(d);
}

const std::string& Overlay::clockText() {
    const time_t now = time(nullptr);
    const int64_t minute = (int64_t)now / 60;
    if (minute != mClockMinute) {
        mClockMinute = minute;
        // the home's 12 / 24 hour choice (its mirror of the system setting, 1 = 12 hour)
        mClock12 = mA.getProp && mA.getProp("persist.gammaos.nano.clock12", "0") == "1";
        struct tm t;
        localtime_r(&now, &t);
        char b[48];
        if (mClock12)
            snprintf(b, sizeof(b), "%d:%02d %s", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min, T(t.tm_hour < 12 ? "AM" : "PM"));
        else
            snprintf(b, sizeof(b), "%02d:%02d", t.tm_hour, t.tm_min);
        mClock = b;
    }
    return mClock;
}

// ---- input ----

bool Overlay::onButton(int button, bool pressed) {
    if (!mVisible) return false;
    const uint32_t k = KeyOf(button);
    if (k) {
        std::lock_guard<std::mutex> lk(mInMu);
        if (pressed) {
            mHeld |= k;
            mLatched |= k;
        } else {
            mHeld &= ~k;
        }
    }
    wake();
    return true;
}

void Overlay::onCapture(int phys) {
    {
        std::lock_guard<std::mutex> lk(mInMu);
        mCaptured = phys;
    }
    wake();
}

// ---- "press a button" (the Button Mapping page) ----

constexpr float kCaptureS = 5.0f;

void Overlay::beginCapture(int fn) {
    if (!mA.captureButton) return;
    {
        std::lock_guard<std::mutex> lk(mInMu);
        mCaptured = -1;
    }
    mCapture.active = true;
    mCapture.fn = fn;
    mCapture.left = kCaptureS;
    mCapture.shown = 0;
    mA.captureButton(true);
    ALOGI("menu: press a button for %s", padmap::funcKey(fn));
}

void Overlay::endCapture() {
    if (!mCapture.active) return;
    mCapture.active = false;
    if (mA.captureButton) mA.captureButton(false);
}

// One frame of the wait: the control that was pressed is bound, a touch or the time running
// out gives it up. The row counts the seconds down meanwhile.
void Overlay::captureFrame(float dt, bool touched) {
    int phys = -1;
    {
        std::lock_guard<std::mutex> lk(mInMu);
        phys = mCaptured;
        mCaptured = -1;
    }
    const int fn = mCapture.fn;
    if (phys >= 0) {
        mCapture.active = false;
        const padmap::Table before = padmap::load();
        const int was = phys < padmap::kPhysCount ? before.fn[phys] : padmap::kFnNone;
        if (!padmap::bind(fn, phys)) {
            toast("The menu needs a button: bind the menu to another one first");
        } else {
            if (mA.padMapChanged) mA.padMapChanged();
            if (was != padmap::kFnNone && was != fn && padmap::boundPhys(before, fn) != padmap::kNoPhys)
                toast("Bound; the two buttons swapped");
            else
                toast("Bound");
        }
        mRefreshPages = true;
        return;
    }
    mCapture.left -= dt;
    if (touched || mCapture.left <= 0.0f) {
        endCapture();
        toast("No button pressed");
        mRefreshPages = true;
        return;
    }
    // the row says what it waits for, and for how long
    const int secs = (int)ceilf(mCapture.left);
    if (secs != mCapture.shown) {
        mCapture.shown = secs;
        for (Row& r : mPages[fn >= padmap::kFnMenu ? kPageHotkeys : kPageMapping].rows) {
            if (r.label != padmap::funcLabel(fn)) continue;
            r.text = F("Press a button (%d)", secs);
            r.rawText = true;
        }
    }
}

void Overlay::toUpright(int panel, float nx, float ny, float& ux, float& uy) const {
    // the scanout frame's position through the inverse of the buffer's turn (a rotation: its
    // transpose)
    const float* R = mRot[panel & 1];
    const float cx = nx * 2.0f - 1.0f, cy = 1.0f - ny * 2.0f;
    const float dx = R[0] * cx + R[1] * cy, dy = R[2] * cx + R[3] * cy;
    ux = (dx + 1.0f) * 0.5f;
    uy = (1.0f - dy) * 0.5f;
}

bool Overlay::onTouch(int panel, float nx, float ny, bool pressed) {
    if (!mVisible) return false;
    if (panel < 0 || panel > 1) return true;
    {
        std::lock_guard<std::mutex> lk(mInMu);
        Finger& f = mFinger[panel];
        toUpright(panel, nx, ny, f.x, f.y);
        if (pressed) {
            f.down = true;
            f.pressedSince = true;
        } else {
            f.down = false;
            // a touch that came and went between two frames
            if (f.pressedSince) f.tapped = true;
        }
    }
    wake();
    return true;
}

bool Overlay::onTouchMove(int panel, float nx, float ny) {
    if (!mVisible) return false;
    if (panel < 0 || panel > 1) return true;
    {
        std::lock_guard<std::mutex> lk(mInMu);
        Finger& f = mFinger[panel];
        if (f.down) toUpright(panel, nx, ny, f.x, f.y);
    }
    wake();
    return true;
}

void Overlay::nav(const std::string& cmd) {
    {
        std::lock_guard<std::mutex> lk(mInMu);
        mNavQueue.push_back(cmd);
    }
    wake();
}

void Overlay::requestShot(const std::string& prefix) {
    {
        std::lock_guard<std::mutex> lk(mInMu);
        mShotPrefix = prefix;
    }
    wake();
}

void Overlay::render() {
    wake();
}

void Overlay::takeInput(uint32_t& held, uint32_t& pressed, Finger (&f)[2], std::vector<std::string>& nav) {
    std::lock_guard<std::mutex> lk(mInMu);
    held = mHeld;
    pressed = mLatched;
    mLatched = 0;
    for (int i = 0; i < 2; i++) {
        f[i] = mFinger[i];
        mFinger[i].pressedSince = false;
        mFinger[i].tapped = false;
    }
    nav.swap(mNavQueue);
}

// a test hook's command as the keys and touches of this frame (or done here: row:, type:)
void Overlay::runNav(const std::string& cmd, uint32_t& pressed, uint32_t& fire) {
    static const struct { const char* name; uint32_t key; bool dir; } kKeys[] = {
        {"up", kKeyUp, true}, {"down", kKeyDown, true}, {"left", kKeyLeft, true}, {"right", kKeyRight, true},
        {"accept", kKeyA, false}, {"a", kKeyA, false}, {"cancel", kKeyB, false}, {"b", kKeyB, false},
        {"x", kKeyX, false}, {"y", kKeyY, false}, {"l", kKeyL, false}, {"r", kKeyR, false},
        {"zl", kKeyZL, false}, {"zr", kKeyZR, false}, {"start", kKeyStart, false}, {"select", kKeySelect, false},
    };
    for (const auto& k : kKeys) {
        if (cmd == k.name) {
            pressed |= k.key;
            if (k.dir) fire |= k.key;
            return;
        }
    }
    const int p = mStack.back();
    if (cmd.compare(0, 4, "row:") == 0) {
        const std::string want = lowerCase(cmd.substr(4));
        const std::vector<Row>& rows = mPages[p].rows;
        for (int i = 0; i < (int)rows.size(); i++) {
            if (lowerCase(rows[i].label).compare(0, want.size(), want) == 0) {
                mViews[p].focus = i;
                keepInView(p);
                break;
            }
        }
        return;
    }
    if (cmd.compare(0, 5, "type:") == 0 && p == kPageKeyboard) {
        const std::string text = cmd.substr(5);
        for (size_t i = 0; i < text.size(); i++) {
            const uint32_t cp = (unsigned char)text[i];
            if (cp < 0x80 && !mKb.Type(mKbField, cp, mTime)) ALOGW("menu: no key types '%c'", (char)cp);
        }
        keyboardResult(MenuKeyboard::Result::Edited);
        return;
    }
    float x = 0, y = 0;
    if (cmd.compare(0, 4, "tap:") == 0 && sscanf(cmd.c_str() + 4, "%f,%f", &x, &y) == 2) {
        // (a touch on the lower panel, down and up, upright fractions)
        if (p == kPageKeyboard && mHaveBottom) {
            const MenuUnits& u = mMenu.Units(MenuPanel::Bottom);
            mKb.Touch(mKbField, true, false, x * u.W, y * u.H, mTime);
            keyboardResult(mKb.Touch(mKbField, false, false, x * u.W, y * u.H, mTime));
        }
        return;
    }
    if (cmd.compare(0, 5, "tapt:") == 0 && sscanf(cmd.c_str() + 5, "%f,%f", &x, &y) == 2) {
        drawerTouch(true, false, x, y);
        drawerTouch(false, false, x, y);
        return;
    }
    ALOGW("menu: nav \"%s\" is not a command", cmd.c_str());
}

// the upper panel's touch on the drawer (melonds-nano's DrawerTouch): a finger on a row
// focuses it, lifted on it selects it as A does; on the title of a sub-page it goes back
void Overlay::drawerTouch(bool down, bool tapped, float fx, float fy) {
    const bool wasDown = mTopFinger;
    mTopFinger = down;
    const MenuUnits& u = mMenu.Units(MenuPanel::Top);
    if (u.W <= 0 || (!down && !tapped && !wasDown)) return;
    const int p = mStack.back();
    View& v = mViews[p];
    const std::vector<Row>& rows = mPages[p].rows;
    const float x = fx * u.W, y = fy * u.H;
    int on = -1;
    if (x >= 0.0f && x < u.DrawerW()) {
        if (y >= MenuStyle::RowY0 && y < listBottom()) {
            const int i = (int)floorf((y - MenuStyle::RowY0) / MenuStyle::RowPitch + v.scroll);
            if (i >= 0 && i < (int)rows.size()) on = i;
        } else if (y >= MenuStyle::RowY0 - 90.0f && y < MenuStyle::RowY0 - 8.0f && mStack.size() > 1) {
            on = -2;
        }
    }
    // (the keyboard page takes its keys from the lower panel: only the title here)
    if (p == kPageKeyboard && on >= 0) on = -1;
    const bool tap = tapped && !down && !wasDown;
    if (down && !wasDown) mTopFingerOn = on;
    if (down) {
        // the focus follows the finger along the row it went down on
        if (on >= 0 && on == mTopFingerOn && v.focus != on) v.focus = on;
        return;
    }
    const int was = tap ? on : mTopFingerOn;
    mTopFingerOn = -1;
    if (on != was || on == -1) return;
    ALOGI("menu: touch on %s", on == -2 ? "the title: back" : ("row " + std::to_string(on) + " \"" + rows[on].label + "\"").c_str());
    if (on == -2) {
        // (the keyboard's page goes back as its Cancel does: a search keeps what was typed)
        if (p == kPageKeyboard) keyboardResult(MenuKeyboard::Result::Cancel);
        else back();
        return;
    }
    v.focus = on;
    select();
}

// ---- one frame ----

void Overlay::frame(float rawDt) {
    const float dt = std::clamp(rawDt, 0.0f, MenuAnim::MaxDt) * mTimeScale;
    if (mState == StShowing || mState == StOpen) netFrame(rawDt);
    switch (mState) {
    case StShowing:
        mShow += dt / kOpenS;
        mShowTime += dt;
        if (mShow >= 1.0f) {
            mShow = 1.0f;
            mState = StOpen;
        }
        break;
    case StOpen:
        mShowTime += dt;
        break;
    case StHiding:
        mShow -= dt / kCloseS;
        if (mShow <= 0.0f) {
            mShow = 0.0f;
            mState = StClosed;
            // where the next opening comes back to
            noteWhereLeft();
        }
        break;
    default:
        break;
    }
    mToastT += dt;
    mTickerT += dt;
    mTime += dt;
    mNudgeT = std::min(1.0f, mNudgeT + dt / kNudgeS);
    if (mChanging) {
        mChangeT += dt / kPageS;
        if (mChangeT >= 1.0f) {
            mChangeT = 1.0f;
            mChanging = false;
            mLeftPage = Page();
        }
    }
    readBattery(rawDt);
    if (mStack.empty()) mStack.assign(1, kPageTop);

    uint32_t held = 0, pressedNow = 0;
    Finger f[2];
    std::vector<std::string> navs;
    takeInput(held, pressedNow, f, navs);

    // the glides
    {
        const int p = mStack.back();
        View& v = mViews[p];
        const int n = (int)mPages[p].rows.size();
        if (v.focus >= n) v.focus = std::max(0, n - 1);
        const float focusY = (float)v.focus * MenuStyle::RowPitch;
        if (!v.focusYSet) {
            v.focusY = focusY;
            v.scroll = (float)v.scrollTarget;
            v.focusYSet = true;
        }
        v.focusY = MenuAnim::Follow(v.focusY, focusY, dt, 0.05f);
        v.scroll = MenuAnim::Follow(v.scroll, (float)v.scrollTarget, dt, 0.01f);
        // the slot preview shows while a Save / Load row has the focus; the slots are looked
        // at again twice a second meanwhile (the core writes a save in the background, a few
        // seconds after the menu closed for it)
        const bool slotRow = v.focus >= 0 && v.focus < n && mPages[p].rows[v.focus].slotRow;
        mSlotsShown = std::clamp(mSlotsShown + (slotRow ? dt : -dt) / 0.15f, 0.0f, 1.0f);
        mSlotsAge += rawDt;
        if (slotRow && mSlotsAge >= 0.5f) {
            mSlotsAge = 0;
            refreshSlots();
            for (Row& s : mPages[kPageTop].rows)
                if (s.slotRow) s.text = slotText(mSlot);
        }
    }

    // keys: not while the drawer is still coming in, nor while it leaves
    if (mState == StHiding || mState == StClosed || (mState == StShowing && mShow < kInputFrom)) {
        if (!navs.empty() && mState == StShowing) {
            // (a test hook's commands wait for the drawer)
            std::lock_guard<std::mutex> lk(mInMu);
            mNavQueue.insert(mNavQueue.begin(), navs.begin(), navs.end());
        }
        navs.clear();
        mPrevHeld = held;
        mRepeatKey = 0;
        // (a finger already on the drawer is not a touch on a row)
        mTopFinger = f[0].down;
        mTopFingerOn = -1;
        mPrevBottomDown = f[1].down;
    } else {
        uint32_t pressed = (held & ~mPrevHeld) | pressedNow;
        mPrevHeld = held;
        const uint32_t dirs = kKeyUp | kKeyDown | kKeyLeft | kKeyRight;
        uint32_t fire = 0;
        if (pressed & dirs) {
            // the newest direction leads; it repeats while held
            mRepeatKey = (pressed & kKeyUp) ? kKeyUp : (pressed & kKeyDown) ? kKeyDown : (pressed & kKeyLeft) ? kKeyLeft : kKeyRight;
            mRepeatHeld = 0;
            mRepeatNext = kRepeatFirst;
            fire = mRepeatKey;
        } else if (mRepeatKey && (held & mRepeatKey)) {
            mRepeatHeld += dt;
            if (mRepeatHeld >= mRepeatNext) {
                mRepeatNext += kRepeatEvery;
                fire = mRepeatKey;
            }
        } else {
            mRepeatKey = 0;
        }
        // the test hooks' commands, as keys of this frame or done at once
        for (const std::string& c : navs) runNav(c, pressed, fire);
        const int p = mStack.back();
        const bool capturing = mCapture.active;
        if (p == kPageKeyboard) {
            // (the keys are the keyboard's once the page is in; none while it slides)
            if (!mChanging) {
                MenuKeyboard::Result r = MenuKeyboard::Result::None;
                if ((pressed & kKeyB) && mKbPurpose == KbSearch) {
                    // B closes the search's keyboard and keeps what was typed (melonds-nano's)
                    r = MenuKeyboard::Result::Cancel;
                } else {
                    r = mKb.Keys(mKbField, pressed, fire, mTime);
                }
                if (mHaveBottom && (f[1].down || f[1].tapped || mPrevBottomDown)) {
                    const MenuUnits& u = mMenu.Units(MenuPanel::Bottom);
                    const MenuKeyboard::Result t = mKb.Touch(mKbField, f[1].down, f[1].tapped, f[1].x * u.W, f[1].y * u.H, mTime);
                    if (t != MenuKeyboard::Result::None) r = t;
                }
                mPrevBottomDown = f[1].down;
                keyboardResult(r);
            }
        } else if (mWork.active) {
            // (an install runs: its page follows the core's thread, the keys only say to wait)
            if (!mChanging) contentWorkFrame(rawDt, pressed);
        } else if (mCapture.active) {
            // (the keys are the capture's: the one pressed is bound, none moves the menu)
            if (!mChanging) captureFrame(rawDt, f[0].tapped || f[1].tapped || f[0].pressedSince || f[1].pressedSince);
        } else if (mEdit.active) {
            if (fire) editKey(fire);
            if (pressed & kKeyA) editKey(kKeyA);
            else if (pressed & kKeyB) editKey(kKeyB);
        } else {
            if (fire == kKeyUp) step(-1);
            else if (fire == kKeyDown) step(+1);
            else if (fire == kKeyLeft) changeValue(-1);
            else if (fire == kKeyRight) changeValue(+1);
            if (pressed & (kKeyZL | kKeyZR)) {
                // ten rows at a time through a long list (the cheats)
                View& v = mViews[p];
                const int n = (int)mPages[p].rows.size();
                v.focus = std::clamp(v.focus + ((pressed & kKeyZL) ? -10 : 10), 0, std::max(0, n - 1));
                keepInView(p);
            }
            if (pressed & kKeyA) select();
            else if (pressed & kKeyB) back();
            else if (pressed & kKeyX) {
                // X takes the focused row's binding away (a row of the Button Mapping page)
                const View& v = mViews[p];
                const std::vector<Row>& rows = mPages[p].rows;
                if (v.focus >= 0 && v.focus < (int)rows.size() && rows[v.focus].clear) rows[v.focus].clear();
            }
        }
        if (capturing || mWork.active)
            mTopFinger = f[0].down;   // (a touch gave the capture up, it is no touch on a row)
        else if (!mChanging)
            drawerTouch(f[0].down, f[0].tapped, f[0].x, f[0].y);
        else
            mTopFinger = f[0].down;
    }

    // what the press asked for once its row is no longer running
    if (mAfterConfirm) {
        mAfterConfirm = false;
        mRefreshPages = false;
        // back to the page that asked (the question slides out), every row read again: an
        // override changes the value of every row
        back();
        scanGpuDrivers();
        buildPages(true);
        if (mStack.back() == kPageCheatRemove) {
            bool any = false;
            for (const CheatEntry& e : mCheats) any |= e.custom;
            if (!any) mStack.pop_back();
        }
        if (mStack.back() == kPageTop) {
            const std::vector<Row>& top = mPages[kPageTop].rows;
            for (size_t i = 0; i < top.size(); i++)
                if (top[i].label.find("Per-Game Override") != std::string::npos) mViews[kPageTop].focus = (int)i;
        }
        for (int pg : mStack) keepInView(pg);
    }
    if (mRebuildDrivers) {
        // a driver was imported: the list of packages changed; back to the page of the GPU driver
        mRebuildDrivers = false;
        mRefreshPages = false;
        back();
        scanGpuDrivers();
        buildPages(false);
    }
    if (mRebuildCheats) {
        mRebuildCheats = false;
        buildCheatPages(false);
    }
    // Updates and DLC: an install that was confirmed starts now (its question has slid out), a
    // folder picked is shown, the search's files and a changed list become rows
    if (!mContentStart.empty()) beginContentWork();
    if (mPickGo) {
        mPickGo = false;
        pickerShow(mPickGoDir, mPickGoSlide, mPickGoFocus);
    }
    takeContentScan();
    if (mRebuildContent) {
        mRebuildContent = false;
        buildContentPages();
        // (the top page's row says what there is)
        for (Row& t : mPages[kPageTop].rows)
            if (t.page == kPageContent) t.text = contentSummary();
        for (int pg : {kPageContent, kPageContentFiles, kPageContentWork}) {
            View& v = mViews[pg];
            v.focus = std::clamp(v.focus, 0, std::max(0, (int)mPages[pg].rows.size() - 1));
            keepInView(pg);
        }
    }
    if (mRefreshPages) {
        // A row changed a setting: every page shows the values as they are now (a change can
        // move another row, a per-game override changes them all), and the game behind the
        // menu is drawn again with it (a screen shader, the layout)
        mRefreshPages = false;
        refreshSlots();
        refreshPages();
        requestRefreeze();
    }
    mRefreezeLeft = std::max(0.0f, mRefreezeLeft - rawDt);
    for (const std::string& c : navs) ALOGI("menu: nav %s: %s", c.compare(0, 5, "type:") == 0 ? "type:..." : c.c_str(), placeText().c_str());

    // the focused row's ticker starts from the left again whenever the focus moves
    {
        const int p = mStack.back();
        const int at[3] = {(int)mStack.size(), p, mViews[p].focus};
        if (memcmp(at, mRowTickerAt, sizeof(at)) != 0) {
            memcpy(mRowTickerAt, at, sizeof(at));
            mRowTickerT = 0;
        } else {
            mRowTickerT += dt;
        }
        // the help card of the focused row (or the editor's) fades in anew when it changes
        const std::vector<Row>& rows = mPages[p].rows;
        const int fo = mViews[p].focus;
        const std::string help = mEdit.active ? editHint() : fo >= 0 && fo < (int)rows.size() ? rows[fo].hint : std::string();
        if (help != mHelpShown) {
            mHelpShown = help;
            mHelpT = 0;
        } else {
            mHelpT = std::min(1.0f, mHelpT + dt / kHelpIn);
        }
    }
}

// The paused core draws its frame again with the settings as they are now (after the settings
// load the change asked for, in that order on its thread); the presenter keeps that frame and
// refreeze() takes it as the new frozen game, panel by panel, as each one arrives.
void Overlay::requestRefreeze() {
    if (!mA.redrawGame || !mA.gameFrameSerial) return;
    for (int p = 0; p < 2; p++) mRefreezeSerial[p] = mA.gameFrameSerial(p);
    mRefreezeLeft = 1.5f;
    mA.redrawGame();
}

void Overlay::refreeze() {
    if (mRefreezeLeft <= 0.0f || !mMenuOk) return;
    for (int p = 0; p < 2; p++) {
        if (p == 1 && !mHaveBottom) continue;
        const uint64_t s = mA.gameFrameSerial(p);
        if (s == mRefreezeSerial[p]) continue;
        mRefreezeSerial[p] = s;
        AHardwareBuffer* g = mA.shownGameFrame ? mA.shownGameFrame(p) : nullptr;
        if (!g) continue;
        mMenu.Freeze(p == 0 ? MenuPanel::Top : MenuPanel::Bottom, g,
                     mA.shownGameTransform ? mA.shownGameTransform(p) : 0);
        AHardwareBuffer_release(g);
        ALOGI("menu: panel %d frozen again after a presentation change", p);
    }
}

bool Overlay::animating() const {
    if (mRefreezeLeft > 0.0f) return true;
    if (mCapture.active) return true;   // the seconds count down
    if (mWork.active) return true;      // the install's bar and its seconds
    if (mState != StOpen || mChanging || mNudgeT < 1.0f || mToastT < kToastHold + kToastOut || mShowTime < kCascadeUntil ||
        mHelpT < 1.0f || mRepeatKey || mTicked)
        return true;
    if (mSlotsShown > 0.0f && mSlotsShown < 1.0f) return true;
    if (!mStack.empty() && mStack.back() == kPageKeyboard) return true;   // the caret blinks
    const View& v = mViews[mStack.empty() ? 0 : mStack.back()];
    if (v.focusY != (float)v.focus * MenuStyle::RowPitch || v.scroll != (float)v.scrollTarget) return true;
    return mPrevHeld != 0 || mTopFinger;
}

// ---- the thread ----

void Overlay::wake() {
    {
        std::lock_guard<std::mutex> lk(mWakeMu);
        mWake = true;
    }
    mWakeCv.notify_all();
}

void Overlay::renderFrame() {
    std::unique_lock<std::recursive_mutex> lock(mMu);
    static int64_t sLast = 0;
    const int64_t t0 = monoNs();
    if (!mVisible) {
        sLast = 0;
        return;
    }
    // the closing frame was drawn (the drawer gone, the game as it was): the windows off
    if (mState == StClosed) {
        lock.unlock();
        finishClose();
        sLast = 0;
        return;
    }
    const float dt = sLast ? (float)(t0 - sLast) * 1e-9f : 0.0f;
    sLast = t0;
    if (!makeCurrent()) return;
    if (mFreezePending) {
        mFreezePending = false;
        if (loadArt()) {
            mMenu.SetColorMatrix(MenuPanel::Top, mCm[0]);
            mMenu.SetColorMatrix(MenuPanel::Bottom, mCm[1]);
            mMenu.Freeze(MenuPanel::Top, mGrab[0], mGrabTf[0]);
            if (mHaveBottom) mMenu.Freeze(MenuPanel::Bottom, mGrab[1], mGrabTf[1]);
            // the slot pictures: both panels' pictures at 160 across
            const MenuUnits& t = mMenu.Units(MenuPanel::Top);
            const MenuUnits& b = mMenu.Units(MenuPanel::Bottom);
            mThumbH = (int)lroundf((float)mThumbW * (float)t.PxH / (float)std::max(1, t.PxW)) +
                      (mHaveBottom && b.PxW > 0 ? (int)lroundf((float)mThumbW * (float)b.PxH / (float)b.PxW) : 0);
        }
        for (AHardwareBuffer*& g : mGrab) {
            if (g) AHardwareBuffer_release(g);
            g = nullptr;
        }
        if (!mMenuOk) {
            // (nothing to draw with: the game goes on at once)
            eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            mState = StClosed;
            lock.unlock();
            finishClose();
            return;
        }
        // the windows on the panels before their first frame (a frame queued before is dropped)
        if (mA.setPanelOverlay) {
            mA.setPanelOverlay(0, true);
            if (mHaveBottom) mA.setPanelOverlay(1, true);
        }
        mPanelsOn = true;
    }
    chooseGameName();
    frame(dt);
    refreeze();
    if (!mVisible) {
        // (gone at once: Exit game)
        eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        return;
    }
    draw();
    std::string shot;
    {
        std::lock_guard<std::mutex> lk(mInMu);
        shot.swap(mShotPrefix);
    }
    mMenu.Render(MenuPanel::Top);
    if (!shot.empty()) mMenu.Shot(MenuPanel::Top, shot + "_top.ppm");
    int64_t tGpu0 = 0;
    if (mTiming) {
        tGpu0 = monoNs();
        glFinish();
    }
    const double cpuTop = (double)(monoNs() - t0) / 1e6;
    if (!eglSwapBuffers(mDpy, mSurf)) ALOGE("overlay: eglSwapBuffers failed 0x%x", eglGetError());
    double cpuBottom = 0;
    if (mHaveBottom && makeCurrentBottom()) {
        const int64_t t1 = monoNs();
        mMenu.Render(MenuPanel::Bottom);
        if (!shot.empty()) mMenu.Shot(MenuPanel::Bottom, shot + "_bottom.ppm");
        if (mTiming) glFinish();
        cpuBottom = (double)(monoNs() - t1) / 1e6;
        if (!eglSwapBuffers(mDpy, mSurfBottom)) ALOGE("overlay: bottom eglSwapBuffers failed 0x%x", eglGetError());
    }
    eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (!shot.empty()) ALOGI("menu: shot %s_top.ppm%s", shot.c_str(), mHaveBottom ? " and _bottom.ppm" : "");
    const double cpu = cpuTop + cpuBottom;
    mFrames++;
    mCpuSum += cpu;
    mCpuMax = std::max(mCpuMax, cpu);
    if (mTiming) {
        const double gpu = (double)(monoNs() - tGpu0) / 1e6 - cpuBottom;
        mGpuSum += gpu;
        mGpuMax = std::max(mGpuMax, gpu);
    }
}

void Overlay::threadLoop() {
    pthread_setname_np(pthread_self(), "az-menu");
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(mWakeMu);
            if (!mVisible && !mPreload) mWakeCv.wait(lk, [this] { return mStop || mWake; });
            if (mStop) return;
            mWake = false;
        }
        if (mPreload) {
            mPreload = false;
            std::lock_guard<std::recursive_mutex> lock(mMu);
            // (a lower priority than the game's threads: it is ready long before it is needed)
            setpriority(PRIO_PROCESS, 0, 10);
            if (makeCurrent()) {
                loadArt();
                eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            }
            setpriority(PRIO_PROCESS, 0, 0);
        }
        if (!mVisible) continue;
        const int64_t t0 = monoNs();
        renderFrame();
        if (!mVisible) continue;
        bool moving;
        {
            std::lock_guard<std::recursive_mutex> lock(mMu);
            moving = animating() || mState == StClosed;
        }
        std::unique_lock<std::mutex> lk(mWakeMu);
        if (moving) {
            // the next frame one panel refresh after this one began (a key or a touch does not
            // hurry it: the motion keeps its pace)
            double per = mA.framePeriodNs ? mA.framePeriodNs() : 0.0;
            if (per < 4e6 || per > 50e6) per = 1e9 / 60.0;
            const int64_t next = t0 + (int64_t)per;
            const int64_t now = monoNs();
            if (next > now) mWakeCv.wait_for(lk, std::chrono::nanoseconds(next - now), [this] { return mStop; });
        } else {
            // still: a frame on the next input, else when the minute may have turned
            mWakeCv.wait_for(lk, std::chrono::nanoseconds(kIdleWakeNs), [this] { return mStop || mWake; });
        }
        if (mStop) return;
    }
}

// ---- the notices (the panels' overlay windows, before the game and while it waits) ----

std::vector<std::string> Overlay::artDirs() {
    // (tests: sys.gammaos.azahar_nano.menu_assets=<dir> is read first, packs and words)
    std::vector<std::string> dirs;
    char test[PROPERTY_VALUE_MAX] = {};
    property_get("sys.gammaos.azahar_nano.menu_assets", test, "");
    if (test[0]) dirs.push_back(test);
    dirs.push_back(kArtDirs[0]);
    dirs.push_back(kArtDirs[1]);
    return dirs;
}

bool Overlay::loadArt() {
    if (!mMenuTried) {
        mMenuTried = true;
        mMenuOk = mMenu.Load(artDirs());
        if (!mMenuOk) ALOGE("menu: no art for the menu: it cannot be drawn");
        mMenu.SetColorMatrix(MenuPanel::Top, mCm[0]);
        mMenu.SetColorMatrix(MenuPanel::Bottom, mCm[1]);
    }
    return mMenuOk;
}

void Overlay::renderNotice(const Notice& n) {
    std::lock_guard<std::recursive_mutex> lock(mMu);
    if (mVisible || mDpy == EGL_NO_DISPLAY || !makeCurrent()) return;
    if (!loadArt()) {
        eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        return;
    }
    mColourNow = colour();
    drawNotice(n);
    mMenu.Render(MenuPanel::Top);
    if (!eglSwapBuffers(mDpy, mSurf)) ALOGE("overlay: eglSwapBuffers failed 0x%x", eglGetError());
    if (mHaveBottom && makeCurrentBottom()) {
        mMenu.Render(MenuPanel::Bottom);
        if (!eglSwapBuffers(mDpy, mSurfBottom)) ALOGE("overlay: bottom eglSwapBuffers failed 0x%x", eglGetError());
    }
    eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    std::string shot;
    {
        std::lock_guard<std::mutex> lk(mInMu);
        shot.swap(mShotPrefix);
    }
    if (!shot.empty()) {
        // (the frame just shown, drawn again for the capture)
        if (makeCurrent()) {
            mMenu.Render(MenuPanel::Top);
            mMenu.Shot(MenuPanel::Top, shot + "_top.ppm");
        }
        if (mHaveBottom && makeCurrentBottom()) {
            mMenu.Render(MenuPanel::Bottom);
            mMenu.Shot(MenuPanel::Bottom, shot + "_bottom.ppm");
        }
        eglMakeCurrent(mDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        ALOGI("notice: shot %s", shot.c_str());
    }
}

} // namespace azahar_nano
