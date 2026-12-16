/*
    Copyright 2026 TheGammaSqueeze

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonds-nano is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonds-nano. If not, see http://www.gnu.org/licenses/.
*/

// The archive layouts, as the readers below take them apart:
//
// zip: the end of central directory record (the last 22 bytes, or up to 64 KB earlier
// when a comment follows it), with a zip64 record before it for large archives, points
// to the central directory: one header per file (method, CRC, sizes, the offset of the
// file's local header). The file's packed data follows its local header, whose name
// and extra field lengths may differ from the central ones.
//
// 7z: a 32 byte start header (signature, the offset, size and CRC of the file list at
// the end). The file list, usually itself packed ("encoded header"), describes the
// packed streams, the blocks ("folders": a chain of coders turning one packed stream
// into one unpacked stream), how each block's stream splits into files ("substreams")
// with their CRCs, and the files (names, which ones have no data). A file's data is a
// range of its block's unpacked stream; a solid block holds many files one after the
// other.

#include "ArchiveRead.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <mutex>

#include <zlib.h>

#ifdef MELONDS_NANO_HAVE_LZMA
#include "Bra.h"
#include "Delta.h"
#include "Lzma2Dec.h"
#include "LzmaDec.h"
#endif

namespace MelonNano
{
namespace Archive
{

namespace
{

constexpr size_t kReadPiece = 1u << 20;             // one read of packed data
constexpr uint64_t kDropReadEvery = 64ull << 20;    // the packed data read is dropped from the cache this often
constexpr size_t kDecodeStep = 4u << 20;            // output per decoder call: the progress and stop granularity
constexpr uint64_t kSettleStep = 32ull << 20;       // the target goes to storage in pieces of this size
constexpr uint64_t kSmallRing = 4ull << 20;         // an LZMA ring up to this size lives in memory
constexpr uint64_t kMaxDirectory = 64ull << 20;     // a larger zip directory or 7z file list is refused
constexpr uint64_t kFilterLookahead = 16;           // bytes a branch filter may need past the file's end
constexpr size_t kFilterBuffer = 1u << 20;

uint16_t Le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t Le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
uint64_t Le64(const uint8_t* p) { return (uint64_t)Le32(p) | (uint64_t)Le32(p + 4) << 32; }

Fail Why(Status s, std::string detail) { return Fail {s, std::move(detail)}; }
Fail Damaged(std::string detail) { return Why(Status::Damaged, std::move(detail)); }
Fail Unsupported(std::string detail) { return Why(Status::Unsupported, std::move(detail)); }

std::string Mb(uint64_t bytes)
{
    char s[32];
    snprintf(s, sizeof(s), "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    return s;
}

uint32_t Crc32(uint32_t crc, const uint8_t* p, uint64_t len)
{
    while (len)
    {
        const uInt part = (uInt)std::min<uint64_t>(len, 1u << 30);
        crc = (uint32_t)crc32(crc, p, part);
        p += part;
        len -= part;
    }
    return crc;
}

// All of [off, off + len) or false (errno says why; EIO when the file ends first).
bool ReadAt(int fd, uint64_t off, void* buf, size_t len)
{
    uint8_t* p = (uint8_t*)buf;
    while (len)
    {
        const ssize_t got = pread(fd, p, len, (off_t)off);
        if (got < 0)
        {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (got == 0)
        {
            errno = EIO;
            return false;
        }
        p += got;
        off += (uint64_t)got;
        len -= (size_t)got;
    }
    return true;
}

Fail ReadFailed(const char* what)
{
    return Why(Status::ReadError, std::string("could not read ") + what + ": " + strerror(errno));
}

// ---- storage faults on the mappings ----

constexpr int kGuardSlots = 4;
struct GuardedRange
{
    std::atomic<uintptr_t> Lo {0}, Hi {0};
};
GuardedRange Guarded[kGuardSlots];
std::atomic<bool> Faulted {false};
std::mutex GuardLock;
int GuardUsers = 0;
struct sigaction PreviousBus;
uintptr_t GuardPage = 4096;

void OnStorageFault(int sig, siginfo_t* info, void* context)
{
    const uintptr_t at = (uintptr_t)info->si_addr;
    for (GuardedRange& r : Guarded)
    {
        const uintptr_t lo = r.Lo.load(std::memory_order_acquire);
        const uintptr_t hi = r.Hi.load(std::memory_order_acquire);
        if (lo && at >= lo && at < hi)
        {
            // a blank page over the address lets the access finish; the unpack sees
            // the mark at its next check and gives up
            void* page = (void*)(at & ~(GuardPage - 1));
            mmap(page, GuardPage, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
            Faulted.store(true, std::memory_order_release);
            return;
        }
    }
    // not on one of our mappings: whatever handled it before
    if (PreviousBus.sa_flags & SA_SIGINFO)
    {
        if (PreviousBus.sa_sigaction)
        {
            PreviousBus.sa_sigaction(sig, info, context);
            return;
        }
    }
    else if (PreviousBus.sa_handler != SIG_DFL && PreviousBus.sa_handler != SIG_IGN)
    {
        PreviousBus.sa_handler(sig);
        return;
    }
    // the access runs again and ends the process the way it would have without us
    signal(sig, SIG_DFL);
}

// ---- filters ----

enum class FilterKind : uint8_t { None, X86, Arm, ArmThumb, PowerPc, Sparc, Itanium, Delta };

struct FilterSpec
{
    FilterKind Kind = FilterKind::None;
    unsigned DeltaDistance = 1;
};

class FilterState
{
public:
    explicit FilterState(const FilterSpec& s) : Spec(s)
    {
#ifdef MELONDS_NANO_HAVE_LZMA
        Delta_Init(History);
#endif
    }
    FilterKind Kind() const { return Spec.Kind; }
    // Undoes the filter on data[0, size) that sits at stream position `at`; returns
    // how much of it is final (the rest needs the bytes that follow).
    size_t Run(uint8_t* data, size_t size, uint32_t at)
    {
#ifdef MELONDS_NANO_HAVE_LZMA
        switch (Spec.Kind)
        {
        case FilterKind::X86: return x86_Convert(data, size, at, &X86State, 0);
        case FilterKind::Arm: return ARM_Convert(data, size, at, 0);
        case FilterKind::ArmThumb: return ARMT_Convert(data, size, at, 0);
        case FilterKind::PowerPc: return PPC_Convert(data, size, at, 0);
        case FilterKind::Sparc: return SPARC_Convert(data, size, at, 0);
        case FilterKind::Itanium: return IA64_Convert(data, size, at, 0);
        case FilterKind::Delta: Delta_Decode(History, Spec.DeltaDistance, data, size); return size;
        default: return size;
        }
#else
        (void)data;
        (void)at;
        return size;
#endif
    }

private:
    FilterSpec Spec;
    uint32_t X86State = 0;
    uint8_t History[256] {};
};

// ---- where decoded bytes go ----

// Takes the stream a decoder produces (a zip file's data, a 7z block's stream), runs
// it through the filter, keeps the entry's range of it (skip bytes in, the target's
// size long) and writes that into the target, summing its CRC. Now and then it looks
// for a stop request and a storage fault, and settles the target: what was written is
// handed to storage, and what the decoder no longer reads back is waited for and
// dropped from the page cache.
class Sink
{
public:
    Sink(Target& t, uint64_t skip, uint64_t streamEnd, const FilterSpec& filter)
        : T(t), Skip(skip), End(streamEnd), Flt(filter)
    {
        if (Flt.Kind() != FilterKind::None)
            FilterBuf.resize(kFilterBuffer);
    }

    // a decoder may write the stream straight into the target
    bool Direct() const { return Skip == 0 && Flt.Kind() == FilterKind::None; }
    uint8_t* Here() const { return T.Base + Written; }
    // stream bytes the decoder still has to produce
    uint64_t Need() const { return End - Fed; }
    // the decoder reads back this far behind its write position in the target
    void KeepBehind(uint64_t n) { Keep = n; }

    // n more bytes of the stream at p (in direct mode p may be Here(): nothing is copied)
    bool Put(const uint8_t* p, size_t n)
    {
        Fed += n;
        if (Flt.Kind() == FilterKind::None)
            return Emit(p, n);
        while (n)
        {
            const size_t take = std::min(n, FilterBuf.size() - Held);
            memcpy(FilterBuf.data() + Held, p, take);
            Held += take;
            p += take;
            n -= take;
            const size_t done = Flt.Run(FilterBuf.data(), Held, (uint32_t)Out);
            if (!done && Held == FilterBuf.size())
            {
                Fault = Damaged("a filter made no progress");
                return false;
            }
            if (done && !Emit(FilterBuf.data(), done))
                return false;
            memmove(FilterBuf.data(), FilterBuf.data() + done, Held - done);
            Held -= done;
        }
        return true;
    }

    // the decoder is done: the few bytes a filter held back go out as they are (the
    // stream's end, or past the entry)
    bool Finish()
    {
        if (Held)
        {
            const size_t n = Held;
            Held = 0;
            if (!Emit(FilterBuf.data(), n))
                return false;
        }
        Settle();
        return !Fault.Failed();
    }

    uint64_t Bytes() const { return Written; }
    uint32_t Crc() const { return Sum; }
    const Fail& Problem() const { return Fault; }

private:
    bool Emit(const uint8_t* p, size_t n)
    {
        const uint64_t from = Out, to = Out + n;
        Out = to;
        const uint64_t lo = std::max(from, Skip), hi = std::min(to, Skip + T.Size);
        if (hi > lo)
        {
            const uint8_t* src = p + (lo - from);
            uint8_t* dst = T.Base + (lo - Skip);
            if (src != dst)
                memcpy(dst, src, (size_t)(hi - lo));
            Sum = Crc32(Sum, dst, hi - lo);
            Written = hi - Skip;
            if (T.Done)
                T.Done->store(Written, std::memory_order_relaxed);
        }
        if (Out - Looked >= kDecodeStep || Written == T.Size)
        {
            Looked = Out;
            if (T.Cancel && T.Cancel->load(std::memory_order_relaxed))
            {
                Fault = Why(Status::Cancelled, "stopped on request");
                return false;
            }
            if (MapFaulted())
            {
                Fault = Why(Status::WriteError, "storage failed under the unpacked game (full, or an I/O error)");
                return false;
            }
            Settle();
        }
        return true;
    }

    void Settle()
    {
        if (T.Fd < 0)
            return;
        // start writing out what came since the last time
        if (Written - Started >= kSettleStep || (Written == T.Size && Written > Started))
        {
            sync_file_range(T.Fd, (off_t)Started, (off_t)(Written - Started), SYNC_FILE_RANGE_WRITE);
            Started = Written;
        }
        // what the decoder will not read again: on storage, then out of the cache
        if (Written > Keep + kSettleStep)
        {
            const uint64_t upTo = (Written - Keep - kSettleStep) & ~(kSettleStep - 1);
            if (upTo > Dropped)
            {
                sync_file_range(T.Fd, (off_t)Dropped, (off_t)(upTo - Dropped),
                                SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
                madvise(T.Base + Dropped, (size_t)(upTo - Dropped), MADV_DONTNEED);
                posix_fadvise(T.Fd, (off_t)Dropped, (off_t)(upTo - Dropped), POSIX_FADV_DONTNEED);
                Dropped = upTo;
            }
        }
    }

    Target& T;
    const uint64_t Skip, End;
    uint64_t Fed = 0;           // stream bytes taken from the decoder
    uint64_t Out = 0;           // stream bytes past the filter
    uint64_t Written = 0;       // bytes of the entry in the target
    uint64_t Looked = 0;        // Out at the last look for a stop or a fault
    uint32_t Sum = 0;
    uint64_t Keep = 0, Started = 0, Dropped = 0;
    FilterState Flt;
    std::vector<uint8_t> FilterBuf;
    size_t Held = 0;
    Fail Fault;
};

// ---- where packed bytes come from ----

// One range of the archive, read in large pieces; what was used is dropped from the
// page cache as the read goes on (the archive is read once).
class Input
{
public:
    Input(int fd, uint64_t start, uint64_t length)
        : Fd(fd), Pos(start), End(start + length), DroppedTo(start), Buf(kReadPiece)
    {
        posix_fadvise(Fd, (off_t)start, (off_t)length, POSIX_FADV_SEQUENTIAL);
    }

    // at least one byte waiting; false at the range's end, or on a read error (Error())
    bool Fill()
    {
        if (At < Have)
            return true;
        if (Pos >= End || Failed)
            return false;
        const size_t want = (size_t)std::min<uint64_t>(Buf.size(), End - Pos);
        if (!ReadAt(Fd, Pos, Buf.data(), want))
        {
            Failed = true;
            Errno = errno;
            return false;
        }
        Pos += want;
        At = 0;
        Have = want;
        if (Pos - DroppedTo >= kDropReadEvery + kReadPiece)
        {
            const uint64_t upTo = Pos - kReadPiece;
            posix_fadvise(Fd, (off_t)DroppedTo, (off_t)(upTo - DroppedTo), POSIX_FADV_DONTNEED);
            DroppedTo = upTo;
        }
        return true;
    }
    const uint8_t* Data() const { return Buf.data() + At; }
    size_t Avail() const { return Have - At; }
    void Use(size_t n) { At += n; }
    // why Fill() returned false
    Fail Ended() const
    {
        if (Failed)
        {
            errno = Errno;
            return ReadFailed("the archive");
        }
        return Damaged("the packed data ends before the file does (the archive is cut short)");
    }

private:
    int Fd;
    uint64_t Pos, End, DroppedTo;
    std::vector<uint8_t> Buf;
    size_t At = 0, Have = 0;
    bool Failed = false;
    int Errno = 0;
};

// ---- decoders ----

Fail CopyStream(Input& in, Sink& out)
{
    for (uint64_t left = out.Need(); left;)
    {
        if (!in.Fill())
            return in.Ended();
        const size_t n = (size_t)std::min<uint64_t>(in.Avail(), left);
        if (!out.Put(in.Data(), n))
            return out.Problem();
        in.Use(n);
        left -= n;
    }
    return {};
}

Fail InflateStream(Input& in, Sink& out)
{
    z_stream zs {};
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK)
        return Why(Status::WriteError, "zlib could not start (no memory)");
    struct End { z_stream* Z; ~End() { inflateEnd(Z); } } end {&zs};
    std::vector<uint8_t> buf;
    if (!out.Direct())
        buf.resize(kReadPiece);
    for (uint64_t left = out.Need(); left;)
    {
        if (zs.avail_in == 0)
        {
            if (!in.Fill())
                return in.Ended();
            zs.next_in = (Bytef*)in.Data();
            zs.avail_in = (uInt)std::min<size_t>(in.Avail(), 1u << 30);
        }
        uint8_t* dst = out.Direct() ? out.Here() : buf.data();
        const uInt room = (uInt)std::min<uint64_t>(left, out.Direct() ? kDecodeStep : buf.size());
        zs.next_out = dst;
        zs.avail_out = room;
        const uInt given = zs.avail_in;
        const int r = inflate(&zs, Z_NO_FLUSH);
        in.Use(given - zs.avail_in);
        const size_t made = room - zs.avail_out;
        if (made)
        {
            if (!out.Put(dst, made))
                return out.Problem();
            left -= made;
        }
        if (r == Z_STREAM_END)
        {
            if (left)
                return Damaged("the deflate data ends before the file does");
            break;
        }
        if (r == Z_DATA_ERROR || r == Z_NEED_DICT || r == Z_STREAM_ERROR)
            return Damaged(std::string("the deflate data is damaged") + (zs.msg ? std::string(" (") + zs.msg + ")" : ""));
        if (r == Z_MEM_ERROR)
            return Why(Status::WriteError, "zlib ran out of memory");
        // Z_OK, or Z_BUF_ERROR when it needs more input: the next pass reads it
    }
    return {};
}

#ifdef MELONDS_NANO_HAVE_LZMA
void* LzAlloc(ISzAllocPtr, size_t n) { return malloc(n); }
void LzFree(ISzAllocPtr, void* p) { free(p); }
const ISzAlloc kLzAlloc = {LzAlloc, LzFree};
#endif

// The dictionary size an LZMA (5 property bytes) or LZMA2 (1 byte) stream declares; 0
// when the properties are not valid.
uint64_t DictionaryOf(const std::vector<uint8_t>& props, bool lzma2)
{
    if (lzma2)
    {
        if (props.size() < 1 || props[0] > 40)
            return 0;
        if (props[0] == 40)
            return 0xFFFFFFFFull;
        return (uint64_t)(2u | (props[0] & 1u)) << (props[0] / 2 + 11);
    }
    if (props.size() < 5)
        return 0;
    return std::max<uint64_t>(Le32(props.data() + 1), 4096);
}

uint64_t RingSize(uint64_t dictionary, uint64_t streamBytes)
{
    const uint64_t n = std::min(dictionary, streamBytes);
    return std::max<uint64_t>((n + 4095) & ~4095ull, 4096);
}

// The LZMA history when the decoder cannot use the target itself: a ring, in memory
// when small, else in a scratch file next to the target that is deleted as soon as it
// is open (its pages can then go to storage instead of staying in memory).
class Ring
{
public:
    ~Ring()
    {
        if (Base)
            munmap(Base, Size);
        Guard.reset();
        if (Fd >= 0)
            close(Fd);
    }

    Fail Make(uint64_t size, const std::string& dir)
    {
        Size = (size_t)size;
        if (size <= kSmallRing || dir.empty())
        {
            void* m = mmap(nullptr, Size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (m == MAP_FAILED)
                return Why(Status::WriteError, "no memory for the " + Mb(size) + " LZMA window");
            Base = (uint8_t*)m;
            return {};
        }
        Fd = open(dir.c_str(), O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
        if (Fd < 0)
        {
            // a file system without unnamed files: a named one, removed at once
            std::string name = dir + "/ring.XXXXXX";
            Fd = mkostemp(&name[0], O_CLOEXEC);
            if (Fd >= 0)
                unlink(name.c_str());
        }
        if (Fd < 0)
            return Why(Status::WriteError, "could not make the LZMA window file in " + dir + ": " + strerror(errno));
        if (fallocate(Fd, 0, 0, (off_t)Size) != 0)
        {
            if (errno == ENOSPC)
                return Why(Status::NoSpace, "no room for the " + Mb(size) + " LZMA window");
            if (ftruncate(Fd, (off_t)Size) != 0)
                return Why(Status::WriteError, std::string("could not size the LZMA window file: ") + strerror(errno));
        }
        void* m = mmap(nullptr, Size, PROT_READ | PROT_WRITE, MAP_SHARED, Fd, 0);
        if (m == MAP_FAILED)
            return Why(Status::WriteError, std::string("could not map the LZMA window file: ") + strerror(errno));
        Base = (uint8_t*)m;
        Guard.reset(new MapGuard(Base, Size));
        return {};
    }

    uint8_t* Base = nullptr;
    size_t Size = 0;

private:
    int Fd = -1;
    std::unique_ptr<MapGuard> Guard;
};

Fail LzmaStream(Input& in, Sink& out, const std::vector<uint8_t>& props, bool lzma2, const std::string& scratchDir)
{
#ifdef MELONDS_NANO_HAVE_LZMA
    const uint64_t dictionary = DictionaryOf(props, lzma2);
    if (!dictionary)
        return Damaged(std::string("its ") + (lzma2 ? "LZMA2" : "LZMA") + " settings are not valid");
    const uint64_t need = out.Need();
    Ring ring;
    uint8_t* dic = nullptr;
    size_t dicSize = 0;
    if (out.Direct())
    {
        // the target is the history: the whole file, so the ring never turns
        dic = out.Here();
        dicSize = (size_t)need;
        out.KeepBehind(dictionary);
    }
    else
    {
        if (Fail f = ring.Make(RingSize(dictionary, need), scratchDir); f.Failed())
            return f;
        dic = ring.Base;
        dicSize = ring.Size;
    }

    CLzmaDec one;
    CLzma2Dec two;
    LzmaDec_Construct(&one);
    Lzma2Dec_Construct(&two);
    SRes r = lzma2 ? Lzma2Dec_AllocateProbs(&two, props[0], &kLzAlloc)
                   : LzmaDec_AllocateProbs(&one, props.data(), (unsigned)props.size(), &kLzAlloc);
    if (r != SZ_OK)
        return r == SZ_ERROR_MEM ? Why(Status::WriteError, "no memory for the LZMA decoder")
                                 : Unsupported(std::string("LZMA settings this decoder does not take"));
    struct Probs
    {
        CLzmaDec* One;
        CLzma2Dec* Two;
        ~Probs()
        {
            LzmaDec_FreeProbs(One, &kLzAlloc);
            Lzma2Dec_FreeProbs(Two, &kLzAlloc);
        }
    } probs {&one, &two};
    CLzmaDec& core = lzma2 ? two.decoder : one;
    core.dic = dic;
    core.dicBufSize = dicSize;
    if (lzma2)
        Lzma2Dec_Init(&two);
    else
        LzmaDec_Init(&one);

    for (uint64_t left = need; left;)
    {
        if (core.dicPos == dicSize)
            core.dicPos = 0;
        const size_t start = core.dicPos;
        const size_t limit = start + (size_t)std::min<uint64_t>(std::min<uint64_t>(left, dicSize - start), kDecodeStep);
        const bool haveInput = in.Fill();
        SizeT srcLen = haveInput ? in.Avail() : 0;
        ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
        r = lzma2 ? Lzma2Dec_DecodeToDic(&two, limit, in.Data(), &srcLen, LZMA_FINISH_ANY, &status)
                  : LzmaDec_DecodeToDic(&one, limit, in.Data(), &srcLen, LZMA_FINISH_ANY, &status);
        in.Use(srcLen);
        if (r != SZ_OK)
            return Damaged(std::string("the ") + (lzma2 ? "LZMA2" : "LZMA") + " data is damaged");
        const size_t made = core.dicPos - start;
        if (made)
        {
            if (!out.Put(dic + start, made))
                return out.Problem();
            left -= made;
            continue;
        }
        if (srcLen == 0)
        {
            if (status == LZMA_STATUS_FINISHED_WITH_MARK)
                return Damaged("the LZMA data ends before the file does");
            if (!haveInput)
                return in.Ended();
            return Damaged("the LZMA data is damaged");
        }
    }
    return {};
#else
    (void)in;
    (void)out;
    (void)props;
    (void)lzma2;
    (void)scratchDir;
    return Unsupported("LZMA (this build has no LZMA decoder)");
#endif
}

// ---- zip ----

constexpr uint32_t kZipLocal = 0x04034b50;
constexpr uint32_t kZipCentral = 0x02014b50;
constexpr uint32_t kZipEnd = 0x06054b50;
constexpr uint32_t kZip64End = 0x06064b50;
constexpr uint32_t kZip64Locator = 0x07064b50;

const char* ZipMethodName(uint16_t m)
{
    switch (m)
    {
    case 0: return "stored";
    case 8: return "deflate";
    case 9: return "Deflate64";
    case 12: return "BZip2";
    case 14: return "LZMA";
    case 93: return "Zstandard";
    case 95: return "XZ";
    case 98: return "PPMd";
    case 99: return "AES encryption";
    default: return nullptr;
    }
}

class ZipReader final : public Reader
{
public:
    ZipReader(int fd, uint64_t size) : Fd(fd), FileSize(size) {}

    Fail Load()
    {
        // the end record: in the last 22 bytes, or up to 64 KB of comment earlier
        const uint64_t tailLen = std::min<uint64_t>(FileSize, 22 + 0xFFFF + 20);
        std::vector<uint8_t> tail((size_t)tailLen);
        if (tailLen < 22 || !ReadAt(Fd, FileSize - tailLen, tail.data(), tail.size()))
            return tailLen < 22 ? Damaged("too short for a zip") : ReadFailed("the zip's end");
        size_t at = 0;
        bool found = false;
        for (size_t i = tail.size() - 22 + 1; i-- > 0;)
        {
            if (Le32(&tail[i]) == kZipEnd && i + 22 + Le16(&tail[i + 20]) <= tail.size())
            {
                at = i;
                found = true;
                break;
            }
        }
        if (!found)
            return Damaged("no zip directory at its end (cut short, or not a zip)");
        const uint64_t endAt = FileSize - tailLen + at;
        uint64_t disk = Le16(&tail[at + 4]), dirDisk = Le16(&tail[at + 6]);
        uint64_t count = Le16(&tail[at + 10]);
        uint64_t dirSize = Le32(&tail[at + 12]), dirAt = Le32(&tail[at + 16]);
        uint64_t dirLimit = endAt;
        if (at >= 20 && Le32(&tail[at - 20]) == kZip64Locator)
        {
            // zip64: the real counts and offsets are in the record the locator points at
            const uint64_t recAt = Le64(&tail[at - 20 + 8]);
            uint8_t rec[56];
            if (recAt + sizeof(rec) > endAt)
                return Damaged("its zip64 record points outside the file");
            if (!ReadAt(Fd, recAt, rec, sizeof(rec)))
                return ReadFailed("the zip64 record");
            if (Le32(rec) != kZip64End)
                return Damaged("its zip64 record is not where the locator says");
            disk = Le32(rec + 16);
            dirDisk = Le32(rec + 20);
            count = Le64(rec + 32);
            dirSize = Le64(rec + 40);
            dirAt = Le64(rec + 48);
            dirLimit = recAt;
        }
        if (disk != 0 || dirDisk != 0)
            return Unsupported("a zip split into several parts");
        if (dirAt > dirLimit || dirSize > dirLimit - dirAt)
            return Damaged("its directory points outside the file");
        if (dirSize > kMaxDirectory)
            return Unsupported("a zip directory of " + Mb(dirSize));
        DirEnd = dirAt;
        std::vector<uint8_t> dir((size_t)dirSize);
        if (!dir.empty() && !ReadAt(Fd, dirAt, dir.data(), dir.size()))
            return ReadFailed("the zip directory");

        size_t p = 0;
        for (uint64_t k = 0; k < count; k++)
        {
            if (p + 46 > dir.size() || Le32(&dir[p]) != kZipCentral)
                return Damaged("its directory is cut short or garbled");
            const uint8_t* h = &dir[p];
            Entry e;
            e.Flags = Le16(h + 8);
            e.Method = Le16(h + 10);
            e.Crc = Le32(h + 16);
            e.HasCrc = true;
            uint64_t packed = Le32(h + 20), size = Le32(h + 24), where = Le32(h + 42);
            const size_t nameLen = Le16(h + 28), extraLen = Le16(h + 30), noteLen = Le16(h + 32);
            if (p + 46 + nameLen + extraLen + noteLen > dir.size())
                return Damaged("its directory is cut short or garbled");
            e.Name.assign((const char*)h + 46, nameLen);
            // zip64 sizes and offset: in order, only those whose 32 bit field is all ones
            const uint8_t* x = h + 46 + nameLen;
            for (size_t q = 0; q + 4 <= extraLen;)
            {
                const uint16_t id = Le16(x + q), len = Le16(x + q + 2);
                if (q + 4 + len > extraLen)
                    break;
                if (id == 0x0001)
                {
                    const uint8_t* v = x + q + 4;
                    size_t vLeft = len;
                    for (uint64_t* field : {&size, &packed, &where})
                    {
                        if (*field != 0xFFFFFFFFull)
                            continue;
                        if (vLeft < 8)
                            return Damaged("a zip64 field is cut short");
                        *field = Le64(v);
                        v += 8;
                        vLeft -= 8;
                    }
                }
                q += 4 + len;
            }
            e.Size = size;
            e.Packed = packed;
            e.Where = where;
            p += 46 + nameLen + extraLen + noteLen;
            if (!e.Name.empty() && e.Name.back() == '/')
                continue;   // a folder
            Files.push_back(std::move(e));
        }
        return {};
    }

    const char* Format() const override { return "zip"; }

    std::string MethodOf(const Entry& e) const override
    {
        const char* n = ZipMethodName(e.Method);
        return n ? n : "method " + std::to_string(e.Method);
    }

    Fail Check(const Entry& e) const override
    {
        if (e.Flags & 1 || e.Method == 99)
            return Why(Status::Encrypted, "the file is password protected");
        if (e.Method == 0 || e.Method == 8)
            return {};
        if (e.Method == 14)
        {
#ifdef MELONDS_NANO_HAVE_LZMA
            return {};
#else
            return Unsupported("LZMA (this build has no LZMA decoder)");
#endif
        }
        return Unsupported(MethodOf(e));
    }

    uint64_t ScratchBytes(const Entry&) const override { return 0; }

    Fail Unpack(const Entry& e, Target& t) override
    {
        uint8_t local[30];
        if (e.Where + sizeof(local) > DirEnd)
            return Damaged("a file's header points outside the archive");
        if (!ReadAt(Fd, e.Where, local, sizeof(local)))
            return ReadFailed("a file's header");
        if (Le32(local) != kZipLocal)
            return Damaged("a file's header is not where the directory says");
        const uint64_t dataAt = e.Where + 30 + Le16(local + 26) + Le16(local + 28);
        if (dataAt > DirEnd || e.Packed > DirEnd - dataAt)
            return Damaged("a file's data runs past the archive's directory (cut short?)");
        Input in(Fd, dataAt, e.Packed);
        Sink out(t, 0, e.Size, FilterSpec {});
        Fail f;
        if (e.Method == 0)
        {
            if (e.Packed != e.Size)
                return Damaged("a stored file's sizes disagree");
            f = CopyStream(in, out);
        }
        else if (e.Method == 8)
            f = InflateStream(in, out);
        else if (e.Method == 14)
        {
            // version (2 bytes), properties size (2), the properties, then the stream
            uint8_t head[4];
            for (uint8_t& b : head)
            {
                if (!in.Fill())
                    return in.Ended();
                b = *in.Data();
                in.Use(1);
            }
            std::vector<uint8_t> props(Le16(head + 2));
            for (uint8_t& b : props)
            {
                if (!in.Fill())
                    return in.Ended();
                b = *in.Data();
                in.Use(1);
            }
            f = LzmaStream(in, out, props, false, t.ScratchDir);
        }
        else
            return Check(e);
        if (f.Failed())
            return f;
        if (!out.Finish())
            return out.Problem();
        if (out.Bytes() != e.Size)
            return Damaged("the file came out shorter than the directory says");
        if (out.Crc() != e.Crc)
        {
            char s[96];
            snprintf(s, sizeof(s), "the unpacked file fails its CRC (%08x, the archive says %08x)", out.Crc(), e.Crc);
            return Damaged(s);
        }
        return {};
    }

private:
    int Fd;
    uint64_t FileSize;
    uint64_t DirEnd = 0;    // where the file data ends: the directory's start
};

// ---- 7z ----

constexpr uint8_t k7zMagic[6] = {'7', 'z', 0xBC, 0xAF, 0x27, 0x1C};

// the property ids of the file list
enum : uint64_t
{
    kEnd = 0x00,
    kHeader = 0x01,
    kArchiveProperties = 0x02,
    kAdditionalStreamsInfo = 0x03,
    kMainStreamsInfo = 0x04,
    kFilesInfo = 0x05,
    kPackInfo = 0x06,
    kUnpackInfo = 0x07,
    kSubStreamsInfo = 0x08,
    kSize = 0x09,
    kCrc = 0x0A,
    kFolder = 0x0B,
    kCodersUnpackSize = 0x0C,
    kNumUnpackStream = 0x0D,
    kEmptyStream = 0x0E,
    kName = 0x11,
    kEncodedHeader = 0x17,
};

// the coder ids (their bytes read as one big endian number)
enum : uint64_t
{
    kCopy = 0x00,
    kDelta = 0x03,
    kX86 = 0x03030103,
    kBcj2 = 0x0303011B,
    kPowerPc = 0x03030205,
    kItanium = 0x03030401,
    kArm = 0x03030501,
    kArmThumb = 0x03030701,
    kSparc = 0x03030805,
    kArm64 = 0x0A,
    kRiscV = 0x0B,
    kLzma = 0x030101,
    kLzma2 = 0x21,
    kPpmd = 0x030401,
    kDeflate = 0x040108,
    kDeflate64 = 0x040109,
    kBzip2 = 0x040202,
    kAes = 0x06F10701,
    kZstd = 0x04F71101,
};

std::string CoderName(uint64_t id)
{
    switch (id)
    {
    case kCopy: return "copy";
    case kDelta: return "delta";
    case kX86: return "x86";
    case kBcj2: return "BCJ2";
    case kPowerPc: return "PowerPC";
    case kItanium: return "IA64";
    case kArm: return "ARM";
    case kArmThumb: return "ARM Thumb";
    case kSparc: return "SPARC";
    case kArm64: return "ARM64";
    case kRiscV: return "RISC-V";
    case kLzma: return "LZMA";
    case kLzma2: return "LZMA2";
    case kPpmd: return "PPMd";
    case kDeflate: return "deflate";
    case kDeflate64: return "Deflate64";
    case kBzip2: return "BZip2";
    case kAes: return "AES encryption";
    case kZstd: return "Zstandard";
    default:
    {
        char s[40];
        snprintf(s, sizeof(s), "method %llx", (unsigned long long)id);
        return s;
    }
    }
}

// Reads the fields of a 7z file list out of memory; any read past the end sets Bad()
// and returns zeros from then on.
class Cursor
{
public:
    Cursor(const uint8_t* p, size_t n) : P(p), N(n) {}
    bool Bad() const { return Broken; }
    size_t Left() const { return N - At; }

    uint8_t Byte()
    {
        if (At >= N)
        {
            Broken = true;
            return 0;
        }
        return P[At++];
    }
    uint32_t U32()
    {
        const uint8_t* p = Take(4);
        return p ? Le32(p) : 0;
    }
    // a 7z number: the leading one bits of the first byte count the bytes that follow
    // (low byte first), the rest of the first byte is the top of the value
    uint64_t Num()
    {
        const uint8_t first = Byte();
        uint64_t v = 0;
        uint8_t mask = 0x80;
        for (int i = 0; i < 8; i++)
        {
            if ((first & mask) == 0)
                return v | ((uint64_t)(first & (mask - 1)) << (8 * i));
            v |= (uint64_t)Byte() << (8 * i);
            mask >>= 1;
        }
        return v;
    }
    // a count of items that each take at least a byte: more than is left is damage
    uint64_t Count()
    {
        const uint64_t n = Num();
        if (n > Left() * 8 + 8)
            Broken = true;
        return Broken ? 0 : n;
    }
    const uint8_t* Take(uint64_t n)
    {
        if (n > N - At)
        {
            Broken = true;
            At = N;
            return nullptr;
        }
        const uint8_t* p = P + At;
        At += (size_t)n;
        return p;
    }
    // n bits, the first in the top bit of the first byte
    std::vector<bool> Bits(uint64_t n)
    {
        std::vector<bool> out;
        const uint8_t* p = Take((n + 7) / 8);
        if (!p)
            return out;
        out.resize((size_t)n);
        for (uint64_t i = 0; i < n; i++)
            out[(size_t)i] = (p[i / 8] >> (7 - i % 8)) & 1;
        return out;
    }
    // a byte saying all are set, or the bits
    std::vector<bool> BitsOrAll(uint64_t n)
    {
        if (Byte())
            return std::vector<bool>((size_t)n, true);
        return Bits(n);
    }

private:
    const uint8_t* P;
    size_t N;
    size_t At = 0;
    bool Broken = false;
};

std::string Utf8FromUtf16(const uint8_t* p, size_t units)
{
    std::string out;
    for (size_t i = 0; i < units; i++)
    {
        uint32_t c = Le16(p + 2 * i);
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < units)
        {
            const uint32_t low = Le16(p + 2 * (i + 1));
            if (low >= 0xDC00 && low < 0xE000)
            {
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                i++;
            }
        }
        if (c < 0x80)
            out += (char)c;
        else if (c < 0x800)
        {
            out += (char)(0xC0 | (c >> 6));
            out += (char)(0x80 | (c & 0x3F));
        }
        else if (c < 0x10000)
        {
            out += (char)(0xE0 | (c >> 12));
            out += (char)(0x80 | ((c >> 6) & 0x3F));
            out += (char)(0x80 | (c & 0x3F));
        }
        else
        {
            out += (char)(0xF0 | (c >> 18));
            out += (char)(0x80 | ((c >> 12) & 0x3F));
            out += (char)(0x80 | ((c >> 6) & 0x3F));
            out += (char)(0x80 | (c & 0x3F));
        }
    }
    return out;
}

class SevenZipReader final : public Reader
{
public:
    SevenZipReader(int fd, uint64_t size) : Fd(fd), FileSize(size) {}

    Fail Load()
    {
        uint8_t start[32];
        if (FileSize < sizeof(start))
            return Damaged("too short for a 7z");
        if (!ReadAt(Fd, 0, start, sizeof(start)))
            return ReadFailed("the 7z start header");
        if (memcmp(start, k7zMagic, sizeof(k7zMagic)) != 0)
            return Damaged("not a 7z");
        if (Crc32(0, start + 12, 20) != Le32(start + 8))
            return Damaged("its start header fails its CRC");
        const uint64_t listAt = Le64(start + 12), listSize = Le64(start + 20);
        const uint32_t listCrc = Le32(start + 28);
        if (listSize == 0)
            return {};      // an empty archive
        if (listAt > FileSize - 32 || listSize > FileSize - 32 - listAt)
            return Damaged("its file list lies past the end (cut short, or one part of a split archive)");
        if (listSize > kMaxDirectory)
            return Unsupported("a 7z file list of " + Mb(listSize));
        std::vector<uint8_t> list((size_t)listSize);
        if (!ReadAt(Fd, 32 + listAt, list.data(), list.size()))
            return ReadFailed("the 7z file list");
        if (Crc32(0, list.data(), list.size()) != listCrc)
            return Damaged("its file list fails its CRC");

        // the file list is usually packed itself, as a block of its own
        for (int depth = 0; depth < 4; depth++)
        {
            Cursor c(list.data(), list.size());
            const uint64_t id = c.Num();
            if (id == kHeader)
                return ReadHeader(c);
            if (id != kEncodedHeader)
                return Damaged("its file list starts with an unknown record");
            Streams s;
            if (Fail f = ReadStreams(c, s); f.Failed())
                return f;
            if (s.Blocks.empty())
                return Damaged("its packed file list has no block");
            const Block& b = s.Blocks[0];
            const uint64_t size = b.Size();
            if (size > kMaxDirectory)
                return Unsupported("a 7z file list of " + Mb(size));
            std::vector<uint8_t> plain((size_t)size);
            Target t;
            t.Base = plain.data();
            t.Size = size;
            Fail f = RunBlock(s, 0, 0, size, t);
            if (f.Code == Status::Encrypted)
                f.Detail = "its file list is password protected";
            if (f.Failed())
                return f;
            if (b.HasCrc && Crc32(0, plain.data(), plain.size()) != b.Crc)
                return Damaged("its packed file list fails its CRC");
            list.swap(plain);
        }
        return Damaged("its file list is packed too many times over");
    }

    const char* Format() const override { return "7z"; }

    std::string MethodOf(const Entry& e) const override
    {
        Chain c;
        if (e.Block < Main.Blocks.size() && !Plan(Main.Blocks[e.Block], c).Failed())
            return c.Name;
        return "an unknown method";
    }

    Fail Check(const Entry& e) const override
    {
        if (e.Block >= Main.Blocks.size())
            return Damaged("a file points at a block that does not exist");
        Chain c;
        return Plan(Main.Blocks[e.Block], c);
    }

    uint64_t ScratchBytes(const Entry& e) const override
    {
        Chain c;
        if (e.Block >= Main.Blocks.size() || Plan(Main.Blocks[e.Block], c).Failed())
            return 0;
        if ((c.Decoder != kLzma && c.Decoder != kLzma2) || (e.Where == 0 && c.Filter.Kind == FilterKind::None))
            return 0;
        const uint64_t ring = RingSize(DictionaryOf(c.Main->Props, c.Decoder == kLzma2),
                                       e.Where + e.Size + kFilterLookahead);
        return ring > kSmallRing ? ring : 0;
    }

    Fail Unpack(const Entry& e, Target& t) override
    {
        Sum = 0;
        if (Fail f = RunBlock(Main, e.Block, e.Where, e.Size, t); f.Failed())
            return f;
        if (e.HasCrc && Sum != e.Crc)
        {
            char s[96];
            snprintf(s, sizeof(s), "the unpacked file fails its CRC (%08x, the archive says %08x)", Sum, e.Crc);
            return Damaged(s);
        }
        return {};
    }

private:
    struct Coder
    {
        uint64_t Id = 0;
        std::vector<uint8_t> Props;
        uint64_t Ins = 1, Outs = 1;
    };
    struct Block
    {
        std::vector<Coder> Coders;
        std::vector<std::pair<uint64_t, uint64_t>> Binds;   // (coder input, coder output) joined
        std::vector<uint64_t> PackedInputs;                 // the coder inputs fed by packed streams
        std::vector<uint64_t> OutSizes;
        uint64_t FirstPack = 0;
        uint64_t Files = 1;
        uint32_t Crc = 0;
        bool HasCrc = false;
        // the unpacked size: that of the output no bind takes
        uint64_t Size() const
        {
            for (size_t o = 0; o < OutSizes.size(); o++)
            {
                bool bound = false;
                for (const auto& b : Binds)
                    bound = bound || b.second == o;
                if (!bound)
                    return OutSizes[o];
            }
            return 0;
        }
    };
    struct Streams
    {
        uint64_t PackPos = 0;
        std::vector<uint64_t> PackSizes;
        std::vector<Block> Blocks;
        // every file's stream, block by block
        std::vector<uint64_t> SubSizes;
        std::vector<uint32_t> SubCrcs;
        std::vector<bool> SubHasCrc;
        bool HaveSubs = false;
    };
    // how one block is decoded: a decoder fed by the packed stream, then maybe a filter
    struct Chain
    {
        uint64_t Decoder = kCopy;
        const Coder* Main = nullptr;
        FilterSpec Filter;
        std::string Name;
    };

    Fail Plan(const Block& b, Chain& c) const
    {
        for (const Coder& k : b.Coders)
        {
            if (k.Ins != 1 || k.Outs != 1)
                return Unsupported(k.Id == kBcj2 ? "BCJ2 (the x86 program filter with four streams)"
                                                 : "a coder with several streams (" + CoderName(k.Id) + ")");
        }
        if (b.Coders.empty() || b.Coders.size() > 2)
            return Unsupported("a chain of " + std::to_string(b.Coders.size()) + " coders");
        if (b.PackedInputs.size() != 1 || b.PackedInputs[0] >= b.Coders.size())
            return Unsupported("a block fed by several packed streams");
        const size_t d = (size_t)b.PackedInputs[0];
        c.Main = &b.Coders[d];
        c.Decoder = c.Main->Id;
        c.Name = CoderName(c.Decoder);
        const Coder* filter = nullptr;
        if (b.Coders.size() == 2)
        {
            const size_t other = 1 - d;
            if (b.Binds.size() != 1 || b.Binds[0].first != other || b.Binds[0].second != d)
                return Unsupported("an unusual coder layout");
            filter = &b.Coders[other];
            c.Name += " + " + CoderName(filter->Id);
        }
        if (c.Decoder == kAes || (filter && filter->Id == kAes))
            return Why(Status::Encrypted, "the file is password protected");
        switch (c.Decoder)
        {
        case kCopy:
        case kDeflate:
            break;
        case kLzma:
        case kLzma2:
#ifndef MELONDS_NANO_HAVE_LZMA
            return Unsupported(c.Name + " (this build has no LZMA decoder)");
#endif
            break;
        default:
            return Unsupported(c.Name);
        }
        if (filter)
        {
            switch (filter->Id)
            {
            case kX86: c.Filter.Kind = FilterKind::X86; break;
            case kArm: c.Filter.Kind = FilterKind::Arm; break;
            case kArmThumb: c.Filter.Kind = FilterKind::ArmThumb; break;
            case kPowerPc: c.Filter.Kind = FilterKind::PowerPc; break;
            case kSparc: c.Filter.Kind = FilterKind::Sparc; break;
            case kItanium: c.Filter.Kind = FilterKind::Itanium; break;
            case kDelta: c.Filter.Kind = FilterKind::Delta; break;
            default: return Unsupported(c.Name);
            }
#ifndef MELONDS_NANO_HAVE_LZMA
            return Unsupported(c.Name + " (this build has no filters)");
#endif
            if (c.Filter.Kind == FilterKind::Delta)
            {
                if (filter->Props.size() != 1)
                    return Damaged("its delta filter settings are not valid");
                c.Filter.DeltaDistance = (unsigned)filter->Props[0] + 1;
            }
            else if (!filter->Props.empty())
                return Unsupported(c.Name + " with a start offset");
        }
        return {};
    }

    // Decodes block `index` of s and keeps [skip, skip + size) of its stream in t.
    Fail RunBlock(const Streams& s, uint64_t index, uint64_t skip, uint64_t size, Target& t)
    {
        if (index >= s.Blocks.size())
            return Damaged("a file points at a block that does not exist");
        const Block& b = s.Blocks[index];
        Chain c;
        if (Fail f = Plan(b, c); f.Failed())
            return f;
        if (b.FirstPack >= s.PackSizes.size())
            return Damaged("a block has no packed stream");
        uint64_t at = 32 + s.PackPos;
        for (uint64_t i = 0; i < b.FirstPack; i++)
            at += s.PackSizes[i];
        const uint64_t len = s.PackSizes[b.FirstPack];
        if (at > FileSize || len > FileSize - at)
            return Damaged("its packed data lies past the end (cut short)");
        const uint64_t blockSize = b.Size();
        if (skip > blockSize || size > blockSize - skip)
            return Damaged("a file lies outside its block");
        uint64_t streamEnd = skip + size;
        if (c.Filter.Kind != FilterKind::None)
            streamEnd = std::min(blockSize, streamEnd + kFilterLookahead);
        Input in(Fd, at, len);
        Sink out(t, skip, streamEnd, c.Filter);
        Fail f;
        switch (c.Decoder)
        {
        case kCopy: f = CopyStream(in, out); break;
        case kDeflate: f = InflateStream(in, out); break;
        case kLzma: f = LzmaStream(in, out, c.Main->Props, false, t.ScratchDir); break;
        case kLzma2: f = LzmaStream(in, out, c.Main->Props, true, t.ScratchDir); break;
        default: return Unsupported(c.Name);
        }
        if (f.Failed())
            return f;
        if (!out.Finish())
            return out.Problem();
        if (out.Bytes() != size)
            return Damaged("the file came out shorter than the archive says");
        Sum = out.Crc();
        return {};
    }

    Fail ReadBlock(Cursor& c, Block& b)
    {
        const uint64_t n = c.Count();
        if (n == 0 || n > 32)
            return Damaged("a block with " + std::to_string(n) + " coders");
        uint64_t ins = 0, outs = 0;
        for (uint64_t i = 0; i < n; i++)
        {
            Coder k;
            const uint8_t flags = c.Byte();
            if (flags & 0x80)
                return Unsupported("a coder with alternative methods");
            const unsigned idSize = flags & 0x0F;
            const uint8_t* id = c.Take(idSize);
            if (!id)
                return Damaged("its file list is cut short");
            for (unsigned j = 0; j < idSize; j++)
                k.Id = idSize > 8 ? ~0ull : (k.Id << 8) | id[j];
            if (flags & 0x10)
            {
                k.Ins = c.Num();
                k.Outs = c.Num();
                if (k.Ins > 32 || k.Outs > 32)
                    return Damaged("a coder with " + std::to_string(k.Ins) + " streams");
            }
            if (flags & 0x20)
            {
                const uint64_t ps = c.Num();
                const uint8_t* props = c.Take(ps);
                if (!props)
                    return Damaged("its file list is cut short");
                k.Props.assign(props, props + ps);
            }
            ins += k.Ins;
            outs += k.Outs;
            b.Coders.push_back(std::move(k));
        }
        if (outs == 0 || ins + 1 < outs)
            return Damaged("a block whose coders do not join up");
        for (uint64_t i = 0; i + 1 < outs; i++)
        {
            const uint64_t in = c.Num(), out = c.Num();
            if (in >= ins || out >= outs)
                return Damaged("a block whose coders do not join up");
            b.Binds.emplace_back(in, out);
        }
        const uint64_t packed = ins - (outs - 1);
        if (packed == 1)
        {
            for (uint64_t i = 0; i < ins; i++)
            {
                bool bound = false;
                for (const auto& bp : b.Binds)
                    bound = bound || bp.first == i;
                if (!bound)
                {
                    b.PackedInputs.push_back(i);
                    break;
                }
            }
            if (b.PackedInputs.empty())
                return Damaged("a block whose coders do not join up");
        }
        else
        {
            for (uint64_t i = 0; i < packed; i++)
                b.PackedInputs.push_back(c.Num());
        }
        b.OutSizes.resize((size_t)outs);
        return c.Bad() ? Damaged("its file list is cut short") : Fail {};
    }

    Fail ReadStreams(Cursor& c, Streams& s)
    {
        for (;;)
        {
            const uint64_t id = c.Num();
            if (c.Bad())
                return Damaged("its file list is cut short");
            if (id == kEnd)
                break;
            if (id == kPackInfo)
            {
                s.PackPos = c.Num();
                const uint64_t n = c.Count();
                s.PackSizes.assign((size_t)n, 0);
                for (;;)
                {
                    const uint64_t t = c.Num();
                    if (c.Bad())
                        return Damaged("its file list is cut short");
                    if (t == kEnd)
                        break;
                    if (t == kSize)
                    {
                        for (uint64_t& v : s.PackSizes)
                            v = c.Num();
                    }
                    else if (t == kCrc)
                    {
                        const std::vector<bool> has = c.BitsOrAll(n);
                        for (bool h : has)
                            if (h)
                                c.U32();
                    }
                    else
                        return Damaged("an unknown record in its packed stream list");
                }
            }
            else if (id == kUnpackInfo)
            {
                if (c.Num() != kFolder)
                    return Damaged("its block list is garbled");
                const uint64_t n = c.Count();
                if (c.Byte() != 0)
                    return Unsupported("a block list kept outside the file list");
                s.Blocks.assign((size_t)n, Block {});
                uint64_t pack = 0;
                for (Block& b : s.Blocks)
                {
                    if (Fail f = ReadBlock(c, b); f.Failed())
                        return f;
                    b.FirstPack = pack;
                    pack += b.PackedInputs.size();
                }
                if (c.Num() != kCodersUnpackSize)
                    return Damaged("its block list is garbled");
                for (Block& b : s.Blocks)
                    for (uint64_t& v : b.OutSizes)
                        v = c.Num();
                for (;;)
                {
                    const uint64_t t = c.Num();
                    if (c.Bad())
                        return Damaged("its file list is cut short");
                    if (t == kEnd)
                        break;
                    if (t != kCrc)
                        return Damaged("an unknown record in its block list");
                    const std::vector<bool> has = c.BitsOrAll(n);
                    for (size_t i = 0; i < has.size(); i++)
                    {
                        if (!has[i])
                            continue;
                        s.Blocks[i].HasCrc = true;
                        s.Blocks[i].Crc = c.U32();
                    }
                }
            }
            else if (id == kSubStreamsInfo)
            {
                if (Fail f = ReadSubStreams(c, s); f.Failed())
                    return f;
            }
            else
                return Damaged("an unknown record in its stream list");
        }
        if (!s.HaveSubs)
        {
            // one file per block
            for (const Block& b : s.Blocks)
            {
                s.SubSizes.push_back(b.Size());
                s.SubCrcs.push_back(b.Crc);
                s.SubHasCrc.push_back(b.HasCrc);
            }
        }
        return c.Bad() ? Damaged("its file list is cut short") : Fail {};
    }

    Fail ReadSubStreams(Cursor& c, Streams& s)
    {
        s.HaveSubs = true;
        uint64_t t = c.Num();
        if (t == kNumUnpackStream)
        {
            for (Block& b : s.Blocks)
                b.Files = c.Count();
            t = c.Num();
        }
        uint64_t total = 0;
        for (const Block& b : s.Blocks)
            total += b.Files;
        if (total > (1u << 22) || c.Bad())
            return Damaged("its file list is garbled");
        for (const Block& b : s.Blocks)
        {
            if (b.Files == 0)
                continue;
            uint64_t sum = 0;
            if (b.Files > 1 && t != kSize)
                return Damaged("its file sizes are missing");
            for (uint64_t i = 0; i + 1 < b.Files; i++)
            {
                const uint64_t v = c.Num();
                s.SubSizes.push_back(v);
                sum += v;
            }
            if (sum > b.Size())
                return Damaged("its files are larger than their block");
            s.SubSizes.push_back(b.Size() - sum);
        }
        if (t == kSize)
            t = c.Num();
        s.SubCrcs.assign(s.SubSizes.size(), 0);
        s.SubHasCrc.assign(s.SubSizes.size(), false);
        // a block of one file with a CRC of its own gives the file that CRC; the others
        // are listed here
        auto blockCrcs = [&]()
        {
            size_t at = 0;
            for (const Block& b : s.Blocks)
            {
                if (b.Files == 1 && b.HasCrc)
                {
                    s.SubCrcs[at] = b.Crc;
                    s.SubHasCrc[at] = true;
                }
                at += (size_t)b.Files;
            }
        };
        for (;;)
        {
            if (c.Bad())
                return Damaged("its file list is cut short");
            if (t == kEnd)
                break;
            if (t != kCrc)
                return Damaged("an unknown record in its file stream list");
            uint64_t unknown = 0;
            for (const Block& b : s.Blocks)
                unknown += (b.Files == 1 && b.HasCrc) ? 0 : b.Files;
            const std::vector<bool> has = c.BitsOrAll(unknown);
            size_t at = 0, k = 0;
            for (const Block& b : s.Blocks)
            {
                if (b.Files == 1 && b.HasCrc)
                {
                    at++;
                    continue;
                }
                for (uint64_t i = 0; i < b.Files; i++, at++, k++)
                {
                    if (k < has.size() && has[k])
                    {
                        s.SubCrcs[at] = c.U32();
                        s.SubHasCrc[at] = true;
                    }
                }
            }
            t = c.Num();
        }
        blockCrcs();
        return {};
    }

    Fail ReadFiles(Cursor& c, const Streams& s)
    {
        const uint64_t n = c.Count();
        std::vector<bool> empty((size_t)n, false);
        std::vector<std::string> names((size_t)n);
        for (;;)
        {
            const uint64_t t = c.Num();
            if (c.Bad())
                return Damaged("its file list is cut short");
            if (t == kEnd)
                break;
            const uint64_t size = c.Num();
            const uint8_t* data = c.Take(size);
            if (!data)
                return Damaged("its file list is cut short");
            Cursor d(data, (size_t)size);
            if (t == kEmptyStream)
            {
                empty = d.Bits(n);
                if (d.Bad())
                    return Damaged("its list of empty files is cut short");
            }
            else if (t == kName)
            {
                if (d.Byte() != 0)
                    return Unsupported("file names kept outside the file list");
                const uint8_t* p = data + 1;
                size_t units = (size_t)((size - 1) / 2), u = 0;
                for (std::string& name : names)
                {
                    const size_t from = u;
                    while (u < units && Le16(p + 2 * u) != 0)
                        u++;
                    if (u >= units)
                        return Damaged("its file names are cut short");
                    name = Utf8FromUtf16(p + 2 * from, u - from);
                    u++;
                }
            }
            // times, attributes, padding: nothing the unpack needs
        }
        // the files with data take the block streams in order
        size_t block = 0, inBlock = 0, flat = 0;
        uint64_t offset = 0;
        for (uint64_t i = 0; i < n; i++)
        {
            if (empty[(size_t)i])
                continue;
            while (block < s.Blocks.size() && inBlock >= s.Blocks[block].Files)
            {
                block++;
                inBlock = 0;
                offset = 0;
            }
            if (block >= s.Blocks.size() || flat >= s.SubSizes.size())
                return Damaged("it lists more files than it has data for");
            Entry e;
            e.Name = names[(size_t)i];
            e.Block = (uint32_t)block;
            e.Where = offset;
            e.Size = s.SubSizes[flat];
            e.Crc = s.SubCrcs[flat];
            e.HasCrc = s.SubHasCrc[flat];
            offset += e.Size;
            inBlock++;
            flat++;
            Files.push_back(std::move(e));
        }
        return {};
    }

    Fail ReadHeader(Cursor& c)
    {
        for (;;)
        {
            const uint64_t id = c.Num();
            if (c.Bad())
                return Damaged("its file list is cut short");
            if (id == kEnd)
                return {};
            if (id == kArchiveProperties)
            {
                for (;;)
                {
                    const uint64_t t = c.Num();
                    if (t == kEnd || c.Bad())
                        break;
                    c.Take(c.Num());
                }
            }
            else if (id == kAdditionalStreamsInfo)
            {
                Streams extra;
                if (Fail f = ReadStreams(c, extra); f.Failed())
                    return f;
            }
            else if (id == kMainStreamsInfo)
            {
                if (Fail f = ReadStreams(c, Main); f.Failed())
                    return f;
            }
            else if (id == kFilesInfo)
            {
                if (Fail f = ReadFiles(c, Main); f.Failed())
                    return f;
            }
            else
                return Damaged("an unknown record in its file list");
        }
    }

    int Fd;
    uint64_t FileSize;
    Streams Main;
    uint32_t Sum = 0;   // the CRC of the last file RunBlock unpacked
};

}

std::unique_ptr<Reader> Open(int fd, uint64_t fileSize, Fail* why)
{
    uint8_t magic[6] = {};
    if (fileSize < sizeof(magic))
    {
        *why = Damaged("too short to be an archive");
        return nullptr;
    }
    if (!ReadAt(fd, 0, magic, sizeof(magic)))
    {
        *why = ReadFailed("the archive");
        return nullptr;
    }
    if (memcmp(magic, k7zMagic, sizeof(k7zMagic)) == 0)
    {
        std::unique_ptr<SevenZipReader> r(new SevenZipReader(fd, fileSize));
        *why = r->Load();
        if (why->Failed())
            return nullptr;
        return r;
    }
    // a zip, or something with a zip at its end (a self-extracting program): the end
    // record decides
    std::unique_ptr<ZipReader> r(new ZipReader(fd, fileSize));
    *why = r->Load();
    if (why->Failed())
    {
        if (magic[0] != 'P' || magic[1] != 'K')
            *why = Damaged("neither a zip nor a 7z");
        return nullptr;
    }
    return r;
}

MapGuard::MapGuard(void* base, size_t len)
{
    std::lock_guard<std::mutex> lk(GuardLock);
    if (GuardUsers++ == 0)
    {
        GuardPage = (uintptr_t)sysconf(_SC_PAGESIZE);
        Faulted.store(false, std::memory_order_release);
        struct sigaction sa {};
        sa.sa_sigaction = OnStorageFault;
        sa.sa_flags = SA_SIGINFO;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGBUS, &sa, &PreviousBus);
    }
    for (int i = 0; i < kGuardSlots; i++)
    {
        if (Guarded[i].Lo.load(std::memory_order_acquire) == 0)
        {
            Guarded[i].Hi.store((uintptr_t)base + len, std::memory_order_release);
            Guarded[i].Lo.store((uintptr_t)base, std::memory_order_release);
            Slot = i;
            break;
        }
    }
}

MapGuard::~MapGuard()
{
    std::lock_guard<std::mutex> lk(GuardLock);
    if (Slot >= 0)
    {
        Guarded[Slot].Lo.store(0, std::memory_order_release);
        Guarded[Slot].Hi.store(0, std::memory_order_release);
    }
    if (--GuardUsers == 0)
    {
        sigaction(SIGBUS, &PreviousBus, nullptr);
        Faulted.store(false, std::memory_order_release);
    }
}

bool MapFaulted()
{
    return Faulted.load(std::memory_order_acquire);
}

}
}
