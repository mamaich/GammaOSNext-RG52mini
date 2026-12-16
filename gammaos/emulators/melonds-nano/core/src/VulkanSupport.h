/*
    Copyright 2016-2026 melonDS team, GammaOS

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

// Vulkan plumbing for the Vulkan renderer: function loading, the device, a
// scheduler that turns GL style immediate work into one command buffer per
// submission (timeline semaphore ticks), a host visible stream ring for all
// per draw data and uploads, images that track their own layout and access so
// barriers are inserted automatically, dynamic rendering passes, a descriptor
// set cache and a small pipeline builder.

#ifndef VULKANSUPPORT_H
#define VULKANSUPPORT_H

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include <string.h>

#include <atomic>
#include <pthread.h>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <unordered_map>
#include <vector>

#include "types.h"

namespace melonDS::Vulkan
{

// Running counts of work whose first run costs the GPU or the recording
// thread extra: pipelines made, images created and texels the texture cache
// uploaded. The 3D renderer's dynamic resolution tells by them which scenes
// right after a reset or a state load carry such costs (VKRenderer3D's
// quiet period)
extern std::atomic<u64> PipelinesMade, ImagesMade, TexelsUploaded;
// ... and the warm-up passes run (an image's first use: VKRenderer::WarmUpPass(),
// also behind the scenes while the 3D renderer makes its lower scales' images)
extern std::atomic<u64> WarmPassesRun;
// The device memory the scheduler's images and buffers hold now, and the most
// they held at once, in bytes (Scheduler::CreateImage() / CreateBuffer() to
// the free): what a render scale costs (the frontend logs it)
extern std::atomic<u64> DeviceBytes, DeviceBytesPeak;

// Frame timeline trace (MELONDS_VK_TRACE=<file>): CPU events on the
// CLOCK_MONOTONIC clock, GPU command buffer and pass timestamps, and GPU to CPU
// clock calibration samples, written to <file> at shutdown. Off by default;
// when off every call is a single branch.
namespace Trace
{
enum Kind : u32
{
    SubmitCall = 1,     // a: tick, b: scanline (emulation thread)
    WorkerSubmit = 2,   // a: tick, b: CPU ns before vkQueueSubmit2 (event time: after)
    ChunkRun = 3,       // a: CPU ns the worker started the chunk, b: commands (event time: end)
    GpuPass = 4,        // a: tick, b: label id, c: GPU start, d: GPU end (raw GPU ns)
    GpuCmdBuf = 5,      // a: tick, c: GPU start, d: GPU end
    Calib = 6,          // a: CPU ns before submit, b: CPU ns after completion, c: GPU ns
    Line = 7,           // a: scanline drawn
    Wait = 8,           // a: CPU ns the wait started, b: reason, c: tick (event time: end)
    FrameStart = 10,    // a: frame
    HandOver = 11,      // a: frame (the VBlank present)
    RunFrameEnd = 12,   // a: frame
    Sleep = 13,         // a: planned start, b: target vblank, c: plan fence (event time: wake)
    Flip = 14,          // a: frame start, b: submit, c: fence, d: commit, e: flip, f: target
    SyncWorker = 15,    // a: CPU ns the sync started (event time: end)
};
extern bool On;        // recording (events are kept)
extern bool Enabled;   // a trace file was asked for (GPU timestamps, calibration, dump)
extern int CurLine;
void Enable(const char* path, size_t maxEvents);
void Event(u32 kind, s64 a = 0, s64 b = 0, s64 c = 0, s64 d = 0, s64 e = 0, s64 f = 0);
u32 LabelId(const std::string& label);
s64 NowNs();
void Dump();
void SetTimestampPeriod(double p);
}


// Called first thing on every thread the renderer starts (the render worker),
// with the thread's name. The library itself never changes a thread's
// scheduling: a frontend that runs its emulation thread real time sets this
// before the renderer is created so the worker gets the same level. The
// thread is already named when the hook runs
using ThreadStartHook = void (*)(const char* name);
void SetThreadStartHook(ThreadStartHook hook);
// for a renderer thread to call first: names it and runs the hook
void RendererThreadStarted(const char* name);

#define MELONDS_VK_GLOBAL_FUNCS(X) \
    X(vkCreateInstance) \
    X(vkEnumerateInstanceExtensionProperties) \
    X(vkEnumerateInstanceLayerProperties)

#define MELONDS_VK_INSTANCE_FUNCS(X) \
    X(vkDestroyInstance) \
    X(vkEnumeratePhysicalDevices) \
    X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceFeatures2) \
    X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceFormatProperties) \
    X(vkEnumerateDeviceExtensionProperties) \
    X(vkCreateDevice) \
    X(vkGetDeviceProcAddr)

#define MELONDS_VK_DEVICE_FUNCS(X) \
    X(vkDestroyDevice) \
    X(vkGetDeviceQueue) \
    X(vkDeviceWaitIdle) \
    X(vkQueueSubmit2) \
    X(vkQueueWaitIdle) \
    X(vkCreateSemaphore) \
    X(vkDestroySemaphore) \
    X(vkWaitSemaphores) \
    X(vkGetSemaphoreCounterValue) \
    X(vkCreateCommandPool) \
    X(vkDestroyCommandPool) \
    X(vkResetCommandPool) \
    X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) \
    X(vkAllocateMemory) \
    X(vkFreeMemory) \
    X(vkMapMemory) \
    X(vkUnmapMemory) \
    X(vkInvalidateMappedMemoryRanges) \
    X(vkCreateBuffer) \
    X(vkDestroyBuffer) \
    X(vkCreateBufferView) \
    X(vkDestroyBufferView) \
    X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) \
    X(vkCreateImage) \
    X(vkDestroyImage) \
    X(vkGetImageMemoryRequirements) \
    X(vkBindImageMemory) \
    X(vkCreateImageView) \
    X(vkDestroyImageView) \
    X(vkCreateSampler) \
    X(vkDestroySampler) \
    X(vkCreateShaderModule) \
    X(vkDestroyShaderModule) \
    X(vkCreatePipelineCache) \
    X(vkDestroyPipelineCache) \
    X(vkGetPipelineCacheData) \
    X(vkCreateGraphicsPipelines) \
    X(vkCreateComputePipelines) \
    X(vkDestroyPipeline) \
    X(vkCreatePipelineLayout) \
    X(vkDestroyPipelineLayout) \
    X(vkCreateDescriptorSetLayout) \
    X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) \
    X(vkDestroyDescriptorPool) \
    X(vkResetDescriptorPool) \
    X(vkAllocateDescriptorSets) \
    X(vkUpdateDescriptorSets) \
    X(vkCmdPipelineBarrier2) \
    X(vkCmdBeginRendering) \
    X(vkCmdEndRendering) \
    X(vkCreateRenderPass) \
    X(vkDestroyRenderPass) \
    X(vkGetRenderAreaGranularity) \
    X(vkCreateFramebuffer) \
    X(vkDestroyFramebuffer) \
    X(vkCmdBeginRenderPass) \
    X(vkCmdEndRenderPass) \
    X(vkCmdBindPipeline) \
    X(vkCmdBindDescriptorSets) \
    X(vkCmdBindVertexBuffers) \
    X(vkCmdBindIndexBuffer) \
    X(vkCmdPushConstants) \
    X(vkCmdSetViewport) \
    X(vkCmdSetScissor) \
    X(vkCmdSetBlendConstants) \
    X(vkCmdSetStencilReference) \
    X(vkCmdSetStencilCompareMask) \
    X(vkCmdSetStencilWriteMask) \
    X(vkCmdSetStencilOp) \
    X(vkCmdSetDepthCompareOp) \
    X(vkCmdSetDepthWriteEnable) \
    X(vkCmdSetDepthTestEnable) \
    X(vkCmdSetStencilTestEnable) \
    X(vkCmdDraw) \
    X(vkCmdDrawIndexed) \
    X(vkCmdDispatch) \
    X(vkCmdClearAttachments) \
    X(vkCmdCopyBufferToImage) \
    X(vkCmdCopyImageToBuffer) \
    X(vkCmdCopyImage) \
    X(vkCmdBlitImage) \
    X(vkCreateQueryPool) \
    X(vkDestroyQueryPool) \
    X(vkCmdResetQueryPool) \
    X(vkResetQueryPool) \
    X(vkCmdWriteTimestamp2) \
    X(vkGetQueryPoolResults)

// optional device functions, null when the extension is missing
#define MELONDS_VK_OPTIONAL_DEVICE_FUNCS(X) \
    X(vkCmdSetColorWriteMaskEXT)

#define MELONDS_VK_DECLARE(name) extern PFN_##name name;
MELONDS_VK_GLOBAL_FUNCS(MELONDS_VK_DECLARE)
MELONDS_VK_INSTANCE_FUNCS(MELONDS_VK_DECLARE)
MELONDS_VK_DEVICE_FUNCS(MELONDS_VK_DECLARE)
MELONDS_VK_OPTIONAL_DEVICE_FUNCS(MELONDS_VK_DECLARE)
#undef MELONDS_VK_DECLARE

const char* ResultString(VkResult res);

// The device. Either created here (InitOwned) or handed in by the frontend
// (InitExternal), which keeps ownership of it. One device per process: the
// function pointers above are global.
struct Context
{
    VkInstance Instance = VK_NULL_HANDLE;
    VkPhysicalDevice Phys = VK_NULL_HANDLE;
    VkDevice Device = VK_NULL_HANDLE;
    VkQueue Queue = VK_NULL_HANDLE;
    u32 QueueFamily = 0;
    bool OwnsDevice = false;

    VkPhysicalDeviceProperties Props {};
    VkPhysicalDeviceMemoryProperties MemProps {};

    // optional features we may use (vkCmdSetColorWriteMaskEXT is loaded when set)
    bool HasEDS3ColorWriteMask = false;
    // VK_EXT/KHR_line_rasterization with bresenhamLines (GL style line coverage)
    bool HasBresenhamLines = false;
    // the profiler's query pools are reset on the host (hostQueryReset), not
    // with a command that some drivers run as one GPU write per query
    bool HasHostQueryReset = false;
    // VK_EXT_rasterization_order_attachment_access, colour: a fragment's
    // input attachment read of its own texel is ordered after the attachment
    // load (without it Mali-G52 now and then reads a texel before its load)
    bool HasRasterOrderColor = false;

    // The render area granularity the driver states for an RGBA8 colour
    // attachment (vkGetRenderAreaGranularity): a pass whose area starts and
    // ends on it (or ends at the image's edge) is what a tiling GPU stores
    // straight from its tile memory. Turnip says 16 x 4 on the Adreno, and on
    // the Adreno 722 its store of an area off that grid takes a slower path
    // that, with GMEM rendering, leaves wrong pixels in the first four rows
    // of every bin row below the first. 1 x 1 when the driver states no
    // constraint
    VkExtent2D AreaGranularity {1, 1};

    bool InitOwned(PFN_vkGetInstanceProcAddr gipa,
                   const std::vector<const char*>& instanceExts,
                   const std::vector<const char*>& deviceExts,
                   bool validation);
    bool InitExternal(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice phys,
                      VkDevice device, u32 queueFamily, u32 queueIndex);
    void Destroy();

    // memory type with all of `want`, preferring one without `avoid`; -1 if none
    int FindMemoryType(u32 typeBits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid = 0) const;
    bool FormatSupports(VkFormat fmt, VkFormatFeatureFlags optimalFeatures) const;

private:
    bool LoadInstance(PFN_vkGetInstanceProcAddr gipa);
    bool LoadDevice();
    void QueryDevice();
    void QueryAreaGranularity();
};

// `area` grown outwards to the context's render area granularity, within an
// image of w x h (an area may end at the image's edge off the grid). Only for
// a pass that loads its attachments: what the larger area takes in besides
// `area` is loaded and stored back as it was
VkRect2D AlignRenderArea(const Context& ctx, const VkRect2D& area, u32 w, u32 h);

struct Buffer
{
    VkBuffer Buf = VK_NULL_HANDLE;
    VkDeviceMemory Mem = VK_NULL_HANDLE;
    VkDeviceSize Size = 0;
    VkDeviceSize MemBytes = 0;      // the allocation's size (DeviceBytes)
    u8* Map = nullptr;
    bool Coherent = true;
};

// An image with its own synchronisation state. Every use goes through
// Scheduler::Use*() which emits the barrier (and layout transition) the GL
// renderer got for free.
struct Image
{
    VkImage Img = VK_NULL_HANDLE;
    VkDeviceMemory Mem = VK_NULL_HANDLE;
    VkDeviceSize MemBytes = 0;                      // the allocation's size (DeviceBytes)
    VkImageView View = VK_NULL_HANDLE;              // every layer (2D or 2D array as created)
    std::vector<VkImageView> LayerViews;            // one 2D view per layer, for attachments
    VkImageView DepthView = VK_NULL_HANDLE;         // depth aspect only, for sampling D/S images
    VkFormat Format = VK_FORMAT_UNDEFINED;
    u32 Width = 0, Height = 0, Layers = 0;
    VkImageAspectFlags Aspect = 0;
    bool Array = false;
    // stays in GENERAL: sampled and rendered at the same time (different layers)
    bool General = false;

    // tracking
    VkImageLayout Layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkPipelineStageFlags2 Stages = 0;
    VkAccessFlags2 Access = 0;
    bool Written = false;
    // stages/accesses the last write was made visible to (reset on every write)
    VkPipelineStageFlags2 VisibleStages = 0;
    VkAccessFlags2 VisibleAccess = 0;
    VkPipelineStageFlags2 WriteStages = 0;
    VkAccessFlags2 WriteAccess = 0;
    // changes with every recorded write (Scheduler::Use with write), unique
    // over all images: equal values mean the same contents
    u64 Serial = 0;

    explicit operator bool() const { return Img != VK_NULL_HANDLE; }
};

struct ImageDesc
{
    VkFormat Format = VK_FORMAT_R8G8B8A8_UNORM;
    u32 Width = 0, Height = 0, Layers = 1;
    bool Array = false;                 // view type 2D_ARRAY even for one layer
    VkImageUsageFlags Usage = 0;
    VkComponentMapping Swizzle = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                  VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
    bool LayerViews = false;            // create per layer attachment views
    bool General = false;
    bool NoTransfer = false;            // no copies to or from it (the transfer usages are left out)
};

// One slice of the stream ring.
struct StreamAlloc
{
    VkDeviceSize Offset = 0;
    u8* Ptr = nullptr;
};

struct PassDesc
{
    Image* Color[2] = {nullptr, nullptr};
    u32 ColorLayer[2] = {0, 0};     // used when the image has layer views
    int NumColor = 0;
    Image* Depth = nullptr;         // depth or depth/stencil
    VkRect2D Area {};
    // the first command of the pass overwrites every attachment texel in Area
    // (a clear draw): their old contents are not loaded. Only used when the
    // pass is begun, not compared (reopening the same targets loads them)
    bool LoadDiscard = false;
    // the pass begins with every attachment texel in Area set to these values
    // (colour attachments 0 and 1, then depth/stencil): load op CLEAR instead
    // of a clear draw. Only used when the pass is begun; a pass asking for it
    // is always begun anew
    bool Clear = false;
    VkClearValue ClearValue[3] {};
    // profiler label (MELONDS_VK_PROFILE), not compared
    const char* Name = nullptr;
    // a render pass object instead of dynamic rendering, for a pass whose
    // fragment shader reads colour attachment 0 as input attachment 0 (the
    // texel it writes, as loaded: the pass loads its contents). Framebuffer
    // holds Color[0]'s view, the image stays in the GENERAL layout.
    VkRenderPass RenderPass = VK_NULL_HANDLE;
    VkFramebuffer Framebuffer = VK_NULL_HANDLE;

    bool operator==(const PassDesc& o) const;
};

class Scheduler;

// vkCmd* front end used by the renderers. Commands are recorded on the
// emulation thread and executed on the render worker, so every argument is
// copied at record time (pointers into the caller's stack never reach the
// worker). State that did not change since the last command in the same
// command buffer is not sent again.
class Recorder
{
public:
    explicit Recorder(Scheduler& s) : S(s) {}

    // dynamicDepthStencil: the pipeline was made with
    // PipelineDesc::DynamicDepthStencil, so binding it leaves the depth and
    // stencil state set in the command buffer as it is (a pipeline only
    // applies the state it holds as static)
    void BindPipeline(VkPipelineBindPoint bp, VkPipeline pipe, bool dynamicDepthStencil = false);
    void BindDescriptorSets(VkPipelineBindPoint bp, VkPipelineLayout layout, u32 first, u32 count,
                            const VkDescriptorSet* sets, u32 numDyn, const u32* dyn);
    void BindVertexBuffers(u32 first, u32 count, const VkBuffer* bufs, const VkDeviceSize* offsets);
    void BindIndexBuffer(VkBuffer buf, VkDeviceSize offset, VkIndexType type);
    void PushConstants(VkPipelineLayout layout, VkShaderStageFlags stages, u32 offset, u32 size, const void* data);
    void SetViewport(u32 first, u32 count, const VkViewport* vp);
    void SetScissor(u32 first, u32 count, const VkRect2D* sc);
    void SetBlendConstants(const float c[4]);
    void SetStencilReference(VkStencilFaceFlags faces, u32 ref);
    void SetStencilCompareMask(VkStencilFaceFlags faces, u32 mask);
    void SetStencilWriteMask(VkStencilFaceFlags faces, u32 mask);
    void SetStencilOp(VkStencilFaceFlags faces, VkStencilOp fail, VkStencilOp pass, VkStencilOp depthFail, VkCompareOp op);
    void SetDepthCompareOp(VkCompareOp op);
    void SetDepthWriteEnable(VkBool32 enable);
    void Draw(u32 vtxCount, u32 instCount, u32 firstVtx, u32 firstInst);
    void DrawIndexed(u32 idxCount, u32 instCount, u32 firstIdx, s32 vtxOffset, u32 firstInst);
    void Dispatch(u32 x, u32 y, u32 z);
    void ClearAttachments(u32 count, const VkClearAttachment* atts, u32 numRects, const VkClearRect* rects);
    void CopyImage(VkImage src, VkImageLayout srcLayout, VkImage dst, VkImageLayout dstLayout,
                   u32 count, const VkImageCopy* regions);
    void CopyImageToBuffer(VkImage src, VkImageLayout srcLayout, VkBuffer dst, u32 count, const VkBufferImageCopy* regions);
    void BlitImage(VkImage src, VkImageLayout srcLayout, VkImage dst, VkImageLayout dstLayout, const VkImageBlit& region,
                   VkFilter filter);
    void CopyBufferToImage(VkBuffer src, VkImage dst, VkImageLayout dstLayout, u32 count, const VkBufferImageCopy* regions);

    // forget the cached state (new command buffer, or raw access through Scheduler::Cmd())
    void Invalidate();

private:
    Scheduler& S;

    // last state set in the current command buffer
    VkPipeline Pipe[2] {};
    VkPipelineLayout SetsLayout = VK_NULL_HANDLE;
    u32 SetsFirst = 0, SetsCount = 0, SetsNumDyn = 0;
    VkDescriptorSet Sets[4] {};
    u32 Dyn[4] {};
    bool SetsValid = false;
    VkBuffer VtxBuf = VK_NULL_HANDLE;
    VkDeviceSize VtxOff = 0;
    bool VtxValid = false;
    VkBuffer IdxBuf = VK_NULL_HANDLE;
    VkDeviceSize IdxOff = 0;
    VkIndexType IdxType = VK_INDEX_TYPE_UINT16;
    bool IdxValid = false;
    VkViewport Viewport {};
    bool ViewportValid = false;
    VkRect2D Scissor {};
    bool ScissorValid = false;
    float Blend[4] {};
    bool BlendValid = false;
    u32 StencilRef = 0, StencilCompare = 0, StencilWrite = 0;
    bool StencilRefValid = false, StencilCompareValid = false, StencilWriteValid = false;
    VkStencilOp StFail {}, StPass {}, StDepthFail {};
    VkCompareOp StOp {};
    bool StencilOpValid = false;
    // the last push constants (up to 64 bytes) of the command buffer
    VkPipelineLayout PcLayout = VK_NULL_HANDLE;
    VkShaderStageFlags PcStages = 0;
    u32 PcOffset = 0, PcSize = 0;
    u8 PcData[64] {};
    bool PcValid = false;
    VkCompareOp DepthOp {};
    bool DepthOpValid = false;
    VkBool32 DepthWrite = VK_FALSE;
    bool DepthWriteValid = false;
};

class Scheduler
{
public:
    explicit Scheduler(Context& ctx);
    ~Scheduler();

    bool Init(VkDeviceSize streamSize);
    void Shutdown();

    Context& Ctx;

    // the command buffer being recorded (begun on first use), for callers
    // outside the renderer that record into it directly: waits for the render
    // worker to go idle first, so it is safe to use on the calling thread until
    // the next command is recorded through Rec() or the scheduler
    VkCommandBuffer Cmd();

    // records into the current command buffer (begun on first use)
    Recorder& Rec() { Begin(); return R; }

    // queues `fn(cb)` for the render worker (runs right away when the worker is
    // off). `fn` must capture by value.
    template <typename F>
    void Record(F&& fn)
    {
        using Fn = typename std::decay<F>::type;
        VkCommandBuffer cb = Slots[CurSlot].Cb;
        if (!Worker)
        {
            fn(cb);
            return;
        }
        void* p = Alloc(sizeof(Entry) + ((sizeof(Fn) + 15) & ~(size_t)15));
        Entry* e = (Entry*)p;
        e->Cb = cb;
        e->Size = (u32)(sizeof(Entry) + ((sizeof(Fn) + 15) & ~(size_t)15));
        e->Exec = [](void* payload, VkCommandBuffer c)
        {
            Fn* f = (Fn*)payload;
            (*f)(c);
            f->~Fn();
        };
        new ((u8*)p + sizeof(Entry)) Fn(std::forward<F>(fn));
        Cur->Count++;
        if (Cur->Count >= kDispatchEvery) Dispatch();
    }

    // copies `count` elements into storage that lives until the worker ran
    // every command recorded so far; reserve the space for the command that
    // uses it first (ReserveRecord) so both land in the same chunk
    template <typename T>
    const T* CopyData(const T* src, u32 count)
    {
        static_assert(std::is_trivially_copyable<T>::value, "plain data only");
        if (!Worker || !count) return src;
        // a data block is an entry without a callable, so the worker skips it
        const size_t bytes = sizeof(Entry) + (((sizeof(T) * count) + 15) & ~(size_t)15);
        Entry* e = (Entry*)Alloc(bytes);
        e->Exec = nullptr;
        e->Cb = VK_NULL_HANDLE;
        e->Size = (u32)bytes;
        T* dst = (T*)((u8*)e + sizeof(Entry));
        memcpy(dst, src, sizeof(T) * count);
        return dst;
    }
    void ReserveRecord(size_t bytes);

    bool WorkerEnabled() const { return Worker; }
    // waits until the worker executed everything recorded so far
    void SyncWorker();
    // waits until the worker submitted `tick` (what Wait() needs: not the
    // chunks recorded after it)
    void WaitSubmitted(u64 tick);

    // ends the current command buffer and submits it; returns its tick.
    // With a signal semaphore the call waits until the worker submitted, so the
    // caller can export it right away, unless `waitSignal` is false: then the
    // caller exports it from a command it queues after this one (Post())
    u64 Submit(VkSemaphore waitSem = VK_NULL_HANDLE, VkPipelineStageFlags2 waitStage = 0,
               VkSemaphore signalSem = VK_NULL_HANDLE, bool waitSignal = true);

    // queues `fn()` for the render worker after everything recorded so far and
    // hands it over right away (runs right away when the worker is off)
    template <typename F>
    void Post(F&& fn)
    {
        Record([f = std::forward<F>(fn)](VkCommandBuffer) mutable { f(); });
        Dispatch();
    }
    // tick of the work currently being recorded (completes after the next Submit)
    u64 CurrentTick() const { return CurTick; }
    // starts the command buffer when none is being recorded; returns its tick
    u64 BeginTick() { Begin(); return CurTick; }
    bool IsDone(u64 tick);
    // The same question and wait for a thread that does not own the
    // scheduler right now (see VKRenderer3D's scene thread): nothing of the
    // scheduler is changed, the bookkeeping IsDone() and Wait() do is left
    // to the owner's next call. `tick` must be one Submit() has returned.
    // WaitShared() is false when the wait failed (nothing was waited for)
    bool IsDoneShared(u64 tick) const;
    bool WaitShared(u64 tick);
    // check mode of the scene thread: while the scheduler is lent to the
    // calling thread (Lend(true) .. Lend(false)), a call from any other
    // thread that records, allocates or keeps the books aborts
    void SetOwnerCheck(bool on) { OwnerCheck = on; }
    void Lend(bool on)
    {
        if (!OwnerCheck) return;
        if (on) Borrower = pthread_self();
        Lent.store(on, std::memory_order_release);
    }
    void Wait(u64 tick);
    // the time the calling thread has spent in Wait() blocked on the GPU, in all
    // (the frontend's planner reads it around a frame)
    u64 BlockedUs() const { return (BlockedNs + SharedBlockedNs.load(std::memory_order_relaxed)) / 1000; }
    // false while a thread other than the emulation thread owns the
    // scheduler: its waits are not the emulation's
    void CountBlockedTime(bool on) { CountBlocked = on; }
    void WaitIdle();
    VkSemaphore TimelineSemaphore() const { return Timeline; }

    // runs `fn` once everything recorded so far has finished on the GPU
    void Defer(std::function<void()>&& fn);

    // stream ring: per draw uniforms, vertices, indices and upload staging
    StreamAlloc Stream(VkDeviceSize size, VkDeviceSize align = 64);
    VkBuffer StreamBuffer() const { return Ring.Buf; }

    // synchronisation for the next command
    void UseSampled(Image& img, VkPipelineStageFlags2 stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT);
    void UseTransferDst(Image& img);
    void UseTransferSrc(Image& img);
    void UseStorage(Image& img, bool write, VkPipelineStageFlags2 stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    void UseHostReadBuffer(VkBuffer buf); // after a copy to a readback buffer
    // the next command waits until everything submitted or recorded so far
    // has completed (an execution dependency only)
    void WaitForPrevious();

    // dynamic rendering, kept open across draws to the same targets
    void BeginPass(const PassDesc& pass);
    void EndPass();
    // a new Image::Serial value
    u64 NextSerial() { return ++SerialCounter; }
    bool InPass() const { return PassActive; }
    // commands were recorded since the last Submit()
    bool HasRecorded() const { return Recording; }

    // uploads `rows` of tightly packed texels (`texelSize` bytes) into a layer
    void Upload(Image& img, u32 layer, u32 x, u32 y, u32 w, u32 h, const void* data, u32 texelSize);

    // memory helpers
    bool CreateBuffer(Buffer& buf, VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible, bool hostCached = false);
    void DestroyBuffer(Buffer& buf);
    bool CreateImage(Image& img, const ImageDesc& desc);
    void DestroyImage(Image& img);   // deferred until the GPU is done with it

    // pending barriers are flushed before every command
    void FlushBarriers();

private:
    friend class Recorder;

    // one queued command: header, then the callable (16 byte aligned)
    struct alignas(16) Entry
    {
        void (*Exec)(void* payload, VkCommandBuffer cb);
        VkCommandBuffer Cb;
        u32 Size;
    };
    struct Chunk
    {
        u8* Data = nullptr;
        size_t Used = 0;
        u32 Count = 0;
    };
    static constexpr size_t kChunkSize = 256 * 1024;
    static constexpr u32 kDispatchEvery = 96;

    void Begin();
    void* Alloc(size_t bytes);
    void Dispatch();
    void WorkerMain();
    void StartWorker();
    void StopWorker();
    static void RunChunk(Chunk* c);

    Recorder R {*this};
    bool OwnerCheck = false;
    std::atomic<bool> Lent {false};
    pthread_t Borrower {};
    void CheckOwner(const char* what) const;
    bool Worker = false;
    std::thread WorkerThread;
    std::mutex WorkerMutex;
    std::condition_variable WorkerWake, WorkerIdle, WorkerSubmitted;
    std::deque<Chunk*> WorkerQueue;
    std::vector<Chunk*> FreeChunks;
    Chunk* Cur = nullptr;
    bool WorkerBusy = false, WorkerQuit = false;
    // highest tick handed to vkQueueSubmit2 by the worker
    std::atomic<u64> SubmittedTick {0};

    struct Slot
    {
        VkCommandPool Pool = VK_NULL_HANDLE;
        VkCommandBuffer Cb = VK_NULL_HANDLE;
        // profiling: timestamp pairs written around every pass
        VkQueryPool Queries = VK_NULL_HANDLE;
        u32 NumQueries = 0;
        // queries the last recording wrote (the range an in-command reset covers)
        u32 UsedQueries = 0;
        std::vector<std::string> QueryLabels;
        u64 Tick = 0;
    };

    void Use(Image& img, VkImageLayout layout, VkPipelineStageFlags2 stage, VkAccessFlags2 access, bool write);
    void RunDeferred();

    VkSemaphore Timeline = VK_NULL_HANDLE;
    u64 CurTick = 1;
    u64 DoneTick = 0;

    std::vector<Slot> Slots;
    int CurSlot = 0;
    bool Recording = false;

    Buffer Ring;
    u64 RingHead = 0;
    u64 RingTail = 0;                       // everything before this is free
    std::deque<std::pair<u64, u64>> RingMarks;  // (tick, head at submit)

    std::deque<std::pair<u64, std::function<void()>>> DeferredList;

    std::vector<VkImageMemoryBarrier2> PendingImageBarriers;
    std::vector<VkMemoryBarrier2> PendingMemBarriers;

    u64 SerialCounter = 0;
    bool PassActive = false;

    // GPU time per pass, enabled with the environment variable MELONDS_VK_PROFILE
    // (report every N submissions, default 240)
    bool Profile = false;
    u32 ProfileEvery = 240;
    u32 ProfileSubmits = 0;
    struct ProfileEntry { double Ms = 0; u64 Count = 0; };
    std::unordered_map<std::string, ProfileEntry> ProfileTotals;
    // GPU idle time before a pass started (the queue waited for its submission)
    std::unordered_map<std::string, ProfileEntry> ProfileGaps;
    void ProfileCollect(Slot& s);
    void TraceCalibrate();
    void ProfileReport();
    // union of the timed intervals (passes and copies): the time the GPU
    // was busy with them, and the wall time they spread over
    u64 ProfUnionEnd = 0, ProfWindowStart = 0, ProfWindowEnd = 0;
    double ProfBusyMs = 0;
public:
    // timestamps around a copy recorded outside a pass (profiler only)
    void ProfileCopy(const char* label, bool end);
private:
    // CPU time blocked on the GPU, by reason (reported with the profile)
    double ProfWaitMs[4] = {};
    u64 ProfWaitCount[4] = {};
public:
    // 0 = other, 1 = capture readback, 2 = ring full, 3 = slot reuse
    int WaitReason = 0;
    u64 BlockedNs = 0;
    // (WaitShared(): the emulation thread's waits while the scheduler is lent)
    std::atomic<u64> SharedBlockedNs {0};
    bool CountBlocked = true;
private:
    static std::string PassLabel(const PassDesc& pass);
    PassDesc CurPass {};
};

// Descriptor sets keyed by their content. Images and buffers live until a
// scale change or a reset, so a set is built once and reused every frame.
class DescriptorCache
{
public:
    struct Binding
    {
        VkDescriptorType Type;
        VkImageView View;
        VkSampler Sampler;
        VkBuffer Buf;
        VkDeviceSize Range;
    };

    void Init(Context& ctx);
    void Shutdown();
    // drops every set (the caller makes sure the GPU no longer uses them)
    void Clear();
    // drops the sets that use this view, before it is destroyed (a later
    // view can get the same handle). The sets stay allocated until Clear()
    void Forget(VkImageView view);

    VkDescriptorSet Get(VkDescriptorSetLayout layout, const Binding* bindings, u32 count);
    // changes whenever a set handed out before may no longer be valid
    // (Clear, Forget): a caller keeping sets across draws checks it
    u64 GetGeneration() const { return Generation; }

    static constexpr u32 MaxBindings = 12;

private:
    // every field of every binding packed into 64 bit words (no padding bytes,
    // so plain word compares are exact)
    struct Key
    {
        u64 Words[1 + MaxBindings * 5];
        u32 NumWords;
        bool operator==(const Key& o) const;
    };
    struct HashedKey : Key
    {
        size_t Hash;
    };
    struct HashedKeyEq
    {
        bool operator()(const HashedKey& a, const HashedKey& b) const { return a.Hash == b.Hash && a == b; }
    };
    struct HashedKeyHash
    {
        size_t operator()(const HashedKey& k) const { return k.Hash; }
    };

    Context* Ctx = nullptr;
    std::vector<VkDescriptorPool> Pools;
    u32 PoolUsed = 0;
    std::unordered_map<HashedKey, VkDescriptorSet, HashedKeyHash, HashedKeyEq> Sets;
    u64 Generation = 1;
    VkDescriptorPool NewPool();
};

// SPIR-V embedded at build time
struct ShaderBlob
{
    const u32* Code;
    size_t Size; // bytes
};

VkShaderModule CreateShaderModule(Context& ctx, const ShaderBlob& blob);

struct VertexAttr
{
    u32 Location;
    VkFormat Format;
    u32 Offset;
};

struct BlendState
{
    bool Enable = false;
    VkBlendFactor SrcColor = VK_BLEND_FACTOR_ONE, DstColor = VK_BLEND_FACTOR_ZERO;
    VkBlendOp ColorOp = VK_BLEND_OP_ADD;
    VkBlendFactor SrcAlpha = VK_BLEND_FACTOR_ONE, DstAlpha = VK_BLEND_FACTOR_ZERO;
    VkBlendOp AlphaOp = VK_BLEND_OP_ADD;
    VkColorComponentFlags WriteMask = 0xF;
};

struct PipelineDesc
{
    VkShaderModule VS = VK_NULL_HANDLE, FS = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkPrimitiveTopology Topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    u32 VertexStride = 0;
    std::vector<VertexAttr> Attrs;
    std::vector<VkFormat> ColorFormats;
    std::vector<BlendState> Blend;          // one per colour attachment
    VkFormat DepthFormat = VK_FORMAT_UNDEFINED;
    bool HasStencil = false;
    bool DepthTest = false;                 // only enables the test; func/write are dynamic
    bool StencilTest = false;
    bool DynamicDepthStencil = false;       // depth func/write, stencil func/op/masks/ref dynamic
    bool DynamicBlendConstants = false;
    bool BresenhamLines = false;            // used only when Context::HasBresenhamLines
    // fragment shader specialisation constants: entry i is constant_id i (32 bit each)
    std::vector<u32> FSSpec;
    // subpass 0 of this render pass instead of dynamic rendering
    // (PassDesc::RenderPass), with rasterization order colour attachment
    // access (needs Context::HasRasterOrderColor)
    VkRenderPass RenderPass = VK_NULL_HANDLE;
};

VkPipeline CreateGraphicsPipeline(Context& ctx, VkPipelineCache cache, const PipelineDesc& desc);
// a compute pipeline; `spec`: the shader's u32 specialization constants 0..
VkPipeline CreateComputePipeline(Context& ctx, VkPipelineCache cache, VkShaderModule cs, VkPipelineLayout layout,
                                 const std::vector<u32>& spec = {});

}

#endif // VULKANSUPPORT_H
