// GammaOS: native execution of the guest's ARM code on hosts whose CPU runs AArch32.
// What the emulator (64-bit) and its helper process (32-bit ARM) share: one block of memory,
// laid out the same for both.

#pragma once

#include <stdint.h>

/// (the number counts the layouts of this block: a helper of another one does not start)
#define NATIVE_SHARED_MAGIC 0x354E5A41u /* "AZN5" */
#define NATIVE_SHARED_BYTES 65536u
/// Guest addresses from here on are never mapped in the helper: its own code, stacks and this
/// block live above.
#define NATIVE_GUEST_END 0x40000000u

/// Where the helper keeps the trampolines of patched system call sites: guest addresses no
/// program of the console's has anything at, within a branch's reach of its code.
#define NATIVE_TRAMPOLINES 0x00010000u
#define NATIVE_TRAMPOLINES_END 0x00090000u
#define NATIVE_TRAMPOLINE_BYTES 128u
/// Behind the trampolines, up to where the console's programs begin: the helper's own copies of
/// the guest's short vector code, rewritten for a host CPU that has no short vectors (see
/// NATIVE_VECTOR_BITS)
#define NATIVE_REGIONS NATIVE_TRAMPOLINES_END
#define NATIVE_REGIONS_END 0x00100000u

/// The vector length (bits 16-18) and stride (bits 20-21) of the floating point status and
/// control register. The console's CPU repeats an arithmetic instruction over a row of registers
/// while they are set ("short vectors"); a 64-bit host CPU running 32-bit code ignores them and
/// computes the first element only. The guest never runs as it is with any of them set: the
/// helper catches every write of the register (the instructions are found ahead and replaced by
/// a branch, like a system call's) and either runs its own rewritten copy of the code that
/// follows, each vector instruction spelled out element by element, or hands the guest to the
/// recompiler, which knows short vectors, until the bits are clear again.
#define NATIVE_VECTOR_BITS 0x00370000u

enum NativeCommand {
    NATIVE_CMD_NONE = 0,
    /// Run the guest from `context` until something stops it
    NATIVE_CMD_RUN = 1,
    /// Apply `runs` to the helper's view of the guest's memory
    NATIVE_CMD_MAP = 2,
    NATIVE_CMD_EXIT = 3,
    /// The patched sites have been given their own words back by the emulator: forget them
    NATIVE_CMD_FORGET_SITES = 4,
    /// The guest's code in runs[0] (first_page: address, count: bytes) was written from
    /// outside the helper: the host CPU must not run what it remembers of it
    NATIVE_CMD_FLUSH_CODE = 5,
    /// The guest's program code is in runs[0] (first_page: address, count: bytes): every write
    /// of the floating point status register in it gets its trampoline (see NATIVE_VECTOR_BITS)
    NATIVE_CMD_SCAN_CODE = 6,
};

enum NativeStop {
    NATIVE_STOP_NONE = 0,
    /// A system call of the guest's; `stop_value` is its number, the context goes on behind it
    NATIVE_STOP_SVC = 1,
    /// An access the view does not allow; `stop_value` is the address
    NATIVE_STOP_FAULT = 2,
    /// The emulator asked for the guest to be stopped
    NATIVE_STOP_PREEMPT = 3,
    /// An instruction the host does not run (`stop_value`: the signal)
    NATIVE_STOP_OTHER = 4,
    /// The helper itself failed
    NATIVE_STOP_BROKEN = 5,
    /// The guest is about to compute with short vectors (or was entered with them set) in code
    /// the helper has no rewritten copy of: the recompiler runs it (`stop_value`: the address)
    NATIVE_STOP_VECTOR = 6,
};

struct NativeContext {
    uint32_t r[16];
    uint32_t cpsr;
    uint32_t fpscr;
    /// The read-only thread register (CP15 c13, c0, 3)
    uint32_t thread_ro;
    /// The thread register the program may write (CP15 c13, c0, 2)
    uint32_t thread_rw;
    uint64_t d[16];
};

/// Pages [first_page, first_page + count): `state` as FastmemView keeps it for the first of
/// them (0 nothing; else protection in bits 0-1 and the page of the memory file + 1 above),
/// the file pages of the others following on.
struct NativeRun {
    uint32_t first_page;
    uint32_t count;
    uint32_t state;
};

#define NATIVE_MOST_RUNS 600u

/// A system call instruction of the guest's (ARM state) that the helper replaced by a branch
/// to a trampoline, so the call no longer traps. Whoever reads the guest's code for another
/// purpose (the recompiler, a save state) wants `original` where memory holds `patched`.
struct NativeSite {
    uint32_t address;
    uint32_t original;
    uint32_t patched;
};

#define NATIVE_MOST_SITES 4000u

/// A mutex of the guest's as the emulator's kernel has it (see NativeShared::mutexes)
struct NativeMutex {
    uint32_t handle;
    uint32_t lock_count;
    uint32_t owner;   /* thread id of the holder, 0 for none */
    uint32_t waiters; /* threads waiting for it (0: none) */
};

/// A take (0x24) or release (0x14) the helper did on a mutex
struct NativeMutexDone {
    uint32_t call;
    uint32_t handle;
};

#define NATIVE_MOST_MUTEXES 32u
#define NATIVE_MOST_MUTEX_DONE 512u

/// An event of the guest's the helper may clear (0x19) or signal (0x18) itself: `busy` is set
/// when a signal has to go to the emulator (threads wait on it, an HLE service listens to it,
/// or it is a pulse event); a clear never does
struct NativeEvent {
    uint32_t handle;
    /// bit 0: a signal must go to the emulator; bit 1: signalled now; bit 2: one-shot (a take
    /// clears it). A WaitSynchronization1 (0x24) on a signalled event is answered in the helper
    /// when the emulator sets bit 1 (sys.gammaos.azahar_nano.nce_wait_events)
    uint32_t busy;
};

#define NATIVE_MOST_EVENTS 32u
#define NATIVE_MOST_ARBITERS 8u
#define NATIVE_MOST_ARBITER_WAITS 128u

struct NativeShared {
    uint32_t magic;
    /// Raised by the emulator for every command
    volatile uint32_t asked;
    /// Set to `asked` by the helper when the command is done
    volatile uint32_t done;
    /// Either side sets its own before it sleeps on the other's word (futex)
    volatile uint32_t helper_sleeps;
    volatile uint32_t emulator_sleeps;
    uint32_t command;
    uint32_t stop;
    uint32_t stop_value;
    uint32_t helper_pid;
    uint32_t helper_tid;
    uint32_t run_count;
    /// Instructions the guest ran in the stretch just ended, as the host CPU counts them
    /// (user mode only), if `count_work` asked for it and the kernel allows it; else 0
    uint32_t work_count;
    /// Emulator's own (the helper does not look at them): a stretch of guest code is under
    /// way or about to be, and how many have begun
    volatile uint32_t stretch_open;
    volatile uint32_t stretches;
    struct NativeContext context;
    struct NativeRun runs[NATIVE_MOST_RUNS];
    /// Written by the helper only (count last), read by the emulator
    volatile uint32_t site_count;
    /// Set by the emulator: stretches are to be counted (see work_count)
    uint32_t count_work;
    struct NativeSite sites[NATIVE_MOST_SITES];
    /// Set by the emulator: the helper's wait for the next command looks for a while only as
    /// long as an answer to what stopped the guest usually takes (see the helper's main loop)
    uint32_t wait_adapt;
    /// Set by the emulator, 0 for none: the guest is stopped once it has run this many
    /// instructions (the helper's instruction counter, armed to overflow there, raises the
    /// same stop as the time budget); work_count then holds what it ran
    uint32_t work_limit;
    /// Written by the helper: stops that came by a signal (every stop but a patched call)
    volatile uint32_t signal_stops;
    /// Set by the emulator, 0 for off: a clock read (system call 0x28) at a patched site is
    /// answered in the helper and the guest goes on, without a stop (see clock trampolines in
    /// the helper)
    uint32_t clock_in_helper;
    /// Set by the emulator before a stretch: emulated ticks per tick of the host CPU's virtual
    /// counter, in 16.16 fixed point
    uint32_t clock_mul;
    /// Set by the emulator before a stretch: the emulated clock as the stretch begins
    uint64_t clock_base;
    /// Written by the helper after a stretch: the latest clock it gave out in it (clock_base
    /// when none), and how many reads it answered
    uint64_t clock_given;
    /// Set by the emulator before a stretch: the latest clock a read may be answered (the core's
    /// next event); ~0 for no bound
    uint64_t clock_limit;
    uint32_t clock_answers;
    /// Set by the emulator before a stretch: 1 when the guest thread that runs is the only one
    /// of its core that could run, so a sleep that ends before clock_limit changes nothing but
    /// the clock (a SleepThread at a patched site is then answered in the helper)
    uint32_t sleep_alone;
    /// Written by the helper after a stretch: emulated ticks the sleeps it answered took
    uint64_t clock_slept;
    /// Written by the helper after a stretch: sleeps it answered
    uint32_t sleeps_answered;
    /// Written by the helper as it starts: the host counter's frequency in Hz
    uint32_t counter_hz;
    /// Written by the helper: conditional breakpoints passed over by a signal (their condition
    /// did not hold), and stop requests that met the helper's own code and were let go
    volatile uint32_t trap_skips;
    volatile uint32_t stops_let_go;
    /// Set by the emulator, 0 for off: a conditional breakpoint that traps once becomes a branch
    /// on its condition to a trampoline that holds it, so the guest passes it for nothing
    uint32_t patch_breakpoints;
    /// Mutexes the helper may take and release itself (system calls 0x24 WaitSynchronization1
    /// and 0x14 ReleaseMutex at patched sites), as the emulator's kernel has them: set by the
    /// emulator before a stretch and kept up to date by the helper during it (see the helper's
    /// native_mutex_* routines). `mutex_thread` is the id of the guest thread the stretch runs.
    uint32_t mutex_enabled;
    uint32_t mutex_thread;
    uint32_t mutex_count;
    struct NativeMutex mutexes[NATIVE_MOST_MUTEXES];
    /// Written by the helper: what it did, in order (system call number, handle), for the
    /// emulator to do the same on its kernel objects after the stretch
    uint32_t mutex_done_count;
    struct NativeMutexDone mutex_done[NATIVE_MOST_MUTEX_DONE];
    /// Set by the emulator, 0 for off: event calls (0x18 SignalEvent, 0x19 ClearEvent) at a
    /// call site get the event trampoline when the site is first met (see native_event_*)
    uint32_t event_patch;
    /// Set by the emulator, 0 for off: SleepThread (0x0A) call sites get the sleep trampoline
    /// when the site is first met (see native_sleep_entry)
    uint32_t sleep_patch;
    /// Events as the emulator's kernel has them, set before every stretch; what the helper
    /// does on them goes into mutex_done with the call's number, in order with the mutexes
    uint32_t event_count;
    struct NativeEvent events[NATIVE_MOST_EVENTS];
    /// Written by the helper, for the log (see NATIVE_VECTOR_BITS): writes of the floating point
    /// status register given a trampoline, rewritten copies of short vector code made, times one
    /// was run, times the guest was handed to the emulator instead, and copies that could not
    /// be made
    volatile uint32_t vector_sites;
    volatile uint32_t vector_regions;
    volatile uint32_t vector_entries;
    volatile uint32_t vector_handed;
    volatile uint32_t vector_refused;
    /// Set by the emulator, 0 for off: ArbitrateAddress (0x22) call sites get the arbitration
    /// trampoline when the site is first met (see native_arbitrate_entry)
    uint32_t arbitrate_patch;
    /// Set by the emulator before a stretch: the address arbiters (handles) the helper may answer
    /// a signal of, and every address a thread waits on under any of them. A signal (type 0) of
    /// one of these arbiters on an address not in the list wakes nobody and changes nothing in
    /// the kernel: the helper answers it (r0 = 0) and the guest goes on. No arbiters: nothing is
    /// answered (also so when the thread that runs has a priority of 49 or lower: a signal that
    /// wakes nobody costs such a thread 1614 ticks in the emulator).
    uint32_t arbiter_count;
    uint32_t arbiters[NATIVE_MOST_ARBITERS];
    uint32_t arbiter_wait_count;
    uint32_t arbiter_waits[NATIVE_MOST_ARBITER_WAITS];
    /// Written by the helper: the signals it answered
    volatile uint32_t arbiter_answers;
};
