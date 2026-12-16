// GammaOS azahar-nano: a network of the console's own for Netplay, when there is no router.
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

namespace azahar_nano::netlink {

enum class State {
    Idle,
    Starting,   // the console's own network is coming up
    Hosting,    // ... and is up
    Joining,    // joining another console's network
    Joined,
    Failed,     // the last start or join did not work (read once, then Idle)
};

// This console's network name.
std::string ownName();
// Whether a network name is a console's.
bool isConsoleNetwork(const std::string& name);
// The console a network belongs to: its name without the Wi-Fi Direct part ("GammaOS-" and the
// end of the serial number), as ownName gives it.
std::string consoleOf(const std::string& name);

void startHosting();
// This console's network beside its router for a guest with no network of its own ("a door",
// OverlayNet.cpp netAirStep): a Wi-Fi Direct group on the router's channel, else a hotspot when the
// console keeps its router with it up; never at the cost of the router (Failed then).
void startDoor();
// The name of this console's network while it is up ("" when none).
std::string ownUpName();
void join(const std::string& name);
// The same as an ordinary Wi-Fi network (a group's owner is an access point to it too): the
// console leaves its router for it, as one radio is not a group's client beside its router on
// every console. Used for a console's network told by its session (its door) rather than heard in
// a scan, and by a console on a router that joins a guest's network. restore puts the router back.
void joinPlain(const std::string& name);
// Back to how the console was: its own network stopped, or the other console's forgotten.
// Returns at once; restoreNow waits for it (the emulator is about to exit).
void restore();
void restoreNow();

// At the emulator's start: a console's network left saved by a session that ended with the
// emulator killed is forgotten, so the console is not drawn to it again.
void forgetStale();

// The same, done before it returns: what "azahar-nano --net-restore" runs when init finds the
// emulator stopped with the console's Wi-Fi still away from where the player left it.
void restoreAfterKill();

// Looking for consoles' networks (a Wi-Fi scan every second or two while on), also while this
// console's own network is up. A console in another's network finds out when that network is
// gone (its owner left it, checked every few seconds): state then says Failed.
void scan(bool on);
std::vector<std::string> found();
// (scans finished since looking began)
int scansDone();
// The frequency a console's network was heard on (MHz, 0 when not heard), the router's (0 on
// none, as onRouter last learnt it), and the one channel of every console's own network away from
// a router (2437 MHz: the Wi-Fi service otherwise picks a 5 GHz channel of its own on each console,
// and two consoles that each had a group up hardly heard each other).
int foundMhz(const std::string& name);
int routerMhz();
int airChannelMhz();

State state();

// Whether this console is on a Wi-Fi network of its own choosing (a router, not a console's
// network): asked of the Wi-Fi service on the link thread, at most every few seconds; the
// answer is the last one known (true until the first answer, so nothing acts on a guess).
// sys.gammaos.azahar_nano.net_air_test=1 makes it false (tests on consoles kept on a router).
bool onRouter();

} // namespace azahar_nano::netlink
