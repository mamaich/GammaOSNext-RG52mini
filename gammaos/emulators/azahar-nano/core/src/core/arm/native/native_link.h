// GammaOS: native execution of the guest's ARM code (see native_shared.h). The emulator's end:
// starts the helper process, keeps its view of the guest's memory in step with one page
// table's, and runs the guest in it.

#pragma once

#include <array>
#include <memory>
#include <vector>

#include "common/common_types.h"
#include "core/arm/native/native_shared.h"

namespace Memory {
struct PageTable;
class MemorySystem;
} // namespace Memory

namespace Core::Native {

/// Asked for (sys.gammaos.azahar_nano.nce=1) and the helper is up. The first call starts it.
bool Ready();

/// Whether native execution is asked for (the same switches Ready reads), without starting the
/// helper: for work that only the recompiler needs, which can be left out when the guest runs
/// natively.
bool Asked();

/// The helper's view is this page table's and up to date. False for any page table but the
/// one the view was made for (the first that asked, the application's; when that one is gone,
/// after a save state load for one, the next that asks), which then runs recompiled.
bool Bind(Memory::MemorySystem& memory, const std::shared_ptr<Memory::PageTable>& page_table);

struct Stop {
    u32 reason = NATIVE_STOP_BROKEN;
    u32 value = 0;
    /// Host time the guest ran for
    u64 nanoseconds = 0;
    /// Instructions the guest ran, as the host CPU counted them (0: not counted)
    u32 instructions = 0;
};

/// Before a stretch's Bind and Run: from here on a change of the view made by another thread
/// (the GPU worker, for the pages the rasterizer caches) stops the guest and waits for it, so
/// no guest code runs on a view that lacks the change. Run ends it; EndStretch does where
/// Run is not reached.
void BeginStretch();
void EndStretch();

/// Called by whoever changed the bound view, after the change is noted: returns at once on
/// the emulation thread, elsewhere once no stretch that began before the note is running.
void ViewChanged();

/// The registers the guest is entered with and comes back with
NativeContext& Context();

/// Runs the guest from Context() until it stops by itself or `budget_ns` is over; `count`: the
/// helper counts the instructions the stretch runs (Stop::instructions).
Stop Run(u64 budget_ns, u32 work_limit = 0, bool count = false);

/// How stretches are to be counted (sys.gammaos.azahar_nano.nce_count): 0 never, 1 every one,
/// 2 (default) the ones that are likely long (see the native run loop).
int CountMode();

/// For the next Run: the emulated clock as the stretch begins and the host time a tick of it
/// takes. A clock read the helper answers in the stretch counts from these.
void SetClock(u64 base_ticks, double ns_per_tick, u64 limit_ticks = ~0ull);

/// After a Run: the latest emulated clock the helper gave out in the stretch (the base when it
/// gave none). The stretch is to be charged at least up to it.
u64 ClockGiven();
/// Stop requests that met the helper's own code and were dropped there, counted since it started
u32 StopsLetGo();
/// Before a stretch: whether the thread that runs is the only one of its core that could run
/// (a sleep inside the clock's bound is then answered in the helper); on unless
/// sys.gammaos.azahar_nano.nce_sleep=0, and only with the clock's bound
void SetSleepAlone(bool alone);
/// After a stretch: emulated ticks of the sleeps the helper answered in it
u64 ClockSlept();
/// After a stretch: the emulated cycles of the system calls answered between two runs of the
/// guest (in-process), as the emulator charges the same calls; cleared by the call
u64 TakeAnsweredTicks();

/// From any thread (the GPU worker, when it has an interrupt for the guest): the stretch that
/// is open, if any, is asked to stop, and the run of stretches for the current slice ends at
/// TakeNudge, so the core's loop hands the interrupt over without waiting out the slice.
void Nudge();

/// On the emulation thread, between stretches: whether a Nudge came since the last look.
bool TakeNudge();

/// The mutexes the helper may take and release without a stop (sys.gammaos.azahar_nano.
/// nce_mutex=0: none). The system calls the emulator serves note the handles the game uses
/// (NoteMutex) and mark the table stale (any of them may change a mutex); before a stretch the
/// native run loop publishes it again when stale (MutexHandles, PublishMutexes) and names the
/// thread that runs; after it, the helper's takes and releases are done on the kernel's
/// mutexes in order (MutexesDone, ClearMutexesDone).
struct MutexState {
    u32 handle;
    u32 lock_count;
    u32 owner;
    bool waiters;
};
bool MutexOn();
void NoteMutex(u32 process_id, u32 handle);
void MarkMutexesStale();
bool MutexesStale();
const std::vector<u32>& MutexHandles(u32 process_id);
void PublishMutexes(const std::vector<MutexState>& mutexes);
/// Events the helper may clear and, when nobody would notice, signal itself (with the mutexes'
/// list of what it did): on unless sys.gammaos.azahar_nano.nce_events=0, with the mutexes.
struct EventState {
    u32 handle;
    bool busy;      ///< a signal must go to the emulator (waiters, an HLE listener, a pulse event)
    bool signaled;  ///< a take may be answered in the helper (only with nce_wait_events)
    bool one_shot;  ///< a take clears it
};
/// Whether a WaitSynchronization1 on a signalled event may be answered in the helper
/// (sys.gammaos.azahar_nano.nce_wait_events=1)
bool WaitEventsOn();
bool EventsOn();
void NoteEvent(u32 process_id, u32 handle);
const std::vector<u32>& EventHandles(u32 process_id);
void PublishEvents(const std::vector<EventState>& events);
/// Address arbiters the helper may answer a signal of that wakes nobody (ArbitrateAddress with
/// type 0 on an address no thread waits on): on unless sys.gammaos.azahar_nano.nce_arbitrate=0,
/// with the mutexes. `waits`: every address a thread waits on under any of `handles` (more than
/// the helper's table holds: nothing is answered in that stretch)
bool ArbitrateOn();
void NoteArbiter(u32 process_id, u32 handle);
const std::vector<u32>& ArbiterHandles(u32 process_id);
void PublishArbiters(const std::vector<u32>& handles, const std::vector<u32>& waits);
void SetMutexThread(u32 thread_id);
u32 MutexesDoneCount();
void MutexDone(u32 index, u32& call, u32& handle);
void ClearMutexesDone();

/// A word of the guest's code as the program has it: where the helper patched a system call
/// site, the instruction that was there.
u32 CodeWord(u32 address, u32 word);

/// Gives every patched site its instruction back (before the guest's memory is written to a
/// save state). The helper patches them again as they trap.
void GiveCodeBack(Memory::MemorySystem& memory);

/// The guest's code in [address, address + bytes) changed
void CodeChanged(u32 address, u32 bytes);

/// The program's code is [address, address + bytes) (its text segment), called once the view is
/// bound and before the guest runs: the helper finds every write of the floating point status
/// register in it and gives it a trampoline (see NATIVE_VECTOR_BITS), now when the code or the
/// view is new, and again whenever the patched sites were given back (a save state) or
/// forgotten. sys.gammaos.azahar_nano.nce_vector=0: not done (the guest's short vector code then
/// computes one element, as before; for comparisons only).
void WatchCode(u32 address, u32 bytes);

/// For the log: runs, by what stopped them
struct Counts {
    u64 runs = 0, calls = 0, faults = 0, preempts = 0, others = 0, nanoseconds = 0, map_commands = 0,
        pages_sent = 0, vectors = 0;
};
Counts TakeCounts();

} // namespace Core::Native
