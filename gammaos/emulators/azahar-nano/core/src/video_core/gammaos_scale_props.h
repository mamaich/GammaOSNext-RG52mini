// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

/// GammaOS: the internal resolution switches and diagnostics. Each is read once per process
/// through GammaGameProp: sys.gammaos.azahar_nano.<key> first, persist.gammaos.azahar_nano.<key>
/// second, so a test sets the runtime-only sys. value and never touches the user's persisted
/// settings. azahar-nano runs one game per process, so a change applies at the next launch.
namespace VideoCore::GammaScaleProps {

/// fractional_scale (default 1). 0: whole steps only, at least 1x.
bool Fractional();

/// subnative_scale (default 1). 0: nothing below 1x.
bool SubNative();

/// per_screen_scale (default 1): the two 3DS screens may render at different scales. 0: both
/// always render at the resolution factor, as before Renderer/gammaos_scaled_screens existed.
bool PerScreen();

/// scale_fixes (default 1). 0: the old code for the whole-scale behaviour changes that came with
/// the quarter step scale type (the scissor of a flipped framebuffer, ...), for an A/B test.
bool Fixes();

/// scissor_area (default 1): a draw whose scissor keeps part of its viewport (include mode) has
/// its render area cut to the scissor. 0: the viewport alone, for an A/B test.
bool ScissorArea();

/// vertex_area (default 1): a draw of at most six vertices has its render area cut to the box
/// around them (shaded on the CPU). 0: the viewport alone, for an A/B test.
bool VertexArea();

/// scale_log (default 0). 1: logs scale decisions, rescales, inexact copies and zero extents.
bool ScaleLog();

/// attr_log (default 0). 1: logs the per-screen attribution.
bool AttrLog();

/// attr_tex (default 1). 0: no texture-edge propagation in the per-screen attribution.
bool AttrTex();

/// attr_prior (default 0). 1: the size prior is the first class of never-seen memory.
bool AttrPrior();

} // namespace VideoCore::GammaScaleProps
