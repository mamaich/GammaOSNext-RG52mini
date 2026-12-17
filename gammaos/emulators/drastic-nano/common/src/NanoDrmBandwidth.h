// GammaOS Nano: the display controller's bandwidth requests on the Qualcomm display driver.
//
// On that driver each CRTC carries the controller's memory and bus bandwidth requests as
// properties (core_ab, core_ib, llcc_ab, llcc_ib, dram_ab, dram_ib). The composer rewrites
// them every frame for its own layers. A program that then takes the panels itself keeps
// whatever the composer wrote last, usually a small figure, and the memory bus runs slower
// under everything the GPU draws (measured on the Retroid Pocket Duo Lite: bus clock 880 MHz
// against 1437 MHz, a 3DS game at 86 % against 95 % of full speed).
//
// nano_drm_bandwidth_request() puts the requests back to the figure the driver starts with,
// shared between the CRTCs the program drives (the driver refuses a commit whose CRTCs ask
// for more than its limit together). It is one small atomic commit of CRTC properties only,
// to be made once the program is DRM master, before its flips start (and again whenever its
// panels were just taken). Drivers without these properties are left alone (returns 0).
//
// The newer driver with a shared clock arbiter (a "ubwc_clk" CRTC property, the regular Retroid
// Pocket Duo) counts more than the bandwidth: once a program sets any of the requests above, the
// CRTC's clock request is no longer the driver's own "whatever the controller can do" vote but
// the figures in its properties, and the arbiter adds up the ubwc_clk of every lit CRTC against
// the controller's top clock. ubwc_clk starts at that top clock (660 MHz there), so two lit
// panels asked for twice what the controller has: the first commit of a panel that had gone
// idle (a still bottom screen) was refused for good ("failed performance check", E2BIG), its
// picture froze, its plane could not even be taken off it, and the next program found the panel
// in a state it could not take over. The clock request is therefore set in the same commit:
// ubwc_clk 0, so the clock is asked for by core_clk alone, which the arbiter takes as a maximum
// over the CRTCs and never adds up: what the driver votes for a CRTC nobody steers.
//
// Plain C, raw ioctls, no libdrm: usable from every presenter.
#pragma once

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#if __has_include(<drm/drm.h>)
#include <drm/drm.h>
#include <drm/drm_mode.h>
#else
#include <drm.h>
#include <drm_mode.h>
#endif

// The driver's own start-up request, kB/s (its max_bw_high on the SM6115 / SM6125 family).
#define NANO_DRM_BANDWIDTH_DEFAULT_KBPS 4100000ULL

// Returns the number of properties set (0: none exist or total_kbps is 0), or -errno when the
// commit was refused.
static inline int nano_drm_bandwidth_request(int fd, const uint32_t* crtc_ids, int crtc_count,
                                             uint64_t total_kbps) {
    // The bandwidth requests take a share of total_kbps each; the arbiter's added-up clock
    // request (where the driver has one) is set to 0, see above.
    static const char* const kNames[] = {"core_ab", "core_ib", "llcc_ab", "llcc_ib",
                                         "dram_ab", "dram_ib", "ubwc_clk"};
    enum { kMaxCrtcs = 4, kPerCrtc = 7, kMaxProps = 96, kClockName = 6 };
    uint32_t objs[kMaxCrtcs];
    uint32_t counts[kMaxCrtcs];
    uint32_t props[kMaxCrtcs * kPerCrtc];
    uint64_t values[kMaxCrtcs * kPerCrtc];
    uint32_t nobjs = 0, nprops = 0;
    if (fd < 0 || !crtc_ids || crtc_count <= 0 || total_kbps == 0) return 0;
    if (crtc_count > kMaxCrtcs) crtc_count = kMaxCrtcs;
    const uint64_t share = total_kbps * 1000ULL / (uint64_t)crtc_count;
    for (int c = 0; c < crtc_count; c++) {
        uint32_t ids[kMaxProps];
        uint64_t vals[kMaxProps];
        struct drm_mode_obj_get_properties gp;
        memset(&gp, 0, sizeof(gp));
        gp.obj_id = crtc_ids[c];
        gp.obj_type = DRM_MODE_OBJECT_CRTC;
        gp.count_props = kMaxProps;
        gp.props_ptr = (uint64_t)(uintptr_t)ids;
        gp.prop_values_ptr = (uint64_t)(uintptr_t)vals;
        if (ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &gp) != 0) continue;
        uint32_t have = gp.count_props < kMaxProps ? gp.count_props : kMaxProps;
        uint32_t found = 0;
        for (uint32_t i = 0; i < have && found < kPerCrtc; i++) {
            struct drm_mode_get_property info;
            memset(&info, 0, sizeof(info));
            info.prop_id = ids[i];
            if (ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &info) != 0) continue;
            for (unsigned n = 0; n < sizeof(kNames) / sizeof(kNames[0]); n++) {
                if (strncmp(info.name, kNames[n], DRM_PROP_NAME_LEN) != 0) continue;
                props[nprops] = ids[i];
                values[nprops] = n == kClockName ? 0 : share;
                nprops++;
                found++;
                break;
            }
        }
        if (found) {
            objs[nobjs] = crtc_ids[c];
            counts[nobjs] = found;
            nobjs++;
        }
    }
    if (!nprops) return 0;
    // A presenter that sets its mode the legacy way may not have asked for atomic commits yet;
    // without the capability the commit below is refused as an invalid argument.
    {
        struct drm_set_client_cap cap;
        memset(&cap, 0, sizeof(cap));
        cap.capability = DRM_CLIENT_CAP_UNIVERSAL_PLANES;
        cap.value = 1;
        ioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap);
        cap.capability = DRM_CLIENT_CAP_ATOMIC;
        cap.value = 1;
        ioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap);
    }
    struct drm_mode_atomic req;
    memset(&req, 0, sizeof(req));
    req.count_objs = nobjs;
    req.objs_ptr = (uint64_t)(uintptr_t)objs;
    req.count_props_ptr = (uint64_t)(uintptr_t)counts;
    req.props_ptr = (uint64_t)(uintptr_t)props;
    req.prop_values_ptr = (uint64_t)(uintptr_t)values;
    // A flip still pending on one of the CRTCs makes the commit busy for a moment.
    for (int attempt = 0; attempt < 8; attempt++) {
        if (ioctl(fd, DRM_IOCTL_MODE_ATOMIC, &req) == 0) return (int)nprops;
        if (errno != EBUSY && errno != EINTR && errno != EAGAIN) break;
        usleep(4000);
    }
    return -errno;
}
