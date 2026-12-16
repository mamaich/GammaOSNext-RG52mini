// melonds-nano: a network of the console's own for Netplay (NetLink.h).

#include "NetLink.h"

#include <stdio.h>
#include <string.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#include <android/log.h>

// (in the system log: the service's own output is not kept anywhere)
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, "melonds-nano", __VA_ARGS__)

namespace MelonNano::NetLink {

namespace {

const char kPrefix[] = "GammaOS-";
// (the channel of a console's group when it is on no router, see hostDirect)
const int kAirChannelMhz = 2437;
// A console's Wi-Fi Direct group is named "DIRECT-Gm-" and the console's network name: Wi-Fi
// Direct wants "DIRECT-" and two letters first. Wi-Fi Direct comes first (the consoles stay on
// their router while they can); a console's hotspot is what is used when a group cannot form.
const char kDirect[] = "DIRECT-Gm-";
// "1" while this console is in a Wi-Fi Direct group (its own or another's): a session killed
// in one is ended at the next start ("stale").
const char kDirectProp[] = "sys.gammaos.melonds_nano.netplay_direct";
const char kOwnUpProp[] = "sys.gammaos.melonds_nano.netplay_network";
// "1" while this console's Wi-Fi is not as the player left it (its own network up, or another
// console's joined). init reads it when the emulator stops (melonds-nano.rc): an emulator that
// was killed with it set gets its Wi-Fi put back by "melonds-nano --net-restore".
const char kAwayProp[] = "sys.gammaos.melonds_nano.netplay_restore";

std::mutex sMu;
std::condition_variable sCv;
std::deque<std::string> sWork;       // "host", "join <name>", "join-plain <name>", "restore"
bool sThreadUp = false;
std::atomic<State> sState{State::Idle};
std::atomic<bool> sScan{false};
std::vector<std::string> sFound;
std::string sJoinedName;
bool sJoinedDirect = false;          // ... as a Wi-Fi Direct group
bool sOwnDirect = false;             // this console's network is a Wi-Fi Direct group
std::map<std::string, int> sToldFreq;   // (networks told by their consoles, JoinAt: name -> MHz)
std::vector<int> sFoundFreq;         // the frequency each of sFound was heard on (MHz)             // the other console's network this console joined
bool sOwnUp = false;                 // this console's network is up
long long sJoinCheckMs = 0;          // when the network joined was last checked
std::atomic<int> sPending{0};
std::atomic<bool> sOnRouter{true};
std::atomic<int> sRouterMhz{0};      // the router's frequency, 0 when on none
std::atomic<long long> sRouterAskedMs{0};
std::atomic<int> sScansDone{0};      // scans finished since the looking began (Scan(true))

// A command's output, at most a few seconds of it (the Wi-Fi service answers within one).
std::string run(const std::string& cmd, int seconds = 8) {
    std::string out;
    const std::string full = "timeout " + std::to_string(seconds) + " " + cmd + " 2>&1";
    if (FILE* p = popen(full.c_str(), "r")) {
        char buf[512];
        while (fgets(buf, sizeof(buf), p)) out += buf;
        pclose(p);
    }
    return out;
}

// The key follows from the name: every GammaOS console can work it out, nothing is typed.
std::string keyFor(const std::string& name) {
    uint64_t h = 1469598103934665603ull;
    for (const char c : std::string("GammaOS Netplay ") + name) {
        h = (h ^ (uint8_t)c) * 1099511628211ull;
    }
    char key[20];
    snprintf(key, sizeof(key), "%016llx", (unsigned long long)h);
    return key;
}

bool connectedTo(const std::string& name) {
    return run("cmd wifi status").find("Wifi is connected to \"" + name + "\"") != std::string::npos;
}

// The name without the Wi-Fi Direct part: the key and the console's name come from it.
std::string baseName(const std::string& name) {
    return name.compare(0, sizeof(kDirect) - 1, kDirect) == 0 ? name.substr(sizeof(kDirect) - 1) : name;
}

// The frequency of the router this console is on (MHz), 0 when it is on none.
int routerFreq() {
    const std::string st = run("cmd wifi status");
    if (st.find("Wifi is connected to \"") == std::string::npos) return 0;
    const size_t at = st.find("Frequency: ");
    return at == std::string::npos ? 0 : atoi(st.c_str() + at + 11);
}

// Wi-Fi Direct for this console's network: a group of its own on the router's channel (so the
// router is kept), or with no router on one 2.4 GHz channel every console uses (channel 6, allowed
// in every country): the Wi-Fi service otherwise picks a channel of its own, a different 5 GHz one
// on each console, and a console with a group of its own up hears little beyond its own channel,
// so two consoles that both brought one up took up to a minute and a half to hear each other. False when the system has no Wi-Fi Direct or
// the group did not form (a console with one radio cannot run a group beside some routers).
bool hostDirect(const std::string& name) {
    if (run("cmd wifip2p init").find("ailed") != std::string::npos) return false;
    const int freq = routerFreq();
    const std::string group = kDirect + name;
    const std::string out = run("cmd wifip2p create-group-with-config " + group + " " + keyFor(name) + " " +
                                std::to_string(freq ? freq : kAirChannelMhz) + " false", 10);
    if (out.find("Can't find service") != std::string::npos || out.find("Unknown command") != std::string::npos) {
        run("cmd wifip2p deinit");
        return false;
    }
    for (int i = 0; i < 10; i++) {
        sleep(1);
        if (run("cmd wifip2p get-group-info").find("network: " + group) != std::string::npos) {
            ALOGI("netplay network: own Wi-Fi Direct group %s up (%s)", group.c_str(),
                  freq ? (std::to_string(freq) + " MHz, the router's").c_str() : "2437 MHz, no router");
            return true;
        }
    }
    ALOGI("netplay network: own Wi-Fi Direct group did not form, a hotspot instead");
    run("cmd wifip2p remove-group");
    run("cmd wifip2p deinit");
    return false;
}

void doHost(bool directOnly) {
    sState = State::Starting;
    const std::string name = OwnName();
    bool direct = hostDirect(name), up = direct;
    if (direct) {
        __system_property_set(kDirectProp, "1");
    } else if (directOnly) {
        ALOGI("netplay network: no Wi-Fi Direct group, and no hotspot either (the console keeps its router)");
    } else {
        const std::string out = run("cmd wifi start-softap " + name + " wpa2 " + keyFor(name) + " -b 2", 15);
        up = out.find("SoftApInfo") != std::string::npos;
        ALOGI("netplay network: own network %s %s", name.c_str(), up ? "up" : "did not start");
        if (!up) run("cmd wifi stop-softap");
    }
    {
        std::lock_guard<std::mutex> lock(sMu);
        sOwnUp = up;
        sOwnDirect = direct;
    }
    // (a mark that outlives this process: killed with the network up, the next start stops it)
    __system_property_set(kOwnUpProp, up && !direct ? "1" : "");
    if (up) __system_property_set(kAwayProp, "1");
    sState = up ? State::Hosting : State::Failed;
}

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A network joined, still there: the console's group still formed with this one in it, or the
// Wi-Fi still connected to it. Its owner may have left (its game's wireless off, the emulator
// closed): this console then stands in no network and has to look again.
void doCheckJoined() {
    std::string name;
    bool direct;
    {
        std::lock_guard<std::mutex> lock(sMu);
        name = sJoinedName;
        direct = sJoinedDirect;
    }
    if (name.empty()) return;
    const bool in = direct ? run("cmd wifip2p get-connection-info").find("groupFormed: true") != std::string::npos
                           : connectedTo(name);
    if (!in && sState.load() == State::Joined) {
        ALOGI("netplay network: %s is gone (its owner left it)", name.c_str());
        sState = State::Failed;
    }
}

void doJoin(const std::string& name, bool plain) {
    sState = State::Joining;
    bool direct = !plain && name.compare(0, sizeof(kDirect) - 1, kDirect) == 0;
    bool in = false;
    // (a system without Wi-Fi Direct joins the group as an ordinary Wi-Fi network: its owner is an
    // access point too. The console then leaves its router for the session, as with a hotspot.)
    if (direct && run("cmd wifip2p init").find("Can't find service") != std::string::npos) {
        direct = false;
        ALOGI("netplay network: no Wi-Fi Direct on this system, %s joined as a Wi-Fi network", name.c_str());
    }
    if (direct) {
        // into the other console's group as a Wi-Fi Direct client, on the channel it was heard
        // on: this console stays on its router beside it when its radio can
        int freq = 0;
        {
            std::lock_guard<std::mutex> lock(sMu);
            for (size_t i = 0; i < sFound.size() && i < sFoundFreq.size(); i++) {
                if (sFound[i] == name) freq = sFoundFreq[i];
            }
            if (!freq && sToldFreq.count(name)) freq = sToldFreq[name];
        }
        __system_property_set(kDirectProp, "1");
        run("cmd wifip2p init");
        run("cmd wifip2p connect-with-config " + name + " " + keyFor(baseName(name)) + " " +
            (freq ? std::to_string(freq) : std::string("2")) + " false", 10);
        for (int i = 0; i < 20 && !in; i++) {
            sleep(1);
            in = run("cmd wifip2p get-connection-info").find("groupFormed: true") != std::string::npos;
        }
    } else {
        run("cmd wifi connect-network " + name + " wpa2 " + keyFor(baseName(name)));
        for (int i = 0; i < 20 && !in; i++) {
            sleep(1);
            in = connectedTo(name);
        }
    }
    ALOGI("netplay network: join of %s: %s", name.c_str(), in ? "in" : "not reached");
    {
        std::lock_guard<std::mutex> lock(sMu);
        sJoinedName = name;   // (forgotten on the way back whether the join worked or not)
        sJoinedDirect = direct;
        __system_property_set(kAwayProp, "1");
    }
    if (!in) {
        // back to the network the console was on
        sState = State::Failed;
        return;
    }
    sState = State::Joined;
}

void forget(const std::string& name) {
    // the saved network of that name, by its id in the service's list
    const std::string list = run("cmd wifi list-networks");
    size_t at = 0;
    while (at < list.size()) {
        size_t end = list.find('\n', at);
        if (end == std::string::npos) end = list.size();
        const std::string line = list.substr(at, end - at);
        if (line.find(name) != std::string::npos) {
            const int id = atoi(line.c_str());
            run("cmd wifi forget-network " + std::to_string(id));
            ALOGI("netplay network: %s forgotten", name.c_str());
            return;
        }
        at = end + 1;
    }
}

void doRestore() {
    std::string joined;
    bool own, ownDirect, joinedDirect;
    {
        std::lock_guard<std::mutex> lock(sMu);
        joined = sJoinedName;
        own = sOwnUp;
        ownDirect = sOwnDirect;
        joinedDirect = sJoinedDirect;
        sJoinedName.clear();
        sOwnUp = sOwnDirect = sJoinedDirect = false;
    }
    if (ownDirect || joinedDirect) {
        // (the group ends for a host; a client leaves it)
        run("cmd wifip2p remove-group");
        run("cmd wifip2p deinit");
        __system_property_set(kDirectProp, "");
        ALOGI("netplay network: Wi-Fi Direct group left");
    } else if (own) {
        run("cmd wifi stop-softap");
        __system_property_set(kOwnUpProp, "");
        ALOGI("netplay network: own network stopped");
    }
    if (!joined.empty() && !joinedDirect) forget(joined);
    __system_property_set(kAwayProp, "0");
    if (sState.load() != State::Failed) sState = State::Idle;
}

void doScan() {
    run("cmd wifi start-scan");
    sleep(2);
    const std::string list = run("cmd wifi list-scan-results");
    // One network a line: BSSID, frequency, signal, age in seconds, name, flags. The list keeps
    // what earlier scans heard for a while: a console's network heard more than 10 s ago may be
    // long gone (joining one that is takes 20 s to give up), so only fresh ones count.
    std::vector<std::string> names;
    std::vector<int> freqs;
    size_t line = 0;
    while (line < list.size()) {
        size_t next = list.find('\n', line);
        if (next == std::string::npos) next = list.size();
        char bssid[40] = {}, signal[40] = {}, name[64] = {};
        int freq = 0;
        double age = 1e9;
        const std::string row = list.substr(line, next - line);
        if (sscanf(row.c_str(), "%39s %d %39s %lf %63s", bssid, &freq, signal, &age, name) == 5 &&
            age < 10.0 && IsConsoleNetwork(name) && baseName(name) != OwnName() &&
            std::find(names.begin(), names.end(), name) == names.end()) {
            names.push_back(name);
            freqs.push_back(freq);
        }
        line = next + 1;
    }
    ALOGI("netplay network: scan, %d console network(s) heard", (int)names.size());
    std::lock_guard<std::mutex> lock(sMu);
    sFound = names;
    sFoundFreq = freqs;
    sScansDone++;
}

// What a session that ended with the emulator killed left behind: this console's own network
// still up, another console's network still saved and joined.
void doStale() {
    char direct[PROP_VALUE_MAX] = {};
    __system_property_get(kDirectProp, direct);
    if (direct[0] == '1') {
        run("cmd wifip2p init");
        run("cmd wifip2p remove-group");
        run("cmd wifip2p deinit");
        __system_property_set(kDirectProp, "");
        ALOGI("netplay network: Wi-Fi Direct group left by an earlier session ended");
    } else if (run("cmd wifip2p get-connection-info").find("groupFormed: true") != std::string::npos) {
        // (a console's group this one is in with no session of its own: the Wi-Fi service took it
        // into that group again by itself when its owner brought it up anew, seen once after an
        // emulator was killed while in it. Its one radio then served the group and lost its router.)
        run("cmd wifip2p remove-group");
        run("cmd wifip2p deinit");
        ALOGI("netplay network: a Wi-Fi Direct group this console was left in, left");
    }
    char up[PROP_VALUE_MAX] = {};
    __system_property_get(kOwnUpProp, up);
    if (up[0] == '1') {
        run("cmd wifi stop-softap");
        __system_property_set(kOwnUpProp, "");
        ALOGI("netplay network: own network left up by an earlier session stopped");
    }
    for (int i = 0; i < 4; i++) {
        const std::string list = run("cmd wifi list-networks");
        const size_t at = list.find(kPrefix);
        if (at == std::string::npos) break;
        size_t end = at;
        while (end < list.size() && !isspace((unsigned char)list[end])) end++;
        forget(list.substr(at, end - at));
        ALOGI("netplay network: a console's network left saved by an earlier session forgotten");
    }
    __system_property_set(kAwayProp, "0");
}

void worker() {
    for (;;) {
        std::string job;
        {
            std::unique_lock<std::mutex> lock(sMu);
            // (a second between scans while one is wanted: a console's network that just came up
            // is found within a scan or two; otherwise only the jobs wake the thread)
            sCv.wait_for(lock, std::chrono::seconds(sScan.load() ? 1 : 4), [] { return !sWork.empty(); });
            if (!sWork.empty()) {
                job = sWork.front();
                sWork.pop_front();
            }
        }
        if (job == "router") {
            const std::string st = run("cmd wifi status");
            const size_t at = st.find("Wifi is connected to \"");
            sOnRouter = at != std::string::npos &&
                        st.compare(at + 22, sizeof(kPrefix) - 1, kPrefix) != 0;
            const size_t f = st.find("Frequency: ");
            sRouterMhz = (sOnRouter.load() && f != std::string::npos) ? atoi(st.c_str() + f + 11) : 0;
        } else
        if (job == "stale") {
            doStale();
        } else
        if (job == "host") doHost(false);
        else if (job == "host-direct") doHost(true);
        else if (job.compare(0, 5, "join ") == 0) doJoin(job.substr(5), false);
        else if (job.compare(0, 11, "join-plain ") == 0) doJoin(job.substr(11), true);
        else if (job == "restore") doRestore();
        else if (sScan.load() && (sState.load() == State::Idle || sState.load() == State::Hosting)) doScan();
        // (the network joined, looked at every few seconds while nothing else is to be done)
        if (job.empty() && sState.load() == State::Joined && nowMs() - sJoinCheckMs > 4000) {
            sJoinCheckMs = nowMs();
            doCheckJoined();
        }
        if (!job.empty()) sPending--;
    }
}

void post(const std::string& job) {
    std::lock_guard<std::mutex> lock(sMu);
    if (!sThreadUp) {
        sThreadUp = true;
        std::thread(worker).detach();
    }
    sPending++;
    sWork.push_back(job);
    sCv.notify_one();
}

} // namespace

std::string OwnName() {
    char serial[PROP_VALUE_MAX] = {};
    __system_property_get("ro.serialno", serial);
    const size_t n = strlen(serial);
    return std::string(kPrefix) + (n >= 4 ? serial + n - 4 : "0000");
}

std::string ConsoleOf(const std::string& name) {
    return baseName(name);
}

bool IsConsoleNetwork(const std::string& name) {
    return baseName(name).compare(0, sizeof(kPrefix) - 1, kPrefix) == 0;
}

void StartHosting(bool directOnly) {
    if (sState.load() != State::Idle) return;
    sState = State::Starting;
    post(directOnly ? "host-direct" : "host");
}

void Join(const std::string& name) {
    if (sState.load() != State::Idle || !IsConsoleNetwork(name)) return;
    sState = State::Joining;
    post("join " + name);
}

void JoinAt(const std::string& name, int mhz) {
    if (sState.load() != State::Idle || !IsConsoleNetwork(name)) return;
    {
        std::lock_guard<std::mutex> lock(sMu);
        sToldFreq[name] = mhz;
    }
    sState = State::Joining;
    post("join-plain " + name);
}

std::string OwnDirectName() {
    return kDirect + OwnName();
}

void Switch(const std::string& name) {
    if (!IsConsoleNetwork(name)) return;
    const State s = sState.load();
    if (s != State::Hosting && s != State::Idle) return;
    sState = State::Joining;
    post("restore");
    post("join " + name);
}


void Restore() {
    bool need;
    {
        std::lock_guard<std::mutex> lock(sMu);
        need = sOwnUp || !sJoinedName.empty();
    }
    if (need) post("restore");
}

void RestoreNow() {
    Restore();
    for (int i = 0; i < 150 && sPending.load() > 0; i++) usleep(100 * 1000);
}

void ForgetStale() {
    post("stale");
}

void StartOver() {
    // (the jobs posted by the run that ended, its restore among them, done first: they act on
    // the state below)
    for (int i = 0; i < 150 && sPending.load() > 0; i++) usleep(100 * 1000);
    std::lock_guard<std::mutex> lock(sMu);
    sWork.clear();
    sPending = 0;
    sScan = false;
    sFound.clear();
    sFoundFreq.clear();
    sJoinedName.clear();
    sJoinedDirect = sOwnDirect = sOwnUp = false;
    sState = State::Idle;
    sOnRouter = true;
    sRouterAskedMs = 0;
}

void RestoreAfterKill() {
    doStale();
}

void Scan(bool on) {
    const bool was = sScan.exchange(on);
    if (on) {
        std::lock_guard<std::mutex> lock(sMu);
        if (!was) sScansDone = 0;
        if (!sThreadUp) {
            sThreadUp = true;
            std::thread(worker).detach();
        }
        // (the first scan at once, not after the thread's idle wait)
        sCv.notify_one();
    } else {
        std::lock_guard<std::mutex> lock(sMu);
        sFound.clear();
    }
}

int FoundMhz(const std::string& name) {
    std::lock_guard<std::mutex> lock(sMu);
    for (size_t i = 0; i < sFound.size() && i < sFoundFreq.size(); i++) {
        if (sFound[i] == name) return sFoundFreq[i];
    }
    return 0;
}

int RouterMhz() {
    return sRouterMhz.load();
}

int AirChannelMhz() {
    return kAirChannelMhz;
}

int ScansDone() {
    return sScansDone.load();
}

std::vector<std::string> Found() {
    std::lock_guard<std::mutex> lock(sMu);
    return sFound;
}

State GetState() {
    const State s = sState.load();
    if (s == State::Failed) sState = State::Idle;   // (read once)
    return s;
}

bool OnRouter() {
    char t[PROP_VALUE_MAX] = {};
    __system_property_get("sys.gammaos.melonds_nano.net_air_test", t);
    if (t[0] == '1') return false;
    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now().time_since_epoch()).count();
    if (now - sRouterAskedMs.load() > 4000) {
        sRouterAskedMs = now;
        post("router");
    }
    return sOnRouter.load();
}

} // namespace MelonNano::NetLink
