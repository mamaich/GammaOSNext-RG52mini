#!/bin/bash
# Builds melonds-nano (melonDS with the GammaOS Vulkan renderer and the DRM/KMS frontend)
# and installs the executable the image ships into prebuilt/melonds-nano.
#
# melonDS itself is the submodule upstream/melonDS and is never edited. tools/source-tree.sh
# copies it to the work folder's src/, applies patches/ there and adds the files of core/;
# that tree is what CMake configures, and it compiles frontend/ straight from this folder.
#
# The frontend talks to the panels with plain DRM ioctls (kernel UAPI headers from
# external/libdrm/include, no libdrm library), loads libvulkan.so with dlopen and plays
# through AAudio, so it is a self-contained NDK executable (static libc++) that the
# image installs as a prebuilt (Android.bp).
#
# Needs only this repository: in a GammaOS tree (where gammaos/build-nano-cores.sh runs it
# before the image build) it works in out/melonds-nano, in a lone clone in .build/ here
# (tools/env.sh). The Android NDK r27c, CMake (3.25 or newer) and Ninja are found or fetched
# by common/tools/toolchain.sh (set ANDROID_NDK to use an NDK r27c you already have). The
# LZMA SDK's decoder for .7z games, rcheevos for RetroAchievements and the on-screen keyboard
# layouts are compiled from the submodule common/ (nano-common).
#
# Environment:
#   MELONDS_NANO_SKIP_BUILD=1  keep the executable already in prebuilt/
#   MELONDS_NANO_JOBS=N        parallel jobs (default: nproc)
#   MELONDS_NANO_WORK=<dir>    where to build (default: see above)
#   MELONDS_NANO_SYMBOLS=1     keep the symbols (simpleperf), installed unstripped
#   MELONDS_NANO_PGO=0         ignore the checked-in profile (default: use
#                              pgo/melonds-nano.profdata when it exists)
#   MELONDS_NANO_ARMV80=0      skip the second executable for ARMv8.0 CPUs (below)
#   MELONDS_NANO_BOLT=0        skip the layout pass over the linked executable (default:
#                              run it when pgo/melonds-nano.fdata exists)
#   MELONDS_NANO_BOLT_OPTIONAL=1  when the layout pass cannot be applied, install the plain
#                              executable with a warning instead of failing the build
#
# Version: MELONDS_NANO_VERSION in frontend/CMakeLists.txt is the one number the
# RetroAchievements User-Agent carries ("GammaOS-MelonDSNano/<version> ..."). Raise it for
# every release build of the prebuilt (numeric, never reused) and add the line to the
# history in RETROACHIEVEMENTS.md. The GDB stub stays off
# (-DENABLE_GDBSTUB=OFF below): no debugger can attach to a shipped build.
#
# Two executables: melonds-nano, built for the Cortex-A55 (ARMv8.2: the RG DS and the RG DS
# Plus), and melonds-nano-armv80, the same sources for ARMv8.0 cores without the LSE atomics
# and RCpc loads (the Kryo 260 of the Retroid Pocket Duo Lite, where the A55 build stops at
# its first ldaddal with SIGILL). melonds-nano looks at the CPU before anything else runs
# (frontend/CpuVariant.cpp) and hands over to melonds-nano-armv80 when the CPU lacks the
# atomics, so the A55 devices keep running exactly the A55 build. The second one gets the
# PGO profile too (it is matched by function), not the layout pass (that profile is made
# for the A55 build's code).
#
# Profile guided optimisation: the profile is taken on a device with tools/pgo-train.sh
# (instrumented build, the benchmark scenes, llvm-profdata merge) and checked in as
# pgo/melonds-nano.profdata. Refresh it after larger changes to the emulation
# core; a changed profile rebuilds everything here. The checked-in profile names the
# source files from "<core>/" and "<repo>/"; the build uses a copy with its own folders
# filled in (common/tools/pgo-names.sh), so the profile fits wherever the sources lie.
#
# Layout pass: after linking, the NDK's llvm-bolt reorders the basic blocks and the
# functions of the executable by what ran in the scenes of tools/bolt-train.sh
# (profile checked in as pgo/melonds-nano.fdata, next to the PGO profile) and
# moves the code that never ran out of the way. Behaviour is unchanged; the emulation
# thread just misses the instruction cache less. Take the layout profile after the PGO
# profile (pgo-train.sh, then bolt-train.sh). Without the profile the pass is skipped
# with a note. With it, a pass that cannot be applied (llvm-bolt or python3 missing,
# llvm-bolt failing, the reordered code not fitting the old .text, the output not
# repacking) fails the build, and prebuilt/ keeps what it had: a build that lost its
# layout runs a few percent slower and once shipped that way unnoticed. Retrain the
# layout profile then (bolt-train.sh), or set MELONDS_NANO_BOLT_OPTIONAL=1 to install
# the plain executable with a warning, as before.

set -euo pipefail

if [ "${MELONDS_NANO_SKIP_BUILD:-0}" = "1" ]; then
    echo "melonds-nano: MELONDS_NANO_SKIP_BUILD=1, keeping the prebuilt executable"
    exit 0
fi

. "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/tools/env.sh"
BUILD="$WORK/build"
DEST="$REPO/prebuilt"
JOBS="${MELONDS_NANO_JOBS:-$(nproc)}"
SYMBOLS="${MELONDS_NANO_SYMBOLS:-0}"
PGO="${MELONDS_NANO_PGO:-1}"
PGO_PROFILE="$REPO/pgo/melonds-nano.profdata"
BOLT="${MELONDS_NANO_BOLT:-1}"
BOLT_PROFILE="$REPO/pgo/melonds-nano.fdata"
BOLT_OPTIONAL="${MELONDS_NANO_BOLT_OPTIONAL:-0}"

# A layout pass that was asked for and cannot be applied: the build fails (see the top),
# unless MELONDS_NANO_BOLT_OPTIONAL=1 lets the plain executable through
layout_failed() {
    if [ "$BOLT_OPTIONAL" = "1" ]; then
        echo "melonds-nano: WARNING, $1; installing the plain executable (MELONDS_NANO_BOLT_OPTIONAL=1)" >&2
        return 0
    fi
    echo "melonds-nano: ERROR, $1. The build stops here and prebuilt/ is unchanged: retrain the" >&2
    echo "melonds-nano: layout profile (tools/bolt-train.sh), or set MELONDS_NANO_BOLT_OPTIONAL=1 to" >&2
    echo "melonds-nano: install the plain executable, or MELONDS_NANO_BOLT=0 to skip the pass" >&2
    exit 1
}

if [ ! -x "$NDK/shader-tools/linux-x86_64/glslc" ]; then
    echo "melonds-nano: $NDK has no shader-tools/linux-x86_64/glslc" >&2
    exit 1
fi

# --- The source tree: upstream/melonDS with patches/ applied and core/ added ----------
"$REPO/tools/source-tree.sh" stage "$SRC"

# --- Configure (when new or the settings changed) and build -------------------------
# Only the target CPU is set here. CMakeLists.txt adds -fno-stack-protector,
# -U_FORTIFY_SOURCE and -fomit-frame-pointer for every Android build (this one and the
# instrumented PGO build from pgo-train.sh), on top of the NDK toolchain defaults.
CPU_FLAGS="-mcpu=cortex-a55"
STRIP_OPT=ON
if [ "$SYMBOLS" = "1" ]; then
    CPU_FLAGS="$CPU_FLAGS -g1"
    STRIP_OPT=OFF
fi
PGO_USE=""
PGO_SUM="none"
if [ "$PGO" != "0" ] && [ -f "$PGO_PROFILE" ]; then
    PGO_USE="$PGO_PROFILE"
    PGO_SUM="$(md5sum "$PGO_PROFILE" | cut -d' ' -f1)"
fi
PGO_LABEL="${PGO_USE#$REPO/}"
PGO_LABEL="${PGO_LABEL:-none}"
if [ -n "$PGO_USE" ]; then
    # the copy of the profile that names this tree's files (see the top)
    PGO_USE="$WORK/melonds-nano.local.profdata"
    "$REPO/common/tools/pgo-names.sh" local "$LLVM_BIN/llvm-profdata" "$PGO_PROFILE" "$PGO_USE" "${PGO_NAMES[@]}"
fi

# The layout pass needs the relocations (-Wl,--emit-relocs keeps them in the linked
# file, the code is the same) and the symbol table, so the link is not stripped; the
# installed copy is stripped further down like before.
LLVM_BIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
BOLT_USE=""
LINK_FLAGS=""
if [ "$BOLT" != "0" ] && [ -f "$BOLT_PROFILE" ]; then
    if [ ! -x "$LLVM_BIN/llvm-bolt" ]; then
        layout_failed "no llvm-bolt in $NDK for the layout pass"
    elif ! command -v python3 >/dev/null 2>&1; then
        layout_failed "no python3 for the layout pass"
    else
        BOLT_USE="$BOLT_PROFILE"
        LINK_FLAGS="-Wl,--emit-relocs"
        STRIP_OPT=OFF
    fi
fi
CONFIG="$NDK|$CPU_FLAGS|$STRIP_OPT|$LINK_FLAGS|$CMAKE|$REPO|$SRC|pgo:$PGO_SUM"
CONFIG_STAMP="$BUILD/.gammaos_config"
if [ ! -f "$BUILD/build.ninja" ] || [ "$(cat "$CONFIG_STAMP" 2>/dev/null)" != "$CONFIG" ]; then
    echo "melonds-nano: configuring (flags: $CPU_FLAGS, strip: $STRIP_OPT, profile: ${PGO_LABEL})"
    # objects do not depend on the profile file, so a different profile needs a clean build
    if [ "$(cat "$CONFIG_STAMP" 2>/dev/null | sed 's/.*|pgo://')" != "$PGO_SUM" ]; then
        rm -rf "$BUILD"
    fi
    rm -f "$BUILD/CMakeCache.txt"
    "$CMAKE" -S "$SRC" -B "$BUILD" -G Ninja \
        -DCMAKE_MAKE_PROGRAM="$NINJA" \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_NDK="$NDK" \
        -DANDROID_ABI=arm64-v8a \
        -DANDROID_PLATFORM=android-30 \
        -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_FLAGS="$CPU_FLAGS" \
        -DCMAKE_CXX_FLAGS="$CPU_FLAGS" \
        -DCMAKE_EXE_LINKER_FLAGS="$LINK_FLAGS" \
        -DBUILD_QT_SDL=OFF \
        -DENABLE_GDBSTUB=OFF \
        -DENABLE_OGLRENDERER=OFF \
        -DENABLE_JIT=ON \
        -DENABLE_VKRENDERER=ON \
        -DBUILD_MELONDS_NANO=ON \
        -DENABLE_LTO_RELEASE=ON \
        -DMELONDS_STRIP="$STRIP_OPT" \
        -DMELONDS_PGO_GENERATE= \
        -DMELONDS_PGO_USE="$PGO_USE" \
        -DMELONDS_NANO_DIR="$REPO"
    printf '%s' "$CONFIG" > "$CONFIG_STAMP"
fi

echo "melonds-nano: building version $(sed -n 's/^set(MELONDS_NANO_VERSION "\(.*\)")$/\1/p' "$REPO/frontend/CMakeLists.txt") (${JOBS} jobs)"
"$NINJA" -C "$BUILD" -j "$JOBS" melonds-nano

# --- Install into the image's prebuilt folder -----------------------------------
OUT_BIN="$(find "$BUILD" -name melonds-nano -type f -perm -u+x -not -path '*/CMakeFiles/*' | head -1)"
if [ -z "$OUT_BIN" ]; then
    echo "melonds-nano: built executable not found under $BUILD" >&2
    exit 1
fi
STRIP="$LLVM_BIN/llvm-strip"
mkdir -p "$DEST"

# --- Layout pass -----------------------------------------------------------------
# -use-old-text puts the reordered code back into the .text of the linked file (hot
# part first, on a page boundary, the never-run part behind it), so the executable
# keeps its size and the code stays as close to the JIT buffer in the bss as before.
# -hot-text=0: llvm-bolt would otherwise reserve room up to the next 2 MB boundary
# behind the hot part (for its own huge page remapping, which is not used here) and
# then never fit. Should the new code not fit the old .text one day (it is about as
# large, the slack is a few tens of KB), llvm-bolt tries to place it behind the
# 128 MB bss, where the library calls no longer reach their stubs, and fails; the
# build fails then (layout_failed above).
BOLTED=""
if [ -n "$BOLT_USE" ]; then
    echo "melonds-nano: layout pass (profile: ${BOLT_USE#$REPO/})"
    BOLT_OUT="$BUILD/melonds-nano.bolt"
    BOLT_LOG="$BUILD/melonds-nano.bolt.log"
    BOLT_ARGS="-reorder-blocks=ext-tsp -reorder-functions=cdsort -split-functions -split-all-cold -icf=1 -use-old-text -align-text=4096 -hot-text=0"
    if [ "$SYMBOLS" = "1" ]; then
        BOLT_ARGS="$BOLT_ARGS -update-debug-sections"
    fi
    rm -f "$BOLT_OUT"
    if "$LLVM_BIN/llvm-bolt" "$OUT_BIN" -data="$BOLT_USE" -o "$BOLT_OUT" $BOLT_ARGS >"$BOLT_LOG" 2>&1; then
        grep -E "have non-empty execution profile|stale|basic block reordering modified" "$BOLT_LOG" | sed 's/^BOLT-[A-Z]*: /melonds-nano:   /' || true
        if grep -q "using original .text for new code" "$BOLT_LOG"; then
            BOLTED="$BOLT_OUT"
        else
            layout_failed "the reordered code did not go into the old .text ($(grep -m1 -o "original .text too small.*" "$BOLT_LOG" || echo "see $BOLT_LOG"))"
        fi
    else
        layout_failed "llvm-bolt failed (see $BOLT_LOG)"
    fi
fi

if [ -n "$BOLTED" ]; then
    # llvm-bolt leaves a hole as large as the bss in its output; llvm-strip closes it
    # and elf-align-tail.py makes the result loadable again (see that file)
    if [ "$SYMBOLS" = "1" ]; then
        "$LLVM_BIN/llvm-objcopy" "$BOLTED" "$BOLTED.packed"
    else
        "$STRIP" -o "$BOLTED.packed" "$BOLTED"
    fi
    if python3 "$REPO/tools/elf-align-tail.py" "$BOLTED.packed" "$DEST/melonds-nano.tmp"; then
        rm -f "$BOLTED" "$BOLTED.packed"
    else
        rm -f "$BOLTED" "$BOLTED.packed" "$DEST/melonds-nano.tmp"
        BOLTED=""
        layout_failed "could not repack the llvm-bolt output"
    fi
fi
if [ -z "$BOLTED" ]; then
    if [ "$SYMBOLS" = "1" ]; then
        cp "$OUT_BIN" "$DEST/melonds-nano.tmp"
    else
        "$STRIP" -o "$DEST/melonds-nano.tmp" "$OUT_BIN"
    fi
fi
chmod 0755 "$DEST/melonds-nano.tmp"
mv -f "$DEST/melonds-nano.tmp" "$DEST/melonds-nano"

echo "melonds-nano: executable installed into prebuilt/"

# --- The ARMv8.0 executable (see the top) ------------------------------------------
if [ "${MELONDS_NANO_ARMV80:-1}" != "0" ]; then
    BUILD80="$WORK/build-armv80"
    CPU80="-march=armv8-a+crc+aes+sha2 -mtune=cortex-a55 -DMELONDS_NANO_ARMV80=1"
    if [ "$SYMBOLS" = "1" ]; then
        CPU80="$CPU80 -g1"
    fi
    CONFIG80="$NDK|$CPU80|$STRIP_OPT|$CMAKE|$REPO|$SRC|pgo:$PGO_SUM"
    STAMP80="$BUILD80/.gammaos_config"
    if [ ! -f "$BUILD80/build.ninja" ] || [ "$(cat "$STAMP80" 2>/dev/null)" != "$CONFIG80" ]; then
        echo "melonds-nano: configuring the ARMv8.0 executable"
        if [ "$(cat "$STAMP80" 2>/dev/null | sed 's/.*|pgo://')" != "$PGO_SUM" ]; then
            rm -rf "$BUILD80"
        fi
        rm -f "$BUILD80/CMakeCache.txt"
        "$CMAKE" -S "$SRC" -B "$BUILD80" -G Ninja \
            -DCMAKE_MAKE_PROGRAM="$NINJA" \
            -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
            -DANDROID_NDK="$NDK" \
            -DANDROID_ABI=arm64-v8a \
            -DANDROID_PLATFORM=android-30 \
            -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
            -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_C_FLAGS="$CPU80" \
            -DCMAKE_CXX_FLAGS="$CPU80" \
            -DCMAKE_EXE_LINKER_FLAGS="" \
            -DBUILD_QT_SDL=OFF \
            -DENABLE_GDBSTUB=OFF \
            -DENABLE_OGLRENDERER=OFF \
            -DENABLE_JIT=ON \
            -DENABLE_VKRENDERER=ON \
            -DBUILD_MELONDS_NANO=ON \
            -DENABLE_LTO_RELEASE=ON \
            -DMELONDS_STRIP="$STRIP_OPT" \
            -DMELONDS_PGO_GENERATE= \
            -DMELONDS_PGO_USE="$PGO_USE" \
            -DMELONDS_NANO_DIR="$REPO"
        printf '%s' "$CONFIG80" > "$STAMP80"
    fi
    "$NINJA" -C "$BUILD80" -j "$JOBS" melonds-nano
    OUT80="$(find "$BUILD80" -name melonds-nano -type f -perm -u+x -not -path '*/CMakeFiles/*' | head -1)"
    if [ -z "$OUT80" ]; then
        echo "melonds-nano: the ARMv8.0 executable was not found under $BUILD80" >&2
        exit 1
    fi
    if [ "$SYMBOLS" = "1" ]; then
        cp "$OUT80" "$DEST/melonds-nano-armv80.tmp"
    else
        "$STRIP" -o "$DEST/melonds-nano-armv80.tmp" "$OUT80"
    fi
    chmod 0755 "$DEST/melonds-nano-armv80.tmp"
    mv -f "$DEST/melonds-nano-armv80.tmp" "$DEST/melonds-nano-armv80"
    echo "melonds-nano: ARMv8.0 executable installed into prebuilt/"
fi

# The signed record of what prebuilt/ holds (common/tools/module-pack.py): the image installs
# it. It is renewed only when a built file changed, and only where the signing key is: the
# file MODULE_SIGNING_KEY names, else ~/.gammaos/module_signing_key.pem. Without a key a
# changed build keeps its old record, and the image build says so.
if ! python3 "$REPO/common/tools/module-pack.py" check --repo "$REPO" >/dev/null 2>&1; then
    RECORD_KEY="${MODULE_SIGNING_KEY:-$HOME/.gammaos/module_signing_key.pem}"
    if [ -f "$RECORD_KEY" ]; then
        python3 "$REPO/common/tools/module-pack.py" record --repo "$REPO" --key "$RECORD_KEY" \
            || echo "melonds-nano: prebuilt/module.record could not be renewed"
    else
        echo "melonds-nano: no signing key, prebuilt/module.record does not match this build"
    fi
fi
