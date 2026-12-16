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

#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <mutex>
#if defined(__linux__) || defined(__ANDROID__)
#include <pthread.h>
#include <time.h>
#endif

#include "VulkanSupport.h"
#include "Platform.h"

namespace melonDS::Vulkan
{

using Platform::Log;
using Platform::LogLevel;

static std::atomic<ThreadStartHook> StartHook {nullptr};

std::atomic<u64> PipelinesMade {0}, ImagesMade {0}, TexelsUploaded {0};
std::atomic<u64> DeviceBytes {0}, DeviceBytesPeak {0};

// an allocation made (bytes > 0) or freed (bytes < 0)
static void CountDeviceBytes(s64 bytes)
{
    if (bytes < 0)
    {
        DeviceBytes.fetch_sub((u64)-bytes, std::memory_order_relaxed);
        return;
    }
    const u64 now = DeviceBytes.fetch_add((u64)bytes, std::memory_order_relaxed) + (u64)bytes;
    u64 peak = DeviceBytesPeak.load(std::memory_order_relaxed);
    while (now > peak && !DeviceBytesPeak.compare_exchange_weak(peak, now, std::memory_order_relaxed)) {}
}
std::atomic<u64> WarmPassesRun {0};

void SetThreadStartHook(ThreadStartHook hook)
{
    StartHook.store(hook, std::memory_order_release);
}

static void ThreadStarted(const char* name)
{
#if defined(__linux__) || defined(__ANDROID__)
    pthread_setname_np(pthread_self(), name);
#endif
    if (ThreadStartHook h = StartHook.load(std::memory_order_acquire)) h(name);
}

void RendererThreadStarted(const char* name)
{
    ThreadStarted(name);
}

#define MELONDS_VK_DEFINE(name) PFN_##name name = nullptr;
MELONDS_VK_GLOBAL_FUNCS(MELONDS_VK_DEFINE)
MELONDS_VK_INSTANCE_FUNCS(MELONDS_VK_DEFINE)
MELONDS_VK_DEVICE_FUNCS(MELONDS_VK_DEFINE)
MELONDS_VK_OPTIONAL_DEVICE_FUNCS(MELONDS_VK_DEFINE)
#undef MELONDS_VK_DEFINE

static PFN_vkGetInstanceProcAddr GetInstanceProcAddr = nullptr;

// layout every view is sampled in, so descriptor writes can name it
static std::mutex ViewLayoutLock;
static std::unordered_map<VkImageView, VkImageLayout> ViewLayouts;

static void RegisterView(VkImageView view, VkImageLayout layout)
{
    if (view == VK_NULL_HANDLE) return;
    std::lock_guard<std::mutex> lock(ViewLayoutLock);
    ViewLayouts[view] = layout;
}

static void UnregisterView(VkImageView view)
{
    if (view == VK_NULL_HANDLE) return;
    std::lock_guard<std::mutex> lock(ViewLayoutLock);
    ViewLayouts.erase(view);
}

static VkImageLayout SampledLayoutOf(VkImageView view)
{
    std::lock_guard<std::mutex> lock(ViewLayoutLock);
    auto it = ViewLayouts.find(view);
    if (it == ViewLayouts.end()) return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    return it->second;
}

const char* ResultString(VkResult res)
{
    switch (res)
    {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_EVENT_SET: return "VK_EVENT_SET";
    case VK_EVENT_RESET: return "VK_EVENT_RESET";
    case VK_INCOMPLETE: return "VK_INCOMPLETE";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
    case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
    case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
    case VK_ERROR_FRAGMENTED_POOL: return "VK_ERROR_FRAGMENTED_POOL";
    case VK_ERROR_UNKNOWN: return "VK_ERROR_UNKNOWN";
    case VK_ERROR_OUT_OF_POOL_MEMORY: return "VK_ERROR_OUT_OF_POOL_MEMORY";
    case VK_ERROR_INVALID_EXTERNAL_HANDLE: return "VK_ERROR_INVALID_EXTERNAL_HANDLE";
    case VK_ERROR_FRAGMENTATION: return "VK_ERROR_FRAGMENTATION";
    case VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS: return "VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS";
    case VK_PIPELINE_COMPILE_REQUIRED: return "VK_PIPELINE_COMPILE_REQUIRED";
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
    case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    default: return "VK_ERROR_(unknown)";
    }
}

static bool IsDepthFormat(VkFormat fmt)
{
    switch (fmt)
    {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D16_UNORM_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
        return true;
    default:
        return false;
    }
}

static bool HasStencilAspect(VkFormat fmt)
{
    switch (fmt)
    {
    case VK_FORMAT_S8_UINT:
    case VK_FORMAT_D16_UNORM_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
        return true;
    default:
        return false;
    }
}

static VkImageAspectFlags AspectOf(VkFormat fmt)
{
    VkImageAspectFlags ret = 0;
    if (IsDepthFormat(fmt)) ret |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (HasStencilAspect(fmt)) ret |= VK_IMAGE_ASPECT_STENCIL_BIT;
    if (!ret) ret = VK_IMAGE_ASPECT_COLOR_BIT;
    return ret;
}

static bool HasExtension(const std::vector<VkExtensionProperties>& list, const char* name)
{
    for (const VkExtensionProperties& e : list)
        if (!strcmp(e.extensionName, name)) return true;
    return false;
}

// ---- Context ----------------------------------------------------------------

bool Context::LoadInstance(PFN_vkGetInstanceProcAddr gipa)
{
    GetInstanceProcAddr = gipa;
    if (!gipa) return false;

    if (Instance == VK_NULL_HANDLE)
    {
        bool ok = true;
#define MELONDS_VK_LOAD(name) \
        name = (PFN_##name)gipa(VK_NULL_HANDLE, #name); \
        if (!name) { Log(LogLevel::Error, "Vulkan: missing global function %s\n", #name); ok = false; }
        MELONDS_VK_GLOBAL_FUNCS(MELONDS_VK_LOAD)
#undef MELONDS_VK_LOAD
        return ok;
    }

    bool ok = true;
#define MELONDS_VK_LOAD(name) \
    name = (PFN_##name)gipa(Instance, #name); \
    if (!name) { Log(LogLevel::Error, "Vulkan: missing instance function %s\n", #name); ok = false; }
    MELONDS_VK_INSTANCE_FUNCS(MELONDS_VK_LOAD)
#undef MELONDS_VK_LOAD
    return ok;
}

// core name first, then the extension promoted names
static PFN_vkVoidFunction LoadDeviceFunc(VkDevice dev, const char* name)
{
    PFN_vkVoidFunction fn = vkGetDeviceProcAddr(dev, name);
    if (fn) return fn;
    std::string n(name);
    fn = vkGetDeviceProcAddr(dev, (n + "KHR").c_str());
    if (fn) return fn;
    return vkGetDeviceProcAddr(dev, (n + "EXT").c_str());
}

bool Context::LoadDevice()
{
    bool ok = true;
#define MELONDS_VK_LOAD(name) \
    name = (PFN_##name)LoadDeviceFunc(Device, #name); \
    if (!name) { Log(LogLevel::Error, "Vulkan: missing device function %s\n", #name); ok = false; }
    MELONDS_VK_DEVICE_FUNCS(MELONDS_VK_LOAD)
#undef MELONDS_VK_LOAD

#define MELONDS_VK_LOAD(name) name = (PFN_##name)vkGetDeviceProcAddr(Device, #name);
    MELONDS_VK_OPTIONAL_DEVICE_FUNCS(MELONDS_VK_LOAD)
#undef MELONDS_VK_LOAD
    return ok;
}

void Context::QueryDevice()
{
    vkGetPhysicalDeviceProperties(Phys, &Props);
    vkGetPhysicalDeviceMemoryProperties(Phys, &MemProps);
    Log(LogLevel::Info, "Vulkan: %s, API %u.%u.%u\n", Props.deviceName,
        VK_API_VERSION_MAJOR(Props.apiVersion), VK_API_VERSION_MINOR(Props.apiVersion),
        VK_API_VERSION_PATCH(Props.apiVersion));
    QueryAreaGranularity();
}

void Context::QueryAreaGranularity()
{
    // asked of a one-attachment render pass like the passes into the scanout
    // images and the renderer's colour targets (RGBA8, one sample)
    AreaGranularity = {1, 1};
    VkAttachmentDescription att {};
    att.format = VK_FORMAT_R8G8B8A8_UNORM;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference ref {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub {};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkRenderPassCreateInfo ci {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = 1;
    ci.pAttachments = &att;
    ci.subpassCount = 1;
    ci.pSubpasses = &sub;
    VkRenderPass rp = VK_NULL_HANDLE;
    if (vkCreateRenderPass(Device, &ci, nullptr, &rp) != VK_SUCCESS || !rp)
        return;
    VkExtent2D g {1, 1};
    vkGetRenderAreaGranularity(Device, rp, &g);
    vkDestroyRenderPass(Device, rp, nullptr);
    // (a power of two up to a tile, or no constraint)
    auto sane = [](u32 v) { return v >= 1 && v <= 256 && (v & (v - 1)) == 0; };
    if (sane(g.width) && sane(g.height))
        AreaGranularity = g;
    Log(LogLevel::Info, "Vulkan: render area granularity %ux%u\n", g.width, g.height);
}

VkRect2D AlignRenderArea(const Context& ctx, const VkRect2D& area, u32 w, u32 h)
{
    const u32 gw = ctx.AreaGranularity.width, gh = ctx.AreaGranularity.height;
    if (gw <= 1 && gh <= 1)
        return area;
    const u32 x0 = (u32)std::max(area.offset.x, 0), y0 = (u32)std::max(area.offset.y, 0);
    const u32 x1 = std::min(x0 + area.extent.width, w), y1 = std::min(y0 + area.extent.height, h);
    if (x1 <= x0 || y1 <= y0)
        return area;
    const u32 ax0 = x0 / gw * gw, ay0 = y0 / gh * gh;
    const u32 ax1 = std::min((x1 + gw - 1) / gw * gw, w), ay1 = std::min((y1 + gh - 1) / gh * gh, h);
    return {{(s32)ax0, (s32)ay0}, {ax1 - ax0, ay1 - ay0}};
}

bool Context::InitOwned(PFN_vkGetInstanceProcAddr gipa,
                        const std::vector<const char*>& instanceExts,
                        const std::vector<const char*>& deviceExts,
                        bool validation)
{
    Destroy();
    if (!LoadInstance(gipa)) return false;

    std::vector<const char*> layers;
    if (validation)
    {
        u32 n = 0;
        vkEnumerateInstanceLayerProperties(&n, nullptr);
        std::vector<VkLayerProperties> lp(n);
        vkEnumerateInstanceLayerProperties(&n, lp.data());
        for (const VkLayerProperties& l : lp)
        {
            if (!strcmp(l.layerName, "VK_LAYER_KHRONOS_validation"))
            {
                layers.push_back("VK_LAYER_KHRONOS_validation");
                break;
            }
        }
        if (layers.empty())
            Log(LogLevel::Warn, "Vulkan: validation requested but the layer is not present\n");
    }

    VkApplicationInfo app {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "melonDS";
    app.pEngineName = "melonDS";
    app.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo ici {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledLayerCount = (u32)layers.size();
    ici.ppEnabledLayerNames = layers.data();
    ici.enabledExtensionCount = (u32)instanceExts.size();
    ici.ppEnabledExtensionNames = instanceExts.data();

    VkResult res = vkCreateInstance(&ici, nullptr, &Instance);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: vkCreateInstance failed: %s\n", ResultString(res));
        Instance = VK_NULL_HANDLE;
        return false;
    }
    OwnsDevice = true;
    if (!LoadInstance(gipa)) { Destroy(); return false; }

    // first physical device with a graphics queue
    u32 ndev = 0;
    vkEnumeratePhysicalDevices(Instance, &ndev, nullptr);
    std::vector<VkPhysicalDevice> devs(ndev);
    vkEnumeratePhysicalDevices(Instance, &ndev, devs.data());
    Phys = VK_NULL_HANDLE;
    for (VkPhysicalDevice d : devs)
    {
        u32 nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &nq, nullptr);
        std::vector<VkQueueFamilyProperties> qf(nq);
        vkGetPhysicalDeviceQueueFamilyProperties(d, &nq, qf.data());
        for (u32 i = 0; i < nq; i++)
        {
            if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
            {
                Phys = d;
                QueueFamily = i;
                break;
            }
        }
        if (Phys) break;
    }
    if (!Phys)
    {
        Log(LogLevel::Error, "Vulkan: no device with a graphics queue\n");
        Destroy();
        return false;
    }

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(Phys, &props);
    bool core13 = props.apiVersion >= VK_API_VERSION_1_3;
    bool core12 = props.apiVersion >= VK_API_VERSION_1_2;

    u32 next = 0;
    vkEnumerateDeviceExtensionProperties(Phys, nullptr, &next, nullptr);
    std::vector<VkExtensionProperties> avail(next);
    vkEnumerateDeviceExtensionProperties(Phys, nullptr, &next, avail.data());

    std::vector<const char*> exts = deviceExts;
    auto addExt = [&](const char* name) -> bool
    {
        if (!HasExtension(avail, name)) return false;
        for (const char* e : exts) if (!strcmp(e, name)) return true;
        exts.push_back(name);
        return true;
    };

    // feature query chain
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    VkPhysicalDeviceVulkan13Features f13 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceDynamicRenderingFeatures fdr {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    VkPhysicalDeviceSynchronization2Features fs2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
    VkPhysicalDeviceTimelineSemaphoreFeatures fts {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};

    bool haveEDS3 = HasExtension(avail, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
    // KHR and EXT line rasterization share the structure type values
    const char* lineExt = nullptr;
    if (HasExtension(avail, "VK_KHR_line_rasterization")) lineExt = "VK_KHR_line_rasterization";
    else if (HasExtension(avail, VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME)) lineExt = VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME;
    VkPhysicalDeviceLineRasterizationFeaturesEXT flr {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT};

    void* chain = nullptr;
    if (core13)
    {
        f13.pNext = chain; chain = &f13;
        f12.pNext = chain; chain = &f12;
    }
    else
    {
        if (!addExt(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME) ||
            !addExt(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME))
        {
            Log(LogLevel::Error, "Vulkan: device lacks dynamic rendering or synchronization2\n");
            Destroy();
            return false;
        }
        if (!core12 && !addExt(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME))
        {
            Log(LogLevel::Error, "Vulkan: device lacks timeline semaphores\n");
            Destroy();
            return false;
        }
        // extended dynamic state (stencil op, depth compare) is core 1.3 only
        if (!addExt(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME))
        {
            Log(LogLevel::Error, "Vulkan: device lacks extended dynamic state\n");
            Destroy();
            return false;
        }
        fdr.pNext = chain; chain = &fdr;
        fs2.pNext = chain; chain = &fs2;
        fts.pNext = chain; chain = &fts;
    }
    if (haveEDS3)
    {
        eds3.pNext = chain; chain = &eds3;
    }
    if (lineExt)
    {
        flr.pNext = chain; chain = &flr;
    }

    VkPhysicalDeviceFeatures2 feats {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    feats.pNext = chain;
    vkGetPhysicalDeviceFeatures2(Phys, &feats);

    bool dynRender = core13 ? f13.dynamicRendering : fdr.dynamicRendering;
    bool sync2 = core13 ? f13.synchronization2 : fs2.synchronization2;
    bool timeline = core13 ? f12.timelineSemaphore : fts.timelineSemaphore;
    if (!dynRender || !sync2 || !timeline)
    {
        Log(LogLevel::Error, "Vulkan: missing features (dynamicRendering %d, synchronization2 %d, timelineSemaphore %d)\n",
            dynRender, sync2, timeline);
        Destroy();
        return false;
    }

    // enable only what we need: rebuild the chain with the wanted bits
    VkPhysicalDeviceVulkan13Features e13 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features e12 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceDynamicRenderingFeatures edr {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    VkPhysicalDeviceSynchronization2Features es2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
    VkPhysicalDeviceTimelineSemaphoreFeatures ets {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eeds3 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eeds {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};

    void* echain = nullptr;
    if (core13)
    {
        e13.dynamicRendering = VK_TRUE;
        e13.synchronization2 = VK_TRUE;
        e12.timelineSemaphore = VK_TRUE;
        e12.hostQueryReset = f12.hostQueryReset;
        HasHostQueryReset = f12.hostQueryReset;
        e13.pNext = echain; echain = &e13;
        e12.pNext = echain; echain = &e12;
    }
    else
    {
        edr.dynamicRendering = VK_TRUE;
        es2.synchronization2 = VK_TRUE;
        ets.timelineSemaphore = VK_TRUE;
        eeds.extendedDynamicState = VK_TRUE;
        edr.pNext = echain; echain = &edr;
        es2.pNext = echain; echain = &es2;
        ets.pNext = echain; echain = &ets;
        eeds.pNext = echain; echain = &eeds;
    }

    bool wantEDS3 = haveEDS3 && eds3.extendedDynamicState3ColorWriteMask;
    if (wantEDS3)
    {
        addExt(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
        eeds3.extendedDynamicState3ColorWriteMask = VK_TRUE;
        eeds3.pNext = echain; echain = &eeds3;
    }

    VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT ero {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT};
    HasRasterOrderColor = false;
    if (HasExtension(avail, VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME))
    {
        VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT q {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT};
        VkPhysicalDeviceFeatures2 f2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        f2.pNext = &q;
        vkGetPhysicalDeviceFeatures2(Phys, &f2);
        if (q.rasterizationOrderColorAttachmentAccess)
        {
            addExt(VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME);
            ero.rasterizationOrderColorAttachmentAccess = VK_TRUE;
            ero.pNext = echain; echain = &ero;
            HasRasterOrderColor = true;
        }
    }

    VkPhysicalDeviceLineRasterizationFeaturesEXT elr {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT};
    HasBresenhamLines = false;
    if (lineExt && flr.bresenhamLines)
    {
        addExt(lineExt);
        elr.bresenhamLines = VK_TRUE;
        elr.pNext = echain; echain = &elr;
        HasBresenhamLines = true;
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = QueueFamily;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkDeviceCreateInfo dci {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = echain;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = (u32)exts.size();
    dci.ppEnabledExtensionNames = exts.data();

    res = vkCreateDevice(Phys, &dci, nullptr, &Device);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: vkCreateDevice failed: %s\n", ResultString(res));
        Device = VK_NULL_HANDLE;
        Destroy();
        return false;
    }

    if (!LoadDevice()) { Destroy(); return false; }
    vkGetDeviceQueue(Device, QueueFamily, 0, &Queue);
    QueryDevice();

    HasEDS3ColorWriteMask = wantEDS3 && vkCmdSetColorWriteMaskEXT != nullptr;
    return true;
}

bool Context::InitExternal(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice phys,
                           VkDevice device, u32 queueFamily, u32 queueIndex)
{
    Destroy();
    if (!LoadInstance(gipa)) return false;

    Instance = instance;
    Phys = phys;
    Device = device;
    QueueFamily = queueFamily;
    OwnsDevice = false;

    if (!LoadInstance(gipa) || !LoadDevice())
    {
        Instance = VK_NULL_HANDLE; Phys = VK_NULL_HANDLE; Device = VK_NULL_HANDLE;
        return false;
    }
    vkGetDeviceQueue(Device, QueueFamily, queueIndex, &Queue);
    QueryDevice();

    // we cannot know which extensions the frontend enabled
    HasEDS3ColorWriteMask = false;
    return true;
}

void Context::Destroy()
{
    if (OwnsDevice)
    {
        if (Device != VK_NULL_HANDLE)
        {
            vkDeviceWaitIdle(Device);
            vkDestroyDevice(Device, nullptr);
        }
        if (Instance != VK_NULL_HANDLE)
            vkDestroyInstance(Instance, nullptr);
    }
    Instance = VK_NULL_HANDLE;
    Phys = VK_NULL_HANDLE;
    Device = VK_NULL_HANDLE;
    Queue = VK_NULL_HANDLE;
    OwnsDevice = false;
    HasEDS3ColorWriteMask = false;
}

int Context::FindMemoryType(u32 typeBits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) const
{
    int fallback = -1;
    for (u32 i = 0; i < MemProps.memoryTypeCount; i++)
    {
        if (!(typeBits & (1u << i))) continue;
        VkMemoryPropertyFlags f = MemProps.memoryTypes[i].propertyFlags;
        if ((f & want) != want) continue;
        if (!(f & avoid)) return (int)i;
        if (fallback < 0) fallback = (int)i;
    }
    return fallback;
}

bool Context::FormatSupports(VkFormat fmt, VkFormatFeatureFlags optimalFeatures) const
{
    VkFormatProperties fp {};
    vkGetPhysicalDeviceFormatProperties(Phys, fmt, &fp);
    return (fp.optimalTilingFeatures & optimalFeatures) == optimalFeatures;
}

// ---- PassDesc ---------------------------------------------------------------

bool PassDesc::operator==(const PassDesc& o) const
{
    if (NumColor != o.NumColor || Depth != o.Depth || RenderPass != o.RenderPass || Framebuffer != o.Framebuffer) return false;
    for (int i = 0; i < NumColor; i++)
    {
        if (Color[i] != o.Color[i] || ColorLayer[i] != o.ColorLayer[i]) return false;
    }
    return Area.offset.x == o.Area.offset.x && Area.offset.y == o.Area.offset.y &&
           Area.extent.width == o.Area.extent.width && Area.extent.height == o.Area.extent.height;
}

// ---- Scheduler --------------------------------------------------------------

// Command buffers in rotation. Recording into one waits until the GPU is done
// with its last use, so the count is also how far the emulation may run ahead
// of the GPU in submissions. With 8, and about six submissions a frame in
// Golden Sun's in-game scenes, the emulation thread sat at the VBlank of every
// heavy frame until the GPU had drawn that frame's 3D scene (10 ms, as much
// blocked time as the capture read back): nothing waits on the GPU for a slot
// with 24, and how far ahead the emulation runs is the frame pacer's business
// (one frame in flight). MELONDS_VK_SLOTS=<4..64>
static const int kNumSlotsDefault = 24;
static int NumSlots()
{
    const char* e = getenv("MELONDS_VK_SLOTS");
    const int n = e ? atoi(e) : kNumSlotsDefault;
    return n < 4 ? 4 : n > 64 ? 64 : n;
}

Scheduler::Scheduler(Context& ctx) : Ctx(ctx)
{
}

Scheduler::~Scheduler()
{
    Shutdown();
}

bool Scheduler::Init(VkDeviceSize streamSize)
{
    Shutdown();

    VkSemaphoreTypeCreateInfo sti {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    sti.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    sti.initialValue = 0;
    VkSemaphoreCreateInfo sci {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    sci.pNext = &sti;
    VkResult res = vkCreateSemaphore(Ctx.Device, &sci, nullptr, &Timeline);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: timeline semaphore creation failed: %s\n", ResultString(res));
        Timeline = VK_NULL_HANDLE;
        return false;
    }
    CurTick = 1;
    DoneTick = 0;

    Slots.resize(NumSlots());
    for (Slot& s : Slots)
    {
        VkCommandPoolCreateInfo pci {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pci.queueFamilyIndex = Ctx.QueueFamily;
        res = vkCreateCommandPool(Ctx.Device, &pci, nullptr, &s.Pool);
        if (res != VK_SUCCESS)
        {
            Log(LogLevel::Error, "Vulkan: command pool creation failed: %s\n", ResultString(res));
            s.Pool = VK_NULL_HANDLE;
            Shutdown();
            return false;
        }
        VkCommandBufferAllocateInfo cai {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = s.Pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        res = vkAllocateCommandBuffers(Ctx.Device, &cai, &s.Cb);
        if (res != VK_SUCCESS)
        {
            Log(LogLevel::Error, "Vulkan: command buffer allocation failed: %s\n", ResultString(res));
            Shutdown();
            return false;
        }
        s.Tick = 0;
    }
    const char* tracePath = getenv("MELONDS_VK_TRACE");
    if (tracePath && *tracePath)
    {
        const char* tm = getenv("MELONDS_VK_TRACE_EVENTS");
        Trace::Enable(tracePath, tm ? (size_t)atol(tm) : (size_t)600000);
        Trace::SetTimestampPeriod(Ctx.Props.limits.timestampPeriod);
        if (Trace::Enabled && !getenv("MELONDS_VK_PROFILE")) setenv("MELONDS_VK_PROFILE", "100000000", 1);
    }
    if (const char* prof = getenv("MELONDS_VK_PROFILE"))
    {
        Profile = true;
        int every = atoi(prof);
        if (every > 1) ProfileEvery = (u32)every;
        for (Slot& s : Slots)
        {
            VkQueryPoolCreateInfo qci {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qci.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qci.queryCount = 4096;
            if (vkCreateQueryPool(Ctx.Device, &qci, nullptr, &s.Queries) != VK_SUCCESS)
            {
                s.Queries = VK_NULL_HANDLE;
                Profile = false;
            }
            // a new pool is undefined until reset: the first recording resets all of it
            s.UsedQueries = 4094;
        }
        Log(LogLevel::Info, "Vulkan: pass profiling %s (report every %u submits)\n", Profile ? "on" : "unavailable", ProfileEvery);
    }
    CurSlot = 0;
    Recording = false;

    // the ring size stays a multiple of every alignment we hand out
    streamSize = (streamSize + 4095) & ~(VkDeviceSize)4095;
    if (!CreateBuffer(Ring, streamSize,
                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                      true))
    {
        Log(LogLevel::Error, "Vulkan: stream ring allocation failed\n");
        Shutdown();
        return false;
    }
    RingHead = 0;
    RingTail = 0;
    RingMarks.clear();
    PassActive = false;
    R.Invalidate();

    // command recording and submission on a worker thread unless
    // MELONDS_VK_WORKER=0 (inline, for comparisons)
    if (Trace::Enabled) TraceCalibrate();
    const char* w = getenv("MELONDS_VK_WORKER");
    if (!w || atoi(w) != 0) StartWorker();
    Log(LogLevel::Info, "Vulkan: render worker %s\n", Worker ? "on" : "off");
    return true;
}

void Scheduler::Shutdown()
{
    if (Ctx.Device == VK_NULL_HANDLE) return;
    if (Timeline == VK_NULL_HANDLE && Slots.empty() && !Ring.Buf) return;

    if (Recording)
    {
        // drop the unsubmitted work
        bool pass = PassActive;
        Record([pass](VkCommandBuffer cb)
        {
            if (pass) vkCmdEndRendering(cb);
            vkEndCommandBuffer(cb);
        });
        Recording = false;
        PassActive = false;
    }
    StopWorker();
    vkDeviceWaitIdle(Ctx.Device);
    if (Trace::Enabled)
    {
        for (Slot& s : Slots) if (Profile && s.Tick) ProfileCollect(s);
        TraceCalibrate();
        Trace::Dump();
    }

    while (!DeferredList.empty())
    {
        std::function<void()> fn = std::move(DeferredList.front().second);
        DeferredList.pop_front();
        fn();
    }

    for (Slot& s : Slots)
    {
        if (s.Pool) vkDestroyCommandPool(Ctx.Device, s.Pool, nullptr);
        if (s.Queries) vkDestroyQueryPool(Ctx.Device, s.Queries, nullptr);
    }
    Slots.clear();

    if (Ring.Buf)
    {
        if (Ring.Map) vkUnmapMemory(Ctx.Device, Ring.Mem);
        vkDestroyBuffer(Ctx.Device, Ring.Buf, nullptr);
        vkFreeMemory(Ctx.Device, Ring.Mem, nullptr);
        Ring = Buffer();
    }
    RingMarks.clear();
    RingHead = RingTail = 0;

    if (Timeline) vkDestroySemaphore(Ctx.Device, Timeline, nullptr);
    Timeline = VK_NULL_HANDLE;

    PendingImageBarriers.clear();
    PendingMemBarriers.clear();
}

void Scheduler::CheckOwner(const char* what) const
{
    if (Lent.load(std::memory_order_acquire) && !pthread_equal(Borrower, pthread_self()))
    {
        Log(LogLevel::Error, "Vulkan: %s from a thread that does not own the scheduler\n", what);
        abort();
    }
}

void Scheduler::Begin()
{
    if (OwnerCheck) CheckOwner("Begin");
    if (Recording) return;
    Slot& s = Slots[CurSlot];
    if (s.Tick) { int wr = WaitReason; WaitReason = 3; Wait(s.Tick); WaitReason = wr; }
    if (Profile) ProfileCollect(s);

    Recording = true;
    s.Tick = CurTick;
    R.Invalidate();
    VkCommandPool pool = s.Pool;
    VkQueryPool queries = Profile ? s.Queries : VK_NULL_HANDLE;
    // the slot's previous work is done (waited above): its queries can be
    // reset on the host; without the feature only the written range is
    // reset in the command buffer (a full 4096 reset is one GPU job per
    // query on some drivers, milliseconds in front of every submission)
    const bool hostReset = queries && Ctx.HasHostQueryReset;
    if (hostReset)
    {
        if (s.UsedQueries) vkResetQueryPool(Ctx.Device, queries, 0, s.UsedQueries);
        vkResetQueryPool(Ctx.Device, queries, 4094, 2);
    }
    const u32 usedQueries = s.UsedQueries;
    Record([pool, queries, hostReset, usedQueries, dev = Ctx.Device](VkCommandBuffer cb)
    {
        vkResetCommandPool(dev, pool, 0);
        VkCommandBufferBeginInfo bi {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cb, &bi);
        if (queries && !hostReset)
        {
            if (usedQueries) vkCmdResetQueryPool(cb, queries, 0, usedQueries);
            vkCmdResetQueryPool(cb, queries, 4094, 2);
        }
        if (queries && Trace::Enabled) vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, queries, 4094);
    });
    if (Profile)
    {
        s.NumQueries = 0;
        s.QueryLabels.clear();
    }
}

VkCommandBuffer Scheduler::Cmd()
{
    Begin();
    SyncWorker();
    // the caller may change any state
    R.Invalidate();
    return Slots[CurSlot].Cb;
}

u64 Scheduler::Submit(VkSemaphore waitSem, VkPipelineStageFlags2 waitStage, VkSemaphore signalSem, bool waitSignal)
{
    Begin();
    EndPass();
    FlushBarriers();

    u64 tick = CurTick;
    VkSemaphore timeline = Timeline;
    VkQueue queue = Ctx.Queue;
    VkDevice dev = Ctx.Device;
    std::atomic<u64>* submitted = &SubmittedTick;
    VkQueryPool traceQueries = (Profile && Trace::Enabled) ? Slots[CurSlot].Queries : VK_NULL_HANDLE;
    Trace::Event(Trace::SubmitCall, (s64)tick, Trace::CurLine);
    Record([=](VkCommandBuffer cb)
    {
        if (traceQueries) vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, traceQueries, 4095);
        vkEndCommandBuffer(cb);

        VkCommandBufferSubmitInfo cbi {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        cbi.commandBuffer = cb;

        VkSemaphoreSubmitInfo waitInfo {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        waitInfo.semaphore = waitSem;
        waitInfo.stageMask = waitStage ? waitStage : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

        VkSemaphoreSubmitInfo sigInfo[2] {};
        sigInfo[0].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        sigInfo[0].semaphore = timeline;
        sigInfo[0].value = tick;
        sigInfo[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        u32 nsig = 1;
        if (signalSem != VK_NULL_HANDLE)
        {
            sigInfo[1].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            sigInfo[1].semaphore = signalSem;
            sigInfo[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            nsig = 2;
        }

        VkSubmitInfo2 si {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        si.waitSemaphoreInfoCount = waitSem != VK_NULL_HANDLE ? 1 : 0;
        si.pWaitSemaphoreInfos = &waitInfo;
        si.commandBufferInfoCount = 1;
        si.pCommandBufferInfos = &cbi;
        si.signalSemaphoreInfoCount = nsig;
        si.pSignalSemaphoreInfos = sigInfo;

        const s64 ts0 = Trace::On ? Trace::NowNs() : 0;
        VkResult res = vkQueueSubmit2(queue, 1, &si, VK_NULL_HANDLE);
        Trace::Event(Trace::WorkerSubmit, (s64)tick, ts0);
        if (res != VK_SUCCESS)
        {
            Log(LogLevel::Error, "Vulkan: vkQueueSubmit2 failed: %s\n", ResultString(res));
            // nothing will signal this tick; Wait() falls back to a device wait
            vkDeviceWaitIdle(dev);
        }
        {
            std::lock_guard<std::mutex> lock(WorkerMutex);
            submitted->store(tick, std::memory_order_release);
        }
        WorkerSubmitted.notify_all();
    });
    // hand the finished command buffer to the worker right away; a caller
    // signalling its own semaphore may export it (a sync file needs a pending
    // signal), so that submission has to be on the queue when we return
    if (Worker)
    {
        if (signalSem != VK_NULL_HANDLE && waitSignal) SyncWorker();
        else Dispatch();
    }

    RingMarks.push_back(std::make_pair(tick, RingHead));
    Recording = false;
    CurSlot = (CurSlot + 1) % (int)Slots.size();
    CurTick++;
    return tick;
}

// ---- render worker ----------------------------------------------------------

void Scheduler::StartWorker()
{
    if (Worker) return;
    WorkerQuit = false;
    WorkerBusy = false;
    SubmittedTick.store(CurTick - 1);
    Cur = new Chunk();
    Cur->Data = new u8[kChunkSize];
    Worker = true;
    WorkerThread = std::thread([this] { WorkerMain(); });
}

void Scheduler::StopWorker()
{
    if (!Worker) return;
    SyncWorker();
    {
        std::lock_guard<std::mutex> lock(WorkerMutex);
        WorkerQuit = true;
    }
    WorkerWake.notify_one();
    WorkerThread.join();
    Worker = false;
    for (Chunk* c : FreeChunks) { delete[] c->Data; delete c; }
    FreeChunks.clear();
    if (Cur) { delete[] Cur->Data; delete Cur; Cur = nullptr; }
}

void Scheduler::RunChunk(Chunk* c)
{
    size_t off = 0;
    while (off < c->Used)
    {
        Entry* e = (Entry*)(c->Data + off);
        if (e->Exec) e->Exec((u8*)e + sizeof(Entry), e->Cb);
        off += e->Size;
    }
    c->Used = 0;
    c->Count = 0;
}

void Scheduler::WorkerMain()
{
    ThreadStarted("mn-vkworker");
    std::unique_lock<std::mutex> lock(WorkerMutex);
    for (;;)
    {
        while (WorkerQueue.empty() && !WorkerQuit)
            WorkerWake.wait(lock);
        if (WorkerQueue.empty()) break;
        Chunk* c = WorkerQueue.front();
        WorkerQueue.pop_front();
        WorkerBusy = true;
        lock.unlock();
        const s64 tc0 = Trace::On ? Trace::NowNs() : 0;
        const u32 cnt = c->Count;
        RunChunk(c);
        Trace::Event(Trace::ChunkRun, tc0, cnt);
        lock.lock();
        FreeChunks.push_back(c);
        WorkerBusy = false;
        if (WorkerQueue.empty()) WorkerIdle.notify_all();
    }
}

void Scheduler::Dispatch()
{
    if (!Worker || !Cur->Used) return;
    Chunk* next = nullptr;
    bool wake;
    {
        std::lock_guard<std::mutex> lock(WorkerMutex);
        wake = WorkerQueue.empty() && !WorkerBusy;
        WorkerQueue.push_back(Cur);
        if (!FreeChunks.empty())
        {
            next = FreeChunks.back();
            FreeChunks.pop_back();
        }
    }
    if (wake) WorkerWake.notify_one();
    if (!next)
    {
        next = new Chunk();
        next->Data = new u8[kChunkSize];
    }
    Cur = next;
}

void Scheduler::SyncWorker()
{
    if (!Worker) return;
    Dispatch();
    const s64 t0 = Trace::On ? Trace::NowNs() : 0;
    {
        std::unique_lock<std::mutex> lock(WorkerMutex);
        while (!WorkerQueue.empty() || WorkerBusy)
            WorkerIdle.wait(lock);
    }
    Trace::Event(Trace::SyncWorker, t0);
}

void Scheduler::WaitSubmitted(u64 tick)
{
    if (!Worker) return;
    Dispatch();
    const s64 t0 = Trace::On ? Trace::NowNs() : 0;
    {
        std::unique_lock<std::mutex> lock(WorkerMutex);
        while (SubmittedTick.load(std::memory_order_acquire) < tick)
            WorkerSubmitted.wait(lock);
    }
    Trace::Event(Trace::SyncWorker, t0);
}

void* Scheduler::Alloc(size_t bytes)
{
    if (OwnerCheck) CheckOwner("Alloc");
    bytes = (bytes + 15) & ~(size_t)15;
    if (bytes + sizeof(Entry) > kChunkSize)
    {
        Log(LogLevel::Error, "Vulkan: command of %zu bytes exceeds the chunk size\n", bytes);
        abort();
    }
    if (Cur->Used + bytes > kChunkSize) Dispatch();
    void* p = Cur->Data + Cur->Used;
    Cur->Used += bytes;
    return p;
}

void Scheduler::ReserveRecord(size_t bytes)
{
    if (!Worker) return;
    // room for the data, the command header and its callable
    bytes = ((bytes + 15) & ~(size_t)15) + 256;
    if (Cur->Used + bytes > kChunkSize) Dispatch();
}

bool Scheduler::IsDoneShared(u64 tick) const
{
    u64 val = 0;
    return vkGetSemaphoreCounterValue(Ctx.Device, Timeline, &val) == VK_SUCCESS && val >= tick;
}

bool Scheduler::WaitShared(u64 tick)
{
    if (IsDoneShared(tick)) return true;
    // its chunk is with the worker since its Submit(): nothing to dispatch
    if (Worker)
    {
        std::unique_lock<std::mutex> lock(WorkerMutex);
        while (SubmittedTick.load(std::memory_order_acquire) < tick)
            WorkerSubmitted.wait(lock);
    }
    VkSemaphoreWaitInfo wi {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    wi.semaphoreCount = 1;
    wi.pSemaphores = &Timeline;
    wi.pValues = &tick;
    const auto w0 = std::chrono::steady_clock::now();
    const bool ok = vkWaitSemaphores(Ctx.Device, &wi, UINT64_MAX) == VK_SUCCESS;
    SharedBlockedNs.fetch_add((u64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - w0).count(),
                              std::memory_order_relaxed);
    return ok;
}

bool Scheduler::IsDone(u64 tick)
{
    if (OwnerCheck) CheckOwner("IsDone");
    if (tick <= DoneTick) return true;
    u64 val = 0;
    if (vkGetSemaphoreCounterValue(Ctx.Device, Timeline, &val) == VK_SUCCESS && val > DoneTick)
    {
        DoneTick = val;
        RunDeferred();
    }
    return tick <= DoneTick;
}

void Scheduler::Wait(u64 tick)
{
    if (OwnerCheck) CheckOwner("Wait");
    if (tick <= DoneTick) return;
    // never wait for work that was not submitted yet
    if (tick >= CurTick)
    {
        if (Recording || tick == CurTick)
        {
            bool pass = PassActive;
            PassDesc p = CurPass;
            Submit();
            if (pass) BeginPass(p);
        }
        tick = std::min(tick, CurTick - 1);
        if (tick <= DoneTick) return;
    }

    // the worker may not have submitted it yet
    if (Worker && SubmittedTick.load(std::memory_order_acquire) < tick)
        WaitSubmitted(tick);

    if (!IsDone(tick))
    {
        VkSemaphoreWaitInfo wi {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wi.semaphoreCount = 1;
        wi.pSemaphores = &Timeline;
        wi.pValues = &tick;
        auto w0 = std::chrono::steady_clock::now();
        const s64 tw0 = Trace::On ? Trace::NowNs() : 0;
        VkResult res = vkWaitSemaphores(Ctx.Device, &wi, UINT64_MAX);
        Trace::Event(Trace::Wait, tw0, WaitReason, (s64)tick);
        // (not while another thread than the emulation thread records: its
        // waits do not hold the emulation up)
        if (CountBlocked)
            BlockedNs += (u64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - w0).count();
        if (Profile)
        {
            int r = WaitReason & 3;
            ProfWaitMs[r] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count();
            ProfWaitCount[r]++;
        }
        if (res != VK_SUCCESS)
        {
            Log(LogLevel::Error, "Vulkan: vkWaitSemaphores failed: %s\n", ResultString(res));
            // the device wait needs every queue idle on the host side, so
            // the worker must not be inside a submit
            if (Worker) SyncWorker();
            vkDeviceWaitIdle(Ctx.Device);
        }
        u64 val = 0;
        if (vkGetSemaphoreCounterValue(Ctx.Device, Timeline, &val) == VK_SUCCESS)
            DoneTick = std::max(DoneTick, val);
        DoneTick = std::max(DoneTick, tick);
        RunDeferred();
    }
}

void Scheduler::WaitIdle()
{
    if (Recording || !DeferredList.empty())
        Submit();
    Wait(CurTick - 1);
}

void Scheduler::Defer(std::function<void()>&& fn)
{
    DeferredList.push_back(std::make_pair(CurTick, std::move(fn)));
}

void Scheduler::RunDeferred()
{
    while (!RingMarks.empty() && RingMarks.front().first <= DoneTick)
    {
        RingTail = RingMarks.front().second;
        RingMarks.pop_front();
    }
    // callbacks are queued with nondecreasing ticks
    while (!DeferredList.empty() && DeferredList.front().first <= DoneTick)
    {
        std::function<void()> fn = std::move(DeferredList.front().second);
        DeferredList.pop_front();
        fn();
    }
}

static void MemLogRing(u64 used);

StreamAlloc Scheduler::Stream(VkDeviceSize size, VkDeviceSize align)
{
    if (OwnerCheck) CheckOwner("Stream");
    const VkDeviceSize ringSize = Ring.Size;
    if (size > ringSize)
    {
        Log(LogLevel::Error, "Vulkan: stream allocation of %llu bytes exceeds the ring (%llu)\n",
            (unsigned long long)size, (unsigned long long)ringSize);
        abort();
    }

    VkDeviceSize a = std::max<VkDeviceSize>(align, 4);
    a = std::max<VkDeviceSize>(a, Ctx.Props.limits.minUniformBufferOffsetAlignment);
    a = std::max<VkDeviceSize>(a, Ctx.Props.limits.optimalBufferCopyOffsetAlignment);

    u64 off = (RingHead + a - 1) / a * a;
    u64 phys = off % ringSize;
    if (phys + size > ringSize)
    {
        off += ringSize - phys;
        phys = 0;
    }

    if (off + size - RingTail > ringSize)
        MemLogRing(~(u64)0);
    while (off + size - RingTail > ringSize)
    {
        if (!RingMarks.empty())
        {
            { int wr = WaitReason; WaitReason = 2; Wait(RingMarks.front().first); WaitReason = wr; }
        }
        else
        {
            // the space is held by the command buffer being recorded
            bool pass = PassActive;
            PassDesc p = CurPass;
            u64 t = Submit();
            { int wr = WaitReason; WaitReason = 2; Wait(t); WaitReason = wr; }
            if (pass) BeginPass(p);
        }
        // Everything streamed so far is consumed (the tail caught up with the head): the
        // bytes skipped to the start of the next lap hold nothing either, so the whole ring
        // is free from off. Without this an allocation of more than half the ring whose
        // wrap padding plus its size exceeds the ring never fits however long it waits:
        // waiting moves the tail no further, and the loop submitted empty command buffers
        // for ever (an LCD effect tile of 845x845 texels, 5.7 MB of the 8 MB ring, on the
        // Duo Lite with per-screen scale: the menu froze changing the effect)
        if (RingTail == RingHead && RingMarks.empty() && off + size - RingTail > ringSize)
            RingTail = off;
    }

    RingHead = off + size;
    MemLogRing(RingHead - RingTail);
    StreamAlloc ret;
    ret.Offset = phys;
    ret.Ptr = Ring.Map + phys;
    return ret;
}

void Scheduler::Use(Image& img, VkImageLayout layout, VkPipelineStageFlags2 stage, VkAccessFlags2 access, bool write)
{
    if (OwnerCheck) CheckOwner("Use");
    if (img.General) layout = VK_IMAGE_LAYOUT_GENERAL;
    if (write) img.Serial = NextSerial();

    const VkAccessFlags2 readMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT |
        VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT |
        VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;

    // a read needs a barrier when the last write was not yet made visible
    // to these pipeline steps and accesses (a barrier only covers its own dst scope)
    bool unseen = (stage & ~img.VisibleStages) || (access & ~img.VisibleAccess);
    bool needed = img.Layout != layout || img.Written || (write && (img.Access & readMask)) ||
        (!write && img.WriteStages && unseen);
    if (!needed)
    {
        img.Stages |= stage;
        img.Access |= access;
        if (write)
        {
            img.Written = true;
            img.WriteStages = stage;
            img.WriteAccess = access;
            img.VisibleStages = 0;
            img.VisibleAccess = 0;
        }
        return;
    }

    if (PassActive) EndPass();

    VkImageMemoryBarrier2 b {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    bool layoutChange = img.Layout != layout;
    if (!write && !img.Written && !layoutChange && img.WriteStages)
    {
        // write already published to other stages: make it visible to this one
        b.srcStageMask = img.WriteStages;
        b.srcAccessMask = img.WriteAccess;
    }
    else
    {
        b.srcStageMask = img.Stages ? img.Stages : VK_PIPELINE_STAGE_2_NONE;
        b.srcAccessMask = img.Access;
    }
    b.dstStageMask = stage;
    b.dstAccessMask = access;
    b.oldLayout = img.Layout;
    b.newLayout = layout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img.Img;
    b.subresourceRange.aspectMask = img.Aspect;
    b.subresourceRange.baseMipLevel = 0;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.baseArrayLayer = 0;
    b.subresourceRange.layerCount = img.Layers;

    // an image already queued in this batch: fold into its barrier
    // would hide a hazard, so flush the earlier one first
    for (const VkImageMemoryBarrier2& pb : PendingImageBarriers)
    {
        if (pb.image == img.Img) { FlushBarriers(); break; }
    }
    PendingImageBarriers.push_back(b);

    if (write)
    {
        img.Stages = stage;
        img.Access = access;
        img.WriteStages = stage;
        img.WriteAccess = access;
        img.VisibleStages = 0;
        img.VisibleAccess = 0;
    }
    else if (layoutChange || img.Written)
    {
        // a layout transition (or the first read) publishes everything
        // before it to exactly this scope
        img.Stages = stage;
        img.Access = access;
        img.VisibleStages = stage;
        img.VisibleAccess = access;
    }
    else
    {
        img.Stages |= stage;
        img.Access |= access;
        img.VisibleStages |= stage;
        img.VisibleAccess |= access;
    }
    img.Layout = layout;
    img.Written = write;
}

void Scheduler::UseSampled(Image& img, VkPipelineStageFlags2 stage)
{
    VkImageLayout layout = (img.Aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
        ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
        : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    Use(img, layout, stage, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, false);
}

void Scheduler::UseTransferDst(Image& img)
{
    Use(img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT,
        VK_ACCESS_2_TRANSFER_WRITE_BIT, true);
    // transfers are recorded right after, outside any pass
    FlushBarriers();
}

void Scheduler::UseTransferSrc(Image& img)
{
    Use(img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT,
        VK_ACCESS_2_TRANSFER_READ_BIT, false);
    FlushBarriers();
}

void Scheduler::UseStorage(Image& img, bool write, VkPipelineStageFlags2 stage)
{
    VkAccessFlags2 access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    if (write) access |= VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    // storage images live in GENERAL; force the layout even for non General images
    Use(img, VK_IMAGE_LAYOUT_GENERAL, stage, access, write);
    if (stage & VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT) FlushBarriers();
}

void Scheduler::UseHostReadBuffer(VkBuffer buf)
{
    (void)buf;
    if (PassActive) EndPass();
    VkMemoryBarrier2 mb {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT;
    mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    PendingMemBarriers.push_back(mb);
    FlushBarriers();
}

void Scheduler::WaitForPrevious()
{
    VkMemoryBarrier2 mb {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = 0;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.dstAccessMask = 0;
    PendingMemBarriers.push_back(mb);
}

void Scheduler::FlushBarriers()
{
    if (PendingImageBarriers.empty() && PendingMemBarriers.empty()) return;
    // barriers are illegal inside dynamic rendering without self dependencies
    if (PassActive) EndPass();

    Begin();
    const u32 nmem = (u32)PendingMemBarriers.size();
    const u32 nimg = (u32)PendingImageBarriers.size();
    ReserveRecord(nmem * sizeof(VkMemoryBarrier2) + nimg * sizeof(VkImageMemoryBarrier2) + 32);
    const VkMemoryBarrier2* mem = CopyData(PendingMemBarriers.data(), nmem);
    const VkImageMemoryBarrier2* img = CopyData(PendingImageBarriers.data(), nimg);
    if (Worker)
    {
        Record([=](VkCommandBuffer cb)
        {
            VkDependencyInfo di {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            di.memoryBarrierCount = nmem;
            di.pMemoryBarriers = mem;
            di.imageMemoryBarrierCount = nimg;
            di.pImageMemoryBarriers = img;
            vkCmdPipelineBarrier2(cb, &di);
        });
    }
    else
    {
        VkDependencyInfo di {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        di.memoryBarrierCount = nmem;
        di.pMemoryBarriers = mem;
        di.imageMemoryBarrierCount = nimg;
        di.pImageMemoryBarriers = img;
        vkCmdPipelineBarrier2(Slots[CurSlot].Cb, &di);
    }

    PendingImageBarriers.clear();
    PendingMemBarriers.clear();
}

void Scheduler::BeginPass(const PassDesc& pass)
{
    if (PassActive && CurPass == pass && !pass.Clear) return;
    EndPass();

    const VkAccessFlags2 colorAccess = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    const VkAccessFlags2 depthAccess = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    const VkPipelineStageFlags2 depthStages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;

    if (pass.RenderPass)
    {
        // colour attachment 0 is also read as input attachment by the fragment shader
        Use(*pass.Color[0], VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
            colorAccess | VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT, true);
        Begin();
        FlushBarriers();

        VkQueryPool queries = VK_NULL_HANDLE;
        u32 query = 0;
        if (Profile)
        {
            Slot& s = Slots[CurSlot];
            if (s.NumQueries + 2 <= 4094)
            {
                queries = s.Queries;
                query = s.NumQueries;
                s.QueryLabels.push_back(PassLabel(pass));
            }
        }
        const VkRenderPass rp = pass.RenderPass;
        const VkFramebuffer fb = pass.Framebuffer;
        const VkRect2D area = pass.Area;
        Record([=](VkCommandBuffer cb)
        {
            VkRenderPassBeginInfo bi {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            bi.renderPass = rp;
            bi.framebuffer = fb;
            bi.renderArea = area;
            if (queries) vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, queries, query);
            vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
        });

        PassActive = true;
        CurPass = pass;
        return;
    }

    for (int i = 0; i < pass.NumColor; i++)
        Use(*pass.Color[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, colorAccess, true);
    if (pass.Depth)
        Use(*pass.Depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, depthStages, depthAccess, true);

    Begin();
    FlushBarriers();

    VkRenderingAttachmentInfo color[2] {};
    for (int i = 0; i < pass.NumColor; i++)
    {
        Image& img = *pass.Color[i];
        color[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        color[i].imageView = img.LayerViews.empty() ? img.View : img.LayerViews[pass.ColorLayer[i]];
        color[i].imageLayout = img.Layout;
        color[i].resolveMode = VK_RESOLVE_MODE_NONE;
        color[i].loadOp = pass.Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR :
                          pass.LoadDiscard ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD;
        color[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color[i].clearValue = pass.ClearValue[i];
    }

    VkRenderingAttachmentInfo depth {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    if (pass.Depth)
    {
        depth.imageView = pass.Depth->View;
        depth.imageLayout = pass.Depth->Layout;
        depth.resolveMode = VK_RESOLVE_MODE_NONE;
        depth.loadOp = pass.Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR :
                       pass.LoadDiscard ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth.clearValue = pass.ClearValue[2];
    }

    const VkRect2D area = pass.Area;
    const u32 ncolor = (u32)pass.NumColor;
    const bool hasDepth = pass.Depth && (pass.Depth->Aspect & VK_IMAGE_ASPECT_DEPTH_BIT);
    const bool hasStencil = pass.Depth && (pass.Depth->Aspect & VK_IMAGE_ASPECT_STENCIL_BIT);
    VkQueryPool queries = VK_NULL_HANDLE;
    u32 query = 0;
    if (Profile)
    {
        Slot& s = Slots[CurSlot];
        if (s.NumQueries + 2 <= 4094)
        {
            queries = s.Queries;
            query = s.NumQueries;
            s.QueryLabels.push_back(PassLabel(pass));
        }
    }
    Record([=](VkCommandBuffer cb)
    {
        VkRenderingAttachmentInfo c[2] = {color[0], color[1]};
        VkRenderingAttachmentInfo d = depth;
        VkRenderingInfo ri {VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = area;
        ri.layerCount = 1;
        ri.colorAttachmentCount = ncolor;
        ri.pColorAttachments = c;
        ri.pDepthAttachment = hasDepth ? &d : nullptr;
        ri.pStencilAttachment = hasStencil ? &d : nullptr;
        if (queries) vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, queries, query);
        vkCmdBeginRendering(cb, &ri);
    });

    PassActive = true;
    CurPass = pass;
}

void Scheduler::EndPass()
{
    if (!PassActive) return;
    PassActive = false;
    VkQueryPool queries = VK_NULL_HANDLE;
    u32 query = 0;
    if (Profile)
    {
        Slot& s = Slots[CurSlot];
        if (s.NumQueries + 2 <= 4094 && s.QueryLabels.size() * 2 == s.NumQueries + 2)
        {
            queries = s.Queries;
            query = s.NumQueries + 1;
            s.NumQueries += 2;
        }
    }
    const bool legacy = CurPass.RenderPass != VK_NULL_HANDLE;
    Record([=](VkCommandBuffer cb)
    {
        if (legacy)
            vkCmdEndRenderPass(cb);
        else
            vkCmdEndRendering(cb);
        if (queries) vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, queries, query);
    });
}

void Scheduler::Upload(Image& img, u32 layer, u32 x, u32 y, u32 w, u32 h, const void* data, u32 texelSize)
{
    if (!w || !h) return;
    EndPass();

    VkDeviceSize size = (VkDeviceSize)w * h * texelSize;

    // An image larger than the stream ring (a screen-sized effect tile on a big panel) goes up
    // in bands of whole rows of at most half the ring each, so Stream() can wait out the older
    // band while the next one is written. Anything that fits goes up in one copy as before.
    const VkDeviceSize rowBytes = (VkDeviceSize)w * texelSize;
    if (size > Ring.Size && h > 1)
    {
        const u32 band = (u32)std::max<VkDeviceSize>(1, (Ring.Size / 2) / rowBytes);
        if (rowBytes > Ring.Size)
        {
            Log(LogLevel::Error, "Vulkan: an upload row of %llu bytes exceeds the ring (%llu)\n",
                (unsigned long long)rowBytes, (unsigned long long)Ring.Size);
            abort();
        }
        for (u32 row = 0; row < h; row += band)
        {
            const u32 rows = std::min(band, h - row);
            Upload(img, layer, x, y + row, w, rows, (const u8*)data + (size_t)row * (size_t)rowBytes, texelSize);
        }
        return;
    }

    StreamAlloc s = Stream(size, std::max<u32>(texelSize, 4));
    memcpy(s.Ptr, data, (size_t)size);

    UseTransferDst(img);
    Begin();
    FlushBarriers();

    VkBufferImageCopy r {};
    r.bufferOffset = s.Offset;
    r.bufferRowLength = 0;
    r.bufferImageHeight = 0;
    r.imageSubresource.aspectMask = (img.Aspect & VK_IMAGE_ASPECT_COLOR_BIT) ? VK_IMAGE_ASPECT_COLOR_BIT
        : (img.Aspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
    r.imageSubresource.mipLevel = 0;
    r.imageSubresource.baseArrayLayer = layer;
    r.imageSubresource.layerCount = 1;
    r.imageOffset = {(int32_t)x, (int32_t)y, 0};
    r.imageExtent = {w, h, 1};
    R.CopyBufferToImage(Ring.Buf, img.Img, img.Layout, 1, &r);
}

// MELONDS_VK_MEMLOG=1: every device memory allocation with its size and
// the running total
static void MemLog(const char* what, VkDeviceSize bytes, u32 w, u32 h, u32 layers, int format)
{
    static const bool on = [] { const char* e = getenv("MELONDS_VK_MEMLOG"); return e && e[0] == '1'; }();
    if (!on) return;
    static std::atomic<u64> total {0};
    const u64 t = total.fetch_add(bytes) + bytes;
    Log(LogLevel::Info, "vkmem: %s %ux%ux%u fmt %d %llu KiB, total %llu KiB\n", what, w, h, layers, format,
        (unsigned long long)(bytes >> 10), (unsigned long long)(t >> 10));
}

static void MemLogRing(u64 used)
{
    static const bool on = [] { const char* e = getenv("MELONDS_VK_MEMLOG"); return e && e[0] == '1'; }();
    static u64 high = 0;
    if (!on) return;
    if (used == ~(u64)0)
    {
        Log(LogLevel::Info, "vkmem: stream ring full, waiting for the GPU\n");
        return;
    }
    if (used < high + (256 << 10)) return;
    high = used;
    Log(LogLevel::Info, "vkmem: stream ring high water %llu KiB\n", (unsigned long long)(used >> 10));
}

bool Scheduler::CreateBuffer(Buffer& buf, VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible, bool hostCached)
{
    buf = Buffer();

    VkBufferCreateInfo bci {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult res = vkCreateBuffer(Ctx.Device, &bci, nullptr, &buf.Buf);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: vkCreateBuffer failed: %s\n", ResultString(res));
        buf.Buf = VK_NULL_HANDLE;
        return false;
    }

    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(Ctx.Device, buf.Buf, &req);

    int type = -1;
    if (hostVisible)
    {
        if (hostCached)
        {
            type = Ctx.FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                      VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            if (type < 0)
                type = Ctx.FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        }
        if (type < 0)
            type = Ctx.FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }
    else
    {
        type = Ctx.FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type < 0) type = Ctx.FindMemoryType(req.memoryTypeBits, 0);
    }
    if (type < 0)
    {
        Log(LogLevel::Error, "Vulkan: no memory type for a buffer\n");
        vkDestroyBuffer(Ctx.Device, buf.Buf, nullptr);
        buf = Buffer();
        return false;
    }

    VkMemoryAllocateInfo mai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (u32)type;
    res = vkAllocateMemory(Ctx.Device, &mai, nullptr, &buf.Mem);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: buffer memory allocation failed: %s\n", ResultString(res));
        vkDestroyBuffer(Ctx.Device, buf.Buf, nullptr);
        buf = Buffer();
        return false;
    }
    vkBindBufferMemory(Ctx.Device, buf.Buf, buf.Mem, 0);
    MemLog("buffer", req.size, (u32)size, 1, 1, 0);
    buf.MemBytes = req.size;
    CountDeviceBytes((s64)req.size);
    buf.Size = size;
    buf.Coherent = (Ctx.MemProps.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;

    if (hostVisible)
    {
        void* p = nullptr;
        res = vkMapMemory(Ctx.Device, buf.Mem, 0, VK_WHOLE_SIZE, 0, &p);
        if (res != VK_SUCCESS)
        {
            Log(LogLevel::Error, "Vulkan: vkMapMemory failed: %s\n", ResultString(res));
            vkDestroyBuffer(Ctx.Device, buf.Buf, nullptr);
            vkFreeMemory(Ctx.Device, buf.Mem, nullptr);
            CountDeviceBytes(-(s64)buf.MemBytes);
            buf = Buffer();
            return false;
        }
        buf.Map = (u8*)p;
    }
    return true;
}

void Scheduler::DestroyBuffer(Buffer& buf)
{
    if (!buf.Buf) { buf = Buffer(); return; }
    VkDevice dev = Ctx.Device;
    VkBuffer b = buf.Buf;
    VkDeviceMemory m = buf.Mem;
    bool mapped = buf.Map != nullptr;
    const s64 bytes = (s64)buf.MemBytes;
    auto fn = [dev, b, m, mapped, bytes]()
    {
        if (mapped) vkUnmapMemory(dev, m);
        vkDestroyBuffer(dev, b, nullptr);
        vkFreeMemory(dev, m, nullptr);
        CountDeviceBytes(-bytes);
    };
    if (Timeline) Defer(fn);
    else fn();
    buf = Buffer();
}

bool Scheduler::CreateImage(Image& img, const ImageDesc& desc)
{
    ImagesMade.fetch_add(1, std::memory_order_relaxed);
    img = Image();
    img.Serial = NextSerial();

    const VkImageAspectFlags aspect = AspectOf(desc.Format);
    const bool depth = (aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;
    const u32 layers = std::max<u32>(desc.Layers, 1);

    VkImageCreateInfo ici {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = desc.Format;
    ici.extent = {desc.Width, desc.Height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = layers;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = desc.Usage | (desc.NoTransfer ? 0 : VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult res = vkCreateImage(Ctx.Device, &ici, nullptr, &img.Img);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: vkCreateImage %ux%ux%u format %d failed: %s\n",
            desc.Width, desc.Height, layers, (int)desc.Format, ResultString(res));
        img = Image();
        return false;
    }

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(Ctx.Device, img.Img, &req);
    int type = Ctx.FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) type = Ctx.FindMemoryType(req.memoryTypeBits, 0);
    if (type < 0)
    {
        Log(LogLevel::Error, "Vulkan: no memory type for an image\n");
        vkDestroyImage(Ctx.Device, img.Img, nullptr);
        img = Image();
        return false;
    }
    VkMemoryAllocateInfo mai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (u32)type;
    res = vkAllocateMemory(Ctx.Device, &mai, nullptr, &img.Mem);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: image memory allocation failed: %s\n", ResultString(res));
        vkDestroyImage(Ctx.Device, img.Img, nullptr);
        img = Image();
        return false;
    }
    vkBindImageMemory(Ctx.Device, img.Img, img.Mem, 0);
    MemLog("image", req.size, desc.Width, desc.Height, layers, (int)desc.Format);
    img.MemBytes = req.size;
    CountDeviceBytes((s64)req.size);

    img.Format = desc.Format;
    img.Width = desc.Width;
    img.Height = desc.Height;
    img.Layers = layers;
    img.Aspect = aspect;
    img.Array = desc.Array || layers > 1;
    img.General = desc.General;
    img.Layout = VK_IMAGE_LAYOUT_UNDEFINED;
    img.Stages = 0;
    img.Access = 0;
    img.Written = false;
    img.WriteStages = 0;
    img.WriteAccess = 0;
    img.VisibleStages = 0;
    img.VisibleAccess = 0;

    const VkImageLayout sampledLayout = desc.General ? VK_IMAGE_LAYOUT_GENERAL
        : depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
        : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    auto makeView = [&](VkImageViewType type, VkImageAspectFlags asp, u32 base, u32 count,
                        const VkComponentMapping& swz, VkImageView& out) -> bool
    {
        VkImageViewCreateInfo vci {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = img.Img;
        vci.viewType = type;
        vci.format = desc.Format;
        vci.components = swz;
        vci.subresourceRange.aspectMask = asp;
        vci.subresourceRange.baseMipLevel = 0;
        vci.subresourceRange.levelCount = 1;
        vci.subresourceRange.baseArrayLayer = base;
        vci.subresourceRange.layerCount = count;
        VkResult r = vkCreateImageView(Ctx.Device, &vci, nullptr, &out);
        if (r != VK_SUCCESS)
        {
            Log(LogLevel::Error, "Vulkan: vkCreateImageView failed: %s\n", ResultString(r));
            out = VK_NULL_HANDLE;
            return false;
        }
        return true;
    };

    const VkComponentMapping identity = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                         VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
    bool ok = makeView(img.Array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, aspect, 0, layers,
                       depth ? identity : desc.Swizzle, img.View);
    if (ok) RegisterView(img.View, sampledLayout);

    if (ok && desc.LayerViews)
    {
        img.LayerViews.resize(layers, VK_NULL_HANDLE);
        for (u32 i = 0; i < layers && ok; i++)
        {
            ok = makeView(VK_IMAGE_VIEW_TYPE_2D, aspect, i, 1, identity, img.LayerViews[i]);
            if (ok) RegisterView(img.LayerViews[i], sampledLayout);
        }
    }

    if (ok && depth)
    {
        ok = makeView(img.Array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
                      VK_IMAGE_ASPECT_DEPTH_BIT, 0, layers, identity, img.DepthView);
        if (ok) RegisterView(img.DepthView, sampledLayout);
    }

    if (!ok)
    {
        // nothing used it yet, release right away
        for (VkImageView v : img.LayerViews)
        {
            if (v) { UnregisterView(v); vkDestroyImageView(Ctx.Device, v, nullptr); }
        }
        if (img.View) { UnregisterView(img.View); vkDestroyImageView(Ctx.Device, img.View, nullptr); }
        if (img.DepthView) { UnregisterView(img.DepthView); vkDestroyImageView(Ctx.Device, img.DepthView, nullptr); }
        vkDestroyImage(Ctx.Device, img.Img, nullptr);
        vkFreeMemory(Ctx.Device, img.Mem, nullptr);
        CountDeviceBytes(-(s64)img.MemBytes);
        img = Image();
        return false;
    }
    return true;
}

void Scheduler::DestroyImage(Image& img)
{
    if (!img.Img) { img = Image(); return; }

    // a pass that still references it must not stay open
    if (PassActive)
    {
        bool used = CurPass.Depth == &img;
        for (int i = 0; i < CurPass.NumColor; i++) used |= CurPass.Color[i] == &img;
        if (used) EndPass();
    }
    // drop queued barriers on it
    PendingImageBarriers.erase(std::remove_if(PendingImageBarriers.begin(), PendingImageBarriers.end(),
        [&](const VkImageMemoryBarrier2& b) { return b.image == img.Img; }), PendingImageBarriers.end());

    VkDevice dev = Ctx.Device;
    VkImage image = img.Img;
    VkDeviceMemory mem = img.Mem;
    const s64 bytes = (s64)img.MemBytes;
    std::vector<VkImageView> views = img.LayerViews;
    views.push_back(img.View);
    views.push_back(img.DepthView);
    for (VkImageView v : views) UnregisterView(v);

    auto fn = [dev, image, mem, views, bytes]()
    {
        for (VkImageView v : views)
            if (v) vkDestroyImageView(dev, v, nullptr);
        vkDestroyImage(dev, image, nullptr);
        vkFreeMemory(dev, mem, nullptr);
        CountDeviceBytes(-bytes);
    };
    if (Timeline) Defer(fn);
    else fn();
    img = Image();
}

// ---- Recorder ---------------------------------------------------------------

// MELONDS_VK_KEEPSTATE=0: every pipeline bind is followed by all of the
// dynamic depth and stencil state again and every push constant call is
// recorded, as before
static bool KeepState()
{
    static const bool keep = !(getenv("MELONDS_VK_KEEPSTATE") && getenv("MELONDS_VK_KEEPSTATE")[0] == '0');
    return keep;
}

void Recorder::Invalidate()
{
    PcValid = false;
    Pipe[0] = Pipe[1] = VK_NULL_HANDLE;
    SetsValid = VtxValid = IdxValid = ViewportValid = ScissorValid = BlendValid = false;
    StencilRefValid = StencilCompareValid = StencilWriteValid = StencilOpValid = false;
    DepthOpValid = DepthWriteValid = false;
}

void Recorder::BindPipeline(VkPipelineBindPoint bp, VkPipeline pipe, bool dynamicDepthStencil)
{
    int i = bp == VK_PIPELINE_BIND_POINT_COMPUTE ? 1 : 0;
    if (Pipe[i] == pipe) return;
    Pipe[i] = pipe;
    // a graphics pipeline with any of this state static overwrites the
    // command buffer's value, so the next pipeline with it dynamic must set
    // it again. Viewport and scissor are dynamic in every pipeline. A
    // pipeline that has the depth and stencil state dynamic applies none of
    // it: what was set stays set (a 3D scene changes pipeline for one draw
    // in four, and each change used to bring six state commands with it)
    if (i == 0)
    {
        BlendValid = false;
        if (!(dynamicDepthStencil && KeepState()))
        {
            StencilRefValid = StencilCompareValid = StencilWriteValid = StencilOpValid = false;
            DepthOpValid = DepthWriteValid = false;
        }
    }
    S.Record([=](VkCommandBuffer cb) { vkCmdBindPipeline(cb, bp, pipe); });
}

void Recorder::BindDescriptorSets(VkPipelineBindPoint bp, VkPipelineLayout layout, u32 first, u32 count,
                                  const VkDescriptorSet* sets, u32 numDyn, const u32* dyn)
{
    if (count > 4 || numDyn > 4)
    {
        // more than the cache holds: plain bind, forget the cached sets
        SetsValid = false;
        S.ReserveRecord((count + numDyn) * 8 + 32);
        const VkDescriptorSet* s = S.CopyData(sets, count);
        const u32* d = S.CopyData(dyn, numDyn);
        S.Record([=](VkCommandBuffer cb) { vkCmdBindDescriptorSets(cb, bp, layout, first, count, s, numDyn, d); });
        return;
    }
    // the graphics bind point only (all the renderers use); an identical bind
    // right after the same bind changes nothing
    if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS && SetsValid && SetsLayout == layout && SetsFirst == first &&
        SetsCount == count && SetsNumDyn == numDyn &&
        memcmp(Sets, sets, count * sizeof(VkDescriptorSet)) == 0 &&
        (numDyn == 0 || memcmp(Dyn, dyn, numDyn * sizeof(u32)) == 0))
        return;
    if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS)
    {
        SetsValid = true;
        SetsLayout = layout;
        SetsFirst = first;
        SetsCount = count;
        SetsNumDyn = numDyn;
        memcpy(Sets, sets, count * sizeof(VkDescriptorSet));
        if (numDyn) memcpy(Dyn, dyn, numDyn * sizeof(u32));
    }
    struct Args { VkDescriptorSet Sets[4]; u32 Dyn[4]; };
    Args a {};
    memcpy(a.Sets, sets, count * sizeof(VkDescriptorSet));
    if (numDyn) memcpy(a.Dyn, dyn, numDyn * sizeof(u32));
    S.Record([=](VkCommandBuffer cb) { vkCmdBindDescriptorSets(cb, bp, layout, first, count, a.Sets, numDyn, a.Dyn); });
}

void Recorder::BindVertexBuffers(u32 first, u32 count, const VkBuffer* bufs, const VkDeviceSize* offsets)
{
    if (first == 0 && count == 1)
    {
        if (VtxValid && VtxBuf == bufs[0] && VtxOff == offsets[0]) return;
        VtxValid = true;
        VtxBuf = bufs[0];
        VtxOff = offsets[0];
        VkBuffer b = bufs[0];
        VkDeviceSize o = offsets[0];
        S.Record([=](VkCommandBuffer cb) { vkCmdBindVertexBuffers(cb, 0, 1, &b, &o); });
        return;
    }
    VtxValid = false;
    S.ReserveRecord(count * 16 + 32);
    const VkBuffer* b = S.CopyData(bufs, count);
    const VkDeviceSize* o = S.CopyData(offsets, count);
    S.Record([=](VkCommandBuffer cb) { vkCmdBindVertexBuffers(cb, first, count, b, o); });
}

void Recorder::BindIndexBuffer(VkBuffer buf, VkDeviceSize offset, VkIndexType type)
{
    if (IdxValid && IdxBuf == buf && IdxOff == offset && IdxType == type) return;
    IdxValid = true;
    IdxBuf = buf;
    IdxOff = offset;
    IdxType = type;
    S.Record([=](VkCommandBuffer cb) { vkCmdBindIndexBuffer(cb, buf, offset, type); });
}

void Recorder::PushConstants(VkPipelineLayout layout, VkShaderStageFlags stages, u32 offset, u32 size, const void* data)
{
    if (size <= 64)
    {
        // the same bytes as the last call left there (push constants stay
        // as they are across pipeline binds; every draw of a 3D scene pushes
        // its render mode, which changes a few times per scene)
        if (PcValid && PcLayout == layout && PcStages == stages && PcOffset == offset && PcSize == size &&
            memcmp(PcData, data, size) == 0 && KeepState())
            return;
        PcLayout = layout;
        PcStages = stages;
        PcOffset = offset;
        PcSize = size;
        memcpy(PcData, data, size);
        PcValid = true;
        struct Bytes { u8 B[64]; };
        Bytes b;
        memcpy(b.B, data, size);
        S.Record([=](VkCommandBuffer cb) { vkCmdPushConstants(cb, layout, stages, offset, size, b.B); });
        return;
    }
    PcValid = false;
    S.ReserveRecord(size + 32);
    const u8* d = S.CopyData((const u8*)data, size);
    S.Record([=](VkCommandBuffer cb) { vkCmdPushConstants(cb, layout, stages, offset, size, d); });
}

void Recorder::SetViewport(u32 first, u32 count, const VkViewport* vp)
{
    if (first == 0 && count == 1)
    {
        if (ViewportValid && memcmp(&Viewport, vp, sizeof(VkViewport)) == 0) return;
        ViewportValid = true;
        Viewport = *vp;
        VkViewport v = *vp;
        S.Record([=](VkCommandBuffer cb) { vkCmdSetViewport(cb, 0, 1, &v); });
        return;
    }
    ViewportValid = false;
    S.ReserveRecord(count * sizeof(VkViewport) + 32);
    const VkViewport* v = S.CopyData(vp, count);
    S.Record([=](VkCommandBuffer cb) { vkCmdSetViewport(cb, first, count, v); });
}

void Recorder::SetScissor(u32 first, u32 count, const VkRect2D* sc)
{
    if (first == 0 && count == 1)
    {
        if (ScissorValid && memcmp(&Scissor, sc, sizeof(VkRect2D)) == 0) return;
        ScissorValid = true;
        Scissor = *sc;
        VkRect2D r = *sc;
        S.Record([=](VkCommandBuffer cb) { vkCmdSetScissor(cb, 0, 1, &r); });
        return;
    }
    ScissorValid = false;
    S.ReserveRecord(count * sizeof(VkRect2D) + 32);
    const VkRect2D* r = S.CopyData(sc, count);
    S.Record([=](VkCommandBuffer cb) { vkCmdSetScissor(cb, first, count, r); });
}

void Recorder::SetBlendConstants(const float c[4])
{
    if (BlendValid && memcmp(Blend, c, sizeof(Blend)) == 0) return;
    BlendValid = true;
    memcpy(Blend, c, sizeof(Blend));
    struct Four { float V[4]; };
    Four f;
    memcpy(f.V, c, sizeof(f.V));
    S.Record([=](VkCommandBuffer cb) { vkCmdSetBlendConstants(cb, f.V); });
}

// the renderers always set both faces; any other face mask drops the cache
void Recorder::SetStencilReference(VkStencilFaceFlags faces, u32 ref)
{
    bool both = faces == VK_STENCIL_FACE_FRONT_AND_BACK;
    if (both && StencilRefValid && StencilRef == ref) return;
    StencilRefValid = both;
    StencilRef = ref;
    S.Record([=](VkCommandBuffer cb) { vkCmdSetStencilReference(cb, faces, ref); });
}

void Recorder::SetStencilCompareMask(VkStencilFaceFlags faces, u32 mask)
{
    bool both = faces == VK_STENCIL_FACE_FRONT_AND_BACK;
    if (both && StencilCompareValid && StencilCompare == mask) return;
    StencilCompareValid = both;
    StencilCompare = mask;
    S.Record([=](VkCommandBuffer cb) { vkCmdSetStencilCompareMask(cb, faces, mask); });
}

void Recorder::SetStencilWriteMask(VkStencilFaceFlags faces, u32 mask)
{
    bool both = faces == VK_STENCIL_FACE_FRONT_AND_BACK;
    if (both && StencilWriteValid && StencilWrite == mask) return;
    StencilWriteValid = both;
    StencilWrite = mask;
    S.Record([=](VkCommandBuffer cb) { vkCmdSetStencilWriteMask(cb, faces, mask); });
}

void Recorder::SetStencilOp(VkStencilFaceFlags faces, VkStencilOp fail, VkStencilOp pass, VkStencilOp depthFail, VkCompareOp op)
{
    bool both = faces == VK_STENCIL_FACE_FRONT_AND_BACK;
    if (both && StencilOpValid && StFail == fail && StPass == pass && StDepthFail == depthFail && StOp == op) return;
    StencilOpValid = both;
    StFail = fail;
    StPass = pass;
    StDepthFail = depthFail;
    StOp = op;
    S.Record([=](VkCommandBuffer cb) { vkCmdSetStencilOp(cb, faces, fail, pass, depthFail, op); });
}

void Recorder::SetDepthCompareOp(VkCompareOp op)
{
    if (DepthOpValid && DepthOp == op) return;
    DepthOpValid = true;
    DepthOp = op;
    S.Record([=](VkCommandBuffer cb) { vkCmdSetDepthCompareOp(cb, op); });
}

void Recorder::SetDepthWriteEnable(VkBool32 enable)
{
    if (DepthWriteValid && DepthWrite == enable) return;
    DepthWriteValid = true;
    DepthWrite = enable;
    S.Record([=](VkCommandBuffer cb) { vkCmdSetDepthWriteEnable(cb, enable); });
}

void Recorder::Draw(u32 vtxCount, u32 instCount, u32 firstVtx, u32 firstInst)
{
    S.Record([=](VkCommandBuffer cb) { vkCmdDraw(cb, vtxCount, instCount, firstVtx, firstInst); });
}

void Recorder::Dispatch(u32 x, u32 y, u32 z)
{
    S.Record([=](VkCommandBuffer cb) { vkCmdDispatch(cb, x, y, z); });
}

void Recorder::DrawIndexed(u32 idxCount, u32 instCount, u32 firstIdx, s32 vtxOffset, u32 firstInst)
{
    S.Record([=](VkCommandBuffer cb) { vkCmdDrawIndexed(cb, idxCount, instCount, firstIdx, vtxOffset, firstInst); });
}

void Recorder::ClearAttachments(u32 count, const VkClearAttachment* atts, u32 numRects, const VkClearRect* rects)
{
    S.ReserveRecord(count * sizeof(VkClearAttachment) + numRects * sizeof(VkClearRect) + 32);
    const VkClearAttachment* a = S.CopyData(atts, count);
    const VkClearRect* r = S.CopyData(rects, numRects);
    S.Record([=](VkCommandBuffer cb) { vkCmdClearAttachments(cb, count, a, numRects, r); });
}

void Recorder::CopyImage(VkImage src, VkImageLayout srcLayout, VkImage dst, VkImageLayout dstLayout,
                         u32 count, const VkImageCopy* regions)
{
    S.ProfileCopy("copy", false);
    S.ReserveRecord(count * sizeof(VkImageCopy) + 16);
    const VkImageCopy* r = S.CopyData(regions, count);
    S.Record([=](VkCommandBuffer cb) { vkCmdCopyImage(cb, src, srcLayout, dst, dstLayout, count, r); });
    S.ProfileCopy("copy", true);
}

void Recorder::BlitImage(VkImage src, VkImageLayout srcLayout, VkImage dst, VkImageLayout dstLayout, const VkImageBlit& region,
                         VkFilter filter)
{
    S.ProfileCopy("blit", false);
    const VkImageBlit r = region;
    S.Record([=](VkCommandBuffer cb) { vkCmdBlitImage(cb, src, srcLayout, dst, dstLayout, 1, &r, filter); });
    S.ProfileCopy("blit", true);
}

void Recorder::CopyImageToBuffer(VkImage src, VkImageLayout srcLayout, VkBuffer dst, u32 count, const VkBufferImageCopy* regions)
{
    S.ReserveRecord(count * sizeof(VkBufferImageCopy) + 16);
    const VkBufferImageCopy* r = S.CopyData(regions, count);
    S.Record([=](VkCommandBuffer cb) { vkCmdCopyImageToBuffer(cb, src, srcLayout, dst, count, r); });
}

void Recorder::CopyBufferToImage(VkBuffer src, VkImage dst, VkImageLayout dstLayout, u32 count, const VkBufferImageCopy* regions)
{
    S.ReserveRecord(count * sizeof(VkBufferImageCopy) + 16);
    const VkBufferImageCopy* r = S.CopyData(regions, count);
    S.Record([=](VkCommandBuffer cb) { vkCmdCopyBufferToImage(cb, src, dst, dstLayout, count, r); });
}

// ---- DescriptorCache --------------------------------------------------------

static const u32 kSetsPerPool = 1024;

void DescriptorCache::Init(Context& ctx)
{
    Generation++;
    Ctx = &ctx;
    Pools.clear();
    PoolUsed = 0;
    Sets.clear();
}

void DescriptorCache::Shutdown()
{
    Generation++;
    if (Ctx)
    {
        for (VkDescriptorPool p : Pools)
            vkDestroyDescriptorPool(Ctx->Device, p, nullptr);
    }
    Pools.clear();
    PoolUsed = 0;
    Sets.clear();
}

void DescriptorCache::Clear()
{
    Generation++;
    if (Ctx)
    {
        for (VkDescriptorPool p : Pools)
            vkResetDescriptorPool(Ctx->Device, p, 0);
    }
    PoolUsed = 0;
    Sets.clear();
}

void DescriptorCache::Forget(VkImageView view)
{
    if (view == VK_NULL_HANDLE) return;
    Generation++;
    const u64 v = (u64)(uintptr_t)view;
    for (auto it = Sets.begin(); it != Sets.end();)
    {
        // words: layout, then per binding type, view, sampler, buffer, range
        bool uses = false;
        for (u32 i = 2; i < it->first.NumWords; i += 5)
            uses |= (it->first.Words[i] == v);
        if (uses) it = Sets.erase(it);
        else ++it;
    }
}

VkDescriptorPool DescriptorCache::NewPool()
{
    VkDescriptorPoolSize sizes[] =
    {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSetsPerPool * 8},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kSetsPerPool * 4},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSetsPerPool * 2},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSetsPerPool * 2},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, kSetsPerPool},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSetsPerPool * 2},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSetsPerPool},
        {VK_DESCRIPTOR_TYPE_SAMPLER, kSetsPerPool},
        {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, kSetsPerPool},
    };
    VkDescriptorPoolCreateInfo pci {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = kSetsPerPool;
    pci.poolSizeCount = sizeof(sizes) / sizeof(sizes[0]);
    pci.pPoolSizes = sizes;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkResult res = vkCreateDescriptorPool(Ctx->Device, &pci, nullptr, &pool);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: vkCreateDescriptorPool failed: %s\n", ResultString(res));
        return VK_NULL_HANDLE;
    }
    Pools.push_back(pool);
    return pool;
}

bool DescriptorCache::Key::operator==(const Key& o) const
{
    if (NumWords != o.NumWords) return false;
    for (u32 i = 0; i < NumWords; i++)
        if (Words[i] != o.Words[i]) return false;
    return true;
}

VkDescriptorSet DescriptorCache::Get(VkDescriptorSetLayout layout, const Binding* bindings, u32 count)
{
    if (count > MaxBindings)
    {
        Log(LogLevel::Error, "Vulkan: descriptor set with %u bindings exceeds the cache key (%u)\n", count, MaxBindings);
        abort();
    }

    HashedKey key;
    u64* w = key.Words;
    *w++ = (u64)(uintptr_t)layout;
    for (u32 i = 0; i < count; i++)
    {
        *w++ = (u64)bindings[i].Type;
        *w++ = (u64)(uintptr_t)bindings[i].View;
        *w++ = (u64)(uintptr_t)bindings[i].Sampler;
        *w++ = (u64)(uintptr_t)bindings[i].Buf;
        *w++ = (u64)bindings[i].Range;
    }
    key.NumWords = (u32)(w - key.Words);
    // word wise multiply/xorshift mix; handles are pointers or small ids, so
    // every bit has to reach the low bits used for bucketing
    u64 h = 0x9E3779B97F4A7C15ull ^ key.NumWords;
    for (u32 i = 0; i < key.NumWords; i++)
    {
        h ^= key.Words[i];
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 31;
    }
    key.Hash = (size_t)h;

    auto it = Sets.find(key);
    if (it != Sets.end()) return it->second;

    VkDescriptorSet set = VK_NULL_HANDLE;
    for (;;)
    {
        if (PoolUsed >= Pools.size())
        {
            if (NewPool() == VK_NULL_HANDLE) return VK_NULL_HANDLE;
        }
        VkDescriptorSetAllocateInfo ai {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = Pools[PoolUsed];
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout;
        VkResult res = vkAllocateDescriptorSets(Ctx->Device, &ai, &set);
        if (res == VK_SUCCESS) break;
        if (res == VK_ERROR_OUT_OF_POOL_MEMORY || res == VK_ERROR_FRAGMENTED_POOL)
        {
            PoolUsed++;
            continue;
        }
        Log(LogLevel::Error, "Vulkan: vkAllocateDescriptorSets failed: %s\n", ResultString(res));
        return VK_NULL_HANDLE;
    }

    std::vector<VkWriteDescriptorSet> writes(count);
    std::vector<VkDescriptorImageInfo> imgs(count);
    std::vector<VkDescriptorBufferInfo> bufs(count);
    for (u32 i = 0; i < count; i++)
    {
        const Binding& b = bindings[i];
        VkWriteDescriptorSet& w = writes[i];
        w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.dstBinding = i;
        w.descriptorCount = 1;
        w.descriptorType = b.Type;
        switch (b.Type)
        {
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_SAMPLER:
            imgs[i].sampler = b.Sampler;
            imgs[i].imageView = b.View;
            imgs[i].imageLayout = b.View ? SampledLayoutOf(b.View) : VK_IMAGE_LAYOUT_UNDEFINED;
            w.pImageInfo = &imgs[i];
            break;
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
        case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
            imgs[i].sampler = VK_NULL_HANDLE;
            imgs[i].imageView = b.View;
            imgs[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            w.pImageInfo = &imgs[i];
            break;
        default:
            bufs[i].buffer = b.Buf;
            bufs[i].offset = 0;
            bufs[i].range = b.Range ? b.Range : VK_WHOLE_SIZE;
            w.pBufferInfo = &bufs[i];
            break;
        }
    }
    vkUpdateDescriptorSets(Ctx->Device, count, writes.data(), 0, nullptr);

    Sets.emplace(key, set);
    return set;
}

// ---- shaders and pipelines --------------------------------------------------

VkShaderModule CreateShaderModule(Context& ctx, const ShaderBlob& blob)
{
    VkShaderModuleCreateInfo ci {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = blob.Size;
    ci.pCode = blob.Code;
    VkShaderModule mod = VK_NULL_HANDLE;
    VkResult res = vkCreateShaderModule(ctx.Device, &ci, nullptr, &mod);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: vkCreateShaderModule failed: %s\n", ResultString(res));
        return VK_NULL_HANDLE;
    }
    return mod;
}

VkPipeline CreateGraphicsPipeline(Context& ctx, VkPipelineCache cache, const PipelineDesc& desc)
{
    VkPipelineRenderingCreateInfo rci {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rci.colorAttachmentCount = (u32)desc.ColorFormats.size();
    rci.pColorAttachmentFormats = desc.ColorFormats.data();
    const bool depthFmt = desc.DepthFormat != VK_FORMAT_UNDEFINED && IsDepthFormat(desc.DepthFormat);
    const bool stencilFmt = desc.DepthFormat != VK_FORMAT_UNDEFINED && desc.HasStencil && HasStencilAspect(desc.DepthFormat);
    rci.depthAttachmentFormat = depthFmt ? desc.DepthFormat : VK_FORMAT_UNDEFINED;
    rci.stencilAttachmentFormat = stencilFmt ? desc.DepthFormat : VK_FORMAT_UNDEFINED;

    VkPipelineShaderStageCreateInfo stages[2] {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = desc.VS;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = desc.FS;
    stages[1].pName = "main";
    std::vector<VkSpecializationMapEntry> specMap(desc.FSSpec.size());
    for (size_t i = 0; i < specMap.size(); i++)
        specMap[i] = {(u32)i, (u32)(i * 4), 4};
    VkSpecializationInfo spec {};
    spec.mapEntryCount = (u32)specMap.size();
    spec.pMapEntries = specMap.data();
    spec.dataSize = desc.FSSpec.size() * 4;
    spec.pData = desc.FSSpec.data();
    if (!desc.FSSpec.empty())
        stages[1].pSpecializationInfo = &spec;

    VkVertexInputBindingDescription vb {};
    vb.binding = 0;
    vb.stride = desc.VertexStride;
    vb.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    std::vector<VkVertexInputAttributeDescription> attrs;
    for (const VertexAttr& a : desc.Attrs)
    {
        VkVertexInputAttributeDescription d {};
        d.location = a.Location;
        d.binding = 0;
        d.format = a.Format;
        d.offset = a.Offset;
        attrs.push_back(d);
    }
    VkPipelineVertexInputStateCreateInfo vi {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = attrs.empty() ? 0 : 1;
    vi.pVertexBindingDescriptions = &vb;
    vi.vertexAttributeDescriptionCount = (u32)attrs.size();
    vi.pVertexAttributeDescriptions = attrs.data();

    VkPipelineInputAssemblyStateCreateInfo ia {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = desc.Topology;
    ia.primitiveRestartEnable = VK_FALSE;

    VkPipelineViewportStateCreateInfo vp {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineRasterizationLineStateCreateInfoEXT lrs {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT};
    if (desc.BresenhamLines && ctx.HasBresenhamLines)
    {
        lrs.lineRasterizationMode = VK_LINE_RASTERIZATION_MODE_BRESENHAM_EXT;
        lrs.stippledLineEnable = VK_FALSE;
        rs.pNext = &lrs;
    }

    VkPipelineMultisampleStateCreateInfo ms {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = (desc.DepthTest && depthFmt) ? VK_TRUE : VK_FALSE;
    // GL defaults: GL_LESS, depth mask on (dynamic when requested)
    ds.depthWriteEnable = ds.depthTestEnable;
    ds.depthCompareOp = VK_COMPARE_OP_LESS;
    ds.stencilTestEnable = (desc.StencilTest && stencilFmt) ? VK_TRUE : VK_FALSE;
    VkStencilOpState so {};
    so.failOp = VK_STENCIL_OP_KEEP;
    so.passOp = VK_STENCIL_OP_KEEP;
    so.depthFailOp = VK_STENCIL_OP_KEEP;
    so.compareOp = VK_COMPARE_OP_ALWAYS;
    so.compareMask = 0xFF;
    so.writeMask = 0xFF;
    so.reference = 0;
    ds.front = so;
    ds.back = so;
    ds.minDepthBounds = 0.0f;
    ds.maxDepthBounds = 1.0f;

    std::vector<VkPipelineColorBlendAttachmentState> blends(desc.ColorFormats.size());
    for (size_t i = 0; i < blends.size(); i++)
    {
        BlendState b = i < desc.Blend.size() ? desc.Blend[i] : BlendState();
        VkPipelineColorBlendAttachmentState& a = blends[i];
        a.blendEnable = b.Enable ? VK_TRUE : VK_FALSE;
        a.srcColorBlendFactor = b.SrcColor;
        a.dstColorBlendFactor = b.DstColor;
        a.colorBlendOp = b.ColorOp;
        a.srcAlphaBlendFactor = b.SrcAlpha;
        a.dstAlphaBlendFactor = b.DstAlpha;
        a.alphaBlendOp = b.AlphaOp;
        a.colorWriteMask = b.WriteMask;
    }
    VkPipelineColorBlendStateCreateInfo cb {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = (u32)blends.size();
    cb.pAttachments = blends.data();
    // a render pass object is only used for reading the colour attachment
    // as input attachment (PassDesc::RenderPass)
    if (desc.RenderPass)
        cb.flags = VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT;

    std::vector<VkDynamicState> dyn = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    if (desc.DynamicDepthStencil)
    {
        dyn.push_back(VK_DYNAMIC_STATE_DEPTH_COMPARE_OP);
        dyn.push_back(VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE);
        dyn.push_back(VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK);
        dyn.push_back(VK_DYNAMIC_STATE_STENCIL_WRITE_MASK);
        dyn.push_back(VK_DYNAMIC_STATE_STENCIL_REFERENCE);
        dyn.push_back(VK_DYNAMIC_STATE_STENCIL_OP);
    }
    if (desc.DynamicBlendConstants)
        dyn.push_back(VK_DYNAMIC_STATE_BLEND_CONSTANTS);
    VkPipelineDynamicStateCreateInfo dsi {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dsi.dynamicStateCount = (u32)dyn.size();
    dsi.pDynamicStates = dyn.data();

    VkGraphicsPipelineCreateInfo pci {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    // a render pass object (PassDesc::RenderPass) or dynamic rendering
    pci.pNext = desc.RenderPass ? nullptr : &rci;
    pci.renderPass = desc.RenderPass;
    pci.subpass = 0;
    pci.stageCount = 2;
    pci.pStages = stages;
    pci.pVertexInputState = &vi;
    pci.pInputAssemblyState = &ia;
    pci.pViewportState = &vp;
    pci.pRasterizationState = &rs;
    pci.pMultisampleState = &ms;
    pci.pDepthStencilState = (depthFmt || stencilFmt) ? &ds : nullptr;
    pci.pColorBlendState = &cb;
    pci.pDynamicState = &dsi;
    pci.layout = desc.Layout;

    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult res = vkCreateGraphicsPipelines(ctx.Device, cache, 1, &pci, nullptr, &pipe);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: vkCreateGraphicsPipelines failed: %s\n", ResultString(res));
        return VK_NULL_HANDLE;
    }
    PipelinesMade.fetch_add(1, std::memory_order_relaxed);
    return pipe;
}

VkPipeline CreateComputePipeline(Context& ctx, VkPipelineCache cache, VkShaderModule cs, VkPipelineLayout layout,
                                 const std::vector<u32>& spec)
{
    std::vector<VkSpecializationMapEntry> specMap(spec.size());
    for (size_t i = 0; i < specMap.size(); i++)
        specMap[i] = {(u32)i, (u32)(i * 4), 4};
    VkSpecializationInfo si {};
    si.mapEntryCount = (u32)specMap.size();
    si.pMapEntries = specMap.data();
    si.dataSize = spec.size() * 4;
    si.pData = spec.data();

    VkComputePipelineCreateInfo pci {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pci.stage.module = cs;
    pci.stage.pName = "main";
    if (!spec.empty())
        pci.stage.pSpecializationInfo = &si;
    pci.layout = layout;

    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult res = vkCreateComputePipelines(ctx.Device, cache, 1, &pci, nullptr, &pipe);
    if (res != VK_SUCCESS)
    {
        Log(LogLevel::Error, "Vulkan: vkCreateComputePipelines failed: %s\n", ResultString(res));
        return VK_NULL_HANDLE;
    }
    PipelinesMade.fetch_add(1, std::memory_order_relaxed);
    return pipe;
}

}

namespace melonDS::Vulkan
{

std::string Scheduler::PassLabel(const PassDesc& pass)
{
    char buf[192];
    int n = 0;
    if (pass.Name)
        n += snprintf(buf, sizeof(buf), "%-10s ", pass.Name);
    for (int i = 0; i < pass.NumColor; i++)
    {
        const Image& img = *pass.Color[i];
        n += snprintf(buf + n, sizeof(buf) - n, "%sc%ux%ux%u/f%d", i ? "+" : "", img.Width, img.Height, img.Layers, (int)img.Format);
    }
    if (pass.Depth)
        n += snprintf(buf + n, sizeof(buf) - n, "+d%d", (int)pass.Depth->Format);
    snprintf(buf + n, sizeof(buf) - n, " area %ux%u", pass.Area.extent.width, pass.Area.extent.height);
    return buf;
}

void Scheduler::ProfileCollect(Slot& s)
{
    if (Trace::Enabled && s.Tick)
    {
        u64 cbts[2] = {};
        if (vkGetQueryPoolResults(Ctx.Device, s.Queries, 4094, 2, sizeof(cbts), cbts, sizeof(u64), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
            Trace::Event(Trace::GpuCmdBuf, (s64)s.Tick, 0, (s64)cbts[0], (s64)cbts[1]);
    }
    s.UsedQueries = s.NumQueries;
    if (!s.NumQueries) return;
    std::vector<u64> ts(s.NumQueries);
    if (vkGetQueryPoolResults(Ctx.Device, s.Queries, 0, s.NumQueries, ts.size() * sizeof(u64), ts.data(),
                              sizeof(u64), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
    {
        double period = Ctx.Props.limits.timestampPeriod;
        struct Iv { u64 first, second; u32 label; bool operator<(const Iv& o) const { return first < o.first; } };
        std::vector<Iv> iv;
        for (u32 i = 0; i + 1 < s.NumQueries; i += 2)
        {
            if (Trace::Enabled)
                Trace::Event(Trace::GpuPass, (s64)s.Tick, Trace::LabelId(s.QueryLabels[i / 2]), (s64)ts[i], (s64)ts[i + 1]);
            auto& e = ProfileTotals[s.QueryLabels[i / 2]];
            e.Ms += (double)(ts[i + 1] - ts[i]) * period / 1e6;
            e.Count++;
            iv.push_back({ts[i], ts[i + 1], i / 2});
        }
        std::sort(iv.begin(), iv.end());
        for (auto& p : iv)
        {
            if (!ProfWindowStart) ProfWindowStart = p.first;
            else if (p.first > ProfUnionEnd)
            {
                auto& g = ProfileGaps[s.QueryLabels[p.label]];
                g.Ms += (double)(p.first - ProfUnionEnd) * period / 1e6;
                g.Count++;
            }
            u64 a = std::max(p.first, ProfUnionEnd);
            if (p.second > a) ProfBusyMs += (double)(p.second - a) * period / 1e6;
            ProfUnionEnd = std::max(ProfUnionEnd, p.second);
            ProfWindowEnd = std::max(ProfWindowEnd, p.second);
        }
    }
    s.NumQueries = 0;
    s.QueryLabels.clear();
    if (++ProfileSubmits >= ProfileEvery)
    {
        ProfileReport();
        ProfileSubmits = 0;
    }
}

void Scheduler::TraceCalibrate()
{
    // GPU timestamps of tiny submissions bracketed by CPU times: the GPU
    // clock maps into [before, after] of each, the analysis intersects them
    VkCommandPool pool = VK_NULL_HANDLE;
    VkQueryPool q = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo pci {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = Ctx.QueueFamily;
    VkQueryPoolCreateInfo qci {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qci.queryCount = 1;
    if (vkCreateCommandPool(Ctx.Device, &pci, nullptr, &pool) != VK_SUCCESS) return;
    if (vkCreateQueryPool(Ctx.Device, &qci, nullptr, &q) != VK_SUCCESS) { vkDestroyCommandPool(Ctx.Device, pool, nullptr); return; }
    VkCommandBufferAllocateInfo cai {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(Ctx.Device, &cai, &cb) == VK_SUCCESS)
    {
        for (int i = 0; i < 24; i++)
        {
            vkResetCommandPool(Ctx.Device, pool, 0);
            VkCommandBufferBeginInfo bi {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(cb, &bi);
            vkCmdResetQueryPool(cb, q, 0, 1);
            vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, q, 0);
            vkEndCommandBuffer(cb);
            VkCommandBufferSubmitInfo cbi {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
            cbi.commandBuffer = cb;
            VkSubmitInfo2 si {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
            si.commandBufferInfoCount = 1;
            si.pCommandBufferInfos = &cbi;
            const bool wasOn = Trace::On;
            Trace::On = true;
            const s64 t0 = Trace::NowNs();
            vkQueueSubmit2(Ctx.Queue, 1, &si, VK_NULL_HANDLE);
            vkQueueWaitIdle(Ctx.Queue);
            const s64 t1 = Trace::NowNs();
            u64 ts = 0;
            if (vkGetQueryPoolResults(Ctx.Device, q, 0, 1, sizeof(ts), &ts, sizeof(u64), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
                Trace::Event(Trace::Calib, t0, t1, (s64)ts);
            Trace::On = wasOn;
        }
    }
    vkDestroyQueryPool(Ctx.Device, q, nullptr);
    vkDestroyCommandPool(Ctx.Device, pool, nullptr);
}

void Scheduler::ProfileCopy(const char* label, bool end)
{
    if (!Profile || PassActive) return;
    Slot& s = Slots[CurSlot];
    if (!end)
    {
        if (s.NumQueries + 2 > 4094 || s.QueryLabels.size() * 2 != s.NumQueries) return;
        s.QueryLabels.push_back(label);
        VkQueryPool q = s.Queries;
        u32 idx = s.NumQueries;
        Record([=](VkCommandBuffer cb) { vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, q, idx); });
    }
    else
    {
        if (s.QueryLabels.size() * 2 != s.NumQueries + 2) return;
        VkQueryPool q = s.Queries;
        u32 idx = s.NumQueries + 1;
        s.NumQueries += 2;
        Record([=](VkCommandBuffer cb) { vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, q, idx); });
    }
}

void Scheduler::ProfileReport()
{
    std::vector<std::pair<std::string, ProfileEntry>> v(ProfileTotals.begin(), ProfileTotals.end());
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second.Ms > b.second.Ms; });
    double total = 0;
    for (auto& e : v) total += e.second.Ms;
    Log(LogLevel::Info, "Vulkan profile over %u submits: %.2f ms GPU pass time\n", ProfileSubmits, total);
    if (ProfWindowEnd > ProfWindowStart)
    {
        double wall = (double)(ProfWindowEnd - ProfWindowStart) * Ctx.Props.limits.timestampPeriod / 1e6;
        Log(LogLevel::Info, "  GPU busy %.2f ms of %.2f ms (%.1f%%)\n", ProfBusyMs, wall, 100.0 * ProfBusyMs / wall);
    }
    ProfBusyMs = 0;
    ProfWindowStart = ProfWindowEnd = 0;
    static const char* kWaitNames[4] = {"other", "capture readback", "stream ring full", "command slot reuse"};
    for (int r = 0; r < 4; r++)
    {
        if (ProfWaitCount[r])
            Log(LogLevel::Info, "  CPU blocked on GPU (%s): %llu waits, %.2f ms\n", kWaitNames[r],
                (unsigned long long)ProfWaitCount[r], ProfWaitMs[r]);
        ProfWaitCount[r] = 0;
        ProfWaitMs[r] = 0;
    }
    for (auto& e : v)
        Log(LogLevel::Info, "  %9.2f ms %7llu passes %8.4f ms/pass  %s\n", e.second.Ms,
            (unsigned long long)e.second.Count, e.second.Ms / (double)e.second.Count, e.first.c_str());
    ProfileTotals.clear();
    std::vector<std::pair<std::string, ProfileEntry>> g(ProfileGaps.begin(), ProfileGaps.end());
    std::sort(g.begin(), g.end(), [](auto& a, auto& b) { return a.second.Ms > b.second.Ms; });
    for (auto& e : g)
        Log(LogLevel::Info, "  idle %9.2f ms %7llu times before  %s\n", e.second.Ms,
            (unsigned long long)e.second.Count, e.first.c_str());
    ProfileGaps.clear();
}

}

namespace melonDS::Vulkan::Trace
{

bool On = false;
bool Enabled = false;
int CurLine = 0;

namespace
{
struct Rec { s64 T; u32 Kind; s64 A, B, C, D, E, F; };
Rec* Events = nullptr;
size_t MaxEvents = 0;
std::atomic<size_t> NumEvents {0};
std::string Path;
std::mutex LabelLock;
std::unordered_map<std::string, u32> Labels;
double TimestampPeriod = 1.0;
}

void SetTimestampPeriod(double p) { TimestampPeriod = p; }

s64 NowNs()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (s64)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

void Enable(const char* path, size_t maxEvents)
{
    if (On || !path || !*path) return;
    Events = new (std::nothrow) Rec[maxEvents];
    if (!Events) return;
    MaxEvents = maxEvents;
    Path = path;
    Enabled = true;
    On = true;
}

void Event(u32 kind, s64 a, s64 b, s64 c, s64 d, s64 e, s64 f)
{
    if (!On) return;
    size_t i = NumEvents.fetch_add(1, std::memory_order_relaxed);
    if (i >= MaxEvents) return;
    Events[i] = Rec {NowNs(), kind, a, b, c, d, e, f};
}

u32 LabelId(const std::string& label)
{
    std::lock_guard<std::mutex> lk(LabelLock);
    auto it = Labels.find(label);
    if (it != Labels.end()) return it->second;
    u32 id = (u32)Labels.size();
    Labels.emplace(label, id);
    return id;
}

void Dump()
{
    if (!Enabled) return;
    On = false;
    Enabled = false;
    FILE* f = fopen(Path.c_str(), "w");
    if (!f)
    {
        Log(LogLevel::Error, "Vulkan: trace file %s could not be written\n", Path.c_str());
        return;
    }
    fprintf(f, "period %.6f\n", TimestampPeriod);
    for (auto& l : Labels)
        fprintf(f, "label %u %s\n", l.second, l.first.c_str());
    size_t n = std::min(NumEvents.load(), MaxEvents);
    for (size_t i = 0; i < n; i++)
    {
        const Rec& r = Events[i];
        fprintf(f, "%lld %u %lld %lld %lld %lld %lld %lld\n", (long long)r.T, r.Kind, (long long)r.A, (long long)r.B,
                (long long)r.C, (long long)r.D, (long long)r.E, (long long)r.F);
    }
    fclose(f);
    Log(LogLevel::Info, "Vulkan: trace of %zu events written to %s%s\n", n, Path.c_str(),
        NumEvents.load() > MaxEvents ? " (buffer full, later events dropped)" : "");
    delete[] Events;
    Events = nullptr;
}

}
