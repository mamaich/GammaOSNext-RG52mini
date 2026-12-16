// GammaOS per game switches for the renderer: GammaGameProp moved to common/gammaos_game_prop.h,
// so code outside the Vulkan renderer (the scale switches, the OpenGL renderer) reads its
// switches the same way. This header stays for the files that include it by this name.
#pragma once

#include "common/gammaos_game_prop.h"
