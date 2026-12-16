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

// The GPU side of the scanout: the tall scanout images are created by Vulkan
// with an explicit DRM format modifier (AFBC where both planes take it, the
// layout the RK3568 Cluster planes scan), exported as dma-bufs and imported
// into KMS, so the GPU renders straight into scanout memory. Every frame a
// small pass copies the renderer's two output layers into the two halves
// through a pluggable screen shader, and the submission signals a binary
// semaphore exported as a sync file, the commit's IN_FENCE_FD.
//
// Direct composition: when the renderer's fused output pass is on, the
// default screen shader is in use and both panels show the DS screens at
// exactly the render size (upright or mounted upside down), stacked to fill
// the image, the
// renderer writes the frame straight into the scanout image at VBlank
// (BeginFrame()) and the copy pass is skipped.
//
// The panels' colour matrices (PanelColour.h: GammaOS's display colour
// correction, one matrix per physical panel): while they are the identity
// nothing of them is here. Once one is not, the copy pass applies each
// panel's own as it writes that panel's pixels, in its fragment shader, and
// the renderer no longer composes straight into the scanout images, so that
// pass runs; the overlay's boxes and the menu are drawn with it as well.

#ifndef MELONDS_NANO_VKPRESENT_H
#define MELONDS_NANO_VKPRESENT_H

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "VulkanSupport.h"
#include "DrmScanout.h"
#include "GPU_Vulkan.h"
#include "MotionSmooth.h"

namespace melonDS { class VKRenderer; }

namespace MelonNano
{

class MenuGfx;

class VkPresent
{
public:
    // the copy pass's push constants with an effect (ScreenFxFS)
    struct FxParams;
    // the panels' colour matrices as a pass that writes a scanout image takes them
    struct ColourPass;
    // SCHED_FIFO level of the frame hand over thread (0: left as created)
    int WaiterPrio = 0;

    // device extensions the scanout path needs (passed to Context::InitOwned)
    static std::vector<const char*> DeviceExtensions();

    // True when an output stage that works on the panel's own pixels is set:
    // today the screen shader (--screen-shader), later every LCD grid,
    // scanline, colour or sharpening filter. Such a stage has to see the
    // final panel resolution, so the planes must never scale the screens for
    // it (DrmScanout::SetScanSize(), main.cpp; Init() also undoes a scale
    // when one slipped through): the images stay panel sized and the
    // present pass runs the stage while it samples the renderer's 4x output,
    // the downscale and the shader in that one pass, as before the planes
    // scaled. On panels of the scaled screen's size (the RG DS Plus) a
    // shader also turns the direct composition off (DirectPossible()), so
    // the present pass only exists while a shader is on. A new output filter
    // must make this return true while it is on. (Doing the downscale inside
    // the fused pass instead was measured on the RG DS: each panel pixel then
    // composes its 2x2 subpixels, 4.9 -> 10.3 ms of fused pass against the
    // 1.1 ms present pass.)
    static bool OutputUsesPanelPixels(const std::string& screenShaderPath) { return !screenShaderPath.empty(); }

    // the file the screen pipelines' cache is kept in from run to run (before
    // Init(); none: they are compiled at every start, PipelineCacheFile.h)
    void SetPipelineCacheFile(const std::string& path) { PipelineCachePath = path; }
    // forceModifier: ~0 = choose, otherwise that modifier only
    bool Init(melonDS::Vulkan::Context& ctx, PFN_vkGetInstanceProcAddr gipa, DrmScanout& drm,
              int numSlots, const std::string& screenShaderPath, uint64_t forceModifier);
    void Shutdown(melonDS::Vulkan::Scheduler* sched);

    int NumSlots() const { return (int)Slots.size(); }

    // ---- the display layout changed at run time (main.cpp, applyDisplay) ----
    // After DrmScanout::Reshape() gave the panels' parts a new size: scanout
    // images of that size with the modifier chosen at Init() (the
    // configuration test on the first of them; planes that refuse the scale
    // take images of the panel size, as at Init()), the canvas, the effect's
    // factors and the descriptor sets made again, the new images warmed up.
    // The old images stay until the panels show one of the new ones
    // (ReleaseRetired()). With no frame outstanding, the game paused
    bool Rebuild(melonDS::VKRenderer& vk);
    // the screens changed panels (DrmScanout::Reshape() with the same size):
    // the effect's factors follow the panels' mounting again
    void ScreensMoved(melonDS::VKRenderer& vk);
    // the images Rebuild() replaced, freed once the panels show none of them
    // (the frame loop asks after its flips; nothing to do the rest of the time)
    bool HasRetired() const { return !Retired.empty(); }
    void ReleaseRetired();
    const DrmBuffer& Buffer(int slot) const { return Slots[slot].Drm; }

    // ---- motion smoothing (MotionSmooth.h; the in-game menu's Display row) ----
    // On panels that refresh a whole number of times per DS frame (DrmScanout::Stride()
    // above 1, the caller checks): every frame presented through the copy pass also
    // gets the in-between image for its first refresh, in a scanout image of its own
    // (one per slot), and the slot's image takes the second refresh's picture. The
    // renderer then never composes straight into the scanout images. Off: nothing of
    // it is made or recorded. Between frames on the emulation thread; false when it
    // could not be turned on
    bool SetSmoothing(melonDS::VKRenderer& vk, bool on);
    bool Smoothing() const { return SmoothOn; }
    // frames presented as without the smoothing while held (a fast forward, uncapped
    // runs: one image a frame, as many frames as the panels take); the history starts
    // over when the hold ends
    void SetSmoothHold(bool held)
    {
        if (SmoothHeld && !held)
            Smooth.Restart();
        SmoothHeld = held;
    }
    // the image the panels show at the frame's own vblank, before the slot's own one
    // (nullptr: the slot's frame has none, shown as without the smoothing). Asked from
    // the hand over (the render worker) for the frame just presented in the slot
    const DrmBuffer* Lead(int slot) const
    {
        return SmoothOn && slot >= 0 && slot < (int)Slots.size() && Slots[slot].HasLead ? &MidSlots[slot].Drm : nullptr;
    }
    // the next frame starts over (nothing from before the pause, the state load, the menu)
    void SmoothRestart() { Smooth.Restart(); }
    // the exact mode of the smoothing (MotionSmooth::SetExact())
    void SetSmoothExact(bool on)
    {
        if (on != Smooth.ExactMode())
            fprintf(stderr, "vk: motion smoothing's exact mode %s\n", on ? "on" : "off");
        Smooth.SetExact(on);
    }
    void SetSmoothSafeLight(bool light) { Smooth.SetSafeLight(light); }
    // the exact mode's painter held back or let go (main.cpp's cost governor)
    void SetSmoothPainterHeld(bool held)
    {
        if (held != Smooth.PainterHeldNow())
            fprintf(stderr, "vk: motion smoothing's painter %s\n", held ? "held back" : "on again");
        Smooth.SetPainterHeld(held);
    }
    // the renderer's images were made again (a scale change)
    void SmoothForget(melonDS::VKRenderer& vk) { if (Smooth.Ready()) Smooth.ForgetSources(vk.GetScheduler()); }
    MotionSmooth::Stats SmoothStats() const { return Smooth.Read(); }
    uint64_t Modifier() const { return ChosenModifier; }

    // when a presented frame reached the GPU queue, on the NowUs() clock
    struct PresentTiming
    {
        int64_t SubmitUs = 0;   // the frame's last command buffer was submitted
        int64_t DoneUs = 0;     // the CPU saw it complete (only without a sync file, else 0)
    };
    using PresentDone = std::function<void(int fence, const PresentTiming& t)>;

    // records the copy of the renderer's current output into `slot` and
    // submits it. `done` gets the render completion sync file (-1: the frame
    // is complete already) and the submission time. It always runs on the
    // render worker (on the calling thread when the worker is off) after the
    // frame's own submission, or, once sync files are unavailable, on the
    // completion waiter thread, so the calls come in Present() order
    void Present(melonDS::VKRenderer& vk, int slot, int frame, PresentDone done);
    // before emulating the frame that Present(slot) will show: lets the
    // renderer compose into the slot directly when possible
    // (MELONDS_VK_DIRECT=0 turns that off)
    void BeginFrame(melonDS::VKRenderer& vk, int slot);
    // waits until every queued `done` ran
    void WaitQueued(melonDS::VKRenderer& vk);
    // before the first frame: every scanout image is rendered to once the
    // way the frames do it, so the driver's setup of them is paid now
    void WarmUp(melonDS::VKRenderer& vk);
    // The in-game menu's drawing layer. While it is shown the frames are
    // composed into the renderer's own output (BeginFrame()) and Present()
    // draws the menu frame (the frozen picture and the panels' lists) into
    // the scanout image instead of the copy; hidden, both are exactly as
    // without it (one test of a flag)
    void SetMenu(MenuGfx* menu) { Menu = menu; }
    // For tests (MELONDS_NANO_SHOT_SCANOUT=1 at the start, which makes the scanout images
    // readable): the scanout image presented last, read back from the GPU and written as
    // binary PPM <prefix>_scanout_top.ppm and _bottom.ppm, each panel's part upright as the
    // player sees it (top and bottom the DS screens, as ShotPanels() names them). It is the
    // memory the planes scan, so it shows what no picture of the renderer's output can:
    // the panels' colour matrices, the menu, the boxes. Waits for the GPU; only while paused
    bool ShotScanout(melonDS::VKRenderer& vk, const std::string& prefix);

    // ---- per-screen scale (Settings Key::ScreenFit / TopScale / BottomScale) ----
    // Each DS screen drawn at its own size inside its panel's aspect fit, centred: a
    // percent of the fit, or (0) the largest whole multiple of 256x192 on the panel's
    // pixels. The copy pass, the effect's copy and the overlay's boxes take that rectangle,
    // the effect's cells follow its size; the renderer composes straight into the images
    // only while both screens fill their fit. Off: the plain aspect fit, as before. Between
    // frames on the emulation thread
    // (true when it changed anything)
    bool SetScreenScale(bool on, float topPct, float bottomPct);
    // the drawn screen's width over its fit's on panel i (1 with the setting off): the
    // touch mapping's (Input::SetTouchFraction())
    float ScreenFraction(int panel) const;
    // the screen's drawn size on panel i's upright part (false with the setting off: the
    // plain fit), for the in-game menu's frozen game (MenuGfx::SetScreenSize())
    bool ScreenSize(int panel, float& w, float& h) const;

    // ---- the LCD screen effect (ScreenFx.h) ----
    // From the next BeginFrame() on (None: exactly the path without one).
    // Where the panels show the scanout image pixel for pixel, or the planes
    // scale it and the effect does not need the panel's own pixels
    // (ScreenFx::NeedsPanelPixels()), the renderer's fused pass draws it as it
    // writes the image (VKRenderer::SetOutputFx()); otherwise, where the
    // planes scale the image, the renderer composes into the canvas (an
    // image of the scanout size, composed at the panel grid's scale with the
    // lines it keeps as with the scanout images) and the copy pass draws the
    // effect from it at the panel's resolution, the planes showing that 1:1;
    // a frame through the copy pass anyway (a pause, no direct composition)
    // gets it there. Between frames on the emulation thread (it may make the
    // canvas and record the upload of the effect's factors). Ignored with
    // --screen-shader
    void SetFx(melonDS::VKRenderer& vk, int fx);
    // the frontend's word that frames at the full scale would miss their
    // vblank: where the planes enlarge, a frame whose 3D is a step lower is
    // composed at that step too (see BeginFrame())
    void SetComposeDrop(bool on) { ComposeDrop = on; }
    // the frame presented last was composed a step lower for it
    bool DroppedLast() const { return Dropped; }
    // the frame begun last could have been composed a step lower (the planes
    // enlarge, the renderer composes straight into the scanout image)
    bool DropPossible() const { return DropAble; }
    int Fx() const { return FxNow; }
    // For tests: what the panels show of the renderer's current output (the
    // paused frame) with each effect of `fxs` through the copy pass, at each
    // panel's own size, upright as the player sees it, written as binary PPM
    // <prefix>_fx<NN>_<name>_top.ppm and _bottom.ppm; with the canvas in use
    // also the effect in force from what the last frame before the pause
    // composed into it, drawn whole (<prefix>_canvas_fx<NN>_...), and with
    // MELONDS_NANO_FX_VERIFY=1 the picture the copies of the rows that
    // changed made of it (<prefix>_slot_fx<NN>_...: the same if they are right).
    // Waits for the GPU; only while the game is paused (the 3D scene thread
    // holds nothing)
    bool ShotPanels(melonDS::VKRenderer& vk, const std::string& prefix, const std::vector<int>& fxs);

private:
    struct Slot
    {
        VkImage Image = VK_NULL_HANDLE;
        VkDeviceMemory Mem = VK_NULL_HANDLE;
        VkImageView View = VK_NULL_HANDLE;
        VkSemaphore Done = VK_NULL_HANDLE;
        DrmBuffer Drm;
        // the image as a renderer target (direct composition)
        melonDS::Vulkan::Image Target;
        // the canvas route's picture in it (RecordFxCopy()): valid while
        // nothing else wrote the image and the effect is the same, the
        // lines of each DS screen drawn into the canvas since (DirectDrawnLines())
        bool FxValid = false;
        int FxScale = 0;
        uint64_t FxDirty[2][3] {};
        // the overlay's boxes the canvas route drew into the image over its
        // picture (their rectangles, the panel each is on, the renderer's
        // overlay version then): an image whose picture is kept gets the
        // effect again under them, and only there, before this frame's boxes
        int OvCount = 0;
        VkRect2D OvRect[melonDS::VKRenderer::kOverlaySlots] {};
        int OvPanel[melonDS::VKRenderer::kOverlaySlots] {};
        uint64_t OvVersion = 0;
        // MELONDS_NANO_FX_VERIFY=1 (tests): a readable image that gets the
        // same copies as this one (ShotPanels() writes it out)
        melonDS::Vulkan::Image FxShadow;
        // the frame in it has an in-between image in MidSlots[] (motion smoothing)
        bool HasLead = false;
    };
    bool DirectPossible(melonDS::VKRenderer& vk) const;
    // ---- the panels' colour matrices (PanelColour.h) ----
    // Asked every frame (BeginFrame() and Present(): a few property serial reads while
    // nothing changed). A change is in the next pass recorded; nothing an image keeps
    // from before it is used again
    void PollColour(melonDS::VKRenderer& vk);
    // the copy pass's pipelines with the matrix, made the first time one is in force
    bool MakeColourPipelines();
    // what a pass that writes a scanout image needs of them now (nothing while off)
    ColourPass ColourNow() const;
    bool ColourOn = false;          // a matrix is in force and the pipelines with it are there
    bool ColourMoved = false;       // ... since the last BeginFrame() (the effect's canvas)
    bool ColourTried = false;
    VkShaderModule ColourFS = VK_NULL_HANDLE, ColourFxFS = VK_NULL_HANDLE;
    VkPipelineLayout ColourLayout = VK_NULL_HANDLE, ColourFxLayout = VK_NULL_HANDLE;
    VkPipeline ColourPipeline = VK_NULL_HANDLE, ColourFxPipeline = VK_NULL_HANDLE;
    bool ScanoutReadable = false;   // MELONDS_NANO_SHOT_SCANOUT=1 (ShotScanout())
    int LastSlot = -1;              // the image presented last
    // motion smoothing: the passes over `src` (its screens at `scale`, at the panels' rows
    // in the canvas or a layer each in the renderer's output), then the first refresh's
    // picture copied into the slot's in-between image (with the effect when one is on).
    // SmoothBoth: the second refresh's picture (a game at half the rate) is in the slot
    // as well; SmoothLead: the caller copies the frame into the slot as without the
    // smoothing; SmoothNone: nothing recorded, the frame is shown as without it
    enum { SmoothNone, SmoothLead, SmoothBoth };
    int RecordSmoothed(melonDS::VKRenderer& vk, Slot& s, melonDS::Vulkan::Image& src, bool canvas, int scale, int frame);
    // the plain copy pass (no effect) of `out`'s two layers into the slot
    // (haveOutput false: no frame in the output, the panels black)
    void RecordPlainCopy(melonDS::VKRenderer& vk, Slot& s, melonDS::Vulkan::Image& out, int frame, bool haveOutput = true);
    MotionSmooth Smooth;
    bool SmoothOn = false;
    bool SmoothHeld = false;
    bool SmoothMenuSeen = false;    // the menu was on screen since the last smoothed frame
    std::vector<Slot> MidSlots;     // the in-between images, one per slot
    std::vector<MotionSmooth::ScenePoly> SceneList;     // (the frame's 3D scene for it)
    std::vector<MotionSmooth::ScenePoly> SceneLag;      // (the frame before's, for a scene shown through the capture)
    int SceneLagScreen = -1;
    // (tests, MELONDS_NANO_SMOOTH_REDRAW=1: each screen's 3D scene drawn again between its frames,
    // VKRenderer::SmoothDrawBetween(), over the in-between pictures of a screen that shows only 3D)
    melonDS::u64 RedrawLastSeq = 0;
    bool RedrawAutoOn = false;
    int RedrawNoDirect = 0;
    int RedrawDirectAge[2] = {1000, 1000};
    void RedrawBetween(melonDS::VKRenderer& vk, bool second);
    // The LCD effect's copy pass from the canvas (the renderer composing each
    // frame's changed lines into it) instead of from the renderer's own output
    // (every line composed and copied every frame): wherever the copy pass
    // makes the panels' pixels and both screens fit the canvas at their rows
    // at the renderer's scale, whatever the panels' size or mounting
    bool CanvasRoute(melonDS::VKRenderer& vk) const;
    // The overlay (RetroAchievements' cards, the pill, the badges, the
    // performance box) on the panel: wherever the frontend makes the panels'
    // pixels in a pass of its own (the copy pass, with an LCD effect or a
    // scale), the boxes are drawn over that pass's result at the panel's own
    // pixels (VKRenderer::SetOverlayOnPanel()): no effect, no scaling of them,
    // and only the pixels they cover are touched. Where the renderer writes the
    // scanout image itself it draws them as its last draw, after the effect.
    // The boxes for the top screen shown at vp on panel `panel` of the image
    // into q (none while the renderer draws them itself); how many
    int PanelOverlays(melonDS::VKRenderer& vk, int panel, const VkViewport& vp,
                      melonDS::VKRenderer::PanelOverlayQuad* q) const;
    // the effect needs the copy pass at the panel's resolution here
    bool FxNeedsCopy() const;
    // where the copy pass draws panel i: its part of the image at the
    // panel's own size when the planes may show that 1:1 (an effect on), and
    // the screen aspect fitted in it
    struct PanelArea
    {
        uint32_t Row, W, H;     // the part drawn: rows Row.., W x H from its left
        VkViewport Vp;          // the screen in it
        // the screen on the upright part (from its top left): Vp itself unless the
        // panel is turned a quarter (then Vp is that rectangle as the part scans)
        float UX, UY, UW, UH;
    };
    PanelArea AreaOf(int i, bool native) const;
    bool ScreenFitOn = false;
    float TopPct = 100.0f, BottomPct = 100.0f;
    // the per-screen scale applied to the fit (w, h) of panel `panel`'s screen
    void ScaledScreen(int panel, float partPerPixel, float& w, float& h) const;
    // the slot's image as a renderer target (direct composition)
    melonDS::Vulkan::Image& Target(int slotIndex);
    // the release of the slot's image to the display engine, recorded after
    // the pass that wrote it
    void RecordRelease(melonDS::VKRenderer& vk, Slot& s);
    // the copy pass with the effect into the slot's image: from the
    // renderer's output (layer = screen) or the canvas (part = panel row),
    // the screens srcScale times the DS size there. dirty (the canvas only):
    // the image holds the canvas's picture but for these lines of each DS
    // screen, only the panel rows that show them are drawn again
    void RecordFxCopy(melonDS::VKRenderer& vk, Slot& s, melonDS::Vulkan::Image& src, bool canvas, int srcScale, int frame,
                      const uint64_t (*dirty)[3] = nullptr);
    // submits the frame's commands and queues the hand over to `done`
    void SubmitAndHandOver(melonDS::VKRenderer& vk, Slot& s, PresentDone done);

    // export: Vulkan allocates and exports the dma-buf (driver picks from mods)
    bool CreateSlot(Slot& s, const std::vector<uint64_t>& mods);
    // import: KMS allocates a dumb buffer, Vulkan imports it with an explicit
    // layout of that one modifier (the Mali blob imports AFBC but cannot export it)
    bool CreateSlotImported(Slot& s, uint64_t mod);
    bool FinishSlot(Slot& s);
    void DestroySlot(Slot& s);
    bool CreatePipeline(const std::string& screenShaderPath);
    // only called before the frame's commands are recorded: a full cache resets the pool
    VkDescriptorSet GetSet(VkImageView view, VkSampler sampler);

    melonDS::Vulkan::Context* Ctx = nullptr;
    DrmScanout* Drm = nullptr;
    MenuGfx* Menu = nullptr;
    std::vector<Slot> Slots;
    std::vector<Slot> Retired;      // Rebuild()'s old images, until the panels show none of them
    bool ChosenExported = false;    // the slots were Vulkan exported (else KMS dumb buffers imported)
    uint64_t ChosenModifier = 0;
    uint32_t Width = 0, Height = 0;
    bool CustomShader = false;
    bool DirectOff = false;
    std::string PipelineCachePath;

    // the LCD effect: SetFx(); the pipeline of the copy pass with it
    // (ScreenFxFS, a 112 byte push block); the canvas the renderer composes
    // into for an effect drawn by the copy pass, and whether this frame went
    // there (BeginFrame() to Present())
    int FxNow = 0;
    // No bilinear upscale of the DS pixels (MELONDS_NANO_ONEX_NEAREST=0: as
    // before). With no effect, a screen the panel shows larger than the
    // renderer's image by a factor that is not whole (1x on a 640x480 panel:
    // 2.5, 2x there: 1.25, 3x on 1024x768: 1.33) is copied with the nearest
    // sampler instead of the linear one (the same one fetch a pixel), its
    // coordinate a 128th of a texel right and down (ScreenVS uNudge) so a
    // pixel centre on a DS pixel's edge takes the pixel right of it or below,
    // as the 4xLCD family's exact sampling and the menu's frozen game have
    // it: the panel shows the DS pixels sharp at their uneven widths, the
    // prescale effects are the smoothing. Whole multiples copy nearest as
    // before; a screen shown smaller is still filtered down
    bool NoneNearest = true;
    bool NoneNearestUp(const melonDS::Vulkan::Image& out, float w, float h) const;
    // MELONDS_NANO_FX_SUPERSAMPLE=1 (off by default: it costs GPU time): the
    // prescale effects resample the renderer's own picture to the panel's
    // pixels where it is finer than them (the RG DS at 3x and up, the RG DS
    // Plus above 4x), each panel pixel averaging the image under it: one
    // linear fetch at its centre while the image is at most twice the panel
    // across, four (at the centres of its quarters) above that, a fixed
    // footprint up to 4:1. The canvas is then composed at the frame's own
    // scale (the dynamic resolution's 3x or 4x, the fast forward's 2x), the
    // planes still show the panels' pixels 1:1. Measured on the RG DS at 4x
    // with 2xPrescaleFast: +0.4 to +0.7 ms of GPU a frame (the canvas composed
    // at 4x instead of 2x). Off, as before: the picture averaged down to the
    // panel's whole scale (512x384 on a 640x480 panel, the 3D supersampled
    // there by a linear fetch) and prescaled up to the panel, also 1:1 on the
    // planes. (The in-game menu's frozen game keeps that look either way)
    bool FxSupersample = false;
    bool SupersampleFx() const;
    bool FxNoCanvas = false;        // MELONDS_NANO_FX_CANVAS=0: the renderer's own output instead of the canvas
    int CanvasScale = 0;            // the most the canvas is composed at (0: CanvasGrid)
    int CanvasGrid = 0;             // the panel's grid scale (BuildFxTiles())
    VkPipelineLayout FxLayout = VK_NULL_HANDLE;
    VkPipeline FxPipeline = VK_NULL_HANDLE;
    VkShaderModule FxFS = VK_NULL_HANDLE;
    melonDS::Vulkan::Image Canvas;
    bool CanvasFrame = false;
    int CanvasShown = 0;            // the scale the last canvas frame was composed at (ShotPanels())
    bool FxWhole = false;           // MELONDS_NANO_FX_WHOLE=1: the canvas copied whole every frame (tests)
    bool NoOverlays = false;        // RecordFxCopy() without the overlay's boxes (the game under the menu)
    bool FxVerify = false;          // MELONDS_NANO_FX_VERIFY=1: Slot::FxShadow
    int FxLastSlot = -1;            // the image the last canvas frame went to
    int EnlargeTested[9] {};        // per scale: the planes take a frame a step smaller enlarged (1), not (-1), not asked (0)
    bool ComposeDrop = false;       // SetComposeDrop()
    bool DropFrame = false;         // ... in force for the frame begun last
    bool Dropped = false;           // DroppedLast()
    bool DropAble = false;          // DropPossible()
    bool MakeCanvas(melonDS::VKRenderer& vk);
    // the effect's factors (ScreenFxTile.h), made by SetFx(): for the copy
    // pass a tile per panel (layer = panel, FxTileW x FxTileH, repeating) or
    // one factor (FxCopyMode 1) or none (0); for the fused pass InPass
    bool FxBuilt = false;
    bool FxAligned = false;   // ScreenFxTile::ScreenAligned() as the tiles were made
    int FxCopyMode[2] {};
    float FxCopyGain[2][3] {};
    int FxTileW = 1, FxTileH = 1;
    melonDS::Vulkan::Image FxTile;
    melonDS::VKRenderer::OutputFxDesc InPass, NoFx;
    void BuildFxTiles(melonDS::VKRenderer& vk);
    // the copy pass's push constants for panel `panel`'s screen: srcScale
    // times the DS size in `img` at row `row` of layer `layer`, drawn in vp
    // (target pixels) on a panel mounted upside down or not
    void FxPush(FxParams& pc, int panel, int srcScale, const melonDS::Vulkan::Image& img, uint32_t row, int layer,
                const VkViewport& vp, bool turned) const;
    // the copy pass's sets: the screen's image (linear) and the tile (nearest, repeating)
    VkSampler SamplerRepeat = VK_NULL_HANDLE;
    VkDescriptorSetLayout FxSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool FxPool = VK_NULL_HANDLE;
    std::map<VkImageView, VkDescriptorSet> FxSets;
    static constexpr uint32_t kMaxFxSets = 8;
    VkDescriptorSet GetFxSet(melonDS::VKRenderer& vk, VkImageView view);

    VkSampler SamplerNearest = VK_NULL_HANDLE, SamplerLinear = VK_NULL_HANDLE;
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkShaderModule VS = VK_NULL_HANDLE, FS = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    std::map<std::pair<VkImageView, VkSampler>, VkDescriptorSet> Sets;
    static constexpr size_t kMaxSets = 16;
    // false once a sync file export failed: Done is no longer signalled, the CPU waits instead
    std::atomic<bool> SyncFdOk {true};

    // without sync files: a thread waits for each frame's completion, in
    // submission order, and hands it over then, so the render worker never
    // waits for the GPU and keeps recording the next frames
    struct PendingDone
    {
        uint64_t Tick;
        PresentTiming Timing;
        PresentDone Done;
    };
    void QueueCompletion(uint64_t tick, const PresentTiming& t, PresentDone done);
    void WaiterLoop();
    void StopWaiter();
    std::thread Waiter;
    std::mutex WaiterLock;
    std::condition_variable WaiterCv, WaiterIdleCv;
    std::deque<PendingDone> WaiterQueue;
    bool WaiterBusy = false, WaiterQuit = false;
    VkSemaphore WaiterTimeline = VK_NULL_HANDLE;

    PFN_vkGetMemoryFdKHR pGetMemoryFd = nullptr;
    PFN_vkGetMemoryFdPropertiesKHR pGetMemoryFdProps = nullptr;
    PFN_vkGetSemaphoreFdKHR pGetSemaphoreFd = nullptr;
    PFN_vkGetImageDrmFormatModifierPropertiesEXT pGetImageModifier = nullptr;
    PFN_vkGetImageSubresourceLayout pGetSubresourceLayout = nullptr;
    PFN_vkGetPhysicalDeviceFormatProperties2 pGetFormatProps2 = nullptr;
    PFN_vkGetPhysicalDeviceImageFormatProperties2 pGetImageFormatProps2 = nullptr;
};

}

#endif // MELONDS_NANO_VKPRESENT_H
