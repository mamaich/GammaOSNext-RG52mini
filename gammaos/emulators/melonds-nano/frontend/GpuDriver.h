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

// GPU driver selection: the system Vulkan driver or a driver package in the same
// layout the azahar-nano driver picker uses (a folder holding meta.json and the
// library its "libraryName" names), so one package serves both emulators. The library either
// exports vkGetInstanceProcAddr (or the ICD entry point) or is an Android Vulkan HAL module
// (the Turnip packages: its "HMI" record, opened the way the platform loader does).
//
// The choice comes from MELONDS_NANO_GPU_DRIVER (tests) or else the gpu_driver
// setting (persist.gammaos.melonds_nano.gpu_driver, or the game's override, Settings.h):
//   ""        the default for this GPU (the bundled package made for it, else the system driver)
//   "system"  the vendor driver through libvulkan
//   <name>    a package by name: the user's (<user folder>/gpu_drivers/<name>), else a bundled one
//   /abs/path a package folder or a Vulkan driver library (tests)
// Packages are looked up in the user folder (UserDirs.h; also in the folder the older
// persist.gammaos.melonds_nano.user_root names, while it is set) and then in the system
// image (/system/etc/melonds-nano, then /system/etc/azahar-nano). A user package lives
// on a noexec mount, so it is copied under the private root before it is loaded.
// Anything that fails falls back to the system driver.
//
// What decides in the end is what the driver can do, not the GPU's name: the scanout path
// needs device extensions (VkPresent::DeviceExtensions(): dma-buf export, DRM format
// modifiers) that not every vendor driver has (the Adreno 722's has neither). OpenUsable()
// makes the device on the driver chosen above, and where that driver cannot (it lacks one
// of them, or the device creation fails) it gives way, with a line in the log, to the first
// of the others that has them all: the system driver, then the packages of the system
// image. A user's choice that works is kept; the default table above only says which
// driver to try first. The finding that the system driver lacks them is kept under the
// private root (gpu_drivers/system_check.txt, keyed by the GPU, the vendor build and the
// extensions asked for), so later starts go to the next driver without loading the
// vendor one first; a player who picks "system" by hand still gets it tried.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

namespace MelonNano
{
namespace GpuDriver
{

struct Loaded
{
    void* Handle = nullptr;
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr = nullptr;
    std::string Name;     // "system" or the package name
    std::string Library;  // the library that was opened
};

// "libraryName" from <dir>/meta.json, empty when missing.
std::string LibraryName(const std::string& dir);

// Package names (user and bundled, no duplicates, sorted) with a library present: the list
// a driver picker shows.
std::vector<std::string> ListPackages();

// The bundled package made for this GPU, empty when the system driver is the default.
std::string DefaultPackage();

// Resolves the setting, stages a user package under privateRoot and opens the driver.
// Returns false only when not even the system driver loads.
bool Open(const std::string& privateRoot, Loaded& out);

// The device extensions of `required` the driver's GPU (the first with a graphics queue,
// as the renderer picks it) does not offer, comma separated; "" when it offers them all.
// "no Vulkan GPU" when the driver shows none. Makes and drops an instance of its own.
std::string Missing(const Loaded& driver, const std::vector<const char*>& required);

// Open(), then makeDevice() on it; a driver it fails on (or that lacks one of `required`)
// is closed (dropDevice() first) and the next one that has them all is tried: the system
// driver, then the system image's packages. Every step goes to the log. False when no
// driver can run the scanout path (out is then empty).
bool OpenUsable(const std::string& privateRoot, const std::vector<const char*>& required,
                const std::function<bool(const Loaded&)>& makeDevice, const std::function<void()>& dropDevice,
                Loaded& out);

// The end of a run, its device gone: the driver closed, or (keep: the next run starts in this
// process, DualStart.h) kept loaded for it, so the next Open of the same library takes it as
// it is (a driver library is not loaded twice in a process, nor its HAL device opened twice)
void Release(const Loaded& driver, bool keep);

}
}
