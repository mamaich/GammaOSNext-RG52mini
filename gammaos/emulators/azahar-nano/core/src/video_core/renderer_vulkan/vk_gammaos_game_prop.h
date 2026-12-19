// GammaOS per game switches for the renderer: GammaGameProp moved to common/gammaos_game_prop.h,
// so code outside the Vulkan renderer (the scale switches, the OpenGL renderer) reads its
// switches the same way. This header stays for the files that include it by this name.
#pragma once

#include "common/gammaos_game_prop.h"

#include <cstdio>
#include <cstring>
#include "common/common_types.h"
#include "common/logging/log.h"
#include "core/core.h"
#include "core/loader/loader.h"

namespace GammaGameProp {
// RG52 Mini: switches some games need, by title ID (from the dArkOS port's patch 013, which
// sets the same ones there). They apply only when neither the game's value nor the persist prop
// is set, so either set to 0 still turns a switch off. Other releases of a game have title IDs
// of their own: the log line below shows the one a game got its defaults for.
struct TitleDefault {
    u64 program_id;
    const char* key;
    const char* value;
};
inline constexpr TitleDefault kTitleDefaults[] = {
    // Castlevania: Lords of Shadow - Mirror of Fate draws the two eyes object by object, a
    // render pass for each draw on the Mali GPU, and flushes the cache before each of its
    // command lists. Its intro on an RG52 Mini (dArkOS): 9.2 fps, 11.1 with stereo_skip, 14.4
    // with the flush lag as well, 20-22 with no copies out of the right eye (AccelerateTextureCopy).
    {0x000400000009E500, "stereo_skip", "1"},
    {0x000400000009E500, "async_gpu_flush_lag", "24"},
    // The upstream target rule renders its right eye (7.5 fps against 18 on the RG52 Mini,
    // 31.10.2026) with no difference on screen in its intro: keep the timing rule here.
    {0x000400000009E500, "eye_rule", "timing"},
    // Luigi's Mansion (2018) needs the GX hold of async GPU mode 3 (core/core.cpp,
    // System::GammaDecideGpuHold): its releases (EU, US, JP, KR).
    {0x00040000001D1900, "gpu_hold", "1"},
    {0x00040000001D1A00, "gpu_hold", "1"},
    {0x00040000001D1800, "gpu_hold", "1"},
    {0x00040000001D4F00, "gpu_hold", "1"},
};

/// Get, then the game's default from kTitleDefaults when nothing is set.
inline void GetOrTitleDefault(const char* key, char* out /* PROP_VALUE_MAX */) {
    Get(key, out);
    if (out[0] != '\0') {
        return;
    }
    u64 program_id = 0;
    if (Core::System::GetInstance().GetAppLoader().ReadProgramId(program_id) !=
        Loader::ResultStatus::Success) {
        return;
    }
    for (const auto& d : kTitleDefaults) {
        if (d.program_id == program_id && std::strcmp(d.key, key) == 0) {
            std::snprintf(out, PROP_VALUE_MAX, "%s", d.value);
            LOG_INFO(HW_GPU, "title {:016X}: {}={} (the game's default)", program_id, key,
                     d.value);
            return;
        }
    }
}

} // namespace GammaGameProp
