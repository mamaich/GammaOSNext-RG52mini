// GammaOS: the helper process of native execution. A 32-bit ARM program whose address space
// below NATIVE_GUEST_END is the guest's: the emulator's memory file is mapped there page by
// page as the emulator's own view has it, and the guest's code runs on the host CPU as it is.
// Whatever the guest cannot do by itself ends in a signal: a system call (a filter lets only
// this program's own code make them), an access the view does not allow, or the emulator's
// request to stop. The handler puts the guest's registers into the shared block and goes
// back to the loop below, which tells the emulator and waits for the next command.
// A system call site in ARM code traps once: the handler replaces the instruction by a
// branch to a trampoline, and from then on the call leaves the guest without a signal.
//
// From the first command on nothing of the C library is used (its thread register is the
// guest's while the guest's code is in charge of this thread, and stays so in between).
//
//   azahar-nano-nce32 <shared block fd> <guest memory fd>
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/futex.h>
#include <linux/perf_event.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#include "../native_shared.h"

#ifndef __ARM_NR_set_tls
#define __ARM_NR_set_tls 0x0f0005
#endif
#ifndef __ARM_NR_cacheflush
#define __ARM_NR_cacheflush 0x0f0002
#endif

void native_enter(void* entry_block, uint32_t* host_sp);
void native_leave(void);
void native_clock_entry(void);
void native_mutex_wait_entry(void);
void native_mutex_release_entry(void);
void native_event_clear_entry(void);
void native_event_signal_entry(void);
void native_sleep_entry(void);
void native_arbitrate_entry(void);
void native_fpscr_entry(void);
// (offsets the assembly reads)
_Static_assert(offsetof(struct NativeShared, mutex_enabled) % 4 == 0, "word aligned");
const uint32_t native_mutex_offsets[4] = {
    offsetof(struct NativeShared, mutex_enabled),
    offsetof(struct NativeShared, mutex_done_count),
    offsetof(struct NativeShared, mutex_done),
    sizeof(struct NativeMutex),
};
_Static_assert(offsetof(struct NativeShared, event_count) % 4 == 0, "word aligned");
_Static_assert(sizeof(struct NativeEvent) == 8, "native_event_common steps 8 bytes");
_Static_assert(offsetof(struct NativeShared, arbiter_count) % 4 == 0 &&
                   offsetof(struct NativeShared, arbiter_wait_count) % 4 == 0 &&
                   offsetof(struct NativeShared, arbiter_answers) % 4 == 0,
               "word aligned");
_Static_assert(offsetof(struct NativeShared, arbiters) ==
                       offsetof(struct NativeShared, arbiter_count) + 4 &&
                   offsetof(struct NativeShared, arbiter_waits) ==
                       offsetof(struct NativeShared, arbiter_wait_count) + 4,
               "each list right behind its count");
_Static_assert(sizeof(struct NativeShared) <= NATIVE_SHARED_BYTES, "the shared block fits");
// (read by native_arbitrate_entry)
const uint32_t native_arbiter_offsets[3] = {
    offsetof(struct NativeShared, arbiter_count),
    offsetof(struct NativeShared, arbiter_wait_count),
    offsetof(struct NativeShared, arbiter_answers),
};
const uint32_t native_event_offsets[1] = {
    offsetof(struct NativeShared, event_count),
};

// (the assembly counts the runs of a rewritten copy of short vector code here)
const uint32_t native_vector_offsets[1] = {
    offsetof(struct NativeShared, vector_entries),
};

// A clock read answered without leaving the guest (native_clock_entry, in the assembly file,
// reads and writes these; the layout is fixed there): the host counter as the stretch began,
// the emulated clock then, the latest value given out, emulated ticks per counter tick (16.16)
// and how many reads were answered.
struct ClockVars {
    uint64_t counter_start;
    uint64_t base;
    uint64_t given;
    uint32_t mul;
    uint32_t answers;
    uint64_t limit;
    uint64_t slept; // emulated ticks of sleeps answered in this stretch (every answer adds them)
};
struct ClockVars clock_vars;
_Static_assert(offsetof(struct ClockVars, base) == 8 && offsetof(struct ClockVars, given) == 16 &&
                   offsetof(struct ClockVars, mul) == 24 && offsetof(struct ClockVars, answers) == 28 &&
                   offsetof(struct ClockVars, limit) == 32 && offsetof(struct ClockVars, slept) == 40,
               "native_clock_entry reads this layout");


static inline uint64_t host_counter(void) {
    uint32_t low, high;
    __asm__ volatile("mrrc p15, 1, %0, %1, c14" : "=r"(low), "=r"(high));
    return ((uint64_t)high << 32) | low;
}

void native_call_entry(void);

// (named by the assembly as well)
struct NativeShared* shared;

// Emulated ticks (268111856 a second) per nanosecond, 0.32 fixed point
#define SLEEP_TICKS_PER_NS_Q32 1151531653ull

// A SleepThread at a patched site (native_sleep_entry, on the routine's own stack): answered here
// when the thread is alone on its core (sleep_alone) and the sleep ends before the core's next
// event: nothing could run or happen in its place, so the sleep is only time, which the
// emulated clock takes on (clock_vars.slept, read by the clock answers and charged by the
// emulator after the stretch). A sleep of 0 (a yield with nothing to yield to) returns at
// once. Returns 1 when answered, 0 when the call has to leave the guest. Integer only: the
// routine keeps no floating point register of the guest's.
__attribute__((no_stack_protector)) uint32_t native_sleep_try(uint32_t ns_low, uint32_t ns_high) {
    if (!shared->sleep_alone || ns_high != 0) {
        return 0;
    }
    if (ns_low == 0) {
        return 1;
    }
    const uint64_t ticks = ((uint64_t)ns_low * SLEEP_TICKS_PER_NS_Q32) >> 32;
    const uint64_t since = host_counter() - clock_vars.counter_start;
    if (since >> 32) {
        return 0;
    }
    uint64_t now = clock_vars.base + ((since * clock_vars.mul) >> 16) + 40 + clock_vars.slept;
    if (now < clock_vars.given) {
        now = clock_vars.given;
    }
    if (now + ticks > clock_vars.limit) {
        return 0;
    }
    clock_vars.slept += ticks;
    clock_vars.given = now + ticks;
    shared->sleeps_answered++;
    return 1;
}
uint32_t host_sp;
volatile int in_guest;

// The two words the sides hand a command over with. A store of one must not be seen by the
// other side before the stores made ahead of it (the registers, the stop reason): on these
// CPUs plain stores from one core may become visible in another order.
static inline uint32_t asked_now(void) {
    return __atomic_load_n(&shared->asked, __ATOMIC_SEQ_CST);
}
static inline void set_done(uint32_t value) {
    __atomic_store_n(&shared->done, value, __ATOMIC_SEQ_CST);
}

static int guest_memory_fd = -1;
static uint32_t thread_register_now;
/// The view, page by page, as the emulator sent it (see NativeRun)
static uint32_t page_state[NATIVE_GUEST_END >> 12];
static uint32_t trampolines_used;

// A system call made right here, with nothing of the C library in between (its own thread
// register is not in place while the guest runs).
static inline long raw_call(long number, long a, long b, long c, long d, long e, long f) {
    register long r7 __asm__("r7") = number;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5) : "memory");
    return r0;
}

static inline uint32_t read_thread_register(void) {
    uint32_t value;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(value));
    return value;
}

// The floating point registers as the kernel put them into the signal frame
struct vfp_frame {
    uint32_t magic;
    uint32_t size;
    uint64_t d[32];
    uint32_t fpscr;
};
#define VFP_FRAME_MAGIC 0x56465001u

// Words of the trampoline of a floating point status register write (see patch_fpscr_site)
enum {
    FPSCR_T_REGISTER = 8,
    FPSCR_T_REGION = 9,
    FPSCR_T_REGION_BITS = 10,
    FPSCR_T_INTO_REGION = 11,
    FPSCR_T_MARK = 13,
    FPSCR_T_REFUSED_BITS = 14,
    FPSCR_T_LEAVE = 24,
};
#define FPSCR_SITE_MARK 0x46505352u

// The instruction of a system call site becomes a branch to a new trampoline. The page is
// written through the memory file (the guest's view of its code is read-only).
__attribute__((no_stack_protector)) static void patch_site(uint32_t site, uint32_t word) {
    const uint32_t count = shared->site_count;
    const uint32_t state = page_state[site >> 12];
    const uint32_t trampoline = NATIVE_TRAMPOLINES + trampolines_used * NATIVE_TRAMPOLINE_BYTES;
    if (count >= NATIVE_MOST_SITES || state == 0 ||
        trampoline + NATIVE_TRAMPOLINE_BYTES > NATIVE_TRAMPOLINES_END) {
        return;
    }
    uint32_t* const t = (uint32_t*)trampoline;
    if (shared->clock_in_helper && (word & 0x00FFFFFFu) == 0x28u) {
        // A clock read: answered here and the guest goes on at once. The words a signal looks
        // at stay where they are in the other trampolines (the guest's lr at t[5], the address
        // it goes on at in t[6]), so a guest stopped in here is put back in front of its call
        // in the same way, and reads the clock again.
        t[0] = 0xe58fe00c; // str lr, [pc, #12]    -> t[5]
        t[1] = 0xe1a0e00f; // mov lr, pc           (lr = &t[3])
        t[2] = 0xe59ff00c; // ldr pc, [pc, #12]    -> t[7]: the answer, back to t[3]
        t[3] = 0xe59fe000; // ldr lr, [pc, #0]     -> t[5]
        t[4] = 0xe59ff000; // ldr pc, [pc, #0]     -> t[6]
        t[5] = 0;          // the guest's lr
        t[6] = site + 4;
        t[7] = (uint32_t)&native_clock_entry;
        t[FPSCR_T_MARK] = 0;
    } else if ((shared->mutex_enabled &&
                ((word & 0x00FFFFFFu) == 0x24u || (word & 0x00FFFFFFu) == 0x14u)) ||
               (shared->event_patch &&
                ((word & 0x00FFFFFFu) == 0x19u || (word & 0x00FFFFFFu) == 0x18u ||
                 (word & 0x00FFFFFFu) == 0x24u)) ||
               (shared->sleep_patch && (word & 0x00FFFFFFu) == 0x0Au) ||
               (shared->arbitrate_patch && (word & 0x00FFFFFFu) == 0x22u)) {
        // (an event clear or signal takes the same trampoline with native_event_* instead)
        // A mutex take (WaitSynchronization1) or release: the same words as any call, but the
        // routine first tries it on the emulator's table (native_mutex_*), and only when it
        // cannot does the call leave the guest as every other one (native_call_entry).
        t[0] = 0xe58fe00c; // str lr, [pc, #12]    -> t[5]
        t[1] = 0xe1a0e00f; // mov lr, pc           (lr = &t[3])
        t[2] = 0xe59ff00c; // ldr pc, [pc, #12]    -> t[7]: the routine, back to t[3] when done
        t[3] = 0xe59fe000; // ldr lr, [pc, #0]     -> t[5]
        t[4] = 0xe59ff000; // ldr pc, [pc, #0]     -> t[6]
        t[5] = 0;          // the guest's lr
        t[6] = site + 4;
        const uint32_t number = word & 0x00FFFFFFu;
        t[7] = number == 0x24u   ? (uint32_t)&native_mutex_wait_entry
               : number == 0x14u ? (uint32_t)&native_mutex_release_entry
               : number == 0x19u ? (uint32_t)&native_event_clear_entry
               : number == 0x18u ? (uint32_t)&native_event_signal_entry
               : number == 0x22u ? (uint32_t)&native_arbitrate_entry
                                 : (uint32_t)&native_sleep_entry;
        // (words 16-23: the routine's save area; 24-28: the block native_call_entry reads when
        // the call leaves the guest after all: the call's number, the guest's lr, the address
        // it goes on at, a word for its r0)
        for (int i = 8; i < (int)(NATIVE_TRAMPOLINE_BYTES / 4); i++) {
            t[i] = 0;
        }
        t[25] = word & 0x00FFFFFFu;
        t[27] = site + 4;
    } else {
    // Nothing of the guest's is touched, its stack included: the two registers the way out
    // needs are kept in words of the trampoline itself (one guest thread runs at a time, and
    // one that is stopped in here is put back in front of its call).
    t[0] = 0xe58fe00c; // str lr, [pc, #12]    -> t[5]
    t[1] = 0xe1a0e00f; // mov lr, pc           (lr = &t[3])
    t[2] = 0xe51ff004; // ldr pc, [pc, #-4]    -> t[3]
    t[3] = (uint32_t)&native_call_entry;
    t[4] = word & 0x00FFFFFFu;
    t[5] = 0;          // the guest's lr
    t[6] = site + 4;
    t[7] = 0;          // the guest's r0
    t[FPSCR_T_MARK] = 0;
    }
    raw_call(__ARM_NR_cacheflush, (long)trampoline, (long)(trampoline + NATIVE_TRAMPOLINE_BYTES), 0, 0, 0, 0);
    const uint32_t distance = (trampoline - (site + 8)) >> 2;
    const uint32_t branch = (word & 0xF0000000u) | 0x0A000000u | (distance & 0x00FFFFFFu);
    const uint64_t offset = ((uint64_t)((state >> 2) - 1) << 12) | (site & 0xFFFu);
    if (raw_call(SYS_pwrite64, guest_memory_fd, (long)&branch, 4, 0, (long)(uint32_t)offset,
                 (long)(uint32_t)(offset >> 32)) != 4) {
        return;
    }
    raw_call(__ARM_NR_cacheflush, (long)site, (long)(site + 4), 0, 0, 0, 0);
    trampolines_used++;
    shared->sites[count].address = site;
    shared->sites[count].original = word;
    shared->sites[count].patched = branch;
    shared->site_count = count + 1;
}

// A conditional breakpoint (ARM state) that just trapped while its condition did not hold:
// the instruction becomes a branch on the same condition to a trampoline holding the
// breakpoint without a condition. While the condition does not hold, which is the point of
// such a check, the guest passes the branch like any instruction; when it holds, the branch is
// taken and the breakpoint traps in the trampoline, where the guest is put back in front of
// the original instruction (t[6]) as for a call site, and stops there.
__attribute__((no_stack_protector)) static void patch_breakpoint(uint32_t site, uint32_t word) {
    const uint32_t count = shared->site_count;
    const uint32_t state = page_state[site >> 12];
    const uint32_t trampoline = NATIVE_TRAMPOLINES + trampolines_used * NATIVE_TRAMPOLINE_BYTES;
    if (!shared->patch_breakpoints || count >= NATIVE_MOST_SITES || state == 0 ||
        trampoline + NATIVE_TRAMPOLINE_BYTES > NATIVE_TRAMPOLINES_END) {
        return;
    }
    uint32_t* const t = (uint32_t*)trampoline;
    t[0] = (word & 0x0FFFFFFFu) | 0xE0000000u; // the breakpoint, always
    t[1] = t[2] = t[3] = t[4] = t[5] = 0;
    t[6] = site + 4;
    t[7] = 0;
    t[FPSCR_T_MARK] = 0;
    raw_call(__ARM_NR_cacheflush, (long)trampoline, (long)(trampoline + NATIVE_TRAMPOLINE_BYTES), 0, 0, 0, 0);
    const uint32_t distance = (trampoline - (site + 8)) >> 2;
    const uint32_t branch = (word & 0xF0000000u) | 0x0A000000u | (distance & 0x00FFFFFFu);
    const uint64_t offset = ((uint64_t)((state >> 2) - 1) << 12) | (site & 0xFFFu);
    if (raw_call(SYS_pwrite64, guest_memory_fd, (long)&branch, 4, 0, (long)(uint32_t)offset,
                 (long)(uint32_t)(offset >> 32)) != 4) {
        return;
    }
    raw_call(__ARM_NR_cacheflush, (long)site, (long)(site + 4), 0, 0, 0, 0);
    trampolines_used++;
    shared->sites[count].address = site;
    shared->sites[count].original = word;
    shared->sites[count].patched = branch;
    shared->site_count = count + 1;
}

// ---- Short vectors -----------------------------------------------------------------------
// The console's CPU (VFPv2) repeats an arithmetic instruction over a row of registers while the
// status register holds a vector length; the host ignores the length and computes one element.
// Two things keep the guest right (NATIVE_VECTOR_BITS in native_shared.h):
// every write of the status register in the program's code is found ahead and goes through a
// trampoline (patch_fpscr_site, native_fpscr_entry), and the code between a write that sets a
// length and the next write is run from a copy made here, in which every instruction the
// length applies to is spelled out one element at a time (native_vector_build). The guest's
// own code never runs with a length set; what cannot be copied is left to the recompiler.

// A write of the status register (vmsr fpscr, Rt; ARM state) becomes a branch to a trampoline:
//   t[0]-t[7]  as a call answered in the helper: lr kept in t[5], the routine at t[7], back to
//              t[3], which goes on behind the instruction (t[6])
//   t[8]       the number of Rt
//   t[9] t[10] the rewritten copy of the code behind the instruction and the bits it is for
//   t[11] t[12] the way into the copy: the guest's lr back, then a jump to t[9]
//   t[13]      the mark of this kind; t[14] bits no copy could be made for
//   t[24]-t[28] the words native_vector_leave reads when the guest leaves in front of the write
__attribute__((no_stack_protector)) static void patch_fpscr_site(uint32_t site, uint32_t word) {
    const uint32_t count = shared->site_count;
    const uint32_t state = page_state[site >> 12];
    const uint32_t trampoline = NATIVE_TRAMPOLINES + trampolines_used * NATIVE_TRAMPOLINE_BYTES;
    const uint32_t rt = (word >> 12) & 15u;
    if (count >= NATIVE_MOST_SITES || state == 0 || rt == 15u ||
        trampoline + NATIVE_TRAMPOLINE_BYTES > NATIVE_TRAMPOLINES_END ||
        site - trampoline >= 0x02000000u /* a branch's reach */) {
        return;
    }
    uint32_t* const t = (uint32_t*)trampoline;
    for (int i = 0; i < (int)(NATIVE_TRAMPOLINE_BYTES / 4); i++) {
        t[i] = 0;
    }
    t[0] = 0xe58fe00c; // str lr, [pc, #12]    -> t[5]
    t[1] = 0xe1a0e00f; // mov lr, pc           (lr = &t[3])
    t[2] = 0xe59ff00c; // ldr pc, [pc, #12]    -> t[7]: the routine
    t[3] = 0xe59fe000; // ldr lr, [pc, #0]     -> t[5]
    t[4] = 0xe59ff000; // ldr pc, [pc, #0]     -> t[6]
    t[6] = site + 4;
    t[7] = (uint32_t)&native_fpscr_entry;
    t[FPSCR_T_REGISTER] = rt;
    t[FPSCR_T_INTO_REGION] = 0xe51fe020;     // ldr lr, [pc, #-32]  -> t[5]
    t[FPSCR_T_INTO_REGION + 1] = 0xe51ff014; // ldr pc, [pc, #-20]  -> t[9]
    t[FPSCR_T_MARK] = FPSCR_SITE_MARK;
    t[FPSCR_T_LEAVE + 1] = site;
    t[FPSCR_T_LEAVE + 3] = site; // (the guest goes on at the write itself, in the recompiler)
    raw_call(__ARM_NR_cacheflush, (long)trampoline, (long)(trampoline + NATIVE_TRAMPOLINE_BYTES), 0, 0, 0, 0);
    const uint32_t distance = (trampoline - (site + 8)) >> 2;
    const uint32_t branch = (word & 0xF0000000u) | 0x0A000000u | (distance & 0x00FFFFFFu);
    const uint64_t offset = ((uint64_t)((state >> 2) - 1) << 12) | (site & 0xFFFu);
    if (raw_call(SYS_pwrite64, guest_memory_fd, (long)&branch, 4, 0, (long)(uint32_t)offset,
                 (long)(uint32_t)(offset >> 32)) != 4) {
        return;
    }
    raw_call(__ARM_NR_cacheflush, (long)site, (long)(site + 4), 0, 0, 0, 0);
    trampolines_used++;
    shared->sites[count].address = site;
    shared->sites[count].original = word;
    shared->sites[count].patched = branch;
    shared->site_count = count + 1;
    shared->vector_sites = shared->vector_sites + 1;
}

// The program's code in runs[0] (address, bytes), as the emulator names it: every write of the
// status register in it gets its trampoline. (Before the guest runs any of it, and again after
// the sites were given their instructions back: unlike a system call, a write does not trap, so
// none can be left to be found when it is met.)
__attribute__((no_stack_protector)) static void scan_code(void) {
    uint32_t address = (shared->runs[0].first_page + 3u) & ~3u;
    uint32_t end = shared->runs[0].first_page + shared->runs[0].count;
    if (end > NATIVE_GUEST_END || end < address) {
        end = NATIVE_GUEST_END;
    }
    end &= ~3u;
    while (address < end) {
        const uint32_t page_end = (address | 0xFFFu) + 1;
        const uint32_t until = page_end < end ? page_end : end;
        if (address >= NATIVE_REGIONS_END && (page_state[address >> 12] & 1u) != 0) {
            for (uint32_t at = address; at < until; at += 4) {
                const uint32_t word = *(const uint32_t*)at;
                if ((word & 0x0FFF0FFFu) == 0x0EE10A10u && (word >> 28) != 0xFu) {
                    patch_fpscr_site(at, word);
                }
            }
        }
        address = until;
    }
}

// A rewritten copy of the guest's code from `guest_begin` up to the next write of the status
// register, for one setting of the vector bits. `map` has a word for every word of `code`:
// the guest instruction it belongs to (its index from guest_begin), with bit 15 set on the
// first word of that instruction's copy.
struct VectorRegion {
    uint32_t guest_begin;
    uint32_t guest_count;
    uint32_t bits;
    uint32_t words;
    uint32_t* code;
    uint16_t* map;
};
enum { kMostRegions = 256, kMostRegionInstructions = 512 };
static struct VectorRegion regions[kMostRegions];
static uint32_t region_count;
static uint32_t regions_used; // bytes of [NATIVE_REGIONS, NATIVE_REGIONS_END) given out

// Every copy is dropped (the guest's code changed, or the patched sites were forgotten): the
// trampolines that are still in use make theirs again when next met.
__attribute__((no_stack_protector)) static void drop_regions(void) {
    if (region_count == 0 && regions_used == 0) {
        return;
    }
    region_count = 0;
    regions_used = 0;
    for (uint32_t i = 0; i < trampolines_used; i++) {
        uint32_t* const t = (uint32_t*)(NATIVE_TRAMPOLINES + i * NATIVE_TRAMPOLINE_BYTES);
        if (t[FPSCR_T_MARK] == FPSCR_SITE_MARK) {
            t[FPSCR_T_REGION] = 0;
            t[FPSCR_T_REGION_BITS] = 0;
            t[FPSCR_T_REFUSED_BITS] = 0;
        }
    }
}

__attribute__((no_stack_protector)) static const struct VectorRegion* region_at(uint32_t pc) {
    for (uint32_t i = 0; i < region_count; i++) {
        const uint32_t begin = (uint32_t)regions[i].code;
        if (pc >= begin && pc < begin + regions[i].words * 4u) {
            return &regions[i];
        }
    }
    return NULL;
}

// What an instruction of the guest's becomes in a copy
enum VectorKind {
    kRefuse = 0,       // not copied: the region is left to the recompiler
    kCopy,             // as it is
    kVector3,          // Fd = Fn op Fm, repeated over the vector
    kVector2,          // Fd = op Fm, repeated over the vector
    kBranch,           // a branch inside the region, to the same place in the copy
    kLoadLiteral,      // ldr Rd, [pc, #n]: the address is kept in the copy, the word read from there
    kLoadAddress,      // add/sub Rd, pc, #n: the address it gives, kept in the copy
    kLoadFloatLiteral, // vldr Fd, [pc, #n]: the literal is kept in the copy
    kReadStatus,       // vmrs Rt, fpscr: the vector bits are added to what the host gives
    kEnd,              // the next write of the status register: the region ends in front of it
};

// The word at a guest address, if the helper's view has the page to read
__attribute__((no_stack_protector)) static int guest_word(uint32_t address, uint32_t* word) {
    if (address < NATIVE_REGIONS_END || address >= NATIVE_GUEST_END - 4u || (address & 3u) != 0 ||
        (page_state[address >> 12] & 1u) == 0) {
        return 0;
    }
    *word = *(const uint32_t*)address;
    return 1;
}

// The registers of a vector instruction: single precision numbers 0-31 in banks of eight,
// double precision 0-15 in banks of four; the first bank of each holds scalars.
struct VectorOperands {
    uint32_t d, n, m, bank;
};

// (`three`: the instruction has a first operand; without one its field is part of the operation)
__attribute__((no_stack_protector)) static int vector_operands(uint32_t word, int three, struct VectorOperands* o) {
    const uint32_t vd = (word >> 12) & 15u, vn = (word >> 16) & 15u, vm = word & 15u;
    const uint32_t D = (word >> 22) & 1u, N = (word >> 7) & 1u, M = (word >> 5) & 1u;
    if (word & 0x100u) {
        // (double precision: the console's CPU has d0-d15 only)
        if (D || M || (three && N)) {
            return 0;
        }
        o->d = vd;
        o->n = vn;
        o->m = vm;
        o->bank = 4;
    } else {
        o->d = (vd << 1) | D;
        o->n = (vn << 1) | N;
        o->m = (vm << 1) | M;
        o->bank = 8;
    }
    return 1;
}

__attribute__((no_stack_protector)) static uint32_t bank_step(uint32_t reg, uint32_t stride, uint32_t bank) {
    return (reg & ~(bank - 1u)) | ((reg + stride) & (bank - 1u));
}

// How often a vector instruction is carried out with these bits: once when its destination is
// in a scalar bank, else the vector length. 0: the combination is one the console's CPU does
// not define.
__attribute__((no_stack_protector)) static uint32_t vector_rounds(const struct VectorOperands* o, uint32_t length,
                                                             uint32_t stride) {
    if (length * stride > o->bank) {
        return 0;
    }
    return o->d < o->bank ? 1u : length;
}

__attribute__((no_stack_protector)) static uint32_t with_operands(uint32_t word, const struct VectorOperands* o,
                                                             int three) {
    if (word & 0x100u) {
        word = (word & ~0x0000F00Fu) | (o->d << 12) | o->m;
        if (three) {
            word = (word & ~0x000F0000u) | (o->n << 16);
        }
    } else {
        word = (word & ~0x0040F02Fu) | ((o->d >> 1) << 12) | ((o->d & 1u) << 22) | (o->m >> 1) |
               ((o->m & 1u) << 5);
        if (three) {
            word = (word & ~0x000F0080u) | ((o->n >> 1) << 16) | ((o->n & 1u) << 7);
        }
    }
    return word;
}

// Whether the word at `address` is the branch a patched write of the status register left
// there, one that is taken every time it is met (its trampoline is returned)
__attribute__((no_stack_protector)) static const uint32_t* fpscr_site_trampoline(uint32_t address, uint32_t word) {
    if ((word & 0xFF000000u) != 0xEA000000u) {
        return NULL;
    }
    const uint32_t target = address + 8u + (((word & 0x00FFFFFFu) ^ 0x00800000u) - 0x00800000u) * 4u;
    if (target < NATIVE_TRAMPOLINES || target >= NATIVE_TRAMPOLINES + trampolines_used * NATIVE_TRAMPOLINE_BYTES ||
        (target - NATIVE_TRAMPOLINES) % NATIVE_TRAMPOLINE_BYTES != 0) {
        return NULL;
    }
    const uint32_t* const t = (const uint32_t*)target;
    return t[FPSCR_T_MARK] == FPSCR_SITE_MARK && t[6] == address + 4u ? t : NULL;
}

// What the instruction `word` at `address` becomes in a copy, and how many words that takes
// (`words`). Only what is known to mean the same in the copy is taken: instructions that neither
// read nor write the program counter (but for the three forms named above), the console's own
// floating point instructions, branches (checked by the caller to stay inside the region).
// Anything else refuses the region: a call, a return, a system call, an instruction of a later
// CPU.
__attribute__((no_stack_protector)) static enum VectorKind vector_classify(uint32_t address, uint32_t word,
                                                                      uint32_t length, uint32_t stride,
                                                                      uint32_t bits, uint32_t* words) {
    *words = 1;
    if (fpscr_site_trampoline(address, word)) {
        return kEnd;
    }
    const uint32_t rn = (word >> 16) & 15u, rd = (word >> 12) & 15u, rm = word & 15u, rs = (word >> 8) & 15u;
    if ((word >> 28) == 0xFu) {
        // (of the instructions without a condition only the hint that data will be read soon,
        // from a register's address: it changes nothing)
        if ((word & 0xFD70F000u) == 0xF550F000u && rn != 15u &&
            ((word & 0x02000000u) == 0 || ((word & 0x10u) == 0 && rm != 15u))) {
            return kCopy;
        }
        return kRefuse;
    }
    if ((word & 0x0E000E00u) == 0x0C000A00u) {
        // Floating point loads, stores and two-register moves
        if ((word & 0x0FE00000u) == 0x0C400000u) {
            return rn != 15u && rd != 15u ? kCopy : kRefuse;
        }
        if ((word & 0x0FA00000u) == 0x0C000000u) {
            return kRefuse;
        }
        if ((word & 0x0F200000u) == 0x0D000000u && rn == 15u) {
            // vldr from the program counter: a literal beside the code
            if ((word & 0x00100000u) == 0) {
                return kRefuse;
            }
            *words = (word & 0x100u) ? 4 : 3;
            return kLoadFloatLiteral;
        }
        return rn != 15u ? kCopy : kRefuse;
    }
    if ((word & 0x0F000E10u) == 0x0E000A00u) {
        // Floating point arithmetic
        const uint32_t p = (word >> 23) & 1u, qr = (word >> 20) & 3u, s = (word >> 6) & 1u;
        struct VectorOperands o;
        enum VectorKind kind;
        if (!p || (qr == 0 && s == 0)) {
            kind = kVector3; // multiply and accumulate forms, multiply, add, subtract, divide
        } else if (qr == 3u && s == 1u) {
            const uint32_t op = (word >> 16) & 15u, high = (word >> 7) & 1u;
            if (op == 0u || op == 1u) {
                kind = kVector2; // copy, absolute value, negate, square root
            } else if (op == 4u || op == 5u || (op == 7u && high) || op == 8u || op == 12u || op == 13u) {
                return kCopy; // compares and conversions: one element whatever the length
            } else {
                return kRefuse;
            }
        } else {
            return kRefuse;
        }
        if (!vector_operands(word, kind == kVector3, &o)) {
            return kRefuse;
        }
        const uint32_t rounds = vector_rounds(&o, length, stride);
        if (rounds == 0) {
            return kRefuse;
        }
        *words = rounds;
        return kind;
    }
    if ((word & 0x0F000E10u) == 0x0E000A10u) {
        // Moves between a core register and a floating point one, and the status registers
        if ((word & 0x0FFF0FFFu) == 0x0EF10A10u) {
            if (rd == 15u) {
                return kCopy; // (the compare flags)
            }
            *words = 1u + ((bits & 0x00070000u) ? 1u : 0u) + ((bits & 0x00300000u) ? 1u : 0u);
            return kReadStatus;
        }
        if ((word & 0x00C00000u) != 0 || rd == 15u) {
            return kRefuse;
        }
        return kCopy;
    }
    switch ((word >> 25) & 7u) {
    case 0:
    case 1: {
        const uint32_t immediate = (word >> 25) & 1u;
        if (!immediate && (word & 0x90u) == 0x90u) {
            if ((word & 0x60u) == 0) {
                // (multiplies; the exchanges and exclusive loads beside them are not taken)
                return (word & 0x0F000000u) == 0 && rn != 15u && rd != 15u && rs != 15u && rm != 15u ? kCopy
                                                                                                     : kRefuse;
            }
            // (halfword, signed byte and doubleword loads and stores)
            if (rn == 15u || rd >= 14u || ((word & 0x00400000u) == 0 && rm == 15u)) {
                return kRefuse;
            }
            return kCopy;
        }
        if ((word & 0x01900000u) == 0x01000000u) {
            return kRefuse; // (status register moves, exchanging branches, breakpoints and the like)
        }
        if (rd == 15u) {
            return kRefuse;
        }
        if (!immediate && (rm == 15u || ((word & 0x10u) && rs == 15u))) {
            return kRefuse;
        }
        if (rn == 15u) {
            const uint32_t opcode = (word >> 21) & 15u;
            if (immediate && (opcode == 4u || opcode == 2u) && (word & 0x00100000u) == 0) {
                *words = 3;
                return kLoadAddress;
            }
            return kRefuse;
        }
        return kCopy;
    }
    case 2:
    case 3:
        if (((word >> 25) & 1u) && ((word & 0x10u) || rm == 15u)) {
            return kRefuse;
        }
        if (rd == 15u) {
            return kRefuse;
        }
        if (rn == 15u) {
            if ((word & 0x0F7F0000u) == 0x051F0000u) {
                *words = 4;
                return kLoadLiteral;
            }
            return kRefuse;
        }
        return kCopy;
    case 4:
        return rn != 15u && (word & 0x00408000u) == 0 ? kCopy : kRefuse;
    case 5:
        return (word & 0x01000000u) == 0 ? kBranch : kRefuse;
    default:
        return kRefuse;
    }
}

// The copy of one region is written into `code` (with `map`, see VectorRegion) from the kinds
// and starting words the first look through the code found. Returns the words written, 0 when
// a literal could not be read.
__attribute__((no_stack_protector)) static uint32_t vector_write(uint32_t* code, uint16_t* map, uint32_t begin,
                                                            uint32_t count, uint32_t total,
                                                            const uint8_t* kinds, const uint16_t* starts,
                                                            uint32_t bits, uint32_t length, uint32_t stride) {
    uint32_t at = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t address = begin + i * 4u;
        const uint32_t word = *(const uint32_t*)address;
        const uint32_t first = at;
        const uint32_t rd = (word >> 12) & 15u, cond = word & 0xF0000000u;
        switch ((enum VectorKind)kinds[i]) {
        case kVector3:
        case kVector2: {
            const int three = kinds[i] == kVector3;
            struct VectorOperands o;
            vector_operands(word, three, &o);
            const uint32_t rounds = vector_rounds(&o, length, stride);
            const int fixed_m = o.m < o.bank;
            for (uint32_t k = 0; k < rounds; k++) {
                code[at++] = with_operands(word, &o, three);
                o.d = bank_step(o.d, stride, o.bank);
                if (three) {
                    o.n = bank_step(o.n, stride, o.bank);
                }
                if (!fixed_m) {
                    o.m = bank_step(o.m, stride, o.bank);
                }
            }
            break;
        }
        case kBranch: {
            const int32_t to = (int32_t)i + 2 + (int32_t)(((word & 0x00FFFFFFu) ^ 0x00800000u) - 0x00800000u);
            const int32_t target = (uint32_t)to == count ? (int32_t)total : (int32_t)starts[to];
            code[at] = (word & 0xFF000000u) | ((uint32_t)(target - (int32_t)at - 2) & 0x00FFFFFFu);
            at++;
            break;
        }
        case kLoadLiteral: {
            const uint32_t distance = word & 0xFFFu;
            code[at++] = cond | 0x059F0004u | (rd << 12);              // ldr rd, [pc, #4]
            code[at++] = cond | 0x05900000u | (rd << 16) | (rd << 12); // ldr rd, [rd]
            code[at++] = 0xEA000000u;                                   // (over the word)
            code[at++] = (word & 0x00800000u) ? address + 8u + distance : address + 8u - distance;
            break;
        }
        case kLoadAddress: {
            const uint32_t turn = ((word >> 8) & 15u) * 2u, low = word & 0xFFu;
            const uint32_t distance = turn ? (low >> turn) | (low << (32u - turn)) : low;
            code[at++] = cond | 0x059F0000u | (rd << 12); // ldr rd, [pc, #0]
            code[at++] = 0xEA000000u;
            code[at++] = ((word >> 21) & 15u) == 4u ? address + 8u + distance : address + 8u - distance;
            break;
        }
        case kLoadFloatLiteral: {
            const uint32_t distance = (word & 0xFFu) * 4u;
            const uint32_t from = (word & 0x00800000u) ? address + 8u + distance : address + 8u - distance;
            const uint32_t n = (word & 0x100u) ? 2u : 1u;
            uint32_t literal[2] = {0, 0};
            if (!guest_word(from, &literal[0]) || (n == 2u && !guest_word(from + 4u, &literal[1]))) {
                return 0;
            }
            code[at++] = (word & 0xFF70FF00u) | 0x008F0000u; // vldr Fd, [pc, #0]
            code[at++] = 0xEA000000u | (n - 1u);
            code[at++] = literal[0];
            if (n == 2u) {
                code[at++] = literal[1];
            }
            break;
        }
        case kReadStatus:
            code[at++] = word;
            if (bits & 0x00070000u) {
                code[at++] = cond | 0x03800800u | (rd << 16) | (rd << 12) | ((bits >> 16) & 7u); // orr, the length
            }
            if (bits & 0x00300000u) {
                code[at++] = cond | 0x03800600u | (rd << 16) | (rd << 12) | ((bits >> 20) & 3u); // orr, the stride
            }
            break;
        default:
            code[at++] = word;
            break;
        }
        for (uint32_t k = first; k < at; k++) {
            map[k] = (uint16_t)(i | (k == first ? 0x8000u : 0u));
        }
    }
    if (at != total) {
        return 0;
    }
    // The way out: on to the guest's next write of the status register, through its own
    // trampoline, which sees what that one writes.
    code[at] = 0xE51FF004u; // ldr pc, [pc, #-4]
    code[at + 1] = begin + count * 4u;
    map[at] = (uint16_t)(count | 0x8000u);
    map[at + 1] = (uint16_t)count;
    return at + 2u;
}

// From the status register write's routine (native_fpscr_entry, on its own stack; integer only):
// the guest at the trampoline `t` is about to write `value`, which has vector bits. Makes the
// copy of the code behind the write for these bits (once; t[9] and t[10] name it) and returns 1,
// or returns 0 when that code cannot be copied: the guest then leaves for the recompiler.
__attribute__((no_stack_protector)) uint32_t native_vector_build(uint32_t* t, uint32_t value) {
    static uint8_t kinds[kMostRegionInstructions + 1];
    static uint16_t starts[kMostRegionInstructions + 1];
    const uint32_t bits = value & NATIVE_VECTOR_BITS;
    if (t[FPSCR_T_MARK] != FPSCR_SITE_MARK || t[FPSCR_T_REFUSED_BITS] == bits) {
        shared->vector_handed = shared->vector_handed + 1;
        return 0;
    }
    if (t[FPSCR_T_REGION] != 0 && t[FPSCR_T_REGION_BITS] == bits) {
        return 1;
    }
    const uint32_t length = ((bits >> 16) & 7u) + 1u;
    const uint32_t stride_bits = (bits >> 20) & 3u;
    const uint32_t stride = stride_bits == 0 ? 1u : 2u;
    const uint32_t begin = t[6];
    uint32_t count = 0, total = 0;
    int ok = length > 1u && (stride_bits == 0 || stride_bits == 3u) && region_count < kMostRegions;
    // Once over the code for what each instruction becomes and where its copy begins
    while (ok) {
        uint32_t word = 0, words = 0;
        if (count > kMostRegionInstructions - 1 || !guest_word(begin + count * 4u, &word)) {
            ok = 0;
            break;
        }
        const enum VectorKind kind = vector_classify(begin + count * 4u, word, length, stride, bits, &words);
        if (kind == kRefuse) {
            ok = 0;
            break;
        }
        kinds[count] = (uint8_t)kind;
        starts[count] = (uint16_t)total;
        if (kind == kEnd) {
            break;
        }
        total += words;
        count++;
    }
    // (every branch stays inside: to an instruction of the region or to the write that ends it)
    for (uint32_t i = 0; ok && i < count; i++) {
        if (kinds[i] == kBranch) {
            const uint32_t word = *(const uint32_t*)(begin + i * 4u);
            const int32_t to = (int32_t)i + 2 + (int32_t)(((word & 0x00FFFFFFu) ^ 0x00800000u) - 0x00800000u);
            if (to < 0 || to > (int32_t)count) {
                ok = 0;
            }
        }
    }
    const uint32_t all_words = total + 2u;
    const uint32_t bytes = (all_words * 4u + all_words * 2u + 3u) & ~3u;
    uint32_t* const code = (uint32_t*)(NATIVE_REGIONS + regions_used);
    if (ok && regions_used + bytes > NATIVE_REGIONS_END - NATIVE_REGIONS) {
        ok = 0;
    }
    if (ok && vector_write(code, (uint16_t*)(code + all_words), begin, count, total, kinds, starts, bits, length,
                           stride) != all_words) {
        ok = 0;
    }
    if (!ok) {
        t[FPSCR_T_REFUSED_BITS] = bits;
        shared->vector_refused = shared->vector_refused + 1;
        shared->vector_handed = shared->vector_handed + 1;
        return 0;
    }
    raw_call(__ARM_NR_cacheflush, (long)code, (long)(code + all_words), 0, 0, 0, 0);
    struct VectorRegion* const region = &regions[region_count];
    region->guest_begin = begin;
    region->guest_count = count;
    region->bits = bits;
    region->words = all_words;
    region->code = code;
    region->map = (uint16_t*)(code + all_words);
    region_count++;
    regions_used += bytes;
    t[FPSCR_T_REGION] = (uint32_t)code;
    t[FPSCR_T_REGION_BITS] = bits;
    shared->vector_regions = shared->vector_regions + 1;
    return 1;
}

// Whether a condition field holds for a status register (ARM state)
__attribute__((no_stack_protector)) static int condition_holds(uint32_t cond, uint32_t cpsr) {
    const int n = (cpsr >> 31) & 1, z = (cpsr >> 30) & 1, c = (cpsr >> 29) & 1, v = (cpsr >> 28) & 1;
    int holds;
    switch (cond >> 1) {
    case 0:
        holds = z;
        break;
    case 1:
        holds = c;
        break;
    case 2:
        holds = n;
        break;
    case 3:
        holds = v;
        break;
    case 4:
        holds = c && !z;
        break;
    case 5:
        holds = n == v;
        break;
    case 6:
        holds = !z && n == v;
        break;
    default:
        return 1;
    }
    return (cond & 1) ? !holds : holds;
}

__attribute__((no_stack_protector)) static void on_signal(int sig, siginfo_t* info, void* raw) {
    ucontext_t* const uc = raw;
    uint32_t pc = uc->uc_mcontext.arm_pc;
    if (sig == SIGUSR1 && (!in_guest || pc >= NATIVE_GUEST_END)) {
        // The stop request met this program's own code: the guest is not running (any
        // more, or not yet: the emulator asks again). Nothing is touched.
        shared->stops_let_go = shared->stops_let_go + 1;
        return;
    }
    // The guest's short vector code runs from a rewritten copy (native_vector_build). A stop in
    // one is told as the guest instruction the copy's word belongs to, with the vector bits the
    // copy stands for in the status register: the recompiler goes on from there. An instruction
    // whose copy is several words is done again from its start (each is made so that it can
    // be); a stop request that falls inside one waits for the emulator's next.
    uint32_t region_bits = 0;
    if (in_guest && pc >= NATIVE_REGIONS && pc < NATIVE_REGIONS_END) {
        const struct VectorRegion* const region = region_at(pc);
        if (region != NULL) {
            const uint16_t place = region->map[(pc - (uint32_t)region->code) >> 2];
            if (sig == SIGUSR1 && (place & 0x8000u) == 0) {
                shared->stops_let_go = shared->stops_let_go + 1;
                return;
            }
            pc = region->guest_begin + (place & 0x7FFFu) * 4u;
            uc->uc_mcontext.arm_pc = pc;
            region_bits = region->bits;
        }
    } else if (in_guest && sig == SIGUSR1 && pc >= NATIVE_TRAMPOLINES && pc < NATIVE_TRAMPOLINES_END) {
        // (on the way from a status register write's trampoline into its copy, the write done:
        // neither in front of the write nor behind it; two instructions, then the copy)
        const uint32_t at = (pc - NATIVE_TRAMPOLINES) % NATIVE_TRAMPOLINE_BYTES;
        const uint32_t* const t = (const uint32_t*)(pc - at);
        if (t[FPSCR_T_MARK] == FPSCR_SITE_MARK && at >= FPSCR_T_INTO_REGION * 4u) {
            shared->stops_let_go = shared->stops_let_go + 1;
            return;
        }
    }
    if (sig == SIGTRAP && in_guest && pc < NATIVE_GUEST_END && (uc->uc_mcontext.arm_cpsr & 0x20) == 0) {
        // A breakpoint instruction with a condition (programs for the console's CPU use one
        // as a check that should never fire: cmp, then bkpt if higher). The console's CPU
        // skips it while the condition does not hold; this one takes the breakpoint whatever
        // the condition. Skipped here the same way, without leaving the guest.
        const uint32_t word = *(const uint32_t*)pc;
        if ((word & 0x0FF000F0u) == 0x01200070u && (word >> 28) != 0xE &&
            !condition_holds(word >> 28, uc->uc_mcontext.arm_cpsr)) {
            uc->uc_mcontext.arm_pc = pc + 4;
            shared->trap_skips = shared->trap_skips + 1;
            if (pc >= NATIVE_REGIONS_END) {
                patch_breakpoint(pc, word);
            }
            return;
        }
    }
    if (!in_guest || pc >= NATIVE_GUEST_END) {
        shared->stop = NATIVE_STOP_BROKEN;
        shared->stop_value = (uint32_t)sig | (pc & 0xFFFFFF00u);
        set_done(asked_now());
        raw_call(SYS_futex, (long)&shared->done, FUTEX_WAKE, 1, 0, 0, 0);
        raw_call(SYS_exit_group, 3, 0, 0, 0, 0, 0);
    }
    in_guest = 0;
    shared->signal_stops = shared->signal_stops + 1;
    if (pc >= NATIVE_TRAMPOLINES && pc < NATIVE_TRAMPOLINES_END) {
        // Inside a trampoline, on the way to a call: the guest is put back in front of its
        // call instruction, with its lr again if that was put aside already.
        const uint32_t at = (pc - NATIVE_TRAMPOLINES) % NATIVE_TRAMPOLINE_BYTES;
        const uint32_t* const t = (const uint32_t*)(pc - at);
        if (at >= 4) {
            uc->uc_mcontext.arm_lr = t[5];
        }
        if (at >= 12) {
            // (only the trampolines whose calls are answered in here run their fourth and
            // fifth words, on the way back: the call is done and its answer is in the
            // registers, so the guest goes on behind it; made again, a mutex would be taken
            // twice, or a call made with the answer in place of its arguments)
            pc = t[6];
        } else {
            pc = t[6] - 4;
        }
        uc->uc_mcontext.arm_pc = pc;
        if (sig == SIGSEGV || sig == SIGBUS) {
            sig = SIGUSR2; // (the recompiler makes this call: see NATIVE_STOP_OTHER)
        }
    }
    struct NativeContext* const ctx = &shared->context;
    const unsigned long* const regs = &uc->uc_mcontext.arm_r0;
    for (int i = 0; i < 16; i++) {
        ctx->r[i] = regs[i];
    }
    const uint32_t cpsr = uc->uc_mcontext.arm_cpsr;
    ctx->cpsr = cpsr;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 2" : "=r"(ctx->thread_rw));
    const struct vfp_frame* const vfp = (const struct vfp_frame*)uc->uc_regspace;
    if (vfp->magic == VFP_FRAME_MAGIC) {
        for (int i = 0; i < 16; i++) {
            ctx->d[i] = vfp->d[i];
        }
        ctx->fpscr = vfp->fpscr;
    }
    ctx->fpscr |= region_bits;
    switch (sig) {
    case SIGSYS: {
        // The call's number is in the instruction behind which the guest goes on.
        const int thumb = (cpsr & 0x20) != 0;
        shared->stop = NATIVE_STOP_SVC;
        if (thumb) {
            shared->stop_value = *(const uint16_t*)(pc - 2) & 0xFFu;
        } else {
            const uint32_t word = *(const uint32_t*)(pc - 4);
            shared->stop_value = word & 0x00FFFFFFu;
            patch_site(pc - 4, word);
        }
        break;
    }
    case SIGSEGV:
    case SIGBUS:
        shared->stop = NATIVE_STOP_FAULT;
        shared->stop_value = (uint32_t)(uintptr_t)info->si_addr;
        break;
    case SIGUSR1:
        shared->stop = NATIVE_STOP_PREEMPT;
        shared->stop_value = 0;
        break;
    default:
        shared->stop = NATIVE_STOP_OTHER;
        shared->stop_value = (uint32_t)sig;
        break;
    }
    // Back into the loop: the handler returns into native_leave on the host stack.
    uc->uc_mcontext.arm_pc = (unsigned long)&native_leave;
    uc->uc_mcontext.arm_sp = host_sp;
    uc->uc_mcontext.arm_cpsr = (cpsr & ~0x0700FC20u) | 0x10u; // ARM state, no IT bits
}

static int install_filter(void) {
    // Only code of this program (above the guest's addresses) makes system calls.
    struct sock_filter filter[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, instruction_pointer)),
        BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, NATIVE_GUEST_END, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP),
    };
    struct sock_fprog prog = {sizeof(filter) / sizeof(filter[0]), filter};
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    return syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &prog);
}

__attribute__((no_stack_protector)) static void map_nothing(uint32_t first_page, uint32_t count) {
    raw_call(SYS_mmap2, (long)(first_page << 12), (long)(count << 12), PROT_NONE,
             MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
}

__attribute__((no_stack_protector)) static void forget_sites(void) {
    // Their instructions are other words now (the emulator's doing): the CPU's copy goes too,
    // before the trampolines are given out again.
    for (uint32_t i = 0; i < shared->site_count; i++) {
        const uint32_t site = shared->sites[i].address;
        if (page_state[site >> 12] != 0) {
            raw_call(__ARM_NR_cacheflush, (long)site, (long)(site + 4), 0, 0, 0, 0);
        }
    }
    drop_regions();
    shared->site_count = 0;
    trampolines_used = 0;
}

__attribute__((no_stack_protector)) static void flush_code(void) {
    uint32_t address = shared->runs[0].first_page;
    uint32_t end = address + shared->runs[0].count;
    if (end > NATIVE_GUEST_END || end < address) {
        end = NATIVE_GUEST_END;
    }
    // (a rewritten copy of short vector code holds the code's instructions and the literals
    // beside it, up to a kilobyte away: a change near one drops them all, to be made again)
    for (uint32_t i = 0; i < region_count; i++) {
        const uint32_t from = regions[i].guest_begin - 1024u;
        const uint32_t to = regions[i].guest_begin + regions[i].guest_count * 4u + 1024u + 8u;
        if (address < to && end > from) {
            drop_regions();
            break;
        }
    }
    // (page by page: the call stops at a page that is not there)
    while (address < end) {
        const uint32_t page_end = (address | 0xFFFu) + 1;
        const uint32_t until = page_end < end ? page_end : end;
        if (page_state[address >> 12] != 0) {
            raw_call(__ARM_NR_cacheflush, (long)address, (long)until, 0, 0, 0, 0);
        }
        address = until;
    }
}

__attribute__((no_stack_protector)) static void apply_runs(void) {
    const uint32_t lowest = NATIVE_REGIONS_END >> 12; // (below: the trampolines and the vector copies)
    for (uint32_t i = 0; i < shared->run_count && i < NATIVE_MOST_RUNS; i++) {
        struct NativeRun run = shared->runs[i];
        if (run.first_page == 0 && run.count == (NATIVE_GUEST_END >> 12) && run.state == 0) {
            // The whole view is given up (another page table's follows): the patched sites
            // were that memory's.
            forget_sites();
        }
        if (run.first_page < lowest) {
            const uint32_t skip = lowest - run.first_page;
            if (run.count <= skip) {
                continue;
            }
            run.count -= skip;
            run.first_page = lowest;
            if (run.state != 0) {
                run.state += skip << 2;
            }
        }
        const uint64_t end = ((uint64_t)run.first_page + run.count) << 12;
        if (run.count == 0 || end > NATIVE_GUEST_END) {
            continue;
        }
        for (uint32_t k = 0; k < run.count; k++) {
            page_state[run.first_page + k] = run.state == 0 ? 0 : run.state + (k << 2);
        }
        if (run.state == 0) {
            map_nothing(run.first_page, run.count);
            continue;
        }
        // What the guest may read it may run (the emulator's view keeps no bit for it).
        const long prot = (long)(run.state & 3u) | ((run.state & 1u) ? PROT_EXEC : 0);
        const long page = (long)((run.state >> 2) - 1);
        const unsigned long got = (unsigned long)raw_call(SYS_mmap2, (long)(run.first_page << 12), (long)(run.count << 12),
                                                          prot, MAP_FIXED | MAP_SHARED, guest_memory_fd, page);
        if (got >= 0xFFFFF000ul) {
            map_nothing(run.first_page, run.count);
            for (uint32_t k = 0; k < run.count; k++) {
                page_state[run.first_page + k] = 0;
            }
        }
    }
}

// The host CPU's count of instructions this thread ran in user mode: the measure of what the
// guest did in a stretch that does not grow when the helper is kept off the CPU. 0 where the
// kernel gives no counter.
static uint64_t work_now(void) {
    static int counter = -2;
    if (counter == -2) {
        struct perf_event_attr attr;
        memset(&attr, 0, sizeof(attr));
        attr.type = PERF_TYPE_HARDWARE;
        attr.size = sizeof(attr);
        attr.config = PERF_COUNT_HW_INSTRUCTIONS;
        attr.exclude_kernel = 1;
        attr.exclude_hv = 1;
        counter = (int)raw_call(SYS_perf_event_open, (long)&attr, 0, -1, -1, 0, 0);
    }
    if (counter < 0) {
        return 0;
    }
    uint64_t value = 0;
    if (raw_call(SYS_read, counter, (long)&value, 8, 0, 0, 0) != 8) {
        return 0;
    }
    return value + 1;
}

// A counter of the user mode instructions this thread runs that signals (SIGUSR1, the stop
// request) when it passes the limit it was armed with: the stretch then ends where the
// emulated clock's next event is, not where a time budget guessed it would be. -1 where the
// kernel gives no such counter.
static int limit_counter = -2;

static int open_limit_counter(void) {
    struct perf_event_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.type = PERF_TYPE_HARDWARE;
    attr.size = sizeof(attr);
    attr.config = PERF_COUNT_HW_INSTRUCTIONS;
    attr.exclude_kernel = 1;
    attr.exclude_hv = 1;
    attr.disabled = 1;
    attr.sample_period = 1u << 30;
    attr.wakeup_events = 1;
    const int fd = (int)raw_call(SYS_perf_event_open, (long)&attr, 0, -1, -1, 0, 0);
    if (fd < 0) {
        return -1;
    }
    struct {
        int type;
        int pid;
    } owner = {0 /* F_OWNER_TID */, (int)raw_call(SYS_gettid, 0, 0, 0, 0, 0, 0)};
    if (raw_call(SYS_fcntl64, fd, F_SETFL, O_ASYNC, 0, 0, 0) < 0 ||
        raw_call(SYS_fcntl64, fd, 10 /* F_SETSIG */, SIGUSR1, 0, 0, 0) < 0 ||
        raw_call(SYS_fcntl64, fd, 15 /* F_SETOWN_EX */, (long)&owner, 0, 0, 0) < 0) {
        raw_call(SYS_close, fd, 0, 0, 0, 0, 0);
        return -1;
    }
    return fd;
}

// Arms the counter for `limit` instructions (enabled until it overflows once); 0 if it can not.
static int arm_limit(uint32_t limit) {
    if (limit_counter == -2) {
        limit_counter = open_limit_counter();
    }
    if (limit_counter < 0) {
        return 0;
    }
    uint64_t period = limit;
    raw_call(SYS_ioctl, limit_counter, PERF_EVENT_IOC_PERIOD, (long)&period, 0, 0, 0);
    raw_call(SYS_ioctl, limit_counter, PERF_EVENT_IOC_RESET, 0, 0, 0, 0);
    raw_call(SYS_ioctl, limit_counter, PERF_EVENT_IOC_REFRESH, 1, 0, 0, 0);
    return 1;
}

// Stops the counter and returns what it counted since it was armed. (It has to be stopped:
// left running, it counted the helper's own looking for the next command and overflowed in
// there after nearly every stretch, a signal each time: Luigi's Mansion: Dark Moon fell from
// 51.6 to 39.4 frames a second with the helper looking instead of sleeping.)
static uint32_t disarm_limit(void) {
    raw_call(SYS_ioctl, limit_counter, PERF_EVENT_IOC_DISABLE, 0, 0, 0, 0);
    uint64_t value = 0;
    if (raw_call(SYS_read, limit_counter, (long)&value, 8, 0, 0, 0) != 8) {
        return 0;
    }
    return value > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)value;
}

__attribute__((no_stack_protector)) static void run_guest(void) {
    // The words the guest is entered from: the shared context with the Thumb bit moved into
    // the address.
    static struct NativeContext entry;
    const struct NativeContext* const from = &shared->context;
    for (int i = 0; i < 16; i++) {
        entry.r[i] = from->r[i];
        entry.d[i] = from->d[i];
    }
    entry.cpsr = from->cpsr;
    entry.fpscr = from->fpscr;
    entry.thread_rw = from->thread_rw;
    if (entry.cpsr & 0x20) {
        entry.r[15] |= 1;
    }
    if (from->thread_ro != thread_register_now) {
        thread_register_now = from->thread_ro;
        raw_call(__ARM_NR_set_tls, (long)thread_register_now, 0, 0, 0, 0, 0);
    }
    if (from->fpscr & NATIVE_VECTOR_BITS) {
        // Entered with a vector length set: not this CPU's to run (the emulator keeps such a
        // thread in the recompiler; this is the guard behind that).
        shared->stop = NATIVE_STOP_VECTOR;
        shared->stop_value = from->r[15];
        shared->clock_given = shared->clock_base;
        shared->clock_answers = 0;
        shared->clock_slept = 0;
        shared->sleeps_answered = 0;
        shared->vector_handed = shared->vector_handed + 1;
        return;
    }
    shared->stop = NATIVE_STOP_NONE;
    clock_vars.base = shared->clock_base;
    clock_vars.given = shared->clock_base;
    clock_vars.mul = shared->clock_mul;
    clock_vars.answers = 0;
    clock_vars.limit = shared->clock_limit;
    clock_vars.slept = 0;
    shared->sleeps_answered = 0;
    clock_vars.counter_start = host_counter();
    in_guest = 1;
    native_enter(&entry, &host_sp);
    shared->clock_given = clock_vars.given;
    shared->clock_answers = clock_vars.answers;
    shared->clock_slept = clock_vars.slept;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        return 2;
    }
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    const int shared_fd = atoi(argv[1]);
    guest_memory_fd = atoi(argv[2]);
    shared = mmap(NULL, NATIVE_SHARED_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, shared_fd, 0);
    if (shared == MAP_FAILED || shared->magic != NATIVE_SHARED_MAGIC) {
        return 2;
    }
    thread_register_now = read_thread_register();
    {
        uint32_t hz;
        __asm__ volatile("mrc p15, 0, %0, c14, c0, 0" : "=r"(hz));
        shared->counter_hz = hz;
    }
    // The trampolines of patched system call sites
    // (and behind them the rewritten copies of short vector code)
    if (mmap((void*)NATIVE_TRAMPOLINES, NATIVE_REGIONS_END - NATIVE_TRAMPOLINES,
             PROT_READ | PROT_WRITE | PROT_EXEC, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED) {
        return 5;
    }

    static char signal_stack[65536];
    stack_t ss = {.ss_sp = signal_stack, .ss_size = sizeof(signal_stack)};
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigfillset(&sa.sa_mask);
    static const int signals[] = {SIGSYS, SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE, SIGUSR1};
    // (SIGUSR2 is only a name inside the handler: see there)
    for (unsigned i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) {
        sigaction(signals[i], &sa, NULL);
    }
    if (install_filter() != 0) {
        return 4;
    }
    shared->helper_pid = (uint32_t)getpid();
    shared->helper_tid = (uint32_t)syscall(SYS_gettid);

    uint32_t seen = shared->done;
    // How long the emulator usually takes to answer, by what stopped the guest last (a system
    // call by its number, a fault, anything else): looks counted until the next command, kept
    // as a running mean. An answer that usually comes within the looking is looked for a
    // little longer than it usually takes; one that usually comes later (a GPU command list
    // the emulator works through, a wait that switches threads) is slept for at once instead
    // of keeping a core busy for nothing (the Pokemon demo on the RG DS: a sixth of all CPU
    // time went to the two sides looking for each other on a four core console).
    enum { kLookLimit = 20000, kShortLook = 256, kKinds = 258 };
    static uint32_t usual[kKinds];
    unsigned kind = kKinds - 1;
    for (;;) {
        // Wait for the next command: a while by looking, then asleep.
        unsigned looks = 0;
        unsigned limit = kLookLimit;
        if (shared->wait_adapt) {
            const uint32_t u = usual[kind];
            limit = u >= kLookLimit ? kShortLook
                                    : (2 * u + kShortLook < kLookLimit ? 2 * u + kShortLook : kLookLimit);
        }
        int slept_here = 0;
        while (asked_now() == seen) {
            if (++looks > limit) {
                slept_here = 1;
                // (each side writes its word and then reads the other's: without the barrier
                // both can read what was there before and this side sleeps for good)
                shared->helper_sleeps = 1;
                __sync_synchronize();
                if (asked_now() == seen) {
                    raw_call(SYS_futex, (long)&shared->asked, FUTEX_WAIT, (long)seen, 0, 0, 0);
                }
                shared->helper_sleeps = 0;
                looks = 0;
            }
        }
        seen = asked_now();
        if (shared->wait_adapt) {
            // (a sleep counts as an answer twice as long as the looking was: the limit then
            // grows back to an answer's usual time step by step. Counted as far past any
            // looking, one late answer set the shortest look for good, and every answer of a
            // few microseconds after it was slept for and woken from: Luigi's Mansion: Dark
            // Moon on the RP Duo Lite, 18.8 us a short stretch end to end, 9-12 us looking.)
            const uint32_t took = slept_here ? (2 * limit < 2 * kLookLimit ? 2 * limit : 2 * kLookLimit) : looks;
            usual[kind] = (3 * usual[kind] + took) / 4;
        }
        switch (shared->command) {
        case NATIVE_CMD_RUN:
            if (shared->work_limit != 0 && arm_limit(shared->work_limit)) {
                run_guest();
                shared->work_count = disarm_limit();
            } else if (shared->count_work) {
                const uint64_t before = work_now();
                run_guest();
                const uint64_t after = work_now();
                shared->work_count = before != 0 && after > before ? (uint32_t)(after - before) : 0;
            } else {
                run_guest();
            }
            kind = shared->stop == NATIVE_STOP_SVC ? (shared->stop_value & 0xFFu)
                   : shared->stop == NATIVE_STOP_FAULT ? 256u
                                                       : 257u;
            break;
        case NATIVE_CMD_MAP:
            apply_runs();
            break;
        case NATIVE_CMD_FORGET_SITES:
            forget_sites();
            break;
        case NATIVE_CMD_FLUSH_CODE:
            flush_code();
            break;
        case NATIVE_CMD_SCAN_CODE:
            scan_code();
            break;
        case NATIVE_CMD_EXIT:
            set_done(seen);
            raw_call(SYS_exit_group, 0, 0, 0, 0, 0, 0);
            break;
        default:
            break;
        }
        set_done(seen);
        if (shared->emulator_sleeps) {
            raw_call(SYS_futex, (long)&shared->done, FUTEX_WAKE, 1, 0, 0, 0);
        }
    }
}
