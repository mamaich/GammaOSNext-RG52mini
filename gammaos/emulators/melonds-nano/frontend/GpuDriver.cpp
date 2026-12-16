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

#include "GpuDriver.h"

#include <android/log.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>

#include "NanoProps.h"
#include "Settings.h"
#include "UserDirs.h"

namespace MelonNano
{
namespace GpuDriver
{

namespace
{

// The driver made for each GPU, shipped in the system image. A GPU gets an entry only once
// its driver passes the melonds-nano scanout path (dma-buf export, DRM modifiers) and the
// benchmark; until then the system driver stays the default there.
struct DefaultEntry
{
    const char* ModelPrefix;
    const char* Package;
};
// Adreno 610: the vendor driver (Vulkan 1.1, no dma-buf export, no DRM modifiers, no timeline
// semaphores) cannot run the renderer or the scanout path at all; the Turnip package the image
// ships for azahar-nano can (Vulkan 1.3, linear and UBWC modifiers, dma-buf export and import).
constexpr DefaultEntry kDefaults[] = {
    {"Adreno610", "gammaos-turnip-adreno-610"},
    {nullptr, nullptr},
};

const char* const kBundledRoots[] = {"/system/etc/melonds-nano", "/system/etc/azahar-nano"};

bool IsDir(const std::string& p)
{
    struct stat st{};
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool IsFile(const std::string& p, struct stat* out = nullptr)
{
    struct stat st{};
    if (stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    if (out)
        *out = st;
    return true;
}

std::string ReadText(const std::string& path)
{
    std::string text;
    FILE* f = fopen(path.c_str(), "rbe");
    if (!f)
        return text;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < (1u << 20))
        text.append(buf, n);
    fclose(f);
    return text;
}

// The string value of "key" in a flat JSON object, with \" and \\ escapes undone.
std::string JsonString(const std::string& text, const char* key)
{
    const std::string quoted = std::string("\"") + key + "\"";
    size_t at = 0;
    while ((at = text.find(quoted, at)) != std::string::npos)
    {
        size_t p = at + quoted.size();
        while (p < text.size() && isspace((unsigned char)text[p]))
            p++;
        if (p >= text.size() || text[p] != ':')
        {
            at = p;
            continue;
        }
        p++;
        while (p < text.size() && isspace((unsigned char)text[p]))
            p++;
        if (p >= text.size() || text[p] != '"')
            return "";
        std::string value;
        for (p++; p < text.size() && text[p] != '"'; p++)
        {
            if (text[p] == '\\' && p + 1 < text.size())
                p++;
            value += text[p];
        }
        return p < text.size() ? value : "";
    }
    return "";
}

// A library name from meta.json must stay inside its package folder.
bool SafeLeaf(const std::string& name)
{
    return !name.empty() && name.find('/') == std::string::npos && name != "." && name != "..";
}

std::string PackageLibrary(const std::string& dir)
{
    std::string lib = LibraryName(dir);
    return SafeLeaf(lib) && IsFile(dir + "/" + lib) ? lib : "";
}

// Where the user's packages are (each holds gpu_drivers/<name>): the user folder
// (UserDirs.h), then the folder the old persist.gammaos.melonds_nano.user_root names
// when it is still set. Backing paths, so a package is found before FUSE is up.
std::vector<std::string> UserRoots()
{
    std::vector<std::string> roots;
    if (!UserDirs::UserFolder().empty())
        roots.push_back(UserDirs::UserFolder());
    const std::string old = GetProp("persist.gammaos.melonds_nano.user_root", "");
    if (!old.empty() && old[0] == '/')
    {
        std::string backing = old;
        if (backing.compare(0, 7, "/sdcard") == 0)
            backing = "/data/media/0" + backing.substr(7);
        else if (backing.compare(0, 19, "/storage/emulated/0") == 0)
            backing = "/data/media/0" + backing.substr(19);
        if (std::find(roots.begin(), roots.end(), backing) == roots.end())
            roots.push_back(backing);
    }
    return roots;
}

// The user's package folder of that name: the first user root that holds one with its
// library, else where it would be in the user folder.
std::string UserPackage(const std::string& name)
{
    const std::vector<std::string> roots = UserRoots();
    for (const std::string& root : roots)
        if (!PackageLibrary(root + "/gpu_drivers/" + name).empty())
            return root + "/gpu_drivers/" + name;
    return (roots.empty() ? std::string() : roots.front()) + "/gpu_drivers/" + name;
}

bool MakeDirs(const std::string& path)
{
    std::string cur;
    size_t start = 0;
    while (start <= path.size())
    {
        size_t end = path.find('/', start);
        if (end == std::string::npos)
            end = path.size();
        cur.append(path, start, end - start);
        if (!cur.empty() && mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST)
            return false;
        cur += '/';
        start = end + 1;
    }
    return IsDir(path);
}

void RemoveTree(const std::string& path)
{
    if (DIR* d = opendir(path.c_str()))
    {
        while (dirent* e = readdir(d))
        {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
                continue;
            std::string p = path + "/" + e->d_name;
            if (IsDir(p))
                RemoveTree(p);
            else
                unlink(p.c_str());
        }
        closedir(d);
    }
    rmdir(path.c_str());
}

bool CopyFile(const std::string& from, const std::string& to)
{
    int in = open(from.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0)
        return false;
    int out = open(to.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0)
    {
        close(in);
        return false;
    }
    bool ok = true;
    char buf[1 << 16];
    for (;;)
    {
        ssize_t n = read(in, buf, sizeof(buf));
        if (n == 0)
            break;
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            ok = false;
            break;
        }
        for (ssize_t off = 0; off < n;)
        {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0)
            {
                ok = false;
                break;
            }
            off += w;
        }
        if (!ok)
            break;
    }
    // the copy keeps the source time, so a staged package matches its source exactly whatever
    // the clocks of the machines the files passed through
    struct stat st{};
    if (ok && fstat(in, &st) == 0)
    {
        const struct timespec times[2] = {st.st_atim, st.st_mtim};
        futimens(out, times);
    }
    if (fsync(out) != 0)
        ok = false;
    close(in);
    if (close(out) != 0)
        ok = false;
    return ok;
}

// Copies the package folder to <privateRoot>/gpu_drivers/<name> when the copy there is missing
// or differs, through a temporary folder renamed into place so a half copy is never loaded.
std::string Stage(const std::string& src, const std::string& lib, const std::string& privateRoot,
                  const std::string& name)
{
    const std::string dst = privateRoot + "/gpu_drivers/" + name;
    struct stat srcLib{}, dstLib{};
    IsFile(src + "/" + lib, &srcLib);
    if (IsFile(dst + "/" + lib, &dstLib) && dstLib.st_size == srcLib.st_size &&
        dstLib.st_mtime == srcLib.st_mtime && ReadText(dst + "/meta.json") == ReadText(src + "/meta.json"))
        return dst;

    const std::string tmp = dst + ".staging";
    RemoveTree(tmp);
    if (!MakeDirs(tmp))
    {
        fprintf(stderr, "gpu driver %s: cannot create %s\n", name.c_str(), tmp.c_str());
        return "";
    }
    bool ok = false;
    if (DIR* d = opendir(src.c_str()))
    {
        ok = true;
        while (dirent* e = readdir(d))
        {
            if (e->d_name[0] == '.')
                continue;
            std::string f = src + "/" + e->d_name;
            if (IsFile(f) && !CopyFile(f, tmp + "/" + e->d_name))
            {
                ok = false;
                break;
            }
        }
        closedir(d);
    }
    if (ok)
    {
        RemoveTree(dst);
        ok = rename(tmp.c_str(), dst.c_str()) == 0;
    }
    if (!ok)
    {
        fprintf(stderr, "gpu driver %s: staging to %s failed\n", name.c_str(), dst.c_str());
        RemoveTree(tmp);
        return "";
    }
    fprintf(stderr, "gpu driver %s: staged at %s\n", name.c_str(), dst.c_str());
    return dst;
}

// The library to open for a package name or an absolute path, empty when there is none.
std::string Resolve(const std::string& choice, const std::string& privateRoot)
{
    if (choice[0] == '/')
    {
        if (IsFile(choice))
            return choice;
        std::string lib = PackageLibrary(choice);
        return lib.empty() ? "" : choice + "/" + lib;
    }
    if (!SafeLeaf(choice))
        return "";

    const std::string user = UserPackage(choice);
    std::string lib = PackageLibrary(user);
    if (!lib.empty())
    {
        std::string staged = Stage(user, lib, privateRoot, choice);
        return staged.empty() ? "" : staged + "/" + lib;
    }
    for (const char* root : kBundledRoots)
    {
        // the system image is mapped executable, so a bundled package loads in place
        std::string dir = std::string(root) + "/gpu_drivers/" + choice;
        lib = PackageLibrary(dir);
        if (!lib.empty())
            return dir + "/" + lib;
    }
    // the user folder went away: an earlier staged copy still serves
    const std::string staged = privateRoot + "/gpu_drivers/" + choice;
    lib = PackageLibrary(staged);
    return lib.empty() ? "" : staged + "/" + lib;
}

// A driver built as an Android Vulkan HAL module (the Turnip packages: the library exports
// only the module record "HMI") hands out its entry points through the module's device
// "vk0". The layout of the two records is the platform's (hw_module_t, hw_device_t and
// hwvulkan_device_t in libhardware); only the fields read here are named.
struct HalModule;
struct HalDevice
{
    uint32_t Tag;
    uint32_t Version;
    HalModule* Module;
    uint64_t Reserved[12];
    int (*Close)(HalDevice*);
};
struct HalMethods
{
    int (*Open)(const HalModule*, const char* id, HalDevice** device);
};
struct HalModule
{
    uint32_t Tag;
    uint16_t ModuleApiVersion;
    uint16_t HalApiVersion;
    const char* Id;
    const char* Name;
    const char* Author;
    HalMethods* Methods;
    void* Dso;
    uint64_t Reserved[32 - 7];
};
struct HalVulkanDevice
{
    HalDevice Common;
    PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties;
    PFN_vkCreateInstance CreateInstance;
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
};
constexpr uint32_t kHalModuleTag = ('H' << 24) | ('W' << 16) | ('M' << 8) | 'T';

PFN_vkGetInstanceProcAddr HalEntry(void* h, const std::string& path)
{
    const HalModule* m = (const HalModule*)dlsym(h, "HMI");
    if (!m || m->Tag != kHalModuleTag || !m->Methods || !m->Methods->Open)
        return nullptr;
    HalDevice* d = nullptr;
    const int r = m->Methods->Open(m, "vk0", &d);
    if (r != 0 || !d)
    {
        fprintf(stderr, "gpu driver: %s: the Vulkan HAL module did not open (%d)\n", path.c_str(), r);
        return nullptr;
    }
    fprintf(stderr, "gpu driver: %s is a Vulkan HAL module (%s)\n", path.c_str(), m->Name ? m->Name : "?");
    // (the device stays open for the life of the process, as the platform loader keeps it)
    return ((const HalVulkanDevice*)d)->GetInstanceProcAddr;
}

// The library the run before this one in the process used (Release with keep): opened again
// it is that one, as it was, with no second load and no second HAL device
Loaded sKept;

bool OpenLibrary(const std::string& path, Loaded& out)
{
    if (sKept.Handle && sKept.Library == path)
    {
        out.Handle = sKept.Handle;
        out.GetInstanceProcAddr = sKept.GetInstanceProcAddr;
        out.Library = path;
        sKept = Loaded();
        return true;
    }
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h)
    {
        fprintf(stderr, "gpu driver: cannot open %s: %s\n", path.c_str(), dlerror());
        return false;
    }
    // A driver library opened without the loader answers through its ICD entry point, or
    // through its HAL module record
    auto gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vkGetInstanceProcAddr");
    if (!gipa)
        gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr");
    if (!gipa)
        gipa = HalEntry(h, path);
    if (!gipa)
    {
        fprintf(stderr, "gpu driver: %s exports no vkGetInstanceProcAddr\n", path.c_str());
        dlclose(h);
        return false;
    }
    out.Handle = h;
    out.GetInstanceProcAddr = gipa;
    out.Library = path;
    return true;
}

// A line for stderr and the system log: a session started from the home has no console, and
// why its GPU driver changed (or why the game could not start) must be findable there
void Note(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Note(const char* fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", line);
    __android_log_write(ANDROID_LOG_INFO, "melonds-nano", line);
}

void Close(Loaded& d)
{
    if (d.Handle)
        dlclose(d.Handle);
    d = Loaded();
}

// A package by name (a user's, else a bundled one), opened where it lies or from its copy
// under the private root. lib: the library it resolved to ("" when there is none)
bool OpenPackage(const std::string& choice, const std::string& privateRoot, Loaded& out, std::string& lib)
{
    lib = Resolve(choice, privateRoot);
    bool opened = !lib.empty() && OpenLibrary(lib, out);
    if (!opened && !lib.empty() && SafeLeaf(choice))
    {
        // A bundled package loaded in place is refused by the linker when the service runs
        // from /system/bin: its namespace takes libraries from the library folders and /data
        // only, not from /system/etc (a run started from /data has an unrestricted one, so
        // only the service shows it). Staged under the private root, as a user package is
        for (const char* root : kBundledRoots)
        {
            const std::string dir = std::string(root) + "/gpu_drivers/" + choice;
            const std::string name = PackageLibrary(dir);
            if (name.empty() || lib != dir + "/" + name)
                continue;
            const std::string staged = Stage(dir, name, privateRoot, choice);
            if (!staged.empty())
            {
                lib = staged + "/" + name;
                opened = OpenLibrary(lib, out);
            }
            break;
        }
    }
    if (opened)
        out.Name = choice;
    return opened;
}

bool OpenSystem(Loaded& out)
{
    for (const char* lib : {"libvulkan.so", "libvulkan.so.1"})
    {
        if (OpenLibrary(lib, out))
        {
            out.Name = "system";
            return true;
        }
    }
    return false;
}

std::string Joined(const std::vector<const char*>& names)
{
    std::string s;
    for (const char* n : names)
        s += (s.empty() ? "" : ", ") + std::string(n);
    return s;
}

std::string Trimmed(std::string s)
{
    while (!s.empty() && isspace((unsigned char)s.back()))
        s.pop_back();
    return s;
}

// ---- what the system driver was found to lack (see GpuDriver.h) ----
// The record holds the key on its first line and the missing extensions on the second; a
// key that no longer matches (another vendor build, another GPU, other extensions asked
// for) means nothing is known
std::string SystemCheckPath(const std::string& privateRoot)
{
    return privateRoot + "/gpu_drivers/system_check.txt";
}

std::string SystemCheckKey(const std::vector<const char*>& required)
{
    std::string model = Trimmed(ReadText("/sys/class/kgsl/kgsl-3d0/gpu_model"));
    if (model.empty())
        model = Trimmed(ReadText("/sys/class/misc/mali0/device/gpuinfo"));
    return "gpu=" + model + " vendor=" + GetProp("ro.vendor.build.fingerprint", "") + " ext=" + Joined(required);
}

std::string KnownSystemLacks(const std::string& privateRoot, const std::vector<const char*>& required)
{
    const std::string text = ReadText(SystemCheckPath(privateRoot));
    const size_t nl = text.find('\n');
    if (nl == std::string::npos || text.compare(0, nl, SystemCheckKey(required)) != 0)
        return "";
    return Trimmed(text.substr(nl + 1));
}

void RememberSystemLacks(const std::string& privateRoot, const std::vector<const char*>& required,
                         const std::string& lacks)
{
    if (privateRoot.empty() || !MakeDirs(privateRoot + "/gpu_drivers"))
        return;
    const std::string path = SystemCheckPath(privateRoot), tmp = path + ".new";
    FILE* f = fopen(tmp.c_str(), "we");
    if (!f)
        return;
    const bool ok = fprintf(f, "%s\n%s\n", SystemCheckKey(required).c_str(), lacks.c_str()) > 0;
    if (fclose(f) == 0 && ok)
        rename(tmp.c_str(), path.c_str());
    else
        unlink(tmp.c_str());
}

void ListIn(const std::string& root, std::vector<std::string>& names)
{
    const std::string dir = root + "/gpu_drivers";
    DIR* d = opendir(dir.c_str());
    if (!d)
        return;
    while (dirent* e = readdir(d))
    {
        if (e->d_name[0] == '.')
            continue;
        std::string p = dir + "/" + e->d_name;
        if (IsDir(p) && !PackageLibrary(p).empty())
            names.push_back(e->d_name);
    }
    closedir(d);
}

}

std::string LibraryName(const std::string& dir)
{
    return JsonString(ReadText(dir + "/meta.json"), "libraryName");
}

std::vector<std::string> ListPackages()
{
    std::vector<std::string> names;
    for (const std::string& root : UserRoots())
        ListIn(root, names);
    for (const char* root : kBundledRoots)
        ListIn(root, names);
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

std::string DefaultPackage()
{
    // KGSL names an Adreno ("Adreno610v1"), kbase a Mali ("Mali-G52 1 cores r1p0 0x07040002")
    std::string model = ReadText("/sys/class/kgsl/kgsl-3d0/gpu_model");
    if (model.empty())
        model = ReadText("/sys/class/misc/mali0/device/gpuinfo");
    for (const DefaultEntry& e : kDefaults)
    {
        if (!e.ModelPrefix || model.compare(0, strlen(e.ModelPrefix), e.ModelPrefix) != 0)
            continue;
        for (const char* root : kBundledRoots)
            if (!PackageLibrary(std::string(root) + "/gpu_drivers/" + e.Package).empty())
                return e.Package;
    }
    return "";
}

bool Open(const std::string& privateRoot, Loaded& out)
{
    out = Loaded();
    const char* env = getenv("MELONDS_NANO_GPU_DRIVER");
    const std::string setting = env ? env : Settings::Get(Settings::Key::GpuDriver);
    const std::string choice = setting.empty() ? DefaultPackage() : setting == "system" ? "" : setting;

    if (!choice.empty())
    {
        std::string lib;
        if (OpenPackage(choice, privateRoot, out, lib))
        {
            fprintf(stderr, "gpu driver: %s (%s, setting \"%s\")\n", choice.c_str(), lib.c_str(), setting.c_str());
            return true;
        }
        fprintf(stderr, "gpu driver %s unavailable, using the system driver\n", choice.c_str());
    }
    if (OpenSystem(out))
    {
        fprintf(stderr, "gpu driver: system (setting \"%s\")\n", setting.c_str());
        return true;
    }
    return false;
}

std::string Missing(const Loaded& driver, const std::vector<const char*>& required)
{
    const PFN_vkGetInstanceProcAddr gipa = driver.GetInstanceProcAddr;
    if (!gipa)
        return "no Vulkan GPU";
    auto createInstance = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    if (!createInstance)
        return "no Vulkan GPU";
    VkApplicationInfo app {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "melonDS";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    if (createInstance(&ici, nullptr, &inst) != VK_SUCCESS || !inst)
        return "no Vulkan GPU";
    auto destroyInstance = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
    auto enumDevices = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    auto queueFamilies = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    auto enumExtensions = (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
    std::string missing = "no Vulkan GPU";
    if (enumDevices && queueFamilies && enumExtensions)
    {
        uint32_t n = 0;
        enumDevices(inst, &n, nullptr);
        std::vector<VkPhysicalDevice> devs(n);
        if (n)
            enumDevices(inst, &n, devs.data());
        devs.resize(n);
        // the one the renderer takes (Vulkan::Context::InitOwned): the first with a graphics queue
        VkPhysicalDevice gpu = VK_NULL_HANDLE;
        for (VkPhysicalDevice d : devs)
        {
            uint32_t nq = 0;
            queueFamilies(d, &nq, nullptr);
            std::vector<VkQueueFamilyProperties> qf(nq);
            queueFamilies(d, &nq, qf.data());
            for (const VkQueueFamilyProperties& q : qf)
                if (q.queueFlags & VK_QUEUE_GRAPHICS_BIT)
                    gpu = d;
            if (gpu)
                break;
        }
        if (gpu)
        {
            uint32_t ne = 0;
            enumExtensions(gpu, nullptr, &ne, nullptr);
            std::vector<VkExtensionProperties> have(ne);
            if (ne)
                enumExtensions(gpu, nullptr, &ne, have.data());
            have.resize(ne);
            missing.clear();
            for (const char* want : required)
            {
                bool found = false;
                for (const VkExtensionProperties& e : have)
                    if (!strcmp(e.extensionName, want))
                        found = true;
                if (!found)
                    missing += (missing.empty() ? "" : ", ") + std::string(want);
            }
        }
    }
    if (destroyInstance)
        destroyInstance(inst, nullptr);
    return missing;
}

namespace
{

// The drivers to try after the chosen one failed, in order: the system driver, then the
// system image's packages (the one the default table names for this GPU first)
std::vector<std::string> Fallbacks()
{
    std::vector<std::string> names {"system"};
    const std::string preferred = DefaultPackage();
    if (!preferred.empty())
        names.push_back(preferred);
    std::vector<std::string> bundled;
    for (const char* root : kBundledRoots)
        ListIn(root, bundled);
    std::sort(bundled.begin(), bundled.end());
    for (const std::string& n : bundled)
        if (std::find(names.begin(), names.end(), n) == names.end())
            names.push_back(n);
    return names;
}

}

bool OpenUsable(const std::string& privateRoot, const std::vector<const char*>& required,
                const std::function<bool(const Loaded&)>& makeDevice, const std::function<void()>& dropDevice,
                Loaded& out)
{
    out = Loaded();
    const char* env = getenv("MELONDS_NANO_GPU_DRIVER");
    const std::string setting = env ? env : Settings::Get(Settings::Key::GpuDriver);
    const std::string known = KnownSystemLacks(privateRoot, required);
    std::vector<std::string> tried;
    auto triedAlready = [&](const std::string& n) { return std::find(tried.begin(), tried.end(), n) != tried.end(); };

    // (a library kept by the run before that this one does not take is let go at the end)
    struct DropKept
    {
        ~DropKept()
        {
            if (sKept.Handle)
                dlclose(sKept.Handle);
            sKept = Loaded();
        }
    } dropKept;
    Loaded d;
    bool opened = false;
    if (setting.empty() && DefaultPackage().empty() && !known.empty())
    {
        // the system driver would be the default here, and an earlier start found that it
        // cannot run the scanout path: not loaded again for nothing
        Note("gpu driver: the system driver lacks %s (found at an earlier start), another driver is used", known.c_str());
        tried.push_back("system");
    }
    else
    {
        opened = Open(privateRoot, d);
        // (a package that would not open was given up for the system driver in there)
        if (!setting.empty() && setting != "system")
            tried.push_back(setting);
        else if (setting.empty() && !DefaultPackage().empty())
            tried.push_back(DefaultPackage());
        if (opened && !triedAlready(d.Name))
            tried.push_back(d.Name);
    }

    for (;;)
    {
        if (opened)
        {
            if (makeDevice(d))
            {
                out = d;
                return true;
            }
            const std::string lacks = Missing(d, required);
            Note("gpu driver: %s cannot run the scanout path (%s)", d.Name.c_str(),
                 lacks.empty() ? "the device could not be made" : ("it lacks " + lacks).c_str());
            if (d.Name == "system" && !lacks.empty() && lacks != "no Vulkan GPU")
                RememberSystemLacks(privateRoot, required, lacks);
            dropDevice();
            Close(d);
            opened = false;
        }
        for (const std::string& next : Fallbacks())
        {
            if (triedAlready(next))
                continue;
            tried.push_back(next);
            std::string lib;
            if (next == "system" ? !OpenSystem(d) : !OpenPackage(next, privateRoot, d, lib))
                continue;
            const std::string lacks = Missing(d, required);
            if (!lacks.empty())
            {
                Note("gpu driver: %s not used (%s)", next.c_str(),
                     lacks == "no Vulkan GPU" ? "no GPU of its kind here" : ("it lacks " + lacks).c_str());
                if (next == "system" && lacks != "no Vulkan GPU")
                    RememberSystemLacks(privateRoot, required, lacks);
                Close(d);
                continue;
            }
            Note("gpu driver: %s takes over (%s, setting \"%s\")", next.c_str(), d.Library.c_str(), setting.c_str());
            opened = true;
            break;
        }
        if (!opened)
        {
            Note("gpu driver: no driver here offers what the scanout path needs (%s): the game cannot start",
                 Joined(required).c_str());
            return false;
        }
    }
}

void Release(const Loaded& driver, bool keep)
{
    if (!driver.Handle)
        return;
    if (keep)
    {
        if (sKept.Handle && sKept.Handle != driver.Handle)
            dlclose(sKept.Handle);
        sKept = driver;
        return;
    }
    dlclose(driver.Handle);
}

}
}
