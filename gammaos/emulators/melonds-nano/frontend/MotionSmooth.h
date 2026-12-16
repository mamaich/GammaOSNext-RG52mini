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

// Motion smoothing: an in-between picture for the refresh between two DS frames
// on panels that refresh a whole number of times per DS frame (the regular Retroid
// Pocket Duo's 120 Hz), where each DS frame is otherwise shown twice.
//
// Off (the default) none of this exists: nothing is created, recorded or waited for.
// On, every frame the source the copy pass reads (the renderer's output or the
// effect's canvas) goes through the passes of shaders/Smooth*CS.glsl, all on the
// GPU, in the frame's own submission:
//   - both frames (the one kept from before, A, and this one, B) are looked at in the
//     DS's own pixels, where the game's motion is whole pixels or close to it;
//   - a vector per 8x8 block (a full search of 6 pixels each way and the vectors kept
//     up from the frame before), tidied, then a vector per pixel among the ones of the
//     blocks around it and no motion, chosen by how well A and B agree along it;
//   - pixels no vector explains (something appears, changes colour, moves another way)
//     show the plain frame; a screen with too many of them, or a vector field that
//     breaks up a surface, shows the plain frame whole;
//   - a game that draws a new picture every second frame is found by its frames
//     taking turns (new, repeated) and smoothed across its own pictures instead.
// The decision is made on the GPU too, so the CPU never waits for any of it. The
// result is two images laid out like the source: what the first and the second
// refresh of the frame show (the frontend's copy pass draws each into a scanout
// image; DrmScanout shows the first at the frame's vblank and the second one
// panel refresh later).
//
// The cost: the frame's full picture shows one panel refresh later than without
// it (8.3 ms at 120 Hz), two at a new picture every second frame (25 ms), and the
// GPU work of the passes and of the second copy. The player turns it on knowing that
// (the in-game menu says so); it is only offered where the panels allow it.

#ifndef MELONDS_NANO_MOTIONSMOOTH_H
#define MELONDS_NANO_MOTIONSMOOTH_H

#include <stdint.h>

#include <map>
#include <vector>

#include "VulkanSupport.h"
#include "GPU3D_ScenePairs.h"

namespace MelonNano
{

class MotionSmooth
{
public:
    // where one DS screen is in the source: its top left, layer and scale (the
    // screen is 256 x 192 times the scale there)
    struct Region
    {
        int X = 0, Y = 0, Layer = 0, Scale = 1;
    };

    bool Init(melonDS::Vulkan::Context& ctx, melonDS::Vulkan::Scheduler& sched);
    void Shutdown(melonDS::Vulkan::Scheduler& sched);
    bool Ready() const { return Pipes[0] != VK_NULL_HANDLE; }

    // Records the passes for this frame's source (sampled; its two screens at
    // `screens`) into the scheduler's command stream. The history and the in-between
    // images are outW x outH, `outLayers` layers, the screens at `outScreens` in them (a
    // scale up to the source's: no finer than the panels show). `second`: the frontend
    // draws the frame's second refresh from Second() (a game at half the rate, see
    // HalfRateNear()); otherwise from the source as without the smoothing, and Second()
    // is not written. False when nothing was recorded (the source is unusable): the
    // frame is shown without smoothing. Another layout than the last one starts over
    // (the frame is then shown whole twice, nothing to go from yet)
    bool Record(melonDS::Vulkan::Scheduler& sched, melonDS::Vulkan::Image& src, const Region screens[2], uint32_t outW,
                uint32_t outH, uint32_t outLayers, const Region outScreens[2], bool second, int frame);
    // The GPU's plan runs a game at half the rate, or is about to (its frames have taken
    // turns, new and repeated, for most of the frames it waits for): the frontend draws
    // the second refresh from Second(). Read without waiting, a frame or two behind,
    // which the plan allows for (it enters the half rate only while Second() is drawn)
    bool HalfRateNear() const;
    // screen k at the half rate or near it, as HalfRateNear()
    bool HalfRateNearOn(int k) const;
    // The 2D layers' scroll on each line of the frame about to be recorded (the
    // renderer's journal, VKRenderer::ScrollJournal(), one per screen, 192 lines): the
    // change of a text layer's offsets from the frame before is how far its content
    // moved on that line, exactly; each line's changes are tried for its pixels (a
    // layer that scrolls line by line, a wave, a parallax, moves right). Before Record()
    struct LineScroll
    {
        uint16_t X[4], Y[4];
        uint8_t Text;
    };
    void SetLineScroll(const LineScroll* top, const LineScroll* bottom);
    // The sprites the frame showed (the renderer's journal, VKRenderer::OamJournal(): both
    // engines' sprite memory, the screen each engine was on, whether its sprites were on):
    // a sprite that is at another place than at the frame before (or the one before that)
    // offers that move to the pixels it covers, before and after. Before Record()
    void SetSprites(const uint8_t* oam, const int screenOf[2], const bool shown[2]);
    // The 3D scene the frame shows (its opaque polygons, each with its vertices in DS
    // pixels, fractions kept, depth 0..1 and texture coordinates) and the screen it is on
    // (-1: none). A polygon that is in the frame before (or the one before that) at the
    // same place in the list with the same look offers the move of its texture to the
    // pixels it covers: where each vertex's texel was then (by the earlier polygon's
    // texture to screen mapping, fitted over its vertices), so a surface that moves, a
    // texture that scrolls over it, and a polygon the screen's edge cuts differently each
    // frame all move right. Before Record()
    using ScenePoly = melonDS::ScenePairPoly;
    void SetScene(const ScenePoly* polys, int n, int screen);
    // which polygon of the earlier list each of this one's is (-1: none): the same look and vertex count
    // near the same place in the list and on the screen
    static void ScenePairs(const std::vector<ScenePoly>& now, const std::vector<ScenePoly>& then, std::vector<int>& out);
    // The exact mode (sys.gammaos.melonds_nano.smooth_mode / MELONDS_NANO_SMOOTH_MODE "exact"):
    // motion taken from what the emulated hardware draws where it is known exactly. Off:
    // the behaviour as committed
    // (paired polygons whose texture: stays, slides and was followed, slides but could not be; REGLOG)
    long SlideCount[3] = {0, 0, 0};
    void SetExact(bool on) { Exact = on; }
    bool ExactMode() const { return Exact; }
    // the exact mode's painter held back (main.cpp's cost governor): the rest of the exact
    // mode (the sprites paired, the 3D scene's moves) stays on
    void SetPainterHeld(bool held) { PainterHeld = held; }
    // the exact mode's last look checks only what no exact 2D move explains, sprites too, or (light,
    // main.cpp when frames run tight) leaves sprites' own moves out as well
    void SetSafeLight(bool light) { SafeLight = light; }
    // the exact mode: screen k shows a picture from VRAM or the capture, not its engine's layers (engine
    // A's display modes 2 and 3): its layers' scroll is no move of what is on show; before Record()
    void SetScreenFromVram(int k, bool vram) { if (k >= 0 && k < 2) ScreenFromVram[k] = vram; }
    // the frame's 3D layer (VKRenderer::Layer3DImage()) where engine A shows it, for the
    // painter to place between the frames; before Record()
    void SetLayer3D(melonDS::Vulkan::Image* img) { Layer3D = img; }
    // the exact mode: screen `screen`'s 3D scene drawn `quarter` quarters of the way between its frames
    // (VKRenderer::SmoothDrawBetween()) into slot 0 to 2, and the 3D colour buffer of that screen's frame
    // on show (the real frame's own scene: where the screen's pixel is it, the screen shows the 3D);
    // before Record(), for that frame only
    // the exact mode: whether screen `screen`'s 3D scene is the one of the frame before (2) in a game whose scenes
    // take turns, new and the same again; 0: not known. Before Record(), kept until set again
    void SetSceneAgain(int screen, int state)
    {
        if (screen >= 0 && screen < 2)
            SceneAgain[screen] = state & 3;
    }
    int SceneAgain[2] = {0, 0};
    void SetRedraw(int slot, melonDS::Vulkan::Image* img, int screen, int quarter)
    {
        if (slot >= 0 && slot < 3)
        {
            RedrawIn[slot] = img;
            RedrawTag[slot] = img ? (1 | ((screen & 1) << 1) | ((quarter & 3) << 2)) : 0;
        }
    }
    // (lag: the screen shows its scene through the display capture, a frame late: compared with the 3D of the
    // frame before)
    void SetRedrawFrame(int screen, melonDS::Vulkan::Image* img, bool lag = false)
    {
        if (screen >= 0 && screen < 2)
        {
            RedrawBIn[screen] = img;
            RedrawBLag[screen] = lag;
        }
    }
    bool PainterHeldNow() const { return PainterHeld; }
    // The exact mode's painter (shaders/SmoothPaintCS.glsl): what the 2D engines drew the
    // frame from, each screen's picture painted again between the frame the history holds
    // and this one, from the 2D registers of both and the sprites' entries of both; used for
    // a screen only when the same painter, at the frame's own moment, gives exactly the
    // picture the renderer showed. Before Record(); nullptr: none this frame
    struct PaintFrame
    {
        const uint32_t* Lines = nullptr;    // [screen][192][24], VKRenderer::PaintLines()
        const uint8_t* Palette = nullptr;   // the 2 KB of palettes (engine A's BG, OBJ, then B's)
        int EngineOf[2] {0, 1};             // the engine each screen shows
        // per engine: BG VRAM (A 512 KB, B 128 KB), OBJ VRAM (A 256 KB, B 128 KB), the
        // extended palettes (32 KB BG, 8 KB OBJ)
        const uint8_t* BGVram[2] {}, *OBJVram[2] {}, *BGExt[2] {}, *OBJExt[2] {};
    };
    void SetPaint(const PaintFrame* f);
    // the history is dropped: the next frame starts over (a state load, a pause, a
    // scale or layout change)
    void Restart() { RestartPending = true; }
    // the sources' images were made again (a scale or layout change): the sets that name
    // them go (waits for the GPU), and the history with them
    void ForgetSources(melonDS::Vulkan::Scheduler& sched);

    // the images the copy passes draw from after Record(): the first refresh's and
    // the second's, laid out like the source
    melonDS::Vulkan::Image& First() { return Mid[0]; }
    melonDS::Vulkan::Image& Second() { return Mid[1]; }

    struct Stats
    {
        uint32_t Frames = 0, Smoothed = 0, Whole = 0, HalfRate = 0, Switches = 0;
        // the last frame's changed, missed and seam pixels, top then bottom; then each
        // screen's pixels differing from the frame before; then mode * 100 + frames in turn
        uint32_t Last[10] {};
        // the exact mode's painter per screen: frames it drew the in-between pictures of,
        // the last frame's pixels its check found different
        uint32_t Painted[2] {}, PaintMissLast[2] {};
        // (tests: the small block the history's frame left per screen, first word + 1; this
        // frame's)
        uint32_t PaintHist[2] {}, PaintNowBlock = 0;
    };
    // what the GPU decided so far (read without waiting: a few frames behind)
    Stats Read() const;

private:
    bool MakeImages(melonDS::Vulkan::Scheduler& sched, uint32_t w, uint32_t h, uint32_t layers);
    void DropImages(melonDS::Vulkan::Scheduler& sched);
    VkDescriptorSet SetFor(VkImageView srcView);

    melonDS::Vulkan::Context* Ctx = nullptr;
    enum { PNat, PRange, PMatch, PVote, PTidy, PPick, PEdge, PDecide, PWarp, PKeep, PPaint, PSplat, PSafe, PRedraw, kPasses };
    VkShaderModule Modules[kPasses] {};
    VkPipeline Pipes[kPasses] {};
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkSampler Sampler = VK_NULL_HANDLE, Nearest = VK_NULL_HANDLE;
    std::map<VkImageView, VkDescriptorSet> Sets;

    // the source-sized images: the history (A) and the two in-between pictures
    melonDS::Vulkan::Image Hist, Mid[2];
    // the DS-sized ones: native pixels and their ranges (this frame, the history's),
    // block vectors (searched, tidied, the history's), the pixels' picks (raw, final)
    melonDS::Vulkan::Image NatCur, NatHist, RangeCur, RangeHist;
    melonDS::Vulkan::Image FieldRaw, Field, FieldHist, PickRaw, Pick;
    melonDS::Vulkan::Image Splat;
    // the painter's copy of the frame's 3D layer (up to 8x), the scale it holds (0: none)
    melonDS::Vulkan::Image Copy3D;
    // (the exact mode's scenes drawn between the frames, SmoothRedrawCS: layers 0 to 2 the scenes,
    // 3 and 4 each screen's real frame's 3D colour buffer; the DS pixels they took)
    melonDS::Vulkan::Image RedrawPics, RedrawMask;
    melonDS::Vulkan::Image* RedrawIn[3] = {};
    int RedrawTag[3] = {};
    melonDS::Vulkan::Image* RedrawBIn[2] = {};
    bool RedrawBValid[2] = {};
    bool RedrawBLag[2] = {};
    int RedrawBSlot[2] = {}, RedrawBUse[2] = {};
    bool RedrawBHad[2][2] = {};
    bool RedrawHalfNow[2] = {};
    int LastRedrawTags = 0;     // (tests' log)
    melonDS::u32 RedrawStamp = 0;
    melonDS::Vulkan::Image* Layer3D = nullptr;
    int Copy3DScale = 0;       // the exact mode's splat of the 3D scene's screen (SmoothSplatCS)
    melonDS::Vulkan::Image NatPrev;     // the native pixels of the frame just before (the repeat test)
    melonDS::Vulkan::Buffer State;
    // each line's scroll vectors for the GPU (a ring of kRing frames, SmoothCommon.glsl
    // RowVec), the lines of the last two frames they are made from
    static constexpr int kRing = 4, kRowVecs = 8;
    melonDS::Vulkan::Buffer Rows;
    int RowRing = 0;
    LineScroll LinesNow[2][192] {}, LinesBefore[2][192] {}, LinesBefore2[2][192] {};
    bool LinesGiven = false;
    int LinesKept = 0;
    // the sprites' moves for the GPU (a ring of kRing frames: per screen and pixel two
    // vectors, SmoothCommon.glsl SpriteVec), the sprite memory of the last frames
    melonDS::Vulkan::Buffer Sprites;
    uint8_t OamNow[2048] {}, OamBefore[2048] {}, OamBefore2[2048] {};
    int OamScreenNow[2] {}, OamScreenBefore[2] {}, OamScreenBefore2[2] {};
    bool OamShownNow[2] {}, OamShownBefore[2] {}, OamShownBefore2[2] {};
    bool OamGiven = false;
    int OamKept = 0;
    // which entry of the frame one back (age 0) and two back (age 1) each engine's sprite of
    // this frame is, -1 for none (MatchSprites): a game may hand its objects different entries
    // every frame, so the same entry number is not the same object
    int8_t OamMatch[2][2][128] {};
    void MatchSprites();
    void FillSprites(uint32_t* map, bool restart);
    // the 3D scene's moves: the lists of the last frames, the raster of them
    std::vector<ScenePoly> SceneNow, SceneBefore, SceneBefore2;
    int SceneScreen = -1, SceneScreenBefore = -1, SceneScreenBefore2 = -1;
    bool SceneGiven = false;
    bool Exact = false;
    bool PainterHeld = false;
    bool SafeLight = false;
    bool ScreenFromVram[2] {};
    bool SpriteMatchMoves = false;
    int SceneKept = 0;
    // the painter's data (SmoothPaintCS.glsl SmoothPaintData): kPaintSmall small blocks (the
    // history's frame is up to two frames back, and frames in flight), kRing large ones
    static constexpr int kPaintSmall = 8;
    static constexpr uint32_t kPaintLineWords = 24, kPaintSmallWords = 2 * 192 * 24 + 2 * 256 + 2 * 192 * 4 + 2 * 128 + 2 * 128 + 2;
    static constexpr uint32_t kPaintLargeWords = 2 * (256 + 8192 + 2048 + 131072 + 65536);
    melonDS::Vulkan::Buffer Paint;
    VkBufferView PaintView = VK_NULL_HANDLE;
    bool PaintTexel = false;        // (read as a texel buffer: SmoothPaintCS; else SmoothPaintSbCS)
    PaintFrame PaintNow;
    bool PaintGiven = false, PaintBefore = false;
    int PaintSlot = 0;
    // each screen's layer offsets (the lines' LOff words) of the last two frames painted: a
    // screen on which neither they nor any sprite moved is left to the estimating passes
    // (nothing for the painter to place between the frames, and painting it costs as much
    // as a screen full of moves)
    uint32_t PaintOff[2][2][192][8] {};
    int PaintOffKept = 0;
    void FillPaint(uint32_t* small, uint32_t* large);
    // what each engine's sprites looked like in the last two frames painted (their graphics,
    // palettes, the mapping in DISPCNT): a sprite moves between the frames only where its
    // graphics are the same in both (a game that streams a character's poses into the same
    // tiles every frame keeps the tile numbers and changes what they show)
    struct SpriteLook
    {
        std::vector<uint8_t> Obj[2], ObjExt[2];
        uint8_t Pal[2048] {};
        uint32_t DispCnt[2] {};
        bool Valid = false;
    };
    SpriteLook Looks[2];
    // per sprite of B whether it looks the same as in the frame one back (bit 0) and two back (bit 1)
    void SpriteLooks(uint32_t* flags, int k);
    static constexpr int kSceneVerts = 2048 * 8 * 3;
    melonDS::Vulkan::Buffer SceneVerts;
    melonDS::Vulkan::Image SceneImg, SceneDepth;
    VkShaderModule SceneVS = VK_NULL_HANDLE, SceneFS = VK_NULL_HANDLE;
    VkPipelineLayout SceneLayout = VK_NULL_HANDLE;
    VkPipeline ScenePipe = VK_NULL_HANDLE;
    // the vertices of this frame's part of the ring; how many
    int FillScene(float* out, bool restart, int& screen);
    uint32_t OutW = 0, OutH = 0, OutLayers = 0;
    Region Last[2] {}, LastOut[2] {};
    bool RestartPending = false;
    bool Fresh = true;          // the small images still need their first layout change
    int Tau = 10;
};

}

#endif // MELONDS_NANO_MOTIONSMOOTH_H
