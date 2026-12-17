/*
    Copyright 2026 GammaOS

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.
*/

// Dual DS sessions: netplay by inputs. Every console of a two player session runs both
// players' DSes: DS 0 (the first player's, the host's) and DS 1 (the second player's). The DS
// this console's player plays is the one it shows (DS A, on the emulation thread, drawn by the
// Vulkan renderer); the other is DS B (on a thread of its own, mn-dualb, drawing nothing anyone
// sees). The two are linked by local wireless in emulated time (DualLink.h). For both consoles
// to compute the same two DSes, everything either DS can observe comes from the emulated
// machines and the inputs given to each at a fixed frame:
//   - the wireless between them is DualLink's, never the host's clock;
//   - the accuracy (Fast or Accurate) is set once, before the first frame, the same for both;
//   - each DS's microphone is an input like the keys: how loud its player's microphone was over
//     the frame (a byte), heard by the DS as noise of that level made the same way on every
//     console (DualDs.cpp MicRead);
//   - each DS's display captures come from one software path, whichever console shows it
//     (DualCapture.h);
//   - DS B's save writes stay in its memory;
//   - each DS's keys, touch and lid are taken at the start of its frames: in a session over
//     the network (DualNet.h) the player's own, sampled D frames before, for DS A and the
//     other console's player's, D frames after that console sampled them, for DS B; else
//     from a replay, the player (DS A) or, for tests, debug.dualds.keys (DS B).
// The frames are numbered for each DS from its first RunFrame (1, 2, ...); a DS's inputs are
// those of its own frame n. Neither DS runs more than MELONDS_DUALDS_BEHIND frames' worth of
// emulated time ahead of the other (each waits at the start of its frames; in time, not frames:
// see DualDs.cpp AHook). Both DSes are hashed after every frame of a session over the network
// and the hashes compared with the other console's (DualNet.h).
//
// MELONDS_DUALDS=1               a dual session (off: nothing here runs; MELONDS_DUALNET sets it too)
// MELONDS_DUALDS_SHOW=0|1        the DS this console shows, without a network session (tests:
//                                default 0; a session over the network shows its player's)
// MELONDS_DUALDS_CPU=<n>         the core DS B's thread is held to (default: the emulation
//                                thread's cores)
// MELONDS_DUALDS_RENDER=capture  DS B's renderer (default): display captures only (DualCapture.h)
//                       eager    display captures only, every one drawn in full at once (step 1)
//                       blank    nothing at all (captures never land in its VRAM)
//                       soft     melonDS's software renderer, every line
// MELONDS_DUALDS_BEHIND=<n>      frames of emulated time DS B may be behind DS A (default 3)
// MELONDS_DUALDS_RTC=<YYYY-MM-DD hh:mm:ss>   both DSes' clock at the start (default: DS A's;
//                                over the network the host's, or the host's local time)
// MELONDS_DUALDS_NOSAVE=1        DS A's save writes are dropped too (tests from one save)
// MELONDS_DUALDS_RECORD=<file>   every DS's inputs, by frame, written to file (A: DS 0, B: DS 1)
// MELONDS_DUALDS_REPLAY=<file>   the inputs of both DSes taken from such a file (DS A's input
//                                from the player is ignored)
// MELONDS_DUALDS_HASH=<from>:<n>[:<step>] state hashes of both DSes after frames from .. from+n-1
//                                (every step-th of them)
//                                (statehash dsA / dsB lines for DS 0 / DS 1, see PrintStateHash in main.cpp)
// MELONDS_DUALDS_QUICKHASH=<n>   the per-frame hash (the one a network session compares) printed
//                                every n-th frame (dualhash lines)
// MELONDS_DUALDS_FRAMELOG=1      one line per frame and DS
// MELONDS_DUALNET_SCRIPT=<file>  over the network: this console's player's inputs taken from a
//                                recording like the above (its DS's lines), for tests
// debug.dualds.keys <hex>        DS B's held keys (bit 0 A ... bit 11 Y) without a replay

#ifndef MELONDS_NANO_DUALDS_H
#define MELONDS_NANO_DUALDS_H

#include <functional>
#include <memory>
#include <vector>

#include "types.h"

namespace melonDS { class NDS; class Renderer; }

namespace MelonNano
{
namespace DualDs
{

bool Wanted();
// the userdata DS B is made with (Platform.cpp tells the two apart by it)
void* BTag();
bool IsB(void* userdata);
// 0 for DS A, 1 for DS B
int Inst(void* userdata);
// a session runs (Start .. Stop)
bool Active();
// Platform.cpp: a DS's save write that is dropped (DS B's, and DS A's with MELONDS_DUALDS_NOSAVE)
bool DropSave(void* userdata);

// the renderer DS B gets (MELONDS_DUALDS_RENDER)
std::unique_ptr<melonDS::Renderer> MakeRenderer(melonDS::NDS& b);
// DS A's: its Vulkan renderer for the picture, the captures as DS B's (DualCapture.h)
std::unique_ptr<melonDS::Renderer> WrapShown(melonDS::NDS& a, std::unique_ptr<melonDS::Renderer> shown);

// The DS this console shows: 0 or 1 (MELONDS_DUALDS_SHOW, or the network session's)
int ShownDs();
void SetShownDs(int ds);
// The accuracy a network session agreed on: true and fast set when there is one
bool AgreedFast(bool& fast);
void SetAgreedFast(bool fast);
// The player's lid (the frontend's shortcut or the console's own lid): taken with the keys at
// the start of DS A's frames, never put on DS A directly in a session
void SetLocalLid(bool shut);
// DS A takes its keys and touch only from its frame hook (a session over the network, or a
// replay): the frontend hands the player's here instead of to DS A (a key change put on DS A
// directly can raise its key interrupt on one console only)
bool Controlled();
void SetLocalInput(melonDS::u32 keyMask, bool touching, melonDS::u16 x, melonDS::u16 y);

// the state hash main.cpp prints (what, frame)
using HashFn = std::function<void(melonDS::NDS& nds, const char* what, int frame)>;

// DS B, reset and set up like DS A (its game, clock, accuracy), joins DS A: the link opens,
// the frame hooks go in, DS B's thread starts. Called before DS A's first frame.
void Start(melonDS::NDS& a, std::unique_ptr<melonDS::NDS> b, bool realTime, HashFn hash);
// DS B stops and goes, the link closes; prints the session's numbers
void Stop();
// main, between two runs in this process (DualStart.h): no session, nothing recorded or
// counted, the switches read again from the environment by the next run
void StartOver();

// ---- a session over the network, as the frame loop sees it ----
//
// The session stands still now and then: a player opened the menu (both consoles stop between
// frames, at frames they agree on, DualNet::SetStop), the other console is slow or quiet (its
// input for the frames to come is not here), or the two are put back in step (a resync). The
// frame loop asks before each of DS A's frames whether it may run it, and idles while not:
// DS A then never waits inside a frame for an input that is not coming, and the loop keeps
// the menu and the notices going.
enum class Hold
{
    None,
    OwnStop,        // this console stopped (its menu)
    PeerMenu,       // the other player opened the menu
    Waiting,        // the other console's input is late
    Resync,         // the two are put back in step
    Ended,          // the other console left or the session's link is gone
};
// whether DS A may run its next frame (false: the loop idles and asks again)
bool MayRunFrame();
// the frame about to run is the last one before the session stands (it becomes the menu's
// frozen picture)
bool LastBeforeHold();
// DS A's frame is about to run (after MayRunFrame said it may)
void FrameStarting();
// why it stands, and since when (us; 0 when it does not)
Hold Holding();
long long HeldUs();
// Once per pass of the frame loop and of the menu, between DS A's frames: the stops the other
// console asked for, the resync's steps (the host's state taken and sent, or loaded)
void Service();
// this console's player opened the menu: the session stops (MayRunFrame says when); EndStop
// when it closes
// (here: at the frame the session stands at now, a stand the player turned into a pause)
void AskStop(bool here = false);
void EndStop();
// the stop asked by AskStop has come: the frame that just ran was the last
bool StopReached();
// The other console has been quiet or slow for a while: one frame is run without its input
// (to show the player a notice, which needs a frame), and the session counts as out of step
// until the host's state puts both consoles back in step
void BreakStep();
// a resync is under way or needed
bool OutOfStep();
// a frame ran without the other console (BreakStep, or DS A's wait inside a frame released
// when the other console went quiet)
bool Broken();
// DS A's state, saved or loaded by the frame loop (the renderer made ready for it as for a
// savestate); DS B's is done on its own thread
void SetStateHooks(std::function<bool(std::vector<melonDS::u8>&)> save, std::function<bool(const std::vector<melonDS::u8>&)> load);
// resyncs done in this session (for the log and the tests)
int Resyncs();
// the slack between the two DSes, in frames of emulated time (tests: MELONDS_DUALNET_ABTEST in main.cpp)
void SetBehind(int frames);

// ---- the microphone (an input, see above) ----
// this console's player's microphone level for DS A's next frame (0..255)
void SetLocalMic(melonDS::u8 level);
// Platform.cpp: a DS in a dual session reads its microphone here
int MicRead(void* userdata, melonDS::s16* data, int maxLength);

}
}

#endif
