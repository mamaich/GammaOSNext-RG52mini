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

// A Vulkan pipeline cache kept in a file from one run to the next: the
// pipelines a run makes come from the driver's code of the last run instead
// of a compile of their shaders (VkPresent's screen and effect passes took
// about 150 ms of the RG DS's start before the first frame without one).
// The driver checks that the data is its own (vendor, device, its cache id)
// and starts from nothing when it is not. Each new build with changed
// shaders adds its pipelines to the file; past kMaxBytes the file is
// dropped and made again from this run's.
//
// Open() before the pipelines, Close() after them (on the same thread).

#ifndef MELONDS_NANO_PIPELINECACHEFILE_H
#define MELONDS_NANO_PIPELINECACHEFILE_H

#include <stdio.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "VulkanSupport.h"

namespace MelonNano
{

class PipelineCacheFile
{
public:
    static constexpr long kMaxBytes = 4L << 20;

    ~PipelineCacheFile() { Close(); }

    // the cache with the last run's data; VK_NULL_HANDLE (pipelines made
    // without one) when path is empty or the driver has none to give
    VkPipelineCache Open(VkDevice dev, const std::string& path)
    {
        using namespace melonDS::Vulkan;
        Close();
        if (path.empty())
            return VK_NULL_HANDLE;
        Dev = dev;
        Path = path;
        std::vector<uint8_t> data;
        if (FILE* f = fopen(path.c_str(), "rbe"))
        {
            fseek(f, 0, SEEK_END);
            const long len = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (len > 0 && len <= kMaxBytes)
            {
                data.resize((size_t)len);
                if (fread(data.data(), 1, data.size(), f) != data.size())
                    data.clear();
            }
            fclose(f);
        }
        VkPipelineCacheCreateInfo ci {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        ci.initialDataSize = data.size();
        ci.pInitialData = data.empty() ? nullptr : data.data();
        if (vkCreatePipelineCache(dev, &ci, nullptr, &Cache) != VK_SUCCESS)
        {
            // (data the driver will not take at all: from nothing)
            ci.initialDataSize = 0;
            ci.pInitialData = nullptr;
            data.clear();
            if (vkCreatePipelineCache(dev, &ci, nullptr, &Cache) != VK_SUCCESS)
                Cache = VK_NULL_HANDLE;
        }
        Loaded = std::move(data);
        return Cache;
    }

    // what was read from the file (bytes)
    size_t LoadedBytes() const { return Loaded.size(); }

    // the file written again when the cache holds anything else than was read (whole, then
    // renamed over the old one), the cache destroyed. Compared by content, not by size: a new
    // driver refuses the old data and the same pipelines made again come out the same size,
    // so the stale file stayed and every run compiled from nothing (the in-game menu's first
    // opening froze the game and its sound for about two seconds after the Turnip update).
    void Close()
    {
        using namespace melonDS::Vulkan;
        if (!Cache)
            return;
        size_t size = 0;
        if (vkGetPipelineCacheData(Dev, Cache, &size, nullptr) == VK_SUCCESS && size && (long)size <= kMaxBytes)
        {
            std::vector<uint8_t> data(size);
            if (vkGetPipelineCacheData(Dev, Cache, &size, data.data()) == VK_SUCCESS)
                data.resize(size);
            else
                data.clear();
            if (!data.empty() && data != Loaded)
            {
                const std::string tmp = Path + ".part";
                FILE* f = fopen(tmp.c_str(), "wbe");
                bool ok = f && fwrite(data.data(), 1, size, f) == size;
                if (f)
                    ok = (fclose(f) == 0) && ok;
                if (!ok || rename(tmp.c_str(), Path.c_str()) != 0)
                    unlink(tmp.c_str());
            }
        }
        vkDestroyPipelineCache(Dev, Cache, nullptr);
        Cache = VK_NULL_HANDLE;
    }

private:
    VkDevice Dev = VK_NULL_HANDLE;
    VkPipelineCache Cache = VK_NULL_HANDLE;
    std::string Path;
    std::vector<uint8_t> Loaded;   // the file's data as it was read
};

}

#endif // MELONDS_NANO_PIPELINECACHEFILE_H
