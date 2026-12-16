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

// Save state slots of the running game and their thumbnails.
//
// Slots 0-8 are the player's, slot 9 is written when the game is left from
// the menu or with a held Back. Each slot is <dir>/<rom base>_<slot>.mst and
// its picture <dir>/<rom base>_<slot>.png: both DS screens, the top one above
// the bottom one, at half the DS resolution (128 x 192 in all), for the slot
// preview the menu shows on the bottom screen.
//
// The picture comes from the frame the game stopped on: the frame loop runs
// that frame with the direct target off, so the renderer's output image
// (VKRenderer::GetOutput(), both screens at the render scale) holds it, and
// FrameGrab copies it into host memory with one transfer on the renderer's
// scheduler. Nothing of this runs while a game frame is being emulated.

#ifndef MELONDS_NANO_STATESLOTS_H
#define MELONDS_NANO_STATESLOTS_H

#include <stdint.h>
#include <time.h>

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "VulkanSupport.h"

namespace melonDS { class VKRenderer; class NDS; }

namespace MelonNano
{

constexpr int kStateSlots = 10;         // 0-8 the player's, 9 the autosave
constexpr int kAutosaveSlot = 9;
constexpr int kThumbW = 128, kThumbH = 96;  // one screen of a thumbnail

// RGBA8, rows top to bottom
struct Picture
{
    int W = 0, H = 0;
    std::vector<uint8_t> Rgba;
    bool Empty() const { return Rgba.empty(); }
};

// PNG (8 bit RGBA, or RGB/grey/palette when reading) through zlib
bool WritePng(const std::string& path, const Picture& pic);
bool ReadPng(const std::string& path, Picture& pic);
// both screens as binary PPMs (what shot=1 writes): <prefix>_top.ppm, <prefix>_bot.ppm
bool WritePpmPair(const std::string& prefix, const Picture& top, const Picture& bottom);

class StateSlots
{
public:
    ~StateSlots() { Flush(); }
    // dir: the savestates folder (made when missing), base: the ROM's name
    // without its extension
    void Init(const std::string& dir, const std::string& base);
    std::string StatePath(int slot) const;
    std::string ThumbPath(int slot) const;

    struct Info
    {
        bool Used = false;
        time_t When = 0;
        int Console = -1;   // the console the state is of: 0 DS, 1 DSi, -1 not known (DsiMode.h)
    };
    Info Get(int slot) const;
    // the slot's picture as stored (empty when there is none), read once and
    // kept until the slot is written again
    const Picture& Thumb(int slot);
    // a new picture for the slot: shown at once, its file written by the
    // background writer (the menu keeps its pace while the file lands)
    void PutThumb(int slot, const Picture& stacked);
    // both screens as PPMs (the shot hook), written the same way
    void PutShot(const std::string& prefix, Picture&& top, Picture&& bottom);
    // every file asked for is written (before the run ends)
    void Flush();
    // a file of the writer is in place (UserDirs::FixMedia in the user folder)
    std::function<void(const std::string&)> Landed;
    void Forget(int slot);

    const std::string& Dir() const { return Folder; }
    const std::string& Base() const { return Base_; }

private:
    struct Job
    {
        std::string Path;               // the PNG, or the PPM prefix
        bool Shot = false;
        Picture A, B;
    };
    void Queue(Job&& job);
    void WriterLoop();

    std::string Folder, Base_;
    Picture Cache[kStateSlots];
    bool Loaded[kStateSlots] {};
    std::mutex M;
    std::condition_variable Cv, IdleCv;
    std::deque<Job> Jobs;
    bool Writing = false, Quit = false;
    std::thread Writer;
};

// The copy of the renderer's output into host memory
class FrameGrab
{
public:
    // Records the copy of both screens of vk.GetOutput() and submits it. Only
    // between frames, with the 3D scene thread done with the scheduler (the
    // frame loop's pause calls VKRenderer::PreSavestate() first, as a save
    // does). False when the output does not hold a frame
    bool Start(melonDS::VKRenderer& vk);
    bool Pending() const { return Tick != 0 && !Done; }
    bool Started() const { return Tick != 0; }
    // the copy finished (block: wait for it)
    bool Finish(melonDS::VKRenderer& vk, bool block);
    // the screens at their full size (after Finish), and scaled down by an
    // area average to w x h each, stacked top over bottom
    bool Screens(Picture& top, Picture& bottom) const;
    bool Thumbnail(Picture& stacked, int w = kThumbW, int h = kThumbH) const;
    void Release(melonDS::VKRenderer& vk);

private:
    melonDS::Vulkan::Buffer Buf;
    uint64_t Tick = 0;
    bool Done = false;
    uint32_t W = 0, H = 0;
    std::vector<uint8_t> Pixels;    // both layers, tightly packed RGBA8
};

}

#endif // MELONDS_NANO_STATESLOTS_H
