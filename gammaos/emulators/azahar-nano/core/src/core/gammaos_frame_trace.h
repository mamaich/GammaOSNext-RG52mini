// Copyright GammaOS
// Licensed under GPLv2 or any later version

#pragma once

#include <chrono>
#include <string>
#include "common/common_types.h"

// GammaOS frame trace: a fixed size record of what the emulated system did in emulated time
// (system calls, thread switches, GPU commands and interrupts, buffer swaps, vblanks) over a
// number of game frames, asked for through a system property and written to a text file. Each
// record carries the emulated tick count, the host time, the emulated core and two arguments.
namespace FrameTrace {

enum class Kind : u8 {
    SvcIn = 1,   // a = system call number, b = thread id
    SvcOut = 2,  // a = system call number, b = thread id
    Switch = 3,  // a = thread id switched to (0: none, the core idles), b = thread id before
    GpuCmd = 4,  // a = GSP command id, b = first word of the command's arguments
    Irq = 5,     // a = GSP interrupt id
    Swap = 6,    // a = screen id, b = framebuffer address
    VBlank = 7,  // a = 0
    Wake = 8,    // a = thread id woken, b = NameId of what woke it (an object, or "timeout")
    PaceLead = 9, // at each paced present: a = the lead in use (us, low 16 bits) and how late
                  // the frame is (us, high 16 bits, 0: on time), b = how late it would have
                  // been without the lead of the frame before it (us, 0: on time)
    TopImage = 10, // a transfer or copy queued to the GPU worker: a = the top screen buffer it
                   // writes (0: none known), b = bit 0 held for the next refresh, bit 1 an image
                   // was already in another buffer this refresh, bits 8+ the buffers known
    TopLearn = 11, // a top screen swap seen: a = the buffer shown, b = 1 when it was new to the list
    JitBlocks = 12, // at a paced present (sys jit_misses=1): a = blocks the recompiler made since
                    // the last one, b = the core
    ImageLeftOut = 13, // a refresh's image not presented (every presentation frame was still
                       // with the display): a = images left out so far
    GpuBusy = 15,  // the host GPU's time for one presented frame, read back three presents
                   // later (sys.gammaos.azahar_nano.gputime=1): a = busy us (summed
                   // measured work), b = us from its first to its last measured work
    HostWait = 14, // a host wait or step that ended, on the thread that waited: a = which
                   // (HostWaitWhat), b = its length in microseconds
};

/// What a HostWait event measured.
enum class HostWaitWhat : u32 {
    WarmStep = 1,     // the recompiler's warm-up in the pacer's idle time (emulation thread)
    PaceSleep = 2,    // the pacer's sleep to the present deadline (emulation thread)
    TickWait = 3,     // the frame's end waiting for the host's recording of the frame before
    Acquire = 4,      // the present taking a swapchain image (present thread)
    SubmitLock = 5,   // the present waiting for the submission lock (present thread)
    QueuePresent = 6, // the present handing the image to the display (present thread)
    PresentGpu = 7,   // the present waiting, outside the submission lock, for the GPU to finish
                      // the frame before handing it to the display (present thread)
    FreeFrame = 8,    // the emulation thread waiting for a free presentation frame
    FrameFence = 9,   // the emulation thread waiting for that frame's last use to be done
    GpuTick = 10,     // a wait for the GPU to reach a point of its work (Scheduler::Wait),
                      // recorded when over half a millisecond
    WorkerDrain = 11, // a wait for the Vulkan worker to finish everything queued
                      // (Scheduler::WaitWorker), recorded when over half a millisecond
    SubmitHeld = 12,  // the Vulkan worker holding the submission lock for one queue submission,
                      // recorded when over half a millisecond
};

/// Records a HostWait event of the time since 'begin' (steady clock), when a trace is running.
void RecordWait(HostWaitWhat what, std::chrono::steady_clock::time_point begin);

/// True while a trace is being recorded (cheap check for the call sites).
bool Active();

/// A number for a name (a kernel object's), listed with its name at the top of the file.
u32 NameId(const std::string& name);

/// Records one event when a trace is running.
void Record(Kind kind, u32 a = 0, u32 b = 0);

/// Called at every top screen buffer swap: starts a trace when the property changed to a
/// number of frames, counts frames, and writes the file when they are done.
void OnFrame();

} // namespace FrameTrace
