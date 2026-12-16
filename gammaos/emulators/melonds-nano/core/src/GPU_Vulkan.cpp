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

#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#include <stdio.h>
#include <string.h>
#include <climits>
#include <algorithm>
#include <vector>
#if defined(__linux__) || defined(__ANDROID__)
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#include "NDS.h"
#include "Platform.h"
#include "GPU_Vulkan.h"
#include <chrono>
#include "GPU2D_Vulkan.h"
#include "GPU3D_Vulkan.h"

namespace melonDS
{

// the frontend's effect factors as the fused pass reads them (FusedOutputFS
// OutputGain()): times 4/255, the step from its 0..63 colour to the target's
// 0..1, so the effect costs no multiply of its own. Half floats for the tile
static constexpr float kFxOutScale = 4.0f / 255.0f;
static u16 FxHalf(float f)
{
    const _Float16 h = (_Float16)(f * kFxOutScale);
    u16 bits;
    memcpy(&bits, &h, sizeof(bits));
    return bits;
}
using Platform::Log;
using Platform::LogLevel;
using namespace Vulkan;

static const u32 kFinalPassVS_spv[] =
#include "Vulkan_shaders/FinalPassVS.spv.inc"
;
static const u32 kFinalPassFS_spv[] =
#include "Vulkan_shaders/FinalPassFS.spv.inc"
;
static const u32 kCaptureVS_spv[] =
#include "Vulkan_shaders/CaptureVS.spv.inc"
;
static const u32 kCaptureFS_spv[] =
#include "Vulkan_shaders/CaptureFS.spv.inc"
;
static const u32 kCaptureDownscaleVS_spv[] =
#include "Vulkan_shaders/CaptureDownscaleVS.spv.inc"
;
static const u32 kCaptureVS_FA_spv[] =
#include "Vulkan_shaders/CaptureVS_FA.spv.inc"
;
static const u32 kCaptureFS_FA_spv[] =
#include "Vulkan_shaders/CaptureFS_FA.spv.inc"
;
static const u32 kCaptureFS_SB_spv[] =
#include "Vulkan_shaders/CaptureFS_SB.spv.inc"
;
static const u32 kCaptureFS_FA_SB_spv[] =
#include "Vulkan_shaders/CaptureFS_FA_SB.spv.inc"
;
static const u32 kCaptureProgFS_spv[] =
#include "Vulkan_shaders/CaptureProgFS.spv.inc"
;
static const u32 kFusedOutputVS_spv[] =
#include "Vulkan_shaders/FusedOutputVS.spv.inc"
;
static const u32 kFusedOutputFS_spv[] =
#include "Vulkan_shaders/FusedOutputFS.spv.inc"
;
static const u32 kFusedOutputFS_FX_spv[] =
#include "Vulkan_shaders/FusedOutputFS_FX.spv.inc"
;

// dynamic uniform buffer offsets must honour the device's alignment
static VkDeviceSize UniformAlign(const Context& ctx)
{
    VkDeviceSize align = ctx.Props.limits.minUniformBufferOffsetAlignment;
    return std::max<VkDeviceSize>(align, 64);
}

static VkDescriptorSetLayout MakeSetLayout(Context& ctx, VkDescriptorType type, u32 count, VkShaderStageFlags stages)
{
    VkDescriptorSetLayoutBinding binds[12] {};
    if (count > 12)
        return VK_NULL_HANDLE;
    for (u32 i = 0; i < count; i++)
    {
        binds[i].binding = i;
        binds[i].descriptorType = type;
        binds[i].descriptorCount = 1;
        binds[i].stageFlags = stages;
    }

    VkDescriptorSetLayoutCreateInfo info {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.bindingCount = count;
    info.pBindings = count ? binds : nullptr;

    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    VkResult res = vkCreateDescriptorSetLayout(ctx.Device, &info, nullptr, &layout);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "GPU_Vulkan: vkCreateDescriptorSetLayout failed: %s\n", ResultString(res));
        return VK_NULL_HANDLE;
    }
    return layout;
}

static VkPipelineLayout MakePipelineLayout(Context& ctx, VkDescriptorSetLayout set0, VkDescriptorSetLayout set1,
                                           u32 pushSize, VkShaderStageFlags pushStages)
{
    VkDescriptorSetLayout sets[2] = {set0, set1};
    VkPushConstantRange range {pushStages, 0, pushSize};

    VkPipelineLayoutCreateInfo info {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    info.setLayoutCount = 2;
    info.pSetLayouts = sets;
    info.pushConstantRangeCount = pushSize ? 1 : 0;
    info.pPushConstantRanges = pushSize ? &range : nullptr;

    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkResult res = vkCreatePipelineLayout(ctx.Device, &info, nullptr, &layout);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "GPU_Vulkan: vkCreatePipelineLayout failed: %s\n", ResultString(res));
        return VK_NULL_HANDLE;
    }
    return layout;
}

static DescriptorCache::Binding UBOBinding(VkBuffer buf, VkDeviceSize range)
{
    return {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_NULL_HANDLE, VK_NULL_HANDLE, buf, range};
}

static DescriptorCache::Binding TexBinding(VkImageView view, VkSampler sampler)
{
    return {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, view, sampler, VK_NULL_HANDLE, 0};
}

static void SetViewportScissor(Recorder& cmd, int x, int y, int w, int h)
{
    VkViewport vp {(float)x, (float)y, (float)w, (float)h, 0.f, 1.f};
    cmd.SetViewport(0, 1, &vp);
    VkRect2D sc {{x, y}, {(u32)w, (u32)h}};
    cmd.SetScissor(0, 1, &sc);
}


namespace
{
// The 2D engine work of a frame nobody sees (see VKRenderer::Pick2D()): nothing
class Idle2D final : public Renderer2D
{
public:
    explicit Idle2D(melonDS::GPU2D& gpu2D) : Renderer2D(gpu2D) {}
    bool Init() override { return true; }
    void Reset() override {}
    void DrawScanline(u32) override {}
    void DrawSprites(u32) override {}
    void VBlank() override {}
    void VBlankEnd() override {}
};
}

VKRenderer::VKRenderer(melonDS::NDS& nds, Vulkan::Context& ctx)
    : Renderer(nds.GPU), LiveGPU(nds.GPU), CopyOwn(std::make_unique<melonDS::GPU>(nds, melonDS::GPU::CopyTag {})),
      GPU(*CopyOwn), Ctx(ctx), Sched(ctx)
{
    AuxInputBuffer[0] = new u16[256 * 256];
    AuxInputBuffer[1] = new u16[256 * 192];
    memset(AuxInputBuffer[0], 0, 256 * 256 * sizeof(u16));
    memset(AuxInputBuffer[1], 0, 256 * 192 * sizeof(u16));

    Rend2D_A = std::make_unique<VKRenderer2D>(GPU.GPU2D_A, *this);
    Rend2D_B = std::make_unique<VKRenderer2D>(GPU.GPU2D_B, *this);
    // (the 3D side draws from the console's state: its calls all come with
    // the 2D thread caught up, see Catch())
    Rend3D = std::make_unique<VKRenderer3D>(LiveGPU.GPU3D, *this);
    Idle2DRenderer = std::make_unique<Idle2D>(GPU.GPU2D_A);
    // (the registers a record carries of each engine, see TakeState())
    UnitRegBytes = (u32)((const u8*)&GPU.GPU2D_A.EVY + sizeof(GPU.GPU2D_A.EVY) - (const u8*)&GPU.GPU2D_A.Enabled);
    Draw2D[0] = Rend2D_A.get();
    Draw2D[1] = Rend2D_B.get();

    ScaleFactor = 0;
}

void VKRenderer::Pick2D()
{
    // Engine A for a frame that shows or captures (the capture's source A
    // is its picture), engine B only for one that shows (from line 0 to
    // line 262, see Restore2D())
    Restore2D();
    Renderer2D* const want[2] = {(!OutputSkip || GPU.CaptureEnable) ? Rend2D_A.get() : Idle2DRenderer.get(),
                                 !OutputSkip ? Rend2D_B.get() : Idle2DRenderer.get()};
    for (int e = 0; e < 2; e++)
    {
        Idle2DUnmaps[e] = GPU.VRAMUnmap2D[e];
        SkipCount.Idle2D[e] += want[e] == Idle2DRenderer.get() ? 1 : 0;
        Draw2D[e] = want[e];
    }
}

void VKRenderer::Restore2D()
{
    // Line 262: the sprites of the next frame's line 0 are drawn by the
    // engines themselves, whatever that frame turns out to be. An engine
    // that was idle this frame while one of its VRAM banks was taken off
    // its slots derives all its VRAM again (its tracking sets reset): mapped
    // back by now, its slots would look unchanged, but while the bank was
    // the 3D side's or the other engine's, their look at it cleared its
    // dirty marks, where the engine drawing every line would have seen the
    // mapping change. (Banks going between the LCDC and the texture slots,
    // as texture uploads do, are no business of the 2D engines.)
    for (int e = 0; e < 2; e++)
    {
        if (Draw2D[e] != Idle2DRenderer.get() || Idle2DUnmaps[e] == GPU.VRAMUnmap2D[e])
            continue;
        SkipCount.Rederive2D[e]++;
        if (e == 0)
        {
            GPU.VRAMDirty_ABG.Reset();
            GPU.VRAMDirty_AOBJ.Reset();
            GPU.VRAMDirty_ABGExtPal.Reset();
            GPU.VRAMDirty_AOBJExtPal.Reset();
        }
        else
        {
            GPU.VRAMDirty_BBG.Reset();
            GPU.VRAMDirty_BOBJ.Reset();
            GPU.VRAMDirty_BBGExtPal.Reset();
            GPU.VRAMDirty_BOBJExtPal.Reset();
        }
    }
    Draw2D[0] = Rend2D_A.get();
    Draw2D[1] = Rend2D_B.get();
}

VkSampler VKRenderer::GetSampler(VkSamplerAddressMode u, VkSamplerAddressMode v, bool intBorder, bool linear)
{
    u32 key = (u32)u | ((u32)v << 8) | ((intBorder ? 1u : 0u) << 16) | ((linear ? 1u : 0u) << 17);
    auto it = Samplers.find(key);
    if (it != Samplers.end())
        return it->second;

    // GL textures here have no mipmaps and nearest filtering everywhere
    // (linear: the 3D layer of a scene drawn at the lower scale, when asked for)
    VkSamplerCreateInfo info {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.magFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = u;
    info.addressModeV = v;
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.minLod = 0.f;
    info.maxLod = 0.f;
    // GL default border colour is (0,0,0,0)
    info.borderColor = intBorder ? VK_BORDER_COLOR_INT_TRANSPARENT_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;

    VkSampler sampler = VK_NULL_HANDLE;
    VkResult res = vkCreateSampler(Ctx.Device, &info, nullptr, &sampler);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "GPU_Vulkan: vkCreateSampler failed: %s\n", ResultString(res));
        return VK_NULL_HANDLE;
    }
    Samplers[key] = sampler;
    return sampler;
}

bool VKRenderer::Init()
{
    // (what the 2D side's set up reads)
    Catch(true);

    // the stream ring holds the vertex, uniform and upload data of the
    // submissions in flight: 2.5 MB at most in the benchmark scenes at 4x
    // (MELONDS_VK_MEMLOG=1 logs the high water mark and any wait for space)
    if (!Sched.Init(8 * 1024 * 1024))
        return false;
    Desc.Init(Ctx);

    // pipeline cache

    {
        std::vector<u8> data;
        if (!PipelineCachePath.empty())
        {
            FILE* f = fopen(PipelineCachePath.c_str(), "rb");
            if (f)
            {
                fseek(f, 0, SEEK_END);
                long len = ftell(f);
                fseek(f, 0, SEEK_SET);
                if (len > 0)
                {
                    data.resize(len);
                    if (fread(data.data(), 1, len, f) != (size_t)len)
                        data.clear();
                }
                fclose(f);
            }
        }

        VkPipelineCacheCreateInfo info {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        info.initialDataSize = data.size();
        info.pInitialData = data.empty() ? nullptr : data.data();
        VkResult res = vkCreatePipelineCache(Ctx.Device, &info, nullptr, &PipeCache);
        if (res != VK_SUCCESS && !data.empty())
        {
            // stale or foreign cache data: start from an empty cache
            info.initialDataSize = 0;
            info.pInitialData = nullptr;
            res = vkCreatePipelineCache(Ctx.Device, &info, nullptr, &PipeCache);
        }
        if (res != VK_SUCCESS)
        {
            Log(LogLevel::Warn, "GPU_Vulkan: no pipeline cache: %s\n", ResultString(res));
            PipeCache = VK_NULL_HANDLE;
        }
    }

    // compile shaders

    const ShaderBlob blobs[5] = {
        {kFinalPassVS_spv, sizeof(kFinalPassVS_spv)},
        {kFinalPassFS_spv, sizeof(kFinalPassFS_spv)},
        {kCaptureVS_spv, sizeof(kCaptureVS_spv)},
        {kCaptureFS_spv, sizeof(kCaptureFS_spv)},
        {kCaptureDownscaleVS_spv, sizeof(kCaptureDownscaleVS_spv)},   // the 0..1 rect (CaptureProgFS)
    };
    for (int i = 0; i < 5; i++)
    {
        Shaders[i] = CreateShaderModule(Ctx, blobs[i]);
        if (!Shaders[i])
            return false;
    }

    // descriptor set and pipeline layouts
    // set 0 = uniform buffers (FinalPassConfig, CaptureConfig), set 1 = textures in GL texture unit order

    const VkShaderStageFlags vsfs = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

    EmptySetLayout = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 0, 0);
    FPSetLayout0 = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, vsfs);
    FPSetLayout1 = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3, VK_SHADER_STAGE_FRAGMENT_BIT);
    CapSetLayout0 = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, vsfs);
    CapSetLayout1 = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2, VK_SHADER_STAGE_FRAGMENT_BIT);
    if (!EmptySetLayout || !FPSetLayout0 || !FPSetLayout1 || !CapSetLayout0 || !CapSetLayout1)
        return false;
    // the frontend's overlay boxes that show a picture (OverlayDraw::Pic)
    OverlayPicSetLayout = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);

    FPLayout = MakePipelineLayout(Ctx, FPSetLayout0, FPSetLayout1, 0, 0);
    CapLayout = MakePipelineLayout(Ctx, CapSetLayout0, CapSetLayout1, 0, 0);
    if (!FPLayout || !CapLayout)
        return false;

    // pipelines: no depth, stencil or blending, all colour channels written

    {
        PipelineDesc pd;
        pd.VS = Shaders[0];
        pd.FS = Shaders[1];
        pd.Layout = FPLayout;
        pd.VertexStride = 2 * sizeof(float);
        pd.Attrs = {{0, VK_FORMAT_R32G32_SFLOAT, 0}}; // position
        // oTopColor -> layer 0, oBottomColor -> layer 1
        pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
        pd.Blend = {BlendState{}, BlendState{}};
        FPPipeline = CreateGraphicsPipeline(Ctx, PipeCache, pd);
    }
    {
        PipelineDesc pd;
        pd.VS = Shaders[2];
        pd.FS = Shaders[3];
        pd.Layout = CapLayout;
        pd.VertexStride = 4 * sizeof(u16);
        pd.Attrs = {{0, VK_FORMAT_R16G16_SINT, 0},                  // position
                    {1, VK_FORMAT_R16G16_SINT, 2 * sizeof(u16)}};   // texcoord
        pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
        pd.Blend = {BlendState{}};
        CapPipeline = CreateGraphicsPipeline(Ctx, PipeCache, pd);
    }
    if (!FPPipeline || !CapPipeline)
        return false;

    // fused output: ubFusedLine, both engines' ubScanlineConfig;
    // resolve A/B, output A/B, 3D (repeat, border), capture 128/256, mosaic, aux final
    {
        const char* env = getenv("MELONDS_VK_FUSED");
        Fused = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DYNRES_FILTER");
        DynLinear = env && env[0] == '1';
        env = getenv("MELONDS_VK_DYNRES_PLANE");
        DynPlaneAllowed = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_CAPFUSED");
        CapFused = Fused && !(env && env[0] == '0');
        env = getenv("MELONDS_VK_FRAGCOORD");
        FusedFragCoord = env && env[0] == '1';
        env = getenv("MELONDS_VK_DEFER2D");
        Defer2D = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_BLANK");
        FusedBlank = Fused && !(env && env[0] == '0');
        env = getenv("MELONDS_VK_CAPSTRAIGHT");
        FusedCapStraight = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_DYNRES_CAPLIVE");
        if (env) CapLiveMode = atoi(env);
        // (testing: the frames in a row and the frames without a read)
        env = getenv("MELONDS_VK_CAPSTREAK");
        if (env) CapStreakFrames = (u32)atoi(env);
        env = getenv("MELONDS_VK_CAPQUIET");
        if (env) CapQuietFrames = (u32)atoi(env);
        env = getenv("MELONDS_VK_DYNRES_LOADSTEP");
        CapLoadQuiet = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_FUSEDKEEP");
        FusedKeep = Fused && !(env && env[0] == '0');
        KeepStats = getenv("MELONDS_VK_KEEPSTATS") != nullptr;
        env = getenv("MELONDS_VK_FUSED1X");
        Fused1x = Fused && !(env && env[0] == '0');
        env = getenv("MELONDS_VK_CAPPROG");
        CapProg = CapFused && !(env && env[0] == '0');
        env = getenv("MELONDS_VK_CAPEARLY");
        CapEarly = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_CAPAHEAD");
        CapAhead = !(env && env[0] == '0');
        env = getenv("MELONDS_VK_CHUNK");
        if (env)
            ChunkLines = std::clamp(atoi(env), 0, 192);
        env = getenv("MELONDS_VK_CHUNKSPLIT");
        ChunkSplit = env && env[0] == '1';

        if (Ctx.Props.limits.maxUniformBufferRange < 2 * 192 * 160)
        {
            Log(LogLevel::Warn, "GPU_Vulkan: maxUniformBufferRange too small for the fused output pass\n");
            Fused = false;
        }
    }
    {
        const ShaderBlob fblobs[2] = {
            {kFusedOutputVS_spv, sizeof(kFusedOutputVS_spv)},
            {kFusedOutputFS_spv, sizeof(kFusedOutputFS_spv)},
        };
        for (int i = 0; i < 2; i++)
        {
            FusedShaders[i] = CreateShaderModule(Ctx, fblobs[i]);
            if (!FusedShaders[i])
                return false;
        }
        FusedSetLayout0 = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
        FusedSetLayout1 = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 11, VK_SHADER_STAGE_FRAGMENT_BIT);
        if (!FusedSetLayout0 || !FusedSetLayout1)
            return false;
        // (the push block without the effect's values: MakeFusedFxPipelines())
        FusedLayout = MakePipelineLayout(Ctx, FusedSetLayout0, FusedSetLayout1, offsetof(FusedPush, FxGain), vsfs);
        if (!FusedLayout)
            return false;

        PipelineDesc pd;
        pd.VS = FusedShaders[0];
        pd.FS = FusedShaders[1];
        pd.Layout = FusedLayout;
        pd.VertexStride = 2 * sizeof(float);
        pd.Attrs = {{0, VK_FORMAT_R32G32_SFLOAT, 0}}; // position
        pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
        pd.Blend = {BlendState{}};
        const u32 fragcoord = FusedFragCoord ? 1 : 0;
        for (int path = 0; path < FusedNumPaths; path++)
        {
            pd.FSSpec = {(u32)path, 0, 3, fragcoord};
            FusedPipelines[path] = CreateGraphicsPipeline(Ctx, PipeCache, pd);
            if (!FusedPipelines[path])
                return false;
            if (FusedPathPerBright(path))
            {
                for (u32 bright = 0; bright < 3; bright++)
                {
                    pd.FSSpec = {(u32)path, 0, bright, fragcoord};
                    FusedBrightPipelines[path][bright] = CreateGraphicsPipeline(Ctx, PipeCache, pd);
                    if (!FusedBrightPipelines[path][bright])
                        return false;
                }
            }
            if (!Fused1x || !FusedPathUses1x(path))
                continue;
            pd.FSSpec = {(u32)path, 1, 3, 1};
            Fused1xPipelines[path] = CreateGraphicsPipeline(Ctx, PipeCache, pd);
            pd.FSSpec = {(u32)path, 2, 3, fragcoord};
            FusedFrom1xPipelines[path] = CreateGraphicsPipeline(Ctx, PipeCache, pd);
            if (!Fused1xPipelines[path] || !FusedFrom1xPipelines[path])
                return false;
        }
    }
    {
        // ubCaptureConfig, ubScanlineConfig; input A, input B,
        // resolve A, 3D (repeat, border), capture 128/256, mosaic, resolve
        // colour A, CaptureProgFS's program and transparent colour
        const ShaderBlob cblobs[2] = {
            {kCaptureVS_FA_spv, sizeof(kCaptureVS_FA_spv)},
            {kCaptureFS_FA_spv, sizeof(kCaptureFS_FA_spv)},
        };
        for (int i = 0; i < 2; i++)
        {
            CapFusedShaders[i] = CreateShaderModule(Ctx, cblobs[i]);
            if (!CapFusedShaders[i])
                return false;
        }
        CapFusedSetLayout0 = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2, vsfs);
        CapFusedSetLayout1 = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 11, VK_SHADER_STAGE_FRAGMENT_BIT);
        if (!CapFusedSetLayout0 || !CapFusedSetLayout1)
            return false;
        // the run's sFusedSrc and its lines' BG0 offset, mosaic enable and size
        CapFusedLayout = MakePipelineLayout(Ctx, CapFusedSetLayout0, CapFusedSetLayout1, 12 * sizeof(s32),
                                            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
        if (!CapFusedLayout)
            return false;

        PipelineDesc pd;
        pd.VS = CapFusedShaders[0];
        pd.FS = CapFusedShaders[1];
        pd.Layout = CapFusedLayout;
        pd.VertexStride = 4 * sizeof(u16);
        pd.Attrs = {{0, VK_FORMAT_R16G16_SINT, 0},                  // position
                    {1, VK_FORMAT_R16G16_SINT, 2 * sizeof(u16)}};   // texcoord
        pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
        pd.Blend = {BlendState{}};
        for (int k = 0; k < 4; k++)
        {
            pd.FSSpec = {(u32)k};
            CapFusedPipelines[k] = CreateGraphicsPipeline(Ctx, PipeCache, pd);
            if (!CapFusedPipelines[k])
                return false;
        }
    }
    if (CapProg)
    {
        // engine A's resolve image in, the two RGBA16F images out
        CapProgShader = CreateShaderModule(Ctx, {kCaptureProgFS_spv, sizeof(kCaptureProgFS_spv)});
        CapProgSetLayout = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
        if (!CapProgShader || !CapProgSetLayout)
            return false;
        CapProgLayout = MakePipelineLayout(Ctx, EmptySetLayout, CapProgSetLayout, 0, 0);
        if (!CapProgLayout)
            return false;
        PipelineDesc pd;
        pd.VS = Shaders[4];
        pd.FS = CapProgShader;
        pd.Layout = CapProgLayout;
        pd.VertexStride = 2 * sizeof(float);
        pd.Attrs = {{0, VK_FORMAT_R32G32_SFLOAT, 0}}; // position
        pd.ColorFormats = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT};
        pd.Blend = {BlendState{}, BlendState{}};
        CapProgPipeline = CreateGraphicsPipeline(Ctx, PipeCache, pd);
        if (!CapProgPipeline)
            return false;
        for (Image* img : {&CapProgTex, &CapTransTex, &CapProgTexAlt, &CapTransTexAlt})
        {
            ImageDesc desc;
            desc.Format = VK_FORMAT_R16G16B16A16_SFLOAT;
            desc.Width = 256;
            desc.Height = 192;
            desc.Layers = 1;
            // (copied for a capture layer kept from a lower scale frame, see CapKeep)
            desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            if (!Sched.CreateImage(*img, desc))
                return false;
            ClearImageLayers(*img, 0, 0, 0, 0);
        }
    }

    {
        // the input attachment read needs the rasterization order guarantee
        const char* env = getenv("MELONDS_VK_CAPSELF");
        CapSelf = !(env && env[0] == '0') && Ctx.HasRasterOrderColor;
        if (CapSelf && !InitCapSelf())
            return false;
    }

    // vertex buffers

    const float rectvertices[2*2*3] = {
            0, 1,   1, 0,   1, 1,
            0, 1,   0, 0,   1, 0
    };

    float vertices[12][2];
#define SETVERTEX(i, x, y) \
    vertices[i][0] = x; \
    vertices[i][1] = y;

    SETVERTEX(0, -1, 1);
    SETVERTEX(1, 1, -1);
    SETVERTEX(2, 1, 1);
    SETVERTEX(3, -1, 1);
    SETVERTEX(4, -1, -1);
    SETVERTEX(5, 1, -1);

#undef SETVERTEX

    // rect vertices then final pass vertex data (2x position), only the 6 used vertices
    if (!Sched.CreateBuffer(StaticVtxBuf, FPVtxOffset + 6 * 2 * sizeof(float),
                            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true))
        return false;
    memcpy(StaticVtxBuf.Map + RectVtxOffset, rectvertices, sizeof(rectvertices));
    memcpy(StaticVtxBuf.Map + FPVtxOffset, &vertices[0], 6 * 2 * sizeof(float));

    // capture vertex data is streamed per draw

    // textures

    {
        // DS BGR555 in A1R5G5B5: the DS red bits land in the Vulkan blue channel, swap them back in the view
        ImageDesc desc;
        desc.Format = VK_FORMAT_A1R5G5B5_UNORM_PACK16;
        desc.Width = 256;
        desc.Height = 256;
        desc.Layers = 2;
        desc.Array = true;
        desc.Usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        desc.Swizzle = {VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_A};
        if (!Sched.CreateImage(AuxInputTex, desc))
            return false;

        // defined contents (GL drivers hand out zeroed storage)
        Sched.Upload(AuxInputTex, 0, 0, 0, 256, 256, AuxInputBuffer[0], 2);
        Sched.Upload(AuxInputTex, 1, 0, 0, 256, 192, AuxInputBuffer[1], 2);

        // the fused output pass's per line snapshot of it, same format
        if (!Sched.CreateImage(FusedAux1xTex, desc))
            return false;
        Sched.Upload(FusedAux1xTex, 0, 0, 0, 256, 256, AuxInputBuffer[0], 2);
        Sched.Upload(FusedAux1xTex, 1, 0, 0, 256, 192, AuxInputBuffer[1], 2);
    }
    if (Fused1x)
    {
        // both screens' DS resolution final colours, written every frame
        // before it is read
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Width = 256;
        desc.Height = 384;
        desc.Layers = 1;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!Sched.CreateImage(Final1xTex, desc))
            return false;
        ClearImageLayers(Final1xTex, 0, 0, 0, 0);
    }
    if (Fused)
    {
        // the frontend's effect factors (SetOutputFx()), 1 until it sets some
        ImageDesc desc;
        desc.Format = VK_FORMAT_R16G16B16A16_SFLOAT;
        desc.Width = FxTileSize;
        desc.Height = FxTileSize;
        desc.Layers = FxTileLayers;
        desc.Array = true;
        desc.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!Sched.CreateImage(FxTileTex, desc))
            return false;
        desc.Format = VK_FORMAT_R16_SFLOAT;
        if (!Sched.CreateImage(FxTileTex1, desc))
            return false;
        std::vector<u16> one((size_t)FxTileSize * FxTileSize * 4, FxHalf(1.0f));
        for (int l = 0; l < FxTileLayers; l++)
        {
            Sched.Upload(FxTileTex, (u32)l, 0, 0, FxTileSize, FxTileSize, one.data(), 8);
            Sched.Upload(FxTileTex1, (u32)l, 0, 0, FxTileSize, FxTileSize, one.data(), 2);
        }
    }
    for (CaptureCopy& c : CapCopies)
    {
        if (!Sched.CreateBuffer(c.Buf, 256 * 256 * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true))
            return false;
    }
    for (int big = 0; big < 2; big++)
    {
        Image& img = big ? Capture1x256Tex : Capture1x128Tex;
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Width = big ? 256 : 128;
        desc.Height = desc.Width;
        desc.Layers = big ? 4 : 16;
        desc.Array = true;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        desc.LayerViews = true;
        desc.General = true;
        if (!Sched.CreateImage(img, desc))
            return false;
        ClearImageLayers(img, 0, 0, 0, 0);
    }
    if (CapSelf)
    {
        for (u32 i = 0; i < 4 && i < Capture1x256Tex.LayerViews.size(); i++)
        {
            VkFramebufferCreateInfo fi {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fi.renderPass = CapSelfPass;
            fi.attachmentCount = 1;
            fi.pAttachments = &Capture1x256Tex.LayerViews[i];
            fi.width = 256;
            fi.height = 256;
            fi.layers = 1;
            if (vkCreateFramebuffer(Ctx.Device, &fi, nullptr, &CapSelfFB1x[i]) != VK_SUCCESS)
                CapSelfFB1x[i] = VK_NULL_HANDLE;
        }
    }

    auto rend2DA = static_cast<VKRenderer2D*>(Rend2D_A.get());
    if (!rend2DA->InitShaders()) return false;
    auto rend2DB = static_cast<VKRenderer2D*>(Rend2D_B.get());
    if (!rend2DB->InitShaders(*rend2DA)) return false;

    if (!Rend2D_A->Init()) return false;
    if (!Rend2D_B->Init()) return false;
    if (!Rend3D->Init()) return false;

    // the exact read stands on the fused capture with the DS resolution
    // programs: without them a capture frame is at the full scale as before
    if (CapLiveMode == 3 && (!(Fused && CapFused && CapProg) || getenv("MELONDS_VK_2DFULL")))
        CapLiveMode = 0;
    CapExact = CapLiveMode == 3;
    if (const char* e = getenv("MELONDS_VK_CAPEAGER"))
        CapEagerEvery = (u32)atoi(e);
    CapTestReads = getenv("MELONDS_VK_CAPREADEVERY") != nullptr;
    static_cast<VKRenderer3D*>(Rend3D.get())->WantKeptScenes(CapExact);
    static_cast<VKRenderer3D*>(Rend3D.get())->WantFullPictures(CapExact && CapAhead);

    // the 2D thread (MELONDS_VK_2DTHREAD=0: none)
    {
        const char* e = getenv("MELONDS_VK_2DTHREAD");
        Draw2DOn = !(e && e[0] == '0');
        if ((e = getenv("MELONDS_VK_2DWAKE")))
            Draw2DWakeEvery = std::clamp(atoi(e), 0, 192);
        Draw2DStats = getenv("MELONDS_VK_2DSTATS") && (getenv("MELONDS_VK_2DSTATS")[0] == '1' || getenv("MELONDS_VK_2DSTATS")[0] == '2');
        // (=2: also a line per frame, its waits)
        Draw2DFrameLog = Draw2DStats && getenv("MELONDS_VK_2DSTATS")[0] == '2';
        if ((e = getenv("MELONDS_VK_2DHELP")))
            Draw2DHelp = std::clamp(atoi(e), 0, 192);
        if ((e = getenv("MELONDS_VK_2DWAKETAIL")))
            Draw2DWakeTail = std::clamp(atoi(e), 0, 192);
        if ((e = getenv("MELONDS_VK_2DSPIN")))
            Draw2DSpinUs = std::clamp(atoi(e), 0, 100000);
        if (Draw2DOn && !Draw2DThread.joinable())
        {
            Ring.reset(new u8[kRingSize]);
            Draw2DQuit.store(false);
            Draw2DThread = std::thread([this] { Draw2DMain(); });
        }
        Log(LogLevel::Info, "Vulkan: 2D thread %s\n", Draw2DOn ? "on" : "off");
    }

    return true;
}

VKRenderer::~VKRenderer()
{
    if (Draw2DThread.joinable())
    {
        WaitDraw2D(Why2D_Other);
        Draw2DQuit.store(true, std::memory_order_seq_cst);
        WakeDraw2D(true);
        Draw2DThread.join();
    }
    Drop3D();
    Sched.WaitIdle();

    // the 2D/3D renderers use our scheduler and caches: tear them down first
    if (Rend2D_A)
    {
        auto rend2D = static_cast<VKRenderer2D*>(Rend2D_A.get());
        rend2D->DeleteShaders();
    }
    Rend3D.reset();
    Rend2D_B.reset();
    Rend2D_A.reset();

    DestroyScaledImages();
    Sched.DestroyImage(AuxInputTex);
    Sched.DestroyImage(FusedAux1xTex);
    Sched.DestroyImage(Final1xTex);
    Sched.DestroyImage(FxTileTex);
    Sched.DestroyImage(FxTileTex1);
    for (OverlayPicture& p : OverlayPics)
        if (p.Img)
            Sched.DestroyImage(p.Img);
    Sched.DestroyImage(CapProgTex);
    Sched.DestroyImage(CapTransTex);
    Sched.DestroyImage(CapProgTexAlt);
    Sched.DestroyImage(CapTransTexAlt);
    for (CapKept& k : CapKeep)
    {
        Sched.DestroyImage(k.Prog);
        Sched.DestroyImage(k.Trans);
    }
    Sched.DestroyImage(Capture1x256Tex);
    Sched.DestroyImage(Capture1x128Tex);
    for (CaptureCopy& c : CapCopies)
        Sched.DestroyBuffer(c.Buf);
    Sched.DestroyBuffer(StaticVtxBuf);

    delete[] AuxInputBuffer[0];
    delete[] AuxInputBuffer[1];

    // flushes the deferred destructions
    Sched.WaitIdle();

    VkDevice dev = Ctx.Device;
    if (dev)
    {
        VkPipeline pipes[7] = {FPPipeline, CapPipeline, CapProgPipeline,
                               CapFusedPipelines[0], CapFusedPipelines[1], CapFusedPipelines[2], CapFusedPipelines[3]};
        for (VkPipeline p : pipes)
            if (p) vkDestroyPipeline(dev, p, nullptr);
        for (auto& pp : FusedBrightPipelines)
            for (VkPipeline p : pp)
                if (p) vkDestroyPipeline(dev, p, nullptr);
        for (VkPipeline p : FusedPipelines)
            if (p) vkDestroyPipeline(dev, p, nullptr);
        for (VkPipeline p : Fused1xPipelines)
            if (p) vkDestroyPipeline(dev, p, nullptr);
        for (VkPipeline p : CapFusedSelfPipelines)
            if (p) vkDestroyPipeline(dev, p, nullptr);
        if (CapSelfPipeline) vkDestroyPipeline(dev, CapSelfPipeline, nullptr);
        for (VkFramebuffer fb : CapSelfFB1x)
            if (fb) vkDestroyFramebuffer(dev, fb, nullptr);
        if (CapSelfLayout) vkDestroyPipelineLayout(dev, CapSelfLayout, nullptr);
        if (CapFusedSelfLayout) vkDestroyPipelineLayout(dev, CapFusedSelfLayout, nullptr);
        if (CapSelfSetLayout2) vkDestroyDescriptorSetLayout(dev, CapSelfSetLayout2, nullptr);
        for (VkShaderModule m : CapSelfShaders)
            if (m) vkDestroyShaderModule(dev, m, nullptr);
        if (CapSelfPass) vkDestroyRenderPass(dev, CapSelfPass, nullptr);
        for (VkPipeline p : FusedFrom1xPipelines)
            if (p) vkDestroyPipeline(dev, p, nullptr);
        for (int m = 0; m < kFxKinds; m++)
        {
            for (VkPipeline p : FusedFxPipelines[m])
                if (p) vkDestroyPipeline(dev, p, nullptr);
            for (auto& pp : FusedFxBrightPipelines[m])
                for (VkPipeline p : pp)
                    if (p) vkDestroyPipeline(dev, p, nullptr);
            for (VkPipeline p : FusedFxFrom1xPipelines[m])
                if (p) vkDestroyPipeline(dev, p, nullptr);
        }

        VkPipelineLayout layouts[6] = {FPLayout, CapLayout, FusedLayout, FusedFxLayout, CapFusedLayout, CapProgLayout};
        for (VkPipelineLayout l : layouts)
            if (l) vkDestroyPipelineLayout(dev, l, nullptr);
        if (FusedFxSetLayout1) vkDestroyDescriptorSetLayout(dev, FusedFxSetLayout1, nullptr);
        if (FusedFxShader) vkDestroyShaderModule(dev, FusedFxShader, nullptr);

        VkDescriptorSetLayout setlayouts[11] = {EmptySetLayout, FPSetLayout0, FPSetLayout1,
                                                CapSetLayout0, CapSetLayout1,
                                                FusedSetLayout0, FusedSetLayout1,
                                                CapFusedSetLayout0, CapFusedSetLayout1, CapProgSetLayout,
                                                OverlayPicSetLayout};
        for (VkDescriptorSetLayout l : setlayouts)
            if (l) vkDestroyDescriptorSetLayout(dev, l, nullptr);

        for (VkShaderModule m : Shaders)
            if (m) vkDestroyShaderModule(dev, m, nullptr);
        for (VkShaderModule m : FusedShaders)
            if (m) vkDestroyShaderModule(dev, m, nullptr);
        for (VkShaderModule m : CapFusedShaders)
            if (m) vkDestroyShaderModule(dev, m, nullptr);
        if (CapProgShader) vkDestroyShaderModule(dev, CapProgShader, nullptr);

        for (auto& it : Samplers)
            vkDestroySampler(dev, it.second, nullptr);
        Samplers.clear();

        SavePipelineCache();
        if (PipeCache)
            vkDestroyPipelineCache(dev, PipeCache, nullptr);
        PipeCache = VK_NULL_HANDLE;
    }

    Desc.Shutdown();
    Sched.Shutdown();
}

void VKRenderer::SavePipelineCache()
{
    if (PipelineCachePath.empty() || !PipeCache)
        return;

    size_t size = 0;
    if (vkGetPipelineCacheData(Ctx.Device, PipeCache, &size, nullptr) != VK_SUCCESS || size == 0)
        return;

    std::vector<u8> data(size);
    if (vkGetPipelineCacheData(Ctx.Device, PipeCache, &size, data.data()) != VK_SUCCESS)
        return;

    // write to a temporary file then rename, so a crash never leaves a torn cache
    std::string tmp = PipelineCachePath + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f)
        return;
    bool ok = fwrite(data.data(), 1, size, f) == size;
    ok = (fclose(f) == 0) && ok;
    if (ok)
        rename(tmp.c_str(), PipelineCachePath.c_str());
    else
        remove(tmp.c_str());
}

void VKRenderer::Join3D()
{
    if (Rend3D)
        static_cast<VKRenderer3D*>(Rend3D.get())->JoinSched();
}

void VKRenderer::Drop3D()
{
    if (Rend3D)
        static_cast<VKRenderer3D*>(Rend3D.get())->DropSpeculation();
}

void VKRenderer::Reset()
{
    // (the console's display state was reset or loaded: the copy takes all of it)
    Catch(true);
    Drop3D();
    ForgetFusedTargets();
    memset(&FinalPassConfig, 0, sizeof(FinalPassConfig));
    FusedTo = 0;
    FusedRecompose = false;
    memset(&CaptureConfig, 0, sizeof(CaptureConfig));

    AuxUsageMask = 0;

    DispCntA = 0;
    DispCntB = 0;
    MasterBrightnessA = 0;
    MasterBrightnessB = 0;
    CaptureCnt = 0;

    NeedPartialRender = false;
    LastLine = 0;
    LastCapLine = 0;
    CaptureFrameKey = -1;
    Aux0VRAMCap = -1;
    // (the capture layers' bytes come from the state or are drawn anew)
    CapStreak = CapQuiet = 0;
    CapReadSinceReset = false;
    CapLowBarred = false;
    memset(CapLayerLow, 0, sizeof(CapLayerLow));
    memset(CapLayerAhead, 0, sizeof(CapLayerAhead));
    DropAllCapKept();
    CapFormStreak = 0;
    CapFrameCalls = 0;
    CapFrameLazy = true;
    memset(CapRowOpaque, 0, sizeof(CapRowOpaque));

    Rend2D_A->Reset();
    Rend2D_B->Reset();
    Rend3D->Reset();
    Restore2D();
}

void VKRenderer::Stop()
{
    Catch();
    Drop3D();
    // TODO clear buffers
    // TODO: do we even need this anymore?
}

void VKRenderer::PreSavestate()
{
    Catch();
    Drop3D();
}

void VKRenderer::PostSavestate()
{
    Catch(true);
    Reset();

    auto rend2D = static_cast<VKRenderer2D*>(Rend2D_A.get());
    rend2D->PostSavestate();
    rend2D = static_cast<VKRenderer2D*>(Rend2D_B.get());
    rend2D->PostSavestate();
}


void VKRenderer::SetRenderSettings(RendererSettings& settings)
{
    Catch();
    Drop3D();
    // (capture layers kept from lower scale frames: made exact while the
    // scenes they came from can still be drawn)
    if (CapKeptCount)
        SettleAllLow(Settle_Aged);
    // a scale whose images cannot all be made goes down a scale at a time
    // (the scale in use is written back to the settings)
    int scale = std::max(settings.ScaleFactor, 1);
    for (;;)
    {
        SetScaleFactor(scale);

        auto rend2d = static_cast<VKRenderer2D*>(Rend2D_A.get());
        rend2d->SetScaleFactor(scale);

        rend2d = static_cast<VKRenderer2D*>(Rend2D_B.get());
        rend2d->SetScaleFactor(scale);

        auto rend3d = static_cast<VKRenderer3D*>(Rend3D.get());
        rend3d->SetRenderSettings(scale, settings.BetterPolygons);

        const bool made = FPOutputTex[0] && FPOutputTex[1] && CaptureVRAMTex && CaptureOutput256Tex && CaptureOutput128Tex &&
                          (!Fused || FusedAuxTex) && OutputTex2D[0] && *OutputTex2D[0] && OutputTex2D[1] && *OutputTex2D[1] &&
                          rend3d->ScaledImagesMade();
        if (made || scale <= 1)
            break;
        Log(LogLevel::Error, "GPU_Vulkan: the images of scale %d could not all be made, scale %d instead\n", scale, scale - 1);
        scale--;
    }
    settings.ScaleFactor = scale;

    WarmUpPasses();
}

void VKRenderer::SetSceneScale(int scale)
{
    static_cast<VKRenderer3D*>(Rend3D.get())->SetHeldScale(scale);
}

u64 VKRenderer::CutDowns() const
{
    return static_cast<const VKRenderer3D*>(Rend3D.get())->CutDowns();
}

s64 VKRenderer::CutPredictedUs() const
{
    return static_cast<const VKRenderer3D*>(Rend3D.get())->CutPredictedUs();
}

int VKRenderer::HeldSceneScale() const
{
    return static_cast<const VKRenderer3D*>(Rend3D.get())->HeldSceneScale();
}

// The driver sets up every combination of attachment formats the first time
// a pass renders to it (on the Mali-G52 10 to 20 ms of CPU inside
// vkCmdBeginRendering for each, and a slower first GPU pass), which all fell
// into the first frame of a game: 50 ms on the render worker before its
// first output. Every combination the renderer draws with is begun and ended
// here, over the whole target with its contents loaded and stored back (the
// driver's setup also depends on the render area), before the first frame. Images that are created once the game needs them (the BG
// layer textures, the capture images, the W-buffer depth) use the
// combinations the fixed images have.
// The driver also builds the clear of each attachment set the first time
// vkCmdClearAttachments runs on it (10 to 12 ms on the worker for the OBJ
// pass's two colour layers and depth, in the first frame): every warm pass
// clears all its attachments, to what the images hold before the first
// frame anyway (the colour the init clears gave them, or undefined contents).
void VKRenderer::WarmUpPass(const char* name, Vulkan::Image* c0, u32 layer0, Vulkan::Image* c1, u32 layer1, Vulkan::Image* depth,
                            float alpha)
{
    if (!c0 || !*c0 || (c1 && !*c1) || (depth && !*depth))
        return;
    Vulkan::WarmPassesRun.fetch_add(1, std::memory_order_relaxed);
    Vulkan::PassDesc pass;
    pass.Name = name;
    pass.Color[0] = c0;
    pass.ColorLayer[0] = layer0;
    pass.Color[1] = c1;
    pass.ColorLayer[1] = layer1;
    pass.NumColor = c1 ? 2 : 1;
    pass.Depth = depth;
    pass.Area = {{0, 0}, {c0->Width, c0->Height}};
    // The driver builds the code that begins a pass for every load operation
    // of an attachment set on its own: the passes of a frame begin these
    // sets with their contents loaded, discarded (a clear draw follows) or
    // cleared by the load operation, and each first use of one costs 30 to
    // 70 ms on the render worker (the first whole W-buffer scene of a
    // Pokemon battle). The two other forms are begun here first, the
    // discarding one before the clearing one, which leaves every texel at
    // the clear values; the loading pass below then clears as before, so the
    // images end up as without them. Only while the startup warm-up runs:
    // a set first made during the game (the lower scale's W-buffer depth of
    // a game the last run did not record) would pay the compiles at once
    // for forms it may never use. MELONDS_VK_WARMLOADOPS=0: only the
    // loading pass.
    static const bool warmLoadOps = []
    {
        const char* v = getenv("MELONDS_VK_WARMLOADOPS");
        return !(v && v[0] == '0');
    }();
    if (warmLoadOps && WarmingAhead && alpha >= 0.0f)
    {
        Vulkan::PassDesc other = pass;
        other.LoadDiscard = true;
        Sched.BeginPass(other);
        Sched.EndPass();
        other.LoadDiscard = false;
        other.Clear = true;
        for (int i = 0; i < other.NumColor; i++)
            other.ClearValue[i].color = {{0.0f, 0.0f, 0.0f, alpha}};
        other.ClearValue[2].depthStencil = {1.0f, 0};
        Sched.BeginPass(other);
        Sched.EndPass();
    }
    Sched.BeginPass(pass);
    if (alpha >= 0.0f)
    {
        VkClearAttachment clr[3] {};
        u32 n = 0;
        for (int i = 0; i < pass.NumColor; i++)
        {
            clr[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            clr[n].colorAttachment = (u32)i;
            clr[n].clearValue.color = {{0.0f, 0.0f, 0.0f, alpha}};
            n++;
        }
        if (depth)
        {
            clr[n].aspectMask = depth->Aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
            clr[n].clearValue.depthStencil = {1.0f, 0};
            n++;
        }
        VkClearRect rect {pass.Area, 0, 1};
        Sched.Rec().ClearAttachments(n, clr, 1, &rect);
    }
    Sched.EndPass();
}

// A game's first frame creates the images only it needs (the capture image,
// 16 MB at 4x; the BG layer textures of the sizes it uses; the W-buffer
// depth) and the 3D pipeline variants of its first scene. Each new image
// costs the GPU its first touch (on the RG DS 20 to 30 ms for the capture
// image and the BG textures of Pokemon White 2, 37 ms for Golden Sun's,
// in one command buffer the first frame's commands then queue behind), and
// each pipeline variant drains the render worker (GetRenderPipeline()):
// the first second of every run ran at 45 to 50 fps. The frontend records
// what the last run of the game created and hands it back at startup: the
// same memory the game is going to use anyway is created and cleared
// while the cartridge loads, the GPU idle then, and the pipelines are
// created before the worker has anything to drain.
std::string VKRenderer::WarmRecord()
{
    std::string out;
    if (CaptureFull[0]) out += "capture 128\n";
    if (CaptureFull[1]) out += "capture 256\n";
    static_cast<VKRenderer2D*>(Rend2D_A.get())->WarmRecord(out, 'A');
    static_cast<VKRenderer2D*>(Rend2D_B.get())->WarmRecord(out, 'B');
    static_cast<VKRenderer3D*>(Rend3D.get())->WarmRecord(out);
    return out;
}

void VKRenderer::WarmFromRecord(const std::string& rec)
{
    if (!ScaleFactor || rec.empty())
        return;
    auto rend3d = static_cast<VKRenderer3D*>(Rend3D.get());
    int images = 0, pipelines = 0;
    WarmingAhead = true;
    size_t pos = 0;
    while (pos < rec.size())
    {
        size_t nl = rec.find('\n', pos);
        if (nl == std::string::npos) nl = rec.size();
        const std::string line = rec.substr(pos, nl - pos);
        pos = nl + 1;
        unsigned v = 0, alt = 0;
        char engine = 0;
        if (sscanf(line.c_str(), "capture %u", &v) == 1 && (v == 128 || v == 256))
        {
            const bool big = v == 256;
            if (!CaptureFull[big])
            {
                EnsureCaptureImage(big);
                images++;
            }
        }
        else if (sscanf(line.c_str(), "bg %c %u", &engine, &v) == 2 && (engine == 'A' || engine == 'B'))
        {
            auto rend2d = static_cast<VKRenderer2D*>((engine == 'A' ? Rend2D_A : Rend2D_B).get());
            images += rend2d->WarmBGSlot((int)v) ? 1 : 0;
        }
        else if (sscanf(line.c_str(), "bgalt %c %u %u", &engine, &v, &alt) == 3 && (engine == 'A' || engine == 'B'))
        {
            auto rend2d = static_cast<VKRenderer2D*>((engine == 'A' ? Rend2D_A : Rend2D_B).get());
            images += rend2d->WarmBGAlt((int)v, (int)alt) ? 1 : 0;
        }
        else if (line == "wdepth")
            images += rend3d->EnsureWDepth(true) ? 1 : 0;
        else if (sscanf(line.c_str(), "pipe3d %x", &v) == 1)
            pipelines += rend3d->WarmPipeline(v) ? 1 : 0;
        else
        {
            int scale = 0;
            long long perfill = 0, outus = 0;
            if (sscanf(line.c_str(), "dynfill %d %lld %lld", &scale, &perfill, &outus) == 3 && scale > 0 &&
                perfill > 0 && outus > 0 && perfill < 1000000000LL && outus < 1000000LL)
                rend3d->SeedDynFill(scale, perfill, outus);
        }
    }
    WarmingAhead = false;
    // the clears (the GPU's first touch of the new images) go out now
    Sched.Submit();
    Log(LogLevel::Info, "GPU_Vulkan: %d images and %d pipelines of the last run created ahead\n", images, pipelines);
}

void VKRenderer::WarmUpPasses()
{
    if (!ScaleFactor)
        return;
    WarmingAhead = true;
    WarmUpPass("warm-fused", &FPOutputTex[0], 0, nullptr, 0, nullptr, 1.0f);
    WarmUpPass("warm-fused-1x", &Final1xTex, 0, nullptr, 0, nullptr);
    WarmUpPass("warm-capture", &CaptureOutput256Tex, 0, nullptr, 0, nullptr);
    WarmUpPass("warm-capture-prog", &CapProgTex, 0, &CapTransTex, 0, nullptr);
    WarmUpPass("warm-capture-prog", &CapProgTexAlt, 0, &CapTransTexAlt, 0, nullptr);
    WarmUpPass("warm-aux", &FusedAuxTex, 0, nullptr, 0, nullptr, 1.0f);
    static_cast<VKRenderer2D*>(Rend2D_A.get())->WarmUpPasses();
    static_cast<VKRenderer2D*>(Rend2D_B.get())->WarmUpPasses();
    static_cast<VKRenderer3D*>(Rend3D.get())->WarmUpPasses();
    WarmingAhead = false;
    Sched.Submit();
    Sched.WaitIdle();
}


bool VKRenderer::InitCapSelf()
{
    // one RGBA8 attachment, loaded and stored, read by the fragment shader
    // as input attachment 0; the capture layers live in the GENERAL layout
    VkAttachmentDescription att {};
    att.format = VK_FORMAT_R8G8B8A8_UNORM;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_GENERAL;
    att.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkAttachmentReference ref {0, VK_IMAGE_LAYOUT_GENERAL};
    VkSubpassDescription sub {};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.inputAttachmentCount = 1;
    sub.pInputAttachments = &ref;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    sub.flags = VK_SUBPASS_DESCRIPTION_RASTERIZATION_ORDER_ATTACHMENT_COLOR_ACCESS_BIT_EXT;
    VkRenderPassCreateInfo rpi {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpi.attachmentCount = 1;
    rpi.pAttachments = &att;
    rpi.subpassCount = 1;
    rpi.pSubpasses = &sub;
    if (vkCreateRenderPass(Ctx.Device, &rpi, nullptr, &CapSelfPass) != VK_SUCCESS)
    {
        CapSelfPass = VK_NULL_HANDLE;
        Log(LogLevel::Error, "GPU_Vulkan: vkCreateRenderPass failed\n");
        return false;
    }

    const ShaderBlob blobs[2] = {
        {kCaptureFS_SB_spv, sizeof(kCaptureFS_SB_spv)},
        {kCaptureFS_FA_SB_spv, sizeof(kCaptureFS_FA_SB_spv)},
    };
    for (int i = 0; i < 2; i++)
    {
        CapSelfShaders[i] = CreateShaderModule(Ctx, blobs[i]);
        if (!CapSelfShaders[i])
            return false;
    }

    CapSelfSetLayout2 = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    if (!CapSelfSetLayout2)
        return false;
    // the capture layouts plus set 2, the input attachment
    auto layout3 = [&](VkDescriptorSetLayout s0, VkDescriptorSetLayout s1, u32 pushSize) -> VkPipelineLayout
    {
        VkDescriptorSetLayout sets[3] = {s0, s1, CapSelfSetLayout2};
        VkPushConstantRange range {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, pushSize};
        VkPipelineLayoutCreateInfo info {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        info.setLayoutCount = 3;
        info.pSetLayouts = sets;
        info.pushConstantRangeCount = pushSize ? 1 : 0;
        info.pPushConstantRanges = pushSize ? &range : nullptr;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        if (vkCreatePipelineLayout(Ctx.Device, &info, nullptr, &layout) != VK_SUCCESS)
            return VK_NULL_HANDLE;
        return layout;
    };
    CapSelfLayout = layout3(CapSetLayout0, CapSetLayout1, 0);
    CapFusedSelfLayout = layout3(CapFusedSetLayout0, CapFusedSetLayout1, 12 * sizeof(s32));
    if (!CapSelfLayout || !CapFusedSelfLayout)
        return false;

    PipelineDesc pd;
    pd.VS = Shaders[2];
    pd.FS = CapSelfShaders[0];
    pd.Layout = CapSelfLayout;
    pd.VertexStride = 4 * sizeof(u16);
    pd.Attrs = {{0, VK_FORMAT_R16G16_SINT, 0},                  // position
                {1, VK_FORMAT_R16G16_SINT, 2 * sizeof(u16)}};   // texcoord
    pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
    pd.Blend = {BlendState{}};
    pd.RenderPass = CapSelfPass;
    CapSelfPipeline = CreateGraphicsPipeline(Ctx, PipeCache, pd);
    if (!CapSelfPipeline)
        return false;
    pd.VS = CapFusedShaders[0];
    pd.FS = CapSelfShaders[1];
    pd.Layout = CapFusedSelfLayout;
    for (int k = 0; k < 4; k++)
    {
        pd.FSSpec = {(u32)k};
        CapFusedSelfPipelines[k] = CreateGraphicsPipeline(Ctx, PipeCache, pd);
        if (!CapFusedSelfPipelines[k])
            return false;
    }
    return true;
}

// big: CaptureOutput256Tex, else CaptureOutput128Tex; full: its real size,
// else the 1x1 stand-in. The image must not exist (DestroyScaledImages(),
// or destroyed by EnsureCaptureImage())
bool VKRenderer::CreateCaptureImage(bool big, bool full)
{
    Image& img = big ? CaptureOutput256Tex : CaptureOutput128Tex;
    ImageDesc desc;
    desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
    desc.Width = full ? (big ? 256 : 128) * ScaleFactor : 1;
    desc.Height = desc.Width;
    desc.Layers = full ? (big ? 4 : 16) : 1;
    desc.Array = true;
    desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    desc.LayerViews = full;
    desc.General = true;
    if (!Sched.CreateImage(img, desc))
        return false;

    if (big && full && CapSelf)
    {
        for (u32 i = 0; i < 4 && i < img.LayerViews.size(); i++)
        {
            VkFramebufferCreateInfo fi {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fi.renderPass = CapSelfPass;
            fi.attachmentCount = 1;
            fi.pAttachments = &img.LayerViews[i];
            fi.width = img.Width;
            fi.height = img.Height;
            fi.layers = 1;
            if (vkCreateFramebuffer(Ctx.Device, &fi, nullptr, &CapSelfFB[i]) != VK_SUCCESS)
                CapSelfFB[i] = VK_NULL_HANDLE;
        }
    }
    return true;
}

// called before anything writes a capture image: when a capture starts
// (AllocCapture(), before VRAM blocks are marked as holding it, so nothing
// reads a capture image before this) and when one is drawn
void VKRenderer::EnsureCaptureImage(bool big)
{
    if (CaptureFull[big] || !ScaleFactor)
        return;
    Image& img = big ? CaptureOutput256Tex : CaptureOutput128Tex;
    if (!img)
        return;

    // the stand-in goes, with every cached set that uses it
    Desc.Forget(img.View);
    Sched.DestroyImage(img);
    if (!CreateCaptureImage(big, true))
    {
        Log(LogLevel::Error, "GPU_Vulkan: could not create the %s capture image\n", big ? "256" : "128");
        CreateCaptureImage(big, false);
        ClearImageLayers(img, 0, 0, 0, 0);
        return;
    }
    CaptureFull[big] = true;
    ClearImageLayers(img, 0, 0, 0, 0);
    if (big)
        memset(CapRowOpaque, 0, sizeof(CapRowOpaque));
}

void VKRenderer::DestroyScaledImages()
{
    for (VkFramebuffer& fb : CapSelfFB)
    {
        if (fb)
        {
            VkDevice dev = Ctx.Device;
            VkFramebuffer f = fb;
            Sched.Defer([dev, f]() { vkDestroyFramebuffer(dev, f, nullptr); });
        }
        fb = VK_NULL_HANDLE;
    }
    Sched.DestroyImage(CaptureOutput256Tex);
    Sched.DestroyImage(CaptureOutput128Tex);
    Sched.DestroyImage(CaptureVRAMTex);
    Sched.DestroyImage(FPOutputTex[0]);
    Sched.DestroyImage(FPOutputTex[1]);
    Sched.DestroyImage(FusedAuxTex);
    FPOutputTick[0] = 0;
    FPOutputTick[1] = 0;
}

void VKRenderer::ClearImageLayers(Image& img, float r, float g, float b, float a)
{
    // GL drivers hand out zeroed storage for glTexImage(nullptr): give the
    // new images defined contents too
    for (u32 i = 0; i < img.Layers; i++)
    {
        PassDesc pass;
        pass.Color[0] = &img;
        pass.ColorLayer[0] = i;
        pass.NumColor = 1;
        pass.Area = {{0, 0}, {img.Width, img.Height}};
        Sched.BeginPass(pass);

        VkClearAttachment clr {};
        clr.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        clr.colorAttachment = 0;
        clr.clearValue.color = {{r, g, b, a}};
        VkClearRect rect {pass.Area, 0, 1};
        Sched.Rec().ClearAttachments( 1, &clr, 1, &rect);
    }
    Sched.EndPass();
}

void VKRenderer::SetScaleFactor(int scale)
{
    if (scale == ScaleFactor)
        return;

    // the 1x capture layers are cleared below: a capture copy the core still
    // holds is read first
    LiveGPU.SettleCaptureHold(GPU::CapSettle_State);
    // (and what was kept of captures of lower scale frames goes with the layers)
    DropAllCapKept();
    memset(CapLayerLow, 0, sizeof(CapLayerLow));
    memset(CapLayerAhead, 0, sizeof(CapLayerAhead));

    // lines composed at the old scale are composed again
    FusedTo = 0;
    ForgetFusedTargets();

    // the images are recreated: nothing in flight may still use them, and
    // every cached descriptor set referencing them goes
    Sched.WaitIdle();
    Desc.Clear();
    DestroyScaledImages();

    ScaleFactor = scale;
    ScreenW = 256 * scale;
    ScreenH = 192 * scale;

    const VkImageUsageFlags capusage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

    bool ok = true;
    // full size again when a capture of that size was made before
    ok = ok && CreateCaptureImage(true, CaptureFull[1]);
    ok = ok && CreateCaptureImage(false, CaptureFull[0]);
    {
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Width = 256 * ScaleFactor;
        desc.Height = 256 * ScaleFactor;
        desc.Layers = 1;
        desc.Array = true;
        desc.Usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ok = ok && Sched.CreateImage(CaptureVRAMTex, desc);
    }
    for (int i = 0; i < 2; i++)
    {
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Width = ScreenW;
        desc.Height = ScreenH;
        desc.Layers = 2;
        desc.Array = true;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        desc.LayerViews = true;
        ok = ok && Sched.CreateImage(FPOutputTex[i], desc);
    }
    if (Fused)
    {
        ImageDesc desc;
        desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.Width = 256 * ScaleFactor;
        desc.Height = 256 * ScaleFactor;
        desc.Layers = 1;
        desc.Array = true;
        desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        desc.LayerViews = true;
        ok = ok && Sched.CreateImage(FusedAuxTex, desc);
    }

    if (!ok)
    {
        Log(LogLevel::Error, "GPU_Vulkan: failed to create the images for scale factor %d\n", scale);
        return;
    }

    ClearImageLayers(CaptureOutput256Tex, 0, 0, 0, 0);
    memset(CapRowOpaque, 0, sizeof(CapRowOpaque));
    ClearImageLayers(CaptureOutput128Tex, 0, 0, 0, 0);
    ClearImageLayers(Capture1x256Tex, 0, 0, 0, 0);
    ClearImageLayers(Capture1x128Tex, 0, 0, 0, 0);
    for (CaptureCopy& c : CapCopies)
        c.Key = -1;
    CaptureFrameKey = -1;
    ClearImageLayers(FPOutputTex[0], 0, 0, 0, 1);
    ClearImageLayers(FPOutputTex[1], 0, 0, 0, 1);
    FPOutputValid[0] = FPOutputValid[1] = true;
    if (FusedAuxTex)
        ClearImageLayers(FusedAuxTex, 0, 0, 0, 1);
}


u32 VKRenderer::ScenePolygonCount() const
{
    return LiveGPU.GPU3D.RenderNumPolygons;
}

const Polygon* const* VKRenderer::ScenePolygons() const
{
    return LiveGPU.GPU3D.RenderPolygonRAM.data();
}

void VKRenderer::SmoothSceneThreadAlways(bool on)
{
    static_cast<VKRenderer3D*>(Rend3D.get())->SetSceneThreadAlways(on);
}

void VKRenderer::SmoothBetweenAuto(bool on, int quarters)
{
    static_cast<VKRenderer3D*>(Rend3D.get())->SetBetweenAuto(on, quarters);
}

int VKRenderer::SmoothBetweenStillRun()
{
    return static_cast<VKRenderer3D*>(Rend3D.get())->BetweenStillRun();
}

Vulkan::Image* VKRenderer::SmoothBetweenPictureBefore(int k, int q)
{
    return static_cast<VKRenderer3D*>(Rend3D.get())->BetweenPictureBefore(k, q);
}

Vulkan::Image* VKRenderer::SmoothBetweenPicture(int k, int q, int& lastScreen, u64& lastSeq)
{
    return static_cast<VKRenderer3D*>(Rend3D.get())->BetweenPicture(k, q, lastScreen, lastSeq);
}

Vulkan::Image* VKRenderer::Layer3DImage()
{
    auto* r = static_cast<VKRenderer3D*>(Rend3D.get());
    r->JoinSched();
    Vulkan::Image& img = r->GetColorBuffer();
    return img ? &img : nullptr;
}

bool VKRenderer::SceneShown() const
{
    return (GPU.GPU2D_A.DispCnt & 0x8) && (GPU.GPU2D_A.DispCnt & 0x100);
}

void VKRenderer::DisplayRegs(u32& dispcntA, u32& capcnt, u32& powcnt) const
{
    dispcntA = GPU.GPU2D_A.DispCnt;
    capcnt = GPU.CaptureCnt;
    powcnt = GPU.ScreenSwap ? 1 : 0;
}

bool VKRenderer::SceneShownCaptured() const
{
    const u32 d = GPU.GPU2D_A.DispCnt, c = GPU.CaptureCnt;
    // (a VRAM display of the bank the capture writes; the capture on, of the 3D or of the screen
    // with it)
    return SceneShown() && ((d >> 16) & 3) == 2 && (c & 0x80000000u) && ((d >> 18) & 3) == ((c >> 16) & 3);
}

bool VKRenderer::SceneShownDirect() const
{
    return SceneShown() && ((GPU.GPU2D_A.DispCnt >> 16) & 3) == 1;
}

// The exact mode's painter (the frontend's MotionSmooth): the registers each engine draws
// this line with, as the painter reads them (shaders/SmoothPaintCS.glsl, a line's words).
// Taken where the line is about to be drawn: after the line's register latches, with the
// windows' state as the line starts (the renderer moves it on while it draws the line)
void VKRenderer::JournalPaintLine(int line)
{
    for (int e = 0; e < 2; e++)
    {
        const melonDS::GPU2D& u = e == 0 ? GPU.GPU2D_A : GPU.GPU2D_B;
        const int screen = (e == 0) == GPU.ScreenSwap ? 0 : 1;
        u32* w = PaintLineStore[screen][line];
        const u32 disp = u.DispCnt;
        const u32 mode = disp & 7;
        w[0] = disp;
        w[1] = u.BGCnt[0] | ((u32)u.BGCnt[1] << 16);
        w[2] = u.BGCnt[2] | ((u32)u.BGCnt[3] << 16);
        // what each BG is in this mode (0 none, 1 text, 2 affine, 3 extended tiles, 4 bitmap,
        // 5 direct colour bitmap, 6 the large bitmap, 7 the 3D layer)
        auto extended = [&](int bg) -> u32
        {
            if (!(u.BGCnt[bg] & 0x80))
                return 3;
            return (u.BGCnt[bg] & 0x4) ? 5 : 4;
        };
        u32 kind[4];
        // (a 3D scene with no polygon and a rear plane of alpha 0, no bitmap, no fog on it, is
        // transparent everywhere: no layer at all)
        const melonDS::GPU3D& g3 = GPU.GPU3D;
        const bool sceneEmpty = g3.RenderNumPolygons == 0 && ((g3.RenderClearAttr1 >> 16) & 0x1F) == 0 &&
                                !(g3.RenderDispCnt & (1 << 14)) && !((g3.RenderDispCnt & (1 << 7)) && (g3.RenderClearAttr1 & (1 << 15)));
        const bool layer3D = e == 0 && (disp & 0x8) && !sceneEmpty;
        const bool bg0is3D = e == 0 && (disp & 0x8);
        kind[0] = bg0is3D ? (layer3D ? 7 : 0) : (mode == 6 ? 0 : 1);
        kind[1] = mode == 6 ? 0 : 1;
        if (mode == 6)
            kind[2] = 6;
        else if (mode == 7)
            kind[2] = 0;
        else if (mode == 5)
            kind[2] = extended(2);
        else if (mode == 2 || mode == 4)
            kind[2] = 2;
        else
            kind[2] = 1;
        if (mode >= 6)
            kind[3] = 0;
        else if (mode >= 3)
            kind[3] = extended(3);
        else if (mode >= 1)
            kind[3] = 2;
        else
            kind[3] = 1;
        w[23] = kind[0] | (kind[1] << 4) | (kind[2] << 8) | (kind[3] << 12);
        bool mosaic = false;
        for (int bg = 0; bg < 4; bg++)
        {
            if (kind[bg] == 1)
            {
                w[3 + bg * 2] = u.BGXPos[bg];
                w[4 + bg * 2] = (u16)(u.BGYPos[bg] + line);
            }
            else if (bg >= 2 && kind[bg] >= 2 && kind[bg] <= 6)
            {
                w[3 + bg * 2] = (u32)u.BGXRefInternal[bg - 2];
                w[4 + bg * 2] = (u32)u.BGYRefInternal[bg - 2];
            }
            else if (kind[bg] == 7)
            {
                // (the 3D layer: BG0's horizontal scroll moves it, nothing moves it up or down)
                w[3] = u.BGXPos[0];
                w[4] = 0;
            }
            else
                w[3 + bg * 2] = w[4 + bg * 2] = 0;
            if (kind[bg] && (u.LayerEnable & (1 << bg)) && (u.BGCnt[bg] & 0x40) && (u.BGMosaicSize[0] || u.BGMosaicSize[1]))
                mosaic = true;
        }
        for (int a = 0; a < 2; a++)
        {
            w[11 + a * 2] = (u16)u.BGRotA[a] | ((u32)(u16)u.BGRotB[a] << 16);
            w[12 + a * 2] = (u16)u.BGRotC[a] | ((u32)(u16)u.BGRotD[a] << 16);
        }
        // the windows: which layers and effects each one lets through (0xFF where it is
        // off), and where on the line each one is (its edges, inside before, between and
        // after them by its state as the line starts)
        w[15] = ((disp & 0xE000) ? u.WinCnt[2] : 0xFFu) | ((disp & 0x8000) ? (u32)u.WinCnt[3] << 8 : 0xFF00u) |
                ((disp & 0x4000) ? (u32)u.WinCnt[1] << 16 : 0xFF0000u) | ((disp & 0x2000) ? (u32)u.WinCnt[0] << 24 : 0xFF000000u);
        u32 inside = 0;
        u32 edges[4] = {256, 256, 256, 256};
        for (int win = 0; win < 2; win++)
        {
            const u8 active = win == 0 ? u.Win0Active : u.Win1Active;
            const u8* coords = win == 0 ? u.Win0Coords : u.Win1Coords;
            if (!(disp & (0x2000 << win)) || !(active & 1))
                continue;
            const u32 x1 = coords[0], x2 = coords[1];
            const u32 shift = win * 3;
            if (active == 3)
                inside |= 1u << shift;          // (open from the line before up to the first edge)
            if (x1 <= x2)
            {
                edges[win * 2] = x1;
                edges[win * 2 + 1] = x2;
                inside |= 2u << shift;          // (open between its left and right edge)
            }
            else
            {
                edges[win * 2] = x2;
                edges[win * 2 + 1] = x1;
                inside |= 4u << shift;          // (open from its left edge to the line's end)
            }
        }
        w[16] = inside;
        w[17] = edges[0] | (edges[1] << 16);
        w[18] = edges[2] | (edges[3] << 16);
        w[19] = *(const u16*)&GPU.Palette[e ? 0x400 : 0];
        // the line as the painter draws it: the graphics display (engine A's mode 1, engine
        // B's on), no mosaic on a layer it shows, the screens powered
        const u32 display = e == 0 ? (disp >> 16) & 3 : (disp >> 16) & 1;
        const bool drawable = GPU.ScreensEnabled && display <= 1 && !mosaic;
        w[20] = (u.LayerEnable & 0x1F) | ((u.OBJEnable & 1) << 5) | ((u.ForcedBlank & 1) << 6) | ((u.Enabled ? 1u : 0u) << 7) |
                ((display == 0 ? 1u : 0u) << 8) | ((drawable ? 1u : 0u) << 9) | ((u32)e << 10) |
                ((u.OBJMosaicSize[0] || u.OBJMosaicSize[1]) ? 1u << 11 : 0u);
        w[21] = u.BlendCnt | ((u32)(u.EVA & 0x1F) << 16) | ((u32)(u.EVB & 0x1F) << 21) | ((u32)(u.EVY & 0x1F) << 26);
        w[22] = e == 0 ? GPU.MasterBrightnessA : GPU.MasterBrightnessB;
        if (line == 191)
            PaintEngineOf[screen] = (u8)e;
    }
    if (line == 191)
        memcpy(PalStore, GPU.Palette, sizeof(PalStore));
}

void VKRenderer::DrawScanline(u32 line)
{
    // (lines 1 to 191 of a frame that hands its lines over: drawn by the 2D
    // thread from what the console shows now)
    if (line > 0 && Draw2DFrame)
    {
        u8* rec = RingSpace(StateBound());
        RingHandOver(TakeState(rec, line, Rec2D_Line));
        Draw2DWakeNext = Draw2DWakeLine(line);
        // (no sprites follow the last line)
        if (Draw2DWakeNext && line >= 191 && !(Draw2DHelp && Draw2DHelp <= 191))
        {
            WakeDraw2D();
            Draw2DWakeNext = false;
        }
        return;
    }
    Catch();
    DrawScanline3DPart(line);
    if (line == 0)
    {
        // the frame's lines go to the 2D thread from here, the rest of this
        // one included (not while a capture kept from a lower scale frame
        // may be settled, nor with the forced test reads, which touch the
        // console)
        Draw2DFrame = Draw2DOn && !CapTestReads && !(CapKeptCount || CapFrameScene >= 0);
        if (Draw2DFrame)
        {
            Draw2DCount.Deferred++;
            u8* rec = RingSpace(StateBound());
            RingHandOver(TakeState(rec, line, Rec2D_Line2D));
            Draw2DWakeNext = true;
            return;
        }
    }
    DrawScanline2DPart(line);
}

void VKRenderer::DrawScanline3DPart(u32 line)
{
    Join3D();
    // a capture layer in the BG or sprite memory of engine A: the lines from
    // here may show it, and a capture of them would carry the picture of a
    // kept layer on; shown next to the 3D layer, the compositor would put
    // a lower scale 3D picture into the output that capture reads
    if ((CapKeptCount || CapFrameScene >= 0) && EngineAShowsCapture()) [[unlikely]]
    {
        SettleAllLow(Settle_Shown);
        ShowFullScale(VKRenderer3D::Why_Shown);
    }
    // (testing: forced reads of the captures, see GPU::TestCaptureReads())
    if (CapTestReads) [[unlikely]]
        LiveGPU.TestCaptureReads((int)line);
    if (line == 0)
    {
        auto* rend3D = static_cast<VKRenderer3D*>(Rend3D.get());
        rend3D->FrameStarted();
        if (CapFrameScene >= 0)
        {
            rend3D->ReleaseKeptScene(CapFrameScene);
            CapFrameScene = -1;
        }
        // the scene line 215 passed over (SetFrameShown()): drawn now when
        // this frame shows it or captures it after all, from the polygons
        // and textures of line 215 (VKRenderer3D::SkippedSceneAtLineZero())
        rend3D->SkippedSceneAtLineZero(GPU.CaptureEnable, !OutputSkip, FusedCount.Frames);
        // the 2D engines this frame needs (SetFrameShown())
        Pick2D();
        // a frame nobody sees composes no lines early either (VBlank()
        // composes none: SetFrameShown())
        FusedRecompose = OutputSkip;
        // (the capture enable bit is latched for the frame by now)
        if (GPU.CaptureEnable)
        {
            CapStreak++;
            CapQuiet++;
            CapLiveCount.Frames++;
            bool anyscale = CaptureLowAllowed();
            // (why the frame is held at the full scale, for the 3D side's
            // one step rule: see VKRenderer3D::RequireFullScale())
            int why = anyscale ? VKRenderer3D::Why_None : VKRenderer3D::Why_Off;
            // (the exact read: only behind captures of the form it keeps,
            // and not while engine A can show a capture layer)
            if (CapExact)
            {
                if (!anyscale)
                {
                    CapExactCount.HeldRule++;
                    // (the streak and quiet rule alone: a capture of a lower
                    // scale frame gets exact bytes from the read)
                    why = EngineAShowsCapture() ? VKRenderer3D::Why_Shown : VKRenderer3D::Why_Rule;
                }
                else if (CapFormStreak < CapStreakFrames)
                {
                    CapExactCount.HeldForm++;
                    anyscale = false;
                    why = VKRenderer3D::Why_Form;
                }
                else if (EngineAShowsCapture())
                {
                    CapExactCount.HeldShown++;
                    anyscale = false;
                    why = VKRenderer3D::Why_Shown;
                }
            }
            if (anyscale)
                rend3D->CaptureAtAnyScale();
            else
                rend3D->RequireFullScale(why);
            if (CapExact && rend3D->ShownScale() < ScaleFactor)
            {
                // the scene on show is kept from here, or drawn again at
                // the full scale when it cannot be
                CapFrameScene = rend3D->KeepShownScene();
                if (CapFrameScene < 0)
                {
                    CapExactCount.NoKeep++;
                    rend3D->RequireFullScale(VKRenderer3D::Why_Keep);
                }
            }
            if (rend3D->ShownScale() < ScaleFactor)
                CapLiveCount.LowFrames++;
        }
        else
            CapStreak = 0;
        // the scale of this frame's output (see SetOutputFollowsLayer())
        OutScale = ScaleFactor;
        DynPlaneLive = DynPlane && DirectTarget;
        if (DynPlaneLive)
        {
            const int shown = static_cast<VKRenderer3D*>(Rend3D.get())->ShownScale();
            if (shown > 0 && shown < ScaleFactor)
                OutScale = std::min(ScaleFactor, std::max(shown, OutLeastScale));
        }
    }
}

void VKRenderer::DrawScanline2DPart(u32 line)
{
    Vulkan::Trace::CurLine = (int)line;
    if (Vulkan::Trace::On && (line & 15) == 0)
        Vulkan::Trace::Event(Vulkan::Trace::Line, line);
    u32 dispcnt_a_diff = DispCntA ^ GPU.GPU2D_A.DispCnt;
    u32 dispcnt_b_diff = DispCntB ^ GPU.GPU2D_B.DispCnt;
    u32 capturecnt_diff = CaptureCnt ^ GPU.CaptureCnt;

    bool need_render = false;
    bool need_capture = false;

    if (dispcnt_a_diff & 0xF0000)
        need_render = true;
    else if (dispcnt_b_diff & 0x10000)
        need_render = true;
    else if (MasterBrightnessA != GPU.MasterBrightnessA ||
             MasterBrightnessB != GPU.MasterBrightnessB)
        need_render = true;

    if (GPU.CaptureEnable && (capturecnt_diff & 0x7FFFFFFF))
    {
        need_render = true;
        need_capture = true;
    }

    // the lines before a chunk boundary are drawn and submitted now, so the
    // GPU works on the top of the screens while the CPU emulates the rest.
    // The same split a register change in the middle of the frame makes:
    // every line is drawn with the state journalled for it
    const bool chunk = ChunkLines && (line > 0) && (line < 192) && (line % ChunkLines) == 0;
    ChunkSkipA = false;
    if (chunk && !need_render)
    {
        need_render = true;
        ChunkSkipA = Defer2D && Fused && !FusedShowsEngineA();
    }

    if (ScrollJournalOn && line < 192) [[unlikely]]
    {
        // (the frontend's motion smoothing: each screen's text layers and their offsets)
        for (int e = 0; e < 2; e++)
        {
            const melonDS::GPU2D& u = e == 0 ? GPU.GPU2D_A : GPU.GPU2D_B;
            const int screen = (e == 0) == GPU.ScreenSwap ? 0 : 1;
            LineScrollStore& ls = ScrollLinesStore[screen][line];
            const u32 mode = u.DispCnt & 7;
            u8 text = 0;
            for (int bg = 0; bg < 4; bg++)
            {
                const bool isText = bg < 2 ? !(bg == 0 && e == 0 && (u.DispCnt & 0x8)) : (bg == 2 ? mode <= 1 : mode == 0);
                if (isText && (u.DispCnt & (0x100 << bg)))
                    text |= (u8)(1 << bg);
                ls.X[bg] = u.BGXPos[bg];
                ls.Y[bg] = u.BGYPos[bg];
            }
            ls.Text = (u.DispCnt & 0x30000) == 0x10000 ? text : 0;   // (graphics display mode only)
            if (line == 191)
            {
                OamOnScreen[e] = (u8)screen;
                OamOn[e] = (u.DispCnt & 0x1000) != 0 && (u.DispCnt & 0x30000) == 0x10000;
            }
        }
        // (tests, MELONDS_NANO_SMOOTH_OAM_LINE: the sprites' attributes taken at another line)
        static const int oamLine = getenv("MELONDS_NANO_SMOOTH_OAM_LINE") ? std::clamp(atoi(getenv("MELONDS_NANO_SMOOTH_OAM_LINE")), 0, 191) : 191;
        if ((int)line == oamLine)
            memcpy(OamStore, GPU.OAM, sizeof(OamStore));
        if (PaintJournalOn)
            JournalPaintLine((int)line);
    }
    NeedPartialRender = need_render;
    Draw2D[0]->DrawScanline(line);
    Draw2D[1]->DrawScanline(line);
    // (tests, MELONDS_NANO_SMOOTH_PAINTMEM_LINE: the copy taken after another line)
    static const int paintMemLine = getenv("MELONDS_NANO_SMOOTH_PAINTMEM_LINE") ? std::clamp(atoi(getenv("MELONDS_NANO_SMOOTH_PAINTMEM_LINE")), 0, 191) : 191;
    if (ScrollJournalOn && PaintJournalOn && (int)line == paintMemLine) [[unlikely]]
    {
        // (the painter: the engines' memory as the frame's last line drew it, before VBlank
        // writes the next frame's; the line's drawing just made the flat copies current)
        if (PaintMem.empty())
            PaintMem.resize(kPaintMemSize);
        u8* m = PaintMem.data();
        for (const auto& part : {std::pair<const u8*, size_t>{GPU.VRAMFlat_ABG, sizeof(GPU.VRAMFlat_ABG)},
                                 {GPU.VRAMFlat_BBG, sizeof(GPU.VRAMFlat_BBG)}, {GPU.VRAMFlat_AOBJ, sizeof(GPU.VRAMFlat_AOBJ)},
                                 {GPU.VRAMFlat_BOBJ, sizeof(GPU.VRAMFlat_BOBJ)}, {GPU.VRAMFlat_ABGExtPal, sizeof(GPU.VRAMFlat_ABGExtPal)},
                                 {GPU.VRAMFlat_BBGExtPal, sizeof(GPU.VRAMFlat_BBGExtPal)},
                                 {GPU.VRAMFlat_AOBJExtPal, sizeof(GPU.VRAMFlat_AOBJExtPal)},
                                 {GPU.VRAMFlat_BOBJExtPal, sizeof(GPU.VRAMFlat_BOBJExtPal)}})
        {
            memcpy(m, part.first, part.second);
            m += part.second;
        }
    }

    if (need_render && (line > 0))
    {
        RenderScreen(LastLine, line);
        LastLine = line;
    }

    if (need_capture && (line > 0))
    {
        DoCapture(LastCapLine, line, false);
        LastCapLine = line;
    }

    if (chunk)
    {
        // and composed: the fused pass of these lines reads nothing the rest
        // of the frame writes, except a display capture (see DoCapture())
        if (Fused && !FusedRecompose && LastLine == (int)line)
        {
            // the 2D passes of these lines go to the GPU on their own: it
            // works on them while the fused passes are recorded and submitted
            if (ChunkSplit && Sched.HasRecorded())
                Sched.Submit();
            ComposeFused(FusedTo, line, false);
            FusedTo = line;
        }
        if (Sched.HasRecorded())
            Sched.Submit();
    }

    DispCntA = GPU.GPU2D_A.DispCnt;
    DispCntB = GPU.GPU2D_B.DispCnt;
    MasterBrightnessA = GPU.MasterBrightnessA;
    MasterBrightnessB = GPU.MasterBrightnessB;
    CaptureCnt = GPU.CaptureCnt;

    FinalPassConfig.uScreenSwap[line] = GPU.ScreenSwap;

    u32 dispcnt = GPU.GPU2D_A.DispCnt;
    u32 dispmode = (dispcnt >> 16) & 0x3;
    u32 capcnt = GPU.CaptureCnt;
    u32 capsel = (capcnt >> 29) & 0x3;
    u32 capA = (capcnt >> 24) & 0x1;
    u32 capB = (capcnt >> 25) & 0x1;
    bool checkcap = GPU.CaptureEnable && (capsel != 0);

    if (GPU.CaptureEnable && (capsel != 1))
    {
        if (capA == 0)
            CaptureConfig.uSrcAOffset[line] = 0;
        else
        {
            int xpos = GPU.GPU3D.GetRenderXPos() & 0x1FF;
            xpos -= ((xpos & 0x100) << 1);
            CaptureConfig.uSrcAOffset[line] = (float)xpos / 256.f;
        }
    }

    if ((dispmode == 2) || (checkcap && (capB == 0)))
    {
        AuxUsageMask |= (1<<0);

        u32 vrambank = (dispcnt >> 18) & 0x3;
        u32 vramoffset = line * 256;
        u32 outoffset = line * 256;
        if (dispmode != 2)
        {
            u32 yoff = ((capcnt >> 26) & 0x3) << 14;
            vramoffset += yoff;
            outoffset += yoff;
        }

        vramoffset &= 0xFFFF;
        outoffset &= 0xFFFF;

        u16* adst = &AuxInputBuffer[0][outoffset];

        if (GPU.VRAMMap_LCDC & (1<<vrambank))
        {
            u16* vram = (u16*)GPU.VRAM[vrambank];

            for (int i = 0; i < 256; i++)
            {
                adst[i] = vram[vramoffset];
                vramoffset++;
            }
        }
        else
        {
            for (int i = 0; i < 256; i++)
            {
                adst[i] = 0;
            }
        }
    }

    if ((dispmode == 3) || (checkcap && (capB == 1)))
    {
        AuxUsageMask |= (1<<1);

        u16* adst = &AuxInputBuffer[1][line * 256];
        for (int i = 0; i < 256; i++)
        {
            adst[i] = GPU.DispFIFOBuffer[i];
        }
    }
}

void VKRenderer::DrawSprites(u32 line)
{
    if (line > 0 && Draw2DFrame)
    {
        // (nothing ran since the scanline record of this line: the state is
        // the one handed over with it)
        u8* rec = RingSpace(sizeof(u64) * 2);
        RingHandOver(TakeState(rec, line, Rec2D_Sprites));
        if (Draw2DWakeNext)
        {
            WakeDraw2D();
            Draw2DWakeNext = false;
        }
        return;
    }
    Catch();
    DrawSpritesNow(line);
}

void VKRenderer::DrawSpritesNow(u32 line)
{
    // (line 0, at the end of the frame: a scene still on the scene thread is
    // waited for here at the latest, so nothing outside the frame meets it)
    Join3D();
    if (line == 0)
    {
        static_cast<VKRenderer3D*>(Rend3D.get())->FrameEnded();
        Restore2D();
    }
    // (testing: the forced reads at the end of the frame)
    if (line == 0 && CapTestReads) [[unlikely]]
        LiveGPU.TestCaptureReads(262);
    Draw2D[0]->DrawSprites(line);
    Draw2D[1]->DrawSprites(line);

    // called for line 1 right after line 0 was drawn: what the first line
    // recorded (VRAM and palette uploads, BG and sprite prerendering of the
    // changes the game made during VBlank) goes to the GPU now instead of
    // waiting for the VBlank submission, so the GPU works on it while the
    // CPU emulates the frame
    if (line == 1 && Sched.HasRecorded())
        Sched.Submit();
}


void VKRenderer::RenderScreen(int ystart, int yend)
{
    int backbuf = BackBuffer;

    // the GL scissor rect is the render area
    VkRect2D area {{0, ystart * ScaleFactor}, {(u32)ScreenW, (u32)((yend-ystart) * ScaleFactor)}};

    int vramcap = -1;
    if (AuxUsageMask & (1<<0))
    {
        u32 vrambank = (DispCntA >> 18) & 0x3;
        if (GPU.VRAMMap_LCDC & (1<<vrambank))
            vramcap = GPU.GetCaptureBlock_LCDC(vrambank << 17);
    }
    Aux0VRAMCap = vramcap;

    if (!FPOutputTex[backbuf])
        return;

    // fused output: these lines' state for ComposeFused(), which replaces
    // this pass. Engine A in VRAM display or FIFO mode (2 and 3) is sampled
    // by the fused pass from exactly what this pass would sample now: a
    // snapshot of these rows of the aux input, or the hi-res capture layer,
    // whose rows DoCapture() copies away first if a capture of this frame
    // overwrites them before the fused pass ran. The aux uploads below still
    // run: they also feed display capture.
    if (Fused)
    {
        bool on = GPU.ScreensEnabled;
        u32 modeA = (DispCntA >> 16) & 0x3;
        u32 modeB = (DispCntB >> 16) & 0x1;
        u32 auxkind = 0, auxlayer = 0;
        float auxfactor = 0.f;
        if (on && (modeA >= 2))
        {
            if ((modeA == 2) && (vramcap != -1))
            {
                auxlayer = vramcap >> 2;
                auxfactor = 63.75f;
                auxkind = 2;
            }
            else
            {
                auxlayer = modeA - 2;
                auxfactor = 62.f;
                auxkind = 1;
                if (yend > ystart)
                    Sched.Upload(FusedAux1xTex, auxlayer, 0, ystart, 256, yend - ystart,
                                 &AuxInputBuffer[auxlayer][ystart * 256], 2);
            }
        }
        u32 modes = modeA | (modeB << 2) | ((on ? 1 : 0) << 4);
        u32 brightA = ((MasterBrightnessA >> 14) & 0x3) | (std::min(MasterBrightnessA & 0x1F, 16) << 8);
        u32 brightB = ((MasterBrightnessB >> 14) & 0x3) | (std::min(MasterBrightnessB & 0x1F, 16) << 8);
        for (int l = ystart; l < yend; l++)
        {
            sFusedLine& fl = FusedLines[l];
            fl.Modes = modes;
            fl.Bright[0] = brightA;
            fl.Bright[1] = brightB;
            fl.AuxKind = auxkind;
            fl.AuxLayer = auxlayer;
            fl.AuxFactor = auxfactor;
        }
        if (!on)
            return;
    }

    PassDesc pass;
    pass.Name = "final";
    pass.Color[0] = &FPOutputTex[backbuf];
    pass.ColorLayer[0] = 0;
    pass.Color[1] = &FPOutputTex[backbuf];
    pass.ColorLayer[1] = 1;
    pass.NumColor = 2;
    pass.Area = area;

    if (!GPU.ScreensEnabled)
    {
        // an empty scissor rect clears nothing
        if (area.extent.height == 0)
            return;

        Sched.BeginPass(pass);

        VkClearAttachment clr[2] {};
        for (int i = 0; i < 2; i++)
        {
            clr[i].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            clr[i].colorAttachment = i;
            clr[i].clearValue.color = {{0.f, 0.f, 0.f, 1.f}};
        }
        VkClearRect rect {area, 0, 1};
        Sched.Rec().ClearAttachments( 2, clr, 1, &rect);
    }
    else
    {
        FinalPassConfig.uScaleFactor = ScaleFactor;
        FinalPassConfig.uDispModeA = (DispCntA >> 16) & 0x3;
        FinalPassConfig.uDispModeB = (DispCntB >> 16) & 0x1;
        FinalPassConfig.uBrightModeA = (MasterBrightnessA >> 14) & 0x3;
        FinalPassConfig.uBrightModeB = (MasterBrightnessB >> 14) & 0x3;
        FinalPassConfig.uBrightFactorA = std::min(MasterBrightnessA & 0x1F, 16);
        FinalPassConfig.uBrightFactorB = std::min(MasterBrightnessB & 0x1F, 16);

        if (AuxUsageMask)
        {
            if ((AuxUsageMask & (1<<0)) && (vramcap == -1))
            {
                Sched.Upload(AuxInputTex, 0, 0, 0, 256, 256, AuxInputBuffer[0], 2);
            }
            if (AuxUsageMask & (1<<1))
            {
                Sched.Upload(AuxInputTex, 1, 0, 0, 256, 192, AuxInputBuffer[1], 2);
            }
        }

        // texture unit 2: whatever GL last bound there, the aux input by default
        Image* auxtex = &AuxInputTex;
        u32 modeA = (DispCntA >> 16) & 0x3;
        if ((modeA == 2) && (vramcap != -1))
        {
            auxtex = &CaptureOutput256Tex;
            FinalPassConfig.uAuxLayer = vramcap >> 2;
            FinalPassConfig.uAuxColorFactor = 63.75f;
        }
        else if (modeA >= 2)
        {
            auxtex = &AuxInputTex;
            FinalPassConfig.uAuxLayer = (modeA - 2);
            FinalPassConfig.uAuxColorFactor = 62.f;
        }

        if (area.extent.height == 0)
            return;
        if (Fused)
            return;

        Image* texA = OutputTex2D[0];
        Image* texB = OutputTex2D[1];

        Sched.UseSampled(*texA);
        Sched.UseSampled(*texB);
        Sched.UseSampled(*auxtex);

        StreamAlloc ubo = Sched.Stream(sizeof(FinalPassConfig), UniformAlign(Ctx));
        memcpy(ubo.Ptr, &FinalPassConfig, sizeof(FinalPassConfig));

        DescriptorCache::Binding b0 = UBOBinding(Sched.StreamBuffer(), sizeof(FinalPassConfig));
        VkSampler edge = GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
        VkSampler repeat = GetSampler(VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT);
        DescriptorCache::Binding b1[3] = {
            TexBinding(texA->View, edge),
            TexBinding(texB->View, edge),
            TexBinding(auxtex->View, repeat),
        };
        VkDescriptorSet sets[2] = {
            Desc.Get(FPSetLayout0, &b0, 1),
            Desc.Get(FPSetLayout1, b1, 3),
        };

        Sched.BeginPass(pass);

        Recorder& cmd = Sched.Rec();
        SetViewportScissor(cmd, 0, 0, ScreenW, ScreenH);
        VkRect2D sc = area;
        cmd.SetScissor(0, 1, &sc);

        cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, FPPipeline);
        u32 dynoff = (u32)ubo.Offset;
        cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, FPLayout, 0, 2, sets, 1, &dynoff);
        VkBuffer vb = StaticVtxBuf.Buf;
        VkDeviceSize vboff = FPVtxOffset;
        cmd.BindVertexBuffers(0, 1, &vb, &vboff);
        cmd.Draw(2*3, 1, 0, 0);
    }
}

bool VKRenderer::FusedNeedsOutput2D(u32 engine, int ystart) const
{
    // display capture source A = engine A's compositor output, read by the
    // capture pass of these lines (CaptureCnt is the state they are drawn with)
    if (engine != 0 || !GPU.CaptureEnable)
        return false;

    u32 srcA = (CaptureCnt >> 24) & 0x1;
    u32 capsize = (CaptureCnt >> 20) & 0x3;
    u32 dstmode = (CaptureCnt >> 29) & 0x3;
    int dstheight = (capsize == 0) ? 128 : (64 * capsize);
    return (srcA == 0) && (dstmode != 1) && (ystart < dstheight);
}

bool VKRenderer::FusedEngineBlank(u32 engine) const
{
    // the lines being composited now are drawn with the latched brightness
    // (see RenderScreen()): all the way down or up, nothing of the engine
    // shows (ComposeFused() draws the constant)
    if (!FusedBlank)
        return false;
    const u16 b = engine ? MasterBrightnessB : MasterBrightnessA;
    const u32 mode = (b >> 14) & 0x3;
    return (mode == 1 || mode == 2) && (b & 0x1F) >= 16;
}

bool VKRenderer::FusedCaptureWrites(bool cap128, u32 layer)
{
    // the destination of this frame's capture, as currently set and as the
    // register will be latched for the next lines
    if (GPU.CaptureEnable)
    {
        const u32 cnts[2] = {CaptureCnt, GPU.CaptureCnt};
        for (u32 cnt : cnts)
        {
            u32 dstblock = (cnt >> 16) & 0x3;
            u32 dstoffset = (cnt >> 18) & 0x3;
            u32 capsize = (cnt >> 20) & 0x3;
            if (capsize == 0)
            {
                if (cap128 && layer == ((dstblock << 2) | dstoffset))
                    return true;
            }
            else if (!cap128 && layer == dstblock)
                return true;
        }
    }

    FusedCapRefs |= cap128 ? (1u << (layer & 0xF)) : (1u << (16 + (layer & 0x3)));
    return false;
}

void VKRenderer::SetDirectTarget(Image* img, int topRow, int bottomRow, bool topRotate, bool bottomRotate, bool foreign,
                                 bool tracked)
{
    DirectTarget = (Fused && img) ? img : nullptr;
    DirectRow[0] = topRow;
    DirectRow[1] = bottomRow;
    DirectRotate[0] = topRotate;
    DirectRotate[1] = bottomRotate;
    DirectComposed = false;
    DirectFresh = DirectTarget != nullptr;
    DirectForeign = foreign;
    DirectTracked = DirectTarget && tracked;
    memset(DirectDrawn, 0, sizeof(DirectDrawn));
    if (DirectTarget)
    {
        DirectSaved.Layout = DirectTarget->Layout;
        DirectSaved.Stages = DirectTarget->Stages;
        DirectSaved.Access = DirectTarget->Access;
        DirectSaved.Written = DirectTarget->Written;
        DirectSaved.VisibleStages = DirectTarget->VisibleStages;
        DirectSaved.VisibleAccess = DirectTarget->VisibleAccess;
        DirectSaved.WriteStages = DirectTarget->WriteStages;
        DirectSaved.WriteAccess = DirectTarget->WriteAccess;
    }
    if (DirectTarget && !tracked)
    {
        // contents discarded, nothing to wait for (the frontend only hands
        // over images the display is done with); a target with lines to
        // keep is taken back with its contents instead (FusedKeepTarget())
        DirectTarget->Layout = VK_IMAGE_LAYOUT_UNDEFINED;
        DirectTarget->Stages = 0;
        DirectTarget->Access = 0;
        DirectTarget->Written = false;
        DirectTarget->VisibleStages = 0;
        DirectTarget->VisibleAccess = 0;
        DirectTarget->WriteStages = 0;
        DirectTarget->WriteAccess = 0;
    }
}

bool VKRenderer::MakeFusedFxPipelines(int kind)
{
    if (kind < 1 || kind > kFxKinds)
        return false;
    const int m = kind - 1;
    if (FusedFxMade[m])
        return FusedFxOk[m];
    FusedFxMade[m] = true;
    // the shader variant with the effect (FusedOutputFS_FX), its set (the
    // tile, binding 11) and push block (FxGain), made with the first pipelines
    if (!FusedFxShader)
        FusedFxShader = CreateShaderModule(Ctx, ShaderBlob {kFusedOutputFS_FX_spv, sizeof(kFusedOutputFS_FX_spv)});
    if (!FusedFxSetLayout1)
        FusedFxSetLayout1 = MakeSetLayout(Ctx, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 12, VK_SHADER_STAGE_FRAGMENT_BIT);
    if (!FusedFxLayout && FusedFxSetLayout1)
        FusedFxLayout = MakePipelineLayout(Ctx, FusedSetLayout0, FusedFxSetLayout1, sizeof(FusedPush),
                                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
    if (!FusedFxShader || !FusedFxLayout)
    {
        Log(LogLevel::Error, "VKRenderer: the output pass with the frontend's effect could not be made, effect off\n");
        return false;
    }
    PipelineDesc pd;
    pd.VS = FusedShaders[0];
    pd.FS = FusedFxShader;
    pd.Layout = FusedFxLayout;
    pd.VertexStride = 2 * sizeof(float);
    pd.Attrs = {{0, VK_FORMAT_R32G32_SFLOAT, 0}}; // position
    pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
    pd.Blend = {BlendState{}};
    const u32 fragcoord = FusedFragCoord ? 1 : 0;
    bool ok = true;
    for (int path = 0; path < FusedNumPaths && ok; path++)
    {
        pd.FSSpec = {(u32)path, 0, 3, fragcoord, (u32)kind};
        ok = (FusedFxPipelines[m][path] = CreateGraphicsPipeline(Ctx, PipeCache, pd)) != VK_NULL_HANDLE;
        if (ok && FusedPathPerBright(path))
            for (u32 bright = 0; bright < 3 && ok; bright++)
            {
                pd.FSSpec = {(u32)path, 0, bright, fragcoord, (u32)kind};
                ok = (FusedFxBrightPipelines[m][path][bright] = CreateGraphicsPipeline(Ctx, PipeCache, pd)) != VK_NULL_HANDLE;
            }
        if (ok && Fused1x && FusedPathUses1x(path))
        {
            pd.FSSpec = {(u32)path, 2, 3, fragcoord, (u32)kind};
            ok = (FusedFxFrom1xPipelines[m][path] = CreateGraphicsPipeline(Ctx, PipeCache, pd)) != VK_NULL_HANDLE;
        }
    }
    if (!ok)
        Log(LogLevel::Error, "VKRenderer: the output pipelines with the frontend's effect could not be made, effect off\n");
    FusedFxOk[m] = ok;
    return ok;
}

void VKRenderer::SetOutputFx(const OutputFxDesc& d)
{
    if (d.Key == OutputFx.Key && d.Mode == OutputFx.Mode && memcmp(d.Gain, OutputFx.Gain, sizeof(d.Gain)) == 0 &&
        d.Tiles == OutputFx.Tiles)
        return;
    OutputFx = d;
    OutputFxDirty = true;
    // (tiles of one factor for all three channels: the one channel image)
    FxTileOne = d.Mode == 2;
    for (size_t i = 0; i + 3 < d.Tiles.size() && FxTileOne; i += 4)
        FxTileOne = d.Tiles[i] == d.Tiles[i + 1] && d.Tiles[i] == d.Tiles[i + 2];
}

void VKRenderer::MarkOverlayLines(const OverlayDraw& d, u64 version)
{
    if (!d.Pipeline)
        return;
    const int s = std::max(ScaleFactor, 1);
    const int a = std::clamp(d.Y / s, 0, 192), b = std::clamp((d.Y + d.H + s - 1) / s, 0, 192);
    for (int l = a; l < b; l++)
        OverlayLineVer[l] = version;
}

void VKRenderer::SetOverlay(int slot, const OverlayDraw* o)
{
    if (slot < 0 || slot >= kOverlaySlots)
        return;
    OverlayDraw& cur = Overlays[slot];
    const OverlayDraw now = o ? *o : OverlayDraw {};
    const bool same = now.Pipeline == cur.Pipeline && now.Layout == cur.Layout &&
                      now.X == cur.X && now.Y == cur.Y && now.W == cur.W && now.H == cur.H && now.Pic == cur.Pic &&
                      now.PushBytes == cur.PushBytes && memcmp(now.Push, cur.Push, sizeof(now.Push)) == 0 &&
                      now.PanelX == cur.PanelX && now.PanelY == cur.PanelY && now.PanelW == cur.PanelW &&
                      now.PanelH == cur.PanelH && now.PanelRef == cur.PanelRef && now.FontGrid == cur.FontGrid;
    if (!same)
    {
        // the lines the old and the new box cover show something else
        const u64 v = ++OverlaySeq;
        MarkOverlayLines(cur, v);
        MarkOverlayLines(now, v);
    }
    cur = now;
    if (now.Pipeline)
        OverlaysUsed = std::max(OverlaysUsed, slot + 1);
    else
        while (OverlaysUsed > 0 && !Overlays[OverlaysUsed - 1].Pipeline)
            OverlaysUsed--;
}

bool VKRenderer::SetOverlayPicture(int pic, const u8* rgba, int w, int h)
{
    if (pic < 0 || pic >= kOverlayPictures || !rgba || w <= 0 || h <= 0 || w > 2048 || h > 1024)
        return false;
    OverlayPicture& p = OverlayPics[pic];
    p.Pending.assign(rgba, rgba + (size_t)w * h * 4);
    p.W = w;
    p.H = h;
    OverlayPicsPending = true;
    // the lines under the boxes that show it change with it
    const u64 v = ++OverlaySeq;
    for (int i = 0; i < OverlaysUsed; i++)
        if (Overlays[i].Pic == pic)
            MarkOverlayLines(Overlays[i], v);
    return true;
}

void VKRenderer::DropOverlayPicture(int pic)
{
    if (pic < 0 || pic >= kOverlayPictures)
        return;
    OverlayPicture& p = OverlayPics[pic];
    if (p.Img)
    {
        Desc.Forget(p.Img.View);
        Sched.DestroyImage(p.Img);
    }
    p = OverlayPicture {};
}

int VKRenderer::PanelOverlays(const VkViewport& screen, int quarters, PanelOverlayQuad* out, int max)
{
    if (!OverlaysUsed || !out || max <= 0 || screen.width < 1.0f || screen.height < 1.0f)
        return 0;
    Sched.EndPass();
    UploadOverlayPictures();
    const bool turned = quarters == 2;
    const bool quarter = quarters == 1 || quarters == 3;
    // (the upright screen's width: across the rectangle, or down it on a quarter turn)
    const float upW = quarter ? screen.height : screen.width;
    const float sf = (float)std::max(ScaleFactor, 1);
    // the screen's own pixels per DS pixel, and as a whole number for the pixel font
    const float ds = upW / 256.0f;
    const float unit = std::max(1.0f, floorf(ds + 0.5f));
    // (the screen's rectangle in the target, whole pixels)
    const int sx0 = (int)ceilf(screen.x - 0.001f), sy0 = (int)ceilf(screen.y - 0.001f);
    const int sx1 = (int)floorf(screen.x + screen.width + 0.001f), sy1 = (int)floorf(screen.y + screen.height + 0.001f);
    int n = 0;
    for (int oi = 0; oi < OverlaysUsed && n < max; oi++)
    {
        const OverlayDraw& od = Overlays[oi];
        if (!od.Pipeline)
            continue;
        PanelOverlayQuad& q = out[n];
        q = PanelOverlayQuad {};
        if (od.Pic >= 0)
        {
            if (od.Pic >= kOverlayPictures || !OverlayPics[od.Pic].Ready || !OverlayPicSetLayout)
                continue;
            DescriptorCache::Binding pb0 = TexBinding(OverlayPics[od.Pic].Img.View,
                GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, false, true));
            q.Set = Desc.Get(OverlayPicSetLayout, &pb0, 1);
            if (!q.Set)
                continue;
        }
        // the box on the upright screen, in the screen's pixels from its top left
        float bx, by, bw, bh;
        if (od.PanelW > 0.0f && od.PanelH > 0.0f)
        {
            const float k = od.PanelRef > 0.0f ? upW / od.PanelRef : 1.0f;
            bx = od.PanelX * k;
            by = od.PanelY * k;
            bw = od.PanelW * k;
            bh = od.PanelH * k;
        }
        else if (od.FontGrid)
        {
            bx = (float)od.X / sf * unit;
            by = (float)od.Y / sf * unit;
            bw = (float)od.W / sf * unit;
            bh = (float)od.H / sf * unit;
        }
        else
        {
            const float k = ds / sf;
            bx = (float)od.X * k;
            by = (float)od.Y * k;
            bw = (float)od.W * k;
            bh = (float)od.H * k;
        }
        // whole pixels: a picture drawn at the panel's pixels then samples its texel centres
        int iw = std::max(1, (int)lrintf(bw)), ih = std::max(1, (int)lrintf(bh));
        int ix = (int)lrintf(bx), iy = (int)lrintf(by);
        if (turned)
        {
            ix = (sx1 - sx0) - ix - iw;
            iy = (sy1 - sy0) - iy - ih;
        }
        else if (quarter)
        {
            // the upright box into the rectangle as it scans (upright width = its height)
            const int ux = ix, uy = iy, uw = iw, uh = ih;
            if (quarters == 1)
            {
                ix = uy;
                iy = (sy1 - sy0) - (ux + uw);
            }
            else
            {
                ix = (sx1 - sx0) - (uy + uh);
                iy = ux;
            }
            iw = uh;
            ih = uw;
        }
        ix += sx0;
        iy += sy0;
        const int x0 = std::max(ix, sx0), x1 = std::min(ix + iw, sx1);
        const int y0 = std::max(iy, sy0), y1 = std::min(iy + ih, sy1);
        if (x1 <= x0 || y1 <= y0)
            continue;
        if (od.Pic >= 0)
            Sched.UseSampled(OverlayPics[od.Pic].Img);
        q.Pipeline = od.Pipeline;
        q.Layout = od.Layout;
        q.Vp = {(float)ix, (float)iy, (float)iw, (float)ih, 0.0f, 1.0f};
        q.Clip = {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}};
        q.PushBytes = std::min<u32>(od.PushBytes, sizeof(q.Push));
        memcpy(q.Push, od.Push, sizeof(q.Push));
        q.Push[0] = (q.Push[0] & ~7u) | (turned ? 1u : 0u) | (quarters == 1 ? 2u : 0u) | (quarters == 3 ? 4u : 0u);
        n++;
    }
    return n;
}

void VKRenderer::RecordPanelOverlays(VkCommandBuffer cmd, const PanelOverlayQuad* q, int n)
{
    VkPipeline bound = VK_NULL_HANDLE;
    for (int i = 0; i < n; i++)
    {
        const PanelOverlayQuad& b = q[i];
        if (b.Pipeline != bound)
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, b.Pipeline);
            bound = b.Pipeline;
        }
        vkCmdSetViewport(cmd, 0, 1, &b.Vp);
        vkCmdSetScissor(cmd, 0, 1, &b.Clip);
        if (b.Set)
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, b.Layout, 0, 1, &b.Set, 0, nullptr);
        if (b.PushBytes)
            vkCmdPushConstants(cmd, b.Layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, b.PushBytes,
                               b.Push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
}

void VKRenderer::UploadOverlayPictures()
{
    if (!OverlayPicsPending)
        return;
    OverlayPicsPending = false;
    for (OverlayPicture& p : OverlayPics)
    {
        if (p.Pending.empty())
            continue;
        if (p.Img && (p.Img.Width < (u32)p.W || p.Img.Height < (u32)p.H))
        {
            // outgrown: a larger one (the old one goes once the frames that show it are done)
            Desc.Forget(p.Img.View);
            Sched.DestroyImage(p.Img);
        }
        if (!p.Img)
        {
            ImageDesc d;
            d.Format = VK_FORMAT_R8G8B8A8_UNORM;
            d.Width = (u32)p.W;
            d.Height = (u32)p.H;
            d.Layers = 1;
            d.Usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            if (!Sched.CreateImage(p.Img, d))
            {
                p.Pending.clear();
                p.Ready = false;
                continue;
            }
        }
        Sched.EndPass();
        Sched.Upload(p.Img, 0, 0, 0, (u32)p.W, (u32)p.H, p.Pending.data(), 4);
        p.Pending.clear();
        p.Pending.shrink_to_fit();
        p.Ready = true;
    }
}

void VKRenderer::ForgetFusedTargets()
{
    if (FusedTargets)
        for (int i = 0; i < kFusedTargets; i++)
            FusedTargets[i] = FusedTarget {};
}

VKRenderer::FusedTarget* VKRenderer::FusedKeepTarget()
{
    if (!FusedTargets)
        FusedTargets.reset(new FusedTarget[kFusedTargets]);
    FusedTarget* ft = nullptr;
    for (int i = 0; i < kFusedTargets && !ft; i++)
        if (FusedTargets[i].Img == DirectTarget->Img)
            ft = &FusedTargets[i];
    if (!ft)
    {
        ft = &FusedTargets[0];
        for (int i = 1; i < kFusedTargets; i++)
            if (FusedTargets[i].Used < ft->Used)
                ft = &FusedTargets[i];
        *ft = FusedTarget {};
        ft->Img = DirectTarget->Img;
    }
    ft->Used = ++FusedTargetUse;

    // written by something else since, or placed differently: nothing is known
    const int fs = OutScale ? OutScale : ScaleFactor;
    bool known = ft->Serial == DirectTarget->Serial && ft->Scale == fs &&
                 ft->Width == DirectTarget->Width && ft->Height == DirectTarget->Height;
    for (int s = 0; s < 2; s++)
        known = known && ft->Row[s] == DirectRow[s] && ft->Rotate[s] == DirectRotate[s];
    if (!known)
    {
        memset(ft->Valid, 0, sizeof(ft->Valid));
        ft->Scale = fs;
        ft->Width = DirectTarget->Width;
        ft->Height = DirectTarget->Height;
        for (int s = 0; s < 2; s++)
        {
            ft->Row[s] = DirectRow[s];
            ft->Rotate[s] = DirectRotate[s];
        }
    }

    if (DirectFresh)
    {
        DirectFresh = false;
        bool any = false;
        for (int s = 0; s < 2; s++)
            for (int l = 0; l < 192; l++)
                any |= ft->Valid[s][l];
        if (any)
        {
            // the target comes back with its contents
            if (DirectForeign)
            {
                Sched.EndPass();
                Sched.FlushBarriers();
                Sched.Rec().Invalidate();
                Sched.Record([image = DirectTarget->Img, family = Ctx.QueueFamily](VkCommandBuffer cmd)
                {
                    VkImageMemoryBarrier2 acq {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
                    acq.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
                    acq.srcAccessMask = 0;
                    acq.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                    acq.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                    acq.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
                    acq.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                    acq.srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
                    acq.dstQueueFamilyIndex = family;
                    acq.image = image;
                    acq.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                    VkDependencyInfo dep {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                    dep.imageMemoryBarrierCount = 1;
                    dep.pImageMemoryBarriers = &acq;
                    vkCmdPipelineBarrier2(cmd, &dep);
                });
                DirectTarget->Layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            }
            else
            {
                DirectTarget->Layout = DirectSaved.Layout;
                DirectTarget->Stages = DirectSaved.Stages;
                DirectTarget->Access = DirectSaved.Access;
                DirectTarget->Written = DirectSaved.Written;
                DirectTarget->VisibleStages = DirectSaved.VisibleStages;
                DirectTarget->VisibleAccess = DirectSaved.VisibleAccess;
                DirectTarget->WriteStages = DirectSaved.WriteStages;
                DirectTarget->WriteAccess = DirectSaved.WriteAccess;
            }
        }
    }
    return ft;
}

void VKRenderer::LogKeepStats()
{
    auto rendA = static_cast<VKRenderer2D*>(Rend2D_A.get());
    auto rendB = static_cast<VKRenderer2D*>(Rend2D_B.get());
    const auto& a = rendA->KeepCount;
    const auto& b = rendB->KeepCount;
    Log(LogLevel::Info, "keep: frames %llu | fused lines same %llu rect %llu full %llu passes %llu tiles %llu | "
        "A journal %llu/%llu obj %llu/%llu oam %llu resolve %llu/%llu blank %llu | B journal %llu/%llu obj %llu/%llu oam %llu resolve %llu/%llu blank %llu (kept/drawn) | "
        "sections of several hi-res layers: A full %llu two source %llu, B full %llu two source %llu | "
        "sections with a capture shown by sprites as source: A %llu B %llu | "
        "sections whose capture source shows as it is: A %llu B %llu, lines composed so %llu, of them straight %llu\n",
        (unsigned long long)FusedCount.Frames, (unsigned long long)FusedCount.Same, (unsigned long long)FusedCount.Rect,
        (unsigned long long)FusedCount.Full, (unsigned long long)FusedCount.Passes, (unsigned long long)FusedCount.Tiles,
        (unsigned long long)a.JournalKept, (unsigned long long)a.JournalDrawn, (unsigned long long)a.OBJKept, (unsigned long long)a.OBJDrawn,
        (unsigned long long)a.OAMSame, (unsigned long long)a.ResolveKept, (unsigned long long)a.ResolveDrawn, (unsigned long long)a.Blank,
        (unsigned long long)b.JournalKept, (unsigned long long)b.JournalDrawn, (unsigned long long)b.OBJKept, (unsigned long long)b.OBJDrawn,
        (unsigned long long)b.OAMSame, (unsigned long long)b.ResolveKept, (unsigned long long)b.ResolveDrawn, (unsigned long long)b.Blank,
        (unsigned long long)a.FullDrawn, (unsigned long long)a.DualDrawn, (unsigned long long)b.FullDrawn, (unsigned long long)b.DualDrawn,
        (unsigned long long)a.SpriteSrc, (unsigned long long)b.SpriteSrc,
        (unsigned long long)a.PlainSrc, (unsigned long long)b.PlainSrc,
        (unsigned long long)(FusedCount.PlainLines + FusedCount.StraightLines), (unsigned long long)FusedCount.StraightLines);
}

bool VKRenderer::TakeDirectComposed()
{
    bool ret = DirectComposed;
    DirectComposed = false;
    DirectTarget = nullptr;
    return ret;
}

void VKRenderer::ComposeFused(int l0, int l1, bool last)
{
    if (l1 <= l0)
        return;

    auto rendA = static_cast<VKRenderer2D*>(Rend2D_A.get());
    auto rendB = static_cast<VKRenderer2D*>(Rend2D_B.get());
    VKRenderer2D* rend[2] = {rendA, rendB};

    if (!FPOutputTex[BackBuffer] || !FusedAuxTex || !CaptureOutput256Tex)
        return;

    Image* tex3d = OutputTex3D;
    if (!tex3d || !*tex3d)
        tex3d = &rendA->NullTex;

    // the scale the frame is composed at: the renderer's, or the 3D scene's
    // lower one in a direct target (see SetOutputFollowsLayer())
    // (no more than the frontend's limit, SetOutputMost(): held in OutScale
    // for the rest of the frame, the kept target's scale included)
    if (DynPlaneLive && OutMostScale > 0 && OutScale > OutMostScale)
        OutScale = OutMostScale;
    const int fs = (DirectTarget && OutScale) ? OutScale : ScaleFactor;
    const int fw = 256 * fs, fh = 192 * fs;

    VkSampler edge = GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    VkSampler repeat = GetSampler(VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    VkSampler border = GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);

    // (the pipelines that draw the frontend's effect, made at its first frame)
    const bool fxPipes = DirectTarget && OutputFx.Mode != 0 && MakeFusedFxPipelines(FxKind(OutputFx.Mode));
    // what a line of a screen shows, see FusedOutputFS
    auto lineState = [&](int screen, int l, int& engine, FusedPush& pc) -> int
    {
        const sFusedLine& fl = FusedLines[l];
        bool swap = FinalPassConfig.uScreenSwap[l] != 0;
        // the top screen shows engine B unless the screens are swapped
        engine = ((screen == 0) != swap) ? 1 : 0;
        pc = FusedPush {};
        pc.Config = fs;
        // the frontend's effect, only where the lines go to its target
        if (DirectTarget && OutputFx.Mode != 0 && fxPipes)
        {
            pc.Config |= (OutputFx.Mode << 10) | (s32)((OutputFx.Key & 0x1FF) << 12);
            if (OutputFx.Mode == 1)
                for (int c = 0; c < 3; c++)
                    pc.FxGain[c] = OutputFx.Gain[c] * kFxOutScale;
        }

        u32 modes = fl.Modes;
        if (!((modes >> 4) & 1))
            return 0;
        u32 dispmode = engine ? ((modes >> 2) & 0x3) : (modes & 0x3);
        if (dispmode == 0)
            return 1;
        // master brightness all the way down or up: black or white whatever
        // the engine shows (FusedOutputFS MasterBrightness() with factor 16:
        // 0, or 63 as path 1 writes it)
        if (FusedBlank && (fl.Bright[engine] >> 8) >= 16)
        {
            const u32 mode = fl.Bright[engine] & 0xFF;
            if (mode == 2) return 0;
            if (mode == 1) return 1;
        }
        pc.Bright = (s32)fl.Bright[engine];
        if (engine == 0 && fl.AuxKind != 0)
        {
            pc.AuxLayer = (s32)fl.AuxLayer;
            pc.AuxFactor = fl.AuxFactor;
            return 1 + (int)fl.AuxKind;
        }
        const VKRenderer2D::sFusedSrc& fs = rend[engine]->FusedSrc[l];
        memcpy(pc.Src0, fs.S0, sizeof(pc.Src0));
        memcpy(pc.Src1, fs.S1, sizeof(pc.Src1));
        // S1[3] only matters to the display capture
        pc.Src1[3] = 0;
        switch (fs.S0[0])
        {
        case -1: memset(pc.Src0, 0, sizeof(pc.Src0)); memset(pc.Src1, 0, sizeof(pc.Src1)); return 5;
        case 0:
        {
            const auto& sc = rend[engine]->ScanlineConfig.uScanline[l];
            pc.Line3D[0] = sc.BGOffset[0][0];
            // the line taken out: the 3D layer's offset is the line itself
            pc.Line3D[1] = sc.BGOffset[0][1] - l;
            pc.Line3D[2] = sc.BGMosaicEnable[0] ? 1 : 0;
            pc.Line3D[3] = sc.MosaicSize[0];
            return 6;
        }
        case 4: memset(pc.Src0, 0, sizeof(pc.Src0)); memset(pc.Src1, 0, sizeof(pc.Src1)); return 8;
        case 5:
            // a display capture shown by sprites in place: read like a
            // capture BG drawn 1:1 whose reference point is the capture
            // pixel under the screen's first pixel (the row is in Src0[3]);
            // sprite mosaic never applies to these sprites
            pc.Line3D[0] = fs.SprX * 256;
            pc.Line3D[1] = 0;
            pc.Line3D[2] = 0;
            pc.Line3D[3] = 0;
            return (fs.Plain == 2) ? 11 : fs.Plain ? 10 : 9;
        default:
        {
            // A capture BG drawn 1:1 (matrix 256, 0, 0, 256): its reference
            // point goes down one line per line, so with the line taken out
            // the lines of an untouched layer share one value and the screen
            // is one draw that reads nothing per line (as path 6 does for
            // the 3D layer). The sums are the same numbers either way
            const int bg = fs.S0[0];
            const auto& sc = rend[engine]->ScanlineConfig.uScanline[l];
            const s32* rs = sc.BGRotscale[bg - 2];
            if (!FusedCapStraight || rs[0] != 256 || rs[1] != 0 || rs[2] != 0 || rs[3] != 256)
                return 7;
            pc.Line3D[0] = sc.BGOffset[bg][0];
            pc.Line3D[1] = sc.BGOffset[bg][1] - 256 * l;
            pc.Line3D[2] = sc.BGMosaicEnable[bg] ? 1 : 0;
            pc.Line3D[3] = sc.MosaicSize[0];
            // Path 10 reads the 256 wide capture layer only, never mosaic, and
            // never clamps: a BG that clamps takes it when no subpixel of the
            // line can lie outside it. The subpixels of DS pixel (x, l) lie at
            // least half a subpixel inside it, so with the reference point
            // (8.8) at or past the BG's top left corner and the line's 256
            // pixels and its one row ending at or before the far edge, none
            // does (BGCaptureStraightFetch(): the row adds S0[3], the edges
            // are at S1[0], S1[1])
            if (fs.Plain && fs.S0[1] != 7 && !pc.Line3D[2])
            {
                const s32 rx = sc.BGOffset[bg][0];
                const s32 ry = sc.BGOffset[bg][1] + 256 * fs.S0[3];
                if (!pc.Src1[2] || (rx >= 0 && rx + 256 * 256 <= 256 * fs.S1[0] && ry >= 0 && ry + 256 <= 256 * fs.S1[1]))
                {
                    pc.Src1[2] = 0;
                    return (fs.Plain == 2) ? 11 : 10;
                }
            }
            return 9;
        }
        }
    };

    // the runs of lines with the same state, per screen
    struct Run
    {
        int L0, L1, Engine, Path;
        FusedPush PC;
    };
    Run runs[2][192];
    int numruns[2] = {0, 0};
    bool use1x = false;
    for (int screen = 0; screen < 2; screen++)
    {
        for (int l = l0; l < l1; )
        {
            Run& r = runs[screen][numruns[screen]++];
            r.Path = lineState(screen, l, r.Engine, r.PC);
            r.L0 = l;
            for (l++; l < l1; l++)
            {
                int e2;
                FusedPush pc2;
                if (lineState(screen, l, e2, pc2) != r.Path || e2 != r.Engine || memcmp(&r.PC, &pc2, sizeof(pc2)) != 0)
                    break;
            }
            r.L1 = l;
            if (Fused1x && FusedPathUses1x(r.Path))
                use1x = true;
            if (r.Path == 10)
                FusedCount.PlainLines += (u64)(r.L1 - r.L0);
            else if (r.Path == 11)
                FusedCount.StraightLines += (u64)(r.L1 - r.L0);
        }
    }


    // ---- what to draw ----
    // per screen and block of 4 lines, the tiles (4 DS pixels wide, a bit
    // each) the passes below write; everything unless the target keeps lines
    u64 need[2][48];
    for (auto& n : need)
        for (u64& m : n)
            m = ~(u64)0;
    FusedTarget* ft = (DirectTarget && FusedKeep) ? FusedKeepTarget() : nullptr;
    DirectFresh = false;
    FusedLineKey* keys = nullptr;
    bool everything = true;
    if (ft)
    {
        if (!FusedKeyScratch)
            FusedKeyScratch.reset(new FusedLineKey[2 * 192]);
        keys = FusedKeyScratch.get();
        for (int screen = 0; screen < 2; screen++)
        {
            // the lines' keys
            for (int i = 0; i < numruns[screen]; i++)
            {
                const Run& r = runs[screen][i];
                for (int l = r.L0; l < r.L1; l++)
                {
                    FusedLineKey& k = keys[screen * 192 + l];
                    memset(&k, 0, sizeof(k));
                    k.Path = r.Path;
                    k.Engine = r.Engine;
                    k.PC = r.PC;
                    // (boxes drawn on the panel by the frontend are no part of the lines)
                    k.Overlay = (screen == 0 && OverlayInPass()) ? OverlayLineVer[l] : 0;
                    switch (r.Path)
                    {
                    case 0:
                    case 1:
                        break;
                    case 6:
                        k.Img3D = tex3d->Img;
                        k.Serial3D = tex3d->Serial;
                        k.Mosaic = rendA->MosaicTex->Serial;
                        [[fallthrough]];
                    case 5:
                        k.Resolve = rend[r.Engine]->ResolveLineVer[l];
                        break;
                    default:
                        // not tracked: a value no key had
                        k.Resolve = Sched.NextSerial();
                        break;
                    }
                }
            }

            // each line: kept, drawn again, or drawn again in the tiles the
            // 3D layer changed in (the key differs in the layer's Serial
            // alone and the layer is shown in place: no offset, no mosaic)
            enum { Same = 0, Tiles, All };
            u8 cls[192];
            u64 from3d = 0;
            VkImage fromimg3d = VK_NULL_HANDLE;
            bool have3d = false, tilesok = true;
            for (int l = l0; l < l1; l++)
            {
                const FusedLineKey& k = keys[screen * 192 + l];
                const FusedLineKey& o = ft->Keys[screen][l];
                cls[l] = All;
                if (!ft->Valid[screen][l])
                    continue;
                if (memcmp(&k, &o, sizeof(k)) == 0)
                {
                    cls[l] = Same;
                    continue;
                }
                if (k.Path != 6 || o.Path != 6 || tex3d != OutputTex3D ||
                    k.PC.Line3D[0] != 0 || k.PC.Line3D[1] != 0 || k.PC.Line3D[2] != 0 ||
                    k.PC.Src1[0] != 256 || k.PC.Src1[1] != 192)
                    continue;
                // (the layer may be the 3D renderer's other colour buffer
                // by now: it knows the tiles between the two as well)
                FusedLineKey t = o;
                t.Serial3D = k.Serial3D;
                t.Img3D = k.Img3D;
                if (memcmp(&k, &t, sizeof(k)) != 0)
                    continue;
                if (have3d && (from3d != o.Serial3D || fromimg3d != o.Img3D))
                    tilesok = false;
                from3d = o.Serial3D;
                fromimg3d = o.Img3D;
                have3d = true;
                cls[l] = Tiles;
            }
            u64 rows3d[48] {};
            if (have3d)
                tilesok = tilesok && static_cast<VKRenderer3D*>(Rend3D.get())->OutputTilesSince(tex3d->Img, fromimg3d, from3d, rows3d);
            for (int b = l0 / 4; b * 4 < l1; b++)
            {
                u8 c = Same;
                for (int l = std::max(b * 4, l0); l < std::min(b * 4 + 4, l1); l++)
                {
                    c = std::max(c, cls[l]);
                    if (cls[l] == Same) FusedCount.Same++;
                    else if (cls[l] == Tiles && tilesok) FusedCount.Rect++;
                    else FusedCount.Full++;
                }
                need[screen][b] = (c == Same) ? 0 : (c == Tiles && tilesok) ? rows3d[b] : ~(u64)0;
                everything = everything && need[screen][b] == ~(u64)0;
            }
        }
    }

    // (the lines drawn, for the frontend that copies a tracked target on:
    // DirectDrawnLines())
    if (DirectTarget && DirectTracked)
        for (int screen = 0; screen < 2; screen++)
            for (int l = l0; l < l1; l++)
                if (everything || need[screen][l / 4])
                    DirectDrawn[screen][l >> 6] |= (u64)1 << (l & 63);

    // the rectangles of each screen: blocks in a row with the same tiles,
    // one rectangle per run of tiles (lines la..lb, DS pixels xa..xb). Too
    // many: one rectangle over all the rows that have any
    struct Piece { int La, Lb, Xa, Xb; };
    enum { kMaxPieces = 12 };
    Piece pieces[2][kMaxPieces];
    int numpieces[2] = {0, 0};
    bool anyneed = false;
    for (int screen = 0; screen < 2 && !everything; screen++)
    {
        int first = -1, lastb = -1;
        bool over = false;
        for (int b = l0 / 4; b * 4 < l1; )
        {
            const u64 m = need[screen][b];
            int e = b + 1;
            while (e * 4 < l1 && need[screen][e] == m)
                e++;
            if (m)
            {
                if (first < 0) first = b;
                lastb = e;
                for (int x = 0; x < 64; )
                {
                    if (!((m >> x) & 1)) { x++; continue; }
                    int xe = x + 1;
                    while (xe < 64 && ((m >> xe) & 1))
                        xe++;
                    if (numpieces[screen] < kMaxPieces)
                        pieces[screen][numpieces[screen]++] = {std::max(b * 4, l0), std::min(e * 4, l1), x * 4, xe * 4};
                    else
                        over = true;
                    x = xe;
                }
            }
            b = e;
        }
        if (over)
        {
            for (int b = first; b < lastb; b++)
                need[screen][b] = ~(u64)0;
            pieces[screen][0] = {std::max(first * 4, l0), std::min(lastb * 4, l1), 0, 256};
            numpieces[screen] = 1;
        }
        anyneed = anyneed || numpieces[screen] > 0;
    }
    auto lineNeeded = [&](int screen, int l) { return need[screen][l / 4] != 0; };
    auto keepKeys = [&]()
    {
        if (!ft)
            return;
        for (int screen = 0; screen < 2; screen++)
        {
            for (int l = l0; l < l1; l++)
            {
                ft->Keys[screen][l] = keys[screen * 192 + l];
                ft->Valid[screen][l] = true;
            }
        }
        ft->Serial = DirectTarget->Serial;
    };
    if (!everything && !anyneed)
    {
        // the target holds these lines of both screens
        keepKeys();
        if (last)
        {
            DirectComposed = true;
            DirectScaleDone = fs;
            DirectTarget = nullptr;
        }
        return;
    }
    use1x = false;
    for (int screen = 0; screen < 2; screen++)
        for (int i = 0; i < numruns[screen]; i++)
        {
            const Run& r = runs[screen][i];
            if (!Fused1x || !FusedPathUses1x(r.Path))
                continue;
            for (int l = r.L0; l < r.L1 && !use1x; l++)
                use1x = lineNeeded(screen, l);
        }

    // every scanline entry was written before the chunk holding it was drawn
    // and is not changed for the rest of the frame. The draws below only
    // cover lines l0..l1 and read only those rows: just they are copied
    static_assert(sizeof(rendA->ScanlineConfig) == 192 * 160, "ubScanlineConfig layout");
    const VkDeviceSize sclen = sizeof(rendA->ScanlineConfig);
    const size_t scrow = sizeof(rendA->ScanlineConfig.uScanline[0]);
    StreamAlloc ubo[2];
    for (;;)
    {
        u64 tick = Sched.CurrentTick();
        for (int e = 0; e < 2; e++)
        {
            ubo[e] = Sched.Stream(sclen, UniformAlign(Ctx));
            memcpy((u8*)ubo[e].Ptr + l0 * scrow, &rend[e]->ScanlineConfig.uScanline[l0], (l1 - l0) * scrow);
        }
        if (Sched.CurrentTick() == tick) break;
    }

    // one texture set per engine: its resolve image and compositor output,
    // and the DS resolution final image (the DS resolution pass, which
    // writes it, gets the engine's resolve colour there instead: unused).
    // The 3D layer (binding 2) comes with the sampler of the lines' wrap
    // mode (sFusedSrc::S1[2]), so path 6 has a single fetch for it.
    // the frontend's effect tiles, when they changed
    if (OutputFxDirty && FxTileTex)
    {
        OutputFxDirty = false;
        if (OutputFx.Mode == 2 && OutputFx.Tiles.size() == (size_t)FxTileLayers * FxTileSize * FxTileSize * 4)
        {
            // RGBA, or the red of each into the one channel image
            const int ch = FxTileOne ? 1 : 4;
            std::vector<u16> half(OutputFx.Tiles.size() / 4 * ch);
            for (size_t i = 0; i < half.size(); i++)
                half[i] = FxHalf(OutputFx.Tiles[FxTileOne ? i * 4 : i]);
            Image& tex = FxTileOne ? FxTileTex1 : FxTileTex;
            Sched.EndPass();
            for (int l = 0; l < FxTileLayers; l++)
                Sched.Upload(tex, (u32)l, 0, 0, FxTileSize, FxTileSize,
                             half.data() + (size_t)l * FxTileSize * FxTileSize * ch, 2 * ch);
        }
    }
    // the overlay boxes' pictures that came since the last frame, and what the boxes sample
    if (OverlaysUsed && OverlayInPass())
    {
        UploadOverlayPictures();
        for (int oi = 0; oi < OverlaysUsed; oi++)
        {
            const int pic = Overlays[oi].Pic;
            if (Overlays[oi].Pipeline && pic >= 0 && pic < kOverlayPictures && OverlayPics[pic].Ready)
                Sched.UseSampled(OverlayPics[pic].Img);
        }
    }
    // (fx: the set of the effect's pipelines, the tile as binding 11)
    auto engineSet = [&](int e, bool from1x, bool border3d, bool fx) -> VkDescriptorSet
    {
        Image* sampled[12] = {
            &rend[e]->ResolveTex, OutputTex2D[e], tex3d, tex3d,
            &CaptureOutput128Tex, &CaptureOutput256Tex, rendA->MosaicTex,
            &FusedAuxTex, &FusedAux1xTex, &rend[e]->ResolveColorTex,
            from1x ? &Final1xTex : &rend[e]->ResolveColorTex, FxTileOne ? &FxTileTex1 : &FxTileTex,
        };
        const int n = fx ? 12 : 11;
        // (a 3D layer drawn at the lower scale: nearest, or linear with
        // MELONDS_VK_DYNRES_FILTER=1)
        VkSampler smp3d = border3d ? border : repeat;
        if ((DynLinear || (OutLinear3D && DynPlaneLive)) && tex3d->Width != (u32)fw)
            smp3d = border3d ? GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, false, true)
                             : GetSampler(VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT, false, true);
        const VkSampler samplers[12] = {edge, edge, smp3d, border, repeat, repeat, edge, edge, repeat, edge, edge, repeat};
        DescriptorCache::Binding b1[12];
        for (int i = 0; i < n; i++)
        {
            if (i != 3)
                Sched.UseSampled(*sampled[i]);
            b1[i] = TexBinding(sampled[i]->View, samplers[i]);
        }
        return Desc.Get(fx ? FusedFxSetLayout1 : FusedSetLayout1, b1, n);
    };
    DescriptorCache::Binding b0 = UBOBinding(Sched.StreamBuffer(), sclen);
    VkDescriptorSet set0 = Desc.Get(FusedSetLayout0, &b0, 1);

    VkBuffer vb = StaticVtxBuf.Buf;
    VkDeviceSize vboff = RectVtxOffset;

    // DS resolution pass: the final colours of the lines (and DS pixels)
    // whose output pixels all show the same colour, so the output pass only
    // upscales them. Both screens in one image, screen s at rows 192*s.
    if (use1x)
    {
        VkDescriptorSet pre1[2] = {engineSet(0, false, false, false), engineSet(1, false, false, false)};

        PassDesc pass;
        pass.Name = "fused-1x";
        pass.Color[0] = &Final1xTex;
        pass.NumColor = 1;
        pass.Area = {{0, 0}, {256, 384}};
        // rows of lines the output pass computes itself are never read
        pass.LoadDiscard = true;
        Sched.BeginPass(pass);
        Recorder& cmd = Sched.Rec();
        cmd.BindVertexBuffers(0, 1, &vb, &vboff);
        for (int screen = 0; screen < 2; screen++)
        {
            int row = screen * 192;
            VkViewport vp {0.f, (float)row, 256.f, 192.f, 0.f, 1.f};
            cmd.SetViewport(0, 1, &vp);
            for (int i = 0; i < numruns[screen]; i++)
            {
                const Run& r = runs[screen][i];
                if (!FusedPathUses1x(r.Path))
                    continue;
                // (only the lines the output pass draws)
                for (int la = r.L0; la < r.L1; )
                {
                    if (!lineNeeded(screen, la)) { la++; continue; }
                    int lb = la + 1;
                    while (lb < r.L1 && lineNeeded(screen, lb))
                        lb++;
                    VkRect2D sc {{0, row + la}, {256u, (u32)(lb - la)}};
                    cmd.SetScissor(0, 1, &sc);
                    FusedPush pc = r.PC;
                    pc.Config = 1;
                    pc.Place[0] = 1;
                    pc.Place[1] = 0;
                    pc.Place[2] = 0;
                    pc.Place[3] = row;
                    cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, Fused1xPipelines[r.Path]);
                    VkDescriptorSet sets[2] = {set0, pre1[r.Engine]};
                    u32 dynoff = (u32)ubo[r.Engine].Offset;
                    cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, FusedLayout, 0, 2, sets, 1, &dynoff);
                    // (never the frontend's effect here: its factor is not pushed)
                    cmd.PushConstants(FusedLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                      offsetof(FusedPush, FxGain), &pc);
                    cmd.Draw(2*3, 1, 0, 0);
                    la = lb;
                }
            }
        }
        Sched.EndPass();
    }

    // [engine][3D layer with the border sampler]
    // (a frame with the effect draws every line with it: its sets throughout)
    VkDescriptorSet sets1[2][2] = {{engineSet(0, use1x, false, fxPipes), VK_NULL_HANDLE},
                                   {engineSet(1, use1x, false, fxPipes), VK_NULL_HANDLE}};
    for (int screen = 0; screen < 2; screen++)
    {
        for (int i = 0; i < numruns[screen]; i++)
        {
            const Run& r = runs[screen][i];
            if (r.Path == 6 && r.PC.Src1[2] && !sets1[r.Engine][1])
                sets1[r.Engine][1] = engineSet(r.Engine, use1x, true, fxPipes);
        }
    }

    // a screen's lines pa..pb in DS pixels xa..xb (a pass over just that
    // rectangle draws all of it)
    auto drawScreen = [&](int screen, int row, bool rotate, int pa, int pb, int xa, int xb)
    {
        Recorder& cmd = Sched.Rec();
        VkViewport vp {0.f, (float)row, (float)fw, (float)fh, 0.f, 1.f};
        cmd.SetViewport(0, 1, &vp);
        cmd.BindVertexBuffers(0, 1, &vb, &vboff);

        for (int i = 0; i < numruns[screen]; i++)
        {
            const Run& r = runs[screen][i];
            int l0 = std::max(r.L0, pa), l = std::min(r.L1, pb);
            if (l <= l0)
                continue;
            FusedPush pc = r.PC;
            bool from1x = use1x && FusedPathUses1x(r.Path);

            // a rotated screen shows line l at the mirrored rows (and pixels)
            int y0 = rotate ? (192 - l) : l0;
            int x0 = rotate ? (256 - xb) : xa;
            VkRect2D sc {{x0 * fs, row + (y0 * fs)}, {(u32)((xb - xa) * fs), (u32)((l - l0) * fs)}};
            cmd.SetScissor(0, 1, &sc);
            pc.Config |= (screen << 8) | ((rotate ? 1 : 0) << 9);
            pc.Place[0] = FusedFragCoord ? 1 : 0;
            pc.Place[1] = rotate ? 1 : 0;
            pc.Place[2] = 0;
            pc.Place[3] = row;
            // (the effect's tile: from the screen's top left, the screen's
            // layer at this scale, see OutputGain() in FusedOutputFS)
            if (((pc.Config >> 10) & 3) == 2)
            {
                pc.FxGain[0] = -(float)pc.Place[2] * (1.0f / FxTileSize);
                pc.FxGain[1] = -(float)pc.Place[3] * (1.0f / FxTileSize);
                pc.FxGain[2] = (float)(screen * 4 + std::clamp(fs, 1, 4) - 1);
                pc.FxGain[3] = 0.0f;
            }
            // (the effect's own pipelines for lines that carry it, by its mode)
            const int fxMode = (pc.Config >> 10) & 3;
            const bool fx = fxMode == 1 || fxMode == 2;
            const int fm = fx ? FxKind(fxMode) - 1 : 0;
            VkPipeline pipe = from1x ? (fx ? FusedFxFrom1xPipelines[fm] : FusedFrom1xPipelines)[r.Path]
                                     : (fx ? FusedFxPipelines[fm] : FusedPipelines)[r.Path];
            if (FusedPathPerBright(r.Path))
            {
                // mode 3 changes nothing, like 0
                int bright = r.PC.Bright & 0xFF;
                pipe = (fx ? FusedFxBrightPipelines[fm] : FusedBrightPipelines)[r.Path][bright < 3 ? bright : 0];
            }
            cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            VkDescriptorSet sets[2] = {set0, sets1[r.Engine][(r.Path == 6 && r.PC.Src1[2]) ? 1 : 0]};
            u32 dynoff = (u32)ubo[r.Engine].Offset;
            // (the effect's pipelines have a layout of their own: its tile, its values)
            const VkPipelineLayout layout = fx ? FusedFxLayout : FusedLayout;
            cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, sets, 1, &dynoff);
            cmd.PushConstants(layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                              fx ? (u32)sizeof(pc) : (u32)offsetof(FusedPush, FxGain), &pc);
            cmd.Draw(2*3, 1, 0, 0);
        }

        // the frontend's overlay boxes over the top screen, in the rows of this chunk only
        for (int oi = 0; screen == 0 && OverlayInPass() && oi < OverlaysUsed; oi++)
        {
            const OverlayDraw& od = Overlays[oi];
            if (!od.Pipeline)
                continue;
            VkDescriptorSet picSet = VK_NULL_HANDLE;
            if (od.Pic >= 0)
            {
                // (a box whose picture is not there (yet) draws nothing)
                if (od.Pic >= kOverlayPictures || !OverlayPics[od.Pic].Ready || !OverlayPicSetLayout)
                    continue;
                DescriptorCache::Binding pb0 = TexBinding(OverlayPics[od.Pic].Img.View,
                    GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, false, true));
                picSet = Desc.Get(OverlayPicSetLayout, &pb0, 1);
                if (!picSet)
                    continue;
            }
            // (the box is given in pixels of the renderer's scale)
            const int bx = od.X * fs / ScaleFactor, by = od.Y * fs / ScaleFactor;
            const int bw = od.W * fs / ScaleFactor, bh = od.H * fs / ScaleFactor;
            const int ox = rotate ? fw - bx - bw : bx;
            const int oy = row + (rotate ? fh - by - bh : by);
            const int c0 = row + (rotate ? (192 - pb) : pa) * fs;
            const int c1 = c0 + (pb - pa) * fs;
            const int d0 = (rotate ? (256 - xb) : xa) * fs;
            const int d1 = d0 + (xb - xa) * fs;
            const int y0 = std::max(oy, c0), y1 = std::min(oy + bh, c1);
            const int x0 = std::max(ox, d0), x1 = std::min(ox + bw, d1);
            if (y1 > y0 && x1 > x0 && bw > 0 && bh > 0)
            {
                VkViewport ovp {(float)ox, (float)oy, (float)bw, (float)bh, 0.f, 1.f};
                cmd.SetViewport(0, 1, &ovp);
                VkRect2D osc {{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}};
                cmd.SetScissor(0, 1, &osc);
                cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, od.Pipeline);
                if (picSet)
                    cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, od.Layout, 0, 1, &picSet, 0, nullptr);
                u32 push[32];
                memcpy(push, od.Push, sizeof(push));
                push[0] = (push[0] & ~1u) | (rotate ? 1u : 0u);
                cmd.PushConstants(od.Layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                  std::min<u32>(od.PushBytes, sizeof(push)), push);
                cmd.Draw(3, 1, 0, 0);
            }
        }
    };

    // the rows of lines [l0, l1) on a screen (a rotated screen shows them mirrored)
    auto chunkArea = [&](int row, bool rotate) -> VkRect2D
    {
        int y0 = rotate ? (192 - l1) : l0;
        return {{0, row + (y0 * fs)}, {(u32)fw, (u32)((l1 - l0) * fs)}};
    };
    const bool whole = (l0 == 0) && (l1 == 192);

    if (DirectTarget && !everything)
    {
        // a pass per rectangle, over its pixels only: the rest of the target
        // stays as the passes before left it
        for (int screen = 0; screen < 2; screen++)
        {
            const bool rotate = DirectRotate[screen];
            for (int i = 0; i < numpieces[screen]; i++)
            {
                const Piece& pc = pieces[screen][i];
                const int y0 = rotate ? (192 - pc.Lb) : pc.La;
                const int x0 = rotate ? (256 - pc.Xb) : pc.Xa;
                PassDesc pass;
                pass.Name = "fused";
                pass.Color[0] = DirectTarget;
                pass.NumColor = 1;
                pass.Area = {{x0 * fs, DirectRow[screen] + (y0 * fs)},
                             {(u32)((pc.Xb - pc.Xa) * fs), (u32)((pc.Lb - pc.La) * fs)}};
                pass.LoadDiscard = true;
                Sched.BeginPass(pass);
                drawScreen(screen, DirectRow[screen], rotate, pc.La, pc.Lb, pc.Xa, pc.Xb);
                Sched.EndPass();
                FusedCount.Passes++;
                FusedCount.Tiles += (u64)((pc.Xb - pc.Xa) / 4) * (u64)((pc.Lb - pc.La + 3) / 4);
            }
        }
        keepKeys();
        if (last)
        {
            DirectComposed = true;
            DirectScaleDone = fs;
            DirectTarget = nullptr;
        }
        return;
    }

    if (DirectTarget)
    {
        if (whole)
        {
            // both screens in one pass over the whole image (the frontend checked
            // that they cover it exactly)
            PassDesc pass;
            pass.Name = "fused";
            pass.Color[0] = DirectTarget;
            pass.NumColor = 1;
            pass.Area = {{0, 0}, {DirectTarget->Width, DirectTarget->Height}};
            pass.LoadDiscard = true;
            Sched.BeginPass(pass);
            drawScreen(0, DirectRow[0], DirectRotate[0], 0, 192, 0, 256);
            drawScreen(1, DirectRow[1], DirectRotate[1], 0, 192, 0, 256);
            Sched.EndPass();
            FusedCount.Passes++;
            FusedCount.Tiles += 2 * 64 * 48;
        }
        else
        {
            // a pass per screen over the rows of these lines only: what the
            // passes of the other lines of the frame wrote stays
            for (int screen = 0; screen < 2; screen++)
            {
                PassDesc pass;
                pass.Name = "fused";
                pass.Color[0] = DirectTarget;
                pass.NumColor = 1;
                pass.Area = chunkArea(DirectRow[screen], DirectRotate[screen]);
                pass.LoadDiscard = true;
                Sched.BeginPass(pass);
                drawScreen(screen, DirectRow[screen], DirectRotate[screen], l0, l1, 0, 256);
                Sched.EndPass();
                FusedCount.Passes++;
                FusedCount.Tiles += (u64)64 * (u64)((l1 - l0 + 3) / 4);
            }
        }
        keepKeys();
        if (last)
        {
            DirectComposed = true;
            DirectScaleDone = fs;
            DirectTarget = nullptr;
        }
        return;
    }

    for (int screen = 0; screen < 2; screen++)
    {
        // MELONDS_VK_ROTTEST=1 (testing): the top screen comes out rotated
        // by 180 degrees, drawn as for a panel mounted upside down
        static const bool rottest = getenv("MELONDS_VK_ROTTEST") != nullptr;
        const bool rotate = rottest && (screen == 0);
        PassDesc pass;
        pass.Name = "fused";
        pass.Color[0] = &FPOutputTex[BackBuffer];
        pass.ColorLayer[0] = screen;
        pass.NumColor = 1;
        pass.Area = whole ? VkRect2D {{0, 0}, {(u32)fw, (u32)fh}} : chunkArea(0, rotate);
        pass.LoadDiscard = true;
        Sched.BeginPass(pass);
        drawScreen(screen, 0, rotate, l0, l1, 0, 256);
    }
    Sched.EndPass();
    if (last)
        FusedWroteOutput = true;
}

bool VKRenderer::FusedShowsEngineA() const
{
    // the lines composed so far, then the rest as RenderScreen() will set them
    for (int l = 0; l < LastLine; l++)
    {
        u32 modes = FusedLines[l].Modes;
        if (((modes >> 4) & 1) && (modes & 0x3) == 1)
            return true;
    }
    return LastLine < 192 && GPU.ScreensEnabled && ((DispCntA >> 16) & 0x3) == 1;
}

void VKRenderer::VBlank()
{
    Catch(false, Why2D_Frame);
    Draw2DFrame = false;
    if (Draw2DFrameLog) [[unlikely]]
    {
        u64 w = 0, h = 0;
        for (int i = 0; i < Why2D_Count; i++)
        {
            w += Draw2DCount.WaitUs[i];
            h += Draw2DCount.HelpUs[i];
        }
        Log(LogLevel::Info, "draw2d frame %llu: waited %llu us (line 192 and frame end %llu, capture %llu, 3d %llu), drew %llu us here\n",
            (unsigned long long)Draw2DCount.Frames, (unsigned long long)(w - FrameLogWaitUs), (unsigned long long)(Draw2DCount.WaitUs[Why2D_Frame] - FrameLogFrameUs),
            (unsigned long long)(Draw2DCount.WaitUs[Why2D_Capture] - FrameLogCapUs), (unsigned long long)(Draw2DCount.WaitUs[Why2D_3D] - FrameLog3DUs),
            (unsigned long long)(h - FrameLogHelpUs));
        FrameLogWaitUs = w;
        FrameLogFrameUs = Draw2DCount.WaitUs[Why2D_Frame];
        FrameLogCapUs = Draw2DCount.WaitUs[Why2D_Capture];
        FrameLog3DUs = Draw2DCount.WaitUs[Why2D_3D];
        FrameLogHelpUs = h;
    }
    if (Draw2DStats && (++Draw2DCount.Frames % 600) == 0) [[unlikely]]
        LogDraw2DStats();
    Join3D();
    // the frame's polygons are latched (GPU3D::VBlank() ran): their scene is
    // prepared from now
    CapWaitUs = 0;
    static_cast<VKRenderer3D*>(Rend3D.get())->SpeculateScene();
    // with the fused output, engine A's 2D output is only sampled by the fused
    // pass on lines that display it. When no line does (VRAM display, FIFO
    // display or display off), only the display capture reads it: its VBlank
    // section is recorded after the frame was handed over, so the frame's
    // fence does not wait for GPU work the frame does not show
    //
    // Early readback: the CPU read a display capture back in the last frames
    // (Golden Sun DMAs its capture to main RAM at the start of every VBlank)
    // and this one has no source B (the 1x and hi-res draws then read
    // nothing either writes): engine A's lines, the 1x capture of the last
    // lines and its readback copy go to the GPU first, the frame's output
    // and hand over after them, the hi-res capture last as before. The same
    // commands in another order: what each pass reads is drawn before it
    // either way
    if (CapReadHot > 0)
        CapReadHot--;
    bool early = false;
    if (CapEarly && CapReadHot > 0 && GPU.CaptureEnable)
    {
        const u32 dstmode = (CaptureCnt >> 29) & 0x3;
        const u32 evb = std::min((CaptureCnt >> 8) & 0x1F, 16u);
        early = !(dstmode == 1 || (dstmode == 2 && evb > 0));
    }
    const bool deferA = !early && Defer2D && Fused && !FusedShowsEngineA();
    if (!deferA)
        Draw2D[0]->VBlank();
    Draw2D[1]->VBlank();

    RenderScreen(LastLine, 192);

    if (early)
    {
        DoCapture(LastCapLine, 192, true, CapPart_Low);
        Sched.Submit();
    }

    // the fused pass composes the lines as of now, like the final pass
    // above would have: before the capture of the last lines (it reads
    // nothing that capture writes, see DoCapture())
    FusedWroteOutput = false;
    if (Fused)
    {
        // the lines left, or all of them again (none for a frame nobody
        // sees, see SetFrameShown(): the capture below reads nothing of it)
        ComposeFused(FusedRecompose ? 0 : FusedTo, 192 * (int)!OutputSkip, true);
        SkipCount.Outputs += (u64)OutputSkip;
        FusedComposed = true;
    }
    // without the fused pass the final passes of RenderScreen() wrote it
    FPOutputValid[BackBuffer] = FPOutputTex[BackBuffer] && (!Fused || FusedWroteOutput);

    // GetOutput() promises a sampled layout: transition in this submission
    if (FPOutputTex[BackBuffer])
        Sched.UseSampled(FPOutputTex[BackBuffer]);

    // the output is complete: submitted ahead of the display capture, so the
    // frame's fence (and the flip the callback queues behind it) does not wait
    // for the capture, which only the next frames read. The callback's hand
    // over goes into the same command buffer and its submission is this one:
    // the last lines and the hand over reach the GPU with one queue submission
    // instead of two (MELONDS_VK_FOLD=0: two, for comparisons)
    static const bool fold = !(getenv("MELONDS_VK_FOLD") && getenv("MELONDS_VK_FOLD")[0] == '0');
    if (VBlankCallback)
    {
        const u64 outTick = fold ? Sched.BeginTick() : Sched.Submit();
        FPOutputTick[BackBuffer] = outTick;
        InVBlankCallback = true;
        VBlankCallback();
        InVBlankCallback = false;
        // a callback that handed nothing over leaves the output to submit
        if (Sched.HasRecorded() && Sched.CurrentTick() == outTick)
            Sched.Submit();

        // the frame's hand over completes first: without a dependency the GPU
        // runs what follows (the display capture, engine A's deferred lines)
        // alongside it and the frame's fence signals later
        Sched.WaitForPrevious();
    }
    else
        FPOutputTick[BackBuffer] = Sched.Submit();
    // (the frame's output is with the GPU: the scene ahead of it is timed
    // against this moment)
    static_cast<VKRenderer3D*>(Rend3D.get())->DynOutputSubmitted(FPOutputTick[BackBuffer]);

    if (deferA)
        Draw2D[0]->VBlank();

    if (GPU.CaptureEnable)
    {
        DoCapture(LastCapLine, 192, true, early ? CapPart_High : CapPart_Both);
        // the GPU starts on it while the CPU emulates the rest of the frame
        Sched.Submit();
        // (a capture of a still picture kept from a lower scale frame: made
        // at the full scale now, see CapAhead)
        if (CapAhead && CaptureFrameKey >= 0 && CapKeep[CaptureFrameKey].Scene >= 0) [[unlikely]]
            CaptureAhead(CaptureFrameKey);
    }

    LastLine = 0;
    LastCapLine = 0;
    CaptureFrameKey = -1;
    // (the frame's capture had the lazy form, see the exact read)
    CapFormStreak = (GPU.CaptureEnable && CapFrameCalls == 1 && CapFrameLazy) ? CapFormStreak + 1 : 0;
    CapFrameCalls = 0;
    CapFrameLazy = true;

    FusedCount.Frames++;
    if (KeepStats && (FusedCount.Frames % 600) == 0)
        LogKeepStats();

    // the next frame's lines start out with nothing to keep for the fused pass
    FusedComposed = false;
    FusedTo = 0;
    FusedRecompose = false;
    FusedCapRefs = 0;
    for (sFusedLine& fl : FusedLines)
        fl.AuxKind = 0;
    memset(FusedAuxRowKept, 0, sizeof(FusedAuxRowKept));
}

void VKRenderer::VBlankEnd()
{
    Catch();
    AuxUsageMask = 0;
}

void VKRenderer::Start3DRendering()
{
    Catch(false, Why2D_3D);
    // a scene only an unseen frame would show, and no capture in sight: the
    // texture cache is brought up to date, nothing is drawn (SetFrameShown())
    if (SceneSkipNext && !CaptureLikely()) [[unlikely]]
    {
        SkipCount.Scenes++;
        static_cast<VKRenderer3D*>(Rend3D.get())->SkipScene();
        return;
    }
    // ends with Scene3DDone(), on this thread or on the scene thread
    Rend3D->RenderFrame();
}

bool VKRenderer::SceneSkipLikely() const
{
    return SceneSkipNext && !CaptureLikely();
}

VKRenderer::SkipCounts VKRenderer::GetSkipCounts() const
{
    SkipCounts c = SkipCount;
    c.LateScenes = static_cast<const VKRenderer3D*>(Rend3D.get())->LateScenes();
    return c;
}

bool VKRenderer::CaptureLikely() const
{
    // (testing, MELONDS_VK_SKIPSCENES=1: every such scene is passed over, so
    // each capture frame behind one draws its scene at line 0)
    static const bool always = getenv("MELONDS_VK_SKIPSCENES") && getenv("MELONDS_VK_SKIPSCENES")[0] == '1';
    if (always) [[unlikely]]
        return false;
    // Armed for the next frame already (most games arm it in their VBlank
    // handler, before line 215), or a game that armed one after line 215
    // lately: a capture frame behind a scene passed over draws it at its
    // line 0, on this thread, so such a game has its scenes drawn here as
    // at full speed for kSkipCaptureQuiet frames
    const u64 late = static_cast<const VKRenderer3D*>(Rend3D.get())->LateCaptureFrame();
    return (GPU.CaptureCnt & (1u << 31)) || (late != ~(u64)0 && FusedCount.Frames - late < kSkipCaptureQuiet);
}

void VKRenderer::SetSeamJoins(bool on)
{
    static_cast<VKRenderer3D*>(Rend3D.get())->SetSeamJoins(on);
}

void VKRenderer::SetFastForward(bool on)
{
    if (!on)
        OutputSkip = SceneSkipNext = false;
    static_cast<VKRenderer3D*>(Rend3D.get())->SetFastForwardScale(on);
}

void VKRenderer::PolygonsFinal(Polygon* bank, u32 num, u32 dispcnt)
{
    auto* rend3D = static_cast<VKRenderer3D*>(Rend3D.get());
    if (!rend3D->TakesPolygonsFinal())
        return;
    Catch(false, Why2D_3D);
    rend3D->PolygonsFinal(bank, num, dispcnt);
}

void VKRenderer::Finish3DRendering()
{
    // (line 192: the frame's lines are all drawn from here)
    Catch(false, Why2D_Frame);
    Draw2DFrame = false;
    Rend3D->FinishRendering();
}

void VKRenderer::Restart3DRendering()
{
    Catch(false, Why2D_3D);
    Rend3D->RestartFrame();
}

void VKRenderer::FrameReturned()
{
    // (a frame that stopped part way, the console asleep or stopped, has
    // lines on the 2D thread still: the caller may look at the renderer next)
    Catch(false, Why2D_Frame);
}

void VKRenderer::SwapBuffers()
{
    // (the end of the frame: the console's state is complete for whatever
    // looks at it between frames, a savestate included)
    Catch(false, Why2D_Frame);
    BackBuffer ^= 1;
}

int VKRenderer::LayerScaleShown() const
{
    return static_cast<const VKRenderer3D*>(Rend3D.get())->ShownScale();
}

u64 VKRenderer::Scene3DDone(bool recorded, bool whole)
{
    if (recorded)
        Scenes3D++;
    if (recorded && whole)
        ScenesWhole3D++;

    // let the GPU work on the 3D scene while the CPU keeps emulating
    return Sched.Submit();
}


// how line t of a fused capture gets source A (CaptureFS cSrcA) and the push
// constants of its run
int VKRenderer::CaptureLineKind(int t, s32* push)
{
    auto rendA = static_cast<VKRenderer2D*>(Rend2D_A.get());
    const VKRenderer2D::sFusedSrc& fs = rendA->FusedSrc[t];
    memset(push, 0, 12 * sizeof(s32));
    if (fs.S0[0] > 0 || fs.S1[3] != 0)
        return 0;
    if (fs.S0[0] < 0)
        return 1;
    memcpy(push, fs.S0, 4 * sizeof(s32));
    memcpy(push + 4, fs.S1, 3 * sizeof(s32));
    const auto& sc = rendA->ScanlineConfig.uScanline[t];
    push[8] = sc.BGOffset[0][0];
    push[9] = sc.BGOffset[0][1] - t;
    push[10] = sc.BGMosaicEnable[0] ? 1 : 0;
    push[11] = sc.MosaicSize[0];
    // without BG0 mosaic from the DS resolution programs (the mosaic
    // size only matters to the 3D fetch when BG0 mosaic is on)
    return (CapProg && !push[10]) ? 3 : 2;
}

void VKRenderer::DoCapture(int ystart, int yend, bool last, CapturePart part)
{
    const bool low = part != CapPart_High;
    const bool high = part != CapPart_Low;

    // it may write what lines composed early show (the hi-res capture layers,
    // FusedAuxTex, their FusedLines): those lines are composed again at VBlank.
    // The 1x layer alone is shown by no line
    if (high && FusedTo > 0 && !FusedComposed)
        FusedRecompose = true;

    u32 dispcnt = DispCntA;
    u32 capcnt = CaptureCnt;
    u32 dispmode = (dispcnt >> 16) & 0x3;
    u32 srcA = (capcnt >> 24) & 0x1;
    u32 srcB = (capcnt >> 25) & 0x1;
    u32 srcBblock = (dispcnt >> 18) & 0x3;
    u32 srcBoffset = (dispmode == 2) ? 0 : ((capcnt >> 26) & 0x3);
    u32 dstblock = (capcnt >> 16) & 0x3;
    u32 dstoffset = (capcnt >> 18) & 0x3;
    u32 capsize = (capcnt >> 20) & 0x3;
    u32 dstmode = (capcnt >> 29) & 0x3;
    u32 eva = std::min(capcnt & 0x1F, 16u);
    u32 evb = std::min((capcnt >> 8) & 0x1F, 16u);

    // determine the region we're going to capture to

    int dstwidth, dstheight;

    if (capsize == 0)
    {
        dstwidth = 128;
        dstheight = 128;
    }
    else
    {
        dstwidth = 256;
        dstheight = 64 * capsize;
    }

    if (ystart >= dstheight || yend <= ystart)
    {
        // the frame's capture calls are done: the readback copy of the
        // layer the earlier ones wrote
        if (low && last && CaptureFrameKey >= 0)
        {
            RecordCaptureReadback(CaptureFrameKey);
            Sched.Submit();
        }
        return;
    }
    if (yend > dstheight)
        yend = dstheight;

    EnsureCaptureImage(capsize != 0);
    if (!CaptureOutput256Tex)
        return;

    if (CapExact && low)
    {
        const bool srcb = (dstmode == 1) || (dstmode == 2 && evb > 0);
        // a capture layer as source B: its picture goes into this capture
        if (srcb && Aux0VRAMCap != -1 && CapKeptCount)
            SettleAllLow(Settle_SourceB);
        bool lazy = CaptureCallLazy(ystart, yend, last, srcb, CapFused && !srcA && (dstmode != 1), srcA, dstmode);
        if (CapEagerEvery && (CapLiveCount.Frames % CapEagerEvery) == 0)
            lazy = false;
        // (the images its copies go to, made when the layer is first kept)
        if (lazy && CapFrameScene >= 0 && !EnsureCapKeptImages(CapKeep[(capsize == 0) ? (dstblock << 2) : (16 + dstblock)]))
            lazy = false;
        CapFrameLazy = CapFrameLazy && lazy && CapFrameCalls == 0;
        CapFrameCalls++;
        // any other form reads the full scale picture, from here on
        if (!CapFrameLazy && CapFrameScene >= 0)
            ShowFullScale(VKRenderer3D::Why_Form);
    }

    Image* inputA;
    if (srcA)
        inputA = OutputTex3D;
    else
        inputA = OutputTex2D[0];

    bool useSrcB = (dstmode == 1) || (dstmode == 2 && evb > 0);

    Image* inputB = &AuxInputTex;
    u32 layerB = srcB;
    CaptureConfig.uSrcBColorFactor = 248.f;

    // source B is the hi-res bank this capture writes, at the same rows: every
    // output texel reads its own old value (input attachment), no copy
    const bool selfB = CapSelf && useSrcB && (Aux0VRAMCap != -1) && (dstblock == srcBblock) &&
                       (capsize != 0) && (dstoffset == srcBoffset) && CapSelfFB[dstblock] && CapSelfFB1x[dstblock];

    if (useSrcB && (Aux0VRAMCap != -1))
    {
        // hi-res VRAM
        if (selfB)
        {
            // not sampled (CaptureFS SelfB): any image will do. A new serial:
            // no row of FusedAuxTex holds this capture's source (see below)
            CapSerial++;
            inputB = &AuxInputTex;
            layerB = 0;
        }
        else if (dstblock == srcBblock)
        {
            // we are reading from the same block we are capturing to
            // on hardware, it would read the old VRAM contents, then write new stuff
            // but we can't do that on the GPU
            // so we need to copy it to a temporary image

            int blitY0 = (srcBoffset * 64) + ystart;
            int blitY1 = (srcBoffset * 64) + yend;

            if (dstoffset != srcBoffset)
                Log(LogLevel::Error, "GPU_Vulkan: MISMATCHED VRAM OFFSETS ON SAME BANK!!! bank=%d src=%d dst=%d\n",
                       dstblock, srcBoffset, dstoffset);

            // with the fused output the copy goes into FusedAuxTex (same
            // layout), where the fused copy below finds the rows the display
            // keeps, unless it would overwrite rows already kept this frame
            CapSerial++;
            bool share = Fused && FusedAuxTex;
            for (int r = blitY0; share && r < blitY1; r++)
                if (FusedAuxRowKept[r & 0xFF]) share = false;
            Image& copydst = share ? FusedAuxTex : CaptureVRAMTex;

            // same dimensions, nearest, no scaling: a plain copy of the row range
            auto copyRows = [&](int y0, int y1)
            {
                if (y1 <= y0)
                    return;

                VkImageCopy region {};
                region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, srcBblock, 1};
                region.srcOffset = {0, y0 * ScaleFactor, 0};
                region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.dstOffset = {0, y0 * ScaleFactor, 0};
                region.extent = {(u32)(256 * ScaleFactor), (u32)((y1 - y0) * ScaleFactor), 1};

                Sched.Rec().CopyImage(
                               CaptureOutput256Tex.Img, CaptureOutput256Tex.Layout,
                               copydst.Img, copydst.Layout,
                               1, &region);
                if (share)
                {
                    for (int r = y0; r < y1; r++)
                        FusedAuxRowCap[r] = CapSerial;
                }
            };

            Sched.EndPass();
            Sched.UseTransferSrc(CaptureOutput256Tex);
            Sched.UseTransferDst(copydst);
            Sched.FlushBarriers();

            if (blitY1 > 256)
            {
                // wraparound
                copyRows(blitY0, 256);
                copyRows(0, blitY1 - 256);
            }
            else
            {
                // straightforward
                copyRows(blitY0, blitY1);
            }

            inputB = &copydst;
            layerB = 0;
        }
        else
        {
            // if it's a different bank, we can just use it as-is
            inputB = &CaptureOutput256Tex;
            layerB = srcBblock;
        }

        CaptureConfig.uSrcBColorFactor = 255.f;
    }

    if (high && Fused && (capsize != 0) && !FusedComposed)
    {
        // VRAM display lines still to be composed that show rows this capture
        // overwrites: the final pass read them before, keep that view (once
        // the frame's fused pass was recorded no line is left to compose)
        // (display line y shows capture row y)
        int r0 = (int)(dstoffset * 64) + ystart;
        int r1 = (int)(dstoffset * 64) + yend;
        auto overwritten = [&](int l) { return (l >= r0 && l < r1) || (l < r1 - 256); };
        for (int l = 0; l < 192; )
        {
            const sFusedLine& fl = FusedLines[l];
            if (!(fl.AuxKind == 2 && fl.AuxLayer == dstblock && overwritten(l)))
            {
                l++;
                continue;
            }
            int l0 = l;
            // already there: the source copy of this capture (same bank, so
            // the same contents) put these rows in FusedAuxTex
            bool have = (srcBblock == dstblock) && useSrcB && (Aux0VRAMCap != -1);
            while (l < 192 && FusedLines[l].AuxKind == 2 && FusedLines[l].AuxLayer == dstblock && overwritten(l))
            {
                FusedLines[l].AuxKind = 3;
                if (FusedAuxRowCap[l] != CapSerial)
                    have = false;
                FusedAuxRowKept[l] = true;
                l++;
            }
            if (have)
                continue;
            for (int r = l0; r < l; r++)
                FusedAuxRowCap[r] = 0;
            VkImageCopy region {};
            region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, dstblock, 1};
            region.srcOffset = {0, l0 * ScaleFactor, 0};
            region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.dstOffset = {0, l0 * ScaleFactor, 0};
            region.extent = {(u32)ScreenW, (u32)((l - l0) * ScaleFactor), 1};
            Sched.EndPass();
            Sched.UseTransferSrc(CaptureOutput256Tex);
            Sched.UseTransferDst(FusedAuxTex);
            Sched.FlushBarriers();
            Sched.Rec().CopyImage(CaptureOutput256Tex.Img, CaptureOutput256Tex.Layout,
                                  FusedAuxTex.Img, FusedAuxTex.Layout, 1, &region);
        }
    }
    if (Fused)
    {
        u32 bit = (capsize == 0) ? (1u << ((dstblock << 2) | dstoffset)) : (1u << (16 + dstblock));
        if (FusedCapRefs & bit)
        {
            // a capture register change in the middle of the frame moved the
            // destination onto a layer a BG of this frame showed earlier:
            // the fused pass shows this capture there, GL the old contents
            static bool logged = false;
            if (!logged)
            {
                logged = true;
                Log(LogLevel::Warn, "GPU_Vulkan: fused output: capture into a layer shown earlier in the frame\n");
            }
        }
    }

    CaptureConfig.uInvCaptureSize[0] = 1.f / (float)dstwidth;
    CaptureConfig.uInvCaptureSize[1] = 1.f / (float)dstheight;

    CaptureConfig.uSrcALayer = srcA;

    if (srcB == 0)
        CaptureConfig.uSrcBOffset = 64 * srcBoffset;
    else
        CaptureConfig.uSrcBOffset = 0;

    CaptureConfig.uSrcBLayer = layerB;

    CaptureConfig.uDstMode = dstmode;
    CaptureConfig.uBlendFactors[0] = eva;
    CaptureConfig.uBlendFactors[1] = evb;

    u16 vtxbuf[12 * 4];
    u16* vptr = vtxbuf;
    int numvtx;

    // y0/y1 = coordinates in destination buffer
    // t0/t1 = coordinates in source buffers
    if (capsize == 0) dstoffset = 0;
    int y0 = (dstoffset * 64) + ystart;
    int y1 = (dstoffset * 64) + yend;
    int t0 = ystart;
    int t1 = yend;

    const int bufferheight = (capsize == 0) ? 128 : 256;
    if (y1 > bufferheight)
    {
        // wraparound
        int y2 = bufferheight;
        int t2 = t0 + (y2 - y0);
        *vptr++ = 0;        *vptr++ = y2; *vptr++ = 0;         *vptr++ = t2;
        *vptr++ = dstwidth; *vptr++ = y0; *vptr++ = dstwidth;  *vptr++ = t0;
        *vptr++ = dstwidth; *vptr++ = y2; *vptr++ = dstwidth;  *vptr++ = t2;
        *vptr++ = 0;        *vptr++ = y2; *vptr++ = 0;         *vptr++ = t2;
        *vptr++ = 0;        *vptr++ = y0; *vptr++ = 0;         *vptr++ = t0;
        *vptr++ = dstwidth; *vptr++ = y0; *vptr++ = dstwidth;  *vptr++ = t0;

        y2 = y1 - bufferheight;
        *vptr++ = 0;        *vptr++ = y2; *vptr++ = 0;         *vptr++ = t1;
        *vptr++ = dstwidth; *vptr++ = 0;  *vptr++ = dstwidth;  *vptr++ = t2;
        *vptr++ = dstwidth; *vptr++ = y2; *vptr++ = dstwidth;  *vptr++ = t1;
        *vptr++ = 0;        *vptr++ = y2; *vptr++ = 0;         *vptr++ = t1;
        *vptr++ = 0;        *vptr++ = 0;  *vptr++ = 0;         *vptr++ = t2;
        *vptr++ = dstwidth; *vptr++ = 0;  *vptr++ = dstwidth;  *vptr++ = t2;

        numvtx = 12;
    }
    else
    {
        // straightforward
        *vptr++ = 0;        *vptr++ = y1; *vptr++ = 0;         *vptr++ = t1;
        *vptr++ = dstwidth; *vptr++ = y0; *vptr++ = dstwidth;  *vptr++ = t0;
        *vptr++ = dstwidth; *vptr++ = y1; *vptr++ = dstwidth;  *vptr++ = t1;
        *vptr++ = 0;        *vptr++ = y1; *vptr++ = 0;         *vptr++ = t1;
        *vptr++ = 0;        *vptr++ = y0; *vptr++ = 0;         *vptr++ = t0;
        *vptr++ = dstwidth; *vptr++ = y0; *vptr++ = dstwidth;  *vptr++ = t0;

        numvtx = 6;
    }

    // fused output: engine A's 2D output only exists at full resolution
    // where RenderScreen() needed it; the fused variant computes the rest
    auto rendA = static_cast<VKRenderer2D*>(Rend2D_A.get());
    const bool capfused = CapFused && !srcA && (dstmode != 1);

    // runs of source lines that get source A the same way (CaptureFS cSrcA),
    // each drawn with the whole geometry scissored to its destination rows
    // (source line t lands on row dstoffset * 64 + t, wrapping at the layer end)
    auto lineKind = [&](int t, s32* push) -> int { return CaptureLineKind(t, push); };

    if (capfused && CapProg)
    {
        // the DS resolution programs of the source lines drawn from them
        int p0 = -1, p1 = -1;
        s32 push[12];
        for (int t = ystart; t < yend; t++)
        {
            if (lineKind(t, push) != 3)
                continue;
            if (p0 < 0) p0 = t;
            p1 = t + 1;
        }
        // rows made from the same resolve output are there already
        if (p0 >= 0 && rendA->KeepResults)
        {
            if (CapProgTex.Serial != CapProgSerial[0] || CapTransTex.Serial != CapProgSerial[1])
                memset(CapProgLine, 0, sizeof(CapProgLine));
            bool all = true;
            for (int t = p0; t < p1 && all; t++)
                all = CapProgLine[t] == rendA->ResolveTex.Serial;
            if (!all && p0 == 0 && p1 == 192 && !rendA->NoResolveAlt)
            {
                // all rows: the other pair may hold them (alternating
                // frames), else it gets them and the current pair is kept
                // there. Rows are tracked one by one, so either way each
                // pair's rows stay right.
                bool alt = CapProgTexAlt.Serial == CapProgSerialAlt[0] && CapTransTexAlt.Serial == CapProgSerialAlt[1];
                for (int t = 0; t < 192 && alt; t++)
                    alt = CapProgLineAlt[t] == rendA->ResolveTex.Serial;
                Sched.EndPass();
                std::swap(CapProgTex, CapProgTexAlt);
                std::swap(CapTransTex, CapTransTexAlt);
                std::swap(CapProgLine, CapProgLineAlt);
                std::swap(CapProgSerial, CapProgSerialAlt);
                if (CapProgTex.Serial != CapProgSerial[0] || CapTransTex.Serial != CapProgSerial[1])
                    memset(CapProgLine, 0, sizeof(CapProgLine));
                all = alt;
            }
            if (all)
                p0 = -1;
        }
        if (p0 >= 0)
        {
            Sched.UseSampled(rendA->ResolveTex);
            DescriptorCache::Binding b = TexBinding(rendA->ResolveTex.View, GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE));
            VkDescriptorSet set = Desc.Get(CapProgSetLayout, &b, 1);
            PassDesc prep;
            prep.Name = "capture-prog";
            prep.Color[0] = &CapProgTex;
            prep.Color[1] = &CapTransTex;
            prep.NumColor = 2;
            prep.Area = {{0, p0}, {256u, (u32)(p1 - p0)}};
            // every texel of the area is written
            prep.LoadDiscard = true;
            Sched.BeginPass(prep);
            Recorder& pc = Sched.Rec();
            SetViewportScissor(pc, 0, 0, 256, 192);
            pc.SetScissor(0, 1, &prep.Area);
            pc.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, CapProgPipeline);
            pc.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, CapProgLayout, 1, 1, &set, 0, nullptr);
            VkBuffer svb = StaticVtxBuf.Buf;
            VkDeviceSize svboff = RectVtxOffset;
            pc.BindVertexBuffers(0, 1, &svb, &svboff);
            pc.Draw(2*3, 1, 0, 0);
            Sched.EndPass();
            if (rendA->KeepResults)
            {
                for (int t = p0; t < p1; t++)
                    CapProgLine[t] = rendA->ResolveTex.Serial;
                CapProgSerial[0] = CapProgTex.Serial;
                CapProgSerial[1] = CapTransTex.Serial;
            }
        }
    }

    VkSampler border = GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
    VkSampler repeat = GetSampler(VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    VkSampler edge = GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    VkDescriptorSet sets[2];
    // capfused: the texture set with the 3D layer (binding 3) sampled with
    // the border sampler, for runs whose 3D layer clamps (sFusedSrc::S1[2])
    VkDescriptorSet borderSet = VK_NULL_HANDLE;
    // the images the fused variant samples besides inputs A and B
    Image* extra[8] = {};
    if (capfused)
    {
        Image* tex3d = OutputTex3D;
        if (!tex3d || !*tex3d)
            tex3d = &rendA->NullTex;
        Image* progTex = CapProg ? &CapProgTex : &rendA->NullTex;
        Image* transTex = CapProg ? &CapTransTex : &rendA->NullTex;
        Image* ex[8] = {&rendA->ResolveTex, tex3d, &CaptureOutput128Tex, &CaptureOutput256Tex, rendA->MosaicTex,
                        &rendA->ResolveColorTex, progTex, transTex};
        memcpy(extra, ex, sizeof(extra));

        DescriptorCache::Binding b0[2] = {
            UBOBinding(Sched.StreamBuffer(), sizeof(CaptureConfig)),
            UBOBinding(Sched.StreamBuffer(), sizeof(rendA->ScanlineConfig)),
        };
        DescriptorCache::Binding b1[11] = {
            TexBinding(inputA->View, border),
            TexBinding(inputB->View, repeat),
            TexBinding(rendA->ResolveTex.View, edge),
            TexBinding(tex3d->View, repeat),
            TexBinding(tex3d->View, border),
            TexBinding(CaptureOutput128Tex.View, repeat),
            TexBinding(CaptureOutput256Tex.View, repeat),
            TexBinding(rendA->MosaicTex->View, edge),
            TexBinding(rendA->ResolveColorTex.View, edge),
            TexBinding(progTex->View, edge),
            TexBinding(transTex->View, edge),
        };
        sets[0] = Desc.Get(CapFusedSetLayout0, b0, 2);
        sets[1] = Desc.Get(CapFusedSetLayout1, b1, 11);
        b1[3] = TexBinding(tex3d->View, border);
        borderSet = Desc.Get(CapFusedSetLayout1, b1, 11);
    }
    else
    {
        DescriptorCache::Binding b0 = UBOBinding(Sched.StreamBuffer(), sizeof(CaptureConfig));
        DescriptorCache::Binding b1[2] = {
            TexBinding(inputA->View, border),
            TexBinding(inputB->View, repeat),
        };
        sets[0] = Desc.Get(CapSetLayout0, &b0, 1);
        sets[1] = Desc.Get(CapSetLayout1, b1, 2);
    }


    const int key = (capsize == 0) ? (int)((dstblock << 2) | dstoffset) : (int)(16 + dstblock);
    CaptureFrameKey = key;
    const bool lowframe = static_cast<VKRenderer3D*>(Rend3D.get())->ShownScale() < ScaleFactor;
    if (low)
        CapLayerAhead[key] = false;
    if (!CapExact)
        CapLayerLow[key] = lowframe;
    else if (low)
    {
        // what the layer held is drawn over; a lower scale frame got this
        // far only with the lazy form, which is kept for SettleCapture()
        DropCapKept(key);
        CapLayerLow[key] = false;
        CapKept& k = CapKeep[key];
        const bool keep = lowframe && CapFrameScene >= 0 && CapFrameLazy;
        k.Runs.clear();
        for (int t = ystart; keep && capfused && t < yend; )
        {
            CapKept::Run run;
            s32 push2[12];
            const int kind = lineKind(t, run.Push);
            run.T0 = t;
            for (t++; t < yend; t++)
            {
                if (lineKind(t, push2) != kind || memcmp(run.Push, push2, sizeof(push2)) != 0)
                    break;
            }
            run.T1 = t;
            if (kind == 3)
                k.Runs.push_back(run);
        }
        // (a fused capture without such a run reads no 3D: its bytes are
        // those of a full scale frame already)
        if (keep && (!capfused || !k.Runs.empty()))
        {
            k.Fused = capfused;
            k.CapSize = capsize;
            k.Layer = (capsize == 0) ? ((dstblock << 2) | dstoffset) : dstblock;
            k.Y0 = y0;
            k.Y1 = y1;
            k.DstBase = (int)(dstoffset * 64);
            k.NumVtx = numvtx;
            memcpy(k.Vtx, vtxbuf, sizeof(k.Vtx));
            k.Config = CaptureConfig;
            if (!k.Runs.empty())
            {
                // the programs of this frame's lines, as the pass below reads them
                Sched.EndPass();
                Sched.UseTransferSrc(CapProgTex);
                Sched.UseTransferSrc(CapTransTex);
                Sched.UseTransferDst(k.Prog);
                Sched.UseTransferDst(k.Trans);
                Sched.FlushBarriers();
                VkImageCopy region {};
                region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.extent = {256, 192, 1};
                Sched.Rec().CopyImage(CapProgTex.Img, CapProgTex.Layout, k.Prog.Img, k.Prog.Layout, 1, &region);
                Sched.Rec().CopyImage(CapTransTex.Img, CapTransTex.Layout, k.Trans.Img, k.Trans.Layout, 1, &region);
            }
            k.Scene = CapFrameScene;
            static_cast<VKRenderer3D*>(Rend3D.get())->AddKeptSceneRef(k.Scene);
            CapKeptCount++;
            CapExactCount.Kept++;
            CapLayerLow[key] = true;
        }
        else if (lowframe && !keep)
            CapExactCount.Missed++;
    }
    // the serial counts the draws of the 1x layer (what a readback copies)
    if (low)
        CaptureLayerSerial[key] = ++CaptureDrawSerial;

    // the pass, drawn twice: at DS resolution into the 1x layer for the CPU
    // (SyncVRAMCapture()), then at full resolution into the hi-res layer.
    // The 1x draw puts every fragment where the middle hi-res texel of its
    // DS pixel is (Capture1xUnits()): its varyings are the same positions,
    // so it computes the same value from the same sources. Each draw
    // streams its own copies of the uniforms and vertices: the last call
    // submits between them, and a stream slice belongs to the submission it
    // was taken in
    auto draw = [&](bool lowres)
    {
        const int s = lowres ? 1 : ScaleFactor;

        // the 1x draw: at 4x the hi-res fragment (4x+2.5, 4y+2.5) is at DS
        // position (x + 0.625, y + 0.625); the 1x fragment centre (x+0.5,
        // y+0.5) lands there with the geometry moved up and left by an
        // eighth of a pixel: positions in eighths, 8p - 1, scaled back in
        // the vertex shader (the texture coordinates stay in DS pixels).
        // Every scale the same way in its own units, see Capture1xUnits()
        const sCaptureConfig* config = &CaptureConfig;
        const u16* vdata = vtxbuf;
        sCaptureConfig config1x;
        u16 vtxbuf1x[12 * 4];
        if (lowres)
        {
            const int units = Capture1xUnits(), shift = Capture1xShift();
            config1x = CaptureConfig;
            config1x.uInvCaptureSize[0] = 1.f / (float)(dstwidth * units);
            config = &config1x;
            for (int i = 0; i < numvtx; i++)
            {
                vtxbuf1x[i * 4 + 0] = (u16)(s16)(vtxbuf[i * 4 + 0] * units - shift);
                vtxbuf1x[i * 4 + 1] = (u16)(s16)(vtxbuf[i * 4 + 1] * units - shift);
                vtxbuf1x[i * 4 + 2] = vtxbuf[i * 4 + 2];
                vtxbuf1x[i * 4 + 3] = vtxbuf[i * 4 + 3];
            }
            vdata = vtxbuf1x;
        }

        // a ring-full submit between the allocations would hand the first
        // ones to an older command buffer: allocate again until all land in
        // the current one (GL's glBufferSubData copies never go stale)
        StreamAlloc ubo, vtx, uboscan;
        for (;;)
        {
            u64 tick = Sched.CurrentTick();
            ubo = Sched.Stream(sizeof(CaptureConfig), UniformAlign(Ctx));
            memcpy(ubo.Ptr, config, sizeof(CaptureConfig));
            vtx = Sched.Stream(numvtx * 4 * sizeof(u16), 16);
            memcpy(vtx.Ptr, vdata, numvtx * 4 * sizeof(u16));
            if (capfused)
            {
                uboscan = Sched.Stream(sizeof(rendA->ScanlineConfig), UniformAlign(Ctx));
                memcpy(uboscan.Ptr, &rendA->ScanlineConfig, sizeof(rendA->ScanlineConfig));
            }
            if (Sched.CurrentTick() == tick) break;
        }

        PassDesc pass;
        pass.Name = lowres ? "capture-1x" : "capture";
        if (capsize == 0)
        {
            pass.Color[0] = lowres ? &Capture1x128Tex : &CaptureOutput128Tex;
            pass.ColorLayer[0] = (dstblock << 2) | dstoffset;
        }
        else
        {
            pass.Color[0] = lowres ? &Capture1x256Tex : &CaptureOutput256Tex;
            pass.ColorLayer[0] = dstblock;
        }
        pass.NumColor = 1;
        const int vpw = dstwidth * s;
        const int vph = bufferheight * s;
        if (selfB)
        {
            pass.RenderPass = CapSelfPass;
            pass.Framebuffer = lowres ? CapSelfFB1x[dstblock] : CapSelfFB[dstblock];
        }
        // the pass only covers the destination rows this call writes (GL drew
        // the same quads into the whole layer, the rest kept its contents):
        // a tiler loads and stores just those rows instead of the whole layer
        if (y1 > bufferheight)
            pass.Area = {{0, 0}, {(u32)vpw, (u32)vph}};
        else
        {
            pass.Area = {{0, y0 * s}, {(u32)vpw, (u32)((y1 - y0) * s)}};
            // every texel of the area is drawn below (the quad, or the runs'
            // scissors covering all of its rows), so the old contents are not loaded
            pass.LoadDiscard = true;
        }

        // texture unit 0 = input A (GL switches it to clamp to border), unit 1 = input B
        Sched.UseSampled(*inputA);
        Sched.UseSampled(*inputB);
        if (capfused)
        {
            for (Image* img : extra)
                Sched.UseSampled(*img);
        }

        VkDescriptorSet selfSet = VK_NULL_HANDLE;
        if (selfB)
        {
            DescriptorCache::Binding b2 {};
            b2.Type = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
            b2.View = lowres ? Capture1x256Tex.LayerViews[dstblock] : CaptureOutput256Tex.LayerViews[dstblock];
            selfSet = Desc.Get(CapSelfSetLayout2, &b2, 1);
        }

        Sched.BeginPass(pass);

        Recorder& cmd = Sched.Rec();
        SetViewportScissor(cmd, 0, 0, vpw, vph);
        {
            VkRect2D sc = pass.Area;
            cmd.SetScissor(0, 1, &sc);
        }
        VkBuffer vb = Sched.StreamBuffer();
        VkDeviceSize vboff = vtx.Offset;
        cmd.BindVertexBuffers(0, 1, &vb, &vboff);
        if (!capfused)
        {
            cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, selfB ? CapSelfPipeline : CapPipeline);
            u32 dynoff = (u32)ubo.Offset;
            VkDescriptorSet all[3] = {sets[0], sets[1], selfSet};
            cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, selfB ? CapSelfLayout : CapLayout, 0, selfB ? 3 : 2,
                                   all, 1, &dynoff);
            cmd.Draw(numvtx, 1, 0, 0);
            return;
        }

        const VkPipelineLayout fusedLayout = selfB ? CapFusedSelfLayout : CapFusedLayout;
        u32 dynoff[2] = {(u32)ubo.Offset, (u32)uboscan.Offset};
        VkDescriptorSet all[3] = {sets[0], sets[1], selfSet};
        cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, fusedLayout, 0, selfB ? 3 : 2, all, 2, dynoff);

        const int dstbase = (int)(dstoffset * 64);
        for (int t = ystart; t < yend; )
        {
            s32 push[12], push2[12];
            int kind = lineKind(t, push);
            int t0 = t;
            for (t++; t < yend; t++)
            {
                if (lineKind(t, push2) != kind || memcmp(push, push2, sizeof(push)) != 0)
                    break;
            }

            cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, selfB ? CapFusedSelfPipelines[kind] : CapFusedPipelines[kind]);
            // (the recorder drops a binding that did not change)
            VkDescriptorSet tex = (kind >= 2 && push[6]) ? borderSet : sets[1];
            cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, fusedLayout, 1, 1, &tex, 0, nullptr);
            cmd.PushConstants(fusedLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
            int d0 = dstbase + t0, d1 = dstbase + t;
            int spans[2][2] = {{d0, std::min(d1, bufferheight)}, {std::max(d0, bufferheight) - bufferheight, d1 - bufferheight}};
            for (auto& sp : spans)
            {
                if (sp[1] <= sp[0])
                    continue;
                VkRect2D sc {{0, sp[0] * s}, {(u32)vpw, (u32)((sp[1] - sp[0]) * s)}};
                cmd.SetScissor(0, 1, &sc);
                cmd.Draw(numvtx, 1, 0, 0);
            }
        }
    };

    if (low)
    {
        draw(true);
        if (last)
        {
            // the CPU's copy, complete before the GPU starts on the hi-res pass
            RecordCaptureReadback(key);
            Sched.Submit();
        }
    }

    if (high)
    {
        draw(false);
        CapturesHigh++;
        // (source line t landed on row dstoffset * 64 + t of the layer)
        if (capsize != 0)
            NoteCaptureRows(dstblock, (int)(dstoffset * 64) + ystart, yend - ystart, dstmode == 0 && !srcA);
    }
}

void VKRenderer::NoteCaptureRows(u32 layer, int row0, int rows, bool opaque)
{
    u64* bits = CapRowOpaque[layer & 3];
    for (int i = 0; i < rows; i++)
    {
        const int r = (row0 + i) & 0xFF;
        if (opaque)
            bits[r >> 6] |= (u64)1 << (r & 63);
        else
            bits[r >> 6] &= ~((u64)1 << (r & 63));
    }
}


void VKRenderer::AllocCapture(u32 bank, u32 start, u32 len)
{
    Catch(false, Why2D_Capture);
    Join3D();
    EnsureCaptureImage(len != 0);
    auto rend2D = static_cast<VKRenderer2D*>(Rend2D_A.get());
    rend2D->LayerConfigDirty = true;
    rend2D->SpriteConfigDirty = true;
    rend2D = static_cast<VKRenderer2D*>(Rend2D_B.get());
    rend2D->LayerConfigDirty = true;
    rend2D->SpriteConfigDirty = true;
}

// copies the 1x capture layer `key` into a host visible buffer (RGBA8,
// tightly packed), never the one a held copy waits in; it completes with the
// submission the caller makes next
int VKRenderer::RecordCaptureReadback(int key)
{
    const bool big = key >= 16;
    Image& src = big ? Capture1x256Tex : Capture1x128Tex;
    const u32 layer = big ? (u32)(key - 16) : (u32)key;
    const u32 size = big ? 256 : 128;
    int idx = (CapCopyHeld == 0) ? 1 : 0;
    if (CapAhead && CapCopyHeld < 0)
    {
        // a copy no read can take any more (none, or of a layer drawn since)
        // goes first, else the older one: the copy of another layer may
        // still be read (Solatorobo reads both of its capture banks at a cut,
        // each captured in a frame of its own)
        const auto spent = [this](int i) { return CapCopies[i].Key < 0 || CapCopies[i].Serial != CaptureLayerSerial[CapCopies[i].Key]; };
        if (!spent(0))
            idx = (spent(1) || CapCopies[1].Tick < CapCopies[0].Tick) ? 1 : 0;
    }
    CaptureCopy& c = CapCopies[idx];

    Sched.EndPass();
    Sched.UseTransferSrc(src);
    Sched.FlushBarriers();

    VkBufferImageCopy region {};
    region.bufferOffset = 0;
    region.bufferRowLength = size;
    region.bufferImageHeight = size;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1};
    region.imageOffset = {0, 0, 0};
    region.imageExtent = {size, size, 1};
    Sched.Rec().CopyImageToBuffer(src.Img, src.Layout, c.Buf.Buf, 1, &region);
    Sched.UseHostReadBuffer(c.Buf.Buf);

    c.Key = key;
    c.Serial = CaptureLayerSerial[key];
    c.Tick = Sched.CurrentTick();
    return idx;
}

// the buffer holding the layer as it is now (-1: none)
int VKRenderer::FindCaptureCopy(int key) const
{
    for (int i = 0; i < 2; i++)
    {
        if (CapCopies[i].Key == key && CapCopies[i].Serial == CaptureLayerSerial[key])
            return i;
    }
    return -1;
}

// the texels of a recorded copy, once the GPU has written them
const u8* VKRenderer::WaitCaptureCopy(int idx)
{
    CaptureCopy& c = CapCopies[idx];
    // a scene on the scene thread owns the scheduler: a copy submitted before
    // it started is waited for without it (the capture images and the copy
    // buffers are not touched by a scene)
    auto* rend3D = static_cast<VKRenderer3D*>(Rend3D.get());
    // (how long this read waits, for CaptureHoldLate())
    const bool timed = rend3D->SceneHandedOver;
    const auto t0 = timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    bool waited = false;
    if (rend3D->SceneRunning())
    {
        waited = c.Tick < rend3D->SceneStartTick() && Sched.WaitShared(c.Tick);
        if (!waited)
            rend3D->JoinSched();
    }
    if (!waited)
    {
        Sched.WaitReason = 1;
        Sched.Wait(c.Tick);
        Sched.WaitReason = 0;
    }
    if (timed)
        CapWaitUs = std::max(CapWaitUs, (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());

    if (!c.Buf.Coherent)
    {
        VkMappedMemoryRange range {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = c.Buf.Mem;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        vkInvalidateMappedMemoryRanges(Ctx.Device, 1, &range);
    }
    return c.Buf.Map;
}

// RGBA8 texels of a 1x capture layer to the VRAM words: what glReadPixels
// returned from the RGB5_A1 buffer with GL_UNSIGNED_SHORT_1_5_5_5_REV, red in
// bits 0-4, green in bits 5-9, blue in bits 10-14, alpha in bit 15
static void PackCaptureTexels(u16* dst, const u8* src, size_t count)
{
    size_t i = 0;
#if defined(__aarch64__)
    // 16 texels a step: the same bits as the loop below
    const uint16x8_t alphaBit = vdupq_n_u16(0x8000);
    for (; i + 16 <= count; i += 16, src += 64)
    {
        const uint8x16x4_t t = vld4q_u8(src);
        const uint8x16_t r = vshrq_n_u8(t.val[0], 3);
        const uint8x16_t g = vshrq_n_u8(t.val[1], 3);
        const uint8x16_t b = vshrq_n_u8(t.val[2], 3);
        const uint8x16_t a = vtstq_u8(t.val[3], t.val[3]);
        uint16x8_t lo = vorrq_u16(vmovl_u8(vget_low_u8(r)), vshll_n_u8(vget_low_u8(g), 5));
        uint16x8_t hi = vorrq_u16(vmovl_u8(vget_high_u8(r)), vshll_n_u8(vget_high_u8(g), 5));
        lo = vorrq_u16(lo, vshlq_n_u16(vmovl_u8(vget_low_u8(b)), 10));
        hi = vorrq_u16(hi, vshlq_n_u16(vmovl_u8(vget_high_u8(b)), 10));
        lo = vorrq_u16(lo, vandq_u16(vreinterpretq_u16_s16(vmovl_s8(vreinterpret_s8_u8(vget_low_u8(a)))), alphaBit));
        hi = vorrq_u16(hi, vandq_u16(vreinterpretq_u16_s16(vmovl_s8(vreinterpret_s8_u8(vget_high_u8(a)))), alphaBit));
        vst1q_u16(dst + i, lo);
        vst1q_u16(dst + i + 8, hi);
    }
#endif
    for (; i < count; i++, src += 4)
    {
        dst[i] = (u16)((src[0] >> 3) | ((src[1] >> 3) << 5) | ((src[2] >> 3) << 10) | (src[3] ? 0x8000 : 0));
    }
}

// The read of this capture comes later (GPU::CapHold): its readback copy is
// on its way to the GPU now, as SyncVRAMCapture() would send it, and the read
// then finds the copy done instead of waiting for it at the start of VBlank.
// The buffer of that copy is kept (CapCopyHeld) until ReleaseHeldCapture():
// the layer may be drawn again in the meantime, the held capture's texels
// stay
bool VKRenderer::HoldVRAMCapture(u32 bank, u32 start, u32 len)
{
    Catch(false, Why2D_Capture);
    Join3D();
    if (!CaptureOutput256Tex || !Capture1x256Tex)
        return false;

    CapReadHot = kCapReadHotFrames;

    const bool big = (len != 0);
    const int key = big ? (int)(16 + bank) : (int)((bank << 2) | start);
    NoteCaptureRead(key);
    CapCopyHeld = -1;
    int idx = FindCaptureCopy(key);
    if (idx < 0)
    {
        idx = RecordCaptureReadback(key);
        Sched.Submit();
    }
    CapCopyHeld = idx;
    return true;
}

// the readback copy HoldVRAMCapture() sent has not completed
bool VKRenderer::CaptureHoldPending()
{
    Catch(false, Why2D_Capture);
    if (CapCopyHeld < 0)
        return false;
    const u64 tick = CapCopies[CapCopyHeld].Tick;
    // while a scene is on the scene thread the scheduler is not ours: a copy
    // submitted before it started can be asked about without it
    auto* rend3D = static_cast<VKRenderer3D*>(Rend3D.get());
    if (rend3D->SceneRunning())
    {
        if (tick < rend3D->SceneStartTick())
            return !Sched.IsDoneShared(tick);
        rend3D->JoinSched();
    }
    return !Sched.IsDone(tick);
}

// the submission in front of that copy's has not completed either
bool VKRenderer::CaptureHoldBehind()
{
    Catch(false, Why2D_Capture);
    if (CapCopyHeld < 0)
        return false;
    const u64 tick = CapCopies[CapCopyHeld].Tick;
    if (tick <= 1)
        return false;
    auto* rend3D = static_cast<VKRenderer3D*>(Rend3D.get());
    if (rend3D->SceneRunning())
    {
        if (tick - 1 < rend3D->SceneStartTick())
            return !Sched.IsDoneShared(tick - 1);
        rend3D->JoinSched();
    }
    return !Sched.IsDone(tick - 1);
}

void VKRenderer::ReadHeldCapture(u32 bank, u32 start, u32 len, u8* bankBytes, bool dirty)
{
    Catch(false, Why2D_Capture);
    if (CapCopyHeld < 0)
        return;
    UnpackCaptureCopy(WaitCaptureCopy(CapCopyHeld), bank, start, len, bankBytes, dirty);
}

void VKRenderer::NoteCaptureRead(int key)
{
    CapQuiet = 0;
    CapReadSinceReset = true;
    CapLiveCount.Reads++;
    // MELONDS_VK_CAPREADS=1: every read, with the capture frame it came in
    static const bool logreads = getenv("MELONDS_VK_CAPREADS") != nullptr;
    if (logreads)
        Log(LogLevel::Info, "GPU_Vulkan: capture layer %d read at capture frame %llu line %d%s\n", key,
            (unsigned long long)CapLiveCount.Frames, (int)GPU.VCount, CapLayerLow[key] ? " (captured at the lower scale)" : "");
    if (CapLayerAhead[key])
    {
        CapLayerAhead[key] = false;
        CapAheadCount.Found++;
    }
    if (!CapLayerLow[key])
        return;
    CapLiveCount.LowReads++;
    if (CapExact)
    {
        // the bytes of a full scale frame, made now
        SettleCapture(key, Settle_Read);
        CapReadSettled = true;
        return;
    }
    if (!CapLowBarred && CapLiveMode != 2)
        Log(LogLevel::Warn, "GPU_Vulkan: capture layer %d read back after a capture at the lower 3D scale: capture frames stay at the full scale from here\n", key);
    // (2, for measuring only: no bar, the rule comes back after the quiet frames)
    CapLowBarred = CapLiveMode != 2;
}

void VKRenderer::LogCapLive() const
{
    const auto& c = CapLiveCount;
    Log(LogLevel::Info, "VKRenderer capture frames %llu, at the lower 3D scale %llu | reads of capture bytes %llu, of a lower scale capture %llu%s\n",
        (unsigned long long)c.Frames, (unsigned long long)c.LowFrames, (unsigned long long)c.Reads, (unsigned long long)c.LowReads,
        CapLowBarred ? " (barred)" : "");
    if (!CapExact)
        return;
    const auto& e = CapExactCount;
    u64 settles = 0;
    for (u64 n : e.Settles)
        settles += n;
    Log(LogLevel::Info, "VKRenderer exact read: layers kept %llu | made again at the full scale %llu (read %llu, source B %llu, texture %llu, shown by engine A %llu, aged %llu), "
        "recording %.2f ms each | reads with it %llu, %.2f ms each, longest %.2f ms | full scale shown inside a frame %llu, scenes not kept %llu | texture lost %llu, missed %llu\n",
        (unsigned long long)e.Kept, (unsigned long long)settles, (unsigned long long)e.Settles[Settle_Read], (unsigned long long)e.Settles[Settle_SourceB],
        (unsigned long long)e.Settles[Settle_Texture], (unsigned long long)e.Settles[Settle_Shown], (unsigned long long)e.Settles[Settle_Aged],
        settles ? (double)e.RecordUs / 1000.0 / (double)settles : 0.0,
        (unsigned long long)e.ReadsTimed, e.ReadsTimed ? (double)e.ReadUs / 1000.0 / (double)e.ReadsTimed : 0.0, (double)e.ReadMaxUs / 1000.0,
        (unsigned long long)e.Shows, (unsigned long long)e.NoKeep, (unsigned long long)e.TexLost, (unsigned long long)e.Missed);
    Log(LogLevel::Info, "VKRenderer exact read: capture frames held at the full scale by the streak and quiet rule %llu, by the form of their captures %llu, by a capture layer in engine A's memory %llu\n",
        (unsigned long long)e.HeldRule, (unsigned long long)e.HeldForm, (unsigned long long)e.HeldShown);
    if (CapAhead)
    {
        const auto& a = CapAheadCount;
        Log(LogLevel::Info, "VKRenderer exact read ahead: captures of a still picture made at the full scale ahead %llu, recording %.2f ms each | "
            "layers made again over a full scale picture drawn before %llu | reads that found their layer made ahead %llu\n",
            (unsigned long long)a.Made, a.Made ? (double)a.RecordUs / 1000.0 / (double)a.Made : 0.0, (unsigned long long)a.Shared,
            (unsigned long long)a.Found);
    }
}

void VKRenderer::DropCapKept(int key)
{
    CapKept& k = CapKeep[key];
    if (k.Scene < 0)
        return;
    static_cast<VKRenderer3D*>(Rend3D.get())->ReleaseKeptScene(k.Scene);
    k.Scene = -1;
    CapKeptCount--;
}

void VKRenderer::DropAllCapKept()
{
    auto* rend3D = static_cast<VKRenderer3D*>(Rend3D.get());
    for (CapKept& k : CapKeep)
    {
        if (k.Scene >= 0 && rend3D)
            rend3D->ReleaseKeptScene(k.Scene);
        k.Scene = -1;
    }
    CapKeptCount = 0;
    if (CapFrameScene >= 0 && rend3D)
        rend3D->ReleaseKeptScene(CapFrameScene);
    CapFrameScene = -1;
}

bool VKRenderer::EnsureCapKeptImages(CapKept& k)
{
    for (Image* img : {&k.Prog, &k.Trans})
    {
        if (*img)
            continue;
        ImageDesc desc;
        desc.Format = VK_FORMAT_R16G16B16A16_SFLOAT;
        desc.Width = 256;
        desc.Height = 192;
        desc.Layers = 1;
        desc.Usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!Sched.CreateImage(*img, desc))
            return false;
    }
    return true;
}

// a capture block in the BG or sprite memory of engine A
bool VKRenderer::EngineAShowsCapture()
{
    int info[32];
    bool any = false;
    GPU.GetCaptureInfo_ABG(info);
    for (int i = 0; i < 32; i++)
        any |= info[i] != -1;
    GPU.GetCaptureInfo_AOBJ(info);
    for (int i = 0; i < 16; i++)
        any |= info[i] != -1;
    return any;
}

bool VKRenderer::CaptureCallLazy(int ystart, int yend, bool last, bool usesrcb, bool capfused, u32 srcA, u32 dstmode)
{
    if (!last || ystart != 0 || usesrcb || dstmode == 1)
        return false;
    // the 3D layer alone
    if (!capfused)
        return srcA != 0;
    auto rendA = static_cast<VKRenderer2D*>(Rend2D_A.get());
    for (int t = ystart; t < yend; t++)
    {
        s32 push[12];
        const int kind = CaptureLineKind(t, push);
        // BG0 mosaic, or lines composed at the full resolution with more
        // than one hi-res source
        if (kind == 2 || (kind == 0 && rendA->FusedSrc[t].S0[0] == 4))
            return false;
    }
    return true;
}

// The scene on show, at the lower scale, is drawn again at the full scale
// and stays on show: what reads the 3D layer from here on in this frame
// reads what a full scale frame holds
void VKRenderer::ShowFullScale(int why)
{
    auto* rend3D = static_cast<VKRenderer3D*>(Rend3D.get());
    const int slot = CapFrameScene;
    CapFrameScene = -1;
    if (slot < 0)
        return;
    if (rend3D->ShownScale() < ScaleFactor)
    {
        rend3D->NoteFullScaleWhy(why);
        if (!rend3D->BeginKeptScene(slot, true))
            CapExactCount.TexLost++;
        rend3D->EndKeptScene(true);
        CapExactCount.Shows++;
    }
    rend3D->ReleaseKeptScene(slot);
}

void VKRenderer::SettleAllLow(int why)
{
    for (int key = 0; key < 20; key++)
        SettleCapture(key, why);
}

// line 215, before the frame's scene is built
void VKRenderer::SettleBeforeScene()
{
    // a capture layer in texture memory: the scene may sample it, and a
    // capture of that scene would carry its picture on
    int info[16];
    bool mapped = false;
    GPU.GetCaptureInfo_Texture(info);
    for (int i = 0; i < 16; i++)
        mapped |= info[i] != -1;
    if (mapped)
    {
        SettleAllLow(Settle_Texture);
        return;
    }
    auto* rend3D = static_cast<VKRenderer3D*>(Rend3D.get());
    for (int key = 0; key < 20; key++)
    {
        if (CapKeep[key].Scene >= 0 && rend3D->SceneNumber() - rend3D->KeptSceneNumber(CapKeep[key].Scene) >= kCapKeptAge)
            SettleCapture(key, Settle_Aged);
    }
}

// Makes capture layer `key`, kept from a lower scale frame, what a full
// scale frame would have left: the frame's 3D scene drawn again at the full
// scale, then the capture pass over that picture, at DS resolution into the
// 1x layer (the bytes a read gets) and at the full resolution into the
// hi-res layer. Only the lines that read the 3D layer are drawn; the others
// hold what they held (they do not depend on the scale)
void VKRenderer::SettleCapture(int key, int why)
{
    CapKept& k = CapKeep[key];
    if (k.Scene < 0)
        return;
    const auto t0 = std::chrono::steady_clock::now();
    auto* rend3D = static_cast<VKRenderer3D*>(Rend3D.get());
    auto rendA = static_cast<VKRenderer2D*>(Rend2D_A.get());
    // (the scene's picture at the full scale is there from the draw for an
    // earlier capture of it: only the capture pass is made again)
    Image* drawn = CapAhead ? rend3D->KeptScenePicture(k.Scene) : nullptr;
    if (drawn)
    {
        // (with the scheduler back from a scene that may hold it, as
        // BeginKeptScene() takes it)
        rend3D->JoinSched();
        CapAheadCount.Shared++;
    }
    else if (!rend3D->BeginKeptScene(k.Scene, false))
    {
        CapExactCount.TexLost++;
        Log(LogLevel::Error, "GPU_Vulkan: capture layer %d made again from a scene whose textures were written since\n", key);
    }

    Image* tex3d = drawn ? drawn : OutputTex3D;
    const bool big = k.CapSize != 0;
    const int dstwidth = big ? 256 : 128;
    const int bufferheight = dstwidth;
    VkSampler border = GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER);
    VkSampler repeat = GetSampler(VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    VkSampler edge = GetSampler(VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);

    // as DoCapture() draws them: the 1x layer first, then the hi-res one
    for (int lowres = 1; lowres >= 0; lowres--)
    {
        const int s = lowres ? 1 : ScaleFactor;
        sCaptureConfig config = k.Config;
        u16 vdata[12 * 4];
        memcpy(vdata, k.Vtx, sizeof(vdata));
        if (lowres)
        {
            const int units = Capture1xUnits(), shift = Capture1xShift();
            config.uInvCaptureSize[0] = 1.f / (float)(dstwidth * units);
            for (int i = 0; i < k.NumVtx; i++)
            {
                vdata[i * 4 + 0] = (u16)(s16)(k.Vtx[i * 4 + 0] * units - shift);
                vdata[i * 4 + 1] = (u16)(s16)(k.Vtx[i * 4 + 1] * units - shift);
            }
        }

        StreamAlloc ubo, vtx, uboscan;
        for (;;)
        {
            u64 tick = Sched.CurrentTick();
            ubo = Sched.Stream(sizeof(CaptureConfig), UniformAlign(Ctx));
            memcpy(ubo.Ptr, &config, sizeof(CaptureConfig));
            vtx = Sched.Stream(k.NumVtx * 4 * sizeof(u16), 16);
            memcpy(vtx.Ptr, vdata, k.NumVtx * 4 * sizeof(u16));
            if (k.Fused)
            {
                // (bound, not read by the runs drawn here)
                uboscan = Sched.Stream(sizeof(rendA->ScanlineConfig), UniformAlign(Ctx));
                memcpy(uboscan.Ptr, &rendA->ScanlineConfig, sizeof(rendA->ScanlineConfig));
            }
            if (Sched.CurrentTick() == tick) break;
        }

        // the sets, as DoCapture() makes them. The runs of cSrcA 3 read the
        // 3D layer and the two program images; the plain pass reads the 3D
        // layer as input A; the other bindings only have to be there
        VkDescriptorSet sets[2];
        VkDescriptorSet borderSet = VK_NULL_HANDLE;
        Image* inputB = &AuxInputTex;
        Image* extra[8] = {};
        if (k.Fused)
        {
            Image* inputA = OutputTex2D[0];
            Image* ex[8] = {&rendA->ResolveTex, tex3d, &CaptureOutput128Tex, &CaptureOutput256Tex, rendA->MosaicTex,
                            &rendA->ResolveColorTex, &k.Prog, &k.Trans};
            memcpy(extra, ex, sizeof(extra));
            DescriptorCache::Binding b0[2] = {
                UBOBinding(Sched.StreamBuffer(), sizeof(CaptureConfig)),
                UBOBinding(Sched.StreamBuffer(), sizeof(rendA->ScanlineConfig)),
            };
            DescriptorCache::Binding b1[11] = {
                TexBinding(inputA->View, border),
                TexBinding(inputB->View, repeat),
                TexBinding(rendA->ResolveTex.View, edge),
                TexBinding(tex3d->View, repeat),
                TexBinding(tex3d->View, border),
                TexBinding(CaptureOutput128Tex.View, repeat),
                TexBinding(CaptureOutput256Tex.View, repeat),
                TexBinding(rendA->MosaicTex->View, edge),
                TexBinding(rendA->ResolveColorTex.View, edge),
                TexBinding(k.Prog.View, edge),
                TexBinding(k.Trans.View, edge),
            };
            sets[0] = Desc.Get(CapFusedSetLayout0, b0, 2);
            sets[1] = Desc.Get(CapFusedSetLayout1, b1, 11);
            b1[3] = TexBinding(tex3d->View, border);
            borderSet = Desc.Get(CapFusedSetLayout1, b1, 11);
            Sched.UseSampled(*inputA);
        }
        else
        {
            DescriptorCache::Binding b0 = UBOBinding(Sched.StreamBuffer(), sizeof(CaptureConfig));
            DescriptorCache::Binding b1[2] = {
                TexBinding(tex3d->View, border),
                TexBinding(inputB->View, repeat),
            };
            sets[0] = Desc.Get(CapSetLayout0, &b0, 1);
            sets[1] = Desc.Get(CapSetLayout1, b1, 2);
            Sched.UseSampled(*tex3d);
        }
        Sched.UseSampled(*inputB);
        for (Image* img : extra)
            if (img) Sched.UseSampled(*img);

        PassDesc pass;
        pass.Name = lowres ? "capture-again-1x" : "capture-again";
        if (big)
            pass.Color[0] = lowres ? &Capture1x256Tex : &CaptureOutput256Tex;
        else
            pass.Color[0] = lowres ? &Capture1x128Tex : &CaptureOutput128Tex;
        pass.ColorLayer[0] = k.Layer;
        pass.NumColor = 1;
        const int vpw = dstwidth * s;
        const int vph = bufferheight * s;
        // (the rows are loaded: lines that do not read the 3D layer stay)
        if (k.Y1 > bufferheight)
            pass.Area = {{0, 0}, {(u32)vpw, (u32)vph}};
        else
            pass.Area = {{0, k.Y0 * s}, {(u32)vpw, (u32)((k.Y1 - k.Y0) * s)}};
        Sched.BeginPass(pass);

        Recorder& cmd = Sched.Rec();
        SetViewportScissor(cmd, 0, 0, vpw, vph);
        {
            VkRect2D sc = pass.Area;
            cmd.SetScissor(0, 1, &sc);
        }
        VkBuffer vb = Sched.StreamBuffer();
        VkDeviceSize vboff = vtx.Offset;
        cmd.BindVertexBuffers(0, 1, &vb, &vboff);
        if (!k.Fused)
        {
            cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, CapPipeline);
            u32 dynoff = (u32)ubo.Offset;
            cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, CapLayout, 0, 2, sets, 1, &dynoff);
            cmd.Draw(k.NumVtx, 1, 0, 0);
            continue;
        }

        u32 dynoff[2] = {(u32)ubo.Offset, (u32)uboscan.Offset};
        cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, CapFusedLayout, 0, 2, sets, 2, dynoff);
        cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, CapFusedPipelines[3]);
        for (const CapKept::Run& run : k.Runs)
        {
            VkDescriptorSet tex = run.Push[6] ? borderSet : sets[1];
            cmd.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, CapFusedLayout, 1, 1, &tex, 0, nullptr);
            cmd.PushConstants(CapFusedLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(run.Push), run.Push);
            int d0 = k.DstBase + run.T0, d1 = k.DstBase + run.T1;
            int spans[2][2] = {{d0, std::min(d1, bufferheight)}, {std::max(d0, bufferheight) - bufferheight, d1 - bufferheight}};
            for (auto& sp : spans)
            {
                if (sp[1] <= sp[0])
                    continue;
                VkRect2D sc {{0, sp[0] * s}, {(u32)vpw, (u32)((sp[1] - sp[0]) * s)}};
                cmd.SetScissor(0, 1, &sc);
                cmd.Draw(k.NumVtx, 1, 0, 0);
            }
        }
    }
    Sched.EndPass();
    if (!drawn)
        rend3D->EndKeptScene(false);

    // (a readback copy of the layer made before this is not the layer any more)
    CaptureLayerSerial[key] = ++CaptureDrawSerial;
    CapLayerLow[key] = false;
    DropCapKept(key);
    const u64 us = (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    if (why == Settle_Ahead)
    {
        CapAheadCount.Made++;
        CapAheadCount.RecordUs += us;
        CapLayerAhead[key] = true;
        return;
    }
    CapExactCount.Settles[why]++;
    CapExactCount.RecordUs += us;
}

// The layer this frame captured from a picture that stood still, kept from a
// lower scale frame: made what a full scale frame leaves now, behind the
// frame's work, with the readback copy a read of it takes (see CapAhead)
void VKRenderer::CaptureAhead(int key)
{
    const CapKept& k = CapKeep[key];
    if (!CapExact || k.Scene < 0 || !CapLayerLow[key])
        return;
    if (static_cast<VKRenderer3D*>(Rend3D.get())->KeptSceneStill(k.Scene) < kCapAheadStill)
        return;
    SettleCapture(key, Settle_Ahead);
    RecordCaptureReadback(key);
    Sched.Submit();
}

void VKRenderer::ReleaseHeldCapture()
{
    Catch(false, Why2D_Capture);
    CapCopyHeld = -1;
}

// A held capture copy that was still on its way at the gate line counts as
// late for the core (the GPU is behind the emulated frame) unless the frame
// only got to that line early because its 3D scene went to the scene thread:
// with the scene built on this thread, as it would be without that thread,
// the line comes later by what the scene costs, and a wait shorter than
// that would not have happened
bool VKRenderer::CaptureHoldLate()
{
    Catch(false, Why2D_Capture);
    auto* rend3D = static_cast<VKRenderer3D*>(Rend3D.get());
    return !(rend3D->SceneHandedOver && CapWaitUs <= rend3D->SceneCostEstimateUs());
}

void VKRenderer::SyncVRAMCapture(u32 bank, u32 start, u32 len, bool complete)
{
    Catch(false, Why2D_Capture);
    if (!complete)
        Log(LogLevel::Error, "GPU_Vulkan: !!! READING VRAM AS IT IS BEING CAPTURED TO\n");

    CapReadHot = kCapReadHotFrames;

    if (!CaptureOutput256Tex || !Capture1x256Tex)
        return;

    // no dithering exists on this path: the shader writes the packed 16 bit value

    const bool big = (len != 0);
    const int key = big ? (int)(16 + bank) : (int)((bank << 2) | start);
    const auto t0 = CapLayerLow[key] ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    CapReadSettled = false;
    NoteCaptureRead(key);

    int idx = FindCaptureCopy(key);
    if (idx < 0)
    {
        // not the layer the frame's capture copied (a layer written in an
        // earlier frame, or drawn again since): copy it now, with the
        // scheduler back from a scene that may hold it
        static_cast<VKRenderer3D*>(Rend3D.get())->JoinSched();
        idx = RecordCaptureReadback(key);
        Sched.Submit();
    }

    UnpackCaptureCopy(WaitCaptureCopy(idx), bank, start, len, LiveGPU.VRAM[bank], true);
    if (CapReadSettled)
    {
        // (what the read cost with the layer made again: recording and the GPU's work)
        const u64 us = (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
        CapExactCount.ReadUs += us;
        CapExactCount.ReadMaxUs = std::max(CapExactCount.ReadMaxUs, us);
        CapExactCount.ReadsTimed++;
        CapReadSettled = false;
    }
}

// the texels of a capture's copy as the bank's words; bankBytes is the bank
// (dirty) or a buffer laid out like it
void VKRenderer::UnpackCaptureCopy(const u8* texels, u32 bank, u32 start, u32 len, u8* bankBytes, bool dirty)
{
    u8* vram = bankBytes;
    const bool big = (len != 0);

    if (!big) // 128x128
    {
        // 128 rows of 128 texels
        PackCaptureTexels((u16*)&vram[start * 64 * 512], texels, 128 * 128);

        if (dirty)
        {
            for (u32 j = start * 64; j < (start+1) * 64; j++)
            {
                LiveGPU.VRAMDirty[bank][j] = true;
                LiveGPU.VRAMWritten[bank][j] = true;
            }
        }
    }
    else
    {
        u32 pos = start;
        for (u32 i = 0; i < len;)
        {
            u32 end = pos + len;
            if (end > 4)
                end = 4;

            // rows pos*64 .. end*64, 512 bytes each
            PackCaptureTexels((u16*)&vram[pos * 64 * 512], texels + pos * 64 * 256 * 4, (end - pos) * 64 * 256);

            if (dirty)
            {
                for (u32 j = pos * 64; j < end * 64; j++)
                {
                    LiveGPU.VRAMDirty[bank][j] = true;
                    LiveGPU.VRAMWritten[bank][j] = true;
                }
            }

            i += (end - pos);
            pos += (end - pos);
            pos &= 3;
        }
    }
}


bool VKRenderer::GetFramebuffers(void** top, void** bottom)
{
    Catch();
    // nothing the core could hand around: the frontend uses GetOutput()
    *top = nullptr;
    *bottom = nullptr;
    return false;
}


bool VKRenderer::NeedsShaderCompile()
{
    Catch();
    return Rend3D->NeedsShaderCompile();
}

void VKRenderer::ShaderCompileStep(int& current, int& count)
{
    Catch();
    return Rend3D->ShaderCompileStep(current, count);
}


// ---- the 2D work on a thread of its own ----
//
// On the emulation thread the 2D engines' work of every line (what changed,
// the VRAM, palettes and layers brought to the GPU, the passes recorded) took
// 4 to 15 % of the frame, and its code pushed the guest code's translations
// out of the instruction cache between the CPU turns. The renderer draws from
// a copy of the console's display state instead of the state itself, and the
// lines of a frame are drawn on the mn-draw2d thread: at each line the
// emulation thread records what changed since the call before (the engines'
// registers, the screens, capture and 3D layer registers it reads, the VRAM
// mapping when it was written, palettes and sprite memory when anything in
// them was written, the VRAM blocks written since) and goes on; the thread
// applies a record to the copy and makes exactly the call the emulation
// thread would have made, in the same order. A line therefore sees exactly
// what it saw on the emulation thread. Every other call into the renderer
// (VBlank, the 3D side, display capture reads, savestates, the frame's end)
// first waits until the thread has drawn every line handed over, then brings
// the copy up to date and runs where it is called: the renderer is never
// used from two threads at once, and the console only ever sees the
// renderer between such calls, as before.
//
// The copy keeps its own VRAM banks for the banks the 2D side can read (the
// engines' slots, the LCDC for VRAM display); banks mapped as texture,
// texture palette or ARM7 memory are copied whole when they come back. What
// the renderer writes into the console is only the readback of display
// captures (written to the console's VRAM from a call that waits, see
// SyncVRAMCapture()) and the engines' window bit (bit 1 of GPU2D::Win0Active
// and Win1Active, kept between lines by the renderer and saved with the
// console's state): Catch() gives it back to the console.

namespace
{
#if defined(__linux__) || defined(__ANDROID__)
void Futex(std::atomic<u32>* word, int op, u32 val, const struct timespec* timeout = nullptr)
{
    syscall(SYS_futex, reinterpret_cast<u32*>(word), op, val, timeout, nullptr, 0);
}
#endif

constexpr u32 Align8(u32 n) { return (n + 7) & ~7u; }

struct Rec2DHead
{
    u32 Size;           // bytes of the record, a multiple of 8
    u16 Line;
    u8 Kind;            // VKRenderer::Rec2D_*
    u8 Parts;           // Part2D_*
};
static_assert(sizeof(Rec2DHead) == 8);

enum : u8
{
    Part2D_Whole = 1 << 0,      // everything, the copy's VRAM cache reset first
    Part2D_Map = 1 << 1,        // the VRAM mapping
    Part2D_Palette = 1 << 2,
    Part2D_OAM = 1 << 3,
    Part2D_FIFO = 1 << 4,       // the display FIFO's line
};

// what every record holds after the two engines' registers
struct Rec2DFixed
{
    u32 CaptureCnt;
    u32 PaletteDirty, OAMDirty;
    u32 RenderNumPolygons, RenderClearAttr1, RenderDispCnt;
    u16 VCount;
    u16 MasterBrightnessA, MasterBrightnessB;
    u16 RenderXPos;
    u16 CapFlags[16];
    u8 ScreensEnabled, ScreenSwap, CaptureEnable, Pad0;
    u16 Blocks;         // the 512 byte VRAM blocks that follow
    u16 Pad1;
};
static_assert((sizeof(Rec2DFixed) & 7) == 0);

// the VRAM mapping; pointers into the banks as bank << 20 | offset, into the
// capture block flags as their index (-1: none)
struct Rec2DMap
{
    u32 LCDC, ABG[32], AOBJ[16], BBG[8], BOBJ[8], ABGExtPal[4], AOBJExtPal, BBGExtPal[4], BOBJExtPal;
    u32 Texture[4], TexPal[8], ARM7[2];
    s32 PtrABG[32], PtrAOBJ[16], PtrBBG[8], PtrBOBJ[8];
    s8 CbfABG[32], CbfAOBJ[16], CbfBBG[8], CbfBOBJ[8];
    u8 VRAMCNT[9], VRAMSTAT;
    u16 Pad0;
    u32 MapWrites, Unmap2D[2];
    u32 Pad1;
};
static_assert((sizeof(Rec2DMap) & 7) == 0);

constexpr u32 kVRAMBytes = (4 * 128 + 64 + 16 + 16 + 32 + 16) * 1024;
}

bool VKRenderer::Draw2DWakeLine(u32 line) const
{
    // the line a record wakes the thread at: the first (the lines' uploads
    // go to the GPU with line 1's sprites), the chunk boundaries (their
    // lines are composed and sent), every few lines between, and the last
    // (from Draw2DWakeTail on every line: what is left at VBlank is waited for;
    // from Draw2DHelp on none: the emulation thread draws what is left)
    if (Draw2DHelp && line >= (u32)Draw2DHelp && line < 192)
        return false;
    return line == 0 || line >= 191 || (ChunkLines && (line % (u32)ChunkLines) == 0) ||
           (Draw2DWakeEvery && (line % (u32)Draw2DWakeEvery) == 0) || (Draw2DWakeTail && line >= (u32)Draw2DWakeTail);
}

void VKRenderer::WakeDraw2D(bool always)
{
#if defined(__linux__) || defined(__ANDROID__)
    if (always || Draw2DAsleep.load(std::memory_order_seq_cst))
    {
        Futex(&RingPub, FUTEX_WAKE_PRIVATE, 1);
        Draw2DCount.Wakes++;
    }
#endif
}

void VKRenderer::WaitDraw2D(int why)
{
    const u32 target = RingPut;
    if (RingDone.load(std::memory_order_acquire) == target)
        return;
    const auto t0 = std::chrono::steady_clock::now();
    // (MELONDS_VK_2DHELP: the thread is not on them, the records left are
    // drawn here, in order, instead of waking it and waiting)
    u32 free = 0;
    if (Draw2DHelp && Draw2DOwner.compare_exchange_strong(free, 2, std::memory_order_acq_rel))
    {
        u32 at = RingDone.load(std::memory_order_acquire);
        while (at != target)
        {
            const u8* rec = Ring.get() + (at % kRingSize);
            RunRecord(rec);
            at += reinterpret_cast<const Rec2DHead*>(rec)->Size;
        }
        RingDone.store(at, std::memory_order_seq_cst);
        Draw2DOwner.store(0, std::memory_order_seq_cst);
        const u64 us = (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
        Draw2DCount.Helped[why]++;
        Draw2DCount.HelpUs[why] += us;
        return;
    }
    EmuWaiting.store(1, std::memory_order_seq_cst);
    WakeDraw2D();
    for (;;)
    {
        const u32 done = RingDone.load(std::memory_order_seq_cst);
        if (done == target)
            break;
#if defined(__linux__) || defined(__ANDROID__)
        Futex(&RingDone, FUTEX_WAIT_PRIVATE, done);
#endif
    }
    EmuWaiting.store(0, std::memory_order_relaxed);
    const u64 us = (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    Draw2DCount.Waits[why]++;
    Draw2DCount.WaitUs[why] += us;
    Draw2DCount.WaitMaxUs = std::max(Draw2DCount.WaitMaxUs, us);
}

u8* VKRenderer::RingSpace(u32 need)
{
    u32 at = RingPut % kRingSize;
    // a record never wraps: a pad fills the ring's end before one that would
    const u32 pad = (at + need > kRingSize) ? kRingSize - at : 0;
    if (RingPut - RingDone.load(std::memory_order_acquire) + pad + need > kRingSize)
        WaitDraw2D(Why2D_Ring);
    if (pad)
    {
        Rec2DHead* h = reinterpret_cast<Rec2DHead*>(Ring.get() + at);
        h->Size = pad;
        h->Line = 0;
        h->Kind = Rec2D_Pad;
        h->Parts = 0;
        RingPut += pad;
        at = 0;
    }
    return Ring.get() + at;
}

void VKRenderer::RingHandOver(u32 used)
{
    RingPut += used;
    Draw2DCount.Records++;
    Draw2DCount.Bytes += used;
    RingPub.store(RingPut, std::memory_order_seq_cst);
}

u32 VKRenderer::StateBound()
{
    const melonDS::GPU& g = LiveGPU;
    u32 n = sizeof(Rec2DHead) + 2 * Align8(UnitRegBytes) + sizeof(Rec2DFixed) + sizeof(Rec2DMap) + 2 * 2048 + 512;
    if (CopyWhole)
        return n + kVRAMBytes;
    // (a mapping written since may bring a bank back: every bank counts)
    const bool mapped = g.VRAMMapWrites != CopyMapWrites;
    u32 blocks = 0;
    for (u32 b = 0; b < 9; b++)
    {
        if (!mapped && ((CopyUntracked >> b) & 1))
            continue;
        const u64* d = g.VRAMWritten[b].Data;
        blocks += (u32)(__builtin_popcountll(d[0]) + __builtin_popcountll(d[1]) + __builtin_popcountll(d[2]) +
                        __builtin_popcountll(d[3]));
    }
    return Align8(n + blocks * (512 + 2) + 8);
}

u32 VKRenderer::TakeState(u8* dst, u32 line, u8 kind)
{
    melonDS::GPU& g = LiveGPU;
    Rec2DHead* h = reinterpret_cast<Rec2DHead*>(dst);
    h->Line = (u16)line;
    h->Kind = kind;
    h->Parts = 0;
    if (kind == Rec2D_Sprites)
    {
        h->Size = sizeof(Rec2DHead);
        return h->Size;
    }
    const bool whole = CopyWhole;
    if (whole)
        h->Parts |= Part2D_Whole;
    u8* p = dst + sizeof(Rec2DHead);

    // the engines' registers
    memcpy(p, &g.GPU2D_A.Enabled, UnitRegBytes);
    p += Align8(UnitRegBytes);
    memcpy(p, &g.GPU2D_B.Enabled, UnitRegBytes);
    p += Align8(UnitRegBytes);

    Rec2DFixed* f = reinterpret_cast<Rec2DFixed*>(p);
    p += sizeof(Rec2DFixed);
    f->CaptureCnt = g.CaptureCnt;
    f->RenderNumPolygons = g.GPU3D.RenderNumPolygons;
    f->RenderClearAttr1 = g.GPU3D.RenderClearAttr1;
    f->RenderDispCnt = g.GPU3D.RenderDispCnt;
    f->VCount = g.VCount;
    f->MasterBrightnessA = g.MasterBrightnessA;
    f->MasterBrightnessB = g.MasterBrightnessB;
    f->RenderXPos = g.GPU3D.GetRenderXPos();
    memcpy(f->CapFlags, g.VRAMCaptureBlockFlags, sizeof(f->CapFlags));
    f->ScreensEnabled = g.ScreensEnabled ? 1 : 0;
    f->ScreenSwap = g.ScreenSwap ? 1 : 0;
    f->CaptureEnable = g.CaptureEnable ? 1 : 0;
    f->Pad0 = 0;

    // the VRAM mapping, when it was written
    if (whole || g.VRAMMapWrites != CopyMapWrites)
    {
        h->Parts |= Part2D_Map;
        Rec2DMap* m = reinterpret_cast<Rec2DMap*>(p);
        p += sizeof(Rec2DMap);
        m->LCDC = g.VRAMMap_LCDC;
        memcpy(m->ABG, g.VRAMMap_ABG, sizeof(m->ABG));
        memcpy(m->AOBJ, g.VRAMMap_AOBJ, sizeof(m->AOBJ));
        memcpy(m->BBG, g.VRAMMap_BBG, sizeof(m->BBG));
        memcpy(m->BOBJ, g.VRAMMap_BOBJ, sizeof(m->BOBJ));
        memcpy(m->ABGExtPal, g.VRAMMap_ABGExtPal, sizeof(m->ABGExtPal));
        m->AOBJExtPal = g.VRAMMap_AOBJExtPal;
        memcpy(m->BBGExtPal, g.VRAMMap_BBGExtPal, sizeof(m->BBGExtPal));
        m->BOBJExtPal = g.VRAMMap_BOBJExtPal;
        memcpy(m->Texture, g.VRAMMap_Texture, sizeof(m->Texture));
        memcpy(m->TexPal, g.VRAMMap_TexPal, sizeof(m->TexPal));
        memcpy(m->ARM7, g.VRAMMap_ARM7, sizeof(m->ARM7));
        auto ptr = [&g](const u8* q) -> s32
        {
            if (!q)
                return -1;
            for (u32 b = 0; b < 9; b++)
                if (q >= g.VRAM[b] && q <= g.VRAM[b] + g.VRAMMask[b])
                    return (s32)((b << 20) | (u32)(q - g.VRAM[b]));
            return -1;
        };
        auto cbf = [&g](const u16* q) -> s8
        {
            return q ? (s8)(q - g.VRAMCaptureBlockFlags) : (s8)-1;
        };
        for (int i = 0; i < 32; i++) { m->PtrABG[i] = ptr(g.VRAMPtr_ABG[i]); m->CbfABG[i] = cbf(g.VRAMCBF_ABG[i]); }
        for (int i = 0; i < 16; i++) { m->PtrAOBJ[i] = ptr(g.VRAMPtr_AOBJ[i]); m->CbfAOBJ[i] = cbf(g.VRAMCBF_AOBJ[i]); }
        for (int i = 0; i < 8; i++)
        {
            m->PtrBBG[i] = ptr(g.VRAMPtr_BBG[i]);
            m->CbfBBG[i] = cbf(g.VRAMCBF_BBG[i]);
            m->PtrBOBJ[i] = ptr(g.VRAMPtr_BOBJ[i]);
            m->CbfBOBJ[i] = cbf(g.VRAMCBF_BOBJ[i]);
        }
        memcpy(m->VRAMCNT, g.VRAMCNT, sizeof(m->VRAMCNT));
        m->VRAMSTAT = g.VRAMSTAT;
        m->Pad0 = 0;
        m->MapWrites = g.VRAMMapWrites;
        m->Unmap2D[0] = g.VRAMUnmap2D[0];
        m->Unmap2D[1] = g.VRAMUnmap2D[1];
        m->Pad1 = 0;
        CopyMapWrites = g.VRAMMapWrites;
        // the banks the copy does not keep from here
        u32 untracked = 0;
        for (u32 v : g.VRAMMap_Texture)
            untracked |= v;
        for (u32 v : g.VRAMMap_TexPal)
            untracked |= v;
        for (u32 v : g.VRAMMap_ARM7)
            untracked |= v;
        CopyUntracked = (u16)(untracked & 0x1FF);
    }

    // palettes and sprite memory, all of each when anything in it was written
    // (its write marks go with it)
    f->PaletteDirty = g.PaletteDirty;
    f->OAMDirty = g.OAMDirty;
    if (whole || g.PaletteDirty)
    {
        h->Parts |= Part2D_Palette;
        memcpy(p, g.Palette, sizeof(g.Palette));
        p += sizeof(g.Palette);
        g.PaletteDirty = 0;
    }
    if (whole || g.OAMDirty)
    {
        h->Parts |= Part2D_OAM;
        memcpy(p, g.OAM, sizeof(g.OAM));
        p += sizeof(g.OAM);
        g.OAMDirty = 0;
    }

    // the display FIFO's line, when the line reads it (FIFO display, or a
    // capture with the FIFO as source B)
    {
        const u32 capcnt = g.CaptureCnt;
        if (((g.GPU2D_A.DispCnt >> 16) & 0x3) == 3 ||
            (g.CaptureEnable && ((capcnt >> 29) & 0x3) != 0 && ((capcnt >> 25) & 0x1)))
        {
            h->Parts |= Part2D_FIFO;
            memcpy(p, g.DispFIFOBuffer, sizeof(g.DispFIFOBuffer));
            p += sizeof(g.DispFIFOBuffer);
        }
    }

    // VRAM: the blocks written since the last record, of the banks the copy
    // keeps (GPU::VRAMWritten); a bank mapped as texture, texture palette or
    // ARM7 memory keeps its marks until it comes back. A whole state takes
    // every bank as it is
    u32 blocks = 0;
    if (whole)
    {
        for (u32 b = 0; b < 9; b++)
        {
            const u32 size = g.VRAMMask[b] + 1;
            memcpy(p, g.VRAM[b], size);
            p += size;
            g.VRAMWritten[b].Clear();
        }
    }
    else
    {
        for (u32 b = 0; b < 9; b++)
        {
            if ((CopyUntracked >> b) & 1)
                continue;
            const u64* d = g.VRAMWritten[b].Data;
            blocks += (u32)(__builtin_popcountll(d[0]) + __builtin_popcountll(d[1]) + __builtin_popcountll(d[2]) +
                            __builtin_popcountll(d[3]));
        }
    }
    f->Blocks = (u16)blocks;
    f->Pad1 = 0;
    if (blocks)
    {
        u16* list = reinterpret_cast<u16*>(p);
        u8* data = p + Align8(blocks * 2);
        u32 k = 0;
        for (u32 b = 0; b < 9; b++)
        {
            if ((CopyUntracked >> b) & 1)
                continue;
            u64* d = g.VRAMWritten[b].Data;
            for (u32 w = 0; w < 4; w++)
            {
                u64 bits = d[w];
                d[w] = 0;
                while (bits)
                {
                    const u32 blk = w * 64 + (u32)__builtin_ctzll(bits);
                    bits &= bits - 1;
                    list[k] = (u16)((b << 8) | blk);
                    memcpy(data + k * 512, g.VRAM[b] + blk * 512, 512);
                    k++;
                }
            }
        }
        p = data + blocks * 512;
    }
    CopyWhole = false;

    h->Size = Align8((u32)(p - dst));
    if (Draw2DStats && kind != Rec2D_State) [[unlikely]]
        CountWrites(line, h->Parts, blocks);
    return h->Size;
}

void VKRenderer::CountWrites(u32 line, u8 parts, u32 blocks)
{
    bool regs = false;
    for (int e = 0; e < 2; e++)
    {
        const melonDS::GPU2D& u = e ? LiveGPU.GPU2D_B : LiveGPU.GPU2D_A;
        WrittenRegs w;
        memset(&w, 0, sizeof(w));
        w.DispCnt = u.DispCnt;
        for (int i = 0; i < 4; i++)
        {
            w.BGCnt[i] = u.BGCnt[i];
            w.BGXPos[i] = u.BGXPos[i];
            w.BGYPos[i] = u.BGYPos[i];
            w.Win[i] = u.Win0Coords[i];
            w.Win[4 + i] = u.Win1Coords[i];
            w.WinCnt[i] = u.WinCnt[i];
        }
        for (int i = 0; i < 2; i++)
        {
            w.BGXRef[i] = u.BGXRef[i];
            w.BGYRef[i] = u.BGYRef[i];
            w.BGRot[i * 4 + 0] = u.BGRotA[i];
            w.BGRot[i * 4 + 1] = u.BGRotB[i];
            w.BGRot[i * 4 + 2] = u.BGRotC[i];
            w.BGRot[i * 4 + 3] = u.BGRotD[i];
        }
        w.BlendCnt = u.BlendCnt;
        w.BlendAlpha = u.BlendAlpha;
        w.EVY = u.EVY;
        w.MasterBrightness = e ? LiveGPU.MasterBrightnessB : LiveGPU.MasterBrightnessA;
        if (line > 0 && memcmp(&w, &StatRegs[e], sizeof(w)) != 0)
            regs = true;
        StatRegs[e] = w;
    }
    if (line == 0)
        return;
    Draw2DCount.RegLines += regs ? 1 : 0;
    Draw2DCount.PalLines += (parts & (Part2D_Palette | Part2D_OAM)) ? 1 : 0;
    Draw2DCount.VRAMLines += blocks ? 1 : 0;
    Draw2DCount.VRAMBlocks += blocks;
}

void VKRenderer::ApplyState(const u8* src)
{
    melonDS::GPU& c = GPU;
    const Rec2DHead* h = reinterpret_cast<const Rec2DHead*>(src);
    const bool whole = (h->Parts & Part2D_Whole) != 0;
    const u8* p = src + sizeof(Rec2DHead);
    if (whole)
        c.ResetVRAMCache();

    for (melonDS::GPU2D* u : {&c.GPU2D_A, &c.GPU2D_B})
    {
        // (bit 1 of the window states is the copy's own, see above)
        const u8 w0 = u->Win0Active, w1 = u->Win1Active;
        memcpy(&u->Enabled, p, UnitRegBytes);
        p += Align8(UnitRegBytes);
        if (!whole)
        {
            u->Win0Active = (u8)((u->Win0Active & ~2) | (w0 & 2));
            u->Win1Active = (u8)((u->Win1Active & ~2) | (w1 & 2));
        }
    }

    const Rec2DFixed* f = reinterpret_cast<const Rec2DFixed*>(p);
    p += sizeof(Rec2DFixed);
    c.CaptureCnt = f->CaptureCnt;
    c.GPU3D.RenderNumPolygons = f->RenderNumPolygons;
    c.GPU3D.RenderClearAttr1 = f->RenderClearAttr1;
    c.GPU3D.RenderDispCnt = f->RenderDispCnt;
    c.GPU3D.RenderXPos = f->RenderXPos;
    c.VCount = f->VCount;
    c.MasterBrightnessA = f->MasterBrightnessA;
    c.MasterBrightnessB = f->MasterBrightnessB;
    memcpy(c.VRAMCaptureBlockFlags, f->CapFlags, sizeof(f->CapFlags));
    c.ScreensEnabled = f->ScreensEnabled != 0;
    c.ScreenSwap = f->ScreenSwap != 0;
    c.CaptureEnable = f->CaptureEnable != 0;

    if (h->Parts & Part2D_Map)
    {
        const Rec2DMap* m = reinterpret_cast<const Rec2DMap*>(p);
        p += sizeof(Rec2DMap);
        c.VRAMMap_LCDC = m->LCDC;
        memcpy(c.VRAMMap_ABG, m->ABG, sizeof(m->ABG));
        memcpy(c.VRAMMap_AOBJ, m->AOBJ, sizeof(m->AOBJ));
        memcpy(c.VRAMMap_BBG, m->BBG, sizeof(m->BBG));
        memcpy(c.VRAMMap_BOBJ, m->BOBJ, sizeof(m->BOBJ));
        memcpy(c.VRAMMap_ABGExtPal, m->ABGExtPal, sizeof(m->ABGExtPal));
        c.VRAMMap_AOBJExtPal = m->AOBJExtPal;
        memcpy(c.VRAMMap_BBGExtPal, m->BBGExtPal, sizeof(m->BBGExtPal));
        c.VRAMMap_BOBJExtPal = m->BOBJExtPal;
        memcpy(c.VRAMMap_Texture, m->Texture, sizeof(m->Texture));
        memcpy(c.VRAMMap_TexPal, m->TexPal, sizeof(m->TexPal));
        memcpy(c.VRAMMap_ARM7, m->ARM7, sizeof(m->ARM7));
        auto ptr = [&c](s32 v) -> u8* { return v < 0 ? nullptr : c.VRAM[(u32)v >> 20] + ((u32)v & 0xFFFFF); };
        auto cbf = [&c](s8 v) -> u16* { return v < 0 ? nullptr : &c.VRAMCaptureBlockFlags[v]; };
        for (int i = 0; i < 32; i++) { c.VRAMPtr_ABG[i] = ptr(m->PtrABG[i]); c.VRAMCBF_ABG[i] = cbf(m->CbfABG[i]); }
        for (int i = 0; i < 16; i++) { c.VRAMPtr_AOBJ[i] = ptr(m->PtrAOBJ[i]); c.VRAMCBF_AOBJ[i] = cbf(m->CbfAOBJ[i]); }
        for (int i = 0; i < 8; i++)
        {
            c.VRAMPtr_BBG[i] = ptr(m->PtrBBG[i]);
            c.VRAMCBF_BBG[i] = cbf(m->CbfBBG[i]);
            c.VRAMPtr_BOBJ[i] = ptr(m->PtrBOBJ[i]);
            c.VRAMCBF_BOBJ[i] = cbf(m->CbfBOBJ[i]);
        }
        memcpy(c.VRAMCNT, m->VRAMCNT, sizeof(m->VRAMCNT));
        c.VRAMSTAT = m->VRAMSTAT;
        c.VRAMMapWrites = m->MapWrites;
        c.VRAMUnmap2D[0] = m->Unmap2D[0];
        c.VRAMUnmap2D[1] = m->Unmap2D[1];
    }

    if (h->Parts & Part2D_Palette)
    {
        memcpy(c.Palette, p, sizeof(c.Palette));
        p += sizeof(c.Palette);
    }
    c.PaletteDirty |= f->PaletteDirty;
    if (h->Parts & Part2D_OAM)
    {
        memcpy(c.OAM, p, sizeof(c.OAM));
        p += sizeof(c.OAM);
    }
    c.OAMDirty |= f->OAMDirty;
    if (h->Parts & Part2D_FIFO)
    {
        memcpy(c.DispFIFOBuffer, p, sizeof(c.DispFIFOBuffer));
        p += sizeof(c.DispFIFOBuffer);
    }

    if (whole)
    {
        // (the cache was reset above: everything is derived anew)
        for (u32 b = 0; b < 9; b++)
        {
            const u32 size = c.VRAMMask[b] + 1;
            memcpy(c.VRAM[b], p, size);
            p += size;
        }
    }
    if (f->Blocks)
    {
        const u16* list = reinterpret_cast<const u16*>(p);
        const u8* data = p + Align8((u32)f->Blocks * 2);
        for (u32 k = 0; k < f->Blocks; k++)
        {
            const u32 b = list[k] >> 8, blk = list[k] & 0xFF;
            memcpy(c.VRAM[b] + blk * 512, data + k * 512, 512);
            c.VRAMDirty[b].Data[blk >> 6] |= (u64)1 << (blk & 63);
        }
        p = data + (u32)f->Blocks * 512;
    }
}

void VKRenderer::Catch(bool whole, int why)
{
    if (Draw2DThread.joinable())
        WaitDraw2D(why);
    if (whole)
        CopyWhole = true;
    else if (!CopyWhole)
    {
        for (int e = 0; e < 2; e++)
        {
            melonDS::GPU2D& l = e ? LiveGPU.GPU2D_B : LiveGPU.GPU2D_A;
            const melonDS::GPU2D& c = e ? GPU.GPU2D_B : GPU.GPU2D_A;
            l.Win0Active = (u8)((l.Win0Active & ~2) | (c.Win0Active & 2));
            l.Win1Active = (u8)((l.Win1Active & ~2) | (c.Win1Active & 2));
        }
    }
    const u32 bound = StateBound();
    if (SyncBuf.size() < bound)
        SyncBuf.resize(bound);
    TakeState(SyncBuf.data(), LiveGPU.VCount, Rec2D_State);
    ApplyState(SyncBuf.data());
}

void VKRenderer::RunRecord(const u8* rec)
{
    const Rec2DHead* h = reinterpret_cast<const Rec2DHead*>(rec);
    switch (h->Kind)
    {
    case Rec2D_Line:
        ApplyState(rec);
        DrawScanline3DPart(h->Line);
        DrawScanline2DPart(h->Line);
        break;
    case Rec2D_Line2D:
        ApplyState(rec);
        DrawScanline2DPart(h->Line);
        break;
    case Rec2D_Sprites:
        DrawSpritesNow(h->Line);
        break;
    default:
        break;
    }
}

void VKRenderer::Draw2DMain()
{
    Vulkan::RendererThreadStarted("mn-draw2d");
#if defined(__linux__) || defined(__ANDROID__)
    // MELONDS_VK_2DPRIO: n > 0 SCHED_FIFO n, n <= 0 the normal policy at nice n
    // (unset: the level the frontend gives the renderer's threads);
    // MELONDS_VK_2DCPUS: the cores it may run on ("1-3", "0:2")
    if (const char* e = getenv("MELONDS_VK_2DPRIO"))
    {
        const int prio = atoi(e);
        sched_param sp {};
        if (prio > 0)
        {
            sp.sched_priority = prio;
            if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0)
                Log(LogLevel::Warn, "Vulkan: 2D thread SCHED_FIFO %d denied\n", prio);
        }
        else
        {
            sched_setscheduler(0, SCHED_OTHER, &sp);
            setpriority(PRIO_PROCESS, 0, prio);
        }
    }
    if (const char* e = getenv("MELONDS_VK_2DCPUS"))
    {
        cpu_set_t set;
        CPU_ZERO(&set);
        const char* q = e;
        while (*q)
        {
            char* end;
            const long a = strtol(q, &end, 10);
            if (end == q)
                break;
            long b = a;
            q = end;
            if (*q == '-')
            {
                b = strtol(q + 1, &end, 10);
                q = end;
            }
            for (long cpu = a; cpu <= b && cpu < CPU_SETSIZE; cpu++)
                if (cpu >= 0)
                    CPU_SET((int)cpu, &set);
            if (*q == ':' || *q == ',')
                q++;
        }
        if (CPU_COUNT(&set) > 0 && sched_setaffinity(0, sizeof(set), &set) != 0)
            Log(LogLevel::Warn, "Vulkan: 2D thread cores %s denied\n", e);
    }
#endif
    for (;;)
    {
        // (RingDone only moves on with the records' owner: the thread or, at
        // a wait, the emulation thread, see WaitDraw2D())
        u32 at = RingDone.load(std::memory_order_acquire);
        u32 pub = RingPub.load(std::memory_order_acquire);
        if (at == pub && Draw2DSpinUs) [[unlikely]]
        {
            // (testing, MELONDS_VK_2DSPIN=<us>: the thread looks for the next
            // record that long before it sleeps, holding its core)
            const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(Draw2DSpinUs);
            while (at == pub && !Draw2DQuit.load(std::memory_order_relaxed) && std::chrono::steady_clock::now() < until)
                pub = RingPub.load(std::memory_order_acquire);
        }
        if (at == pub)
        {
            Draw2DAsleep.store(1, std::memory_order_seq_cst);
            pub = RingPub.load(std::memory_order_seq_cst);
            if (at == pub)
            {
                if (Draw2DQuit.load(std::memory_order_acquire))
                    break;
#if defined(__linux__) || defined(__ANDROID__)
                // (a time limit: the end may come between the look and the wait)
                const struct timespec limit {0, 50 * 1000 * 1000};
                Futex(&RingPub, FUTEX_WAIT_PRIVATE, pub, &limit);
#endif
            }
            Draw2DAsleep.store(0, std::memory_order_relaxed);
            continue;
        }
        u32 free = 0;
        if (!Draw2DOwner.compare_exchange_strong(free, 1, std::memory_order_acq_rel))
        {
            // the emulation thread draws them itself: until it is done
#if defined(__linux__) || defined(__ANDROID__)
            const struct timespec limit {0, 1000 * 1000};
            Futex(&RingDone, FUTEX_WAIT_PRIVATE, at, &limit);
#endif
            continue;
        }
        at = RingDone.load(std::memory_order_acquire);
        pub = RingPub.load(std::memory_order_acquire);
        const auto t0 = std::chrono::steady_clock::now();
        while (at != pub)
        {
            const u8* rec = Ring.get() + (at % kRingSize);
            RunRecord(rec);
            at += reinterpret_cast<const Rec2DHead*>(rec)->Size;
            if (at == pub)
                pub = RingPub.load(std::memory_order_acquire);
        }
        Draw2DBusyUs.fetch_add((u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count(),
                               std::memory_order_relaxed);
        RingDone.store(at, std::memory_order_seq_cst);
        Draw2DOwner.store(0, std::memory_order_seq_cst);
#if defined(__linux__) || defined(__ANDROID__)
        if (EmuWaiting.load(std::memory_order_seq_cst))
            Futex(&RingDone, FUTEX_WAKE_PRIVATE, INT_MAX);
#endif
    }
}

void VKRenderer::LogDraw2DStats()
{
    const double n = 600.0;
    const auto& c = Draw2DCount;
    static const char* const why[Why2D_Count] = {"frame", "capture", "3d", "other", "ring"};
    char waits[640];
    int at = 0;
    for (int i = 0; i < Why2D_Count; i++)
        at += snprintf(waits + at, sizeof(waits) - (size_t)at, " %s %.2f/%.3f ms (drawn here %.2f/%.3f ms)", why[i], (double)c.Waits[i] / n,
                       (double)c.WaitUs[i] / 1000.0 / n, (double)c.Helped[i] / n, (double)c.HelpUs[i] / 1000.0 / n);
    Log(LogLevel::Info, "draw2d: %llu of 600 frames on the thread, %.1f records %.1f KB %.1f wakes a frame, thread %.3f ms a frame, waits (per frame: count/ms)%s, longest %.3f ms; lines 1-191 a frame with written registers %.1f, palettes or sprites %.1f, VRAM %.1f (%.1f blocks)\n",
        (unsigned long long)c.Deferred, (double)c.Records / n, (double)c.Bytes / 1024.0 / n, (double)c.Wakes / n,
        (double)Draw2DBusyUs.exchange(0) / 1000.0 / n, waits, (double)c.WaitMaxUs / 1000.0, (double)c.RegLines / n,
        (double)c.PalLines / n, (double)c.VRAMLines / n, (double)c.VRAMBlocks / n);
    Draw2DCount = {};
    FrameLogWaitUs = FrameLogFrameUs = FrameLogCapUs = FrameLog3DUs = FrameLogHelpUs = 0;
}

}
