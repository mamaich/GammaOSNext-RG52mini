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

// The panels' colour matrices: GammaOS's display colour correction, which a program that
// scans out without SurfaceFlinger applies itself.
//
// The framework publishes one matrix for every screen (persist.gammaos.display.color_matrix:
// LiveDisplay, Night Light, reading mode) and the home one for each panel
// (persist.gammaos.display.screen_matrix.top and .bottom: Screen Calibration). nano-common's
// reader (common/src/NanoColorMatrix.h) gives each panel its product of the two; this file
// holds them for everything melonds-nano draws on a panel: the copy pass of the game's
// screens with and without an LCD effect, the overlay's boxes, the RetroAchievements
// cards, the in-game menu and every screen drawn with it.
//
// Which panel is which: the matrix belongs to the physical panel, never to the DS screen
// on it. GammaOS's top panel is the primary display, the panel
// persist.gammaos.nano.primary_display names by its place among the panels the kernel
// lists (the home draws its main screen there, and DrmScanout shows the DS top screen there
// until the screens are swapped): DrmScanout::PrimaryPanel(). That panel takes the top
// matrix and the other one the bottom matrix, wherever the DS screens are; a console
// with one panel takes the top matrix.
//
// How it is applied: in the fragment shaders that write the scanout image, never in a pass
// of its own. Each of them exists twice (shaders/PanelColour.glsl): as it always was, and
// with the matrix read from a small uniform block. While every matrix is the identity
// (no correction set, the default) nothing here is made and nothing is bound: the
// pipelines, the passes and the renderer's direct composition are the ones without this
// file. Once a matrix is not the identity the pipelines with the block are made (once a
// run, at that moment), the renderer composes into its own output or the canvas and the
// copy pass, which runs anyway then, applies the matrix as it writes the panels' pixels.
//
// The matrices live in one small buffer as a ring of versions, each panel's block reached
// by a dynamic offset: a change (Night Light fading in changes the matrix every frame for a
// while) is written into the next version and later frames name that one, so frames the GPU
// has not drawn yet keep theirs and nothing waits.

#ifndef MELONDS_NANO_PANELCOLOUR_H
#define MELONDS_NANO_PANELCOLOUR_H

#include <functional>

#include "VulkanSupport.h"

namespace MelonNano
{

class DrmScanout;

namespace PanelColour
{

// the device and the panels (VkPresent::Init()); nothing is made yet
void Init(melonDS::Vulkan::Context& ctx, const DrmScanout& drm);
// (once the GPU is done with everything)
void Shutdown(melonDS::Vulkan::Scheduler* sched);

// Looks at the properties: a serial read each while nothing changed, so it is asked every
// frame. True when a panel's matrix changed (also the first time). On the emulation thread
bool Poll(melonDS::Vulkan::Scheduler& sched);
// a matrix is not the identity and its uniform data is there
bool Active();
// the set with the uniform block, its layout, and the dynamic offset of panel i's matrix
// (the version in force: taken when a pass is put together, used when it is recorded)
VkDescriptorSetLayout SetLayout();
VkDescriptorSet Set();
melonDS::u32 Offset(int panel);
// panel i's own matrix is the identity (another panel's is not): what is drawn on it can
// keep the pipelines without the matrix, and their cost
bool Identity(int panel);
// what black comes out as on panel i (a matrix with an offset: a raised brightness), for the
// border around a screen; false while it stays black
bool Ground(int panel, float rgb[3]);

// ---- pipelines of other parts (the overlay's boxes) ----
// A part whose pipeline draws onto a panel through another one's pass says how its
// pipeline with the matrix is made: called once, the first time a matrix is in force
// while the pipeline is on screen, on the emulation thread, with the layout of the set to
// put at Variant::SetIndex. What it makes is its own to destroy, after Unregister()
struct Variant
{
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    melonDS::u32 SetIndex = 0;
};
using Maker = std::function<bool(VkDescriptorSetLayout colourSet, Variant& out)>;
void Register(VkPipeline plain, Maker make);
void Unregister(VkPipeline plain);
// the pipeline with the matrix for `plain` (nullptr: none, it is drawn as it is)
const Variant* VariantOf(VkPipeline plain);

}

}

#endif // MELONDS_NANO_PANELCOLOUR_H
