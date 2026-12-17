# azahar-nano, the GammaOS Nano frontend for the Azahar 3DS core.
#
# A platform program (it uses libgui, libbinder and the light HAL), built with the NDK's
# compiler against common/platform. Configure it through ../build-frontend.sh, or by hand:
#
#   cmake -S frontend -B <dir> -G Ninja \
#       -DCMAKE_TOOLCHAIN_FILE=common/platform/toolchain.cmake -DANDROID_NDK=<ndk r27c>
cmake_minimum_required(VERSION 3.25)
project(azahar-nano CXX)

set(NANO_COMMON "${CMAKE_CURRENT_SOURCE_DIR}/../common")
if (NOT EXISTS "${NANO_COMMON}/platform/NanoPlatform.cmake")
    message(FATAL_ERROR "azahar-nano: common/ is not checked out (git submodule update --init common)")
endif()
include("${NANO_COMMON}/platform/NanoPlatform.cmake")

add_executable(azahar-nano
    main.cpp
    SfWindows.cpp
    DrmWindows.cpp
    NanoInput.cpp
    PadMap.cpp
    Overlay.cpp
    OverlayPages.cpp
    OverlayContent.cpp
    OverlayNet.cpp
    NetLink.cpp
    OverlayDraw.cpp
    MenuGles.cpp
    MenuDrawList.cpp
    MenuLang.cpp
    MenuKeyboard.cpp
    RomName.cpp
    RomTitle.cpp
    Hud.cpp
    GpuDriverPkg.cpp
    Brightness.cpp
    GpuBusHold.cpp
    SwapBoost.cpp
    AzaharSettings.cpp
    CheatDb.cpp
    # RG52 Mini: the right stick as the touch cursor
    TouchCursor.cpp
    # shared with the home: the display colour transform, and its 3DS ROM reader for the
    # game's SMDH title (RomTitle.cpp)
    "${NANO_COMMON}/src/NanoColorMatrix.cpp"
    "${NANO_COMMON}/src/NanoCtrRom.cpp"
    "${NANO_COMMON}/src/NanoCtrPack.cpp")

target_include_directories(azahar-nano PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${NANO_COMMON}/src")
nano_platform_compile(azahar-nano azahar-nano azahar-nano)
nano_platform_link(azahar-nano azahar-nano)
