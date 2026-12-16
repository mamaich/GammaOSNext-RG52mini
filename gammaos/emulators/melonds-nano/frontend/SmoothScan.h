// melonds-nano: a test aid for motion smoothing. With MELONDS_NANO_SMOOTH_SCAN=FIRST:COUNT[:DIR] every in-between
// picture of COUNT shown frames from the FIRST-th on is checked while the game runs, against the real picture
// before it and the one after it: content found in neither (broken edges, flicker, speckles, smears) is counted per
// screen at two scales. One line per picture goes to DIR/scan.txt, and only the worst pictures are written out
// (half size, with the real pictures around them), so a check takes seconds instead of a dump of every frame.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace MelonNano
{

class SmoothScan
{
public:
    ~SmoothScan();
    // reads the switch; false when off
    bool Init();
    bool Wants(int frame) const { return First >= 0 && frame >= First && frame < First + Count; }
    // one shown frame: its in-between picture (null when it had none) and its own, as mapped XRGB8888 buffers
    void Feed(int frame, const uint8_t* between, const uint8_t* real, uint32_t width, uint32_t height, uint32_t pitch);
    // waits for the checks still queued, writes the worst pictures and the totals
    void Finish();

private:
    struct Pic
    {
        int Frame = 0;
        // the buffers as read (one copy each, the frame loop's whole cost), halved to RGB by the checker
        std::shared_ptr<const std::vector<uint8_t>> RawBefore, RawBetween, RawAfter;
        std::vector<uint8_t> Before, Between, After;    // half size RGB
    };
    struct Worst
    {
        int Count = -1, Frame = 0, Screen = 0;
        std::vector<uint8_t> Before, Between, After;
    };
    struct Found
    {
        int Count = 0, X0 = 0, X1 = 0, Y0 = 0, Y1 = 0;
        int Thin = 0;       // made-up pixels before the lone ones are dropped: hairlines, a crack between two polygons
    };

    void Work();
    void Check(Pic& p);
    void Halve(const std::vector<uint8_t>& raw, std::vector<uint8_t>& out) const;
    Found Novel(const std::vector<uint8_t>& m, const std::vector<uint8_t>& a, const std::vector<uint8_t>& b,
                int screen, int shrink, int radius);
    void WritePpm(const std::string& path, const std::vector<uint8_t>& rgb) const;

    int First = -1, Count = 0;
    std::string Dir = "/data/local/tmp";
    uint32_t W = 0, H = 0;      // half size
    uint32_t RowBytes = 0;
    std::shared_ptr<const std::vector<uint8_t>> LastReal;  // the frame before's real picture, as read
    std::deque<Pic> Queue;
    std::mutex Lock;
    std::condition_variable Wake, Room;
    std::vector<std::thread> Workers;
    bool Stop = false, Done = false;
    FILE* Log = nullptr;
    std::mutex LogLock;
    std::vector<Worst> Worsts;  // per screen, the few worst pictures
    long Totals[2][2] = {};     // [screen][coarse, fine]
    long Thins[2] = {};         // [screen]: the fine scale's made-up pixels, hairlines counted
    int Pictures[2][2] = {};    // pictures with made-up content
    int Checked = 0, Repeats[2] = {};
    double ReadUs = 0, WaitUs = 0;
    int Reads = 0;
    // (MELONDS_NANO_SMOOTH_SCAN_REALS=1: every real picture, a quarter of the size each way, to DIR/reals.bin, so a
    // run with smoothing on can be compared with one with it off, frame by frame)
    FILE* Reals = nullptr;
    std::deque<std::shared_ptr<const std::vector<uint8_t>>> RealQueue;
    std::thread RealWriter;
    std::condition_variable RealWake;
};

}
