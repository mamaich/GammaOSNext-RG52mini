// GammaOS: native execution of the guest's ARM code, the emulator's end.

#include <algorithm>
#include <cstdlib>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>
#include <fcntl.h>
#include <linux/futex.h>
#include <signal.h>
#include <sys/mman.h>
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
            syscall(SYS_tgkill, block->helper_pid, block->helper_tid, SIGUSR1);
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
        syscall(SYS_tgkill, block->helper_pid, block->helper_tid, SIGUSR1);
    }
}

bool MutexOn() {
    static const bool on = [] {
        char v[PROP_VALUE_MAX] = {};
        __system_property_get("sys.gammaos.azahar_nano.nce_mutex", v);
        return v[0] != '0';
    }();
    return on && state == State::Up;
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
                                  (events[i].signaled && WaitEventsOn() ? 2u : 0u) |
                                  (events[i].one_shot ? 4u : 0u)};
    }
    shared->event_count = n;
    shared->event_patch = 1;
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
    if (read_clock) {
        if (last_ended != 0 && begun > last_ended && begun - last_ended < 1'000'000) {
            g_between_ns += begun - last_ended;
            g_between_n++;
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
    if (state != State::Up || (word & 0x0E000000) != 0x0A000000) {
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
