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

#include <assert.h>
#include <string.h>
#include <stdlib.h>
#include <stddef.h>
#include <algorithm>
#include "GPU_Vulkan.h"
#include "GPU2D_Vulkan.h"
#include "GPU.h"
#include "GPU3D.h"
#include "Platform.h"

namespace melonDS
{
using Platform::Log;
using Platform::LogLevel;
using namespace Vulkan;

static const u32 k2DLayerPreVS_spv[] =
#include "Vulkan_shaders/2DLayerPreVS.spv.inc"
;
static const u32 k2DLayerPreFS_spv[] =
#include "Vulkan_shaders/2DLayerPreFS.spv.inc"
;
static const u32 k2DSpritePreVS_spv[] =
#include "Vulkan_shaders/2DSpritePreVS.spv.inc"
;
static const u32 k2DSpritePreFS_spv[] =
#include "Vulkan_shaders/2DSpritePreFS.spv.inc"
;
static const u32 k2DSpriteVS_spv[] =
#include "Vulkan_shaders/2DSpriteVS.spv.inc"
;
static const u32 k2DSpriteFS_spv[] =
#include "Vulkan_shaders/2DSpriteFS.spv.inc"
;
static const u32 k2DCompositorVS_spv[] =
#include "Vulkan_shaders/2DCompositorVS.spv.inc"
;
static const u32 k2DCompositorFS_spv[] =
#include "Vulkan_shaders/2DCompositorFS.spv.inc"
;
static const u32 k2DCompositorFS_R_spv[] =
#include "Vulkan_shaders/2DCompositorFS_R.spv.inc"
;
static const u32 k2DCompositorFS_A_spv[] =
#include "Vulkan_shaders/2DCompositorFS_A.spv.inc"
;
static const u32 k2DResolve_CS_spv[] =
#include "Vulkan_shaders/2DResolve_CS.spv.inc"
;
static const u32 k2DCompositorFS_RD_spv[] =
#include "Vulkan_shaders/2DCompositorFS_RD.spv.inc"
;
static const u32 k2DCompositorFS_AD_spv[] =
#include "Vulkan_shaders/2DCompositorFS_AD.spv.inc"
;


static DescriptorCache::Binding UBOBinding(VkBuffer buf, VkDeviceSize range)
{
    DescriptorCache::Binding b {};
    b.Type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    b.View = VK_NULL_HANDLE;
    b.Sampler = VK_NULL_HANDLE;
    b.Buf = buf;
    b.Range = range;
    return b;
}

static DescriptorCache::Binding TexBinding(const Image& img, VkSampler sampler)
{
    DescriptorCache::Binding b {};
    b.Type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b.View = img.View;
    b.Sampler = sampler;
    b.Buf = VK_NULL_HANDLE;
    b.Range = 0;
    return b;
}

static DescriptorCache::Binding StorageBinding(const Image& img)
{
    DescriptorCache::Binding b {};
    b.Type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    b.View = img.View;
    b.Sampler = VK_NULL_HANDLE;
    b.Buf = VK_NULL_HANDLE;
    b.Range = 0;
    return b;
}

// set 0: `numubo` dynamic uniform buffers, set 1: `numtex` combined image samplers
static bool CreateSetLayouts(Context& ctx, u32 numubo, u32 numtex, VkShaderStageFlags uboShaders,
                             VkDescriptorSetLayout* out)
{
    for (int s = 0; s < 2; s++)
    {
        u32 count = s ? numtex : numubo;
        std::vector<VkDescriptorSetLayoutBinding> bindings(count);
        for (u32 i = 0; i < count; i++)
        {
            VkDescriptorSetLayoutBinding& b = bindings[i];
            b = {};
            b.binding = i;
            b.descriptorType = s ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            b.descriptorCount = 1;
            b.stageFlags = s ? (VkShaderStageFlags)VK_SHADER_STAGE_FRAGMENT_BIT : uboShaders;
        }

        VkDescriptorSetLayoutCreateInfo ci {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ci.bindingCount = count;
        ci.pBindings = count ? bindings.data() : nullptr;
        VkResult res = vkCreateDescriptorSetLayout(ctx.Device, &ci, nullptr, &out[s]);
        if (res != VK_SUCCESS)
        {
            Log(LogLevel::Error, "GPU2D_Vulkan: vkCreateDescriptorSetLayout failed: %s\n", ResultString(res));
            return false;
        }
    }
    return true;
}

// the former loose uniforms: one s32 push constant seen by both shaders
static bool CreateLayout(Context& ctx, const VkDescriptorSetLayout* sets, VkPipelineLayout& out)
{
    VkPushConstantRange pc {};
    pc.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pc.offset = 0;
    pc.size = sizeof(s32);

    VkPipelineLayoutCreateInfo ci {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    ci.setLayoutCount = 2;
    ci.pSetLayouts = sets;
    ci.pushConstantRangeCount = 1;
    ci.pPushConstantRanges = &pc;
    VkResult res = vkCreatePipelineLayout(ctx.Device, &ci, nullptr, &out);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "GPU2D_Vulkan: vkCreatePipelineLayout failed: %s\n", ResultString(res));
        return false;
    }
    return true;
}

static void PushS32(Recorder& cmd, VkPipelineLayout layout, s32 val)
{
    cmd.PushConstants(layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(s32), &val);
}

static void SetViewportScissor(Recorder& cmd, u32 vpw, u32 vph, const VkRect2D& scissor)
{
    VkViewport vp {};
    vp.x = 0;
    vp.y = 0;
    vp.width = (float)vpw;
    vp.height = (float)vph;
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    cmd.SetViewport(0, 1, &vp);
    cmd.SetScissor(0, 1, &scissor);
}



namespace
{
// the push constants of 2DCompositorFS built with Dual (std430)
struct sDualLine
{
    s32 Config;
    s32 Misc;           // BG mosaic enable bits, BG mosaic size << 4
    s32 Offset[4][2];   // BGOffset
    s32 Pad[2];
    s32 Rot[2][4];      // BGRotscale
};
static_assert(sizeof(sDualLine) == 80);
}

VKRenderer2D::VKRenderer2D(melonDS::GPU2D& gpu2D, VKRenderer& parent)
    : Renderer2D(gpu2D), Parent(parent)
{
    ScaleFactor = 0;
}

bool VKRenderer2D::InitShaders()
{
    Context& ctx = Parent.Ctx;

    // compile shaders

    const ShaderBlob blobs[Shader_Count] = {
        {k2DLayerPreVS_spv, sizeof(k2DLayerPreVS_spv)},
        {k2DLayerPreFS_spv, sizeof(k2DLayerPreFS_spv)},
        {k2DSpritePreVS_spv, sizeof(k2DSpritePreVS_spv)},
        {k2DSpritePreFS_spv, sizeof(k2DSpritePreFS_spv)},
        {k2DSpriteVS_spv, sizeof(k2DSpriteVS_spv)},
        {k2DSpriteFS_spv, sizeof(k2DSpriteFS_spv)},
        {k2DCompositorVS_spv, sizeof(k2DCompositorVS_spv)},
        {k2DCompositorFS_spv, sizeof(k2DCompositorFS_spv)},
        {k2DCompositorFS_R_spv, sizeof(k2DCompositorFS_R_spv)},
        {k2DCompositorFS_A_spv, sizeof(k2DCompositorFS_A_spv)},
        {k2DResolve_CS_spv, sizeof(k2DResolve_CS_spv)},
        {k2DCompositorFS_RD_spv, sizeof(k2DCompositorFS_RD_spv)},
        {k2DCompositorFS_AD_spv, sizeof(k2DCompositorFS_AD_spv)},
    };
    for (int i = 0; i < Shader_Count; i++)
    {
        Shaders[i] = CreateShaderModule(ctx, blobs[i]);
        if (Shaders[i] == VK_NULL_HANDLE)
            return false;
    }

    // the uniform buffers are bound whole: the device must allow the biggest one
    const VkDeviceSize maxubo = ctx.Props.limits.maxUniformBufferRange;
    if (maxubo < sizeof(sScanlineConfig) || maxubo < sizeof(sSpriteConfig))
    {
        Log(LogLevel::Error, "GPU2D_Vulkan: maxUniformBufferRange %llu is too small (need %u)\n",
            (unsigned long long)maxubo, (u32)sizeof(sScanlineConfig));
        return false;
    }

    // set up descriptor layouts
    // set 0 = uniform blocks, set 1 = textures, bindings in GL texture unit order

    const VkShaderStageFlags vsfs = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

    // layer prerender: ubBGConfig; VRAMTex
    if (!CreateSetLayouts(ctx, 1, 1, vsfs, LayerPreSetLayout)) return false;
    if (!CreateLayout(ctx, LayerPreSetLayout, LayerPreLayout)) return false;

    // sprite prerender: ubSpriteConfig; VRAMTex, PalTex
    if (!CreateSetLayouts(ctx, 1, 2, vsfs, SpritePreSetLayout)) return false;
    if (!CreateLayout(ctx, SpritePreSetLayout, SpritePreLayout)) return false;

    // sprites: ubSpriteConfig, ubSpriteScanlineConfig; SpriteTex, Capture128Tex, Capture256Tex
    if (!CreateSetLayouts(ctx, 2, 3, vsfs, SpriteSetLayout)) return false;
    if (!CreateLayout(ctx, SpriteSetLayout, SpriteLayout)) return false;

    // compositor: ubBGConfig, ubScanlineConfig, ubCompositorConfig;
    // BGLayerTex[0..3], OBJLayerTex, Capture128Tex, Capture256Tex, MosaicTex,
    // PalTex
    if (!CreateSetLayouts(ctx, 3, 9, VK_SHADER_STAGE_FRAGMENT_BIT, CompositorSetLayout)) return false;
    if (!CreateLayout(ctx, CompositorSetLayout, CompositorLayout)) return false;

    // compositor apply: the same plus ResolveTex
    if (!CreateSetLayouts(ctx, 3, 10, VK_SHADER_STAGE_FRAGMENT_BIT, CompositorApplySetLayout)) return false;
    if (!CreateLayout(ctx, CompositorApplySetLayout, CompositorApplyLayout)) return false;

    // compute resolve: the table; BGLayerTex[0..3], OBJLayerTex, MosaicTex,
    // ResolveTex and ResolveColorTex (storage), PalTex
    {
        for (int set = 0; set < 2; set++)
        {
            const u32 count = set ? 9 : 1;
            VkDescriptorSetLayoutBinding bindings[9] {};
            for (u32 i = 0; i < count; i++)
            {
                bindings[i].binding = i;
                bindings[i].descriptorType = !set ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC :
                    ((i < 6) || (i == 8)) ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                bindings[i].descriptorCount = 1;
                bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            }
            VkDescriptorSetLayoutCreateInfo ci {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            ci.bindingCount = count;
            ci.pBindings = bindings;
            if (vkCreateDescriptorSetLayout(ctx.Device, &ci, nullptr, &ResolveCSSetLayout[set]) != VK_SUCCESS)
                return false;
        }
        VkPushConstantRange pc {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(s32)};
        VkPipelineLayoutCreateInfo ci {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ci.setLayoutCount = 2;
        ci.pSetLayouts = ResolveCSSetLayout;
        ci.pushConstantRangeCount = 1;
        ci.pPushConstantRanges = &pc;
        if (vkCreatePipelineLayout(ctx.Device, &ci, nullptr, &ResolveCSLayout) != VK_SUCCESS)
            return false;
    }

    // pipelines: every state combination the GL code reaches, created up front

    {
        PipelineDesc desc;
        desc.VS = Shaders[Shader_LayerPreVS];
        desc.FS = Shaders[Shader_LayerPreFS];
        desc.Layout = LayerPreLayout;
        desc.VertexStride = 2 * sizeof(float);
        desc.Attrs = {{0, VK_FORMAT_R32G32_SFLOAT, 0}}; // position
        desc.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
        desc.Blend = {BlendState()};
        LayerPrePipeline = CreateGraphicsPipeline(ctx, Parent.PipeCache, desc);
        if (LayerPrePipeline == VK_NULL_HANDLE) return false;
    }

    {
        PipelineDesc desc;
        desc.VS = Shaders[Shader_SpritePreVS];
        desc.FS = Shaders[Shader_SpritePreFS];
        desc.Layout = SpritePreLayout;
        // 2x position, 1x sprite index
        desc.VertexStride = 3 * sizeof(u16);
        desc.Attrs = {
            {0, VK_FORMAT_R16G16_SINT, 0},                  // position
            {1, VK_FORMAT_R16_SINT, 2 * sizeof(u16)},       // sprite index
        };
        desc.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
        desc.Blend = {BlendState()};
        SpritePrePipeline = CreateGraphicsPipeline(ctx, Parent.PipeCache, desc);
        if (SpritePrePipeline == VK_NULL_HANDLE) return false;
    }

    {
        const VkColorComponentFlags R = VK_COLOR_COMPONENT_R_BIT, G = VK_COLOR_COMPONENT_G_BIT,
                                    B = VK_COLOR_COMPONENT_B_BIT, A = VK_COLOR_COMPONENT_A_BIT;
        const struct { VkColorComponentFlags Mask0, Mask1; bool Depth; } variants[SpritePipe_Count] = {
            {0, G|A, false},            // glColorMaski(0, none), (1, G A), no depth test, depth mask off
            {0, B, false},              // glColorMaski(0, none), (1, B), no depth test, depth mask off
            {R|G|B|A, R|G|A, true},     // glColorMaski(0, all), (1, R G A), GL_LESS, depth mask on
        };

        for (int v = 0; v < SpritePipe_Count; v++)
        {
            PipelineDesc desc;
            desc.VS = Shaders[Shader_SpriteVS];
            desc.FS = Shaders[Shader_SpriteFS];
            desc.Layout = SpriteLayout;
            // 2x position, 2x texcoord, 1x index
            desc.VertexStride = 5 * sizeof(u16);
            desc.Attrs = {
                {0, VK_FORMAT_R16G16_SINT, 0},                  // position
                {1, VK_FORMAT_R16G16_SINT, 2 * sizeof(u16)},    // texcoord
                {2, VK_FORMAT_R16_SINT, 4 * sizeof(u16)},       // sprite index
            };
            desc.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
            BlendState b0, b1;
            b0.WriteMask = variants[v].Mask0;
            b1.WriteMask = variants[v].Mask1;
            desc.Blend = {b0, b1};
            desc.DepthFormat = VK_FORMAT_D16_UNORM;
            // the static depth state is GL_LESS with the depth mask on when the test is on
            desc.DepthTest = variants[v].Depth;
            SpritePipelines[v] = CreateGraphicsPipeline(ctx, Parent.PipeCache, desc);
            if (SpritePipelines[v] == VK_NULL_HANDLE) return false;
        }
    }

    {
        PipelineDesc desc;
        desc.VS = Shaders[Shader_CompositorVS];
        desc.FS = Shaders[Shader_CompositorFS];
        desc.Layout = CompositorLayout;
        desc.VertexStride = 2 * sizeof(float);
        desc.Attrs = {{0, VK_FORMAT_R32G32_SFLOAT, 0}}; // position
        desc.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
        desc.Blend = {BlendState()};
        CompositorPipeline = CreateGraphicsPipeline(ctx, Parent.PipeCache, desc);
        if (CompositorPipeline == VK_NULL_HANDLE) return false;

        desc.FS = Shaders[Shader_CompositorApplyFS];
        desc.Layout = CompositorApplyLayout;
        CompositorApplyPipeline = CreateGraphicsPipeline(ctx, Parent.PipeCache, desc);
        if (CompositorApplyPipeline == VK_NULL_HANDLE) return false;

        desc.FS = Shaders[Shader_CompositorResolveFS];
        desc.Layout = CompositorLayout;
        desc.ColorFormats = {VK_FORMAT_R32G32_UINT, VK_FORMAT_R8G8B8A8_UNORM};
        desc.Blend = {BlendState(), BlendState()};
        for (int v = 0; v < ResolveVariants; v++)
        {
            if (!ResolveVariantUsed(v))
                continue;
            desc.FSSpec = {(u32)v};
            ResolvePipelines[v] = CreateGraphicsPipeline(ctx, Parent.PipeCache, desc);
            if (ResolvePipelines[v] == VK_NULL_HANDLE) return false;
            ResolveCSPipelines[v] = CreateComputePipeline(ctx, Parent.PipeCache, Shaders[Shader_ResolveCS],
                                                          ResolveCSLayout, {(u32)v});
            if (ResolveCSPipelines[v] == VK_NULL_HANDLE) return false;
        }

        // two hi-res sources: one resolve pipeline with every variant bit
        // (each is also tested per line or BG), one attachment of four words
        desc.FS = Shaders[Shader_CompositorDualResolveFS];
        desc.ColorFormats = {VK_FORMAT_R32G32B32A32_UINT};
        desc.Blend = {BlendState()};
        desc.FSSpec = {(u32)(ResolveVariants - 1)};
        DualResolvePipeline = CreateGraphicsPipeline(ctx, Parent.PipeCache, desc);
        if (DualResolvePipeline == VK_NULL_HANDLE) return false;

        {
            VkPushConstantRange pc {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(sDualLine)};
            VkPipelineLayoutCreateInfo ci {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            ci.setLayoutCount = 2;
            ci.pSetLayouts = CompositorApplySetLayout;
            ci.pushConstantRangeCount = 1;
            ci.pPushConstantRanges = &pc;
            if (vkCreatePipelineLayout(ctx.Device, &ci, nullptr, &DualApplyLayout) != VK_SUCCESS)
                return false;
        }
        desc.FS = Shaders[Shader_CompositorDualApplyFS];
        desc.Layout = DualApplyLayout;
        desc.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
        for (int v = 0; v < DualPairs; v++)
        {
            desc.FSSpec = {(u32)v};
            DualApplyPipeline[v] = CreateGraphicsPipeline(ctx, Parent.PipeCache, desc);
            if (DualApplyPipeline[v] == VK_NULL_HANDLE) return false;
        }
    }

    // generate mosaic lookup texture

    u8* mosaic_tex = new u8[256 * 16];
    for (int m = 0; m < 16; m++)
    {
        int mosx = 0;
        for (int x = 0; x < 256; x++)
        {
            mosaic_tex[(m * 256) + x] = mosx;

            if (mosx == m)
                mosx = 0;
            else
                mosx++;
        }
    }

    {
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8_SINT;
        desc.Width = 256;
        desc.Height = 16;
        desc.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!Parent.Sched.CreateImage(MosaicTexOwn, desc))
        {
            delete[] mosaic_tex;
            return false;
        }
        Parent.Sched.Upload(MosaicTexOwn, 0, 0, 0, 256, 16, mosaic_tex, 1);
        MosaicTex = &MosaicTexOwn;
    }

    delete[] mosaic_tex;
    return true;
}

// the attachment combinations of the 2D passes, see VKRenderer::WarmUpPasses()
void VKRenderer2D::WarmUpPasses()
{
    Parent.WarmUpPass("warm-2d-obj", &OBJLayerTex, 0, &OBJLayerTex, 1, &OBJDepthTex);
    Parent.WarmUpPass("warm-2d-resolve", &ResolveTex, 0, &ResolveColorTex, 0, nullptr);
    Parent.WarmUpPass("warm-2d-resolve", &ResolveTexAlt, 0, &ResolveColorTexAlt, 0, nullptr);
    Parent.WarmUpPass("warm-2d-layer", &ResolveColorTex, 0, nullptr, 0, nullptr);
    Parent.WarmUpPass("warm-2d-dual", &DualTex, 0, nullptr, 0, nullptr);
}

void VKRenderer2D::WarmRecord(std::string& out, char engine)
{
    for (int slot = 0; slot < 22; slot++)
    {
        if (!AllBGLayerTex[slot])
            continue;
        char line[32];
        snprintf(line, sizeof(line), "bg %c %d\n", engine, slot);
        out += line;
    }
    for (int slot = 0; slot < 22; slot++)
    {
        for (int k = 0; k < kBGTexAlts; k++)
        {
            if (!AltBGLayerTex[slot][k])
                continue;
            char line[40];
            snprintf(line, sizeof(line), "bgalt %c %d %d\n", engine, slot, k);
            out += line;
        }
    }
}

bool VKRenderer2D::WarmBGAlt(int slot, int alt)
{
    if (slot < 0 || slot >= 22 || alt < 0 || alt >= kBGTexAlts || !BGSlotSize[slot][0] || AltBGLayerTex[slot][alt])
        return false;
    if (!CreateBGAlt(slot, alt))
        return false;
    AltBGWarm[slot][alt] = true;
    return true;
}

bool VKRenderer2D::CreateBGAlt(int slot, int alt)
{
    Image& img = AltBGLayerTex[slot][alt];
    if (img)
        return true;
    ImageDesc desc;
    desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
    desc.Width = BGSlotSize[slot][0];
    desc.Height = BGSlotSize[slot][1];
    desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!Parent.Sched.CreateImage(img, desc))
    {
        Log(LogLevel::Error, "GPU2D_Vulkan: could not create a %ux%u extra layer texture\n", desc.Width, desc.Height);
        return false;
    }
    Parent.ClearImageLayers(img, 0, 0, 0, 0);
    return true;
}

bool VKRenderer2D::WarmBGSlot(int slot)
{
    if (slot < 0 || slot >= 22 || !BGSlotSize[slot][0] || AllBGLayerTex[slot])
        return false;
    return EnsureBGSlot(slot);
}

bool VKRenderer2D::EnsureBGSlot(int slot)
{
    Image& img = AllBGLayerTex[slot];
    if (img)
        return true;
    ImageDesc desc;
    desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
    desc.Width = BGSlotSize[slot][0];
    desc.Height = BGSlotSize[slot][1];
    desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!Parent.Sched.CreateImage(img, desc))
    {
        Log(LogLevel::Error, "GPU2D_Vulkan: could not create the %ux%u layer texture\n", desc.Width, desc.Height);
        return false;
    }
    Parent.ClearImageLayers(img, 0, 0, 0, 0);
    return true;
}

bool VKRenderer2D::InitShaders(VKRenderer2D& other)
{
    memcpy(Shaders, other.Shaders, sizeof(Shaders));

    memcpy(LayerPreSetLayout, other.LayerPreSetLayout, sizeof(LayerPreSetLayout));
    LayerPreLayout = other.LayerPreLayout;
    LayerPrePipeline = other.LayerPrePipeline;

    memcpy(SpritePreSetLayout, other.SpritePreSetLayout, sizeof(SpritePreSetLayout));
    SpritePreLayout = other.SpritePreLayout;
    SpritePrePipeline = other.SpritePrePipeline;

    memcpy(SpriteSetLayout, other.SpriteSetLayout, sizeof(SpriteSetLayout));
    SpriteLayout = other.SpriteLayout;
    memcpy(SpritePipelines, other.SpritePipelines, sizeof(SpritePipelines));

    memcpy(CompositorSetLayout, other.CompositorSetLayout, sizeof(CompositorSetLayout));
    CompositorLayout = other.CompositorLayout;
    CompositorPipeline = other.CompositorPipeline;
    memcpy(ResolvePipelines, other.ResolvePipelines, sizeof(ResolvePipelines));
    memcpy(ResolveCSSetLayout, other.ResolveCSSetLayout, sizeof(ResolveCSSetLayout));
    ResolveCSLayout = other.ResolveCSLayout;
    memcpy(ResolveCSPipelines, other.ResolveCSPipelines, sizeof(ResolveCSPipelines));
    memcpy(CompositorApplySetLayout, other.CompositorApplySetLayout, sizeof(CompositorApplySetLayout));
    CompositorApplyLayout = other.CompositorApplyLayout;
    CompositorApplyPipeline = other.CompositorApplyPipeline;
    DualResolvePipeline = other.DualResolvePipeline;
    DualApplyLayout = other.DualApplyLayout;
    memcpy(DualApplyPipeline, other.DualApplyPipeline, sizeof(DualApplyPipeline));

    MosaicTex = other.MosaicTex;

    return true;
}

bool VKRenderer2D::Init()
{
    Scheduler& sched = Parent.Sched;

    {
        const char* env = getenv("MELONDS_VK_2DKEEP");
        KeepResults = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_JOURNALKEEP");
        KeepJournal = KeepResults && !(env && env[0] == '0');
        env = getenv("MELONDS_VK_OBJKEEP");
        KeepOBJ = KeepResults && !(env && env[0] == '0');
        env = getenv("MELONDS_VK_RESOLVENARROW");
        KeepNarrow = KeepResults && !(env && env[0] == '0');
        env = getenv("MELONDS_VK_RESOLVEALT");
        NoResolveAlt = env && env[0] == '0';
        env = getenv("MELONDS_VK_RESOLVEALTCHUNK");
        ChunkAlt = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_OBJROWS");
        KeepOBJRows = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_RESOLVEROWS");
        KeepRows = KeepNarrow && !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DUAL2D");
        DualSources = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_SPRCAP");
        SpriteSource = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_PLAINCAP");
        if (env)
            PlainCapture = std::clamp(atoi(env), 0, 2);
    }
    {
        const char* env = getenv("MELONDS_VK_RESOLVECS");
        if (env)
            ResolveCSLines = std::clamp(atoi(env), 0, 193);
    }
    ForgetKeptResults();

    // sprite prerender vertex data: 2x position, 1x sprite index
    int sprdatasize = (3 * 6) * 128;
    SpritePreVtxData = new u16[sprdatasize];

    // sprite vertex data: 2x position, 2x texcoord, 1x index
    sprdatasize = (5 * 6) * 256;
    SpriteVtxData = new u16[sprdatasize];

    // (the vertex buffers are stream allocations made at draw time)

    // generate textures to hold raw BG and OBJ VRAM and palettes

    int bgheight = (GPU2D.Num == 0) ? 512 : 128;
    int objheight = (GPU2D.Num == 0) ? 256 : 128;

    // DS BGR555 in A1R5G5B5: the DS red bits land in the Vulkan blue channel, swap them back in the view
    const VkComponentMapping bgr555 = {VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_G,
                                       VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_A};

    {
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8_UINT;
        desc.Width = 1024;
        desc.Height = bgheight;
        desc.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(VRAMTex_BG, desc)) return false;

        BGVRAMCopy.reset(new u8[1024 * bgheight]);
        BGVRAMCopyValid = false;

        desc.Height = objheight;
        if (!sched.CreateImage(VRAMTex_OBJ, desc)) return false;

        OBJVRAMCopy.reset(new u8[1024 * objheight]);
        OBJVRAMCopyValid = false;

        // the BG palettes as the 18 bit colour words the compositor and the
        // resolve take (BGPalWord())
        desc.Format = VK_FORMAT_R32_UINT;
        desc.Width = 256;
        desc.Height = 1+(4*16);
        if (!sched.CreateImage(PalTex_BG, desc)) return false;

        desc.Format = VK_FORMAT_A1R5G5B5_UNORM_PACK16;
        desc.Swizzle = bgr555;
        desc.Height = 1+16;
        if (!sched.CreateImage(PalTex_OBJ, desc)) return false;

        // defined contents (GL drivers hand out zeroed storage)
        std::vector<u8> zero(1024 * 512, 0);
        sched.Upload(VRAMTex_BG, 0, 0, 0, 1024, bgheight, zero.data(), 1);
        sched.Upload(VRAMTex_OBJ, 0, 0, 0, 1024, objheight, zero.data(), 1);
        sched.Upload(PalTex_BG, 0, 0, 0, 256, 1+(4*16), zero.data(), 4);
        sched.Upload(PalTex_OBJ, 0, 0, 0, 256, 1+16, zero.data(), 2);
        memset(OBJPalCopy, 0, sizeof(OBJPalCopy));
        OBJPalCopyValid = true;
        memset(BGPalCopy, 0, sizeof(BGPalCopy));
        BGPalCopyValid = true;
        PendingBGUpload = NonStupidBitField<1024>();
        PendingOBJUpload = NonStupidBitField<512>();
    }

    {
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Width = 1;
        desc.Height = 1;
        desc.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(NullTex, desc)) return false;
        const u8 black[4] = {0, 0, 0, 255};
        sched.Upload(NullTex, 0, 0, 0, 1, 1, black, 4);
    }

    // generate texture to hold pre-rendered BG layers

    const u16 bgsizes[8][3] = {
        {128, 128, 2},
        {256, 256, 4},
        {256, 512, 4},
        {512, 256, 4},
        {512, 512, 4},
        {512, 1024, 1},
        {1024, 512, 1},
        {1024, 1024, 2}
    };

    int l = 0;
    for (int j = 0; j < 8; j++)
    {
        const u16* sz = bgsizes[j];

        for (int k = 0; k < sz[2]; k++)
        {
            BGSlotSize[l][0] = sz[0];
            BGSlotSize[l][1] = sz[1];
            BGTexCache[l][0].Tex = &AllBGLayerTex[l];

            l++;
        }
    }

    // generate texture to hold pre-rendered sprites

    {
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Width = 1024;
        desc.Height = 512;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(SpriteTex, desc)) return false;
        Parent.ClearImageLayers(SpriteTex, 0, 0, 0, 0);
    }

    // the sprite layers and the compositor resolve image are at DS
    // resolution; the compositor output is created by SetScaleFactor()

    {
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Width = 256;
        desc.Height = 192;
        desc.Layers = 2;
        desc.Array = true;
        desc.LayerViews = true;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(OBJLayerTex, desc)) return false;
        Parent.ClearImageLayers(OBJLayerTex, 0, 0, 0, 0);

        desc = {};
        desc.Format = VK_FORMAT_D16_UNORM;
        desc.Width = 256;
        desc.Height = 192;
        desc.Usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if (!sched.CreateImage(OBJDepthTex, desc)) return false;

        // every texel the apply pass reads was written by the resolve pass
        // of the same RenderScreen() call
        desc = {};
        desc.Format = VK_FORMAT_R32G32_UINT;
        desc.Width = 256;
        desc.Height = 192;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (ResolveCSLines > 0)
        {
            // written by the compute resolve, sampled by the apply, fused
            // and capture passes: kept in GENERAL
            desc.Usage |= VK_IMAGE_USAGE_STORAGE_BIT;
            desc.General = true;
        }
        if (!sched.CreateImage(ResolveTex, desc)) return false;
        if (!sched.CreateImage(ResolveTexAlt, desc)) return false;
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        if (!sched.CreateImage(ResolveColorTex, desc)) return false;
        if (!sched.CreateImage(ResolveColorTexAlt, desc)) return false;

        desc = {};
        desc.Format = VK_FORMAT_R32G32B32A32_UINT;
        desc.Width = 256;
        desc.Height = 192;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(DualTex, desc)) return false;
    }

    Parent.OutputTex2D[GPU2D.Num] = &OutputTex;

    // the UBOs are stream allocations made at draw time
    static_assert((sizeof(sLayerConfig) & 15) == 0);
    static_assert((sizeof(sSpriteConfig) & 15) == 0);
    static_assert((sizeof(sScanlineConfig) & 15) == 0);
    static_assert((sizeof(sSpriteScanlineConfig) & 15) == 0);
    static_assert((sizeof(sCompositorConfig) & 15) == 0);

    return true;
}

void VKRenderer2D::DeleteShaders()
{
    VkDevice dev = Parent.Ctx.Device;

    for (int i = 0; i < SpritePipe_Count; i++)
    {
        if (SpritePipelines[i]) vkDestroyPipeline(dev, SpritePipelines[i], nullptr);
        SpritePipelines[i] = VK_NULL_HANDLE;
    }
    VkPipeline pipes[5] = {LayerPrePipeline, SpritePrePipeline, CompositorPipeline,
                           CompositorApplyPipeline, DualResolvePipeline};
    for (VkPipeline p : pipes)
        if (p) vkDestroyPipeline(dev, p, nullptr);
    LayerPrePipeline = SpritePrePipeline = CompositorPipeline = VK_NULL_HANDLE;
    CompositorApplyPipeline = DualResolvePipeline = VK_NULL_HANDLE;
    for (VkPipeline& p : DualApplyPipeline)
    {
        if (p) vkDestroyPipeline(dev, p, nullptr);
        p = VK_NULL_HANDLE;
    }
    if (DualApplyLayout) vkDestroyPipelineLayout(dev, DualApplyLayout, nullptr);
    DualApplyLayout = VK_NULL_HANDLE;
    for (VkPipeline& p : ResolvePipelines)
    {
        if (p) vkDestroyPipeline(dev, p, nullptr);
        p = VK_NULL_HANDLE;
    }
    for (VkPipeline& p : ResolveCSPipelines)
    {
        if (p) vkDestroyPipeline(dev, p, nullptr);
        p = VK_NULL_HANDLE;
    }
    if (ResolveCSLayout) vkDestroyPipelineLayout(dev, ResolveCSLayout, nullptr);
    ResolveCSLayout = VK_NULL_HANDLE;
    for (VkDescriptorSetLayout& l : ResolveCSSetLayout)
    {
        if (l) vkDestroyDescriptorSetLayout(dev, l, nullptr);
        l = VK_NULL_HANDLE;
    }

    VkPipelineLayout layouts[5] = {LayerPreLayout, SpritePreLayout, SpriteLayout, CompositorLayout,
                                   CompositorApplyLayout};
    for (VkPipelineLayout pl : layouts)
        if (pl) vkDestroyPipelineLayout(dev, pl, nullptr);
    LayerPreLayout = SpritePreLayout = SpriteLayout = CompositorLayout = VK_NULL_HANDLE;
    CompositorApplyLayout = VK_NULL_HANDLE;

    for (int s = 0; s < 2; s++)
    {
        VkDescriptorSetLayout sl[5] = {LayerPreSetLayout[s], SpritePreSetLayout[s], SpriteSetLayout[s], CompositorSetLayout[s],
                                       CompositorApplySetLayout[s]};
        for (VkDescriptorSetLayout l : sl)
            if (l) vkDestroyDescriptorSetLayout(dev, l, nullptr);
        LayerPreSetLayout[s] = SpritePreSetLayout[s] = SpriteSetLayout[s] = CompositorSetLayout[s] = VK_NULL_HANDLE;
        CompositorApplySetLayout[s] = VK_NULL_HANDLE;
    }

    for (int i = 0; i < Shader_Count; i++)
    {
        if (Shaders[i]) vkDestroyShaderModule(dev, Shaders[i], nullptr);
        Shaders[i] = VK_NULL_HANDLE;
    }

    Parent.Sched.DestroyImage(MosaicTexOwn);
    MosaicTex = nullptr;
}

void VKRenderer2D::DestroyImages()
{
    Scheduler& sched = Parent.Sched;

    sched.DestroyImage(VRAMTex_BG);
    sched.DestroyImage(VRAMTex_OBJ);
    for (int i = 0; i < 2; i++)
    {
        sched.DestroyImage(JournalTex[i]);
        sched.DestroyImage(LineTex[i]);
        JournalBytes[i].reset();
    }
    JournalMask = JournalKeep = 0;
    memset(JournalLine, 0, sizeof(JournalLine));
    sched.DestroyImage(PalTex_BG);
    sched.DestroyImage(PalTex_OBJ);
    sched.DestroyImage(NullTex);

    for (int i = 0; i < 22; i++)
        sched.DestroyImage(AllBGLayerTex[i]);
    for (int i = 0; i < 22; i++)
    {
        for (int k = 0; k < kBGTexAlts; k++)
        {
            if (AltBGLayerTex[i][k])
                sched.DestroyImage(AltBGLayerTex[i][k]);
            AltBGWarm[i][k] = false;
        }
        for (int k = 1; k <= kBGTexAlts; k++)
            BGTexCache[i][k] = BGTexEntry {};
        BGTexCache[i][0].Valid = false;
    }
    ValidEntries[0] = ValidEntries[1] = 0;
    PendingUnbound = NonStupidBitField<1024>();
    AltBGLayerBytes = 0;
    memset(BGLayerEntry, 0, sizeof(BGLayerEntry));

    sched.DestroyImage(SpriteTex);

    sched.DestroyImage(OBJLayerTex);
    sched.DestroyImage(OBJDepthTex);

    sched.DestroyImage(OutputTex);
    sched.DestroyImage(ResolveTex);
    sched.DestroyImage(ResolveColorTex);
    sched.DestroyImage(ResolveTexAlt);
    sched.DestroyImage(ResolveColorTexAlt);
    sched.DestroyImage(DualTex);
}

VKRenderer2D::~VKRenderer2D()
{
    // VKRenderer tears the 2D renderers down while its scheduler still lives
    DestroyImages();
    if (Parent.OutputTex2D[GPU2D.Num] == &OutputTex)
        Parent.OutputTex2D[GPU2D.Num] = nullptr;

    delete[] SpritePreVtxData;
    delete[] SpriteVtxData;
}

void VKRenderer2D::Reset()
{
    memset(BGLayerTex, 0, sizeof(BGLayerTex));

    memset(&LayerConfig, 0, sizeof(LayerConfig));
    memset(&SpriteConfig, 0, sizeof(SpriteConfig));
    memset(&ScanlineConfig, 0, sizeof(ScanlineConfig));
    memset(&SpriteScanlineConfig, 0, sizeof(SpriteScanlineConfig));
    memset(&CompositorConfig, 0, sizeof(CompositorConfig));

    int bgheight = (GPU2D.Num == 0) ? 512 : 128;
    int objheight = (GPU2D.Num == 0) ? 256 : 128;
    LayerConfig.uVRAMMask = bgheight - 1;
    SpriteConfig.uVRAMMask = objheight - 1;

    LastLine = 0;

    UnitEnabled = false;

    DispCnt = 0;
    LayerEnable = 0;
    OBJEnable = 0;
    ForcedBlank = 0;
    memset(BGCnt, 0, sizeof(BGCnt));
    BlendCnt = 0;
    EVA = 0; EVB = 0; EVY = 0;

    memset(BGVRAMRange, 0xFF, sizeof(BGVRAMRange));
    BGVRAMCopyValid = false;
    OBJVRAMCopyValid = false;
    OBJPalCopyValid = false;
    OBJExtPalKnown = false;
    SpriteBuildInputsValid = false;
    BGPalCopyValid = false;
    // PendingBGUpload and PendingOBJUpload stay: those GPU copy rows still
    // differ from the flat VRAM, and the next upload from it fixes them
    for (auto& slot : BGTexCache)
    {
        for (BGTexEntry& e : slot)
        {
            Image* tex = e.Tex;
            e = BGTexEntry {};
            e.Tex = tex;
        }
    }
    ValidEntries[0] = ValidEntries[1] = 0;
    PendingUnbound = NonStupidBitField<1024>();
    LayerConfigInputs = sLayerConfigInputs {};
    for (int i = 0; i < 4; i++)
    {
        BGLayerSlot[i] = -1;
        BGLayerEntry[i] = nullptr;
        LayerBands[i] = LayerBandIndex {};
    }

    LayerConfigDirty = true;
    // the register copies above restart at zero, so a BG whose control
    // register really is zero (Golden Sun's dialogue text, BG1 with BGCNT 0)
    // would never count as changed and its layer would never be prerendered
    // after a reset or a savestate load: every layer is prerendered once
    // (a disabled one when it is enabled, as for any deferred prerender)
    DeferredPre = 0xF;

    JournalMask = JournalKeep = 0;
    memset(JournalLine, 0, sizeof(JournalLine));

    LastSpriteLine = 0;
    memset(OAM, 0, sizeof(OAM));
    NumSprites = 0;
    SpriteUseMosaic = false;

    SpriteDispCnt = 0;
    SpriteConfigDirty = true;
    SpriteDirty = true;
    SpriteDirtyOther = true;
    SpriteVRAMChanged = NonStupidBitField<512>();

    memset(TempPalBuffer, 0, sizeof(TempPalBuffer));

    LayerConfigUBO.Tick = 0;
    SpriteConfigUBO.Tick = 0;
    ScanlineConfigUBO.Tick = 0;
    SpriteScanlineConfigUBO.Tick = 0;
    CompositorConfigUBO.Tick = 0;

    ForgetKeptResults();
}

// the current pair holds one whole frame of one key other than keyidx
bool VKRenderer2D::ResolveWholeOtherKey(s32 keyidx) const
{
    const s32 cur = ResolveLineKey[0];
    if (cur < 0 || cur == keyidx || ResolveTex.Serial != ResolveSerial[0] || ResolveColorTex.Serial != ResolveSerial[1])
        return false;
    for (int l = 1; l < 192; l++)
        if (ResolveLineKey[l] != cur)
            return false;
    return true;
}

void VKRenderer2D::SwapResolveSlots(bool hit, s32 keyidx)
{
    // does the current pair hold one whole frame of one key?
    const s32 cur = ResolveLineKey[0];
    bool whole = cur >= 0 && ResolveTex.Serial == ResolveSerial[0] && ResolveColorTex.Serial == ResolveSerial[1];
    for (int l = 1; l < 192 && whole; l++)
        whole = ResolveLineKey[l] == cur;
    if (!hit && !whole)
        return;

    // a pass still open on the current pair (it is identified by the
    // Image's address, which stays) ends before the images trade places
    Parent.Sched.EndPass();
    std::swap(ResolveTex, ResolveTexAlt);
    std::swap(ResolveColorTex, ResolveColorTexAlt);

    sResolveKey oldkey;
    if (whole)
        memcpy(&oldkey, &ResolveKeys[cur], sizeof(oldkey));
    const u64 oldserial[2] = {ResolveSerial[0], ResolveSerial[1]};
    if (hit)
    {
        for (int l = 0; l < 192; l++)
        {
            std::swap(ResolveLineRow[l], ResolveAltRow[l]);
            std::swap(ResolveLineStamp[l], ResolveAltStamp[l]);
            std::swap(ResolveLineVer[l], ResolveAltVer[l]);
            std::swap(ResolveLineRel[l], ResolveAltRel[l]);
            for (int c = 0; c < 3; c++)
                std::swap(ResolveLineCoef[l][c], ResolveAltCoef[l][c]);
            ResolveLineKey[l] = keyidx;
        }
        ResolveSerial[0] = ResolveAltSerial[0];
        ResolveSerial[1] = ResolveAltSerial[1];
    }
    else
    {
        // drawn next into what was the alternative
        memcpy(ResolveAltRow, ResolveLineRow, sizeof(ResolveAltRow));
        memcpy(ResolveAltStamp, ResolveLineStamp, sizeof(ResolveAltStamp));
        memcpy(ResolveAltVer, ResolveLineVer, sizeof(ResolveAltVer));
        memcpy(ResolveAltCoef, ResolveLineCoef, sizeof(ResolveAltCoef));
        memcpy(ResolveAltRel, ResolveLineRel, sizeof(ResolveAltRel));
        NewResolveVersions(0, 192);
        for (s32& k : ResolveLineKey)
            k = -1;
        ResolveSerial[0] = ResolveSerial[1] = 0;
    }

    ResolveAltValid = whole;
    if (whole)
    {
        memcpy(&ResolveAltKey, &oldkey, sizeof(oldkey));
        ResolveAltSerial[0] = oldserial[0];
        ResolveAltSerial[1] = oldserial[1];
    }
}

// (two lanes of a 64 bit mix, for the sprite row signatures)
static inline void SigFold(u64* h, u64 v)
{
    u64 a = h[0] ^ (v + 0x9E3779B97F4A7C15ull);
    a ^= a >> 30; a *= 0xBF58476D1CE4E5B9ull; a ^= a >> 27; a *= 0x94D049BB133111EBull; a ^= a >> 31;
    u64 b = h[1] ^ (v * 0xD6E8FEB86659FD93ull + 0x632BE59BD9B4E019ull);
    b ^= b >> 32; b *= 0xFF51AFD7ED558CCDull; b ^= b >> 33; b *= 0xC4CEB9FE1A85EC53ull; b ^= b >> 29;
    h[0] = a;
    h[1] = b;
}

void VKRenderer2D::ForgetOBJRows()
{
    memset(OBJRowSigValid, 0, sizeof(OBJRowSigValid));
    memset(SpriteSlotSig, 0, sizeof(SpriteSlotSig));
    memset(SpriteSlotAddr, 0, sizeof(SpriteSlotAddr));
    memset(SpriteSlotSeen, 0, sizeof(SpriteSlotSeen));
    const u64 v = Parent.Sched.NextSerial();
    for (u64& r : SpriteSlotVer)
        r = v;
    for (u64& r : OBJTexRowVer)
        r = v;
    OBJPalVer = v;
}

// After the VRAM and palette uploads of a prerender: each sprite's slot gets
// a new version when what the prerender reads for it changed: how it
// addresses VRAM and the palette, the bytes of VRAM it reads (2DSpritePreFS:
// rows of tiles TileStride apart, or rows of pixels for a bitmap sprite, at
// byte addresses wrapped by uVRAMMask in rows of 1024) and the palette
// entries it reads
void VKRenderer2D::NoteSpriteSlots()
{
    u8* vram;
    u32 vrammask;
    GPU2D.GetOBJVRAM(vram, vrammask);
    const u32 texrows = std::min<u32>(VRAMTex_OBJ.Height, 256);
    const u32 mask = (u32)SpriteConfig.uVRAMMask;
    for (int i = 0; i < NumSprites; i++)
    {
        const auto& sp = SpriteConfig.uOAM[i];
        if (sp.Type >= 3)
            continue;
        const s32 w = std::max(sp.Size[0], 0), h = std::max(sp.Size[1], 0);
        // the runs of bytes it reads: per row of tiles (8 pixels) or of pixels
        const u32 nruns = (sp.Type == 2) ? (u32)h : (u32)(h >> 3);
        const u32 runlen = (sp.Type == 2) ? (u32)w * 2 : (u32)(w >> 3) * (sp.Type == 0 ? 32u : 64u);
        const u32 runstep = sp.TileStride;
        // (the rows of the copy they lie in were uploaded since the bytes were hashed?)
        u64 newest = 0;
        for (u32 r = 0; r < nruns; r++)
        {
            const u64 a0 = (u64)sp.TileOffset + (u64)r * runstep, a1 = a0 + (runlen ? runlen - 1 : 0);
            for (u64 a = a0 >> 10; a <= (a1 >> 10); a++)
            {
                const u32 row = (u32)a & mask;
                if (row < texrows)
                    newest = std::max(newest, OBJTexRowVer[row]);
            }
        }
        u64 addr[2] = {0x243F6A8885A308D3ull, 0x13198A2E03707344ull};
        SigFold(addr, ((u64)sp.Type << 32) | sp.TileOffset);
        SigFold(addr, ((u64)sp.TileStride << 32) | sp.PalOffset);
        SigFold(addr, ((u64)(u32)w << 32) | (u32)h);
        SigFold(addr, mask);
        if (addr[0] != SpriteSlotAddr[i][0] || addr[1] != SpriteSlotAddr[i][1] || newest > SpriteSlotSeen[i])
        {
            u64 b[2] = {0x3707344A40938222ull, 0x299F31D0082EFA98ull};
            for (u32 r = 0; r < nruns; r++)
            {
                const u64 a0 = (u64)sp.TileOffset + (u64)r * runstep;
                for (u32 k = 0; k < runlen; k += 8)
                {
                    u64 v = 0;
                    for (u32 j = 0; j < 8 && k + j < runlen; j++)
                    {
                        const u64 a = a0 + k + j;
                        const u32 off = ((((u32)(a >> 10)) & mask) << 10) | (u32)(a & 0x3FF);
                        v |= (u64)vram[off & vrammask] << (8 * j);
                    }
                    SigFold(b, v);
                }
            }
            SpriteSlotBytes[i][0] = b[0];
            SpriteSlotBytes[i][1] = b[1];
            SpriteSlotAddr[i][0] = addr[0];
            SpriteSlotAddr[i][1] = addr[1];
            SpriteSlotSeen[i] = newest;
        }
        u64 sig[2] = {SpriteSlotBytes[i][0], SpriteSlotBytes[i][1]};
        SigFold(sig, addr[0]);
        SigFold(sig, addr[1]);
        // the palette entries: 16 of the standard palette from PalOffset, or
        // the 256 of row PalOffset (0: standard, 1-16: extended); none for a
        // bitmap sprite
        if (sp.Type != 2)
        {
            const u16* pal = (sp.Type == 0) ? &OBJPalCopy[std::min<u32>(sp.PalOffset, 240)] : &OBJPalCopy[256 * std::min<u32>(sp.PalOffset, 16)];
            const u32 n = (sp.Type == 0) ? 16 : 256;
            for (u32 k = 0; k < n; k += 4)
                SigFold(sig, (u64)pal[k] | ((u64)pal[k + 1] << 16) | ((u64)pal[k + 2] << 32) | ((u64)pal[k + 3] << 48));
        }
        SigFold(sig, (u64)(uintptr_t)SpriteTex.Img);
        if (sig[0] != SpriteSlotSig[i][0] || sig[1] != SpriteSlotSig[i][1])
        {
            SpriteSlotSig[i][0] = sig[0];
            SpriteSlotSig[i][1] = sig[1];
            SpriteSlotVer[i] = Parent.Sched.NextSerial();
        }
    }
}

// the signature of rows [ystart, yend) as the sprite pass draws them now,
// into OBJRowSigScratch: each sprite's part (its index among what it folds)
// is added to the rows it is on, then the row's own settings are folded in
void VKRenderer2D::OBJRowSignatures(int ystart, int yend)
{
    u64 (*rows)[2] = OBJRowSigScratch;
    for (int l = ystart; l < yend; l++)
        rows[l][0] = rows[l][1] = 0;
    for (int i = 0; i < NumSprites; i++)
    {
        const auto& sp = SpriteConfig.uOAM[i];
        // the rows it is on (the two placements SpritesDrawAny() looks at)
        const s32 bh = sp.BoundSize[1];
        const s32 y0 = sp.Position[1], y1 = sp.Position[1] & 0xFF;
        const int a0 = std::max(ystart, y0), a1 = std::min(yend, y0 + bh);
        const int b0 = std::max(ystart, y1), b1 = std::min(yend, y1 + bh);
        if (a0 >= a1 && b0 >= b1)
            continue;
        u64 h[2] = {0xA4093822299F31D0ull, 0x082EFA98EC4E6C89ull};
        const u32* w = reinterpret_cast<const u32*>(&sp);
        for (size_t k = 0; k + 1 < sizeof(sp) / 4; k += 2)
            SigFold(h, ((u64)w[k] << 32) | w[k + 1]);
        if ((sizeof(sp) / 4) & 1)
            SigFold(h, w[sizeof(sp) / 4 - 1]);
        if (sp.Rotscale < 32)
        {
            const s32* rs = SpriteConfig.uRotscale[sp.Rotscale];
            SigFold(h, ((u64)(u32)rs[0] << 32) | (u32)rs[1]);
            SigFold(h, ((u64)(u32)rs[2] << 32) | (u32)rs[3]);
        }
        if (sp.Type >= 3)
        {
            SigFold(h, Parent.CaptureOutput128Tex.Serial);
            SigFold(h, Parent.CaptureOutput256Tex.Serial);
        }
        else
            SigFold(h, SpriteSlotVer[i]);
        SigFold(h, (u64)i);
        for (int l = a0; l < a1; l++)
        {
            rows[l][0] ^= h[0];
            rows[l][1] ^= h[1];
        }
        for (int l = b0; l < b1; l++)
        {
            if (l >= a0 && l < a1)
                continue;
            rows[l][0] ^= h[0];
            rows[l][1] ^= h[1];
        }
    }
    const u64 window = (GPU2D.DispCnt & (1<<15)) ? 1 : 0;
    const u64 img = (u64)(uintptr_t)SpriteTex.Img;
    for (int l = ystart; l < yend; l++)
    {
        SigFold(rows[l], window | ((u64)SpriteUseMosaic << 1) | ((u64)(u32)SpriteScanlineConfig.uMosaicLine[l] << 2));
        SigFold(rows[l], img);
    }
}

void VKRenderer2D::ForgetKeptResults()
{
    ForgetOBJRows();
    ResolveKeys.clear();
    for (s32& k : ResolveLineKey)
        k = -1;
    ResolveSerial[0] = ResolveSerial[1] = 0;
    ResolveAltValid = false;
    memset(OBJLineClear, 0, sizeof(OBJLineClear));
    OBJSerial[0] = OBJSerial[1] = 0;
    memset(OBJLineHeld, 0, sizeof(OBJLineHeld));
    memset(OBJRowSprites, 0xFF, sizeof(OBJRowSprites));
    memset(JournalLineKept, 0, sizeof(JournalLineKept));
    memset(JournalRowValid, 0, sizeof(JournalRowValid));
    NewResolveVersions(0, 192);
    const u64 v = Parent.Sched.NextSerial();
    for (u64& a : ResolveAltVer)
        a = v;
}

void VKRenderer2D::NewResolveVersions(int ystart, int yend)
{
    const u64 v = Parent.Sched.NextSerial();
    for (int l = ystart; l < yend; l++)
        ResolveLineVer[l] = v;
}

void VKRenderer2D::PostSavestate()
{
    Reset();
}


void VKRenderer2D::SetScaleFactor(int scale)
{
    if (scale == ScaleFactor)
        return;

    ScaleFactor = scale;
    ScreenW = 256 * scale;
    ScreenH = 192 * scale;

    // (the scale factor is a push constant, set at every compositor draw)

    // the images are recreated in place so the pointers handed out stay valid;
    // VKRenderer::SetScaleFactor() already waited for the GPU and dropped the
    // cached descriptor sets
    Scheduler& sched = Parent.Sched;
    sched.DestroyImage(OutputTex);

    {
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Width = ScreenW;
        desc.Height = ScreenH;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (sched.CreateImage(OutputTex, desc))
            Parent.ClearImageLayers(OutputTex, 0, 0, 0, 0);
        else
            Log(LogLevel::Error, "GPU2D_Vulkan: could not create the output texture\n");
    }
}

// Copies a CPU side uniform struct into the stream ring unless this
// submission already holds a copy made since GL last uploaded it.
VkDeviceSize VKRenderer2D::StreamUBO(StreamedUBO& ubo, const void* data, size_t size)
{
    Scheduler& sched = Parent.Sched;
    if (ubo.Tick != sched.CurrentTick())
    {
        StreamAlloc a = sched.Stream(size, Parent.Ctx.Props.limits.minUniformBufferOffsetAlignment);
        memcpy(a.Ptr, data, size);
        ubo.Offset = a.Offset;
        ubo.Tick = sched.CurrentTick();
    }
    return ubo.Offset;
}

VkDeviceSize VKRenderer2D::StreamScanlineRows(int first, int count)
{
    Scheduler& sched = Parent.Sched;
    if (ScanlineConfigUBO.Tick != sched.CurrentTick())
    {
        StreamAlloc a = sched.Stream(sizeof(ScanlineConfig), Parent.Ctx.Props.limits.minUniformBufferOffsetAlignment);
        const size_t row = sizeof(ScanlineConfig.uScanline[0]);
        memcpy((u8*)a.Ptr + first * row, &ScanlineConfig.uScanline[first], count * row);
        ScanlineConfigUBO.Offset = a.Offset;
        ScanlineConfigUBO.Tick = sched.CurrentTick();
    }
    return ScanlineConfigUBO.Offset;
}

VkDeviceSize VKRenderer2D::StreamVertices(const void* data, size_t size)
{
    StreamAlloc a = Parent.Sched.Stream(size, 16);
    memcpy(a.Ptr, data, size);
    return a.Offset;
}


bool VKRenderer2D::IsScreenOn()
{
    if (!GPU.ScreensEnabled) return false;
    if (!GPU2D.Enabled) return false;
    if (GPU2D.ForcedBlank) return false;

    u16 masterbright = GPU2D.Num ? GPU.MasterBrightnessB : GPU.MasterBrightnessA;
    u16 brightmode = masterbright >> 14;
    u16 brightness = masterbright & 0x1F;
    if ((brightmode == 1 || brightmode == 2) && brightness >= 16)
        return false;

    u16 layers = GPU2D.LayerEnable | 0x20;
    u16 bldeffect = (GPU2D.BlendCnt >> 6) & 0x3;
    u16 bldlayers = GPU2D.BlendCnt & layers & 0x3F;
    if ((bldeffect == 2 || bldeffect == 3) && bldlayers == layers && GPU2D.EVY >= 16 &&
        !(GPU2D.DispCnt & 0xE000))
        return false;

    u32 dispmode = (GPU2D.DispCnt >> 16) & 0x3;
    if (dispmode != 1)
    {
        if (GPU2D.Num) return false;
        if (!GPU.CaptureEnable) return false;
    }

    return true;
}

// True when UpdateAndRender() would find this line like the one before it in
// everything it compares or consumes: the registers it keeps copies of, the
// BG VRAM and both extended palette sets (no mapping write, no dirty block:
// see VRAMTrackingSet::Unchanged()), the standard palette, and no work left
// over from earlier lines (a prerender due on a BG that is on, a journal, a
// dirty sprite set or layer config, a section its parent wants composited).
// Such a line draws nothing, uploads nothing and marks nothing; all it has
// is its own scanline config: that is taken and nothing else is looked at.
// (MELONDS_VK_IDLELINE=0 switches it off, see UpdateAndRender().)
bool VKRenderer2D::LineChangesNothing()
{
    if ((GPU2D.DispCnt != DispCnt) || (GPU2D.LayerEnable != LayerEnable) ||
        (GPU2D.Enabled != UnitEnabled) || (GPU2D.ForcedBlank != ForcedBlank) ||
        (GPU2D.BGCnt[0] != BGCnt[0]) || (GPU2D.BGCnt[1] != BGCnt[1]) ||
        (GPU2D.BGCnt[2] != BGCnt[2]) || (GPU2D.BGCnt[3] != BGCnt[3]) ||
        (GPU2D.BlendCnt != BlendCnt) || (GPU2D.EVA != EVA) || (GPU2D.EVB != EVB) || (GPU2D.EVY != EVY))
        return false;

    if (JournalMask || LayerConfigDirty || SpriteDirty)
        return false;
    // a prerender that waits for its BG to be turned on goes on waiting
    if ((DeferredPre & ~0xF) || (DeferredPre & GPU2D.LayerEnable))
        return false;
    if (Parent.NeedPartialRender && !(GPU2D.Num == 0 && Parent.ChunkSkipA))
        return false;
    if (GPU.PaletteDirty & (1 << (GPU2D.Num * 2)))
        return false;

    // (a screen that is off looks at no VRAM)
    if (!IsScreenOn())
        return true;
    // the first look after a reset fills the BG copy
    if (BGVRAMCopy && !BGVRAMCopyValid)
        return false;
    if (GPU2D.Num == 0)
        return GPU.VRAMDirty_ABG.Unchanged(GPU) && GPU.VRAMDirty_ABGExtPal.Unchanged(GPU) &&
               GPU.VRAMDirty_AOBJExtPal.Unchanged(GPU);
    return GPU.VRAMDirty_BBG.Unchanged(GPU) && GPU.VRAMDirty_BBGExtPal.Unchanged(GPU) &&
           GPU.VRAMDirty_BOBJExtPal.Unchanged(GPU);
}

void VKRenderer2D::UpdateAndRender(int line)
{
    // most lines of most frames (MELONDS_VK_IDLELINE=0: every line takes the
    // whole way below, for comparisons)
    static const bool idleLines = !(getenv("MELONDS_VK_IDLELINE") && getenv("MELONDS_VK_IDLELINE")[0] == '0');
    if (idleLines && (line > 0) && LineChangesNothing())
    {
        JournalLine[line] = 0;
        OBJEnable = GPU2D.OBJEnable;
        UpdateScanlineConfig(line);
        return;
    }

    u32 palmask = 1 << (GPU2D.Num * 2);

    // check if any 'critical' registers were modified

    u32 dispcnt_diff;
    u8 layer_diff;
    u16 bgcnt_diff[4];

    dispcnt_diff = GPU2D.DispCnt ^ DispCnt;
    layer_diff = GPU2D.LayerEnable ^ LayerEnable;
    for (int layer = 0; layer < 4; layer++)
        bgcnt_diff[layer] = GPU2D.BGCnt[layer] ^ BGCnt[layer];

    u8 layer_pre_dirty = 0;
    bool comp_dirty = false;
    bool screenon = IsScreenOn();

    if (dispcnt_diff & 0x8)
        layer_pre_dirty |= 0x1;
    if (dispcnt_diff & 0x7)
        layer_pre_dirty |= 0xC;
    if (dispcnt_diff & 0x7F000000)
        layer_pre_dirty |= 0xF;

    if (dispcnt_diff & 0x0000E008)
        comp_dirty = true;
    else if (layer_diff & 0x1F)
        comp_dirty = true;
    else if (UnitEnabled != GPU2D.Enabled)
        comp_dirty = true;
    else if (ForcedBlank != GPU2D.ForcedBlank)
        comp_dirty = true;

    for (int layer = 0; layer < 4; layer++)
    {
        u16 mask = 0xDFBC;
        if (layer < 2) mask |= (1 << 13);
        if (bgcnt_diff[layer] & mask)
            layer_pre_dirty |= (1 << layer);
        if (bgcnt_diff[layer] & (~mask))
            comp_dirty = true;
    }

    if ((GPU2D.BlendCnt != BlendCnt) ||
        (GPU2D.EVA != EVA) ||
        (GPU2D.EVB != EVB) ||
        (GPU2D.EVY != EVY))
        comp_dirty = true;

    // check if VRAM was modified, and flatten it as needed

    static_assert(VRAMDirtyGranularity == 512);
    NonStupidBitField<1024> bgDirty;
    NonStupidBitField<64> bgExtPalDirty;
    NonStupidBitField<16> objExtPalDirty;

    if (screenon)
    {
        if (GPU2D.Num == 0)
        {
            bgDirty = GPU.VRAMDirty_ABG.DeriveState(GPU.VRAMMap_ABG, GPU);
            GPU.MakeVRAMFlat_ABGCoherent(bgDirty);
            DropUnchangedBGBlocks(bgDirty.Data, 1024);

            // (a set with nothing in it derives to no dirty block and copies nothing)
            if (!(idleLines && GPU.VRAMDirty_ABGExtPal.Unchanged(GPU)))
            {
                bgExtPalDirty = GPU.VRAMDirty_ABGExtPal.DeriveState(GPU.VRAMMap_ABGExtPal, GPU);
                GPU.MakeVRAMFlat_ABGExtPalCoherent(bgExtPalDirty);
            }
            if (!(idleLines && GPU.VRAMDirty_AOBJExtPal.Unchanged(GPU)))
            {
                objExtPalDirty = GPU.VRAMDirty_AOBJExtPal.DeriveState(&GPU.VRAMMap_AOBJExtPal, GPU);
                GPU.MakeVRAMFlat_AOBJExtPalCoherent(objExtPalDirty);
            }
        }
        else
        {
            auto _bgDirty = GPU.VRAMDirty_BBG.DeriveState(GPU.VRAMMap_BBG, GPU);
            GPU.MakeVRAMFlat_BBGCoherent(_bgDirty);
            DropUnchangedBGBlocks(_bgDirty.Data, 256);
            for (int i = 0; i < 1024; i += 256)
                memcpy(&bgDirty.Data[i>>6], _bgDirty.Data, 256>>3);

            if (!(idleLines && GPU.VRAMDirty_BBGExtPal.Unchanged(GPU)))
            {
                bgExtPalDirty = GPU.VRAMDirty_BBGExtPal.DeriveState(GPU.VRAMMap_BBGExtPal, GPU);
                GPU.MakeVRAMFlat_BBGExtPalCoherent(bgExtPalDirty);
            }
            if (!(idleLines && GPU.VRAMDirty_BOBJExtPal.Unchanged(GPU)))
            {
                objExtPalDirty = GPU.VRAMDirty_BOBJExtPal.DeriveState(&GPU.VRAMMap_BOBJExtPal, GPU);
                GPU.MakeVRAMFlat_BOBJExtPalCoherent(objExtPalDirty);
            }
        }
    }

    DropUnchangedBGPalettes(bgExtPalDirty);

    // The layer textures hold palette indices: a palette change renders no
    // layer. The compositor reads PalTex_BG, so the lines before this one
    // that read a changed palette are composited before it is uploaded
    // (below, after RenderScreen()).
    const bool stdPalChanged = (GPU.PaletteDirty & palmask) != 0;
    const bool palChanged = stdPalChanged || bgExtPalDirty.CheckRange(0, 64);
    if (palChanged && (line > LastLine))
    {
        for (int layer = 0; layer < 4; layer++)
        {
            if (!(LayerEnable & (1 << layer)))
                continue;
            if ((layer == 0) && (DispCnt & (1<<3)))
                continue;
            const auto& cfg = LayerConfig.uBGConfig[layer];
            if ((stdPalChanged && UsesStdPalette(cfg)) ||
                (UsesExtPalette(cfg) && bgExtPalDirty.CheckRange(cfg.PalOffset - 1, 16)))
            {
                comp_dirty = true;
                break;
            }
        }
    }

    // the VRAM blocks each cached layer texture misses from now on; a BG's
    // own texture that missed none before this line is in step with the VRAM
    // again at the end of the line (rendered, or none of its pixels read a
    // change)
    // the words of bgDirty holding a dirty block (a line changes a few)
    u32 words = 0;
    for (u32 i = 0; i < NonStupidBitField<1024>::DataLength; i++)
        words |= (u32)(bgDirty.Data[i] != 0) << i;
    const bool anyvram = words != 0;
    u8 entry_clean = 0;
    if (anyvram)
    {
        for (int layer = 0; layer < 4; layer++)
        {
            const BGTexEntry* e = BGLayerEntry[layer];
            if (!e || !e->Valid)
                continue;
            if (!e->Changed)
                entry_clean |= (1 << layer);
        }
        // every set missing these blocks from now on, each word holding a
        // dirty block read once
        u64* dsts[4 + 1 + 4 + 1];
        u32 nd = 0;
        for (int layer = 0; layer < 4; layer++)
        {
            BGTexEntry* e = BGLayerEntry[layer];
            if (!e || !e->Valid)
                continue;
            dsts[nd++] = e->VRAMChanged.Data;
            e->Changed = true;
        }
        dsts[nd++] = PendingUnbound.Data;
        for (LayerBandIndex& ix : LayerBands)
            dsts[nd++] = ix.Stale.Data;
        dsts[nd++] = PendingBGUpload.Data;
        u32 m = words;
        while (m)
        {
            const u32 i = (u32)__builtin_ctz(m);
            m &= m - 1;
            const u64 v = bgDirty.Data[i];
            for (u32 d = 0; d < nd; d++)
                dsts[d][i] |= v;
        }
    }

    // A layer is re-rendered whole when its texture holds another config,
    // and otherwise where it reads a VRAM block that changed since (the
    // partial check in PrerenderLayer())

    // for each layer, check if the VRAM involved is dirty

    for (int layer = 0; layer < 4; layer++)
    {
        const u32* rangeinfo = BGVRAMRange[layer];

        // to consider: only check the tileset range that is actually used
        // (would require parsing the tilemap)
        // no dirty block: no range is dirty
        for (int r = 0; anyvram && r < 4; r+=2)
        {
            if (rangeinfo[r] == 0xFFFFFFFF)
                continue;

            bool dirty = false;
            u32 rstart = (rangeinfo[r] >> 9) & 0x3FF;
            u32 rcount = (rangeinfo[r+1] >> 9);
            if ((rstart + rcount) > 1024)
            {
                dirty = bgDirty.CheckRange(rstart, 1024-rstart) ||
                        bgDirty.CheckRange(0, rcount-(1024-rstart));
            }
            else
                dirty = bgDirty.CheckRange(rstart, rcount);

            if (dirty)
                layer_pre_dirty |= (1 << layer);
        }
    }

    // A BG that is off from this line on is read by no line until it is on
    // again (the compositor skips a BG with no priority), and a section the
    // BG was on in keeps reading its texture as it is: the prerender waits
    // until a line turns it on. A BG whose prerender waited comes back here
    // at every line, with all the changes its texture misses.
    layer_pre_dirty |= DeferredPre;
    DeferredPre = layer_pre_dirty & ~GPU2D.LayerEnable & 0xF;
    layer_pre_dirty &= ~DeferredPre;

    // With a layer config that stays the same (registers written with no
    // effect on it, or VRAM writes alone), a dirty layer changes the pixels
    // DirtyLayerBands() finds. None: the layer is not dirty at all. Some, but
    // none that a line still to be composited ([LastLine, line)) reads: that
    // section can be composited after the prerender, together with the lines
    // that follow, instead of being cut here. Anything else (a full
    // re-render, a layer texture that may not match its config) cuts the
    // section as before.
    bool bg_cut = (layer_pre_dirty != 0);
    u8 deferBands = 0;
    bool lineConfigReady = false;
    bool journalCut = false;

    // the line journal: a frame starts with the BGs that kept changing in the
    // last one; a BG that stops qualifying (rotation, another config, a BG
    // mode change on this line) reads its layer texture from this line on,
    // in a section of its own
    if (line == 0)
    {
        JournalMask = JournalKeep;
        JournalChanges[0] = JournalChanges[1] = 0;
    }
    JournalLine[line] = 0;
    if (JournalMask)
    {
        if (DispCnt == GPU2D.DispCnt)
        {
            UpdateScanlineConfig(line);
            lineConfigReady = true;
        }
        u8 stop = 0;
        for (int bg = 2; bg < 4; bg++)
            if ((JournalMask & (1 << bg)) && !(lineConfigReady && JournalEligible(bg, line)))
                stop |= (1 << bg);
        if (stop)
        {
            JournalMask &= ~stop;
            if (line > 0)
                comp_dirty = true;
        }
        JournalLine[line] = JournalMask;
        for (int bg = 2; bg < 4; bg++)
            if ((JournalMask & layer_pre_dirty) & (1 << bg))
                JournalChanges[bg - 2]++;
        // the journaled lines read LineTex, never the layer texture: its
        // prerender waits until the journal stops
        DeferredPre |= layer_pre_dirty & JournalMask;
        layer_pre_dirty &= ~JournalMask;
    }
    static const bool nopartial = getenv("MELONDS_VK_BGFULL") != nullptr;
    if (layer_pre_dirty && !LayerConfigDirty && !nopartial && !LayerConfigWouldChange())
    {
        bg_cut = false;
        for (int layer = 0; layer < 4; layer++)
        {
            if (!(layer_pre_dirty & (1 << layer)))
                continue;

            const auto& cfg = LayerConfig.uBGConfig[layer];
            Image* target = BGLayerTex[layer];
            const BGTexEntry* e = BGLayerEntry[layer];
            // the conditions PrerenderLayer() renders only the changed pixels
            // under, and those pixels (everything the texture misses)
            if ((cfg.Type >= 6) || !target || !*target || !e || (e->Tex != target) || !e->Valid ||
                (e->VRAMMask != LayerConfig.uVRAMMask) || !SameTexConfig(e->Cfg, cfg) ||
                !DirtyLayerBands(layer, e->VRAMChanged, LineBands, true))
            {
                bg_cut = true;
                continue;
            }
            if (LineBands.empty())
            {
                layer_pre_dirty &= ~(1 << layer);
                continue;
            }
            if ((line > LastLine) && PendingLinesRead(target, LineBands, LastLine, line, LayerEnable))
            {
                bg_cut = true;
                // those lines go out now; a bitmap read one row
                // per line goes on from the journal, and its texture waits
                if ((layer >= 2) && !(JournalMask & (1 << layer)))
                {
                    if (!lineConfigReady && (DispCnt == GPU2D.DispCnt))
                    {
                        UpdateScanlineConfig(line);
                        lineConfigReady = true;
                    }
                    if (lineConfigReady && JournalEligible(layer, line) && JournalStart(layer))
                    {
                        JournalMask |= (1 << layer);
                        JournalLine[line] |= (1 << layer);
                        JournalChanges[layer - 2]++;
                        deferBands |= (1 << layer);
                        journalCut = true;
                    }
                }
                continue;
            }
        }
    }
    layer_pre_dirty &= ~deferBands;
    DeferredPre |= deferBands;
    // the lines before a journal starts go out on their own
    if (journalCut)
        comp_dirty = true;

    if (layer_pre_dirty && bg_cut)
        comp_dirty = true;

    if (Parent.NeedPartialRender && !(GPU2D.Num == 0 && Parent.ChunkSkipA))
        comp_dirty = true;

    // if needed, render sprites

    if (SpriteDirty && !SpriteDirtyOther && SpritePrerenderUnchanged())
    {
        SpriteDirty = false;
        SpriteVRAMChanged = NonStupidBitField<512>();
    }

    if ((comp_dirty || SpriteDirty) && (line > 0))
    {
        DoRenderSprites(line);
        // those rows stay as they are: the next sprite pass starts here
        // (rendering them again for every later section drew the same pixels)
        LastSpriteLine = line;
    }

    // if needed, composite the previous screen section

    if (comp_dirty && (line > 0))
    {
        RenderScreen(LastLine, line);
        LastLine = line;
    }

    // the palettes the lines from here on are composited with
    if (palChanged)
        UploadBGPalettes(stdPalChanged, bgExtPalDirty.Data[0]);

    // update registers

    UnitEnabled = GPU2D.Enabled;
    DispCnt = GPU2D.DispCnt;
    LayerEnable = GPU2D.LayerEnable;
    OBJEnable = GPU2D.OBJEnable;
    ForcedBlank = GPU2D.ForcedBlank;
    for (int layer = 0; layer < 4; layer++)
        BGCnt[layer] = GPU2D.BGCnt[layer];
    BlendCnt = GPU2D.BlendCnt;
    EVA = GPU2D.EVA;
    EVB = GPU2D.EVB;
    EVY = GPU2D.EVY;

    u8 sel_changed = 0;
    if (layer_pre_dirty || LayerConfigDirty)
    {
        UpdateLayerConfig();
        sel_changed = SelectLayerTextures(layer_pre_dirty);
    }

    // (the journal took this line's config above; taken again it comes out the
    // same unless a window is on: the window pass keeps a note of its own in
    // Win0Active/Win1Active between calls)
    if (!(idleLines && lineConfigReady && !(GPU2D.DispCnt & 0x6000)))
        UpdateScanlineConfig(line);
    for (int bg = 2; bg < 4; bg++)
        if (JournalLine[line] & (1 << bg))
            JournalCapture(bg, line);

    // update VRAM and palettes

    // the prerender below reads the GPU copy of BG VRAM: it gets every block
    // changed since the last upload (bgDirty from here on), and the dirty
    // pixels are looked up for all of them (pixels that read a block changed
    // on an earlier line without a prerender, and that do not read a block
    // changed now, render to what the texture holds)
    if (layer_pre_dirty)
    {
        bgDirty = PendingBGUpload;
        FlushBGUpload();
    }

    GPU.PaletteDirty &= ~palmask;

    if (layer_pre_dirty)
    {
        // pre-render BG layers with the new settings

        // (program, state, UBO and textures are bound per draw in PrerenderLayer())

        for (int layer = 0; layer < 4; layer++)
        {
            if (!(layer_pre_dirty & (1 << layer)))
                continue;

            PrerenderLayer(layer, bgDirty);
        }
    }

    // a texture whose prerender waits misses the changes
    entry_clean &= ~DeferredPre;
    for (int layer = 0; entry_clean && (layer < 4); layer++)
    {
        BGTexEntry* e = BGLayerEntry[layer];
        if (e && (entry_clean & (1 << layer)) && !(sel_changed & (1 << layer)))
        {
            e->VRAMChanged = NonStupidBitField<1024>();
            e->Changed = false;
        }
    }

    if (SpriteDirty)
    {
        // OAM and VRAM have already been updated prior
        // palette needs to be updated here though

        // TODO make this only do it over the required subsection?
        NumSprites = 0;
        SpriteUseMosaic = false;
        UpdateOAM(0, 192);
        ReadSpriteBuildInputs(SpriteBuildInputs);
        SpriteBuildInputsValid = true;

        memcpy(&TempPalBuffer[0], &GPU.Palette[GPU2D.Num ? 0x600 : 0x200], 256*2);
        {
            u16* pal = GPU2D.GetOBJExtPal();
            memcpy(&TempPalBuffer[256], pal, 256*16*2);
        }

        if (!OBJPalCopyValid || memcmp(OBJPalCopy, TempPalBuffer, sizeof(OBJPalCopy)) != 0)
        {
            Parent.Sched.Upload(PalTex_OBJ, 0, 0, 0, 256, 1+16, TempPalBuffer, 2);
            OBJPalVer = Parent.Sched.NextSerial();
            memcpy(OBJPalCopy, TempPalBuffer, sizeof(OBJPalCopy));
            OBJPalCopyValid = true;
        }
        // its extended part now holds the flat extended palette as it is
        OBJExtPalKnown = true;
        OBJExtPalGen = GPU.OBJExtPalFlatGen[GPU2D.Num];

        PrerenderSprites();

        LastSpriteLine = line;
        SpriteDirtyOther = false;
        SpriteVRAMChanged = NonStupidBitField<512>();
    }

    LayerConfigDirty = false;
    SpriteDirty = false;
}


void VKRenderer2D::DropUnchangedBGBlocks(u64* dirty, u32 nblocks)
{
    static_assert(VRAMDirtyGranularity == 512);
    u8* vram;
    u32 vrammask;
    GPU2D.GetBGVRAM(vram, vrammask);
    u8* copy = BGVRAMCopy.get();
    if (!copy) return;

    if (!BGVRAMCopyValid)
    {
        // first look since a reset: keep every dirty bit and start the copy
        // from the flat VRAM, which the GPU copy matches outside the dirty
        // blocks (and inside them once they are uploaded below)
        memcpy(copy, vram, (size_t)nblocks * 512);
        BGVRAMCopyValid = true;
        return;
    }

    for (u32 w = 0; w < (nblocks >> 6); w++)
    {
        u64 bits = dirty[w];
        while (bits)
        {
            u32 bit = (u32)__builtin_ctzll(bits);
            bits &= bits - 1;
            size_t off = (size_t)((w << 6) + bit) * 512;
            if (memcmp(copy + off, vram + off, 512) == 0)
                dirty[w] &= ~(1ULL << bit);
            else
                memcpy(copy + off, vram + off, 512);
        }
    }
}

void VKRenderer2D::DropUnchangedOBJBlocks(u64* dirty, u32 nblocks)
{
    static_assert(VRAMDirtyGranularity == 512);
    u8* vram;
    u32 vrammask;
    GPU2D.GetOBJVRAM(vram, vrammask);
    u8* copy = OBJVRAMCopy.get();
    if (!copy) return;

    if (!OBJVRAMCopyValid)
    {
        // first look since a reset: keep every dirty bit, as for the BG copy
        memcpy(copy, vram, (size_t)nblocks * 512);
        OBJVRAMCopyValid = true;
        return;
    }

    for (u32 w = 0; w < (nblocks >> 6); w++)
    {
        u64 bits = dirty[w];
        while (bits)
        {
            u32 bit = (u32)__builtin_ctzll(bits);
            bits &= bits - 1;
            size_t off = (size_t)((w << 6) + bit) * 512;
            if (memcmp(copy + off, vram + off, 512) == 0)
                dirty[w] &= ~(1ULL << bit);
            else
                memcpy(copy + off, vram + off, 512);
        }
    }
}

bool VKRenderer2D::SpritePrerenderUnchanged()
{
    if (!OBJPalCopyValid) return false;

    // the palettes the prerender would upload; the extended one is only
    // compared when the flat copy was written since it was last found equal
    if (memcmp(OBJPalCopy, &GPU.Palette[GPU2D.Num ? 0x600 : 0x200], 256*2) != 0)
        return false;
    const u32 extGen = GPU.OBJExtPalFlatGen[GPU2D.Num];
    if (!OBJExtPalKnown || OBJExtPalGen != extGen)
    {
        if (memcmp(&OBJPalCopy[256], GPU2D.GetOBJExtPal(), 256*16*2) != 0)
            return false;
        OBJExtPalKnown = true;
        OBJExtPalGen = extGen;
    }

    // the sprite config it would build: UpdateOAM() also reads DISPCNT, the
    // display capture blocks and the mosaic size. With the OAM copy as the
    // last prerender had it (no SpriteDirtyOther) and these the same as then,
    // it is the config SpriteConfig holds. Otherwise it is built and compared;
    // the config of the last prerender is put back either way, the sprite
    // lines still to be drawn use it.
    sSpriteBuildInputs in;
    ReadSpriteBuildInputs(in);
    if (!SpriteBuildInputsValid || memcmp(&in, &SpriteBuildInputs, sizeof(in)) != 0)
    {
        if (!SpriteConfigScratch)
            SpriteConfigScratch.reset(new sSpriteConfig);
        sSpriteConfig* saved = SpriteConfigScratch.get();
        *saved = SpriteConfig;
        const int savedNum = NumSprites;
        const bool savedMosaic = SpriteUseMosaic;
        const u64 savedTick = SpriteConfigUBO.Tick;
        NumSprites = 0;
        SpriteUseMosaic = false;
        UpdateOAM(0, 192);
        const bool same = NumSprites == savedNum && SpriteUseMosaic == savedMosaic &&
                          memcmp(saved, &SpriteConfig, sizeof(SpriteConfig)) == 0;
        SpriteConfig = *saved;
        NumSprites = savedNum;
        SpriteUseMosaic = savedMosaic;
        SpriteConfigUBO.Tick = savedTick;
        if (!same) return false;
    }

    // the VRAM bytes each prerendered sprite reads (2DSpritePreFS): byte
    // address a is texel (a & 0x3FF, (a >> 10) & uVRAMMask), so a 1 KB row
    // of the texture is the dirty blocks 2 * row and 2 * row + 1
    const s64 rows = (s64)SpriteConfig.uVRAMMask + 1;
    for (int i = 0; i < NumSprites; i++)
    {
        const auto& spr = SpriteConfig.uOAM[i];
        if (spr.Type >= 3) continue;
        const s64 w = spr.Size[0], h = spr.Size[1];
        if (w <= 0 || h <= 0) continue;
        const s64 lo = spr.TileOffset;
        s64 hi;
        if (spr.Type == 0)
            hi = lo + ((w >> 3) - 1) * 32 + ((h >> 3) - 1) * (s64)spr.TileStride + 31;
        else if (spr.Type == 1)
            hi = lo + ((w >> 3) - 1) * 64 + ((h >> 3) - 1) * (s64)spr.TileStride + 63;
        else
            hi = lo + (w - 1) * 2 + (h - 1) * (s64)spr.TileStride + 1;
        if (hi < lo) return false;
        const s64 r0 = lo >> 10, r1 = hi >> 10;
        if (r1 - r0 + 1 >= rows)
        {
            for (u32 k = 0; k < (u32)((rows * 2 + 63) >> 6); k++)
                if (SpriteVRAMChanged.Data[k]) return false;
            continue;
        }
        for (s64 r = r0; r <= r1; r++)
        {
            const u32 row = (u32)(r & (rows - 1));
            if ((SpriteVRAMChanged.Data[row >> 5] >> ((row & 31) * 2)) & 3) return false;
        }
    }
    return true;
}

void VKRenderer2D::UploadVRAMRows(Image& img, u64* blocks, u32 nblocks, const u8* vram)
{
    static_assert(VRAMDirtyGranularity == 512);
    // texel (x, y) of the GPU copy is byte y * 1024 + x: row y holds the
    // blocks 2y and 2y + 1
    const u32 nrows = std::min(nblocks >> 1, img.Height);
    auto rowdirty = [&](u32 r) { return ((blocks[r >> 5] >> ((r & 31) * 2)) & 3) != 0; };

    VkBufferImageCopy regions[64];
    u32 nregions = 0, total = 0;
    u32 runs[64][2];
    for (u32 r = 0; r < nrows; )
    {
        if (!(blocks[r >> 5] >> ((r & 31) * 2)))
        {
            // nothing more in this 64 bit word
            r = (r | 31) + 1;
            continue;
        }
        if (!rowdirty(r))
        {
            r++;
            continue;
        }
        u32 r0 = r;
        while (r < nrows && rowdirty(r))
            r++;
        if (nregions == 64)
        {
            // too many runs: merge into the last one (its rows in between
            // are uploaded with the bytes the copy already holds)
            total += (r - runs[63][1]) * 1024;
            runs[63][1] = r;
            continue;
        }
        runs[nregions][0] = r0;
        runs[nregions][1] = r;
        total += (r - r0) * 1024;
        nregions++;
    }
    for (u32 i = 0; i < ((nblocks + 63) >> 6); i++)
        blocks[i] = 0;
    if (!nregions)
        return;

    Scheduler& sched = Parent.Sched;
    sched.EndPass();
    StreamAlloc a = sched.Stream(total, 4);
    u32 off = 0;
    for (u32 i = 0; i < nregions; i++)
    {
        const u32 r0 = runs[i][0], r1 = runs[i][1];
        memcpy(a.Ptr + off, &vram[r0 * 1024], (size_t)(r1 - r0) * 1024);
        VkBufferImageCopy& c = regions[i];
        c = {};
        c.bufferOffset = a.Offset + off;
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.imageSubresource.layerCount = 1;
        c.imageOffset = {0, (int32_t)r0, 0};
        c.imageExtent = {1024, r1 - r0, 1};
        off += (r1 - r0) * 1024;
    }
    sched.UseTransferDst(img);
    sched.Rec().CopyBufferToImage(sched.StreamBuffer(), img.Img, img.Layout, nregions, regions);
}

void VKRenderer2D::FlushBGUpload()
{
    u8* vram;
    u32 vrammask;
    GPU2D.GetBGVRAM(vram, vrammask);
    // engine B's 256 blocks are mirrored over the 1024 bits
    const u32 nblocks = GPU2D.Num ? 256 : 1024;
    bool any = false;
    for (u32 i = 0; i < (nblocks >> 6); i++)
        any |= PendingBGUpload.Data[i] != 0;
    if (any)
        UploadVRAMRows(VRAMTex_BG, PendingBGUpload.Data, nblocks, vram);
    PendingBGUpload = NonStupidBitField<1024>();
}

void VKRenderer2D::FlushOBJUpload()
{
    u8* vram;
    u32 vrammask;
    GPU2D.GetOBJVRAM(vram, vrammask);
    const u32 nblocks = GPU2D.Num ? 256 : 512;
    bool any = false;
    for (u32 i = 0; i < (nblocks >> 6); i++)
        any |= PendingOBJUpload.Data[i] != 0;
    if (any && KeepOBJRows)
    {
        // (row r of the copy holds the blocks 2r and 2r + 1)
        const u64 v = Parent.Sched.NextSerial();
        for (u32 r = 0; r < (nblocks >> 1) && r < 256; r++)
            if ((PendingOBJUpload.Data[r >> 5] >> ((r & 31) * 2)) & 3)
                OBJTexRowVer[r] = v;
    }
    if (any)
        UploadVRAMRows(VRAMTex_OBJ, PendingOBJUpload.Data, nblocks, vram);
    PendingOBJUpload = NonStupidBitField<512>();
}

void VKRenderer2D::DropUnchangedBGPalettes(NonStupidBitField<64>& extPalDirty)
{
    if (!BGPalCopyValid)
        return;

    const u32 palmask = 1 << (GPU2D.Num * 2);
    if ((GPU.PaletteDirty & palmask) &&
        memcmp(BGPalCopy, &GPU.Palette[GPU2D.Num ? 0x400 : 0], 256*2) == 0)
        GPU.PaletteDirty &= ~palmask;

    // bit (slot * 16 + palette), as PalTex_BG row 1 + bit
    u64 bits = extPalDirty.Data[0];
    while (bits)
    {
        const u32 bit = (u32)__builtin_ctzll(bits);
        bits &= bits - 1;
        if (memcmp(&BGPalCopy[(1 + bit) * 256], GPU2D.GetBGExtPal(bit >> 4, bit & 0xF), 256*2) == 0)
            extPalDirty.Data[0] &= ~(1ULL << bit);
    }
}

void VKRenderer2D::ReadLayerConfigInputs(sLayerConfigInputs& in) const
{
    in.Valid = true;
    in.DispCnt = GPU2D.DispCnt;
    memcpy(in.BGCnt, GPU2D.BGCnt, sizeof(in.BGCnt));
    memset(in.CaptureInfo, 0, sizeof(in.CaptureInfo));
    GPU2D.GetCaptureInfo_BG(in.CaptureInfo);
}

void VKRenderer2D::UploadBGPalettes(bool stdDirty, u64 extDirty)
{
    // the rows marked dirty (after DropUnchangedBGPalettes(), the ones that
    // differ from what PalTex_BG holds; every row while it holds nothing
    // known), uploaded in runs of consecutive rows
    const u32 rows = 1 + (4*16);
    auto dirty = [&](u32 row)
    {
        return !BGPalCopyValid || (row ? ((extDirty >> (row - 1)) & 1) : stdDirty);
    };
    u32 row = 0;
    while (row < rows)
    {
        if (!dirty(row))
        {
            row++;
            continue;
        }
        const u32 first = row;
        for (; (row < rows) && dirty(row); row++)
        {
            const u16* pal = row ? GPU2D.GetBGExtPal((row - 1) >> 4, (row - 1) & 0xF)
                                 : (const u16*)&GPU.Palette[GPU2D.Num ? 0x400 : 0];
            memcpy(&BGPalCopy[row * 256], pal, 256*2);
            for (u32 i = 0; i < 256; i++)
                BGPalWords[(row - first) * 256 + i] = BGPalWord(pal[i]);
        }
        Parent.Sched.Upload(PalTex_BG, 0, 0, first, 256, row - first, BGPalWords, 4);
    }
    BGPalCopyValid = true;
}

bool VKRenderer2D::LayerConfigWouldChange()
{
    // the same registers and capture blocks as the current config was built
    // from build it again
    sLayerConfigInputs in;
    ReadLayerConfigInputs(in);
    if (LayerConfigInputs.Valid && (in.DispCnt == LayerConfigInputs.DispCnt) &&
        (memcmp(in.BGCnt, LayerConfigInputs.BGCnt, sizeof(in.BGCnt)) == 0) &&
        (memcmp(in.CaptureInfo, LayerConfigInputs.CaptureInfo, sizeof(in.CaptureInfo)) == 0))
        return false;

    // as UpdateAndRender() calls it, after taking the new DISPCNT
    const u32 savedDispCnt = DispCnt;
    DispCnt = GPU2D.DispCnt;
    const sLayerConfig saved = LayerConfig;
    u32 savedRange[4][4];
    memcpy(savedRange, BGVRAMRange, sizeof(savedRange));
    int savedSlot[4];
    memcpy(savedSlot, BGLayerSlot, sizeof(savedSlot));
    const u64 savedTick = LayerConfigUBO.Tick;
    const sLayerConfigInputs savedInputs = LayerConfigInputs;

    UpdateLayerConfig();
    const bool changed = memcmp(&saved, &LayerConfig, sizeof(LayerConfig)) != 0 ||
                         memcmp(savedRange, BGVRAMRange, sizeof(savedRange)) != 0 ||
                         memcmp(savedSlot, BGLayerSlot, sizeof(savedSlot)) != 0;

    LayerConfig = saved;
    memcpy(BGVRAMRange, savedRange, sizeof(savedRange));
    memcpy(BGLayerSlot, savedSlot, sizeof(savedSlot));
    LayerConfigUBO.Tick = savedTick;
    LayerConfigInputs = savedInputs;
    DispCnt = savedDispCnt;
    return changed;
}

bool VKRenderer2D::LineReadsBands(int bg, const std::vector<VkRect2D>& bands, s32 tw, s32 th, int line) const
{
    // the texels 2DCompositorFS NativeFetch and 2DResolveFS fetch for x in
    // [0, 256): a text BG reads row BGOffset.y from column BGOffset.x on (the
    // horizontal mosaic only moves x down to the start of its block); a
    // rotscale or bitmap BG reads (BGOffset + x * (PA, PC)) >> 8, a straight
    // segment, with x moved down by up to 15 under the horizontal mosaic,
    // nothing outside the layer when it does not wrap
    const auto& sl = ScanlineConfig.uScanline[line];
    const auto& cfg = LayerConfig.uBGConfig[bg];
    const s32* off = sl.BGOffset[bg];
    s64 x0, x1, y0, y1;
    if ((bg >= 2) && (cfg.Type >= 2))
    {
        const s32* rs = sl.BGRotscale[bg - 2];
        const s64 xa = (s64)off[0] >> 8, xb = ((s64)off[0] + 255 * (s64)rs[0]) >> 8;
        const s64 ya = (s64)off[1] >> 8, yb = ((s64)off[1] + 255 * (s64)rs[2]) >> 8;
        x0 = std::min(xa, xb); x1 = std::max(xa, xb);
        y0 = std::min(ya, yb); y1 = std::max(ya, yb);
        if (sl.BGMosaicEnable[bg])
            x0 -= 15;
        if (cfg.Clamp)
        {
            x0 = std::max<s64>(x0, 0); x1 = std::min<s64>(x1, (s64)cfg.Size[0] - 1);
            y0 = std::max<s64>(y0, 0); y1 = std::min<s64>(y1, (s64)cfg.Size[1] - 1);
            if ((x0 > x1) || (y0 > y1))
                return false;
        }
    }
    else
    {
        x0 = off[0]; x1 = (s64)off[0] + 255;
        y0 = y1 = off[1];
    }

    // the span wrapped into the texture: one or two intervals
    struct Span { s64 a[2], b[2]; int n; };
    auto wrap = [](s64 lo, s64 hi, s32 size, Span& out)
    {
        if (hi - lo + 1 >= size)
        {
            out.a[0] = 0; out.b[0] = size - 1; out.n = 1;
            return;
        }
        const s64 a = lo & (size - 1), b = a + (hi - lo);
        out.a[0] = a;
        if (b < size) { out.b[0] = b; out.n = 1; }
        else { out.b[0] = size - 1; out.a[1] = 0; out.b[1] = b - size; out.n = 2; }
    };
    Span xs, ys;
    wrap(x0, x1, tw, xs);
    wrap(y0, y1, th, ys);
    for (const VkRect2D& r : bands)
    {
        const s64 rx0 = r.offset.x, rx1 = rx0 + (s64)r.extent.width - 1;
        const s64 ry0 = r.offset.y, ry1 = ry0 + (s64)r.extent.height - 1;
        bool yhit = false;
        for (int j = 0; j < ys.n && !yhit; j++)
            yhit = (ys.a[j] <= ry1) && (ys.b[j] >= ry0);
        if (!yhit)
            continue;
        for (int i = 0; i < xs.n; i++)
            if ((xs.a[i] <= rx1) && (xs.b[i] >= rx0))
                return true;
    }
    return false;
}

bool VKRenderer2D::JournalEligible(int bg, int line) const
{
    // a bitmap (direct colour or 256 colours) whose texture is the layer's
    // size, read along one row per line (no rotation: PC 0), where row `line`
    // of LineTex is inside the layer as the compositor's clamp sees it
    const auto& cfg = LayerConfig.uBGConfig[bg];
    if ((bg < 2) || ((cfg.Type != 4) && (cfg.Type != 5)))
        return false;
    const Image* tex = BGLayerTex[bg];
    if (!tex || !*tex || (tex->Width != cfg.Size[0]) || (tex->Height != cfg.Size[1]))
        return false;
    if (cfg.Size[0] > 512 || (cfg.Clamp && cfg.Size[1] < 192))
        return false;
    if (ScanlineConfig.uScanline[line].BGRotscale[bg - 2][2] != 0)
        return false;
    if ((JournalMask & (1 << bg)) && ((JournalW[bg - 2] != cfg.Size[0]) || (JournalH[bg - 2] != cfg.Size[1]) ||
                                      (JournalType[bg - 2] != cfg.Type)))
        return false;
    return true;
}

bool VKRenderer2D::JournalStart(int bg)
{
    const auto& cfg = LayerConfig.uBGConfig[bg];
    const int j = bg - 2;
    Scheduler& sched = Parent.Sched;
    if (!JournalTex[j])
    {
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8_UINT;
        desc.Width = 1024;
        desc.Height = 384;
        desc.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(JournalTex[j], desc))
            return false;
        JournalBytes[j].reset(new u8[1024 * 384]());
    }
    if (!LineTex[j] || (LineTex[j].Width != cfg.Size[0]) || (LineTex[j].Format != BGLayerTex[bg]->Format))
    {
        sched.DestroyImage(LineTex[j]);
        ImageDesc desc;
        desc.Format = BGLayerTex[bg]->Format;
        desc.Width = cfg.Size[0];
        desc.Height = 256;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(LineTex[j], desc))
            return false;
        Parent.ClearImageLayers(LineTex[j], 0, 0, 0, 0);
    }
    JournalW[j] = cfg.Size[0];
    JournalH[j] = cfg.Size[1];
    JournalType[j] = cfg.Type;
    return true;
}

void VKRenderer2D::JournalCapture(int bg, int line)
{
    // the bytes of the bitmap row this line reads, as 2DLayerPreFS reads
    // them from the GPU copy of the VRAM (which matches the flat VRAM here):
    // texture row y of a bitmap is MapOffset + y * width * bytes per pixel
    const auto& cfg = LayerConfig.uBGConfig[bg];
    auto& sl = ScanlineConfig.uScanline[line];
    const s32 refy = sl.BGOffset[bg][1];
    s32 row = refy >> 8;
    // a row outside a layer that does not wrap: nothing is fetched, the
    // line keeps its coordinates
    if (cfg.Clamp && ((row < 0) || (row >= (s32)cfg.Size[1])))
        return;
    row &= (s32)(BGLayerTex[bg]->Height - 1);

    u8* vram;
    u32 vrammask;
    GPU2D.GetBGVRAM(vram, vrammask);
    const u32 rowmask = LayerConfig.uVRAMMask;
    const u32 len = cfg.Size[0] * JournalBpp(cfg.Type);
    u8* dst = JournalBytes[bg - 2].get() + (size_t)line * len;
    u32 addr = cfg.MapOffset + (u32)row * len;
    for (u32 done = 0; done < len;)
    {
        // VRAMRead8(): x = addr & 0x3FF, y = (addr >> 10) & uVRAMMask,
        // contiguous up to the end of the 1K row
        const u32 lin = ((addr & 0x3FF) | (((addr >> 10) & rowmask) << 10)) & vrammask;
        const u32 n = std::min(len - done, 1024 - (addr & 0x3FF));
        memcpy(dst + done, vram + lin, n);
        done += n;
        addr += n;
    }
    sl.BGOffset[bg][1] = (line << 8) | (refy & 0xFF);
}

void VKRenderer2D::RenderJournal(int bg, int ystart, int yend)
{
    const int j = bg - 2;
    Scheduler& sched = Parent.Sched;
    const u32 w = JournalW[j];
    const u32 len = w * JournalBpp(JournalType[j]);

    // the journal rows of these lines (whole 1K texture rows)
    const u32 r0 = (u32)ystart * len / 1024;
    const u32 r1 = ((u32)yend * len + 1023) / 1024;
    const u8* bytes = JournalBytes[j].get() + (size_t)r0 * 1024;
    const size_t nbytes = (size_t)(r1 - r0) * 1024;

    // the layer config 2DLayerPreFS addresses the journal with: row `line`
    // of the output reads bytes (line * width + x) * bytes per pixel
    sLayerConfig cfg = LayerConfig;
    cfg.uVRAMMask = 511;
    auto& bc = cfg.uBGConfig[bg];
    bc.Size[0] = w;
    bc.Size[1] = 256;
    bc.Type = JournalType[j];
    bc.MapOffset = 0;

    // Rows of LineTex drawn from these bytes with this config, in images
    // nothing wrote since, hold what the pass below would draw
    bool upload = true;
    if (KeepJournal)
    {
        if (!JournalDrawn[j])
        {
            JournalDrawn[j].reset(new u8[1024 * 384]());
            memset(JournalRowValid[j], 0, sizeof(JournalRowValid[j]));
            memset(JournalLineKept[j], 0, sizeof(JournalLineKept[j]));
        }
        if (JournalTex[j].Img != JournalKeptImg[j][0] || JournalTex[j].Serial != JournalKeptSerial[j][0])
        {
            memset(JournalRowValid[j], 0, sizeof(JournalRowValid[j]));
            memset(JournalLineKept[j], 0, sizeof(JournalLineKept[j]));
        }
        if (LineTex[j].Img != JournalKeptImg[j][1] || LineTex[j].Serial != JournalKeptSerial[j][1] ||
            memcmp(&cfg, &JournalKeptCfg[j], sizeof(cfg)) != 0)
            memset(JournalLineKept[j], 0, sizeof(JournalLineKept[j]));

        u8* drawn = JournalDrawn[j].get() + (size_t)r0 * 1024;
        bool same = true;
        for (u32 r = r0; r < r1 && same; r++)
            same = JournalRowValid[j][r];
        same = same && memcmp(bytes, drawn, nbytes) == 0;
        if (same)
        {
            bool kept = true;
            for (int l = ystart; l < yend && kept; l++)
                kept = JournalLineKept[j][l];
            if (kept)
            {
                KeepCount.JournalKept++;
                return;
            }
            // the texture holds the bytes: only the rows are drawn
            upload = false;
        }
        else
        {
            // the uploaded rows also hold bytes of the lines around this
            // section: a line whose bytes change there has a stale row
            const int la = (int)((size_t)r0 * 1024 / len);
            const int lb = std::min(191, (int)(((size_t)r1 * 1024 - 1) / len));
            for (int l = la; l <= lb; l++)
            {
                if ((l >= ystart && l < yend) || !JournalLineKept[j][l])
                    continue;
                const size_t b0 = std::max((size_t)l * len, (size_t)r0 * 1024);
                const size_t b1 = std::min((size_t)(l + 1) * len, (size_t)r1 * 1024);
                bool ok = b1 > b0;
                for (size_t r = b0 / 1024; ok && r <= (b1 - 1) / 1024; r++)
                    ok = JournalRowValid[j][r];
                if (!ok || memcmp(JournalBytes[j].get() + b0, JournalDrawn[j].get() + b0, b1 - b0) != 0)
                    JournalLineKept[j][l] = false;
            }
            memcpy(drawn, bytes, nbytes);
            for (u32 r = r0; r < r1; r++)
                JournalRowValid[j][r] = true;
        }
    }
    KeepCount.JournalDrawn++;

    if (upload)
        sched.Upload(JournalTex[j], 0, 0, r0, 1024, r1 - r0, bytes, 1);

    StreamAlloc a = sched.Stream(sizeof(cfg), Parent.Ctx.Props.limits.minUniformBufferOffsetAlignment);
    memcpy(a.Ptr, &cfg, sizeof(cfg));

    sched.UseSampled(JournalTex[j]);

    PassDesc pass;
    pass.Name = "2d-bgline";
    pass.Color[0] = &LineTex[j];
    pass.NumColor = 1;
    pass.Area = {{0, ystart}, {w, (u32)(yend - ystart)}};
    sched.BeginPass(pass);
    if (KeepJournal)
    {
        for (int l = ystart; l < yend; l++)
            JournalLineKept[j][l] = true;
        JournalKeptCfg[j] = cfg;
        JournalKeptImg[j][0] = JournalTex[j].Img;
        JournalKeptSerial[j][0] = JournalTex[j].Serial;
        JournalKeptImg[j][1] = LineTex[j].Img;
        JournalKeptSerial[j][1] = LineTex[j].Serial;
    }

    Recorder& cmd = sched.Rec();
    SetViewportScissor(cmd, w, 256, pass.Area);
    cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, LayerPrePipeline);
    PushS32(cmd, LayerPreLayout, bg);

    VkSampler edge = Parent.GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    DescriptorCache::Binding b0[1] = {UBOBinding(sched.StreamBuffer(), sizeof(sLayerConfig))};
    DescriptorCache::Binding b1[1] = {TexBinding(JournalTex[j], edge)};
    VkDescriptorSet sets[2] = {
        Parent.Desc.Get(LayerPreSetLayout[0], b0, 1),
        Parent.Desc.Get(LayerPreSetLayout[1], b1, 1),
    };
    u32 dynoff = (u32)a.Offset;
    cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, LayerPreLayout, 0, 2, sets, 1, &dynoff);

    VkBuffer vb = Parent.StaticVtxBuf.Buf;
    VkDeviceSize vboff = VKRenderer::RectVtxOffset;
    cmd.BindVertexBuffers(0, 1, &vb, &vboff);
    cmd.Draw(2*3, 1, 0, 0);
}

bool VKRenderer2D::PendingLinesRead(const Image* target, const std::vector<VkRect2D>& bands,
                                    int ystart, int yend, u8 enable)
{
    // RenderScreen() binds BGLayerTex[i] for every BG but a 3D BG0; the
    // compositor reads the ones that are on (a BG that is off has no
    // priority there and is never fetched)
    const s32 tw = (s32)target->Width, th = (s32)target->Height;
    for (int bg = 0; bg < 4; bg++)
    {
        if ((bg == 0) && (DispCnt & (1<<3)))
            continue;
        if (BGLayerTex[bg] != target)
            continue;
        if (!(enable & (1 << bg)))
            continue;
        if ((bg >= 2) && (LayerConfig.uBGConfig[bg].Type >= 6))
            return true;

        for (int l = ystart; l < yend; l++)
            if (!(JournalLine[l] & (1 << bg)) && LineReadsBands(bg, bands, tw, th, l))
                return true;
    }
    return false;
}

void VKRenderer2D::FlushUnboundChanges()
{
    bool any = false;
    for (u32 i = 0; i < NonStupidBitField<1024>::DataLength; i++)
        any |= PendingUnbound.Data[i] != 0;
    if (!any)
        return;
    for (int w = 0; w < 2; w++)
    {
        u64 bits = ValidEntries[w];
        while (bits)
        {
            const u32 bit = (u32)__builtin_ctzll(bits) + (u32)w * 64;
            bits &= bits - 1;
            BGTexEntry& e = BGTexCache[bit >> 2][bit & 3];
            bool bound = false;
            for (int i = 0; i < 4; i++)
                bound |= BGLayerEntry[i] == &e;
            if (bound)
                continue;
            for (u32 i = 0; i < NonStupidBitField<1024>::DataLength; i++)
                e.VRAMChanged.Data[i] |= PendingUnbound.Data[i];
            e.Changed = true;
        }
    }
    PendingUnbound = NonStupidBitField<1024>();
}

u8 VKRenderer2D::SelectLayerTextures(u8 dirty)
{
    u8 changed = 0;
    FlushUnboundChanges();
    for (int layer = 0; layer < 4; layer++)
    {
        const auto& cfg = LayerConfig.uBGConfig[layer];
        const int slot = BGLayerSlot[layer];
        BGTexEntry* cur = BGLayerEntry[layer];

        // a 3D BG keeps its texture pointer (UpdateLayerConfig() leaves it),
        // a capture BG binds the slot texture, neither is prerendered
        if ((slot < 0) || (cfg.Type == 6))
        {
            if (cur) changed |= (1 << layer);
            BGLayerEntry[layer] = nullptr;
            continue;
        }
        // the slot texture: bound for a capture BG, the first choice of the
        // config cache and the size of its other textures
        EnsureBGSlot(slot);
        if (cfg.Type >= 7)
        {
            if (cur) changed |= (1 << layer);
            BGLayerEntry[layer] = nullptr;
            BGLayerTex[layer] = &AllBGLayerTex[slot];
            continue;
        }

        BGTexEntry* entries = BGTexCache[slot];
        auto matches = [&](const BGTexEntry& e)
        {
            return e.Tex && e.Valid && (e.VRAMMask == LayerConfig.uVRAMMask) && SameTexConfig(e.Cfg, cfg);
        };
        auto unchanged = [](const BGTexEntry& e)
        {
            for (u32 i = 0; i < NonStupidBitField<1024>::DataLength; i++)
                if (e.VRAMChanged.Data[i])
                    return false;
            return true;
        };
        auto bound = [&](const BGTexEntry* e)
        {
            for (int i = 0; i < 4; i++)
                if ((i != layer) && (BGLayerEntry[i] == e))
                    return true;
            return false;
        };

        BGTexEntry* pick = nullptr;
        const bool curhere = cur && (cur >= entries) && (cur < entries + 1 + kBGTexAlts);
        // a BG that is not rendered now keeps the texture in use (still
        // holding its config, or nothing yet)
        if (curhere && !(dirty & (1 << layer)) && (!cur->Valid || matches(*cur)))
            pick = cur;
        // the texture in use holding this config with every change already
        // in it (a palette or extended palette switch alone): nothing to
        // render, nothing to look up
        if (!pick && curhere && matches(*cur) && unchanged(*cur))
            pick = cur;
        // else the texture of this config that has the fewest pixels to
        // render: the ones reading VRAM that changed since
        if (!pick)
        {
            const u32 whole = cfg.Size[0] * cfg.Size[1];
            u32 best = whole;
            // the texture in use when VRAM changed it a lot: the others of
            // this config miss those changes too
            BGTexEntry* vramonly = nullptr;
            for (int k = 0; k <= kBGTexAlts; k++)
            {
                BGTexEntry* e = &entries[k];
                if (!matches(*e) || bound(e))
                    continue;
                if (!DirtyLayerBands(layer, e->VRAMChanged, LineBands))
                {
                    if (e == cur)
                        vramonly = e;
                    continue;
                }
                u32 area = 0;
                for (const VkRect2D& b : LineBands)
                    area += b.extent.width * b.extent.height;
                if ((area < best) || ((area == best) && (e == cur)))
                {
                    best = area;
                    pick = e;
                }
            }
            if (!pick)
                pick = vramonly;
        }
        // a texture holding nothing yet while this BG has none
        if (!pick && curhere && !cur->Valid)
            pick = cur;
        // one holding nothing: the slot texture first
        for (int k = 0; !pick && (k <= kBGTexAlts); k++)
            if (entries[k].Tex && !entries[k].Valid && !bound(&entries[k]))
                pick = &entries[k];
        // a new one, while the extra textures stay small
        if (!pick)
        {
            const Image& base = AllBGLayerTex[slot];
            const size_t bytes = (size_t)base.Width * base.Height * 4;
            for (int k = 1; k <= kBGTexAlts; k++)
            {
                if (entries[k].Tex)
                    continue;
                if (AltBGLayerBytes + bytes > (16u << 20))
                    break;
                // the image a warm start created and cleared ahead (still
                // clear: nothing used it), or a new one
                Image& img = AltBGLayerTex[slot][k - 1];
                if (!img && !CreateBGAlt(slot, k - 1))
                    break;
                AltBGWarm[slot][k - 1] = false;
                AltBGLayerBytes += bytes;
                entries[k] = BGTexEntry {};
                SetEntryValid(&entries[k], false);
                entries[k].Tex = &img;
                pick = &entries[k];
                break;
            }
        }
        // else the least recently used one, but not the one this BG leaves
        // (a game switching back finds it)
        if (!pick)
        {
            for (int k = 0; k <= kBGTexAlts; k++)
            {
                BGTexEntry* e = &entries[k];
                if (!e->Tex || (e == cur) || bound(e))
                    continue;
                if (!pick || (e->LastUse < pick->LastUse))
                    pick = e;
            }
        }
        if (!pick)
            pick = (cur && (cur >= entries) && (cur < entries + 1 + kBGTexAlts)) ? cur : &entries[0];

        if (!matches(*pick))
        {
            Image* tex = pick->Tex;
            *pick = BGTexEntry {};
            SetEntryValid(pick, false);
            pick->Tex = tex;
        }
        pick->LastUse = ++BGTexUseCounter;
        if (pick != cur)
            changed |= (1 << layer);
        BGLayerEntry[layer] = pick;
        BGLayerTex[layer] = pick->Tex;
    }
    return changed;
}

void VKRenderer2D::DrawScanline(u32 line)
{
    UpdateAndRender(line);
}

void VKRenderer2D::VBlank()
{
    // the GPU copies match the VRAM between frames
    FlushBGUpload();
    FlushOBJUpload();

    DoRenderSprites(192);
    RenderScreen(LastLine, 192);

    LastSpriteLine = 0;
    LastLine = 0;

    // a BG whose bitmap did not change while it was journaled reads its
    // layer texture again next frame
    JournalKeep = 0;
    for (int bg = 2; bg < 4; bg++)
        if ((JournalMask & (1 << bg)) && JournalChanges[bg - 2])
            JournalKeep |= (1 << bg);
    JournalMask = 0;
}

void VKRenderer2D::VBlankEnd()
{
}


void VKRenderer2D::UpdateScanlineConfig(int line)
{
    auto& cfg = ScanlineConfig.uScanline[line];

    // update BG layer coordinates
    // Y coordinates are adjusted to account for vertical mosaic
    // horizontal mosaic will be done during compositing

    u32 bgmode = DispCnt & 0x7;
    bool xmosaic = (GPU2D.BGMosaicSize[0] > 0);

    if (DispCnt & (1<<3))
    {
        // 3D layer
        int xpos = GPU.GPU3D.GetRenderXPos() & 0x1FF;
        cfg.BGOffset[0][0] = xpos - ((xpos & 0x100) << 1);
        cfg.BGOffset[0][1] = line;
        cfg.BGMosaicEnable[0] = false;
    }
    else
    {
        // text layer
        cfg.BGOffset[0][0] = GPU2D.BGXPos[0];
        if (GPU2D.BGCnt[0] & (1<<6))
        {
            cfg.BGOffset[0][1] = GPU2D.BGYPos[0] + GPU2D.BGMosaicLine;
            cfg.BGMosaicEnable[0] = xmosaic;
        }
        else
        {
            cfg.BGOffset[0][1] = GPU2D.BGYPos[0] + line;
            cfg.BGMosaicEnable[0] = false;
        }
    }

    // always a text layer
    cfg.BGOffset[1][0] = GPU2D.BGXPos[1];
    if (GPU2D.BGCnt[1] & (1<<6))
    {
        cfg.BGOffset[1][1] = GPU2D.BGYPos[1] + GPU2D.BGMosaicLine;
        cfg.BGMosaicEnable[1] = xmosaic;
    }
    else
    {
        cfg.BGOffset[1][1] = GPU2D.BGYPos[1] + line;
        cfg.BGMosaicEnable[1] = false;
    }

    if ((bgmode == 2) || (bgmode >= 4 && bgmode <= 6))
    {
        // rotscale layer
        cfg.BGOffset[2][0] = GPU2D.BGXRefInternal[0];
        cfg.BGOffset[2][1] = GPU2D.BGYRefInternal[0];
        cfg.BGRotscale[0][0] = GPU2D.BGRotA[0];
        cfg.BGRotscale[0][1] = GPU2D.BGRotB[0];
        cfg.BGRotscale[0][2] = GPU2D.BGRotC[0];
        cfg.BGRotscale[0][3] = GPU2D.BGRotD[0];
    }
    else
    {
        // text layer
        cfg.BGOffset[2][0] = GPU2D.BGXPos[2];
        if (GPU2D.BGCnt[2] & (1<<6))
            cfg.BGOffset[2][1] = GPU2D.BGYPos[2] + GPU2D.BGMosaicLine;
        else
            cfg.BGOffset[2][1] = GPU2D.BGYPos[2] + line;
    }

    if (GPU2D.BGCnt[2] & (1<<6))
        cfg.BGMosaicEnable[2] = xmosaic;
    else
        cfg.BGMosaicEnable[2] = false;

    if (bgmode >= 1 && bgmode <= 5)
    {
        // rotscale layer
        cfg.BGOffset[3][0] = GPU2D.BGXRefInternal[1];
        cfg.BGOffset[3][1] = GPU2D.BGYRefInternal[1];
        cfg.BGRotscale[1][0] = GPU2D.BGRotA[1];
        cfg.BGRotscale[1][1] = GPU2D.BGRotB[1];
        cfg.BGRotscale[1][2] = GPU2D.BGRotC[1];
        cfg.BGRotscale[1][3] = GPU2D.BGRotD[1];
    }
    else
    {
        // text layer
        cfg.BGOffset[3][0] = GPU2D.BGXPos[3];
        if (GPU2D.BGCnt[3] & (1<<6))
            cfg.BGOffset[3][1] = GPU2D.BGYPos[3] + GPU2D.BGMosaicLine;
        else
            cfg.BGOffset[3][1] = GPU2D.BGYPos[3] + line;
    }

    if (GPU2D.BGCnt[3] & (1<<6))
        cfg.BGMosaicEnable[3] = xmosaic;
    else
        cfg.BGMosaicEnable[3] = false;

    u16* pal = (u16*)&GPU.Palette[GPU2D.Num ? 0x400 : 0];
    cfg.BackColor = pal[0];

    // mosaic

    cfg.MosaicSize[0] = GPU2D.BGMosaicSize[0];
    cfg.MosaicSize[1] = GPU2D.BGMosaicSize[1];
    cfg.MosaicSize[2] = GPU2D.OBJMosaicSize[0];
    cfg.MosaicSize[3] = GPU2D.OBJMosaicSize[1];

    // windows

    //cfg.WinRegs = GPU2D.WinCnt[2] | (GPU2D.WinCnt[3] << 8) | (GPU2D.WinCnt[1] << 16) | (GPU2D.WinCnt[0] << 24);
    if (GPU2D.DispCnt & 0xE000)
        cfg.WinRegs = GPU2D.WinCnt[2];
    else
        cfg.WinRegs = 0xFF;

    if (GPU2D.DispCnt & (1<<15))
        cfg.WinRegs |= (GPU2D.WinCnt[3] << 8);
    else
        cfg.WinRegs |= 0xFF00;

    if (GPU2D.DispCnt & (1<<14))
        cfg.WinRegs |= (GPU2D.WinCnt[1] << 16);
    else
        cfg.WinRegs |= 0xFF0000;

    if (GPU2D.DispCnt & (1<<13))
        cfg.WinRegs |= (GPU2D.WinCnt[0] << 24);
    else
        cfg.WinRegs |= 0xFF000000;

    cfg.WinMask = 0;

    if ((GPU2D.DispCnt & (1<<13)) && (GPU2D.Win0Active & 0x1))
    {
        int x0 = GPU2D.Win0Coords[0];
        int x1 = GPU2D.Win0Coords[1];

        if (x0 <= x1)
        {
            cfg.WinPos[0] = x0;
            cfg.WinPos[1] = x1;
            if (GPU2D.Win0Active == 0x3)
                cfg.WinMask |= (1<<0);
            cfg.WinMask |= (1<<1);
            GPU2D.Win0Active &= ~0x2;
        }
        else
        {
            cfg.WinPos[0] = x1;
            cfg.WinPos[1] = x0;
            if (GPU2D.Win0Active == 0x3)
                cfg.WinMask |= (1<<0);
            cfg.WinMask |= (1<<2);
            GPU2D.Win0Active |= 0x2;
        }
    }
    else
    {
        cfg.WinPos[0] = 256;
        cfg.WinPos[1] = 256;
    }

    if ((GPU2D.DispCnt & (1<<14)) && (GPU2D.Win1Active & 0x1))
    {
        int x0 = GPU2D.Win1Coords[0];
        int x1 = GPU2D.Win1Coords[1];

        if (x0 <= x1)
        {
            cfg.WinPos[2] = x0;
            cfg.WinPos[3] = x1;
            if (GPU2D.Win1Active == 0x3)
                cfg.WinMask |= (1<<3);
            cfg.WinMask |= (1<<4);
            GPU2D.Win1Active &= ~0x2;
        }
        else
        {
            cfg.WinPos[2] = x1;
            cfg.WinPos[3] = x0;
            if (GPU2D.Win1Active == 0x3)
                cfg.WinMask |= (1<<3);
            cfg.WinMask |= (1<<5);
            GPU2D.Win1Active |= 0x2;
        }
    }
    else
    {
        cfg.WinPos[2] = 256;
        cfg.WinPos[3] = 256;
    }
};

void VKRenderer2D::UpdateLayerConfig()
{
    // determine which parts of VRAM were used for captures
    int capturemask = GPU2D.Num ? 0x7 : 0x1F;
    int captureinfo[32];
    GPU2D.GetCaptureInfo_BG(captureinfo);

    u32 tilebase, mapbase;
    if (!GPU2D.Num)
    {
        tilebase = ((GPU2D.DispCnt >> 24) & 0x7) << 16;
        mapbase = ((GPU2D.DispCnt >> 27) & 0x7) << 16;
    }
    else
    {
        tilebase = 0;
        mapbase = 0;
    }

    int layertype[4] = {1, 1, 0, 0};
    switch (GPU2D.DispCnt & 0x7)
    {
        case 0: layertype[2] = 1; layertype[3] = 1; break;
        case 1: layertype[2] = 1; layertype[3] = 2; break;
        case 2: layertype[2] = 2; layertype[3] = 2; break;
        case 3: layertype[2] = 1; layertype[3] = 3; break;
        case 4: layertype[2] = 2; layertype[3] = 3; break;
        case 5: layertype[2] = 3; layertype[3] = 3; break;
        case 6: layertype[0] = 0; layertype[1] = 0;
                layertype[2] = 4; layertype[3] = 0; break;
        case 7: layertype[2] = 0; layertype[3] = 0; break;
    }

    for (int layer = 0; layer < 4; layer++)
    {
        int type = layertype[layer];
        if (!type)
            continue;

        u16 bgcnt = GPU2D.BGCnt[layer];
        auto& cfg = LayerConfig.uBGConfig[layer];

        cfg.TileOffset = tilebase + (((bgcnt >> 2) & 0xF) << 14);
        cfg.MapOffset = mapbase + (((bgcnt >> 8) & 0x1F) << 11);
        cfg.PalOffset = 0;

        BGVRAMRange[layer][0] = cfg.TileOffset;
        BGVRAMRange[layer][2] = cfg.MapOffset;

        if ((layer == 0) && (GPU2D.DispCnt & (1<<3)))
        {
            // 3D layer

            cfg.Size[0] = 256; cfg.Size[1] = 192;
            cfg.Type = 6;
            cfg.Clamp = 1;

            BGVRAMRange[layer][0] = 0xFFFFFFFF;
            BGVRAMRange[layer][1] = 0xFFFFFFFF;
            BGVRAMRange[layer][2] = 0xFFFFFFFF;
            BGVRAMRange[layer][3] = 0xFFFFFFFF;
        }
        else if (type == 1)
        {
            // text layer

            u32 tilesz, mapsz;
            switch (bgcnt >> 14)
            {
                case 0: cfg.Size[0] = 256; cfg.Size[1] = 256; mapsz = 0x800; break;
                case 1: cfg.Size[0] = 512; cfg.Size[1] = 256; mapsz = 0x1000; break;
                case 2: cfg.Size[0] = 256; cfg.Size[1] = 512; mapsz = 0x1000; break;
                case 3: cfg.Size[0] = 512; cfg.Size[1] = 512; mapsz = 0x2000; break;
            }

            if (bgcnt & (1<<7))
            {
                // 256-color
                cfg.Type = 1;
                if (DispCnt & (1<<30))
                {
                    // extended palette
                    int paloff = layer;
                    if ((layer < 2) && (bgcnt & (1<<13)))
                        paloff += 2;
                    cfg.PalOffset = 1 + (16 * paloff);
                }

                tilesz = 0x10000;
            }
            else
            {
                // 16-color
                cfg.Type = 0;

                tilesz = 0x8000;
            }

            cfg.Clamp = 0;

            int n = BGBaseIndex[0][bgcnt >> 14] + layer;
            BGLayerSlot[layer] = n;

            BGVRAMRange[layer][1] = tilesz;
            BGVRAMRange[layer][3] = mapsz;
        }
        else if (type == 2)
        {
            // affine layer

            u32 mapsz;
            switch (bgcnt >> 14)
            {
                case 0: cfg.Size[0] = 128; cfg.Size[1] = 128; mapsz = 0x100; break;
                case 1: cfg.Size[0] = 256; cfg.Size[1] = 256; mapsz = 0x400; break;
                case 2: cfg.Size[0] = 512; cfg.Size[1] = 512; mapsz = 0x1000; break;
                case 3: cfg.Size[0] = 1024; cfg.Size[1] = 1024; mapsz = 0x4000; break;
            }

            cfg.Type = 2;
            cfg.Clamp = !(bgcnt & (1<<13));

            int n = BGBaseIndex[1][bgcnt >> 14] + layer - 2;
            BGLayerSlot[layer] = n;

            BGVRAMRange[layer][1] = 0x4000;
            BGVRAMRange[layer][3] = mapsz;
        }
        else if (type == 3)
        {
            // extended layer

            if (bgcnt & (1<<7))
            {
                // bitmap modes

                u32 mapsz;
                switch (bgcnt >> 14)
                {
                    case 0: cfg.Size[0] = 128; cfg.Size[1] = 128; mapsz = 0x4000; break;
                    case 1: cfg.Size[0] = 256; cfg.Size[1] = 256; mapsz = 0x10000; break;
                    case 2: cfg.Size[0] = 512; cfg.Size[1] = 256; mapsz = 0x20000; break;
                    case 3: cfg.Size[0] = 512; cfg.Size[1] = 512; mapsz = 0x40000; break;
                }

                u32 tileoffset = 0;
                u32 mapoffset = ((bgcnt >> 8) & 0x1F) << 14;

                if (bgcnt & (1<<2))
                    mapsz <<= 1; // direct color: 2 bytes per pixel

                // the VRAM dirty check has to cover the whole bitmap, a
                // direct color one is twice the size of a 256-color one
                BGVRAMRange[layer][0] = 0xFFFFFFFF;
                BGVRAMRange[layer][1] = 0xFFFFFFFF;
                BGVRAMRange[layer][2] = mapoffset;
                BGVRAMRange[layer][3] = mapsz;

                if (bgcnt & (1<<2))
                {

                    int capblock = -1;
                    if ((cfg.Size[0] == 128) || (cfg.Size[0] == 256))
                    {
                        // if this is a direct color bitmap, and the width is 128 or 256
                        // then it might be a display capture
                        u32 startaddr = mapoffset;
                        u32 endaddr = startaddr + mapsz;

                        startaddr >>= 14;
                        endaddr = (endaddr + 0x3FFF) >> 14;

                        for (u32 b = startaddr; b < endaddr; b++)
                        {
                            int blk = captureinfo[b & capturemask];
                            if (blk == -1) continue;

                            capblock = blk;
                        }
                    }

                    if (capblock != -1)
                    {
                        if (cfg.Size[0] == 128)
                        {
                            cfg.Type = 7;
                            tileoffset = capblock;
                            mapoffset = (mapoffset >> 8) & 0x7F;
                        }
                        else
                        {
                            cfg.Type = 8;
                            tileoffset = capblock >> 2;
                            mapoffset = (mapoffset >> 9) & 0xFF;
                        }
                    }
                    else
                        cfg.Type = 5;
                }
                else
                    cfg.Type = 4;

                cfg.TileOffset = tileoffset;
                cfg.MapOffset = mapoffset;

                int n = BGBaseIndex[2][bgcnt >> 14] + layer - 2;
                BGLayerSlot[layer] = n;
                }
            else
            {
                // rotscale w/ tiles

                u32 mapsz;
                switch (bgcnt >> 14)
                {
                    case 0: cfg.Size[0] = 128; cfg.Size[1] = 128; mapsz = 0x200; break;
                    case 1: cfg.Size[0] = 256; cfg.Size[1] = 256; mapsz = 0x800; break;
                    case 2: cfg.Size[0] = 512; cfg.Size[1] = 512; mapsz = 0x2000; break;
                    case 3: cfg.Size[0] = 1024; cfg.Size[1] = 1024; mapsz = 0x8000; break;
                }

                // this layer type is always 256-color
                cfg.Type = 3;
                if (DispCnt & (1<<30))
                {
                    // extended palette
                    int paloff = layer;
                    if ((layer < 2) && (bgcnt & (1<<13)))
                        paloff += 2;
                    cfg.PalOffset = 1 + (16 * paloff);
                }

                int n = BGBaseIndex[1][bgcnt >> 14] + layer - 2;
                BGLayerSlot[layer] = n;
    
                BGVRAMRange[layer][1] = 0x10000;
                BGVRAMRange[layer][3] = mapsz;
            }

            cfg.Clamp = !(bgcnt & (1<<13));
        }
        else //if (type == 4)
        {
            // large layer

            u32 mapsz;
            switch (bgcnt >> 14)
            {
                case 0: cfg.Size[0] = 512; cfg.Size[1] = 1024; mapsz = 0x80000; break;
                case 1: cfg.Size[0] = 1024; cfg.Size[1] = 512; mapsz = 0x80000; break;
                case 2: cfg.Size[0] = 512; cfg.Size[1] = 256; mapsz = 0x20000; break;
                case 3: cfg.Size[0] = 512; cfg.Size[1] = 512; mapsz = 0x40000; break;
            }

            cfg.Type = 4;
            cfg.TileOffset = 0;
            cfg.MapOffset = 0;
            cfg.Clamp = !(bgcnt & (1<<13));

            int n = BGBaseIndex[3][bgcnt >> 14];
            BGLayerSlot[layer] = n;

            // the large bitmap always starts at the beginning of BG VRAM
            BGVRAMRange[layer][0] = 0xFFFFFFFF;
            BGVRAMRange[layer][1] = 0xFFFFFFFF;
            BGVRAMRange[layer][2] = 0;
            BGVRAMRange[layer][3] = mapsz;
        }
    }

    // the UBO now holds this content
    LayerConfigUBO.Tick = 0;
    ReadLayerConfigInputs(LayerConfigInputs);
}

void VKRenderer2D::ReadSpriteBuildInputs(sSpriteBuildInputs& in) const
{
    // memcmp'd as a whole: the padding is cleared too
    memset(&in, 0, sizeof(in));
    in.DispCnt = GPU2D.DispCnt;
    GPU2D.GetCaptureInfo_OBJ(in.CaptureInfo);
    in.MosaicSize = GPU2D.OBJMosaicSize[0] > 0;
}

void VKRenderer2D::UpdateOAM(int ystart, int yend)
{
    auto& cfg = SpriteConfig;
    u16* oam = OAM;

    // determine which parts of VRAM were used for captures
    int capturemask = GPU2D.Num ? 0x7 : 0xF;
    int captureinfo[16];
    GPU2D.GetCaptureInfo_OBJ(captureinfo);

    for (int i = 0; i < 32; i++)
    {
        s16* rotscale = (s16*)&oam[(i * 16) + 3];
        auto& rotdst = cfg.uRotscale[i];

        rotdst[0] = rotscale[0];
        rotdst[1] = rotscale[4];
        rotdst[2] = rotscale[8];
        rotdst[3] = rotscale[12];
    }

    const u8 spritewidth[16] =
    {
        8, 16, 8, 8,
        16, 32, 8, 8,
        32, 32, 16, 8,
        64, 64, 32, 8
    };
    const u8 spriteheight[16] =
    {
        8, 8, 16, 8,
        16, 8, 32, 8,
        32, 16, 32, 8,
        64, 32, 64, 8
    };

    for (int sprnum = 0; sprnum < 128; sprnum++)
    {
        u16* attrib = &oam[sprnum * 4];

        u32 sprtype = (attrib[0] >> 8) & 0x3;
        if (sprtype == 2) // sprite disabled
            continue;

        // note on sprite position:
        // X > 255 is interpreted as negative (-256..-1)
        // Y > 127 is interpreted as both positive (128..255) and negative (-128..-1)

        s32 xpos = (s32)(attrib[1] << 23) >> 23;
        s32 ypos = (s32)(attrib[0] << 24) >> 24;

        u32 sizeparam = (attrib[0] >> 14) | ((attrib[1] & 0xC000) >> 12);
        s32 width = spritewidth[sizeparam];
        s32 height = spriteheight[sizeparam];
        s32 boundwidth = width;
        s32 boundheight = height;

        if (sprtype == 3)
        {
            // double-size rotscale sprite
            boundwidth <<= 1;
            boundheight <<= 1;
        }

        if (xpos <= -boundwidth)
            continue;

        bool yc0 = ((ypos + boundheight) > ystart) && (ypos < yend);
        bool yc1 = (((ypos&0xFF) + boundheight) > ystart) && ((ypos&0xFF) < yend);
        if (!(yc0 || yc1))
            continue;

        u32 sprmode = (attrib[0] >> 10) & 0x3;
        if (sprmode == 3)
        {
            if ((GPU2D.DispCnt & 0x60) == 0x60)
                continue;
            if ((attrib[2] >> 12) == 0)
                continue;
        }

        if (NumSprites >= 128)
        {
            Log(LogLevel::Error, "GPU2D_Vulkan: SPRITE BUFFER IS FULL!!!!!\n");
            break;
        }

        // add this sprite to the OAM array

        auto& sprcfg = cfg.uOAM[NumSprites];

        sprcfg.Position[0] = (u32)xpos;
        sprcfg.Position[1] = (u32)ypos;
        sprcfg.Size[0] = width;
        sprcfg.Size[1] = height;
        sprcfg.BoundSize[0] = boundwidth;
        sprcfg.BoundSize[1] = boundheight;

        if (sprtype & 1)
        {
            sprcfg.Flip[0] = 0;
            sprcfg.Flip[1] = 0;
            sprcfg.Rotscale = (attrib[1] >> 9) & 0x1F;
        }
        else
        {
            sprcfg.Flip[0] = !!(attrib[1] & (1<<12));
            sprcfg.Flip[1] = !!(attrib[1] & (1<<13));
            sprcfg.Rotscale = (u32)-1;
        }

        sprcfg.OBJMode = sprmode;
        sprcfg.Mosaic = !!(attrib[0] & (1<<12)) && (sprmode != 2);
        sprcfg.BGPrio = (attrib[2] >> 10) & 0x3;

        u32 tilenum = attrib[2] & 0x3FF;

        if (sprmode == 3)
        {
            // bitmap sprite

            sprcfg.Type = 2;

            if (GPU2D.DispCnt & (1<<6))
            {
                // 1D mapping
                sprcfg.TileOffset = tilenum << (7 + ((GPU2D.DispCnt >> 22) & 0x1));
                sprcfg.TileStride = width * 2;
            }
            else
            {
                bool is256 = !!(GPU2D.DispCnt & (1<<5));
                int capblock = -1;

                u32 tileoffset, tilestride;
                if (is256)
                {
                    // 2D mapping, 256 pixels
                    tileoffset = ((tilenum & 0x01F) << 4) + ((tilenum & 0x3E0) << 7);
                    tilestride = 256 * 2;
                }
                else
                {
                    // 2D mapping, 128 pixels
                    tileoffset = ((tilenum & 0x00F) << 4) + ((tilenum & 0x3F0) << 7);
                    tilestride = 128 * 2;
                }

                // if this is a direct color bitmap, and the width is 128 or 256
                // then it might be a display capture
                u32 startaddr = tileoffset;
                u32 endaddr = startaddr + (height * tilestride);

                startaddr >>= 14;
                endaddr = (endaddr + 0x3FFF) >> 14;

                for (u32 b = startaddr; b < endaddr; b++)
                {
                    int blk = captureinfo[b & capturemask];
                    if (blk == -1) continue;

                    capblock = blk;
                }

                if (capblock != -1)
                {
                    if (!is256)
                    {
                        sprcfg.Type = 3;
                        tilestride = capblock;
                        tileoffset &= 0x7FFF;
                    }
                    else
                    {
                        sprcfg.Type = 4;
                        tilestride = capblock >> 2;
                        tileoffset &= 0x1FFFF;
                    }
                }

                sprcfg.TileOffset = tileoffset;
                sprcfg.TileStride = tilestride;
            }

            sprcfg.PalOffset = 1 + (attrib[2] >> 12); // alpha
        }
        else
        {
            if (GPU2D.DispCnt & (1<<4))
            {
                // 1D mapping
                sprcfg.TileOffset = tilenum << (5 + ((GPU2D.DispCnt >> 20) & 0x3));
                sprcfg.TileStride = (width >> 3) * 32;
                if (attrib[0] & (1<<13))
                    sprcfg.TileStride <<= 1;
            }
            else
            {
                // 2D mapping
                sprcfg.TileOffset = tilenum << 5;
                sprcfg.TileStride = 32 * 32;
            }

            if (attrib[0] & (1<<13))
            {
                // 256-color sprite
                sprcfg.Type = 1;
                if (GPU2D.DispCnt & (1<<31))
                    sprcfg.PalOffset = 1 + (attrib[2] >> 12);
                else
                    sprcfg.PalOffset = 0;
            }
            else
            {
                // 16-color sprite
                sprcfg.Type = 0;
                sprcfg.PalOffset = (attrib[2] >> 12) << 4;
            }
        }

        NumSprites++;

        if (sprcfg.Mosaic && (GPU2D.OBJMosaicSize[0] > 0))
            SpriteUseMosaic = true;
    }

    // the UBO now holds this content (GL uploads the first NumSprites
    // entries; the others are never referenced by a draw)
    SpriteConfigUBO.Tick = 0;
}

void VKRenderer2D::UpdateCompositorConfig()
{
    // compositor info buffer
    for (int i = 0; i < 4; i++)
        CompositorConfig.uBGPrio[i] = -1;

    for (int layer = 0; layer < 4; layer++)
    {
        if (!(LayerEnable & (1 << layer)))
            continue;

        int prio = BGCnt[layer] & 0x3;
        CompositorConfig.uBGPrio[layer] = prio;
    }

    CompositorConfig.uEnableOBJ = !!(LayerEnable & (1<<4));

    CompositorConfig.uEnable3D = !!(DispCnt & (1<<3));

    CompositorConfig.uBlendCnt = BlendCnt;
    CompositorConfig.uBlendEffect = (BlendCnt >> 6) & 0x3;
    CompositorConfig.uBlendCoef[0] = EVA;
    CompositorConfig.uBlendCoef[1] = EVB;
    CompositorConfig.uBlendCoef[2] = EVY;

    // the UBO now holds this content
    CompositorConfigUBO.Tick = 0;
}

int VKRenderer2D::BuildResolveTable(int ystart, int yend, int src, Image* const* bgtex, u8 indexed)
{
    // What 2DCompositorFS works out per pixel from values that are the same
    // for the whole draw or line, done here once. See 2DResolveFS.
    sResolveTable& t = ResolveTable;
    int variant = 0;

    u32 flags = 0;
    for (int bg = 0; bg < 4; bg++)
    {
        const auto& cfg = LayerConfig.uBGConfig[bg];
        const s32 prio = (s32)CompositorConfig.uBGPrio[bg];
        const bool valid = (prio >= 0) && (prio <= 3);

        // the stack position as 2DCompositorFS orders the layers: by
        // priority, within one BG3, BG2, BG1, BG0, then OBJ
        const s32 pos = valid ? ((3 - prio) * 8) + (3 - bg) : 0;
        t.BGKey[bg] = (u32)(pos + 2) << 18;
        t.BGWrap[bg] = (bgtex[bg]->Width - 1) | ((bgtex[bg]->Height - 1) << 16);
        t.BGSize[bg] = (cfg.Size[0] & 0xFFFF) | (cfg.Size[1] << 16);
        t.BGPal[bg] = cfg.PalOffset;

        if (!valid || (bg == src))
            continue;
        flags |= 1u << bg;
        if (indexed & (1 << bg))
            flags |= 1u << (16 + bg);
        // the text path wraps the offset's low 16 bits and never clamps:
        // a rotscale/bitmap BG or one that clamps takes the exact path
        const bool rot = ((bg >= 2) && (cfg.Type >= 2)) || cfg.Clamp;
        if (rot)
        {
            flags |= 1u << (8 + bg);
            variant |= 4;
        }
        if (cfg.Clamp)
            flags |= 1u << (12 + bg);
    }
    if (CompositorConfig.uEnableOBJ)
        flags |= 1u << 4;
    t.Flags[0] = flags;
    t.Flags[1] = CompositorConfig.uBlendCnt;
    t.Flags[2] = CompositorConfig.uBlendEffect;
    t.Flags[3] = 0;
    t.Coef[0] = (s32)CompositorConfig.uBlendCoef[0];
    t.Coef[1] = (s32)CompositorConfig.uBlendCoef[1];
    t.Coef[2] = (s32)CompositorConfig.uBlendCoef[2];
    t.Coef[3] = 0;

    // the hi-res source: where an opaque one lands (only when it can be
    // visible at all: valid priority, then its window bit per pixel)
    t.Src[0] = -100;
    t.Src[1] = 0;
    t.Src[2] = 0;
    t.Src[3] = 0;
    if (src == 4)
    {
        // capture sprites: stacked per pixel where the sprite is, layer
        // mask of the sprite layer (2DResolveFS kSprite)
        t.Src[0] = 0;
        t.Src[1] = 0x10;
        t.Flags[0] |= 1u << 5;
        variant |= 2 | 8;
    }
    else if (src >= 0)
    {
        const s32 prio = (s32)CompositorConfig.uBGPrio[src];
        if ((prio >= 0) && (prio <= 3))
        {
            t.Src[0] = ((3 - prio) * 8) + (3 - src);
            t.Src[1] = 1 << src;
            t.Src[2] = ((src == 0) && CompositorConfig.uEnable3D) ? 1 : 0;
            variant |= 2;
        }
    }

    // the program of an opaque source on top of the old top layer, which
    // becomes the second layer, for every case the shader tells apart
    for (int i = 0; i < 4; i++)
    {
        u32 prog[3];
        SourceTopProgram(i, (u32)t.Src[1], t.Src[2] != 0, prog);
        t.SrcTop[i][0] = prog[0];
        t.SrcTop[i][1] = prog[1];
        t.SrcTop[i][2] = prog[2];
        t.SrcTop[i][3] = 0;
    }

    for (int l = ystart; l < yend; l++)
    {
        const auto& sl = ScanlineConfig.uScanline[l];
        s32* row = t.Line[l * 6];

        // the backdrop as the first candidate: 6 bit colour (GL's
        // conversion of the 15 bit colour), stack position -1 + 2
        const u32 bc = sl.BackColor;
        const u32 r = (bc & 0x1F) << 1;
        const u32 g = ((bc & 0x3E0) >> 4) | ((bc >> 15) & 1);
        const u32 b = (bc & 0x7C00) >> 9;
        row[0] = (s32)((1u << 18) | r | (g << 6) | (b << 12));
        row[1] = (s32)sl.WinRegs;

        // window positions only compare against x in 0..255: any value
        // past 255 acts as 256, any below 0 as 0
        auto wp = [](s32 v) -> u32 { return (u32)std::clamp(v, 0, 256); };
        const s32 bgmos = sl.MosaicSize[0];
        const s32 objmos = sl.MosaicSize[2];
        u32 mosen = 0;
        if (bgmos > 0)
        {
            for (int bg = 0; bg < 4; bg++)
                if (sl.BGMosaicEnable[bg])
                    mosen |= 1u << bg;
        }
        if (mosen || (objmos > 0))
            variant |= 1;
        row[2] = (s32)(wp(sl.WinPos[0]) | (wp(sl.WinPos[1]) << 9) | ((sl.WinMask & 0x3F) << 18) | (mosen << 24));
        row[3] = (s32)(wp(sl.WinPos[2]) | (wp(sl.WinPos[3]) << 9) | ((u32)(bgmos & 0xF) << 18) | ((u32)(objmos & 0xF) << 22));

        s32* text = t.Line[l * 6 + 1];
        for (int bg = 0; bg < 4; bg++)
            text[bg] = (s32)(((u32)sl.BGOffset[bg][0] & 0xFFFF) | ((u32)sl.BGOffset[bg][1] << 16));

        if (!(variant & 4))
            continue;
        for (int bg = 0; bg < 4; bg++)
        {
            s32* rr = t.Line[l * 6 + 2 + bg];
            const auto& cfg = LayerConfig.uBGConfig[bg];
            if ((bg >= 2) && (cfg.Type >= 2))
            {
                // reference point, A, C
                rr[0] = sl.BGOffset[bg][0];
                rr[1] = sl.BGOffset[bg][1];
                rr[2] = sl.BGRotscale[bg - 2][0];
                rr[3] = sl.BGRotscale[bg - 2][2];
            }
            else
            {
                // a text BG that clamps, as a rotscale one with A = 1.0
                rr[0] = sl.BGOffset[bg][0] * 256;
                rr[1] = sl.BGOffset[bg][1] * 256;
                rr[2] = 256;
                rr[3] = 0;
            }
        }
    }

    return variant;
}

void VKRenderer2D::PrerenderSprites()
{
    FlushOBJUpload();
    if (KeepOBJRows)
        NoteSpriteSlots();

    u16* vtxbuf = SpritePreVtxData;
    int vtxnum = 0;
    // the texels the quads cover: sprite i is drawn at ((i & 15) * 64,
    // (i >> 4) * 64) in its own size (2DSpritePreVS), and the pass keeps
    // everything outside its area, so the area only needs to cover them
    s32 x0 = 1024, y0 = 512, x1 = 0, y1 = 0;

    for (int i = 0; i < NumSprites; i++)
    {
        auto& sprite = SpriteConfig.uOAM[i];
        if (sprite.Type >= 3)
            continue;

        const s32 sx = (i & 0xF) * 64, sy = (i >> 4) * 64;
        x0 = std::min(x0, sx);
        y0 = std::min(y0, sy);
        x1 = std::max(x1, sx + sprite.Size[0]);
        y1 = std::max(y1, sy + sprite.Size[1]);

        *vtxbuf++ = 0; *vtxbuf++ = 1; *vtxbuf++ = i;
        *vtxbuf++ = 1; *vtxbuf++ = 0; *vtxbuf++ = i;
        *vtxbuf++ = 1; *vtxbuf++ = 1; *vtxbuf++ = i;
        *vtxbuf++ = 0; *vtxbuf++ = 1; *vtxbuf++ = i;
        *vtxbuf++ = 0; *vtxbuf++ = 0; *vtxbuf++ = i;
        *vtxbuf++ = 1; *vtxbuf++ = 0; *vtxbuf++ = i;
        vtxnum += 6;
    }

    if (vtxnum == 0) return;
    x0 = std::max(x0, 0);
    y0 = std::max(y0, 0);
    x1 = std::min(x1, 1024);
    y1 = std::min(y1, 512);
    // quads of no size cover no texel
    if (x1 <= x0 || y1 <= y0) return;

    Scheduler& sched = Parent.Sched;

    sched.UseSampled(VRAMTex_OBJ);
    sched.UseSampled(PalTex_OBJ);

    VkDeviceSize vtxoff, uboff;
    do
    {
        // a stream allocation may submit: everything a draw uses must come
        // from the command buffer it is recorded in
        u64 tick = sched.CurrentTick();
        vtxoff = StreamVertices(SpritePreVtxData, vtxnum * 3 * sizeof(u16));
        uboff = StreamUBO(SpriteConfigUBO, &SpriteConfig, sizeof(SpriteConfig));
        if (tick == sched.CurrentTick()) break;
    }
    while (true);

    PassDesc pass;
    pass.Name = "2d-objpre";
    pass.Color[0] = &SpriteTex;
    pass.NumColor = 1;
    pass.Area = {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}};
    sched.BeginPass(pass);

    Recorder& cmd = sched.Rec();
    SetViewportScissor(cmd, 1024, 512, pass.Area);

    cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, SpritePrePipeline);

    VkSampler edge = Parent.GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    DescriptorCache::Binding b0[1] = {UBOBinding(sched.StreamBuffer(), sizeof(sSpriteConfig))};
    DescriptorCache::Binding b1[2] = {TexBinding(VRAMTex_OBJ, edge), TexBinding(PalTex_OBJ, edge)};
    VkDescriptorSet sets[2] = {
        Parent.Desc.Get(SpritePreSetLayout[0], b0, 1),
        Parent.Desc.Get(SpritePreSetLayout[1], b1, 2),
    };
    u32 dynoff = (u32)uboff;
    cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, SpritePreLayout, 0, 2, sets, 1, &dynoff);

    VkBuffer vb = sched.StreamBuffer();
    cmd.BindVertexBuffers(0, 1, &vb, &vtxoff);
    cmd.Draw(vtxnum, 1, 0, 0);
}

void VKRenderer2D::SetEntryValid(const BGTexEntry* e, bool valid)
{
    for (int slot = 0; slot < 22; slot++)
    {
        if ((e < BGTexCache[slot]) || (e >= BGTexCache[slot] + 1 + kBGTexAlts))
            continue;
        const u32 bit = EntryBit(slot, (int)(e - BGTexCache[slot]));
        if (valid)
            ValidEntries[bit >> 6] |= 1ULL << (bit & 63);
        else
            ValidEntries[bit >> 6] &= ~(1ULL << (bit & 63));
        return;
    }
}

void VKRenderer2D::BuildLayerBandIndex(LayerBandIndex& ix, const sLayerConfig::sBGConfig& cfg)
{
    const u32 w = cfg.Size[0], h = cfg.Size[1];
    ix.Valid = true;
    ix.Cfg = cfg;
    ix.VRAMMask = LayerConfig.uVRAMMask;
    ix.Bitmap = cfg.Type >= 4;
    ix.Bpp = (cfg.Type == 5) ? 2 : 1;
    ix.RowH = ix.Bitmap ? 1 : 8;
    ix.Rows = ix.Bitmap ? h : (h >> 3);
    ix.Cols = w >> 3;
    ix.Stale = NonStupidBitField<1024>();
    ix.SpanValid = false;
    ix.CellsValid = false;
    ix.X0.assign(ix.Rows, -1);
    ix.X1.assign(ix.Rows, -1);
    ix.Total = 0;
    ix.MapPieces.clear();
    if (ix.Bitmap)
    {
        ix.TileBlock.clear();
        return;
    }

    // the map as 512 byte pieces, each a rectangle of cells: a text map is
    // one to four 2 KB screen blocks of 32 x 32 entries (2 bytes each, a
    // piece is 8 rows of one), a rotscale map is cells in reading order (1
    // or 2 bytes each, a piece is whole rows)
    const u32 rowmask = ix.VRAMMask;
    auto block = [rowmask](u32 addr) { return (u16)((((addr >> 10) & rowmask) << 1) | ((addr >> 9) & 1)); };
    if (cfg.Type <= 1)
    {
        const u32 sw = w >> 8, sh = h >> 8;
        for (u32 sy = 0; sy < sh; sy++)
            for (u32 sx = 0; sx < sw; sx++)
            {
                u32 base = cfg.MapOffset;
                if (h == 512)
                {
                    if (w == 512)
                        base += (sx << 11) + (sy << 12);
                    else
                        base += (sy << 11);
                }
                else if (w == 512)
                    base += (sx << 11);
                for (u32 k = 0; k < 4; k++)
                {
                    const u32 addr = base + (k << 9);
                    ix.MapPieces.push_back({addr, block(addr), (u16)(sy * 32 + k * 8), (u16)(sy * 32 + k * 8 + 8),
                                            (u16)(sx * 32), (u16)(sx * 32 + 32)});
                }
            }
    }
    else
    {
        const u32 entry = (cfg.Type == 2) ? 1 : 2;
        const u32 cellsPerPiece = 512 / entry;
        const u32 cells = ix.Rows * ix.Cols;
        for (u32 c0 = 0; c0 < cells; c0 += cellsPerPiece)
        {
            const u32 addr = cfg.MapOffset + c0 * entry;
            const u32 c1 = std::min(cells, c0 + cellsPerPiece);
            ix.MapPieces.push_back({addr, block(addr), (u16)(c0 / ix.Cols), (u16)((c1 + ix.Cols - 1) / ix.Cols),
                                    0, (u16)ix.Cols});
        }
    }
    ix.TileBlock.assign((size_t)ix.Rows * ix.Cols, 0);
    ix.Stale.SetRange(0, 1024);
    RefreshLayerBandIndex(ix);
}

bool VKRenderer2D::RefreshLayerBandIndex(LayerBandIndex& ix)
{
    // the map entries in the stale pieces, read as 2DLayerPreFS reads them
    // (VRAMRead8/16: x = addr & 0x3FF, y = (addr >> 10) & uVRAMMask)
    const auto& cfg = ix.Cfg;
    u8* vram;
    u32 vrammask;
    GPU2D.GetBGVRAM(vram, vrammask);
    const u32 rowmask = ix.VRAMMask;
    auto lin = [rowmask](u32 addr) { return (addr & 0x3FF) | (((addr >> 10) & rowmask) << 10); };
    auto rd8 = [&](u32 addr) { return (u32)vram[lin(addr) & vrammask]; };
    auto rd16 = [&](u32 addr) { return rd8(addr) | (rd8(addr + 1) << 8); };
    const u32 tileshift = (cfg.Type == 0) ? 5 : 6;

    bool changed = false;
    for (const LayerBandIndex::MapPiece& piece : ix.MapPieces)
    {
        if (!ix.Stale[piece.Block])
            continue;
        bool pieceChanged = false;
        for (u32 r = piece.R0; r < piece.R1; r++)
        {
            u16* tb = &ix.TileBlock[(size_t)r * ix.Cols];
            for (u32 c = piece.C0; c < piece.C1; c++)
            {
                u32 mapval, tileaddr;
                if (cfg.Type <= 1)
                {
                    const u32 mapaddr = piece.Addr + ((c & 0x1F) << 1) + ((r & 0x7) << 6);
                    mapval = rd16(mapaddr);
                    tileaddr = cfg.TileOffset + ((mapval & 0x3FF) << tileshift);
                }
                else if (cfg.Type == 2)
                {
                    mapval = 0;
                    tileaddr = cfg.TileOffset + (rd8(cfg.MapOffset + c + (r * ix.Cols)) << 6);
                }
                else
                {
                    mapval = rd16(cfg.MapOffset + ((c + (r * ix.Cols)) << 1));
                    tileaddr = cfg.TileOffset + ((mapval & 0x3FF) << 6);
                }
                const u16 blk = (u16)((lin(tileaddr) >> 9) & 0x3FF);
                if (tb[c] != blk)
                {
                    tb[c] = blk;
                    pieceChanged = true;
                }
            }
        }
        if (pieceChanged)
        {
            ix.StaleSinceSnap[piece.Block] = true;
            changed = true;
        }
    }
    ix.Stale = NonStupidBitField<1024>();
    if (changed)
        ix.CellsValid = false;
    return changed;
}

void VKRenderer2D::BuildLayerBandCells(LayerBandIndex& ix)
{
    // the cells of each tile block, in cell order (a counting sort)
    const u32 cells = ix.Rows * ix.Cols;
    ix.BlockStart.assign(1025, 0);
    ix.BlockCells.resize(cells);
    for (u32 i = 0; i < cells; i++)
        ix.BlockStart[ix.TileBlock[i] + 1]++;
    for (u32 b = 0; b < 1024; b++)
        ix.BlockStart[b + 1] += ix.BlockStart[b];
    u32 fill[1024];
    memcpy(fill, ix.BlockStart.data(), sizeof(fill));
    for (u32 i = 0; i < cells; i++)
        ix.BlockCells[fill[ix.TileBlock[i]]++] = (u16)i;
    ix.CellsValid = true;
}

void VKRenderer2D::AddLayerBandSpans(LayerBandIndex& ix, const NonStupidBitField<1024>& blocks)
{
    const u32 w = ix.Cfg.Size[0];
    s16* X0 = ix.X0.data();
    s16* X1 = ix.X1.data();
    u32& total = ix.Total;
    auto mark = [&](u32 r, s32 x0, s32 x1)
    {
        if (X0[r] < 0)
        {
            X0[r] = (s16)x0;
            X1[r] = (s16)x1;
            total += (u32)(x1 - x0);
            return;
        }
        if (x0 < X0[r]) { total += (u32)(X0[r] - x0); X0[r] = (s16)x0; }
        if (x1 > X1[r]) { total += (u32)(x1 - X1[r]); X1[r] = (s16)x1; }
    };

    if (ix.Bitmap)
    {
        // a bitmap row is bytes [start, start + w * bpp), looked at in 256
        // byte steps from its start: a step marks the pixels it covers when
        // the block holding its first byte is dirty. The addresses holding
        // block b are b * 512 + k * (uVRAMMask + 1) * 1024.
        const u32 bpp = ix.Bpp, len = w * bpp, rows = ix.Rows;
        const u32 start0 = ix.Cfg.MapOffset, end = start0 + rows * len;
        const u32 period = (ix.VRAMMask + 1) << 10;
        // (engine B's 256 blocks are mirrored over the 1024 bits: only the
        // blocks an address maps to)
        const u32 nwords = std::min<u32>(NonStupidBitField<1024>::DataLength, period >> 15);
        for (u32 word = 0; word < nwords; word++)
        {
            u64 bits = blocks.Data[word];
            while (bits)
            {
                const u32 b = (word << 6) + (u32)__builtin_ctzll(bits);
                bits &= bits - 1;
                for (u64 a = (u64)b << 9; a < end; a += period)
                {
                    if (a + 512 <= start0)
                        continue;
                    if (len >= 256)
                    {
                        // the steps are 256 byte aligned: those inside the block
                        const u64 p0 = std::max<u64>(a, start0), p1 = std::min<u64>(a + 512, end);
                        for (u64 p = p0; p < p1; p += 256)
                        {
                            const u32 off = (u32)(p - start0);
                            const u32 r = off / len, bo = off - r * len;
                            mark(r, (s32)(bo / bpp), (s32)std::min((bo + 256) / bpp, w));
                        }
                    }
                    else
                    {
                        // one step per row, from its first byte: the rows starting
                        // in the block
                        const u64 r0 = (a > start0) ? ((a - start0 + len - 1) / len) : 0;
                        const u64 r1 = std::min<u64>(rows, (a + 512 - start0 + len - 1) / len);
                        for (u64 r = r0; r < r1; r++)
                            mark((u32)r, 0, (s32)w);
                    }
                }
            }
        }
        return;
    }

    // the cells whose map entry lies in a dirty block
    for (const LayerBandIndex::MapPiece& piece : ix.MapPieces)
    {
        if (!blocks[piece.Block])
            continue;
        for (u32 r = piece.R0; r < piece.R1; r++)
            mark(r, (s32)(piece.C0 << 3), (s32)(piece.C1 << 3));
    }
    // the cells whose tile lies in one
    bool anyblock = false;
    for (u32 word = 0; word < NonStupidBitField<1024>::DataLength; word++)
        anyblock |= blocks.Data[word] != 0;
    if (anyblock)
    {
        if (!ix.CellsValid)
            BuildLayerBandCells(ix);
        const u32 cols = ix.Cols;
        const u32 colShift = (u32)__builtin_ctz(cols);
        for (u32 word = 0; word < NonStupidBitField<1024>::DataLength; word++)
        {
            u64 bits = blocks.Data[word];
            while (bits)
            {
                const u32 b = (word << 6) + (u32)__builtin_ctzll(bits);
                bits &= bits - 1;
                const u16* cell = ix.BlockCells.data() + ix.BlockStart[b];
                const u16* cellEnd = ix.BlockCells.data() + ix.BlockStart[b + 1];
                for (; cell < cellEnd; cell++)
                {
                    const u32 r = *cell >> colShift, c = *cell & (cols - 1);
                    mark(r, (s32)(c << 3), (s32)((c + 1) << 3));
                }
            }
        }
    }
}

bool VKRenderer2D::DirtyLayerBands(int layer, const NonStupidBitField<1024>& bgDirty, std::vector<VkRect2D>& bands,
                                   bool exact)
{
    // Every pixel of a layer prerender is a function of the layer config
    // and the VRAM bytes the layer shader reads for it (the map entry, then
    // the tile row, or the bitmap texel; the texture holds palette indices,
    // no palette entry). With the config unchanged, a pixel whose bytes all
    // lie in clean 512 byte blocks renders to the value already in the
    // texture. The cells reading a dirty block come from the layer's index
    // (LayerBandIndex); DirtyLayerBandsWalk() is the same answer found by
    // looking every cell up.

    const auto& cfg = LayerConfig.uBGConfig[layer];
    const u32 w = cfg.Size[0], h = cfg.Size[1];
    if (cfg.Type > 5 || !w || !h)
        return false;

    LayerBandIndex& ix = LayerBands[layer];
    if (!ix.Valid || (ix.VRAMMask != LayerConfig.uVRAMMask) || !SameTexConfig(ix.Cfg, cfg))
        BuildLayerBandIndex(ix, cfg);
    else if (!ix.Bitmap)
    {
        bool stale = false;
        for (u32 i = 0; i < NonStupidBitField<1024>::DataLength; i++)
            stale |= ix.Stale.Data[i] != 0;
        if (stale)
            RefreshLayerBandIndex(ix);
    }

    // the spans of the last call still hold when this call's sets contain
    // its sets and every map change applied since
    bool incremental = ix.SpanValid;
    for (u32 i = 0; incremental && (i < NonStupidBitField<1024>::DataLength); i++)
        incremental = ((ix.SnapDirty.Data[i] | ix.StaleSinceSnap.Data[i]) & ~bgDirty.Data[i]) == 0;
    NonStupidBitField<1024> delta;
    if (incremental)
    {
        for (u32 i = 0; i < NonStupidBitField<1024>::DataLength; i++)
            delta.Data[i] = bgDirty.Data[i] & ~ix.SnapDirty.Data[i];
    }
    else
    {
        std::fill(ix.X0.begin(), ix.X0.end(), (s16)-1);
        std::fill(ix.X1.begin(), ix.X1.end(), (s16)-1);
        ix.Total = 0;
        delta = bgDirty;
    }
    AddLayerBandSpans(ix, delta);
    ix.SnapDirty = bgDirty;
    ix.StaleSinceSnap = NonStupidBitField<1024>();
    ix.SpanValid = true;

    static const bool check = getenv("MELONDS_VK_BANDCHECK") != nullptr;
    if (check)
    {
        std::vector<VkRect2D> walk;
        const bool wres = DirtyLayerBandsWalk(layer, bgDirty, walk, true);
        const u32 rows = ix.Rows, rowh = ix.RowH;
        std::vector<VkRect2D> mine;
        for (u32 r = 0; r < rows; )
        {
            if (ix.X0[r] < 0) { r++; continue; }
            s32 x0 = ix.X0[r], x1 = ix.X1[r];
            const u32 r0 = r;
            while ((r < rows) && (ix.X0[r] >= 0))
            {
                x0 = std::min<s32>(x0, ix.X0[r]);
                x1 = std::max<s32>(x1, ix.X1[r]);
                r++;
            }
            mine.push_back({{x0, (s32)(r0 * rowh)}, {(u32)(x1 - x0), (r - r0) * rowh}});
        }
        bool same = wres && (walk.size() == mine.size());
        for (size_t i = 0; same && (i < walk.size()); i++)
            same = memcmp(&walk[i], &mine[i], sizeof(VkRect2D)) == 0;
        if (!same)
        {
            Log(LogLevel::Error, "GPU2D_Vulkan: band index mismatch, engine %d BG %d type %u %ux%u: walk %zu bands, index %zu\n",
                GPU2D.Num, layer, cfg.Type, w, h, walk.size(), mine.size());
            abort();
        }
    }

    // mostly dirty: one full pass is cheaper than many bands
    const u32 rowh = ix.RowH;
    if (!exact && (ix.Total * rowh * 2 > w * h))
        return false;

    // vertical runs of dirty rows, each covering the union of their spans
    bands.clear();
    const u32 rows = ix.Rows;
    const s16* X0 = ix.X0.data();
    const s16* X1 = ix.X1.data();
    for (u32 r = 0; r < rows; )
    {
        if (X0[r] < 0)
        {
            r++;
            continue;
        }
        s32 x0 = X0[r], x1 = X1[r];
        const u32 r0 = r;
        while ((r < rows) && (X0[r] >= 0))
        {
            x0 = std::min<s32>(x0, X0[r]);
            x1 = std::max<s32>(x1, X1[r]);
            r++;
        }
        bands.push_back({{x0, (s32)(r0 * rowh)}, {(u32)(x1 - x0), (r - r0) * rowh}});
    }
    return true;
}

bool VKRenderer2D::DirtyLayerBandsWalk(int layer, const NonStupidBitField<1024>& bgDirty,
                                       std::vector<VkRect2D>& bands, bool exact)
{
    // The bytes are looked up here exactly as 2DLayerPreFS addresses them,
    // in the VRAM the GPU copy was just updated from (see DirtyLayerBands()).

    const auto& cfg = LayerConfig.uBGConfig[layer];
    const u32 w = cfg.Size[0], h = cfg.Size[1];
    if (cfg.Type > 5 || !w || !h)
        return false;

    u8* vram;
    u32 vrammask;
    GPU2D.GetBGVRAM(vram, vrammask);

    // VRAMRead8(): x = addr & 0x3FF, y = (addr >> 10) & uVRAMMask
    const u32 rowmask = LayerConfig.uVRAMMask;
    auto lin = [rowmask](u32 addr) { return (addr & 0x3FF) | (((addr >> 10) & rowmask) << 10); };
    auto blockdirty = [&](u32 addr) { return bgDirty[(lin(addr) >> 9) & 0x3FF]; };
    auto rd8 = [&](u32 addr) { return (u32)vram[lin(addr) & vrammask]; };
    // VRAMRead16() reads the byte at x+1 of the same row (map entries are 2 byte aligned)
    auto rd16 = [&](u32 addr) { return rd8(addr) | (rd8(addr + 1) << 8); };

    // dirty span per row of 8 pixel cells (tiles) or per pixel row (bitmaps)
    const bool bitmap = cfg.Type >= 4;
    const u32 rows = bitmap ? h : (h >> 3);
    const u32 cols = w >> 3;
    u32 total = 0;
    std::vector<std::pair<int, int>> span(rows, std::make_pair(-1, -1));

    for (u32 r = 0; r < rows; r++)
    {
        int x0 = -1, x1 = -1;
        if (bitmap)
        {
            // one pixel row: bytes [start, start + w * bpp)
            u32 bpp = (cfg.Type == 5) ? 2 : 1;
            u32 start = cfg.MapOffset + ((r * w) * bpp);
            u32 len = w * bpp;
            for (u32 b = 0; b < len; b += 256)
            {
                // each 256 byte step stays inside one block (start is 256 aligned)
                if (blockdirty(start + b))
                {
                    int px0 = (int)(b / bpp), px1 = (int)((b + 256) / bpp);
                    if (x0 < 0) x0 = px0;
                    x1 = std::min(px1, (int)w);
                }
            }
        }
        else
        {
            for (u32 c = 0; c < cols; c++)
            {
                u32 mapaddr, tileaddr, mapval = 0;
                if (cfg.Type <= 1)
                {
                    u32 mapoffset = cfg.MapOffset + ((c & 0x1F) << 1) + ((r & 0x1F) << 6);
                    if (h == 512)
                    {
                        if (w == 512)
                            mapoffset += (((c >> 5) & 0x1) << 11) + (((r >> 5) & 0x1) << 12);
                        else
                            mapoffset += (((r >> 5) & 0x1) << 11);
                    }
                    else if (w == 512)
                        mapoffset += (((c >> 5) & 0x1) << 11);
                    mapaddr = mapoffset;
                    mapval = rd16(mapoffset);
                    // 16 colours: 32 bytes per tile, 256 colours: 64
                    tileaddr = (cfg.Type == 0) ? (cfg.TileOffset + ((mapval & 0x3FF) << 5))
                                               : (cfg.TileOffset + ((mapval & 0x3FF) << 6));
                }
                else if (cfg.Type == 2)
                {
                    mapaddr = cfg.MapOffset + c + (r * (w >> 3));
                    tileaddr = cfg.TileOffset + (rd8(mapaddr) << 6);
                }
                else
                {
                    mapaddr = cfg.MapOffset + ((c + (r * (w >> 3))) << 1);
                    mapval = rd16(mapaddr);
                    tileaddr = cfg.TileOffset + ((mapval & 0x3FF) << 6);
                }

                // a map entry and a tile never straddle a block (2, 32 and 64
                // byte aligned); the tile offset (16K multiple) keeps that
                if (blockdirty(mapaddr) || blockdirty(tileaddr))
                {
                    if (x0 < 0) x0 = (int)(c << 3);
                    x1 = (int)((c + 1) << 3);
                }
            }
        }

        if (x0 >= 0)
        {
            span[r] = std::make_pair(x0, x1);
            total += (u32)(x1 - x0);
        }
    }

    // mostly dirty: one full pass is cheaper than many bands
    const u32 rowh = bitmap ? 1 : 8;
    if (!exact && (total * rowh * 2 > w * h))
        return false;

    // vertical runs of dirty rows, each covering the union of their spans
    bands.clear();
    for (u32 r = 0; r < rows; )
    {
        if (span[r].first < 0)
        {
            r++;
            continue;
        }
        int x0 = span[r].first, x1 = span[r].second;
        u32 r0 = r;
        while (r < rows && span[r].first >= 0)
        {
            x0 = std::min(x0, span[r].first);
            x1 = std::max(x1, span[r].second);
            r++;
        }
        bands.push_back({{x0, (s32)(r0 * rowh)}, {(u32)(x1 - x0), (r - r0) * rowh}});
    }
    return true;
}

void VKRenderer2D::PrerenderLayer(int layer, const NonStupidBitField<1024>& bgDirty)
{
    auto& cfg = LayerConfig.uBGConfig[layer];

    if (cfg.Type >= 6)
        return;

    // GL would draw to framebuffer 0 for a layer that never got a texture
    // (only possible right after a reset); there is nothing to render to here
    if (!BGLayerTex[layer] || !*BGLayerTex[layer])
        return;

    Scheduler& sched = Parent.Sched;
    Image& target = *BGLayerTex[layer];
    const u64 serialbefore = target.Serial;

    // only VRAM changed since this texture was rendered with this config:
    // render the pixels that read it
    BGTexEntry* e = BGLayerEntry[layer];
    if (!e || (e->Tex != &target))
        return;
    static const bool nopartial = getenv("MELONDS_VK_BGFULL") != nullptr;
    bool partial = !nopartial && e->Valid && (e->VRAMMask == LayerConfig.uVRAMMask) &&
                   SameTexConfig(e->Cfg, cfg);
    std::vector<VkRect2D>& bands = PrerenderBands;
    if (partial)
    {
        NonStupidBitField<1024> dirty = bgDirty;
        for (u32 i = 0; i < NonStupidBitField<1024>::DataLength; i++)
            dirty.Data[i] |= e->VRAMChanged.Data[i];
        if (!DirtyLayerBands(layer, dirty, bands))
            partial = false;
    }
    e->Valid = true;
    SetEntryValid(e, true);
    e->VRAMMask = LayerConfig.uVRAMMask;
    e->Cfg = cfg;
    e->VRAMChanged = NonStupidBitField<1024>();
    e->Changed = false;
    if (partial && bands.empty())
        return;

    sched.UseSampled(VRAMTex_BG);

    VkDeviceSize uboff = StreamUBO(LayerConfigUBO, &LayerConfig, sizeof(LayerConfig));

    // set layer size
    PassDesc pass;
    pass.Name = partial ? "2d-bgpre-part" : "2d-bgpre";
    pass.Color[0] = &target;
    pass.NumColor = 1;
    pass.Area = {{0, 0}, {cfg.Size[0], cfg.Size[1]}};
    if (partial)
    {
        // the bounding box of the bands
        s32 x0 = (s32)cfg.Size[0], y0 = (s32)cfg.Size[1], x1 = 0, y1 = 0;
        for (const VkRect2D& b : bands)
        {
            x0 = std::min(x0, b.offset.x);
            y0 = std::min(y0, b.offset.y);
            x1 = std::max(x1, b.offset.x + (s32)b.extent.width);
            y1 = std::max(y1, b.offset.y + (s32)b.extent.height);
        }
        pass.Area = {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}};
    }
    sched.BeginPass(pass);
    MarkLayerRows(layer, e, serialbefore, partial, bands);

    Recorder& cmd = sched.Rec();
    SetViewportScissor(cmd, cfg.Size[0], cfg.Size[1], pass.Area);

    cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, LayerPrePipeline);
    PushS32(cmd, LayerPreLayout, layer);

    VkSampler edge = Parent.GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    DescriptorCache::Binding b0[1] = {UBOBinding(sched.StreamBuffer(), sizeof(sLayerConfig))};
    DescriptorCache::Binding b1[1] = {TexBinding(VRAMTex_BG, edge)};
    VkDescriptorSet sets[2] = {
        Parent.Desc.Get(LayerPreSetLayout[0], b0, 1),
        Parent.Desc.Get(LayerPreSetLayout[1], b1, 1),
    };
    u32 dynoff = (u32)uboff;
    cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, LayerPreLayout, 0, 2, sets, 1, &dynoff);

    VkBuffer vb = Parent.StaticVtxBuf.Buf;
    VkDeviceSize vboff = VKRenderer::RectVtxOffset;
    cmd.BindVertexBuffers(0, 1, &vb, &vboff);
    if (!partial)
    {
        cmd.Draw(2*3, 1, 0, 0);
        return;
    }
    for (const VkRect2D& b : bands)
    {
        cmd.SetScissor(0, 1, &b);
        cmd.Draw(2*3, 1, 0, 0);
    }
}


void VKRenderer2D::MarkLayerRows(int layer, BGTexEntry* e, u64 before, bool partial, const std::vector<VkRect2D>& bands)
{
    // the pass just begun draws the whole texture, or the bands of a partial
    // prerender: those row groups get its serial, the others keep theirs
    // when they were known for the texture as it was
    const auto& cfg = LayerConfig.uBGConfig[layer];
    const Image& target = *e->Tex;
    const u32 groups = std::min<u32>((target.Height + 7) >> 3, 128);
    const bool hadrows = (e->RowSerial == before) && (before != 0);
    const bool known = partial && hadrows;
    u64 drawn[2] {};
    if (known)
    {
        for (const VkRect2D& b : bands)
        {
            const u32 g0 = (u32)b.offset.y >> 3;
            const u32 g1 = std::min<u32>(((u32)b.offset.y + b.extent.height + 7) >> 3, groups);
            for (u32 g = g0; g < g1; g++)
                drawn[g >> 6] |= (u64)1 << (g & 63);
        }
    }
    else
        drawn[0] = drawn[1] = ~(u64)0;
    e->RowSerial = target.Serial;

    // a text layer's group is empty when every tile of its map row is: the
    // texel is opaque where the tile's pixel is not 0 (2DLayerPreFS types 0
    // and 1), read from the VRAM the pass reads (FlushBGUpload() just
    // brought the texture up to it)
    const bool text = (cfg.Type == 0 || cfg.Type == 1) && (target.Height <= 512) && (target.Width <= 512) &&
                      ((u32)cfg.Size[0] == target.Width) && ((u32)cfg.Size[1] == target.Height);
    u8* vram;
    u32 vrammask;
    GPU2D.GetBGVRAM(vram, vrammask);
    const u32 amask = ((LayerConfig.uVRAMMask + 1) << 10) - 1;
    const u32 tilebytes = (cfg.Type == 0) ? 32 : 64;
    for (u32 g = 0; g < groups; g++)
    {
        if (!((drawn[g >> 6] >> (g & 63)) & 1))
            continue;
        const bool wasempty = hadrows && ((e->RowEmpty[g >> 6] >> (g & 63)) & 1);
        bool empty = text;
        for (u32 tx = 0; empty && tx < (target.Width >> 3); tx++)
        {
            u32 mapoffset = (u32)cfg.MapOffset + ((tx & 0x1F) << 1) + ((g & 0x1F) << 6);
            if (cfg.Size[1] == 512)
            {
                if (cfg.Size[0] == 512)
                    mapoffset += (((tx >> 5) & 0x1) << 11) + (((g >> 5) & 0x1) << 12);
                else
                    mapoffset += (((g >> 5) & 0x1) << 11);
            }
            else if (cfg.Size[0] == 512)
                mapoffset += (((tx >> 5) & 0x1) << 11);
            const u32 mapval = vram[mapoffset & amask] | ((u32)vram[(mapoffset + 1) & amask] << 8);
            const u32 tile = (u32)cfg.TileOffset + ((mapval & 0x3FF) * tilebytes);
            for (u32 b = 0; empty && b < tilebytes; b++)
                empty = vram[(tile + b) & amask] == 0;
        }
        // (a group that was empty and is empty holds the same transparent
        // texels: no reader looks at the colour of one, so it is not new)
        if (!(wasempty && empty))
            e->RowVer[g] = target.Serial;
        if (empty)
            e->RowEmpty[g >> 6] |= (u64)1 << (g & 63);
        else
            e->RowEmpty[g >> 6] &= ~((u64)1 << (g & 63));
    }
}

int VKRenderer2D::TextRowGroup(int bg, int l, const Image* tex) const
{
    if (!KeepRows || (JournalLine[l] & (1 << bg)))
        return -1;
    const auto& cfg = LayerConfig.uBGConfig[bg];
    // the resolve's text path: one texture row per line (BuildResolveTable())
    if (((bg >= 2) && (cfg.Type >= 2)) || cfg.Clamp || cfg.Type >= 2)
        return -1;
    const BGTexEntry* e = BGLayerEntry[bg];
    if (!e || e->Tex != tex || tex != BGLayerTex[bg] || !e->Valid || e->RowSerial != tex->Serial || tex->Height > 1024)
        return -1;
    const u32 row = (u32)ScanlineConfig.uScanline[l].BGOffset[bg][1] & (tex->Height - 1);
    return (int)(row >> 3);
}

VKRenderer2D::sLineStamp VKRenderer2D::LineStamp(int l, int src, Image* const* bgtex) const
{
    sLineStamp s;
    for (int bg = 0; bg < 4; bg++)
    {
        const s32 prio = (s32)CompositorConfig.uBGPrio[bg];
        if ((prio < 0) || (prio > 3) || (bg == src))
        {
            // not fetched (BuildResolveTable())
            s.V[bg] = 0;
            continue;
        }
        const int g = TextRowGroup(bg, l, bgtex[bg]);
        s.V[bg] = (g >= 0) ? BGLayerEntry[bg]->RowVer[g] : bgtex[bg]->Serial;
    }
    // the sprite layer's row, when its rows are tracked
    const bool rows = KeepRows && (OBJLayerTex.Serial == OBJSerial[0]);
    s.V[4] = rows ? OBJLineVer[l] : OBJLayerTex.Serial;
    return s;
}

void VKRenderer2D::DoRenderSprites(int line)
{
    int ystart = LastSpriteLine;
    int yend = line;

    // an empty scissor: GL clears and draws nothing
    if (yend <= ystart)
        return;

    Scheduler& sched = Parent.Sched;

    // a pass that draws no sprite only clears its rows: rows that hold that
    // clear already (and were not written since) are left as they are
    const bool clearonly = !SpritesDrawAny(ystart, yend);
    if (KeepResults)
    {
        if (OBJLayerTex.Serial != OBJSerial[0] || OBJDepthTex.Serial != OBJSerial[1])
        {
            memset(OBJLineClear, 0, sizeof(OBJLineClear));
            memset(OBJLineHeld, 0, sizeof(OBJLineHeld));
            // (nothing is known about the rows)
            memset(OBJRowSprites, 0xFF, sizeof(OBJRowSprites));
            memset(OBJRowCapture, 0xFF, sizeof(OBJRowCapture));
            memset(OBJRowOther, 1, sizeof(OBJRowOther));
            memset(OBJRowCovered, 0, sizeof(OBJRowCovered));
            for (u64& v : OBJLineVer)
                v = OBJLayerTex.Serial;
            memset(OBJRowSigValid, 0, sizeof(OBJRowSigValid));
        }
        if (clearonly)
        {
            bool all = true;
            for (int l = ystart; l < yend && all; l++)
                all = OBJLineClear[l];
            if (all)
                return;
        }
        else if (KeepOBJ)
        {
            // the rows hold these sprites as these inputs draw them
            if (!OBJHeldMatches())
                memset(OBJLineHeld, 0, sizeof(OBJLineHeld));
            bool all = true;
            for (int l = ystart; l < yend && all; l++)
                all = OBJLineHeld[l] && OBJHeld->Mosaic.uMosaicLine[l] == SpriteScanlineConfig.uMosaicLine[l];
            if (all)
            {
                KeepCount.OBJKept++;
                return;
            }
        }
    }
    // (rows drawn from what they were last drawn from hold those texels:
    // the pass covers the rows from the first to the last other one, see
    // KeepOBJRows)
    const bool rowsigs = KeepResults && KeepOBJRows;
    if (rowsigs)
    {
        OBJRowSignatures(ystart, yend);
        if (OBJLayerTex.Serial == OBJSerial[0] && OBJDepthTex.Serial == OBJSerial[1])
        {
            auto same = [&](int l)
            {
                return OBJRowSigValid[l] && OBJRowSigs[l][0] == OBJRowSigScratch[l][0] && OBJRowSigs[l][1] == OBJRowSigScratch[l][1];
            };
            while (ystart < yend && same(ystart))
                ystart++;
            while (yend > ystart && same(yend - 1))
                yend--;
            if (ystart >= yend)
            {
                KeepCount.OBJKept++;
                return;
            }
        }
    }
    KeepCount.OBJDrawn++;

    // the UBO now holds rows ystart..yend of the CPU copy (rows outside
    // that range are never read by these draws)
    SpriteScanlineConfigUBO.Tick = 0;

    sched.UseSampled(SpriteTex);
    sched.UseSampled(Parent.CaptureOutput128Tex);
    sched.UseSampled(Parent.CaptureOutput256Tex);

    PassDesc pass;
    pass.Name = "2d-obj";
    pass.Color[0] = &OBJLayerTex;
    pass.ColorLayer[0] = 0;
    pass.Color[1] = &OBJLayerTex;
    pass.ColorLayer[1] = 1;
    pass.NumColor = 2;
    pass.Depth = &OBJDepthTex;
    pass.Area = {{0, ystart}, {256, (u32)(yend-ystart)}};
    sched.BeginPass(pass);

    // NOTE
    // this requires two passes for mosaic emulation, because mosaic flags get set for
    // transparent pixels too, and priority is only checked against opaque pixels

    {
        VkClearAttachment clr[3] {};
        clr[0].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        clr[0].colorAttachment = 0;
        clr[0].clearValue.color = {{0, 0, 0, 0}};
        clr[1].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        clr[1].colorAttachment = 1;
        clr[1].clearValue.color = {{0, 0, 0, 0}};
        clr[2].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        clr[2].clearValue.depthStencil = {1.0f, 0};
        VkClearRect rect {pass.Area, 0, 1};
        sched.Rec().ClearAttachments( 3, clr, 1, &rect);
    }

    if (SpriteUseMosaic)
    {
        SpriteRenderTransparent = 1;
        SpritePipe = SpritePipe_MosaicTransparent;

        RenderSprites(false, ystart, yend);
    }

    SpriteRenderTransparent = 0;
    SpritePipe = SpritePipe_Window;

    RenderSprites(true, ystart, yend);

    SpritePipe = SpritePipe_Final;

    RenderSprites(false, ystart, yend);
    MarkCaptureRows(ystart, yend);

    if (KeepResults)
    {
        if (KeepOBJ && !clearonly)
            OBJHeldStore();
        // what the rows hold now: a sprite, a semi-transparent one
        MarkSpriteLines();
        for (int l = ystart; l < yend; l++)
        {
            const u64 bit = (u64)1 << (l & 63);
            // a row without a sprite before and now is the same clear row,
            // and so is one drawn from the same as last time
            const bool same = KeepOBJRows && OBJRowSigValid[l] &&
                              OBJRowSigs[l][0] == OBJRowSigScratch[l][0] && OBJRowSigs[l][1] == OBJRowSigScratch[l][1];
            if (((OBJRowSprites[0][l >> 6] | SpriteLines[0][l >> 6]) & bit) && !same)
                OBJLineVer[l] = OBJLayerTex.Serial;
            if (KeepOBJRows)
            {
                OBJRowSigs[l][0] = OBJRowSigScratch[l][0];
                OBJRowSigs[l][1] = OBJRowSigScratch[l][1];
                OBJRowSigValid[l] = true;
            }
            for (int k = 0; k < 2; k++)
                OBJRowSprites[k][l >> 6] = (OBJRowSprites[k][l >> 6] & ~bit) | (SpriteLines[k][l >> 6] & bit);
            OBJLineClear[l] = clearonly;
            OBJLineHeld[l] = KeepOBJ && !clearonly;
            if (KeepOBJ && !clearonly)
                OBJHeld->Mosaic.uMosaicLine[l] = SpriteScanlineConfig.uMosaicLine[l];
        }
        OBJSerial[0] = OBJLayerTex.Serial;
        OBJSerial[1] = OBJDepthTex.Serial;
    }
}

bool VKRenderer2D::OBJHeldMatches()
{
    if (!OBJHeld)
        OBJHeld.reset(new sOBJHeld);
    const sOBJHeld& h = *OBJHeld;
    if (h.Num != NumSprites || h.UseMosaic != SpriteUseMosaic ||
        h.Window != ((GPU2D.DispCnt & (1<<15)) != 0) || h.VRAMMask != SpriteConfig.uVRAMMask)
        return false;
    if (memcmp(h.Rotscale, SpriteConfig.uRotscale, sizeof(h.Rotscale)) != 0 ||
        memcmp(h.OAM, SpriteConfig.uOAM, (size_t)NumSprites * sizeof(h.OAM[0])) != 0)
        return false;
    if (h.SpriteImg != SpriteTex.Img || h.SpriteSerial != SpriteTex.Serial)
        return false;
    // (a sprite showing a display capture samples the capture layers)
    if (h.Capture && (h.CaptureSerial[0] != Parent.CaptureOutput128Tex.Serial ||
                      h.CaptureSerial[1] != Parent.CaptureOutput256Tex.Serial))
        return false;
    return true;
}

void VKRenderer2D::OBJHeldStore()
{
    sOBJHeld& h = *OBJHeld;
    h.Num = NumSprites;
    h.UseMosaic = SpriteUseMosaic;
    h.Window = (GPU2D.DispCnt & (1<<15)) != 0;
    h.VRAMMask = SpriteConfig.uVRAMMask;
    memcpy(h.Rotscale, SpriteConfig.uRotscale, sizeof(h.Rotscale));
    memcpy(h.OAM, SpriteConfig.uOAM, (size_t)NumSprites * sizeof(h.OAM[0]));
    h.Capture = false;
    for (int i = 0; i < NumSprites; i++)
        h.Capture |= SpriteConfig.uOAM[i].Type >= 3;
    h.SpriteImg = SpriteTex.Img;
    h.SpriteSerial = SpriteTex.Serial;
    h.CaptureSerial[0] = Parent.CaptureOutput128Tex.Serial;
    h.CaptureSerial[1] = Parent.CaptureOutput256Tex.Serial;
}

bool VKRenderer2D::SpritesDrawAny(int ystart, int yend) const
{
    // the sprites RenderSprites() would draw a quad for in these rows
    const bool winpass = (GPU2D.DispCnt & (1<<15)) != 0;
    for (int i = 0; i < NumSprites; i++)
    {
        const auto& sprite = SpriteConfig.uOAM[i];
        if ((sprite.OBJMode == 2) && !winpass)
            continue;
        s32 ypos = sprite.Position[1];
        s32 boundheight = sprite.BoundSize[1];
        bool yc0 = ((ypos + boundheight) > ystart) && (ypos < yend);
        bool yc1 = (((ypos&0xFF) + boundheight) > ystart) && ((ypos&0xFF) < yend);
        if (yc0 || yc1)
            return true;
    }
    return false;
}

void VKRenderer2D::RenderSprites(bool window, int ystart, int yend)
{
    if (window)
    {
        if (!(GPU2D.DispCnt & (1<<15)))
            return;
    }

    u16* vtxbuf = SpriteVtxData;
    int vtxnum = 0;

    for (int i = 0; i < NumSprites; i++)
    {
        auto& sprite = SpriteConfig.uOAM[i];

        bool iswin = (sprite.OBJMode == 2);
        if (iswin != window)
            continue;

        s32 xpos = sprite.Position[0];
        s32 ypos = sprite.Position[1];
        s32 boundwidth = sprite.BoundSize[0];
        s32 boundheight = sprite.BoundSize[1];

        bool yc0 = ((ypos + boundheight) > ystart) && (ypos < yend);
        bool yc1 = (((ypos&0xFF) + boundheight) > ystart) && ((ypos&0xFF) < yend);

        if (yc0)
        {
            s32 x0 = xpos, x1 = xpos + boundwidth;
            s32 y0 = ypos, y1 = ypos + boundheight;

            *vtxbuf++ = x0; *vtxbuf++ = y1; *vtxbuf++ = 0; *vtxbuf++ = 1; *vtxbuf++ = i;
            *vtxbuf++ = x1; *vtxbuf++ = y0; *vtxbuf++ = 1; *vtxbuf++ = 0; *vtxbuf++ = i;
            *vtxbuf++ = x1; *vtxbuf++ = y1; *vtxbuf++ = 1; *vtxbuf++ = 1; *vtxbuf++ = i;
            *vtxbuf++ = x0; *vtxbuf++ = y1; *vtxbuf++ = 0; *vtxbuf++ = 1; *vtxbuf++ = i;
            *vtxbuf++ = x0; *vtxbuf++ = y0; *vtxbuf++ = 0; *vtxbuf++ = 0; *vtxbuf++ = i;
            *vtxbuf++ = x1; *vtxbuf++ = y0; *vtxbuf++ = 1; *vtxbuf++ = 0; *vtxbuf++ = i;
            vtxnum += 6;
        }

        if (yc1)
        {
            ypos &= 0xFF;
            s32 x0 = xpos, x1 = xpos + boundwidth;
            s32 y0 = ypos, y1 = ypos + boundheight;

            *vtxbuf++ = x0; *vtxbuf++ = y1; *vtxbuf++ = 0; *vtxbuf++ = 1; *vtxbuf++ = i;
            *vtxbuf++ = x1; *vtxbuf++ = y0; *vtxbuf++ = 1; *vtxbuf++ = 0; *vtxbuf++ = i;
            *vtxbuf++ = x1; *vtxbuf++ = y1; *vtxbuf++ = 1; *vtxbuf++ = 1; *vtxbuf++ = i;
            *vtxbuf++ = x0; *vtxbuf++ = y1; *vtxbuf++ = 0; *vtxbuf++ = 1; *vtxbuf++ = i;
            *vtxbuf++ = x0; *vtxbuf++ = y0; *vtxbuf++ = 0; *vtxbuf++ = 0; *vtxbuf++ = i;
            *vtxbuf++ = x1; *vtxbuf++ = y0; *vtxbuf++ = 1; *vtxbuf++ = 0; *vtxbuf++ = i;
            vtxnum += 6;
        }
    }

    if (vtxnum == 0) return;
    Scheduler& sched = Parent.Sched;

    VkDeviceSize vtxoff, uboff[2];
    do
    {
        u64 tick = sched.CurrentTick();
        vtxoff = StreamVertices(SpriteVtxData, vtxnum * 5 * sizeof(u16));
        uboff[0] = StreamUBO(SpriteConfigUBO, &SpriteConfig, sizeof(SpriteConfig));
        uboff[1] = StreamUBO(SpriteScanlineConfigUBO, &SpriteScanlineConfig, sizeof(SpriteScanlineConfig));
        if (tick == sched.CurrentTick()) break;
    }
    while (true);

    PassDesc pass;
    pass.Name = "2d-objwin";
    pass.Color[0] = &OBJLayerTex;
    pass.ColorLayer[0] = 0;
    pass.Color[1] = &OBJLayerTex;
    pass.ColorLayer[1] = 1;
    pass.NumColor = 2;
    pass.Depth = &OBJDepthTex;
    pass.Area = {{0, ystart}, {256, (u32)(yend-ystart)}};
    sched.BeginPass(pass);

    Recorder& cmd = sched.Rec();
    SetViewportScissor(cmd, 256, 192, pass.Area);

    cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, SpritePipelines[SpritePipe]);
    PushS32(cmd, SpriteLayout, SpriteRenderTransparent);

    VkSampler edge = Parent.GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    VkSampler repeat = Parent.GetSampler(VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    DescriptorCache::Binding b0[2] = {
        UBOBinding(sched.StreamBuffer(), sizeof(sSpriteConfig)),
        UBOBinding(sched.StreamBuffer(), sizeof(sSpriteScanlineConfig)),
    };
    DescriptorCache::Binding b1[3] = {
        TexBinding(SpriteTex, edge),
        TexBinding(Parent.CaptureOutput128Tex, repeat),
        TexBinding(Parent.CaptureOutput256Tex, repeat),
    };
    VkDescriptorSet sets[2] = {
        Parent.Desc.Get(SpriteSetLayout[0], b0, 2),
        Parent.Desc.Get(SpriteSetLayout[1], b1, 3),
    };
    u32 dynoff[2] = {(u32)uboff[0], (u32)uboff[1]};
    cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, SpriteLayout, 0, 2, sets, 2, dynoff);

    VkBuffer vb = sched.StreamBuffer();
    cmd.BindVertexBuffers(0, 1, &vb, &vtxoff);
    cmd.Draw(vtxnum, 1, 0, 0);
}

namespace
{
// floor and ceiling of a / b, b > 0
inline s64 FloorDiv(s64 a, s64 b) { return (a >= 0) ? (a / b) : -((-a + b - 1) / b); }
inline s64 CeilDiv(s64 a, s64 b) { return -FloorDiv(-a, b); }

// the x in [x0, x1] with 0 <= r + x * a < size: narrows [x0, x1]
inline void InsideRange(s64 r, s64 a, s64 size, s64& x0, s64& x1)
{
    if (a == 0)
    {
        if (r < 0 || r >= size)
            x1 = x0 - 1;
    }
    else if (a > 0)
    {
        x0 = std::max(x0, CeilDiv(-r, a));
        x1 = std::min(x1, FloorDiv(size - 1 - r, a));
    }
    else
    {
        x0 = std::max(x0, CeilDiv(r - (size - 1), -a));
        x1 = std::min(x1, FloorDiv(r, -a));
    }
}
}

bool VKRenderer2D::ClampedOutside(int bg, int l) const
{
    // 2DResolveFS's ROT_FETCH: texel ((x0 + x * A) >> 8, (y0 + x * C) >> 8)
    // for x in 0..255, nothing outside [0, size) when the BG clamps; the
    // reference and matrix as BuildResolveTable() hands them over. With BG
    // mosaic the texel moves: not judged
    const auto& cfg = LayerConfig.uBGConfig[bg];
    const auto& sl = ScanlineConfig.uScanline[l];
    if (!cfg.Clamp)
        return false;
    if ((sl.MosaicSize[0] > 0) && sl.BGMosaicEnable[bg])
        return false;
    s64 rx, ry, a, c;
    if ((bg >= 2) && (cfg.Type >= 2))
    {
        rx = sl.BGOffset[bg][0];
        ry = sl.BGOffset[bg][1];
        a = sl.BGRotscale[bg - 2][0];
        c = sl.BGRotscale[bg - 2][2];
    }
    else
    {
        rx = (s64)(s32)((u32)sl.BGOffset[bg][0] * 256u);
        ry = (s64)(s32)((u32)sl.BGOffset[bg][1] * 256u);
        a = 256;
        c = 0;
    }
    // (the shader's 32 bit sums must not wrap for the test to be the same)
    if (rx > 0x3FFFFFFF || rx < -0x3FFFFFFF || ry > 0x3FFFFFFF || ry < -0x3FFFFFFF ||
        a > 0x10000 || a < -0x10000 || c > 0x10000 || c < -0x10000)
        return false;
    s64 x0 = 0, x1 = 255;
    InsideRange(rx, a, (s64)(cfg.Size[0] & 0xFFFF) << 8, x0, x1);
    InsideRange(ry, c, (s64)(cfg.Size[1] & 0xFFFF) << 8, x0, x1);
    return x1 < x0;
}

void VKRenderer2D::MarkSpriteLines()
{
    // the rows RenderSprites() draws each sprite's quad over
    memset(SpriteLines, 0, sizeof(SpriteLines));
    for (int i = 0; i < NumSprites; i++)
    {
        const auto& sprite = SpriteConfig.uOAM[i];
        const s32 h = sprite.BoundSize[1];
        for (int k = 0; k < 2; k++)
        {
            const s32 y = k ? (sprite.Position[1] & 0xFF) : sprite.Position[1];
            for (s32 l = std::max(y, 0); l < std::min(y + h, 192); l++)
            {
                SpriteLines[0][l >> 6] |= (u64)1 << (l & 63);
                if (sprite.OBJMode == 1)
                    SpriteLines[1][l >> 6] |= (u64)1 << (l & 63);
            }
        }
    }
}

void VKRenderer2D::MarkCaptureRows(int ystart, int yend)
{
    // what 2DSpriteFS flags as a capture shown 1:1, per row the pass drew
    // (and the pixels of each row such sprites cover, 256 bits)
    u64 cover[192][4];
    bool noalpha[192];
    for (int l = ystart; l < yend; l++)
    {
        OBJRowCapture[l] = 0;
        OBJRowOther[l] = false;
        memset(cover[l], 0, sizeof(cover[l]));
        noalpha[l] = false;
    }
    for (int i = 0; i < NumSprites; i++)
    {
        const auto& sprite = SpriteConfig.uOAM[i];
        if (sprite.Type != 4 || sprite.OBJMode != 3 || sprite.Rotscale != (u32)-1 ||
            sprite.Flip[0] || sprite.Flip[1] || sprite.Mosaic)
        {
            // any other sprite: the rows its box covers (as below, with the
            // wrap at 256)
            const s32 h = sprite.BoundSize[1];
            for (int k = 0; k < 2; k++)
            {
                const s32 y = k ? ((s32)sprite.Position[1] & 0xFF) : (s32)sprite.Position[1];
                for (s32 l = std::max(y, ystart); l < std::min(y + h, yend); l++)
                    OBJRowOther[l] = true;
            }
            continue;
        }
        // 2DSpriteFS: capture pixel = sprite pixel + (offset >> 1, offset >> 9),
        // wrapping at 256 both ways
        const s32 dx = ((s32)(sprite.TileOffset >> 1) - (s32)sprite.Position[0]) & 0xFF;
        const s32 h = sprite.BoundSize[1];
        for (int k = 0; k < 2; k++)
        {
            const s32 y = k ? ((s32)sprite.Position[1] & 0xFF) : (s32)sprite.Position[1];
            const s32 dy = ((s32)(sprite.TileOffset >> 9) - y) & 0xFF;
            const s32 map = (1 << 24) | ((s32)(sprite.TileStride & 0x3) << 16) | (dy << 8) | dx;
            // the screen columns the sprite's box covers (x is -256..255)
            const s32 x0 = std::max((s32)sprite.Position[0], 0);
            const s32 x1 = std::min((s32)sprite.Position[0] + (s32)sprite.Size[0], 256);
            for (s32 l = std::max(y, ystart); l < std::min(y + h, yend); l++)
            {
                if (OBJRowCapture[l] == 0)
                    OBJRowCapture[l] = map;
                else if (OBJRowCapture[l] != map)
                    OBJRowCapture[l] = -1;
                // (where a sprite of alpha 0 is on top, the layer holds no
                // sprite: 2DSpriteFS writes its alpha)
                if (sprite.PalOffset == 0)
                    noalpha[l] = true;
                for (s32 x = x0; x < x1; x++)
                    cover[l][x >> 6] |= (u64)1 << (x & 63);
            }
        }
    }
    for (int l = ystart; l < yend; l++)
        OBJRowCovered[l] = !noalpha[l] && ((cover[l][0] & cover[l][1] & cover[l][2] & cover[l][3]) == ~(u64)0);
}

void VKRenderer2D::SourceTopProgram(int i, u32 srcmask, bool special, u32 prog[3]) const
{
    // 2DCompositorFS's effect selection for the case, rewritten as
    // 2DResolveFS's mode 1/2 program (see there)
    const u32 blend = CompositorConfig.uBlendCnt;
    const bool top2nd = i & 1, win5 = i & 2;
    int effect = 0, eva = 0, evb = 0;
    if (special && top2nd)
    {
        // 3D layer blending with the source's alpha (mode 2)
        effect = 4;
    }
    else if ((blend & srcmask) && win5)
    {
        effect = (int)CompositorConfig.uBlendEffect;
        if (effect == 1)
        {
            if (top2nd)
            {
                eva = (int)CompositorConfig.uBlendCoef[0];
                evb = (int)CompositorConfig.uBlendCoef[1];
            }
            else
                effect = 0;
        }
        else if (effect >= 2)
            eva = (int)CompositorConfig.uBlendCoef[2];
    }
    u32 mode = 1, a = 0, kmul = 0, kadd = 0;
    switch (effect)
    {
    case 4: mode = 2; kmul = 1; break;
    case 1: a = eva; kmul = evb; kadd = 0x8; break;
    case 2: a = 16 - eva; kadd = (0x3F * eva) + 0x8; break;
    case 3: a = 16 - eva; kadd = 0x8; break;
    default: a = 16; break;
    }
    prog[0] = (mode << 18) | (a << 20);
    prog[1] = kmul;
    prog[2] = kadd;
}

bool VKRenderer2D::PlainSourceSection(int src) const
{
    if (PlainCapture == 0 || (src != 2 && src != 3 && src != 4))
        return false;
    // nothing above the source: no other BG is fetched (BuildResolveTable()),
    // so no pixel can have the source as its second layer
    for (int bg = 0; bg < 4; bg++)
    {
        const s32 prio = (s32)CompositorConfig.uBGPrio[bg];
        if (bg != src && prio >= 0 && prio <= 3)
            return false;
    }
    // with the backdrop as the only layer under them, capture sprites blend
    // with their own alpha (2DResolveFS kSprite) only when it is a second
    // target
    if (src == 4 && (CompositorConfig.uBlendCnt & 0x2000))
        return false;
    // every case of the source on top: mode 1, a 16, k = 0 * old top + kadd,
    // and (s * 16 + kadd) >> 4 is s for any kadd below 16 (so is the >> 5 the
    // display capture's form takes, see CaptureProgFS)
    const u32 srcmask = (src == 4) ? 0x10u : (1u << src);
    for (int i = 0; i < 4; i++)
    {
        u32 prog[3];
        SourceTopProgram(i, srcmask, false, prog);
        if (prog[0] != ((1u << 18) | (16u << 20)) || prog[1] != 0 || prog[2] >= 16)
            return false;
    }
    return true;
}

bool VKRenderer2D::PlainSourceLine(int l, int src) const
{
    // no sprite of another kind in the layer's row: for capture sprites one
    // would be a layer of its own, for a capture BG anything in the OBJ layer
    if (src == 4)
        return !OBJRowOther[l];
    return !CompositorConfig.uEnableOBJ || !((OBJRowSprites[0][l >> 6] >> (l & 63)) & 1);
}

bool VKRenderer2D::StraightSourceLine(int l, int src, const sFusedSrc& fs) const
{
    // 2DResolveFS puts the source on top at a DS pixel when its window bit is
    // set there and, for capture sprites, the OBJ layer holds one of them
    // (they show every pixel whose captured texel at the DS pixel's centre is
    // opaque); the subpixels the line reads lie in rows of the capture layer
    // (VKRenderer::CaptureRowOpaque()) whose every texel is opaque
    if (PlainCapture < 2)
        return false;
    const auto& sl = ScanlineConfig.uScanline[l];
    if (src == 4)
    {
        const s32 map = OBJRowCapture[l];
        if (map <= 0 || !OBJRowCovered[l] || (sl.WinRegs & 0x10101010u) != 0x10101010u)
            return false;
        return Parent.CaptureRowOpaque((u32)(map >> 16) & 0x3, (l + ((map >> 8) & 0xFF)) & 0xFF);
    }
    // a capture BG of 256x256 at a valid priority; the line's subpixels lie
    // in BG row y (8.8) and, when y has a fraction, the next one (wrapping)
    const s32 prio = (s32)CompositorConfig.uBGPrio[src];
    const u32 winbit = 0x01010101u << src;
    if (prio < 0 || prio > 3 || fs.S1[0] != 256 || fs.S1[1] != 256 || (sl.WinRegs & winbit) != winbit)
        return false;
    const s32 y = sl.BGOffset[src][1] + 256 * fs.S0[3];
    const int r = (y >> 8) & 0xFF;
    if (!Parent.CaptureRowOpaque((u32)fs.S0[2], r))
        return false;
    return !(y & 0xFF) || Parent.CaptureRowOpaque((u32)fs.S0[2], (r + 1) & 0xFF);
}

bool VKRenderer2D::SpriteSourceRows(int ystart, int yend)
{
    // (rows written by something else since: not known)
    if (!KeepResults || OBJLayerTex.Serial != OBJSerial[0])
        return false;
    bool any = false;
    for (int l = ystart; l < yend; l++)
    {
        const s32 map = OBJRowCapture[l];
        if (map < 0)
            return false;
        if (map == 0)
            continue;
        // a layer this frame's capture writes: the sprite pass saw the old
        // picture, a later reader would see the new one
        if (Parent.FusedCaptureWrites(false, (u32)(map >> 16) & 0x3))
            return false;
        any = true;
    }
    return any;
}

bool VKRenderer2D::ResolveRow(int l, int src, sScanlineConfig::sScanline& row, Image* const* bgtex) const
{
    row = ScanlineConfig.uScanline[l];
    if (!KeepNarrow)
        return true;

    // the BGs whose texels can reach the line's pixels (BuildResolveTable():
    // fetched with a valid priority, not the hi-res source)
    u32 visible = 0;
    for (int bg = 0; bg < 4; bg++)
    {
        const s32 prio = (s32)CompositorConfig.uBGPrio[bg];
        const bool fetched = (prio >= 0) && (prio <= 3) && (bg != src);
        if (fetched && !ClampedOutside(bg, l))
        {
            // (a text layer whose row is empty here puts no pixel on the
            // line: its offsets are still read, but it is never the top layer)
            const int g = TextRowGroup(bg, l, bgtex[bg]);
            if (g < 0 || !((BGLayerEntry[bg]->RowEmpty[g >> 6] >> (g & 63)) & 1))
                visible |= 1u << bg;
            continue;
        }
        // never read (the text offset and the rotscale row of a BG are only
        // used by its fetch, which finds nothing here)
        memset(row.BGOffset[bg], 0, sizeof(row.BGOffset[bg]));
        if (bg >= 2)
            memset(row.BGRotscale[bg - 2], 0, sizeof(row.BGRotscale[bg - 2]));
    }

    // 2DResolveFS reads the coefficients (uCoef, and uSrcTop, which
    // BuildResolveTable() makes from them) where a semi-transparent sprite
    // is on top, or where the colour effect is on and a first target is the
    // top layer: the backdrop, the hi-res source, a sprite, a visible BG
    const bool objon = CompositorConfig.uEnableOBJ != 0;
    const bool anyspr = (OBJRowSprites[0][l >> 6] >> (l & 63)) & 1;
    const bool semispr = (OBJRowSprites[1][l >> 6] >> (l & 63)) & 1;
    if (objon && semispr)
        return true;
    if (CompositorConfig.uBlendEffect == 0)
        return false;
    const u32 first = CompositorConfig.uBlendCnt & 0x3F;
    if (first & 0x20)
        return true;
    if ((src >= 0) && (first & (1u << src)))
        return true;
    if ((first & 0x10) && objon && anyspr)
        return true;
    return (first & visible) != 0;
}

void VKRenderer2D::RenderScreen(int ystart, int yend)
{
    // an empty scissor: GL clears and draws nothing
    if (yend <= ystart)
        return;

    Scheduler& sched = Parent.Sched;

    // fused output: the full resolution compositor output is only made where
    // something reads it (the cases the fused output pass and the fused
    // display capture copy), everything else goes through the DS resolution
    // resolve. capneeds: display capture reads engine A's output on these lines
    const bool fused = Parent.Fused;
    const bool capneeds = fused && Parent.FusedNeedsOutput2D(GPU2D.Num, ystart);

    // Lines that show a constant (master brightness all the way down or up)
    // and that the display capture does not read: nothing reads the section,
    // so nothing of it is drawn. The rows of the resolve images, of the line
    // journal's texture and what is known about them stay as they are.
    if (fused && !capneeds && Parent.FusedEngineBlank(GPU2D.Num))
    {
        for (int l = ystart; l < yend; l++)
        {
            FusedSrc[l] = {};
            FusedSrc[l].S0[0] = -1;
        }
        KeepCount.Blank++;
        return;
    }

    if (ForcedBlank || !UnitEnabled)
    {
        if (fused)
        {
            // a constant colour: the resolve result of a line without hi-res
            // source (6 bit channels; GL's 1.0 reads back as 63, 0 as 0)
            bool white = UnitEnabled || GPU2D.Num;
            u32 c = white ? 63 : 0;
            PassDesc pass;
            pass.Name = "2d-resolve";
            pass.Color[0] = &ResolveTex;
            pass.Color[1] = &ResolveColorTex;
            pass.NumColor = 2;
            pass.Area = {{0, ystart}, {256, (u32)(yend-ystart)}};
            sched.BeginPass(pass);

            VkClearAttachment clr[2] {};
            clr[0].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            clr[0].colorAttachment = 0;
            clr[0].clearValue.color.uint32[0] = c | (c << 6) | (c << 12);
            clr[0].clearValue.color.uint32[1] = 0;
            clr[1].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            clr[1].colorAttachment = 1;
            float fc = (float)(c << 2) / 255.f;
            clr[1].clearValue.color = {{fc, fc, fc, 0.f}};
            VkClearRect rect {pass.Area, 0, 1};
            sched.Rec().ClearAttachments(2, clr, 1, &rect);
            NewResolveVersions(ystart, yend);

            // the capture copies the cleared output: GL's 1.0 is 255 there
            for (int l = ystart; l < yend; l++)
            {
                FusedSrc[l] = {};
                FusedSrc[l].S0[0] = -1;
                FusedSrc[l].S1[3] = capneeds ? 1 : 0;
            }
            if (!capneeds)
                return;
        }

        PassDesc pass;
        pass.Name = "2d-comp";
        pass.Color[0] = &OutputTex;
        pass.NumColor = 1;
        pass.Area = {{0, ystart * ScaleFactor}, {(u32)ScreenW, (u32)((yend-ystart) * ScaleFactor)}};
        sched.BeginPass(pass);

        VkClearAttachment clr {};
        clr.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        clr.colorAttachment = 0;
        if (!UnitEnabled)
        {
            if (GPU2D.Num)
                clr.clearValue.color = {{1, 1, 1, 1}};
            else
                clr.clearValue.color = {{0, 0, 0, 1}};
        }
        else
            clr.clearValue.color = {{1, 1, 1, 1}};

        VkClearRect rect {pass.Area, 0, 1};
        sched.Rec().ClearAttachments( 1, &clr, 1, &rect);
        return;
    }

    // journaled lines: their rows of LineTex first (a section is all
    // journaled or not for a BG)
    const u8 journaled = JournalLine[ystart];
    for (int bg = 2; bg < 4; bg++)
        if (journaled & (1 << bg))
            RenderJournal(bg, ystart, yend);

    // the UBO gets rows ystart..yend of the CPU copy (the only rows the
    // draws below read); every RenderScreen() streams its own
    ScanlineConfigUBO.Tick = 0;

    UpdateCompositorConfig();

    Image* bgtex[4];
    VkSampler bgsampler[4];
    // the BGs whose texture holds palette indices (a prerendered layer or a
    // 256 colour journal; the 3D layer, a direct colour journal and a BG
    // without a texture hold colours)
    u8 indexed = 0;
    for (int i = 0; i < 4; i++)
    {
        if ((i == 0) && (DispCnt & (1<<3)))
            bgtex[i] = Parent.OutputTex3D;
        else if (journaled & (1 << i))
        {
            // a 256 colour journal holds palette indices
            bgtex[i] = &LineTex[i - 2];
            if (*bgtex[i] && (JournalType[i - 2] == 4))
                indexed |= 1 << i;
        }
        else
        {
            bgtex[i] = BGLayerTex[i];
            if (bgtex[i] && *bgtex[i] && IndexedLayer(LayerConfig.uBGConfig[i]))
                indexed |= 1 << i;
        }

        // texture object 0 in GL
        if (!bgtex[i] || !*bgtex[i])
            bgtex[i] = &NullTex;

        VkSamplerAddressMode wrapmode = LayerConfig.uBGConfig[i].Clamp ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER : VK_SAMPLER_ADDRESS_MODE_REPEAT;
        bgsampler[i] = Parent.GetSampler(wrapmode, wrapmode);

        sched.UseSampled(*bgtex[i]);
    }

    sched.UseSampled(OBJLayerTex);
    sched.UseSampled(Parent.CaptureOutput128Tex);
    sched.UseSampled(Parent.CaptureOutput256Tex);
    sched.UseSampled(*MosaicTex);
    sched.UseSampled(PalTex_BG);

    VkDeviceSize uboff[3];
    // the resolve's table (ResolveTable), streamed when the resolve runs
    VkDeviceSize tableoff = 0;
    do
    {
        u64 tick = sched.CurrentTick();
        uboff[0] = StreamUBO(LayerConfigUBO, &LayerConfig, sizeof(LayerConfig));
        uboff[1] = StreamScanlineRows(ystart, yend - ystart);
        uboff[2] = StreamUBO(CompositorConfigUBO, &CompositorConfig, sizeof(CompositorConfig));
        if (tick == sched.CurrentTick()) break;
    }
    while (true);

    // Hybrid compositing: when the engine has a single hi-res layer (3D on
    // BG0 or a hi-res capture bitmap on BG2/BG3), every other layer is
    // constant over a DS pixel. The resolve pass composites at DS resolution
    // and stores, per DS pixel, the result for a transparent source and the
    // blend program for an opaque one; the apply pass runs that program per
    // output pixel on the source subpixel. Two or more hi-res layers need the
    // full per subpixel compositor.
    int numsrc = 0, src = -1;
    if ((DispCnt & (1<<3)) && (LayerEnable & (1<<0)))
    {
        numsrc++;
        src = 0;
    }
    for (int i = 2; i < 4; i++)
    {
        if ((LayerConfig.uBGConfig[i].Type >= 7) && (LayerEnable & (1<<i)))
        {
            numsrc++;
            src = i;
        }
    }

    VkSampler edge = Parent.GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    VkSampler repeat = Parent.GetSampler(VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT);

    // the lines a draw covers: the section, or the part of it the resolve
    // draws again
    int dy0 = ystart, dy1 = yend;
    auto draw = [&](Image& target, int scale, VkPipeline pipeline, VkPipelineLayout layout,
                    const VkDescriptorSetLayout* setlayouts, bool apply, s32 config)
    {
        PassDesc pass;
        pass.Name = (&target == &ResolveTex) ? "2d-resolve" : "2d-comp";
        pass.Color[0] = &target;
        pass.NumColor = 1;
        if (&target == &ResolveTex)
        {
            pass.Color[1] = &ResolveColorTex;
            pass.NumColor = 2;
        }
        pass.Area = {{0, dy0 * scale}, {(u32)(256 * scale), (u32)((dy1-dy0) * scale)}};
        sched.BeginPass(pass);

        Recorder& cmd = sched.Rec();
        SetViewportScissor(cmd, 256 * scale, 192 * scale, pass.Area);

        cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        PushS32(cmd, layout, config | scale);

        // the resolve reads its table at binding 1
        const bool resolve = (&target == &ResolveTex);
        DescriptorCache::Binding b0[3] = {
            UBOBinding(sched.StreamBuffer(), sizeof(sLayerConfig)),
            UBOBinding(sched.StreamBuffer(), resolve ? sizeof(sResolveTable) : sizeof(sScanlineConfig)),
            UBOBinding(sched.StreamBuffer(), sizeof(sCompositorConfig)),
        };
        DescriptorCache::Binding b1[10] = {
            TexBinding(*bgtex[0], bgsampler[0]),
            TexBinding(*bgtex[1], bgsampler[1]),
            TexBinding(*bgtex[2], bgsampler[2]),
            TexBinding(*bgtex[3], bgsampler[3]),
            TexBinding(OBJLayerTex, edge),
            TexBinding(Parent.CaptureOutput128Tex, repeat),
            TexBinding(Parent.CaptureOutput256Tex, repeat),
            TexBinding(*MosaicTex, edge),
            TexBinding(PalTex_BG, edge),
            TexBinding(ResolveTex, edge),
        };
        VkDescriptorSet sets[2] = {
            Parent.Desc.Get(setlayouts[0], b0, 3),
            Parent.Desc.Get(setlayouts[1], b1, apply ? 10 : 9),
        };
        u32 dynoff[3] = {(u32)uboff[0], (u32)(resolve ? tableoff : uboff[1]), (u32)uboff[2]};
        cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, sets, 3, dynoff);

        VkBuffer vb = Parent.StaticVtxBuf.Buf;
        VkDeviceSize vboff = VKRenderer::RectVtxOffset;
        cmd.BindVertexBuffers(0, 1, &vb, &vboff);
        cmd.Draw(2*3, 1, 0, 0);
    };

    static const bool forcefull = getenv("MELONDS_VK_2DFULL") != nullptr;
    // no hi-res layer, but a display capture shown by sprites: the capture
    // is the source (4: the sprite layer's place in the layer masks). Only
    // for lines the fused output pass reads; a display capture of them, or
    // the unfused path, takes the sprites from their layer as before
    if (numsrc == 0 && SpriteSource && fused && !capneeds && !forcefull && CompositorConfig.uEnableOBJ &&
        SpriteSourceRows(ystart, yend))
    {
        src = 4;
        KeepCount.SpriteSrc++;
    }
    if (numsrc > 1 || forcefull)
    {
        // exactly two sources have a resolve of their own; the composed
        // image is read by the same passes either way
        if ((numsrc == 2) && DualSources && !forcefull)
        {
            RenderDual(ystart, yend, bgtex, bgsampler, indexed);
            KeepCount.DualDrawn++;
        }
        else
        {
            draw(OutputTex, ScaleFactor, CompositorPipeline, CompositorLayout, CompositorSetLayout, false,
                 (s32)indexed << 16);
            KeepCount.FullDrawn++;
        }
        if (fused)
        {
            for (int l = ystart; l < yend; l++)
            {
                FusedSrc[l] = {};
                FusedSrc[l].S0[0] = 4;
            }
        }
        return;
    }

    s32 config = (src + 1) << 8;

    // the resolve result of these lines may be in ResolveTex already
    bool keep = false;
    s32 keyidx = -1;
    // the lines' rows as the resolve reads them, and whether the blend
    // coefficients can matter on each
    sScanlineConfig::sScanline* rows = ResolveRowScratch.get();
    bool rowrel[192];
    if (KeepResults)
    {
        sResolveKey key;
        memset(&key, 0, sizeof(key));
        key.Layer = LayerConfig;
        key.Comp = CompositorConfig;
        // (compared per line, where they can matter)
        if (KeepNarrow)
            key.Comp.uBlendCoef[0] = key.Comp.uBlendCoef[1] = key.Comp.uBlendCoef[2] = 0;
        for (int l = ystart; l < yend; l++)
            rowrel[l] = ResolveRow(l, src, rows[l], bgtex);
        for (int i = 0; i < 4; i++)
        {
            // the resolve never reads the hi-res source layer
            if (i == src)
                continue;
            key.BGImg[i] = bgtex[i]->Img;
            key.BGSampler[i] = bgsampler[i];
        }
        key.OBJImg = OBJLayerTex.Img;
        // (the layers' contents: per line, LineStamp())
        sLineStamp* const stamps = LineStampScratch;
        for (int l = ystart; l < yend; l++)
            stamps[l] = LineStamp(l, src, bgtex);
        key.MosaicImg = MosaicTex->Img;
        key.MosaicSerial = MosaicTex->Serial;
        if (indexed)
        {
            key.PalImg = PalTex_BG.Img;
            key.PalSerial = PalTex_BG.Serial;
        }
        key.Config = config | ((s32)indexed << 16);

        if (ResolveTex.Serial != ResolveSerial[0] || ResolveColorTex.Serial != ResolveSerial[1])
        {
            // written by something else: no row is known
            ResolveKeys.clear();
            for (s32& k : ResolveLineKey)
                k = -1;
        }
        for (size_t i = 0; i < ResolveKeys.size(); i++)
        {
            if (memcmp(&ResolveKeys[i], &key, sizeof(key)) == 0)
            {
                keyidx = (s32)i;
                break;
            }
        }
        // the row of the resolve images holds the line as it would be drawn now
        auto lineKept = [&](int l)
        {
            return (ResolveLineKey[l] == keyidx) &&
                   (memcmp(&ResolveLineStamp[l], &stamps[l], sizeof(sLineStamp)) == 0) &&
                   (memcmp(&ResolveLineRow[l], &rows[l], sizeof(ResolveLineRow[l])) == 0) &&
                   (!KeepNarrow || (!rowrel[l] && !ResolveLineRel[l]) ||
                    memcmp(ResolveLineCoef[l], CompositorConfig.uBlendCoef, sizeof(ResolveLineCoef[l])) == 0);
        };
        bool anykept = false;
        if (keyidx >= 0)
        {
            keep = true;
            for (int l = ystart; l < yend; l++)
            {
                const bool k = lineKept(l);
                keep = keep && k;
                anykept = anykept || k;
            }
        }
        else
        {
            if (ResolveKeys.size() >= 64)
            {
                // only the keys lines still refer to
                std::vector<sResolveKey> used;
                std::vector<s32> remap(ResolveKeys.size(), -1);
                for (s32& k : ResolveLineKey)
                {
                    if (k < 0)
                        continue;
                    if (remap[k] < 0)
                    {
                        remap[k] = (s32)used.size();
                        used.push_back(ResolveKeys[k]);
                    }
                    k = remap[k];
                }
                ResolveKeys.swap(used);
            }
            keyidx = (s32)ResolveKeys.size();
            ResolveKeys.push_back(key);
        }

        // (a frame that keeps some of its lines is the same setup as the
        // last one: it stays in this pair)
        // A frame resolved in chunks (the lines drawn and submitted while the
        // frame is emulated, VKRenderer's ChunkLines) is judged at its first
        // chunk, when no line of the current pair serves it: if the pair
        // made before holds a whole frame of this setup, the pairs trade
        // places and every line that did not change since is kept from it
        // (each compared as a kept line of the current pair, lineKept(): this
        // chunk's now, the others in their own chunks); if not, and the
        // current pair holds a whole frame of another setup, that frame
        // becomes the one made before. A frame of the same setup whose lines
        // changed draws them into the current pair as before. Solatorobo's
        // deck shows its sub screen's BG0 and BG1 in turn, frame after frame,
        // and drew that screen's whole resolve every frame
        // (MELONDS_VK_RESOLVEALTCHUNK=0: whole frames only, as before)
        const bool wholeframe = ystart == 0 && yend == 192;
        if (!keep && ystart == 0 && (wholeframe || ChunkAlt) && !NoResolveAlt && !(KeepNarrow && anykept))
        {
            const bool altkey = ResolveAltValid &&
                ResolveTexAlt.Serial == ResolveAltSerial[0] && ResolveColorTexAlt.Serial == ResolveAltSerial[1] &&
                memcmp(&ResolveAltKey, &key, sizeof(key)) == 0;
            if (wholeframe)
            {
                bool hit = altkey &&
                    memcmp(ResolveAltStamp, stamps, sizeof(ResolveAltStamp)) == 0 &&
                    memcmp(ResolveAltRow, rows, sizeof(ResolveAltRow)) == 0;
                // (the blend coefficients too, where they can matter)
                for (int l = 0; l < 192 && hit && KeepNarrow; l++)
                    hit = (!rowrel[l] && !ResolveAltRel[l]) ||
                          memcmp(ResolveAltCoef[l], CompositorConfig.uBlendCoef, sizeof(ResolveAltCoef[l])) == 0;
                SwapResolveSlots(hit, keyidx);
                keep = hit;
            }
            else if (altkey)
            {
                SwapResolveSlots(true, keyidx);
                keep = true;
                for (int l = ystart; l < yend; l++)
                    keep = keep && lineKept(l);
            }
            else if (ResolveWholeOtherKey(keyidx))
                SwapResolveSlots(false, keyidx);
        }

        // only the lines from the first to the last that is not kept are
        // drawn again
        if (!keep && KeepNarrow)
        {
            while (dy0 < dy1 && lineKept(dy0))
                dy0++;
            while (dy1 > dy0 && lineKept(dy1 - 1))
                dy1--;
        }
    }

    if (keep)
        KeepCount.ResolveKept++;
    if (!keep)
    {
        const int variant = BuildResolveTable(dy0, dy1, src, bgtex, indexed);
        do
        {
            // the header and these lines (the only ones read); a new
            // submission streams the other UBOs again too
            u64 tick = sched.CurrentTick();
            StreamAlloc a = sched.Stream(sizeof(sResolveTable), Parent.Ctx.Props.limits.minUniformBufferOffsetAlignment);
            const size_t head = offsetof(sResolveTable, Line);
            const size_t row = sizeof(ResolveTable.Line[0]) * 6;
            memcpy(a.Ptr, &ResolveTable, head);
            memcpy((u8*)a.Ptr + head + (dy0 * row), &ResolveTable.Line[dy0 * 6], (dy1 - dy0) * row);
            tableoff = a.Offset;
            uboff[0] = StreamUBO(LayerConfigUBO, &LayerConfig, sizeof(LayerConfig));
            uboff[1] = StreamScanlineRows(ystart, yend - ystart);
            uboff[2] = StreamUBO(CompositorConfigUBO, &CompositorConfig, sizeof(CompositorConfig));
            if (tick == sched.CurrentTick()) break;
        }
        while (true);

        if ((dy1 - dy0) < ResolveCSLines)
        {
            // a compute dispatch, one invocation per DS pixel of these lines:
            // no render pass of its own
            sched.EndPass();
            const VkPipelineStageFlags2 cs = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            for (int i = 0; i < 4; i++)
                sched.UseSampled(*bgtex[i], cs);
            sched.UseSampled(OBJLayerTex, cs);
            sched.UseSampled(*MosaicTex, cs);
            sched.UseSampled(PalTex_BG, cs);
            sched.UseStorage(ResolveTex, true, cs);
            sched.UseStorage(ResolveColorTex, true, cs);

            Recorder& cmd = sched.Rec();
            cmd.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, ResolveCSPipelines[variant]);
            const s32 first = dy0;
            cmd.PushConstants(ResolveCSLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(s32), &first);
            DescriptorCache::Binding b0[1] = {UBOBinding(sched.StreamBuffer(), sizeof(sResolveTable))};
            DescriptorCache::Binding b1[9] = {
                TexBinding(*bgtex[0], bgsampler[0]),
                TexBinding(*bgtex[1], bgsampler[1]),
                TexBinding(*bgtex[2], bgsampler[2]),
                TexBinding(*bgtex[3], bgsampler[3]),
                TexBinding(OBJLayerTex, edge),
                TexBinding(*MosaicTex, edge),
                StorageBinding(ResolveTex),
                StorageBinding(ResolveColorTex),
                TexBinding(PalTex_BG, edge),
            };
            VkDescriptorSet sets[2] = {
                Parent.Desc.Get(ResolveCSSetLayout[0], b0, 1),
                Parent.Desc.Get(ResolveCSSetLayout[1], b1, 9),
            };
            u32 dynoff[1] = {(u32)tableoff};
            cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, ResolveCSLayout, 0, 2, sets, 1, dynoff);
            sched.ProfileCopy("2d-resolve-cs", false);
            cmd.Dispatch(256 / 64, (u32)(dy1 - dy0), 1);
            sched.ProfileCopy("2d-resolve-cs", true);
        }
        else
            draw(ResolveTex, 1, ResolvePipelines[variant], CompositorLayout, CompositorSetLayout, false, config);
        NewResolveVersions(dy0, dy1);
        KeepCount.ResolveDrawn++;
        KeepCount.ResolveLines += (u64)(dy1 - dy0);
        if (KeepResults)
        {
            for (int l = dy0; l < dy1; l++)
            {
                ResolveLineKey[l] = keyidx;
                ResolveLineStamp[l] = LineStampScratch[l];
                ResolveLineRow[l] = rows[l];
                ResolveLineRel[l] = rowrel[l];
                for (int c = 0; c < 3; c++)
                    ResolveLineCoef[l][c] = CompositorConfig.uBlendCoef[c];
            }
            ResolveSerial[0] = ResolveTex.Serial;
            ResolveSerial[1] = ResolveColorTex.Serial;
        }
    }
    dy0 = ystart;
    dy1 = yend;

    // the fused display capture computes lines without a hi-res source or
    // with the 3D layer itself, a capture BG source is sampled from the output
    bool apply = !fused || (capneeds && ((src >= 2) || !Parent.CapFused));
    if (fused)
    {
        sFusedSrc fs {};
        fs.S0[0] = src;
        const bool plain = PlainSourceSection(src);
        if (plain)
            KeepCount.PlainSrc++;
        if (src == 4)
        {
            // per line: the capture layer and where the screen lies in it;
            // a line without such a sprite has no program that reads it
            for (int l = ystart; l < yend; l++)
            {
                const s32 map = std::max(OBJRowCapture[l], 0);
                fs.S0[0] = 5;
                fs.S0[1] = 8;
                fs.S0[2] = (map >> 16) & 0x3;
                fs.S0[3] = (map >> 8) & 0xFF;
                fs.S1[0] = 256;
                fs.S1[1] = 256;
                fs.SprX = map & 0xFF;
                fs.Plain = 0;
                if (plain && PlainSourceLine(l, src))
                    fs.Plain = StraightSourceLine(l, src, fs) ? 2 : 1;
                FusedSrc[l] = fs;
            }
            return;
        }
        if (src >= 0)
        {
            const auto& cfg = LayerConfig.uBGConfig[src];
            fs.S0[1] = (s32)cfg.Type;
            fs.S0[2] = (s32)cfg.TileOffset;
            fs.S0[3] = (s32)cfg.MapOffset;
            fs.S1[0] = (s32)cfg.Size[0];
            fs.S1[1] = (s32)cfg.Size[1];
            fs.S1[2] = cfg.Clamp ? 1 : 0;

            // a capture source that a capture of this frame writes: the
            // fused pass would see the new contents, the GL renderer samples
            // the layer now. Composite at full resolution now instead.
            if ((src >= 2) && Parent.FusedCaptureWrites(cfg.Type == 7, cfg.TileOffset))
            {
                fs.S0[0] = 4;
                apply = true;
            }
        }
        for (int l = ystart; l < yend; l++)
        {
            fs.Plain = 0;
            if (plain && fs.S0[0] == src && PlainSourceLine(l, src))
                fs.Plain = StraightSourceLine(l, src, fs) ? 2 : 1;
            FusedSrc[l] = fs;
        }
    }

    if (!apply)
        return;
    sched.UseSampled(ResolveTex);
    draw(OutputTex, ScaleFactor, CompositorApplyPipeline, CompositorApplyLayout, CompositorApplySetLayout, true, config);
}

void VKRenderer2D::RenderDual(int ystart, int yend, Image* const* bgtex, const VkSampler* bgsampler, u8 indexed)
{
    // Two hi-res sources A and B (the 3D layer and a capture BG, or the two
    // capture BGs). Every other layer is constant over a DS pixel, so what a
    // subpixel shows depends on the two source subpixels only:
    // - neither opaque: the fixed layers' result;
    // - one opaque: the single source program of that source (RenderScreen());
    // - both opaque: the upper one hides the lower one from the top two
    //   layers unless both lie above every fixed layer, so it is the upper
    //   one's program again, or the two subpixels composed as top and second
    //   layer (2DCompositorFS DualTop(), flagged per DS pixel by the resolve).
    // A source its window hides at a pixel has no program there and counts
    // as transparent.
    Scheduler& sched = Parent.Sched;

    int srca = -1, srcb = -1;
    if ((DispCnt & (1<<3)) && (LayerEnable & (1<<0)))
        srca = 0;
    for (int i = 2; i < 4; i++)
    {
        if ((LayerConfig.uBGConfig[i].Type >= 7) && (LayerEnable & (1<<i)))
        {
            if (srca < 0)
                srca = i;
            else
                srcb = i;
        }
    }

    // the table as for source A alone, with B's source entries next to A's
    // and B taken out of the fixed layers as well
    sResolveTable& t = ResolveTable;
    BuildResolveTable(ystart, yend, srcb, bgtex, indexed);
    memcpy(t.Src2, t.Src, sizeof(t.Src2));
    memcpy(t.SrcTop2, t.SrcTop, sizeof(t.SrcTop2));
    BuildResolveTable(ystart, yend, srca, bgtex, indexed);
    t.Flags[0] &= ~(0x11101u << srcb);

    // stack positions are distinct; a source that never lands (-100) has no
    // program anywhere and the order does not matter
    const bool afirst = t.Src[0] > t.Src2[0];

    VkDeviceSize uboff[3], tableoff;
    do
    {
        // the header, these lines (the only ones read) and the second source
        u64 tick = sched.CurrentTick();
        StreamAlloc a = sched.Stream(sizeof(sResolveTable), Parent.Ctx.Props.limits.minUniformBufferOffsetAlignment);
        const size_t head = offsetof(sResolveTable, Line);
        const size_t row = sizeof(t.Line[0]) * 6;
        const size_t tail = offsetof(sResolveTable, Src2);
        memcpy(a.Ptr, &t, head);
        memcpy((u8*)a.Ptr + head + (ystart * row), &t.Line[ystart * 6], (yend - ystart) * row);
        memcpy((u8*)a.Ptr + tail, t.Src2, sizeof(sResolveTable) - tail);
        tableoff = a.Offset;
        uboff[0] = StreamUBO(LayerConfigUBO, &LayerConfig, sizeof(LayerConfig));
        uboff[1] = StreamScanlineRows(ystart, yend - ystart);
        uboff[2] = StreamUBO(CompositorConfigUBO, &CompositorConfig, sizeof(CompositorConfig));
        if (tick == sched.CurrentTick()) break;
    }
    while (true);

    VkSampler edge = Parent.GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    VkSampler repeat = Parent.GetSampler(VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT);

    // the capture image of BG2 and of BG3, as 2DCompositorFS chooses by type
    Image* captex[2];
    for (int i = 0; i < 2; i++)
        captex[i] = (LayerConfig.uBGConfig[2 + i].Type == 7) ? &Parent.CaptureOutput128Tex : &Parent.CaptureOutput256Tex;

    for (int step = 0; step < 2; step++)
    {
        const bool resolve = (step == 0);
        const int scale = resolve ? 1 : ScaleFactor;
        if (!resolve)
            sched.UseSampled(DualTex);

        PassDesc pass;
        pass.Name = resolve ? "2d-dual-resolve" : "2d-comp";
        pass.Color[0] = resolve ? &DualTex : &OutputTex;
        pass.NumColor = 1;
        pass.Area = {{0, ystart * scale}, {(u32)(256 * scale), (u32)((yend-ystart) * scale)}};
        sched.BeginPass(pass);

        Recorder& cmd = sched.Rec();
        SetViewportScissor(cmd, 256 * scale, 192 * scale, pass.Area);

        const VkPipelineLayout layout = resolve ? CompositorLayout : DualApplyLayout;
        const VkDescriptorSetLayout* setlayouts = resolve ? CompositorSetLayout : CompositorApplySetLayout;
        // the apply variant: (pair << 1) | the first source is the upper one
        const int pairv = (((srca == 2) ? 2 : (srcb - 2)) << 1) | (afirst ? 1 : 0);
        cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, resolve ? DualResolvePipeline : DualApplyPipeline[pairv]);
        if (resolve)
            PushS32(cmd, layout, scale);

        DescriptorCache::Binding b0[3] = {
            UBOBinding(sched.StreamBuffer(), sizeof(sLayerConfig)),
            UBOBinding(sched.StreamBuffer(), resolve ? sizeof(sResolveTable) : sizeof(sScanlineConfig)),
            UBOBinding(sched.StreamBuffer(), sizeof(sCompositorConfig)),
        };
        DescriptorCache::Binding b1[10] = {
            TexBinding(*bgtex[0], bgsampler[0]),
            TexBinding(*bgtex[1], bgsampler[1]),
            TexBinding(*bgtex[2], bgsampler[2]),
            TexBinding(*bgtex[3], bgsampler[3]),
            TexBinding(OBJLayerTex, edge),
            TexBinding(*captex[0], repeat),
            TexBinding(*captex[1], repeat),
            TexBinding(*MosaicTex, edge),
            TexBinding(PalTex_BG, edge),
            TexBinding(DualTex, edge),
        };
        VkDescriptorSet sets[2] = {
            Parent.Desc.Get(setlayouts[0], b0, 3),
            Parent.Desc.Get(setlayouts[1], b1, resolve ? 9 : 10),
        };
        u32 dynoff[3] = {(u32)uboff[0], (u32)(resolve ? tableoff : uboff[1]), (u32)uboff[2]};
        cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, sets, 3, dynoff);

        VkBuffer vb = Parent.StaticVtxBuf.Buf;
        VkDeviceSize vboff = VKRenderer::RectVtxOffset;
        cmd.BindVertexBuffers(0, 1, &vb, &vboff);
        if (resolve)
        {
            cmd.Draw(2*3, 1, 0, 0);
            continue;
        }

        // One draw of the same rectangle per line, cut to the line's rows:
        // the line's values reach the shader as push constants instead of
        // loads from ubScanlineConfig indexed by the pixel's line (with the
        // per pair pipelines the pass went from 9.3 to 6.5 ms on the RG DS).
        // Same rectangle, so every pixel gets the coordinates it got
        for (int l = ystart; l < yend; l++)
        {
            const auto& sl = ScanlineConfig.uScanline[l];
            sDualLine pc;
            pc.Config = scale;
            pc.Misc = sl.MosaicSize[0] << 4;
            for (int bg = 0; bg < 4; bg++)
            {
                if (sl.BGMosaicEnable[bg])
                    pc.Misc |= 1 << bg;
                pc.Offset[bg][0] = sl.BGOffset[bg][0];
                pc.Offset[bg][1] = sl.BGOffset[bg][1];
            }
            pc.Pad[0] = pc.Pad[1] = 0;
            memcpy(pc.Rot, sl.BGRotscale, sizeof(pc.Rot));
            cmd.PushConstants(layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
            const VkRect2D row {{0, l * scale}, {(u32)(256 * scale), (u32)scale}};
            cmd.SetScissor(0, 1, &row);
            cmd.Draw(2*3, 1, 0, 0);
        }
    }
}

void VKRenderer2D::DrawSprites(u32 line)
{
    u32 oammask = 1 << GPU2D.Num;
    bool dirty = false;
    bool screenon = IsScreenOn();

    SpriteScanlineConfig.uMosaicLine[line] = GPU2D.OBJMosaicLine;

    u32 dispcnt_diff = GPU2D.DispCnt ^ SpriteDispCnt;
    SpriteDispCnt = GPU2D.DispCnt; // TODO CHECKME might not be right to do it here
    if (dispcnt_diff & 0x80F000F0)
    {
        dirty = true;
        SpriteDirtyOther = true;
    }

    static_assert(VRAMDirtyGranularity == 512);
    NonStupidBitField<512> objDirty;

    // an OBJ VRAM set with nothing in it derives to no dirty block (and the OBJ
    // copy, once filled, has nothing to compare)
    static const bool idleLines = !(getenv("MELONDS_VK_IDLELINE") && getenv("MELONDS_VK_IDLELINE")[0] == '0');
    const bool objUnchanged = idleLines && screenon && (!OBJVRAMCopy || OBJVRAMCopyValid) &&
        (GPU2D.Num ? GPU.VRAMDirty_BOBJ.Unchanged(GPU) : GPU.VRAMDirty_AOBJ.Unchanged(GPU));

    if (screenon && !objUnchanged)
    {
        if (GPU2D.Num == 0)
        {
            objDirty = GPU.VRAMDirty_AOBJ.DeriveState(GPU.VRAMMap_AOBJ, GPU);
            GPU.MakeVRAMFlat_AOBJCoherent(objDirty);
            DropUnchangedOBJBlocks(objDirty.Data, 512);
        }
        else
        {
            auto _objDirty = GPU.VRAMDirty_BOBJ.DeriveState(GPU.VRAMMap_BOBJ, GPU);
            GPU.MakeVRAMFlat_BOBJCoherent(_objDirty);
            DropUnchangedOBJBlocks(_objDirty.Data, 256);
            memcpy(objDirty.Data, _objDirty.Data, 256>>3);
        }
    }

    // uploaded right before the next sprite prerender (FlushOBJUpload())
    int texlen = (GPU2D.Num ? 256 : 512) >> 6;
    for (int i = 0; i < texlen; i++)
    {
        if (objDirty.Data[i])
            dirty = true;
        PendingOBJUpload.Data[i] |= objDirty.Data[i];
        SpriteVRAMChanged.Data[i] |= objDirty.Data[i];
    }

    if ((GPU.OAMDirty & oammask) || SpriteConfigDirty)
    {
        // OAM written with the bytes the copy holds (games write the whole
        // table every frame of their own, mostly unchanged): the copy is the
        // one the last prerender had, and the prerender check in
        // UpdateAndRender() decides from the palettes, the build inputs and
        // the sprite VRAM whether anything is drawn again
        const bool same = KeepOBJ && !SpriteConfigDirty &&
                          memcmp(OAM, &GPU.OAM[GPU2D.Num ? 0x400 : 0], 0x400) == 0;
        GPU.OAMDirty &= ~oammask;
        dirty = true;
        if (same)
            KeepCount.OAMSame++;
        else
        {
            memcpy(OAM, &GPU.OAM[GPU2D.Num ? 0x400 : 0], 0x400);
            SpriteBuildInputsValid = false;
            SpriteConfigDirty = false;
            SpriteDirtyOther = true;
        }
    }

    // DrawScanline() for the next scanline will be called after this
    // so it will be able to do the actual sprite rendering
    if (dirty)
        SpriteDirty = true;
}

}
