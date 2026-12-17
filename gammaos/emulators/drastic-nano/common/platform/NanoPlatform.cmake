# Applies what Soong gives a nano platform program to a CMake target, from platform/modules
# (written by export-platform.py). Use with platform/toolchain.cmake.
#
#   include(<nano-common>/platform/NanoPlatform.cmake)
#   nano_platform_compile(<target> <program> <part>)   flags and platform include folders
#   nano_platform_link(<target> <program>)             link flags and libraries of the program
#
# <program> is gammaos-nano, drastic-nano or azahar-nano. <part> is the program itself or one of
# the static libraries built with it (liba52_nano, libnanosvg_nano, librcheevos_nano); a
# library named "own" in the program's link.libs must be a target of that name.
#
# The target's own include folders (target_include_directories) come before the platform's.

if (NOT NANO_PLATFORM_DIR)
    message(FATAL_ERROR "nano-common: configure with -DCMAKE_TOOLCHAIN_FILE=<nano-common>/platform/toolchain.cmake")
endif()

# -Werror is for the compiler the tree builds with; another release of clang warns elsewhere.
# The debug sections stay as the linker writes them (the installed program is stripped).
set(_NANO_PLATFORM_DROP_COMPILE "-Werror")
set(_NANO_PLATFORM_DROP_LINK "-Wl,--compress-debug-sections=zstd")

function(_nano_platform_lines out file)
    set(result "")
    if (EXISTS "${file}")
        file(STRINGS "${file}" lines)
        foreach (line IN LISTS lines)
            if (NOT line STREQUAL "")
                list(APPEND result "${line}")
            endif()
        endforeach()
    endif()
    set(${out} "${result}" PARENT_SCOPE)
endfunction()

function(nano_platform_compile target program part)
    set(dir "${NANO_PLATFORM_DIR}/modules/${program}")
    set(found FALSE)
    foreach (pair "c;C" "cxx;CXX" "asm;ASM")
        list(GET pair 0 suffix)
        list(GET pair 1 lang)
        if (NOT EXISTS "${dir}/${part}.${suffix}.flags")
            continue()
        endif()
        set(found TRUE)
        _nano_platform_lines(flags "${dir}/${part}.${suffix}.flags")
        list(REMOVE_ITEM flags ${_NANO_PLATFORM_DROP_COMPILE})
        _nano_platform_lines(includes "${dir}/${part}.${suffix}.includes")
        foreach (entry IN LISTS includes)
            string(REGEX MATCH "^([^ ]+) (.+)$" _ "${entry}")
            # one argument each, so the order Soong uses is kept and nothing is merged
            list(APPEND flags "${CMAKE_MATCH_1}${NANO_PLATFORM_DIR}/include/${CMAKE_MATCH_2}")
        endforeach()
        foreach (flag IN LISTS flags)
            target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:${lang}>:${flag}>")
        endforeach()
    endforeach()
    if (NOT found)
        message(FATAL_ERROR "nano-common: platform/modules/${program} has no flags for ${part}")
    endif()
endfunction()

function(nano_platform_link target program)
    set(dir "${NANO_PLATFORM_DIR}/modules/${program}")
    _nano_platform_lines(flags "${dir}/link.flags")
    list(REMOVE_ITEM flags ${_NANO_PLATFORM_DROP_LINK})
    target_link_options(${target} PRIVATE ${flags})

    file(GLOB builtins_dirs "${NANO_NDK_LLVM}/lib/clang/*/lib/linux")
    list(GET builtins_dirs 0 builtins_dir)
    _nano_platform_lines(libs "${dir}/link.libs")
    set(items "")
    foreach (entry IN LISTS libs)
        string(REGEX MATCH "^([^ ]+) (.+)$" _ "${entry}")
        if (CMAKE_MATCH_1 STREQUAL "shared" OR CMAKE_MATCH_1 STREQUAL "static")
            list(APPEND items "${NANO_PLATFORM_DIR}/lib/${CMAKE_MATCH_2}")
        elseif (CMAKE_MATCH_1 STREQUAL "ndk")
            list(APPEND items "${builtins_dir}/${CMAKE_MATCH_2}")
        elseif (CMAKE_MATCH_1 STREQUAL "own")
            list(APPEND items "${CMAKE_MATCH_2}")
        else()
            list(APPEND items "${CMAKE_MATCH_2}")
        endif()
    endforeach()
    target_link_libraries(${target} PRIVATE ${items})
endfunction()
