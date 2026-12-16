/*
    Copyright 2026 GammaOS

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.
*/

// Netplay by inputs between two consoles (DualDs.h): each console runs both players' DSes and
// the consoles send each other nothing but their own player's buttons, touch and lid, one set
// a frame, applied by both at the same frame of that player's DS.
//
// The session in three parts:
//   1. Connect (TCP, before the DSes are made): the consoles check they run the same game,
//      BIOS and build, and hand each other what their own player's DS starts from: its
//      firmware (nickname, birthday, colour, language, wireless address) and its save. The
//      host (the first player, logical DS 0) decides the rest: the clock both DSes start at,
//      the accuracy and the input delay. Both consoles then cold boot the same two DSes.
//   2. Go: both have made their DSes; the frames start together.
//   3. The frames (UDP): a console's player's input for frame n + delay is sampled when its
//      own DS starts frame n and sent at once, together with every earlier one the other
//      console has not acknowledged yet (a lost packet is covered by the next). The other
//      player's DS waits before a frame only when that frame's input has not come yet (it
//      never guesses). A thread here takes the packets in and sends again what is still
//      unacknowledged when nothing new went out for a while.
//   Desync check: both consoles hash both DSes after every frame (DualDs.cpp) and send the
//   hashes along; each compares the other's with its own and names the first frame that
//   differs. A difference is repaired by a resync: both consoles stop between frames, the host
//   sends both DSes' state (and the link's) over the session's connection, both go on from it.
//
// This is not the packet netplay of Netplay.h (melonDS's LAN interface): that one carries the
// DS's wireless frames between consoles that each run one DS. Both are never on at once.
//
// MELONDS_DUALNET=host[:port] | join:<address>[:port]   the session (port default 7070, TCP and UDP)
// MELONDS_DUALNET_DELAY=<frames>    input delay the host asks for (default 1, 1..8)
// MELONDS_DUALNET_WAIT=<s>          how long the host waits for the other console, the joiner tries
//                                   to reach the host (default 120)
// MELONDS_DUALNET_DROP=<frame>:<ms>[,<frame>:<ms>...]  tests: from that frame of this console's
//                                   DS on, every packet in and out is dropped for ms (a Wi-Fi hiccup)
// MELONDS_DUALNET_MENU=1           the session was started from the in-game menu (DualStart.h)
// MELONDS_DUALNET_OTHERGAME=<file>  the game this console runs for the other player when it is
//                                   another one than its own (the pair of a two-version game)
// MELONDS_DUALNET_SAVEFILE=<file>   tests: that save for this player's DS (sent, and never written)
// MELONDS_DUALNET_LOCALPORT=<port>, MELONDS_DUALNET_PEERPORT=<port>  tests: the frames' ports when both
//                                   ends are on one console (the TCP port stays the session's)
// (MELONDS_DUALNET_SCRIPT, this console's player from a recording: DualDs.h)

#ifndef MELONDS_NANO_DUALNET_H
#define MELONDS_NANO_DUALNET_H

#include <atomic>
#include <string>
#include <vector>

#include "types.h"

namespace MelonNano
{
namespace DualNet
{

// One player's input for one frame, as a DS takes it (DualDs.cpp ApplyInput)
struct Input
{
    melonDS::u16 Keys = 0xFFF;     // SetKeyMask's: a bit clear is a key held
    melonDS::u8 TouchX = 0, TouchY = 0;
    bool Touching = false;
    bool Lid = false;
    melonDS::u8 Mic = 0;           // how loud the player's microphone was over the frame (0: silence)
    bool operator==(const Input& o) const
    {
        return Keys == o.Keys && TouchX == o.TouchX && TouchY == o.TouchY && Touching == o.Touching && Lid == o.Lid &&
               Mic == o.Mic;
    }
};

bool Wanted();
// A session started from the in-game menu (MELONDS_DUALNET_MENU=1, DualStart.h): the waits are
// short, a start that fails lets the game run alone, the other console going quiet is a choice
// for the player (wait or leave) rather than the session's end
bool FromMenu();
// no session after all (the start failed): Wanted() is false from here on
void GiveUp();
// main, between two runs in this process (DualStart.h): no session, the switches read again
// from the environment by the next run
void StartOver();

// What this console brings to the session
struct Offer
{
    melonDS::u64 RomPrint = 0;      // the game its player plays
    melonDS::u32 RomLen = 0;
    melonDS::u32 GameCode = 0;
    // the game it runs for the other player (the same unless the two play two games of a pair:
    // each DS runs its own player's game, found on this console's card, never sent)
    melonDS::u64 PeerRomPrint = 0;
    melonDS::u32 PeerRomLen = 0;
    melonDS::u64 BiosPrint = 0;
    bool Dsi = false;
    std::string Name;                    // the console's name (Netplay::ConsoleName)
    std::vector<melonDS::u8> Firmware;   // its player's DS firmware image
    std::vector<melonDS::u8> Save;       // and save (empty: none)
    // the host's choices (a joiner's are not looked at)
    bool Fast = true;
    int Rtc[6] = {2000, 1, 1, 0, 0, 0};
};

// What both consoles start from
struct Agreed
{
    int Local = 0;      // the logical DS of this console's player: 0 the host's, 1 the joiner's
    int Delay = 1;
    bool Fast = true;
    int Rtc[6] = {};
    std::vector<melonDS::u8> Firmware[2];   // by logical DS
    std::vector<melonDS::u8> Save[2];
    std::string PeerName;
};

// The session's start (blocks: the host waits for the other console, the joiner reaches the
// host). False: no session, the log says why (Refusal()).
bool Connect(const Offer& mine, Agreed& out);
// why the last Connect gave no session, in the menu's words ("" none)
std::string Refusal();
// Both consoles have made their DSes: returns once the other one has too (false: it is gone)
bool Go();
// The session ends: the other console is told, the thread stops, the counts are printed
void Close();
bool Active();
// the input delay agreed on, in frames
int Delay();
// the other console is gone: it said goodbye or closed the session's connection (or, outside
// a menu session, nothing came from it for 15 s)
bool Lost();
// the other console said goodbye (it left; Lost() without it: the link was lost)
bool PeerLeft();
// microseconds since anything came from the other console (0 before the frames start)
long long PeerSilentUs();
// the player chose to wait on: the silence counts from now
void KeepWaiting();
const std::string& PeerName();

// This console's player's input for its frame (sent at once with what is still unacknowledged)
void PutLocal(int frame, const Input& in);
// The other player's input for its frame: waits until it has come. False when the session
// ended, the other console is gone, stop was set or giveUp() says so meanwhile (the caller
// stops or looks again).
bool GetRemote(int frame, Input& out, const std::atomic<bool>& stop, long long* waitedUs, bool (*giveUp)() = nullptr);
// the frames of the other player's input that have come (all up to it)
int RemoteTop();
// a DS's waiting is over (stop set): wakes GetRemote
void WakeAll();

// The state hash of logical DS ds after its frame (DualDs.cpp), compared with the other
// console's for the same frame
void PutHash(int ds, int frame, melonDS::u64 hash);
// frames found to differ since the session or the last resync
int Desyncs();

// ---- the session standing still ----
// Both consoles stop between frames together: a console that stops (its menu, a resync) says
// after which of its frames (Stop, 0: it runs); the other answers with its own (at least the
// first one's), and each runs its DS up to the later of the two. Frames of the two consoles'
// DSes are numbered alike (they start together and keep step), so neither waits inside a
// frame for an input that is not coming.
// While this console stands it tells the other how far its DS needs the other DS to run (two
// frames past clock, this console's DS's emulated time); the other console's need comes to
// presample, called on the network thread, which sends this player's inputs that far ahead.
// quiet is called there too, once a spell, when nothing came from the other console for a second
void SetNeedClock(const std::atomic<melonDS::u64>* clock, void (*presample)(melonDS::u64), void (*quiet)());
// follow: the stop only answers the other console's (the other then does not wait for it)
void SetStop(int frame, bool follow = false);
int LocalStop();
int PeerStop();
bool PeerStopFollows();
// the other console has seen this console's stop (its answer came)
bool StopAnswered();
// this console's menu is open (the other console says so to its player)
void SetMenuOpen(bool open);
bool PeerMenuOpen();

// ---- resync ----
// this console's DSes are no longer the same as the other console's (a desync found, or a
// frame run without the other's input to show the player a notice): the host sends both DSes
void SetWantResync(bool want);
bool PeerWantsResync();
bool WantsResync();
// the session's count of resyncs: packets of an older one are not looked at
melonDS::u32 Epoch();
// host: both DSes' state for the other console (blocks while it goes)
bool SendSnapshot(melonDS::u32 epoch, const std::vector<melonDS::u8>& blob);
// joiner: a state the host sent, once it is all here
bool TakeSnapshot(melonDS::u32& epoch, std::vector<melonDS::u8>& blob);
// joiner: a state is on its way (the host started sending)
bool SnapshotComing();
// After a resync both consoles start the inputs over from the DSes' frames as loaded: this
// console's player's DS at localFrame, the other's at remoteFrame; the first Delay() frames
// of each take nothing held, as at the session's start
void Rebase(melonDS::u32 epoch, int localFrame, int remoteFrame);

// ---- the side link ----
// A second TCP connection between the two consoles (the session's port + 1, the host listens),
// for what is too large to ride with the inputs (DualCapture.h: finished display captures).
// Blocks until it is there (fd) or timeoutMs passed (-1); the caller owns the descriptor.
int SideLink(int timeoutMs);

// For the per-second log line: packets, round trip, inputs late, desyncs
std::string StatLine();

}
}

#endif
