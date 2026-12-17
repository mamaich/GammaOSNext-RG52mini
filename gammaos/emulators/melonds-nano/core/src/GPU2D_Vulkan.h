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

// Vulkan port of GLRenderer2D (GPU2D_OpenGL.*). The CPU side logic (dirty
// tracking, config structs, vertex generation, order of operations) is kept
// identical to the GL renderer; only the GL calls are replaced.

#pragma once

#include <string>
#include <memory>
#include <optional>
#include <vector>
#include "VulkanSupport.h"
#include "GPU2D.h"

namespace melonDS
{
class VKRenderer;

class VKRenderer2D : public Renderer2D
{
public:
    VKRenderer2D(melonDS::GPU2D& gpu2D, VKRenderer& parent);
    ~VKRenderer2D() override;
    bool Init() override;
    void Reset() override;

    bool InitShaders();
    bool InitShaders(VKRenderer2D& other);
    void DeleteShaders();

    void PostSavestate();

    void SetScaleFactor(int scale);
    void WarmUpPasses();

    void DrawScanline(u32 line) override;
    void DrawSprites(u32 line) override;
    void VBlank() override;
    void VBlankEnd() override;

private:
    friend class VKRenderer;
    VKRenderer& Parent;

    int ScaleFactor {};
    int ScreenW {}, ScreenH {};

    // shader modules, layouts and pipelines: created by InitShaders(),
    // shared with the other 2D renderer by InitShaders(other)
    enum
    {
        Shader_LayerPreVS = 0,
        Shader_LayerPreFS,
        Shader_SpritePreVS,
        Shader_SpritePreFS,
        Shader_SpriteVS,
        Shader_SpriteFS,
        Shader_CompositorVS,
        Shader_CompositorFS,
        Shader_CompositorResolveFS,
        Shader_CompositorApplyFS,
        Shader_ResolveCS,
        Shader_CompositorDualResolveFS,
        Shader_CompositorDualApplyFS,
        Shader_Count
    };
    VkShaderModule Shaders[Shader_Count] {};

    VkDescriptorSetLayout LayerPreSetLayout[2] {};
    VkPipelineLayout LayerPreLayout {};
    VkPipeline LayerPrePipeline {};

    VkDescriptorSetLayout SpritePreSetLayout[2] {};
    VkPipelineLayout SpritePreLayout {};
    VkPipeline SpritePrePipeline {};

    // the three sprite draws of DoRenderSprites(), one pipeline per GL
    // colour mask / depth state combination
    enum
    {
        SpritePipe_MosaicTransparent = 0,   // att0 none, att1 G|A, no depth
        SpritePipe_Window,                  // att0 none, att1 B, no depth
        SpritePipe_Final,                   // att0 RGBA, att1 R|G|A, depth LESS + write
        SpritePipe_Count
    };
    VkDescriptorSetLayout SpriteSetLayout[2] {};
    VkPipelineLayout SpriteLayout {};
    VkPipeline SpritePipelines[SpritePipe_Count] {};

    VkDescriptorSetLayout CompositorSetLayout[2] {};
    VkPipelineLayout CompositorLayout {};
    VkPipeline CompositorPipeline {};

    // hybrid compositor: the resolve pass shares the compositor layout (its
    // binding 1 holds the sResolveTable), the apply pass adds the resolve
    // image as binding 9. One resolve pipeline per variant (2DResolveFS
    // kVariant): bit 0 mosaic, bit 1 hi-res source, bit 2 rotscale/bitmap
    // or clamping BG, bit 3 (only with bit 1) the source is a display
    // capture shown by sprites
    enum { ResolveVariants = 16 };
    static bool ResolveVariantUsed(int v) { return !(v & 8) || (v & 2); }
    VkPipeline ResolvePipelines[ResolveVariants] {};
    // the resolve of fewer lines than this as a compute dispatch, which has
    // a much smaller fixed cost than a render pass but costs more per pixel
    // (MELONDS_VK_RESOLVECS=<lines>, 0: always the pass): set 0 the table,
    // set 1 BGLayerTex[0..3], OBJLayerTex, MosaicTex, the two results as
    // storage images and PalTex_BG; push constant: first line
    int ResolveCSLines = 48;
    VkDescriptorSetLayout ResolveCSSetLayout[2] {};
    VkPipelineLayout ResolveCSLayout {};
    VkPipeline ResolveCSPipelines[ResolveVariants] {};
    VkDescriptorSetLayout CompositorApplySetLayout[2] {};
    VkPipelineLayout CompositorApplyLayout {};
    VkPipeline CompositorApplyPipeline {};
    // the same pair of passes for two hi-res sources at once (RenderDual()):
    // the resolve built with every variant bit, on the compositor layout,
    // and its apply pass with DualTex as binding 9 and a line's values as
    // push constants, one pipeline per source pair and stacking order
    // (2DCompositorFS kDualPair)
    enum { DualPairs = 6 };
    VkPipeline DualResolvePipeline {};
    VkPipelineLayout DualApplyLayout {};
    VkPipeline DualApplyPipeline[DualPairs] {};

    // base index for a BG layer within the BG texture arrays
    // based on BG type and size
    const u8 BGBaseIndex[4][4] = {
        {2, 10, 6, 14},     // text mode
        {0, 4, 16, 20},     // rotscale
        {0, 4, 12, 16},     // bitmap
        {18, 19, 12, 16},   // large bitmap
    };

    Vulkan::Image VRAMTex_BG;
    Vulkan::Image VRAMTex_OBJ;
    Vulkan::Image PalTex_BG;
    Vulkan::Image PalTex_OBJ;

    // owned by the renderer that ran InitShaders(), shared with the other one
    Vulkan::Image MosaicTexOwn;
    Vulkan::Image* MosaicTex = nullptr;

    // stands in for GL texture object 0 (a BG layer that was never assigned):
    // sampling it gives (0,0,0,1) like an incomplete GL texture
    Vulkan::Image NullTex;

    // created the first time a BG gets the slot (EnsureBGSlot()): a game
    // uses a few of the sizes, and each engine holds 21 MB of all of them
    Vulkan::Image AllBGLayerTex[22];
    u16 BGSlotSize[22][2] {};
    bool EnsureBGSlot(int slot);
public:
    // see VKRenderer::WarmRecord()
    void WarmRecord(std::string& out, char engine);
    // creates the slot's texture ahead of the game; true when it was new
    bool WarmBGSlot(int slot);
    // creates the slot's extra texture alt (0 based) ahead of the game,
    // without handing it to the config cache; true when it was new
    bool WarmBGAlt(int slot, int alt);
private:

    Vulkan::Image* BGLayerTex[4] {};

    Vulkan::Image SpriteTex;

    Vulkan::Image OBJLayerTex;
    Vulkan::Image OBJDepthTex;

    Vulkan::Image OutputTex;

    // per DS pixel compositor result and blend program for the hi-res source
    Vulkan::Image ResolveTex;
    // the same pass's colour for a transparent source (the 6 bit result << 2)
    // as RGBA8: where no line has a hi-res source the readers only need that
    // colour, and a normalised fetch of it costs much less per output pixel
    // than a texelFetch of the 64 bit integer program. Alpha: role != 0
    Vulkan::Image ResolveColorTex;
    // RenderDual(): per DS pixel the program of each of the two hi-res
    // sources (four words), written and read inside one RenderScreen()
    Vulkan::Image DualTex;

    // fused output (VKRenderer::ComposeFused(), the fused display capture):
    // per line, the hi-res source of the compositor chunk the line was drawn
    // in. S0 = (source BG, -1 for none or 4 for "use OutputTex", BG type,
    // tile offset, map offset), S1 = (BG width, BG height, clamp, 1 when the
    // line was cleared and OutputTex holds it for display capture).
    // A display capture shown by sprites (SpriteSource): S0 = (5, 8, capture
    // layer, the capture row of screen line 0), S1 = (256, 256, 0, 0) and
    // SprX the capture column of screen column 0.
    // Plain (a capture source only, see PlainSourceSection()): 1 every DS
    // pixel of the line shows either its resolve colour or, where the resolve
    // put the source on top, the source subpixel as it is; 2 besides, the
    // source is on top at every DS pixel and every subpixel the line reads of
    // it is opaque, so the line shows the source subpixels as they are.
    struct sFusedSrc
    {
        s32 S0[4];
        s32 S1[4];
        s32 SprX;
        s32 Plain;
    };
    sFusedSrc FusedSrc[192] {};

    u16* SpritePreVtxData {};
    u16* SpriteVtxData {};

    // GL state DoRenderSprites() sets before each RenderSprites() call:
    // the colour mask / depth combination and uRenderTransparent
    int SpritePipe {};
    s32 SpriteRenderTransparent {};

    // std140 compliant config struct for the layer shader
    struct sLayerConfig
    {
        u32 uVRAMMask;
        u32 __pad0[3];
        struct sBGConfig
        {
            u32 Size[2];
            u32 Type;
            u32 PalOffset;
            u32 TileOffset;
            u32 MapOffset;
            u32 Clamp;
            u32 __pad0[1];
        } uBGConfig[4];
    } LayerConfig {};

    struct sSpriteConfig
    {
        u32 uVRAMMask;
        u32 __pad0[3];
        s32 uRotscale[32][4];
        struct sOAM
        {
            s32 Position[2];
            s32 Flip[2];
            s32 Size[2];
            s32 BoundSize[2];
            u32 OBJMode;
            u32 Type;
            u32 PalOffset;
            u32 TileOffset;
            u32 TileStride;
            u32 Rotscale;
            u32 BGPrio;
            u32 Mosaic;
        } uOAM[128];
    } SpriteConfig {};
    int NumSprites {};
    bool SpriteUseMosaic {};

    struct sScanlineConfig
    {
        struct sScanline
        {
            s32 BGOffset[4][4];     // really [4][2]
            s32 BGRotscale[2][4];
            u32 BackColor;          // 96
            u32 WinRegs;            // 100
            u32 WinMask;            // 104
            u32 __pad0[1];
            s32 WinPos[4];
            u32 BGMosaicEnable[4];
            s32 MosaicSize[4];
        } uScanline[192];
    } ScanlineConfig {};

    struct sSpriteScanlineConfig
    {
        s32 uMosaicLine[192] {};
    } SpriteScanlineConfig {};

    struct sCompositorConfig
    {
        u32 uBGPrio[4] {};
        u32 uEnableOBJ {};
        u32 uEnable3D {};
        u32 uBlendCnt {};
        u32 uBlendEffect {};
        u32 uBlendCoef[4] {};
    } CompositorConfig {};

    // The GL uniform buffers. Their content is the CPU struct as of the last
    // point GL uploaded it; it is copied into the stream ring the first time a
    // draw of the current submission needs it after such an upload, and the
    // draw binds it at that dynamic offset.
    struct StreamedUBO
    {
        u64 Tick = 0;           // 0 = needs a fresh copy
        VkDeviceSize Offset = 0;
    };
    StreamedUBO LayerConfigUBO;
    StreamedUBO SpriteConfigUBO;
    StreamedUBO ScanlineConfigUBO;
    StreamedUBO SpriteScanlineConfigUBO;
    StreamedUBO CompositorConfigUBO;

    // what the resolve pass (2DResolveFS ubResolveTable) reads: the per draw
    // and per line work of the compositor done once on the CPU
    struct sResolveTable
    {
        u32 Flags[4];           // fetch/OBJ/rotscale/clamp bits, BLDCNT, effect
        u32 BGKey[4];           // (stack position + 2) << 18
        u32 BGWrap[4];          // texture width - 1 | (height - 1) << 16
        u32 BGSize[4];          // clamp size, width | height << 16
        u32 BGPal[4];           // PalTex_BG row of the BG's palettes (index textures)
        s32 Coef[4];            // EVA, EVB, EVY
        s32 Src[4];             // hi-res source: stack position, mask, 3D
        u32 SrcTop[4][4];       // program of an opaque source on top: prog0 bits, k mul/add
        s32 Line[192 * 6][4];   // per line: misc, text offsets, BG0-3 exact path
        // read by the two source build of the shader only (RenderDual())
        s32 Src2[4];            // second hi-res source, as Src
        u32 SrcTop2[4][4];      // and its SrcTop
    } ResolveTable {};
    // fills the table for lines ystart..yend, returns the pipeline variant
    // (`indexed`: the BGs whose texture holds palette indices)
    int BuildResolveTable(int ystart, int yend, int src, Vulkan::Image* const* bgtex, u8 indexed);

    VkDeviceSize StreamUBO(StreamedUBO& ubo, const void* data, size_t size);
    // the same for ubScanlineConfig, of which a draw only reads its own lines:
    // the whole UBO is allocated, rows first..first+count of it copied
    VkDeviceSize StreamScanlineRows(int first, int count);
    VkDeviceSize StreamVertices(const void* data, size_t size);

    int LastLine {};

    bool UnitEnabled {};

    u32 DispCnt {};
    u8 LayerEnable {};
    u8 OBJEnable {};
    u8 ForcedBlank {};
    u16 BGCnt[4] {};
    u16 BlendCnt {};
    u8 EVA {}, EVB {}, EVY {};

    u32 BGVRAMRange[4][4] {};

    bool LayerConfigDirty {};

    int LastSpriteLine {};
    u16 OAM[512] {};

    u32 SpriteDispCnt {};
    bool SpriteConfigDirty {};
    bool SpriteDirty {};

    u16 TempPalBuffer[256 * (1 + (4*16))] {};

    bool IsScreenOn();

    bool LineChangesNothing();
    void UpdateAndRender(int line);

    void UpdateScanlineConfig(int line);
    void UpdateLayerConfig();
    void UpdateOAM(int ystart, int yend);
    void UpdateCompositorConfig();

    void PrerenderSprites();
    // renders the pixels of the BG's texture (BGLayerEntry) that read VRAM
    // blocks marked in bgDirty or changed since it was rendered; every
    // pixel when it holds another config
    void PrerenderLayer(int layer, const NonStupidBitField<1024>& bgDirty);
    // the dirty part of a layer as horizontal bands; false when the whole
    // layer should be rendered (mostly dirty, unless `exact`)
    bool DirtyLayerBands(int layer, const NonStupidBitField<1024>& bgDirty, std::vector<VkRect2D>& bands,
                         bool exact = false);

    // The BG VRAM bytes the GPU copy (VRAMTex_BG) holds. Games often rewrite
    // VRAM with the bytes already there (a map or tile set copied again every
    // frame); a block written that way is marked dirty but reads the same, so
    // it needs no upload and no layer pixel that reads it changes.
    std::unique_ptr<u8[]> BGVRAMCopy;
    bool BGVRAMCopyValid = false;
    // clears the dirty bit of every block in [0, nblocks) whose bytes match
    // BGVRAMCopy and copies the bytes of the blocks that really changed
    void DropUnchangedBGBlocks(u64* dirty, u32 nblocks);

    // The same for the OBJ VRAM the GPU copy (VRAMTex_OBJ) holds: a game
    // streaming sprite tiles while the screen is drawn marks blocks dirty on
    // every line, and each dirty line uploads them and prerenders every sprite
    // again, even when the bytes it wrote were already there.
    std::unique_ptr<u8[]> OBJVRAMCopy;
    bool OBJVRAMCopyValid = false;
    void DropUnchangedOBJBlocks(u64* dirty, u32 nblocks);
    // the palettes PalTex_OBJ holds (standard and extended), so a sprite
    // prerender with unchanged palettes does not upload them again
    u16 OBJPalCopy[256 * (1 + 16)] {};
    bool OBJPalCopyValid = false;
    // OBJPalCopy's extended part is known to equal the flat OBJ extended
    // palette while GPU::OBJExtPalFlatGen of this engine is still this
    bool OBJExtPalKnown = false;
    u32 OBJExtPalGen = 0;
    // what UpdateOAM() read besides the OAM copy when the last prerender
    // built SpriteConfig: with the same values (and the OAM copy not taken
    // again since, which SpriteDirtyOther stands for) it builds the same
    // config again
    struct sSpriteBuildInputs
    {
        u32 DispCnt;
        int CaptureInfo[16];
        bool MosaicSize;
    };
    sSpriteBuildInputs SpriteBuildInputs {};
    bool SpriteBuildInputsValid = false;
    void ReadSpriteBuildInputs(sSpriteBuildInputs& in) const;
    // SpriteDirty was set by OBJ VRAM writes alone (no OAM, sprite config or
    // DISPCNT change), and the blocks they changed since the last prerender
    bool SpriteDirtyOther = true;
    NonStupidBitField<512> SpriteVRAMChanged;
    // true when a sprite prerender now would write what SpriteTex holds: the
    // sprite config and palettes it would use are the ones it was last
    // rendered with and no sprite reads a changed VRAM block
    bool SpritePrerenderUnchanged();
    std::unique_ptr<sSpriteConfig> SpriteConfigScratch;

    // VRAM blocks that changed since their GPU copy was last uploaded. Only
    // the prerender passes read VRAMTex_BG and VRAMTex_OBJ, so a block is
    // uploaded right before the next prerender (or at VBlank) instead of on
    // every line that writes it: a game streaming tiles while the screen is
    // drawn then costs one copy, not one per line. The flat VRAM only changes
    // where the dirty state is derived, so the upload sends what the per line
    // uploads would have left in the copy.
    NonStupidBitField<1024> PendingBGUpload;
    NonStupidBitField<512> PendingOBJUpload;
    // uploads every 1 KB row of `img` holding a block marked in `blocks`
    // (the first `nblocks` bits) in one copy and clears the marks
    void UploadVRAMRows(Vulkan::Image& img, u64* blocks, u32 nblocks, const u8* vram);
    void FlushBGUpload();
    void FlushOBJUpload();

    // The palettes PalTex_BG holds (standard, then the 64 extended ones): a
    // palette written with the colours already there (games copy the
    // extended palettes again every frame) changes nothing. The layer
    // textures hold palette indices (2DLayerPreFS), the compositor and the
    // resolve pass read PalTex_BG for the colours, so a palette change
    // re-renders no layer; the lines composited before it read the
    // palettes as they were (their section goes out first), and the
    // upload follows (UploadBGPalettes()).
    u16 BGPalCopy[256 * (1 + (4*16))] {};
    bool BGPalCopyValid = false;
    // clears the BG palette dirty bit and the extended palette dirty bits of
    // the palettes that match BGPalCopy
    void DropUnchangedBGPalettes(NonStupidBitField<64>& extPalDirty);
    // uploads the BG palettes that changed (the standard one, the extended
    // ones by dirty bit) into PalTex_BG
    void UploadBGPalettes(bool stdDirty, u64 extDirty);
    // a DS colour as PalTex_BG holds it: the 6 bit channels the layer
    // stacking works with (red | green << 6 | blue << 12), each twice the 5
    // bit value, green plus the colour's top bit
    static u32 BGPalWord(u16 c)
    {
        const u32 r = c & 0x1F, g = (c >> 5) & 0x1F, b = (c >> 10) & 0x1F;
        return (r << 1) | (((g << 1) | (c >> 15)) << 6) | (b << 13);
    }
    u32 BGPalWords[256 * (1 + (4*16))] {};

    // true when UpdateLayerConfig() now would build another layer config
    // (the capture blocks a bitmap layer shows can change without a register
    // write); the current config is kept either way
    bool LayerConfigWouldChange();
    // true when a line in [ystart, yend), composited from the layer textures
    // as they are now with the BGs in `enable` on, reads a texel of `target`
    // inside one of `bands`
    bool PendingLinesRead(const Vulkan::Image* target, const std::vector<VkRect2D>& bands,
                          int ystart, int yend, u8 enable);
    // true when line `line` of BG `bg` fetches a texel inside one of `bands`
    // of its texture (tw x th), from ScanlineConfig as the compositor does
    bool LineReadsBands(int bg, const std::vector<VkRect2D>& bands, s32 tw, s32 th, int line) const;
    std::vector<VkRect2D> LineBands;
    // BGs whose prerender waits because no line reads their texture (BGs
    // that are off, BGs on the line journal). The texture keeps its content
    // and its entry keeps collecting the VRAM changes; the BG is rendered at
    // the first line that reads it again
    u8 DeferredPre = 0;

    // Line journal. A bitmap (direct colour, or 256 colours) on BG2 or BG3
    // drawn without rotation (PC 0: every line reads one bitmap row) that the
    // game rewrites
    // while the screen is drawn would need a section, and a prerender, per
    // line. Instead each line from the first such change on keeps the bytes
    // of the row it reads as they are at that line (JournalBytes), and its
    // ScanlineConfig points the BG at row `line` of LineTex, which the
    // regular prerender shader renders from those bytes (JournalTex, one row
    // of width * bytes per pixel per line) once per section, right before the
    // section is composited with LineTex bound in place of the layer
    // texture. The same shader on the same bytes: the same texels. A
    // section never mixes journaled lines and lines reading the layer
    // texture. The journal goes on into the next frame while the game keeps
    // changing the bitmap. A 256 colour journal holds palette indices like
    // the layer texture, looked up by the compositor as before.
    u8 JournalMask = 0;             // BGs (bit 2, 3) journaled from this line on
    u8 JournalKeep = 0;             // BGs that start the next frame journaled
    u8 JournalLine[192] {};         // per line, the BGs it reads from LineTex
    u32 JournalW[2] {}, JournalH[2] {};
    u32 JournalType[2] {};          // the bitmap type journaled (4 or 5)
    static u32 JournalBpp(u32 type) { return (type == 5) ? 2 : 1; }
    int JournalChanges[2] {};       // lines this frame a VRAM change hit the BG on
    std::unique_ptr<u8[]> JournalBytes[2];
    Vulkan::Image JournalTex[2];    // R8_UINT 1024 x 384
    Vulkan::Image LineTex[2];       // the layer's format, width x 256
    bool JournalEligible(int bg, int line) const;
    bool JournalStart(int bg);
    void JournalCapture(int bg, int line);
    void RenderJournal(int bg, int ystart, int yend);
    // A journal section whose bytes, layer config and images are the ones its
    // rows of LineTex were last drawn from is not uploaded and drawn again
    // (MELONDS_VK_JOURNALKEEP=0: always). JournalDrawn: the bytes JournalTex
    // holds, valid per 1K row; JournalLineKept: the row of LineTex holds the
    // line drawn from them with JournalKeptCfg; the two images as they were
    // left ([0] JournalTex, [1] LineTex)
    bool KeepJournal = true;
    std::unique_ptr<u8[]> JournalDrawn[2];
    bool JournalRowValid[2][384] {};
    bool JournalLineKept[2][192] {};
    sLayerConfig JournalKeptCfg[2] {};
    VkImage JournalKeptImg[2][2] {};
    u64 JournalKeptSerial[2][2] {};

    // Prerendered layer textures, a few per texture slot (AllBGLayerTex[n]
    // and up to kBGTexAlts more of its size), each holding the layer as
    // rendered with one config. A game that switches a layer between configs
    // during the frame (another map or tile base for a few lines, say)
    // finds the texture of the config it switches back to still there,
    // instead of rendering the whole layer again on every switch. An entry
    // keeps the VRAM blocks that changed since it was rendered, and a reuse
    // renders the pixels that read a changed block. The texture holds
    // palette indices, so the palettes and the extended palette switch
    // (Cfg.PalOffset) are no part of what it was rendered with.
    static constexpr int kBGTexAlts = 2;
    struct BGTexEntry
    {
        Vulkan::Image* Tex = nullptr;
        bool Valid = false;
        sLayerConfig::sBGConfig Cfg {};
        u32 VRAMMask = 0;
        u64 LastUse = 0;
        NonStupidBitField<1024> VRAMChanged;
        bool Changed = false;       // VRAMChanged has a bit set
        // What PrerenderLayer() knows about the texture's rows, in groups of
        // eight (RowSerial: the texture's serial these belong to; another
        // serial: nothing is known). RowVer: the serial of the last pass that
        // drew the group. RowEmpty (text layers): every texel of the group
        // is transparent.
        u64 RowSerial = 0;
        u64 RowVer[128] {};
        u64 RowEmpty[2] {};
    };
    // the same texture content: every field but the palette rows
    static bool SameTexConfig(const sLayerConfig::sBGConfig& a, const sLayerConfig::sBGConfig& b)
    {
        return (a.Size[0] == b.Size[0]) && (a.Size[1] == b.Size[1]) && (a.Type == b.Type) &&
               (a.TileOffset == b.TileOffset) && (a.MapOffset == b.MapOffset) && (a.Clamp == b.Clamp);
    }
    BGTexEntry BGTexCache[22][1 + kBGTexAlts];
    // Created the first time the config cache wants one (an image a warm
    // start made ahead is only taken then, so the cache picks the same
    // entries either way)
    Vulkan::Image AltBGLayerTex[22][kBGTexAlts];
    bool AltBGWarm[22][kBGTexAlts] {};  // made by a warm start, cleared, never used
    bool CreateBGAlt(int slot, int alt);
    u64 BGTexUseCounter = 0;
    size_t AltBGLayerBytes = 0;
    // the slot UpdateLayerConfig() picked for each BG (-1: none yet), and the
    // entry BGLayerTex[i] is (nullptr for a 3D or capture BG)
    int BGLayerSlot[4] = {-1, -1, -1, -1};
    BGTexEntry* BGLayerEntry[4] {};
    // points BGLayerTex[] at the entry holding each BG's config, or at the
    // one to render it into (`dirty`: the BGs rendered now, the others keep
    // theirs while it holds their config); returns the BGs whose entry
    // changed
    u8 SelectLayerTextures(u8 dirty);
    // the palettes a BG's colours come from when it is composited: 256
    // colour tiles with an extended palette slot read its 16 palettes, the
    // others but a direct colour bitmap the standard one
    static bool UsesExtPalette(const sLayerConfig::sBGConfig& cfg)
    {
        return ((cfg.Type == 1) || (cfg.Type == 3)) && (cfg.PalOffset > 0);
    }
    static bool UsesStdPalette(const sLayerConfig::sBGConfig& cfg)
    {
        return (cfg.Type <= 4) && !UsesExtPalette(cfg);
    }
    // the BG's texture holds palette indices the compositor looks up
    static bool IndexedLayer(const sLayerConfig::sBGConfig& cfg)
    {
        return cfg.Type <= 4;
    }
    std::vector<VkRect2D> PrerenderBands;

    // What DirtyLayerBands() keeps per BG so a call costs what changed
    // instead of a walk over every map entry of the layer. The index knows,
    // for the layer config it was built for, which VRAM block each tile
    // cell reads its tile from (TileBlock, from the map entry as the layer
    // shader reads it), the cells each 512 byte piece of the map covers (MapPieces) and
    // the cells reading each tile block (BlockStart/BlockCells). It is
    // brought up to date with the map at every call from Stale, the blocks
    // that changed since the cells reading their map entry were indexed
    // (every bgDirty is added to it, like the entries' VRAMChanged). A
    // bitmap needs no index: its rows are address arithmetic.
    //
    // The per row spans of the last result are kept with the dirty sets
    // they were computed for (SnapDirty): a call with a superset of it,
    // whose index changes since are all in its dirty set (StaleSinceSnap),
    // adds the cells reading the new blocks to the spans instead of
    // starting over. The spans are a monotone function of the set (a cell
    // is dirty when any block it reads is), so that gives the same spans as
    // a fresh walk.
    struct LayerBandIndex
    {
        bool Valid = false;
        sLayerConfig::sBGConfig Cfg {};
        u32 VRAMMask = 0;
        u32 Rows = 0, Cols = 0, RowH = 1, Bpp = 1;
        bool Bitmap = false;
        std::vector<u16> TileBlock;
        struct MapPiece
        {
            u32 Addr;           // first map byte of the piece
            u16 Block;
            u16 R0, R1, C0, C1; // the cells it holds the map entries of
        };
        std::vector<MapPiece> MapPieces;
        std::vector<u32> BlockStart;
        std::vector<u16> BlockCells;
        bool CellsValid = false;
        NonStupidBitField<1024> Stale;

        bool SpanValid = false;
        NonStupidBitField<1024> SnapDirty;
        NonStupidBitField<1024> StaleSinceSnap;
        std::vector<s16> X0, X1;
        u32 Total = 0;
    };
    LayerBandIndex LayerBands[4];
    void BuildLayerBandIndex(LayerBandIndex& ix, const sLayerConfig::sBGConfig& cfg);
    // reads the map entries in the stale pieces again; true when a cell's
    // tile block changed
    bool RefreshLayerBandIndex(LayerBandIndex& ix);
    void BuildLayerBandCells(LayerBandIndex& ix);
    // adds the cells reading a block of `blocks` or a palette of `pals` to
    // the spans
    void AddLayerBandSpans(LayerBandIndex& ix, const NonStupidBitField<1024>& blocks);
    // the walk over every cell the index replaces, kept for
    // MELONDS_VK_BANDCHECK=1 which compares both on every call
    bool DirtyLayerBandsWalk(int layer, const NonStupidBitField<1024>& bgDirty,
                             std::vector<VkRect2D>& bands, bool exact);
    // the entries of BGTexCache holding a rendered layer, one bit per
    // entry (slot * 4 + k), so the VRAM changes of a line reach only them
    u64 ValidEntries[2] {};
    static constexpr u32 EntryBit(int slot, int k) { return (u32)slot * 4 + (u32)k; }
    void SetEntryValid(const BGTexEntry* e, bool valid);
    // The changes of a line go to the bound entries (BGLayerEntry) at once
    // and to the others when they are next looked at: SelectLayerTextures()
    // is the only reader of an unbound entry's VRAMChanged and the only
    // place an entry changes between bound and unbound, so it hands them
    // what collected here first
    NonStupidBitField<1024> PendingUnbound;
    void FlushUnboundChanges();
    // what the current LayerConfig, BGVRAMRange and BGLayerSlot were built
    // from: UpdateLayerConfig() run again on the same inputs leaves them as
    // they are, so LayerConfigWouldChange() answers from the comparison
    struct sLayerConfigInputs
    {
        bool Valid = false;
        u32 DispCnt = 0;
        u16 BGCnt[4] {};
        int CaptureInfo[32] {};
    } LayerConfigInputs;
    void ReadLayerConfigInputs(sLayerConfigInputs& in) const;

    void DoRenderSprites(int line);
    void RenderSprites(bool window, int ystart, int yend);
    bool SpritesDrawAny(int ystart, int yend) const;

    // Sections whose result is in the target already are not drawn again
    // (MELONDS_VK_2DKEEP=0 turns it off). Every input is compared: the
    // configs, and the images read by their Serial (it changes with every
    // write). The rows of a kept result must not have been written since,
    // so the targets' own Serials are checked too.
    bool KeepResults = true;
    // DS resolution resolve: per line, the inputs it was last drawn with
    struct sResolveKey
    {
        sLayerConfig Layer;
        sCompositorConfig Comp;
        VkImage BGImg[4];
        VkSampler BGSampler[4];
        u64 BGSerial[4];
        VkImage OBJImg;
        u64 OBJSerial;
        VkImage MosaicImg;
        u64 MosaicSerial;
        VkImage PalImg;
        u64 PalSerial;
        s32 Config;
        s32 Pad;
    };
    std::vector<sResolveKey> ResolveKeys;
    s32 ResolveLineKey[192];
    sScanlineConfig::sScanline ResolveLineRow[192];
    // The versions of what a line's pixels are made from, per line instead
    // of per image (MELONDS_VK_RESOLVEROWS=0: the images' serials, as the
    // key held them): for each BG the version of the texture row a text
    // layer shows on the line (BGTexEntry::RowVer; the texture's serial for
    // a layer whose rows are not known or that reads more than one row), 0
    // for a BG the line does not fetch; then the version of the sprite
    // layer's row (OBJLineVer). A layer drawn again in a few rows (text
    // printed into a box, a sprite that moved) leaves the other lines kept.
    struct sLineStamp { u64 V[5]; };
    sLineStamp ResolveLineStamp[192] {};
    sLineStamp ResolveAltStamp[192] {};
    sLineStamp LineStampScratch[192] {};
    bool KeepRows = true;
    // the sprite layer's rows: the serial of the last pass that could change
    // the row (it held a sprite before or holds one now); valid with OBJSerial
    u64 OBJLineVer[192] {};
    // A sprite pass draws its band again whenever any sprite input changed,
    // and every row that holds a sprite took a new version then: the
    // resolve and the output drew those rows again (Solatorobo's deck: the
    // map on the sub screen, one blinking marker, every row each frame).
    // With KeepOBJRows a row only takes one when what its sprites are drawn
    // from changed: OBJRowSignatures() folds, per sprite on the row in OAM
    // order, its OAM entry, its rotscale group and the version of its
    // prerendered texels (a capture sprite: the capture layers' serials),
    // with the row's sprite mosaic and the OBJ window bit. Two independent
    // 64 bit lanes. MELONDS_VK_OBJROWS=0: every row as before
    bool KeepOBJRows = true;
    // per row of VRAMTex_OBJ, a serial of its last upload; the same for PalTex_OBJ
    u64 OBJTexRowVer[256] {};
    u64 OBJPalVer = 0;
    // per sprite slot of SpriteTex: what the prerender drew it from (its
    // addressing, the bytes of VRAM and of the palette it read) and a
    // version that changes with that (NoteSpriteSlots()); the bytes are
    // hashed again only when a row of VRAMTex_OBJ they lie in was uploaded
    // since (SpriteSlotSeen) or the addressing changed
    u64 SpriteSlotSig[128][2] {};
    u64 SpriteSlotVer[128] {};
    u64 SpriteSlotBytes[128][2] {};
    u64 SpriteSlotAddr[128][2] {};
    u64 SpriteSlotSeen[128] {};
    // per row: the signature its sprites were last drawn with
    u64 OBJRowSigs[192][2] {};
    bool OBJRowSigValid[192] {};
    u64 OBJRowSigScratch[192][2] {};
    void NoteSpriteSlots();
    void OBJRowSignatures(int ystart, int yend);
    void ForgetOBJRows();
    sLineStamp LineStamp(int l, int src, Vulkan::Image* const* bgtex) const;
    // the texture row group a text BG shows on line l when its rows are
    // known (-1: not a plain text layer, journaled, or rows unknown)
    int TextRowGroup(int bg, int l, const Vulkan::Image* tex) const;
    void MarkLayerRows(int layer, BGTexEntry* e, u64 before, bool partial, const std::vector<VkRect2D>& bands);
    u64 ResolveSerial[2] {};
    // The whole frame resolve result made before the last one, for frames
    // that alternate between two layer setups (a BG shown every other
    // frame): a whole frame resolve that the current images do not hold but
    // these do swaps the two pairs instead of drawing. ResolveAlt: of these
    // images, its key, line rows and the image serials it was made with.
    // MELONDS_VK_RESOLVEALT=0 keeps the one result only.
    Vulkan::Image ResolveTexAlt;
    Vulkan::Image ResolveColorTexAlt;
    bool ResolveAltValid = false;
    bool NoResolveAlt = false;
    // the two pairs also trade places at the first chunk of a frame
    // resolved in chunks (MELONDS_VK_RESOLVEALTCHUNK=0: whole frames only)
    bool ChunkAlt = true;
    bool ResolveWholeOtherKey(s32 keyidx) const;
    sResolveKey ResolveAltKey;
    sScanlineConfig::sScanline ResolveAltRow[192];
    u64 ResolveAltSerial[2] {};
    // the pair made the current one held a whole frame of one key: it moves
    // to the alternative slot, which the current one becomes (hit: the
    // alternative's result is the requested one)
    void SwapResolveSlots(bool hit, s32 keyidx);
    // OBJ layer rows holding the clear of a sprite pass that drew nothing
    bool OBJLineClear[192];
    u64 OBJSerial[2] {};
    // OBJ layer rows holding the sprites as a pass with OBJHeld's inputs
    // draws them: a pass whose inputs are those again leaves the rows alone
    // (MELONDS_VK_OBJKEEP=0: draws). Everything the sprite shaders read is in
    // there: the sprites, the rotscale table, the mosaic lines when a sprite
    // uses them, the window pass switch, and by Serial the prerendered
    // sprites and (for the capture sprites) the capture layers
    bool KeepOBJ = true;
    struct sOBJHeld
    {
        int Num = -1;
        bool UseMosaic = false, Window = false, Capture = false;
        u32 VRAMMask = 0;
        s32 Rotscale[32][4] {};
        sSpriteConfig::sOAM OAM[128] {};
        sSpriteScanlineConfig Mosaic {};
        VkImage SpriteImg = VK_NULL_HANDLE;
        u64 SpriteSerial = 0;
        u64 CaptureSerial[2] {};
    };
    std::unique_ptr<sOBJHeld> OBJHeld;
    bool OBJLineHeld[192] {};
    // false: the rows hold what OBJHeld describes no longer
    bool OBJHeldMatches();
    void OBJHeldStore();
    // per line, a value that changes whenever the line's rows of the resolve
    // images may hold other texels (Scheduler::NextSerial(); the fused
    // output compares it, see VKRenderer::ComposeFused()), and the values of
    // the alternative pair
    u64 ResolveLineVer[192] {};
    u64 ResolveAltVer[192] {};
    void NewResolveVersions(int ystart, int yend);
    // What the resolve of a line does not read is left out of the comparison
    // (MELONDS_VK_RESOLVENARROW=0: everything is compared):
    // - the offsets and matrix of a BG that is not fetched, or that clamps
    //   and has no texel inside the layer on the line (ResolveRow() zeroes
    //   them): a layer parked off screen keeps animating there;
    // - the blend coefficients on a line where no blend can apply: no first
    //   target can be on top and no semi-transparent sprite is on the line
    //   (ResolveLineRel: they may apply; ResolveLineCoef: the ones the row
    //   was drawn with).
    bool KeepNarrow = true;
    u32 ResolveLineCoef[192][3] {};
    bool ResolveLineRel[192] {};
    u32 ResolveAltCoef[192][3] {};
    bool ResolveAltRel[192] {};
    // the line's row as the resolve reads it, and whether the blend
    // coefficients can matter on it (src: the hi-res source BG or -1)
    bool ResolveRow(int l, int src, sScanlineConfig::sScanline& row, Vulkan::Image* const* bgtex) const;
    // a BG that clamps has no texel inside the layer on the line
    bool ClampedOutside(int bg, int l) const;
    // lines a sprite covers, and a semi-transparent one (bit per line)
    u64 SpriteLines[2][3] {};
    // the same for what the rows of the OBJ layer hold, from the sprites
    // each sprite pass drew (set: the row may hold one)
    u64 OBJRowSprites[2][3] {{~(u64)0, ~(u64)0, ~(u64)0}, {~(u64)0, ~(u64)0, ~(u64)0}};
    std::unique_ptr<sScanlineConfig::sScanline[]> ResolveRowScratch {new sScanlineConfig::sScanline[192]};
    void MarkSpriteLines();
    // A display capture shown through bitmap sprites drawn 1:1 (two screen
    // 3D: the second screen's picture as a grid of sprites). The sprite
    // layer is at DS resolution, the captured picture is not: where the
    // sprites of a line all show the same capture layer in place (screen
    // pixel (x, y) shows capture pixel (x + dx, y + dy)), the capture is the
    // section's hi-res source and the output pass reads it as it reads a
    // capture BG drawn 1:1. Per row of the OBJ layer, from the sprites the
    // last sprite pass drew there: 0 no such sprite, -1 sprites that do not
    // agree (the section then draws them as before), else
    // 1 << 24 | layer << 16 | dy << 8 | dx. MELONDS_VK_SPRCAP=0: off.
    bool SpriteSource = true;
    s32 OBJRowCapture[192] {};
    // the row also holds a sprite that is not such a capture (set: it may)
    bool OBJRowOther[192] {};
    // the row's capture sprites (all with alpha) cover all 256 pixels of it
    bool OBJRowCovered[192] {};
    // MELONDS_VK_PLAINCAP: 0 sFusedSrc::Plain is never set (path 9 as
    // before), 1 never 2 (path 10 only), 2 (default) both
    int PlainCapture = 2;
    void MarkCaptureRows(int ystart, int yend);
    // the section's rows can take the capture as their source
    bool SpriteSourceRows(int ystart, int yend);
    // The program 2DResolveFS writes for an opaque hi-res source on top of
    // the old top layer (BuildResolveTable()): case i = (the old top is a
    // second target) | (the window enables effects) << 1, srcmask the
    // source's bit in the layer masks, special: the 3D layer blending with
    // its own alpha. prog[0] = mode << 18 | a << 20, k = old top * prog[1] +
    // prog[2]
    void SourceTopProgram(int i, u32 srcmask, bool special, u32 prog[3]) const;
    // A section whose hi-res source is a display capture (src 2 or 3: a
    // capture BG, 4: shown by sprites) where nothing can lie above the source
    // and every program the resolve can write for it is the source as it is
    // ((s * 16 + k) >> 4 with k below 16 is s): per DS pixel the output is
    // the resolve colour, or the source subpixel where the resolve put an
    // opaque source on top, so the fused output pass needs neither the
    // program words nor their arithmetic (VKRenderer path 10). The lines
    // also need the OBJ rows checked (PlainSourceLine())
    bool PlainSourceSection(int src) const;
    bool PlainSourceLine(int l, int src) const;
    // Plain 2 for line l of such a section with these line values
    bool StraightSourceLine(int l, int src, const sFusedSrc& fs) const;
    // MELONDS_VK_KEEPSTATS=1: what was kept and drawn, every 600 frames
    struct
    {
        u64 JournalDrawn = 0, JournalKept = 0, OBJDrawn = 0, OBJKept = 0, OAMSame = 0;
        u64 ResolveDrawn = 0, ResolveKept = 0, ResolveLines = 0, Blank = 0;
        // sections with more than one hi-res source: drawn by the full
        // compositor, by the two source passes
        u64 FullDrawn = 0, DualDrawn = 0;
        // sections whose source was a capture shown by sprites
        u64 SpriteSrc = 0;
        // sections whose capture source shows as it is (sFusedSrc::Plain)
        u64 PlainSrc = 0;
    } KeepCount;
    void ForgetKeptResults();

    void RenderScreen(int ystart, int yend);
    // RenderScreen() for a section of an engine that shows exactly two
    // hi-res sources (MELONDS_VK_DUAL2D=0: the full compositor as before):
    // OutputTex as the full compositor draws it, from a resolve at DS
    // resolution and a light pass per output pixel
    bool DualSources = true;
    void RenderDual(int ystart, int yend, Vulkan::Image* const* bgtex, const VkSampler* bgsampler, u8 indexed);

    void DestroyImages();
};

}
