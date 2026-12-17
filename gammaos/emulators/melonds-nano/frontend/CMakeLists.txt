# melonds-nano: melonDS with the Vulkan renderer presenting both DS screens
# straight to the panels through DRM/KMS (Android, NDK build)

find_program(GLSLC_EXECUTABLE glslc
    HINTS
        "$ENV{ANDROID_NDK_HOME}/shader-tools/linux-x86_64"
        "${CMAKE_ANDROID_NDK}/shader-tools/linux-x86_64"
        "${ANDROID_NDK}/shader-tools/linux-x86_64"
        "/work/android-ndk-r27c/shader-tools/linux-x86_64"
    NO_CMAKE_FIND_ROOT_PATH)
if (NOT GLSLC_EXECUTABLE)
    message(FATAL_ERROR "glslc not found: set ANDROID_NDK_HOME or GLSLC_EXECUTABLE")
endif()

# kernel DRM UAPI headers (drm.h, drm_mode.h, drm_fourcc.h); only ioctls are used, no libdrm.
# The NDK's own are used unless another folder is named here.
set(MELONDS_NANO_DRM_INCLUDE "" CACHE PATH "directory holding drm/drm.h (default: the NDK's)")
if (MELONDS_NANO_DRM_INCLUDE AND NOT EXISTS "${MELONDS_NANO_DRM_INCLUDE}/drm/drm_mode.h")
    message(FATAL_ERROR "melonds-nano: ${MELONDS_NANO_DRM_INCLUDE} has no drm/drm_mode.h")
endif()

set(FRONTEND_SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/frontend_shaders")
file(MAKE_DIRECTORY "${FRONTEND_SHADER_DIR}")
set(FRONTEND_SHADER_OUT "")
# the LCD screen effects' shared parts, included by ScreenFxFS and MenuFS
set(FRONTEND_SHADER_INCLUDES
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenFxSample.glsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/ScreenFxMask.glsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/PanelColour.glsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SmoothCommon.glsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/SmoothPaint.glsl")
# the motion smoothing passes (MotionSmooth.h), compute shaders
set(SMOOTH_SHADERS Smooth3DVS Smooth3DFS SmoothNatCS SmoothRangeCS SmoothMatchCS SmoothVoteCS SmoothTidyCS SmoothPickCS SmoothEdgeCS SmoothDecideCS
    SmoothWarpCS SmoothKeepCS SmoothPaintCS SmoothPaintSbCS SmoothSplatCS SmoothSafeCS SmoothRedrawCS)
foreach(SH ScreenVS ScreenFS ScreenFxFS OverlayVS OverlayFS MenuVS MenuFS MenuFullVS MenuCellsFS MenuSmoothFS MenuCopyFS RaCardFS
        ${SMOOTH_SHADERS})
    if (SH MATCHES "VS$")
        set(shtype vert)
    elseif (SH MATCHES "CS$")
        set(shtype comp)
    else()
        set(shtype frag)
    endif()
    set(out "${FRONTEND_SHADER_DIR}/${SH}.spv.inc")
    add_custom_command(
        OUTPUT "${out}"
        COMMAND "${GLSLC_EXECUTABLE}" -fshader-stage=${shtype} --target-env=vulkan1.1 -O -mfmt=c
            -o "${out}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${SH}.glsl"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${SH}.glsl" ${FRONTEND_SHADER_INCLUDES}
        COMMENT "glslc ${SH}"
        VERBATIM)
    list(APPEND FRONTEND_SHADER_OUT "${out}")
endforeach()
# The fragment shaders that write a scanout image, a second time with the panel's colour
# matrix (shaders/PanelColour.glsl, PanelColour.h): <name>_Colour, from the same file with
# PANEL_COLOUR_SET naming the descriptor set its uniform block takes in that shader's layout
# (after the shader's own sets). Only used while a matrix is not the identity
foreach(ENTRY "ScreenFS=1" "ScreenFxFS=1" "OverlayFS=0" "RaCardFS=1" "MenuFS=1" "MenuCopyFS=1")
    string(REPLACE "=" ";" ENTRY "${ENTRY}")
    list(GET ENTRY 0 SH)
    list(GET ENTRY 1 COLOUR_SET)
    set(out "${FRONTEND_SHADER_DIR}/${SH}_Colour.spv.inc")
    add_custom_command(
        OUTPUT "${out}"
        COMMAND "${GLSLC_EXECUTABLE}" -fshader-stage=frag --target-env=vulkan1.1 -O -mfmt=c
            -DPANEL_COLOUR_SET=${COLOUR_SET}
            -o "${out}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${SH}.glsl"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${SH}.glsl" ${FRONTEND_SHADER_INCLUDES}
        COMMENT "glslc ${SH} with the panel's colour matrix"
        VERBATIM)
    list(APPEND FRONTEND_SHADER_OUT "${out}")
endforeach()
add_custom_target(melonds-nano-shaders DEPENDS ${FRONTEND_SHADER_OUT})

# CpuVariant.cpp runs before the rest of the process on any ARMv8 core (see the file): plain
# ARMv8.0 code whatever CPU the build is for
set_source_files_properties(CpuVariant.cpp PROPERTIES COMPILE_OPTIONS "-mcpu=generic;-march=armv8-a")

add_executable(melonds-nano
    main.cpp
    CpuVariant.cpp
    Platform.cpp
    DrmScanout.cpp
    DrmScanout.h
    GpuDriver.cpp
    GpuDriver.h
    VkPresent.cpp
    VkPresent.h
    MotionSmooth.cpp
    MotionSmooth.h
    SmoothScan.cpp
    SmoothAudit.cpp
    SmoothScan.h
    PipelineCacheFile.h
    ScreenFx.cpp
    ScreenFx.h
    ScreenFxTile.cpp
    ScreenFxTile.h
    PerfOverlay.cpp
    PerfOverlay.h
    LicenseBadge.cpp
    LicenseBadge.h
    VolumeHud.cpp
    VolumeHud.h
    PanelColour.cpp
    PanelColour.h
    MenuGfx.cpp
    MenuGfx.h
    MenuPack.h
    MenuLang.cpp
    MenuLang.h
    MenuDrawList.cpp
    MenuCanvas.cpp
    MenuKeyboard.cpp
    MenuKeyboard.h
    MenuTest.cpp
    MenuTest.h
    Audio.cpp
    Audio.h
    MicIn.cpp
    MicIn.h
    Input.cpp
    Input.h
    InputMap.cpp
    InputMap.h
    EvdevCaps.h
    PowerSleep.cpp
    GpuBusHold.cpp
    GpuBusHold.h
    PowerSleep.h
    NanoProps.h
    ResumeRomCopy.cpp
    ResumeRomCopy.h
    nano_boot_window.h
    Session.cpp
    Session.h
    Settings.cpp
    Settings.h
    UserDirs.cpp
    UserDirs.h
    frontend.h)

add_dependencies(melonds-nano melonds-nano-shaders)
target_include_directories(melonds-nano PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/src")
if (MELONDS_NANO_DRM_INCLUDE)
    target_include_directories(melonds-nano BEFORE PRIVATE "${MELONDS_NANO_DRM_INCLUDE}")
endif()
target_link_libraries(melonds-nano PRIVATE core aaudio log ${CMAKE_DL_LIBS})

# Local wireless play between consoles (Netplay.h): melonDS's own LAN multiplayer
# (src/net/MPInterface, LocalMP and LAN, which its desktop frontend alone builds) and the ENet
# library it speaks through, kept at frontend/enet (ENet 1.3.18, unmodified, MIT: enet/LICENSE).
add_library(melonds-nano-enet STATIC
    enet/callbacks.c
    enet/compress.c
    enet/host.c
    enet/list.c
    enet/packet.c
    enet/peer.c
    enet/protocol.c
    enet/unix.c)
target_include_directories(melonds-nano-enet PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/enet/include")
target_compile_definitions(melonds-nano-enet PRIVATE
    HAS_FCNTL=1 HAS_POLL=1 HAS_GETADDRINFO=1 HAS_GETNAMEINFO=1 HAS_INET_PTON=1 HAS_INET_NTOP=1
    HAS_MSGHDR_FLAGS=1 HAS_SOCKLEN_T=1)
target_compile_options(melonds-nano-enet PRIVATE -w)
target_sources(melonds-nano PRIVATE
    Netplay.cpp
    NetLink.cpp
    DualCapture.cpp
    DualDs.cpp
    DualLink.cpp
    DualNet.cpp
    DualStart.cpp
    "${PROJECT_SOURCE_DIR}/src/net/MPInterface.cpp"
    "${PROJECT_SOURCE_DIR}/src/net/LocalMP.cpp"
    "${PROJECT_SOURCE_DIR}/src/net/LAN.cpp")
target_include_directories(melonds-nano PRIVATE "${PROJECT_SOURCE_DIR}/src/net")
target_link_libraries(melonds-nano PRIVATE melonds-nano-enet)

# The display colour correction (PanelColour.h): the matrices GammaOS publishes for the
# panels are read with the reader the nano programs share (common/src/NanoColorMatrix.cpp,
# nano-common), compiled from where it lies. NANO_COLORMATRIX_READER_ONLY leaves out its
# GLES pass and its use of the platform's libcutils and libutils: melonds-nano draws with
# Vulkan and is built with the NDK alone
set(MELONDS_NANO_COLORMATRIX_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../common/src"
    CACHE PATH "the sources shared by the nano programs (NanoColorMatrix.cpp)")
if (NOT EXISTS "${MELONDS_NANO_COLORMATRIX_DIR}/NanoColorMatrix.cpp")
    message(FATAL_ERROR "melonds-nano: no NanoColorMatrix.cpp in ${MELONDS_NANO_COLORMATRIX_DIR} (set MELONDS_NANO_COLORMATRIX_DIR)")
endif()
target_sources(melonds-nano PRIVATE "${MELONDS_NANO_COLORMATRIX_DIR}/NanoColorMatrix.cpp")
set_source_files_properties(PanelColour.cpp "${MELONDS_NANO_COLORMATRIX_DIR}/NanoColorMatrix.cpp" PROPERTIES
    INCLUDE_DIRECTORIES "${MELONDS_NANO_COLORMATRIX_DIR}"
    COMPILE_DEFINITIONS "NANO_COLORMATRIX_READER_ONLY=1")

# The badge of a console that is not registered (LicenseBadge.h): the verdict the home
# publishes and the badge's picture are the nano programs' shared headers
# (common/src/NanoLicenseState.h and NanoLicenseBadge.h, nano-common), read where they lie
set(MELONDS_NANO_LICENSE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../common/src"
    CACHE PATH "the sources shared by the nano programs (NanoLicenseState.h, NanoLicenseBadge.h)")
if (NOT EXISTS "${MELONDS_NANO_LICENSE_DIR}/NanoLicenseBadge.h")
    message(FATAL_ERROR "melonds-nano: no NanoLicenseBadge.h in ${MELONDS_NANO_LICENSE_DIR} (set MELONDS_NANO_LICENSE_DIR)")
endif()
set_source_files_properties(LicenseBadge.cpp PROPERTIES INCLUDE_DIRECTORIES "${MELONDS_NANO_LICENSE_DIR}")
# The volume slider over a game (VolumeHud.h) is laid out by the same shared sources (NanoSliderHud.h)
set_source_files_properties(VolumeHud.cpp PROPERTIES INCLUDE_DIRECTORIES "${MELONDS_NANO_LICENSE_DIR}")

# The presenter asks the Qualcomm display driver for its own bandwidth figure again with the
# helper the nano programs share (common/src/NanoDrmBandwidth.h, nano-common), read where it lies.
set(MELONDS_NANO_DRM_BANDWIDTH_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../common/src"
    CACHE PATH "Folder with NanoDrmBandwidth.h (nano-common)")
if (NOT EXISTS "${MELONDS_NANO_DRM_BANDWIDTH_DIR}/NanoDrmBandwidth.h")
    message(FATAL_ERROR "melonds-nano: no NanoDrmBandwidth.h in ${MELONDS_NANO_DRM_BANDWIDTH_DIR} (set MELONDS_NANO_DRM_BANDWIDTH_DIR)")
endif()
set_source_files_properties(DrmScanout.cpp PROPERTIES INCLUDE_DIRECTORIES "${MELONDS_NANO_DRM_BANDWIDTH_DIR}")

# the in-game menu's logic, its save state slots and the cheats (zlib: the slot pictures, the cheat database's CRC)
target_sources(melonds-nano PRIVATE
    IngameMenu.cpp
    IngameMenu.h
    StateSlots.cpp
    StateSlots.h
    WirelessIdentity.cpp
    WirelessIdentity.h
    AutoResume.cpp
    AutoResume.h
    Cheats.cpp
    Cheats.h)
target_link_libraries(melonds-nano PRIVATE z)

# games in .zip and .7z archives, unpacked once into the private root (RomArchive.h):
# our own zip and 7z readers, deflate through zlib, and LZMA, LZMA2 and the branch
# filters from the LZMA SDK (public domain) kept in common/lzma (nano-common). Its C
# files are compiled from where they lie, nothing of it is copied here.
target_sources(melonds-nano PRIVATE
    ArchiveRead.cpp
    ArchiveRead.h
    RomArchive.cpp
    RomArchive.h
    UnpackScreen.cpp
    UnpackScreen.h)
# DSi mode: the console a game runs on, the player's BIOS, firmware and NAND files,
# DSiWare installed into a working copy of the NAND, and the screen that asks for
# missing files (DsiMode.h, BiosScreen.h)
target_sources(melonds-nano PRIVATE
    DsiMode.cpp
    DsiMode.h
    BiosScreen.cpp
    BiosScreen.h)
set(MELONDS_NANO_LZMA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../common/lzma"
    CACHE PATH "the LZMA SDK's decoder files (LzmaDec.c)")
if (EXISTS "${MELONDS_NANO_LZMA_DIR}/LzmaDec.c")
    add_library(melonds-nano-lzma STATIC
        "${MELONDS_NANO_LZMA_DIR}/LzmaDec.c"
        "${MELONDS_NANO_LZMA_DIR}/Lzma2Dec.c"
        "${MELONDS_NANO_LZMA_DIR}/Bra.c"
        "${MELONDS_NANO_LZMA_DIR}/Bra86.c"
        "${MELONDS_NANO_LZMA_DIR}/BraIA64.c"
        "${MELONDS_NANO_LZMA_DIR}/Delta.c")
    target_include_directories(melonds-nano-lzma PUBLIC "${MELONDS_NANO_LZMA_DIR}")
    # single threaded decoding only
    target_compile_definitions(melonds-nano-lzma PRIVATE _7ZIP_ST)
    target_link_libraries(melonds-nano PRIVATE melonds-nano-lzma)
    target_compile_definitions(melonds-nano PRIVATE MELONDS_NANO_HAVE_LZMA=1)
else()
    message(WARNING "melonds-nano: no LZMA SDK in ${MELONDS_NANO_LZMA_DIR}: .7z games (and LZMA zips) cannot be unpacked")
endif()

# fast forward's thread levels and real time share (FastForwardSched.h)
target_sources(melonds-nano PRIVATE
    FastForwardSched.cpp
    FastForwardSched.h)

# the 3D scale against the device's memory (ScaleFit.h)
target_sources(melonds-nano PRIVATE
    ScaleFit.cpp
    ScaleFit.h)

# RetroAchievements (RaClient.h): rcheevos, the RetroAchievements library (MIT,
# RetroAchievements.org), used as it is in common/rcheevos
# (nano-common); its C files are compiled from where they lie, nothing of it is copied here.
# Only what a DS game needs: rc_client, the runtime, the API and the ROM hashing (no
# disc, archive or encrypted formats: rhash's aes.c would also clash with the AES of
# melonDS's core). The licence goes with the image (this repository's
# LICENSE.rcheevos).
set(MELONDS_NANO_RCHEEVOS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../common/rcheevos"
    CACHE PATH "rcheevos (include/rc_client.h)")
if (NOT EXISTS "${MELONDS_NANO_RCHEEVOS_DIR}/include/rc_client.h")
    message(FATAL_ERROR "melonds-nano: no rcheevos in ${MELONDS_NANO_RCHEEVOS_DIR} (set MELONDS_NANO_RCHEEVOS_DIR)")
endif()
file(GLOB MELONDS_NANO_RC_SRC
    "${MELONDS_NANO_RCHEEVOS_DIR}/src/*.c"
    "${MELONDS_NANO_RCHEEVOS_DIR}/src/rcheevos/*.c"
    "${MELONDS_NANO_RCHEEVOS_DIR}/src/rapi/*.c")
list(APPEND MELONDS_NANO_RC_SRC
    "${MELONDS_NANO_RCHEEVOS_DIR}/src/rhash/hash.c"
    "${MELONDS_NANO_RCHEEVOS_DIR}/src/rhash/hash_rom.c"
    "${MELONDS_NANO_RCHEEVOS_DIR}/src/rhash/md5.c")
add_library(melonds-nano-rcheevos STATIC ${MELONDS_NANO_RC_SRC})
target_include_directories(melonds-nano-rcheevos
    PUBLIC "${MELONDS_NANO_RCHEEVOS_DIR}/include"
    PRIVATE "${MELONDS_NANO_RCHEEVOS_DIR}/src" "${MELONDS_NANO_RCHEEVOS_DIR}/src/rcheevos")
# (these change what rc_hash.h and rc_client.h declare: public)
target_compile_definitions(melonds-nano-rcheevos PUBLIC
    RC_DISABLE_LUA RC_CLIENT_SUPPORTS_HASH RC_HASH_NO_DISC RC_HASH_NO_ZIP RC_HASH_NO_ENCRYPTED)
target_compile_options(melonds-nano-rcheevos PRIVATE -std=gnu11 -w)
# melonds-nano's version, the one number RetroAchievements knows this build by: the
# User-Agent is "GammaOS-MelonDSNano/<version> (Android <release>) rcheevos/<version>".
# Numeric (major.minor.patch) and raised for every release build of the prebuilt
# (build-core.sh says which one it built); never reused, never taken from another
# client. RETROACHIEVEMENTS.md keeps the history.
set(MELONDS_NANO_VERSION "1.0.4")
if (NOT MELONDS_NANO_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "melonds-nano: MELONDS_NANO_VERSION must be numeric, major.minor.patch")
endif()
target_compile_definitions(melonds-nano PRIVATE MELONDS_NANO_VERSION_STRING="${MELONDS_NANO_VERSION}")
target_sources(melonds-nano PRIVATE
    RaClient.cpp
    RaClient.h
    RaOffline.cpp
    RaOffline.h
    RaTransport.cpp
    RaTransport.h)
# (RaOffline uses rcheevos' MD5 for the queue's chain)
target_include_directories(melonds-nano PRIVATE "${MELONDS_NANO_RCHEEVOS_DIR}/src/rhash")
target_link_libraries(melonds-nano PRIVATE melonds-nano-rcheevos)

# RetroAchievements on screen (RaUi.h): the gameplay cards, the menu's pages,
# and the on-screen keyboard, whose key tables are GammaOS's own (the nano
# home's NanoOskLayouts.h, read where they lie)
set(MELONDS_NANO_OSK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../common/src"
    CACHE PATH "the sources shared by the nano programs (NanoOskLayouts.h)")
if (NOT EXISTS "${MELONDS_NANO_OSK_DIR}/NanoOskLayouts.h")
    message(FATAL_ERROR "melonds-nano: no NanoOskLayouts.h in ${MELONDS_NANO_OSK_DIR} (set MELONDS_NANO_OSK_DIR)")
endif()
set_source_files_properties(MenuKeyboard.cpp PROPERTIES INCLUDE_DIRECTORIES "${MELONDS_NANO_OSK_DIR}")
target_sources(melonds-nano PRIVATE
    RaUi.cpp
    RaUi.h
    RaCards.cpp
    RaCards.h
    IngameMenuRa.cpp
    IngameMenuCheats.cpp)
