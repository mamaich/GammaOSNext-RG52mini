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

// Vulkan port of GLRenderer3D (GPU3D_OpenGL.*). The polygon setup, vertex and
// index generation and the order of every draw and state change are the GL
// renderer's. GL's mutable state (blending, colour masks, depth and stencil
// functions) is mirrored in a small struct; every draw turns the mirror into
// a precreated pipeline variant plus dynamic state.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <atomic>

#include "GPU3D_ScenePairs.h"
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "GPU3D.h"
#include "VulkanSupport.h"
#include "GPU3D_TexcacheVulkan.h"
#include "NonStupidBitfield.h"

namespace melonDS
{
class VKRenderer;

class VKRenderer3D : public Renderer3D
{
public:
    // scenes RenderFrame() recorded GPU work for (an unchanged scene that is
    // reused counts not); the frontend's pacer reads it through VKRenderer
    u32 ScenesRecorded = 0;
    // those of them drawn whole (not only the tiles that differ)
    u32 ScenesWhole = 0;
    VKRenderer3D(melonDS::GPU3D& gpu3D, VKRenderer& parent);
    ~VKRenderer3D() override;

    // ---- the motion smoothing's scenes drawn between the frames (the frontend's VkPresent) ----
    // Automatic: each scene recorded is drawn, on the thread that records it, `quarters` (bit q: q
    // quarters) of the way from the scene its screen showed before (DrawBetweenAuto())
    void SetBetweenAuto(bool on, int quarters);
    // the scenes on the scene thread whatever the frames cost (the motion smoothing's exact mode: its
    // present leaves the emulation thread less of the frame; a 1360 polygon scene built there, Pokemon's
    // title, cost a frame in two seconds); off: the mode as it was
    void SetSceneThreadAlways(bool on);
    // that picture of screen k's latest scene (nullptr: none), and the screen and number of the scene
    // recorded last
    Vulkan::Image* BetweenPicture(int k, int q, int& lastScreen, u64& lastSeq);
    // how many scenes in a row were the scene on show again (0: the latest was a new one)
    int BetweenStillRun() const { return BetweenStill.load(std::memory_order_relaxed); }
    std::atomic<int> BetweenStill {0};
    // the same of screen k's scene before its latest (a screen that shows its scene through the display
    // capture shows it a frame late: the pictures between that scene and the one before it)
    Vulkan::Image* BetweenPictureBefore(int k, int q);
    bool Init() override;
    void Reset() override;

    void SetRenderSettings(int scale, bool betterpolygons);
    // see VKRenderer::WarmRecord()
    void WarmRecord(std::string& out);
    // the W-buffer depth image, created when missing (ahead: with the Log
    // of the record); false when it could not be created
    bool EnsureWDepth(bool ahead);
    // creates the render pipeline variant `key` ahead of its first polygon;
    // true when it was new
    bool WarmPipeline(u32 key);
    void SetBetterPolygons(bool betterpolygons);
    void SetScaleFactor(int scale);
    void WarmUpPasses();
    [[nodiscard]] bool GetBetterPolygons() const noexcept { return BetterPolygons; }
    [[nodiscard]] int GetScaleFactor() const noexcept { return ScaleFactor; }

    void RenderFrame() override;
    u32* GetLine(int line) override;

    // at line 0 and at line 262 of every frame (see the .cpp)
    void FrameStarted();
    void FrameEnded();
    // from the geometry engine's swap command, and at VBlank once the
    // frame's polygons are latched (see the .cpp)
    void PolygonsFinal(Polygon* bank, u32 num, u32 dispcnt);
    // PolygonsFinal() may start anything (it does nothing otherwise)
    bool TakesPolygonsFinal() const { return SceneAsync && SceneSpec && SceneEarly; }
    void SpeculateScene();
    // ---- scenes nobody sees (VKRenderer::SetFrameShown()) ----
    // Line 215 instead of RenderFrame(): the scene is not drawn. What a draw
    // there takes from outside the latched polygons and registers is taken
    // now as RenderFrame() takes it (the texture cache brought up to date,
    // the captures in texture memory), so DrawSkippedScene() at the next
    // frame's line 0 draws exactly the scene line 215 would have drawn: the
    // latched state stays until the next VBlank, the texture cache is not
    // looked at again before the next line 215. The scene after a skipped
    // one is drawn whatever the core says about it being the one before
    // (RenderFrameIdentical): the colour buffer does not hold that one
    void SkipScene();
    // line 0 of every frame: the scene passed over, if there is one, drawn
    // now when the frame captures or shows it, else forgotten (frame: the
    // caller's count of frames, kept for a capture's draw, LateCaptureFrame())
    void SkippedSceneAtLineZero(bool capture, bool shown, u64 frame);
    u64 LateScenes() const { return LateCount; }
    u64 LateCaptureFrame() const { return LateCaptureAt; }
    // Fast forward (user 11-13): its scenes are drawn at 2x (at the
    // renderer's scale where that is 2x or 1x), straight from the full scale
    // (the one step rule is for the rules' own steps, not for a mode the
    // player turns on); a frame that captures still gets the scale its bytes
    // need (RequireFullScale(); the exact read serves the others), and the
    // scenes after it stay there while the capture hold lasts. The rules
    // (DynAfterScene(), the frame counts) take nothing from these frames.
    // Off: back to the full scale at once, the rules' records clean as
    // behind a state load, and the next frame's scene drawn at the full scale
    void SetFastForwardScale(bool on);
    // The polygons of a scene above 1x joined where a corner of one lies on
    // an edge of another (FindSeamJoins()); taken up by the next scene built
    void SetSeamJoins(bool on) { SeamJoin.store(on, std::memory_order_relaxed); }
    // waits for the scene thread to give the scheduler back (it has it
    // while it records a scene, see RenderFrame()). Every renderer entry
    // that uses the scheduler or the 3D renderer's images calls it first
    // The tiles of the colour buffer (4x4 DS pixels, a bit per tile in a word
    // per row) outside of which it holds, at this point of the recording,
    // what it held when image `img` had Serial `from`: the areas of the partly
    // drawn frames in between. false: not known (another image, or a write
    // that was not a partly drawn frame). Called after JoinSched()
    bool OutputTilesSince(VkImage img, VkImage fromimg, u64 from, u64 rows[48]) const;

    void JoinSched()
    {
        if (SceneLent.load(std::memory_order_acquire)) [[unlikely]]
            JoinSceneSlow();
    }
    // waits for whatever the scene thread is doing, and forgets a scene it
    // prepared: before anything a scene reads is changed from outside
    void DropSpeculation();
    bool SceneRunning() const { return SceneLent.load(std::memory_order_acquire); }
    // a scene went to the scene thread at this frame's line 215 (cleared by
    // SpeculateScene() at VBlank), and about what it costs there: what the
    // scene two frames back did (games that draw 3D on both screens
    // alternate two scenes)
    bool SceneHandedOver = false;
    u64 SceneCostEstimateUs() const { return SceneCostUs[SceneParity].load(std::memory_order_relaxed); }
    // the scheduler tick that was current when the running scene was handed
    // over: every tick below it was submitted before
    u64 SceneStartTick() const { return SceneStart; }

    // the colour buffer (RGBA8, ScreenW x ScreenH), also Parent.OutputTex3D
    Vulkan::Image& GetColorBuffer() { return ColorBufferTex; }
    // the images of the renderer's scale could all be made
    bool ScaledImagesMade() const { return ColorBufferTex && DepthBufferTex && AttrBufferTex; }

    // ---- dynamic resolution, see the private part ----
    // the scale of the scene on show (the colour buffer's); the renderer's
    // scale unless the dynamic resolution drew it smaller
    int ShownScale() const { return DynRes ? ImageScale : ScaleFactor; }
    bool DynResOn() const { return DynRes; }
    // the next scale down the dynamic resolution's chain (see DynLevel):
    // about three quarters, never under 2x
    static int DynChainNext(int scale) { return std::max(2, (3 * scale + 1) / 4); }
    // the scales of the dynamic resolution's chain (see DynLevel): the
    // renderer's own first, 2x last from 3x on; none while it is off
    int DynLevelCount() const { return DynRes ? DynLevels : 0; }
    int DynLevelScale(int i) const { return DynRes && i >= 0 && i < DynLevels ? DynLevel[i] : 0; }
    // Every scene drawn at `scale`, a step of the chain under the renderer's
    // scale (the frontend composes the screens finer than the player's 3D
    // resolution, see VKRenderer::SetSceneScale()); 0: the dynamic resolution
    // as always. Taken at the next SetRenderSettings(), which then sets the
    // scale up again even when it stays the same. HeldSceneScale(): the scale
    // the scenes are held at, 0 when none (not a step of the chain, the
    // dynamic resolution off, or its images could not be made)
    void SetHeldScale(int scale)
    {
        if (scale != HeldScale)
            HeldChanged = true;
        HeldScale = scale;
    }
    int HeldSceneScale() const
    {
        if (!DynRes || HeldLevel <= 0 || HeldLevel >= DynLevels)
            return 0;
        return (HeldLevel == 1 ? DynLowMade : DynDeepMade[HeldLevel]) ? DynLevel[HeldLevel] : 0;
    }
    // a frame's output was handed to the GPU (VKRenderer, at VBlank): the
    // time the scene ahead of it is measured against, see DynReadSamples()
    void DynOutputSubmitted(u64 tick);
    // line 0 of a frame with a display capture: the capture reads the 3D
    // layer, so the scene on show has to be the full scale one (drawn again
    // from the latched polygons when it is not). After JoinSched()
    // why: VKRenderer's reason. A frame held only by its streak and quiet
    // rule (Why_Rule: a capture of a lower scale frame is served exact bytes
    // by the exact read) goes one step up from the deep step, to the lower
    // scale, for this frame; every other reason is the capture's exactness
    // and takes the full scale at once, counted where that is two steps
    // (see the deep step)
    enum { Why_None, Why_Rule, Why_Form, Why_Shown, Why_Keep, Why_Off, Why_Count };
    void RequireFullScale(int why);
    // the scene on show is about to be drawn again at the full scale inside
    // the frame (VKRenderer::ShowFullScale()), for this reason
    void NoteFullScaleWhy(int why)
    {
        if (DynSetOf(DynShownScale) >= 2)
            DynJumpWhy = why;
    }
    // a frame that captures may show a scene of either scale (VKRenderer's
    // CapLiveMode): the hold of the last RequireFullScale() ends
    void CaptureAtAnyScale()
    {
        DynCaptureHold = 0;
        DynCapSeenFrame = ReuseCount.Frames;
    }

    // ---- scenes kept for a second draw at the full scale ----
    // A display capture of a frame shown at the lower scale holds other
    // bytes than one of the full scale picture. VKRenderer keeps such a
    // capture as it is while nothing reads it, and has the scene drawn a
    // second time at the full scale when something does (see there, "the
    // exact read"). What that second draw needs is kept here per scene:
    // the latched polygons and vertices (the core fills the same bank again
    // two frames later), the latched registers, and the texture and layer
    // ResolveTextures() found for every polygon; the texture cache holds the
    // layers freed since back from being written again (Texcache::HoldTag).
    // KeepShownScene(): at line 0 of a frame, the scene on show; the slot
    // it is kept in with a reference for the caller, or -1 when it cannot
    // be kept (a clear bitmap, a capture layer mapped as texture memory, no
    // slot free). After JoinSched()
    void WantKeptScenes(bool on) { KeepWanted = on; }
    int KeepShownScene();
    void AddKeptSceneRef(int slot) { KeptScenes[slot].Refs++; }
    void ReleaseKeptScene(int slot);
    void DropKeptScenes();
    // the number of the scene in a slot, and of the scene built last
    u64 KeptSceneNumber(int slot) const { return KeptScenes[slot].Seq; }
    u64 SceneNumber() const { return SceneSeq; }
    // Draws the kept scene whole at the full scale. show false: into images
    // of the full scale set that are not on show, GetColorBuffer() is that
    // picture until EndKeptScene(), which puts everything back as it was.
    // show true (the scene is the one on show, at the lower scale): the
    // picture goes on show and the scale stays up as after
    // RequireFullScale(). false: a texture layer of the scene was written
    // since (the picture is drawn all the same; never seen, it is counted).
    // The caller has the scheduler
    bool BeginKeptScene(int slot, bool show);
    void EndKeptScene(bool show);
    // A kept scene whose picture stood still: the times the picture it
    // showed at the lower scale (the same image, not drawn over since) was
    // shown again by the scenes before it. A capture of such a scene is made
    // at the full scale ahead of any read (VKRenderer, the exact read ahead).
    u32 KeptSceneStill(int slot) const { return KeptScenes[slot].StillRun; }
    void WantFullPictures(bool on) { KeepFullPictures = on; }
    // The full scale picture of the kept scene in a slot when a draw of
    // BeginKeptScene() made it already, for a scene that showed the same
    // picture of the lower scale (nullptr: the scene has to be drawn). Such
    // a scene draws the same at the full scale: the scenes in between were
    // found to leave that picture as it was, with the textures it samples.
    // So a still picture is drawn at the full scale once, whichever frames
    // capture it. The caller has the scheduler
    Vulkan::Image* KeptScenePicture(int slot);

private:
    VKRenderer& Parent;

    enum
    {
        Prim_Triangles = 0,
        Prim_Lines,
    };

    struct RendererPolygon
    {
        Polygon* PolyData {};

        u32 NumIndices {};
        u32 IndicesOffset {};
        u32 PrimType {};

        u32 NumEdgeIndices {};
        u32 EdgeIndicesOffset {};

        u32 RenderKey {};
        // built as rings (BuildRings()): the polygon's own vertices first,
        // this many of them (0: a fan or another shape)
        u8 RingSides {};
        // slivers at the end of its index list (BuildSeamJoins()); the
        // triangles before them are the polygon as it is without
        u8 SeamTris {};

        u32 TexID {};
        u32 TexRepeat {};

        // copies of the polygon's attributes the scene passes read, so they
        // do not reach into the polygon RAM (Y-sorted, a cache miss each)
        u32 Attr {};
        bool Translucent {};
        bool IsShadow {};
        bool IsShadowMask {};

        // fragment shader specialisation (ShaderVariant)
        u8 BlendMode {};        // polygon attr bits 4-5
        bool NoAlphaTest {};    // no opaque pixel of it can be below alpha 31
        // no pixel of it can have an alpha from 1 to 30: its translucent
        // draws discard every fragment
        bool NoTranslucentPixels {};
        // no pixel of it can reach alpha 31: its opaque draws discard every
        // fragment
        bool NoOpaquePixels {};
        // the texel alpha classes it can sample (TexcacheVulkanLoader
        // Alpha* bits, all of them when not looked at)
        u8 TexAlpha {};
        // at least 24 DS rows high (alpha trimming only looks at those)
        bool Tall {};
    };

    RendererPolygon PolygonList[2048] {};

    bool TexEnable {};
    // the loader shares its image table with the copy inside Texcache
    TexcacheVulkanLoader TexLoader;
    TexcacheVulkan Texcache;

    void UseRenderShader(bool wbuffer);
    void SetupPolygon(RendererPolygon* rp, Polygon* polygon) const;
    u32* SetupVertex(const Polygon* poly, int vid, const Vertex* vtx, u32 vtxattr, u32 texlayer, u32 alpha24, u32 texsize, u32* vptr) const;
    // the polygon being assembled lies parallel to the screen (one W for
    // every vertex): its vertices go on the DS pixel grid (see SetupVertex)
    bool VtxDSGrid = false;
    // the frame's polygons that go on the DS grid, by their place in
    // polygon RAM (GridAny: there is one), and what MarkGridPolygons() works
    // them out with
    bool GridAny = false;
    bool NoGridShare = false;
    // flat layout pieces besides the rectangles (MELONDS_VK_GRIDFLAT=0: off)
    bool GridFlat = true;
    u64 GridPolys[64] {};
    std::vector<const Polygon*> GridRects;
    std::vector<const Polygon*> GridFlats;
    std::vector<u64> GridCorners;
    std::vector<u8> GridCornerOff;
    template<typename F> void MarkGridPolygons(u32 n, F at);
    // Seam joins, above 1x (FindSeamJoins() has the reasons): the corners of
    // other polygons that lie on an edge of a polygon, between its ends, and
    // the slivers that take the polygon out to them.
    // SeamJoin: the frontend's switch (SetSeamJoins()); MELONDS_VK_SEAMJOIN=0
    // or 1 holds it off or on whatever the switch says (SeamForced, -1: not
    // given). Off: every polygon is its own vertices only
    std::atomic<bool> SeamJoin {true};
    int SeamForced = -1;
    // the frame has such a corner
    bool SeamAny = false;
    // a corner of the frame: its sub-pixel position and depth
    struct SeamCorner { u16 X, Y; u32 Z; };
    // a corner on edge Edge of a polygon (from vertex Edge to the next one),
    // at the fraction T of the way
    struct SeamPoint { u16 X, Y; float T; u8 Edge; };
    // a sliver: three vertices of the polygon, counted from its first one
    struct SeamTri { u8 A, B, C; };
    // corners in cells of 8 DS pixels, a cell's corners in a row
    // (SeamCellFirst: where each cell's row starts)
    static constexpr u32 kSeamCellShift = 7, kSeamCellsX = 33, kSeamCellsY = 25;
    // corners of one edge a fan is made for at most
    static constexpr u32 kSeamFanMax = 8;
    // the polygons that take part: where a polygon's vertices start in
    // SeamVerts, its place in polygon RAM, its vertex count
    struct SeamPoly { u32 First; u16 Poly; u8 Count; u8 WBuffer; };
    std::vector<SeamPoly> SeamPolys;
    std::vector<SeamCorner> SeamVerts;
    std::vector<SeamCorner> SeamCorners;
    // per vertex of the rows: an open edge starts there; it ends an open
    // edge (1: and is in the cells, 2: a corner the cells have already)
    std::vector<u8> SeamEdgeOpen, SeamVertOpen;
    // the scene's edges by their two ends (FindSeamJoins()): the table,
    // and each edge's entry in it
    std::vector<u64> SeamEdges;
    std::vector<u32> SeamEdgeSlot;
    // the bank build is taking the rows (TakeSeamRow() from BuildPolygon()),
    // and the room it left for the slivers
    bool SeamRows = false;
    s32 BankSpareVtx = 0, BankSpareIdx = 0;
    u16 SeamCellFirst[kSeamCellsX * kSeamCellsY + 1] {};
    std::vector<SeamPoint> SeamPoints;
    std::vector<SeamTri> SeamTris;
    // by the polygon's place in polygon RAM: its corners in SeamPoints
    // (SeamCount is set for every polygon that is built), and what
    // BuildSeamJoins() built of them (vertices after the polygon's own,
    // slivers in SeamTris; read for a polygon with slivers only)
    u32 SeamFirst[4096] {};
    u8 SeamCount[4096] {};
    u8 SeamVtx[4096] {};
    u32 SeamTriFirst[4096] {};
    // (counts for the stats: corners joined and slivers drawn)
    std::atomic<u64> SeamJoined {0}, SeamSlivers {0}, SeamFindNs {0}, SeamFrames {0}, SeamEdgesSeen {0}, SeamEdgesOpen {0};
    bool SeamJoinsOn() const;
    void TakeSeamRow(const Polygon* poly);
    template<typename F> void GatherSeamRows(u32 n, F at);
    void FindSeamJoins();
    // sets up and builds every polygon that is not degenerate into PolygonList
    // (NumFinalPolys, NumOpaqueFinalPolys); returns false when a vertex depth
    // rules out the reversed depth (see DepthRev)
    bool BuildPolygons();
    bool BuildPolygonsInBank(Polygon* bank);
    bool BuildBank(Polygon* bank, u32 nsrc, const std::atomic<bool>* abort);
    // BuildBank()'s results beyond the per polygon arrays, and whether it
    // ran ahead for the scene being built
    bool BankDepthOK = true, BankReady = false;
    u32 BankNumVtx = 0;
    bool ResolveTextures(const int captureinfo[16], bool cachedonly, Polygon* bank, u32 num);
    // ResolveTextures(): the texture and layer word of each polygon, by its
    // place in the bank (PreBank) or, without one, in the sorted list
    u32 PreTexID[2048] {};
    u32 PreTexLayer[2048] {};
    Polygon* PreBank = nullptr;

    // where BuildPolygon() writes the next vertex, and the texture of the
    // polygon built before (consecutive polygons mostly share one)
    struct BuildCursor
    {
        u32* Vtx = nullptr;
        u32 NumVtx = 0;
        const int* CaptureInfo = nullptr;
        u32 TexParam = 0;
        u32 TexPal = 0;
        u32 TexID = 0;
        u32 TexLayer = (u32)-1;
        // vertices and triangle indices the build may spend beyond one fan
        // per polygon (BuildRings(); the buffers hold the fans of every
        // polygon of the scene first)
        s32 SpareVtx = 0, SpareIdx = 0;
    };
    u8 BuildPolygon(Polygon* poly, RendererPolygon* rp, BuildCursor& c, u32& nout, u32 curtexid, u32 curtexlayer);
    // Polygons of four or more vertices whose texture coordinates or colours
    // lie off one plane over the screen are interpolated by the DS along their
    // edges and across each row, which a fan of triangles from one vertex does
    // not give (each triangle has its own plane: the sky band of Phantom
    // Hourglass' opening put its clouds up to 15 texels off). Such a polygon
    // is built as rings of vertices inside it (BuildRings()), each vertex with
    // the attributes the DS gives at its place, so the triangles between the
    // rings follow the DS's interpolation; its outline stays the polygon's own
    // edges (the pixels it covers are the fan's). MELONDS_VK_DSINTERP=0: every
    // such polygon as a fan, as before
    bool DSInterpOn = true;
    // (counts for the stats: polygons built as rings and their vertices)
    std::atomic<u64> RingPolys {0}, RingVertices {0};
    bool DSInterpPlane(const Polygon* poly, bool textured) const;
    bool BuildRings(const Polygon* poly, u32 vtxattr, const u8* outline, u32 texlayer, u32 alpha24, u32 texsize,
                    BuildCursor& c, u32& nout);
    // the slivers of a polygon with corners of others on its edges (see
    // SeamJoin): their vertices after the polygon's own (base to vptr)
    // (n: the polygon's vertex count; SeamVtx: how many vertices came)
    u32* BuildSeamJoins(RendererPolygon* rp, u32 n, u8 shape, u32* base, u32* vptr, BuildCursor& c);
    // the buffers' room beyond one fan per polygon of the nsrc polygons (BuildCursor)
    template<typename Get> void SpareRoom(BuildCursor& c, u32 nsrc, Get get) const;
    void BuildIndices(RendererPolygon* rp, u8 shape, u32 first, u32 nout, u32 numvertices,
                      u32& iidx, u32& eidx);
    // per final polygon: its vertex run and the bounds of those vertices
    // (X0 > X1: none), see SetPolyBox()
    struct VtxBox { u16 X0, Y0, X1, Y1; };
    VtxBox PolyBox[2048] {};
    u16 PolyVtxFirst[2048] {};
    u8 PolyVtxCount[2048] {};
    void SetPolyBox(int k, u32 first, u32 count);
    // per polygon of the bank, in submission order (BuildPolygonsInBank)
    RendererPolygon BuiltPolys[2048] {};
    u32 BuiltFirst[2048] {};
    u8 BuiltShape[2048] {};
    u8 BuiltCount[2048] {};
    u8 BuiltOut[2048] {};
    // the bank build's vertices in bank order, copied to VertexBuffer in
    // the sorted order
    u32 BankVertices[10240 * 7] {};
    bool BuiltDepthOK = true;
    // MELONDS_VK_SORTEDBUILD=1: build in the Y-sorted order only
    bool SortedBuild = false;
    // MELONDS_VK_BUILDCHECK=1: CheckBankBuild() after every bank build
    bool BuildCheck = false;
    u32 BuildChecked = 0;
    void CheckBankBuild();
    void SetupPolygonTexture(const RendererPolygon* poly);
    bool DrawsNothing(const RendererPolygon* rp) const;
    u32 TexelAlpha(const Polygon* poly, u32 texid, u32 layer, bool wholelayer) const;
    int RenderSinglePolygon(int i);
    int RenderPolygonBatch(int i);
    // the pixel centres a polygon's triangles reach for sure, as a convex
    // polygon (CoverShape: false when that cannot be shown or its depth may
    // not pass against the clear plane)
    struct CoverRing
    {
        s64 X[32], Y[32];
        u32 M = 0;
        int Dir = 0;
    };
    bool CoverShape(const RendererPolygon* rp, CoverRing& r) const;
    // shapes of polygons that leave no background pixel where they reach
    // after their draw of pass 1 (opaque) or pass 2 (translucent)
    bool OpaqueCoverShape(const RendererPolygon* rp, CoverRing& r) const;
    bool TranslucentCoverShape(const RendererPolygon* rp, CoverRing& r) const;
    // the pixels known to be no background any more, one bit each
    std::vector<u64> CoverMask;
    int CoverWords = 0;
    void CoverReset();
    void CoverMark(const CoverRing* rings, int num);
    void CoverSetRow(int y, int x0, int x1);
    bool CoverFull() const;
    bool CoverBig(const RendererPolygon* rp) const;
    // the indices of the CoverScratch shapes' polygons
    std::vector<int> CoverIdx;
    // marks the opaque polygons pass 1 leaves for after pass 2, returns
    // how many
    int DeferBackground();
    u8 DeferMark[2048] {};
    // MELONDS_VK_BGLATE=0: draw them in pass 1
    bool NoBGLate = false;
    std::vector<CoverRing> CoverScratch;
    // the screen rectangle (scissor) holding every pixel the polygons other
    // than cover can have changed before cover's pass 3 draw, false if none
    bool CoverLiveRect(int cover, VkRect2D& rect) const;
    void RenderSceneChunk(int y, int h);
    void RenderFogEdge();
    // the render area of the 3D pass (PassArea), its scissor (CurArea, the
    // same but for draws limited further) and all areas drawn this frame
    VkRect2D PassArea {};
    VkRect2D CurArea {};
    std::vector<VkRect2D> DrawAreas;
    // partly drawn frames: the polygons that cannot reach CurArea are left
    // out of its draws
    u8 CullMark[2048] {};
    std::vector<VkRect2D> PolyBounds;
    void CullForArea(const VkRect2D& area);
    // the frame wide cover results of RenderSceneChunk, kept from the first
    // area for the others: Covers[i] -1 (not a cover), 0, 1 (the background
    // gone after it)
    struct
    {
        bool Valid = false;
        bool OpaqueCover = false, OpaqueCovInit = false;
        std::vector<int> Defer;
        std::vector<s8> Covers;
        int CoverPoly = -1;
    } CoverCache;
    VkRect2D FullArea() const { return {{0, 0}, {(u32)ScreenW, (u32)ScreenH}}; }

    enum
    {
        RenderMode_Opaque = 0,
        RenderMode_Translucent,
        RenderMode_ShadowMask,
    };

    // ---- GL state mirror ----
    enum
    {
        Blend_AlphaFunc = 0,    // SRC_ALPHA, ONE_MINUS_SRC_ALPHA, ONE, ONE
        Blend_OneZero,          // ONE, ZERO, ONE, ONE
    };

    struct GLState
    {
        bool BlendEnable = false;
        int BlendFunc = Blend_AlphaFunc;
        bool ColorMask0 = true;         // attachment 0: all four or none
        u8 ColorMask1 = 0x7;            // attachment 1: RGB bits (alpha always off)
        VkCompareOp DepthFunc = VK_COMPARE_OP_LESS;
        bool DepthWrite = true;
        VkCompareOp StencilFunc = VK_COMPARE_OP_ALWAYS;
        u32 StencilRef = 0;
        u32 StencilCompareMask = 0xFF;
        u32 StencilWriteMask = 0xFF;
        VkStencilOp StencilFail = VK_STENCIL_OP_KEEP;
        VkStencilOp StencilDepthFail = VK_STENCIL_OP_KEEP;
        VkStencilOp StencilPass = VK_STENCIL_OP_KEEP;
        int RenderMode = RenderMode_Opaque;
    } State;

    void glColorMask0(bool on) { State.ColorMask0 = on; }
    void glColorMask1(bool r, bool g, bool b) { State.ColorMask1 = (r ? 1 : 0) | (g ? 2 : 0) | (b ? 4 : 0); }
    void glDepthFunc(VkCompareOp op) { State.DepthFunc = op; }
    void glDepthMask(bool on) { State.DepthWrite = on; }
    void glStencilFunc(VkCompareOp op, u32 ref, u32 mask) { State.StencilFunc = op; State.StencilRef = ref & 0xFF; State.StencilCompareMask = mask & 0xFF; }
    void glStencilOp(VkStencilOp sfail, VkStencilOp dpfail, VkStencilOp dppass) { State.StencilFail = sfail; State.StencilDepthFail = dpfail; State.StencilPass = dppass; }
    void glStencilMask(u32 mask) { State.StencilWriteMask = mask & 0xFF; }

    // pipeline variants of the polygon shaders, keyed by the state they bake in
    static u32 RenderPipelineKey(int wbuffer, int lines, bool blend, int blendfunc, bool mask0, u8 mask1, bool coloronly, bool wattr, bool packed = false);
    // fragment specialisation bits of a pipeline key for drawing `rp` in
    // `mode`; alphatest: the opaque draw drops the pixels below alpha 31
    static u32 ShaderVariant(const RendererPolygon* rp, int mode, bool alphatest);
    std::unordered_map<u32, VkPipeline> RenderPipelines;
    // the render pipeline and the descriptor sets of the last polygon draw
    // (DrawPolygons)
    struct
    {
        u32 Key = 0;
        VkPipeline Pipe = VK_NULL_HANDLE;
    } LastPipe;
    struct TexSetInputs
    {
        VkImageView Views[3];
        VkSamplerAddressMode Wrap[6];
    };
    static_assert(sizeof(TexSetInputs) == 48, "TexSetInputs has padding");
    struct TexSetSlot
    {
        u64 Generation = 0;     // DescriptorCache generation it was made in
        TexSetInputs In {};
        VkDescriptorSet Set = VK_NULL_HANDLE;
    };
    static constexpr u32 kTexSetSlots = 64;
    TexSetSlot TexSetTable[kTexSetSlots] {};
    u64 UBOSetGen = 0;
    VkBuffer UBOSetBuf = VK_NULL_HANDLE;
    VkDescriptorSet UBOSet = VK_NULL_HANDLE;
    VkPipeline GetRenderPipeline(u32 key);
    VkPipeline CreateRenderPipeline(u32 key);

    void BeginMainPass(bool clear = false, const VkClearValue* values = nullptr);
    // ---- the plain clear plane as the main pass's clear load ----
    // A full screen clear draw costs a fragment per output pixel; the load op
    // clear sets the tiles for free. Its values are the bytes and the depth
    // the clear draw writes. The depth comes from the GPU itself: the clear
    // draw's own pipeline draws one pixel of each clear depth value once
    // (ProbeClearDepth), and the value read back is used from then on, so
    // the stored depth is the same bits on any driver (the reversed depth is
    // a reciprocal computed in 3DClearVS)
    bool PlainClearValues(u32 r, u32 g, u32 b, u32 a, u32 fog, u32 polyid, u32 z, VkClearValue* cv);
    bool EnsureClearProbe();
    void ProbeClearDepth(u32 z, bool rev);
    // this frame's clear plane was drawn (not the main pass's clear load)
    bool ClearDrawn = true;
    // MELONDS_VK_OPCLEAR=0: the plain clear plane is always drawn
    bool NoOpClear = false;
    // clear depth value (z | reversed << 31) -> the float the clear draw stores
    std::unordered_map<u32, float> ClearDepths;
    bool ClearProbePending[2] = {false, false};      // per depth buffer kind
    Vulkan::Image ClearProbeColor;      // 1x1 RGBA8
    Vulkan::Image ClearProbeDepth[2];   // 1x1 DepthFormat, WDepthFormat
    Vulkan::Buffer ClearProbeReadback;
    void SetFogTiles();
    void SetViewportScissor();
    void ApplyDynamicState(Vulkan::Recorder& cmd);
    void BindPolygonBuffers(Vulkan::Recorder& cmd);
    void DrawPolygons(const RendererPolygon* rp, u32 numindices, bool alphatest);
    void ClearStencilBit7();
    void BindClearVertices(Vulkan::Recorder& cmd);

    int CurShaderID = -1;
    VkPipeline BoundPipeline = VK_NULL_HANDLE;

    // texture bound to each GL texture unit and its wrap modes
    // (unit 0 = texture cache, 1 = 128 wide captures, 2 = 256 wide captures)
    u32 CurTexID = 0;
    VkSamplerAddressMode TexWrapS[3] {}, TexWrapT[3] {};

    // std140 compliant structure
    struct
    {
        float uScreenSize[2];       // vec2       0 / 2
        u32 uDispCnt;               // int        2 / 1
        u32 uScale;                 // int        3 / 1
        float uToonColors[32][4];   // vec4[32]   4 / 128
        float uEdgeColors[8][4];    // vec4[8]    132 / 32
        float uFogColor[4];         // vec4       164 / 4
        float uFogDensity[34][4];   // float[34]  168 / 136
        u32 uFogOffset;             // int        304 / 1
        u32 uFogShift;              // int        305 / 1
        u32 uClearPolyID;           // int        306 / 1
        float uClearDepth;          // float      307 / 1
        float uClearAlpha;          // float      308 / 1
        u32 uClearBitmap;           // int        309 / 1
        u32 uDepthRev;              // int        310 / 1
        u32 _pad1;                  // int        311 / 1
        float uClearColor[4];       // vec4       312 / 4
        // fog tiles (SetFogTiles()): bit x & 31 of word x >> 5 of row y
        // set for the tile (x, y) of 4x4 DS pixels, two rows per uvec4
        u32 uFogTiles[24][4];       // uvec4[24]  316 / 96
    } ShaderConfig {};

    // stream offset of this frame's copy of ShaderConfig
    VkDeviceSize ShaderConfigOffset = 0;

    // push constants (the GL renderer's loose uniforms)
    struct ClearPlainPC
    {
        u32 uColor[4];
        u32 uDepth;
        u32 uOpaquePolyID;
        u32 uFogFlag;
        u32 __pad0;
    };
    struct ClearBitmapPC
    {
        float uClearBitmapOffset[2];
        u32 uOpaquePolyID;
        u32 __pad0;
    };
    struct RenderPC
    {
        s32 uRenderMode;
    };
    static constexpr u32 PushConstantSize = 32;

    int NumFinalPolys {}, NumOpaqueFinalPolys {};

    u32* ClearBitmap[2] {};
    u8 ClearBitmapDirty {};

    // vertex buffer
    // * XYZW: 4x16bit
    // * RGBA: 4x8bit
    // * ST: 2x16bit
    // * polygon data: 3x32bit (polygon/texture attributes)
    //
    // polygon attributes:
    // * bit4-7, 11, 14-15, 24-29: POLYGON_ATTR
    // * bit16-20: Z shift
    // * bit8: front-facing (?)
    // * bit9: W-buffering (?)

    u32 VertexBuffer[10240 * 7] {};
    u32 NumVertices {};

    u16 IndexBuffer[2048 * 40] {};
    u32 NumIndices {}, NumEdgeIndices {};

    const u32 EdgeIndicesOffset = 2048 * 30;

    // stream offsets of this frame's vertex and index data
    VkDeviceSize VertexOffset = 0, IndexOffset = 0;

    int ScaleFactor {};
    bool BetterPolygons {};
    int ScreenW {}, ScreenH {};

    // images
    Vulkan::Image ColorBufferTex;       // RGBA8
    Vulkan::Image DepthBufferTex;       // D24S8 (or D32S8)
    // R: opaque polyID (for edgemarking)
    // G: edge flag
    // B: fog flag
    Vulkan::Image AttrBufferTex;        // RGBA8 (GL used RGB)
    // R8, the attribute buffer of frames with edge marking and without fog
    // (PackedAttr): polygon ID in bits 0-5, in bit 6 the flag AttrBufferTex
    // holds in G and A (an opaque polygon was drawn there)
    Vulkan::Image AttrIDTex;
    Vulkan::Image ClearBitmapTex[2];    // 256x256 RGBA8UI, 256x256 R32UI
    Vulkan::Image DummyTex;             // 1x1x1 RGBA8UI, bound when no texture is
    Vulkan::Image DummyFloatTex;        // 1x1x1 RGBA8, stands in for a missing capture image
    Vulkan::Buffer ClearVtxBuf;         // static clear plane vertices (GL ClearVertexBufferID)
    VkFormat DepthFormat = VK_FORMAT_UNDEFINED;
    // W-buffered frames without fog: float depth/stencil holding 1 / z, tested
    // with the reversed comparisons (see 3DRenderVS), so no fragment shader
    // depth write takes the early depth/stencil test away. UNDEFINED when the
    // device has no sampled float depth/stencil format
    VkFormat WDepthFormat = VK_FORMAT_UNDEFINED;
    Vulkan::Image DepthBufferWTex;
    // this frame uses DepthBufferWTex and the reversed depth
    bool DepthRev = false;
    // this frame has fog and the reversed depth: the attribute buffer holds
    // the depth GL's buffer held, for the fog pass (WAttr in 3DRenderFS)
    bool WAttr = false;
    // fog is on (DISP3DCNT bit 7) and some pixel of this frame can carry the
    // fog flag: the clear plane or bitmap, or a polygon with the fog bit.
    // Without one the fog pass blends nothing, so a frame without edge
    // marking is drawn as an unfogged one (MELONDS_VK_FOGUNUSED=0 keeps fog
    // on whenever bit 7 is)
    bool FogOn = false;
    bool NoFogUnused = false;
    // the fog pass runs (bit 7 and a pixel can be fogged). Frames with edge
    // marking keep FogOn with bit 7 (their attribute buffer stays the one of
    // a fogged frame) and only leave out the fog draw
    bool FogDraw = false;
    // MELONDS_VK_WATTR=0: fogged W-buffered frames keep the fragment depth write
    bool NoWAttr = false;
    // this frame's polygons write the attribute buffer (fog or edge marking on)
    bool AttrWritten = true;
    // the main pass of this frame has the colour buffer as its only colour
    // attachment: nothing reads the attribute buffer (no fog, no edge marking)
    // after it, so it is left out of the pass instead of being cleared and
    // stored for nothing
    bool ColorOnly = false;
    // MELONDS_VK_3DCOLORONLY=0: always attach the attribute buffer
    bool NoColorOnly = false;
    // MELONDS_VK_3DEMPTYSKIP=0: also record the draws that cannot write a pixel
    bool NoEmptySkip = false;
    // MELONDS_VK_BGCOVER=0: draw the translucent polygons of pass 2 even
    // once a polygon covered the whole background
    bool NoBGCover = false;
    // a batch stops before this polygon (-1: no stop)
    int BatchStop = -1;
    // RenderPolygonBatch() stopped only because the next polygon is culled
    // for the area being drawn and this one is not (or the other way round):
    // a frame drawn whole has the two in one batch. The shadow masks need to
    // know: the stencil bit they set is cleared in front of every batch of
    // masks, and with a batch cut in two by an area's culling the second
    // clear wiped what the first part had set. A partly drawn frame then
    // showed a weaker shadow than the frame drawn whole (Golden Sun, a
    // character's shadow across two areas; found by the check mode).
    // MELONDS_VK_SHADOWRUN=0: cleared in front of every part, as before
    bool BatchCullSplit = false;
    bool NoShadowRun = false;
    // the draw is limited to this rectangle
    bool UseDrawScissor = false;
    VkRect2D DrawScissor {};
    // Alpha trimming. A draw of a textured polygon only writes the pixels
    // whose texel alpha falls in the draw's class (opaque draws: alpha 31,
    // translucent draws: alpha 1 to 30); the fragments of the other texels
    // are shaded and then discarded, at the price of a written one or more.
    // For a big polygon the screen is cut into tiles of 8x8 DS pixels, each
    // tile gets the alpha classes of the texels its fragments can sample,
    // and a draw runs once per rectangle of tiles that can hold its class,
    // with that rectangle as scissor. The fragments left out are ones the
    // shader would have discarded; the others are the same fragments.
    // An opaque draw runs without the alpha test on the rectangles of tiles
    // that can only sample alpha 31 (nothing to discard there): without
    // discard the GPU tests and writes depth before shading and drops
    // hidden fragments.
    // The emulation thread only picks the polygons (TrimPolygons) and hands
    // each draw's vertices to the render worker, which works the tiles out
    // and issues the draws (TrimState, used on the worker only).
    // MELONDS_VK_ALPHATRIM=0: every draw covers the whole polygon, =s: counters
    struct TrimState;
    std::shared_ptr<TrimState> Trim;
    // MELONDS_VK_ATESTSPLIT (see RenderPolygonBatch): 0 off, 1 tall polygons, 2 all
    int AtestSplit = 1;
    bool NoAlphaTrim = false;
    bool TrimAny = false;
    u32 TrimScene = 0;
    u64 TrimPickNs = 0;
    u8 TrimMark[2048];
    // RendererPolygon::Tall of every polygon of PolygonList, side by side
    u8 TallMark[2048];
    void TrimSetup(bool stats);
    void TrimPolygons();
    bool TrimDraw(const RendererPolygon* rp, u32 numindices, bool alphatest, u32 key, VkPipeline pipe);
    // MELONDS_VK_EDGEMASK=0: run the edge test on every pixel
    bool NoEdgeMask = false;
    // the block pass reads a 3x block with four gathers instead of nine
    // texel fetches (MELONDS_VK_EDGEGATHER=0: the fetches)
    bool EdgeGather3 = true;
    // 0 with MELONDS_VK_OUTLINE=0: no opaque draw works the edge marking flag out per pixel
    u32 OutlineMask = ~0u;
    // MELONDS_VK_OUTLINEOPAQUE=0: only translucent polygons (A3I5, A5I3)
    // work it out, opaque ones with transparent texels flag every pixel
    bool OutlineOpaque = true;
    // render pipeline key bit 21 in a frame with edge marking, else 0
    u32 OutlineKey = 0;
    // RendererPolygon::RenderKey of a polygon whose opaque draw takes that
    // key bit (BuildPolygon(), OutlineResolve(); a bit the other render key
    // fields leave free)
    static constexpr u32 kOutlinePolyBit = 15;
    // render pipeline key bit 22: the vertex shader build that takes the
    // margin of the "equal" depth test (3DRenderVS DepthMargin, DrawPolygons())
    static constexpr u32 kDepthMarginKey = 1u << 22;
    static constexpr u32 kOutlinePoly = 1u << kOutlinePolyBit;
    // 1 when the frame has such a polygon (OutlineResolve(), once per frame)
    u32 OutlineScene = 0;
    // the boxes of those polygons in DS pixels (-1: most of the screen, or
    // more than the list holds)
    static constexpr int kMaxOutlineRects = 8;
    VkRect2D OutlineRects[kMaxOutlineRects] {};
    int NumOutlineRects = 0;
    void OutlineResolve();
    const u8* OutlineWeights(const Polygon* poly, RendererPolygon* rp, u32 texalpha, u32 texlayer, u8* tmp);
    bool NoFogMask = false;
    // the fog pass runs on the tiles of uFogTiles only (SetFogTiles())
    bool FogTiles = false;
    // this frame has edge marking and no fog: its attribute buffer is the
    // one byte AttrIDTex, everything the edge passes read
    bool PackedAttr = false;
    // MELONDS_VK_PACKEDATTR=0: such frames use the RGBA8 attribute buffer too
    bool NoPackedAttr = false;
    bool NoAttr1 = false;
    // the clear pipelines' attachment set: 0 RGBA8 attribute buffer,
    // 1 colour only, 2 the one byte attribute buffer
    int AttachKind() const { return ColorOnly ? 1 : PackedAttr ? 2 : 0; }
    Vulkan::Image EdgeBlockTex;         // R8 256x192: polygon ID of each DS pixel's block (255: several)

    // layouts
    VkDescriptorSetLayout UBOSetLayout = VK_NULL_HANDLE;        // set 0: uConfig
    VkDescriptorSetLayout EmptySetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout RenderTexSetLayout = VK_NULL_HANDLE;  // set 1: 3 textures
    VkDescriptorSetLayout TwoTexSetLayout = VK_NULL_HANDLE;     // set 1: 2 textures
    VkPipelineLayout ClearPlainLayout = VK_NULL_HANDLE;
    VkPipelineLayout ClearBitmapLayout = VK_NULL_HANDLE;
    VkPipelineLayout RenderLayout = VK_NULL_HANDLE;
    VkPipelineLayout FinalPassLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout TileMaskSetLayout = VK_NULL_HANDLE;   // set 2: EdgeBlockTex (vertex shader)
    VkPipelineLayout EdgeTileLayout = VK_NULL_HANDLE;

    // shaders
    enum
    {
        Shader_ClearVS = 0,
        Shader_ClearFS,
        Shader_ClearBitmapVS,
        Shader_ClearBitmapFS,
        Shader_RenderVS,
        Shader_RenderFS,
        Shader_RenderVS_W,
        Shader_RenderFS_W,
        Shader_FinalPassVS,
        Shader_FinalPassEdgeFS,
        Shader_FinalPassFogFS,
        Shader_RenderVS_WR,
        Shader_ClearVS_WR,
        Shader_ClearBitmapFS_WR,
        Shader_EdgeBlockFS,
        Shader_EdgeTileVS,
        Shader_RenderFS_WA,
        Shader_ClearFS_WA,
        Shader_ClearBitmapFS_WA,
        Shader_FinalPassFogFS_WA,
        Shader_FogTileVS,
        Shader_RenderVS_O,
        Shader_RenderFS_O,
        Shader_RenderVS_W_O,
        Shader_RenderFS_W_O,
        Shader_RenderVS_WR_O,
        Shader_EdgeBlockFS_O,
        Shader_FinalPassEdgeFS_O,
        Shader_EdgeBlockFS_U,
        Shader_EdgeBlockFS_UO,
        Shader_EdgeBlockFS_N,
        Shader_EdgeBlockFS_NO,
        Shader_EdgeTileVS_U,
        Shader_FinalPassEdgeFS_U,
        Shader_FinalPassEdgeFS_UO,
        Shader_RenderVS_M,
        Shader_RenderVS_W_M,
        Shader_RenderVS_WR_M,
        Shader_RenderVS_O_M,
        Shader_RenderVS_W_O_M,
        Shader_RenderVS_WR_O_M,
        Shader_Count
    };
    VkShaderModule Shaders[Shader_Count] {};

    // pipelines per attachment set (AttachKind()): [0] with the RGBA8
    // attribute buffer, [1] without it (ColorOnly), [2] with the one byte one
    VkPipeline ClearPlainPipeline[3] {};
    VkPipeline ClearBitmapPipeline[3] {};
    VkPipeline StencilClearPipeline[3] {};  // glClear(GL_STENCIL_BUFFER_BIT) under a stencil mask
    // the same for the reversed W-buffer depth (DepthBufferWTex)
    VkPipeline ClearPlainPipelineWR[3] {};
    VkPipeline ClearBitmapPipelineWR[3] {};
    VkPipeline StencilClearPipelineWR[3] {};
    // the clear passes with the depth kept in the attribute buffer (WAttr)
    VkPipeline ClearPlainPipelineWA = VK_NULL_HANDLE;
    VkPipeline ClearBitmapPipelineWA = VK_NULL_HANDLE;
    // [1]: reading the one byte attribute buffer (PackedAttr)
    VkPipeline FinalPassEdgePipeline[3] {};
    VkPipeline FinalPassFogPipeline[2] {};              // [1] = alpha only fog (DISP3DCNT bit6)
    VkPipeline FinalPassFogPipelineWA[2] {};            // the same from the attribute buffer's depth
    // edge marking limited to the tiles of 4x4 DS pixels where the polygon
    // ID changes: the pass giving each DS pixel's block ID and the edge test
    // drawn per tile
    // ([1]: reading the one byte attribute buffer)
    VkPipeline EdgeBlockPipeline[3] {};
    VkPipeline EdgeTilePipeline[3] {};
    // Edge marking with antialiasing: a marked pixel over a polygon is mixed
    // with the colour of the neighbour behind it, as the software renderer
    // mixes it with the pixel it was drawn over (3DFinalPassEdgeFS, Under).
    // The edge pass writes the colour buffer and cannot read it, so in those
    // frames the block pass writes EdgeBlockMixTex instead of EdgeBlockTex:
    // RGBA8 256x192 at every scale, each DS pixel's colour in RGB and its
    // block's polygon ID in A (one attachment, as before). The tile draw's
    // vertex shader reads A, its fragment shader RGB (of the DS pixels where
    // a marked pixel can have a polygon of another ID beside it: the others
    // are written without the colour). Indexed as the pipelines above. A
    // frame whose polygons share one ID has no such pixel and runs the
    // passes without the mix. MELONDS_VK_EDGEMIX=0: off (the full edge
    // colour and the passes as before).
    Vulkan::Image EdgeBlockMixTex;
    VkDescriptorSetLayout TileMixSetLayout = VK_NULL_HANDLE;    // set 2: EdgeBlockMixTex (vertex and fragment shader)
    VkPipelineLayout EdgeTileMixLayout = VK_NULL_HANDLE;
    VkPipeline EdgeBlockMixPipeline[3][2] {};   // [][1]: with the colour fetch
    VkPipeline EdgeTileMixPipeline[3] {};
    bool EdgeMix = true;
    // The colour is only fetched where it can be read (MixRegions()):
    // MELONDS_VK_MIXREGIONS=0 fetches it for every DS pixel
    bool NoMixRegions = false;
    int MixRegions(VkRect2D* rects, int maxrects) const;
    // fog per tile that may hold a fogged pixel: [alpha only], WA from the
    // attribute buffer's depth (as FinalPassFogPipeline/WA)
    VkPipeline FogTilePipeline[2] {};
    VkPipeline FogTilePipelineWA[2] {};

    // ---- reuse of the last rendered frame ----
    // Everything the recorded 3D work reads is a function of the inputs kept
    // below (the streamed config, vertices and indices, the per polygon draw
    // state, the frame flags) and of the texture images. When a frame's
    // inputs equal those of the frame rendered last and no texture image
    // changed since, the colour buffer already holds exactly what rendering
    // would produce, so nothing is recorded. Frames sampling a display
    // capture (its images change without the inputs changing) always render.
    // MELONDS_VK_REUSE3D=0 renders every frame, =check renders the reusable
    // ones too and compares the result with the kept output (read back),
    // MELONDS_VK_REUSE3D_STATS=1 logs the hit counts every 600 frames.
    struct FrameFlags
    {
        u32 NumFinalPolys, NumOpaqueFinalPolys, NumVertices, NumIndices;
        u32 RenderNumPolygons, DispCnt, ClearAttr1, ClearAttr2, AlphaRef;
        u32 Bits;           // DepthRev, WAttr, AttrWritten, ColorOnly, TexEnable, WBuffer
    };
    struct PolyDraw
    {
        u32 NumIndices, IndicesOffset, PrimType, RenderKey, TexID, TexRepeat, Attr;
        u32 Bits;           // Translucent .. NoOpaquePixels, BlendMode
    };
    enum { Reuse_Off = 0, Reuse_On, Reuse_Check };
    int ReuseMode = Reuse_On;
    bool ReuseStats = false;
    // Two frames are kept: [0] describes the images the renderer draws to
    // (ColorBufferTex ...), [1] the alternate set (Alt*). Games that draw 3D
    // on both screens alternate between two scenes, so a frame is compared
    // with the last two. A frame whose inputs differ from a kept one only in
    // some polygons (same count, same index lists and frame state) draws
    // again just the tiles those polygons' old and new vertex bounds touch
    // (see PlanFrame): every other pixel sees the same fragments in the same
    // order and keeps its value. MELONDS_VK_REUSEALT=0 compares with the last
    // frame only, MELONDS_VK_REUSEPART=0 never draws parts of a frame.
    struct KeptFrame
    {
        bool Valid = false;
        FrameFlags Flags {};
        decltype(ShaderConfig) Config {};
        u64 TexChanges = 0;
        std::vector<u32> Vtx;
        std::vector<u16> Idx;
        std::vector<PolyDraw> Polys;
        // one value per polygon over everything its draws depend on (see
        // CompareMoved()), worked out the first time a frame is matched
        // against this one
        mutable std::vector<u64> Marks;
        mutable bool MarksValid = false;
    };
    KeptFrame Kept[2];
    bool NoReuseAlt = false;
    bool NoReusePart = false;
    int MaxAreas = 3;
    int AreaPolys = 8;
    Vulkan::Image AltColorTex, AltDepthTex, AltDepthWTex, AltAttrTex, AltAttrIDTex;
    // the tiles of 4x4 DS pixels a partly drawn frame draws (one row each)
    u64 DirtyRows[48] {};
    // PlanFrame() chose Plan_Partial: the vertex runs (first, last) that
    // differ from the kept frame the parts are drawn over (Kept[0] then)
    std::vector<std::pair<u32, u32>> ChangedVtx;
    bool KeptVtxMatch = false;
    FrameFlags CurFlags {};
    std::vector<PolyDraw> CurPolys;
    bool CurCapture = false;
    struct
    {
        u64 Frames = 0, NoFlush = 0, Hits = 0, AltHits = 0, Partial = 0, PartialTiles = 0;
        u64 Capture = 0, ClearBitmap = 0, Textures = 0, Inputs = 0, Geometry = 0;
        u64 Checked = 0, CheckFailed = 0;
        u64 Moved = 0, MovedTiles = 0, MovedTried = 0, MovedUs = 0;
        u64 TexParts = 0, TexPartTiles = 0;
        u64 StillTried = 0, StillEnded = 0, StillUs = 0;
    } ReuseCount;
    Vulkan::Buffer ReuseReadback;       // check mode: the colour buffer read back
    enum { Plan_Render = 0, Plan_Reuse, Plan_Partial };
    // what this frame draws: everything, nothing (a kept frame has its
    // inputs; the images are swapped to it) or the tiles of DirtyRows of a
    // kept frame. `clearbitmap`: the clear bitmap images were written this
    // frame
    bool PlanCompare(bool spec, bool clearbitmap);
    int PlanDecide(bool clearbitmap);
    bool PlanAlt = false;
    int PlanT0 = -1, PlanT1 = -1;
    u64 PlanRows0[48] {};
    std::vector<std::pair<u32, u32>> PlanVtx0;
    void CollectFrameInputs();
    // -1: cannot be drawn from kept frame k, else the number of tiles to
    // draw again (DirtyRows)
    int CompareKept(const KeptFrame& k);
    // The same test for a frame whose polygon list is not the kept one's
    // (polygons added, dropped, moved in the list, other vertex or index
    // counts): the polygons are paired by content, keeping only pairs that
    // come in the same order in both lists, and every polygon left over
    // (of either frame) has its tiles drawn again. A pixel none of them
    // reaches gets the same fragments in the same order as in the kept
    // frame. Shadow polygons read the stencil bit the shadow masks set, and
    // that bit is cleared once per run of mask polygons in the list, so with
    // any polygon left over the tiles of every shadow polygon are drawn
    // again as well. MELONDS_VK_REUSEMOVED=0 turns it off.
    int CompareMoved(const KeptFrame& k);
    bool NoReuseMoved = false;
    // Textures written since the kept frame (see NoReuseTex below) are no
    // reason to give the pairing up either: a pair whose layer was written
    // since counts as left over, like a polygon that changed. Golden Sun
    // loads a portrait and a name plate with every line of a dialogue, and
    // the frame that showed them was drawn whole, in the middle of frames
    // that draw a tenth of the screen (a vblank lost at every button press
    // on the RG DS). MELONDS_VK_MOVEDTEX=0: any texture written since the
    // kept frame ends the pairing, as before
    bool NoMovedTex = false;
    // MELONDS_VK_MOVEDSTILL=1 (off by default): the pause of the pairing
    // (MovedPause, PlanCompare()) ends when the camera stands again. While
    // it runs, every scene's vertex places (the first word of each vertex,
    // as a set of 65536 bits) are held against the scene before, and when
    // more than half are where they were the pairing is tried at once; when
    // that try fails the pause runs on as it was, unasked. A pause is 60 to
    // 1920 scenes long and every one of them is drawn whole, so a walk in
    // short steps is mostly whole scenes (518 of 600 on the host in Golden
    // Sun's bench_gs_u6 area, 191 with this). Off because the partly drawn
    // scenes cost the emulation thread a try and a longer record each (0.6
    // ms and more on the RG DS) where the whole ones cost the GPU, and that
    // walk is bound by the emulation: 4.3 against 3.0 vblanks lost in 31 s
    // and 0.9 ms more input to flip on the RG DS with it, 0.3 ms on the Plus
    bool NoMovedStill = true;
    // a frame is paired when at least one polygon in MovedShare is found in
    // the kept frame's table (CompareMoved(); MELONDS_VK_MOVEDSHARE, 2: half,
    // as before)
    u32 MovedShare = 3;
    // the pairing serves up to this many eighths of the screen's tiles
    // (MELONDS_VK_MOVEDLIMIT)
    int MovedLimit = 6;
    std::unique_ptr<u64[]> StillBits;
    u32 StillCount = 0;
    bool StillFailed = false;
    bool SceneStands();
    // A texture written since a kept frame was drawn (an animated one: a
    // game writes the next picture of its water or flowers over the last
    // every few frames) changes the pixels of the polygons that sample it
    // and of no other. The loader knows when each layer was last written, so
    // such a frame counts those polygons as changed ones and draws their
    // tiles again instead of the whole scene (Pokemon White 2's overworld:
    // one texture every 15 frames or so, a whole scene drawn for it each
    // time). MELONDS_VK_REUSETEX=0: any texture change draws the whole frame.
    bool NoReuseTex = false;
    // a partly drawn frame is a 3D scene for the frame planner
    // (ScenesRecorded) from this many tiles on (see RecordPrepared())
    int SceneKindTiles = 64 * 48 / 4;
    std::vector<int> TexChangedPolys;
    // frames in a row it could not help, the frames it then stays off and
    // how long the next such pause is (60 frames, doubling up to 1920)
    u32 MovedMisses = 0, MovedPause = 0, MovedPauseLen = 60;
    bool PlanMoved0 = false, PlanMoved1 = false;
    // CompareKept(): the kept frame's textures were written since (the
    // comparison went by layer), per kept frame
    bool CompareTexMoved = false, PlanTex0 = false, PlanTex1 = false;
    std::vector<u64> CurMarks;
    bool CurMarksValid = false;
    std::vector<s32> MovedPair, MovedTail, MovedPrev, MovedSlot, MovedNext, MovedLast, MovedHead;
    std::vector<u8> MovedKeptOld, MovedKeptNew;
    void SwapKept();
    bool EnsureAltImages();
    bool EnsureBetweenImages(Vulkan::Image& pic);
    Vulkan::Image BetwDepthTex, BetwDepthWTex, BetwAttrTex, BetwAttrIDTex;
    // the last partly drawn frames: the colour buffer image, its Serial
    // before and after their passes and the tiles of their areas (see
    // OutputTilesSince())
    // A step can also lead from the other colour buffer: a frame that is
    // (or is drawn from) the older kept frame swaps the two sets, and the
    // output then is another image whose pixels differ from the last
    // output's only in the tiles the frame's polygons differ from the last
    // frame's in (the first comparison of PlanCompare()). From then names
    // that image; MELONDS_VK_KEEPSWAP=0: no such steps (the output pass
    // then draws the whole 3D screen again after every swap)
    struct OutputStep
    {
        VkImage Img = VK_NULL_HANDLE, From = VK_NULL_HANDLE;
        u64 Before = 0, After = 0;
        u64 Rows[48] {};
    };
    OutputStep OutputSteps[8];
    bool NoKeepSwap = false;
    bool CrossRowsValid = false;
    int OutputStepNext = 0;
    void DirtyAreas(std::vector<VkRect2D>& out) const;
    void RecordScene();
    void KeepFrameInputs();

    // ---- scene thread (see RenderFrame) ----
    // the rest of RenderFrame() once the textures are resolved: the polygon
    // build, the frame plan and the recording
    void BuildScene();
    bool PrepareScene(bool spec);
    void RecordPrepared();
    void RecordPreparedScene();
    enum { Job_Bank = 0, Job_Prepare, Job_Finish, Job_Hidden, Job_Between };
    void PushSceneJob(int job);
    void SceneThreadMain();
    // (the emulation thread at line 215: the preparation is running or
    // ended well)
    bool SceneBusyOrReady() const { return SceneBusy.load(std::memory_order_acquire) || SpecReady; }
    void JoinScene()
    {
        if (SceneBusy.load(std::memory_order_acquire)) [[unlikely]]
            JoinSceneSlow();
    }
    void JoinSceneSlow();
    void StopSceneThread();
    // SceneAsync: scenes go to the scene thread (always, never, or by what
    // the frames cost: FrameEnded())
    enum { Scene_Off = 0, Scene_On, Scene_Auto };
    int SceneMode = Scene_Auto;
    bool SceneAsync = false, SceneSpec = true, SceneEarly = true;
    static constexpr s64 kFramePeriodUs = 16667;
    std::chrono::steady_clock::time_point FrameT0 {};
    s64 FrameLoadUs = 0;
    s64 FramePeakUs = 0;
    u32 SceneAsyncMin = 1;
    bool SceneClearBitmapWritten = false;
    u64 SceneStart = 0;
    std::thread SceneThread;
    std::mutex SceneMutex;
    std::condition_variable SceneWake, SceneDone;
    // the jobs waiting for the scene thread, in order (SceneMutex)
    int SceneQueue[4] {};
    int SceneQueued = 0;
    bool SceneQuit = false;
    // (set at line 215, read by the scene thread when it finishes the scene)
    bool SceneValid = false, SceneKickedJob = false;
    int SceneCaptureInfo[16] {};
    // a preparation was started at this frame's VBlank (emulation thread)
    bool SceneKicked = false;
    // jobs with texture cache lookups still ahead of them (line 215 brings
    // the cache up to date once there are none); the jobs before line 215
    // are to stop
    std::atomic<int> SceneLooks {0};
    std::atomic<bool> SpecAbort {false};
    // the bank walk started at the swap command (PolygonsFinal()): its
    // bank, and whether VBlank found it to be the latched scene's
    bool EarlyKicked = false, EarlyTexEnable = false, SpecUseBank = false;
    Polygon* EarlyBank = nullptr;
    u32 EarlyCount = 0;
    // (set by the scene thread)
    bool EarlyBuilt = false;
    // microseconds the scene thread spent on the frame's preparation, and on
    // the whole of the scenes it finished, by the parity of their frame
    u64 SceneFrameUs = 0;
    std::atomic<u64> SceneCostUs[2] {};
    int SceneParity = 0;
    // the scene thread has a job / has the scheduler
    std::atomic<bool> SceneBusy {false}, SceneLent {false};
    // the prepared scene (set by the scene thread, read once it is idle)
    // and what it assumed
    bool SpecReady = false;
    int SpecCaptureInfo[16] {};
    u64 SpecErased = 0, SpecTexChanges = 0, SpecCounts[3] {};
    u32 SpecNumPolys = 0;
    Polygon* SpecFirst = nullptr;
    struct
    {
        u64 Prepares = 0, PrepareUs = 0, Early = 0, Prepared = 0, Jobs = 0, JobUs = 0, Waits = 0, WaitUs = 0;
    } SceneCount;
    void InvalidateReuse()
    {
        Kept[0].Valid = Kept[1].Valid = false;
        for (ScaleSet& set : Spare)
            set.Kept[0].Valid = set.Kept[1].Valid = false;
    }

    // ---- kept scenes (see the public part) ----
    struct KeptScene
    {
        int Refs = 0;
        u64 Seq = 0;
        // polygons [0, Polys.size()) of the bank and the vertices from
        // VtxFirst on, the sorted list, the latched registers
        Polygon* Bank = nullptr;
        Vertex* VtxFirst = nullptr;
        std::vector<Polygon> Polys;
        std::vector<Vertex> Verts;
        std::vector<Polygon*> List;
        struct Registers
        {
            u32 NumPolygons, DispCnt, FogColor, FogOffset, FogShift, ClearAttr1, ClearAttr2;
            u16 ToonTable[32], EdgeTable[8];
            u8 FogDensityTable[34];
            u8 AlphaRef;
        } Reg {};
        // ResolveTextures()'s results and the loader's change count then
        std::vector<u32> TexID, TexLayer;
        Polygon* PreBank = nullptr;
        u64 TexStamp = 0;
        // the picture the scene showed at the lower scale (its image and
        // that image's write serial) and the scenes before it in a row that
        // showed the same one
        VkImage Pic = VK_NULL_HANDLE;
        u64 PicSerial = 0;
        u32 StillRun = 0;
    };
    static constexpr int kKeptScenes = 4;
    KeptScene KeptScenes[kKeptScenes];
    // (the smoothing's scenes between the frames: DrawBetweenAuto())
    bool CopyLatchedScene(KeptScene& k);
    bool SnapWanted = false;
    // (the pair of snapshots BetweenScene was copied from, by their scenes' numbers: the next
    // moment between the same two rewrites only the paired polygons; the snapshot filled last)
    u64 BetweenFromSeq = ~(u64)0, BetweenToSeq = ~(u64)0;
    // (the vertices (the later frame's and the earlier's place in their snapshots) and polygons that
    // pair, for the pair of scenes BetweenMapFor numbers)
    struct BetweenVertex { u32 B, A; bool Step; };   // (Step: its texture coordinates are the nearer frame's, not mixed)
    struct BetweenPoly { u32 B, A; u32 VB[10]; u8 N, Rot; bool WAlike; s8 WShift; };
    std::vector<BetweenVertex> BetweenVerts;
    std::vector<u8> BetweenWhy;         // (tests: what was done with each of the later frame's polygons)
    s32 BetweenUsual[3] = {0, 0, 0};    // (tests: the scene's usual move, 1/16 px, and whether the edge rules ran)
    // the earlier frame's polygons that left the screen by the later one, drawn in the pictures between too: which, and
    // how far they move on (1/16 px); how many are added to the scene just now; the earlier polygons that have partners
    struct BetweenLeave { u32 A; s32 FX, FY; };
    std::vector<BetweenLeave> BetweenLeaving;
    u32 BetweenAdded = 0;
    std::vector<u8> BetweenUsedA;
    // polygons that get corners of their own in the pictures between, in place of one they share: the later frame's
    // polygon and its corner, that corner's vertex, and for each of its two sides the earlier frame's cut the new
    // corner comes from (-1 none, -2 the shared corner as it is)
    struct BetweenSplit { u32 Poly, Corner, B; s32 First, Second; };
    std::vector<BetweenSplit> BetweenSplits;
    bool BetweenSplitMade = false;
    // where two cuts next to each other were sent to the point their sides meet at: the later frame's place of each
    // (1/16 px) and how far it goes
    struct BetweenMeet { s32 X, Y, HX, HY, QX, QY; };     // (QX, QY: the other end of the cut's side)
    std::vector<BetweenMeet> BetweenMeets;
    size_t BetweenVertsPaired = 0;      // (tests: how many of them the pairs gave, the rest the edge rules)
    std::vector<BetweenPoly> BetweenPolys;
    // (a polygon of the later frame with no partner in the earlier: its vertices follow the paired vertices around
    // them, each by how far those move, in 1/16 pixels on the screen)
    struct BetweenShift { u32 B; s32 HX, HY, FX, FY, DS, DT; };
    std::vector<BetweenShift> BetweenShifts;
    std::vector<u32> BetweenShiftPolys;
    struct BetweenMove { s32 HX, HY, FX, FY; };
    // (the rules for polygons the screen's edge cuts: only for a game with one 3D screen, as the pairing's passes)
    std::atomic<bool> BetweenEdgeRules {false};
    std::unordered_map<u32, BetweenMove> BetweenOwnMove;     // (by the later frame's polygon: a polygon cut by the screen's edge)
    std::pair<u64, u64> BetweenMapFor {~(u64)0, ~(u64)0};
    bool DrawBetweenInto(const KeptScene& a, const KeptScene& b, const int* pairOf, const u8* rot, u32 n, float t,
                         Vulkan::Image& pic, bool inJob);
    void DrawBetweenAuto();
    void DrawBetweenPairs(int s);
    int BetweenPending = 0;
    bool BetweenJobWanted = false;
    int BetweenSceneMode = 0;
    bool SceneAlways = false;
    int SceneAlwaysMode = 0;
    u64 BetweenSnapSeq = ~(u64)0;
    std::atomic<bool> BetweenAuto {false};
    std::atomic<int> BetweenQuarters {0};
    struct ScreenScenes
    {
        KeptScene Snap[2];
        std::vector<ScenePairPoly> Polys[2];
        int Cur = -1, Prev = -1;
        std::vector<int> Pairs;
        std::vector<u8> Rot;
        std::vector<float> Moves[2];     // each snapshot's polygons' moves from the scene before it
    };
    ScreenScenes BetweenScreens[2];
    Vulkan::Image BetweenMid[2][3], BetweenMidBefore[2][3];
    u32 BetweenDone[2] = {};          // (under SnapLock: the quarters drawn for each screen's latest scene)
    u32 BetweenDoneBefore[2] = {};    // (and for the scene before it)
    int BetweenLastScreen = -1;
    u64 BetweenLastSeq = 0;
    // (the pictures' state, written by the thread that records the scenes, read when a frame is presented)
    std::mutex SnapLock;
    KeptScene BetweenScene;
    int KeptLive = 0;
    bool KeepWanted = false;
    // counts the scenes built (RenderFrame())
    u64 SceneSeq = 0;
    // the scene built last: what ResolveTextures() found for it
    // (NoteSceneTextures(), on the thread that records the scene)
    std::vector<u32> ShownTexID, ShownTexLayer;
    Polygon* ShownPreBank = nullptr;
    u64 ShownTexStamp = 0, ShownTexSeq = ~(u64)0;
    bool ShownCapMapped = false;
    void NoteSceneTextures();
    // the picture of the scene built last, as recorded (the colour buffer and
    // its serial: a kept frame shown again unchanged keeps both), and the
    // times it was shown again so. Two pictures are followed: a game that
    // holds a still scene on each screen draws the two in turn (Solatorobo
    // while it fades out before a cut)
    struct ShownPicture
    {
        VkImage Img = VK_NULL_HANDLE;
        u64 Serial = 0, Seq = 0;
        u32 Again = 0;
    };
    ShownPicture ShownPics[2];
    VkImage ShownPic = VK_NULL_HANDLE;
    u64 ShownPicSerial = 0;
    u32 ShownPicRun = 0;
    void NoteScenePicture();
    // full scale pictures of kept scenes, copied out of the draw for them
    // (EndKeptScene()), each with the picture of the lower scale it is that
    // of; two, for the same games
    struct KeptFullPicture
    {
        Vulkan::Image Img;
        VkImage Low = VK_NULL_HANDLE;
        u64 LowSerial = 0, Used = 0;
    };
    KeptFullPicture KeptFull[2];
    u64 KeptFullUses = 0;
    bool KeepFullPictures = false;
    void KeepFullPicture(const KeptScene& k);
    // the kept state and the core's latched state trade places
    void ExchangeKeptScene(KeptScene& k);
    // BeginKeptScene() to EndKeptScene(): what was swapped for the draw
    struct
    {
        bool Build = false, Image = false, Alt = false, Intact = false;
        int Reuse = 0;
        // the scales the two sides were at
        int BuildScale = 0, ImageScale = 0;
    } KeptRedo;
    KeptScene* KeptRedoScene = nullptr;

    // ---- dynamic resolution (on by default; MELONDS_VK_DYNRES=0 turns it off) ----
    // The 3D pass of a scene that is drawn whole costs by its pixels (Golden
    // Sun's upper floor with the camera moving: 9.5 ms at 4x, 6.2 ms at 3x).
    // While such scenes follow each other with the camera moving, the 3D
    // layer is built and drawn one scale lower; it returns to the renderer's
    // scale when the scenes get cheap there (see DynAfterScene()).
    // Everything the 3D passes size by the scale exists once per scale: the
    // images (each set with its second set for kept frames; the lower
    // scales' are made when the need first shows, see DynMakeLow()) and the
    // kept frames, which describe images of their own scale only. The sets
    // not in use are parked below (Spare). A scene is built,
    // compared and recorded at one scale from its start: the scale changes
    // between two scenes, never inside one, in two steps. The build side
    // (ScaleFactor, ScreenW/H, the kept frames) is swapped when a scene is
    // done, for the next one's build, which may start on the scene thread
    // while the frame on show still samples the last scene's colour buffer;
    // the image side follows when that next scene is recorded (SyncImageSet,
    // with the scheduler), so the colour buffer is always the last scene's.
    // Whoever samples the layer does so by normalised coordinates; the
    // output pass can follow the layer's scale (VKRenderer's
    // SetOutputFollowsLayer()).
    // Game visible state: only the display capture reads the 3D layer, so a
    // frame that captures shows a full scale scene: RequireFullScale() at its
    // line 0 draws the scene again when it was drawn low (the polygons are
    // latched until VBlank, the textures are the cache's of line 215), and
    // no scene is drawn low for DynHoldFrames (300) frames after a capture.
    // MELONDS_VK_DYNRES=low draws every scene low (the capture rule stays),
    // =deep every scene at the deep step's scale (see the deep step below),
    // MELONDS_VK_DYNRES_FILL sets the fill a scene is dear from (hundredths
    // of a screen of polygon area, see SceneFill(); 170),
    // MELONDS_VK_DYNRES_STATS=1 logs the counts, =2 every scene.
    // The scene's rule is not all: the scale only goes down where the frames
    // behind such scenes are measured to gain from it (the measured need,
    // below; MELONDS_VK_DYNRES_NEED=0 is the scene's rule alone).
    // (DynWanted: the switch; DynRes: on at this scale, with both image sets)
    bool DynWanted = true, DynRes = false, DynAlwaysLow = false, DynStats = false, DynTrace = false;
    // MELONDS_VK_DYNRES=low / deep as set by hand, and the frontend's held
    // scale (SetHeldScale()): the level of the chain it is (1 the lower
    // scale, the last level with the always-deep walk; 0 none)
    bool DynLowByEnv = false, DynDeepByEnv = false, HeldChanged = false;
    int HeldScale = 0, HeldLevel = 0;
    int FullScale = 0, LowScale = 0;
    // The scales the dynamic resolution can draw at, the renderer's own
    // first: DynLevel[0] the full scale, [1] the lower one, [2] on the
    // deep step's levels (see the deep step), DynLevels of them (0 where
    // the dynamic resolution is off). Each step down is about three
    // quarters of the scale above, so every step takes 36 to 56 % off a
    // whole scene's 3D pass, as 4x to 3x and 3x to 2x do, and the chain of
    // every scale from 3x on ends at 2x: 8x 6x 4x 3x 2x, 7x 5x 4x 3x 2x,
    // 6x 4x 3x 2x, 5x 4x 3x 2x, 4x 3x 2x, 3x 2x (DynChainNext())
    static constexpr int kDynMaxLevels = 8;
    int DynLevel[kDynMaxLevels] {};
    int DynLevels = 0;
    // the scale of the images (ColorBufferTex ...), see above
    int ImageScale = 0;
    // The parked sets, one per level of the chain: [0] the full scale, [1]
    // the lower one, [2] on the deep step's. The build side (the kept
    // frames) and the image side of the scale in use live in the
    // renderer's own members; the entry of that scale is empty for that
    // side meanwhile, and the others hold what their scale had when it was
    // left
    struct ScaleSet
    {
        KeptFrame Kept[2];
        Vulkan::Image Color, Depth, DepthW, Attr, AttrID, AltColor, AltDepth, AltDepthW, AltAttr, AltAttrID;
        decltype(OutputSteps) Steps;
        int StepNext = 0;
    };
    ScaleSet Spare[kDynMaxLevels];
    // (a scale that is not on the chain counts as the full one)
    int DynSetOf(int scale) const
    {
        for (int i = 1; i < DynLevels; i++)
            if (DynLevel[i] == scale)
                return i;
        return 0;
    }
    int DynScaleOfSet(int set) const { return set == 0 ? FullScale : set < DynLevels ? DynLevel[set] : 0; }
    // the build side, the image side to a scale (its set from the parked
    // ones, the one in use parked)
    void BuildAt(int scale);
    void ImagesAt(int scale);
    void SyncImageSet()
    {
        if (DynRes && ImageScale != ScaleFactor) [[unlikely]]
            ImagesAt(ScaleFactor);
    }
    bool CreateScaledImages();
    void WarmScaledImages();
    // the polygon area of the built scene in hundredths of a screen: what
    // the 3D pass shades when the scene is drawn whole, hidden pixels included
    int SceneFill() const;
    // the scene recorded last: PlanDecide()'s result and its tiles
    int LastPlan = 0;
    // once a scene is recorded (or kept): the scale of the next one; true
    // when this scene is to be drawn again at the full scale (DynDrawHidden())
    bool DynAfterScene();
    void DynDrawHidden();
    // the full scale set holds the scene on show, drawn again, and waits
    // to go on show itself
    // (and the scale it is drawn at: the full one, or the lower one behind
    // a try from the deep step)
    bool DynHidden = false;
    int DynHiddenScale = 0;
    // (decided on the emulation thread: handed to the scene thread once
    // the scene is submitted, see RenderFrame())
    bool DynHiddenWanted = false;
    // the way up is decided and waits for a frame to draw it in, the scale
    // it goes to, and the scenes it has waited (DynAfterScene())
    bool DynUpPending = false;
    int DynUpTo = 0;
    int DynUpWait = 0;
    // the bookkeeping of a way up to a scale (the tries' and the deep step's)
    void DynWentUpTo(int scale, bool trying);
    // both sides back to the full scale, the rules' state as at the start
    // (new settings); onestep (a reset, a state load): from the deep step
    // to the lower scale only (never two steps at once, see the deep step)
    void DynBackToFull(bool onestep = false);
    int DynHoldFrames = 300;
    static constexpr int kDynReenter = 45;
    static constexpr int kDynCheap = 3;
    static constexpr int kDynStill = 4;
    // The way up also waits until the last dear scene is DynCalmFrames
    // frames back (MELONDS_VK_DYNRES_CALM, 0: not at all). A walk that
    // changes direction draws 16 to 20 frames of cheap scenes and goes on
    // (Golden Sun turning: 9 ways up and 9 back down in 40 s, each way up a
    // whole scene at the full scale and each way down a change of the
    // frames' cost in the middle of the walk); a walk that ends is back at
    // the full scale two thirds of a second later.
    int DynCalmFrames = 40;
    u64 DynLastDearFrame = 0;
    int DynIdentRun = 0;
    int DynFill = 170;
    int DynDearRun = 0, DynCaptureHold = 0, DynSinceLow = 1 << 20;
    int DynCheapRun = 0, DynKeptRun = 0;
    // the vertex places (first word) of the last two scenes drawn at each
    // level of the chain ([0] the full scale, [1] the lower one, [2] on the
    // deep step's), as sets
    struct DynPlaceSet
    {
        std::unique_ptr<u64[]> Bits;
        u32 Count = 0;
    };
    DynPlaceSet DynPlaces[kDynMaxLevels][2];
    // scenes left in which a comparison with the kept frames says nothing
    // about the camera (the set was just swapped in)
    int DynFresh = 0;
    int LastCaptureInfo[16] {};
    // see SkipScene(): a scene was passed over and may still be drawn at the
    // next line 0 (with the captures in texture memory of its line 215);
    // the colour buffer does not hold the latched scene before it; the draw
    // of DrawSkippedScene() is under way; the dynamic resolution is held
    bool SkipPending = false, SceneStale = false, LateDraw = false;
    // see SetFastForwardScale(): the fast forward runs
    bool FfScaleOn = false;
    int FfScale();
    void FfBuildScale();
    int SkipCaptureInfo[16] {};
    u64 LateCount = 0, LateCaptureAt = ~(u64)0;
    void DrawSkippedScene();
    // RenderFrameIdentical, unless a scene was passed over since the last draw
    bool SceneIdentical() const { return GPU3D.RenderFrameIdentical && !SceneStale; }
    bool UpdateTextures(u8& clrBitmapDirty);
    void DynFrameCounts();
    struct
    {
        u64 Low = 0, Deep = 0, Full = 0, Kept = 0, Whole = 0, Down = 0, Up = 0, CaptureRedraw = 0, StillRedraw = 0;
        u64 FillSum = 0, FillMax = 0;
        // (scenes drawn at each level of the chain)
        u64 AtLevel[kDynMaxLevels] {};
    } DynCount;
    void LogDynStats();

    // ---- the measured need (MELONDS_VK_DYNRES_NEED=0: the scene's rule alone) ----
    // The scene's rule says which scenes are dear to draw. Whether the lower
    // scale buys anything is a matter of the frame behind such a scene: its
    // output pass queues behind the scene's 3D pass, and only when that pass
    // is still running by then does the frame wait for the GPU (Pokemon
    // White 2 walking: 6 to 10 ms on both handhelds; Golden Sun's upper
    // floor and its towns: the pass ends 4 to 5 ms before the hand over). A
    // scene that is not held gains nothing from a smaller 3D layer, and every
    // stop and start is two more changes of the frames' cost for the frame
    // planner. So each scene that is dear by the rule is timed: when it was
    // handed to the GPU, when the GPU was done with it (a thread waits for
    // the scene's tick of the timeline), and when the next frame's output
    // was handed over.
    // Held: the pass ended DynHeldUs or more after that hand over. The scale
    // goes down once the last four dear scenes, or kDynNeedOf of the last
    // eight, were held, and for kDynNeedKeep frames (three minutes; 15 s for
    // a need that came from the room alone, below) after the last sample
    // that said so the scene's rule alone is enough: a walk
    // that goes on after a stop starts at the lower scale's cost at once
    // (six scenes of measuring at every start cost Pokemon White 2 one or
    // two vblanks more than none).
    // Where the output follows the layer (the display planes scale: every
    // frame's output pass shrinks with the scale, not only the 3D pass) the
    // lower scale also pays when no frame is held, as long as the frame
    // behind the scene is the GPU's to lose: handed over within DynRoomUs
    // (a frame's time) of the scene's submission. A frame that takes longer
    // than that spends it in the emulation and has its second vblank either
    // way (Golden Sun's towns: 19 ms; the upper floor: 14 ms).
    // At the lower scale the samples say what the full scale would do: the
    // pass would end later by its added pixels; kDynFreeRun scenes in a row
    // that the full scale would not hold either (and, where the output
    // follows the layer, that have no room) lead back up and end a need
    // that came from held frames: another place of the same game is
    // measured afresh.
    // The quiet period after a reset or a state load. The scenes right
    // behind one carry first-use costs the scene itself does not have: the
    // texture cache starts empty and uploads the whole set again, the
    // pipelines and images the game needs are made and touched for the
    // first time (Solatorobo's clouds: passes of 29 and 18 ms, the GPU 25 to
    // 35 ms late in the 3rd to 6th scene, 11 to 12 ms from then on). Their
    // samples would call a light scene heavy. No sample used to count for
    // kDynQuiet (120) frames, two seconds in which a scene the 4x scale
    // cannot hold ran at 42 to 48 frames a second (Solatorobo's opening: 30
    // to 34 vblanks lost, every device). Now a scene is left out when it
    // carried such a cost itself (DynScenePolluted: a pipeline made, an
    // image created, or kDynBulkTexels uploaded by the texture cache since
    // the scene before, or the restore), or the scene before did (the
    // output behind it, an image's first use), and that only within
    // kDynQuiet frames of the reset; the other scenes count from the end of
    // a short floor, DynQuietFloor frames (the load's own frames, whose
    // samples are late for reasons none of these counts show: the first
    // runs of what was made before the load, the GPU's clock coming up:
    // Solatorobo's scenes behind the first two, 25 to 35 ms late with none
    // of these counts moved). The
    // samples of the left out scenes are dropped and their scenes are no
    // part of a stretch of heavy ones (DynStarved()): the stretch starts
    // again behind them. Only lost time counts there, though: a frame with
    // room (DynRoomBits) is no sign that the full scale is short, and the
    // camera of a scene right behind a load often settles by itself
    // (Golden Sun's walk state: 50 frames of a moving camera while nobody
    // walks, room in six of eight scenes, 3x from frame 47 where 4x held),
    // so room is not counted until kDynQuiet frames have passed, as before.
    // MELONDS_VK_DYNRES_QUIET=<frames> sets the floor, =old the whole
    // kDynQuiet frames as before (no scene is looked at).
    bool DynNeed = true;
    struct DynSample
    {
        u64 Tick = 0;
        s64 SubmitUs = 0, PrevDoneUs = 0, DoneUs = 0, OutUs = 0, OutDoneUs = 0;
        u64 OutTick = 0;
        int Scale = 0, Tiles = 0, Fill = 0;
        bool Dear = false, Read = true, Polluted = false;
    };
    static constexpr int kDynSamples = 8;
    DynSample DynSamples[kDynSamples];
    int DynSampleNext = 0;
    // (the scene just recorded gets a sample when it is submitted)
    bool DynScenePending = false, DynSceneDear = false;
    int DynSceneScale = 0, DynSceneTiles = 0, DynSceneFill = 0;
    std::mutex DynClockMutex;
    std::condition_variable DynClockWake;
    std::thread DynClockThread;
    u64 DynClockTicks[kDynSamples * 2] {};
    int DynClockCount = 0;
    bool DynClockQuit = false;
    void DynClockStart();
    void DynClockStop();
    void DynClockMain();
    void DynSceneSubmitted(u64 tick);
    void DynReadSamples();
    static constexpr int kDynNeedOf = 6;
    static constexpr int kDynFreeRun = 6;
    static constexpr int kDynNeedKeep = 10800;
    static constexpr int kDynStand = 6;
    static constexpr int kDynQuiet = 120;
    static constexpr int kDynQuietFloor = 8;
    static constexpr u64 kDynBulkTexels = 32768;
    int DynQuietFloor = kDynQuietFloor;
    bool DynQuietOld = false;
    // frames left of the kDynQuiet after a reset in which scenes are looked
    // at for first-use costs; the scene recorded last carried them (or the
    // one before it did); the counts seen at the scene before; restore:
    // scenes still to be left out behind a reset
    int DynLoadLeft = 0, DynRestoreScenes = 0;
    bool DynScenePolluted = false, DynDirtyLast = false;
    u64 DynSeenPipelines = 0, DynSeenImages = 0, DynSeenTexels = 0, DynSeenWarms = 0;
    u64 DynPollutedScenes = 0, DynCleanFromFrame = 0;
    bool DynCleanSeen = true;
    void DynLookForFirstUse();
    bool DynQuietNow() const { return DynQuiet > 0 || DynScenePolluted; }
    // a pass that ends this long after the hand over holds the frame; one
    // that would end this long before it at the full scale does not
    s64 DynHeldUs = 1000, DynFreeUs = 1500, DynRoomUs = 16200;
    // the last eight dear scenes at the full scale, a bit each: held, and
    // handed over within DynRoomUs
    u8 DynHeldBits = 0, DynRoomBits = 0;
    int DynFreeRun = 0, DynNeedLeft = 0, DynStandRun = 0, DynQuiet = 0;
    // what to do with a scene that stays whole and heavy at the lower scale
    // once the camera stands (MELONDS_VK_DYNRES_UPWHOLE): 0 keep the lower
    // scale, 1 a cheap scene like any other (the plain way up), 2 up after
    // kDynStand of them by the hidden redraw. 0 is the default: Pokemon
    // White 2 walking with a 3 s stop every 4.4 s lost 0 to 1 vblanks in
    // 30 s that way, 2 to 10 with 2 (the hidden redraw holds the next frame
    // of a scene that is planned by the GPU's end, and the walk then starts
    // at the full scale again), 7 with the full scale throughout
    int DynUpMode = 0;
    bool DynNeedMet() const;
    bool DynHeldMet() const;
    // What the lower scale does to the OUTPUT of the frame behind a scene,
    // measured (the same rule on every display; MELONDS_VK_DYNRES_GAIN=1 or
    // 0 takes the answer as given, for comparisons). A frame that is not
    // held can still gain from the lower scale when its own output pass
    // gets shorter with the 3D layer; whether it does is a property of the
    // output path, and it is measured, not asked: the output's submission
    // is timed like the scene's (its GPU time from the later of its hand
    // over and the scene's end), smoothed over the dear scenes at either
    // scale. Until there is an answer the need of frames with room counts
    // everywhere; the first stretch at the lower scale gives it after
    // kDynGainScenes dear scenes: a gain when the output got shorter by an
    // eighth and by DynGainUs at least (measured: 1.4 to 3.5 ms shorter of
    // 4.8 to 6.9 where the display planes scale the picture, 0.1 to 0.2 ms
    // LONGER of 2.3 to 5.3 where the output is composed at the panel's
    // size). Without a gain the need of frames
    // with room does not count from then on (until the renderer's scale is
    // set again), such a frame is free like any other, and a need that came
    // from the room ends at once.
    int DynGainMode = -1;
    int DynGainState = 0;
    s64 DynFullOutUs = 0, DynLowOutUs = 0, DynGainUs = 500;
    int DynLowOutCount = 0;
    static constexpr int kDynGainScenes = 8;
    bool DynOutGains() const { return DynGainMode >= 0 ? DynGainMode != 0 : DynGainState >= 0; }
    // The need seen ahead (MELONDS_VK_DYNRES_AHEAD=0: not looked for). A
    // camera that stands in front of a heavy scene has the game draw a part
    // of it (Pokemon White 2 standing: 1678 of 3072 tiles, a pass of 10 ms
    // that ends about when the next frame is handed over). The same scene
    // with the camera moving is drawn whole: its pass is longer by the
    // tiles the standing scene left out, and ends that much later. Where
    // kDynNeedOf of the last eight such scenes say the whole scene would
    // hold its frame by DynAheadUs or more, the lower scale's images are
    // made while the camera stands and the walk goes down at its second
    // scene, not after a third of a second of held frames at the full
    // scale (four samples and ten scenes of image making: 3 to 5 lost
    // vblanks at the first walk). The samples at the lower scale check it
    // as they check any need; when they end it (the free exit), nothing is
    // seen ahead for kDynAheadOff frames.
    bool DynAhead = true;
    u8 DynAheadBits = 0;
    int DynAheadOff = 0;
    s64 DynAheadUs = 2000;
    static constexpr int kDynAheadOff = 3600;
    // The lower scale's images can be given back when no scene was drawn at
    // that scale for DynIdleFrames frames (MELONDS_VK_DYNRES_IDLE; 0, the
    // default: kept for good). Off because it buys nothing on the Mali
    // driver of the handhelds: the context's pages stay where they were
    // after the images are destroyed (Pokemon White 2 standing on the 1 GB
    // one: 29353 pages without the images, 33117 with them, 33153 fourteen
    // seconds after they were given back), and the walk that follows makes
    // them again while it runs at the full scale (3 to 4 more lost vblanks
    // on the RG DS, 2 on the other). Given back so, they are made again
    // when the camera next moves in front of a dear scene, not while it
    // stands (they would come back at once), again one step per scene.
    int DynIdleFrames = 0;
    u64 DynLowUsedFrame = 0;
    bool DynMakeOnMove = false;
    void DynFreeLow();
    // The first scene of a walk (MELONDS_VK_DYNRES_FIRST=0: drawn at the
    // full scale as before). Where the need was seen ahead and the lower
    // scale's images are there, the scene that first shows the camera
    // moving is built again at the lower scale before it is recorded: drawn
    // whole at the full scale it was the one frame of the walk that could
    // not hold its vblank, in a stretch planned by the standing frames.
    bool DynFirst = true;
    bool DynMovingNow(bool low) const;
    bool DynEarlyDown();
    // A heavy scene after a cut (MELONDS_VK_DYNRES_CUTDOWN=0: off). A cut
    // (a fade, black or white frames, the scenes kept or empty) takes the
    // scale back up, and the first dear scene behind it is drawn at the full
    // scale whatever it weighs: in Solatorobo's cuts into the robot's
    // cockpit (two screens of 5.2 and 7.9 screens of polygon area) that
    // first scene took 20 to 31 ms of GPU and lost its vblank on every
    // device, before any count could see it. The GPU time of a whole scene
    // at the full scale is measured per hundredth of a screen of polygon
    // area (DynFullPerFill, the dear whole scenes' samples, smoothed; 2.0 to
    // 2.6 ms per screen in Solatorobo's 4x stretches on both handhelds), so
    // the weight of a scene can be told before it is drawn. Within the first
    // kDynCutScenes frames of the first dear scene after kDynCutGap frames
    // without one, kDynCutAfterFade frames or less after both screens were
    // faded out all the way (master brightness at its end, to black or to
    // white: the cut itself; a scene left standing and drawn again now and
    // then is no cut), a scene whose area times that figure plus the full
    // scale's output (DynFullOutUs) comes to kDynCutOver10 tenths of the
    // display period or more is built at the lower scale before it is
    // recorded, one step, as the first scene of a walk is (DynEarlyDown()).
    // Lighter scenes after a cut keep the full scale as before; a scene that
    // went down so and would fit after all goes back up by the usual ways
    // (cheap scenes, the samples that say the full scale is free).
    bool DynCutDownOn = true;
    static constexpr int kDynCutGap = 8, kDynCutScenes = 4, kDynCutOver10 = 10, kDynPerFillMin = 16, kDynCutAfterFade = 30;
    // (microseconds per hundredth of a screen, times 1000; samples taken)
    s64 DynFullPerFill = 0;
    int DynPerFillSamples = 0;
    u64 DynCutStart = 0, DynCutHeavyFrame = 0, DynCutDowns = 0, DynFadedFrame = ~(u64)0;
    bool DynCutDown();
    // The figures of the last run of the game (WarmRecord(), "dynfill"): its
    // GPU time per hundredth of a screen and of the output behind a dear
    // scene at the full scale, for a cut before this run has samples of its
    // own (a fresh start: Phantom Hourglass' white Nintendo screen into the
    // ocean, the first 3D of the run, lost 4 to 5 vblanks at 4x on the Plus
    // before any count could see it). Only at the scale they were taken at
    // (a run that went down at once keeps few samples at the full scale:
    // Phantom Hourglass' ocean has about a dozen; from kDynSeedMin on the
    // smoothed figure is written)
    s64 DynSeedPerFill = 0, DynSeedOutUs = 0;
    int DynSeedScale = 0;
    static constexpr int kDynSeedMin = 4;
    // the GPU time a whole frame was predicted to take at the full scale
    // when the last cut went down (the frontend's composition, CutPredictedUs())
    s64 DynCutPredictedUs = 0;
public:
    void SeedDynFill(int scale, s64 perfill, s64 outus)
    {
        DynSeedScale = scale;
        DynSeedPerFill = perfill;
        DynSeedOutUs = outus;
    }
    u64 CutDowns() const { return DynCutDowns; }
    s64 CutPredictedUs() const { return DynCutPredictedUs; }
private:
    u64 DynEarly = 0, DynFreed = 0;
    bool DynAheadMet() const { return DynAhead && DynAheadOff <= 0 && __builtin_popcount(DynAheadBits) >= kDynNeedOf; }
    // the need in force came from held frames (not from the room alone)
    bool DynNeedHeld = false;

    // ---- a heavy scene the camera stands in front of (MELONDS_VK_DYNRES_STARVED) ----
    // The scene's rule leaves the full scale only for a moving camera. A
    // camera that stands in front of a scene drawn whole in every frame at
    // more than the GPU can do in a frame's time (Sonic Rush's result screen
    // after a special course: 1100 polygons over a backdrop whose texture
    // scrolls, 3.3 screens of fill, 15.8 ms of passes per frame on both
    // handhelds) loses a vblank every time the frames have slipped a whole
    // period: 1 to 4 a second on the RG DS, up to 2 on the Plus, for as
    // long as the screen is up. Nothing moves faster for the full scale
    // there; the picture stutters instead.
    // So the scenes of such a stretch (drawn whole at the full scale with a
    // fill at the mark, one after the other) are held against the display's
    // own period (SetDisplayPeriodUs(); without one the rule is off): the
    // time from the first of them to the last, less a period for every frame
    // between, is what the frames came late by. 1.6 periods of it
    // within the last kDynStarveRing scenes (two vblanks lost; a single
    // step of more than that is a stall, not a rate, and starts the count
    // over), with half or more of the timed scenes not free of the GPU
    // (their pass ended less than DynFreeUs before the next frame's output
    // was handed over, or after it: the lateness is the GPU's. In the
    // result screen 63 to 87 % are, 20 to 37 % held outright; a scene the
    // emulation is late with ends its pass milliseconds earlier) and
    // the camera standing in seven of eight, take the scale down as a held
    // walk does. The way back is the usual one: three light scenes in a row
    // (the screen after it), or the samples at the lower scale saying the
    // full scale would be free again, the latter not before
    // DynStarveHoldLen frames have passed, twice as many after every time
    // (600 to 10800): a scene near the mark does not go up and down.
    // MELONDS_VK_DYNRES_STARVED=0: off, =2: only where the output follows
    // the layer (the display planes scale it down, so the lower scale still
    // has more pixels than the panel shows), =3 (testing): every stretch of
    // kDynStarveMin such scenes counts as starved, display or not.
    int DynStarveMode = 1;
    static constexpr int kDynStarveRing = 256;
    static constexpr int kDynStarveMin = 32;
    // A stretch that is far over the GPU's frame time shows it sooner: from
    // kDynStarveFast scenes on, four vblanks lost among them (3.2 periods)
    // with three in four timed scenes not free of the GPU is enough (a scene
    // at 42 frames a second loses that in ten scenes; one that loses one or
    // two a second waits for the kDynStarveMin scenes as before)
    static constexpr int kDynStarveFast = 8;
    struct DynStarveStep
    {
        s64 Us = 0;
        u64 Frame = 0;
    };
    DynStarveStep DynStarveSteps[kDynStarveRing];
    int DynStarveCount = 0, DynStarveHead = 0;
    u32 DynStarveTimed = 0, DynStarveBound = 0, DynStarveMoving = 0;
    bool DynSceneStarve = false;
    int DynStarveHold = 0, DynStarveHoldLen = 600;
    u64 DynStarvedDowns = 0;
    void DynStarveReset();
    // ---- a level its 3D pass alone cannot hold (MELONDS_VK_DYNRES_OVER=0: off) ----
    // Far over the frame time (a high scale on a small GPU: 8x on the RG DS,
    // 35 ms of 3D pass a scene in Golden Sun's house with the camera
    // standing) the standing rule never gathers its stretch: frames three
    // vblanks apart count as stalls and start it over, and the GPU is too far
    // behind for most scenes to be timed. A level whose dear scenes took a
    // display period or more of 3D pass each, kDynNeedOf timed ones in a row,
    // cannot hold 60 there whatever the camera does: the scale goes down a
    // step on that, as on the standing rule's evidence (from the full scale
    // with its hold on the way back; from a middle level by its deep step,
    // not while the game captures). One step at a time as every rule. The
    // same house at 4x takes 11.5 ms on the RG DS: no scene of the benches
    // comes near it at 4x.
    bool DynOver = true;
    int DynOverRun[kDynMaxLevels] {};
    u64 DynOverDowns = 0;
    bool DynOverMet(int level) const
    {
        return DynOver && level >= 0 && level < kDynMaxLevels && DynOverRun[level] >= kDynNeedOf;
    }
    void DynOverReset()
    {
        for (int& r : DynOverRun)
            r = 0;
    }
    void DynStarveStepped(s64 now);
    bool DynStarved() const;
    // what the stretch's scenes came late by so far, in display periods
    double DynStarveLate() const;
    static constexpr int kDynRoomKeep = 900;

    // ---- the way back up by a try (MELONDS_VK_DYNRES_TRY=0: off) ----
    // The samples at the lower scale cannot say when the full scale would
    // fit again in a stretch that went down because its frames ran out of
    // time: the time between a pass's end and the next hand over follows
    // the frame planner, which starts every frame as late as the lower
    // scale's cost allows (Solatorobo's opening on the RG DS: -4.9 ms at 3x
    // in a part that loses two vblanks a second at 4x, -1.6 ms in the part
    // that runs 43). What the GPU tells reliably is how long a pass took.
    // The bar. Every time the scale goes down on evidence that the frames
    // are short of time (the standing rule; in capture frames, frames that
    // came late; a try that failed for that reason) the stretch's weight is
    // noted on both sides of the change: the pass of its dear scenes at the
    // full scale before, and of the first kDynTryMark at the lower scale
    // after (the heavier of every two in a row, since games with 3D on both
    // screens draw two scenes in turn; smoothed). The lightest such stretch
    // is the bar, one figure per scale: a scene of that weight is known not
    // to fit.
    // The try. A stretch that is at the lower scale for want of time
    // (armed) and whose pass has been seven tenths of the bar or less for
    // DynTryWait dear scenes in a row (60: one to two seconds) goes back to
    // (DynTryLight10; MELONDS_VK_DYNRES_TRYLIGHT=0: four fifths as before.
    // Of 56 such tries in Solatorobo on both handhelds the 26 that lasted
    // were at 0.44 to 0.69 of the bar and 13 of the 28 that failed at 0.70
    // to 0.77, two to eleven vblanks each; with the frame pacing settled
    // behind a step, the clouds' bar comes out higher and their own lighter
    // middle was tried at 0.71 to 0.78 and failed. No game outside it had a
    // try in 722 logs.)
    // the full scale, by the same hidden redraw as every way up, and with
    // the kept need dropped: the full scale has to show again that it is
    // short.
    // The watch. For kDynTryWatch frames after a try the frames are held
    // against the display's period as in the standing rule, but every
    // drawn scene counts, moving camera or not, and six scenes that came
    // two vblanks late with three in four of the timed ones not free of the
    // GPU are enough: a wrong try costs two to three vblanks, not eight.
    // Whatever takes the scale down in that time for want of frame time
    // ends the try as failed: the wait before the next one doubles (to
    // kDynTryWaitMax) and the bar comes down to this stretch's weight, so
    // the same scene is not tried again before it is a fifth lighter still.
    // A try that lasts the watch puts the wait back, and lifts the bar over
    // its stretch's weight where it lay under it.
    // The late try. The pass is not the whole frame (the output and the
    // captures cost by the screens' content), so a bar can be too low for
    // another kind of scene: an armed stretch is tried whatever its pass
    // after DynTryLateLen frames (a minute; doubled after every try that
    // failed, to three minutes; back to one after a try that lasted).
    // The standing try. A stretch that is down by the moving camera's rule
    // (not armed: nothing says the full scale is short where the camera
    // stands) is tried once no scene has shown the camera moving for
    // DynTryStandLen frames (10 s; doubled after a try that failed for want
    // of frame time, back after one that lasted; where a bar is known, only
    // a stretch lighter than it, or after the late try's time). Near the bar
    // (MELONDS_VK_DYNRES_TRYNEAR=0: as before): the tries by the clock alone,
    // the late one and the standing one past the late time, are only taken
    // for a stretch whose pass at the lower scale is at most kDynTryNear10
    // tenths of the bar. Over the bar by more than that the full scale is
    // not to be expected: in Solatorobo, on both handhelds, 30 such tries of
    // a stretch 1.4 to 4.1 times the bar (the deck, standing, at 3x: 9.8 to
    // 11.6 ms against 4.7 to 6.6) all failed and cost 2 to 4 vblanks each,
    // the one second dip the player sees; lighter tries (0.8 of the bar or
    // less) lasted in half the cases. Such a stretch is still tried once it
    // gets lighter. The need of the walk is
    // kept: a camera that moves again goes down at once as before, and
    // that is no failure. Shorter stops keep the lower scale as before
    // (see DynUpMode).
    // In a stretch of capture frames (CaptureAtAnyScale(): the lower scale
    // there costs a kept scene per capture and a second draw at every read
    // of one) the scale goes down only where the frame rate needs it:
    // on frames that came late (the standing rule's counts with every drawn
    // scene counted, moving camera or not: eight scenes four vblanks late,
    // or 32 scenes two; or held frames with a vblank lost among them), or,
    // at once, where a need is kept from an earlier stretch and this one is
    // as heavy as the bar at the full scale (four fifths of it or more: it
    // is known not to fit; not during a watch, where the frames decide).
    // The need seen ahead and the room of frames that are not held do not
    // count there.
    bool DynTry = true, DynTryNear = true;
    static constexpr int kDynTryNear10 = 12;
    // (the lighter try's limit in tenths of the bar, see the try)
    int DynTryLight10 = 7;
    u64 DynTryHeldOff = 0;
    static constexpr int kDynTryMark = 8;
    static constexpr int kDynTryCalm = 60;
    static constexpr int kDynTryWaitMax = 1920;
    static constexpr int kDynTryWatch = 600;
    static constexpr int kDynTryFast = 6;
    static constexpr int kDynTryLate = 3600;
    static constexpr int kDynTryLateMax = 10800;
    static constexpr int kDynTryStand = 600;
    u64 DynCapSeenFrame = ~(u64)0;
    // (a frame that captures at any scale came within the last few frames)
    bool DynInCaptures() const { return DynTry && ReuseCount.Frames - DynCapSeenFrame <= 3; }
    // (a frame that captured at any scale came within the last `frames`)
    bool DynCapturesWithin(u64 frames) const { return DynCapSeenFrame != ~(u64)0 && ReuseCount.Frames - DynCapSeenFrame <= frames; }
    // (scenes of every kind are held against the display's period)
    bool DynLateOfAll() const { return DynTryWatch > 0 || DynInCaptures(); }
    bool DynTryArmed = false, DynTryMarking = false, DynTryGo = false;
    // which try: 1 the lighter stretch, 2 the late one, 3 the standing one
    int DynTryGoKind = 0, DynTryKind = 0;
    // the bar at the lower and at the full scale, and this stretch's weight
    // at either
    s64 DynTryBarUs = 0, DynTryBarFullUs = 0;
    s64 DynTryPassUs = 0, DynTryPrevUs = 0, DynTryFullUs = 0, DynTryFullPrevUs = 0;
    int DynTrySamples = 0, DynTryFullSamples = 0, DynTryRun = 0, DynTryWait = kDynTryCalm;
    int DynTryWatch = 0, DynTryLate = 0, DynTryLateLen = kDynTryLate, DynTryStandLen = kDynTryStand;
    u64 DynTryMovedFrame = 0;
    u64 DynTryUps[4] {}, DynTryFails = 0, DynTryDowns = 0, DynTryKeptDowns = 0;
    void DynTryReset();
    // (this stretch at the full scale is as heavy as one known not to fit)
    bool DynTryHeavy() const
    {
        return DynTryBarFullUs > 0 && DynTryFullSamples >= 3 && DynTryFullUs * 10 >= DynTryBarFullUs * 8;
    }
    // the scale went down (armed: for want of frame time or by what is
    // known of it; evidence: the frames showed it now) / came up / the
    // watch ran out
    void DynTryWentDown(bool armed, bool evidence);
    void DynTryWentUp();
    void DynTryLasted();

    // ---- the deep step (MELONDS_VK_DYNRES_DEEP=0: off) ----
    // Where the frames are still short of time at the lower scale, the
    // scale goes down one step more (DynLevel[2], the next level of the
    // chain under the lower scale, not under 2x: from 4x on): a safety net.
    // Where the chain has more levels (from 5x on) the deep step repeats
    // below that one, one level at a time, each by the same rules between
    // the level it leaves and the one under it (a DynDeepStep per pair of
    // levels, below): 8x goes on from 4x to 3x and 2x only on evidence
    // gathered at 4x and then at 3x, and comes back up the same way, one
    // level per try. Solatorobo's opening on the
    // Plus, before the capture screen there became a plain read of its
    // layer: 54 to 56 frames a second in the clouds at 3x, 60 at 2x; with
    // that read 3x holds them and the deep step stays out. The deep step's
    // images are a third set,
    // made the way the lower scale's are (DynMakeLow()), once the frames at
    // the lower scale have lost their first vblank.
    // The way down. Only from the lower scale, and only on evidence of the
    // same kind the standing rule takes at the full scale: every scene drawn
    // at the lower scale is held against the display's period (the same
    // count, DynStarveStepped()), with three in four of the timed ones not
    // free of the GPU, and the frames came late at a rate the lower scale
    // cannot be said to sustain (DynDeepStarved()): four vblanks or more at
    // four a second or more (kDynDeepFastRate scenes per vblank: the clouds
    // of Solatorobo's opening on the Plus at 3x, as they were), or one a
    // second over the whole count of kDynStarveRing
    // scenes (about four seconds). A scene the emulation is late with ends
    // its pass early and does not count; a few vblanks in a row and then
    // none (the deck of the same game at 3x: three in three and a half
    // seconds, then minutes without one) keep the lower scale. Nor while the
    // game makes display captures (one came in the last kDynDeepCapQuiet
    // frames, or a capture frame holds the full scale): a frame that captures
    // can need the full scale at once (RequireFullScale()), and from the deep
    // step that would be two steps in one frame.
    // Never two steps at once. The full scale and the deep step's are always
    // at least one scene at the lower scale apart, whatever leads there (the
    // scene's rule, the standing rule, the kept need, the tries, a scene
    // cut, a still picture drawn again, a reset or a state load): from the
    // full scale the way down goes to the lower scale, and only the evidence
    // gathered there leads further; from the deep step every way up goes
    // to the lower scale, and the full scale follows by the lower scale's
    // own rules. A capture frame at the deep step takes the next scene up
    // to the lower scale. The one exception left is a capture frame that
    // has to be at the full scale for its bytes while the deep step is on
    // show, which the rule above keeps out; the frames shown are counted
    // ("shown scale changes", "two steps" in the deep step's log line;
    // MELONDS_VK_DYNRES_STATS=2 logs every change of the scale on show).
    // The way up. Cheap scenes and the samples that say the full scale
    // would be free lead to the lower scale. To the
    // lower scale by a try, as from the lower scale to the full one: the
    // bar is the 3D pass of the lightest stretch that went down to the deep
    // step on evidence (at the deep step's scale and at the lower one); a
    // stretch whose pass at the deep step is four fifths of the bar or less
    // for the step's Wait dear scenes in a row is tried at the lower scale,
    // and any stretch after its LateLen frames at the deep step. The watch:
    // for kDynTryWatch frames the scenes at the lower scale are held against
    // the period, and six scenes that came two vblanks late with three in
    // four bound by the GPU take it back down: the wait and the late time
    // double (to kDynTryWaitMax and kDynTryLateMax) and the bar comes down to
    // this stretch. A try that lasts puts both back and lifts the bar over
    // its stretch. No try to the full scale leaves the deep step: that
    // goes by the lower scale's own tries.
    // The output follows the deep step as it follows the lower scale where
    // the display planes scale the screens (VKRenderer::
    // SetOutputFollowsLayer()), but never smaller than the panels
    // (SetOutputLeast()): the planes only ever shrink it, so the RG DS stays
    // at 768x576 per screen under a 2x layer. Where the output is composed
    // at the renderer's scale (the Plus) the 2x layer is sampled into it by
    // nearest, each texel two by two panel pixels.
    bool DynDeep = true, DynAlwaysDeep = false;
    // (testing, MELONDS_VK_DYNRES_DEEP=eager: every stretch at the lower
    // scale that the standing rule counts goes on to the deep step, captures
    // or not, so that every way into and out of it is taken often)
    bool DynDeepEager = false;
    // (testing, MELONDS_VK_DYNRES_CYCLE=N: the scale walks from the full
    // one to the lower one, the deep step's and the lower one again, every
    // N drawn scenes, all images made at start-up)
    int DynCycle = 0;
    // (frames without a display capture before the deep step may be taken)
    static constexpr int kDynDeepCapQuiet = 600;
    // (scenes per vblank lost: the fast rate and the steady one)
    static constexpr double kDynDeepFastRate = 15.0, kDynDeepRate = 60.0;
    // the scale of the picture shown by the last frame, its changes, and
    // those of two steps at once (from the full scale to the deep step's,
    // and back), see DynOutputSubmitted()
    int DynShownScale = 0;
    u64 DynShownChanges = 0, DynShownSkipsDown = 0, DynShownSkipsUp = 0;
    // (the reason of a way from the deep step straight to the full scale in
    // this frame, Why_*, and the count of those per reason)
    int DynJumpWhy = 0;
    u64 DynJumpWhyCount[Why_Count] {};
    // one step up / down from a scale (along the chain)
    int DynStepUp(int scale) const
    {
        const int i = DynSetOf(scale);
        return i > 0 ? DynLevel[i - 1] : FullScale;
    }
    int DynStepDown(int scale) const
    {
        const int i = DynSetOf(scale);
        return i + 1 < DynLevels ? DynLevel[i + 1] : i > 0 ? DynLevel[i] : LowScale;
    }
    // the scale of the scenes DynStarveSteps holds (a change starts it over)
    int DynStarveScale = 0;
    // A deep step between two levels of the chain: DynDeepAt[p] is the one
    // from DynLevel[p - 1] (its "middle" level: the lower scale for p = 2)
    // down to DynLevel[p], p from 2. Its bar at its lower level and at the
    // middle one, the stretch's weight at either (as the try's figures),
    // its try's wait, watch and late count
    struct DynDeepStep
    {
        s64 BarUs = 0, BarMidUs = 0;
        s64 PassUs = 0, PrevUs = 0, MidUs = 0, MidPrevUs = 0;
        int Samples = 0, MidSamples = 0, Run = 0, Wait = kDynTryCalm;
        int Watch = 0, Late = 0, LateLen = kDynTryLate;
        bool Marking = false;
        // which try: 1 the lighter stretch, 2 the late one
        int Kind = 0;
    };
    DynDeepStep DynDeepAt[kDynMaxLevels];
    // the frames at the step's middle level are short of time by the GPU
    bool DynDeepStarved(int p) const;
    // (the try decided in this scene, and its kind)
    bool DynDeepGo = false;
    int DynDeepGoKind = 0;
    u64 DynDeepDowns = 0, DynDeepUps = 0, DynDeepFails = 0, DynDeepLasts = 0;
    void DynDeepReset();
    // down by step p (from its middle level), back up to its middle level
    // (trying: by a try), its watch ran out
    void DynDeepWentDown(int p);
    void DynDeepWentUp(int p, bool trying);
    void DynDeepLasted(int p);
    // the build arrived at step p's middle level: its weight there is
    // timed afresh
    void DynDeepMidStart(int p)
    {
        if (p < 2 || p >= kDynMaxLevels)
            return;
        DynDeepAt[p].MidUs = DynDeepAt[p].MidPrevUs = 0;
        DynDeepAt[p].MidSamples = 0;
    }
    // the 3D pass of a dear scene at the full scale and at the lower one
    // (the GPU's time from its start to its end, smoothed)
    s64 DynFullPassUs = 0, DynLowPassUs = 0;
    // the last sample read, for the per scene log
    s64 DynLastGapUs = 0, DynLastPassUs = 0;
    struct
    {
        u64 Full = 0, Held = 0, Low = 0, Free = 0;
        s64 FullGapUs = 0, LowGapUs = 0, FullPassUs = 0, LowPassUs = 0;
    } DynNeedCount;
    // The lower scale's images are made when the need first shows (they are
    // 11 MB at 3x and most games never get there): behind the scenes'
    // submissions, on the thread that recorded them, an image or one first
    // use per scene, and the scale only goes down once all of that is done. MELONDS_VK_DYNRES_LAZY=0: at start-up, as before
    // (always so with MELONDS_VK_DYNRES_NEED=0 and MELONDS_VK_DYNRES=low)
    // (DynMakeSet: the set being made, 1 the lower scale's, 2 and on the
    // deep step's levels, which are made in order, each once the frames at
    // the level above it have lost their first vblank)
    bool DynLazy = true, DynLowMade = false, DynMakeWanted = false, DynMakeFailed = false;
    // (per level of the chain from 2 on)
    bool DynDeepMade[kDynMaxLevels] {}, DynDeepFailed[kDynMaxLevels] {};
    // ... and without waiting for the need, the same way (an image or a
    // first use behind each scene's submission), the lower scale's set and
    // then the deep step's, from the end of the quiet period's floor on:
    // nothing is added before the first frame nor to the load's own frames,
    // and a heavy scene right behind a start or a state load (Solatorobo's
    // clouds) goes down as soon as the samples say so instead of ten scenes
    // later at 4x. The scenes the making runs behind are left out like the
    // other first uses (DynScenePolluted). 11 MB at 3x and 5 MB at 2x for
    // every 3D game, given back only with MELONDS_VK_DYNRES_IDLE.
    // MELONDS_VK_DYNRES_EARLY=0: when the need shows, as before
    bool DynMakeEarly = true;
    // The first step down after a load (DynLoadStep). The deep step's set is
    // made early only once kDynQuiet frames have passed since a reset
    // (DynLoadLeft): its first uses leave out the scenes they run behind, and
    // the stretch of heavy scenes that decides the first step down after a
    // load starts again behind every one of them (Solatorobo's clouds: made
    // behind frames 24 to 32, the stretch from frame 34, 3x at 39). The deep
    // step needs the lower scale first anyway, and the need for its set is
    // still met at once (DynWantSet() from the rules). And the warm passes
    // of the making count as first uses (DynLookForFirstUse()): they add 1 to
    // 2 ms of GPU behind a scene, and four such scenes in a row read as held
    // frames (Golden Sun's walk state on the Plus: a need from frame 35 while
    // nobody walked, 3x at 47). With the capture side of it
    // (VKRenderer::CapLoadQuiet) Solatorobo's clouds go to 3x at frame 33 to
    // 37 instead of 39-40, the first frame the lower scale's images (made by
    // frame 22) and four clean held scenes behind them allow.
    // MELONDS_VK_DYNRES_LOADSTEP=0: all three as before
    bool DynLoadStep = true;
    int DynMakeSet = 1;
    // (made, or failed and not to be tried again)
    bool DynSetDone(int set) const
    {
        return set == 1 ? DynLowMade || DynMakeFailed
                        : set >= 2 && set < kDynMaxLevels && (DynDeepMade[set] || DynDeepFailed[set]);
    }
    // the set exists (made and warmed)
    bool DynSetMade(int set) const
    {
        return set == 1 ? DynLowMade : set >= 2 && set < kDynMaxLevels && DynDeepMade[set];
    }
    u64 DynMakeUs = 0, DynMakeMaxUs = 0;
    int DynWarmNext = 0;
    void DynMakeLow();
    void DynWantSet(int set);
    bool DynCreateLowSet(int set);
    void SceneSubmit(bool recorded, bool whole);
    void ReadBackColor(std::vector<u8>& out);
    void LogReuseStats();

    bool CreateLayouts();
    bool CreatePipelines();
    void DestroyScaledImages();
    void DestroyAll();
};
}
