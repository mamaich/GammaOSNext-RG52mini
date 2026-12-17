#include "GpuBusHold.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <mutex>

#include <cutils/properties.h>
#include <log/log.h>

#undef LOG_TAG
#define LOG_TAG "azahar-nano"

namespace azahar_nano {

namespace {

constexpr const char* kNode = "/sys/class/kgsl/kgsl-3d0/bus_split";
constexpr const char* kRestoreProp = "sys.gammaos.nano.kgsl_bus_split_restore";

std::mutex gMu;                  // hold against hold (the game's threads)
char gFound[16] = {};            // the value found, as written back
size_t gFoundLen = 0;
std::atomic<bool> gHeld{false};
bool gChecked = false, gAbsent = false;

bool writeNode(const char* text, size_t len) {
    const int fd = open(kNode, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool ok = write(fd, text, len) == (ssize_t)len;
    close(fd);
    return ok;
}

} // namespace

void gpuBusHold() {
    std::lock_guard<std::mutex> lk(gMu);
    if (gHeld.load() || gAbsent) return;
    if (!gChecked) {
        gChecked = true;
        char keep[PROPERTY_VALUE_MAX] = {};
        property_get("persist.gammaos.azahar_nano.bus_split", keep, "");
        if (!strcmp(keep, "keep") || access(kNode, F_OK) != 0) {
            gAbsent = true;
            return;
        }
    }
    char buf[16] = {};
    const int fd = open(kNode, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        ALOGW("gpu bus: %s cannot be read: %s", kNode, strerror(errno));
        gAbsent = true;
        return;
    }
    const ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return;
    const int value = atoi(buf);
    if (value == 0) return;   // off already: nothing to put back
    gFoundLen = (size_t)snprintf(gFound, sizeof(gFound), "%d\n", value);
    char v[16] = {};
    snprintf(v, sizeof(v), "%d", value);
    // the home's copy first: a kill right after the write still finds it
    property_set(kRestoreProp, v);
    if (!writeNode("0\n", 2)) {
        ALOGW("gpu bus: %s cannot be written: %s", kNode, strerror(errno));
        property_set(kRestoreProp, "");
        gAbsent = true;
        return;
    }
    gHeld.store(true);
    static bool told = false;
    if (!told) {
        told = true;
        ALOGI("gpu bus: the split bus vote off while the game runs (bus_split %d -> 0)", value);
    }
}

void gpuBusRelease() {
    std::lock_guard<std::mutex> lk(gMu);
    gpuBusReleaseNow();
}

void gpuBusReleaseNow() {
    if (!gHeld.exchange(false)) return;
    writeNode(gFound, gFoundLen);
    property_set(kRestoreProp, "");
}

} // namespace azahar_nano
