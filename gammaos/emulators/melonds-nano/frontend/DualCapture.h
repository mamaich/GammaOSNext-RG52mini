/*
    Copyright 2026 GammaOS

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.
*/

// Display captures in a dual session (DualDs.h), the same bytes on every console.
//
// A display capture writes what a DS showed (or its 3D alone) into a VRAM bank, and the game
// can read those bytes back. Two consoles that run the same pair of DSes must get the same
// bytes there, whichever of them shows the DS: the shown DS draws through the Vulkan renderer
// (its captures on that console's GPU, at the panel's scale), the hidden one draws nothing.
// So both get their captures from one software path, the one melonDS's software renderer has,
// that depends on nothing but the emulated machine (the Vulkan renderer keeps its own captures
// for the picture; they never reach VRAM in a dual session).
//
// Done in full on every capture that path costs a whole software 3D scene a frame and DS
// (Diddy Kong Racing's title: 18 ms a scene, both DSes capture every frame), more than the
// four cores have. But a game seldom reads its captures back: Diddy Kong Racing shows them on
// the other screen and read them twice in 1800 frames. So a capture is taken in two parts:
//   - at the capture's lines, engine A's 2D layers are drawn in software as the hardware
//     draws them (cheap), with the 3D layer left out: the layers below it and those above it
//     are kept per line, with the window mask, the blending registers, the capture's control
//     register and its source B as they were at that line. Lines that do not take the 3D
//     are written to VRAM there and then, as melonDS's software renderer writes them;
//   - the 3D scene the frame shows is kept (its polygons, vertices, rendering registers and
//     texture memory, copied when melonDS's software renderer would have drawn it) and
//     drawn, and the kept lines finished and written to VRAM, only when something is about to
//     read those bytes: the CPU or a DMA (the GPU's capture block flags send every such access
//     here first, as for the Vulkan renderer's captures), a newer capture over other blocks
//     of the bank, a savestate, engine A or the 3D reading the bank as BG, OBJ or texture
//     memory, or a capture taking the bank as its source B.
// Every part depends only on the emulated machine, and drawing a kept scene gives the same
// bytes whenever it is done, so the result never depends on when (or on which console) it is
// finished. Each 256 byte piece of banks A to D remembers which kept line it is waiting for;
// a line overwritten by a later capture is dropped unfinished.
//
//
// A game that reads a capture back every frame (most often: each capture blends its 3D over the
// capture before, taken as its source B, as Pokemon Black 2 and White 2's title does) needs a
// whole software scene a frame and DS. Three things keep that affordable:
//   - a kept scene is drawn in bands of lines (SoftRenderer3D::PrepareBands / DrawBand /
//     FinishBand: the same bytes as line by line), by band workers (mn-cap3d, ordinary threads
//     on every core) and by the DS thread that needs it;
//   - when captures were read in frames one after the other, each new scene is drawn as soon as
//     it is kept (two at once a DS), so it is mostly done when its capture is read;
//   - in a session over the network each console sends the other the captures its shown DS
//     finished (a few KB each over the side link) and its hidden DS takes those instead of drawing
//     the scene itself (ShareLink in DualCapture.cpp): one scene a frame a console, not two.
// None of this changes a byte: a scene with shadow polygons is still drawn line by line, and
// lines that do not come from the other console in time are drawn here.
//
// MELONDS_DUALDS_CAPEAGER=1  every capture finished at the end of its frame (tests: the bytes
//                            must equal those of the eager software path, MELONDS_DUALDS_RENDER=eager)
// MELONDS_DUALCAP_ASYNC=0    kept scenes drawn line by line on the DS thread, as before the bands
// MELONDS_DUALCAP_WORKERS=<n>  band workers (default 3, 0..4)
// MELONDS_DUALCAP_SHARE=0    captures not shared with the other console
// (tests: MELONDS_DUALCAP_DUMP, MELONDS_DUALCAP_BENCH, MELONDS_DUALCAP_DUMPLINES, DualCapture.cpp)

#ifndef MELONDS_NANO_DUALCAPTURE_H
#define MELONDS_NANO_DUALCAPTURE_H

#include <memory>

#include "types.h"

namespace melonDS { class NDS; class Renderer; }

namespace MelonNano
{
namespace DualCapture
{

// The renderer of a DS in a dual session: the captures as above, the picture from shown (the
// Vulkan renderer of the DS this console shows) or from nobody (the hidden DS)
std::unique_ptr<melonDS::Renderer> Make(melonDS::NDS& nds, std::unique_ptr<melonDS::Renderer> shown);
// shown, as given to Make (nullptr for the hidden DS or another renderer)
melonDS::Renderer* Shown(melonDS::Renderer& r);

// melonDS's software renderer drawing only the frames with a capture, in full (3D included):
// the step-1 path, kept for comparisons (MELONDS_DUALDS_RENDER=eager)
std::unique_ptr<melonDS::Renderer> MakeEager(melonDS::NDS& nds);

// DualDs: the DS's frame number before each of its frames (a capture is named by the frame it
// was taken in, the same on both consoles)
void SetFrame(melonDS::Renderer& r, int frame);
// A session over the network: the captures the shown DS finishes go to the other console, and
// the hidden DS takes the other console's instead of drawing them (DualCapture.cpp ShareLink).
// StopShare before the renderers go.
void StartShare(melonDS::Renderer& shown, melonDS::Renderer& hidden, bool realTime);
void StopShare();
// main, between two runs in this process (DualStart.h), every renderer gone: the sharing
// stopped and the band workers ended (the next session starts them again)
void StartOver();
// captures of this DS finished with their 3D scene so far (DualStart.h NoteSession)
melonDS::u64 ScenesNeeded(melonDS::Renderer& r);

// the counts of one DS's renderer, for the log
void PrintCounts(melonDS::Renderer& r, const char* who);

}
}

#endif
