// melonds-nano: a test aid for motion smoothing, the audit. A run with the smoothing OFF and
// MELONDS_NANO_SMOOTH_AUDIT_REF=FILE writes every shown frame's top screen (half size, with the emulated frame's number)
// to FILE: the real frames. A run of the same play with the smoothing ON and MELONDS_NANO_SMOOTH_AUDIT=FILE[:DIR] then
// checks every picture it shows, the in-between one and the frame's own, against the real frames around its moment (5
// before to 1 after): a pixel passes when, in one of them, the colours within 5 pixels of its place span its colour.
// What fails is content no real frame has there: a shard, a wedge, a line, a gap, a texture or shade that is wrong.
// DIR/audit.txt gets one line per failing picture (how many pixels, where on the DS screen), the totals, and the worst
// pictures are written out with the failing pixels marked. Both runs must play the same (a savestate and
// MELONDS_NANO_TEST_KEYS): the frames are matched by their numbers.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace MelonNano
{

class SmoothAudit
{
public:
    ~SmoothAudit();
    // reads the switches; false when off
    bool Init();
    bool On() const { return RefOut != nullptr || RefIn != nullptr; }
    // one shown frame: its in-between picture (null when it had none) and its own, as mapped XRGB8888 buffers
    void Feed(int presented, long frameNo, const uint8_t* between, const uint8_t* real, uint32_t width, uint32_t height, uint32_t pitch);
    void Finish();

private:
    struct Job
    {
        int Presented = 0;
        long FrameNo = 0;
        char Which = 'b';
        std::vector<uint8_t> Rgb;   // the top screen, half size
    };
    struct Envelope
    {
        std::vector<uint8_t> Lo, Hi;
        std::vector<uint8_t> Raw;      // (the real frame itself, for the strict check)
        std::vector<uint8_t> Luma;     // (its brightness at a quarter of the size, for the shape check)
    };
    struct Worst
    {
        int Count = 0, Presented = 0;
        long FrameNo = 0;
        char Which = 'b';
        std::vector<uint8_t> Rgb;
    };

    void Halve(const uint8_t* src, uint32_t pitch, std::vector<uint8_t>& out) const;
    void Work();
    void Check(Job& j);
    const Envelope* Real(long frameNo);

    FILE* RefOut = nullptr;
    FILE* RefIn = nullptr;
    std::string Dir = "/data/local/tmp";
    uint32_t W = 0, H = 0;      // the top screen, half size (as it lies in the buffer)
    long RefNext = -1;          // the number of the record the file stands at (-1: not read yet)
    bool RefEnd = false;
    std::map<long, Envelope> Reals;
    std::deque<Job> Queue;
    std::mutex Lock;
    std::condition_variable Wake, Room;
    std::thread Worker;
    bool Stop = false;
    FILE* Log = nullptr;
    std::vector<Worst> Worsts;
    long Checked[2] = {}, Failing[2] = {}, Pixels[2] = {}, Skipped = 0;
    long WarpPictures = 0, WarpCells = 0;      // (the shape check: pictures with a part out of shape, the parts)
    int First = 0, Count = 1 << 30;
};

}
