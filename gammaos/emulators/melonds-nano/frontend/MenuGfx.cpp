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

// How the menu frame is made (see MenuGfx.h for the interface):
//
// The frozen picture: the renderer composes the frames shown with the menu
// into its own output (VkPresent::BeginFrame() gives it no scanout image),
// and every new one is copied into Frozen, a 2 layer image of the DS screens
// that nothing else writes. The copy happens once per composed frame, so a
// paused game costs nothing more after it.
//
// The glass: from the frozen top panel picture, two small passes make the
// pico menu's blur grid (one texel per cell of 18 units, 16 px at 640
// lines: nine points averaged per cell, then 1 2 1 smoothing twice across and
// down). The drawer's fragment shader samples that grid bilinearly at each
// pixel (the pico rebuilds it at a quarter of the resolution in software) and
// lays the tint, the mist, the lit edge and the shadow over it.
//
// The panels: one pass into the scanout image draws, per panel, the frozen DS
// screen (box filtered when the panel is smaller than the render) and the
// panel's draw list, all quads from one vertex stream with an index pattern,
// in batches by texture and clip. The menu frame is drawn at the panel's own
// size: where the planes scale a larger image down (the RG DS), it fills the
// panel sized rectangle at the top left of each part and the planes show that
// rectangle as it is, like a frame composed at a lower scale.

#include "MenuGfx.h"
#include "MenuLang.h"
#include "MenuPack.h"

#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/system_properties.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>

#include "DrmScanout.h"
#include "GPU_Vulkan.h"
#include "PanelColour.h"
#include "PipelineCacheFile.h"
#include "ScreenFx.h"
#include "StateSlots.h"

namespace MelonNano
{

using namespace melonDS;
using namespace melonDS::Vulkan;

static const u32 kMenuVS_spv[] =
#include "frontend_shaders/MenuVS.spv.inc"
;
static const u32 kMenuFS_spv[] =
#include "frontend_shaders/MenuFS.spv.inc"
;
static const u32 kMenuFullVS_spv[] =
#include "frontend_shaders/MenuFullVS.spv.inc"
;
static const u32 kMenuCellsFS_spv[] =
#include "frontend_shaders/MenuCellsFS.spv.inc"
;
static const u32 kMenuSmoothFS_spv[] =
#include "frontend_shaders/MenuSmoothFS.spv.inc"
;
static const u32 kMenuCopyFS_spv[] =
#include "frontend_shaders/MenuCopyFS.spv.inc"
;
// (the two shaders that write a panel's pixels, with the panel's colour matrix: shaders/PanelColour.glsl)
static const u32 kMenuColourFS_spv[] =
#include "frontend_shaders/MenuFS_Colour.spv.inc"
;
static const u32 kMenuCopyColourFS_spv[] =
#include "frontend_shaders/MenuCopyFS_Colour.spv.inc"
;

uint32_t MenuStyle::Recolour(uint32_t rgb, int colour)
{
    if (colour <= 0 || colour >= NumColours)
        return rgb;
    const int16_t* m = Colours[colour].M;
    const int c[3] = {(int)(rgb >> 16) & 255, (int)(rgb >> 8) & 255, (int)rgb & 255};
    uint32_t out = 0;
    for (int i = 0; i < 3; i++)
    {
        int v = (m[3 * i] * c[0] + m[3 * i + 1] * c[1] + m[3 * i + 2] * c[2]) >> 10;
        v = v < 0 ? 0 : v > 255 ? 255 : v;
        out = (out << 8) | (uint32_t)v;
    }
    return out;
}

using namespace MenuArt;

namespace
{

// the shader's kinds (MenuFS.glsl)
enum VtxKind : u32 { KSolid = 0, KMask = 1, KPicture = 2, KPill = 3, KDisc = 4, KRing = 5, KLine = 6, KGlass = 7, KPictureAlpha = 8 };

struct Vtx
{
    float X, Y, U, V;
    u32 Color;
    float P[4];
    u32 Kind;
};
static_assert(sizeof(Vtx) == 40, "vertex layout");

struct Push
{
    float Panel[4];
    float Glass[4];
    float Grid[4];
    float Stop[3][4];
    float Mist[4];
    float Accent[4];
};
static_assert(sizeof(Push) == 128, "push constants");

u32 Pack8(uint32_t rgb, float alpha)
{
    const float a = alpha < 0 ? 0 : alpha > 1 ? 1 : alpha;
    return ((rgb >> 16) & 255) | (((rgb >> 8) & 255) << 8) | ((rgb & 255) << 16) | ((u32)(a * 255.0f + 0.5f) << 24);
}

void SetRgb(float* out, uint32_t rgb)
{
    out[0] = (float)((rgb >> 16) & 255) / 255.0f;
    out[1] = (float)((rgb >> 8) & 255) / 255.0f;
    out[2] = (float)(rgb & 255) / 255.0f;
    out[3] = 1.0f;
}

// the pictures (slot thumbnails, and Bitmap()'s while they are drawn)
constexpr int kMaxImages = 48;
// the texture of the frozen game as the panels show it (Impl::FxShown), after the pictures
constexpr int kTexFxShown = 3 + kMaxImages;
// the atlas sampled bilinear (an icon at another size, IconScaled())
constexpr int kTexAtlasLinear = kTexFxShown + 1;
// the upper panel with the open drawer's glass over the frozen game (Impl::Rest)
constexpr int kTexRest = kTexAtlasLinear + 1;
// Bitmap()'s pictures kept uploaded while nothing else wants their room
constexpr int kMaxBitmaps = 36;
constexpr u32 kMaxQuads = 16384;        // per frame, both panels (u16 indices per batch)
constexpr float kCellUnits = 18.0f;     // the glass grid's cell (16 px at 640 lines)

}

// ---- MenuGfx ----

struct MenuGfx::Impl
{
    Context* Ctx = nullptr;
    DrmScanout* Drm = nullptr;
    bool Swapped = false;

    // per menu panel (0 top, 1 bottom)
    struct Panel
    {
        int Index = 0;              // DrmScanout panel
        int Layer = 0;              // the DS screen it shows (layer of the renderer's output)
        u32 W = 0, H = 0;           // the menu frame's size on it
        u32 Row = 0;                // where its part of the scanout image starts
        bool Turned = false;        // mounted upside down
        // a portrait panel mounted landscape (DrmPanel::QuarterTurn()): W x H is the
        // upright frame the player sees, PW x PH its part of the image as it scans;
        // Quarter is MenuVS's code for the turn (2, 3; 0: none)
        int Quarter = 0;
        u32 PW = 0, PH = 0;
        int PackHeight = 0;         // the pack it uses
        float PackPpu = 1;          // its pixels per unit
        int PackIdx = -1;
        float Boost = 1;            // MenuStyle::TextBoost()
        ListMetrics Met;
        VkRect2D Game {};           // the DS screen on it (px)
    } Panels[2];
    u32 SrcW = 0, SrcH = 0;
    float ScreenW[2] {}, ScreenH[2] {};     // SetScreenSize(), per DrmScanout panel
    int Fx = 0;     // the LCD effect on the frozen game (SetFx())
    float Shade = 1;    // its brightness (SetFrozenShade())
    std::string Dir;
    bool Loaded = false, LoadFailed = false;
    std::vector<Pack> Packs;

    // pipelines (made at the first opening, through a cache kept on disk)
    bool Built = false, BuildOk = false;
    std::string CachePath;
    VkDescriptorSetLayout SetLayout = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkShaderModule Mods[6] {};
    VkPipeline UiPipe = VK_NULL_HANDLE, CellsPipe = VK_NULL_HANDLE, SmoothPipe = VK_NULL_HANDLE;
    VkPipeline UiFxPipe = VK_NULL_HANDLE;
    // the shapes and the text (MenuFS without its pictures and glass), and the
    // panel's ground copied (MenuCopyFS): the frames' pixels, most of them, in
    // shaders with nothing else in them (UiPipe draws the same when they are missing)
    VkPipeline UiFlatPipe = VK_NULL_HANDLE, CopyPipe = VK_NULL_HANDLE;
    // one kind of quad each (MenuFS cFx 2, 3): the game's picture with no
    // effect (unblended: it is the first thing drawn where it lies) and the
    // glass, for the frames that draw them (the game running behind the menu,
    // the drawer sliding)
    VkPipeline PicPipe = VK_NULL_HANDLE, GlassPipe = VK_NULL_HANDLE;
    VkPipeline FxPicPipe = VK_NULL_HANDLE;      // the game with its LCD effect alone (MenuFS cFx 5)
    // the seven pipelines that draw a panel's frame, from these two fragment shaders:
    // Ui, UiFx, UiFlat, Glass, Pic, FxPic, Copy
    enum { kPanelPipes = 7 };
    void MakePanelPipes(VkShaderModule menuFS, VkShaderModule copyFS, VkPipelineLayout layout, VkPipelineCache cache,
                        VkPipeline* out);
    // The same seven with the panel's colour matrix (PanelColour.h), for the pass into the
    // scanout image only: the pictures the menu makes for itself (the rest pictures, the
    // glass, a capture) stay uncorrected, the matrix is applied once, where the panel's
    // pixels are written. Made the first time a frame is recorded with a matrix in force
    bool ColourTried = false;
    VkShaderModule ColourMods[2] {};
    VkPipelineLayout ColourLayout = VK_NULL_HANDLE;
    VkPipeline ColourPipes[kPanelPipes] {};
    bool MakeColourPipes();

    // GPU side
    VKRenderer* Vk = nullptr;
    bool GpuOk = false, GpuFailed = false;
    VkSampler Nearest = VK_NULL_HANDLE, Linear = VK_NULL_HANDLE;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    std::map<std::tuple<VkImageView, VkSampler, VkImageView>, VkDescriptorSet> Sets;
    static constexpr u32 kMaxSets = 96;
    // sets taken from the pool since it was last reset: an entry dropped from Sets
    // (a picture removed, a menu picture freed) keeps its set until the reset, so
    // this, not Sets.size(), says when the pool runs out. ResetSets() at the start
    // of a frame when fewer than a frame's worth are left
    u32 SetsMade = 0;
    static constexpr u32 kSetsAFrame = 24;
    void ResetSets();
    Image Atlas[2];                 // per pack in use (index = Panels' PackIdx order)
    int AtlasOfPack[8] {-1, -1, -1, -1, -1, -1, -1, -1};
    Buffer Indices;
    Image Frozen;
    bool FrozenValid = false;
    u64 FrozenSerial = 0;
    // The game runs on behind the menu (SetLive()): the panels and the glass
    // read the renderer's output itself, frame after frame (LivePic, while it
    // has Frozen's size), instead of a copy of it. The next frame composes into
    // the renderer's other output image, and anything that writes this one
    // again comes later in the same queue, after the barrier the scheduler puts
    // in front of it. Every frame then has a new picture: nothing is drawn
    // once for many frames (no FxShown, no rest pictures)
    bool Live = false;
    bool GameUnder = false;     // SetGameUnder(): the game is in the image already
    Image* LivePic = nullptr;
    Image& Pic() { return Live && LivePic ? *LivePic : Frozen; }
    // the frozen game as each panel shows it (with the LCD effect, or taken
    // to the panel's size as the copy pass does), drawn once (MakeFxShown())
    // for the menu frames to copy texel for pixel: a layer per panel, the
    // panel's size, upright. Without it every menu frame would filter the
    // renderer's output again for every pixel (four taps a pixel at 4x on a
    // 640x480 panel)
    Image FxShown;
    bool FxShownValid = false;
    int FxShownFx = 0;
    u64 FxShownSerial = 0;
    void MakeFxShown(VKRenderer& vk);
    // A panel's frame that begins as the frame before it did (the frozen game,
    // the lower panel's dim, the drawer's glass and header, a card's ground:
    // everything up to the first command that moved or draws a picture) has
    // that beginning drawn once into a picture of the panel (upright), and the
    // frames after copy it and draw only the rest of their list. A frame whose
    // beginning moves (the drawer sliding, a page fading in) draws it whole, as
    // before; once it stands, the next frame draws the picture again and uses
    // it. The commands are the list's own, so the picture is what the frame
    // would draw, pixel for pixel
    struct RestKey
    {
        u64 Frozen = 0;
        int Fx = -1, Shade = -1, CellPx = 0;
        bool Grid = false;
        u32 W = 0, H = 0;
        bool operator==(const RestKey& o) const
        {
            return Frozen == o.Frozen && Fx == o.Fx && Shade == o.Shade && CellPx == o.CellPx && Grid == o.Grid && W == o.W &&
                   H == o.H;
        }
    };
    // a list's commands as they were (texts by their words: their offsets differ list to list)
    struct CmdCopy
    {
        std::vector<MenuDrawList::Cmd> Cmds;
        std::string Strings;
    };
    struct RestPic
    {
        Image Img;
        bool Valid = false;
        RestKey Key;
        CmdCopy Held;           // the commands it holds, from the list's start
    };
    RestPic Rests[2];
    CmdCopy Prev[2];            // the last frame's lists
    size_t PrevSteady[2] = {0, 0};  // how much of the last frame's list was as the one before it
    RestKey RestKeyOf(int pi) const;
    Image Cells, Grid;
    int GridW = 0, GridH = 0, CellPx = 16, GridPw = 0;
    bool GridValid = false, GridDirty = false;

    struct Picture
    {
        bool Used = false;
        int W = 0, H = 0;
        std::vector<u8> Pixels;     // waiting for the upload
        Image Img;
        bool Uploaded = false;
    };
    Picture Pictures[kMaxImages];
    std::vector<Image> Retired;     // pictures removed: destroyed at the next frame

    // the lists' Bitmap() pictures, uploaded as pictures: by the address of
    // the picture (held here, so it stays the same picture), the frame it
    // was last drawn
    struct CachedBitmap
    {
        std::shared_ptr<const MelonNano::Picture> Pic;
        MenuImage Slot = NoImage;
        u64 Used = 0;
    };
    std::vector<CachedBitmap> Bitmaps;
    u64 FrameNo = 0;
    std::vector<int> BitmapSlot[2];     // per panel's list: Pics index -> picture slot (-1 none)

    // the packs are read by the first opening or the first CanvasList(), whichever thread
    std::mutex LoadMu;
    // captures
    std::string ShotPrefix;
    bool ShotRequested = false;
    u64 ShotTick = 0;
    Image ShotImg[2];
    Buffer ShotBuf;

    bool Find(const std::string& dir);
    bool Load();
    bool BuildPipelines();
    bool WaitBuilt();
    bool InitGpu(VKRenderer& vk);
    VkDescriptorSet SetFor(VkImageView v0, VkSampler s0, VkImageView v1);
    void RefreshFrozen(VKRenderer& vk);
    void MakeGrid(VKRenderer& vk);
    void UploadPictures(VKRenderer& vk);
    void FinishShot(VKRenderer& vk);

    // the vertices of a frame
    // which pipeline a quad needs: the whole MenuFS (pictures), its shapes and
    // text alone, the copy of a panel's ground, the game's picture alone (no
    // effect), the glass alone
    enum PipeKind : u8 { PipeFull = 0, PipeFlat = 1, PipeCopy = 2, PipePic = 3, PipeGlass = 4 };
    struct Batch
    {
        int Tex = -1;               // -1 none yet, 0..1 atlas, 2 frozen, 3+ picture
        VkRect2D Clip {};           // upright panel px
        u32 FirstQuad = 0, Quads = 0;
        u8 Pipe = PipeFlat;
    };
    struct PanelDraw
    {
        Push Pc {};
        std::vector<Batch> Batches;
    };
    std::vector<Vtx> Verts;
    // restLen: the list's first commands drawn in the panel's rest picture (Rests), 0 none
    void Build(int p, const MenuDrawList& list, PanelDraw& out, size_t restLen = 0);
    VkDescriptorSet SetOfTex(int tex, int panel);
};

bool MenuGfx::Impl::Find(const std::string& dir)
{
    // every pack in the folder
    DIR* d = opendir(dir.c_str());
    if (!d)
    {
        fprintf(stderr, "menu: no art folder %s\n", dir.c_str());
        return false;
    }
    std::vector<int> heights;
    while (dirent* e = readdir(d))
    {
        int h = 0;
        char tail[8] {};
        if (sscanf(e->d_name, "ui_%d.pac%1s", &h, tail) == 2 && !strcmp(tail, "k") && h > 0)
            heights.push_back(h);
    }
    closedir(d);
    std::sort(heights.begin(), heights.end());
    if (heights.empty())
    {
        fprintf(stderr, "menu: no ui_<height>.pack in %s\n", dir.c_str());
        return false;
    }
    // each panel: the pack made for its size (its pixels per unit), else
    // the nearest larger (scaled down), else the largest. A pack of h lines
    // was made for a landscape panel of that height, at its boost
    auto ppuOf = [](int h) { return (float)h / MenuStyle::DesignH * MenuStyle::TextBoost(h, h); };
    for (Panel& p : Panels)
    {
        const float want = p.Met.S;
        p.PackHeight = heights.back();
        for (int h : heights)
            if (fabsf(ppuOf(h) - want) < 1e-4f) { p.PackHeight = h; break; }
        if (fabsf(ppuOf(p.PackHeight) - want) >= 1e-4f)
            for (int h : heights)
                if (ppuOf(h) >= want) { p.PackHeight = h; break; }
        p.PackPpu = ppuOf(p.PackHeight);
    }
    Dir = dir;
    return true;
}

// the packs the panels use, read at the first opening (nothing of the art is
// in memory in a run that never opens the menu)
bool MenuGfx::Impl::Load()
{
    std::lock_guard<std::mutex> lk(LoadMu);
    if (Loaded || LoadFailed)
        return Loaded;
    LoadFailed = true;
    const auto t0 = std::chrono::steady_clock::now();
    for (Panel& p : Panels)
    {
        const int pick = p.PackHeight;
        int idx = -1;
        for (size_t i = 0; i < Packs.size(); i++)
            if (Packs[i].Height == pick) idx = (int)i;
        if (idx < 0)
        {
            Pack pk;
            char path[512];
            snprintf(path, sizeof(path), "%s/ui_%d.pack", Dir.c_str(), pick);
            if (!pk.Load(path))
                return false;
            // the glyphs the language's words need beyond the pack's own (MenuLang.h)
            if (MenuLang::Code() != "en")
            {
                snprintf(path, sizeof(path), "%s/lang/ui_%d.%s.pack", Dir.c_str(), pick, MenuLang::Code().c_str());
                pk.AddLanguage(path);
            }
            Packs.push_back(std::move(pk));
            idx = (int)Packs.size() - 1;
        }
        p.PackIdx = idx;
    }
    UpperTurkish = MenuLang::TurkishCaps();
    for (Panel& p : Panels)
    {
        p.Met.P = &Packs[p.PackIdx];
        // (Met.S was set by Init(): the panel's pixels per unit, boost included)
        p.Met.K = fabsf(p.Met.S - p.PackPpu) < 1e-4f ? 1.0f : p.Met.S / p.PackPpu;
    }
    Loaded = true;
    LoadFailed = false;
    fprintf(stderr, "menu: the art read in %.1f ms (language %s)\n",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), MenuLang::Code().c_str());
    return true;
}

// The pipelines are made at the first opening, on the emulation thread
// while the game is held: nothing of the menu runs next to a game that never
// opens it (a compile on another thread would take CPU and driver time
// beside the first seconds of the game). The first opening's frame is late
// by the compile, once per run
bool MenuGfx::Impl::WaitBuilt()
{
    if (!Built)
    {
        const auto t0 = std::chrono::steady_clock::now();
        BuildOk = BuildPipelines();
        Built = true;
        fprintf(stderr, "menu: pipelines %s in %.1f ms\n", BuildOk ? "made" : "FAILED",
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    return BuildOk;
}

bool MenuGfx::Impl::BuildPipelines()
{
    VkDevice dev = Ctx->Device;
    VkDescriptorSetLayoutBinding b[2] {};
    for (int i = 0; i < 2; i++)
    {
        b[i].binding = (u32)i;
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dl {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 2;
    dl.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev, &dl, nullptr, &SetLayout) != VK_SUCCESS)
        return false;
    VkPushConstantRange range {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &SetLayout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(dev, &pl, nullptr, &Layout) != VK_SUCCESS)
        return false;

    Mods[0] = CreateShaderModule(*Ctx, ShaderBlob {kMenuVS_spv, sizeof(kMenuVS_spv)});
    Mods[1] = CreateShaderModule(*Ctx, ShaderBlob {kMenuFS_spv, sizeof(kMenuFS_spv)});
    Mods[2] = CreateShaderModule(*Ctx, ShaderBlob {kMenuFullVS_spv, sizeof(kMenuFullVS_spv)});
    Mods[3] = CreateShaderModule(*Ctx, ShaderBlob {kMenuCellsFS_spv, sizeof(kMenuCellsFS_spv)});
    Mods[4] = CreateShaderModule(*Ctx, ShaderBlob {kMenuSmoothFS_spv, sizeof(kMenuSmoothFS_spv)});
    Mods[5] = CreateShaderModule(*Ctx, ShaderBlob {kMenuCopyFS_spv, sizeof(kMenuCopyFS_spv)});
    for (VkShaderModule m : Mods)
        if (!m)
            return false;

    // the cache of the last run (the driver ignores data that is not its own)
    VkPipelineCache cache = VK_NULL_HANDLE;
    std::vector<u8> cached;
    if (!CachePath.empty())
    {
        if (FILE* f = fopen(CachePath.c_str(), "rb"))
        {
            fseek(f, 0, SEEK_END);
            const long len = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (len > 0 && len < (16 << 20))
            {
                cached.resize((size_t)len);
                if (fread(cached.data(), 1, cached.size(), f) != cached.size())
                    cached.clear();
            }
            fclose(f);
        }
        VkPipelineCacheCreateInfo ci {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        ci.initialDataSize = cached.size();
        ci.pInitialData = cached.empty() ? nullptr : cached.data();
        if (vkCreatePipelineCache(dev, &ci, nullptr, &cache) != VK_SUCCESS)
            cache = VK_NULL_HANDLE;
    }
    {
        VkPipeline made[kPanelPipes] {};
        MakePanelPipes(Mods[1], Mods[5], Layout, cache, made);
        UiPipe = made[0];
        UiFxPipe = made[1];
        UiFlatPipe = made[2];
        GlassPipe = made[3];
        PicPipe = made[4];
        FxPicPipe = made[5];
        CopyPipe = made[6];
    }

    PipelineDesc gd;
    gd.VS = Mods[2];
    gd.FS = Mods[3];
    gd.Layout = Layout;
    gd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
    gd.Blend = {BlendState {}};
    CellsPipe = CreateGraphicsPipeline(*Ctx, cache, gd);
    gd.FS = Mods[4];
    SmoothPipe = CreateGraphicsPipeline(*Ctx, cache, gd);
    if (cache)
    {
        // kept for the next run when it holds anything else than was read (written whole, then
        // renamed). By content, not size: a new driver refuses the old data, and the same
        // pipelines made again are the same size, so the stale file stayed and each first
        // opening of the menu compiled for about a second (PipelineCacheFile.h)
        size_t size = 0;
        if (vkGetPipelineCacheData(dev, cache, &size, nullptr) == VK_SUCCESS && size)
        {
            std::vector<u8> data(size);
            if (vkGetPipelineCacheData(dev, cache, &size, data.data()) == VK_SUCCESS && (data.resize(size), data != cached))
            {
                const std::string tmp = CachePath + ".part";
                FILE* f = fopen(tmp.c_str(), "wb");
                bool ok = f && fwrite(data.data(), 1, size, f) == size;
                if (f)
                    ok = (fclose(f) == 0) && ok;
                if (ok && rename(tmp.c_str(), CachePath.c_str()) == 0)
                    fprintf(stderr, "menu: pipeline cache saved (%zu bytes)\n", size);
                else
                    unlink(tmp.c_str());
            }
        }
        vkDestroyPipelineCache(dev, cache, nullptr);
    }
    if (!UiPipe || !CellsPipe || !SmoothPipe)
    {
        fprintf(stderr, "menu: pipeline creation failed\n");
        return false;
    }
    return true;
}

void MenuGfx::Impl::MakePanelPipes(VkShaderModule menuFS, VkShaderModule copyFS, VkPipelineLayout layout,
                                   VkPipelineCache cache, VkPipeline* out)
{
    PipelineDesc pd;
    pd.VS = Mods[0];
    pd.FS = menuFS;
    pd.Layout = layout;
    pd.VertexStride = sizeof(Vtx);
    pd.Attrs = {
        {0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vtx, X)},
        {1, VK_FORMAT_R32G32_SFLOAT, offsetof(Vtx, U)},
        {2, VK_FORMAT_R8G8B8A8_UNORM, offsetof(Vtx, Color)},
        {3, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vtx, P)},
        {4, VK_FORMAT_R32_UINT, offsetof(Vtx, Kind)},
    };
    pd.ColorFormats = {VK_FORMAT_R8G8B8A8_UNORM};
    BlendState bl;
    bl.Enable = true;
    bl.SrcColor = VK_BLEND_FACTOR_SRC_ALPHA;
    bl.DstColor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    bl.SrcAlpha = VK_BLEND_FACTOR_ZERO;
    bl.DstAlpha = VK_BLEND_FACTOR_ONE;
    bl.WriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    pd.Blend = {bl};
    out[0] = CreateGraphicsPipeline(*Ctx, cache, pd);
    // the frozen game with an LCD effect (MenuFS cFx 1), its batches only
    pd.FSSpec = {1};
    out[1] = CreateGraphicsPipeline(*Ctx, cache, pd);
    // the shapes and the text (MenuFS cFlat 1)
    pd.FSSpec = {0, 1};
    out[2] = CreateGraphicsPipeline(*Ctx, cache, pd);
    // the glass alone (MenuFS cFx 3), blended as the menu's quads are; the game's
    // picture alone (cFx 2), written without blending: the same values, alpha 1
    // as the clear left it (it is opaque and the first thing drawn where it lies)
    pd.FSSpec = {3};
    out[3] = CreateGraphicsPipeline(*Ctx, cache, pd);
    pd.FSSpec = {2};
    {
        BlendState pb;
        pb.WriteMask = bl.WriteMask;
        pd.Blend = {pb};
    }
    out[4] = CreateGraphicsPipeline(*Ctx, cache, pd);
    // the game's picture with its LCD effect (cFx 5), written the same way
    pd.FSSpec = {5};
    out[5] = CreateGraphicsPipeline(*Ctx, cache, pd);
    pd.Blend = {bl};
    // a panel's ground, texel for pixel over what is there (the same colour
    // channels written, nothing blended: it covers its rectangle)
    pd.FSSpec = {};
    pd.FS = copyFS;
    BlendState cb;
    cb.WriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    pd.Blend = {cb};
    out[6] = CreateGraphicsPipeline(*Ctx, cache, pd);
}

bool MenuGfx::Impl::MakeColourPipes()
{
    if (ColourTried)
        return ColourPipes[0] != VK_NULL_HANDLE;
    ColourTried = true;
    if (!PanelColour::SetLayout() || !SetLayout)
        return false;
    const auto t0 = std::chrono::steady_clock::now();
    VkDevice dev = Ctx->Device;
    // (a cache file of their own, next to the menu's)
    PipelineCacheFile cacheFile;
    const VkPipelineCache cache = cacheFile.Open(dev, CachePath.empty() ? CachePath : CachePath + ".colour");
    // the menu's layout with the matrix's set after its own
    const VkDescriptorSetLayout sets[2] = {SetLayout, PanelColour::SetLayout()};
    VkPushConstantRange range {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 2;
    pl.pSetLayouts = sets;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &range;
    bool ok = vkCreatePipelineLayout(dev, &pl, nullptr, &ColourLayout) == VK_SUCCESS;
    if (ok)
    {
        ColourMods[0] = CreateShaderModule(*Ctx, ShaderBlob {kMenuColourFS_spv, sizeof(kMenuColourFS_spv)});
        ColourMods[1] = CreateShaderModule(*Ctx, ShaderBlob {kMenuCopyColourFS_spv, sizeof(kMenuCopyColourFS_spv)});
        ok = ColourMods[0] && ColourMods[1];
    }
    if (ok)
    {
        MakePanelPipes(ColourMods[0], ColourMods[1], ColourLayout, cache, ColourPipes);
        for (VkPipeline p : ColourPipes)
            ok = ok && p;
    }
    if (!ok)
    {
        // (all or nothing: one layout for the whole pass)
        for (VkPipeline& p : ColourPipes)
        {
            if (p)
                vkDestroyPipeline(dev, p, nullptr);
            p = VK_NULL_HANDLE;
        }
        fprintf(stderr, "menu: the pipelines with the panels' colour matrices could not be made, the menu stays uncorrected\n");
        return false;
    }
    fprintf(stderr, "menu: pipelines with the panels' colour matrices made in %.1f ms\n",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return true;
}

bool MenuGfx::Impl::InitGpu(VKRenderer& vk)
{
    if (GpuOk || GpuFailed)
        return GpuOk;
    GpuFailed = true;
    // (the pipelines may still be in the making: they are waited for where
    // they are first used, so a Prepare() at startup never waits for them)
    Vk = &vk;
    Scheduler& sched = vk.GetScheduler();
    VkDevice dev = Ctx->Device;

    VkSamplerCreateInfo sci {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    if (vkCreateSampler(dev, &sci, nullptr, &Nearest) != VK_SUCCESS)
        return false;
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    if (vkCreateSampler(dev, &sci, nullptr, &Linear) != VK_SUCCESS)
        return false;

    VkDescriptorPoolSize ps {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxSets * 2};
    VkDescriptorPoolCreateInfo dp {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = kMaxSets;
    dp.poolSizeCount = 1;
    dp.pPoolSizes = &ps;
    if (vkCreateDescriptorPool(dev, &dp, nullptr, &Pool) != VK_SUCCESS)
        return false;

    // the quads' index pattern (vertex offsets pick the batch's quads)
    if (!sched.CreateBuffer(Indices, (VkDeviceSize)kMaxQuads * 6 * sizeof(u16), VK_BUFFER_USAGE_INDEX_BUFFER_BIT, true))
        return false;
    {
        u16* idx = (u16*)Indices.Map;
        for (u32 q = 0; q < kMaxQuads; q++)
        {
            const u16 v = (u16)(q * 4);
            u16* o = idx + q * 6;
            o[0] = v; o[1] = (u16)(v + 1); o[2] = (u16)(v + 2);
            o[3] = (u16)(v + 2); o[4] = (u16)(v + 1); o[5] = (u16)(v + 3);
        }
    }

    // the atlases of the packs in use
    for (int pi = 0; pi < (int)Packs.size() && pi < 2; pi++)
    {
        const Pack& pk = Packs[pi];
        ImageDesc d;
        d.Format = VK_FORMAT_R8_UNORM;
        d.Width = pk.AtlasW;
        d.Height = pk.AtlasH;
        d.Layers = 1;
        d.Array = true;
        d.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(Atlas[pi], d))
            return false;
        sched.Upload(Atlas[pi], 0, 0, 0, pk.AtlasW, pk.AtlasH, pk.Atlas.data(), 1);
        sched.UseSampled(Atlas[pi]);
        AtlasOfPack[pi] = pi;
    }

    // the glass grid for the top panel's drawer
    {
        const Panel& t = Panels[0];
        // (the drawer as Units().DrawerW() gives it; the cells stay 1/40 of
        // the height, the pico's blur, whatever the text boost)
        const float uw = (float)t.W / t.Met.S;
        GridPw = Rnd(MenuStyle::DrawerW(uw * t.Boost) * t.Met.S);
        CellPx = std::max(4, Rnd(kCellUnits * (float)t.H / MenuStyle::DesignH));
        GridW = std::max(1, (GridPw + CellPx - 1) / CellPx);
        GridH = std::max(1, ((int)t.H + CellPx - 1) / CellPx);
        ImageDesc d;
        d.Format = VK_FORMAT_R8G8B8A8_UNORM;
        d.Width = (u32)GridW;
        d.Height = (u32)GridH;
        d.Layers = 1;
        d.Usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (!sched.CreateImage(Cells, d) || !sched.CreateImage(Grid, d))
            return false;
        // black until a picture is frozen
        for (Image* img : {&Cells, &Grid})
        {
            PassDesc pass;
            pass.Name = "menu-grid-clear";
            pass.Color[0] = img;
            pass.NumColor = 1;
            pass.Area = {{0, 0}, {(u32)GridW, (u32)GridH}};
            pass.Clear = true;
            pass.ClearValue[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
            sched.BeginPass(pass);
            sched.EndPass();
            sched.UseSampled(*img);
        }
    }
    GpuOk = true;
    GpuFailed = false;
    fprintf(stderr, "menu: ready (glass grid %dx%d cells of %d px)\n", GridW, GridH, CellPx);
    return true;
}

void MenuGfx::Impl::ResetSets()
{
    Vk->GetScheduler().WaitIdle();
    vkResetDescriptorPool(Ctx->Device, Pool, 0);
    Sets.clear();
    SetsMade = 0;
}

VkDescriptorSet MenuGfx::Impl::SetFor(VkImageView v0, VkSampler s0, VkImageView v1)
{
    auto key = std::make_tuple(v0, s0, v1);
    auto it = Sets.find(key);
    if (it != Sets.end())
        return it->second;
    if (SetsMade >= kMaxSets)
    {
        // (pictures came and went): start the pool over once the GPU is done with it
        // (RecordFrame does it first, before a frame records any set)
        ResetSets();
    }
    VkDescriptorSetAllocateInfo ai {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = Pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &SetLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(Ctx->Device, &ai, &set) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    SetsMade++;
    VkDescriptorImageInfo ii[2] = {{s0, v0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                   {Linear, v1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkWriteDescriptorSet w[2] {};
    for (int i = 0; i < 2; i++)
    {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = set;
        w[i].dstBinding = (u32)i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = &ii[i];
    }
    vkUpdateDescriptorSets(Ctx->Device, 2, w, 0, nullptr);
    Sets[key] = set;
    return set;
}

VkDescriptorSet MenuGfx::Impl::SetOfTex(int tex, int panel)
{
    const Panel& p = Panels[panel];
    if (tex == 2 && FrozenValid)
        return SetFor(Pic().View, Linear, Grid.View);
    if (tex == kTexFxShown && FxShownValid)
        return SetFor(FxShown.View, Nearest, Grid.View);
    if (tex == kTexRest && Rests[panel].Valid)
        return SetFor(Rests[panel].Img.View, Nearest, Grid.View);
    if (tex >= 3 && tex - 3 < kMaxImages && Pictures[tex - 3].Uploaded)
        return SetFor(Pictures[tex - 3].Img.View, Linear, Grid.View);
    // the atlas (also for batches with no texture)
    const int ai = AtlasOfPack[p.PackIdx] >= 0 ? AtlasOfPack[p.PackIdx] : 0;
    if (tex == kTexAtlasLinear)
        return SetFor(Atlas[ai].View, Linear, Grid.View);
    return SetFor(Atlas[ai].View, p.Met.K == 1.0f ? Nearest : Linear, Grid.View);
}

void MenuGfx::Impl::MakeFxShown(VKRenderer& vk)
{
    // (an effect without its pipeline: the frames draw the frozen game themselves)
    if (!FrozenValid || !UiPipe || (Fx && !UiFxPipe))
        return;
    // (a picture drawn once for many menu frames: with the game running each
    // frame is new, and the panels' pass draws it itself, one pass less)
    if (Live)
    {
        FxShownValid = false;
        return;
    }
    if (FxShownValid && FxShownFx == Fx && FxShownSerial == FrozenSerial)
        return;
    FxShownValid = false;
    Scheduler& sched = vk.GetScheduler();
    const u32 W = std::max(Panels[0].W, Panels[1].W), H = std::max(Panels[0].H, Panels[1].H);
    if (FxShown && (FxShown.Width != W || FxShown.Height != H))
    {
        sched.DestroyImage(FxShown);
        FxShown = Image {};
    }
    if (!FxShown)
    {
        ImageDesc d;
        d.Format = VK_FORMAT_R8G8B8A8_UNORM;
        d.Width = W;
        d.Height = H;
        d.Layers = 2;
        d.Array = true;
        d.LayerViews = true;
        d.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(FxShown, d))
        {
            // (the menu frames draw the effect themselves then)
            FxShown = Image {};
            return;
        }
    }
    // each panel's frozen screen as Build() draws it, upright from 0 (MenuFS
    // takes the panel's own pixel from the turned flag): with the effect, or
    // without one the frame's own filter (shown larger by a factor that is not
    // whole: nearest as the copy pass draws it, VkPresent::NoneNearest)
    static const bool nearestUp = !(getenv("MELONDS_NANO_ONEX_NEAREST") && getenv("MELONDS_NANO_ONEX_NEAREST")[0] == '0');
    Vtx v[8];
    for (int k = 0; k < 2; k++)
    {
        const Panel& p = Panels[k];
        const float x0 = (float)p.Game.offset.x, y0 = (float)p.Game.offset.y;
        const float w = (float)p.Game.extent.width, h = (float)p.Game.extent.height;
        const u32 fx = ScreenFx::Code(Fx, ScreenFx::Cell(w, h));
        const bool up = (w > (float)Frozen.Width || h > (float)Frozen.Height) &&
                        ((u32)(w + 0.5f) % Frozen.Width != 0 || (u32)(h + 0.5f) % Frozen.Height != 0);
        const float code = fx ? (float)(fx | (p.Turned ? ScreenFx::kCodeTurned : 0u)) : (!Fx && up && nearestUp ? -1.0f : 0.0f);
        const float prm[4] = {(float)p.Layer, (float)Frozen.Width / w, (float)Frozen.Height / h, code};
        const float xs[4] = {x0, x0 + w, x0, x0 + w}, ys[4] = {y0, y0, y0 + h, y0 + h};
        const float fw = (float)Frozen.Width, fh = (float)Frozen.Height;
        const float us[4] = {0, fw, 0, fw}, vs[4] = {0, 0, fh, fh};
        for (int i = 0; i < 4; i++)
            v[k * 4 + i] = Vtx {xs[i], ys[i], us[i], vs[i], 0xFFFFFFFFu, {prm[0], prm[1], prm[2], prm[3]}, KPicture};
    }
    StreamAlloc s = sched.Stream(sizeof(v), 64);
    memcpy(s.Ptr, v, sizeof(v));
    const VkDescriptorSet set = SetFor(Frozen.View, Linear, Grid.View);
    for (int k = 0; k < 2 && set; k++)
    {
        const Panel& p = Panels[k];
        sched.EndPass();
        sched.UseSampled(Frozen);
        sched.UseSampled(Grid);
        PassDesc pass;
        pass.Name = "menu-fx";
        pass.Color[0] = &FxShown;
        pass.ColorLayer[0] = (u32)k;
        pass.NumColor = 1;
        pass.Area = {{0, 0}, {p.W, p.H}};
        pass.Clear = true;
        pass.ClearValue[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        sched.BeginPass(pass);
        Recorder& r = sched.Rec();
        Push pc {};
        pc.Panel[0] = (float)p.W;
        pc.Panel[1] = (float)p.H;
        pc.Grid[3] = -1.0f;     // (drawn upright from 0)
        VkViewport vp {0, 0, (float)p.W, (float)p.H, 0, 1};
        VkRect2D sc = p.Game;
        const VkBuffer vb = sched.StreamBuffer();
        const VkDeviceSize vo = s.Offset;
        r.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, Fx ? UiFxPipe : UiPipe);
        r.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, Layout, 0, 1, &set, 0, nullptr);
        r.BindVertexBuffers(0, 1, &vb, &vo);
        r.BindIndexBuffer(Indices.Buf, 0, VK_INDEX_TYPE_UINT16);
        r.SetViewport(0, 1, &vp);
        r.SetScissor(0, 1, &sc);
        r.PushConstants(Layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        r.DrawIndexed(6, 1, (u32)(k * 6), 0, 0);
        sched.EndPass();
    }
    sched.UseSampled(FxShown);
    FxShownValid = set != VK_NULL_HANDLE;
    FxShownFx = Fx;
    FxShownSerial = FrozenSerial;
}

void MenuGfx::Impl::RefreshFrozen(VKRenderer& vk)
{
    Image& out = vk.GetOutput();
    if (!out || !vk.OutputValid() || (FrozenValid && out.Serial == FrozenSerial))
        return;
    if (Live && Frozen && Frozen.Width == out.Width && Frozen.Height == out.Height && Frozen.Layers == out.Layers)
    {
        // (the game runs: the output is read where it is, no copy)
        LivePic = &out;
        FrozenSerial = out.Serial;
        FrozenValid = true;
        GridDirty = true;
        return;
    }
    LivePic = nullptr;
    Scheduler& sched = vk.GetScheduler();
    if (Frozen && (Frozen.Width != out.Width || Frozen.Height != out.Height || Frozen.Layers != out.Layers))
    {
        // (a new render scale): the sets that name the old picture go, once the GPU is done with them
        sched.WaitIdle();
        sched.DestroyImage(Frozen);
        Frozen = Image {};
        ResetSets();
    }
    if (!Frozen)
    {
        ImageDesc d;
        d.Format = VK_FORMAT_R8G8B8A8_UNORM;
        d.Width = out.Width;
        d.Height = out.Height;
        d.Layers = out.Layers;
        d.Array = true;
        d.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(Frozen, d))
        {
            Frozen = Image {};
            return;
        }
    }
    sched.EndPass();
    sched.UseTransferSrc(out);
    sched.UseTransferDst(Frozen);
    sched.FlushBarriers();
    VkImageCopy r {};
    r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, out.Layers};
    r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, out.Layers};
    r.extent = {out.Width, out.Height, 1};
    sched.ProfileCopy("menu-frozen-copy", false);
    sched.Rec().CopyImage(out.Img, out.Layout, Frozen.Img, Frozen.Layout, 1, &r);
    sched.ProfileCopy("menu-frozen-copy", true);
    // (the renderer's output stays as GetOutput() promises it)
    sched.UseSampled(out);
    sched.UseSampled(Frozen);
    FrozenSerial = out.Serial;
    FrozenValid = true;
    GridDirty = true;
}

void MenuGfx::Impl::MakeGrid(VKRenderer& vk)
{
    if (!GridDirty || !FrozenValid)
        return;
    GridDirty = false;
    Scheduler& sched = vk.GetScheduler();
    const Panel& t = Panels[0];
    struct CellPush
    {
        s32 Game[4];
        s32 Cell[4];
        s32 Pad[24];
    } cp {};
    cp.Game[0] = t.Game.offset.x;
    cp.Game[1] = t.Game.offset.y;
    cp.Game[2] = (s32)t.Game.extent.width;
    cp.Game[3] = (s32)t.Game.extent.height;
    cp.Cell[0] = CellPx;
    cp.Cell[1] = t.Layer;
    cp.Cell[2] = (s32)Pic().Width;
    cp.Cell[3] = (s32)Pic().Height;
    static_assert(sizeof(CellPush) == sizeof(Push), "one push range");
    VkViewport vp {0, 0, (float)GridW, (float)GridH, 0, 1};
    VkRect2D sc {{0, 0}, {(u32)GridW, (u32)GridH}};

    sched.UseSampled(Pic());
    PassDesc pass;
    pass.Name = "menu-cells";
    pass.Color[0] = &Cells;
    pass.NumColor = 1;
    pass.Area = sc;
    pass.LoadDiscard = true;
    sched.BeginPass(pass);
    {
        Recorder& r = sched.Rec();
        VkDescriptorSet set = SetFor(Pic().View, Nearest, Grid.View);
        r.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, CellsPipe);
        r.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, Layout, 0, 1, &set, 0, nullptr);
        r.SetViewport(0, 1, &vp);
        r.SetScissor(0, 1, &sc);
        r.PushConstants(Layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(cp), &cp);
        r.Draw(3, 1, 0, 0);
    }
    sched.EndPass();
    sched.UseSampled(Cells);
    pass.Name = "menu-smooth";
    pass.Color[0] = &Grid;
    sched.BeginPass(pass);
    {
        Recorder& r = sched.Rec();
        CellPush sp {};
        sp.Game[0] = GridW;
        sp.Game[1] = GridH;
        const int ai = AtlasOfPack[t.PackIdx] >= 0 ? AtlasOfPack[t.PackIdx] : 0;
        VkDescriptorSet set = SetFor(Atlas[ai].View, Nearest, Cells.View);
        r.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, SmoothPipe);
        r.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, Layout, 0, 1, &set, 0, nullptr);
        r.SetViewport(0, 1, &vp);
        r.SetScissor(0, 1, &sc);
        r.PushConstants(Layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(sp), &sp);
        r.Draw(3, 1, 0, 0);
    }
    sched.EndPass();
    sched.UseSampled(Grid);
    GridValid = true;
}

void MenuGfx::Impl::UploadPictures(VKRenderer& vk)
{
    Scheduler& sched = vk.GetScheduler();
    for (Image& img : Retired)
        sched.DestroyImage(img);
    Retired.clear();
    for (Picture& p : Pictures)
    {
        if (!p.Used || p.Uploaded || p.Pixels.empty())
            continue;
        ImageDesc d;
        d.Format = VK_FORMAT_R8G8B8A8_UNORM;
        d.Width = (u32)p.W;
        d.Height = (u32)p.H;
        d.Layers = 1;
        d.Array = true;
        d.Usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!sched.CreateImage(p.Img, d))
        {
            p.Used = false;
            continue;
        }
        sched.Upload(p.Img, 0, 0, 0, (u32)p.W, (u32)p.H, p.Pixels.data(), 4);
        sched.UseSampled(p.Img);
        p.Pixels.clear();
        p.Pixels.shrink_to_fit();
        p.Uploaded = true;
    }
}

// one panel's list into quads (upright panel px) and batches
MenuGfx::Impl::RestKey MenuGfx::Impl::RestKeyOf(int pi) const
{
    RestKey k;
    k.Frozen = FrozenValid ? FrozenSerial : 0;
    k.Fx = FxShownValid && FxShownFx == Fx ? Fx : -2;
    k.Shade = (int)std::clamp((int)(Shade * 255.0f + 0.5f), 0, 255);
    k.CellPx = CellPx;
    k.Grid = GridValid;
    k.W = Panels[pi].W;
    k.H = Panels[pi].H;
    return k;
}

void MenuGfx::Impl::Build(int pi, const MenuDrawList& list, PanelDraw& out, size_t restLen)
{
    const Panel& p = Panels[pi];
    const ListMetrics& m = p.Met;
    const float S = m.S;
    const int pw = (int)p.W, ph = (int)p.H;
    out.Batches.clear();
    out.Pc = Push {};
    out.Pc.Panel[0] = (float)p.W;
    out.Pc.Panel[1] = (float)p.H;
    out.Pc.Panel[2] = p.Turned ? 1.0f : (float)p.Quarter;
    out.Pc.Panel[3] = GridValid ? 1.0f : 0.0f;
    // the row of the panel's part of the image: the LCD effect's panel pixels (MenuFS)
    out.Pc.Grid[3] = (float)p.Row;

    VkRect2D clip {{0, 0}, {p.W, p.H}};
    int ox = 0;     // Translate(), px
    // ClipFade(): the box's left and right edge (px) and the fade widths (px)
    bool fadeOn = false;
    float fadeX0 = 0, fadeX1 = 0, fadeL = 0, fadeR = 0;
    auto U = [&](float v) { return Rnd(v * S); };
    auto quadsLeft = [&]() { return Verts.size() / 4 < kMaxQuads; };
    auto batchFor = [&](int tex, u8 pipe = PipeFlat) -> Batch&
    {
        if (out.Batches.empty())
            out.Batches.push_back(Batch {tex, clip, (u32)(Verts.size() / 4), 0, pipe});
        Batch* b = &out.Batches.back();
        const bool sameClip = b->Clip.offset.x == clip.offset.x && b->Clip.offset.y == clip.offset.y &&
                              b->Clip.extent.width == clip.extent.width && b->Clip.extent.height == clip.extent.height;
        if (!sameClip || (tex >= 0 && b->Tex >= 0 && b->Tex != tex) || b->Quads >= 16383 || (b->Quads && b->Pipe != pipe))
        {
            out.Batches.push_back(Batch {tex, clip, (u32)(Verts.size() / 4), 0, pipe});
            b = &out.Batches.back();
        }
        if (b->Tex < 0)
            b->Tex = tex;
        b->Pipe = pipe;
        return *b;
    };
    // a quad: corners (x0, y0) .. (x1, y1) px, uv corners, per side colours
    auto quad = [&](int tex, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
                    u32 colL, u32 colR, const float* prm, u32 kind)
    {
        if (!quadsLeft() || x1 <= x0 || y1 <= y0)
            return;
        // (a ground copied texel for pixel takes a batch of its own; a picture or
        // the glass the whole shader; everything else the shapes and text alone)
        // (the game's picture at its own size, no effect: copied texel for pixel as well)
        const bool oneToOne = kind == KPicture && tex == 2 && !Fx && prm && prm[1] == 1.0f && prm[2] == 1.0f && prm[3] == 0.0f;
        const u8 pipe = (kind == KPicture && (tex == kTexFxShown || tex == kTexRest)) || oneToOne ? PipeCopy
                      : (kind == KPicture && tex == 2) ? PipePic
                      : kind == KGlass ? PipeGlass
                      : (kind == KPicture || kind == KPictureAlpha) ? PipeFull : PipeFlat;
        Batch& b = batchFor(tex, pipe);
        float pr[4] = {0, 0, 0, 0};
        if (prm)
            memcpy(pr, prm, sizeof(pr));
        auto put = [&](float a0, float a1, float ua, float ub, u32 ca, u32 cb)
        {
            const Vtx v[4] = {
                {a0, y0, ua, v0, ca, {pr[0], pr[1], pr[2], pr[3]}, kind},
                {a1, y0, ub, v0, cb, {pr[0], pr[1], pr[2], pr[3]}, kind},
                {a0, y1, ua, v1, ca, {pr[0], pr[1], pr[2], pr[3]}, kind},
                {a1, y1, ub, v1, cb, {pr[0], pr[1], pr[2], pr[3]}, kind},
            };
            Verts.insert(Verts.end(), v, v + 4);
            b.Quads++;
        };
        if (!fadeOn)
        {
            put(x0, x1, u0, u1, colL, colR);
            return;
        }
        // under a ClipFade(): the quad in pieces at the ends of the fades, so
        // each piece's colours run straight from end to end, the alpha of
        // every end scaled by the fade at its place
        auto ramp = [&](float x)
        {
            float f = 1.0f;
            if (fadeL > 0)
                f *= std::clamp((x - fadeX0) / fadeL, 0.0f, 1.0f);
            if (fadeR > 0)
                f *= std::clamp((fadeX1 - x) / fadeR, 0.0f, 1.0f);
            return f;
        };
        auto colAt = [&](float x)
        {
            const float t = (x - x0) / (x1 - x0);
            u32 out = 0;
            for (int sh = 0; sh < 32; sh += 8)
            {
                const float a = (float)((colL >> sh) & 255), c = (float)((colR >> sh) & 255);
                float v = a + (c - a) * t;
                if (sh == 24)
                    v *= ramp(x);
                out |= (u32)std::clamp((int)(v + 0.5f), 0, 255) << sh;
            }
            return out;
        };
        float cuts[4] = {x0, x1, x1, x1};
        int n = 1;
        for (float c : {fadeX0 + fadeL, fadeX1 - fadeR})
            if (c > cuts[n - 1] && c < x1)
                cuts[n++] = c;
        cuts[n] = x1;
        for (int i = 0; i < n; i++)
        {
            const float a0 = cuts[i], a1 = cuts[i + 1];
            if (a1 <= a0 || quadsLeft() == false)
                continue;
            const float ua = u0 + (u1 - u0) * (a0 - x0) / (x1 - x0), ub = u0 + (u1 - u0) * (a1 - x0) / (x1 - x0);
            put(a0, a1, ua, ub, colAt(a0), colAt(a1));
        }
    };
    auto rect = [&](int x, int y, int w, int h, u32 col)
    {
        quad(-1, (float)x, (float)y, (float)(x + w), (float)(y + h), 0, 0, 0, 0, col, col, nullptr, KSolid);
    };

    // A Dim() before anything else is drawn on the panel darkens nothing but
    // the frozen game and the black around it: it goes into the picture's own
    // colour, the same pixels in one pass instead of a second layer over the
    // whole panel (the lower panel's dim under a keyboard page fading in was
    // the fill that took the RG DS Plus's menu frames past their vblank)
    float dimFolded = 0.0f;
    size_t firstCmd = 0;
    if (!list.Cmds.empty() && list.Cmds.front().Kind == CDim)
    {
        // (the dim's alpha as its layer would have blended it)
        dimFolded = (float)(Pack8(0, list.Cmds.front().Alpha) >> 24) / 255.0f;
        firstCmd = 1;
    }
    // (its brightness: SetFrozenShade(), and the dim folded in)
    const u32 shadeByte = (u32)std::clamp((int)(Shade * (1.0f - dimFolded) * 255.0f + 0.5f), 0, 255);
    const u32 frozenCol = 0xFF000000u | shadeByte | (shadeByte << 8) | (shadeByte << 16);
    // (the list's first restLen commands are in the panel's rest picture: it is
    // copied where the frozen game would be drawn, and they only set the clip
    // and the move for what follows)
    const bool restUsed = restLen > 0 && Rests[pi].Valid;
    if (!restUsed)
        restLen = 0;
    // The drawer's glass, when the list begins with it, covers the drawer
    // opaquely (only its shadow lets the game through): the frozen game is
    // drawn from the drawer's right edge on, the same pixels with less fill
    float glassRight = 0.0f;
    if (!restUsed)
    {
        int tx = 0;
        for (size_t ci = firstCmd; ci < list.Cmds.size(); ci++)
        {
            const MenuDrawList::Cmd& c = list.Cmds[ci];
            if (c.Kind == CTranslate)
            {
                tx = U(c.F[0]);
                continue;
            }
            if (c.Kind == CGlass)
                glassRight = (float)std::max(0, U(c.F[0]) + tx + U(c.F[1]));
            break;
        }
    }
    // the left edge of a picture quad from x0 to x1 (its source u0 to u1) moved to
    // the glass's right edge (nothing left when the glass covers all of it)
    auto underGlass = [glassRight](float& x0, float x1, float& u0, float u1)
    {
        if (glassRight <= x0)
            return;
        const float cut = std::min(glassRight, x1);
        u0 += (u1 - u0) * (cut - x0) / (x1 - x0);
        x0 = cut;
    };
    // the frozen DS screen (as MakeFxShown() drew it for the panel, texel for pixel)
    if (GameUnder && !restUsed)
    {
        // (the game is in the image already, drawn by the copy pass with its effect:
        // SetGameUnder(). What the picture's colour would have darkened it by goes over it
        // as a layer; the borders around it are black either way)
        const int bright = (int)(frozenCol & 0xFF);
        if (bright < 255)
            rect(0, 0, pw, ph, Pack8(0, (float)(255 - bright) / 255.0f));
    }
    else if (restUsed)
    {
        const float prm[4] = {0.0f, 1.0f, 1.0f, 0.0f};
        quad(kTexRest, 0, 0, (float)pw, (float)ph, 0, 0, (float)pw, (float)ph, 0xFFFFFFFFu, 0xFFFFFFFFu, prm, KPicture);
    }
    else if (FrozenValid && FxShownValid && FxShownFx == Fx)
    {
        float x0 = (float)p.Game.offset.x, u0 = x0;
        const float y0 = (float)p.Game.offset.y;
        const float x1 = x0 + (float)p.Game.extent.width, y1 = y0 + (float)p.Game.extent.height;
        underGlass(x0, x1, u0, x1);
        const float prm[4] = {(float)pi, 1.0f, 1.0f, 0.0f};
        quad(kTexFxShown, x0, y0, x1, y1, u0, y0, x1, y1, frozenCol, frozenCol, prm, KPicture);
    }
    else if (FrozenValid)
    {
        const float x0 = (float)p.Game.offset.x, y0 = (float)p.Game.offset.y;
        const float w = (float)p.Game.extent.width, h = (float)p.Game.extent.height;
        // with an LCD effect: ScreenFx::Code() | ScreenFx::kCodeTurned for a turned panel (MenuFS);
        // without one, shown larger by a factor that is not whole: -1, nearest
        // as the copy pass draws it (VkPresent::NoneNearest)
        const u32 fx = ScreenFx::Code(Fx, ScreenFx::Cell(w, h));
        static const bool nearestUp = !(getenv("MELONDS_NANO_ONEX_NEAREST") && getenv("MELONDS_NANO_ONEX_NEAREST")[0] == '0');
        const bool up = (w > (float)Frozen.Width || h > (float)Frozen.Height) &&
                        ((u32)(w + 0.5f) % Frozen.Width != 0 || (u32)(h + 0.5f) % Frozen.Height != 0);
        const float code = fx ? (float)(fx | (p.Turned ? ScreenFx::kCodeTurned : 0u)) : (up && nearestUp ? -1.0f : 0.0f);
        const float prm[4] = {(float)p.Layer, (float)Frozen.Width / w, (float)Frozen.Height / h, code};
        float qx0 = x0, qu0 = 0.0f;
        underGlass(qx0, x0 + w, qu0, (float)Frozen.Width);
        quad(2, qx0, y0, x0 + w, y0 + h, qu0, 0, (float)Frozen.Width, (float)Frozen.Height, frozenCol, frozenCol, prm,
             KPicture);
    }

    const Pack* pk = m.P;
    const float K = m.K;
    for (size_t ci = firstCmd; ci < list.Cmds.size(); ci++)
    {
        const MenuDrawList::Cmd& c = list.Cmds[ci];
        if (ci < restLen && c.Kind != CClip && c.Kind != CClipFade && c.Kind != CNoClip && c.Kind != CTranslate &&
            c.Kind != CGlass)
            continue;
        const u32 col = Pack8(c.Rgb, c.Alpha);
        switch (c.Kind)
        {
        case CFill:
            if (c.Alpha > 0)
                rect(U(c.F[0]) + ox, U(c.F[1]), U(c.F[2]), U(c.F[3]), col);
            break;
        case CFade:
        {
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            quad(-1, (float)x, (float)y, (float)(x + w), (float)(y + h), 0, 0, 0, 0, Pack8(c.Rgb, c.F[4]),
                 Pack8(c.Rgb, c.F[5]), nullptr, KSolid);
            break;
        }
        case CFadeV:
        {
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            if (w <= 0 || h <= 0 || !quadsLeft())
                break;
            Batch& b = batchFor(-1);
            const u32 top = Pack8(c.Rgb, c.F[4]), bot = Pack8(c.Rgb, c.F[5]);
            const float x0 = (float)x, x1 = (float)(x + w), y0 = (float)y, y1 = (float)(y + h);
            Verts.push_back(Vtx {x0, y0, 0, 0, top, {0, 0, 0, 0}, KSolid});
            Verts.push_back(Vtx {x1, y0, 0, 0, top, {0, 0, 0, 0}, KSolid});
            Verts.push_back(Vtx {x0, y1, 0, 0, bot, {0, 0, 0, 0}, KSolid});
            Verts.push_back(Vtx {x1, y1, 0, 0, bot, {0, 0, 0, 0}, KSolid});
            b.Quads++;
            break;
        }
        case CFrame:
        {
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            const int r = std::max(U(c.F[4]), 1);
            rect(x, y, w, r, col);
            rect(x, y + h - r, w, r, col);
            rect(x, y + r, r, h - 2 * r, col);
            rect(x + w - r, y + r, r, h - 2 * r, col);
            break;
        }
        case CLine:
        {
            const float x0 = c.F[0] * S + (float)ox, y0 = c.F[1] * S, x1 = c.F[2] * S + (float)ox, y1 = c.F[3] * S;
            const float wpx = c.F[4] > 0 ? std::max(c.F[4] * S, 1.0f) : 1.0f;
            if (x0 == x1 || y0 == y1)
            {
                // straight: whole pixels
                const int t = std::max(1, Rnd(wpx));
                if (y0 == y1)
                    rect(Rnd(std::min(x0, x1)), Rnd(y0 - wpx * 0.5f), Rnd(fabsf(x1 - x0)), t, col);
                else
                    rect(Rnd(x0 - wpx * 0.5f), Rnd(std::min(y0, y1)), t, Rnd(fabsf(y1 - y0)), col);
                break;
            }
            // slanted: a quad along it with a pixel of fringe, coverage across
            const float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
            const float ux = dx / len, uy = dy / len, nx = -uy, ny = ux, hw = wpx * 0.5f + 1.0f;
            if (!quadsLeft())
                break;
            Batch& b = batchFor(-1);
            const float prm[4] = {wpx * 0.5f, 0, 0, 0};
            const float px[4] = {x0 + nx * hw, x1 + nx * hw, x0 - nx * hw, x1 - nx * hw};
            const float py[4] = {y0 + ny * hw, y1 + ny * hw, y0 - ny * hw, y1 - ny * hw};
            const float vy[4] = {hw, hw, -hw, -hw};
            for (int i = 0; i < 4; i++)
                Verts.push_back(Vtx {px[i], py[i], (i & 1) ? len : 0.0f, vy[i], col, {prm[0], 0, 0, 0}, KLine});
            b.Quads++;
            break;
        }
        case CPill:
        {
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            const float prm[4] = {(float)w, (float)h, 0, 0};
            quad(-1, (float)x, (float)y, (float)(x + w), (float)(y + h), 0, 0, (float)w, (float)h, col, col, prm, KPill);
            break;
        }
        case CRound:
        case CRoundFade:
        {
            // (MenuFS: a stadium with its radius given, in px; the fade is the
            // vertex colours' left to right)
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            const float r = std::min(c.F[4] * S, (float)std::min(w, h) * 0.5f);
            const float prm[4] = {(float)w, (float)h, std::max(r, 0.001f), 0};
            const bool fade = c.Kind == CRoundFade;
            if (fade && c.Sub == 1)
            {
                // top to bottom: the corners' colours by row (as CFadeV)
                if (w <= 0 || h <= 0 || !quadsLeft())
                    break;
                Batch& b = batchFor(-1);
                const u32 top = Pack8(c.Rgb, c.F[5]), bot = Pack8(c.Rgb, c.F[6]);
                const float x0 = (float)x, x1 = (float)(x + w), y0 = (float)y, y1 = (float)(y + h);
                const float fw = (float)w, fh = (float)h;
                Verts.push_back(Vtx {x0, y0, 0, 0, top, {prm[0], prm[1], prm[2], prm[3]}, KPill});
                Verts.push_back(Vtx {x1, y0, fw, 0, top, {prm[0], prm[1], prm[2], prm[3]}, KPill});
                Verts.push_back(Vtx {x0, y1, 0, fh, bot, {prm[0], prm[1], prm[2], prm[3]}, KPill});
                Verts.push_back(Vtx {x1, y1, fw, fh, bot, {prm[0], prm[1], prm[2], prm[3]}, KPill});
                b.Quads++;
                break;
            }
            quad(-1, (float)x, (float)y, (float)(x + w), (float)(y + h), 0, 0, (float)w, (float)h,
                 fade ? Pack8(c.Rgb, c.F[5]) : col, fade ? Pack8(c.Rgb, c.F[6]) : col, prm, KPill);
            break;
        }
        case CDisc:
        case CRing:
        {
            // centre and radius as the pico gets them: whole pixels for the centre
            const float cx = (float)(U(c.F[0]) + ox), cy = (float)U(c.F[1]);
            const float r = c.Kind == CDisc ? (float)U(c.F[2]) : c.F[2] * S;
            const float x0 = floorf(cx - r - 1), y0 = floorf(cy - r - 1), n = floorf(r * 2 + 3);
            const float prm[4] = {r, c.Kind == CRing ? c.F[3] * S : 0.0f, 0, 0};
            quad(-1, x0, y0, x0 + n, y0 + n, x0 - cx, y0 - cy, x0 + n - cx, y0 + n - cy, col, col, prm,
                 c.Kind == CDisc ? KDisc : KRing);
            break;
        }
        case CDim:
            rect(0, 0, pw, ph, Pack8(0, c.Alpha));
            break;
        case CIcon:
        case CIconMid:
        {
            if (!pk || c.Sub >= (uint8_t)MenuIcon::Count)
                break;
            const IconRect& ir = pk->Icons[c.Sub];
            if (!ir.W)
                break;
            const float w = K == 1.0f ? (float)ir.W : (float)Rnd(ir.W * K);
            const float h = K == 1.0f ? (float)ir.H : (float)Rnd(ir.H * K);
            float x, y;
            if (c.Kind == CIcon)
            {
                x = (float)(U(c.F[0]) + ox);
                y = (float)U(c.F[1]);
            }
            else
            {
                x = (float)(U(c.F[0]) + ox - (int)w / 2);
                y = (float)(U(c.F[1]) - (int)h / 2);
            }
            const int ai = AtlasOfPack[p.PackIdx] >= 0 ? AtlasOfPack[p.PackIdx] : 0;
            const float aw = (float)pk->AtlasW, ah = (float)pk->AtlasH;
            quad(ai, x, y, x + w, y + h, ir.X / aw, ir.Y / ah, (ir.X + ir.W) / aw, (ir.Y + ir.H) / ah, col, col, nullptr,
                 KMask);
            break;
        }
        case CIconScaled:
        {
            if (!pk || c.Sub >= (uint8_t)MenuIcon::Count)
                break;
            const IconRect& ir = pk->Icons[c.Sub];
            if (!ir.W)
                break;
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            const float aw = (float)pk->AtlasW, ah = (float)pk->AtlasH;
            quad(kTexAtlasLinear, (float)x, (float)y, (float)(x + w), (float)(y + h), ir.X / aw, ir.Y / ah,
                 (ir.X + ir.W) / aw, (ir.Y + ir.H) / ah, col, col, nullptr, KMask);
            break;
        }
        case CBitmap:
        case CImage:
        {
            int id = c.Arg;
            if (c.Kind == CBitmap)
                id = (c.Arg >= 0 && c.Arg < (int)BitmapSlot[pi].size()) ? BitmapSlot[pi][c.Arg] : -1;
            if (id < 0 || id >= kMaxImages || !Pictures[id].Uploaded)
                break;
            const Picture& pic = Pictures[id];
            const int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            if (w <= 0 || h <= 0)
                break;
            const float prm[4] = {0, (float)pic.W / (float)w, (float)pic.H / (float)h, 0};
            quad(3 + id, (float)x, (float)y, (float)(x + w), (float)(y + h), 0, 0, (float)pic.W, (float)pic.H,
                 col, col, prm, c.Kind == CBitmap ? KPictureAlpha : KPicture);
            break;
        }
        case CText:
        {
            if (!pk || c.Sub >= (uint8_t)MenuFont::Count || c.Arg < 0 || (size_t)c.Arg >= list.Strings.size())
                break;
            const Font& f = pk->Fonts[c.Sub];
            const char* s = list.Strings.c_str() + c.Arg;
            const bool upper = c.Flags & FUpper;
            const int ls = LetterSpacingPack(m, c.F[2]);
            const int w = WidthPx(m, Width64(m, f, s, ls, upper));
            int x = U(c.F[0]) + ox;
            const int align = c.Flags & FAlignMask;
            if (align == (int)MenuAlign::Middle)
                x -= w / 2;
            else if (align == (int)MenuAlign::End)
                x -= w;
            const int base = U(c.F[1]);
            const int ai = AtlasOfPack[p.PackIdx] >= 0 ? AtlasOfPack[p.PackIdx] : 0;
            const float aw = (float)pk->AtlasW, ah = (float)pk->AtlasH;
            s64 pen = 0;
            u32 prev = 0;
            while (*s)
            {
                u32 code = NextCode(s);
                if (upper)
                    code = Upper(code);
                pen += pk->KernOf(f, prev, code);
                const Glyph* g = pk->Find(f, code);
                if (g)
                {
                    if (g->W && g->H)
                    {
                        const int gxPack = (int)((pen + 32) >> 6) + g->Xo;
                        float gx, gy, gw, gh;
                        if (K == 1.0f)
                        {
                            gx = (float)(x + gxPack);
                            gy = (float)(base + g->Yo);
                            gw = g->W;
                            gh = g->H;
                        }
                        else
                        {
                            gx = (float)x + gxPack * K;
                            gy = (float)base + g->Yo * K;
                            gw = g->W * K;
                            gh = g->H * K;
                        }
                        quad(ai, gx, gy, gx + gw, gy + gh, g->X / aw, g->Y / ah, (g->X + g->W) / aw, (g->Y + g->H) / ah,
                             col, col, nullptr, KMask);
                    }
                    pen += g->Adv;
                }
                pen += (s64)ls * 64;
                prev = code;
            }
            break;
        }
        case CGlass:
        {
            const int gx = U(c.F[0]) + ox;
            const int dw = U(c.F[1]), sh = U(MenuStyle::ShadowW);
            const int R = (int)((float)dw * 1.1f);
            out.Pc.Glass[0] = (float)dw;
            out.Pc.Glass[1] = (float)sh;
            out.Pc.Glass[2] = (float)R * (float)R;
            out.Pc.Glass[3] = (float)CellPx;
            // the grid was made for the drawer's own width: spread over this one
            const float span = GridPw > 0 ? (float)(GridW * CellPx) * (float)dw / (float)GridPw : (float)(GridW * CellPx);
            out.Pc.Grid[0] = span;
            out.Pc.Grid[1] = (float)(GridH * CellPx);
            out.Pc.Grid[2] = (float)ph;
            static const uint32_t kAir[3] = {0x0A1C40, 0x0A2552, 0x050F24};
            for (int i = 0; i < 3; i++)
                SetRgb(out.Pc.Stop[i], MenuStyle::Recolour(kAir[i], c.Sub));
            SetRgb(out.Pc.Mist, MenuStyle::Recolour(0x2664CC, c.Sub));
            SetRgb(out.Pc.Accent, MenuStyle::Accent(c.Sub));
            // the drawer's left edge on the panel (px, below 0 while it slides
            // in): the blur is taken where each pixel is on the panel, so it
            // stays put under the sliding drawer (the push block is full: the
            // lit edge's spare fourth)
            out.Pc.Accent[3] = (float)gx;
            // (in the rest picture already: the push constants only)
            if (ci >= restLen)
                quad(-1, (float)gx, 0, (float)(gx + dw + sh), (float)ph, 0, 0, (float)(dw + sh), (float)ph, 0xFFFFFFFFu,
                     0xFFFFFFFFu, nullptr, KGlass);
            break;
        }
        case CClip:
        {
            int x = U(c.F[0]) + ox, y = U(c.F[1]), w = U(c.F[2]), h = U(c.F[3]);
            const int x1 = std::min(x + w, pw), y1 = std::min(y + h, ph);
            x = std::max(x, 0);
            y = std::max(y, 0);
            clip = {{x, y}, {(u32)std::max(0, x1 - x), (u32)std::max(0, y1 - y)}};
            fadeOn = false;
            break;
        }
        case CClipFade:
        {
            // (inside the clip in force too: a title sliding with its page
            // stays on the drawer)
            const int bx = U(c.F[0]) + ox, by = U(c.F[1]), bw = U(c.F[2]), bh = U(c.F[3]);
            const int x = std::max(bx, clip.offset.x), y = std::max(by, clip.offset.y);
            const int x1 = std::min(bx + bw, clip.offset.x + (int)clip.extent.width);
            const int y1 = std::min(by + bh, clip.offset.y + (int)clip.extent.height);
            clip = {{x, y}, {(u32)std::max(0, x1 - x), (u32)std::max(0, y1 - y)}};
            fadeX0 = (float)bx;
            fadeX1 = (float)(bx + bw);
            fadeL = c.F[4] * S;
            fadeR = c.F[5] * S;
            fadeOn = fadeL > 0 || fadeR > 0;
            break;
        }
        case CNoClip:
            clip = {{0, 0}, {p.W, p.H}};
            fadeOn = false;
            break;
        case CTranslate:
            ox = U(c.F[0]);
            break;
        default:
            break;
        }
    }
}

// ---- MenuGfx ----

MenuGfx::MenuGfx() : P(new Impl) {}

MenuGfx::~MenuGfx() = default;

// Where the menu goes on the panels: the upper display gets the lists whichever
// DS screen it shows, each panel's part of the scanout image (its row, its
// size the planes show) as DrmScanout has it now. Init() and a change of the
// 3D resolution or the screens' places while the game runs (main.cpp)
void MenuGfx::Relayout(bool screensSwapped)
{
    Impl& I = *P;
    if (!I.Drm)
        return;     // (not set up: Init() lays it out)
    DrmScanout& drm = *I.Drm;
    I.Swapped = screensSwapped;
    // (pictures made for the old places: made again at the next frame)
    I.FxShownValid = false;
    for (Impl::RestPic& r : I.Rests)
        r.Valid = false;
    I.GridDirty = true;
    // the menu frame at each panel's native size when the planes scale the
    // image parts down and the panels are alike (then the planes show that
    // rectangle as it is), else at the size of the part
    const DrmPanel& p0 = drm.Panel(0);
    const DrmPanel& p1 = drm.Panel(1);
    const bool native = drm.PlanesScale() && p0.Width == p1.Width && p0.Height == p1.Height &&
                        p0.Width <= p0.ScanW && p0.Height <= p0.ScanH && p1.Width <= p1.ScanW && p1.Height <= p1.ScanH;
    I.SrcW = native ? p0.Width : 0;
    I.SrcH = native ? p0.Height : 0;
    // (tests: MELONDS_NANO_MENU_PANEL=<w>x<h> draws the menu frame at that size
    // at the top left of each part, the planes showing the parts as usual: the
    // layout and the art of another panel size, for its captures)
    u32 forceW = 0, forceH = 0;
    if (const char* e = getenv("MELONDS_NANO_MENU_PANEL"); e && sscanf(e, "%ux%u", &forceW, &forceH) == 2 &&
        forceW && forceH)
    {
        I.SrcW = I.SrcH = 0;
        fprintf(stderr, "menu: test size %ux%u\n", forceW, forceH);
    }
    else
        forceW = forceH = 0;
    const int top = drm.TopPanel();
    for (int k = 0; k < 2; k++)
    {
        Impl::Panel& mp = I.Panels[k];
        // the menu's top panel is the upper display whichever DS screen it shows
        mp.Index = (k == 0) == !screensSwapped ? top : (top ^ 1);
        const DrmPanel& dp = drm.Panel(mp.Index);
        mp.Layer = mp.Index == top ? 0 : 1;
        mp.W = forceW ? std::min(forceW, dp.ScanW) : native ? dp.Width : dp.ScanW;
        mp.H = forceH ? std::min(forceH, dp.ScanH) : native ? dp.Height : dp.ScanH;
        mp.Row = drm.PanelRow(mp.Index);
        mp.Turned = dp.MountDeg == 180;
        mp.PW = mp.W;
        mp.PH = mp.H;
        mp.Quarter = dp.Quarters() == 1 ? 2 : dp.Quarters() == 3 ? 3 : 0;
        if (mp.Quarter)
            std::swap(mp.W, mp.H);
        // the DS screen aspect fitted and centred, as the copy pass places it
        const float sc = std::min((float)mp.W / 256.0f, (float)mp.H / 192.0f);
        float w = 256.0f * sc, h = 192.0f * sc;
        if (I.ScreenW[mp.Index] > 0.0f && I.ScreenH[mp.Index] > 0.0f) [[unlikely]]
        {
            // the per-screen scale: the size gameplay draws it at, in this frame's pixels
            const float ratio = (float)mp.W / (float)dp.UprightW();
            w = floorf(I.ScreenW[mp.Index] * ratio + 0.5f);
            h = floorf(I.ScreenH[mp.Index] * ratio + 0.5f);
        }
        mp.Game = {{(s32)floorf(((float)mp.W - w) * 0.5f), (s32)floorf(((float)mp.H - h) * 0.5f)}, {(u32)w, (u32)h}};
        // a smaller panel gets the whole layout larger (MenuStyle::TextBoost())
        mp.Boost = MenuStyle::TextBoost((int)mp.W, (int)mp.H);
        MenuUnits& u = Lists[k].U;
        u.PxW = (int)mp.W;
        u.PxH = (int)mp.H;
        u.Boost = mp.Boost;
        u.PxPerUnit = (float)mp.H / MenuStyle::DesignH * mp.Boost;
        u.H = (float)mp.H / u.PxPerUnit;
        u.W = (float)mp.W / u.PxPerUnit;
        mp.Met.S = u.PxPerUnit;
    }
}

void MenuGfx::SetScreenSize(int panel, float w, float h)
{
    if (panel < 0 || panel > 1)
        return;
    P->ScreenW[panel] = w;
    P->ScreenH[panel] = h;
}

void MenuGfx::KeepFrozen(VKRenderer& vk)
{
    Impl& I = *P;
    if (I.Live)
    {
        // (the game runs: the output images it was read from are gone; nothing
        // is drawn of the game until a frame composes into the new ones, and
        // no set may name the old views)
        I.LivePic = nullptr;
        I.FrozenValid = false;
        if (I.Pool)
            I.ResetSets();
        return;
    }
    if (I.FrozenValid)
        I.FrozenSerial = vk.GetOutput().Serial;
}

void MenuGfx::SetLive(VKRenderer& vk, bool live)
{
    Impl& I = *P;
    if (I.Live == live)
        return;
    I.Live = live;
    // stopping: the game's last frame becomes the frozen picture now, copied
    // before a state loaded next can change the renderer's output
    if (!live && I.LivePic)
    {
        I.LivePic = nullptr;
        I.FrozenValid = false;
        I.RefreshFrozen(vk);
    }
}

bool MenuGfx::Init(Context& ctx, DrmScanout& drm, bool screensSwapped, const std::string& assetDir,
                   const std::string& cacheDir)
{
    Impl& I = *P;
    I.Ctx = &ctx;
    I.CachePath = cacheDir.empty() ? std::string() : cacheDir + "/menu_pipelines.bin";
    I.Drm = &drm;
    if (drm.NumPanels() != 2)
        return false;
    Relayout(screensSwapped);

    std::string dir = assetDir;
    if (const char* e = getenv("MELONDS_NANO_MENU_ASSETS"); e && e[0])
        dir = e;
    // (tests: sys.gammaos.melonds_nano.menu_assets=<dir> as the environment, for the
    // service init starts, as azahar-nano and retroarch-nano read theirs)
    if (char v[PROP_VALUE_MAX] = {}; __system_property_get("sys.gammaos.melonds_nano.menu_assets", v) > 0)
        dir = v;
    if (dir.empty())
        dir = "/system/etc/melonds-nano/menu";
    if (!I.Find(dir))
    {
        fprintf(stderr, "menu: no art, the in-game menu is off\n");
        return false;
    }
    // The words of the system's language and the glyphs they need beyond the
    // pack (MenuLang.h), on a helper thread now: the table is read, and the
    // language's glyph packs are brought into the page cache, so the first
    // opening does not wait for the card (a Chinese pack is over a megabyte).
    // English reads nothing more
    {
        std::vector<std::string> warm;
        for (const Impl::Panel& p : I.Panels)
            warm.push_back(I.Dir + "/lang/ui_" + std::to_string(p.PackHeight));
        std::thread([warm]()
        {
            pthread_setname_np(pthread_self(), "mn-menu-lang");
            sched_param sp {};
            sched_setscheduler(0, SCHED_OTHER, &sp);
            MenuLang::Prefetch();
            if (MenuLang::Code() == "en")
                return;
            for (const std::string& w : warm)
            {
                const int fd = open((w + "." + MenuLang::Code() + ".pack").c_str(), O_RDONLY | O_CLOEXEC);
                if (fd < 0)
                    continue;
                posix_fadvise(fd, 0, 0, POSIX_FADV_WILLNEED);
                close(fd);
            }
        }).detach();
    }
    for (int k = 0; k < 2; k++)
    {
        const Impl::Panel& p = I.Panels[k];
        fprintf(stderr, "menu: panel %d %ux%u, layout x%.3f (%.1f x %.1f units), art for %d lines%s\n", p.Index, p.W, p.H,
                p.Boost, Lists[k].U.W, Lists[k].U.H, p.PackHeight,
                fabsf(p.Met.S - p.PackPpu) < 1e-4f ? "" : " (scaled)");
    }
    return true;
}

void MenuGfx::Prepare(VKRenderer& vk)
{
    if (Ready() && P->Load())
    {
        for (int k = 0; k < 2; k++)
            Lists[k].Metrics = &P->Panels[k].Met;
        P->InitGpu(vk);
    }
}

bool MenuGfx::Ready() const
{
    return !P->Dir.empty() && !P->LoadFailed && !P->GpuFailed && (!P->Built || P->BuildOk);
}

void MenuGfx::Show()
{
    if (!Ready() || !P->Load())
        return;
    for (int k = 0; k < 2; k++)
        Lists[k].Metrics = &P->Panels[k].Met;
    if (!P->WaitBuilt())
        return;
    if (!On)
        fprintf(stderr, "menu: shown\n");
    On = true;
}

void MenuGfx::Hide()
{
    if (On)
        fprintf(stderr, "menu: hidden\n");
    On = false;
    // (a menu over the running game kept no frozen copy: the next opening makes one)
    if (P->Live)
    {
        P->Live = false;
        P->LivePic = nullptr;
        P->FrozenValid = false;
    }
    // the pictures a frame of the menu copies are made for this opening's frozen
    // game: the game goes on without the memory they hold (the next opening has
    // a frozen game of its own). FxShown with an effect stays, as it always did
    Impl& I = *P;
    if (I.Vk)
    {
        Scheduler& sched = I.Vk->GetScheduler();
        auto drop = [&](Image& img)
        {
            if (!img)
                return;
            for (auto it = I.Sets.begin(); it != I.Sets.end();)
                it = std::get<0>(it->first) == img.View ? I.Sets.erase(it) : std::next(it);
            sched.DestroyImage(img);
            img = Image {};
        };
        for (Impl::RestPic& r : I.Rests)
        {
            drop(r.Img);
            r.Valid = false;
        }
        if (!I.Fx)
        {
            drop(I.FxShown);
            I.FxShownValid = false;
        }
    }
}

MenuImage MenuGfx::AddImage(const uint8_t* rgba, int w, int h)
{
    if (!rgba || w <= 0 || h <= 0 || w > 1024 || h > 1024)
        return NoImage;
    for (int i = 0; i < kMaxImages; i++)
    {
        Impl::Picture& p = P->Pictures[i];
        if (p.Used)
            continue;
        p = Impl::Picture {};
        p.Used = true;
        p.W = w;
        p.H = h;
        p.Pixels.assign(rgba, rgba + (size_t)w * h * 4);
        return i;
    }
    return NoImage;
}

void MenuGfx::RemoveImage(MenuImage img)
{
    if (img < 0 || img >= kMaxImages || !P->Pictures[img].Used)
        return;
    Impl::Picture& p = P->Pictures[img];
    if (p.Img)
    {
        // its descriptor sets go with it (a later image can get the same view handle)
        for (auto it = P->Sets.begin(); it != P->Sets.end();)
            it = std::get<0>(it->first) == p.Img.View ? P->Sets.erase(it) : std::next(it);
        P->Retired.push_back(p.Img);
    }
    p = Impl::Picture {};
}

// the pictures the lists draw by Bitmap(): those drawn before keep their
// upload, new ones are uploaded, and when the room runs out the one drawn
// longest ago goes (never one this frame draws)
void MenuGfx::ResolveBitmaps()
{
    Impl& I = *P;
    I.FrameNo++;
    // (a list scrolled to many new badges at once uploads a few a frame: each is
    // an image made and filled, and the menu's frame must stay within a vblank)
    int fresh = 0;
    constexpr int kFreshPerFrame = 4;
    for (int k = 0; k < 2; k++)
    {
        const MenuDrawList& list = Lists[k];
        I.BitmapSlot[k].assign(list.Pics.size(), -1);
        for (size_t i = 0; i < list.Pics.size(); i++)
        {
            const std::shared_ptr<const MelonNano::Picture>& pic = list.Pics[i];
            if (!pic || pic->Empty() || pic->W <= 0 || pic->H <= 0)
                continue;
            Impl::CachedBitmap* hit = nullptr;
            for (Impl::CachedBitmap& b : I.Bitmaps)
                if (b.Pic.get() == pic.get())
                {
                    hit = &b;
                    break;
                }
            if (!hit)
            {
                if (fresh >= kFreshPerFrame)
                    continue;
                fresh++;
                if ((int)I.Bitmaps.size() >= kMaxBitmaps)
                {
                    auto old = std::min_element(I.Bitmaps.begin(), I.Bitmaps.end(),
                        [](const Impl::CachedBitmap& a, const Impl::CachedBitmap& b) { return a.Used < b.Used; });
                    if (old == I.Bitmaps.end() || old->Used == I.FrameNo)
                        continue;
                    RemoveImage(old->Slot);
                    I.Bitmaps.erase(old);
                }
                const MenuImage slot = AddImage(pic->Rgba.data(), pic->W, pic->H);
                if (slot == NoImage)
                    continue;
                I.Bitmaps.push_back(Impl::CachedBitmap {pic, slot, I.FrameNo});
                hit = &I.Bitmaps.back();
            }
            hit->Used = I.FrameNo;
            I.BitmapSlot[k][i] = hit->Slot;
        }
    }
}

bool MenuGfx::CanvasList(MenuPanel p, MenuDrawList& list)
{
    if (!P || P->Dir.empty() || !P->Load())
        return false;
    const int k = (int)p & 1;
    list.Clear();
    list.U = Lists[k].U;
    list.Metrics = &P->Panels[k].Met;
    return true;
}

MenuPanel MenuGfx::PanelOfScreen(int dsScreen) const
{
    return P->Panels[0].Layer == (dsScreen & 1) ? MenuPanel::Top : MenuPanel::Bottom;
}

void MenuGfx::GameRect(MenuPanel p, int& x, int& y, int& w, int& h) const
{
    const Impl::Panel& mp = P->Panels[(int)p & 1];
    x = mp.Game.offset.x;
    y = mp.Game.offset.y;
    w = (int)mp.Game.extent.width;
    h = (int)mp.Game.extent.height;
}

void MenuGfx::RequestShot(const std::string& prefix)
{
    P->ShotPrefix = prefix;
    P->ShotRequested = true;
}

bool MenuGfx::ShotPending() const
{
    return P->ShotRequested || P->ShotTick != 0;
}

namespace
{
bool WritePpm(const std::string& path, const u8* rgba, u32 w, u32 h, u32 pitch)
{
    FILE* f = fopen(path.c_str(), "wb");
    if (!f)
        return false;
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    std::vector<u8> row(w * 3);
    for (u32 y = 0; y < h; y++)
    {
        const u8* s = rgba + (size_t)y * pitch;
        for (u32 x = 0; x < w; x++)
        {
            row[x * 3] = s[x * 4];
            row[x * 3 + 1] = s[x * 4 + 1];
            row[x * 3 + 2] = s[x * 4 + 2];
        }
        fwrite(row.data(), 1, row.size(), f);
    }
    fclose(f);
    return true;
}
}

void MenuGfx::Impl::FinishShot(VKRenderer& vk)
{
    if (!ShotTick || !vk.GetScheduler().IsDone(ShotTick))
        return;
    ShotTick = 0;
    if (!ShotBuf.Coherent)
    {
        VkMappedMemoryRange mr {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        mr.memory = ShotBuf.Mem;
        mr.size = VK_WHOLE_SIZE;
        vkInvalidateMappedMemoryRanges(Ctx->Device, 1, &mr);
    }
    const char* names[2] = {"top", "bottom"};
    size_t off = 0;
    for (int k = 0; k < 2; k++)
    {
        const std::string path = ShotPrefix + "_" + names[k] + ".ppm";
        const bool ok = WritePpm(path, ShotBuf.Map + off, Panels[k].W, Panels[k].H, Panels[k].W * 4);
        fprintf(stderr, "menu: capture %s %s\n", path.c_str(), ok ? "written" : "FAILED");
        off += (size_t)Panels[k].W * Panels[k].H * 4;
    }
}

void MenuGfx::SetFrozenShade(float k)
{
    if (P)
        P->Shade = std::clamp(k, 0.0f, 1.0f);
}

bool MenuGfx::Live() const
{
    return P && P->Live;
}

void MenuGfx::SetGameUnder(bool under)
{
    if (P)
        P->GameUnder = under;
}

void MenuGfx::SetFx(int fx)
{
    if (P)
        P->Fx = fx;
}

void MenuGfx::RecordFrame(VKRenderer& vk, VkImage image, VkImageView view, uint32_t width, uint32_t height,
                          uint32_t& srcW, uint32_t& srcH, bool colour)
{
    Impl& I = *P;
    Scheduler& sched = vk.GetScheduler();
    srcW = I.SrcW;
    srcH = I.SrcH;
    const bool ok = I.InitGpu(vk) && I.WaitBuilt();
    // (the pool started over before anything of this frame names a set from it)
    if (ok && I.SetsMade + Impl::kSetsAFrame > Impl::kMaxSets)
        I.ResetSets();
    if (ok)
    {
        I.FinishShot(vk);
        I.RefreshFrozen(vk);
        I.MakeGrid(vk);
        I.MakeFxShown(vk);
        ResolveBitmaps();
        I.UploadPictures(vk);
    }

    // the vertices of both panels, each after its rest picture when the list
    // begins as that picture does (made again first when what stands is not
    // what it holds: see Impl::RestPic)
    Impl::PanelDraw draws[2], bakes[2];
    bool baking[2] = {false, false};
    size_t restLen[2] = {0, 0};
    // (one picture made a frame: a frame that makes it draws the panel twice over,
    // the other panel's waits for the next frame)
    bool bakedOne = false;
    I.Verts.clear();
    if (ok)
        for (int k = 0; k < 2; k++)
        {
            const MenuDrawList& list = Lists[k];
            Impl::RestPic& rp = I.Rests[k];
            // how many of the list's first commands are as the last frame's, and as
            // the picture's (a command that draws a picture ends what is kept)
            auto same = [&list](const Impl::CmdCopy& o)
            {
                const size_t n = std::min(list.Cmds.size(), o.Cmds.size());
                size_t i = 0;
                for (; i < n; i++)
                {
                    const MenuDrawList::Cmd& a = list.Cmds[i];
                    const MenuDrawList::Cmd& b = o.Cmds[i];
                    if (a.Kind == CBitmap || a.Kind == CImage)
                        break;
                    if (a.Kind == CText)
                    {
                        if (b.Kind != CText || a.Sub != b.Sub || a.Flags != b.Flags || memcmp(a.F, b.F, sizeof(a.F)) != 0 ||
                            a.Rgb != b.Rgb || a.Alpha != b.Alpha || a.Arg < 0 || b.Arg < 0 ||
                            (size_t)a.Arg >= list.Strings.size() || (size_t)b.Arg >= o.Strings.size() ||
                            strcmp(list.Strings.c_str() + a.Arg, o.Strings.c_str() + b.Arg) != 0)
                            break;
                        continue;
                    }
                    if (memcmp(&a, &b, sizeof(a)) != 0)
                        break;
                }
                return i;
            };
            const Impl::RestKey key = I.RestKeyOf(k);
            const size_t steady = same(I.Prev[k]);
            // (a picture is made of a beginning that held for two frames: the frame
            // a page comes in, its heaviest, only draws, and the next one makes it)
            const bool settled = steady == I.PrevSteady[k];
            I.PrevSteady[k] = steady;
            const size_t held = rp.Valid && rp.Key == key && same(rp.Held) == rp.Held.Cmds.size() ? rp.Held.Cmds.size() : 0;
            // (made again when nothing it holds is used, or what stands grew well past it;
            // a beginning of a command or two is not worth a picture)
            constexpr size_t kLeast = 2, kGrow = 4;
            if (!I.Live && settled && steady >= kLeast && (held == 0 || steady >= held + kGrow) && I.FrozenValid && !bakedOne)
            {
                const Impl::Panel& tp = I.Panels[k];
                if (rp.Img && (rp.Img.Width != tp.W || rp.Img.Height != tp.H))
                {
                    // (the sets that name it go with it: a later image can get the same view handle)
                    for (auto it = I.Sets.begin(); it != I.Sets.end();)
                        it = std::get<0>(it->first) == rp.Img.View ? I.Sets.erase(it) : std::next(it);
                    sched.DestroyImage(rp.Img);
                    rp.Img = Image {};
                }
                if (!rp.Img)
                {
                    ImageDesc d;
                    d.Format = VK_FORMAT_R8G8B8A8_UNORM;
                    d.Width = tp.W;
                    d.Height = tp.H;
                    d.Layers = 1;
                    d.Array = true;
                    d.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
                    if (!sched.CreateImage(rp.Img, d))
                        rp.Img = Image {};
                }
                rp.Valid = false;
                if (rp.Img)
                {
                    // the picture: the list up to there, drawn as a frame draws it
                    MenuDrawList head;
                    head.Cmds.assign(list.Cmds.begin(), list.Cmds.begin() + (std::ptrdiff_t)steady);
                    head.Strings = list.Strings;
                    I.Build(k, head, bakes[k]);
                    baking[k] = true;
                    rp.Key = key;
                    rp.Held.Cmds = head.Cmds;
                    rp.Held.Strings = list.Strings;
                    restLen[k] = steady;
                    bakedOne = true;
                }
            }
            else if (held && !I.Live)
                restLen[k] = held;
            I.Prev[k].Cmds = list.Cmds;
            I.Prev[k].Strings = list.Strings;
        }
    // (a picture made this frame is used by it: valid from its pass on, which comes first)
    for (int k = 0; k < 2; k++)
        if (baking[k])
            I.Rests[k].Valid = true;
    if (ok)
        for (int k = 0; k < 2; k++)
            I.Build(k, Lists[k], draws[k], restLen[k]);

    struct DrawBatch
    {
        VkDescriptorSet Set;
        VkRect2D Scissor;       // in the target (turned, at the panel's row)
        VkRect2D Upright;       // for a capture (upright, from 0)
        u32 FirstQuad, Quads;
        VkPipeline Pipe;        // Impl::PipeKind's, or UiFxPipe for the frozen game with the LCD effect
    };
    struct DrawPanel
    {
        VkViewport Vp;
        Push Pc;
        u32 First, Count;       // its batches
        u32 W, H;
    };
    std::vector<DrawBatch> batches;
    DrawPanel panels[2] {};
    StreamAlloc vtx {};
    VkBuffer vbuf = VK_NULL_HANDLE;
    if (!I.Verts.empty())
    {
        vtx = sched.Stream(I.Verts.size() * sizeof(Vtx), 64);
        memcpy(vtx.Ptr, I.Verts.data(), I.Verts.size() * sizeof(Vtx));
        vbuf = sched.StreamBuffer();
    }
    // (a pipeline that could not be made: the whole shader draws the same)
    auto pipeOf = [&I](const Impl::Batch& b) -> VkPipeline
    {
        if (b.Tex == 2 && I.Fx != 0 && b.Pipe == Impl::PipePic && I.FxPicPipe)
            return I.FxPicPipe;
        if (b.Tex == 2 && I.Fx != 0 && I.UiFxPipe)
            return I.UiFxPipe;
        if (b.Pipe == Impl::PipeCopy && I.CopyPipe)
            return I.CopyPipe;
        if (b.Pipe == Impl::PipeFlat && I.UiFlatPipe)
            return I.UiFlatPipe;
        if (b.Pipe == Impl::PipePic && I.PicPipe)
            return I.PicPipe;
        if (b.Pipe == Impl::PipeGlass && I.GlassPipe)
            return I.GlassPipe;
        return I.UiPipe;
    };
    auto addPanel = [&](const Impl::PanelDraw& draw, int k, DrawPanel& dp, std::vector<DrawBatch>& out)
    {
        const Impl::Panel& p = I.Panels[k];
        dp.Vp = {0.0f, (float)p.Row, (float)p.PW, (float)p.PH, 0.0f, 1.0f};
        dp.Pc = draw.Pc;
        dp.First = (u32)out.size();
        dp.W = p.W;
        dp.H = p.H;
        for (const Impl::Batch& b : draw.Batches)
        {
            if (!b.Quads || !b.Clip.extent.width || !b.Clip.extent.height)
                continue;
            DrawBatch db {};
            db.Set = I.SetOfTex(b.Tex, k);
            db.Pipe = pipeOf(b);
            if (!db.Set || !db.Pipe)
                continue;
            db.Upright = b.Clip;
            VkRect2D sc = b.Clip;
            if (p.Turned)
            {
                sc.offset.x = (s32)p.W - (b.Clip.offset.x + (s32)b.Clip.extent.width);
                sc.offset.y = (s32)p.H - (b.Clip.offset.y + (s32)b.Clip.extent.height);
            }
            else if (p.Quarter)
            {
                // the upright clip as the part scans (MenuVS's quarter turn)
                const VkRect2D& u = b.Clip;
                sc.offset.x = p.Quarter == 2 ? u.offset.y : (s32)p.H - (u.offset.y + (s32)u.extent.height);
                sc.offset.y = p.Quarter == 2 ? (s32)p.W - (u.offset.x + (s32)u.extent.width) : u.offset.x;
                sc.extent = {u.extent.height, u.extent.width};
            }
            sc.offset.y += (s32)p.Row;
            db.Scissor = sc;
            db.FirstQuad = b.FirstQuad;
            db.Quads = b.Quads;
            out.push_back(db);
        }
        dp.Count = (u32)out.size() - dp.First;
    };
    for (int k = 0; k < 2; k++)
        addPanel(draws[k], k, panels[k], batches);
    std::vector<DrawBatch> bakeBatches[2];
    DrawPanel bakePanels[2] {};
    for (int k = 0; k < 2; k++)
        if (baking[k])
            addPanel(bakes[k], k, bakePanels[k], bakeBatches[k]);

    const VkPipelineLayout layout = I.Layout;
    const VkBuffer ibuf = I.Indices.Buf;
    const u32 family = I.Ctx->QueueFamily;
    // The panels' colour matrices (PanelColour.h), for the pass into the scanout image:
    // its draws with the pipelines that apply them, each panel's matrix bound for its
    // batches. Set stays null with every matrix the identity (or the pipelines missing):
    // the pass is then recorded exactly as without this
    struct ColourDraw
    {
        VkDescriptorSet Set = VK_NULL_HANDLE;
        VkPipelineLayout Layout = VK_NULL_HANDLE;
        u32 Offset[2] {};               // of the matrix of the panel each menu panel is
        bool Plain[2] {};               // that panel's own matrix is the identity: drawn as always
        // a panel that does not show black as black: its part filled with what black
        // comes out as before anything is drawn (the game is not under the menu)
        bool Lit[2] {};
        float Black[2][3] {};
        VkRect2D Part[2] {};
        VkPipeline From[Impl::kPanelPipes] {}, To[Impl::kPanelPipes] {};
    };
    ColourDraw tint;
    if (colour && ok && PanelColour::Active() && I.MakeColourPipes()) [[unlikely]]
    {
        tint.Set = PanelColour::Set();
        tint.Layout = I.ColourLayout;
        for (int k = 0; k < 2; k++)
        {
            const Impl::Panel& p = I.Panels[k];
            tint.Offset[k] = PanelColour::Offset(p.Index);
            tint.Plain[k] = PanelColour::Identity(p.Index);
            tint.Lit[k] = PanelColour::Ground(p.Index, tint.Black[k]) && !I.GameUnder;
            tint.Part[k] = {{0, (s32)p.Row}, {std::min(p.PW, width), std::min(p.PH, height - std::min(height, p.Row))}};
        }
        const VkPipeline from[Impl::kPanelPipes] = {I.UiPipe, I.UiFxPipe, I.UiFlatPipe, I.GlassPipe, I.PicPipe,
                                                    I.FxPicPipe, I.CopyPipe};
        for (int i = 0; i < Impl::kPanelPipes; i++)
        {
            tint.From[i] = from[i];
            tint.To[i] = I.ColourPipes[i];
        }
    }
    auto drawAll = [](VkCommandBuffer cmd, const DrawPanel* panels, const std::vector<DrawBatch>& batches,
                      VkPipelineLayout layout, VkBuffer vbuf, VkDeviceSize voff, VkBuffer ibuf, bool upright,
                      const ColourDraw* tint = nullptr)
    {
        if (tint && !tint->Set)
            tint = nullptr;
        const VkPipelineLayout plainLayout = layout;
        if (tint) [[unlikely]]
        {
            for (int k = 0; k < 2; k++)
            {
                if (!tint->Lit[k] || !tint->Part[k].extent.width || !tint->Part[k].extent.height)
                    continue;
                VkClearAttachment att {};
                att.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                att.clearValue.color = {{tint->Black[k][0], tint->Black[k][1], tint->Black[k][2], 1.0f}};
                VkClearRect rect {tint->Part[k], 0, 1};
                vkCmdClearAttachments(cmd, 1, &att, 1, &rect);
            }
        }
        if (!vbuf || batches.empty())
            return;
        VkPipeline boundPipe = VK_NULL_HANDLE;
        vkCmdBindVertexBuffers(cmd, 0, 1, &vbuf, &voff);
        vkCmdBindIndexBuffer(cmd, ibuf, 0, VK_INDEX_TYPE_UINT16);
        for (int k = 0; k < 2; k++)
        {
            const DrawPanel& dp = panels[k];
            if (!dp.Count)
                continue;
            // (a panel with a matrix of its own: the pipelines with it and their layout, for
            // this panel's batches; everything is bound again for each panel)
            const bool own = tint && !tint->Plain[k];
            if (tint) [[unlikely]]
            {
                layout = own ? tint->Layout : plainLayout;
                boundPipe = VK_NULL_HANDLE;
                if (own)
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &tint->Set, 1, &tint->Offset[k]);
            }
            VkViewport vp = dp.Vp;
            Push pc = dp.Pc;
            if (upright)
            {
                vp.y = 0;
                vp.width = (float)dp.W;     // (the upright frame: the part's size turned back on a quarter turn)
                vp.height = (float)dp.H;
                pc.Panel[2] = 0;
                pc.Grid[3] = -1.0f;     // (drawn upright from 0: MenuFS turns the effect's panel pixels back)
            }
            vkCmdSetViewport(cmd, 0, 1, &vp);
            VkDescriptorSet bound = VK_NULL_HANDLE;
            bool pushed = false;
            for (u32 i = dp.First; i < dp.First + dp.Count; i++)
            {
                const DrawBatch& b = batches[i];
                // (one layout for every pipeline: the sets and push constants stay bound)
                if (b.Pipe != boundPipe)
                {
                    VkPipeline pipe = b.Pipe;
                    if (own) [[unlikely]]
                        for (int i = 0; i < Impl::kPanelPipes; i++)
                            if (tint->From[i] == b.Pipe)
                            {
                                pipe = tint->To[i];
                                break;
                            }
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
                    boundPipe = b.Pipe;
                }
                if (!pushed)
                {
                    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
                    pushed = true;
                }
                if (b.Set != bound)
                {
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &b.Set, 0, nullptr);
                    bound = b.Set;
                }
                vkCmdSetScissor(cmd, 0, 1, upright ? &b.Upright : &b.Scissor);
                vkCmdDrawIndexed(cmd, b.Quads * 6, 1, 0, (s32)(b.FirstQuad * 4), 0);
            }
        }
    };

    // the rest pictures made this frame, upright, before the frame's own pass
    sched.EndPass();
    for (int k = 0; k < 2; k++)
    {
        if (!baking[k])
            continue;
        Image& img = I.Rests[k].Img;
        sched.UseSampled(I.Frozen);
        if (I.FxShownValid)
            sched.UseSampled(I.FxShown);
        sched.UseSampled(I.Grid);
        for (int pi = 0; pi < 2; pi++)
            if (I.Atlas[pi])
                sched.UseSampled(I.Atlas[pi]);
        PassDesc pass;
        pass.Name = "menu-rest";
        pass.Color[0] = &img;
        pass.NumColor = 1;
        pass.Area = {{0, 0}, {img.Width, img.Height}};
        pass.Clear = true;
        pass.ClearValue[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        sched.BeginPass(pass);
        DrawPanel one[2] {};
        one[k] = bakePanels[k];
        sched.Record([one0 = one[0], one1 = one[1], bb = bakeBatches[k], layout, vbuf, voff = vtx.Offset, ibuf,
                      drawAll](VkCommandBuffer cmd)
        {
            const DrawPanel ps[2] = {one0, one1};
            drawAll(cmd, ps, bb, layout, vbuf, voff, ibuf, true);
        });
        sched.Rec().Invalidate();
        sched.EndPass();
        sched.UseSampled(img);
    }

    // what the panel pass samples
    if (ok)
    {
        if (I.FrozenValid)
            sched.UseSampled(I.Pic());
        if (I.FxShownValid)
            sched.UseSampled(I.FxShown);
        for (Impl::RestPic& r : I.Rests)
            if (r.Valid && r.Img)
                sched.UseSampled(r.Img);
        sched.UseSampled(I.Grid);
        for (int pi = 0; pi < 2; pi++)
            if (I.Atlas[pi])
                sched.UseSampled(I.Atlas[pi]);
        for (Impl::Picture& pic : I.Pictures)
            if (pic.Uploaded)
                sched.UseSampled(pic.Img);
    }
    sched.FlushBarriers();
    sched.Rec().Invalidate();

    // the area both panels' frames cover
    u32 areaW = 0, areaH = 0;
    for (int k = 0; k < 2; k++)
    {
        areaW = std::max(areaW, I.Panels[k].PW);
        areaH = std::max(areaH, I.Panels[k].Row + I.Panels[k].PH);
    }
    areaW = std::min(areaW, width);
    areaH = std::min(areaH, height);

    // (MELONDS_VK_PROFILE: the panels' pass is timed as one)
    sched.ProfileCopy("menu-panels", false);
    const bool under = I.GameUnder;
    I.GameUnder = false;
    sched.Record([panels0 = panels[0], panels1 = panels[1], batches, layout, vbuf, voff = vtx.Offset, ibuf, image,
                  view, areaW, areaH, family, drawAll, under, tint](VkCommandBuffer cmd)
    {
        const DrawPanel ps[2] = {panels0, panels1};
        // the previous contents are not needed: no ownership transfer back
        // from the display (but after any frame the renderer still composed
        // into it, in this queue). With the game under the menu they are: the
        // copy pass of this frame handed the image to the display's side, it
        // comes back from there as it was
        VkImageMemoryBarrier2 acq {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        acq.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        acq.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        acq.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        acq.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
        acq.oldLayout = under ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
        acq.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        acq.srcQueueFamilyIndex = under ? VK_QUEUE_FAMILY_FOREIGN_EXT : VK_QUEUE_FAMILY_IGNORED;
        acq.dstQueueFamilyIndex = under ? family : VK_QUEUE_FAMILY_IGNORED;
        acq.image = image;
        acq.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &acq;
        vkCmdPipelineBarrier2(cmd, &dep);

        VkRenderingAttachmentInfo color {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = under ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
        VkRenderingInfo ri {VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {areaW, areaH}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        drawAll(cmd, ps, batches, layout, vbuf, voff, ibuf, false, &tint);
        vkCmdEndRendering(cmd);

        VkImageMemoryBarrier2 rel {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        rel.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        rel.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        rel.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
        rel.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        rel.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        rel.srcQueueFamilyIndex = family;
        rel.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
        rel.image = image;
        rel.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        dep.pImageMemoryBarriers = &rel;
        vkCmdPipelineBarrier2(cmd, &dep);
    });
    sched.ProfileCopy("menu-panels", true);

    // a capture: the same draws into readable images, upright
    if (ok && I.ShotRequested && !I.ShotTick)
    {
        I.ShotRequested = false;
        bool made = true;
        for (int k = 0; k < 2 && made; k++)
        {
            Image& si = I.ShotImg[k];
            if (!si)
            {
                ImageDesc d;
                d.Format = VK_FORMAT_R8G8B8A8_UNORM;
                d.Width = I.Panels[k].W;
                d.Height = I.Panels[k].H;
                d.Layers = 1;
                d.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                made = sched.CreateImage(si, d);
            }
        }
        const VkDeviceSize bytes = (VkDeviceSize)(I.Panels[0].W * I.Panels[0].H + I.Panels[1].W * I.Panels[1].H) * 4;
        if (made && !I.ShotBuf.Buf)
            made = sched.CreateBuffer(I.ShotBuf, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true);
        if (made)
        {
            VkDeviceSize off = 0;
            for (int k = 0; k < 2; k++)
            {
                Image& si = I.ShotImg[k];
                PassDesc pass;
                pass.Name = "menu-capture";
                pass.Color[0] = &si;
                pass.NumColor = 1;
                pass.Area = {{0, 0}, {si.Width, si.Height}};
                pass.Clear = true;
                pass.ClearValue[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
                sched.BeginPass(pass);
                DrawPanel one[2] {};
                one[k] = panels[k];
                sched.Record([one0 = one[0], one1 = one[1], batches, layout, vbuf, voff = vtx.Offset, ibuf,
                              drawAll](VkCommandBuffer cmd)
                {
                    const DrawPanel ps[2] = {one0, one1};
                    drawAll(cmd, ps, batches, layout, vbuf, voff, ibuf, true);
                });
                sched.Rec().Invalidate();
                sched.EndPass();
                sched.UseTransferSrc(si);
                sched.FlushBarriers();
                VkBufferImageCopy r {};
                r.bufferOffset = off;
                r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                r.imageExtent = {si.Width, si.Height, 1};
                sched.Rec().CopyImageToBuffer(si.Img, si.Layout, I.ShotBuf.Buf, 1, &r);
                off += (VkDeviceSize)si.Width * si.Height * 4;
            }
            sched.UseHostReadBuffer(I.ShotBuf.Buf);
            I.ShotTick = sched.CurrentTick();
        }
        else
            fprintf(stderr, "menu: capture images could not be made\n");
    }
}

bool MenuGfx::ReadScreens(VKRenderer& vk, int w, int h, std::vector<uint8_t>& rgba)
{
    Impl& I = *P;
    if (!On || !I.GpuOk || !I.FrozenValid || !I.WaitBuilt() || w <= 0 || h <= 0 || w > 1024 || h > 1024)
        return false;
    Scheduler& sched = vk.GetScheduler();
    Image target;
    Buffer buf;
    ImageDesc d;
    d.Format = VK_FORMAT_R8G8B8A8_UNORM;
    d.Width = (u32)w;
    d.Height = (u32)h * 2;
    d.Layers = 1;
    d.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (!sched.CreateImage(target, d))
        return false;
    if (!sched.CreateBuffer(buf, (VkDeviceSize)w * h * 2 * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true))
    {
        sched.DestroyImage(target);
        return false;
    }
    // the two DS screens, each box filtered into w x h, top over bottom
    Vtx v[8];
    for (int layer = 0; layer < 2; layer++)
    {
        const float y0 = (float)(layer * h), y1 = y0 + (float)h;
        const float fw = (float)I.Frozen.Width, fh = (float)I.Frozen.Height;
        const float prm[4] = {(float)layer, fw / (float)w, fh / (float)h, 0};
        const float xs[4] = {0, (float)w, 0, (float)w}, ys[4] = {y0, y0, y1, y1};
        const float us[4] = {0, fw, 0, fw}, vs[4] = {0, 0, fh, fh};
        for (int i = 0; i < 4; i++)
            v[layer * 4 + i] = Vtx {xs[i], ys[i], us[i], vs[i], 0xFFFFFFFFu, {prm[0], prm[1], prm[2], prm[3]}, KPicture};
    }
    StreamAlloc s = sched.Stream(sizeof(v), 64);
    memcpy(s.Ptr, v, sizeof(v));
    Push pc {};
    pc.Panel[0] = (float)w;
    pc.Panel[1] = (float)h * 2;
    VkDescriptorSet set = I.SetFor(I.Frozen.View, I.Linear, I.Grid.View);

    sched.UseSampled(I.Frozen);
    sched.UseSampled(I.Grid);
    PassDesc pass;
    pass.Name = "menu-thumb";
    pass.Color[0] = &target;
    pass.NumColor = 1;
    pass.Area = {{0, 0}, {(u32)w, (u32)h * 2}};
    pass.Clear = true;
    pass.ClearValue[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    sched.BeginPass(pass);
    {
        Recorder& r = sched.Rec();
        VkViewport vp {0, 0, (float)w, (float)h * 2, 0, 1};
        VkRect2D sc {{0, 0}, {(u32)w, (u32)h * 2}};
        const VkBuffer vb = sched.StreamBuffer();
        const VkDeviceSize vo = s.Offset;
        r.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, I.UiPipe);
        r.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, I.Layout, 0, 1, &set, 0, nullptr);
        r.BindVertexBuffers(0, 1, &vb, &vo);
        r.BindIndexBuffer(I.Indices.Buf, 0, VK_INDEX_TYPE_UINT16);
        r.SetViewport(0, 1, &vp);
        r.SetScissor(0, 1, &sc);
        r.PushConstants(I.Layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        r.DrawIndexed(12, 1, 0, 0, 0);
    }
    sched.EndPass();
    sched.UseTransferSrc(target);
    sched.FlushBarriers();
    VkBufferImageCopy rg {};
    rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    rg.imageExtent = {(u32)w, (u32)h * 2, 1};
    sched.Rec().CopyImageToBuffer(target.Img, target.Layout, buf.Buf, 1, &rg);
    sched.UseHostReadBuffer(buf.Buf);
    const u64 tick = sched.Submit();
    sched.Wait(tick);
    if (!buf.Coherent)
    {
        VkMappedMemoryRange mr {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        mr.memory = buf.Mem;
        mr.size = VK_WHOLE_SIZE;
        vkInvalidateMappedMemoryRanges(I.Ctx->Device, 1, &mr);
    }
    rgba.assign(buf.Map, buf.Map + (size_t)w * h * 2 * 4);
    for (size_t i = 3; i < rgba.size(); i += 4)
        rgba[i] = 255;
    sched.DestroyImage(target);
    sched.DestroyBuffer(buf);
    return true;
}

void MenuGfx::Shutdown(Scheduler* sched)
{
    Impl& I = *P;
    if (!I.Ctx)
        return;
    VkDevice dev = I.Ctx->Device;
    if (sched)
    {
        sched->WaitIdle();
        for (Image* img : {&I.Frozen, &I.FxShown, &I.Rests[0].Img, &I.Rests[1].Img, &I.Cells, &I.Grid, &I.Atlas[0], &I.Atlas[1], &I.ShotImg[0], &I.ShotImg[1]})
            if (*img)
                sched->DestroyImage(*img);
        for (Impl::Picture& p : I.Pictures)
            if (p.Img)
                sched->DestroyImage(p.Img);
        I.Bitmaps.clear();
        for (Image& img : I.Retired)
            sched->DestroyImage(img);
        if (I.Indices.Buf)
            sched->DestroyBuffer(I.Indices);
        if (I.ShotBuf.Buf)
            sched->DestroyBuffer(I.ShotBuf);
        sched->WaitIdle();
    }
    else
        vkDeviceWaitIdle(dev);
    for (VkPipeline p : {I.UiPipe, I.UiFxPipe, I.UiFlatPipe, I.CopyPipe, I.PicPipe, I.FxPicPipe, I.GlassPipe, I.CellsPipe, I.SmoothPipe})
        if (p)
            vkDestroyPipeline(dev, p, nullptr);
    for (VkPipeline p : I.ColourPipes)
        if (p)
            vkDestroyPipeline(dev, p, nullptr);
    for (VkShaderModule m : I.ColourMods)
        if (m)
            vkDestroyShaderModule(dev, m, nullptr);
    if (I.ColourLayout) vkDestroyPipelineLayout(dev, I.ColourLayout, nullptr);
    for (VkShaderModule m : I.Mods)
        if (m)
            vkDestroyShaderModule(dev, m, nullptr);
    if (I.Layout) vkDestroyPipelineLayout(dev, I.Layout, nullptr);
    if (I.SetLayout) vkDestroyDescriptorSetLayout(dev, I.SetLayout, nullptr);
    if (I.Pool) vkDestroyDescriptorPool(dev, I.Pool, nullptr);
    if (I.Nearest) vkDestroySampler(dev, I.Nearest, nullptr);
    if (I.Linear) vkDestroySampler(dev, I.Linear, nullptr);
    P.reset(new Impl);
    On = false;
}

}
