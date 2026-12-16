#include "SwapBoost.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <string>
#include <vector>

#include <cutils/properties.h>
#include <log/log.h>

#undef LOG_TAG
#define LOG_TAG "azahar-nano"

namespace azahar_nano::swapboost {

namespace {

constexpr const char* kNumberProp = "sys.gammaos.azahar_nano.swap_boost";
constexpr const char* kRestoreProp = "sys.gammaos.azahar_nano.swap_restore";
constexpr const char* kControl = "/sys/class/zram-control";

// (the platform headers here have no sys/swap.h: the two calls and the priority flag as the
// kernel defines them)
constexpr int kSwapFlagPrefer = 0x8000;
constexpr int kSwapFlagPrioMask = 0x7fff;
int swapOn(const char* path, int flags) { return static_cast<int>(syscall(__NR_swapon, path, flags)); }
int swapOff(const char* path) { return static_cast<int>(syscall(__NR_swapoff, path)); }

std::string readText(const std::string& path) {
    std::string out;
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return out;
    char buf[4096];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) out.append(buf, static_cast<size_t>(n));
    close(fd);
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
    return out;
}

bool writeText(const std::string& path, const std::string& value) {
    const int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const ssize_t n = write(fd, value.data(), value.size());
    close(fd);
    return n == static_cast<ssize_t>(value.size());
}

std::string blockNode(int number) { return "/dev/block/zram" + std::to_string(number); }
std::string sysNode(int number) { return "/sys/block/zram" + std::to_string(number); }

// The device's line in /proc/swaps: whether it is a swap device now, and at which priority.
bool swapLine(const std::string& node, int* priority) {
    FILE* f = fopen("/proc/swaps", "re");
    if (!f) return false;
    char line[512];
    bool found = false;
    while (fgets(line, sizeof(line), f)) {
        char name[256] = {}, type[32] = {};
        long long size = 0, used = 0;
        int prio = 0;
        if (sscanf(line, "%255s %31s %lld %lld %d", name, type, &size, &used, &prio) != 5) continue;
        if (node != name) continue;
        found = true;
        if (priority) *priority = prio;
        break;
    }
    fclose(f);
    return found;
}

// "lzo [lz4] zstd" -> "lz4"
std::string activeCompressor(const std::string& list) {
    const size_t a = list.find('[');
    const size_t b = list.find(']');
    if (a == std::string::npos || b == std::string::npos || b <= a + 1) return "";
    return list.substr(a + 1, b - a - 1);
}

// A version 1 swap header on an empty device (what mkswap writes): the first page with the
// page count at 1028 and the signature in its last ten bytes.
bool writeSwapHeader(const std::string& node, uint64_t bytes) {
    const long page = sysconf(_SC_PAGESIZE);
    if (page < 4096 || bytes < static_cast<uint64_t>(page) * 16) return false;
    std::vector<uint8_t> head(static_cast<size_t>(page), 0);
    const uint32_t version = 1;
    const uint64_t pages = bytes / static_cast<uint64_t>(page);
    const uint32_t lastPage = static_cast<uint32_t>(pages > 0xFFFFFFFFull ? 0xFFFFFFFFull : pages) - 1;
    memcpy(head.data() + 1024, &version, 4);
    memcpy(head.data() + 1028, &lastPage, 4);
    memcpy(head.data() + page - 10, "SWAPSPACE2", 10);
    const int fd = open(node.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const ssize_t n = pwrite(fd, head.data(), head.size(), 0);
    const bool ok = n == static_cast<ssize_t>(head.size()) && fsync(fd) == 0;
    close(fd);
    return ok;
}

void removeDevice(int number) {
    if (!writeText(std::string(kControl) + "/hot_remove", std::to_string(number))) {
        ALOGW("swap boost: zram%d not removed: %s", number, strerror(errno));
    }
}

bool wanted() {
    if (!property_get_bool("ro.config.low_ram", false)) return false;
    return property_get_bool("persist.gammaos.azahar_nano.swap_boost", true);
}

} // namespace

void add() {
    if (!wanted()) return;
    // A restore still taking the last game's device away: let it finish, so that this game does
    // not count on a device that is about to go.
    for (int i = 0; i < 50; ++i) {
        char state[PROPERTY_VALUE_MAX] = {};
        property_get("init.svc.azahar-nano-swap-restore", state, "");
        if (strcmp(state, "running") != 0) break;
        usleep(100 * 1000);
    }
    const int left = property_get_int32(kNumberProp, -1);
    if (left > 0 && swapLine(blockNode(left), nullptr)) {
        property_set(kRestoreProp, "1");
        ALOGI("swap boost: zram%d from the last game is used again", left);
        return;
    }
    int priority = 0;
    if (!swapLine(blockNode(0), &priority)) return; // no zram swap on this console: nothing to match
    const std::string size = readText(sysNode(0) + "/disksize");
    const std::string compressor = activeCompressor(readText(sysNode(0) + "/comp_algorithm"));
    const uint64_t bytes = strtoull(size.c_str(), nullptr, 10);
    if (bytes == 0) return;
    const std::string added = readText(std::string(kControl) + "/hot_add");
    if (added.empty()) {
        ALOGW("swap boost: this kernel adds no zram device");
        return;
    }
    const int number = atoi(added.c_str());
    if (number <= 0) return;
    const std::string node = blockNode(number);
    bool ok = compressor.empty() || writeText(sysNode(number) + "/comp_algorithm", compressor);
    ok = ok && writeText(sysNode(number) + "/disksize", size);
    // (ueventd makes the block node a moment after the device appears)
    for (int i = 0; ok && i < 100 && access(node.c_str(), W_OK) != 0; ++i) usleep(20 * 1000);
    ok = ok && writeSwapHeader(node, bytes);
    if (ok) {
        const int flags = priority >= 0
                ? kSwapFlagPrefer | (priority & kSwapFlagPrioMask)
                : 0;
        ok = swapOn(node.c_str(), flags) == 0;
    }
    if (!ok) {
        ALOGW("swap boost: zram%d not set up: %s", number, strerror(errno));
        removeDevice(number);
        return;
    }
    property_set(kNumberProp, std::to_string(number).c_str());
    property_set(kRestoreProp, "1");
    ALOGI("swap boost: zram%d added, %llu MB %s at priority %d", number,
          static_cast<unsigned long long>(bytes >> 20), compressor.c_str(), priority);
}

void restoreAfterExit() {
    property_set(kRestoreProp, "0");
    const int number = property_get_int32(kNumberProp, -1);
    if (number <= 0) return;
    // A game started again meanwhile keeps it.
    char state[PROPERTY_VALUE_MAX] = {};
    property_get("init.svc.azahar-nano", state, "");
    if (!strcmp(state, "running")) {
        property_set(kRestoreProp, "1");
        return;
    }
    const std::string node = blockNode(number);
    if (swapLine(node, nullptr) && swapOff(node.c_str()) != 0) {
        // Not enough room to take its pages back now: it stays for the next game.
        ALOGW("swap boost: zram%d stays: %s", number, strerror(errno));
        return;
    }
    removeDevice(number);
    property_set(kNumberProp, "");
    ALOGI("swap boost: zram%d taken away", number);
}

} // namespace azahar_nano::swapboost
