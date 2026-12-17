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

#include "MotionSmooth.h"
#include <chrono>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <unordered_map>
#include <array>

namespace MelonNano
{

using namespace melonDS;
using namespace melonDS::Vulkan;

static const u32 kNatCS[] =
#include "frontend_shaders/SmoothNatCS.spv.inc"
;
static const u32 kRangeCS[] =
#include "frontend_shaders/SmoothRangeCS.spv.inc"
;
static const u32 kMatchCS[] =
#include "frontend_shaders/SmoothMatchCS.spv.inc"
;
static const u32 kVoteCS[] =
#include "frontend_shaders/SmoothVoteCS.spv.inc"
;
static const u32 kTidyCS[] =
#include "frontend_shaders/SmoothTidyCS.spv.inc"
;
static const u32 kPickCS[] =
#include "frontend_shaders/SmoothPickCS.spv.inc"
;
static const u32 kEdgeCS[] =
#include "frontend_shaders/SmoothEdgeCS.spv.inc"
;
static const u32 kDecideCS[] =
#include "frontend_shaders/SmoothDecideCS.spv.inc"
;
static const u32 kWarpCS[] =
#include "frontend_shaders/SmoothWarpCS.spv.inc"
;
static const u32 kSceneVS[] =
#include "frontend_shaders/Smooth3DVS.spv.inc"
;
static const u32 kSceneFS[] =
#include "frontend_shaders/Smooth3DFS.spv.inc"
;
static const u32 kRedrawCS[] =
#include "frontend_shaders/SmoothRedrawCS.spv.inc"
;
static const u32 kSplatCS[] =
#include "frontend_shaders/SmoothSplatCS.spv.inc"
;
static const u32 kSafeCS[] =
#include "frontend_shaders/SmoothSafeCS.spv.inc"
;
static const u32 kKeepCS[] =
#include "frontend_shaders/SmoothKeepCS.spv.inc"
;
static const u32 kPaintCS[] =
#include "frontend_shaders/SmoothPaintCS.spv.inc"
;
static const u32 kPaintSbCS[] =
#include "frontend_shaders/SmoothPaintSbCS.spv.inc"
;

namespace
{

// SmoothCommon.glsl's push block
struct SmoothPush
{
    s32 Region[2][4];
    s32 Out[2][4];
    s32 Tau;
    s32 Frame;
    s32 Flags;
    s32 Pad;
    s32 Paint[4];
    s32 RedrawTags[4];
};
static_assert(sizeof(SmoothPush) == 112, "SmoothCommon.glsl push constants");

// SmoothCommon.glsl's state block (words)
constexpr u32 kStateWords = 52;
constexpr u32 kModeWord = 6, kAlternateWord = 11;     // (two words each: per screen)
constexpr u32 kStatFramesWord = 21, kLastCountsWord = 28;
constexpr u32 kStatPaintWord = 45, kPaintLastMissWord = 47;   // (two words each)

constexpr u32 kBindings = 28;

// a compute write of one pass made visible to the next pass's reads and writes
void PassBarrier(VkCommandBuffer cmd)
{
    VkMemoryBarrier2 mb {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    mb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    VkDependencyInfo dep {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd, &dep);
}

}

bool MotionSmooth::Init(Context& ctx, Scheduler& sched)
{
    Ctx = &ctx;
    const ShaderBlob blobs[kPasses] = {
        {kNatCS, sizeof(kNatCS)}, {kRangeCS, sizeof(kRangeCS)}, {kMatchCS, sizeof(kMatchCS)},
        {kVoteCS, sizeof(kVoteCS)}, {kTidyCS, sizeof(kTidyCS)}, {kPickCS, sizeof(kPickCS)}, {kEdgeCS, sizeof(kEdgeCS)},
        {kDecideCS, sizeof(kDecideCS)}, {kWarpCS, sizeof(kWarpCS)}, {kKeepCS, sizeof(kKeepCS)},
        {kPaintCS, sizeof(kPaintCS)}, {kSplatCS, sizeof(kSplatCS)}, {kSafeCS, sizeof(kSafeCS)}, {kRedrawCS, sizeof(kRedrawCS)},
    };
    // the painter reads its ring as a storage buffer (on the Adreno 640 faster than the texture
    // path); tests, MELONDS_NANO_SMOOTH_PAINT_TEXEL=1: through a texel buffer where one can span
    // the ring
    const u32 paintWords = kPaintSmall * kPaintSmallWords + kRing * kPaintLargeWords;
    PaintTexel = getenv("MELONDS_NANO_SMOOTH_PAINT_TEXEL") && getenv("MELONDS_NANO_SMOOTH_PAINT_TEXEL")[0] == '1' &&
                 ctx.Props.limits.maxTexelBufferElements >= paintWords;
    const ShaderBlob paintBlob = PaintTexel ? ShaderBlob {kPaintCS, sizeof(kPaintCS)} : ShaderBlob {kPaintSbCS, sizeof(kPaintSbCS)};

    VkDescriptorSetLayoutBinding b[kBindings] {};
    for (u32 i = 0; i < kBindings; i++)
    {
        b[i].binding = i;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        b[i].descriptorType = (i == 0 || (i >= 16 && i < 20) || i == 21 || i == 25 || i == 26) ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                            : (i == 13 || i == 15 || i == 20 || i == 22) ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                            : i == 23 ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    }
    VkDescriptorSetLayoutCreateInfo lci {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = kBindings;
    lci.pBindings = b;
    if (vkCreateDescriptorSetLayout(ctx.Device, &lci, nullptr, &SetLayout) != VK_SUCCESS)
        return false;
    VkPushConstantRange pr {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SmoothPush)};
    VkPipelineLayoutCreateInfo pli {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &SetLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(ctx.Device, &pli, nullptr, &Layout) != VK_SUCCESS)
        return false;
    // (a set per source view: the renderer's output, the canvas, a few spare for scale changes)
    VkDescriptorPoolSize ps[4] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8 * 8},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 8 * 15},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 32},
        {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 8},
    };
    VkDescriptorPoolCreateInfo pci {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 8;
    pci.poolSizeCount = 4;
    pci.pPoolSizes = ps;
    if (vkCreateDescriptorPool(ctx.Device, &pci, nullptr, &Pool) != VK_SUCCESS)
        return false;
    VkSamplerCreateInfo sci {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    // (linear: the native average and an out image coarser than the source filter it)
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = 0.0f;
    if (vkCreateSampler(ctx.Device, &sci, nullptr, &Sampler) != VK_SUCCESS)
        return false;
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
    if (vkCreateSampler(ctx.Device, &sci, nullptr, &Nearest) != VK_SUCCESS)
        return false;
    // (tests: MELONDS_NANO_SMOOTH_PAINT_SPV=file, the painter's pass from that SPIR-V)
    std::vector<u32> paintSpv;
    if (const char* f = getenv("MELONDS_NANO_SMOOTH_PAINT_SPV"))
        if (FILE* fp = fopen(f, "rb"))
        {
            fseek(fp, 0, SEEK_END);
            const long n = ftell(fp);
            fseek(fp, 0, SEEK_SET);
            paintSpv.resize((size_t)std::max(0L, n) / 4);
            if (fread(paintSpv.data(), 4, paintSpv.size(), fp) == paintSpv.size() && !paintSpv.empty())
                fprintf(stderr, "smooth: the painter's pass from %s\n", f);
            else
                paintSpv.clear();
            fclose(fp);
        }
    for (int i = 0; i < kPasses; i++)
    {
        if (i == PPaint)
        {
            fprintf(stderr, "smooth: making the painter's pass\n");
            fflush(stderr);
        }
        Modules[i] = CreateShaderModule(ctx, i == PPaint ? (!paintSpv.empty() ? ShaderBlob {paintSpv.data(), paintSpv.size() * 4} : paintBlob) : blobs[i]);
        if (!Modules[i])
            return false;
        Pipes[i] = CreateComputePipeline(ctx, VK_NULL_HANDLE, Modules[i], Layout);
        if (!Pipes[i])
        {
            fprintf(stderr, "smooth: pass %d did not build\n", i);
            return false;
        }
    }

    // the DS-sized images (two screens a layer each; the ranges four)
    auto make = [&](Image& img, VkFormat fmt, u32 w, u32 h, u32 layers)
    {
        ImageDesc d;
        d.Format = fmt;
        d.Width = w;
        d.Height = h;
        d.Layers = layers;
        d.Array = true;
        d.Usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        d.NoTransfer = true;
        return sched.CreateImage(img, d);
    };
    bool ok = make(NatCur, VK_FORMAT_R8G8B8A8_UNORM, 256, 192, 2) && make(NatHist, VK_FORMAT_R8G8B8A8_UNORM, 256, 192, 2) &&
              make(RangeCur, VK_FORMAT_R8G8B8A8_UNORM, 256, 192, 4) && make(RangeHist, VK_FORMAT_R8G8B8A8_UNORM, 256, 192, 4) &&
              make(FieldRaw, VK_FORMAT_R32_UINT, 32, 24, 2) && make(Field, VK_FORMAT_R32_UINT, 32, 24, 2) &&
              make(FieldHist, VK_FORMAT_R32_UINT, 32, 24, 2) && make(PickRaw, VK_FORMAT_R32_UINT, 256, 192, 2) &&
              make(Pick, VK_FORMAT_R32_UINT, 256, 192, 2) && make(NatPrev, VK_FORMAT_R8G8B8A8_UNORM, 256, 192, 2) &&
              make(Splat, VK_FORMAT_R32_UINT, 256, 192, 4) && make(RedrawMask, VK_FORMAT_R32_UINT, 256, 192, 4);
    if (ok)
    {
        // (the painter's copy of the 3D layer: sampled, a copy's destination)
        ImageDesc d;
        d.Format = VK_FORMAT_R8G8B8A8_UNORM;
        d.Width = 256 * 8;
        d.Height = 192 * 8;
        d.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        ok = sched.CreateImage(Copy3D, d);
    }
    if (ok)
    {
        // (the exact mode's scenes drawn between the frames, at the 3D layer's 4x; tests,
        // MELONDS_NANO_SMOOTH_REDRAW=0: a small one for the binding)
        const bool redraw = !(getenv("MELONDS_NANO_SMOOTH_REDRAW") && getenv("MELONDS_NANO_SMOOTH_REDRAW")[0] == '0');
        ImageDesc d;
        d.Format = VK_FORMAT_R8G8B8A8_UNORM;
        d.Width = redraw ? 256 * 4 : 256;
        d.Height = redraw ? 192 * 4 : 192;
        d.Layers = 7;
        d.Array = true;
        d.Usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ok = sched.CreateImage(RedrawPics, d);
    }
    if (!ok || !sched.CreateBuffer(State, kStateWords * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true))
    {
        fprintf(stderr, "smooth: images could not be made\n");
        return false;
    }
    memset(State.Map, 0, kStateWords * 4);
    if (!sched.CreateBuffer(Rows, (VkDeviceSize)kRing * 2 * 192 * kRowVecs * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true) || !Rows.Map)
    {
        fprintf(stderr, "smooth: no buffer for the lines' scroll\n");
        return false;
    }
    memset(Rows.Map, 0, (size_t)kRing * 2 * 192 * kRowVecs * 4);
    if (!sched.CreateBuffer(Sprites, (VkDeviceSize)kRing * 2 * 192 * 256 * 2 * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true) || !Sprites.Map)
    {
        fprintf(stderr, "smooth: no buffer for the sprites' moves\n");
        return false;
    }
    memset(Sprites.Map, 0, (size_t)kRing * 2 * 192 * 256 * 2 * 4);
    // the exact mode's painter: its small blocks, then its large ones
    {
        const VkDeviceSize words = (VkDeviceSize)kPaintSmall * kPaintSmallWords + (VkDeviceSize)kRing * kPaintLargeWords;
        if (!sched.CreateBuffer(Paint, words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT, true) ||
            !Paint.Map)
        {
            fprintf(stderr, "smooth: no buffer for the painter\n");
            return false;
        }
        memset(Paint.Map, 0, (size_t)words * 4);
        VkBufferViewCreateInfo vci {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
        vci.buffer = Paint.Buf;
        vci.format = VK_FORMAT_R32_UINT;
        vci.offset = 0;
        vci.range = PaintTexel ? words * 4 : 4096;     // (a small view where it is not read)
        if (vkCreateBufferView(ctx.Device, &vci, nullptr, &PaintView) != VK_SUCCESS)
        {
            fprintf(stderr, "smooth: no view of the painter's buffer\n");
            return false;
        }
        fprintf(stderr, "smooth: the painter reads its memory as a %s\n", PaintTexel ? "texel buffer" : "storage buffer");
    }
    // the 3D scene's raster: its moves and a depth buffer at the DS's own pixels
    {
        ImageDesc d;
        d.Format = VK_FORMAT_R32G32_UINT;
        d.Width = 256;
        d.Height = 192;
        d.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        d.NoTransfer = true;
        ImageDesc z = d;
        z.Format = VK_FORMAT_D16_UNORM;
        z.Usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if (!sched.CreateImage(SceneImg, d) || !sched.CreateImage(SceneDepth, z) ||
            !sched.CreateBuffer(SceneVerts, (VkDeviceSize)kRing * kSceneVerts * 8 * 4, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true) ||
            !SceneVerts.Map)
        {
            fprintf(stderr, "smooth: no images for the 3D scene's moves\n");
            return false;
        }
        SceneVS = CreateShaderModule(ctx, {kSceneVS, sizeof(kSceneVS)});
        SceneFS = CreateShaderModule(ctx, {kSceneFS, sizeof(kSceneFS)});
        VkPipelineLayoutCreateInfo sl {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        if (!SceneVS || !SceneFS || vkCreatePipelineLayout(ctx.Device, &sl, nullptr, &SceneLayout) != VK_SUCCESS)
            return false;
        PipelineDesc pd;
        pd.VS = SceneVS;
        pd.FS = SceneFS;
        pd.Layout = SceneLayout;
        pd.VertexStride = 8 * 4;
        pd.Attrs = {{0, VK_FORMAT_R32G32B32_SFLOAT, 0}, {1, VK_FORMAT_R32G32B32A32_SFLOAT, 12}, {2, VK_FORMAT_R32_SFLOAT, 28}};
        pd.ColorFormats = {VK_FORMAT_R32G32_UINT};
        pd.Blend = {BlendState {}};
        pd.DepthFormat = VK_FORMAT_D16_UNORM;
        pd.DepthTest = true;
        ScenePipe = CreateGraphicsPipeline(ctx, VK_NULL_HANDLE, pd);
        if (!ScenePipe)
        {
            fprintf(stderr, "smooth: the 3D scene's pass did not build\n");
            return false;
        }
    }
    if (const char* e = getenv("MELONDS_NANO_SMOOTH_TAU"))
        Tau = std::max(1, atoi(e));
    fprintf(stderr, "smooth: ready (miss above %d a channel)\n", Tau);
    return true;
}

void MotionSmooth::DropImages(Scheduler& sched)
{
    for (Image* img : {&Hist, &Mid[0], &Mid[1]})
        if (*img)
        {
            sched.DestroyImage(*img);
            *img = Image {};
        }
    if (!Sets.empty())
    {
        sched.WaitIdle();
        vkResetDescriptorPool(Ctx->Device, Pool, 0);
        Sets.clear();
    }
    OutW = OutH = OutLayers = 0;
}

bool MotionSmooth::MakeImages(Scheduler& sched, u32 w, u32 h, u32 layers)
{
    DropImages(sched);
    ImageDesc d;
    d.Format = VK_FORMAT_R8G8B8A8_UNORM;
    d.Width = w;
    d.Height = h;
    d.Layers = layers;
    d.Array = true;
    d.Usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    d.NoTransfer = false;      // (tests read them back)
    if (!sched.CreateImage(Hist, d) || !sched.CreateImage(Mid[0], d) || !sched.CreateImage(Mid[1], d))
    {
        fprintf(stderr, "smooth: no images of %ux%u (%u layers)\n", w, h, layers);
        DropImages(sched);
        return false;
    }
    OutW = w;
    OutH = h;
    OutLayers = layers;
    // (the history in GENERAL from here on: only these passes touch it)
    sched.UseStorage(Hist, true);
    fprintf(stderr, "smooth: history and in-between images %ux%u, %u layers\n", w, h, layers);
    return true;
}

void MotionSmooth::ForgetSources(Scheduler& sched)
{
    RestartPending = true;
    if (Sets.empty())
        return;
    sched.WaitIdle();
    vkResetDescriptorPool(Ctx->Device, Pool, 0);
    Sets.clear();
}

VkDescriptorSet MotionSmooth::SetFor(VkImageView srcView)
{
    auto it = Sets.find(srcView);
    if (it != Sets.end())
        return it->second;
    if (Sets.size() >= 8)
        return VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = Pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &SetLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(Ctx->Device, &ai, &set) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    const Image* imgs[kBindings] = {nullptr, &Hist, &Mid[0], &Mid[1], &NatCur, &NatHist, &RangeCur, &RangeHist,
                                    &FieldRaw, &Field, &FieldHist, &PickRaw, &Pick, nullptr, &NatPrev, nullptr,
                                    &NatCur, &NatHist, &RangeCur, &RangeHist, nullptr, &SceneImg, nullptr, nullptr, &Splat, &Copy3D,
                                    &RedrawPics, &RedrawMask};
    VkDescriptorImageInfo ii[kBindings] {};
    VkDescriptorBufferInfo bi {State.Buf, 0, kStateWords * 4};
    VkDescriptorBufferInfo ri {Rows.Buf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo si {Sprites.Buf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo pi {Paint.Buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[kBindings] {};
    for (u32 i = 0; i < kBindings; i++)
    {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = set;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        if (i == 0)
        {
            ii[i] = {Sampler, srcView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[i].pImageInfo = &ii[i];
        }
        else if (i == 21 || i == 25 || i == 26)
        {
            ii[i] = {i == 26 ? Sampler : Nearest, imgs[i]->View, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[i].pImageInfo = &ii[i];
        }
        else if (i == 23)
        {
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
            w[i].pTexelBufferView = &PaintView;
        }
        else if (i == 20 || i == 22)
        {
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[i].pBufferInfo = i == 20 ? &si : &pi;
        }
        else if (i >= 16 && i < 24)
        {
            // (sampled in GENERAL: the passes write them as storage images too)
            ii[i] = {Nearest, imgs[i]->View, VK_IMAGE_LAYOUT_GENERAL};
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[i].pImageInfo = &ii[i];
        }
        else if (i == 13 || i == 15)
        {
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[i].pBufferInfo = i == 13 ? &bi : &ri;
        }
        else
        {
            ii[i] = {VK_NULL_HANDLE, imgs[i]->View, VK_IMAGE_LAYOUT_GENERAL};
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            w[i].pImageInfo = &ii[i];
        }
    }
    vkUpdateDescriptorSets(Ctx->Device, kBindings, w, 0, nullptr);
    Sets[srcView] = set;
    return set;
}

bool MotionSmooth::Record(Scheduler& sched, Image& src, const Region screens[2], u32 outW, u32 outH, u32 outLayers,
                          const Region outScreens[2], bool second, int frame)
{
    if (!Ready() || !src || src.Aspect != VK_IMAGE_ASPECT_COLOR_BIT || !outW || !outH || !outLayers)
        return false;
    for (int k = 0; k < 2; k++)
    {
        const Region& r = screens[k];
        const Region& o = outScreens[k];
        if (r.Scale < 1 || r.Layer < 0 || (u32)r.Layer >= src.Layers || r.X < 0 || r.Y < 0 ||
            (u32)(r.X + 256 * r.Scale) > src.Width || (u32)(r.Y + 192 * r.Scale) > src.Height)
            return false;
        if (o.Scale < 1 || o.Scale > r.Scale || o.Layer < 0 || (u32)o.Layer >= outLayers || o.X < 0 || o.Y < 0 ||
            (u32)(o.X + 256 * o.Scale) > outW || (u32)(o.Y + 192 * o.Scale) > outH)
            return false;
    }
    bool restart = RestartPending;
    RestartPending = false;
    if (outW != OutW || outH != OutH || outLayers != OutLayers)
    {
        if (!MakeImages(sched, outW, outH, outLayers))
            return false;
        restart = true;
    }
    for (int k = 0; k < 2; k++)
        if (memcmp(&screens[k], &Last[k], sizeof(Region)) != 0 || memcmp(&outScreens[k], &LastOut[k], sizeof(Region)) != 0)
            restart = true;
    Last[0] = screens[0];
    Last[1] = screens[1];
    LastOut[0] = outScreens[0];
    LastOut[1] = outScreens[1];
    const VkDescriptorSet set = SetFor(src.View);
    if (!set)
        return false;

    sched.EndPass();
    if (Fresh)
    {
        // the small images go to GENERAL once; only these passes use them after
        for (Image* img : {&NatCur, &NatHist, &RangeCur, &RangeHist, &FieldRaw, &Field, &FieldHist, &PickRaw, &Pick, &NatPrev, &Splat, &RedrawMask})
            sched.UseStorage(*img, true);
        sched.UseSampled(Copy3D, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
        sched.UseSampled(RedrawPics, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
        Fresh = false;
    }
    // (the exact mode's painter: the frame's 3D layer copied before the next scene draws over
    // it, SmoothPaint.glsl Layer3DAt)
    Copy3DScale = 0;
    // (tests, MELONDS_NANO_SMOOTH_PAINT3D=1: the painter takes the 3D layer too; off by default: its
    // see-through 3D does not match the renderer yet and painting 3D at its full detail costs more
    // than the estimating passes with the scene's moves)
    static const bool paint3D = getenv("MELONDS_NANO_SMOOTH_PAINT3D") && getenv("MELONDS_NANO_SMOOTH_PAINT3D")[0] == '1';
    if (paint3D && Exact && !PainterHeld && PaintGiven && OamGiven && Layer3D && Layer3D->Width >= 256 && Layer3D->Width % 256 == 0 &&
        Layer3D->Width <= Copy3D.Width && Layer3D->Height <= Copy3D.Height && Layer3D->Height == Layer3D->Width / 256 * 192)
    {
        sched.UseTransferSrc(*Layer3D);
        sched.UseTransferDst(Copy3D);
        sched.FlushBarriers();
        VkImageCopy cr {};
        cr.srcSubresource = cr.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        cr.extent = {Layer3D->Width, Layer3D->Height, 1};
        sched.Rec().CopyImage(Layer3D->Img, Layer3D->Layout, Copy3D.Img, Copy3D.Layout, 1, &cr);
        Copy3DScale = (int)(Layer3D->Width / 256);
        sched.UseSampled(Copy3D, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    }
    Layer3D = nullptr;
    // (the exact mode's scenes drawn between the frames and the real frames' 3D, into their layers)
    int redrawTags = 0;
    {
        auto put = [&](Image* from, int layer, VkFilter filter)
        {
            sched.EndPass();
            sched.UseTransferSrc(*from);
            sched.UseTransferDst(RedrawPics);
            sched.FlushBarriers();
            VkImageBlit b {};
            b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            b.srcOffsets[1] = {(int32_t)from->Width, (int32_t)from->Height, 1};
            b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, (u32)layer, 1};
            b.dstOffsets[1] = {(int32_t)RedrawPics.Width, (int32_t)RedrawPics.Height, 1};
            sched.Rec().BlitImage(from->Img, from->Layout, RedrawPics.Img, RedrawPics.Layout, b, filter);
        };
        bool any = false;
        // (each screen's frame's 3D goes into the other of its two layers, 3 + k and 5 + k; a screen that
        // shows its scene through the capture, a frame late, compares with the copy from the frame before)
        bool useHigh[2] = {false, false};
        for (int k = 0; k < 2; k++)
            if (RedrawBIn[k] && Exact)
            {
                const int slot = RedrawBSlot[k] ^ 1;
                // (nearest: each of its pixels one of the renderer's, as the frame's composition sampled them; a linear
                // copy from a lower scale smeared the 3D's edges, and the painter's check failed there)
                put(RedrawBIn[k], slot ? 5 + k : 3 + k, VK_FILTER_NEAREST);
                const bool hadPrev = RedrawBHad[k][RedrawBSlot[k]];
                RedrawBHad[k][slot] = true;
                const int use = RedrawBLag[k] ? RedrawBSlot[k] : slot;
                RedrawBSlot[k] = slot;
                RedrawBValid[k] = RedrawBLag[k] ? hadPrev : true;
                RedrawBUse[k] = use;
                any = true;
            }
        for (int k = 0; k < 2; k++)
            useHigh[k] = RedrawBUse[k] == 1;
        RedrawHalfNow[0] = RedrawHalfNow[1] = false;
        for (int i = 0; i < 3; i++)
            if (RedrawIn[i] && Exact && RedrawBValid[(RedrawTag[i] >> 1) & 1])
            {
                put(RedrawIn[i], i, VK_FILTER_LINEAR);
                redrawTags |= RedrawTag[i] << (i * 4);
                any = true;
                // (a scene drawn between: the painter may take that screen with its 3D, SmoothPaint.glsl)
                RedrawHalfNow[(RedrawTag[i] >> 1) & 1] = true;
            }
        LastRedrawTags = redrawTags;
        if (redrawTags)
            redrawTags |= (RedrawBValid[0] ? 1 << 12 : 0) | (RedrawBValid[1] ? 1 << 13 : 0) | (useHigh[0] ? 1 << 16 : 0) |
                          (useHigh[1] ? 1 << 17 : 0) | (RedrawBLag[0] ? 1 << 20 : 0) | (RedrawBLag[1] ? 1 << 21 : 0);
        if (any)
            sched.UseSampled(RedrawPics, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
        for (int i = 0; i < 3; i++)
            RedrawIn[i] = nullptr;
        RedrawBIn[0] = RedrawBIn[1] = nullptr;
        RedrawBLag[0] = RedrawBLag[1] = false;
    }
    sched.UseSampled(src, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    // (the copy passes of the frame before read these: they wait for that)
    sched.UseStorage(Mid[0], true);
    if (second)
        sched.UseStorage(Mid[1], true);
    sched.FlushBarriers();
    sched.Rec().Invalidate();

    // this frame's part of the lines' scroll ring: each line's offsets' changes from the
    // frame before and the one before that (a game at half the rate moves its layers
    // every second frame), for the text layers on in both
    RowRing = (RowRing + 1) % kRing;
    {
        u32* rows = (u32*)Rows.Map + (size_t)RowRing * 2 * 192 * kRowVecs;
        memset(rows, 0, (size_t)2 * 192 * kRowVecs * 4);
        if (LinesGiven && !restart)
            for (int k = 0; k < 2; k++)
                for (int y = 0; y < 192 && !(Exact && ScreenFromVram[k]); y++)
                {
                    u32* out = rows + ((size_t)k * 192 + y) * kRowVecs;
                    int n = 0;
                    const LineScroll* olds[2] = {LinesKept >= 1 ? &LinesBefore[k][y] : nullptr, LinesKept >= 2 ? &LinesBefore2[k][y] : nullptr};
                    for (const LineScroll* o : olds)
                    {
                        if (!o)
                            continue;
                        const LineScroll& c = LinesNow[k][y];
                        for (int bg = 0; bg < 4 && n < kRowVecs; bg++)
                        {
                            if (!((c.Text & o->Text) & (1 << bg)))
                                continue;
                            // (the content moves against the offset; a 512 pixel wide layer wraps)
                            const int dx = (((int)o->X[bg] - (int)c.X[bg]) % 512 + 512 + 256) % 512 - 256;
                            const int dy = (((int)o->Y[bg] - (int)c.Y[bg]) % 512 + 512 + 256) % 512 - 256;
                            if (std::abs(dx) > 31 || std::abs(dy) > 31)
                                continue;
                            const u32 packed = ((u32)dx & 0xFFu) | (((u32)dy & 0xFFu) << 8) | (1u << 16);
                            bool dup = false;
                            for (int j = 0; j < n; j++)
                                dup = dup || out[j] == packed;
                            if (!dup)
                                out[n++] = packed;
                        }
                    }
                }
    }
    // the painter's blocks for this frame (before FillSprites moves the sprite memory on: the
    // rows a sprite may cover take its places of the frames before too)
    const bool paint = Exact && !PainterHeld && PaintGiven && OamGiven;
    // (exact mode: which sprite of the frames before each of this frame's is; the same entry
    // number otherwise, as before)
    // (tests, MELONDS_NANO_SMOOTH_XSPR=0: the estimating passes' sprite moves by entry number)
    static const bool xspr = !(getenv("MELONDS_NANO_SMOOTH_XSPR") && getenv("MELONDS_NANO_SMOOTH_XSPR")[0] == '0');
    if (Exact)
        MatchSprites();
    SpriteMatchMoves = Exact && xspr;
    int paintSmall = 0, paintLarge = 0;
    if (paint)
    {
        // (after frames without it the history's block is stale: start over)
        if (!PaintBefore)
        {
            restart = true;
            PaintOffKept = 0;
        }
        PaintSlot = (PaintSlot + 1) % kPaintSmall;
        paintSmall = PaintSlot * (int)kPaintSmallWords;
        paintLarge = kPaintSmall * (int)kPaintSmallWords + RowRing * (int)kPaintLargeWords;
        FillPaint((u32*)Paint.Map + paintSmall, (u32*)Paint.Map + paintLarge);
    }
    PaintBefore = paint;
    FillSprites((u32*)Sprites.Map + (size_t)RowRing * 2 * 192 * 256 * 2, restart);
    if (LinesGiven)
    {
        memcpy(LinesBefore2, LinesBefore, sizeof(LinesBefore));
        memcpy(LinesBefore, LinesNow, sizeof(LinesNow));
        LinesKept = restart ? 1 : std::min(LinesKept + 1, 2);
    }

    int sceneScreen = -1;
    const int sceneVerts = FillScene((float*)SceneVerts.Map + (size_t)RowRing * kSceneVerts * 8, restart, sceneScreen);
    if (getenv("MELONDS_NANO_SMOOTH_SCENELOG") && (frame % 60) == 0)
        fprintf(stderr, "smooth: frame %d 3D scene %zu polygons on screen %d, %d vertices with moves\n", frame, SceneNow.size(),
                sceneScreen, sceneVerts);

    SmoothPush pc {};
    for (int k = 0; k < 2; k++)
    {
        pc.Region[k][0] = screens[k].X;
        pc.Region[k][1] = screens[k].Y;
        pc.Region[k][2] = screens[k].Layer;
        pc.Region[k][3] = screens[k].Scale;
    }
    for (int k = 0; k < 2; k++)
    {
        pc.Out[k][0] = outScreens[k].X;
        pc.Out[k][1] = outScreens[k].Y;
        pc.Out[k][2] = outScreens[k].Layer;
        pc.Out[k][3] = outScreens[k].Scale;
    }
    pc.Tau = Tau * 27;
    (void)frame;
    // (the exact mode, with its last look at every picture, SmoothSafeCS: a screen is shown whole only
    // when a fifth of what changed missed, and seams never make it whole; a picture shown whole is a
    // step the eye sees, where the last look puts the nearer frame only at the places that missed)
    static const int missLimit = getenv("MELONDS_NANO_SMOOTH_MISS") ? std::max(1, atoi(getenv("MELONDS_NANO_SMOOTH_MISS"))) : 15;
    pc.Frame = Exact && !getenv("MELONDS_NANO_SMOOTH_MISS") ? 200 : missLimit;
    // (the exact mode's rules each: 8192 a seam where an exact move parts is not one, 16384 a 3D
    // polygon's move wins where it explains the pixel, 32768 the splat; tests turn one off with
    // MELONDS_NANO_SMOOTH_XSEAM, _XTRUST, _XSPLAT = 0)
    static const auto envOn = [](const char* n) { return !(getenv(n) && getenv(n)[0] == '0'); };
    // (the seam rule is off by default: in play, at a turn of the camera, it let fields through that
    // broke up; tests, MELONDS_NANO_SMOOTH_XSEAM=1)
    static const int exactRules = (getenv("MELONDS_NANO_SMOOTH_XSEAM") && getenv("MELONDS_NANO_SMOOTH_XSEAM")[0] == '1' ? 8192 : 0) | (envOn("MELONDS_NANO_SMOOTH_XTRUST") ? 16384 : 0) |
                                  (envOn("MELONDS_NANO_SMOOTH_XSPLAT") ? 32768 : 0) | (envOn("MELONDS_NANO_SMOOTH_XSAFE") ? 131072 : 0) |
                                  (getenv("MELONDS_NANO_SMOOTH_XSAFE") && getenv("MELONDS_NANO_SMOOTH_XSAFE")[0] == '2' ? 262144 : 0) |
                                  (getenv("MELONDS_NANO_SMOOTH_XTRUSTALL") && getenv("MELONDS_NANO_SMOOTH_XTRUSTALL")[0] == '1' ? 65536 : 0);
    pc.Flags = (restart ? 2 : 0) | (second ? 4 : 0) | (Exact ? exactRules : 0) | (Exact && SafeLight ? 524288 : 0) |
               (Exact ? (SceneAgain[0] << 20) | (SceneAgain[1] << 22) : 0);
    pc.Pad = RowRing;
    pc.RedrawTags[0] = redrawTags;
    pc.RedrawTags[1] = (int)(++RedrawStamp & 0x7FFFFFFF);
    static const bool showB = getenv("MELONDS_NANO_SMOOTH_REDRAW_SHOWB") && getenv("MELONDS_NANO_SMOOTH_REDRAW_SHOWB")[0] == '1';
    pc.RedrawTags[2] = showB ? 1 : 0;
    if (sceneScreen >= 0)
        pc.Flags |= (sceneScreen + 1) << 8;
    static const bool noSeams = getenv("MELONDS_NANO_SMOOTH_SEAMS") && getenv("MELONDS_NANO_SMOOTH_SEAMS")[0] == '0';
    if (noSeams || (Exact && !getenv("MELONDS_NANO_SMOOTH_SEAMS")))
        pc.Flags |= 1024;
    static const bool global = getenv("MELONDS_NANO_SMOOTH_GLOBAL") && getenv("MELONDS_NANO_SMOOTH_GLOBAL")[0] == '1';
    if (global)
        pc.Flags |= 4096;
    static const int show = getenv("MELONDS_NANO_SMOOTH_SHOW") ? atoi(getenv("MELONDS_NANO_SMOOTH_SHOW")) : 0;
    if (show > 0)
        pc.Flags |= 1 | (show == 3 ? 8 : 0) | (show == 2 ? 16 : 0) | (show == 4 ? 32 : 0) | (show == 5 ? 64 : 0) | (show == 6 || show == 7 ? 128 : 0) | (show == 7 ? 2048 : 0);
    const int scale = std::max(outScreens[0].Scale, outScreens[1].Scale);
    const u32 wx = (u32)(256 * scale + 15) / 16, wy = (u32)(192 * scale + 15) / 16;
    // the 3D scene's moves first (a raster pass, then read by the passes as a texture)
    sched.ProfileCopy("smooth-scene", false);
    sched.Record([img = SceneImg.Img, view = SceneImg.View, dimg = SceneDepth.Img, dview = SceneDepth.View, pipe = ScenePipe,
                  vb = SceneVerts.Buf, first = (VkDeviceSize)RowRing * kSceneVerts * 8 * 4, n = (u32)sceneVerts](VkCommandBuffer cmd)
    {
        VkImageMemoryBarrier2 b[2] {};
        for (int i = 0; i < 2; i++)
        {
            b[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
            b[i].srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
            b[i].srcAccessMask = 0;
            b[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b[i].srcQueueFamilyIndex = b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        }
        b[0].dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        b[0].dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        b[0].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        b[0].image = img;
        b[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b[1].dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        b[1].dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        b[1].newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        b[1].image = dimg;
        b[1].subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 2;
        dep.pImageMemoryBarriers = b;
        vkCmdPipelineBarrier2(cmd, &dep);
        VkRenderingAttachmentInfo color {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingAttachmentInfo depth {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depth.imageView = dview;
        depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        depth.clearValue.depthStencil = {1.0f, 0};
        VkRenderingInfo ri {VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {256, 192}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        ri.pDepthAttachment = &depth;
        vkCmdBeginRendering(cmd, &ri);
        if (n)
        {
            const VkViewport vp {0.0f, 0.0f, 256.0f, 192.0f, 0.0f, 1.0f};
            const VkRect2D sc {{0, 0}, {256, 192}};
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &sc);
            vkCmdBindVertexBuffers(cmd, 0, 1, &vb, &first);
            vkCmdDraw(cmd, n, 1, 0, 0);
        }
        vkCmdEndRendering(cmd);
        VkImageMemoryBarrier2 r = b[0];
        r.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        r.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        r.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        r.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        r.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        r.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &r;
        vkCmdPipelineBarrier2(cmd, &dep);
    });
    sched.ProfileCopy("smooth-scene", true);

    // (one command a pass, each named for MELONDS_VK_PROFILE)
    // (the painter's steps, uPaint.z: the check, the first and the second in-between
    // picture, the history's frame for the next one; -1 the other passes)
    struct Step { int Pass; u32 X, Y; const char* Name; int PaintStep; };
    // (the painter's check right after the native images: a screen it takes is left alone by
    // the estimating passes; its pictures painted at half DS pixels, quarters where the half
    // rate may ask for them, each pixel a block of the out image)
    // (quarters cost four times the halves: a screen at the half rate painted at quarters took
    // 30 ms of GPU on a frame; its quarter pictures at halves land within half a DS pixel.
    // Tests, MELONDS_NANO_SMOOTH_PAINT_QUARTER=1: quarters)
    static const bool quarters = getenv("MELONDS_NANO_SMOOTH_PAINT_QUARTER") && getenv("MELONDS_NANO_SMOOTH_PAINT_QUARTER")[0] == '1';
    int paintScale = scale;
    if (second && quarters ? scale % 4 == 0 : scale % 2 == 0)
        paintScale = second && quarters ? 4 : 2;
    paintScale = std::min(paintScale, 15);
    const u32 px = (u32)(256 * paintScale + 15) / 16, py = (u32)(192 * paintScale + 15) / 16;
    std::vector<Step> steps = {{PNat, 16, 12, "smooth-nat", -1}};
    if (paint)
        steps.push_back({PPaint, 16, 12, "smooth-paint-check", 0});
    for (const Step& st : {Step {PRange, 16, 12, "smooth-range", -1}, Step {PMatch, 32, 24, "smooth-match", -1},
                           Step {PVote, 1, 1, "smooth-vote", -1}, Step {PTidy, 4, 3, "smooth-tidy", -1},
                           Step {PPick, 16, 12, "smooth-pick", -1}, Step {PEdge, 16, 12, "smooth-edge", -1},
                           Step {PDecide, 1, 1, "smooth-decide", -1}})
        steps.push_back(st);
    // (the exact mode with a 3D scene: its pixels taken to each picture's moment, SmoothSplatCS)
    if (Exact && sceneScreen >= 0 && (pc.Flags & 32768) != 0)
        steps.push_back({PSplat, 16, 16, "smooth-splat", -1});
    steps.push_back({PWarp, wx, wy, "smooth-warp", -1});
    if (paint)
    {
        steps.push_back({PPaint, px, py, "smooth-paint-1", 1});
        if (second)
            steps.push_back({PPaint, px, py, "smooth-paint-2", 2});
    }
    // (the exact mode: no made-up look reaches the panel, SmoothSafeCS; ahead of the painter's last
    // step, which clears what it took this frame; tests, MELONDS_NANO_SMOOTH_XSAFE=0)
    // (the exact mode's scenes drawn between the frames, where a screen shows its 3D, SmoothRedrawCS)
    if (redrawTags)
        steps.push_back({PRedraw, wx, wy, "smooth-redraw", -1});
    if (Exact && (pc.Flags & 131072) != 0)
        steps.push_back({PSafe, 16, 16, "smooth-safe", paint ? 0 : -1});
    if (paint)
        steps.push_back({PPaint, 1, 1, "smooth-paint-end", 3});
    steps.push_back({PKeep, wx, wy, "smooth-keep", -1});
    // (a sprite paired with its earlier self moves between the frames whatever its look: one that animates,
    // an enemy, a ring, kept at the frame's place while its level moved at 120 made Sonic Rush judder.
    // Tests, MELONDS_NANO_SMOOTH_PAINT_TILE=1: only sprites whose look stays move)
    static const bool paintTile = getenv("MELONDS_NANO_SMOOTH_PAINT_TILE") && getenv("MELONDS_NANO_SMOOTH_PAINT_TILE")[0] == '1';
    static const int paintForce = getenv("MELONDS_NANO_SMOOTH_PAINT_FORCE") ? atoi(getenv("MELONDS_NANO_SMOOTH_PAINT_FORCE")) : 0;
    static const int rawShow = getenv("MELONDS_NANO_SMOOTH_RAW_SHOW") ? atoi(getenv("MELONDS_NANO_SMOOTH_RAW_SHOW")) : 0;
    static const bool cracksOff = getenv("MELONDS_NANO_SMOOTH_CRACKS") && getenv("MELONDS_NANO_SMOOTH_CRACKS")[0] == '0';
    static const bool gapShow = getenv("MELONDS_NANO_SMOOTH_GAP_SHOW") && getenv("MELONDS_NANO_SMOOTH_GAP_SHOW")[0] == '1';
    static const bool paintMissMap = getenv("MELONDS_NANO_SMOOTH_PAINT_MISSMAP") && getenv("MELONDS_NANO_SMOOTH_PAINT_MISSMAP")[0] == '1';
    static const int paintStack = getenv("MELONDS_NANO_SMOOTH_PAINT_STACK") ? std::clamp(atoi(getenv("MELONDS_NANO_SMOOTH_PAINT_STACK")), 0, 3) : 0;
    bool first = true;
    for (const Step& st : steps)
    {
        SmoothPush spc = pc;
        if (paint)
        {
            spc.Paint[0] = paintSmall;
            spc.Paint[1] = paintLarge;
            spc.Paint[2] = st.PaintStep;
            spc.Paint[3] = (paintTile ? 1 : 0) | (paintForce >= 1 ? 2 : 0) | (paintForce == 2 ? 4 : 0) | (paintForce == 3 ? 16 : 0) | 8 | (paintScale << 8) | (Copy3DScale << 12) |
                            (RedrawHalfNow[0] || RedrawHalfNow[1] ? 0x10000 : 0) | ((paintStack & 3) << 20) | (paintStack == 3 ? (1 << 22) : 0) | (paintMissMap ? (1 << 23) : 0) | (gapShow ? (1 << 24) : 0) | ((rawShow & 3) << 25) | (cracksOff ? (1 << 27) : 0);
        }
        const bool push = first || st.PaintStep >= 0;
        sched.ProfileCopy(st.Name, false);
        sched.Record([pipe = Pipes[st.Pass], layout = Layout, set, spc, st, first, push](VkCommandBuffer cmd)
        {
            // (the history and the state the last frame's passes wrote; then each pass's writes)
            PassBarrier(cmd);
            if (first)
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
            if (push)
                vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(spc), &spc);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            vkCmdDispatch(cmd, st.X, st.Y, st.Pass == PDecide ? 1 : 2);
        });
        sched.ProfileCopy(st.Name, true);
        first = false;
    }
    sched.Record([](VkCommandBuffer cmd) { PassBarrier(cmd); });
    return true;
}

void MotionSmooth::SetLineScroll(const LineScroll* top, const LineScroll* bottom)
{
    if (!top || !bottom)
    {
        LinesGiven = false;
        return;
    }
    memcpy(LinesNow[0], top, sizeof(LinesNow[0]));
    memcpy(LinesNow[1], bottom, sizeof(LinesNow[1]));
    LinesGiven = true;
}

void MotionSmooth::SetSprites(const u8* oam, const int screenOf[2], const bool shown[2])
{
    if (!oam)
    {
        OamGiven = false;
        return;
    }
    memcpy(OamNow, oam, sizeof(OamNow));
    for (int e = 0; e < 2; e++)
    {
        OamScreenNow[e] = screenOf[e];
        OamShownNow[e] = shown[e];
    }
    OamGiven = true;
}

namespace
{
// a sprite's size in pixels from its shape and size bits (attribute 0 bits 14-15,
// attribute 1 bits 14-15)
void SpriteSize(int shape, int size, int& w, int& h)
{
    static const u8 kW[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}};
    static const u8 kH[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    w = shape < 3 ? kW[shape][size] : 0;
    h = shape < 3 ? kH[shape][size] : 0;
}

// a sprite's place and extent on its screen; false when it shows nothing
bool SpriteBox(const u8* oam, int i, int& x, int& y, int& w, int& h, u32& key)
{
    const u16* a = (const u16*)(oam + i * 8);
    const u16 a0 = a[0], a1 = a[1];
    const bool affine = (a0 & 0x100) != 0;
    if (!affine && (a0 & 0x200))
        return false;           // (off)
    if (((a0 >> 10) & 3) == 2)
        return false;           // (a window, not drawn)
    SpriteSize(a0 >> 14, a1 >> 14, w, h);
    if (!w)
        return false;
    if (affine && (a0 & 0x200))
    {
        w *= 2;                 // (the double size box)
        h *= 2;
    }
    y = a0 & 0xFF;
    x = a1 & 0x1FF;
    if (x >= 256)
        x -= 512;
    if (y >= 192 && y + h > 256)
        y -= 256;
    // what must stay the same for the two frames' entries to be one sprite: shape, size,
    // the affine bits, the palette mode
    key = (a0 & 0xE300) | ((u32)(a1 & 0xC000) << 16);
    return true;
}

// A sprite's place for matching (SpriteBox's) and its look: everything of its three
// attributes but the place. Two entries can only be one object seen in two frames when they
// look the same in every bit (the mode, the colours, the size, the flips or the affine group,
// the tile, the priority, the palette)
struct SpriteKey
{
    int X = 0, Y = 0;
    u64 Look = 0;
    bool On = false;
};

void SpriteKeys(const u8* oam, SpriteKey out[128])
{
    for (int i = 0; i < 128; i++)
    {
        SpriteKey& s = out[i];
        int w, h;
        u32 key;
        s.On = SpriteBox(oam, i, s.X, s.Y, w, h, key);
        const u16* a = (const u16*)(oam + i * 8);
        s.Look = (u64)(a[0] & 0xFF00) | ((u64)(a[1] & 0xFE00) << 16) | ((u64)a[2] << 32);
    }
}

// how far apart two places are (DS pixels, the engine's wrap of x at 512 and y at 256), as
// the larger of the two distances; -1 when further than a sprite is taken to move in a frame
int SpriteStep(const SpriteKey& a, const SpriteKey& b)
{
    const int dx = ((a.X - b.X) % 512 + 512 + 256) % 512 - 256;
    const int dy = ((a.Y - b.Y) % 256 + 256 + 128) % 256 - 128;
    const int d = std::max(std::abs(dx), std::abs(dy));
    return d > 63 ? -1 : d;
}

// The entry of `from` that is entry i of `to`: one that looks the same, the nearest, and
// clearly the nearest (the next nearest at least twice as far and 4 pixels further), else
// none. The same entry number wins a tie. -1: none
int NearestSprite(const SpriteKey to[128], const SpriteKey from[128], int i)
{
    const SpriteKey& s = to[i];
    if (!s.On)
        return -1;
    int best = -1, bestD = 1 << 30, nextD = 1 << 30;
    for (int j = 0; j < 128; j++)
    {
        const SpriteKey& o = from[j];
        if (!o.On || o.Look != s.Look)
            continue;
        const int d = SpriteStep(s, o);
        if (d < 0)
            continue;
        if (d < bestD || (d == bestD && j == i))
        {
            if (best >= 0)
                nextD = std::min(nextD, bestD);
            best = j;
            bestD = d;
        }
        else
            nextD = std::min(nextD, d);
    }
    if (best < 0 || (nextD < (1 << 30) && nextD < bestD * 2 + 4))
        return -1;
    return best;
}
}

// Which entries of the frames before are this frame's sprites: per engine and frame back, an
// entry pairs with another only when each is the other's clear nearest look-alike (both
// ways), so a group of the same sprite handed out in a new order each frame pairs each with
// itself, and look-alikes too close to tell apart do not move at all
void MotionSmooth::MatchSprites()
{
    memset(OamMatch, -1, sizeof(OamMatch));
    if (!OamGiven)
        return;
    for (int e = 0; e < 2; e++)
    {
        SpriteKey now[128], then[128];
        SpriteKeys(OamNow + e * 1024, now);
        for (int age = 0; age < 2; age++)
        {
            if (OamKept < age + 1)
                continue;
            SpriteKeys((age == 0 ? OamBefore : OamBefore2) + e * 1024, then);
            for (int i = 0; i < 128; i++)
            {
                const int j = NearestSprite(now, then, i);
                if (j >= 0 && NearestSprite(then, now, j) == i)
                    OamMatch[e][age][i] = (int8_t)j;
            }
        }
    }
}

void MotionSmooth::FillSprites(u32* map, bool restart)
{
    memset(map, 0, (size_t)2 * 192 * 256 * 2 * 4);
    if (!OamGiven || restart || OamKept < 1)
    {
        if (OamGiven)
        {
            memcpy(OamBefore2, OamBefore, sizeof(OamBefore));
            memcpy(OamBefore, OamNow, sizeof(OamNow));
            for (int e = 0; e < 2; e++)
            {
                OamScreenBefore2[e] = OamScreenBefore[e]; OamShownBefore2[e] = OamShownBefore[e];
                OamScreenBefore[e] = OamScreenNow[e]; OamShownBefore[e] = OamShownNow[e];
            }
            OamKept = restart ? 1 : std::min(OamKept + 1, 2);
        }
        return;
    }
    // each engine's sprites, the last of the 128 first so the first, drawn on top, writes last
    for (int e = 0; e < 2; e++)
    {
        if (!OamShownNow[e])
            continue;
        const int k = OamScreenNow[e];
        const u8* now = OamNow + e * 1024;
        const u8* olds[2] = {OamShownBefore[e] && OamScreenBefore[e] == k ? OamBefore + e * 1024 : nullptr,
                             OamKept >= 2 && OamShownBefore2[e] && OamScreenBefore2[e] == k ? OamBefore2 + e * 1024 : nullptr};
        for (int i = 127; i >= 0; i--)
        {
            int x, y, w, h;
            u32 key;
            if (!SpriteBox(now, i, x, y, w, h, key))
                continue;
            u32 vec[2] = {0, 0};
            int x0 = x, y0 = y, x1 = x + w, y1 = y + h;
            for (int j = 0; j < 2; j++)
            {
                int ox, oy, ow, oh;
                u32 okey;
                const int oi = SpriteMatchMoves ? OamMatch[e][j][i] : i;
                if (!olds[j] || oi < 0 || !SpriteBox(olds[j], oi, ox, oy, ow, oh, okey) || okey != key)
                    continue;
                const int dx = x - ox, dy = y - oy;
                if ((dx == 0 && dy == 0) || std::abs(dx) > 63 || std::abs(dy) > 63)
                    continue;
                vec[j] = ((u32)dx & 0xFFu) | (((u32)dy & 0xFFu) << 8) | (1u << 16);
                // (the pixels it covers before and after)
                x0 = std::min(x0, ox);
                y0 = std::min(y0, oy);
                x1 = std::max(x1, ox + ow);
                y1 = std::max(y1, oy + oh);
            }
            // (the exact mode: a sprite with no earlier self but one of the same size, colours and
            // priority near it, its tile another (a capsule that spins as it flies): its place is
            // known, its look between the two is not; both its boxes show the frame's own picture
            // in the in-betweens (bit 17, SmoothPickCS), a clean jump instead of two half copies)
            if (!vec[0] && !vec[1] && SpriteMatchMoves && olds[0] && OamMatch[e][0][i] < 0)
            {
                const u16* a = (const u16*)(now + i * 8);
                int best = -1, bd = 1 << 30;
                int bx = 0, by = 0, bw = 0, bh = 0;
                for (int j = 0; j < 128; j++)
                {
                    int ox, oy, ow, oh;
                    u32 okey;
                    if (!SpriteBox(olds[0], j, ox, oy, ow, oh, okey) || okey != key)
                        continue;
                    const u16* o = (const u16*)(olds[0] + j * 8);
                    if (((o[2] ^ a[2]) & 0xFC00) != 0)
                        continue;           // (the palette and the priority)
                    const int d = std::max(std::abs(x - ox), std::abs(y - oy));
                    if (d == 0 || d > 64 || d >= bd)
                        continue;
                    best = j;
                    bd = d;
                    bx = ox; by = oy; bw = ow; bh = oh;
                }
                if (best >= 0)
                {
                    vec[0] = 1u << 17;
                    x0 = std::min(x0, bx);
                    y0 = std::min(y0, by);
                    x1 = std::max(x1, bx + bw);
                    y1 = std::max(y1, by + bh);
                }
            }
            if (!vec[0] && !vec[1])
                continue;
            if (!vec[0])
                std::swap(vec[0], vec[1]);
            x0 = std::max(x0, 0);
            y0 = std::max(y0, 0);
            x1 = std::min(x1, 256);
            y1 = std::min(y1, 192);
            for (int py = y0; py < y1; py++)
            {
                u32* row = map + (((size_t)k * 192 + py) * 256) * 2;
                for (int px = x0; px < x1; px++)
                {
                    row[px * 2] = vec[0];
                    row[px * 2 + 1] = vec[1];
                }
            }
        }
    }
    memcpy(OamBefore2, OamBefore, sizeof(OamBefore));
    memcpy(OamBefore, OamNow, sizeof(OamNow));
    for (int e = 0; e < 2; e++)
    {
        OamScreenBefore2[e] = OamScreenBefore[e]; OamShownBefore2[e] = OamShownBefore[e];
        OamScreenBefore[e] = OamScreenNow[e]; OamShownBefore[e] = OamShownNow[e];
    }
    OamKept = std::min(OamKept + 1, 2);
}

void MotionSmooth::SetPaint(const PaintFrame* f)
{
    PaintGiven = f && f->Lines && f->Palette;
    for (int e = 0; PaintGiven && e < 2; e++)
        PaintGiven = f->BGVram[e] && f->OBJVram[e] && f->BGExt[e] && f->OBJExt[e] && (f->EngineOf[e] == 0 || f->EngineOf[e] == 1);
    if (PaintGiven)
        PaintNow = *f;
}

// The painter's blocks (SmoothPaintCS.glsl): the small one with the lines' registers, each
// screen's engine's sprite entries and the rows each sprite may cover (where it is now and
// everywhere on the way from where it was in the two frames before: the history's frame is
// one of them), the large one with each screen's engine's memory
void MotionSmooth::FillPaint(u32* small, u32* large)
{
    static_assert(kPaintLineWords == 24, "SmoothPaintCS.glsl kLineWords");
    memcpy(small, PaintNow.Lines, (size_t)2 * 192 * kPaintLineWords * 4);
    u32* oam = small + 2 * 192 * kPaintLineWords;
    u32* rows = oam + 2 * 256;
    memset(rows, 0, (size_t)2 * 192 * 4 * 4);
    for (int k = 0; k < 2; k++)
    {
        const int e = PaintNow.EngineOf[k];
        memcpy(oam + k * 256, OamNow + e * 1024, 1024);
        // (the sprite memory of the frames before, where this engine was on this screen)
        const u8* olds[2] = {OamKept >= 1 && OamScreenBefore[e] == k ? OamBefore + e * 1024 : nullptr,
                             OamKept >= 2 && OamScreenBefore2[e] == k ? OamBefore2 + e * 1024 : nullptr};
        u32* r = rows + k * 192 * 4;
        const u8* now = OamNow + e * 1024;
        for (int i = 0; i < 128; i++)
        {
            const u16 a0 = *(const u16*)(now + i * 8), a1 = *(const u16*)(now + i * 8 + 2);
            if (((a0 >> 8) & 3) == 2)
                continue;               // (off)
            static const u8 kH[16] = {8, 8, 16, 8, 16, 8, 32, 8, 32, 16, 32, 8, 64, 32, 64, 8};
            int h = kH[(a0 >> 14) | ((a1 >> 12) & 0xC)];
            if (((a0 >> 8) & 3) == 3)
                h *= 2;                 // (the double size box)
            const int y = a0 & 0xFF;
            // the rows it covers, from the higher of its places to the lower one's end (in
            // rows from where it is now; the engine wraps them at 256)
            int t0 = 0, t1 = h;
            for (int age = 0; age < 2; age++)
            {
                const u8* o = olds[age];
                const int oi = OamMatch[e][age][i];
                if (!o || oi < 0)
                    continue;
                const int oy = *(const u16*)(o + oi * 8) & 0xFF;
                const int dy = ((oy - y + 128 + 256) & 0xFF) - 128;
                if (std::abs(dy) > 64)
                    continue;           // (the painter takes that for a cut: no way to sweep)
                t0 = std::min(t0, dy);
                t1 = std::max(t1, dy + h);
            }
            const int lo = (y + t0) & 0xFF, span = std::min(t1 - t0, 255);
            for (int row = 0; row < 192; row++)
                if (((row - lo) & 0xFF) < span)
                    r[row * 4 + (i >> 5)] |= 1u << (i & 31);
        }
    }
    // whether each sprite of B looks as it did in the frames before
    u32* looks = rows + 2 * 192 * 4;
    for (int k = 0; k < 2; k++)
        SpriteLooks(looks + k * 128, k);
    // which entry of the frames before each sprite of B is (SmoothPaint.glsl SpriteBack):
    // bits 0-6 the entry one frame back, bit 7 there is one; bits 8-15 the same two back
    u32* match = looks + 2 * 128;
    for (int k = 0; k < 2; k++)
    {
        const int e = PaintNow.EngineOf[k];
        const bool here[2] = {OamKept >= 1 && OamScreenBefore[e] == k, OamKept >= 2 && OamScreenBefore2[e] == k};
        for (int i = 0; i < 128; i++)
        {
            u32 m = 0;
            for (int age = 0; age < 2; age++)
                if (here[age] && OamMatch[e][age][i] >= 0)
                    m |= ((u32)OamMatch[e][age][i] | 0x80u) << (8 * age);
            match[k * 128 + i] = m;
        }
    }
    // per screen whether nothing the painter places moved since the frame one back (bit 0)
    // and two back (bit 1): every line's layer offsets the same, every sprite paired with an
    // entry of that frame where that entry was (SmoothPaint.glsl: such a screen is left to
    // the estimating passes)
    u32* still = match + 2 * 128;
    for (int k = 0; k < 2; k++)
    {
        const int e = PaintNow.EngineOf[k];
        const bool here[2] = {OamKept >= 1 && OamScreenBefore[e] == k, OamKept >= 2 && OamScreenBefore2[e] == k};
        const u8* olds[2] = {OamBefore + e * 1024, OamBefore2 + e * 1024};
        u32 bits = 0;
        for (int age = 0; age < 2; age++)
        {
            if (PaintOffKept < age + 1 || !here[age])
                continue;
            bool same = true;
            // (with the painter taking the 3D layer, MELONDS_NANO_SMOOTH_PAINT3D: a screen that shows
            // it on a line may move with its scene, never still)
            static const bool paint3D = getenv("MELONDS_NANO_SMOOTH_PAINT3D") && getenv("MELONDS_NANO_SMOOTH_PAINT3D")[0] == '1';
            for (int line = 0; line < 192 && same; line++)
                same = (!paint3D || (PaintNow.Lines[((size_t)k * 192 + line) * kPaintLineWords + 23] & 0xF) != 7) &&
                       memcmp(PaintNow.Lines + ((size_t)k * 192 + line) * kPaintLineWords + 3, PaintOff[age][k][line], 8 * 4) == 0;
            for (int i = 0; i < 128 && same; i++)
            {
                const int j = OamMatch[e][age][i];
                if (j < 0)
                    continue;
                const u16* a = (const u16*)(OamNow + e * 1024 + i * 8);
                const u16* o = (const u16*)(olds[age] + j * 8);
                same = (a[0] & 0xFF) == (o[0] & 0xFF) && (a[1] & 0x1FF) == (o[1] & 0x1FF);
            }
            if (same)
                bits |= 1u << age;
        }
        // (bit 2: the screen shows the 3D layer on a line, which this painter does not draw unless
        // it takes the 3D layer too: its check fails at once, SmoothPaint.glsl)
        {
            // (nor with the screen's scene drawn halfway between the frames: the painter places that)
            static const bool paint3DOn = getenv("MELONDS_NANO_SMOOTH_PAINT3D") && getenv("MELONDS_NANO_SMOOTH_PAINT3D")[0] == '1';
            // (bit 3: it does with the scenes drawn between; a picture whose moment has none is left to the warp)
            bool has3D = false;
            for (int line = 0; line < 192 && !has3D && !paint3DOn; line++)
                has3D = (PaintNow.Lines[((size_t)k * 192 + line) * kPaintLineWords + 23] & 0xF) == 7 &&
                        (PaintNow.Lines[((size_t)k * 192 + line) * kPaintLineWords + 20] & 1u) != 0;
            if (has3D)
                bits |= RedrawHalfNow[k] ? 8u : 4u;
            // (tests, MELONDS_NANO_SMOOTH_STILL_LOG=1)
            static const bool stillLog = getenv("MELONDS_NANO_SMOOTH_STILL_LOG") != nullptr;
            if (stillLog && k == 0)
                fprintf(stderr, "smooth: still: top bits %u has3D %d redrawNow %d | the frame before: moments %d %d tags %x\n", bits, (int)has3D,
                        (int)RedrawHalfNow[k], State.Map ? (int)((const volatile u32*)State.Map)[13] : -1,
                        State.Map ? (int)((const volatile u32*)State.Map)[15] : -1, LastRedrawTags);
        }
        still[k] = bits;
    }
    memcpy(PaintOff[1], PaintOff[0], sizeof(PaintOff[0]));
    for (int k = 0; k < 2; k++)
        for (int line = 0; line < 192; line++)
            memcpy(PaintOff[0][k][line], PaintNow.Lines + ((size_t)k * 192 + line) * kPaintLineWords + 3, 8 * 4);
    PaintOffKept = std::min(PaintOffKept + 1, 2);
    // (this frame's looks for the next frames)
    std::swap(Looks[0], Looks[1]);
    {
        SpriteLook& l = Looks[0];
        for (int e = 0; e < 2; e++)
        {
            l.Obj[e].assign(PaintNow.OBJVram[e], PaintNow.OBJVram[e] + (e == 0 ? 256 * 1024 : 128 * 1024));
            l.ObjExt[e].assign(PaintNow.OBJExt[e], PaintNow.OBJExt[e] + 8 * 1024);
            l.DispCnt[e] = 0;
        }
        memcpy(l.Pal, PaintNow.Palette, sizeof(l.Pal));
        for (int k = 0; k < 2; k++)
            l.DispCnt[PaintNow.EngineOf[k]] = PaintNow.Lines[((size_t)k * 192 + 191) * kPaintLineWords];
        l.Valid = true;
    }
    // the large block: each screen's engine's palettes and memory
    u32* pal = large;
    u32* bgext = pal + 2 * 256;
    u32* objext = bgext + 2 * 8192;
    u32* bgvram = objext + 2 * 2048;
    u32* objvram = bgvram + 2 * 131072;
    for (int k = 0; k < 2; k++)
    {
        const int e = PaintNow.EngineOf[k];
        memcpy(pal + k * 256, PaintNow.Palette + e * 1024, 1024);
        memcpy(bgext + k * 8192, PaintNow.BGExt[e], 32 * 1024);
        memcpy(objext + k * 2048, PaintNow.OBJExt[e], 8 * 1024);
        memcpy(bgvram + k * 131072, PaintNow.BGVram[e], e == 0 ? 512 * 1024 : 128 * 1024);
        memcpy(objvram + k * 65536, PaintNow.OBJVram[e], e == 0 ? 256 * 1024 : 128 * 1024);
    }
}

namespace
{
// the bytes of OBJ VRAM a sprite's graphics take, as runs (address, length; the engine's mask
// applies), from its attributes and the engine's DISPCNT (the same addressing the painter uses)
template <typename F>
void SpriteGraphics(u16 a0, u16 a1, u16 a2, u32 dispcnt, F run)
{
    static const u8 kW[16] = {8, 16, 8, 8, 16, 32, 8, 8, 32, 32, 16, 8, 64, 64, 32, 8};
    static const u8 kH[16] = {8, 8, 16, 8, 16, 8, 32, 8, 32, 16, 32, 8, 64, 32, 64, 8};
    const int si = (a0 >> 14) | ((a1 >> 12) & 0xC);
    const u32 w = kW[si], h = kH[si];
    const u32 tilenum = a2 & 0x3FF;
    if (((a0 >> 10) & 3) == 3)
    {
        // a bitmap sprite: a row of direct colours per line
        if ((dispcnt & 0x60) == 0x60)
            return;
        if (dispcnt & 0x40)
        {
            run(tilenum << (7 + ((dispcnt >> 22) & 1)), w * h * 2);
            return;
        }
        const u32 base = (dispcnt & 0x20) ? ((tilenum & 0x1F) << 4) + ((tilenum & 0x3E0) << 7) : ((tilenum & 0xF) << 4) + ((tilenum & 0x3F0) << 7);
        const u32 stride = (dispcnt & 0x20) ? 512 : 256;
        for (u32 y = 0; y < h; y++)
            run(base + y * stride, w * 2);
        return;
    }
    const u32 tileBytes = (a0 & 0x2000) ? 64 : 32;
    if (dispcnt & 0x10)
    {
        run((tilenum << ((dispcnt >> 20) & 3)) << 5, (w / 8) * (h / 8) * tileBytes);
        return;
    }
    for (u32 r = 0; r < h / 8; r++)
        run((tilenum + r * 32) << 5, (w / 8) * tileBytes);
}

bool SameBytes(const u8* a, const u8* b, u32 addr, u32 len, u32 mask)
{
    while (len)
    {
        const u32 at = addr & mask;
        const u32 n = std::min(len, mask + 1 - at);
        if (memcmp(a + at, b + at, n) != 0)
            return false;
        addr += n;
        len -= n;
    }
    return true;
}
}

void MotionSmooth::SpriteLooks(u32* flags, int k)
{
    const int e = PaintNow.EngineOf[k];
    const u8* oam = OamNow + e * 1024;
    const u32 mask = e == 0 ? 0x3FFFF : 0x1FFFF;
    const u32 dispcnt = PaintNow.Lines[((size_t)k * 192 + 191) * kPaintLineWords];
    for (int i = 0; i < 128; i++)
    {
        const u16 a0 = *(const u16*)(oam + i * 8), a1 = *(const u16*)(oam + i * 8 + 2), a2 = *(const u16*)(oam + i * 8 + 4);
        u32 f = 0;
        for (int age = 0; age < 2; age++)
        {
            const SpriteLook& l = Looks[age];
            if (!l.Valid || ((l.DispCnt[e] ^ dispcnt) & 0x80700070u) != 0)
                continue;
            bool same = true;
            SpriteGraphics(a0, a1, a2, dispcnt, [&](u32 addr, u32 len)
            {
                same = same && SameBytes(l.Obj[e].data(), PaintNow.OBJVram[e], addr, len, mask);
            });
            if (same && ((a0 >> 10) & 3) != 3)
            {
                // the colours it takes
                const u8* palNow = PaintNow.Palette + e * 1024 + 0x200;
                const u8* palThen = l.Pal + e * 1024 + 0x200;
                if (!(a0 & 0x2000))
                    same = memcmp(palNow + (a2 >> 12) * 32, palThen + (a2 >> 12) * 32, 32) == 0;
                else if (dispcnt & 0x80000000u)
                    same = memcmp(PaintNow.OBJExt[e] + (a2 >> 12) * 512, l.ObjExt[e].data() + (a2 >> 12) * 512, 512) == 0;
                else
                    same = memcmp(palNow, palThen, 512) == 0;
            }
            if (same)
                f |= 1u << age;
        }
        flags[i] = f;
    }
}

void MotionSmooth::SetScene(const ScenePoly* polys, int n, int screen)
{
    if (!polys || screen < 0)
    {
        SceneGiven = false;
        return;
    }
    SceneNow.assign(polys, polys + std::min(n, 2048));
    SceneScreen = screen;
    SceneGiven = true;
}

namespace
{
// the affine map from texture coordinates to screen of a polygon, least squares over its
// vertices (screen = m[0..2] . (s, t, 1), m[3..5] for y); false when its texture
// coordinates do not span a plane (a line, a point)
bool FitTexToScreen(const MotionSmooth::ScenePoly& p, double m[6])
{
    double ss = 0, st = 0, s1 = 0, tt = 0, t1 = 0, n = 0;
    double sx = 0, tx = 0, x1 = 0, sy = 0, ty = 0, y1 = 0;
    for (int v = 0; v < p.N; v++)
    {
        const double s = p.S[v], t = p.T[v];
        ss += s * s; st += s * t; s1 += s; tt += t * t; t1 += t; n += 1;
        sx += s * p.X[v]; tx += t * p.X[v]; x1 += p.X[v];
        sy += s * p.Y[v]; ty += t * p.Y[v]; y1 += p.Y[v];
    }
    // the normal equations A m = rhs, A = [ss st s1; st tt t1; s1 t1 n], by Cramer's rule
    const double A[3][3] = {{ss, st, s1}, {st, tt, t1}, {s1, t1, n}};
    auto det3 = [](const double M[3][3])
    {
        return M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
               M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
    };
    const double det = det3(A);
    if (std::abs(det) < 1e-6 * std::max(1.0, ss * tt * n))
        return false;
    auto solve = [&](double r0, double r1, double r2, double* out)
    {
        const double r[3] = {r0, r1, r2};
        for (int c = 0; c < 3; c++)
        {
            double M[3][3];
            for (int i = 0; i < 3; i++)
                for (int j = 0; j < 3; j++)
                    M[i][j] = j == c ? r[i] : A[i][j];
            out[c] = det3(M) / det;
        }
    };
    solve(sx, tx, x1, m);
    solve(sy, ty, y1, m + 3);
    return true;
}

// A planar polygon in perspective: s/w, t/w and 1/w are affine in the screen position.
// Fitted over the polygon's vertices (least squares, exact for three), the screen position
// where texel (s, t) lies solves s * (1/w)(x, y) = (s/w)(x, y), t * (1/w)(x, y) = (t/w)(x, y)
struct TexPlane
{
    double SW[3], TW[3], IW[3];     // a x + b y + c each
};

// fits v = a x + b y + c over the polygon's vertices; false when they lie on a line
bool FitPlane(const MotionSmooth::ScenePoly& p, const double* val, double out[3])
{
    double xx = 0, xy = 0, x1 = 0, yy = 0, y1 = 0, n = 0, xv = 0, yv = 0, v1 = 0;
    for (int v = 0; v < p.N; v++)
    {
        const double x = p.X[v], y = p.Y[v];
        xx += x * x; xy += x * y; x1 += x; yy += y * y; y1 += y; n += 1;
        xv += x * val[v]; yv += y * val[v]; v1 += val[v];
    }
    const double A[3][3] = {{xx, xy, x1}, {xy, yy, y1}, {x1, y1, n}};
    auto det3 = [](const double M[3][3])
    {
        return M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
               M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
    };
    const double det = det3(A);
    if (std::abs(det) < 1e-6 * std::max(1.0, xx * yy * n))
        return false;
    const double r[3] = {xv, yv, v1};
    for (int c = 0; c < 3; c++)
    {
        double M[3][3];
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                M[i][j] = j == c ? r[i] : A[i][j];
        out[c] = det3(M) / det;
    }
    return true;
}

bool FitTexPlane(const MotionSmooth::ScenePoly& p, TexPlane& tp)
{
    double sw[10], tw[10], iw[10];
    for (int v = 0; v < p.N; v++)
    {
        if (!(p.W[v] > 0.0f))
            return false;
        iw[v] = 1.0 / p.W[v];
        sw[v] = p.S[v] * iw[v];
        tw[v] = p.T[v] * iw[v];
    }
    return FitPlane(p, sw, tp.SW) && FitPlane(p, tw, tp.TW) && FitPlane(p, iw, tp.IW);
}

// the screen position of texel (s, t) on the plane; false when it is not on the plane's
// visible side (behind the eye) or the system is degenerate
bool TexelOnScreen(const TexPlane& tp, double s, double t, double& x, double& y)
{
    const double a1 = tp.SW[0] - s * tp.IW[0], b1 = tp.SW[1] - s * tp.IW[1], c1 = s * tp.IW[2] - tp.SW[2];
    const double a2 = tp.TW[0] - t * tp.IW[0], b2 = tp.TW[1] - t * tp.IW[1], c2 = t * tp.IW[2] - tp.TW[2];
    const double det = a1 * b2 - a2 * b1;
    if (std::abs(det) < 1e-12)
        return false;
    x = (c1 * b2 - c2 * b1) / det;
    y = (a1 * c2 - a2 * c1) / det;
    return tp.IW[0] * x + tp.IW[1] * y + tp.IW[2] > 0.0;
}
}

// (GPU3D_ScenePairs.cpp: the renderer pairs a scene's polygons the same way for its scenes drawn
// between the frames)
void MotionSmooth::ScenePairs(const std::vector<ScenePoly>& now, const std::vector<ScenePoly>& then, std::vector<int>& out)
{
    static thread_local std::vector<uint8_t> starts;    // (the loops' starts: not used here)
    // (tests, MELONDS_NANO_SMOOTH_PAIR_TIME=1: what the pairing costs here)
    static const bool pairTime = getenv("MELONDS_NANO_SMOOTH_PAIR_TIME") != nullptr;
    const auto pt0 = std::chrono::steady_clock::now();
    melonDS::PairScenePolys(now, then, out, starts, false);
    if (pairTime)
    {
        static double acc = 0.0, most = 0.0;
        static long n = 0;
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - pt0).count();
        acc += us;
        most = std::max(most, us);
        if ((++n % 120) == 0)
        {
            fprintf(stderr, "smooth: frontend pairing %.0f us a call, at most %.0f (%zu polygons now, %zu then)\n", acc / 120, most, now.size(), then.size());
            acc = most = 0.0;
        }
    }
}

int MotionSmooth::FillScene(float* out, bool restart, int& screen)
{
    screen = -1;
    int nv = 0;
    // (a screen whose 3D comes from the scenes drawn between this frame needs no moves for its polygons: pairing
    // them here as well, twice a frame on this thread, cost a scene of 1600 polygons its frame rate, Pokemon Black
    // 2's title. Tests, MELONDS_NANO_SMOOTH_SCENE_ALWAYS=1: paired all the same)
    static const bool sceneAlways = getenv("MELONDS_NANO_SMOOTH_SCENE_ALWAYS") && getenv("MELONDS_NANO_SMOOTH_SCENE_ALWAYS")[0] == '1';
    // (one 3D screen only: a game drawing its 3D on both screens in turn, Zelda, shows each screen's scene a frame
    // late through the capture and needs the moves there; without them its bottom screen broke up)
    const bool covered = Exact && !sceneAlways && SceneScreen >= 0 && SceneScreen < 2 && RedrawHalfNow[SceneScreen] &&
                         !RedrawHalfNow[SceneScreen ^ 1] && SceneScreenBefore == SceneScreen && SceneScreenBefore2 == SceneScreen;
    if (SceneGiven && !restart && SceneKept >= 1 && !covered)
    {
        const std::vector<ScenePoly>* olds[2] = {&SceneBefore, SceneKept >= 2 ? &SceneBefore2 : nullptr};
        // (the exact mode: which polygon of each earlier frame each of this frame's is, ScenePairs)
        std::vector<int> pairs[2];
        // (tests, MELONDS_NANO_SMOOTH_X3D=0: the 3D moves as committed in the exact mode too)
        static const bool x3d = !(getenv("MELONDS_NANO_SMOOTH_X3D") && getenv("MELONDS_NANO_SMOOTH_X3D")[0] == '0');
        const bool Exact = this->Exact && x3d;
        // (only a scene drawn for the same screen: a game that draws each screen's 3D every
        // other frame, the other camera's scene in between, pairs with the one two back)
        const int screensBefore[2] = {SceneScreenBefore, SceneScreenBefore2};
        if (Exact)
            for (int j = 0; j < 2; j++)
                if (olds[j] && screensBefore[j] == SceneScreen)
                    ScenePairs(SceneNow, *olds[j], pairs[j]);
        for (size_t i = 0; i < SceneNow.size() && nv + 24 <= kSceneVerts; i++)
        {
            const ScenePoly& p = SceneNow[i];
            if (p.N < 3)
                continue;
            // (the exact mode, MotionSmooth::SetExact(): the polygon's perspective mapping; else
            // the affine fit of the committed behaviour)
            float mv[10][4];
            bool any = false;
            if (Exact)
            {
                // each vertex's move: where the same vertex was, the earlier polygon at the same
                // place in the list with the same look and as many vertices (every vertex within
                // 64 pixels: the game drew the same polygon). A polygon the clipping cut
                // differently: its texel's place in that polygon, by its perspective mapping
                // between texture and screen (1000: none). The pixels' check takes neither
                // where the picture says otherwise (SmoothPickCS)
                for (int j = 0; j < 2; j++)
                {
                    const int oi = olds[j] && i < pairs[j].size() ? pairs[j][i] : -1;
                    const ScenePoly* o = oi >= 0 ? &(*olds[j])[oi] : (olds[j] && i < olds[j]->size() ? &(*olds[j])[i] : nullptr);
                    if (oi >= 0)
                    {
                        // (the earlier loop's start that fits best, ScenePairs)
                        int rot = 0;
                        float rd = 1e9f;
                        for (int r = 0; r < p.N && rd > 16.0f; r++)
                        {
                            float d = 0.0f;
                            for (int v = 0; v < p.N; v++)
                            {
                                const int w = (v + r) % p.N;
                                d = std::max(d, std::max(std::abs(p.X[v] - o->X[w]), std::abs(p.Y[v] - o->Y[w])));
                            }
                            if (d < rd)
                            {
                                rd = d;
                                rot = r;
                            }
                        }
                        // (a surface does not stretch by more than 12 pixels across one polygon from
                        // one frame to the next: such a pair is two different polygons)
                        float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
                        for (int v = 0; v < p.N; v++)
                        {
                            const int w = (v + rot) % p.N;
                            const float m[2] = {p.X[v] - o->X[w], p.Y[v] - o->Y[w]};
                            for (int c = 0; c < 2; c++)
                            {
                                lo[c] = std::min(lo[c], m[c]);
                                hi[c] = std::max(hi[c], m[c]);
                            }
                        }
                        if (rd <= 64.0f && hi[0] - lo[0] <= 12.0f && hi[1] - lo[1] <= 12.0f)
                        {
                            // (a texture that slides over its polygon, the game's texture coordinates
                            // changed between the frames (water, a waterfall): what moves on the screen is
                            // the texel, so each vertex's texel is looked up where it was in the earlier
                            // polygon, by that polygon's perspective mapping; tests only,
                            // MELONDS_NANO_SMOOTH_XSLIDE=1: a texture that changes its picture by its
                            // coordinates (clouds, an animation sheet) has no such move, Zelda's sky)
                            static const bool xslide = getenv("MELONDS_NANO_SMOOTH_XSLIDE") && getenv("MELONDS_NANO_SMOOTH_XSLIDE")[0] == '1';
                            bool slides = false;
                            for (int v = 0; v < p.N && xslide; v++)
                            {
                                const int w = (v + rot) % p.N;
                                slides = slides || std::abs(p.S[v] - o->S[w]) > 0.25f || std::abs(p.T[v] - o->T[w]) > 0.25f;
                            }
                            TexPlane tp;
                            bool slid = slides && FitTexPlane(*o, tp);
                            for (int v = 0; v < p.N && slid; v++)
                            {
                                double px = 0.0, py = 0.0;
                                slid = TexelOnScreen(tp, p.S[v], p.T[v], px, py) && std::abs(p.X[v] - px) <= 64.0 &&
                                       std::abs(p.Y[v] - py) <= 64.0;
                                mv[v][j * 2] = (float)(p.X[v] - px);
                                mv[v][j * 2 + 1] = (float)(p.Y[v] - py);
                            }
                            SlideCount[slides ? (slid ? 2 : 1) : 0]++;
                            if (!slid)
                                for (int v = 0; v < p.N; v++)
                                {
                                    const int w = (v + rot) % p.N;
                                    mv[v][j * 2] = p.X[v] - o->X[w];
                                    mv[v][j * 2 + 1] = p.Y[v] - o->Y[w];
                                }
                            any = true;
                            continue;
                        }
                        // (no move for it from that frame: not the texture fit of another polygon)
                        for (int v = 0; v < p.N; v++)
                            mv[v][j * 2] = mv[v][j * 2 + 1] = 1000.0f;
                        continue;
                    }
                    TexPlane tp;
                    bool fit = o && screensBefore[j] == SceneScreen && o->N >= 3 && o->Key == p.Key && FitTexPlane(*o, tp);
                    for (int v = 0; v < p.N; v++)
                    {
                        double px = 0.0, py = 0.0;
                        if (!fit || !TexelOnScreen(tp, p.S[v], p.T[v], px, py) || std::abs(p.X[v] - px) > 64.0 ||
                            std::abs(p.Y[v] - py) > 64.0)
                        {
                            mv[v][j * 2] = mv[v][j * 2 + 1] = 1000.0f;
                            continue;
                        }
                        mv[v][j * 2] = (float)(p.X[v] - px);
                        mv[v][j * 2 + 1] = (float)(p.Y[v] - py);
                        any = true;
                    }
                }
            }
            else
            {
                // each vertex's move: its texel's place in the earlier polygon at the same place
                // in the list with the same look, by that polygon's mapping from texture to
                // screen (a least squares affine fit over its vertices; 1000: none)
                for (int j = 0; j < 2; j++)
                {
                    const ScenePoly* o = olds[j] && i < olds[j]->size() ? &(*olds[j])[i] : nullptr;
                    double m[6];
                    const bool fit = o && o->N >= 3 && o->Key == p.Key && FitTexToScreen(*o, m);
                    for (int v = 0; v < p.N; v++)
                    {
                        if (!fit)
                        {
                            mv[v][j * 2] = mv[v][j * 2 + 1] = 1000.0f;
                            continue;
                        }
                        const double px = m[0] * p.S[v] + m[1] * p.T[v] + m[2];
                        const double py = m[3] * p.S[v] + m[4] * p.T[v] + m[5];
                        mv[v][j * 2] = (float)(p.X[v] - px);
                        mv[v][j * 2 + 1] = (float)(p.Y[v] - py);
                    }
                    any = any || fit;
                }
            }
            if (!any)
                continue;
            static const bool sceneLog = getenv("MELONDS_NANO_SMOOTH_SCENELOG") != nullptr;
            static int logged = 0;
            if (sceneLog && logged < 40 && i < 4)
            {
                logged++;
                fprintf(stderr, "smooth: 3D polygon %zu of %zu: %d vertices, v0 at %.1f,%.1f tex %.1f,%.1f moves %.2f,%.2f / %.2f,%.2f\n", i,
                        SceneNow.size(), p.N, p.X[0], p.Y[0], p.S[0], p.T[0], mv[0][0], mv[0][1], mv[0][2], mv[0][3]);
            }
            for (int t = 1; t + 1 < p.N; t++)
            {
                const int vs[3] = {0, t, t + 1};
                for (int v : vs)
                {
                    float* o = out + (size_t)nv * 8;
                    o[0] = p.X[v];
                    o[1] = p.Y[v];
                    o[2] = std::clamp(p.Z[v], 0.0f, 1.0f);
                    o[3] = mv[v][0];
                    o[4] = mv[v][1];
                    o[5] = mv[v][2];
                    o[6] = mv[v][3];
                    // (the exact mode: the vertex's W, so its moves are spread over the polygon
                    // in perspective; 1 as committed, flat on the screen)
                    static const bool persp = !(getenv("MELONDS_NANO_SMOOTH_X3DW") && getenv("MELONDS_NANO_SMOOTH_X3DW")[0] == '0');
                    o[7] = Exact && persp && p.W[v] > 0.0f ? p.W[v] / 4096.0f : 1.0f;
                    nv++;
                }
            }
        }
        screen = SceneScreen;
    }
    if (SceneGiven)
    {
        SceneBefore2.swap(SceneBefore);
        SceneBefore = SceneNow;
        SceneScreenBefore2 = SceneScreenBefore;
        SceneScreenBefore = SceneScreen;
        SceneKept = restart ? 1 : std::min(SceneKept + 1, 2);
    }
    return nv;
}

bool MotionSmooth::HalfRateNear() const
{
    if (!State.Map)
        return false;
    const volatile u32* w = (const volatile u32*)State.Map;
    // (the plan enters the half rate at 12 frames in turn; from 9 the second image is
    // drawn, a frame or two of the plan's state still on its way here)
    return w[kModeWord] == 1u || w[kModeWord + 1] == 1u || w[kAlternateWord] >= 9u || w[kAlternateWord + 1] >= 9u;
}

bool MotionSmooth::HalfRateNearOn(int k) const
{
    if (!State.Map || k < 0 || k > 1)
        return false;
    const volatile u32* w = (const volatile u32*)State.Map;
    return w[kModeWord + k] == 1u || w[kAlternateWord + k] >= 9u;
}

MotionSmooth::Stats MotionSmooth::Read() const
{
    Stats s;
    if (!State.Map)
        return s;
    const volatile u32* w = (const volatile u32*)State.Map;
    s.Frames = w[kStatFramesWord];
    s.Smoothed = w[kStatFramesWord + 1];
    s.Whole = w[kStatFramesWord + 2];
    s.HalfRate = w[kStatFramesWord + 3];
    s.Switches = w[kStatFramesWord + 4];
    for (int i = 0; i < 10; i++)
        s.Last[i] = w[kLastCountsWord + i];
    for (int k = 0; k < 2; k++)
    {
        s.Painted[k] = w[kStatPaintWord + k];
        s.PaintMissLast[k] = w[kPaintLastMissWord + k];
        s.PaintHist[k] = w[kPaintLastMissWord - 4 + k];
    }
    s.PaintNowBlock = (u32)(PaintSlot * (int)kPaintSmallWords + 1);
    return s;
}

void MotionSmooth::Shutdown(Scheduler& sched)
{
    if (!Ctx)
        return;
    sched.WaitIdle();
    DropImages(sched);
    for (Image* img : {&NatCur, &NatHist, &RangeCur, &RangeHist, &FieldRaw, &Field, &FieldHist, &PickRaw, &Pick, &NatPrev, &Splat, &Copy3D,
                       &RedrawPics, &RedrawMask})
        if (*img)
        {
            sched.DestroyImage(*img);
            *img = Image {};
        }
    if (State.Buf)
        sched.DestroyBuffer(State);
    if (Rows.Buf)
        sched.DestroyBuffer(Rows);
    if (Sprites.Buf)
        sched.DestroyBuffer(Sprites);
    if (SceneVerts.Buf)
        sched.DestroyBuffer(SceneVerts);
    if (PaintView)
        vkDestroyBufferView(Ctx->Device, PaintView, nullptr);
    PaintView = VK_NULL_HANDLE;
    if (Paint.Buf)
        sched.DestroyBuffer(Paint);
    for (Image* img : {&SceneImg, &SceneDepth})
        if (*img)
        {
            sched.DestroyImage(*img);
            *img = Image {};
        }
    if (ScenePipe) vkDestroyPipeline(Ctx->Device, ScenePipe, nullptr);
    if (SceneLayout) vkDestroyPipelineLayout(Ctx->Device, SceneLayout, nullptr);
    if (SceneVS) vkDestroyShaderModule(Ctx->Device, SceneVS, nullptr);
    if (SceneFS) vkDestroyShaderModule(Ctx->Device, SceneFS, nullptr);
    ScenePipe = VK_NULL_HANDLE;
    SceneLayout = VK_NULL_HANDLE;
    SceneVS = SceneFS = VK_NULL_HANDLE;
    for (int i = 0; i < kPasses; i++)
    {
        if (Pipes[i]) vkDestroyPipeline(Ctx->Device, Pipes[i], nullptr);
        if (Modules[i]) vkDestroyShaderModule(Ctx->Device, Modules[i], nullptr);
        Pipes[i] = VK_NULL_HANDLE;
        Modules[i] = VK_NULL_HANDLE;
    }
    if (Sampler) vkDestroySampler(Ctx->Device, Sampler, nullptr);
    if (Nearest) vkDestroySampler(Ctx->Device, Nearest, nullptr);
    Nearest = VK_NULL_HANDLE;
    if (Pool) vkDestroyDescriptorPool(Ctx->Device, Pool, nullptr);
    if (Layout) vkDestroyPipelineLayout(Ctx->Device, Layout, nullptr);
    if (SetLayout) vkDestroyDescriptorSetLayout(Ctx->Device, SetLayout, nullptr);
    Sampler = VK_NULL_HANDLE;
    Pool = VK_NULL_HANDLE;
    Layout = VK_NULL_HANDLE;
    SetLayout = VK_NULL_HANDLE;
    Ctx = nullptr;
}

}
