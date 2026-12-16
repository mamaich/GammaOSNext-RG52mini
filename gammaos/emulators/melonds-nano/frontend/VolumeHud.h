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

// The volume slider over a running game.
//
// The volume keys belong to the system: Android changes the level for every sound and
// publishes it (persist.gammaos.nano.volume and volmax), also while a game holds the
// panels. A game that draws nothing then leaves the player guessing, so the slider the
// home shows is shown here too: the same panel, speaker, bar and percentage, laid out by
// the nano programs' shared NanoSliderHud.h (nano-common), at the top centre of the DS
// top screen for a second and a half after the last change.
//
// It is one more box of the renderer's overlay (VKRenderer::SetOverlay(), as the
// unregistered badge: LicenseBadge.h): the slider is drawn into a small picture in
// memory when the level changes and the box shows it with the cards' shader. While the
// level stands still a frame pays one look at the property's serial (Wanted()).
//
// Threads: everything here is called on the emulation thread, between frames.

#ifndef MELONDS_NANO_VOLUMEHUD_H
#define MELONDS_NANO_VOLUMEHUD_H

#include <stdint.h>

#include <atomic>
#include <thread>
#include <vector>

#include <sys/system_properties.h>

#include "GPU_Vulkan.h"

namespace MelonNano
{

class MenuGfx;

class VolumeHud
{
public:
    // its box and picture among the renderer's: under the badge, over the achievements'
    static constexpr int kSlot = melonDS::VKRenderer::kOverlaySlots - 2;
    static constexpr int kPicture = melonDS::VKRenderer::kOverlayPictures - 2;

    ~VolumeHud()
    {
        if (Builder.joinable())
            Builder.join();
    }

    // gfx: where the DS top screen is on its panel. The level as it stands now is no change
    void Init(MenuGfx& gfx, melonDS::VKRenderer& vk);
    // before the renderer goes
    void Shutdown(melonDS::VKRenderer& vk);
    // true when the level changed since the last look, or the slider is still up
    bool Wanted();
    // draws the slider for a new level, takes it away once its time is over
    void Frame(melonDS::VKRenderer& vk);

private:
    void StartPipeline();
    bool LevelChanged();
    void Paint(int pct, int gw, int gh);

    MenuGfx* Gfx = nullptr;
    melonDS::Vulkan::Context* Ctx = nullptr;
    VkDescriptorSetLayout PicLayout = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkShaderModule VS = VK_NULL_HANDLE, FS = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
    std::thread Builder;
    std::atomic<bool> Built {false};
    bool Started = false;

    const prop_info* Info = nullptr;    // persist.gammaos.nano.volume
    uint32_t Serial = 0;
    int64_t FindUs = 0;                 // when the property was last looked for
    bool Pending = false;               // a change seen, not drawn yet
    bool Shown = false;
    int64_t UntilUs = 0;                // when the slider goes
    int ShownPct = -1, ShownW = 0, ShownH = 0;  // what the picture holds, for which screen size
    std::vector<uint8_t> Rgba;
    int PicW = 0, PicH = 0;
    float PicX = 0, PicY = 0;           // its place on the top screen (panel px)
};

}

#endif
