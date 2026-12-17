/*
    Copyright 2026 GammaOS

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.
*/

// A two-player session by inputs (DualDs.h, DualNet.h) started from the in-game menu's Netplay
// page, nothing typed and no extra step.
//
// The page works as before (Netplay.h): one console hosts, the others find it and join, and the
// DSes' local wireless runs between them (each console runs its own DS). Alongside, each console
// that joins hands the host a card over TCP (port 7070): its build, the game it plays (code and
// print), its BIOS, whether it can run two DSes. Each side looks whether it has the other's game
// on its own card (the same game, or the other game of a pair, found by code and print in the
// folders the home lists ROMs from; a game file never crosses the network). When exactly two
// consoles are in the session and everything matches, the session is a two-player session by
// inputs: when the host goes back to its game, both programs start again in it (the game starts
// from its beginning on both, each player's own save and settings carried over). Anything else
// (a third console, a console that cannot run two DSes, a DSi title, another version of the
// game, other BIOS files, a missing game) stays the local wireless session it is, with a short
// note on the page when two consoles are in it.
//
// "From the Game's Menu" (the automatic local wireless, Netplay.h AutoStart) is not turned into
// a two-player session: the players are in their game's own wireless menus then, and a session
// by inputs has to start both DSes together from the start of the game, which would throw them
// out of where they are. It stays the automatic local wireless it is; the page is the way into
// the smoother two-player play.
//
// The start itself: the run ends as for "Restart game to apply" (the autosave written) and
// main starts the next one in this same process, with no new program image: everything the
// run made is let go at its end (the DSes, their code caches and threads, the panels, the GPU
// device, the audio stream), each part of the program puts back what it kept between runs
// (StartOver in main), and the session's switches go into the environment
// (DualNet.h MELONDS_DUALNET...) for the next run to read as a launch reads them. The
// session's end (Leave, the other console gone) starts the next run the same way without
// them: the game goes on alone as a launch would start it. (No program is executed for it:
// the domain the home starts games in may not run its own executable again.)
//
// Everything here runs on the emulation thread except the card exchange, which has a thread of
// its own (mn-dualstart: it reads files to find a game, and waits on sockets).

#ifndef MELONDS_NANO_DUALSTART_H
#define MELONDS_NANO_DUALSTART_H

#include <stdint.h>

#include <string>

namespace MelonNano
{
namespace DualStart
{

// What this console plays: main, once the game is in
struct Game
{
    std::string Path;           // its file (for a pair, the other game is looked for next to it first)
    uint32_t Code = 0;          // the four letter code, as in the header
    uint64_t Print = 0;         // Print() of the ROM image
    uint32_t Len = 0;
    uint64_t BiosPrint = 0;
    bool Dsi = false;           // a title that runs on a DSi (no two-player session)
};
void SetGame(const Game& g);

// ---- games whose captures are too heavy for a session by inputs ----
// A game that draws its 3D over its last display capture, or reads its captures back, in most
// frames costs every console of a session a software 3D scene for each of the two DSes every
// frame (DualCapture.h): more than four cores give at 60 frames a second. What this console sees
// of its game is remembered per game (code and print, in the private root): in single play the
// frames whose capture takes its own last capture with the 3D (NoteFrame, from the registers),
// in a session the frames whose capture needed its scene drawn (NoteSession). A game that did
// so in at least half of ten minutes of single play, or of a minute of sessions, plays over
// local wireless: either console's card says so, and the page tells why.
void NoteFrame(bool heavy);
void NoteSession(uint64_t frames, uint64_t heavy);
bool HeavyCaptures();
// the counts written (at the end of a run, of a session, before the program starts again)
void SaveNotes();

// A game's print (DualNet.h Offer): its length, its header and 4 KB of every MB
uint64_t Print(const uint8_t* rom, uint32_t len);
// the same for a file, read in those pieces; false when it cannot be read
bool PrintFile(const std::string& path, uint32_t len, uint64_t& print);
// a game with that code and print in this console's ROM folders ("" none)
std::string FindGame(uint32_t code, uint64_t print, uint32_t len);

// Whether this console can run a two-player session: two DSes need four cores and the memory
// (persist.gammaos.melonds_nano.net_inputs=0 turns it off: the page's sessions stay local wireless)
bool Capable();

// ---- the page's session (Netplay.cpp tells it here) ----
void Hosting(bool on);
void Joined(unsigned hostAddress);   // IPv4, host byte order (as Netplay::Found has it)
void Ended();

enum class Mode
{
    None,           // no session, or no card yet
    Checking,       // the cards are on their way
    TwoPlayer,      // two consoles, everything matches: the session by inputs is ready
    LocalWireless,  // the session stays as it is (Why() says why when there are two consoles)
};
Mode Current();
std::string Why();

// host: going back to the game starts the two-player session when it is ready (true: the
// program starts again in it; the frame loop ends the run)
bool StartIfReady();
// joiner: the host started it (read once: the frame loop ends the run)
bool TakeStart();

// ---- the next run, in this process (main) ----
bool RelaunchArmed();
// ... into a two-player session (ArmSession)
bool RelaunchIntoSession();
// in the session (the host's address for a joiner, the other player's game when another one)
void ArmSession(bool host, const std::string& hostAddress, const std::string& otherGame);
// alone again after a session, with a notice to show at the start
void ArmAlone(const std::string& notice);
// main, once a run that armed the next one has ended and let everything go: the card
// exchange stopped, the environment changed as armed, and this part as a new process has it
// (nothing armed, no session, no game) for the run that follows
void Relaunch();
// the notice this run was started with (ArmAlone, or the session's start that failed), once
std::string TakeNotice();
// this run is a session started from the menu (the console's own network and the like are
// left as they are across the start)
bool SessionRun();

}
}

#endif
