/*
    Copyright 2016-2026 melonDS team, GammaOS

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#include "DrmScanout.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <string>

#include <linux/sync_file.h>

#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>

#include <android/log.h>
#include "NanoProps.h"
#include "NanoDrmBandwidth.h"

namespace MelonNano
{

int64_t NowUs()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

namespace
{

constexpr uint32_t kFormat = DRM_FORMAT_ABGR8888;  // VK_FORMAT_R8G8B8A8_UNORM byte order

// CPU time of the calling thread, us: what a commit spent on the CPU in the
// kernel (the vblank wait sleeps and is not in it; a busy wait for a frame
// start is)
int64_t ThreadCpuUs()
{
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

// the paired write check (see DrmScanout::PairCheck): how far before the
// vblank its commit goes (inside the last eighth of the frame, where a port by
// port write waits for the first port's frame start, and well clear of a
// commit's usual 0.3 ms), and what its CPU time says
constexpr int64_t kPairCheckLeadUs = 1500;
constexpr int64_t kPairCheckMinUs = 1000, kPairCheckMaxUs = 2000;   // the distance it must really have had
constexpr int64_t kPairOneWriteUs = 750;       // below: one write
constexpr int64_t kPairSpinUs = 1000;          // from here: it waited for a frame start
constexpr int kPairMaxTries = 4;
constexpr int kPairBusyMax = 120;              // loop passes with a frame always waiting before the check goes first anyway
constexpr int64_t kPairGapUs = 500000;         // a pause in the commits this long may have had the CRTCs off: check again
constexpr int kPairHoldPadUs = 150, kPairHoldMinUs = 400;
// how long Init asks for DRM master where commits need it and another client has it
constexpr int64_t kMasterWaitUs = 5000000;
// Two panels whose modes refresh at rates this far apart (relative) run from clocks of
// their own: their vblanks drift past each other (the Duo Lite's DSI and DP: 59.999 and
// 59.976 Hz), so no commit can latch both on one vblank and a pair of flips a vblank apart
// says nothing about the commit's timing
constexpr double kFreeRunRel = 1e-4;
// the DS's frame rate (33.513982 MHz, 6 x 355 cycles a line, 263 lines) and how far a panel's
// rate may be from a whole multiple of it for each DS frame to be held that many refreshes
// (the regular Duo's 120 Hz: 2 x 59.89 measured, 0.1 % off; the pacer already runs a DS frame
// per vblank on 60 Hz panels the same 0.1 to 0.3 % away from the DS rate)
constexpr double kDsFrameHz = 33513982.0 / (6.0 * 355.0 * 263.0);
constexpr double kStrideTolerance = 0.02;

int Ioctl(int fd, unsigned long req, void* arg)
{
    int ret;
    do
    {
        ret = ioctl(fd, req, arg);
    } while (ret == -1 && (errno == EINTR || errno == EAGAIN));
    return ret;
}

bool IsArmAfbc(uint64_t mod)
{
    return (mod >> 56) == DRM_FORMAT_MOD_VENDOR_ARM && mod != DRM_FORMAT_MOD_INVALID;
}

struct ObjProps
{
    std::vector<uint32_t> Ids;
    std::vector<uint64_t> Values;
};

bool GetObjProps(int fd, uint32_t obj, uint32_t type, ObjProps& out)
{
    drm_mode_obj_get_properties gp {};
    gp.obj_id = obj;
    gp.obj_type = type;
    if (Ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &gp) != 0)
        return false;
    out.Ids.resize(gp.count_props);
    out.Values.resize(gp.count_props);
    if (!gp.count_props)
        return true;
    gp.props_ptr = (uint64_t)(uintptr_t)out.Ids.data();
    gp.prop_values_ptr = (uint64_t)(uintptr_t)out.Values.data();
    return Ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &gp) == 0;
}

// id of the property `name` on the object (0 if missing), its value in *val
uint32_t FindProp(int fd, uint32_t obj, uint32_t type, const char* name, uint64_t* val = nullptr)
{
    ObjProps props;
    if (!GetObjProps(fd, obj, type, props))
        return 0;
    for (size_t i = 0; i < props.Ids.size(); i++)
    {
        drm_mode_get_property p {};
        p.prop_id = props.Ids[i];
        if (Ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &p) != 0)
            continue;
        if (!strcmp(p.name, name))
        {
            if (val) *val = props.Values[i];
            return props.Ids[i];
        }
    }
    return 0;
}

// the bounds of a range property (false: not a range, or not readable)
bool RangeBounds(int fd, uint32_t prop, uint64_t& lo, uint64_t& hi)
{
    drm_mode_get_property p {};
    p.prop_id = prop;
    if (Ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &p) != 0)
        return false;
    if (!(p.flags & DRM_MODE_PROP_RANGE) || p.count_values < 2)
        return false;
    std::vector<uint64_t> values(p.count_values);
    p.count_enum_blobs = 0;
    p.values_ptr = (uint64_t)(uintptr_t)values.data();
    if (Ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &p) != 0)
        return false;
    lo = values[0];
    hi = values[1];
    return true;
}

bool FindEnumValue(int fd, uint32_t prop, const char* entry, uint64_t* out)
{
    drm_mode_get_property p {};
    p.prop_id = prop;
    if (Ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &p) != 0)
        return false;
    if (!p.count_enum_blobs)
        return false;
    std::vector<drm_mode_property_enum> enums(p.count_enum_blobs);
    std::vector<uint64_t> values(p.count_values);
    p.enum_blob_ptr = (uint64_t)(uintptr_t)enums.data();
    p.values_ptr = (uint64_t)(uintptr_t)values.data();
    if (Ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &p) != 0)
        return false;
    for (const drm_mode_property_enum& e : enums)
    {
        if (!strcmp(e.name, entry))
        {
            *out = e.value;
            return true;
        }
    }
    return false;
}

// the modifiers the plane takes for `format`, from its IN_FORMATS blob
std::vector<uint64_t> PlaneModifiers(int fd, uint32_t plane, uint32_t format)
{
    std::vector<uint64_t> mods;
    uint64_t blobId = 0;
    if (!FindProp(fd, plane, DRM_MODE_OBJECT_PLANE, "IN_FORMATS", &blobId) || !blobId)
        return mods;
    drm_mode_get_blob gb {};
    gb.blob_id = (uint32_t)blobId;
    if (Ioctl(fd, DRM_IOCTL_MODE_GETPROPBLOB, &gb) != 0 || !gb.length)
        return mods;
    std::vector<uint8_t> data(gb.length);
    gb.data = (uint64_t)(uintptr_t)data.data();
    if (Ioctl(fd, DRM_IOCTL_MODE_GETPROPBLOB, &gb) != 0)
        return mods;
    if (data.size() < sizeof(drm_format_modifier_blob))
        return mods;
    const drm_format_modifier_blob* hdr = (const drm_format_modifier_blob*)data.data();
    if (hdr->formats_offset + (size_t)hdr->count_formats * 4 > data.size() ||
        hdr->modifiers_offset + (size_t)hdr->count_modifiers * sizeof(drm_format_modifier) > data.size())
        return mods;
    const uint32_t* formats = (const uint32_t*)(data.data() + hdr->formats_offset);
    const drm_format_modifier* m = (const drm_format_modifier*)(data.data() + hdr->modifiers_offset);
    int fmtIndex = -1;
    for (uint32_t i = 0; i < hdr->count_formats; i++)
        if (formats[i] == format) { fmtIndex = (int)i; break; }
    if (fmtIndex < 0)
        return mods;
    for (uint32_t i = 0; i < hdr->count_modifiers; i++)
    {
        if (fmtIndex < (int)m[i].offset || fmtIndex >= (int)m[i].offset + 64)
            continue;
        if ((m[i].formats >> (fmtIndex - m[i].offset)) & 1)
            mods.push_back(m[i].modifier);
    }
    return mods;
}

int MountDegrees(int port)
{
    auto toDeg = [](const std::string& s) -> int
    {
        if (s == "ORIENTATION_90" || s == "90") return 90;
        if (s == "ORIENTATION_180" || s == "180") return 180;
        if (s == "ORIENTATION_270" || s == "270") return 270;
        return 0;
    };
    // same reading as NanoMenuDrm drmPanelMountRotationDeg / azahar-nano panelMountDeg:
    // port 0 is SurfaceFlinger's primary, the others persist.gsf.rot.<port>
    std::string v;
    if (port <= 0)
    {
        v = GetProp("ro.surface_flinger.primary_display_orientation");
        // RG52 Mini: the panel is an ORIENTATION_90 install like the Duo Lite's top panel, but
        // it sits the other way round in the case: the picture came out upside down. The device
        // says so (ro.gammaos.azahar_nano.top_turn=180, read by azahar-nano for the same panel);
        // persist.gammaos.melonds_nano.mount_turn overrides it for tests
        std::string turn = GetProp("persist.gammaos.melonds_nano.mount_turn");
        if (turn.empty())
            turn = GetProp("ro.gammaos.azahar_nano.top_turn");
        if (atoi(turn.c_str()) == 180)
        {
            const int base = toDeg(v);
            return (base + 180) % 360;
        }
    }
    else
    {
        v = GetProp("persist.gsf.rot." + std::to_string(port));
        if (v.empty())
            v = GetProp("persist.gsf.sec_rot");
    }
    return toDeg(v);
}

const char* ConnTypeName(uint32_t t)
{
    switch (t)
    {
        case DRM_MODE_CONNECTOR_DSI: return "DSI";
        case DRM_MODE_CONNECTOR_eDP: return "eDP";
        case DRM_MODE_CONNECTOR_DisplayPort: return "DP";
        case DRM_MODE_CONNECTOR_HDMIA: return "HDMI-A";
        case DRM_MODE_CONNECTOR_LVDS: return "LVDS";
        case DRM_MODE_CONNECTOR_DPI: return "DPI";
        case DRM_MODE_CONNECTOR_WRITEBACK: return "Writeback";
        default: return "Unknown";
    }
}

// when the GPU signalled the fence, from the sync file (0 when not known)
int64_t FenceSignalUs(int fd)
{
    sync_fence_info fi[4] {};
    sync_file_info info {};
    info.num_fences = 4;
    info.sync_fence_info = (uint64_t)(uintptr_t)fi;
    if (ioctl(fd, SYNC_IOC_FILE_INFO, &info) != 0 || info.status != 1)
        return 0;
    uint64_t ts = 0;
    for (uint32_t i = 0; i < std::min<uint32_t>(info.num_fences, 4); i++)
        ts = std::max<uint64_t>(ts, fi[i].timestamp_ns);
    return ts ? (int64_t)(ts / 1000) : 0;
}

void PrintMasterHolder()
{
    // which client holds master (debugfs, read only)
    FILE* f = fopen("/sys/kernel/debug/dri/0/clients", "r");
    if (!f)
    {
        fprintf(stderr, "drm: (could not read /sys/kernel/debug/dri/0/clients to name the master)\n");
        return;
    }
    fprintf(stderr, "drm: DRM clients:\n");
    char line[256];
    while (fgets(line, sizeof(line), f))
        fprintf(stderr, "drm:   %s", line);
    fclose(f);
}

}

DrmScanout::~DrmScanout()
{
    Shutdown();
}

// The RG DS Plus kernel (rockchip_drm_vop2.c) holds the config done write of
// a CRTC until the last CRTC of the same atomic commit is flushed and writes
// them together, and says so through this parameter. Older kernels write them
// one after the other and hold the second a frame when the first port is in
// the last eighth of its frame, so a commit later than ~2.4 ms before the
// edge shows the panels a frame apart there.
bool DrmScanout::KernelLatchesPairs()
{
    int fd = open("/sys/module/rockchipdrm/parameters/commit_latch_pair", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char c = 0;
    const bool on = read(fd, &c, 1) == 1 && (c == 'Y' || c == 'y' || c == '1');
    close(fd);
    return on;
}

bool DrmScanout::Init(int topIndex, bool allowSmart)
{
    if (GuardUs < 0)
    {
        // With one write the panels latch together at any lead; the guard
        // only keeps commits that cannot program the CRTCs before the edge
        // (measured: from ~0.6 ms before it on the RG DS Plus) for the
        // vblank after, where they land anyway, so the frame plan sees them
        // there.
        const bool paired = Paired = KernelLatchesPairs();
        GuardUs = paired ? PairedLatchGuardUs : SplitLatchGuardUs;
        fprintf(stderr, "drm: the kernel latches the CRTCs of a commit %s: guard %d us\n",
                paired ? "together" : "one after the other", GuardUs);
        if (paired && PairCheck)
        {
            // (until a check commit has seen the one write, see PairCheck)
            PairGuardUs = SplitLatchGuardUs;
            fprintf(stderr, "drm: the paired write is checked after the first commit; guard %d us until then\n", SplitLatchGuardUs);
        }
    }
    FdCard = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (FdCard < 0)
    {
        fprintf(stderr, "drm: open /dev/dri/card0 failed: %s\n", strerror(errno));
        return false;
    }

    drm_set_client_cap cap {};
    cap.capability = DRM_CLIENT_CAP_UNIVERSAL_PLANES;
    cap.value = 1;
    Ioctl(FdCard, DRM_IOCTL_SET_CLIENT_CAP, &cap);
    cap.capability = DRM_CLIENT_CAP_ATOMIC;
    cap.value = 1;
    AtomicOk = Ioctl(FdCard, DRM_IOCTL_SET_CLIENT_CAP, &cap) == 0;
    if (!AtomicOk)
    {
        fprintf(stderr, "drm: the kernel has no atomic modesetting\n");
        return false;
    }

    // Master. The Rockchip kernels take atomic commits from a root client
    // without master (the home and drastic-nano run that way while the
    // composer keeps it); an empty TEST_ONLY commit tells which case this is
    // (azahar-nano DrmWindows::openDevice).
    if (Ioctl(FdCard, DRM_IOCTL_SET_MASTER, nullptr) == 0)
        fprintf(stderr, "drm: DRM master acquired\n");
    else
    {
        int err = errno;
        drm_mode_atomic a {};
        a.flags = DRM_MODE_ATOMIC_TEST_ONLY;
        int r = Ioctl(FdCard, DRM_IOCTL_MODE_ATOMIC, &a);
        if (r != 0 && errno == EACCES)
        {
            // Commits need master here and someone holds it for now: a composer that
            // takes it only around its own ioctls (the GammaOS master shim on the Qualcomm
            // SDM composer) or a home still letting go of the panels. Asked again for a
            // while, as azahar-nano does, before giving up.
            const int64_t t0 = NowUs();
            bool got = false;
            int tries = 0;
            while (NowUs() - t0 < kMasterWaitUs)
            {
                usleep(50000);
                tries++;
                if (Ioctl(FdCard, DRM_IOCTL_SET_MASTER, nullptr) == 0)
                {
                    got = true;
                    break;
                }
                err = errno;
            }
            if (!got)
            {
                fprintf(stderr, "drm: SET_MASTER failed (%s) for %.1f s and commits need master\n", strerror(err),
                        (NowUs() - t0) / 1e6);
                PrintMasterHolder();
                return false;
            }
            fprintf(stderr, "drm: DRM master acquired after %.2f s (%d tries)\n", (NowUs() - t0) / 1e6, tries);
        }
        else
        {
            fprintf(stderr, "drm: SET_MASTER failed (%s), this kernel takes commits without master\n",
                    strerror(err));
            PrintMasterHolder();
        }
    }

    drm_get_cap gc {};
    gc.capability = DRM_CAP_CRTC_IN_VBLANK_EVENT;
    if (Ioctl(FdCard, DRM_IOCTL_GET_CAP, &gc) != 0 || !gc.value)
        fprintf(stderr, "drm: warning: flip events carry no CRTC id\n");
    gc.capability = DRM_CAP_TIMESTAMP_MONOTONIC;
    if (Ioctl(FdCard, DRM_IOCTL_GET_CAP, &gc) != 0 || !gc.value)
        fprintf(stderr, "drm: warning: vblank timestamps are not CLOCK_MONOTONIC\n");

    if (!FindPanels())
        return false;

    // (the primary display whatever the caller asks for the DS top screen: PrimaryPanel())
    PrimaryIdx = (Panels.size() >= 2 && atoi(GetProp("persist.gammaos.nano.primary_display", "0").c_str()) == 1) ? 1 : 0;
    if (topIndex < 0)
        topIndex = PrimaryIdx;
    TopIdx = (topIndex == 1) ? 1 : 0;

    // (one physical panel: the two logical panels share its CRTC, nothing to keep in step)
    if (Single)
        allowSmart = true;
    // a plane per panel: both Cluster (one buffer, panels in step) or, as a
    // fallback that shows the screens out of step, whatever scans linear
    std::vector<uint32_t> claimed;
    bool cluster = true;
    for (DrmPanel& p : Panels)
        if (!PickPlane(p, true, claimed)) { cluster = false; break; }
    if (!cluster && !allowSmart && !AnyAfbcPlane())
    {
        // no plane of this display engine scans AFBC at all (Qualcomm SDE: linear and
        // UBWC): the Cluster pairing is a Rockchip matter and the linear planes are the
        // way here, not a fallback
        fprintf(stderr, "drm: no plane takes AFBC on this display engine: the linear planes\n");
        allowSmart = true;
    }
    if (!cluster)
    {
        if (!allowSmart)
        {
            fprintf(stderr, "drm: no AFBC capable (Cluster) plane for every panel; --allow-smart "
                            "takes the linear planes (the two screens are then a frame apart)\n");
            return false;
        }
        claimed.clear();
        for (DrmPanel& p : Panels)
        {
            p.Plane = 0;
            if (!PickPlane(p, false, claimed))
            {
                fprintf(stderr, "drm: no usable plane for %s\n", p.ConnName.c_str());
                return false;
            }
        }
    }
    for (DrmPanel& p : Panels)
    {
        if (!LoadPlaneProps(p))
            return false;
    }
    if (Single)
    {
        std::vector<uint32_t> used;
        for (const DrmPanel& p : Panels)
            used.push_back(p.Plane);
        if (!InitCursor(used))
            CursorPlane = 0;
    }

    // planes of other owners currently on our CRTCs are detached by the first commit
    drm_mode_get_plane_res pr {};
    if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) == 0 && pr.count_planes)
    {
        std::vector<uint32_t> ids(pr.count_planes);
        pr.plane_id_ptr = (uint64_t)(uintptr_t)ids.data();
        if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) == 0)
        {
            for (uint32_t id : ids)
            {
                drm_mode_get_plane gp {};
                gp.plane_id = id;
                if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANE, &gp) != 0)
                    continue;
                bool ours = id == CursorPlane && CursorPlane;
                for (const DrmPanel& p : Panels) if (p.Plane == id) ours = true;
                if (ours || !gp.crtc_id)
                    continue;
                for (int i = 0; i < (int)Panels.size(); i++)
                {
                    if (gp.crtc_id != Panels[i].CrtcId || NumPlaneProps >= 64)
                        continue;
                    uint32_t cp = FindProp(FdCard, id, DRM_MODE_OBJECT_PLANE, "CRTC_ID");
                    uint32_t fp = FindProp(FdCard, id, DRM_MODE_OBJECT_PLANE, "FB_ID");
                    if (!cp || !fp)
                        continue;
                    PlaneIdx[NumPlaneProps] = id;
                    PlaneCrtcProp[NumPlaneProps] = cp;
                    PlaneFbProp[NumPlaneProps] = fp;
                    NumPlaneProps++;
                    fprintf(stderr, "drm: plane %u on %s will be detached\n", id, Panels[i].ConnName.c_str());
                }
            }
        }
    }

    for (int i = 0; i < (int)Panels.size(); i++)
    {
        const DrmPanel& p = Panels[i];
        fprintf(stderr, "drm: panel %d %s conn %u crtc %u (port %d) %ux%u %.3f Hz mount %d%s -> plane %u (%s, %zu modifiers)%s\n",
                i, p.ConnName.c_str(), p.ConnId, p.CrtcId, p.CrtcIndex, p.Width, p.Height, p.ModeHz,
                p.MountDeg, p.CrtcActive ? "" : " (CRTC off)", p.Plane,
                p.PlaneIsCluster ? "Cluster/AFBC" : "linear", p.Modifiers.size(),
                i == TopIdx ? " [DS top screen]" : " [DS bottom screen]");
    }

    if (Panels.size() == 2 && Panels[0].ModeHz > 1.0 && Panels[1].ModeHz > 1.0)
    {
        const double a = Panels[0].ModeHz, b = Panels[1].ModeHz;
        FreeRun = std::abs(a - b) / std::max(a, b) > kFreeRunRel;
        if (FreeRun)
            fprintf(stderr, "drm: the panels refresh at %.4f and %.4f Hz from clocks of their own: each shows a commit "
                            "at its own next vblank, the frame plan follows the bottom panel\n", a, b);
    }
    // a whole number of panel refreshes per DS frame (both panels the same, one clock): each
    // frame held that many (MELONDS_NANO_STRIDE=1: one DS frame a vblank whatever the rate, tests)
    if (Panels.size() == 2 && !FreeRun && Panels[0].ModeHz > 1.0)
    {
        const double hz = Panels[BottomPanel()].ModeHz;
        const int n = (int)std::lround(hz / kDsFrameHz);
        const char* e = getenv("MELONDS_NANO_STRIDE");
        if (n >= 2 && std::abs(hz / n - kDsFrameHz) / kDsFrameHz < kStrideTolerance && !(e && atoi(e) == 1))
        {
            StrideN = n;
            fprintf(stderr, "drm: the panels refresh at %.3f Hz, %d times the DS rate: each frame is shown for %d "
                            "refreshes, commits written within the last refresh before a frame's vblank\n", hz, n, n);
        }
    }
    if (FreeRun)
    {
        // each panel's vblanks followed (and the kernel's vblank counting kept on, see
        // StaleStamps), and the DP's vblank held at a set distance from the other panel's where it can be
        StartVblankLock();
        StartVblankTrackers();
    }
    SeedVblanks();
    // the mode's period until the flip events give the measured one
    if (Panels[BottomPanel()].ModeHz > 1.0)
        VblPeriodUs = 1e6 / Panels[BottomPanel()].ModeHz;

    Quit = false;
    FlipThread = std::thread([this] { FlipThreadMain(); });
    return true;
}

bool DrmScanout::FindPanels()
{
    drm_mode_card_res res {};
    if (Ioctl(FdCard, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0)
    {
        fprintf(stderr, "drm: GETRESOURCES failed: %s\n", strerror(errno));
        return false;
    }
    std::vector<uint32_t> crtcs(res.count_crtcs), conns(res.count_connectors), encs(res.count_encoders);
    drm_mode_card_res res2 {};
    res2.count_crtcs = res.count_crtcs;
    res2.count_connectors = res.count_connectors;
    res2.count_encoders = res.count_encoders;
    res2.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs.data();
    res2.connector_id_ptr = (uint64_t)(uintptr_t)conns.data();
    res2.encoder_id_ptr = (uint64_t)(uintptr_t)encs.data();
    if (Ioctl(FdCard, DRM_IOCTL_MODE_GETRESOURCES, &res2) != 0)
        return false;

    std::vector<uint32_t> usedCrtcs;
    for (uint32_t connId : conns)
    {
        drm_mode_get_connector gc {};
        gc.connector_id = connId;
        if (Ioctl(FdCard, DRM_IOCTL_MODE_GETCONNECTOR, &gc) != 0)
            continue;
        // writeback and virtual connectors are not panels (a virtual one shows up connected
        // on some SoCs next to the two real outputs)
        if (gc.connection != 1 || gc.count_modes == 0 || gc.connector_type == DRM_MODE_CONNECTOR_WRITEBACK ||
            gc.connector_type == DRM_MODE_CONNECTOR_VIRTUAL)
            continue;
        std::vector<drm_mode_modeinfo> modes(gc.count_modes);
        std::vector<uint32_t> cencs(gc.count_encoders);
        drm_mode_get_connector gc2 {};
        gc2.connector_id = connId;
        gc2.count_modes = gc.count_modes;
        gc2.modes_ptr = (uint64_t)(uintptr_t)modes.data();
        gc2.count_encoders = gc.count_encoders;
        gc2.encoders_ptr = (uint64_t)(uintptr_t)cencs.data();
        if (Ioctl(FdCard, DRM_IOCTL_MODE_GETCONNECTOR, &gc2) != 0)
            continue;

        DrmPanel p;
        p.ConnId = connId;
        p.ConnName = std::string(ConnTypeName(gc.connector_type)) + "-" + std::to_string(gc.connector_type_id);
        p.IsDp = gc.connector_type == DRM_MODE_CONNECTOR_DisplayPort;

        // the CRTC the connector is on now, else a free one its encoders can drive
        uint32_t crtcId = 0;
        if (gc2.encoder_id)
        {
            drm_mode_get_encoder ge {};
            ge.encoder_id = gc2.encoder_id;
            if (Ioctl(FdCard, DRM_IOCTL_MODE_GETENCODER, &ge) == 0)
                crtcId = ge.crtc_id;
        }
        if (!crtcId)
        {
            for (uint32_t e : cencs)
            {
                drm_mode_get_encoder ge {};
                ge.encoder_id = e;
                if (Ioctl(FdCard, DRM_IOCTL_MODE_GETENCODER, &ge) != 0)
                    continue;
                for (uint32_t c = 0; c < crtcs.size() && !crtcId; c++)
                {
                    if (!(ge.possible_crtcs & (1u << c)))
                        continue;
                    if (std::find(usedCrtcs.begin(), usedCrtcs.end(), crtcs[c]) != usedCrtcs.end())
                        continue;
                    crtcId = crtcs[c];
                }
                if (crtcId) break;
            }
        }
        if (!crtcId)
            continue;
        usedCrtcs.push_back(crtcId);
        p.CrtcId = crtcId;
        for (uint32_t c = 0; c < crtcs.size(); c++)
            if (crtcs[c] == crtcId) p.CrtcIndex = (int)c;

        drm_mode_crtc cr {};
        cr.crtc_id = crtcId;
        Ioctl(FdCard, DRM_IOCTL_MODE_GETCRTC, &cr);
        drm_mode_modeinfo mode = modes[0];
        for (const drm_mode_modeinfo& m : modes)
            if (m.type & DRM_MODE_TYPE_PREFERRED) { mode = m; break; }
        if (cr.mode_valid)
        {
            mode = cr.mode;
            p.CrtcActive = true;
        }
        static_assert(sizeof(drm_mode_modeinfo) == sizeof(p.ModeInfo), "modeinfo size");
        memcpy(p.ModeInfo, &mode, sizeof(mode));
        p.Width = mode.hdisplay;
        p.Height = mode.vdisplay;
        p.ScanW = p.Width;
        p.ScanH = p.Height;
        if (mode.htotal && mode.vtotal && mode.clock)
            p.ModeHz = (double)mode.clock * 1000.0 / ((double)mode.htotal * mode.vtotal);
        else
            p.ModeHz = mode.vrefresh;
        p.MountDeg = MountDegrees(p.CrtcIndex);

        p.PCrtcActive = FindProp(FdCard, crtcId, DRM_MODE_OBJECT_CRTC, "ACTIVE");
        p.PCrtcModeId = FindProp(FdCard, crtcId, DRM_MODE_OBJECT_CRTC, "MODE_ID");
        p.PConnCrtcId = FindProp(FdCard, connId, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID");
        Panels.push_back(p);
    }

    if (Panels.size() == 1)
    {
        // One panel: two logical panels on it (SinglePhysical()). Each is a 4:3 part as tall
        // as the panel's short side, in the panel's own scan orientation; the planes place
        // them (SingleRect()).
        DrmPanel& p0 = Panels[0];
        Single = true;
        PhysW = p0.Width;
        PhysH = p0.Height;
        const bool quarter = p0.QuarterTurn();
        const uint32_t uw = quarter ? PhysH : PhysW, uh = quarter ? PhysW : PhysH;   // upright
        uint32_t lw = std::min(uw, uh * 4 / 3);
        lw &= ~3u;
        const uint32_t lh = lw * 3 / 4;
        p0.Width = quarter ? lh : lw;
        p0.Height = quarter ? lw : lh;
        p0.ScanW = p0.Width;
        p0.ScanH = p0.Height;
        DrmPanel p1 = p0;
        p1.Plane = 0;
        Panels.push_back(p1);
        const std::string turn = GetProp("persist.gammaos.melonds_nano.single_layout", "0");
        const std::string shown = GetProp("persist.gammaos.melonds_nano.single_shown", "0");
        SLayout = atoi(turn.c_str()) == 1 ? 1 : 0;
        SShown = atoi(shown.c_str()) == 1 ? 1 : 0;
        PairCheck = false;
        fprintf(stderr, "drm: one panel %s %ux%u (mount %d): two logical %ux%u panels on it, layout %s, "
                        "DS %s screen shown\n", p0.ConnName.c_str(), PhysW, PhysH, p0.MountDeg, p0.Width, p0.Height,
                SLayout.load() ? "side by side" : "one screen", SShown.load() ? "bottom" : "top");
        return true;
    }
    if (Panels.size() != 2)
    {
        fprintf(stderr, "drm: found %zu connected panels, need two\n", Panels.size());
        return false;
    }
    return true;
}

bool DrmScanout::PanelVisible(int i) const
{
    if (!Single)
        return true;
    if (SLayout.load() == 1)
        return true;
    // one screen: the shown DS screen's panel
    const int want = SShown.load() == 1 ? BottomPanel() : TopPanel();
    return i == want;
}

void DrmScanout::SingleRect(int i, uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h) const
{
    const DrmPanel& p = Panels[0];
    const bool quarter = p.QuarterTurn();
    const uint32_t uw = quarter ? PhysH : PhysW, uh = quarter ? PhysW : PhysH;   // the panel upright
    const uint32_t lw = quarter ? p.Height : p.Width, lh = quarter ? p.Width : p.Height;   // a part upright
    uint32_t rx, ry, rw, rh;    // upright rectangle
    if (SLayout.load() == 1)
    {
        // side by side: half the width each, 4:3, in the middle top to bottom
        rw = uw / 2;
        rh = rw * 3 / 4;
        if (rh > uh)
        {
            rh = uh;
            rw = rh * 4 / 3;
        }
        rw &= ~1u;
        rh &= ~1u;
        const bool topLeft = SShown.load() == 0;
        const bool left = (i == TopPanel()) == topLeft;
        rx = left ? uw / 2 - rw : uw / 2;
        ry = (uh - rh) / 2;
    }
    else
    {
        rw = lw;
        rh = lh;
        rx = (uw - rw) / 2;
        ry = (uh - rh) / 2;
    }
    // upright to the panel as it scans (the GPU pass turned the picture by the mount; the
    // picture's top runs along the first column for 90, along the last for 270)
    switch (p.Quarters())
    {
        case 1: x = ry; y = uw - rx - rw; w = rh; h = rw; break;
        case 2: x = uw - rx - rw; y = uh - ry - rh; w = rw; h = rh; break;
        case 3: x = uh - ry - rh; y = rx; w = rh; h = rw; break;
        default: x = rx; y = ry; w = rw; h = rh; break;
    }
    if (getenv("MELONDS_NANO_SINGLE_FLIPX"))
        y = (quarter ? PhysH : PhysW) - y - h;
}

bool DrmScanout::InitCursor(std::vector<uint32_t>& claimed)
{
    // a free plane of the CRTC that scans linear ARGB8888, above the screens' planes
    drm_mode_get_plane_res pr {};
    if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) != 0 || !pr.count_planes)
        return false;
    std::vector<uint32_t> ids(pr.count_planes);
    pr.plane_id_ptr = (uint64_t)(uintptr_t)ids.data();
    if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) != 0)
        return false;
    std::sort(ids.begin(), ids.end());
    uint32_t pick = 0;
    for (uint32_t id : ids)
    {
        if (std::find(claimed.begin(), claimed.end(), id) != claimed.end())
            continue;
        drm_mode_get_plane gp {};
        gp.plane_id = id;
        if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANE, &gp) != 0 || !(gp.possible_crtcs & (1u << Panels[0].CrtcIndex)))
            continue;
        std::vector<uint32_t> fmts(gp.count_format_types);
        drm_mode_get_plane gp2 {};
        gp2.plane_id = id;
        gp2.count_format_types = gp.count_format_types;
        gp2.format_type_ptr = (uint64_t)(uintptr_t)fmts.data();
        if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANE, &gp2) != 0 ||
            std::find(fmts.begin(), fmts.end(), (uint32_t)DRM_FORMAT_ARGB8888) == fmts.end())
            continue;
        pick = id;
        break;
    }
    if (!pick)
    {
        fprintf(stderr, "drm: no free ARGB plane on the CRTC: no touch cursor\n");
        return false;
    }
    auto prop = [&](const char* name) { return FindProp(FdCard, pick, DRM_MODE_OBJECT_PLANE, name); };
    CPFb = prop("FB_ID");
    CPCrtc = prop("CRTC_ID");
    CPCrtcX = prop("CRTC_X");
    CPCrtcY = prop("CRTC_Y");
    CPCrtcW = prop("CRTC_W");
    CPCrtcH = prop("CRTC_H");
    CPSrcX = prop("SRC_X");
    CPSrcY = prop("SRC_Y");
    CPSrcW = prop("SRC_W");
    CPSrcH = prop("SRC_H");
    CPZpos = prop("zpos");
    if (!CPFb || !CPCrtc || !CPCrtcX || !CPCrtcY || !CPCrtcW || !CPCrtcH || !CPSrcW || !CPSrcH)
        return false;
    if (CPZpos)
    {
        // the top of its range (drm_mode_get_property: values[1] is the maximum of a range)
        drm_mode_get_property gp {};
        gp.prop_id = CPZpos;
        uint64_t vals[2] {};
        gp.count_values = 2;
        gp.values_ptr = (uint64_t)(uintptr_t)vals;
        if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPROPERTY, &gp) == 0 && gp.count_values >= 2)
            CZposMax = vals[1];
        if (gp.flags & DRM_MODE_PROP_IMMUTABLE)
            CPZpos = 0;
    }
    // two images: a ring (the stylus up) and a ring with a dot (down), premultiplied ARGB
    for (int k = 0; k < 2; k++)
    {
        drm_mode_create_dumb cd {};
        cd.width = kCursorSize;
        cd.height = kCursorSize;
        cd.bpp = 32;
        if (Ioctl(FdCard, DRM_IOCTL_MODE_CREATE_DUMB, &cd) != 0 || !cd.handle)
            return false;
        drm_mode_map_dumb md {};
        md.handle = cd.handle;
        if (Ioctl(FdCard, DRM_IOCTL_MODE_MAP_DUMB, &md) != 0)
            return false;
        void* mem = mmap(nullptr, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, FdCard, md.offset);
        if (mem == MAP_FAILED)
            return false;
        const float c = (kCursorSize - 1) * 0.5f;
        for (uint32_t y = 0; y < kCursorSize; y++)
        {
            uint32_t* row = (uint32_t*)((uint8_t*)mem + y * cd.pitch);
            for (uint32_t x = 0; x < kCursorSize; x++)
            {
                const float d = std::hypot(x - c, y - c);
                // white ring 12..16 px with a dark edge, a white dot when down
                float white = std::clamp(std::min(d - 11.0f, 17.0f - d), 0.0f, 1.0f);
                float dark = std::clamp(std::min(d - 9.5f, 19.0f - d), 0.0f, 1.0f) - white;
                if (k == 1)
                {
                    const float dot = std::clamp(7.0f - d, 0.0f, 1.0f);
                    white = std::max(white, dot);
                    dark = std::max(0.0f, dark - dot);
                }
                const float a = std::clamp(white + dark * 0.8f, 0.0f, 1.0f);
                const uint32_t A = (uint32_t)std::lround(a * 255.0f);
                const uint32_t V = (uint32_t)std::lround(white * 255.0f);   // premultiplied white
                row[x] = (A << 24) | (V << 16) | (V << 8) | V;
            }
        }
        munmap(mem, cd.size);
        drm_mode_fb_cmd2 cmd {};
        cmd.width = kCursorSize;
        cmd.height = kCursorSize;
        cmd.pixel_format = DRM_FORMAT_ARGB8888;
        cmd.handles[0] = cd.handle;
        cmd.pitches[0] = cd.pitch;
        if (Ioctl(FdCard, DRM_IOCTL_MODE_ADDFB2, &cmd) != 0 || !cmd.fb_id)
        {
            fprintf(stderr, "drm: cursor framebuffer: %s\n", strerror(errno));
            return false;
        }
        CursorFb[k] = cmd.fb_id;
    }
    CursorPlane = pick;
    claimed.push_back(pick);
    fprintf(stderr, "drm: touch cursor on plane %u (zpos %s, max %llu)\n", pick, CPZpos ? "set" : "fixed",
            (unsigned long long)CZposMax);
    return true;
}

void DrmScanout::SetCursor(bool visible, float fx, float fy, bool down, float frac)
{
    if (!CursorPlane)
        return;
    if (visible == CurVisible.load() && (!visible || (fx == CurFx.load() && fy == CurFy.load() &&
                                                      down == CurDown.load() && frac == CurFrac.load())))
        return;
    CurVisible = visible;
    CurFx = fx;
    CurFy = fy;
    CurDown = down;
    CurFrac = frac;
    CurDirty = true;
}

void DrmScanout::AddCursor(const std::function<void(uint32_t)>& beginObj,
                           const std::function<void(uint32_t, uint64_t)>& add, const std::function<void()>& endObj,
                           bool config)
{
    if (!CursorPlane || (!config && !CurDirty.exchange(false)))
        return;
    const int b = BottomPanel();
    const bool show = CurVisible.load() && PanelVisible(b);
    beginObj(CursorPlane);
    if (!show)
    {
        add(CPFb, 0);
        add(CPCrtc, 0);
        endObj();
        CurShownLast = false;
        return;
    }
    uint32_t cx, cy, cw, ch;
    SingleRect(b, cx, cy, cw, ch);
    // the point in the DS screen, then in the part upright (the screen centred in its fit),
    // then as the panel scans (the same turn as SingleRect())
    const float frac = CurFrac.load();
    const float ux = 0.5f + (CurFx.load() - 0.5f) * frac, uy = 0.5f + (CurFy.load() - 0.5f) * frac;
    float sx, sy;
    switch (Panels[0].Quarters())
    {
        case 1: sx = uy; sy = 1.0f - ux; break;
        case 2: sx = 1.0f - ux; sy = 1.0f - uy; break;
        case 3: sx = 1.0f - uy; sy = ux; break;
        default: sx = ux; sy = uy; break;
    }
    if (getenv("MELONDS_NANO_SINGLE_FLIPX"))
        sy = 1.0f - sy;
    const int px = (int)cx + (int)std::lround(sx * cw) - (int)kCursorSize / 2;
    const int py = (int)cy + (int)std::lround(sy * ch) - (int)kCursorSize / 2;
    const int maxX = (int)PhysW - (int)kCursorSize, maxY = (int)PhysH - (int)kCursorSize;
    add(CPFb, CursorFb[CurDown.load() ? 1 : 0]);
    add(CPCrtc, Panels[0].CrtcId);
    add(CPCrtcX, (uint64_t)(uint32_t)std::clamp(px, 0, maxX));
    add(CPCrtcY, (uint64_t)(uint32_t)std::clamp(py, 0, maxY));
    add(CPCrtcW, kCursorSize);
    add(CPCrtcH, kCursorSize);
    if (!CurShownLast || config)
    {
        if (CPSrcX) add(CPSrcX, 0);
        if (CPSrcY) add(CPSrcY, 0);
        add(CPSrcW, (uint64_t)kCursorSize << 16);
        add(CPSrcH, (uint64_t)kCursorSize << 16);
        if (CPZpos && CZposMax) add(CPZpos, CZposMax);
    }
    endObj();
    CurShownLast = true;
}

void DrmScanout::SetSingleLayout(int layout, int shown)
{
    std::lock_guard<std::mutex> commitLock(CommitMu);
    SLayout = layout == 1 ? 1 : 0;
    SShown = shown == 1 ? 1 : 0;
    Configured = false;
    for (DrmPanel& p : Panels)
        p.CurSrcW = p.CurSrcH = 0;
    fprintf(stderr, "drm: one panel: layout %s, %s: the next flip places the planes\n",
            SLayout.load() ? "side by side" : "one screen",
            SLayout.load() ? (SShown.load() ? "bottom screen on the left" : "top screen on the left")
                           : (SShown.load() ? "DS bottom screen shown" : "DS top screen shown"));
}

bool DrmScanout::PickPlane(DrmPanel& p, bool wantCluster, std::vector<uint32_t>& claimed)
{
    drm_mode_get_plane_res pr {};
    if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) != 0 || !pr.count_planes)
        return false;
    std::vector<uint32_t> ids(pr.count_planes);
    pr.plane_id_ptr = (uint64_t)(uintptr_t)ids.data();
    if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) != 0)
        return false;
    std::sort(ids.begin(), ids.end());

    uint32_t best = 0;
    std::vector<uint64_t> bestMods;
    bool bestOnCrtc = false;
    for (uint32_t id : ids)
    {
        if (std::find(claimed.begin(), claimed.end(), id) != claimed.end())
            continue;
        // (the other rect of a source pipe the other panel scans from: one pipe
        // never feeds two CRTCs, see SmartPartner())
        if (const uint32_t partner = SmartPartner(id);
            partner && std::find(claimed.begin(), claimed.end(), partner) != claimed.end())
            continue;
        drm_mode_get_plane gp {};
        gp.plane_id = id;
        if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANE, &gp) != 0)
            continue;
        if (!(gp.possible_crtcs & (1u << p.CrtcIndex)))
            continue;
        std::vector<uint64_t> mods = PlaneModifiers(FdCard, id, kFormat);
        if (mods.empty())
        {
            // no IN_FORMATS: linear only, if the format is listed at all
            std::vector<uint32_t> fmts(gp.count_format_types);
            drm_mode_get_plane gp2 {};
            gp2.plane_id = id;
            gp2.count_format_types = gp.count_format_types;
            gp2.format_type_ptr = (uint64_t)(uintptr_t)fmts.data();
            if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANE, &gp2) == 0 &&
                std::find(fmts.begin(), fmts.end(), kFormat) != fmts.end())
                mods.push_back(DRM_FORMAT_MOD_LINEAR);
        }
        bool afbc = std::any_of(mods.begin(), mods.end(), IsArmAfbc);
        bool linear = std::find(mods.begin(), mods.end(), DRM_FORMAT_MOD_LINEAR) != mods.end();
        if (wantCluster ? !afbc : !linear)
            continue;
        if (!wantCluster)
        {
            // the linear path takes the plane on the CRTC now, else the lowest id
            mods.assign(1, DRM_FORMAT_MOD_LINEAR);
            bool onCrtc = gp.crtc_id == p.CrtcId;
            if (best && (bestOnCrtc || !onCrtc))
                continue;
            best = id;
            bestMods = mods;
            bestOnCrtc = onCrtc;
            continue;
        }
        // lowest id AFBC plane: Cluster0 for VP0, Cluster1 for VP1 (NanoMenuDrm drmEnsureClusterPlane)
        best = id;
        bestMods = mods;
        break;
    }
    if (!best)
        return false;
    p.Plane = best;
    p.PlaneIsCluster = wantCluster;
    p.Modifiers = bestMods;
    claimed.push_back(best);
    if (const uint32_t partner = SmartPartner(best))
    {
        claimed.push_back(partner);
        fprintf(stderr, "drm: plane %u shares its source pipe with plane %u: that one stays off the other panel\n",
                best, partner);
    }
    return true;
}

// Qualcomm SDE shows each smart DMA source pipe as two planes (its two rects); the
// second names the first in its capabilities blob ("primary_smart_plane_id=<id>").
// A pipe fetching for two CRTCs falls behind on one of them, whose panel then shows
// the interface's underflow colour in a band rolling at the beat of the two refresh
// rates (azahar-nano DrmWindows.cpp smartPartner, the same rule). Drivers without the
// blob have no partners.
uint32_t DrmScanout::SmartPartner(uint32_t plane)
{
    if (!PartnersRead)
    {
        PartnersRead = true;
        drm_mode_get_plane_res pr {};
        if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) == 0 && pr.count_planes)
        {
            std::vector<uint32_t> ids(pr.count_planes);
            pr.plane_id_ptr = (uint64_t)(uintptr_t)ids.data();
            if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) == 0)
            {
                for (uint32_t id : ids)
                {
                    uint64_t blobId = 0;
                    if (!FindProp(FdCard, id, DRM_MODE_OBJECT_PLANE, "capabilities", &blobId) || !blobId)
                        continue;
                    drm_mode_get_blob gb {};
                    gb.blob_id = (uint32_t)blobId;
                    if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPROPBLOB, &gb) != 0 || !gb.length || gb.length > 65536)
                        continue;
                    std::string caps(gb.length, '\0');
                    gb.data = (uint64_t)(uintptr_t)caps.data();
                    if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPROPBLOB, &gb) != 0)
                        continue;
                    static const char kKey[] = "primary_smart_plane_id=";
                    const size_t at = caps.find(kKey);
                    if (at == std::string::npos)
                        continue;
                    const uint32_t first = (uint32_t)strtoul(caps.c_str() + at + sizeof(kKey) - 1, nullptr, 10);
                    if (!first || first == id)
                        continue;
                    Partners.emplace_back(id, first);
                }
            }
        }
    }
    for (const auto& [a, b] : Partners)
    {
        if (a == plane)
            return b;
        if (b == plane)
            return a;
    }
    return 0;
}

bool DrmScanout::AnyAfbcPlane()
{
    drm_mode_get_plane_res pr {};
    if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) != 0 || !pr.count_planes)
        return false;
    std::vector<uint32_t> ids(pr.count_planes);
    pr.plane_id_ptr = (uint64_t)(uintptr_t)ids.data();
    if (Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) != 0)
        return false;
    for (uint32_t id : ids)
    {
        const std::vector<uint64_t> mods = PlaneModifiers(FdCard, id, kFormat);
        if (std::any_of(mods.begin(), mods.end(), IsArmAfbc))
            return true;
    }
    return false;
}

bool DrmScanout::LoadPlaneProps(DrmPanel& p)
{
    const uint32_t pl = p.Plane;
    const uint32_t T = DRM_MODE_OBJECT_PLANE;
    p.PFbId = FindProp(FdCard, pl, T, "FB_ID");
    p.PCrtcId = FindProp(FdCard, pl, T, "CRTC_ID");
    p.PCrtcX = FindProp(FdCard, pl, T, "CRTC_X");
    p.PCrtcY = FindProp(FdCard, pl, T, "CRTC_Y");
    p.PCrtcW = FindProp(FdCard, pl, T, "CRTC_W");
    p.PCrtcH = FindProp(FdCard, pl, T, "CRTC_H");
    p.PSrcX = FindProp(FdCard, pl, T, "SRC_X");
    p.PSrcY = FindProp(FdCard, pl, T, "SRC_Y");
    p.PSrcW = FindProp(FdCard, pl, T, "SRC_W");
    p.PSrcH = FindProp(FdCard, pl, T, "SRC_H");
    p.PInFence = FindProp(FdCard, pl, T, "IN_FENCE_FD");
    p.PRotation = FindProp(FdCard, pl, T, "rotation");
    p.PBlend = FindProp(FdCard, pl, T, "pixel blend mode");
    p.PAlpha = FindProp(FdCard, pl, T, "alpha");
    if (p.PBlend)
        p.HasBlendNone = FindEnumValue(FdCard, p.PBlend, "None", &p.BlendNone);
    else if ((p.PBlend = FindProp(FdCard, pl, T, "blend_op")) != 0)
    {
        // Qualcomm SDE names its blending blend_op, the opaque entry "opaque"
        p.HasBlendNone = FindEnumValue(FdCard, p.PBlend, "opaque", &p.BlendNone);
        if (!p.HasBlendNone)
            p.PBlend = 0;
    }
    // opaque is the top of the alpha range: 0xffff for the generic property, 255 on SDE
    if (p.PAlpha)
    {
        uint64_t lo = 0, hi = 0;
        p.AlphaMax = RangeBounds(FdCard, p.PAlpha, lo, hi) && hi ? hi : 0xffff;
    }
    // what the plane can scale (Rockchip's immutable ranges: SCALE_RATE runs
    // from the most it reduces to the most it enlarges, 4 on the RK3568
    // Cluster planes, whose kernel check would let 8 through; INPUT_WIDTH /
    // INPUT_HEIGHT up to the largest source rectangle). Planes without them
    // are left to the configuration test
    {
        uint64_t lo = 0, hi = 0;
        if (const uint32_t rate = FindProp(FdCard, pl, T, "SCALE_RATE"); rate && RangeBounds(FdCard, rate, lo, hi))
        {
            p.MaxReduce = (uint32_t)lo;
            p.MaxEnlarge = (uint32_t)hi;
        }
        if (const uint32_t iw = FindProp(FdCard, pl, T, "INPUT_WIDTH"); iw && RangeBounds(FdCard, iw, lo, hi))
            p.MaxInW = (uint32_t)hi;
        if (const uint32_t ih = FindProp(FdCard, pl, T, "INPUT_HEIGHT"); ih && RangeBounds(FdCard, ih, lo, hi))
            p.MaxInH = (uint32_t)hi;
    }
    if (!p.PFbId || !p.PCrtcId || !p.PCrtcX || !p.PCrtcY || !p.PCrtcW || !p.PCrtcH ||
        !p.PSrcX || !p.PSrcY || !p.PSrcW || !p.PSrcH)
    {
        fprintf(stderr, "drm: plane %u lacks the atomic properties\n", pl);
        return false;
    }
    if (!p.PInFence)
        fprintf(stderr, "drm: plane %u has no IN_FENCE_FD (the flip thread still waits for the fence)\n", pl);
    return true;
}

std::vector<uint64_t> DrmScanout::CommonModifiers() const
{
    std::vector<uint64_t> out = Panels[0].Modifiers;
    for (size_t i = 1; i < Panels.size(); i++)
    {
        std::vector<uint64_t> keep;
        for (uint64_t m : out)
            if (std::find(Panels[i].Modifiers.begin(), Panels[i].Modifiers.end(), m) != Panels[i].Modifiers.end())
                keep.push_back(m);
        out = keep;
    }
    return out;
}

uint32_t DrmScanout::BufferWidth() const
{
    return std::max(Panels[0].ScanW, Panels[1].ScanW);
}

uint32_t DrmScanout::BufferHeight() const
{
    return Panels[0].ScanH + Panels[1].ScanH;
}

void DrmScanout::SetScanSize(uint32_t w, uint32_t h)
{
    for (DrmPanel& p : Panels)
    {
        p.ScanW = w ? w : p.Width;
        p.ScanH = h ? h : p.Height;
    }
}

bool DrmScanout::PlaneTakes(int i, uint32_t w, uint32_t h) const
{
    const DrmPanel& p = Panels[i];
    if ((p.MaxInW && w > p.MaxInW) || (p.MaxInH && h > p.MaxInH))
        return false;
    if (p.MaxReduce && (w > (uint64_t)p.Width * p.MaxReduce || h > (uint64_t)p.Height * p.MaxReduce))
        return false;
    return true;
}

bool DrmScanout::PlanesScale() const
{
    for (const DrmPanel& p : Panels)
        if (p.ScanW != p.Width || p.ScanH != p.Height)
            return true;
    return false;
}

bool DrmScanout::CreateDumb(uint32_t width, uint64_t bytes, DrmBuffer& buf)
{
    drm_mode_create_dumb cd {};
    cd.width = width;
    cd.height = (uint32_t)((bytes + width * 4 - 1) / (width * 4));
    cd.bpp = 32;
    if (Ioctl(FdCard, DRM_IOCTL_MODE_CREATE_DUMB, &cd) != 0 || !cd.handle)
    {
        fprintf(stderr, "drm: CREATE_DUMB %ux%u failed: %s\n", cd.width, cd.height, strerror(errno));
        return false;
    }
    drm_prime_handle ph {};
    ph.handle = cd.handle;
    ph.flags = DRM_CLOEXEC | DRM_RDWR;
    if (Ioctl(FdCard, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph) != 0 || ph.fd < 0)
    {
        fprintf(stderr, "drm: PRIME_HANDLE_TO_FD failed: %s\n", strerror(errno));
        drm_mode_destroy_dumb dd {};
        dd.handle = cd.handle;
        Ioctl(FdCard, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
        return false;
    }
    buf.Gem = cd.handle;
    buf.Dumb = true;
    buf.DmaBufFd = ph.fd;
    buf.Size = cd.size;
    return true;
}

bool DrmScanout::ImportBuffer(DrmBuffer& buf)
{
    if (!buf.Gem)
    {
        drm_prime_handle ph {};
        ph.fd = buf.DmaBufFd;
        if (Ioctl(FdCard, DRM_IOCTL_PRIME_FD_TO_HANDLE, &ph) != 0 || !ph.handle)
        {
            fprintf(stderr, "drm: PRIME_FD_TO_HANDLE failed: %s\n", strerror(errno));
            return false;
        }
        buf.Gem = ph.handle;
    }

    // the pitch the GPU reported first; for AFBC some kernels want the plain
    // width based pitch instead
    uint32_t pitches[2] = {buf.Pitch, buf.Width * 4};
    for (int attempt = 0; attempt < 2; attempt++)
    {
        if (attempt == 1 && pitches[1] == pitches[0])
            break;
        drm_mode_fb_cmd2 cmd {};
        cmd.width = buf.Width;
        cmd.height = buf.Height;
        cmd.pixel_format = kFormat;
        cmd.flags = DRM_MODE_FB_MODIFIERS;
        cmd.handles[0] = buf.Gem;
        cmd.pitches[0] = pitches[attempt];
        cmd.offsets[0] = buf.Offset;
        cmd.modifier[0] = buf.Modifier;
        if (Ioctl(FdCard, DRM_IOCTL_MODE_ADDFB2, &cmd) == 0 && cmd.fb_id)
        {
            buf.FbId = cmd.fb_id;
            buf.Pitch = pitches[attempt];
            return true;
        }
        fprintf(stderr, "drm: ADDFB2 %ux%u pitch %u modifier 0x%llx failed: %s\n", buf.Width, buf.Height,
                pitches[attempt], (unsigned long long)buf.Modifier, strerror(errno));
    }
    if (!buf.Dumb)
    {
        drm_gem_close gc {};
        gc.handle = buf.Gem;
        Ioctl(FdCard, DRM_IOCTL_GEM_CLOSE, &gc);
        buf.Gem = 0;
    }
    return false;
}

void DrmScanout::ReleaseBuffer(DrmBuffer& buf)
{
    if (FdCard < 0)
        return;
    if (buf.FbId)
    {
        uint32_t id = buf.FbId;
        Ioctl(FdCard, DRM_IOCTL_MODE_RMFB, &id);
        buf.FbId = 0;
    }
    if (buf.Gem && buf.Dumb)
    {
        drm_mode_destroy_dumb dd {};
        dd.handle = buf.Gem;
        Ioctl(FdCard, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    }
    else if (buf.Gem)
    {
        drm_gem_close gc {};
        gc.handle = buf.Gem;
        Ioctl(FdCard, DRM_IOCTL_GEM_CLOSE, &gc);
    }
    buf.Gem = 0;
    buf.Dumb = false;
}

// After a SurfaceFlinger app the composer's last, small bandwidth requests stay on the CRTCs
// of the Qualcomm display driver and the memory bus runs slower under the game
// (NanoDrmBandwidth.h). Asked for again after every configuring commit, which is when the
// panels were just taken (start, wake, the return from the menu's own presenter).
// persist.gammaos.melonds_nano.drm_bw_kbps: the request in kB/s, 0 leaves them alone.
void DrmScanout::RestoreBandwidthRequests()
{
    const int kbps = GetPropInt("persist.gammaos.melonds_nano.drm_bw_kbps",
                                (int)NANO_DRM_BANDWIDTH_DEFAULT_KBPS);
    if (kbps <= 0 || FdCard < 0) return;
    uint32_t crtcs[4];
    int n = 0;
    for (const DrmPanel& p : Panels)
        if (n < 4 && p.CrtcId) crtcs[n++] = p.CrtcId;
    const int set = nano_drm_bandwidth_request(FdCard, crtcs, n, (uint64_t)kbps);
    // (the session has no terminal: the outcome goes to the system log as well)
    if (set > 0)
    {
        fprintf(stderr, "drm: bandwidth requests back to %d kB/s over %d CRTC(s), %d properties\n", kbps, n, set);
        __android_log_print(ANDROID_LOG_INFO, "melonds-nano",
                            "drm: bandwidth requests back to %d kB/s over %d CRTC(s), %d properties", kbps, n, set);
    }
    else if (set < 0)
    {
        fprintf(stderr, "drm: bandwidth requests refused: %s\n", strerror(-set));
        __android_log_print(ANDROID_LOG_WARN, "melonds-nano", "drm: bandwidth requests refused: %s", strerror(-set));
    }
    else
    {
        __android_log_print(ANDROID_LOG_INFO, "melonds-nano", "drm: no bandwidth properties on %d CRTC(s)", n);
    }
}

int DrmScanout::Commit(const Job& job, bool config, bool test, uint32_t fbForTest)
{
    uint32_t objs[16];
    uint32_t counts[16];
    uint32_t props[128];
    uint64_t vals[128];
    size_t no = 0, np = 0;
    const uint32_t fb = test ? fbForTest : job.FbId;

    auto beginObj = [&](uint32_t id) { objs[no] = id; counts[no] = 0; };
    auto add = [&](uint32_t prop, uint64_t val) { props[np] = prop; vals[np] = val; np++; counts[no]++; };
    auto endObj = [&]() { no++; };

    for (int i = 0; i < (int)Panels.size(); i++)
    {
        DrmPanel& p = Panels[i];
        // one physical panel: the plane of a screen the layout does not show is off
        // (configuration) and left alone (flips)
        const bool hidden = Single && !PanelVisible(i);
        if (hidden && config)
        {
            beginObj(p.Plane);
            add(p.PFbId, 0);
            add(p.PCrtcId, 0);
            endObj();
        }
        if (!hidden)
        {
        beginObj(p.Plane);
        add(p.PFbId, fb);
        if (!config && p.PInFence && job.FenceFd >= 0)
            add(p.PInFence, (uint64_t)(uint32_t)job.FenceFd);
        // a frame composed smaller than the panel's part of the buffer (the
        // renderer's dynamic resolution): the plane's source rectangle goes
        // with the flip, a plane property like the buffer itself
        const uint32_t srcW = (job.SrcW && job.SrcW <= p.ScanW && (!test || TestSrc)) ? job.SrcW : p.ScanW;
        const uint32_t srcH = (job.SrcH && job.SrcH <= p.ScanH && (!test || TestSrc)) ? job.SrcH : p.ScanH;
        if (!config && !test && (srcW != p.CurSrcW || srcH != p.CurSrcH))
        {
            add(p.PSrcW, (uint64_t)srcW << 16);
            add(p.PSrcH, (uint64_t)srcH << 16);
        }
        if (config)
        {
            uint32_t cx = 0, cy = 0, cw = p.Width, ch = p.Height;
            if (Single)
                SingleRect(i, cx, cy, cw, ch);
            add(p.PCrtcId, p.CrtcId);
            add(p.PCrtcX, cx);
            add(p.PCrtcY, cy);
            add(p.PCrtcW, cw);
            add(p.PCrtcH, ch);
            add(p.PSrcX, 0);
            add(p.PSrcY, (uint64_t)PanelRow(i) << 16);
            add(p.PSrcW, (uint64_t)srcW << 16);
            add(p.PSrcH, (uint64_t)srcH << 16);
            // opaque scanout whatever the previous owner left (NanoMenuDrm: Cluster0
            // was seen in blend mode 2); the mount turn is done by the GPU pass
            if (p.PBlend && p.HasBlendNone) add(p.PBlend, p.BlendNone);
            if (p.PAlpha) add(p.PAlpha, p.AlphaMax);
            if (p.PRotation) add(p.PRotation, DRM_MODE_ROTATE_0);
        }
        endObj();
        }
        // (one physical panel: its CRTC and connector once, with logical panel 0)
        if (config && (!Single || i == 0) && (!p.CrtcActive || ForceModeset) && p.PCrtcActive && p.PCrtcModeId &&
            p.PConnCrtcId)
        {
            if (!ModeBlob[i])
            {
                drm_mode_create_blob cb {};
                cb.data = (uint64_t)(uintptr_t)p.ModeInfo;
                cb.length = sizeof(p.ModeInfo);
                if (Ioctl(FdCard, DRM_IOCTL_MODE_CREATEPROPBLOB, &cb) == 0)
                    ModeBlob[i] = cb.blob_id;
            }
            beginObj(p.CrtcId);
            add(p.PCrtcActive, 1);
            if (ModeBlob[i]) add(p.PCrtcModeId, ModeBlob[i]);
            endObj();
            beginObj(p.ConnId);
            add(p.PConnCrtcId, p.CrtcId);
            endObj();
        }
    }
    if (Single && !test)
        AddCursor(beginObj, add, endObj, config);
    if (config)
    {
        for (int k = 0; k < NumPlaneProps && no < 16; k++)
        {
            beginObj(PlaneIdx[k]);
            add(PlaneCrtcProp[k], 0);
            add(PlaneFbProp[k], 0);
            endObj();
        }
    }

    drm_mode_atomic a {};
    a.flags = 0;
    if (config) a.flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
    if (test) a.flags |= DRM_MODE_ATOMIC_TEST_ONLY;
    else a.flags |= DRM_MODE_PAGE_FLIP_EVENT;   // blocking: returns once the flip has landed
    a.count_objs = (uint32_t)no;
    a.objs_ptr = (uint64_t)(uintptr_t)objs;
    a.count_props_ptr = (uint64_t)(uintptr_t)counts;
    a.props_ptr = (uint64_t)(uintptr_t)props;
    a.prop_values_ptr = (uint64_t)(uintptr_t)vals;
    a.user_data = (uint64_t)(job.Slot + 1);
    int ret = Ioctl(FdCard, DRM_IOCTL_MODE_ATOMIC, &a);
    if (!test)
    {
        // (a failed commit: the sizes go out again with the next one)
        for (DrmPanel& p : Panels)
        {
            p.CurSrcW = ret == 0 ? ((job.SrcW && job.SrcW <= p.ScanW) ? job.SrcW : p.ScanW) : 0;
            p.CurSrcH = ret == 0 ? ((job.SrcH && job.SrcH <= p.ScanH) ? job.SrcH : p.ScanH) : 0;
        }
    }
    if (ret != 0 && config && !test && errno == EINVAL)
    {
        // some drivers refuse an event on a modeset of a CRTC that was off
        a.flags &= ~DRM_MODE_PAGE_FLIP_EVENT;
        ret = Ioctl(FdCard, DRM_IOCTL_MODE_ATOMIC, &a);
        if (ret == 0)
        {
            RestoreBandwidthRequests();
            return 1;     // landed, no events to read
        }
    }
    const int commitErr = errno;
    if (ret == 0 && config && !test) RestoreBandwidthRequests();
    return ret == 0 ? 0 : -commitErr;
}

bool DrmScanout::TestConfig(const DrmBuffer& buf)
{
    Job j {};
    j.Slot = 0;
    j.FbId = buf.FbId;
    j.FenceFd = -1;
    int r = Commit(j, true, true, buf.FbId);
    if (r < 0)
    {
        fprintf(stderr, "drm: TEST_ONLY configuration commit failed: %s\n", strerror(-r));
        return false;
    }
    return true;
}

bool DrmScanout::TestEnlarged(const DrmBuffer& buf, uint32_t w, uint32_t h)
{
    for (const DrmPanel& p : Panels)
        if (p.MaxEnlarge < 2 || (uint64_t)w * p.MaxEnlarge < p.Width || (uint64_t)h * p.MaxEnlarge < p.Height)
            return false;
    Job j {};
    j.Slot = 0;
    j.FbId = buf.FbId;
    j.FenceFd = -1;
    j.SrcW = w;
    j.SrcH = h;
    TestSrc = true;
    const int r = Commit(j, true, true, buf.FbId);
    TestSrc = false;
    fprintf(stderr, "drm: a %ux%u part enlarged to the panels: %s\n", w, h, r < 0 ? strerror(-r) : "taken");
    return r >= 0;
}

void DrmScanout::SeedVblanks()
{
    // two vblanks of the bottom panel give a time and a sequence
    const DrmPanel& ref = Panels[BottomPanel()];
    for (int n = 0; n < 2; n++)
    {
        drm_wait_vblank wv {};
        wv.request.type = (drm_vblank_seq_type)(_DRM_VBLANK_RELATIVE |
            ((ref.CrtcIndex << _DRM_VBLANK_HIGH_CRTC_SHIFT) & _DRM_VBLANK_HIGH_CRTC_MASK));
        wv.request.sequence = 1;
        if (Ioctl(FdCard, DRM_IOCTL_WAIT_VBLANK, &wv) != 0)
            break;
        NoteVblank(BottomPanel(), (int64_t)wv.reply.tval_sec * 1000000LL + wv.reply.tval_usec, wv.reply.sequence);
    }
}

void DrmScanout::VblankTrackerMain(int panel)
{
    // (the way azahar-nano's teLoop follows a panel's vblanks: a wait on a card file of
    // its own, one vblank at a time; it needs no master and the kernel counts the vblanks
    // while it waits)
    pthread_setname_np(pthread_self(), panel == 0 ? "mn-vbl0" : "mn-vbl1");
    const int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return;
    const DrmPanel& p = Panels[panel];
    VblTrack& t = Track[panel];
    int64_t lastControl = 0;
    while (!TrackersQuit.load(std::memory_order_relaxed))
    {
        drm_wait_vblank wv {};
        wv.request.type = (drm_vblank_seq_type)(_DRM_VBLANK_RELATIVE |
            ((p.CrtcIndex << _DRM_VBLANK_HIGH_CRTC_SHIFT) & _DRM_VBLANK_HIGH_CRTC_MASK));
        wv.request.sequence = 1;
        int r;
        do
        {
            r = ioctl(fd, DRM_IOCTL_WAIT_VBLANK, &wv);
        } while (r == -1 && errno == EINTR && !TrackersQuit.load(std::memory_order_relaxed));
        if (r != 0)
        {
            t.Gen = -1;         // (the CRTC is off, asleep: a new baseline after the wake)
            usleep(100000);
            continue;
        }
        const int64_t us = (int64_t)wv.reply.tval_sec * 1000000LL + wv.reply.tval_usec;
        const int gen = LockGen.load(std::memory_order_relaxed);
        if (t.Gen != gen)
        {
            t.Gen = gen;
            t.BaseUs = us;
            t.BaseSeq = wv.reply.sequence;
        }
        const uint32_t n = wv.reply.sequence - t.BaseSeq;
        if (n >= 120)
            t.PerUs.store((double)(us - t.BaseUs) / n, std::memory_order_relaxed);
        t.LastUs.store(us, std::memory_order_relaxed);
        // the lock's control once a second, from the tracker of the panel it does not trim
        if (LockOn && panel != DpPanel && us - lastControl >= 1000000)
        {
            lastControl = us;
            LockControl();
        }
    }
    close(fd);
}

void DrmScanout::StartVblankTrackers()
{
    if (!Trackers.empty())
        return;
    TrackersQuit = false;
    for (int i = 0; i < (int)Panels.size() && i < 2; i++)
        Trackers.emplace_back([this, i] { VblankTrackerMain(i); });
}

void DrmScanout::StopVblankTrackers()
{
    TrackersQuit = true;
    for (std::thread& t : Trackers)
        if (t.joinable())
            t.join();
    Trackers.clear();
}

namespace
{
long ReadLong(const char* path)
{
    char b[32] {};
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    const ssize_t n = read(fd, b, sizeof(b) - 1);
    close(fd);
    return n > 0 ? strtol(b, nullptr, 10) : -1;
}

bool WriteLong(const char* path, long v)
{
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char b[32];
    const int n = snprintf(b, sizeof(b), "%ld", v);
    const bool ok = write(fd, b, (size_t)n) == n;
    close(fd);
    return ok;
}

// the Qualcomm DP pixel clock source, in kHz; it takes a new rate live (no modeset, no
// blank), which moves the DP's vblank against the other panel's: 85 kHz (0.1 %) about
// 1 ms a second (drastic-nano and azahar-nano NanoSessionHw.h trim the same clock)
constexpr const char* kDpClkPath = "/sys/kernel/debug/clk/disp_cc_mdss_dp_pixel_clk_src/clk_rate";
// the untrimmed rate and the centre (the trim at which the DP runs at the other panel's rate),
// shared with drastic-nano and azahar-nano so all three find the same base and start near lock
constexpr const char* kDpClkBaseProp = "sys.gammaos.nano.dp_clk_base";
constexpr const char* kDpClkCentreProp = "persist.gammaos.nano.dp_clk_center";
}

bool DrmScanout::StartVblankLock()
{
    // a DP panel next to one that is not, refreshing from clocks of their own, the DP's
    // pixel clock trimmable
    int dp = -1;
    for (int i = 0; i < (int)Panels.size(); i++)
        if (Panels[i].IsDp)
            dp = dp < 0 ? i : -2;
    if (!FreeRun || dp < 0 || Panels.size() != 2)
        return false;
    if (access(kDpClkPath, W_OK) != 0)
    {
        mount("debugfs", "/sys/kernel/debug", "debugfs", 0, nullptr);
        if (access(kDpClkPath, W_OK) != 0)
        {
            fprintf(stderr, "drm: the DP pixel clock cannot be trimmed here: the panels' vblanks drift past each other\n");
            return false;
        }
    }
    const long cur = ReadLong(kDpClkPath);
    if (cur <= 0)
        return false;
    // a rate within the trim range of the recorded base is a trim a session left behind
    const long rec = atol(GetProp(kDpClkBaseProp, "-1").c_str());
    DpClkBase = rec > 0 && labs(cur - rec) <= 100 ? rec : cur;
    SetProp(kDpClkBaseProp, std::to_string(DpClkBase));
    LockCentre = atof(GetProp(kDpClkCentreProp, "0").c_str());
    DpPanel = dp;
    LockOn = true;
    fprintf(stderr, "drm: DP vblank lock on %s: base %ld kHz, centre %+.0f kHz, the other panel's vblank held %d us after the %s panel's\n",
            Panels[dp].ConnName.c_str(), DpClkBase, LockCentre, kLockLagUs, BottomPanel() == dp ? "DP (bottom)" : "bottom");
    return true;
}

void DrmScanout::StopVblankLock()
{
    if (!LockOn)
        return;
    LockOn = false;
    if (LockApplied != 0 && DpClkBase > 0)
        WriteLong(kDpClkPath, DpClkBase);
    fprintf(stderr, "drm: DP vblank lock off, the DP clock back at %ld kHz (%u writes)\n", DpClkBase, LockWrites);
}

void DrmScanout::LockControl()
{
    // The panel the frame plan follows (the bottom one) is the reference; the other panel's
    // vblank is held kLockLagUs after it, so one commit aimed at the reference's vblank lands
    // on both panels within that, every frame, instead of an offset that wanders a whole period
    // over ~45 s (the frame on the late side shown a vblank later in the bad half of it).
    const int ref = BottomPanel(), other = ref ^ 1;
    const double pRef = Track[ref].PerUs.load(), pOther = Track[other].PerUs.load();
    const int64_t tRef = Track[ref].LastUs.load(), tOther = Track[other].LastUs.load();
    const int64_t now = NowUs();
    if (pRef <= 0 || tRef <= 0 || tOther <= 0 || now - tRef > 200000 || now - tOther > 200000)
        return;
    // the kernel may have put the clock back (a sleep): checked now and then against what it
    // read right after our last write
    bool reset = false;
    if (++LockReadTick >= 5)
    {
        LockReadTick = 0;
        const long cur = ReadLong(kDpClkPath);
        if (cur > 0 && LockReadBack > 0 && labs(cur - LockReadBack) > 2)
            reset = true;
    }
    double offset = std::fmod((double)(tOther - tRef), pRef);
    if (offset < 0)
        offset += pRef;
    double err = (double)kLockLagUs - offset;    // > 0: the other panel's vblank must come later
    if (err > pRef / 2)
        err -= pRef;
    if (err < -pRef / 2)
        err += pRef;
    // the centre from the DP's period against the other's, measured at one trim (the trackers
    // start their baselines again at each write and give a period after 120 vblanks, 2 s): every
    // 3 s at one trim. The other panel's own rate is not fixed (the DSI panel runs at 16666.7 us
    // after a cold boot and at 16652.8 us after a wake, ~70 kHz of centre apart), and a trim that
    // changes every few seconds near the aim never stayed 10 s, so a centre learnt before a wake
    // stayed wrong and held the error at 1.5 to 2.5 ms
    const double pDp = Track[DpPanel].PerUs.load(), pNot = Track[DpPanel ^ 1].PerUs.load();
    if (pDp > 0 && pNot > 0 && ++LockSteady >= 3)
    {
        const double clk = (double)(DpClkBase + LockApplied);
        const double c = LockApplied + clk * (pDp / pNot - 1.0);
        LockCentre = std::clamp(LockCentre + 0.7 * (c - LockCentre), -200.0, 200.0);
        LockSteady = 0;
    }
    // the DP later against the reference = a slower DP clock; the DP is either side
    const int later = err > 0 ? 1 : -1;     // the other panel later
    int dir = DpPanel == other ? -later : later;
    const double a = std::fabs(err);
    // near half a period the sign flips with noise: the direction already taken there stays
    if (LockBand != 0 && LockDir != 0 && a > 0.35 * pRef)
        dir = LockDir;
    LockDir = dir;
    // (60 kHz moves the vblank ~0.7 ms a second: past 2 ms of error, the distance a wake or a
    // fast forward leaves, it closes in seconds instead of tens of seconds at 8 kHz)
    if (a > 2000)
        LockBand = 2;
    else if (a < 500)
        LockBand = 0;
    else if (LockBand == 2 && a < 1000)
        LockBand = 1;
    // (an error that stays between 0.7 and 2 ms with the centre right moves nowhere at the
    // centre alone: 8 kHz closes it, ~0.1 ms a second)
    else if (LockBand == 0 && a > 700)
        LockBand = 1;
    const int c = (int)std::lround(LockCentre);
    int want = c + (LockBand == 2 ? 60 * dir : LockBand == 1 ? 8 * dir : 0);
    // a write can cost the DP a vblank: the centre alone moves the clock once in 30 s at most
    if (LockBand == 0 && LockWrites && want != LockApplied && now - LockLastWriteUs < 30000000LL && std::abs(want - LockApplied) < 4)
        want = LockApplied;
    if (LockRewrite)
    {
        LockRewrite = false;
        reset = true;
    }
    if (want != LockApplied || reset || !LockWrites)
    {
        if (WriteLong(kDpClkPath, DpClkBase + want))
        {
            LockReadBack = ReadLong(kDpClkPath);
            LockApplied = want;
            LockLastWriteUs = now;
            LockGen.fetch_add(1);   // the period baselines start again at the new rate
            LockSteady = 0;
            LockWrites++;
            const int rc = (int)std::lround(LockCentre);
            if (rc != LockSavedCentre)
            {
                LockSavedCentre = rc;
                SetProp(kDpClkCentreProp, std::to_string(rc));
            }
        }
    }
    LockErrUs.store((int)err, std::memory_order_relaxed);
    if (++LockLogTick >= 10)
    {
        LockLogTick = 0;
        fprintf(stderr, "drm: DP vblank lock: the other panel %.0f us after the reference (aim %d), error %+.0f us, trim %+d kHz (centre %+.1f), %u writes; periods %.2f / %.2f us, the plan's %.2f\n",
                offset, kLockLagUs, err, LockApplied, LockCentre, LockWrites, pRef, Track[other].PerUs.load(), VblPeriodUs.load());
    }
}

bool DrmScanout::QueryLastVblank(int panel, int64_t& us, uint32_t& seq)
{
    // a relative wait for no vblank answers at once with the count and time of the last one
    const DrmPanel& p = Panels[panel];
    drm_wait_vblank wv {};
    wv.request.type = (drm_vblank_seq_type)(_DRM_VBLANK_RELATIVE |
        ((p.CrtcIndex << _DRM_VBLANK_HIGH_CRTC_SHIFT) & _DRM_VBLANK_HIGH_CRTC_MASK));
    wv.request.sequence = 0;
    if (Ioctl(FdCard, DRM_IOCTL_WAIT_VBLANK, &wv) != 0)
        return false;
    us = (int64_t)wv.reply.tval_sec * 1000000LL + wv.reply.tval_usec;
    seq = wv.reply.sequence;
    return us > 0;
}

int DrmScanout::PanelsOff()
{
    if (FdCard < 0 || Panels.size() != 2)
        return 0;
    std::lock_guard<std::mutex> commitLock(CommitMu);
    Ioctl(FdCard, DRM_IOCTL_SET_MASTER, nullptr);
    int failed = 0;
    for (DrmPanel& p : Panels)
    {
        // the legacy disable (no framebuffer, no connector) is what the vop2
        // driver takes; its atomic ACTIVE = 0 it can refuse, kept as the fallback
        drm_mode_crtc crtc {};
        crtc.crtc_id = p.CrtcId;
        int r = Ioctl(FdCard, DRM_IOCTL_MODE_SETCRTC, &crtc);
        const char* how = "legacy";
        if (r != 0 && p.PCrtcActive && p.PConnCrtcId)
        {
            uint32_t objs[3] = {p.Plane, p.CrtcId, p.ConnId};
            uint32_t counts[3] = {2, 1, 1};
            uint32_t props[4] = {p.PFbId, p.PCrtcId, p.PCrtcActive, p.PConnCrtcId};
            uint64_t vals[4] = {0, 0, 0, 0};
            drm_mode_atomic a {};
            a.flags = DRM_MODE_ATOMIC_ALLOW_MODESET;
            a.count_objs = 3;
            a.objs_ptr = (uint64_t)(uintptr_t)objs;
            a.count_props_ptr = (uint64_t)(uintptr_t)counts;
            a.props_ptr = (uint64_t)(uintptr_t)props;
            a.prop_values_ptr = (uint64_t)(uintptr_t)vals;
            r = Ioctl(FdCard, DRM_IOCTL_MODE_ATOMIC, &a);
            how = "atomic";
        }
        if (r != 0)
            failed++;
        fprintf(stderr, "drm: %s off (%s): %s\n", p.ConnName.c_str(), how, r == 0 ? "ok" : strerror(errno));
        p.CurSrcW = p.CurSrcH = 0;
        // The legacy disable takes only the CRTC's primary plane off it. A plane of ours
        // that stays bound (an overlay type plane: Qualcomm SDE's DMA pipes) keeps its
        // state through the power down, which resets the display engine's pipes; the
        // relight then carries that state unchanged and the driver only moves its address,
        // never programming the pipe again: a lit panel with no picture (the same lesson as
        // azahar-nano's recoverPanel with its HUD plane). Unbound here, the relight binds it
        // as a new plane with its whole state. Where the disable took it off, nothing is done
        drm_mode_get_plane gp {};
        gp.plane_id = p.Plane;
        if (r == 0 && Ioctl(FdCard, DRM_IOCTL_MODE_GETPLANE, &gp) == 0 && gp.crtc_id == p.CrtcId)
        {
            uint32_t objs[1] = {p.Plane};
            uint32_t counts[1] = {2};
            uint32_t props[2] = {p.PFbId, p.PCrtcId};
            uint64_t vals[2] = {0, 0};
            drm_mode_atomic a {};
            a.flags = DRM_MODE_ATOMIC_ALLOW_MODESET;
            a.count_objs = 1;
            a.objs_ptr = (uint64_t)(uintptr_t)objs;
            a.count_props_ptr = (uint64_t)(uintptr_t)counts;
            a.props_ptr = (uint64_t)(uintptr_t)props;
            a.prop_values_ptr = (uint64_t)(uintptr_t)vals;
            const int u = Ioctl(FdCard, DRM_IOCTL_MODE_ATOMIC, &a);
            fprintf(stderr, "drm: plane %u stayed on %s's CRTC through the disable: unbound (%s), the relight binds it anew\n",
                    p.Plane, p.ConnName.c_str(), u == 0 ? "ok" : strerror(errno));
        }
    }
    // (the kernel puts the DP pixel clock back when it powers the bridge down: the
    // trim is written again after the relight)
    if (LockOn)
        LockRewrite = true;
    return failed;
}

int DrmScanout::Relight()
{
    if (FdCard < 0 || Panels.size() != 2 || !ShownFb)
        return (int)Panels.size();
    std::lock_guard<std::mutex> commitLock(CommitMu);
    Ioctl(FdCard, DRM_IOCTL_SET_MASTER, nullptr);
    // what came in across the off time belongs to no frame
    DrainStaleEvents();
    MissedEvents = false;
    Job j {};
    j.Slot = -1;
    j.FbId = ShownFb;
    j.FenceFd = -1;
    j.SrcW = ShownSrcW;
    j.SrcH = ShownSrcH;
    ForceModeset = true;
    const int64_t t0 = NowUs();
    int r = Commit(j, true, false, 0);
    ForceModeset = false;
    if (r == 0)
    {
        FlipResult res {};
        if (!ReadFlipEvents(res, (int)Panels.size(), 200))
            MissedEvents = true;
    }
    if (r < 0)
    {
        fprintf(stderr, "drm: relight commit failed: %s\n", strerror(-r));
        return (int)Panels.size();
    }
    // the time jumped: the vblank model starts again from the vblanks after the
    // relight (its period kept), and the paired write is checked again (see PairCheck)
    VblRefUs = 0;
    VblPrevUs = 0;
    VblPrevSeq = 0;
    VblLastUs = 0;
    GridSet = false;
    SeedVblanks();
    if (PairCheck && Paired)
    {
        PairState = PairUnchecked;
        PairGuardUs = SplitLatchGuardUs;
        PairTries = 0;
        PairBusyWaits = 0;
    }
    LastCommitUs = NowUs();
    NumRelights++;
    fprintf(stderr, "drm: both panels relit in %.1f ms (relight %d), guard %d us until the paired write is checked again\n",
            (NowUs() - t0) / 1000.0, NumRelights, CurrentGuardUs());
    return 0;
}

void DrmScanout::Reshape(uint32_t w, uint32_t h, int topIndex)
{
    std::lock_guard<std::mutex> commitLock(CommitMu);
    SetScanSize(w, h);
    const int top = topIndex == 1 ? 1 : 0;
    if (top != TopIdx)
    {
        TopIdx = top;
        // (the reference panel is the bottom screen's: its count starts again)
        VblRefUs = 0;
        VblPrevUs = 0;
        VblPrevSeq = 0;
    }
    Configured = false;
    for (DrmPanel& p : Panels)
        p.CurSrcW = p.CurSrcH = 0;
    fprintf(stderr, "drm: layout %ux%u per panel, DS top screen on panel %d: the next flip configures the planes\n",
            BufferWidth(), Panels.empty() ? 0 : Panels[0].ScanH, TopIdx);
}

void DrmScanout::NoteVblank(int panel, int64_t us, uint32_t seq)
{
    if (panel != BottomPanel())
        return;
    VblLastUs = us;
    VblLastSeq = seq;
    if (!GridSet.load(std::memory_order_relaxed))
    {
        // (the grid's phase: the first vblank seen, or the first after a jump of the count)
        GridSeq = seq;
        GridSet = true;
    }
    if (!VblRefUs)
    {
        VblRefUs = us;
        VblRefSeq = seq;
        VblPrevUs = us;
        VblPrevSeq = seq;
        return;
    }
    // The sequence must advance by as many vblanks as the time since the last
    // one holds. A commit whose edge latched the two panels a vblank apart
    // leaves the kernel's count for the panel off by vblanks it never counted
    // (RG DS Plus): the slope from the old reference then said 17.2..18.2 ms
    // for a 16.7 ms panel, and every vblank the pacer aimed at drifted a few
    // ms off the real ones (flips 1.7..5 ms before their target, commits
    // inside the guard). Such a jump starts a new reference; the period
    // measured so far is kept.
    {
        const double cur = VblPeriodUs.load();
        const int64_t span = us - VblPrevUs;
        const uint32_t dprev = seq - VblPrevSeq;
        const int64_t expect = cur > 1.0 ? (int64_t)((double)span / cur + 0.5) : (int64_t)dprev;
        VblPrevUs = us;
        VblPrevSeq = seq;
        if (span >= 0 && (int64_t)dprev != expect)
        {
            if (VblReanchors++ < 8)
                fprintf(stderr, "drm: vblank count moved %u for %.2f ms (%lld periods): new reference\n",
                        dprev, span / 1000.0, (long long)expect);
            VblRefUs = us;
            VblRefSeq = seq;
            // (the count no longer says where the grid is: it starts again from this vblank)
            GridSeq = seq;
            return;
        }
    }
    uint32_t dseq = seq - VblRefSeq;
    if (dseq >= 30)
    {
        // the slope over a long baseline of the kernel's own vblank count: a late
        // wakeup or a skipped vblank does not bend it
        double per = (double)(us - VblRefUs) / (double)dseq;
        const double mode = Panels[panel].ModeHz > 1 ? 1e6 / Panels[panel].ModeHz : 16667.0;
        if (per > mode * 0.9 && per < mode * 1.1)
            VblPeriodUs = per;
        if (dseq > 36000)
        {
            // re-anchor every ten minutes, keeping the period
            VblRefUs = us;
            VblRefSeq = seq;
        }
    }
}

int64_t DrmScanout::NextVblankAfter(int64_t t) const
{
    const int64_t last = VblLastUs.load();
    const double per = VblPeriodUs.load();
    if (!last)
        return t;
    int64_t k = t < last ? 0 : (int64_t)((double)(t - last) / per) + 1;
    if (StrideN > 1)
    {
        // on to the grid: the panel vblank whose count is a whole number of strides from GridSeq
        const uint32_t seq = VblLastSeq.load() + (uint32_t)k;
        const uint32_t off = (GridSeq.load() - seq) % (uint32_t)StrideN;
        k += off;
    }
    return last + (int64_t)(k * per);
}

int64_t DrmScanout::LastVblankUs() const
{
    const int64_t last = VblLastUs.load();
    if (StrideN <= 1 || !last)
        return last;
    // the grid's vblank at or before the last one seen
    const uint32_t back = (VblLastSeq.load() - GridSeq.load()) % (uint32_t)StrideN;
    return last - (int64_t)(back * VblPeriodUs.load());
}

int64_t DrmScanout::FreeRunHoldUntil(int64_t now, int64_t next, int guard) const
{
    // Panels on clocks of their own have two vblank edges per period, the reference one (the
    // bottom panel's, the frame plan's) and the other panel's. A commit written between the
    // two is taken by the panel whose edge comes next and by the other one a whole period
    // later: the two show different frames until the commits move out of that gap (seen as
    // runs of frames with the top 15.6 ms before the bottom after a late frame, whose
    // commit the plain guard held to 0.3 ms past the reference edge, inside the gap of the
    // lock's 1 ms). So the hold covers the whole pair of edges: from `guard` before the
    // first of them to 300 us past the second. Without fresh tracker times (none yet, a
    // sleep) the reference edge alone, as on panels sharing one clock.
    const int64_t plain = next - now < guard ? next + 300 : 0;
    const double per = VblPeriodUs.load();
    const int ref = BottomPanel(), other = ref ^ 1;
    const int64_t tRef = Track[ref].LastUs.load(std::memory_order_relaxed);
    const int64_t tOther = Track[other].LastUs.load(std::memory_order_relaxed);
    if (per <= 0 || tRef <= 0 || tOther <= 0 || now - tRef > 200000 || now - tOther > 200000)
        return plain;
    // where the other panel's edge falls after the reference one, within a period
    double lag = std::fmod((double)(tOther - tRef), per);
    if (lag < 0)
        lag += per;
    const int64_t prev = next - (int64_t)per;   // the reference edge before `now`
    if (lag <= per / 2)
    {
        // the other edge trails by `lag`: the gap runs from the reference edge to it
        const int64_t gapEnd = (int64_t)lag + 300;
        if (now < prev + gapEnd)
            return prev + gapEnd;
        if (next - now < guard)
            return next + gapEnd;
        return 0;
    }
    // the other edge leads by per - lag: the gap runs from it to the reference edge (`guard`
    // already holds the lead, CurrentGuardUs(), and the frame plan aims clear of it)
    if (next - now < guard)
        return next + 300;
    return 0;
}

int DrmScanout::FreeRunLeadUs() const
{
    const double per = VblPeriodUs.load();
    const int ref = BottomPanel(), other = ref ^ 1;
    const int64_t tRef = Track[ref].LastUs.load(std::memory_order_relaxed);
    const int64_t tOther = Track[other].LastUs.load(std::memory_order_relaxed);
    const int64_t now = NowUs();
    if (per <= 0 || tRef <= 0 || tOther <= 0 || now - tRef > 200000 || now - tOther > 200000)
        return 0;
    double lag = std::fmod((double)(tOther - tRef), per);
    if (lag < 0)
        lag += per;
    return lag > per / 2 ? (int)(per - lag) : 0;
}

int DrmScanout::ParseFlipEvents(const char* buf, ssize_t n, FlipResult& res, int got)
{
    int flips = 0;
    ssize_t off = 0;
    while (off + (ssize_t)sizeof(drm_event) <= n)
    {
        const drm_event* e = (const drm_event*)(buf + off);
        if (e->length < sizeof(drm_event) || off + (ssize_t)e->length > n)
            break;
        if (e->type == DRM_EVENT_FLIP_COMPLETE && e->length >= sizeof(drm_event_vblank))
        {
            const drm_event_vblank* v = (const drm_event_vblank*)e;
            int idx = -1;
            for (int i = 0; i < (int)Panels.size(); i++)
                if (Panels[i].CrtcId == v->crtc_id) idx = i;
            if (idx < 0)
                idx = (got + flips) < 2 ? (got + flips) : 1;    // no CRTC id in the event: arrival order
            int64_t us = (int64_t)v->tv_sec * 1000000LL + v->tv_usec;
            uint32_t seq = v->sequence;
            if (Single)
            {
                // one CRTC, one event: the flip of both logical panels
                res.FlipUs[0] = res.FlipUs[1] = us;
                res.Seq[0] = res.Seq[1] = seq;
                NoteVblank(0, us, seq);
                NoteVblank(1, us, seq);
                flips += 2;
                off += e->length;
                continue;
            }
            if (idx < 2)
            {
                // a stamp that did not move since the last flip of this panel (two in a
                // row the first time: the CRTC does not count its vblanks by itself)
                const bool same = LastStampUs[idx] && us == LastStampUs[idx] && seq == LastStampSeq[idx];
                LastStampUs[idx] = us;
                LastStampSeq[idx] = seq;
                if (!StaleStamps[idx])
                {
                    LastStampRepeats[idx] = same ? LastStampRepeats[idx] + 1 : 0;
                    if (LastStampRepeats[idx] >= 2)
                    {
                        StaleStamps[idx] = true;
                        StartVblankTrackers();
                        fprintf(stderr, "drm: %s's flip events carry a stamp that does not move (seq %u): a vblank "
                                        "tracker per panel keeps the counting on, a stamp that still did not move is "
                                        "read with a WAIT_VBLANK query\n", Panels[idx].ConnName.c_str(), seq);
                    }
                }
                // (panels on clocks of their own: a flip never lands on the vblank of the one
                // before it, so a stamp that did not move is stale even the first time; seen on
                // the DP panel while the two panels' vblanks fell within ~0.2 ms of each other,
                // where the frame plan then took the frame for a lost vblank and the autoskip
                // ran a catch-up frame, about 20 times in 3 minutes of Pokemon)
                if ((StaleStamps[idx] || FreeRun) && same)
                {
                    int64_t qus = 0;
                    uint32_t qseq = 0;
                    if (QueryLastVblank(idx, qus, qseq))
                    {
                        us = qus;
                        seq = qseq;
                    }
                    else
                        us = NowUs();   // (the arrival: late by the wake up at most)
                }
            }
            res.FlipUs[idx] = us;
            res.Seq[idx] = seq;
            NoteVblank(idx, us, seq);
            flips++;
        }
        off += e->length;
    }
    return flips;
}

bool DrmScanout::ReadFlipEvents(FlipResult& res, int want, int timeoutMs)
{
    int got = 0;
    const int64_t deadline = NowUs() + (int64_t)timeoutMs * 1000;
    while (got < want)
    {
        int64_t left = (deadline - NowUs()) / 1000;
        if (left <= 0)
            return false;
        pollfd pfd {FdCard, POLLIN, 0};
        if (poll(&pfd, 1, (int)left) <= 0)
            continue;
        alignas(8) char buf[1024];
        ssize_t n = read(FdCard, buf, sizeof(buf));
        if (n <= 0)
            continue;
        got += ParseFlipEvents(buf, n, res, got);
    }
    return true;
}

void DrmScanout::DrainStaleEvents()
{
    for (;;)
    {
        pollfd pfd {FdCard, POLLIN, 0};
        if (poll(&pfd, 1, 0) <= 0)
            return;
        alignas(8) char buf[1024];
        ssize_t n = read(FdCard, buf, sizeof(buf));
        if (n <= 0)
            return;
        // the vblank model still learns from them; the frame they belonged to is long reported
        FlipResult stale;
        int flips = ParseFlipEvents(buf, n, stale, 0);
        if (flips)
            fprintf(stderr, "drm: dropped %d late flip events\n", flips);
    }
}

void DrmScanout::NoteCommitCost(int64_t us)
{
    CostRing[CostCount++ % kCostRing] = (int32_t)std::min<int64_t>(us, 1000000);
    if (CostCount % 32 && CostCount > 64)
        return;
    const int n = std::min(CostCount, kCostRing);
    const int32_t longest = *std::max_element(CostRing, CostRing + n);
    CostMaxUs = longest;
    // (the commits of the first second keep the guard's hold: too few to go by)
    if (CostCount >= 64)
        PairHoldUs = std::clamp(longest + kPairHoldPadUs, kPairHoldMinUs, SplitLatchGuardUs);
}

bool DrmScanout::CheckPairedWrite()
{
    // a vblank far enough ahead to sleep to 1.5 ms before it
    const int64_t edge = NextVblankAfter(NowUs() + kPairCheckLeadUs + 500);
    const int64_t at = edge - kPairCheckLeadUs;
    timespec ts;
    ts.tv_sec = at / 1000000;
    ts.tv_nsec = (at % 1000000) * 1000;
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
    {
        // in flight for the frame plan like a frame: a job queued now flips after it
        std::lock_guard<std::mutex> lk(Mu);
        InFlight++;
        InFlightFlipUs = edge;
    }
    if (MissedEvents)
    {
        DrainStaleEvents();
        MissedEvents = false;
    }
    // the frame on both panels already, committed again: nothing changes on them
    Job j {};
    j.Slot = -1;
    j.FbId = ShownFb;
    j.FenceFd = -1;
    j.SrcW = ShownSrcW;
    j.SrcH = ShownSrcH;
    std::unique_lock<std::mutex> commitLock(CommitMu);
    const int64_t c0 = NowUs();
    const int64_t dist = NextVblankAfter(c0) - c0;
    const int64_t cpu0 = ThreadCpuUs();
    const int r = Commit(j, false, false, 0);
    const int64_t cost = ThreadCpuUs() - cpu0;
    commitLock.unlock();
    FlipResult res {};
    const bool events = r == 0 && ReadFlipEvents(res, (int)Panels.size(), 200);
    if (r == 0 && !events)
        MissedEvents = true;
    LastCommitUs = c0;
    {
        std::lock_guard<std::mutex> lk(Mu);
        InFlight--;
        InFlightFlipUs = 0;
    }
    Cv.notify_all();
    PairTries++;
    const double P = VblPeriodUs.load();
    const bool apart = events && Panels.size() == 2 && res.FlipUs[0] && res.FlipUs[1] &&
                       std::abs(res.FlipUs[0] - res.FlipUs[1]) > (int64_t)(P * 0.5);
    const bool fair = dist >= kPairCheckMinUs && dist <= kPairCheckMaxUs;
    int verdict = PairUnchecked;
    if (r != 0)
        verdict = PairTries >= kPairMaxTries ? PairMissing : PairUnchecked;
    else if (apart || (fair && cost >= kPairSpinUs))
        verdict = PairMissing;
    else if (fair && cost < kPairOneWriteUs)
        verdict = PairSeen;
    else if (PairTries >= kPairMaxTries)
        verdict = PairMissing;      // (never a clear answer: the safe guard)
    if (verdict == PairUnchecked)
    {
        fprintf(stderr, "drm: paired write check %d: commit %.2f ms before the edge took %.2f ms of CPU%s, no answer, again\n",
                PairTries, dist / 1000.0, cost / 1000.0, r != 0 ? " (failed)" : "");
        return false;
    }
    PairState = verdict;
    if (verdict == PairSeen)
    {
        PairGuardUs = 0;
        fprintf(stderr, "drm: the panels latch from one config done write (check commit %.2f ms before the edge took %.2f ms of CPU): guard %d us\n",
                dist / 1000.0, cost / 1000.0, CurrentGuardUs());
    }
    else
    {
        PairGuardUs = SplitLatchGuardUs;
        fprintf(stderr, "drm: the kernel writes the panels' config done bits one after the other (check commit %.2f ms before the edge took %.2f ms of CPU%s): guard %d us, held\n",
                dist / 1000.0, cost / 1000.0, apart ? ", the panels latched it a vblank apart" : "", CurrentGuardUs());
    }
    return true;
}

void DrmScanout::FlipThreadMain()
{
    pthread_setname_np(pthread_self(), "mn-flip");
    if (RealTime)
    {
        // above the emulator and the render worker (80): a finished frame is
        // committed even while every core runs one of them
        sched_param sp {};
        sp.sched_priority = FlipPrio;
        if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0)
            fprintf(stderr, "drm: flip thread SCHED_FIFO %d denied: %s\n", FlipPrio, strerror(errno));
    }

    for (;;)
    {
        // the paired write check (see PairCheck): when no frame waits to be
        // shown, or first anyway once frames kept waiting for a while
        if (PairCheck && Paired && Configured && ShownFb && VblLastUs.load() && PairState.load() == PairUnchecked)
        {
            bool idle;
            {
                std::lock_guard<std::mutex> lk(Mu);
                idle = Jobs.empty() && !Quit;
            }
            if (idle || PairBusyWaits >= kPairBusyMax)
            {
                PairBusyWaits = 0;
                CheckPairedWrite();
            }
            else
                PairBusyWaits++;
        }
        Job job;
        {
            std::unique_lock<std::mutex> lk(Mu);
            Cv.wait(lk, [this] { return Quit || !Jobs.empty(); });
            if (Quit && Jobs.empty())
                return;
            job = Jobs.front();
            Jobs.pop_front();
            InFlight++;
        }

        FlipResult res = job.Timing;
        res.Slot = job.Slot;

        // wait for the GPU here rather than in the kernel, so the CRTC
        // programming happens at a known moment the guard below can place
        if (job.FenceFd >= 0)
        {
            pollfd pfd {job.FenceFd, POLLIN, 0};
            for (int t = 0; t < 100; t++)
                if (poll(&pfd, 1, 20) > 0) break;
            // the signal time recorded in the sync file: this thread may only
            // have looked after the previous commit landed
            int64_t sig = FenceSignalUs(job.FenceFd);
            res.FenceUs = sig ? sig : NowUs();
        }
        else
            // complete before it was handed over: the CPU saw it finish, or it
            // was already when submitted
            res.FenceUs = job.Timing.FenceUs ? job.Timing.FenceUs : job.Timing.SubmitUs;

        // keep the ioctl clear of the vblank edge: a kernel that writes the
        // config done bits of the two CRTCs one after the other latches the
        // panels a frame apart when the edge falls between them (on the RG DS
        // Plus every commit closer than 2.4 ms; the 1000 us drastic-nano keeps
        // were not enough there). With one write (KernelLatchesPairs) a commit
        // too late for the edge lands at the vblank after on its own, so it is
        // issued at once (CurrentHoldUs): fences 0.5 to 0.9 ms before the edge
        // that the 0.7 ms guard plus this thread's wake up held for the vblank
        // after now make their own (Pokemon White 2: 11 of ~24 repeated vblanks
        // in 180 s).
        // a pause long enough for the CRTCs to have been off and on again (a
        // suspend): what the check saw may no longer hold, the safe guard until
        // it has been checked again
        if (PairCheck && Paired && PairState.load() == PairSeen && LastCommitUs && NowUs() - LastCommitUs > kPairGapUs)
        {
            PairState = PairUnchecked;
            PairGuardUs = SplitLatchGuardUs;
            PairTries = 0;
            fprintf(stderr, "drm: no commit for %.1f s: the paired write is checked again, guard %d us until then\n",
                    (NowUs() - LastCommitUs) / 1e6, CurrentGuardUs());
        }
        const int guard = CurrentHoldUs();
        if ((guard > 0 || StrideN > 1) && VblLastUs.load())
        {
            int64_t now = NowUs();
            int64_t next = NextVblankAfter(now);
            int64_t until = 0;
            if (FreeRun)
                until = FreeRunHoldUntil(now, next, guard);
            else if (StrideN > 1)
            {
                // the grid vblank the commit can still make (clear of the guard), and the panel
                // vblank before it: written before that one, the frame would be shown from it,
                // a refresh early, and the frame before it a refresh short
                const int64_t grid = NextVblankAfter(now + guard);
                const int64_t open = grid - (int64_t)VblPeriodUs.load() + 300;
                if (open > now)
                    until = open;
            }
            else if (next - now < guard)
                until = next + 300;
            if (until > now)
            {
                timespec ts;
                ts.tv_sec = until / 1000000;
                ts.tv_nsec = (until % 1000000) * 1000;
                clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
                res.GuardHold = true;
            }
        }

        {
            // the vblank this commit lands on (the guard keeps it clear of the edge)
            std::lock_guard<std::mutex> lk(Mu);
            InFlightFlipUs = NextVblankAfter(NowUs());
        }
        const bool config = !Configured;
        if (MissedEvents)
        {
            DrainStaleEvents();
            MissedEvents = false;
        }
        // (a smoothed frame: its in-between image first, on the frame's vblank)
        Job shown = job;
        if (job.LeadFb) [[unlikely]]
        {
            shown.FbId = job.LeadFb;
            shown.SrcW = job.LeadSrcW;
            shown.SrcH = job.LeadSrcH;
            res.Lead = true;
        }
        std::unique_lock<std::mutex> commitLock(CommitMu);
        res.CommitUs = NowUs();
        const int64_t cpu0 = ThreadCpuUs();
        int r = Commit(shown, config, false, 0);
        const int64_t cpuCost = ThreadCpuUs() - cpu0;
        commitLock.unlock();
        LastCommitUs = res.CommitUs;
        if (r == 0 || r == 1)
        {
            // what both panels show from now on (the paired write check commits it again)
            ShownFb = shown.FbId;
            ShownSrcW = shown.SrcW;
            ShownSrcH = shown.SrcH;
            if (!config && r == 0)
                NoteCommitCost(cpuCost);
            if (config)
            {
                Configured = true;
                fprintf(stderr, "drm: configuration commit landed (both planes on one buffer)\n");
            }
            if (r == 0)
            {
                res.HasFlipTime = ReadFlipEvents(res, (int)Panels.size(), 200);
                if (res.HasFlipTime)
                    PlaceEarlyStamps(res);
                // A kernel that programs the CRTCs one after the other latches one
                // panel a vblank after the other for a commit too close to the edge
                // (RG DS Plus without the paired write: every commit within 2.4 ms
                // of the vblank, none past 2.5 ms). Such a pair raises the guard to
                // that distance and a bit, at most 4 ms, whatever the kernel claimed
                // (--guard-us 0 turns the guard and this off).
                if (GuardUs > 0 && !FreeRun && res.HasFlipTime && Panels.size() == 2 && res.FlipUs[0] && res.FlipUs[1])
                {
                    const double P = VblPeriodUs.load();
                    const int64_t first = std::min(res.FlipUs[0], res.FlipUs[1]);
                    const int64_t last = std::max(res.FlipUs[0], res.FlipUs[1]);
                    const int64_t lead = first - res.CommitUs;
                    // (a vblank apart: one period, the panels' vblanks being in step; flips a
                    // part of a period apart are panels not in step, say two command mode
                    // panels after their modeset, and tell nothing about the commit's timing)
                    const int64_t apart = last - first;
                    if (apart > (int64_t)(P * 0.5) && std::abs((double)apart - P) < P * 0.1 && lead > 0 &&
                        lead < (int64_t)(P * 0.5))
                    {
                        // seen paired and split anyway: the kernel writes port by port
                        // now (see PairCheck), its guard at once
                        if (PairCheck && Paired && PairState.load() == PairSeen)
                        {
                            PairState = PairMissing;
                            PairGuardUs = SplitLatchGuardUs;
                            fprintf(stderr, "drm: panels latched a vblank apart, commit %.2f ms before the edge, although the check saw one write: guard %.2f ms, held\n",
                                    lead / 1000.0, CurrentGuardUs() / 1000.0);
                        }
                        const int g = (int)std::min<int64_t>(4000, lead + 400);
                        if (g > CurrentGuardUs())
                        {
                            LearntGuardUs = g;
                            fprintf(stderr, "drm: panels latched a vblank apart, commit %.2f ms before the edge: guard now %.2f ms\n",
                                    lead / 1000.0, g / 1000.0);
                        }
                    }
                }
                if (!res.HasFlipTime)
                {
                    fprintf(stderr, "drm: flip events missing for slot %d\n", job.Slot);
                    MissedEvents = true;
                }
            }
            if (r == 1)
            {
                res.FlipUs[0] = res.FlipUs[1] = NowUs();
                res.HasFlipTime = true;
            }
            res.Ok = true;
        }
        else
        {
            NumCommitErrors++;
            static int64_t lastLog = 0;
            if (res.CommitUs - lastLog > 1000000)
            {
                lastLog = res.CommitUs;
                fprintf(stderr, "drm: atomic commit failed: %s (config %d)\n", strerror(-r), config ? 1 : 0);
            }
        }
        if (job.FenceFd >= 0)
            close(job.FenceFd);

        if (job.LeadFb && res.Ok) [[unlikely]]
        {
            // the frame's result goes out now (the pacer sees its flip as always); the
            // frame stays in flight until its own image is up
            {
                std::lock_guard<std::mutex> lk(Mu);
                Results.push_back(res);
            }
            Cv.notify_all();
            CommitFollow(job, res);
            {
                std::lock_guard<std::mutex> lk(Mu);
                InFlight--;
                InFlightFlipUs = 0;
            }
            Cv.notify_all();
            continue;
        }
        {
            std::lock_guard<std::mutex> lk(Mu);
            InFlight--;
            InFlightFlipUs = 0;
            Results.push_back(res);
        }
        Cv.notify_all();
    }
}

void DrmScanout::CommitFollow(const Job& job, const FlipResult& lead)
{
    FlipResult res {};
    res.Slot = -1;
    res.Follow = true;
    res.FrameStartUs = lead.FrameStartUs;
    res.FrameNo = lead.FrameNo;
    res.FenceUs = lead.FenceUs;
    // The lead went up at the frame's vblank: this commit lands on the panel's next
    // vblank, one refresh later, when it is written clear of that edge. Too late for it
    // (the lead's flip came very late), the lead stays up for the frame (no commit that
    // could land on the next frame's vblank and push that frame back)
    const double per = VblPeriodUs.load();
    const int64_t last = VblLastUs.load();
    const int64_t now = NowUs();
    const int guard = std::max(0, CurrentHoldUs());
    int64_t next = 0;
    if (last && per > 0.0)
        next = last + (int64_t)(std::ceil((double)(now - last) / per) * per);
    if (!next || next - now < guard + 300)
    {
        NumFollowSkipped++;
        res.FollowSkipped = true;
        std::lock_guard<std::mutex> lk(Mu);
        Results.push_back(res);
        return;
    }
    // (the fence landed before the lead's commit, and its file is closed: none here)
    Job own = job;
    own.FenceFd = -1;
    std::unique_lock<std::mutex> commitLock(CommitMu);
    res.CommitUs = NowUs();
    const int r = Commit(own, false, false, 0);
    commitLock.unlock();
    LastCommitUs = res.CommitUs;
    if (r == 0 || r == 1)
    {
        ShownFb = job.FbId;
        ShownSrcW = job.SrcW;
        ShownSrcH = job.SrcH;
        if (r == 0)
        {
            res.HasFlipTime = ReadFlipEvents(res, (int)Panels.size(), 200);
            if (res.HasFlipTime)
                PlaceEarlyStamps(res);
            else
                MissedEvents = true;
        }
        res.Ok = true;
    }
    else
    {
        NumCommitErrors++;
        static int64_t lastLog = 0;
        if (res.CommitUs - lastLog > 1000000)
        {
            lastLog = res.CommitUs;
            fprintf(stderr, "drm: the second commit of a smoothed frame failed: %s (%.2f ms after the lead's commit)\n",
                    strerror(-r), (res.CommitUs - lead.CommitUs) / 1000.0);
        }
    }
    std::lock_guard<std::mutex> lk(Mu);
    Results.push_back(res);
}

void DrmScanout::Queue(int slot, const DrmBuffer& buf, int fenceFd, const FlipResult& timing, const DrmBuffer* lead)
{
    {
        std::lock_guard<std::mutex> lk(Mu);
        Job j;
        j.Slot = slot;
        j.FbId = buf.FbId;
        j.FenceFd = fenceFd;
        j.Timing = timing;
        j.SrcW = buf.SrcW;
        j.SrcH = buf.SrcH;
        if (lead && lead->FbId && StrideN > 1) [[unlikely]]
        {
            j.LeadFb = lead->FbId;
            j.LeadSrcW = lead->SrcW;
            j.LeadSrcH = lead->SrcH;
        }
        Jobs.push_back(j);
    }
    Cv.notify_all();
}

int64_t DrmScanout::EarliestQueuedFlipUs(int64_t now)
{
    std::lock_guard<std::mutex> lk(Mu);
    const int n = (int)Jobs.size() + InFlight;
    if (n == 0 || !VblLastUs.load())
        return 0;
    const int64_t P = (int64_t)PeriodUs();
    int64_t first;
    if (InFlight && InFlightFlipUs)
        first = InFlightFlipUs;
    else
        first = NextVblankAfter(now + std::max(0, CurrentGuardUs()));
    return first + (int64_t)(n - 1) * P;
}

int64_t DrmScanout::ExpectedQueuedFlipUs(int64_t now, int64_t lastFenceUs)
{
    std::lock_guard<std::mutex> lk(Mu);
    const int n = (int)Jobs.size() + InFlight;
    if (n == 0 || !VblLastUs.load())
        return 0;
    const int64_t guard = std::max(0, CurrentGuardUs());
    int64_t t = 0;
    int waiting = n;
    if (InFlight && InFlightFlipUs)
    {
        // committed: its vblank is known
        t = InFlightFlipUs;
        waiting--;
    }
    for (int i = 0; i < waiting; i++)
    {
        // committed once its fence landed and the frame before it flipped
        const int64_t fence = i == waiting - 1 ? std::max(now, lastFenceUs) : now;
        t = NextVblankAfter(std::max(fence, t) + guard);
    }
    return t;
}

int DrmScanout::Outstanding()
{
    std::lock_guard<std::mutex> lk(Mu);
    return (int)Jobs.size() + InFlight;
}

bool DrmScanout::WaitOutstanding(int max)
{
    std::unique_lock<std::mutex> lk(Mu);
    Cv.wait(lk, [this, max] { return Quit || (int)Jobs.size() + InFlight <= max; });
    return !Quit;
}

void DrmScanout::TakeResults(std::vector<FlipResult>& out)
{
    std::lock_guard<std::mutex> lk(Mu);
    out.insert(out.end(), Results.begin(), Results.end());
    Results.clear();
}

void DrmScanout::PlaceEarlyStamps(FlipResult& res)
{
    for (int i = 0; i < (int)Panels.size() && i < 2; i++)
    {
        if (!res.FlipUs[i] || res.FlipUs[i] >= res.CommitUs)
            continue;
        double per = VblPeriodUs.load();
        if (FreeRun)
        {
            // (each panel at its own rate: its tracker's period, else its mode's)
            const double t = Track[i].PerUs.load(std::memory_order_relaxed);
            per = t > 1.0 ? t : Panels[i].ModeHz > 1.0 ? 1e6 / Panels[i].ModeHz : per;
        }
        if (per < 1000.0)
            continue;
        const int64_t before = res.CommitUs - res.FlipUs[i];
        const int64_t k = (int64_t)((double)before / per) + 1;
        res.FlipUs[i] += (int64_t)std::llround((double)k * per);
        res.Seq[i] += (uint32_t)k;
        EarlyStamps++;
        if (!EarlyTold[i])
        {
            EarlyTold[i] = true;
            fprintf(stderr, "drm: %s's flip event carries a vblank %.2f ms before its commit (a frame sent between two "
                            "vblanks): such a flip is taken at the first vblank after the commit\n",
                    Panels[i].ConnName.c_str(), before / 1000.0);
        }
    }
}

void DrmScanout::Shutdown()
{
    StopVblankTrackers();
    StopVblankLock();
    if (FlipThread.joinable())
    {
        // let queued frames land first
        WaitOutstanding(0);
        {
            std::lock_guard<std::mutex> lk(Mu);
            Quit = true;
        }
        Cv.notify_all();
        FlipThread.join();
    }
    if (EarlyStamps)
        fprintf(stderr, "drm: %llu flip stamps came before their commit, taken at the vblank after it\n",
                (unsigned long long)EarlyStamps);
    EarlyStamps = 0;
    for (uint32_t& b : ModeBlob)
    {
        if (b && FdCard >= 0)
        {
            drm_mode_destroy_blob db {};
            db.blob_id = b;
            Ioctl(FdCard, DRM_IOCTL_MODE_DESTROYPROPBLOB, &db);
        }
        b = 0;
    }
    if (FdCard >= 0)
    {
        close(FdCard);
        FdCard = -1;
    }
}

}
