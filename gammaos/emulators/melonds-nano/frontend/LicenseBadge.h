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

// The "UNREGISTERED DEVICE" badge of a console that is not registered.
//
// The home decides whether the console is registered and publishes it
// (common/src/NanoLicenseState.h, nano-common); while it says no, the same
// badge the home shows drifts over the game: it turns at the edges of the DS
// top screen and changes colour at each turn.
//
// It is one more box of the renderer's overlay (VKRenderer::SetOverlay(),
// as the RetroAchievements cards: RaUi.h): the picture nano-common makes
// (NanoLicenseBadge.h, the plate and the words) is handed to the renderer
// once per colour, and a frame only moves the box. The box is drawn with the
// cards' shader (shaders/RaCardFS.glsl) as the last draw on the top screen,
// or over the copy pass's panel picture at the panel's pixels. The overlay
// draws on the DS top screen only, so the touch screen has no badge.
//
// A registered console pays one test a frame (Wanted()) and nothing else:
// no pipeline, picture or box is ever made for it. The pipeline is made on
// a helper thread the first time the console is found unregistered.
//
// While the console is unregistered no LCD screen effect is drawn either
// (main.cpp, applyFx): the setting stays as the player left it and is
// applied again the moment the console is registered.
//
// Threads: everything here is called on the emulation thread, between
// frames.

#ifndef MELONDS_NANO_LICENSEBADGE_H
#define MELONDS_NANO_LICENSEBADGE_H

#include <stdint.h>

#include <atomic>
#include <thread>
#include <vector>

#include "GPU_Vulkan.h"

namespace MelonNano
{

class MenuGfx;

class LicenseBadge
{
public:
    // the badge's box and picture among the renderer's: the last of each, so
    // the badge is drawn over every other box (RaUi.cpp keeps below them)
    static constexpr int kSlot = melonDS::VKRenderer::kOverlaySlots - 1;
    static constexpr int kPicture = melonDS::VKRenderer::kOverlayPictures - 1;

    ~LicenseBadge()
    {
        if (Builder.joinable())
            Builder.join();
    }

    // gfx: where the DS top screen is on its panel. Reads the verdict once,
    // so the first frame already knows it
    void Init(MenuGfx& gfx, melonDS::VKRenderer& vk);
    // before the renderer goes
    void Shutdown(melonDS::VKRenderer& vk);

    // the frame loop calls Frame() after a frame when this is true: the
    // console is unregistered, or the badge of a console registered a moment
    // ago is still up. The verdict is a property nano-common reads again at
    // most once a second, so this is a look at the clock and a compare
    bool Wanted() const;
    // moves the badge, or takes it away once the console is registered
    void Frame(melonDS::VKRenderer& vk);
    // the verdict as the last Init() or Frame() found it
    bool Unregistered() const { return Unreg; }

private:
    void StartPipeline();
    void Remove(melonDS::VKRenderer& vk);

    MenuGfx* Gfx = nullptr;
    melonDS::Vulkan::Context* Ctx = nullptr;
    bool Unreg = false;
    bool Shown = false;         // the box is set, or the picture is with the renderer

    // the pipeline (made on a helper thread, only for an unregistered console)
    std::thread Builder;
    bool Started = false;
    std::atomic<bool> Built {false};
    VkDescriptorSetLayout PicLayout = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkShaderModule VS = VK_NULL_HANDLE, FS = VK_NULL_HANDLE;

    // the picture the renderer holds: its size, and what it was made for
    std::vector<uint8_t> Rgba;
    int PicW = 0, PicH = 0;
    int PicColour = -1, PicShort = 0;
};

}

#endif // MELONDS_NANO_LICENSEBADGE_H
