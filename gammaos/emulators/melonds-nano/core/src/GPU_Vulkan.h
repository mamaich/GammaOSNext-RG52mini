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

// Vulkan port of GLRenderer (GPU_OpenGL.*): display capture, final pass and
// the owner of everything the 2D and 3D renderers share. The CPU side logic
// (dirty tracking, config structs, vertex generation) is kept identical to the
// GL renderer; only the GL calls are replaced.

#ifndef GPU_VULKAN_H
#define GPU_VULKAN_H

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "VulkanSupport.h"
#include "GPU.h"

namespace melonDS
{
class VKRenderer2D;
class VKRenderer3D;

class VKRenderer : public Renderer
{
    // ---- the 2D work on a thread of its own ----
    // Everything the renderer draws from is a copy of the console's display
    // state (GPU below; the console's own is LiveGPU), brought up to date from
    // it at every call into the renderer. The lines of a frame (DrawScanline(),
    // DrawSprites()) are recorded on the emulation thread with what changed
    // since the call before and drawn on the mn-draw2d thread from that record,
    // the same calls in the same order; every other call waits until the
    // thread is done and runs where it is called (see Catch() in GPU_Vulkan.cpp)
    melonDS::GPU& LiveGPU;
    std::unique_ptr<melonDS::GPU> CopyOwn;
    melonDS::GPU& GPU;
    bool ScrollJournalOn = false;
    struct LineScrollStore { u16 X[4], Y[4]; u8 Text; };
    LineScrollStore ScrollLinesStore[2][192] {};
    // (the sprites as the frame's last line drew them, the screen each engine was on then)
    u8 OamStore[2 * 1024] {};
    u8 OamOnScreen[2] {};
    bool OamOn[2] {};
    // (the exact mode's painter: each line's 2D registers per screen, the palettes as the
    // last line drew them, the engine each screen showed then)
    bool PaintJournalOn = false;
    u32 PaintLineStore[2][192][24] {};
    u8 PalStore[2 * 1024] {};
    u8 PaintEngineOf[2] {0, 1};
    // (and the engines' memory: BG VRAM A 512 KB, B 128 KB, OBJ VRAM A 256 KB, B 128 KB, the
    // extended palettes BG A, B 32 KB each, OBJ A, B 8 KB each, in that order)
    static constexpr size_t kPaintMemSize = (512 + 128 + 256 + 128 + 32 + 32 + 8 + 8) * 1024;
    std::vector<u8> PaintMem;
    void JournalPaintLine(int line);
public:
    VKRenderer(melonDS::NDS& nds, Vulkan::Context& ctx);
    ~VKRenderer() override;
    bool Init() override;
    void Reset() override;
    void Stop() override;

    void PreSavestate() override;
    void PostSavestate() override;

    void SetRenderSettings(RendererSettings& settings) override;
    // see WarmUpPasses() in GPU_Vulkan.cpp
    void WarmUpPasses();
    // set while the startup warm-up runs (WarmUpPasses(), WarmFromRecord()):
    // only then WarmUpPass() also begins the other load operations
    bool WarmingAhead = false;
    // What the game had the renderer create as it ran (the capture images,
    // the BG layer textures, the W-buffer depth, the 3D pipeline variants),
    // one item per line. The frontend keeps it per game and hands it back
    // before the next run's first frame (WarmFromRecord()), which then
    // creates and clears them while the cartridge loads instead of inside
    // the first frame, see GPU_Vulkan.cpp
    std::string WarmRecord();
    void WarmFromRecord(const std::string& rec);
    // alpha: the value every attachment is cleared to in the pass (red, green
    // and blue 0; the clear is skipped when it is below 0)
    void WarmUpPass(const char* name, Vulkan::Image* c0, u32 layer0, Vulkan::Image* c1, u32 layer1, Vulkan::Image* depth,
                    float alpha = 0.0f);

    void DrawScanline(u32 line) override;
    void DrawSprites(u32 line) override;

    void Start3DRendering() override;
    void Finish3DRendering() override;
    void Restart3DRendering() override;
    void SwapBuffers() override;
    void FrameReturned() override;
    void PolygonsFinal(Polygon* bank, u32 num, u32 dispcnt) override;

    void VBlank() override;
    void VBlankEnd() override;

    void AllocCapture(u32 bank, u32 start, u32 len) override;
    void SyncVRAMCapture(u32 bank, u32 start, u32 len, bool complete) override;
    bool HoldVRAMCapture(u32 bank, u32 start, u32 len) override;
    bool CaptureHoldPending() override;
    bool CaptureHoldBehind() override;
    void ReadHeldCapture(u32 bank, u32 start, u32 len, u8* bankBytes, bool dirty) override;
    void ReleaseHeldCapture() override;
    bool CaptureHoldLate() override;

    // Vulkan has no handle the core could pass around: returns false, the
    // frontend uses GetOutput() instead
    bool GetFramebuffers(void** top, void** bottom) override;

    bool NeedsShaderCompile() override;
    void ShaderCompileStep(int& current, int& count) override;

    // ---- frontend interface ----
    // the finished frame (front buffer after SwapBuffers): a 2 layer RGBA8
    // array, layer 0 = top screen, layer 1 = bottom screen, ScreenW x ScreenH,
    // complete once tick OutputTick() has been reached on the GPU. The image is
    // left in SHADER_READ_ONLY_OPTIMAL (or GENERAL) after the frame's last use.
    // Inside the VBlank callback (see SetVBlankCallback()) the frame just
    // composed is still the back buffer (SwapBuffers() only runs at the end
    // of the frame): these then return it, not the previous frame
    Vulkan::Image& GetOutput() { return FPOutputTex[OutputIndex()]; }
    u64 OutputTick() const { return FPOutputTick[OutputIndex()]; }
    // false when GetOutput() does not hold the latest frame: its VBlank was
    // composed into a direct target (see SetDirectTarget()) or wrote nothing.
    // A frame that ran no VBlank leaves this as the previous frame left it
    bool OutputValid() const { return FPOutputValid[OutputIndex()]; }
    int GetScaleFactor() const { return ScaleFactor; }
    // The 3D scene at a scale of its own under the renderer's (a frontend
    // whose panels show the renderer's scale 1:1 composes the screens at
    // that scale, effect and all, while the player asked for a lower 3D
    // resolution): every scene drawn at `scale` when it is a step of the
    // dynamic resolution's chain, as that draws it there, a capture's at the
    // renderer's scale; 0 none. Taken at the next SetRenderSettings();
    // HeldSceneScale() then says whether it is in force (0: the scenes follow
    // the dynamic resolution as before)
    void SetSceneScale(int scale);
    int HeldSceneScale() const;
    // the scenes the 3D's dynamic resolution built a step lower at a cut,
    // before any of them was late (VKRenderer3D::DynCutDown()), and the GPU
    // time of a frame at the full scale it predicted for the last one
    u64 CutDowns() const;
    s64 CutPredictedUs() const;
    Vulkan::Scheduler& GetScheduler() { return Sched; }
    // where the pipeline cache is loaded from and saved to (empty = none)
    void SetPipelineCachePath(const std::string& path) { PipelineCachePath = path; }
    void SavePipelineCache();

    // ---- fused output ----
    // The fused output pass (on unless MELONDS_VK_FUSED=0) composes both
    // screens at VBlank from the 2D engines' DS resolution resolve results,
    // sampling the hi-res sources only where they show. By default it writes
    // GetOutput(). A frontend that scans out an image with both screens at
    // exactly ScreenW x ScreenH can have the next VBlank write there instead:
    // SetDirectTarget() before running the frame, then TakeDirectComposed()
    // tells whether that frame's output went there (GetOutput() is then not
    // updated and OutputValid() is false). The image must be single layer RGBA8, its tracking state is
    // reset here (previous contents are discarded). A screen can be written
    // rotated by 180 degrees (a panel mounted upside down).
    bool FusedEnabled() const { return Fused; }

    // ---- the 2D layers' scroll per line (the frontend's motion smoothing) ----
    // Off unless asked for: then every line of every frame keeps, per DS screen, the
    // scroll offsets of the text backgrounds it shows and which of them are on, as the
    // line was drawn. The frontend reads the frame's lines at its hand over (all 192
    // drawn): between two frames the content of such a layer moved by the change of its
    // offsets, exactly
    struct LineScroll
    {
        u16 X[4], Y[4];
        u8 Text;        // the backgrounds that are text layers and on (bit per BG)
    };
    void SetScrollJournal(bool on) { ScrollJournalOn = on; }
    // screen 0 the top one, 1 the bottom; 192 lines
    const LineScroll* ScrollJournal(int screen) const { return reinterpret_cast<const LineScroll*>(ScrollLinesStore[screen]); }
    // With the journal on, also each engine's sprite memory as the frame's last line drew
    // it (engine A's 1 KB, then engine B's), the screen each engine was shown on and
    // whether its sprites were on: a sprite that moved between two frames moved exactly
    // by the change of its position
    const u8* OamJournal() const { return OamStore; }
    int OamScreen(int engine) const { return OamOnScreen[engine]; }
    bool OamShown(int engine) const { return OamOn[engine]; }
    // With the journal on and this too (the exact mode of the smoothing): every line of
    // every frame keeps, per DS screen, the 2D registers its engine drew the line with, in
    // the layout MotionSmooth's painter reads (shaders/SmoothPaintCS.glsl, a line's words),
    // and at the last line the palettes and the engine each screen showed. The engines'
    // memory (VRAM, extended palettes) the frontend reads from the GPU as the frame left it
    void SetPaintJournal(bool on) { PaintJournalOn = on; }
    bool PaintJournal() const { return ScrollJournalOn && PaintJournalOn; }
    const u32* PaintLines() const { return &PaintLineStore[0][0][0]; }
    const u8* PaletteJournal() const { return PalStore; }
    int PaintEngine(int screen) const { return PaintEngineOf[screen]; }
    const melonDS::GPU& Gpu() const { return LiveGPU; }
    // the engines' memory as the last line drew it (nullptr until a frame was journalled):
    // part 0 BG VRAM, 1 OBJ VRAM, 2 BG extended palettes, 3 OBJ extended palettes, of engine e
    const u8* PaintMemory(int part, int e) const
    {
        if (PaintMem.empty())
            return nullptr;
        static constexpr size_t kAt[4][2] = {{0, 512 * 1024}, {640 * 1024, 896 * 1024}, {1024 * 1024, 1056 * 1024}, {1088 * 1024, 1096 * 1024}};
        return PaintMem.data() + kAt[part][e];
    }
    // the 3D scene the frame shows (the core's render list) and whether engine A shows
    // the 3D layer
    u32 ScenePolygonCount() const;
    // the 3D layer the frame composed (the 3D renderer's colour buffer, RGBA8 at the scale
    // it was drawn at: Width / 256), for the frontend's motion smoothing to copy before the
    // next scene draws over it; nullptr when there is none
    Vulkan::Image* Layer3DImage();
    const melonDS::Polygon* const* ScenePolygons() const;
    // the motion smoothing's scenes drawn between the frames (VKRenderer3D::SetBetweenAuto(), BetweenPicture())
    void SmoothBetweenAuto(bool on, int quarters);
    void SmoothSceneThreadAlways(bool on);
    Vulkan::Image* SmoothBetweenPicture(int k, int q, int& lastScreen, u64& lastSeq);
    Vulkan::Image* SmoothBetweenPictureBefore(int k, int q);
    int SmoothBetweenStillRun();
    bool SceneShown() const;
    // ... and engine A showing its own layers (graphics display): in a display of VRAM or of
    // the capture FIFO the picture on show is one the game captured before, not this scene
    bool SceneShownDirect() const;
    // ... or engine A showing a VRAM bank the display capture writes every frame with the 3D in
    // it (a game that blends each frame into the one before, Pokemon's title): what is on show is
    // the scene drawn the frame before
    bool SceneShownCaptured() const;
    // (tests: engine A's DISPCNT, the capture control and which screen engine A is on)
    void DisplayRegs(u32& dispcntA, u32& capcnt, u32& powcnt) const;
    // lines per chunk of the 2D work handed to the GPU while the frame is
    // emulated (0: all of it at VBlank); takes effect from the next line
    int GetChunkLines() const { return ChunkLines; }
    // running counts of the heavy GPU work kinds the emulation thread has
    // handed the renderer: 3D scenes drawn and hi-res display captures. The
    // frontend's pacer tells from them what a stretch of submissions holds
    // (a 3D scene or not) and predicts its GPU time from like stretches only
    u32 ScenesSubmitted() const { return Scenes3D; }
    u32 CapturesSubmitted() const { return CapturesHigh; }
    // the 3D scenes among ScenesSubmitted() that were drawn whole: the frame
    // planner keeps their GPU time apart from scenes drawn again in part
    u32 WholeScenesSubmitted() const { return ScenesWhole3D; }
    // 3D scenes whose vertices are mostly at other places than in the scene
    // before: the camera moves (counted by the 3D renderer while it looks at
    // the scenes for the 3x rule; the frontend's pacer reads it)
    u32 MovingScenesSeen() const { return ScenesMoving3D; }
    u32 ScenesMoving3D = 0;
    // the scale of the 3D layer on show (the 3D renderer's dynamic
    // resolution may have drawn it below GetScaleFactor()). Read in the
    // VBlank callback it is the scale of the scene the frame composed, which
    // is also the scene the GPU drew ahead of that frame's own work: the
    // frontend's pacer keeps its GPU times apart by it
    int LayerScaleShown() const;
    void SetChunkLines(int lines) { ChunkLines = std::clamp(lines, 0, 192); }
    // each chunk in two queue submissions, its 2D passes ahead of its fused
    // ones: the driver readies every render pass of a submission before the
    // GPU starts on the first, so the GPU starts on the chunk sooner, for a
    // submission more (scenes where the GPU makes the frame late)
    bool GetChunkSplit() const { return ChunkSplit; }
    void SetChunkSplit(bool split) { ChunkSplit = split; }
    // foreign: the image was handed to the display (released to the foreign
    // queue family in the GENERAL layout) after the frame that last wrote it,
    // and is taken back from there when lines of it are kept (see
    // FusedTarget). Whoever writes the image without the scheduler gives its
    // Serial a new value (Scheduler::NextSerial()).
    // tracked: an image the scheduler tracks all along (the frontend samples
    // it after the frame through the scheduler): its state is kept, so the
    // frame's passes wait for whatever used it last
    void SetDirectTarget(Vulkan::Image* img, int topRow, int bottomRow, bool topRotate = false, bool bottomRotate = false,
                         bool foreign = false, bool tracked = false);
    bool TakeDirectComposed();
    // the lines of each screen the frame composed into a tracked direct
    // target drew (the others it kept as the target held them): bit l % 64
    // of [screen][l / 64], from SetDirectTarget() on
    void DirectDrawnLines(u64 out[2][3]) const { memcpy(out, DirectDrawn, sizeof(DirectDrawn)); }
    // The output of a frame whose 3D scene was drawn at the lower scale (the
    // 3D renderer's dynamic resolution, MELONDS_VK_DYNRES): a frontend that
    // shows each screen's part of the direct target through a rectangle it
    // can size per frame (a display plane that scales to the panel anyway)
    // says so here. Such a frame is then composed at the scene's scale into
    // the top left of each screen's part (256 x 192 times DirectScale()
    // pixels from the screen's row; a rotated screen is rotated inside that
    // rectangle), 2D included, and the frontend shows that rectangle: the
    // fused pass costs by the pixels it writes. DirectScale() is the scale
    // of the frame TakeDirectComposed() last reported. Without it (the
    // default, and with MELONDS_VK_DYNRES_PLANE=0) every frame is composed
    // at the renderer's scale and only the 3D layer is sampled smaller
    void SetOutputFollowsLayer(bool on) { DynPlane = on && DynPlaneAllowed; }
    // ... composed at no less than w x h pixels per screen all the same (the
    // panels' size: what shows it then only ever shrinks it, so a frame at
    // the 3D renderer's deep step is not enlarged by a display plane's
    // filter); 0, 0: down to the layer's scale
    void SetOutputLeast(int w, int h)
    {
        OutLeastScale = std::max((w + 255) / 256, (h + 191) / 192);
    }
    // ... and at no more than `scale` (0: no limit): a frontend that resamples
    // the target to a smaller size itself takes no more pixels than it uses
    void SetOutputMost(int scale) { OutMostScale = scale; }
    // ... with the 3D layer sampled linearly when it was drawn finer than
    // that: at half its scale the average of the four texels under a pixel
    // (only in the frames that follow the layer, as the limit)
    void SetOutputLinear3D(bool on) { OutLinear3D = on; }
    // (and it does so for this output: composed straight into the target)
    bool OutputFollowsLayerNow() const { return DynPlaneLive; }
    // The frontend's LCD screen effect for the frames composed into a direct
    // target, drawn by the fused output pass as it writes each pixel: the
    // pixel's colour times a factor that depends only on where the pixel is
    // (the frontend works the factors out, ScreenFxTile.h). Key tells the
    // effects apart (it goes into the lines' push constants, so the lines a
    // target keeps are drawn again when it changes); Mode 1 multiplies every
    // pixel by Gain, Mode 2 by the factor tile of its screen and scale. Never
    // applied to the renderer's own output (GetOutput()). Set it with the
    // direct target, between frames
    static constexpr int FxTileSize = 12;       // a whole number of periods at scales 1 to 4
    static constexpr int FxTileLayers = 8;      // screen s, scale k: layer s * 4 + k - 1
    struct OutputFxDesc
    {
        u32 Key = 0;            // ScreenFx::Code(): effect | cell size << 5 (0 with Mode 0)
        int Mode = 0;           // 0 none, 1 one factor, 2 the tiles
        float Gain[3] {1.0f, 1.0f, 1.0f};
        // Mode 2: FxTileLayers tiles of FxTileSize x FxTileSize factors, RGBA,
        // rows in the target's row order, repeating over the screen from its
        // top left as composed into the target
        std::vector<float> Tiles;
    };
    void SetOutputFx(const OutputFxDesc& d);
    // The time from one vblank of the display to the next in microseconds,
    // told by a frontend that shows one frame per vblank (0: not known, as
    // for every other use). The 3D renderer holds the times of its scenes
    // against it to see frames that came a vblank late (see DynStarved())
    void SetDisplayPeriodUs(double us) { DisplayPeriodUs = us; }
    double DisplayPeriod() const { return DisplayPeriodUs; }
    int DirectScale() const { return DirectScaleDone ? DirectScaleDone : ScaleFactor; }

    // Called at the end of every VBlank, once the frame's output (GetOutput()
    // or the direct target) is composed and submitted. The frame is complete
    // there: the scanlines after VBlank only emulate towards the next frame
    // (and record its 3D scene), so a frontend can present from this callback
    // while the emulation thread runs the rest of the frame, instead of after
    // RunFrame() returns. The callback runs on the emulation thread inside
    // RunFrame(); empty (the default) calls nothing
    void SetVBlankCallback(std::function<void()> cb) { VBlankCallback = std::move(cb); }

    // ---- frames nobody sees (a frontend's fast forward) ----
    // A frontend that runs frames it never shows says so before each
    // RunFrame(), with the fused output on. shown false: the frame's output
    // is not composed (no fused pass, chunked or at VBlank; GetOutput() is
    // not valid for it), and its 2D engines do no work (engine A still does
    // when the frame captures, see Draw2D). nextShown false: the 3D scene
    // line 215 of this frame draws, which only the next frame shows or
    // captures, is not drawn either while no display capture is armed for
    // the next frame (see CaptureLikely()). The texture cache is still
    // brought up to date there, so should the next frame show the scene or
    // capture it after all, its line 0 draws exactly the scene line 215
    // would have drawn (VKRenderer3D::SkippedSceneAtLineZero()). Display
    // captures, their 1x layers and every byte the emulated machine reads
    // back are made as always: what the console sees does not depend on
    // these.
    void SetFrameShown(bool shown, bool nextShown)
    {
        OutputSkip = Fused && !shown;
        SceneSkipNext = Fused && !nextShown;
    }
    // Fast forward on or off: while on, the 3D scenes are drawn at 2x (at
    // the renderer's scale where that is 2x or 1x), straight from the full
    // scale, wherever the capture rules allow (what the game reads stays
    // exact, see the exact read), and the dynamic resolution's rules learn
    // nothing; off again the scale is back at the full one at once with the
    // rules' records clean (VKRenderer3D::SetFastForwardScale()). Off also
    // ends SetFrameShown()'s skipping
    void SetFastForward(bool on);
    // the 3D renderer's seam joins above 1x (VKRenderer3D::SetSeamJoins())
    void SetSeamJoins(bool on);
    // counts for the frontend's log: frames whose output was not composed,
    // scenes not drawn at line 215, and of those drawn after all at line 0
    struct SkipCounts
    {
        u64 Outputs = 0, Scenes = 0, LateScenes = 0;
        u64 Idle2D[2] {};       // frames engine A / B did no 2D work
        u64 Rederive2D[2] {};   // idle frames after which it derived all its VRAM again
    };
    SkipCounts GetSkipCounts() const;

    // ---- frontend overlay ----
    // A frontend's text box (an fps counter) drawn over the DS top screen by
    // the fused output pass itself, as its last draw on that screen: no pass,
    // submission or copy of its own. The pipeline is the frontend's (single
    // RGBA8 attachment, dynamic viewport and scissor, no vertex input, no
    // descriptor sets); it is drawn as one triangle over a viewport of the
    // box. X, Y, W, H place the box on the upright screen in output pixels;
    // a screen written rotated gets the box at the mirrored place, and the
    // renderer sets bit 0 of the first push word then, so the shader turns
    // its contents too. Copied here; Pipeline null (the default) draws
    // nothing and records nothing. Set it between frames on the emulation
    // thread. Only with the fused output on.
    //
    // There are kOverlaySlots boxes, drawn in slot order (slot 0 is the
    // performance overlay's, SetOverlay(o) alone sets it). A box may show
    // one of the renderer's overlay pictures (Pic >= 0, SetOverlayPicture()):
    // its pipeline layout then has OverlayPictureLayout() as set 0 (one
    // combined image sampler, linear, clamped to the edge), bound for it.
    // No slot in use: nothing is recorded, as with none before
    struct OverlayDraw
    {
        VkPipeline Pipeline = VK_NULL_HANDLE;
        VkPipelineLayout Layout = VK_NULL_HANDLE;
        int X = 0, Y = 0, W = 0, H = 0;
        int Pic = -1;               // the overlay picture sampled, -1 none
        u32 PushBytes = 0;          // at most sizeof(Push), a multiple of 4
        u32 Push[32] {};
        // Where the box goes when it is drawn on the panel (SetOverlayOnPanel()):
        // PanelW > 0 places it at PanelX, PanelY, PanelW x PanelH pixels of a
        // top screen PanelRef pixels wide, measured from its top left (the
        // panel's own pixels where the screen is shown that wide: a picture
        // drawn at the panel's pixels lands texel for pixel). FontGrid: the
        // box is a pixel font laid out in DS pixels (X..H at the renderer's
        // scale), each DS pixel a whole number of panel pixels. Neither: X..H
        // scaled to the screen as shown
        float PanelX = 0, PanelY = 0, PanelW = 0, PanelH = 0, PanelRef = 0;
        bool FontGrid = false;
    };
    static constexpr int kOverlaySlots = 16;
    static constexpr int kOverlayPictures = 24;
    void SetOverlay(const OverlayDraw* o) { SetOverlay(0, o); }
    void SetOverlay(int slot, const OverlayDraw* o);
    // An RGBA8 picture for the boxes (rows top to bottom, w x h, at most
    // 2048 x 1024; its alpha as the frontend's shader reads it): copied
    // here and uploaded right before the next frame is composed, into an
    // image made anew only when it outgrows the one it has. The lines under
    // every box that shows it are drawn again. Between frames, emulation
    // thread; false when it is not taken (no such picture, too large)
    bool SetOverlayPicture(int pic, const u8* rgba, int w, int h);
    // its image goes (once the GPU is done with it); boxes still naming it draw nothing
    void DropOverlayPicture(int pic);
    // set 0 of a pipeline layout for boxes with a picture
    VkDescriptorSetLayout OverlayPictureLayout() const { return OverlayPicSetLayout; }

    // ---- the overlay drawn over the finished panel picture ----
    // Where the frontend makes the panels' pixels in a pass of its own (an LCD
    // effect from a copy, a copy scaled to the panel), the boxes belong over
    // that pass's result, at the panel's pixels, untouched by the effect and
    // by any scaling. So the output pass draws them only into a direct target
    // the panels show as it is written, and not while SetOverlayOnPanel(true)
    // says the frontend draws them (a direct target it copies from); never
    // into the renderer's own output (GetOutput()), which is then the game
    // alone (the copy passes, the menu's frozen picture, shots). Where the
    // output pass does not draw them it does not draw the lines under them
    // again for them either. The frontend asks for them with PanelOverlays()
    // and records them over its picture with RecordPanelOverlays(). Between
    // frames on the emulation thread
    void SetOverlayOnPanel(bool on) { OverlayPanel = on; }
    // the output pass draws the boxes into what it composes now
    bool OverlayInPass() const { return DirectTarget && !OverlayPanel; }
    // moves on with every change to what the boxes show (a box set
    // differently, a picture replaced)
    u64 OverlayVersion() const { return OverlaySeq; }
    // nothing to draw: the frontend's work for the boxes ends at this one test
    bool OverlayEmpty() const { return OverlaysUsed == 0; }
    // one box as the frontend records it into its own pass
    struct PanelOverlayQuad
    {
        VkPipeline Pipeline = VK_NULL_HANDLE;
        VkPipelineLayout Layout = VK_NULL_HANDLE;
        VkDescriptorSet Set = VK_NULL_HANDLE;   // the picture's, or none
        VkViewport Vp {};                       // the whole box
        VkRect2D Clip {};                       // the part of it drawn (inside the screen)
        u32 PushBytes = 0;
        u32 Push[32] {};
    };
    // The boxes for a top screen shown in `screen` (target pixels, the screen's
    // rectangle as the panel scans it), at most `max` of them into `out`, in slot
    // order: the pictures uploaded and made ready to sample, the sets made.
    // quarters: how the panel's part of the target holds the screen, in quarter
    // turns: 0 upright, 2 turned by 180 degrees (the panel mounted upside down),
    // 1 and 3 a quarter turn (a portrait panel mounted landscape; 1: the
    // screen's top along the rectangle's left edge, as VkPresent draws it).
    // Outside any pass, before the frame's barriers are flushed; returns how many
    int PanelOverlays(const VkViewport& screen, int quarters, PanelOverlayQuad* out, int max);
    // inside a dynamic rendering of an RGBA8 target that holds the picture
    static void RecordPanelOverlays(VkCommandBuffer cmd, const PanelOverlayQuad* q, int n);

private:
    OverlayDraw Overlays[kOverlaySlots];
    int OverlaysUsed = 0;           // slots up to the last one set
    bool OverlayPanel = false;      // SetOverlayOnPanel()
    struct OverlayPicture
    {
        Vulkan::Image Img;
        int W = 0, H = 0;           // the picture in it (the image may be larger)
        std::vector<u8> Pending;    // waiting for the upload
        bool Ready = false;         // uploaded
    };
    OverlayPicture OverlayPics[kOverlayPictures];
    bool OverlayPicsPending = false;
    VkDescriptorSetLayout OverlayPicSetLayout = VK_NULL_HANDLE;
    // the lines of the top screen a box covers show something else now
    void MarkOverlayLines(const OverlayDraw& d, u64 version);
    // before a composition: the pictures waiting are uploaded
    void UploadOverlayPictures();
    std::function<void()> VBlankCallback;
    bool InVBlankCallback = false;
    // see SetFrameShown(): this frame composes no output; the scene of its
    // line 215 is not drawn (unless a capture may want it)
    bool OutputSkip = false, SceneSkipNext = false;
    SkipCounts SkipCount;
    static constexpr u64 kSkipCaptureQuiet = 120;
    // The 2D engines a frame's lines, sprites and VBlank go to: the
    // renderers, or for a frame nobody sees an engine that does nothing
    // (engine A still works for a frame that captures). Chosen at line 0
    // (Pick2D()), back to the renderers at line 262 (Restore2D(): the next
    // frame's first sprites). What the 2D renderers keep between frames is
    // compared with the registers and memory when they take up their lines
    // again, as after any change; the VRAM they read is derived anew when
    // one of their banks was taken off their slots while they were idle
    // (Idle2DUnmaps: GPU::VRAMUnmap2D at line 0)
    Renderer2D* Draw2D[2] {};
    std::unique_ptr<Renderer2D> Idle2DRenderer;
    u32 Idle2DUnmaps[2] {};
    void Pick2D();
    void Restore2D();
    // line 215 with SceneSkipNext set: may the next frame capture the scene?
    bool CaptureLikely() const;
    // VBlank (VKRenderer3D::SpeculateScene()): line 215 will most likely
    // pass the scene over, nothing is prepared ahead
    bool SceneSkipLikely() const;
    int OutputIndex() const { return InVBlankCallback ? BackBuffer : (BackBuffer ^ 1); }
    friend class VKRenderer2D;
    friend class VKRenderer3D;

    // the 3D renderer's scene thread is done with the scheduler (see
    // VKRenderer3D::RenderFrame)
    void Join3D();
    // ... and has nothing prepared from what is about to change
    void Drop3D();
    // the end of a 3D frame, from the thread that recorded it: counts the
    // scene and submits what was recorded
    // (returns the tick of the submission)
    u64 Scene3DDone(bool recorded, bool whole = false);
    friend class TexcacheVulkanLoader;

    Vulkan::Context& Ctx;
    Vulkan::Scheduler Sched;
    Vulkan::DescriptorCache Desc;
    VkPipelineCache PipeCache = VK_NULL_HANDLE;
    std::string PipelineCachePath;

    // samplers shared by every renderer, nearest filtering, keyed by address modes
    // intBorder: CLAMP_TO_BORDER on an integer format image needs the integer
    // transparent black border colour (same value, (0,0,0,0))
    VkSampler GetSampler(VkSamplerAddressMode u, VkSamplerAddressMode v, bool intBorder = false, bool linear = false);
    std::unordered_map<u32, VkSampler> Samplers;

    int ScaleFactor {};
    int ScreenW {}, ScreenH {};
    // the fused pass samples a 3D layer drawn at the lower scale (see
    // VKRenderer3D's DynRes) with linear filtering instead of nearest
    bool DynLinear = false;
    // see SetOutputFollowsLayer(); OutScale: the scale this frame's fused
    // passes compose the direct target at (set at line 0, held to
    // SetOutputMost()'s by the first ComposeFused())
    bool DynPlane = false, DynPlaneAllowed = true, DynPlaneLive = false;
    int OutLeastScale = 0, OutMostScale = 0;
    bool OutLinear3D = false;
    // see SetOutputFx(); FxTileTex holds the tiles (RGBA16F array, times 4/255:
    // FusedOutputFS OutputGain()), FxTileTex1 the same when every factor is
    // one for all three channels (FxTileOne: R16F, a fetch at the full rate)
    OutputFxDesc OutputFx;
    bool OutputFxDirty = false, FxTileOne = false;
    Vulkan::Image FxTileTex, FxTileTex1;
    double DisplayPeriodUs = 0;
    int OutScale = 0, DirectScaleDone = 0;

    // the 2D renderers' composited output (RGBA8, ScreenW x ScreenH) and the
    // 3D renderer's colour buffer, owned by those renderers
    Vulkan::Image* OutputTex3D = nullptr;
    Vulkan::Image* OutputTex2D[2] = {nullptr, nullptr};

    struct sFinalPassConfig
    {
        u32 uScreenSwap[192];
        u32 uScaleFactor;
        u32 uAuxLayer;
        u32 uDispModeA;
        u32 uDispModeB;
        u32 uBrightModeA;
        u32 uBrightModeB;
        u32 uBrightFactorA;
        u32 uBrightFactorB;
        float uAuxColorFactor;
        u32 __pad0[3];
    } FinalPassConfig {};

    struct sCaptureConfig
    {
        float uInvCaptureSize[2];
        u32 uSrcALayer;
        u32 uSrcBLayer;
        u32 uSrcBOffset;
        u32 uDstMode;
        u32 uBlendFactors[2];
        float uSrcAOffset[192];
        float uSrcBColorFactor;
        u32 __pad0[3];
    } CaptureConfig {};

    // images
    Vulkan::Image AuxInputTex;          // aux input (VRAM and mainmem FIFO), 256x256x2 A1R5G5B5 (R/B swizzled view)
    Vulkan::Image CaptureVRAMTex;       // 256*s x 256*s x 1, copy of a capture bank read while captured to
    Vulkan::Image FPOutputTex[2];       // final output, ScreenW x ScreenH x 2
    u64 FPOutputTick[2] {};
    bool FPOutputValid[2] {};
    // the fused pass of this VBlank wrote FPOutputTex[BackBuffer]
    bool FusedWroteOutput = false;
    Vulkan::Image CaptureOutput256Tex;  // 256*s x 256*s x 4 (one layer per VRAM bank), GENERAL
    Vulkan::Image CaptureOutput128Tex;  // 128*s x 128*s x 16, GENERAL
    // the capture images hold 1x1 stand-ins (same view type, nothing reads
    // them) until a capture of their size starts (EnsureCaptureImage()):
    // 32 MB at 4x, and most games capture at one size or not at all
    bool CaptureFull[2] {};             // [0] 128, [1] 256
    void EnsureCaptureImage(bool big);
    bool CreateCaptureImage(bool big, bool full);
    // the DS resolution form of the capture layers, for the CPU: every capture
    // pass is drawn a second time into these at 1x, with its varyings at the
    // positions of the middle hi-res texel of each DS pixel (DoCapture()), so
    // a texel holds exactly what the hi-res layer's texel (sx+m, sy+m) holds,
    // m = s / 2 rounded down at scale s ((4x+2, 4y+2) at 4x). The 1x layers
    // always exist (RGBA8, 2 MB)
    Vulkan::Image Capture1x256Tex;      // 256x256x4, GENERAL
    // the 1x draw's positions are in 1 / Capture1xUnits() of a DS pixel and
    // moved up and left by Capture1xShift() of them: the fragment centre of
    // DS pixel x at x + 0.5 is the centre of hi-res texel s*x + m at
    // x + (m + 0.5) / s, half a texel past it where s is even (8p - 1 in
    // eighths at 4x), on it where s is odd
    int Capture1xUnits() const { return 2 * std::max(ScaleFactor, 1); }
    int Capture1xShift() const { return (std::max(ScaleFactor, 1) & 1) ? 0 : 1; }
    Vulkan::Image Capture1x128Tex;      // 128x128x16, GENERAL
    // per 1x layer (0-15: 128x128 layers, 16-19: 256x256 layers), a serial of
    // its last capture draw
    u64 CaptureLayerSerial[20] {};
    u64 CaptureDrawSerial = 0;
    // host visible copies of a 1x layer (RGBA8, 256x256x4 bytes): the layer
    // and its serial when the copy was recorded (key -1: none), the tick
    // the copy completes with. The frame's last capture call records one right
    // after the 1x pass, in its own submission ahead of the hi-res pass, so
    // SyncVRAMCapture() waits for the DS resolution work only. Two of them:
    // the one a held capture copy of the core still has to be read from
    // (CapCopyHeld, see GPU::CapHold) is left alone, the next capture's copy
    // goes to the other
    struct CaptureCopy
    {
        Vulkan::Buffer Buf;
        int Key = -1;
        u64 Serial = 0;
        u64 Tick = 0;
    };
    CaptureCopy CapCopies[2];
    int CapCopyHeld = -1;
    int FindCaptureCopy(int key) const;
    const u8* WaitCaptureCopy(int idx);
    void UnpackCaptureCopy(const u8* texels, u32 bank, u32 start, u32 len, u8* bankBytes, bool dirty);
    // the longest a SyncVRAMCapture() waited for its copy since VBlank, in
    // microseconds, in frames whose scene went to the scene thread (see
    // CaptureHoldLate())
    u64 CapWaitUs = 0;
    // the 1x layer the frame's capture calls wrote (-1: none yet)
    int CaptureFrameKey = -1;
    // Early readback (MELONDS_VK_CAPEARLY=0: off): while the CPU keeps reading
    // the display capture back (SyncVRAMCapture() in the last
    // kCapReadHotFrames frames), the VBlank capture of a frame draws its 1x
    // layer and the readback copy before the hand over instead of after it,
    // so a read at the start of VBlank waits for the DS resolution work and
    // not for the frame's output passes in front of it
    static constexpr int kCapReadHotFrames = 30;

    // ---- the lower 3D scale in frames that capture ----
    // The 1x capture the game can read samples the 3D layer where texel
    // (2, 2) of each DS pixel is at the full scale; a picture at the lower
    // scale has no sample there, so the bytes of a capture of such a frame
    // differ at polygon edges. They only reach the game when something reads
    // them (SyncVRAMCapture() / HoldVRAMCapture(): a CPU read, a texture
    // decode, a savestate): everything shown takes the hi-res layers.
    // MELONDS_VK_DYNRES_CAPLIVE=1 (default 0: a frame that captures is at
    // the full scale, VKRenderer3D::RequireFullScale()) lets the scale rule
    // act in capture frames while the game captures frame after frame
    // (kCapLiveStreak frames in a row: every layer on show is written again)
    // and nothing has read capture bytes for kCapLiveQuiet capture frames.
    // A read that finds a layer captured from a lower scale frame is counted
    // and logged, and capture frames stay at the full scale from then on.
    // (=2, for measuring what an exact read would allow: such reads are only
    // counted and the rule comes back after the quiet frames.)
    // =3: the exact read, see below
    int CapLiveMode = 3;
    // (1 frame: a capture of the lazy form is known by its own form, and a
    // scene that starts heavy behind a cut, where the game captures from its
    // first 3D frame on, can go a step lower from its second frame instead of
    // its ninth; whatever reads such a capture gets the full scale's bytes all
    // the same, the exact read)
    static constexpr u32 kCapLiveStreak = 1, kCapLiveQuiet = 30;
    u32 CapStreakFrames = kCapLiveStreak, CapQuietFrames = kCapLiveQuiet;
    u32 CapStreak = 0, CapQuiet = 0;
    bool CapLowBarred = false;
    // per capture layer (the keys of CaptureLayerSerial): its last capture
    // was of a lower scale frame
    bool CapLayerLow[20] {};
    struct
    {
        u64 Frames = 0, LowFrames = 0, Reads = 0, LowReads = 0;
    } CapLiveCount;
    // After a reset or a state load (CapLoadQuiet) the quiet counts from
    // there: the counter starts at nothing, so a game that captures every
    // frame was held at the full scale for the first kCapLiveQuiet capture
    // frames whether it read or not (Solatorobo's clouds after the state
    // load: 4x until frame 30, a vblank lost every fifth frame, while the
    // frames behind them had lost time from frame 22 on). While nothing has
    // read a capture since the reset, the streak alone allows a capture frame
    // at any scale; the first read brings the kCapLiveQuiet frames back. A
    // read of a capture of a lower scale frame gets the bytes of a full scale
    // one either way (the exact read, below), so it is the cost of a second
    // draw per read that the quiet frames keep away, not a difference in the
    // bytes. MELONDS_VK_DYNRES_LOADSTEP=0: the quiet frames from the reset
    bool CapLoadQuiet = true, CapReadSinceReset = false;
    bool CaptureLowAllowed() const
    {
        return CapLiveMode && !CapLowBarred && CapStreak >= CapStreakFrames &&
               (CapQuiet >= CapQuietFrames || (CapLoadQuiet && !CapReadSinceReset));
    }
    void NoteCaptureRead(int key);
    void LogCapLive() const;

    // ---- the exact read (MELONDS_VK_DYNRES_CAPLIVE=3) ----
    // Capture frames may be at the lower scale as under =1, and whatever
    // reads a capture of such a frame gets the bytes a full scale frame
    // would have given: the layer is made again first, from the frame's 3D
    // scene drawn a second time at the full scale (VKRenderer3D's kept
    // scenes) and the capture pass drawn again over that picture, the 1x
    // layer and the hi-res one (SettleCapture()). Nothing is drawn twice
    // while nothing reads.
    // What a capture pass reads besides the 3D picture is kept per layer
    // only for the form the pass has in the games that capture every frame
    // (the lazy form): one capture call per frame, at VBlank, for all of
    // its lines, no source B, and every line either without 3D in source A
    // or with the 3D layer as the only hi-res source and no BG0 mosaic
    // (CaptureFS cSrcA 3: the DS resolution programs, copied here) or the
    // 3D layer alone as source A. A lower scale frame whose capture has
    // another form shows the full scale picture from that moment
    // (ShowFullScale(): the scene on show drawn again, as
    // RequireFullScale() does at line 0, before the capture or the
    // compositor pass reads it), and capture frames only go to the lower
    // scale after CapStreakFrames frames of the lazy form in a row.
    // A capture layer kept so is settled before anything can carry its
    // hi-res picture into bytes the game may read: a read of the layer, a
    // capture that reads a capture layer as source B, capture layers mapped
    // as texture memory when a scene is built, capture layers mapped as BG
    // or sprite memory of engine A (and frames with either mapping are at
    // the full scale), and a kept scene that got kCapKeptAge scenes old (the
    // texture layers held back for it are free again).
    // The compositor of engine A puts the 3D layer into an output the
    // capture pass samples only when the lines have a second hi-res source,
    // a capture layer shown as BG: the mapping above ends the lower scale
    // at the first such line, before those lines are composed. (Not with
    // MELONDS_VK_2DFULL, MELONDS_VK_FUSED=0, MELONDS_VK_CAPFUSED=0 or
    // MELONDS_VK_CAPPROG=0: capture frames are then at the full scale.)
    bool CapExact = false;
    static constexpr u64 kCapKeptAge = 8;
    struct CapKept
    {
        // VKRenderer3D's slot of the frame's scene (-1: the layer is not kept)
        int Scene = -1;
        // CaptureFS FusedA with runs of cSrcA 3, else the plain pass over
        // the 3D layer
        bool Fused = false;
        u32 CapSize = 0, Layer = 0;
        // destination rows of the layer, vertices and config as the hi-res
        // draw of the capture call had them
        int Y0 = 0, Y1 = 0, DstBase = 0, NumVtx = 0;
        u16 Vtx[12 * 4] {};
        sCaptureConfig Config {};
        struct Run
        {
            int T0, T1;
            s32 Push[12];
        };
        std::vector<Run> Runs;
        // copies of CapProgTex and CapTransTex as the frame's capture read them
        Vulkan::Image Prog, Trans;
    };
    CapKept CapKeep[20];
    // layers kept (CapKeep[].Scene >= 0)
    u32 CapKeptCount = 0;
    // this frame: the kept scene of the 3D picture on show (-1: it is at the
    // full scale), the capture calls so far and whether all were lazy
    int CapFrameScene = -1;
    u32 CapFrameCalls = 0;
    bool CapFrameLazy = true;
    // capture frames in a row whose capture had the lazy form
    u32 CapFormStreak = 0;
    // MELONDS_VK_CAPEAGER=N (testing): the capture of every N-th capture
    // frame counts as not lazy
    u32 CapEagerEvery = 0;
    // MELONDS_VK_CAPREADEVERY is set (testing)
    bool CapTestReads = false;
    enum { Settle_Read = 0, Settle_SourceB, Settle_Texture, Settle_Shown, Settle_Aged, Settle_Count,
           // (made ahead, counted apart: CapAheadCount)
           Settle_Ahead = Settle_Count };
    struct
    {
        u64 Kept = 0, Settles[Settle_Count] {}, Shows = 0, TexLost = 0, NoKeep = 0, Missed = 0;
        // capture frames held at the full scale: by the streak and quiet
        // rule, by the form of the captures before, by engine A's mapping
        u64 HeldRule = 0, HeldForm = 0, HeldShown = 0;
        u64 RecordUs = 0, ReadUs = 0, ReadMaxUs = 0, ReadsTimed = 0;
    } CapExactCount;
    // (a read that settled its layer: timed until its bytes are there)
    bool CapReadSettled = false;
    void DropCapKept(int key);
    void DropAllCapKept();
    bool EnsureCapKeptImages(CapKept& k);
    bool EngineAShowsCapture();
    int CaptureLineKind(int t, s32* push);
    // the capture call [ystart, yend) has the lazy form
    bool CaptureCallLazy(int ystart, int yend, bool last, bool usesrcb, bool capfused, u32 srcA, u32 dstmode);
    void SettleCapture(int key, int why);
    void SettleAllLow(int why);
    void SettleBeforeScene();
    // (why: VKRenderer3D::Why_*, for its count of two steps at once)
    void ShowFullScale(int why);
    // ---- the exact read ahead (MELONDS_VK_CAPAHEAD=0: off) ----
    // A read of a layer kept from a lower scale frame waits for the scene
    // drawn again and the capture made again, 10 to 15 ms of GPU on the
    // Mali-G52 per layer: Solatorobo reads both capture banks at every scene
    // cut, two frames after its fade ends, and that frame lost one or two
    // vblanks on every device. In front of such reads the game holds its 3D
    // scene still while it fades (it sends the same scene again, the kept
    // frame is shown unchanged) and the GPU has next to nothing to do. So a
    // capture of a scene whose picture stood still for kCapAheadStill scenes
    // is made at the full scale right after the frame's own work went to the
    // GPU (CaptureAhead(), at VBlank behind the frame's capture), with the
    // readback copy a read takes: a read finds the layer as a full scale
    // frame leaves it and its copy done, as at the full scale. The scene is
    // drawn at the full scale once for the picture (VKRenderer3D's
    // KeptScenePicture()); every further capture of it is only the capture
    // pass made again over that picture. The bytes are those of the exact
    // read, made earlier; the scale rules see nothing of it. Captures of
    // moving scenes are left to the read as before.
    bool CapAhead = true;
    static constexpr u32 kCapAheadStill = 4;
    void CaptureAhead(int key);
    struct
    {
        // layers made ahead, of them over a full scale picture drawn before,
        // and reads that found their layer made ahead
        u64 Made = 0, Shared = 0, Found = 0, RecordUs = 0;
    } CapAheadCount;
    // per capture layer: made ahead since its last capture, no read yet
    bool CapLayerAhead[20] {};
    bool CapEarly = true;
    int CapReadHot = 0;
    int RecordCaptureReadback(int key);

    // pipelines
    VkDescriptorSetLayout FPSetLayout0 = VK_NULL_HANDLE, FPSetLayout1 = VK_NULL_HANDLE;
    VkPipelineLayout FPLayout = VK_NULL_HANDLE;
    VkPipeline FPPipeline = VK_NULL_HANDLE;
    VkDescriptorSetLayout CapSetLayout0 = VK_NULL_HANDLE, CapSetLayout1 = VK_NULL_HANDLE;
    VkPipelineLayout CapLayout = VK_NULL_HANDLE;
    VkPipeline CapPipeline = VK_NULL_HANDLE;
    VkShaderModule Shaders[5] {};
    VkDescriptorSetLayout EmptySetLayout = VK_NULL_HANDLE;  // set 0 of layouts without uniform buffers

    // static vertex data: the 0..1 rect (CaptureProgFS) then the -1..1 final pass quad
    Vulkan::Buffer StaticVtxBuf;
    static constexpr VkDeviceSize RectVtxOffset = 0;
    static constexpr VkDeviceSize FPVtxOffset = 6 * 2 * sizeof(float);

    u16* AuxInputBuffer[2] {};
    u8 AuxUsageMask {};

    u32 DispCntA {}, DispCntB {};
    u16 MasterBrightnessA {}, MasterBrightnessB {};
    u32 CaptureCnt {};

    bool NeedPartialRender {};
    // the partial render of this line is only the chunk below: engine A keeps
    // its lines for after the hand over (see VBlank(), Defer2D)
    bool ChunkSkipA {};
    // lines per chunk the 2D work is submitted in while the frame is emulated
    // (MELONDS_VK_CHUNK, 0: all of it at VBlank)
    int ChunkLines = 96;
    u32 Scenes3D = 0, CapturesHigh = 0, ScenesWhole3D = 0;
    // see SetChunkSplit() (MELONDS_VK_CHUNKSPLIT=1: from the start)
    bool ChunkSplit = false;
    int LastLine {};
    int LastCapLine {};
    int Aux0VRAMCap {};

    // fused output state, see FusedEnabled()
    bool Fused = true;
    // display capture computes engine A's 2D output itself (MELONDS_VK_CAPFUSED=0: off)
    bool CapFused = true;
    // engine A's VBlank pass moves after the present when no line shows it
    // (MELONDS_VK_DEFER2D=0: off)
    bool Defer2D = true;
    // per line state of the final pass (VKRenderer::RenderScreen())
    struct sFusedLine
    {
        u32 Modes;          // display mode A | mode B << 2 | screens on << 4
        u32 Bright[2];      // master brightness mode | factor << 8, engines A and B
        // engine A VRAM display / FIFO: 0 none, 1 aux input snapshot,
        // 2 capture layer, 3 copy of the capture layer rows (FusedOutputFS
        // cPath 2 to 4), then the layer and colour factor
        u32 AuxKind;
        u32 AuxLayer;
        float AuxFactor;
    };
    sFusedLine FusedLines[192] {};
    // FusedOutputFS push constants: the state of a run of lines
    struct FusedPush
    {
        s32 Config;     // scale factor
        s32 Bright;     // master brightness mode | factor << 8
        s32 AuxLayer;
        float AuxFactor;
        s32 Src0[4];
        s32 Src1[4];
        s32 Place[4];   // from gl_FragCoord, rotated 180, viewport origin x/y
        // path 6: BG0 offset x, offset y - line, BG0 mosaic enable, mosaic size x
        // path 9: the capture BG's reference x, reference y - 256 * line (8.8), its
        // mosaic enable, mosaic size x
        s32 Line3D[4];
        // the frontend's effect (SetOutputFx()): mode 1 the factor times 4/255;
        // mode 2 the tile's offset (xy, tiles) and layer (z)
        float FxGain[4];
    };
    // rows of a hi-res capture layer shown by VRAM display, copied before a
    // capture of the same frame overwrote them (256*s x 256*s, bank row r at
    // row r). A capture blending with the bank it writes copies the rows it
    // reads here too (instead of CaptureVRAMTex) unless that would overwrite
    // rows kept for the display, so one copy serves both.
    Vulkan::Image FusedAuxTex;
    // per bank row of FusedAuxTex: the DoCapture() call whose source bank
    // contents it holds (0 = none) and whether the fused pass shows it
    u32 FusedAuxRowCap[256] {};
    bool FusedAuxRowKept[256] {};
    u32 CapSerial = 0;
    // rows of the aux input as the final pass of each line would sample them
    Vulkan::Image FusedAux1xTex;
    VkDescriptorSetLayout FusedSetLayout0 = VK_NULL_HANDLE, FusedSetLayout1 = VK_NULL_HANDLE;
    VkPipelineLayout FusedLayout = VK_NULL_HANDLE;
    VkShaderModule FusedShaders[2] {};
    // the output pass with the frontend's effect (MakeFusedFxPipelines()):
    // FusedOutputFS_FX, set 1 with the tile (binding 11), the whole push block
    VkShaderModule FusedFxShader = VK_NULL_HANDLE;
    VkDescriptorSetLayout FusedFxSetLayout1 = VK_NULL_HANDLE;
    VkPipelineLayout FusedFxLayout = VK_NULL_HANDLE;
    // one per FusedOutputFS cPath, RGBA8 target
    static constexpr int FusedNumPaths = 12;
    VkPipeline FusedPipelines[FusedNumPaths] {};
    // paths 6, 7, 9, 10 and 11 per master brightness mode (FusedOutputFS cBright)
    VkPipeline FusedBrightPipelines[FusedNumPaths][3] {};
    static bool FusedPathPerBright(int path) { return path == 6 || path == 7 || path >= 9; }
    // A capture BG that is not scaled or turned (the two screen 3D games show
    // the other screen's picture so) takes its line values with the draw
    // (path 9) instead of from the scanline table per pixel
    // (MELONDS_VK_CAPSTRAIGHT=0: path 7 for every capture BG)
    bool FusedCapStraight = true;
    // the DS resolution pass (FusedOutputFS cMode 1) and the output pass
    // reading its result (cMode 2), for the paths it serves (2 and 5: the
    // paths with a hi-res source take the DS pixels without one from the
    // resolve colour texel)
    VkPipeline Fused1xPipelines[FusedNumPaths] {};
    VkPipeline FusedFrom1xPipelines[FusedNumPaths] {};
    // the same output pipelines with the frontend's effect drawn, one set per
    // kind (FusedOutputFS cFx: 1 the one factor, no tile fetch; 2 the RGB
    // tile; 3 the one channel tile), made at the first frame that has it
    // (SetOutputFx())
    static constexpr int kFxKinds = 3;
    VkPipeline FusedFxPipelines[kFxKinds][FusedNumPaths] {};
    VkPipeline FusedFxBrightPipelines[kFxKinds][FusedNumPaths][3] {};
    VkPipeline FusedFxFrom1xPipelines[kFxKinds][FusedNumPaths] {};
    bool FusedFxMade[kFxKinds] {}, FusedFxOk[kFxKinds] {};
    bool MakeFusedFxPipelines(int kind);
    // the kind of pipelines lines with the effect's mode take
    int FxKind(int mode) const { return (mode == 2 && FxTileOne) ? 3 : mode; }
    static bool FusedPathUses1x(int path) { return path == 2 || path == 5; }
    // final colours of the DS pixels whose output pixels all show the same
    // colour, 256x384 (screen s at rows 192*s), see ComposeFused()
    // (MELONDS_VK_FUSED1X=0: off)
    Vulkan::Image Final1xTex;
    bool Fused1x = true;
    // display capture with engine A's 2D output computed in the pass
    VkDescriptorSetLayout CapFusedSetLayout0 = VK_NULL_HANDLE, CapFusedSetLayout1 = VK_NULL_HANDLE;
    VkPipelineLayout CapFusedLayout = VK_NULL_HANDLE;
    VkShaderModule CapFusedShaders[2] {};
    VkPipeline CapFusedPipelines[4] {};     // one per CaptureFS cSrcA
    // engine A's resolve programs in the form the fused capture runs per
    // subpixel with the 3D layer as source (CaptureProgFS, CaptureFS cSrcA 3),
    // made for the rows of each capture (MELONDS_VK_CAPPROG=0: off)
    bool CapProg = true;
    Vulkan::Image CapProgTex, CapTransTex;  // 256x192 RGBA16F
    // per line, the Serial of engine A's ResolveTex the rows were made from
    // (0: none), valid while CapProgSerial holds the two images' Serials
    u64 CapProgLine[192] {};
    u64 CapProgSerial[2] {};
    // the pair made before (VKRenderer2D's ResolveTexAlt keeps engine A's
    // resolve result of alternating frames): programs of all 192 rows that
    // the current pair does not hold but this one does trade places with it
    Vulkan::Image CapProgTexAlt, CapTransTexAlt;
    u64 CapProgLineAlt[192] {};
    u64 CapProgSerialAlt[2] {};
    VkDescriptorSetLayout CapProgSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout CapProgLayout = VK_NULL_HANDLE;
    VkShaderModule CapProgShader = VK_NULL_HANDLE;
    VkPipeline CapProgPipeline = VK_NULL_HANDLE;
    // display capture blending with the hi-res VRAM bank it writes (same
    // offset): source B is read from the destination texel as input
    // attachment instead of from a copy of the bank (CaptureFS SelfB), in a
    // render pass object (MELONDS_VK_CAPSELF=0: the copy)
    bool CapSelf = true;
    VkRenderPass CapSelfPass = VK_NULL_HANDLE;
    VkFramebuffer CapSelfFB[4] {};          // CaptureOutput256Tex layers
    VkFramebuffer CapSelfFB1x[4] {};        // Capture1x256Tex layers
    VkDescriptorSetLayout CapSelfSetLayout2 = VK_NULL_HANDLE;
    VkPipelineLayout CapSelfLayout = VK_NULL_HANDLE, CapFusedSelfLayout = VK_NULL_HANDLE;
    VkShaderModule CapSelfShaders[2] {};    // CaptureFS SelfB, FusedA + SelfB
    VkPipeline CapSelfPipeline = VK_NULL_HANDLE;
    VkPipeline CapFusedSelfPipelines[4] {};
    bool InitCapSelf();
    Vulkan::Image* DirectTarget = nullptr;
    int DirectRow[2] {};
    bool DirectRotate[2] {};
    // coordinates from gl_FragCoord on every screen (MELONDS_VK_FRAGCOORD=1, for testing)
    bool FusedFragCoord = false;
    bool DirectComposed = false;
    // capture layers the fused pass samples for lines not composited at the
    // time (bits 0-15: 128x128 layers, 16-19: 256x256 layers)
    u32 FusedCapRefs = 0;

    // the fused pass of this frame was recorded (VBlank): nothing reads the
    // rows kept in FusedAuxTex any more this frame
    bool FusedComposed = false;

    // ---- lines kept in the direct target (MELONDS_VK_FUSEDKEEP=0: off) ----
    // A direct target (a scanout image) is drawn again every few frames, and
    // most of what the fused pass would write into it is often what it holds
    // already: a screen that did not change, a 3D scene drawn again only in
    // a few areas. Per target, the renderer remembers for every line of both
    // screens what it was drawn from (FusedLineKey: everything the fused
    // pass reads for the line; images by their Serial, the resolve rows by
    // their line version) and draws only the lines whose key differs, in
    // passes over their rows alone (whole tiles of 16 pixels at 4x: blocks
    // of 4 lines), so every other pixel of the target stays as it is. A line
    // whose key differs only in the 3D layer's Serial, when the 3D renderer
    // knows the tiles its partly drawn frames wrote since, is drawn in those
    // tiles only. The lines of display paths that are not tracked (VRAM and
    // FIFO display, capture sources, the full resolution compositor) are
    // drawn every time.
    bool FusedKeep = true;
    struct FusedLineKey
    {
        s32 Path, Engine;
        FusedPush PC;
        u64 Resolve;        // the engine's resolve rows of the line
        u64 Overlay;        // the overlay over the line (top screen)
        u64 Serial3D;       // path 6: the 3D layer
        u64 Mosaic;         // path 6: the mosaic table
        VkImage Img3D;
    };
    struct FusedTarget
    {
        VkImage Img = VK_NULL_HANDLE;
        u64 Serial = 0;             // the target's Serial after the last pass recorded here
        u64 Used = 0;
        int Row[2] {};
        bool Rotate[2] {};
        int Scale = 0;
        u32 Width = 0, Height = 0;
        bool Valid[2][192] {};
        FusedLineKey Keys[2][192];
    };
    static constexpr int kFusedTargets = 4;
    std::unique_ptr<FusedTarget[]> FusedTargets;
    std::unique_ptr<FusedLineKey[]> FusedKeyScratch;    // the keys of the lines being composed
    u64 FusedTargetUse = 0;
    // the target's first composition of this frame is still to come, how it
    // was handed over, and its layout tracking as SetDirectTarget() found it
    bool DirectFresh = false;
    bool DirectForeign = false;
    bool DirectTracked = false;
    u64 DirectDrawn[2][3] {};       // see DirectDrawnLines() (a tracked target's)
    struct
    {
        VkImageLayout Layout;
        VkPipelineStageFlags2 Stages, VisibleStages, WriteStages;
        VkAccessFlags2 Access, VisibleAccess, WriteAccess;
        bool Written;
    } DirectSaved {};
    FusedTarget* FusedKeepTarget();
    void ForgetFusedTargets();
    // the overlay as last set: a value per line of the top screen that
    // changes when the overlay over the line does
    u64 OverlayLineVer[192] {};
    u64 OverlaySeq = 0;
    // MELONDS_VK_KEEPSTATS=1
    bool KeepStats = false;
    struct
    {
        u64 Frames = 0, Same = 0, Rect = 0, Full = 0, Passes = 0, Tiles = 0;
        // lines composed by paths 10 and 11 (a capture source shown as it is)
        u64 PlainLines = 0, StraightLines = 0;
    } FusedCount;
    void LogKeepStats();

    // Lines whose master brightness is all the way down or up show black or
    // white whatever the engine draws: the fused pass writes the constant,
    // and the engine's 2D section is not drawn when nothing else reads it
    // (MELONDS_VK_BLANK=0: off)
    bool FusedBlank = true;
    bool FusedEngineBlank(u32 engine) const;
    bool FusedNeedsOutput2D(u32 engine, int ystart) const;
    // a line of this frame shows engine A's 2D output (display mode 1, screens on)
    bool FusedShowsEngineA() const;
    bool FusedCaptureWrites(bool cap128, u32 layer);
    // Per 256 wide hi-res capture layer and DS row of it: the row was written
    // by a display capture of engine A's picture alone (DISPCAPCNT source A =
    // graphics, destination mode 0), which gives every texel it writes the
    // alpha bit (CaptureFS FetchA()). A capture of any other kind clears the
    // rows it writes; the layers' clears and Reset() clear everything. What
    // the fused output's path 11 stands on (VKRenderer2D::StraightSourceLine())
    u64 CapRowOpaque[4][4] {};
    void NoteCaptureRows(u32 layer, int row0, int rows, bool opaque);
    bool CaptureRowOpaque(u32 layer, int row) const
    {
        return (CapRowOpaque[layer & 3][(row >> 6) & 3] >> (row & 63)) & 1;
    }
    // composes the lines [l0, l1); `last`: the frame's composition is complete
    void ComposeFused(int l0, int l1, bool last);

    // ---- the 2D work on a thread of its own (see the top of the class) ----
    // MELONDS_VK_2DTHREAD=0: every call on the emulation thread as it comes
    // (the copy is used all the same)
    bool Draw2DOn = false;
    // this frame's lines 1 to 191 (and line 0 after its 3D part) go to the
    // thread, decided at line 0
    bool Draw2DFrame = false;
    std::thread Draw2DThread;
    // the records, in a ring: RingPut is where the emulation thread writes the
    // next one; RingPub the end of what it handed over, RingDone the end of
    // what the thread has drawn (byte counts that wrap; ring index = count %
    // kRingSize)
    static constexpr u32 kRingSize = 4u << 20;
    std::unique_ptr<u8[]> Ring;
    u32 RingPut = 0;
    alignas(64) std::atomic<u32> RingPub {0};
    alignas(64) std::atomic<u32> RingDone {0};
    // the thread sleeps (a record handed over only wakes it at the lines
    // Draw2DWakeLine() names), the emulation thread waits for RingDone
    alignas(64) std::atomic<u32> Draw2DAsleep {0};
    std::atomic<u32> EmuWaiting {0};
    // who draws the records now: 0 nobody, 1 the thread, 2 the emulation
    // thread (a wait that found the thread off them, MELONDS_VK_2DHELP)
    std::atomic<u32> Draw2DOwner {0};
    // MELONDS_VK_2DHELP=<line>: no wake from that line on, and a wait that
    // finds the thread off the records draws the ones left itself, in order,
    // instead of waking it and sleeping until it is done (0: never). Waking a
    // sleeping thread for the last lines of a frame or for the 3D swap's
    // catch up cost the emulation thread more than drawing them: the Golden
    // Sun intro lost vblanks it does not lose this way
    int Draw2DHelp = 176;
    bool Draw2DFrameLog = false;
    u64 FrameLogWaitUs = 0, FrameLogFrameUs = 0, FrameLogCapUs = 0, FrameLog3DUs = 0, FrameLogHelpUs = 0;
    void RunRecord(const u8* rec);
    std::atomic<bool> Draw2DQuit {false};
    // (lines a record wakes the thread at besides the chunk boundaries,
    // MELONDS_VK_2DWAKE)
    int Draw2DWakeEvery = 16;
    // ... and every line from this one (MELONDS_VK_2DWAKETAIL, 0: none)
    int Draw2DWakeTail = 0;
    // (testing: microseconds the thread looks for more before it sleeps,
    // MELONDS_VK_2DSPIN)
    int Draw2DSpinUs = 0;
    bool Draw2DWakeLine(u32 line) const;
    void Draw2DMain();
    // (always: whether it sleeps or not, for the end)
    void WakeDraw2D(bool always = false);
    // a record handed over after the line's scanline record wakes the thread
    bool Draw2DWakeNext = false;
    // waits until the thread has drawn everything handed over (why: the
    // count it goes to, Why2D_*)
    enum { Why2D_Frame = 0, Why2D_Capture, Why2D_3D, Why2D_Other, Why2D_Ring, Why2D_Count };
    void WaitDraw2D(int why);
    // the record of `need` bytes at most goes here (the ring has room)
    u8* RingSpace(u32 need);
    void RingHandOver(u32 used);
    // What the copy holds as the emulation thread last handed it over: the
    // VRAM mapping as of that many mapping writes (~0: none yet) and the banks
    // whose writes it does not take while they are mapped so (texture,
    // texture palette, ARM7 memory: their marks wait in GPU::VRAMWritten)
    u32 CopyMapWrites = ~0u;
    u16 CopyUntracked = 0;
    // the next state taken copies everything and resets the copy's VRAM cache
    // (the console's was reset, or this is the first)
    bool CopyWhole = true;
    // a record of the console's display state: its size at most, then written
    // at dst (8 byte aligned) and applied to the copy
    u32 StateBound();
    u32 TakeState(u8* dst, u32 line, u8 kind);
    void ApplyState(const u8* src);
    std::vector<u8> SyncBuf;
    // The calls that are not handed over: wait for the thread to finish what
    // it has, give the console the window bits the copy's lines moved on, and
    // bring the copy up to date
    void Catch(bool whole = false, int why = Why2D_Other);
    // what DrawScanline() does, in its two parts: the 3D side of the line
    // (and of line 0 the frame's start), and the 2D side
    void DrawScanline3DPart(u32 line);
    void DrawScanline2DPart(u32 line);
    void DrawSpritesNow(u32 line);
    // what a record holds: the 2D side of a line (lines 1 to 191: the whole
    // DrawScanline()), the 2D side of line 0, the sprites of a line (no state:
    // nothing ran since the line's record), the state alone (Catch()); a pad
    // fills the ring's end
    enum { Rec2D_Pad = 0, Rec2D_Line, Rec2D_Line2D, Rec2D_Sprites, Rec2D_State };
    // the bytes of a 2D engine's registers in a record (GPU2D::Enabled to EVY)
    u32 UnitRegBytes = 0;
    // MELONDS_VK_2DSTATS=1: the thread's records, wakes and the emulation
    // thread's waits, every 600 frames
    bool Draw2DStats = false;
    struct
    {
        u64 Records = 0, Bytes = 0, Wakes = 0, Frames = 0, Deferred = 0;
        // (lines 1 to 191 whose record brought written registers, palettes or
        // VRAM blocks: the work of the frame that changes in the middle of it)
        u64 RegLines = 0, PalLines = 0, VRAMLines = 0, VRAMBlocks = 0;
        u64 Waits[Why2D_Count] {}, WaitUs[Why2D_Count] {}, WaitMaxUs = 0;
        u64 Helped[Why2D_Count] {}, HelpUs[Why2D_Count] {};
    } Draw2DCount;
    std::atomic<u64> Draw2DBusyUs {0};
    // (MELONDS_VK_2DSTATS: the registers games write of each engine as the
    // record before had them)
    struct WrittenRegs
    {
        u32 DispCnt;
        u16 BGCnt[4], BGXPos[4], BGYPos[4];
        s32 BGXRef[2], BGYRef[2];
        s16 BGRot[8];
        u8 Win[8], WinCnt[4];
        u16 BlendCnt, BlendAlpha, MasterBrightness;
        u8 EVY;
    };
    WrittenRegs StatRegs[2] {};
    void CountWrites(u32 line, u8 parts, u32 blocks);
    void LogDraw2DStats();
    // lines composed at the chunk boundaries of this frame, before VBlank
    int FusedTo = 0;
    // a display capture ran after lines were composed early: VBlank composes
    // the whole frame again (what those lines show may have changed)
    bool FusedRecompose = false;

    void SetScaleFactor(int scale);
    void DestroyScaledImages();
    void ClearImageLayers(Vulkan::Image& img, float r, float g, float b, float a);

    void RenderScreen(int ystart, int yend);
    // last: the frame's last call (VBlank): the readback copy of the layer is
    // recorded and submitted between the 1x and the hi-res pass
    // which draws of a capture call to record: both (the 1x layer, its
    // readback when `last`, then the hi-res layer), only the 1x part or only
    // the hi-res part (see VBlank(): the early readback)
    enum CapturePart { CapPart_Both, CapPart_Low, CapPart_High };
    void DoCapture(int ystart, int yend, bool last, CapturePart part = CapPart_Both);
};

}

#endif // GPU_VULKAN_H
