// GammaOS azahar-nano: the in-game menu's Netplay page.
//
// Local wireless play with another console on the same network, in the way of a GammaOS Pico's
// Netplay page: "Host a Session" on one console, "Join a Session" on the other, and the host
// appears by its console's name with the game it plays. Nothing is typed. The core opens,
// announces, finds and joins (azn_net_*); this page asks and shows what came of it.
//
// A search runs only while the menu is open, and a session nobody joined ends when the menu
// closes: a start never comes over a game being played.

#include "Overlay.h"

#include <chrono>
#include "OverlayInternal.h"

#include <algorithm>

#include "AzaharNanoApi.h"
#include "MenuLang.h"
#include "NetLink.h"

#include <log/log.h>

#undef LOG_TAG
#define LOG_TAG "azahar-nano"

namespace azahar_nano {

using namespace ovl;
using MenuLang::F;
using MenuLang::T;

bool Overlay::netAvailable() const {
    return mA.netHost && mA.netFind && mA.netFound && mA.netJoin && mA.netLeave && mA.netStatus &&
           mA.consoleName;
}

void Overlay::buildNetPage() {
    Page& pg = mPages[kPageNet];
    pg = Page();
    pg.title = "Netplay";
    if (!netAvailable()) return;
    const std::string me = mA.consoleName();

    if (mNet.state == AZN_NET_PLAYING) {
        Row leave;
        leave.label = "Leave the Session";
        leave.hint = T("Ends local wireless play; each game goes on alone");
        leave.activate = [this] {
            mA.netLeave();
            netlink::restore();
            mNetNote = "You left the session";
            mNetPollIn = 0.0f;
        };
        pg.rows.push_back(leave);
        Row with;
        with.kind = ROW_INFO;
        with.label = "Playing With";
        for (const std::string& o : mNet.others) with.text += (with.text.empty() ? "" : ", ") + o;
        pg.rows.push_back(with);
    } else if (mNetAutoJoin) {
        // (another console's own network being joined, then its session: it goes on with the
        // menu closed, see netAutoStep)
        Row r;
        r.kind = ROW_INFO;
        r.label = "Joining...";
        pg.rows.push_back(r);
        Row cancel;
        cancel.label = "Cancel";
        cancel.hint = T("Stops joining; this console goes back to its Wi-Fi network");
        cancel.activate = [this] {
            mNetAutoJoin = mNetAutoFresh = false;
            mA.netFind(false);
            netlink::restore();
            mNetNote.clear();
            mNetPollIn = 0.0f;
        };
        pg.rows.push_back(cancel);
    } else if (mNet.state == AZN_NET_JOINING || mNetLinkBusy) {
        Row r;
        r.kind = ROW_INFO;
        r.label = mNetLinkWanted ? "Starting this console's network..."
                  : mNetAutoJoin || mNetFinding ? "Joining..." : "Starting...";
        pg.rows.push_back(r);
    } else {
        const bool hosting = mNet.state == AZN_NET_HOSTING;
        Row host;
        host.label = hosting ? "Stop Hosting" : "Host a Session";
        host.hint = hosting ? T("Closes the session nobody has joined yet")
                            : T("Opens a session for a console on the same Wi-Fi network: on the other "
                                "console, Join a Session in this menu");
        host.activate = [this, hosting, me] {
            if (hosting) {
                mA.netLeave();
                netlink::restore();
                mNetNote.clear();
            } else {
                if (mNetFinding) {
                    mA.netFind(false);
                    netlink::scan(false);
                    mNetFinding = false;
                }
                if (!mA.netHost(me, mGameName)) mNetNote = "The session could not start.";
            }
            mNetPollIn = 0.0f;
        };
        pg.rows.push_back(host);
        if (!hosting && !mNetFinding) {
            Row own;
            own.label = "Host Without a Router";
            own.hint = T("Opens a Wi-Fi network of this console's own for the session, for where there "
                         "is no shared Wi-Fi: the other console finds it under Join a Session");
            own.activate = [this] {
                netlink::startHosting();
                mNetLinkWanted = true;
                mNetLinkBusy = true;
                mNetNote.clear();
                mNetPollIn = 0.0f;
            };
            pg.rows.push_back(own);
        }
        if (!hosting) {
            if (!mNetFinding) {
                Row join;
                join.label = "Join a Session";
                join.hint = T("Looks for consoles hosting a session on the same Wi-Fi network");
                join.activate = [this] {
                    mA.netFind(true);
                    netlink::scan(true);
                    mNetFinding = true;
                    mNetNote.clear();
                    mNetPollIn = 0.0f;
                };
                pg.rows.push_back(join);
            } else if (mNetFound.empty() && mNetLinks.empty()) {
                Row looking;
                looking.kind = ROW_INFO;
                looking.label = "Join";
                looking.text = T("Looking...");
                pg.rows.push_back(looking);
            } else {
                for (int i = 0; i < (int)mNetFound.size(); i++) {
                    Row j;
                    j.label = mNetFound[i].name;
                    j.raw = true;
                    j.text = mNetFound[i].game;
                    j.hint = T("Join this console's session");
                    j.activate = [this, i, me] {
                        if (!mA.netJoin(i, me)) mNetNote = "The other console could not be reached.";
                        mNetPollIn = 0.0f;
                    };
                    pg.rows.push_back(j);
                }
                // (consoles hosting without a router: their own networks, seen in the Wi-Fi scan)
                for (const std::string& link : mNetLinks) {
                    Row j;
                    // (a Wi-Fi Direct group is shown by the console's name alone)
                    j.label = link.compare(0, 10, "DIRECT-Gm-") == 0 ? link.substr(10) : link;
                    j.raw = true;
                    j.text = T("No router");
                    j.rawText = true;
                    j.hint = T("Join this console's own Wi-Fi network, then its session; this console "
                               "comes back to its Wi-Fi network when the session ends");
                    j.activate = [this, link] {
                        netlink::join(link);
                        mNetAutoJoin = true;
                        mNetAutoFresh = false;
                        mNetLinkBusy = true;
                        mNetNote.clear();
                        mNetPollIn = 0.0f;
                    };
                    pg.rows.push_back(j);
                }
            }
        }
        if (hosting) {
            Row wait;
            wait.kind = ROW_INFO;
            wait.label = "Waiting for a friend...";
            pg.rows.push_back(wait);
        }
    }
    if (!mNetNote.empty()) {
        Row note;
        note.kind = ROW_INFO;
        note.label = mNetNote;
        note.dim = true;
        pg.rows.push_back(note);
    }
    if (mA.netAutoGet && mA.netAutoSet) {
        // Local wireless from the game's own menus (azn_net_auto, netAirStep): on by default.
        Row a;
        a.label = "From the Game's Menu";
        a.kind = ROW_CHOICE;
        a.choices = {{"Off", "0"}, {"On", "1"}};
        a.sel = mA.netAutoGet() ? 1 : 0;
        a.hint = T("Hosting or joining in the game's own multiplayer menu opens or joins a session by itself, "
                   "also where there is no router");
        a.change = [this](int i) { mA.netAutoSet(i == 1); };
        pg.rows.push_back(a);
    }
    Row name;
    name.kind = ROW_INFO;
    name.label = "This Console";
    name.text = me;
    name.dim = true;
    pg.rows.push_back(name);
}

// Every menu frame: the session's state four times a second, the page built again when anything
// on it changed. A console joining or leaving is said on whatever page is open.
void Overlay::netFrame(float dt) {
    if (!netAvailable()) return;
    mNetPollIn -= dt;
    if (mNetPollIn > 0.0f) return;
    mNetPollIn = 0.25f;
    const NetStatus before = mNet;
    const std::vector<NetFound> foundBefore = mNetFound;
    const std::string noteBefore = mNetNote;
    mNet = mA.netStatus();
    const std::vector<std::string> linksBefore = mNetLinks;
    const bool busyBefore = mNetLinkBusy;
    if (mNetFinding) {
        mNetFound = mA.netFound();
        mNetLinks = netlink::found();
    } else {
        mNetFound.clear();
        mNetLinks.clear();
    }
    // the console's own network, or the other console's: what was asked for goes on when it is up
    const netlink::State link = netlink::state();
    mNetLinkBusy = link == netlink::State::Starting || link == netlink::State::Joining;
    const bool autoBefore = mNetAutoJoin;
    if (mNetAutoJoin) {
        if (netAutoStep() == 2) mNetNote = "The other console could not be reached.";
        if (mNetAutoFresh) mNetFound.clear();
    } else if (link == netlink::State::Failed) {
        mNetNote = "This console's network could not start.";
        mNetLinkWanted = false;
        netlink::restore();
    } else if (mNetLinkWanted && link == netlink::State::Hosting) {
        mNetLinkWanted = false;
        if (!mA.netHost(mA.consoleName(), mGameName)) mNetNote = "The session could not start.";
    }
    // (a session over, by either console: the network made for it goes with it)
    if ((before.state == AZN_NET_PLAYING || before.state == AZN_NET_HOSTING) &&
        mNet.state == AZN_NET_IDLE && !mNetLinkWanted && !mNetAutoJoin) {
        netlink::restore();
    }
    if (mNet.state == AZN_NET_PLAYING || mNet.state == AZN_NET_HOSTING) {
        if (mNetFinding) netlink::scan(false);
        mNetFinding = false;
    }
    switch (mNet.note) {
    case AZN_NET_NOTE_JOINED:
        mNetNote = F("%s joined", mNet.noteName.c_str());
        toast(mNetNote);
        break;
    case AZN_NET_NOTE_LEFT:
        mNetNote = F("%s left", mNet.noteName.c_str());
        toast(mNetNote);
        break;
    case AZN_NET_NOTE_UNREACHABLE:
        mNetNote = "The other console could not be reached.";
        break;
    case AZN_NET_NOTE_LOST:
        mNetNote = "The link to the session was lost.";
        toast(mNetNote);
        break;
    case AZN_NET_NOTE_FAILED:
        mNetNote = "The session could not start.";
        break;
    case AZN_NET_NOTE_FULL:
        mNetNote = "The session is full.";
        break;
    default:
        break;
    }
    bool changed = before.state != mNet.state || before.others != mNet.others ||
                   noteBefore != mNetNote || foundBefore.size() != mNetFound.size() ||
                   linksBefore != mNetLinks || busyBefore != mNetLinkBusy || autoBefore != mNetAutoJoin;
    for (size_t i = 0; !changed && i < mNetFound.size(); i++) {
        changed = foundBefore[i].name != mNetFound[i].name || foundBefore[i].game != mNetFound[i].game;
    }
    if (!changed) return;
    buildNetPage();
    View& v = mViews[kPageNet];
    v.focus = std::clamp(v.focus, 0, std::max(0, (int)mPages[kPageNet].rows.size() - 1));
    keepInView(kPageNet);
    // (the top page's row says where the session stands)
    for (Row& t : mPages[kPageTop].rows) {
        if (t.page == kPageNet) {
            t.text = mNet.state == AZN_NET_PLAYING ? T("Playing")
                     : mNet.state == AZN_NET_HOSTING ? T("Hosting") : std::string();
        }
    }
}

// A step of joining a console that hosts on a network of its own: onto that network (up to a
// minute), the search started again there, the session it hears joined. Called from the menu's
// frames and, with the menu closed, from the game's (main.cpp), so the menu need not stay open.
// 0 nothing to say, 1 the session is being joined, 2 the other console could not be reached
// (this console is then back on its own network).
int Overlay::netAutoStep() {
    if (!netAvailable() || !mNetAutoJoin) return 0;
    const auto nowMs = [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };
    const netlink::State link = netlink::state();
    if (link == netlink::State::Failed) {
        mNetAutoJoin = mNetAutoFresh = false;
        netlink::restore();
        return 2;
    }
    if (link != netlink::State::Joined) return 0;
    if (!mNetAutoFresh) {
        // (on the other console's network now: what was heard on the old one is no use, its
        // session is at another address here)
        mNetAutoFresh = true;
        mNetAutoSinceMs = nowMs();
        mA.netFind(false);
        mA.netFind(true);
        return 0;
    }
    if (mA.netStatus().state != AZN_NET_IDLE) return 0;
    if (!mA.netFound().empty()) {
        mNetAutoJoin = mNetAutoFresh = false;
        if (mA.netJoin(0, mA.consoleName())) return 1;
        netlink::restore();
        return 2;
    }
    if (nowMs() - mNetAutoSinceMs > 20000) {
        // (on its network and no session heard there for 20 s: given up)
        mNetAutoJoin = mNetAutoFresh = false;
        mA.netFind(false);
        netlink::restore();
        return 2;
    }
    return 0;
}

// Local wireless from the game's own menus where the consoles do not share a router, or where the
// router's way between them is too slow. Every half second while the menu is closed (main.cpp).
//
// The session lives on the console whose game hosts: the others must hear its announcement over
// one network. So:
// - A console on its router whose game hosts brings up its own network beside the router, on the
//   router's channel ("a door": a Wi-Fi Direct group, else a hotspot when the console keeps its
//   router with it up), and tells it with its session (azn_net_door). The consoles of the house
//   keep linking over the router; a guest with no network finds the door in its Wi-Fi scan.
// - A console with no router whose game looks for others and has nobody for kAirAloneMs looks for
//   a console's network and joins one: a door first (a Wi-Fi Direct group on a router's channel),
//   then the highest console name. One whose game hosts brings up its own after kAirAloneMs alone
//   (2437 MHz) and never joins or gives way to another's: the session lives on the console whose
//   game hosts, and it must own the network it is in. Measured: with two hosts converged into one
//   group, the host that was a client there was reached by the other client through the group's
//   owner at 250 to 530 ms with up to two thirds lost, and its race could not be joined.
// - A console on its router whose game looks and hears no session for kAirRouterAloneMs joins a
//   console's network it hears as an ordinary Wi-Fi network: a guest who hosts with no router of
//   its own, or a host of the house that this console's router does not reach (a mesh that let no
//   packet through between two of its access points, measured): it leaves its router for the
//   session. 3 s, as a 3DS game gives a search about 10 s before it asks to search again.
// - The way over a router can be too slow, or broken: in a home with two access points (a mesh)
//   consoles on different ones went 60 to 170 ms apart, and two consoles on the 2.4 and 5 GHz
//   sides of one access point did not reach each other at all. A console whose game looks, that
//   hears a host with a door over the router and whose round trip to it stays above the core's
//   slow line (or gets no answer) for kAirSlowForMs joins that door as an ordinary Wi-Fi network
//   before its game joins the host (the core holds the host out of the game's list meanwhile), so
//   its way to the host is one hop. It has its router back when the play is over.
// - A network joined whose owner left, or where no session of this game is heard in
//   kAirNoSessionMs, is left (the latter kept away from for kAirShunMs) and the console looks
//   again. Everything goes back kAirOffMs after the game's wireless is off.
namespace {
constexpr long long kAirAloneMs = 3000, kAirRouterAloneMs = 3000, kAirNoSessionMs = 12000,
                    kAirShunMs = 60000, kAirOffMs = 30000, kAirDoorMs = 1000, kAirSlowForMs = 1000,
                    kAirLookPauseMs = 12000;

long long airNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

int Overlay::netAirStep() {
    if (!netAvailable() || !mA.netIntent || !mA.netState) return 0;
    NetAir& a = mAir;
    const long long t = airNowMs();
    if (t - a.at < 450) return 0;
    a.at = t;
    // (a session or search of the Netplay page has the network now: it is that page's to put back)
    if (mNetFinding || mNetLinkWanted || mNetAutoJoin) {
        a.alone = a.off = 0;
        if (a.scanning) {
            netlink::scan(false);
            a.scanning = false;
        }
        return 0;
    }
    int age = 0;
    const int what = mA.netIntent(&age);
    const int state = mA.netState();
    NetPath path;
    const bool havePath = mA.netPath && mA.netPath(&path);
    const netlink::State link = netlink::state();   // (read once: a Failed is said once)
    const bool hosting = what == AZN_NET_INTENT_HOST && (state == AZN_NET_HOSTING || state == AZN_NET_PLAYING);
    const bool looking = what == AZN_NET_INTENT_SCAN && age < 3000;
    // (a game that gave up a search for a moment: Ridge Racer 3D looks for 10 s, then asks "Search
    // again?". Its player is still after a race: the look goes on through that question.)
    const bool lookingStill = what == AZN_NET_INTENT_SCAN && age < kAirLookPauseMs;
    const bool linked = state == AZN_NET_PLAYING;
    const bool radio = hosting || lookingStill || linked;
    const bool alone = radio && !linked && !(lookingStill && path.heard > 0);
    a.alone = alone ? (a.alone ? a.alone : t) : 0;
    a.off = radio ? 0 : (a.off ? a.off : t);
    for (auto it = a.shunned.begin(); it != a.shunned.end();) {
        it = t - it->second > kAirShunMs ? a.shunned.erase(it) : std::next(it);
    }
    auto endHold = [&] {
        if (a.held && mA.netHold) mA.netHold(0);
        a.held = false;
    };

    // (this console's own network did not come up: it may look and try again)
    if (a.own && !a.joined && link == netlink::State::Failed) {
        if (a.door) a.doorAgainAt = t + kAirShunMs;
        a.own = a.door = false;
        a.lookFrom = 0;
        ALOGI("netplay: this console's network did not come up");
    }
    // (a join that did not work, or a network whose owner left it: put back, looked for again)
    if (a.joined && link == netlink::State::Failed) {
        // (one never reached, perhaps a stale scan entry, or a door told of: not tried again for a
        // while. One whose owner left may come back at once and is not kept away.)
        if (a.told || !a.inAt) a.shunned[a.joinedName] = t;
        netlink::restore();
        ALOGI("netplay: %s left (not reached or gone)", a.joinedName.c_str());
        a.joined = a.told = false;
        a.inAt = a.lookFrom = 0;
        endHold();
    }
    if (a.joined && link == netlink::State::Joined && !a.inAt) {
        a.inAt = t;
        endHold();
    }
    // (in a console's network and no session of this game heard there: not this game's)
    if (a.joined && a.inAt && lookingStill && path.heard == 0 && !linked && t - a.inAt > kAirNoSessionMs) {
        netlink::restore();
        a.shunned[a.joinedName] = t;
        ALOGI("netplay: no session of this game in %s, left for a minute", a.joinedName.c_str());
        a.joined = a.told = false;
        a.inAt = a.lookFrom = 0;
    }

    const bool router = netlink::onRouter();
    // The door: told with the session while it is up and the game hosts.
    if (mA.netDoor) {
        const bool up = a.door && link == netlink::State::Hosting && hosting && router;
        const std::string name = up ? netlink::ownUpName() : std::string();
        if (name != a.doorSaid) {
            mA.netDoor(name, up ? netlink::routerMhz() : 0);
            a.doorSaid = name;
        }
    }
    if (router && hosting && !a.own && !a.joined && link == netlink::State::Idle && t >= a.doorAgainAt) {
        if (!a.hostSince) {
            a.hostSince = t;
        } else if (t - a.hostSince > kAirDoorMs) {
            netlink::startDoor();
            a.own = a.door = true;
            ALOGI("netplay: on a router and the game hosts: a network beside the router for a guest (%d MHz)",
                netlink::routerMhz());
            return 1;
        }
    }
    if (!hosting) a.hostSince = 0;

    // The way to the host this console's game looks at, over the router.
    if (havePath && looking && !path.inSession && t - a.saidAt > 5000) {
        const std::string way = path.address + " " + std::to_string(path.rttMs) + " " + path.door;
        if (way != a.lastWay) {
            a.lastWay = way;
            a.saidAt = t;
            ALOGI("netplay: the way to the host at %s: %d ms (slow above %d)%s%s", path.address.c_str(), path.rttMs,
                path.slowMs, path.door.empty() ? "" : ", its door ", path.door.c_str());
        }
    }
    const bool doorUsable = havePath && !path.door.empty() && !a.shunned.count(path.door) &&
                            netlink::consoleOf(path.door) != netlink::ownName();
    const bool bad = router && looking && !path.inSession && !path.oneHop && doorUsable &&
                     (path.rttMs > path.slowMs ||
                      (path.rttMs < 0 && path.askedMs > 2500 && path.unansweredMs > 2500));
    if (bad) {
        if (!a.slowSince) {
            a.slowSince = t;
            // (the host out of the game's list while this console moves to its door)
            if (mA.netHold) mA.netHold(25000);
            a.held = true;
        }
    } else if (a.slowSince) {
        a.slowSince = 0;
        if (!a.joined) endHold();
    }
    if (bad && !a.own && !a.joined && link == netlink::State::Idle && t - a.slowSince >= kAirSlowForMs) {
        netlink::joinPlain(path.door);
        a.joined = a.told = true;
        a.joinedName = path.door;
        a.inAt = 0;
        a.slowSince = 0;
        ALOGI("netplay: on a router, the way to the host takes %d ms%s: this console joins %s for the direct way",
            path.rttMs, path.rttMs < 0 ? " (no answer)" : "", path.door.c_str());
        return 2;
    }

    // A host with no router: its own network once nobody came for kAirAloneMs.
    if (!router && hosting && alone && t - a.alone > kAirAloneMs && !a.own && !a.joined &&
        link == netlink::State::Idle) {
        netlink::startHosting();
        a.own = true;
        ALOGI("netplay: no router and nobody here, this console's network brought up for its game");
        return 1;
    }
    // Looking for a console's network: with no router, or on one when nothing is heard there.
    const bool wantLook = alone && !hosting && !a.joined && link == netlink::State::Idle &&
                          ((!router && t - a.alone > kAirAloneMs) ||
                           (router && lookingStill && t - a.alone > kAirRouterAloneMs));
    if (wantLook) {
        const char* where = router ? "on a router" : "no router";
        if (!a.scanning) {
            netlink::scan(true);
            a.scanning = true;
            if (!a.lookFrom) a.lookFrom = t;
            ALOGI("netplay: %s, looking for a console's network for this game", where);
        }
        // Which network the consoles settle on: one on a router's channel first (a door: its owner
        // keeps its router there), then the highest console name.
        // (a door is a Wi-Fi Direct group on a router's channel; a hotspot's channel says nothing)
        auto rank = [](const std::string& n, int mhz) {
            return (n.compare(0, 10, "DIRECT-Gm-") == 0 && mhz && mhz != netlink::airChannelMhz()) ? 1 : 0;
        };
        const std::string mine = netlink::ownName();
        std::string best;
        int bestRank = -1;
        for (const std::string& n : netlink::found()) {
            if (a.shunned.count(n) || netlink::consoleOf(n) == mine) continue;
            const int r = rank(n, netlink::foundMhz(n));
            if (r > bestRank || (r == bestRank && netlink::consoleOf(n) > netlink::consoleOf(best))) {
                best = n;
                bestRank = r;
            }
        }
        if (!best.empty()) {
            netlink::scan(false);
            a.scanning = false;
            if (router) netlink::joinPlain(best);
            else netlink::join(best);
            a.joined = true;
            a.told = false;
            a.joinedName = best;
            a.inAt = 0;
            ALOGI("netplay: %s, joining %s for this game", where, best.c_str());
            return 2;
        }
    } else if (a.scanning) {
        netlink::scan(false);
        a.scanning = false;
        if (!a.alone) a.lookFrom = 0;
    }
    // (the rest once the game's wireless has been off for kAirOffMs)
    if ((a.own || a.joined) && a.off && t - a.off > kAirOffMs) {
        netlink::restore();
        if (mA.netDoor && !a.doorSaid.empty()) mA.netDoor("", 0);
        ALOGI("netplay: the game's wireless is off, this console's Wi-Fi back as it was");
        a = NetAir();
        a.at = t;
    }
    return 0;
}

void Overlay::netMenuClosing() {
    if (!netAvailable()) return;
    if (mNetFinding) {
        // (a join of another console's own network goes on with the menu closed, and needs
        // the search)
        if (!mNetAutoJoin) mA.netFind(false);
        netlink::scan(false);
        mNetFinding = false;
        mNetFound.clear();
        mNetLinks.clear();
    }
    if (mNet.state == AZN_NET_HOSTING) {
        mA.netLeave();
        mNet.state = AZN_NET_IDLE;
    }
    // (a network started for a session that is not there goes too)
    if (mNet.state != AZN_NET_PLAYING && !mNetAutoJoin) {
        mNetLinkWanted = false;
        netlink::restore();
    }
    buildNetPage();
}

} // namespace azahar_nano
