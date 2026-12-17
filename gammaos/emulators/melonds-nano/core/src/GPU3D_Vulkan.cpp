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

#include "GPU3D_Vulkan.h"

#include <cstddef>
#include <type_traits>
#include "GPU_Vulkan.h"

#include <algorithm>
#include <chrono>
#include <unordered_map>
#include <sched.h>
#include <math.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "NDS.h"
#include "GPU.h"
#include "Platform.h"

namespace melonDS
{

using namespace Vulkan;
using Platform::Log;
using Platform::LogLevel;

static const u32 k3DClearVS_spv[] =
#include "Vulkan_shaders/3DClearVS.spv.inc"
;
static const u32 k3DClearFS_spv[] =
#include "Vulkan_shaders/3DClearFS.spv.inc"
;
static const u32 k3DClearBitmapVS_spv[] =
#include "Vulkan_shaders/3DClearBitmapVS.spv.inc"
;
static const u32 k3DClearBitmapFS_spv[] =
#include "Vulkan_shaders/3DClearBitmapFS.spv.inc"
;
static const u32 k3DRenderVS_spv[] =
#include "Vulkan_shaders/3DRenderVS.spv.inc"
;
static const u32 k3DRenderFS_spv[] =
#include "Vulkan_shaders/3DRenderFS.spv.inc"
;
static const u32 k3DRenderVS_W_spv[] =
#include "Vulkan_shaders/3DRenderVS_W.spv.inc"
;
static const u32 k3DRenderFS_W_spv[] =
#include "Vulkan_shaders/3DRenderFS_W.spv.inc"
;
static const u32 k3DRenderVS_WR_spv[] =
#include "Vulkan_shaders/3DRenderVS_WR.spv.inc"
;
static const u32 k3DClearVS_WR_spv[] =
#include "Vulkan_shaders/3DClearVS_WR.spv.inc"
;
static const u32 k3DClearBitmapFS_WR_spv[] =
#include "Vulkan_shaders/3DClearBitmapFS_WR.spv.inc"
;
static const u32 k3DFinalPassVS_spv[] =
#include "Vulkan_shaders/3DFinalPassVS.spv.inc"
;
static const u32 k3DEdgeBlockFS_spv[] =
#include "Vulkan_shaders/3DEdgeBlockFS.spv.inc"
;
static const u32 k3DEdgeTileVS_spv[] =
#include "Vulkan_shaders/3DEdgeTileVS.spv.inc"
;
static const u32 k3DFogTileVS_spv[] =
#include "Vulkan_shaders/3DFogTileVS.spv.inc"
;
static const u32 k3DFinalPassEdgeFS_spv[] =
#include "Vulkan_shaders/3DFinalPassEdgeFS.spv.inc"
;
static const u32 k3DFinalPassFogFS_spv[] =
#include "Vulkan_shaders/3DFinalPassFogFS.spv.inc"
;
static const u32 k3DRenderFS_WA_spv[] =
#include "Vulkan_shaders/3DRenderFS_WA.spv.inc"
;
static const u32 k3DRenderVS_O_spv[] =
#include "Vulkan_shaders/3DRenderVS_O.spv.inc"
;
static const u32 k3DRenderFS_O_spv[] =
#include "Vulkan_shaders/3DRenderFS_O.spv.inc"
;
static const u32 k3DRenderVS_W_O_spv[] =
#include "Vulkan_shaders/3DRenderVS_W_O.spv.inc"
;
static const u32 k3DRenderFS_W_O_spv[] =
#include "Vulkan_shaders/3DRenderFS_W_O.spv.inc"
;
static const u32 k3DRenderVS_WR_O_spv[] =
#include "Vulkan_shaders/3DRenderVS_WR_O.spv.inc"
;
static const u32 k3DRenderVS_M_spv[] =
#include "Vulkan_shaders/3DRenderVS_M.spv.inc"
;
static const u32 k3DRenderVS_W_M_spv[] =
#include "Vulkan_shaders/3DRenderVS_W_M.spv.inc"
;
static const u32 k3DRenderVS_WR_M_spv[] =
#include "Vulkan_shaders/3DRenderVS_WR_M.spv.inc"
;
static const u32 k3DRenderVS_O_M_spv[] =
#include "Vulkan_shaders/3DRenderVS_O_M.spv.inc"
;
static const u32 k3DRenderVS_W_O_M_spv[] =
#include "Vulkan_shaders/3DRenderVS_W_O_M.spv.inc"
;
static const u32 k3DRenderVS_WR_O_M_spv[] =
#include "Vulkan_shaders/3DRenderVS_WR_O_M.spv.inc"
;
static const u32 k3DEdgeBlockFS_O_spv[] =
#include "Vulkan_shaders/3DEdgeBlockFS_O.spv.inc"
;
static const u32 k3DFinalPassEdgeFS_O_spv[] =
#include "Vulkan_shaders/3DFinalPassEdgeFS_O.spv.inc"
;
static const u32 k3DEdgeBlockFS_U_spv[] =
#include "Vulkan_shaders/3DEdgeBlockFS_U.spv.inc"
;
static const u32 k3DEdgeBlockFS_UO_spv[] =
#include "Vulkan_shaders/3DEdgeBlockFS_UO.spv.inc"
;
static const u32 k3DEdgeBlockFS_N_spv[] =
#include "Vulkan_shaders/3DEdgeBlockFS_N.spv.inc"
;
static const u32 k3DEdgeBlockFS_NO_spv[] =
#include "Vulkan_shaders/3DEdgeBlockFS_NO.spv.inc"
;
static const u32 k3DEdgeTileVS_U_spv[] =
#include "Vulkan_shaders/3DEdgeTileVS_U.spv.inc"
;
static const u32 k3DFinalPassEdgeFS_U_spv[] =
#include "Vulkan_shaders/3DFinalPassEdgeFS_U.spv.inc"
;
static const u32 k3DFinalPassEdgeFS_UO_spv[] =
#include "Vulkan_shaders/3DFinalPassEdgeFS_UO.spv.inc"
;
static const u32 k3DClearFS_WA_spv[] =
#include "Vulkan_shaders/3DClearFS_WA.spv.inc"
;
static const u32 k3DClearBitmapFS_WA_spv[] =
#include "Vulkan_shaders/3DClearBitmapFS_WA.spv.inc"
;
static const u32 k3DFinalPassFogFS_WA_spv[] =
#include "Vulkan_shaders/3DFinalPassFogFS_WA.spv.inc"
;

// same as the GL clear vertex buffer: two triangles covering the viewport
static const float kClearVtx[6*2] =
{
    -1.0, -1.0,
    1.0, 1.0,
    -1.0, 1.0,

    -1.0, -1.0,
    1.0, -1.0,
    1.0, 1.0
};

static VkDescriptorSetLayout CreateSetLayout(Context& ctx, VkDescriptorType type, u32 count, VkShaderStageFlags stages)
{
    VkDescriptorSetLayoutBinding bindings[4] {};
    for (u32 i = 0; i < count; i++)
    {
        bindings[i].binding = i;
        bindings[i].descriptorType = type;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = stages;
    }

    VkDescriptorSetLayoutCreateInfo info {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.bindingCount = count;
    info.pBindings = count ? bindings : nullptr;

    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    if (vkCreateDescriptorSetLayout(ctx.Device, &info, nullptr, &layout) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return layout;
}

static VkPipelineLayout CreateLayout(Context& ctx, const VkDescriptorSetLayout* sets, u32 numsets, u32 pcsize)
{
    VkPushConstantRange pc {};
    pc.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pc.offset = 0;
    pc.size = pcsize;

    VkPipelineLayoutCreateInfo info {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    info.setLayoutCount = numsets;
    info.pSetLayouts = numsets ? sets : nullptr;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &pc;

    VkPipelineLayout layout = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(ctx.Device, &info, nullptr, &layout) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return layout;
}

static DescriptorCache::Binding ImageBinding(VkImageView view, VkSampler sampler)
{
    return {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, view, sampler, VK_NULL_HANDLE, 0};
}

static VkSamplerAddressMode WrapMode(bool repeat, bool mirror)
{
    if (repeat)
        return mirror ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
}

VKRenderer3D::VKRenderer3D(melonDS::GPU3D& gpu3D, VKRenderer& parent) :
    Renderer3D(gpu3D), Parent(parent), TexLoader(parent), Texcache(gpu3D.GPU, TexLoader)
{
    ClearBitmap[0] = new u32[256*256];
    ClearBitmap[1] = new u32[256*256];

    ScaleFactor = 0;
    BetterPolygons = false;

    // VKRenderer3D::Init() will be used to actually initialize the renderer;
    // DestroyAll() skips null handles, so the destructor can clean up a
    // half initialized renderer.
}

bool VKRenderer3D::CreateLayouts()
{
    Context& ctx = Parent.Ctx;

    UBOSetLayout = CreateSetLayout(ctx, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
                                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
    EmptySetLayout = CreateSetLayout(ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 0, 0);
    RenderTexSetLayout = CreateSetLayout(ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3, VK_SHADER_STAGE_FRAGMENT_BIT);
    TwoTexSetLayout = CreateSetLayout(ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2, VK_SHADER_STAGE_FRAGMENT_BIT);
    if (!UBOSetLayout || !EmptySetLayout || !RenderTexSetLayout || !TwoTexSetLayout)
        return false;

    ClearPlainLayout = CreateLayout(ctx, nullptr, 0, PushConstantSize);

    VkDescriptorSetLayout bitmapsets[2] = {EmptySetLayout, TwoTexSetLayout};
    ClearBitmapLayout = CreateLayout(ctx, bitmapsets, 2, PushConstantSize);

    VkDescriptorSetLayout rendersets[2] = {UBOSetLayout, RenderTexSetLayout};
    RenderLayout = CreateLayout(ctx, rendersets, 2, PushConstantSize);

    VkDescriptorSetLayout fpsets[2] = {UBOSetLayout, TwoTexSetLayout};
    FinalPassLayout = CreateLayout(ctx, fpsets, 2, PushConstantSize);

    TileMaskSetLayout = CreateSetLayout(ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT);
    if (!TileMaskSetLayout)
        return false;
    VkDescriptorSetLayout tilesets[3] = {UBOSetLayout, TwoTexSetLayout, TileMaskSetLayout};
    EdgeTileLayout = CreateLayout(ctx, tilesets, 3, PushConstantSize);

    // (the block image of the mix, which the fragment shader reads as well)
    TileMixSetLayout = CreateSetLayout(ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
    if (!TileMixSetLayout)
        return false;
    VkDescriptorSetLayout mixsets[3] = {UBOSetLayout, TwoTexSetLayout, TileMixSetLayout};
    EdgeTileMixLayout = CreateLayout(ctx, mixsets, 3, PushConstantSize);
    if (!EdgeTileMixLayout)
        return false;

    return ClearPlainLayout && ClearBitmapLayout && RenderLayout && FinalPassLayout && EdgeTileLayout;
}

u32 VKRenderer3D::RenderPipelineKey(int wbuffer, int lines, bool blend, int blendfunc, bool mask0, u8 mask1, bool coloronly, bool wattr, bool packed)
{
    // the blend function only matters with blending enabled
    if (!blend) blendfunc = 0;
    // without the attribute attachment there is nothing to mask
    if (coloronly) mask1 = 0;
    // the depth goes to the attribute buffer only with the reversed depth
    if (wbuffer != 2 || coloronly) wattr = false;
    // the one byte attribute buffer (frames with edge marking, without fog)
    // holds no fog flag; its byte is written with the polygon ID (R, which G
    // always goes with)
    if (coloronly || wattr) packed = false;
    if (packed) mask1 &= 0x1;
    // wbuffer: 0 Z-buffer, 1 W-buffer with fragment depth, 2 reversed W-buffer depth
    return (wbuffer == 1 ? 1 : 0) | (wbuffer == 2 ? (1u << 17) : 0) | ((lines & 1) << 1) | ((blend ? 1 : 0) << 2) | ((blendfunc & 1) << 3) |
           ((mask0 ? 1 : 0) << 4) | ((mask1 & 0x7) << 5) | ((coloronly ? 1u : 0u) << 18) | ((wattr ? 1u : 0u) << 19) |
           ((packed ? 1u : 0u) << 20);
}

u32 VKRenderer3D::ShaderVariant(const RendererPolygon* rp, int mode, bool alphatest)
{
    // key bits 8-9 render mode, 10-12 texture source, 13-15 blend mode,
    // 16 opaque alpha test (see 3DRenderFS)
    u32 tex, blendmode = 0, atest = 0;
    if (mode == RenderMode_ShadowMask)
    {
        // the colour is a constant and only depth/stencil are written
        tex = 0;
    }
    else
    {
        if (rp->TexID == 0)              tex = 0;
        else if (rp->TexID == (u32)-1)   tex = 2;
        else if (rp->TexID == (u32)-2)   tex = 3;
        else                             tex = 1;
        blendmode = rp->BlendMode & 0x3;
        // the translucent pass tests the alpha range itself
        if (mode == RenderMode_Opaque && alphatest) atest = 1;
    }
    return ((u32)mode << 8) | (tex << 10) | (blendmode << 13) | (atest << 16);
}

VkPipeline VKRenderer3D::CreateRenderPipeline(u32 key)
{
    bool wbuffer = key & (1<<0);
    bool wrev = key & (1<<17);
    bool coloronly = key & (1<<18);
    bool wattr = key & (1<<19);
    bool packed = key & (1<<20);
    bool lines = key & (1<<1);
    bool blend = key & (1<<2);
    int blendfunc = (key >> 3) & 1;
    bool mask0 = key & (1<<4);
    u8 mask1 = (key >> 5) & 0x7;
    u32 mode = (key >> 8) & 0x3;
    u32 texsrc = (key >> 10) & 0x7;
    u32 blendmode = (key >> 13) & 0x7;
    u32 alphatest = (key >> 16) & 0x1;
    u32 outline = (key >> 21) & 0x1;
    const bool margin = key & kDepthMarginKey;

    PipelineDesc pd;
    pd.VS = Shaders[wbuffer ? Shader_RenderVS_W : wrev ? Shader_RenderVS_WR : Shader_RenderVS];
    pd.FS = Shaders[wbuffer ? Shader_RenderFS_W : wattr ? Shader_RenderFS_WA : Shader_RenderFS];
    if (margin)
        pd.VS = Shaders[wbuffer ? Shader_RenderVS_W_M : wrev ? Shader_RenderVS_WR_M : Shader_RenderVS_M];
    // (the edge marking flag worked out per pixel: never with the depth in
    // the attribute buffer, which frames with edge marking do not use)
    if (outline && !wattr)
    {
        pd.VS = margin ? Shaders[wbuffer ? Shader_RenderVS_W_O_M : wrev ? Shader_RenderVS_WR_O_M : Shader_RenderVS_O_M] :
                         Shaders[wbuffer ? Shader_RenderVS_W_O : wrev ? Shader_RenderVS_WR_O : Shader_RenderVS_O];
        pd.FS = Shaders[wbuffer ? Shader_RenderFS_W_O : Shader_RenderFS_O];
    }
    pd.FSSpec = {mode, texsrc, blendmode, alphatest, packed ? 1u : 0u, coloronly ? 0u : (u32)mask1};
    pd.Layout = RenderLayout;
    pd.Topology = lines ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    // GL rasterizes glLineWidth(1) lines with diamond-exit rules; Bresenham
    // is the closest Vulkan mode (kept at the default without the extension)
    pd.BresenhamLines = lines;
    pd.VertexStride = 7*4;
    // glVertexAttribIPointer: integer attributes
    pd.Attrs = {
        {0, VK_FORMAT_R16G16B16A16_UINT, 0},    // position
        {1, VK_FORMAT_R8G8B8A8_UINT, 2*4},      // color
        {2, VK_FORMAT_R16G16_SINT, 3*4},        // texcoords
        {3, VK_FORMAT_R32G32B32_UINT, 4*4},     // attrib
    };
    if (coloronly)   pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
    else if (packed) pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8_UNORM};
    else             pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};

    // GL enables blending for every draw buffer with one function:
    // colour as set by glBlendFuncSeparate, alpha ONE/ONE with GL_MAX
    BlendState bs;
    bs.Enable = blend;
    if (blendfunc == Blend_AlphaFunc)
    {
        bs.SrcColor = VK_BLEND_FACTOR_SRC_ALPHA;
        bs.DstColor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    }
    else
    {
        bs.SrcColor = VK_BLEND_FACTOR_ONE;
        bs.DstColor = VK_BLEND_FACTOR_ZERO;
    }
    bs.ColorOp = VK_BLEND_OP_ADD;
    bs.SrcAlpha = VK_BLEND_FACTOR_ONE;
    bs.DstAlpha = VK_BLEND_FACTOR_ONE;
    bs.AlphaOp = VK_BLEND_OP_MAX;

    BlendState bs0 = bs, bs1 = bs;
    bs0.WriteMask = mask0 ? 0xF : 0;
    // the depth bytes and fog flag are written as they are: GL's blend on
    // the attribute buffer only ever wrote the fog flag with a source alpha
    // of 1, which is the same
    if (wattr) bs1.Enable = false;
    // R=1 G=2 B=4. Alpha is the polygon flag the edge marking pass tests:
    // the clear passes write 0 and it is written (as 1) together with the
    // opaque polygon ID, so it stays 0 where only the clear plane is
    bs1.WriteMask = mask1 | ((mask1 & 0x1) ? 0x8 : 0);
    // the one byte form: its byte goes with the polygon ID. The blend, when
    // on, gives the source byte as GL's did the ID (source alpha 1)
    if (packed) bs1.WriteMask = (mask1 & 0x1) ? VK_COLOR_COMPONENT_R_BIT : 0;
    if (coloronly) pd.Blend = {bs0};
    else           pd.Blend = {bs0, bs1};

    pd.DepthFormat = wrev ? WDepthFormat : DepthFormat;
    pd.HasStencil = true;
    pd.DepthTest = true;
    pd.StencilTest = true;
    pd.DynamicDepthStencil = true;

    VkPipeline pipe = CreateGraphicsPipeline(Parent.Ctx, Parent.PipeCache, pd);
    if (pipe) RenderPipelines[key] = pipe;
    return pipe;
}

bool VKRenderer3D::EnsureWDepth(bool ahead)
{
    if (DepthBufferWTex)
        return true;
    if (!ScreenW || WDepthFormat == VK_FORMAT_UNDEFINED)
        return false;
    // a game without W-buffered frames never needs it (3.75 MB at 4x)
    ImageDesc desc;
    desc.Width = ScreenW;
    desc.Height = ScreenH;
    if (DynRes)
    {
        // (the images' scale: the build side may be a scene ahead)
        desc.Width = 256 * ImageScale;
        desc.Height = 192 * ImageScale;
    }
    desc.Format = WDepthFormat;
    desc.Usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!Parent.Sched.CreateImage(DepthBufferWTex, desc))
    {
        Log(LogLevel::Error, "VKRenderer3D: could not create the W-buffer depth buffer\n");
        return false;
    }
    if (ahead)
    {
        // its first use is a clear pass: begin and end one so the driver's
        // setup of the attachment and the GPU's first touch happen now
        Parent.WarmUpPass("warm-3d-wdepth", &ColorBufferTex, 0, &AttrBufferTex, 0, &DepthBufferWTex);
        if (AttrIDTex) Parent.WarmUpPass("warm-3d-wdepth-attrid", &ColorBufferTex, 0, &AttrIDTex, 0, &DepthBufferWTex);
        Parent.WarmUpPass("warm-3d-wdepth-color", &ColorBufferTex, 0, nullptr, 0, &DepthBufferWTex);
    }
    // the other scales' sets get their own with the first one
    for (int k = 0; k < DynLevels && DynRes; k++)
    {
        ScaleSet& set = Spare[k];
        if (k == DynSetOf(ImageScale) || set.DepthW || !set.Color)
            continue;
        desc.Width = 256 * DynScaleOfSet(k);
        desc.Height = 192 * DynScaleOfSet(k);
        if (!Parent.Sched.CreateImage(set.DepthW, desc))
            Log(LogLevel::Error, "VKRenderer3D: could not create the %dx W-buffer depth buffer\n", DynScaleOfSet(k));
        else
        {
            // (always warmed: its first use would be a frame of the game;
            // the pass clears what a kept frame of that set had drawn; the
            // kept frames of the set's build side are its entry's unless
            // the build is at that scale)
            KeptFrame* kept = k == DynSetOf(ScaleFactor) ? Kept : set.Kept;
            kept[0].Valid = kept[1].Valid = false;
            Parent.WarmUpPass("warm-3d-wdepth", &set.Color, 0, &set.Attr, 0, &set.DepthW);
            if (set.AttrID) Parent.WarmUpPass("warm-3d-wdepth-attrid", &set.Color, 0, &set.AttrID, 0, &set.DepthW);
            Parent.WarmUpPass("warm-3d-wdepth-color", &set.Color, 0, nullptr, 0, &set.DepthW);
        }
    }
    return true;
}

void VKRenderer3D::WarmRecord(std::string& out)
{
    if (DepthBufferWTex)
        out += "wdepth\n";
    // the figures DynCutDown() predicts with: this run's, or the ones it
    // was given and had no reason to replace
    {
        char line[64];
        if (DynPerFillSamples >= kDynSeedMin && DynFullOutUs > 0)
        {
            // (the heavier of this run's figures and the given ones, those a
            // little lighter each run: a session spent in lighter scenes, its
            // samples from gameplay, does not wipe out what the heavy scene
            // after the start needs; RG DS, Phantom Hourglass: the boot's cut
            // went from 0 to 2 lost vblanks behind a run of gameplay)
            s64 perfill = DynFullPerFill, outus = DynFullOutUs;
            if (DynSeedScale == FullScale && DynSeedPerFill > 0 && DynSeedOutUs > 0)
            {
                perfill = std::max(perfill, DynSeedPerFill * 7 / 8);
                outus = std::max(outus, DynSeedOutUs * 7 / 8);
            }
            snprintf(line, sizeof(line), "dynfill %d %lld %lld\n", FullScale, (long long)perfill, (long long)outus);
        }
        else if (DynSeedPerFill > 0 && DynSeedOutUs > 0)
            snprintf(line, sizeof(line), "dynfill %d %lld %lld\n", DynSeedScale, (long long)DynSeedPerFill, (long long)DynSeedOutUs);
        else
            line[0] = 0;
        out += line;
    }
    for (const auto& it : RenderPipelines)
    {
        char line[32];
        snprintf(line, sizeof(line), "pipe3d %x\n", it.first);
        out += line;
    }
}

bool VKRenderer3D::WarmPipeline(u32 key)
{
    // the key's bits (RenderPipelineKey, ShaderVariant): nothing above bit 20
    if (key >= (1u << 21) || RenderPipelines.count(key) || RenderPipelines.size() >= 256)
        return false;
    return GetRenderPipeline(key) != VK_NULL_HANDLE;
}

VkPipeline VKRenderer3D::GetRenderPipeline(u32 key)
{
    auto it = RenderPipelines.find(key);
    if (it != RenderPipelines.end())
        return it->second;

    // the fragment variants are created on first use (the pipeline cache on
    // disk makes that cheap after the first run)
    // The render worker may be inside the driver's shader compiler (Mali
    // finishes pipelines lazily while recording): compiling here at the same
    // time corrupted the driver heap, so the worker drains first
    Log(LogLevel::Debug, "VKRenderer3D: creating render pipeline %05X\n", key);
    Parent.Sched.SyncWorker();
    return CreateRenderPipeline(key);
}

bool VKRenderer3D::CreatePipelines()
{
    Context& ctx = Parent.Ctx;

    // render pipelines: every combination of blending and colour masks
    // RenderSceneChunk() can produce
    // * opaque polygons: no blending, att0 on, att1 RG + fog
    // * shadow masks: no blending, everything off
    // * translucent polygons: blending on or off (pass 2), att0 on, att1 fog only
    for (int wbuffer = 0; wbuffer < 3; wbuffer++)
    {
        if (wbuffer == 2 && WDepthFormat == VK_FORMAT_UNDEFINED)
            continue;
        for (int lines = 0; lines < 2; lines++)
        {
            // 18 keys for every depth mode + 13 more with the depth in the
            // attribute buffer (wbuffer 2)
            u32 keys[18 + 13];
            int n = 0;
            keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, true, 0x7, false, false);
            keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, true, 0x3, false, false);
            keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, true, 0x4, false, false);
            keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, true, 0x0, false, false);
            keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, false, 0x0, false, false);
            for (int func = 0; func < 2; func++)
            {
                keys[n++] = RenderPipelineKey(wbuffer, lines, true, func, true, 0x4, false, false);
                keys[n++] = RenderPipelineKey(wbuffer, lines, true, func, true, 0x0, false, false);
            }
            // without the attribute attachment
            keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, true, 0, true, false);
            keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, false, 0, true, false);
            for (int func = 0; func < 2; func++)
                keys[n++] = RenderPipelineKey(wbuffer, lines, true, func, true, 0, true, false);
            // with the one byte attribute buffer (edge marking without fog):
            // opaque, translucent (blended or not) and shadow masks
            keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, true, 0x3, false, false, true);
            keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, true, 0x0, false, false, true);
            keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, false, 0x0, false, false, true);
            for (int func = 0; func < 2; func++)
                keys[n++] = RenderPipelineKey(wbuffer, lines, true, func, true, 0x0, false, false, true);
            if (wbuffer == 2)
            {
                // the depth in the attribute buffer: opaque, shadow mask,
                // translucent (blended or not) with and without the fog
                // flag and the depth bytes
                keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, true, 0x7, false, true);
                keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, true, 0x4, false, true);
                keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, true, 0x3, false, true);
                keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, true, 0x0, false, true);
                keys[n++] = RenderPipelineKey(wbuffer, lines, false, 0, false, 0x0, false, true);
                for (int func = 0; func < 2; func++)
                {
                    keys[n++] = RenderPipelineKey(wbuffer, lines, true, func, true, 0x7, false, true);
                    keys[n++] = RenderPipelineKey(wbuffer, lines, true, func, true, 0x4, false, true);
                    keys[n++] = RenderPipelineKey(wbuffer, lines, true, func, true, 0x3, false, true);
                    keys[n++] = RenderPipelineKey(wbuffer, lines, true, func, true, 0x0, false, true);
                }
            }

            assert(n <= (int)(sizeof(keys) / sizeof(keys[0])));
            for (int i = 0; i < n; i++)
            {
                if (RenderPipelines.count(keys[i])) continue;
                if (!CreateRenderPipeline(keys[i])) return false;
            }
        }
    }

    // clear plane, per attachment set (AttachKind()): with the RGBA8
    // attribute buffer, without it, with the one byte one
    for (int co = 0; co < 3; co++)
    {
        const bool packed = (co == 2);
        PipelineDesc pd;
        pd.VS = Shaders[Shader_ClearVS];
        pd.FS = Shaders[Shader_ClearFS];
        pd.Layout = ClearPlainLayout;
        pd.VertexStride = 2*4;
        pd.Attrs = {{0, VK_FORMAT_R32G32_SFLOAT, 0}};
        if (co == 1)     pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
        else if (packed) pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8_UNORM};
        else             pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
        pd.FSSpec = {packed ? 1u : 0u};
        BlendState on, off;
        off.WriteMask = 0;
        if (co == 1) pd.Blend = {on};
        else    pd.Blend = {on, on};
        pd.DepthFormat = DepthFormat;
        pd.HasStencil = true;
        pd.DepthTest = true;
        pd.StencilTest = true;
        pd.DynamicDepthStencil = true;
        ClearPlainPipeline[co] = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);

        // glClear(GL_STENCIL_BUFFER_BIT) under a stencil write mask: no
        // colour or depth writes, stencil ALWAYS/REPLACE with ref 0
        if (co == 1) pd.Blend = {off};
        else    pd.Blend = {off, off};
        StencilClearPipeline[co] = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);

        pd.VS = Shaders[Shader_ClearBitmapVS];
        pd.FS = Shaders[Shader_ClearBitmapFS];
        pd.Layout = ClearBitmapLayout;
        if (co == 1) pd.Blend = {on};
        else    pd.Blend = {on, on};
        ClearBitmapPipeline[co] = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);
        if (!ClearPlainPipeline[co] || !StencilClearPipeline[co] || !ClearBitmapPipeline[co])
            return false;

        if (WDepthFormat != VK_FORMAT_UNDEFINED)
        {
            // the same three for the reversed W-buffer depth
            pd.DepthFormat = WDepthFormat;
            pd.VS = Shaders[Shader_ClearVS_WR];
            pd.FS = Shaders[Shader_ClearFS];
            pd.Layout = ClearPlainLayout;
            ClearPlainPipelineWR[co] = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);
            if (co == 1) pd.Blend = {off};
            else    pd.Blend = {off, off};
            StencilClearPipelineWR[co] = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);
            pd.VS = Shaders[Shader_ClearBitmapVS];
            pd.FS = Shaders[Shader_ClearBitmapFS_WR];
            pd.Layout = ClearBitmapLayout;
            if (co == 1) pd.Blend = {on};
            else    pd.Blend = {on, on};
            ClearBitmapPipelineWR[co] = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);
            if (!ClearPlainPipelineWR[co] || !StencilClearPipelineWR[co] || !ClearBitmapPipelineWR[co])
                return false;
            if (co == 0)
            {
                // and with the depth kept in the attribute buffer
                pd.FS = Shaders[Shader_ClearBitmapFS_WA];
                ClearBitmapPipelineWA = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);
                pd.VS = Shaders[Shader_ClearVS_WR];
                pd.FS = Shaders[Shader_ClearFS_WA];
                pd.Layout = ClearPlainLayout;
                ClearPlainPipelineWA = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);
                if (!ClearBitmapPipelineWA || !ClearPlainPipelineWA)
                    return false;
            }
        }
    }

    // fog/edge final pass, colour buffer only
    {
        PipelineDesc pd;
        pd.VS = Shaders[Shader_FinalPassVS];
        pd.Layout = FinalPassLayout;
        pd.VertexStride = 2*4;
        pd.Attrs = {{0, VK_FORMAT_R32G32_SFLOAT, 0}};
        pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};

        BlendState bs;
        bs.Enable = true;
        bs.ColorOp = VK_BLEND_OP_ADD;
        bs.AlphaOp = VK_BLEND_OP_ADD;

        // edge marking: the shader gives the final colour (mixed with the
        // clear colour for antialiasing), the alpha becomes
        // src + dst * constant alpha (see 3DFinalPassEdgeFS)
        pd.FS = Shaders[Shader_FinalPassEdgeFS];
        bs.SrcColor = VK_BLEND_FACTOR_ONE;
        bs.DstColor = VK_BLEND_FACTOR_ZERO;
        bs.SrcAlpha = VK_BLEND_FACTOR_ONE;
        bs.DstAlpha = VK_BLEND_FACTOR_CONSTANT_ALPHA;
        pd.Blend = {bs};
        pd.DynamicBlendConstants = true;
        // [1] of the edge pipelines reads the one byte attribute buffer,
        // [2] the one byte attribute buffer of a frame with polygons whose
        // opaque pixels work the edge flag out (the Outline builds, see
        // OutlineResolve(); frames without such polygons run [0] and [1],
        // the shaders as they were)
        for (int v = 0; v < 3; v++)
        {
            const int packed = v;
            const bool obuild = v == 2;
            pd.FS = Shaders[obuild ? Shader_FinalPassEdgeFS_O : Shader_FinalPassEdgeFS];
            pd.FSSpec = {(u32)(v ? 1 : 0)};
            FinalPassEdgePipeline[packed] = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);

            // the same per marked tile: no vertex buffer, quads from the instance index
            PipelineDesc td = pd;
            td.VS = Shaders[Shader_EdgeTileVS];
            td.Layout = EdgeTileLayout;
            td.Topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
            td.VertexStride = 0;
            td.Attrs.clear();
            EdgeTilePipeline[packed] = CreateGraphicsPipeline(ctx, Parent.PipeCache, td);

            td.VS = Shaders[Shader_FinalPassVS];
            td.FS = Shaders[obuild ? Shader_EdgeBlockFS_O : Shader_EdgeBlockFS];
            // (and whether a 3x block is read by gathers, see 3DEdgeBlockFS)
            td.FSSpec = {(u32)(v ? 1 : 0), (u32)(EdgeGather3 ? 1 : 0)};
            td.Layout = FinalPassLayout;
            td.Topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            td.VertexStride = 2*4;
            td.Attrs = {{0, VK_FORMAT_R32G32_SFLOAT, 0}};
            td.ColorFormats = {VK_FORMAT_R8_UNORM};
            BlendState off;
            td.Blend = {off};
            td.DynamicBlendConstants = false;
            EdgeBlockPipeline[packed] = CreateGraphicsPipeline(ctx, Parent.PipeCache, td);

            // the same two for the frames that mix a marked pixel with the
            // colour behind it (EdgeMix): the block pass writes that colour
            // beside the ID ([1]; [0] leaves the colour out, see
            // MixRegions()), the tile draw reads both
            td.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
            td.FS = Shaders[obuild ? Shader_EdgeBlockFS_NO : Shader_EdgeBlockFS_N];
            EdgeBlockMixPipeline[packed][0] = CreateGraphicsPipeline(ctx, Parent.PipeCache, td);
            td.FS = Shaders[obuild ? Shader_EdgeBlockFS_UO : Shader_EdgeBlockFS_U];
            EdgeBlockMixPipeline[packed][1] = CreateGraphicsPipeline(ctx, Parent.PipeCache, td);

            PipelineDesc md = pd;
            md.VS = Shaders[Shader_EdgeTileVS_U];
            md.FS = Shaders[obuild ? Shader_FinalPassEdgeFS_UO : Shader_FinalPassEdgeFS_U];
            md.Layout = EdgeTileMixLayout;
            md.Topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
            md.VertexStride = 0;
            md.Attrs.clear();
            EdgeTileMixPipeline[packed] = CreateGraphicsPipeline(ctx, Parent.PipeCache, md);
            if (!EdgeBlockMixPipeline[packed][0] || !EdgeBlockMixPipeline[packed][1] || !EdgeTileMixPipeline[packed])
                return false;
        }
        pd.FSSpec.clear();
        pd.DynamicBlendConstants = false;

        // fog: glBlendFuncSeparate(GL_CONSTANT_COLOR, GL_ONE_MINUS_SRC_ALPHA, GL_CONSTANT_COLOR, GL_ONE_MINUS_SRC_ALPHA)
        pd.FS = Shaders[Shader_FinalPassFogFS];
        pd.DynamicBlendConstants = true;
        bs.SrcColor = VK_BLEND_FACTOR_CONSTANT_COLOR;
        bs.DstColor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        bs.SrcAlpha = VK_BLEND_FACTOR_CONSTANT_COLOR;
        bs.DstAlpha = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        pd.Blend = {bs};
        FinalPassFogPipeline[0] = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);

        // alpha only fog: glBlendFuncSeparate(GL_ZERO, GL_ONE, GL_CONSTANT_COLOR, GL_ONE_MINUS_SRC_ALPHA)
        bs.SrcColor = VK_BLEND_FACTOR_ZERO;
        bs.DstColor = VK_BLEND_FACTOR_ONE;
        pd.Blend = {bs};
        FinalPassFogPipeline[1] = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);

        // fog from the depth kept in the attribute buffer
        if (WDepthFormat != VK_FORMAT_UNDEFINED)
        {
            pd.FS = Shaders[Shader_FinalPassFogFS_WA];
            FinalPassFogPipelineWA[1] = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);
            bs.SrcColor = VK_BLEND_FACTOR_CONSTANT_COLOR;
            bs.DstColor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            pd.Blend = {bs};
            FinalPassFogPipelineWA[0] = CreateGraphicsPipeline(ctx, Parent.PipeCache, pd);
            if (!FinalPassFogPipelineWA[0] || !FinalPassFogPipelineWA[1])
                return false;
        }

        // the same per fog tile: no vertex buffer, quads from the instance index
        PipelineDesc td = pd;
        td.VS = Shaders[Shader_FogTileVS];
        td.Topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        td.VertexStride = 0;
        td.Attrs.clear();
        for (int wa = 0; wa < 2; wa++)
        {
            if (wa && WDepthFormat == VK_FORMAT_UNDEFINED) break;
            td.FS = Shaders[wa ? Shader_FinalPassFogFS_WA : Shader_FinalPassFogFS];
            VkPipeline* out = wa ? FogTilePipelineWA : FogTilePipeline;
            bs.SrcColor = VK_BLEND_FACTOR_CONSTANT_COLOR;
            bs.DstColor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            td.Blend = {bs};
            out[0] = CreateGraphicsPipeline(ctx, Parent.PipeCache, td);
            bs.SrcColor = VK_BLEND_FACTOR_ZERO;
            bs.DstColor = VK_BLEND_FACTOR_ONE;
            td.Blend = {bs};
            out[1] = CreateGraphicsPipeline(ctx, Parent.PipeCache, td);
            if (!out[0] || !out[1])
                return false;
        }
    }

    return FinalPassEdgePipeline[0] && FinalPassEdgePipeline[1] && FinalPassFogPipeline[0] && FinalPassFogPipeline[1] &&
           EdgeBlockPipeline[0] && EdgeBlockPipeline[1] && EdgeTilePipeline[0] && EdgeTilePipeline[1] &&
           FinalPassEdgePipeline[2] && EdgeBlockPipeline[2] && EdgeTilePipeline[2];
}

bool VKRenderer3D::Init()
{
    Context& ctx = Parent.Ctx;
    Scheduler& sched = Parent.Sched;

    // GL_DEPTH24_STENCIL8, sampled for the fog/edge pass
    const VkFormatFeatureFlags dsfeat = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if (ctx.FormatSupports(VK_FORMAT_D24_UNORM_S8_UINT, dsfeat))
        DepthFormat = VK_FORMAT_D24_UNORM_S8_UINT;
    else if (ctx.FormatSupports(VK_FORMAT_D32_SFLOAT_S8_UINT, dsfeat))
        DepthFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
    else
    {
        Log(LogLevel::Error, "VKRenderer3D: no sampled depth/stencil format\n");
        return false;
    }
    // the reversed W-buffer depth needs float depth (MELONDS_VK_WFRAGDEPTH=1
    // keeps the fragment shader depth write of GL for W-buffered frames)
    WDepthFormat = VK_FORMAT_UNDEFINED;
    if (ctx.FormatSupports(VK_FORMAT_D32_SFLOAT_S8_UINT, dsfeat) && !getenv("MELONDS_VK_WFRAGDEPTH"))
        WDepthFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
    {
        const char* env = getenv("MELONDS_VK_3DCOLORONLY");
        NoColorOnly = env && env[0] == '0';
        env = getenv("MELONDS_VK_3DEMPTYSKIP");
        NoEmptySkip = env && env[0] == '0';
        env = getenv("MELONDS_VK_BGCOVER");
        NoBGCover = env && env[0] == '0';
        env = getenv("MELONDS_VK_BGLATE");
        NoBGLate = env && env[0] == '0';
        env = getenv("MELONDS_VK_EDGEMASK");
        NoEdgeMask = env && env[0] == '0';
        env = getenv("MELONDS_VK_EDGEGATHER");
        EdgeGather3 = !(env && env[0] == '0');
        // MELONDS_VK_OUTLINE=0: every opaque pixel carries the edge flag (the
        // rule before); default: the opaque pixels of polygons that also
        // leave pixels out to their translucent draw work it out
        // MELONDS_VK_EDGEMIX=0: a marked pixel over a polygon keeps the full
        // edge colour with antialiasing too (as before)
        env = getenv("MELONDS_VK_EDGEMIX");
        EdgeMix = !(env && env[0] == '0');
        // MELONDS_VK_MIXREGIONS=0: the block pass of such a frame keeps
        // every DS pixel's colour
        env = getenv("MELONDS_VK_MIXREGIONS");
        NoMixRegions = env && env[0] == '0';
        env = getenv("MELONDS_VK_OUTLINE");
        OutlineMask = (env && env[0] == '0') ? 0 : ~0u;
        env = getenv("MELONDS_VK_OUTLINEOPAQUE");
        OutlineOpaque = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DSINTERP");
        DSInterpOn = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_FOGMASK");
        NoFogMask = env && env[0] == '0';
        env = getenv("MELONDS_VK_WATTR");
        NoWAttr = env && env[0] == '0';
        env = getenv("MELONDS_VK_FOGUNUSED");
        NoFogUnused = env && env[0] == '0';
        env = getenv("MELONDS_VK_PACKEDATTR");
        NoPackedAttr = env && env[0] == '0';
        env = getenv("MELONDS_VK_ATTR1");
        NoAttr1 = env && env[0] == '0';
        env = getenv("MELONDS_VK_GRIDSHARE");
        NoGridShare = env && env[0] == '0';
        env = getenv("MELONDS_VK_GRIDFLAT");
        GridFlat = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_SEAMJOIN");
        SeamForced = (env && (env[0] == '0' || env[0] == '1')) ? env[0] - '0' : -1;
        env = getenv("MELONDS_VK_DYNRES");
        // on unless MELONDS_VK_DYNRES=0
        DynWanted = !(env && env[0] == '0');
        DynAlwaysDeep = env && !strcmp(env, "deep");
        DynAlwaysLow = env && (!strcmp(env, "low") || DynAlwaysDeep);
        DynLowByEnv = DynAlwaysLow;
        DynDeepByEnv = DynAlwaysDeep;
        env = getenv("MELONDS_VK_DYNRES_FILL");
        if (env && atoi(env) > 0) DynFill = atoi(env);
        env = getenv("MELONDS_VK_DYNRES_STATS");
        DynStats = env && (env[0] == '1' || env[0] == '2');
        DynTrace = env && env[0] == '2';
        env = getenv("MELONDS_VK_DYNRES_UPWHOLE");
        const char* upenv = env;
        // (testing: 0 lets a scene be drawn low right behind a capture, so
        // every capture finds one to draw again)
        env = getenv("MELONDS_VK_DYNRES_HOLD");
        if (env) DynHoldFrames = std::max(atoi(env), 0);
        env = getenv("MELONDS_VK_DYNRES_NEED");
        DynNeed = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DYNRES_LAZY");
        DynLazy = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DYNRES_EARLY");
        DynMakeEarly = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DYNRES_LOADSTEP");
        DynLoadStep = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DYNRES_QUIET");
        DynQuietOld = env && !strcmp(env, "old");
        if (env && !DynQuietOld) DynQuietFloor = std::clamp(atoi(env), 0, kDynQuiet);
        // (microseconds, see DynReadSamples())
        env = getenv("MELONDS_VK_DYNRES_HELD");
        if (env) DynHeldUs = atoi(env);
        env = getenv("MELONDS_VK_DYNRES_FREE");
        if (env) DynFreeUs = atoi(env);
        env = getenv("MELONDS_VK_DYNRES_ROOM");
        if (env) DynRoomUs = atoi(env);
        env = getenv("MELONDS_VK_DYNRES_AHEAD");
        DynAhead = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DYNRES_IDLE");
        if (env) DynIdleFrames = std::max(atoi(env), 0);
        env = getenv("MELONDS_VK_DYNRES_FIRST");
        DynFirst = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DYNRES_GAIN");
        DynGainMode = env ? (env[0] == '0' ? 0 : 1) : -1;
        env = getenv("MELONDS_VK_DYNRES_CALM");
        if (env) DynCalmFrames = std::max(atoi(env), 0);
        env = getenv("MELONDS_VK_DYNRES_STARVED");
        if (env) DynStarveMode = std::clamp(atoi(env), 0, 3);
        env = getenv("MELONDS_VK_DYNRES_OVER");
        DynOver = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DYNRES_TRY");
        DynTry = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DYNRES_TRYNEAR");
        DynTryNear = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DYNRES_TRYLIGHT");
        DynTryLight10 = env && env[0] == '0' ? 8 : 7;
        env = getenv("MELONDS_VK_DYNRES_CUTDOWN");
        DynCutDownOn = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DYNRES_DEEP");
        DynDeep = !(env && env[0] == '0');
        DynDeepEager = env && !strcmp(env, "eager");
        env = getenv("MELONDS_VK_DYNRES_CYCLE");
        DynCycle = env ? std::max(atoi(env), 0) : 0;
        DynUpMode = upenv ? std::clamp(atoi(upenv), 0, 2) : 0;
        env = getenv("MELONDS_VK_OPCLEAR");
        NoOpClear = env && env[0] == '0';
        env = getenv("MELONDS_VK_SORTEDBUILD");
        SortedBuild = env && env[0] == '1';
        env = getenv("MELONDS_VK_BUILDCHECK");
        BuildCheck = env && env[0] == '1';
        // The scene thread (see SceneThreadMain). MELONDS_VK_ASYNC3D=0:
        // every scene is built and recorded on the emulation thread, =1:
        // on the scene thread whatever the frames cost (see FrameEnded()),
        // =check: that, and a scheduler call from the wrong thread aborts;
        // MELONDS_VK_ASYNC3D_SPEC=0: nothing is prepared before line 215
        // (the scene thread builds the whole scene from there);
        // MELONDS_VK_ASYNC3D_MIN: the polygons a scene needs to leave the
        // emulation thread
        env = getenv("MELONDS_VK_ASYNC3D");
        SceneMode = !env ? Scene_Auto : (env[0] == '0') ? Scene_Off : Scene_On;
        SceneAsync = SceneMode == Scene_On;
        sched.SetOwnerCheck(env && env[0] == 'c');
        env = getenv("MELONDS_VK_ASYNC3D_SPEC");
        SceneSpec = !(env && env[0] == '0');
        // MELONDS_VK_ASYNC3D_EARLY=0: nothing is built before VBlank
        env = getenv("MELONDS_VK_ASYNC3D_EARLY");
        SceneEarly = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_ASYNC3D_MIN");
        SceneAsyncMin = env ? (u32)std::max(atoi(env), 1) : 1;
        env = getenv("MELONDS_VK_REUSE3D");
        ReuseMode = !env ? Reuse_On : (env[0] == '0') ? Reuse_Off : (env[0] == 'c') ? Reuse_Check : Reuse_On;
        env = getenv("MELONDS_VK_REUSEALT");
        NoReuseAlt = (env && env[0] == '0') || ReuseMode == Reuse_Off;
        env = getenv("MELONDS_VK_REUSEPART");
        NoReusePart = env && env[0] == '0';
        env = getenv("MELONDS_VK_REUSEMOVED");
        NoReuseMoved = (env && env[0] == '0') || NoReusePart;
        env = getenv("MELONDS_VK_SHADOWRUN");
        NoShadowRun = env && env[0] == '0';
        env = getenv("MELONDS_VK_MOVEDTEX");
        NoMovedTex = env && env[0] == '0';
        env = getenv("MELONDS_VK_MOVEDSTILL");
        NoMovedStill = !(env && env[0] == '1');
        env = getenv("MELONDS_VK_MOVEDLIMIT");
        if (env && atoi(env) >= 1 && atoi(env) <= 6) MovedLimit = atoi(env);
        env = getenv("MELONDS_VK_MOVEDSHARE");
        if (env && atoi(env) >= 1 && atoi(env) <= 16) MovedShare = (u32)atoi(env);
        env = getenv("MELONDS_VK_KEEPSWAP");
        NoKeepSwap = env && env[0] == '0';
        env = getenv("MELONDS_VK_REUSETEX");
        NoReuseTex = (env && env[0] == '0') || NoReusePart;
        // MELONDS_VK_SCENETILES: the tiles (of 3072) a partly drawn frame
        // needs to count as a scene for the frame planner, 0: every one does
        env = getenv("MELONDS_VK_SCENETILES");
        SceneKindTiles = env ? std::clamp(atoi(env), 0, 64 * 48) : 64 * 48 / 4;
        env = getenv("MELONDS_VK_REUSEAREAS");
        MaxAreas = env ? std::clamp(atoi(env), 1, 8) : 3;
        env = getenv("MELONDS_VK_AREAPOLYS");
        AreaPolys = env ? std::clamp(atoi(env), 0, 64) : 8;
        env = getenv("MELONDS_VK_REUSE3D_STATS");
        ReuseStats = env && env[0] == '1';
        env = getenv("MELONDS_VK_ATESTSPLIT");
        AtestSplit = env ? atoi(env) : 1;
        env = getenv("MELONDS_VK_ALPHATRIM");
        NoAlphaTrim = env && env[0] == '0';
        TrimSetup(env && env[0] == 's');
    }
    Log(LogLevel::Info, "VKRenderer3D: W-buffer depth %s\n",
        WDepthFormat != VK_FORMAT_UNDEFINED ? "reversed float (hardware depth test)" : "written by the fragment shader");

    const ShaderBlob blobs[Shader_Count] =
    {
        {k3DClearVS_spv, sizeof(k3DClearVS_spv)},
        {k3DClearFS_spv, sizeof(k3DClearFS_spv)},
        {k3DClearBitmapVS_spv, sizeof(k3DClearBitmapVS_spv)},
        {k3DClearBitmapFS_spv, sizeof(k3DClearBitmapFS_spv)},
        {k3DRenderVS_spv, sizeof(k3DRenderVS_spv)},
        {k3DRenderFS_spv, sizeof(k3DRenderFS_spv)},
        {k3DRenderVS_W_spv, sizeof(k3DRenderVS_W_spv)},
        {k3DRenderFS_W_spv, sizeof(k3DRenderFS_W_spv)},
        {k3DFinalPassVS_spv, sizeof(k3DFinalPassVS_spv)},
        {k3DFinalPassEdgeFS_spv, sizeof(k3DFinalPassEdgeFS_spv)},
        {k3DFinalPassFogFS_spv, sizeof(k3DFinalPassFogFS_spv)},
        {k3DRenderVS_WR_spv, sizeof(k3DRenderVS_WR_spv)},
        {k3DClearVS_WR_spv, sizeof(k3DClearVS_WR_spv)},
        {k3DClearBitmapFS_WR_spv, sizeof(k3DClearBitmapFS_WR_spv)},
        {k3DEdgeBlockFS_spv, sizeof(k3DEdgeBlockFS_spv)},
        {k3DEdgeTileVS_spv, sizeof(k3DEdgeTileVS_spv)},
        {k3DRenderFS_WA_spv, sizeof(k3DRenderFS_WA_spv)},
        {k3DClearFS_WA_spv, sizeof(k3DClearFS_WA_spv)},
        {k3DClearBitmapFS_WA_spv, sizeof(k3DClearBitmapFS_WA_spv)},
        {k3DFinalPassFogFS_WA_spv, sizeof(k3DFinalPassFogFS_WA_spv)},
        {k3DFogTileVS_spv, sizeof(k3DFogTileVS_spv)},
        {k3DRenderVS_O_spv, sizeof(k3DRenderVS_O_spv)},
        {k3DRenderFS_O_spv, sizeof(k3DRenderFS_O_spv)},
        {k3DRenderVS_W_O_spv, sizeof(k3DRenderVS_W_O_spv)},
        {k3DRenderFS_W_O_spv, sizeof(k3DRenderFS_W_O_spv)},
        {k3DRenderVS_WR_O_spv, sizeof(k3DRenderVS_WR_O_spv)},
        {k3DEdgeBlockFS_O_spv, sizeof(k3DEdgeBlockFS_O_spv)},
        {k3DFinalPassEdgeFS_O_spv, sizeof(k3DFinalPassEdgeFS_O_spv)},
        {k3DEdgeBlockFS_U_spv, sizeof(k3DEdgeBlockFS_U_spv)},
        {k3DEdgeBlockFS_UO_spv, sizeof(k3DEdgeBlockFS_UO_spv)},
        {k3DEdgeBlockFS_N_spv, sizeof(k3DEdgeBlockFS_N_spv)},
        {k3DEdgeBlockFS_NO_spv, sizeof(k3DEdgeBlockFS_NO_spv)},
        {k3DEdgeTileVS_U_spv, sizeof(k3DEdgeTileVS_U_spv)},
        {k3DFinalPassEdgeFS_U_spv, sizeof(k3DFinalPassEdgeFS_U_spv)},
        {k3DFinalPassEdgeFS_UO_spv, sizeof(k3DFinalPassEdgeFS_UO_spv)},
        {k3DRenderVS_M_spv, sizeof(k3DRenderVS_M_spv)},
        {k3DRenderVS_W_M_spv, sizeof(k3DRenderVS_W_M_spv)},
        {k3DRenderVS_WR_M_spv, sizeof(k3DRenderVS_WR_M_spv)},
        {k3DRenderVS_O_M_spv, sizeof(k3DRenderVS_O_M_spv)},
        {k3DRenderVS_W_O_M_spv, sizeof(k3DRenderVS_W_O_M_spv)},
        {k3DRenderVS_WR_O_M_spv, sizeof(k3DRenderVS_WR_O_M_spv)},
    };
    for (int i = 0; i < Shader_Count; i++)
    {
        Shaders[i] = CreateShaderModule(ctx, blobs[i]);
        if (!Shaders[i]) return false;
    }

    if (!CreateLayouts())
        return false;

    if (!CreatePipelines())
        return false;

    memset(&ShaderConfig, 0, sizeof(ShaderConfig));
    static_assert((sizeof(ShaderConfig) & 15) == 0);

    // init textures for the clear bitmap
    {
        ImageDesc desc;
        desc.Width = 256;
        desc.Height = 256;
        desc.Usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

        desc.Format = VK_FORMAT_R8G8B8A8_UINT;
        if (!sched.CreateImage(ClearBitmapTex[0], desc)) return false;
        desc.Format = VK_FORMAT_R32_UINT;
        if (!sched.CreateImage(ClearBitmapTex[1], desc)) return false;

        // stands in for GL's texture 0 on unit 0 (never actually sampled)
        desc.Format = VK_FORMAT_R8G8B8A8_UINT;
        desc.Width = 1;
        desc.Height = 1;
        desc.Array = true;
        if (!sched.CreateImage(DummyTex, desc)) return false;
        u32 zero = 0;
        sched.Upload(DummyTex, 0, 0, 0, 1, 1, &zero, 4);

        // float sampler2DArray bindings need a float view
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        if (!sched.CreateImage(DummyFloatTex, desc)) return false;
        sched.Upload(DummyFloatTex, 0, 0, 0, 1, 1, &zero, 4);
    }

    // edge marking: the polygon ID of each DS pixel's block, at every scale
    {
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8_UNORM;
        desc.Width = 256;
        desc.Height = 192;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(EdgeBlockTex, desc)) return false;
        // the same with each DS pixel's colour (see EdgeMix)
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        if (!sched.CreateImage(EdgeBlockMixTex, desc)) return false;
    }

    // static clear plane vertex buffer, uploaded once like GL's ClearVertexBufferID
    if (!sched.CreateBuffer(ClearVtxBuf, sizeof(kClearVtx), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true))
        return false;
    memcpy(ClearVtxBuf.Map, kClearVtx, sizeof(kClearVtx));

    // GL default wrap mode of the texture objects
    for (int i = 0; i < 3; i++)
    {
        TexWrapS[i] = (i == 0) ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        TexWrapT[i] = TexWrapS[i];
    }

    Parent.OutputTex3D = &ColorBufferTex;

    // glEnable(GL_BLEND); glBlendEquationSeparate(GL_FUNC_ADD, GL_MAX);
    // (the equations are baked into every render pipeline)
    State.BlendEnable = true;

    return true;
}

void VKRenderer3D::DestroyScaledImages()
{
    Scheduler& sched = Parent.Sched;
    if (ColorBufferTex) sched.DestroyImage(ColorBufferTex);
    if (DepthBufferTex) sched.DestroyImage(DepthBufferTex);
    if (DepthBufferWTex) sched.DestroyImage(DepthBufferWTex);
    if (AttrBufferTex) sched.DestroyImage(AttrBufferTex);
    if (AttrIDTex) sched.DestroyImage(AttrIDTex);
    // (the scenes drawn between the frames: their images)
    for (Vulkan::Image* img : {&BetwDepthTex, &BetwDepthWTex, &BetwAttrTex, &BetwAttrIDTex})
        if (*img)
            sched.DestroyImage(*img);
    for (auto* set : {&BetweenMid, &BetweenMidBefore})
        for (auto& row : *set)
            for (Vulkan::Image& img : row)
                if (img)
                    sched.DestroyImage(img);
    if (AltColorTex) sched.DestroyImage(AltColorTex);
    if (AltDepthTex) sched.DestroyImage(AltDepthTex);
    if (AltDepthWTex) sched.DestroyImage(AltDepthWTex);
    if (AltAttrTex) sched.DestroyImage(AltAttrTex);
    if (AltAttrIDTex) sched.DestroyImage(AltAttrIDTex);
    for (ScaleSet& set : Spare)
    {
        Image* parked[] = {&set.Color, &set.Depth, &set.DepthW, &set.Attr, &set.AttrID,
                           &set.AltColor, &set.AltDepth, &set.AltDepthW, &set.AltAttr, &set.AltAttrID};
        for (Image* img : parked)
            if (*img) sched.DestroyImage(*img);
    }
    for (KeptFullPicture& f : KeptFull)
    {
        if (f.Img) sched.DestroyImage(f.Img);
        f.Low = VK_NULL_HANDLE;
    }
    DynLowMade = false;
    for (bool& made : DynDeepMade)
        made = false;
    DynWarmNext = 0;
    DynMakeOnMove = false;
}

void VKRenderer3D::DestroyAll()
{
    Context& ctx = Parent.Ctx;
    Scheduler& sched = Parent.Sched;
    if (!ctx.Device) return;

    sched.WaitIdle();
    Parent.Desc.Clear();

    Texcache.Reset();

    DestroyScaledImages();
    for (int i = 0; i < 2; i++)
        if (ClearBitmapTex[i]) sched.DestroyImage(ClearBitmapTex[i]);
    if (DummyTex) sched.DestroyImage(DummyTex);
    if (DummyFloatTex) sched.DestroyImage(DummyFloatTex);
    if (EdgeBlockTex) sched.DestroyImage(EdgeBlockTex);
    if (EdgeBlockMixTex) sched.DestroyImage(EdgeBlockMixTex);
    sched.DestroyBuffer(ClearVtxBuf);

    for (auto& it : RenderPipelines)
        vkDestroyPipeline(ctx.Device, it.second, nullptr);
    RenderPipelines.clear();
    LastPipe = {};
    UBOSetGen = 0;
    for (TexSetSlot& t : TexSetTable) t.Generation = 0;

    VkPipeline* pipes[] = {&ClearPlainPipeline[0], &ClearBitmapPipeline[0], &StencilClearPipeline[0],
                           &ClearPlainPipelineWR[0], &ClearBitmapPipelineWR[0], &StencilClearPipelineWR[0],
                           &ClearPlainPipeline[1], &ClearBitmapPipeline[1], &StencilClearPipeline[1],
                           &ClearPlainPipelineWR[1], &ClearBitmapPipelineWR[1], &StencilClearPipelineWR[1],
                           &ClearPlainPipeline[2], &ClearBitmapPipeline[2], &StencilClearPipeline[2],
                           &ClearPlainPipelineWR[2], &ClearBitmapPipelineWR[2], &StencilClearPipelineWR[2],
                           &FinalPassEdgePipeline[0], &FinalPassEdgePipeline[1], &FinalPassFogPipeline[0], &FinalPassFogPipeline[1],
                           &EdgeBlockPipeline[0], &EdgeBlockPipeline[1], &EdgeTilePipeline[0], &EdgeTilePipeline[1],
                           &FinalPassEdgePipeline[2], &EdgeBlockPipeline[2], &EdgeTilePipeline[2],
                           &EdgeBlockMixPipeline[0][0], &EdgeBlockMixPipeline[1][0], &EdgeBlockMixPipeline[2][0],
                           &EdgeBlockMixPipeline[0][1], &EdgeBlockMixPipeline[1][1], &EdgeBlockMixPipeline[2][1],
                           &EdgeTileMixPipeline[0], &EdgeTileMixPipeline[1], &EdgeTileMixPipeline[2],
                           &ClearPlainPipelineWA, &ClearBitmapPipelineWA,
                           &FinalPassFogPipelineWA[0], &FinalPassFogPipelineWA[1],
                           &FogTilePipeline[0], &FogTilePipeline[1], &FogTilePipelineWA[0], &FogTilePipelineWA[1]};
    for (VkPipeline* p : pipes)
    {
        if (*p) vkDestroyPipeline(ctx.Device, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }

    VkPipelineLayout* layouts[] = {&ClearPlainLayout, &ClearBitmapLayout, &RenderLayout, &FinalPassLayout, &EdgeTileLayout, &EdgeTileMixLayout};
    for (VkPipelineLayout* l : layouts)
    {
        if (*l) vkDestroyPipelineLayout(ctx.Device, *l, nullptr);
        *l = VK_NULL_HANDLE;
    }

    VkDescriptorSetLayout* setlayouts[] = {&UBOSetLayout, &EmptySetLayout, &RenderTexSetLayout, &TwoTexSetLayout, &TileMaskSetLayout, &TileMixSetLayout};
    for (VkDescriptorSetLayout* l : setlayouts)
    {
        if (*l) vkDestroyDescriptorSetLayout(ctx.Device, *l, nullptr);
        *l = VK_NULL_HANDLE;
    }

    for (int i = 0; i < Shader_Count; i++)
    {
        if (Shaders[i]) vkDestroyShaderModule(ctx.Device, Shaders[i], nullptr);
        Shaders[i] = VK_NULL_HANDLE;
    }

    sched.DestroyBuffer(ReuseReadback);
    if (ClearProbeColor) sched.DestroyImage(ClearProbeColor);
    for (int i = 0; i < 2; i++)
        if (ClearProbeDepth[i]) sched.DestroyImage(ClearProbeDepth[i]);
    if (ClearProbeReadback.Buf) sched.DestroyBuffer(ClearProbeReadback);
    ClearDepths.clear();
    ClearProbePending[0] = ClearProbePending[1] = false;
    InvalidateReuse();

    if (Parent.OutputTex3D == &ColorBufferTex)
        Parent.OutputTex3D = nullptr;
}

VKRenderer3D::~VKRenderer3D()
{
    StopSceneThread();
    DynClockStop();
    if (DynRes && DynStats)
        LogDynStats();
    DestroyAll();

    delete[] ClearBitmap[0];
    delete[] ClearBitmap[1];
}

void VKRenderer3D::Reset()
{
    DropSpeculation();
    // (a scene passed over belongs to the run before)
    SkipPending = false;
    DynBackToFull(true);
    // descriptor sets refer to the texture cache's image views
    Parent.Sched.WaitIdle();
    Parent.Desc.Clear();

    Texcache.Reset();
    Texcache.HoldTag = 0;
    DropKeptScenes();
    ShownTexSeq = ~(u64)0;
    ClearBitmapDirty = 0x3;
    InvalidateReuse();
}

void VKRenderer3D::SetBetterPolygons(bool betterpolygons)
{
    SetRenderSettings(ScaleFactor, betterpolygons);
}

void VKRenderer3D::SetScaleFactor(int scale)
{
    SetRenderSettings(scale, BetterPolygons);
}


void VKRenderer3D::SetRenderSettings(int scale, bool betterpolygons)
{
    DropSpeculation();
    DynBackToFull();
    DropKeptScenes();
    // (a new held scale sets the scale up again, see SetHeldScale())
    const bool held = HeldChanged;
    HeldChanged = false;
    if (betterpolygons == BetterPolygons && scale == ScaleFactor && !held)
        return;

    ScaleFactor = scale;
    BetterPolygons = betterpolygons;

    int neww = 256 * scale;
    int newh = 192 * scale;
    if (neww == ScreenW && newh == ScreenH && ColorBufferTex && !held)
        return;

    ScreenW = neww;
    ScreenH = newh;
    InvalidateReuse();

    Scheduler& sched = Parent.Sched;
    sched.WaitIdle();
    // descriptor sets refer to the old image views
    Parent.Desc.Clear();

    DestroyScaledImages();
    CreateScaledImages();

    // the dynamic resolution's second set, a step lower (from 3x on: at 2x
    // the lower scale would be the DS's own), and the deep step's levels
    // under that (from 4x on), down to 2x (see DynLevel)
    FullScale = ImageScale = scale;
    LowScale = 0;
    DynLevels = 1;
    DynLevel[0] = scale;
    for (int i = 1; i < kDynMaxLevels; i++)
        DynLevel[i] = 0;
    for (auto& places : DynPlaces)
        for (DynPlaceSet& h : places)
            h.Count = 0;
    DynShownScale = 0;
    DynDearRun = 0;
    DynRes = false;
    DynLowMade = DynMakeWanted = DynMakeFailed = false;
    for (int i = 0; i < kDynMaxLevels; i++)
        DynDeepMade[i] = DynDeepFailed[i] = false;
    DynMakeSet = 1;
    DynWarmNext = 0;
    DynDeepReset();
    DynHeldBits = DynRoomBits = DynAheadBits = 0;
    DynFreeRun = DynNeedLeft = DynStandRun = DynAheadOff = 0;
    DynStarveReset();
    DynStarveHold = 0;
    DynStarveHoldLen = 600;
    DynTryReset();
    DynGainState = 0;
    DynFullOutUs = DynLowOutUs = 0;
    DynLowOutCount = 0;
    DynAlwaysLow = DynLowByEnv;
    DynAlwaysDeep = DynDeepByEnv;
    HeldLevel = 0;
    if (DynWanted && scale >= 3)
    {
        LowScale = DynChainNext(scale);
        DynLevel[DynLevels++] = LowScale;
        while (DynDeep && scale >= 4 && DynLevels < kDynMaxLevels && DynLevel[DynLevels - 1] > 2)
        {
            DynLevel[DynLevels] = DynChainNext(DynLevel[DynLevels - 1]);
            DynLevels++;
        }
        // The frontend's held scale (SetHeldScale()): every scene at that
        // level, as MELONDS_VK_DYNRES=low draws them at the lower scale and
        // =deep at the last level (the capture rule stays: a frame that
        // captures shows a scene of the renderer's scale). A level between
        // those two is not one the walk stays on: no hold then
        for (int i = 1; i < DynLevels && HeldScale > 0 && !HeldLevel; i++)
            if (DynLevel[i] == HeldScale && (i == 1 || i == DynLevels - 1))
                HeldLevel = i;
        if (HeldLevel)
        {
            DynAlwaysLow = true;
            DynAlwaysDeep = DynAlwaysDeep || HeldLevel > 1;
            Log(LogLevel::Info, "VKRenderer3D: every scene at %dx, the output at %dx\n", HeldScale, scale);
        }
        if (scale > 4)
        {
            std::string chain;
            for (int i = 0; i < DynLevels; i++)
                chain += (i ? " " : "") + std::to_string(DynLevel[i]) + "x";
            Log(LogLevel::Info, "VKRenderer3D dynres: the scales %s\n", chain.c_str());
        }
        // (made behind the first scenes, or when the need first shows, see
        // DynMakeLow() and DynMakeEarly)
        if (!(DynLazy && DynNeed && !DynAlwaysLow && !DynCycle))
        {
            DynLowMade = DynCreateLowSet(1);
            if (!DynLowMade)
            {
                Log(LogLevel::Error, "VKRenderer3D: no images for the lower scale, dynamic resolution off\n");
                LowScale = 0;
                DynLevels = 1;
            }
            else if (DynAlwaysDeep || DynCycle || !DynLazy)
            {
                // (every level of the deep step: the testing modes walk them all)
                for (int set = 2; set < DynLevels; set++)
                {
                    DynDeepMade[set] = DynCreateLowSet(set);
                    if (!DynDeepMade[set])
                    {
                        Log(LogLevel::Error, "VKRenderer3D: no images for the %dx step, %dx is the last\n", DynLevel[set], DynLevel[set - 1]);
                        DynDeepFailed[set] = true;
                        break;
                    }
                }
            }
        }
        DynRes = LowScale != 0;
    }
    if (DynRes && (DynNeed || DynStats))
        DynClockStart();
    else
        DynClockStop();
}

// A lower scale's set of images at start-up, into its parked entry (the
// warm-up passes use them first, see WarmUpPasses())
bool VKRenderer3D::DynCreateLowSet(int set)
{
    const int build = ScaleFactor, image = ImageScale;
    BuildAt(DynScaleOfSet(set));
    ImagesAt(DynScaleOfSet(set));
    const bool ok = CreateScaledImages();
    BuildAt(build);
    ImagesAt(image);
    return ok;
}

// a set is wanted: made from the next scene on (the lower scale's first)
void VKRenderer3D::DynWantSet(int set)
{
    // (the levels are made in order: a level above it that is not made yet
    // comes first, and nothing under one that could not be made)
    for (int s = 1; s < set && s < DynLevels; s++)
    {
        if (DynSetMade(s))
            continue;
        if (DynSetDone(s))
            return;
        set = s;
        break;
    }
    if (set < 1 || set >= DynLevels || DynSetDone(set))
        return;
    // (a set in the making is finished first)
    if (DynMakeWanted && DynMakeSet != set && !DynSetDone(DynMakeSet))
        return;
    if (DynMakeSet != set)
        DynWarmNext = 0;
    DynMakeSet = set;
    DynMakeWanted = true;
}

// The need showed for the first time (DynAfterScene()): the lower scale's
// images, behind the submissions of the scenes from then on, one image per
// scene, then the first use of each, one pass per scene (creating and
// warming the whole set at once took 8.8 ms on the RG DS and the frame
// behind it lost its vblank; all the first uses in one submission were 13
// to 19 ms of GPU and cost the next frame's vblank too)
void VKRenderer3D::DynMakeLow()
{
    const int target = DynScaleOfSet(DynMakeSet);
    if (!DynRes || !target || DynSetDone(DynMakeSet) || ScaleFactor != ImageScale || ScaleFactor == target ||
        DynHidden || DynUpPending)
    {
        // (the set is done, or waits for a scene with both sides at one
        // scale, other than its own)
        if (!DynRes || !target || DynSetDone(DynMakeSet))
            DynMakeWanted = false;
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    Scheduler& sched = Parent.Sched;
    const bool alt = ReuseMode != Reuse_Off && !NoReuseAlt;
    // (the set's side in place while its images are made; the optional
    // images are made where the set in use has them)
    const int from = ScaleFactor;
    ScaleSet& was = Spare[DynSetOf(from)];
    BuildAt(target);
    ImagesAt(target);
    Kept[0].Valid = Kept[1].Valid = false;
    ImageDesc desc;
    desc.Width = ScreenW;
    desc.Height = ScreenH;
    const VkImageUsageFlags colour = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const VkImageUsageFlags depth = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    // the same images as CreateScaledImages(), EnsureWDepth() and
    // EnsureAltImages() make: the first one that is missing
    struct { Image* Img; VkFormat Format; VkImageUsageFlags Usage; bool Wanted; } list[] =
    {
        {&ColorBufferTex, VK_FORMAT_R8G8B8A8_UNORM, colour | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, true},
        {&DepthBufferTex, DepthFormat, depth, true},
        {&AttrBufferTex, VK_FORMAT_R8G8B8A8_UNORM, colour, true},
        {&AttrIDTex, VK_FORMAT_R8_UNORM, colour, (bool)was.AttrID},
        {&DepthBufferWTex, WDepthFormat, depth, (bool)was.DepthW && WDepthFormat != VK_FORMAT_UNDEFINED},
        {&AltColorTex, VK_FORMAT_R8G8B8A8_UNORM, colour | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, alt},
        {&AltDepthTex, DepthFormat, depth, alt},
        {&AltAttrTex, VK_FORMAT_R8G8B8A8_UNORM, colour, alt},
        {&AltAttrIDTex, VK_FORMAT_R8_UNORM, colour, alt && (bool)was.AttrID},
    };
    bool ok = true, made = false;
    for (auto& e : list)
    {
        if (!e.Wanted || *e.Img)
            continue;
        desc.Format = e.Format;
        desc.Usage = e.Usage;
        ok = sched.CreateImage(*e.Img, desc);
        made = true;
        break;
    }
    bool warmed = false;
    if (ok && !made)
    {
        // all there: the first use of each, the next pass of the list
        const bool altset = AltColorTex && AltDepthTex && AltAttrTex;
        struct { const char* Name; Image* C0; Image* C1; Image* D; bool Wanted; } passes[] =
        {
            {"warm-3d", &ColorBufferTex, &AttrBufferTex, &DepthBufferTex, true},
            {"warm-3d-attrid", &ColorBufferTex, &AttrIDTex, &DepthBufferTex, (bool)AttrIDTex},
            {"warm-3d-color", &ColorBufferTex, nullptr, &DepthBufferTex, true},
            {"warm-3d-fogedge", &ColorBufferTex, nullptr, nullptr, true},
            {"warm-3d-wdepth", &ColorBufferTex, &AttrBufferTex, &DepthBufferWTex, (bool)DepthBufferWTex},
            {"warm-3d-wdepth-attrid", &ColorBufferTex, &AttrIDTex, &DepthBufferWTex, DepthBufferWTex && AttrIDTex},
            {"warm-3d-wdepth-color", &ColorBufferTex, nullptr, &DepthBufferWTex, (bool)DepthBufferWTex},
            {"warm-3d-alt", &AltColorTex, &AltAttrTex, &AltDepthTex, altset},
            {"warm-3d-alt-attrid", &AltColorTex, &AltAttrIDTex, &AltDepthTex, altset && AltAttrIDTex},
            {"warm-3d-alt-color", &AltColorTex, nullptr, &AltDepthTex, altset},
        };
        const int count = (int)(sizeof(passes) / sizeof(passes[0]));
        while (DynWarmNext < count && !passes[DynWarmNext].Wanted)
            DynWarmNext++;
        if (DynWarmNext < count)
        {
            const auto& w = passes[DynWarmNext++];
            Parent.WarmUpPass(w.Name, w.C0, 0, w.C1, 0, w.D);
            warmed = true;
        }
        while (DynWarmNext < count && !passes[DynWarmNext].Wanted)
            DynWarmNext++;
        if (DynWarmNext >= count)
        {
            if (DynMakeSet == 1)
                DynLowMade = true;
            else
                DynDeepMade[DynMakeSet] = true;
            DynMakeWanted = false;
            DynWarmNext = 0;
            if (DynMakeSet == 1)
            {
                DynMakeOnMove = false;
                DynLowUsedFrame = ReuseCount.Frames;
            }
        }
    }
    if (!ok)
    {
        for (auto& e : list)
            if (*e.Img) sched.DestroyImage(*e.Img);
        if (DynMakeSet == 1)
            DynMakeFailed = true;
        else
            DynDeepFailed[DynMakeSet] = true;
        DynMakeWanted = false;
        DynWarmNext = 0;
        if (DynMakeSet == 1)
            Log(LogLevel::Error, "VKRenderer3D: no images for the lower scale, the full scale stays\n");
        else
            Log(LogLevel::Error, "VKRenderer3D: no images for the %dx step, %dx is the last\n", target, DynScaleOfSet(DynMakeSet - 1));
    }
    BuildAt(from);
    ImagesAt(from);
    const u64 us = (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    DynMakeUs += us;
    DynMakeMaxUs = std::max(DynMakeMaxUs, us);
    // (the pass goes to the GPU now: its first touch of the images is not
    // to wait for the next frame's work)
    if (warmed)
        Parent.Scene3DDone(false);
    if (!DynMakeWanted && DynSetDone(DynMakeSet) && ok)
    {
        if (DynStats)
            Log(LogLevel::Info, "VKRenderer3D dynres: the %dx images made by frame %llu, %.2f ms in all, %.2f ms at most behind one scene\n", target,
                (unsigned long long)ReuseCount.Frames, (double)DynMakeUs / 1000.0, (double)DynMakeMaxUs / 1000.0);
        DynMakeUs = DynMakeMaxUs = 0;
    }
}

// The lower scale's images back to the system (see DynIdleFrames); the
// caller has the scheduler and both sides are at the full scale
void VKRenderer3D::DynFreeLow()
{
    Scheduler& sched = Parent.Sched;
    for (int k = 1; k < kDynMaxLevels; k++)
    {
        ScaleSet& set = Spare[k];
        Image* parked[] = {&set.Color, &set.Depth, &set.DepthW, &set.Attr, &set.AttrID,
                           &set.AltColor, &set.AltDepth, &set.AltDepthW, &set.AltAttr, &set.AltAttrID};
        for (Image* img : parked)
            if (*img) sched.DestroyImage(*img);
        set.Kept[0].Valid = set.Kept[1].Valid = false;
        for (auto& st : set.Steps)
            st = OutputStep();
        set.StepNext = 0;
    }
    DynLowMade = false;
    for (bool& made : DynDeepMade)
        made = false;
    DynMakeSet = 1;
    DynWarmNext = 0;
    DynMakeWanted = false;
    DynMakeOnMove = true;
    DynMakeUs = DynMakeMaxUs = 0;
    DynFreed++;
    if (DynStats)
        Log(LogLevel::Info, "VKRenderer3D dynres: the %dx images given back at frame %llu\n", LowScale, (unsigned long long)ReuseCount.Frames);
}

bool VKRenderer3D::DynHeldMet() const
{
    return (DynHeldBits & 0x0F) == 0x0F || __builtin_popcount(DynHeldBits) >= kDynNeedOf;
}

bool VKRenderer3D::DynNeedMet() const
{
    return DynNeedLeft > 0 || DynHeldMet() || DynAheadMet() ||
           (DynOutGains() && __builtin_popcount(DynRoomBits) >= kDynNeedOf);
}

static s64 DynNowUs()
{
    return (s64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void VKRenderer3D::DynClockStart()
{
    if (DynClockThread.joinable())
        return;
    DynClockQuit = false;
    DynClockCount = 0;
    for (DynSample& sm : DynSamples)
        sm = DynSample();
    DynClockThread = std::thread([this] { DynClockMain(); });
}

void VKRenderer3D::DynClockStop()
{
    if (!DynClockThread.joinable())
        return;
    {
        std::lock_guard<std::mutex> lock(DynClockMutex);
        DynClockQuit = true;
    }
    DynClockWake.notify_all();
    DynClockThread.join();
}

// Stamps the time the GPU was done with each tick it is given (they come in
// rising order): the scenes' submissions and the one ahead of each
void VKRenderer3D::DynClockMain()
{
    Vulkan::RendererThreadStarted("mn-3dclock");
    VkSemaphore timeline = Parent.Sched.TimelineSemaphore();
    std::unique_lock<std::mutex> lock(DynClockMutex);
    for (;;)
    {
        DynClockWake.wait(lock, [this] { return DynClockCount || DynClockQuit; });
        if (DynClockQuit) break;
        const u64 tick = DynClockTicks[0];
        lock.unlock();
        VkSemaphoreWaitInfo wi {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wi.semaphoreCount = 1;
        wi.pSemaphores = &timeline;
        wi.pValues = &tick;
        // (in steps, to see a stop)
        const VkResult res = vkWaitSemaphores(Parent.Ctx.Device, &wi, 50ull * 1000 * 1000);
        const s64 now = DynNowUs();
        lock.lock();
        if (res == VK_TIMEOUT)
            continue;
        DynClockCount--;
        for (int i = 0; i < DynClockCount; i++)
            DynClockTicks[i] = DynClockTicks[i + 1];
        for (DynSample& sm : DynSamples)
        {
            if (sm.OutTick == tick) sm.OutDoneUs = now;
            if (sm.Tick == tick) sm.DoneUs = now;
            else if (sm.Tick == tick + 1) sm.PrevDoneUs = now;
        }
    }
}

void VKRenderer3D::DynStarveReset()
{
    DynStarveCount = DynStarveHead = 0;
    DynStarveTimed = DynStarveBound = DynStarveMoving = 0;
    DynSceneStarve = false;
}

// ---- the way back up by a try (see the header) ----
void VKRenderer3D::DynTryReset()
{
    DynTryArmed = DynTryMarking = DynTryGo = false;
    DynTryGoKind = DynTryKind = 0;
    DynTryBarUs = DynTryBarFullUs = 0;
    DynTryPassUs = DynTryPrevUs = DynTryFullUs = DynTryFullPrevUs = 0;
    DynTrySamples = DynTryFullSamples = DynTryRun = 0;
    DynTryWait = kDynTryCalm;
    DynTryWatch = DynTryLate = 0;
    DynTryLateLen = kDynTryLate;
    DynTryStandLen = kDynTryStand;
    DynTryMovedFrame = ReuseCount.Frames;
}

void VKRenderer3D::DynTryWentDown(bool armed, bool evidence)
{
    // (each level's pass is held against the period afresh)
    DynOverReset();
    DynTryGo = false;
    DynTryGoKind = 0;
    DynTrySamples = DynTryRun = 0;
    DynTryPassUs = DynTryPrevUs = 0;
    DynTryLate = 0;
    DynTryMovedFrame = ReuseCount.Frames;
    if (!DynTry)
        return;
    // (a try ends here; failed where the frames were short of time)
    const bool failed = DynTryWatch > 0 && evidence;
    DynTryWatch = 0;
    if (failed)
    {
        DynTryFails++;
        if (DynTryKind == 3)
            DynTryStandLen = std::min(DynTryStandLen * 2, kDynTryLateMax);
        else
            DynTryWait = std::min(DynTryWait * 2, kDynTryWaitMax);
        // (and a stretch that just showed it is short waits twice as long
        // for its late try)
        DynTryLateLen = std::min(DynTryLateLen * 2, kDynTryLateMax);
    }
    DynTryArmed = armed;
    // (the bar: this stretch at the full scale now, at the lower scale
    // once its first scenes are timed)
    DynTryMarking = armed && evidence;
    if (DynTryMarking && DynTryFullSamples >= 3)
        DynTryBarFullUs = DynTryBarFullUs ? std::min(DynTryBarFullUs, DynTryFullUs) : DynTryFullUs;
    if (armed)
        (evidence ? DynTryDowns : DynTryKeptDowns)++;
    if (DynTrace)
        Log(LogLevel::Info, "dynres try: frame %llu down%s%s, wait %d, late after %d, standing after %d, bar %.2f ms (%.2f ms at %dx)\n",
            (unsigned long long)ReuseCount.Frames, !armed ? "" : evidence ? " for want of frame time" : " by the kept need of a stretch as heavy",
            failed ? " (the try failed)" : "", DynTryWait, DynTryLateLen, DynTryStandLen,
            (double)DynTryBarUs / 1000.0, (double)DynTryBarFullUs / 1000.0, FullScale);
}

void VKRenderer3D::DynTryWentUp()
{
    if (DynTryGo && DynTry)
    {
        DynTryWatch = kDynTryWatch;
        DynTryKind = DynTryGoKind;
        DynTryUps[DynTryKind & 3]++;
        // (the full scale shows afresh whether it is short, see the header;
        // a walk's need stays for the standing try)
        if (DynTryKind != 3)
        {
            DynNeedLeft = 0;
            DynNeedHeld = false;
            DynHeldBits = DynRoomBits = DynAheadBits = 0;
            DynAheadOff = kDynAheadOff;
        }
        if (DynTrace)
            Log(LogLevel::Info, "dynres try: frame %llu up (%s), pass %.2f ms against the bar %.2f ms\n", (unsigned long long)ReuseCount.Frames,
                DynTryKind == 1 ? "lighter" : DynTryKind == 2 ? "late" : "standing", (double)DynTryPassUs / 1000.0, (double)DynTryBarUs / 1000.0);
    }
    DynTryGo = false;
    DynTryGoKind = 0;
    DynTryArmed = DynTryMarking = false;
    DynTryRun = 0;
    DynTryLate = 0;
    DynTryFullUs = DynTryFullPrevUs = 0;
    DynTryFullSamples = 0;
}

void VKRenderer3D::DynTryLasted()
{
    if (DynTryKind == 3)
        DynTryStandLen = kDynTryStand;
    else
        DynTryWait = kDynTryCalm;
    DynTryLateLen = kDynTryLate;
    // (a scene of this weight fits: the bars lie over it)
    if (DynTryBarFullUs > 0 && DynTryFullSamples >= 3 && DynTryFullUs * 10 > DynTryBarFullUs * 8)
    {
        const s64 was = DynTryBarFullUs;
        DynTryBarFullUs = DynTryFullUs * 10 / 8 + 1;
        // (the lower scale's by the same measure)
        if (DynTryBarUs > 0)
            DynTryBarUs = DynTryBarUs * DynTryBarFullUs / was;
    }
    if (DynTrace)
        Log(LogLevel::Info, "dynres try: frame %llu the try lasted, bar %.2f ms (%.2f ms at %dx)\n", (unsigned long long)ReuseCount.Frames,
            (double)DynTryBarUs / 1000.0, (double)DynTryBarFullUs / 1000.0, FullScale);
}

// ---- the deep step (see the header) ----
void VKRenderer3D::DynDeepReset()
{
    for (DynDeepStep& d : DynDeepAt)
        d = DynDeepStep();
    DynDeepGo = false;
    DynDeepGoKind = 0;
}

// the frames at step p's middle level are short of time by the GPU, at a
// rate (see the header; behind a try from step p's lower level, two
// vblanks are enough)
bool VKRenderer3D::DynDeepStarved(int p) const
{
    if (p < 2 || p >= DynLevels)
        return false;
    const DynDeepStep& d = DynDeepAt[p];
    const double period = Parent.DisplayPeriod();
    const bool watch = d.Watch > 0;
    if (period <= 0.0 || DynStarveScale != DynLevel[p - 1] || DynStarveCount < (watch ? kDynTryFast : kDynStarveFast))
        return false;
    // (testing: every stretch of the middle level counts as short)
    if (DynDeepEager)
        return true;
    if (DynStarveTimed < (watch ? 4u : (u32)kDynStarveFast) || DynStarveBound * 4 < DynStarveTimed * 3)
        return false;
    const double late = DynStarveLate();
    if (watch)
        return late >= 1.6;
    // four vblanks or more, at four a second or more; or one a second
    // over the whole count (about four seconds of scenes)
    const double scenes = (double)DynStarveCount;
    return late >= 4.2 && (late * kDynDeepFastRate >= scenes ||
                           (DynStarveCount >= kDynStarveRing - 16 && late * kDynDeepRate >= scenes));
}

void VKRenderer3D::DynDeepWentDown(int p)
{
    if (p < 2 || p >= DynLevels)
        return;
    DynOverReset();
    DynDeepStep& d = DynDeepAt[p];
    // (a try ends here, failed)
    const bool failed = d.Watch > 0;
    d.Watch = 0;
    DynDeepDowns++;
    if (failed)
    {
        DynDeepFails++;
        d.Wait = std::min(d.Wait * 2, kDynTryWaitMax);
        d.LateLen = std::min(d.LateLen * 2, kDynTryLateMax);
    }
    // (the bar: this stretch at the middle level now, at the lower one
    // once its first scenes are timed)
    d.Marking = true;
    if (d.MidSamples >= 3)
        d.BarMidUs = d.BarMidUs ? std::min(d.BarMidUs, d.MidUs) : d.MidUs;
    DynDeepGo = false;
    DynDeepGoKind = 0;
    d.Run = d.Samples = 0;
    d.PassUs = d.PrevUs = 0;
    d.Late = 0;
    // (the middle level's own try counts its light scenes afresh: the lower
    // scale's, or the step above's)
    if (p == 2)
        DynTryRun = 0;
    else
        DynDeepAt[p - 1].Run = 0;
    // (and the level arrived at is the next step's middle one)
    DynDeepMidStart(p + 1);
    if (DynTrace)
        Log(LogLevel::Info, "dynres deep: frame %llu down to %dx%s%s, wait %d, late after %d, bar %.2f ms (%.2f ms at %dx)\n",
            (unsigned long long)ReuseCount.Frames, DynLevel[p], " for want of frame time",
            failed ? " (the try failed)" : "", d.Wait, d.LateLen, (double)d.BarUs / 1000.0,
            (double)d.BarMidUs / 1000.0, DynLevel[p - 1]);
}

void VKRenderer3D::DynDeepWentUp(int p, bool trying)
{
    if (p < 2 || p >= DynLevels)
        return;
    DynDeepStep& d = DynDeepAt[p];
    if (trying)
    {
        d.Watch = kDynTryWatch;
        d.Kind = DynDeepGoKind;
        DynDeepUps++;
        if (DynTrace)
            Log(LogLevel::Info, "dynres deep: frame %llu up to %dx (%s), pass %.2f ms against the bar %.2f ms\n", (unsigned long long)ReuseCount.Frames,
                DynLevel[p - 1], d.Kind == 1 ? "lighter" : "late", (double)d.PassUs / 1000.0, (double)d.BarUs / 1000.0);
    }
    else if (DynTrace)
        Log(LogLevel::Info, "dynres deep: frame %llu up to %dx\n", (unsigned long long)ReuseCount.Frames, DynLevel[p - 1]);
    DynDeepGo = false;
    DynDeepGoKind = 0;
    d.Run = d.Late = 0;
    DynDeepMidStart(p);
}

void VKRenderer3D::DynDeepLasted(int p)
{
    if (p < 2 || p >= DynLevels)
        return;
    DynDeepStep& d = DynDeepAt[p];
    DynDeepLasts++;
    d.Wait = kDynTryCalm;
    d.LateLen = kDynTryLate;
    // (a stretch of this weight fits at the middle level: the bars lie over it)
    if (d.BarMidUs > 0 && d.MidSamples >= 3 && d.MidUs * 10 > d.BarMidUs * 8)
    {
        const s64 was = d.BarMidUs;
        d.BarMidUs = d.MidUs * 10 / 8 + 1;
        if (d.BarUs > 0)
            d.BarUs = d.BarUs * d.BarMidUs / was;
    }
    if (DynTrace)
        Log(LogLevel::Info, "dynres deep: frame %llu the try lasted, bar %.2f ms (%.2f ms at %dx)\n", (unsigned long long)ReuseCount.Frames,
            (double)d.BarUs / 1000.0, (double)d.BarMidUs / 1000.0, DynLevel[p - 1]);
}

// the build side went up to a scale (the full one, or from a deep step's
// lower level to its middle one); trying: by a try
void VKRenderer3D::DynWentUpTo(int scale, bool trying)
{
    DynOverReset();
    const int level = DynSetOf(scale);
    if (level >= 1 && level + 1 < DynLevels)
    {
        DynDeepWentUp(level + 1, trying);
        return;
    }
    DynTryWentUp();
    // (what the deep steps timed belongs to the stretch that ends here)
    DynDeepGo = false;
    DynDeepGoKind = 0;
    for (int p = 2; p < kDynMaxLevels; p++)
    {
        DynDeepStep& d = DynDeepAt[p];
        d.Watch = 0;
        d.Run = d.Late = 0;
        d.Samples = 0;
        d.PassUs = d.PrevUs = 0;
        d.Marking = false;
        DynDeepMidStart(p);
    }
}

// one more scene of a stretch of heavy scenes at the full scale went to the
// GPU (see the header)
void VKRenderer3D::DynStarveStepped(s64 now)
{
    const double period = Parent.DisplayPeriod();
    const u64 frame = ReuseCount.Frames;
    if (DynStarveCount)
    {
        const DynStarveStep& last = DynStarveSteps[(DynStarveHead + kDynStarveRing - 1) % kDynStarveRing];
        const u64 frames = frame - last.Frame;
        const double late = (double)(now - last.Us) - (double)frames * period;
        // (a stall, a pause, a game that stopped drawing for a while, or a
        // run that is not paced by the display: nothing of a rate in that)
        if (frames < 1 || frames > 4 || (period > 0.0 && (late > 1.6 * period || late < -1.6 * period)))
            DynStarveReset();
    }
    DynStarveSteps[DynStarveHead].Us = now;
    DynStarveSteps[DynStarveHead].Frame = frame;
    DynStarveHead = (DynStarveHead + 1) % kDynStarveRing;
    if (DynStarveCount < kDynStarveRing)
        DynStarveCount++;
}

double VKRenderer3D::DynStarveLate() const
{
    const double period = Parent.DisplayPeriod();
    if (period <= 0.0 || DynStarveCount < 2)
        return 0.0;
    const DynStarveStep& first = DynStarveSteps[(DynStarveHead + kDynStarveRing - DynStarveCount) % kDynStarveRing];
    const DynStarveStep& last = DynStarveSteps[(DynStarveHead + kDynStarveRing - 1) % kDynStarveRing];
    return ((double)(last.Us - first.Us) - (double)(last.Frame - first.Frame) * period) / period;
}

bool VKRenderer3D::DynStarved() const
{
    const double period = Parent.DisplayPeriod();
    if (!DynStarveMode || DynStarveCount < (DynTryWatch > 0 ? kDynTryFast : kDynStarveFast))
        return false;
    const bool fast = DynStarveCount < kDynStarveMin;
    // (testing: every such stretch counts, with or without a display)
    if (DynStarveMode == 3)
        return !fast;
    if (period <= 0.0)
        return false;
    if (DynStarveMode == 2 && !DynOutGains())
        return false;
    // (behind a try: two vblanks late in the scenes since are enough, see
    // the header)
    if (DynTryWatch > 0 && DynStarveTimed >= 4 && DynStarveBound * 4 >= DynStarveTimed * 3 && DynStarveLate() >= 1.6)
        return true;
    // (there and in capture frames the moving camera has no rule of its own)
    const u32 moving = DynLateOfAll() ? 0 : DynStarveMoving;
    // (scenes the GPU is not free of, and a camera that stands: the moving
    // one has its own rule)
    if (fast)
    {
        // (a short stretch: only when it is far over, see the header)
        if (DynStarveTimed < (u32)kDynStarveFast || DynStarveBound * 4 < DynStarveTimed * 3 || moving * 8 > DynStarveTimed)
            return false;
    }
    else if (DynStarveTimed < 16 || DynStarveBound * 2 < DynStarveTimed || moving * 8 > DynStarveTimed)
        return false;
    const DynStarveStep& first = DynStarveSteps[(DynStarveHead + kDynStarveRing - DynStarveCount) % kDynStarveRing];
    const DynStarveStep& last = DynStarveSteps[(DynStarveHead + kDynStarveRing - 1) % kDynStarveRing];
    const double late = (double)(last.Us - first.Us) - (double)(last.Frame - first.Frame) * period;
    return late >= (fast ? 3.2 : 1.6) * period;
}

// The scene being looked at (DynAfterScene()) and the work since the scene
// before: a first-use cost of its own, or one the scene before carried (the
// output behind it, the first use of an image made behind it), only within
// kDynQuiet frames of a reset (see DynScenePolluted in the header)
void VKRenderer3D::DynLookForFirstUse()
{
    const u64 pipes = Vulkan::PipelinesMade.load(std::memory_order_relaxed);
    const u64 images = Vulkan::ImagesMade.load(std::memory_order_relaxed);
    const u64 texels = Vulkan::TexelsUploaded.load(std::memory_order_relaxed);
    // (and a warm pass: the lower scales' images made behind the scenes take
    // their first use there, 1 to 2 ms of GPU each that make the scene look
    // held; with MELONDS_VK_DYNRES_LOADSTEP=0 they are not looked at)
    const u64 warms = DynLoadStep ? Vulkan::WarmPassesRun.load(std::memory_order_relaxed) : 0;
    const bool dirty = pipes != DynSeenPipelines || images != DynSeenImages || texels - DynSeenTexels >= kDynBulkTexels ||
                       warms != DynSeenWarms || DynRestoreScenes > 0;
    DynSeenWarms = warms;
    DynSeenPipelines = pipes;
    DynSeenImages = images;
    DynSeenTexels = texels;
    if (DynRestoreScenes > 0)
        DynRestoreScenes--;
    DynScenePolluted = !DynQuietOld && DynLoadLeft > 0 && (dirty || DynDirtyLast);
    DynDirtyLast = dirty;
    DynPollutedScenes += DynScenePolluted ? 1 : 0;
    if (!DynCleanSeen && DynQuiet <= 0 && !DynScenePolluted)
    {
        DynCleanSeen = true;
        DynCleanFromFrame = ReuseCount.Frames;
        if (DynStats)
            Log(LogLevel::Info, "VKRenderer3D dynres: scenes count again from frame %llu (%llu left out for first-use costs so far)\n",
                (unsigned long long)ReuseCount.Frames, (unsigned long long)DynPollutedScenes);
    }
}

// The scene DynAfterScene() looked at went to the GPU with `tick`
void VKRenderer3D::DynSceneSubmitted(u64 tick)
{
    DynScenePending = false;
    if (!DynClockThread.joinable() || !tick)
        return;
    const s64 now = DynNowUs();
    if (DynSceneStarve)
    {
        DynSceneStarve = false;
        DynStarveStepped(now);
    }
    {
        std::lock_guard<std::mutex> lock(DynClockMutex);
        const int cap = (int)(sizeof(DynClockTicks) / sizeof(DynClockTicks[0]));
        if (DynClockCount + 2 > cap)
            return;
        const u64 last = DynClockCount ? DynClockTicks[DynClockCount - 1] : 0;
        if (tick <= last)
            return;
        DynSample& sm = DynSamples[DynSampleNext];
        DynSampleNext = (DynSampleNext + 1) % kDynSamples;
        sm = DynSample();
        sm.Tick = tick;
        sm.SubmitUs = now;
        sm.Scale = DynSceneScale;
        sm.Dear = DynSceneDear;
        sm.Tiles = DynSceneTiles;
        sm.Fill = DynSceneFill;
        sm.Polluted = DynScenePolluted;
        sm.Read = false;
        if (tick - 1 > last)
            DynClockTicks[DynClockCount++] = tick - 1;
        DynClockTicks[DynClockCount++] = tick;
    }
    DynClockWake.notify_one();
}

void VKRenderer3D::DynOutputSubmitted(u64 tick)
{
    // the scale of the picture this frame shows (the scene thread is joined
    // here): never two steps from the last frame's, see the deep step
    if (DynRes && ImageScale != DynShownScale) [[unlikely]]
    {
        if (DynShownScale)
        {
            DynShownChanges++;
            // (two levels of the chain or more apart)
            const int was = DynSetOf(DynShownScale), now = DynSetOf(ImageScale);
            if (now - was >= 2)
                DynShownSkipsDown++;
            if (was - now >= 2)
                DynShownSkipsUp++;
            if (was - now >= 2)
                DynJumpWhyCount[DynJumpWhy]++;
            if (DynTrace)
                Log(LogLevel::Info, "dynres shown: frame %llu %dx -> %dx%s\n", (unsigned long long)ReuseCount.Frames, DynShownScale, ImageScale,
                    now - was >= 2 || was - now >= 2 ? " (two steps)" : "");
        }
        DynShownScale = ImageScale;
    }
    DynJumpWhy = Why_None;
    if (!DynClockThread.joinable())
        return;
    const s64 now = DynNowUs();
    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(DynClockMutex);
        const int cap = (int)(sizeof(DynClockTicks) / sizeof(DynClockTicks[0]));
        for (DynSample& sm : DynSamples)
        {
            if (sm.Read || !sm.Tick || sm.OutUs)
                continue;
            sm.OutUs = now;
            // (the output's own end, see DynOutGains())
            const u64 last = DynClockCount ? DynClockTicks[DynClockCount - 1] : 0;
            if (tick > sm.Tick && tick >= last && DynClockCount < cap)
            {
                sm.OutTick = tick;
                if (tick > last)
                {
                    DynClockTicks[DynClockCount++] = tick;
                    queued = true;
                }
            }
        }
    }
    if (queued)
        DynClockWake.notify_one();
}

// What the samples that are complete say (see the header): the held scenes
// in a row at the full scale, the scenes in a row the full scale would not
// hold at the lower one
void VKRenderer3D::DynReadSamples()
{
    if (!DynClockThread.joinable())
        return;
    const s64 now = DynNowUs();
    std::lock_guard<std::mutex> lock(DynClockMutex);
    for (int i = 0; i < kDynSamples; i++)
    {
        DynSample& sm = DynSamples[(DynSampleNext + i) % kDynSamples];
        if (sm.Read || !sm.Tick || !sm.OutUs)
            continue;
        // (still on the GPU: read once it is done, or as it stands when
        // that takes two frames)
        if ((!sm.DoneUs || (sm.OutTick && !sm.OutDoneUs)) && now - sm.OutUs < 33000)
            continue;
        sm.Read = true;
        if (DynQuiet > 0 || sm.Polluted)
            continue;
        if (!sm.Dear)
        {
            // (a light scene: what was seen ahead belongs to another place)
            if (sm.Scale == FullScale)
                DynAheadBits = (u8)(DynAheadBits << 1);
            continue;
        }
        const s64 gap = (sm.DoneUs ? sm.DoneUs : now) - sm.OutUs;
        const s64 pass = sm.DoneUs ? sm.DoneUs - std::max(sm.SubmitUs, sm.PrevDoneUs) : 0;
        DynLastGapUs = gap;
        DynLastPassUs = pass;
        // (a pass of a display period or more at its level, see DynOverMet())
        if (pass > 0 && Parent.DisplayPeriod() > 0.0)
        {
            int& over = DynOverRun[sm.Scale == FullScale ? 0 : std::max(DynSetOf(sm.Scale), 1)];
            over = (double)pass >= Parent.DisplayPeriod() ? over + 1 : 0;
        }
        // (the output's GPU time behind this scene, see DynOutGains())
        const s64 outdur = sm.OutDoneUs && sm.DoneUs ? sm.OutDoneUs - std::max(sm.OutUs, sm.DoneUs) : 0;
        // (a sample at a deep step's lower level, see there; its level of
        // the chain)
        const int smlevel = sm.Scale == FullScale ? 0 : std::max(DynSetOf(sm.Scale), 1);
        const bool deepsm = smlevel >= 2;
        if (outdur > 0 && sm.Scale == FullScale)
            DynFullOutUs = DynFullOutUs ? (DynFullOutUs * 3 + outdur) / 4 : outdur;
        else if (outdur > 0 && !deepsm)
        {
            DynLowOutUs = DynLowOutCount ? (DynLowOutUs * 3 + outdur) / 4 : outdur;
            if (++DynLowOutCount >= kDynGainScenes && DynGainState == 0 && DynFullOutUs > 0)
            {
                const s64 gain = DynFullOutUs - DynLowOutUs;
                DynGainState = gain * 8 >= DynFullOutUs && gain >= DynGainUs ? 1 : -1;
                if (DynStats)
                    Log(LogLevel::Info, "VKRenderer3D dynres: the output behind a dear scene takes %.2f ms at %dx and %.2f ms at %dx: %s\n",
                        (double)DynFullOutUs / 1000.0, FullScale, (double)DynLowOutUs / 1000.0, sm.Scale,
                        DynGainState > 0 ? "frames with room gain" : "frames with room gain nothing");
                // (a need that came from the room has no ground then)
                if (DynGainState < 0 && DynGainMode < 0 && !DynNeedHeld)
                    DynNeedLeft = 0;
            }
        }
        if (sm.Scale == FullScale)
        {
            if (pass > 0)
                DynFullPassUs = DynFullPassUs ? (DynFullPassUs * 3 + pass) / 4 : pass;
            // (a whole scene's GPU time per hundredth of a screen of polygon
            // area, see DynCutDown())
            if (pass > 0 && sm.Tiles >= 64 * 48 && sm.Fill > 0)
            {
                const s64 per = pass * 1000 / sm.Fill;
                DynFullPerFill = DynPerFillSamples ? (DynFullPerFill * 7 + per) / 8 : per;
                DynPerFillSamples++;
            }
            // (this stretch's weight at the full scale, see the bar in the
            // header)
            if (pass > 0)
            {
                const s64 heavier = std::max(pass, DynTryFullPrevUs);
                DynTryFullPrevUs = pass;
                DynTryFullUs = DynTryFullSamples ? (DynTryFullUs * 3 + heavier) / 4 : heavier;
                DynTryFullSamples++;
            }
            const bool held = gap >= DynHeldUs;
            DynHeldBits = (u8)((DynHeldBits << 1) | (held ? 1 : 0));
            // (room is no evidence of lost time: within kDynQuiet frames of a
            // reset it is not counted, as when no sample counted there, see
            // DynLoadLeft)
            const bool room = sm.OutUs - sm.SubmitUs <= DynRoomUs && DynLoadLeft <= 0;
            DynRoomBits = (u8)((DynRoomBits << 1) | (room ? 1 : 0));
            // (drawn whole, the pass ends later by the tiles left out now;
            // a scene that is whole says it by being held)
            const s64 rest = sm.Tiles > 0 && sm.Tiles < 64 * 48 ? pass * (s64)(64 * 48 - sm.Tiles) / (s64)sm.Tiles : 0;
            const bool ahead = rest > 0 ? gap + rest >= DynHeldUs + DynAheadUs : held;
            DynAheadBits = (u8)((DynAheadBits << 1) | (ahead ? 1 : 0));
            // (the stretch of heavy scenes in front of a standing camera, see
            // DynStarved(): what counts is the last few hundred of them)
            if (DynStarveCount && DynStarveScale == sm.Scale)
            {
                DynStarveTimed++;
                DynStarveBound += gap > -DynFreeUs ? 1 : 0;
                if (DynStarveTimed >= (u32)kDynStarveRing)
                {
                    DynStarveTimed /= 2;
                    DynStarveBound /= 2;
                    DynStarveMoving /= 2;
                }
            }
            DynNeedCount.Full++;
            DynNeedCount.Held += held ? 1 : 0;
            DynNeedCount.FullGapUs += gap;
            DynNeedCount.FullPassUs += pass;
        }
        else if (deepsm)
        {
            // the weights of the deep step down to this level (see there):
            // the bar's figure behind a way down on evidence, and whether
            // the stretch is lighter now
            DynDeepStep& d = DynDeepAt[smlevel];
            if (pass > 0)
            {
                const s64 heavier = std::max(pass, d.PrevUs);
                d.PrevUs = pass;
                d.PassUs = d.Samples ? (d.PassUs * 3 + heavier) / 4 : heavier;
                d.Samples++;
                if (d.Marking && d.Samples >= kDynTryMark)
                {
                    d.Marking = false;
                    d.BarUs = d.BarUs ? std::min(d.BarUs, d.PassUs) : d.PassUs;
                }
                const bool light = d.BarUs > 0 && !d.Marking && d.Samples >= kDynTryMark && d.PassUs * 10 <= d.BarUs * 8;
                d.Run = light ? d.Run + 1 : 0;
            }
        }
        if (sm.Scale != FullScale)
        {
            if (pass > 0 && !deepsm)
                DynLowPassUs = DynLowPassUs ? (DynLowPassUs * 3 + pass) / 4 : pass;
            // (a middle level's samples for its deep step's way down, as
            // the full scale's for the standing rule)
            if (DynStarveCount && DynStarveScale == sm.Scale)
            {
                DynStarveTimed++;
                DynStarveBound += gap > -DynFreeUs ? 1 : 0;
                if (DynStarveTimed >= (u32)kDynStarveRing)
                {
                    DynStarveTimed /= 2;
                    DynStarveBound /= 2;
                    DynStarveMoving /= 2;
                }
            }
            // (and the stretch's weight at the middle level for the bar of
            // the deep step under it)
            if (pass > 0 && smlevel + 1 < DynLevels)
            {
                DynDeepStep& d = DynDeepAt[smlevel + 1];
                const s64 heavier = std::max(pass, d.MidPrevUs);
                d.MidPrevUs = pass;
                d.MidUs = d.MidSamples ? (d.MidUs * 3 + heavier) / 4 : heavier;
                d.MidSamples++;
            }
            // (and at the lower scale: the bar's second figure behind a way
            // down for want of time, and whether the stretch is lighter now)
            if (pass > 0 && !deepsm)
            {
                const s64 heavier = std::max(pass, DynTryPrevUs);
                DynTryPrevUs = pass;
                DynTryPassUs = DynTrySamples ? (DynTryPassUs * 3 + heavier) / 4 : heavier;
                DynTrySamples++;
                if (DynTryMarking && DynTrySamples >= kDynTryMark)
                {
                    DynTryMarking = false;
                    DynTryBarUs = DynTryBarUs ? std::min(DynTryBarUs, DynTryPassUs) : DynTryPassUs;
                }
                const bool light = DynTryBarUs > 0 && !DynTryMarking && DynTrySamples >= kDynTryMark && DynTryPassUs * 10 <= DynTryBarUs * DynTryLight10;
                DynTryRun = light ? DynTryRun + 1 : 0;
            }
            // at the full scale the pass takes longer by its pixels at
            // most (16/9 from 3x to 4x; 1.5 to 1.55 was measured, and the
            // output pass ahead of it is longer too where the output
            // follows the layer): it ends that much later
            const s64 more = pass * (s64)(FullScale * FullScale - sm.Scale * sm.Scale) / (s64)(sm.Scale * sm.Scale);
            // (where the output follows the layer a frame with room keeps
            // its gain, held or not)
            const bool free = gap + more <= -DynFreeUs &&
                              !(DynOutGains() && sm.OutUs - sm.SubmitUs <= DynRoomUs);
            DynFreeRun = free ? DynFreeRun + 1 : 0;
            // (a need that came from the room is only kept up where frames
            // with room gain)
            if (!free && (DynNeedHeld || DynOutGains()))
                DynNeedLeft = std::max(DynNeedLeft, DynNeedHeld ? kDynNeedKeep : kDynRoomKeep);
            DynNeedCount.Low++;
            DynNeedCount.Free += free ? 1 : 0;
            DynNeedCount.LowGapUs += gap;
            DynNeedCount.LowPassUs += pass;
        }
    }
}

void VKRenderer3D::SceneSubmit(bool recorded, bool whole)
{
    const u64 tick = Parent.Scene3DDone(recorded, whole);
    if (DynScenePending) [[unlikely]]
        DynSceneSubmitted(tick);
    // (made without waiting for the need once the floor of the quiet period
    // is over, the lower scale's set and then the deep step's, see
    // DynMakeEarly; not again where they were given back)
    if (DynMakeEarly && !DynMakeWanted && DynRes && DynLazy && DynNeed && !DynMakeOnMove && DynQuiet <= 0 &&
        !(DynSetDone(1) && (DynSetDone(2) || DynLevels < 3)) &&
        !(DynSetDone(1) && DynLoadStep && DynLoadLeft > 0)) [[unlikely]]
        DynWantSet(DynSetDone(1) ? 2 : 1);
    if (DynMakeWanted) [[unlikely]]
        DynMakeLow();
    else if (DynLowMade && DynLazy && DynIdleFrames > 0 && DynNeed && !DynAlwaysLow &&
             ReuseCount.Frames - DynLowUsedFrame >= (u64)DynIdleFrames &&
             ScaleFactor == FullScale && ImageScale == FullScale && !DynHidden && !DynHiddenWanted && !DynUpPending) [[unlikely]]
        DynFreeLow();
}

// (each side in two exchanges: what is in use into its scale's empty
// entry, then the target's entry into use, which leaves that one empty)
void VKRenderer3D::BuildAt(int scale)
{
    if (scale == ScaleFactor)
        return;
    for (ScaleSet* set : {&Spare[DynSetOf(ScaleFactor)], &Spare[DynSetOf(scale)]})
    {
        std::swap(Kept[0], set->Kept[0]);
        std::swap(Kept[1], set->Kept[1]);
    }
    ScaleFactor = scale;
    ScreenW = 256 * ScaleFactor;
    ScreenH = 192 * ScaleFactor;
}

void VKRenderer3D::ImagesAt(int scale)
{
    if (scale == ImageScale)
        return;
    for (ScaleSet* set : {&Spare[DynSetOf(ImageScale)], &Spare[DynSetOf(scale)]})
    {
        std::swap(ColorBufferTex, set->Color);
        std::swap(DepthBufferTex, set->Depth);
        std::swap(DepthBufferWTex, set->DepthW);
        std::swap(AttrBufferTex, set->Attr);
        std::swap(AttrIDTex, set->AttrID);
        std::swap(AltColorTex, set->AltColor);
        std::swap(AltDepthTex, set->AltDepth);
        std::swap(AltDepthWTex, set->AltDepthW);
        std::swap(AltAttrTex, set->AltAttr);
        std::swap(AltAttrIDTex, set->AltAttrID);
        for (size_t i = 0; i < sizeof(OutputSteps) / sizeof(OutputSteps[0]); i++)
            std::swap(OutputSteps[i], set->Steps[i]);
        std::swap(OutputStepNext, set->StepNext);
    }
    ImageScale = scale;
}

// both sides at the full scale again (new settings; a reset or a state load:
// one step up from the deep step, see there); the caller dropped the scene
// thread's work and has the scheduler
void VKRenderer3D::DynBackToFull(bool onestep)
{
    if (!DynRes)
        return;
    // (one level up from the deeper of the two sides)
    const int deepest = std::max(DynSetOf(ScaleFactor), DynSetOf(ImageScale));
    const int to = onestep && deepest >= 2 ? DynLevel[deepest - 1] : FullScale;
    BuildAt(to);
    ImagesAt(to);
    DynDearRun = 0;
    DynCaptureHold = 0;
    DynHidden = false;
    DynUpPending = false;
    DynDeepReset();
    DynOverReset();
    DynHeldBits = DynRoomBits = DynAheadBits = 0;
    DynFreeRun = DynNeedLeft = DynStandRun = DynAheadOff = 0;
    DynStarveReset();
    DynStarveHold = 0;
    DynStarveHoldLen = 600;
    DynTryReset();
    DynQuiet = DynQuietOld ? kDynQuiet : DynQuietFloor;
    // (see DynScenePolluted: the restore itself is the first such cost)
    DynLoadLeft = DynQuietOld ? 0 : kDynQuiet;
    DynRestoreScenes = 1;
    DynScenePolluted = DynDirtyLast = false;
    DynCleanSeen = DynQuietOld;
    DynScenePending = false;
}

bool VKRenderer3D::CreateScaledImages()
{
    Scheduler& sched = Parent.Sched;
    bool ok = true;
    ImageDesc desc;
    desc.Width = ScreenW;
    desc.Height = ScreenH;

    desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
    desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (!sched.CreateImage(ColorBufferTex, desc))
    {
        ok = false;
        Log(LogLevel::Error, "VKRenderer3D: could not create the colour buffer\n");
    }

    desc.Format = DepthFormat;
    desc.Usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!sched.CreateImage(DepthBufferTex, desc))
    {
        ok = false;
        Log(LogLevel::Error, "VKRenderer3D: could not create the depth buffer\n");
    }
    // the W-buffer depth buffer is created by the first W-buffered frame

    desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
    desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!sched.CreateImage(AttrBufferTex, desc))
    {
        ok = false;
        Log(LogLevel::Error, "VKRenderer3D: could not create the attribute buffer\n");
    }

    // a quarter of the bytes for the edge passes to read (0.75 MB at 4x)
    desc.Format = VK_FORMAT_R8_UNORM;
    if (!sched.CreateImage(AttrIDTex, desc))
        Log(LogLevel::Error, "VKRenderer3D: could not create the one byte attribute buffer\n");
    return ok;
}


// the attachment combinations of the 3D passes, see VKRenderer::WarmUpPasses()
void VKRenderer3D::WarmUpPasses()
{
    // the warm-up passes leave the colour buffer undefined
    InvalidateReuse();
    WarmScaledImages();
    // the lower scale's images the same way: the driver's setup of a pass
    // goes by its size too, and their first use is not to be a game's frame
    for (int k = 1; k < DynLevels && DynRes; k++)
    {
        if (!DynSetMade(k))
            continue;
        const int build = ScaleFactor, image = ImageScale;
        BuildAt(DynScaleOfSet(k));
        ImagesAt(DynScaleOfSet(k));
        WarmScaledImages();
        BuildAt(build);
        ImagesAt(image);
    }
}

void VKRenderer3D::WarmScaledImages()
{
    Parent.WarmUpPass("warm-3d", &ColorBufferTex, 0, &AttrBufferTex, 0, &DepthBufferTex);
    if (AttrIDTex) Parent.WarmUpPass("warm-3d-attrid", &ColorBufferTex, 0, &AttrIDTex, 0, &DepthBufferTex);
    // the clear depth probes: their images' first use, and the farthest
    // clear depth (the one games mostly use) known before the first frame
    if (!NoOpClear && EnsureClearProbe())
    {
        const u32 zfar = (0x7FFF * 0x200) + 0x1FF;
        for (int rev = 0; rev < 2; rev++)
        {
            const VkFormat f = rev ? WDepthFormat : DepthFormat;
            if ((f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_D32_SFLOAT) && !ClearDepths.count(zfar | (rev ? (1u << 31) : 0u)))
                ProbeClearDepth(zfar, rev != 0);
        }
    }
    Parent.WarmUpPass("warm-3d-color", &ColorBufferTex, 0, nullptr, 0, &DepthBufferTex);
    Parent.WarmUpPass("warm-3d-fogedge", &ColorBufferTex, 0, nullptr, 0, nullptr);
    Parent.WarmUpPass("warm-3d-edgeblock", &EdgeBlockTex, 0, nullptr, 0, nullptr);
    Parent.WarmUpPass("warm-3d-edgeblockmix", &EdgeBlockMixTex, 0, nullptr, 0, nullptr);
    // the second set of images (kept frames): made and first used now
    if (ReuseMode != Reuse_Off && EnsureAltImages())
    {
        Parent.WarmUpPass("warm-3d-alt", &AltColorTex, 0, &AltAttrTex, 0, &AltDepthTex);
        if (AltAttrIDTex) Parent.WarmUpPass("warm-3d-alt-attrid", &AltColorTex, 0, &AltAttrIDTex, 0, &AltDepthTex);
        Parent.WarmUpPass("warm-3d-alt-color", &AltColorTex, 0, nullptr, 0, &AltDepthTex);
    }
}

void VKRenderer3D::UseRenderShader(bool wbuffer)
{
    int flags = (int)wbuffer;
    if (flags && DepthRev) flags = 2;
    if (CurShaderID == flags) return;
    CurShaderID = flags;
}

void VKRenderer3D::SetupPolygon(VKRenderer3D::RendererPolygon* rp, Polygon* polygon) const
{
    rp->PolyData = polygon;
    rp->Tall = (polygon->YBottom - polygon->YTop) >= 24;
    rp->RingSides = 0;
    rp->SeamTris = 0;
    rp->Attr = polygon->Attr;
    rp->Translucent = polygon->Translucent;
    rp->IsShadow = polygon->IsShadow;
    rp->IsShadowMask = polygon->IsShadowMask;

    // render key: depending on what we're drawing
    // opaque polygons:
    // - depthfunc
    // -- alpha=0
    // regular translucent polygons:
    // - depthfunc
    // -- depthwrite
    // --- polyID
    // ---- need opaque
    // shadow mask polygons:
    // - depthfunc?????
    // shadow polygons:
    // - depthfunc
    // -- depthwrite
    // --- polyID

    rp->RenderKey = (polygon->Attr >> 14) & 0x1; // bit14 - depth func
    if (!polygon->IsShadowMask)
    {
        if (polygon->Translucent)
        {
            if (polygon->IsShadow) rp->RenderKey |= 0x20000;
            else                   rp->RenderKey |= 0x10000;
            rp->RenderKey |= (polygon->Attr >> 10) & 0x2; // bit11 - depth write
            rp->RenderKey |= (polygon->Attr >> 13) & 0x4; // bit15 - fog
            rp->RenderKey |= (polygon->Attr & 0x3F000000) >> 16; // polygon ID
            if ((polygon->Attr & 0x001F0000) == 0x001F0000) // need opaque
                rp->RenderKey |= 0x4000;
        }
        else
        {
            if ((polygon->Attr & 0x001F0000) == 0)
                rp->RenderKey |= 0x2;
            rp->RenderKey |= (polygon->Attr & 0x3F000000) >> 16; // polygon ID
        }
    }
    else
    {
        rp->RenderKey |= 0x30000;
    }

    // textured, with its wrap modes (the texture size and layer go with the
    // vertices, so polygons of different sizes draw together)
    u32 textype = (polygon->TexParam >> 26) & 0x7;
    u32 texattr = (polygon->TexParam >> 16) & 0xF;
    if (TexEnable && (textype != 0))
        rp->RenderKey |= (0x80000 | (texattr << 20));
}

// (alpha24: the polygon alpha in bits 24-28, texsize: the texture width and
// height words, both the same for every vertex of a polygon)
[[gnu::always_inline]] inline u32* VKRenderer3D::SetupVertex(const Polygon* poly, int vid, const Vertex* vtx, u32 vtxattr, u32 texlayer,
                                                          u32 alpha24, u32 texsize, u32* vptr) const
{
    u32 z = poly->FinalZ[vid];
    u32 w = poly->FinalW[vid];

    // Z should always fit within 16 bits, so it's okay to do this
    // (the shifts the halving loop would make: z's bits above the low 16)
    u32 zshift = 0;
    if (z > 0xFFFF)
    {
        zshift = 16 - (u32)__builtin_clz(z);
        z >>= zshift;
    }

    u32 x, y;
    if (ScaleFactor > 1 && VtxDSGrid)
    {
        x = vtx->FinalPosition[0] * ScaleFactor;
        y = vtx->FinalPosition[1] * ScaleFactor;
    }
    else if (ScaleFactor > 1)
    {
        x = (vtx->HiresPosition[0] * ScaleFactor) >> 4;
        y = (vtx->HiresPosition[1] * ScaleFactor) >> 4;
    }
    else
    {
        x = vtx->FinalPosition[0];
        y = vtx->FinalPosition[1];
    }

    *vptr++ = x | (y << 16);
    *vptr++ = z | (w << 16);

    *vptr++ =  (vtx->FinalColor[0] >> 1) |
              ((vtx->FinalColor[1] >> 1) << 8) |
              ((vtx->FinalColor[2] >> 1) << 16) |
              alpha24;

    *vptr++ = (u16)vtx->TexCoords[0] | ((u16)vtx->TexCoords[1] << 16);

    *vptr++ = vtxattr | (zshift << 16);
    *vptr++ = texlayer;
    *vptr++ = texsize;

    return vptr;
}

// the texel ranges of one texture axis that coordinates lo..hi (in texels,
// inclusive) can sample with the polygon's wrap mode: up to two ranges
static int TexelRanges(int lo, int hi, int size, bool repeat, bool mirror, int out[2][2])
{
    if (!repeat)
    {
        // clamp to the edge
        out[0][0] = std::min(std::max(lo, 0), size - 1);
        out[0][1] = std::min(std::max(hi, 0), size - 1);
        return 1;
    }
    if (mirror || hi - lo + 1 >= size)
    {
        // mirrored repeat folds a range back on itself: unless it stays inside
        // the first copy of the texture, take the whole axis (a superset)
        if (mirror && lo >= 0 && hi < size)
        {
            out[0][0] = lo;
            out[0][1] = hi;
            return 1;
        }
        out[0][0] = 0;
        out[0][1] = size - 1;
        return 1;
    }
    // size is a power of two
    const int a = lo & (size - 1);
    const int b = a + (hi - lo);
    if (b < size)
    {
        out[0][0] = a;
        out[0][1] = b;
        return 1;
    }
    out[0][0] = a;
    out[0][1] = size - 1;
    out[1][0] = 0;
    out[1][1] = b - size;
    return 2;
}

u32 VKRenderer3D::TexelAlpha(const Polygon* poly, u32 texid, u32 layer, bool wholelayer) const
{
    const int w = (int)TextureWidth(poly->TexParam);
    const int h = (int)TextureHeight(poly->TexParam);
    if (wholelayer)
        return TexLoader.RegionAlpha(texid, layer, 0, w - 1, 0, h - 1);

    // texture coordinates are 12.4 fixed point texels. Every fragment's
    // coordinates are a weighted mean of the vertices' (perspective correct
    // or not), so they stay inside the vertices' range; one texel of margin
    // on each side covers the rounding of the interpolation and sampling
    int s0 = 0x7FFFFFFF, s1 = -0x7FFFFFFF, t0 = 0x7FFFFFFF, t1 = -0x7FFFFFFF;
    for (u32 j = 0; j < poly->NumVertices; j++)
    {
        const int s = poly->Vertices[j]->TexCoords[0];
        const int t = poly->Vertices[j]->TexCoords[1];
        s0 = std::min(s0, s); s1 = std::max(s1, s);
        t0 = std::min(t0, t); t1 = std::max(t1, t);
    }
    // arithmetic shifts: floor for negative coordinates too
    s0 = (s0 >> 4) - 1; s1 = (s1 >> 4) + 1;
    t0 = (t0 >> 4) - 1; t1 = (t1 >> 4) + 1;

    const u32 rep = (poly->TexParam >> 16) & 0xF;
    int xr[2][2], yr[2][2];
    const int nx = TexelRanges(s0, s1, w, rep & (1<<0), rep & (1<<2), xr);
    const int ny = TexelRanges(t0, t1, h, rep & (1<<1), rep & (1<<3), yr);
    u32 res = 0;
    for (int iy = 0; iy < ny; iy++)
        for (int ix = 0; ix < nx; ix++)
            res |= TexLoader.RegionAlpha(texid, layer, xr[ix][0], xr[ix][1], yr[iy][0], yr[iy][1]);
    return res;
}

// how the index pass turns the vertices BuildPolygon() wrote for a polygon
// into triangles (lines: the vertices in order)
enum : u8
{
    Shape_Skipped = 0,  // degenerate, nothing built
    Shape_Line,
    Shape_Triangle,
    Shape_Fan,          // triangles around the first vertex
    Shape_CentreFan,    // triangles around a centre vertex written first
    Shape_Rings,        // the polygon, rings of vertices inside it and a centre (BuildRings())
};

// Sets up one polygon into rp and writes its vertices at c.Vtx; returns the
// shape and, through nout, how many vertices of a line were written
static inline void PrefetchPolygon(const Polygon* poly);

// The texture of every polygon the build will set up, in the order the build
// walks them: the texture cache decodes and uploads new textures from the
// texture memory as it is now (the emulation thread, before the scene is
// handed to the scene thread), and the build only reads the results
// (bank, num: the polygon bank of a scene that is not latched yet, see
// PolygonsFinal(); else the latched scene)
bool VKRenderer3D::ResolveTextures(const int captureinfo[16], bool cachedonly, Polygon* bank, u32 num)
{
    const u32 nsrc = bank ? num : GPU3D.RenderNumPolygons;
    Polygon* const* src = GPU3D.RenderPolygonRAM.data();

    PreBank = bank;
    if (!bank && !SortedBuild && nsrc && nsrc <= 2048)
    {
        Polygon* const bank = &GPU3D.PolygonRAM[(src[0] - GPU3D.PolygonRAM) >= 2048 ? 2048 : 0];
        bool inbank = true;
        for (u32 si = 0; si < nsrc; si++)
            inbank &= (u32)(src[si] - bank) < nsrc;
        if (inbank)
            PreBank = bank;
    }

    BuildCursor c;
    c.CaptureInfo = captureinfo;
    constexpr u32 kAhead = 8;
    for (u32 w = 0; w < nsrc; w++)
    {
        if (w + kAhead < nsrc)
            PrefetchPolygon(PreBank ? &PreBank[w + kAhead] : src[w + kAhead]);
        const Polygon* poly = PreBank ? &PreBank[w] : src[w];
        if (poly->Degenerate) continue;

        const u32 texparam = poly->TexParam & ~0xC00F0000;
        const u32 texpal = poly->TexPalette;
        if ((texparam != c.TexParam) || (texpal != c.TexPal))
        {
            u32 textype = (texparam >> 26) & 0x7;
            if (TexEnable && (textype != 0))
            {
                // figure out which texture this polygon is going to use

                u32 texaddr = texparam & 0xFFFF;
                u32 texwidth = TextureWidth(texparam);
                u32 texheight = TextureHeight(texparam);
                int capblock = -1;
                if ((textype == 7) && ((texwidth == 128) || (texwidth == 256)))
                {
                    // if this is a direct color texture, and the width is 128 or 256
                    // then it might be a display capture
                    u32 startaddr = texaddr << 3;
                    u32 endaddr = startaddr + (texheight * texwidth * 2);

                    startaddr >>= 15;
                    endaddr = (endaddr + 0x7FFF) >> 15;

                    for (u32 b = startaddr; b < endaddr; b++)
                    {
                        int blk = c.CaptureInfo[b];
                        if (blk == -1) continue;

                        capblock = blk;
                    }
                }

                if (capblock != -1)
                {
                    if (texwidth == 128)
                    {
                        c.TexID = -1;
                        c.TexLayer = capblock | (((texaddr >> 5) & 0x7F) << 20);
                    }
                    else
                    {
                        c.TexID = -2;
                        c.TexLayer = (capblock >> 2) | (((texaddr >> 6) & 0xFF) << 20);
                    }
                }
                else
                {
                    if (cachedonly)
                    {
                        // (a texture to decode: the caller's part)
                        if (!Texcache.FindTexture(texparam, texpal, c.TexID, c.TexLayer))
                            return false;
                    }
                    else
                    {
                        u32* halp;
                        Texcache.GetTexture(texparam, texpal, c.TexID, c.TexLayer, halp);
                    }
                    c.TexLayer |= 0xFFFF0000;
                }
            }
            else
            {
                // no texture
                c.TexID = 0;
                c.TexLayer = (u32)-1;
            }

            c.TexParam = texparam;
            c.TexPal = texpal;
        }
        PreTexID[w] = c.TexID;
        PreTexLayer[w] = c.TexLayer;
    }
    return true;
}

// Which polygons of the frame go on the DS grid above 1x (BuildPolygon()):
// the screen aligned rectangles, except those that share a corner with a
// polygon that is not one. Such a rectangle is one piece of a figure made
// with slanted pieces (Pokemon White 2's banner panels: a quad up to x 120.75
// and a triangle starting at the same two vertices): the neighbour keeps
// its sub-pixel position, and the rectangle pulled back to the start of the
// DS pixel left the scaled columns between them open, a line through the
// panel. It keeps its sub-pixel positions too, so the figure stays whole,
// texture and all; and so does a rectangle sharing a corner with that one.
// Besides the rectangles, a flat layout piece of another shape goes on the
// grid too: one Z at every vertex and W the same within 1/1024 (drawn
// facing the screen), with a side along a DS row or column and a slanted
// one (a shape that is a rectangle on the DS grid stays with the rule
// above: Pokemon White 2's battle sprites are such quads, W one apart,
// whose sub-pixel motion is kept). Pokemon White
// 2's speech bubble tail is such a triangle, its top side at y 44.25 under
// the bubble: the DS starts it on row 44, hidden by the bubble, and its
// edge marked first row with it; from the sub-pixel position the marked
// band of one DS pixel reached a quarter pixel into row 45, the opening of
// the bubble's border, a grey line across the join. On the grid it starts
// on row 44 as on the DS. (MELONDS_VK_GRIDFLAT=0: rectangles only.)
// `at(i)`: polygon i of the n the build walks.
template<typename F> void VKRenderer3D::MarkGridPolygons(u32 n, F at)
{
    GridAny = false;
    if (ScaleFactor <= 1)
        return;

    auto isFlat = [](const Polygon* poly)
    {
        if (poly->Type != 0 || poly->NumVertices < 3)
            return false;
        const u32 nv = poly->NumVertices;
        const s32 w0 = poly->FinalW[0];
        if (w0 <= 0)
            return false;
        for (u32 j = 1; j < nv; j++)
            if (poly->FinalZ[j] != poly->FinalZ[0] || std::abs(poly->FinalW[j] - w0) > (w0 >> 10))
                return false;
        bool along = false, slanted = false;
        for (u32 j = 0; j < nv; j++)
        {
            const Vertex* a = poly->Vertices[j];
            const Vertex* b = poly->Vertices[(j + 1 == nv) ? 0 : j + 1];
            const bool row = a->FinalPosition[1] == b->FinalPosition[1];
            const bool col = a->FinalPosition[0] == b->FinalPosition[0];
            if (row && col)
                continue;
            if ((row && a->HiresPosition[1] == b->HiresPosition[1]) || (col && a->HiresPosition[0] == b->HiresPosition[0]))
                along = true;
            // (slanted by a DS pixel at least both ways: a quad one sub-pixel
            // off a rectangle, as those sprites often are, is not a slanted piece)
            if (std::abs(a->HiresPosition[0] - b->HiresPosition[0]) >= 16 &&
                std::abs(a->HiresPosition[1] - b->HiresPosition[1]) >= 16)
                slanted = true;
        }
        return along && slanted;
    };

    auto isRect = [](const Polygon* poly)
    {
        if (poly->Type != 0 || poly->NumVertices < 4)
            return false;
        const u32 nv = poly->NumVertices;
        for (u32 j = 1; j < nv; j++)
            if (poly->FinalW[j] != poly->FinalW[0] || poly->FinalZ[j] != poly->FinalZ[0])
                return false;
        for (u32 j = 0; j < nv; j++)
        {
            const Vertex* a = poly->Vertices[j];
            const Vertex* b = poly->Vertices[(j + 1 == nv) ? 0 : j + 1];
            if (a->FinalPosition[0] != b->FinalPosition[0] && a->FinalPosition[1] != b->FinalPosition[1])
                return false;
        }
        return true;
    };
    auto key = [](const Vertex* v) { return ((u64)(u32)v->HiresPosition[0] << 32) | (u32)v->HiresPosition[1]; };
    auto mix = [](u64 k) { k *= 0x9E3779B97F4A7C15ull; return (u32)(k >> 40); };

    GridRects.clear();
    GridFlats.clear();
    auto mark = [&](const Polygon* poly)
    {
        if (!GridAny)
        {
            GridAny = true;
            memset(GridPolys, 0, sizeof(GridPolys));
        }
        const u32 pi = (u32)(poly - GPU3D.PolygonRAM);
        GridPolys[pi >> 6] |= (u64)1 << (pi & 63);
        GridRects.push_back(poly);
    };
    for (u32 i = 0; i < n; i++)
    {
        const Polygon* poly = at(i);
        if (poly->Degenerate)
            continue;
        if (isRect(poly))
            mark(poly);
        else if (GridFlat && isFlat(poly))
            GridFlats.push_back(poly);
    }
    // A flat piece goes on the grid alone: none of its corners is a corner of
    // another polygon. Pieces that make a figure together (Pokemon White 2's
    // battle sprites, flat meshes the game bends to animate them) keep their
    // sub-pixel positions and so their smooth motion; the tail is one
    // triangle on its own.
    if (!GridFlats.empty())
    {
        u32 fsize = 64;
        while (fsize < GridFlats.size() * 32)
            fsize <<= 1;
        GridCorners.assign(fsize, ~(u64)0);
        GridCornerOff.assign(fsize, 0);
        auto fslot = [&](u64 k, bool insert) -> s32
        {
            u32 h = mix(k) & (fsize - 1);
            while (GridCorners[h] != k)
            {
                if (GridCorners[h] == ~(u64)0)
                {
                    if (!insert)
                        return -1;
                    GridCorners[h] = k;
                    break;
                }
                h = (h + 1) & (fsize - 1);
            }
            return (s32)h;
        };
        for (const Polygon* poly : GridFlats)
            for (u32 j = 0; j < poly->NumVertices; j++)
                fslot(key(poly->Vertices[j]), true);
        // (each corner counted once per polygon that has it, up to two)
        for (u32 i = 0; i < n; i++)
        {
            const Polygon* poly = at(i);
            if (poly->Degenerate)
                continue;
            u64 seen[10];
            u32 nseen = 0;
            for (u32 j = 0; j < poly->NumVertices; j++)
            {
                const u64 k = key(poly->Vertices[j]);
                bool dup = false;
                for (u32 q = 0; q < nseen && !dup; q++)
                    dup = seen[q] == k;
                if (dup)
                    continue;
                seen[nseen++] = k;
                const s32 h = fslot(k, false);
                if (h >= 0 && GridCornerOff[h] < 2)
                    GridCornerOff[h]++;
            }
        }
        for (const Polygon* poly : GridFlats)
        {
            bool alone = true;
            for (u32 j = 0; j < poly->NumVertices && alone; j++)
                alone = GridCornerOff[fslot(key(poly->Vertices[j]), false)] < 2;
            if (alone)
                mark(poly);
        }
    }
    // (MELONDS_VK_GRIDSHARE=0: every such rectangle goes on the grid)
    if (!GridAny || GridRects.size() == n || NoGridShare)
        return;

    // the rectangles' corners, by sub-pixel position (open addressing, one
    // flag: a polygon off the grid uses the position), and a coarse filter
    // in front for the corners of everything else
    u32 size = 64;
    while (size < GridRects.size() * 16)
        size <<= 1;
    GridCorners.assign(size, ~(u64)0);
    GridCornerOff.assign(size, 0);
    u64 filter[4] {};
    auto slot = [&](u64 k, bool insert) -> s32
    {
        u32 h = mix(k) & (size - 1);
        while (GridCorners[h] != k)
        {
            if (GridCorners[h] == ~(u64)0)
            {
                if (!insert)
                    return -1;
                GridCorners[h] = k;
                break;
            }
            h = (h + 1) & (size - 1);
        }
        return (s32)h;
    };
    for (const Polygon* poly : GridRects)
    {
        for (u32 j = 0; j < poly->NumVertices; j++)
        {
            const u64 k = key(poly->Vertices[j]);
            slot(k, true);
            const u32 f = mix(k) >> 4;
            filter[(f >> 6) & 3] |= (u64)1 << (f & 63);
        }
    }
    bool any = false;
    for (u32 i = 0; i < n; i++)
    {
        const Polygon* poly = at(i);
        if (poly->Degenerate)
            continue;
        const u32 pi = (u32)(poly - GPU3D.PolygonRAM);
        if ((GridPolys[pi >> 6] >> (pi & 63)) & 1)
            continue;
        for (u32 j = 0; j < poly->NumVertices; j++)
        {
            const u64 k = key(poly->Vertices[j]);
            const u32 f = mix(k) >> 4;
            if (!((filter[(f >> 6) & 3] >> (f & 63)) & 1))
                continue;
            const s32 h = slot(k, false);
            if (h >= 0)
            {
                GridCornerOff[h] = 1;
                any = true;
            }
        }
    }
    // a rectangle with such a corner leaves the grid, and takes its other
    // corners with it, until nothing changes
    while (any)
    {
        any = false;
        for (const Polygon*& poly : GridRects)
        {
            if (!poly)
                continue;
            bool off = false;
            for (u32 j = 0; j < poly->NumVertices && !off; j++)
                off = GridCornerOff[slot(key(poly->Vertices[j]), false)] != 0;
            if (!off)
                continue;
            for (u32 j = 0; j < poly->NumVertices; j++)
                GridCornerOff[slot(key(poly->Vertices[j]), false)] = 1;
            const u32 pi = (u32)(poly - GPU3D.PolygonRAM);
            GridPolys[pi >> 6] &= ~((u64)1 << (pi & 63));
            poly = nullptr;
            any = true;
        }
    }
}

// What the search needs of a polygon, in a row: each vertex's sub-pixel
// position and depth. The bank build takes it while it sets the polygon up
// (BuildPolygon(), which reads those vertices anyway), the sorted build in
// a walk of its own (GatherSeamRows()).
// Not for lines, shadow volumes and polygons on the DS grid (the grid's
// rectangles meet by themselves), nor a polygon with a position off the
// screen. And not for a polygon under 8 DS pixels wide and high that the
// screen's border does not cut: what could show beside such a piece is a
// dot or two, and a model has hundreds of them, each one more edge to file
// and look along (Pokemon White 2's title: 4100 edges a scene with them,
// 2600 without, and the search half the time). A ground tile the border
// cuts down to a strip stays in.
inline void VKRenderer3D::TakeSeamRow(const Polygon* poly)
{
    const u32 pi = (u32)(poly - GPU3D.PolygonRAM);
    SeamCount[pi] = 0;
    if (poly->Type != 0 || poly->NumVertices < 3 || poly->IsShadowMask || poly->IsShadow)
        return;
    if (GridAny && ((GridPolys[pi >> 6] >> (pi & 63)) & 1))
        return;
    constexpr u32 kMaxX = 256 * 16, kMaxY = 192 * 16;
    const u32 nv = poly->NumVertices;
    const u32 first = (u32)SeamVerts.size();
    bool inside = true, cut = false;
    u32 x0 = kMaxX, x1 = 0, y0 = kMaxY, y1 = 0;
    for (u32 j = 0; j < nv; j++)
    {
        const Vertex* v = poly->Vertices[j];
        const u32 x = (u32)v->HiresPosition[0], y = (u32)v->HiresPosition[1];
        inside = inside && x <= kMaxX && y <= kMaxY;
        cut = cut || x == 0 || x == kMaxX || y == 0 || y == kMaxY;
        x0 = std::min(x0, x); x1 = std::max(x1, x);
        y0 = std::min(y0, y); y1 = std::max(y1, y);
        SeamVerts.push_back({(u16)x, (u16)y, (u32)poly->FinalZ[j]});
    }
    constexpr u32 kSmall = 8 * 16;
    if (!inside || (!cut && x1 - x0 < kSmall && y1 - y0 < kSmall))
    {
        SeamVerts.resize(first);
        return;
    }
    SeamPolys.push_back({first, (u16)pi, (u8)nv, (u8)(poly->WBuffer ? 1 : 0)});
}

// (whether the scene being built gets seam joins: above 1x, unless switched off)
inline bool VKRenderer3D::SeamJoinsOn() const
{
    return ScaleFactor > 1 && (SeamForced >= 0 ? SeamForced != 0 : SeamJoin.load(std::memory_order_relaxed));
}

// the rows of the n polygons the sorted build walks (`at(i)`: polygon i)
template<typename F> void VKRenderer3D::GatherSeamRows(u32 n, F at)
{
    SeamVerts.clear();
    SeamPolys.clear();
    for (u32 i = 0; i < n; i++)
    {
        const Polygon* poly = at(i);
        if (!poly->Degenerate)
            TakeSeamRow(poly);
    }
}

// Seams between polygons above 1x: the corners of other polygons that lie
// on an edge of a polygon, between its ends (BuildSeamJoins() takes the
// polygon out to them).
// A game's ground is tiles of several sizes laid side by side, and where a
// long side of one meets the short sides of two others, their shared corner
// lies in the middle of the long side (Pokemon Diamond and Pearl's outdoor
// maps, a hundred such places a frame). The geometry engine rounds every
// vertex to its own sub-pixel position, so that corner is up to a sixteenth
// of a pixel each way off the line between the long side's ends, and the two
// outlines no longer follow one line. The DS never shows it: with edge
// marking or antialiasing on (or a translucent polygon) it fills the pixels
// of both of a polygon's edges, each polygon a pixel wider than its outline,
// far more than the rounding. The hardware rasterizer fills an outline
// exactly, and a render pixel whose centre falls between the two outlines
// belongs to neither polygon: what lies behind shows, dotted lines along
// the tiles (at 4x one sub-pixel step is a quarter of a render pixel).
// Two polygons leave nothing open when they run along each other through
// the same vertices. So the long side goes through that corner as well:
// a corner within one sub-pixel step each way of an edge (nearer than the
// square root of 2 sixteenths, all the rounding of three vertices can
// make), between the edge's ends, and at the edge's depth there (the DS's
// margin for an equal depth plus what the edge's depth changes over two
// sub-pixel steps: a corner of something in front or behind is no
// neighbour). Nothing along the screen's border.
// Works on the rows TakeSeamRow() filled, which are small and read in
// sequence, and on tables cleared for each scene. What it costs is the
// edges: about 0.2 microseconds each on a Cortex-A55 (0.3 ms for the 1300
// edges of a Diamond and Pearl street, 0.5 ms for Pokemon White 2's title),
// which is why the frontend has a switch for it (SetSeamJoins()).
// MELONDS_VK_SEAMJOIN_STATS=1 logs the counts and the time every 600 scenes.
void VKRenderer3D::FindSeamJoins()
{
    SeamAny = false;
    const u32 npolys = (u32)SeamPolys.size();
    const u32 nedges = (u32)SeamVerts.size();
    if (npolys < 2 || nedges > 0xFFFF)
        return;

    static const bool stats = getenv("MELONDS_VK_SEAMJOIN_STATS") && getenv("MELONDS_VK_SEAMJOIN_STATS")[0] == '1';
    std::chrono::steady_clock::time_point t0;
    if (stats)
        t0 = std::chrono::steady_clock::now();

    constexpr s32 kMaxX = 256 * 16, kMaxY = 192 * 16;
    const SeamCorner* const verts = SeamVerts.data();

    // Each edge with the side its polygon lies on. An edge two polygons have
    // from opposite sides is closed: they meet along it through the same two
    // vertices, nothing can show between them, and a corner on it belongs to
    // something drawn over one of them. Only the others, the open edges, are
    // looked at, and only their ends can lie on another polygon's edge (a
    // corner in the middle of a long side ends a short side that runs along
    // it and that nothing else has): a mesh closed in itself, a model, costs
    // one table entry per edge and no more.
    // (an entry: the two ends' positions in bits 0-49, bit 61 for an entry
    // in use, and in bits 62-63 the sides the edge was found from)
    u32 slots = 1024;
    while (slots < nedges * 2)
        slots <<= 1;
    SeamEdges.assign(slots, 0);
    if (SeamEdgeSlot.size() < nedges)
    {
        SeamEdgeSlot.resize(nedges);
        SeamVertOpen.resize(nedges);
        SeamEdgeOpen.resize(nedges);
    }
    u64* const edges = SeamEdges.data();
    u32* const edgeslot = SeamEdgeSlot.data();
    constexpr u64 kEnds = ((u64)1 << 50) - 1, kUsed = (u64)1 << 61, kSides = (u64)3 << 62;
    u32 nopen = 0;
    for (u32 i = 0; i < npolys; i++)
    {
        const SeamPoly& sp = SeamPolys[i];
        const SeamCorner* v = &verts[sp.First];
        const u32 nv = sp.Count;
        // which way it turns on the screen
        s64 area = 0;
        for (u32 j = 0; j < nv; j++)
        {
            const SeamCorner& a = v[j];
            const SeamCorner& b = v[(j + 1 == nv) ? 0 : j + 1];
            area += (s64)a.X * b.Y - (s64)b.X * a.Y;
        }
        const u64 turn = (area > 0) ? ((u64)1 << 62) : (area < 0) ? ((u64)2 << 62) : 0;
        for (u32 j = 0; j < nv; j++)
        {
            const SeamCorner& a = v[j];
            const SeamCorner& b = v[(j + 1 == nv) ? 0 : j + 1];
            u64 ka = (u64)a.X | ((u64)a.Y << 13);
            u64 kb = (u64)b.X | ((u64)b.Y << 13);
            // the side, seen from the lower end to the higher one
            u64 side = turn;
            if (ka > kb)
            {
                std::swap(ka, kb);
                if (side)
                    side ^= kSides;
            }
            const u64 ends = ka | (kb << 25);
            u32 h = (u32)((ends * 0x9E3779B97F4A7C15ull) >> 40) & (slots - 1);
            for (;;)
            {
                const u64 e = edges[h];
                if (!e)
                {
                    edges[h] = ends | kUsed | side;
                    nopen++;
                    break;
                }
                if ((e & kEnds) == ends)
                {
                    if ((e & kSides) != kSides && ((e | side) & kSides) == kSides)
                        nopen--;
                    edges[h] = e | side;
                    break;
                }
                h = (h + 1) & (slots - 1);
            }
            edgeslot[sp.First + j] = h;
        }
    }
    if (nopen < 2)
        return;

    // Which edges are open, and their ends: those vertices go into cells of
    // 8 DS pixels, a cell's in a row. A corner several polygons have is
    // wanted once: a small table of the corners last seen catches most of
    // the repeats (the search takes each place once anyway).
    u8* const vertopen = SeamVertOpen.data();
    u8* const edgeopen = SeamEdgeOpen.data();
    memset(vertopen, 0, nedges);
    memset(SeamCellFirst, 0, sizeof(SeamCellFirst));
    struct { u32 Place, Z; } lately[256];
    memset(lately, 0xFF, sizeof(lately));
    u32 ncorners = 0;
    auto end = [&](u32 k)
    {
        if (vertopen[k])
            return;
        const SeamCorner& c = verts[k];
        const u32 place = (u32)c.X | ((u32)c.Y << 13);
        const u32 h = ((place * 0x9E3779B1u) >> 24) & 255;
        if (lately[h].Place == place && lately[h].Z == c.Z)
        {
            vertopen[k] = 2;
            return;
        }
        lately[h].Place = place;
        lately[h].Z = c.Z;
        vertopen[k] = 1;
        SeamCellFirst[(c.Y >> kSeamCellShift) * kSeamCellsX + (c.X >> kSeamCellShift) + 1]++;
        ncorners++;
    };
    for (u32 i = 0; i < npolys; i++)
    {
        const SeamPoly& sp = SeamPolys[i];
        for (u32 j = 0; j < sp.Count; j++)
        {
            const u32 k = sp.First + j;
            const bool open = (edges[edgeslot[k]] & kSides) != kSides;
            edgeopen[k] = open;
            if (open)
            {
                end(k);
                end(sp.First + ((j + 1 == sp.Count) ? 0 : j + 1));
            }
        }
    }
    u16 next[kSeamCellsX * kSeamCellsY];
    for (u32 c = 0; c < kSeamCellsX * kSeamCellsY; c++)
    {
        next[c] = SeamCellFirst[c];
        SeamCellFirst[c + 1] = (u16)(SeamCellFirst[c + 1] + SeamCellFirst[c]);
    }
    if (SeamCorners.size() < ncorners)
        SeamCorners.resize(ncorners);
    SeamCorner* const corners = SeamCorners.data();
    for (u32 k = 0; k < nedges; k++)
    {
        if (vertopen[k] == 1)
            corners[next[(verts[k].Y >> kSeamCellShift) * kSeamCellsX + (verts[k].X >> kSeamCellShift)]++] = verts[k];
    }

    SeamPoints.clear();
    SeamTris.clear();
    constexpr u32 kMaxPoints = 32;
    u64 found = 0;
    for (u32 i = 0; i < npolys; i++)
    {
        const SeamPoly& sp = SeamPolys[i];
        const SeamCorner* v = &verts[sp.First];
        const u32 nv = sp.Count;
        const u32 first = (u32)SeamPoints.size();
        for (u32 j = 0; j < nv && SeamPoints.size() - first < kMaxPoints; j++)
        {
            if (!edgeopen[sp.First + j])
                continue;
            const u32 j1 = (j + 1 == nv) ? 0 : j + 1;
            const s32 ax = v[j].X, ay = v[j].Y;
            const s32 bx = v[j1].X, by = v[j1].Y;
            const s32 dx = bx - ax, dy = by - ay;
            const s32 len2 = dx * dx + dy * dy;
            // (under half a DS pixel long: nothing lies between its ends)
            if (len2 < 64)
                continue;
            // along the screen's border: the clipped corners of everything
            // that leaves the screen lie there, and nothing shows beside it
            if ((dx == 0 && (ax == 0 || ax == kMaxX)) || (dy == 0 && (ay == 0 || ay == kMaxY)))
                continue;

            // the cells the edge passes, row by row (one step of margin
            // around it, which a corner that counts cannot leave)
            const s32 x0 = std::max(std::min(ax, bx) - 1, 0), x1 = std::min(std::max(ax, bx) + 1, kMaxX);
            const s32 y0 = std::max(std::min(ay, by) - 1, 0), y1 = std::min(std::max(ay, by) + 1, kMaxY);
            const s32 cy0 = y0 >> kSeamCellShift, cy1 = y1 >> kSeamCellShift;
            // (an edge over three rows of cells or more: only the cells near it)
            const bool narrow = cy1 - cy0 >= 2 && dx != 0;
            const float slope = narrow ? (float)dx / (float)dy : 0.0f;
            const u32 estart = (u32)SeamPoints.size();
            for (s32 cy = cy0; cy <= cy1; cy++)
            {
                s32 rx0 = x0, rx1 = x1;
                if (narrow)
                {
                    // the edge's reach in X over this row of cells
                    const s32 ya = std::max(cy << kSeamCellShift, y0) - 1, yb = std::min(((cy + 1) << kSeamCellShift) - 1, y1) + 1;
                    const float xa = (float)ax + (float)(ya - ay) * slope, xb = (float)ax + (float)(yb - ay) * slope;
                    rx0 = std::max(x0, (s32)std::min(xa, xb) - 3);
                    rx1 = std::min(x1, (s32)std::max(xa, xb) + 3);
                    if (rx0 > rx1)
                        continue;
                }
                const u32 cell0 = (u32)cy * kSeamCellsX + (u32)(rx0 >> kSeamCellShift);
                const u32 cell1 = (u32)cy * kSeamCellsX + (u32)(rx1 >> kSeamCellShift);
                const SeamCorner* c = corners + SeamCellFirst[cell0];
                const SeamCorner* cend = corners + SeamCellFirst[cell1 + 1];
                for (; c < cend; c++)
                {
                    const s32 mx = c->X, my = c->Y;
                    if ((u32)(mx - x0) > (u32)(x1 - x0) || (u32)(my - y0) > (u32)(y1 - y0))
                        continue;
                    const s32 ex = mx - ax, ey = my - ay;
                    // between the ends
                    const s32 dot = ex * dx + ey * dy;
                    if (dot <= 0 || dot >= len2)
                        continue;
                    // nearer to the edge than the square root of 2 steps
                    const s64 cr = (s64)ex * dy - (s64)ey * dx;
                    if (cr * cr >= 2 * (s64)len2)
                        continue;
                    // (a thin polygon's own corner)
                    bool own = false;
                    for (u32 q = 0; q < nv && !own; q++)
                        own = v[q].X == mx && v[q].Y == my;
                    if (own)
                        continue;
                    // at the edge's depth
                    const float t = (float)dot / (float)len2;
                    const float za = (float)v[j].Z, zb = (float)v[j1].Z;
                    float zedge, margin;
                    if (sp.WBuffer)
                    {
                        // (the depth is W, whose reciprocal runs evenly along the edge)
                        const float den = (1.0f - t) * zb + t * za;
                        zedge = den > 0.0f ? za * zb / den : za;
                        margin = 255.0f;
                    }
                    else
                    {
                        zedge = za + t * (zb - za);
                        margin = 512.0f;
                    }
                    margin += 2.0f * fabsf(zb - za) / sqrtf((float)len2);
                    if (fabsf((float)c->Z - zedge) > margin)
                        continue;

                    // in the order they lie along the edge, each place once
                    bool twice = false;
                    for (u32 q = estart; q < SeamPoints.size() && !twice; q++)
                        twice = SeamPoints[q].X == mx && SeamPoints[q].Y == my;
                    if (twice)
                        continue;
                    u32 place = (u32)SeamPoints.size();
                    while (place > estart && SeamPoints[place - 1].T > t)
                        place--;
                    SeamPoints.insert(SeamPoints.begin() + place, SeamPoint{(u16)mx, (u16)my, t, (u8)j});
                    if (SeamPoints.size() - first >= kMaxPoints)
                        break;
                }
                if (SeamPoints.size() - first >= kMaxPoints)
                    break;
            }
        }
        const u32 count = (u32)SeamPoints.size() - first;
        if (count)
        {
            SeamFirst[sp.Poly] = first;
            SeamCount[sp.Poly] = (u8)count;
            SeamAny = true;
            found += count;
        }
    }

    if (stats)
    {
        SeamFindNs.fetch_add((u64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(),
                             std::memory_order_relaxed);
        SeamJoined.fetch_add(found, std::memory_order_relaxed);
        SeamEdgesSeen.fetch_add(nedges, std::memory_order_relaxed);
        SeamEdgesOpen.fetch_add(nopen, std::memory_order_relaxed);
        const u64 frames = SeamFrames.fetch_add(1, std::memory_order_relaxed) + 1;
        if ((frames % 600) == 0)
            Log(LogLevel::Info, "VKRenderer3D seam joins: %.1f corners on edges and %.1f slivers a scene, found in %.1f us a scene "
                "(%llu scenes; %.0f edges a scene, %.0f of them open)\n",
                (double)SeamJoined.load(std::memory_order_relaxed) / (double)frames,
                (double)SeamSlivers.load(std::memory_order_relaxed) / (double)frames,
                (double)SeamFindNs.load(std::memory_order_relaxed) / 1000.0 / (double)frames, (unsigned long long)frames,
                (double)SeamEdgesSeen.load(std::memory_order_relaxed) / (double)frames,
                (double)SeamEdgesOpen.load(std::memory_order_relaxed) / (double)frames);
    }
}

// The slivers of a polygon FindSeamJoins() found corners for: for each such
// corner a vertex of the polygon's own, at the corner's position (as its
// own polygon places it), and a triangle from the edge out to it, after
// the polygon's triangles. Only a triangle that turns the polygon's way is
// drawn: the corner lies outside the edge and the polygon grows to it, by
// less than a tenth of a DS pixel. A corner inside the edge needs nothing
// (the neighbour reaches in as far), and the polygon keeps every pixel it
// had. Several corners on one edge make a fan from the edge's start.
// The new vertex has what the edge has at its place: W with its reciprocal
// even along the edge, colour and texture coordinates with perspective as
// the triangles interpolate them, depth along the edge. The texture
// coordinates are drawn a sixteenth towards the polygon's middle, so the
// sliver samples the texels along the polygon's border and not, from a
// coordinate on the very end of a repeating texture, its other side.
// Not for a polygon whose draw works its outline out per pixel (its outline
// weights are made for its own triangles).
u32* VKRenderer3D::BuildSeamJoins(RendererPolygon* rp, u32 n, u8 shape, u32* base, u32* vptr, BuildCursor& c)
{
    const u32 pi = (u32)(rp->PolyData - GPU3D.PolygonRAM);
    SeamVtx[pi] = 0;
    if (rp->RenderKey & kOutlinePoly)
        return vptr;
    // the polygon's own vertices in what was written (after the centre of a centre fan)
    const u32 ring = (shape == Shape_CentreFan) ? 1 : 0;
    const u32 have = (u32)(vptr - base) / 7;
    if (have < ring + n)
        return vptr;
    auto px = [&](u32 k) { return (s64)(base[k * 7] & 0xFFFF); };
    auto py = [&](u32 k) { return (s64)(base[k * 7] >> 16); };

    // which way the polygon turns, and its middle's texture coordinates
    s64 area = 0;
    s32 cs = 0, ct = 0;
    for (u32 j = 0; j < n; j++)
    {
        const u32 a = ring + j, b = ring + (j + 1 == n ? 0 : j + 1);
        area += px(a) * py(b) - px(b) * py(a);
        cs += (s16)(base[a * 7 + 3] & 0xFFFF);
        ct += (s16)(base[a * 7 + 3] >> 16);
    }
    if (area == 0)
        return vptr;
    const float mids = (float)cs / (float)n, midt = (float)ct / (float)n;

    const SeamPoint* pt = &SeamPoints[SeamFirst[pi]];
    const u32 npt = SeamCount[pi];
    const u32 trifirst = (u32)SeamTris.size();
    u32 extra = 0;
    for (u32 k = 0; k < npt;)
    {
        // the corners of one edge
        u32 all = 1;
        while (k + all < npt && pt[k + all].Edge == pt[k].Edge)
            all++;
        const u32 npts = k;
        k += all;
        const u32 edge = pt[npts].Edge;
        const u32 m = std::min<u32>(all, kSeamFanMax);
        const u32 a = ring + edge, b = ring + (edge + 1 == n ? 0 : edge + 1);
        // the fan's triangles from the edge's start over the corners to its
        // end, those that turn the polygon's way
        s64 fx[kSeamFanMax + 1], fy[kSeamFanMax + 1];
        for (u32 q = 0; q < m; q++)
        {
            fx[q] = (pt[npts + q].X * ScaleFactor) >> 4;
            fy[q] = (pt[npts + q].Y * ScaleFactor) >> 4;
        }
        fx[m] = px(b);
        fy[m] = py(b);
        u32 keep = 0;
        for (u32 q = 0; q < m; q++)
        {
            const s64 d = (fx[q] - px(a)) * (fy[q + 1] - py(a)) - (fx[q + 1] - px(a)) * (fy[q] - py(a));
            if (d != 0 && (d > 0) == (area > 0))
                keep |= 1u << q;
        }
        if (!keep)
            continue;
        if ((s32)m > c.SpareVtx || (s32)(3 * m) > c.SpareIdx || have + extra + m > 255 || SeamTris.size() + m > 0xFFFF)
            continue;
        c.SpareVtx -= (s32)m;

        const u32* va = &base[a * 7];
        const u32* vb = &base[b * 7];
        // (bit 9 of a vertex's attribute word: a W-buffered polygon)
        const bool wbuffer = (va[4] >> 9) & 1;
        const float wa = (float)(va[1] >> 16), wb = (float)(vb[1] >> 16);
        const double za = (double)((u64)(va[1] & 0xFFFF) << ((va[4] >> 16) & 0x1F));
        const double zb = (double)((u64)(vb[1] & 0xFFFF) << ((vb[4] >> 16) & 0x1F));
        for (u32 q = 0; q < m; q++)
        {
            const float t = pt[npts + q].T;
            // the weights of the edge's two ends with perspective
            float pa = 1.0f - t, pb = t, w = wa;
            if (wa > 0.0f && wb > 0.0f)
            {
                const float fa = (1.0f - t) / wa, fb = t / wb;
                w = 1.0f / (fa + fb);
                pa = fa * w;
                pb = fb * w;
            }
            const double zf = wbuffer ? (double)pa * za + (double)pb * zb : za + (double)t * (zb - za);
            u32 z = (u32)std::clamp(zf, 0.0, 16777215.0);
            u32 zshift = 0;
            if (z > 0xFFFF)
            {
                zshift = 16 - (u32)__builtin_clz(z);
                z >>= zshift;
            }
            const u32 wi = (u32)std::clamp((s32)lrintf(w), 1, 0xFFFF);
            u32 col = va[2] & 0xFF000000;
            for (u32 ch = 0; ch < 24; ch += 8)
                col |= (u32)std::clamp((s32)lrintf(pa * (float)((va[2] >> ch) & 0xFF) + pb * (float)((vb[2] >> ch) & 0xFF)), 0, 255) << ch;
            float ts = pa * (float)(s16)(va[3] & 0xFFFF) + pb * (float)(s16)(vb[3] & 0xFFFF);
            float tt = pa * (float)(s16)(va[3] >> 16) + pb * (float)(s16)(vb[3] >> 16);
            ts += (mids - ts) * (1.0f / 16.0f);
            tt += (midt - tt) * (1.0f / 16.0f);

            *vptr++ = (u32)fx[q] | ((u32)fy[q] << 16);
            *vptr++ = z | (wi << 16);
            *vptr++ = col;
            *vptr++ = (u32)(u16)(s16)lrintf(ts) | ((u32)(u16)(s16)lrintf(tt) << 16);
            *vptr++ = (va[4] & ~((0x1Fu << 16) | 7u)) | (zshift << 16) | 7u;
            *vptr++ = va[5];
            *vptr++ = va[6];
        }
        for (u32 q = 0; q < m; q++)
        {
            if (!((keep >> q) & 1))
                continue;
            const u32 second = have + extra + q;
            const u32 third = (q + 1 < m) ? second + 1 : b;
            SeamTris.push_back({(u8)a, (u8)second, (u8)third});
            c.SpareIdx -= 3;
        }
        extra += m;
    }
    const u32 ntri = (u32)SeamTris.size() - trifirst;
    SeamVtx[pi] = (u8)extra;
    SeamTriFirst[pi] = trifirst;
    rp->SeamTris = (u8)ntri;
    SeamSlivers.fetch_add(ntri, std::memory_order_relaxed);
    return vptr;
}

// The outline weights of vertex j of a polygon of n vertices drawn as
// triangles around its first vertex (kOutlineBits[n][j], bits 0-2). A weight
// that is 0 at both ends of an edge of the polygon and 1 at the triangle's
// third vertex falls to 0 on that edge, so the fragment shader can tell the
// pixels along the polygon's outline from the ones inside it (the edge
// marking flag of an opaque pixel whose polygon can leave pixels out, see
// 3DRenderFS). Weight 0 is 1 at the first vertex only (every triangle's far
// side is on the outline), weights 1 and 2 are for the sides of the first and
// the last triangle that end in it. A quad has both in one weight (1 at the
// vertex across). With five or more vertices the middle triangles see those
// two weights fall to 0 at the first vertex itself: a few pixels around that
// corner count as outline. (A table: the polygon build keeps its shape.)
static constexpr struct OutlineTable
{
    u8 Bits[11][10];
    constexpr OutlineTable() : Bits()
    {
        for (u32 n = 0; n < 11; n++)
            for (u32 j = 0; j < 10; j++)
            {
                const u32 a = (j == 0) ? 1 : 0;
                if (n == 4)
                    Bits[n][j] = (u8)(a | ((j == 2) ? 2 : 0) | 4);
                else
                    Bits[n][j] = (u8)(a | ((j >= 2) ? 2 : 0) | ((j >= 1 && j + 2 <= n) ? 4 : 0));
            }
    }
} kOutlineTable;
static constexpr const u8 (*kOutlineBits)[10] = kOutlineTable.Bits;

// Marks the polygons whose opaque draw may have to work the edge flag out per
// pixel (kOutlinePoly in their render key, so a batch is all of one kind;
// OutlineResolve() takes the mark back where it changes nothing) and gives
// the outline weights of a polygon's vertices.
// Such a polygon: one of polygon alpha 31 with a modulated texture whose
// texels, in the rectangle the polygon samples (texalpha; looked up again
// for an opaque polygon, whose texalpha covers its whole layer), are both
// of alpha 31 (opaque pixels, which write the polygon ID) and below it
// (pixels the opaque draw leaves out). Below 31
// is alpha 1 to 30 for an A3I5 or A5I3 texture (its translucent draw), or
// alpha 0 for the transparent colour of a paletted texture or a direct
// colour texel without its alpha bit (an opaque polygon, as Solatorobo's
// dialogue portraits: cut out by colour 0 of a rectangle, edge marking on).
// Where every texel it samples has alpha 31 the polygon writes each pixel it
// covers and the flag on all of them marks the same pixels; where none has,
// there is no opaque pixel.
// The weights: the table row of the vertex count, unless neighbours in the
// polygon's ring lie on the same pixel (a triangle sent as a quad, a clipped
// corner): the triangles between those have no pixels and the ring that is
// left has fewer sides, so each vertex takes the weights of its place in that
// ring (written to tmp). Only the marked polygons have their weights read:
// the others get the plain row without a look at their vertices.
// Its own function: the polygon build keeps its shape.
[[gnu::noinline]] const u8* VKRenderer3D::OutlineWeights(const Polygon* poly, RendererPolygon* rp, u32 texalpha, u32 texlayer, u8* tmp)
{
    const u32 n = poly->NumVertices;
    const u8* row = kOutlineBits[n];
    // a texture of the cache (not a capture), modulated
    const bool texmod = rp->TexID != 0 && rp->TexID != (u32)-1 && rp->TexID != (u32)-2 && !(rp->BlendMode & 1);
    const bool leavesout = (texalpha & (TexcacheVulkanLoader::AlphaPartial | TexcacheVulkanLoader::AlphaLow)) != 0;
    // (an opaque polygon only in a frame with edge marking: elsewhere nothing
    // reads the flag, and its draws and batches stay the ones they were)
    const bool opaqueok = OutlineOpaque && (OutlineMask & GPU3D.RenderDispCnt & (1<<5));
    if (!((poly->Translucent || opaqueok) && !poly->IsShadow && !poly->IsShadowMask && texmod &&
          ((poly->Attr >> 16) & 0x1F) == 31 && (texalpha & TexcacheVulkanLoader::AlphaFull) && leavesout))
        return row;
    // An opaque polygon's texalpha is that of its whole layer: a wall that
    // samples only the opaque part of a texture with transparent texels
    // elsewhere leaves nothing out, so the rectangle it samples decides
    if (!poly->Translucent)
    {
        const u32 rect = TexelAlpha(poly, rp->TexID, texlayer, false);
        if (!((rect & TexcacheVulkanLoader::AlphaFull) &&
              (rect & (TexcacheVulkanLoader::AlphaPartial | TexcacheVulkanLoader::AlphaLow))))
            return row;
    }
    rp->RenderKey |= kOutlinePoly;

    u8 place[10];
    u32 m = 0;
    bool same = false;
    for (u32 j = 0; j < n; j++)
    {
        const Vertex* v = poly->Vertices[j];
        if (m > 0)
        {
            const Vertex* p = poly->Vertices[j - 1];
            const Vertex* f = poly->Vertices[0];
            const bool asprev = v->FinalPosition[0] == p->FinalPosition[0] && v->FinalPosition[1] == p->FinalPosition[1];
            // (the last ones back on the first vertex)
            const bool asfirst = j + 1 == n && v->FinalPosition[0] == f->FinalPosition[0] && v->FinalPosition[1] == f->FinalPosition[1];
            if (asprev || asfirst)
            {
                place[j] = (u8)(asprev ? m - 1 : 0);
                same = true;
                continue;
            }
        }
        place[j] = (u8)m++;
    }
    if (!same)
        return row;
    row = kOutlineBits[m];
    for (u32 j = 0; j < n; j++)
        tmp[j] = row[place[j]];
    return tmp;
}

// Whether a polygon of four or more vertices has texture coordinates (when
// textured) or colours off one plane: a fan of triangles interpolates them
// as the DS does only when, divided by W, each lies on one plane over the
// screen (perspective correct interpolation of a planar polygon, which both
// give). Each vertex is checked against the plane of the polygon's largest
// triangle from its first vertex: texture coordinates off by more than two
// texels, the polygon is built as rings (BuildRings(), which gives the DS's
// colours as well). Colours alone do not count, nor polygons under 256
// square pixels or nearer to their plane: Golden Sun's title has dozens of
// such quads a frame (lit models), where a fan differs from the DS by a
// shade or a texel across a few pixels, and rings for all of them cost that
// scene vblanks on the Plus. Phantom Hourglass' sky bands are thousands of
// square pixels and up to 15 texels off
bool VKRenderer3D::DSInterpPlane(const Polygon* poly, bool textured) const
{
    const u32 n = poly->NumVertices;
    if (n < 4 || n > 10 || !textured)
        return false;
    double x[10], y[10], iw[10];
    for (u32 j = 0; j < n; j++)
    {
        if (poly->FinalW[j] <= 0)
            return false;
        x[j] = poly->Vertices[j]->HiresPosition[0];
        y[j] = poly->Vertices[j]->HiresPosition[1];
        iw[j] = 1.0 / (double)poly->FinalW[j];
    }
    // the reference triangle: vertex 0 and the pair giving the largest area
    u32 ra = 0, rb = 0;
    double best = 0.0;
    for (u32 a = 1; a < n; a++)
        for (u32 b = a + 1; b < n; b++)
        {
            const double area = fabs((x[a] - x[0]) * (y[b] - y[0]) - (x[b] - x[0]) * (y[a] - y[0]));
            if (area > best) { best = area; ra = a; rb = b; }
        }
    // (a sliver below a square pixel, in 1/16 pixel units: nothing to see)
    if (best < 256.0)
        return false;
    double area = 0.0;
    for (u32 j = 0; j < n; j++)
    {
        const u32 o = j + 1 == n ? 0 : j + 1;
        area += x[j] * y[o] - x[o] * y[j];
    }
    if (fabs(area) * 0.5 < 256.0 * 256.0)
        return false;
    const double d = (x[ra] - x[0]) * (y[rb] - y[0]) - (x[rb] - x[0]) * (y[ra] - y[0]);
    const Vertex* v0 = poly->Vertices[0];
    const Vertex* va = poly->Vertices[ra];
    const Vertex* vb = poly->Vertices[rb];
    for (u32 k = 1; k < n; k++)
    {
        if (k == ra || k == rb)
            continue;
        // the barycentric weights of vertex k in the reference triangle
        const double la = ((x[k] - x[0]) * (y[rb] - y[0]) - (x[rb] - x[0]) * (y[k] - y[0])) / d;
        const double lb = ((x[ra] - x[0]) * (y[k] - y[0]) - (x[k] - x[0]) * (y[ra] - y[0])) / d;
        const double l0 = 1.0 - la - lb;
        const double piw = l0 * iw[0] + la * iw[ra] + lb * iw[rb];
        if (piw <= 0.0)
            return true;
        auto off = [&](double c0, double ca, double cb, double ck)
        {
            return fabs((l0 * c0 * iw[0] + la * ca * iw[ra] + lb * cb * iw[rb]) / piw - ck);
        };
        const Vertex* vk = poly->Vertices[k];
        for (int t = 0; t < 2; t++)
            if (off(v0->TexCoords[t], va->TexCoords[t], vb->TexCoords[t], vk->TexCoords[t]) > 32.0)
                return true;
    }
    return false;
}

template<typename Get> void VKRenderer3D::SpareRoom(BuildCursor& c, u32 nsrc, Get get) const
{
    // (one fan per polygon: its vertices, and three indices per triangle; a
    // line is drawn with two vertices at most and no more indices)
    s32 vtx = 0, idx = 0;
    for (u32 i = 0; i < nsrc; i++)
    {
        const Polygon* poly = get(i);
        if (poly->Degenerate)
            continue;
        vtx += (s32)poly->NumVertices + 1;
        idx += 3 * std::max<s32>((s32)poly->NumVertices - 2, 2);
    }
    c.SpareVtx = (s32)(sizeof(VertexBuffer) / (7 * sizeof(u32))) - vtx;
    c.SpareIdx = (s32)EdgeIndicesOffset - idx;
}

// Builds the polygon as rings (see DSInterpOn in the header): ring 0 its own
// vertices, rings 1 to K each a copy of it drawn towards its centre (a
// fraction k / (K + 1) of the way, on whole render pixels), then the centre;
// the triangles run between neighbouring rings (BuildIndices(), Shape_Rings),
// so the pixels covered are the polygon's and no edge is shared with another
// polygon but its own. Every vertex, the polygon's own too, gets the texture
// coordinates and colour the DS gives the pixel at its place: on the vertex's
// row, the points where the row crosses the polygon's left and right edge,
// each interpolated along its edge with perspective (the weight of an edge's
// second vertex t w0 / ((1 - t) w1 + t w0) at the fraction t of its height),
// then the place between them the same way across the row. Depth and W follow the
// polygon's plane, as the fan has them. K from the polygon's size (1 to 6
// rings); false (built as a fan) when the polygon is not convex, too narrow
// for the rings, or the buffers have no room left for them
bool VKRenderer3D::BuildRings(const Polygon* poly, u32 vtxattr, const u8* outline, u32 texlayer, u32 alpha24, u32 texsize,
                              BuildCursor& c, u32& nout)
{
    const u32 n = poly->NumVertices;
    const int sc = ScaleFactor > 1 ? ScaleFactor : 1;
    float x[10], y[10], w[10], a[10][5];
    u32 vx[10], vy[10];
    for (u32 j = 0; j < n; j++)
    {
        const Vertex* vtx = poly->Vertices[j];
        // the positions SetupVertex() gives the vertices
        if (ScaleFactor > 1 && VtxDSGrid)
        {
            vx[j] = vtx->FinalPosition[0] * ScaleFactor;
            vy[j] = vtx->FinalPosition[1] * ScaleFactor;
        }
        else if (ScaleFactor > 1)
        {
            vx[j] = (vtx->HiresPosition[0] * ScaleFactor) >> 4;
            vy[j] = (vtx->HiresPosition[1] * ScaleFactor) >> 4;
        }
        else
        {
            vx[j] = vtx->FinalPosition[0];
            vy[j] = vtx->FinalPosition[1];
        }
        x[j] = (float)vx[j];
        y[j] = (float)vy[j];
        w[j] = (float)poly->FinalW[j];
        a[j][0] = vtx->TexCoords[0];
        a[j][1] = vtx->TexCoords[1];
        a[j][2] = (float)vtx->FinalColor[0];
        a[j][3] = (float)vtx->FinalColor[1];
        a[j][4] = (float)vtx->FinalColor[2];
        if (w[j] <= 0.0f)
            return false;
    }

    // convex, one turning direction; the centre and how far it is from the edges
    float cx = 0.0f, cy = 0.0f, turn = 0.0f, ymin = y[0], ymax = y[0];
    for (u32 j = 0; j < n; j++)
    {
        cx += x[j];
        cy += y[j];
        ymin = std::min(ymin, y[j]);
        ymax = std::max(ymax, y[j]);
        const u32 j1 = j + 1 == n ? 0 : j + 1, j2 = j1 + 1 == n ? 0 : j1 + 1;
        const float cr = (x[j1] - x[j]) * (y[j2] - y[j1]) - (y[j1] - y[j]) * (x[j2] - x[j1]);
        if (cr != 0.0f)
        {
            if (turn != 0.0f && (cr > 0.0f) != (turn > 0.0f))
                return false;
            turn = cr;
        }
    }
    cx /= (float)n;
    cy /= (float)n;
    float dmin = 1e9f, extent = 0.0f;
    for (u32 j = 0; j < n; j++)
    {
        const u32 j1 = j + 1 == n ? 0 : j + 1;
        const float ex = x[j1] - x[j], ey = y[j1] - y[j], len = sqrtf(ex * ex + ey * ey);
        if (len > 0.0f)
            dmin = std::min(dmin, fabsf(ex * (cy - y[j]) - ey * (cx - x[j])) / len);
        extent = std::max(extent, sqrtf((x[j] - cx) * (x[j] - cx) + (y[j] - cy) * (y[j] - cy)));
    }
    // rings about 12 DS pixels apart, at most 6; the outermost one at least
    // 1.5 render pixels inside every edge (so rounding keeps it inside)
    int rings = std::clamp((int)(extent / (6.0f * (float)sc)), 1, 10);
    while (rings > 0 && dmin / (float)(rings + 1) < 1.5f)
        rings--;
    if (rings <= 0)
        return false;
    const s32 morevtx = (s32)(n * rings + 1) - (s32)n;
    const s32 moreidx = (s32)(3 * (2 * n * rings + n)) - (s32)(3 * (n - 2));
    if (morevtx > c.SpareVtx || moreidx > c.SpareIdx || n * (rings + 1) + 1 > 255)
        return false;
    c.SpareVtx -= morevtx;
    c.SpareIdx -= moreidx;

    // the DS's attributes at the point (px, py) of the polygon. (Taken at the
    // place itself, as the fan's vertices have them: moved half a DS pixel
    // to the DS's sample point, the vertices on the polygon's edges took the
    // attributes of points further along those edges, and textures looked cut
    // off along the top edges of Phantom Hourglass' sky bands)
    auto dsAt = [&](float px, float py, float out[5])
    {
        const float qy = std::clamp(py, ymin, ymax), qx = px;
        float xl = 1e9f, xr = -1e9f, wl = 1.0f, wr = 1.0f, al[5] {}, ar[5] {};
        for (u32 j = 0; j < n; j++)
        {
            const u32 o = j + 1 == n ? 0 : j + 1;
            if (y[j] == y[o] || qy < std::min(y[j], y[o]) || qy > std::max(y[j], y[o]))
                continue;
            const float t = (qy - y[j]) / (y[o] - y[j]);
            const float xe = x[j] + (x[o] - x[j]) * t;
            const float den = (1.0f - t) * w[o] + t * w[j];
            const float f = den > 0.0f ? (t * w[j]) / den : t;
            float ae[5];
            for (int k = 0; k < 5; k++)
                ae[k] = a[j][k] + (a[o][k] - a[j][k]) * f;
            const float we = w[j] + (w[o] - w[j]) * f;
            if (xe < xl) { xl = xe; wl = we; memcpy(al, ae, sizeof(ae)); }
            if (xe > xr) { xr = xe; wr = we; memcpy(ar, ae, sizeof(ae)); }
        }
        if (xr < xl)
        {
            memcpy(out, a[0], sizeof(float) * 5);
            return;
        }
        float f = 0.0f;
        if (xr - xl > 1e-3f)
        {
            const float t = std::clamp((qx - xl) / (xr - xl), 0.0f, 1.0f);
            const float den = (1.0f - t) * wr + t * wl;
            f = den > 0.0f ? (t * wl) / den : t;
        }
        for (int k = 0; k < 5; k++)
            out[k] = al[k] + (ar[k] - al[k]) * f;
    };

    // one vertex as SetupVertex() writes it, the attributes given
    u32* vptr = c.Vtx;
    auto put = [&](u32 px, u32 py, u32 z, u32 wv, const float at[5], u32 attr)
    {
        u32 zshift = 0;
        if (z > 0xFFFF)
        {
            zshift = 16 - (u32)__builtin_clz(z);
            z >>= zshift;
        }
        auto col = [](float v) { return (u32)std::clamp((int)lrintf(v), 0, 511) >> 1; };
        auto tc = [](float v) { return (u32)(u16)(s16)std::clamp((int)lrintf(v), -32768, 32767); };
        *vptr++ = px | (py << 16);
        *vptr++ = z | (wv << 16);
        *vptr++ = col(at[2]) | (col(at[3]) << 8) | (col(at[4]) << 16) | alpha24;
        *vptr++ = tc(at[0]) | (tc(at[1]) << 16);
        *vptr++ = attr | (zshift << 16);
        *vptr++ = texlayer;
        *vptr++ = texsize;
    };

    // ring 0: the polygon's vertices, their own depth and W
    for (u32 j = 0; j < n; j++)
    {
        float at[5];
        dsAt(x[j], y[j], at);
        put(vx[j], vy[j], (u32)poly->FinalZ[j], (u32)poly->FinalW[j], at, vtxattr | outline[j]);
    }
    // the rings and the centre: depth and W on the polygon's plane, from the
    // fan triangle (0, i, i + 1) the point lies in (the one it is least
    // outside of): Z linear on the screen, W (and a W-buffer depth, which
    // goes with W) the reciprocal of a linear 1 / W
    auto plane = [&](float px, float py, u32& zo, u32& wo)
    {
        float bestl[3] = {1.0f, 0.0f, 0.0f};
        u32 bi = 1;
        float bestmin = -1e9f;
        for (u32 i = 1; i + 1 < n; i++)
        {
            const float d = (x[i] - x[0]) * (y[i + 1] - y[0]) - (x[i + 1] - x[0]) * (y[i] - y[0]);
            if (d == 0.0f)
                continue;
            const float la = ((px - x[0]) * (y[i + 1] - y[0]) - (x[i + 1] - x[0]) * (py - y[0])) / d;
            const float lb = ((x[i] - x[0]) * (py - y[0]) - (px - x[0]) * (y[i] - y[0])) / d;
            const float l0 = 1.0f - la - lb;
            const float m = std::min(l0, std::min(la, lb));
            if (m > bestmin)
            {
                bestmin = m;
                bestl[0] = l0; bestl[1] = la; bestl[2] = lb;
                bi = i;
            }
        }
        const u32 vi[3] = {0, bi, bi + 1};
        double iw = 0.0, ziw = 0.0, zl = 0.0;
        for (int k = 0; k < 3; k++)
        {
            iw += bestl[k] / (double)poly->FinalW[vi[k]];
            ziw += bestl[k] * (double)poly->FinalZ[vi[k]] / (double)poly->FinalW[vi[k]];
            zl += bestl[k] * (double)poly->FinalZ[vi[k]];
        }
        const double wv = iw > 0.0 ? 1.0 / iw : (double)poly->FinalW[0];
        const double zv = poly->WBuffer ? (iw > 0.0 ? ziw / iw : (double)poly->FinalZ[0]) : zl;
        wo = (u32)std::clamp(llround(wv), 1LL, 0xFFFFLL);
        zo = (u32)std::clamp(llround(zv), 0LL, 0xFFFFFFLL);
    };
    for (int k = 1; k <= rings; k++)
    {
        const float f = 1.0f - (float)k / (float)(rings + 1);
        for (u32 j = 0; j < n; j++)
        {
            const u32 px = (u32)lrintf(cx + (x[j] - cx) * f), py = (u32)lrintf(cy + (y[j] - cy) * f);
            float at[5];
            dsAt((float)px, (float)py, at);
            u32 z, wv;
            plane((float)px, (float)py, z, wv);
            put(px, py, z, wv, at, vtxattr | 7);
        }
    }
    {
        const u32 px = (u32)lrintf(cx), py = (u32)lrintf(cy);
        float at[5];
        dsAt((float)px, (float)py, at);
        u32 z, wv;
        plane((float)px, (float)py, z, wv);
        put(px, py, z, wv, at, vtxattr | 7);
    }
    nout = n * (rings + 1) + 1;
    return true;
}

u8 VKRenderer3D::BuildPolygon(Polygon* poly, RendererPolygon* rp, BuildCursor& c, u32& nout, u32 curtexid, u32 curtexlayer)
{
    SetupPolygon(rp, poly);

    u32 polyattr = poly->Attr;
    u32 texparam = poly->TexParam & ~0xC00F0000;

    u32 alpha = (polyattr >> 16) & 0x1F;

    // all six polygon ID bits (24-29) go to the shaders: the edge
    // marking pass compares the opaque polygon IDs
    u32 vtxattr = polyattr & 0x3F00C8F0;
    if (poly->FacingView) vtxattr |= (1<<8);
    if (poly->WBuffer)    vtxattr |= (1<<9);


    rp->TexID = curtexid;
    rp->TexRepeat = (poly->TexParam >> 16) & 0xF;
    rp->BlendMode = (polyattr >> 4) & 0x3;
    // an opaque pixel is col.a >= 30.5/31 with col.a = vertex alpha (the
    // polygon alpha) times the texel alpha, or the vertex alpha alone
    // with decal (blend mode bit 0) or no texture
    const bool cachetex = curtexid != 0 && curtexid != (u32)-1 && curtexid != (u32)-2;
    // every texel of its layer has alpha 31
    const bool layeropaque = cachetex && TexLoader.LayerOpaque(curtexid, curtexlayer & 0xFFFF);
    rp->NoAlphaTest = alpha == 31 && (curtexid == 0 || (rp->BlendMode & 1) || layeropaque);
    // Draws that cannot write a pixel are left out (DrawsNothing). The
    // pixel alpha is the polygon alpha times the texel alpha (t/31) with
    // modulate, toon or highlight, or the polygon alpha alone with decal
    // or no texture. The texels a polygon samples lie in the rectangle of
    // its texture coordinates (TexelAlpha), so for a translucent polygon
    // only that rectangle is looked at
    const bool modulate = !(rp->BlendMode & 1);
    u32 texalpha = TexcacheVulkanLoader::AlphaAll;
    if (cachetex && modulate && !NoEmptySkip)
    {
        // (an opaque layer has alpha 31 in every block of its alpha map, so
        // any rectangle of it holds AlphaFull texels and no others: the map
        // is not looked at)
        const bool whole = !poly->Translucent || poly->IsShadow || poly->IsShadowMask;
        if (layeropaque)
        {
            texalpha = TexcacheVulkanLoader::AlphaFull;
            if (BuildCheck && texalpha != TexelAlpha(poly, curtexid, curtexlayer & 0xFFFF, whole))
            {
                Log(LogLevel::Error, "VKRenderer3D: opaque layer %u/%u with other texel classes\n", curtexid, curtexlayer & 0xFFFF);
                abort();
            }
        }
        else
            texalpha = TexelAlpha(poly, curtexid, curtexlayer & 0xFFFF, whole);
    }
    rp->TexAlpha = (u8)texalpha;
    // no pixel reaches alpha 31: the opaque draws discard every fragment
    rp->NoOpaquePixels = !poly->IsShadowMask && cachetex && modulate &&
        !(texalpha & TexcacheVulkanLoader::AlphaFull);
    // no pixel has an alpha from 1 to 30: the translucent draws discard
    // every fragment (polygon alpha 31 with texels of alpha 0 or 31 only,
    // or texels of alpha 0 only)
    rp->NoTranslucentPixels = !poly->IsShadowMask && !poly->IsShadow &&
        ((alpha == 31 && (curtexid == 0 || !modulate ||
                          (cachetex && !(texalpha & TexcacheVulkanLoader::AlphaPartial)))) ||
         (cachetex && modulate &&
          !(texalpha & (TexcacheVulkanLoader::AlphaFull | TexcacheVulkanLoader::AlphaPartial))));

    u32* vptr = c.Vtx;
    nout = 0;
    u8 shape;
    const u32 alpha24 = alpha << 24;

    // Bits 0-2 of each vertex's attribute word: three outline weights (see
    // 3DRenderVS, fOutline, and kOutlineBits)
    // (and the mark of the polygons whose opaque draw may read them)
    u8 outlinetmp[10];
    const u8* outline = OutlineWeights(poly, rp, texalpha, curtexlayer & 0xFFFF, outlinetmp);
    const u32 texsize = TextureWidth(poly->TexParam) | (TextureHeight(poly->TexParam) << 16);

    // Above 1x the vertices take the sub-pixel (1/16) positions, which only
    // follow the DS's whole pixel positions inside each pixel. Two polygons
    // a game lays edge to edge on the same DS row can then end at different
    // fractions of it (Golden Sun's speech bubble: a row of quads ends at
    // y 152.06, the next row starts at 152.25), and the scaled rows between
    // them show what lies behind, a line the DS never draws. A screen
    // aligned rectangle (one W and one Z at every vertex, every edge
    // horizontal or vertical on the DS grid) is a 2D layout piece, a panel
    // or a tile built from a 3D quad: it gets nothing from the sub-pixel
    // positions, so it goes on the DS grid, scaled, and rectangles that meet
    // on the DS meet at every scale. Model polygons (triangles, slanted
    // edges, depth across the polygon) keep the sub-pixel positions.
    //
    // A rectangle that shares a corner with a polygon that is not one stays
    // off the grid with it: MarkGridPolygons() decides for the frame's
    // polygons together.
    VtxDSGrid = false;
    if (ScaleFactor > 1 && GridAny)
    {
        const u32 pi = (u32)(poly - GPU3D.PolygonRAM);
        VtxDSGrid = (GridPolys[pi >> 6] >> (pi & 63)) & 1;
    }

    // assemble vertices
    if (poly->Type == 1) // line
    {
        rp->PrimType = Prim_Lines;
        shape = Shape_Line;

        u32 lastx, lasty;
        for (u32 j = 0; j < poly->NumVertices; j++)
        {
            Vertex* vtx = poly->Vertices[j];

            if (j > 0)
            {
                if (lastx == vtx->FinalPosition[0] &&
                    lasty == vtx->FinalPosition[1]) continue;
            }

            lastx = vtx->FinalPosition[0];
            lasty = vtx->FinalPosition[1];

            vptr = SetupVertex(poly, j, vtx, vtxattr, curtexlayer, alpha24, texsize, vptr);
            c.NumVtx++;
            nout++;
            if (nout >= 2) break;
        }
    }
    else if (poly->NumVertices == 3) // regular triangle
    {
        rp->PrimType = Prim_Triangles;
        shape = Shape_Triangle;

        for (int j = 0; j < 3; j++)
            vptr = SetupVertex(poly, j, poly->Vertices[j], vtxattr | outline[j], curtexlayer, alpha24, texsize, vptr);
        c.NumVtx += 3;
    }
    else if (!BetterPolygons) // quad, pentagon, etc: regular triangle-splitting
    {
        rp->PrimType = Prim_Triangles;
        shape = Shape_Fan;

        // attributes off one plane: rings inside the polygon (BuildRings()),
        // translucent ones only (Phantom Hourglass' sky bands and clouds; its
        // opaque ground quads as rings cost the RG DS about 10 vblanks a
        // minute in its gameplay, GPU bound), not for the draws with builds
        // of their own (the edge flag per pixel, the "equal" test's margin)
        // nor the shadows
        if (DSInterpOn && poly->Translucent && !(rp->RenderKey & kOutlinePoly) && !(polyattr & (1<<14)) && !poly->IsShadow &&
            !poly->IsShadowMask && DSInterpPlane(poly, TexEnable && ((poly->TexParam >> 26) & 0x7) != 0) &&
            BuildRings(poly, vtxattr, outline, curtexlayer, alpha24, texsize, c, nout))
        {
            shape = Shape_Rings;
            rp->RingSides = (u8)poly->NumVertices;
            RingPolys.fetch_add(1, std::memory_order_relaxed);
            RingVertices.fetch_add(nout, std::memory_order_relaxed);
            vptr = c.Vtx + nout * 7;
            c.NumVtx += nout;
        }
        else
        {
            for (u32 j = 0; j < poly->NumVertices; j++)
                vptr = SetupVertex(poly, j, poly->Vertices[j], vtxattr | outline[j], curtexlayer, alpha24, texsize, vptr);
            c.NumVtx += poly->NumVertices;
        }
    }
    else
    {
        rp->PrimType = Prim_Triangles;
        shape = Shape_CentreFan;

        // attempt at 'better' splitting
        // this doesn't get rid of the error while splitting a bigger polygon into triangles
        // but we can attempt to reduce it

        u32 cX = 0, cY = 0;
        float cZ = 0;
        float cW = 0;

        float cR = 0, cG = 0, cB = 0;
        float cS = 0, cT = 0;

        for (u32 j = 0; j < poly->NumVertices; j++)
        {
            Vertex* vtx = poly->Vertices[j];

            cX += vtx->HiresPosition[0];
            cY += vtx->HiresPosition[1];

            float fw = (float)poly->FinalW[j] * poly->NumVertices;
            cW += 1.0f / fw;

            if (poly->WBuffer) cZ += poly->FinalZ[j] / fw;
            else               cZ += poly->FinalZ[j];

            cR += (vtx->FinalColor[0] >> 1) / fw;
            cG += (vtx->FinalColor[1] >> 1) / fw;
            cB += (vtx->FinalColor[2] >> 1) / fw;

            cS += vtx->TexCoords[0] / fw;
            cT += vtx->TexCoords[1] / fw;
        }

        cX /= poly->NumVertices;
        cY /= poly->NumVertices;

        cW = 1.0f / cW;

        if (poly->WBuffer) cZ *= cW;
        else               cZ /= poly->NumVertices;

        cR *= cW;
        cG *= cW;
        cB *= cW;

        cS *= cW;
        cT *= cW;

        if (VtxDSGrid)
        {
            // the centre of the DS grid positions (in 1/16 pixels as above)
            cX = 0; cY = 0;
            for (u32 j = 0; j < poly->NumVertices; j++)
            {
                cX += poly->Vertices[j]->FinalPosition[0] << 4;
                cY += poly->Vertices[j]->FinalPosition[1] << 4;
            }
            cX /= poly->NumVertices;
            cY /= poly->NumVertices;
        }
        cX = (cX * ScaleFactor) >> 4;
        cY = (cY * ScaleFactor) >> 4;

        u32 w = (u32)cW;

        u32 z = (u32)cZ;
        u32 zshift = 0;
        if (z > 0xFFFF)
        {
            zshift = 16 - (u32)__builtin_clz(z);
            z >>= zshift;
        }

        // build center vertex
        *vptr++ = cX | (cY << 16);
        *vptr++ = z | (w << 16);

        *vptr++ =  (u32)cR |
                  ((u32)cG << 8) |
                  ((u32)cB << 16) |
                  (alpha << 24);

        *vptr++ = (u16)cS | ((u16)cT << 16);

        // (outline weights: 0 is 1 at the centre only, 1 and 2 are 1 everywhere)
        *vptr++ = vtxattr | (zshift << 16) | 7;
        *vptr++ = curtexlayer;
        *vptr++ = TextureWidth(texparam) | (TextureHeight(texparam) << 16);

        // the polygon around it
        for (u32 j = 0; j < poly->NumVertices; j++)
            vptr = SetupVertex(poly, j, poly->Vertices[j], vtxattr | 6, curtexlayer, alpha24, texsize, vptr);
        c.NumVtx += 1 + poly->NumVertices;
    }

    // Out to the corners of other polygons on its edges (FindSeamJoins()).
    // The bank build looks for them once every polygon is set up, from the
    // rows taken here, and makes the slivers when it puts the vertices in
    // their sorted order; the sorted build has looked already
    if (SeamRows)
        TakeSeamRow(poly);
    else if (SeamAny && shape != Shape_Line && SeamCount[(u32)(poly - GPU3D.PolygonRAM)])
    {
        vptr = BuildSeamJoins(rp, poly->NumVertices, shape, c.Vtx, vptr, c);
        c.NumVtx += SeamVtx[(u32)(poly - GPU3D.PolygonRAM)];
    }

    c.Vtx = vptr;
    return shape;
}

// Writes the triangle (or line) indices and the edge indices of a polygon
// whose vertices BuildPolygon() wrote from vertex first on
void VKRenderer3D::BuildIndices(RendererPolygon* rp, u8 shape, u32 first, u32 nout, u32 numvertices,
                                u32& iidx, u32& eidx)
{
    rp->IndicesOffset = iidx;
    switch (shape)
    {
    case Shape_Line:
        for (u32 j = 0; j < nout; j++)
            IndexBuffer[iidx++] = first + j;
        break;
    case Shape_Triangle:
        IndexBuffer[iidx++] = first;
        IndexBuffer[iidx++] = first + 1;
        IndexBuffer[iidx++] = first + 2;
        break;
    case Shape_Fan:
        for (u32 j = 2; j < numvertices; j++)
        {
            IndexBuffer[iidx++] = first;
            IndexBuffer[iidx++] = first + j - 1;
            IndexBuffer[iidx++] = first + j;
        }
        break;
    case Shape_CentreFan:
        // vertex j of the polygon is first + 1 + j
        for (u32 j = 1; j < numvertices; j++)
        {
            IndexBuffer[iidx++] = first;
            IndexBuffer[iidx++] = first + j;
            IndexBuffer[iidx++] = first + j + 1;
        }
        IndexBuffer[iidx++] = first;
        IndexBuffer[iidx++] = first + numvertices;
        IndexBuffer[iidx++] = first + 1;
        break;
    case Shape_Rings:
    {
        // ring 0 is the polygon (vertex j at first + j), ring k at first +
        // k * n + j, the centre last; nout is the polygon's vertex count
        const u32 n = numvertices, rings = nout / n - 1;
        for (u32 k = 0; k < rings; k++)
        {
            const u32 outer = first + k * n, inner = outer + n;
            for (u32 j = 0; j < n; j++)
            {
                const u32 j1 = j + 1 == n ? 0 : j + 1;
                IndexBuffer[iidx++] = outer + j;
                IndexBuffer[iidx++] = outer + j1;
                IndexBuffer[iidx++] = inner + j1;
                IndexBuffer[iidx++] = outer + j;
                IndexBuffer[iidx++] = inner + j1;
                IndexBuffer[iidx++] = inner + j;
            }
        }
        const u32 last = first + rings * n, centre = first + (rings + 1) * n;
        for (u32 j = 0; j < n; j++)
        {
            IndexBuffer[iidx++] = last + j;
            IndexBuffer[iidx++] = last + (j + 1 == n ? 0 : j + 1);
            IndexBuffer[iidx++] = centre;
        }
        break;
    }
    }
    // the slivers BuildSeamJoins() made for it
    if (rp->SeamTris)
    {
        const SeamTri* tri = &SeamTris[SeamTriFirst[(u32)(rp->PolyData - GPU3D.PolygonRAM)]];
        for (u32 k = 0; k < rp->SeamTris; k++)
        {
            IndexBuffer[iidx++] = first + tri[k].A;
            IndexBuffer[iidx++] = first + tri[k].B;
            IndexBuffer[iidx++] = first + tri[k].C;
        }
    }
    rp->NumIndices = iidx - rp->IndicesOffset;

    // the outline runs over as many vertices as the polygon has, from the
    // first one written (the centre with the centre split)
    rp->EdgeIndicesOffset = eidx;
    u32 vidx_cur = first;
    for (u32 j = 1; j < numvertices; j++)
    {
        IndexBuffer[eidx++] = vidx_cur;
        IndexBuffer[eidx++] = vidx_cur + 1;
        vidx_cur++;
    }
    IndexBuffer[eidx++] = vidx_cur;
    IndexBuffer[eidx++] = first;
    rp->NumEdgeIndices = eidx - rp->EdgeIndicesOffset;
}

// Where the vertices of final polygon k lie in VertexBuffer, and their
// bounds in render pixels: what a walk over its indices finds (every vertex
// it wrote is in its index list; nothing for a polygon without indices)
inline void VKRenderer3D::SetPolyBox(int k, u32 first, u32 count)
{
    PolyVtxFirst[k] = (u16)first;
    PolyVtxCount[k] = (u8)count;
    VtxBox& b = PolyBox[k];
    u32 x0 = 0xFFFF, y0 = 0xFFFF, x1 = 0, y1 = 0;
    if (PolygonList[k].NumIndices)
    {
        const u32* v = &VertexBuffer[first * 7];
        for (u32 j = 0; j < count; j++, v += 7)
        {
            // the first word of a vertex: x | y << 16 in render pixels
            const u32 x = v[0] & 0xFFFF, y = v[0] >> 16;
            x0 = std::min(x0, x); x1 = std::max(x1, x);
            y0 = std::min(y0, y); y1 = std::max(y1, y);
        }
    }
    else
        PolyVtxCount[k] = 0;
    b.X0 = (u16)x0; b.Y0 = (u16)y0; b.X1 = (u16)x1; b.Y1 = (u16)y1;
}

// 1 / z interpolated linearly only equals the perspective interpolated z
// when z is proportional to w over the polygon: a vertex whose W-buffer
// depth saturated at 0xFFFFFF (or is 0) breaks that (every polygon counts,
// degenerate ones too)
static inline bool DepthFitsReversed(const Polygon* poly)
{
    for (u32 v = 0; v < poly->NumVertices; v++)
    {
        if (poly->FinalZ[v] == 0 || poly->FinalZ[v] >= 0xFFFFFF)
            return false;
    }
    return true;
}

// the parts of a polygon BuildPolygons reads (its first 208 bytes: vertex
// pointers, depths, attributes and flags)
static inline void PrefetchPolygon(const Polygon* poly)
{
    const char* p = (const char*)poly;
    for (size_t off = 0; off < std::min<size_t>(sizeof(Polygon), 208); off += 64)
        __builtin_prefetch(p + off);
    __builtin_prefetch(p + std::min<size_t>(sizeof(Polygon), 208) - 1);
}

bool VKRenderer3D::BuildPolygons()
{
    const u32 nsrc = GPU3D.RenderNumPolygons;
    Polygon* const* src = GPU3D.RenderPolygonRAM.data();

    // The Y-sorted order jumps around the polygon and vertex RAM the geometry
    // engine filled a frame ago, a cache miss for nearly every polygon and
    // vertex. The polygons of a frame fill one bank of polygon RAM from its
    // start in the order they were submitted, and their vertices follow
    // the same order in vertex RAM: the polygons are set up and their
    // vertices written walking the bank in that order (memory read in
    // sequence), and only the indices are written in the Y-sorted order.
    // The vertices end up elsewhere in the vertex buffer, the draws are the
    // same.
    // (ResolveTextures() looked for the bank: PreBank)
    if (!SortedBuild && PreBank)
    {
        if (BuildPolygonsInBank(PreBank))
        {
            if (BuildCheck)
                CheckBankBuild();
            return BuiltDepthOK;
        }
    }

    BuildCursor c;
    c.Vtx = &VertexBuffer[0];
    SpareRoom(c, nsrc, [src](u32 i) { return (const Polygon*)src[i]; });

    MarkGridPolygons(nsrc, [src](u32 i) { return (const Polygon*)src[i]; });
    SeamRows = false;
    SeamAny = false;
    if (SeamJoinsOn())
    {
        GatherSeamRows(nsrc, [src](u32 i) { return (const Polygon*)src[i]; });
        FindSeamJoins();
    }

    u32 iidx = 0;
    u32 eidx = EdgeIndicesOffset;

    // fetched a few polygons ahead (the polygon, then its vertices once its
    // vertex pointers are in)
    constexpr u32 kPolyAhead = 8, kVtxAhead = 4;
    for (u32 k = 0; k < std::min(nsrc, kPolyAhead); k++)
        PrefetchPolygon(src[k]);
    for (u32 k = 0; k < std::min(nsrc, kVtxAhead); k++)
        for (u32 j = 0; j < src[k]->NumVertices; j++)
            __builtin_prefetch(src[k]->Vertices[j]);

    bool depthok = true;
    int npolys = 0;
    int firsttrans = -1;
    for (u32 si = 0; si < nsrc; si++)
    {
        if (si + kPolyAhead < nsrc)
            PrefetchPolygon(src[si + kPolyAhead]);
        if (si + kVtxAhead < nsrc)
        {
            const Polygon* ahead = src[si + kVtxAhead];
            for (u32 j = 0; j < ahead->NumVertices; j++)
                __builtin_prefetch(ahead->Vertices[j]);
        }

        Polygon* poly = src[si];

        if (depthok)
            depthok = DepthFitsReversed(poly);

        if (poly->Degenerate) continue;

        RendererPolygon* rp = &PolygonList[npolys];
        const u32 first = c.NumVtx;
        u32 nout;
        // the textures were resolved in bank order when there is a bank
        const u32 w = PreBank ? (u32)(poly - PreBank) : si;
        const u8 shape = BuildPolygon(poly, rp, c, nout, PreTexID[w], PreTexLayer[w]);
        if (firsttrans < 0 && poly->Translucent)
            firsttrans = npolys;
        TallMark[npolys] = rp->Tall;
        BuildIndices(rp, shape, first, nout, poly->NumVertices, iidx, eidx);
        SetPolyBox(npolys, first, c.NumVtx - first);
        npolys++;
    }

    NumVertices = c.NumVtx;
    NumIndices = iidx;
    NumEdgeIndices = eidx - EdgeIndicesOffset;
    NumFinalPolys = npolys;
    NumOpaqueFinalPolys = firsttrans;
    return depthok;
}

// BuildPolygons() over the bank in submission order; false (nothing kept)
// for a frame with a line that outlines past its own vertices
// The walk over the first nsrc polygons of the bank: every polygon set up
// (BuiltPolys ...) and its vertices written to BankVertices, in bank order.
// Reads nothing of the latched scene (the bank may be the one a swap command
// just completed). false when *abort was set meanwhile
bool VKRenderer3D::BuildBank(Polygon* bank, u32 nsrc, const std::atomic<bool>* abort)
{
    // the vertices go to BankVertices in bank order first; the sorted walk
    // copies each polygon's run to its place in the Y-sorted order, so every
    // batch reads one contiguous range of the vertex buffer (the same buffer
    // the sorted build writes)
    BuildCursor c;
    c.Vtx = &BankVertices[0];
    SpareRoom(c, nsrc, [bank](u32 i) { return (const Polygon*)&bank[i]; });

    MarkGridPolygons(nsrc, [bank](u32 i) { return (const Polygon*)&bank[i]; });
    SeamAny = false;
    SeamRows = SeamJoinsOn();
    SeamVerts.clear();
    SeamPolys.clear();

    // the bank is read in sequence: a few polygons ahead, and the vertices
    // of the one after next
    constexpr u32 kBankAhead = 4, kBankVtxAhead = 2;
    bool depthok = true;
    for (u32 i = 0; i < nsrc; i++)
    {
        if (abort && (i & 127) == 127 && abort->load(std::memory_order_acquire))
        {
            SeamRows = false;
            return false;
        }
        if (i + kBankAhead < nsrc)
            PrefetchPolygon(&bank[i + kBankAhead]);
        if (i + kBankVtxAhead < nsrc)
        {
            const Polygon* ahead = &bank[i + kBankVtxAhead];
            for (u32 j = 0; j < ahead->NumVertices; j++)
                __builtin_prefetch(ahead->Vertices[j]);
        }
        Polygon* poly = &bank[i];

        if (depthok)
            depthok = DepthFitsReversed(poly);

        if (poly->Degenerate)
        {
            BuiltShape[i] = Shape_Skipped;
            continue;
        }

        BuiltFirst[i] = c.NumVtx;
        u32 nout;
        const u8 shape = BuildPolygon(poly, &BuiltPolys[i], c, nout, PreTexID[i], PreTexLayer[i]);
        BuiltShape[i] = shape;
        BuiltCount[i] = (u8)poly->NumVertices;
        BuiltOut[i] = (u8)nout;
    }
    BankDepthOK = depthok;
    BankNumVtx = c.NumVtx;
    if (SeamRows)
    {
        SeamRows = false;
        FindSeamJoins();
        BankSpareVtx = c.SpareVtx;
        BankSpareIdx = c.SpareIdx;
    }
    return true;
}

bool VKRenderer3D::BuildPolygonsInBank(Polygon* bank)
{
    const u32 nsrc = GPU3D.RenderNumPolygons;
    // (BankReady: BuildBank() ran for this scene already, see PrepareScene())
    if (!BankReady)
        BuildBank(bank, nsrc, nullptr);
    BankReady = false;
    const bool depthok = BankDepthOK;

    Polygon* const* src = GPU3D.RenderPolygonRAM.data();
    u32 iidx = 0;
    u32 eidx = EdgeIndicesOffset;
    int npolys = 0;
    int firsttrans = -1;
    // position of the next polygon's vertices in the sorted order, and how
    // many of the bank's vertices are there (the slivers' come on top)
    u32 sortedpos = 0, copied = 0;
    BuildCursor seamroom;
    seamroom.SpareVtx = BankSpareVtx;
    seamroom.SpareIdx = BankSpareIdx;
    // highest vertex a short line's outline reads, past its own vertices
    u32 outlineend = 0;
    constexpr u32 kListAhead = 8;
    for (u32 si = 0; si < nsrc; si++)
    {
        if (si + kListAhead < nsrc)
        {
            const char* p = (const char*)&BuiltPolys[src[si + kListAhead] - bank];
            __builtin_prefetch(p);
            __builtin_prefetch(p + sizeof(RendererPolygon) - 1);
        }
        const u32 i = (u32)(src[si] - bank);
        const u8 shape = BuiltShape[i];
        if (shape == Shape_Skipped) continue;

        RendererPolygon* rp = &PolygonList[npolys];
        *rp = BuiltPolys[i];
        TallMark[npolys] = rp->Tall;
        if (firsttrans < 0 && rp->Translucent)
            firsttrans = npolys;
        const u32 n = BuiltCount[i];
        const u32 count = (shape == Shape_Line || shape == Shape_Rings) ? BuiltOut[i] :
                          (shape == Shape_CentreFan) ? n + 1 : n;
        memcpy(&VertexBuffer[sortedpos * 7], &BankVertices[BuiltFirst[i] * 7], count * 7 * 4);
        // (with the vertices of its slivers, which follow its own)
        u32 total = count;
        if (SeamAny && shape != Shape_Line && SeamCount[(u32)(rp->PolyData - GPU3D.PolygonRAM)])
        {
            u32* base = &VertexBuffer[sortedpos * 7];
            BuildSeamJoins(rp, n, shape, base, base + count * 7, seamroom);
            total += SeamVtx[(u32)(rp->PolyData - GPU3D.PolygonRAM)];
        }
        copied += count;
        if (shape != Shape_Line)
        {
            BuildIndices(rp, shape, sortedpos, shape == Shape_Rings ? count : n, n, iidx, eidx);
        }
        else
        {
            // a line written with fewer vertices than it has outlines reads
            // the vertices that follow it in the sorted order, as in the
            // sorted build
            BuildIndices(rp, shape, sortedpos, count, n, iidx, eidx);
            if (count < n)
                outlineend = std::max(outlineend, sortedpos + n);
        }
        SetPolyBox(npolys, sortedpos, total);
        sortedpos += total;
        npolys++;
    }

    // an outline past the last vertex reads what the vertex buffer held
    // before: only the sorted build gets that right
    if (outlineend > sortedpos || copied != BankNumVtx)
        return false;

    NumVertices = sortedpos;
    NumIndices = iidx;
    NumEdgeIndices = eidx - EdgeIndicesOffset;
    NumFinalPolys = npolys;
    NumOpaqueFinalPolys = firsttrans;
    BuiltDepthOK = depthok;
    return true;
}

// MELONDS_VK_BUILDCHECK=1: builds the frame again in the sorted order and
// aborts unless every draw and outline reads the same vertices with the
// same polygon setup as the bank build left; the bank build is kept
void VKRenderer3D::CheckBankBuild()
{
    const u32 nv = NumVertices, ni = NumIndices, ne = NumEdgeIndices;
    const int np = NumFinalPolys, nop = NumOpaqueFinalPolys;
    const bool dok = BuiltDepthOK;
    std::vector<u32> vtx(VertexBuffer, VertexBuffer + nv * 7);
    std::vector<u16> idx(IndexBuffer, IndexBuffer + sizeof(IndexBuffer) / sizeof(u16));
    std::vector<RendererPolygon> list(PolygonList, PolygonList + np);

    SortedBuild = true;
    const bool sdok = BuildPolygons();
    SortedBuild = false;

    bool ok = nv == NumVertices && ni == NumIndices && ne == NumEdgeIndices &&
              np == NumFinalPolys && nop == NumOpaqueFinalPolys && dok == sdok;
    // the bank build lays the vertices out as the sorted build does
    ok = ok && memcmp(vtx.data(), VertexBuffer, nv * 7 * 4) == 0 &&
         memcmp(idx.data(), IndexBuffer, ni * sizeof(u16)) == 0 &&
         memcmp(&idx[EdgeIndicesOffset], &IndexBuffer[EdgeIndicesOffset], ne * sizeof(u16)) == 0;
    auto same = [&](u32 slot)
    {
        const u32 a = idx[slot], b = IndexBuffer[slot];
        if (a >= nv || b >= nv) return a == b;
        return memcmp(&vtx[a * 7], &VertexBuffer[b * 7], 7 * 4) == 0;
    };
    for (u32 k = 0; ok && k < ni; k++)
        ok = same(k);
    for (u32 k = 0; ok && k < ne; k++)
        ok = same(EdgeIndicesOffset + k);
    for (int k = 0; ok && k < np; k++)
    {
        const RendererPolygon& a = list[k];
        const RendererPolygon& b = PolygonList[k];
        ok = a.PolyData == b.PolyData && a.NumIndices == b.NumIndices &&
             a.IndicesOffset == b.IndicesOffset && a.PrimType == b.PrimType &&
             a.NumEdgeIndices == b.NumEdgeIndices && a.EdgeIndicesOffset == b.EdgeIndicesOffset &&
             a.RenderKey == b.RenderKey && a.TexID == b.TexID && a.TexRepeat == b.TexRepeat &&
             a.Attr == b.Attr && a.Translucent == b.Translucent && a.IsShadow == b.IsShadow &&
             a.IsShadowMask == b.IsShadowMask && a.BlendMode == b.BlendMode &&
             a.NoAlphaTest == b.NoAlphaTest && a.NoTranslucentPixels == b.NoTranslucentPixels &&
             a.NoOpaquePixels == b.NoOpaquePixels;
    }
    if (!ok)
    {
        Log(LogLevel::Error, "VKRenderer3D: bank build mismatch (%u/%u vertices, %d polygons)\n", nv, NumVertices, np);
        abort();
    }
    BuildChecked++;
    if ((BuildChecked % 500) == 1)
        Log(LogLevel::Info, "VKRenderer3D: bank build checked, %u frames\n", BuildChecked);

    // keep the bank build
    memcpy(VertexBuffer, vtx.data(), nv * 7 * 4);
    memcpy(IndexBuffer, idx.data(), idx.size() * sizeof(u16));
    std::copy(list.begin(), list.end(), PolygonList);
}

void VKRenderer3D::SetupPolygonTexture(const RendererPolygon* poly)
{
    bool iscap = (poly->TexID == (u32)-1 || poly->TexID == (u32)-2);

    // the texture unit the wrap modes go to
    int unit;
    if (iscap)
    {
        if (poly->TexID == (u32)-1)
            unit = 1;
        else
            unit = 2;
    }
    else
    {
        unit = 0;
        CurTexID = poly->TexID;
    }

    TexWrapS[unit] = WrapMode(poly->TexRepeat & (1<<0), poly->TexRepeat & (1<<2));
    TexWrapT[unit] = WrapMode(poly->TexRepeat & (1<<1), poly->TexRepeat & (1<<3));
}

bool VKRenderer3D::PlainClearValues(u32 r, u32 g, u32 b, u32 a, u32 fog, u32 polyid, u32 z, VkClearValue* cv)
{
    if (NoOpClear || WAttr)
        return false;
    // the bytes the clear draw's outputs become: 3DClearFS writes c / 31
    // (colour) and ID / 63 (attribute), converted to 8 bit by rounding to
    // the nearest; neither ever lies halfway between two bytes
    auto unorm = [](u32 v, u32 max) -> float { return (float)(((v * 255 * 2) + max) / (2 * max)) / 255.0f; };
    cv[0].color.float32[0] = unorm(r, 31);
    cv[0].color.float32[1] = unorm(g, 31);
    cv[0].color.float32[2] = unorm(b, 31);
    cv[0].color.float32[3] = unorm(a, 31);
    if (PackedAttr)
        cv[1].color.float32[0] = (float)polyid / 255.0f;
    else
    {
        cv[1].color.float32[0] = unorm(polyid, 63);
        cv[1].color.float32[2] = (float)fog;
    }
    // the depth the clear draw stores, from a float depth buffer (a D24 one
    // would need the driver to convert the clear value as the rasterizer
    // converts depth); stencil ALWAYS/REPLACE with 0xFF
    const VkFormat df = DepthRev ? WDepthFormat : DepthFormat;
    if (df != VK_FORMAT_D32_SFLOAT_S8_UINT && df != VK_FORMAT_D32_SFLOAT)
        return false;
    auto it = ClearDepths.find(z | (DepthRev ? (1u << 31) : 0u));
    if (it == ClearDepths.end())
    {
        // drawn this time, from the GPU's value once it is back
        ProbeClearDepth(z, DepthRev);
        return false;
    }
    cv[2].depthStencil.depth = it->second;
    cv[2].depthStencil.stencil = 0xFF;
    return true;
}

bool VKRenderer3D::EnsureClearProbe()
{
    Scheduler& sched = Parent.Sched;
    if (!ClearProbeColor)
    {
        ImageDesc desc;
        desc.Width = 1;
        desc.Height = 1;
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (!sched.CreateImage(ClearProbeColor, desc))
            return false;
    }
    for (int rev = 0; rev < 2; rev++)
    {
        const VkFormat f = rev ? WDepthFormat : DepthFormat;
        if (ClearProbeDepth[rev] || f == VK_FORMAT_UNDEFINED)
            continue;
        ImageDesc desc;
        desc.Width = 1;
        desc.Height = 1;
        desc.Format = f;
        desc.Usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if (!sched.CreateImage(ClearProbeDepth[rev], desc))
            return false;
    }
    // a slot of 4 bytes per depth buffer kind
    if (!ClearProbeReadback.Buf && !sched.CreateBuffer(ClearProbeReadback, 64, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true))
        return false;
    return true;
}

void VKRenderer3D::ProbeClearDepth(u32 z, bool rev)
{
    const int kind = rev ? 1 : 0;
    if (ClearProbePending[kind] || !EnsureClearProbe() || !ClearProbeDepth[kind])
        return;
    Scheduler& sched = Parent.Sched;
    Image& depth = ClearProbeDepth[kind];

    // the clear draw of the main pass without the attribute buffer, on one
    // pixel, with the clear draw's depth/stencil state (depth always passes
    // and is written, stencil ALWAYS/REPLACE 0xFF)
    PassDesc pass;
    pass.Name = "3d-clearprobe";
    pass.Color[0] = &ClearProbeColor;
    pass.NumColor = 1;
    pass.Depth = &depth;
    pass.Area = {{0, 0}, {1, 1}};
    pass.LoadDiscard = true;
    sched.BeginPass(pass);
    Recorder& cmd = sched.Rec();
    VkViewport vp {0.f, 0.f, 1.f, 1.f, 0.f, 1.f};
    cmd.SetViewport(0, 1, &vp);
    VkRect2D sc {{0, 0}, {1, 1}};
    cmd.SetScissor(0, 1, &sc);
    VkPipeline pipe = rev ? ClearPlainPipelineWR[1] : ClearPlainPipeline[1];
    cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe, true);
    ClearPlainPC pc {};
    pc.uDepth = z;
    cmd.PushConstants(ClearPlainLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    cmd.SetDepthCompareOp(VK_COMPARE_OP_ALWAYS);
    cmd.SetDepthWriteEnable(VK_TRUE);
    cmd.SetStencilCompareMask(VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    cmd.SetStencilWriteMask(VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    cmd.SetStencilReference(VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    cmd.SetStencilOp(VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE,
                     VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_ALWAYS);
    BindClearVertices(cmd);
    cmd.Draw(2*3, 1, 0, 0);
    sched.EndPass();
    BoundPipeline = VK_NULL_HANDLE;

    sched.UseTransferSrc(depth);
    sched.FlushBarriers();
    VkBufferImageCopy region {};
    region.bufferOffset = (VkDeviceSize)kind * 4;
    region.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    region.imageExtent = {1, 1, 1};
    sched.Rec().CopyImageToBuffer(depth.Img, depth.Layout, ClearProbeReadback.Buf, 1, &region);
    sched.UseHostReadBuffer(ClearProbeReadback.Buf);

    ClearProbePending[kind] = true;
    const u32 key = z | (rev ? (1u << 31) : 0u);
    sched.Defer([this, key, kind]()
    {
        if (!ClearProbeReadback.Coherent)
        {
            VkMappedMemoryRange range {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
            range.memory = ClearProbeReadback.Mem;
            range.offset = 0;
            range.size = VK_WHOLE_SIZE;
            vkInvalidateMappedMemoryRanges(Parent.Ctx.Device, 1, &range);
        }
        float d;
        memcpy(&d, ClearProbeReadback.Map + kind * 4, sizeof(d));
        ClearDepths[key] = d;
        ClearProbePending[kind] = false;
    });
}

void VKRenderer3D::BeginMainPass(bool clear, const VkClearValue* values)
{
    PassDesc pass;
    pass.Name = "3d";
    pass.LoadDiscard = clear;
    if (values)
    {
        pass.Clear = true;
        for (int i = 0; i < 3; i++) pass.ClearValue[i] = values[i];
    }
    pass.Color[0] = &ColorBufferTex;
    pass.Color[1] = ColorOnly ? nullptr : PackedAttr ? &AttrIDTex : &AttrBufferTex;
    pass.NumColor = ColorOnly ? 1 : 2;
    pass.Depth = DepthRev ? &DepthBufferWTex : &DepthBufferTex;
    pass.Area = PassArea;
    Parent.Sched.BeginPass(pass);
}

// The fog pass only changes pixels whose attribute carries the fog flag: the
// others get density 0, which its blend turns into the destination itself.
// The flag comes from the clear plane (clear attribute bit 15 or the clear
// bitmap) and from the opaque pixels of polygons with the fog bit (attribute
// bit 15); translucent pixels can only clear it, shadow masks write no
// attribute. Unless the clear can set it, every fogged pixel lies inside the
// bounding box of such a polygon's vertices: the tiles of 4x4 DS pixels those
// boxes touch, one DS pixel more around them for the rasterisation (lines
// included), go to uFogTiles and the pass runs on those tiles only
// (3DFogTileVS). MELONDS_VK_FOGMASK=0 draws the whole screen as before.
void VKRenderer3D::SetFogTiles()
{
    memset(ShaderConfig.uFogTiles, 0, sizeof(ShaderConfig.uFogTiles));
    FogTiles = FogDraw && !(GPU3D.RenderDispCnt & (1<<14)) &&
               !(GPU3D.RenderClearAttr1 & (1<<15)) && !NoFogMask;
    if (!FogTiles)
        return;

    u64 rows[48] = {};
    const int npolys = GPU3D.RenderNumPolygons ? NumFinalPolys : 0;
    const int scale = ScaleFactor > 1 ? ScaleFactor : 1;
    for (int k = 0; k < npolys; k++)
    {
        const RendererPolygon* rp = &PolygonList[k];
        const u32 alpha = (rp->Attr >> 16) & 0x1F;
        // only opaque pixels set the flag: polygon alpha 31, or 0 (wireframe)
        if (!(rp->Attr & (1<<15)) || rp->IsShadowMask || rp->NoOpaquePixels ||
            (alpha != 0 && alpha != 31))
            continue;

        const u32 x0 = PolyBox[k].X0, y0 = PolyBox[k].Y0, x1 = PolyBox[k].X1, y1 = PolyBox[k].Y1;
        if (x0 > x1) continue;

        // DS pixels, one more on each side
        const int dx0 = (int)(x0 / scale) - 1, dx1 = (int)((x1 + scale - 1) / scale) + 1;
        const int dy0 = (int)(y0 / scale) - 1, dy1 = (int)((y1 + scale - 1) / scale) + 1;
        const int tx0 = std::clamp(dx0 >> 2, 0, 63), tx1 = std::clamp(dx1 >> 2, 0, 63);
        const int ty0 = std::clamp(dy0 >> 2, 0, 47), ty1 = std::clamp(dy1 >> 2, 0, 47);
        const u64 bits = ((tx1 == 63) ? ~(u64)0 : (((u64)1 << (tx1 + 1)) - 1)) & ~(((u64)1 << tx0) - 1);
        for (int ty = ty0; ty <= ty1; ty++)
            rows[ty] |= bits;
    }

    for (int ty = 0; ty < 48; ty++)
    {
        ShaderConfig.uFogTiles[ty >> 1][(ty & 1) * 2 + 0] = (u32)rows[ty];
        ShaderConfig.uFogTiles[ty >> 1][(ty & 1) * 2 + 1] = (u32)(rows[ty] >> 32);
    }
}

void VKRenderer3D::SetViewportScissor()
{
    Recorder& cmd = Parent.Sched.Rec();

    VkViewport vp {};
    vp.x = 0;
    vp.y = 0;
    vp.width = (float)ScreenW;
    vp.height = (float)ScreenH;
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    cmd.SetViewport(0, 1, &vp);

    // the area the current pass draws (the whole screen but when parts of a
    // kept frame are drawn again)
    cmd.SetScissor(0, 1, &CurArea);
}

void VKRenderer3D::ApplyDynamicState(Vulkan::Recorder& cmd)
{
    VkCompareOp func = State.DepthFunc;
    if (DepthRev)
    {
        // 1 / z: nearer is larger
        if (func == VK_COMPARE_OP_LESS) func = VK_COMPARE_OP_GREATER;
        else if (func == VK_COMPARE_OP_LESS_OR_EQUAL) func = VK_COMPARE_OP_GREATER_OR_EQUAL;
    }
    cmd.SetDepthCompareOp(func);
    cmd.SetDepthWriteEnable(State.DepthWrite ? VK_TRUE : VK_FALSE);
    cmd.SetStencilCompareMask(VK_STENCIL_FACE_FRONT_AND_BACK, State.StencilCompareMask);
    cmd.SetStencilWriteMask(VK_STENCIL_FACE_FRONT_AND_BACK, State.StencilWriteMask);
    cmd.SetStencilReference(VK_STENCIL_FACE_FRONT_AND_BACK, State.StencilRef);
    // (face, fail, pass, depth fail, compare) vs glStencilOp(sfail, dpfail, dppass)
    cmd.SetStencilOp(VK_STENCIL_FACE_FRONT_AND_BACK,
                      State.StencilFail, State.StencilPass, State.StencilDepthFail, State.StencilFunc);
}

void VKRenderer3D::BindPolygonBuffers(Vulkan::Recorder& cmd)
{
    VkBuffer buf = Parent.Sched.StreamBuffer();
    cmd.BindVertexBuffers(0, 1, &buf, &VertexOffset);
    cmd.BindIndexBuffer(buf, IndexOffset, VK_INDEX_TYPE_UINT16);
}

void VKRenderer3D::BindClearVertices(Vulkan::Recorder& cmd)
{
    // static buffer: no ring allocation (and so no possible submit) between
    // the state binds and the draw
    VkDeviceSize off = 0;
    cmd.BindVertexBuffers(0, 1, &ClearVtxBuf.Buf, &off);
}

void VKRenderer3D::DrawPolygons(const RendererPolygon* rp, u32 numindices, bool alphatest)
{
    const u32 primtype = rp->PrimType;
    const u32 firstindex = rp->IndicesOffset;
    Scheduler& sched = Parent.Sched;

    Image* tex0 = TexLoader.GetImage(CurTexID);
    if (!tex0 || !*tex0) tex0 = &DummyTex;
    Image* cap128 = &Parent.CaptureOutput128Tex;
    Image* cap256 = &Parent.CaptureOutput256Tex;

    sched.UseSampled(*tex0);
    if (*cap128) sched.UseSampled(*cap128);
    if (*cap256) sched.UseSampled(*cap256);

    bool reopen = !sched.InPass();
    BeginMainPass();
    Recorder& cmd = sched.Rec();
    if (reopen) SetViewportScissor();

    u32 key = RenderPipelineKey(CurShaderID, primtype == Prim_Lines, State.BlendEnable, State.BlendFunc,
                                State.ColorMask0, AttrWritten ? State.ColorMask1 : 0, ColorOnly, WAttr, PackedAttr) |
              ShaderVariant(rp, State.RenderMode, alphatest);
    // Opaque pixels of a frame with edge marking: the opaque draw of a
    // polygon that leaves pixels out to its translucent draw (kOutlinePoly
    // in its render key, see BuildPolygon()) works the edge flag out per
    // pixel (key bit 21, the Outline build of 3DRenderVS/FS); every other
    // draw has the key, the pipeline and the shaders it had.
    // (OutlineKey: bit 21 in a frame with edge marking, see PrepareScene().
    // From a table by the render mode: the draw path keeps its shape)
    static const u32 kOutlineMode[3] = {~0u, 0, 0};
    key |= OutlineKey & (rp->RenderKey << (21 - kOutlinePolyBit)) & kOutlineMode[State.RenderMode];
    // polygons with the "equal" depth test (one depth test per batch: bit 14
    // is in the render key): a draw without depth write takes the test's
    // margin (the 3DRenderVS DepthMargin build), a draw with it is followed
    // by one that does, below
    const bool equaltest = rp->Attr & (1<<14);
    if (equaltest && !State.DepthWrite)
        key |= kDepthMarginKey;
    // consecutive draws mostly use the pipeline of the one before
    VkPipeline pipe;
    if (LastPipe.Pipe && LastPipe.Key == key)
    {
        pipe = LastPipe.Pipe;
    }
    else
    {
        pipe = GetRenderPipeline(key);
        if (!pipe) return;
        LastPipe = {key, pipe};
    }
    if (pipe != BoundPipeline)
    {
        cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe, true);
        BoundPipeline = pipe;
    }

    // the sets follow from the stream buffer, the views and the wrap modes
    // (the samplers): a set made for the same inputs since the descriptor
    // cache last dropped sets is that set, found in a small table without
    // hashing the whole key. Consecutive draws differ mostly in the texture.
    const u64 gen = Parent.Desc.GetGeneration();
    const VkBuffer ubobuf = sched.StreamBuffer();
    if (UBOSetGen != gen || UBOSetBuf != ubobuf)
    {
        DescriptorCache::Binding ubo = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_NULL_HANDLE, VK_NULL_HANDLE,
                                        ubobuf, sizeof(ShaderConfig)};
        UBOSet = Parent.Desc.Get(UBOSetLayout, &ubo, 1);
        UBOSetGen = Parent.Desc.GetGeneration();
        UBOSetBuf = ubobuf;
    }
    TexSetInputs in {};
    in.Views[0] = tex0->View;
    in.Views[1] = (*cap128 ? cap128 : &DummyFloatTex)->View;
    in.Views[2] = (*cap256 ? cap256 : &DummyFloatTex)->View;
    for (int u = 0; u < 3; u++)
    {
        in.Wrap[u*2] = TexWrapS[u];
        in.Wrap[u*2+1] = TexWrapT[u];
    }
    u64 h = (u64)(uintptr_t)in.Views[0] * 0x9E3779B97F4A7C15ull;
    h ^= ((u64)in.Wrap[0] | ((u64)in.Wrap[1] << 3) | ((u64)in.Wrap[2] << 6) |
          ((u64)in.Wrap[3] << 9) | ((u64)in.Wrap[4] << 12) | ((u64)in.Wrap[5] << 15)) * 0xBF58476D1CE4E5B9ull;
    TexSetSlot& slot = TexSetTable[(h >> 40) % kTexSetSlots];
    if (slot.Generation != gen || memcmp(&slot.In, &in, sizeof(in)) != 0)
    {
        DescriptorCache::Binding texb[3] =
        {
            ImageBinding(in.Views[0], Parent.GetSampler(TexWrapS[0], TexWrapT[0])),
            ImageBinding(in.Views[1], Parent.GetSampler(TexWrapS[1], TexWrapT[1])),
            ImageBinding(in.Views[2], Parent.GetSampler(TexWrapS[2], TexWrapT[2])),
        };
        slot.Set = Parent.Desc.Get(RenderTexSetLayout, texb, 3);
        slot.In = in;
        // Get() may drop sets on the way (a new pool): the generation after
        slot.Generation = Parent.Desc.GetGeneration();
    }
    if (UBOSetGen != Parent.Desc.GetGeneration())
    {
        // the texture set's Get() dropped sets: the UBO set again
        DescriptorCache::Binding ubo = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_NULL_HANDLE, VK_NULL_HANDLE,
                                        ubobuf, sizeof(ShaderConfig)};
        UBOSet = Parent.Desc.Get(UBOSetLayout, &ubo, 1);
        UBOSetGen = Parent.Desc.GetGeneration();
    }
    VkDescriptorSet sets[2] = {UBOSet, slot.Set};
    u32 dynoffset = (u32)ShaderConfigOffset;
    cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, RenderLayout, 0, 2, sets, 1, &dynoffset);

    RenderPC pc {};
    pc.uRenderMode = State.RenderMode;
    cmd.PushConstants(RenderLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(pc), &pc);

    ApplyDynamicState(cmd);
    BindPolygonBuffers(cmd);

    // the draw: trimmed to the texture's covered tiles, in the covering
    // polygon's rectangle, or whole
    auto draw = [&](u32 k, VkPipeline p)
    {
        if (TrimAny && TrimMark[rp - PolygonList] && TrimDraw(rp, numindices, alphatest, k, p))
            return;

        Recorder& rc = sched.Rec();
        if (UseDrawScissor)
        {
            // inside the pass area
            const int x0 = std::max(DrawScissor.offset.x, CurArea.offset.x);
            const int y0 = std::max(DrawScissor.offset.y, CurArea.offset.y);
            const int x1 = std::min(DrawScissor.offset.x + (int)DrawScissor.extent.width, CurArea.offset.x + (int)CurArea.extent.width);
            const int y1 = std::min(DrawScissor.offset.y + (int)DrawScissor.extent.height, CurArea.offset.y + (int)CurArea.extent.height);
            if (x0 >= x1 || y0 >= y1) return;
            VkRect2D sc = {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}};
            rc.SetScissor(0, 1, &sc);
            rc.DrawIndexed(numindices, 1, firstindex, 0, 0);
            rc.SetScissor(0, 1, &CurArea);
            return;
        }
        rc.DrawIndexed(numindices, 1, firstindex, 0, 0);
    };
    draw(key, pipe);

    // A draw of "equal" depth test polygons that writes depth tests without
    // the margin, so the depth it leaves is the polygon's own. The pixels up
    // to the margin behind the stored depth are drawn by a second draw, with
    // the margin and without the depth write (they keep the stored depth, at
    // most the margin off the polygon's). Where the first draw passed, the
    // second one draws the same opaque pixel again (no blending), or the one
    // of a later polygon of the batch that lies up to the margin behind it,
    // which the DS draws there too; a translucent pixel is not drawn again by
    // a polygon of the same ID (the stencil). Not for shadow polygons: their
    // draw leaves the shadow mask bit set, the second one would blend again
    if (equaltest && State.DepthWrite && !rp->IsShadow && State.RenderMode != RenderMode_ShadowMask)
    {
        const u32 mkey = key | kDepthMarginKey;
        VkPipeline mpipe = GetRenderPipeline(mkey);
        if (!mpipe) return;
        Recorder& rc = sched.Rec();
        rc.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, mpipe, true);
        BoundPipeline = mpipe;
        rc.SetDepthWriteEnable(VK_FALSE);
        draw(mkey, mpipe);
        sched.Rec().SetDepthWriteEnable(VK_TRUE);
    }
}

void VKRenderer3D::ClearStencilBit7()
{
    // glClear(GL_STENCIL_BUFFER_BIT) with glStencilMask(0x80) and the
    // default clear value 0: vkCmdClearAttachments cannot mask, so draw
    Scheduler& sched = Parent.Sched;

    bool reopen = !sched.InPass();
    BeginMainPass();
    Recorder& cmd = sched.Rec();
    if (reopen) SetViewportScissor();

    VkPipeline scpipe = DepthRev ? StencilClearPipelineWR[AttachKind()] : StencilClearPipeline[AttachKind()];
    cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, scpipe, true);
    BoundPipeline = scpipe;

    ClearPlainPC pc {};
    cmd.PushConstants(ClearPlainLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(pc), &pc);

    cmd.SetDepthCompareOp(VK_COMPARE_OP_ALWAYS);
    cmd.SetDepthWriteEnable(VK_FALSE);
    cmd.SetStencilCompareMask(VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    cmd.SetStencilWriteMask(VK_STENCIL_FACE_FRONT_AND_BACK, State.StencilWriteMask);
    cmd.SetStencilReference(VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    cmd.SetStencilOp(VK_STENCIL_FACE_FRONT_AND_BACK,
                      VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_ALWAYS);

    BindClearVertices(cmd);
    cmd.Draw(2*3, 1, 0, 0);
}

bool VKRenderer3D::DrawsNothing(const RendererPolygon* rp) const
{
    // a draw whose fragment shader discards every fragment changes nothing
    if (NoEmptySkip) return false;
    if (State.RenderMode == RenderMode_Opaque) return rp->NoOpaquePixels;
    if (State.RenderMode == RenderMode_Translucent) return rp->NoTranslucentPixels;
    return false;
}

int VKRenderer3D::RenderSinglePolygon(int i)
{
    const RendererPolygon* rp = &PolygonList[i];
    if (CullMark[i] || DrawsNothing(rp)) return 1;

    SetupPolygonTexture(rp);
    DrawPolygons(rp, rp->NumIndices, !rp->NoAlphaTest);

    return 1;
}

int VKRenderer3D::RenderPolygonBatch(int i)
{
    const RendererPolygon* rp = &PolygonList[i];
    u32 primtype = rp->PrimType;
    u32 renderkey = rp->RenderKey;
    u32 texid = rp->TexID;
    u32 texrepeat = rp->TexRepeat;
    int numpolys = 0;
    u32 numindices = 0;
    // the alpha test discards nothing on a polygon that needs none, so a
    // batch runs it when any of its polygons needs it
    bool alphatest = false;
    BatchCullSplit = false;

    for (int iend = i; iend < NumFinalPolys; iend++)
    {
        if (iend == BatchStop && iend != i) break;
        if (DeferMark[iend] != DeferMark[i]) break;
        // (an area's culling is the one reason to stop that a frame drawn
        // whole does not have: told apart for the shadow masks, see
        // BatchCullSplit)
        const bool cullstop = CullMark[iend] != CullMark[i];
        // a polygon with trimmed draws is drawn on its own
        if (TrimAny && iend != i && (TrimMark[iend] || TrimMark[i])) break;
        const RendererPolygon* cur_rp = &PolygonList[iend];
        if (cur_rp->PrimType != primtype) break;
        if (cur_rp->RenderKey != renderkey) break;
        if (cur_rp->TexID != texid) break;
        if (cur_rp->TexRepeat != texrepeat) break;
        // one fragment variant per draw
        if (cur_rp->BlendMode != rp->BlendMode) break;
        // opaque draws: polygons that need no alpha test stay out of a
        // batch that tests alpha (a shader that can discard gets no early
        // depth test), tall polygons at least (the others cover little)
        if (AtestSplit && State.RenderMode == RenderMode_Opaque && cur_rp->NoAlphaTest != rp->NoAlphaTest &&
            (AtestSplit == 2 || cur_rp->Tall || rp->Tall)) break;
        if (DrawsNothing(cur_rp) != DrawsNothing(rp)) break;
        if (cullstop)
        {
            BatchCullSplit = true;
            break;
        }

        alphatest = alphatest || !cur_rp->NoAlphaTest;
        numpolys++;
        numindices += cur_rp->NumIndices;
    }

    if (CullMark[i] || DrawsNothing(rp)) return numpolys;

    SetupPolygonTexture(rp);
    DrawPolygons(rp, numindices, alphatest);
    return numpolys;
}

bool VKRenderer3D::CoverShape(const RendererPolygon* rp, CoverRing& r) const
{
    // the clear bitmap gives every pixel a depth of its own
    if (GPU3D.RenderDispCnt & (1<<14)) return false;
    if (rp->PrimType != Prim_Triangles) return false;
    // (without its slivers, BuildSeamJoins(): they only add to what the
    // polygon's own triangles cover, and lie on its plane)
    if (rp->NumIndices % 3 || rp->NumIndices < 3 * (u32)rp->SeamTris) return false;
    const u32 n = rp->NumIndices - 3 * (u32)rp->SeamTris;
    const u32 nt = n / 3;
    const u16* idx = &IndexBuffer[rp->IndicesOffset];
    // (a polygon built as rings covers what its own vertices outline, the
    // first RingSides of its vertices in order; its triangles are no fan)
    const bool rings = rp->RingSides >= 3;
    if (nt == 0 || (nt > 28 && !rings)) return false;

    // every vertex: W above 0 (else nothing is drawn) and the depth the
    // shaders compute from z << zshift (window depth z / 2^24, reversed
    // 1 / z, or the fragment depth interpolated from it). Each fragment
    // depth lies between the vertex depths, so a largest z clearly below the
    // clear plane's passes the LESS and LEQUAL tests against it everywhere
    // (the margin covers the float rounding of the interpolation)
    u64 maxz = 0;
    for (u32 k = 0; k < n; k++)
    {
        const u32* v = &VertexBuffer[idx[k] * 7];
        if ((v[1] >> 16) == 0) return false;
        maxz = std::max(maxz, (u64)(v[1] & 0xFFFF) << ((v[4] >> 16) & 0x1F));
    }
    const u64 clearz = ((GPU3D.RenderClearAttr2 & 0x7FFF) * 0x200) + 0x1FF;
    if (maxz + (maxz >> 12) + 64 >= clearz) return false;

    // the triangles are a fan (BuildIndices): around a vertex of the
    // polygon, or around a centre vertex when the last triangle closes it.
    // Their union is the polygon of the outer vertices if that one is
    // convex and the centre lies inside; the rasterizer then reaches every
    // pixel whose centre is inside it (each one goes to one triangle)
    const u32 apex = idx[0];
    for (u32 t = 0; t < nt && !rings; t++)
    {
        if (idx[t*3] != apex) return false;
        if (t > 0 && idx[t*3+1] != idx[t*3-1]) return false;
    }
    const bool closed = !rings && nt >= 3 && idx[n-1] == idx[1];
    u32 ring[32];
    u32 m = 0;
    if (rings)
    {
        for (u32 j = 0; j < rp->RingSides; j++) ring[m++] = apex + j;
    }
    else if (closed)
    {
        ring[m++] = idx[1];
        for (u32 t = 0; t + 1 < nt; t++) ring[m++] = idx[t*3+2];
    }
    else
    {
        ring[m++] = apex;
        ring[m++] = idx[1];
        for (u32 t = 0; t < nt; t++) ring[m++] = idx[t*3+2];
    }
    auto px = [&](u32 vi) { return (s64)(VertexBuffer[vi * 7] & 0xFFFF); };
    auto py = [&](u32 vi) { return (s64)(VertexBuffer[vi * 7] >> 16); };

    // convex: every turn the same way (straight runs allowed, reversals
    // not) and one full turn in total (no star shapes)
    int dir = 0;
    double turn = 0.0;
    for (u32 i = 0; i < m; i++)
    {
        const u32 a = ring[i], b = ring[(i + 1) % m], c = ring[(i + 2) % m];
        const s64 e1x = px(b) - px(a), e1y = py(b) - py(a);
        const s64 e2x = px(c) - px(b), e2y = py(c) - py(b);
        if ((e1x == 0 && e1y == 0) || (e2x == 0 && e2y == 0)) return false;
        const s64 cr = e1x * e2y - e1y * e2x;
        const s64 dt = e1x * e2x + e1y * e2y;
        if (cr != 0)
        {
            const int d = cr > 0 ? 1 : -1;
            if (dir == 0) dir = d;
            else if (d != dir) return false;
        }
        else if (dt <= 0)
            return false;
        turn += atan2((double)cr, (double)dt);
    }
    if (dir == 0 || fabs(turn - dir * 2.0 * M_PI) > 0.5) return false;

    // the centre of a closed fan inside: all its triangles turn the same way
    if (closed)
    {
        for (u32 t = 0; t < nt; t++)
        {
            const u32 a = idx[t*3], b = idx[t*3+1], c = idx[t*3+2];
            const s64 cr = (px(b) - px(a)) * (py(c) - py(a)) - (py(b) - py(a)) * (px(c) - px(a));
            if (cr * dir < 0) return false;
        }
    }

    // inside the screen (the geometry engine clipped it), so the
    // rasterizer gets the vertices as they are
    for (u32 i = 0; i < m; i++)
        if (px(ring[i]) > ScreenW || py(ring[i]) > ScreenH) return false;

    r.M = m;
    r.Dir = dir;
    for (u32 i = 0; i < m; i++)
    {
        r.X[i] = px(ring[i]);
        r.Y[i] = py(ring[i]);
    }
    return true;
}

bool VKRenderer3D::CoverBig(const RendererPolygon* rp) const
{
    // vertex bounds of at least a sixteenth of the screen
    if (rp->PrimType != Prim_Triangles || rp->NumIndices < 3) return false;
    const u16* idx = &IndexBuffer[rp->IndicesOffset];
    int minx = 0x7FFFFFFF, miny = 0x7FFFFFFF, maxx = -1, maxy = -1;
    for (u32 k = 0; k < rp->NumIndices; k++)
    {
        const u32 v = VertexBuffer[idx[k] * 7];
        const int x = v & 0xFFFF, y = v >> 16;
        minx = std::min(minx, x); maxx = std::max(maxx, x);
        miny = std::min(miny, y); maxy = std::max(maxy, y);
    }
    return (s64)(maxx - minx) * (maxy - miny) * 16 >= (s64)ScreenW * ScreenH;
}

int VKRenderer3D::DeferBackground()
{
    // The opaque cover polygons (CoverIdx) may be drawn after the other
    // opaque polygons and the opaque parts of pass 2 when every fragment of
    // theirs lies behind every fragment of those (largest z of the others,
    // with the interpolation margin, below their smallest z): each pixel
    // then ends with the same nearest fragment (no depth ties between the
    // two groups, the order inside each kept), and pass 2 itself only has
    // opaque parts left once they cover the background
    auto zrange = [&](const RendererPolygon* rp, u64& lo, u64& hi)
    {
        const u16* idx = &IndexBuffer[rp->IndicesOffset];
        for (u32 k = 0; k < rp->NumIndices; k++)
        {
            const u32* v = &VertexBuffer[idx[k] * 7];
            const u64 z = (u64)(v[1] & 0xFFFF) << ((v[4] >> 16) & 0x1F);
            lo = std::min(lo, z);
            hi = std::max(hi, z);
        }
    };
    for (int i : CoverIdx) DeferMark[i] = 1;
    u64 backlo = ~0ull, backhi = 0;
    for (int i : CoverIdx) zrange(&PolygonList[i], backlo, backhi);
    u64 frontlo = ~0ull, fronthi = 0;
    for (int i = 0; i < NumFinalPolys; i++)
    {
        const RendererPolygon* rp = &PolygonList[i];
        if (DeferMark[i] || rp->IsShadowMask) continue;
        // translucent ones only with their opaque part
        if (rp->Translucent && (rp->Attr & 0x001F0000) != 0x001F0000) continue;
        zrange(rp, frontlo, fronthi);
    }
    if (fronthi + (fronthi >> 12) + 64 >= backlo)
    {
        memset(DeferMark, 0, sizeof(DeferMark));
        return 0;
    }
    return (int)CoverIdx.size();
}

// floor(a / b) for b > 0
static inline s64 FloorDiv(s64 a, s64 b)
{
    s64 q = a / b;
    if ((a % b) != 0 && a < 0) q--;
    return q;
}

void VKRenderer3D::CoverReset()
{
    CoverWords = (ScreenW + 63) >> 6;
    CoverMask.assign((size_t)CoverWords * ScreenH, 0);
}

void VKRenderer3D::CoverMark(const CoverRing* rings, int num)
{
    // per pixel row (centre y + 0.5), the pixel centres strictly inside each
    // polygon, in doubled coordinates so the centres are integers: a centre
    // (2i+1, Y) is inside edge a->b if dir * cross(b - a, centre - a) > 0.
    // A centre exactly on an edge two of the polygons share (same end
    // points, opposite ways) belongs to one of them, so it counts too
    const s64 W = ScreenW;
    for (int p = 0; p < num; p++)
    {
        const CoverRing& r = rings[p];
        s64 ylo = 0x7FFFFFFF, yhi = -1;
        for (u32 k = 0; k < r.M; k++) { ylo = std::min(ylo, r.Y[k]); yhi = std::max(yhi, r.Y[k]); }
        ylo = std::max<s64>(ylo, 0);
        yhi = std::min<s64>(yhi, ScreenH);
        if (ylo >= yhi) continue;

        // Each edge's bound is floor(U(y) / D) with U linear in y and D > 0 (the forms
        // below, unchanged): it is kept as a quotient and remainder that step from row to
        // row (the remainder stays in 0..D-1), which gives every row the same bound as
        // dividing for it. A horizontal edge keeps N itself (empty row when N <= 0).
        struct EdgeStep { s64 Q, R, DQ, DR, D; int Kind; };
        EdgeStep es[32];
        for (u32 k = 0; k < r.M; k++)
        {
            const u32 k1 = (k + 1 == r.M) ? 0 : k + 1;
            const s64 ax = r.X[k], ay = r.Y[k];
            const s64 bx = r.X[k1], by = r.Y[k1];
            const s64 ex = bx - ax, ey = by - ay;
            // N(y) = dir * (ex * (2y + 1 - 2ay) + ey * 2ax) = N0 + y * dN
            const s64 N = r.Dir * (ex * ((2 * ylo + 1) - 2 * ay) + ey * 2 * ax);
            const s64 dN = r.Dir * 2 * ex;
            const s64 sl = r.Dir * ey;
            EdgeStep& e = es[k];
            if (sl == 0)
            {
                e.Kind = 0; e.Q = N; e.DQ = dN; e.R = e.DR = 0; e.D = 1;
                continue;
            }
            s64 u, du;
            if (sl > 0)
            {
                // imax: (2i+1) * sl < N, i <= floor((N - sl - 1) / 2sl)
                e.Kind = 1; e.D = 2 * sl; u = N - sl - 1; du = dN;
            }
            else
            {
                // imin: (2i+1) * t > -N with t = -sl, i >= floor((-N - t) / 2t) + 1
                const s64 t = -sl;
                e.Kind = 2; e.D = 2 * t; u = -N - t; du = -dN;
            }
            e.Q = FloorDiv(u, e.D); e.R = u - e.Q * e.D;
            e.DQ = FloorDiv(du, e.D); e.DR = du - e.DQ * e.D;
        }

        for (s64 y = ylo; y < yhi; y++)
        {
            s64 imin = 0, imax = W - 1;
            for (u32 k = 0; k < r.M; k++)
            {
                EdgeStep& e = es[k];
                if (e.Kind == 1)      imax = std::min(imax, e.Q);
                else if (e.Kind == 2) imin = std::max(imin, e.Q + 1);
                else if (e.Q <= 0)    imin = imax + 1;

                // on to the next row
                e.Q += e.DQ;
                e.R += e.DR;
                if (e.R >= e.D) { e.R -= e.D; e.Q++; }
            }
            if (imin <= imax)
                CoverSetRow((int)y, (int)imin, (int)imax);
        }
    }

    // shared edges
    for (int p = 0; p < num; p++)
    {
        const CoverRing& r = rings[p];
        for (u32 k = 0; k < r.M; k++)
        {
            const s64 ax = r.X[k], ay = r.Y[k];
            const s64 bx = r.X[(k + 1) % r.M], by = r.Y[(k + 1) % r.M];
            if (ay == by) continue;
            bool shared = false;
            for (int q = p + 1; q < num && !shared; q++)
            {
                const CoverRing& o = rings[q];
                for (u32 j = 0; j < o.M && !shared; j++)
                    shared = o.X[j] == bx && o.Y[j] == by && o.X[(j + 1) % o.M] == ax && o.Y[(j + 1) % o.M] == ay;
            }
            if (!shared) continue;
            const s64 ey = by - ay, ex = bx - ax;
            const s64 y0 = std::max<s64>(std::min(ay, by), 0), y1 = std::min<s64>(std::max(ay, by), ScreenH);
            for (s64 y = y0; y < y1; y++)
            {
                // 2x = 2ax + (Y2 - 2ay) * ex / ey; a centre when it is 2i+1
                const s64 Y2 = 2 * y + 1;
                s64 num2 = 2 * ax * ey + (Y2 - 2 * ay) * ex;
                s64 den = ey;
                if (den < 0) { num2 = -num2; den = -den; }
                if (num2 % den) continue;
                const s64 x2 = num2 / den;
                if (!(x2 & 1)) continue;
                const s64 i = (x2 - 1) / 2;
                if (x2 < 0 || i >= W) continue;
                CoverSetRow((int)y, (int)i, (int)i);
            }
        }
    }
}

void VKRenderer3D::CoverSetRow(int y, int x0, int x1)
{
    u64* row = &CoverMask[(size_t)y * CoverWords];
    int w0 = x0 >> 6, w1 = x1 >> 6;
    const u64 m0 = ~0ull << (x0 & 63);
    const u64 m1 = (x1 & 63) == 63 ? ~0ull : ((1ull << ((x1 & 63) + 1)) - 1);
    if (w0 == w1) { row[w0] |= m0 & m1; return; }
    row[w0] |= m0;
    for (int w = w0 + 1; w < w1; w++) row[w] = ~0ull;
    row[w1] |= m1;
}

bool VKRenderer3D::CoverFull() const
{
    const u64 last = (ScreenW & 63) ? ((1ull << (ScreenW & 63)) - 1) : ~0ull;
    // one test per row: the row's words ANDed (the last one with the bits past the screen set)
    for (int y = 0; y < ScreenH; y++)
    {
        const u64* row = &CoverMask[(size_t)y * CoverWords];
        u64 all = row[CoverWords - 1] | ~last;
        for (int w = 0; w + 1 < CoverWords; w++)
            all &= row[w];
        if (all != ~0ull) return false;
    }
    return true;
}

bool VKRenderer3D::OpaqueCoverShape(const RendererPolygon* rp, CoverRing& r) const
{
    // pass 1 draws it with the stencil always passing: where the depth test
    // passes against the clear plane it writes its polygon ID, and where it
    // fails an opaque polygon drawn before it already did. Every fragment
    // is kept (alpha 31 everywhere, no alpha test discard), so no pixel of
    // its shape stays background
    if (rp->Translucent || rp->IsShadowMask || rp->IsShadow) return false;
    if (!rp->NoAlphaTest || rp->NoOpaquePixels) return false;
    if (((rp->Attr >> 16) & 0x1F) != 31) return false;
    return CoverShape(rp, r);
}

bool VKRenderer3D::TranslucentCoverShape(const RendererPolygon* rp, CoverRing& r) const
{
    // its pass 2 draw passes the stencil test on every background pixel of
    // its shape
    // (0xFF, or 0xFE under a shadow mask) and turns it into a translucent
    // one, unless the fragment is discarded: the pixel alpha (polygon
    // alpha a times texel alpha t, /31 each, or a alone with decal or no
    // texture) must be from 1 to 30. a below 31 never reaches 31, and with
    // texels of alpha 16 and up a * t is at least 16, above the 0.5 limit.
    // With a = 31 the texels of alpha 31 are drawn by its opaque part just
    // before (opaque pixels then), so again only low texels can leave a
    // background pixel
    if (!rp->Translucent || rp->IsShadow || rp->IsShadowMask) return false;
    if (rp->NoTranslucentPixels && rp->NoOpaquePixels) return false;
    const u32 alpha = (rp->Attr >> 16) & 0x1F;
    if (alpha == 0) return false;
    if (rp->TexID == (u32)-1 || rp->TexID == (u32)-2) return false;
    if (rp->TexID != 0 && !(rp->BlendMode & 1) && (rp->TexAlpha & TexcacheVulkanLoader::AlphaLow)) return false;
    return CoverShape(rp, r);
}

bool VKRenderer3D::CoverLiveRect(int cover, VkRect2D& rect) const
{
    // what can have changed a pixel's stencil value after cover's pass 2
    // draw left its polygon ID there (0x40 | ID, failing its own pass 3
    // test): the opaque polygons (pass 1, drawn before but they keep their
    // pixels), the translucent ones before it (pass 2 and pass 3 draws) and
    // the opaque parts of the translucent ones after it (pass 2). Their
    // vertex bounds, two pixels wider for the rasterization of lines
    int minx = 0x7FFFFFFF, miny = 0x7FFFFFFF, maxx = -0x7FFFFFFF, maxy = -0x7FFFFFFF;
    for (int j = 0; j < NumFinalPolys; j++)
    {
        if (j == cover) continue;
        const RendererPolygon* rp = &PolygonList[j];
        if (rp->Translucent && j > cover && ((rp->Attr & 0x001F0000) != 0x001F0000)) continue;
        const VtxBox& b = PolyBox[j];
        if (b.X0 > b.X1) continue;
        minx = std::min(minx, (int)b.X0); maxx = std::max(maxx, (int)b.X1);
        miny = std::min(miny, (int)b.Y0); maxy = std::max(maxy, (int)b.Y1);
    }
    minx = std::max(minx - 2, 0); miny = std::max(miny - 2, 0);
    maxx = std::min(maxx + 2, ScreenW); maxy = std::min(maxy + 2, ScreenH);
    if (minx >= maxx || miny >= maxy) return false;
    rect = {{minx, miny}, {(u32)(maxx - minx), (u32)(maxy - miny)}};
    return true;
}

void VKRenderer3D::RenderSceneChunk(int y, int h)
{
    bool flags = GPU3D.RenderPolygonRAM[0]->WBuffer;
    UseRenderShader(flags);

    bool fogenable = FogOn;

    // The 'equal' depth test (margin of +-0x200 in Z-buffer mode, +-0xFF in
    // W-buffer mode) is LEQUAL against a depth moved nearer by the margin in
    // the draws that write no depth (3DRenderVS DepthMargin, pipeline key
    // bit 22): pixels up to the margin behind pass as on the DS. A draw that
    // writes depth tests without the margin and is followed by one with it
    // that writes no depth (DrawPolygons()). Left as before: a polygon more
    // than the margin in front passes too, and so does the shadow polygons'
    // depth writing draw without the margin

    // STENCIL BUFFER VALUES
    // 1111'1111 : background (clear plane)
    // 1111'1110 : shadow mask against background
    // 00pp'pppp : opaque polygon ID p
    // 01pp'pppp : translucent polygon ID p
    // 1___'____ : shadow mask

    // POLYGON ID BASED RENDERING RULES
    // opaque polygons: polygon ID ignored
    // translucent polygons: if dst is opaque
    //                       OR if dst is translucent and polygon ID is different
    // shadow polygons: if (dst is opaque AND dst opaque polygon ID is different)
    //                  OR (dst is translucent and dst translucent polygon ID is different)

    // pass 2 (below) draws translucent pixels against the background when
    // the clear alpha is 0. The big opaque polygons may leave no background
    // pixel for it (see there)
    bool opaquecover = false, opaquecovinit = false;
    int numdefer = 0;
    // the later areas of a partly drawn frame take the cover results of the
    // first one (they depend on the whole frame only)
    const bool cached = CoverCache.Valid;
    if (cached)
    {
        opaquecover = CoverCache.OpaqueCover;
        opaquecovinit = CoverCache.OpaqueCovInit;
        numdefer = (int)CoverCache.Defer.size();
        for (int i : CoverCache.Defer) DeferMark[i] = 1;
    }
    else if (!NoBGCover && NumOpaqueFinalPolys > -1 && NumOpaqueFinalPolys < NumFinalPolys &&
        (GPU3D.RenderClearAttr1 & 0x001F0000) == 0)
    {
        // (a cover from many small ones is not looked for)
        CoverScratch.clear();
        CoverIdx.clear();
        for (int i = 0; i < NumOpaqueFinalPolys; i++)
        {
            const RendererPolygon* orp = &PolygonList[i];
            if (!CoverBig(orp)) continue;
            CoverRing r;
            if (!OpaqueCoverShape(orp, r)) continue;
            CoverScratch.push_back(r);
            CoverIdx.push_back(i);
        }
        if (!CoverScratch.empty())
        {
            CoverReset();
            opaquecovinit = true;
            CoverMark(CoverScratch.data(), (int)CoverScratch.size());
            opaquecover = CoverFull();
        }
        if (opaquecover && !NoBGLate)
            numdefer = DeferBackground();
    }
    if (!cached)
    {
        CoverCache.OpaqueCover = opaquecover;
        CoverCache.OpaqueCovInit = opaquecovinit;
        CoverCache.Defer.clear();
        for (int i = 0; i < NumFinalPolys && numdefer; i++)
            if (DeferMark[i]) CoverCache.Defer.push_back(i);
        CoverCache.Covers.assign(NumFinalPolys, -1);
        CoverCache.CoverPoly = -1;
    }

    // pass 1: opaque pixels

    State.RenderMode = RenderMode_Opaque;

    glColorMask1(true, true, fogenable);

    glDepthFunc(VK_COMPARE_OP_LESS);
    glDepthMask(true);

    // capture textures on units 1 and 2 are bound for every draw

    for (int i = 0; i < NumFinalPolys; )
    {
        RendererPolygon* rp = &PolygonList[i];

        if (rp->IsShadowMask) { i++; continue; }
        if (rp->Translucent) { i++; continue; }
        if (numdefer && DeferMark[i]) { i++; continue; }

        if (rp->Attr & (1<<14))
            glDepthFunc(VK_COMPARE_OP_LESS_OR_EQUAL);
        else
            glDepthFunc(VK_COMPARE_OP_LESS);

        u32 polyattr = rp->Attr;
        u32 polyid = (polyattr >> 24) & 0x3F;

        glStencilFunc(VK_COMPARE_OP_ALWAYS, polyid, 0xFF);
        glStencilOp(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE);
        glStencilMask(0xFF);

        i += RenderPolygonBatch(i);
    }

    // edge marking of opaque edges stays disabled, as in the GL renderer

    State.BlendEnable = true;

    if (GPU3D.RenderDispCnt & (1<<3))
        State.BlendFunc = Blend_AlphaFunc;
    else
        State.BlendFunc = Blend_OneZero;

    if (NumOpaqueFinalPolys > -1)
    {
        // pass 2: if needed, render translucent pixels that are against background pixels
        // when background alpha is zero, those need to be rendered with blending disabled

        const bool pass2 = (GPU3D.RenderClearAttr1 & 0x001F0000) == 0;
        // the translucent polygon that covered the background in pass 2
        int CoverPoly = -1;
        bool anyshadow = false;
        if (pass2)
        {
            State.BlendEnable = false;

            for (int i = 0; i < NumFinalPolys && !anyshadow; i++)
                anyshadow = PolygonList[i].IsShadow || PolygonList[i].IsShadowMask;

            // pass 2 only draws on background pixels (stencil 0xFF, 0xFE
            // under a shadow mask), and only the opaque parts of the
            // translucent polygons make other pixels. Once a polygon covered
            // the whole background (an opaque one in pass 1 or a translucent
            // one here), the translucent and shadow mask draws left pass
            // every fragment's stencil test no more: only the opaque parts
            // are drawn then, in batches
            bool bggone = opaquecover;
            bool covinit = opaquecovinit;

            for (int i = 0; i < NumFinalPolys; )
            {
                RendererPolygon* rp = &PolygonList[i];

                if (bggone)
                {
                    if (!rp->Translucent || rp->IsShadowMask || (rp->Attr & 0x001F0000) != 0x001F0000)
                    {
                        i++;
                        continue;
                    }

                    State.RenderMode = RenderMode_Opaque;

                    State.BlendEnable = false;
                    glColorMask0(true);
                    glColorMask1(true, true, fogenable);

                    if (rp->Attr & (1<<14))
                        glDepthFunc(VK_COMPARE_OP_LESS_OR_EQUAL);
                    else
                        glDepthFunc(VK_COMPARE_OP_LESS);

                    // set stencil to the polygon's ID (one ID per batch: it
                    // is in the render key)
                    glStencilFunc(VK_COMPARE_OP_ALWAYS, (rp->Attr >> 24) & 0x3F, 0xFF);
                    glStencilOp(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE);
                    glStencilMask(0xFF);

                    glDepthMask(true);

                    i += RenderPolygonBatch(i);
                    continue;
                }

                if (rp->IsShadowMask)
                {
                    // draw actual shadow mask

                    State.RenderMode = RenderMode_ShadowMask;

                    State.BlendEnable = false;
                    glColorMask0(false);
                    glColorMask1(false, false, false);
                    glDepthMask(false);

                    // render where stencil is 0xFF
                    // set to 0xFE where this polygon z-fails
                    glDepthFunc(VK_COMPARE_OP_LESS);
                    glStencilFunc(VK_COMPARE_OP_EQUAL, 0xFF, 0xFF);
                    glStencilOp(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_INVERT, VK_STENCIL_OP_KEEP);
                    glStencilMask(0x01);

                    i += RenderPolygonBatch(i);
                }
                else if (rp->Translucent)
                {
                    bool needopaque = ((rp->Attr & 0x001F0000) == 0x001F0000);

                    u32 polyattr = rp->Attr;
                    u32 polyid = (polyattr >> 24) & 0x3F;

                    if (polyattr & (1<<14))
                        glDepthFunc(VK_COMPARE_OP_LESS_OR_EQUAL);
                    else
                        glDepthFunc(VK_COMPARE_OP_LESS);

                    if (needopaque)
                    {
                        State.RenderMode = RenderMode_Opaque;

                        State.BlendEnable = false;
                        glColorMask0(true);
                        glColorMask1(true, true, fogenable);

                        // set stencil to the polygon's ID
                        glStencilFunc(VK_COMPARE_OP_ALWAYS, polyid, 0xFF);
                        glStencilOp(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE);
                        glStencilMask(0xFF);

                        glDepthMask(true);

                        RenderSinglePolygon(i);
                    }

                    State.RenderMode = RenderMode_Translucent;

                    bool transfog;
                    if (!(polyattr & (1<<15))) transfog = fogenable;
                    else                       transfog = false;

                    if (rp->IsShadow)
                    {
                        // shadow against clear-plane will only pass if its polyID matches that of the clear plane
                        u32 clrpolyid = (GPU3D.RenderClearAttr1 >> 24) & 0x3F;
                        if (polyid != clrpolyid) { i++; continue; }

                        State.BlendEnable = true;
                        glColorMask0(true);
                        glColorMask1(WAttr && (polyattr & (1<<11)), WAttr && (polyattr & (1<<11)), transfog);

                        // draw where shadow mask has previously been rendered (stencil=0xFE)
                        // when passing, set it to (polyID | 0x40)
                        // TODO might break bit0 of polyID
                        glStencilFunc(VK_COMPARE_OP_EQUAL, 0xFE, 0xFF);
                        glStencilOp(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_INVERT);
                        glStencilMask(~(0x40|polyid)); // heheh

                        if (polyattr & (1<<11)) glDepthMask(true);
                        else                    glDepthMask(false);

                        i += needopaque ? RenderSinglePolygon(i) : RenderPolygonBatch(i);
                    }
                    else
                    {
                        glColorMask0(true);
                        glColorMask1(WAttr && (polyattr & (1<<11)), WAttr && (polyattr & (1<<11)), transfog);

                        // draw on either background (0xFF) or shadowmask (0xFE)
                        // when passing, set it to (polyID | 0x40)
                        glStencilFunc(VK_COMPARE_OP_EQUAL, 0xFF, 0xFE);
                        glStencilOp(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_INVERT);
                        glStencilMask(~(0x40|polyid)); // heheh

                        if (polyattr & (1<<11)) glDepthMask(true);
                        else                    glDepthMask(false);

                        CoverRing cr;
                        const bool covers = cached ? CoverCache.Covers[i] >= 0 :
                                            (!NoBGCover && CoverBig(rp) && TranslucentCoverShape(rp, cr));
                        const int at = i;
                        i += needopaque ? RenderSinglePolygon(i) : RenderPolygonBatch(i);
                        if (covers && cached)
                        {
                            bggone = CoverCache.Covers[at] != 0;
                            if (CoverCache.CoverPoly == at)
                                CoverPoly = at;
                        }
                        else if (covers)
                        {
                            if (!covinit)
                            {
                                CoverReset();
                                covinit = true;
                            }
                            CoverMark(&cr, 1);
                            bggone = CoverFull();
                            CoverCache.Covers[at] = bggone ? 1 : 0;
                            // every background pixel of its shape is now
                            // translucent with its ID and fails its own
                            // pass 3 stencil test (with no shadow polygons
                            // around to change the ID bits)
                            if (!needopaque && !anyshadow && CoverPoly < 0)
                            {
                                CoverPoly = at;
                                CoverCache.CoverPoly = at;
                            }
                        }
                    }
                }
                else
                    i++;
            }

            // the opaque polygons behind everything else, kept for last so
            // the depth test rejects them early where they are hidden
            for (int i = 0; i < NumOpaqueFinalPolys && numdefer; )
            {
                RendererPolygon* rp = &PolygonList[i];
                if (!DeferMark[i]) { i++; continue; }

                State.RenderMode = RenderMode_Opaque;
                State.BlendEnable = false;
                glColorMask0(true);
                glColorMask1(true, true, fogenable);
                glDepthMask(true);
                if (rp->Attr & (1<<14))
                    glDepthFunc(VK_COMPARE_OP_LESS_OR_EQUAL);
                else
                    glDepthFunc(VK_COMPARE_OP_LESS);
                glStencilFunc(VK_COMPARE_OP_ALWAYS, (rp->Attr >> 24) & 0x3F, 0xFF);
                glStencilOp(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE);
                glStencilMask(0xFF);

                i += RenderPolygonBatch(i);
            }
            if (numdefer)
                memset(DeferMark, 0, sizeof(DeferMark));

            State.BlendEnable = true;
            glStencilMask(0xFF);
        }

        // pass 3: translucent pixels

        // the covering polygon's pass 3 draw can only pass where something
        // else changed the stencil: drawn alone, in that rectangle
        VkRect2D coverrect {};
        const bool coverlive = CoverPoly >= 0 && CoverLiveRect(CoverPoly, coverrect);
        BatchStop = CoverPoly;

        bool maskrunopen = false;
        for (int i = 0; i < NumFinalPolys; )
        {
            RendererPolygon* rp = &PolygonList[i];

            if (rp->IsShadowMask)
            {
                // clear shadow bits in stencil buffer
                // (once per batch of masks as a frame drawn whole forms
                // them: a batch that only an area's culling cut in two keeps
                // the bits its first part set, see BatchCullSplit)

                glStencilMask(0x80);
                if (!maskrunopen)
                    ClearStencilBit7();

                // draw actual shadow mask

                State.RenderMode = RenderMode_ShadowMask;

                State.BlendEnable = false;
                glColorMask0(false);
                glColorMask1(false, false, false);
                glDepthMask(false);

                // set stencil bit7 where the shadowmask z-fails
                glDepthFunc(VK_COMPARE_OP_LESS);
                glStencilFunc(VK_COMPARE_OP_ALWAYS, 0x80, 0x80);
                glStencilOp(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_KEEP);

                i += RenderPolygonBatch(i);
                maskrunopen = BatchCullSplit && !NoShadowRun;
                continue;
            }
            maskrunopen = false;
            if (rp->Translucent)
            {
                bool needopaque = ((rp->Attr & 0x001F0000) == 0x001F0000);

                u32 polyattr = rp->Attr;
                u32 polyid = (polyattr >> 24) & 0x3F;

                if (polyattr & (1<<14))
                    glDepthFunc(VK_COMPARE_OP_LESS_OR_EQUAL);
                else
                    glDepthFunc(VK_COMPARE_OP_LESS);

                // the opaque part was drawn in pass 2 already. Depth writes
                // only ever lower the depth, so with the LESS test every
                // fragment of the redraw fails (KEEP on depth fail): only a
                // LEQUAL polygon can change anything here
                if (needopaque && pass2 && !(polyattr & (1<<14)))
                    needopaque = false;

                if (needopaque)
                {
                    State.RenderMode = RenderMode_Opaque;

                    State.BlendEnable = false;
                    glColorMask0(true);
                    glColorMask1(true, true, fogenable);

                    // set stencil to polyID
                    glStencilFunc(VK_COMPARE_OP_ALWAYS, polyid, 0xFF);
                    glStencilOp(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE);
                    glStencilMask(0xFF);

                    glDepthMask(true);

                    RenderSinglePolygon(i);
                }

                State.RenderMode = RenderMode_Translucent;

                bool transfog;
                if (!(polyattr & (1<<15))) transfog = fogenable;
                else                       transfog = false;

                if (rp->IsShadow)
                {
                    State.BlendEnable = false;
                    glColorMask0(false);
                    glColorMask1(false, false, false);
                    glDepthMask(false);

                    // render where polyID matches (ignoring other bits)
                    // clear bit7 where it passes
                    glStencilFunc(VK_COMPARE_OP_EQUAL, polyid, 0x3F);
                    glStencilOp(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO);
                    glStencilMask(0x80);

                    RenderSinglePolygon(i);

                    State.BlendEnable = true;
                    glColorMask0(true);
                    glColorMask1(WAttr && (polyattr & (1<<11)), WAttr && (polyattr & (1<<11)), transfog);

                    // render where bit7 is set (ie. shadow mask)
                    // set bit6 and replace polyID
                    glStencilFunc(VK_COMPARE_OP_EQUAL, 0xC0|polyid, 0x80);
                    glStencilOp(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE);
                    glStencilMask(0x7F);

                    if (polyattr & (1<<11)) glDepthMask(true);
                    else                    glDepthMask(false);

                    i += RenderSinglePolygon(i);
                }
                else
                {
                    State.BlendEnable = true;
                    glColorMask0(true);
                    glColorMask1(WAttr && (polyattr & (1<<11)), WAttr && (polyattr & (1<<11)), transfog);

                    // render where polyID and bit6 do not match
                    // set bit6 and set polyID
                    glStencilFunc(VK_COMPARE_OP_NOT_EQUAL, 0x40|polyid, 0x7F);
                    glStencilOp(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE);
                    glStencilMask(0x7F);

                    if (polyattr & (1<<11)) glDepthMask(true);
                    else                    glDepthMask(false);

                    if (i == CoverPoly)
                    {
                        if (coverlive)
                        {
                            UseDrawScissor = true;
                            DrawScissor = coverrect;
                            RenderSinglePolygon(i);
                            UseDrawScissor = false;
                        }
                        i++;
                    }
                    else
                        i += needopaque ? RenderSinglePolygon(i) : RenderPolygonBatch(i);
                }
            }
            else
                i++;
        }
        BatchStop = -1;
    }

    CoverCache.Valid = true;
}

// Which of the polygons BuildPolygon() marked (kOutlinePoly) really need the
// edge flag worked out per pixel: run once per frame on the finished list.
// The flag on every opaque pixel only marks a wrong pixel where a pixel the
// polygon left out shows another polygon ID beside one of its opaque pixels.
// A marked polygon that, one DS pixel wider, meets no polygon that can
// write another ID, in a frame whose clear plane has its ID too, has no such
// pixel: all its neighbours hold its own ID, the edge test marks nothing on
// it under either rule, and it loses the mark, so its draws are the ones
// they always were. (Its pixels as NEIGHBOURS of other polygons' pixels read
// the same under both rules.) What is left sets OutlineScene, which picks
// the edge pass's Outline builds for the frame: they are needed where bit 7
// of the attribute byte may be set, and only draws of this frame's marked
// polygons set it in the areas this frame draws. Their boxes are kept
// (OutlineRects, DS pixels): the block pass leaves bit 7 out of its
// comparison there only.
[[gnu::noinline]] void VKRenderer3D::OutlineResolve()
{
    OutlineScene = 0;
    NumOutlineRects = 0;
    const int n = GPU3D.RenderNumPolygons ? NumFinalPolys : 0;
    if (!(OutlineMask & GPU3D.RenderDispCnt & (1<<5)))
    {
        // no edge marking: nobody reads the flag (DrawPolygons() masks the
        // key bit with OutlineKey)
        return;
    }

    u16 marked[2048];
    int nmarked = 0;
    for (int i = 0; i < n; i++)
    {
        if (PolygonList[i].RenderKey & kOutlinePoly)
            marked[nmarked++] = (u16)i;
    }
    if (!nmarked)
        return;

    // a polygon that can write its ID: one that can have an opaque pixel (a
    // translucent polygon's opaque draw needs polygon alpha 31, and any
    // polygon a texel of alpha 31 where its texture decides), drawn at all
    auto writesid = [this](int i)
    {
        const RendererPolygon& p = PolygonList[i];
        return !p.IsShadow && !p.IsShadowMask && !p.NoOpaquePixels && PolyBox[i].X0 <= PolyBox[i].X1 &&
               (!p.Translucent || (p.Attr & 0x001F0000) == 0x001F0000);
    };
    // whether a line along one of polygon a's sides keeps the two polygons
    // more than three DS pixels apart (one for the neighbour, the rest for
    // the rounding of the edges; in DS pixels)
    auto apart = [](const Polygon* a, const Polygon* b)
    {
        const u32 na = a->NumVertices, nb = b->NumVertices;
        for (u32 e = 0; e < na; e++)
        {
            const Vertex* v0 = a->Vertices[e];
            const Vertex* v1 = a->Vertices[e + 1 < na ? e + 1 : 0];
            const s32 nx = v1->FinalPosition[1] - v0->FinalPosition[1];
            const s32 ny = v0->FinalPosition[0] - v1->FinalPosition[0];
            if (!(nx | ny))
                continue;
            s32 amin = INT32_MAX, amax = INT32_MIN, bmin = INT32_MAX, bmax = INT32_MIN;
            for (u32 k = 0; k < na; k++)
            {
                const s32 d = nx * a->Vertices[k]->FinalPosition[0] + ny * a->Vertices[k]->FinalPosition[1];
                amin = std::min(amin, d);
                amax = std::max(amax, d);
            }
            for (u32 k = 0; k < nb; k++)
            {
                const s32 d = nx * b->Vertices[k]->FinalPosition[0] + ny * b->Vertices[k]->FinalPosition[1];
                bmin = std::min(bmin, d);
                bmax = std::max(bmax, d);
            }
            const s32 m = 3 * (std::abs(nx) + std::abs(ny));
            if (bmin > amax + m || amin > bmax + m)
                return true;
        }
        return false;
    };
    auto meets = [this, &apart](int a, int b)
    {
        // the boxes first (render pixels; one DS pixel and the rounding)
        const int m = ScaleFactor + 1;
        const VtxBox& p = PolyBox[a];
        const VtxBox& q = PolyBox[b];
        if (!((int)q.X0 <= (int)p.X1 + m && (int)p.X0 <= (int)q.X1 + m &&
              (int)q.Y0 <= (int)p.Y1 + m && (int)p.Y0 <= (int)q.Y1 + m))
            return false;
        // then the shapes: boxes of slanted polygons meet where they do not
        const Polygon* pa = PolygonList[a].PolyData;
        const Polygon* pb = PolygonList[b].PolyData;
        return !apart(pa, pb) && !apart(pb, pa);
    };

    // the marked polygons mostly share one ID and few polygons have another:
    // those are listed once
    const u32 clearid = (GPU3D.RenderClearAttr1 >> 24) & 0x3F;
    const u32 id0 = (PolygonList[marked[0]].Attr >> 24) & 0x3F;
    u16 others[2048];
    int nothers = 0;
    for (int i = 0; i < n; i++)
    {
        if (((PolygonList[i].Attr >> 24) & 0x3F) != id0 && writesid(i))
            others[nothers++] = (u16)i;
    }

    // (the boxes: one DS pixel wider for the rounding; more than the list
    // holds, or more than half the screen: -1, everywhere)
    const int ds = ScaleFactor > 1 ? ScaleFactor : 1;
    int boxarea = 0;
    for (int k = 0; k < nmarked; k++)
    {
        const int i = marked[k];
        const u32 id = (PolygonList[i].Attr >> 24) & 0x3F;
        bool needed = id != clearid;
        if (!needed && id == id0)
        {
            for (int j = 0; j < nothers && !needed; j++)
                needed = meets(i, others[j]);
        }
        else if (!needed)
        {
            for (int j = 0; j < n && !needed; j++)
                needed = ((PolygonList[j].Attr >> 24) & 0x3F) != id && writesid(j) && meets(i, j);
        }
        if (!needed)
        {
            PolygonList[i].RenderKey &= ~kOutlinePoly;
            continue;
        }
        OutlineScene = 1;
        const VtxBox& b = PolyBox[i];
        const int x0 = std::max((int)b.X0 / ds - 1, 0), y0 = std::max((int)b.Y0 / ds - 1, 0);
        const int x1 = std::min((int)b.X1 / ds + 2, 256), y1 = std::min((int)b.Y1 / ds + 2, 192);
        if (x0 >= x1 || y0 >= y1 || NumOutlineRects < 0)
            continue;
        boxarea += (x1 - x0) * (y1 - y0);
        if (NumOutlineRects == kMaxOutlineRects || boxarea > (256 * 192) / 2)
        {
            NumOutlineRects = -1;
            continue;
        }
        OutlineRects[NumOutlineRects++] = {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}};
    }
}

// the part two rects share; false when there is none
static bool CommonRect(const VkRect2D& a, const VkRect2D& b, VkRect2D& out)
{
    const int x0 = std::max(a.offset.x, b.offset.x), y0 = std::max(a.offset.y, b.offset.y);
    const int x1 = std::min(a.offset.x + (int)a.extent.width, b.offset.x + (int)b.extent.width);
    const int y1 = std::min(a.offset.y + (int)a.extent.height, b.offset.y + (int)b.extent.height);
    if (x0 >= x1 || y0 >= y1)
        return false;
    out = {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}};
    return true;
}

// The pieces of the block pass's rects (DS pixels) by the boxes that cover
// them: class bit 0 when a rect of list a covers the piece, bit 1 when one of
// list b does (the rects of a list may overlap). So each block is drawn once,
// by the build its piece needs, where drawing all blocks and then the boxes
// again on top would draw the boxes twice.
struct BlockPieces
{
    static constexpr int kMax = 48;
    VkRect2D Rect[4][kMax];
    int Num[4] = {0, 0, 0, 0};
};

// Adds the pieces of r to out: r is cut along every edge of the listed
// rects (at most 8 per list) that lies inside it, and the cells of a band
// with the same class side by side are one piece, as are pieces of the same
// columns in bands one below the other. False when a class has more pieces
// than out holds.
static bool SplitBlocks(const VkRect2D& r, const VkRect2D* a, int na, const VkRect2D* b, int nb, BlockPieces& out)
{
    const int x0 = r.offset.x, y0 = r.offset.y;
    const int x1 = x0 + (int)r.extent.width, y1 = y0 + (int)r.extent.height;
    int xs[2 + 4 * 8], ys[2 + 4 * 8];
    int nx = 0, ny = 0;
    xs[nx++] = x0;
    xs[nx++] = x1;
    ys[ny++] = y0;
    ys[ny++] = y1;
    const VkRect2D* lists[2] = {a, b};
    const int counts[2] = {std::min(na, 8), std::min(nb, 8)};
    for (int l = 0; l < 2; l++)
    {
        for (int i = 0; i < counts[l]; i++)
        {
            const VkRect2D& q = lists[l][i];
            const int qx0 = q.offset.x, qy0 = q.offset.y;
            const int qx1 = qx0 + (int)q.extent.width, qy1 = qy0 + (int)q.extent.height;
            if (qx0 >= x1 || qx1 <= x0 || qy0 >= y1 || qy1 <= y0)
                continue;
            if (qx0 > x0) xs[nx++] = qx0;
            if (qx1 < x1) xs[nx++] = qx1;
            if (qy0 > y0) ys[ny++] = qy0;
            if (qy1 < y1) ys[ny++] = qy1;
        }
    }
    std::sort(xs, xs + nx);
    nx = (int)(std::unique(xs, xs + nx) - xs);
    std::sort(ys, ys + ny);
    ny = (int)(std::unique(ys, ys + ny) - ys);

    // (the cells lie between the edges: a cell is inside a rect when its
    // corner is)
    auto inside = [](const VkRect2D* l, int n, int x, int y)
    {
        for (int i = 0; i < n; i++)
        {
            if (x >= l[i].offset.x && x < l[i].offset.x + (int)l[i].extent.width &&
                y >= l[i].offset.y && y < l[i].offset.y + (int)l[i].extent.height)
                return true;
        }
        return false;
    };
    auto add = [&out](int cls, int px0, int py0, int px1, int py1)
    {
        VkRect2D* list = out.Rect[cls];
        for (int k = 0; k < out.Num[cls]; k++)
        {
            VkRect2D& q = list[k];
            if (q.offset.x == px0 && (int)q.extent.width == px1 - px0 && q.offset.y + (int)q.extent.height == py0)
            {
                q.extent.height += (u32)(py1 - py0);
                return true;
            }
        }
        if (out.Num[cls] == BlockPieces::kMax)
            return false;
        list[out.Num[cls]++] = {{px0, py0}, {(u32)(px1 - px0), (u32)(py1 - py0)}};
        return true;
    };
    for (int j = 0; j + 1 < ny; j++)
    {
        int run = -1, runx = x0;
        for (int i = 0; i < nx; i++)
        {
            const int cls = (i + 1 < nx) ? ((inside(a, counts[0], xs[i], ys[j]) ? 1 : 0) |
                                            (inside(b, counts[1], xs[i], ys[j]) ? 2 : 0)) : -1;
            if (cls == run)
                continue;
            if (run >= 0 && !add(run, runx, ys[j], xs[i], ys[j + 1]))
                return false;
            run = cls;
            runx = xs[i];
        }
    }
    return true;
}

// Where the block pass of a frame that mixes marked pixels (EdgeMix) has to
// keep the DS pixels' colours: rects in DS pixels, their number, or -1 for
// the whole screen.
// The colour of a DS pixel is read for a marked pixel beside it whose
// neighbour there is an opaque pixel of another polygon ID. Both pixels lie
// in the boxes of polygons that can write their ID. Take the ID whose
// polygons span the largest box away: every pair of different IDs has at
// least one of the other IDs, and the pixel read lies in that ID's box or
// one DS pixel beside it. So the boxes of all the other IDs, a little wider,
// hold every DS pixel whose colour can be read; everywhere else the block
// pass leaves the fetch out. (A frame with one ID has no rect: nothing is
// mixed over a polygon, the clear plane's colour is not taken from here,
// and the caller runs the passes without the mix.)
// A game's scenery mostly has one ID and its figures the others.
[[gnu::noinline]] int VKRenderer3D::MixRegions(VkRect2D* rects, int maxrects) const
{
    struct IDBox { int X0, Y0, X1, Y1; };
    IDBox box[64];
    for (IDBox& b : box)
        b = {1 << 20, 1 << 20, -1, -1};
    u64 ids = 0;
    const int n = GPU3D.RenderNumPolygons ? NumFinalPolys : 0;
    for (int i = 0; i < n; i++)
    {
        // (a polygon that can write its ID, as in OutlineResolve())
        const RendererPolygon& p = PolygonList[i];
        const VtxBox& v = PolyBox[i];
        if (p.IsShadow || p.IsShadowMask || p.NoOpaquePixels || v.X0 > v.X1 ||
            (p.Translucent && (p.Attr & 0x001F0000) != 0x001F0000))
            continue;
        const u32 id = (p.Attr >> 24) & 0x3F;
        IDBox& b = box[id];
        b.X0 = std::min(b.X0, (int)v.X0);
        b.Y0 = std::min(b.Y0, (int)v.Y0);
        b.X1 = std::max(b.X1, (int)v.X1);
        b.Y1 = std::max(b.Y1, (int)v.Y1);
        ids |= (u64)1 << id;
    }

    // to DS pixels, two wider on every side (the neighbour and the rounding
    // of the edges), cut to the screen
    const int ds = ScaleFactor > 1 ? ScaleFactor : 1;
    int biggest = -1, biggestarea = -1, total = 0, count = 0;
    for (int id = 0; id < 64; id++)
    {
        if (!((ids >> id) & 1))
            continue;
        IDBox& b = box[id];
        b.X0 = std::max(b.X0 / ds - 2, 0);
        b.Y0 = std::max(b.Y0 / ds - 2, 0);
        b.X1 = std::min(b.X1 / ds + 3, 256);
        b.Y1 = std::min(b.Y1 / ds + 3, 192);
        const int area = std::max(b.X1 - b.X0, 0) * std::max(b.Y1 - b.Y0, 0);
        if (area > biggestarea)
        {
            biggestarea = area;
            biggest = id;
        }
        total += area;
        count++;
    }
    if (count <= 1)
        return 0;
    // many boxes, or boxes over half the screen: one draw with the colour
    // costs less than a draw without it and the rects on top
    if (count - 1 > maxrects || total - biggestarea > (256 * 192) / 2)
        return -1;
    int nrects = 0;
    for (int id = 0; id < 64; id++)
    {
        if (!((ids >> id) & 1) || id == biggest)
            continue;
        const IDBox& b = box[id];
        if (b.X0 >= b.X1 || b.Y0 >= b.Y1)
            continue;
        rects[nrects++] = {{b.X0, b.Y0}, {(u32)(b.X1 - b.X0), (u32)(b.Y1 - b.Y0)}};
    }
    return nrects;
}

// the fog and edge marking pass over the finished 3D pass (all of its
// areas drawn first: the edge test reads the neighbouring pixels)
void VKRenderer3D::RenderFogEdge()
{
    if ((GPU3D.RenderDispCnt & (1<<5)) || FogDraw) // fog/edge enabled
    {
        // GL drew this into the main framebuffer with attachment 1, depth and
        // stencil writes masked off while sampling the depth and attribute
        // buffers; here it is a pass of its own on the colour buffer
        Scheduler& sched = Parent.Sched;
        sched.EndPass();

        // (WAttr: the fog pass reads the depth bytes from the attribute
        // buffer, the depth buffer stays as it is)
        Image& depthbuf = DepthRev ? DepthBufferWTex : DepthBufferTex;
        Image& attrbuf = PackedAttr ? AttrIDTex : AttrBufferTex;
        // (2: the one byte form of a frame with Outline draws, where bit 7
        // tells the pixels inside such a polygon from the ones on its outline)
        const int packed = (PackedAttr ? 1 : 0) << OutlineScene;
        // The block pass of such a frame: bit 7 can only be set in the boxes
        // of its outline polygons, so the blocks outside them are drawn as in
        // any frame (blockbase) and the ones inside with the build that
        // leaves the bit out (unless the boxes are most of the screen: that
        // build for all). A block that held the bit outside them would count
        // as holding several IDs: its tile would be tested, which is right.
        const int blockbase = (packed == 2 && NumOutlineRects > 0) ? 1 : packed;
        if (!WAttr) sched.UseSampled(depthbuf);
        sched.UseSampled(attrbuf);

        VkSampler smp = Parent.GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
        DescriptorCache::Binding ubo = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_NULL_HANDLE, VK_NULL_HANDLE,
                                        sched.StreamBuffer(), sizeof(ShaderConfig)};
        DescriptorCache::Binding texb[2] =
        {
            ImageBinding(depthbuf.DepthView, smp),
            ImageBinding(attrbuf.View, smp),
        };
        VkDescriptorSet sets[2] =
        {
            Parent.Desc.Get(UBOSetLayout, &ubo, 1),
            Parent.Desc.Get(TwoTexSetLayout, texb, 2),
        };
        u32 dynoffset = (u32)ShaderConfigOffset;

        const bool edgemask = (GPU3D.RenderDispCnt & (1<<5)) && !NoEdgeMask;
        // With antialiasing a marked pixel over a polygon is mixed with the
        // colour behind it: the block pass keeps each DS pixel's colour
        // beside its ID (EdgeBlockMixTex, see EdgeMix)
        // (where it keeps them: -1 everywhere, else that many rects. None:
        // the frame's polygons share one ID, no marked pixel has a polygon of
        // another ID behind it, and the passes are the ones without the mix)
        VkRect2D mixrects[8];
        const int nummixrects = (edgemask && (GPU3D.RenderDispCnt & (1<<4)) && EdgeMix) ? (NoMixRegions ? -1 : MixRegions(mixrects, 8)) : 0;
        const bool edgemix = nummixrects != 0;
        Image& blocktex = edgemix ? EdgeBlockMixTex : EdgeBlockTex;
        if (edgemask)
        {
            // the polygon ID of every DS pixel's block, or that it holds
            // several: the edge test below runs only on the tiles of 4x4 DS
            // pixels where it changes (see 3DEdgeTileVS), no pixel of the
            // other tiles is an edge
            PassDesc bpass;
            bpass.Name = "3d-edgeblock";
            bpass.Color[0] = &blocktex;
            bpass.NumColor = 1;
            if (edgemix)
                sched.UseSampled(ColorBufferTex);
            // Only the tiles of the areas drawn below read it, each its own
            // blocks and the ring of one DS pixel around them: with parts of
            // a kept frame drawn again the blocks of those areas, one DS
            // pixel wider, are all that is written (MELONDS_VK_EDGEAREA=0:
            // every block)
            static const bool edgearea = !(getenv("MELONDS_VK_EDGEAREA") && getenv("MELONDS_VK_EDGEAREA")[0] == '0');
            const int ds = ScaleFactor > 1 ? ScaleFactor : 1;
            VkRect2D blockrects[8];
            int numblockrects = 0;
            int bx0 = 256, by0 = 192, bx1 = 0, by1 = 0;
            const bool allblocks = !edgearea || DrawAreas.size() > 8 || (ScreenW != 256 * ds) || (ScreenH != 192 * ds);
            for (size_t ai = 0; ai < DrawAreas.size() && !allblocks; ai++)
            {
                const VkRect2D& r = DrawAreas[ai];
                const int x0 = std::max(r.offset.x / ds - 1, 0), y0 = std::max(r.offset.y / ds - 1, 0);
                const int x1 = std::min((r.offset.x + (int)r.extent.width + ds - 1) / ds + 1, 256);
                const int y1 = std::min((r.offset.y + (int)r.extent.height + ds - 1) / ds + 1, 192);
                if (x0 >= x1 || y0 >= y1) continue;
                blockrects[numblockrects++] = {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}};
                bx0 = std::min(bx0, x0); by0 = std::min(by0, y0);
                bx1 = std::max(bx1, x1); by1 = std::max(by1, y1);
            }
            if (allblocks || !numblockrects)
            {
                blockrects[0] = {{0, 0}, {256, 192}};
                numblockrects = 1;
                bx0 = by0 = 0; bx1 = 256; by1 = 192;
            }
            bpass.Area = {{bx0, by0}, {(u32)(bx1 - bx0), (u32)(by1 - by0)}};
            bpass.LoadDiscard = true;
            sched.BeginPass(bpass);

            Recorder& cmd = sched.Rec();
            VkViewport vp = {0.0f, 0.0f, 256.0f, 192.0f, 0.0f, 1.0f};
            cmd.SetViewport(0, 1, &vp);

            BindClearVertices(cmd);
            // the pipeline of a piece's class (bit 0: the colour is fetched,
            // bit 1: inside the box of an outline polygon)
            const int all = nummixrects < 0 ? 1 : 0;
            auto blockpipe = [&](int c)
            {
                const int build = (c & 2) ? packed : blockbase;
                return edgemix ? EdgeBlockMixPipeline[build][(c & 1) | all] : EdgeBlockPipeline[build];
            };
            if (edgemix)
            {
                // (the colour buffer in the depth buffer's place, which the
                // block pass does not read)
                DescriptorCache::Binding mixb[2] =
                {
                    ImageBinding(ColorBufferTex.View, smp),
                    ImageBinding(attrbuf.View, smp),
                };
                VkDescriptorSet msets[2] = {sets[0], Parent.Desc.Get(TwoTexSetLayout, mixb, 2)};
                cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, FinalPassLayout, 0, 2, msets, 1, &dynoffset);
            }
            else
                cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, FinalPassLayout, 0, 2, sets, 1, &dynoffset);
            // With outline boxes or the rects of the colour fetch each block
            // is drawn once, by the build of its piece (SplitBlocks())
            const int numoutlinerects = blockbase != packed ? NumOutlineRects : 0;
            const int numfetchrects = nummixrects > 0 ? nummixrects : 0;
            BlockPieces pieces;
            bool split = numoutlinerects > 0 || numfetchrects > 0;
            for (int bi = 0; bi < numblockrects && split; bi++)
                split = SplitBlocks(blockrects[bi], mixrects, numfetchrects, OutlineRects, numoutlinerects, pieces);
            if (split)
            {
                for (int c = 0; c < 4; c++)
                {
                    if (!pieces.Num[c])
                        continue;
                    cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, blockpipe(c));
                    for (int k = 0; k < pieces.Num[c]; k++)
                    {
                        cmd.SetScissor(0, 1, &pieces.Rect[c][k]);
                        cmd.Draw(2*3, 1, 0, 0);
                    }
                }
            }
            else
            {
                // all blocks by the build outside the rects, then (pieces
                // that do not fit) the rects again on top: the fetch rects,
                // the outline boxes, the parts both cover
                auto drawwithin = [&](int c, const VkRect2D* within, int numwithin)
                {
                    cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, blockpipe(c));
                    for (int bi = 0; bi < numblockrects; bi++)
                    {
                        if (!within)
                        {
                            cmd.SetScissor(0, 1, &blockrects[bi]);
                            cmd.Draw(2*3, 1, 0, 0);
                        }
                        for (int wi = 0; wi < numwithin; wi++)
                        {
                            VkRect2D sc;
                            if (!CommonRect(blockrects[bi], within[wi], sc))
                                continue;
                            cmd.SetScissor(0, 1, &sc);
                            cmd.Draw(2*3, 1, 0, 0);
                        }
                    }
                };
                drawwithin(0, nullptr, 0);
                if (numfetchrects > 0)
                    drawwithin(1, mixrects, numfetchrects);
                if (numoutlinerects > 0)
                {
                    drawwithin(2, OutlineRects, numoutlinerects);
                    VkRect2D both[kMaxOutlineRects * 8];
                    int numboth = 0;
                    for (int oi = 0; oi < numoutlinerects; oi++)
                    {
                        for (int mi = 0; mi < numfetchrects; mi++)
                        {
                            if (CommonRect(OutlineRects[oi], mixrects[mi], both[numboth]))
                                numboth++;
                        }
                    }
                    if (numboth > 0)
                        drawwithin(3, both, numboth);
                }
            }
            sched.EndPass();
            sched.UseSampled(blocktex, edgemix ? (VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT)
                                               : VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT);
        }

        // one pass per area drawn (the whole screen unless only parts of a
        // kept frame were drawn again; all of them are drawn before, the
        // edge test reads the neighbours)
        for (const VkRect2D& area : DrawAreas)
        {
        CurArea = area;
        PassDesc pass;
        pass.Name = "3d-fogedge";
        pass.Color[0] = &ColorBufferTex;
        pass.NumColor = 1;
        pass.Area = area;
        sched.BeginPass(pass);

        Recorder& cmd = sched.Rec();
        BindClearVertices(cmd);
        SetViewportScissor();
        if (GPU3D.RenderDispCnt & (1<<5))
        {
            // edge marking

            // top alpha weight of the antialiasing step for a marked pixel
            float alphaweight = (GPU3D.RenderDispCnt & (1<<4)) ? (17.0f / 32.0f) : 1.0f;
            float blendcolor[4] = {0.0f, 0.0f, 0.0f, alphaweight};

            if (edgemask)
            {
                DescriptorCache::Binding maskb = ImageBinding(blocktex.View, smp);
                VkDescriptorSet tsets[3] = {sets[0], sets[1], Parent.Desc.Get(edgemix ? TileMixSetLayout : TileMaskSetLayout, &maskb, 1)};
                cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, edgemix ? EdgeTileMixPipeline[packed] : EdgeTilePipeline[packed]);
                cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, edgemix ? EdgeTileMixLayout : EdgeTileLayout, 0, 3, tsets, 1, &dynoffset);
                cmd.SetBlendConstants(blendcolor);
                // one instance per tile of 4x4 DS pixels (TILE in 3DEdgeTileVS)
                cmd.Draw(4, 64*48, 0, 0);
            }
            else
            {
                cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, FinalPassEdgePipeline[packed]);
                cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, FinalPassLayout, 0, 2, sets, 1, &dynoffset);
                cmd.SetBlendConstants(blendcolor);
                cmd.Draw(2*3, 1, 0, 0);
            }
        }

        // fog on the tiles of uFogTiles (limited to the areas drawn by
        // RenderFrame)
        if (FogDraw)
        {
            // fog

            const int alphaonly = (GPU3D.RenderDispCnt & (1<<6)) ? 1 : 0;
            VkPipeline pipe = FogTiles ? (WAttr ? FogTilePipelineWA[alphaonly] : FogTilePipeline[alphaonly])
                                       : (WAttr ? FinalPassFogPipelineWA[alphaonly] : FinalPassFogPipeline[alphaonly]);
            cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, FinalPassLayout, 0, 2, sets, 1, &dynoffset);

            {
                u32 c = GPU3D.RenderFogColor;
                u32 r = c & 0x1F;
                u32 g = (c >> 5) & 0x1F;
                u32 b = (c >> 10) & 0x1F;
                u32 a = (c >> 16) & 0x1F;

                float blendcolor[4] = {(float)r/31.0f, (float)g/31.0f, (float)b/31.0f, (float)a/31.0f};
                cmd.SetBlendConstants(blendcolor);
            }

            if (FogTiles) cmd.Draw(4, 64*48, 0, 0);   // one instance per tile (TILE in 3DFogTileVS)
            else          cmd.Draw(2*3, 1, 0, 0);
        }
        BoundPipeline = VK_NULL_HANDLE;
        }

        CurArea = FullArea();
        BoundPipeline = VK_NULL_HANDLE;
    }
}


// The scene thread. A frame's scene comes to it in two steps:
// - at VBlank (SpeculateScene()) it starts to PREPARE it: the polygons and
//   registers are latched and final then, and the textures a scene uses almost
//   never change before line 215, where the frame takes them. The polygon
//   build with the textures as the cache has them, the frame's config and
//   its comparison with the kept frames need no scheduler;
// - at line 215 (RenderFrame()) the emulation thread says whether what the
//   preparation assumed held and hands the scheduler over: the scene thread
//   FINISHES the scene (records and submits it from the prepared state, or
//   builds it again from the textures of line 215 when the assumption broke
//   or nothing was prepared) and gives the scheduler back.
// The emulation thread never waits for the preparation: line 215 only needs
// the texture lookups to be over (the first thing a preparation does), since
// from then on the preparation reads nothing that line 215 changes.
void VKRenderer3D::SceneThreadMain()
{
    Vulkan::RendererThreadStarted("mn-3dscene");
    std::unique_lock<std::mutex> lock(SceneMutex);
    for (;;)
    {
        SceneWake.wait(lock, [this] { return SceneQueued || SceneQuit; });
        if (!SceneQueued) break;
        const int job = SceneQueue[0];
        SceneQueued--;
        for (int i = 0; i < SceneQueued; i++)
            SceneQueue[i] = SceneQueue[i + 1];
        lock.unlock();

        const auto t0 = std::chrono::steady_clock::now();
        auto elapsed = [&t0] { return (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count(); };
        if (job == Job_Bank)
        {
            // (no scheduler call in there, nor in Job_Prepare)
            TexEnable = EarlyTexEnable;
            bool ok = !SpecAbort.load(std::memory_order_acquire) && ResolveTextures(SpecCaptureInfo, true, EarlyBank, EarlyCount);
            SceneLooks.fetch_sub(1, std::memory_order_release);
            ok = ok && BuildBank(EarlyBank, EarlyCount, &SpecAbort);
            EarlyBuilt = ok;
            const u64 us = elapsed();
            SceneCount.PrepareUs += us;
            SceneFrameUs = us;
        }
        else if (job == Job_Prepare)
        {
            SpecReady = PrepareScene(true);
            const u64 us = elapsed();
            SceneCount.PrepareUs += us;
            SceneFrameUs += us;
        }
        else if (job == Job_Between)
        {
            Parent.Sched.Lend(true);
            Parent.Sched.CountBlockedTime(false);
            DrawBetweenPairs(BetweenPending);
            Parent.Sched.CountBlockedTime(true);
            Parent.Sched.Lend(false);
        }
        else if (job == Job_Hidden)
        {
            Parent.Sched.Lend(true);
            Parent.Sched.CountBlockedTime(false);
            DynDrawHidden();
            Parent.Scene3DDone(false);
            Parent.Sched.CountBlockedTime(true);
            Parent.Sched.Lend(false);
        }
        else
        {
            Parent.Sched.Lend(true);
            Parent.Sched.CountBlockedTime(false);
            const u32 before = ScenesRecorded, beforeWhole = ScenesWhole;
            if (SpecReady && SceneValid)
                SceneCount.Prepared++;
            else
            {
                // as if nothing had been prepared (the comparisons it
                // counted are made again)
                if (SceneKickedJob)
                {
                    ReuseCount.Inputs = SpecCounts[0];
                    ReuseCount.Textures = SpecCounts[1];
                    ReuseCount.Geometry = SpecCounts[2];
                }
                TexEnable = !!(GPU3D.RenderDispCnt & (1<<0));
                if (GPU3D.RenderNumPolygons)
                    ResolveTextures(SceneCaptureInfo, false, nullptr, 0);
                PrepareScene(false);
                SceneFrameUs = 0;
            }
            SpecReady = false;
            RecordPrepared();
            SceneSubmit(ScenesRecorded != before, ScenesWhole != beforeWhole);
            Parent.Sched.CountBlockedTime(true);
            Parent.Sched.Lend(false);
            const u64 us = elapsed();
            SceneCount.JobUs += us;
            // what this scene would have cost the emulation thread
            SceneCostUs[SceneParity].store(SceneFrameUs + us, std::memory_order_relaxed);
        }

        lock.lock();
        if (job == Job_Finish || job == Job_Hidden || job == Job_Between)
            SceneLent.store(false, std::memory_order_release);
        if (!SceneQueued)
        {
            SceneBusy.store(false, std::memory_order_release);
            SceneDone.notify_all();
        }
    }
}

void VKRenderer3D::JoinSceneSlow()
{
    const auto t0 = ReuseStats ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    {
        std::unique_lock<std::mutex> lock(SceneMutex);
        SceneDone.wait(lock, [this] { return !SceneBusy.load(std::memory_order_acquire); });
    }
    if (ReuseStats)
    {
        SceneCount.Waits++;
        SceneCount.WaitUs += (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    }
}

// The scene thread takes work off the emulation thread, but while it runs
// the emulation thread is slower (the cores share their last cache level and
// the memory bus: about a tenth where it was measured). A game whose frames
// fit the display period gains nothing from a shorter frame and would pay
// for that with a longer way from its input to the panel, so its scenes
// stay on the emulation thread, in the part of the frame behind VBlank that
// costs it nothing. The scene thread is for frames that do not fit: what a
// frame costs the emulation thread with the scene on it (the frame as
// measured from line 0 to line 262, plus what the scene thread spent on its
// scene when it had it), averaged over the last frames, against the period.
void VKRenderer3D::FrameStarted()
{
    if (SceneMode == Scene_Auto)
        FrameT0 = std::chrono::steady_clock::now();
}

void VKRenderer3D::FrameEnded()
{
    if (SceneMode != Scene_Auto)
        return;
    // (the scene thread is done with the frame: JoinSched() ran)
    s64 us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - FrameT0).count();
    if (SceneHandedOver)
        us += (s64)SceneCostUs[SceneParity].load(std::memory_order_relaxed);
    // (a frame held up for long, a savestate or a pause in it: not a cost)
    us = std::min<s64>(us, 2 * kFramePeriodUs);
    FrameLoadUs += (us - FrameLoadUs) / 16;
    // the heaviest frame of late, fading by 1/128 per frame: a game whose
    // frames take turns (Golden Sun's fly-over repeats five, 12 to 20 ms)
    // fits the period on average and still loses the vblank behind every
    // heavy one, so the heavy frames count on their own
    FramePeakUs = std::max(us, FramePeakUs - FramePeakUs / 128);
    static const bool peakRule = !(getenv("MELONDS_VK_ASYNC3D_PEAK") && getenv("MELONDS_VK_ASYNC3D_PEAK")[0] == '0');
    const s64 peak = peakRule ? FramePeakUs : 0;
    if (!SceneAsync && (FrameLoadUs > kFramePeriodUs * 95 / 100 || peak > kFramePeriodUs * 104 / 100))
        SceneAsync = true;
    else if (SceneAsync && FrameLoadUs < kFramePeriodUs * 89 / 100 && peak < kFramePeriodUs * 94 / 100)
        SceneAsync = false;
}

void VKRenderer3D::PushSceneJob(int job)
{
    if (!SceneThread.joinable())
        SceneThread = std::thread([this] { SceneThreadMain(); });
    {
        std::lock_guard<std::mutex> lock(SceneMutex);
        assert(SceneQueued < (int)(sizeof(SceneQueue) / sizeof(SceneQueue[0])));
        SceneQueue[SceneQueued++] = job;
        SceneBusy.store(true, std::memory_order_release);
        if (job == Job_Finish || job == Job_Hidden || job == Job_Between)
            SceneLent.store(true, std::memory_order_release);
    }
    SceneWake.notify_one();
}

// The geometry engine ran the frame's swap command: it stops until VBlank,
// so the polygons and vertices of the frame's scene are final from here on
// (lines before VBlank, 70 to 95 of them on the Golden Sun title). The part
// of the build that reads them, the walk over the polygon bank that sets
// every polygon up and writes its vertices, starts now on the scene thread,
// with the textures as the cache has them and the texture enable bit as it
// is. VBlank (SpeculateScene()) checks that the latched scene is this one
// and goes on from it.
void VKRenderer3D::PolygonsFinal(Polygon* bank, u32 num, u32 dispcnt)
{
    // (nor for a scene line 215 will most likely pass over, see SpeculateScene())
    if (!SceneAsync || !SceneSpec || !SceneEarly || Parent.SceneSkipLikely())
        return;
    // (its VBlank must be this frame's: no job of the scene thread outlives
    // the frame; and only an idle scene thread)
    if (GPU.VCount >= 192 || SceneBusy.load(std::memory_order_acquire))
        return;
    if (num < SceneAsyncMin || num > 2048 || SortedBuild || (dispcnt & (1<<14)))
        return;

    EarlyBank = bank;
    EarlyCount = num;
    EarlyTexEnable = (dispcnt & (1<<0)) != 0;
    GPU.GetCaptureInfo_Texture(SpecCaptureInfo);
    SpecErased = Texcache.Erased;
    SpecTexChanges = TexLoader.ChangeCount();
    SpecAbort.store(false, std::memory_order_release);
    EarlyBuilt = false;
    EarlyKicked = true;
    SceneCount.Early++;
    SceneLooks.fetch_add(1, std::memory_order_release);
    PushSceneJob(Job_Bank);
}

// At VBlank the polygons and registers of the frame's scene are latched; the
// textures are taken at line 215. Almost always no texture the scene uses
// changes in between, so the part of the scene that needs no scheduler (the
// polygon build with the textures as the cache has them, the frame's config
// and its comparison with the kept frames) is done on the scene thread while
// this thread goes through its VBlank work and the lines up to 215.
void VKRenderer3D::SpeculateScene()
{
    SceneHandedOver = false;
    // (a scene line 215 will pass over, see VKRenderer::SetFrameShown(): the
    // decision there is the same unless a capture gets armed in between)
    if (Parent.SceneSkipLikely()) [[unlikely]]
    {
        DropSpeculation();
        SceneFrameUs = 0;
        return;
    }
    if (!SceneAsync)
        return;
    const bool early = EarlyKicked;
    EarlyKicked = false;
    if (!early)
        DropSpeculation();
    SpecReady = false;
    SceneKicked = false;
    if (!early)
        SceneFrameUs = 0;
    // (a frame that is not drawn again, a scene too small to hand over, a
    // clear bitmap whose images are written at line 215)
    if (!SceneSpec || SceneIdentical() || GPU3D.RenderNumPolygons < SceneAsyncMin || (GPU3D.RenderDispCnt & (1<<14)))
    {
        DropSpeculation();
        return;
    }

    // the bank walk started at the swap command is this scene's
    SpecUseBank = early && !SortedBuild && GPU3D.RenderNumPolygons == EarlyCount &&
                  (u32)(GPU3D.RenderPolygonRAM[0] - EarlyBank) < EarlyCount &&
                  ((GPU3D.RenderDispCnt & (1<<0)) != 0) == EarlyTexEnable;
    if (!SpecUseBank)
    {
        // the scene is prepared from its start: the textures as of now
        if (early)
            DropSpeculation();
        GPU.GetCaptureInfo_Texture(SpecCaptureInfo);
        SpecErased = Texcache.Erased;
        SpecTexChanges = TexLoader.ChangeCount();
        SpecAbort.store(false, std::memory_order_release);
        SceneLooks.fetch_add(1, std::memory_order_release);
    }
    SpecNumPolys = GPU3D.RenderNumPolygons;
    SpecFirst = GPU3D.RenderPolygonRAM[0];
    SpecCounts[0] = ReuseCount.Inputs;
    SpecCounts[1] = ReuseCount.Textures;
    SpecCounts[2] = ReuseCount.Geometry;
    SceneKicked = true;
    SceneCount.Prepares++;
    PushSceneJob(Job_Prepare);
}

void VKRenderer3D::DropSpeculation()
{
    if (SceneBusy.load(std::memory_order_acquire))
    {
        SpecAbort.store(true, std::memory_order_release);
        JoinSceneSlow();
    }
    SpecReady = false;
    SceneKicked = false;
    EarlyKicked = false;
}

void VKRenderer3D::StopSceneThread()
{
    if (!SceneThread.joinable()) return;
    DropSpeculation();
    {
        std::lock_guard<std::mutex> lock(SceneMutex);
        SceneQuit = true;
    }
    SceneWake.notify_one();
    SceneThread.join();
    SceneQuit = false;
}

// The texture cache brought up to date for the scene latched at the last
// VBlank (RenderFrame(), SkipScene()); true when a texture changed
bool VKRenderer3D::UpdateTextures(u8& clrBitmapDirty)
{
    // kept scenes: the layers the cache frees from here on wait while a
    // scene older than the one about to be built is kept, the others can
    // be written again
    if (KeptLive || Texcache.HoldTag) [[unlikely]]
    {
        u64 oldest = ~(u64)0;
        for (const KeptScene& k : KeptScenes)
            if (k.Refs > 0)
                oldest = std::min(oldest, k.Seq);
        Texcache.ReleaseHeld(oldest);
        Texcache.HoldTag = KeptLive ? SceneSeq + 1 : 0;
    }
    return Texcache.Update(clrBitmapDirty);
}

// the dynamic resolution's count of frames, once per RenderFrame()
void VKRenderer3D::DynFrameCounts()
{
    if (DynCaptureHold > 0)
        DynCaptureHold--;
    if (DynSinceLow < (1 << 20))
        DynSinceLow++;
    if (DynNeedLeft > 0)
        DynNeedLeft--;
    if (DynQuiet > 0)
        DynQuiet--;
    if (DynLoadLeft > 0)
        DynLoadLeft--;
    if (DynStarveHold > 0)
        DynStarveHold--;
    // (the deep step's time does not count for the lower scale's late try;
    // each deep level's for its own)
    const int atlevel = DynSetOf(ScaleFactor);
    const bool atdeep = atlevel >= 2;
    if (DynTryArmed && !atdeep)
        DynTryLate++;
    if (DynTryWatch > 0 && --DynTryWatch == 0)
        DynTryLasted();
    if (atdeep)
        DynDeepAt[atlevel].Late++;
    for (int p = 2; p < DynLevels; p++)
        if (DynDeepAt[p].Watch > 0 && --DynDeepAt[p].Watch == 0)
            DynDeepLasted(p);
    if (DynAheadOff > 0)
        DynAheadOff--;
    // (both screens faded out all the way: a cut, see DynCutDown())
    const auto faded = [](u16 v) { return ((v >> 14) == 1 || (v >> 14) == 2) && (v & 0x1F) >= 15; };
    if (faded(Parent.LiveGPU.MasterBrightnessA) && faded(Parent.LiveGPU.MasterBrightnessB))
        DynFadedFrame = ReuseCount.Frames;
}

void VKRenderer3D::SkipScene()
{
    // what RenderFrame() does before it draws, without the draw: the kept
    // captures that need it settled, the scene thread's preparation
    // dropped, the texture cache made what the scene's draw would see
    if (Parent.CapKeptCount) [[unlikely]]
        Parent.SettleBeforeScene();
    DropSpeculation();
    u8 clrBitmapDirty = 0;
    UpdateTextures(clrBitmapDirty);
    // (converted once the clear bitmap is drawn with, as RenderFrame() does)
    ClearBitmapDirty |= clrBitmapDirty;
    GPU.GetCaptureInfo_Texture(SkipCaptureInfo);
    SkipPending = true;
    SceneStale = true;
}

void VKRenderer3D::SkippedSceneAtLineZero(bool capture, bool shown, u64 frame)
{
    if (!SkipPending) [[likely]]
        return;
    if (capture)
        LateCaptureAt = frame;
    if (capture || shown)
        DrawSkippedScene();
    SkipPending = false;
}

void VKRenderer3D::DrawSkippedScene()
{
    SkipPending = false;
    LateCount++;
    LateDraw = true;
    RenderFrame();
    LateDraw = false;
}

// The fast forward's scale (see SetFastForwardScale()): 2x, or the
// renderer's own when that is 2x or 1x; the full scale while the 2x images
// are still being made. 2x is the last level of every scale's chain from 3x
// on (DynChainNext()), so it is reached from any scale in one move
int VKRenderer3D::FfScale()
{
    // (nor while a capture frame held the full scale lately, as the rules
    // hold it (DynCaptureHold): a game that captures in its frames would
    // have every scene drawn at 2x and again at the full scale)
    if (!DynRes || FullScale <= 2 || DynCaptureHold > 0)
        return FullScale;
    const int set = DynSetOf(2);
    if (set <= 0)
        return FullScale;
    if (!DynSetDone(set))
        DynWantSet(set);
    return DynSetMade(set) ? 2 : FullScale;
}

// the next scene's scale while the fast forward runs: instead of the rules
// (DynAfterScene()), where a scene went to the GPU
void VKRenderer3D::FfBuildScale()
{
    const int to = FfScale();
    if (to != ScaleFactor)
        BuildAt(to);
}

void VKRenderer3D::SetFastForwardScale(bool on)
{
    if (on == FfScaleOn || !DynRes)
    {
        FfScaleOn = on && DynRes;
        return;
    }
    FfScaleOn = on;
    // (between frames: no scene is being prepared, the scheduler is free)
    DropSpeculation();
    if (on)
    {
        // straight to 2x, from the next scene on (a frame that captures still
        // gets the full scale its bytes need, RequireFullScale())
        FfBuildScale();
        return;
    }
    // Ended: back to the full scale at once with the rules' records clean,
    // as behind a state load (DynBackToFull(); the samples taken in the
    // stretch are dropped too); the rules decide from there. The scene
    // latched for the next frame was drawn at the fast forward's scale or
    // not at all: the next frame's line 0 draws it at the full scale, from
    // the polygons and the textures of its line 215 (SkippedSceneAtLineZero())
    {
        std::lock_guard<std::mutex> lock(DynClockMutex);
        for (DynSample& sm : DynSamples)
            sm.Read = true;
    }
    DynBackToFull(false);
    if (!SkipPending)
        memcpy(SkipCaptureInfo, LastCaptureInfo, sizeof(SkipCaptureInfo));
    SkipPending = true;
    SceneStale = true;
}

void VKRenderer3D::RenderFrame()
{
    // (a scene passed over at the line 215 before is obsolete now)
    if (!LateDraw)
        SkipPending = false;
    // (captures kept from lower scale frames: see VKRenderer::SettleBeforeScene())
    if (Parent.CapKeptCount) [[unlikely]]
        Parent.SettleBeforeScene();

    // a scene being prepared reads the texture cache in its first step only:
    // that step is over before the cache is brought up to date here
    bool kicked = SceneKicked;
    SceneKicked = false;
    if (kicked)
    {
        if (SceneLooks.load(std::memory_order_acquire) != 0)
        {
            // (the scene thread woke late: a short wait, then without it)
            const auto t0 = std::chrono::steady_clock::now();
            while (SceneLooks.load(std::memory_order_acquire) != 0 &&
                   std::chrono::steady_clock::now() - t0 < std::chrono::microseconds(300))
            {
#if defined(__aarch64__)
                __asm__ __volatile__("yield");
#endif
            }
            if (SceneLooks.load(std::memory_order_acquire) != 0)
            {
                DropSpeculation();
                kicked = false;
            }
        }
    }
    else
        DropSpeculation();

    u8 clrBitmapDirty = 0;
    ReuseCount.Frames++;
    if (ReuseStats && (ReuseCount.Frames % 600) == 0)
        LogReuseStats();
    // (the scene SkipScene() passed over: the texture cache was brought up
    // to date at its line 215 and stays as it was then)
    const bool texchanged = LateDraw ? true : UpdateTextures(clrBitmapDirty);
    // (the fast forward's frames are nothing to the rules, see
    // SetFastForwardScale(); the capture frames' hold runs out as always)
    if (!FfScaleOn)
        DynFrameCounts();
    else if (DynCaptureHold > 0)
        DynCaptureHold--;
    // a frame the game did not draw again is not looked at, so a scene left
    // on show at the lower scale would stay: once the game has not drawn
    // for kDynStill frames in a row (more than the frames a game running at
    // 30 or 20 leaves between two scenes) it is drawn once more at the full
    // scale (the picture stands still, nothing else is queued) and put on
    // show by the next such frame
    if (DynRes && !FfScaleOn) [[unlikely]]
    {
        if (texchanged || !SceneIdentical())
            DynIdentRun = 0;
        else if (DynHidden)
        {
            // the scene drawn again at the full scale (below, or
            // DynDrawHidden() behind a cheap scene; at the lower scale
            // behind a try from the deep step) goes on show
            DropSpeculation();
            ImagesAt(DynHiddenScale);
            DynHidden = false;
            ReuseCount.NoFlush++;
            Parent.Scene3DDone(false);
            return;
        }
        else if (DynUpPending ||
                 (++DynIdentRun >= kDynStill && ImageScale != FullScale && !DynAlwaysLow))
        {
            // the way up waits for this frame (DynAfterScene()), or the game
            // stopped drawing with the lower scale on show
            DropSpeculation();
            if (!DynUpPending)
                DynCount.StillRedraw++;
            ReuseCount.NoFlush++;
            // (the scene thread submits it, see Job_Hidden)
            PushSceneJob(Job_Hidden);
            return;
        }
    }
    if (!texchanged && SceneIdentical())
    {
        DropSpeculation();
        ReuseCount.NoFlush++;
        Parent.Scene3DDone(false);
        return;
    }
    SceneSeq++;
    // (the colour buffer gets the latched scene from here)
    SceneStale = false;

    Scheduler& sched = Parent.Sched;

    // figure out which chunks of texture memory contain display captures
    // (a scene SkipScene() passed over: as they were at its line 215)
    int captureinfo[16];
    if (LateDraw)
        memcpy(captureinfo, SkipCaptureInfo, sizeof(captureinfo));
    else
        GPU.GetCaptureInfo_Texture(captureinfo);

    // if we're using a clear bitmap, set that up
    ClearBitmapDirty |= clrBitmapDirty;
    SceneClearBitmapWritten = (GPU3D.RenderDispCnt & (1<<14)) && ClearBitmapDirty;
    memcpy(LastCaptureInfo, captureinfo, sizeof(LastCaptureInfo));
    // (the parked sets' kept frames were drawn with the clear bitmap as it was)
    if (SceneClearBitmapWritten)
        for (ScaleSet& set : Spare)
            set.Kept[0].Valid = set.Kept[1].Valid = false;
    if (GPU3D.RenderDispCnt & (1<<14))
    {
        if (ClearBitmapDirty & (1<<0))
        {
            u16* vram = (u16*)&GPU.VRAMFlat_Texture[0x40000];
            for (int i = 0; i < 256*256; i++)
            {
                u16 color = vram[i];
                u32 r = (color << 1) & 0x3E; if (r) r++;
                u32 g = (color >> 4) & 0x3E; if (g) g++;
                u32 b = (color >> 9) & 0x3E; if (b) b++;
                u32 a = (color & 0x8000) ? 31 : 0;

                ClearBitmap[0][i] = r | (g << 8) | (b << 16) | (a << 24);
            }

            sched.Upload(ClearBitmapTex[0], 0, 0, 0, 256, 256, ClearBitmap[0], 4);
        }

        if (ClearBitmapDirty & (1<<1))
        {
            u16* vram = (u16*)&GPU.VRAMFlat_Texture[0x60000];
            for (int i = 0; i < 256*256; i++)
            {
                u16 val = vram[i];
                u32 depth = ((val & 0x7FFF) * 0x200) + 0x1FF;
                u32 fog = (val & 0x8000) << 9;

                ClearBitmap[1][i] = depth | fog;
            }

            sched.Upload(ClearBitmapTex[1], 0, 0, 0, 256, 256, ClearBitmap[1], 4);
        }

        ClearBitmapDirty = 0;
    }

    // A big scene goes to the scene thread from here: everything it needs
    // is final and stays as it is until the next VBlank (the latched
    // registers and tables, the frame's polygon and vertex RAM, the texture
    // memory as the cache sees it). The scene thread owns the scheduler until
    // the scene is submitted; the first renderer call that needs the
    // scheduler waits (JoinSched(), line 262 at the latest, so nothing
    // outside the frame meets it), and the commands are the ones this
    // thread would have recorded, in the same order.
    //
    // What a scene prepared since VBlank assumed still holds when the
    // texture cache dropped no texture and made none since (every texture it
    // looked up is the one a lookup returns now, with the same texels), the
    // captures map to the texture memory as they did and the scene is the
    // one latched at that VBlank: it is then exactly what a build at this
    // line produces. Otherwise the scene thread builds it again.
    // (a scene SkipScene() passed over is drawn here, at the line 0 that needs it)
    if (SceneAsync && GPU3D.RenderNumPolygons >= SceneAsyncMin && !LateDraw)
    {
        const bool valid = kicked && SceneBusyOrReady() &&
                           Texcache.Erased == SpecErased && TexLoader.ChangeCount() == SpecTexChanges &&
                           !(GPU3D.RenderDispCnt & (1<<14)) && GPU3D.RenderNumPolygons == SpecNumPolys &&
                           GPU3D.RenderPolygonRAM[0] == SpecFirst &&
                           memcmp(captureinfo, SpecCaptureInfo, sizeof(SpecCaptureInfo)) == 0;
        if (!valid)
            SpecAbort.store(true, std::memory_order_release);
        memcpy(SceneCaptureInfo, captureinfo, sizeof(SceneCaptureInfo));
        SceneStart = Parent.Sched.CurrentTick();
        SceneCount.Jobs++;
        SceneHandedOver = true;
        SceneParity = (int)(ReuseCount.Frames & 1);
        {
            std::lock_guard<std::mutex> lock(SceneMutex);
            SceneValid = valid;
            SceneKickedJob = kicked;
        }
        PushSceneJob(Job_Finish);
        return;
    }
    DropSpeculation();

    TexEnable = !!(GPU3D.RenderDispCnt & (1<<0));

    // the textures first: building the polygons reads them, and new ones are
    // uploaded, which cannot happen inside the pass
    if (GPU3D.RenderNumPolygons)
        ResolveTextures(captureinfo, false, nullptr, 0);

    const u32 before = ScenesRecorded, beforeWhole = ScenesWhole;
    BuildScene();
    SceneSubmit(ScenesRecorded != before, ScenesWhole != beforeWhole);
    if (BetweenJobWanted) [[unlikely]]
    {
        BetweenJobWanted = false;
        PushSceneJob(Job_Between);
    }

    if (DynHiddenWanted) [[unlikely]]
    {
        DynHiddenWanted = false;
        PushSceneJob(Job_Hidden);
    }
}

void VKRenderer3D::BuildScene()
{
    PrepareScene(false);
    RecordPrepared();
}

// The part of a scene that records nothing. spec: without the scheduler and
// with the textures as the cache has them; false when the scene needs
// either (a texture to decode, an image to create)
bool VKRenderer3D::PrepareScene(bool spec)
{
    if (!spec)
        SyncImageSet();
    TexEnable = !!(GPU3D.RenderDispCnt & (1<<0));
    BankReady = false;
    if (spec && SpecUseBank)
    {
        // the bank walk was made from the swap command on (its texture
        // lookups too)
        if (!EarlyBuilt || SpecAbort.load(std::memory_order_acquire))
            return false;
        BankReady = true;
    }
    else if (spec)
    {
        const bool found = !SpecAbort.load(std::memory_order_acquire) && ResolveTextures(SpecCaptureInfo, true, nullptr, 0);
        // line 215 may bring the texture cache up to date from here on
        SceneLooks.fetch_sub(1, std::memory_order_release);
        if (!found)
            return false;
    }

    // the whole frame is W- or Z-buffered (UseRenderShader); fog reads the
    // depth as 24 bit integer values, so fogged frames keep GL's depth
    // unless the attribute buffer carries it (WAttr: fog without edge
    // marking, whose pass needs the polygon IDs there). No vertex depth
    // may rule the reversed depth out (checked while the polygons are built
    // below: keep GL's depth then)
    FogOn = (GPU3D.RenderDispCnt & (1<<7)) != 0;
    if (FogOn && !NoFogUnused && !(GPU3D.RenderClearAttr1 & (1<<15)) && !(GPU3D.RenderDispCnt & (1<<14)))
    {
        // the fog flag of a pixel is set only by the clear plane (bit 15 of
        // the clear attributes, per texel with the clear bitmap) and by
        // opaque pixels of polygons with the fog bit (translucent pixels can
        // only clear it): without either, no pixel is fogged
        bool flagged = false;
        for (u32 i = 0; i < GPU3D.RenderNumPolygons && !flagged; i++)
            flagged = (GPU3D.RenderPolygonRAM[i]->Attr & (1<<15)) != 0;
        FogOn = flagged;
    }
    FogDraw = FogOn;
    if (GPU3D.RenderDispCnt & (1<<5))
        FogOn = (GPU3D.RenderDispCnt & (1<<7)) != 0;
    const bool fogframe = FogOn;
    // A frame with edge marking whose fog bit is on while nothing in it can
    // carry the fog flag (Golden Sun indoors: bit 7 always, no polygon with
    // fog) writes the fog flag nowhere and the fog pass does not run, so its
    // attribute buffer can be the one byte form of the frames without fog:
    // the polygon ID and the opaque flag are all the edge pass reads. The
    // block pass of the edge marking then reads a quarter of the bytes (1.9
    // -> 0.75 ms at 4x on the RG DS) and the polygons write one byte for
    // four. The depth mode stays the one of a fogged frame (fogframe above).
    // MELONDS_VK_ATTR1=0: the four byte form whenever bit 7 is set
    if ((GPU3D.RenderDispCnt & (1<<5)) && !FogDraw && !NoAttr1)
        FogOn = false;
    WAttr = fogframe && !(GPU3D.RenderDispCnt & (1<<5)) && !NoWAttr;
    DepthRev = GPU3D.RenderNumPolygons && GPU3D.RenderPolygonRAM[0]->WBuffer &&
               (WDepthFormat != VK_FORMAT_UNDEFINED) && (!fogframe || WAttr);
    if (DepthRev && !DepthBufferWTex)
    {
        if (spec)
            return false;
        if (!EnsureWDepth(false))
            DepthRev = false;
    }

    if (GPU3D.RenderNumPolygons)
    {
        if (!BuildPolygons())
            DepthRev = false;
    }
    OutlineResolve();
    if (spec && SpecAbort.load(std::memory_order_acquire))
        return false;
    WAttr = WAttr && DepthRev;

    CurShaderID = -1;
    BoundPipeline = VK_NULL_HANDLE;
    // the attribute buffer is only read by the fog/edge pass of this frame:
    // without fog and edge marking the polygons do not write it
    AttrWritten = (GPU3D.RenderDispCnt & (1<<5)) || FogOn;
    ColorOnly = !AttrWritten && !NoColorOnly;
    // edge marking without fog only reads the polygon ID and the opaque flag:
    // the one byte attribute buffer holds them
    PackedAttr = (GPU3D.RenderDispCnt & (1<<5)) && !FogOn && !WAttr && !NoPackedAttr && AttrIDTex;

    ShaderConfig.uScreenSize[0] = ScreenW;
    ShaderConfig.uScreenSize[1] = ScreenH;
    ShaderConfig.uDispCnt = GPU3D.RenderDispCnt;
    // (edge marking: the attribute buffer is written, in the ID form)
    OutlineKey = OutlineMask & (((GPU3D.RenderDispCnt >> 5) & 1u) << 21);
    ShaderConfig.uScale = ScaleFactor;
    ShaderConfig.uClearPolyID = (GPU3D.RenderClearAttr1 >> 24) & 0x3F;
    // same window depth the clear pass writes
    {
        u32 cz = ((GPU3D.RenderClearAttr2 & 0x7FFF) * 0x200) + 0x1FF;
        ShaderConfig.uClearDepth = DepthRev ? (1.0f / (float)cz) : ((float)cz / 16777216.0f);
        ShaderConfig.uDepthRev = DepthRev ? 1 : 0;
    }
    ShaderConfig.uClearAlpha = (float)((GPU3D.RenderClearAttr1 >> 16) & 0x1F) / 31.0f;
    ShaderConfig.uClearBitmap = (GPU3D.RenderDispCnt & (1<<14)) ? 1 : 0;
    {
        // the clear colour as 6-bit values, like the software renderer
        u32 r = (GPU3D.RenderClearAttr1 << 1) & 0x3E; if (r) r++;
        u32 g = (GPU3D.RenderClearAttr1 >> 4) & 0x3E; if (g) g++;
        u32 b = (GPU3D.RenderClearAttr1 >> 9) & 0x3E; if (b) b++;
        ShaderConfig.uClearColor[0] = (float)r;
        ShaderConfig.uClearColor[1] = (float)g;
        ShaderConfig.uClearColor[2] = (float)b;
        ShaderConfig.uClearColor[3] = 0.0f;
    }

    for (int i = 0; i < 32; i++)
    {
        u16 c = GPU3D.RenderToonTable[i];
        u32 r = c & 0x1F;
        u32 g = (c >> 5) & 0x1F;
        u32 b = (c >> 10) & 0x1F;

        ShaderConfig.uToonColors[i][0] = (float)r / 31.0;
        ShaderConfig.uToonColors[i][1] = (float)g / 31.0;
        ShaderConfig.uToonColors[i][2] = (float)b / 31.0;
    }

    for (int i = 0; i < 8; i++)
    {
        u16 c = GPU3D.RenderEdgeTable[i];
        u32 r = c & 0x1F;
        u32 g = (c >> 5) & 0x1F;
        u32 b = (c >> 10) & 0x1F;

        // the software renderer expands edge colours to 6 bits as
        // (c << 1) + 1, zero staying zero
        ShaderConfig.uEdgeColors[i][0] = (float)(r ? ((r << 1) + 1) : 0) / 63.0;
        ShaderConfig.uEdgeColors[i][1] = (float)(g ? ((g << 1) + 1) : 0) / 63.0;
        ShaderConfig.uEdgeColors[i][2] = (float)(b ? ((b << 1) + 1) : 0) / 63.0;
    }

    {
        u32 c = GPU3D.RenderFogColor;
        u32 r = c & 0x1F;
        u32 g = (c >> 5) & 0x1F;
        u32 b = (c >> 10) & 0x1F;
        u32 a = (c >> 16) & 0x1F;

        ShaderConfig.uFogColor[0] = (float)r / 31.0;
        ShaderConfig.uFogColor[1] = (float)g / 31.0;
        ShaderConfig.uFogColor[2] = (float)b / 31.0;
        ShaderConfig.uFogColor[3] = (float)a / 31.0;
    }

    for (int i = 0; i < 34; i++)
    {
        u8 d = GPU3D.RenderFogDensityTable[i];
        ShaderConfig.uFogDensity[i][0] = (float)d / 127.0;
    }

    ShaderConfig.uFogOffset = GPU3D.RenderFogOffset;
    ShaderConfig.uFogShift = GPU3D.RenderFogShift;
    SetFogTiles();

    // (the clear bitmap of a prepared scene is never written: no such scene
    // is prepared)
    if (ReuseMode != Reuse_Off && !PlanCompare(spec, !spec && SceneClearBitmapWritten))
        return false;
    return true;
}

void VKRenderer3D::RecordPrepared()
{
    // the images of the scene's scale (see DynRes), then the scene, then
    // the scale of the next one
    if (DynRes && !FfScaleOn && (DynEarlyDown() || DynCutDown())) [[unlikely]]
    {
        // (as DynDrawHidden() builds the scene on show a second time)
        if (GPU3D.RenderNumPolygons)
            ResolveTextures(LastCaptureInfo, false, nullptr, 0);
        PrepareScene(false);
    }
    if (KeepWanted || SnapWanted) [[unlikely]]
        NoteSceneTextures();
    SyncImageSet();
    DynHidden = false;
    LastPlan = Plan_Render;
    RecordPreparedScene();
    if (KeepWanted) [[unlikely]]
        NoteScenePicture();
    // (the motion smoothing's scenes drawn between the frames, on this thread right after the scene;
    // once a scene: the scene on show drawn again at the full scale is no new one)
    if (BetweenAuto.load(std::memory_order_relaxed) && BetweenSnapSeq != SceneSeq) [[unlikely]]
    {
        BetweenSnapSeq = SceneSeq;
        DrawBetweenAuto();
    }
    // (the fast forward's scale instead of the rules, see SetFastForwardScale())
    if (FfScaleOn) [[unlikely]]
        FfBuildScale();
    else if (DynRes && DynAfterScene())
    {
        // (always on the scene thread: the emulation thread has the next
        // frame to start, and the frame planner counts on that)
        if (SceneThread.joinable() && std::this_thread::get_id() == SceneThread.get_id())
            DynDrawHidden();
        else
            DynHiddenWanted = true;
    }
}

// The way back up, spread over frames. A scene at the full scale has to be
// drawn whole once (its kept frames are old: 12 ms of GPU for Golden Sun's
// upper floor), and the frame that shows it draws its whole output again.
// Both in one frame is the load of a walking frame at the full scale, in a
// stretch the frame planner has planned by the lighter frames of the lower
// scale; and behind a scene that drew a quarter of the screen (8 ms at the
// lower scale in that room) the whole draw ran into the next frame's output
// and cost its vblank. So the scene on show is drawn a second time here,
// whole, into the full scale set, in a frame that queues nothing else (see
// DynAfterScene()), and the lower scale's picture stays on show; the next
// scene is built at the full scale, finds this one kept, draws little and
// goes on show (RecordPrepared()), or the next frame the game does not draw
// puts it on show (RenderFrame()).
// The caller (the scene thread, as for a scene handed over at line 215) has
// the scheduler
void VKRenderer3D::DynDrawHidden()
{
    // (the way up decided, or the game stopped drawing with a lower scale
    // on show: one step up, see the deep step)
    const int to = DynUpPending && DynUpTo ? DynUpTo : DynStepUp(ImageScale);
    const int shown = ImageScale;
    DynUpPending = false;
    const bool trying = DynTryGo || DynDeepGo;
    BuildAt(to);
    DynWentUpTo(to, trying);
    DynCheapRun = DynKeptRun = 0;
    DynDearRun = 0;
    DynFreeRun = DynStandRun = 0;
    // (the submission that carries this pass is no sample of a scene)
    DynScenePending = false;
    DynCount.Up++;
    TexEnable = !!(GPU3D.RenderDispCnt & (1<<0));
    SceneClearBitmapWritten = false;
    if (GPU3D.RenderNumPolygons)
        ResolveTextures(LastCaptureInfo, false, nullptr, 0);
    PrepareScene(false);
    LastPlan = Plan_Render;
    // Not a scene for the frame planner, and neither is the frame that puts
    // it on show: no frame waits for this pass, the frames around it compose
    // little, and the stretch has time to spare (it is why the scale goes
    // up). Counted as scenes, the planner took the frame behind for a second
    // heavy frame in a row, with a scene's queue ahead of it, and aimed it a
    // vblank later (RG DS, Golden Sun stopping: 5 of 14 and 7 of 17 returns
    // lost one that way)
    const u32 scenes = ScenesRecorded;
    RecordPreparedScene();
    ScenesRecorded = scenes;
    ImagesAt(shown);
    DynHidden = true;
    DynHiddenScale = to;
    DynFresh = 2;
}

void VKRenderer3D::RecordPreparedScene()
{
    Scheduler& sched = Parent.Sched;
    const bool clearbitmapwritten = SceneClearBitmapWritten;

    // the same inputs as a kept frame: its output is still in its colour
    // buffer. Or only some polygons differ: their tiles are drawn again (the
    // check mode draws the whole frame after that and compares)
    CurArea = PassArea = FullArea();
    DrawAreas.assign(1, CurArea);
    // (the output as the frame before left it)
    const VkImage previmg = ColorBufferTex.Img;
    const u64 prevserial = ColorBufferTex.Serial;
    const int plan = ReuseMode != Reuse_Off ? PlanDecide(clearbitmapwritten) : (int)Plan_Render;
    LastPlan = plan;
    // the output went over to the other set: how it differs from the image
    // shown last (a step across the two, see OutputStep)
    u64 crossrows[48];
    bool crossok = false;
    if (ColorBufferTex.Img != previmg && !NoKeepSwap && ReuseMode == Reuse_On && plan != Plan_Render && CrossRowsValid)
    {
        memcpy(crossrows, PlanRows0, sizeof(crossrows));
        crossok = true;
    }
    auto crossStep = [&]()
    {
        OutputStep& st = OutputSteps[OutputStepNext];
        OutputStepNext = (OutputStepNext + 1) % (int)(sizeof(OutputSteps) / sizeof(OutputSteps[0]));
        st.Img = ColorBufferTex.Img;
        st.From = previmg;
        st.Before = prevserial;
        st.After = ColorBufferTex.Serial;
        memcpy(st.Rows, crossrows, sizeof(st.Rows));
    };
    if (plan == Plan_Reuse && ReuseMode == Reuse_On)
    {
        if (crossok)
            crossStep();
        return;
    }
    // (the plan chose the images: the colour buffer the passes below write)
    const VkImage stepimg = ColorBufferTex.Img;
    const u64 stepfrom = ColorBufferTex.Serial;
    // a scene the GPU really draws, whole or in part (the frame planner tells
    // frames that queue one from frames that keep a kept output: their GPU
    // work differs by the 3D pass). A few tiles drawn again are no such
    // scene: counted as one, the frame behind them was planned with the wait
    // a whole scene takes (Pokemon White 2 walking: a frame that only drew
    // an animated texture's polygons again was started 2.4 ms late for the
    // 12 ms pass it did not have, and the frame behind it lost its vblank)
    bool counts = true;
    if (plan == Plan_Partial && SceneKindTiles > 0)
    {
        int tiles = 0;
        for (int ty = 0; ty < 48; ty++)
            tiles += __builtin_popcountll(DirtyRows[ty]);
        counts = tiles >= SceneKindTiles;
    }
    if (counts)
        ScenesRecorded++;
    if (counts && plan != Plan_Partial)
        ScenesWhole++;
    std::vector<u8> checkpixels;
    if (plan == Plan_Reuse)
        ReadBackColor(checkpixels);
    u32 fogtiles[24][4];
    const bool fogtileson = FogTiles;
    if (plan == Plan_Partial)
    {
        DirtyAreas(DrawAreas);
        // the fog pass on the tiles of the areas drawn again only (the others
        // keep their fogged pixels)
        u64 arearows[48] {};
        const int t = 4 * (ScaleFactor > 1 ? ScaleFactor : 1);
        for (const VkRect2D& r : DrawAreas)
        {
            const int tx0 = r.offset.x / t, tx1 = (r.offset.x + (int)r.extent.width + t - 1) / t;
            const int ty0 = r.offset.y / t, ty1 = (r.offset.y + (int)r.extent.height + t - 1) / t;
            const u64 bits = ((tx1 >= 64) ? ~(u64)0 : (((u64)1 << tx1) - 1)) & ~(((u64)1 << tx0) - 1);
            for (int ty = ty0; ty < ty1 && ty < 48; ty++)
                arearows[ty] |= bits;
        }
        memcpy(fogtiles, ShaderConfig.uFogTiles, sizeof(fogtiles));
        if (!FogTiles)
            memset(ShaderConfig.uFogTiles, 0xFF, sizeof(ShaderConfig.uFogTiles));
        FogTiles = true;
        for (int ty = 0; ty < 48; ty++)
        {
            ShaderConfig.uFogTiles[ty >> 1][(ty & 1) * 2 + 0] &= (u32)arearows[ty];
            ShaderConfig.uFogTiles[ty >> 1][(ty & 1) * 2 + 1] &= (u32)(arearows[ty] >> 32);
        }
    }

    // stream the config, vertices and indices after every texture upload.
    // A ring-full submit between the allocations would leave the earlier
    // ones to an older command buffer (and free them once it retires), so
    // allocate again until all of them land in the current one, as GL's
    // glBufferSubData copies stay valid for every later draw
    for (;;)
    {
        u64 tick = sched.CurrentTick();

        VkDeviceSize align = Parent.Ctx.Props.limits.minUniformBufferOffsetAlignment;
        if (align < 64) align = 64;
        StreamAlloc ua = sched.Stream(sizeof(ShaderConfig), align);
        memcpy(ua.Ptr, &ShaderConfig, sizeof(ShaderConfig));
        ShaderConfigOffset = ua.Offset;

        if (GPU3D.RenderNumPolygons)
        {
            // the edge indices are only used by the (disabled) edge marking
            // batches, so only the polygon indices are uploaded
            StreamAlloc va = sched.Stream(NumVertices ? NumVertices*7*4 : 4, 16);
            memcpy(va.Ptr, VertexBuffer, NumVertices*7*4);
            VertexOffset = va.Offset;

            StreamAlloc ia = sched.Stream(NumIndices ? NumIndices*2 : 4, 16);
            memcpy(ia.Ptr, IndexBuffer, NumIndices*2);
            IndexOffset = ia.Offset;
        }

        if (sched.CurrentTick() == tick) break;
    }

    if (plan != Plan_Reuse)
        RecordScene();

    if (ReuseMode == Reuse_Check && plan != Plan_Render)
    {
        // the kept or partly drawn frame against the whole frame drawn again
        std::vector<u8> now;
        if (plan == Plan_Partial)
        {
            ReadBackColor(checkpixels);
            memcpy(ShaderConfig.uFogTiles, fogtiles, sizeof(fogtiles));
            FogTiles = fogtileson;
            VkDeviceSize align = Parent.Ctx.Props.limits.minUniformBufferOffsetAlignment;
            if (align < 64) align = 64;
            StreamAlloc ua = sched.Stream(sizeof(ShaderConfig), align);
            memcpy(ua.Ptr, &ShaderConfig, sizeof(ShaderConfig));
            ShaderConfigOffset = ua.Offset;
        }
        DrawAreas.assign(1, FullArea());
        RecordScene();
        ReadBackColor(now);
        ReuseCount.Checked++;
        if (now != checkpixels)
        {
            size_t diff = 0;
            for (size_t i = 0; i < now.size() && i < checkpixels.size(); i++)
                diff += now[i] != checkpixels[i];
            ReuseCount.CheckFailed++;
            Log(LogLevel::Error, "VKRenderer3D: reuse check FAILED at frame %llu (%s): %zu bytes differ\n",
                (unsigned long long)ReuseCount.Frames, plan == Plan_Partial ? "partial" : "whole", diff);
        }
    }
    // a partly drawn frame wrote the colour buffer inside its areas only
    // (the render area of its scene and fog/edge passes)
    if (plan == Plan_Partial && ReuseMode == Reuse_On && ColorBufferTex.Img == stepimg)
    {
        OutputStep& st = OutputSteps[OutputStepNext];
        OutputStepNext = (OutputStepNext + 1) % (int)(sizeof(OutputSteps) / sizeof(OutputSteps[0]));
        st.Img = stepimg;
        st.From = stepimg;
        st.Before = stepfrom;
        st.After = ColorBufferTex.Serial;
        memset(st.Rows, 0, sizeof(st.Rows));
        const int t = 4 * (ScaleFactor > 1 ? ScaleFactor : 1);
        for (const VkRect2D& r : DrawAreas)
        {
            const int tx0 = r.offset.x / t, tx1 = std::min((r.offset.x + (int)r.extent.width + t - 1) / t, 64);
            const int ty0 = r.offset.y / t, ty1 = std::min((r.offset.y + (int)r.extent.height + t - 1) / t, 48);
            if (tx0 >= tx1)
                continue;
            const u64 bits = ((tx1 >= 64) ? ~(u64)0 : (((u64)1 << tx1) - 1)) & ~(((u64)1 << tx0) - 1);
            for (int ty = ty0; ty < ty1; ty++)
                st.Rows[ty] |= bits;
        }
    }
    // (drawn in part over the older set: that set's image now holds this
    // frame; the newest step ending at it is this one)
    if (plan == Plan_Partial && crossok)
        crossStep();
    if (ReuseMode != Reuse_Off)
        KeepFrameInputs();
}

int VKRenderer3D::SceneFill() const
{
    if (!GPU3D.RenderNumPolygons || !ScreenW)
        return 0;
    // twice the area of every triangle, in render pixels
    s64 area2 = 0;
    for (int i = 0; i < NumFinalPolys; i++)
    {
        const RendererPolygon& rp = PolygonList[i];
        if (rp.PrimType != Prim_Triangles || rp.IsShadowMask)
            continue;
        const u16* idx = &IndexBuffer[rp.IndicesOffset];
        for (u32 t = 0; t + 3 <= rp.NumIndices; t += 3)
        {
            const u32 a = VertexBuffer[idx[t] * 7], b = VertexBuffer[idx[t + 1] * 7], c = VertexBuffer[idx[t + 2] * 7];
            const s64 ax = a & 0xFFFF, ay = a >> 16;
            const s64 d = ((s64)(b & 0xFFFF) - ax) * ((s64)(c >> 16) - ay) - ((s64)(c & 0xFFFF) - ax) * ((s64)(b >> 16) - ay);
            area2 += d < 0 ? -d : d;
        }
    }
    return (int)std::min<s64>(area2 * 50 / ((s64)ScreenW * ScreenH), 100000);
}

// The built scene against the last two scenes of its scale (see the camera
// rule in DynAfterScene()); nothing is written
bool VKRenderer3D::DynMovingNow(bool low) const
{
    const DynPlaceSet* hist = DynPlaces[low ? 1 : 0];
    const u32 nv = GPU3D.RenderNumPolygons ? NumVertices : 0;
    const auto bit = [](u32 place) { return (place * 0x9E3779B1u) >> 16; };
    bool moving = nv != 0;
    for (int h = 0; h < 2 && moving; h++)
    {
        if (!hist[h].Count || !hist[h].Bits)
            continue;
        u32 same = 0;
        for (u32 v = 0; v < nv; v++)
        {
            const u32 k = bit(VertexBuffer[v * 7]);
            same += (hist[h].Bits[k >> 6] >> (k & 63)) & 1;
        }
        moving = same * 2 < nv;
    }
    return moving;
}

// Before a scene built at the full scale is recorded: true when it is the
// first of a walk whose need was seen ahead (see DynFirst); the build side
// is then at the lower scale and the caller builds the scene again
bool VKRenderer3D::DynEarlyDown()
{
    if (!DynFirst || !DynNeed || !DynLowMade || DynAlwaysLow || ScaleFactor != FullScale || ImageScale != FullScale)
        return false;
    if (DynCaptureHold > 0 || DynHidden || DynUpPending || DynQuietNow() || !DynAheadMet() || DynInCaptures())
        return false;
    // (a second moving scene goes down by the plain rule)
    if (DynDearRun != 0 || !GPU3D.RenderNumPolygons)
        return false;
    if (!DynPlaces[0][0].Count || !DynMovingNow(false) || SceneFill() < DynFill)
        return false;
    // (this scene's places at the full scale stay the history's newest:
    // the walk's next look at that scale is after the way back up)
    BuildAt(LowScale);
    DynCheapRun = DynKeptRun = 0;
    DynHeldBits = DynRoomBits = DynAheadBits = 0;
    DynFreeRun = DynStandRun = 0;
    DynFresh = 2;
    DynDearRun = 0;
    DynNeedHeld = true;
    DynNeedLeft = std::max(DynNeedLeft, kDynNeedKeep);
    MovedPause = std::min<u32>(MovedPause, 8);
    DynCount.Down++;
    DynLowOutCount = 0;
    DynEarly++;
    DynTryWentDown(false, false);
    DynDeepMidStart(2);
    if (DynTrace)
        Log(LogLevel::Info, "dynres scene: frame %llu the first moving scene is built again at %dx\n", (unsigned long long)ReuseCount.Frames, ScaleFactor);
    return true;
}

// Before a scene built at the full scale is recorded: true when it is a
// heavy scene right after a cut (see the header); the build side is then at
// the lower scale and the caller builds the scene again
bool VKRenderer3D::DynCutDown()
{
    if (!DynCutDownOn || !DynNeed || !DynLowMade || DynAlwaysLow || ScaleFactor != FullScale || ImageScale != FullScale)
        return false;
    if (DynCaptureHold > 0 || DynHidden || DynUpPending || DynQuiet > 0 || !GPU3D.RenderNumPolygons)
        return false;
    const double period = Parent.DisplayPeriod();
    if (period <= 0.0)
        return false;
    // (this run's figures, or the last run's at this scale while this one has none yet)
    s64 perfill = DynFullPerFill, outus = DynFullOutUs;
    if (DynPerFillSamples < kDynPerFillMin || outus <= 0)
    {
        if (DynSeedScale != FullScale || DynSeedPerFill <= 0 || DynSeedOutUs <= 0)
            return false;
        perfill = DynPerFillSamples >= kDynPerFillMin ? DynFullPerFill : DynSeedPerFill;
        outus = outus > 0 ? outus : DynSeedOutUs;
    }
    // (the first frames of the first heavy scene after a cut: this scene
    // starts one, or one started a few frames ago)
    const u64 now = ReuseCount.Frames;
    if (DynFadedFrame == ~(u64)0 || now - DynFadedFrame > (u64)kDynCutAfterFade)
        return false;
    const bool starts = now - DynCutHeavyFrame >= (u64)kDynCutGap;
    // (or the first frames out of the fade: a game may draw its heavy scene
    // under the white or black already, Phantom Hourglass' ocean from 15
    // frames before its fade from white ends, when nothing of it is seen
    // and the frames cost nothing)
    if (!starts && now - DynCutStart >= (u64)kDynCutScenes && now - DynFadedFrame > (u64)kDynCutScenes)
        return false;
    const int fill = SceneFill();
    if (fill < DynFill)
        return false;
    const s64 predicted = perfill * fill / 1000 + outus;
    if ((double)predicted * 10.0 < period * kDynCutOver10)
        return false;
    DynCutPredictedUs = predicted;
    BuildAt(LowScale);
    DynCheapRun = DynKeptRun = 0;
    DynHeldBits = DynRoomBits = DynAheadBits = 0;
    DynFreeRun = DynStandRun = 0;
    DynFresh = 2;
    DynDearRun = 0;
    DynNeedHeld = true;
    DynNeedLeft = std::max(DynNeedLeft, kDynNeedKeep);
    MovedPause = std::min<u32>(MovedPause, 8);
    DynCount.Down++;
    DynLowOutCount = 0;
    DynCutDowns++;
    DynTryWentDown(false, false);
    DynDeepMidStart(2);
    if (DynTrace)
        Log(LogLevel::Info, "dynres scene: frame %llu a heavy scene after a cut is built at %dx (fill %d, %.1f ms predicted at %dx)\n",
            (unsigned long long)now, ScaleFactor, fill, (double)predicted / 1000.0, FullScale);
    return true;
}

bool VKRenderer3D::DynAfterScene()
{
    // what the scene just recorded drew: nothing (a kept frame), some tiles
    // or everything; dear when it drew at least half the screen and the
    // polygons' area is DynFill hundredths of a screen or more
    int tiles = 64 * 48;
    if (LastPlan == Plan_Reuse)
        tiles = 0;
    else if (LastPlan == Plan_Partial)
    {
        tiles = 0;
        for (int ty = 0; ty < 48; ty++)
            tiles += __builtin_popcountll(DirtyRows[ty]);
    }
    const bool whole = tiles >= 64 * 48 / 2;
    const int fill = whole ? SceneFill() : 0;
    const bool low = ScaleFactor != FullScale;
    // (the level of the chain the scene was built at; at a deep step's
    // lower level from 2 on, see there)
    const int level = DynSetOf(ScaleFactor);
    const bool deep = level >= 2;
    // the camera moves: most vertices are at other places than in the scene
    // before, or the one before that (games with 3D on both screens draw two
    // scenes in turn); the places are in pixels, so each scale has its own
    // two scenes. A scene that is drawn whole for another reason (Pokemon
    // White 2 changes a table every second frame while nothing moves) is the
    // same picture at either scale: no reason to leave the full one
    bool moving = false;
    if (LastPlan != Plan_Reuse)
    {
        // (as sets: the polygons are sorted again every frame and a few come
        // and go while the camera stands. One bit per place, 65536 of them)
        DynPlaceSet* hist = DynPlaces[DynSetOf(ScaleFactor)];
        const u32 nv = GPU3D.RenderNumPolygons ? NumVertices : 0;
        const auto bit = [](u32 place) { return (place * 0x9E3779B1u) >> 16; };
        moving = nv != 0;
        for (int h = 0; h < 2 && moving; h++)
        {
            if (!hist[h].Count)
                continue;
            u32 same = 0;
            for (u32 v = 0; v < nv; v++)
            {
                const u32 k = bit(VertexBuffer[v * 7]);
                same += (hist[h].Bits[k >> 6] >> (k & 63)) & 1;
            }
            moving = same * 2 < nv;
        }
        std::swap(hist[0], hist[1]);
        if (!hist[0].Bits)
            hist[0].Bits.reset(new u64[1024]);
        memset(hist[0].Bits.get(), 0, 1024 * sizeof(u64));
        hist[0].Count = nv;
        for (u32 v = 0; v < nv; v++)
        {
            const u32 k = bit(VertexBuffer[v * 7]);
            hist[0].Bits[k >> 6] |= (u64)1 << (k & 63);
        }
    }
    if (moving)
        Parent.ScenesMoving3D++;
    if (LastPlan == Plan_Reuse) DynCount.Kept++;
    else if (low)               DynCount.Low++;
    else                        DynCount.Full++;
    if (LastPlan != Plan_Reuse && deep)
        DynCount.Deep++;
    if (LastPlan != Plan_Reuse)
        DynCount.AtLevel[level]++;
    if (whole)
    {
        DynCount.Whole++;
        DynCount.FillSum += (u64)fill;
        DynCount.FillMax = std::max<u64>(DynCount.FillMax, (u64)fill);
    }
    if (low)
    {
        DynSinceLow = 0;
        DynLowUsedFrame = ReuseCount.Frames;
    }

    if (DynFresh > 0)
        DynFresh--;

    // (whether this scene carried a first-use cost, see DynScenePolluted)
    DynLookForFirstUse();
    // the scenes timed so far, and this one's sample once it is submitted
    DynReadSamples();
    if (LastPlan != Plan_Reuse && DynClockThread.joinable())
    {
        DynScenePending = true;
        DynSceneDear = whole && fill >= (low ? DynFill * 85 / 100 : DynFill);
        DynSceneScale = ScaleFactor;
        DynSceneTiles = tiles;
        DynSceneFill = fill;
    }
    // (a stretch of heavy scenes at the full scale, see DynStarved(): a
    // scene the game sent again is no part of it and does not end it; nor
    // does it go on at another scale)
    if (LastPlan != Plan_Reuse && DynStarveScale != ScaleFactor)
    {
        DynStarveReset();
        DynStarveScale = ScaleFactor;
    }
    if (LastPlan != Plan_Reuse)
    {
        // (nor is the scene that brought the full scale back behind a try:
        // it carried the way up. Behind a try and in capture frames every
        // drawn scene counts, see the header)
        if ((DynTryWatch > 0 || (low && level + 1 < DynLevels && DynDeepAt[level + 1].Watch > 0)) && DynFresh > 0)
            DynStarveReset();
        else if (low && level + 1 < DynLevels && DynNeed && !DynQuietNow() && DynCaptureHold <= 0 &&
                 (DynDeepEager || !DynCapturesWithin(kDynDeepCapQuiet)) && DynClockThread.joinable())
        {
            // (at a middle level for the deep step under it: every drawn
            // scene, see DynDeepStarved(); its images from the first vblank
            // lost. Not while the game captures, see there)
            DynSceneStarve = true;
            if (!DynSetDone(level + 1) && DynStarveCount >= 4 && DynStarveLate() >= 1.0)
                DynWantSet(level + 1);
        }
        else if (DynStarveMode && !low && ((whole && fill >= DynFill) || DynLateOfAll()) && !DynQuietNow() && DynCaptureHold <= 0 && DynClockThread.joinable())
        {
            DynSceneStarve = true;
            if (moving && DynStarveCount)
                DynStarveMoving++;
            // (the lower scale's images take ten scenes to make: started as
            // soon as such a stretch has lost its first vblank, so the way
            // down does not wait for them)
            if (!DynLowMade && !DynMakeFailed && DynStarveCount >= 4 && DynStarveLate() >= 1.0)
                DynMakeWanted = true;
        }
        else
            DynStarveReset();
    }

    // Three kinds of scene. Kept: the game sent the last scene again (a game
    // at 30 that swaps every frame does so every second frame): says nothing
    // either way until it has done so kDynStill times in a row. Dear: drawn
    // whole with a fill at the mark (15 % under it while low, so a scene at
    // the mark does not go back and forth), and at the full scale only with
    // the camera moving. Cheap: the rest.
    // A scene that stays whole and heavy once the camera stops (Pokemon
    // White 2 standing) keeps the lower scale: the way back would be a whole
    // scene and a whole output at the full scale in one frame, against a
    // plan made for the lower scale's frames, and that frame lost its vblank
    // on the RG DS (5 and 1 lost in 26 s of walking up and down with four
    // stops; MELONDS_VK_DYNRES_UPWHOLE=1 goes back up there all the same,
    // =2 after kDynStand such scenes by the hidden redraw, see DynUpMode)
    const int mark = low ? DynFill * 85 / 100 : DynFill;
    if (LastPlan == Plan_Reuse)
        DynKeptRun++;
    else
    {
        DynKeptRun = 0;
        // (whole and heavy at the lower scale with the camera standing)
        const bool stands = low && whole && fill >= mark && !moving;
        DynStandRun = stands ? DynStandRun + 1 : 0;
        if (whole && fill >= mark && (moving || (low && DynUpMode != 1)))
        {
            DynDearRun++;
            DynCheapRun = 0;
            DynLastDearFrame = ReuseCount.Frames;
        }
        // (the first whole heavy scene after a cut, see DynCutDown())
        if (whole && fill >= DynFill)
        {
            if (ReuseCount.Frames - DynCutHeavyFrame >= (u64)kDynCutGap)
                DynCutStart = ReuseCount.Frames;
            DynCutHeavyFrame = ReuseCount.Frames;
        }
        else
        {
            DynCheapRun++;
            DynDearRun = 0;
        }
    }

    bool wantlow, free = false, starved = false, evidence = false, keptdown = false;
    // (the deep step's way down and its try, see there)
    bool deepdown = false, deepup = false;
    DynTryGo = false;
    DynTryGoKind = 0;
    DynDeepGo = false;
    if (moving && whole)
        DynTryMovedFrame = ReuseCount.Frames;
    if (DynCaptureHold > 0)
        wantlow = false;
    else if (DynAlwaysLow)
        wantlow = true;
    else if (!low)
    {
        // down after two dear scenes in a row (a moving camera, not a cut);
        // after one when the lower scale was left a moment ago (a walk that
        // goes on after a stop)
        // (or the need was seen ahead while the camera stood, see DynAheadMet())
        // (a stretch of capture frames has its own conditions, see the way
        // back up by a try in the header)
        const bool captures = DynInCaptures();
        wantlow = DynDearRun >= (DynSinceLow <= kDynReenter || (DynNeed && DynLowMade && DynAheadMet() && !captures) ? 1 : 2);
        // and only where the frames behind such scenes waited for the GPU
        // (the measured need, see the header)
        if (DynNeed)
        {
            // (samples of a walk do not count for the next one)
            if (DynCheapRun >= kDynCheap || DynKeptRun >= kDynStill)
                DynHeldBits = DynRoomBits = 0;
            bool need = DynNeedMet();
            if (captures)
            {
                // held frames with a vblank lost among them, or the kept
                // need where this stretch is known not to fit; the latter
                // whether the camera moves or not
                const bool late = DynHeldMet() && DynStarveLate() >= 1.0;
                // (not behind a try: there the frames decide)
                const bool kept = DynNeedLeft > 0 && DynTryWatch <= 0 && (DynTryBarFullUs <= 0 || DynTryHeavy());
                need = late || kept;
                if (kept && DynTryHeavy() && DynStarveCount >= 4)
                    wantlow = true;
                evidence = wantlow && late;
                keptdown = wantlow && need && !late;
            }
            // (the lower scale's images: from the first time on)
            // (given back for want of use: only once the camera moves)
            if (need && !DynLowMade && !DynMakeFailed && (!DynMakeOnMove || DynDearRun >= 1))
                DynMakeWanted = true;
            // (held frames: remembered for long, the samples at the lower
            // scale end it; the room alone: for kDynRoomKeep frames)
            if (DynHeldMet() || DynAheadMet())
                DynNeedHeld = true;
            else if (DynNeedLeft <= 0)
                DynNeedHeld = false;
            if (wantlow && !need)
                wantlow = false;
            else if (wantlow)
                DynNeedLeft = std::max(DynNeedLeft, DynNeedHeld ? kDynNeedKeep : kDynRoomKeep);
        }
        // (or the camera stands in front of a scene the GPU has been losing
        // vblanks over, see DynStarved())
        if (!wantlow && DynStarved())
        {
            wantlow = starved = evidence = true;
            keptdown = false;
            DynNeedHeld = true;
        }
        // (or the 3D pass alone takes a period or more, see DynOverMet())
        if (!wantlow && DynOverMet(0))
        {
            wantlow = starved = evidence = true;
            keptdown = false;
            DynNeedHeld = true;
            if (DynLowMade)
                DynOverDowns++;
        }
        if (wantlow && !DynLowMade)
        {
            if (!DynMakeFailed)
                DynMakeWanted = true;
            wantlow = false;
        }
    }
    else
    {
        // back up as soon as the full scale is cheap again: the camera
        // stopped or the scene got lighter (three scenes in a row, since
        // single ones come in the middle of a walk: Pokemon White 2 draws a
        // few tiles again between two whole scenes)
        wantlow = !(DynCheapRun >= kDynCheap || DynKeptRun >= kDynStill);
        // (not for a turn in the middle of a walk, see DynCalmFrames)
        if (!wantlow && ReuseCount.Frames - DynLastDearFrame < (u64)DynCalmFrames)
            wantlow = true;
        // or the samples say the need is gone: the full scale would not
        // hold these frames either (where the output follows the layer:
        // only a need that came from held frames ends so, and not while
        // the frames have room; one that came from the room runs out)
        if (DynNeed && wantlow && DynFreeRun >= kDynFreeRun && DynStarveHold <= 0 && (DynNeedHeld || !DynOutGains()))
        {
            wantlow = false;
            free = true;
            DynNeedLeft = 0;
            DynHeldBits = DynRoomBits = 0;
            DynAheadBits = 0;
            DynAheadOff = kDynAheadOff;
        }
        // or (MELONDS_VK_DYNRES_UPWHOLE=2) the camera stands and the scene
        // stays whole and heavy: the need was a walk's (it is kept for the
        // next one)
        if (DynUpMode == 2 && wantlow && DynStandRun >= kDynStand)
        {
            wantlow = false;
            free = true;
        }
        // or by a try (see the header): the stretch got lighter than every
        // one the full scale was short for, or it has been down for long,
        // or (not armed) the camera has stood for long (not from the deep
        // step: it tries the lower scale first)
        if (DynTry && DynNeed && wantlow && !DynQuietNow() && !deep)
        {
            int kind = 0;
            // (a try by the clock alone, the late one and the standing one
            // past the late time, only for a stretch near the bar, see the
            // header)
            const bool nearbar = !DynTryNear || DynTryBarUs <= 0 || DynTrySamples < kDynTryMark || DynTryPassUs * 10 <= DynTryBarUs * kDynTryNear10;
            if (DynTryArmed)
                kind = DynTryRun >= DynTryWait ? 1 : DynTryLate >= DynTryLateLen && nearbar ? 2 : 0;
            else if (ReuseCount.Frames - DynTryMovedFrame >= (u64)DynTryStandLen)
            {
                // (where a bar is known the stretch has to be lighter, or to
                // have stood as long as a late try waits)
                const bool lighter = DynTrySamples >= kDynTryMark && DynTryPassUs * 10 <= DynTryBarUs * DynTryLight10;
                if (DynTryBarUs <= 0 || lighter || (ReuseCount.Frames - DynTryMovedFrame >= (u64)DynTryLateLen && nearbar))
                    kind = 3;
            }
            if (!kind && !nearbar && (DynTryArmed ? DynTryLate >= DynTryLateLen : ReuseCount.Frames - DynTryMovedFrame >= (u64)DynTryLateLen))
                DynTryHeldOff++;
            if (kind)
            {
                wantlow = false;
                free = true;
                DynTryGo = true;
                DynTryGoKind = kind;
            }
        }
        // the deep step (see there): a level further down where the frames
        // at this one are still lost to the GPU, back up a level by a try
        if (DynLevels > 2 && DynNeed && wantlow && !DynQuietNow() && !DynAlwaysLow)
        {
            if (level + 1 < DynLevels &&
                (DynDeepStarved(level + 1) || (DynOverMet(level) && DynCaptureHold <= 0 && !DynCapturesWithin(kDynDeepCapQuiet))))
            {
                if (!DynDeepStarved(level + 1) && DynSetMade(level + 1))
                    DynOverDowns++;
                if (DynSetMade(level + 1))
                    deepdown = true;
                else
                    DynWantSet(level + 1);
            }
            else if (deep && (DynDeepAt[level].Run >= DynDeepAt[level].Wait || DynDeepAt[level].Late >= DynDeepAt[level].LateLen))
            {
                deepup = true;
                free = true;
                DynDeepGo = true;
                DynDeepGoKind = DynDeepAt[level].Run >= DynDeepAt[level].Wait ? 1 : 2;
            }
        }
    }
    // the scale of the next scene: the lower one's step, or a deep step's
    // level (always the next one down with MELONDS_VK_DYNRES=deep, down to
    // the last level one scene at a time, by way of the lower scale)
    int target = FullScale;
    if (wantlow)
    {
        if (deepup)
            target = DynLevel[level - 1];
        else if (deepdown || (DynAlwaysDeep && low && level + 1 < DynLevels && DynSetMade(level + 1)))
            target = DynLevel[level + 1];
        else
            target = low ? ScaleFactor : LowScale;
    }
    // (a frame that captures at a deep step's level: a level up, see the
    // deep step)
    if (deep && target <= ScaleFactor && !DynAlwaysDeep && DynCapturesWithin(3))
        target = DynLevel[level - 1];
    if (DynCycle > 0 && LastPlan != Plan_Reuse && DynCaptureHold <= 0) [[unlikely]]
    {
        // (down the chain and back up: 0 1 2 1 for three levels)
        const int span = std::max(2 * (DynLevels - 1), 1);
        const int at = (int)(((DynCount.Low + DynCount.Full) / (u64)DynCycle) % (u64)span);
        int set = at < DynLevels ? at : span - at;
        while (set >= 2 && !DynSetMade(set))
            set--;
        target = DynScaleOfSet(set);
        free = false;
    }
    // never two steps at once (see the deep step): whatever rule asked for
    // it, the full scale and the deep step's are a scene at the lower scale
    // apart
    if (target > ScaleFactor)
        target = std::min(target, DynStepUp(ScaleFactor));
    else if (target < ScaleFactor)
        target = std::max(target, DynStepDown(ScaleFactor));
    if (DynTrace)
        Log(LogLevel::Info, "dynres scene: frame %llu %dx plan %d tiles %d fill %d%s runs dear %d cheap %d kept %d hold %d held %d room %d ahead %d free %d need %d gap %.1f pass %.1f heavy %d/%u/%u try %d/%d weight %.1f bar %.1f watch %d -> %s%s\n",
            (unsigned long long)ReuseCount.Frames, ScaleFactor, LastPlan, tiles, fill, moving ? " moving" : "", DynDearRun, DynCheapRun, DynKeptRun, DynCaptureHold,
            __builtin_popcount(DynHeldBits), __builtin_popcount(DynRoomBits), __builtin_popcount(DynAheadBits), DynFreeRun, DynNeedLeft, (double)DynLastGapUs / 1000.0, (double)DynLastPassUs / 1000.0,
            DynStarveCount, DynStarveBound, DynStarveTimed, DynTryRun, DynTryArmed ? DynTryWait : 0, (double)(low ? DynTryPassUs : DynTryFullUs) / 1000.0,
            (double)(low ? DynTryBarUs : DynTryBarFullUs) / 1000.0, DynTryWatch,
            target == ScaleFactor ? "stay" : target < ScaleFactor ? "down" : "up",
            starved ? " (starved)" : DynTryGo ? " (try)" : deepdown ? " (deep)" : deepup ? " (deep try)" : DynScenePolluted ? " (first use)" : "");
    if (DynTrace && DynLevels > 2 && low)
    {
        // (the deep step under this level, or at the last level the one
        // that led here)
        const int p = level + 1 < DynLevels ? level + 1 : level;
        const DynDeepStep& d = DynDeepAt[p];
        Log(LogLevel::Info, "dynres deep: frame %llu %dx -> %dx late %.2f bound %u/%u deep %d/%d weight %.1f bar %.1f (%.1f at %dx, bar %.1f) watch %d capture %d late %d/%d\n",
            (unsigned long long)ReuseCount.Frames, ScaleFactor, target, DynStarveScale == ScaleFactor ? DynStarveLate() : 0.0, DynStarveBound, DynStarveTimed,
            d.Run, d.Wait, (double)d.PassUs / 1000.0, (double)d.BarUs / 1000.0, (double)d.MidUs / 1000.0, DynLevel[p - 1],
            (double)d.BarMidUs / 1000.0, d.Watch, DynCapturesWithin(kDynDeepCapQuiet) ? 1 : 0, d.Late, d.LateLen);
    }
    // Down: the next scene is built at the lower scale. Up: the full scale
    // needs a scene drawn whole first (DynDrawHidden()), in a frame whose GPU
    // has nothing else to do: behind a scene the lower scale kept as it was
    // (true is returned), or in the next frame the game does not draw
    // (RenderFrame(); a game at 30 leaves one behind every scene). A game
    // that draws a little in every frame has no such frame: after four
    // scenes of waiting the next one is simply built at the full scale, as
    // it is behind a scene the lower scale drew whole (drawn whole at the
    // full scale too, then). A dear scene in between calls the way up off
    // (the same for the deep step's way up, to the lower scale)
    bool hidden = false;
    if (DynUpPending)
    {
        if (target != DynUpTo || DynCaptureHold > 0)
            DynUpPending = false;
        else if (LastPlan == Plan_Reuse)
            hidden = true;
        else if (++DynUpWait >= 4)
        {
            DynUpPending = false;
            const bool trying = DynTryGo || DynDeepGo;
            BuildAt(DynUpTo);
            DynWentUpTo(DynUpTo, trying);
            DynCheapRun = DynKeptRun = 0;
            DynFresh = 2;
            DynDearRun = -1;
            DynFreeRun = DynStandRun = 0;
            if (DynUpTo == FullScale)
                DynCount.Up++;
        }
    }
    else if (target != ScaleFactor)
    {
        const bool down = target < ScaleFactor;
        // (a way up decided by the samples waits for such a frame too: the
        // scene is whole and dear at the full scale)
        if (down || (whole && !free) || DynCaptureHold > 0)
        {
            const int from = ScaleFactor;
            const bool trying = DynTryGo || DynDeepGo;
            BuildAt(target);
            DynCheapRun = DynKeptRun = 0;
            DynHeldBits = DynRoomBits = DynAheadBits = 0;
            DynFreeRun = DynStandRun = 0;
            DynFresh = 2;
            // (the scene drawn to get back up counts for nothing)
            DynDearRun = down ? 0 : -1;
            // (a pause of the content matching that began at the full
            // scale: cut to what the lower scale allows, see PlanCompare())
            if (down)
                MovedPause = std::min<u32>(MovedPause, 8);
            if (down && from == FullScale)
            {
                DynCount.Down++;
                DynLowOutCount = 0;
                DynTryWentDown(evidence || keptdown, evidence);
                DynDeepMidStart(2);
            }
            else if (down)
                DynDeepWentDown(DynSetOf(target));
            else
            {
                if (target == FullScale)
                    DynCount.Up++;
                DynWentUpTo(target, trying);
            }
            // (down for a standing camera: the samples do not lead back up
            // for a while, longer every time)
            if (down && starved)
            {
                DynStarvedDowns++;
                DynStarveHold = DynStarveHoldLen;
                DynStarveHoldLen = std::min(DynStarveHoldLen * 2, 10800);
                DynStarveReset();
            }
        }
        else
        {
            DynUpPending = true;
            DynUpTo = target;
            DynUpWait = 0;
            hidden = LastPlan == Plan_Reuse;
        }
    }
    if (DynStats && ((DynCount.Low + DynCount.Full + DynCount.Kept) % 600) == 0)
        LogDynStats();
    return hidden;
}

void VKRenderer3D::LogDynStats()
{
    if (RingPolys.load(std::memory_order_relaxed))
        Log(LogLevel::Info, "VKRenderer3D: %llu polygons built as rings (%llu vertices), attributes off one plane\n",
            (unsigned long long)RingPolys.load(std::memory_order_relaxed), (unsigned long long)RingVertices.load(std::memory_order_relaxed));
    const auto& c = DynCount;
    const u64 drawn = c.Low + c.Full;
    // (the deep step's scenes in a line of their own)
    Log(LogLevel::Info, "VKRenderer3D dynres: scenes drawn %llu (%llu at %dx = %.1f %%, %llu at %dx), kept %llu | switches down %llu up %llu | "
        "drawn again at %dx: for a capture %llu, for a still picture %llu | fill of whole scenes: mean %.0f max %llu (mark %d)%s\n",
        (unsigned long long)drawn, (unsigned long long)(c.Low - c.Deep), LowScale, drawn ? 100.0 * (double)(c.Low - c.Deep) / (double)drawn : 0.0,
        (unsigned long long)c.Full, FullScale, (unsigned long long)c.Kept, (unsigned long long)c.Down, (unsigned long long)c.Up,
        FullScale, (unsigned long long)c.CaptureRedraw, (unsigned long long)c.StillRedraw,
        c.Whole ? (double)c.FillSum / (double)c.Whole : 0.0, (unsigned long long)c.FillMax, DynFill,
        DynLowMade ? "" : " | lower scale's images not made");
    Parent.LogCapLive();
    if (DynStarvedDowns)
        Log(LogLevel::Info, "VKRenderer3D dynres: down for a heavy scene in front of a standing camera %llu\n", (unsigned long long)DynStarvedDowns);
    if (DynOverDowns)
        Log(LogLevel::Info, "VKRenderer3D dynres: down for a 3D pass of a display period or more %llu (from the full scale also counted as for a standing camera)\n",
            (unsigned long long)DynOverDowns);
    if (DynTryDowns + DynTryKeptDowns + DynTryUps[1] + DynTryUps[2] + DynTryUps[3])
        Log(LogLevel::Info, "VKRenderer3D dynres: down for want of frame time %llu, by the kept need of a stretch as heavy %llu | tries: lighter %llu, late %llu, standing %llu, failed %llu | "
            "bar %.2f ms at %dx, %.2f ms at %dx\n",
            (unsigned long long)DynTryDowns, (unsigned long long)DynTryKeptDowns, (unsigned long long)DynTryUps[1], (unsigned long long)DynTryUps[2],
            (unsigned long long)DynTryUps[3], (unsigned long long)DynTryFails, (double)DynTryBarUs / 1000.0, LowScale, (double)DynTryBarFullUs / 1000.0, FullScale);
    if (DynTryHeldOff)
        Log(LogLevel::Info, "VKRenderer3D dynres: tries by the clock not taken for a stretch far over the bar: scenes %llu\n", (unsigned long long)DynTryHeldOff);
    if (DynCutDowns)
        Log(LogLevel::Info, "VKRenderer3D dynres: heavy scenes after a cut built at %dx %llu (GPU %.2f ms per screen of polygon area at %dx)\n", LowScale,
            (unsigned long long)DynCutDowns, (double)DynFullPerFill / 10000.0, FullScale);
    if (DynEarly + DynFreed)
        Log(LogLevel::Info, "VKRenderer3D dynres: first scenes of a walk built again at %dx %llu | images given back %llu\n", LowScale,
            (unsigned long long)DynEarly, (unsigned long long)DynFreed);
    if (DynLevels > 2 && (c.Deep || DynDeepMade[2]))
    {
        // (the first deep step as before; the levels under it on a line of
        // their own each)
        const DynDeepStep& d = DynDeepAt[2];
        Log(LogLevel::Info, "VKRenderer3D dynres deep: scenes drawn at %dx %llu (%.1f %%) | down %llu, straight from %dx %llu | tries: up %llu, failed %llu, lasted %llu | "
            "bar %.2f ms at %dx, %.2f ms at %dx%s\n",
            DynLevel[2], (unsigned long long)c.AtLevel[2], drawn ? 100.0 * (double)c.AtLevel[2] / (double)drawn : 0.0, (unsigned long long)DynDeepDowns, FullScale,
            (unsigned long long)DynShownSkipsDown, (unsigned long long)DynDeepUps, (unsigned long long)DynDeepFails, (unsigned long long)DynDeepLasts,
            (double)d.BarUs / 1000.0, DynLevel[2], (double)d.BarMidUs / 1000.0, LowScale, DynDeepMade[2] ? "" : " | images not made");
        for (int p = 3; p < DynLevels; p++)
            Log(LogLevel::Info, "VKRenderer3D dynres deep: scenes drawn at %dx %llu (%.1f %%) | the step from %dx: bar %.2f ms at %dx, %.2f ms at %dx%s\n",
                DynLevel[p], (unsigned long long)c.AtLevel[p], drawn ? 100.0 * (double)c.AtLevel[p] / (double)drawn : 0.0, DynLevel[p - 1],
                (double)DynDeepAt[p].BarUs / 1000.0, DynLevel[p], (double)DynDeepAt[p].BarMidUs / 1000.0, DynLevel[p - 1],
                DynDeepMade[p] ? "" : " | images not made");
    }
    if (DynLevels > 2)
    {
        const u64* w = DynJumpWhyCount;
        Log(LogLevel::Info, "VKRenderer3D dynres shown: scale changes of the picture on show %llu, two steps at once %llu (%dx to %dx %llu, %dx to %dx %llu: "
            "capture form %llu, capture layer shown %llu, scene not kept %llu, captures at the full scale only %llu, rule %llu, other %llu)\n",
            (unsigned long long)DynShownChanges, (unsigned long long)(DynShownSkipsDown + DynShownSkipsUp), FullScale, DynLevel[2],
            (unsigned long long)DynShownSkipsDown, DynLevel[2], FullScale, (unsigned long long)DynShownSkipsUp, (unsigned long long)w[Why_Form],
            (unsigned long long)w[Why_Shown], (unsigned long long)w[Why_Keep], (unsigned long long)w[Why_Off], (unsigned long long)w[Why_Rule],
            (unsigned long long)w[Why_None]);
    }
    const auto& n = DynNeedCount;
    if (n.Full + n.Low)
        Log(LogLevel::Info, "VKRenderer3D dynres need: dear scenes timed at %dx %llu, held %llu, pass end to hand over %.2f ms, pass %.2f ms | at %dx %llu, free at %dx %llu, %.2f ms, pass %.2f ms\n",
            FullScale, (unsigned long long)n.Full, (unsigned long long)n.Held, n.Full ? (double)n.FullGapUs / 1000.0 / (double)n.Full : 0.0,
            n.Full ? (double)n.FullPassUs / 1000.0 / (double)n.Full : 0.0,
            LowScale, (unsigned long long)n.Low, FullScale, (unsigned long long)n.Free, n.Low ? (double)n.LowGapUs / 1000.0 / (double)n.Low : 0.0,
            n.Low ? (double)n.LowPassUs / 1000.0 / (double)n.Low : 0.0);
}

void VKRenderer3D::RequireFullScale(int why)
{
    if (!DynRes)
        return;
    DynCaptureHold = DynHoldFrames;
    // (from the deep step: one step up where the rule alone holds the frame,
    // see the header)
    const int deepest = std::max(DynSetOf(ImageScale), DynSetOf(ScaleFactor));
    const bool atdeep = deepest >= 2;
    const int to = atdeep && why == Why_Rule ? DynLevel[deepest - 1] : FullScale;
    if (ImageScale == to && ScaleFactor == to)
        return;
    DropSpeculation();
    // (the deep step's capture rule keeps the deep step out of capture
    // stretches; where the full scale comes straight after it all the same,
    // the reason is counted and logged)
    if (to == FullScale && DynSetOf(DynShownScale) >= 2)
    {
        DynJumpWhy = why;
        if (DynTrace)
            Log(LogLevel::Info, "dynres shown: frame %llu a capture frame needs the full scale at %dx (reason %d)\n", (unsigned long long)ReuseCount.Frames,
                DynShownScale, why);
    }
    BuildAt(to);
    DynTryGo = DynDeepGo = false;
    DynWentUpTo(to, false);
    DynDearRun = -1;
    DynCheapRun = DynKeptRun = 0;
    DynUpPending = false;
    if (ImageScale == to)
        return;
    // The scene on show again, at the full scale: its polygons and registers
    // are latched until VBlank, its textures are in the cache as line 215
    // left them (the cache is only brought up to date there), the capture
    // layers it may sample are written by this frame's captures, which come
    // after this. A clear bitmap written since was uploaded at line 215
    DynCount.CaptureRedraw++;
    DynFresh = 2;
    TexEnable = !!(GPU3D.RenderDispCnt & (1<<0));
    SceneClearBitmapWritten = false;
    if (GPU3D.RenderNumPolygons)
        ResolveTextures(LastCaptureInfo, false, nullptr, 0);
    BuildScene();
    DynHiddenWanted = false;
    DynScenePending = false;
}

// The texture and layer of every polygon of the scene being recorded, kept
// aside: the arrays ResolveTextures() fills belong to the next scene as soon
// as its bank walk starts (PolygonsFinal())
void VKRenderer3D::NoteSceneTextures()
{
    const u32 n = std::min<u32>(GPU3D.RenderNumPolygons, 2048);
    ShownTexID.assign(PreTexID, PreTexID + n);
    ShownTexLayer.assign(PreTexLayer, PreTexLayer + n);
    ShownPreBank = n ? PreBank : nullptr;
    ShownTexStamp = TexLoader.ChangeCount();
    ShownCapMapped = false;
    for (int info : LastCaptureInfo)
        ShownCapMapped |= info != -1;
    ShownTexSeq = SceneSeq;
}

// The picture the scene just recorded left on show: a kept frame shown again
// unchanged keeps its image and that image's serial (nothing was drawn over
// it), so the same pair as the scene before means the same picture
void VKRenderer3D::NoteScenePicture()
{
    ShownPicture* p = nullptr;
    for (ShownPicture& e : ShownPics)
    {
        if (e.Img != VK_NULL_HANDLE && e.Img == ColorBufferTex.Img && e.Serial == ColorBufferTex.Serial)
        {
            p = &e;
            p->Again++;
        }
    }
    if (!p)
    {
        // a new picture takes the place of the one shown longer ago
        p = (ShownPics[0].Seq <= ShownPics[1].Seq) ? &ShownPics[0] : &ShownPics[1];
        p->Img = ColorBufferTex.Img;
        p->Serial = ColorBufferTex.Serial;
        p->Again = 0;
    }
    p->Seq = SceneSeq;
    ShownPic = p->Img;
    ShownPicSerial = p->Serial;
    ShownPicRun = p->Again;
}

int VKRenderer3D::KeepShownScene()
{
    // (NoReuseAlt: no second picture of the full scale set to draw a kept
    // scene into while the first is on show)
    if (!KeepWanted || !DynRes || NoReuseAlt || ShownTexSeq != SceneSeq || ShownCapMapped)
        return -1;
    int slot = -1;
    for (int i = 0; i < kKeptScenes; i++)
    {
        // (frames that show the same scene share its slot)
        if (KeptScenes[i].Refs > 0 && KeptScenes[i].Seq == SceneSeq)
        {
            KeptScenes[i].Refs++;
            return i;
        }
        if (KeptScenes[i].Refs == 0 && slot < 0)
            slot = i;
    }
    const u32 n = GPU3D.RenderNumPolygons;
    if (slot < 0 || n > 2048 || ShownTexID.size() != n || (GPU3D.RenderDispCnt & (1<<14)))
        return -1;

    KeptScene& k = KeptScenes[slot];
    if (!CopyLatchedScene(k))
        return -1;
    k.Refs = 1;
    KeptLive++;
    return slot;
}

// The latched scene (its polygons, vertices, sorted list, registers and the textures
// ResolveTextures() found for it) into k; false when its polygons are not one bank's
bool VKRenderer3D::CopyLatchedScene(KeptScene& k)
{
    const u32 n = GPU3D.RenderNumPolygons;
    k.Bank = nullptr;
    k.VtxFirst = nullptr;
    k.Polys.clear();
    k.Verts.clear();
    k.List.clear();
    if (n)
    {
        // the scene's polygons are the first n of one bank, their vertices
        // lie in the same bank of vertex RAM
        const bool second = (GPU3D.RenderPolygonRAM[0] - GPU3D.PolygonRAM) >= 2048;
        Polygon* const bank = &GPU3D.PolygonRAM[second ? 2048 : 0];
        Vertex* const vbank = &GPU3D.VertexRAM[second ? 6144 : 0];
        if (ShownPreBank && ShownPreBank != bank)
            return false;
        u32 lo = 6144, hi = 0;
        for (u32 i = 0; i < n; i++)
        {
            if ((u32)(GPU3D.RenderPolygonRAM[i] - bank) >= n)
                return false;
            const Polygon& p = bank[i];
            if (p.NumVertices > 10)
                return false;
            for (u32 j = 0; j < p.NumVertices; j++)
            {
                const u32 v = (u32)(p.Vertices[j] - vbank);
                if (v >= 6144)
                    return false;
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
        }
        k.Bank = bank;
        k.Polys.assign(bank, bank + n);
        if (lo <= hi)
        {
            k.VtxFirst = &vbank[lo];
            k.Verts.assign(&vbank[lo], &vbank[hi] + 1);
        }
        k.List.assign(GPU3D.RenderPolygonRAM.begin(), GPU3D.RenderPolygonRAM.begin() + n);
    }
    KeptScene::Registers& r = k.Reg;
    r.NumPolygons = n;
    r.DispCnt = GPU3D.RenderDispCnt;
    r.AlphaRef = GPU3D.RenderAlphaRef;
    r.FogColor = GPU3D.RenderFogColor;
    r.FogOffset = GPU3D.RenderFogOffset;
    r.FogShift = GPU3D.RenderFogShift;
    r.ClearAttr1 = GPU3D.RenderClearAttr1;
    r.ClearAttr2 = GPU3D.RenderClearAttr2;
    memcpy(r.ToonTable, GPU3D.RenderToonTable, sizeof(r.ToonTable));
    memcpy(r.EdgeTable, GPU3D.RenderEdgeTable, sizeof(r.EdgeTable));
    memcpy(r.FogDensityTable, GPU3D.RenderFogDensityTable, sizeof(r.FogDensityTable));
    k.TexID = ShownTexID;
    k.TexLayer = ShownTexLayer;
    k.PreBank = ShownPreBank;
    k.TexStamp = ShownTexStamp;
    k.Pic = ShownPic;
    k.PicSerial = ShownPicSerial;
    k.StillRun = ShownPicRun;
    k.Seq = SceneSeq;
    return true;
}

// The scene just recorded, snapshotted for the screen engine A shows it on (as the frame that shows it
// is drawn: the screen swap as it is now, checked when the frame is presented), paired with that
// screen's scene before it and drawn the quarters of the way between the two the frontend asks for
// (the scene thread with the scenes drawn between the frames on it: on the cores with at least three
// (tests, MELONDS_NANO_SMOOTH_REDRAW_LOG=1: the scenes drawn between the frames report their counts and times)
static bool RedrawLogOn()
{
    static const bool on = getenv("MELONDS_NANO_SMOOTH_REDRAW_LOG") && getenv("MELONDS_NANO_SMOOTH_REDRAW_LOG")[0] == '1';
    return on;
}

// quarters of the fastest one's capacity, once; a slow core took 12 ms for a ship scene's three)
static void SceneThreadOnFastCores()
{
    int cap[CPU_SETSIZE] = {};
    int best = 0, n = 0;
    for (int c = 0; c < 64 && c < CPU_SETSIZE; c++)
    {
        char path[96];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", c);
        FILE* f = fopen(path, "r");
        if (!f)
        {
            if (c == 0)
                fprintf(stderr, "smooth: the cores' capacity unread (%s)\n", strerror(errno));
            break;
        }
        if (fscanf(f, "%d", &cap[c]) != 1)
            cap[c] = 0;
        fclose(f);
        best = std::max(best, cap[c]);
        n = c + 1;
    }
    if (best <= 0)
        return;
    cpu_set_t set;
    CPU_ZERO(&set);
    int count = 0;
    for (int c = 0; c < n; c++)
        if (cap[c] * 4 >= best * 3)
        {
            CPU_SET(c, &set);
            count++;
        }
    if (count < 2 || count >= n)
        return;
    if (sched_setaffinity(0, sizeof(set), &set) == 0)
        fprintf(stderr, "smooth: the 3D scene thread on the %d fast cores, for the scenes drawn between the frames\n", count);
    else
        fprintf(stderr, "smooth: the 3D scene thread stays where it is (%s)\n", strerror(errno));
}

// (tests: the emulated frame the frontend is at, for the logs' lines)
std::atomic<long> gSmoothLogFrame {-1};

void VKRenderer3D::DrawBetweenAuto()
{
    static double spent = 0.0, worst = 0.0;
    static long runs = 0;
    const auto a0 = std::chrono::steady_clock::now();
    struct Clock
    {
        std::chrono::steady_clock::time_point T0;
        ~Clock()
        {
            const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - T0).count();
            spent += us;
            worst = std::max(worst, us);
            if ((++runs % 120) == 0)
            {
                if (RedrawLogOn())
                    fprintf(stderr, "smooth: between scenes: %.0f us a scene, at most %.0f\n", spent / 120.0, worst);
                spent = worst = 0.0;
            }
        }
    } clock {a0};
    const int s = GPU.ScreenSwap ? 0 : 1;
    ScreenScenes& h = BetweenScreens[s];
    const int stillRun = BetweenStill.load(std::memory_order_relaxed);
    // (tests, MELONDS_NANO_SMOOTH_STILL_LOG=1: what became of each scene)
    static const bool sceneWhy = getenv("MELONDS_NANO_SMOOTH_STILL_LOG") != nullptr;
    const int ni = h.Cur < 0 ? 0 : (h.Cur ^ 1);
    const u32 n = GPU3D.RenderNumPolygons;
    auto moveOn = [&]
    {
        // (the pictures drawn for the screen's latest scene become those of the scene before it)
        std::lock_guard<std::mutex> lock(SnapLock);
        for (int q = 0; q < 3; q++)
            std::swap(BetweenMid[s][q], BetweenMidBefore[s][q]);
        BetweenDoneBefore[s] = BetweenDone[s];
        BetweenDone[s] = 0;
        BetweenLastScreen = s;
        BetweenLastSeq = SceneSeq;
    };
    // (nothing for a screen the frontend wants no scene between for: its history starts again when it does)
    if (((BetweenQuarters.load(std::memory_order_relaxed) >> (s * 4)) & 15) == 0 || n > 2048 || ShownTexID.size() != n ||
        (GPU3D.RenderDispCnt & (1<<14)) || !CopyLatchedScene(h.Snap[ni]))
    {
        if (sceneWhy)
            fprintf(stderr, "smooth: scene: none kept (quarters %x polygons %u textures %zu rear bitmap %d)\n",
                    BetweenQuarters.load(std::memory_order_relaxed), n, ShownTexID.size(), (int)((GPU3D.RenderDispCnt >> 14) & 1));
        moveOn();
        h.Cur = -1;
        return;
    }
    // (every polygon of its list, translucent ones too, as PairScenePolys() pairs them)
    {
        const KeptScene& k = h.Snap[ni];
        std::vector<ScenePairPoly>& out = h.Polys[ni];
        out.resize(k.List.size());
        for (size_t i = 0; i < k.List.size(); i++)
        {
            ScenePairPoly& q = out[i];
            q.N = 0;
            const long at = (long)(k.List[i] - k.Bank);
            if (at < 0 || at >= (long)k.Polys.size())
                continue;
            const Polygon& p = k.Polys[at];
            if (p.IsShadowMask || p.IsShadow || p.Degenerate || p.NumVertices < 3 || p.NumVertices > 10)
                continue;
            bool ok = true;
            for (u32 v = 0; v < p.NumVertices && ok; v++)
            {
                const long vi = (long)(p.Vertices[v] - k.VtxFirst);
                ok = vi >= 0 && vi < (long)k.Verts.size();
                if (!ok)
                    break;
                const Vertex& vx = k.Verts[vi];
                q.X[v] = (float)vx.HiresPosition[0] / 16.0f;
                q.Y[v] = (float)vx.HiresPosition[1] / 16.0f;
                q.Z[v] = (float)p.FinalZ[v] / 16777216.0f;
                q.S[v] = (float)vx.TexCoords[0] / 16.0f;
                q.T[v] = (float)vx.TexCoords[1] / 16.0f;
                q.W[v] = (float)p.FinalW[v];
            }
            if (!ok)
                continue;
            q.N = (int)p.NumVertices;
            q.Key = (p.Attr & 0x3F0000u) ^ (p.TexParam * 2654435761u) ^ (p.Translucent ? 0x80000000u : 0u);
            // (and its shade, coarsely: a game lays a darker polygon of the floor's own texture over the floor, a
            // railing's shadow. Alike in every other way the two were paired with each other, their colours mixed,
            // and the shadow came out the floor's colour, a light stripe along the railing in every picture between)
            // (tests, MELONDS_NANO_SMOOTH_PAIR_SHADE=0: not)
            {
                static const bool shadeOff = getenv("MELONDS_NANO_SMOOTH_PAIR_SHADE") && getenv("MELONDS_NANO_SMOOTH_PAIR_SHADE")[0] == '0';
                if (!shadeOff && p.NumVertices > 0)
                {
                    u32 r = 0, g = 0, bl = 0;
                    for (u32 v = 0; v < p.NumVertices; v++)
                    {
                        r += (u32)p.Vertices[v]->FinalColor[0];
                        g += (u32)p.Vertices[v]->FinalColor[1];
                        bl += (u32)p.Vertices[v]->FinalColor[2];
                    }
                    // (FinalColor is 9 bits a channel: 8 steps each)
                    const u32 shade = ((r / p.NumVertices) >> 6) | (((g / p.NumVertices) >> 6) << 3) | (((bl / p.NumVertices) >> 6) << 6);
                    q.Key ^= (shade * 0x9E3779B1u) & 0x7FC0FFFFu;
                }
            }
        }
    }
    // A game may draw its scene every frame and move it every other one (Pokemon Black 2's flyovers): the same
    // polygons at the same places again are the scene on show still, not a new one. Taken as new, the pictures drawn
    // were those between a scene and itself, the frontend never came to the third quarter, and of four pictures one
    // stood still. The scene on show and its pictures stay as they are (tests, MELONDS_NANO_SMOOTH_SAME_SCENE=0: off)
    {
        static const bool sameOff = getenv("MELONDS_NANO_SMOOTH_SAME_SCENE") && getenv("MELONDS_NANO_SMOOTH_SAME_SCENE")[0] == '0';
        // (not every polygon need be new: the flyover adds a few to its scene on the frames it does not move the camera)
        bool same = false;
        // (only a game with one 3D screen: one drawing its 3D on both screens in turn, Zelda, has the frontend answer
        // each screen's scene frame by frame, and lost its pictures drawn between when a scene was passed over)
        if (!sameOff && h.Cur >= 0 && BetweenScreens[s ^ 1].Cur < 0 && !h.Polys[ni].empty() && !h.Polys[h.Cur].empty())
        {
            auto key = [](const ScenePairPoly& p)
            {
                u64 k = ((u64)p.Key << 8) ^ (u64)p.N;
                for (int v = 0; v < p.N; v++)
                {
                    // (its texture coordinates too: a figure standing still steps through its sheet of pictures, and a
                    // scene with another picture on it is another scene. Left out, the player turning round in a room
                    // was drawn between with the picture before)
                    u32 bx, by, bs, bt;
                    memcpy(&bx, &p.X[v], 4);
                    memcpy(&by, &p.Y[v], 4);
                    memcpy(&bs, &p.S[v], 4);
                    memcpy(&bt, &p.T[v], 4);
                    k = (k ^ bx) * 0x9E3779B97F4A7C15ull;
                    k = (k ^ by) * 0x9E3779B97F4A7C15ull;
                    k = (k ^ bs) * 0x9E3779B97F4A7C15ull;
                    k = (k ^ bt) * 0x9E3779B97F4A7C15ull;
                }
                return k;
            };
            static thread_local std::vector<u64> was, is;
            was.clear();
            is.clear();
            for (const ScenePairPoly& p : h.Polys[h.Cur])
                if (p.N >= 3)
                    was.push_back(key(p));
            for (const ScenePairPoly& p : h.Polys[ni])
                if (p.N >= 3)
                    is.push_back(key(p));
            std::sort(is.begin(), is.end());
            // (all of the scene on show still there, 199 in 200, and at most one polygon in ten added: where a
            // ship moves over a sea that stands still, Zelda, most polygons are the same and the scene is not)
            size_t still = 0;
            for (const u64 k : was)
                still += std::binary_search(is.begin(), is.end(), k);
            // (every one of them: one polygon moved or changed is a new scene)
            same = !was.empty() && still == was.size() && is.size() * 10 <= was.size() * 11;
        }
        if (same)
        {
            BetweenStill.store(std::min(stillRun + 1, 1000), std::memory_order_relaxed);
            if (sceneWhy)
                fprintf(stderr, "smooth: scene: the same again (%d in a row)\n", stillRun + 1);
            return;
        }
    }
    BetweenStill.store(0, std::memory_order_relaxed);
    if (sceneWhy)
        fprintf(stderr, "smooth: scene f%ld: new (%zu polygons, one before %d)\n", gSmoothLogFrame.load(), h.Polys[ni].size(), h.Cur);
    moveOn();
    const int pi = h.Cur;
    h.Cur = ni;
    h.Prev = pi;
    h.Moves[ni].clear();
    if (pi < 0)
        return;
    // (drawn on the scene thread: here when this is it, else as a job of its own handed over once the
    // scene recorded here is submitted (RenderFrame()), the scheduler lent to it as for a scene. Not
    // later: outside the frame nothing waits for a scene thread holding the scheduler)
    if (SceneThread.joinable() && std::this_thread::get_id() == SceneThread.get_id())
        DrawBetweenPairs(s);
    else if (SceneAsync)
    {
        BetweenPending = s;
        BetweenJobWanted = true;
    }
    else
        DrawBetweenPairs(s);
}

// the pairs of screen s's two latest scenes, and the quarters asked for drawn between them
void VKRenderer3D::DrawBetweenPairs(int s)
{
    static double part[2] = {};
    static long partRuns = 0;
    auto lap = [t = std::chrono::steady_clock::now()](double& acc) mutable
    {
        const auto n2 = std::chrono::steady_clock::now();
        acc += std::chrono::duration<double, std::micro>(n2 - t).count();
        t = n2;
    };
    static bool placed = false;
    if (!placed && SceneThread.joinable() && std::this_thread::get_id() == SceneThread.get_id())
    {
        placed = true;
        SceneThreadOnFastCores();
    }
    ScreenScenes& h = BetweenScreens[s];
    const int ni = h.Cur, pi = h.Prev;
    if (ni < 0 || pi < 0 || ((BetweenQuarters.load(std::memory_order_relaxed) >> (s * 4)) & 15) == 0)
        return;
    const std::vector<ScenePairPoly>& now = h.Polys[ni];
    const std::vector<ScenePairPoly>& then = h.Polys[pi];
    // (the passes after the walk only for a game with one 3D screen: they were made for and measured on those, a room
    // and a flyover under one camera; a game with its 3D on both screens in turn, Zelda, has a scene at the limit of
    // its frame, where their cost showed as frames lost, and was not measured to gain from them)
    // (and the rules for polygons at the screen's edge: made for and measured on a room and a street under one
    // camera; in Zelda, its 3D on both screens in turn, they tripled the made-up content of the top screen)
    BetweenEdgeRules.store(BetweenScreens[s ^ 1].Cur < 0, std::memory_order_relaxed);
    PairScenePolys(now, then, h.Pairs, h.Rot, BetweenScreens[s ^ 1].Cur < 0, h.Moves[pi].size() == then.size() * 2 ? &h.Moves[pi] : nullptr,
                   &h.Moves[ni]);
    h.Rot.resize(now.size(), 0);
    // (tests, MELONDS_NANO_SMOOTH_PAIR_LOG=X0:Y0:X1:Y1, DS pixels: the polygons over that box, their partners, how far
    // apart, the loop's start taken and both vertex lists, for every pairing)
    {
        static float box[4] = {0, 0, -1, -1};
        static bool read = false;
        static long call = 0;
        if (!read)
        {
            read = true;
            if (const char* e = getenv("MELONDS_NANO_SMOOTH_PAIR_LOG"))
                sscanf(e, "%f:%f:%f:%f", &box[0], &box[1], &box[2], &box[3]);
        }
        call++;
        if (box[2] >= box[0])
        {
            auto over = [&](const ScenePairPoly& p)
            {
                float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                for (int v = 0; v < p.N; v++)
                {
                    x0 = std::min(x0, p.X[v]); x1 = std::max(x1, p.X[v]);
                    y0 = std::min(y0, p.Y[v]); y1 = std::max(y1, p.Y[v]);
                }
                return p.N >= 3 && x1 >= box[0] && x0 <= box[2] && y1 >= box[1] && y0 <= box[3];
            };
            auto verts = [](const ScenePairPoly& p)
            {
                std::string t;
                char b[64];
                for (int v = 0; v < p.N; v++)
                {
                    snprintf(b, sizeof(b), " (%.1f,%.1f st %.0f,%.0f)", p.X[v], p.Y[v], p.S[v], p.T[v]);
                    t += b;
                }
                return t;
            };
            fprintf(stderr, "pairlog: call %ld screen %d: %zu polygons now, %zu then\n", call, s, now.size(), then.size());
            for (size_t i = 0; i < now.size(); i++)
            {
                if (!over(now[i]))
                    continue;
                const int o = i < h.Pairs.size() ? h.Pairs[i] : -1;
                fprintf(stderr, "pairlog:  now %zu key %08x ->%d rot %d:%s\n", i, now[i].Key, o, o >= 0 ? h.Rot[i] : -1, verts(now[i]).c_str());
                if (o >= 0)
                    fprintf(stderr, "pairlog:   then %d key %08x:%s\n", o, then[o].Key, verts(then[o]).c_str());
            }
        }
    }
    lap(part[0]);
    const int quarters = (BetweenQuarters.load(std::memory_order_relaxed) >> (s * 4)) & 15;
    u32 done = 0;
    // (tests, MELONDS_NANO_SMOOTH_REDRAW_ORDER=1: the three quarters drawn first, the quarter last)
    static const bool backwards = getenv("MELONDS_NANO_SMOOTH_REDRAW_ORDER") && getenv("MELONDS_NANO_SMOOTH_REDRAW_ORDER")[0] == '1';
    // A cut: the game shows another place from one frame to the next, a door, a flight of stairs between two maps.
    // The two scenes have nothing to do with each other, yet polygons of the same look pair up across them, and the
    // pictures between were the one scene's polygons flying to the other's places: shards over the whole screen for
    // three pictures. Told by the pairs: under 4 in 10 of the polygons paired, or the pairs' usual move over 32
    // pixels. The pictures between are then the later scene itself (the cut comes a few hundredths of a second
    // early, and is clean)
    // (tests, MELONDS_NANO_SMOOTH_CUT=0: not looked for)
    bool cut = false;
    {
        static const bool cutOff = getenv("MELONDS_NANO_SMOOTH_CUT") && getenv("MELONDS_NANO_SMOOTH_CUT")[0] == '0';
        static const bool cutLog = getenv("MELONDS_NANO_SMOOTH_STILL_LOG") != nullptr;
        static thread_local std::vector<float> moves;
        moves.clear();
        size_t polys = 0;
        for (size_t i = 0; i < now.size(); i++)
        {
            if (now[i].N < 3)
                continue;
            polys++;
            const int o = i < h.Pairs.size() ? h.Pairs[i] : -1;
            if (o < 0 || (size_t)o >= then.size() || then[o].N != now[i].N)
                continue;
            float mx = 0.0f, my = 0.0f;
            for (int v = 0; v < now[i].N; v++)
            {
                const int w2 = (v + h.Rot[i]) % now[i].N;
                mx += now[i].X[v] - then[o].X[w2];
                my += now[i].Y[v] - then[o].Y[w2];
            }
            moves.push_back(std::max(std::abs(mx), std::abs(my)) / (float)now[i].N);
        }
        size_t thenPolys = 0;
        for (const ScenePairPoly& q : then)
            thenPolys += q.N >= 3;
        float usual = 0.0f;
        if (!moves.empty())
        {
            std::nth_element(moves.begin(), moves.begin() + moves.size() / 2, moves.end());
            usual = moves[moves.size() / 2];
        }
        const size_t most = std::max(polys, thenPolys);
        cut = !cutOff && most >= 8 && (moves.size() * 10 < most * 4 || usual > 32.0f);
        if (cutLog && (cut || moves.size() * 10 < most * 7 || usual > 12.0f))
            fprintf(stderr, "smooth: scene: %s (%zu of %zu polygons paired, %zu before; usual move %.1f px)\n", cut ? "CUT" : "nearly a cut", moves.size(),
                    polys, thenPolys, usual);
    }
    for (int qi = 1; qi <= 3; qi++)
        if (const int q = backwards ? 4 - qi : qi; (quarters >> q) & 1)
            if (DrawBetweenInto(h.Snap[pi], h.Snap[ni], h.Pairs.data(), h.Rot.data(), (u32)h.Pairs.size(), cut ? 1.0f : q * 0.25f, BetweenMid[s][q - 1], true))
                done |= 1u << q;
    lap(part[1]);
    if ((++partRuns % 120) == 0)
    {
        if (RedrawLogOn())
            fprintf(stderr, "smooth: between scenes: pair %.0f draws %.0f us (cpu %d)\n", part[0] / 120, part[1] / 120, sched_getcpu());
        for (double& x : part)
            x = 0.0;
    }
    std::lock_guard<std::mutex> lock(SnapLock);
    if (BetweenLastSeq == h.Snap[ni].Seq)
        BetweenDone[s] = done;
}

void VKRenderer3D::SetSceneThreadAlways(bool on)
{
    if (on == SceneAlways)
        return;
    SceneAlways = on;
    if (on)
    {
        SceneAlwaysMode = SceneMode;
        if (SceneMode != Scene_Off)
        {
            SceneMode = Scene_On;
            SceneAsync = true;
        }
    }
    else
        SceneMode = SceneAlwaysMode;
}

void VKRenderer3D::SetBetweenAuto(bool on, int quarters)
{
    if (on)
        SnapWanted = true;
    // (the scenes, and those drawn between them, on the scene thread whatever the frames cost: on the
    // emulation thread they pushed the Zelda intro's heavy frames past the period; the mode as it was
    // once the drawing between stops)
    if (on && !BetweenAuto.load(std::memory_order_relaxed))
    {
        BetweenSceneMode = SceneMode;
        if (SceneMode != Scene_Off)
        {
            SceneMode = Scene_On;
            SceneAsync = true;
        }
    }
    else if (!on && BetweenAuto.load(std::memory_order_relaxed))
    {
        if (!SceneAlways)
            SceneMode = BetweenSceneMode;
        SnapWanted = false;
        std::lock_guard<std::mutex> lock(SnapLock);
        BetweenDone[0] = BetweenDone[1] = 0;
        BetweenScreens[0].Cur = BetweenScreens[1].Cur = -1;
    }
    BetweenQuarters.store(quarters, std::memory_order_relaxed);
    BetweenAuto.store(on, std::memory_order_relaxed);
}

Vulkan::Image* VKRenderer3D::BetweenPictureBefore(int k, int q)
{
    std::lock_guard<std::mutex> lock(SnapLock);
    if (k < 0 || k > 1 || q < 1 || q > 3 || !((BetweenDoneBefore[k] >> q) & 1))
        return nullptr;
    return &BetweenMidBefore[k][q - 1];
}

Vulkan::Image* VKRenderer3D::BetweenPicture(int k, int q, int& lastScreen, u64& lastSeq)
{
    std::lock_guard<std::mutex> lock(SnapLock);
    lastScreen = BetweenLastScreen;
    lastSeq = BetweenLastSeq;
    if (k < 0 || k > 1 || q < 1 || q > 3 || !((BetweenDone[k] >> q) & 1))
        return nullptr;
    return &BetweenMid[k][q - 1];
}

// the scene b with its polygons that pair with a's put t of the way from a's place, drawn into pic;
// inJob: on the scene thread right after a scene was recorded (nothing to stop or wait for)
bool VKRenderer3D::DrawBetweenInto(const KeptScene& a, const KeptScene& b, const int* pairOf, const u8* rot, u32 n, float t,
                                   Vulkan::Image& pic, bool inJob)
{
    static double tus[8] = {};
    static long calls = 0;
    auto clk = [] { return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    double c0 = clk(), c1;
    KeptScene& m = BetweenScene;
    // (copied whole once for a pair of frames; every polygon that pairs is rewritten below for each
    // moment, the others stay the later frame's)
    // (the polygons added for the moment before, BetweenLeaving, taken off again)
    if ((BetweenAdded || BetweenSplitMade) && m.Polys.size() >= b.Polys.size() && m.Verts.size() >= b.Verts.size())
    {
        // (and the polygons given a corner more, BetweenSplits, as the later frame has them)
        if (BetweenFromSeq == a.Seq && BetweenToSeq == b.Seq)
            for (const BetweenSplit& sp : BetweenSplits)
                if (sp.Poly < m.Polys.size() && sp.Poly < b.Polys.size())
                    m.Polys[sp.Poly] = b.Polys[sp.Poly];
        m.Polys.resize(b.Polys.size());
        m.Verts.resize(b.Verts.size());
        m.List = b.List;       // (the added ones stand first in it)
        m.TexID.resize(b.TexID.size());
        m.TexLayer.resize(b.TexLayer.size());
        m.Reg.NumPolygons = b.Reg.NumPolygons;
    }
    BetweenAdded = 0;
    BetweenSplitMade = false;
    if (BetweenFromSeq != a.Seq || BetweenToSeq != b.Seq || m.Polys.size() != b.Polys.size() || m.Verts.size() != b.Verts.size())
    {
        m.Bank = b.Bank;
        m.VtxFirst = b.VtxFirst;
        m.Polys = b.Polys;
        m.Verts = b.Verts;
        m.List = b.List;
        m.Reg = b.Reg;
        m.TexID = b.TexID;
        m.TexLayer = b.TexLayer;
        m.PreBank = b.PreBank;
        // (the clear plane fully see-through: where no polygon reaches in the scene between (a polygon the
        // screen's edge cuts, its new edge mixed between two cuts), the picture keeps what the frontend
        // has there instead of the clear colour, SmoothRedrawCS)
        // (an opaque clear plane keeps the least alpha above none, its colour with it: the painter shows that
        // colour there as the game does, a room's black surround, SmoothPaint.glsl)
        m.Reg.ClearAttr1 = (m.Reg.ClearAttr1 & ~(0x1Fu << 16)) | ((b.Reg.ClearAttr1 >> 16) & 0x1Fu ? 1u << 16 : 0u);
        BetweenFromSeq = a.Seq;
        BetweenToSeq = b.Seq;
    }
    c1 = clk(); tus[6] += c1 - c0; c0 = c1;
    // (the pairs of vertices and polygons, found once for the two frames: then each moment is a
    // run of integer mixes)
    if (BetweenMapFor != std::make_pair(a.Seq, b.Seq))
    {
        BetweenMapFor = std::make_pair(a.Seq, b.Seq);
        BetweenVerts.clear();
        BetweenSplits.clear();
        BetweenMeets.clear();
        BetweenPolys.clear();
        struct ListMove { float HX, HY, FX, FY, Has; };
        std::vector<ListMove> listMove(std::min<u32>(std::min<u32>(b.Reg.NumPolygons, n), (u32)b.List.size()), ListMove {0, 0, 0, 0, 0});
        BetweenOwnMove.clear();
        BetweenWhy.assign(b.Polys.size(), 0);
        BetweenUsedA.assign(a.Polys.size(), 0);
        BetweenLeaving.clear();
        std::vector<u8> seenVtx(b.Verts.size(), 0);
        const u32 nb = std::min<u32>(std::min<u32>(b.Reg.NumPolygons, n), (u32)b.List.size());
        auto polyOf = [](const KeptScene& k, u32 i) -> long
        {
            const long at = (long)(k.List[i] - k.Bank);
            return at >= 0 && at < (long)k.Polys.size() ? at : -1;
        };
        // (a polygon's corners point into the core's vertex memory, which the core fills again every frame, a bank
        // for the even frames and one for the odd. What the kept scenes hold is their own copy (Verts). Every corner
        // is read from the copy: through the pointer the earlier scene's corners were whatever the core had put
        // there since. That goes unseen while the earlier scene is the frame before, its bank still whole; after a
        // scene had stood still for a while, the first step of a walk, the corners read were another frame's, and
        // the edge rules sent polygons across the whole screen for three pictures)
        auto vertexOf = [](const KeptScene& k, const Vertex* v) -> long
        {
            if (!k.Verts.empty() && v >= k.Verts.data() && v < k.Verts.data() + k.Verts.size())
                return (long)(v - k.Verts.data());
            const long at = (long)(v - k.VtxFirst);
            return at >= 0 && at < (long)k.Verts.size() ? at : -1;
        };
        auto kept = [](const KeptScene& k, const Vertex* v) -> const Vertex*
        {
            const long at = (long)(v - k.VtxFirst);
            return at >= 0 && at < (long)k.Verts.size() ? &k.Verts[at] : v;
        };
        auto SA = [&](const Vertex* v) { return kept(a, v); };
        auto SB = [&](const Vertex* v) { return kept(b, v); };
        // Whether the scene moves little, a room or a street scrolling under a walk (its polygons' usual move 4 pixels
        // or less): all that is done below for polygons the screen's edge cuts is for such scenes. Under a camera
        // sweeping 10 pixels a scene, Black 2's flyover, the same rules tore the trees and the ground apart (the
        // checker's made-up content 67 px a picture -> 5318) and cost 4 frames a second; there, and in every other
        // game's fast scenes, the polygons at the edge are mixed and moved as before
        // (tests, MELONDS_NANO_SMOOTH_EDGE_ANY=1: whatever the move)
        // (tests, MELONDS_NANO_SMOOTH_EDGE_ONLY=LO:HI: the edge rules only for the polygons LO to HI-1 of the list)
        static int edgeLo = 0, edgeHi = 1 << 30;
        static bool edgeOnlyRead = false;
        if (!edgeOnlyRead)
        {
            edgeOnlyRead = true;
            if (const char* e = getenv("MELONDS_NANO_SMOOTH_EDGE_ONLY"))
                sscanf(e, "%d:%d", &edgeLo, &edgeHi);
        }
        s32 sceneMoveX = 0, sceneMoveY = 0;     // (the pairs' usual move with its sign, earlier place less later, 1/16 px)
        bool sceneSmall = false;
        {
            static const bool edgeAny = getenv("MELONDS_NANO_SMOOTH_EDGE_ANY") && getenv("MELONDS_NANO_SMOOTH_EDGE_ANY")[0] == '1';
            static thread_local std::vector<s32> mxs, mys, sxs, sys;
            mxs.clear();
            mys.clear();
            sxs.clear();
            sys.clear();
            for (u32 i = 0; i < nb; i++)
            {
                const int ai = pairOf[i];
                if (ai < 0 || (u32)ai >= a.Reg.NumPolygons || (u32)ai >= a.List.size())
                    continue;
                const long ib = polyOf(b, i), ia = polyOf(a, (u32)ai);
                if (ib < 0 || ia < 0 || b.Polys[ib].NumVertices != a.Polys[ia].NumVertices || b.Polys[ib].NumVertices < 1)
                    continue;
                const u32 nv = b.Polys[ib].NumVertices;
                const Vertex* vb = b.Polys[ib].Vertices[0];
                const Vertex* va = a.Polys[ia].Vertices[rot[i] % nv];
                mxs.push_back(std::abs(va->HiresPosition[0] - vb->HiresPosition[0]));
                mys.push_back(std::abs(va->HiresPosition[1] - vb->HiresPosition[1]));
                sxs.push_back(va->HiresPosition[0] - vb->HiresPosition[0]);
                sys.push_back(va->HiresPosition[1] - vb->HiresPosition[1]);
            }
            if (!mxs.empty())
            {
                std::nth_element(mxs.begin(), mxs.begin() + mxs.size() / 2, mxs.end());
                std::nth_element(mys.begin(), mys.begin() + mys.size() / 2, mys.end());
                // (up to 16 pixels a frame: a camera that jumps on, 12 pixels in one frame inside a house, left a line
                // along the bottom edge under the old limit of 4. Tests, MELONDS_NANO_SMOOTH_EDGE_MOVE=PIXELS)
                static const int moveMax = (getenv("MELONDS_NANO_SMOOTH_EDGE_MOVE") ? atoi(getenv("MELONDS_NANO_SMOOTH_EDGE_MOVE")) : 16) * 16;
                sceneSmall = mxs[mxs.size() / 2] <= moveMax && mys[mys.size() / 2] <= moveMax;
                BetweenUsual[0] = mxs[mxs.size() / 2];
                BetweenUsual[1] = mys[mys.size() / 2];
                std::nth_element(sxs.begin(), sxs.begin() + sxs.size() / 2, sxs.end());
                std::nth_element(sys.begin(), sys.begin() + sys.size() / 2, sys.end());
                sceneMoveX = sxs[sxs.size() / 2];
                sceneMoveY = sys[sys.size() / 2];
            }
            sceneSmall = (sceneSmall && BetweenEdgeRules.load(std::memory_order_relaxed)) || edgeAny;
            BetweenUsual[2] = sceneSmall;
        }
        // A corner on the screen's edge is where the edge cuts a side. Where the earlier frame's polygon has the same
        // side cut by the same edge, the two cuts answer each other and go corner with corner, as inside corners
        // do: the cut then runs along the side by that side's own move. (Moved by the polygon's one mean move, the
        // cut of a long wall running into the distance stood a pixel off its neighbour's: a bright line of what is
        // behind the wall, down its whole length, in every picture between.) nm: the inside corners that answer,
        // by their places in the two polygons
        // (tests, MELONDS_NANO_SMOOTH_EDGE_PAIR=0: off)
        static const bool edgePairOff = getenv("MELONDS_NANO_SMOOTH_EDGE_PAIR") && getenv("MELONDS_NANO_SMOOTH_EDGE_PAIR")[0] == '0';
        // (tests, MELONDS_NANO_SMOOTH_EDGE_CORNERS=0: no corner goes with a partner of its own, all by the mean move)
        static const bool edgeCornersOff = getenv("MELONDS_NANO_SMOOTH_EDGE_CORNERS") && getenv("MELONDS_NANO_SMOOTH_EDGE_CORNERS")[0] == '0';
        auto edgeOf = [](const Vertex* v) -> int
        {
        // (a corner the edge cut lies ON the edge, at 0 or at 256 / 192, within 3/16 of a pixel: the core leaves some
        // at 191.9. By whole pixels a roof's own corner in the screen's last column counted as a cut, was held there,
        // and the roof drew a streak from it; taken exactly, the strips along a railing cut at 191.9 were not cut
        // polygons at all and a gap opened beside the railing)
            // (1 left, 2 right, 4 top, 8 bottom)
            return (v->HiresPosition[0] <= 3 ? 1 : 0) | (v->HiresPosition[0] >= 256 * 16 - 3 ? 2 : 0) | (v->HiresPosition[1] <= 3 ? 4 : 0) |
                   (v->HiresPosition[1] >= 192 * 16 - 3 ? 8 : 0);
        };
        // Whether the earlier frame has ANOTHER polygon lying beyond a corner, toward the screen's edge the corner has
        // since come to: the polygon's neighbour there, which the later frame no longer has (it has left the screen).
        // Then the picture between needs that neighbour's strip, and the nearest to it is the polygon itself held on
        // the edge with its texture running on (a tiled ground). Without one the polygon simply ends there (a far
        // hill's top under the sky) and its corner goes with its partner
        auto beyondThen = [&](const Polygon* partner, const Vertex* va, int edge, const Vertex* vb) -> bool
        {
            // (how far the corner came: a neighbour moved as far that still has a corner on the screen has not left)
            const s32 mvx = vb->HiresPosition[0] - va->HiresPosition[0], mvy = vb->HiresPosition[1] - va->HiresPosition[1];
            const u32 na = std::min<u32>(a.Reg.NumPolygons, (u32)a.List.size());
            for (u32 q = 0; q < na; q++)
            {
                const long ia = polyOf(a, q);
                if (ia < 0 || &a.Polys[ia] == partner || a.Polys[ia].NumVertices < 3 || a.Polys[ia].NumVertices > 10)
                    continue;
                const Polygon& o = a.Polys[ia];
                bool shares = false, stays = false;
                s64 cx = 0, cy = 0;
                for (u32 k = 0; k < o.NumVertices; k++)
                {
                    const Vertex* v = SA(o.Vertices[k]);
                    shares = shares || (std::abs(v->HiresPosition[0] - va->HiresPosition[0]) <= 8 && std::abs(v->HiresPosition[1] - va->HiresPosition[1]) <= 8);
                    cx += v->HiresPosition[0];
                    cy += v->HiresPosition[1];
                    // (where the corner's move puts this one: more than half a pixel inside that edge still)
                    const s32 nx = v->HiresPosition[0] + mvx, ny = v->HiresPosition[1] + mvy;
                    stays = stays || ((edge & 1) && nx > 8) || ((edge & 2) && nx < 256 * 16 - 8) || ((edge & 4) && ny > 8) || ((edge & 8) && ny < 192 * 16 - 8);
                }
                // (a neighbour the later frame still shows, a strip of sky above a roof's top: nothing is missing
                // between, and the corner goes with its partner. Only one that has left the screen altogether counts)
                if (!shares || stays)
                    continue;
                cx /= o.NumVertices;
                cy /= o.NumVertices;
                if (((edge & 1) && cx < va->HiresPosition[0] - 8) || ((edge & 2) && cx > va->HiresPosition[0] + 8) ||
                    ((edge & 4) && cy < va->HiresPosition[1] - 8) || ((edge & 8) && cy > va->HiresPosition[1] + 8))
                    return true;
            }
            return false;
        };
        auto pairEdgeCorners = [&](const Polygon& pb, const Polygon& pa, int nm, const int* bIdx, const int* aIdx, double ownX, double ownY)
        {
            if (edgePairOff)
                return;
            const int nB = (int)pb.NumVertices, nA = (int)pa.NumVertices;
            // (per corner of the later polygon and per side of it, the earlier frame's cut found: -1 none, -2 the one
            // the corner was given, else that vertex)
            long sideCut[10][2];
            for (auto& sc : sideCut)
                sc[0] = sc[1] = -1;
            for (int m = 0; m < nm; m++)
                for (int step = -1; step <= 1; step += 2)
                {
                    const int kb = (bIdx[m] + nB + step) % nB, ka = (aIdx[m] + nA + step) % nA;
                    const Vertex* eb = SB(pb.Vertices[kb]);
                    // (the earlier polygon's corner beside the partner the same way round: the same side. Either way
                    // round it took the cut of the polygon's other side: a streak from the screen's edge across a house)
                    const Vertex* ea = SA(pa.Vertices[ka]);
                    const int onB = edgeOf(eb), onA = edgeOf(ea);
                    if (onB == 0 && onA == 0)
                        continue;
                    // (neither may be a corner that has its partner already)
                    bool taken = false;
                    for (int q = 0; q < nm; q++)
                        taken = taken || bIdx[q] == kb || aIdx[q] == ka;
                    if (taken)
                        continue;
                    // A corner inside the screen now against a cut then, or the other way round: the side's own corner
                    // has come onto the screen across that edge, or left over it. The two lie on the same side and go
                    // together, from the cut to the corner. (Moved by what lies around it, a corner just in from the
                    // bottom beside the screen's corner went 5 pixels sideways, and the strips along a railing opened.)
                    // Only a corner within 6 pixels of that edge, and tests MELONDS_NANO_SMOOTH_EDGE_CROSS=0: not
                    if (onB != onA)
                    {
                        // (OFF unless MELONDS_NANO_SMOOTH_EDGE_CROSS=1: tried at the lookout's railing, frames 238-245:
                        // 1012 + 254 px became 1909 + 644)
                        // (OFF by default again. =2: only the corner that has LEFT, a cut now against the side's own corner inside
                        // the screen then; run on along its side instead, the cut went past where the side ends, 12
                        // pixels down the edge. =0 off, =1 also the corner that has come in)
                        static const int crossMode = getenv("MELONDS_NANO_SMOOTH_EDGE_CROSS") ? atoi(getenv("MELONDS_NANO_SMOOTH_EDGE_CROSS")) : 0;
                        const bool crossOff = crossMode == 0 || (crossMode == 2 && onB == 0);
                        const int edge = onB | onA;
                        const Vertex* in = onB == 0 ? eb : ea;
                        const bool near = ((edge & 1) && in->HiresPosition[0] <= 96) || ((edge & 2) && in->HiresPosition[0] >= 256 * 16 - 96) ||
                                          ((edge & 4) && in->HiresPosition[1] <= 96) || ((edge & 8) && in->HiresPosition[1] >= 192 * 16 - 96);
                        if (crossOff || (onB != 0 && onA != 0) || !near)
                            continue;
                    }
                    const long ib2 = vertexOf(b, eb), ia2 = vertexOf(a, ea);
                    if (ib2 < 0 || ia2 < 0)
                        continue;
                    // (a cut that jumps along the edge is another side's)
                    if (std::abs(ea->HiresPosition[0] - eb->HiresPosition[0]) > 256 || std::abs(ea->HiresPosition[1] - eb->HiresPosition[1]) > 256)
                        continue;
                    // (and a cut answers a cut only where the side's run puts it: the side, from the corner that has its
                    // partner to the cut, moved by the polygon's own move, cuts the edge at a place that can be worked
                    // out; an earlier cut more than 2 pixels from there is another side's. A strip's cut 1 pixel
                    // above its bottom corner was paired with one 9 pixels down the edge)
                    if (onB != 0 && onA == onB && (onB == 1 || onB == 2 || onB == 4 || onB == 8))
                    {
                        const Vertex* mb = SB(pb.Vertices[bIdx[m]]);
                        const int ax = (onB & 3) ? 0 : 1, ay = ax ^ 1;
                        const double own[2] = {ownX, ownY};
                        const double den = (double)(eb->HiresPosition[ax] - mb->HiresPosition[ax]);
                        double want = eb->HiresPosition[ay] + own[ay];
                        if (std::abs(den) >= 16.0)
                            want -= own[ax] / den * (double)(eb->HiresPosition[ay] - mb->HiresPosition[ay]);
                        if (std::abs((double)ea->HiresPosition[ay] - want) > 32.0)
                            continue;
                    }
                    // One corner now, and the earlier frame has other cuts for it than the one it was given: the polygon's
                    // own corner has just come onto the screen, before that the edge cut both its sides, and the polygons
                    // that share the corner each had cuts of their own, three places along the edge for the one corner.
                    // Given one of them for all, a side ran to another polygon's cut, 3 pixels along the edge: a wedge up
                    // the whole side. Each side's cut is noted, and the polygon gets corners of its own for them in the
                    // pictures between (BetweenSplits)
                    // (tests, MELONDS_NANO_SMOOTH_EDGE_SPLIT=0: the first cut found, for every polygon)
                    const int sideAt = step > 0 ? 0 : 1;
                    if (seenVtx[ib2])
                    {
                        static const bool splitOff = getenv("MELONDS_NANO_SMOOTH_EDGE_SPLIT") && getenv("MELONDS_NANO_SMOOTH_EDGE_SPLIT")[0] == '0';
                        if (splitOff || onB == 0 || onA != onB)
                            continue;
                        long had = -1;
                        for (size_t q = BetweenVerts.size(); q-- > 0;)
                            if (BetweenVerts[q].B == (u32)ib2)
                            {
                                had = (long)BetweenVerts[q].A;
                                break;
                            }
                        if (had < 0)
                            continue;
                        sideCut[kb][sideAt] = had == ia2 ? -2 : ia2;
                        continue;
                    }
                    sideCut[kb][sideAt] = -2;
                    seenVtx[ib2] = 1;
                    BetweenVerts.push_back({(u32)ib2, (u32)ia2, false});
                }
            const long ipb = (long)(&pb - b.Polys.data());
            if (ipb < 0 || ipb >= (long)b.Polys.size())
                return;
            for (int kb = 0; kb < nB && kb < 10; kb++)
            {
                long first = sideCut[kb][0], second = sideCut[kb][1];
                if (first == -1)
                {
                    first = second;
                    second = -1;
                }
                if (second == first)
                    second = -1;
                if (first == -1 || (first == -2 && second == -1))
                    continue;
                const long ib2 = vertexOf(b, SB(pb.Vertices[kb]));
                if (ib2 < 0 || nB + (second != -1 ? 1 : 0) > 10)
                    continue;
                BetweenSplits.push_back({(u32)ipb, (u32)kb, (u32)ib2, (s32)first, (s32)second});
            }
        };
        for (u32 i = 0; i < nb; i++)
        {
            const int ai = pairOf[i];
            if (ai < 0 || (u32)ai >= a.Reg.NumPolygons || (u32)ai >= a.List.size())
                continue;
            const long ib = polyOf(b, i), ia = polyOf(a, (u32)ai);
            if (ib < 0 || ia < 0)
                continue;
            const Polygon* pb = &b.Polys[ib];
            const Polygon* pa = &a.Polys[ia];
            if (pb->NumVertices != pa->NumVertices || pb->NumVertices < 1 || pb->NumVertices > 10)
                continue;
            const u32 nv = pb->NumVertices, r = rot[i] % nv;
            // A pair that moves 8 pixels unlike the scene, in a scene that moves little: not the same polygon but its
            // twin a tile along, a roof's small tile at the screen's corner taken for the next one over and drawn
            // sliding 11 pixels sideways. Its inside corners decide (a cut runs along the edge on its own). Dropped: the
            // polygon is placed as one without a pair
            // (tests, MELONDS_NANO_SMOOTH_PAIR_FAR=0: kept)
            if (sceneSmall)
            {
                static const bool farOff = getenv("MELONDS_NANO_SMOOTH_PAIR_FAR") && getenv("MELONDS_NANO_SMOOTH_PAIR_FAR")[0] == '0';
                s64 dx = 0, dy = 0;
                int cnt = 0;
                for (u32 j = 0; j < nv; j++)
                {
                    const Vertex* vb = SB(pb->Vertices[j]);
                    const Vertex* va = SA(pa->Vertices[(j + r) % nv]);
                    if (vb->HiresPosition[0] <= 3 || vb->HiresPosition[0] >= 256 * 16 - 3 || vb->HiresPosition[1] <= 3 || vb->HiresPosition[1] >= 192 * 16 - 3 ||
                        va->HiresPosition[0] <= 3 || va->HiresPosition[0] >= 256 * 16 - 3 || va->HiresPosition[1] <= 3 || va->HiresPosition[1] >= 192 * 16 - 3)
                        continue;
                    dx += va->HiresPosition[0] - vb->HiresPosition[0];
                    dy += va->HiresPosition[1] - vb->HiresPosition[1];
                    cnt++;
                }
                // (3 pixels now, MELONDS_NANO_SMOOTH_PAIR_FAR_PX; at 5 the centre of the same bin's mouth still kept a partner 4.9 pixels off: at 8 a bin's side coming in over the bottom edge kept the
                // partner one face round, 6.2 pixels sideways, and the corners beside it, finding nothing alike around
                // them, stood still: streaks of the floor across the bin's mouth)
                static const int farMax = (getenv("MELONDS_NANO_SMOOTH_PAIR_FAR_PX") ? atoi(getenv("MELONDS_NANO_SMOOTH_PAIR_FAR_PX")) : 3) * 16;
                // (ONLY a pair the screen's edge cuts, in either frame: that is where a tile or a face gets its neighbour for
                // a partner. A thing that stays put on the screen while the scene runs past, the player's own sprite
                // with the camera following, moves 6 pixels unlike the scene and is rightly paired: dropped, it was
                // carried along with the ground and thrown back every second frame, 5 pixels of judder)
                bool edgePair = false;
                for (u32 j = 0; j < nv && !edgePair; j++)
                    edgePair = edgeOf(SB(pb->Vertices[j])) != 0 || edgeOf(SA(pa->Vertices[(j + r) % nv])) != 0;
                // (in a scene that moves 2 pixels or more the limit goes by the scene's way: a thing nearer the camera
                // than the ground, a tree's crown, moves the same way and further, 9 pixels where the ground moves 5 with
                // the player running, and is rightly paired; dropped at 3 pixels it lagged the picture by 3.6 for a
                // frame, off its own shadow. A wrong partner lies off to the side or behind: over 3 pixels across the
                // scene's way, under 0.4 of its move along it, or over 2.5 times it)
                bool farPair = false;
                if (cnt > 0)
                {
                    const double px = (double)(dx / cnt), py = (double)(dy / cnt), len = std::hypot((double)sceneMoveX, (double)sceneMoveY);
                    if (len < 32.0)
                        farPair = std::abs(px - sceneMoveX) > farMax || std::abs(py - sceneMoveY) > farMax;
                    else
                    {
                        const double along = (px * sceneMoveX + py * sceneMoveY) / len, across = std::abs(px * sceneMoveY - py * sceneMoveX) / len;
                        farPair = across > farMax || along < 0.4 * len - 16.0 || along > 2.5 * len + farMax;
                    }
                }
                if (!farOff && edgePair && farPair)
                    continue;
                // (a SMALL polygon, 16 pixels at most each way, whose corners do not move together, 1.5 pixels apart or more:
                // a face of a small round thing paired with the face next to it, turned: the sides of a bin, all with the
                // same texture, with the player running past: a stripe of floor down the bin for three pictures. A small
                // polygon keeps its shape from one frame to the next)
                // (tests, MELONDS_NANO_SMOOTH_PAIR_RIGID=0: kept)
                {
                    static const bool rigidOff = getenv("MELONDS_NANO_SMOOTH_PAIR_RIGID") && getenv("MELONDS_NANO_SMOOTH_PAIR_RIGID")[0] == '0';
                    s32 x0 = 1 << 30, x1 = -(1 << 30), y0 = 1 << 30, y1 = -(1 << 30), mx0 = 1 << 30, mx1 = -(1 << 30), my0 = 1 << 30, my1 = -(1 << 30);
                    for (u32 j = 0; j < nv; j++)
                    {
                        const Vertex* vb = SB(pb->Vertices[j]);
                        const Vertex* va = SA(pa->Vertices[(j + r) % nv]);
                        x0 = std::min(x0, vb->HiresPosition[0]); x1 = std::max(x1, vb->HiresPosition[0]);
                        y0 = std::min(y0, vb->HiresPosition[1]); y1 = std::max(y1, vb->HiresPosition[1]);
                        const s32 mx = va->HiresPosition[0] - vb->HiresPosition[0], my = va->HiresPosition[1] - vb->HiresPosition[1];
                        mx0 = std::min(mx0, mx); mx1 = std::max(mx1, mx);
                        my0 = std::min(my0, my); my1 = std::max(my1, my);
                    }
                    if (!rigidOff && !edgePair && x1 - x0 <= 256 && y1 - y0 <= 256 && (mx1 - mx0 >= 24 || my1 - my0 >= 24))
                        continue;
                }
                // (a pair inside the screen: dropped when its corners' texture coordinates differ between the two frames
                // too, it moves 5 pixels unlike the scene, and it does move: a lamp's head coming in at the top with the
                // player running had one small face paired with another face of the lamp, 8.7 pixels the wrong way, and
                // every corner around it followed. The player's own sprite stepping through its walk has other
                // coordinates too, and stands still on the screen: kept)
                if (!farOff && !edgePair && cnt > 0)
                {
                    bool texOther = false;
                    for (u32 j = 0; j < nv && !texOther; j++)
                    {
                        const Vertex* vb = SB(pb->Vertices[j]);
                        const Vertex* va = SA(pa->Vertices[(j + r) % nv]);
                        texOther = std::abs(va->TexCoords[0] - vb->TexCoords[0]) > 8 || std::abs(va->TexCoords[1] - vb->TexCoords[1]) > 8;
                    }
                    // (not a sheet of pictures stepped through: every corner's coordinates changed by the same amount, the
                    // player's sprite taking its next pose while the camera swings: dropped there it was set down 3
                    // pixels off for one picture at each step of its run)
                    if (texOther)
                    {
                        const s32 ds0 = SA(pa->Vertices[r % nv])->TexCoords[0] - SB(pb->Vertices[0])->TexCoords[0];
                        const s32 dt0 = SA(pa->Vertices[r % nv])->TexCoords[1] - SB(pb->Vertices[0])->TexCoords[1];
                        bool sheet = true;
                        for (u32 j = 1; j < nv && sheet; j++)
                        {
                            const Vertex* vb = SB(pb->Vertices[j]);
                            const Vertex* va = SA(pa->Vertices[(j + r) % nv]);
                            sheet = std::abs(va->TexCoords[0] - vb->TexCoords[0] - ds0) <= 8 && std::abs(va->TexCoords[1] - vb->TexCoords[1] - dt0) <= 8;
                        }
                        texOther = !sheet;
                    }
                    const s64 mx2 = dx / cnt, my2 = dy / cnt;
                    if (texOther && (std::abs(mx2) > 16 || std::abs(my2) > 16) && (std::abs(mx2 - sceneMoveX) > 80 || std::abs(my2 - sceneMoveY) > 80))
                        continue;
                }
                // (and a pair whose cut does not lie where its side's run puts it: a fan of triangles on the screen's
                // edge, one paired with the next one round, its two cuts 6 and 10 pixels down the edge from their own.
                // The side from an inside corner to the cut, moved by the inside corners' move, cuts the edge at a place
                // that can be worked out; 4 pixels off it, and more for a side that runs flat along the edge, is
                // another polygon's cut)
                bool cutFar = false;
                for (u32 j = 0; j < nv && cnt > 0 && !farOff && !cutFar; j++)
                {
                    const Vertex* eb = SB(pb->Vertices[j]);
                    const Vertex* ea = SA(pa->Vertices[(j + r) % nv]);
                    const int onB = edgeOf(eb);
                    if (onB != edgeOf(ea) || !(onB == 1 || onB == 2 || onB == 4 || onB == 8))
                        continue;
                    const int ax = (onB & 3) ? 0 : 1, ay = ax ^ 1;
                    const double own[2] = {(double)(dx / cnt), (double)(dy / cnt)};
                    for (int step = -1; step <= 1; step += 2)
                    {
                        const u32 jn = (j + nv + step) % nv;
                        const Vertex* mb = SB(pb->Vertices[jn]);
                        const Vertex* ma = SA(pa->Vertices[(jn + r) % nv]);
                        if (edgeOf(mb) != 0 || edgeOf(ma) != 0)
                            continue;
                        const double den = (double)(eb->HiresPosition[ax] - mb->HiresPosition[ax]);
                        if (std::abs(den) < 16.0)
                            continue;
                        const double slope = (double)(eb->HiresPosition[ay] - mb->HiresPosition[ay]) / den;
                        const double want = eb->HiresPosition[ay] + own[ay] - own[ax] * slope;
                        if (std::abs((double)ea->HiresPosition[ay] - want) > 64.0 + 16.0 * std::abs(slope))
                            cutFar = true;
                        break;
                    }
                }
                if (cutFar)
                    continue;
            }
            // A polygon the screen's edge cuts, in either frame: its corners on the edge are where the edge cut it, other
            // points of it in each frame, so mixing corner with corner pulled it out of shape (trees coming in at the
            // screen's edge under a sweeping camera tore). It is not mixed: it slides as a whole by its own move, taken
            // from the corners that are the same in both frames (the same texture coordinates), its edge corners held
            // on the edge with the texture sliding under them, as a polygon without a pair below
            // (tests, MELONDS_NANO_SMOOTH_EDGE_SLIDE=0: mixed as before)
            {
                // (MELONDS_NANO_SMOOTH_EDGE_SLIDE=0: off, =1: for any move. By default only for a move of up to 4 pixels,
                // a room or a street scrolling under a walk, where the mixed corners drew shards over a wall's pillars
                // and a black line along the floor at the screen's edge (Black 2's Pokemon Center); under a camera
                // sweeping 10 pixels a scene, the flyover, the slide made the trees worse, the texture's slide being
                // only a flat fit)
                static const int slideMode = getenv("MELONDS_NANO_SMOOTH_EDGE_SLIDE") ? atoi(getenv("MELONDS_NANO_SMOOTH_EDGE_SLIDE")) : 2;
                static const bool slideOff = slideMode == 0;
                auto onEdge = [](const Vertex* v)
                {
                    return v->HiresPosition[0] <= 3 || v->HiresPosition[0] >= 256 * 16 - 3 || v->HiresPosition[1] <= 3 || v->HiresPosition[1] >= 192 * 16 - 3;
                };
                // (only where the corners do not answer each other: an edge corner against one inside the screen, or two
                // inside with other texture coordinates. Cut the same way in both frames, edge corner to edge corner,
                // the mix is right, and a wide floor keeps its perspective)
                bool anyEdge = false;
                for (u32 j = 0; j < nv; j++)
                    anyEdge = anyEdge || onEdge(SB(pb->Vertices[j])) || onEdge(SA(pa->Vertices[j]));
                // (a texture that runs, a sky's clouds, has other coordinates at every corner each frame, all by the same
                // step: those corners do answer each other. Taken for a polygon cut another way, the sky lost its pair,
                // was moved with the ground under it, and a band of what lies behind showed along the screen's top for
                // three pictures)
                bool texRuns = true;
                {
                    bool have = false;
                    s32 ds0 = 0, dt0 = 0;
                    for (u32 j = 0; j < nv && texRuns; j++)
                    {
                        const Vertex* vb = SB(pb->Vertices[j]);
                        const Vertex* va = SA(pa->Vertices[(j + r) % nv]);
                        if (onEdge(vb) || onEdge(va))
                            continue;
                        const s32 ds = va->TexCoords[0] - vb->TexCoords[0], dt = va->TexCoords[1] - vb->TexCoords[1];
                        if (!have)
                        {
                            have = true;
                            ds0 = ds;
                            dt0 = dt;
                        }
                        else
                            texRuns = std::abs(ds - ds0) <= 2 && std::abs(dt - dt0) <= 2;
                    }
                    texRuns = texRuns && have;
                }
                bool flatPair = true;
                for (u32 j = 1; j < nv && flatPair; j++)
                    flatPair = SB(pb->Vertices[j])->TexCoords[0] == SB(pb->Vertices[0])->TexCoords[0] &&
                               SB(pb->Vertices[j])->TexCoords[1] == SB(pb->Vertices[0])->TexCoords[1];
                bool cut = false;
                for (u32 j = 0; j < nv && !cut && !slideOff && (int)i >= edgeLo && (int)i < edgeHi; j++)
                {
                    const Vertex* vb = SB(pb->Vertices[j]);
                    const Vertex* va = SA(pa->Vertices[(j + r) % nv]);
                    const bool eb = onEdge(vb), ea = onEdge(va);
                    // (within half a texel: the edge may cut the polygon a hair inside its own corner)
                    const bool sameTex = std::abs(va->TexCoords[0] - vb->TexCoords[0]) <= 8 && std::abs(va->TexCoords[1] - vb->TexCoords[1]) <= 8;
                    // (a corner lying on the edge in one frame and inside in the other, with the SAME texture
                    // coordinates in a textured polygon, is the polygon's own corner that has come to the edge, not a
                    // cut: the two answer each other and are mixed. Held on the edge as a cut, with the texture slid
                    // under it, a far hill whose top had just reached the screen's top showed the rows above its
                    // texture's first, the texture's other end: a brown band along the whole top for three pictures)
                    // (only where the earlier frame has nothing beyond it: with a neighbour there, since gone off the
                    // screen, mixing the corner back in left the neighbour's strip empty, a line along the screen's
                    // bottom; that case stays a cut, held on the edge)
                    if (eb != ea && sameTex && !flatPair && !(eb && !ea && beyondThen(pa, va, edgeOf(vb), vb)))
                        continue;
                    cut = eb != ea || (!eb && !texRuns && !sameTex && anyEdge);
                }
                // (MELONDS_NANO_SMOOTH_EDGE_DEFER=1, tests: such a pair is simply dropped, and the polygon finds its
                // corners' partners below as one without a pair does, among all the earlier polygon's corners and
                // not only the ones the loops' starts line up)
                static const bool deferOn = getenv("MELONDS_NANO_SMOOTH_EDGE_DEFER") && getenv("MELONDS_NANO_SMOOTH_EDGE_DEFER")[0] == '1';
                if (cut)
                    BetweenWhy[ib] |= 2;
                // (a PLAIN polygon always: its corners all carry the same texture coordinates, so nothing tells which
                // corner answers which once the edge has cut one of the two, and the loops' starts no longer line up: a
                // bin's dark mouth coming in over the bottom edge had one corner mixed with another corner's place, 5.6
                // pixels down where the bin moves 4.1, slivers of the floor in the mouth. Tests,
                // MELONDS_NANO_SMOOTH_EDGE_FLAT_DEFER=0: kept as a pair)
                static const bool flatDeferOff = getenv("MELONDS_NANO_SMOOTH_EDGE_FLAT_DEFER") && getenv("MELONDS_NANO_SMOOTH_EDGE_FLAT_DEFER")[0] == '0';
                if (cut && (deferOn || (flatPair && !flatDeferOff)) && sceneSmall)
                    continue;
                if (cut)
                {
                    double hx = 0, hy = 0, fx = 0, fy = 0;
                    int same = 0;
                    for (u32 j = 0; j < nv; j++)
                    {
                        const Vertex* vb = SB(pb->Vertices[j]);
                        if (onEdge(vb))
                            continue;
                        // (its partner by the loops' starts only: a tiled texture has the same coordinates at many corners)
                        const Vertex* va = SA(pa->Vertices[(j + r) % nv]);
                        if (onEdge(va) || va->TexCoords[0] != vb->TexCoords[0] || va->TexCoords[1] != vb->TexCoords[1])
                            continue;
                        hx += va->HiresPosition[0] - vb->HiresPosition[0];
                        hy += va->HiresPosition[1] - vb->HiresPosition[1];
                        fx += va->FinalPosition[0] - vb->FinalPosition[0];
                        fy += va->FinalPosition[1] - vb->FinalPosition[1];
                        same++;
                    }
                    // (the polygon's own move up to 8 pixels, in a scene whose usual move is 4 or less: the ground at
                    // the bottom of the screen moves 4.2 where the scene's middle moves 2.8, and at a limit of 4 its
                    // strips fell back to being mixed corner with cut, a corner sent 7 pixels along the edge)
                    const bool small = sceneSmall && same > 0 && std::abs(hx / same) <= 128.0 && std::abs(hy / same) <= 128.0;
                    if (slideMode == 1 || small)
                    {
                        if (same > 0)
                        {
                            BetweenOwnMove[(u32)ib] = {(s32)lrint(hx / same), (s32)lrint(hy / same), (s32)lrint(fx / same), (s32)lrint(fy / same)};
                            // (the corners that answer each other go corner with corner; the mean is for the rest)
                            int bIdx[10], aIdx[10], nm = 0;
                            for (u32 j = 0; j < nv; j++)
                            {
                                const Vertex* vb = SB(pb->Vertices[j]);
                                const Vertex* va = SA(pa->Vertices[(j + r) % nv]);
                                // (in a textured polygon also a corner lying on the edge: with the same coordinates in
                                // both frames it is the polygon's own corner there, not a cut, and goes with its partner
                                // instead of being held with the texture slid under it)
                                if ((flatPair && (onEdge(vb) || onEdge(va))) || std::abs(va->TexCoords[0] - vb->TexCoords[0]) > 8 ||
                                    std::abs(va->TexCoords[1] - vb->TexCoords[1]) > 8)
                                    continue;
                                if (onEdge(vb) && !onEdge(va) && beyondThen(pa, va, edgeOf(vb), vb))
                                    continue;
                                bIdx[nm] = (int)j;
                                aIdx[nm++] = (int)((j + r) % nv);
                                const long ivb = vertexOf(b, vb), iva = vertexOf(a, va);
                                if (ivb < 0 || iva < 0 || seenVtx[ivb] || edgeCornersOff)
                                    continue;
                                seenVtx[ivb] = 1;
                                BetweenVerts.push_back({(u32)ivb, (u32)iva, false});
                            }
                            pairEdgeCorners(*pb, *pa, nm, bIdx, aIdx, hx / same, hy / same);
                        }
                        continue;
                    }
                    // (no corner answers its partner at all: the edge cut the two to the same number of corners but
                    // other ones, and the loops do not line up. Mixed corner with corner it drew a wedge of the floor
                    // over what stands on it and opened a line along its far side. Left without a pair: its move
                    // comes from its inside corners below)
                    if (same == 0 && sceneSmall)
                        continue;
                }
            }
            BetweenWhy[ib] |= 1;
            BetweenPoly bp;
            bp.B = (u32)ib;
            bp.A = (u32)ia;
            bp.N = (u8)nv;
            bp.Rot = (u8)r;
            // (W is scaled per polygon to fit 16 bits: the two frames' W mix only where scaled alike)
            // (tests, MELONDS_NANO_SMOOTH_WLOG=1: how many pairs' W is not alike)
            static long wAll = 0, wOff = 0;
            bp.WAlike = pa->WBuffer == pb->WBuffer &&
                        (u64)pa->FinalW[r] * (u64)std::max(1, SB(pb->Vertices[0])->Position[3]) / 2 <=
                            (u64)pb->FinalW[0] * (u64)std::max(1, SA(pa->Vertices[r])->Position[3]) &&
                        (u64)pb->FinalW[0] * (u64)std::max(1, SA(pa->Vertices[r])->Position[3]) / 2 <=
                            (u64)pa->FinalW[r] * (u64)std::max(1, SB(pb->Vertices[0])->Position[3]);
            // (scaled otherwise, a polygon the screen's edge cuts differently in the two frames: the earlier frame's W
            // taken to the later one's scale, a power of two, and mixed all the same. With the later frame's W under
            // mixed positions and texture coordinates the perspective was off, and a floor warped at the screen's edges)
            bp.WShift = 0;
            // (OFF: only with MELONDS_NANO_SMOOTH_WSHIFT=1. Tried against a floor's warp at the screen's edges, it
            // garbled everything near the camera instead, the big trees of Black 2's flyover: W is not scaled by a power
            // of two as assumed here. The later frame's W stays, as before)
            static const bool wShiftOn = getenv("MELONDS_NANO_SMOOTH_WSHIFT") && getenv("MELONDS_NANO_SMOOTH_WSHIFT")[0] == '1';
            if (wShiftOn && !bp.WAlike && pa->WBuffer == pb->WBuffer && pa->FinalW[r] > 0 && pb->FinalW[0] > 0)
            {
                const double sa = (double)pa->FinalW[r] / (double)std::max(1, SA(pa->Vertices[r])->Position[3]);
                const double sb = (double)pb->FinalW[0] / (double)std::max(1, SB(pb->Vertices[0])->Position[3]);
                const double l = std::log2(sb / sa);
                if (std::abs(l) <= 16.0 && std::abs(l - std::round(l)) < 0.4)
                {
                    bp.WShift = (s8)std::lrint(l);
                    bp.WAlike = true;
                    wOff++;
                }
            }
            {
                static const bool wlog = getenv("MELONDS_NANO_SMOOTH_WLOG") != nullptr;
                static long wNot = 0;
                wNot += !bp.WAlike;
                if (wlog && (++wAll % 20000) == 0)
                    fprintf(stderr, "smooth: pairs' W: %ld pairs, %ld rescaled, %ld left unmixed\n", wAll, wOff, wNot);
            }
            bool ok = true;
            for (u32 j = 0; j < nv && ok; j++)
            {
                const long vb = vertexOf(b, SB(pb->Vertices[j])), va = vertexOf(a, SA(pa->Vertices[(j + r) % nv]));
                ok = vb >= 0 && va >= 0;
                bp.VB[j] = (u32)vb;
            }
            if (!ok)
                continue;
            // A polygon whose texture coordinates all change by the same 2 texels or more: the game stepped its texture
            // on, a sheet of pictures (a vent's fan on a roof, a sky's clouds mapped anew); it did not slide it, and it
            // is no polygon cut anew by the screen's edge, whose corners change each by its own amount. Mixed, the
            // texture stood between two pictures of the sheet and showed what lies beside them on it: the vent took the
            // roof's tiles (Black 2's flyover). Its coordinates are the nearer frame's
            bool texStep = false;
            {
                s32 ds = 0, dt = 0;
                bool alike = true;
                for (u32 j = 0; j < nv && alike; j++)
                {
                    const Vertex* vb2 = SB(pb->Vertices[j]);
                    const Vertex* va2 = SA(pa->Vertices[(j + r) % nv]);
                    const s32 s2 = vb2->TexCoords[0] - va2->TexCoords[0], t2 = vb2->TexCoords[1] - va2->TexCoords[1];
                    if (j == 0)
                    {
                        ds = s2;
                        dt = t2;
                    }
                    else
                        alike = std::abs(s2 - ds) <= 2 && std::abs(t2 - dt) <= 2;
                }
                texStep = alike && std::max(std::abs(ds), std::abs(dt)) >= 32;
                // (or, on a polygon the screen's edge does not cut, any corner's coordinates changing by 2 texels: the
                // corners of a whole polygon keep their coordinates unless the game animates them, a fan's going
                // round)
                if (!texStep)
                {
                    bool cut = false;
                    s32 most = 0;
                    for (u32 j = 0; j < nv; j++)
                    {
                        const Vertex* vb2 = SB(pb->Vertices[j]);
                        const Vertex* va2 = SA(pa->Vertices[(j + r) % nv]);
                        cut = cut || vb2->FinalPosition[0] <= 0 || vb2->FinalPosition[0] >= 255 || vb2->FinalPosition[1] <= 0 ||
                              vb2->FinalPosition[1] >= 191 || va2->FinalPosition[0] <= 0 || va2->FinalPosition[0] >= 255 ||
                              va2->FinalPosition[1] <= 0 || va2->FinalPosition[1] >= 191;
                        most = std::max(most, std::max(std::abs(vb2->TexCoords[0] - va2->TexCoords[0]),
                                                       std::abs(vb2->TexCoords[1] - va2->TexCoords[1])));
                    }
                    texStep = !cut && most >= 32;
                }
            }
            for (u32 j = 0; j < nv; j++)
            {
                const u32 vb = bp.VB[j];
                if (seenVtx[vb])
                    continue;
                seenVtx[vb] = 1;
                BetweenVerts.push_back({vb, (u32)vertexOf(a, SA(pa->Vertices[(j + r) % nv])), texStep});
            }
            BetweenPolys.push_back(bp);
            // (the pair's move, by its place in the list: a polygon without a pair goes by the pairs beside it there)
            {
                double hx = 0, hy = 0, fx = 0, fy = 0;
                for (u32 j = 0; j < nv; j++)
                {
                    const Vertex* vb2 = SB(pb->Vertices[j]);
                    const Vertex* va2 = SA(pa->Vertices[(j + r) % nv]);
                    hx += va2->HiresPosition[0] - vb2->HiresPosition[0];
                    hy += va2->HiresPosition[1] - vb2->HiresPosition[1];
                    fx += va2->FinalPosition[0] - vb2->FinalPosition[0];
                    fy += va2->FinalPosition[1] - vb2->FinalPosition[1];
                }
                listMove[i] = {(float)(hx / nv), (float)(hy / nv), (float)(fx / nv), (float)(fy / nv), 1.0f};
            }
        }
        BetweenVertsPaired = BetweenVerts.size();
        // the polygons left without a partner (one the earlier frame lacks, or cut by the screen's edge to another
        // number of vertices, or too like its neighbours to tell apart): as they were, they stood where the later
        // frame has them while all around them moved, and those sharing vertices with paired ones were pulled out
        // of shape. Each of their vertices moves instead as the paired vertices nearest it do, weighted by nearness
        BetweenShifts.clear();
        BetweenShiftPolys.clear();
        // (tests, MELONDS_NANO_SMOOTH_SHIFT=0: off)
        static const bool shiftOn = !(getenv("MELONDS_NANO_SMOOTH_SHIFT") && getenv("MELONDS_NANO_SMOOTH_SHIFT")[0] == '0');
        if (shiftOn && (!BetweenVerts.empty() || !BetweenOwnMove.empty()))
        {
            std::vector<u8> paired(b.Polys.size(), 0);
            static thread_local std::vector<u8> poseUsed;
            static thread_local std::pair<u64, u64> poseUsedFor {~0ull, ~0ull};
            for (const BetweenPoly& bp : BetweenPolys)
                paired[bp.B] = 1;
            // the paired vertices in cells of 16 pixels, by where the later frame has them
            constexpr int kCell = 16 * 16;
            // (a grid of 16 x 12 cells over the screen, filled only once a polygon needs it; kept between frames)
            constexpr int kGW = 16, kGH = 12;
            static thread_local std::vector<u32> cells[kGW * kGH];
            static thread_local std::vector<u32> near;
            bool gridMade = false;
            // (tests, MELONDS_NANO_SMOOTH_GRID_EDGE=1: the corners on the screen's edge too)
            static const bool gridEdgeCorners = getenv("MELONDS_NANO_SMOOTH_GRID_EDGE") && getenv("MELONDS_NANO_SMOOTH_GRID_EDGE")[0] == '1';
            // (the earlier frame's polygons, for the polygons the edge cut: listed once one needs them)
            static thread_local std::vector<u32> edgeThen;
            bool edgeListMade = false;
            s32 usualX = 0, usualY = 0;
            static const double edgeTight = getenv("MELONDS_NANO_SMOOTH_EDGE_TIGHT") ? atof(getenv("MELONDS_NANO_SMOOTH_EDGE_TIGHT")) : 16.0;
            static const bool edgeFlatTight = getenv("MELONDS_NANO_SMOOTH_EDGE_FLAT_TIGHT") && getenv("MELONDS_NANO_SMOOTH_EDGE_FLAT_TIGHT")[0] == '1';
            static const double edgeLoose = getenv("MELONDS_NANO_SMOOTH_EDGE_LOOSE") ? atof(getenv("MELONDS_NANO_SMOOTH_EDGE_LOOSE")) : 48.0;
            auto cellAt = [&](s32 cx, s32 cy) -> std::vector<u32>*
            {
                return cx >= 0 && cx < kGW && cy >= 0 && cy < kGH ? &cells[cy * kGW + cx] : nullptr;
            };
            auto makeGrid = [&]
            {
                gridMade = true;
                for (auto& c : cells)
                    c.clear();
                for (u32 i = 0; i < BetweenVerts.size(); i++)
                {
                    const Vertex& v = b.Verts[BetweenVerts[i].B];
                    // (not the corners on the screen's edge: a cut runs along the edge as its side tilts, 4 pixels
                    // where the scene moves 1, and is no measure of how things there move. Taken with the rest, a
                    // corner coming up from the bottom beside two such cuts was sent 5 pixels sideways)
                    if (!gridEdgeCorners && (v.HiresPosition[0] <= 3 || v.HiresPosition[0] >= 256 * 16 - 3 || v.HiresPosition[1] <= 3 ||
                                             v.HiresPosition[1] >= 192 * 16 - 3))
                        continue;
                    if (auto* c = cellAt(v.HiresPosition[0] / kCell, v.HiresPosition[1] / kCell))
                        c->push_back(i);
                }
            };
            for (u32 i = 0; i < nb; i++)
            {
                const long ib = polyOf(b, i);
                if (ib < 0 || paired[ib])
                    continue;
                const Polygon& pb = b.Polys[ib];
                if (pb.NumVertices < 1 || pb.NumVertices > 10)
                    continue;
                paired[ib] = 1;
                bool any = false;
                if (!gridMade)
                    makeGrid();
                // A SPRITE THAT TOOK ANOTHER PICTURE: a polygon wholly inside the screen that found no pair, while the
                // earlier frame has one, unpaired too, of the same kind and corner count lying where it lies, each corner
                // within 12 pixels and the same size to a pixel. The game gave the sprite another texture for its next
                // pose, and by its texture it found no pair. The two go together corner by corner. (Moved with what
                // lies around it instead, the player's sprite was carried along with the ground, 5.7 pixels, for one
                // scene at every step of its run: set 3 pixels off for a picture)
                // (tests, MELONDS_NANO_SMOOTH_POSE=0: not)
                {
                    static const bool poseOff = getenv("MELONDS_NANO_SMOOTH_POSE") && getenv("MELONDS_NANO_SMOOTH_POSE")[0] == '0';
                    bool inside = !poseOff && pb.NumVertices >= 3;
                    for (u32 j = 0; j < pb.NumVertices && inside; j++)
                        inside = edgeOf(SB(pb.Vertices[j])) == 0 && vertexOf(b, SB(pb.Vertices[j])) >= 0;
                    if (inside)
                    {
                        if (poseUsedFor != BetweenMapFor)
                        {
                            poseUsedFor = BetweenMapFor;
                            poseUsed.assign(a.Polys.size(), 0);
                            for (const BetweenPoly& bp : BetweenPolys)
                                if (bp.A < poseUsed.size())
                                    poseUsed[bp.A] = 1;
                        }
                        long found = -1;
                        s64 foundOff = 1 << 30;
                        const u32 na = std::min<u32>(a.Reg.NumPolygons, (u32)a.List.size());
                        for (u32 q = 0; q < na; q++)
                        {
                            const long ia = polyOf(a, q);
                            if (ia < 0 || poseUsed[ia] || BetweenUsedA[ia])
                                continue;
                            const Polygon& pa = a.Polys[ia];
                            if (pa.NumVertices != pb.NumVertices || pa.Attr != pb.Attr)
                                continue;
                            s64 off = 0;
                            bool ok = true;
                            for (u32 j = 0; j < pb.NumVertices && ok; j++)
                            {
                                const Vertex* vb = SB(pb.Vertices[j]);
                                const Vertex* va = SA(pa.Vertices[j]);
                                const Vertex* vb0 = SB(pb.Vertices[0]);
                                const Vertex* va0 = SA(pa.Vertices[0]);
                                const s32 dx = va->HiresPosition[0] - vb->HiresPosition[0], dy = va->HiresPosition[1] - vb->HiresPosition[1];
                                // (within 12 pixels, not on the edge, and the same shape: this corner lies from the first
                                // as it does in the later frame, to a pixel)
                                ok = std::abs(dx) <= 192 && std::abs(dy) <= 192 && edgeOf(va) == 0 && vertexOf(a, va) >= 0 &&
                                     std::abs((va->HiresPosition[0] - va0->HiresPosition[0]) - (vb->HiresPosition[0] - vb0->HiresPosition[0])) <= 16 &&
                                     std::abs((va->HiresPosition[1] - va0->HiresPosition[1]) - (vb->HiresPosition[1] - vb0->HiresPosition[1])) <= 16;
                                off += std::abs(dx) + std::abs(dy);
                            }
                            if (ok && off < foundOff)
                            {
                                foundOff = off;
                                found = ia;
                            }
                        }
                        if (found >= 0)
                        {
                            const Polygon& pa = a.Polys[found];
                            poseUsed[found] = 1;
                            BetweenUsedA[found] = 1;
                            BetweenWhy[ib] |= 16;
                            for (u32 j = 0; j < pb.NumVertices; j++)
                            {
                                const long vb2 = vertexOf(b, SB(pb.Vertices[j]));
                                const Vertex* va = SA(pa.Vertices[j]);
                                const Vertex& vb = b.Verts[vb2];
                                if (seenVtx[vb2])
                                    continue;
                                seenVtx[vb2] = 1;
                                BetweenShifts.push_back({(u32)vb2, va->HiresPosition[0] - vb.HiresPosition[0], va->HiresPosition[1] - vb.HiresPosition[1],
                                                         va->FinalPosition[0] - vb.FinalPosition[0], va->FinalPosition[1] - vb.FinalPosition[1], 0, 0});
                            }
                            BetweenShiftPolys.push_back((u32)ib);
                            continue;
                        }
                    }
                }
                // A polygon the screen's edge cut to another number of corners than in the earlier frame has no pair at
                // all. Its move is still its own: the earlier frame's polygon of the same look that has two or more
                // of its inside corners (the same texture coordinates, all moved alike within a pixel) gives it. By
                // its neighbours' moves each corner went its own way, the pillars of a wall beside a floor that moves
                // otherwise, and the polygon came apart into shards for the pictures between
                // (tests, MELONDS_NANO_SMOOTH_EDGE_MATCH=0: off)
                static const bool edgeMatchOff = getenv("MELONDS_NANO_SMOOTH_EDGE_MATCH") && getenv("MELONDS_NANO_SMOOTH_EDGE_MATCH")[0] == '0';
                if (!edgeMatchOff && sceneSmall && (int)i >= edgeLo && (int)i < edgeHi && BetweenOwnMove.find((u32)ib) == BetweenOwnMove.end())
                {
                    auto onEdge = [](const Vertex* v)
                    {
                        return v->HiresPosition[0] <= 3 || v->HiresPosition[0] >= 256 * 16 - 3 || v->HiresPosition[1] <= 3 || v->HiresPosition[1] >= 192 * 16 - 3;
                    };
                    bool cutNow = false;
                    for (u32 j = 0; j < pb.NumVertices; j++)
                        cutNow = cutNow || onEdge(SB(pb.Vertices[j]));
                    // (also a polygon no edge cuts now that has no pair: it may be whole for the first time, the earlier
                    // frame's still cut, to another number of corners. A strip along a railing that had just cleared
                    // the screen's corner was moved by guess and a gap opened beside the railing. Only earlier
                    // polygons that an edge cuts are taken for it)
                    // (tests, MELONDS_NANO_SMOOTH_EDGE_WHOLE=0: only polygons cut now)
                    static const bool wholeOff = getenv("MELONDS_NANO_SMOOTH_EDGE_WHOLE") && getenv("MELONDS_NANO_SMOOTH_EDGE_WHOLE")[0] == '0';
                    if (cutNow || !wholeOff)
                    {
                        if (!edgeListMade)
                        {
                            edgeListMade = true;
                            // (the scene's usual move, the middle one of the paired corners': which earlier corner
                            // answers a corner is told by it where the texture cannot, a plain coloured polygon
                            // having the same coordinates at every corner)
                            {
                                static thread_local std::vector<s32> mxs, mys;
                                mxs.clear();
                                mys.clear();
                                for (const BetweenVertex& bv : BetweenVerts)
                                {
                                    mxs.push_back(a.Verts[bv.A].HiresPosition[0] - b.Verts[bv.B].HiresPosition[0]);
                                    mys.push_back(a.Verts[bv.A].HiresPosition[1] - b.Verts[bv.B].HiresPosition[1]);
                                }
                                usualX = usualY = 0;
                                if (!mxs.empty())
                                {
                                    std::nth_element(mxs.begin(), mxs.begin() + mxs.size() / 2, mxs.end());
                                    std::nth_element(mys.begin(), mys.begin() + mys.size() / 2, mys.end());
                                    usualX = mxs[mxs.size() / 2];
                                    usualY = mys[mys.size() / 2];
                                }
                            }
                            edgeThen.clear();
                            const u32 na = std::min<u32>(a.Reg.NumPolygons, (u32)a.List.size());
                            for (u32 q = 0; q < na; q++)
                            {
                                const long ia = polyOf(a, q);
                                if (ia < 0 || a.Polys[ia].NumVertices < 3 || a.Polys[ia].NumVertices > 10)
                                    continue;
                                edgeThen.push_back((u32)ia);
                            }
                        }
                        // (the move to expect here: that of the paired corners in the cells around the polygon, the
                        // floor at the bottom of a room moving twice as far as its back wall; the scene's usual one
                        // where none are near)
                        // (asked per corner: along a wall that runs from the back of a room to the screen's edge the
                        // move grows from 1.4 pixels to 4, and judged by the move at its first corner alone the
                        // wall's near corner found no partner, took the polygon's mean move and stood 2 pixels off:
                        // a bright line along the whole wall for the pictures between)
                        if (!gridMade)
                            makeGrid();
                        auto moveHere = [&](const Vertex* v0, double& hereX, double& hereY)
                        {
                            hereX = usualX;
                            hereY = usualY;
                            const s32 cx0 = v0->HiresPosition[0] / kCell, cy0 = v0->HiresPosition[1] / kCell;
                            double sx = 0, sy = 0, sw = 0;
                            for (int ring = 0; ring <= 2 && sw == 0; ring++)
                                for (int dy = -ring; dy <= ring; dy++)
                                    for (int dx = -ring; dx <= ring; dx++)
                                    {
                                        if (std::max(std::abs(dx), std::abs(dy)) != ring)
                                            continue;
                                        const std::vector<u32>* cell = cellAt(cx0 + dx, cy0 + dy);
                                        if (!cell)
                                            continue;
                                        for (u32 k : *cell)
                                        {
                                            const Vertex& qb = b.Verts[BetweenVerts[k].B];
                                            const Vertex& qa = a.Verts[BetweenVerts[k].A];
                                            // (the nearer the paired corner, the more its move counts)
                                            const double ex = (qb.HiresPosition[0] - v0->HiresPosition[0]) / 16.0;
                                            const double ey = (qb.HiresPosition[1] - v0->HiresPosition[1]) / 16.0;
                                            const double wt = 1.0 / (1.0 + ex * ex + ey * ey);
                                            sx += wt * (qa.HiresPosition[0] - qb.HiresPosition[0]);
                                            sy += wt * (qa.HiresPosition[1] - qb.HiresPosition[1]);
                                            sw += wt;
                                        }
                                    }
                            if (sw > 0)
                            {
                                hereX = sx / sw;
                                hereY = sy / sw;
                            }
                        };
                        bool flatNow = true;
                        for (u32 j = 1; j < pb.NumVertices; j++)
                            flatNow = flatNow && SB(pb.Vertices[j])->TexCoords[0] == SB(pb.Vertices[0])->TexCoords[0] &&
                                      SB(pb.Vertices[j])->TexCoords[1] == SB(pb.Vertices[0])->TexCoords[1];
                        double bestErr = 1e18;
                        BetweenMove bestMove {0, 0, 0, 0};
                        int bestSame = 0, bestCuts = -1;
                        int whyAttr = 0, whyNone = 0, whyStray = 0;     // (tests: the earlier polygons of its look, with no corner, strays)
                        // (the inside corners and their partners, the best polygon's)
                        long bestB[10], bestA[10], gotB[10], gotA[10];
                        int bestBI[10], bestAI[10], gotBI[10], gotAI[10];
                        const Polygon* bestPoly = nullptr;
                        for (u32 ia : edgeThen)
                        {
                            const Polygon& pa = a.Polys[ia];
                            if (pa.Attr != pb.Attr || pa.TexParam != pb.TexParam || pa.TexPalette != pb.TexPalette)
                                continue;
                            double hx = 0, hy = 0, fx = 0, fy = 0, mx[10], my[10], offMost = 0;
                            int same = 0;
                            if (!cutNow)
                            {
                                bool cutThen = false;
                                for (u32 k = 0; k < pa.NumVertices; k++)
                                    cutThen = cutThen || onEdge(SA(pa.Vertices[k]));
                                if (!cutThen)
                                    continue;
                            }
                            whyAttr++;
                            for (u32 j = 0; j < pb.NumVertices && same < 10; j++)
                            {
                                const Vertex* vb = SB(pb.Vertices[j]);
                                if (onEdge(vb))
                                    continue;
                                // (of the earlier corners with its texture coordinates the one that lies nearest to where
                                // the move expected here puts it, within a pixel of there. At 2 pixels a cliff's polygon
                                // coming in at the screen's edge took a corner of the wrong tile of its texture and
                                // stood most of a pixel off: a bright line of the ground behind, down the whole side)
                                const Vertex* got = nullptr;
                                int gotK = -1;
                                // (a textured polygon's corners are told apart by their coordinates, so the place
                                // only has to be near: within 3 pixels of the expected one, things at other depths
                                // around a corner, trees before a cliff, putting the expectation a pixel off. A plain
                                // coloured one has nothing but the place: within the tight limit)
                                // (a plain one with two or more inside corners is told by them together: the loose limit
                                // too. At the tight one the strips at the foot of a railing, floor moving 4 pixels beside
                                // rail moving 2.7, found no partner, and a gap opened along the railing)
                                // (the loose limit grows with the scene's move, 0.8 of it: with the player running, 5.3 pixels a
                                // frame, a row of trees' own corners move 6 to 7.4 where the ground under them moves 3.5; at
                                // 3 pixels the row found no partner, lagged the picture, and its shadows with it)
                                const double looseNow = std::max((double)edgeLoose, 0.8 * std::hypot((double)sceneMoveX, (double)sceneMoveY));
                                double gotOff = flatNow && edgeFlatTight ? edgeTight : looseNow, hereX, hereY;
                                moveHere(vb, hereX, hereY);
                                for (u32 k = 0; k < pa.NumVertices; k++)
                                {
                                    const Vertex* va = SA(pa.Vertices[k]);
                                    if (onEdge(va) || va->TexCoords[0] != vb->TexCoords[0] || va->TexCoords[1] != vb->TexCoords[1])
                                        continue;
                                    const double dx = va->HiresPosition[0] - vb->HiresPosition[0], dy = va->HiresPosition[1] - vb->HiresPosition[1];
                                    const double off = std::max(std::abs(dx - hereX), std::abs(dy - hereY));
                                    if (off < gotOff)
                                    {
                                        gotOff = off;
                                        got = va;
                                        gotK = (int)k;
                                    }
                                }
                                if (got)
                                {
                                    const Vertex* va = got;
                                    const double dx = va->HiresPosition[0] - vb->HiresPosition[0], dy = va->HiresPosition[1] - vb->HiresPosition[1];
                                    mx[same] = dx;
                                    my[same] = dy;
                                    gotB[same] = vertexOf(b, vb);
                                    gotA[same] = vertexOf(a, va);
                                    gotBI[same] = (int)j;
                                    gotAI[same] = gotK;
                                    hx += dx;
                                    hy += dy;
                                    fx += va->FinalPosition[0] - vb->FinalPosition[0];
                                    fy += va->FinalPosition[1] - vb->FinalPosition[1];
                                    offMost = std::max(offMost, gotOff);
                                    same++;
                                }
                            }
                            // (one inside corner only, a triangle with its other two on the edge: it must lie within a
                            // pixel of where the scene's usual move puts it. Without a move at all such a piece stood
                            // at the later frame's place while its neighbour moved, and the floor showed between them)
                            if (same < 1 || (same == 1 && flatNow && offMost > 16.0))
                            {
                                whyNone++;
                                continue;
                            }
                            // (an inside corner left without a partner must be one that has just come onto the
                            // screen: within 4 pixels of an edge that cuts the earlier polygon. Else this is another
                            // polygon that merely has one corner like one of ours: a great ground polygon took a
                            // small one's corner, its far corner got that corner's move, 1.6 pixels where it moves 3,
                            // and a bright line of the ground behind ran down its whole side)
                            {
                                int cutsThen = 0;
                                for (u32 k = 0; k < pa.NumVertices; k++)
                                    cutsThen |= edgeOf(SA(pa.Vertices[k]));
                                bool stray = false;
                                for (u32 j = 0; j < pb.NumVertices && !stray; j++)
                                {
                                    const Vertex* vb = SB(pb.Vertices[j]);
                                    if (onEdge(vb))
                                        continue;
                                    bool matched = false;
                                    for (int q = 0; q < same; q++)
                                        matched = matched || gotBI[q] == (int)j;
                                    if (matched)
                                        continue;
                                    // (or one the move here puts on that edge or beyond it, however far it has come
                                    // since: 4.3 pixels in one frame, at the foot of a cliff)
                                    double sxHere = 0, syHere = 0;
                                    moveHere(vb, sxHere, syHere);
                                    const double ex = vb->HiresPosition[0] + sxHere, ey = vb->HiresPosition[1] + syHere;
                                    const int nearEdge = (vb->HiresPosition[0] <= 64 || ex <= 16 ? 1 : 0) | (vb->HiresPosition[0] >= 256 * 16 - 64 || ex >= 256 * 16 - 16 ? 2 : 0) |
                                                         (vb->HiresPosition[1] <= 64 || ey <= 16 ? 4 : 0) | (vb->HiresPosition[1] >= 192 * 16 - 64 || ey >= 192 * 16 - 16 ? 8 : 0);
                                    stray = (nearEdge & cutsThen) == 0;
                                }
                                if (stray)
                                {
                                    whyStray++;
                                    continue;
                                }
                            }
                            // (how well: each corner's distance from where its own surroundings put it, the worst one)
                            const double err = offMost;
                            (void)mx;
                            (void)my;
                            // (the most corners, then the most alike)
                            // (the cuts that answer each other: beside a corner that has its partner, the same way
                            // round, a corner on the same edge in both. Of two earlier polygons sharing the one
                            // corner, the one cut the same way is ours)
                            // (and how far those cuts lie apart, beyond the polygon's move: of a fan of triangles round
                            // one corner, each cut by the same edge, the one whose cuts are where ours were is ours. By
                            // the corner's fit alone the triangle next round the fan was taken, its cuts 7 pixels up
                            // the edge, and a wedge of the floor showed at a room's edge)
                            int cutsAlike = 0;
                            double cutsApart = 0.0;
                            for (int q = 0; q < same; q++)
                                for (int step = -1; step <= 1; step += 2)
                                {
                                    const Vertex* cb = SB(pb.Vertices[(gotBI[q] + (int)pb.NumVertices + step) % (int)pb.NumVertices]);
                                    const Vertex* ca = SA(pa.Vertices[(gotAI[q] + (int)pa.NumVertices + step) % (int)pa.NumVertices]);
                                    const int eb = edgeOf(cb);
                                    if (eb == 0 || edgeOf(ca) != eb)
                                        continue;
                                    // (a cut answers only within 3 pixels of where the polygon's move puts it: one further
                                    // along the edge is another triangle's of the fan. Counted all the same, the wrong
                                    // triangle, with two cuts on the edge, beat the right one that had only one)
                                    const double apart = std::max(std::abs((double)(ca->HiresPosition[0] - cb->HiresPosition[0]) - hx / same),
                                                                  std::abs((double)(ca->HiresPosition[1] - cb->HiresPosition[1]) - hy / same));
                                    if (apart > 48.0)
                                        continue;
                                    cutsAlike++;
                                    cutsApart = std::max(cutsApart, apart);
                                }
                            // (in steps of half a pixel, so the corners' fit still decides between equals)
                            const double rank = std::floor(cutsApart / 8.0) * 1000.0 + err;
                            if (same > bestSame || (same == bestSame && (cutsAlike > bestCuts || (cutsAlike == bestCuts && rank < bestErr))))
                            {
                                bestSame = same;
                                bestCuts = cutsAlike;
                                bestErr = rank;
                                bestMove = {(s32)lrint(hx / same), (s32)lrint(hy / same), (s32)lrint(fx / same), (s32)lrint(fy / same)};
                                bestPoly = &pa;
                                for (int q = 0; q < same; q++)
                                {
                                    bestB[q] = gotB[q];
                                    bestA[q] = gotA[q];
                                    bestBI[q] = gotBI[q];
                                    bestAI[q] = gotAI[q];
                                }
                            }
                        }
                        // No earlier polygon has a corner for it, and it has one inside corner at most: at a corner of the
                        // screen a polygon can be all cuts, and its one corner that is inside now lay on the edge the frame
                        // before, a cut too. Then the cuts alone tell: the earlier polygon of its look whose cuts lie where
                        // the move here puts ours, on the same edges, two at least and all but one. (Left without a
                        // partner the polygon stood at the later frame's place for a frame while the cliff beside it
                        // moved 4 pixels: a strip of 17 by 48 pixels at the screen's left edge)
                        // (tests, MELONDS_NANO_SMOOTH_EDGE_CUTS=0: not)
                        // (OFF unless MELONDS_NANO_SMOOTH_EDGE_CUTS=1: it cleaned frame 1028 of the lookout walk, 374 px to 116, and
                        // tore frames 968, 1150 and 1400 that were clean, 489 + 334 + 440 px)
                        static const bool cutsOnlyOff = !(getenv("MELONDS_NANO_SMOOTH_EDGE_CUTS") && getenv("MELONDS_NANO_SMOOTH_EDGE_CUTS")[0] == '1');
                        if (bestSame < 1 && !cutsOnlyOff && !edgeCornersOff)
                        {
                            int insideAt = -1, insideN = 0, edgeN = 0;
                            for (u32 j = 0; j < pb.NumVertices; j++)
                                if (edgeOf(SB(pb.Vertices[j])) == 0)
                                {
                                    insideAt = (int)j;
                                    insideN++;
                                }
                                else
                                    edgeN++;
                            bool insideOk = insideN == 0;
                            double inX = (double)sceneMoveX, inY = (double)sceneMoveY;
                            if (insideN == 1)
                            {
                                const Vertex* vb = SB(pb.Vertices[insideAt]);
                                moveHere(vb, inX, inY);
                                const double ex = vb->HiresPosition[0] + inX, ey = vb->HiresPosition[1] + inY;
                                insideOk = ex <= 16 || ex >= 256 * 16 - 16 || ey <= 16 || ey >= 192 * 16 - 16;
                            }
                            const Polygon* cutPoly = nullptr;
                            int cutBest = 0, cutB[10], cutA[10], tryB[10], tryA[10];
                            double cutOff = 1e18;
                            for (u32 ia : edgeThen)
                            {
                                if (!insideOk || edgeN < 2)
                                    break;
                                const Polygon& pa = a.Polys[ia];
                                if (pa.Attr != pb.Attr || pa.TexParam != pb.TexParam || pa.TexPalette != pb.TexPalette || BetweenUsedA[ia] ||
                                    std::abs((int)pa.NumVertices - (int)pb.NumVertices) > 1)
                                    continue;
                                bool used[10] = {};
                                int n = 0;
                                double sum = 0;
                                for (u32 j = 0; j < pb.NumVertices; j++)
                                {
                                    const Vertex* vb = SB(pb.Vertices[j]);
                                    const int eb = edgeOf(vb);
                                    if (eb == 0)
                                        continue;
                                    double hereX = (double)sceneMoveX, hereY = (double)sceneMoveY;
                                    moveHere(vb, hereX, hereY);
                                    int gotK = -1;
                                    double gotOff = 96.0;
                                    for (u32 k = 0; k < pa.NumVertices && k < 10; k++)
                                    {
                                        const Vertex* va = SA(pa.Vertices[k]);
                                        if (used[k] || edgeOf(va) != eb || std::abs(va->TexCoords[0] - vb->TexCoords[0]) > 256 ||
                                            std::abs(va->TexCoords[1] - vb->TexCoords[1]) > 256)
                                            continue;
                                        // (along the edge only: across it both lie on it)
                                        const double dx = (eb & 3) ? 0.0 : va->HiresPosition[0] - vb->HiresPosition[0] - hereX;
                                        const double dy = (eb & 12) ? 0.0 : va->HiresPosition[1] - vb->HiresPosition[1] - hereY;
                                        const double off = std::max(std::abs(dx), std::abs(dy));
                                        if (off < gotOff)
                                        {
                                            gotOff = off;
                                            gotK = (int)k;
                                        }
                                    }
                                    if (gotK < 0)
                                        continue;
                                    used[gotK] = true;
                                    tryB[n] = (int)j;
                                    tryA[n] = gotK;
                                    sum += gotOff;
                                    n++;
                                }
                                if (n < 2 || n < edgeN - 1 || n < cutBest || (n == cutBest && sum >= cutOff))
                                    continue;
                                cutBest = n;
                                cutOff = sum;
                                cutPoly = &pa;
                                for (int q = 0; q < n; q++)
                                {
                                    cutB[q] = tryB[q];
                                    cutA[q] = tryA[q];
                                }
                            }
                            if (cutPoly)
                            {
                                BetweenUsedA[(size_t)(cutPoly - a.Polys.data())] = 1;
                                BetweenWhy[ib] |= 8;
                                BetweenOwnMove[(u32)ib] = {(s32)lrint(inX), (s32)lrint(inY), (s32)lrint(inX / 16.0), (s32)lrint(inY / 16.0)};
                                bool usedA[10] = {};
                                for (int q = 0; q < cutBest; q++)
                                {
                                    usedA[cutA[q]] = true;
                                    const long vb2 = vertexOf(b, SB(pb.Vertices[cutB[q]])), va2 = vertexOf(a, SA(cutPoly->Vertices[cutA[q]]));
                                    if (vb2 >= 0 && va2 >= 0 && !seenVtx[vb2])
                                    {
                                        seenVtx[vb2] = 1;
                                        BetweenVerts.push_back({(u32)vb2, (u32)va2, false});
                                    }
                                }
                                // (the inside corner: from the earlier cut left over that lies nearest to where it was)
                                if (insideN == 1)
                                {
                                    const Vertex* vb = SB(pb.Vertices[insideAt]);
                                    int gotK = -1;
                                    double gotOff = 128.0;
                                    for (u32 k = 0; k < cutPoly->NumVertices && k < 10; k++)
                                    {
                                        const Vertex* va = SA(cutPoly->Vertices[k]);
                                        if (usedA[k] || edgeOf(va) == 0)
                                            continue;
                                        const double off = std::max(std::abs(va->HiresPosition[0] - vb->HiresPosition[0] - inX),
                                                                    std::abs(va->HiresPosition[1] - vb->HiresPosition[1] - inY));
                                        if (off < gotOff)
                                        {
                                            gotOff = off;
                                            gotK = (int)k;
                                        }
                                    }
                                    const long vb2 = vertexOf(b, vb);
                                    if (gotK >= 0 && vb2 >= 0 && !seenVtx[vb2])
                                    {
                                        const long va2 = vertexOf(a, SA(cutPoly->Vertices[gotK]));
                                        if (va2 >= 0)
                                        {
                                            seenVtx[vb2] = 1;
                                            BetweenVerts.push_back({(u32)vb2, (u32)va2, false});
                                        }
                                    }
                                }
                                if (getenv("MELONDS_NANO_SMOOTH_EDGE_LOG") && t > 0.2f && t < 0.3f)
                                    fprintf(stderr, "edgelog f%ld: CUTS ONLY for (%.1f,%.1f): %d cuts answered, off %.1f\n", gSmoothLogFrame.load(),
                                            SB(pb.Vertices[0])->HiresPosition[0] / 16.0, SB(pb.Vertices[0])->HiresPosition[1] / 16.0, cutBest, cutOff / 16.0);
                                bestSame = -1;      // (found, by its cuts)
                            }
                        }
                        if (bestSame == 0 && getenv("MELONDS_NANO_SMOOTH_EDGE_LOG") && t > 0.2f && t < 0.3f)
                        {
                            fprintf(stderr, "edgelog f%ld: NONE for", gSmoothLogFrame.load());
                            for (u32 j = 0; j < pb.NumVertices; j++)
                                fprintf(stderr, " (%.1f,%.1f st %d,%d)", SB(pb.Vertices[j])->HiresPosition[0] / 16.0, SB(pb.Vertices[j])->HiresPosition[1] / 16.0,
                                        SB(pb.Vertices[j])->TexCoords[0] >> 4, SB(pb.Vertices[j])->TexCoords[1] >> 4);
                            double ex, ey;
                            moveHere(SB(pb.Vertices[0]), ex, ey);
                            fprintf(stderr, " | of its look %d, no corner %d, stray %d, flat %d, expected at the first corner %.1f,%.1f\n", whyAttr, whyNone,
                                    whyStray, (int)flatNow, ex / 16.0, ey / 16.0);
                        }
                        if (bestSame >= 1)
                        {
                            if (bestPoly)
                                BetweenUsedA[(size_t)(bestPoly - a.Polys.data())] = 1;
                            BetweenWhy[ib] |= 8;
                            BetweenOwnMove[(u32)ib] = bestMove;
                            // (each inside corner goes with its own partner, as a paired polygon's: a wall running
                            // into the distance moves more near than far, and slid as a whole by the one mean move
                            // its far end stood a pixel out of the wall, a bright hairline against the black beside
                            // it. Only the corners on the edge take the mean)
                            for (int q = 0; q < bestSame; q++)
                                if (bestB[q] >= 0 && bestA[q] >= 0 && !seenVtx[bestB[q]] && !edgeCornersOff)
                                {
                                    seenVtx[bestB[q]] = 1;
                                    BetweenVerts.push_back({(u32)bestB[q], (u32)bestA[q], false});
                                }
                            if (bestPoly)
                                pairEdgeCorners(pb, *bestPoly, bestSame, bestBI, bestAI, (double)bestMove.HX, (double)bestMove.HY);
                            // (tests, MELONDS_NANO_SMOOTH_EDGE_LOG=1: what each polygon cut by the edge was given)
                            static const bool edgeLog = getenv("MELONDS_NANO_SMOOTH_EDGE_LOG") != nullptr;
                            if (edgeLog && bestPoly && t > 0.2f && t < 0.3f)
                            {
                                fprintf(stderr, "edgelog f%ld: now", gSmoothLogFrame.load());
                                for (u32 j = 0; j < pb.NumVertices; j++)
                                    fprintf(stderr, " (%.1f,%.1f)", SB(pb.Vertices[j])->HiresPosition[0] / 16.0, SB(pb.Vertices[j])->HiresPosition[1] / 16.0);
                                fprintf(stderr, " | then");
                                for (u32 j = 0; j < bestPoly->NumVertices; j++)
                                    fprintf(stderr, " (%.1f,%.1f)", SA(bestPoly->Vertices[j])->HiresPosition[0] / 16.0, SA(bestPoly->Vertices[j])->HiresPosition[1] / 16.0);
                                fprintf(stderr, " | corners");
                                for (int q = 0; q < bestSame; q++)
                                    fprintf(stderr, " %d>%d", bestBI[q], bestAI[q]);
                                fprintf(stderr, " | move %.1f,%.1f err %.1f\n", bestMove.HX / 16.0, bestMove.HY / 16.0, bestErr / 16.0);
                            }
                        }
                    }
                }
                const auto own = BetweenOwnMove.find((u32)ib);
                // The move of the pairs beside it in the list, 12 either way, their median: a thing's polygons come
                // together in the list and move together, whatever lies near them on the screen. By the screen alone a
                // bin's unpaired sides were measured against the floor it stands on, which moves another way under a
                // camera flying over; found too unlike, they got no move at all and stood out of the bin for the
                // pictures between (Black 2's flyover) (tests, MELONDS_NANO_SMOOTH_SHIFT_LIST=0: by the screen only)
                // (OFF unless MELONDS_NANO_SMOOTH_SHIFT_LIST=1: tried, it cleaned the bin and broke the floor beside it, a
                // black wedge and slivers: the polygons beside one in the list are not always its own thing's)
                static const bool listOff = !(getenv("MELONDS_NANO_SMOOTH_SHIFT_LIST") && getenv("MELONDS_NANO_SMOOTH_SHIFT_LIST")[0] == '1');
                bool byList = false;
                float lhx = 0, lhy = 0, lfx = 0, lfy = 0;
                if (!listOff)
                {
                    float wx[25], wy[25], wfx[25], wfy[25];
                    int k = 0;
                    for (int j = (int)i - 12; j <= (int)i + 12; j++)
                        if (j >= 0 && j < (int)listMove.size() && listMove[j].Has > 0.0f)
                        {
                            wx[k] = listMove[j].HX;
                            wy[k] = listMove[j].HY;
                            wfx[k] = listMove[j].FX;
                            wfy[k] = listMove[j].FY;
                            k++;
                        }
                    if (k >= 3)
                    {
                        std::nth_element(wx, wx + k / 2, wx + k);
                        std::nth_element(wy, wy + k / 2, wy + k);
                        std::nth_element(wfx, wfx + k / 2, wfx + k);
                        std::nth_element(wfy, wfy + k / 2, wfy + k);
                        lhx = wx[k / 2];
                        lhy = wy[k / 2];
                        lfx = wfx[k / 2];
                        lfy = wfy[k / 2];
                        byList = true;
                    }
                }
                // how the polygon's texture coordinates change across the screen (least squares over its vertices,
                // 1/16 texel per 1/16 pixel): a vertex held on the screen's edge shows another point of the texture
                // as the polygon slides under it. Without that the texture stretched between the held vertices and
                // the moving ones, a floor warping at the screen's edges
                double jsx = 0, jsy = 0, jtx = 0, jty = 0;
                {
                    double sxx = 0, sxy = 0, syy = 0, sxs = 0, sys = 0, sxt = 0, syt = 0, mx = 0, my = 0, ms = 0, mt = 0;
                    int cnt = 0;
                    for (u32 j = 0; j < pb.NumVertices; j++)
                    {
                        const long at = vertexOf(b, SB(pb.Vertices[j]));
                        if (at < 0)
                            continue;
                        const Vertex& q = b.Verts[at];
                        mx += q.HiresPosition[0]; my += q.HiresPosition[1]; ms += q.TexCoords[0]; mt += q.TexCoords[1];
                        cnt++;
                    }
                    if (cnt >= 3)
                    {
                        mx /= cnt; my /= cnt; ms /= cnt; mt /= cnt;
                        for (u32 j = 0; j < pb.NumVertices; j++)
                        {
                            const long at = vertexOf(b, SB(pb.Vertices[j]));
                            if (at < 0)
                                continue;
                            const Vertex& q = b.Verts[at];
                            const double dx = q.HiresPosition[0] - mx, dy = q.HiresPosition[1] - my;
                            sxx += dx * dx; sxy += dx * dy; syy += dy * dy;
                            sxs += dx * (q.TexCoords[0] - ms); sys += dy * (q.TexCoords[0] - ms);
                            sxt += dx * (q.TexCoords[1] - mt); syt += dy * (q.TexCoords[1] - mt);
                        }
                        const double det = sxx * syy - sxy * sxy;
                        if (det > 1e-3 * (sxx + syy) * (sxx + syy) && det > 0)
                        {
                            jsx = (sxs * syy - sys * sxy) / det;
                            jsy = (sys * sxx - sxs * sxy) / det;
                            jtx = (sxt * syy - syt * sxy) / det;
                            jty = (syt * sxx - sxt * sxy) / det;
                        }
                    }
                }
                const size_t shiftFrom = BetweenShifts.size();
                for (u32 j = 0; j < pb.NumVertices; j++)
                {
                    const long vb = vertexOf(b, SB(pb.Vertices[j]));
                    if (vb < 0 || seenVtx[vb])
                        continue;
                    seenVtx[vb] = 1;
                    const Vertex& v = b.Verts[vb];
                    const s32 cx = v.HiresPosition[0] / kCell, cy = v.HiresPosition[1] / kCell;
                    // A corner that lies exactly where a paired corner of another polygon lies is the same point of the
                    // same thing, entered twice: it goes where that one goes. (Measured against what lies around it
                    // instead, a bin's mouth, a plain dark triangle coming in over the bottom edge, found the floor
                    // and the bin's sides moving apart, got no move, and one corner of it stood still while the other
                    // two went 3 pixels: a streak of floor across the mouth)
                    // (tests, MELONDS_NANO_SMOOTH_WELD=0: not)
                    static const bool weldOff = getenv("MELONDS_NANO_SMOOTH_WELD") && getenv("MELONDS_NANO_SMOOTH_WELD")[0] == '0';
                    if (!weldOff && v.HiresPosition[0] > 3 && v.HiresPosition[0] < 256 * 16 - 3 && v.HiresPosition[1] > 3 && v.HiresPosition[1] < 192 * 16 - 3)
                    {
                        if (!gridMade)
                            makeGrid();
                        bool welded = false;
                        if (const std::vector<u32>* cell = cellAt(cx, cy))
                            for (u32 k : *cell)
                            {
                                const Vertex& qb = b.Verts[BetweenVerts[k].B];
                                if (qb.HiresPosition[0] != v.HiresPosition[0] || qb.HiresPosition[1] != v.HiresPosition[1])
                                    continue;
                                const Vertex& qa = a.Verts[BetweenVerts[k].A];
                                BetweenShifts.push_back({(u32)vb, qa.HiresPosition[0] - qb.HiresPosition[0], qa.HiresPosition[1] - qb.HiresPosition[1],
                                                         qa.FinalPosition[0] - qb.FinalPosition[0], qa.FinalPosition[1] - qb.FinalPosition[1], 0, 0});
                                welded = true;
                                break;
                            }
                        if (welded)
                        {
                            any = true;
                            continue;
                        }
                    }
                    // (the rings of cells around it until some paired vertices are found, 4 cells out at most)
                    double sw = 0, hx = 0, hy = 0, fx = 0, fy = 0;
                    near.clear();
                    for (int ring = 0; ring <= 4 && sw == 0; ring++)
                        for (int dy = -ring; dy <= ring; dy++)
                            for (int dx = -ring; dx <= ring; dx++)
                            {
                                if (std::max(std::abs(dx), std::abs(dy)) != ring)
                                    continue;
                                const std::vector<u32>* cell = cellAt(cx + dx, cy + dy);
                                if (!cell)
                                    continue;
                                for (u32 k : *cell)
                                {
                                    const Vertex& qb = b.Verts[BetweenVerts[k].B];
                                    const Vertex& qa = a.Verts[BetweenVerts[k].A];
                                    const double ex = (qb.HiresPosition[0] - v.HiresPosition[0]) / 16.0;
                                    const double ey = (qb.HiresPosition[1] - v.HiresPosition[1]) / 16.0;
                                    const double wt = 1.0 / (1.0 + ex * ex + ey * ey);
                                    sw += wt;
                                    hx += wt * (qa.HiresPosition[0] - qb.HiresPosition[0]);
                                    hy += wt * (qa.HiresPosition[1] - qb.HiresPosition[1]);
                                    fx += wt * (qa.FinalPosition[0] - qb.FinalPosition[0]);
                                    fy += wt * (qa.FinalPosition[1] - qb.FinalPosition[1]);
                                    near.push_back(k);
                                }
                            }
                    if (byList && own == BetweenOwnMove.end())
                    {
                        sw = 1.0;
                        hx = lhx;
                        hy = lhy;
                        fx = lfx;
                        fy = lfy;
                        near.clear();
                    }
                    // (an inside corner the earlier polygon has no partner for has just come onto the screen: it moves as
                    // what is around it does, not by the polygon's mean. A ground polygon reaching up the whole
                    // screen has its far corners moving half as far as this one)
                    const bool ownCorner = v.HiresPosition[0] <= 3 || v.HiresPosition[0] >= 256 * 16 - 3 || v.HiresPosition[1] <= 3 ||
                                           v.HiresPosition[1] >= 192 * 16 - 3 || sw == 0;
                    if (own != BetweenOwnMove.end() && ownCorner)
                    {
                        // (the polygon's own move, from its corners that are the same in both frames)
                        sw = 1.0;
                        hx = own->second.HX;
                        hy = own->second.HY;
                        fx = own->second.FX;
                        fy = own->second.FY;
                        near.clear();
                    }
                    if (sw == 0)
                        continue;
                    // (only where the vertices around it move alike, within 3 pixels of their mean: at a seam
                    // between things moving apart the later frame's place stays)
                    bool alike = true;
                    for (u32 k : near)
                    {
                        const Vertex& qb = b.Verts[BetweenVerts[k].B];
                        const Vertex& qa = a.Verts[BetweenVerts[k].A];
                        if (std::abs(qa.HiresPosition[0] - qb.HiresPosition[0] - hx / sw) > 48.0 ||
                            std::abs(qa.HiresPosition[1] - qb.HiresPosition[1] - hy / sw) > 48.0)
                        {
                            alike = false;
                            break;
                        }
                    }
                    // (not alike: the middle one of their moves, each way, instead of none. Standing at the later frame's
                    // place while everything around runs on at 6 pixels a frame, a tree coming in over the bottom edge
                    // jumped ahead of the ground and its shadow every second frame: with the player running, things
                    // nearer and further move 3 pixels apart everywhere)
                    // (tests, MELONDS_NANO_SMOOTH_SHIFT_MEDIAN=0: none, as before)
                    static const bool medianOff = getenv("MELONDS_NANO_SMOOTH_SHIFT_MEDIAN") && getenv("MELONDS_NANO_SMOOTH_SHIFT_MEDIAN")[0] == '0';
                    if (!alike && (medianOff || near.size() < 3))
                        continue;
                    if (!alike)
                    {
                        static thread_local std::vector<s32> mvx, mvy, mfx, mfy;
                        mvx.clear(); mvy.clear(); mfx.clear(); mfy.clear();
                        for (u32 k : near)
                        {
                            const Vertex& qb = b.Verts[BetweenVerts[k].B];
                            const Vertex& qa = a.Verts[BetweenVerts[k].A];
                            mvx.push_back(qa.HiresPosition[0] - qb.HiresPosition[0]);
                            mvy.push_back(qa.HiresPosition[1] - qb.HiresPosition[1]);
                            mfx.push_back(qa.FinalPosition[0] - qb.FinalPosition[0]);
                            mfy.push_back(qa.FinalPosition[1] - qb.FinalPosition[1]);
                        }
                        const size_t mid = mvx.size() / 2;
                        std::nth_element(mvx.begin(), mvx.begin() + mid, mvx.end());
                        std::nth_element(mvy.begin(), mvy.begin() + mid, mvy.end());
                        std::nth_element(mfx.begin(), mfx.begin() + mid, mfx.end());
                        std::nth_element(mfy.begin(), mfy.begin() + mid, mfy.end());
                        sw = 1.0;
                        hx = mvx[mid];
                        hy = mvy[mid];
                        fx = mfx[mid];
                        fy = mfy[mid];
                    }
                    // (a vertex on the screen's edge is where the edge cut the polygon: it stays on that edge. Moved
                    // off the screen it drew streaks across the picture)
                    const bool edgeX = v.HiresPosition[0] <= 3 || v.HiresPosition[0] >= 256 * 16 - 3;
                    const bool edgeY = v.HiresPosition[1] <= 3 || v.HiresPosition[1] >= 192 * 16 - 3;
                    // (the part of the move it does not make: the texture's point under it moves on by that much)
                    // (tests, MELONDS_NANO_SMOOTH_EDGE_J=0: a held corner keeps its texture coordinates)
                    static const bool noJ = getenv("MELONDS_NANO_SMOOTH_EDGE_J") && getenv("MELONDS_NANO_SMOOTH_EDGE_J")[0] == '0';
                    if (noJ)
                        jsx = jsy = jtx = jty = 0.0;
                    const double lx = edgeX ? hx / sw : 0.0, ly = edgeY ? hy / sw : 0.0;
                    // A corner on one edge of the screen is where that edge cuts a side of the polygon. As the polygon
                    // slides, the cut runs along the side: the corner moves along the screen's edge by the side's
                    // slope, and shows the side's texture at the new cut. Held in place the cut stayed where the later
                    // frame has it: a polygon leaving the screen was too small in every picture between, by a wedge
                    // that the floor beside it filled (a rug's blue field at the screen's edge, cut across in orange)
                    // (tests, MELONDS_NANO_SMOOTH_EDGE_RUN=0: held)
                    static const bool runOff = getenv("MELONDS_NANO_SMOOTH_EDGE_RUN") && getenv("MELONDS_NANO_SMOOTH_EDGE_RUN")[0] == '0';
                    // (only a cut: the edge cuts a polygon in two places, so a cut has a neighbour on the same edge. A
                    // corner of the polygon's own that has just come in, a fifth of a pixel from the edge, has none:
                    // run along one of its sides it left the other, and the polygon beside it, which shares that
                    // other side, kept it: a wedge 2.6 pixels wide up the whole side between the two)
                    // (tests, MELONDS_NANO_SMOOTH_EDGE_RUN_ANY=1: any corner at an edge)
                    static const bool runAny = getenv("MELONDS_NANO_SMOOTH_EDGE_RUN_ANY") && getenv("MELONDS_NANO_SMOOTH_EDGE_RUN_ANY")[0] == '1';
                    bool isCut = runAny;
                    for (int step = -1; step <= 1 && !isCut; step += 2)
                    {
                        const Vertex* q = SB(pb.Vertices[(j + pb.NumVertices + step) % pb.NumVertices]);
                        isCut = edgeX ? (std::abs(q->HiresPosition[0] - v.HiresPosition[0]) <= 3)
                                      : (std::abs(q->HiresPosition[1] - v.HiresPosition[1]) <= 3);
                    }
                    if (!runOff && edgeX != edgeY && isCut)
                    {
                        const int ax = edgeX ? 0 : 1;      // (the axis across the edge)
                        const Vertex* side = nullptr;
                        for (int step = -1; step <= 1 && !side; step += 2)
                        {
                            const Vertex* q = SB(pb.Vertices[(j + pb.NumVertices + step) % pb.NumVertices]);
                            const bool qOn = ax == 0 ? (q->HiresPosition[0] <= 3 || q->HiresPosition[0] >= 256 * 16 - 3)
                                                     : (q->HiresPosition[1] <= 3 || q->HiresPosition[1] >= 192 * 16 - 3);
                            if (!qOn && std::abs(q->HiresPosition[ax] - v.HiresPosition[ax]) >= 16)
                                side = q;
                        }
                        if (side)
                        {
                            // (how far along the side the cut runs for the move across the edge)
                            const double k = (ax == 0 ? hx : hy) / sw / (double)(v.HiresPosition[ax] - side->HiresPosition[ax]);
                            if (std::abs(k) <= 1.0)
                            {
                                const int ay = ax ^ 1;
                                const double along = (ax == 0 ? hy : hx) / sw - k * (v.HiresPosition[ay] - side->HiresPosition[ay]);
                                const double alongF = (ax == 0 ? fy : fx) / sw - k * (v.FinalPosition[ay] - side->FinalPosition[ay]);
                                BetweenShifts.push_back({(u32)vb, ax == 0 ? 0 : (s32)lrint(along), ax == 0 ? (s32)lrint(along) : 0,
                                                         ax == 0 ? 0 : (s32)lrint(alongF), ax == 0 ? (s32)lrint(alongF) : 0,
                                                         (s32)lrint(-k * (v.TexCoords[0] - side->TexCoords[0])),
                                                         (s32)lrint(-k * (v.TexCoords[1] - side->TexCoords[1]))});
                                any = true;
                                continue;
                            }
                        }
                    }
                    // A corner inside the screen whose earlier place lies off it has just come in: the earlier frame
                    // had the screen's edge cut that side instead. Its earlier place is taken as that cut: where the
                    // side to a neighbour that stays inside, moved alike, crosses the edge, with the side's texture
                    // there. (Kept on the screen by its coordinates alone it left the side's line: a strip along a
                    // railing coming up from the bottom stood up to 1.4 pixels off the floor's shadow beside it, a
                    // light stripe down the whole railing in every picture between)
                    // (OFF unless MELONDS_NANO_SMOOTH_EDGE_ENTER=1: tried against a light stripe along a railing, whose
                    // cause was another (two polygons of other colours paired); it did nothing there and made the
                    // Pokemon Center's edge worse, 110 px to 1171)
                    static const bool enterOff = !(getenv("MELONDS_NANO_SMOOTH_EDGE_ENTER") && getenv("MELONDS_NANO_SMOOTH_EDGE_ENTER")[0] == '1');
                    if (!enterOff && !edgeX && !edgeY)
                    {
                        const double dx = hx / sw, dy = hy / sw;
                        const double ex = v.HiresPosition[0] + dx, ey = v.HiresPosition[1] + dy;
                        const double maxX = 256.0 * 16.0, maxY = 192.0 * 16.0;
                        if (ex < 0 || ex > maxX || ey < 0 || ey > maxY)
                        {
                            bool done = false;
                            for (int step = -1; step <= 1 && !done; step += 2)
                            {
                                const Vertex* q = SB(pb.Vertices[(j + pb.NumVertices + step) % pb.NumVertices]);
                                const double qx = q->HiresPosition[0] + dx, qy = q->HiresPosition[1] + dy;
                                if (qx < 0 || qx > maxX || qy < 0 || qy > maxY)
                                    continue;
                                // (how far along the side from the earlier place to the neighbour the screen begins)
                                double along = 0.0;
                                if (ex < 0)
                                    along = std::max(along, (0 - ex) / (qx - ex));
                                if (ex > maxX)
                                    along = std::max(along, (maxX - ex) / (qx - ex));
                                if (ey < 0)
                                    along = std::max(along, (0 - ey) / (qy - ey));
                                if (ey > maxY)
                                    along = std::max(along, (maxY - ey) / (qy - ey));
                                if (!(along >= 0.0 && along <= 1.0))
                                    continue;
                                const double cx = ex + along * (qx - ex), cy = ey + along * (qy - ey);
                                BetweenShifts.push_back({(u32)vb, (s32)lrint(cx - v.HiresPosition[0]), (s32)lrint(cy - v.HiresPosition[1]),
                                                         (s32)lrint((cx - v.HiresPosition[0]) / 16.0), (s32)lrint((cy - v.HiresPosition[1]) / 16.0),
                                                         (s32)lrint(along * (q->TexCoords[0] - v.TexCoords[0])),
                                                         (s32)lrint(along * (q->TexCoords[1] - v.TexCoords[1]))});
                                any = true;
                                done = true;
                            }
                            if (done)
                                continue;
                        }
                    }
                    BetweenShifts.push_back({(u32)vb, edgeX ? 0 : (s32)lrint(hx / sw), edgeY ? 0 : (s32)lrint(hy / sw),
                                             edgeX ? 0 : (s32)lrint(fx / sw), edgeY ? 0 : (s32)lrint(fy / sw),
                                             (s32)lrint(-(jsx * lx + jsy * ly)), (s32)lrint(-(jtx * lx + jty * ly))});
                    any = true;
                }
                // Two cuts next to each other on one edge whose runs CROSS: where they meet the polygon's own corner
                // stood in the earlier frame, inside the screen, and has since left over that edge. Run on, each cut
                // went past the end of its side, one of them 12 pixels down the edge, a strip's corner pulled out
                // along the screen's left side. Both go to where their two sides meet
                // (tests, MELONDS_NANO_SMOOTH_EDGE_MEET=0: not)
                static const bool meetOff = getenv("MELONDS_NANO_SMOOTH_EDGE_MEET") && getenv("MELONDS_NANO_SMOOTH_EDGE_MEET")[0] == '0';
                for (u32 j = 0; j < pb.NumVertices && !meetOff && pb.NumVertices >= 4; j++)
                {
                    const u32 nvp = pb.NumVertices;
                    const Vertex* v1 = SB(pb.Vertices[j]);
                    const Vertex* v2 = SB(pb.Vertices[(j + 1) % nvp]);
                    const Vertex* q1 = SB(pb.Vertices[(j + nvp - 1) % nvp]);
                    const Vertex* q2 = SB(pb.Vertices[(j + 2) % nvp]);
                    const int on = edgeOf(v1);
                    if (on != edgeOf(v2) || !(on == 1 || on == 2 || on == 4 || on == 8) || edgeOf(q1) == on || edgeOf(q2) == on)
                        continue;
                    const long i1 = vertexOf(b, v1), i2 = vertexOf(b, v2);
                    BetweenShift* s1 = nullptr;
                    BetweenShift* s2 = nullptr;
                    for (size_t q = shiftFrom; q < BetweenShifts.size(); q++)
                    {
                        if ((long)BetweenShifts[q].B == i1)
                            s1 = &BetweenShifts[q];
                        if ((long)BetweenShifts[q].B == i2)
                            s2 = &BetweenShifts[q];
                    }
                    if (!s1 || !s2 || s1 == s2)
                        continue;
                    const int ay = (on & 3) ? 1 : 0;
                    const double d = v2->HiresPosition[ay] - v1->HiresPosition[ay];
                    const double dThen = d + (ay ? s2->HY - s1->HY : s2->HX - s1->HX);
                    if (d * dThen >= 0)
                        continue;
                    // (the two sides as the earlier frame has them: through each cut's earlier place, the side's way)
                    const double c1x = v1->HiresPosition[0] + s1->HX, c1y = v1->HiresPosition[1] + s1->HY;
                    const double c2x = v2->HiresPosition[0] + s2->HX, c2y = v2->HiresPosition[1] + s2->HY;
                    const double d1x = q1->HiresPosition[0] - v1->HiresPosition[0], d1y = q1->HiresPosition[1] - v1->HiresPosition[1];
                    const double d2x = q2->HiresPosition[0] - v2->HiresPosition[0], d2y = q2->HiresPosition[1] - v2->HiresPosition[1];
                    const double den = d1x * d2y - d1y * d2x;
                    if (std::abs(den) < 1.0)
                        continue;
                    const double u1 = ((c2x - c1x) * d2y - (c2y - c1y) * d2x) / den;
                    const double u2 = ((c2x - c1x) * d1y - (c2y - c1y) * d1x) / den;
                    if (u1 < 0.0 || u1 > 1.0 || u2 < 0.0 || u2 > 1.0)
                        continue;
                    const double px = c1x + u1 * d1x, py = c1y + u1 * d1y;
                    const BetweenShift o1 = *s1, o2 = *s2;
                    BetweenMeets.push_back({v1->HiresPosition[0], v1->HiresPosition[1], (s32)lrint(px - v1->HiresPosition[0]), (s32)lrint(py - v1->HiresPosition[1]), q1->HiresPosition[0], q1->HiresPosition[1]});
                    BetweenMeets.push_back({v2->HiresPosition[0], v2->HiresPosition[1], (s32)lrint(px - v2->HiresPosition[0]), (s32)lrint(py - v2->HiresPosition[1]), q2->HiresPosition[0], q2->HiresPosition[1]});
                    *s1 = {o1.B, (s32)lrint(px - v1->HiresPosition[0]), (s32)lrint(py - v1->HiresPosition[1]),
                           (s32)lrint((px - v1->HiresPosition[0]) / 16.0), (s32)lrint((py - v1->HiresPosition[1]) / 16.0),
                           (s32)lrint(o1.DS + u1 * (q1->TexCoords[0] - v1->TexCoords[0])), (s32)lrint(o1.DT + u1 * (q1->TexCoords[1] - v1->TexCoords[1]))};
                    *s2 = {o2.B, (s32)lrint(px - v2->HiresPosition[0]), (s32)lrint(py - v2->HiresPosition[1]),
                           (s32)lrint((px - v2->HiresPosition[0]) / 16.0), (s32)lrint((py - v2->HiresPosition[1]) / 16.0),
                           (s32)lrint(o2.DS + u2 * (q2->TexCoords[0] - v2->TexCoords[0])), (s32)lrint(o2.DT + u2 * (q2->TexCoords[1] - v2->TexCoords[1]))};
                }
                // (also a polygon whose corners all went with partners of their own, by the edge rules: none of its
                // corners is shifted here, but they move, and the polygon must be set up again for where they are.
                // Left as the later frame set it up, its edges were walked with the old slopes over the new corners:
                // streaks across the whole screen for three pictures, wherever every corner of the polygons at the
                // edge had found its partner, the first step of a walk)
                // (every polygon without a pair, whether a corner of its own was shifted here or not: its corners
                // may all have been moved already, as corners of the polygons beside it)
                (void)any;
                BetweenShiftPolys.push_back((u32)ib);
            }
            // (and the polygons beside such a pair of cuts: a cut of theirs at the same place lies on the same side, and
            // goes to the same point. Run on by itself it stood 5 pixels along the edge from its neighbour's, a crack up
            // the side the two share)
            // (the same side: the cut's neighbour in that polygon is the side's other end)
            // (OFF unless MELONDS_NANO_SMOOTH_EDGE_MEET_CARRY=1: it closed the crack at frame 1534 only in part, 398 px
            // to 370, and took cuts off the screen's left edge at frame 586, a column of 363 px)
            static const bool carryOn = getenv("MELONDS_NANO_SMOOTH_EDGE_MEET_CARRY") && getenv("MELONDS_NANO_SMOOTH_EDGE_MEET_CARRY")[0] == '1';
            for (const BetweenMeet& mt : BetweenMeets)
                for (u32 ip : BetweenShiftPolys)
                {
                    if (!carryOn)
                        break;
                    const Polygon& po = b.Polys[ip];
                    for (u32 j = 0; j < po.NumVertices; j++)
                    {
                        const Vertex* q = SB(po.Vertices[j]);
                        if (std::abs(q->HiresPosition[0] - mt.X) > 3 || std::abs(q->HiresPosition[1] - mt.Y) > 3)
                            continue;
                        bool side = false;
                        for (int step = -1; step <= 1; step += 2)
                        {
                            const Vertex* e = SB(po.Vertices[(j + po.NumVertices + step) % po.NumVertices]);
                            side = side || (std::abs(e->HiresPosition[0] - mt.QX) <= 3 && std::abs(e->HiresPosition[1] - mt.QY) <= 3);
                        }
                        const long iq = vertexOf(b, q);
                        if (!side || iq < 0)
                            continue;
                        for (BetweenShift& sh : BetweenShifts)
                        {
                            if ((long)sh.B != iq || (sh.HX == mt.HX && sh.HY == mt.HY))
                                continue;
                            const double was = std::hypot((double)sh.HX, (double)sh.HY), now = std::hypot((double)mt.HX, (double)mt.HY);
                            const double r = was > 1.0 ? std::min(now / was, 1.0) : 0.0;
                            sh = {sh.B, mt.HX, mt.HY, (s32)lrint(mt.HX / 16.0), (s32)lrint(mt.HY / 16.0), (s32)lrint(sh.DS * r), (s32)lrint(sh.DT * r)};
                        }
                    }
                }
            // The earlier frame's polygons that have LEFT the screen by the later one: no polygon of the later frame is
            // theirs, and the pictures between showed nothing of them, a strip along the edge the scene moves toward
            // where a neighbour held on the edge stood in, its texture run on, right for a tiled floor and wrong for
            // a roof under the sky (a band along the screen's top). They are drawn too: each moved on by what moves
            // around it, as far as the picture's moment asks. Only an opaque one without a partner whose every corner
            // that move puts off the screen across one edge; scenes that move little
            // (tests, MELONDS_NANO_SMOOTH_LEAVING=0: not)
            static const bool leavingOff = getenv("MELONDS_NANO_SMOOTH_LEAVING") && getenv("MELONDS_NANO_SMOOTH_LEAVING")[0] == '0';
            if (!leavingOff && sceneSmall)
            {
                for (u32 i = 0; i < nb; i++)
                    if (pairOf[i] >= 0 && (u32)pairOf[i] < a.List.size())
                        if (const long ia = polyOf(a, (u32)pairOf[i]); ia >= 0)
                            BetweenUsedA[ia] = 1;
                if (!gridMade)
                    makeGrid();
                const u32 na = std::min<u32>(a.Reg.NumPolygons, (u32)a.List.size());
                for (u32 q = 0; q < na && BetweenLeaving.size() < 64; q++)
                {
                    const long ia = polyOf(a, q);
                    if (ia < 0 || BetweenUsedA[ia])
                        continue;
                    const Polygon& pa = a.Polys[ia];
                    if (pa.NumVertices < 3 || pa.NumVertices > 10 || pa.Translucent || pa.IsShadow || pa.IsShadowMask || pa.Degenerate)
                        continue;
                    // (how things move where it lies: the paired corners in the cells round its first corner)
                    const Vertex* v0 = SA(pa.Vertices[0]);
                    const s32 cx0 = v0->HiresPosition[0] / kCell, cy0 = v0->HiresPosition[1] / kCell;
                    double sx = 0, sy = 0, sw = 0;
                    for (int ring = 0; ring <= 2 && sw == 0; ring++)
                        for (int dy = -ring; dy <= ring; dy++)
                            for (int dx = -ring; dx <= ring; dx++)
                            {
                                if (std::max(std::abs(dx), std::abs(dy)) != ring)
                                    continue;
                                const std::vector<u32>* cell = cellAt(cx0 + dx, cy0 + dy);
                                if (!cell)
                                    continue;
                                for (u32 k : *cell)
                                {
                                    sx += b.Verts[BetweenVerts[k].B].HiresPosition[0] - a.Verts[BetweenVerts[k].A].HiresPosition[0];
                                    sy += b.Verts[BetweenVerts[k].B].HiresPosition[1] - a.Verts[BetweenVerts[k].A].HiresPosition[1];
                                    sw += 1;
                                }
                            }
                    if (sw == 0)
                        continue;
                    const s32 fx = (s32)lrint(sx / sw), fy = (s32)lrint(sy / sw);
                    // (off the screen across one edge with that move, every corner; and on it before)
                    int off = 15;
                    bool was = false;
                    for (u32 j = 0; j < pa.NumVertices; j++)
                    {
                        const Vertex* v = SA(pa.Vertices[j]);
                        const s32 nx = v->HiresPosition[0] + fx, ny = v->HiresPosition[1] + fy;
                        off &= (nx <= 8 ? 1 : 0) | (nx >= 256 * 16 - 8 ? 2 : 0) | (ny <= 8 ? 4 : 0) | (ny >= 192 * 16 - 8 ? 8 : 0);
                        was = was || (v->HiresPosition[0] > 16 && v->HiresPosition[0] < 256 * 16 - 16 && v->HiresPosition[1] > 16 &&
                                      v->HiresPosition[1] < 192 * 16 - 16);
                    }
                    if (off == 0 || !was)
                        continue;
                    BetweenLeaving.push_back({(u32)ia, fx, fy});
                }
            }
        }
    }
    // (tests, MELONDS_NANO_SMOOTH_EDGE_LOG=1: corners sent far, and by which rule)
    if (getenv("MELONDS_NANO_SMOOTH_EDGE_LOG") && t > 0.2f && t < 0.3f)
    {
        int far = 0;
        for (size_t i = 0; i < BetweenVerts.size(); i++)
        {
            const Vertex& vb = b.Verts[BetweenVerts[i].B];
            const Vertex& va = a.Verts[BetweenVerts[i].A];
            const int d = std::max(std::abs(va.HiresPosition[0] - vb.HiresPosition[0]), std::abs(va.HiresPosition[1] - vb.HiresPosition[1]));
            if (d > 12 * 16 && far++ < 12)
                fprintf(stderr, "edgelog f%ld: FAR corner #%zu (%s): now (%.1f,%.1f) then (%.1f,%.1f)\n", gSmoothLogFrame.load(), i, i < BetweenVertsPaired ? "pairs" : "edge rules",
                        vb.HiresPosition[0] / 16.0, vb.HiresPosition[1] / 16.0, va.HiresPosition[0] / 16.0, va.HiresPosition[1] / 16.0);
        }
        int odd = 0;
        for (size_t i = BetweenVertsPaired; i < BetweenVerts.size(); i++)
        {
            const Vertex& vb = b.Verts[BetweenVerts[i].B];
            const Vertex& va = a.Verts[BetweenVerts[i].A];
            const double wr = vb.Position[3] != 0 ? (double)va.Position[3] / (double)vb.Position[3] : 0.0;
            const int dt = std::max(std::abs(va.TexCoords[0] - vb.TexCoords[0]), std::abs(va.TexCoords[1] - vb.TexCoords[1]));
            const int dp = std::max(std::max(std::abs(va.Position[0] - vb.Position[0]), std::abs(va.Position[1] - vb.Position[1])),
                                    std::abs(va.Position[2] - vb.Position[2]));
            if ((wr < 0.8 || wr > 1.25 || dt > 8 * 16 || dp > 4096) && odd++ < 10)
                fprintf(stderr, "edgelog f%ld: ODD corner #%zu: now (%.1f,%.1f) w %d tex %d,%d clip %d,%d,%d | then (%.1f,%.1f) w %d tex %d,%d clip %d,%d,%d\n", gSmoothLogFrame.load(), i,
                        vb.HiresPosition[0] / 16.0, vb.HiresPosition[1] / 16.0, vb.Position[3], vb.TexCoords[0] >> 4, vb.TexCoords[1] >> 4, vb.Position[0],
                        vb.Position[1], vb.Position[2], va.HiresPosition[0] / 16.0, va.HiresPosition[1] / 16.0, va.Position[3], va.TexCoords[0] >> 4,
                        va.TexCoords[1] >> 4, va.Position[0], va.Position[1], va.Position[2]);
        }
        if (odd)
            fprintf(stderr, "edgelog f%ld: %d odd corners of %zu from the edge rules\n", gSmoothLogFrame.load(), odd, BetweenVerts.size() - BetweenVertsPaired);
        int farShift = 0;
        for (const BetweenShift& sh : BetweenShifts)
            if ((std::abs(sh.HX) > 12 * 16 || std::abs(sh.HY) > 12 * 16) && farShift++ < 12)
                fprintf(stderr, "edgelog f%ld: FAR shift: (%.1f,%.1f) by %.1f,%.1f\n", gSmoothLogFrame.load(), b.Verts[sh.B].HiresPosition[0] / 16.0, b.Verts[sh.B].HiresPosition[1] / 16.0,
                        sh.HX / 16.0, sh.HY / 16.0);
        if (far || farShift)
            fprintf(stderr, "edgelog f%ld: %d corners and %d shifts over 12 px, of %zu and %zu\n", gSmoothLogFrame.load(), far, farShift, BetweenVerts.size(), BetweenShifts.size());
    }
    // t in 256ths
    const s64 w = std::clamp((s64)lrintf(t * 256.0f), (s64)0, (s64)256);
    auto mix = [w](s32 x, s32 y) -> s32 { return x + (s32)((((s64)y - x) * w + 128) >> 8); };
    // (tests, MELONDS_NANO_SMOOTH_EDGE_POSONLY=1: the edge rules' corners move on the screen only, their clip position,
    // colour and texture stay the later frame's; =2: the texture too is mixed)
    static const int posOnly = getenv("MELONDS_NANO_SMOOTH_EDGE_POSONLY") ? atoi(getenv("MELONDS_NANO_SMOOTH_EDGE_POSONLY")) : 0;
    size_t bvAt = 0;
    for (const BetweenVertex& bv : BetweenVerts)
    {
        const Vertex& vb = b.Verts[bv.B];
        const Vertex& va = a.Verts[bv.A];
        Vertex& vm = m.Verts[bv.B];
        // (tests, MELONDS_NANO_SMOOTH_EDGE_VONLY=LO:HI: of the edge rules' corners only those LO to HI-1 move)
        static int vLo = 0, vHi = 1 << 30;
        static bool vRead = false;
        if (!vRead)
        {
            vRead = true;
            if (const char* e = getenv("MELONDS_NANO_SMOOTH_EDGE_VONLY"))
                sscanf(e, "%d:%d", &vLo, &vHi);
        }
        const size_t at = (size_t)(&bv - BetweenVerts.data());
        if (at >= BetweenVertsPaired && ((int)(at - BetweenVertsPaired) < vLo || (int)(at - BetweenVertsPaired) >= vHi))
            continue;
        if (posOnly && bvAt++ >= BetweenVertsPaired)
        {
            vm.FinalPosition[0] = mix(va.FinalPosition[0], vb.FinalPosition[0]);
            vm.FinalPosition[1] = mix(va.FinalPosition[1], vb.FinalPosition[1]);
            vm.HiresPosition[0] = mix(va.HiresPosition[0], vb.HiresPosition[0]);
            vm.HiresPosition[1] = mix(va.HiresPosition[1], vb.HiresPosition[1]);
            if (posOnly == 2)
            {
                vm.TexCoords[0] = (s16)mix(va.TexCoords[0], vb.TexCoords[0]);
                vm.TexCoords[1] = (s16)mix(va.TexCoords[1], vb.TexCoords[1]);
            }
            continue;
        }
        for (int c = 0; c < 4; c++)
            vm.Position[c] = mix(va.Position[c], vb.Position[c]);
        vm.FinalPosition[0] = mix(va.FinalPosition[0], vb.FinalPosition[0]);
        vm.FinalPosition[1] = mix(va.FinalPosition[1], vb.FinalPosition[1]);
        vm.HiresPosition[0] = mix(va.HiresPosition[0], vb.HiresPosition[0]);
        vm.HiresPosition[1] = mix(va.HiresPosition[1], vb.HiresPosition[1]);
        for (int c = 0; c < 3; c++)
        {
            vm.Color[c] = mix(va.Color[c], vb.Color[c]);
            vm.FinalColor[c] = mix(va.FinalColor[c], vb.FinalColor[c]);
        }
        // (texture coordinates that jump, a sheet of pictures stepped through: the nearer frame's)
        // (not a corner on the screen's edge: that is a cut, and a cut running along a steep side goes through 20
        // texels in a frame with the player running; given the earlier frame's coordinates whole while its place was
        // mixed, the polygon's texture lay askew for the first picture of the pair: a tree's shadow gone for a frame)
        const bool cutCorner = vb.HiresPosition[0] <= 3 || vb.HiresPosition[0] >= 256 * 16 - 3 || vb.HiresPosition[1] <= 3 || vb.HiresPosition[1] >= 192 * 16 - 3;
        if (!bv.Step && (cutCorner || (std::abs(vb.TexCoords[0] - va.TexCoords[0]) <= 16 * 16 && std::abs(vb.TexCoords[1] - va.TexCoords[1]) <= 16 * 16)))
        {
            vm.TexCoords[0] = (s16)mix(va.TexCoords[0], vb.TexCoords[0]);
            vm.TexCoords[1] = (s16)mix(va.TexCoords[1], vb.TexCoords[1]);
        }
        else
        {
            vm.TexCoords[0] = w < 128 ? va.TexCoords[0] : vb.TexCoords[0];
            vm.TexCoords[1] = w < 128 ? va.TexCoords[1] : vb.TexCoords[1];
        }
    }
    // (the unpaired polygons' vertices: the earlier frame's place as their neighbours give it, mixed the same way)
    for (const BetweenShift& sh : BetweenShifts)
    {
        const Vertex& vb = b.Verts[sh.B];
        Vertex& vm = m.Verts[sh.B];
        // (kept on the screen, as the core's clipping leaves every vertex)
        auto on = [](s32 x, s32 own, s32 most) { return std::clamp(x, std::min<s32>(0, own), std::max(most, own)); };
        vm.HiresPosition[0] = on(mix(vb.HiresPosition[0] + sh.HX, vb.HiresPosition[0]), vb.HiresPosition[0], 255 * 16);
        vm.HiresPosition[1] = on(mix(vb.HiresPosition[1] + sh.HY, vb.HiresPosition[1]), vb.HiresPosition[1], 191 * 16);
        vm.FinalPosition[0] = on(mix(vb.FinalPosition[0] + sh.FX, vb.FinalPosition[0]), vb.FinalPosition[0], 255);
        vm.FinalPosition[1] = on(mix(vb.FinalPosition[1] + sh.FY, vb.FinalPosition[1]), vb.FinalPosition[1], 191);
        vm.TexCoords[0] = (s16)std::clamp(mix(vb.TexCoords[0] + sh.DS, vb.TexCoords[0]), -32768, 32767);
        vm.TexCoords[1] = (s16)std::clamp(mix(vb.TexCoords[1] + sh.DT, vb.TexCoords[1]), -32768, 32767);
    }
    for (u32 ib : BetweenShiftPolys)
    {
        const Polygon& pb = b.Polys[ib];
        Polygon& pm = m.Polys[ib];
        s32 ytop = 192, ybot = 0, xtop = 256, xbot = 0;
        u32 vtop = 0, vbot = 0;
        for (u32 j = 0; j < pb.NumVertices; j++)
        {
            const long at = (long)(pb.Vertices[j] - b.VtxFirst);
            if (at < 0 || at >= (long)m.Verts.size())
                continue;
            const Vertex& vm = m.Verts[at];
            if (vm.FinalPosition[1] < ytop || (vm.FinalPosition[1] == ytop && vm.FinalPosition[0] < xtop))
            {
                xtop = vm.FinalPosition[0];
                ytop = vm.FinalPosition[1];
                vtop = j;
            }
            if (vm.FinalPosition[1] > ybot || (vm.FinalPosition[1] == ybot && vm.FinalPosition[0] > xbot))
            {
                xbot = vm.FinalPosition[0];
                ybot = vm.FinalPosition[1];
                vbot = j;
            }
        }
        pm.VTop = vtop;
        pm.VBottom = vbot;
        pm.YTop = ytop;
        pm.YBottom = ybot;
        pm.XTop = xtop;
        pm.XBottom = xbot;
    }
    for (const BetweenPoly& bp : BetweenPolys)
    {
        const Polygon& pa = a.Polys[bp.A];
        const Polygon& pb = b.Polys[bp.B];
        Polygon& pm = m.Polys[bp.B];
        s32 ytop = 192, ybot = 0, xtop = 256, xbot = 0;
        u32 vtop = 0, vbot = 0;
        bool planeOk = false, planeMove = false;
        double planeX0 = 0, planeY0 = 0, planeZ0 = 0, planeGX = 0, planeGY = 0, planeMX = 0, planeMY = 0;
        for (u32 j = 0; j < bp.N; j++)
        {
            const u32 k = (j + bp.Rot) % bp.N;
            // (depth, Z and W, mixed with the positions. Tests, MELONDS_NANO_SMOOTH_DEPTH_MIX=0: the later frame's for
            // every polygon; tried against a vent on a roof, it turned a handrail into a plank, the texture's
            // perspective going with W)
            static const bool depthMix = !(getenv("MELONDS_NANO_SMOOTH_DEPTH_MIX") && getenv("MELONDS_NANO_SMOOTH_DEPTH_MIX")[0] == '0');
            // (only between corners that are the same point of the polygon: the same texture coordinates in both
            // frames, on the screen's edge in both or in neither. A cut and the corner the loops' starts line it up
            // with are two places at two depths; mixed, a ground polygon the bottom edge had cut rose in front of the
            // row of trees standing on it for the first picture of a pair, and their shadows and trunks were gone.
            // Such a corner keeps the later frame's depth, moved by what the polygon's true corners changed)
            // (tests, MELONDS_NANO_SMOOTH_DEPTH_SAME=0: every corner mixed with its partner by the loops' starts)
            // (OFF unless =1: it cured the trees at 264 and broke the same thing at 226: the ground and the trees' row
            // lie almost in one plane, and whichever of the two is treated another way comes out in front. See
            // DEPTH_Z below instead)
            static const bool depthSameOff = getenv("MELONDS_NANO_SMOOTH_DEPTH_SAME") && getenv("MELONDS_NANO_SMOOTH_DEPTH_SAME")[0] == '0';
            auto samePoint = [&](u32 jj) -> bool
            {
                const u32 kk = (jj + bp.Rot) % bp.N;
                const long ia = (long)(pa.Vertices[kk] - a.VtxFirst);
                if (ia < 0 || ia >= (long)a.Verts.size())
                    return false;
                const Vertex& qa = a.Verts[ia];
                const Vertex& qb = b.Verts[bp.VB[jj]];
                auto onE = [](const Vertex& q) { return q.HiresPosition[0] <= 3 || q.HiresPosition[0] >= 256 * 16 - 3 || q.HiresPosition[1] <= 3 || q.HiresPosition[1] >= 192 * 16 - 3; };
                // (two cuts answer each other whatever their coordinates: a cut runs along its side, and its depth
                // with it; taken as another point, a cut that ran 15 pixels along the bottom edge kept its depth from
                // where it had been, and the ground tilted up over the trees' shadows)
                if (onE(qa) || onE(qb))
                    return onE(qa) && onE(qb);
                return std::abs(qa.TexCoords[0] - qb.TexCoords[0]) <= 8 && std::abs(qa.TexCoords[1] - qb.TexCoords[1]) <= 8;
            };
            // (the whole polygon then, every corner of it: one corner at the later frame's W beside others mixed bent
            // the texture across the polygon, a patch of ground under the lookout's corner)
            const bool anyOther = !depthSameOff && !samePoint(j);
            if (depthMix && anyOther)
            {
                s64 dz = 0;
                int cnt = 0;
                for (u32 q = 0; q < bp.N; q++)
                    if (samePoint(q))
                    {
                        dz += (s64)pa.FinalZ[(q + bp.Rot) % bp.N] - pb.FinalZ[q];
                        cnt++;
                    }
                pm.FinalZ[j] = cnt ? pb.FinalZ[j] + (s32)((dz / cnt) * (256 - w) >> 8) : pb.FinalZ[j];
                pm.FinalW[j] = pb.FinalW[j];
            }
            else if (depthMix)
            {
                // (Z, which decides what is in front, is the LATER frame's for every polygon: then everything stands in
                // the order that frame drew it in, paired or not, cut or not. Mixed by the loops' starts a polygon the
                // edge cuts got a cut's depth at a corner, and where two things lie almost in one plane, the ground and
                // a row of trees with their shadows on it, the wrong one came out in front for the first picture of a
                // pair. W, which carries the texture's perspective, is still mixed)
                // (tests, MELONDS_NANO_SMOOTH_DEPTH_Z=1: Z mixed too, as before)
                // (now: mixed again by default, =0 the later frame's: with the corners told apart above, a corner mixed
                // here is the same point in both frames, and its depth goes with its place)
                static const bool zMix = !(getenv("MELONDS_NANO_SMOOTH_DEPTH_Z") && getenv("MELONDS_NANO_SMOOTH_DEPTH_Z")[0] == '0');
                pm.FinalZ[j] = zMix ? mix(pa.FinalZ[k], pb.FinalZ[j]) : pb.FinalZ[j];
                if (bp.WAlike)
                {
                    const s64 wa = bp.WShift >= 0 ? (s64)pa.FinalW[k] << bp.WShift : (s64)pa.FinalW[k] >> -bp.WShift;
                    pm.FinalW[j] = std::max(1, mix((s32)std::clamp<s64>(wa, 1, 0x7FFFFFFF), pb.FinalW[j]));
                }
            }
            // Z BY THE LATER FRAME'S PLANE. What stands in front of what must come out as the later frame has it: the
            // ground and a row of trees with their shadows lie almost in one plane, and any corner whose depth is a
            // little off puts the wrong one in front for a picture (three ways of mixing were tried, each cured one
            // place and broke another). So every corner takes the depth the later frame's polygon has at the place
            // this corner comes from: the polygon's own plane, depth over the screen, fitted to its corners there, read
            // where the corner lies now less what the polygon has still to move. A true corner reads its own depth; a
            // cut that has run along its side reads the plane where it now cuts
            // (tests, MELONDS_NANO_SMOOTH_DEPTH_PLANE=0: as above)
            static const bool planeOff = getenv("MELONDS_NANO_SMOOTH_DEPTH_PLANE") && getenv("MELONDS_NANO_SMOOTH_DEPTH_PLANE")[0] == '0';
            if (depthMix && !planeOff && bp.N >= 3)
            {
                if (j == 0)
                {
                    // (the plane, least squares over the later frame's corners; and the polygon's move, from its
                    // corners that are the same point in both frames)
                    double mx = 0, my = 0, mz = 0;
                    for (u32 q = 0; q < bp.N; q++)
                    {
                        const Vertex& vq = b.Verts[bp.VB[q]];
                        mx += vq.HiresPosition[0]; my += vq.HiresPosition[1]; mz += pb.FinalZ[q];
                    }
                    mx /= bp.N; my /= bp.N; mz /= bp.N;
                    double sxx = 0, sxy = 0, syy = 0, sxz = 0, syz = 0;
                    for (u32 q = 0; q < bp.N; q++)
                    {
                        const Vertex& vq = b.Verts[bp.VB[q]];
                        const double dx = vq.HiresPosition[0] - mx, dy = vq.HiresPosition[1] - my, dz = pb.FinalZ[q] - mz;
                        sxx += dx * dx; sxy += dx * dy; syy += dy * dy; sxz += dx * dz; syz += dy * dz;
                    }
                    const double det = sxx * syy - sxy * sxy;
                    planeOk = det > 1e-6 * (sxx + syy) * (sxx + syy) && det > 0;
                    planeX0 = mx; planeY0 = my; planeZ0 = mz;
                    planeGX = planeOk ? (sxz * syy - syz * sxy) / det : 0.0;
                    planeGY = planeOk ? (syz * sxx - sxz * sxy) / det : 0.0;
                    double hx = 0, hy = 0;
                    int cnt = 0;
                    for (u32 q = 0; q < bp.N; q++)
                    {
                        const long ia = (long)(pa.Vertices[(q + bp.Rot) % bp.N] - a.VtxFirst);
                        if (ia < 0 || ia >= (long)a.Verts.size())
                            continue;
                        const Vertex& qa = a.Verts[ia];
                        const Vertex& qb = b.Verts[bp.VB[q]];
                        auto onE = [](const Vertex& v) { return v.HiresPosition[0] <= 3 || v.HiresPosition[0] >= 256 * 16 - 3 || v.HiresPosition[1] <= 3 || v.HiresPosition[1] >= 192 * 16 - 3; };
                        if (onE(qa) || onE(qb) || std::abs(qa.TexCoords[0] - qb.TexCoords[0]) > 8 || std::abs(qa.TexCoords[1] - qb.TexCoords[1]) > 8)
                            continue;
                        hx += qa.HiresPosition[0] - qb.HiresPosition[0];
                        hy += qa.HiresPosition[1] - qb.HiresPosition[1];
                        cnt++;
                    }
                    planeMX = cnt ? hx / cnt : 0.0;
                    planeMY = cnt ? hy / cnt : 0.0;
                    planeMove = cnt > 0;
                }
                // (a corner that is the same point in both frames, not a cut, has the later frame's own depth, read
                // off the polygon and not off the fitted plane: on a small steep polygon, a lamp's collar seen edge on,
                // the plane's slope times a corner's half pixel of turning put it behind its neighbour)
                bool ownCornerZ = false;
                {
                    const long ia = (long)(pa.Vertices[k] - a.VtxFirst);
                    if (ia >= 0 && ia < (long)a.Verts.size())
                    {
                        const Vertex& qa = a.Verts[ia];
                        const Vertex& qb = b.Verts[bp.VB[j]];
                        auto onE = [](const Vertex& v) { return v.HiresPosition[0] <= 3 || v.HiresPosition[0] >= 256 * 16 - 3 || v.HiresPosition[1] <= 3 || v.HiresPosition[1] >= 192 * 16 - 3; };
                        ownCornerZ = !onE(qa) && !onE(qb) && std::abs(qa.TexCoords[0] - qb.TexCoords[0]) <= 8 && std::abs(qa.TexCoords[1] - qb.TexCoords[1]) <= 8;
                        // (only in a SMALL polygon the edge does not cut, 16 pixels at most: a big one reads its plane at
                        // every corner, so that all of it lies in one plane with its cuts. With its true corners at their
                        // own depth and its cuts on the plane the ground bent a little and came over a far tree's shadow
                        // at the screen's top)
                        if (ownCornerZ)
                        {
                            s32 x0 = 1 << 30, x1 = -(1 << 30), y0 = 1 << 30, y1 = -(1 << 30);
                            bool cutAny = false;
                            for (u32 q = 0; q < bp.N; q++)
                            {
                                const Vertex& vq = b.Verts[bp.VB[q]];
                                x0 = std::min(x0, vq.HiresPosition[0]); x1 = std::max(x1, vq.HiresPosition[0]);
                                y0 = std::min(y0, vq.HiresPosition[1]); y1 = std::max(y1, vq.HiresPosition[1]);
                                cutAny = cutAny || onE(vq);
                            }
                            ownCornerZ = !cutAny && x1 - x0 <= 256 && y1 - y0 <= 256;
                        }
                    }
                }
                if (planeOk && planeMove && !ownCornerZ)
                {
                    const Vertex& vmj = m.Verts[bp.VB[j]];
                    const double back = (256 - w) / 256.0;
                    const double ex = vmj.HiresPosition[0] - planeMX * back, ey = vmj.HiresPosition[1] - planeMY * back;
                    const double z = planeZ0 + planeGX * (ex - planeX0) + planeGY * (ey - planeY0);
                    pm.FinalZ[j] = (s32)std::clamp(z, 0.0, 16777215.0);
                }
                else
                    pm.FinalZ[j] = pb.FinalZ[j];
            }
            // (the polygon's top and bottom as the core finds them)
            const Vertex& vm = m.Verts[bp.VB[j]];
            if (vm.FinalPosition[1] < ytop || (vm.FinalPosition[1] == ytop && vm.FinalPosition[0] < xtop))
            {
                xtop = vm.FinalPosition[0];
                ytop = vm.FinalPosition[1];
                vtop = j;
            }
            if (vm.FinalPosition[1] > ybot || (vm.FinalPosition[1] == ybot && vm.FinalPosition[0] > xbot))
            {
                xbot = vm.FinalPosition[0];
                ybot = vm.FinalPosition[1];
                vbot = j;
            }
        }
        pm.VTop = vtop;
        pm.VBottom = vbot;
        pm.YTop = ytop;
        pm.YBottom = ybot;
        pm.XTop = xtop;
        pm.XBottom = xbot;
    }
    // the polygons with corners of their own (BetweenSplits): in place of the shared corner, one for each side's cut,
    // each going from that cut to the corner
    if (!BetweenSplits.empty() && m.Bank && m.VtxFirst)
    {
        const size_t vbase = (size_t)(m.VtxFirst - GPU3D.VertexRAM) % 6144;
        for (const BetweenSplit& sp : BetweenSplits)
        {
            if (sp.Poly >= m.Polys.size() || sp.Corner >= b.Polys[sp.Poly].NumVertices)
                continue;
            Polygon& pm = m.Polys[sp.Poly];
            const u32 nv = pm.NumVertices;
            Vertex* const shared = b.Polys[sp.Poly].Vertices[sp.Corner];
            u32 at = nv;
            for (u32 j = 0; j < nv; j++)
                if (pm.Vertices[j] == shared)
                    at = j;
            const u32 count = sp.Second != -1 ? 2 : 1;
            if (at >= nv || nv + count - 1 > 10 || vbase + m.Verts.size() + 2 > 6144)
                continue;
            const Vertex& vb = b.Verts[sp.B];
            Vertex* made[2] = {shared, shared};
            const s32 from[2] = {sp.First, sp.Second};
            for (u32 c = 0; c < count; c++)
            {
                if (from[c] < 0 || from[c] >= (s32)a.Verts.size())
                    continue;
                const Vertex& va = a.Verts[from[c]];
                Vertex vm = vb;
                for (int k = 0; k < 4; k++)
                    vm.Position[k] = mix(va.Position[k], vb.Position[k]);
                vm.FinalPosition[0] = mix(va.FinalPosition[0], vb.FinalPosition[0]);
                vm.FinalPosition[1] = mix(va.FinalPosition[1], vb.FinalPosition[1]);
                vm.HiresPosition[0] = mix(va.HiresPosition[0], vb.HiresPosition[0]);
                vm.HiresPosition[1] = mix(va.HiresPosition[1], vb.HiresPosition[1]);
                for (int k = 0; k < 3; k++)
                {
                    vm.Color[k] = mix(va.Color[k], vb.Color[k]);
                    vm.FinalColor[k] = mix(va.FinalColor[k], vb.FinalColor[k]);
                }
                if (std::abs(vb.TexCoords[0] - va.TexCoords[0]) <= 16 * 16 && std::abs(vb.TexCoords[1] - va.TexCoords[1]) <= 16 * 16)
                {
                    vm.TexCoords[0] = (s16)mix(va.TexCoords[0], vb.TexCoords[0]);
                    vm.TexCoords[1] = (s16)mix(va.TexCoords[1], vb.TexCoords[1]);
                }
                m.Verts.push_back(vm);
                made[c] = m.VtxFirst + (m.Verts.size() - 1);
            }
            if (count == 2)
            {
                for (u32 j = nv; j > at + 1; j--)
                {
                    pm.Vertices[j] = pm.Vertices[j - 1];
                    pm.FinalZ[j] = pm.FinalZ[j - 1];
                    pm.FinalW[j] = pm.FinalW[j - 1];
                }
                pm.FinalZ[at + 1] = pm.FinalZ[at];
                pm.FinalW[at + 1] = pm.FinalW[at];
                pm.Vertices[at + 1] = made[1];
                pm.NumVertices = nv + 1;
            }
            pm.Vertices[at] = made[0];
            s32 ytop = 192, ybot = 0, xtop = 256, xbot = 0;
            u32 vtop = 0, vbot = 0;
            for (u32 j = 0; j < pm.NumVertices; j++)
            {
                const long vi = (long)(pm.Vertices[j] - m.VtxFirst);
                if (vi < 0 || vi >= (long)m.Verts.size())
                    continue;
                const Vertex& v = m.Verts[vi];
                if (v.FinalPosition[1] < ytop || (v.FinalPosition[1] == ytop && v.FinalPosition[0] < xtop))
                {
                    xtop = v.FinalPosition[0];
                    ytop = v.FinalPosition[1];
                    vtop = j;
                }
                if (v.FinalPosition[1] > ybot || (v.FinalPosition[1] == ybot && v.FinalPosition[0] > xbot))
                {
                    xbot = v.FinalPosition[0];
                    ybot = v.FinalPosition[1];
                    vbot = j;
                }
            }
            pm.VTop = vtop;
            pm.VBottom = vbot;
            pm.YTop = ytop;
            pm.YBottom = ybot;
            pm.XTop = xtop;
            pm.XBottom = xbot;
            BetweenSplitMade = true;
        }
    }
    // the polygons that have left the screen (BetweenLeaving), added after the scene's own: copies of the earlier
    // frame's, their corners moved on by t of their move and kept on the screen, in free places of the polygon and
    // vertex banks behind the scene's (the scene is put into the core's own banks to be drawn, ExchangeKeptScene())
    if (!BetweenLeaving.empty() && m.Bank && m.VtxFirst && !a.TexID.empty() && m.TexID.size() == m.Polys.size())
    {
        const size_t vbase = (size_t)(m.VtxFirst - GPU3D.VertexRAM) % 6144;
        for (const BetweenLeave& lv : BetweenLeaving)
        {
            const Polygon& pa = a.Polys[lv.A];
            if (m.Polys.size() + 1 > 2048 || vbase + m.Verts.size() + pa.NumVertices > 6144 || lv.A >= a.TexID.size())
                break;
            Polygon pm = pa;
            s32 ytop = 192, ybot = 0, xtop = 256, xbot = 0;
            u32 vtop = 0, vbot = 0;
            bool ok = true;
            const size_t first = m.Verts.size();
            for (u32 j = 0; j < pa.NumVertices && ok; j++)
            {
                const long at = (long)(pa.Vertices[j] - a.VtxFirst);
                if (at < 0 || at >= (long)a.Verts.size())
                {
                    ok = false;
                    break;
                }
                Vertex v = a.Verts[at];
                v.HiresPosition[0] = std::clamp(v.HiresPosition[0] + (s32)((s64)lv.FX * w >> 8), 0, 256 * 16);
                v.HiresPosition[1] = std::clamp(v.HiresPosition[1] + (s32)((s64)lv.FY * w >> 8), 0, 192 * 16);
                v.FinalPosition[0] = std::clamp(v.HiresPosition[0] >> 4, 0, 255);
                v.FinalPosition[1] = std::clamp(v.HiresPosition[1] >> 4, 0, 191);
                m.Verts.push_back(v);
                pm.Vertices[j] = m.VtxFirst + (m.Verts.size() - 1);
                if (v.FinalPosition[1] < ytop || (v.FinalPosition[1] == ytop && v.FinalPosition[0] < xtop))
                {
                    xtop = v.FinalPosition[0];
                    ytop = v.FinalPosition[1];
                    vtop = j;
                }
                if (v.FinalPosition[1] > ybot || (v.FinalPosition[1] == ybot && v.FinalPosition[0] > xbot))
                {
                    xbot = v.FinalPosition[0];
                    ybot = v.FinalPosition[1];
                    vbot = j;
                }
            }
            if (!ok)
            {
                m.Verts.resize(first);
                continue;
            }
            pm.VTop = vtop;
            pm.VBottom = vbot;
            pm.YTop = ytop;
            pm.YBottom = ybot;
            pm.XTop = xtop;
            pm.XBottom = xbot;
            m.Polys.push_back(pm);
            // (FIRST in the list, drawn before the scene's own: a polygon that lies in the same plane as one of them, the
            // plain ground under a ground piece that carries a tree's shadow, loses to it as it did in its own frame.
            // Drawn last it covered the shadow for the first picture between, a patch of bare ground under a tree)
            m.List.insert(m.List.begin(), m.Bank + (m.Polys.size() - 1));
            m.TexID.push_back(a.TexID[lv.A]);
            m.TexLayer.push_back(lv.A < a.TexLayer.size() ? a.TexLayer[lv.A] : 0);
            m.Reg.NumPolygons++;
            BetweenAdded++;
        }
    }
    // (tests, MELONDS_NANO_SMOOTH_WHO=X:Y:FRAME, DS pixels: at that emulated frame's first quarter, every polygon over
    // that point (as the later frame or the picture between has it): its corners there and here, and what was done
    // with it: 1 paired and mixed, 2 found cut another way, 4 has a move of its own, 8 matched by its corners to an
    // earlier polygon; its look and first corner's colour)
    {
        static float wx = -1, wy = -1;
        static long wf = -1;
        static bool wr = false;
        if (!wr)
        {
            wr = true;
            if (const char* e = getenv("MELONDS_NANO_SMOOTH_WHO"))
                sscanf(e, "%f:%f:%ld", &wx, &wy, &wf);
        }
        if (wf >= 0 && t > 0.2f && t < 0.3f && std::labs(gSmoothLogFrame.load() - wf) <= 1)
        {
            // (and the corners with partners within 24 pixels of the point: where each lies and how far its partner is)
            fprintf(stderr, "who f%ld: the scene's usual move %.1f,%.1f px (edge rules %s)\n", gSmoothLogFrame.load(), BetweenUsual[0] / 16.0,
                    BetweenUsual[1] / 16.0, BetweenUsual[2] ? "on" : "OFF");
            fprintf(stderr, "who f%ld: corners near:", gSmoothLogFrame.load());
            for (size_t q = 0; q < BetweenVerts.size(); q++)
            {
                const Vertex& vb = b.Verts[BetweenVerts[q].B];
                const Vertex& va = a.Verts[BetweenVerts[q].A];
                if (std::abs(vb.HiresPosition[0] / 16.0f - wx) > 24 || std::abs(vb.HiresPosition[1] / 16.0f - wy) > 24)
                    continue;
                fprintf(stderr, " %s(%.1f,%.1f)%+.1f,%+.1f", q < BetweenVertsPaired ? "" : "e", vb.HiresPosition[0] / 16.0, vb.HiresPosition[1] / 16.0,
                        (va.HiresPosition[0] - vb.HiresPosition[0]) / 16.0, (va.HiresPosition[1] - vb.HiresPosition[1]) / 16.0);
            }
            fprintf(stderr, "\n");
            const u32 np = std::min<u32>(std::min<u32>(b.Reg.NumPolygons, n), (u32)b.List.size());
            {
                // (how many polygons the scene has, how many of them see-through, and how many lie wholly within 40
                // pixels of the point: a thing that is in the picture and not in this list is not drawn here at all)
                int thru = 0, nearBy = 0;
                for (u32 i = 0; i < np; i++)
                {
                    const long ib = (long)(b.List[i] - b.Bank);
                    if (ib < 0 || ib >= (long)b.Polys.size())
                        continue;
                    const Polygon& pb = b.Polys[ib];
                    thru += pb.Translucent;
                    bool all = pb.NumVertices >= 3;
                    for (u32 j = 0; j < pb.NumVertices && j < 10 && all; j++)
                    {
                        const long at = (long)(pb.Vertices[j] - b.VtxFirst);
                        if (at < 0 || at >= (long)b.Verts.size())
                        {
                            all = false;
                            break;
                        }
                        const Vertex* v = &b.Verts[at];
                        all = std::abs(v->HiresPosition[0] / 16.0f - wx) <= 40 && std::abs(v->HiresPosition[1] / 16.0f - wy) <= 40;
                    }
                    nearBy += all;
                }
                fprintf(stderr, "who f%ld: the scene has %u polygons (the game's count %u, the pairs' %u), %d see-through, %d small ones around the point\n",
                        gSmoothLogFrame.load(), np, b.Reg.NumPolygons, n, thru, nearBy);
            }
            for (u32 i = 0; i < np; i++)
            {
                const long ib = (long)(b.List[i] - b.Bank);
                if (ib < 0 || ib >= (long)b.Polys.size())
                    continue;
                const Polygon& pb = b.Polys[ib];
                float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                bool ok = pb.NumVertices >= 3 && pb.NumVertices <= 10;
                for (u32 j = 0; j < pb.NumVertices && ok; j++)
                {
                    const long at = (long)(pb.Vertices[j] - b.VtxFirst);
                    if (at < 0 || at >= (long)m.Verts.size())
                    {
                        ok = false;
                        break;
                    }
                    for (const Vertex* v : {&b.Verts[at], (const Vertex*)&m.Verts[at]})
                    {
                        x0 = std::min(x0, v->HiresPosition[0] / 16.0f); x1 = std::max(x1, v->HiresPosition[0] / 16.0f);
                        y0 = std::min(y0, v->HiresPosition[1] / 16.0f); y1 = std::max(y1, v->HiresPosition[1] / 16.0f);
                    }
                }
                if (!ok || wx < x0 || wx > x1 || wy < y0 || wy > y1)
                    continue;
                const bool own = BetweenOwnMove.find((u32)ib) != BetweenOwnMove.end();
                fprintf(stderr, "who f%ld: polygon %u why %d attr %08x tex %08x:", gSmoothLogFrame.load(), i,
                        (ib < (long)BetweenWhy.size() ? BetweenWhy[ib] : 0) | (own ? 4 : 0), pb.Attr, pb.TexParam);
                for (u32 j = 0; j < pb.NumVertices; j++)
                {
                    const long at = (long)(pb.Vertices[j] - b.VtxFirst);
                    fprintf(stderr, " (%.1f,%.1f st %d,%d)>(%.1f,%.1f st %d,%d)", b.Verts[at].HiresPosition[0] / 16.0, b.Verts[at].HiresPosition[1] / 16.0,
                            b.Verts[at].TexCoords[0] >> 4, b.Verts[at].TexCoords[1] >> 4, m.Verts[at].HiresPosition[0] / 16.0,
                            m.Verts[at].HiresPosition[1] / 16.0, m.Verts[at].TexCoords[0] >> 4, m.Verts[at].TexCoords[1] >> 4);
                }
                // (its partner by the pairing, the earlier frame's corners in that polygon's own order, and the start)
                if (i < n && pairOf[i] >= 0 && (u32)pairOf[i] < a.List.size())
                {
                    const long ia = (long)(a.List[pairOf[i]] - a.Bank);
                    if (ia >= 0 && ia < (long)a.Polys.size())
                    {
                        const Polygon& pa = a.Polys[ia];
                        fprintf(stderr, " | partner %d start %d:", pairOf[i], (int)rot[i]);
                        for (u32 j = 0; j < pa.NumVertices && j < 10; j++)
                        {
                            const long at = (long)(pa.Vertices[j] - a.VtxFirst);
                            if (at >= 0 && at < (long)a.Verts.size())
                                fprintf(stderr, " (%.1f,%.1f st %d,%d)", a.Verts[at].HiresPosition[0] / 16.0, a.Verts[at].HiresPosition[1] / 16.0,
                                        a.Verts[at].TexCoords[0] >> 4, a.Verts[at].TexCoords[1] >> 4);
                        }
                    }
                }
                else
                    fprintf(stderr, " | no partner");
                fprintf(stderr, "\n");
            }
        }
    }
    // (tests, MELONDS_NANO_SMOOTH_EDGE_LOG=1: polygons that came out much larger than the later frame has them)
    if (getenv("MELONDS_NANO_SMOOTH_EDGE_LOG") && t > 0.2f && t < 0.3f)
    {
        int grown = 0;
        const u32 np = std::min<u32>(std::min<u32>(b.Reg.NumPolygons, n), (u32)b.List.size());
        for (u32 i = 0; i < np; i++)
        {
            const long ib = (long)(b.List[i] - b.Bank);
            if (ib < 0 || ib >= (long)b.Polys.size())
                continue;
            const Polygon& pb = b.Polys[ib];
            s32 b0[4] = {1 << 30, 1 << 30, -(1 << 30), -(1 << 30)}, m0[4] = {1 << 30, 1 << 30, -(1 << 30), -(1 << 30)};
            bool ok = pb.NumVertices >= 3 && pb.NumVertices <= 10;
            for (u32 j = 0; j < pb.NumVertices && ok; j++)
            {
                const long at = (long)(pb.Vertices[j] - b.VtxFirst);
                if (at < 0 || at >= (long)m.Verts.size())
                {
                    ok = false;
                    break;
                }
                const Vertex& vb = b.Verts[at];
                const Vertex& vm = m.Verts[at];
                b0[0] = std::min(b0[0], vb.HiresPosition[0]); b0[2] = std::max(b0[2], vb.HiresPosition[0]);
                b0[1] = std::min(b0[1], vb.HiresPosition[1]); b0[3] = std::max(b0[3], vb.HiresPosition[1]);
                m0[0] = std::min(m0[0], vm.HiresPosition[0]); m0[2] = std::max(m0[2], vm.HiresPosition[0]);
                m0[1] = std::min(m0[1], vm.HiresPosition[1]); m0[3] = std::max(m0[3], vm.HiresPosition[1]);
            }
            if (!ok)
                continue;
            if ((m0[2] - m0[0]) > (b0[2] - b0[0]) + 12 * 16 || (m0[3] - m0[1]) > (b0[3] - b0[1]) + 12 * 16)
            {
                if (grown++ < 8)
                {
                    fprintf(stderr, "edgelog f%ld: GROWN polygon %u (%u corners):", gSmoothLogFrame.load(), i, pb.NumVertices);
                    for (u32 j = 0; j < pb.NumVertices; j++)
                    {
                        const long at = (long)(pb.Vertices[j] - b.VtxFirst);
                        fprintf(stderr, " %ld:(%.1f,%.1f)>(%.1f,%.1f)", at, b.Verts[at].HiresPosition[0] / 16.0, b.Verts[at].HiresPosition[1] / 16.0,
                                m.Verts[at].HiresPosition[0] / 16.0, m.Verts[at].HiresPosition[1] / 16.0);
                    }
                    fprintf(stderr, "\n");
                }
            }
        }
        if (grown)
            fprintf(stderr, "edgelog f%ld: %d polygons grown by over 12 px\n", gSmoothLogFrame.load(), grown);
    }
    c1 = clk(); tus[7] += c1 - c0; c0 = c1;
    if (!inJob)
        DropSpeculation();
    c1 = clk(); tus[0] += c1 - c0; c0 = c1;
    if (!inJob)
        JoinSched();
    c1 = clk(); tus[1] += c1 - c0; c0 = c1;
    ExchangeKeptScene(m);
    KeptRedoScene = &m;
    const int buildScale = ScaleFactor, imageScale = ImageScale;
    BuildAt(FullScale);
    ImagesAt(FullScale);
    // drawn into a set of images of its own, the picture itself its colour target: the scene on show
    // and the kept frames the next scene is compared with stay as they are (their records set aside
    // while it draws)
    bool out = false;
    if (EnsureBetweenImages(pic))
    {
        auto swapSet = [&]
        {
            std::swap(ColorBufferTex, pic);
            std::swap(DepthBufferTex, BetwDepthTex);
            std::swap(DepthBufferWTex, BetwDepthWTex);
            std::swap(AttrBufferTex, BetwAttrTex);
            std::swap(AttrIDTex, BetwAttrIDTex);
        };
        KeptFrame keptAside[2];
        std::swap(keptAside[0], Kept[0]);
        std::swap(keptAside[1], Kept[1]);
        const bool hadW = (bool)DepthBufferWTex;
        swapSet();
        if (hadW && !DepthBufferWTex)
            EnsureWDepth(false);
        const int reuse = ReuseMode;
        ReuseMode = Reuse_Off;
        TexEnable = !!(GPU3D.RenderDispCnt & (1<<0));
        SceneClearBitmapWritten = false;
        c1 = clk(); tus[2] += c1 - c0; c0 = c1;
        PrepareScene(false);
        c1 = clk(); tus[3] += c1 - c0; c0 = c1;
        const u32 scenes = ScenesRecorded, whole = ScenesWhole;
        RecordPreparedScene();
        c1 = clk(); tus[4] += c1 - c0; c0 = c1;
        ScenesRecorded = scenes;
        ScenesWhole = whole;
        ReuseMode = reuse;
        swapSet();
        std::swap(keptAside[0], Kept[0]);
        std::swap(keptAside[1], Kept[1]);
        out = true;
    }
    ImagesAt(imageScale);
    BuildAt(buildScale);
    ExchangeKeptScene(m);
    KeptRedoScene = nullptr;
    c1 = clk(); tus[5] += c1 - c0;
    if ((++calls % 360) == 0)
    {
        if (RedrawLogOn())
            fprintf(stderr, "smooth: between draws %ld: per draw copy %.0f mix %.0f drop %.0f join %.0f setup %.0f prepare %.0f record %.0f rest %.0f us\n", calls,
                tus[6] / 360, tus[7] / 360, tus[0] / 360, tus[1] / 360, tus[2] / 360, tus[3] / 360, tus[4] / 360, tus[5] / 360);
        for (double& t : tus)
            t = 0.0;
    }
    return out;
}

void VKRenderer3D::ReleaseKeptScene(int slot)
{
    KeptScene& k = KeptScenes[slot];
    if (k.Refs > 0 && --k.Refs == 0)
        KeptLive--;
}

void VKRenderer3D::DropKeptScenes()
{
    for (KeptScene& k : KeptScenes)
        k.Refs = 0;
    KeptLive = 0;
    for (KeptFullPicture& f : KeptFull)
        f.Low = VK_NULL_HANDLE;
    for (ShownPicture& e : ShownPics)
        e = ShownPicture();
    ShownPic = VK_NULL_HANDLE;
    ShownPicRun = 0;
}

Vulkan::Image* VKRenderer3D::KeptScenePicture(int slot)
{
    const KeptScene& k = KeptScenes[slot];
    if (k.Pic == VK_NULL_HANDLE)
        return nullptr;
    for (KeptFullPicture& f : KeptFull)
    {
        if (f.Img && f.Low == k.Pic && f.LowSerial == k.PicSerial)
        {
            f.Used = ++KeptFullUses;
            return &f.Img;
        }
    }
    return nullptr;
}

// the full scale picture BeginKeptScene() drew (the colour buffer now), kept
// for the scenes that show the same picture of the lower scale
void VKRenderer3D::KeepFullPicture(const KeptScene& k)
{
    KeptFullPicture* f = &KeptFull[0];
    for (KeptFullPicture& e : KeptFull)
    {
        if (e.Low == k.Pic && e.LowSerial == k.PicSerial)
        {
            f = &e;
            break;
        }
        if (e.Used < f->Used)
            f = &e;
    }
    f->Low = VK_NULL_HANDLE;
    Scheduler& sched = Parent.Sched;
    if (f->Img && (f->Img.Width != ColorBufferTex.Width || f->Img.Height != ColorBufferTex.Height))
        sched.DestroyImage(f->Img);
    if (!f->Img)
    {
        ImageDesc desc;
        desc.Format = ColorBufferTex.Format;
        desc.Width = ColorBufferTex.Width;
        desc.Height = ColorBufferTex.Height;
        desc.Layers = 1;
        desc.Usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!sched.CreateImage(f->Img, desc))
            return;
    }
    sched.EndPass();
    sched.UseTransferSrc(ColorBufferTex);
    sched.UseTransferDst(f->Img);
    sched.FlushBarriers();
    VkImageCopy region {};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {ColorBufferTex.Width, ColorBufferTex.Height, 1};
    sched.Rec().CopyImage(ColorBufferTex.Img, ColorBufferTex.Layout, f->Img.Img, f->Img.Layout, 1, &region);
    f->Low = k.Pic;
    f->LowSerial = k.PicSerial;
    f->Used = ++KeptFullUses;
}

void VKRenderer3D::ExchangeKeptScene(KeptScene& k)
{
    // in place: the polygons point at their vertices and the build goes by
    // a polygon's place in its bank
    if (!k.Polys.empty())
        std::swap_ranges(k.Polys.begin(), k.Polys.end(), k.Bank);
    if (!k.Verts.empty())
        std::swap_ranges(k.Verts.begin(), k.Verts.end(), k.VtxFirst);
    if (!k.List.empty())
        std::swap_ranges(k.List.begin(), k.List.end(), GPU3D.RenderPolygonRAM.begin());
    KeptScene::Registers& r = k.Reg;
    std::swap(r.NumPolygons, GPU3D.RenderNumPolygons);
    std::swap(r.DispCnt, GPU3D.RenderDispCnt);
    std::swap(r.AlphaRef, GPU3D.RenderAlphaRef);
    std::swap(r.FogColor, GPU3D.RenderFogColor);
    std::swap(r.FogOffset, GPU3D.RenderFogOffset);
    std::swap(r.FogShift, GPU3D.RenderFogShift);
    std::swap(r.ClearAttr1, GPU3D.RenderClearAttr1);
    std::swap(r.ClearAttr2, GPU3D.RenderClearAttr2);
    std::swap_ranges(r.ToonTable, r.ToonTable + 32, GPU3D.RenderToonTable);
    std::swap_ranges(r.EdgeTable, r.EdgeTable + 8, GPU3D.RenderEdgeTable);
    std::swap_ranges(r.FogDensityTable, r.FogDensityTable + 34, GPU3D.RenderFogDensityTable);
    if (!k.TexID.empty())
    {
        std::swap_ranges(k.TexID.begin(), k.TexID.end(), PreTexID);
        std::swap_ranges(k.TexLayer.begin(), k.TexLayer.end(), PreTexLayer);
    }
    std::swap(k.PreBank, PreBank);
}

bool VKRenderer3D::BeginKeptScene(int slot, bool show)
{
    KeptScene& k = KeptScenes[slot];
    // nothing of a scene in the making survives this: the build's tables
    // are used, and the bank a walk may be reading is written
    DropSpeculation();
    JoinSched();
    ExchangeKeptScene(k);
    KeptRedoScene = &k;

    // the texels as they were: no layer the scene samples was written since
    bool intact = true;
    const u32 n = GPU3D.RenderNumPolygons;
    for (u32 w = 0; w < n; w++)
    {
        const Polygon* poly = PreBank ? &PreBank[w] : GPU3D.RenderPolygonRAM[w];
        const u32 id = PreTexID[w];
        if (poly->Degenerate || id == 0 || id >= (u32)-2)
            continue;
        intact &= TexLoader.LayerWritten(id, PreTexLayer[w] & 0xFFFF) <= k.TexStamp;
    }
    KeptRedo.Intact = intact;

    // the full scale set under the build, as images, and of its two
    // pictures one that is not on show
    KeptRedo.Build = ScaleFactor != FullScale;
    KeptRedo.BuildScale = ScaleFactor;
    BuildAt(FullScale);
    KeptRedo.Image = ImageScale != FullScale;
    KeptRedo.ImageScale = ImageScale;
    ImagesAt(FullScale);
    KeptRedo.Alt = false;
    if (!KeptRedo.Image && !show && EnsureAltImages())
    {
        SwapKept();
        KeptRedo.Alt = true;
    }

    // drawn whole, nothing compared and nothing kept: the scenes in flight
    // go on from the kept frames they have
    KeptRedo.Reuse = ReuseMode;
    ReuseMode = Reuse_Off;
    TexEnable = !!(GPU3D.RenderDispCnt & (1<<0));
    SceneClearBitmapWritten = false;
    PrepareScene(false);
    const u32 scenes = ScenesRecorded, whole = ScenesWhole;
    RecordPreparedScene();
    // (no scene for the frame planner)
    ScenesRecorded = scenes;
    ScenesWhole = whole;
    ReuseMode = KeptRedo.Reuse;
    // the picture drawn over is gone, and a full scale picture that waited
    // to go on show with it (one of the lower scale waits on)
    Kept[0].Valid = false;
    if (KeptRedo.Image && DynHiddenScale == FullScale)
        DynHidden = false;
    return intact;
}

void VKRenderer3D::EndKeptScene(bool show)
{
    // (a draw whose textures were all as the scene had them, of a picture
    // shown at the lower scale that was shown again: a picture that changes
    // with every scene is not captured twice)
    if (!show && KeptRedo.Image && KeptRedo.Intact && KeptRedoScene->Pic != VK_NULL_HANDLE && KeptRedoScene->StillRun > 0 &&
        KeepFullPictures)
        KeepFullPicture(*KeptRedoScene);
    if (show)
    {
        // as RequireFullScale() leaves it
        DynCaptureHold = DynHoldFrames;
        DynDearRun = -1;
        DynCheapRun = DynKeptRun = 0;
        DynUpPending = false;
        DynHidden = false;
        DynHiddenWanted = false;
        DynScenePending = false;
        DynFresh = 2;
        DynCount.CaptureRedraw++;
    }
    else
    {
        if (KeptRedo.Alt)
            SwapKept();
        ImagesAt(KeptRedo.ImageScale);
        BuildAt(KeptRedo.BuildScale);
    }
    ExchangeKeptScene(*KeptRedoScene);
    KeptRedoScene = nullptr;
}

bool VKRenderer3D::OutputTilesSince(VkImage img, VkImage fromimg, u64 from, u64 rows[48]) const
{
    memset(rows, 0, 48 * sizeof(u64));
    if (!ColorBufferTex || ColorBufferTex.Img != img)
        return false;
    const int n = (int)(sizeof(OutputSteps) / sizeof(OutputSteps[0]));
    VkImage curimg = img;
    u64 cur = ColorBufferTex.Serial;
    for (int hops = 0; curimg != fromimg || cur != from; hops++)
    {
        // the newest step that ends at this image and Serial
        const OutputStep* st = nullptr;
        for (int i = 1; i <= n && !st; i++)
        {
            const OutputStep& c = OutputSteps[(OutputStepNext + n - i) % n];
            if (c.Img == curimg && c.After == cur && (c.From != curimg || c.Before != cur))
                st = &c;
        }
        if (!st || hops >= n)
            return false;
        for (int y = 0; y < 48; y++)
            rows[y] |= st->Rows[y];
        curimg = st->From;
        cur = st->Before;
    }
    return true;
}

// ---- alpha trimming -----------------------------------------------------

struct VKRenderer3D::TrimState
{
    // kRectTiles: what a scissored draw costs, in tiles of fragments
    enum { kCols = 32, kRows = 24, kMaxRects = 24, kMaxIdx = 30, kKept = 128, kRectTiles = 6 };
    using TexelAlphas = TexcacheVulkanLoader::TexelAlphas;

    struct Mask
    {
        u32 Full[kRows];        // tiles that can sample a texel of alpha 31
        u32 Partial[kRows];     // tiles that can sample a texel of alpha 1 to 30
        u32 Solid[kRows];       // tiles that can only sample texels of alpha 31
        u32 Tiles;              // tiles the triangles reach
        // the rectangles of tiles (x0, y0, x1, y1, the last two exclusive)
        // for draws that keep alpha 31 (0), 1 to 30 (1) or both (2), filled
        // by Rects() when first asked (Num -2 until then, -1: draw whole);
        // and for an opaque draw in two parts, filled by SplitRects(): the
        // tiles drawn without the alpha test (3) and the others that can
        // hold alpha 31 (4), Num[3] -1 when it runs in one part
        s8 Num[5];
        u8 Rect[5][kMaxRects][4];
    };
    // what a polygon's tiles follow from (and the texels): compared whole,
    // the unused entries are zero
    struct Shape
    {
        u32 NumIdx;             // a multiple of 3: the triangles' vertices in draw order
        u32 Rep;                // texture wrap bits
        u32 Scale;
        u32 XY[kMaxIdx];        // x | y << 16 in render pixels
        u32 W[kMaxIdx];
        u32 ST[kMaxIdx];        // s | t << 16, 12.4 fixed point texels
    };
    struct Job
    {
        Shape S;
        std::shared_ptr<const TexelAlphas> Tex;
        u32 Scene;              // the same for every draw of one recorded scene
        u32 Poly;
        u32 Need;               // AlphaFull / AlphaPartial: the texels the draw keeps
        bool SetBase;           // the draw is limited to Base, else Base is Restore
        VkRect2D Base, Restore; // Restore: the scissor set when the draw is reached
        int ScreenW, ScreenH;
        u32 NumIndices, FirstIndex;
        // an opaque draw: the bound pipeline and the same without the alpha
        // test (null: none)
        VkPipeline Pipe, PipeSolid;
    };

    void Draw(const Job& j, VkCommandBuffer cb);

    bool Stats = false;

private:
    // the masks of the scene being drawn, by polygon
    u32 Scene = 0xFFFFFFFF;
    s16 Slot[2048];
    struct SceneMask
    {
        Mask M;
        u32 KeptAt, KeptSerial;     // where it is kept, if that entry still holds it
    };
    std::vector<SceneMask> Masks;
    // and of polygons that keep their place from frame to frame
    struct Kept
    {
        bool Valid = false;
        u32 Serial = 0;
        Shape S;
        std::shared_ptr<const TexelAlphas> Tex;
        Mask M;
    };
    std::vector<Kept> KeptMasks;

    SceneMask& MaskFor(const Job& j);
    static void Tiles(const Shape& s, const TexelAlphas& tex, Mask& m);
    void Rects(Mask& m, int which);
    void SplitRects(Mask& m);
    static int RowRects(const u32* rows, u8 (*out)[4], int cap);
    void DrawRects(const Job& j, VkCommandBuffer cb, const Mask& m, int which, bool& set);

    struct
    {
        u64 Scenes = 0, Polys = 0, Kept = 0, Draws = 0, Trimmed = 0, Split = 0, Rects = 0, TilesAll = 0, TilesDrawn = 0, TilesSolid = 0, Ns = 0;
    } Count;
};

// Bit rows of a texture for the tile lookups: for alpha 31 (class 0), alpha
// 1 to 30 (class 1) and alpha below 31 (class 2), and for windows of 1, 2,
// 4 and 8 texel rows (level 0 to 3), one bit per texel column telling
// whether a texel of the class lies in the window of rows starting at that
// row (wrapping around)
static void TrimBuildRows(const TexcacheVulkanLoader::TexelAlphas& tex)
{
    const u32 w = tex.Width, h = tex.Height;
    const u32 words = (w + 63) / 64;
    tex.Words = words;
    tex.Rows.assign((size_t)3 * 4 * h * words, 0);
    u64* rows = tex.Rows.data();
    auto at = [&](u32 cls, u32 level, u32 y) { return rows + ((size_t)(cls * 4 + level) * h + y) * words; };
    for (u32 y = 0; y < h; y++)
    {
        const u8* bits = &tex.Bits[(size_t)y * w];
        u64* full = at(0, 0, y);
        u64* part = at(1, 0, y);
        u64* below = at(2, 0, y);
        for (u32 x = 0; x < w; x++)
        {
            full[x >> 6] |= (u64)(bits[x] & 1) << (x & 63);
            part[x >> 6] |= (u64)((bits[x] >> 1) & 1) << (x & 63);
            below[x >> 6] |= (u64)((bits[x] & 1) ^ 1) << (x & 63);
        }
    }
    for (u32 cls = 0; cls < 3; cls++)
    {
        for (u32 level = 1; level < 4; level++)
        {
            const u32 half = 1u << (level - 1);
            for (u32 y = 0; y < h; y++)
            {
                const u64* a = at(cls, level - 1, y);
                const u64* b = at(cls, level - 1, (y + half) % h);
                u64* o = at(cls, level, y);
                for (u32 i = 0; i < words; i++)
                    o[i] = a[i] | b[i];
            }
        }
    }
}

// the alpha classes of the texels a tile can sample (bit 0: alpha 31, bit 1:
// 1 to 30, bit 2: below 31): texel columns x0..x1 and rows y0..y1
// (inclusive, before wrapping)
static inline u32 TrimTexels(const TexcacheVulkanLoader::TexelAlphas& tex, u32 rep, int x0, int x1, int y0, int y1)
{
    const int w = (int)tex.Width, h = (int)tex.Height;
    int nx = x1 - x0 + 1, ny = y1 - y0 + 1;
    if (rep & (1<<0))
    {
        // repeat (sizes are powers of two): the columns wrap, all of them at most
        if (nx >= w) { x0 = 0; nx = w; }
        else x0 &= w - 1;
    }
    else
    {
        // clamp to the edge
        x0 = std::clamp(x0, 0, w - 1);
        nx = std::clamp(x1, 0, w - 1) - x0 + 1;
    }
    if (rep & (1<<1))
    {
        if (ny >= h) { y0 = 0; ny = h; }
        else y0 &= h - 1;
    }
    else
    {
        y0 = std::clamp(y0, 0, h - 1);
        ny = std::clamp(y1, 0, h - 1) - y0 + 1;
    }

    // rows y0 .. y0 + ny - 1 as windows of 2^level rows: steps of a window,
    // the last one ending on the last row (it may overlap the one before)
    const u32 words = tex.Words;
    const int level = ny >= 8 ? 3 : ny >= 4 ? 2 : ny >= 2 ? 1 : 0;
    const int win = 1 << level;
    const int ylast = y0 + ny - win;
    const u64* lev[3] = {tex.Rows.data() + (size_t)level * h * words,
                         tex.Rows.data() + (size_t)(4 + level) * h * words,
                         tex.Rows.data() + (size_t)(8 + level) * h * words};
    u32 res = 0;
    // the columns x0 .. x0 + nx - 1, wrapping at w: one or two spans
    int a = x0, left = nx;
    while (left > 0)
    {
        const int n = std::min(left, w - a);
        const int wa = a >> 6, wb = (a + n - 1) >> 6;
        for (int wi = wa; wi <= wb; wi++)
        {
            const int lo = std::max(a, wi << 6) & 63;
            const int hi = std::min(a + n - 1, (wi << 6) + 63) & 63;
            const u64 mask = (~(u64)0 >> (63 - hi)) & (~(u64)0 << lo);
            u64 acc0 = 0, acc1 = 0, acc2 = 0;
            for (int y = y0; ; )
            {
                const size_t off = (size_t)(y & (h - 1)) * words + wi;
                acc0 |= lev[0][off];
                acc1 |= lev[1][off];
                acc2 |= lev[2][off];
                if (y >= ylast) break;
                y = std::min(y + win, ylast);
            }
            if (acc0 & mask) res |= 1;
            if (acc1 & mask) res |= 2;
            if (acc2 & mask) res |= 4;
        }
        left -= n;
        a = 0;
    }
    return res;
}

void VKRenderer3D::TrimState::Tiles(const Shape& s, const TexelAlphas& tex, Mask& m)
{
    const double T = 8.0 * s.Scale;
    const double invT = 1.0 / T;
    // (a tile that cannot be looked up: every class)
    const u32 all = 7;
    memset(&m, 0, sizeof(m));
    m.Num[0] = m.Num[1] = m.Num[2] = m.Num[3] = m.Num[4] = -2;
    if (tex.Rows.empty())
        TrimBuildRows(tex);
    // floor() of a value within the int range
    auto ifloor = [](double v) { const int i = (int)v; return i - (v < (double)i ? 1 : 0); };
    u32 reach[kRows] {};

    for (u32 t = 0; t + 3 <= s.NumIdx; t += 3)
    {
        double x[3], y[3], q[3], qs[3], qt[3];
        for (int k = 0; k < 3; k++)
        {
            x[k] = (double)(s.XY[t + k] & 0xFFFF);
            y[k] = (double)(s.XY[t + k] >> 16);
            q[k] = 1.0 / (double)s.W[t + k];
            qs[k] = q[k] * (double)(s16)(s.ST[t + k] & 0xFFFF);
            qt[k] = q[k] * (double)(s16)(s.ST[t + k] >> 16);
        }
        const double area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
        // no pixel centre lies inside an empty triangle
        if (area == 0.0) continue;

        // The rasterizer interpolates a varying v with perspective
        // correction: sum(l_k q_k v_k) / sum(l_k q_k), with l_k the
        // barycentric weight of vertex k (linear over the screen) and
        // q = 1 / w. Numerator and denominator as a + b px + c py
        double da = 0, db = 0, dc = 0, sa = 0, sb = 0, sc = 0, ta = 0, tb = 0, tc = 0;
        for (int k = 0; k < 3; k++)
        {
            const int i1 = (k + 1) % 3, i2 = (k + 2) % 3;
            const double la = (x[i1] * y[i2] - x[i2] * y[i1]) / area;
            const double lb = (y[i1] - y[i2]) / area;
            const double lc = (x[i2] - x[i1]) / area;
            da += la * q[k];  db += lb * q[k];  dc += lc * q[k];
            sa += la * qs[k]; sb += lb * qs[k]; sc += lc * qs[k];
            ta += la * qt[k]; tb += lb * qt[k]; tc += lc * qt[k];
        }
        const double dmin = 1e-9 * std::max(q[0], std::max(q[1], q[2]));

        const double miny = std::min(y[0], std::min(y[1], y[2])), maxy = std::max(y[0], std::max(y[1], y[2]));
        const int ty0 = std::clamp((int)floor(miny * invT), 0, kRows - 1), ty1 = std::clamp((int)floor(maxy * invT), 0, kRows - 1);

        // the columns of tiles the triangle reaches in each row of tiles:
        // between the leftmost and rightmost points of its edges inside the
        // row's band (a pixel more on each side)
        int c0[kRows + 2], c1[kRows + 2];
        double edy[3];
        for (int k = 0; k < 3; k++)
        {
            const double dy = y[(k + 1) % 3] - y[k];
            edy[k] = dy != 0.0 ? 1.0 / dy : 0.0;
        }
        for (int r = ty0; r <= ty1; r++)
        {
            const double ba = r * T, bb = (r + 1) * T;
            double xmin = 1e30, xmax = -1e30;
            for (int k = 0; k < 3; k++)
            {
                const int k2 = (k + 1) % 3;
                double lo = 0.0, hi = 1.0;
                if (y[k] == y[k2])
                {
                    if (y[k] < ba || y[k] > bb) continue;
                }
                else
                {
                    double ua = (ba - y[k]) * edy[k], ub = (bb - y[k]) * edy[k];
                    if (ua > ub) std::swap(ua, ub);
                    // (a little wider for the rounding of the products)
                    lo = std::max(lo, ua - 1e-9);
                    hi = std::min(hi, ub + 1e-9);
                    if (lo > hi) continue;
                }
                const double xa = x[k] + (x[k2] - x[k]) * lo, xb = x[k] + (x[k2] - x[k]) * hi;
                xmin = std::min(xmin, std::min(xa, xb));
                xmax = std::max(xmax, std::max(xa, xb));
            }
            if (xmin > xmax)
            {
                c0[r] = 1; c1[r] = 0;
                continue;
            }
            c0[r] = std::clamp((int)floor((xmin - 1.0) * invT), 0, kCols - 1);
            c1[r] = std::clamp((int)floor((xmax + 1.0) * invT), 0, kCols - 1);
        }

        // The texture coordinates at the tile corners, a row of corners at
        // a time. Over a tile whose corners all have a positive denominator
        // a coordinate is a quotient of linear functions with a positive
        // denominator: it has no extremum inside the tile, so its values at
        // the corners bound it over the tile, and over the part of the
        // triangle inside. (Kept in texels here: 12.4 fixed point / 16.)
        // A corner that cannot be used holds NaN: every comparison with it
        // fails and the tile reads as every class
        struct Corner { double S, T; };
        Corner rowa[kCols + 1], rowb[kCols + 1];
        Corner* prev = rowa;
        Corner* cur = rowb;
        const double nan = std::nan("");
        // half a texel for the rounding of the rasterizer's interpolation,
        // and what the coordinate moves over half a render pixel
        const double mhalf = 0.5, mstep = 0.5 * invT;
        for (int gy = ty0; gy <= ty1 + 1; gy++)
        {
            // the corners the rows of tiles above and below this line use
            int g0 = kCols, g1 = -1;
            if (gy > ty0 && c0[gy - 1] <= c1[gy - 1]) { g0 = std::min(g0, c0[gy - 1]); g1 = std::max(g1, c1[gy - 1] + 1); }
            if (gy <= ty1 && c0[gy] <= c1[gy])        { g0 = std::min(g0, c0[gy]);     g1 = std::max(g1, c1[gy] + 1); }
            const double py = gy * T;
            const double d0 = da + dc * py, s0 = (sa + sc * py) * (1.0 / 16.0), t0 = (ta + tc * py) * (1.0 / 16.0);
            const double sbx = sb * (1.0 / 16.0), tbx = tb * (1.0 / 16.0);
            for (int gx = g0; gx <= g1; gx++)
            {
                const double px = gx * T;
                const double d = d0 + db * px;
                Corner& c = cur[gx];
                if (d > dmin)
                {
                    const double rd = 1.0 / d;
                    c.S = (s0 + sbx * px) * rd;
                    c.T = (t0 + tbx * px) * rd;
                }
                else
                    c.S = c.T = nan;
            }
            if (gy > ty0 && c0[gy - 1] <= c1[gy - 1])
            {
                const int row = gy - 1;
                u32 full = 0, partial = 0, below = 0, got = 0;
                for (int gx = c0[row]; gx <= c1[row]; gx++)
                {
                    const Corner& a = prev[gx];
                    const Corner& b = prev[gx + 1];
                    const Corner& c = cur[gx];
                    const Corner& d = cur[gx + 1];
                    got |= 1u << gx;
                    const double smin = std::min(std::min(a.S, b.S), std::min(c.S, d.S));
                    const double smax = std::max(std::max(a.S, b.S), std::max(c.S, d.S));
                    const double tmin = std::min(std::min(a.T, b.T), std::min(c.T, d.T));
                    const double tmax = std::max(std::max(a.T, b.T), std::max(c.T, d.T));
                    u32 cls = all;
                    // (false with a NaN among the corners, or out of range)
                    if (smin > -1e6 && smax < 1e6 && tmin > -1e6 && tmax < 1e6 &&
                        a.S == a.S && b.S == b.S && c.S == c.S && d.S == d.S)
                    {
                        const double ms = mhalf + (smax - smin) * mstep, mt = mhalf + (tmax - tmin) * mstep;
                        cls = TrimTexels(tex, s.Rep, ifloor(smin - ms), ifloor(smax + ms), ifloor(tmin - mt), ifloor(tmax + mt));
                    }
                    full |= (cls & 1) << gx;
                    partial |= ((cls >> 1) & 1) << gx;
                    below |= ((cls >> 2) & 1) << gx;
                }
                reach[row] |= got;
                m.Full[row] |= full;
                m.Partial[row] |= partial;
                // (below 31 from any triangle of the polygon, for now)
                m.Solid[row] |= below;
            }
            std::swap(prev, cur);
        }
    }
    for (int r = 0; r < kRows; r++)
    {
        m.Tiles += (u32)__builtin_popcount(reach[r]);
        m.Solid[r] = m.Full[r] & ~m.Solid[r];
    }
}

VKRenderer3D::TrimState::SceneMask& VKRenderer3D::TrimState::MaskFor(const Job& j)
{
    if (j.Scene != Scene)
    {
        Scene = j.Scene;
        memset(Slot, 0xFF, sizeof(Slot));
        Masks.clear();
        Count.Scenes++;
        if (Stats && (Count.Scenes % 100) == 0)
        {
            Log(LogLevel::Info, "VKRenderer3D alpha trim: scenes %llu polygons %llu (kept masks %llu) draws %llu trimmed %llu (in two parts %llu) rectangles %llu tiles %llu of %llu (%llu without alpha test), %.1f us per scene\n",
                (unsigned long long)Count.Scenes, (unsigned long long)Count.Polys, (unsigned long long)Count.Kept,
                (unsigned long long)Count.Draws, (unsigned long long)Count.Trimmed, (unsigned long long)Count.Split, (unsigned long long)Count.Rects,
                (unsigned long long)Count.TilesDrawn, (unsigned long long)Count.TilesAll, (unsigned long long)Count.TilesSolid,
                (double)Count.Ns / 1000.0 / (double)Count.Scenes);
        }
    }
    const u32 poly = j.Poly & 2047;
    if (Slot[poly] >= 0)
        return Masks[Slot[poly]];

    // a texture whose polygons mostly could not be trimmed is left alone
    // for a while (see Draw()): its draws run whole
    if (j.Tex->SkipUntil && (s32)(j.Scene - j.Tex->SkipUntil) < 0)
    {
        Slot[poly] = (s16)Masks.size();
        Masks.emplace_back();
        SceneMask& sm = Masks.back();
        memset(&sm.M, 0, sizeof(sm.M));
        sm.M.Num[0] = sm.M.Num[1] = sm.M.Num[2] = sm.M.Num[3] = sm.M.Num[4] = -1;
        sm.KeptAt = 0;
        sm.KeptSerial = 0xFFFFFFFF;
        return sm;
    }

    Count.Polys++;
    if (KeptMasks.empty()) KeptMasks.resize(kKept);
    u32 h = 2166136261u;
    const u32* words = (const u32*)&j.S;
    for (size_t k = 0; k < (3 + (size_t)j.S.NumIdx) && k < sizeof(Shape) / sizeof(u32); k++)
        h = (h ^ words[k]) * 16777619u;
    const u32 at = (h ^ (h >> 15)) % kKept;
    Kept& kept = KeptMasks[at];
    if (kept.Valid && kept.Tex == j.Tex && memcmp(&kept.S, &j.S, sizeof(Shape)) == 0)
        Count.Kept++;
    else
    {
        kept.Valid = true;
        kept.Serial++;
        kept.S = j.S;
        kept.Tex = j.Tex;
        Tiles(j.S, *j.Tex, kept.M);
    }
    Slot[poly] = (s16)Masks.size();
    Masks.push_back({kept.M, at, kept.Serial});
    return Masks.back();
}

// The tiles of rows as rectangles of tiles: the runs of each row, runs with
// the same columns in consecutive rows joined. Returns how many, cap + 1
// when there are more than cap
int VKRenderer3D::TrimState::RowRects(const u32* rows, u8 (*out)[4], int cap)
{
    struct Run { u8 X0, X1, Y0; };
    Run open[kCols / 2 + 1];
    int nopen = 0, nout = 0;
    for (int r = 0; r <= kRows; r++)
    {
        u32 bits = r < kRows ? rows[r] : 0;
        Run next[kCols / 2 + 1];
        int nnext = 0;
        // the open rectangles go on where this row has the same run
        for (int o = 0; o < nopen; o++)
        {
            const u32 run = (open[o].X1 >= 32 ? 0xFFFFFFFFu : ((1u << open[o].X1) - 1)) & ~((1u << open[o].X0) - 1);
            const bool left = open[o].X0 == 0 || !((bits >> (open[o].X0 - 1)) & 1);
            const bool right = open[o].X1 >= 32 || !((bits >> open[o].X1) & 1);
            if ((bits & run) == run && left && right)
            {
                next[nnext++] = open[o];
                bits &= ~run;
                continue;
            }
            if (nout >= cap) return cap + 1;
            out[nout][0] = open[o].X0; out[nout][1] = open[o].Y0;
            out[nout][2] = open[o].X1; out[nout][3] = (u8)r;
            nout++;
        }
        // (the runs left are new ones: a kept run ends at zeros)
        while (bits)
        {
            const int x0 = __builtin_ctz(bits);
            const u32 up = bits >> x0;
            const int len = (~up == 0) ? 32 - x0 : __builtin_ctz(~up);
            next[nnext++] = {(u8)x0, (u8)(x0 + len), (u8)r};
            bits &= ~((len >= 32 ? 0xFFFFFFFFu : ((1u << len) - 1)) << x0);
        }
        memcpy(open, next, sizeof(Run) * nnext);
        nopen = nnext;
    }
    return nout;
}

// rows with the gaps of up to `gap` tiles between two runs of a row closed
static inline u32 TrimCloseGaps(u32 bits, int gap)
{
    if (!gap || !bits) return bits;
    // the zero runs between the lowest and the highest set bit
    u32 holes = ~bits & (0xFFFFFFFFu >> __builtin_clz(bits)) & ~((1u << __builtin_ctz(bits)) - 1);
    while (holes)
    {
        const int h0 = __builtin_ctz(holes);
        const u32 up = holes >> h0;
        const int len = (~up == 0) ? 32 - h0 : __builtin_ctz(~up);
        const u32 run = (len >= 32 ? 0xFFFFFFFFu : ((1u << len) - 1)) << h0;
        if (len <= gap) bits |= run;
        holes &= ~run;
    }
    return bits;
}

// The tiles a draw needs (which: 0 alpha 31, 1 alpha 1 to 30, 2 both) as at
// most kMaxRects rectangles of tiles; the gaps between the runs of a row are
// closed, the narrow ones first, until there are few enough and each
// rectangle leaves out kRectTiles tiles on average (a scissored draw has
// its own cost). Num -1 when that cannot be had or less than a quarter of
// the polygon's tiles would be left out (the draw then runs whole), 0 when
// no tile holds a pixel of the draw
void VKRenderer3D::TrimState::Rects(Mask& m, int which)
{
    u32 rows[kRows];
    u32 need = 0;
    for (int r = 0; r < kRows; r++)
    {
        rows[r] = (which != 1 ? m.Full[r] : 0) | (which != 0 ? m.Partial[r] : 0);
        need += (u32)__builtin_popcount(rows[r]);
    }
    m.Num[which] = -1;
    if (need == 0)
    {
        m.Num[which] = 0;
        return;
    }
    for (int gap = 0; gap <= kCols; gap = gap ? gap * 2 : 1)
    {
        u32 filled[kRows];
        u32 tiles = 0;
        for (int r = 0; r < kRows; r++)
        {
            filled[r] = TrimCloseGaps(rows[r], gap);
            tiles += (u32)__builtin_popcount(filled[r]);
        }
        if (tiles * 4 > m.Tiles * 3)
            return;
        const int n = RowRects(filled, m.Rect[which], kMaxRects);
        if (n <= kMaxRects && m.Tiles - tiles >= (u32)(kRectTiles * n))
        {
            m.Num[which] = (s8)n;
            return;
        }
    }
}

// An opaque draw in two parts: rectangles of tiles that can only sample
// alpha 31 (list 3, drawn without the alpha test) and rectangles for the
// other tiles that can hold alpha 31 (list 4). Num[3] -1 when one part
// (Rects() list 0, or the whole polygon) is estimated cheaper: a tile drawn
// without discard counts a quarter of one with it, a rectangle kRectTiles
void VKRenderer3D::TrimState::SplitRects(Mask& m)
{
    m.Num[3] = -1;
    m.Num[4] = 0;
    u32 solid = 0, full = 0;
    for (int r = 0; r < kRows; r++)
    {
        solid += (u32)__builtin_popcount(m.Solid[r]);
        full += (u32)__builtin_popcount(m.Full[r]);
    }
    if (solid < 24 || solid * 4 < full)
        return;

    // the biggest rectangles made of such tiles only
    u8 all[96][4];
    const int nall = RowRects(m.Solid, all, 96);
    if (nall > 96)
        return;
    int order[96];
    for (int i = 0; i < nall; i++) order[i] = i;
    auto tilesOf = [&](int i) { return (int)(all[i][2] - all[i][0]) * (int)(all[i][3] - all[i][1]); };
    std::sort(order, order + nall, [&](int a, int b) { return tilesOf(a) > tilesOf(b); });
    u32 covered[kRows] {};
    u32 solidtiles = 0;
    int n3 = 0;
    for (int k = 0; k < nall && n3 < kMaxRects / 2; k++)
    {
        const u8* rc = all[order[k]];
        if (tilesOf(order[k]) < kRectTiles) break;
        memcpy(m.Rect[3][n3++], rc, 4);
        const u32 run = (rc[2] >= 32 ? 0xFFFFFFFFu : ((1u << rc[2]) - 1)) & ~((1u << rc[0]) - 1);
        for (int r = rc[1]; r < rc[3]; r++) covered[r] |= run;
        solidtiles += (u32)tilesOf(order[k]);
    }
    if (!n3)
        return;

    // the rest, never over the tiles of the first part
    int n4 = -1;
    u32 resttiles = 0;
    for (int gap = 0; gap <= kCols && n4 < 0; gap = gap ? gap * 2 : 1)
    {
        u32 filled[kRows];
        resttiles = 0;
        for (int r = 0; r < kRows; r++)
        {
            filled[r] = TrimCloseGaps(m.Full[r] & ~covered[r], gap) & ~covered[r];
            resttiles += (u32)__builtin_popcount(filled[r]);
        }
        const int n = RowRects(filled, m.Rect[4], kMaxRects);
        if (n <= kMaxRects) n4 = n;
    }
    if (n4 < 0)
        return;

    u32 plain = m.Tiles;
    if (m.Num[0] >= 0)
    {
        plain = (u32)(kRectTiles * m.Num[0]);
        for (int i = 0; i < m.Num[0]; i++)
            plain += (u32)((m.Rect[0][i][2] - m.Rect[0][i][0]) * (m.Rect[0][i][3] - m.Rect[0][i][1]));
    }
    const u32 split = resttiles + solidtiles / 4 + (u32)(kRectTiles * (n3 + n4));
    // (an eighth better at least)
    if (split + plain / 8 > plain)
        return;
    m.Num[3] = (s8)n3;
    m.Num[4] = (s8)n4;
}

void VKRenderer3D::TrimState::DrawRects(const Job& j, VkCommandBuffer cb, const Mask& m, int which, bool& set)
{
    const int T = 8 * (int)j.S.Scale;
    for (int r = 0; r < m.Num[which]; r++)
    {
        const u8* rc = m.Rect[which][r];
        const u64 tiles = (u64)(rc[2] - rc[0]) * (rc[3] - rc[1]);
        Count.TilesDrawn += tiles;
        if (which == 3) Count.TilesSolid += tiles;
        const int x0 = std::max(rc[0] * T, j.Base.offset.x);
        const int y0 = std::max(rc[1] * T, j.Base.offset.y);
        const int x1 = std::min(std::min(rc[2] * T, j.ScreenW), j.Base.offset.x + (int)j.Base.extent.width);
        const int y1 = std::min(std::min(rc[3] * T, j.ScreenH), j.Base.offset.y + (int)j.Base.extent.height);
        if (x0 >= x1 || y0 >= y1) continue;
        const VkRect2D sc = {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}};
        vkCmdSetScissor(cb, 0, 1, &sc);
        vkCmdDrawIndexed(cb, j.NumIndices, 1, j.FirstIndex, 0, 0);
        set = true;
    }
    Count.Rects += (u64)std::max<int>(m.Num[which], 0);
}

void VKRenderer3D::TrimState::Draw(const Job& j, VkCommandBuffer cb)
{
    timespec ts0 {};
    if (Stats) clock_gettime(CLOCK_MONOTONIC, &ts0);
    SceneMask& sm = MaskFor(j);
    Mask& m = sm.M;
    const int which = (j.Need == TexcacheVulkanLoader::AlphaFull) ? 0 : (j.Need == TexcacheVulkanLoader::AlphaPartial) ? 1 : 2;
    const bool split = which == 0 && j.PipeSolid != VK_NULL_HANDLE;
    if (m.Num[which] == -2 || (split && m.Num[3] == -2))
    {
        const bool fresh = m.Num[which] == -2;
        if (fresh) Rects(m, which);
        if (split && m.Num[3] == -2) SplitRects(m);
        if (fresh)
        {
            // 32 of these with fewer than one in eight trimmed: the
            // texture's polygons are drawn whole for the next 240 scenes
            const TexelAlphas& tex = *j.Tex;
            tex.Tries++;
            if (m.Num[which] >= 0 || (split && m.Num[3] >= 0)) tex.Hits++;
            if (tex.Tries >= 32)
            {
                tex.SkipUntil = (tex.Hits * 8 < tex.Tries) ? (j.Scene + 240) | 1 : 0;
                tex.Tries = tex.Hits = 0;
            }
        }
        // kept with the mask for the next frames
        Kept& kept = KeptMasks[sm.KeptAt];
        if (kept.Serial == sm.KeptSerial)
            kept.M = m;
    }
    Count.Draws++;
    Count.TilesAll += m.Tiles;
    if (Stats)
    {
        timespec ts1 {};
        clock_gettime(CLOCK_MONOTONIC, &ts1);
        Count.Ns += (u64)((ts1.tv_sec - ts0.tv_sec) * 1000000000LL + (ts1.tv_nsec - ts0.tv_nsec));
    }

    bool set = false;
    if (split && m.Num[3] >= 0)
    {
        Count.Trimmed++;
        Count.Split++;
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, j.PipeSolid);
        DrawRects(j, cb, m, 3, set);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, j.Pipe);
        DrawRects(j, cb, m, 4, set);
    }
    else if (m.Num[which] < 0)
    {
        Count.TilesDrawn += m.Tiles;
        if (j.SetBase) vkCmdSetScissor(cb, 0, 1, &j.Base);
        vkCmdDrawIndexed(cb, j.NumIndices, 1, j.FirstIndex, 0, 0);
        set = j.SetBase;
    }
    else
    {
        Count.Trimmed++;
        DrawRects(j, cb, m, which, set);
    }
    if (set)
        vkCmdSetScissor(cb, 0, 1, &j.Restore);
}

void VKRenderer3D::TrimSetup(bool stats)
{
    Trim = std::make_shared<TrimState>();
    Trim->Stats = stats;
}

// the big textured polygons of the scene whose draws discard by texel alpha
void VKRenderer3D::TrimPolygons()
{
    TrimAny = false;
    TrimScene++;
    if (NoAlphaTrim || !GPU3D.RenderNumPolygons || NumFinalPolys > 2048)
        return;
    memset(TrimMark, 0, NumFinalPolys);
    timespec ts0 {};
    if (Trim->Stats) clock_gettime(CLOCK_MONOTONIC, &ts0);

    // polygons whose vertices span at least an eighth of the screen (so 24
    // DS rows at least: Tall)
    const s64 minarea = (s64)ScreenW * ScreenH / 8;
    for (int i = 0; i < NumFinalPolys; i++)
    {
        if (!TallMark[i]) continue;
        const RendererPolygon* rp = &PolygonList[i];
        if (rp->PrimType != Prim_Triangles || rp->IsShadow || rp->IsShadowMask) continue;
        // texel alpha only reaches the pixel alpha with modulation (and
        // toon/highlight) of a cache texture; mirrored textures are left alone
        if (rp->TexID == 0 || rp->TexID == (u32)-1 || rp->TexID == (u32)-2 || (rp->BlendMode & 1)) continue;
        if (rp->TexRepeat & 0xC) continue;
        const u32 palpha = (rp->Attr >> 16) & 0x1F;
        if (palpha == 0) continue;
        // an opaque draw that tests alpha, or a translucent draw
        const bool opaquedraw = palpha == 31 && !rp->NoAlphaTest && !rp->NoOpaquePixels;
        const bool transdraw = rp->Translucent && !rp->NoTranslucentPixels;
        if (!opaquedraw && !transdraw) continue;
        const u32 n = rp->NumIndices;
        if (n < 3 || n % 3 || n > (u32)TrimState::kMaxIdx) continue;

        const u16* idx = &IndexBuffer[rp->IndicesOffset];
        const u32* fv = &VertexBuffer[idx[0] * 7];
        if ((fv[5] >> 16) != 0xFFFF) continue;
        const int tw = (int)(fv[6] & 0xFFFF), th = (int)(fv[6] >> 16);
        if (tw <= 0 || th <= 0) continue;
        int bx0 = 0x7FFFFFFF, by0 = 0x7FFFFFFF, bx1 = -1, by1 = -1;
        int s0 = 0x7FFFFFFF, s1 = -0x7FFFFFFF, t0 = 0x7FFFFFFF, t1 = -0x7FFFFFFF;
        bool wok = true;
        for (u32 k = 0; k < n; k++)
        {
            const u32* v = &VertexBuffer[idx[k] * 7];
            const int x = v[0] & 0xFFFF, y = v[0] >> 16;
            bx0 = std::min(bx0, x); bx1 = std::max(bx1, x);
            by0 = std::min(by0, y); by1 = std::max(by1, y);
            const int cs = (s16)(v[3] & 0xFFFF), ct = (s16)(v[3] >> 16);
            s0 = std::min(s0, cs); s1 = std::max(s1, cs);
            t0 = std::min(t0, ct); t1 = std::max(t1, ct);
            wok = wok && (v[1] >> 16) != 0;
        }
        if (!wok || (s64)(bx1 - bx0) * (by1 - by0) < minarea) continue;

        // worth it when one of its draws keeps at most two thirds of the
        // texture blocks its coordinates span, or its opaque draw finds
        // many blocks with alpha 31
        int xr[2][2], yr[2][2];
        const int nx = TexelRanges((s0 >> 4) - 1, (s1 >> 4) + 1, tw, rp->TexRepeat & (1<<0), false, xr);
        const int ny = TexelRanges((t0 >> 4) - 1, (t1 >> 4) + 1, th, rp->TexRepeat & (1<<1), false, yr);
        u32 counts[2] = {0, 0}, blocks = 0;
        bool known = true;
        for (int iy = 0; iy < ny && known; iy++)
            for (int ix = 0; ix < nx && known; ix++)
                known = TexLoader.RegionBlocks(rp->TexID, fv[5] & 0xFFFF, xr[ix][0], xr[ix][1], yr[iy][0], yr[iy][1], counts, blocks);
        if (!known || !blocks) continue;
        const u32 transneed = counts[1] + (palpha < 31 ? counts[0] : 0);
        if (!((opaquedraw && (counts[0] * 3 <= blocks * 2 || counts[0] * 4 >= blocks)) || (transdraw && transneed * 3 <= blocks * 2)))
            continue;

        TrimMark[i] = 1;
        TrimAny = true;
    }
    if (Trim->Stats)
    {
        timespec ts1 {};
        clock_gettime(CLOCK_MONOTONIC, &ts1);
        TrimPickNs += (u64)((ts1.tv_sec - ts0.tv_sec) * 1000000000LL + (ts1.tv_nsec - ts0.tv_nsec));
        if ((TrimScene % 100) == 0)
            Log(LogLevel::Info, "VKRenderer3D alpha trim: picking polygons %.1f us per scene\n", (double)TrimPickNs / 1000.0 / (double)TrimScene);
    }
}

// Hands a draw of a marked polygon to the worker with what it needs to work
// out the tiles; false when the draw keeps every fragment or cannot be
// trimmed (the caller draws it whole). Pipeline, sets and dynamic state are
// bound, the scissor is CurArea
bool VKRenderer3D::TrimDraw(const RendererPolygon* rp, u32 numindices, bool alphatest, u32 key, VkPipeline pipe)
{
    if (numindices != rp->NumIndices || State.RenderMode == RenderMode_ShadowMask)
        return false;
    // opaque draws keep alpha 31 (polygon alpha 31 times texel alpha 31)
    // when the alpha test runs; translucent draws keep 1 to 30: any texel
    // above 0 with a polygon alpha below 31
    const u32 palpha = (rp->Attr >> 16) & 0x1F;
    u32 need;
    if (State.RenderMode == RenderMode_Opaque && alphatest && palpha == 31)
        need = TexcacheVulkanLoader::AlphaFull;
    else if (State.RenderMode == RenderMode_Translucent && palpha >= 1)
        need = TexcacheVulkanLoader::AlphaPartial | (palpha < 31 ? (u32)TexcacheVulkanLoader::AlphaFull : 0u);
    else
        return false;

    const u16* idx = &IndexBuffer[rp->IndicesOffset];
    const u32* fv = &VertexBuffer[idx[0] * 7];
    TrimState::Job j;
    j.Tex = TexLoader.LayerAlphas(rp->TexID, fv[5] & 0xFFFF);
    if (!j.Tex || j.Tex->Width != (fv[6] & 0xFFFF) || j.Tex->Height != (fv[6] >> 16) ||
        (j.Tex->Width & (j.Tex->Width - 1)) || (j.Tex->Height & (j.Tex->Height - 1)))
        return false;
    memset(&j.S, 0, sizeof(j.S));
    j.S.NumIdx = numindices;
    j.S.Rep = rp->TexRepeat & 0x3;
    j.S.Scale = (u32)(ScaleFactor > 1 ? ScaleFactor : 1);
    for (u32 k = 0; k < numindices; k++)
    {
        const u32* v = &VertexBuffer[idx[k] * 7];
        j.S.XY[k] = v[0];
        j.S.W[k] = v[1] >> 16;
        j.S.ST[k] = v[3];
    }
    j.Scene = TrimScene;
    j.Poly = (u32)(rp - PolygonList);
    j.Need = need;
    j.SetBase = false;
    j.Base = j.Restore = CurArea;
    if (UseDrawScissor)
    {
        const int x0 = std::max(DrawScissor.offset.x, CurArea.offset.x);
        const int y0 = std::max(DrawScissor.offset.y, CurArea.offset.y);
        const int x1 = std::min(DrawScissor.offset.x + (int)DrawScissor.extent.width, CurArea.offset.x + (int)CurArea.extent.width);
        const int y1 = std::min(DrawScissor.offset.y + (int)DrawScissor.extent.height, CurArea.offset.y + (int)CurArea.extent.height);
        // nothing to draw
        if (x0 >= x1 || y0 >= y1) return true;
        j.Base = {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}};
        j.SetBase = true;
    }
    j.ScreenW = ScreenW;
    j.ScreenH = ScreenH;
    j.NumIndices = numindices;
    j.FirstIndex = rp->IndicesOffset;
    j.Pipe = pipe;
    j.PipeSolid = VK_NULL_HANDLE;
    if (need == TexcacheVulkanLoader::AlphaFull)
    {
        // the same pipeline without the alpha test (key bit 16, see ShaderVariant)
        j.PipeSolid = GetRenderPipeline(key & ~(1u << 16));
    }

    Scheduler& sched = Parent.Sched;
    // the worker's draws leave the scissor at the area again
    sched.Rec().SetScissor(0, 1, &CurArea);
    sched.Record([trim = Trim, j](VkCommandBuffer cb) { trim->Draw(j, cb); });
    return true;
}

void VKRenderer3D::RecordScene()
{
    Scheduler& sched = Parent.Sched;
    TrimPolygons();

    // every image the polygons sample gets its barrier now: one inside the
    // pass would end it, and the clear below discards what a pass loads
    // (a reopened pass loads what the first part stored, so that would still
    // be right, only slower)
    {
        sched.UseSampled(DummyTex);
        if (Parent.CaptureOutput128Tex) sched.UseSampled(Parent.CaptureOutput128Tex);
        if (Parent.CaptureOutput256Tex) sched.UseSampled(Parent.CaptureOutput256Tex);
        u32 lastid = 0;
        for (int i = 0; i < NumFinalPolys && GPU3D.RenderNumPolygons; i++)
        {
            u32 id = PolygonList[i].TexID;
            if (id == lastid || id == 0 || id == (u32)-1 || id == (u32)-2) continue;
            lastid = id;
            Image* img = TexLoader.GetImage(id);
            if (img && *img) sched.UseSampled(*img);
        }
    }

    // a partly drawn frame draws each of its areas in a pass of its own
    // (render area and scissor): the clear and every polygon that can reach
    // it, so its pixels see exactly the fragments of the whole frame while
    // the pixels around keep the kept frame's values
    const bool partial = DrawAreas.size() != 1 ||
        DrawAreas[0].offset.x != 0 || DrawAreas[0].offset.y != 0 ||
        DrawAreas[0].extent.width != (u32)ScreenW || DrawAreas[0].extent.height != (u32)ScreenH;
    if (partial && GPU3D.RenderNumPolygons)
    {
        // the vertex bounds of every polygon, two pixels wider for lines
        PolyBounds.resize(NumFinalPolys);
        for (int i = 0; i < NumFinalPolys; i++)
        {
            const VtxBox& b = PolyBox[i];
            int bx0 = 0x7FFFFFFF, by0 = 0x7FFFFFFF, bx1 = -1, by1 = -1;
            if (b.X0 <= b.X1)
            {
                bx0 = b.X0; bx1 = b.X1;
                by0 = b.Y0; by1 = b.Y1;
            }
            PolyBounds[i] = {{bx0 - 2, by0 - 2}, {(u32)std::max(bx1 - bx0 + 5, 0), (u32)std::max(by1 - by0 + 5, 0)}};
        }
    }

    CoverCache.Valid = false;
    for (size_t ai = 0; ai < DrawAreas.size(); ai++)
    {
    CurArea = PassArea = DrawAreas[ai];
    CurShaderID = -1;
    BoundPipeline = VK_NULL_HANDLE;
    if (partial && GPU3D.RenderNumPolygons)
        CullForArea(CurArea);

    // glViewport(0, 0, ScreenW, ScreenH), no scissor, depth and stencil test on

    State.BlendEnable = false;
    glColorMask0(true);
    glColorMask1(true, true, true);
    glDepthMask(true);
    glStencilMask(0xFF);

    glDepthFunc(VK_COMPARE_OP_ALWAYS);
    glStencilFunc(VK_COMPARE_OP_ALWAYS, 0xFF, 0xFF);
    glStencilOp(VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE);

    // clear buffers. The clear draw writes every colour, attribute, depth and
    // stencil texel of the pass (full screen quad, depth/stencil always pass
    // and replace, all channels written), so the pass does not load them
    // TODO: check whether 'clear polygon ID' affects translucent polyID
    // (for example when alpha is 1..30)
    if (GPU3D.RenderDispCnt & (1<<14))
    {
        // clear bitmap
        if (ai == 0)
        {
            sched.UseSampled(ClearBitmapTex[0]);
            sched.UseSampled(ClearBitmapTex[1]);
        }

        BeginMainPass(true);
        ClearDrawn = true;
        Recorder& cmd = sched.Rec();
        SetViewportScissor();

        VkPipeline cbpipe = WAttr ? ClearBitmapPipelineWA : DepthRev ? ClearBitmapPipelineWR[AttachKind()] : ClearBitmapPipeline[AttachKind()];
        cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, cbpipe, true);
        BoundPipeline = cbpipe;

        u32 polyid = (GPU3D.RenderClearAttr1 >> 24) & 0x3F;

        float bitmapoffset[2];
        u8 xoff = (GPU3D.RenderClearAttr2 >> 16) & 0xFF;
        u8 yoff = (GPU3D.RenderClearAttr2 >> 24) & 0xFF;
        bitmapoffset[0] = (float)xoff / 256.0;
        bitmapoffset[1] = (float)yoff / 256.0;

        ClearBitmapPC pc {};
        pc.uClearBitmapOffset[0] = bitmapoffset[0];
        pc.uClearBitmapOffset[1] = bitmapoffset[1];
        pc.uOpaquePolyID = polyid;
        cmd.PushConstants(ClearBitmapLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(pc), &pc);

        VkSampler smp = Parent.GetSampler(VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT);
        DescriptorCache::Binding texb[2] =
        {
            ImageBinding(ClearBitmapTex[0].View, smp),
            ImageBinding(ClearBitmapTex[1].View, smp),
        };
        VkDescriptorSet set = Parent.Desc.Get(TwoTexSetLayout, texb, 2);
        cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, ClearBitmapLayout, 1, 1, &set, 0, nullptr);
    }
    else
    {
        // plain clear plane
        u32 r = GPU3D.RenderClearAttr1 & 0x1F;
        u32 g = (GPU3D.RenderClearAttr1 >> 5) & 0x1F;
        u32 b = (GPU3D.RenderClearAttr1 >> 10) & 0x1F;
        u32 fog = (GPU3D.RenderClearAttr1 >> 15) & 0x1;
        u32 a = (GPU3D.RenderClearAttr1 >> 16) & 0x1F;
        u32 polyid = (GPU3D.RenderClearAttr1 >> 24) & 0x3F;
        u32 z = ((GPU3D.RenderClearAttr2 & 0x7FFF) * 0x200) + 0x1FF;

        VkClearValue cv[3] {};
        const bool opclear = PlainClearValues(r, g, b, a, fog, polyid, z, cv);
        BeginMainPass(true, opclear ? cv : nullptr);
        Recorder& cmd = sched.Rec();
        SetViewportScissor();
        ClearDrawn = !opclear;

        VkPipeline cppipe = WAttr ? ClearPlainPipelineWA : DepthRev ? ClearPlainPipelineWR[AttachKind()] : ClearPlainPipeline[AttachKind()];
        cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, cppipe, true);
        BoundPipeline = cppipe;

        ClearPlainPC pc {};
        pc.uColor[0] = r;
        pc.uColor[1] = g;
        pc.uColor[2] = b;
        pc.uColor[3] = a;
        pc.uDepth = z;
        pc.uOpaquePolyID = polyid;
        pc.uFogFlag = fog;
        cmd.PushConstants(ClearPlainLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(pc), &pc);
    }

    {
        Recorder& cmd = sched.Rec();
        ApplyDynamicState(cmd);
        BindClearVertices(cmd);
        if (ClearDrawn)
            cmd.Draw(2*3, 1, 0, 0);
    }

    if (GPU3D.RenderNumPolygons)
    {
        RenderSceneChunk(0, 192);
    }
    }
    if (partial)
        memset(CullMark, 0, sizeof(CullMark));
    CoverCache.Valid = false;
    sched.EndPass();

    if (GPU3D.RenderNumPolygons)
    {
        RenderFogEdge();
        sched.EndPass();
    }
    CurArea = PassArea = FullArea();
}

void VKRenderer3D::CullForArea(const VkRect2D& area)
{
    const int ax0 = area.offset.x, ay0 = area.offset.y;
    const int ax1 = ax0 + (int)area.extent.width, ay1 = ay0 + (int)area.extent.height;
    for (int i = 0; i < NumFinalPolys; i++)
    {
        const VkRect2D& b = PolyBounds[i];
        CullMark[i] = (b.offset.x >= ax1 || b.offset.y >= ay1 ||
                       b.offset.x + (int)b.extent.width <= ax0 || b.offset.y + (int)b.extent.height <= ay0) ? 1 : 0;
    }
}

void VKRenderer3D::CollectFrameInputs()
{
    // this frame's inputs, kept by KeepFrameInputs() once it is rendered
    const bool anypolys = GPU3D.RenderNumPolygons != 0;
    FrameFlags& f = CurFlags;
    f = {};
    f.RenderNumPolygons = GPU3D.RenderNumPolygons;
    f.DispCnt = GPU3D.RenderDispCnt;
    f.ClearAttr1 = GPU3D.RenderClearAttr1;
    f.ClearAttr2 = GPU3D.RenderClearAttr2;
    f.AlphaRef = GPU3D.RenderAlphaRef;
    f.Bits = (DepthRev ? 1 : 0) | (WAttr ? 2 : 0) | (AttrWritten ? 4 : 0) | (ColorOnly ? 8 : 0) | (TexEnable ? 16 : 0) | (PackedAttr ? 64 : 0);
    CurCapture = false;
    CurPolys.clear();
    CurMarksValid = false;
    if (anypolys)
    {
        f.NumFinalPolys = NumFinalPolys;
        f.NumOpaqueFinalPolys = NumOpaqueFinalPolys;
        f.NumVertices = NumVertices;
        f.NumIndices = NumIndices;
        if (GPU3D.RenderPolygonRAM[0]->WBuffer) f.Bits |= 32;
        CurPolys.resize(NumFinalPolys);
        for (int i = 0; i < NumFinalPolys; i++)
        {
            const RendererPolygon& rp = PolygonList[i];
            PolyDraw& d = CurPolys[i];
            d.NumIndices = rp.NumIndices;
            d.IndicesOffset = rp.IndicesOffset;
            d.PrimType = rp.PrimType;
            d.RenderKey = rp.RenderKey;
            d.TexID = rp.TexID;
            d.TexRepeat = rp.TexRepeat;
            d.Attr = rp.Attr;
            d.Bits = (rp.Translucent ? 1 : 0) | (rp.IsShadow ? 2 : 0) | (rp.IsShadowMask ? 4 : 0) |
                     (rp.NoAlphaTest ? 8 : 0) | (rp.NoTranslucentPixels ? 16 : 0) | (rp.NoOpaquePixels ? 32 : 0) |
                     ((u32)rp.BlendMode << 8);
            if (rp.TexID == (u32)-1 || rp.TexID == (u32)-2)
                CurCapture = true;
        }
    }
}

// the tiles of 4x4 DS pixels a polygon can reach. Its pixels lie inside its
// triangles; within a row of tiles (taken one margin higher and lower) a
// triangle's pixels lie between the leftmost and rightmost points of its
// edges inside that band, so those (one margin wider) bound them. The
// margin: two render pixels for the rasterisation of lines, one DS pixel
// for the edge test of the neighbours and one for rounding
static void MarkPolygonTiles(u64* rows, const u32* vtx, const u16* idx, u32 n, u32 prim, int scale)
{
    const int tile = 4 * scale;
    const int m = 2 + 2 * scale;
    // lines (and anything not made of triangles): the vertex bounds
    const bool tris = prim == 0 && n >= 3 && n % 3 == 0;
    const u32 step = tris ? 3 : n;
    for (u32 t = 0; t + step <= n && step; t += step)
    {
        int y0 = 0x7FFFFFFF, y1 = -1;
        for (u32 j = 0; j < step; j++)
        {
            const int y = (int)(vtx[idx[t + j] * 7] >> 16);
            y0 = std::min(y0, y); y1 = std::max(y1, y);
        }
        const int ty0 = std::clamp((y0 - m) / tile, 0, 47);
        const int ty1 = std::clamp((y1 + m) / tile, 0, 47);
        for (int ty = ty0; ty <= ty1; ty++)
        {
            // the band of this tile row, one margin more on each side
            const double ba = (double)(ty * tile - m), bb = (double)((ty + 1) * tile + m);
            double xmin = 1e30, xmax = -1e30;
            for (u32 j = 0; j < step; j++)
            {
                const u32 pa = vtx[idx[t + j] * 7];
                const u32 pb = vtx[idx[t + (j + 1) % step] * 7];
                const double ax = (double)(pa & 0xFFFF), ay = (double)(pa >> 16);
                const double bx = (double)(pb & 0xFFFF), by = (double)(pb >> 16);
                // the part of the edge inside the band
                double lo = 0.0, hi = 1.0;
                if (ay == by)
                {
                    if (ay < ba || ay > bb) continue;
                }
                else
                {
                    double ua = (ba - ay) / (by - ay), ub = (bb - ay) / (by - ay);
                    if (ua > ub) std::swap(ua, ub);
                    lo = std::max(lo, ua);
                    hi = std::min(hi, ub);
                    if (lo > hi) continue;
                }
                const double xa = ax + (bx - ax) * lo, xb = ax + (bx - ax) * hi;
                xmin = std::min(xmin, std::min(xa, xb));
                xmax = std::max(xmax, std::max(xa, xb));
            }
            if (xmin > xmax) continue;
            const int tx0 = std::clamp((int)std::floor(xmin - m - 1.0) / tile, 0, 63);
            const int tx1 = std::clamp((int)std::ceil(xmax + m + 1.0) / tile, 0, 63);
            const u64 bits = ((tx1 == 63) ? ~(u64)0 : (((u64)1 << (tx1 + 1)) - 1)) & ~(((u64)1 << tx0) - 1);
            rows[ty] |= bits;
        }
    }
}

int VKRenderer3D::CompareKept(const KeptFrame& k)
{
    if (!k.Valid)
    {
        ReuseCount.Inputs++;
        return -1;
    }
    // textures written since the kept frame: by layer below (see NoReuseTex)
    const bool texmoved = TexLoader.ChangeCount() != k.TexChanges;
    CompareTexMoved = texmoved;
    if (texmoved && NoReuseTex)
    {
        ReuseCount.Textures++;
        return -1;
    }
    // the fog tiles follow the polygons: the fog pass only draws again where
    // the polygons are drawn again
    if (memcmp(&CurFlags, &k.Flags, sizeof(CurFlags)) != 0 ||
        memcmp(&ShaderConfig, &k.Config, offsetof(std::remove_reference_t<decltype(ShaderConfig)>, uFogTiles)) != 0)
    {
        ReuseCount.Inputs++;
        return -1;
    }
    if (!GPU3D.RenderNumPolygons)
        return 0;
    if (memcmp(IndexBuffer, k.Idx.data(), NumIndices * 2) != 0)
    {
        ReuseCount.Geometry++;
        return -1;
    }

    // the same polygons in the same order with the same index lists: a
    // pixel no changed polygon (old or new) reaches gets the same fragments
    const int scale = ScaleFactor > 1 ? ScaleFactor : 1;
    int changed = 0;
    int changedidx[128];
    ChangedVtx.clear();
    TexChangedPolys.clear();
    for (int i = 0; i < NumFinalPolys; i++)
    {
        const PolyDraw& d = CurPolys[i];
        const bool samedraw = memcmp(&d, &k.Polys[i], sizeof(PolyDraw)) == 0;
        // (its vertices: the run its indices cover)
        const u32 nv = PolyVtxCount[i];
        const u32 v0 = PolyVtxFirst[i], v1 = v0 + nv - 1;
        const bool samevtx = !nv || memcmp(&VertexBuffer[v0 * 7], &k.Vtx[v0 * 7], nv * 7 * 4) == 0;
        if (!samevtx)
            ChangedVtx.push_back(std::make_pair(v0, v1));
        if (samedraw && samevtx)
        {
            // the same draw of the same vertices: other pixels only when the
            // texels of its layer (the sixth word of its vertices) were
            // written since the kept frame. A polygon without indices draws
            // nothing; captures never come here (CurCapture)
            if (texmoved && nv && d.TexID != 0 &&
                TexLoader.LayerWritten(d.TexID, VertexBuffer[v0 * 7 + 5] & 0xFFFF) > k.TexChanges)
                TexChangedPolys.push_back(i);
            continue;
        }
        // (many changed polygons: a moving view, drawn whole)
        if (NoReusePart || changed == 128)
        {
            ReuseCount.Geometry++;
            return -1;
        }
        changedidx[changed++] = i;
    }
    memset(DirtyRows, 0, sizeof(DirtyRows));
    // (the same polygon in both frames: one set of tiles)
    for (int i : TexChangedPolys)
    {
        const PolyDraw& d = CurPolys[i];
        MarkPolygonTiles(DirtyRows, VertexBuffer, &IndexBuffer[d.IndicesOffset], d.NumIndices, d.PrimType, scale);
    }
    for (int c = 0; c < changed; c++)
    {
        const int i = changedidx[c];
        const PolyDraw& d = CurPolys[i];
        MarkPolygonTiles(DirtyRows, VertexBuffer, &IndexBuffer[d.IndicesOffset], d.NumIndices, d.PrimType, scale);
        MarkPolygonTiles(DirtyRows, k.Vtx.data(), &k.Idx[k.Polys[i].IndicesOffset], k.Polys[i].NumIndices, k.Polys[i].PrimType, scale);
    }
    if (!changed && TexChangedPolys.empty())
        return 0;
    int tiles = 0;
    for (int ty = 0; ty < 48; ty++)
        tiles += __builtin_popcountll(DirtyRows[ty]);
    return std::max(tiles, 1);
}

namespace
{
// the vertex run of a polygon's index list (every shape starts with its
// first vertex) and one value over all its draws depend on: the draw
// record but the place of its indices, the indices relative to the run and
// the vertices
inline u64 MarkMix(u64 h, u64 v)
{
    h ^= v;
    h *= 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 29);
}

inline void PolyRun(const u16* idx, u32 n, u32& first, u32& count)
{
    if (!n)
    {
        first = count = 0;
        return;
    }
    u32 lo = idx[0], hi = idx[0];
    for (u32 j = 1; j < n; j++)
    {
        lo = std::min<u32>(lo, idx[j]);
        hi = std::max<u32>(hi, idx[j]);
    }
    first = lo;
    count = hi - lo + 1;
}

template<typename PD>
u64 PolyMark(const PD& d, const u32* vtx, const u16* idx)
{
    u32 first, count;
    PolyRun(idx + d.IndicesOffset, d.NumIndices, first, count);
    u64 h = MarkMix(0x243F6A8885A308D3ull, ((u64)d.NumIndices << 32) | d.PrimType);
    h = MarkMix(h, ((u64)d.RenderKey << 32) | d.TexID);
    h = MarkMix(h, ((u64)d.TexRepeat << 32) | d.Attr);
    h = MarkMix(h, ((u64)d.Bits << 32) | count);
    const u16* ix = idx + d.IndicesOffset;
    for (u32 j = 0; j < d.NumIndices; j++)
        h = MarkMix(h, ix[j] - first);
    const u32* v = vtx + first * 7;
    for (u32 j = 0; j + 1 < count * 7; j += 2)
        h = MarkMix(h, ((u64)v[j] << 32) | v[j + 1]);
    if ((count * 7) & 1)
        h = MarkMix(h, v[count * 7 - 1]);
    return h;
}

template<typename PD>
bool SamePolygon(const PD& a, const u32* avtx, const u16* aidx, const PD& b, const u32* bvtx, const u16* bidx)
{
    if (a.NumIndices != b.NumIndices || a.PrimType != b.PrimType || a.RenderKey != b.RenderKey || a.TexID != b.TexID ||
        a.TexRepeat != b.TexRepeat || a.Attr != b.Attr || a.Bits != b.Bits)
        return false;
    u32 af, ac, bf, bc;
    PolyRun(aidx + a.IndicesOffset, a.NumIndices, af, ac);
    PolyRun(bidx + b.IndicesOffset, b.NumIndices, bf, bc);
    if (ac != bc)
        return false;
    for (u32 j = 0; j < a.NumIndices; j++)
        if (aidx[a.IndicesOffset + j] - af != bidx[b.IndicesOffset + j] - bf)
            return false;
    return !ac || memcmp(avtx + af * 7, bvtx + bf * 7, ac * 7 * 4) == 0;
}
}

int VKRenderer3D::CompareMoved(const KeptFrame& k)
{
    // what CompareKept() asks of the frame state, without the counts that
    // follow from the polygon lists
    const bool texmoved = TexLoader.ChangeCount() != k.TexChanges;
    if (!k.Valid || (texmoved && (NoMovedTex || NoReuseTex)))
        return -1;
    const FrameFlags& a = CurFlags;
    const FrameFlags& b = k.Flags;
    if (!a.RenderNumPolygons || !b.RenderNumPolygons || !a.NumFinalPolys || !b.NumFinalPolys ||
        a.DispCnt != b.DispCnt || a.ClearAttr1 != b.ClearAttr1 || a.ClearAttr2 != b.ClearAttr2 ||
        a.AlphaRef != b.AlphaRef || a.Bits != b.Bits ||
        memcmp(&ShaderConfig, &k.Config, offsetof(std::remove_reference_t<decltype(ShaderConfig)>, uFogTiles)) != 0)
        return -1;
    const u32 nnew = a.NumFinalPolys, nold = b.NumFinalPolys;
    if (CurPolys.size() != nnew || k.Polys.size() != nold || k.Idx.size() != b.NumIndices)
        return -1;
    ReuseCount.MovedTried++;
    struct Timer
    {
        u64& Sum;
        std::chrono::steady_clock::time_point T0 = std::chrono::steady_clock::now();
        ~Timer() { Sum += (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - T0).count(); }
    } timer {ReuseCount.MovedUs};

    if (!CurMarksValid)
    {
        CurMarks.resize(nnew);
        for (u32 i = 0; i < nnew; i++)
            CurMarks[i] = PolyMark(CurPolys[i], VertexBuffer, IndexBuffer);
        CurMarksValid = true;
    }
    if (!k.MarksValid || k.Marks.size() != nold)
    {
        k.Marks.resize(nold);
        for (u32 i = 0; i < nold; i++)
            k.Marks[i] = PolyMark(k.Polys[i], k.Vtx.data(), k.Idx.data());
        k.MarksValid = true;
    }

    // a frame that shares less than one polygon in MovedShare with the kept
    // one (a moving view, another scene: a tenth or less there) is not
    // looked at further: the kept frame's values go into a small bit table
    // first. A third, not half: a standing scene with two more characters
    // walking in found 493 of 990 again and was drawn whole
    {
        u64 seen[128] {};
        for (u32 i = 0; i < nold; i++)
            seen[(k.Marks[i] >> 6) & 127] |= (u64)1 << (k.Marks[i] & 63);
        u32 found = 0;
        for (u32 i = 0; i < nnew; i++)
            found += (u32)((seen[(CurMarks[i] >> 6) & 127] >> (CurMarks[i] & 63)) & 1);
        if (found * MovedShare < nnew)
            return -1;
    }

    // pairs: the n-th polygon with a value in this frame and the n-th with
    // it in the kept one, when they really are the same. The kept frame's
    // polygons go into a table by value, those with one value chained in
    // list order
    {
        const u32 slots = 4096, mask = slots - 1;       // at least twice 2048 polygons
        MovedSlot.assign(slots, -1);
        MovedNext.assign(nold, -1);
        MovedLast.resize(slots);
        MovedHead.resize(slots);
        for (u32 i = 0; i < nold; i++)
        {
            u32 s = (u32)(k.Marks[i] >> 20) & mask;
            while (MovedSlot[s] >= 0 && k.Marks[MovedSlot[s]] != k.Marks[i])
                s = (s + 1) & mask;
            if (MovedSlot[s] < 0) MovedSlot[s] = MovedHead[s] = (s32)i;
            else                  MovedNext[MovedLast[s]] = (s32)i;
            MovedLast[s] = (s32)i;
        }
        MovedPair.assign(nnew, -1);
        for (u32 i = 0; i < nnew; i++)
        {
            u32 s = (u32)(CurMarks[i] >> 20) & mask;
            while (MovedSlot[s] >= 0 && k.Marks[MovedSlot[s]] != CurMarks[i])
                s = (s + 1) & mask;
            if (MovedSlot[s] < 0) continue;
            const s32 po = MovedHead[s];
            if (po < 0) continue;
            // (taken: the next one with this value is up)
            MovedHead[s] = MovedNext[po];
            if (SamePolygon(CurPolys[i], VertexBuffer, IndexBuffer, k.Polys[po], k.Vtx.data(), k.Idx.data()))
                MovedPair[i] = po;
        }
    }

    // the longest run of pairs in the same order in both lists (the kept
    // frame's places rising along this frame's list)
    MovedTail.clear();
    MovedPrev.assign(nnew, -1);
    for (u32 i = 0; i < nnew; i++)
    {
        const s32 p = MovedPair[i];
        if (p < 0) continue;
        // first tail whose kept place is not below p
        size_t lo = 0, hi = MovedTail.size();
        while (lo < hi)
        {
            const size_t mid = (lo + hi) / 2;
            if (MovedPair[MovedTail[mid]] < p) lo = mid + 1;
            else hi = mid;
        }
        MovedPrev[i] = lo ? MovedTail[lo - 1] : -1;
        if (lo == MovedTail.size()) MovedTail.push_back((s32)i);
        else MovedTail[lo] = (s32)i;
    }
    MovedKeptNew.assign(nnew, 0);
    MovedKeptOld.assign(nold, 0);
    u32 paired = 0;
    for (s32 i = MovedTail.empty() ? -1 : MovedTail.back(); i >= 0; i = MovedPrev[i])
    {
        // (a pair is the same draw of the same vertices: other pixels only
        // when the texels of its layer, the sixth word of its vertices,
        // were written since the kept frame, as in CompareKept())
        if (texmoved)
        {
            const PolyDraw& d = CurPolys[i];
            if (d.TexID != 0 && d.NumIndices)
            {
                u32 first, count;
                PolyRun(IndexBuffer + d.IndicesOffset, d.NumIndices, first, count);
                if (TexLoader.LayerWritten(d.TexID, VertexBuffer[first * 7 + 5] & 0xFFFF) > k.TexChanges)
                    continue;
            }
        }
        MovedKeptNew[i] = 1;
        MovedKeptOld[MovedPair[i]] = 1;
        paired++;
    }
    if (paired == nnew && paired == nold)
        return 0;

    // worth it up to MovedLimit eighths of the screen (six, as the three
    // quarters of the same-list comparison; three until a text box that
    // came or went, a third of the screen, made the frame a whole one).
    // Beyond that the frame is drawn whole and the try counts as one that
    // did not help: scene cuts and moving views are tight frames, and a try
    // costs time there
    const int scale = ScaleFactor > 1 ? ScaleFactor : 1;
    const int limit = 64 * 48 * MovedLimit / 8;
    memset(DirtyRows, 0, sizeof(DirtyRows));
    const auto tiles = [this]()
    {
        int n = 0;
        for (int ty = 0; ty < 48; ty++)
            n += __builtin_popcountll(DirtyRows[ty]);
        return n;
    };
    // a polygon no more than four tiles wide and high marks the tiles of
    // its vertex bounds (with the margins of MarkPolygonTiles(): at least
    // the tiles that one marks), the bigger ones the tiles their triangles
    // reach
    const int tile = 4 * scale, margin = 2 + 2 * scale;
    const auto mark = [&](const PolyDraw& d, const u32* vtx, const u16* idx)
    {
        if (!d.NumIndices) return;
        u32 first, count;
        PolyRun(idx + d.IndicesOffset, d.NumIndices, first, count);
        int x0 = 0x7FFFFFFF, y0 = 0x7FFFFFFF, x1 = -1, y1 = -1;
        const u32* v = vtx + first * 7;
        for (u32 j = 0; j < count; j++, v += 7)
        {
            const int x = (int)(v[0] & 0xFFFF), y = (int)(v[0] >> 16);
            x0 = std::min(x0, x); x1 = std::max(x1, x);
            y0 = std::min(y0, y); y1 = std::max(y1, y);
        }
        if (x1 - x0 > 4 * tile || y1 - y0 > 4 * tile)
        {
            MarkPolygonTiles(DirtyRows, vtx, idx + d.IndicesOffset, d.NumIndices, d.PrimType, scale);
            return;
        }
        const int tx0 = std::clamp((x0 - margin - 1) / tile, 0, 63), tx1 = std::clamp((x1 + margin + 1 + tile - 1) / tile, 0, 63);
        const int ty0 = std::clamp((y0 - margin) / tile, 0, 47), ty1 = std::clamp((y1 + margin) / tile, 0, 47);
        const u64 bits = ((tx1 == 63) ? ~(u64)0 : (((u64)1 << (tx1 + 1)) - 1)) & ~(((u64)1 << tx0) - 1);
        for (int ty = ty0; ty <= ty1; ty++)
            DirtyRows[ty] |= bits;
    };
    u32 marked = 0;
    for (u32 i = 0; i < nnew; i++)
    {
        const PolyDraw& d = CurPolys[i];
        if (MovedKeptNew[i] && !(d.Bits & 2)) continue;
        mark(d, VertexBuffer, IndexBuffer);
        if (!(++marked & 31) && tiles() > limit) return 64 * 48;
    }
    for (u32 i = 0; i < nold; i++)
    {
        const PolyDraw& d = k.Polys[i];
        if (MovedKeptOld[i] && !(d.Bits & 2)) continue;
        mark(d, k.Vtx.data(), k.Idx.data());
        if (!(++marked & 31) && tiles() > limit) return 64 * 48;
    }
    const int n = tiles();
    return n > limit ? 64 * 48 : std::max(n, 1);
}

void VKRenderer3D::SwapKept()
{
    std::swap(Kept[0], Kept[1]);
    std::swap(ColorBufferTex, AltColorTex);
    std::swap(DepthBufferTex, AltDepthTex);
    std::swap(DepthBufferWTex, AltDepthWTex);
    std::swap(AttrBufferTex, AltAttrTex);
    std::swap(AttrIDTex, AltAttrIDTex);
    // both sets get the W-buffer depth once one has it
    if (!DepthBufferWTex && AltDepthWTex)
        EnsureWDepth(false);
}

// the images a scene drawn between the frames is drawn into, as the full scale set (SetRenderSettings()):
// pic its colour, a depth and the attribute buffers of their own; made again when the scale changes
bool VKRenderer3D::EnsureBetweenImages(Vulkan::Image& pic)
{
    if (!ScreenW || !ColorBufferTex || !DepthBufferTex || !AttrBufferTex)
        return false;
    Scheduler& sched = Parent.Sched;
    auto fits = [&](const Vulkan::Image& img) { return img && img.Width == (u32)ScreenW && img.Height == (u32)ScreenH; };
    if (!fits(BetwDepthTex) || !fits(BetwAttrTex) || (AttrIDTex && !fits(BetwAttrIDTex)))
    {
        for (Vulkan::Image* img : {&BetwDepthTex, &BetwDepthWTex, &BetwAttrTex, &BetwAttrIDTex})
            if (*img)
                sched.DestroyImage(*img);
    }
    if (pic && !fits(pic))
        sched.DestroyImage(pic);
    ImageDesc desc;
    desc.Width = ScreenW;
    desc.Height = ScreenH;
    bool ok = true;
    if (!pic)
    {
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        ok = sched.CreateImage(pic, desc);
    }
    if (ok && !BetwDepthTex)
    {
        desc.Format = DepthFormat;
        desc.Usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ok = sched.CreateImage(BetwDepthTex, desc);
    }
    if (ok && !BetwAttrTex)
    {
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ok = sched.CreateImage(BetwAttrTex, desc);
    }
    if (ok && AttrIDTex && !BetwAttrIDTex)
    {
        desc.Format = VK_FORMAT_R8_UNORM;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ok = sched.CreateImage(BetwAttrIDTex, desc);
    }
    return ok;
}

bool VKRenderer3D::EnsureAltImages()
{
    if (NoReuseAlt || !ScreenW || !ColorBufferTex || !DepthBufferTex || !AttrBufferTex)
        return false;
    if (AltColorTex && AltDepthTex && AltAttrTex && (AltAttrIDTex || !AttrIDTex))
        return true;

    // the same images as SetRenderSettings() makes (the W-buffer depth
    // follows in SwapKept())
    Scheduler& sched = Parent.Sched;
    ImageDesc desc;
    desc.Width = ScreenW;
    desc.Height = ScreenH;
    bool ok = true;
    if (!AltColorTex)
    {
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        ok = ok && sched.CreateImage(AltColorTex, desc);
    }
    if (ok && !AltDepthTex)
    {
        desc.Format = DepthFormat;
        desc.Usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ok = sched.CreateImage(AltDepthTex, desc);
    }
    if (ok && !AltAttrTex)
    {
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ok = sched.CreateImage(AltAttrTex, desc);
    }
    if (ok && AttrIDTex && !AltAttrIDTex)
    {
        desc.Format = VK_FORMAT_R8_UNORM;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ok = sched.CreateImage(AltAttrIDTex, desc);
    }
    if (!ok)
    {
        Log(LogLevel::Error, "VKRenderer3D: no second set of 3D images, kept frames off\n");
        NoReuseAlt = true;
    }
    return ok;
}

// The frame's inputs against the kept frames (PlanT0, PlanT1 and their
// tiles and vertex runs); PlanDecide() draws the conclusions. spec: without
// the scheduler; false when the second set of images is still to be made
bool VKRenderer3D::PlanCompare(bool spec, bool clearbitmap)
{
    CollectFrameInputs();
    if (spec)
    {
        // EnsureAltImages() without making them
        PlanAlt = !NoReuseAlt && ScreenW && ColorBufferTex && DepthBufferTex && AttrBufferTex;
        if (PlanAlt && !(AltColorTex && AltDepthTex && AltAttrTex && (AltAttrIDTex || !AttrIDTex)))
            return false;
    }
    else
        PlanAlt = EnsureAltImages();
    PlanT0 = PlanT1 = -1;
    PlanMoved0 = PlanMoved1 = false;
    if (CurCapture || clearbitmap)
        return true;

    PlanTex0 = PlanTex1 = false;
    PlanT0 = CompareKept(Kept[0]);
    PlanTex0 = CompareTexMoved;
    if (PlanT0 == 0)
        return true;
    memcpy(PlanRows0, DirtyRows, sizeof(PlanRows0));
    PlanVtx0.swap(ChangedVtx);
    PlanT1 = PlanAlt ? CompareKept(Kept[1]) : -1;
    PlanTex1 = PlanAlt && CompareTexMoved;

    // neither kept frame has this polygon list: the polygons paired by
    // content (the last frame first, the one before when that one cannot
    // serve)
    const int limit = 64 * 48 * 3 / 4;
    const auto usable = [limit](int t) { return t >= 0 && t <= limit; };
    if (!NoReuseMoved && !usable(PlanT0) && !usable(PlanT1))
    {
        u32 pauseleft = 0;
        if (MovedPause)
        {
            MovedPause--;
            if (NoMovedStill || StillFailed || !SceneStands())
                return true;
            // the camera stands: the pairing is tried now; the pause goes
            // on from here if that does not help
            pauseleft = MovedPause + 1;
            MovedPause = 0;
            ReuseCount.StillEnded++;
        }
        const int m0 = CompareMoved(Kept[0]);
        if (usable(m0))
        {
            PlanT0 = m0;
            PlanMoved0 = true;
            memcpy(PlanRows0, DirtyRows, sizeof(PlanRows0));
            PlanVtx0.clear();
        }
        else if (PlanAlt)
        {
            const int m1 = CompareMoved(Kept[1]);
            if (usable(m1))
            {
                PlanT1 = m1;
                PlanMoved1 = true;
            }
        }
        if (PlanMoved0 || PlanMoved1)
        {
            MovedMisses = 0;
            MovedPauseLen = 60;
            StillFailed = false;
        }
        else if (pauseleft)
        {
            MovedPause = pauseleft - 1;
            StillFailed = MovedPause != 0;
        }
        else if (DynFresh > 0)
        {
            // (the kept frames of a set just swapped in are old ones: no
            // sign of a moving view)
        }
        else if (++MovedMisses >= 2)
        {
            // a moving view: not looked at again for a while, twice as
            // long after every try that ends the same way. While the dynamic
            // resolution draws at the lower scale, 8 scenes at most: the
            // first scene that matches again is what tells it that the
            // camera stopped
            MovedMisses = 0;
            MovedPause = (DynRes && ScaleFactor != FullScale) ? std::min<u32>(MovedPauseLen, 8) : MovedPauseLen;
            MovedPauseLen = std::min<u32>(MovedPauseLen * 2, 1920);
            // (SceneStands() starts over: its scene is from before the pause)
            StillCount = 0;
            StillFailed = false;
        }
    }
    return true;
}

// during a pause of the pairing: this scene's vertex places against those
// of the scene before (see NoMovedStill); false for the first scene of a
// pause, which has none to hold against
bool VKRenderer3D::SceneStands()
{
    const auto t0 = std::chrono::steady_clock::now();
    const u32 nv = GPU3D.RenderNumPolygons ? NumVertices : 0;
    const auto bit = [](u32 place) { return (place * 0x9E3779B1u) >> 16; };
    u32 same = 0;
    const bool known = StillBits && StillCount != 0;
    if (known)
        for (u32 v = 0; v < nv; v++)
        {
            const u32 k = bit(VertexBuffer[v * 7]);
            same += (u32)((StillBits[k >> 6] >> (k & 63)) & 1);
        }
    if (!StillBits)
        StillBits.reset(new u64[1024]);
    memset(StillBits.get(), 0, 1024 * sizeof(u64));
    StillCount = nv;
    for (u32 v = 0; v < nv; v++)
    {
        const u32 k = bit(VertexBuffer[v * 7]);
        StillBits[k >> 6] |= (u64)1 << (k & 63);
    }
    ReuseCount.StillTried++;
    ReuseCount.StillUs += (u64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
    return known && nv != 0 && same * 2 >= nv;
}

int VKRenderer3D::PlanDecide(bool clearbitmap)
{
    KeptVtxMatch = false;
    const bool alt = PlanAlt;
    if (CurCapture || clearbitmap)
    {
        if (CurCapture) ReuseCount.Capture++;
        else            ReuseCount.ClearBitmap++;
        // drawn into the older set: the last frame stays kept
        if (alt && Kept[0].Valid) SwapKept();
        return Plan_Render;
    }

    // at most three quarters of the screen drawn again (the pass then loads
    // the kept pixels around)
    const int limit = 64 * 48 * 3 / 4;
    const int t0 = PlanT0;
    // PlanRows0 holds the tiles this frame differs from the last one in (for
    // the output pass when the sets are swapped below, see OutputStep). The
    // first comparison gives them when the polygon lists are the same; when
    // they are not (and the frame goes over the older set), the pairing by
    // content of the two lists does, asked here once per such swap
    CrossRowsValid = t0 > 0;
    const auto crossRows = [this]()
    {
        if (CrossRowsValid || NoKeepSwap || NoReuseMoved || PlanT0 >= 0 || !Kept[0].Valid)
            return;
        u64 rows[48];
        memcpy(rows, DirtyRows, sizeof(rows));
        const int m = CompareMoved(Kept[0]);
        // (64 * 48: it gave up past its limit, the rows are not complete)
        if (m >= 0 && m < 64 * 48)
        {
            if (m == 0)
                memset(DirtyRows, 0, sizeof(DirtyRows));
            memcpy(PlanRows0, DirtyRows, sizeof(PlanRows0));
            CrossRowsValid = true;
        }
        memcpy(DirtyRows, rows, sizeof(rows));
    };
    // (a kept frame none of whose polygons samples a texture written since:
    // it is up to date with the textures as they are now)
    if (t0 == 0)
    {
        if (PlanTex0) Kept[0].TexChanges = TexLoader.ChangeCount();
        ReuseCount.Hits++;
        return Plan_Reuse;
    }
    const int t1 = PlanT1;
    if (t1 == 0)
    {
        crossRows();
        SwapKept();
        if (PlanTex1) Kept[0].TexChanges = TexLoader.ChangeCount();
        ReuseCount.AltHits++;
        return Plan_Reuse;
    }
    const bool p0 = t0 > 0 && t0 <= limit;
    const bool p1 = t1 > 0 && t1 <= limit;
    if (p1 && (!p0 || t1 < t0))
    {
        // (DirtyRows and ChangedVtx are those of the second comparison)
        crossRows();
        SwapKept();
        ReuseCount.Partial++;
        ReuseCount.PartialTiles += t1;
        // (a frame paired by content has other vertex runs: kept whole)
        KeptVtxMatch = !PlanMoved1;
        if (PlanMoved1) { ReuseCount.Moved++; ReuseCount.MovedTiles += t1; }
        if (PlanTex1) { ReuseCount.TexParts++; ReuseCount.TexPartTiles += t1; }
        return Plan_Partial;
    }
    if (p0)
    {
        memcpy(DirtyRows, PlanRows0, sizeof(PlanRows0));
        ChangedVtx.swap(PlanVtx0);
        ReuseCount.Partial++;
        ReuseCount.PartialTiles += t0;
        KeptVtxMatch = !PlanMoved0;
        if (PlanMoved0) { ReuseCount.Moved++; ReuseCount.MovedTiles += t0; }
        if (PlanTex0) { ReuseCount.TexParts++; ReuseCount.TexPartTiles += t0; }
        return Plan_Partial;
    }
    if (alt && Kept[0].Valid) SwapKept();
    return Plan_Render;
}

// the tiles of DirtyRows as at most three rectangles, each the bounds of
// the tiles in its part of the screen: the bounds of all of them, cut in two
// along the tile row or column that leaves the least area to draw, and one
// of the parts cut again the same way (the cuts keep them disjoint). A cut
// that saves fewer than 24 tiles is not made: every area replays the
// polygons that reach it (CPU work)
namespace
{
struct TileBox { int x0, y0, x1, y1; };     // tiles, x1/y1 exclusive; empty: x0 >= x1

TileBox TightBox(const u64* rows, const TileBox& r)
{
    TileBox o = {64, 48, 0, 0};
    if (r.x0 >= r.x1 || r.y0 >= r.y1) return o;
    const u64 cols = ((r.x1 >= 64) ? ~(u64)0 : (((u64)1 << r.x1) - 1)) & ~(((u64)1 << r.x0) - 1);
    for (int y = r.y0; y < r.y1; y++)
    {
        const u64 m = rows[y] & cols;
        if (!m) continue;
        o.x0 = std::min(o.x0, __builtin_ctzll(m));
        o.x1 = std::max(o.x1, 64 - __builtin_clzll(m));
        o.y0 = std::min(o.y0, y);
        o.y1 = y + 1;
    }
    return o;
}

int BoxArea(const TileBox& b)
{
    return (b.x0 < b.x1) ? (b.x1 - b.x0) * (b.y1 - b.y0) : 0;
}

// the best cut of b: its two parts (tight), false when none saves enough
bool BestCut(const u64* rows, const TileBox& b, TileBox& p, TileBox& q, int& gain)
{
    const int whole = BoxArea(b);
    int best = whole;
    for (int y = b.y0 + 1; y < b.y1; y++)
    {
        const TileBox u = TightBox(rows, {b.x0, b.y0, b.x1, y});
        const TileBox v = TightBox(rows, {b.x0, y, b.x1, b.y1});
        const int a = BoxArea(u) + BoxArea(v);
        if (a < best) { best = a; p = u; q = v; }
    }
    for (int x = b.x0 + 1; x < b.x1; x++)
    {
        const TileBox u = TightBox(rows, {b.x0, b.y0, x, b.y1});
        const TileBox v = TightBox(rows, {x, b.y0, b.x1, b.y1});
        const int a = BoxArea(u) + BoxArea(v);
        if (a < best) { best = a; p = u; q = v; }
    }
    gain = whole - best;
    return gain >= 24;
}
}

void VKRenderer3D::DirtyAreas(std::vector<VkRect2D>& out) const
{
    out.clear();
    std::vector<TileBox> parts;
    const TileBox all = TightBox(DirtyRows, {0, 0, 64, 48});
    if (all.x0 >= all.x1) return;
    parts.push_back(all);
    // every further area replays the polygons that reach it (emulation and
    // worker time, and GPU time per draw): with many polygons a cut has to
    // save more tiles (one per AreaPolys polygons; MELONDS_VK_AREAPOLYS, 0:
    // the fixed 24). 8: a tile of 16x16 pixels at 4x costs the GPU about what
    // 8 polygons do in a scene with Golden Sun's overdraw (its dialogue
    // scenes: 3D pass 7.3 -> 4.3 ms against 2, where one area held all three
    // characters)
    const int mingain = AreaPolys > 0 ? std::max(24, NumFinalPolys / AreaPolys) : 24;
    while ((int)parts.size() < MaxAreas)
    {
        int bestgain = 0, which = -1;
        TileBox bp {}, bq {};
        for (size_t i = 0; i < parts.size(); i++)
        {
            TileBox p, q;
            int gain;
            if (BestCut(DirtyRows, parts[i], p, q, gain) && gain >= mingain && gain > bestgain)
            {
                bestgain = gain;
                which = (int)i;
                bp = p;
                bq = q;
            }
        }
        if (which < 0) break;
        parts[which] = bp;
        parts.push_back(bq);
    }

    // tiles are 4 DS pixels
    const int t = 4 * (ScaleFactor > 1 ? ScaleFactor : 1);
    for (const TileBox& o : parts)
    {
        if (o.x0 >= o.x1) continue;
        const int x0 = o.x0 * t, y0 = o.y0 * t;
        const int x1 = std::min(o.x1 * t, ScreenW), y1 = std::min(o.y1 * t, ScreenH);
        if (x0 < x1 && y0 < y1)
            out.push_back({{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}});
    }
}

void VKRenderer3D::KeepFrameInputs()
{
    KeptFrame& k = Kept[0];
    k.Flags = CurFlags;
    k.Config = ShaderConfig;
    k.TexChanges = TexLoader.ChangeCount();
    k.Polys.swap(CurPolys);
    k.Marks.swap(CurMarks);
    k.MarksValid = CurMarksValid;
    CurMarksValid = false;
    if (GPU3D.RenderNumPolygons && KeptVtxMatch && k.Vtx.size() == (size_t)NumVertices * 7 && k.Idx.size() == NumIndices)
    {
        // a partly drawn frame: the kept frame it was drawn from has the
        // same indices, and the same vertices but those of ChangedVtx
        for (const std::pair<u32, u32>& r : ChangedVtx)
            memcpy(&k.Vtx[r.first * 7], &VertexBuffer[r.first * 7], (r.second - r.first + 1) * 7 * 4);
        if (BuildCheck && (memcmp(k.Vtx.data(), VertexBuffer, (size_t)NumVertices * 7 * 4) != 0 ||
                           memcmp(k.Idx.data(), IndexBuffer, (size_t)NumIndices * 2) != 0))
        {
            Log(LogLevel::Error, "VKRenderer3D: kept vertices differ outside the changed polygons\n");
            abort();
        }
    }
    else if (GPU3D.RenderNumPolygons)
    {
        k.Vtx.assign(VertexBuffer, VertexBuffer + NumVertices * 7);
        k.Idx.assign(IndexBuffer, IndexBuffer + NumIndices);
    }
    KeptVtxMatch = false;
    k.Valid = true;
}

// check mode: the colour buffer as tightly packed RGBA8 rows, waiting for
// the GPU
void VKRenderer3D::ReadBackColor(std::vector<u8>& out)
{
    Scheduler& sched = Parent.Sched;
    const VkDeviceSize size = (VkDeviceSize)ScreenW * ScreenH * 4;
    if (ReuseReadback.Size < size)
    {
        if (ReuseReadback.Buf) sched.DestroyBuffer(ReuseReadback);
        if (!sched.CreateBuffer(ReuseReadback, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true))
        {
            Log(LogLevel::Error, "VKRenderer3D: no readback buffer for the reuse check\n");
            out.clear();
            return;
        }
    }

    sched.EndPass();
    sched.UseTransferSrc(ColorBufferTex);
    sched.FlushBarriers();
    VkBufferImageCopy region {};
    region.bufferRowLength = ScreenW;
    region.bufferImageHeight = ScreenH;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {(u32)ScreenW, (u32)ScreenH, 1};
    sched.Rec().CopyImageToBuffer(ColorBufferTex.Img, ColorBufferTex.Layout, ReuseReadback.Buf, 1, &region);
    sched.UseHostReadBuffer(ReuseReadback.Buf);
    const u64 tick = sched.CurrentTick();
    sched.Submit();
    sched.Wait(tick);

    if (!ReuseReadback.Coherent)
    {
        VkMappedMemoryRange range {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = ReuseReadback.Mem;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        vkInvalidateMappedMemoryRanges(Parent.Ctx.Device, 1, &range);
    }
    out.assign(ReuseReadback.Map, ReuseReadback.Map + size);
}

void VKRenderer3D::LogReuseStats()
{
    const auto& c = ReuseCount;
    Log(LogLevel::Info, "VKRenderer3D reuse: frames %llu no-flush %llu reused %llu (older %llu) partial %llu (%llu tiles) | rendered: capture %llu "
        "clearbitmap %llu textures %llu config %llu geometry %llu | checked %llu failed %llu | matched by content: tried %llu partial %llu (%llu tiles), %.0f us a try | "
        "partial for written textures %llu (%llu tiles) | pauses: %llu scenes looked at for a standing camera (%.1f us each), %llu pauses ended early\n",
        (unsigned long long)c.Frames, (unsigned long long)c.NoFlush, (unsigned long long)(c.Hits + c.AltHits), (unsigned long long)c.AltHits,
        (unsigned long long)c.Partial, (unsigned long long)c.PartialTiles,
        (unsigned long long)c.Capture, (unsigned long long)c.ClearBitmap, (unsigned long long)c.Textures,
        (unsigned long long)c.Inputs, (unsigned long long)c.Geometry, (unsigned long long)c.Checked, (unsigned long long)c.CheckFailed,
        (unsigned long long)c.MovedTried, (unsigned long long)c.Moved, (unsigned long long)c.MovedTiles,
        c.MovedTried ? (double)c.MovedUs / (double)c.MovedTried : 0.0,
        (unsigned long long)c.TexParts, (unsigned long long)c.TexPartTiles,
        (unsigned long long)c.StillTried, c.StillTried ? (double)c.StillUs / 1000.0 / (double)c.StillTried : 0.0, (unsigned long long)c.StillEnded);
    const auto& s = SceneCount;
    if (s.Jobs || s.Prepares)
        Log(LogLevel::Info, "VKRenderer3D scene thread: %llu scenes (%.0f us each from line 215), %llu prepared ahead (%.0f us each, %llu started at the swap command), %llu of those used | "
            "the emulation thread waited %llu times, %.0f us each\n",
            (unsigned long long)s.Jobs, s.Jobs ? (double)s.JobUs / (double)s.Jobs : 0.0,
            (unsigned long long)s.Prepares, s.Prepares ? (double)s.PrepareUs / (double)s.Prepares : 0.0,
            (unsigned long long)s.Early, (unsigned long long)s.Prepared,
            (unsigned long long)s.Waits, s.Waits ? (double)s.WaitUs / (double)s.Waits : 0.0);
}

u32* VKRenderer3D::GetLine(int line)
{
    return nullptr;
}

}
