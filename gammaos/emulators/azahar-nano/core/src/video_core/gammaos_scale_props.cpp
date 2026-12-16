// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include "common/gammaos_game_prop.h"
#include "video_core/gammaos_scale_props.h"

namespace VideoCore::GammaScaleProps {

namespace {

/// An unset property keeps the default. A switch that is on by default goes off only at "0",
/// one that is off by default goes on only at "1" (the rule of the other azahar_nano switches).
bool Read(const char* key, bool default_on) {
    char v[PROP_VALUE_MAX] = {};
    GammaGameProp::Get(key, v);
    if (v[0] == '\0') {
        return default_on;
    }
    return default_on ? v[0] != '0' : v[0] == '1';
}

} // namespace

bool Fractional() {
    static const bool on = Read("fractional_scale", true);
    return on;
}

bool SubNative() {
    static const bool on = Read("subnative_scale", true);
    return on;
}

bool PerScreen() {
    // GammaOS: on by default since the device checks of 2026-10-28 (identity at whole scales, the
    // bottom-only target of Mario Kart 7 at 1x, shared targets kept at the higher scale, no Smash
    // freeze in its match starts). sys.gammaos.azahar_nano.per_screen_scale=0 turns it off.
    static const bool on = Read("per_screen_scale", true);
    return on;
}

bool Fixes() {
    static const bool on = Read("scale_fixes", true);
    return on;
}

bool ScissorArea() {
    static const bool on = Read("scissor_area", true);
    return on;
}

bool VertexArea() {
    static const bool on = Read("vertex_area", true);
    return on;
}

bool ScaleLog() {
    static const bool on = Read("scale_log", false);
    return on;
}

bool AttrLog() {
    static const bool on = Read("attr_log", false);
    return on;
}

bool AttrTex() {
    static const bool on = Read("attr_tex", true);
    return on;
}

bool AttrPrior() {
    static const bool on = Read("attr_prior", false);
    return on;
}

} // namespace VideoCore::GammaScaleProps
