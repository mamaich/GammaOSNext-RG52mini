// melonds-nano: the motion smoothing check that runs with the game (MELONDS_NANO_SMOOTH_SCAN), see SmoothScan.h.
#include "SmoothScan.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace MelonNano
{

namespace
{
// The Duo's buffer: the top panel's part is the first 1080 x 1920 (portrait, turned), the bottom's the rows below.
// At half size: the top part 540 x 960, the bottom from row 960.
constexpr int kTopW = 540, kTopH = 960;
constexpr int kTol = 30;        // colour distance (sum of channels) that still counts as the same look
constexpr int kKeep = 3;        // worst pictures kept per screen
}

SmoothScan::~SmoothScan()
{
    Finish();
}

bool SmoothScan::Init()
{
    const char* e = getenv("MELONDS_NANO_SMOOTH_SCAN");
    if (!e || !*e)
        return false;
    First = atoi(e);
    if (const char* c = strchr(e, ':'))
    {
        Count = atoi(c + 1);
        if (const char* d = strchr(c + 1, ':'))
            Dir = d + 1;
    }
    if (First < 0 || Count <= 0)
    {
        First = -1;
        return false;
    }
    Log = fopen((Dir + "/scan.txt").c_str(), "w");
    if (!Log)
    {
        First = -1;
        return false;
    }
    fprintf(Log, "# frame screen: coarse made-up (quarter px, 12 px search) box | fine made-up (half px, 6 px search) box"
                 " | repeat (the in-between equals the picture before or after)\n");
    if (getenv("MELONDS_NANO_SMOOTH_SCAN_REALS") && getenv("MELONDS_NANO_SMOOTH_SCAN_REALS")[0] == '1')
    {
        Reals = fopen((Dir + "/reals.bin").c_str(), "wb");
        if (Reals)
            RealWriter = std::thread([this]
            {
                for (;;)
                {
                    std::shared_ptr<const std::vector<uint8_t>> raw;
                    {
                        std::unique_lock<std::mutex> l(Lock);
                        RealWake.wait(l, [&] { return Stop || !RealQueue.empty(); });
                        if (RealQueue.empty())
                            return;
                        raw = RealQueue.front();
                        RealQueue.pop_front();
                        Room.notify_all();
                    }
                    // a quarter each way, each pixel the mean of its 4 x 4: header width, height, then RGB
                    const uint32_t w = W / 2, h = H / 2;
                    std::vector<uint8_t> q((size_t)w * h * 3);
                    for (uint32_t y = 0; y < h; y++)
                        for (uint32_t x = 0; x < w; x++)
                            for (int c = 0; c < 3; c++)
                            {
                                int s = 0;
                                for (int j = 0; j < 4; j++)
                                    for (int i = 0; i < 4; i++)
                                        s += (*raw)[(size_t)(y * 4 + j) * RowBytes + (x * 4 + i) * 4 + c];
                                q[((size_t)y * w + x) * 3 + c] = (uint8_t)((s + 8) / 16);
                            }
                    const uint32_t hd[2] = {w, h};
                    fwrite(hd, sizeof(hd), 1, Reals);
                    fwrite(q.data(), 1, q.size(), Reals);
                }
            });
    }
    // (three checkers on their own threads; the frame loop waits only when they fall far behind)
    for (int i = 0; i < 3; i++)
        Workers.emplace_back([this] { Work(); });
    return true;
}

void SmoothScan::Feed(int frame, const uint8_t* between, const uint8_t* real, uint32_t width, uint32_t height, uint32_t pitch)
{
    W = width / 2;
    H = height / 2;
    RowBytes = width * 4;
    // (the panels' buffers are uncached: one wide copy each, row by row; the checkers do the rest)
    auto read = [&](const uint8_t* src)
    {
        auto v = std::make_shared<std::vector<uint8_t>>((size_t)RowBytes * height);
        for (uint32_t y = 0; y < height; y++)
            memcpy(v->data() + (size_t)y * RowBytes, src + (size_t)y * pitch, RowBytes);
        return std::shared_ptr<const std::vector<uint8_t>>(std::move(v));
    };
    const auto t0 = std::chrono::steady_clock::now();
    Pic p;
    p.Frame = frame;
    p.RawAfter = read(real);
    if (between && LastReal)
    {
        p.RawBetween = read(between);
        p.RawBefore = LastReal;
    }
    LastReal = p.RawAfter;
    if (Reals)
    {
        std::unique_lock<std::mutex> l(Lock);
        Room.wait(l, [&] { return RealQueue.size() < 8; });
        RealQueue.push_back(p.RawAfter);
        RealWake.notify_one();
    }
    const auto t1 = std::chrono::steady_clock::now();
    ReadUs += std::chrono::duration<double, std::micro>(t1 - t0).count();
    Reads++;
    if (!p.RawBetween)
        return;
    std::unique_lock<std::mutex> l(Lock);
    Room.wait(l, [&] { return Queue.size() < 8; });
    WaitUs += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t1).count();
    Queue.push_back(std::move(p));
    Wake.notify_one();
}

void SmoothScan::Work()
{
    for (;;)
    {
        Pic p;
        {
            std::unique_lock<std::mutex> l(Lock);
            Wake.wait(l, [&] { return Stop || !Queue.empty(); });
            if (Queue.empty())
                return;
            p = std::move(Queue.front());
            Queue.pop_front();
            Room.notify_one();
        }
        Check(p);
    }
}

SmoothScan::Found SmoothScan::Novel(const std::vector<uint8_t>& m, const std::vector<uint8_t>& a, const std::vector<uint8_t>& b,
                                    int screen, int shrink, int radius)
{
    // the screen's part at half size, shrunk further by `shrink` (box mean)
    const int x0 = 0, y0 = screen ? kTopH : 0;
    const int sw = (screen ? (int)W : kTopW) / shrink, sh = (screen ? (int)H - kTopH : kTopH) / shrink;
    auto take = [&](const std::vector<uint8_t>& src, std::vector<int16_t>& out)
    {
        out.assign((size_t)sw * sh * 3, 0);
        const int n = shrink * shrink;
        for (int y = 0; y < sh; y++)
            for (int x = 0; x < sw; x++)
                for (int c = 0; c < 3; c++)
                {
                    int s = 0;
                    for (int j = 0; j < shrink; j++)
                        for (int i = 0; i < shrink; i++)
                            s += src[((size_t)(y0 + y * shrink + j) * W + x0 + x * shrink + i) * 3 + c];
                    out[((size_t)y * sw + x) * 3 + c] = (int16_t)((s + n / 2) / n);
                }
    };
    std::vector<int16_t> M, A, B;
    take(m, M);
    take(a, A);
    take(b, B);
    // a pixel is made up when no pixel within the radius of either real picture looks like it
    auto found = [&](const std::vector<int16_t>& R, int x, int y)
    {
        const int16_t* q = &M[((size_t)y * sw + x) * 3];
        // (nearest offsets first: most pixels match at once)
        for (int r = 0; r <= radius; r++)
            for (int dy = -r; dy <= r; dy++)
                for (int dx = -r; dx <= r; dx++)
                {
                    if (std::max(std::abs(dx), std::abs(dy)) != r)
                        continue;
                    const int xx = std::clamp(x + dx, 0, sw - 1), yy = std::clamp(y + dy, 0, sh - 1);
                    const int16_t* o = &R[((size_t)yy * sw + xx) * 3];
                    if (std::abs(q[0] - o[0]) + std::abs(q[1] - o[1]) + std::abs(q[2] - o[2]) <= kTol)
                        return true;
                }
        return false;
    };
    std::vector<uint8_t> bad((size_t)sw * sh), open((size_t)sw * sh, 0);
    for (int y = 0; y < sh; y++)
        for (int x = 0; x < sw; x++)
            bad[(size_t)y * sw + x] = !found(A, x, y) && !found(B, x, y);
    int thin = 0;
    for (size_t i = 0; i < bad.size(); i++)
        thin += bad[i];
    // (an opening by 2 x 2: only made-up areas at least two pixels wide each way count, lone pixels are noise)
    for (int y = 0; y + 1 < sh; y++)
        for (int x = 0; x + 1 < sw; x++)
        {
            const size_t i = (size_t)y * sw + x;
            if (bad[i] && bad[i + 1] && bad[i + sw] && bad[i + sw + 1])
                open[i] = open[i + 1] = open[i + sw] = open[i + sw + 1] = 1;
        }
    Found f;
    f.Thin = thin;
    f.X0 = f.Y0 = 1 << 30;
    f.X1 = f.Y1 = -1;
    const int s = shrink * 2;   // to panel pixels
    for (int y = 0; y < sh; y++)
        for (int x = 0; x < sw; x++)
        {
            if (!open[(size_t)y * sw + x])
                continue;
            f.Count++;
            // (the top screen turned upright as the tools show it: across is the buffer's rows from the bottom)
            const int px = screen ? x * s : 1920 - 1 - y * s, py = screen ? y * s : x * s;
            f.X0 = std::min(f.X0, px);
            f.X1 = std::max(f.X1, px);
            f.Y0 = std::min(f.Y0, py);
            f.Y1 = std::max(f.Y1, py);
        }
    return f;
}

// half size, each pixel the mean of its 2 x 2, as MELONDS_NANO_SMOOTH_DUMP_HALF writes it
void SmoothScan::Halve(const std::vector<uint8_t>& raw, std::vector<uint8_t>& out) const
{
    out.resize((size_t)W * H * 3);
    for (uint32_t y = 0; y < H; y++)
    {
        const uint8_t* p0 = raw.data() + (size_t)(y * 2) * RowBytes;
        const uint8_t* p1 = p0 + RowBytes;
        uint8_t* o = out.data() + (size_t)y * W * 3;
        for (uint32_t x = 0; x < W; x++)
            for (int c = 0; c < 3; c++)
                o[x * 3 + c] = (uint8_t)((p0[x * 8 + c] + p0[x * 8 + 4 + c] + p1[x * 8 + c] + p1[x * 8 + 4 + c] + 2) / 4);
    }
}

void SmoothScan::Check(Pic& p)
{
    Halve(*p.RawBefore, p.Before);
    Halve(*p.RawBetween, p.Between);
    Halve(*p.RawAfter, p.After);
    p.RawBefore.reset();
    p.RawBetween.reset();
    p.RawAfter.reset();
    for (int screen = 0; screen < 2; screen++)
    {
        // (repeat: the in-between is the picture before or after, on this screen)
        auto same = [&](const std::vector<uint8_t>& r)
        {
            const int y0 = screen ? kTopH : 0, y1 = screen ? (int)H : kTopH, w = screen ? (int)W : kTopW;
            long d = 0;
            for (int y = y0; y < y1; y++)
            {
                const uint8_t* a = &p.Between[(size_t)y * W * 3];
                const uint8_t* b = &r[(size_t)y * W * 3];
                for (int x = 0; x < w * 3; x++)
                    d += std::abs(a[x] - b[x]);
            }
            return d < (long)w * (y1 - y0) / 4;
        };
        const bool rep = same(p.Before) || same(p.After);
        const bool still = rep && same(p.Before) && same(p.After);
        const Found c = Novel(p.Between, p.Before, p.After, screen, 2, 3);
        const Found f = Novel(p.Between, p.Before, p.After, screen, 1, 3);
        std::lock_guard<std::mutex> l(LogLock);
        Checked += screen == 0;
        Totals[screen][0] += c.Count;
        Totals[screen][1] += f.Count;
        Thins[screen] += f.Thin;
        Pictures[screen][0] += c.Count > 0;
        Pictures[screen][1] += f.Count > 0;
        Repeats[screen] += rep && !still;
        if (c.Count || f.Count || f.Thin > 40 || (rep && !still))
            fprintf(Log, "f%d %s: %d [%d-%d %d-%d] | %d [%d-%d %d-%d] thin %d%s\n", p.Frame, screen ? "bot" : "top",
                    c.Count, c.X0, c.X1, c.Y0, c.Y1, f.Count, f.X0, f.X1, f.Y0, f.Y1, f.Thin, rep && !still ? " | repeat" : "");
        // keep the few worst pictures of each screen
        int slot = -1, least = 1 << 30, have = 0;
        for (size_t i = 0; i < Worsts.size(); i++)
            if (Worsts[i].Screen == screen)
            {
                have++;
                if (Worsts[i].Count < least)
                {
                    least = Worsts[i].Count;
                    slot = (int)i;
                }
            }
        // (ranked by the hairline count too: a crack is thin)
        const int rank = f.Count * 4 + f.Thin;
        if (rank == 0)
            continue;
        if (have < kKeep)
        {
            Worsts.push_back({});
            slot = (int)Worsts.size() - 1;
        }
        else if (rank <= least)
            continue;
        Worsts[slot] = {rank, p.Frame, screen, p.Before, p.Between, p.After};
    }
}

void SmoothScan::WritePpm(const std::string& path, const std::vector<uint8_t>& rgb) const
{
    if (FILE* f = fopen(path.c_str(), "wb"))
    {
        fprintf(f, "P6\n%u %u\n255\n", W, H);
        fwrite(rgb.data(), 1, rgb.size(), f);
        fclose(f);
    }
}

void SmoothScan::Finish()
{
    if (Done || First < 0)
        return;
    Done = true;
    {
        std::lock_guard<std::mutex> l(Lock);
        Stop = true;
    }
    Wake.notify_all();
    RealWake.notify_all();
    for (auto& t : Workers)
        t.join();
    if (RealWriter.joinable())
        RealWriter.join();
    if (Reals)
        fclose(Reals);
    std::sort(Worsts.begin(), Worsts.end(), [](const Worst& a, const Worst& b) { return a.Count > b.Count; });
    for (const Worst& w : Worsts)
    {
        char n[64];
        snprintf(n, sizeof(n), "/w%05d_%s", w.Frame, w.Screen ? "bot" : "top");
        WritePpm(Dir + n + "_p.ppm", w.Before);
        WritePpm(Dir + n + "_a.ppm", w.Between);
        WritePpm(Dir + n + "_b.ppm", w.After);
        fprintf(Log, "worst f%d %s: %d fine\n", w.Frame, w.Screen ? "bot" : "top", w.Count);
    }
    for (int s = 0; s < 2; s++)
        fprintf(Log, "total %s: %d pictures checked, coarse %d pictures %ld px, fine %d pictures %ld px, repeats %d, thin %ld\n",
                s ? "bot" : "top", Checked, Pictures[s][0], Totals[s][0], Pictures[s][1], Totals[s][1], Repeats[s], Thins[s]);
    fprintf(Log, "cost: reading %.2f ms a frame (%d frames), waiting for the checkers %.2f ms a frame\n",
            Reads ? ReadUs / Reads / 1000 : 0.0, Reads, Reads ? WaitUs / Reads / 1000 : 0.0);
    fclose(Log);
    Log = nullptr;
}

}
