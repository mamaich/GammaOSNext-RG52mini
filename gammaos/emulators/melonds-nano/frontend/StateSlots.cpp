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

#include "StateSlots.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>

#include <zlib.h>

#include "DsiMode.h"
#include "GPU_Vulkan.h"

namespace MelonNano
{

namespace
{

void Put32(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back((uint8_t)(v >> 24));
    out.push_back((uint8_t)(v >> 16));
    out.push_back((uint8_t)(v >> 8));
    out.push_back((uint8_t)v);
}

uint32_t Get32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// one PNG chunk: length, type, data, CRC over type and data
void Chunk(std::vector<uint8_t>& out, const char* type, const uint8_t* data, size_t len)
{
    Put32(out, (uint32_t)len);
    const size_t at = out.size();
    out.insert(out.end(), type, type + 4);
    if (len)
        out.insert(out.end(), data, data + len);
    const uLong crc = crc32(0L, out.data() + at, (uInt)(len + 4));
    Put32(out, (uint32_t)crc);
}

bool WriteFileAtomic(const std::string& path, const void* data, size_t len)
{
    const std::string tmp = path + ".tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0)
        return false;
    const uint8_t* p = (const uint8_t*)data;
    size_t done = 0;
    while (done < len)
    {
        const ssize_t n = write(fd, p + done, len - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
        {
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        done += (size_t)n;
    }
    const bool ok = fsync(fd) == 0;
    if (close(fd) != 0 || !ok || rename(tmp.c_str(), path.c_str()) != 0)
    {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

bool ReadFile(const std::string& path, std::vector<uint8_t>& out, size_t maxBytes)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    fseeko(f, 0, SEEK_END);
    const off_t size = ftello(f);
    fseeko(f, 0, SEEK_SET);
    if (size <= 0 || (size_t)size > maxBytes)
    {
        fclose(f);
        return false;
    }
    out.resize((size_t)size);
    const bool ok = fread(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    return ok;
}

int Paeth(int a, int b, int c)
{
    const int p = a + b - c;
    const int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc)
        return a;
    return pb <= pc ? b : c;
}

}

bool WritePng(const std::string& path, const Picture& pic)
{
    if (pic.W <= 0 || pic.H <= 0 || pic.Rgba.size() < (size_t)pic.W * pic.H * 4)
        return false;
    // every row with the "up" filter: a picture of a game screen compresses
    // well with it and the reader stays simple
    const size_t stride = (size_t)pic.W * 4;
    std::vector<uint8_t> raw((stride + 1) * pic.H);
    for (int y = 0; y < pic.H; y++)
    {
        uint8_t* dst = &raw[(stride + 1) * y];
        const uint8_t* row = &pic.Rgba[stride * y];
        dst[0] = 2;
        for (size_t x = 0; x < stride; x++)
            dst[1 + x] = (uint8_t)(row[x] - (y ? row[x - stride] : 0));
    }
    uLongf zlen = compressBound((uLong)raw.size());
    std::vector<uint8_t> z(zlen);
    if (compress2(z.data(), &zlen, raw.data(), (uLong)raw.size(), 6) != Z_OK)
        return false;
    std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    uint8_t ihdr[13];
    const uint32_t w = (uint32_t)pic.W, h = (uint32_t)pic.H;
    ihdr[0] = (uint8_t)(w >> 24); ihdr[1] = (uint8_t)(w >> 16); ihdr[2] = (uint8_t)(w >> 8); ihdr[3] = (uint8_t)w;
    ihdr[4] = (uint8_t)(h >> 24); ihdr[5] = (uint8_t)(h >> 16); ihdr[6] = (uint8_t)(h >> 8); ihdr[7] = (uint8_t)h;
    ihdr[8] = 8;        // bits per channel
    ihdr[9] = 6;        // RGBA
    ihdr[10] = ihdr[11] = ihdr[12] = 0;
    Chunk(out, "IHDR", ihdr, sizeof(ihdr));
    Chunk(out, "IDAT", z.data(), zlen);
    Chunk(out, "IEND", nullptr, 0);
    return WriteFileAtomic(path, out.data(), out.size());
}

bool ReadPng(const std::string& path, Picture& pic)
{
    pic = Picture();
    std::vector<uint8_t> f;
    if (!ReadFile(path, f, 8u << 20) || f.size() < 8 + 25 || memcmp(f.data(), "\x89PNG\r\n\x1A\n", 8) != 0)
        return false;
    uint32_t w = 0, h = 0;
    int depth = 0, type = -1, interlace = 0;
    std::vector<uint8_t> z, palette, trns;
    size_t p = 8;
    while (p + 12 <= f.size())
    {
        const uint32_t len = Get32(&f[p]);
        if (len > f.size() - p - 12)
            return false;
        const uint8_t* type4 = &f[p + 4];
        const uint8_t* d = &f[p + 8];
        if (!memcmp(type4, "IHDR", 4) && len >= 13)
        {
            w = Get32(d);
            h = Get32(d + 4);
            depth = d[8];
            type = d[9];
            interlace = d[12];
        }
        else if (!memcmp(type4, "PLTE", 4))
            palette.assign(d, d + len);
        else if (!memcmp(type4, "tRNS", 4))
            trns.assign(d, d + len);
        else if (!memcmp(type4, "IDAT", 4))
            z.insert(z.end(), d, d + len);
        else if (!memcmp(type4, "IEND", 4))
            break;
        p += 12 + len;
    }
    // what this code writes, and the plain 8 bit kinds an edited picture may have
    int channels = 0;
    switch (type)
    {
        case 0: channels = 1; break;    // grey
        case 2: channels = 3; break;    // RGB
        case 3: channels = 1; break;    // palette
        case 4: channels = 2; break;    // grey + alpha
        case 6: channels = 4; break;    // RGBA
        default: return false;
    }
    if (depth != 8 || interlace != 0 || w == 0 || h == 0 || w > 4096 || h > 4096 || (type == 3 && palette.empty()))
        return false;
    const size_t stride = (size_t)w * channels;
    std::vector<uint8_t> raw((stride + 1) * h);
    uLongf rawLen = (uLongf)raw.size();
    if (uncompress(raw.data(), &rawLen, z.data(), (uLong)z.size()) != Z_OK || rawLen != raw.size())
        return false;
    // the filters undone in place, row by row
    for (uint32_t y = 0; y < h; y++)
    {
        uint8_t* row = &raw[(stride + 1) * y + 1];
        const uint8_t* up = y ? &raw[(stride + 1) * (y - 1) + 1] : nullptr;
        const int filter = row[-1];
        for (size_t x = 0; x < stride; x++)
        {
            const int a = x >= (size_t)channels ? row[x - channels] : 0;
            const int b = up ? up[x] : 0;
            const int c = (up && x >= (size_t)channels) ? up[x - channels] : 0;
            int v = row[x];
            switch (filter)
            {
                case 0: break;
                case 1: v += a; break;
                case 2: v += b; break;
                case 3: v += (a + b) / 2; break;
                case 4: v += Paeth(a, b, c); break;
                default: return false;
            }
            row[x] = (uint8_t)v;
        }
    }
    pic.W = (int)w;
    pic.H = (int)h;
    pic.Rgba.resize((size_t)w * h * 4);
    for (uint32_t y = 0; y < h; y++)
    {
        const uint8_t* row = &raw[(stride + 1) * y + 1];
        uint8_t* dst = &pic.Rgba[(size_t)w * 4 * y];
        for (uint32_t x = 0; x < w; x++, dst += 4)
        {
            const uint8_t* s = row + (size_t)x * channels;
            switch (type)
            {
                case 0: dst[0] = dst[1] = dst[2] = s[0]; dst[3] = 255; break;
                case 2: dst[0] = s[0]; dst[1] = s[1]; dst[2] = s[2]; dst[3] = 255; break;
                case 3:
                {
                    const size_t i = s[0];
                    const bool in = i * 3 + 2 < palette.size();
                    dst[0] = in ? palette[i * 3] : 0;
                    dst[1] = in ? palette[i * 3 + 1] : 0;
                    dst[2] = in ? palette[i * 3 + 2] : 0;
                    dst[3] = i < trns.size() ? trns[i] : 255;
                    break;
                }
                case 4: dst[0] = dst[1] = dst[2] = s[0]; dst[3] = s[1]; break;
                default: memcpy(dst, s, 4); break;
            }
        }
    }
    return true;
}

bool WritePpmPair(const std::string& prefix, const Picture& top, const Picture& bottom)
{
    auto one = [](const std::string& path, const Picture& pic) -> bool
    {
        if (pic.Empty())
            return false;
        std::string out = "P6\n" + std::to_string(pic.W) + " " + std::to_string(pic.H) + "\n255\n";
        const size_t head = out.size();
        out.resize(head + (size_t)pic.W * pic.H * 3);
        for (size_t i = 0, n = (size_t)pic.W * pic.H; i < n; i++)
            memcpy(&out[head + i * 3], &pic.Rgba[i * 4], 3);
        return WriteFileAtomic(path, out.data(), out.size());
    };
    const bool a = one(prefix + "_top.ppm", top);
    const bool b = one(prefix + "_bot.ppm", bottom);
    return a && b;
}

// ---- slots ----

void StateSlots::Init(const std::string& dir, const std::string& base)
{
    Folder = dir;
    Base_ = base;
    // the folder and its parents (the user folder may be new)
    std::string cur;
    for (size_t i = 0; i <= dir.size(); i++)
    {
        if ((i == dir.size() || dir[i] == '/') && !cur.empty())
            mkdir(cur.c_str(), 0777);
        if (i < dir.size())
            cur += dir[i];
    }
    for (int i = 0; i < kStateSlots; i++)
        Forget(i);
}

std::string StateSlots::StatePath(int slot) const
{
    return Folder + "/" + Base_ + "_" + std::to_string(slot) + ".mst";
}

std::string StateSlots::ThumbPath(int slot) const
{
    return Folder + "/" + Base_ + "_" + std::to_string(slot) + ".png";
}

StateSlots::Info StateSlots::Get(int slot) const
{
    Info in;
    struct stat st;
    if (slot >= 0 && slot < kStateSlots && stat(StatePath(slot).c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0)
    {
        in.Used = true;
        in.When = st.st_mtime;
        in.Console = Dsi::StateConsole(StatePath(slot));
    }
    return in;
}

const Picture& StateSlots::Thumb(int slot)
{
    static const Picture none;
    if (slot < 0 || slot >= kStateSlots)
        return none;
    if (!Loaded[slot])
    {
        Loaded[slot] = true;
        if (!ReadPng(ThumbPath(slot), Cache[slot]))
            Cache[slot] = Picture();
    }
    return Cache[slot];
}

void StateSlots::PutThumb(int slot, const Picture& stacked)
{
    if (slot < 0 || slot >= kStateSlots)
        return;
    Cache[slot] = stacked;
    Loaded[slot] = true;
    Job j;
    j.Path = ThumbPath(slot);
    j.A = stacked;
    Queue(std::move(j));
}

void StateSlots::PutShot(const std::string& prefix, Picture&& top, Picture&& bottom)
{
    Job j;
    j.Path = prefix;
    j.Shot = true;
    j.A = std::move(top);
    j.B = std::move(bottom);
    Queue(std::move(j));
}

void StateSlots::Queue(Job&& job)
{
    std::lock_guard<std::mutex> lk(M);
    Jobs.push_back(std::move(job));
    if (!Writer.joinable())
        Writer = std::thread([this] { WriterLoop(); });
    Cv.notify_one();
}

void StateSlots::Flush()
{
    {
        std::unique_lock<std::mutex> lk(M);
        IdleCv.wait(lk, [this] { return Jobs.empty() && !Writing; });
        Quit = true;
    }
    Cv.notify_one();
    if (Writer.joinable())
        Writer.join();
    Quit = false;
}

// at normal priority (not the real time level of the emulation thread it was
// started from): the files land while the menu goes on
void StateSlots::WriterLoop()
{
    pthread_setname_np(pthread_self(), "mn-slotfiles");
    sched_param sp {};
    sched_setscheduler(0, SCHED_OTHER, &sp);
    std::unique_lock<std::mutex> lk(M);
    for (;;)
    {
        Cv.wait(lk, [this] { return !Jobs.empty() || Quit; });
        if (Jobs.empty())
            return;
        Job j = std::move(Jobs.front());
        Jobs.pop_front();
        Writing = true;
        lk.unlock();
        if (j.Shot)
        {
            if (WritePpmPair(j.Path, j.A, j.B))
                fprintf(stderr, "shot: %s_top.ppm %s_bot.ppm (%dx%d)\n", j.Path.c_str(), j.Path.c_str(), j.A.W, j.A.H);
            else
                fprintf(stderr, "shot: could not write %s_*.ppm\n", j.Path.c_str());
        }
        else if (WritePng(j.Path, j.A))
        {
            if (Landed)
                Landed(j.Path);
        }
        else
            fprintf(stderr, "savestate: could not write the picture %s: %s\n", j.Path.c_str(), strerror(errno));
        lk.lock();
        Writing = false;
        IdleCv.notify_all();
    }
}

void StateSlots::Forget(int slot)
{
    if (slot < 0 || slot >= kStateSlots)
        return;
    Cache[slot] = Picture();
    Loaded[slot] = false;
}

// ---- the copy of the output ----

bool FrameGrab::Start(melonDS::VKRenderer& vk)
{
    Release(vk);
    melonDS::Vulkan::Image& out = vk.GetOutput();
    if (!out || !vk.OutputValid() || out.Layers < 2)
        return false;
    melonDS::Vulkan::Scheduler& sched = vk.GetScheduler();
    W = out.Width;
    H = out.Height;
    const VkDeviceSize layerBytes = (VkDeviceSize)W * H * 4;
    if (!sched.CreateBuffer(Buf, layerBytes * 2, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, true) || !Buf.Map)
    {
        fprintf(stderr, "savestate: no memory to read the screens back\n");
        sched.DestroyBuffer(Buf);
        Buf = melonDS::Vulkan::Buffer();
        return false;
    }
    sched.EndPass();
    sched.UseTransferSrc(out);
    VkBufferImageCopy regions[2] {};
    for (uint32_t l = 0; l < 2; l++)
    {
        VkBufferImageCopy& r = regions[l];
        r.bufferOffset = layerBytes * l;
        r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        r.imageSubresource.baseArrayLayer = l;
        r.imageSubresource.layerCount = 1;
        r.imageExtent = {W, H, 1};
    }
    sched.Rec().CopyImageToBuffer(out.Img, out.Layout, Buf.Buf, 2, regions);
    sched.UseHostReadBuffer(Buf.Buf);
    Tick = sched.Submit();
    Done = false;
    return Tick != 0;
}

bool FrameGrab::Finish(melonDS::VKRenderer& vk, bool block)
{
    if (!Tick)
        return false;
    if (Done)
        return true;
    melonDS::Vulkan::Scheduler& sched = vk.GetScheduler();
    if (!block && !sched.IsDone(Tick))
        return false;
    sched.Wait(Tick);
    if (!Buf.Coherent)
    {
        VkMappedMemoryRange range {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = Buf.Mem;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        melonDS::Vulkan::vkInvalidateMappedMemoryRanges(sched.Ctx.Device, 1, &range);
    }
    Pixels.assign(Buf.Map, Buf.Map + (size_t)W * H * 4 * 2);
    sched.DestroyBuffer(Buf);
    Buf = melonDS::Vulkan::Buffer();
    Done = true;
    return true;
}

bool FrameGrab::Screens(Picture& top, Picture& bottom) const
{
    if (!Done || Pixels.empty())
        return false;
    const size_t layer = (size_t)W * H * 4;
    for (int l = 0; l < 2; l++)
    {
        Picture& p = l == 0 ? top : bottom;
        p.W = (int)W;
        p.H = (int)H;
        p.Rgba.assign(Pixels.begin() + layer * l, Pixels.begin() + layer * (l + 1));
        for (size_t i = 3; i < p.Rgba.size(); i += 4)
            p.Rgba[i] = 255;
    }
    return true;
}

bool FrameGrab::Thumbnail(Picture& stacked, int w, int h) const
{
    if (!Done || Pixels.empty() || w <= 0 || h <= 0)
        return false;
    stacked.W = w;
    stacked.H = h * 2;
    stacked.Rgba.assign((size_t)w * h * 2 * 4, 0);
    const size_t layer = (size_t)W * H * 4;
    for (int l = 0; l < 2; l++)
    {
        const uint8_t* src = Pixels.data() + layer * l;
        for (int y = 0; y < h; y++)
        {
            // the source rows and columns that fall into this pixel (an area average)
            const uint32_t y0 = (uint32_t)((uint64_t)y * H / h), y1 = std::max(y0 + 1, (uint32_t)((uint64_t)(y + 1) * H / h));
            for (int x = 0; x < w; x++)
            {
                const uint32_t x0 = (uint32_t)((uint64_t)x * W / w), x1 = std::max(x0 + 1, (uint32_t)((uint64_t)(x + 1) * W / w));
                uint32_t sum[3] = {0, 0, 0};
                for (uint32_t sy = y0; sy < y1; sy++)
                {
                    const uint8_t* row = src + ((size_t)sy * W + x0) * 4;
                    for (uint32_t sx = x0; sx < x1; sx++, row += 4)
                    {
                        sum[0] += row[0];
                        sum[1] += row[1];
                        sum[2] += row[2];
                    }
                }
                const uint32_t n = (y1 - y0) * (x1 - x0);
                uint8_t* dst = &stacked.Rgba[(((size_t)l * h + y) * w + x) * 4];
                dst[0] = (uint8_t)(sum[0] / n);
                dst[1] = (uint8_t)(sum[1] / n);
                dst[2] = (uint8_t)(sum[2] / n);
                dst[3] = 255;
            }
        }
    }
    return true;
}

void FrameGrab::Release(melonDS::VKRenderer& vk)
{
    if (Buf.Buf)
    {
        // a copy still on its way: let it land before its memory goes
        if (Tick && !Done)
            vk.GetScheduler().Wait(Tick);
        vk.GetScheduler().DestroyBuffer(Buf);
    }
    Buf = melonDS::Vulkan::Buffer();
    Tick = 0;
    Done = false;
    Pixels.clear();
    Pixels.shrink_to_fit();
}

}
