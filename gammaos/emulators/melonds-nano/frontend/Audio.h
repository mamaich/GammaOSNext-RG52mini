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

// Low latency audio output: an AAudio stream (LOW_LATENCY, EXCLUSIVE/MMAP
// when the HAL offers it, a two burst buffer) pulling from a lock free ring
// the emulator thread fills after every frame.
//
// The SPU already resamples to the stream's rate (blip_buf, SPU::
// SetOutputSampleRate). Because the emulator is locked to the panels' vblank
// (59.83 Hz) rather than the DS's 59.8261 Hz and both clocks drift against
// the audio clock, the fill level of the ring is held around a small target
// by trimming SPU::SetOutputSkew: a slow integrating controller, clamped to
// +-0.25% (+-0.5% off the gentle path), so the pitch never wanders audibly.
//
// A frame that takes more than one vblank (the emulator below full speed)
// delivers one DS frame of samples (~800) for two or more vblanks of playback,
// which no pitch trim can cover. Each frame's block is then lengthened by
// splicing pitch synchronous repeats into it (the block arrives whole, so this
// needs no lookahead and adds no delay); a block well above what the next
// interval needs is shortened the same way. The ring's trough stays on the
// same target either way. The block is sized for the usual interval to the
// next one (the middle of the last ones), so one long interval does not
// lengthen the blocks after it.
//
// An interval longer than the cushion (the frame loop waiting a whole period
// more for a later vblank, a frame that takes longer to emulate) would still
// run the ring dry before the next block arrives, and the callback would play
// silence. The callback lengthens the audio it has not played yet instead,
// the same way, a pitch period at a time, from the callback that leaves less
// than one callback's worth queued until the next block arrives. It only
// ever lengthens what is already queued, so it holds nothing back and adds
// no delay; the next block then goes in behind it at the usual trough. The
// two sides share the ring's tail under a lock the callback only tries: if
// the emulator thread is writing a block at that moment, the block is about
// to arrive anyway.
//
// The gentle path (default). Sizing every block to the fill level of the
// moment makes a splice out of every wobble of the frame's end against the
// callback's bursts: several lengthenings and shortenings a second in steady
// play, each a joint the ear can pick out. So the level that is steered is
// the LOWEST trough of the last three seconds, counted as it would be now
// (everything put into the queue since, splices, bridges and skew, is added
// to the older readings): the wobble sits above it and asks for nothing, the
// skew alone holds it two bursts and a margin above empty. Only audio that
// is really missing (a frame a period late leaves the queue a frame short)
// is made up by splicing, at most one joint a block while there is no hurry,
// at the place and lag in the block where the two pieces of signal differ
// least, and only if they differ little enough for the size of the debt; the
// rest waits for a better place in a later block. Where frames keep coming
// late (two within two seconds) a display period of spare audio is built up
// the same way, so the following late frames find the queue long enough and
// the callback has nothing to bridge; it is let go, through the skew, four
// seconds after the last late frame. Steady play keeps the short queue.
//
// The pace (the gentle path). Below full speed (a scene the emulator runs at
// 57 frames a second instead of 60) the game delivers 5 % less sound than the
// stream plays. That is measured, frames played against frames delivered
// over the last second, and from 0.6 % on every block owes its share of the
// difference: it is made up by pitch period repeats at the best matching
// places in the block as it arrives (one or two joints a block, 5 ms
// crossfades, never a quiet gap), so the sound lasts as long as the slower
// game without changing its pitch or holding anything back. The lowest
// trough's distance from the level is paid back the same way. The skew stays
// within 0.25 % (4 cents) of the game's pitch at all times: it only follows
// the clocks; more or less sound than that is joints. At full speed the pace
// owes nothing and nothing changes. A callback of a few ms (the Retroid
// Pocket Duo's 2 ms bursts) that finds the queue short bridges it over a
// 1.3 ms crossfade rather than play silence.

#ifndef MELONDS_NANO_AUDIO_H
#define MELONDS_NANO_AUDIO_H

#include <stdint.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct AAudioStreamStruct;

namespace melonDS { class NDS; }

namespace MelonNano
{

class AudioOut
{
public:
    // lift the callback thread to SCHED_FIFO 82, above the emulator (off with --no-rt)
    bool RealTime = true;
    // The gentle path (default, see the top): splices only for audio that is
    // really missing, placed where they are heard least. Off = every block
    // sized to the fill level of the moment (MELONDS_AUDIO_GENTLE=0).
    bool Gentle = true;
    // a period of spare audio while frames keep coming late (MELONDS_AUDIO_CUSHION=0: never)
    bool Cushion = true;
    bool Init(int targetMs);
    // the callback thread's level as last seen from the callback (policy << 8 | prio, -1 unknown)
    std::atomic<int> CallbackSched {-1};
    std::atomic<int> BoostErrno {0};
    void Shutdown();

    int SampleRate() const { return Rate; }
    bool Exclusive() const { return IsExclusive; }
    int BurstFrames() const { return Burst; }
    int BufferFrames() const { return BufFrames; }
    // the stream as it is now (rate, mode, burst, buffer, xruns, reopens), for the log; any thread
    std::string Describe() const;
    // when the last cue (PlayCue()) began to play: its first callback, NowUs() clock, 0 none
    int64_t CueStartedUs() const { return CueStartUs.load(std::memory_order_relaxed); }

    // after every emulated frame: moves the SPU's output into the ring and
    // updates the skew
    void Feed(melonDS::NDS& nds);

    // the Volume setting, 0..100 %; any thread, takes effect at the next callback
    // (100: the samples go out untouched)
    void SetVolume(int percent);

    // The game stops (the in-game menu): the audio queued fades out over 5 ms
    // and the rest of the queue is dropped, then the stream plays silence that
    // counts as no underrun. Call it once nothing feeds any more; it returns
    // when the fade is done. Resume() before the next Feed: the stream starts
    // over as at the start (it waits for its cushion of new samples) and fades
    // in, so neither end is heard as a click. The skew is kept: the clocks
    // drift the same with or without the pause
    void Pause();
    void Resume();
    // the stream stopped for the device's sleep and started again at the wake (see Audio.cpp)
    void Hold(bool on);

    // Fast forward (main.cpp's FastForwardState): every emulated frame still
    // feeds its samples, several frames a display period, and the sound plays
    // at its own pitch, in pieces, as drastic-nano's does. A block goes into
    // the queue while the queue stays under the usual level plus a piece
    // (kFfPieceMs); past that the blocks are dropped until the queue has played
    // down to the usual level, and the block that goes in then fades in over
    // the 5 ms that would have followed the last one kept, so a joint never
    // clicks. The player hears pieces of the game's sound of at least
    // kFfPieceMs with the time between them skipped, at most a piece behind
    // the picture. Nothing is spliced and the skew stays as it was meanwhile.
    // Off again: the queue goes back to the usual level at once (a 5 ms
    // crossfade in the callback from the oldest audio queued to the newest),
    // so the sound is in time with the picture from the first frame. Any
    // thread, between two Feeds (the feed thread drained); the unlock chime
    // (PlayCue()) waits while it is on, as it did while the sound was muted
    void SetFastForward(bool on);

    // A short sound mixed into the game's own (mono s16 at SampleRate(), the
    // caller keeps it alive and unchanged): the RetroAchievements chime. It
    // plays from the next callback at the Volume setting, a new one starting
    // over; no stream of its own, so it works whatever the sharing mode and
    // adds nothing to the latency. Any thread
    void PlayCue(const int16_t* mono, int frames);

    struct Stats
    {
        uint64_t Underruns = 0;     // callbacks that ran dry
        uint64_t Overflows = 0;     // frames dropped, ring full
        int FillMin = 0, FillMax = 0;
        double Skew = 1.0;
        int32_t XRuns = 0;          // AAudio's own count
        uint64_t Stretched = 0;     // frames added by splicing (emulator behind real time)
        uint64_t Squeezed = 0;      // frames removed by splicing
        uint64_t Bridged = 0;       // frames added by the callback to queued audio
        uint64_t Bridges = 0;       // callbacks that did so
        double QueuedMs = 0;        // the average queued in the ring as a callback starts (its latency)
        int Spare = 0;              // frames of spare audio held for late frames right now
        uint64_t Late = 0;          // feeds that came a display period late
        double Pace = 0;            // the stretch the pace asks for right now (0.05: 5 % longer)
        uint64_t Paced = 0;         // frames added for the pace
        double GentleUsAvg = 0;     // the gentle path's own time per feed (joints included), us
        int GentleUsMax = 0;
        uint64_t FfDropped = 0;     // fast forward: frames of the game's sound skipped between pieces
        uint64_t FfJoints = 0;      // ... and the joints made
    };
    // stats since the last call
    Stats TakeStats();

    // Debug capture (MELONDS_AUDIO_DUMP=<file prefix>): keeps up to the given
    // seconds of what the callback hands to AAudio and of the blocks the SPU
    // delivered, with a list of every splice, and writes <prefix>_out.wav,
    // <prefix>_in.wav and <prefix>_events.txt at Shutdown. Call before Init.
    void StartCapture(const char* prefix, int seconds);

private:
    static int DataCallback(AAudioStreamStruct* stream, void* user, void* data, int32_t frames);
    static void ErrorCallback(AAudioStreamStruct* stream, void* user, int32_t error);
    bool Open(bool exclusive);

    AAudioStreamStruct* Stream = nullptr;
    bool Held = false;                    // stopped by Hold(true), started again by Hold(false)
    int Rate = 48000;
    bool IsExclusive = false;
    int Burst = 0;
    int BufFrames = 0;
    int TargetMs = 0;
    std::atomic<int> TargetFrames {0};    // set by Open() before the stream starts

    // stereo s16 ring, one producer (emulator) one consumer (callback)
    std::vector<int16_t> Ring;
    uint32_t RingFrames = 0;
    std::atomic<uint64_t> WritePos {0}, ReadPos {0};
    std::atomic<bool> Primed {false};
    std::atomic<int> Gain {256};    // Volume as a factor of 256 (256 = 100 %)
    std::atomic<uint64_t> Underruns {0};
    std::atomic<bool> Restart {false};
    std::atomic<uint32_t> Reopens {0};
    int64_t ReopenCheckUs = 0;            // a reopened exclusive stream not yet seen to call back (feed side)
    uint64_t ReopenCallbacks = 0;
    // the reopen after a disconnect, on a helper thread (see StartReopen()): 0 none,
    // 1 opening (the helper owns the stream's fields, the feed drops the sound), 2 done
    std::atomic<int> ReopenState {0};
    std::thread Reopener;
    int64_t ReopenT0 = 0;
    bool ReopenWasExclusive = false;
    bool ReopenOk = false;
    void StartReopen(bool sharedOnly);
    // the stream open now is the plain one of a start during the boot (see Open())
    bool BootStream = false;
    int64_t BootAskUs = 0;
    // the first open of a game that started before the audio server (a resume at boot)
    void StartDeferredOpen();
    bool DeferredOpen = false;
    std::atomic<bool> StopDeferred {false};
    std::atomic<int64_t> CueStartUs {0};
    std::atomic<uint64_t> Callbacks {0};
    std::atomic<bool> Boosted {false};    // per stream: a reopened stream has a new callback thread
    uint32_t BoostCheck = 0;              // callback thread only

    // the cue (PlayCue()): the callback starts it over when the count moves
    std::atomic<const int16_t*> CuePcm {nullptr};
    std::atomic<int> CueLen {0};
    std::atomic<uint32_t> CueCount {0};
    uint32_t CueSeen = 0;                 // callback thread only
    int CuePos = 0;                       // callback thread only
    void MixCue(int16_t* out, uint32_t frames);

    // fast forward (see SetFastForward(); the emulator side under TailLock)
    static constexpr int kFfPieceMs = 70;
    bool FfOn = false;
    bool FfSkipping = false;              // blocks are dropped until the queue is back at the usual level
    std::vector<int16_t> FfTail;          // the start of the first block dropped: what followed the queue
    int FfTailLen = 0;
    std::atomic<uint64_t> FfDropped {0}, FfJoints {0};   // (TakeStats() reads them on another thread)
    bool ReBase = false;                  // the next Feed takes ReadPos as its start (after a jump)
    std::atomic<bool> FfQuiet {false};    // the callback leaves the cue out
    std::atomic<uint64_t> JumpTo {0};     // the callback crossfades to here and plays on from it (0: none)
    void FeedFastForward(uint64_t w, int fill, int got);

    // the pause (see Pause()): 0 playing, 1 fading out, 2 silent
    static constexpr int kFadeFrames = 240;
    std::atomic<int> PauseState {0};
    std::atomic<bool> FadeInReq {false};
    int FadeOutDone = 0;                  // callback thread only (set before PauseState goes to 1)
    int FadeInDone = kFadeFrames;         // callback thread only: frames of the fade in played

    // splicing: history + the block being spliced, stereo, and a second
    // buffer for the result (one set for each side, sized at Init)
    struct SpliceBuf
    {
        std::vector<int16_t> Work, Work2;
        std::vector<float> Quarter;       // mono at a quarter of the rate, for the search
        std::vector<double> Energy;       // running sum of its squares
        int Len = 0;
        void Reserve(size_t frames);
    };
    struct SplicePick { int T = -1, Lag = 0, Blend = 240; float Miss = 1e9f; };
    // blend: the crossfade and match window, a multiple of 4, at most 480 (kBlendLong)
    // step: the places tried, this far apart (a multiple of 4)
    static SplicePick PickSplice(SpliceBuf& b, int lo, int hi, int maxLag, bool insert, int want, int blend = 240, int step = 48);
    static void ApplySplice(SpliceBuf& b, const SplicePick& pick, bool insert);
    void FeedGentle(int fill, int got, int played);
    static int Splice(SpliceBuf& b, int t, int maxLag, bool insert);
    static int Stretch(SpliceBuf& b, int delta);     // the frames added (or removed, negative)
    void LoadHistory(SpliceBuf& b, uint64_t end) const;
    void Bridge(int frames);                         // the callback's side, see the top

    // WritePos and the queued audio change under this lock (the callback
    // reads without it, it only tries it to bridge)
    std::mutex TailLock;
    SpliceBuf Feeding, Bridging;
    std::vector<int16_t> Block;           // this frame's samples from the SPU
    static constexpr int kIntervals = 9;
    int Played[kIntervals] = {};          // frames played in the last Feed intervals
    int PlayedCount = 0, PlayedNext = 0;
    uint64_t LastRead = 0;
    uint64_t Stretched = 0, Squeezed = 0, Paced = 0;
    std::atomic<uint64_t> Bridged {0}, Bridges {0};
    std::atomic<uint64_t> QueuedSum {0}, QueuedCount {0};

    // controller
    double Integral = 0;
    double Skew = 1.0;
    double FillAvg = -1;
    uint64_t Overflows = 0;
    int FillMin = 1 << 30, FillMax = 0;
    std::vector<int16_t> Tmp;

    // the gentle path's view of the queue (emulator side, under TailLock)
    static constexpr int kLowWindow = 180;     // feeds, 3 s
    int LowHist[kLowWindow] = {};         // fill before each block, less Shift at that time
    int LowCount = 0, LowNext = 0;
    double Shift = 0;                     // frames put into the queue beyond the SPU's own: splices, bridges, skew
    std::atomic<uint64_t> BridgeSum {0};  // all frames the callback ever added
    uint64_t BridgeSeen = 0;
    int BridgesInGap = 0;                 // bridges since the last block (under TailLock)
    int Low = 0;                          // the lowest trough of the window as it would be now
    int Spare = 0;                        // spare audio wanted on top of the usual trough
    // the pace (see the top): frames played and frames the SPU delivered, both
    // fading over about a second, the stretch they ask for and what it still owes
    double PacePlayed = 0, PaceGot = 0;
    double PaceStretch = 0;
    double PaceOwed = 0;
    bool PaceOn = false;
    int PaceBlend = 240;                  // its joints' crossfade (MELONDS_AUDIO_PACE_BLEND)
    int PaceStep = 16;                    // and the places tried for them (MELONDS_AUDIO_PACE_STEP)
    int64_t GentleUs = 0, GentleUsMax = 0;    // (feed side, TakeStats() under the SPU's output lock)
    int GentleFeeds = 0;
    void ResetPace() { PacePlayed = PaceGot = PaceStretch = PaceOwed = 0; PaceOn = false; }
    long FeedIndex = 0, LastLate = -100000, SpareHold = 0;
    uint64_t LateCount = 0;

    // debug capture
    struct CapEvent { char Kind; uint64_t Pos; int A, B, C, D; };
    std::string CapPrefix;
    std::vector<int16_t> CapOut, CapIn;
    size_t CapOutN = 0, CapInN = 0;               // samples kept (callback / feed side)
    std::vector<CapEvent> CapCb, CapFeed;         // one list per side, sized up front
    size_t CapCbN = 0, CapFeedN = 0;
    uint64_t CapOutPos = 0;                       // frames handed out since the capture began
    void WriteCapture();
    void NoteCb(char kind, uint64_t pos, int a, int b, int c = 0, int d = 0)
    {
        if (CapCbN < CapCb.size()) CapCb[CapCbN++] = {kind, pos, a, b, c, d};
    }
    void NoteFeed(char kind, uint64_t pos, int a, int b, int c = 0, int d = 0)
    {
        if (CapFeedN < CapFeed.size()) CapFeed[CapFeedN++] = {kind, pos, a, b, c, d};
    }
};

}

#endif // MELONDS_NANO_AUDIO_H
