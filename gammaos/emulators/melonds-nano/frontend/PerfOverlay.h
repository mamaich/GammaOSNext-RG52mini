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

// The on-screen performance overlay: a few lines of text (blit and game
// rate, lost vblanks, emulation, GPU and input to flip times) in a box at the top left
// of the DS top screen. The renderer draws it as the last draw of its fused
// output pass (VKRenderer::SetOverlay()), so it costs one small draw in a
// pass that runs anyway: no pass, submission, copy or readback of its own.
// Where a copy pass makes the panel's pixels (an LCD effect, a scaled copy)
// it is drawn over that pass's result instead, each font pixel a whole
// number of panel pixels, never under the effect (VkPresent::PanelOverlays()).
// The text travels in push constants and the font is a table in the shader,
// so there is no texture, buffer or descriptor either. Off, nothing at all
// is recorded. The text changes once a second, with the stats window.
// A notice (SetNotice(): the 3D scale lowered for want of memory) heads the
// box in red for its seconds, with the overlay off the box holds only that.
// While fast forward runs an amber ">>" follows it (with the overlay off
// the box holds only those) and the GAME rate is amber.

#ifndef MELONDS_NANO_PERFOVERLAY_H
#define MELONDS_NANO_PERFOVERLAY_H

#include <string>
#include <thread>

#include "GPU_Vulkan.h"

namespace MelonNano
{

class PerfOverlay
{
public:
    ~PerfOverlay() { Shutdown(); }

    enum Level { Off = 0, Fps = 1, Full = 2, NumLevels = 3 };

    struct Numbers
    {
        double BlitFps = 0;     // flips that showed a new frame, per second (BLIT)
        double GameFps = 0;     // emulated frames per second (GAME)
        unsigned Lost = 0;      // vblanks that showed no new frame
        double EmuMs = 0, GpuMs = 0, InputFlipMs = 0;   // averages over the window
        // the rate a whole second reads when no vblank went without a new frame (the paced
        // refresh rate); 0: not known (uncapped, fast forward), the rates are shown as they are
        double FullFps = 0;
    };

    // the pipeline is created on a helper thread from here, off the frame
    // path (a toggle later finds it ready); a failure keeps the overlay off
    void Init(melonDS::Vulkan::Context& ctx);
    void Shutdown();

    Level GetLevel() const { return Lvl; }
    // takes effect on the renderer right away (call between frames)
    void SetLevel(melonDS::VKRenderer& vk, Level l);
    void Cycle(melonDS::VKRenderer& vk) { SetLevel(vk, (Level)((Lvl + 1) % NumLevels)); }
    // the mode tags of the full page (e.g. "COARSE"), upper case
    void SetTags(const std::string& tags) { Tags = tags; }
    // new numbers for the text (only while on)
    void Update(melonDS::VKRenderer& vk, const Numbers& n);
    // the fast forward badge, on or off (call between frames)
    void SetFastForward(melonDS::VKRenderer& vk, bool on);
    // a notice of up to kMaxRows - 2 lines of 16 characters ('\n' between
    // them), shown for `seconds` (call between frames)
    void SetNotice(melonDS::VKRenderer& vk, const std::string& text, int seconds);
    // once a second: a notice whose time is up goes
    void Second(melonDS::VKRenderer& vk);

private:
    void Apply(melonDS::VKRenderer& vk);
    bool CreatePipeline();
    // waits for the helper thread; whether the pipeline exists
    bool Ready();
    std::thread Builder;
    bool Built = false;

    melonDS::Vulkan::Context* Ctx = nullptr;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkShaderModule VS = VK_NULL_HANDLE, FS = VK_NULL_HANDLE;
    // the box drawn with the panel's colour matrix (PanelColour.h): made only when a
    // matrix is in force while the box is drawn over a copy pass's picture
    VkPipelineLayout ColourLayout = VK_NULL_HANDLE;
    VkPipeline ColourPipeline = VK_NULL_HANDLE;
    VkShaderModule ColourFS = VK_NULL_HANDLE;
    Level Lvl = Off;
    bool Ff = false;
    std::string Notice;
    int NoticeLeft = 0;
    std::string Tags;
    Numbers Last;
    bool HaveNumbers = false;
    // A dip shorter than a second is not shown (the user's decision of 11-17: a single lost
    // frame read as a slow game): a window below the full rate shows the full rate unless the
    // window before it was below too; from the second such window on the real BLIT and GAME
    // rates (and GAME's red) show, until a window is back at the full rate. Only the box: the
    // stats and the frame log keep the raw figures. BelowRun: windows below in a row
    int BelowRun = 0;
};

}

#endif // MELONDS_NANO_PERFOVERLAY_H
