/*
 * Session-wide hardware state shared by drastic-nano and azahar-nano.
 *
 * core_ctl hold: Qualcomm core_ctl pauses cores of a cluster it judges idle (down to min_cpus).
 * On the RP Duo Lite it kept 2 of the 4 big cores paused most of the time during play, and the
 * emulator then sat runnable 5-11 ms behind its worker threads. For a game session every cluster
 * keeps all its cores (min_cpus = max_cpus); the prior values come back on exit and around sleep.
 * Devices without core_ctl (the RG DS line) are untouched.
 *
 * DP pixel clock trim: the RP Duo Lite's DP panel runs on its own pixel clock, so its vblank sits
 * at an arbitrary, slowly drifting offset from the DSI's. The DP pixel clock source takes a new
 * rate live through debugfs (kHz, no modeset, no blank), which moves the DP's vblank against the
 * DSI's: 85 kHz (0.1%) moves it about 1 ms a second. The untrimmed rate is recorded in a property
 * so a session that died with a trim applied still finds the real base next time.
 */
#pragma once

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <mutex>
#include <string>
#include <thread>
#include <sys/ioctl.h>
#include <time.h>
#include <drm/drm.h>

#include <cutils/properties.h>
#include <log/log.h>

namespace android {
namespace nano_session_hw {

inline long readLong(const char* path, long dflt) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return dflt;
    char b[32] = {0};
    ssize_t n = read(fd, b, sizeof(b) - 1);
    close(fd);
    return n > 0 ? strtol(b, nullptr, 10) : dflt;
}

inline bool writeLong(const char* path, long v) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char b[32];
    int n = snprintf(b, sizeof(b), "%ld", v);
    bool ok = (write(fd, b, n) == n);
    close(fd);
    return ok;
}

constexpr int kMaxCpus = 16;
inline int gSavedCoreCtlMin[kMaxCpus];
inline bool gCoreCtlHeld = false;

// Raise each core_ctl cluster's min_cpus to its max_cpus (no-op when already held or when
// `disableProp` is set to 0).
inline void holdClusterCores(const char* disableProp) {
    if (gCoreCtlHeld || property_get_int32(disableProp, 1) <= 0) return;
    int held = 0;
    for (int cpu = 0; cpu < kMaxCpus; cpu++) {
        gSavedCoreCtlMin[cpu] = -1;
        char minPath[80], maxPath[80];
        snprintf(minPath, sizeof(minPath), "/sys/devices/system/cpu/cpu%d/core_ctl/min_cpus", cpu);
        snprintf(maxPath, sizeof(maxPath), "/sys/devices/system/cpu/cpu%d/core_ctl/max_cpus", cpu);
        const long mn = readLong(minPath, -1), mx = readLong(maxPath, -1);
        if (mn < 0 || mx <= mn) continue;   // no core_ctl on this cpu, or nothing to hold
        if (!writeLong(minPath, mx)) {
            ALOGW("core_ctl cpu%d min_cpus write failed: %s", cpu, strerror(errno));
            continue;
        }
        gSavedCoreCtlMin[cpu] = (int)mn;
        held++;
        ALOGI("core_ctl cluster of cpu%d keeps all %ld cores (min_cpus %ld -> %ld)", cpu, mx, mn, mx);
    }
    gCoreCtlHeld = held > 0;
}

inline void releaseClusterCores() {
    if (!gCoreCtlHeld) return;
    for (int cpu = 0; cpu < kMaxCpus; cpu++) {
        if (gSavedCoreCtlMin[cpu] < 0) continue;
        char minPath[80];
        snprintf(minPath, sizeof(minPath), "/sys/devices/system/cpu/cpu%d/core_ctl/min_cpus", cpu);
        writeLong(minPath, gSavedCoreCtlMin[cpu]);
        gSavedCoreCtlMin[cpu] = -1;
    }
    gCoreCtlHeld = false;
}

constexpr const char* kDpClkPath = "/sys/kernel/debug/clk/disp_cc_mdss_dp_pixel_clk_src/clk_rate";
constexpr const char* kDpClkBaseProp = "sys.gammaos.nano.dp_clk_base";
inline long gDpClkBase = -1, gDpClkSet = -1;

// True once the DP pixel clock can be trimmed (mounts debugfs when needed).
inline bool dpClkReady() {
    if (gDpClkBase > 0) return true;
    if (access(kDpClkPath, W_OK) != 0) {
        mount("debugfs", "/sys/kernel/debug", "debugfs", 0, nullptr);
        if (access(kDpClkPath, W_OK) != 0) return false;
    }
    const long cur = readLong(kDpClkPath, -1);
    if (cur <= 0) return false;
    // A rate within the trim range of the recorded base is a trim left behind; anything else is a
    // new base (another DP mode was set since).
    const long rec = property_get_int32(kDpClkBaseProp, -1);
    const long base = rec > 0 && labs(cur - rec) <= 100 ? rec : cur;
    property_set(kDpClkBaseProp, std::to_string(base).c_str());
    gDpClkBase = base;
    gDpClkSet = cur;
    return true;
}

// Run the DP pixel clock `khz` above its base (no write unless the rate changes).
inline void dpClkTrim(int khz) {
    if (gDpClkBase <= 0) return;
    const long want = gDpClkBase + khz;
    if (want == gDpClkSet) return;
    if (writeLong(kDpClkPath, want)) gDpClkSet = want;
}

inline void dpClkRestore() {
    if (gDpClkBase > 0 && gDpClkSet != gDpClkBase && writeLong(kDpClkPath, gDpClkBase)) gDpClkSet = gDpClkBase;
}

// Trim choice for a phase error in microseconds (> 0: the DP vblank must come earlier), fed once a
// second. Every write retunes the DP pixel clock, and a retune occasionally costs a vblank: writing
// the clock every second with the lock off gave 3.2 dropped bottom-panel frames a minute against 0.
// So the trim takes only three levels and changes as rarely as it can: 85 kHz (0.1%, ~1 ms a
// second) to close a large error, 25 kHz to settle, and the untrimmed clock once the smoothed error
// is under 0.3 ms, kept until it passes 0.7 ms (the untrimmed DP drifts ~3 us a second against the
// DSI, so a held lock writes about once in a few minutes). The error is smoothed over a few seconds
// so second-to-second noise in the measurement does not flip the level.
struct DpClkLock {
    double ema = 0.0;
    bool primed = false;
    int trim = 0;
    int step(int errUs) {
        if (!primed) { ema = errUs; primed = true; }
        else ema += (errUs - ema) * 0.25;
        const double a = ema < 0 ? -ema : ema;
        const int sign = ema < 0 ? -1 : 1;
        if (a > 2500.0) trim = 85 * sign;
        else if (a > 700.0) trim = 25 * sign;
        else if (a < 300.0) trim = 0;
        else if (trim != 0) trim = 25 * sign;   // between the bands: keep settling, never back to 85
        return trim;
    }
};


// DP phase lock with its own measurement (drastic-nano, RP Duo Lite: DSI top panel, DP bottom panel
// behind a bridge, the DP pixel clock trimmable). The DpClkLock above steers on the flip slack the
// presenter samples, which arrives only every 4-5 s and moves a few ms with every late frame; it
// could not learn where the DP matches the DSI and rewrote the clock every 10-20 s, and each retune
// can cost a DP vblank (a bottom panel hitch: a 10 ms hole measured at a trim change).
//
// This lock waits on both CRTCs' vblanks itself (DRM_IOCTL_WAIT_VBLANK, no master needed), so it
// knows the DP's phase against the DSI and both periods exactly, every refresh:
// - centre: the trim at which the DP runs at the DSI's rate, from the period ratio over 10 s or
//   more at a steady trim (centre = trim + clock * (DP period / DSI period - 1));
// - target phase: where the DP vblank must sit against the DSI's for the bottom flips to go out
//   targetUs before it; the presenter's slack samples only set this (the flips' offset from the
//   DSI vblank, smoothed), they no longer drive the clock;
// - control, once a second: the centre while the phase is within 2 ms of the target (until it is
//   back under 0.5 ms), a small step (8 kHz, ~0.1 ms a second) beyond, a large one (60 kHz) past
//   5 ms. The clock is written only when the trim changes, at most once in 30 s for the centre.
// The learned centre is kept in persist.gammaos.nano.dp_clk_center for the next session.
class DpPhaseLock {
public:
    explicit DpPhaseLock(int targetUs) : mTargetUs(targetUs) {}
    void start(int dsiCrtc, int dpCrtc) {
        if (mRun.exchange(true)) return;
        mCenter = property_get_int32("persist.gammaos.nano.dp_clk_center", 0);
        mThreads[0] = std::thread([this, dsiCrtc] { track(0, dsiCrtc); });
        mThreads[1] = std::thread([this, dpCrtc] { track(1, dpCrtc); });
        ALOGI("DP phase lock (vblank measured): centre %+d kHz, target %d us", (int)std::lround(mCenter), mTargetUs);
    }
    void stop() {
        if (!mRun.exchange(false)) return;
        for (auto& t : mThreads) if (t.joinable()) t.join();
    }
    // One presenter slack sample: how long before the next DP vblank a bottom flip went out (us,
    // a flip just after the vblank reads near a whole period).
    void slack(int slackUs) {
        std::lock_guard<std::mutex> lk(mMu);
        mSlackSum += slackUs;   // the flips' offset from the DSI vblank is derived in control()
        mSlackN++;
    }
private:
    struct Track {
        std::atomic<int64_t> lastUs{0};
        std::atomic<uint32_t> lastSeq{0};
        int64_t baseUs = 0; uint32_t baseSeq = 0; int gen = -1;   // period baseline (since the last trim write)
        std::atomic<double> perUs{0.0};
    };
    static int64_t nowUs() {
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
        return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
    }
    void track(int k, int crtc) {
        const int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
        if (fd < 0) return;
        Track& t = mTrk[k];
        int64_t lastCtl = 0;
        while (mRun.load()) {
            union drm_wait_vblank vb;
            memset(&vb, 0, sizeof(vb));
            vb.request.type = (enum drm_vblank_seq_type)(_DRM_VBLANK_RELATIVE |
                (crtc == 1 ? _DRM_VBLANK_SECONDARY :
                 ((crtc << _DRM_VBLANK_HIGH_CRTC_SHIFT) & _DRM_VBLANK_HIGH_CRTC_MASK)));
            vb.request.sequence = 1;
            if (ioctl(fd, DRM_IOCTL_WAIT_VBLANK, &vb) != 0) {
                t.gen = -1;   // panel off: rebuild the baseline after the wake
                usleep(200000);
                continue;
            }
            const int64_t us = (int64_t)vb.reply.tval_sec * 1000000LL + vb.reply.tval_usec;
            const int gen = mGen.load();
            if (t.gen != gen) { t.gen = gen; t.baseUs = us; t.baseSeq = vb.reply.sequence; }
            const uint32_t n = vb.reply.sequence - t.baseSeq;
            if (n >= 120) t.perUs.store((double)(us - t.baseUs) / n);
            t.lastUs.store(us);
            t.lastSeq.store(vb.reply.sequence);
            if (k == 0 && us - lastCtl >= 1000000) { lastCtl = us; control(); }
        }
        close(fd);
    }
    void control() {
        const double p0 = mTrk[0].perUs.load(), p1 = mTrk[1].perUs.load();
        const int64_t t0 = mTrk[0].lastUs.load(), t1 = mTrk[1].lastUs.load();
        const int64_t now = nowUs();
        if (p0 <= 0 || t0 <= 0 || t1 <= 0 || now - t1 > 200000) return;
        // The kernel can put the clock back (a sleep and wake): re-read it now and then and compare
        // with what it read straight after our last write (the rate it reports is rounded, so the
        // requested value never matches exactly).
        bool reset = false;
        if (++mReadTick >= 5) {
            mReadTick = 0;
            const long cur = readLong(kDpClkPath, -1);
            if (cur > 0 && mActualAfterWrite > 0 && labs(cur - mActualAfterWrite) > 2) reset = true;
        }
        // DP phase against the DSI: 0 .. p0
        double ph = std::fmod((double)(t1 - t0), p0);
        if (ph < 0) ph += p0;
        // Target phase from the slack samples: phase - slack is where the flips sit against the
        // DSI vblank; the target puts the DP vblank targetUs after them.
        {
            std::lock_guard<std::mutex> lk(mMu);
            if (mSlackN > 0) {
                double sl = (double)mSlackSum / mSlackN;
                mSlackSum = 0; mSlackN = 0;
                double off = std::fmod(ph - sl, p0); if (off < 0) off += p0;
                if (!mOffPrimed) { mOff = off; mOffPrimed = true; }
                else {
                    double d = off - mOff; if (d > p0 / 2) d -= p0; if (d < -p0 / 2) d += p0;
                    mOff += 0.3 * d; mOff = std::fmod(mOff, p0); if (mOff < 0) mOff += p0;
                }
            }
        }
        if (!mOffPrimed) return;
        double target = std::fmod(mOff + mTargetUs, p0);
        double err = target - ph;                         // > 0: the DP vblank must come later
        if (err > p0 / 2) err -= p0;
        if (err < -p0 / 2) err += p0;
        // Centre from the period ratio (the baseline restarts at every trim write).
        if (p1 > 0 && ++mSteadySecs >= 10) {
            const double clk = (double)(gDpClkBase + (mApplied == 0x7fffffff ? 0 : mApplied));
            const double c = (double)(mApplied == 0x7fffffff ? 0 : mApplied) + clk * (p1 / p0 - 1.0);
            mCenter += 0.7 * (c - mCenter);
            if (mCenter > 200) mCenter = 200;
            if (mCenter < -200) mCenter = -200;
            mSteadySecs = 0;
        }
        const double a = std::fabs(err);
        int dir = err > 0 ? -1 : 1;                       // later DP vblank -> slower clock
        // Near half a period either direction closes the error and the sign flips with noise from
        // one second to the next: keep the direction already chosen there (else the trim bangs
        // between +60 and -60 kHz and never closes).
        if (mBand != 0 && mDir != 0 && a > 0.35 * p0) dir = mDir;
        mDir = dir;
        if (a > 5000) mBand = 2;
        else if (a > 2000) mBand = mBand == 2 ? 2 : 1;
        else if (a < 500) mBand = 0;
        else if (mBand == 2) mBand = 1;
        const int c = (int)std::lround(mCenter);
        int want = c + (mBand == 2 ? 60 * dir : mBand == 1 ? 8 * dir : 0);
        // The centre itself only moves the clock once in 30 s (a write can cost a vblank).
        if (mBand == 0 && want != mApplied && now - mLastWriteUs < 30000000LL &&
            std::abs(want - mApplied) < 4)
            want = mApplied;
        if (want != mApplied || reset) {
            gDpClkSet = -1;   // force the write
            dpClkTrim(want);
            mActualAfterWrite = readLong(kDpClkPath, -1);
            mApplied = want;
            mLastWriteUs = now;
            mGen.fetch_add(1);   // the period baselines restart at the new rate
            mSteadySecs = 0;
            mWrites++;
            if ((int)std::lround(mCenter) != mLastSavedCenter) {
                mLastSavedCenter = (int)std::lround(mCenter);
                property_set("persist.gammaos.nano.dp_clk_center", std::to_string(mLastSavedCenter).c_str());
            }
        }
        static int sLat = -1; if (sLat < 0) sLat = property_get_int32("sys.gammaos.drastic_nano.lat_log", 0);
        if (sLat > 0 && ++mLogTick >= (sLat >= 3 ? 1 : 10)) {
            mLogTick = 0;
            ALOGI("DP phase lock: phase %.0f us (target %.0f), error %+.0f us, trim %+d kHz (centre %+.1f), writes %u",
                  ph, target, err, mApplied, mCenter, mWrites);
        }
    }
    const int mTargetUs;
    std::atomic<bool> mRun{false};
    std::thread mThreads[2];
    Track mTrk[2];
    std::atomic<int> mGen{0};
    std::mutex mMu;
    long long mSlackSum = 0; int mSlackN = 0;
    double mOff = 0; bool mOffPrimed = false;
    double mCenter = 0;
    int mDir = 0;
    int mBand = 0, mApplied = 0x7fffffff, mSteadySecs = 0, mReadTick = 0, mLogTick = 0, mLastSavedCenter = 0x7fffffff;
    int64_t mLastWriteUs = 0;
    long mActualAfterWrite = -1;
    uint32_t mWrites = 0;
};
inline DpPhaseLock* gDpPhaseLock = nullptr;

}  // namespace nano_session_hw
}  // namespace android
