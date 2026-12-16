// Copyright 2026 GammaOS
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <atomic>
#include <cstdint>

#ifdef ANDROID
#include <unistd.h>
#include <sys/system_properties.h>
#endif

namespace Common::GammaOS {

/// When the last save state finished loading (steady clock, nanoseconds; 0 before any): the
/// first seconds after a load are when the GPU is furthest behind (everything it draws is new
/// to it), and the presentation treats them apart (vk_present_window.cpp).
inline std::atomic<long long> g_state_loaded_ns{0};

/// True on the Mali devices (no Adreno kgsl node, a Mali kbase node): the RG DS family. The
/// emulation thread tweaks below default on there only, so the Adreno devices keep the
/// behaviour they were validated with until a property turns a tweak on for them too.
inline bool IsMaliDevice() {
#ifdef ANDROID
    static const bool mali =
        access("/sys/class/kgsl/kgsl-3d0", F_OK) != 0 && access("/dev/mali0", F_OK) == 0;
    return mali;
#else
    return false;
#endif
}

/// Physical RAM in MiB (0 when unknown, off Android).
inline uint64_t PhysicalRamMiB() {
#ifdef ANDROID
    static const uint64_t mib = [] {
        const long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGESIZE);
        return pages > 0 && page > 0 ? (uint64_t)pages * (uint64_t)page / (1024 * 1024) : 0;
    }();
    return mib;
#else
    return 0;
#endif
}

/// The size of a big renderer buffer that lives in memory the GPU driver commits and pins at
/// creation. On the unified memory Mali devices every host visible Vulkan buffer is ordinary RAM
/// the kernel can neither swap nor reclaim, and the renderer created about 590 MiB of them at
/// once (a 512 MiB texture upload ring among them): on a 1 GiB device (the RG DS Plus) the
/// kernel locked up within a second of a game starting and the watchdog reset the device.
/// `full` is the size for 3 GiB and up, halved per step below: 1/8 under 1.5 GiB, 1/4 under
/// 2.5 GiB. Never below `floor`. persist.gammaos.azahar_nano.big_buffers=0 keeps `full`.
inline uint64_t RamScaledBufferSize(uint64_t full, uint64_t floor) {
#ifdef ANDROID
    char v[PROP_VALUE_MAX] = {};
    __system_property_get("persist.gammaos.azahar_nano.big_buffers", v);
    if (v[0] == '0') {
        return full;
    }
#endif
    const uint64_t ram = PhysicalRamMiB();
    uint64_t size = full;
    if (ram != 0 && ram < 1536) {
        size = full / 8;
    } else if (ram != 0 && ram < 2560) {
        size = full / 4;
    }
    return size < floor ? floor : size;
}

/// The size of a renderer buffer or memory block that the driver pins: `low` under 1.5 GiB of RAM,
/// `normal` otherwise (and with persist.gammaos.azahar_nano.big_buffers=0). On the 1 GiB RG DS Plus
/// every MiB pinned for the GPU is a MiB the game's own memory then has to find in swap.
inline uint64_t LowRamBufferSize(uint64_t normal, uint64_t low) {
#ifdef ANDROID
    char v[PROP_VALUE_MAX] = {};
    __system_property_get("persist.gammaos.azahar_nano.big_buffers", v);
    if (v[0] == '0') {
        return normal;
    }
#endif
    const uint64_t ram = PhysicalRamMiB();
    return ram != 0 && ram < 1536 ? low : normal;
}

/// An emulation thread tweak: the property (persist.gammaos.azahar_nano.<name>) set to 1 turns it
/// on, 0 turns it off, unset leaves it on for the Mali devices only (off everywhere when
/// mali_default is false). Callers read it once and keep the result in a static.
inline bool TweakEnabled(const char* property, bool mali_default = true) {
#ifdef ANDROID
    char v[PROP_VALUE_MAX] = {};
    __system_property_get(property, v);
    if (v[0] == '1') {
        return true;
    }
    if (v[0] == '0') {
        return false;
    }
#endif
    return mali_default && IsMaliDevice();
}

/// The real-time priority of the emulation thread (persist.gammaos.azahar_nano.emu_rt: 0 off,
/// 1 on at priority 2, 2 to 9 that priority; unset: 2 on the Mali devices, off elsewhere).
/// 0 means a normal thread.
inline int EmuRtPriority() {
#ifdef ANDROID
    char v[PROP_VALUE_MAX] = {};
    __system_property_get("persist.gammaos.azahar_nano.emu_rt", v);
    if (v[0] >= '2' && v[0] <= '9') {
        return v[0] - '0';
    }
    if (v[0] == '1') {
        return 2;
    }
    if (v[0] == '0') {
        return 0;
    }
    return IsMaliDevice() ? 2 : 0;
#else
    return 0;
#endif
}

} // namespace Common::GammaOS
