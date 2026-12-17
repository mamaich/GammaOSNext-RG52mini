/*
    Copyright 2026 TheGammaSqueeze

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonds-nano is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonds-nano. If not, see http://www.gnu.org/licenses/.
*/

#include "MicIn.h"

#include <aaudio/AAudio.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <chrono>

#include "Audio.h"
#include "DrmScanout.h"
#include "NDS.h"
#include "Settings.h"

namespace MelonNano
{

namespace
{

constexpr double kDsRate = 33513982.0 / 704.0;     // the core's microphone feed, 47605.09 Hz
constexpr double kDsPerFrame = 560190.0 / 704.0;   // ... 795.72 samples a DS frame
constexpr int kCoreMargin = 32;                    // samples left in the core's buffer at a frame's start
constexpr int kFrameMax = 2048;
constexpr int kTaps = 16;                          // the resampler: a windowed sinc, 16 taps
constexpr int kTapsBefore = 7;                     // taps before the read position (8 after)
constexpr int kOffsets = 128;                       // fractional positions in the table (interpolated)
constexpr int kFade = 240;                         // 5 ms at the DS rate
constexpr int64_t kLingerUs = 1500000;             // the stream stays open this long after Mic_Stop
constexpr int64_t kPauseKeepUs = 5000000;          // a stopped stream is closed after this long in the menu
constexpr int64_t kNoCallbackUs = 500000;          // a started stream that has not called back by then is given up
constexpr int64_t kRetryUs = 5000000;              // after no stream could be opened
constexpr double kJitterMs = 6.0;                  // the margin for the frame start's wander
constexpr double kMaxStretch = 0.02;               // the drift correction's limit
constexpr double kBendMin = 0.8;                   // a frame short of audio by up to 20 % is read slower, not cut
constexpr int kCallbackPrio = 81;                  // the capture callback (short work): above the emulator
constexpr int kBlockMax = 8192;

MicIn* gMic = nullptr;

double BesselI0(double x)
{
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 40; k++)
    {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
        if (term < 1e-12 * sum)
            break;
    }
    return sum;
}

const char* PerfName(aaudio_performance_mode_t p)
{
    switch (p)
    {
        case AAUDIO_PERFORMANCE_MODE_LOW_LATENCY: return "low latency";
        case AAUDIO_PERFORMANCE_MODE_POWER_SAVING: return "power saving";
        default: return "normal";
    }
}

bool WriteWav(const std::string& path, const int16_t* pcm, size_t n, int rate)
{
    FILE* f = fopen(path.c_str(), "wb");
    if (!f)
        return false;
    const uint32_t data = (uint32_t)(n * 2);
    auto u32 = [f](uint32_t v) { fwrite(&v, 4, 1, f); };
    auto u16 = [f](uint16_t v) { fwrite(&v, 2, 1, f); };
    fwrite("RIFF", 1, 4, f); u32(36 + data); fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f); u32(16); u16(1); u16(1); u32((uint32_t)rate); u32((uint32_t)rate * 2); u16(2); u16(16);
    fwrite("data", 1, 4, f); u32(data);
    fwrite(pcm, 2, n, f);
    fclose(f);
    return true;
}

}

void SetMicIn(MicIn* mic) { gMic = mic; }
MicIn* GetMicIn() { return gMic; }

void MicIn::Init(bool enabled, AudioOut* out, bool realTime)
{
    Enabled = enabled;
    Out = out;
    RealTime = realTime;
    if (!enabled)
    {
        fprintf(stderr, "mic: off (MELONDS_NANO_MIC=0), the game hears silence\n");
        return;
    }
    Fifo.assign(kFifo, 0.0f);
    ForCore.assign(kFrameMax, 0);
    Block.assign(kBlockMax, 0.0f);
    if (const char* t = getenv("MELONDS_NANO_MIC_TEST"); t && !strncmp(t, "tone:", 5))
    {
        ToneHz = atof(t + 5);
        const char* db = strchr(t + 5, ':');
        ToneAmp = pow(10.0, (db ? atof(db + 1) : -12.0) / 20.0);
        if (ToneHz > 0)
            fprintf(stderr, "mic: test tone %.1f Hz at %.1f dBFS instead of the microphone (never in hardcore)\n", ToneHz,
                    20.0 * log10(ToneAmp));
    }
    else if (t && !strncmp(t, "sweep:", 6))
    {
        // sweep:<from Hz>:<to Hz>:<period s>[:<dBFS>]: a linear sweep over and over, its
        // frequency the capture's clock (what the game hears shows when it was captured)
        double a = 0, b = 0, per = 0, db = -12;
        sscanf(t + 6, "%lf:%lf:%lf:%lf", &a, &b, &per, &db);
        if (a > 0 && b > 0 && per > 0)
        {
            ToneHz = a;
            SweepTo = b;
            SweepSecs = per;
            ToneAmp = pow(10.0, db / 20.0);
            fprintf(stderr, "mic: test sweep %.0f to %.0f Hz every %.2f s at %.1f dBFS instead of the microphone (never in hardcore)\n", a, b,
                    per, db);
        }
    }
    if (const char* d = getenv("MELONDS_NANO_MIC_DUMP"); d && d[0])
    {
        DumpPrefix = d;
        DumpCap.assign((size_t)60 * 48000, 0);
        DumpGame.assign((size_t)60 * 47606, 0);
    }
    ApplySettings();
}

void MicIn::Shutdown()
{
    if (Control.joinable())
    {
        {
            std::lock_guard<std::mutex> lk(M);
            Quit = true;
        }
        Cv.notify_all();
        Control.join();
    }
    if (Stream)
        CloseStream("the game ends");
    WriteDumps();
}

void MicIn::ApplySettings()
{
    if (!Enabled)
        return;
    namespace K = Settings::Key;
    static const float kLevelGain[3] = {0.5f, 1.0f, 2.0f};
    const bool on = Settings::GetBool(K::Mic, true);
    const int level = std::clamp(Settings::GetInt(K::MicLevel, 1), 0, 2);
    const int gate = std::clamp(Settings::GetInt(K::MicGate, 0), 0, 3);
    if (on != UserOn.load() || kLevelGain[level] != Gain || gate != GateMode.load())
        fprintf(stderr, "mic: settings: microphone %s, level %d, noise gate %s\n", on ? "on" : "off", level,
                gate == 0 ? "off" : gate == 1 ? "low" : gate == 2 ? "medium" : "high");
    Gain = kLevelGain[level];
    GateMode.store(gate, std::memory_order_relaxed);
    UserOn.store(on, std::memory_order_relaxed);
    Cv.notify_all();
}

// ---- the core's side ---------------------------------------------------------------

void MicIn::GameStart()
{
    if (!Enabled)
        return;
    if (!Wants.exchange(true, std::memory_order_relaxed))
    {
        // (a frame of silence until BeforeFrame: the core holds its last sample when it
        // finds its buffer empty, and that may be one from an earlier session)
        if (!WasListening)
        {
            ForCoreLen = (int)kDsPerFrame;
            ForCorePos = 0;
            memset(ForCore.data(), 0, (size_t)ForCoreLen * 2);
        }
        if (!Control.joinable())
            Control = std::thread(&MicIn::ControlLoop, this);
        fprintf(stderr, "mic: the game listens\n");
    }
    Cv.notify_all();
}

void MicIn::GameStop()
{
    if (!Enabled)
        return;
    if (Wants.exchange(false, std::memory_order_relaxed))
    {
        StopAtUs.store(NowUs(), std::memory_order_relaxed);
        fprintf(stderr, "mic: the game stopped listening\n");
    }
    Cv.notify_all();
}

int MicIn::Read(int16_t* data, int maxLen)
{
    const int n = std::min(maxLen, ForCoreLen - ForCorePos);
    if (n <= 0)
        return 0;
    memcpy(data, ForCore.data() + ForCorePos, (size_t)n * 2);
    ForCorePos += n;
    return n;
}

void MicIn::Pause(bool sleep)
{
    if (!Enabled || !Control.joinable())
        return;
    PauseSleep.store(sleep, std::memory_order_relaxed);
    Paused.store(true, std::memory_order_release);
    Cv.notify_all();
}

void MicIn::Resume()
{
    if (!Enabled || !Control.joinable())
        return;
    ResumeGen.fetch_add(1, std::memory_order_relaxed);
    Paused.store(false, std::memory_order_release);
    Cv.notify_all();
}

// ---- the stream (the control thread) -----------------------------------------------

void MicIn::ControlLoop()
{
    pthread_setname_np(pthread_self(), "mn-mic");
    // (an ordinary thread: the emulator's real time level it was created at is not for it)
    sched_param sp {};
    sched_setscheduler(0, SCHED_OTHER, &sp);
    int64_t pausedAt = 0;
    bool wasPaused = false;
    for (;;)
    {
        {
            std::unique_lock<std::mutex> lk(M);
            Cv.wait_for(lk, std::chrono::milliseconds(Stream && !Live.load() ? 10 : 50));
            if (Quit)
                break;
        }
        const int64_t now = NowUs();
        const bool paused = Paused.load(std::memory_order_acquire);
        if (paused && !wasPaused)
            pausedAt = now;
        wasPaused = paused;
        const bool on = UserOn.load(std::memory_order_relaxed);
        const bool wants = Wants.load(std::memory_order_relaxed);
        const bool linger = !wants && now - StopAtUs.load(std::memory_order_relaxed) < kLingerUs;
        const bool run = on && !paused && (wants || linger);
        // the menu: stopped (no capture), kept open for a quick return; a sleep or a
        // long stay closes it
        const bool keepStopped = on && paused && !PauseSleep.load(std::memory_order_relaxed) && now - pausedAt < kPauseKeepUs &&
                                 (wants || linger);

        if (Stream && StreamStarted && Live.load(std::memory_order_relaxed))
            AgeSample();
        if (Disconnected.exchange(false))
        {
            if (Stream)
                CloseStream("disconnected (a route change), reopening");
            RetryAtUs = 0;
        }
        if (FloatingInput.exchange(false) && Stream)
        {
            NoExclusive = true;
            CloseStream("the exclusive input reads like an unrouted ADC (RMS above -7 dBFS), reopening shared");
            RetryAtUs = 0;
        }
        if (Stream && StreamStarted && !Live.load(std::memory_order_relaxed) && now - StartedUs > kNoCallbackUs)
        {
            const bool wasExclusive = StreamExclusive;
            CloseStream("no callback in 500 ms");
            if (wasExclusive)
                NoExclusive = true;
            else
                RetryAtUs = now + kRetryUs;
        }
        if (run)
        {
            if (!Stream && now >= RetryAtUs)
            {
                bool ok = false;
                for (int a = NoExclusive ? 1 : 0; a < 3 && !ok; a++)
                    ok = OpenStream(a);
                if (!ok)
                {
                    RetryAtUs = now + kRetryUs;
                    if (!FailLogged)
                        fprintf(stderr, "mic: no input stream could be opened (no microphone, or recording refused): the game hears silence\n");
                    FailLogged = true;
                }
            }
            else if (Stream && !StreamStarted)
            {
                const int64_t t0 = NowUs();
                CallbacksAtStart = Callbacks.load();
                const aaudio_result_t r = AAudioStream_requestStart((AAudioStream*)Stream);
                if (r != AAUDIO_OK)
                    CloseStream(AAudio_convertResultToText(r));
                else
                {
                    StreamStarted = true;
                    StartedUs = NowUs();
                    fprintf(stderr, "mic: capture started again (%.1f ms)\n", (StartedUs - t0) / 1000.0);
                }
            }
        }
        else if (Stream)
        {
            if (keepStopped)
            {
                if (StreamStarted)
                {
                    const int64_t t0 = NowUs();
                    AAudioStream_requestStop((AAudioStream*)Stream);
                    aaudio_stream_state_t next = AAUDIO_STREAM_STATE_UNINITIALIZED;
                    AAudioStream_waitForStateChange((AAudioStream*)Stream, AAUDIO_STREAM_STATE_STOPPING, &next, 100000000LL);
                    StreamStarted = false;
                    Live.store(false, std::memory_order_relaxed);
                    fprintf(stderr, "mic: capture stopped for the pause (%.1f ms)\n", (NowUs() - t0) / 1000.0);
                }
            }
            else
                CloseStream(!on ? "the microphone is off" : paused ? (PauseSleep.load() ? "sleep" : "a long pause")
                                                                    : "the game stopped listening");
        }
    }
}

bool MicIn::OpenStream(int attempt)
{
    static const struct { aaudio_performance_mode_t Perf; aaudio_sharing_mode_t Share; const char* Name; } kTry[3] = {
        {AAUDIO_PERFORMANCE_MODE_LOW_LATENCY, AAUDIO_SHARING_MODE_EXCLUSIVE, "low latency, exclusive"},
        {AAUDIO_PERFORMANCE_MODE_LOW_LATENCY, AAUDIO_SHARING_MODE_SHARED, "low latency, shared"},
        {AAUDIO_PERFORMANCE_MODE_NONE, AAUDIO_SHARING_MODE_SHARED, "shared"},
    };
    const int64_t t0 = NowUs();
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK || !b)
        return false;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setPerformanceMode(b, kTry[attempt].Perf);
    AAudioStreamBuilder_setSharingMode(b, kTry[attempt].Share);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    // two channels: a device with one microphone on one side of a stereo capture
    // (the RG DS Plus) keeps its level (a mono stream averages the silent side in)
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, 48000);
    // the plain microphone source: the HAL's own route for it (Main Mic)
    AAudioStreamBuilder_setInputPreset(b, AAUDIO_INPUT_PRESET_GENERIC);
    AAudioStreamBuilder_setDataCallback(b, (AAudioStream_dataCallback)DataCallback, this);
    AAudioStreamBuilder_setErrorCallback(b, (AAudioStream_errorCallback)ErrorCallback, this);
    AAudioStream* s = nullptr;
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK || !s)
    {
        fprintf(stderr, "mic: %s input refused: %s\n", kTry[attempt].Name, AAudio_convertResultToText(r));
        return false;
    }
    const bool exclusive = AAudioStream_getSharingMode(s) == AAUDIO_SHARING_MODE_EXCLUSIVE;
    // (an exclusive request the service turned into a shared stream is taken as it is)
    const int rate = AAudioStream_getSampleRate(s);
    const int ch = AAudioStream_getChannelCount(s);
    if (rate < 8000 || rate > 192000 || ch < 1 || AAudioStream_getFormat(s) != AAUDIO_FORMAT_PCM_I16)
    {
        fprintf(stderr, "mic: %s input gave %d Hz, %d channels, format %d: not usable\n", kTry[attempt].Name, rate, ch,
                (int)AAudioStream_getFormat(s));
        AAudioStream_close(s);
        return false;
    }
    const int64_t tOpen = NowUs();
    Stream = (AAudioStreamStruct*)s;
    StreamExclusive = exclusive;
    Channels = ch;
    ChanL = ChanR = 0;
    ChanPick = 0;
    CheckFrames = 0;
    CheckSq = 0;
    DumpCapRate = rate;
    StreamFrames = 0;
    CbN.store(0, std::memory_order_relaxed);
    CbW.store(W.load(), std::memory_order_relaxed);
    DevRate.store(rate, std::memory_order_relaxed);
    StreamGen.fetch_add(1, std::memory_order_release);
    Live.store(false, std::memory_order_relaxed);
    CallbacksAtStart = Callbacks.load();
    r = AAudioStream_requestStart(s);
    if (r != AAUDIO_OK)
    {
        fprintf(stderr, "mic: %s input would not start: %s\n", kTry[attempt].Name, AAudio_convertResultToText(r));
        AAudioStream_close(s);
        Stream = nullptr;
        return false;
    }
    StreamStarted = true;
    StartedUs = NowUs();
    char text[256];
    snprintf(text, sizeof text, "AAudio %d Hz, %d channel%s, %s, %s, burst %d, buffer %d of %d frames", rate, ch, ch == 1 ? "" : "s",
             exclusive ? "exclusive (MMAP)" : "shared", PerfName(AAudioStream_getPerformanceMode(s)),
             AAudioStream_getFramesPerBurst(s), AAudioStream_getBufferSizeInFrames(s), AAudioStream_getBufferCapacityInFrames(s));
    {
        std::lock_guard<std::mutex> lk(M);
        ModeText = text;
    }
    fprintf(stderr, "mic: input open: %s (asked %s; open %.1f ms, start %.1f ms)\n", text, kTry[attempt].Name, (tOpen - t0) / 1000.0,
            (StartedUs - tOpen) / 1000.0);
    if (Out)
        fprintf(stderr, "mic: the game's output meanwhile: %s\n", Out->Describe().c_str());
    FailLogged = false;
    return true;
}

// The capture age: how long before a frame starts the first sample the game hears in
// it reached the device's ADC. The stream's timestamp dates one of its frames at the
// ADC; the callbacks tell which FIFO place this stream's frame count reached; the
// consumer tells where a frame's read began and when.
void MicIn::AgeSample()
{
    int64_t pos = 0, tns = 0;
    const aaudio_result_t tr = AAudioStream_getTimestamp((AAudioStream*)Stream, CLOCK_MONOTONIC, &pos, &tns);
    if (tr != AAUDIO_OK || tns <= 0)
    {
        if (AgeFails++ == 0)
            fprintf(stderr, "mic: the input stream has no timestamp (%s): no capture age\n", AAudio_convertResultToText(tr));
        return;
    }
    uint64_t w = 0, n = 0, fpos = 0;
    int64_t fns = 0;
    for (int tries = 0; tries < 4; tries++)
    {
        const uint32_t a = CbSeq.load(std::memory_order_acquire);
        w = CbW.load(std::memory_order_relaxed);
        n = CbN.load(std::memory_order_relaxed);
        if (!(a & 1) && CbSeq.load(std::memory_order_acquire) == a)
            break;
    }
    for (int tries = 0; tries < 4; tries++)
    {
        const uint32_t a = FrameSeq.load(std::memory_order_acquire);
        fns = FrameStartNs.load(std::memory_order_relaxed);
        fpos = FrameStartPos.load(std::memory_order_relaxed);
        if (!(a & 1) && FrameSeq.load(std::memory_order_acquire) == a)
            break;
    }
    const int rate = DevRate.load(std::memory_order_relaxed);
    if (!rate || !fns || fpos > w || w - fpos > n || NowUs() * 1000 - fns > 100000000LL)
    {
        if (AgeFails++ < 3)
            fprintf(stderr, "mic: capture age not taken: rate %d, frame start %lld, read %llu, written %llu, stream frames %llu\n", rate,
                    (long long)fns, (unsigned long long)fpos, (unsigned long long)w, (unsigned long long)n);
        return;
    }
    const double frame = (double)n - (double)(w - fpos);          // this stream's count of the frame's first sample
    const double atAdc = (double)tns + (frame - (double)pos) * 1e9 / rate;
    const double ageUs = ((double)fns - atAdc) / 1000.0;
    if (ageUs <= 0 || ageUs > 1e6)
        return;
    AgeSumUs.fetch_add((uint64_t)ageUs, std::memory_order_relaxed);
    AgeN.fetch_add(1, std::memory_order_relaxed);
    if ((uint64_t)ageUs > AgeMaxUs.load(std::memory_order_relaxed))
        AgeMaxUs.store((uint64_t)ageUs, std::memory_order_relaxed);
}

void MicIn::CloseStream(const char* why)
{
    if (!Stream)
        return;
    const int64_t t0 = NowUs();
    AAudioStream* s = (AAudioStream*)Stream;
    if (StreamStarted)
    {
        AAudioStream_requestStop(s);
        aaudio_stream_state_t next = AAUDIO_STREAM_STATE_UNINITIALIZED;
        AAudioStream_waitForStateChange(s, AAUDIO_STREAM_STATE_STOPPING, &next, 100000000LL);
    }
    AAudioStream_close(s);
    Stream = nullptr;
    StreamStarted = false;
    Live.store(false, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(M);
        ModeText.clear();
    }
    fprintf(stderr, "mic: input closed: %s (%.1f ms; %llu frames captured so far)\n", why, (NowUs() - t0) / 1000.0,
            (unsigned long long)CapturedTotal.load());
    if (Out)
        fprintf(stderr, "mic: the game's output meanwhile: %s\n", Out->Describe().c_str());
}

std::string MicIn::Mode()
{
    std::lock_guard<std::mutex> lk(M);
    return ModeText;
}

void MicIn::ErrorCallback(AAudioStreamStruct* stream, void* user, int32_t error)
{
    // (AAudio's own thread: the control thread closes and reopens)
    MicIn* self = static_cast<MicIn*>(user);
    fprintf(stderr, "mic: input stream error %s\n", AAudio_convertResultToText(error));
    self->Disconnected.store(true, std::memory_order_release);
    self->Cv.notify_all();
    (void)stream;
}

// ---- the capture callback (producer) -----------------------------------------------

int MicIn::DataCallback(AAudioStreamStruct* stream, void* user, void* data, int32_t frames)
{
    MicIn* self = static_cast<MicIn*>(user);
    const uint64_t n = self->Callbacks.fetch_add(1, std::memory_order_relaxed);
    // the first callback of a stream (and every 256th): lift the callback thread (short
    // work, it should never wait behind the emulator for a core)
    if (self->RealTime && (n == self->CallbacksAtStart || (n & 255) == 0))
    {
        sched_param cur {};
        const int pol = sched_getscheduler(0) & ~SCHED_RESET_ON_FORK;
        sched_getparam(0, &cur);
        if (pol == SCHED_OTHER || ((pol == SCHED_FIFO || pol == SCHED_RR) && cur.sched_priority < kCallbackPrio))
        {
            sched_param sp {};
            sp.sched_priority = kCallbackPrio;
            sched_setscheduler(0, SCHED_FIFO, &sp);
        }
    }
    if (frames > 0)
    {
        int b = self->BurstMax.load(std::memory_order_relaxed);
        if (frames > b)
            self->BurstMax.store(frames, std::memory_order_relaxed);
        const int16_t* in = static_cast<const int16_t*>(data);
        for (int done = 0; done < frames;)
        {
            const int part = std::min(frames - done, kBlockMax);
            self->Capture(in + (size_t)done * self->Channels, part, self->Channels);
            done += part;
        }
    }
    // (for the capture age, see AgeSample: what this stream delivered and where it went)
    self->StreamFrames += frames > 0 ? (uint64_t)frames : 0;
    self->CbSeq.fetch_add(1, std::memory_order_acq_rel);
    self->CbW.store(self->W.load(std::memory_order_relaxed), std::memory_order_relaxed);
    self->CbN.store(self->StreamFrames, std::memory_order_relaxed);
    self->CbSeq.fetch_add(1, std::memory_order_release);
    self->Live.store(true, std::memory_order_relaxed);
    (void)stream;
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void MicIn::Capture(const int16_t* in, int frames, int channels)
{
    float* x = Block.data();
    const float k = 1.0f / 32768.0f;
    if (channels == 1)
    {
        for (int i = 0; i < frames; i++)
            x[i] = in[i] * k;
    }
    else
    {
        // one channel near silent (more than 12 dB below the other, over about half a
        // second): the other one alone; back to both under 6 dB
        double el = 0, er = 0;
        for (int i = 0; i < frames; i++)
        {
            const double l = in[i * channels], r = in[i * channels + 1];
            el += l * l;
            er += r * r;
        }
        const double a = std::min(1.0, frames / (0.5 * std::max(8000, DevRate.load(std::memory_order_relaxed))));
        ChanL += (el / frames - ChanL) * a;
        ChanR += (er / frames - ChanR) * a;
        if (ChanPick == 0 && ChanL > 16.0 * ChanR + 1.0)
            ChanPick = 1;
        else if (ChanPick == 0 && ChanR > 16.0 * ChanL + 1.0)
            ChanPick = 2;
        else if (ChanPick != 0 && ChanL < 4.0 * ChanR + 1.0 && ChanR < 4.0 * ChanL + 1.0)
            ChanPick = 0;
        if (ChanPick == 1)
            for (int i = 0; i < frames; i++)
                x[i] = in[i * channels] * k;
        else if (ChanPick == 2)
            for (int i = 0; i < frames; i++)
                x[i] = in[i * channels + 1] * k;
        else
            for (int i = 0; i < frames; i++)
                x[i] = (in[i * channels] + in[i * channels + 1]) * (0.5f * k);
    }
    const int rate = std::max(8000, DevRate.load(std::memory_order_relaxed));
    // an exclusive (MMAP) input the HAL did not route reads as a floating ADC: full
    // scale noise (an RMS of 1/sqrt(3) of full scale) or the rails, from the start
    if (StreamExclusive && CheckFrames < (uint64_t)rate / 4)
    {
        for (int i = 0; i < frames; i++)
            CheckSq += (double)x[i] * x[i];
        CheckFrames += frames;
        if (CheckFrames >= (uint64_t)rate / 4 && sqrt(CheckSq / CheckFrames) > 0.45)
        {
            FloatingInput.store(true, std::memory_order_release);
            Cv.notify_all();
        }
    }
    // (tests) the sine instead of the microphone, never in hardcore
    if (InjectOk.load(std::memory_order_relaxed))
    {
        const uint64_t len = SweepSecs > 0 ? (uint64_t)(SweepSecs * rate) : 0;
        for (int i = 0; i < frames; i++)
        {
            x[i] = (float)(ToneAmp * sin(ToneAngle));
            double f = ToneHz;
            if (len)
            {
                f = ToneHz + (SweepTo - ToneHz) * (double)(ToneN % len) / (double)len;
                ToneN++;
            }
            ToneAngle += 2.0 * M_PI * f / rate;
        }
        ToneAngle = fmod(ToneAngle, 2.0 * M_PI);
    }
    GateBlock(x, frames);
    if (!DumpCap.empty())
    {
        for (int i = 0; i < frames && DumpCapN < DumpCap.size(); i++)
            DumpCap[DumpCapN++] = (int16_t)std::clamp(lrintf(x[i] * 32768.0f), -32768L, 32767L);
    }
    CapturedTotal.fetch_add(frames, std::memory_order_relaxed);
    const uint64_t w = W.load(std::memory_order_relaxed), r = R.load(std::memory_order_acquire);
    const uint64_t room = kFifo - std::min<uint64_t>(kFifo, w - r);
    const int put = (int)std::min<uint64_t>(room, (uint64_t)frames);
    for (int i = 0; i < put; i++)
        Fifo[(w + i) & (kFifo - 1)] = x[i];
    W.store(w + put, std::memory_order_release);
    if (put < frames)
        DropsTotal.fetch_add(frames - put, std::memory_order_relaxed);
}

// The Mic Noise Gate (drastic-nano's expander): a one pole high-pass at about 120 Hz
// takes the rumble and handling thumps out, then each 5 ms piece is scaled by
// level / threshold while the level, a fast attack and 80 ms release envelope of
// the pieces' RMS, sits below the threshold (2:1 downward expansion; deep in the
// noise, below 2 % of the threshold's gain, it is silence). The gain moves in a
// ramp across each piece, so its steps are not heard.
void MicIn::GateBlock(float* x, int n)
{
    const int mode = GateMode.load(std::memory_order_relaxed);
    if (mode != GateSeen)
    {
        GateSeen = mode;
        HpX1 = HpY1 = 0.0f;
        GateEnv = 0.0f;
        GateGain = 1.0f;
    }
    if (mode == 0)
        return;
    static const float kThreshold[4] = {0.0f, 0.005f, 0.0126f, 0.0316f};   // -46, -38, -30 dBFS
    const float thr = kThreshold[mode];
    const int rate = std::max(8000, DevRate.load(std::memory_order_relaxed));
    const float hp = 1.0f / (1.0f + 2.0f * (float)M_PI * 120.0f / rate);
    const int piece = std::max(1, rate / 200);
    for (int at = 0; at < n; at += piece)
    {
        const int len = std::min(piece, n - at);
        float* p = x + at;
        double sq = 0;
        for (int i = 0; i < len; i++)
        {
            const float y = hp * (HpY1 + p[i] - HpX1);
            HpX1 = p[i];
            HpY1 = y;
            p[i] = y;
            sq += (double)y * y;
        }
        const float rms = (float)sqrt(sq / len);
        // release: 0.88 every 10 ms
        const float rel = powf(0.88f, (float)len / (0.01f * rate));
        GateEnv = rms > GateEnv ? rms : GateEnv * rel + rms * (1.0f - rel);
        float g = GateEnv >= thr ? 1.0f : GateEnv / thr;
        if (g < 0.02f)
            g = 0.0f;
        const float g0 = GateGain;
        if (g0 != 1.0f || g != 1.0f)
            for (int i = 0; i < len; i++)
                p[i] *= g0 + (g - g0) * (float)(i + 1) / len;
        GateGain = g;
    }
}

// ---- feeding the game (the consumer, the emulation thread) ----------------------------

void MicIn::BuildFilter(int devRate)
{
    FilterRate = devRate;
    Step = devRate / kDsRate;
    // cut at 45 % of the lower of the two rates (relative to the input's)
    const double fc = 2.0 * 0.45 * std::min((double)devRate, kDsRate) / devRate;
    const double beta = 6.0, i0b = BesselI0(beta);
    Taps.assign((size_t)(kOffsets + 1) * kTaps, 0.0f);
    for (int p = 0; p <= kOffsets; p++)
    {
        const double f = (double)p / kOffsets;
        double sum = 0;
        double h[kTaps];
        for (int k = 0; k < kTaps; k++)
        {
            const double t = (k - kTapsBefore) - f;     // distance of tap k from the read position
            const double sinc = fabs(t) < 1e-9 ? 1.0 : sin(M_PI * fc * t) / (M_PI * fc * t);
            const double u = t / (kTaps / 2);
            const double win = fabs(u) >= 1.0 ? 0.0 : BesselI0(beta * sqrt(1.0 - u * u)) / i0b;
            h[k] = fc * sinc * win;
            sum += h[k];
        }
        for (int k = 0; k < kTaps; k++)
            Taps[(size_t)p * kTaps + k] = (float)(h[k] / sum);   // unity at DC at every offset
    }
}

float MicIn::Tap(uint64_t base, double frac) const
{
    const double pf = frac * kOffsets;
    int p = (int)pf;
    if (p >= kOffsets)
        p = kOffsets - 1;
    const float a = (float)(pf - p);
    const float* h0 = &Taps[(size_t)p * kTaps];
    const float* h1 = h0 + kTaps;
    const uint64_t first = base - kTapsBefore;
    float y0 = 0, y1 = 0;
    for (int k = 0; k < kTaps; k++)
    {
        const float s = Fifo[(first + k) & (kFifo - 1)];
        y0 += s * h0[k];
        y1 += s * h1[k];
    }
    return y0 + (y1 - y0) * a;
}

void MicIn::Flush()
{
    const uint64_t w = W.load(std::memory_order_acquire);
    RdBase = w;
    RdFrac = 0;
    R.store(w >= (uint64_t)kTapsBefore ? w - kTapsBefore : 0, std::memory_order_release);
    FillAvg = -1;
    DevCount = DevNext = 0;
}

// n DS samples of this frame's audio into dst
void MicIn::Produce(int16_t* dst, int n, bool ff)
{
    if (n <= 0)
        return;
    const uint64_t w = W.load(std::memory_order_acquire);
    const double wantDev = kDsPerFrame * Step;
    const double jitter = kJitterMs * 1e-3 * FilterRate;
    if (Target <= 0)
        Target = 2.0 * wantDev + jitter;
    double pos = (double)RdBase + RdFrac;
    double fill = (double)w - pos;
    const double after = kTaps - kTapsBefore;           // samples needed past the read position
    auto out = [this](float v) -> int16_t
    {
        const long s = lrintf(v * Gain * 32768.0f);
        return (int16_t)std::clamp(s, -32768L, 32767L);
    };
    int made = 0;
    if (State == Feed::Waiting)
    {
        // (re)filling: silence until the aim is queued, then the freshest of it
        if (!Live.load(std::memory_order_relaxed) || fill < Target)
        {
            memset(dst, 0, (size_t)n * 2);
            return;
        }
        pos = (double)w - Target;
        fill = Target;
        State = Feed::Running;
        FadeIn = kFade;
        FillAvg = Target;
        DevCount = DevNext = 0;
    }
    // the drift, steered on the fill averaged over about a second (not on the raw
    // fill, which swings by a capture period); none of it in a fast forward
    if (!ff)
    {
        FillAvg = FillAvg < 0 ? fill : FillAvg + (fill - FillAvg) / 48.0;
        DevHist[DevNext] = (float)(fill - FillAvg);
        DevNext = (DevNext + 1) % kDevHist;
        DevCount = std::min(DevCount + 1, kDevHist);
        // the aim: a frame, the lowest dip below the average in the last two seconds
        // (a frame's worth until there are enough of them) and the frame start's margin
        double low = wantDev;
        if (DevCount >= 32)
        {
            low = 0;
            for (int i = 0; i < DevCount; i++)
                low = std::max(low, -(double)DevHist[i]);
        }
        Target = std::clamp(wantDev + jitter + low, wantDev + jitter, 4.0 * wantDev);
        const double err = (FillAvg - Target) / Target;
        Integral = std::clamp(Integral + err * 0.00005, -0.015, 0.015);
        Stretch = std::clamp(0.03 * err + Integral, -kMaxStretch, kMaxStretch);
        FillSum += fill;
        TargetSum += Target;
        StretchSum += Stretch;
        FillN++;
    }
    const double s = Step * (1.0 + Stretch);
    // (the window's closest call: what was queued beyond this frame's read)
    if (!ff)
        HeadroomMin = std::min(HeadroomMin, fill - (n * s + after));
    // far too much queued (frames lost): on to the newest aim's worth, crossfaded
    if (!ff && fill > Target + 1.5 * wantDev + std::max(0.0, -(double)*std::min_element(DevHist, DevHist + std::max(1, DevCount))))
    {
        const double to = (double)w - Target;
        const int xf = std::min(n, kFade);
        for (int i = 0; i < xf; i++)
        {
            const double pa = pos + i * s, pb = to + i * s;
            const float a = Tap((uint64_t)pa, pa - floor(pa)), b = Tap((uint64_t)pb, pb - floor(pb));
            const float g = (i + 0.5f) / xf;
            dst[i] = out(a + (b - a) * g);
        }
        made = xf;
        pos = to + xf * s;
        Trims++;
    }
    // what is there: the outputs whose taps are all written
    const double room = (double)w - after - pos;
    int avail = room < 0 ? 0 : (int)floor(room / s) + 1;
    double step = s;
    if (avail < n - made && !ff && n - made > 1 && room >= kBendMin * (n - made - 1) * s)
    {
        // a little short (a frame started early, a capture block came late): this
        // frame's read is slowed to what is there, a brief bend of the pitch (at most
        // 20 % for one frame) instead of a gap; the drift control fills up behind it
        step = room / (n - made - 1);
        avail = n - made;
        Bends++;
    }
    avail = std::min(avail, n - made);
    for (int i = 0; i < avail; i++)
    {
        const double p = pos + i * step;
        dst[made + i] = out(Tap((uint64_t)p, p - floor(p)));
    }
    pos += avail * step;
    if (FadeIn > 0)
    {
        for (int i = 0; i < made + avail && FadeIn > 0; i++, FadeIn--)
            dst[i] = (int16_t)(dst[i] * (float)(kFade - FadeIn + 1) / kFade);
    }
    made += avail;
    if (made < n)
    {
        // ran out: what there was fades out, then silence until the aim is queued again
        const int xf = std::min(made, kFade);
        for (int i = 0; i < xf; i++)
            dst[made - xf + i] = (int16_t)(dst[made - xf + i] * (float)(xf - i) / (xf + 1));
        memset(dst + made, 0, (size_t)(n - made) * 2);
        State = Feed::Waiting;
        if (!ff)
            Underruns++;
    }
    RdBase = (uint64_t)floor(pos);
    RdFrac = pos - floor(pos);
    R.store(RdBase >= (uint64_t)kTapsBefore ? RdBase - kTapsBefore : 0, std::memory_order_release);
}

void MicIn::BeforeFrame(melonDS::NDS& nds, bool ff, bool hardcore)
{
    if (!Enabled)
        return;
    Fill((int)nds.Mic.BufferedSamples(), ff, hardcore);
}

uint8_t MicIn::FrameLevel(bool hardcore)
{
    if (!Enabled)
        return 0;
    // (one frame's audio, as if the core's buffer held exactly the margin: what it hears is
    // made from the level, DualDs::MicRead)
    ForCoreLen = ForCorePos = 0;
    Fill(kCoreMargin, false, hardcore);
    int peak = 0;
    for (int i = 0; i < ForCoreLen; i++)
        peak = std::max(peak, std::abs((int)ForCore[i]));
    ForCorePos = ForCoreLen;
    // (below about -40 dBFS: quiet, no input; the noise gate has most of the room's hum out)
    if (peak < 330)
        return 0;
    return (uint8_t)std::min(255, peak / 128);
}

void MicIn::Fill(int coreBuffered, bool ff, bool hardcore)
{
    InjectOk.store(ToneHz > 0 && !hardcore, std::memory_order_relaxed);
    const bool listening = Wants.load(std::memory_order_relaxed);
    const uint32_t gen = StreamGen.load(std::memory_order_acquire);
    if (gen != GenSeen)
    {
        GenSeen = gen;
        const int rate = DevRate.load(std::memory_order_relaxed);
        if (rate > 0 && rate != FilterRate)
        {
            BuildFilter(rate);
            Target = 0;
        }
        Flush();
        if (State == Feed::Running)
            State = Feed::Waiting;
    }
    if (const uint32_t rg = ResumeGen.load(std::memory_order_relaxed); rg != ResumeSeen)
    {
        // back from a pause: nothing captured before it is heard
        ResumeSeen = rg;
        Flush();
        if (State == Feed::Running)
            State = Feed::Waiting;
    }
    if (!listening)
    {
        if (WasListening)
        {
            WasListening = false;
            State = Feed::Idle;
            ForCoreLen = ForCorePos = 0;
        }
        // (the stream lingers a moment: only its newest audio is kept for a quick return)
        const uint64_t w = W.load(std::memory_order_acquire);
        const double keep = Target > 0 ? Target : 2.0 * kDsPerFrame * Step;
        if ((double)(w - RdBase) > keep + kTaps)
        {
            RdBase = w - (uint64_t)keep;
            RdFrac = 0;
            R.store(RdBase - kTapsBefore, std::memory_order_release);
        }
        return;
    }
    if (FilterRate == 0)
        BuildFilter(DevRate.load(std::memory_order_relaxed) > 0 ? DevRate.load(std::memory_order_relaxed) : 48000);
    // No frame for a while (a pause of the game that did not come through Pause(), a
    // stall): what was queued meanwhile is no longer this moment's sound
    const int64_t now = NowUs();
    if (WasListening && State == Feed::Running && now - LastFrameUs > 150000)
    {
        Flush();
        State = Feed::Waiting;
    }
    LastFrameUs = now;
    if (!WasListening)
    {
        WasListening = true;
        State = Feed::Waiting;
        FrameAcc = 0;
        FadeIn = kFade;
    }
    ActiveInWindow = true;
    // this frame: what the core will read (795.72 a frame, the fractions carried) and
    // the margin, less what its buffer still holds
    FrameAcc += kDsPerFrame;
    const int want = (int)FrameAcc;
    FrameAcc -= want;
    const int need = std::clamp(want + kCoreMargin - coreBuffered, 0, kFrameMax);
    if (State == Feed::Running)
    {
        FrameSeq.fetch_add(1, std::memory_order_acq_rel);
        FrameStartNs.store(now * 1000, std::memory_order_relaxed);
        FrameStartPos.store(RdBase, std::memory_order_relaxed);
        FrameSeq.fetch_add(1, std::memory_order_release);
    }
    if (UserOn.load(std::memory_order_relaxed))
        Produce(ForCore.data(), need, ff);
    else
        memset(ForCore.data(), 0, (size_t)need * 2);
    ForCoreLen = need;
    ForCorePos = 0;
    Fed += need;
    for (int i = 0; i < need; i++)
        Peak = std::max(Peak, std::abs((int)ForCore[i]));
    if (!DumpGame.empty())
    {
        const size_t take = std::min((size_t)need, DumpGame.size() - DumpGameN);
        memcpy(DumpGame.data() + DumpGameN, ForCore.data(), take * 2);
        DumpGameN += take;
    }
}

MicIn::Stats MicIn::TakeStats()
{
    Stats s;
    if (!Enabled)
        return s;
    s.Active = ActiveInWindow;
    const uint64_t cap = CapturedTotal.load(), cbs = Callbacks.load(), drops = DropsTotal.load();
    s.Captured = cap - CapturedSeen;
    s.Callbacks = cbs - CallbacksSeen;
    s.Drops = drops - DropsSeen;
    CapturedSeen = cap;
    CallbacksSeen = cbs;
    DropsSeen = drops;
    s.BurstMax = BurstMax.exchange(0);
    const double rate = FilterRate > 0 ? FilterRate : 48000.0;
    s.FillMs = FillN ? FillSum / FillN * 1000.0 / rate : 0;
    s.TargetMs = FillN ? TargetSum / FillN * 1000.0 / rate : 0;
    s.StretchPct = FillN ? StretchSum / FillN * 100.0 : 0;
    s.Underruns = Underruns;
    s.Trims = Trims;
    s.Bends = Bends;
    s.Fed = Fed;
    s.Peak = Peak;
    s.Channel = ChanPick;
    s.HeadroomMs = HeadroomMin < 1e17 ? HeadroomMin * 1000.0 / rate : 0;
    HeadroomMin = 1e18;
    {
        const uint64_t n = AgeN.exchange(0), sum = AgeSumUs.exchange(0);
        s.AgeMs = n ? sum / 1000.0 / n : 0;
        s.AgeMaxMs = AgeMaxUs.exchange(0) / 1000.0;
    }
    FillSum = TargetSum = StretchSum = 0;
    FillN = Underruns = Trims = Bends = Fed = 0;
    Peak = 0;
    ActiveInWindow = Wants.load(std::memory_order_relaxed);
    return s;
}

void MicIn::WriteDumps()
{
    if (DumpPrefix.empty())
        return;
    if (DumpCapN)
        WriteWav(DumpPrefix + "_cap.wav", DumpCap.data(), DumpCapN, DumpCapRate > 0 ? DumpCapRate : 48000);
    if (DumpGameN)
        WriteWav(DumpPrefix + "_game.wav", DumpGame.data(), DumpGameN, 47605);
    fprintf(stderr, "mic: dumps written: %zu captured frames, %zu fed to the game (%s_cap.wav, %s_game.wav)\n", DumpCapN, DumpGameN,
            DumpPrefix.c_str(), DumpPrefix.c_str());
    DumpPrefix.clear();
}

}
