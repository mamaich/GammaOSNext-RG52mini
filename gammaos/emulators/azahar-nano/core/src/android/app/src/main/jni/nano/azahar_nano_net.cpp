// Copyright GammaOS
// Licensed under GPLv2 or any later version
//
// Local wireless play between GammaOS consoles on one network, for the nano frontend
// (azahar_nano.h, the azn_net_ entry points).
//
// The emulated 3DS local wireless (NWM_UDS) sends its frames through the room member of
// src/network; one console opens a room and joins it itself, the other joins over the network.
// The room knows no way to be found without an address typed in, so a host says where it is
// with a small UDP broadcast once a second and a console looking for a session listens for
// those: the other console's name and game appear by themselves, as a link partner does on a
// GammaOS Pico.
//
// Every entry point returns at once. Opening and joining wait on the network for up to five
// seconds, so they run on a thread of their own; azn_net_poll reports the state and the notes
// (a console joined, left, the host was lost) the frontend shows.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <android/log.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include "common/common_types.h"
#include "core/core.h"
#include "core/hle/service/cfg/cfg.h"
#include "core/hle/service/nwm/nwm_uds.h"
#include "jni/nano/azahar_nano.h"
#include "network/network.h"
#include "network/room.h"
#include "network/room_member.h"
#include "network/verify_user.h"

#define AZN_NET_TAG "azahar-nano-net"

namespace {

// The room's port is the network library's own; the announcements go out one above it.
constexpr u16 kAnnouncePort = Network::DefaultRoomPort + 1;
constexpr u32 kAnnounceMagic = 0x4E5A4147; // "GAZN"
constexpr u8 kAnnounceVersion = 1;
// A console looking for sessions asks here once a second; hosts answer it directly.
constexpr u16 kQueryPort = Network::DefaultRoomPort + 2;
constexpr u32 kQueryMagic = 0x51414147; // "GAAQ"
// Up to eight consoles in a session (the host and seven more): as many as 3DS games take in
// local play (Mario Kart 7 and Smash, eight); a game with fewer turns the rest away itself.
constexpr u32 kSessionSlots = 8;
// The other consoles' names a status carries (azn_net_status).
constexpr int kNamesShown = 7;

#pragma pack(push, 1)
struct Announcement {
    u32 magic;
    u8 version;
    u8 slots_free;
    u16 room_port;
    u64 title_id;
    char name[32];
    char game[64];
};
#pragma pack(pop)

// After the announcement, when the host's game is hosting: its newest beacon (the wireless
// address it is sent from, the channel and the frame as it goes out). A game that looks for
// networks on another console is shown it, so every host nearby is in that game's own list.
#pragma pack(push, 1)
struct AnnouncedBeacon {
    u8 mac[6];
    u8 channel;
    u8 reserved;
    u16 size;
    u8 frame[1200];
};
#pragma pack(pop)
constexpr std::size_t kBeaconHead = offsetof(AnnouncedBeacon, frame);

// After the beacon, while this console has a network of its own up beside its router for its
// session ("a door", the frontend's NetLink): the network's name and frequency. A console with no
// network finds that network in its Wi-Fi scan; a console whose way to this one over the router is
// slow joins it for the session. (Only after a beacon: an older build reads what follows an
// announcement as a beacon, and stops at the beacon's own size.)
constexpr u32 kDoorMagic = 0x44415A47; // "GZAD"
#pragma pack(push, 1)
struct AnnouncedDoor {
    u32 magic;
    char name[48];
    u16 mhz;
    u16 reserved;
};
#pragma pack(pop)

// A console that looks for this game's sessions, or is in one, asks the host on its query port four
// times a second how the way between them is ("GAAP" with a count), and the host answers at once
// with the count and its door ("GAAR"): the round trip says whether the way can carry the game.
constexpr u32 kPingMagic = 0x50414147;   // "GAAP"
constexpr u32 kAnswerMagic = 0x52414147; // "GAAR"
#pragma pack(push, 1)
struct PathPing {
    u32 magic;
    u32 count;
};
struct PathAnswer {
    u32 magic;
    u32 count;
    char door[48];
    u16 door_mhz;
    u16 members;
};
#pragma pack(pop)

// A round trip over the way to a host above this (ms, the middle of the last ones) means a way that
// does not hold (the frontend's netAirStep then moves the console into the host's door). A 3DS game
// does not wait for the other consoles frame by frame, so a delay alone costs it no frame; what it
// cannot stand is a way that breaks. Measured in a home with a two-node mesh, round trips between
// GammaOS consoles: on one access point and one band 2 to 13 ms; between the 2.4 and 5 GHz sides of
// one access point 18 to 43 ms; across the two access points 60 to 170 ms. The ways of the last two
// kinds dropped every packet for tens of seconds in each of three Ridge Racer 3D tries (a console
// stuck or thrown out of the lobby); one hop in a Wi-Fi Direct group measured 12 to 20 ms.
constexpr int kSlowWayMs = 20;

struct Found {
    Announcement said;
    in_addr from;
    std::chrono::steady_clock::time_point heard;
    Network::MacAddress mac{};      // the host game's beacon, when it hosts
    u8 channel = 0;
    std::vector<u8> beacon;
    std::string door;               // the network it has up beside its router, when it says one
    u16 door_mhz = 0;
};

// The way to a host, by its address: the round trips of the last answers, its door as answered.
struct Way {
    std::chrono::steady_clock::time_point first_asked{};
    std::chrono::steady_clock::time_point last_answer{};
    std::deque<int> rtt_us;
    std::string door;
    u16 door_mhz = 0;
};

// One hop to the host: Android gives every Wi-Fi Direct group 192.168.49.0/24, and a console in
// one with a host is linked to it directly (no router, no access point between them).
bool OneHop(in_addr a) {
    return (ntohl(a.s_addr) & 0xFFFFFF00u) == 0xC0A83100u;
}

struct Note {
    int kind;
    std::string name;
};

std::mutex s_mutex;
bool s_started = false;              // Network::Init done
std::atomic<int> s_state{AZN_NET_IDLE};
std::atomic<bool> s_hosting{false};  // this console opened the room
std::atomic<bool> s_working{false};  // an open or a join is under way
std::string s_name;                  // this console's name in the session
std::deque<Note> s_notes;
std::vector<Found> s_found;

std::atomic<bool> s_announce_on{false};
std::thread s_announce_thread;
std::atomic<bool> s_listen_on{false};
std::thread s_listen_thread;
Announcement s_announcement{};
std::vector<u8> s_beacon;            // this console's game's newest beacon, while it hosts
u8 s_beacon_channel = 0;
std::chrono::steady_clock::time_point s_beacon_at{};
Network::MacAddress s_joined_host{}; // the wireless address of the host whose session this is in
in_addr s_joined_at{};               // ... and its address

std::string s_door;                  // this console's own door, said while it hosts (azn_net_door)
u16 s_door_mhz = 0;
std::vector<std::pair<std::string, Network::MacAddress>> s_members; // the room's, last seen (host)
std::atomic<bool> s_members_changed{false};
std::vector<std::pair<u32, Way>> s_ways;  // (address -> the way to it), under s_mutex
std::atomic<bool> s_path_on{false};
std::thread s_path_thread;
std::chrono::steady_clock::time_point s_hold_until{}; // the frontend moves to a host's door
u64 s_path_title = 0;                // the game whose hosts are asked (azn_net_auto's)

// The slow line (ms): kSlowWayMs, or sys.gammaos.azahar_nano.net_slow_ms for tests.
int SlowMs() {
    static int ms = 0;
    static std::chrono::steady_clock::time_point read{};
    const auto now = std::chrono::steady_clock::now();
    if (ms == 0 || now - read > std::chrono::seconds(5)) {
        read = now;
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.net_slow_ms", v);
        ms = v[0] ? std::max(1, atoi(v)) : kSlowWayMs;
    }
    return ms;
}

// The middle of the round trips heard (ms), -1 with fewer than three.
int MiddleMs(const Way& w) {
    if (w.rtt_us.size() < 3) {
        return -1;
    }
    std::vector<int> v(w.rtt_us.begin(), w.rtt_us.end());
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return (v[v.size() / 2] + 500) / 1000;
}

Way* WayTo(in_addr a) {
    for (auto& [at, way] : s_ways) {
        if (at == a.s_addr) {
            return &way;
        }
    }
    return nullptr;
}
void PushNote(int kind, const std::string& name = {}) {
    std::lock_guard lock{s_mutex};
    if (s_notes.size() < 16) {
        s_notes.push_back({kind, name});
    }
}

// The room takes names of 4 to 20 letters, digits, spaces, '.', '_' and '-'.
std::string FitName(const char* wanted) {
    std::string out;
    for (const char* p = wanted ? wanted : ""; *p && out.size() < 20; p++) {
        const char c = *p;
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == ' ' || c == '.' || c == '_' || c == '-';
        out += ok ? c : '-';
    }
    while (out.size() < 4) {
        out += '-';
    }
    return out;
}

void CopyText(char* to, std::size_t size, const std::string& from) {
    std::snprintf(to, size, "%s", from.c_str());
}

int OtherCount(std::array<std::string, kNamesShown>* names = nullptr) {
    const auto member = Network::GetRoomMember().lock();
    if (!member || !member->IsConnected()) {
        return 0;
    }
    int n = 0;
    const std::string mine = member->GetNickname();
    for (const auto& info : member->GetMemberInformation()) {
        if (info.nickname == mine) {
            continue;
        }
        if (names && n < kNamesShown) {
            (*names)[n] = info.nickname;
        }
        n++;
    }
    return n;
}

void RefreshState() {
    const auto member = Network::GetRoomMember().lock();
    if (s_working.load()) {
        return;
    }
    if (!member || !member->IsConnected()) {
        s_state = AZN_NET_IDLE;
        return;
    }
    s_state = OtherCount() > 0 ? AZN_NET_PLAYING : (s_hosting.load() ? AZN_NET_HOSTING : AZN_NET_PLAYING);
}

void StopAnnouncing() {
    s_announce_on = false;
    if (s_announce_thread.joinable()) {
        s_announce_thread.join();
    }
}

// A datagram to every network the console is on (its router's, and a network of its own opened
// for the session, another interface on some consoles), each by that network's broadcast
// address; the plain broadcast address when none was reached that way.
void SendEverywhere(int fd, const void* data, std::size_t size, u16 port) {
    bool sent = false;
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) == 0) {
        for (const ifaddrs* i = list; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_BROADCAST) ||
                !(i->ifa_flags & IFF_UP) || !i->ifa_broadaddr) {
                continue;
            }
            sockaddr_in each = *reinterpret_cast<const sockaddr_in*>(i->ifa_broadaddr);
            each.sin_port = htons(port);
            sent |= sendto(fd, data, size, 0, reinterpret_cast<const sockaddr*>(&each), sizeof(each)) > 0;
        }
        freeifaddrs(list);
    }
    if (!sent) {
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(port);
        to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        sendto(fd, data, size, 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    }
}

// This console's announcement as it is now: the session, and the game's newest beacon while
// the game hosts.
std::vector<u8> MakeAnnouncement() {
    Announcement a;
    std::vector<u8> packet;
    {
        std::lock_guard lock{s_mutex};
        a = s_announcement;
        // (the beacon only while the game still sends it: a game that stopped
        // hosting is no longer offered)
        if (!s_beacon.empty() && s_beacon.size() <= sizeof(AnnouncedBeacon::frame) &&
            std::chrono::steady_clock::now() - s_beacon_at < std::chrono::seconds(2)) {
            AnnouncedBeacon b{};
            const auto mac = Service::CFG::GetConsoleMacAddress(Core::System::GetInstance());
            std::memcpy(b.mac, mac.data(), sizeof(b.mac));
            b.channel = s_beacon_channel;
            b.size = static_cast<u16>(s_beacon.size());
            std::memcpy(b.frame, s_beacon.data(), s_beacon.size());
            packet.resize(sizeof(Announcement) + kBeaconHead + s_beacon.size());
            std::memcpy(packet.data() + sizeof(Announcement), &b, kBeaconHead + s_beacon.size());
            if (!s_door.empty()) {
                AnnouncedDoor d{};
                d.magic = kDoorMagic;
                CopyText(d.name, sizeof(d.name), s_door);
                d.mhz = s_door_mhz;
                const std::size_t at = packet.size();
                packet.resize(at + sizeof(d));
                std::memcpy(packet.data() + at, &d, sizeof(d));
            }
        }
    }
    if (packet.empty()) {
        packet.resize(sizeof(Announcement));
    }
    const int others = OtherCount();
    a.slots_free = static_cast<u8>(std::max(0, static_cast<int>(kSessionSlots) - (others + 1)));
    std::memcpy(packet.data(), &a, sizeof(a));
    return packet;
}

// The room's members now against the last ones seen: a console no longer there is taken out of the
// hosting game's network (Service::NWM::ForgetLocalWirelessNode), as a 3DS host sees a client that
// left. Without this the game waited for it for ever (Ridge Racer 3D's lobby, a console that lost
// its link).
void ForgetGoneMembers() {
    std::vector<std::pair<std::string, Network::MacAddress>> now;
    if (const auto member = Network::GetRoomMember().lock(); member && member->IsConnected()) {
        for (const auto& info : member->GetMemberInformation()) {
            now.emplace_back(info.nickname, info.mac_address);
        }
    }
    std::vector<std::pair<std::string, Network::MacAddress>> gone;
    {
        std::lock_guard lock{s_mutex};
        for (const auto& was : s_members) {
            const bool still = std::any_of(now.begin(), now.end(),
                                           [&](const auto& m) { return m.second == was.second; });
            if (!still) {
                gone.push_back(was);
            }
        }
        s_members = now;
    }
    for (const auto& [name, mac] : gone) {
        __android_log_print(ANDROID_LOG_INFO, AZN_NET_TAG,
                            "\"%s\" is no longer in the session: its console leaves the game's network",
                            name.c_str());
        Service::NWM::ForgetLocalWirelessNode(mac);
    }
}

void StartAnnouncing() {
    StopAnnouncing();
    s_announce_on = true;
    s_announce_thread = std::thread([] {
        const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            __android_log_print(ANDROID_LOG_WARN, AZN_NET_TAG, "announce: no socket");
            return;
        }
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        // Some consoles' Wi-Fi drops broadcasts it receives (Android's packet filter, without a
        // multicast lock a native program cannot take), so the announcement below may never
        // reach them. Such a console asks on the query port instead, and is answered directly.
        sockaddr_in me{};
        me.sin_family = AF_INET;
        me.sin_port = htons(kQueryPort);
        me.sin_addr.s_addr = htonl(INADDR_ANY);
        const bool answers = bind(fd, reinterpret_cast<const sockaddr*>(&me), sizeof(me)) == 0;
        timeval wait{0, 100000};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
        int ticks = 0;
        while (s_announce_on.load()) {
            // (once a second, in steps short enough to stop at once)
            if (ticks++ % 10 == 0) {
                const std::vector<u8> packet = MakeAnnouncement();
                SendEverywhere(fd, packet.data(), packet.size(), kAnnouncePort);
            }
            if (!answers) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            u32 query[4] = {};
            sockaddr_in from{};
            socklen_t from_len = sizeof(from);
            const ssize_t n =
                recvfrom(fd, query, sizeof(query), 0, reinterpret_cast<sockaddr*>(&from), &from_len);
            if (n == 8 && query[0] == kQueryMagic) {
                const std::vector<u8> packet = MakeAnnouncement();
                sendto(fd, packet.data(), packet.size(), 0, reinterpret_cast<const sockaddr*>(&from),
                       sizeof(from));
            } else if (n == static_cast<ssize_t>(sizeof(PathPing)) && query[0] == kPingMagic) {
                PathAnswer answer{};
                answer.magic = kAnswerMagic;
                answer.count = query[1];
                {
                    std::lock_guard lock{s_mutex};
                    CopyText(answer.door, sizeof(answer.door), s_door);
                    answer.door_mhz = s_door_mhz;
                }
                answer.members = static_cast<u16>(OtherCount());
                sendto(fd, &answer, sizeof(answer), 0, reinterpret_cast<const sockaddr*>(&from),
                       sizeof(from));
            }
            // (a console gone from the room leaves the game's network too: looked at once a
            // second, and at once when the room says someone left)
            if (ticks % 10 == 5 || s_members_changed.exchange(false)) {
                ForgetGoneMembers();
            }
        }
        close(fd);
    });
}

void StopListening() {
    s_listen_on = false;
    if (s_listen_thread.joinable()) {
        s_listen_thread.join();
    }
}

void StartListening() {
    if (s_listen_on.load()) {
        return;
    }
    StopListening();
    {
        std::lock_guard lock{s_mutex};
        s_found.clear();
    }
    s_listen_on = true;
    s_listen_thread = std::thread([] {
        const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            __android_log_print(ANDROID_LOG_WARN, AZN_NET_TAG, "listen: no socket");
            return;
        }
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in me{};
        me.sin_family = AF_INET;
        me.sin_port = htons(kAnnouncePort);
        me.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(fd, reinterpret_cast<const sockaddr*>(&me), sizeof(me)) != 0) {
            __android_log_print(ANDROID_LOG_WARN, AZN_NET_TAG, "listen: the port is taken");
            close(fd);
            return;
        }
        // (short, so that stopping takes no longer: a game that hosts and looks in turns stops
        // this every other second)
        timeval wait{0, 50000};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
        std::vector<u8> buf(sizeof(Announcement) + sizeof(AnnouncedBeacon) + sizeof(AnnouncedDoor));
        auto asked = std::chrono::steady_clock::time_point{};
        while (s_listen_on.load()) {
            // (asked once a second from this socket: answers come back to it directly)
            if (std::chrono::steady_clock::now() - asked > std::chrono::seconds(1)) {
                asked = std::chrono::steady_clock::now();
                const u32 query[2] = {kQueryMagic, kAnnounceVersion};
                SendEverywhere(fd, query, sizeof(query), kQueryPort);
            }
            Announcement a{};
            sockaddr_in from{};
            socklen_t from_len = sizeof(from);
            const ssize_t n =
                recvfrom(fd, buf.data(), buf.size(), 0, reinterpret_cast<sockaddr*>(&from), &from_len);
            const auto now = std::chrono::steady_clock::now();
            std::lock_guard lock{s_mutex};
            if (n >= static_cast<ssize_t>(sizeof(a))) {
                std::memcpy(&a, buf.data(), sizeof(a));
            }
            if (n >= static_cast<ssize_t>(sizeof(a)) && a.magic == kAnnounceMagic &&
                a.version == kAnnounceVersion && a.slots_free != 0) {
                a.name[sizeof(a.name) - 1] = 0;
                a.game[sizeof(a.game) - 1] = 0;
                Found heard{a, from.sin_addr, now};
                const std::size_t tail = static_cast<std::size_t>(n) - sizeof(a);
                if (tail >= kBeaconHead) {
                    AnnouncedBeacon b{};
                    std::memcpy(&b, buf.data() + sizeof(a), std::min(tail, sizeof(b)));
                    if (b.size > 0 && b.size <= sizeof(b.frame) && kBeaconHead + b.size <= tail) {
                        std::memcpy(heard.mac.data(), b.mac, sizeof(b.mac));
                        heard.channel = b.channel;
                        heard.beacon.assign(b.frame, b.frame + b.size);
                        const std::size_t at = sizeof(a) + kBeaconHead + b.size;
                        AnnouncedDoor d{};
                        if (static_cast<std::size_t>(n) >= at + sizeof(d)) {
                            std::memcpy(&d, buf.data() + at, sizeof(d));
                            if (d.magic == kDoorMagic) {
                                d.name[sizeof(d.name) - 1] = 0;
                                heard.door = d.name;
                                heard.door_mhz = d.mhz;
                            }
                        }
                    }
                }
                bool known = false;
                for (Found& f : s_found) {
                    if (f.from.s_addr == from.sin_addr.s_addr && f.said.room_port == a.room_port) {
                        f = heard;
                        known = true;
                    }
                }
                if (!known && s_found.size() < 8) {
                    s_found.push_back(std::move(heard));
                }
            }
            // (a host not heard for three seconds is gone)
            s_found.erase(std::remove_if(s_found.begin(), s_found.end(),
                                         [&](const Found& f) {
                                             return now - f.heard > std::chrono::seconds(3);
                                         }),
                          s_found.end());
        }
        close(fd);
    });
}

// The way to the hosts this console looks at (its game looks for this game's sessions) or to the
// host of the session it is in, asked four times a second (kPingMagic): what the frontend reads with
// azn_net_path, and what holds a host out of the game's list while the way to it is not yet known.
std::vector<in_addr> PathTargets() {
    std::vector<in_addr> out;
    const auto member = Network::GetRoomMember().lock();
    std::lock_guard lock{s_mutex};
    if (!s_hosting.load() && member && member->IsConnected() && s_joined_at.s_addr) {
        out.push_back(s_joined_at);
        return out;
    }
    if (!s_listen_on.load()) {
        return out;
    }
    for (const Found& f : s_found) {
        if ((s_path_title == 0 || f.said.title_id == s_path_title) && out.size() < 4) {
            out.push_back(f.from);
        }
    }
    return out;
}

void StopPath() {
    s_path_on = false;
    if (s_path_thread.joinable()) {
        s_path_thread.join();
    }
}

void StartPath() {
    if (s_path_on.load()) {
        return;
    }
    StopPath();
    s_path_on = true;
    s_path_thread = std::thread([] {
        const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            return;
        }
        timeval wait{0, 20000};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
        u32 count = 0;
        std::vector<std::pair<u32, std::pair<u32, std::chrono::steady_clock::time_point>>> asked;
        auto next = std::chrono::steady_clock::now();
        auto said = next;
        int idle = 0;
        while (s_path_on.load()) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= next) {
                next = now + std::chrono::milliseconds(250);
                const std::vector<in_addr> targets = PathTargets();
                idle = targets.empty() ? idle + 1 : 0;
                for (const in_addr& t : targets) {
                    const PathPing ping{kPingMagic, ++count};
                    sockaddr_in to{};
                    to.sin_family = AF_INET;
                    to.sin_port = htons(kQueryPort);
                    to.sin_addr = t;
                    sendto(fd, &ping, sizeof(ping), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
                    asked.push_back({t.s_addr, {count, now}});
                    std::lock_guard lock{s_mutex};
                    if (!WayTo(t)) {
                        Way w;
                        w.first_asked = now;
                        s_ways.push_back({t.s_addr, w});
                    }
                }
                // (pings older than two seconds are not answered any more)
                asked.erase(std::remove_if(asked.begin(), asked.end(),
                                           [&](const auto& a) { return now - a.second.second > std::chrono::seconds(2); }),
                            asked.end());
                std::lock_guard lock{s_mutex};
                // (ways not asked about for ten seconds are forgotten)
                s_ways.erase(std::remove_if(s_ways.begin(), s_ways.end(),
                                            [&](const auto& w) {
                                                const auto last = std::max(w.second.first_asked, w.second.last_answer);
                                                return std::none_of(targets.begin(), targets.end(),
                                                                    [&](const in_addr& t) { return t.s_addr == w.first; }) &&
                                                       now - last > std::chrono::seconds(10);
                                            }),
                             s_ways.end());
            }
            PathAnswer answer{};
            sockaddr_in from{};
            socklen_t from_len = sizeof(from);
            const ssize_t n =
                recvfrom(fd, &answer, sizeof(answer), 0, reinterpret_cast<sockaddr*>(&from), &from_len);
            if (n == static_cast<ssize_t>(sizeof(answer)) && answer.magic == kAnswerMagic) {
                const auto at = std::chrono::steady_clock::now();
                for (const auto& a : asked) {
                    if (a.first == from.sin_addr.s_addr && a.second.first == answer.count) {
                        answer.door[sizeof(answer.door) - 1] = 0;
                        std::lock_guard lock{s_mutex};
                        if (Way* w = WayTo(from.sin_addr)) {
                            w->last_answer = at;
                            w->rtt_us.push_back(static_cast<int>(
                                std::chrono::duration_cast<std::chrono::microseconds>(at - a.second.second).count()));
                            while (w->rtt_us.size() > 8) {
                                w->rtt_us.pop_front();
                            }
                            w->door = answer.door;
                            w->door_mhz = answer.door_mhz;
                        }
                        break;
                    }
                }
            }
            // (every five seconds while asking: the ways as they are, for the log)
            if (now - said > std::chrono::seconds(5)) {
                said = now;
                std::lock_guard lock{s_mutex};
                for (const auto& [addr, w] : s_ways) {
                    in_addr a{addr};
                    char text[INET_ADDRSTRLEN] = {};
                    inet_ntop(AF_INET, &a, text, sizeof(text));
                    const bool answered = now - w.last_answer < std::chrono::seconds(2);
                    __android_log_print(ANDROID_LOG_INFO, AZN_NET_TAG, "way to %s: %d ms%s%s%s", text,
                                        answered ? MiddleMs(w) : -1, answered ? "" : " (no answer)",
                                        w.door.empty() ? "" : ", its door ", w.door.c_str());
                }
            }
            // (nothing to ask for half a minute: the thread ends, started again when needed)
            if (idle > 120) {
                break;
            }
        }
        close(fd);
        s_path_on = false;
    });
}

void CloseSession() {
    StopAnnouncing();
    {
        std::lock_guard lock{s_mutex};
        s_joined_host = {};
        s_joined_at = {};
        s_members.clear();
    }
    if (const auto member = Network::GetRoomMember().lock()) {
        if (member->GetState() != Network::RoomMember::State::Idle &&
            member->GetState() != Network::RoomMember::State::Uninitialized) {
            member->Leave();
        }
    }
    if (const auto room = Network::GetRoom().lock()) {
        if (room->GetState() == Network::Room::State::Open) {
            room->Destroy();
        }
    }
    s_hosting = false;
    s_state = AZN_NET_IDLE;
}

bool WaitJoined(const std::shared_ptr<Network::RoomMember>& member, int tenths) {
    for (int i = 0; i < tenths; i++) {
        if (member->IsConnected()) {
            return true;
        }
        const auto state = member->GetState();
        if (i > 2 && state == Network::RoomMember::State::Idle) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return member->IsConnected();
}

} // namespace

// Called once from azn_init, before any game is loaded: the wireless service takes hold of the
// room member when the emulated system is set up, and has nothing to take hold of otherwise.
void AznNetStart() {
    std::lock_guard lock{s_mutex};
    if (s_started) {
        return;
    }
    if (!Network::Init()) {
        __android_log_print(ANDROID_LOG_WARN, AZN_NET_TAG, "the network library did not start");
        return;
    }
    s_started = true;
    if (const auto member = Network::GetRoomMember().lock()) {
        member->BindOnError([](const Network::RoomMember::Error& error) {
            using Error = Network::RoomMember::Error;
            switch (error) {
            case Error::LostConnection:
            case Error::HostKicked: {
                PushNote(AZN_NET_NOTE_LOST);
                // (the game in a session that is gone sees its connection lost, as a 3DS that no
                // longer hears its host)
                Network::MacAddress host;
                {
                    std::lock_guard lock{s_mutex};
                    host = s_joined_host;
                }
                if (host != Network::MacAddress{}) {
                    Service::NWM::ForgetLocalWirelessNode(host);
                }
                break;
            }
            case Error::RoomIsFull:
                PushNote(AZN_NET_NOTE_FULL);
                break;
            case Error::CouldNotConnect:
                PushNote(AZN_NET_NOTE_UNREACHABLE);
                break;
            default:
                PushNote(AZN_NET_NOTE_FAILED);
                break;
            }
        });
        member->BindOnStatusMessageReceived([](const Network::StatusMessageEntry& entry) {
            if (entry.type == Network::IdMemberJoin) {
                PushNote(AZN_NET_NOTE_JOINED, entry.nickname);
                s_members_changed = true;
            } else if (entry.type == Network::IdMemberLeave) {
                PushNote(AZN_NET_NOTE_LEFT, entry.nickname);
                s_members_changed = true;
            }
        });
    }
    __android_log_print(ANDROID_LOG_INFO, AZN_NET_TAG, "local wireless play ready");
}

// Automatic sessions: the game itself says when it wants local wireless (it starts a network,
// it looks for one, it closes its own), and the session is opened, found and joined on that,
// so two players only use their games' menus. Nothing runs before a game asks: no socket,
// no thread. The Netplay page's rows do the same by hand and always win.
std::atomic<bool> s_auto_on{false};
std::atomic<bool> s_auto_made{false}; // the open session is one a game's hosting opened
std::string s_auto_name;              // (under s_mutex, with the two below)
std::string s_auto_game;
u64 s_auto_title = 0;
std::chrono::steady_clock::time_point s_auto_tried{};
// When the game's hosting opened the session it has now (ms, NowMs). A session younger than
// kPassingMs that nobody joined is the game's own doing in the background: Pokemon Sun, out of
// doors, hosts for a second or so and looks for a second, in turns, to meet players nearby.
std::atomic<long long> s_auto_since{0};
// Set by a game's own hosting just before it opens the session: azn_net_host takes it over as
// s_auto_made together with the session's state, so the two are never seen apart.
std::atomic<bool> s_auto_next{false};
std::atomic<long long> s_host_asked{0}; // when the game last began to host (ms), session or not
constexpr long long kPassingMs = 4000;

extern "C" int azn_net_host(const char* name, const char* game, uint64_t title_id);
extern "C" int azn_net_join(int index, const char* name);
extern "C" int azn_net_state(void);

// What the game asked last and when: the frontend reads it (azn_net_intent) to bring up or
// join a console's own network when there is no router between the consoles.
std::atomic<int> s_last_intent{AZN_NET_INTENT_NONE};
std::atomic<long long> s_last_intent_ms{0};

long long NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void OnWirelessIntent(Service::NWM::LocalWirelessIntent intent) {
    using Intent = Service::NWM::LocalWirelessIntent;
    if (!s_auto_on.load() || !s_started) {
        return;
    }
    s_last_intent = intent == Intent::Host   ? AZN_NET_INTENT_HOST
                    : intent == Intent::Scan ? AZN_NET_INTENT_SCAN
                                             : AZN_NET_INTENT_STOP;
    s_last_intent_ms = NowMs();
    if (intent == Intent::Host) {
        s_host_asked = NowMs();
    }
    if (s_working.load()) {
        return;
    }
    std::string name, game;
    u64 title;
    {
        std::lock_guard lock{s_mutex};
        name = s_auto_name;
        game = s_auto_game;
        title = s_auto_title;
    }
    const int state = azn_net_state();
    switch (intent) {
    case Intent::Host:
        if (state != AZN_NET_IDLE) {
            break;
        }
        s_auto_next = true;
        if (azn_net_host(name.c_str(), game.c_str(), title) == AZN_OK) {
            __android_log_print(ANDROID_LOG_INFO, AZN_NET_TAG, "automatic: the game hosts, a session opens");
        }
        s_auto_next = false;
        break;
    case Intent::Scan: {
        if (state != AZN_NET_IDLE) {
            break;
        }
        if (!s_listen_on.load()) {
            StartListening();
            __android_log_print(ANDROID_LOG_INFO, AZN_NET_TAG, "automatic: the game looks for others, listening");
            break;
        }
        StartPath();
        // (a join that failed is not tried again at once: games look several times a second)
        const auto now = std::chrono::steady_clock::now();
        if (now - s_auto_tried < std::chrono::seconds(3)) {
            break;
        }
        int pick = -1;
        {
            std::lock_guard lock{s_mutex};
            for (std::size_t i = 0; i < s_found.size(); i++) {
                // (a host whose game's beacon comes with its announcement is in this game's
                // own list instead, and joined when the player picks it: OnConnecting)
                if (s_found[i].said.title_id == title && s_found[i].beacon.empty()) {
                    pick = static_cast<int>(i);
                    break;
                }
            }
        }
        if (pick >= 0) {
            s_auto_tried = now;
            if (azn_net_join(pick, name.c_str()) == AZN_OK) {
                s_auto_made = false;
                __android_log_print(ANDROID_LOG_INFO, AZN_NET_TAG, "automatic: a console plays the same game, joining it");
            }
        }
        break;
    }
    case Intent::Stop:
        // The game closed its network. A session opened for it that nobody joined goes too,
        // off the emulation thread (leaving a room waits for its answer).
        // (the session stays marked as the game's own until it is closed: it is still seen
        // as open while its room is left)
        if (s_auto_made.load() && s_hosting.load() && OtherCount() == 0) {
            std::thread([] {
                if (!s_working.exchange(true)) {
                    if (s_hosting.load() && OtherCount() == 0) {
                        CloseSession();
                        s_auto_made = false;
                        __android_log_print(ANDROID_LOG_INFO, AZN_NET_TAG, "automatic: the game stopped hosting, the empty session closes");
                    }
                    s_working = false;
                }
            }).detach();
        }
        break;
    }
}

// The game's own host list (Service::NWM::LocalWirelessLink): the hosting game's beacon goes out
// with this console's announcement, a looking game is shown the beacons of hosts heard, and the
// host a game connects to has its session joined first.
void OnBeaconSent(const std::vector<u8>& frame, u8 channel) {
    std::lock_guard lock{s_mutex};
    s_beacon = frame;
    s_beacon_channel = channel;
    s_beacon_at = std::chrono::steady_clock::now();
}

std::vector<Network::WifiPacket> OnBeaconsHeard() {
    std::vector<Network::WifiPacket> out;
    if (!s_listen_on.load()) {
        return out;
    }
    const auto mine = Service::CFG::GetConsoleMacAddress(Core::System::GetInstance());
    const auto member = Network::GetRoomMember().lock();
    const bool in_session = member && member->IsConnected();
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock{s_mutex};
    int held = 0;
    for (const Found& f : s_found) {
        // (the host whose session this console is in sends its beacons through it, newer)
        if (f.beacon.empty() || f.mac == mine || (in_session && f.mac == s_joined_host)) {
            continue;
        }
        // (a host heard both over a router and one hop away is shown once, by the one hop way)
        if (!OneHop(f.from) && std::any_of(s_found.begin(), s_found.end(), [&](const Found& o) {
                return &o != &f && o.mac == f.mac && OneHop(o.from);
            })) {
            continue;
        }
        // Held out of the game's list while the way to it over a router may still be found too
        // slow, so the game does not join it that way (the frontend then moves this console into
        // the host's door first): a host that has a door and whose round trip is not yet known
        // (3 s at most), and every host over a router while the frontend moves (azn_net_hold).
        // A host whose way stopped answering (2.5 s) is not shown either: the game would pick it
        // and fail ("connection failed").
        if (!OneHop(f.from)) {
            const Way* w = WayTo(f.from);
            const bool unknown = !f.door.empty() && (!w || MiddleMs(*w) < 0) &&
                                 (!w || now - w->first_asked < std::chrono::seconds(3));
            const bool dead = w && now - w->first_asked > std::chrono::milliseconds(2500) &&
                              now - std::max(w->first_asked, w->last_answer) > std::chrono::milliseconds(2500);
            if (unknown || dead || now < s_hold_until) {
                held++;
                continue;
            }
        }
        Network::WifiPacket p;
        p.type = Network::WifiPacket::PacketType::Beacon;
        p.data = f.beacon;
        p.transmitter_address = f.mac;
        p.destination_address = Network::BroadcastMac;
        p.channel = f.channel;
        out.push_back(std::move(p));
    }
    // (once every few seconds while a game looks: what was heard and what it is shown)
    static std::chrono::steady_clock::time_point said{};
    if (std::chrono::steady_clock::now() - said > std::chrono::seconds(3)) {
        said = std::chrono::steady_clock::now();
        __android_log_print(ANDROID_LOG_INFO, AZN_NET_TAG,
                            "the game looks: %d session(s) heard, %d host(s) shown in its list, %d held back",
                            static_cast<int>(s_found.size()), static_cast<int>(out.size()), held);
    }
    return out;
}

void OnConnecting(const Network::MacAddress& host) {
    auto& system = Core::System::GetInstance();
    if (!s_started || s_hosting.load()) {
        return;
    }
    const auto member = Network::GetRoomMember().lock();
    Found target;
    bool have = false;
    {
        std::lock_guard lock{s_mutex};
        if (member && member->IsConnected() && s_joined_host == host) {
            return;
        }
        for (const Found& f : s_found) {
            // (the one hop way first, when the host is heard both ways)
            if (!f.beacon.empty() && f.mac == host && (!have || OneHop(f.from))) {
                target = f;
                have = true;
            }
        }
    }
    // (a host heard otherwise, in the room this console is already in: as before)
    if (!have || !member || s_working.exchange(true)) {
        return;
    }
    if (member->IsConnected()) {
        CloseSession();
    }
    char address[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &target.from, address, sizeof(address));
    std::string mine;
    {
        std::lock_guard lock{s_mutex};
        mine = s_auto_name.empty() ? std::string("GammaOS") : s_auto_name;
    }
    if (mine == target.said.name) {
        mine = FitName((mine.substr(0, 18) + " 2").c_str());
    }
    s_state = AZN_NET_JOINING;
    member->Join(mine, Service::CFG::GetConsoleIdHash(system), address, target.said.room_port, 0,
                 Service::CFG::GetConsoleMacAddress(system), "");
    bool ok = WaitJoined(member, 30);
    if (ok) {
        // The game sends its request to join the host's network as soon as this returns, once.
        // Joined is not yet heard by everyone: a request sent before the host's console is seen
        // in the session was lost and the game gave up after 5 s. So wait to see the host there.
        for (int i = 0; i < 20; i++) {
            bool seen = false;
            for (const auto& info : member->GetMemberInformation()) {
                seen |= info.nickname == target.said.name;
            }
            if (seen) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        std::lock_guard lock{s_mutex};
        s_name = mine;
        s_joined_host = host;
        s_joined_at = target.from;
    }
    if (ok) {
        StartPath();
    }
    s_hosting = false;
    s_state = ok ? AZN_NET_PLAYING : AZN_NET_IDLE;
    s_working = false;
    __android_log_print(ok ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, AZN_NET_TAG,
                        "the game picked \"%s\" in its own list: session %s (%s%s)", target.said.name,
                        ok ? "joined" : "not reached", address, OneHop(target.from) ? ", one hop" : "");
}

const Service::NWM::LocalWirelessLink kGameList{OnBeaconSent, OnBeaconsHeard, OnConnecting};

extern "C" {

void azn_net_auto(int on, const char* name, const char* game, uint64_t title_id) {
    {
        std::lock_guard lock{s_mutex};
        s_auto_name = name ? name : "";
        s_auto_game = game ? game : "";
        s_auto_title = title_id;
    }
    s_auto_on = on != 0;
    {
        std::lock_guard lock{s_mutex};
        s_path_title = title_id;
    }
    Service::NWM::SetLocalWirelessIntentHook(on ? &OnWirelessIntent : nullptr);
    Service::NWM::SetLocalWirelessLink(on ? &kGameList : nullptr);
    __android_log_print(ANDROID_LOG_INFO, AZN_NET_TAG, "automatic sessions %s", on ? "on" : "off");
}

int azn_net_intent(int* age_ms) {
    int what = s_last_intent.load();
    // A game hosting and looking in short turns in the background is asking nothing of the
    // console's Wi-Fi: hosting counts once it has stood kPassingMs or a console came, looking
    // once the game has not begun to host for as long. Pokemon Sun, out of doors, otherwise had
    // this console's own network brought up beside the router within seconds.
    const long long since_host = NowMs() - s_host_asked.load();
    if ((what == AZN_NET_INTENT_HOST && since_host < kPassingMs && OtherCount() == 0) ||
        (what == AZN_NET_INTENT_SCAN && since_host < kPassingMs && s_host_asked.load() != 0 &&
         azn_net_state() != AZN_NET_PLAYING)) {
        what = AZN_NET_INTENT_NONE;
    }
    if (age_ms) {
        const long long age = what == AZN_NET_INTENT_NONE ? 0 : NowMs() - s_last_intent_ms.load();
        *age_ms = static_cast<int>(std::min<long long>(age, 1 << 30));
    }
    return what;
}

int azn_net_host(const char* name, const char* game, uint64_t title_id) {
    auto& system = Core::System::GetInstance();
    if (!s_started || !system.IsPoweredOn() || s_working.exchange(true)) {
        return AZN_ERROR_OTHER;
    }
    const std::string fitted = FitName(name);
    const std::string game_name = game ? game : "";
    // (a session opened from the Netplay page is the player's: the game closing a network of
    // its own does not close it. A game's own hosting says so through s_auto_next.)
    s_auto_made = s_auto_next.exchange(false);
    s_auto_since = NowMs();
    s_state = AZN_NET_JOINING;
    std::thread([fitted, game_name, title_id] {
        // (not on the caller's thread: it waits for the listener to come out of its read, and
        // the caller is the emulation thread when a game hosts by itself. Pokemon Sun's
        // hosting every other second stopped the game for 100 to 200 ms each time.)
        StopListening();
        auto& system = Core::System::GetInstance();
        const auto room = Network::GetRoom().lock();
        const auto member = Network::GetRoomMember().lock();
        bool ok = false;
        if (room && member && system.IsPoweredOn()) {
            CloseSession();
            ok = room->Create(fitted, "", "", Network::DefaultRoomPort, "", kSessionSlots, fitted,
                              game_name, title_id,
                              std::make_unique<Network::VerifyUser::NullBackend>(), {});
            if (ok) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                // (the console's own wireless address is asked for: a game reads its address
                // from the system's shared page, and its frames must carry the same one)
                member->Join(fitted, Service::CFG::GetConsoleIdHash(system), "127.0.0.1",
                             Network::DefaultRoomPort, 0, Service::CFG::GetConsoleMacAddress(system), "");
                ok = WaitJoined(member, 20);
                if (!ok) {
                    room->Destroy();
                }
            }
        }
        if (ok) {
            {
                std::lock_guard lock{s_mutex};
                s_name = fitted;
                s_announcement = {};
                s_announcement.magic = kAnnounceMagic;
                s_announcement.version = kAnnounceVersion;
                s_announcement.room_port = Network::DefaultRoomPort;
                s_announcement.title_id = title_id;
                CopyText(s_announcement.name, sizeof(s_announcement.name), fitted);
                CopyText(s_announcement.game, sizeof(s_announcement.game), game_name);
                s_members.clear();
            }
            s_hosting = true;
            s_state = AZN_NET_HOSTING;
            StartAnnouncing();
            __android_log_print(ANDROID_LOG_INFO, AZN_NET_TAG, "hosting as \"%s\"", fitted.c_str());
        } else {
            s_auto_made = false;
            s_state = AZN_NET_IDLE;
            PushNote(AZN_NET_NOTE_FAILED);
            __android_log_print(ANDROID_LOG_WARN, AZN_NET_TAG, "the session could not be opened");
        }
        s_working = false;
    }).detach();
    return AZN_OK;
}

void azn_net_find(int on) {
    if (!s_started) {
        return;
    }
    if (on) {
        StartListening();
        StartPath();
    } else {
        StopListening();
    }
}

int azn_net_found(struct azn_net_session* out, int max) {
    std::lock_guard lock{s_mutex};
    int n = 0;
    for (const Found& f : s_found) {
        if (n >= max) {
            break;
        }
        if (out) {
            std::memset(&out[n], 0, sizeof(out[n]));
            CopyText(out[n].name, sizeof(out[n].name), f.said.name);
            CopyText(out[n].game, sizeof(out[n].game), f.said.game);
            out[n].title_id = f.said.title_id;
        }
        n++;
    }
    return n;
}

int azn_net_join(int index, const char* name) {
    auto& system = Core::System::GetInstance();
    if (!s_started || !system.IsPoweredOn()) {
        return AZN_ERROR_OTHER;
    }
    Found host;
    {
        std::lock_guard lock{s_mutex};
        if (index < 0 || index >= static_cast<int>(s_found.size())) {
            return AZN_ERROR_OTHER;
        }
        host = s_found[index];
    }
    if (s_working.exchange(true)) {
        return AZN_ERROR_OTHER;
    }
    const std::string fitted = FitName(name);
    s_auto_made = false; // (joining is never the game's own background hosting)
    s_state = AZN_NET_JOINING;
    std::thread([fitted, host] {
        auto& system = Core::System::GetInstance();
        const auto member = Network::GetRoomMember().lock();
        bool ok = false;
        if (member && system.IsPoweredOn()) {
            CloseSession();
            s_state = AZN_NET_JOINING;
            char address[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &host.from, address, sizeof(address));
            // (a name the host already carries would be turned away: its own goes first)
            std::string mine = fitted;
            if (mine == host.said.name) {
                mine = FitName((fitted.substr(0, 18) + " 2").c_str());
            }
            member->Join(mine, Service::CFG::GetConsoleIdHash(system), address, host.said.room_port,
                         0, Service::CFG::GetConsoleMacAddress(system), "");
            ok = WaitJoined(member, 60);
            if (ok) {
                {
                    std::lock_guard lock{s_mutex};
                    s_name = mine;
                    s_joined_host = host.mac;
                    s_joined_at = host.from;
                }
                StartPath();
            }
            __android_log_print(ok ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, AZN_NET_TAG,
                                "join of \"%s\" at %s: %s", host.said.name, address,
                                ok ? "in" : "not reached");
        }
        s_hosting = false;
        s_state = ok ? AZN_NET_PLAYING : AZN_NET_IDLE;
        s_working = false;
    }).detach();
    StopListening();
    return AZN_OK;
}

void azn_net_door(const char* name, int mhz) {
    std::lock_guard lock{s_mutex};
    const std::string door = name ? name : "";
    if (door != s_door) {
        __android_log_print(ANDROID_LOG_INFO, AZN_NET_TAG, door.empty() ? "door: none said" : "door: %s (%d MHz) said with the session",
                            door.c_str(), mhz);
    }
    s_door = door;
    s_door_mhz = static_cast<u16>(std::max(0, mhz));
}

void azn_net_hold(int ms) {
    std::lock_guard lock{s_mutex};
    s_hold_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, ms));
}

int azn_net_path(struct azn_net_path* out) {
    if (!out) {
        return 0;
    }
    std::memset(out, 0, sizeof(*out));
    out->rtt_ms = -1;
    if (!s_started) {
        return 0;
    }
    const std::vector<in_addr> targets = PathTargets();
    const auto now = std::chrono::steady_clock::now();
    const auto member = Network::GetRoomMember().lock();
    std::lock_guard lock{s_mutex};
    for (const Found& f : s_found) {
        // (a host whose way stopped answering is not counted: its game cannot reach it, and the
        // frontend looks for another way, see OnBeaconsHeard)
        const Way* w = OneHop(f.from) ? nullptr : WayTo(f.from);
        const bool dead = w && now - w->first_asked > std::chrono::milliseconds(2500) &&
                          now - std::max(w->first_asked, w->last_answer) > std::chrono::milliseconds(2500);
        if ((s_path_title == 0 || f.said.title_id == s_path_title) && !dead) {
            out->heard++;
        }
    }
    out->in_session = !s_hosting.load() && member && member->IsConnected() ? 1 : 0;
    out->slow_ms = SlowMs();
    // (the first host asked about: the one this console is in a session with, else the first heard)
    if (targets.empty()) {
        return 0;
    }
    const in_addr t = targets.front();
    inet_ntop(AF_INET, &t, out->address, sizeof(out->address));
    out->one_hop = OneHop(t) ? 1 : 0;
    if (const Way* w = WayTo(t)) {
        const bool answered = now - w->last_answer < std::chrono::seconds(2);
        out->rtt_ms = answered ? MiddleMs(*w) : -1;
        out->asked_ms = static_cast<int32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - w->first_asked).count());
        out->unanswered_ms = static_cast<int32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            now - std::max(w->first_asked, w->last_answer)).count());
        CopyText(out->door, sizeof(out->door), w->door);
        out->door_mhz = w->door_mhz;
    }
    for (const Found& f : s_found) {
        if (f.from.s_addr == t.s_addr && out->door[0] == 0 && !f.door.empty()) {
            CopyText(out->door, sizeof(out->door), f.door);
            out->door_mhz = f.door_mhz;
        }
    }
    return 1;
}

void azn_net_leave(void) {
    if (!s_started || s_working.load()) {
        return;
    }
    CloseSession();
}

int azn_net_state(void) {
    if (!s_started) {
        return AZN_NET_IDLE;
    }
    RefreshState();
    return s_state.load();
}

int azn_net_busy(void) {
    const int state = azn_net_state();
    if (state == AZN_NET_IDLE) {
        return 0;
    }
    // A session the game opened by itself holds nothing while this console is alone in it,
    // however long it stands, from the moment it is asked for to the moment it is closed.
    if (s_auto_made.load() && OtherCount() == 0) {
        return 0;
    }
    return 1;
}

void azn_net_poll(struct azn_net_status* out) {
    if (!out) {
        return;
    }
    std::memset(out, 0, sizeof(*out));
    if (!s_started) {
        return;
    }
    RefreshState();
    // A session a game's hosting opened, with nobody in it, whose game no longer sends its
    // beacon: the game was put somewhere else (a state loaded) and will not close it. Closed
    // here, off this thread.
    if (s_auto_made.load() && s_hosting.load() && !s_working.load() && OtherCount() == 0 &&
        NowMs() - s_auto_since.load() > 3000) {
        bool silent;
        {
            std::lock_guard lock{s_mutex};
            silent = std::chrono::steady_clock::now() - s_beacon_at > std::chrono::seconds(3);
        }
        if (silent && !s_working.exchange(true)) {
            std::thread([] {
                if (s_hosting.load() && OtherCount() == 0) {
                    CloseSession();
                    s_auto_made = false;
                    __android_log_print(ANDROID_LOG_INFO, AZN_NET_TAG,
                                        "automatic: the game no longer hosts, the empty session closes");
                }
                s_working = false;
            }).detach();
        }
    }
    out->state = s_state.load();
    std::array<std::string, kNamesShown> names;
    out->others = OtherCount(&names);
    for (int i = 0; i < kNamesShown; i++) {
        CopyText(out->other_names[i], sizeof(out->other_names[i]), names[i]);
    }
    std::lock_guard lock{s_mutex};
    // (the room tells every member of every arrival, this console's own included)
    while (!s_notes.empty() && s_notes.front().kind == AZN_NET_NOTE_JOINED &&
           s_notes.front().name == s_name) {
        s_notes.pop_front();
    }
    if (!s_notes.empty()) {
        out->note = s_notes.front().kind;
        CopyText(out->note_name, sizeof(out->note_name), s_notes.front().name);
        s_notes.pop_front();
    }
}

} // extern "C"
