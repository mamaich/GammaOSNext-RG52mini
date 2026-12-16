// melonds-nano: local wireless play with another console on the same network (Netplay.h).

#include "Netplay.h"
#include "NetLink.h"
#include "DualStart.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/system_properties.h>
#include <time.h>

#include <android/log.h>

#include <iterator>
#include <map>
#include <string>

#include "LAN.h"
#include "MPInterface.h"

namespace MelonNano::Netplay {

namespace {

using melonDS::LAN;
using melonDS::MPInterface;

State sState = State::Idle;
bool sFinding = false;
bool sHost = false;
int sNote = 0;
int sOthersSeen = 0;
// (joined: the host's entry comes with the player list, a moment after the link is made)
bool sHostSeen = false;
int64_t sJoinMs = 0;

// (the session's cost over the last second, see NoteExchange)
struct Cost
{
    int Calls[3] = {}, Got[3] = {};
    long long WaitUs[3] = {}, WorstUs[3] = {};
    int Frames = 0;
    int CatchUps = 0;
    // (SleepBesideHost: sleeps its host ended, and how much sooner than planned in all)
    int HostSteps = 0;
    long long HostStepUs = 0;
    int64_t SinceMs = 0;
} sCost;

int64_t NowMs()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

LAN* Lan()
{
    return MPInterface::GetType() == melonDS::MPInterface_LAN ? static_cast<LAN*>(&MPInterface::Get()) : nullptr;
}

// The LAN interface, made when first asked for; back to the dummy when nothing uses it.
// How long a console waits for the other's frame before the game is told nothing came, in
// ms. melonDS's 25 suits a wired network; between two consoles on Wi-Fi a round trip is 5 ms
// on average and now and then 20 to 60 (at 25 a lobby missed a tenth of its replies, at
// 100 none): 40.
// sys.gammaos.melonds_nano.mp_timeout sets another value (tests).
int ReplyWaitMs()
{
    char v[PROP_VALUE_MAX] = {};
    __system_property_get("sys.gammaos.melonds_nano.mp_timeout", v);
    const int ms = atoi(v);
    return ms >= 5 && ms <= 500 ? ms : 40;
}

// Automatic local wireless (LAN.cpp "Automatic"): consoles on one network play from the game's
// own menus, nothing on the Netplay page. Armed when a game starts (AutoStart) and kept armed
// between sessions opened by hand; it opens nothing before the game powers its wireless chip.
// persist.gammaos.melonds_nano.net_auto=0 turns it off (looked at once a second).
uint32_t sAutoGame = 0;
bool sAutoOn = true;
int sAutoSeen = 0;
int64_t sAutoCheckMs = 0;

bool AutoWanted()
{
    char v[PROP_VALUE_MAX] = {};
    __system_property_get("persist.gammaos.melonds_nano.net_auto", v);
    return v[0] != '0';
}

bool AutoLinked()
{
    LAN* lan = Lan();
    return lan && lan->IsAuto() && lan->AutoLinked() > 0;
}

void ArmAuto()
{
    if (!sAutoGame || !sAutoOn)
        return;
    MPInterface::Set(melonDS::MPInterface_LAN);
    MPInterface::Get().SetRecvTimeout(ReplyWaitMs());
    SetExchangeWait(ReplyWaitMs());
    Lan()->StartAuto(ConsoleName().c_str(), sAutoGame);
    // (the sweep of the network for consoles whose Wi-Fi drops broadcasts, LAN.cpp AutoSweepStep:
    // on unless persist.gammaos.melonds_nano.net_sweep is 0)
    {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("persist.gammaos.melonds_nano.net_sweep", v);
        Lan()->SetAutoSweep(v[0] != '0');
    }
    sAutoSeen = 0;
    __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay: automatic local wireless armed");
}

LAN* NeedLan()
{
    // (a session opened by hand: the automatic interface makes room for it, see DropLan)
    if (Lan() && Lan()->IsAuto())
        MPInterface::Set(melonDS::MPInterface_Dummy);
    if (!Lan())
    {
        MPInterface::Set(melonDS::MPInterface_LAN);
        MPInterface::Get().SetRecvTimeout(ReplyWaitMs());
        SetExchangeWait(ReplyWaitMs());
        __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay: reply wait %d ms", ReplyWaitMs());
    }
    return Lan();
}

void DropLan()
{
    if (Lan() && !Lan()->IsAuto() && sState == State::Idle && !sFinding)
    {
        MPInterface::Set(melonDS::MPInterface_Dummy);
        // (the session by hand is over: the automatic one is armed again)
        ArmAuto();
    }
}

// Whether the session's host is in the player list (for a console that joined): the list holds
// the other joined consoles too, which stay listed when the host itself is gone
bool HostListed()
{
    LAN* lan = Lan();
    if (!lan || sState == State::Idle)
        return false;
    for (const LAN::Player& p : lan->GetPlayerList())
        if (!p.IsLocalPlayer && p.Status == LAN::Player_Host)
            return true;
    return false;
}

int CountOthers(std::vector<std::string>* names = nullptr)
{
    LAN* lan = Lan();
    if (!lan || sState == State::Idle)
        return 0;
    int n = 0;
    for (const LAN::Player& p : lan->GetPlayerList())
    {
        if (p.IsLocalPlayer || (p.Status != LAN::Player_Client && p.Status != LAN::Player_Host))
            continue;
        if (names)
            names->push_back(p.Name);
        n++;
    }
    return n;
}

} // namespace

std::string ConsoleName()
{
    char model[PROP_VALUE_MAX] = {}, serial[PROP_VALUE_MAX] = {};
    __system_property_get("ro.product.vendor.model", model);
    if (!model[0])
        __system_property_get("ro.product.model", model);
    __system_property_get("ro.serialno", serial);
    std::string name = model[0] ? model : "GammaOS";
    if (name.size() > 15)
        name.resize(15);
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    const size_t n = strlen(serial);
    if (n >= 4)
        name += std::string(" ") + (serial + n - 4);
    return name;
}

// (JoinOwn: on the way, the search started afresh on the other console's network, since when)
bool sAutoJoin = false, sAutoFresh = false;
int64_t sAutoSinceMs = 0;

void JoinOwn(const std::string& network)
{
    if (sState != State::Idle)
        return;
    NetLink::Join(network);
    sAutoJoin = true;
    sAutoFresh = false;
}

bool Joining()
{
    return sAutoJoin;
}

void CancelJoin()
{
    if (!sAutoJoin)
        return;
    sAutoJoin = sAutoFresh = false;
    Find(false);
    NetLink::Restore();
}

// (a step of JoinOwn, from Frame)
static void AutoJoinStep()
{
    if (!sAutoJoin)
        return;
    const NetLink::State link = NetLink::GetState();
    if (link == NetLink::State::Failed)
    {
        sAutoJoin = sAutoFresh = false;
        sNote = 4;
        NetLink::Restore();
    }
    else if (link == NetLink::State::Joined && !sAutoFresh)
    {
        // (on the other console's network now: the search starts again there)
        sAutoFresh = true;
        sAutoSinceMs = NowMs();
        Find(false);
        Find(true);
    }
    else if (link == NetLink::State::Joined && sAutoFresh && sState == State::Idle)
    {
        const std::vector<Found> found = FoundList();
        if (!found.empty())
        {
            sAutoJoin = sAutoFresh = false;
            if (Join(found[0]))
                sNote = 5;
            else
            {
                sNote = 4;
                NetLink::Restore();
            }
        }
        else if (NowMs() - sAutoSinceMs > 20000)
        {
            // (on its network and no session heard there for 20 s: given up, the console
            // goes back to its own network)
            sAutoJoin = sAutoFresh = false;
            Find(false);
            sNote = 4;
            NetLink::Restore();
        }
    }
}

int TakeNote()
{
    const int n = sNote;
    sNote = 0;
    return n;
}

bool Host()
{
    if (sState != State::Idle)
        return false;
    Find(false);
    LAN* lan = NeedLan();
    // (up to sixteen consoles, as many as DS local play takes; a game made for fewer turns the
    // rest away itself)
    if (!lan || !lan->StartHost(ConsoleName().c_str(), 16))
    {
        fprintf(stderr, "netplay: the session could not be opened\n");
        DropLan();
        return false;
    }
    // (a game already in its wireless menu announced itself before there was a session)
    lan->Begin(0);
    sHost = true;
    sState = State::Hosting;
    sOthersSeen = 0;
    fprintf(stderr, "netplay: hosting as \"%s\"\n", ConsoleName().c_str());
    // (the joiners' cards: two consoles that match play a two-player session by inputs, DualStart.h)
    DualStart::Hosting(true);
    return true;
}

bool Find(bool on)
{
    if (sState != State::Idle)
        return false;
    if (on == sFinding)
        return true;
    if (on)
    {
        LAN* lan = NeedLan();
        if (!lan || !lan->StartDiscovery())
        {
            fprintf(stderr, "netplay: the search could not start\n");
            DropLan();
            return false;
        }
        sFinding = true;
    }
    else
    {
        if (LAN* lan = Lan())
            lan->EndDiscovery();
        sFinding = false;
        DropLan();
    }
    return true;
}

std::vector<Found> FoundList()
{
    std::vector<Found> out;
    LAN* lan = Lan();
    if (!lan || !sFinding)
        return out;
    for (const auto& [addr, d] : lan->GetDiscoveryList())
    {
        if (d.NumPlayers >= d.MaxPlayers)
            continue;
        Found f;
        char name[65] = {};
        memcpy(name, d.SessionName, 64);
        f.Name = name;
        // (melonDS announces "<player>'s game": the row shows the console's name alone)
        static const char kTail[] = "'s game";
        const size_t tail = sizeof(kTail) - 1;
        if (f.Name.size() > tail && f.Name.compare(f.Name.size() - tail, tail, kTail) == 0)
            f.Name.resize(f.Name.size() - tail);
        f.Address = addr;
        f.Players = d.NumPlayers;
        f.MaxPlayers = d.MaxPlayers;
        out.push_back(std::move(f));
    }
    return out;
}

bool Join(const Found& host)
{
    if (sState != State::Idle)
        return false;
    LAN* lan = NeedLan();
    if (!lan)
        return false;
    if (sFinding)
    {
        lan->EndDiscovery();
        sFinding = false;
    }
    in_addr a;
    a.s_addr = htonl(host.Address);
    char text[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a, text, sizeof(text));
    const bool ok = lan->StartClient(ConsoleName().c_str(), text);
    fprintf(stderr, "netplay: join of \"%s\" at %s: %s\n", host.Name.c_str(), text, ok ? "in" : "not reached");
    if (!ok)
    {
        DropLan();
        return false;
    }
    lan->Begin(0);
    sHost = false;
    sState = State::Playing;
    sOthersSeen = 0;
    sHostSeen = false;
    sJoinMs = NowMs();
    DualStart::Joined(host.Address);
    return true;
}

void Leave()
{
    if (LAN* lan = Lan())
    {
        if (sState != State::Idle)
        {
            lan->End(0);
            lan->EndSession();
        }
    }
    if (sState != State::Idle)
        fprintf(stderr, "netplay: session ended\n");
    DualStart::Ended();
    sState = State::Idle;
    sHost = false;
    sOthersSeen = 0;
    DropLan();
}

State GetState()
{
    return sState;
}

bool IsHost()
{
    return sHost;
}

bool Active()
{
    return sState != State::Idle || AutoLinked();
}

void AutoStart(uint32_t game)
{
    sAutoGame = game;
    sAutoOn = AutoWanted();
    if (sState == State::Idle && !sFinding && !Lan())
        ArmAuto();
}

std::vector<std::string> Others()
{
    std::vector<std::string> names;
    CountOthers(&names);
    return names;
}

void NoteExchange(int kind, long long waitedUs, bool got)
{
    if (kind < 0 || kind > 2 || (sState == State::Idle && !AutoLinked()))
        return;
    sCost.Calls[kind]++;
    sCost.Got[kind] += got ? 1 : 0;
    sCost.WaitUs[kind] += waitedUs;
    if (waitedUs > sCost.WorstUs[kind])
        sCost.WorstUs[kind] = waitedUs;
}

bool sHostTime = true;
bool sHostStep = true;

bool HostTimeWanted()
{
    return sHostTime && (sState != State::Idle || AutoLinked());
}

bool SleepBesideHost(int64_t untilUs, uint64_t emuUs)
{
    auto nowUs = []() -> int64_t
    {
        timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
    };
    auto sleepTo = [&]()
    {
        timespec ts;
        ts.tv_sec = untilUs / 1000000;
        ts.tv_nsec = (untilUs % 1000000) * 1000;
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
    };
    LAN* lan = Lan();
    const int fd = lan ? lan->WaitSocket() : -1;
    if (!sHostStep || !lan || fd < 0 || !(sState != State::Idle || AutoLinked()))
    {
        sleepTo();
        return false;
    }
    for (;;)
    {
        if (lan->HostAhead(emuUs))
        {
            const int64_t early = untilUs - nowUs();
            if (early > 0)
            {
                sCost.HostSteps++;
                sCost.HostStepUs += early;
            }
            return true;
        }
        const int64_t left = untilUs - nowUs();
        if (left <= 50)
            return false;
        // (a frame on the socket wakes this at once; ENet's own traffic does too, and is taken in
        // by the next HostAhead)
        pollfd p {fd, POLLIN, 0};
        timespec ts {(time_t)(left / 1000000), (long)((left % 1000000) * 1000)};
        ppoll(&p, 1, &ts, nullptr);
    }
}

void NoteCatchUp()
{
    if (sState != State::Idle || AutoLinked())
        sCost.CatchUps++;
}

// (AirStep's own: when it last looked, since when the game's wireless is on alone / off, since when
// it looks for a console's network, the network joined and since when it is in it, the consoles'
// networks it keeps away from for a while, and what it did about it)
struct Air
{
    int64_t At = 0, Alone = 0, Off = 0, LookFrom = 0, JoinedAt = 0, InAt = 0;
    // (on a router: since when its game hosts while linked there, and when a guest's door that did
    // not come up may be tried again)
    int64_t HostLinked = 0, DoorAgainAt = 0;
    bool Own = false, Scanning = false, Joined = false, Door = false, Told = false, Said = false;
    std::string HeardDoor;
    int64_t SlowSince = 0;
    std::string JoinedName;
    std::map<std::string, int64_t> Shunned;
} sAir;

// Local wireless from the game's own menus where there is no router between the consoles: a
// console whose game has its wireless on and has linked with nobody for 3 s looks for a console's
// network (a Wi-Fi Direct group, NetLink.cpp) and joins one: a network on a router's channel first,
// then the highest name. A console whose game hosts and hears none in two scans and kAirLookMs (and a
// little more, from its name, so two consoles started together do not give up together) brings up
// its own, and goes on looking while it is alone in it: two consoles that both brought one up
// (games that power their wireless at the same moment, as two players entering Pokemon's Union Room
// do) agree without a word, the lower one by the same order puts its network away and joins the
// other's, so they always end in one network. A network joined whose owner left is left too and the
// console looks again; one where nobody links within kAirNoLinkMs (a console playing a game that
// does not talk with this one) is left and kept away from for kAirShunMs. Both go back to their own
// Wi-Fi kAirOffMs after the game's wireless is off (Pokemon's Union Room has it off for 20 to 25 s
// while it saves on the way in).
// A console on its router does the same after kAirRouterAloneMs alone (the others on its router are
// linked long before), and only by Wi-Fi Direct on its router's channel, which keeps it on its
// router: so a guest with no network of its own meets it, in the home console's network.
// Consoles on one router link there at once and are never alone, so a guest would not meet them that
// way: a console on its router whose game hosts its group while linked with others there for
// kAirDoorMs brings up its Wi-Fi Direct group too, on its router's channel ("a door"), and says so
// in its presence (LAN SetAutoDoor). A guest joins it as above and links with that console, the host
// of the game's group, which every console of a DS group talks with. Two doors (games that host in
// turns): the lower one by name is put away.
// The router's way can also be too slow: a home with two access points (a mesh) puts consoles on
// different ones, and the way between them took about 100 ms where a frame allows a few. A console
// linked over the router to the door's owner by a link slower than kAirSlowRttMs for kAirSlowForMs
// joins the door as an ordinary Wi-Fi network (one radio cannot be a group's client beside its
// router), so its link to the host is one hop (LAN keeps a console's group address over its router
// one); it has its router back kAirOffMs after the game's wireless is off. Consoles with a quick way
// keep their router. Every half second, from the frame.
constexpr int64_t kAirAloneMs = 3000, kAirRouterAloneMs = 8000, kAirLookMs = 4000, kAirNoLinkMs = 12000, kAirShunMs = 60000,
                  kAirOffMs = 30000, kAirDoorMs = 5000, kAirSlowForMs = 2000;
// (a link slower than this both ways cannot carry a frame's exchanges: a DS host waits for every
// joined console's reply within the frame. ENet's round trip measured 8 to 10 ms on one hop and on
// a router's own access point, 19 to 24 ms between a router's 2.4 and 5 GHz sides (a three console
// race 47 fps) and 90 to 120 ms across two access points of a mesh (8 fps).)
constexpr int kAirSlowRttMs = 14;

int64_t AirLookJitterMs()
{
    // (0 to 2 s, the same every time for a console)
    uint32_t h = 2166136261u;
    for (const char c : NetLink::OwnName())
        h = (h ^ (uint8_t)c) * 16777619u;
    return h % 2000;
}

void AirStep()
{
    Air& a = sAir;
    const int64_t t = NowMs();
    if (t - a.At < 500)
        return;
    a.At = t;
    // (a session opened from the Netplay page, or its search, has the network now: it is that
    // page's to put back, and the game's wireless reads as off meanwhile)
    if (sState != State::Idle || sFinding)
    {
        a.Off = a.Alone = 0;
        if (a.Scanning)
        {
            NetLink::Scan(false);
            a.Scanning = false;
        }
        return;
    }
    LAN* lan = Lan();
    const bool auto_ = sAutoOn && lan && lan->IsAuto();
    const bool radio = auto_ && lan->AutoRadioOn();
    const bool hosting = auto_ && lan->AutoBeaconing();
    const bool linked = auto_ && lan->AutoLinked() > 0;
    const NetLink::State link = NetLink::GetState();
    if (radio && !linked)
    {
        if (!a.Alone)
            a.Alone = t;
    }
    else
        a.Alone = 0;
    a.Off = radio ? 0 : (a.Off ? a.Off : t);
    for (auto it = a.Shunned.begin(); it != a.Shunned.end();)
        it = t - it->second > kAirShunMs ? a.Shunned.erase(it) : std::next(it);

    // (this console's own network did not come up: it looks again, and may bring it up again)
    if (a.Own && !a.Joined && link == NetLink::State::Failed)
    {
        a.Own = false;
        a.LookFrom = 0;
        if (a.Door)
            a.DoorAgainAt = t + kAirShunMs;
        a.Door = false;
    }
    // (a join that did not work, or a network whose owner left it: put back, and looked for again)
    if (a.Joined && link == NetLink::State::Failed)
    {
        // (a group a linked console told of and that could not be reached is not tried again for
        // a while: the router way stays)
        if (a.Told)
            a.Shunned[a.JoinedName] = t;
        a.Told = false;
        NetLink::Restore();
        a.Joined = false;
        a.JoinedAt = a.InAt = 0;
        a.LookFrom = 0;
        __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay: no router, %s left (not reached or gone)", a.JoinedName.c_str());
    }
    if (a.Joined && link == NetLink::State::Joined && !a.InAt)
        a.InAt = t;
    // (in a console's network and nobody linked: that console's game does not talk with this one)
    if (a.Joined && a.InAt && a.Alone && t - a.InAt > kAirNoLinkMs && t - a.Alone > kAirNoLinkMs)
    {
        NetLink::Restore();
        a.Shunned[a.JoinedName] = t;
        a.Joined = false;
        a.JoinedAt = a.InAt = 0;
        a.LookFrom = 0;
        __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay: no router, nobody linked in %s, left for a minute", a.JoinedName.c_str());
    }

    const bool router = NetLink::OnRouter();
    // (its own group on its router's channel said in its presence, for the consoles linked over the
    // router, see above)
    if (lan && lan->IsAuto())
    {
        const bool up = router && a.Own && link == NetLink::State::Hosting && NetLink::RouterMhz() > 0;
        lan->SetAutoDoor(up ? NetLink::OwnDirectName().c_str() : "", up ? (melonDS::u16)NetLink::RouterMhz() : 0);
        if (up != a.Said)
        {
            a.Said = up;
            __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay: on a router, this console's network %s in its presence (%d MHz)",
                                up ? "said" : "no longer said", NetLink::RouterMhz());
        }
    }
    // (a group a console linked over the router says it has, on this console's router channel: joined
    // when the way over the router to that console is slow; this console's own put away when that one
    // ranks higher by name)
    std::string door;
    melonDS::u16 doorMhz = 0;
    int doorRtt = -1;
    const bool told = router && linked && lan && lan->AutoDoorHeard(door, doorMhz, doorRtt);
    // (any channel: the console leaves its router for it, see NetLink::JoinAt)
    const bool doorHeard = told && !a.Shunned.count(door) && NetLink::ConsoleOf(door) != NetLink::OwnName();
    if (told && door != a.HeardDoor)
    {
        a.HeardDoor = door;
        __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay: on a router, a linked console has %s up (%d MHz, this console's router %d MHz)",
                            door.c_str(), doorMhz, NetLink::RouterMhz());
    }
    if (doorHeard && doorRtt > kAirSlowRttMs)
        a.SlowSince = a.SlowSince ? a.SlowSince : t;
    else
        a.SlowSince = 0;
    if (doorHeard && !a.Own && !a.Joined && link == NetLink::State::Idle && a.SlowSince && t - a.SlowSince > kAirSlowForMs)
    {
        NetLink::JoinAt(door, doorMhz);
        a.Joined = a.Told = true;
        a.JoinedName = door;
        a.JoinedAt = t;
        a.InAt = 0;
        a.SlowSince = 0;
        __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay: on a router, the way to %s's console takes %d ms: this console joins %s for the direct way",
                            door.c_str(), doorRtt, door.c_str());
    }
    else if (doorHeard && a.Own && a.Door && link == NetLink::State::Hosting && NetLink::ConsoleOf(door) > NetLink::OwnName())
    {
        // (two consoles brought one up, as both their games host in turns: the lower one puts its
        // own away, guests and slow consoles meet at the other)
        NetLink::Restore();
        a.Own = a.Door = false;
        a.DoorAgainAt = t + kAirShunMs;
        __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay: on a router, %s is up too, this console's network put away", door.c_str());
    }
    // (on a router, hosting and linked there: the door for a guest and the direct way, see above)
    else if (router && hosting && linked && !a.Own && !a.Joined && link == NetLink::State::Idle && t >= a.DoorAgainAt)
    {
        if (!a.HostLinked)
            a.HostLinked = t;
        else if (t - a.HostLinked > kAirDoorMs)
        {
            NetLink::StartHosting(true);
            a.Own = a.Door = true;
            __android_log_print(ANDROID_LOG_INFO, "melonds-nano",
                                "netplay: on a router, linked there and its game hosts: this console's network brought up for a guest with no router");
        }
    }
    if (!hosting || !linked)
        a.HostLinked = 0;
    const bool want = a.Alone && t - a.Alone > (router ? kAirRouterAloneMs : kAirAloneMs) && !a.Joined &&
                      (link == NetLink::State::Idle || link == NetLink::State::Hosting);
    if (want)
    {
        const char* where = router ? "on a router" : "no router";
        if (!a.Scanning)
        {
            NetLink::Scan(true);
            a.Scanning = true;
            if (!a.LookFrom)
                a.LookFrom = t;
            __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay: %s, looking for a console's network for this game", where);
        }
        // Which network the consoles settle on: one on a router's channel first (its owner keeps its
        // router there, and a console on a router cannot join one on another channel: its one radio
        // would leave the router), then the highest name. A console on a router joins only a network
        // on its own router's channel.
        const int routerMhz = router ? NetLink::RouterMhz() : 0;
        auto rank = [](int mhz) { return (mhz && mhz != NetLink::AirChannelMhz()) ? 1 : 0; };
        const int ownRank = (router && routerMhz != NetLink::AirChannelMhz()) ? 1 : 0;
        std::string best;
        int bestRank = -1;
        bool unjoinable = false;
        for (const std::string& n : NetLink::Found())
        {
            if (a.Shunned.count(n) || NetLink::ConsoleOf(n) == NetLink::OwnName())
                continue;
            const int mhz = NetLink::FoundMhz(n);
            if (router && mhz != routerMhz)
            {
                unjoinable = true;
                continue;
            }
            const int r = rank(mhz);
            if (r > bestRank || (r == bestRank && NetLink::ConsoleOf(n) > NetLink::ConsoleOf(best)))
            {
                best = n;
                bestRank = r;
            }
        }
        if (!best.empty() && !a.Own)
        {
            NetLink::Scan(false);
            a.Scanning = false;
            NetLink::Join(best);
            a.Joined = true;
            a.JoinedName = best;
            a.JoinedAt = t;
            a.InAt = 0;
            __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay: %s, joining %s for this game", where, best.c_str());
        }
        else if (!best.empty() && link == NetLink::State::Hosting &&
                 (bestRank > ownRank || (bestRank == ownRank && NetLink::ConsoleOf(best) > NetLink::OwnName())))
        {
            // (both brought one up: the lower one gives way)
            NetLink::Scan(false);
            a.Scanning = false;
            NetLink::Switch(best);
            a.Own = false;
            a.Joined = true;
            a.JoinedName = best;
            a.JoinedAt = t;
            a.InAt = 0;
            __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay: %s, %s is up too, this console's network put away and %s joined",
                                where, best.c_str(), best.c_str());
        }
        else if (best.empty() && !a.Own && (hosting || unjoinable) && link == NetLink::State::Idle &&
                 t - a.LookFrom > kAirLookMs + AirLookJitterMs() && NetLink::ScansDone() >= 2)
        {
            // (it goes on looking while alone in it, see above. A console on a router whose game only
            // looks brings one up too when it hears a console's network it cannot join: that console
            // then gives way to it.)
            NetLink::StartHosting(router);
            a.Own = true;
            __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay: %s, no console's network to join heard, this console's network brought up for its game", where);
        }
    }
    else
    {
        if (a.Scanning)
        {
            NetLink::Scan(false);
            a.Scanning = false;
        }
        if (!a.Alone)
            a.LookFrom = 0;
    }
    // (the rest when the game's wireless has been off for kAirOffMs: games turn it off and on to form
    // their group again)
    if ((a.Own || a.Joined) && a.Off && t - a.Off > kAirOffMs)
    {
        NetLink::Restore();
        a.Own = a.Joined = a.Door = a.Told = false;
        a.JoinedAt = a.InAt = 0;
        a.LookFrom = 0;
    }
}

void Frame()
{
    AutoJoinStep();
    AirStep();
    // (the automatic switch, looked at once a second)
    if (sAutoGame)
    {
        const int64_t t = NowMs();
        if (t - sAutoCheckMs >= 1000)
        {
            sAutoCheckMs = t;
            const bool on = AutoWanted();
            if (on != sAutoOn)
            {
                sAutoOn = on;
                if (!on && Lan() && Lan()->IsAuto())
                    MPInterface::Set(melonDS::MPInterface_Dummy);
                else if (on && sState == State::Idle && !sFinding && !Lan())
                    ArmAuto();
            }
        }
    }
    LAN* lan = Lan();
    if (!lan)
        return;
    lan->Process();
    if (lan->IsAuto())
    {
        // (automatic: what the cards say is the consoles linked that play the same game)
        const int linked = lan->AutoLinked();
        if (linked > sAutoSeen)
            sNote = 1;
        else if (linked < sAutoSeen)
            sNote = 2;
        sAutoSeen = linked;
    }
    if (sState != State::Idle || AutoLinked())
    {
        sCost.Frames++;
        const int64_t now = NowMs();
        if (!sCost.SinceMs)
            sCost.SinceMs = now;
        if (now - sCost.SinceMs >= 1000)
        {
            __android_log_print(ANDROID_LOG_INFO, "melonds-nano",
                                "netplay cost: %d frames in %lld ms; replies waited %d (got %d) %.1f ms worst %.1f; "
                                "host waited %d (got %d) %.1f ms worst %.1f; sent %d; made up %d; host time %d; "
                                "beside host %d (%d frames, %.1f ms sooner)",
                                sCost.Frames, (long long)(now - sCost.SinceMs), sCost.Calls[0], sCost.Got[0],
                                sCost.WaitUs[0] / 1000.0, sCost.WorstUs[0] / 1000.0, sCost.Calls[1], sCost.Got[1],
                                sCost.WaitUs[1] / 1000.0, sCost.WorstUs[1] / 1000.0, sCost.Calls[2], sCost.CatchUps, sHostTime ? 1 : 0,
                                sHostStep ? 1 : 0, sCost.HostSteps, sCost.HostStepUs / 1000.0);
            if (lan->IsAuto())
            {
                // (what the links did meanwhile, LAN::LinkStats)
                char links[768];
                lan->LinkStats(links, sizeof(links));
                __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "netplay links: %s", links);
            }
            sCost = Cost();
            sCost.SinceMs = now;
            char v[PROP_VALUE_MAX] = {};
            __system_property_get("sys.gammaos.melonds_nano.mp_hosttime", v);
            sHostTime = v[0] != '0';
            v[0] = 0;
            __system_property_get("sys.gammaos.melonds_nano.mp_hoststep", v);
            sHostStep = v[0] != '0';
        }
    }
    if (sState == State::Idle)
        return;
    const int others = CountOthers();
    if (sHost)
    {
        if (others > sOthersSeen)
            sNote = 1;
        else if (others < sOthersSeen)
            sNote = 2;
        sOthersSeen = others;
        sState = others > 0 ? State::Playing : State::Hosting;
        return;
    }
    // joined: the host is there once the player list has come; gone after that, or never
    // listed within a few seconds, the link is lost and there is nothing left to be in. (The
    // host itself, not any other console: with three and more the other joined consoles stay
    // listed when the host has gone, and the session was never left.)
    if (HostListed())
        sHostSeen = true;
    else if (sHostSeen || NowMs() - sJoinMs > 5000)
    {
        Leave();
        sNote = 3;
    }
    sOthersSeen = others;
}

// (read once, then kept here: only this row changes it)
static int sFastInSession = -1;

bool FastInSession()
{
    if (sFastInSession < 0)
    {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("persist.gammaos.melonds_nano.net_fast", v);
        sFastInSession = v[0] != '0' ? 1 : 0;
    }
    return sFastInSession != 0;
}

void SetFastInSession(bool on)
{
    sFastInSession = on ? 1 : 0;
    __system_property_set("persist.gammaos.melonds_nano.net_fast", on ? "1" : "0");
}

bool AutoEnabled()
{
    return AutoWanted();
}

void StartOver()
{
    // (no game, nothing armed: the automatic interface is not armed again by the way out)
    sAutoGame = 0;
    Leave();
    if (Lan())
        MPInterface::Set(melonDS::MPInterface_Dummy);
    LAN::StartOver();
    SetExchangeWait(0);
    sState = State::Idle;
    sFinding = sHost = sHostSeen = false;
    sNote = sOthersSeen = 0;
    sJoinMs = 0;
    sCost = Cost();
    sAutoOn = true;
    sAutoSeen = 0;
    sAutoCheckMs = 0;
    sAutoJoin = sAutoFresh = false;
    sAutoSinceMs = 0;
    sHostTime = sHostStep = true;
    sAir = Air();
    sFastInSession = -1;
}

void SetAutoEnabled(bool on)
{
    __system_property_set("persist.gammaos.melonds_nano.net_auto", on ? "1" : "0");
    // (taken up at the next look, within a second)
    sAutoCheckMs = 0;
}

} // namespace MelonNano::Netplay
