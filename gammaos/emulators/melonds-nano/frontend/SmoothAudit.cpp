// melonds-nano: the motion smoothing audit (SmoothAudit.h).
#include "SmoothAudit.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace MelonNano
{

namespace
{
// the top screen in the scanout buffer: 1080 x 1920, the DS picture turned a quarter (its 4:3 area 1440 wide in the
// middle of the 1920); half size here
constexpr uint32_t kTopW = 1080, kTopH = 1920;
constexpr int kRadius = 5, kTol = 24, kBack = 5, kFwd = 1;
// a picture fails with more than this many pixels left after the lone ones are dropped
constexpr int kFail = 12;
// (brightness at half of the half-size picture: 2 by 2 pixels to one)
static void QuarterLuma(const std::vector<uint8_t>& rgb, uint32_t w, uint32_t h, std::vector<uint8_t>& out)
{
    const uint32_t qw = w / 2, qh = h / 2;
    out.resize((size_t)qw * qh);
    for (uint32_t y = 0; y < qh; y++)
        for (uint32_t x = 0; x < qw; x++)
        {
            unsigned sum = 0;
            for (int dy = 0; dy < 2; dy++)
                for (int dx = 0; dx < 2; dx++)
                {
                    const uint8_t* p = rgb.data() + ((size_t)(y * 2 + dy) * w + x * 2 + dx) * 3;
                    sum += p[0] * 2 + p[1] * 5 + p[2];
                }
            out[(size_t)y * qw + x] = (uint8_t)(sum / 32);
        }
}

}

SmoothAudit::~SmoothAudit()
{
    Finish();
}

bool SmoothAudit::Init()
{
    if (const char* e = getenv("MELONDS_NANO_SMOOTH_AUDIT_REF"); e && *e)
        RefOut = fopen(e, "wb");
    else if (const char* a = getenv("MELONDS_NANO_SMOOTH_AUDIT"); a && *a)
    {
        std::string s = a;
        if (const size_t c = s.find(':'); c != std::string::npos)
        {
            Dir = s.substr(c + 1);
            s.resize(c);
        }
        RefIn = fopen(s.c_str(), "rb");
        if (RefIn)
        {
            Log = fopen((Dir + "/audit.txt").c_str(), "w");
            Worker = std::thread([this] { Work(); });
        }
        else
            fprintf(stderr, "audit: cannot read %s\n", s.c_str());
    }
    // (MELONDS_NANO_SMOOTH_AUDIT_RANGE=FIRST:COUNT: only those emulated frames)
    if (const char* r = getenv("MELONDS_NANO_SMOOTH_AUDIT_RANGE"))
        sscanf(r, "%d:%d", &First, &Count);
    return On();
}

void SmoothAudit::Halve(const uint8_t* src, uint32_t pitch, std::vector<uint8_t>& out) const
{
    out.resize((size_t)W * H * 3);
    for (uint32_t y = 0; y < H; y++)
    {
        const uint8_t* r0 = src + (size_t)(y * 2) * pitch;
        const uint8_t* r1 = r0 + pitch;
        uint8_t* o = out.data() + (size_t)y * W * 3;
        for (uint32_t x = 0; x < W; x++)
        {
            const uint8_t* a = r0 + x * 8;
            const uint8_t* b = r1 + x * 8;
            // (the panels' buffers hold R G B X in memory)
            o[x * 3 + 0] = (uint8_t)((a[0] + a[4] + b[0] + b[4] + 2) >> 2);
            o[x * 3 + 1] = (uint8_t)((a[1] + a[5] + b[1] + b[5] + 2) >> 2);
            o[x * 3 + 2] = (uint8_t)((a[2] + a[6] + b[2] + b[6] + 2) >> 2);
        }
    }
}

void SmoothAudit::Feed(int presented, long frameNo, const uint8_t* between, const uint8_t* real, uint32_t width, uint32_t height,
                       uint32_t pitch)
{
    if (!On() || width < kTopW || height < kTopH || frameNo < First || frameNo >= (long)First + Count)
        return;
    W = kTopW / 2;
    H = kTopH / 2;
    if (RefOut)
    {
        std::vector<uint8_t> rgb;
        Halve(real, pitch, rgb);
        const int32_t head[4] = {0x41554431, (int32_t)frameNo, (int32_t)W, (int32_t)H};
        fwrite(head, sizeof(head), 1, RefOut);
        fwrite(rgb.data(), 1, rgb.size(), RefOut);
        return;
    }
    for (int which = 0; which < 2; which++)
    {
        const uint8_t* src = which == 0 ? between : real;
        if (!src)
            continue;
        Job j;
        j.Presented = presented;
        j.FrameNo = frameNo;
        j.Which = which == 0 ? 'a' : 'b';
        Halve(src, pitch, j.Rgb);
        std::unique_lock<std::mutex> l(Lock);
        Room.wait(l, [&] { return Queue.size() < 6; });
        Queue.push_back(std::move(j));
        Wake.notify_one();
    }
}

// the real frame with that number as its envelope (each pixel: the lowest and the highest of each channel within
// kRadius of it); the file is read forward as far as needed, frames well behind are dropped
const SmoothAudit::Envelope* SmoothAudit::Real(long frameNo)
{
    while (!RefEnd && RefNext <= frameNo)
    {
        int32_t head[4];
        if (fread(head, sizeof(head), 1, RefIn) != 1 || head[0] != 0x41554431 || head[2] != (int32_t)W || head[3] != (int32_t)H)
        {
            RefEnd = true;
            break;
        }
        // (a frame well before the one asked for is passed over unread: a check of a few frames late in a play
        // otherwise worked through every frame before them, and held the game up for it)
        if (head[1] < frameNo - 2 * kBack - 4)
        {
            if (fseek(RefIn, (long)W * H * 3, SEEK_CUR) != 0)
                RefEnd = true;
            RefNext = head[1] + 1;
            continue;
        }
        std::vector<uint8_t> rgb((size_t)W * H * 3);
        if (fread(rgb.data(), 1, rgb.size(), RefIn) != rgb.size())
        {
            RefEnd = true;
            break;
        }
        RefNext = head[1] + 1;
        Envelope e;
        e.Lo.resize(rgb.size());
        e.Hi.resize(rgb.size());
        // (the lowest and highest over 11 x 11: along the rows, then down the columns, each a window of 8 built by
        // doubling (2, 4, 8) and two of those laid over each other; plain loops the compiler turns into vector code.
        // Pixel by pixel this took 30 ms a frame and held the game at 14 frames a second)
        const int w = (int)W, h = (int)H;
        auto rows = [&](const std::vector<uint8_t>& in, std::vector<uint8_t>& out, bool low)
        {
            // (each row padded by 5 pixels before and 8 + 5 after, its ends repeated)
            const int pw = w + 5 + 13;
            std::vector<uint8_t> p((size_t)pw * 3), a((size_t)pw * 3), c((size_t)pw * 3);
            for (int y = 0; y < h; y++)
            {
                const uint8_t* r = in.data() + (size_t)y * w * 3;
                for (int x = 0; x < pw; x++)
                {
                    const int sx = std::clamp(x - 5, 0, w - 1);
                    p[x * 3] = r[sx * 3];
                    p[x * 3 + 1] = r[sx * 3 + 1];
                    p[x * 3 + 2] = r[sx * 3 + 2];
                }
                const int n3 = pw * 3;
                if (low)
                {
                    for (int q = 0; q < n3 - 3; q++) a[q] = std::min(p[q], p[q + 3]);
                    for (int q = 0; q < n3 - 9; q++) c[q] = std::min(a[q], a[q + 6]);
                    for (int q = 0; q < n3 - 21; q++) a[q] = std::min(c[q], c[q + 12]);
                    uint8_t* o = out.data() + (size_t)y * w * 3;
                    for (int q = 0; q < w * 3; q++) o[q] = std::min(a[q], a[q + 9]);
                }
                else
                {
                    for (int q = 0; q < n3 - 3; q++) a[q] = std::max(p[q], p[q + 3]);
                    for (int q = 0; q < n3 - 9; q++) c[q] = std::max(a[q], a[q + 6]);
                    for (int q = 0; q < n3 - 21; q++) a[q] = std::max(c[q], c[q + 12]);
                    uint8_t* o = out.data() + (size_t)y * w * 3;
                    for (int q = 0; q < w * 3; q++) o[q] = std::max(a[q], a[q + 9]);
                }
            }
        };
        auto cols = [&](const std::vector<uint8_t>& in, std::vector<uint8_t>& out, bool low)
        {
            const size_t rb = (size_t)w * 3;
            auto row = [&](int y) { return in.data() + (size_t)std::clamp(y, 0, h - 1) * rb; };
            std::vector<uint8_t> acc(rb);
            for (int y = 0; y < h; y++)
            {
                memcpy(acc.data(), row(y - kRadius), rb);
                for (int d = -kRadius + 1; d <= kRadius; d++)
                {
                    const uint8_t* r = row(y + d);
                    if (low)
                        for (size_t q = 0; q < rb; q++) acc[q] = std::min(acc[q], r[q]);
                    else
                        for (size_t q = 0; q < rb; q++) acc[q] = std::max(acc[q], r[q]);
                }
                uint8_t* o = out.data() + (size_t)y * rb;
                if (low)
                    for (size_t q = 0; q < rb; q++) o[q] = (uint8_t)std::max(0, (int)acc[q] - kTol);
                else
                    for (size_t q = 0; q < rb; q++) o[q] = (uint8_t)std::min(255, (int)acc[q] + kTol);
            }
        };
        {
            std::vector<uint8_t> t(rgb.size());
            rows(rgb, t, true);
            cols(t, e.Lo, true);
            rows(rgb, t, false);
            cols(t, e.Hi, false);
            // (for the strict check: the least and the most of each pixel's 3 by 3, so a pixel that is a blend of two
            // real neighbours, an edge resampled at another place between the pixel rows, still answers)
            e.Raw.resize(rgb.size() * 2);
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    for (int c = 0; c < 3; c++)
                    {
                        uint8_t lo = 255, hi = 0;
                        for (int dy = -1; dy <= 1; dy++)
                            for (int dx = -1; dx <= 1; dx++)
                            {
                                const uint8_t v = rgb[((size_t)std::clamp(y + dy, 0, h - 1) * w + std::clamp(x + dx, 0, w - 1)) * 3 + c];
                                lo = std::min(lo, v);
                                hi = std::max(hi, v);
                            }
                        e.Raw[((size_t)y * w + x) * 6 + c] = lo;
                        e.Raw[((size_t)y * w + x) * 6 + 3 + c] = hi;
                    }
            QuarterLuma(rgb, (uint32_t)w, (uint32_t)h, e.Luma);
        }
        Reals[head[1]] = std::move(e);
        while (!Reals.empty() && Reals.begin()->first < head[1] - 2 * kBack - 4)
            Reals.erase(Reals.begin());
    }
    const auto it = Reals.find(frameNo);
    return it == Reals.end() ? nullptr : &it->second;
}

void SmoothAudit::Check(Job& j)
{
    const size_t n = (size_t)W * H;
    std::vector<uint8_t> ok(n, 0);
    // (the real frames nearest the picture's moment first; a row all of whose pixels have passed is not looked at
    // again: a clean picture is done after one or two frames)
    std::vector<uint8_t> rowLeft(H, 1);
    int had = 0;
    // (the file is read forward only: the latest frame wanted is asked for first, so every one before it is held)
    Real(j.FrameNo + kFwd);
    static const long order[] = {0, -1, -2, 1, -3, -4, -5};
    static const bool strict = !(getenv("MELONDS_NANO_SMOOTH_AUDIT_STRICT") && getenv("MELONDS_NANO_SMOOTH_AUDIT_STRICT")[0] == '0');
    for (const long d : order)
    {
        if (d < -kBack || d > kFwd)
            continue;
        const Envelope* e = Real(j.FrameNo + d);
        if (!e)
            continue;
        had++;
        const uint8_t* m = j.Rgb.data();
        bool any = false;
        for (uint32_t y = 0; y < H; y++)
        {
            if (!rowLeft[y])
                continue;
            const size_t base = (size_t)y * W;
            const uint8_t* lo = e->Lo.data() + base * 3;
            const uint8_t* hi = e->Hi.data() + base * 3;
            const uint8_t* mm = m + base * 3;
            uint8_t* o = ok.data() + base;
            unsigned left = 0;
            for (uint32_t x = 0; x < W; x++)
            {
                const uint8_t pass = (uint8_t)((mm[x * 3] >= lo[x * 3]) & (mm[x * 3] <= hi[x * 3]) & (mm[x * 3 + 1] >= lo[x * 3 + 1]) &
                                               (mm[x * 3 + 1] <= hi[x * 3 + 1]) & (mm[x * 3 + 2] >= lo[x * 3 + 2]) & (mm[x * 3 + 2] <= hi[x * 3 + 2]));
                // STRICT (the default; MELONDS_NANO_SMOOTH_AUDIT_STRICT=0: the envelope alone): inside the envelope is
                // not enough, any colour between the darkest and the lightest around passes it: streaks of the floor's
                // colour across a bin's dark mouth, the floor being 2 pixels away, went unseen. The pixel must be within
                // the tolerance of a pixel the real frame HAS within the radius (the place itself first, then outward)
                bool found = pass != 0;
                if (found && strict && !o[x])
                {
                    found = false;
                    const uint8_t* raw = e->Raw.data();
                    const int r0 = mm[x * 3], g0 = mm[x * 3 + 1], b0 = mm[x * 3 + 2];
                    for (int ring = 0; ring <= kRadius && !found; ring++)
                        for (int dy = -ring; dy <= ring && !found; dy++)
                        {
                            const int yy = (int)y + dy;
                            if (yy < 0 || yy >= (int)H)
                                continue;
                            const int stepX = (dy == -ring || dy == ring) ? 1 : 2 * ring;
                            for (int dx = -ring; dx <= ring; dx += std::max(stepX, 1))
                            {
                                const int xx = (int)x + dx;
                                if (xx < 0 || xx >= (int)W)
                                    continue;
                                const uint8_t* q = raw + ((size_t)yy * W + xx) * 6;
                                if (r0 >= q[0] - kTol && r0 <= q[3] + kTol && g0 >= q[1] - kTol && g0 <= q[4] + kTol && b0 >= q[2] - kTol && b0 <= q[5] + kTol)
                                {
                                    found = true;
                                    break;
                                }
                            }
                        }
                }
                o[x] |= (uint8_t)found;
                left += !o[x];
            }
            rowLeft[y] = left != 0;
            any = any || left != 0;
        }
        if (!any && had >= 3)
            break;
    }
    if (had < 3)
    {
        Skipped++;
        return;
    }
    // (a failing pixel counts with two more beside it)
    const int w = (int)W, h = (int)H;
    int count = 0, bx0 = w, bx1 = -1, by0 = h, by1 = -1;
    std::vector<uint8_t> bad(n, 0);
    constexpr int kCell = 16;
    const int cw = (w + kCell - 1) / kCell, ch = (h + kCell - 1) / kCell;
    std::vector<int> cells((size_t)cw * ch, 0);
    for (int y = 1; y < h - 1; y++)
        for (int x = 1; x < w - 1; x++)
        {
            if (ok[(size_t)y * w + x])
                continue;
            int near = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    near += !ok[(size_t)(y + dy) * w + x + dx];
            if (near < 3)
                continue;
            bad[(size_t)y * w + x] = 1;
            count++;
            bx0 = std::min(bx0, x);
            bx1 = std::max(bx1, x);
            by0 = std::min(by0, y);
            by1 = std::max(by1, y);
            cells[(size_t)(y / kCell) * cw + x / kCell]++;
        }
    // THE SHAPE CHECK. The colour checks pass a picture whose parts are torn or bent as long as each pixel's colour
    // is found nearby: a bin's dark mouth crossed by streaks of its own rim's colours passed. Here each part of the
    // picture (16 by 16 at a quarter of the size, about 11 DS pixels) is laid over the real frames around its moment,
    // slid up to 6 either way to fit best: what a clean slide leaves is small, a part out of shape leaves much.
    // A line per picture with such parts: 'frame N shown P a: shape C parts, worst V at DS (x,y) ...'
    // (tests, MELONDS_NANO_SMOOTH_AUDIT_SHAPE=0: not; =N: the limit, default 14 grey levels mean)
    {
        static const int shapeLimit = getenv("MELONDS_NANO_SMOOTH_AUDIT_SHAPE") ? atoi(getenv("MELONDS_NANO_SMOOTH_AUDIT_SHAPE")) : 14;
        if (shapeLimit > 0)
        {
            std::vector<uint8_t> lum;
            QuarterLuma(j.Rgb, W, H, lum);
            const int qw = (int)W / 2, qh = (int)H / 2;
            constexpr int kPart = 16, kSlide = 6;
            int parts = 0;
            struct Hit { int V, X, Y; };
            std::vector<Hit> hits;
            for (int cy = kSlide; cy + kPart + kSlide <= qh; cy += kPart)
                for (int cx = kSlide; cx + kPart + kSlide <= qw; cx += kPart)
                {
                    unsigned best = ~0u;
                    int bestFar = 0;
                    static const long shapeOrder[] = {0, -2, 1, -4};      // (the game draws every second frame: the scenes around)
                    for (const long d : shapeOrder)
                    {
                        const Envelope* e = Real(j.FrameNo + d);
                        if (!e || e->Luma.size() != lum.size())
                            continue;
                        for (int ring = 0; ring <= kSlide && best > (unsigned)(5 * kPart * kPart); ring++)
                            for (int sy = -ring; sy <= ring; sy++)
                                for (int sx = -ring; sx <= ring; sx++)
                                {
                                    if (std::max(std::abs(sx), std::abs(sy)) != ring)
                                        continue;
                                    unsigned sad = 0;
                                    for (int y = 0; y < kPart && sad < best; y++)
                                    {
                                        const uint8_t* p = lum.data() + (size_t)(cy + y) * qw + cx;
                                        const uint8_t* q = e->Luma.data() + (size_t)(cy + y + sy) * qw + cx + sx;
                                        for (int x = 0; x < kPart; x++)
                                            sad += (unsigned)std::abs((int)p[x] - (int)q[x]);
                                    }
                                    if (sad < best)
                                    {
                                        // (and how many of its pixels stand far off the real one's there, 48 grey levels:
                                        // a thin streak leaves little in the mean and much here)
                                        best = sad;
                                        bestFar = 0;
                                        for (int y = 0; y < kPart; y++)
                                        {
                                            const uint8_t* p = lum.data() + (size_t)(cy + y) * qw + cx;
                                            const uint8_t* q = e->Luma.data() + (size_t)(cy + y + sy) * qw + cx + sx;
                                            for (int x = 0; x < kPart; x++)
                                                bestFar += std::abs((int)p[x] - (int)q[x]) > 48;
                                        }
                                    }
                                }
                        if (best <= (unsigned)(5 * kPart * kPart))
                            break;
                    }
                    const int mean = (int)(best / (kPart * kPart));
                    // (not where the REAL frames change shape themselves: the scene before against the scene after, the same
                    // part slid the same way. A sprite stepping through its walk, or the camera jumping further than the
                    // slide reaches, leaves as much there, and no picture between could be right by this measure)
                    bool realToo = false;
                    if (best != ~0u && (mean > shapeLimit || bestFar >= 20))
                    {
                        const Envelope* ea = Real(j.FrameNo - 2);
                        const Envelope* eb = Real(j.FrameNo + 1);
                        if (ea && eb && ea->Luma.size() == lum.size() && eb->Luma.size() == lum.size())
                        {
                            unsigned rb = ~0u;
                            int rbFar = 0;
                            for (int sy = -kSlide; sy <= kSlide; sy++)
                                for (int sx = -kSlide; sx <= kSlide; sx++)
                                {
                                    unsigned sad = 0;
                                    int far = 0;
                                    for (int y = 0; y < kPart && sad < rb; y++)
                                    {
                                        const uint8_t* p = eb->Luma.data() + (size_t)(cy + y) * qw + cx;
                                        const uint8_t* q = ea->Luma.data() + (size_t)(cy + y + sy) * qw + cx + sx;
                                        for (int x = 0; x < kPart; x++)
                                        {
                                            const int d = std::abs((int)p[x] - (int)q[x]);
                                            sad += (unsigned)d;
                                            far += d > 48;
                                        }
                                    }
                                    if (sad < rb)
                                    {
                                        rb = sad;
                                        rbFar = far;
                                    }
                                }
                            realToo = rbFar * 2 >= bestFar || (int)(rb / (kPart * kPart)) * 2 >= mean;
                        }
                    }
                    if (best != ~0u && !realToo && (mean > shapeLimit || bestFar >= 20))
                    {
                        parts++;
                        hits.push_back({std::max(mean, bestFar), cx + kPart / 2, cy + kPart / 2});
                    }
                }
            if (parts > 0)
            {
                WarpPictures++;
                WarpCells += parts;
                std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.V > b.V; });
                if (Log)
                {
                    fprintf(Log, "frame %ld shown %d %c: shape %d parts, worst", j.FrameNo, j.Presented, j.Which, parts);
                    for (size_t q = 0; q < hits.size() && q < 3; q++)
                        fprintf(Log, " %d at (%.0f,%.0f)", hits[q].V, ((qh - 1 - hits[q].Y) * 2 - 120) * 256.0 / 720.0, hits[q].X * 2 * 192.0 / 540.0);
                    fprintf(Log, "\n");
                }
            }
        }
    }
    const int k = j.Which == 'a' ? 0 : 1;
    Checked[k]++;
    if (count <= kFail)
        return;
    Failing[k]++;
    Pixels[k] += count;
    // the DS screen's place of a point of the buffer (half size): the picture is turned a quarter, its 4:3 area
    // 720 of the 960 wide: x from the buffer's rows (counted from the far end), y from its columns
    auto dsX = [&](int by) { return ((h - 1 - by) - 120) * 256.0 / 720.0; };
    auto dsY = [&](int bx) { return bx * 192.0 / 540.0; };
    if (Log)
    {
        fprintf(Log, "frame %ld shown %d %c: %d px, DS box x %.0f-%.0f y %.0f-%.0f; most at", j.FrameNo, j.Presented, j.Which, count, dsX(by1), dsX(by0),
                dsY(bx0), dsY(bx1));
        for (int t = 0; t < 3; t++)
        {
            const auto it = std::max_element(cells.begin(), cells.end());
            if (*it <= 0)
                break;
            const int ci = (int)(it - cells.begin());
            fprintf(Log, " (%.0f,%.0f: %d)", dsX((ci / cw) * kCell + kCell / 2), dsY((ci % cw) * kCell + kCell / 2), *it);
            *it = 0;
        }
        fprintf(Log, "\n");
    }
    // the worst pictures, marked
    if (Worsts.size() < 8 || count > Worsts.back().Count)
    {
        Worst wst;
        wst.Count = count;
        wst.Presented = j.Presented;
        wst.FrameNo = j.FrameNo;
        wst.Which = j.Which;
        wst.Rgb = j.Rgb;
        // (tests, MELONDS_NANO_SMOOTH_AUDIT_PLAIN=1: as shown, unmarked, to see what the failing pixels look like)
        static const bool plain = getenv("MELONDS_NANO_SMOOTH_AUDIT_PLAIN") && getenv("MELONDS_NANO_SMOOTH_AUDIT_PLAIN")[0] == '1';
        for (size_t i = 0; i < n && !plain; i++)
            if (bad[i])
            {
                wst.Rgb[i * 3] = 255;
                wst.Rgb[i * 3 + 1] = 0;
                wst.Rgb[i * 3 + 2] = 255;
            }
        Worsts.push_back(std::move(wst));
        std::sort(Worsts.begin(), Worsts.end(), [](const Worst& a, const Worst& b) { return a.Count > b.Count; });
        if (Worsts.size() > 8)
            Worsts.pop_back();
    }
}

void SmoothAudit::Work()
{
    for (;;)
    {
        Job j;
        {
            std::unique_lock<std::mutex> l(Lock);
            Wake.wait(l, [&] { return Stop || !Queue.empty(); });
            if (Queue.empty())
                return;
            j = std::move(Queue.front());
            Queue.pop_front();
            Room.notify_one();
        }
        Check(j);
    }
}

void SmoothAudit::Finish()
{
    if (RefOut)
    {
        fclose(RefOut);
        RefOut = nullptr;
    }
    if (!RefIn)
        return;
    {
        std::lock_guard<std::mutex> l(Lock);
        Stop = true;
        Wake.notify_all();
    }
    if (Worker.joinable())
        Worker.join();
    fclose(RefIn);
    RefIn = nullptr;
    if (Log)
    {
        fprintf(Log, "total in-between: %ld checked, %ld failing, %ld px\n", Checked[0], Failing[0], Pixels[0]);
        fprintf(Log, "total own: %ld checked, %ld failing, %ld px\n", Checked[1], Failing[1], Pixels[1]);
        fprintf(Log, "skipped (no real frames around): %ld\n", Skipped);
        fprintf(Log, "total shape: %ld pictures with parts out of shape, %ld parts\n", WarpPictures, WarpCells);
        fclose(Log);
        Log = nullptr;
    }
    for (size_t i = 0; i < Worsts.size(); i++)
    {
        char name[96];
        snprintf(name, sizeof(name), "/audit_w%zu_f%05ld_%c.ppm", i, Worsts[i].FrameNo, Worsts[i].Which);
        if (FILE* f = fopen((Dir + name).c_str(), "wb"))
        {
            fprintf(f, "P6\n%u %u\n255\n", W, H);
            fwrite(Worsts[i].Rgb.data(), 1, Worsts[i].Rgb.size(), f);
            fclose(f);
        }
    }
    fprintf(stderr, "audit: in-between %ld checked %ld failing %ld px | own %ld checked %ld failing %ld px\n", Checked[0], Failing[0], Pixels[0],
            Checked[1], Failing[1], Pixels[1]);
}

}
