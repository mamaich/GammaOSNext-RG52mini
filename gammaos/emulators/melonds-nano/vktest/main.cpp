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

// melonds-vktest: headless comparison of the Vulkan renderer against the
// software renderer. Runs a ROM for N frames with the software renderer,
// dumping both screens every few frames, then runs the same frames again with
// the Vulkan renderer at the requested scale, reads its output back and
// compares a nearest downscale of it against the software dumps.
//
// usage: melonds-vktest <rom.nds> <frames> <scale> <outdir>
//                       [--soft-only|--vk-only] [--dump-every N]
//                       [--validation] [--verbose] (more: Usage())
//
// For checks of every frame (a picture kept where it should have been drawn
// again shows for a frame or a few): --img-hash prints per frame a hash of
// each screen at full scale and of its 256 x 192 sample, and of the soft
// screens; with both runs the Vulkan run compares every frame against the
// soft one ("big" counts the pixels off by more than the 6 to 8 bit colour
// expansion) and both print the pixels that change for one frame only
// ("vblip", "sblip"). Two runs of one build with different switches compare
// by their img lines.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "NDS.h"
#include "NDSCart.h"
#include "Args.h"
#include "GPU.h"
#include "GPU_Soft.h"
#include "GPU_Vulkan.h"
#include "Platform.h"
#include "Savestate.h"
#include "vktest.h"
#include "ScreenFx.h"
#include "ScreenFxTile.h"
#include "MotionSmooth.h"

using namespace melonDS;

static bool StopRequested = false;
static bool VerboseLog = false;
static std::string SaveFilePath;

void VKTest_SignalStop() { StopRequested = true; }
bool VKTest_Verbose() { return VerboseLog; }
const std::string& VKTest_SavePath() { return SaveFilePath; }

namespace
{

constexpr int kScreenW = 256;
constexpr int kScreenH = 192;

// one dumped frame: both screens as packed RGB8, 256x192
struct ScreenDump
{
    std::vector<u8> Rgb[2];
};

struct Options
{
    std::string RomPath;
    int Frames = 0;
    int Scale = 1;
    std::string OutDir;
    bool RunSoft = true;
    bool RunVK = true;
    int DumpEvery = 60;
    bool Validation = false;
    std::string LoadState;
    int SaveStateAt = -1;   // soft run: save a state at this frame and load it back at once
    // the Vulkan run prints a main RAM hash per frame (what the game computed,
    // display capture bytes included)
    bool RamHash = false;
    // compose straight into a stacked image (top screen at row 0, bottom
    // below) as the frontend does for its scanout images; 2: the top screen
    // rotated by 180 degrees (a panel mounted upside down)
    int Direct = 0;
    // --direct-slots n: n direct targets taken in turn, as a frontend's
    // scanout images are (a target then holds the frame n frames back)
    int DirectSlots = 1;
    // scripted buttons (--keys): each step holds its buttons from its frame on
    struct KeyStep { int Frame; u32 Held; int TX = -1, TY = -1; };
    std::vector<KeyStep> Keys;
    int KeysLoop = 0;       // the steps repeat every this many frames after the first one (0: once)
    // per frame hashes of both screens: full scale and the 256 x 192 downscale
    bool ImgHash = false;
    // the direct slot of each frame: empty = frame % slots, "rand:SEED" = a slot other than
    // the last two taken (the frontend takes the first free one, never the one on screen or queued),
    // else a string of digits repeated
    std::string SlotSeq;
    // --write-state N:FILE: the soft run writes a savestate to FILE after frame N
    int WriteStateAt = -1;
    std::string WriteStatePath;
    // extra frames dumped: inclusive ranges
    std::vector<std::pair<int, int>> DumpAt;
    // --fx EFFECT:CELL: the frontend's LCD effect drawn by the fused pass
    // into the direct target (VKRenderer::SetOutputFx(), ScreenFxTile.h)
    int Fx = 0, FxCell = 1;
    // --smooth: every frame through the frontend's motion smoothing (MotionSmooth.h),
    // its two in-between images written as smooth_<frame>_{a,b}_{top,bot}.ppm
    bool Smooth = false;
    bool SmoothSkip = false;    // --smooth-skip: the smoothing sees every second frame only (twice the motion; the frame between is the truth)
};

struct RunStats
{
    double CpuMsTotal = 0.0;
    double CpuMsMax = 0.0;
    double GpuWaitMsTotal = 0.0;
    double GpuWaitMsMax = 0.0;
    int Frames = 0;
};

double NowMs()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

void Usage()
{
    fprintf(stderr,
        "usage: melonds-vktest <rom.nds> <frames> <scale> <outdir> [--soft-only|--vk-only]\n"
        "                      [--dump-every N] [--validation] [--verbose] [--load-state F]\n"
        "  frames      number of frames to emulate per renderer\n"
        "  scale       Vulkan renderer scale factor (1..16)\n"
        "  outdir      where the PPM dumps are written (created if missing)\n"
        "  --dump-every N  dump every N frames (default 60; the last frame is always dumped)\n"
        "  --load-state F  load the savestate F right after boot (both runs)\n"
        "  --save-state-at N  soft run: save a state at frame N and load it straight back\n"
        "                  (the frame and audio hashes after it must go on unchanged)\n"
        "  --ram-hash      the Vulkan run prints a main RAM hash per frame\n"
        "  --keys SPEC     scripted buttons, both runs: frame:buttons steps joined with ','\n"
        "                  (buttons a b x y l r start select up down left right none, joined\n"
        "                  with '+'), each held from its frame on; loop=N repeats the steps\n"
        "                  every N frames, e.g. 300:down,360:up,loop=120\n"
        "  --direct, --direct-rot  the Vulkan run composes into a stacked image (as\n"
        "                  the frontend's scanout images), --direct-rot with the top\n"
        "                  screen rotated; the dumps are taken from it, unrotated\n"
        "  --direct-slots N  N such images taken in turn (1 to 4)\n"
        "  --fx FX:CELL    with --direct: the frontend's LCD effect FX (ScreenFx.h)\n"
        "                  at CELL panel pixels per DS pixel, drawn by the fused pass\n"
        "  --slot-seq S    the image of each frame: rand:SEED (any but the last two\n"
        "                  taken, as a frontend takes the first free one) or digits\n"
        "  --img-hash      per frame hashes and compares (see the file's top)\n"
        "  --dump-at R     extra frames dumped, ranges a-b joined with ','\n"
        "  --write-state N:FILE  the soft run writes a savestate after frame N\n"
        "  --keys also takes tX_Y: the bottom screen touched at X, Y\n"
        "  environment: MELONDS_VKTEST_CHUNKS=96:0,64:1 (chunk lines:split taken in\n"
        "  turn every MELONDS_VKTEST_CHUNKEVERY frames), MELONDS_VKTEST_SMALLDUMP=1\n"
        "  (dumps at 256 x 192 only), MELONDS_VKTEST_OAMDUMP=N (both engines' OAM at\n"
        "  frame N), MELONDS_VKTEST_NOJIT=1 (the interpreter)\n");
}

bool ParseInt(const char* s, int& out)
{
    char* end = nullptr;
    long v = strtol(s, &end, 10);
    if (!end || *end != '\0' || end == s)
        return false;
    out = (int)v;
    return true;
}

// --keys "300:down,360:up,loop=120": frame:buttons steps (buttons joined with '+', "none" releases),
// an optional loop length in frames counted from the first step
bool ParseKeys(const char* spec, Options& opt)
{
    static const struct { const char* Name; u32 Bit; } kNames[] = {
        {"a", 1 << 0}, {"b", 1 << 1}, {"select", 1 << 2}, {"start", 1 << 3}, {"right", 1 << 4}, {"left", 1 << 5},
        {"up", 1 << 6}, {"down", 1 << 7}, {"r", 1 << 8}, {"l", 1 << 9}, {"x", 1 << 10}, {"y", 1 << 11}, {"none", 0},
    };
    std::string text = spec;
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = text.find(',', at);
        if (end == std::string::npos)
            end = text.size();
        std::string item = text.substr(at, end - at);
        at = end + 1;
        if (item.compare(0, 5, "loop=") == 0)
        {
            if (!ParseInt(item.c_str() + 5, opt.KeysLoop) || opt.KeysLoop <= 0)
                return false;
            continue;
        }
        size_t colon = item.find(':');
        Options::KeyStep step {0, 0, -1, -1};
        if (colon == std::string::npos || !ParseInt(item.substr(0, colon).c_str(), step.Frame) || step.Frame < 0)
            return false;
        size_t k = colon + 1;
        while (k < item.size())
        {
            size_t plus = item.find('+', k);
            if (plus == std::string::npos)
                plus = item.size();
            std::string name = item.substr(k, plus - k);
            bool found = false;
            // tX_Y: the bottom screen touched at X, Y
            if (name.size() > 1 && name[0] == 't' && name.find('_') != std::string::npos)
            {
                step.TX = atoi(name.c_str() + 1);
                step.TY = atoi(name.c_str() + name.find('_') + 1);
                found = true;
            }
            for (const auto& n : kNames)
                if (name == n.Name)
                {
                    step.Held |= n.Bit;
                    found = true;
                }
            if (!found)
                return false;
            k = plus + 1;
        }
        if (!opt.Keys.empty() && step.Frame <= opt.Keys.back().Frame)
            return false;
        opt.Keys.push_back(step);
    }
    return !opt.Keys.empty() && (opt.KeysLoop == 0 || opt.KeysLoop > opt.Keys.back().Frame - opt.Keys.front().Frame);
}

// the key mask (NDS::SetKeyMask form: a set bit is a released button) of a frame
// the touch of a frame: false when the screen is not touched
bool TouchAt(const Options& opt, int frame, int& x, int& y)
{
    if (opt.Keys.empty() || frame < opt.Keys.front().Frame)
        return false;
    int rel = frame - opt.Keys.front().Frame;
    if (opt.KeysLoop > 0)
        rel %= opt.KeysLoop;
    const Options::KeyStep* cur = nullptr;
    for (const Options::KeyStep& s : opt.Keys)
        if (s.Frame - opt.Keys.front().Frame <= rel)
            cur = &s;
    if (!cur || cur->TX < 0)
        return false;
    x = cur->TX;
    y = cur->TY;
    return true;
}

void ApplyInput(NDS& nds, const Options& opt, int frame);

u32 KeyMaskAt(const Options& opt, int frame)
{
    if (opt.Keys.empty() || frame < opt.Keys.front().Frame)
        return 0xFFF;
    int rel = frame - opt.Keys.front().Frame;
    if (opt.KeysLoop > 0)
        rel %= opt.KeysLoop;
    u32 held = 0;
    for (const Options::KeyStep& s : opt.Keys)
        if (s.Frame - opt.Keys.front().Frame <= rel)
            held = s.Held;
    return 0xFFF & ~held;
}

void ApplyInput(NDS& nds, const Options& opt, int frame)
{
    nds.SetKeyMask(KeyMaskAt(opt, frame));
    int x = 0, y = 0;
    if (TouchAt(opt, frame, x, y))
        nds.TouchScreen((u16)std::clamp(x, 0, 255), (u16)std::clamp(y, 0, 191));
    else
        nds.ReleaseScreen();
}

bool ParseOptions(int argc, char** argv, Options& opt)
{
    if (argc < 5)
        return false;

    opt.RomPath = argv[1];
    if (!ParseInt(argv[2], opt.Frames) || opt.Frames <= 0)
    {
        fprintf(stderr, "invalid frame count '%s'\n", argv[2]);
        return false;
    }
    if (!ParseInt(argv[3], opt.Scale) || opt.Scale < 1 || opt.Scale > 16)
    {
        fprintf(stderr, "invalid scale '%s'\n", argv[3]);
        return false;
    }
    opt.OutDir = argv[4];

    for (int i = 5; i < argc; i++)
    {
        if (!strcmp(argv[i], "--soft-only"))
        {
            opt.RunVK = false;
            opt.RunSoft = true;
        }
        else if (!strcmp(argv[i], "--vk-only"))
        {
            opt.RunSoft = false;
            opt.RunVK = true;
        }
        else if (!strcmp(argv[i], "--dump-every"))
        {
            if (i + 1 >= argc || !ParseInt(argv[i + 1], opt.DumpEvery) || opt.DumpEvery <= 0)
            {
                fprintf(stderr, "--dump-every needs a positive number\n");
                return false;
            }
            i++;
        }
        else if (!strcmp(argv[i], "--validation"))
            opt.Validation = true;
        else if (!strcmp(argv[i], "--verbose"))
            VerboseLog = true;
        else if (!strcmp(argv[i], "--load-state") && i + 1 < argc)
            opt.LoadState = argv[++i];
        else if (!strcmp(argv[i], "--save-state-at") && i + 1 < argc)
        {
            if (!ParseInt(argv[++i], opt.SaveStateAt))
                return false;
        }
        else if (!strcmp(argv[i], "--ram-hash"))
            opt.RamHash = true;
        else if (!strcmp(argv[i], "--keys") && i + 1 < argc)
        {
            if (!ParseKeys(argv[++i], opt))
            {
                fprintf(stderr, "--keys needs frame:buttons steps, e.g. 300:down,360:up,loop=120\n");
                return false;
            }
        }
        else if (!strcmp(argv[i], "--write-state") && i + 1 < argc)
        {
            std::string t = argv[++i];
            size_t c = t.find(':');
            if (c == std::string::npos)
                return false;
            opt.WriteStateAt = atoi(t.c_str());
            opt.WriteStatePath = t.substr(c + 1);
        }
        else if (!strcmp(argv[i], "--slot-seq") && i + 1 < argc)
            opt.SlotSeq = argv[++i];
        else if (!strcmp(argv[i], "--smooth"))
            opt.Smooth = true;
        else if (!strcmp(argv[i], "--smooth-skip"))
            opt.SmoothSkip = true;
        else if (!strcmp(argv[i], "--img-hash"))
            opt.ImgHash = true;
        else if (!strcmp(argv[i], "--dump-at") && i + 1 < argc)
        {
            // a-b,c,d-e
            std::string t = argv[++i];
            size_t at = 0;
            while (at < t.size())
            {
                size_t e = t.find(',', at);
                if (e == std::string::npos)
                    e = t.size();
                std::string it = t.substr(at, e - at);
                at = e + 1;
                size_t d = it.find('-');
                int a = atoi(it.c_str()), b = d == std::string::npos ? a : atoi(it.c_str() + d + 1);
                opt.DumpAt.push_back({a, b});
            }
        }
        else if (!strcmp(argv[i], "--direct"))
            opt.Direct = 1;
        else if (!strcmp(argv[i], "--direct-rot"))
            opt.Direct = 2;
        else if (!strcmp(argv[i], "--direct-slots") && i + 1 < argc)
            opt.DirectSlots = std::max(1, std::min(4, atoi(argv[++i])));
        else if (!strcmp(argv[i], "--fx") && i + 1 < argc)
        {
            const char* v = argv[++i];
            opt.Fx = atoi(v) & 0x1F;
            if (const char* c = strchr(v, ':'))
                opt.FxCell = std::max(1, std::min(15, atoi(c + 1)));
        }
        else
        {
            fprintf(stderr, "unknown option '%s'\n", argv[i]);
            return false;
        }
    }

    return true;
}

bool IsDumpFrame(const Options& opt, int frame)
{
    // frame is 0 based; frames N-1, 2N-1, ... and the last one
    for (const auto& r : opt.DumpAt)
        if (frame >= r.first && frame <= r.second)
            return true;
    return ((frame + 1) % opt.DumpEvery) == 0 || frame == opt.Frames - 1;
}

bool ReadWholeFile(const std::string& path, std::unique_ptr<u8[]>& data, u32& len)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (!f)
        return false;

    fseeko(f, 0, SEEK_END);
    off_t size = ftello(f);
    fseeko(f, 0, SEEK_SET);
    if (size <= 0 || size > 0x40000000)
    {
        fclose(f);
        return false;
    }

    data = std::make_unique<u8[]>((size_t)size);
    size_t got = fread(data.get(), 1, (size_t)size, f);
    fclose(f);
    if (got != (size_t)size)
        return false;

    len = (u32)size;
    return true;
}

bool MakeDir(const std::string& path)
{
    // create every missing component
    std::string cur;
    for (size_t i = 0; i <= path.size(); i++)
    {
        if (i == path.size() || path[i] == '/')
        {
            if (!cur.empty())
            {
                struct stat st;
                if (stat(cur.c_str(), &st) != 0)
                {
                    if (mkdir(cur.c_str(), 0755) != 0)
                        return false;
                }
                else if (!S_ISDIR(st.st_mode))
                    return false;
            }
        }
        if (i < path.size())
            cur += path[i];
    }
    return true;
}

bool WritePPM(const std::string& path, const u8* rgb, int w, int h)
{
    FILE* f = fopen(path.c_str(), "wb");
    if (!f)
    {
        fprintf(stderr, "could not write %s\n", path.c_str());
        return false;
    }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    bool ok = fwrite(rgb, 1, (size_t)w * h * 3, f) == (size_t)w * h * 3;
    fclose(f);
    return ok;
}

// the software renderer's framebuffer: 32 bit BGRA (0xAARRGGBB words)
void SoftToRGB(const u32* src, std::vector<u8>& dst)
{
    dst.resize(kScreenW * kScreenH * 3);
    for (int i = 0; i < kScreenW * kScreenH; i++)
    {
        u32 c = src[i];
        dst[i * 3 + 0] = (c >> 16) & 0xFF;
        dst[i * 3 + 1] = (c >> 8) & 0xFF;
        dst[i * 3 + 2] = c & 0xFF;
    }
}

std::string FramePath(const Options& opt, const char* prefix, int frame, const char* screen, const char* suffix)
{
    char name[128];
    snprintf(name, sizeof(name), "%s_%06d_%s%s.ppm", prefix, frame, screen, suffix);
    return opt.OutDir + "/" + name;
}

std::unique_ptr<NDS> CreateConsole(const Options& opt, const NDSCart::ROMBuffer& rom, u32 romlen,
                                   const std::unique_ptr<u8[]>& save, u32 savelen)
{
    NDSArgs args {};
    // built-in FreeBIOS and a generated firmware are the NDSArgs defaults;
    // the JIT is used when the core is built with it
#ifdef JIT_ENABLED
    args.JIT = JITArgs();
#else
    args.JIT = std::nullopt;
#endif
    // MELONDS_VKTEST_NOJIT=1: the interpreter (a reference for the recompiler)
    if (getenv("MELONDS_VKTEST_NOJIT"))
        args.JIT = std::nullopt;

    return std::make_unique<NDS>(std::move(args), nullptr);
}

bool InsertCartAndBoot(NDS& nds, const Options& opt, const NDSCart::ROMBuffer& rom, u32 romlen,
                       const std::unique_ptr<u8[]>& save, u32 savelen)
{
    // every run starts from the same ROM and save contents
    // each run gets its own private mapping of the ROM file (no heap copy)
    u32 maplen = 0;
    NDSCart::ROMBuffer romcopy = NDSCart::MapROMFile(opt.RomPath, maplen);
    if (!romcopy)
    {
        fprintf(stderr, "could not map ROM %s\n", opt.RomPath.c_str());
        return false;
    }

    NDSCart::NDSCartArgs cartargs {};
    if (save && savelen)
    {
        cartargs.SRAM = std::make_unique<u8[]>(savelen);
        memcpy(cartargs.SRAM.get(), save.get(), savelen);
        cartargs.SRAMLength = savelen;
    }

    auto cart = NDSCart::ParseROM(std::move(romcopy), romlen, nullptr, std::move(cartargs));
    if (!cart)
    {
        fprintf(stderr, "failed to parse ROM %s\n", opt.RomPath.c_str());
        return false;
    }

    // same sequence as the Qt frontend: insert, reset, direct boot, start
    nds.SetNDSCart(std::move(cart));
    nds.Reset();

    std::string romname = opt.RomPath;
    size_t slash = romname.find_last_of('/');
    if (slash != std::string::npos)
        romname = romname.substr(slash + 1);
    nds.SetupDirectBoot(romname);

    nds.Start();

    if (!opt.LoadState.empty())
    {
        // both runs start from the same savestate
        FILE* f = fopen(opt.LoadState.c_str(), "rb");
        std::vector<u8> buf;
        if (f)
        {
            fseek(f, 0, SEEK_END);
            long len = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (len > 0)
            {
                buf.resize((size_t)len);
                if (fread(buf.data(), 1, buf.size(), f) != buf.size())
                    buf.clear();
            }
            fclose(f);
        }
        bool ok = false;
        if (!buf.empty())
        {
            Savestate st(buf.data(), (u32)buf.size(), false);
            ok = !st.Error && nds.DoSavestate(&st) && !st.Error;
        }
        fprintf(stderr, "[vktest] savestate %s %s\n", ok ? "loaded" : "FAILED to load", opt.LoadState.c_str());
        if (!ok)
            return false;
    }
    return true;
}

u64 AudioHash = 0xCBF29CE484222325ull;

u64 HashBytes(u64 h, const void* data, size_t len)
{
    const u8* p = (const u8*)data;
    for (size_t i = 0; i < len; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

// one-frame blips: pixels where frame n-2 equals frame n but frame n-1 differs from both
// (a picture that shows something else for a single frame), per screen
struct BlipTracker
{
    std::vector<u8> Prev[2][2];   // [screen][0: n-1, 1: n-2]
    int Have = 0;
    void Push(const std::vector<u8>& top, const std::vector<u8>& bot, int frame, const char* tag)
    {
        const std::vector<u8>* now[2] = {&top, &bot};
        if (Have >= 2)
        {
            int cnt[2] = {0, 0};
            for (int s = 0; s < 2; s++)
            {
                const u8* a = Prev[s][1].data();
                const u8* b = Prev[s][0].data();
                const u8* c = now[s]->data();
                const size_t n = std::min(now[s]->size(), Prev[s][1].size()) / 3;
                for (size_t i = 0; i < n; i++)
                {
                    const bool ac = a[i * 3] == c[i * 3] && a[i * 3 + 1] == c[i * 3 + 1] && a[i * 3 + 2] == c[i * 3 + 2];
                    const bool ab = a[i * 3] == b[i * 3] && a[i * 3 + 1] == b[i * 3 + 1] && a[i * 3 + 2] == b[i * 3 + 2];
                    if (ac && !ab)
                        cnt[s]++;
                }
            }
            if (cnt[0] || cnt[1])
                printf("%s %d top %d bot %d\n", tag, frame - 1, cnt[0], cnt[1]);
        }
        for (int s = 0; s < 2; s++)
        {
            Prev[s][1].swap(Prev[s][0]);
            Prev[s][0] = *now[s];
        }
        Have++;
    }
};
BlipTracker SoftBlips, VKBlips;

// image hash, 8 bytes a step
u64 HashImg(const void* data, size_t len)
{
    const u8* p = (const u8*)data;
    u64 h = 0x9E3779B97F4A7C15ull ^ len;
    size_t i = 0;
    for (; i + 8 <= len; i += 8)
    {
        u64 v;
        memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    for (; i < len; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

void DrainAudio(NDS& nds)
{
    static s16 buf[1024 * 2];
    while (nds.SPU.GetOutputSize() > 0)
    {
        int got = nds.SPU.ReadOutput(buf, 1024);
        if (got <= 0)
            break;
        AudioHash = HashBytes(AudioHash, buf, (size_t)got * 2 * sizeof(s16));
    }
}

void PrintRunSummary(const char* name, const RunStats& st)
{
    if (st.Frames == 0)
        return;
    printf("%s: %d frames, RunFrame avg %.3f ms max %.3f ms", name, st.Frames,
           st.CpuMsTotal / st.Frames, st.CpuMsMax);
    if (st.GpuWaitMsTotal > 0.0 || st.GpuWaitMsMax > 0.0)
        printf(", GPU wait avg %.3f ms max %.3f ms", st.GpuWaitMsTotal / st.Frames, st.GpuWaitMsMax);
    printf("\n");
}

// ---- software run ----

bool RunSoftware(const Options& opt, const NDSCart::ROMBuffer& rom, u32 romlen,
                 const std::unique_ptr<u8[]>& save, u32 savelen,
                 std::map<int, ScreenDump>& dumps, RunStats& stats)
{
    auto nds = CreateConsole(opt, rom, romlen, save, savelen);
    nds->SetRenderer(std::make_unique<SoftRenderer>(*nds));

    RendererSettings settings {};
    settings.ScaleFactor = 1;
    settings.Threaded = false;
    nds->GetRenderer().SetRenderSettings(settings);

    if (!InsertCartAndBoot(*nds, opt, rom, romlen, save, savelen))
        return false;

    StopRequested = false;
    for (int frame = 0; frame < opt.Frames && !StopRequested; frame++)
    {
        ApplyInput(*nds, opt, frame);

        double t0 = NowMs();
        nds->RunFrame();
        double cpu = NowMs() - t0;
        DrainAudio(*nds);

        stats.Frames++;
        stats.CpuMsTotal += cpu;
        stats.CpuMsMax = std::max(stats.CpuMsMax, cpu);
        {
            void* ht = nullptr;
            void* hb = nullptr;
            u64 fh = 0xCBF29CE484222325ull;
            if (nds->GPU.GetFramebuffers(&ht, &hb) && ht && hb)
            {
                fh = HashBytes(fh, ht, kScreenW * kScreenH * 4);
                fh = HashBytes(fh, hb, kScreenW * kScreenH * 4);
            }
            printf("soft frame %d: RunFrame %.3f ms hash %016llx audio %016llx\n", frame, cpu,
                   (unsigned long long)fh, (unsigned long long)AudioHash);
            if (opt.ImgHash && ht && hb)
            {
                static std::vector<u8> st, sb;
                SoftToRGB((const u32*)ht, st);
                SoftToRGB((const u32*)hb, sb);
                SoftBlips.Push(st, sb, frame, "sblip");
                if (opt.RamHash)
                    printf("soft ram %d %016llx\n", frame,
                           (unsigned long long)HashBytes(0xCBF29CE484222325ull, nds->MainRAM, nds->MainRAMMask + 1));
                if (!IsDumpFrame(opt, frame))
                {
                    // every frame kept for the Vulkan run's per frame compare
                    ScreenDump& d = dumps[frame];
                    d.Rgb[0] = st;
                    d.Rgb[1] = sb;
                }
                printf("simg %d stop %016llx sbot %016llx\n", frame,
                       (unsigned long long)HashImg(st.data(), st.size()),
                       (unsigned long long)HashImg(sb.data(), sb.size()));
            }
        }
        if (frame == opt.WriteStateAt)
        {
            Savestate st;
            bool ok = !st.Error && nds->DoSavestate(&st) && !st.Error;
            FILE* f = ok ? fopen(opt.WriteStatePath.c_str(), "wb") : nullptr;
            ok = f && fwrite(st.Buffer(), 1, st.Length(), f) == st.Length();
            if (f)
                fclose(f);
            fprintf(stderr, "[vktest] savestate written at frame %d to %s: %s\n", frame, opt.WriteStatePath.c_str(), ok ? "ok" : "FAILED");
        }
        if (frame == opt.SaveStateAt)
        {
            Savestate save;
            bool ok = !save.Error && nds->DoSavestate(&save) && !save.Error;
            std::vector<u8> buf((u8*)save.Buffer(), (u8*)save.Buffer() + save.Length());
            if (ok)
            {
                Savestate load(buf.data(), (u32)buf.size(), false);
                ok = !load.Error && nds->DoSavestate(&load) && !load.Error;
            }
            fprintf(stderr, "[vktest] savestate round trip at frame %d: %s (%zu bytes)\n", frame, ok ? "ok" : "FAILED", buf.size());
            if (!ok)
                return false;
        }

        if (!IsDumpFrame(opt, frame))
            continue;

        void* top = nullptr;
        void* bot = nullptr;
        if (!nds->GPU.GetFramebuffers(&top, &bot) || !top || !bot)
        {
            fprintf(stderr, "soft frame %d: no framebuffers\n", frame);
            continue;
        }

        ScreenDump& d = dumps[frame];
        SoftToRGB((const u32*)top, d.Rgb[0]);
        SoftToRGB((const u32*)bot, d.Rgb[1]);
        WritePPM(FramePath(opt, "soft", frame, "top", ""), d.Rgb[0].data(), kScreenW, kScreenH);
        WritePPM(FramePath(opt, "soft", frame, "bot", ""), d.Rgb[1].data(), kScreenW, kScreenH);
    }

    // the main RAM at the end of the run, for comparisons between builds
    printf("soft main RAM hash %016llx\n",
           (unsigned long long)HashBytes(0xCBF29CE484222325ull, nds->MainRAM, (size_t)nds->MainRAMMask + 1));
    nds->Stop();
    return true;
}

// ---- Vulkan run ----

struct Readback
{
    Vulkan::Buffer Buf;
    VkDeviceSize Size = 0;
};

// copies both layers of the renderer's finished output into host memory
// (RGBA8, layer 0 then layer 1, tightly packed); returns false on failure
bool ReadOutput(VKRenderer& vk, Readback& rb, std::vector<u8>& rgba, u32& w, u32& h,
                Vulkan::Image* direct = nullptr, Vulkan::Image* layered = nullptr)
{
    Vulkan::Scheduler& sched = vk.GetScheduler();
    Vulkan::Image& out = direct ? *direct : layered ? *layered : vk.GetOutput();
    if (!out || (!direct && out.Layers < 2))
    {
        fprintf(stderr, "vk: output image missing\n");
        return false;
    }
    if (out.Format != VK_FORMAT_R8G8B8A8_UNORM && out.Format != VK_FORMAT_B8G8R8A8_UNORM)
    {
        fprintf(stderr, "vk: unexpected output format %d\n", (int)out.Format);
        return false;
    }

    w = out.Width;
    h = direct ? out.Height / 2 : out.Height;
    VkDeviceSize layerSize = (VkDeviceSize)w * h * 4;
    VkDeviceSize size = layerSize * 2;

    if (rb.Size != size)
    {
        if (rb.Buf.Buf)
        {
            sched.WaitIdle();
            sched.DestroyBuffer(rb.Buf);
        }
        if (!sched.CreateBuffer(rb.Buf, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true))
        {
            fprintf(stderr, "vk: could not create the readback buffer\n");
            rb.Size = 0;
            return false;
        }
        rb.Size = size;
    }

    // transfers happen outside a pass
    sched.EndPass();
    sched.UseTransferSrc(out);
    sched.FlushBarriers();

    VkBufferImageCopy regions[2] {};
    for (u32 l = 0; l < 2; l++)
    {
        regions[l].bufferOffset = layerSize * l;
        regions[l].bufferRowLength = 0;
        regions[l].bufferImageHeight = 0;
        regions[l].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        regions[l].imageSubresource.mipLevel = 0;
        regions[l].imageSubresource.baseArrayLayer = direct ? 0 : l;
        regions[l].imageSubresource.layerCount = 1;
        regions[l].imageOffset = {0, direct ? (int32_t)(h * l) : 0, 0};
        regions[l].imageExtent = {w, h, 1};
    }
    Vulkan::vkCmdCopyImageToBuffer(sched.Cmd(), out.Img, out.Layout, rb.Buf.Buf, 2, regions);
    sched.UseHostReadBuffer(rb.Buf.Buf);

    u64 tick = sched.Submit();
    sched.Wait(tick);

    if (!rb.Buf.Coherent)
    {
        VkMappedMemoryRange range {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = rb.Buf.Mem;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        Vulkan::vkInvalidateMappedMemoryRanges(sched.Ctx.Device, 1, &range);
    }

    rgba.resize(size);
    memcpy(rgba.data(), rb.Buf.Map, size);

    // normalise to RGBA byte order
    if (out.Format == VK_FORMAT_B8G8R8A8_UNORM)
    {
        for (size_t i = 0; i < size; i += 4)
            std::swap(rgba[i + 0], rgba[i + 2]);
    }
    return true;
}

struct CompareResult
{
    u64 Mismatch = 0;
    int MaxDelta = 0;
    u64 Big = 0;    // pixels off by more than the 6 to 8 bit expansion (4)
};

CompareResult Compare(const std::vector<u8>& a, const std::vector<u8>& b)
{
    CompareResult res;
    size_t n = std::min(a.size(), b.size()) / 3;
    for (size_t i = 0; i < n; i++)
    {
        int d = 0;
        for (int c = 0; c < 3; c++)
            d = std::max(d, abs((int)a[i * 3 + c] - (int)b[i * 3 + c]));
        if (d)
        {
            res.Mismatch++;
            res.MaxDelta = std::max(res.MaxDelta, d);
            if (d > 4)
                res.Big++;
        }
    }
    return res;
}

bool RunVulkan(const Options& opt, const NDSCart::ROMBuffer& rom, u32 romlen,
               const std::unique_ptr<u8[]>& save, u32 savelen,
               const std::map<int, ScreenDump>& softDumps, RunStats& stats)
{
    void* lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib)
        lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib)
    {
        fprintf(stderr, "vk: could not load libvulkan: %s\n", dlerror());
        return false;
    }

    auto gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    if (!gipa)
    {
        fprintf(stderr, "vk: libvulkan has no vkGetInstanceProcAddr\n");
        dlclose(lib);
        return false;
    }

    Vulkan::Context ctx;
    if (!ctx.InitOwned(gipa, {}, {}, opt.Validation))
    {
        fprintf(stderr, "vk: device creation failed\n");
        dlclose(lib);
        return false;
    }
    printf("vk: device %s, API %u.%u.%u, driver 0x%08x\n", ctx.Props.deviceName,
           VK_API_VERSION_MAJOR(ctx.Props.apiVersion), VK_API_VERSION_MINOR(ctx.Props.apiVersion),
           VK_API_VERSION_PATCH(ctx.Props.apiVersion), ctx.Props.driverVersion);

    bool ok = true;
    u64 totalMismatch = 0;
    int maxDelta = 0;
    int framesCompared = 0;
    int framesMismatched = 0;

    {
        auto nds = CreateConsole(opt, rom, romlen, save, savelen);

        double t0 = NowMs();
        nds->SetRenderer(std::make_unique<VKRenderer>(*nds, ctx));
        VKRenderer* vk = dynamic_cast<VKRenderer*>(&nds->GetRenderer());
        if (!vk)
        {
            // GPU::SetRenderer falls back to the software renderer when Init fails
            fprintf(stderr, "vk: VKRenderer::Init failed\n");
            nds.reset();
            ctx.Destroy();
            dlclose(lib);
            return false;
        }

        RendererSettings settings {};
        settings.ScaleFactor = opt.Scale;
        settings.Threaded = false;
        settings.HiresCoordinates = false;
        settings.BetterPolygons = false;
        vk->SetRenderSettings(settings);
        printf("vk: renderer ready in %.1f ms, scale %d\n", NowMs() - t0, vk->GetScaleFactor());

        if (!InsertCartAndBoot(*nds, opt, rom, romlen, save, savelen))
            ok = false;

        Readback rb;
        std::vector<u8> rgba;
        Vulkan::Image directImgs[4];
        for (int di = 0; di < opt.DirectSlots && opt.Direct; di++)
        {
            Vulkan::Image& directImg = directImgs[di];
            Vulkan::Image& o = vk->GetOutput();
            Vulkan::ImageDesc desc;
            desc.Format = VK_FORMAT_R8G8B8A8_UNORM;
            desc.Width = o.Width;
            desc.Height = o.Height * 2;
            desc.Usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            if (!o || !vk->GetScheduler().CreateImage(directImg, desc))
            {
                fprintf(stderr, "vk: could not create the direct target\n");
                ok = false;
            }
            else if (di == 0)
                printf("vk: composing into a %ux%u stacked image%s\n", desc.Width, desc.Height,
                       opt.Direct == 2 ? ", top screen rotated" : "");
        }
        std::vector<u8> full[2];
        std::vector<u8> small[2];

        // MELONDS_VKTEST_FFSKIP=<pattern>: the frames a fast forward shows
        // (VKRenderer::SetFrameShown()): "N" every N-th frame, "rand:SEED:LO:HI"
        // gaps of LO..HI frames between shown frames, anything else a string of
        // 0 (unseen) and 1 (shown) repeated. An unseen frame composes nothing
        // (no direct target either) and prints no img line; the RAM hash of
        // every frame is printed, to compare with a run that shows them all
        std::vector<bool> ffShown;
        if (const char* ff = getenv("MELONDS_VKTEST_FFSKIP"); ff && *ff)
        {
            ffShown.assign((size_t)opt.Frames + 1, false);
            if (!strncmp(ff, "rand:", 5))
            {
                u64 seed = 1;
                int lo = 2, hi = 5;
                sscanf(ff + 5, "%llu:%d:%d", (unsigned long long*)&seed, &lo, &hi);
                lo = std::max(1, lo);
                hi = std::max(lo, hi);
                u64 rng = seed * 2654435761ull + 1;
                for (int f = 0; f <= opt.Frames;)
                {
                    ffShown[f] = true;
                    rng = rng * 6364136223846793005ull + 1442695040888963407ull;
                    f += lo + (int)((rng >> 33) % (u64)(hi - lo + 1));
                }
            }
            else if (atoi(ff) > 0 && strspn(ff, "0123456789") == strlen(ff) && strspn(ff, "01") != strlen(ff))
            {
                const int every = atoi(ff);
                for (int f = 0; f <= opt.Frames; f++)
                    ffShown[f] = (f % every) == every - 1;
            }
            else
            {
                const size_t n = strlen(ff);
                for (int f = 0; f <= opt.Frames; f++)
                    ffShown[f] = ff[f % n] == '1';
            }
            vk->SetFastForward(true);
            int shownCount = 0;
            for (int f = 0; f < opt.Frames; f++)
                shownCount += ffShown[f] ? 1 : 0;
            printf("vk: fast forward pattern %s, %d of %d frames shown\n", ff, shownCount, opt.Frames);
        }

        StopRequested = false;
        for (int frame = 0; ok && frame < opt.Frames && !StopRequested; frame++)
        {
            ApplyInput(*nds, opt, frame);
            const bool shownNow = ffShown.empty() || ffShown[frame];
            if (!ffShown.empty())
                vk->SetFrameShown(shownNow, ffShown[frame + 1]);
            // MELONDS_VKTEST_CHUNKS="96:0,64:1" MELONDS_VKTEST_CHUNKEVERY=N: the chunk size and split change every N frames
            // between frames, as the frontend's chunk rule does
            {
                static const char* cyc = getenv("MELONDS_VKTEST_CHUNKS");
                static const int every = getenv("MELONDS_VKTEST_CHUNKEVERY") ? std::max(1, atoi(getenv("MELONDS_VKTEST_CHUNKEVERY"))) : 30;
                if (cyc && *cyc && frame % every == 0)
                {
                    std::vector<std::pair<int, int>> steps;
                    for (const char* q = cyc; *q; )
                    {
                        int l = atoi(q), sp = 0;
                        const char* c = strchr(q, ':');
                        const char* n = strchr(q, ',');
                        if (c && (!n || c < n))
                            sp = atoi(c + 1);
                        steps.push_back({l, sp});
                        if (!n)
                            break;
                        q = n + 1;
                    }
                    const auto& st = steps[(frame / every) % steps.size()];
                    vk->SetChunkLines(st.first);
                    vk->SetChunkSplit(st.second != 0);
                }
            }

            int slotNow = frame % opt.DirectSlots;
            {
                static int prev1 = -1, prev2 = -1;
                static u64 rng = 0;
                if (opt.SlotSeq.compare(0, 5, "rand:") == 0)
                {
                    if (frame == 0)
                        rng = strtoull(opt.SlotSeq.c_str() + 5, nullptr, 10) * 2654435761ull + 1;
                    int cand[4], nc = 0;
                    for (int c = 0; c < opt.DirectSlots; c++)
                        if (c != prev1 && (c != prev2 || opt.DirectSlots < 3))
                            cand[nc++] = c;
                    rng = rng * 6364136223846793005ull + 1442695040888963407ull;
                    slotNow = nc ? cand[(rng >> 33) % nc] : 0;
                }
                else if (!opt.SlotSeq.empty())
                    slotNow = std::clamp(opt.SlotSeq[frame % opt.SlotSeq.size()] - '0', 0, opt.DirectSlots - 1);
                prev2 = prev1;
                prev1 = slotNow;
            }
            Vulkan::Image& directImg = directImgs[slotNow];
            if (opt.Direct)
            {
                static VKRenderer::OutputFxDesc fx;
                static bool fxMade = false;
                if (!fxMade)
                {
                    fxMade = true;
                    const bool turned[2] = {opt.Direct == 2, false};
                    MelonNano::ScreenFxTile::InPass(opt.Fx, opt.FxCell, turned, VKRenderer::FxTileSize, fx.Mode, fx.Gain, fx.Tiles);
                    fx.Key = fx.Mode ? MelonNano::ScreenFx::Code(opt.Fx, opt.FxCell) : 0;
                }
                vk->SetOutputFx(fx);
            }
            if (opt.Direct && shownNow)
                vk->SetDirectTarget(&directImg, 0, (int)directImg.Height / 2, opt.Direct == 2, false);
            else if (opt.Direct)
                vk->SetDirectTarget(nullptr, 0, 0);
            double c0 = NowMs();
            nds->RunFrame();
            double cpu = NowMs() - c0;
            bool composed = opt.Direct && vk->TakeDirectComposed();
            if (opt.Direct && !composed && shownNow)
            {
                fprintf(stderr, "vk frame %d: not composed into the direct target\n", frame);
                ok = false;
                break;
            }
            DrainAudio(*nds);

            // completion of the frame just finished
            double w0 = NowMs();
            vk->GetScheduler().Wait(vk->OutputTick());
            double gpu = NowMs() - w0;

            if (opt.Smooth && shownNow && (!opt.SmoothSkip || frame % 2 == 0))
            {
                static MelonNano::MotionSmooth smooth;
                static bool made = false;
                if (!made)
                {
                    made = true;
                    if (!smooth.Init(ctx, vk->GetScheduler()))
                        fprintf(stderr, "vk: motion smoothing did not start\n");
                    vk->SetScrollJournal(true);
                }
                MelonNano::MotionSmooth::Region rg[2];
                for (int k = 0; k < 2; k++)
                {
                    rg[k].Layer = k;
                    rg[k].Scale = vk->GetScaleFactor();
                }
                if (getenv("MELONDS_VKTEST_SCROLLDUMP") && atoi(getenv("MELONDS_VKTEST_SCROLLDUMP")) == frame)
                    for (int sc = 0; sc < 2; sc++)
                        for (int y = 0; y < 192; y += 12)
                        {
                            const VKRenderer::LineScroll& l = vk->ScrollJournal(sc)[y];
                            printf("scroll s%d y%3d text %x X %d %d %d %d Y %d %d %d %d\n", sc, y, l.Text, l.X[0], l.X[1], l.X[2], l.X[3],
                                   l.Y[0], l.Y[1], l.Y[2], l.Y[3]);
                        }
                static_assert(sizeof(MelonNano::MotionSmooth::LineScroll) == sizeof(VKRenderer::LineScroll), "line scroll layouts");
                smooth.SetLineScroll(reinterpret_cast<const MelonNano::MotionSmooth::LineScroll*>(vk->ScrollJournal(0)),
                                     reinterpret_cast<const MelonNano::MotionSmooth::LineScroll*>(vk->ScrollJournal(1)));
                {
                    const int scr[2] = {vk->OamScreen(0), vk->OamScreen(1)};
                    const bool on[2] = {vk->OamShown(0), vk->OamShown(1)};
                    smooth.SetSprites(vk->OamJournal(), scr, on);
                }
                // (MELONDS_NANO_SMOOTH_MODE=exact: the exact mode and its painter, as the frontend)
                static const bool exact = getenv("MELONDS_NANO_SMOOTH_MODE") && !strcmp(getenv("MELONDS_NANO_SMOOTH_MODE"), "exact");
                smooth.SetExact(exact);
                vk->SetPaintJournal(exact);
                if (exact && vk->PaintJournal())
                {
                    MelonNano::MotionSmooth::PaintFrame pf;
                    pf.Lines = vk->PaintLines();
                    pf.Palette = vk->PaletteJournal();
                    pf.EngineOf[0] = vk->PaintEngine(0);
                    pf.EngineOf[1] = vk->PaintEngine(1);
                    pf.BGVram[0] = vk->PaintMemory(0, 0);
                    pf.BGVram[1] = vk->PaintMemory(0, 1);
                    pf.OBJVram[0] = vk->PaintMemory(1, 0);
                    pf.OBJVram[1] = vk->PaintMemory(1, 1);
                    pf.BGExt[0] = vk->PaintMemory(2, 0);
                    pf.BGExt[1] = vk->PaintMemory(2, 1);
                    pf.OBJExt[0] = vk->PaintMemory(3, 0);
                    pf.OBJExt[1] = vk->PaintMemory(3, 1);
                    smooth.SetPaint(&pf);
                    if (getenv("MELONDS_VKTEST_PAINTDUMP") && atoi(getenv("MELONDS_VKTEST_PAINTDUMP")) == frame)
                        printf("paint 3D polygons %u clear %08x dispcnt3d %08x\n", vk->ScenePolygonCount(), vk->Gpu().GPU3D.RenderClearAttr1,
                               vk->Gpu().GPU3D.RenderDispCnt),
                        void(0);
                    if (getenv("MELONDS_VKTEST_PAINTDUMP") && abs(atoi(getenv("MELONDS_VKTEST_PAINTDUMP")) - frame) <= 1)
                        for (int sc = 0; sc < 2; sc++)
                            for (int y = 0; y < 192; y += 24)
                            {
                                const u32* w = vk->PaintLines() + ((size_t)sc * 192 + y) * 24;
                                printf("paint f%d s%d y%3d engine %d:", frame, sc, y, pf.EngineOf[sc]);
                                for (int i = 0; i < 24; i++)
                                    printf(" %x", w[i]);
                                printf("\n");
                            }
                }
                else
                    smooth.SetPaint(nullptr);
                // (MELONDS_VKTEST_SMOOTH_SECOND=0: no second image, as the frontend at one picture a frame)
                static const bool secondImg = !(getenv("MELONDS_VKTEST_SMOOTH_SECOND") && getenv("MELONDS_VKTEST_SMOOTH_SECOND")[0] == '0');
                if (smooth.Ready() && smooth.Record(vk->GetScheduler(), vk->GetOutput(), rg, vk->GetOutput().Width, vk->GetOutput().Height, 2, rg,
                                                    secondImg, frame))
                {
                    const char* which[2] = {"a", "b"};
                    for (int m = 0; m < 2; m++)
                    {
                        std::vector<u8> mid, rgb;
                        u32 mw = 0, mh = 0;
                        if (!ReadOutput(*vk, rb, mid, mw, mh, nullptr, m ? &smooth.Second() : &smooth.First()))
                            break;
                        for (int sc = 0; sc < 2 && IsDumpFrame(opt, frame); sc++)
                        {
                            rgb.resize((size_t)mw * mh * 3);
                            const u8* src = mid.data() + (size_t)mw * mh * 4 * sc;
                            for (size_t i = 0; i < (size_t)mw * mh; i++)
                                for (int c = 0; c < 3; c++)
                                    rgb[i * 3 + c] = src[i * 4 + c];
                            char name[64];
                            snprintf(name, sizeof(name), "/smooth_%06d_%s_%s.ppm", frame, which[m], sc ? "bot" : "top");
                            WritePPM(opt.OutDir + name, rgb.data(), (int)mw, (int)mh);
                        }
                    }
                    const MelonNano::MotionSmooth::Stats st = smooth.Read();
                    printf("smooth frame %d: frames %u smoothed %u whole %u halfrate %u switches %u | top changed %u missed %u seams %u"
                           " | bottom changed %u missed %u seams %u | painted %u %u check misses %u %u\n", frame, st.Frames, st.Smoothed,
                           st.Whole, st.HalfRate, st.Switches, st.Last[0], st.Last[1], st.Last[2], st.Last[3], st.Last[4], st.Last[5],
                           st.Painted[0], st.Painted[1], st.PaintMissLast[0], st.PaintMissLast[1]);
                    if (getenv("MELONDS_VKTEST_PAINTHIST"))
                        printf("paint blocks: now %u, history %u %u\n", st.PaintNowBlock, st.PaintHist[0], st.PaintHist[1]);
                }
            }

            stats.Frames++;
            stats.CpuMsTotal += cpu;
            stats.CpuMsMax = std::max(stats.CpuMsMax, cpu);
            stats.GpuWaitMsTotal += gpu;
            stats.GpuWaitMsMax = std::max(stats.GpuWaitMsMax, gpu);

            char ram[80] = "";
            if (opt.RamHash)
            {
                // a capture copy the core still holds is hashed as settled,
                // without settling it (the run stays what it is without the hash)
                u32 hoff = 0, hlen = 0;
                static std::vector<u8> held, under;
                const bool peek = nds->GPU.PeekCaptureHold(hoff, hlen, held);
                if (peek)
                {
                    under.assign(nds->MainRAM + hoff, nds->MainRAM + hoff + hlen);
                    memcpy(nds->MainRAM + hoff, held.data(), hlen);
                }
                u64 rh = HashBytes(0xCBF29CE484222325ull, nds->MainRAM, nds->MainRAMMask + 1);
                if (peek)
                    memcpy(nds->MainRAM + hoff, under.data(), hlen);
                snprintf(ram, sizeof(ram), " ram %016llx", (unsigned long long)rh);
                // MELONDS_VKTEST_VRAMHASH=1: the four banks a display capture
                // can write as well, as the core holds them at the frame's end
                static const bool vramhash = getenv("MELONDS_VKTEST_VRAMHASH") != nullptr;
                if (vramhash)
                {
                    u64 vh = 0xCBF29CE484222325ull;
                    vh = HashBytes(vh, nds->GPU.VRAM_A, sizeof(nds->GPU.VRAM_A));
                    vh = HashBytes(vh, nds->GPU.VRAM_B, sizeof(nds->GPU.VRAM_B));
                    vh = HashBytes(vh, nds->GPU.VRAM_C, sizeof(nds->GPU.VRAM_C));
                    vh = HashBytes(vh, nds->GPU.VRAM_D, sizeof(nds->GPU.VRAM_D));
                    const size_t n = strlen(ram);
                    snprintf(ram + n, sizeof(ram) - n, " vram %016llx", (unsigned long long)vh);
                }
            }

            // MELONDS_VKTEST_OAMDUMP=N: both engines' OAM entries (attr0-2) at frame N
            if (getenv("MELONDS_VKTEST_OAMDUMP") && atoi(getenv("MELONDS_VKTEST_OAMDUMP")) == frame)
            {
                for (int e = 0; e < 2; e++)
                    for (int i = 0; i < 128; i++)
                    {
                        const u16* o = (const u16*)&nds->GPU.OAM[e * 0x400 + i * 8];
                        if (((o[0] >> 8) & 3) == 2)
                            continue;   // disabled
                        printf("oam %c %d %04x %04x %04x y %d x %d\n", e ? 'B' : 'A', i, o[0], o[1], o[2], o[0] & 0xFF, o[1] & 0x1FF);
                    }
                printf("dispcnt A %08x B %08x\n", nds->GPU.GPU2D_A.DispCnt, nds->GPU.GPU2D_B.DispCnt);
            }
            if (!shownNow)
            {
                printf("vk frame %d: RunFrame %.3f ms, GPU wait %.3f ms%s unseen\n", frame, cpu, gpu, ram);
                continue;
            }
            const bool dumpThis = IsDumpFrame(opt, frame);
            if (!dumpThis && !opt.ImgHash)
            {
                printf("vk frame %d: RunFrame %.3f ms, GPU wait %.3f ms%s\n", frame, cpu, gpu, ram);
                continue;
            }

            u32 w = 0, h = 0;
            if (!ReadOutput(*vk, rb, rgba, w, h, opt.Direct ? &directImg : nullptr))
            {
                ok = false;
                break;
            }
            if (opt.Direct == 2)
            {
                // the top screen back upright: rotated by 180 degrees
                u32* px = (u32*)rgba.data();
                std::reverse(px, px + (size_t)w * h);
            }

            // full scale RGB and a nearest downscale taken at each source
            // pixel's centre
            const u32 sx = std::max<u32>(1, w / kScreenW);
            const u32 sy = std::max<u32>(1, h / kScreenH);
            u64 fullHash[2] = {0, 0};
            for (int s = 0; s < 2; s++)
            {
                const u8* src = rgba.data() + (size_t)w * h * 4 * s;
                // the full scale hash is taken over the RGBA words (alpha included), the RGB copy only
                // made for a dump
                if (opt.ImgHash)
                    fullHash[s] = HashImg(src, (size_t)w * h * 4);
                if (dumpThis)
                {
                    full[s].resize((size_t)w * h * 3);
                    for (size_t i = 0; i < (size_t)w * h; i++)
                    {
                        full[s][i * 3 + 0] = src[i * 4 + 0];
                        full[s][i * 3 + 1] = src[i * 4 + 1];
                        full[s][i * 3 + 2] = src[i * 4 + 2];
                    }
                }

                small[s].resize(kScreenW * kScreenH * 3);
                for (int y = 0; y < kScreenH; y++)
                {
                    u32 yy = std::min<u32>(h - 1, y * sy + sy / 2);
                    for (int x = 0; x < kScreenW; x++)
                    {
                        u32 xx = std::min<u32>(w - 1, x * sx + sx / 2);
                        const u8* p = &src[((size_t)yy * w + xx) * 4];
                        u8* d = &small[s][((size_t)y * kScreenW + x) * 3];
                        d[0] = p[0];
                        d[1] = p[1];
                        d[2] = p[2];
                    }
                }
            }

            if (opt.ImgHash)
                VKBlips.Push(small[0], small[1], frame, "vblip");
            if (opt.ImgHash)
                printf("img %d top %016llx bot %016llx stop %016llx sbot %016llx\n", frame,
                       (unsigned long long)fullHash[0], (unsigned long long)fullHash[1],
                       (unsigned long long)HashImg(small[0].data(), small[0].size()),
                       (unsigned long long)HashImg(small[1].data(), small[1].size()));
            if (!dumpThis)
            {
                auto sit = softDumps.find(frame);
                if (sit != softDumps.end())
                {
                    CompareResult t = Compare(small[0], sit->second.Rgb[0]);
                    CompareResult b = Compare(small[1], sit->second.Rgb[1]);
                    printf("vk frame %d: RunFrame %.3f ms, GPU wait %.3f ms%s, top %llu px differ (max delta %d), "
                           "bottom %llu px differ (max delta %d) big %llu %llu\n", frame, cpu, gpu, ram,
                           (unsigned long long)t.Mismatch, t.MaxDelta, (unsigned long long)b.Mismatch, b.MaxDelta,
                           (unsigned long long)t.Big, (unsigned long long)b.Big);
                }
                else
                    printf("vk frame %d: RunFrame %.3f ms, GPU wait %.3f ms%s\n", frame, cpu, gpu, ram);
                continue;
            }
            static const bool smallOnly = getenv("MELONDS_VKTEST_SMALLDUMP") != nullptr;
            if (!smallOnly)
            {
                WritePPM(FramePath(opt, "vk", frame, "top", ""), full[0].data(), w, h);
                WritePPM(FramePath(opt, "vk", frame, "bot", ""), full[1].data(), w, h);
            }
            WritePPM(FramePath(opt, "vk", frame, "top", "_256"), small[0].data(), kScreenW, kScreenH);
            WritePPM(FramePath(opt, "vk", frame, "bot", "_256"), small[1].data(), kScreenW, kScreenH);

            auto it = softDumps.find(frame);
            if (it == softDumps.end())
            {
                printf("vk frame %d: RunFrame %.3f ms, GPU wait %.3f ms%s (no soft dump)\n", frame, cpu, gpu, ram);
                continue;
            }

            CompareResult top = Compare(small[0], it->second.Rgb[0]);
            CompareResult bot = Compare(small[1], it->second.Rgb[1]);
            framesCompared++;
            if (top.Mismatch || bot.Mismatch)
                framesMismatched++;
            totalMismatch += top.Mismatch + bot.Mismatch;
            maxDelta = std::max(maxDelta, std::max(top.MaxDelta, bot.MaxDelta));

            printf("vk frame %d: RunFrame %.3f ms, GPU wait %.3f ms%s, top %llu px differ (max delta %d), "
                   "bottom %llu px differ (max delta %d)\n",
                   frame, cpu, gpu, ram, (unsigned long long)top.Mismatch, top.MaxDelta,
                   (unsigned long long)bot.Mismatch, bot.MaxDelta);
        }

        if (!ffShown.empty())
        {
            const VKRenderer::SkipCounts sc = vk->GetSkipCounts();
            printf("vk: fast forward skipped %llu outputs and %llu 3D scenes, %llu of them drawn at the next line 0; "
                   "2D engine A idle %llu frames, B %llu (VRAM derived anew %llu / %llu times)\n",
                   (unsigned long long)sc.Outputs, (unsigned long long)sc.Scenes, (unsigned long long)sc.LateScenes,
                   (unsigned long long)sc.Idle2D[0], (unsigned long long)sc.Idle2D[1],
                   (unsigned long long)sc.Rederive2D[0], (unsigned long long)sc.Rederive2D[1]);
        }
        nds->Stop();

        vk->GetScheduler().WaitIdle();
        if (rb.Buf.Buf)
            vk->GetScheduler().DestroyBuffer(rb.Buf);
        for (Vulkan::Image& directImg : directImgs)
            if (directImg)
                vk->GetScheduler().DestroyImage(directImg);
        // the renderer goes with the console, before the device
        nds.reset();
    }

    ctx.Destroy();
    dlclose(lib);

    if (framesCompared)
    {
        printf("compare: %d frames compared, %d with differences, %llu pixels differ in total "
               "(of %llu), max channel delta %d\n",
               framesCompared, framesMismatched, (unsigned long long)totalMismatch,
               (unsigned long long)framesCompared * kScreenW * kScreenH * 2, maxDelta);
    }
    return ok;
}

}

int main(int argc, char** argv)
{
    Options opt;
    if (!ParseOptions(argc, argv, opt))
    {
        Usage();
        return 1;
    }

    if (!MakeDir(opt.OutDir))
    {
        fprintf(stderr, "could not create output directory %s\n", opt.OutDir.c_str());
        return 1;
    }

    u32 romlen = 0;
    NDSCart::ROMBuffer rom = NDSCart::MapROMFile(opt.RomPath, romlen);
    if (!rom)
    {
        fprintf(stderr, "could not read ROM %s\n", opt.RomPath.c_str());
        return 1;
    }

    // <rom>.sav next to the ROM (extension replaced), read once so both runs
    // start from the same save
    std::string base = opt.RomPath;
    size_t dot = base.find_last_of('.');
    size_t slash = base.find_last_of('/');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
        base = base.substr(0, dot);
    SaveFilePath = base + ".sav";

    std::unique_ptr<u8[]> save;
    u32 savelen = 0;
    if (ReadWholeFile(SaveFilePath, save, savelen))
        printf("save: %s (%u bytes)\n", SaveFilePath.c_str(), savelen);
    // what the game writes goes to the run's own folder: every run starts from the same save
    SaveFilePath = opt.OutDir + "/written.sav";

    std::map<int, ScreenDump> softDumps;
    RunStats softStats, vkStats;

    if (opt.RunSoft)
    {
        if (!RunSoftware(opt, rom, romlen, save, savelen, softDumps, softStats))
            return 1;
    }

    if (opt.RunVK)
    {
        if (!RunVulkan(opt, rom, romlen, save, savelen, softDumps, vkStats))
            fprintf(stderr, "vk: run failed\n");
    }

    printf("summary:\n");
    PrintRunSummary("  soft", softStats);
    PrintRunSummary("  vk  ", vkStats);

    // a measurement tool: mismatches are reported, not failed on
    return 0;
}
