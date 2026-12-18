/*
    Copyright 2016-2026 melonDS team, GammaOS

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#include "Audio.h"

#include <aaudio/AAudio.h>
#include <android/log.h>
#include <dlfcn.h>
#include <time.h>
#include <math.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "DrmScanout.h"
#include "NDS.h"

namespace MelonNano
{

namespace
{
constexpr uint32_t kRingFrames = 8192;     // 170 ms at 48 kHz, a power of two
constexpr double kMaxSkew = 0.005;
constexpr int kCallbackPrio = 82;
// splicing
constexpr int kHistFrames = 512;    // already written output the next block's repeats may reach back into
constexpr int kXFade = 192;         // crossfade and match window, 4 ms
constexpr int kMinLag = 96;         // 2 ms (500 Hz)
constexpr int kMaxLag = 480;        // 10 ms (100 Hz), <= kHistFrames
// the gentle path
constexpr int kBlend = 240;         // crossfade and match window, 5 ms, a multiple of 4
constexpr int kBlendLong = 480;     // the pace's, 10 ms (the longest PickSplice takes)
constexpr int kBlendShort = 64;     // the callback's when little is queued, 1.3 ms
constexpr int kPickStep = 48;       // places tried in a block, a multiple of 4
constexpr float kQuietAmp = 150.0f; // pieces below this level count as alike
constexpr float kGateLo = 0.03f;    // how unlike the two pieces of a joint may be: with a small debt
constexpr float kGateHi = 0.25f;    // and with a large one
constexpr int kDebtSmall = 96;      // below this the skew alone makes it up
constexpr int kDebtLarge = 1200;
constexpr int kLagRoom = 192;       // a joint may add this much even for a smaller debt (more lags to choose from)
constexpr int kHurryStart = 96;     // the lowest trough this far under the level where the callback bridges: hurry
constexpr int kHurryFull = 288;     // this much further any joint is taken
// the pace (FeedGentle)
constexpr double kPaceFeeds = 60;   // the window, in feeds (a second at full speed)
constexpr double kPaceOn = 0.006;   // the stretch from which the pace takes over (0.6 %)
constexpr double kPaceOff = 0.003;  // ... and below which it lets go to the skew
constexpr double kPaceMax = 0.5;
constexpr float kPaceGateLo = 0.06f;
constexpr double kGentleSkew = 0.0025;   // 4.3 cents

// sum of a[i] * b[i]
float Dot(const float* a, const float* b, int n)
{
    int i = 0;
    float sum = 0;
#if defined(__aarch64__)
    float32x4_t acc = vdupq_n_f32(0.0f);
    for (; i + 4 <= n; i += 4)
        acc = vfmaq_f32(acc, vld1q_f32(a + i), vld1q_f32(b + i));
    sum = vaddvq_f32(acc);
#endif
    for (; i < n; i++)
        sum += a[i] * b[i];
    return sum;
}

// The lag search of AudioOut::Splice (see there), with its arithmetic spelt
// out: the coarse scores (every second lag, every second frame) sum their
// products fused (fma), the fine ones (three lags, every frame) and the
// window's energy ea round each product before it is added, all in frame
// order; a coarse score is xy / sqrt(fma(eb * ea, 0.5, 1)), a fine one
// xy / sqrt(eb * ea + 1). The coarse scores are taken eight lags at a time,
// one lag per vector lane, so each lane sums in the same order as one lag
// on its own.
int SpliceLag(const int16_t* x, int t, int maxLag, bool insert, float ea)
{
    auto mono = [x](int i) { return (float)x[i * 2] + (float)x[i * 2 + 1]; };
    int best = maxLag;
    float bestS = -2;
#if defined(__aarch64__)
    {
        // Only frames of t's parity are read by the coarse scores: q[o + m]
        // holds the one at t - 2m (insert) or t + 2m, so that lag L + 2j
        // reads its frame t -+ (L + 2j) + i at m = (L -+ i) / 2 + j, lanes
        // j = 0..7 next to each other, and the window's frame t + i at
        // m = -+i / 2. Lags past maxLag (the last lanes) read zeros where
        // they would go outside the block and are not looked at.
        const int lastL = kMinLag + ((maxLag - kMinLag) / 16) * 16;   // the last group's first lag
        const int lo = insert ? -(kXFade / 2) : 0;
        const int hi = insert ? lastL / 2 + 7 : (lastL + kXFade) / 2 + 7;
        float q[(kMaxLag + kXFade) / 2 + 16];
        const int o = -lo;
        const int dir = insert ? -2 : 2;
        const int len = insert ? t + kXFade : t + maxLag + kXFade;   // frames that may be read
        for (int m = lo; m <= hi; m++)
        {
            const int p = t + dir * m;
            q[o + m] = (p >= 0 && p < len) ? mono(p) : 0.0f;
        }
        const float32x4_t one = vdupq_n_f32(1.0f), half = vdupq_n_f32(0.5f), vea = vdupq_n_f32(ea);
        // frame t + i of the window and t -+ L + i of lag L, i = 0, 2, 4, ...
        const int step = insert ? -1 : 1;
        for (int L = kMinLag; L <= maxLag; L += 16)
        {
            float32x4_t xy0 = vdupq_n_f32(0.0f), xy1 = xy0, eb0 = xy0, eb1 = xy0;
            const float* pa = &q[o];
            const float* pb = &q[o + L / 2];
            for (int n = 0; n < kXFade / 2; n++)
            {
                const float32x4_t va = vld1q_dup_f32(pa);
                const float32x4_t vb0 = vld1q_f32(pb), vb1 = vld1q_f32(pb + 4);
                xy0 = vfmaq_f32(xy0, va, vb0);
                eb0 = vfmaq_f32(eb0, vb0, vb0);
                xy1 = vfmaq_f32(xy1, va, vb1);
                eb1 = vfmaq_f32(eb1, vb1, vb1);
                pa += step;
                pb += step;
            }
            float sc[8];
            vst1q_f32(sc, vdivq_f32(xy0, vsqrtq_f32(vfmaq_f32(one, vmulq_f32(eb0, vea), half))));
            vst1q_f32(sc + 4, vdivq_f32(xy1, vsqrtq_f32(vfmaq_f32(one, vmulq_f32(eb1, vea), half))));
            for (int j = 0; j < 8 && L + 2 * j <= maxLag; j++)
            {
                if (sc[j] > bestS) { bestS = sc[j]; best = L + 2 * j; }
            }
        }
    }
#else
    for (int lag = kMinLag; lag <= maxLag; lag += 2)
    {
        const int b = insert ? t - lag : t + lag;
        float xy = 0, eb = 0;
        for (int i = 0; i < kXFade; i += 2)
        {
            const float va = mono(t + i), vb = mono(b + i);
            xy = fmaf(va, vb, xy);
            eb = fmaf(vb, vb, eb);
        }
        const float sc = xy / sqrtf(fmaf(eb * ea, 0.5f, 1.0f));
        if (sc > bestS) { bestS = sc; best = lag; }
    }
#endif
    // refine around the coarse pick at full resolution
    const int c = best;
    bestS = -2;
    for (int lag = std::max(kMinLag, c - 1); lag <= std::min(maxLag, c + 1); lag++)
    {
        const int b = insert ? t - lag : t + lag;
        float xy = 0, eb = 0;
        for (int i = 0; i < kXFade; i++)
        {
            const float va = mono(t + i), vb = mono(b + i);
            const float pab = va * vb;
            const float pbb = vb * vb;
            xy += pab;
            eb += pbb;
        }
        const float e = eb * ea;
        const float sc = xy / sqrtf(e + 1.0f);
        if (sc > bestS) { bestS = sc; best = lag; }
    }
    return best;
}
}

// Both audio services are registered with the service manager (asked without waiting for
// a missing one). A game resumed at boot starts before the audio server does, and opening
// a stream then waits for it: see Init().
static bool AudioServerUp()
{
    using CheckFn = void* (*)(const char*);
    using DropFn = void (*)(void*);
    static CheckFn check = nullptr;
    static DropFn drop = nullptr;
    static bool looked = false;
    if (!looked)
    {
        looked = true;
        if (void* lib = dlopen("libbinder_ndk.so", RTLD_NOW))
        {
            check = (CheckFn)dlsym(lib, "AServiceManager_checkService");
            drop = (DropFn)dlsym(lib, "AIBinder_decStrong");
        }
    }
    if (!check)
        return true;   // no way to ask: open at once, as before
    for (const char* name : {"media.audio_flinger", "media.audio_policy"})
    {
        void* b = check(name);
        if (!b)
            return false;
        if (drop)
            drop(b);
    }
    return true;
}

// system_server's scheduling policy service is registered (asked without waiting). The
// audio server asks it for the callback thread's priority when a low latency stream
// registers that thread, and waits for it: a stream opened earlier in the boot (a Quick
// Resume) stayed in STARTING, without one callback, until system_server was up.
static bool SchedulingServiceUp()
{
    using CheckFn = void* (*)(const char*);
    using DropFn = void (*)(void*);
    static CheckFn check = nullptr;
    static DropFn drop = nullptr;
    static bool looked = false;
    if (!looked)
    {
        looked = true;
        if (void* lib = dlopen("libbinder_ndk.so", RTLD_NOW))
        {
            check = (CheckFn)dlsym(lib, "AServiceManager_checkService");
            drop = (DropFn)dlsym(lib, "AIBinder_decStrong");
        }
    }
    if (!check)
        return true;
    void* b = check("scheduling_policy");
    if (!b)
        return false;
    if (drop)
        drop(b);
    return true;
}

static double BootSeconds()
{
    timespec ts {};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

// The audio server is not up (a Quick Resume at boot): the game starts at once and its
// sound has nowhere to go until the server answers; the stream is then opened on the
// helper thread a reopen uses, and Feed() takes it over the same way. The home reads
// the marker below from this program to know it may start it this early.
void AudioOut::StartDeferredOpen()
{
    // (to logcat: a service has no stderr, and this is how a resume at boot is checked)
    __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "audio: gammaos.late_audio=1: the audio server is not up "
                        "at %.3f s after boot, the game starts without it", BootSeconds());
    ReopenT0 = NowUs();
    ReopenWasExclusive = false;
    DeferredOpen = true;
    Stream = nullptr;
    ReopenState.store(1, std::memory_order_release);
    Reopener = std::thread([this]()
    {
        pthread_setname_np(pthread_self(), "mn-audioopen");
        // (two minutes: far beyond any boot; the game then stays silent)
        for (int i = 0; i < 2400 && !StopDeferred.load(std::memory_order_relaxed) && !AudioServerUp(); i++)
            usleep(50000);
        bool ok = false;
        if (!StopDeferred.load(std::memory_order_relaxed) && AudioServerUp())
        {
            __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "audio: the audio server answers at %.3f s after boot",
                                BootSeconds());
            ReadPos.store(WritePos.load(std::memory_order_relaxed), std::memory_order_release);
            ok = Open(true);
            if (!ok)
                ok = Open(false);
        }
        ReopenOk = ok;
        ReopenState.store(2, std::memory_order_release);
    });
}

bool AudioOut::Init(int targetMs)
{
    TargetMs = targetMs;
    RingFrames = kRingFrames;
    if (const char* e = getenv("MELONDS_AUDIO_PACE_BLEND"))
        PaceBlend = std::clamp(atoi(e) / 4 * 4, kMinLag, kBlendLong);
    if (const char* e = getenv("MELONDS_AUDIO_PACE_STEP"))
        PaceStep = std::clamp(atoi(e) / 4 * 4, 4, kPickStep);
    Ring.assign(RingFrames * 2, 0);
    WritePos = 0;
    ReadPos = 0;
    // the callback never allocates: everything it may queue, the history and
    // the repeats of one bridge
    Bridging.Reserve(kHistFrames + RingFrames + 8 * kMaxLag);
    Feeding.Reserve(kHistFrames + 4096);
    FfTail.assign((size_t)kFadeFrames * 2, 0);
    if (!AudioServerUp())
    {
        StartDeferredOpen();
        return true;
    }
    // exclusive (MMAP) first; a stream whose callback never runs (seen from a
    // native process on the RG DS Plus) is reopened shared
    if (!Open(true))
        return false;
    for (int i = 0; i < 60 && Callbacks.load() == 0; i++)
        usleep(5000);
    if (Callbacks.load() == 0)
    {
        fprintf(stderr, "audio: no callback from the %s stream in 300 ms, reopening shared\n",
                IsExclusive ? "exclusive" : "shared");
        AAudioStream_close((AAudioStream*)Stream);
        Stream = nullptr;
        if (!Open(false))
            return false;
        for (int i = 0; i < 60 && Callbacks.load() == 0; i++)
            usleep(5000);
        if (Callbacks.load() == 0)
            fprintf(stderr, "audio: the shared stream has not called back yet either\n");
    }
    fprintf(stderr, "audio: AAudio %d Hz, %s, burst %d, buffer %d frames, ring target %d frames (%.1f ms)\n",
            Rate, IsExclusive ? "exclusive (MMAP)" : "shared", Burst, BufFrames, TargetFrames.load(),
            TargetFrames.load() * 1000.0 / Rate);
    return true;
}

bool AudioOut::Open(bool exclusive)
{
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK)
    {
        fprintf(stderr, "audio: AAudio_createStreamBuilder failed\n");
        return false;
    }
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    // While Android is still booting (see SchedulingServiceUp()) a plain shared stream,
    // which registers no thread with the audio server and so plays at once; Feed() asks
    // again every second and reopens on the low latency stream when the service is there.
    BootStream = !SchedulingServiceUp();
    if (BootStream)
    {
        exclusive = false;
        __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "audio: Android is still booting at %.3f s (no scheduling policy "
                            "service), a plain shared stream for now", BootSeconds());
    }
    AAudioStreamBuilder_setPerformanceMode(b, BootStream ? AAUDIO_PERFORMANCE_MODE_NONE : AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(b, exclusive ? AAUDIO_SHARING_MODE_EXCLUSIVE : AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, 48000);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setContentType(b, AAUDIO_CONTENT_TYPE_SONIFICATION);
    AAudioStreamBuilder_setDataCallback(b, (AAudioStream_dataCallback)DataCallback, this);
    AAudioStreamBuilder_setErrorCallback(b, (AAudioStream_errorCallback)ErrorCallback, this);
    AAudioStream* s = nullptr;
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK || !s)
    {
        fprintf(stderr, "audio: openStream failed: %s\n", AAudio_convertResultToText(r));
        return false;
    }
    Stream = (AAudioStreamStruct*)s;
    Rate = AAudioStream_getSampleRate(s);
    IsExclusive = AAudioStream_getSharingMode(s) == AAUDIO_SHARING_MODE_EXCLUSIVE;
    Burst = AAudioStream_getFramesPerBurst(s);
    // two bursts: the smallest buffer that survives one late callback
    AAudioStream_setBufferSizeInFrames(s, Burst * 2);
    BufFrames = AAudioStream_getBufferSizeInFrames(s);
    // the fill level just before a frame's samples arrive: two bursts for the
    // callback's own granularity plus the requested margin for frame jitter
    // (the gentle path steers the lowest trough, not the average one, and
    // needs half the margin for the same queue)
    TargetFrames.store(2 * Burst + Rate * TargetMs / (Gentle ? 2000 : 1000));
    Primed = false;
    LowCount = LowNext = 0;
    Spare = 0;
    ResetPace();
    Boosted = false;
    FillAvg = -1;
    Integral = 0;
    r = AAudioStream_requestStart(s);
    if (r != AAUDIO_OK)
    {
        fprintf(stderr, "audio: requestStart failed: %s\n", AAudio_convertResultToText(r));
        AAudioStream_close(s);
        Stream = nullptr;
        return false;
    }
    return true;
}

void AudioOut::SetVolume(int percent)
{
    percent = std::clamp(percent, 0, 100);
    Gain.store(percent * 256 / 100, std::memory_order_relaxed);
}

int AudioOut::DataCallback(AAudioStreamStruct* stream, void* user, void* data, int32_t frames)
{
    AudioOut* self = static_cast<AudioOut*>(user);
    self->Callbacks.fetch_add(1, std::memory_order_relaxed);
    // lift the callback thread above the emulator and the render worker
    // (FIFO 80) as drastic-nano boostOwnAudioThreads does (FIFO 82). AAudio
    // registers this thread with audioserver, which has system_server put it
    // at SCHED_FIFO 2 with SCHED_RESET_ON_FORK; that flag rides along in
    // sched_getscheduler's result, so the policy must be masked before it is
    // compared. The request is asynchronous and could land after the first
    // callback, so the level is checked again every 256 callbacks (~1.3 s).
    if (!self->Boosted.load(std::memory_order_relaxed) || (++self->BoostCheck & 255) == 0)
    {
        self->Boosted.store(true, std::memory_order_relaxed);
        sched_param cur {};
        int pol = sched_getscheduler(0) & ~SCHED_RESET_ON_FORK;
        sched_getparam(0, &cur);
        if (self->RealTime &&
            (pol == SCHED_OTHER || ((pol == SCHED_FIFO || pol == SCHED_RR) && cur.sched_priority < kCallbackPrio)))
        {
            sched_param sp {};
            sp.sched_priority = kCallbackPrio;
            if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0)
                self->BoostErrno.store(errno, std::memory_order_relaxed);
            pol = sched_getscheduler(0) & ~SCHED_RESET_ON_FORK;
            sched_getparam(0, &cur);
        }
        self->CallbackSched.store((pol << 8) | cur.sched_priority, std::memory_order_relaxed);
    }

    int16_t* out = static_cast<int16_t*>(data);
    // (the debug capture, MELONDS_AUDIO_DUMP, of what a paused callback hands out)
    auto capturePaused = [self, out, frames]()
    {
        if (self->CapOut.empty())
            return;
        const size_t take = std::min(self->CapOut.size() - self->CapOutN, (size_t)frames * 2);
        memcpy(self->CapOut.data() + self->CapOutN, out, take * 2);
        self->CapOutN += take;
        self->CapOutPos += frames;
    };
    // paused and faded out: silence, nothing counted (see Pause())
    const int pauseState = self->PauseState.load(std::memory_order_acquire);
    if (pauseState == 2)
    {
        memset(out, 0, (size_t)frames * 4);
        capturePaused();
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    if (self->FadeInReq.exchange(false, std::memory_order_acq_rel))
        self->FadeInDone = 0;
    uint64_t w = self->WritePos.load(std::memory_order_acquire);
    uint64_t r = self->ReadPos.load(std::memory_order_relaxed);
    uint64_t avail = w - r;
    if (pauseState == 1)
    {
        // what is queued, faded to nothing over kFadeFrames (at the volume
        // set, see SetVolume()), then the rest dropped
        const uint32_t n = (uint32_t)std::min<uint64_t>(avail, (uint64_t)frames);
        const uint32_t mask = self->RingFrames - 1;
        const int gain = self->Gain.load(std::memory_order_relaxed);
        for (uint32_t i = 0; i < n; i++)
        {
            const int left = std::max(0, kFadeFrames - (self->FadeOutDone + (int)i));
            const uint32_t idx = (uint32_t)((r + i) & mask) * 2;
            out[i * 2 + 0] = (int16_t)((((self->Ring[idx + 0] * gain) >> 8) * left) / kFadeFrames);
            out[i * 2 + 1] = (int16_t)((((self->Ring[idx + 1] * gain) >> 8) * left) / kFadeFrames);
        }
        if (n < (uint32_t)frames)
            memset(out + n * 2, 0, (size_t)(frames - n) * 4);
        self->FadeOutDone += (int)n;
        if (self->FadeOutDone >= kFadeFrames || n < (uint32_t)frames)
        {
            self->ReadPos.store(w, std::memory_order_release);
            self->PauseState.store(2, std::memory_order_release);
        }
        else
            self->ReadPos.store(r + n, std::memory_order_release);
        capturePaused();
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    if (!self->Primed.load(std::memory_order_relaxed))
    {
        if (avail < (uint64_t)self->TargetFrames.load(std::memory_order_relaxed) + (uint64_t)frames)
        {
            memset(out, 0, (size_t)frames * 4);
            return AAUDIO_CALLBACK_RESULT_CONTINUE;
        }
        self->Primed.store(true, std::memory_order_relaxed);
    }
    // A fast forward ended (SetFastForward(false)): the queue goes back to the
    // usual level, from the oldest audio queued to the newest over one
    // crossfade, made in place at the new position (the feed side only ever
    // writes past WritePos; the lock keeps its history read out of the way)
    if (self->JumpTo.load(std::memory_order_acquire) != 0 && self->TailLock.try_lock())
    {
        const uint64_t to = self->JumpTo.exchange(0, std::memory_order_acq_rel);
        w = self->WritePos.load(std::memory_order_acquire);
        if (to > r && to < w)
        {
            // (never longer than the jump: the two sides do not overlap)
            const uint32_t xf = (uint32_t)std::min<uint64_t>({(uint64_t)kFadeFrames, (uint64_t)frames, w - to, to - r});
            const uint32_t mask = self->RingFrames - 1;
            for (uint32_t i = 0; i < xf; i++)
            {
                const float g = (i + 0.5f) / xf;
                const uint32_t a = (uint32_t)((r + i) & mask) * 2, b = (uint32_t)((to + i) & mask) * 2;
                for (int ch = 0; ch < 2; ch++)
                {
                    const float v = self->Ring[a + ch] * (1.0f - g) + self->Ring[b + ch] * g;
                    self->Ring[b + ch] = (int16_t)std::clamp(lrintf(v), -32768L, 32767L);
                }
            }
            // (the debug capture: where in what was played, how far, what stayed queued, the ring position)
            self->NoteCb('J', self->CapOutPos, (int)(to - r), (int)(w - to), (int)to);
            r = to;
        }
        avail = w - r;
        self->TailLock.unlock();
    }
    if (!self->CapOut.empty() && self->CapOutPos == 0)
        self->NoteCb('P', r, 0, 0);     // the ring position of the capture's first frame
    self->QueuedSum.fetch_add(avail, std::memory_order_relaxed);
    self->QueuedCount.fetch_add(1, std::memory_order_relaxed);
    // less than this callback and the next queued: the next block is late
    if (avail < 2 * (uint64_t)frames && frames <= (int32_t)self->RingFrames / 4 && self->TailLock.try_lock())
    {
        self->Bridge(frames);
        self->TailLock.unlock();
        w = self->WritePos.load(std::memory_order_acquire);
        avail = w - r;
    }
    uint32_t n = (uint32_t)std::min<uint64_t>(avail, (uint64_t)frames);
    const uint32_t mask = self->RingFrames - 1;
    for (uint32_t i = 0; i < n; i++)
    {
        uint32_t idx = (uint32_t)((r + i) & mask) * 2;
        out[i * 2 + 0] = self->Ring[idx + 0];
        out[i * 2 + 1] = self->Ring[idx + 1];
    }
    const int gain = self->Gain.load(std::memory_order_relaxed);
    if (gain != 256)
    {
        // below 100 %: never louder, so no clipping
        for (uint32_t i = 0; i < n * 2; i++)
            out[i] = (int16_t)((out[i] * gain) >> 8);
    }
    if (n < (uint32_t)frames)
    {
        memset(out + n * 2, 0, (size_t)(frames - n) * 4);
        self->Underruns.fetch_add(1, std::memory_order_relaxed);
    }
    self->ReadPos.store(r + n, std::memory_order_release);
    // the first frames after a pause come in from nothing
    if (self->FadeInDone < kFadeFrames)
    {
        for (uint32_t i = 0; i < n && self->FadeInDone < kFadeFrames; i++, self->FadeInDone++)
        {
            out[i * 2 + 0] = (int16_t)((out[i * 2 + 0] * self->FadeInDone) / kFadeFrames);
            out[i * 2 + 1] = (int16_t)((out[i * 2 + 1] * self->FadeInDone) / kFadeFrames);
        }
    }
    // (no chime in a fast forward, see SetFastForward())
    if (!self->FfQuiet.load(std::memory_order_relaxed))
        self->MixCue(out, (uint32_t)frames);
    if (!self->CapOut.empty())
    {
        const size_t room = self->CapOut.size() - self->CapOutN;
        const size_t take = std::min(room, (size_t)frames * 2);
        memcpy(self->CapOut.data() + self->CapOutN, out, take * 2);
        self->CapOutN += take;
        if (n < (uint32_t)frames)
            self->NoteCb('U', self->CapOutPos + n, frames - (int)n, 0);
        self->CapOutPos += frames;
    }
    (void)stream;
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void AudioOut::PlayCue(const int16_t* mono, int frames)
{
    if (!mono || frames <= 0)
        return;
    CuePcm.store(mono, std::memory_order_relaxed);
    CueLen.store(frames, std::memory_order_relaxed);
    CueCount.fetch_add(1, std::memory_order_release);
}

void AudioOut::MixCue(int16_t* out, uint32_t frames)
{
    const uint32_t count = CueCount.load(std::memory_order_acquire);
    if (count != CueSeen)
    {
        CueSeen = count;
        CuePos = 0;
        CueStartUs.store(NowUs(), std::memory_order_relaxed);
    }
    const int16_t* pcm = CuePcm.load(std::memory_order_relaxed);
    const int len = CueLen.load(std::memory_order_relaxed);
    if (!pcm || CuePos >= len)
        return;
    const int gain = Gain.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < frames && CuePos < len; i++, CuePos++)
    {
        const int v = (pcm[CuePos] * gain) >> 8;
        out[i * 2 + 0] = (int16_t)std::clamp(out[i * 2 + 0] + v, -32768, 32767);
        out[i * 2 + 1] = (int16_t)std::clamp(out[i * 2 + 1] + v, -32768, 32767);
    }
}

void AudioOut::Pause()
{
    if (!Stream)
        return;
    FadeOutDone = 0;
    JumpTo.store(0, std::memory_order_relaxed);     // (the queue goes as a whole)
    PauseState.store(1, std::memory_order_release);
    // the callback finishes the fade within a burst or two; a stream that
    // stopped calling back is silent anyway
    for (int i = 0; i < 100 && PauseState.load(std::memory_order_acquire) != 2; i++)
        usleep(1000);
    PauseState.store(2, std::memory_order_release);
}

// A paused stream (Pause above) still runs: its callback plays silence, so AudioFlinger holds
// its wakelock and keeps the speaker amplifier on, and the console cannot suspend. While
// audioserver was stopped for the sleep that did not matter; it is no longer stopped (the
// framework's own waits on it restarted system_server), so the stream itself stops for the
// sleep and starts again at the wake, where Resume() fades the game's sound back in.
void AudioOut::Hold(bool on)
{
    if (on == Held || !Stream || ReopenState.load(std::memory_order_acquire) != 0)
        return;
    AAudioStream* s = (AAudioStream*)Stream;
    const aaudio_result_t r = on ? AAudioStream_requestStop(s) : AAudioStream_requestStart(s);
    if (r != AAUDIO_OK)
        fprintf(stderr, "audio: %s for the sleep failed: %s\n", on ? "requestStop" : "requestStart",
                AAudio_convertResultToText(r));
    else
        fprintf(stderr, "audio: stream %s for the sleep\n", on ? "stopped" : "started again");
    Held = on && r == AAUDIO_OK;
}

void AudioOut::Resume()
{
    if (!Stream)
        return;
    {
        std::lock_guard<std::mutex> lock(TailLock);
        // as a fresh stream: primed again from new samples, the gentle path's
        // picture of the queue started over (it was dropped at the pause)
        Primed = false;
        LowCount = LowNext = 0;
        Spare = 0;
        ResetPace();
        FillAvg = -1;
        PlayedCount = 0;
        LastRead = ReadPos.load(std::memory_order_acquire);
        LastLate = FeedIndex - 100000;
        BridgeSeen = BridgeSum.load(std::memory_order_relaxed);
        // (a fast forward goes on after the pause from a queue of nothing: no joint to make)
        FfSkipping = false;
        FfTailLen = 0;
        JumpTo.store(0, std::memory_order_relaxed);
    }
    FadeInReq.store(true, std::memory_order_release);
    PauseState.store(0, std::memory_order_release);
}

void AudioOut::SetFastForward(bool on)
{
    std::lock_guard<std::mutex> lock(TailLock);
    if (on == FfOn)
        return;
    FfOn = on;
    FfSkipping = false;
    FfTailLen = 0;
    FfQuiet.store(on, std::memory_order_relaxed);
    NoteFeed('f', WritePos.load(std::memory_order_relaxed), on ? 1 : 0, (int)(WritePos.load(std::memory_order_relaxed) - ReadPos.load(std::memory_order_acquire)));
    if (on)
        return;
    // back to the usual level at once: the callback crossfades to the newest audio
    const uint64_t w = WritePos.load(std::memory_order_relaxed), r = ReadPos.load(std::memory_order_acquire);
    const int usual = TargetFrames.load(std::memory_order_relaxed);
    if (Primed.load(std::memory_order_relaxed) && w > r && w - r > (uint64_t)(usual + Burst))
        JumpTo.store(w - (uint64_t)usual, std::memory_order_release);
    // the gentle path's picture of the queue starts over, as after a pause (the skew stays:
    // the clocks drift the same)
    LowCount = LowNext = 0;
    Spare = 0;
    ResetPace();
    FillAvg = -1;
    PlayedCount = 0;
    ReBase = true;
    LastLate = FeedIndex - 100000;
    BridgeSeen = BridgeSum.load(std::memory_order_relaxed);
}

// Feed's part in a fast forward (under TailLock, see SetFastForward()): w and
// fill the queue as this block finds it, Block the got frames of the block
void AudioOut::FeedFastForward(uint64_t w, int fill, int got)
{
    if (got <= 0)
        return;
    const int usual = TargetFrames.load(std::memory_order_relaxed);
    const int cap = usual + Rate * kFfPieceMs / 1000;
    int16_t* src = Block.data();
    if (FfSkipping)
    {
        if (fill > usual)
        {
            FfDropped.fetch_add(got, std::memory_order_relaxed);
            return;
        }
        // played down: this block goes in, fading in over what would have followed the last one kept
        FfSkipping = false;
        const int xf = std::min(FfTailLen, got);
        for (int i = 0; i < xf; i++)
        {
            const float g = (i + 0.5f) / xf;
            for (int ch = 0; ch < 2; ch++)
            {
                const float v = FfTail[i * 2 + ch] * (1.0f - g) + src[i * 2 + ch] * g;
                src[i * 2 + ch] = (int16_t)std::clamp(lrintf(v), -32768L, 32767L);
            }
        }
        FfJoints.fetch_add(1, std::memory_order_relaxed);
        NoteFeed('J', w, got, fill, xf);
    }
    else if (fill + got > cap)
    {
        // a piece is queued: this block and the next ones are skipped, this
        // one's start kept for the joint (it is what follows the queue)
        FfSkipping = true;
        FfTailLen = std::min(got, kFadeFrames);
        memcpy(FfTail.data(), src, (size_t)FfTailLen * 4);
        FfDropped.fetch_add(got, std::memory_order_relaxed);
        return;
    }
    const int space = (int)RingFrames - fill;
    const int put = std::min(got, space);
    if (put < got)
        Overflows += got - put;
    const uint32_t mask = RingFrames - 1;
    for (int i = 0; i < put; i++)
    {
        const uint32_t idx = (uint32_t)((w + i) & mask) * 2;
        Ring[idx + 0] = src[i * 2 + 0];
        Ring[idx + 1] = src[i * 2 + 1];
    }
    WritePos.store(w + put, std::memory_order_release);
}

void AudioOut::ErrorCallback(AAudioStreamStruct* stream, void* user, int32_t error)
{
    // a disconnect (headphones, route change): reopened from the emulator thread
    fprintf(stderr, "audio: stream error %s, reopening\n", AAudio_convertResultToText(error));
    static_cast<AudioOut*>(user)->Restart = true;
    (void)stream;
}

// A disconnect (a route change: the jack, a capture the HAL reroutes for): the low
// latency stream again, exclusive first as at the start, shared when that is refused
// or (below) never calls back. The open takes the audio service up to most of a
// second for an MMAP stream (0.7 s on the RG DS Plus), so it runs on a helper thread:
// the feed meanwhile drops the game's sound (nothing to play it on) and holds no
// lock anyone waits for, and the new stream starts from the sound of its own moment,
// not from what piled up while it was away. The gap is in the log
void AudioOut::StartReopen(bool sharedOnly)
{
    ReopenT0 = NowUs();
    ReopenWasExclusive = IsExclusive;
    AAudioStreamStruct* old = Stream;
    Stream = nullptr;
    ReopenState.store(1, std::memory_order_release);
    Reopener = std::thread([this, sharedOnly, old]()
    {
        pthread_setname_np(pthread_self(), "mn-audioopen");
        // (a disconnected stream can take a while to close, so it closes here too)
        if (old)
            AAudioStream_close((AAudioStream*)old);
        // no stream, no callback: the queue is emptied, the new stream starts from new sound
        ReadPos.store(WritePos.load(std::memory_order_relaxed), std::memory_order_release);
        bool ok = !sharedOnly && Open(true);
        if (!ok)
            ok = Open(false);
        ReopenOk = ok;
        ReopenState.store(2, std::memory_order_release);
    });
}

void AudioOut::Feed(melonDS::NDS& nds)
{
    if (const int rs = ReopenState.load(std::memory_order_acquire); rs != 0)
    {
        if (rs == 1)
        {
            // (reopening: this frame's sound has nowhere to go)
            while (nds.SPU.GetOutputSize() > 0)
            {
                if (Block.size() < (size_t)1024 * 2)
                    Block.resize((size_t)1024 * 2);
                if (nds.SPU.ReadOutput(Block.data(), 1024) <= 0)
                    break;
            }
            return;
        }
        Reopener.join();
        ReopenState.store(0, std::memory_order_relaxed);
        if (ReopenOk)
        {
            nds.SPU.SetOutputSampleRate(Rate);
            ReopenCheckUs = IsExclusive ? NowUs() : 0;
            ReopenCallbacks = Callbacks.load();
        }
        Reopens.fetch_add(1, std::memory_order_relaxed);
        if (DeferredOpen)
        {
            DeferredOpen = false;
            __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "audio: attached at %.3f s after boot, %.1f s into the game: %s",
                                BootSeconds(), (NowUs() - ReopenT0) / 1e6, ReopenOk ? Describe().c_str() : "no stream");
        }
        else
            fprintf(stderr, "audio: reopened in %.1f ms: %s (was %s)\n", (NowUs() - ReopenT0) / 1000.0,
                    ReopenOk ? Describe().c_str() : "no stream", ReopenWasExclusive ? "exclusive" : "shared");
    }
    if (Restart.exchange(false) && Stream)
    {
        StartReopen(false);
        return;
    }
    {
        // (to logcat once: how a resume at boot is checked for sound)
        static bool said = false;
        if (!said && Stream && Callbacks.load(std::memory_order_relaxed) > 25)
        {
            said = true;
            __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "audio: playing at %.3f s after boot (%s)", BootSeconds(),
                                Describe().c_str());
        }
    }
    if (BootStream && Stream)
    {
        const int64_t now = NowUs();
        if (now - BootAskUs > 1000000)
        {
            BootAskUs = now;
            if (SchedulingServiceUp())
            {
                __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "audio: Android has its scheduling policy service at %.3f s "
                                    "after boot, reopening on the low latency stream", BootSeconds());
                StartReopen(false);
                return;
            }
        }
    }
    if (ReopenCheckUs && Stream)
    {
        // (an exclusive stream that never calls back, as seen at the start: shared then)
        if (Callbacks.load() != ReopenCallbacks)
            ReopenCheckUs = 0;
        else if (NowUs() - ReopenCheckUs > 300000)
        {
            ReopenCheckUs = 0;
            fprintf(stderr, "audio: no callback from the reopened exclusive stream in 300 ms, reopening shared\n");
            StartReopen(true);
            return;
        }
    }

    int got = 0;
    const int avail = nds.SPU.GetOutputSize();
    if (avail > 0)
    {
        if (Block.size() < (size_t)avail * 2)
            Block.resize((size_t)avail * 2);
        got = std::max(nds.SPU.ReadOutput(Block.data(), avail), 0);
    }

    std::lock_guard<std::mutex> lock(TailLock);
    const uint64_t r = ReadPos.load(std::memory_order_acquire);
    uint64_t w = WritePos.load(std::memory_order_relaxed);
    const int fill = (int)(w - r);
    FillMin = std::min(FillMin, fill);
    FillMax = std::max(FillMax, fill);
    if (FfOn)
    {
        FeedFastForward(w, fill, got);
        return;
    }
    if (ReBase)
    {
        // (the queue jumped back to the usual level when a fast forward ended)
        LastRead = r;
        ReBase = false;
    }

    // frames played since the previous Feed: one vblank's worth at full
    // speed, two or more when the frame ran long
    const uint64_t played = r - LastRead;
    LastRead = r;
    const bool primed = Stream && Primed.load(std::memory_order_relaxed);
    if (!primed)
        PlayedCount = 0;
    else
    {
        Played[PlayedNext] = (int)std::min<uint64_t>(played, RingFrames);
        PlayedNext = (PlayedNext + 1) % kIntervals;
        PlayedCount = std::min(PlayedCount + 1, kIntervals);
    }

    if (got > 0 && !CapIn.empty())
    {
        const size_t take = std::min(CapIn.size() - CapInN, (size_t)got * 2);
        memcpy(CapIn.data() + CapInN, Block.data(), take * 2);
        CapInN += take;
    }
    NoteFeed('F', w, got, fill, (int)played, (int)(Skew * 1e6) - 1000000);
    if (got > 0)
    {
        // behind the audio queued last (as the callback may have lengthened it)
        LoadHistory(Feeding, w);
        Feeding.Work.resize((size_t)(kHistFrames + got) * 2);
        memcpy(Feeding.Work.data() + kHistFrames * 2, Block.data(), (size_t)got * 4);
        Feeding.Len = kHistFrames + got;

        if (primed && Gentle)
        {
            const int64_t t0 = NowUs();
            FeedGentle(fill, got, (int)std::min<uint64_t>(played, RingFrames));
            const int64_t us = NowUs() - t0;
            GentleUs += us;
            GentleUsMax = std::max(GentleUsMax, us);
            GentleFeeds++;
        }
        else if (primed && got >= kXFade + kMinLag)
        {
            // the usual interval, the middle of the last ones: one long
            // interval (the callback bridges it) does not lengthen the blocks
            // after it
            int sorted[kIntervals];
            std::copy(Played, Played + PlayedCount, sorted);
            std::sort(sorted, sorted + PlayedCount);
            // (a trimmed mean: the callback takes a burst at a time, so the
            // counts come in whole bursts around the true interval)
            const int drop = PlayedCount / 4;
            double usual = 0;
            for (int i = drop; i < PlayedCount - drop; i++)
                usual += sorted[i];
            usual /= PlayedCount - 2 * drop;
            // the trough the next Feed will see if this block goes in as is
            const double next = fill + got - usual;
            const double short_ = TargetFrames.load(std::memory_order_relaxed) - next;
            int delta = 0;
            if (short_ > got / 8.0)
                delta = (int)std::min(short_, 2.0 * got);            // behind real time: lengthen
            else if (short_ < -got / 2.0)
                delta = (int)std::max(short_ / 2, -got / 4.0);        // far ahead: shorten
            if (delta)
            {
                const int moved = Stretch(Feeding, delta);
                if (moved > 0) Stretched += moved; else Squeezed += -moved;
                NoteFeed('S', w, moved, delta, fill, (int)played);
            }
        }

        const int16_t* src = Feeding.Work.data() + kHistFrames * 2;
        const int out = Feeding.Len - kHistFrames;
        int space = (int)RingFrames - fill;
        int put = std::min(out, space);
        if (put < out)
            Overflows += out - put;
        const uint32_t mask = RingFrames - 1;
        for (int i = 0; i < put; i++)
        {
            uint32_t idx = (uint32_t)((w + i) & mask) * 2;
            Ring[idx + 0] = src[i * 2 + 0];
            Ring[idx + 1] = src[i * 2 + 1];
        }
        WritePos.store(w + put, std::memory_order_release);
    }

    if (!Stream || !Primed.load(std::memory_order_relaxed))
        return;

    // drift control on the trough level (the fill just before new samples)
    if (FillAvg < 0)
        FillAvg = fill;
    FillAvg += (fill - FillAvg) * 0.05;
    // seconds of excess audio: the gentle path steers the window's lowest trough
    const double err = (Gentle && LowCount > 0)
        ? (Low - (TargetFrames.load(std::memory_order_relaxed) + Spare)) / (double)Rate
        : (FillAvg - TargetFrames.load(std::memory_order_relaxed)) / (double)Rate;
    Integral = std::clamp(Integral + err / 60.0, -0.05, 0.05);
    // more audio queued than wanted: produce fewer samples per DS second (skew up)
    double skew = 1.0 + (Gentle ? 0.6 : 0.2) * err + 0.05 * Integral;
    // (the gentle path keeps the pitch within kGentleSkew of the game's: the
    // skew only follows the clocks, more or less audio than that is joints)
    const double most = Gentle ? kGentleSkew : kMaxSkew;
    skew = std::clamp(skew, 1.0 - most, 1.0 + most);
    if (fabs(skew - Skew) > 1e-6)
    {
        Skew = skew;
        nds.SPU.SetOutputSkew(Skew);
    }
}

void AudioOut::SpliceBuf::Reserve(size_t frames)
{
    Work.reserve(frames * 2);
    Work2.reserve(frames * 2);
    Quarter.reserve(frames / 4 + 1);
    Energy.reserve(frames / 4 + 2);
}

// The place for one splice in b.Work[0, b.Len): of the positions t in [lo, hi]
// (kPickStep apart) and the lags up to maxLag, the pair whose two windows,
// the one at t and the one a lag earlier (insert) or later (remove), differ
// least: the energy of their difference over the energy of both, 0 for the
// same waveform, 1 for unrelated ones. A lag shorter than the want frames
// still to be made up counts for as many joints as it would take (three
// poor short ones are heard more than one long one). Searched on the mono
// sum at a quarter of the rate, the lag then settled at the full rate.
// T < 0: no room.
AudioOut::SplicePick AudioOut::PickSplice(SpliceBuf& b, int lo, int hi, int maxLag, bool insert, int want, int blend, int step)
{
    SplicePick best;
    best.Blend = blend;
    const int16_t* x = b.Work.data();
    const int len = b.Len;
    const int nq = len / 4;
    const int w4 = blend / 4;
    if (nq < w4 + kMinLag / 4)
        return best;
    b.Quarter.resize((size_t)nq);
    b.Energy.resize((size_t)nq + 1);
    float* q = b.Quarter.data();
    double* e = b.Energy.data();
    e[0] = 0;
    for (int j = 0; j < nq; j++)
    {
        const int16_t* p = x + (size_t)j * 8;
        const float m = (float)(p[0] + p[1] + p[2] + p[3] + p[4] + p[5] + p[6] + p[7]) * 0.125f;
        q[j] = m;
        e[j + 1] = e[j] + (double)m * m;
    }
    const float quiet = 2.0f * w4 * kQuietAmp * kQuietAmp;
    const int l4lo = kMinLag / 4, l4hi = maxLag / 4;
    float bestRank = 1e9f;
    for (int t4 = (lo + 3) / 4; t4 * 4 <= hi && t4 + w4 <= nq; t4 += step / 4)
    {
        const float ea = (float)(e[t4 + w4] - e[t4]);
        for (int l4 = l4lo; l4 <= l4hi; l4++)
        {
            const int b4 = insert ? t4 - l4 : t4 + l4;
            if (b4 < 0 || b4 + w4 > nq)
                break;
            const float eb = (float)(e[b4 + w4] - e[b4]);
            const float xy = Dot(q + t4, q + b4, w4);
            const float miss = (ea + eb - 2.0f * xy) / (ea + eb + quiet);
            const float rank = (miss + 0.005f) * std::max(1.0f, (float)want / (l4 * 4));
            if (rank < bestRank)
            {
                bestRank = rank;
                best.Miss = miss;
                best.T = t4 * 4;
                best.Lag = l4 * 4;
            }
        }
    }
    if (best.T < 0)
        return best;
    // the lag to the frame, at the full rate
    const int t = best.T, coarse = best.Lag;
    float a[kBlendLong], c[kBlendLong];
    float ea = 0;
    for (int i = 0; i < blend; i++)
    {
        a[i] = (float)(x[(t + i) * 2] + x[(t + i) * 2 + 1]) * 0.5f;
        ea += a[i] * a[i];
    }
    const float quietFull = 2.0f * blend * kQuietAmp * kQuietAmp;
    best.Miss = 1e9f;
    for (int lag = std::max(kMinLag, coarse - 3); lag <= std::min(maxLag, coarse + 3); lag++)
    {
        const int o = insert ? t - lag : t + lag;
        if (o < 0 || o + blend > len)
            continue;
        float eb = 0;
        for (int i = 0; i < blend; i++)
        {
            c[i] = (float)(x[(o + i) * 2] + x[(o + i) * 2 + 1]) * 0.5f;
            eb += c[i] * c[i];
        }
        const float miss = (ea + eb - 2.0f * Dot(a, c, blend)) / (ea + eb + quietFull);
        if (miss < best.Miss)
        {
            best.Miss = miss;
            best.Lag = lag;
        }
    }
    if (best.Miss >= 1e9f)
        best.T = -1;
    return best;
}

// The splice itself: from pick.T the signal fades over pick.Blend frames into
// itself one lag earlier (insert: the lag plays twice) or later (remove).
void AudioOut::ApplySplice(SpliceBuf& b, const SplicePick& pick, bool insert)
{
    const int16_t* x = b.Work.data();
    const int t = pick.T;
    const int kBlend = pick.Blend;
    const int o = insert ? t - pick.Lag : t + pick.Lag;
    const int rest = b.Len - (o + kBlend);
    const int newLen = t + kBlend + rest;
    b.Work2.resize((size_t)newLen * 2);
    int16_t* y = b.Work2.data();
    memcpy(y, x, (size_t)t * 4);
    for (int i = 0; i < kBlend; i++)
    {
        const float g = (i + 0.5f) / kBlend;
        for (int ch = 0; ch < 2; ch++)
        {
            const float v = x[(t + i) * 2 + ch] * (1.0f - g) + x[(o + i) * 2 + ch] * g;
            y[(t + i) * 2 + ch] = (int16_t)std::clamp(lrintf(v), -32768L, 32767L);
        }
    }
    memcpy(y + (size_t)(t + kBlend) * 2, x + (size_t)(o + kBlend) * 2, (size_t)rest * 4);
    b.Work.swap(b.Work2);
    b.Len = newLen;
}

// The gentle path's part of Feed (see the top of Audio.h): Feeding holds the
// history and this frame's block of got frames, fill is the queue before it.
void AudioOut::FeedGentle(int fill, int got, int played)
{
    FeedIndex++;
    // what the callback bridged since the last block is in the queue now
    const uint64_t bridged = BridgeSum.load(std::memory_order_relaxed);
    const int bridgedNow = (int)(bridged - BridgeSeen);
    BridgesInGap = 0;
    Shift += (double)bridgedNow;
    BridgeSeen = bridged;

    const int period = Rate * 1001 / 60000 + 1;      // a display period of audio
    const int reading = fill - (int)lrint(Shift);
    int low = reading;
    for (int i = 0; i < LowCount; i++)
        low = std::min(low, LowHist[i]);
    // a frame a display period late: the callback played well over a period
    // and a half since the last block (it takes whole bursts, a frame on time
    // reads 2 to 5 of 5 ms), or this trough, before any bridging, is half a
    // period under every one of the window
    const bool late = LowCount >= 30 && (played > period * 13 / 8 || Low - (fill - bridgedNow) > period / 2);
    LowHist[LowNext] = reading;
    LowNext = (LowNext + 1) % kLowWindow;
    LowCount = std::min(LowCount + 1, kLowWindow);
    Low = low + (int)lrint(Shift);

    if (late)
    {
        LateCount++;
        // the second late frame within two seconds: more will follow
        if (Cushion && FeedIndex - LastLate < 120)
        {
            Spare = period;
            SpareHold = FeedIndex + 240;
        }
        LastLate = FeedIndex;
    }
    else if (Spare > 0 && FeedIndex > SpareHold)
        Spare = std::max(0, Spare - 2);              // let go a little at a time (joints take it out)

    const int floor_ = 2 * Burst;                     // below this the callback bridges
    const int target = TargetFrames.load(std::memory_order_relaxed);
    int added = 0;

    // The pace: how much longer the sound has to be made to last, from the
    // frames played and the frames delivered over the last second or so.
    // Above kPaceOn (the emulator below full speed) every block owes its
    // share, so the joints come evenly, at the best places, instead of after
    // each late frame. Below kPaceOff the skew alone follows the clocks.
    // What the window's lowest trough is off the level is paid back through
    // the same joints over about a second, and the debt joints below are
    // left to the moments the queue is about to run out.
    PacePlayed = PacePlayed * (1.0 - 1.0 / kPaceFeeds) + played;
    PaceGot = PaceGot * (1.0 - 1.0 / kPaceFeeds) + got;
    if (FeedIndex > kPaceFeeds / 2 && PaceGot > 0)
    {
        const double ask = PacePlayed / PaceGot - 1.0;
        if (!PaceOn && ask > kPaceOn) PaceOn = true;
        else if (PaceOn && ask < kPaceOff) PaceOn = false;
        PaceStretch = PaceOn ? std::min(ask, kPaceMax) : 0.0;
    }
    if (PaceOn)
        PaceOwed = std::clamp(PaceOwed + got * PaceStretch + (target + Spare - Low) / (kPaceFeeds / 2),
                              -2.0 * kMaxLag, 4.0 * kMaxLag);
    else
        PaceOwed = std::min(PaceOwed, 0.0);
    for (int pass = 0; pass < 2 && PaceOwed >= kMinLag && got >= kBlend + kMinLag; pass++)
    {
        // (a second joint only for a debt the first one could not cover)
        if (pass > 0 && PaceOwed < kMaxLag)
            break;
        const int owed = (int)PaceOwed;
        const int blend = got >= PaceBlend + 2 * kPickStep ? PaceBlend : kBlend;
        // as unlike as a joint may be: little while the debt is small
        const float gate = kPaceGateLo + (kGateHi - kPaceGateLo) * std::min(1.0f, (float)(owed - kMinLag) / (2 * kMaxLag - kMinLag));
        const SplicePick pick = PickSplice(Feeding, kHistFrames, Feeding.Len - blend, std::min(kMaxLag, std::max(owed + kMinLag, kLagRoom)), true, owed, blend, PaceStep);
        if (pick.T < 0 || pick.Miss > gate)
            break;
        {
            ApplySplice(Feeding, pick, true);
            added += pick.Lag;
            Paced += pick.Lag;
            PaceOwed -= pick.Lag;      // (a longer joint than owed is paid back by the next blocks)
            NoteFeed('p', 0, pick.Lag, owed, (int)(pick.Miss * 1000), (int)(PaceStretch * 1e4));
        }
    }

    if (got >= kBlend + kMinLag)
    {
        const int lo = kHistFrames;
        for (int pass = 0; pass < 2; pass++)
        {
            const int low = Low + added;
            const int debt = target + Spare - low;
            const int hurry = floor_ - kHurryStart - low;      // well under the line where the callback may bridge
            if (debt < kDebtSmall || (pass > 0 && hurry < kHurryFull) || (PaceOn && hurry <= 0))
                break;
            // how unlike the two pieces of the joint may be: little while
            // the debt is small, anything once the queue is about to run out
            float gate = kGateLo + (kGateHi - kGateLo) * std::min(1.0f, (float)(debt - kDebtSmall) / (kDebtLarge - kDebtSmall));
            if (hurry > 0)
                gate = hurry >= kHurryFull ? 1e9f : std::max(gate, kGateHi + (1.0f - kGateHi) * hurry / kHurryFull);
            const SplicePick pick = PickSplice(Feeding, lo, Feeding.Len - kBlend, std::min(kMaxLag, std::max(debt + kMinLag, kLagRoom)), true, debt);
            if (pick.T < 0 || pick.Miss > gate)
                break;
            ApplySplice(Feeding, pick, true);
            added += pick.Lag;
            NoteFeed('S', 0, pick.Lag, debt, (int)(pick.Miss * 1000), hurry);
        }
        const int over = Low - (target + Spare);
        const bool brimming = fill > (int)RingFrames / 2;
        if (added == 0 && PaceOwed <= 0 && (over >= kMaxLag || brimming))
        {
            // far too much queued (blocks arrived in a bunch): one joint out, on the same terms
            // (whatever the block has once the ring is half full)
            const SplicePick pick = PickSplice(Feeding, lo, Feeding.Len - kBlend - kMinLag, brimming ? kMaxLag : std::min(kMaxLag, over / 2), false, 0);
            // (the skew drains no more than kGentleSkew: a little less choosy than the debt's)
            const float gate = kPaceGateLo + (kGateHi - kPaceGateLo) * std::min(1.0f, (float)(over - kMaxLag) / kDebtLarge);
            if (pick.T >= 0 && (pick.Miss <= gate || brimming))
            {
                ApplySplice(Feeding, pick, false);
                added -= pick.Lag;
                NoteFeed('S', 0, -pick.Lag, -over, (int)(pick.Miss * 1000), 0);
            }
        }
    }
    if (added > 0) Stretched += added; else Squeezed += -added;
    // the skew's share: a block made with skew s is short of the plain one by s - 1 of its length
    Shift += added - got * (Skew - 1.0);
    Low += added;
}

void AudioOut::LoadHistory(SpliceBuf& b, uint64_t end) const
{
    b.Work.resize((size_t)kHistFrames * 2);
    const uint32_t mask = RingFrames - 1;
    for (int i = 0; i < kHistFrames; i++)
    {
        const uint32_t idx = (uint32_t)((end - kHistFrames + i) & mask) * 2;
        b.Work[i * 2 + 0] = Ring[idx + 0];
        b.Work[i * 2 + 1] = Ring[idx + 1];
    }
}

// The callback's side (under TailLock): what is queued past ReadPos would not
// last this callback and the next, so the next block is later than the
// cushion covers. It is lengthened in place to last them both: pitch period
// repeats, the history before ReadPos (played already, unchanged) for the
// lag search to reach back into, the crossfades in the queued part.
void AudioOut::Bridge(int frames)
{
    const uint64_t r = ReadPos.load(std::memory_order_relaxed);
    const uint64_t w = WritePos.load(std::memory_order_relaxed);
    const int avail = (int)(w - r);
    // (a short queue, with a callback of a few ms: the gentle path joins over
    // a shorter window rather than let it run dry)
    if (avail >= 2 * frames || avail < (Gentle ? kBlendShort + 16 : kXFade + 16))
        return;
    LoadHistory(Bridging, r);
    Bridging.Work.resize((size_t)(kHistFrames + avail) * 2);
    const uint32_t mask = RingFrames - 1;
    for (int i = 0; i < avail; i++)
    {
        const uint32_t idx = (uint32_t)((r + i) & mask) * 2;
        Bridging.Work[(kHistFrames + i) * 2 + 0] = Ring[idx + 0];
        Bridging.Work[(kHistFrames + i) * 2 + 1] = Ring[idx + 1];
    }
    Bridging.Len = kHistFrames + avail;
    const int want = 2 * frames + kMinLag / 2 - avail;
    int added = 0;
    if (Gentle)
    {
        // the best joint the queued audio has, any lag: the frame that is
        // late leaves the queue a whole frame short, so a long lag is not
        // too much. If there is no room for the wider window, as before.
        for (int pass = 0; pass < 4 && want - added >= kMinLag / 2; pass++)
        {
            // (the first bridge of a gap may be the wobble alone: no more than it asks for)
            const int most = BridgesInGap == 0 ? std::min(kMaxLag, std::max(want - added + kMinLag, kLagRoom)) : kMaxLag;
            const int blend = avail >= kBlend + 16 ? kBlend : kBlendShort;
            const SplicePick pick = PickSplice(Bridging, kHistFrames, Bridging.Len - blend, most, true, want - added, blend);
            if (pick.T < 0)
                break;
            ApplySplice(Bridging, pick, true);
            added += pick.Lag;
        }
    }
    // one splice repeats one pitch period: a short period may take more passes
    for (int pass = 0; pass < 4 && want - added >= kMinLag / 2; pass++)
    {
        const int m = Stretch(Bridging, want - added);
        if (m <= 0)
            break;
        added += m;
    }
    if (added <= 0)
        return;
    const int out = Bridging.Len - kHistFrames;
    for (int i = 0; i < out; i++)
    {
        const uint32_t idx = (uint32_t)((r + i) & mask) * 2;
        Ring[idx + 0] = Bridging.Work[(kHistFrames + i) * 2 + 0];
        Ring[idx + 1] = Bridging.Work[(kHistFrames + i) * 2 + 1];
    }
    WritePos.store(r + out, std::memory_order_release);
    NoteCb('B', r, added, avail, frames);
    BridgesInGap++;
    BridgeSum.fetch_add(added, std::memory_order_relaxed);
    Bridged.fetch_add(added, std::memory_order_relaxed);
    Bridges.fetch_add(1, std::memory_order_relaxed);
}

// One splice in buf.Work[0, buf.Len): at output position t, crossfade over kXFade
// frames into the signal one lag earlier (insert, the lag repeats) or one lag
// later (remove, the lag is skipped). The lag is the one in [kMinLag, maxLag]
// whose window best matches the one at t (normalised cross-correlation of
// the mono sum, coarse then refined), so the joint falls on a pitch period.
// Returns the new length (also left in buf.Len).
int AudioOut::Splice(SpliceBuf& buf, int t, int maxLag, bool insert)
{
    const int len = buf.Len;
    maxLag = std::min(maxLag, insert ? t : len - kXFade - t);
    if (maxLag < kMinLag || t + kXFade > len)
        return len;
    const int16_t* x = buf.Work.data();
    auto mono = [x](int i) { return (float)x[i * 2] + (float)x[i * 2 + 1]; };
    float ea = 0;
    for (int i = 0; i < kXFade; i++)
    {
        const float m = mono(t + i);
        const float p = m * m;
        ea += p;
    }
    const int best = SpliceLag(x, t, maxLag, insert, ea);
    const int b = insert ? t - best : t + best;
    const int rest = len - (b + kXFade);
    const int newLen = t + kXFade + rest;
    buf.Work2.resize((size_t)newLen * 2);
    int16_t* y = buf.Work2.data();
    memcpy(y, x, (size_t)t * 4);
    for (int i = 0; i < kXFade; i++)
    {
        const float g = (i + 0.5f) / kXFade;
        for (int ch = 0; ch < 2; ch++)
        {
            const float v = x[(t + i) * 2 + ch] * (1.0f - g) + x[(b + i) * 2 + ch] * g;
            y[(t + i) * 2 + ch] = (int16_t)std::clamp(lrintf(v), -32768L, 32767L);
        }
    }
    memcpy(y + (size_t)(t + kXFade) * 2, x + (size_t)(b + kXFade) * 2, (size_t)rest * 4);
    buf.Work.swap(buf.Work2);
    buf.Len = newLen;
    return newLen;
}

// Lengthens (delta > 0) or shortens the block after the history in buf by
// about delta frames, with splices spread evenly over the block, right to
// left so the positions still to come keep their place. Returns the frames
// added (removed: negative).
int AudioOut::Stretch(SpliceBuf& buf, int delta)
{
    const bool insert = delta > 0;
    int remaining = insert ? delta : -delta;
    const int len0 = buf.Len;
    const int span = len0 - kHistFrames - kXFade - (insert ? 0 : kMaxLag);
    if (span <= 0)
        return 0;
    const int n = std::max(1, (remaining + 239) / 240);
    for (int k = n - 1; k >= 0 && remaining >= (insert ? kMinLag / 2 : kMinLag); k--)
    {
        const int t = kHistFrames + (int)((int64_t)span * (2 * k + 1) / (2 * n));
        const int maxLag = std::min(kMaxLag, std::max(kMinLag, remaining));
        const int before = buf.Len;
        Splice(buf, t, maxLag, insert);
        remaining -= insert ? buf.Len - before : before - buf.Len;
    }
    return buf.Len - len0;
}

AudioOut::Stats AudioOut::TakeStats()
{
    Stats s;
    s.Stretched = Stretched;
    s.Squeezed = Squeezed;
    s.Paced = Paced;
    s.Pace = PaceStretch;
    s.GentleUsAvg = GentleFeeds ? (double)GentleUs / GentleFeeds : 0.0;
    s.GentleUsMax = (int)GentleUsMax;
    GentleUs = GentleUsMax = 0;
    GentleFeeds = 0;
    Stretched = Squeezed = Paced = 0;
    s.Bridged = Bridged.exchange(0);
    s.Bridges = Bridges.exchange(0);
    const uint64_t qs = QueuedSum.exchange(0), qn = QueuedCount.exchange(0);
    s.QueuedMs = qn ? qs * 1000.0 / qn / Rate : 0;
    s.Underruns = Underruns.exchange(0);
    s.Overflows = Overflows;
    Overflows = 0;
    s.FillMin = FillMin == (1 << 30) ? 0 : FillMin;
    s.FillMax = FillMax;
    FillMin = 1 << 30;
    FillMax = 0;
    s.Skew = Skew;
    s.Spare = Spare;
    s.Late = LateCount;
    LateCount = 0;
    s.FfDropped = FfDropped.exchange(0, std::memory_order_relaxed);
    s.FfJoints = FfJoints.exchange(0, std::memory_order_relaxed);
    s.XRuns = Stream ? AAudioStream_getXRunCount((AAudioStream*)Stream) : 0;
    return s;
}

std::string AudioOut::Describe() const
{
    AAudioStream* s = (AAudioStream*)Stream;
    if (!s)
        return "no stream";
    char t[200];
    snprintf(t, sizeof t, "%d Hz, %s, %s, burst %d, buffer %d frames, xruns %d, reopened %u times", AAudioStream_getSampleRate(s),
             AAudioStream_getSharingMode(s) == AAUDIO_SHARING_MODE_EXCLUSIVE ? "exclusive (MMAP)" : "shared",
             AAudioStream_getPerformanceMode(s) == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY ? "low latency" : "not low latency",
             AAudioStream_getFramesPerBurst(s), AAudioStream_getBufferSizeInFrames(s), AAudioStream_getXRunCount(s),
             Reopens.load(std::memory_order_relaxed));
    return t;
}

void AudioOut::Shutdown()
{
    StopDeferred.store(true, std::memory_order_relaxed);
    if (Reopener.joinable())
        Reopener.join();
    ReopenState.store(0, std::memory_order_relaxed);
    if (Stream)
    {
        AAudioStream_requestStop((AAudioStream*)Stream);
        AAudioStream_close((AAudioStream*)Stream);
        Stream = nullptr;
    }
    WriteCapture();
}

void AudioOut::StartCapture(const char* prefix, int seconds)
{
    CapPrefix = prefix;
    CapOut.assign((size_t)seconds * 48000 * 2, 0);
    CapIn.assign((size_t)seconds * 48000 * 2, 0);
    CapCb.assign(65536, CapEvent {});
    CapFeed.assign((size_t)seconds * 150, CapEvent {});
}

void AudioOut::WriteCapture()
{
    if (CapPrefix.empty())
        return;
    auto wav = [this](const char* tail, const int16_t* data, size_t samples)
    {
        const std::string name = CapPrefix + tail;
        FILE* f = fopen(name.c_str(), "wb");
        if (!f)
        {
            fprintf(stderr, "audio: cannot write %s: %s\n", name.c_str(), strerror(errno));
            return;
        }
        const uint32_t bytes = (uint32_t)(samples * 2), rate = (uint32_t)Rate;
        const uint32_t riff = 36 + bytes, fmtLen = 16, byteRate = rate * 4;
        const uint16_t pcm = 1, ch = 2, align = 4, bits = 16;
        fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
        fwrite(&fmtLen, 4, 1, f); fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f);
        fwrite(&rate, 4, 1, f); fwrite(&byteRate, 4, 1, f); fwrite(&align, 2, 1, f); fwrite(&bits, 2, 1, f);
        fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f);
        fwrite(data, 2, samples, f);
        fclose(f);
    };
    wav("_out.wav", CapOut.data(), CapOutN);
    wav("_in.wav", CapIn.data(), CapInN);
    const std::string name = CapPrefix + "_events.txt";
    if (FILE* f = fopen(name.c_str(), "w"))
    {
        for (size_t i = 0; i < CapCbN; i++)
            fprintf(f, "%c %llu %d %d %d %d\n", CapCb[i].Kind, (unsigned long long)CapCb[i].Pos, CapCb[i].A, CapCb[i].B, CapCb[i].C, CapCb[i].D);
        for (size_t i = 0; i < CapFeedN; i++)
            fprintf(f, "%c %llu %d %d %d %d\n", CapFeed[i].Kind, (unsigned long long)CapFeed[i].Pos, CapFeed[i].A, CapFeed[i].B, CapFeed[i].C, CapFeed[i].D);
        fclose(f);
    }
    CapPrefix.clear();
}

}
