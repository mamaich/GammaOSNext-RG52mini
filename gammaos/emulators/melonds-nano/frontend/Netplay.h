// melonds-nano: local wireless play with another console on the same network.
//
// The DS's local wireless (download play aside: multi-card play, trades, battles) goes through
// melonDS's multiplayer interface, and its LAN mode carries it between consoles: one hosts, the
// others find it by the announcements it broadcasts and join. This is the frontend's handle on
// that, for the in-game menu's Netplay page (in the way of a GammaOS Pico's: Host a Session,
// Join a Session, Leave the Session; nothing typed).
//
// Everything runs on the emulation thread, as the menu does. Frame() is called once a frame,
// played or in the menu: it keeps the session's sockets served and follows who is there.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace MelonNano::Netplay {

enum class State
{
    Idle,
    Hosting,    // the session is open, nobody else in it yet
    Playing,    // in a session with at least one other console
};

struct Found
{
    std::string Name;       // the host console's name
    unsigned Address = 0;   // where it is (IPv4, host byte order, as melonDS lists it)
    int Players = 0, MaxPlayers = 0;
};

// What happened since the last call, read once: 0 nothing, 1 a console joined, 2 the other
// console left, 3 the link to the host was lost, 4 the other console could not be reached
// (JoinOwn), 5 this console is in the other's session (JoinOwn).
int TakeNote();

// This console's name in a session: its model and the end of its serial number.
std::string ConsoleName();

// Automatic local wireless, on by default (persist.gammaos.melonds_nano.net_auto=0: off): called
// once a game is in, with its four letter code. Consoles on one network then play from the
// game's own menus; a session opened here by hand takes over while it lasts.
void AutoStart(uint32_t game);

bool Host();
// (false: the search could not start, the network port is taken or there is no network)
bool Find(bool on);
std::vector<Found> FoundList();
bool Join(const Found& host);
// Joining a console that hosts on a network of its own (NetLink.h): onto that network, the
// search started again there, the session it hears joined. Carried on from Frame(), so it goes
// on with the menu closed (it takes up to a minute); TakeNote() says how it ended.
void JoinOwn(const std::string& network);
bool Joining();
void CancelJoin();
void Leave();
// main, between two runs in this process (DualStart.h): no session, no game, no interface, the
// waits and switches as a new process has them (the console's network is NetLink's, see there)
void StartOver();

State GetState();
// this console opened the session (Host)
bool IsHost();
// A session is open (hosting counts): no state is loaded and no fast forward runs then.
bool Active();
std::vector<std::string> Others();

void Frame();

// The session's cost, for the log (once a second while a session is open): the platform's
// wireless functions tell what each exchange with the other console took. kind: 0 the host's
// wait for the replies, 1 a joined console's wait for the host, 2 a frame sent.
void NoteExchange(int kind, long long waitedUs, bool got);
// (a frame the frame loop ran unshown to make up for a late one, its own catch-up: it is a
// frame of the game the count above does not see, so the same log line names it)
void NoteCatchUp();

// Whether a hosting console sends its time to the others as it goes (Wifi.cpp USTimer), so
// they run beside it and not after it: yes, in a session. sys.gammaos.melonds_nano.mp_hosttime=0
// turns it off (tests; looked at once a second, so one race can be run with and without it
// under the same Wi-Fi: 53.6 against 55.5 frames a second through a router, 56.6 against 58.1
// on the console's own network).
bool HostTimeWanted();

// A joined console's sleep before a frame, in a session: it ends at untilUs (CLOCK_MONOTONIC us)
// or as soon as a frame its host sent at a later emulated time than emuUs (this console's) has
// come in, whichever is first. Returns whether the host ended it. The frame loop plans a frame's
// start from its own vblanks; a joined console started that way was often still asleep when its
// host came to its command, and the host waited for it (LAN.cpp HostAhead). Started beside its
// host, it answers as soon as the network allows. sys.gammaos.melonds_nano.mp_hoststep=0 turns it
// off (looked at once a second, like mp_hosttime). Used only when the console is a joined one.
bool SleepBesideHost(int64_t untilUs, uint64_t emuUs);

// The full wait for the other console's frame, in ms, given to the platform's wireless functions
// when a session's interface is made (Platform.cpp, which drops it while nobody answers).
void SetExchangeWait(int ms);

// The Netplay page's "From the Game's Menu" row: automatic local wireless on or off, kept in
// persist.gammaos.melonds_nano.net_auto.
bool AutoEnabled();
void SetAutoEnabled(bool on);

// The Netplay page's "Accuracy in a Session" row: whether a session (Active()) runs with the
// Fast accuracy setting whatever the game's own setting is (true, the default), or with the
// game's setting; kept in persist.gammaos.melonds_nano.net_fast (0: the game's setting). Both
// ends of a session play together either way; the setting is the speed of this console.
bool FastInSession();
void SetFastInSession(bool on);

} // namespace MelonNano::Netplay
