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

// The DS microphone: the device's microphone, through the audio HAL, into the
// emulated console.
//
// Capture. An AAudio input stream, opened only while the game listens (the core's
// Mic_Start, see melonDS::Mic) and closed a moment after it stops (Mic_Stop),
// never while the game stands in the menu or the device sleeps: nothing records
// unless a game is listening. It always goes through the audio HAL (AudioFlinger
// or its MMAP path), never raw ALSA, so the HAL sets the capture route: on the
// RG DS Plus the rk817's ADC floats without the HAL's "Capture MIC Path", and a
// floating input reads as full scale noise. Low latency first (LOW_LATENCY +
// EXCLUSIVE, the MMAP input where the HAL has one), then shared low latency, then
// a plain shared stream. An exclusive stream whose first quarter second looks like
// a floating input (RMS above -7 dBFS) is given up for a shared one. The open
// runs on a helper thread of its own: the emulator never waits for the audio
// service. No microphone, a refused permission, a stream that never calls back:
// the game hears silence and the log says so once.
//
// The callback turns each block into mono (the louder channel when one of the two
// is near silent, the RG DS Plus has one microphone on the left), runs the noise
// gate when it is on (Mic Noise Gate, the same expander drastic-nano has: a 120 Hz
// high-pass, then a 2:1 downward expander below -46 / -38 / -30 dBFS with a fast
// attack and an 80 ms release), and puts it into a lock free single producer,
// single consumer FIFO at the device's rate.
//
// Feeding the game. The core reads the microphone at 47605 Hz of emulated time
// (one sample every 704 ARM7 cycles, 795.72 a frame) from a buffer of its own that
// it fills through Mic_ReadInput. Right before each frame, BeforeFrame() tops that
// buffer up to exactly one frame plus a small margin (32 samples) with fresh audio
// from the FIFO, so the game never reads a sample twice and never waits on one,
// and the core's buffer adds under a millisecond. The FIFO is read through a band
// limited resampler (a windowed sinc, 16 taps) from the device rate to the DS rate,
// at a ratio that also takes up the drift between the capture clock and the
// emulator's frame rate (the panels' vblank, not the DS's 59.8261 Hz): the stretch
// follows the FIFO's fill level averaged over about a second, never the raw fill,
// which swings by a whole HAL period from frame to frame, and it is held within
// +-2 %. The fill aimed for is one frame, the swing seen in the last two seconds
// below the average, and 6 ms for the frame start's wander: 28 to 38 ms on the RG DS
// and the RG DS Plus (a shared input there, 256 frame callbacks that come in bunches).
// Too much queued (the emulator lost
// frames) is skipped with a 5 ms crossfade. A frame a little short (up to 20 %: a
// frame started early, a capture block came late) is read slower, a brief bend of
// the pitch instead of a gap; far too little (the emulator ran ahead) fades out over
// 5 ms and waits, in silence, until the FIFO holds the aim again, then fades in.
// The level is linear: Mic Level 0 / 1 / 2 = half, unity (the default), double.
//
// The pause (the menu, a slot, a shot, a sleep): the stream stops (a sleep closes
// it) and what was queued is dropped; the game goes on with fresh audio. A fast
// forward plays the captured audio at its own pitch in pieces, as drastic-nano's
// FIFO does: the emulator asks for audio three times as fast as it is captured, so
// a piece of fresh audio is followed by the silence of the refill, with fades at
// both ends; nothing stale, nothing repeated. A state load starts the core's
// buffer over (Mic::DoSavestate calls Mic_Start), and BeforeFrame refills it.
//
// MELONDS_NANO_MIC=0: no capture at all, the game hears silence (the old stubs).
// Tests, inert in RetroAchievements hardcore: MELONDS_NANO_MIC_TEST=tone:<Hz>[:<dBFS>]
// replaces the captured audio with a sine (the whole path but the microphone), sweep:<from>:<to>:<s>[:<dBFS>]
// with a linear sweep, over and over (its frequency dates each sample),
// MELONDS_NANO_MIC_DUMP=<prefix> writes what was captured and what the game was fed
// as <prefix>_cap.wav and <prefix>_game.wav at the exit (up to 60 s each).

#ifndef MELONDS_NANO_MICIN_H
#define MELONDS_NANO_MICIN_H

#include <stdint.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct AAudioStreamStruct;

namespace melonDS { class NDS; }

namespace MelonNano
{

class AudioOut;

class MicIn
{
public:
    ~MicIn() { Shutdown(); }

    // enabled false (MELONDS_NANO_MIC=0): the game hears silence and nothing opens.
    // out: the game's output stream, only looked at for the log (its mode around a
    // microphone open), may be null
    void Init(bool enabled, AudioOut* out, bool realTime);
    void Shutdown();

    // ---- the core's side (Platform::Mic_*), on the emulation thread ----
    void GameStart();
    void GameStop();
    int Read(int16_t* data, int maxLen);

    // the emulation thread, right before each RunFrame (after the input sample):
    // the core's buffer is topped up with this frame's audio. ff: a fast forward
    // frame; hardcore: RetroAchievements hardcore (the test tone stays off)
    void BeforeFrame(melonDS::NDS& nds, bool ff, bool hardcore);
    // In a dual session (DualDs.h) instead: this frame's audio taken as BeforeFrame takes it,
    // and only how loud it was given back (0 quiet .. 255), the microphone being an input there
    uint8_t FrameLevel(bool hardcore);

    // the game stands (the in-game menu while it pauses the game, a slot, a shot, a
    // sleep) and goes on: no capture meanwhile, nothing of before it is heard after;
    // sleep closes the stream instead of stopping it. A menu that leaves the game
    // running (RetroAchievements hardcore) is no pause: the game hears on, with
    // BeforeFrame() before each of its frames as always. (A gap of frames without a
    // Pause() is caught anyway: over 150 ms without a frame, the queue starts over.)
    void Pause(bool sleep);
    void Resume();

    // the Sound page's rows (Microphone, Mic Level, Mic Noise Gate): at the start
    // and when the menu closes
    void ApplySettings();

    struct Stats
    {
        bool Active = false;        // the game listened in the window
        uint64_t Captured = 0;      // frames from the stream
        uint64_t Callbacks = 0;
        int BurstMax = 0;           // the largest block the stream delivered
        double FillMs = 0;          // the FIFO's average fill before a frame's read
        double TargetMs = 0;        // ... and the fill aimed for
        double StretchPct = 0;      // the read ratio's drift part, %
        uint64_t Underruns = 0;     // frames whose audio ran out (not counted in a fast forward)
        uint64_t Trims = 0;         // skips of too much queued audio
        uint64_t Bends = 0;         // frames a little short of audio, read slower instead of cut
        uint64_t Drops = 0;         // captured frames dropped, FIFO full
        uint64_t Fed = 0;           // DS samples handed to the core
        int Peak = 0;               // the loudest sample fed
        int Channel = 0;            // of a stereo capture: 0 both, 1 the left alone, 2 the right alone
        double AgeMs = 0;           // capture age: the ADC to the start of the frame that hears it (average)
        double AgeMaxMs = 0;        // ... and the largest seen
        double HeadroomMs = 0;      // the least queued beyond a frame's read in the window (below 0: an underrun)
    };
    // since the last call (main's stats window)
    Stats TakeStats();
    // the stream's mode, for the log ("" while none is open)
    std::string Mode();

private:
    void Fill(int coreBuffered, bool ff, bool hardcore);
    static int DataCallback(AAudioStreamStruct* stream, void* user, void* data, int32_t frames);
    static void ErrorCallback(AAudioStreamStruct* stream, void* user, int32_t error);
    void ControlLoop();
    bool OpenStream(int attempt);
    void CloseStream(const char* why);
    void AgeSample();
    void Capture(const int16_t* in, int frames, int channels);
    void GateBlock(float* x, int n);
    void BuildFilter(int devRate);
    float Tap(uint64_t base, double frac) const;
    void Produce(int16_t* dst, int n, bool ff);
    void Flush();
    void WriteDumps();

    // ---- shared with the control thread ----
    bool Enabled = false;
    AudioOut* Out = nullptr;
    bool RealTime = true;
    std::thread Control;
    std::mutex M;
    std::condition_variable Cv;
    bool Quit = false;                      // under M
    std::atomic<bool> UserOn {true};        // the Microphone row
    std::atomic<bool> Wants {false};        // the game listens (GameStart .. GameStop)
    std::atomic<int64_t> StopAtUs {0};      // when it stopped listening (the linger)
    std::atomic<bool> Paused {false};
    std::atomic<bool> PauseSleep {false};
    std::atomic<bool> Disconnected {false};
    std::atomic<bool> FloatingInput {false}; // an exclusive stream that reads like an open input
    std::atomic<bool> Live {false};         // a started stream that has called back
    std::atomic<int> DevRate {0};           // its rate
    std::atomic<uint32_t> StreamGen {0};    // moves at every new stream
    std::atomic<uint32_t> ResumeGen {0};    // moves at every Resume() (the consumer flushes)
    AAudioStreamStruct* Stream = nullptr;   // control thread
    bool StreamStarted = false;             // control thread
    bool StreamExclusive = false;           // control thread
    bool NoExclusive = false;               // control thread: an exclusive stream read as an open input
    int64_t StartedUs = 0;                  // control thread: when it was started (the callback watchdog)
    uint64_t CallbacksAtStart = 0;
    int64_t RetryAtUs = 0;                  // control thread: after a failed open
    bool FailLogged = false;
    std::string ModeText;                   // under M

    // ---- the callback (producer) ----
    int Channels = 1;
    std::atomic<int> GateMode {0};
    int GateSeen = -1;
    float HpX1 = 0, HpY1 = 0;
    float GateEnv = 0, GateGain = 1;
    int GateFill = 0;                       // samples of the current 5 ms gate block
    double ChanL = 0, ChanR = 0;            // slow energies of the two channels
    int ChanPick = 0;                       // 0 both, 1 left, 2 right
    uint64_t CheckFrames = 0;               // the floating input check over the first 250 ms
    double CheckSq = 0;
    std::atomic<bool> InjectOk {false};
    double ToneAngle = 0;
    std::vector<float> Block;
    std::atomic<uint64_t> Callbacks {0}, CapturedTotal {0}, DropsTotal {0};
    std::atomic<int> BurstMax {0};
    uint64_t StreamFrames = 0;              // this stream's frames so far (callback)
    std::atomic<uint32_t> CbSeq {0};        // CbW and CbN as one pair (odd while written)
    std::atomic<uint64_t> CbW {0}, CbN {0}; // the FIFO's write count and the stream's frame count after a callback
    std::atomic<uint32_t> FrameSeq {0};     // FrameStartNs and FrameStartPos as one pair
    std::atomic<int64_t> FrameStartNs {0};
    std::atomic<uint64_t> FrameStartPos {0};
    std::atomic<uint64_t> AgeSumUs {0}, AgeN {0}, AgeMaxUs {0};
    int AgeFails = 0;                       // control thread

    // ---- the FIFO: mono float at the device rate ----
    static constexpr uint32_t kFifo = 1u << 15;
    std::vector<float> Fifo;
    std::atomic<uint64_t> W {0};            // written (producer)
    std::atomic<uint64_t> R {0};            // the oldest sample the consumer still needs

    // ---- the consumer (the emulation thread) ----
    enum class Feed { Idle, Waiting, Running };
    Feed State = Feed::Idle;
    bool WasListening = false;
    uint32_t GenSeen = 0, ResumeSeen = 0;
    int FilterRate = 0;
    double Step = 1.0;                      // device samples per DS sample, before the drift
    uint64_t RdBase = 0;                    // the read position, its whole part ...
    double RdFrac = 0;                      // ... and its fraction
    double FrameAcc = 0;
    int64_t LastFrameUs = 0;
    double FillAvg = -1;
    double Integral = 0;
    double Stretch = 0;
    double HeadroomMin = 1e18;
    double Target = 0;
    static constexpr int kDevHist = 128;
    float DevHist[kDevHist] = {};
    int DevCount = 0, DevNext = 0;
    int FadeIn = 0;                         // samples of the fade in still to go
    float Gain = 1.0f;
    std::vector<int16_t> ForCore;
    int ForCoreLen = 0, ForCorePos = 0;
    std::vector<float> Taps;                // the resampler's taps for kOffsets + 1 fractional offsets
    // window stats (emulation thread; TakeStats on the same thread)
    double FillSum = 0, TargetSum = 0, StretchSum = 0;
    uint64_t FillN = 0, Underruns = 0, Trims = 0, Bends = 0, Fed = 0;
    int Peak = 0;
    bool ActiveInWindow = false;
    uint64_t CapturedSeen = 0, CallbacksSeen = 0, DropsSeen = 0;

    // ---- tests ----
    double ToneHz = 0, ToneAmp = 0;
    double SweepTo = 0, SweepSecs = 0;      // a sweep instead of a tone (the callback counts its samples)
    uint64_t ToneN = 0;
    std::string DumpPrefix;
    std::vector<int16_t> DumpCap, DumpGame;
    size_t DumpCapN = 0, DumpGameN = 0;     // producer / consumer side
    int DumpCapRate = 0;
};

// Platform::Mic_* reach the session's microphone through this (nullptr: silence)
void SetMicIn(MicIn* mic);
MicIn* GetMicIn();

}

#endif // MELONDS_NANO_MICIN_H
