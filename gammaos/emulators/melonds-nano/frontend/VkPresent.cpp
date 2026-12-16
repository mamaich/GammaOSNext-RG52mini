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

#include "VkPresent.h"

#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <array>
#include <numeric>

#include <drm/drm_fourcc.h>

#include "GPU_Vulkan.h"
#include "MenuGfx.h"
#include "PanelColour.h"
#include "PipelineCacheFile.h"
#include "ScreenFx.h"
#include "ScreenFxTile.h"

namespace MelonNano
{

using namespace melonDS;
using namespace melonDS::Vulkan;

static const u32 kScreenVS_spv[] =
#include "frontend_shaders/ScreenVS.spv.inc"
;
static const u32 kScreenFS_spv[] =
#include "frontend_shaders/ScreenFS.spv.inc"
;
static const u32 kScreenFxFS_spv[] =
#include "frontend_shaders/ScreenFxFS.spv.inc"
;
// (the two copy shaders with the panel's colour matrix, shaders/PanelColour.glsl)
static const u32 kScreenColourFS_spv[] =
#include "frontend_shaders/ScreenFS_Colour.spv.inc"
;
static const u32 kScreenFxColourFS_spv[] =
#include "frontend_shaders/ScreenFxFS_Colour.spv.inc"
;

// The panels' colour matrices for one pass into a scanout image (PanelColour.h), put
// together on the emulation thread and used when the pass is recorded. Set is null while
// every matrix is the identity: the pass is then recorded exactly as without this
struct VkPresent::ColourPass
{
    VkDescriptorSet Set = VK_NULL_HANDLE;
    u32 Offset[2] {};           // panel i's matrix in the uniform data (the set's dynamic offset)
    // panel i's own matrix is the identity (the other panel's is not): its draws keep the
    // pipeline without the matrix, so only a corrected panel pays for the correction
    bool Plain[2] {};
    // black is not black on panel i (a matrix with an offset, a raised brightness):
    // the border around its screen is filled with what black comes out as
    bool Lit[2] {};
    float Black[2][3] {};
    // the overlay's boxes: the panel they are on (the DS top screen's), and of the
    // pipelines among them the ones with the matrix, each with the set's place in its layout
    int BoxPanel = 0;
    int Boxes = 0;
    struct
    {
        VkPipeline Pipeline;
        u32 SetIndex;
    } Box[4] {};
};

namespace
{

struct ScreenParams
{
    float SrcSize[2];
    float DstSize[2];
    s32 Layer;
    s32 Rotate180;
    s32 Frame;
    s32 Pad;
};

bool IsAfbc(uint64_t m)
{
    return (m >> 56) == DRM_FORMAT_MOD_VENDOR_ARM;
}

struct PanelPush
{
    VkViewport Vp;
    VkRect2D Scissor;
    VkDescriptorSet Set;
    ScreenParams Pc;
    int Panel;
};

using OverlayQuad = VKRenderer::PanelOverlayQuad;
using OverlayList = std::array<OverlayQuad, VKRenderer::kOverlaySlots>;
using ColourPass = VkPresent::ColourPass;

// ---- the panels' colour matrices in a pass (nothing of it recorded while cp.Set is null) ----

// panel `panel`'s matrix for the draws that follow, at the set's place in `layout`
void RecordColour(VkCommandBuffer cmd, VkPipelineLayout layout, u32 setIndex, const ColourPass& cp, int panel)
{
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, setIndex, 1, &cp.Set, 1, &cp.Offset[panel]);
}

// a panel's part just cleared to black, in the colour black has on that panel
void RecordGround(VkCommandBuffer cmd, const ColourPass& cp, int panel, const VkRect2D& part)
{
    if (!cp.Set || !cp.Lit[panel])
        return;
    VkClearAttachment att {};
    att.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    att.colorAttachment = 0;
    att.clearValue.color = {{cp.Black[panel][0], cp.Black[panel][1], cp.Black[panel][2], 1.0f}};
    VkClearRect rect {part, 0, 1};
    vkCmdClearAttachments(cmd, 1, &att, 1, &rect);
}

// The boxes' pipelines with the matrix in place of their own (PanelColour::VariantOf(): made
// by their parts the first time, hence on the emulation thread, before the pass is recorded)
void TakeBoxColour(OverlayQuad* q, int n, ColourPass& cp, int panel)
{
    if (!cp.Set || cp.Plain[panel == 1 ? 1 : 0])
        return;
    cp.BoxPanel = panel;
    for (int i = 0; i < n; i++)
    {
        const PanelColour::Variant* v = PanelColour::VariantOf(q[i].Pipeline);
        if (!v)
            continue;
        q[i].Pipeline = v->Pipeline;
        q[i].Layout = v->Layout;
        int k = 0;
        while (k < cp.Boxes && cp.Box[k].Pipeline != v->Pipeline)
            k++;
        if (k == cp.Boxes && cp.Boxes < (int)(sizeof(cp.Box) / sizeof(cp.Box[0])))
            cp.Box[cp.Boxes++] = {v->Pipeline, v->SetIndex};
    }
}

// the overlay's boxes over a pass's picture: VKRenderer::RecordPanelOverlays(), and with
// the matrices in force the same draws with their panel's matrix bound for each box
void RecordBoxes(VkCommandBuffer cmd, const OverlayQuad* q, int n, const ColourPass& cp)
{
    if (!cp.Set || !cp.Boxes)
    {
        VKRenderer::RecordPanelOverlays(cmd, q, n);
        return;
    }
    VkPipeline bound = VK_NULL_HANDLE;
    for (int i = 0; i < n; i++)
    {
        const OverlayQuad& b = q[i];
        if (b.Pipeline != bound)
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, b.Pipeline);
            bound = b.Pipeline;
        }
        vkCmdSetViewport(cmd, 0, 1, &b.Vp);
        vkCmdSetScissor(cmd, 0, 1, &b.Clip);
        if (b.Set)
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, b.Layout, 0, 1, &b.Set, 0, nullptr);
        for (int k = 0; k < cp.Boxes; k++)
            if (cp.Box[k].Pipeline == b.Pipeline)
                RecordColour(cmd, b.Layout, cp.Box[k].SetIndex, cp, cp.BoxPanel);
        if (b.PushBytes)
            vkCmdPushConstants(cmd, b.Layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, b.PushBytes,
                               b.Push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
}

// the copy pass into a scanout image: acquire, the panels' draws (none for
// the warm-up), the overlay's boxes over them, release to the display engine
void RecordScreenPass(VkCommandBuffer cmd, VkImage image, VkImageView view, u32 w, u32 h, u32 family,
                      const PanelPush* pushes, int npush, VkPipeline pipeline, VkPipelineLayout layout,
                      const OverlayQuad* quads = nullptr, int nquads = 0, const ColourPass& colour = ColourPass {},
                      VkPipeline colourPipeline = VK_NULL_HANDLE, VkPipelineLayout colourLayout = VK_NULL_HANDLE)
{
    // the previous contents are discarded: no ownership transfer back from the display
    VkImageMemoryBarrier2 acq {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    acq.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    acq.srcAccessMask = 0;
    acq.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    acq.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    acq.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    acq.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    acq.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    acq.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    acq.image = image;
    acq.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &acq;
    vkCmdPipelineBarrier2(cmd, &dep);

    VkRenderingAttachmentInfo color {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;     // black borders when the panel is not 4:3
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    VkRenderingInfo ri {VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {w, h}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &color;
    vkCmdBeginRendering(cmd, &ri);

    if (npush)
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkPipelineLayout plainLayout = layout;
    for (int i = 0; i < npush; i++)
    {
        const PanelPush& pp = pushes[i];
        vkCmdSetViewport(cmd, 0, 1, &pp.Vp);
        vkCmdSetScissor(cmd, 0, 1, &pp.Scissor);
        if (colour.Set) [[unlikely]]
        {
            // (a panel with a matrix of its own: the pipeline with it, for this panel's draw)
            const bool own = !colour.Plain[pp.Panel];
            layout = own ? colourLayout : plainLayout;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, own ? colourPipeline : pipeline);
            // (the panel's part is the scissor: its border, then its matrix for the screen)
            RecordGround(cmd, colour, pp.Panel, pp.Scissor);
            if (own)
                RecordColour(cmd, layout, 1, colour, pp.Panel);
        }
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &pp.Set, 0, nullptr);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(pp.Pc), &pp.Pc);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    // (the boxes over the finished picture, in the same pass)
    RecordBoxes(cmd, quads, nquads, colour);
    vkCmdEndRendering(cmd);

    // hand the image to the display engine
    VkImageMemoryBarrier2 rel {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    rel.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    rel.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    rel.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
    rel.dstAccessMask = 0;
    rel.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    rel.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    rel.srcQueueFamilyIndex = family;
    rel.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
    rel.image = image;
    rel.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    dep.pImageMemoryBarriers = &rel;
    vkCmdPipelineBarrier2(cmd, &dep);
}

}

// ScreenFxFS's push constants (the first 32 bytes are ScreenParams)
struct VkPresent::FxParams
{
    float SrcSize[2];
    float DstSize[2];
    s32 Layer;
    s32 Rotate180;
    s32 Frame;
    s32 Code;           // the effect | the factor's mode << 8
    float Map[4];       // image texels to the normalised coordinate: scale, offset
    s32 Origins[4];     // zw: the screen's viewport (top left, in the target)
    float Gain[4];      // the one factor (mode 1), the tile's layer (mode 2)
    float TileMap[4];   // the tile coordinate from the fragment's: scale, offset
    float Grid[4];      // the grid (ScreenFxSample.glsl FxGrid()), image texels per grid texel
};
static_assert(sizeof(VkPresent::FxParams) == 112, "ScreenFxFS push constants");
static_assert(sizeof(VkPresent::FxParams) <= 128, "push constants beyond what every device takes");

namespace
{

using FxParams = VkPresent::FxParams;

struct FxDraw
{
    VkRect2D Area;      // the rectangle drawn: a panel's whole part (cleared black first) or rows of its screen
    VkViewport Vp;
    VkDescriptorSet Set;
    FxParams Pc;
    bool Load;          // the rest of the area as the image holds it
    // RectsOnly: the effect drawn over these rectangles of the pass's list only
    // (perhaps none); else over the whole area
    bool RectsOnly;
    u8 RectFirst, RectCount;
    // then these of the overlay's boxes, in the same pass
    u8 QuadFirst, QuadCount;
    u8 Panel;           // the panel it is on (its colour matrix)
    // The pass the draw is made in (PlanFxPasses()): Pass is its render area,
    // the draw's Area grown to the driver's render area grid; Joined, the draw
    // goes into the pass the one before it began; After, the pass reads what
    // an earlier pass of this list wrote (its area meets theirs)
    VkRect2D Pass;
    bool Joined, After;
};
// a panel's whole part, or up to this many bands of rows of its screen, and
// the groups of rectangles under the overlay's boxes drawn again (each group
// one pass over the rectangle around it: VkPresent::Slot::OvRect)
constexpr int kFxBands = 6;
constexpr int kFxRestore = 2 * VKRenderer::kOverlaySlots;
constexpr int kFxDraws = 2 * kFxBands + kFxRestore;
// (a rectangle split by the bands around it: up to kFxBands + 1 pieces)
constexpr int kFxPieces = 4 * kFxRestore;
struct FxRects
{
    VkRect2D R[kFxPieces];
};

bool Meets(const VkRect2D& a, const VkRect2D& b)
{
    return a.offset.x < b.offset.x + (s32)b.extent.width && b.offset.x < a.offset.x + (s32)a.extent.width &&
           a.offset.y < b.offset.y + (s32)b.extent.height && b.offset.y < a.offset.y + (s32)a.extent.height;
}

// The passes of the copy pass's draws. A tiling GPU stores a pass's render
// area from its tile memory straight only when the area lies on the driver's
// render area grid (Context::AreaGranularity); off it, Turnip on the Adreno
// 722 takes a slower store that with GMEM rendering leaves wrong pixels in
// the first four rows of every bin row below the first (lines across the top
// panel turned a quarter, whose part is 1080 pixels wide). So every pass
// covers its draw's area grown to that grid (within the image): a draw that
// loads (Load) keeps what the larger area takes in besides its own as the
// image holds it; the whole parts (cleared black first) come with an image
// whose old contents are gone anyway (it comes in undefined), and the black
// reaches only pixels outside every part, which no plane scans. Parts whose
// grown areas would reach into another part share one pass over the grown
// area around them all, cleared once; so do draws that load and follow one
// another when their grown areas meet. The draws' own areas stay the
// scissors and their order is kept, so the pixels each draw writes are the
// same as before
void PlanFxPasses(FxDraw* draws, int n, const Vulkan::Context& ctx, u32 w, u32 h)
{
    int first = 0;
    while (first < n)
    {
        FxDraw& d = draws[first];
        d.Joined = false;
        d.After = false;
        d.Pass = AlignRenderArea(ctx, d.Area, w, h);
        int last = first + 1;
        if (!d.Load)
        {
            // the run of whole parts (they come first and together)
            while (last < n && !draws[last].Load)
                last++;
            bool apart = true;
            for (int a = first; a < last && apart; a++)
                for (int b = first; b < last && apart; b++)
                    if (a != b && Meets(AlignRenderArea(ctx, draws[a].Area, w, h), draws[b].Area))
                        apart = false;
            if (apart)
            {
                for (int a = first + 1; a < last; a++)
                {
                    draws[a].Joined = false;
                    draws[a].After = false;
                    draws[a].Pass = AlignRenderArea(ctx, draws[a].Area, w, h);
                }
            }
            else
            {
                s32 x0 = d.Area.offset.x, y0 = d.Area.offset.y;
                s32 x1 = x0 + (s32)d.Area.extent.width, y1 = y0 + (s32)d.Area.extent.height;
                for (int a = first + 1; a < last; a++)
                {
                    const VkRect2D& r = draws[a].Area;
                    x0 = std::min(x0, r.offset.x);
                    y0 = std::min(y0, r.offset.y);
                    x1 = std::max(x1, r.offset.x + (s32)r.extent.width);
                    y1 = std::max(y1, r.offset.y + (s32)r.extent.height);
                    draws[a].Joined = true;
                    draws[a].After = false;
                }
                d.Pass = AlignRenderArea(ctx, {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}}, w, h);
                for (int a = first + 1; a < last; a++)
                    draws[a].Pass = d.Pass;
            }
        }
        else
        {
            // Draws that load, one after another, whose grown areas meet: one
            // pass over the grown area around them (bands next to each other
            // meet once grown), so no pass has to wait for the store of the
            // one before it
            VkRect2D box = d.Pass;
            while (last < n && draws[last].Load)
            {
                const VkRect2D next = AlignRenderArea(ctx, draws[last].Area, w, h);
                if (!Meets(box, next))
                    break;
                const s32 x0 = std::min(box.offset.x, next.offset.x), y0 = std::min(box.offset.y, next.offset.y);
                const s32 x1 = std::max(box.offset.x + (s32)box.extent.width, next.offset.x + (s32)next.extent.width);
                const s32 y1 = std::max(box.offset.y + (s32)box.extent.height, next.offset.y + (s32)next.extent.height);
                box = {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}};
                draws[last].Joined = true;
                draws[last].After = false;
                last++;
            }
            for (int a = first; a < last; a++)
                draws[a].Pass = box;
            // (a pass that meets an earlier one all the same: the barrier between, RecordFxPass())
            for (int a = 0; a < first && !d.After; a++)
                d.After = Meets(box, draws[a].Pass);
        }
        first = last;
    }
}

// the copy pass with an LCD effect: a pass over each panel's part only (with
// the planes scaling, the part at the panel's own size), or over the rows of
// it that changed (the image comes back from the display with its contents)
void RecordFxPass(VkCommandBuffer cmd, VkImage image, VkImageView view, u32 family, const FxDraw* draws, int n,
                  bool keep, VkPipeline pipeline, VkPipelineLayout layout, const FxRects& rects, const OverlayQuad* quads,
                  const ColourPass& colour, VkPipeline colourPipeline, VkPipelineLayout colourLayout)
{
    const VkPipeline plainPipeline = pipeline;
    const VkPipelineLayout plainLayout = layout;
    VkImageMemoryBarrier2 acq {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    acq.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    acq.srcAccessMask = 0;
    acq.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    acq.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    acq.oldLayout = keep ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
    acq.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    acq.srcQueueFamilyIndex = keep ? VK_QUEUE_FAMILY_FOREIGN_EXT : VK_QUEUE_FAMILY_IGNORED;
    acq.dstQueueFamilyIndex = keep ? family : VK_QUEUE_FAMILY_IGNORED;
    acq.image = image;
    acq.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &acq;
    vkCmdPipelineBarrier2(cmd, &dep);

    bool open = false;
    for (int i = 0; i < n; i++)
    {
        const FxDraw& d = draws[i];
        if (!d.Joined || !open)
        {
            if (open)
                vkCmdEndRendering(cmd);
            if (d.After)
            {
                // (the pass loads pixels an earlier one of this list stored)
                VkImageMemoryBarrier2 wr {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
                wr.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                wr.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                wr.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                wr.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                wr.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                wr.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                wr.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                wr.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                wr.image = image;
                wr.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                VkDependencyInfo wdep {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                wdep.imageMemoryBarrierCount = 1;
                wdep.pImageMemoryBarriers = &wr;
                vkCmdPipelineBarrier2(cmd, &wdep);
            }
            VkRenderingAttachmentInfo color {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            color.imageView = view;
            color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            // black borders when the panel is not 4:3 (a whole part)
            color.loadOp = d.Load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
            color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            color.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
            VkRenderingInfo ri {VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = d.Pass;
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &color;
            vkCmdBeginRendering(cmd, &ri);
            open = true;
        }
        // (a panel with a matrix of its own: the pipeline with it, for this panel's draws)
        const bool own = colour.Set && !colour.Plain[d.Panel];
        if (colour.Set) [[unlikely]]
        {
            pipeline = own ? colourPipeline : plainPipeline;
            layout = own ? colourLayout : plainLayout;
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdSetViewport(cmd, 0, 1, &d.Vp);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &d.Set, 0, nullptr);
        if (colour.Set) [[unlikely]]
        {
            // (a whole part comes cleared to black: its border as the panel shows black)
            if (!d.Load)
                RecordGround(cmd, colour, d.Panel, d.Area);
            if (own)
                RecordColour(cmd, layout, 1, colour, d.Panel);
        }
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(d.Pc), &d.Pc);
        if (!d.RectsOnly)
        {
            vkCmdSetScissor(cmd, 0, 1, &d.Area);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }
        for (int r = d.RectFirst; r < d.RectFirst + d.RectCount; r++)
        {
            vkCmdSetScissor(cmd, 0, 1, &rects.R[r]);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }
        // the overlay's boxes over the effect's picture, in the same pass
        if (d.QuadCount)
            RecordBoxes(cmd, quads + d.QuadFirst, d.QuadCount, colour);
    }
    if (open)
        vkCmdEndRendering(cmd);

    VkImageMemoryBarrier2 rel {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    rel.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    rel.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    rel.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
    rel.dstAccessMask = 0;
    rel.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    rel.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    rel.srcQueueFamilyIndex = family;
    rel.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
    rel.image = image;
    rel.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    dep.pImageMemoryBarriers = &rel;
    vkCmdPipelineBarrier2(cmd, &dep);
}

bool WritePpm(const std::string& path, const u8* rgba, u32 w, u32 h, bool turn)
{
    FILE* f = fopen(path.c_str(), "wb");
    if (!f)
        return false;
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    std::vector<u8> row((size_t)w * 3);
    for (u32 y = 0; y < h; y++)
    {
        // (a panel mounted upside down: its scan order turned back to what the player sees)
        const u32 sy = turn ? h - 1 - y : y;
        for (u32 x = 0; x < w; x++)
        {
            const u32 sx = turn ? w - 1 - x : x;
            const u8* px = rgba + ((size_t)sy * w + sx) * 4;
            row[x * 3 + 0] = px[0];
            row[x * 3 + 1] = px[1];
            row[x * 3 + 2] = px[2];
        }
        fwrite(row.data(), 1, row.size(), f);
    }
    return fclose(f) == 0;
}

bool ReadFile(const std::string& path, std::vector<u32>& out)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0 || (len & 3))
    {
        fclose(f);
        return false;
    }
    out.resize(len / 4);
    bool ok = fread(out.data(), 1, len, f) == (size_t)len;
    fclose(f);
    return ok && out[0] == 0x07230203;
}

}

std::vector<const char*> VkPresent::DeviceExtensions()
{
    return {
        VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
        VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
        VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
        VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
    };
}

bool VkPresent::Init(Context& ctx, PFN_vkGetInstanceProcAddr gipa, DrmScanout& drm, int numSlots,
                     const std::string& screenShaderPath, uint64_t forceModifier)
{
    Ctx = &ctx;
    Drm = &drm;
    // an output stage on the panel's pixels never gets a scaled plane
    // (see OutputUsesPanelPixels())
    if (drm.PlanesScale() && OutputUsesPanelPixels(screenShaderPath))
    {
        fprintf(stderr, "vk: an output shader is set: images of the panel size, the present pass downscales\n");
        drm.SetScanSize(0, 0);
    }
    Width = drm.BufferWidth();
    Height = drm.BufferHeight();
    {
        // (tests: scanout images the GPU can read back, ShotScanout())
        const char* env = getenv("MELONDS_NANO_SHOT_SCANOUT");
        ScanoutReadable = env && env[0] == '1';
        if (ScanoutReadable)
            fprintf(stderr, "vk: MELONDS_NANO_SHOT_SCANOUT=1, the scanout images are made readable\n");
    }

    pGetMemoryFd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(ctx.Device, "vkGetMemoryFdKHR");
    pGetMemoryFdProps = (PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(ctx.Device, "vkGetMemoryFdPropertiesKHR");
    pGetSemaphoreFd = (PFN_vkGetSemaphoreFdKHR)vkGetDeviceProcAddr(ctx.Device, "vkGetSemaphoreFdKHR");
    pGetImageModifier = (PFN_vkGetImageDrmFormatModifierPropertiesEXT)
        vkGetDeviceProcAddr(ctx.Device, "vkGetImageDrmFormatModifierPropertiesEXT");
    pGetSubresourceLayout = (PFN_vkGetImageSubresourceLayout)
        vkGetDeviceProcAddr(ctx.Device, "vkGetImageSubresourceLayout");
    pGetFormatProps2 = (PFN_vkGetPhysicalDeviceFormatProperties2)
        gipa(ctx.Instance, "vkGetPhysicalDeviceFormatProperties2");
    pGetImageFormatProps2 = (PFN_vkGetPhysicalDeviceImageFormatProperties2)
        gipa(ctx.Instance, "vkGetPhysicalDeviceImageFormatProperties2");
    if (!pGetMemoryFd || !pGetMemoryFdProps || !pGetSemaphoreFd || !pGetImageModifier || !pGetSubresourceLayout ||
        !pGetFormatProps2 || !pGetImageFormatProps2)
    {
        fprintf(stderr, "vk: the external memory / DRM modifier entry points are missing\n");
        return false;
    }

    // modifiers the GPU renders to (single plane, colour attachment) and can
    // export as a dma-buf, of those both planes scan
    VkDrmFormatModifierPropertiesListEXT ml {VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT};
    VkFormatProperties2 fp {VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
    fp.pNext = &ml;
    pGetFormatProps2(ctx.Phys, VK_FORMAT_R8G8B8A8_UNORM, &fp);
    std::vector<VkDrmFormatModifierPropertiesEXT> vkMods(ml.drmFormatModifierCount);
    ml.pDrmFormatModifierProperties = vkMods.data();
    pGetFormatProps2(ctx.Phys, VK_FORMAT_R8G8B8A8_UNORM, &fp);

    std::vector<uint64_t> kms = drm.CommonModifiers();
    std::vector<uint64_t> afbc, linear;
    std::vector<uint64_t> exportable;      // the driver says it can export these
    for (uint64_t m : kms)
        fprintf(stderr, "vk: planes take modifier 0x%llx\n", (unsigned long long)m);
    for (const VkDrmFormatModifierPropertiesEXT& m : vkMods)
    {
        auto reject = [&](const char* why)
        {
            fprintf(stderr, "vk: GPU modifier 0x%llx not used: %s\n", (unsigned long long)m.drmFormatModifier, why);
        };
        if (m.drmFormatModifierPlaneCount != 1) { reject("more than one plane"); continue; }
        if (!(m.drmFormatModifierTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) { reject("no colour attachment"); continue; }
        if (std::find(kms.begin(), kms.end(), m.drmFormatModifier) == kms.end()) { reject("planes do not take it"); continue; }
        if (forceModifier != ~0ull && m.drmFormatModifier != forceModifier) { reject("not the forced one"); continue; }

        VkPhysicalDeviceImageDrmFormatModifierInfoEXT mi {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT};
        mi.drmFormatModifier = m.drmFormatModifier;
        mi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkPhysicalDeviceExternalImageFormatInfo ei {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
        ei.pNext = &mi;
        ei.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        VkPhysicalDeviceImageFormatInfo2 ii {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        ii.pNext = &ei;
        ii.format = VK_FORMAT_R8G8B8A8_UNORM;
        ii.type = VK_IMAGE_TYPE_2D;
        ii.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
        ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (ScanoutReadable ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
        VkExternalImageFormatProperties ep {VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
        VkImageFormatProperties2 ip {VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
        ip.pNext = &ep;
        VkResult fr = pGetImageFormatProps2(ctx.Phys, &ii, &ip);
        if (fr != VK_SUCCESS) { reject(ResultString(fr)); continue; }
        const VkExternalMemoryFeatureFlags feat = ep.externalMemoryProperties.externalMemoryFeatures;
        if (!(feat & (VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)))
        {
            reject("neither importable nor exportable as dma-buf");
            continue;
        }
        if (feat & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT)
            exportable.push_back(m.drmFormatModifier);
        if (ip.imageFormatProperties.maxExtent.width < Width || ip.imageFormatProperties.maxExtent.height < Height) { reject("too large"); continue; }
        (IsAfbc(m.drmFormatModifier) ? afbc : linear).push_back(m.drmFormatModifier);
    }

    // AFBC first: it is what the Cluster planes scan, and a quarter of the
    // memory traffic of a linear buffer
    std::vector<uint64_t> mods = !afbc.empty() ? afbc : linear;
    if (mods.empty())
    {
        fprintf(stderr, "vk: no modifier both the GPU (render + export) and the planes take "
                        "(GPU lists %zu, planes %zu)\n", vkMods.size(), kms.size());
        return false;
    }

    // per slot: export when the driver can, else import into a KMS dumb
    // buffer, trying the candidates in order (AFBC 16x16 sparse first).
    // Panels whose planes scale (DrmScanout::SetScanSize()) that no
    // candidate configures go back to images of the panel size
    Slots.resize(numSlots);
    bool ok = false;
    for (int attempt = 0; attempt < 2 && !ok; attempt++)
    {
    if (attempt == 1)
    {
        if (!drm.PlanesScale())
            break;
        fprintf(stderr, "vk: the planes do not scale %ux%u to the panels, images of the panel size\n", Width, Height / 2);
        drm.SetScanSize(0, 0);
        Width = drm.BufferWidth();
        Height = drm.BufferHeight();
    }
    for (const std::vector<uint64_t>* list : {&afbc, &linear})
    {
        for (uint64_t mod : *list)
        {
            ok = true;
            for (int i = 0; i < numSlots && ok; i++)
            {
                bool exp = std::find(exportable.begin(), exportable.end(), mod) != exportable.end();
                ok = exp ? CreateSlot(Slots[i], {mod}) : CreateSlotImported(Slots[i], mod);
            }
            if (ok && drm.TestConfig(Slots[0].Drm))
            {
                ChosenExported = std::find(exportable.begin(), exportable.end(), mod) != exportable.end();
                break;
            }
            fprintf(stderr, "vk: modifier 0x%llx did not work, next\n", (unsigned long long)mod);
            for (Slot& sl : Slots)
                DestroySlot(sl);
            ok = false;
        }
        if (ok)
            break;
    }
    }
    if (!ok)
    {
        fprintf(stderr, "vk: no scanout image could be made\n");
        return false;
    }
    fprintf(stderr, "vk: %d scanout images %ux%u, modifier 0x%llx (%s, %s), pitch %u\n", numSlots, Width, Height,
            (unsigned long long)ChosenModifier, IsAfbc(ChosenModifier) ? "AFBC" : "linear",
            Slots[0].Drm.Dumb ? "KMS dumb buffer imported" : "Vulkan exported", Slots[0].Drm.Pitch);


    {
        const char* env = getenv("MELONDS_VK_DIRECT");
        DirectOff = env && env[0] == '0';
        // MELONDS_VK_SYNCFD=0 (testing): no sync files, the path taken when
        // the export fails
        env = getenv("MELONDS_VK_SYNCFD");
        SyncFdOk.store(!(env && env[0] == '0'), std::memory_order_release);
        // the LCD effects' test switch: the copy pass from the renderer's
        // own output instead of the canvas (MELONDS_NANO_FX_COPY: ScreenFx.h)
        env = getenv("MELONDS_NANO_FX_CANVAS");
        FxNoCanvas = env && env[0] == '0';
        env = getenv("MELONDS_NANO_FX_CANVAS_SCALE");
        if (env && env[0])
            CanvasScale = std::clamp(atoi(env), 0, 16);
        env = getenv("MELONDS_NANO_FX_WHOLE");
        FxWhole = env && env[0] == '1';
        env = getenv("MELONDS_NANO_FX_VERIFY");
        FxVerify = env && env[0] == '1';
        env = getenv("MELONDS_NANO_ONEX_NEAREST");
        NoneNearest = !(env && env[0] == '0');
        env = getenv("MELONDS_NANO_FX_SUPERSAMPLE");
        FxSupersample = env && env[0] == '1';
    }
    PanelColour::Init(ctx, drm);
    return CreatePipeline(screenShaderPath);
}

bool VkPresent::CreateSlot(Slot& s, const std::vector<uint64_t>& mods)
{
    VkDevice dev = Ctx->Device;

    VkImageDrmFormatModifierListCreateInfoEXT ml {VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT};
    ml.drmFormatModifierCount = (u32)mods.size();
    ml.pDrmFormatModifiers = mods.data();
    VkExternalMemoryImageCreateInfo ext {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    ext.pNext = &ml;
    ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

    VkImageCreateInfo ici {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.pNext = &ext;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = {Width, Height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (ScanoutReadable ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult res = vkCreateImage(dev, &ici, nullptr, &s.Image);
    if (res != VK_SUCCESS)
    {
        fprintf(stderr, "vk: scanout vkCreateImage failed: %s\n", ResultString(res));
        return false;
    }

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev, s.Image, &req);
    int type = Ctx->FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0)
        type = Ctx->FindMemoryType(req.memoryTypeBits, 0);
    if (type < 0)
    {
        fprintf(stderr, "vk: no memory type for the scanout image\n");
        return false;
    }
    VkMemoryDedicatedAllocateInfo ded {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    ded.image = s.Image;
    VkExportMemoryAllocateInfo exp {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
    exp.pNext = &ded;
    exp.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    VkMemoryAllocateInfo mai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.pNext = &exp;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (u32)type;
    res = vkAllocateMemory(dev, &mai, nullptr, &s.Mem);
    if (res != VK_SUCCESS)
    {
        fprintf(stderr, "vk: scanout vkAllocateMemory (%llu bytes) failed: %s\n",
                (unsigned long long)req.size, ResultString(res));
        return false;
    }
    vkBindImageMemory(dev, s.Image, s.Mem, 0);

    VkImageDrmFormatModifierPropertiesEXT mp {VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_EXT};
    if (pGetImageModifier(dev, s.Image, &mp) != VK_SUCCESS)
    {
        fprintf(stderr, "vk: vkGetImageDrmFormatModifierPropertiesEXT failed\n");
        return false;
    }
    ChosenModifier = mp.drmFormatModifier;

    VkImageSubresource sub {VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT, 0, 0};
    VkSubresourceLayout lay {};
    pGetSubresourceLayout(dev, s.Image, &sub, &lay);

    VkMemoryGetFdInfoKHR gfi {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
    gfi.memory = s.Mem;
    gfi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    int fd = -1;
    res = pGetMemoryFd(dev, &gfi, &fd);
    if (res != VK_SUCCESS || fd < 0)
    {
        fprintf(stderr, "vk: vkGetMemoryFdKHR (dma-buf) failed: %s\n", ResultString(res));
        return false;
    }

    s.Drm.DmaBufFd = fd;
    s.Drm.Size = req.size;
    s.Drm.Width = Width;
    s.Drm.Height = Height;
    s.Drm.Pitch = (u32)lay.rowPitch ? (u32)lay.rowPitch : Width * 4;
    s.Drm.Offset = (u32)lay.offset;
    s.Drm.Modifier = ChosenModifier;
    if (!Drm->ImportBuffer(s.Drm))
        return false;
    return FinishSlot(s);
}

bool VkPresent::CreateSlotImported(Slot& s, uint64_t mod)
{
    VkDevice dev = Ctx->Device;

    // room for the layout: AFBC 16x16 is a 16 byte header per block (4 KiB
    // aligned) plus at most 1 KiB of payload per block; linear is W x H x 4
    const uint64_t blocks = (uint64_t)((Width + 15) / 16) * ((Height + 15) / 16);
    uint64_t bytes = IsAfbc(mod) ? ((blocks * 16 + 4095) & ~4095ull) + blocks * 1024 + 65536
                                 : (uint64_t)Width * Height * 4;
    if (!Drm->CreateDumb(Width, bytes, s.Drm))
        return false;
    s.Drm.Width = Width;
    s.Drm.Height = Height;
    s.Drm.Pitch = Width * 4;
    s.Drm.Offset = 0;
    s.Drm.Modifier = mod;

    VkSubresourceLayout plane {};
    plane.offset = 0;
    plane.size = 0;
    plane.rowPitch = (VkDeviceSize)Width * 4;
    VkImageDrmFormatModifierExplicitCreateInfoEXT xi {VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT};
    xi.drmFormatModifier = mod;
    xi.drmFormatModifierPlaneCount = 1;
    xi.pPlaneLayouts = &plane;
    VkExternalMemoryImageCreateInfo ext {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    ext.pNext = &xi;
    ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    VkImageCreateInfo ici {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.pNext = &ext;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = {Width, Height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (ScanoutReadable ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult res = vkCreateImage(dev, &ici, nullptr, &s.Image);
    if (res != VK_SUCCESS)
    {
        // some drivers want no row pitch for a compressed layout
        plane.rowPitch = 0;
        res = vkCreateImage(dev, &ici, nullptr, &s.Image);
    }
    if (res != VK_SUCCESS)
    {
        fprintf(stderr, "vk: explicit modifier 0x%llx image failed: %s\n", (unsigned long long)mod, ResultString(res));
        return false;
    }

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev, s.Image, &req);
    if (req.size > s.Drm.Size)
    {
        fprintf(stderr, "vk: modifier 0x%llx needs %llu bytes, the dumb buffer has %llu\n", (unsigned long long)mod,
                (unsigned long long)req.size, (unsigned long long)s.Drm.Size);
        return false;
    }
    VkMemoryFdPropertiesKHR fdp {VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
    res = pGetMemoryFdProps(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, s.Drm.DmaBufFd, &fdp);
    if (res != VK_SUCCESS)
    {
        fprintf(stderr, "vk: vkGetMemoryFdPropertiesKHR failed: %s\n", ResultString(res));
        return false;
    }
    int type = Ctx->FindMemoryType(req.memoryTypeBits & fdp.memoryTypeBits, 0);
    if (type < 0)
    {
        fprintf(stderr, "vk: no memory type imports the dumb buffer (image 0x%x, fd 0x%x)\n", req.memoryTypeBits,
                fdp.memoryTypeBits);
        return false;
    }
    int importFd = dup(s.Drm.DmaBufFd);   // the import owns this one
    VkMemoryDedicatedAllocateInfo ded {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    ded.image = s.Image;
    VkImportMemoryFdInfoKHR imp {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
    imp.pNext = &ded;
    imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    imp.fd = importFd;
    VkMemoryAllocateInfo mai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.pNext = &imp;
    mai.allocationSize = std::max<VkDeviceSize>(req.size, 0);
    mai.memoryTypeIndex = (u32)type;
    res = vkAllocateMemory(dev, &mai, nullptr, &s.Mem);
    if (res != VK_SUCCESS)
    {
        close(importFd);
        fprintf(stderr, "vk: dma-buf import failed: %s\n", ResultString(res));
        return false;
    }
    vkBindImageMemory(dev, s.Image, s.Mem, 0);
    ChosenModifier = mod;
    if (!Drm->ImportBuffer(s.Drm))
        return false;
    return FinishSlot(s);
}

bool VkPresent::FinishSlot(Slot& s)
{
    VkDevice dev = Ctx->Device;

    VkImageViewCreateInfo vci {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = s.Image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = VK_FORMAT_R8G8B8A8_UNORM;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(dev, &vci, nullptr, &s.View) != VK_SUCCESS)
        return false;

    VkExportSemaphoreCreateInfo esc {VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    esc.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    VkSemaphoreCreateInfo sci {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    sci.pNext = &esc;
    if (vkCreateSemaphore(dev, &sci, nullptr, &s.Done) != VK_SUCCESS)
    {
        fprintf(stderr, "vk: exportable semaphore creation failed\n");
        return false;
    }
    return true;
}

bool VkPresent::CreatePipeline(const std::string& screenShaderPath)
{
    VkDevice dev = Ctx->Device;
    // (both pipelines through the cache of the last run: no shader compile at
    // the start once a run has made them)
    const int64_t t0 = NowUs();
    PipelineCacheFile cacheFile;
    const VkPipelineCache cache = cacheFile.Open(dev, PipelineCachePath);

    VkSamplerCreateInfo sci {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.maxLod = 0.0f;
    if (vkCreateSampler(dev, &sci, nullptr, &SamplerNearest) != VK_SUCCESS)
        return false;
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    if (vkCreateSampler(dev, &sci, nullptr, &SamplerLinear) != VK_SUCCESS)
        return false;

    VkDescriptorSetLayoutBinding b {};
    b.binding = 0;
    b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b.descriptorCount = 1;
    b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo dl {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 1;
    dl.pBindings = &b;
    if (vkCreateDescriptorSetLayout(dev, &dl, nullptr, &SetLayout) != VK_SUCCESS)
        return false;

    VkPushConstantRange range {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ScreenParams)};
    VkPipelineLayoutCreateInfo pl {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &SetLayout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(dev, &pl, nullptr, &Layout) != VK_SUCCESS)
        return false;

    VkDescriptorPoolSize ps {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16};
    VkDescriptorPoolCreateInfo dp {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 16;
    dp.poolSizeCount = 1;
    dp.pPoolSizes = &ps;
    if (vkCreateDescriptorPool(dev, &dp, nullptr, &Pool) != VK_SUCCESS)
        return false;

    VS = CreateShaderModule(*Ctx, ShaderBlob {kScreenVS_spv, sizeof(kScreenVS_spv)});
    std::vector<u32> custom;
    if (!screenShaderPath.empty())
    {
        if (ReadFile(screenShaderPath, custom))
        {
            FS = CreateShaderModule(*Ctx, ShaderBlob {custom.data(), custom.size() * 4});
            CustomShader = FS != VK_NULL_HANDLE;
            fprintf(stderr, "vk: screen shader %s\n", FS ? screenShaderPath.c_str() : "failed, using the default");
        }
        else
            fprintf(stderr, "vk: could not read SPIR-V %s, using the default screen shader\n", screenShaderPath.c_str());
    }
    if (!FS)
        FS = CreateShaderModule(*Ctx, ShaderBlob {kScreenFS_spv, sizeof(kScreenFS_spv)});
    if (!VS || !FS)
        return false;

    PipelineDesc pd;
    pd.VS = VS;
    pd.FS = FS;
    pd.Layout = Layout;
    pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
    pd.Blend = {BlendState {}};
    Pipeline = CreateGraphicsPipeline(*Ctx, cache, pd);
    if (!Pipeline)
    {
        fprintf(stderr, "vk: screen pipeline creation failed\n");
        return false;
    }

    // the copy pass with an LCD effect: every effect in one pipeline (the
    // effect is a push constant), made now so a change in the menu costs
    // nothing; its set: the screen (linear) and the factor tile (nearest,
    // repeating)
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    VkDescriptorSetLayoutBinding fb[2] = {b, b};
    fb[1].binding = 1;
    dl.bindingCount = 2;
    dl.pBindings = fb;
    VkDescriptorPoolSize fps {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * kMaxFxSets};
    dp.maxSets = kMaxFxSets;
    dp.pPoolSizes = &fps;
    VkPushConstantRange fxRange {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(FxParams)};
    pl.pSetLayouts = &FxSetLayout;
    pl.pPushConstantRanges = &fxRange;
    FxFS = CreateShaderModule(*Ctx, ShaderBlob {kScreenFxFS_spv, sizeof(kScreenFxFS_spv)});
    if (FxFS && vkCreateSampler(dev, &sci, nullptr, &SamplerRepeat) == VK_SUCCESS &&
        vkCreateDescriptorSetLayout(dev, &dl, nullptr, &FxSetLayout) == VK_SUCCESS &&
        vkCreateDescriptorPool(dev, &dp, nullptr, &FxPool) == VK_SUCCESS &&
        vkCreatePipelineLayout(dev, &pl, nullptr, &FxLayout) == VK_SUCCESS)
    {
        pd.FS = FxFS;
        pd.Layout = FxLayout;
        FxPipeline = CreateGraphicsPipeline(*Ctx, cache, pd);
    }
    if (!FxPipeline)
        fprintf(stderr, "vk: the screen effect pipeline could not be made, effects off\n");
    fprintf(stderr, "vk: screen pipelines made in %.1f ms (%s)\n", (NowUs() - t0) / 1000.0,
            !cache ? "no cache" : cacheFile.LoadedBytes() ? "the last run's cache" : "a new cache");
    return true;
}

VkDescriptorSet VkPresent::GetFxSet(VKRenderer& vk, VkImageView view)
{
    auto it = FxSets.find(view);
    if (it != FxSets.end())
        return it->second;
    if (FxSets.size() >= kMaxFxSets)
    {
        // (stale views of an earlier scale: start over once the GPU is done with them)
        vk.GetScheduler().WaitIdle();
        vkResetDescriptorPool(Ctx->Device, FxPool, 0);
        FxSets.clear();
    }
    VkDescriptorSetAllocateInfo ai {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = FxPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &FxSetLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(Ctx->Device, &ai, &set) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    VkDescriptorImageInfo ii[2] = {{SamplerLinear, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                   {SamplerRepeat, FxTile.View, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkWriteDescriptorSet w[2] {};
    for (int i = 0; i < 2; i++)
    {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = set;
        w[i].dstBinding = (u32)i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = &ii[i];
    }
    vkUpdateDescriptorSets(Ctx->Device, 2, w, 0, nullptr);
    FxSets[view] = set;
    return set;
}

bool VkPresent::NoneNearestUp(const Image& out, float w, float h) const
{
    // (a --screen-shader samples as it always did)
    if (!NoneNearest || CustomShader || !out.Width || !out.Height)
        return false;
    const u32 wi = (u32)(w + 0.5f), hi = (u32)(h + 0.5f);
    // larger than the image, by a factor that is not whole
    return (wi > out.Width || hi > out.Height) && (wi % out.Width != 0 || hi % out.Height != 0);
}

bool VkPresent::SupersampleFx() const
{
    return FxSupersample && ScreenFx::Prescale(FxNow) > 0;
}

bool VkPresent::FxNeedsCopy() const
{
    if (FxNow == ScreenFx::None || !Drm->PlanesScale())
        return false;
    const PanelArea a = AreaOf(Drm->TopPanel(), true);
    return ScreenFx::NeedsPanelPixels(FxNow, ScreenFx::Cell(a.Vp.width, a.Vp.height));
}

VkPresent::PanelArea VkPresent::AreaOf(int i, bool native) const
{
    const DrmPanel& p = Drm->Panel(i);
    PanelArea a {};
    a.Row = Drm->PanelRow(i);
    // the planes show one rectangle of the same size from both parts
    // (DrmBuffer::SrcW/SrcH): the panels' own size when both have it
    bool own = native && Drm->PlanesScale() && p.Width <= p.ScanW && p.Height <= p.ScanH;
    for (int k = 0; k < Drm->NumPanels() && own; k++)
        own = Drm->Panel(k).Width == p.Width && Drm->Panel(k).Height == p.Height;
    a.W = own ? p.Width : p.ScanW;
    a.H = own ? p.Height : p.ScanH;
    if (p.QuarterTurn()) [[unlikely]]
    {
        // a panel turned a quarter: the fit on the upright part, its rectangle as the part
        // scans (the copy pass's placement, Present()); U* keep the upright screen
        const float uw0 = (float)a.H, uh0 = (float)a.W;
        const float sc = std::min(uw0 / 256.0f, uh0 / 192.0f);
        float w = 256.0f * sc, h = 192.0f * sc;
        if (ScreenFitOn)
            ScaledScreen(i, (float)a.W / (float)p.Width, w, h);
        const float ux = floorf((uw0 - w) * 0.5f), uy = floorf((uh0 - h) * 0.5f);
        a.Vp = {};
        a.Vp.x = p.Quarters() == 1 ? uy : uh0 - uy - h;
        a.Vp.y = (float)a.Row + (p.Quarters() == 1 ? uw0 - ux - w : ux);
        a.Vp.width = h;
        a.Vp.height = w;
        a.Vp.maxDepth = 1.0f;
        a.UX = ux;
        a.UY = uy;
        a.UW = w;
        a.UH = h;
        return a;
    }
    // aspect fit of the 4:3 DS screen, centred
    const float sc = std::min((float)a.W / 256.0f, (float)a.H / 192.0f);
    float w = 256.0f * sc, h = 192.0f * sc;
    if (ScreenFitOn) [[unlikely]]
        ScaledScreen(i, (float)a.W / (float)p.Width, w, h);
    a.Vp = {};
    a.Vp.x = floorf(((float)a.W - w) * 0.5f);
    a.Vp.y = (float)a.Row + floorf(((float)a.H - h) * 0.5f);
    a.Vp.width = w;
    a.Vp.height = h;
    a.Vp.maxDepth = 1.0f;
    a.UX = a.Vp.x;
    a.UY = a.Vp.y - (float)a.Row;
    a.UW = w;
    a.UH = h;
    return a;
}

bool VkPresent::MakeCanvas(VKRenderer& vk)
{
    if (Canvas)
        return true;
    ImageDesc d;
    d.Format = VK_FORMAT_R8G8B8A8_UNORM;
    d.Width = Width;
    d.Height = Height;
    d.Layers = 1;
    d.Array = true;         // sampled as a one layer array (ScreenFxFS)
    d.LayerViews = true;    // drawn through a 2D view
    d.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    // (nothing is copied to or from it: the driver may keep it compressed)
    d.NoTransfer = !(getenv("MELONDS_NANO_FX_CANVAS_PLAIN") && getenv("MELONDS_NANO_FX_CANVAS_PLAIN")[0] == '1');
    if (!vk.GetScheduler().CreateImage(Canvas, d))
    {
        Canvas = Image {};
        fprintf(stderr, "vk: no canvas for the screen effect, the copy pass takes the renderer's output\n");
        return false;
    }
    fprintf(stderr, "vk: canvas %ux%u for the screen effect\n", Width, Height);
    return true;
}

void VkPresent::SetFx(VKRenderer& vk, int fx)
{
    const int want = (fx > ScreenFx::None && fx < ScreenFx::Count && !CustomShader && FxPipeline) ? fx : ScreenFx::None;
    if (want == FxNow && FxBuilt && FxAligned == ScreenFxTile::ScreenAligned())
        return;
    FxAligned = ScreenFxTile::ScreenAligned();
    fprintf(stderr, "vk: screen effect %s%s\n", ScreenFx::Name(want), FxAligned ? " on the panel's pixels" : "");
    FxNow = want;
    FxBuilt = true;
    // (the canvas wherever the copy pass draws the effect: CanvasRoute())
    if (FxNow != ScreenFx::None && !FxNoCanvas && Drm->NumPanels() == 2 && (FxNeedsCopy() || !DirectPossible(vk)))
        MakeCanvas(vk);
    BuildFxTiles(vk);
}

void VkPresent::BuildFxTiles(VKRenderer& vk)
{
    using ScreenFxTile::Tile;
    // (no image holds a picture of these factors yet)
    for (Slot& o : Slots)
        o.FxValid = false;
    const int npanels = std::min(Drm->NumPanels(), 2);

    // the copy pass: each panel's screen at the panel's own size (as
    // RecordFxCopy() draws it), both tiles one size (a whole number of
    // periods of each, else each screen whole)
    Tile t[2];
    for (int i = 0; i < npanels; i++)
    {
        // (a panel turned a quarter: the tile of an unturned panel of the upright size,
        // looked up by the upright pixel, ScreenFxFS)
        const PanelArea a = AreaOf(i, true);
        const int w = (int)(a.UW + 0.5f), h = (int)(a.UH + 0.5f);
        t[i] = ScreenFxTile::Build(FxNow, ScreenFx::Cell(w, h), (int)a.UX, (int)a.UY, w, h,
                                   Drm->Panel(i).MountDeg == 180);
        FxCopyMode[i] = t[i].Mode;
        memcpy(FxCopyGain[i], t[i].Gain, sizeof(FxCopyGain[i]));
    }
    int tw = 1, th = 1;
    for (int i = 0; i < npanels; i++)
        if (t[i].Mode == Tile::Repeat)
        {
            tw = std::lcm(tw, t[i].W);
            th = std::lcm(th, t[i].H);
        }
    for (int i = 0; i < npanels && (tw > 1024 || th > 1024); i++)
    {
        // (periods that do not meet: each screen's factors whole, not repeating)
        if (t[i].Mode == Tile::Repeat)
        {
            const PanelArea a = AreaOf(i, true);
            const int w = (int)(a.UW + 0.5f), h = (int)(a.UH + 0.5f);
            t[i] = ScreenFxTile::Build(FxNow, ScreenFx::Cell(w, h), (int)a.UX, (int)a.UY, w, h,
                                       Drm->Panel(i).MountDeg == 180, 0);
        }
        tw = th = 1;
        for (int k = 0; k < npanels; k++)
            if (t[k].Mode == Tile::Repeat)
            {
                tw = std::max(tw, t[k].W);
                th = std::max(th, t[k].H);
            }
    }
    FxTileW = tw;
    FxTileH = th;
    // the grid's scale (ScreenFxSample.glsl FxGrid()): what the canvas is composed at
    if (npanels > 0)
        CanvasGrid = std::max(1, (int)floorf(AreaOf(Drm->TopPanel(), true).UW / 256.0f + 0.001f));    // (upright: a panel turned a quarter)
    Scheduler& sched = vk.GetScheduler();
    if (FxTile && (FxTile.Width != (u32)tw || FxTile.Height != (u32)th))
    {
        // (the sets name the old tile: they go with it)
        sched.WaitIdle();
        vkResetDescriptorPool(Ctx->Device, FxPool, 0);
        FxSets.clear();
        sched.DestroyImage(FxTile);
        FxTile = Image {};
    }
    if (!FxTile)
    {
        ImageDesc d;
        d.Format = VK_FORMAT_R16G16B16A16_SFLOAT;
        d.Width = (u32)tw;
        d.Height = (u32)th;
        d.Layers = 2;
        d.Array = true;
        d.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(FxTile, d))
        {
            FxTile = Image {};
            FxCopyMode[0] = FxCopyMode[1] = Tile::None;
        }
    }
    if (FxTile)
    {
        std::vector<float> rgb;
        std::vector<uint16_t> rgba;
        for (int i = 0; i < 2; i++)
        {
            // (a tile smaller than the image's repeats in it; a screen whole fills its top left)
            if (i < npanels && t[i].Mode == Tile::Repeat && tw % t[i].W == 0 && th % t[i].H == 0)
                ScreenFxTile::Spread(t[i], tw, th, rgb);
            else
            {
                rgb.assign((size_t)tw * th * 3, 1.0f);
                if (i < npanels && t[i].Mode == Tile::Repeat)
                    for (int y = 0; y < t[i].H && y < th; y++)
                        memcpy(&rgb[(size_t)y * tw * 3], &t[i].Rgb[(size_t)y * t[i].W * 3], (size_t)std::min(t[i].W, tw) * 3 * sizeof(float));
            }
            ScreenFxTile::ToRgba(rgb, rgba);
            sched.EndPass();
            sched.Upload(FxTile, (u32)i, 0, 0, (u32)tw, (u32)th, rgba.data(), 8);
        }
        sched.UseSampled(FxTile);
    }

    // the fused pass (see BeginFrame()): each DS screen composed into the
    // scanout image, turned with the panel it is on
    InPass = VKRenderer::OutputFxDesc {};
    if (FxNow == ScreenFx::None)
        return;
    const PanelArea top = AreaOf(Drm->TopPanel(), true);
    const int cell = ScreenFx::Cell(top.Vp.width, top.Vp.height);
    bool turned[2];
    for (int screen = 0; screen < 2; screen++)
    {
        const int panel = screen == 0 ? Drm->TopPanel() : (Drm->TopPanel() ^ 1);
        turned[screen] = panel < Drm->NumPanels() && Drm->Panel(panel).MountDeg == 180;
    }
    ScreenFxTile::InPass(FxNow, cell, turned, VKRenderer::FxTileSize, InPass.Mode, InPass.Gain, InPass.Tiles);
    InPass.Key = InPass.Mode ? ScreenFx::Code(FxNow, cell) : 0;
}

VkDescriptorSet VkPresent::GetSet(VkImageView view, VkSampler sampler)
{
    auto key = std::make_pair(view, sampler);
    auto it = Sets.find(key);
    if (it != Sets.end())
        return it->second;
    if (Sets.size() >= kMaxSets)
        return VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = Pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &SetLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(Ctx->Device, &ai, &set) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    VkDescriptorImageInfo ii {sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set;
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    vkUpdateDescriptorSets(Ctx->Device, 1, &w, 0, nullptr);
    Sets[key] = set;
    return set;
}

namespace
{
void WaitTick(VkDevice dev, VkSemaphore timeline, u64 tick)
{
    VkSemaphoreWaitInfo wi {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    wi.semaphoreCount = 1;
    wi.pSemaphores = &timeline;
    wi.pValues = &tick;
    if (vkWaitSemaphores(dev, &wi, UINT64_MAX) != VK_SUCCESS)
        vkDeviceWaitIdle(dev);
}
}

bool VkPresent::SetScreenScale(bool on, float topPct, float bottomPct)
{
    if (on == ScreenFitOn && topPct == TopPct && bottomPct == BottomPct)
        return false;
    ScreenFitOn = on;
    TopPct = topPct;
    BottomPct = bottomPct;
    // (the effect's factors and the pictures kept in the images are for the old size)
    FxBuilt = false;
    for (Slot& o : Slots)
        o.FxValid = false;
    fprintf(stderr, "vk: per-screen scale %s, top %.1f %%, bottom %.1f %% (0: integer)\n", on ? "on" : "off", topPct, bottomPct);
    return true;
}

void VkPresent::ScaledScreen(int panel, float partPerPixel, float& w, float& h) const
{
    // (w, h: the screen's aspect fit in the panel's part of the image; partPerPixel: that
    // part's pixels per panel pixel, 1 unless the planes scale it)
    const float pct = panel == Drm->TopPanel() ? TopPct : BottomPct;
    if (pct <= 0.0f)
    {
        // the largest whole multiple of 256x192 on the panel's own pixels
        const DrmPanel& p = Drm->Panel(panel);
        const float k = std::max(1.0f, floorf(std::min((float)p.UprightWidth() / 256.0f, (float)p.UprightHeight() / 192.0f) + 0.001f));
        w = floorf(256.0f * k * partPerPixel + 0.5f);
        h = floorf(192.0f * k * partPerPixel + 0.5f);
        return;
    }
    const float f = std::clamp(pct, 1.0f, 100.0f) / 100.0f;
    w = floorf(w * f + 0.5f);
    h = floorf(h * f + 0.5f);
}

bool VkPresent::ScreenSize(int panel, float& w, float& h) const
{
    if (!ScreenFitOn || panel < 0 || panel >= Drm->NumPanels())
        return false;
    // (as Present() draws it: the fit on the upright part, then the per-screen scale)
    const DrmPanel& p = Drm->Panel(panel);
    const float sc = std::min((float)p.UprightW() / 256.0f, (float)p.UprightH() / 192.0f);
    w = 256.0f * sc;
    h = 192.0f * sc;
    ScaledScreen(panel, (float)p.ScanW / (float)p.Width, w, h);
    return true;
}

float VkPresent::ScreenFraction(int panel) const
{
    if (!ScreenFitOn || panel < 0 || panel >= Drm->NumPanels())
        return 1.0f;
    const DrmPanel& p = Drm->Panel(panel);
    const float sc = std::min((float)p.UprightW() / 256.0f, (float)p.UprightH() / 192.0f);
    float w = 256.0f * sc, h = 192.0f * sc;
    ScaledScreen(panel, (float)p.ScanW / (float)p.Width, w, h);
    return w / (256.0f * sc);
}

bool VkPresent::DirectPossible(VKRenderer& vk) const
{
    if (DirectOff || CustomShader || !vk.FusedEnabled() || Drm->NumPanels() != 2)
        return false;
    // (a panel's colour matrix in force: the copy pass applies it as it writes the panel's pixels)
    if (ColourOn) [[unlikely]]
        return false;
    // (screens drawn smaller than their panel's fit: the copy pass places them)
    if (ScreenFitOn && (TopPct != 100.0f || BottomPct != 100.0f))
        return false;
    const u32 sw = 256 * vk.GetScaleFactor(), sh = 192 * vk.GetScaleFactor();
    if (Width != sw || Height != 2 * sh)
        return false;
    for (int i = 0; i < 2; i++)
    {
        const DrmPanel& p = Drm->Panel(i);
        if (p.ScanW != sw || p.ScanH != sh || (p.MountDeg != 0 && p.MountDeg != 180))
            return false;
    }
    // the two panels stacked, filling the image
    const u32 r0 = Drm->PanelRow(0), r1 = Drm->PanelRow(1);
    return (r0 == 0 && r1 == sh) || (r0 == sh && r1 == 0);
}

bool VkPresent::CanvasRoute(VKRenderer& vk) const
{
    if (!Canvas || FxNow == ScreenFx::None || CustomShader || !vk.FusedEnabled() || Drm->NumPanels() != 2)
        return false;
    // the effect drawn by the copy pass: where the fused pass cannot draw it
    // (it needs the panel's pixels), or where the renderer cannot write the
    // scanout images itself (panels of their own size, turned a quarter, or
    // the screens placed smaller than their fit)
    if (!FxNeedsCopy() && DirectPossible(vk))
        return false;
    // each screen's part of the canvas at its panel's row, 256 x 192 times the
    // renderer's scale, the two apart
    const u32 sw = 256 * vk.GetScaleFactor(), sh = 192 * vk.GetScaleFactor();
    const u32 r0 = Drm->PanelRow(0), r1 = Drm->PanelRow(1);
    return Canvas.Width >= sw && std::max(r0, r1) + sh <= Canvas.Height && std::max(r0, r1) - std::min(r0, r1) >= sh;
}

Image& VkPresent::Target(int slotIndex)
{
    Slot& s = Slots[slotIndex];
    Image& t = s.Target;
    t.Img = s.Image;
    t.View = s.View;
    t.Format = VK_FORMAT_R8G8B8A8_UNORM;
    t.Width = Width;
    t.Height = Height;
    t.Layers = 1;
    t.Aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    return t;
}

void VkPresent::PollColour(VKRenderer& vk)
{
    if (!PanelColour::Poll(vk.GetScheduler())) [[likely]]
        return;
    const bool on = PanelColour::Active() && MakeColourPipelines();
    // (the picture an image keeps was made with the matrices before: every row again)
    for (Slot& s : Slots)
        s.FxValid = false;
    for (Slot& s : MidSlots)
        s.FxValid = false;
    if (on == ColourOn)
        return;
    ColourOn = on;
    ColourMoved = true;
    fprintf(stderr, "vk: the panels' colour matrices %s\n",
            on ? "in force: the copy pass applies them, the renderer composes into its own output"
               : "are the identity again: as without them");
}

bool VkPresent::MakeColourPipelines()
{
    if (ColourTried)
        return ColourPipeline != VK_NULL_HANDLE;
    ColourTried = true;
    if (CustomShader)
    {
        // (a replacement screen shader has no place for the matrix, and a picture half
        // corrected, the boxes and the menu but not the game, would be worse than none)
        fprintf(stderr, "vk: --screen-shader is set: the panels' colour matrices are not applied\n");
        return false;
    }
    const int64_t t0 = NowUs();
    VkDevice dev = Ctx->Device;
    PipelineCacheFile cacheFile;
    const VkPipelineCache cache = cacheFile.Open(dev, PipelineCachePath);
    // the copy pass's layouts with the matrix's set after their own
    const VkDescriptorSetLayout sets[2] = {SetLayout, PanelColour::SetLayout()};
    const VkDescriptorSetLayout fxSets[2] = {FxSetLayout, PanelColour::SetLayout()};
    VkPushConstantRange range {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ScreenParams)};
    VkPipelineLayoutCreateInfo pl {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 2;
    pl.pSetLayouts = sets;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &range;
    PipelineDesc pd;
    pd.VS = VS;
    pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
    pd.Blend = {BlendState {}};
    bool ok = vkCreatePipelineLayout(dev, &pl, nullptr, &ColourLayout) == VK_SUCCESS;
    if (ok)
    {
        ColourFS = CreateShaderModule(*Ctx, ShaderBlob {kScreenColourFS_spv, sizeof(kScreenColourFS_spv)});
        pd.FS = ColourFS;
        pd.Layout = ColourLayout;
        ColourPipeline = ColourFS ? CreateGraphicsPipeline(*Ctx, cache, pd) : VK_NULL_HANDLE;
        ok = ColourPipeline != VK_NULL_HANDLE;
    }
    if (ok && FxPipeline)
    {
        range.size = sizeof(FxParams);
        pl.pSetLayouts = fxSets;
        ok = vkCreatePipelineLayout(dev, &pl, nullptr, &ColourFxLayout) == VK_SUCCESS;
        if (ok)
        {
            ColourFxFS = CreateShaderModule(*Ctx, ShaderBlob {kScreenFxColourFS_spv, sizeof(kScreenFxColourFS_spv)});
            pd.FS = ColourFxFS;
            pd.Layout = ColourFxLayout;
            ColourFxPipeline = ColourFxFS ? CreateGraphicsPipeline(*Ctx, cache, pd) : VK_NULL_HANDLE;
            ok = ColourFxPipeline != VK_NULL_HANDLE;
        }
    }
    if (!ok)
    {
        // (all or nothing: a copy with the matrix next to one without would flicker)
        if (ColourPipeline) vkDestroyPipeline(dev, ColourPipeline, nullptr);
        ColourPipeline = VK_NULL_HANDLE;
        fprintf(stderr, "vk: the copy pass's pipelines with the panels' colour matrices could not be made\n");
        return false;
    }
    fprintf(stderr, "vk: the copy pass's pipelines with the panels' colour matrices made in %.1f ms\n",
            (NowUs() - t0) / 1000.0);
    return true;
}

VkPresent::ColourPass VkPresent::ColourNow() const
{
    ColourPass cp;
    if (!ColourOn) [[likely]]
        return cp;
    cp.Set = PanelColour::Set();
    for (int i = 0; i < 2; i++)
    {
        cp.Offset[i] = PanelColour::Offset(i);
        cp.Plain[i] = PanelColour::Identity(i);
        cp.Lit[i] = PanelColour::Ground(i, cp.Black[i]);
    }
    return cp;
}

void VkPresent::BeginFrame(VKRenderer& vk, int slotIndex)
{
    PollColour(vk);
    if (ColourMoved) [[unlikely]]
    {
        ColourMoved = false;
        // an LCD effect the renderer drew while it composed straight into the scanout images
        // goes through the copy pass now: the canvas for it, as SetFx() makes it wherever
        // the copy pass draws the effect
        if (ColourOn && FxNow != ScreenFx::None && !FxNoCanvas && Drm->NumPanels() == 2)
            MakeCanvas(vk);
    }
    CanvasFrame = false;
    DropAble = false;
    // the menu on screen: the frame goes into the renderer's own output,
    // which the menu keeps as its frozen picture (without the overlay's
    // boxes: the frozen game, its glass and the state thumbnails are the
    // game alone, the menu sits over it)
    if (Menu && Menu->Shown())
    {
        vk.SetDirectTarget(nullptr, 0, 0);
        vk.SetOutputFollowsLayer(false);
        vk.SetDisplayPeriodUs(0);
        vk.SetOutputFx(NoFx);
        vk.SetOutputMost(0);
        vk.SetOutputLinear3D(false);
        return;
    }
    // an LCD effect on panels the planes scale that the fused pass cannot
    // draw (it needs the panel's own pixels): through the canvas, or with
    // none, the renderer's own output, and the copy pass
    // (the canvas wherever the copy pass draws the effect and the screens fit it: CanvasRoute())
    const bool fxCopy = CanvasRoute(vk);
    // (the fused pass's factor tiles cover scales 1 to 4: above that the copy pass draws the effect)
    const bool fxTooFine = !FxNeedsCopy() && FxNow != ScreenFx::None && InPass.Mode == 2 && vk.GetScaleFactor() > 4;
    // (motion smoothing reads the frame from the renderer's output: never straight into the slot)
    if (!fxCopy && (SmoothOn || !DirectPossible(vk) || FxNeedsCopy() || fxTooFine))
    {
        vk.SetDirectTarget(nullptr, 0, 0);
        vk.SetOutputFollowsLayer(false);
        vk.SetDisplayPeriodUs(0);
        vk.SetOutputFx(NoFx);
        vk.SetOutputMost(0);
        vk.SetOutputLinear3D(false);
        return;
    }
    // any other effect the fused pass draws as it writes the scanout image,
    // with the cell size of the screen on the panel (the same for both, see
    // DirectPossible())
    vk.SetOutputFx((FxNow != ScreenFx::None && !fxCopy) ? InPass : NoFx);
    // planes that scale the screens to the panels show any part of the
    // image as well: a frame the renderer draws at its lower scale is
    // composed that small (see Present())
    // Planes that show the images 1:1 (the RG DS Plus at 4x) do the same when
    // they enlarge as well (the configuration test says so, once per scale) and
    // the frontend says the frame would not fit its vblank at the full scale
    // (SetComposeDrop()): a frame whose 3D the renderer drew a step lower is
    // then composed at that step and enlarged to the panel by the plane, softer
    // on such frames only (the user's decision of 11-16). Every other frame is
    // composed and shown as before
    const int sf = vk.GetScaleFactor();
    bool enlarge = false;
    if (!Drm->PlanesScale() && sf >= 2 && sf < (int)(sizeof(EnlargeTested) / sizeof(EnlargeTested[0])))
    {
        int& known = EnlargeTested[sf];
        if (!known)
            known = Drm->TestEnlarged(Slots[0].Drm, 256u * (u32)(sf - 1), 192u * (u32)(sf - 1)) ? 1 : -1;
        enlarge = known > 0;
    }
    vk.SetOutputFollowsLayer(Drm->PlanesScale() || enlarge);
    // (not through the canvas: its copy pass draws every frame at the panels'
    // size, a frame composed smaller there saves nothing of it and is never
    // shown smaller, so the frontend's drop would only soften the picture)
    DropAble = enlarge && !fxCopy;
    DropFrame = DropAble && ComposeDrop;
    if (DropFrame)
        vk.SetOutputLeast(256 * (sf - 1), 192 * (sf - 1));     // (one step below the full scale, no further)
    else
    {
        // (but never smaller than the panels: the planes then only shrink it)
        int w = 0, h = 0;
        for (int i = 0; i < Drm->NumPanels(); i++)
        {
            w = std::max(w, (int)Drm->Panel(i).Width);
            h = std::max(h, (int)Drm->Panel(i).Height);
        }
        vk.SetOutputLeast(w, h);
    }
    // (one frame per vblank of these panels: the renderer may count on it)
    vk.SetDisplayPeriodUs(Drm->PeriodUs());
    const int top = Drm->TopPanel();
    // The canvas is resampled to the panel's grid (512x384 on the RG DS,
    // ScreenFxSample.glsl): it is composed at the grid's scale (2 there; or
    // MELONDS_NANO_FX_CANVAS_SCALE), the 3D layer drawn finer averaged into
    // it by linear sampling (at half its scale the four texels under a
    // pixel), so nothing finer than the copy pass uses is composed or read
    // (the prescale effects that resample the frame's own picture: composed at
    // its scale, SupersampleFx())
    const bool ownScale = fxCopy && SupersampleFx() && CanvasScale <= 0;
    vk.SetOutputMost(fxCopy && !ownScale ? (CanvasScale > 0 ? CanvasScale : CanvasGrid) : 0);
    vk.SetOutputLinear3D(fxCopy && !ownScale);
    // the boxes: over the copy pass's picture of the canvas, or drawn by the
    // renderer as the last draw into the scanout image
    vk.SetOverlayOnPanel(fxCopy);
    if (fxCopy)
    {
        // into the canvas, upright (the copy pass turns a panel mounted upside
        // down); its state stays with the scheduler, so the frame's passes
        // wait for the last copy that read it
        CanvasFrame = true;
        vk.SetDirectTarget(&Canvas, (int)Drm->PanelRow(top), (int)Drm->PanelRow(top ^ 1), false, false, false, true);
        return;
    }
    Image& t = Target(slotIndex);
    // (the image went to the display after its last frame: RecordRelease())
    vk.SetDirectTarget(&t, (int)Drm->PanelRow(top), (int)Drm->PanelRow(top ^ 1),
                       Drm->Panel(top).MountDeg == 180, Drm->Panel(top ^ 1).MountDeg == 180, true);
}

void VkPresent::Present(VKRenderer& vk, int slotIndex, int frame, PresentDone done)
{
    Scheduler& sched = vk.GetScheduler();
    Image& out = vk.GetOutput();
    Slot& s = Slots[slotIndex];
    LastSlot = slotIndex;
    // (a frame that begins nothing, the menu's or a starting screen's, asks here)
    PollColour(vk);
    // (every way but the canvas route's copy writes the image whole)
    const bool fxValid = s.FxValid;
    Dropped = false;
    s.FxValid = false;

    // (set again by a frame composed smaller, below)
    s.Drm.SrcW = s.Drm.SrcH = 0;
    s.HasLead = false;
    if (Menu && Menu->Shown())
    {
        SmoothMenuSeen = true;
        // the menu frame: the frozen picture and the lists, drawn over
        // whatever the image held (a frame the renderer still composed into
        // it is replaced)
        vk.TakeDirectComposed();
        // The game running behind the menu (RetroAchievements hardcore) with an LCD effect:
        // the copy pass draws it as in play, the effect from its tiles, and the menu goes over
        // it. Drawn by the menu's own shader the effect took about 18 ms a frame over the
        // Duo Lite's two panels (its maths per pixel; the copy pass reads the factors from the
        // tiles), and the game behind the menu ran at 26 to 36 fps
        const bool under = Menu->Live() && FxNow != ScreenFx::None && out && vk.OutputValid();
        if (under)
        {
            NoOverlays = true;      // (the FPS box and the notices are not drawn under the menu)
            RecordFxCopy(vk, s, out, false, vk.GetScaleFactor(), frame);
            NoOverlays = false;
        }
        Menu->SetGameUnder(under);
        sched.EndPass();
        Menu->RecordFrame(vk, s.Image, s.View, Width, Height, s.Drm.SrcW, s.Drm.SrcH, ColourOn);
        s.Target.Serial = sched.NextSerial();
        SubmitAndHandOver(vk, s, std::move(done));
        return;
    }
    const bool canvasFrame = CanvasFrame;
    CanvasFrame = false;
    if (vk.TakeDirectComposed())
    {
        if (canvasFrame)
        {
            // composed into the canvas (at the scale DirectScale() says, from
            // each part's top left): the effect at the panels' resolution
            CanvasShown = vk.DirectScale();
            // the lines this frame drew into the canvas: every image's
            // picture of them is out of date now. The image holds the
            // canvas's picture of an earlier frame: only those rows again
            u64 drawn[2][3];
            vk.DirectDrawnLines(drawn);
            for (Slot& o : Slots)
                for (int k = 0; k < 2; k++)
                    for (int w = 0; w < 3; w++)
                        o.FxDirty[k][w] |= drawn[k][w];
            if (SmoothOn && !SmoothHeld && RecordSmoothed(vk, s, Canvas, true, CanvasShown, frame) == SmoothBoth) [[unlikely]]
            {
                // (the slot holds the second refresh's picture, not the canvas's)
                memset(s.FxDirty, 0, sizeof(s.FxDirty));
                SubmitAndHandOver(vk, s, std::move(done));
                return;
            }
            const bool part = fxValid && s.FxScale == CanvasShown && !FxWhole;
            RecordFxCopy(vk, s, Canvas, true, CanvasShown, frame, part ? s.FxDirty : nullptr);
            s.FxValid = true;
            s.FxScale = CanvasShown;
            memset(s.FxDirty, 0, sizeof(s.FxDirty));
            SubmitAndHandOver(vk, s, std::move(done));
            return;
        }
        Dropped = DropFrame && vk.DirectScale() < vk.GetScaleFactor();
        if (const int ds = vk.DirectScale(); ds > 0 && ds < vk.GetScaleFactor())
        {
            s.Drm.SrcW = 256u * (u32)ds;
            s.Drm.SrcH = 192u * (u32)ds;
        }
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            fprintf(stderr, "vk: the renderer composes straight into the scanout images\n");
        }
        // the renderer already wrote the frame into the image: only hand it
        // to the display engine
        RecordRelease(vk, s);
        SubmitAndHandOver(vk, s, std::move(done));
        return;
    }

    // no frame in the renderer's output (it went straight into a scanout
    // image, and this frame's VBlank composed nothing, e.g. the DS asleep):
    // never sample it, the panels show black, as at power on
    const bool haveOutput = out && vk.OutputValid();
    if (!haveOutput)
    {
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            fprintf(stderr, "vk: a frame without renderer output, presented black\n");
        }
    }
    if (SmoothOn && !SmoothHeld && haveOutput && RecordSmoothed(vk, s, out, false, vk.GetScaleFactor(), frame) == SmoothBoth) [[unlikely]]
    {
        SubmitAndHandOver(vk, s, std::move(done));
        return;
    }
    if (haveOutput && FxNow != ScreenFx::None)
    {
        // the effect at the panels' resolution, from the renderer's output
        RecordFxCopy(vk, s, out, false, vk.GetScaleFactor(), frame);
        SubmitAndHandOver(vk, s, std::move(done));
        return;
    }
    RecordPlainCopy(vk, s, out, frame, haveOutput);
    SubmitAndHandOver(vk, s, std::move(done));
}

void VkPresent::RecordPlainCopy(VKRenderer& vk, Slot& s, Image& out, int frame, bool haveOutput)
{
    Scheduler& sched = vk.GetScheduler();
    // every set this frame needs, before anything is recorded: when they do not all fit
    // (a scale change left stale views behind) start over once the GPU is done with them
    struct PanelDraw
    {
        VkViewport Vp;
        VkRect2D Scissor;
        VkDescriptorSet Set;
        float W, H;
    };
    const int npanels = haveOutput ? Drm->NumPanels() : 0;
    PanelDraw draws[2] {};
    VkSampler samplers[2] {};
    bool nudge[2] {};
    for (int i = 0; i < npanels && i < 2; i++)
    {
        const DrmPanel& p = Drm->Panel(i);
        const float row = (float)Drm->PanelRow(i);
        // aspect fit of the 4:3 DS screen into the panel's part of the
        // image (the plane scales that to the panel), centred
        const float sx = (float)p.UprightW() / 256.0f, sy = (float)p.UprightH() / 192.0f;
        const float sc = std::min(sx, sy);
        float w = 256.0f * sc, h = 192.0f * sc;
        if (ScreenFitOn) [[unlikely]]
            ScaledScreen(i, (float)p.ScanW / (float)p.Width, w, h);
        PanelDraw& d = draws[i];
        d.Vp = {};
        d.Vp.x = floorf(((float)p.ScanW - w) * 0.5f);
        d.Vp.y = row + floorf(((float)p.ScanH - h) * 0.5f);
        d.Vp.width = w;
        d.Vp.height = h;
        if (p.QuarterTurn())
        {
            // the upright screen's rectangle (centred in the upright part) as the part scans
            const float ux = floorf(((float)p.UprightW() - w) * 0.5f), uy = floorf(((float)p.UprightH() - h) * 0.5f);
            d.Vp.x = p.Quarters() == 1 ? uy : (float)p.UprightH() - uy - h;
            d.Vp.y = row + (p.Quarters() == 1 ? (float)p.UprightW() - ux - w : ux);
            d.Vp.width = h;
            d.Vp.height = w;
        }
        d.Vp.maxDepth = 1.0f;
        d.Scissor = {{0, (s32)row}, {p.ScanW, p.ScanH}};
        d.W = w;
        d.H = h;
        // exact (or exact multiple) sizes copy texels, a larger screen too
        // (NoneNearest), a smaller one filters
        const bool exact = ((u32)w % out.Width) == 0 && ((u32)h % out.Height) == 0;
        nudge[i] = !exact && NoneNearestUp(out, w, h);
        samplers[i] = exact || nudge[i] ? SamplerNearest : SamplerLinear;
    }
    size_t missing = 0;
    for (int i = 0; i < npanels && i < 2; i++)
    {
        bool dup = i == 1 && samplers[1] == samplers[0];
        if (!dup && !Sets.count(std::make_pair(out.View, samplers[i])))
            missing++;
    }
    if (missing && Sets.size() + missing > kMaxSets)
    {
        sched.WaitIdle();
        vkResetDescriptorPool(Ctx->Device, Pool, 0);
        Sets.clear();
    }
    for (int i = 0; i < npanels && i < 2; i++)
        draws[i].Set = GetSet(out.View, samplers[i]);

    sched.EndPass();
    // the overlay's boxes over the top screen as this pass draws it
    OverlayList quads;
    int nquads = 0;
    for (int i = 0; i < npanels && i < 2; i++)
        if (i == Drm->TopPanel() && draws[i].Set)
            nquads = PanelOverlays(vk, i, draws[i].Vp, quads.data());
    // (the panels' colour matrices: the boxes' pipelines with them, the pass's own below)
    ColourPass colour = ColourNow();
    TakeBoxColour(quads.data(), nquads, colour, Drm->TopPanel());
    if (haveOutput)
        sched.UseSampled(out);
    sched.FlushBarriers();
    // begins the command buffer and forgets the recorder state: the commands
    // below go to the same command buffer behind the recorder's back
    sched.Rec().Invalidate();

    PanelPush push[2] {};
    int npush = 0;
    for (int i = 0; i < npanels && i < 2; i++)
    {
        const DrmPanel& p = Drm->Panel(i);
        const PanelDraw& d = draws[i];
        if (!d.Set)
            continue;
        PanelPush& pp = push[npush++];
        pp.Vp = d.Vp;
        pp.Scissor = d.Scissor;
        pp.Set = d.Set;
        pp.Pc = ScreenParams {};
        pp.Pc.SrcSize[0] = (float)out.Width;
        pp.Pc.SrcSize[1] = (float)out.Height;
        pp.Pc.DstSize[0] = d.W;
        pp.Pc.DstSize[1] = d.H;
        pp.Pc.Layer = (i == Drm->TopPanel()) ? 0 : 1;
        pp.Pc.Rotate180 = (p.MountDeg == 180) ? 1 : p.Quarters() == 1 ? 2 : p.Quarters() == 3 ? 3 : 0;
        pp.Pc.Frame = frame;
        pp.Pc.Pad = nudge[i] ? 1 : 0;
        pp.Panel = i;
    }

    // (written here, not through the scheduler: the renderer keeps nothing
    // it composed into this image before, see VKRenderer::SetDirectTarget())
    s.Target.Serial = sched.NextSerial();

    // recorded on the render worker like the renderer's own commands, so the
    // emulation thread never waits for the worker to drain here
    sched.Record([push0 = push[0], push1 = push[1], npush, image = s.Image, view = s.View, w = Width, h = Height,
                  pipeline = Pipeline, layout = Layout, family = Ctx->QueueFamily, quads, nquads, colour,
                  colourPipeline = ColourPipeline, colourLayout = ColourLayout](VkCommandBuffer cmd)
    {
        const PanelPush pushes[2] = {push0, push1};
        RecordScreenPass(cmd, image, view, w, h, family, pushes, npush, pipeline, layout, quads.data(), nquads, colour,
                         colourPipeline, colourLayout);
    });

}

bool VkPresent::SetSmoothing(VKRenderer& vk, bool on)
{
    if (on == SmoothOn)
        return true;
    Scheduler& sched = vk.GetScheduler();
    if (!on)
    {
        SmoothOn = false;
        vk.SetScrollJournal(false);
        for (Slot& o : Slots)
            o.HasLead = false;
        fprintf(stderr, "vk: motion smoothing off\n");
        return true;
    }
    if (!Smooth.Ready() && !Smooth.Init(*Ctx, sched))
    {
        fprintf(stderr, "vk: motion smoothing could not start\n");
        Smooth.Shutdown(sched);
        return false;
    }
    // one in-between scanout image per slot, made like the slots (the modifier chosen at Init())
    if (MidSlots.size() != Slots.size())
    {
        for (Slot& m : MidSlots)
            DestroySlot(m);
        MidSlots.assign(Slots.size(), Slot {});
        bool ok = true;
        for (Slot& m : MidSlots)
            ok = ok && (ChosenExported ? CreateSlot(m, {ChosenModifier}) : CreateSlotImported(m, ChosenModifier));
        if (!ok)
        {
            fprintf(stderr, "vk: no in-between scanout images, motion smoothing stays off\n");
            for (Slot& m : MidSlots)
                DestroySlot(m);
            MidSlots.clear();
            return false;
        }
    }
    SmoothOn = true;
    vk.SetScrollJournal(true);
    Smooth.Restart();
    fprintf(stderr, "vk: motion smoothing on (%zu in-between images)\n", MidSlots.size());
    return true;
}

// (tests, MELONDS_NANO_SMOOTH_REDRAW_LOG=1: the scenes drawn between the frames report their counts and times)
static bool RedrawLogOn()
{
    static const bool on = getenv("MELONDS_NANO_SMOOTH_REDRAW_LOG") && getenv("MELONDS_NANO_SMOOTH_REDRAW_LOG")[0] == '1';
    return on;
}

// The 3D scenes drawn again between their frames (tests, MELONDS_NANO_SMOOTH_REDRAW=1): the renderer
// draws each scene it records between itself and its screen's scene before, on the thread that records
// it (VKRenderer::SmoothBetweenAuto()); here the frame's pictures take the ones for their moments, where
// the scene on show is the one the renderer drew them for (the screen it took the scene for is engine
// A's now). A game that draws each screen's 3D every other frame (the half rate): the new scene's
// screen a quarter and half of the way, the other screen three quarters
void VkPresent::RedrawBetween(VKRenderer& vk, bool second)
{
    static long seen[4] = {};     // (frames, the screen taken right, taken wrong, pictures given)
    if ((++seen[0] % 120) == 0)
        if (RedrawLogOn())
            fprintf(stderr, "smooth: redraw frames %ld: screen right %ld wrong %ld, pictures %ld\n", seen[0], seen[1], seen[2], seen[3]);
    // (for the scenes from here on: three quarters with the second picture of a frame drawn, else the half)
    static const int forceQ = getenv("MELONDS_NANO_SMOOTH_REDRAW_Q") ? (int)strtol(getenv("MELONDS_NANO_SMOOTH_REDRAW_Q"), nullptr, 0) : -1;
    // (only while engine A shows its 3D itself: a scene shown through the capture alone, the Pokemon
    // title, is not drawn between; off once 30 frames went by without one)
    // (and only for a game that draws its 3D on both screens in turn, Zelda: each screen's picture new
    // every other frame through the capture, where the moves between leave the most out; a game with one
    // 3D screen keeps its moves, Pokemon's overworld at the half rate as good with them for less)
    // (a scene engine A shows through the display capture, a frame late, the Pokemon title's: drawn between
    // as well, the frame's pictures take those of the scene before the latest)
    const bool captured = !vk.SceneShownDirect() && vk.SceneShownCaptured();
    RedrawNoDirect = vk.SceneShownDirect() || captured ? 0 : RedrawNoDirect + 1;
    if (vk.SceneShownDirect())
        RedrawDirectAge[vk.OamScreen(0) & 1] = 0;
    for (int& age : RedrawDirectAge)
        age = std::min(age + 1, 1000);
    // (a game with one 3D screen at a new picture every frame: the scene drawn halfway, for the exact
    // mode's painter to place under and over the 2D layers, Sonic's 3D machines over its 2D levels;
    // only while the painter runs)
    const bool both = RedrawDirectAge[0] < 30 && RedrawDirectAge[1] < 30;
    // (every 3D screen: one at the half rate too, the Pokemon flyovers and overworld, whose trees, falling leaves
    // and screen edges the moves of its scene broke; the redraw's cost is on the scene thread now)
    const bool wanted = RedrawNoDirect < 30;
    if (wanted)
    {
        // (per screen, bits 0-3 and 4-7: the three quarters of a screen at the half rate; a screen with
        // a new picture every frame the half, for the painter; one screen at the half rate is left to
        // the moves of its scene (Pokemon's overworld: as good with them, drawing it cost about a frame a
        // second there))
        auto qOf = [&](int k)
        {
            const bool half = second && Smooth.HalfRateNearOn(k);
            if (both)
                return half ? 0xE : 0;
            return half ? 0xE : 0x4;
        };
        const int q0 = qOf(0), q1 = qOf(1);
        vk.SmoothBetweenAuto(true, forceQ >= 0 ? forceQ : (q0 | (q1 << 4)));
    }
    else if (RedrawAutoOn)
        vk.SmoothBetweenAuto(false, 0);
    RedrawAutoOn = wanted;
    int lastScreen = -1;
    u64 lastSeq = 0;
    vk.SmoothBetweenPicture(-1, 0, lastScreen, lastSeq);
    const bool fresh = lastSeq != RedrawLastSeq;
    RedrawLastSeq = lastSeq;
    // A game whose 3D scenes take turns, a new one and the same again (the half rate), tells the plan which of the
    // two a frame is: by its pixels a frame with a title fading in over the scene is a new picture every time, the
    // plan left the half rate, and every other picture was an estimate between two frames of one scene (the floor's
    // lines and the trees' leaves shimmered through the title's fade). Told once the turns held for 8 scenes, one
    // 3D screen shown directly (tests, MELONDS_NANO_SMOOTH_SCENE_RATE=0: not)
    {
        static const bool rateOff = getenv("MELONDS_NANO_SMOOTH_SCENE_RATE") && getenv("MELONDS_NANO_SMOOTH_SCENE_RATE")[0] == '0';
        static int lastRun = -1, turns = 0;
        const int run = vk.SmoothBetweenStillRun();
        turns = (run == 0 && lastRun == 1) || (run == 1 && lastRun == 0) ? std::min(turns + 1, 1000) : 0;
        lastRun = run;
        const bool told = !rateOff && wanted && !both && vk.SceneShownDirect() && turns >= 8;
        const int scr = vk.OamScreen(0) & 1;
        Smooth.SetSceneAgain(scr, told ? (run == 1 ? 2 : 1) : 0);
        Smooth.SetSceneAgain(scr ^ 1, 0);
    }
    // (tests, MELONDS_NANO_SMOOTH_STILL_LOG=1: why a frame hands nothing over)
    static const bool whyLog = getenv("MELONDS_NANO_SMOOTH_STILL_LOG") != nullptr;
    if (!vk.SceneShownDirect() && !captured)
    {
        if (whyLog)
            fprintf(stderr, "smooth: give: nothing, the scene is not on show (direct %d captured %d) fresh %d seq %llu\n",
                    (int)vk.SceneShownDirect(), (int)vk.SceneShownCaptured(), (int)fresh, (unsigned long long)lastSeq);
        return;
    }
    const int s = vk.OamScreen(0) & 1;
    if (lastScreen != s)
    {
        seen[2]++;
        if (whyLog)
            fprintf(stderr, "smooth: give: nothing, the latest scene is screen %d's, engine A shows on %d\n", lastScreen, s);
        return;
    }
    seen[1]++;
    // (tests, MELONDS_NANO_SMOOTH_STILL_LOG=1)
    {
        static const bool log = getenv("MELONDS_NANO_SMOOTH_STILL_LOG") != nullptr;
        if (log)
        {
            int ls = -1;
            u64 lq = 0;
            fprintf(stderr, "smooth: give: second %d fresh %d both %d captured %d half %d pics %d%d%d seq %llu\n", (int)second, (int)fresh, (int)both,
                    (int)captured, (int)Smooth.HalfRateNearOn(s), vk.SmoothBetweenPicture(s, 1, ls, lq) != nullptr,
                    vk.SmoothBetweenPicture(s, 2, ls, lq) != nullptr, vk.SmoothBetweenPicture(s, 3, ls, lq) != nullptr, (unsigned long long)lastSeq);
        }
    }
    // (nothing asked for either screen: neither picture nor the frame's 3D is handed over)
    auto pictureOf = [&](int k, int q) -> Image*
    {
        int ls = -1;
        u64 lq = 0;
        return captured ? vk.SmoothBetweenPictureBefore(k, q) : vk.SmoothBetweenPicture(k, q, ls, lq);
    };
    // A scene that stands still while the screen changes, a fade from black over a town: the pictures on hand are
    // those between the scene before and this one, the last time it moved, and a frame handed none was left to the
    // estimate, which between a black picture and a lit one tore holes round every outline. Once the latest scene
    // has been found again by the renderer for longer than its pictures last (the frame it came and, at the half
    // rate, the one after), the scene between the two frames is the frame's own, and that is handed over as each of
    // its quarters. (By the renderer's count of scenes found the same, not by no new pictures having come: those
    // come a little late at times, and a moving scene so taken for a still one lost every other picture between)
    // (found again twice: the first time is the half rate's own step, and where that rate is not seen for a while
    // the frame after a new scene still moves on the screen)
    // (tests, MELONDS_NANO_SMOOTH_REDRAW_OWN=0: not)
    static const bool ownOff = getenv("MELONDS_NANO_SMOOTH_REDRAW_OWN") && getenv("MELONDS_NANO_SMOOTH_REDRAW_OWN")[0] == '0';
    const bool own = !ownOff && !both && !captured && RedrawAutoOn && !fresh && vk.SmoothBetweenStillRun() >= 2 &&
                     vk.Layer3DImage() != nullptr;
    if (!RedrawAutoOn || (!own && pictureOf(s, 1) == nullptr && pictureOf(s, 2) == nullptr && pictureOf(s ^ 1, 3) == nullptr && pictureOf(s, 3) == nullptr))
        return;
    // (the scene on show: the real frame's 3D, for where the screen shows it)
    {
        static double waited = 0.0, worst = 0.0;
        static long n = 0;
        const auto w0 = std::chrono::steady_clock::now();
        Smooth.SetRedrawFrame(s, vk.Layer3DImage(), captured);
        const double w = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - w0).count();
        waited += w;
        worst = std::max(worst, w);
        if ((++n % 120) == 0)
        {
            if (RedrawLogOn())
                fprintf(stderr, "smooth: redraw: present waited for the scene thread %.0f us a frame, at most %.0f\n", waited / 120.0, worst);
            waited = worst = 0.0;
        }
    }
    int slot = 0;
    auto give = [&](int k, int q)
    {
        if (Image* img = own ? vk.Layer3DImage() : pictureOf(k, q); img && slot < 3)
        {
            Smooth.SetRedraw(slot++, img, k, q);
            seen[3]++;
        }
    };
    // (both screens 3D in turn: the screen with the new scene its quarter and half, the other its three quarters;
    // one screen at the half rate: its quarter and half on the frame with the new scene, its three quarters on the
    // frame after, from the same scene)
    // (one screen at the half rate gets all three of its latest scene's pictures every frame: the plan asks for the
    // quarter and the half on the frame whose picture is new and the three quarters on the one after, but a game
    // does not always keep that step with its scenes (a frame it lags, a cut), and a frame handed the wrong ones
    // fell back to the estimated picture, rougher all over for that one picture)
    if (second)
    {
        if (!both)
        {
            give(s, 1);
            give(s, 2);
            give(s, 3);
        }
        else
        {
            if (fresh)
            {
                give(s, 1);
                give(s, 2);
            }
            give(s ^ 1, 3);
        }
    }
    else if (fresh || own)
        give(s, 2);
}

int VkPresent::RecordSmoothed(VKRenderer& vk, Slot& s, Image& src, bool canvas, int scale, int frame)
{
    const int slotIndex = (int)(&s - Slots.data());
    if (slotIndex < 0 || slotIndex >= (int)MidSlots.size() || Drm->NumPanels() != 2 || scale < 1)
        return SmoothNone;
    if (SmoothMenuSeen)
    {
        SmoothMenuSeen = false;
        Smooth.Restart();
    }
    // each DS screen in the source: the canvas holds them upright at their panels' rows,
    // the renderer's output a layer each. The in-between images: the canvas's layout
    // (it is at the panels' scale already), or a layer a screen at the scale the panels
    // show (the renderer's 8x on a panel showing 5.6x: at 6x), never finer than the source
    MotionSmooth::Region rg[2], og[2];
    int outScale = scale;
    if (!canvas)
    {
        int grid = 1;
        for (int i = 0; i < 2; i++)
            grid = std::max(grid, (int)ceilf(AreaOf(i, true).UW / 256.0f - 0.001f));
        outScale = std::min(scale, grid);
    }
    for (int k = 0; k < 2; k++)
    {
        const int panel = k == 0 ? Drm->TopPanel() : (Drm->TopPanel() ^ 1);
        rg[k].X = og[k].X = 0;
        rg[k].Y = og[k].Y = canvas ? (int)Drm->PanelRow(panel) : 0;
        rg[k].Layer = og[k].Layer = canvas ? 0 : k;
        rg[k].Scale = scale;
        og[k].Scale = outScale;
    }
    const u32 ow = canvas ? src.Width : 256u * (u32)outScale, oh = canvas ? src.Height : 192u * (u32)outScale;
    const u32 ol = canvas ? src.Layers : 2u;
    const bool second = Smooth.HalfRateNear();
    // (the frame's lines as the 2D engines drew them: each screen's text layers' scroll)
    Smooth.SetLineScroll(reinterpret_cast<const MotionSmooth::LineScroll*>(vk.ScrollJournal(0)),
                         reinterpret_cast<const MotionSmooth::LineScroll*>(vk.ScrollJournal(1)));
    {
        const int scr[2] = {vk.OamScreen(0), vk.OamScreen(1)};
        bool on[2] = {vk.OamShown(0), vk.OamShown(1)};
        // (the exact mode: engine A showing VRAM or the capture, not its layers: neither its layers'
        // scroll nor its sprites are moves of the picture on show)
        u32 d = 0, c = 0, sw = 0;
        vk.DisplayRegs(d, c, sw);
        const bool vramA = Smooth.ExactMode() && ((d >> 16) & 3) >= 2;
        Smooth.SetScreenFromVram(scr[0], vramA);
        Smooth.SetScreenFromVram(scr[0] ^ 1, false);
        if (vramA)
            on[0] = false;
        Smooth.SetSprites(vk.OamJournal(), scr, on);
    }
    {
        // the 3D scene's opaque polygons, on the screen engine A is on
        // (the exact mode: only a scene engine A shows itself; one shown through a capture is a
        // frame behind its polygons)
        // (a scene shown through the capture, the exact mode: last frame's polygons are the ones on
        // show, so the list handed over is the one kept from then)
        const bool captured = Smooth.ExactMode() && !vk.SceneShownDirect() && vk.SceneShownCaptured();
        const bool sceneOn = Smooth.ExactMode() ? (vk.SceneShownDirect() || captured) : vk.SceneShown();
        static const bool regLog = getenv("MELONDS_NANO_SMOOTH_REGLOG") != nullptr;
        if (regLog && (frame % 60) == 0)
        {
            u32 d = 0, c = 0, sw = 0;
            vk.DisplayRegs(d, c, sw);
            u32 tr = 0;
            const Polygon* const* ps = vk.ScenePolygons();
            for (u32 i = 0; i < std::min<u32>(vk.ScenePolygonCount(), 2048); i++)
                tr += ps[i] && ps[i]->Translucent ? 1 : 0;
            fprintf(stderr, "smooth: frame %d engine A DISPCNT %08x (display mode %u, BG0 3D %u) capture %08x swap %u scene polygons %u (translucent %u) | pairs' textures still %ld slid %ld lost %ld\n", frame, d,
                    (d >> 16) & 3, (d >> 3) & 1, c, sw, vk.ScenePolygonCount(), tr, Smooth.SlideCount[0], Smooth.SlideCount[2], Smooth.SlideCount[1]);
        }
        const u32 n = sceneOn ? std::min<u32>(vk.ScenePolygonCount(), 2048) : 0;
        const Polygon* const* polys = vk.ScenePolygons();
        SceneList.resize(n);
        int m = 0;
        for (u32 i = 0; i < n; i++)
        {
            const Polygon* p = polys[i];
            MotionSmooth::ScenePoly& q = SceneList[m];
            if (!p || p->Translucent || p->IsShadowMask || p->IsShadow || p->Degenerate || p->NumVertices < 3 ||
                p->NumVertices > 10)
            {
                // (a place in the list all the same: the polygons after it keep theirs)
                q.N = 0;
                m++;
                continue;
            }
            q.N = (int)p->NumVertices;
            q.Key = (p->Attr & 0x3F0000u) ^ (p->TexParam * 2654435761u);
            for (int v = 0; v < q.N; v++)
            {
                q.X[v] = (float)p->Vertices[v]->HiresPosition[0] / 16.0f;
                q.Y[v] = (float)p->Vertices[v]->HiresPosition[1] / 16.0f;
                q.Z[v] = (float)p->FinalZ[v] / 16777216.0f;
                q.S[v] = (float)p->Vertices[v]->TexCoords[0] / 16.0f;
                q.T[v] = (float)p->Vertices[v]->TexCoords[1] / 16.0f;
                q.W[v] = (float)p->FinalW[v];
            }
            m++;
        }
        if (captured)
        {
            SceneList.resize(m);
            std::swap(SceneList, SceneLag);
            Smooth.SetScene(SceneList.data(), (int)SceneList.size(), SceneLagScreen);
            SceneLagScreen = n ? vk.OamScreen(0) : -1;
        }
        else
        {
            SceneLag.clear();
            SceneLagScreen = -1;
            Smooth.SetScene(SceneList.data(), m, n ? vk.OamScreen(0) : -1);
        }
    }
    {
        // the exact mode's painter: the frame's lines and palettes as the renderer journalled
        // them, the engines' memory as the frame left it
        // (held back by the cost governor: nothing journalled or copied for it)
        const bool painter = Smooth.ExactMode() && !Smooth.PainterHeldNow();
        vk.SetPaintJournal(painter);
        if (painter && vk.PaintJournal())
        {
            // (the frame's 3D layer, where engine A shows it, for the painter to place too)
            static const bool paint3D = getenv("MELONDS_NANO_SMOOTH_PAINT3D") && getenv("MELONDS_NANO_SMOOTH_PAINT3D")[0] == '1';
            Smooth.SetLayer3D(paint3D && vk.SceneShownDirect() ? vk.Layer3DImage() : nullptr);
            MotionSmooth::PaintFrame pf;
            pf.Lines = vk.PaintLines();
            pf.Palette = vk.PaletteJournal();
            pf.EngineOf[0] = vk.PaintEngine(0);
            pf.EngineOf[1] = vk.PaintEngine(1);
            pf.BGVram[0] = vk.PaintMemory(0, 0);
            pf.BGVram[1] = vk.PaintMemory(0, 1);
            pf.OBJVram[0] = vk.PaintMemory(1, 0);
            pf.OBJVram[1] = vk.PaintMemory(1, 1);
            pf.BGExt[0] = vk.PaintMemory(2, 0);
            pf.BGExt[1] = vk.PaintMemory(2, 1);
            pf.OBJExt[0] = vk.PaintMemory(3, 0);
            pf.OBJExt[1] = vk.PaintMemory(3, 1);
            Smooth.SetPaint(&pf);
        }
        else
            Smooth.SetPaint(nullptr);
    }
    {
        // (the exact mode's 3D scenes drawn again between their frames; tests, MELONDS_NANO_SMOOTH_REDRAW=0:
        // not)
        static const bool redraw = !(getenv("MELONDS_NANO_SMOOTH_REDRAW") && getenv("MELONDS_NANO_SMOOTH_REDRAW")[0] == '0');
        // (the exact mode: the renderer's scene thread always on, VKRenderer3D::SetSceneThreadAlways())
        vk.SmoothSceneThreadAlways(Smooth.ExactMode());
        if (redraw && Smooth.ExactMode())
            RedrawBetween(vk, second);
        else if (RedrawAutoOn)
        {
            RedrawAutoOn = false;
            vk.SmoothBetweenAuto(false, 0);
        }
    }
    if (!Smooth.Record(vk.GetScheduler(), src, rg, ow, oh, ol, og, second, frame))
        return SmoothNone;
    Slot& m = MidSlots[slotIndex];
    auto copy = [&](Slot& dst, Image& pic)
    {
        dst.Drm.SrcW = dst.Drm.SrcH = 0;
        dst.FxValid = false;
        if (canvas || FxNow != ScreenFx::None)
            RecordFxCopy(vk, dst, pic, canvas, outScale, frame);
        else
            RecordPlainCopy(vk, dst, pic, frame);
    };
    copy(m, Smooth.First());
    s.HasLead = true;
    if (!second)
        return SmoothLead;
    copy(s, Smooth.Second());
    return SmoothBoth;
}

int VkPresent::PanelOverlays(VKRenderer& vk, int panel, const VkViewport& vp, VKRenderer::PanelOverlayQuad* q) const
{
    // (nothing on screen: one test. The copies never find them in what they
    // read: the renderer draws them only into a scanout image it writes itself)
    if (vk.OverlayEmpty())
        return 0;
    return vk.PanelOverlays(vp, Drm->Panel(panel).Quarters(), q, VKRenderer::kOverlaySlots);
}

void VkPresent::FxPush(FxParams& pc, int panel, int srcScale, const Image& img, u32 row, int layer,
                       const VkViewport& vp, bool turned) const
{
    pc = FxParams {};
    const float s = (float)srcScale;
    pc.SrcSize[0] = 256.0f * s;
    pc.SrcSize[1] = 192.0f * s;
    pc.DstSize[0] = vp.width;
    pc.DstSize[1] = vp.height;
    pc.Layer = layer;
    pc.Rotate180 = turned ? 1 : 0;
    pc.Code = FxNow | (FxCopyMode[panel] << 8);
    const DrmPanel& pq = Drm->Panel(panel);
    if (pq.QuarterTurn()) [[unlikely]]
    {
        // the upright screen's size, the turn for ScreenVS / ScreenFxFS, the tile taken at the
        // upright pixel (from the screen's top left), the grid on the upright width below
        pc.DstSize[0] = vp.height;
        pc.DstSize[1] = vp.width;
        pc.Rotate180 = pq.Quarters() == 1 ? 2 : 3;
    }
    const float vpW = pq.QuarterTurn() ? vp.height : vp.width, vpH = pq.QuarterTurn() ? vp.width : vp.height;
    // the screen at the top left of its part of the image (rows from `row`)
    pc.Map[0] = 1.0f / (float)img.Width;
    pc.Map[1] = 1.0f / (float)img.Height;
    pc.Map[2] = 0.0f;
    pc.Map[3] = (float)row / (float)img.Height;
    pc.Origins[2] = (s32)vp.x;
    pc.Origins[3] = (s32)vp.y;
    for (int c = 0; c < 3; c++)
        pc.Gain[c] = FxCopyGain[panel][c];
    pc.Gain[3] = (float)panel;
    // the tile repeats from the viewport's top left: (pixel - origin + 0.5) / size
    pc.TileMap[0] = 1.0f / (float)FxTileW;
    pc.TileMap[1] = 1.0f / (float)FxTileH;
    pc.TileMap[2] = -floorf(vp.x) / (float)FxTileW;
    pc.TileMap[3] = -floorf(vp.y) / (float)FxTileH;
    // the grid the effect resamples on: the largest whole scale of the DS
    // screen the viewport shows without shrinking it, never above the image's
    const float k = std::max(1.0f, floorf(floorf(vpW + 0.5f) / 256.0f + 0.001f));
    const float g = std::min(s, k);
    pc.Grid[0] = 256.0f * g;
    pc.Grid[1] = 192.0f * g;
    pc.Grid[2] = pc.Grid[3] = s / g;
    // the image is the grid and the screen on the panel at most twice its
    // size: a prescale pixel never reaches past an edge texel's centre, the
    // shader's short form (no clamp, the half texel in the offset)
    if (ScreenFx::Prescale(FxNow) > 0 && s == g && vpW <= 2.0f * pc.Grid[0] && vpH <= 2.0f * pc.Grid[1])
    {
        pc.Code |= 1 << 16;
        pc.Map[2] += 0.5f * pc.Map[0];
        pc.Map[3] += 0.5f * pc.Map[1];
    }
    // the image finer than the panel's pixels: each pixel averages the image
    // under it (SupersampleFx()), on the image's own grid
    else if (SupersampleFx() && 256.0f * s > floorf(vpW + 0.5f) + 0.5f)
    {
        pc.Grid[0] = 256.0f * s;
        pc.Grid[1] = 192.0f * s;
        pc.Grid[2] = pc.Grid[3] = 0.0f;
        pc.Code |= 1 << 17;
        // above 2:1 four fetches, a quarter of the pixel's footprint from its centre
        const float dx = pc.Grid[0] / floorf(vpW + 0.5f), dy = pc.Grid[1] / floorf(vpH + 0.5f);
        if (dx > 2.0f || dy > 2.0f)
        {
            pc.Code |= 1 << 18;
            pc.Grid[2] = 0.25f * dx;
            pc.Grid[3] = 0.25f * dy;
        }
    }
}

void VkPresent::RecordFxCopy(VKRenderer& vk, Slot& s, Image& src, bool canvas, int srcScale, int frame,
                             const u64 (*dirty)[3])
{
    Scheduler& sched = vk.GetScheduler();
    const int npanels = std::min(Drm->NumPanels(), 2);
    // the set first (a full pool starts over once the GPU is done with it)
    const VkDescriptorSet set = GetFxSet(vk, src.View);

    sched.EndPass();
    // the overlay's boxes over the top screen as the panel shows it
    OverlayList quads;
    int nquads = 0;
    int topPanel = -1;
    for (int i = 0; i < npanels && set; i++)
        if (i == Drm->TopPanel())
        {
            topPanel = i;
            nquads = NoOverlays ? 0 : PanelOverlays(vk, i, AreaOf(i, true).Vp, quads.data());
        }
    // (the panels' colour matrices: the boxes' pipelines with them, the pass's own below)
    ColourPass colour = set ? ColourNow() : ColourPass {};
    TakeBoxColour(quads.data(), nquads, colour, Drm->TopPanel());
    sched.UseSampled(src);
    sched.UseSampled(FxTile);
    sched.FlushBarriers();
    sched.Rec().Invalidate();

    FxDraw draws[kFxDraws] {};
    FxDraw whole[2] {};
    int n = 0, topDraw = -1;
    bool native = false;
    const bool keep = dirty != nullptr && set;
    for (int i = 0; i < npanels && set; i++)
    {
        const PanelArea a = AreaOf(i, true);
        native = native || a.W != Drm->Panel(i).ScanW || a.H != Drm->Panel(i).ScanH;
        // the DS screen panel i shows: the top screen's layer of the output,
        // or the part of the canvas at the panel's own row
        const bool top = i == Drm->TopPanel();
        const bool turned = Drm->Panel(i).MountDeg == 180;
        FxDraw d {};
        d.Area = {{0, (s32)a.Row}, {a.W, a.H}};
        d.Vp = a.Vp;
        d.Set = set;
        d.Panel = (u8)i;
        FxPush(d.Pc, i, srcScale, src, canvas ? Drm->PanelRow(i) : 0, canvas ? 0 : (top ? 0 : 1), a.Vp, turned);
        d.Pc.Frame = frame;
        whole[i] = d;
        if (!keep)
        {
            if (top)
                topDraw = n;
            draws[n++] = d;
            continue;
        }
        // only the rows of the screen whose picture reads a line drawn since
        // the image's last copy (the grid rows a pixel samples, with one to
        // spare either side), in bands of rows on the upright screen
        const u64* lines = dirty[top ? 0 : 1];
        // (a panel turned a quarter scans the upright screen's rows as columns: the
        // viewport's width is the upright height, and a band is a run of columns)
        const bool quarter = Drm->Panel(i).QuarterTurn();
        const int h = (int)((quarter ? a.Vp.width : a.Vp.height) + 0.5f);
        const float gridH = d.Pc.Grid[1], perLine = gridH / 192.0f;
        int bands = 0, b0[kFxBands], b1[kFxBands];
        int from = -1;
        for (int u = 0; u <= h; u++)
        {
            bool want = false;
            if (u < h)
            {
                const int k = (int)floorf(((float)u + 0.5f) * gridH / (float)h - 0.5f);
                const int la = std::max(0, (int)floorf((float)(k - 2) / perLine));
                const int lb = std::min(191, (int)floorf((float)(k + 3) / perLine));
                for (int l = la; l <= lb && !want; l++)
                    want = ((lines[l >> 6] >> (l & 63)) & 1) != 0;
            }
            if (want && from < 0)
                from = u;
            else if (!want && from >= 0)
            {
                if (bands < kFxBands)
                {
                    b0[bands] = from;
                    b1[bands] = u;
                    bands++;
                }
                else
                    b1[bands - 1] = u;      // (more runs than bands: the last band reaches over them)
                from = -1;
            }
        }
        for (int k = 0; k < bands; k++)
        {
            FxDraw& e = draws[n++];
            e = d;
            e.Load = true;
            if (quarter)
            {
                // upright row u is scan column u turned a quarter one way (ScreenFxFS
                // QuarterUpright(): Quarters() 1), column h - 1 - u the other way
                const int c0 = Drm->Panel(i).Quarters() == 1 ? b0[k] : h - b1[k];
                const int c1 = Drm->Panel(i).Quarters() == 1 ? b1[k] : h - b0[k];
                e.Area = {{(s32)a.Vp.x + c0, (s32)a.Vp.y}, {(u32)(c1 - c0), (u32)(a.Vp.height + 0.5f)}};
                continue;
            }
            // the band in the panel's scan order (a panel mounted upside down shows it turned)
            const int r0 = turned ? h - b1[k] : b0[k];
            const int r1 = turned ? h - b0[k] : b1[k];
            e.Area = {{(s32)a.Vp.x, (s32)a.Vp.y + r0}, {(u32)(a.Vp.width + 0.5f), (u32)(r1 - r0)}};
        }
    }
    // The overlay's boxes. A whole copy leaves none of the last ones: this
    // frame's go over it in the top panel's pass. An image whose picture is
    // kept still holds the boxes its last frame drew there: where they were
    // and where they go, the effect's picture is drawn again (those rectangles
    // only), then the boxes, one pass per group of rectangles that touch.
    // Unchanged boxes over rows the copy did not touch are left as they are
    // (a card standing still costs nothing).
    FxRects rects {};
    OverlayList order;
    {
        const uint64_t ver = vk.OverlayVersion();
        bool redo = !keep;
        if (!keep)
        {
            if (topDraw >= 0)
            {
                draws[topDraw].QuadFirst = 0;
                draws[topDraw].QuadCount = (u8)nquads;
            }
            order = quads;
        }
        else
        {
            redo = s.OvCount != nquads || (nquads > 0 && s.OvVersion != ver);
            // (a band drawn over a box wiped it there)
            for (int k = 0; k < n && !redo; k++)
                for (int q = 0; q < nquads && !redo; q++)
                {
                    const VkRect2D& a = draws[k].Area;
                    const VkRect2D& b = quads[q].Clip;
                    redo = a.offset.x < b.offset.x + (s32)b.extent.width && b.offset.x < a.offset.x + (s32)a.extent.width &&
                           a.offset.y < b.offset.y + (s32)b.extent.height && b.offset.y < a.offset.y + (s32)a.extent.height;
                }
        }
        if (keep && redo)
        {
            // the old boxes' and the new boxes' rectangles, each on its panel
            // and inside its screen (the black border stays as it is)
            // Items: the boxes' own rectangles (they place the passes and
            // carry the boxes) and the pieces of the old and new rectangles the
            // effect is drawn again under: the rows this frame's bands drew
            // already are left out (a scrolling game redraws every row: then
            // only the boxes are drawn)
            const int nBands = n;
            struct Item { VkRect2D R; int Panel; int Quad; int Group; bool Restore; };
            Item items[kFxPieces];
            int ni = 0;
            auto clip = [&](const VkRect2D& r, int pi, s32& x0, s32& y0, s32& x1, s32& y1)
            {
                const VkViewport& vp = whole[pi].Vp;
                x0 = std::max(r.offset.x, (s32)ceilf(vp.x));
                y0 = std::max(r.offset.y, (s32)ceilf(vp.y));
                x1 = std::min(r.offset.x + (s32)r.extent.width, (s32)floorf(vp.x + vp.width));
                y1 = std::min(r.offset.y + (s32)r.extent.height, (s32)floorf(vp.y + vp.height));
                return x1 > x0 && y1 > y0;
            };
            auto addRestore = [&](const VkRect2D& r, int pi)
            {
                s32 x0, y0, x1, y1;
                if (pi < 0 || pi >= npanels || !clip(r, pi, x0, y0, x1, y1))
                    return;
                const VkRect2D& part = whole[pi].Area;
                // walk down the rows, skipping the bands of this panel's part (across
                // the columns on a panel turned a quarter: its bands are runs of columns)
                const bool across = Drm->Panel(pi).QuarterTurn();
                const s32 v0 = across ? x0 : y0, v1 = across ? x1 : y1;
                s32 v = v0;
                while (v < v1 && ni < kFxPieces)
                {
                    s32 next = v1, skipTo = v;
                    for (int k = 0; k < nBands; k++)
                    {
                        const VkRect2D& b = draws[k].Area;
                        if (b.offset.y < part.offset.y || b.offset.y >= part.offset.y + (s32)part.extent.height)
                            continue;
                        const s32 b0 = across ? b.offset.x : b.offset.y;
                        const s32 b1 = b0 + (s32)(across ? b.extent.width : b.extent.height);
                        if (b0 <= v && b1 > v)
                            skipTo = std::max(skipTo, b1);
                        else if (b0 > v)
                            next = std::min(next, b0);
                    }
                    if (skipTo > v)
                    {
                        v = skipTo;
                        continue;
                    }
                    items[ni++] = across ? Item {{{v, y0}, {(u32)(next - v), (u32)(y1 - y0)}}, pi, -1, 0, true}
                                         : Item {{{x0, v}, {(u32)(x1 - x0), (u32)(next - v)}}, pi, -1, 0, true};
                    v = next;
                }
            };
            for (int k = 0; k < s.OvCount; k++)
                addRestore(s.OvRect[k], s.OvPanel[k]);
            for (int q = 0; q < nquads; q++)
                addRestore(quads[q].Clip, topPanel);
            for (int q = 0; q < nquads && ni < kFxPieces && topPanel >= 0; q++)
            {
                s32 x0, y0, x1, y1;
                if (clip(quads[q].Clip, topPanel, x0, y0, x1, y1))
                    items[ni++] = {{{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}}, topPanel, q, 0, false};
            }
            // groups: rectangles whose surroundings (a tile of 16 pixels around
            // them) meet, joined until no two groups meet
            struct Group { s32 X0, Y0, X1, Y1; int Panel; bool Live; };
            Group groups[kFxPieces];
            for (int k = 0; k < ni; k++)
            {
                const VkRect2D& r = items[k].R;
                groups[k] = {r.offset.x, r.offset.y, r.offset.x + (s32)r.extent.width, r.offset.y + (s32)r.extent.height,
                             items[k].Panel, true};
                items[k].Group = k;
            }
            for (bool joined = true; joined;)
            {
                joined = false;
                for (int g = 0; g < ni; g++)
                    for (int h = g + 1; h < ni && groups[g].Live; h++)
                    {
                        Group& A = groups[g];
                        Group& B = groups[h];
                        if (!B.Live || A.Panel != B.Panel || A.X0 > B.X1 + 16 || B.X0 > A.X1 + 16 || A.Y0 > B.Y1 + 16 ||
                            B.Y0 > A.Y1 + 16)
                            continue;
                        A.X0 = std::min(A.X0, B.X0);
                        A.Y0 = std::min(A.Y0, B.Y0);
                        A.X1 = std::max(A.X1, B.X1);
                        A.Y1 = std::max(A.Y1, B.Y1);
                        B.Live = false;
                        for (int k = 0; k < ni; k++)
                            if (items[k].Group == h)
                                items[k].Group = g;
                        joined = true;
                    }
            }
            int nr = 0, no = 0;
            for (int g = 0; g < ni && n < kFxDraws; g++)
            {
                if (!groups[g].Live)
                    continue;
                FxDraw& e = draws[n++];
                e = whole[groups[g].Panel];
                e.Load = true;
                e.RectsOnly = true;
                e.Area = {{groups[g].X0, groups[g].Y0}, {(u32)(groups[g].X1 - groups[g].X0), (u32)(groups[g].Y1 - groups[g].Y0)}};
                e.RectFirst = (u8)nr;
                e.QuadFirst = (u8)no;
                for (int k = 0; k < ni; k++)
                    if (items[k].Group == g && items[k].Restore)
                        rects.R[nr++] = items[k].R;
                // (the boxes in slot order)
                for (int q = 0; q < nquads; q++)
                    for (int k = 0; k < ni; k++)
                        if (items[k].Quad == q && items[k].Group == g)
                        {
                            order[no++] = quads[q];
                            break;
                        }
                e.RectCount = (u8)(nr - e.RectFirst);
                e.QuadCount = (u8)(no - e.QuadFirst);
            }
        }
        if (redo)
        {
            s.OvCount = nquads;
            for (int q = 0; q < nquads; q++)
            {
                s.OvRect[q] = quads[q].Clip;
                s.OvPanel[q] = topPanel;
            }
            s.OvVersion = ver;
        }
    }
    // the planes show the parts at the panels' size 1:1
    if (native && set)
    {
        const PanelArea a = AreaOf(0, true);
        s.Drm.SrcW = a.W;
        s.Drm.SrcH = a.H;
    }
    s.Target.Serial = sched.NextSerial();
    // (MELONDS_VK_PROFILE lists it as "fx-copy")
    sched.ProfileCopy("fx-copy", false);
    PlanFxPasses(draws, n, *Ctx, Width, Height);
    std::array<FxDraw, kFxDraws> list;
    std::copy(draws, draws + kFxDraws, list.begin());
    sched.Record([list, n, keep, image = s.Image, view = s.View, pipeline = FxPipeline, layout = FxLayout,
                  family = Ctx->QueueFamily, rects, order, colour, colourPipeline = ColourFxPipeline,
                  colourLayout = ColourFxLayout](VkCommandBuffer cmd)
    {
        RecordFxPass(cmd, image, view, family, list.data(), n, keep, pipeline, layout, rects, order.data(), colour,
                     colourPipeline, colourLayout);
    });
    sched.ProfileCopy("fx-copy", true);

    // (tests: the same draws into the image's readable shadow; not with the panels' colour
    // matrices in force, whose pipelines the draws below do not use)
    if (FxVerify && canvas && !colour.Set)
    {
        if (!s.FxShadow)
        {
            ImageDesc sd;
            sd.Format = VK_FORMAT_R8G8B8A8_UNORM;
            sd.Width = Width;
            sd.Height = Height;
            sd.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            if (!sched.CreateImage(s.FxShadow, sd))
                s.FxShadow = Image {};
        }
        for (int k = 0; k < n && s.FxShadow; k++)
        {
            const FxDraw& d = draws[k];
            sched.EndPass();
            sched.UseSampled(src);
            sched.UseSampled(FxTile);
            PassDesc pass;
            pass.Name = "fx-verify";
            pass.Color[0] = &s.FxShadow;
            pass.NumColor = 1;
            pass.Area = d.Area;
            pass.Clear = !d.Load;
            pass.ClearValue[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
            sched.BeginPass(pass);
            Recorder& cmd = sched.Rec();
            VkRect2D sc = d.Area;
            cmd.SetViewport(0, 1, &d.Vp);
            cmd.SetScissor(0, 1, &sc);
            cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, FxPipeline);
            cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, FxLayout, 0, 1, &d.Set, 0, nullptr);
            cmd.PushConstants(FxLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(d.Pc), &d.Pc);
            cmd.Draw(3, 1, 0, 0);
            sched.EndPass();
        }
        // (and the boxes, as the image gets them)
        if (nquads > 0 && s.FxShadow)
        {
            s32 x0 = quads[0].Clip.offset.x, y0 = quads[0].Clip.offset.y;
            s32 x1 = x0 + (s32)quads[0].Clip.extent.width, y1 = y0 + (s32)quads[0].Clip.extent.height;
            for (int q = 1; q < nquads; q++)
            {
                const VkRect2D& c = quads[q].Clip;
                x0 = std::min(x0, c.offset.x);
                y0 = std::min(y0, c.offset.y);
                x1 = std::max(x1, c.offset.x + (s32)c.extent.width);
                y1 = std::max(y1, c.offset.y + (s32)c.extent.height);
            }
            PassDesc pass;
            pass.Name = "fx-verify-boxes";
            pass.Color[0] = &s.FxShadow;
            pass.NumColor = 1;
            pass.Area = {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}};
            pass.Clear = false;
            sched.BeginPass(pass);
            Recorder& cmd = sched.Rec();
            for (int q = 0; q < nquads; q++)
            {
                const OverlayQuad& b = quads[q];
                cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, b.Pipeline);
                cmd.SetViewport(0, 1, &b.Vp);
                cmd.SetScissor(0, 1, &b.Clip);
                if (b.Set)
                    cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, b.Layout, 0, 1, &b.Set, 0, nullptr);
                if (b.PushBytes)
                    cmd.PushConstants(b.Layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, b.PushBytes, b.Push);
                cmd.Draw(3, 1, 0, 0);
            }
            sched.EndPass();
        }
        FxLastSlot = (int)(&s - Slots.data());
    }
}

bool VkPresent::ShotPanels(VKRenderer& vk, const std::string& prefix, const std::vector<int>& fxs)
{
    Image& out = vk.GetOutput();
    if (!out || !vk.OutputValid() || out.Layers < 2 || !FxPipeline)
        return false;
    Scheduler& sched = vk.GetScheduler();
    const int fxNow = FxNow;
    bool ok = true;
    // the panels' pictures of each effect in turn (its factor tiles made for it)
    struct Target { Image Img; melonDS::Vulkan::Buffer Buf; PanelArea A; bool Turned, Top; };
    Target tg[2];
    const int npanels = std::min(Drm->NumPanels(), 2);
    for (int i = 0; i < npanels && ok; i++)
    {
        // the panel at its own size, drawn as the copy pass draws its part
        // (the part's origin at 0, 0), in the panel's scan order
        Target& t = tg[i];
        t.A = AreaOf(i, true);
        t.A.Vp.y -= (float)t.A.Row;
        t.A.Row = 0;
        t.Turned = Drm->Panel(i).MountDeg == 180;
        t.Top = i == Drm->TopPanel();
        ImageDesc d;
        d.Format = VK_FORMAT_R8G8B8A8_UNORM;
        d.Width = t.A.W;
        d.Height = t.A.H;
        d.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        ok = sched.CreateImage(t.Img, d) &&
             sched.CreateBuffer(t.Buf, (VkDeviceSize)t.A.W * t.A.H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true) && t.Buf.Map;
    }
    if (Sets.size() + 1 > kMaxSets)
    {
        sched.WaitIdle();
        vkResetDescriptorPool(Ctx->Device, Pool, 0);
        Sets.clear();
    }
    const VkDescriptorSet setNearest = ok ? GetSet(out.View, SamplerNearest) : VK_NULL_HANDLE;
    const VkDescriptorSet setLinear = ok ? GetSet(out.View, SamplerLinear) : VK_NULL_HANDLE;
    ok = ok && setNearest && setLinear;
    // (the effect in force from the canvas first, while its tiles are made)
    struct Job { int Fx; bool FromCanvas; };
    std::vector<Job> jobs;
    if (ok && Canvas && CanvasShown > 0 && fxNow != ScreenFx::None)
        jobs.push_back({fxNow, true});
    for (int fx : fxs)
        if (ok && fx >= 0 && fx < ScreenFx::Count)
            jobs.push_back({fx, false});
    for (const Job& job : jobs)
    {
        const int fx = job.Fx;
        Image& src = job.FromCanvas ? Canvas : out;
        if (FxNow != fx || !job.FromCanvas)
        {
            FxNow = fx;
            BuildFxTiles(vk);
        }
        const VkDescriptorSet setFx = fx ? GetFxSet(vk, src.View) : VK_NULL_HANDLE;
        for (int i = 0; i < npanels; i++)
        {
            Target& t = tg[i];
            sched.EndPass();
            // (the overlay's boxes as Present() draws them over this picture)
            OverlayList quads;
            const int nquads = t.Top ? PanelOverlays(vk, i, t.A.Vp, quads.data()) : 0;
            sched.UseSampled(src);
            if (fx)
                sched.UseSampled(FxTile);
            PassDesc pass;
            pass.Name = "fx-shot";
            pass.Color[0] = &t.Img;
            pass.NumColor = 1;
            pass.Area = {{0, 0}, {t.A.W, t.A.H}};
            pass.Clear = true;
            pass.ClearValue[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
            sched.BeginPass(pass);
            Recorder& cmd = sched.Rec();
            VkRect2D sc = pass.Area;
            cmd.SetViewport(0, 1, &t.A.Vp);
            cmd.SetScissor(0, 1, &sc);
            if (fx == ScreenFx::None)
            {
                // None through the copy pass (exact multiples and NoneNearest
                // nearest, else linear, as Present() samples): what the planes' scaling stands in for
                ScreenParams pc {};
                pc.SrcSize[0] = (float)out.Width;
                pc.SrcSize[1] = (float)out.Height;
                pc.DstSize[0] = t.A.Vp.width;
                pc.DstSize[1] = t.A.Vp.height;
                pc.Layer = t.Top ? 0 : 1;
                pc.Rotate180 = t.Turned ? 1 : 0;
                const bool exact = ((u32)t.A.Vp.width % out.Width) == 0 && ((u32)t.A.Vp.height % out.Height) == 0;
                const bool up = !exact && NoneNearestUp(out, t.A.Vp.width, t.A.Vp.height);
                pc.Pad = up ? 1 : 0;
                VkDescriptorSet set = exact || up ? setNearest : setLinear;
                cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, Pipeline);
                cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, Layout, 0, 1, &set, 0, nullptr);
                cmd.PushConstants(Layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
            }
            else
            {
                // as RecordFxCopy() draws it (the canvas: the panel's part, from its top left)
                FxParams pc;
                if (job.FromCanvas)
                    FxPush(pc, i, CanvasShown, src, Drm->PanelRow(i), 0, t.A.Vp, t.Turned);
                else
                    FxPush(pc, i, (int)(out.Width / 256), src, 0, t.Top ? 0 : 1, t.A.Vp, t.Turned);
                pc.Origins[2] = (s32)t.A.Vp.x;
                pc.Origins[3] = (s32)t.A.Vp.y;
                VkDescriptorSet set = setFx;
                cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, FxPipeline);
                cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, FxLayout, 0, 1, &set, 0, nullptr);
                cmd.PushConstants(FxLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
            }
            cmd.Draw(3, 1, 0, 0);
            for (int q = 0; q < nquads; q++)
            {
                const OverlayQuad& b = quads[q];
                cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, b.Pipeline);
                cmd.SetViewport(0, 1, &b.Vp);
                cmd.SetScissor(0, 1, &b.Clip);
                if (b.Set)
                    cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, b.Layout, 0, 1, &b.Set, 0, nullptr);
                if (b.PushBytes)
                    cmd.PushConstants(b.Layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, b.PushBytes, b.Push);
                cmd.Draw(3, 1, 0, 0);
            }
            sched.EndPass();
            sched.UseTransferSrc(t.Img);
            VkBufferImageCopy r {};
            r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            r.imageSubresource.layerCount = 1;
            r.imageExtent = {t.A.W, t.A.H, 1};
            sched.Rec().CopyImageToBuffer(t.Img.Img, t.Img.Layout, t.Buf.Buf, 1, &r);
            sched.UseHostReadBuffer(t.Buf.Buf);
            const u64 tick = sched.Submit();
            sched.Wait(tick);
            if (!t.Buf.Coherent)
            {
                VkMappedMemoryRange range {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
                range.memory = t.Buf.Mem;
                range.size = VK_WHOLE_SIZE;
                vkInvalidateMappedMemoryRanges(Ctx->Device, 1, &range);
            }
            char name[64];
            snprintf(name, sizeof(name), "%s_fx%02d_%s_%s.ppm", job.FromCanvas ? "_canvas" : "", fx, ScreenFx::Name(fx),
                     t.Top ? "top" : "bottom");
            const bool wrote = WritePpm(prefix + name, t.Buf.Map, t.A.W, t.A.H, t.Turned);
            ok = ok && wrote;
            fprintf(stderr, "shot: %s%s %ux%u%s\n", prefix.c_str(), name, t.A.W, t.A.H, wrote ? "" : " FAILED");
        }
    }
    // (tests: what the copies of the changed rows made of the canvas, the
    // image the last canvas frame went to, each panel's part)
    if (ok && FxVerify && FxLastSlot >= 0 && FxLastSlot < (int)Slots.size() && Slots[FxLastSlot].FxShadow)
    {
        Image& sh = Slots[FxLastSlot].FxShadow;
        for (int i = 0; i < npanels; i++)
        {
            Target& t = tg[i];
            const PanelArea a = AreaOf(i, true);
            sched.EndPass();
            sched.UseTransferSrc(sh);
            VkBufferImageCopy r {};
            r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            r.imageSubresource.layerCount = 1;
            r.imageOffset = {0, (s32)a.Row, 0};
            r.imageExtent = {t.A.W, t.A.H, 1};
            sched.Rec().CopyImageToBuffer(sh.Img, sh.Layout, t.Buf.Buf, 1, &r);
            sched.UseHostReadBuffer(t.Buf.Buf);
            const u64 tick = sched.Submit();
            sched.Wait(tick);
            if (!t.Buf.Coherent)
            {
                VkMappedMemoryRange range {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
                range.memory = t.Buf.Mem;
                range.size = VK_WHOLE_SIZE;
                vkInvalidateMappedMemoryRanges(Ctx->Device, 1, &range);
            }
            char name[64];
            snprintf(name, sizeof(name), "_slot_fx%02d_%s_%s.ppm", fxNow, ScreenFx::Name(fxNow), t.Top ? "top" : "bottom");
            const bool wrote = WritePpm(prefix + name, t.Buf.Map, t.A.W, t.A.H, t.Turned);
            ok = ok && wrote;
            fprintf(stderr, "shot: %s%s %ux%u%s\n", prefix.c_str(), name, t.A.W, t.A.H, wrote ? "" : " FAILED");
        }
    }
    for (Target& t : tg)
    {
        if (t.Buf.Buf) sched.DestroyBuffer(t.Buf);
        if (t.Img) sched.DestroyImage(t.Img);
    }
    // the effect in force again
    if (FxNow != fxNow)
    {
        FxNow = fxNow;
        BuildFxTiles(vk);
    }
    return ok;
}

bool VkPresent::ShotScanout(VKRenderer& vk, const std::string& prefix)
{
    if (!ScanoutReadable || LastSlot < 0 || LastSlot >= (int)Slots.size())
        return false;
    Scheduler& sched = vk.GetScheduler();
    Slot& s = Slots[LastSlot];
    melonDS::Vulkan::Buffer buf;
    if (!sched.CreateBuffer(buf, (VkDeviceSize)Width * Height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true) || !buf.Map)
        return false;
    // (the frame in it is complete before it is read)
    sched.EndPass();
    sched.WaitIdle();
    sched.FlushBarriers();
    sched.Rec().Invalidate();
    sched.Record([image = s.Image, target = buf.Buf, w = Width, h = Height, family = Ctx->QueueFamily](VkCommandBuffer cmd)
    {
        // back from the display's side as it is, read, and handed over again: the planes
        // keep scanning it all the while
        VkImageMemoryBarrier2 b {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
        b.srcAccessMask = 0;
        b.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        b.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
        b.dstQueueFamilyIndex = family;
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cmd, &dep);
        VkBufferImageCopy r {};
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.imageExtent = {w, h, 1};
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target, 1, &r);
        b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        b.srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
        b.dstAccessMask = 0;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = family;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
        vkCmdPipelineBarrier2(cmd, &dep);
    });
    sched.UseHostReadBuffer(buf.Buf);
    const u64 tick = sched.Submit();
    sched.Wait(tick);
    if (!buf.Coherent)
    {
        VkMappedMemoryRange range {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = buf.Mem;
        range.size = VK_WHOLE_SIZE;
        vkInvalidateMappedMemoryRanges(Ctx->Device, 1, &range);
    }
    bool ok = true;
    std::vector<u8> part;
    for (int i = 0; i < std::min(Drm->NumPanels(), 2); i++)
    {
        // the rectangle of the panel's part its plane shows (a panel turned a quarter: as it
        // scans, the picture's top along the first column)
        const DrmPanel& p = Drm->Panel(i);
        const u32 w = std::min(s.Drm.SrcW ? s.Drm.SrcW : p.ScanW, Width);
        const u32 h = std::min(s.Drm.SrcH ? s.Drm.SrcH : p.ScanH, Height - std::min(Height, Drm->PanelRow(i)));
        part.resize((size_t)w * h * 4);
        for (u32 y = 0; y < h; y++)
            memcpy(part.data() + (size_t)y * w * 4, buf.Map + ((size_t)(Drm->PanelRow(i) + y) * Width) * 4, (size_t)w * 4);
        const std::string name = std::string("_scanout_") + (i == Drm->TopPanel() ? "top" : "bottom") + ".ppm";
        const bool wrote = w && h && WritePpm(prefix + name, part.data(), w, h, p.MountDeg == 180);
        ok = ok && wrote;
        fprintf(stderr, "shot: %s%s %ux%u panel %d%s%s\n", prefix.c_str(), name.c_str(), w, h, i,
                i == Drm->PrimaryPanel() ? " (GammaOS top)" : " (GammaOS bottom)", wrote ? "" : " FAILED");
    }
    sched.DestroyBuffer(buf);
    return ok;
}

void VkPresent::RecordRelease(VKRenderer& vk, Slot& s)
{
    Scheduler& sched = vk.GetScheduler();
    sched.EndPass();
    sched.FlushBarriers();
    sched.Rec().Invalidate();
    sched.Record([image = s.Image, layout = s.Target.Layout, family = Ctx->QueueFamily](VkCommandBuffer cmd)
    {
        VkImageMemoryBarrier2 rel {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        rel.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        rel.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        rel.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
        rel.dstAccessMask = 0;
        rel.oldLayout = layout;
        rel.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        rel.srcQueueFamilyIndex = family;
        rel.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
        rel.image = image;
        rel.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &rel;
        vkCmdPipelineBarrier2(cmd, &dep);
    });
}

// The driver sets a scanout image up the first time a pass renders to it:
// on the Mali-G52 18 to 21 ms of CPU on the render worker, inside the hand
// over of the first frame, with the emulation thread waiting for the worker
// behind it. Every slot is rendered to once here, the way the frames do it
// (the renderer's composition pass straight into the image, or the copy
// pass, then the release to the display engine and the hand over with its
// sync file), before the first frame; the images are never on screen yet
void VkPresent::WarmUp(VKRenderer& vk)
{
    Scheduler& sched = vk.GetScheduler();
    // (a panel's colour matrix set before the game started: the frames take the copy pass)
    PollColour(vk);
    const bool direct = DirectPossible(vk);
    for (int i = 0; i < (int)Slots.size(); i++)
    {
        Slot& s = Slots[i];
        if (direct)
        {
            Image& t = Target(i);
            t.Layout = VK_IMAGE_LAYOUT_UNDEFINED;
            t.Stages = 0;
            t.Access = 0;
            t.Written = false;
            t.VisibleStages = 0;
            t.VisibleAccess = 0;
            t.WriteStages = 0;
            t.WriteAccess = 0;
            PassDesc pass;
            pass.Name = "warm-scanout";
            pass.Color[0] = &t;
            pass.NumColor = 1;
            pass.Area = {{0, 0}, {Width, Height}};
            pass.LoadDiscard = true;
            sched.BeginPass(pass);
            sched.EndPass();
            RecordRelease(vk, s);
        }
        else
        {
            sched.EndPass();
            sched.FlushBarriers();
            sched.Rec().Invalidate();
            s.Target.Serial = sched.NextSerial();
            sched.Record([image = s.Image, view = s.View, w = Width, h = Height, family = Ctx->QueueFamily](VkCommandBuffer cmd)
            {
                RecordScreenPass(cmd, image, view, w, h, family, nullptr, 0, VK_NULL_HANDLE, VK_NULL_HANDLE);
            });
        }
        SubmitAndHandOver(vk, s, [](int fence, const PresentTiming&)
        {
            if (fence >= 0)
                close(fence);
        });
    }
}

void VkPresent::SubmitAndHandOver(VKRenderer& vk, Slot& s, PresentDone done)
{
    Scheduler& sched = vk.GetScheduler();
    VkDevice dev = Ctx->Device;
    VkSemaphore timeline = sched.TimelineSemaphore();
    // every hand over goes through the worker queue, behind the commands of
    // its own frame: the flips reach the caller in frame order whichever path
    // a frame takes, also while the export failure below switches paths with
    // frames of the old path still queued
    if (!SyncFdOk.load(std::memory_order_acquire))
    {
        // a binary semaphore nobody unsignals must not be signalled again
        const u64 tick = sched.Submit(VK_NULL_HANDLE, 0, VK_NULL_HANDLE);
        sched.Post([this, timeline, tick, done = std::move(done)]() mutable
        {
            PresentTiming t;
            t.SubmitUs = NowUs();
            WaiterTimeline = timeline;
            QueueCompletion(tick, t, std::move(done));
        });
        return;
    }
    // The driver takes a millisecond and more over a submission that signals
    // a semaphore whose payload is exported as a sync file, the GPU starting
    // on its work only after that: the frame's commands go out on their own
    // and the semaphore is signalled by a submission of its own right behind
    // (a signal waits for all the work submitted before it), which costs the
    // same while the GPU already runs the frame (MELONDS_VK_SPLITSIGNAL=0:
    // one submission)
    static const bool split = !(getenv("MELONDS_VK_SPLITSIGNAL") && getenv("MELONDS_VK_SPLITSIGNAL")[0] == '0');
    const u64 tick = split ? sched.Submit() : sched.Submit(VK_NULL_HANDLE, 0, s.Done, false);

    // the sync file export needs the signal pending: it runs on the worker
    // right after the submission, and so does the hand over to the caller
    sched.Post([this, sem = s.Done, dev, timeline, tick, queue = Ctx->Queue, done = std::move(done)]() mutable
    {
        if (split)
        {
            VkSemaphoreSubmitInfo sig {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
            sig.semaphore = sem;
            sig.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            VkSubmitInfo2 si {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
            si.signalSemaphoreInfoCount = 1;
            si.pSignalSemaphoreInfos = &sig;
            VkResult sr = vkQueueSubmit2(queue, 1, &si, VK_NULL_HANDLE);
            if (sr != VK_SUCCESS)
            {
                // nothing will signal the semaphore: the waiter path from here on
                static bool logged = false;
                if (!logged)
                {
                    logged = true;
                    fprintf(stderr, "vk: signal submission failed: %s, waiting on the CPU instead\n", ResultString(sr));
                }
                SyncFdOk.store(false, std::memory_order_release);
                PresentTiming t;
                t.SubmitUs = NowUs();
                WaiterTimeline = timeline;
                QueueCompletion(tick, t, std::move(done));
                return;
            }
        }
        PresentTiming t;
        t.SubmitUs = NowUs();
        VkSemaphoreGetFdInfoKHR sfi {VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
        sfi.semaphore = sem;
        sfi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
        int fd = -1;
        VkResult res = pGetSemaphoreFd(dev, &sfi, &fd);
        if (res != VK_SUCCESS)
        {
            // no sync file: the waiter thread hands the frame over once it is
            // complete, and every later one behind it
            static bool logged = false;
            if (!logged)
            {
                logged = true;
                fprintf(stderr, "vk: vkGetSemaphoreFdKHR failed: %s, waiting on the CPU instead\n", ResultString(res));
            }
            // this slot's Done stays signalled with no waiter: stop signalling any of them
            SyncFdOk.store(false, std::memory_order_release);
            WaiterTimeline = timeline;
            QueueCompletion(tick, t, std::move(done));
            return;
        }
        done(fd, t);
    });
}

// Ordering: every hand over is decided on the render worker in Present()
// order. The sync file ones call `done` right there; from the first failed
// export on, every frame goes through this FIFO instead, and the worker's
// earlier direct calls all returned before that first entry was queued
void VkPresent::QueueCompletion(uint64_t tick, const PresentTiming& t, PresentDone done)
{
    std::lock_guard<std::mutex> lk(WaiterLock);
    if (!Waiter.joinable())
    {
        WaiterQuit = false;
        Waiter = std::thread([this] { WaiterLoop(); });
    }
    WaiterQueue.push_back(PendingDone {tick, t, std::move(done)});
    WaiterCv.notify_one();
}

void VkPresent::WaiterLoop()
{
    pthread_setname_np(pthread_self(), "mn-vkwait");
    if (WaiterPrio > 0)
    {
        sched_param sp {};
        sp.sched_priority = WaiterPrio;
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0)
            fprintf(stderr, "vk: waiter SCHED_FIFO %d denied: %s\n", WaiterPrio, strerror(errno));
    }
    std::unique_lock<std::mutex> lk(WaiterLock);
    for (;;)
    {
        WaiterCv.wait(lk, [this] { return WaiterQuit || !WaiterQueue.empty(); });
        if (WaiterQueue.empty())
            break;
        PendingDone p = std::move(WaiterQueue.front());
        WaiterQueue.pop_front();
        WaiterBusy = true;
        VkSemaphore timeline = WaiterTimeline;
        lk.unlock();
        WaitTick(Ctx->Device, timeline, p.Tick);
        p.Timing.DoneUs = NowUs();
        p.Done(-1, p.Timing);
        lk.lock();
        WaiterBusy = false;
        if (WaiterQueue.empty())
            WaiterIdleCv.notify_all();
    }
}

void VkPresent::StopWaiter()
{
    {
        std::lock_guard<std::mutex> lk(WaiterLock);
        WaiterQuit = true;
        WaiterCv.notify_one();
    }
    if (Waiter.joinable())
        Waiter.join();
    WaiterQueue.clear();
}

void VkPresent::WaitQueued(VKRenderer& vk)
{
    vk.GetScheduler().SyncWorker();
    // and the hand overs the worker passed on to the waiter
    std::unique_lock<std::mutex> lk(WaiterLock);
    WaiterIdleCv.wait(lk, [this] { return WaiterQueue.empty() && !WaiterBusy; });
}

bool VkPresent::Rebuild(VKRenderer& vk)
{
    Scheduler& sched = vk.GetScheduler();
    WaitQueued(vk);
    sched.WaitIdle();
    const int n = (int)Slots.size();
    const uint32_t oldW = Width, oldH = Height;
    const int fx = FxNow;
    for (Slot& s : Slots)
    {
        if (s.FxShadow)
            sched.DestroyImage(s.FxShadow);
        s.FxShadow = Image {};
        Retired.push_back(s);
    }
    Slots.assign(n, Slot {});
    // (the in-between images go with the slots; made again below for the new size)
    const bool smoothWas = SmoothOn;
    for (Slot& m : MidSlots)
        Retired.push_back(m);
    MidSlots.clear();
    SmoothOn = false;
    if (Smooth.Ready())
        Smooth.ForgetSources(sched);
    // everything that names the old images or the canvas
    if (Canvas)
        sched.DestroyImage(Canvas);
    Canvas = Image {};
    CanvasFrame = false;
    CanvasShown = 0;
    FxLastSlot = -1;
    if (FxPool)
        vkResetDescriptorPool(Ctx->Device, FxPool, 0);
    FxSets.clear();
    if (Pool)
        vkResetDescriptorPool(Ctx->Device, Pool, 0);
    Sets.clear();

    bool ok = false;
    for (int attempt = 0; attempt < 2 && !ok; attempt++)
    {
        if (attempt == 1)
        {
            if (!Drm->PlanesScale())
                break;
            fprintf(stderr, "vk: the planes do not scale %ux%u to the panels, images of the panel size\n", Width, Height / 2);
            Drm->Reshape(0, 0, Drm->TopPanel());
        }
        Width = Drm->BufferWidth();
        Height = Drm->BufferHeight();
        ok = true;
        for (int i = 0; i < n && ok; i++)
            ok = ChosenExported ? CreateSlot(Slots[i], {ChosenModifier}) : CreateSlotImported(Slots[i], ChosenModifier);
        ok = ok && Drm->TestConfig(Slots[0].Drm);
        if (!ok)
            for (Slot& sl : Slots)
                DestroySlot(sl);
    }
    if (!ok)
    {
        // (the old images again, and the layout they were made for)
        fprintf(stderr, "vk: no scanout image of the new size could be made, the old ones stay\n");
        Slots.assign(Retired.begin(), Retired.begin() + n);
        MidSlots.assign(Retired.begin() + n, Retired.end());
        Retired.clear();
        SmoothOn = smoothWas && MidSlots.size() == Slots.size();
        Width = oldW;
        Height = oldH;
        Drm->Reshape(oldW, oldH / 2, Drm->TopPanel());
    }
    else
        fprintf(stderr, "vk: %d scanout images %ux%u made again (modifier 0x%llx)\n", n, Width, Height,
                (unsigned long long)ChosenModifier);
    // the canvas and the factors for the sizes in force (SetFx() makes them again)
    FxBuilt = false;
    FxNow = ScreenFx::None;
    SetFx(vk, fx);
    if (ok)
        WarmUp(vk);
    if (ok && smoothWas)
        SetSmoothing(vk, true);
    return ok;
}

void VkPresent::ScreensMoved(VKRenderer& vk)
{
    WaitQueued(vk);
    // (the factors and the canvas pictures of the images follow the panels)
    BuildFxTiles(vk);
}

void VkPresent::ReleaseRetired()
{
    if (Retired.empty())
        return;
    const uint32_t shown = Drm->ShownFbNow();
    for (const Slot& s : Retired)
        if (s.Drm.FbId && s.Drm.FbId == shown)
            return;
    // (the GPU is done with them: Rebuild() waited, and no frame was drawn into them since)
    for (Slot& s : Retired)
        DestroySlot(s);
    Retired.clear();
    fprintf(stderr, "vk: the old scanout images are freed\n");
}

void VkPresent::DestroySlot(Slot& s)
{
    VkDevice dev = Ctx->Device;
    if (Drm) Drm->ReleaseBuffer(s.Drm);
    if (s.Drm.DmaBufFd >= 0) close(s.Drm.DmaBufFd);
    if (s.Done) vkDestroySemaphore(dev, s.Done, nullptr);
    if (s.View) vkDestroyImageView(dev, s.View, nullptr);
    if (s.Image) vkDestroyImage(dev, s.Image, nullptr);
    if (s.Mem) vkFreeMemory(dev, s.Mem, nullptr);
    s = Slot {};
}

void VkPresent::Shutdown(Scheduler* sched)
{
    if (!Ctx)
        return;
    VkDevice dev = Ctx->Device;
    if (sched)
        sched->SyncWorker();
    // the queued hand overs still run (the frames complete), then the thread ends
    StopWaiter();
    if (sched)
        sched->WaitIdle();
    else
        vkDeviceWaitIdle(dev);
    for (Slot& s : Slots)
    {
        if (s.FxShadow && sched)
            sched->DestroyImage(s.FxShadow);
        DestroySlot(s);
    }
    Slots.clear();
    for (Slot& s : MidSlots)
        DestroySlot(s);
    MidSlots.clear();
    if (sched)
        Smooth.Shutdown(*sched);
    for (Slot& s : Retired)
        DestroySlot(s);
    Retired.clear();
    if (Canvas && sched)
        sched->DestroyImage(Canvas);
    Canvas = Image {};
    if (FxTile && sched)
        sched->DestroyImage(FxTile);
    FxTile = Image {};
    if (FxPool) vkDestroyDescriptorPool(dev, FxPool, nullptr);
    if (FxSetLayout) vkDestroyDescriptorSetLayout(dev, FxSetLayout, nullptr);
    if (SamplerRepeat) vkDestroySampler(dev, SamplerRepeat, nullptr);
    FxPool = VK_NULL_HANDLE; FxSetLayout = VK_NULL_HANDLE; SamplerRepeat = VK_NULL_HANDLE;
    FxSets.clear();
    if (ColourPipeline) vkDestroyPipeline(dev, ColourPipeline, nullptr);
    if (ColourFxPipeline) vkDestroyPipeline(dev, ColourFxPipeline, nullptr);
    if (ColourFS) vkDestroyShaderModule(dev, ColourFS, nullptr);
    if (ColourFxFS) vkDestroyShaderModule(dev, ColourFxFS, nullptr);
    if (ColourLayout) vkDestroyPipelineLayout(dev, ColourLayout, nullptr);
    if (ColourFxLayout) vkDestroyPipelineLayout(dev, ColourFxLayout, nullptr);
    ColourPipeline = ColourFxPipeline = VK_NULL_HANDLE;
    ColourFS = ColourFxFS = VK_NULL_HANDLE;
    ColourLayout = ColourFxLayout = VK_NULL_HANDLE;
    ColourOn = ColourMoved = ColourTried = false;
    PanelColour::Shutdown(sched);
    if (FxPipeline) vkDestroyPipeline(dev, FxPipeline, nullptr);
    if (FxFS) vkDestroyShaderModule(dev, FxFS, nullptr);
    if (FxLayout) vkDestroyPipelineLayout(dev, FxLayout, nullptr);
    FxPipeline = VK_NULL_HANDLE; FxFS = VK_NULL_HANDLE; FxLayout = VK_NULL_HANDLE;
    if (Pipeline) vkDestroyPipeline(dev, Pipeline, nullptr);
    if (VS) vkDestroyShaderModule(dev, VS, nullptr);
    if (FS) vkDestroyShaderModule(dev, FS, nullptr);
    if (Layout) vkDestroyPipelineLayout(dev, Layout, nullptr);
    if (SetLayout) vkDestroyDescriptorSetLayout(dev, SetLayout, nullptr);
    if (Pool) vkDestroyDescriptorPool(dev, Pool, nullptr);
    if (SamplerNearest) vkDestroySampler(dev, SamplerNearest, nullptr);
    if (SamplerLinear) vkDestroySampler(dev, SamplerLinear, nullptr);
    Pipeline = VK_NULL_HANDLE; VS = FS = VK_NULL_HANDLE; Layout = VK_NULL_HANDLE;
    SetLayout = VK_NULL_HANDLE; Pool = VK_NULL_HANDLE; SamplerNearest = SamplerLinear = VK_NULL_HANDLE;
    Sets.clear();
    Ctx = nullptr;
}

}
