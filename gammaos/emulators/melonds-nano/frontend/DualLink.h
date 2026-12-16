/*
    Copyright 2026 GammaOS

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.
*/

// The local wireless between two emulated DSes in one process (DualDs.h), defined by
// emulated time alone, so that two consoles that run the same pair compute it the same.
//
// Every frame a DS sends is stamped with the DS's emulated time (system cycles since it
// started; both DSes start together, so their times compare). A receiver at emulated time t
// sees exactly the frames stamped up to t - delay, never what the host's clock or thread
// timing would let through:
//   - a regular frame (Wifi CheckRX(0): beacons, joins, data) up to t - LinkDelay;
//   - a joined DS waiting for its host's frames (CheckRX(2)) up to t (no delay: the host's
//     commands and acknowledgements give the times it may run to, Wifi.cpp NextSync);
//   - a host's replies (RecvReplies, called when its command has gone out at r): the reply
//     to that command sent up to r + ReplyWindow.
// To know there is nothing more to see, the receiver waits until the other DS's published
// time has passed the limit. That is the only time one DS waits for the other: a DS runs on
// without waiting whenever it does not receive, or the frame it needs is already there, or
// the other is already past the limit. Each DS publishes its time at every slice end that
// runs an event (NDS::LinkClock; with the radio on that is every 8 us of emulated time) and
// whenever it waits.
//
// Two DSes can wait for each other only through a host's replies (the host waits ahead of
// its own time, r + ReplyWindow, a receive never does) or two receives at the very same
// time: when the other is stuck in a wait that only this DS's progress can end and has
// nothing to take, it is as good as finished up to there, and the waiting host decides at
// once (the reply is missed). Being stuck is a state each DS reaches through its own
// emulation, so the decision is the same on every run.
//
// Not for the frame gate (DualDs: a DS waits for the inputs of its next frame): a DS waiting
// there is never taken as stuck, so how early inputs come never changes what is decided.
//
// The wireless timestamp a receiver gets is the sender's wireless clock moved on by the
// emulated time the frame took to be seen (what a real frame's air time is), so a console
// that joins sets its clock to its host's (Wifi.cpp, association response).

#ifndef MELONDS_NANO_DUALLINK_H
#define MELONDS_NANO_DUALLINK_H

#include <vector>

#include "types.h"

namespace melonDS { class NDS; }

namespace MelonNano
{
namespace DualLink
{

// links DS 0 (shown) and DS 1 (second), both reset and not run yet
void Open(melonDS::NDS& a, melonDS::NDS& b);
// every wait in the link returns at once from here on (the session is ending)
void Abort();
// unlinks both (their threads no longer run frames)
void Close();
bool Active();

// a DS's frame starts or ended (DualDs): a DS sleeping on the link looks again
void Nudge(int inst);

// the wireless calls of a linked DS (Platform.cpp), inst 0 or 1
void Begin(int inst);
void End(int inst);
int SendPacket(int inst, const melonDS::u8* data, int len, melonDS::u64 timestamp);
int SendCmd(int inst, const melonDS::u8* data, int len, melonDS::u64 timestamp);
int SendReply(int inst, const melonDS::u8* data, int len, melonDS::u64 timestamp, melonDS::u16 aid);
int SendAck(int inst, const melonDS::u8* data, int len, melonDS::u64 timestamp);
int RecvPacket(int inst, melonDS::u8* data, melonDS::u64* timestamp);
int RecvHostPacket(int inst, melonDS::u8* data, melonDS::u64* timestamp);
melonDS::u16 RecvReplies(int inst, melonDS::u8* data, melonDS::u64 timestamp, melonDS::u16 aidmask);

// what a DS did on the link since the last call (DualDs counts it per frame)
struct Counters
{
    melonDS::u64 WaitNs = 0;        // waiting for the other DS, in all
    melonDS::u64 WaitMaxNs = 0;     // the longest single wait
    melonDS::u32 Waits = 0;         // waits that had to wait at all
    melonDS::u32 Sent = 0;          // frames sent (all kinds)
    melonDS::u32 Commands = 0;      // commands sent (host)
    melonDS::u32 RepliesGot = 0;    // replies to its commands that came (host)
    melonDS::u32 RepliesMissed = 0; // and that did not (window passed, or the other stuck)
    melonDS::u32 Stuck = 0;         // decisions taken because the other was stuck
    melonDS::u64 ReplyLateMax = 0;  // the latest reply after its host's call, system cycles
};
Counters Take(int inst);

// the link's constants in system cycles (DualDs prints them)
melonDS::u64 LinkDelay();
melonDS::u64 ReplyWindow();

// A DS held at a frame boundary for a while (DualDs: the session stands, both DSes are to
// stop between frames for a resync): from Release(true) on, a wait for a DS marked held is
// decided at once as if it were stuck (a receive sees nothing more, a host's reply is
// missed), so the other DS can run out its frame. It changes what a DS computes, so it is
// used only on the way to a resync, where the host's state replaces both consoles' anyway.
void Release(bool on);
void SetHeld(int inst, bool held);
// a DS is inside a wait for the other right now
bool InWait(int inst);

// The link's own state (the frames on their way, who has seen whom), for a resync: written
// with DS 0's side first whichever DS this console shows (dsA: the logical DS of inst 0), and
// read back the same way; then each DS's clock is published again (after its state loads)
std::vector<melonDS::u8> SaveState(int dsA);
bool LoadState(const std::vector<melonDS::u8>& data, int dsA);
void Republish();

}
}

#endif
