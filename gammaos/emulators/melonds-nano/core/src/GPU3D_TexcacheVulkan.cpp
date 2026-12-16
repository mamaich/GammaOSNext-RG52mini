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

#include "GPU3D_TexcacheVulkan.h"

#include <algorithm>
#include "GPU_Vulkan.h"
#include "Platform.h"

namespace melonDS
{

using Platform::Log;
using Platform::LogLevel;

TexcacheVulkanLoader::TexcacheVulkanLoader(VKRenderer& parent)
    : Parent(&parent), Tab(std::make_shared<Table>())
{
    // handle 0 is reserved
    Tab->Images.emplace_back(nullptr);
    Tab->TranslucentLayers.emplace_back(~(u64)0);
    Tab->AlphaMaps.emplace_back();
    Tab->MaxLayers.emplace_back(0);
    Tab->Written.emplace_back();
}

u32 TexcacheVulkanLoader::GenerateTexture(u32 width, u32 height, u32 layers)
{
    Tab->Changes++;
    u32 handle;
    if (!Tab->FreeHandles.empty())
    {
        handle = Tab->FreeHandles.back();
        Tab->FreeHandles.pop_back();
    }
    else
    {
        handle = (u32)Tab->Images.size();
        Tab->Images.emplace_back(nullptr);
        Tab->TranslucentLayers.emplace_back(0);
        Tab->AlphaMaps.emplace_back();
        Tab->MaxLayers.emplace_back(0);
        Tab->Written.emplace_back();
    }
    // (a handle taken again: none of its layers holds what it held)
    Tab->Written[handle].assign(layers, Tab->Changes);
    Tab->TranslucentLayers[handle] = ~(u64)0;
    // a layer without a map counts as holding every alpha
    Tab->AlphaMaps[handle].assign(layers, Table::AlphaMap());

    // a freed handle keeps its Image struct, the scheduler may still refer
    // to it until the deferred destruction has run
    if (!Tab->Images[handle])
        Tab->Images[handle] = std::make_unique<Vulkan::Image>();
    Vulkan::Image* img = Tab->Images[handle].get();

    Vulkan::ImageDesc desc;
    desc.Format = VK_FORMAT_R8G8B8A8_UINT;
    desc.Width = width;
    desc.Height = height;
    // storage for the first layers only, EnsureLayer() grows it
    Tab->MaxLayers[handle] = layers;
    desc.Layers = std::min<u32>(layers, kFirstLayers);
    desc.Array = true;
    desc.Usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

    if (!Parent->GetScheduler().CreateImage(*img, desc))
        Log(LogLevel::Error, "Vulkan texcache: could not create a %ux%ux%u texture array\n", width, height, layers);

    return handle;
}

void TexcacheVulkanLoader::EnsureLayer(u32 handle, u32 layer)
{
    Vulkan::Image* img = GetImage(handle);
    if (!img || !*img || layer < img->Layers || handle >= Tab->MaxLayers.size())
        return;
    const u32 max = Tab->MaxLayers[handle];
    if (layer >= max)
        return;
    u32 n = img->Layers;
    while (n <= layer)
        n *= 2;
    n = std::min(n, max);

    Vulkan::Scheduler& sched = Parent->GetScheduler();
    Vulkan::Image grown;
    Vulkan::ImageDesc desc;
    desc.Format = img->Format;
    desc.Width = img->Width;
    desc.Height = img->Height;
    desc.Layers = n;
    desc.Array = true;
    desc.Usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!sched.CreateImage(grown, desc))
    {
        Log(LogLevel::Error, "Vulkan texcache: could not grow a %ux%u texture array to %u layers\n",
            desc.Width, desc.Height, n);
        return;
    }

    // the layers handed out so far, in command order after every draw
    // recorded with the old image (which lives until those have run)
    sched.EndPass();
    sched.UseTransferSrc(*img);
    sched.UseTransferDst(grown);
    sched.FlushBarriers();
    VkImageCopy region {};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, img->Layers};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, img->Layers};
    region.extent = {img->Width, img->Height, 1};
    sched.Rec().CopyImage(img->Img, img->Layout, grown.Img, grown.Layout, 1, &region);

    Parent->Desc.Forget(img->View);
    sched.DestroyImage(*img);
    *img = std::move(grown);
    Tab->Changes++;
}

void TexcacheVulkanLoader::UploadTexture(u32 handle, u32 width, u32 height, u32 layer, void* data)
{
    Tab->Changes++;
    if (handle != 0 && handle < Tab->Written.size())
    {
        std::vector<u64>& written = Tab->Written[handle];
        if (layer >= written.size())
            written.resize(layer + 1, Tab->Changes);
        written[layer] = Tab->Changes;
    }
    EnsureLayer(handle, layer);
    Vulkan::Image* img = GetImage(handle);
    if (!img || !*img || layer >= img->Layers) return;

    Parent->GetScheduler().Upload(*img, layer, 0, 0, width, height, data, 4);
    Vulkan::TexelsUploaded.fetch_add((u64)width * height, std::memory_order_relaxed);

    if (handle >= Tab->TranslucentLayers.size()) return;

    // texels are R6G6B6A5 in the four bytes of a u32: alpha is the top byte.
    // One pass marks the blocks holding alpha 31 and alpha 1..30 texels
    // (as unsigned, alpha - 1 is below 30 for 1..30 only) and the ones with
    // alpha 0 to 15, and finds the lowest alpha
    std::vector<Table::AlphaMap>& maps = Tab->AlphaMaps[handle];
    if (layer >= maps.size()) maps.resize(layer + 1);
    Table::AlphaMap& m = maps[layer];
    m.Width = width;
    m.Height = height;
    m.Shift = 2;
    while (((std::max(width, height) + (1u << m.Shift) - 1) >> m.Shift) > 64) m.Shift++;
    m.BW = (width + (1u << m.Shift) - 1) >> m.Shift;
    m.BH = (height + (1u << m.Shift) - 1) >> m.Shift;

    u8 blocks[64 * 64] {};
    const u32* texels = (const u32*)data;
    u32 minAlpha = 31;
    auto alphas = std::make_shared<TexelAlphas>();
    alphas->Width = width;
    alphas->Height = height;
    alphas->Bits.resize((size_t)width * height);
    for (u32 y = 0; y < height; y++)
    {
        u8* brow = &blocks[(y >> m.Shift) * m.BW];
        const u32* trow = &texels[y * width];
        u8* arow = &alphas->Bits[(size_t)y * width];
        for (u32 x = 0; x < width; x++)
        {
            const u32 a = trow[x] >> 24;
            minAlpha = std::min(minAlpha, a);
            const u8 bits = (a == 31 ? 1 : 0) | ((u32)(a - 1) < 30 ? 2 : 0) | (a < 16 ? 4 : 0);
            arow[x] = bits;
            brow[x >> m.Shift] |= bits;
        }
    }
    m.Texels = std::move(alphas);

    const u32 sw = m.BW + 1;
    for (int k = 0; k < 3; k++)
    {
        std::vector<u16>& sum = m.Sum[k];
        sum.assign(sw * (m.BH + 1), 0);
        for (u32 by = 0; by < m.BH; by++)
        {
            u16 row = 0;
            for (u32 bx = 0; bx < m.BW; bx++)
            {
                row += (blocks[by * m.BW + bx] >> k) & 1;
                sum[(by + 1) * sw + bx + 1] = sum[by * sw + bx + 1] + row;
            }
        }
    }

    if (layer < 64)
    {
        const u64 bit = (u64)1 << layer;
        if (minAlpha >= 31) Tab->TranslucentLayers[handle] &= ~bit;
        else                Tab->TranslucentLayers[handle] |= bit;
    }
}

bool TexcacheVulkanLoader::LayerOpaque(u32 handle, u32 layer) const
{
    if (handle == 0 || handle >= Tab->TranslucentLayers.size() || layer >= 64)
        return false;
    return !(Tab->TranslucentLayers[handle] & ((u64)1 << layer));
}

u32 TexcacheVulkanLoader::RegionAlpha(u32 handle, u32 layer, u32 x0, u32 x1, u32 y0, u32 y1) const
{
    const u32 all = AlphaAll;
    if (handle == 0 || handle >= Tab->AlphaMaps.size()) return all;
    const std::vector<Table::AlphaMap>& maps = Tab->AlphaMaps[handle];
    if (layer >= maps.size()) return all;
    const Table::AlphaMap& m = maps[layer];
    if (m.Sum[0].empty() || x0 > x1 || y0 > y1 || x1 >= m.Width || y1 >= m.Height) return all;

    // blocks bx0..bx1, by0..by1 cover the rectangle
    const u32 bx0 = x0 >> m.Shift, bx1 = (x1 >> m.Shift) + 1;
    const u32 by0 = y0 >> m.Shift, by1 = (y1 >> m.Shift) + 1;
    const u32 sw = m.BW + 1;
    u32 res = 0;
    for (int k = 0; k < 3; k++)
    {
        const u16* sum = m.Sum[k].data();
        const u32 n = (u32)sum[by1 * sw + bx1] - sum[by0 * sw + bx1] - sum[by1 * sw + bx0] + sum[by0 * sw + bx0];
        if (n) res |= 1u << k;
    }
    return res;
}

bool TexcacheVulkanLoader::RegionBlocks(u32 handle, u32 layer, u32 x0, u32 x1, u32 y0, u32 y1, u32 counts[2], u32& blocks) const
{
    if (handle == 0 || handle >= Tab->AlphaMaps.size()) return false;
    const std::vector<Table::AlphaMap>& maps = Tab->AlphaMaps[handle];
    if (layer >= maps.size()) return false;
    const Table::AlphaMap& m = maps[layer];
    if (m.Sum[0].empty() || x0 > x1 || y0 > y1 || x1 >= m.Width || y1 >= m.Height) return false;
    const u32 bx0 = x0 >> m.Shift, bx1 = (x1 >> m.Shift) + 1;
    const u32 by0 = y0 >> m.Shift, by1 = (y1 >> m.Shift) + 1;
    const u32 sw = m.BW + 1;
    for (int k = 0; k < 2; k++)
    {
        const u16* sum = m.Sum[k].data();
        counts[k] += (u32)sum[by1 * sw + bx1] - sum[by0 * sw + bx1] - sum[by1 * sw + bx0] + sum[by0 * sw + bx0];
    }
    blocks += (bx1 - bx0) * (by1 - by0);
    return true;
}

std::shared_ptr<const TexcacheVulkanLoader::TexelAlphas> TexcacheVulkanLoader::LayerAlphas(u32 handle, u32 layer) const
{
    if (handle == 0 || handle >= Tab->AlphaMaps.size()) return nullptr;
    const std::vector<Table::AlphaMap>& maps = Tab->AlphaMaps[handle];
    if (layer >= maps.size()) return nullptr;
    return maps[layer].Texels;
}

void TexcacheVulkanLoader::DeleteTexture(u32 handle)
{
    Tab->Changes++;
    Vulkan::Image* img = GetImage(handle);
    if (!img || !*img) return;

    // the scheduler keeps the Vulkan objects alive until the GPU is done
    Parent->GetScheduler().DestroyImage(*img);
    Tab->FreeHandles.push_back(handle);
}

Vulkan::Image* TexcacheVulkanLoader::GetImage(u32 handle) const
{
    if (handle == 0 || handle >= Tab->Images.size())
        return nullptr;

    return Tab->Images[handle].get();
}

}
