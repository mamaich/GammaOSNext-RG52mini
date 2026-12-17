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

// Direct DRM/KMS scanout of both DS screens.
//
// Both panels scan ONE tall framebuffer (top screen in rows [0,H), bottom
// screen in rows [H,2H)), each panel's plane cropping its half through SRC_Y,
// and every frame is presented with a single atomic commit that flips both
// planes. On the RK3568 the two DSI panels only latch in step when both scan
// the same buffer from the AFBC capable Cluster planes (gammaos-nano
// NanoMenuDrm.cpp, drmAtomicDualFlipCluster); the Smart planes carry a per
// video port output offset that shows the screens one frame apart.
//
// Commits are issued as blocking ioctls from a real time flip thread, after
// the frame's render fence has signalled and clear of the vblank edge (a
// kernel that flushes the two CRTCs one after the other latches the panels
// a frame apart when a vblank falls between them; the GammaOS RG DS Plus
// kernel writes both config done bits at once, so its guard is only the
// time the commit takes to program the CRTCs). The kernel's own nonblocking
// commit worker runs at normal priority and was measured landing flips a
// vblank late under emulator load.
//
// Only kernel UAPI ioctls are used (no libdrm), the way NanoMenuDrm does it.

#ifndef MELONDS_NANO_DRMSCANOUT_H
#define MELONDS_NANO_DRMSCANOUT_H

#include <stdint.h>
#include <sys/types.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace MelonNano
{

struct DrmPanel
{
    uint32_t ConnId = 0;
    std::string ConnName;
    uint32_t CrtcId = 0;
    int CrtcIndex = -1;         // VOP video port
    uint32_t Width = 0, Height = 0;
    // the panel's part of the scanout buffer, which the plane scales to
    // Width x Height (the same size unless SetScanSize() chose another)
    uint32_t ScanW = 0, ScanH = 0;
    double ModeHz = 0;
    bool CrtcActive = false;    // a mode is already set (left by the home)
    // the source size the plane was last committed with (0: not known)
    uint32_t CurSrcW = 0, CurSrcH = 0;
    uint8_t ModeInfo[68] {};    // struct drm_mode_modeinfo, used when the CRTC is off
    int MountDeg = 0;           // panel mount rotation (persist.gsf.rot.<port>)
    // the mount in quarter turns (0, 1 = 90, 2 = 180, 3 = 270) and whether it is a quarter
    // turn: a portrait panel mounted landscape (the Duo Lite's top DSI panel, its install
    // orientation 90), whose part of the scanout image holds the picture turned so that
    // its top runs along the first column; ScanW x ScanH stay the part as it scans,
    // UprightW() x UprightH() is the picture the player sees
    int Quarters() const { return MountDeg == 90 ? 1 : MountDeg == 180 ? 2 : MountDeg == 270 ? 3 : 0; }
    bool QuarterTurn() const { return MountDeg == 90 || MountDeg == 270; }
    uint32_t UprightW() const { return QuarterTurn() ? ScanH : ScanW; }
    uint32_t UprightH() const { return QuarterTurn() ? ScanW : ScanH; }
    // the panel's own size as the player sees it
    uint32_t UprightWidth() const { return QuarterTurn() ? Height : Width; }
    uint32_t UprightHeight() const { return QuarterTurn() ? Width : Height; }
    bool IsDp = false;          // a DisplayPort connector

    // the plane we scan from and its properties
    uint32_t Plane = 0;
    bool PlaneIsCluster = false;
    std::vector<uint64_t> Modifiers;    // ABGR8888 modifiers the plane takes
    // the most the plane reduces a source by (4: a quarter of its size
    // across and down) and its largest source rectangle; 0 where the
    // driver does not say (SCALE_RATE, INPUT_WIDTH / INPUT_HEIGHT)
    uint32_t MaxReduce = 0, MaxInW = 0, MaxInH = 0;
    // the most it enlarges a source by (the other end of SCALE_RATE; 0 where not said)
    uint32_t MaxEnlarge = 0;
    uint32_t PFbId = 0, PCrtcId = 0, PCrtcX = 0, PCrtcY = 0, PCrtcW = 0, PCrtcH = 0;
    uint32_t PSrcX = 0, PSrcY = 0, PSrcW = 0, PSrcH = 0;
    uint32_t PInFence = 0, PRotation = 0, PBlend = 0, PAlpha = 0;
    uint64_t BlendNone = 0;     // the opaque entry of the blending property ("pixel blend mode" or SDE's blend_op)
    bool HasBlendNone = false;
    uint64_t AlphaMax = 0xffff; // the top of the plane's alpha range (fully opaque)

    // CRTC / connector props for a modeset when the CRTC is off
    uint32_t PCrtcActive = 0, PCrtcModeId = 0, PConnCrtcId = 0;
};

// A framebuffer the caller allocated (a dma-buf the GPU renders into).
struct DrmBuffer
{
    int DmaBufFd = -1;
    uint32_t Width = 0, Height = 0;     // the whole tall buffer
    uint32_t Pitch = 0, Offset = 0;
    uint64_t Modifier = 0;
    uint32_t FbId = 0;
    uint32_t Gem = 0;
    bool Dumb = false;          // Gem is a dumb buffer we created
    uint64_t Size = 0;
    // the frame in it fills only this much of each panel's part, from the
    // part's top left (0: all of it): the planes show that rectangle. Set
    // by whoever wrote the frame, before Queue() (planes that scale only)
    uint32_t SrcW = 0, SrcH = 0;
};

// What the flip thread reports for one presented frame.
struct FlipResult
{
    int Slot = -1;
    int64_t FrameStartUs = 0;   // input sampled, emulation started
    int64_t EmuDoneUs = 0;      // RunFrame returned
    int64_t SubmitUs = 0;       // the frame's last command buffer submitted (render worker)
    int64_t FenceUs = 0;        // render fence signalled; preset when the CPU waited for it
    int64_t CommitUs = 0;       // atomic ioctl issued
    int64_t FlipUs[2] {};       // per panel flip complete (kernel vblank timestamp)
    uint32_t Seq[2] {};         // per panel vblank sequence
    int64_t TargetUs = 0;       // the vblank the pacer aimed for
    int64_t PlanFenceUs = 0;    // the fence time the pacer planned with
    uint64_t PreTick = 0;       // the last GPU submission before the frame started (its own work queues behind it)
    int PostKind = -1;          // what the GPU work queued between the last hand over and the frame start held (main.cpp, post)
    int64_t FrameNo = -1;       // the emulated frame's number (main.cpp, kinds by position)
    int SceneScale = 0;         // the scale of the 3D layer the frame composed (main.cpp, GPU times by scale)
    bool GuardHold = false;     // the commit was held past a vblank edge
    bool Reach = false;         // aimed a vblank earlier than the full model allowed (main.cpp, reach)
    bool LastChance = false;    // aimed at the vblank the model skipped, on the median work (main.cpp)
    bool Ok = false;
    bool HasFlipTime = false;   // FlipUs[] holds this commit's flip times (events can go missing)
    // motion smoothing (Queue() with a lead image): Lead, the frame's in-between image
    // went to the panels at its vblank (FlipUs[] are its flips) and the frame's own image
    // follows a panel refresh later; Follow, a result of its own for that second commit
    // (Slot -1: nothing to free, only the statistics), FollowSkipped when it could not be
    // made in time and the in-between image stayed up for the whole frame
    bool Lead = false;
    bool Follow = false;
    bool FollowSkipped = false;
};

class DrmScanout
{
public:
    DrmScanout() = default;
    ~DrmScanout();

    // Opens the card, finds two connected panels and a plane for each, and
    // the ABGR8888 modifiers both planes accept. topIndex picks which panel
    // shows the DS top screen (-1: persist.gammaos.nano.primary_display).
    bool Init(int topIndex, bool allowSmart);
    void Shutdown();

    int Fd() const { return FdCard; }
    int NumPanels() const { return (int)Panels.size(); }
    const DrmPanel& Panel(int i) const { return Panels[i]; }
    int TopPanel() const { return TopIdx; }
    int BottomPanel() const { return TopIdx ^ 1; }
    // GammaOS's top panel, the primary display: the panel persist.gammaos.nano.primary_display
    // names by its place among the panels found (the first one unless it says 1). It is where
    // the home has its main screen and where the DS top screen is before any swap, and it
    // stays that panel whatever the DS screens do: what belongs to the physical panel (its
    // colour calibration, PanelColour.h) goes by it, not by TopPanel()
    int PrimaryPanel() const { return PrimaryIdx; }
    bool UsingCluster() const { return Panels.size() == 2 && Panels[0].PlaneIsCluster && Panels[1].PlaneIsCluster; }

    // ABGR8888 modifiers every chosen plane accepts
    std::vector<uint64_t> CommonModifiers() const;

    // the tall buffer: width of the wider panel part, both heights stacked
    uint32_t BufferWidth() const;
    uint32_t BufferHeight() const;
    // row of the buffer where panel i's half starts
    uint32_t PanelRow(int i) const { return i == TopIdx ? 0 : Panels[TopIdx].ScanH; }
    // Each panel's part of the buffer becomes w x h, which its plane scales
    // to the panel (0, 0: the panel size again). Before the buffers are
    // made; the configuration test (TestConfig) tells whether the planes
    // take the scale.
    void SetScanSize(uint32_t w, uint32_t h);
    bool PlanesScale() const;
    // panel i's plane can show a w x h part of the buffer on the whole
    // panel by the limits it states (see DrmPanel::MaxReduce; the
    // configuration test has the last word)
    bool PlaneTakes(int i, uint32_t w, uint32_t h) const;

    // allocates a dumb buffer of at least `bytes` (rows of `width` 32 bit
    // pixels) and exports it as a dma-buf: scanout memory the GPU imports
    bool CreateDumb(uint32_t width, uint64_t bytes, DrmBuffer& buf);
    // imports a dma-buf as a framebuffer (PRIME + ADDFB2 with the modifier)
    bool ImportBuffer(DrmBuffer& buf);
    void ReleaseBuffer(DrmBuffer& buf);

    // checks the first configuration commit with TEST_ONLY
    bool TestConfig(const DrmBuffer& buf);
    // the same with a w x h source rectangle of each panel's part shown on the
    // whole panel (a frame composed smaller, enlarged by the plane): whether the
    // planes take it. Only asked of planes that say they enlarge (MaxEnlarge)
    bool TestEnlarged(const DrmBuffer& buf, uint32_t w, uint32_t h);

    // Hands a frame to the flip thread. fenceFd (owned by the callee from
    // here on) is the render completion sync file, -1 when already done.
    // With `lead` (motion smoothing, a panel that refreshes Stride() times a DS frame) the
    // lead image is committed the way the frame would be (on the grid) and the frame's own
    // image right after its flip, for the next panel refresh: the panels show the lead for
    // one refresh, then the frame. Both share the fence. Without, exactly as before
    void Queue(int slot, const DrmBuffer& buf, int fenceFd, const FlipResult& timing, const DrmBuffer* lead = nullptr);
    // smoothed frames whose second commit could not be made in time (the stats)
    uint64_t FollowsSkipped() const { return NumFollowSkipped.load(); }
    // frames handed over but not yet on screen
    int Outstanding();
    // waits until at most `max` frames are outstanding (false on shutdown)
    bool WaitOutstanding(int max);
    // collects the frames that reached the screen since the last call
    void TakeResults(std::vector<FlipResult>& out);

    // vblank model (from the flip events): period and a recent vblank time. With a stride
    // (Stride(): a panel refreshing a whole number of times per DS frame, the regular Retroid
    // Pocket Duo's 120 Hz panels) these are the vblanks a frame is shown from, every Stride-th
    // of the panel's: the period is Stride panel periods, the last vblank and the next ones
    // are on that grid, so the frame plan works as on a panel at the DS rate
    double PeriodUs() const { return VblPeriodUs.load() * StrideN; }
    int64_t LastVblankUs() const;
    // the first predicted vblank (of the grid) strictly after `t`
    int64_t NextVblankAfter(int64_t t) const;
    // the panel's own refresh period, us
    double PanelPeriodUs() const { return VblPeriodUs.load(); }
    // panel vblanks per DS frame: 1, or N where both panels refresh at N times the DS rate
    // (within kStrideTolerance) and share one clock; each frame is then held exactly N
    // refreshes: commits are written only within the last panel period before a grid vblank,
    // so none lands on a vblank between two of the grid
    int Stride() const { return StrideN; }

    // keep commits this far clear of a vblank edge (at least); below 0 Init
    // picks it: PairedLatchGuardUs when the kernel latches both CRTCs of a
    // commit from one write, SplitLatchGuardUs when it does not
    int GuardUs = -1;
    bool Paired = false;        // the kernel latches the CRTCs of a commit together
    // The two panels refresh from clocks of their own (modes at different rates): their
    // vblanks drift past each other, each panel shows a commit at its own next vblank,
    // and a pair of flips a vblank apart is the drift, not a late commit (no guard is
    // learnt from it). The vblank model follows the bottom panel as always
    bool FreeRunning() const { return FreeRun; }
    static constexpr int PairedLatchGuardUs = 700;
    static constexpr int SplitLatchGuardUs = 2500;
    // the kernel writes the config done bits of all CRTCs of one commit at once
    static bool KernelLatchesPairs();
    // the guard in use: GuardUs, raised when a commit outside it still latched
    // the two panels a vblank apart
    // The earliest vblank the last frame queued so far can flip at, as of `now`
    // (0 with nothing queued or in flight): the vblank its commit was placed for
    // once its fence landed, else the first one a commit from now on can still
    // make (the guard included), a period more for every frame queued behind
    int64_t EarliestQueuedFlipUs(int64_t now);
    // The vblank the last frame queued so far is expected to flip at, as of
    // `now` (0 with nothing queued or in flight): the frames ahead of it flip
    // one per vblank once their fences land (taken as landed now), each commit
    // clear of the guard, and the last one's fence lands at `lastFenceUs` (its
    // signal time when known, else its predicted time). Frames flip as soon as
    // their fence and the frame before allow, whatever vblank was planned
    int64_t ExpectedQueuedFlipUs(int64_t now, int64_t lastFenceUs);
    int CurrentGuardUs() const
    {
        // (with the paired write seen, a hold measured above the guard is the guard: see PairCheck)
        const int held = PairCheck && PairState.load() == PairSeen && HoldUs < 0 ? PairHoldUs.load() : 0;
        // (panels on clocks of their own with the other panel's vblank before the reference one:
        // a commit must also be clear of that earlier edge, so the frame plan aims that much sooner)
        const int lead = FreeRun ? FreeRunLeadUs() : 0;
        return std::max({GuardUs, LearntGuardUs.load(), PairGuardUs.load(), held}) + lead;
    }
    bool RealTime = true;       // flip thread SCHED_FIFO
    int FlipPrio = 81;          // at this level
    // On a kernel that latches both panels from one write a commit too late
    // for the edge only lands a vblank later, the very vblank holding it for
    // the guard gave it, while one issued 0.5 to 0.7 ms before the edge still
    // makes it nearly always (the guard is for the frame plan). There the flip
    // thread commits a finished frame at once (MELONDS_NANO_HOLD_US: hold the
    // ones closer than that to the edge, up to the guard, as before at 700).
    // Without the paired write (or once the panels were seen a vblank apart)
    // the guard is held as before.
    int HoldUs = -1;
    int CurrentHoldUs() const
    {
        // (a learnt guard means the panels did split: hold for all of it)
        if (!Paired || LearntGuardUs.load() > GuardUs)
            return CurrentGuardUs();
        if (PairCheck)
        {
            // not seen pairing (yet): the guard of a kernel without it, held
            if (PairState.load() != PairSeen)
                return CurrentGuardUs();
            return HoldUs >= 0 ? std::min(HoldUs, GuardUs) : PairHoldUs.load();
        }
        return HoldUs >= 0 ? std::min(HoldUs, GuardUs) : 0;
    }

    // The paired write is checked, not assumed (MELONDS_NANO_PAIRCHECK=0: the
    // module parameter is taken at its word, as before). The parameter only
    // says the kernel can latch the two video ports from one config done
    // write; it does so only for commits that are no modeset in its own
    // records, and the RK3568 vop2 driver keeps the flag of the last CRTC
    // enable in every CRTC state after it (rockchip_crtc_state.mode_update,
    // copied on each duplicate, set on each enable because its clock compare
    // takes the mode's kHz times 100 for Hz). From the first enable after boot
    // (a screen off and on, a resume) to the next reboot every commit then
    // writes the two done bits one after the other: the second port's write
    // waits for the first one's frame start when it comes within the last
    // eighth of the frame, and lands after its own frame start, so the two
    // panels show the commit a vblank apart (measured on the Plus and an RG DS:
    // done writes 0x8001 then 0x8003 for every commit, 0x8002 for the commits
    // that split, all of them 1.0 to 2.4 ms before the edge).
    // A commit of the frame already on both panels, timed 1.5 ms before a
    // vblank, tells the two apart without anything changing on the panels:
    // with one write it takes the commit's usual 0.3 ms of CPU, written port by
    // port it spins until the first port's frame start (the whole distance).
    // Until it has been seen, and again after a gap in the commits long enough
    // for the CRTCs to have been turned off and on (a suspend), the flip thread
    // holds the guard of a kernel that writes port by port; a split seen while
    // paired goes to that guard at once instead of creeping up to it a split
    // at a time.
    // Paired, the flip thread holds commits whose write could land in the few
    // microseconds between the two ports' frame starts: those closer to the
    // edge than the commit's own CPU time (the longest of the last 512, plus
    // 150 us). With no hold at all a commit 0.25 to 0.45 ms before the edge
    // latched one panel a vblank before the other now and then.
    bool PairCheck = true;
    enum { PairUnchecked = 0, PairSeen = 1, PairMissing = 2 };
    int PairStateNow() const { return PairState.load(); }
    int PairHoldNowUs() const { return PairHoldUs.load(); }
    // the longest commit (thread CPU time of the ioctl) of the last 512, us
    int CommitCostMaxUs() const { return CostMaxUs.load(); }

    uint64_t CommitErrors() const { return NumCommitErrors.load(); }

    // ---- the display turned off and on (PowerSleep.h) ----
    // Turning the screen off (the power key, the system's own sleep) has the
    // composer switch both CRTCs off; turning it on again, or a resume from
    // suspend, brings them back with their mode but no plane on them, and
    // every flip from then on fails (EINVAL) while the panels stay black.
    // Both are called with no frame outstanding (after WaitOutstanding(0));
    // they hold the commit lock the flip thread commits under.
    // Both CRTCs off (the panels sleep, as the composer turns them off):
    // the legacy disable, the atomic one where the driver refuses that.
    // Returns how many could not be turned off
    int PanelsOff();
    // The configuration commit again, as a modeset: both CRTCs on their mode,
    // both Cluster planes on the frame shown last (the AFBC buffer both scan),
    // in one commit, so the panels latch as one pair as before. The vblank
    // model starts from the vblanks after it (the time jumped), the paired
    // write is checked again (a CRTC enable changes how the kernel writes
    // it). Returns how many panels are still dark (0: both lit)
    int Relight();
    // relights done (the stats)
    int Relights() const { return NumRelights; }

    // ---- one physical panel (RG52 Mini and other single screen consoles) ----
    // Init found a single connected panel. It is used as two logical panels on its one CRTC,
    // a plane each, so everything else still sees a DS top and a DS bottom panel. A logical
    // panel is a 4:3 part (the DS screen's own shape, as tall as the panel's short side); the
    // planes put the parts on the panel by the layout: one screen (the shown one in the
    // middle, the other plane off) or both side by side, each scaled by its plane.
    bool SinglePhysical() const { return Single; }
    // layout: 0 one screen, 1 side by side. shown: which DS screen one screen mode shows
    // (0 top, 1 bottom); side by side, 1 puts the bottom screen on the left. The next
    // frame's commit places the planes again (no modeset)
    void SetSingleLayout(int layout, int shown);
    int SingleLayout() const { return SLayout.load(); }
    int SingleShown() const { return SShown.load(); }
    // The touch cursor over the DS bottom screen (one physical panel; a plane of its own on
    // the CRTC, so the renderer draws nothing for it): shown or not, where (fractions of the
    // DS screen) and the stylus down. frac: the DS screen's drawn part of its panel part
    // (VkPresent::ScreenFraction(), 1: it fills it). Goes out with the next flip
    bool HasCursor() const { return CursorPlane != 0; }
    void SetCursor(bool visible, float fx, float fy, bool down, float frac);

    // ---- the display layout changed at run time (main.cpp, applyDisplay) ----
    // Each panel's part of the buffer becomes w x h (0, 0: the panel size,
    // see SetScanSize()) and panel topIndex shows the DS top screen; the next
    // frame's commit is the configuration commit again (the planes' source
    // rectangles and rows with its buffer, no modeset: the CRTCs stay on), so
    // the panels change over at one flip. With no frame outstanding; the
    // vblank model keeps its period and starts its reference again on the
    // panel that shows the bottom screen now
    void Reshape(uint32_t w, uint32_t h, int topIndex);
    // the framebuffer both panels show now (the flip thread's last commit)
    uint32_t ShownFbNow() const { return ShownFb.load(std::memory_order_acquire); }

private:
    struct Job
    {
        int Slot;
        uint32_t FbId;
        int FenceFd;
        FlipResult Timing;
        uint32_t SrcW = 0, SrcH = 0;    // DrmBuffer::SrcW/SrcH of the frame
        // motion smoothing: the in-between image shown first (0: none)
        uint32_t LeadFb = 0;
        uint32_t LeadSrcW = 0, LeadSrcH = 0;
    };
    // the second commit of a smoothed frame (FlipThreadMain)
    void CommitFollow(const Job& job, const FlipResult& lead);
    std::atomic<uint64_t> NumFollowSkipped {0};

    bool FindPanels();
    // one physical panel (see SinglePhysical()): its size as it scans and the layout
    bool Single = false;
    uint32_t PhysW = 0, PhysH = 0;
    std::atomic<int> SLayout {0}, SShown {0};
    // logical panel i has its plane on the panel with the current layout
    bool PanelVisible(int i) const;
    // where logical panel i's plane goes on the panel (CRTC coordinates, as it scans)
    void SingleRect(int i, uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h) const;
    // the touch cursor (SetCursor()): its plane, its two images (up, stylus down) and props
    bool InitCursor(std::vector<uint32_t>& claimed);
    void AddCursor(const std::function<void(uint32_t)>& beginObj, const std::function<void(uint32_t, uint64_t)>& add,
                   const std::function<void()>& endObj, bool config);
    static constexpr uint32_t kCursorSize = 48;
    uint32_t CursorPlane = 0, CursorFb[2] {};
    uint32_t CPFb = 0, CPCrtc = 0, CPCrtcX = 0, CPCrtcY = 0, CPCrtcW = 0, CPCrtcH = 0;
    uint32_t CPSrcX = 0, CPSrcY = 0, CPSrcW = 0, CPSrcH = 0, CPZpos = 0;
    uint64_t CZposMax = 0;
    std::atomic<bool> CurVisible {false}, CurDown {false}, CurDirty {false};
    std::atomic<float> CurFx {0.5f}, CurFy {0.5f}, CurFrac {1.0f};
    bool CurShownLast = false;
    bool PickPlane(DrmPanel& p, bool wantCluster, std::vector<uint32_t>& claimed);
    // the other plane of the plane's source pipe (Qualcomm SDE smart DMA), 0: none
    uint32_t SmartPartner(uint32_t plane);
    std::vector<std::pair<uint32_t, uint32_t>> Partners;
    bool PartnersRead = false;
    // some plane of the device scans AFBC
    bool AnyAfbcPlane();
    bool LoadPlaneProps(DrmPanel& p);
    void FlipThreadMain();
    int Commit(const Job& job, bool config, bool test, uint32_t fbForTest);
    void RestoreBandwidthRequests();
    bool TestSrc = false;       // a test commit with the job's source rectangle (TestEnlarged())
    bool ReadFlipEvents(FlipResult& res, int want, int timeoutMs);
    // the check commit of the paired write (see PairCheck); true once decided
    bool CheckPairedWrite();
    void NoteCommitCost(int64_t us);
    // parses one read() worth of events into res, returns how many flips it held
    int ParseFlipEvents(const char* buf, ssize_t n, FlipResult& res, int got);
    // reads late events of an earlier commit so they are not credited to the next one
    void DrainStaleEvents();
    bool MissedEvents = false;  // flip thread only
    void NoteVblank(int panel, int64_t us, uint32_t seq);
    bool FreeRun = false;
    int StrideN = 1;
    // the grid's phase: a panel vblank count that is on it (VblLastSeq: the count of VblLastUs)
    std::atomic<uint32_t> GridSeq {0};
    std::atomic<uint32_t> VblLastSeq {0};
    std::atomic<bool> GridSet {false};
    // ---- flip stamps from before the commit ----
    // A command mode DSI panel (Qualcomm SDE: the regular Retroid Pocket Duo's two panels)
    // stamps its flip event with the last vblank (read pointer) before the frame's transfer
    // ended, which for a frame sent between two vblanks is the vblank before the commit was
    // even made; the panel shows the frame from the vblank after it. Such a stamp is moved to
    // the first vblank after the commit (the stamp itself still feeds the vblank model: it is
    // a real vblank with its count). A flip never comes before its commit on any other kernel,
    // so nothing moves there
    void PlaceEarlyStamps(FlipResult& res);
    uint64_t EarlyStamps = 0;
    bool EarlyTold[2] {};
    // Flip events whose time and sequence do not move (Qualcomm SDE on the Duo Lite): that
    // kernel updates a CRTC's vblank count and time only while a vblank wait or event of a
    // client is outstanding, and its page flips hold none, so with flips alone every event
    // of a CRTC carries the stamp of the last wait, seconds old. Once seen, a tracker thread
    // per panel waits for each of its vblanks on a card file of its own (azahar-nano's
    // teLoop), which keeps the counting on, and a flip whose stamp still did not move takes
    // the CRTC's last vblank from a WAIT_VBLANK query (it answers at once with the count and
    // time the counting holds). Kernels whose stamps move never start them
    bool StaleStamps[2] {};
    std::vector<std::thread> Trackers;
    std::atomic<bool> TrackersQuit {false};
    void VblankTrackerMain(int panel);
    void StartVblankTrackers();
    void StopVblankTrackers();
    // each tracker's last vblank and the period over a baseline since the last clock write
    struct VblTrack
    {
        std::atomic<int64_t> LastUs {0};
        std::atomic<double> PerUs {0.0};
        int64_t BaseUs = 0;
        uint32_t BaseSeq = 0;
        int Gen = -1;
    };
    VblTrack Track[2];
    // ---- the DP vblank lock (free running panels, one of them DP with a trimmable pixel
    // clock: the Duo Lite's bottom panel behind its bridge; drastic-nano's and azahar-nano's
    // DP lock on the same clock). The other panel's vblank is held kLockLagUs after the
    // bottom one's (the frame plan's reference): measured by the trackers, steered once a
    // second with three trim levels (the centre, 8 kHz, 60 kHz), the clock written only when
    // the level changes, put back at Shutdown() ----
    static constexpr int kLockLagUs = 1000;
    // the flip thread's hold for panels on clocks of their own: when a commit at `now`
    // would fall between the two panels' vblank edges (or within `guard` before the first),
    // the time to write it at instead, past the second edge; 0 to write it at once
    int64_t FreeRunHoldUntil(int64_t now, int64_t next, int guard) const;
    // how far the other panel's vblank comes before the reference one's (0 when it comes after
    // it, or without fresh tracker times): the part of the guard it adds
    int FreeRunLeadUs() const;
    bool StartVblankLock();
    void StopVblankLock();
    void LockControl();
    bool LockOn = false;
    int DpPanel = -1;
    long DpClkBase = 0, LockReadBack = -1;
    double LockCentre = 0;
    int LockApplied = 0, LockBand = 0, LockDir = 0, LockSteady = 0, LockReadTick = 0, LockLogTick = 0;
    int LockSavedCentre = 0x7fffffff;
    uint32_t LockWrites = 0;
    int64_t LockLastWriteUs = 0;
    std::atomic<int> LockGen {0};
    std::atomic<int> LockErrUs {0};
    std::atomic<bool> LockRewrite {false};  // PanelsOff(): the clock is written again at the next control
    int64_t LastStampUs[2] {};
    uint32_t LastStampSeq[2] {};
    int LastStampRepeats[2] {};
    bool QueryLastVblank(int panel, int64_t& us, uint32_t& seq);

    int FdCard = -1;
    bool AtomicOk = false;
    std::vector<DrmPanel> Panels;
    int TopIdx = 0;
    int PrimaryIdx = 0;                     // PrimaryPanel()
    std::atomic<bool> Configured {false};   // (Reshape() clears it from the frame loop)
    std::vector<uint32_t> OtherPlanes[2];   // planes to detach from our CRTCs on the first commit
    uint32_t PlaneCrtcProp[64] {};          // CRTC_ID / FB_ID prop ids of those planes
    uint32_t PlaneFbProp[64] {};
    uint32_t PlaneIdx[64] {};
    int NumPlaneProps = 0;
    uint32_t ModeBlob[2] {};

    std::thread FlipThread;
    // held around every commit (the flip thread's, PanelsOff(), Relight())
    std::mutex CommitMu;
    bool ForceModeset = false;      // the configuration commit sets the CRTCs' mode even where they were on
    int NumRelights = 0;
    // the vblank model from two waited vblanks of the bottom panel
    void SeedVblanks();
    std::mutex Mu;
    std::condition_variable Cv;
    std::deque<Job> Jobs;
    int InFlight = 0;           // jobs taken by the flip thread, not yet reported
    int64_t InFlightFlipUs = 0; // the vblank the job in flight was committed for (0 until its fence landed)
    std::vector<FlipResult> Results;
    bool Quit = false;

    // vblank model, reference panel = the bottom one
    std::atomic<double> VblPeriodUs {16667.0};
    std::atomic<int64_t> VblLastUs {0};
    int64_t VblRefUs = 0;
    uint32_t VblRefSeq = 0;
    int64_t VblPrevUs = 0;          // the last vblank noted and its sequence (counter checks)
    uint32_t VblPrevSeq = 0;
    int VblReanchors = 0;
    std::atomic<uint64_t> NumCommitErrors {0};
    std::atomic<int> LearntGuardUs {0};

    // the paired write check (flip thread; PairState and the guards are read
    // by the frame loop too)
    std::atomic<int> PairState {PairUnchecked};
    std::atomic<int> PairGuardUs {0};       // SplitLatchGuardUs while pairing is not seen
    std::atomic<int> PairHoldUs {PairedLatchGuardUs};
    std::atomic<int> CostMaxUs {0};
    int PairTries = 0;
    int PairBusyWaits = 0;                  // check commits the flip thread held off for a frame in the queue
    std::atomic<uint32_t> ShownFb {0};      // the frame the last commit put on both panels
    uint32_t ShownSrcW = 0, ShownSrcH = 0;
    int64_t LastCommitUs = 0;
    static constexpr int kCostRing = 512;
    int32_t CostRing[kCostRing] {};
    int CostCount = 0;
};

int64_t NowUs();

}

#endif // MELONDS_NANO_DRMSCANOUT_H
