// melonds-nano: a network of the console's own for Netplay, when there is no router.
//
// Two consoles play local wireless over an IP network they share. At home that is the router's;
// away from one, the host console opens a Wi-Fi network of its own and the other joins it. The
// network's name says which console it is ("GammaOS-" and the end of its serial number) and its
// key follows from the name, so a console looking for sessions finds it in a Wi-Fi scan and
// joins with nothing typed. Leaving puts both consoles back as they were: the host's network
// stops, the other console forgets it and returns to the network it was on.
//
// Everything here asks the system's Wi-Fi service (cmd wifi) and takes seconds: it runs on a
// thread of its own, the menu only asks and reads the state.
#pragma once

#include <string>
#include <vector>

namespace MelonNano::NetLink {

enum class State {
    Idle,
    Starting,   // the console's own network is coming up
    Hosting,    // ... and is up
    Joining,    // joining another console's network
    Joined,
    Failed,     // the last start or join did not work (read once, then Idle)
};

// This console's network name.
std::string OwnName();
// Whether a network name is a console's.
bool IsConsoleNetwork(const std::string& name);
// The console a network belongs to: its name without the Wi-Fi Direct part ("GammaOS-" and the
// end of the serial number), as OwnName gives it.
std::string ConsoleOf(const std::string& name);

// directOnly: a Wi-Fi Direct group or nothing, never the hotspot (a console on its router keeps it).
void StartHosting(bool directOnly = false);
void Join(const std::string& name);
// The same, for a console's network not heard in a scan of this console's but told by that console
// itself (its presence on the router, Netplay.cpp AirStep), joined as an ordinary Wi-Fi network (the
// group's owner is an access point to it too): the console leaves its router for it, as one radio
// cannot be a group's client beside its router (the RG DS's could not, measured). Restore puts the
// router back.
void JoinAt(const std::string& name, int mhz);
// The name this console's own Wi-Fi Direct group has when it is up.
std::string OwnDirectName();
// This console's own network put away and the other console's joined, one after the other
// (two consoles that both brought up a network: the one that gives way, see Netplay.cpp AirStep).
void Switch(const std::string& name);
// Back to how the console was: its own network stopped, or the other console's forgotten.
// Returns at once; restoreNow waits for it (the emulator is about to exit).
void Restore();
void RestoreNow();

// At the emulator's start: a console's network left saved by a session that ended with the
// emulator killed is forgotten, so the console is not drawn to it again.
void ForgetStale();

// The same, done before it returns: what "melonds-nano --net-restore" runs when init finds the
// emulator stopped with the console's Wi-Fi still away from where the player left it.
void RestoreAfterKill();

// main, between two runs in this process (DualStart.h): once the jobs under way are done, what
// this process knew of the console's network forgotten, as a new process starts. A network a
// two-player session was started on stays up and is the next runs' to put away (ForgetStale,
// from the marks the network keeps), exactly as when the program was a new one. The link
// thread stays and takes the next run's jobs.
void StartOver();

// Looking for consoles' networks (a Wi-Fi scan every few seconds while on), also while this
// console's own network is up. A console in another's network finds out when that network is
// gone (its owner left it): GetState then says Failed.
void Scan(bool on);
std::vector<std::string> Found();
// (scans finished since looking began)
int ScansDone();
// The frequency a console's network was heard on (MHz, 0 when not heard), the router's (0 when on
// none, as OnRouter last learnt it), and the channel of a console's own network when it is on no
// router (hostDirect).
int FoundMhz(const std::string& name);
int RouterMhz();
int AirChannelMhz();

State GetState();

// Whether this console is on a Wi-Fi network of its own choosing (a router, not a console's
// network): asked of the Wi-Fi service on the link thread, at most every few seconds; the
// last answer known (true until the first, so nothing acts on a guess).
// sys.gammaos.melonds_nano.net_air_test=1 makes it false (tests on consoles kept on a router).
bool OnRouter();

} // namespace MelonNano::NetLink
