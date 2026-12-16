/*
 * Copyright (C) 2026 GammaOS
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Whether this console is registered, for every nano program. Header-only.
//
// The home (gammaos-nano, NanoLicense.cpp) is the only program that checks a license. It
// publishes its verdict for the running boot in a system property; the other programs call
// nano_license::registered() and draw the "unregistered device" badge when it says no. The
// verdict is tied to this boot's id, so a value copied from another boot or console says no.

#pragma once

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>

#include <string>

namespace nano_license {

constexpr const char* kVerdictProp = "sys.gammaos.nano.reg";
// init's own record of the home service: "running" while the home is up.
constexpr const char* kHomeServiceProp = "init.svc.gammaos-nano";
// How many readings in a row (one a second) the verdict may be empty beside a running home
// before that counts as "not registered".
constexpr int kEmptyVerdictGrace = 3;

// SHA-256 (FIPS 180-4), written out here so the programs built with the plain NDK need no
// crypto library for the verdict and the hardware id.
struct Sha256 {
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                     0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    uint8_t block[64];
    size_t fill = 0;
    uint64_t total = 0;

    static uint32_t ror(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }

    void compress() {
        static const uint32_t K[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)block[i * 4] << 24 | (uint32_t)block[i * 4 + 1] << 16 |
                   (uint32_t)block[i * 4 + 2] << 8 | block[i * 4 + 3];
        for (int i = 16; i < 64; i++) {
            const uint32_t lo = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t hi = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + lo + w[i - 7] + hi;
        }
        uint32_t v[8];
        memcpy(v, h, sizeof(v));
        for (int i = 0; i < 64; i++) {
            const uint32_t pick = (v[4] & v[5]) ^ (~v[4] & v[6]);
            const uint32_t most = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
            const uint32_t t1 = v[7] + (ror(v[4], 6) ^ ror(v[4], 11) ^ ror(v[4], 25)) + pick + K[i] + w[i];
            const uint32_t t2 = (ror(v[0], 2) ^ ror(v[0], 13) ^ ror(v[0], 22)) + most;
            for (int j = 7; j > 0; j--) v[j] = v[j - 1];
            v[4] += t1;
            v[0] = t1 + t2;
        }
        for (int i = 0; i < 8; i++) h[i] += v[i];
    }

    void add(const void* data, size_t len) {
        const uint8_t* p = (const uint8_t*)data;
        total += len;
        while (len > 0) {
            const size_t take = len < 64 - fill ? len : 64 - fill;
            memcpy(block + fill, p, take);
            fill += take; p += take; len -= take;
            if (fill == 64) { compress(); fill = 0; }
        }
    }

    void finish(uint8_t out[32]) {
        const uint64_t bits = total * 8;
        const uint8_t one = 0x80, zero = 0;
        add(&one, 1);
        while (fill != 56) add(&zero, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
        add(len, 8);
        for (int i = 0; i < 8; i++) {
            out[i * 4] = (uint8_t)(h[i] >> 24); out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
            out[i * 4 + 2] = (uint8_t)(h[i] >> 8); out[i * 4 + 3] = (uint8_t)h[i];
        }
    }
};

inline void sha256(const std::string& text, uint8_t out[32]) {
    Sha256 s;
    s.add(text.data(), text.size());
    s.finish(out);
}

// The verdict property's value for "registered" on this boot.
inline std::string verdictFor(bool registered) {
    if (!registered) return "0";
    char boot[64] = {0};
    if (FILE* f = fopen("/proc/sys/kernel/random/boot_id", "r")) {
        if (!fgets(boot, sizeof(boot), f)) boot[0] = 0;
        fclose(f);
    }
    uint8_t d[32];
    sha256(std::string("gammaos-nano-reg1\n") + boot, d);
    char hex[25];
    for (int i = 0; i < 12; i++) snprintf(hex + i * 2, 3, "%02x", d[i]);
    return hex;
}

// What one reading of the verdict means. value: the verdict property; expected: verdictFor(true);
// homeRunning: whether the home service is up; emptyRun: how many readings in a row were empty
// beside a running home, kept by the caller between readings.
//
// An empty verdict counts as registered only while it can be honest: the home is not running
// (a program started on its own), or it has only just started and not decided yet. The home
// publishes its verdict as it starts and puts it back when it is changed, so a verdict that
// stays empty beside a running home was emptied by hand, and that says no.
inline bool verdictSaysRegistered(const char* value, const std::string& expected, bool homeRunning,
                                  int* emptyRun) {
    if (value[0] != 0) {
        *emptyRun = 0;
        return expected == value;
    }
    if (!homeRunning) {
        *emptyRun = 0;
        return true;
    }
    if (*emptyRun < kEmptyVerdictGrace) ++*emptyRun;
    return *emptyRun < kEmptyVerdictGrace;
}

// True when the home has found this console registered. Cheap enough to call every frame: the
// properties are read again at most once a second.
// GammaOS Next for RG52 Mini: the home there checks no license and publishes no verdict (its
// sources are the last open ones), so no program has a badge to show.
constexpr bool kNoLicenseCheck = true;

inline bool registered() {
    if (kNoLicenseCheck) return true;
    static time_t last = 0;
    static bool verdict = true;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (last != 0 && now.tv_sec == last) return verdict;
    last = now.tv_sec ? now.tv_sec : 1;
    char v[PROP_VALUE_MAX] = {0};
    __system_property_get(kVerdictProp, v);
    // (the boot id does not change while the program runs: worked out once, not every second)
    static const std::string expected = verdictFor(true);
    static int emptyRun = 0;
    bool homeRunning = false;
    if (v[0] == 0) {                 // the usual reading has a verdict and costs one property
        char svc[PROP_VALUE_MAX] = {0};
        __system_property_get(kHomeServiceProp, svc);
        homeRunning = strcmp(svc, "running") == 0;
    }
    verdict = verdictSaysRegistered(v, expected, homeRunning, &emptyRun);
    return verdict;
}

// The badge's words, and its colours in turn (the home and every emulator show the same).
constexpr const char* kBadgeText = "UNREGISTERED DEVICE";
constexpr float kBadgeColours[][3] = {
    {1.00f, 1.00f, 1.00f}, {0.45f, 0.85f, 1.00f}, {1.00f, 0.55f, 0.75f}, {0.60f, 1.00f, 0.60f},
    {1.00f, 0.85f, 0.35f}, {0.80f, 0.65f, 1.00f}, {1.00f, 0.60f, 0.35f}};
constexpr int kBadgeColourCount = sizeof(kBadgeColours) / sizeof(kBadgeColours[0]);

// Where the badge is on a panel at time t (seconds): it drifts in a straight line and turns at
// the edges, so on two panels started at the same time it never rests in one place. w and h
// are the panel's size, bw and bh the badge's; the result is the badge's top left corner.
// turns counts the edges it has touched so far (a program may change its colour on each).
inline void badgePosition(double t, float w, float h, float bw, float bh, float* x, float* y,
                          int* turns = nullptr) {
    const float roomX = w > bw ? w - bw : 0.0f, roomY = h > bh ? h - bh : 0.0f;
    const float speed = (w < h ? w : h) * 0.11f;        // a panel edge in about nine seconds
    auto fold = [](double travelled, float room) {       // back and forth between 0 and room
        if (room <= 0.0f) return 0.0f;
        const double m = fmod(travelled, 2.0 * room);
        return (float)(m <= room ? m : 2.0 * room - m);
    };
    const double goneX = t * speed + roomX * 0.31, goneY = t * speed * 0.74 + roomY * 0.57;
    *x = fold(goneX, roomX);
    *y = fold(goneY, roomY);
    if (turns) *turns = (roomX > 0.0f ? (int)(goneX / roomX) : 0) + (roomY > 0.0f ? (int)(goneY / roomY) : 0);
}

}  // namespace nano_license
