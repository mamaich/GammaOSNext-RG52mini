// GammaOS: native execution of the guest's ARM code, the emulator's end.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <fcntl.h>
#include <linux/futex.h>
#include <linux/perf_event.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <sys/wait.h>
#include <unistd.h>

#include "common/gammaos_ledger.h"
#include "common/logging/log.h"
#include "core/arm/native/native_link.h"
#include "core/memory.h"

namespace Memory {
extern std::atomic<u64> g_fastmem_page_calls;
}

// In-process native execution (see "In the emulator's own process" below): the emulation
// thread enters the guest through the kernel's PR_RG52_NCE_RUN with the guest's floating point
// registers loaded, and stores them back when the guest stops.
//   long gamma_nce_enter(void* run, u64* d, u64 fpsr, u64 fpcr, u32* fpscr_out, u64 option)
// d: the guest's D0-D15 (V0-V7 here); fpsr/fpcr: its FPSCR split as the host keeps it. The
// thread's own FPCR and FPSR, D8-D15 and x19-x22 are kept and put back.
extern "C" long gamma_nce_enter(void* run, u64* d, u64 fpsr, u64 fpcr, u32* fpscr_out, u64 option);
asm(R"(
    .text
    .p2align 4
    .globl gamma_nce_enter
    .hidden gamma_nce_enter
    .type gamma_nce_enter, %function
gamma_nce_enter:
    stp d8, d9, [sp, #-128]!
    stp d10, d11, [sp, #16]
    stp d12, d13, [sp, #32]
    stp d14, d15, [sp, #48]
    stp x19, x20, [sp, #64]
    stp x21, x22, [sp, #80]
    str x30, [sp, #96]
    mov x19, x1
    mov x20, x4
    mrs x21, fpcr
    mrs x22, fpsr
    ldp q0, q1, [x19]
    ldp q2, q3, [x19, #32]
    ldp q4, q5, [x19, #64]
    ldp q6, q7, [x19, #96]
    msr fpsr, x2
    msr fpcr, x3
    mov x1, x0
    mov x0, x5
    mov x2, xzr
    mov x3, xzr
    mov x4, xzr
    mov x8, #167
    svc #0
    stp q0, q1, [x19]
    stp q2, q3, [x19, #32]
    stp q4, q5, [x19, #64]
    stp q6, q7, [x19, #96]
    mrs x1, fpsr
    mrs x2, fpcr
    orr w1, w1, w2
    str w1, [x20]
    msr fpcr, x21
    msr fpsr, x22
    ldr x30, [sp, #96]
    ldp x21, x22, [sp, #80]
    ldp x19, x20, [sp, #64]
    ldp d14, d15, [sp, #48]
    ldp d12, d13, [sp, #32]
    ldp d10, d11, [sp, #16]
    ldp d8, d9, [sp], #128
    ret
    .size gamma_nce_enter, .-gamma_nce_enter
)");

namespace Core::Native {

#ifdef NATIVE_HELPER_EMBEDDED
// The helper built with this library (see CMakeLists.txt)
extern const unsigned char helper_image[];
extern const std::size_t helper_image_size;
#endif

namespace {

enum class State { Untried, Up, Off };
State state = State::Untried;
NativeShared* shared = nullptr;
pid_t helper = -1;
std::weak_ptr<Memory::PageTable> bound;
bool bound_once = false;
/// Slices in a row that another page table asked for
u32 others_asked = 0;
u32 memory_generation = 0;
std::thread::id emulation_thread;
Counts counts;
/// The program's code as WatchCode was told it, and whether the helper has yet to look through it
u32 g_code_address = 0, g_code_bytes = 0;
bool g_code_unseen = true;
u64 g_between_ns = 0, g_between_n = 0, g_short_ns = 0, g_short_n = 0;
/// (svc_stats: the emulator's time between stretches by what ended the stretch before: the system
/// call's number, or 0x80 + the stop's reason; and the clock reads answered in the guest)
std::array<u64, 256> g_after_ns{}, g_after_n{};
u64 g_clock_answers = 0, g_clock_left = 0;
/// (in-process: the system calls answered between two runs of the guest, InprocAnswer: signals of
/// ArbitrateAddress, WaitSynchronizationN, WaitSynchronization1)
std::array<u64, 3> g_answered{};
/// (the emulated cycles of the calls InprocAnswer answered in the stretch: as svc.cpp's table
/// charges them when the emulator serves the call, taken by the stretch's charge)
u64 g_answer_ticks = 0;

// ---- In the emulator's own process ----------------------------------------------------------
// (With a kernel that has the RG52 Mini's prctl interface for it, arch/arm64/kernel/rg52_nce.c;
// sys.gammaos.azahar_nano.nce_inproc=0 keeps the helper, for tests.) No helper process: the guest's
// memory is mapped at its own addresses in this process (the low 4 GiB are kept for it), and the
// emulation thread runs the guest itself through PR_RG52_NCE_RUN, which returns when the guest
// makes a system call, faults, meets an instruction the host does not run, or is stopped (its time
// budget, PR_RG52_NCE_KICK from another thread, a signal for the thread). The block the helper
// would share is kept in this process, so the rest of this file and its callers work as with the
// helper. A clock read (system call 0x28) is answered in the guest as the helper does it (see
// "The clock read in the guest" below). Not done here (all left to the emulator, a stop each): the
// other system calls the helper answers itself (mutexes, events, sleeps, arbitration) and the
// rewritten copies of short vector code: a write of the floating point status register is patched
// to an undefined instruction, done here when it sets no vector length, else the recompiler runs
// the code from the write on.
constexpr int kPrNceVersion = 0x52474e00, kPrNceRun = 0x52474e01, kPrNceKick = 0x52474e02;
enum : long { kNceSvc = 1, kNceFault = 2, kNceOther = 3, kNceSignal = 4, kNceBudget = 5, kNceKick = 6 };
struct NceRun {
    u32 r[16];
    u32 cpsr;
    u32 tpidrurw;
    u32 tpidruro;
    u32 exit_value;
    u64 esr;
    u64 far;
    u64 budget_ns;
    // (kernel interface 2, PR_RG52_NCE_RUN2: the kernel reads the instruction counter and
    // passes over breakpoints whose condition does not hold)
    s32 counter_fd;
    u32 bkpt_passed;
    u64 instructions;
};
static_assert(sizeof(NceRun) == 120, "the kernel's struct rg52_nce_run");
// (kPrNceRun above: interface 1)
constexpr u64 kPrNceRun2 = 0x52474e03u;
long inproc_version = 0;
/// What a write of the floating point status register is patched to: UDF #0x25A5 (ARM state;
/// not one of the encodings the kernel takes for its own breakpoints)
constexpr u32 kFpscrTrap = 0xE7F25AF5u;
constexpr u64 kLowEnd = 0x100000000ull;
constexpr u64 kLowStart = 0x10000ull;
bool inproc = false;
bool inproc_reserved = false;
int inproc_ram_fd = -1;
pid_t inproc_tid = 0;
int inproc_counter = -2; // the emulation thread's count of its user mode instructions (-1: none)
std::vector<u32> inproc_pages;                // state of each guest page, as the helper keeps it
std::unordered_map<u32, u32> inproc_fpscr;    // patched status register writes: address -> word

// The clock read in the guest. Every clock read (svc 0x28, ARM state) the guest makes becomes, the
// first time it is made, a branch to a trampoline of its own, which goes to the routine below and
// back behind the call: the guest gets the clock without a stop. Sonic Generations reads the clock
// some 150 thousand times a second, 96 percent of its system calls, each a stop of 3 to 5 us
// before. The routine is the helper's native_clock_entry (same answer: the stretch's start and the
// host counter's ticks since then at clock_mul, at least CLOCK_READ_TICKS past the last answer, at
// most clock_limit), at fixed addresses below the guest's lowest page, which are this process's
// own; EL0 reads the virtual counter (CNTKCTL_EL1.EL0VCTEN, set by Linux for the vDSO).
// sys.gammaos.azahar_nano.nce_clock=0 switches it off, as for the helper.
constexpr u32 kInprocClockCode = 0x10000u, kInprocClockVars = 0x11000u;
constexpr u32 kInprocTrampolines = 0x12000u, kInprocTrampolinesEnd = NATIVE_TRAMPOLINES_END;
constexpr u32 kInprocTrampolineBytes = 32u;
/// The routine's variables at kInprocClockVars (the helper's ClockVars) and its save area
struct InprocClockVars {
    u64 counter_start;
    u64 base;
    u64 given;
    u32 mul;
    u32 answers;
    u64 limit;
    u64 slept;
    u32 save[6]; // r2-r5, r12, the flags (APSR)
};
static_assert(offsetof(InprocClockVars, mul) == 24 && offsetof(InprocClockVars, limit) == 32 &&
                  offsetof(InprocClockVars, save) == 48,
              "kInprocClockWords reads this layout");
/// The routine, ARM state, entered from its trampoline with lr at the trampoline's fourth word;
/// answers in r0 and r1, every other register and flag as the guest left it, no stack. An answer
/// that would pass clock_limit (the core's next event) is the emulator's: the routine puts the
/// guest's registers back and makes the call itself, and the stop that brings is turned into the
/// guest's own call (see InprocRun). A guest that waits for a time by reading the clock in a loop
/// then waits on the emulated clock, which goes on to the event at once, instead of reading the
/// bound over and over until its stretch's host time ran out (Sonic Generations read it some 4.8
/// million times a second so). Assembled from (NDK clang, armv7-a):
///     mov r0, #0x11000;  add r1, r0, #48;  stm r1, {r2-r5, r12}       @ 0x00-0x08
///     mrs r2, apsr;  str r2, [r1, #20]                                 @ 0x0C-0x10
///     mrrc p15, 1, r2, r3, c14                                         @ 0x14 the counter
///     ... the helper's native_clock_entry from "ldrd r4, r5, [r0]" to the CLOCK_READ_TICKS floor
///     ldrd r2, r3, [r0, #32];  cmp r5, r3;  cmpeq r4, r2;  bhi at_limit @ 0x7C-0x88
///     strd r4, r5, [r0, #16];  ldr/add/str answers                     @ 0x8C-0x98
///     mov r0, r4;  mov r1, r5                                          @ 0x9C-0xA0 the answer
///     mov r12, #0x11000;  ldr r3, [r12, #68];  msr APSR_nzcvqg, r3     @ 0xA4-0xAC
///     add r12, r12, #48;  ldm r12, {r2-r5, r12};  bx lr                @ 0xB0-0xB8
///   at_limit: the same five words of putting back, then svc #0x28      @ 0xBC-0xD0
constexpr u32 kInprocClockWords[] = {
    0xe3a00a11, 0xe2801030, 0xe881103c, 0xe10f2000, 0xe5812014, 0xec532f1e, 0xe1c040d0, 0xe0522004,
    0xe0c33005, 0xe3530000, 0x13e02000, 0xe5904018, 0xe0832492, 0xe1a02822, 0xe1822803, 0xe1a03823,
    0xe1c040d8, 0xe0944002, 0xe0a55003, 0xe2944028, 0xe2a55000, 0xe1c022d8, 0xe0944002, 0xe0a55003,
    0xe1c021d0, 0xe2922c01, 0xe2a33000, 0xe1550003, 0x01540002, 0x31a04002, 0x31a05003, 0xe1c022d0,
    0xe1550003, 0x01540002, 0x8a00000b, 0xe1c041f0, 0xe590201c, 0xe2822001, 0xe580201c, 0xe1a00004,
    0xe1a01005, 0xe3a0ca11, 0xe59c3044, 0xe12cf003, 0xe28cc030, 0xe89c103c, 0xe12fff1e, 0xe3a0ca11,
    0xe59c3044, 0xe12cf003, 0xe28cc030, 0xe89c103c, 0xef000028,
};
/// Where the routine stands when the guest is stopped in it (the offset of the next instruction):
/// from kClockSaved on r2-r5 and r12 are in the save area, from kClockFlagsSaved on the flags too,
/// from kClockAnswered to kClockAtLimit r0 and r1 hold the answer; kClockLeft is behind its own
/// call (the stop of a read past the bound)
constexpr u32 kClockSaved = 0x0C, kClockFlagsSaved = 0x14, kClockAnswered = 0xA4, kClockAtLimit = 0xBC;
constexpr u32 kClockLeft = 0xD4;
static_assert(sizeof(kInprocClockWords) == kClockLeft, "the routine ends with its call");
bool inproc_clock_mapped = false;
u32 inproc_trampolines_used = 0;
volatile InprocClockVars* const inproc_clock =
    reinterpret_cast<volatile InprocClockVars*>(static_cast<uintptr_t>(kInprocClockVars));

u64 CounterNow() {
    u64 v;
    asm volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(v)::"memory");
    return v;
}

u64 CounterNs(u64 ticks) {
    const u32 hz = shared && shared->counter_hz ? shared->counter_hz : 24000000u;
    return static_cast<u64>(static_cast<double>(ticks) * 1e9 / hz);
}

bool ConditionHolds(u32 cond, u32 cpsr) {
    const bool n = (cpsr >> 31) & 1, z = (cpsr >> 30) & 1, c = (cpsr >> 29) & 1, v = (cpsr >> 28) & 1;
    bool holds;
    switch (cond >> 1) {
    case 0: holds = z; break;
    case 1: holds = c; break;
    case 2: holds = n; break;
    case 3: holds = v; break;
    case 4: holds = c && !z; break;
    case 5: holds = n == v; break;
    case 6: holds = !z && n == v; break;
    default: return true;
    }
    return (cond & 1) ? !holds : holds;
}

void InprocMapNothing(u32 first_page, u32 count) {
    mmap(reinterpret_cast<void*>(static_cast<uintptr_t>(first_page) << 12), static_cast<size_t>(count) << 12,
         PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
}

void InprocForgetSites() {
    for (u32 i = 0; i < shared->site_count && i < NATIVE_MOST_SITES; i++) {
        const u32 site = shared->sites[i].address;
        if ((inproc_pages[site >> 12] & 1u) != 0) {
            char* const at = reinterpret_cast<char*>(static_cast<uintptr_t>(site));
            __builtin___clear_cache(at, at + 4);
        }
    }
    shared->site_count = 0;
    inproc_fpscr.clear();
    inproc_trampolines_used = 0;
}

/// NATIVE_CMD_MAP, as the helper's apply_runs
void InprocMap() {
    const u32 lowest = NATIVE_REGIONS_END >> 12;
    for (u32 i = 0; i < shared->run_count && i < NATIVE_MOST_RUNS; i++) {
        NativeRun run = shared->runs[i];
        if (run.first_page == 0 && run.count == (NATIVE_GUEST_END >> 12) && run.state == 0) {
            InprocForgetSites();
        }
        if (run.first_page < lowest) {
            const u32 skip = lowest - run.first_page;
            if (run.count <= skip) {
                continue;
            }
            run.count -= skip;
            run.first_page = lowest;
            if (run.state != 0) {
                run.state += skip << 2;
            }
        }
        const u64 end = (static_cast<u64>(run.first_page) + run.count) << 12;
        if (run.count == 0 || end > NATIVE_GUEST_END) {
            continue;
        }
        for (u32 k = 0; k < run.count; k++) {
            inproc_pages[run.first_page + k] = run.state == 0 ? 0 : run.state + (k << 2);
        }
        if (run.state == 0) {
            InprocMapNothing(run.first_page, run.count);
            continue;
        }
        // (what the guest may read it may run)
        const int prot = static_cast<int>(run.state & 3u) | ((run.state & 1u) ? PROT_EXEC : 0);
        const off_t offset = static_cast<off_t>((run.state >> 2) - 1) << 12;
        void* const got = mmap(reinterpret_cast<void*>(static_cast<uintptr_t>(run.first_page) << 12),
                               static_cast<size_t>(run.count) << 12, prot, MAP_FIXED | MAP_SHARED,
                               inproc_ram_fd, offset);
        if (got == MAP_FAILED) {
            InprocMapNothing(run.first_page, run.count);
            for (u32 k = 0; k < run.count; k++) {
                inproc_pages[run.first_page + k] = 0;
            }
        }
    }
}

/// NATIVE_CMD_FLUSH_CODE
void InprocFlush() {
    u32 address = shared->runs[0].first_page;
    u32 end = address + shared->runs[0].count;
    if (end > NATIVE_GUEST_END || end < address) {
        end = NATIVE_GUEST_END;
    }
    while (address < end) {
        const u32 page_end = (address | 0xFFFu) + 1;
        const u32 until = page_end < end ? page_end : end;
        if ((inproc_pages[address >> 12] & 1u) != 0) {
            __builtin___clear_cache(reinterpret_cast<char*>(static_cast<uintptr_t>(address)),
                                    reinterpret_cast<char*>(static_cast<uintptr_t>(until)));
        }
        address = until;
    }
}

/// NATIVE_CMD_SCAN_CODE: every write of the status register (vmsr fpscr, Rt; ARM state) in the
/// program's code becomes kFpscrTrap, written through the memory file (the guest's view of its
/// code is read-only)
void InprocScan() {
    u32 address = (shared->runs[0].first_page + 3u) & ~3u;
    u32 end = shared->runs[0].first_page + shared->runs[0].count;
    if (end > NATIVE_GUEST_END || end < address) {
        end = NATIVE_GUEST_END;
    }
    end &= ~3u;
    while (address < end) {
        const u32 page_end = (address | 0xFFFu) + 1;
        const u32 until = page_end < end ? page_end : end;
        const u32 state = inproc_pages[address >> 12];
        if (address >= NATIVE_REGIONS_END && (state & 1u) != 0) {
            for (u32 at = address; at < until; at += 4) {
                u32 word;
                std::memcpy(&word, reinterpret_cast<const void*>(static_cast<uintptr_t>(at)), 4);
                if ((word & 0x0FFF0FFFu) != 0x0EE10A10u || (word >> 28) == 0xFu ||
                    ((word >> 12) & 15u) == 15u) {
                    continue;
                }
                const u32 count = shared->site_count;
                if (count >= NATIVE_MOST_SITES) {
                    return;
                }
                const off_t offset = (static_cast<off_t>((state >> 2) - 1) << 12) | (at & 0xFFFu);
                if (pwrite(inproc_ram_fd, &kFpscrTrap, 4, offset) != 4) {
                    continue;
                }
                char* const p = reinterpret_cast<char*>(static_cast<uintptr_t>(at));
                __builtin___clear_cache(p, p + 4);
                shared->sites[count] = NativeSite{at, word, kFpscrTrap};
                shared->site_count = count + 1;
                inproc_fpscr[at] = word;
                shared->vector_sites = shared->vector_sites + 1;
            }
        }
        address = until;
    }
}

/// A clock read at site (svc 0x28, ARM state, the guest stopped behind it) becomes a branch to a
/// new trampoline (see "The clock read in the guest"); written through the memory file, as the
/// status register writes. Left as it is when anything does not fit (the site list or the
/// trampolines full, the site out of a branch's reach).
void InprocPatchClock(u32 site) {
    const u32 count = shared->site_count;
    const u32 trampoline = kInprocTrampolines + inproc_trampolines_used * kInprocTrampolineBytes;
    if (!inproc_clock_mapped || count >= NATIVE_MOST_SITES || site < NATIVE_REGIONS_END ||
        site >= NATIVE_GUEST_END || (site & 3u) != 0 ||
        trampoline + kInprocTrampolineBytes > kInprocTrampolinesEnd) {
        return;
    }
    const u32 state = inproc_pages[site >> 12];
    if ((state & 1u) == 0) {
        return;
    }
    u32 word;
    std::memcpy(&word, reinterpret_cast<const void*>(static_cast<uintptr_t>(site)), 4);
    if ((word & 0x0FFFFFFFu) != 0x0F000028u || (word >> 28) == 0xFu) {
        return;
    }
    const s64 distance = (static_cast<s64>(trampoline) - static_cast<s64>(site + 8)) / 4;
    if (distance < -(s64{1} << 23)) {
        return;
    }
    // (as the helper's: lr is kept in t[5], the routine returns to t[3], which puts it back and
    // goes on behind the call, t[6])
    u32* const t = reinterpret_cast<u32*>(static_cast<uintptr_t>(trampoline));
    t[0] = 0xe58fe00c; // str lr, [pc, #12]    -> t[5]
    t[1] = 0xe1a0e00f; // mov lr, pc           (lr = &t[3])
    t[2] = 0xe59ff00c; // ldr pc, [pc, #12]    -> t[7]: the routine, back to t[3]
    t[3] = 0xe59fe000; // ldr lr, [pc, #0]     -> t[5]
    t[4] = 0xe59ff000; // ldr pc, [pc, #0]     -> t[6]
    t[5] = 0;          // the guest's lr
    t[6] = site + 4;
    t[7] = kInprocClockCode;
    __builtin___clear_cache(reinterpret_cast<char*>(t), reinterpret_cast<char*>(t + 8));
    const u32 branch = (word & 0xF0000000u) | 0x0A000000u | (static_cast<u32>(distance) & 0x00FFFFFFu);
    const off_t offset = (static_cast<off_t>((state >> 2) - 1) << 12) | (site & 0xFFFu);
    if (pwrite(inproc_ram_fd, &branch, 4, offset) != 4) {
        return;
    }
    char* const p = reinterpret_cast<char*>(static_cast<uintptr_t>(site));
    __builtin___clear_cache(p, p + 4);
    inproc_trampolines_used++;
    shared->sites[count] = NativeSite{site, word, branch};
    shared->site_count = count + 1;
}

/// A guest stopped in a clock read's trampoline or in the routine (by its budget, a kick, a
/// signal) is put back as the helper puts it: in front of its call with its own registers, lr
/// among them, or behind the call when the answer is in r0 and r1 already. A trampoline's lr
/// word and the save area are the next read's, whichever thread makes it.
void InprocClockRewind(NceRun& run) {
    const u32 pc = run.r[15];
    if (pc < kInprocClockCode || pc >= kInprocTrampolinesEnd) {
        return;
    }
    if (pc >= kInprocTrampolines) {
        const u32 at = (pc - kInprocTrampolines) % kInprocTrampolineBytes;
        const u32* const t = reinterpret_cast<const u32*>(static_cast<uintptr_t>(pc - at));
        if (at >= 4) {
            run.r[14] = t[5];
        }
        // (from t[3] on the routine is done: the guest goes on behind the call)
        run.r[15] = at >= 12 ? t[6] : t[6] - 4;
        return;
    }
    const u32 lr = run.r[14];
    const u32 offset = pc - kInprocClockCode;
    if (offset >= sizeof(kInprocClockWords) || lr < kInprocTrampolines || lr >= kInprocTrampolinesEnd ||
        (lr - kInprocTrampolines) % kInprocTrampolineBytes != 12) {
        return;
    }
    const u32* const t = reinterpret_cast<const u32*>(static_cast<uintptr_t>(lr - 12));
    if (offset >= kClockSaved) {
        run.r[2] = inproc_clock->save[0];
        run.r[3] = inproc_clock->save[1];
        run.r[4] = inproc_clock->save[2];
        run.r[5] = inproc_clock->save[3];
        run.r[12] = inproc_clock->save[4];
    }
    if (offset >= kClockFlagsSaved) {
        run.cpsr = (run.cpsr & ~0xF80F0000u) | (inproc_clock->save[5] & 0xF80F0000u);
    }
    run.r[14] = t[5];
    run.r[15] = offset >= kClockAnswered && offset < kClockAtLimit ? t[6] : t[6] - 4;
}

/// The routine's own call (a read past the bound, see kInprocClockWords) is the guest's: behind its
/// call, its lr back, the other registers as the routine put them back before the call.
bool InprocClockLeave(NceRun& run) {
    const u32 lr = run.r[14];
    if (run.r[15] != kInprocClockCode + kClockLeft || lr < kInprocTrampolines || lr >= kInprocTrampolinesEnd ||
        (lr - kInprocTrampolines) % kInprocTrampolineBytes != 12) {
        return false;
    }
    const u32* const t = reinterpret_cast<const u32*>(static_cast<uintptr_t>(lr - 12));
    run.r[14] = t[5];
    run.r[15] = t[6];
    return true;
}

u64 InprocWork() {
    u64 n = 0;
    return inproc_counter >= 0 && read(inproc_counter, &n, sizeof(n)) == sizeof(n) ? n : 0;
}

/// NATIVE_CMD_RUN on this thread
/// sys.gammaos.azahar_nano.nce_answer=0: no system call answered between two runs of the guest
bool InprocAnswersOn() {
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_answer", v);
        return v[0] != '0';
    }();
    return on;
}

/// Whether the guest's words [address, address + bytes) are readable here (pages in the RAM file)
bool InprocReadable(u32 address, u32 bytes) {
    if (bytes == 0 || address < NATIVE_REGIONS_END || address >= NATIVE_GUEST_END ||
        bytes > NATIVE_GUEST_END - address || (address & 3u) != 0) {
        return false;
    }
    for (u32 page = address >> 12; page <= (address + bytes - 1) >> 12; page++) {
        if ((inproc_pages[page] & 1u) == 0) {
            return false;
        }
    }
    return true;
}

/// The take of a waitable object the tables published for the stretch know (arm_dynarmic.cpp):
/// 1 when it is ready for the stretch's thread, 0 when not, -1 when it is not in the tables (or
/// a pulse event or one an HLE service listens to: the emulator's). `take` takes it, as the
/// kernel's Acquire would, in the table and in the record the emulator replays after the stretch.
int InprocTake(u32 handle, bool take) {
    const u32 events = std::min(shared->event_count, NATIVE_MOST_EVENTS);
    for (u32 i = 0; i < events; i++) {
        NativeEvent& e = shared->events[i];
        if (e.handle != handle) {
            continue;
        }
        if ((e.busy & 1u) != 0) {
            return -1;
        }
        if ((e.busy & 2u) == 0) {
            return 0;
        }
        if (take) {
            if ((e.busy & 4u) != 0) {
                e.busy &= ~2u; // (a one-shot event: the take clears it)
            }
            shared->mutex_done[shared->mutex_done_count] = NativeMutexDone{0x24u, handle};
            shared->mutex_done_count = shared->mutex_done_count + 1;
        }
        return 1;
    }
    const u32 mutexes = shared->mutex_enabled ? std::min(shared->mutex_count, NATIVE_MOST_MUTEXES) : 0;
    for (u32 i = 0; i < mutexes; i++) {
        NativeMutex& m = shared->mutexes[i];
        if (m.handle != handle) {
            continue;
        }
        if (m.lock_count != 0 && m.owner != shared->mutex_thread) {
            return 0;
        }
        if (take) {
            m.lock_count = m.lock_count + 1;
            m.owner = shared->mutex_thread;
            shared->mutex_done[shared->mutex_done_count] = NativeMutexDone{0x24u, handle};
            shared->mutex_done_count = shared->mutex_done_count + 1;
        }
        return 1;
    }
    return -1;
}

/// GammaOS: a system call answered here, between two runs of the guest, where the tables the
/// emulator published before the stretch show it changes nothing the emulator has to see now.
/// A stop costs the emulator some 12 (ArbitrateAddress) to 33 us (WaitSynchronizationN) on the
/// RG52 Mini; the guest's next run, about 1 us.
/// - ArbitrateAddress (0x22): a signal of a known arbiter on an address no thread waits on
///   wakes nobody (none is answered for a thread of priority 49 or lower: the arbiters are not
///   published for it);
/// - WaitSynchronizationN (0x25) and WaitSynchronization1 (0x24): the objects are events or
///   mutexes of the tables and the wait is met now (any: the first ready one in order, every one
///   before it known and not ready; all: every one ready). Taken as the kernel takes them, the
///   emulator replays the takes after the stretch (mutex_done).
bool InprocAnswer(NceRun& run, u32 number) {
    if (shared->mutex_done_count + 16 > NATIVE_MOST_MUTEX_DONE) {
        return false;
    }
    switch (number) {
    case 0x22: {
        // r0 the arbiter, r1 the address, r2 the type (0: signal), r3 the count
        if (run.r[2] != 0) {
            return false;
        }
        const u32 n = std::min(shared->arbiter_count, NATIVE_MOST_ARBITERS);
        bool known = false;
        for (u32 i = 0; i < n && !known; i++) {
            known = shared->arbiters[i] == run.r[0];
        }
        if (!known) {
            return false;
        }
        const u32 w = std::min(shared->arbiter_wait_count, NATIVE_MOST_ARBITER_WAITS);
        for (u32 i = 0; i < w; i++) {
            if (shared->arbiter_waits[i] == run.r[1]) {
                return false;
            }
        }
        run.r[0] = 0;
        shared->arbiter_answers = shared->arbiter_answers + 1;
        g_answered[0]++;
        g_answer_ticks += 5664; // (svc.cpp: ArbitrateAddress)
        return true;
    }
    case 0x24: {
        // r0 the handle, r2 and r3 the timeout
        if (InprocTake(run.r[0], false) != 1) {
            return false;
        }
        InprocTake(run.r[0], true);
        run.r[0] = 0;
        g_answered[2]++;
        g_answer_ticks += 4005; // (svc.cpp: WaitSynchronization1)
        return true;
    }
    case 0x25: {
        // r0 and r4 the timeout, r1 the handles, r2 their count, r3 all (else any); out: r0 the
        // result, r1 the index of the object taken (any)
        const u32 count = run.r[2];
        if (count == 0 || count > 16 || !InprocReadable(run.r[1], count * 4)) {
            return false;
        }
        u32 handles[16];
        std::memcpy(handles, reinterpret_cast<const void*>(static_cast<uintptr_t>(run.r[1])), count * 4);
        if (run.r[3] != 0) {
            for (u32 i = 0; i < count; i++) {
                if (InprocTake(handles[i], false) != 1) {
                    return false;
                }
            }
            for (u32 i = 0; i < count; i++) {
                InprocTake(handles[i], true);
            }
            run.r[0] = 0; // (r1 is left as it was, as the kernel leaves `out`)
        } else {
            u32 i = 0;
            for (; i < count; i++) {
                const int ready = InprocTake(handles[i], false);
                if (ready < 0) {
                    return false;
                }
                if (ready > 0) {
                    break;
                }
            }
            if (i == count) {
                return false;
            }
            InprocTake(handles[i], true);
            run.r[0] = 0;
            run.r[1] = i;
        }
        g_answered[1]++;
        g_answer_ticks += 6918; // (svc.cpp: WaitSynchronizationN)
        return true;
    }
    default:
        return false;
    }
}

void InprocRun(u64 budget_ns) {
    NativeContext& c = shared->context;
    shared->clock_given = shared->clock_base;
    shared->clock_answers = 0;
    shared->clock_slept = 0;
    shared->sleeps_answered = 0;
    shared->work_count = 0;
    if (c.fpscr & NATIVE_VECTOR_BITS) {
        shared->stop = NATIVE_STOP_VECTOR;
        shared->stop_value = c.r[15];
        shared->vector_handed = shared->vector_handed + 1;
        return;
    }
    if (inproc_tid == 0) {
        inproc_tid = static_cast<pid_t>(syscall(SYS_gettid));
    }
    if (inproc_counter == -2) {
        perf_event_attr a{};
        a.type = PERF_TYPE_HARDWARE;
        a.size = sizeof(a);
        a.config = PERF_COUNT_HW_INSTRUCTIONS;
        a.exclude_kernel = 1;
        a.exclude_hv = 1;
        inproc_counter = static_cast<int>(syscall(SYS_perf_event_open, &a, 0, -1, -1, PERF_FLAG_FD_CLOEXEC));
        LOG_INFO(Core_ARM11, "native: in-process instruction counter {}", inproc_counter >= 0 ? "on" : "not given");
    }
    NceRun run{};
    for (int i = 0; i < 16; i++) {
        run.r[i] = c.r[i];
    }
    run.cpsr = c.cpsr;
    run.tpidrurw = c.thread_rw;
    run.tpidruro = c.thread_ro;
    const bool count = shared->count_work && inproc_counter >= 0;
    // (interface 2: the kernel counts each run itself, no counter reads here)
    const bool v2 = inproc_version >= 2;
    run.counter_fd = v2 ? inproc_counter : -1;
    u64 counted = 0;
    const u64 work_from = count && !v2 ? InprocWork() : 0;
    const bool clock_here = inproc_clock_mapped && shared->clock_in_helper != 0;
    if (clock_here) {
        inproc_clock->base = shared->clock_base;
        inproc_clock->given = shared->clock_base;
        inproc_clock->mul = shared->clock_mul;
        inproc_clock->answers = 0;
        inproc_clock->limit = shared->clock_limit;
        inproc_clock->slept = 0;
        inproc_clock->counter_start = CounterNow();
    }
    const bool answer_here = InprocAnswersOn() && shared->mutex_thread != 0;
    const u64 began = CounterNow();
    u32 stop = NATIVE_STOP_PREEMPT, value = 0;
    for (;;) {
        if (budget_ns != 0) {
            const u64 spent = CounterNs(CounterNow() - began);
            if (spent >= budget_ns) {
                break;
            }
            run.budget_ns = budget_ns - spent;
        }
        run.bkpt_passed = 0;
        run.instructions = 0;
        const long why = gamma_nce_enter(&run, c.d, c.fpscr & 0xF800009Fu, c.fpscr & 0x07C89F00u, &c.fpscr,
                                         v2 ? kPrNceRun2 : static_cast<u64>(kPrNceRun));
        if (v2) {
            counted += run.instructions;
            if (run.bkpt_passed != 0) {
                shared->trap_skips = shared->trap_skips + run.bkpt_passed;
            }
        }
        const u32 pc = run.r[15];
        if (why == kNceOther && (run.cpsr & 0x20) == 0 &&
            (run.exit_value == SIGILL || run.exit_value == SIGTRAP)) {
            u32 word;
            std::memcpy(&word, reinterpret_cast<const void*>(static_cast<uintptr_t>(pc)), 4);
            if (run.exit_value == SIGILL && word == kFpscrTrap) {
                const auto site = inproc_fpscr.find(pc);
                if (site != inproc_fpscr.end()) {
                    const u32 original = site->second;
                    if ((original >> 28) != 0xEu && !ConditionHolds(original >> 28, run.cpsr)) {
                        run.r[15] = pc + 4;
                        continue;
                    }
                    const u32 written = run.r[(original >> 12) & 15u];
                    if (written & NATIVE_VECTOR_BITS) {
                        // (the recompiler makes the write and runs the code behind it)
                        stop = NATIVE_STOP_VECTOR;
                        value = pc;
                        shared->vector_handed = shared->vector_handed + 1;
                        break;
                    }
                    c.fpscr = written;
                    run.r[15] = pc + 4;
                    shared->vector_entries = shared->vector_entries + 1;
                    continue;
                }
            }
            if (run.exit_value == SIGTRAP && (word & 0x0FF000F0u) == 0x01200070u && (word >> 28) != 0xEu &&
                !ConditionHolds(word >> 28, run.cpsr)) {
                // (a breakpoint with a condition that does not hold: the console's CPU passes it)
                run.r[15] = pc + 4;
                shared->trap_skips = shared->trap_skips + 1;
                continue;
            }
        }
        switch (why) {
        case kNceSvc:
            stop = NATIVE_STOP_SVC;
            value = run.exit_value & 0x00FFFFFFu;
            if (pc == kInprocClockCode + kClockLeft) {
                // (a read past the bound: answered by the emulator, the guest behind its call)
                InprocClockLeave(run);
                g_clock_left++;
            } else if (clock_here && value == 0x28u && (run.cpsr & 0x20) == 0) {
                // (this one is the emulator's; the next goes through the trampoline)
                InprocPatchClock(pc - 4);
            } else if (answer_here && InprocAnswer(run, value)) {
                // (answered: the guest goes on behind the call. A stop by the budget before its
                // next run is a preemption: left as a stop at this call, the emulator served the
                // call again with the answer's registers, and Sonic Generations hung)
                stop = NATIVE_STOP_PREEMPT;
                value = 0;
                continue;
            }
            break;
        case kNceFault:
            stop = NATIVE_STOP_FAULT;
            value = static_cast<u32>(run.far);
            break;
        case kNceOther:
            stop = NATIVE_STOP_OTHER;
            value = run.exit_value;
            break;
        case kNceSignal:
        case kNceBudget:
        case kNceKick:
            stop = NATIVE_STOP_PREEMPT;
            break;
        default:
            stop = NATIVE_STOP_BROKEN;
            value = static_cast<u32>(-why);
            break;
        }
        if (why != kNceSvc) {
            shared->signal_stops = shared->signal_stops + 1;
            InprocClockRewind(run);
        }
        break;
    }
    if (clock_here) {
        shared->clock_given = inproc_clock->given;
        shared->clock_answers = inproc_clock->answers;
        g_clock_answers += inproc_clock->answers;
    }
    for (int i = 0; i < 16; i++) {
        c.r[i] = run.r[i];
    }
    c.cpsr = run.cpsr;
    c.thread_rw = run.tpidrurw;
    if (count && v2) {
        shared->work_count = static_cast<u32>(std::min<u64>(counted, 0xFFFFFFFFu));
    } else if (count) {
        const u64 work_to = InprocWork();
        shared->work_count = work_to > work_from ? static_cast<u32>(std::min<u64>(work_to - work_from, 0xFFFFFFFFu)) : 0;
    }
    shared->stop = stop;
    shared->stop_value = value;
}

/// A command of the helper's, done on this thread
bool InprocCommand(u64 budget_ns, u64& took_ns) {
    const u64 from = CounterNow();
    switch (shared->command) {
    case NATIVE_CMD_RUN:
        InprocRun(budget_ns);
        break;
    case NATIVE_CMD_MAP:
        InprocMap();
        break;
    case NATIVE_CMD_FORGET_SITES:
        InprocForgetSites();
        break;
    case NATIVE_CMD_FLUSH_CODE:
        InprocFlush();
        break;
    case NATIVE_CMD_SCAN_CODE:
        InprocScan();
        break;
    default:
        break;
    }
    shared->asked = shared->asked + 1;
    shared->done = shared->asked;
    took_ns = CounterNs(CounterNow() - from);
    return true;
}

/// Asks the guest that runs now (or the next stretch) to stop: from any thread
void AskStop(NativeShared* block) {
    if (inproc) {
        prctl(kPrNceKick, inproc_tid != 0 ? inproc_tid : static_cast<pid_t>(block->helper_tid), 0, 0, 0);
    } else {
        syscall(SYS_tgkill, block->helper_pid, block->helper_tid, SIGUSR1);
    }
}

u64 NowNs() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<u64>(t.tv_sec) * 1000000000ull + static_cast<u64>(t.tv_nsec);
}

long Futex(volatile u32* word, int op, u32 value, const timespec* timeout = nullptr) {
    return syscall(SYS_futex, word, op, value, timeout, nullptr, 0);
}

std::string Property(const char* name) {
    char value[PROP_VALUE_MAX] = {};
    __system_property_get(name, value);
    return value;
}

/// Hands the command in `shared->command` to the helper and waits until it is done, sending
/// the stop signal once `budget_ns` is over (0: no limit).
// Host time a look at the answer word takes, measured on the hand-overs long enough to read
// the clock: a hand-over too short for that is timed by its looks.
double g_ns_per_look = 8.0;
// The host time of the last Command, measured or estimated by its looks
u64 g_command_ns = 0;

bool Command(u64 budget_ns) {
    if (inproc) {
        return InprocCommand(budget_ns, g_command_ns);
    }
    const u32 mine = shared->asked + 1;
    // The clock is read only once the wait has lasted a while: on these consoles a clock
    // read is a system call (the kernel's timer erratum work-around keeps it out of the
    // vdso), and two or three of them for every stretch of guest code, most of which last a
    // few microseconds (a system call of the guest's and back), took a fifth of the
    // emulation thread (Xenoblade Chronicles 3D, 160 thousand stretches every 2 s).
    // The budget then counts from the first read, a few microseconds late.
    u64 begun = 0;
    // The command word is stored and the answer word loaded in order with everything else
    // (the registers and the stop reason ahead of them): plain stores of one core may become
    // visible to another in a different order on these CPUs, and the emulator once took the
    // guest's registers back before the helper's stores of them had arrived (the guest then
    // went on from the address and return address of its previous call).
    // (sys.gammaos.azahar_nano.nce_look_estimate=1: the time of a wait is told by its looks
    // (g_ns_per_look) and the clock is
    // read only once that says the looking time or the budget is up. Read every 256 looks, it
    // was 20 to 30 system calls in a wait of 60 us, a system call each on these consoles, and
    // the answer was seen only after the call in progress: Luigi's Mansion: Dark Moon's first
    // save made 28 thousand clock calls a second on the emulation thread, 40 percent of them
    // here. One hand-over in 64 is timed by the clock from end to end to keep the rate true.
    // Off by default: two thirds fewer clock calls in Luigi's Mansion: Dark Moon's first save, but
    // no change in its speed or frames shown, and the short stretches are charged by the new look
    // rate.)
    static const bool estimate = Property("sys.gammaos.azahar_nano.nce_look_estimate") == "1";
    static u32 commands = 0;
    const bool calibrate = estimate && (++commands & 63) == 0;
    const u64 calibrate_from = calibrate ? NowNs() : 0;
    // (sys.gammaos.azahar_nano.nce_spin_us=<n>: microseconds this thread looks before it
    // sleeps, 60 when unset. Every microsecond looked at is a second CPU busy beside the one
    // running the guest: the emulation thread spent about a third of its CPU time looking.)
    static const u64 look_ns = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_spin_us", v);
        const long us = v[0] ? std::atol(v) : 60;
        return static_cast<u64>(std::clamp<long>(us, 0, 1000)) * 1000;
    }();
    __atomic_store_n(&shared->asked, mine, __ATOMIC_SEQ_CST);
    if (shared->helper_sleeps) {
        Futex(&shared->asked, FUTEX_WAKE, 1);
    }
    u64 stop_sent = 0;
    u32 looks = 0;
    u64 waited_since = 0;
    bool slept = false;
    while (__atomic_load_n(&shared->done, __ATOMIC_SEQ_CST) != mine) {
        if ((++looks & 255) != 0) {
            continue;
        }
        if (estimate && begun == 0) {
            const double told = looks * g_ns_per_look;
            if (told < static_cast<double>(look_ns) &&
                (budget_ns == 0 || told < static_cast<double>(budget_ns))) {
                continue;
            }
        }
        const u64 now = NowNs();
        if (begun == 0) {
            // (with the estimate the wait began as long ago as its looks tell)
            begun = estimate ? now - std::min<u64>(now, static_cast<u64>(looks * g_ns_per_look))
                             : now;
        }
        // The stop request, again every 100 us until the helper is back: one that meets
        // the helper's own code on its way into the guest is dropped there.
        if (budget_ns && now - begun >= budget_ns && now - stop_sent >= 100000) {
            stop_sent = now;
            syscall(SYS_tgkill, shared->helper_pid, shared->helper_tid, SIGUSR1);
        }
        if (waited_since == 0) {
            waited_since = estimate ? begun : now;
        } else if (now - waited_since > look_ns) {
            // More than 60 us of looking (a system call comes back in a few): the guest is
            // computing. This thread sleeps instead of keeping a second core busy; the helper
            // wakes it. With a look at whether the helper lives.
            slept = true;
            shared->emulator_sleeps = 1;
            __sync_synchronize();
            Futex(&shared->asked, FUTEX_WAKE, 1); // (costs nothing here, and no wake is ever lost)
            if (__atomic_load_n(&shared->done, __ATOMIC_SEQ_CST) != mine) {
                // Asleep until the helper is done, or until the stop request is due (again).
                long nap_ns = 5000000;
                if (budget_ns) {
                    const u64 due = stop_sent ? stop_sent + 100000 : begun + budget_ns;
                    nap_ns = due > now ? static_cast<long>(std::min<u64>(due - now, 5000000)) : 20000;
                }
                const timespec timeout{0, nap_ns};
                Futex(&shared->done, FUTEX_WAIT, shared->done, &timeout);
            }
            shared->emulator_sleeps = 0;
            // (sys.gammaos.azahar_nano.nce_alive_ms=<n>: whether the helper still lives is looked
            // at once every n ms of these sleeps instead of after every one: a wait4 system call
            // each, 5 percent of the emulation thread's system call time at Luigi's Mansion:
            // Dark Moon's title; default 100, see below)
            static const u64 alive_every_ns = [] {
                char v[PROP_VALUE_MAX] = {};
                __system_property_get("sys.gammaos.azahar_nano.nce_alive_ms", v);
                // (default 100 ms: 1.3 percent less CPU in the Pokemon demo's dialogue on the RG
                // DS, with the lean clock 1.5 percent less in Luigi's Mansion: Dark Moon's opening
                // on the RP Duo Lite; =0: every sleep, as before)
                return static_cast<u64>(v[0] ? std::max<long>(std::atol(v), 0) : 100) * 1000000;
            }();
            static u64 alive_looked_at = 0;
            int status = 0;
            const bool look_alive = alive_every_ns == 0 || now - alive_looked_at >= alive_every_ns;
            if (look_alive) {
                alive_looked_at = now;
            }
            if (look_alive && waitpid(helper, &status, WNOHANG) == helper) {
                LOG_ERROR(Core_ARM11, "native: the helper ended (status {:#x})", status);
                state = State::Off;
                return false;
            }
        }
    }
    if (begun == 0) {
        g_command_ns = static_cast<u64>(looks * g_ns_per_look);
        if (calibrate && looks > 1024) {
            const double per_look = static_cast<double>(NowNs() - calibrate_from) / looks;
            g_ns_per_look = g_ns_per_look * 0.9 + per_look * 0.1;
        }
    } else if (estimate) {
        const u64 now = NowNs();
        g_command_ns = now - begun;
        if (calibrate && !slept && looks > 1024) {
            const double per_look = static_cast<double>(now - calibrate_from) / looks;
            g_ns_per_look = g_ns_per_look * 0.9 + per_look * 0.1;
        }
    } else {
        const u64 now = NowNs();
        const u64 counted = static_cast<u64>(256 * g_ns_per_look);
        g_command_ns = now - begun + counted;
        if (!slept && looks > 1024) {
            const double per_look = static_cast<double>(now - begun) / (looks - 256);
            g_ns_per_look = g_ns_per_look * 0.9 + per_look * 0.1;
        }
    }
    return true;
}

/// The helper of a memory file that is gone (the system was set up anew) is of no use.
void DropHelper() {
    if (helper > 0) {
        kill(helper, SIGKILL);
        waitpid(helper, nullptr, 0);
        helper = -1;
    }
    if (inproc) {
        InprocMapNothing(NATIVE_REGIONS_END >> 12, (NATIVE_GUEST_END - NATIVE_REGIONS_END) >> 12);
        std::fill(inproc_pages.begin(), inproc_pages.end(), 0u);
        inproc_fpscr.clear();
        inproc = false;
    }
    if (shared) {
        munmap(shared, NATIVE_SHARED_BYTES);
        shared = nullptr;
    }
    bound.reset();
    bound_once = false;
    g_code_unseen = true;
    state = State::Untried;
}

namespace {
std::vector<u32> g_mutex_handles;
u32 g_mutex_process = 0;
bool g_mutexes_stale = true;
} // Anonymous namespace

/// The in-process mode (see "In the emulator's own process"): whether it could be set up
bool StartInproc() {
    const long version = prctl(kPrNceVersion, 0, 0, 0, 0);
    if (version != 1 && version != 2) {
        LOG_WARNING(Core_ARM11, "native: no in-process mode in this kernel ({}), the helper runs the guest",
                    version < 0 ? std::strerror(errno) : std::to_string(version));
        return false;
    }
    const int ram_fd = Memory::GuestRamFd();
    if (ram_fd < 0) {
        return false;
    }
    if (!inproc_reserved) {
        // The guest's addresses are this process's own: nothing of the emulator's may be in the
        // low 4 GiB, and nothing may come there later.
        if (FILE* maps = std::fopen("/proc/self/maps", "r")) {
            char line[512];
            while (std::fgets(line, sizeof(line), maps)) {
                if (std::strtoull(line, nullptr, 16) < kLowEnd) {
                    LOG_WARNING(Core_ARM11, "native: the low 4 GiB are in use ({}), the helper runs the guest", line);
                    std::fclose(maps);
                    return false;
                }
            }
            std::fclose(maps);
        }
        void* const low = mmap(reinterpret_cast<void*>(kLowStart), kLowEnd - kLowStart, PROT_NONE,
                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
        if (low != reinterpret_cast<void*>(kLowStart)) {
            if (low != MAP_FAILED) {
                munmap(low, kLowEnd - kLowStart);
            }
            LOG_WARNING(Core_ARM11, "native: the low 4 GiB could not be kept ({}), the helper runs the guest",
                        std::strerror(errno));
            return false;
        }
        inproc_reserved = true;
        // (the clock read's routine, its variables and the trampolines: written here, run by the
        // guest; the guest writes its lr into its trampoline)
        void* const clock = mmap(reinterpret_cast<void*>(static_cast<uintptr_t>(kInprocClockCode)),
                                 kInprocTrampolinesEnd - kInprocClockCode, PROT_READ | PROT_WRITE | PROT_EXEC,
                                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (clock == reinterpret_cast<void*>(static_cast<uintptr_t>(kInprocClockCode))) {
            std::memcpy(clock, kInprocClockWords, sizeof(kInprocClockWords));
            __builtin___clear_cache(static_cast<char*>(clock), static_cast<char*>(clock) + sizeof(kInprocClockWords));
            inproc_clock_mapped = true;
        } else {
            // (the place stays kept, the clock reads stop as other calls)
            mmap(reinterpret_cast<void*>(static_cast<uintptr_t>(kInprocClockCode)),
                 kInprocTrampolinesEnd - kInprocClockCode, PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
            LOG_WARNING(Core_ARM11, "native: no place for the clock read in the guest ({})", std::strerror(errno));
        }
    }
    inproc_trampolines_used = 0;
    void* const block = mmap(nullptr, NATIVE_SHARED_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (block == MAP_FAILED) {
        return false;
    }
    shared = static_cast<NativeShared*>(block);
    std::memset(shared, 0, NATIVE_SHARED_BYTES);
    shared->magic = NATIVE_SHARED_MAGIC;
    u64 hz;
    asm volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    shared->counter_hz = static_cast<u32>(hz);
    shared->helper_pid = static_cast<u32>(getpid());
    shared->helper_tid = static_cast<u32>(syscall(SYS_gettid));
    inproc_ram_fd = ram_fd;
    inproc_pages.assign(NATIVE_GUEST_END >> 12, 0u);
    inproc_fpscr.clear();
    inproc = true;
    // (sys.gammaos.azahar_nano.nce_kernel=1: interface 1 even where the kernel has 2, for A/B)
    inproc_version = Property("sys.gammaos.azahar_nano.nce_kernel") == "1" ? 1 : version;
    LOG_INFO(Core_ARM11,
             "native: in-process, the guest runs on the emulation thread (kernel interface {}, used {}; clock "
             "reads {})",
             version, inproc_version, inproc_clock_mapped ? "in the guest" : "stop");
    return true;
}

void Start() {
    state = State::Off;
    // (a new start, a loaded state among them: the mutexes and their handles are learned anew)
    g_mutex_handles.clear();
    g_mutexes_stale = true;
    memory_generation = Memory::GuestRamGeneration();
    // On unless switched off: sys.gammaos.azahar_nano.nce decides when set (1 on, 0 off, for
    // tests), otherwise the console's own setting persist.gammaos.azahar_nano.nce (0 off).
    // (Off by default before, the Duo Lites ran the recompiler, whose first run of each piece
    // of game code is compiled on the spot: Luigi's Mansion: Dark Moon's opening cutscene froze
    // at the same frames every time.)
    const std::string asked = Property("sys.gammaos.azahar_nano.nce");
    if ((asked.empty() ? Property("persist.gammaos.azahar_nano.nce") : asked) == "0") {
        return;
    }
    if (Property("sys.gammaos.azahar_nano.nce_inproc") != "0" && StartInproc()) {
        state = State::Up;
        return;
    }
    // The helper: the one this library carries, run from a memory file, unless
    // sys.gammaos.azahar_nano.nce_helper names another (for tests).
    std::string path = Property("sys.gammaos.azahar_nano.nce_helper");
    int helper_fd = -1;
#ifdef NATIVE_HELPER_EMBEDDED
    if (path.empty()) {
        helper_fd = static_cast<int>(syscall(SYS_memfd_create, "azahar-nano-nce32", 0));
        std::size_t written = 0;
        while (helper_fd >= 0 && written < helper_image_size) {
            const ssize_t n = write(helper_fd, helper_image + written, helper_image_size - written);
            if (n <= 0) {
                close(helper_fd);
                helper_fd = -1;
                break;
            }
            written += static_cast<std::size_t>(n);
        }
        if (helper_fd >= 0) {
            path = "/proc/self/fd/" + std::to_string(helper_fd);
        }
    }
#endif
    const int ram_fd = Memory::GuestRamFd();
    if (ram_fd < 0 || path.empty() || access(path.c_str(), X_OK) != 0) {
        LOG_WARNING(Core_ARM11, "native: not available (memory file {}, helper '{}', {})", ram_fd, path,
                    std::strerror(errno));
        if (helper_fd >= 0) {
            close(helper_fd);
        }
        return;
    }
    const int shared_fd = static_cast<int>(syscall(SYS_memfd_create, "azahar-native", 0));
    if (shared_fd < 0 || ftruncate(shared_fd, NATIVE_SHARED_BYTES) != 0) {
        return;
    }
    void* const block = mmap(nullptr, NATIVE_SHARED_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, shared_fd, 0);
    if (block == MAP_FAILED) {
        close(shared_fd);
        return;
    }
    shared = static_cast<NativeShared*>(block);
    std::memset(shared, 0, NATIVE_SHARED_BYTES);
    shared->magic = NATIVE_SHARED_MAGIC;
    char a[16], b[16];
    std::snprintf(a, sizeof(a), "%d", shared_fd);
    std::snprintf(b, sizeof(b), "%d", ram_fd);
    helper = fork();
    if (helper == 0) {
        execl(path.c_str(), path.c_str(), a, b, static_cast<char*>(nullptr));
        _exit(127);
    }
    close(shared_fd);
    if (helper_fd >= 0) {
        close(helper_fd);
    }
    if (helper < 0) {
        return;
    }
    // Up once it has named its thread
    for (int i = 0; i < 2000 && shared->helper_tid == 0; i++) {
        int status = 0;
        if (waitpid(helper, &status, WNOHANG) == helper) {
            LOG_ERROR(Core_ARM11, "native: the helper did not start (status {:#x})", status);
            return;
        }
        usleep(1000);
    }
    if (shared->helper_tid == 0) {
        kill(helper, SIGKILL);
        LOG_ERROR(Core_ARM11, "native: the helper did not come up");
        return;
    }
    LOG_INFO(Core_ARM11, "native: helper {} up (process {}, thread {})", path, shared->helper_pid,
             shared->helper_tid);
    state = State::Up;
}

bool SendRuns(const std::vector<std::array<u32, 3>>& runs) {
    for (std::size_t at = 0; at < runs.size();) {
        const std::size_t n = std::min<std::size_t>(NATIVE_MOST_RUNS, runs.size() - at);
        for (std::size_t i = 0; i < n; i++) {
            shared->runs[i] = NativeRun{runs[at + i][0], runs[at + i][1], runs[at + i][2]};
            counts.pages_sent += runs[at + i][1];
        }
        shared->run_count = static_cast<u32>(n);
        shared->command = NATIVE_CMD_MAP;
        counts.map_commands++;
        if (!Command(0)) {
            return false;
        }
        at += n;
    }
    return true;
}

} // namespace

bool Asked() {
    const std::string asked = Property("sys.gammaos.azahar_nano.nce");
    return (asked.empty() ? Property("persist.gammaos.azahar_nano.nce") : asked) != "0";
}

bool Ready() {
    if (state != State::Untried && memory_generation != Memory::GuestRamGeneration()) {
        DropHelper();
    }
    if (state == State::Untried) {
        Start();
    }
    return state == State::Up;
}

bool Bind(Memory::MemorySystem& memory, const std::shared_ptr<Memory::PageTable>& page_table) {
    if (!Ready()) {
        return false;
    }
    std::vector<std::array<u32, 3>> runs;
    const std::shared_ptr<Memory::PageTable> current = bound.lock();
    if (current == page_table) {
        others_asked = 0;
        Memory::NativeViewTake(*page_table, runs);
    } else if (current && ++others_asked < 64) {
        // (another process's slice, as far as can be told: recompiled)
        return false;
    } else {
        // The page table the view was made for is gone or no longer runs (a save state
        // load sets the system up anew): the view becomes this one's.
        if (current) {
            Memory::NativeViewEnd(*current);
        }
        others_asked = 0;
        if (bound_once) {
            // The page table the view was made for is gone: nothing of it stays mapped.
            runs.push_back({0, NATIVE_GUEST_END >> 12, 0});
        }
        if (!Memory::NativeViewBegin(memory, *page_table, runs)) {
            return false;
        }
        bound = page_table;
        // (the helper forgot its patched sites with the old view)
        g_code_unseen = true;
        LOG_INFO(Core_ARM11, "native: view of {} page table, {} runs of pages",
                 bound_once ? "the next" : "the first", runs.size());
        bound_once = true;
    }
    if (runs.empty()) {
        return true;
    }
    // (measuring: what a large update of the view is made of)
    const u64 begun = NowNs();
    const bool sent = SendRuns(runs);
    const u64 took = NowNs() - begun;
    if (took > 5'000'000) {
        u64 pages = 0, granted = 0;
        for (const auto& run : runs) {
            pages += run[1];
            granted += run[2] != 0 ? run[1] : 0;
        }
        LOG_INFO(Core_ARM11,
                 "native: a view update of {} ms: {} runs, {} pages ({} of them given access, the "
                 "rest taken away); first run at page {:05X}, {} pages, state {:X}",
                 took / 1000000, runs.size(), pages, granted, runs[0][0], runs[0][1], runs[0][2]);
    }
    return sent;
}

NativeContext& Context() {
    return shared->context;
}

void BeginStretch() {
    emulation_thread = std::this_thread::get_id();
    __atomic_add_fetch(&shared->stretches, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&shared->stretch_open, 1, __ATOMIC_SEQ_CST);
}

void EndStretch() {
    if (shared) {
        __atomic_store_n(&shared->stretch_open, 0, __ATOMIC_SEQ_CST);
    }
}

// Whether the statistics are on (svc_stats), for threads other than the emulation thread.
static bool NeedHostTimeAny() {
    static std::atomic<u32> polls{0};
    static std::atomic<bool> wanted{false};
    if ((polls.fetch_add(1, std::memory_order_relaxed) & 0x3FF) == 0) {
        wanted.store(Property("sys.gammaos.azahar_nano.svc_stats") == "1",
                     std::memory_order_relaxed);
    }
    return wanted.load(std::memory_order_relaxed);
}

// (svc_stats: view changes another thread made, how many waited for a stretch to end, how
// long, how many stop requests they sent; logged every 2 s by the thread that makes them)
static std::atomic<u64> g_view_changes{0}, g_view_waits{0}, g_view_wait_ns{0}, g_view_signals{0};
static std::atomic<u64> g_view_report_at{0};

void ViewChanged() {
    NativeShared* const block = shared;
    if (state != State::Up || !block || std::this_thread::get_id() == emulation_thread) {
        return;
    }
    g_view_changes.fetch_add(1, std::memory_order_relaxed);
    // The stretch that is open may have taken the list of changes before this one was
    // noted: it is stopped, and this thread goes on when it has ended or another has begun
    // (every stretch takes the list after it is counted).
    const u32 open_at = __atomic_load_n(&block->stretches, __ATOMIC_SEQ_CST);
    // One request to stop, then a quiet wait, asked again only every millisecond: asking
    // every few microseconds kept the helper inside its signal handler, so that neither the
    // guest's stretch nor a view update it was carrying out got anywhere (updates of a single
    // page were measured at 50 to 520 ms, stretches at a second).
    u64 asked_at = 0;
    u64 wait_begun = 0;
    u32 turns = 0;
    while (__atomic_load_n(&block->stretch_open, __ATOMIC_SEQ_CST) != 0 &&
           __atomic_load_n(&block->stretches, __ATOMIC_SEQ_CST) == open_at && state == State::Up) {
        const u64 now = NowNs();
        if (wait_begun == 0) {
            wait_begun = now;
        }
        if (asked_at == 0 || now - asked_at > 1'000'000) {
            asked_at = now;
            AskStop(block);
            g_view_signals.fetch_add(1, std::memory_order_relaxed);
        }
        if (++turns > 200) {
            timespec nap{0, 20'000};
            nanosleep(&nap, nullptr);
        }
    }
    if (wait_begun != 0) {
        g_view_waits.fetch_add(1, std::memory_order_relaxed);
        g_view_wait_ns.fetch_add(NowNs() - wait_begun, std::memory_order_relaxed);
    }
    if ((g_view_changes.load(std::memory_order_relaxed) & 63) == 0 && NeedHostTimeAny()) {
        const u64 now = NowNs();
        u64 last = g_view_report_at.load(std::memory_order_relaxed);
        if (last == 0) {
            g_view_report_at.compare_exchange_strong(last, now);
        } else if (now - last > 2'000'000'000ull &&
                   g_view_report_at.compare_exchange_strong(last, now)) {
            LOG_INFO(Core_ARM11,
                     "native view changes from other threads ({:.1f} s): {}, {} waited for a "
                     "stretch to end ({:.1f} ms in all), {} stop requests sent; page map and "
                     "protection calls (all threads) {}",
                     (now - last) / 1e9, g_view_changes.exchange(0), g_view_waits.exchange(0),
                     g_view_wait_ns.exchange(0) / 1e6, g_view_signals.exchange(0),
                     Memory::g_fastmem_page_calls.exchange(0));
        }
    }
}

namespace {
/// Whether the statistics want the host time of every stretch (svc_stats), looked at now
/// and then.
bool NeedHostTime() {
    static u32 polls = 0;
    static bool wanted = false;
    if ((polls++ & 0x3FFF) == 0) {
        wanted = Property("sys.gammaos.azahar_nano.svc_stats") == "1";
    }
    return wanted;
}
} // namespace

void SetClock(u64 base_ticks, double ns_per_tick, u64 limit_ticks) {
    if (state != State::Up) {
        return;
    }
    // (sys.gammaos.azahar_nano.nce_clock=0: clock reads leave the guest as every system call)
    static const bool clock_here = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_clock", v);
        return v[0] != '0';
    }();
    shared->clock_in_helper = clock_here && shared->counter_hz != 0 ? 1 : 0;
    // (sys.gammaos.azahar_nano.nce_bkpt=0: a conditional breakpoint traps every time it is met)
    static const bool patch_bkpt = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_bkpt", v);
        return v[0] != '0';
    }();
    shared->patch_breakpoints = patch_bkpt ? 1 : 0;
    shared->clock_base = base_ticks;
    shared->clock_given = base_ticks;
    shared->clock_limit = limit_ticks;
    const double ns_per_count = shared->counter_hz != 0 ? 1e9 / shared->counter_hz : 0.0;
    const double ticks_per_count = ns_per_tick > 0.0 ? ns_per_count / ns_per_tick : 0.0;
    shared->clock_mul = static_cast<u32>(std::clamp(ticks_per_count * 65536.0, 0.0, 4294967295.0));
}

u32 StopsLetGo() {
    return state == State::Up ? shared->stops_let_go : 0;
}

u64 ClockGiven() {
    return state == State::Up ? shared->clock_given : 0;
}

void SetSleepAlone(bool alone) {
    if (state != State::Up) {
        return;
    }
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_sleep", v);
        // (on by default: Xenoblade Chronicles 3D sleeps some 3000 times a second, about 80
        // percent of them alone on their core and inside the bound; answered here, the emulator
        // and the helper used about 4 percent less CPU time, six pairs of runs on the RP Duo Lite)
        return v[0] != '0';
    }();
    shared->sleep_patch = on ? 1 : 0;
    shared->sleep_alone = on && alone ? 1 : 0;
}

u64 ClockSlept() {
    return state == State::Up ? shared->clock_slept : 0;
}

u64 TakeAnsweredTicks() {
    const u64 ticks = g_answer_ticks;
    g_answer_ticks = 0;
    return ticks;
}

namespace {
std::atomic<bool> g_nudged{false};
} // Anonymous namespace

void Nudge() {
    // (sys.gammaos.azahar_nano.nce_nudge=0: a GPU interrupt waits for the end of the slice, as
    // before. The recompiler's short runs picked such interrupts up within a tenth of a
    // millisecond of emulated time; behind native stretches 10 percent of Luigi's Mansion: Dark
    // Moon's list interrupts came half a millisecond late or more, and frames whose threads
    // hand over through them took a second refresh)
    static const bool nudge_on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_nudge", v);
        return v[0] != '0';
    }();
    NativeShared* const block = shared;
    if (!nudge_on || state != State::Up || block == nullptr) {
        return;
    }
    g_nudged.store(true, std::memory_order_release);
    if (__atomic_load_n(&block->stretch_open, __ATOMIC_SEQ_CST) != 0) {
        AskStop(block);
    }
}

bool MutexOn() {
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_mutex", v);
        return v[0] != '0';
    }();
    // (in-process: the tables are published for InprocAnswer)
    return on && state == State::Up && (!inproc || InprocAnswersOn());
}

void NoteMutex(u32 process_id, u32 handle) {
    if (process_id != g_mutex_process) {
        g_mutex_handles.clear();
        g_mutex_process = process_id;
    }
    if (g_mutex_handles.size() < NATIVE_MOST_MUTEXES &&
        std::find(g_mutex_handles.begin(), g_mutex_handles.end(), handle) == g_mutex_handles.end()) {
        g_mutex_handles.push_back(handle);
    }
    g_mutexes_stale = true;
}

void MarkMutexesStale() {
    g_mutexes_stale = true;
}

bool MutexesStale() {
    return g_mutexes_stale;
}

const std::vector<u32>& MutexHandles(u32 process_id) {
    if (process_id != g_mutex_process) {
        g_mutex_handles.clear();
        g_mutex_process = process_id;
    }
    return g_mutex_handles;
}

void PublishMutexes(const std::vector<MutexState>& mutexes) {
    if (state != State::Up) {
        return;
    }
    const u32 n = static_cast<u32>(std::min<std::size_t>(mutexes.size(), NATIVE_MOST_MUTEXES));
    for (u32 i = 0; i < n; i++) {
        shared->mutexes[i] = NativeMutex{mutexes[i].handle, mutexes[i].lock_count,
                                         mutexes[i].owner, mutexes[i].waiters ? 1u : 0u};
    }
    shared->mutex_count = n;
    shared->mutex_enabled = n != 0 ? 1 : 0;
    g_mutexes_stale = false;
}

namespace {
std::vector<u32> g_event_handles;
u32 g_event_process = 0;
} // namespace

bool WaitEventsOn() {
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_wait_events", v);
        return v[0] == '1';
    }();
    return on;
}

bool EventsOn() {
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_events", v);
        // (on by default: in Luigi's Mansion: Dark Moon's opening cutscene some 1600 clears and
        // signals a second no longer leave the guest; the emulator and helper used 1.8 percent
        // less CPU time at the same frame rate, the Pokemon demo's dialogue on the RG DS 1.2)
        return v[0] != '0';
    }();
    return on && MutexOn();
}

void NoteEvent(u32 process_id, u32 handle) {
    if (process_id != g_event_process) {
        g_event_handles.clear();
        g_event_process = process_id;
    }
    if (g_event_handles.size() < NATIVE_MOST_EVENTS &&
        std::find(g_event_handles.begin(), g_event_handles.end(), handle) == g_event_handles.end()) {
        g_event_handles.push_back(handle);
    }
}

const std::vector<u32>& EventHandles(u32 process_id) {
    if (process_id != g_event_process) {
        g_event_handles.clear();
        g_event_process = process_id;
    }
    return g_event_handles;
}

void PublishEvents(const std::vector<EventState>& events) {
    if (state != State::Up) {
        return;
    }
    const u32 n = static_cast<u32>(std::min<std::size_t>(events.size(), NATIVE_MOST_EVENTS));
    for (u32 i = 0; i < n; i++) {
        shared->events[i] = NativeEvent{
            events[i].handle, (events[i].busy ? 1u : 0u) |
                                  (events[i].signaled && (WaitEventsOn() || inproc) ? 2u : 0u) |
                                  (events[i].one_shot ? 4u : 0u)};
    }
    shared->event_count = n;
    shared->event_patch = 1;
}

namespace {
std::vector<u32> g_arbiter_handles;
u32 g_arbiter_process = 0;
} // namespace

bool ArbitrateOn() {
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_arbitrate", v);
        // (on by default: in Super Mario 3D Land some 69 percent of the ArbitrateAddress calls,
        // 40 percent of all the guest's system calls, are signals no thread waits for, RG52 Mini
        // 17.12.2026)
        return v[0] != '0';
    }();
    return on && MutexOn();
}

void NoteArbiter(u32 process_id, u32 handle) {
    if (process_id != g_arbiter_process) {
        g_arbiter_handles.clear();
        g_arbiter_process = process_id;
    }
    if (g_arbiter_handles.size() < NATIVE_MOST_ARBITERS &&
        std::find(g_arbiter_handles.begin(), g_arbiter_handles.end(), handle) ==
            g_arbiter_handles.end()) {
        g_arbiter_handles.push_back(handle);
    }
}

const std::vector<u32>& ArbiterHandles(u32 process_id) {
    if (process_id != g_arbiter_process) {
        g_arbiter_handles.clear();
        g_arbiter_process = process_id;
    }
    return g_arbiter_handles;
}

void PublishArbiters(const std::vector<u32>& handles, const std::vector<u32>& waits) {
    if (state != State::Up) {
        return;
    }
    // (the count goes to 0 first: the helper reads it before the list it counts)
    shared->arbiter_count = 0;
    if (waits.size() > NATIVE_MOST_ARBITER_WAITS) {
        shared->arbitrate_patch = 1;
        return;
    }
    for (std::size_t i = 0; i < waits.size(); i++) {
        shared->arbiter_waits[i] = waits[i];
    }
    shared->arbiter_wait_count = static_cast<u32>(waits.size());
    const u32 n = static_cast<u32>(std::min<std::size_t>(handles.size(), NATIVE_MOST_ARBITERS));
    for (u32 i = 0; i < n; i++) {
        shared->arbiters[i] = handles[i];
    }
    shared->arbiter_count = n;
    shared->arbitrate_patch = 1;
}

void SetMutexThread(u32 thread_id) {
    if (state == State::Up) {
        shared->mutex_thread = thread_id;
    }
}

u32 MutexesDoneCount() {
    return state == State::Up ? std::min<u32>(shared->mutex_done_count, NATIVE_MOST_MUTEX_DONE) : 0;
}

void MutexDone(u32 index, u32& call, u32& handle) {
    call = shared->mutex_done[index].call;
    handle = shared->mutex_done[index].handle;
}

void ClearMutexesDone() {
    if (state == State::Up) {
        shared->mutex_done_count = 0;
    }
}

bool TakeNudge() {
    return g_nudged.load(std::memory_order_relaxed) &&
           g_nudged.exchange(false, std::memory_order_acq_rel);
}

int CountMode() {
    static const int mode = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_count", v);
        // (counting a stretch costs the helper two counter reads, two system calls: on every
        // stretch Xenoblade Chronicles 3D, some 90 000 stretches a second, ran 10 percent
        // slower; never counted, a long stretch was charged the host's signals and time off the
        // CPU as the guest's, and Luigi's Mansion: Dark Moon's frames ran over their refresh in
        // emulated time. =2: only the stretches likely to be long are counted, the rest charged
        // at the rate the counted ones measured; that ran Luigi's Mansion's title at 22 percent
        // where host time ran it at 60. On by default since the helper takes and releases
        // uncontended mutexes itself: Xenoblade's stops fell from about 112 000 to 12 000 every
        // two seconds and its counted frame rate equals the uncounted one. =0: never counted.
        // A counted stretch is charged no more than its host time would give (see RunNative:
        // nce_charge_min).)
        return v[0] == '0' ? 0 : v[0] == '2' ? 2 : 1;
    }();
    return mode;
}

Stop Run(u64 budget_ns, u32 work_limit, bool count) {
    Stop stop;
    if (state != State::Up) {
        return stop;
    }
    shared->count_work = count ? 1 : 0;
    // (sys.gammaos.azahar_nano.nce_wait_adapt=0: the helper always looks for a while before it
    // sleeps, as before)
    static const bool wait_adapt = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_wait_adapt", v);
        // (off unless =1: a short stretch took 18.8 us end to end with it on the RP Duo Lite,
        // 9-12 us without; on the RG DS it made no difference to the Pokemon demo's speed)
        return v[0] == '1';
    }();
    shared->wait_adapt = wait_adapt ? 1u : 0u;
    shared->work_count = 0;
    shared->work_limit = work_limit;
    shared->command = NATIVE_CMD_RUN;
    // Host time of the stretch: needed to charge it where the guest's work is not counted,
    // and for the statistics; otherwise not read (see Command).
    // Measured by the clock only for the statistics; otherwise as Command timed it (its
    // looks, or the clock where the stretch was long enough to read it).
    static const bool look_timing = Property("sys.gammaos.azahar_nano.nce_look_timing") != "0";
    const bool timed = GammaLedger::on || NeedHostTime() || !look_timing;
    // (sys.gammaos.azahar_nano.nce_lean_clock=1: the clock is read around the stretch only when
    // its time is used, and the two second window below is looked at every 256 stretches: on
    // these consoles a clock read is a system call, and three of them for every stretch were
    // read whether anything used them or not)
    // (on by default; =0 reads the clock around every stretch as before)
    static const bool lean_clock = Property("sys.gammaos.azahar_nano.nce_lean_clock") != "0";
    const bool read_clock = timed || !lean_clock;
    const u64 begun = read_clock ? NowNs() : 0;
    if (!Command(budget_ns)) {
        EndStretch();
        return stop;
    }
    const u64 ended = read_clock ? NowNs() : 0;
    stop.nanoseconds = timed ? ended - begun : g_command_ns;
    // (the round trip, for the two second line below: the emulator's own time between one
    // stretch's end and the next one's start, and how long a short stretch took end to end)
    static u64 last_ended = 0;
    static u32 last_kind = 0;
    if (read_clock) {
        if (last_ended != 0 && begun > last_ended && begun - last_ended < 1'000'000) {
            g_between_ns += begun - last_ended;
            g_between_n++;
            g_after_ns[last_kind] += begun - last_ended;
            g_after_n[last_kind]++;
        }
        last_ended = ended;
        if (shared->work_count != 0 && shared->work_count < 300) {
            g_short_ns += ended - begun;
            g_short_n++;
        }
    } else {
        last_ended = 0;
    }
    EndStretch();
    stop.reason = shared->stop;
    stop.value = shared->stop_value;
    stop.instructions = shared->work_count;
    last_kind = stop.reason == NATIVE_STOP_SVC ? (stop.value & 0x7Fu) : 0x80u | (stop.reason & 0x7Fu);
    counts.runs++;
    counts.nanoseconds += stop.nanoseconds;
    switch (stop.reason) {
    case NATIVE_STOP_SVC:
        counts.calls++;
        break;
    case NATIVE_STOP_FAULT:
        counts.faults++;
        break;
    case NATIVE_STOP_PREEMPT:
        counts.preempts++;
        break;
    case NATIVE_STOP_VECTOR:
        counts.vectors++;
        break;
    case NATIVE_STOP_BROKEN:
        LOG_ERROR(Core_ARM11, "native: the helper broke ({:#x}), back to the recompiler", stop.value);
        state = State::Off;
        break;
    default:
        counts.others++;
        break;
    }
    // (every two seconds: what ended the stretches, and how many of those stops were signals)
    if (!lean_clock || (counts.runs & 255) == 0) {
        static u64 window_start = 0;
        static Counts last{};
        static u32 last_signals = 0;
        const u64 now = NowNs();
        // (the counts start over when native execution does, and the helper's signal count
        // with a new helper: the window starts over with them)
        static u32 last_trap_skips = 0, last_let_go = 0;
        if (counts.runs < last.runs || counts.calls < last.calls || counts.faults < last.faults ||
            counts.preempts < last.preempts || counts.others < last.others ||
            shared->signal_stops < last_signals || shared->trap_skips < last_trap_skips ||
            shared->stops_let_go < last_let_go) {
            last = {};
            last_signals = 0;
            last_trap_skips = 0;
            last_let_go = 0;
            window_start = now;
        }
        if (window_start == 0) {
            window_start = now;
        } else if (now - window_start >= 2'000'000'000ull) {
            const u32 signals = shared->signal_stops;
            const u32 trap_skips = shared->trap_skips, let_go = shared->stops_let_go;
            LOG_INFO(Core_ARM11,
                     "native stops in {:.1f} s: {} stretches, {} system calls, {} faults, {} "
                     "preempts, {} other; {} of them by a signal; signals that did not stop: {} "
                     "conditional breakpoints passed, {} stop requests let go; emulator between "
                     "stretches {:.2f} us avg, a stretch of under 300 instructions {:.2f} us avg ({})",
                     (now - window_start) / 1e9, counts.runs - last.runs, counts.calls - last.calls,
                     counts.faults - last.faults, counts.preempts - last.preempts,
                     counts.others - last.others, signals - last_signals,
                     trap_skips - last_trap_skips, let_go - last_let_go,
                     g_between_n ? g_between_ns / 1e3 / g_between_n : 0.0,
                     g_short_n ? g_short_ns / 1e3 / g_short_n : 0.0, g_short_n);
            // (short vector code, where the game has any: how often the helper ran its rewritten
            // copy of it and how often the recompiler had to)
            static u32 last_entries = 0, last_handed = 0;
            const u32 entries = shared->vector_entries, handed = shared->vector_handed;
            if (entries < last_entries || handed < last_handed) {
                last_entries = last_handed = 0; // (a new helper counts from nothing)
            }
            if (entries != last_entries || handed != last_handed) {
                LOG_INFO(Core_ARM11,
                         "native short vectors in {:.1f} s: {} runs of rewritten code, {} handed to "
                         "the recompiler; {} status register writes patched, {} pieces rewritten, {} "
                         "refused",
                         (now - window_start) / 1e9, entries - last_entries, handed - last_handed,
                         shared->vector_sites, shared->vector_regions, shared->vector_refused);
            }
            last_entries = entries;
            last_handed = handed;
            static u32 last_answers = 0;
            const u32 answers = shared->arbiter_answers;
            if (answers < last_answers) {
                last_answers = 0;
            }
            if (answers != last_answers) {
                LOG_INFO(Core_ARM11, "native: {} ArbitrateAddress signals answered in the helper in {:.1f} s",
                         answers - last_answers, (now - window_start) / 1e9);
            }
            last_answers = answers;
            {
                // (svc_stats: where the emulator's time between stretches went, by what stopped
                // the guest, the costliest first; and the clock reads that did not stop it)
                std::vector<std::pair<u64, u32>> kinds;
                for (u32 k = 0; k < g_after_n.size(); k++) {
                    if (g_after_n[k] != 0) {
                        kinds.emplace_back(g_after_ns[k], k);
                    }
                }
                std::sort(kinds.begin(), kinds.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                std::string text;
                for (std::size_t i = 0; i < kinds.size() && i < 12; i++) {
                    const u32 k = kinds[i].second;
                    text += fmt::format(" {}{:02X}:{}x{:.2f}us={:.1f}ms", (k & 0x80u) ? "stop" : "", k & 0x7Fu,
                                        g_after_n[k], g_after_ns[k] / 1e3 / g_after_n[k], g_after_ns[k] / 1e6);
                }
                static u64 last_clock_answers = 0, last_clock_left = 0;
                static std::array<u64, 3> last_answered{};
                if (!text.empty() || g_clock_answers != last_clock_answers) {
                    LOG_INFO(Core_ARM11,
                             "native: in {:.1f} s stretches {:.1f} ms, emulator between them {:.1f} ms, clock "
                             "reads answered in the guest {} (past the bound, left to the emulator {}), calls "
                             "answered between runs: ArbitrateAddress {} WaitSynchronizationN {} "
                             "WaitSynchronization1 {}; emulator time by what stopped the guest (call number, "
                             "or stop reason):{}",
                             (now - window_start) / 1e9, (counts.nanoseconds - last.nanoseconds) / 1e6,
                             g_between_ns / 1e6, g_clock_answers - last_clock_answers, g_clock_left - last_clock_left,
                             g_answered[0] - last_answered[0], g_answered[1] - last_answered[1],
                             g_answered[2] - last_answered[2], text);
                }
                last_answered = g_answered;
                last_clock_answers = g_clock_answers;
                last_clock_left = g_clock_left;
                g_after_ns.fill(0);
                g_after_n.fill(0);
            }
            g_between_ns = g_between_n = g_short_ns = g_short_n = 0;
            last = counts;
            last_signals = signals;
            last_trap_skips = trap_skips;
            last_let_go = let_go;
            window_start = now;
        }
    }
    return stop;
}

u32 CodeWord(u32 address, u32 word) {
    // (a patched site holds a branch)
    if (state != State::Up || ((word & 0x0E000000) != 0x0A000000 && word != kFpscrTrap)) {
        return word;
    }
    const u32 noted = shared->site_count;
    const u32 count = noted < NATIVE_MOST_SITES ? noted : NATIVE_MOST_SITES;
    for (u32 i = 0; i < count; i++) {
        const NativeSite& site = shared->sites[i];
        if (site.address == address && site.patched == word) {
            return site.original;
        }
    }
    return word;
}

void GiveCodeBack(Memory::MemorySystem& memory) {
    if (state != State::Up || shared->site_count == 0) {
        return;
    }
    const u32 noted = shared->site_count;
    const u32 count = noted < NATIVE_MOST_SITES ? noted : NATIVE_MOST_SITES;
    u32 given = 0;
    for (u32 i = 0; i < count; i++) {
        const NativeSite& site = shared->sites[i];
        u8* const at = memory.GetPointer(site.address);
        u32 word = 0;
        if (at) {
            std::memcpy(&word, at, 4);
        }
        if (at && word == site.patched) {
            std::memcpy(at, &site.original, 4);
            given++;
        }
    }
    shared->command = NATIVE_CMD_FORGET_SITES;
    Command(0);
    // (the status register writes among them do not trap: they are found again before the
    // guest next runs, see WatchCode)
    g_code_unseen = true;
    LOG_INFO(Core_ARM11, "native: {} of {} patched call sites given their instruction back", given, count);
}

void CodeChanged(u32 address, u32 bytes) {
    if (state != State::Up || !bound_once) {
        return;
    }
    shared->runs[0] = NativeRun{address, bytes, 0};
    shared->command = NATIVE_CMD_FLUSH_CODE;
    Command(0);
}

void WatchCode(u32 address, u32 bytes) {
    if (state != State::Up || !bound_once || bytes == 0) {
        return;
    }
    if (address == g_code_address && bytes == g_code_bytes && !g_code_unseen) {
        return;
    }
    g_code_address = address;
    g_code_bytes = bytes;
    g_code_unseen = false;
    static const bool on = Property("sys.gammaos.azahar_nano.nce_vector") != "0";
    if (!on) {
        return;
    }
    const u32 before = shared->vector_sites;
    shared->runs[0] = NativeRun{address, bytes, 0};
    shared->command = NATIVE_CMD_SCAN_CODE;
    if (!Command(0)) {
        return;
    }
    if (const u32 found = shared->vector_sites - before; found != 0) {
        LOG_INFO(Core_ARM11,
                 "native: {} writes of the floating point status register patched in the code at "
                 "{:08X} ({} bytes)",
                 found, address, bytes);
    }
}

Counts TakeCounts() {
    const Counts taken = counts;
    counts = {};
    return taken;
}

} // namespace Core::Native
