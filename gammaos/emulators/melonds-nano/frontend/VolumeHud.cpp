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

#include "VolumeHud.h"

#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <algorithm>
#include <string>

#include "MenuGfx.h"
#include "NanoProps.h"
#include "NanoSliderHud.h"

namespace MelonNano
{

using namespace melonDS;
using namespace melonDS::Vulkan;

static const u32 kHudVS_spv[] =
#include "frontend_shaders/OverlayVS.spv.inc"
;
static const u32 kHudFS_spv[] =
#include "frontend_shaders/RaCardFS.spv.inc"
;

namespace
{

// how long the slider stays after the last change (the home's 90 frames)
constexpr int64_t kShownUs = 1500000;

// the push constants of RaCardFS
struct HudPush
{
    u32 Flags;
    float Alpha;
    float Sharp[2];
    float Src[4];
    float Fade[4];
};
static_assert(sizeof(HudPush) <= sizeof(VKRenderer::OverlayDraw::Push), "slider push constants");

int64_t ClockUs()
{
    timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

// The label's characters, 5 x 7 dots each, a row per byte (bit 4 the left dot): the
// digits and the percent sign are all the slider writes.
const uint8_t kDots[11][7] = {
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E},     // 0
    {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},     // 1
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F},     // 2
    {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},     // 3
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02},     // 4
    {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},     // 5
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E},     // 6
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},     // 7
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E},     // 8
    {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},     // 9
    {0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03},     // %
};

int DotsOf(char ch)
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    return ch == '%' ? 10 : -1;
}

// What NanoSliderHud draws with, into a picture in memory: premultiplied RGBA8, rows top
// to bottom. The first rectangle it asks for is the slider's panel: the picture is made
// that large and everything after it lands relative to it. Edges that fall inside a
// pixel cover it by their share, so the speaker's slants stay smooth at any size.
struct Canvas
{
    std::vector<uint8_t>& Px;
    int W = 0, H = 0;
    float OX = 0, OY = 0;
    bool Sized = false;

    void rect(float x, float y, float w, float h, float r, float g, float b, float a)
    {
        if (!Sized)
        {
            OX = floorf(x);
            OY = floorf(y);
            W = std::clamp((int)ceilf(x + w - OX), 1, 2048);
            H = std::clamp((int)ceilf(y + h - OY), 1, 1024);
            Px.assign((size_t)W * H * 4, 0);
            Sized = true;
        }
        const float x0 = x - OX, y0 = y - OY, x1 = x0 + w, y1 = y0 + h;
        const int ix0 = std::max(0, (int)floorf(x0)), ix1 = std::min(W, (int)ceilf(x1));
        const int iy0 = std::max(0, (int)floorf(y0)), iy1 = std::min(H, (int)ceilf(y1));
        for (int py = iy0; py < iy1; py++)
        {
            const float cy = std::min(y1, (float)py + 1.0f) - std::max(y0, (float)py);
            if (cy <= 0.0f)
                continue;
            for (int px = ix0; px < ix1; px++)
            {
                const float cx = std::min(x1, (float)px + 1.0f) - std::max(x0, (float)px);
                if (cx <= 0.0f)
                    continue;
                const float cov = std::min(1.0f, a * cx * cy);
                uint8_t* p = &Px[((size_t)py * W + px) * 4];
                const float keep = 1.0f - cov;
                p[0] = (uint8_t)lrintf(std::min(255.0f, r * cov * 255.0f + (float)p[0] * keep));
                p[1] = (uint8_t)lrintf(std::min(255.0f, g * cov * 255.0f + (float)p[1] * keep));
                p[2] = (uint8_t)lrintf(std::min(255.0f, b * cov * 255.0f + (float)p[2] * keep));
                p[3] = (uint8_t)lrintf(std::min(255.0f, cov * 255.0f + (float)p[3] * keep));
            }
        }
    }

    // a dot of the label's characters, in pixels: a whole number, so they stay crisp
    static float Dot(float pxH) { return std::max(1.0f, floorf(pxH / 7.0f)); }

    float measure(const char* s, float pxH)
    {
        const size_t n = strlen(s);
        return n ? Dot(pxH) * (float)(n * 6 - 1) : 0.0f;
    }

    void text(const char* s, float x, float y, float pxH, float r, float g, float b, float a)
    {
        const float d = Dot(pxH);
        // (the row is pxH tall: the seven dots in its middle)
        const float top = floorf(y + (pxH - d * 7.0f) * 0.5f);
        float left = floorf(x);
        for (; *s; s++, left += d * 6.0f)
        {
            const int k = DotsOf(*s);
            if (k < 0)
                continue;
            for (int row = 0; row < 7; row++)
                for (int col = 0; col < 5; col++)
                    if (kDots[k][row] & (0x10 >> col))
                        rect(left + (float)col * d, top + (float)row * d, d, d, r, g, b, a);
        }
    }
};

}

void VolumeHud::Init(MenuGfx& gfx, VKRenderer& vk)
{
    Gfx = &gfx;
    Ctx = &vk.GetScheduler().Ctx;
    PicLayout = vk.OverlayPictureLayout();
    Info = __system_property_find("persist.gammaos.nano.volume");
    if (Info)
        __system_property_read_callback(Info,
            [](void* cookie, const char*, const char*, uint32_t serial) { *static_cast<uint32_t*>(cookie) = serial; },
            &Serial);
    FindUs = ClockUs();
    // (ready by the first press)
    StartPipeline();
}

void VolumeHud::StartPipeline()
{
    if (Started || !Ctx || !PicLayout)
        return;
    Started = true;
    Builder = std::thread([this]()
    {
        pthread_setname_np(pthread_self(), "mn-volpipe");
        // (not at the emulation thread's priority)
        sched_param sp {};
        sched_setscheduler(0, SCHED_OTHER, &sp);
        VkDevice dev = Ctx->Device;
        VkPushConstantRange range {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(HudPush)};
        VkPipelineLayoutCreateInfo pl {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &PicLayout;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &range;
        if (vkCreatePipelineLayout(dev, &pl, nullptr, &Layout) != VK_SUCCESS)
        {
            fprintf(stderr, "volume: the slider's pipeline layout could not be made\n");
            return;
        }
        VS = CreateShaderModule(*Ctx, ShaderBlob {kHudVS_spv, sizeof(kHudVS_spv)});
        FS = CreateShaderModule(*Ctx, ShaderBlob {kHudFS_spv, sizeof(kHudFS_spv)});
        if (!VS || !FS)
        {
            fprintf(stderr, "volume: the slider's shaders could not be made\n");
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
            fprintf(stderr, "volume: the slider's pipeline could not be made\n");
            return;
        }
        Built.store(true, std::memory_order_release);
    });
}

bool VolumeHud::LevelChanged()
{
    if (!Info)
    {
        // (a console whose volume was never touched has no such property yet)
        const int64_t now = ClockUs();
        if (now - FindUs < 1000000)
            return false;
        FindUs = now;
        Info = __system_property_find("persist.gammaos.nano.volume");
        if (!Info)
            return false;
        Serial = 0;     // made since the start: its value is a change
    }
    // (a wait that does not wait: true only when the serial moved)
    uint32_t serial = Serial;
    const timespec none {0, 0};
    if (Serial && !__system_property_wait(Info, Serial, &serial, &none))
        return false;
    if (!Serial)
        __system_property_read_callback(Info,
            [](void* cookie, const char*, const char*, uint32_t s) { *static_cast<uint32_t*>(cookie) = s; }, &serial);
    Serial = serial;
    return true;
}

bool VolumeHud::Wanted()
{
    if (LevelChanged())
        Pending = true;
    return Pending || Shown;
}

void VolumeHud::Paint(int pct, int gw, int gh)
{
    Canvas cv {Rgba};
    nano_slider::draw(cv, (float)gw, (float)gh, nano_slider::kVolume, pct, 0);
    PicW = cv.W;
    PicH = cv.H;
    PicX = cv.OX;
    PicY = cv.OY;
}

void VolumeHud::Frame(VKRenderer& vk)
{
    const int64_t now = ClockUs();
    if (Pending)
    {
        if (!Built.load(std::memory_order_acquire))
            return;     // (the pipeline is a moment away: the change waits for it)
        Pending = false;
        UntilUs = now + kShownUs;
        const int max = std::max(1, GetPropInt("persist.gammaos.nano.volmax", 15));
        const int level = std::clamp(GetPropInt("persist.gammaos.nano.volume", 0), 0, max);
        const int pct = level * 100 / max;

        // the DS top screen on its panel (px); without a layout of the panels the
        // render itself stands for it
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
        if (pct != ShownPct || gw != ShownW || gh != ShownH || !Shown)
        {
            if (pct != ShownPct || gw != ShownW || gh != ShownH)
            {
                Paint(pct, gw, gh);
                if (PicW <= 0 || !vk.SetOverlayPicture(kPicture, Rgba.data(), PicW, PicH))
                {
                    ShownPct = -1;
                    return;
                }
                ShownPct = pct;
                ShownW = gw;
                ShownH = gh;
            }
            // panel px -> the render's px at its scale
            const float k = 256.0f * (float)scale / (float)gw;
            VKRenderer::OverlayDraw d;
            d.Pipeline = Pipeline;
            d.Layout = Layout;
            d.Pic = kPicture;
            d.X = (int)lrintf(PicX * k);
            d.Y = (int)lrintf(PicY * k);
            d.W = std::max(1, (int)lrintf((float)PicW * k));
            d.H = std::max(1, (int)lrintf((float)PicH * k));
            if (panelPx)
            {
                // (on a panel picture made by the copy pass: the panel's own pixels)
                d.PanelX = PicX;
                d.PanelY = PicY;
                d.PanelW = (float)PicW;
                d.PanelH = (float)PicH;
                d.PanelRef = (float)gw;
            }
            HudPush c {};
            c.Alpha = 1.0f;
            c.Sharp[0] = (float)d.W / (float)PicW;
            c.Sharp[1] = (float)d.H / (float)PicH;
            c.Src[2] = (float)PicW;
            c.Src[3] = (float)PicH;
            d.PushBytes = sizeof(c);
            memcpy(d.Push, &c, sizeof(c));
            vk.SetOverlay(kSlot, &d);
            Shown = true;
        }
        return;
    }
    if (Shown && now >= UntilUs)
    {
        vk.SetOverlay(kSlot, nullptr);
        Shown = false;
    }
}

void VolumeHud::Shutdown(VKRenderer& vk)
{
    if (Builder.joinable())
        Builder.join();
    if (!Ctx)
        return;
    if (Shown)
        vk.SetOverlay(kSlot, nullptr);
    vk.DropOverlayPicture(kPicture);
    Shown = Pending = false;
    ShownPct = -1;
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
