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

#include "PerfOverlay.h"
#include "PanelColour.h"

#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>

namespace MelonNano
{

using namespace melonDS;
using namespace melonDS::Vulkan;

static const u32 kOverlayVS_spv[] =
#include "frontend_shaders/OverlayVS.spv.inc"
;
static const u32 kOverlayFS_spv[] =
#include "frontend_shaders/OverlayFS.spv.inc"
;
// (with the panel's colour matrix, shaders/PanelColour.glsl)
static const u32 kOverlayColourFS_spv[] =
#include "frontend_shaders/OverlayFS_Colour.spv.inc"
;

namespace
{
// OverlayFS push constants
constexpr int kMaxCols = 16, kMaxRows = 7;
// text colours of a row (4 bits per row in OverlayParams::Tints)
enum Tint : u32 { White = 0, Cyan = 1, Green = 2, Red = 3, Amber = 4 };
struct OverlayParams
{
    u32 Flags;
    u32 Cols;
    u32 Rows;
    u32 Tints;
    u32 Text[28];
};
static_assert(sizeof(OverlayParams) <= sizeof(VKRenderer::OverlayDraw::Push), "overlay push constants");
static_assert(kMaxCols * kMaxRows <= 28 * 4, "overlay text size");
}

void PerfOverlay::Init(Context& ctx)
{
    Ctx = &ctx;
    Builder = std::thread([this]()
    {
        pthread_setname_np(pthread_self(), "mn-overlay");
        Built = CreatePipeline();
    });
}

bool PerfOverlay::Ready()
{
    if (Builder.joinable())
        Builder.join();
    return Built && Pipeline;
}

bool PerfOverlay::CreatePipeline()
{
    VkDevice dev = Ctx->Device;
    VkPushConstantRange range {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(OverlayParams)};
    VkPipelineLayoutCreateInfo pl {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(dev, &pl, nullptr, &Layout) != VK_SUCCESS)
    {
        fprintf(stderr, "overlay: pipeline layout creation failed\n");
        return false;
    }
    VS = CreateShaderModule(*Ctx, ShaderBlob {kOverlayVS_spv, sizeof(kOverlayVS_spv)});
    FS = CreateShaderModule(*Ctx, ShaderBlob {kOverlayFS_spv, sizeof(kOverlayFS_spv)});
    if (!VS || !FS)
    {
        fprintf(stderr, "overlay: shader creation failed\n");
        return false;
    }
    PipelineDesc pd;
    pd.VS = VS;
    pd.FS = FS;
    pd.Layout = Layout;
    pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
    BlendState b;
    b.Enable = true;
    b.SrcColor = VK_BLEND_FACTOR_SRC_ALPHA;
    b.DstColor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    // the image's alpha stays what the frame wrote (the planes may blend with it)
    b.WriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    pd.Blend = {b};
    Pipeline = CreateGraphicsPipeline(*Ctx, VK_NULL_HANDLE, pd);
    if (!Pipeline)
    {
        fprintf(stderr, "overlay: pipeline creation failed\n");
        return false;
    }
    // the same box with the panel's colour matrix, should one ever be in force: the
    // matrix's set is the pipeline's only one
    PanelColour::Register(Pipeline, [this, pd, range](VkDescriptorSetLayout colourSet, PanelColour::Variant& out)
    {
        VkDevice dev = Ctx->Device;
        VkPipelineLayoutCreateInfo pl {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &colourSet;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &range;
        if (vkCreatePipelineLayout(dev, &pl, nullptr, &ColourLayout) != VK_SUCCESS)
            return false;
        ColourFS = CreateShaderModule(*Ctx, ShaderBlob {kOverlayColourFS_spv, sizeof(kOverlayColourFS_spv)});
        if (!ColourFS)
            return false;
        PipelineDesc cd = pd;
        cd.FS = ColourFS;
        cd.Layout = ColourLayout;
        ColourPipeline = CreateGraphicsPipeline(*Ctx, VK_NULL_HANDLE, cd);
        out.Pipeline = ColourPipeline;
        out.Layout = ColourLayout;
        out.SetIndex = 0;
        return ColourPipeline != VK_NULL_HANDLE;
    });
    return true;
}

void PerfOverlay::Shutdown()
{
    if (Builder.joinable())
        Builder.join();
    if (!Ctx)
        return;
    VkDevice dev = Ctx->Device;
    PanelColour::Unregister(Pipeline);
    if (ColourPipeline) vkDestroyPipeline(dev, ColourPipeline, nullptr);
    if (ColourFS) vkDestroyShaderModule(dev, ColourFS, nullptr);
    if (ColourLayout) vkDestroyPipelineLayout(dev, ColourLayout, nullptr);
    ColourPipeline = VK_NULL_HANDLE;
    ColourFS = VK_NULL_HANDLE;
    ColourLayout = VK_NULL_HANDLE;
    if (Pipeline) vkDestroyPipeline(dev, Pipeline, nullptr);
    if (VS) vkDestroyShaderModule(dev, VS, nullptr);
    if (FS) vkDestroyShaderModule(dev, FS, nullptr);
    if (Layout) vkDestroyPipelineLayout(dev, Layout, nullptr);
    Pipeline = VK_NULL_HANDLE;
    VS = FS = VK_NULL_HANDLE;
    Layout = VK_NULL_HANDLE;
    Ctx = nullptr;
}

void PerfOverlay::SetLevel(VKRenderer& vk, Level l)
{
    if (l != Off && !Ready())
        l = Off;
    Lvl = l;
    Apply(vk);
}

void PerfOverlay::SetNotice(VKRenderer& vk, const std::string& text, int seconds)
{
    // (the pipeline is made at Init on a helper thread)
    Notice = Ready() ? text : std::string();
    NoticeLeft = Notice.empty() ? 0 : std::max(seconds, 1);
    Apply(vk);
}

void PerfOverlay::Second(VKRenderer& vk)
{
    if (NoticeLeft > 0 && --NoticeLeft == 0)
    {
        Notice.clear();
        Apply(vk);
    }
}

void PerfOverlay::SetFastForward(VKRenderer& vk, bool on)
{
    if (on == Ff)
        return;
    // (the pipeline is made at Init on a helper thread: ready long before a press)
    Ff = on && Ready();
    Apply(vk);
}

void PerfOverlay::Update(VKRenderer& vk, const Numbers& n)
{
    Last = n;
    // (a clean second reads exactly the full rate: a hundredth below is a vblank missed)
    constexpr double kBelow = 0.05;
    if (n.FullFps > 0 && !Ff)
    {
        const bool below = n.BlitFps < n.FullFps - kBelow || n.GameFps < n.FullFps - kBelow;
        BelowRun = below ? BelowRun + 1 : 0;
        if (below && BelowRun < 2)
        {
            Last.BlitFps = n.FullFps;
            Last.GameFps = n.FullFps;
        }
    }
    else
        BelowRun = 0;
    // (MELONDS_NANO_OVERLAY_LOG=1: what the box shows against the raw figures, tests)
    static const bool logShown = getenv("MELONDS_NANO_OVERLAY_LOG") && getenv("MELONDS_NANO_OVERLAY_LOG")[0] == '1';
    if (logShown)
        fprintf(stderr, "overlay: BLIT %.1f GAME %.1f%s (raw %.1f %.1f, full %.2f, below %d)\n", Last.BlitFps, Last.GameFps,
                !Ff && Last.GameFps < 55.0 ? " red" : "", n.BlitFps, n.GameFps, n.FullFps, BelowRun);
    HaveNumbers = true;
    if (Lvl != Off)
        Apply(vk);
}

void PerfOverlay::Apply(VKRenderer& vk)
{
    if ((Lvl == Off && Notice.empty() && !Ff) || !Pipeline)
    {
        vk.SetOverlay(nullptr);
        return;
    }
    char lines[kMaxRows][kMaxCols + 8];
    int rows = 0;
    const int n = (int)sizeof(lines[0]);
    u32 tints = 0;
    // a notice first, in red, a row per line
    for (size_t at = 0; at < Notice.size() && rows < kMaxRows - 2; )
    {
        size_t end = Notice.find('\n', at);
        if (end == std::string::npos)
            end = Notice.size();
        snprintf(lines[rows], n, "%.*s", (int)std::min<size_t>(end - at, kMaxCols), Notice.c_str() + at);
        tints |= (u32)Red << (rows * 4);
        rows++;
        at = end + 1;
    }
    // fast forward: ">>" next, in amber (drastic-nano's badge)
    if (Ff && rows < kMaxRows - 2)
    {
        tints |= (u32)Amber << (rows * 4);
        snprintf(lines[rows++], n, ">>");
    }
    // The first two rows, as on the other GammaOS emulators: BLIT is how
    // often the panels got a new frame, GAME how fast the DS itself ran.
    // BLIT stays cyan; GAME is green at full speed and red below 55
    // (amber while fast forward runs)
    if (Lvl != Off && !HaveNumbers)
    {
        tints |= (u32)Cyan << (rows * 4);
        snprintf(lines[rows++], n, "BLIT --");
        tints |= (u32)(Ff ? Amber : Green) << (rows * 4);
        snprintf(lines[rows++], n, "GAME --");
    }
    else if (Lvl != Off)
    {
        tints |= (u32)Cyan << (rows * 4);
        snprintf(lines[rows++], n, "BLIT %.1f", Last.BlitFps);
        tints |= (u32)(Ff ? Amber : Last.GameFps < 55.0 ? Red : Green) << (rows * 4);
        snprintf(lines[rows++], n, "GAME %.1f", Last.GameFps);
    }
    if (HaveNumbers && Lvl == Full)
    {
        // (as many as a notice leaves room for)
        if (rows < kMaxRows)
            snprintf(lines[rows++], n, "LOST %u", Last.Lost);
        if (rows < kMaxRows)
            snprintf(lines[rows++], n, "EMU  %.2f", Last.EmuMs);
        if (rows < kMaxRows)
            snprintf(lines[rows++], n, "GPU  %.2f", Last.GpuMs);
        if (rows < kMaxRows)
            snprintf(lines[rows++], n, "IN>F %.2f", Last.InputFlipMs);
        if (!Tags.empty() && rows < kMaxRows)
            snprintf(lines[rows++], n, "%s", Tags.c_str());
    }
    int cols = 1;
    for (int r = 0; r < rows; r++)
        cols = std::max(cols, std::min((int)strlen(lines[r]), kMaxCols));

    OverlayParams p {};
    p.Cols = (u32)cols;
    p.Rows = (u32)rows;
    p.Tints = tints;
    u8* text = (u8*)p.Text;
    for (int r = 0; r < rows; r++)
    {
        const int len = (int)strlen(lines[r]);
        for (int c = 0; c < cols; c++)
        {
            char ch = c < len ? lines[r][c] : ' ';
            if (ch >= 'a' && ch <= 'z')
                ch = (char)(ch - 'a' + 'A');
            text[r * cols + c] = (u8)ch;
        }
    }

    // one font pixel per DS pixel: the same size on the DS screen at every scale
    const int s = std::max(vk.GetScaleFactor(), 1);
    VKRenderer::OverlayDraw d;
    d.Pipeline = Pipeline;
    d.Layout = Layout;
    d.X = 2 * s;
    d.Y = 2 * s;
    d.W = (cols * 6 + 3) * s;
    d.H = (rows * 9 + 3) * s;
    d.PushBytes = sizeof(p);
    memcpy(d.Push, &p, sizeof(p));
    // (drawn on the panel: each font pixel a whole number of its pixels)
    d.FontGrid = true;
    vk.SetOverlay(&d);
}

}
