# drastic-nano, the GammaOS Nano frontend for the DraStic DS emulator.
#
# A platform program (it uses libgui, libbinder, the audio client and the light and health
# HALs), built with the NDK's compiler against common/platform. Configure it through
# build.sh, or by hand:
#
#   cmake -S . -B <dir> -G Ninja \
#       -DCMAKE_TOOLCHAIN_FILE=common/platform/toolchain.cmake -DANDROID_NDK=<ndk r27c>
cmake_minimum_required(VERSION 3.25)
project(drastic-nano C CXX)

set(NANO_COMMON "${CMAKE_CURRENT_SOURCE_DIR}/common")
if (NOT EXISTS "${NANO_COMMON}/platform/NanoPlatform.cmake")
    message(FATAL_ERROR "drastic-nano: common/ is not checked out (git submodule update --init common)")
endif()
include("${NANO_COMMON}/platform/NanoPlatform.cmake")

# rcheevos (RetroAchievements, MIT): rc_client, the server requests and the ROM hashers. Every
# C file of common/rcheevos/src, its rcheevos, rapi and rhash folders, as upstream's own
# package lists them. No Lua (DS achievements never use it), hashing on.
file(GLOB RCHEEVOS_SOURCES CONFIGURE_DEPENDS
    "${NANO_COMMON}/rcheevos/src/*.c"
    "${NANO_COMMON}/rcheevos/src/rcheevos/*.c"
    "${NANO_COMMON}/rcheevos/src/rapi/*.c"
    "${NANO_COMMON}/rcheevos/src/rhash/*.c")
add_library(librcheevos_nano STATIC ${RCHEEVOS_SOURCES})
set_target_properties(librcheevos_nano PROPERTIES PREFIX "")
target_include_directories(librcheevos_nano
    PUBLIC "${NANO_COMMON}/rcheevos/include"
    PRIVATE "${NANO_COMMON}/rcheevos/src" "${NANO_COMMON}/rcheevos/src/rcheevos")
nano_platform_compile(librcheevos_nano drastic-nano librcheevos_nano)

add_executable(drastic-nano
    main.cpp
    DrasticPrefs.cpp
    DrasticAssets.cpp
    DrasticCheatDb.cpp
    InputMap.cpp
    OverlayGfx.cpp
    OverlayMenu.cpp
    OverlayMenuRa.cpp
    DrasticOsk.cpp
    NanoRetroAchievements.cpp
    NanoZipExtract.cpp
    NanoResumeCopy.cpp
    NanoLoadingScreen.cpp
    DsScreenLayout.cpp
    SfDisplayBackend.cpp
    # shared with the home, which drives the same DraStic core: the DRM presenter, the runner
    # and its JNI stand-in, the settings, translations, and the display colour transform
    "${NANO_COMMON}/src/NanoMenuDrm.cpp"
    "${NANO_COMMON}/src/DrasticRunner.cpp"
    "${NANO_COMMON}/src/DrasticGpu3d.cpp"
    "${NANO_COMMON}/src/DrasticSettings.cpp"
    "${NANO_COMMON}/src/FakeJNI.cpp"
    "${NANO_COMMON}/src/NanoJson.cpp"
    "${NANO_COMMON}/src/NanoI18n.cpp"
    "${NANO_COMMON}/src/NanoColorMatrix.cpp")

target_include_directories(drastic-nano PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${NANO_COMMON}/src")
nano_platform_compile(drastic-nano drastic-nano drastic-nano)
nano_platform_link(drastic-nano drastic-nano)
