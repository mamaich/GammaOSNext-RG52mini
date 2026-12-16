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

#include "PanelColour.h"

#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <mutex>
#include <vector>

#include "DrmScanout.h"
#include "NanoColorMatrix.h"

namespace MelonNano
{

using namespace melonDS;
using namespace melonDS::Vulkan;

namespace PanelColour
{

namespace
{

// the uniform block of shaders/PanelColour.glsl: the matrix's rows, the offset in w
struct Block
{
    float Red[4], Green[4], Blue[4];
};
// versions kept: a version is written again only after this many changes, one a frame
// at most, long after the last frame that named it was drawn
constexpr u32 kVersions = 32;

struct Entry
{
    VkPipeline Plain = VK_NULL_HANDLE;
    Maker Make;
    Variant Made;
    bool Tried = false;
};

struct State
{
    Context* Ctx = nullptr;
    const DrmScanout* Drm = nullptr;
    bool Polled = false;
    bool On = false;
    bool Failed = false;
    int Said = 0;                           // what the log said last (Poll(); 0: nothing in force)
    android::colormatrix::Matrix Of[2];     // by panel
    VkDescriptorSetLayout Layout = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    VkDescriptorSet Set = VK_NULL_HANDLE;
    Buffer Data;
    VkDeviceSize Stride = 0;
    u32 Version = 0;
    PFN_vkFlushMappedMemoryRanges Flush = nullptr;
    std::mutex Mu;                          // Entries (parts register from their own threads)
    std::vector<Entry> Entries;
};
State G;

// the set, its layout and the buffer, the first time a matrix is not the identity
bool MakeGpu(Scheduler& sched)
{
    if (G.Set)
        return true;
    if (G.Failed || !G.Ctx)
        return false;
    VkDevice dev = G.Ctx->Device;
    VkDescriptorSetLayoutBinding b {};
    b.binding = 0;
    b.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    b.descriptorCount = 1;
    b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo dl {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 1;
    dl.pBindings = &b;
    VkDescriptorPoolSize ps {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1};
    VkDescriptorPoolCreateInfo dp {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 1;
    dp.poolSizeCount = 1;
    dp.pPoolSizes = &ps;
    G.Stride = std::max<VkDeviceSize>(G.Ctx->Props.limits.minUniformBufferOffsetAlignment, 64);
    static_assert(sizeof(Block) <= 64, "a block per stride");
    bool ok = vkCreateDescriptorSetLayout(dev, &dl, nullptr, &G.Layout) == VK_SUCCESS &&
              vkCreateDescriptorPool(dev, &dp, nullptr, &G.Pool) == VK_SUCCESS &&
              sched.CreateBuffer(G.Data, G.Stride * 2 * kVersions, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true) && G.Data.Map;
    if (ok)
    {
        VkDescriptorSetAllocateInfo ai {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = G.Pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &G.Layout;
        ok = vkAllocateDescriptorSets(dev, &ai, &G.Set) == VK_SUCCESS;
    }
    if (!ok)
    {
        G.Failed = true;
        G.Set = VK_NULL_HANDLE;
        fprintf(stderr, "colour: the panels' colour matrices could not be set up, the picture stays uncorrected\n");
        return false;
    }
    VkDescriptorBufferInfo bi {G.Data.Buf, 0, sizeof(Block)};
    VkWriteDescriptorSet w {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = G.Set;
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    w.pBufferInfo = &bi;
    vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
    if (!G.Data.Coherent)
        G.Flush = (PFN_vkFlushMappedMemoryRanges)vkGetDeviceProcAddr(dev, "vkFlushMappedMemoryRanges");
    return true;
}

// the matrices in force into the next version of the buffer
void Write()
{
    G.Version = (G.Version + 1) % kVersions;
    for (int i = 0; i < 2; i++)
    {
        // (column-major 3x3 and the offset column, NanoColorMatrix.h, into rows)
        const float* m = G.Of[i].m;
        Block blk;
        for (int c = 0; c < 3; c++)
        {
            blk.Red[c] = m[c * 3 + 0];
            blk.Green[c] = m[c * 3 + 1];
            blk.Blue[c] = m[c * 3 + 2];
        }
        blk.Red[3] = m[9];
        blk.Green[3] = m[10];
        blk.Blue[3] = m[11];
        memcpy(G.Data.Map + (G.Version * 2 + i) * G.Stride, &blk, sizeof(blk));
    }
    if (G.Flush)
    {
        VkMappedMemoryRange range {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = G.Data.Mem;
        range.size = VK_WHOLE_SIZE;
        G.Flush(G.Ctx->Device, 1, &range);
    }
}

}

void Init(Context& ctx, const DrmScanout& drm)
{
    G.Ctx = &ctx;
    G.Drm = &drm;
    G.Polled = false;
    G.On = false;
}

void Shutdown(Scheduler* sched)
{
    if (!G.Ctx)
        return;
    VkDevice dev = G.Ctx->Device;
    if (G.Data.Buf && sched)
        sched->DestroyBuffer(G.Data);
    G.Data = Buffer {};
    if (G.Pool) vkDestroyDescriptorPool(dev, G.Pool, nullptr);
    if (G.Layout) vkDestroyDescriptorSetLayout(dev, G.Layout, nullptr);
    G.Pool = VK_NULL_HANDLE;
    G.Layout = VK_NULL_HANDLE;
    G.Set = VK_NULL_HANDLE;
    G.On = false;
    G.Polled = false;
    G.Failed = false;
    G.Ctx = nullptr;
    G.Drm = nullptr;
}

bool Poll(Scheduler& sched)
{
    namespace cm = android::colormatrix;
    if (!G.Ctx || !G.Drm)
        return false;
    cm::Matrix top, bottom;
    const bool t = cm::pollScreen(cm::kTop, &top);
    const bool b = cm::pollScreen(cm::kBottom, &bottom);
    if (!t && !b && G.Polled)
        return false;
    G.Polled = true;
    // the top matrix to the primary panel, the bottom one to the other (see the top of
    // PanelColour.h); one panel: the top matrix
    const bool two = G.Drm->NumPanels() >= 2;
    const int primary = two ? G.Drm->PrimaryPanel() : 0;
    G.Of[primary] = top;
    G.Of[primary ^ 1] = two ? bottom : top;
    const bool want = !G.Of[0].identity || !G.Of[1].identity;
    const bool on = want && MakeGpu(sched);
    if (on)
        Write();
    // (said when a panel goes from corrected to not or back, not for every step of a fade)
    const int said = !want ? 0 : !on ? 1 : 2 | (top.identity ? 0 : 4) | (two && !bottom.identity ? 8 : 0);
    if (said != G.Said)
    {
        G.Said = said;
        if (!want)
            fprintf(stderr, "colour: no panel colour matrix in force\n");
        else if (on)
            fprintf(stderr, "colour: panel %d (GammaOS top) %s, panel %d (bottom) %s\n", primary,
                    top.identity ? "as it is" : "corrected", primary ^ 1,
                    !two ? "absent" : bottom.identity ? "as it is" : "corrected");
    }
    G.On = on;
    return true;
}

bool Active()
{
    return G.On;
}

VkDescriptorSetLayout SetLayout()
{
    return G.Layout;
}

VkDescriptorSet Set()
{
    return G.Set;
}

u32 Offset(int panel)
{
    return (u32)((G.Version * 2 + (panel == 1 ? 1 : 0)) * G.Stride);
}

bool Identity(int panel)
{
    return G.Of[panel == 1 ? 1 : 0].identity;
}

bool Ground(int panel, float rgb[3])
{
    const android::colormatrix::Matrix& m = G.Of[panel == 1 ? 1 : 0];
    bool lit = false;
    for (int c = 0; c < 3; c++)
    {
        rgb[c] = std::clamp(m.m[9 + c], 0.0f, 1.0f);
        lit = lit || rgb[c] > 0.0005f;
    }
    return G.On && lit;
}

void Register(VkPipeline plain, Maker make)
{
    if (!plain || !make)
        return;
    std::lock_guard<std::mutex> lk(G.Mu);
    Entry e;
    e.Plain = plain;
    e.Make = std::move(make);
    G.Entries.push_back(std::move(e));
}

void Unregister(VkPipeline plain)
{
    std::lock_guard<std::mutex> lk(G.Mu);
    for (auto it = G.Entries.begin(); it != G.Entries.end();)
        it = it->Plain == plain ? G.Entries.erase(it) : std::next(it);
}

const Variant* VariantOf(VkPipeline plain)
{
    if (!G.Layout)
        return nullptr;
    std::lock_guard<std::mutex> lk(G.Mu);
    for (Entry& e : G.Entries)
    {
        if (e.Plain != plain)
            continue;
        if (!e.Tried)
        {
            e.Tried = true;
            if (!e.Make(G.Layout, e.Made) || !e.Made.Pipeline || !e.Made.Layout)
            {
                e.Made = Variant {};
                fprintf(stderr, "colour: a pipeline with the panel's matrix could not be made, its boxes stay uncorrected\n");
            }
        }
        return e.Made.Pipeline ? &e.Made : nullptr;
    }
    return nullptr;
}

}

}
