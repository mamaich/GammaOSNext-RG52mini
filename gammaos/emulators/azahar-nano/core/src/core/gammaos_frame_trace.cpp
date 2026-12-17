// Copyright GammaOS
// Licensed under GPLv2 or any later version

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <thread>
#include <vector>
#include <string>
#include <sys/system_properties.h>
#include <time.h>
#include "common/logging/log.h"
#include "core/arm/arm_interface.h"
#include "core/core.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/kernel/thread.h"
#include "core/hle/kernel/process.h"
#include "core/memory.h"
#include "core/hle/service/gsp/gsp_gpu.h"
#include "core/hle/service/sm/sm.h"
#include "core/core_timing.h"
#include "core/gammaos_frame_trace.h"

#ifndef GAMMA_FTRACE_PROP
#define GAMMA_FTRACE_PROP "sys.gammaos.azahar_nano.ftrace"
#endif
#ifndef GAMMA_FTRACE_SVC_PROP
#define GAMMA_FTRACE_SVC_PROP "sys.gammaos.azahar_nano.ftrace_svc"
#define GAMMA_FTRACE_END_PROP "sys.gammaos.azahar_nano.ftrace_end"
#endif
#ifndef GAMMA_FTRACE_DIR
#define GAMMA_FTRACE_DIR "/data/local/tmp"
#endif

namespace FrameTrace {
namespace {

struct Entry {
    s64 ticks;
    u64 host_ns;
    u32 a;
    u32 b;
    u8 kind;
    u8 core;
};

constexpr std::size_t kCapacity = 1u << 21; // about 50 MB of records at most
std::unique_ptr<Entry[]> g_entries;
std::atomic<std::size_t> g_count{0};
std::atomic<bool> g_on{false};
// System calls left out (the property above set to 0): a game with thousands a frame fills the
// buffer in seconds; without them a trace covers minutes.
bool g_skip_calls = false;
u32 g_frames_left = 0;
std::string g_label;
std::mutex g_names_mutex;
std::unordered_map<std::string, u32> g_name_ids;
std::vector<std::string> g_names;

u64 HostNs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<u64>(ts.tv_sec) * 1000000000ull + static_cast<u64>(ts.tv_nsec);
}

void Write() {
    // The file is written on a thread of its own: 1.7 million events took the emulation thread
    // 1.5 s, a freeze at the same point of every traced run (Luigi's Mansion: Dark Moon, frame
    // 3600) that looked like the game's own. The buffer goes with it; a new trace makes another.
    const std::size_t n = std::min(g_count.load(), kCapacity);
    const bool cut = g_count.load() > kCapacity;
    const std::string path = std::string(GAMMA_FTRACE_DIR) + "/ftrace_" + g_label + ".txt";
    std::vector<std::string> names;
    {
        std::scoped_lock lock{g_names_mutex};
        names = g_names;
    }
    std::thread([entries = std::move(g_entries), n, cut, path, names = std::move(names)] {
        FILE* f = std::fopen(path.c_str(), "w");
        if (!f) {
            LOG_ERROR(Core, "frame trace: can not write {}", path);
            return;
        }
        std::fprintf(f, "# ticks host_ns core kind a b (kinds: 1 svc in, 2 svc out, 3 switch, 4 gpu "
                        "command, 5 interrupt, 6 swap, 7 vblank, 8 wake)\n");
        for (std::size_t k = 0; k < names.size(); k++) {
            std::fprintf(f, "# name %zu %s\n", k, names[k].c_str());
        }
        for (std::size_t i = 0; i < n; i++) {
            const Entry& e = entries[i];
            std::fprintf(f, "%lld %llu %u %u %u %u\n", static_cast<long long>(e.ticks),
                         static_cast<unsigned long long>(e.host_ns), e.core, e.kind, e.a, e.b);
        }
        std::fclose(f);
        LOG_INFO(Core, "frame trace: {} events written to {}{}", n, path,
                 cut ? " (the buffer filled up: cut short)" : "");
    }).detach();
}

} // namespace

u32 NameId(const std::string& name) {
    std::scoped_lock lock{g_names_mutex};
    const auto [it, added] = g_name_ids.try_emplace(name, static_cast<u32>(g_names.size()));
    if (added) {
        g_names.push_back(name);
    }
    return it->second;
}

bool Active() {
    return g_on.load(std::memory_order_relaxed);
}

/// Logs every thread of every core: id, status, priority, where it stands and what it waits
/// on. Written with a trace ended on request, to see the threads that never run again (they
/// leave no event in the trace).
void LogGsp() {
    auto& system = Core::System::GetInstance();
    const auto gsp = system.ServiceManager().GetService<Service::GSP::GSP_GPU>("gsp::Gpu");
    if (!gsp) {
        return;
    }
    LOG_INFO(Core, "gsp: right with thread {:08X}, sessions:{}", gsp->GetActiveThreadId(),
             gsp->DescribeSessions());
    for (u32 id = 0; id < 4; ++id) {
        const auto* queue = gsp->GetInterruptRelayQueue(id);
        const auto* commands = gsp->GetCommandBuffer(id);
        if (queue == nullptr || commands == nullptr) {
            continue;
        }
        LOG_INFO(Core,
                 "gsp thread {}: interrupts index {} count {} error {} missed pdc {} {} ignore "
                 "pdc {} | commands word {:08X}",
                 id, queue->index, queue->number_interrupts, queue->error_code, queue->missed_PDC0,
                 queue->missed_PDC1, queue->ignore_pdc.Value(), commands->hex);
    }
}

void LogThreads() {
    LogGsp();
    static const char* const kStatus[] = {"running", "ready",  "arbiter", "sleep", "ipc",
                                          "any",     "all",    "hle",     "dormant", "dead"};
    auto& kernel = Core::System::GetInstance().Kernel();
    for (u32 core = 0; core < Core::GetNumCores(); ++core) {
        for (const auto& thread : kernel.GetThreadManager(core).GetThreadList()) {
            const auto status = static_cast<u32>(thread->status);
            std::string waits;
            for (const auto& object : thread->wait_objects) {
                waits += (waits.empty() ? "" : ", ") + object->GetTypeName() + ":" +
                         object->GetName() + "#" + std::to_string(object->GetObjectId());
            }
            // the words around an arbiter address: what the waiting thread compares against
            std::string words;
            const auto owner = thread->owner_process.lock();
            if (thread->wait_address != 0 && owner) {
                auto& memory = Core::System::GetInstance().Memory();
                for (VAddr at = thread->wait_address - 8; at <= thread->wait_address + 8; at += 4) {
                    words += memory.IsValidVirtualAddress(*owner, at)
                                 ? fmt::format(" {:08X}", memory.Read32(*owner, at))
                                 : std::string(" --------");
                }
            }
            LOG_INFO(Core,
                     "thread {} core {} '{}': {}, priority {}, pc {:08X} lr {:08X}, r0-r3 "
                     "{:08X} {:08X} {:08X} {:08X}, arbiter {:08X} [-8..+8:{}], waits on [{}]",
                     thread->GetThreadId(), core, thread->GetName(),
                     status < 10 ? kStatus[status] : "?", thread->current_priority,
                     thread->context.cpu_registers[15], thread->context.cpu_registers[14],
                     thread->context.cpu_registers[0], thread->context.cpu_registers[1],
                     thread->context.cpu_registers[2], thread->context.cpu_registers[3],
                     thread->wait_address, words, waits);
        }
    }
}

void Record(Kind kind, u32 a, u32 b) {
    if (!g_on.load(std::memory_order_relaxed)) {
        return;
    }
    if (g_skip_calls && (kind == Kind::SvcIn || kind == Kind::SvcOut)) {
        return;
    }
    const std::size_t i = g_count.fetch_add(1, std::memory_order_relaxed);
    if (i >= kCapacity) {
        return;
    }
    auto& system = Core::System::GetInstance();
    Entry& e = g_entries[i];
    // (a wait the present thread records while a state load has the system shut down and set
    // up again has no emulated clock to read: it read a freed one and crashed a traced run)
    const bool up = system.IsPoweredOn();
    e.ticks = up ? system.CoreTiming().GetGlobalTicks() : 0;
    e.host_ns = HostNs();
    e.a = a;
    e.b = b;
    e.kind = static_cast<u8>(kind);
    e.core = up ? static_cast<u8>(system.GetRunningCore().GetID()) : 0;
    if (kind == Kind::VBlank) {
        // A game that stopped swapping never finishes a trace counted in frames (Luigi's
        // Mansion: Dark Moon hung on a state load, its threads all asleep, while the emulated
        // refreshes went on): sys.gammaos.azahar_nano.ftrace_end=1 writes what was recorded
        // so far. Looked at every 30 refreshes, half a second of emulated time.
        static u32 refreshes = 0;
        if (++refreshes % 30 == 0) {
            char end[PROP_VALUE_MAX] = {};
            __system_property_get(GAMMA_FTRACE_END_PROP, end);
            if (end[0] == '1') {
                __system_property_set(GAMMA_FTRACE_END_PROP, "");
                g_on.store(false);
                LOG_INFO(Core, "frame trace: ended on request with {} frames left", g_frames_left);
                g_frames_left = 0;
                Write();
                LogThreads();
            }
        }
    }
}

void RecordWait(HostWaitWhat what, std::chrono::steady_clock::time_point begin) {
    if (!g_on.load(std::memory_order_relaxed)) {
        return;
    }
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - begin)
                        .count();
    Record(Kind::HostWait, static_cast<u32>(what),
           static_cast<u32>(std::clamp<long long>(us, 0, 0xFFFFFFFFll)));
}

void OnFrame() {
    static std::string last;
    char value[PROP_VALUE_MAX] = {};
    __system_property_get(GAMMA_FTRACE_PROP, value);
    if (g_on.load(std::memory_order_relaxed)) {
        if (g_frames_left > 0 && --g_frames_left == 0) {
            g_on.store(false);
            Write();
        }
    } else if (last != value && value[0] != '\0' && std::atoi(value) > 0) {
        // the property's value is both the frame count and the file's label
        if (!g_entries) {
            g_entries = std::make_unique<Entry[]>(kCapacity);
        }
        g_count.store(0);
        g_frames_left = static_cast<u32>(std::atoi(value));
        g_label = value;
        char calls[PROP_VALUE_MAX] = {};
        __system_property_get(GAMMA_FTRACE_SVC_PROP, calls);
        g_skip_calls = calls[0] == '0';
        g_on.store(true);
        LOG_INFO(Core, "frame trace: recording {} frames", g_frames_left);
    }
    last = value;
    Record(Kind::Swap, 0, 0);
}

} // namespace FrameTrace
