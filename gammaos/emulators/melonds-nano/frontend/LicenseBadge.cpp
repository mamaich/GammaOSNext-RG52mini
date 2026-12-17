/*
    Copyright 2026 TheGammaSqueeze

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonds-nano is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonds-nano. If not, see http://www.gnu.org/licenses/.
*/

#include "LicenseBadge.h"

#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <algorithm>

#include "MenuGfx.h"
#include "NanoLicenseBadge.h"
#include "NanoLicenseState.h"

namespace MelonNano
{

using namespace melonDS;
using namespace melonDS::Vulkan;

static const u32 kBadgeVS_spv[] =
#include "frontend_shaders/OverlayVS.spv.inc"
;
static const u32 kBadgeFS_spv[] =
#include "frontend_shaders/RaCardFS.spv.inc"
;

namespace
{

// the push constants of RaCardFS
struct BadgePush
{
    u32 Flags;
    float Alpha;
    float Sharp[2];
    float Src[4];
    float Fade[4];
};
static_assert(sizeof(BadgePush) <= sizeof(VKRenderer::OverlayDraw::Push), "badge push constants");

// the clock the home places its badge by (seconds)
double NowS()
{
    timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

}

void LicenseBadge::Init(MenuGfx& gfx, VKRenderer& vk)
{
    Gfx = &gfx;
    Ctx = &vk.GetScheduler().Ctx;
    PicLayout = vk.OverlayPictureLayout();
    Unreg = !nano_license::registered();
    if (Unreg)
    {
        fprintf(stderr, "license: this console is not registered, the badge is shown and no screen effect is drawn\n");
        // (ready by the first frames)
        StartPipeline();
    }
}

bool LicenseBadge::Wanted() const
{
    return Shown || !nano_license::registered();
}

void LicenseBadge::StartPipeline()
{
    if (Started || !Ctx || !PicLayout)
        return;
    Started = true;
    Builder = std::thread([this]()
    {
        pthread_setname_np(pthread_self(), "mn-badgepipe");
        // (not at the emulation thread's priority)
        sched_param sp {};
        sched_setscheduler(0, SCHED_OTHER, &sp);
        VkDevice dev = Ctx->Device;
        VkPushConstantRange range {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(BadgePush)};
        VkPipelineLayoutCreateInfo pl {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &PicLayout;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &range;
        if (vkCreatePipelineLayout(dev, &pl, nullptr, &Layout) != VK_SUCCESS)
        {
            fprintf(stderr, "license: the badge's pipeline layout could not be made\n");
            return;
        }
        VS = CreateShaderModule(*Ctx, ShaderBlob {kBadgeVS_spv, sizeof(kBadgeVS_spv)});
        FS = CreateShaderModule(*Ctx, ShaderBlob {kBadgeFS_spv, sizeof(kBadgeFS_spv)});
        if (!VS || !FS)
        {
            fprintf(stderr, "license: the badge's shaders could not be made\n");
            return;
        }
        PipelineDesc pd;
        pd.VS = VS;
        pd.FS = FS;
        pd.Layout = Layout;
        pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
        BlendState b;
        b.Enable = true;
        // (a premultiplied picture)
        b.SrcColor = VK_BLEND_FACTOR_ONE;
        b.DstColor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        // the image's alpha stays what the frame wrote (the planes may blend with it)
        b.WriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
        pd.Blend = {b};
        Pipeline = CreateGraphicsPipeline(*Ctx, VK_NULL_HANDLE, pd);
        if (!Pipeline)
        {
            fprintf(stderr, "license: the badge's pipeline could not be made\n");
            return;
        }
        Built.store(true, std::memory_order_release);
    });
}

void LicenseBadge::Remove(VKRenderer& vk)
{
    if (!Shown)
        return;
    vk.SetOverlay(kSlot, nullptr);
    vk.DropOverlayPicture(kPicture);
    PicColour = -1;
    PicShort = 0;
    Shown = false;
}

void LicenseBadge::Frame(VKRenderer& vk)
{
    const bool unreg = !nano_license::registered();
    if (unreg != Unreg)
    {
        Unreg = unreg;
        fprintf(stderr, unreg ? "license: this console is not registered, the badge is shown and no screen effect is drawn\n"
                              : "license: this console is registered, the badge goes and the screen effect is back\n");
    }
    if (!unreg)
    {
        Remove(vk);
        return;
    }
    StartPipeline();
    if (!Built.load(std::memory_order_acquire))
        return;

    // the DS top screen on its panel (px); without a layout of the panels
    // the render itself stands for it
    const int scale = std::max(vk.GetScaleFactor(), 1);
    int gx = 0, gy = 0, gw = 0, gh = 0;
    if (Gfx)
        Gfx->GameRect(Gfx->PanelOfScreen(0), gx, gy, gw, gh);
    const bool panelPx = gw > 0 && gh > 0;
    if (!panelPx)
    {
        gw = 256 * scale;
        gh = 192 * scale;
    }

    // where it is now, and the colour of the turns it has taken. The size
    // of the picture goes by the screen's shorter side, so the badge always
    // has room to move on it
    const int shortSide = std::min(gw, gh);
    if (!PicW || shortSide != PicShort)
    {
        // (only the size is needed here; the picture itself is made below)
        nano_license::badgePicture(shortSide, 0, true, &Rgba, &PicW, &PicH);
        PicShort = shortSide;
        PicColour = -1;
    }
    float px = 0, py = 0;
    int turns = 0;
    nano_license::badgePosition(NowS(), (float)gw, (float)gh, (float)PicW, (float)PicH, &px, &py, &turns);
    const int colour = turns % nano_license::kBadgeColourCount;
    if (colour != PicColour)
    {
        // a turn: the picture in its next colour (a few times a minute)
        nano_license::badgePicture(shortSide, colour, true, &Rgba, &PicW, &PicH);
        if (!vk.SetOverlayPicture(kPicture, Rgba.data(), PicW, PicH))
            return;
        PicColour = colour;
        Shown = true;
    }

    // whole panel pixels: the picture lands texel for pixel
    px = floorf(px + 0.5f);
    py = floorf(py + 0.5f);
    // panel px -> the render's px at its scale
    const float k = 256.0f * (float)scale / (float)gw;
    VKRenderer::OverlayDraw d;
    d.Pipeline = Pipeline;
    d.Layout = Layout;
    d.Pic = kPicture;
    d.X = (int)lrintf(px * k);
    d.Y = (int)lrintf(py * k);
    d.W = std::max(1, (int)lrintf((float)PicW * k));
    d.H = std::max(1, (int)lrintf((float)PicH * k));
    if (panelPx)
    {
        // (on a panel picture made by the copy pass: the panel's own pixels)
        d.PanelX = px;
        d.PanelY = py;
        d.PanelW = (float)PicW;
        d.PanelH = (float)PicH;
        d.PanelRef = (float)gw;
    }
    BadgePush c {};
    c.Alpha = 1.0f;
    c.Sharp[0] = (float)d.W / (float)PicW;
    c.Sharp[1] = (float)d.H / (float)PicH;
    c.Src[0] = 0;
    c.Src[1] = 0;
    c.Src[2] = (float)PicW;
    c.Src[3] = (float)PicH;
    d.PushBytes = sizeof(c);
    memcpy(d.Push, &c, sizeof(c));
    vk.SetOverlay(kSlot, &d);
    Shown = true;
}

void LicenseBadge::Shutdown(VKRenderer& vk)
{
    if (Builder.joinable())
        Builder.join();
    if (!Ctx)
        return;
    Remove(vk);
    if (Layout || VS || FS || Pipeline)
    {
        VkDevice dev = Ctx->Device;
        vk.GetScheduler().WaitIdle();
        if (Pipeline) vkDestroyPipeline(dev, Pipeline, nullptr);
        if (VS) vkDestroyShaderModule(dev, VS, nullptr);
        if (FS) vkDestroyShaderModule(dev, FS, nullptr);
        if (Layout) vkDestroyPipelineLayout(dev, Layout, nullptr);
    }
    Pipeline = VK_NULL_HANDLE;
    VS = FS = VK_NULL_HANDLE;
    Layout = VK_NULL_HANDLE;
    Built.store(false, std::memory_order_release);
    Started = false;
    Ctx = nullptr;
}

}
