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

#ifndef GPU3D_TEXCACHEVULKAN
#define GPU3D_TEXCACHEVULKAN

#include <memory>
#include <vector>

#include "GPU3D_Texcache.h"
#include "VulkanSupport.h"

namespace melonDS
{

template <typename, typename>
class Texcache;

class VKRenderer;

// Texture handles are indices into an image table. Index 0 is never handed
// out, so the GL renderer's sentinels (0 = no texture, (u32)-1 and (u32)-2 =
// display captures) keep their meaning.
//
// The texture cache keeps its own copy of the loader, so the table is shared
// between every copy: the 3D renderer looks images up through its own copy.
class TexcacheVulkanLoader
{
public:
    explicit TexcacheVulkanLoader(VKRenderer& parent);

    u32 GenerateTexture(u32 width, u32 height, u32 layers);
    void UploadTexture(u32 handle, u32 width, u32 height, u32 layer, void* data);
    void DeleteTexture(u32 handle);

    // the image behind a handle, nullptr for 0, the sentinels or a deleted one
    Vulkan::Image* GetImage(u32 handle) const;
    // every texel of the layer has alpha 31 (as last uploaded)
    bool LayerOpaque(u32 handle, u32 layer) const;

    // which alpha values the texels of a rectangle of the layer can have (as
    // last uploaded): AlphaFull (31), AlphaPartial (1 to 30) and AlphaLow
    // (0 to 15) bits. x0..x1 and y0..y1 are inclusive texel ranges inside the
    // texture. Conservative: a bit may be set for a texel next to the
    // rectangle, and all are set for a layer that was not uploaded yet
    enum { AlphaFull = 1, AlphaPartial = 2, AlphaLow = 4, AlphaAll = 7 };
    u32 RegionAlpha(u32 handle, u32 layer, u32 x0, u32 x1, u32 y0, u32 y1) const;
    // how many blocks of the rectangle hold texels of alpha 31 (counts[0])
    // and of alpha 1 to 30 (counts[1]), added to counts, and its number of
    // blocks added to blocks; false when the layer is not known
    bool RegionBlocks(u32 handle, u32 layer, u32 x0, u32 x1, u32 y0, u32 y1, u32 counts[2], u32& blocks) const;
    // the Alpha* bits of every texel of a layer as last uploaded (one byte
    // per texel, row by row). An upload makes a new one: a holder keeps
    // reading the texels it was given, on any thread
    struct TexelAlphas
    {
        u32 Width = 0, Height = 0;
        std::vector<u8> Bits;
        // for the one thread that looks texels up through it (the 3D
        // renderer's alpha trimming, see there): its own tables and notes
        mutable std::vector<u64> Rows;
        mutable u32 Words = 0;
        mutable u32 Tries = 0, Hits = 0, SkipUntil = 0;
    };
    std::shared_ptr<const TexelAlphas> LayerAlphas(u32 handle, u32 layer) const;

    // counts every change to the texture images (created, deleted, grown or
    // written): while it stays the same, a handle and layer still hold the
    // texels they held before
    u64 ChangeCount() const { return Tab->Changes; }
    // the value ChangeCount() had right after the texels of a layer were last
    // written (or its array made): while that is not above a count taken
    // earlier, the layer still holds the texels it held at that count,
    // whatever happened to other textures since. ~0 for a layer never handed out
    u64 LayerWritten(u32 handle, u32 layer) const
    {
        if (handle == 0 || handle >= Tab->Written.size() || layer >= Tab->Written[handle].size())
            return ~(u64)0;
        return Tab->Written[handle][layer];
    }

private:
    struct Table
    {
        // unique_ptr so the images keep their address while the table grows
        std::vector<std::unique_ptr<Vulkan::Image>> Images;
        // per handle, bit n: layer n holds a texel below alpha 31 (or was not
        // uploaded yet). The cache creates at most 64 layers per array
        std::vector<u64> TranslucentLayers;
        // per handle and layer: where the texels with alpha 31 and with alpha
        // 1 to 30 are, as counts per block of texels summed over the area
        // above and left of each block corner (summed area tables)
        struct AlphaMap
        {
            u32 Width = 0, Height = 0;
            u32 Shift = 0;              // blocks of (1 << Shift) texels squared
            u32 BW = 0, BH = 0;         // blocks per row and column
            std::vector<u16> Sum[3];    // (BW+1) * (BH+1): [0] alpha 31, [1] alpha 1..30, [2] alpha 0..15
            std::shared_ptr<const TexelAlphas> Texels;
        };
        std::vector<std::vector<AlphaMap>> AlphaMaps;
        std::vector<u32> FreeHandles;
        u64 Changes = 0;
        // per handle and layer: Changes as of its last write (LayerWritten())
        std::vector<std::vector<u64>> Written;
        // per handle, the layers the cache asked for; the image holds fewer
        // until one beyond them is uploaded (the cache hands out the lowest
        // layer first)
        std::vector<u32> MaxLayers;
    };

    // layers an array starts with, doubled as the cache fills it
    static constexpr u32 kFirstLayers = 4;
    // makes the image of a handle hold `layer`, copying the layers it has
    // into a larger one
    void EnsureLayer(u32 handle, u32 layer);

    VKRenderer* Parent;
    std::shared_ptr<Table> Tab;
};

using TexcacheVulkan = Texcache<TexcacheVulkanLoader, u32>;

}

#endif
