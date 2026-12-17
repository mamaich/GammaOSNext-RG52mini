# CMake toolchain for the nano programs that are platform programs (the home, drastic-nano,
# the azahar-nano frontend): the Android NDK's compiler, building against platform/ of this
# repository instead of the NDK's own headers and libraries.
#
#   cmake -DCMAKE_TOOLCHAIN_FILE=<nano-common>/platform/toolchain.cmake -DANDROID_NDK=<ndk> ...
#
# platform/ holds what Soong gives these programs in a GammaOS tree (export-platform.py): the
# platform headers, link stubs of the platform libraries and the flags. NanoPlatform.cmake
# applies them to a target.

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

if (NOT ANDROID_NDK)
    foreach (_var ANDROID_NDK ANDROID_NDK_HOME ANDROID_NDK_ROOT)
        if (NOT ANDROID_NDK AND DEFINED ENV{${_var}})
            set(ANDROID_NDK "$ENV{${_var}}")
        endif()
    endforeach()
endif()
if (NOT EXISTS "${ANDROID_NDK}/toolchains/llvm/prebuilt/linux-x86_64/bin/clang")
    message(FATAL_ERROR "nano-common: set ANDROID_NDK to an Android NDK (r27c)")
endif()
set(ANDROID_NDK "${ANDROID_NDK}" CACHE PATH "Android NDK")
# try_compile projects need it too
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES ANDROID_NDK)

set(NANO_PLATFORM_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(NANO_NDK_LLVM "${ANDROID_NDK}/toolchains/llvm/prebuilt/linux-x86_64")

set(CMAKE_C_COMPILER "${NANO_NDK_LLVM}/bin/clang")
set(CMAKE_CXX_COMPILER "${NANO_NDK_LLVM}/bin/clang++")
set(CMAKE_ASM_COMPILER "${NANO_NDK_LLVM}/bin/clang")
set(CMAKE_AR "${NANO_NDK_LLVM}/bin/llvm-ar" CACHE FILEPATH "")
set(CMAKE_RANLIB "${NANO_NDK_LLVM}/bin/llvm-ranlib" CACHE FILEPATH "")
set(CMAKE_STRIP "${NANO_NDK_LLVM}/bin/llvm-strip" CACHE FILEPATH "")

# the platform's own target: every API is there, as for anything built inside the tree
set(CMAKE_C_COMPILER_TARGET aarch64-linux-android10000)
set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-android10000)
set(CMAKE_ASM_COMPILER_TARGET aarch64-linux-android10000)

# nothing links without the platform's start files and libraries, which a target gets from
# NanoPlatform.cmake; CMake's own compiler checks only compile
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# the libraries are found on the device, never where the stubs lie
set(CMAKE_SKIP_RPATH TRUE)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# an executable starts and ends with bionic's start files, as Soong links it
set(CMAKE_CXX_LINK_EXECUTABLE
    "<CMAKE_CXX_COMPILER> ${NANO_PLATFORM_DIR}/lib/crtbegin_dynamic.o <OBJECTS> <LINK_LIBRARIES> ${NANO_PLATFORM_DIR}/lib/crtend_android.o -o <TARGET> <FLAGS> <CMAKE_CXX_LINK_FLAGS> <LINK_FLAGS>")
set(CMAKE_C_LINK_EXECUTABLE "${CMAKE_CXX_LINK_EXECUTABLE}")
