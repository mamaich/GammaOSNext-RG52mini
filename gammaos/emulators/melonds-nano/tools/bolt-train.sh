#!/bin/bash
# Refreshes the layout profile build-core.sh hands to llvm-bolt
# (pgo/melonds-nano.fdata, used when MELONDS_NANO_BOLT is not 0).
#
# llvm-bolt rearranges the finished executable: the basic blocks that run are packed
# together in the order they run in, functions that call each other sit next to each
# other and everything that never ran moves out of the way. The emulator spends a
# large part of its time waiting for instructions on the small cores of the handhelds,
# so this is worth a few percent of the emulation thread there. It needs to know what
# ran, which is what this script records:
#
#   1. builds melonds-nano exactly like build-core.sh does (same flags, same PGO
#      profile) but linked with its relocations kept, in out/melonds-nano/bolt-gen,
#   2. lets llvm-bolt add counters to that executable; the counting runtime for arm64
#      is not part of the NDK (it ships the x86-64 one only), so it is compiled here
#      from the three LLVM source files of the same release, downloaded once into
#      out/melonds-nano/bolt-rt,
#   3. runs the counting executable on a device over adb for every scene below (each
#      run writes its counts when it exits normally),
#   4. pulls the counts and merges them with the NDK merge-fdata.
#
# Run it after pgo-train.sh (the PGO profile decides what the compiler emits, so the
# layout profile has to be taken from a build that used the current one) and again
# whenever the emulation core changed a lot. A stale profile still builds: functions
# that changed are left as the linker placed them.
#
# Environment:
#   ADB="adb -s <serial>"        device to train on (default: adb)
#   BOLT_DEVICE_DIR=/data/local/tmp/melonds-nano-bolt   writable directory on the device
#   BOLT_SCENES="rom|seconds|extra args;..."            scenes, paths as seen on the device;
#                                                       default: the ones below in
#                                                       /data/local/tmp/mvk (rom/, states/)
#   BOLT_SCALE=4                  render scale the scenes run at
#   BOLT_BUILD_ONLY=1             build the counting executable, leave it at $WORK/bolt-gen/
#                                 melonds-nano.counting and stop (for runs the scenes cannot make,
#                                 such as a Netplay session between two consoles: run it there with
#                                 BOLT_DEVICE_DIR created on each console; each run writes
#                                 counts.fdata there)
#   BOLT_EXTRA_FDATA=<dir>        counts of such runs (*.fdata), merged in with the scenes'
# The scenes need the panels free (stop gammaos-nano first) and the screens on.
# Every adb call holds BOLT_DEVICE_LOCK (default /tmp/melonds_device.lock) so training
# never overlaps another run on the same device; the device directory is removed on any exit.
# Needs the same NDK and CMake as build-core.sh (ANDROID_NDK, or out/melonds-nano/)
# and, the first time, network access for the runtime sources.

set -euo pipefail

. "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"
BUILD="$WORK/bolt-gen"
RT_DIR="$WORK/bolt-rt"
ADB="${ADB:-adb}"
DEV_DIR="${BOLT_DEVICE_DIR:-/data/local/tmp/melonds-nano-bolt}"
SCALE="${BOLT_SCALE:-4}"
SCENES="${BOLT_SCENES:-/data/local/tmp/mvk/rom/gsun.nds|45|--load-state /data/local/tmp/mvk/states/g3_gs9750.mst;/data/local/tmp/mvk/rom/gsun.nds|45|--load-state /data/local/tmp/mvk/states/bench_gs_u1.mst;/data/local/tmp/mvk/rom/gsun.nds|40|--load-state /data/local/tmp/mvk/states/bench_gsun_user.mst;/data/local/tmp/mvk/rom/pkw2.nds|50|--load-state /data/local/tmp/mvk/states/bench_pkw2.mst;/data/local/tmp/mvk/rom/sonicrush.nds|50|;/data/local/tmp/mvk/rom/gsun.nds|90|}"
PGO_PROFILE="$REPO/pgo/melonds-nano.profdata"
OUT="$REPO/pgo/melonds-nano.fdata"
LOCK="${BOLT_DEVICE_LOCK:-/tmp/melonds_device.lock}"
# the LLVM release the NDK r27c tools were cut from
RT_TAG="llvmorg-18.1.8"
RT_URL="https://raw.githubusercontent.com/llvm/llvm-project/$RT_TAG/bolt/runtime"

# adb under the shared device lock, one short section per call
dev() { flock "$LOCK" $ADB "$@"; }

for tool in llvm-bolt merge-fdata; do
    if [ ! -x "$LLVM_BIN/$tool" ]; then
        echo "bolt-train: $LLVM_BIN/$tool is missing" >&2
        exit 1
    fi
done

mkdir -p "$WORK" "$RT_DIR"

# --- counting runtime for arm64 --------------------------------------------------
# Freestanding (raw system calls, no libc), so it only needs the NDK compiler.
# Atomics are kept inline: the runtime is linked into the executable by llvm-bolt
# itself, which has no compiler support library to take the helper calls from.
RT_LIB="$RT_DIR/libbolt_rt_instr.a"
if [ ! -f "$RT_LIB" ]; then
    echo "bolt-train: building the arm64 counting runtime ($RT_TAG)"
    for f in instr.cpp common.h sys_aarch64.h; do
        if [ ! -s "$RT_DIR/$f" ]; then
            if command -v curl >/dev/null 2>&1; then
                curl -fL --retry 3 -o "$RT_DIR/$f" "$RT_URL/$f"
            else
                wget -O "$RT_DIR/$f" "$RT_URL/$f"
            fi
        fi
    done
    : > "$RT_DIR/config.h"
    "$LLVM_BIN/clang++" --target=aarch64-linux-android30 -DHAVE_ELF_H -O3 -std=c++17 \
        -ffreestanding -fno-exceptions -fno-rtti -fno-stack-protector -fPIC \
        -mgeneral-regs-only -mno-outline-atomics -w \
        -I"$RT_DIR" -c "$RT_DIR/instr.cpp" -o "$RT_DIR/instr.o"
    "$LLVM_BIN/llvm-ar" rcs "$RT_LIB.tmp" "$RT_DIR/instr.o"
    mv -f "$RT_LIB.tmp" "$RT_LIB"
fi

# --- the executable to count in ----------------------------------------------------
# llvm-bolt writes the counts from a destructor slot of the executable, and
# melonds-nano has none of its own, so one empty destructor is linked in here. It
# does not change any other function, and the profile is matched by function name.
HOOK_C="$BUILD-hook.c"
HOOK_O="$BUILD-hook.o"
printf '__attribute__((destructor)) static void gammaos_layout_profile_exit(void) {}\n' > "$HOOK_C"
"$LLVM_BIN/clang" --target=aarch64-linux-android30 -O2 -fPIC -c "$HOOK_C" -o "$HOOK_O"

"$REPO/tools/source-tree.sh" stage "$SRC"

PGO_USE=""
if [ -f "$PGO_PROFILE" ]; then
    # the copy of the profile that names this tree's files, as build-core.sh uses it
    PGO_USE="$WORK/melonds-nano.local.profdata"
    "$REPO/common/tools/pgo-names.sh" local "$LLVM_BIN/llvm-profdata" "$PGO_PROFILE" "$PGO_USE" "${PGO_NAMES[@]}"
fi

# a build folder configured for another source tree (the layout before this repository) starts over
if [ -f "$BUILD/CMakeCache.txt" ] && ! grep -qxF "CMAKE_HOME_DIRECTORY:INTERNAL=$SRC" "$BUILD/CMakeCache.txt"; then
    rm -rf "$BUILD"
fi
# Objects compiled with another profile cannot be linked with the ones this run compiles
# (the linker refuses the mixed profile summaries), and ninja does not see a changed
# profile because the flags stay the same: a changed profile starts the folder over.
PROFILE_KEY="$( [ -n "$PGO_USE" ] && sha256sum "$PGO_USE" | cut -d' ' -f1 || echo none)"
if [ -d "$BUILD" ] && [ "$(cat "$BUILD/.gammaos_pgo_profile" 2>/dev/null)" != "$PROFILE_KEY" ]; then
    rm -rf "$BUILD"
fi
mkdir -p "$BUILD"
printf '%s' "$PROFILE_KEY" > "$BUILD/.gammaos_pgo_profile"
echo "bolt-train: building the executable (relocations kept)"
"$CMAKE" -S "$SRC" -B "$BUILD" -G Ninja \
    -DCMAKE_MAKE_PROGRAM="$NINJA" \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_NDK="$NDK" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 \
    -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS="-mcpu=cortex-a55" -DCMAKE_CXX_FLAGS="-mcpu=cortex-a55" \
    -DCMAKE_EXE_LINKER_FLAGS="-Wl,--emit-relocs $HOOK_O" \
    -DBUILD_QT_SDL=OFF -DENABLE_GDBSTUB=OFF -DENABLE_OGLRENDERER=OFF \
    -DENABLE_JIT=ON -DENABLE_VKRENDERER=ON -DBUILD_MELONDS_NANO=ON -DMELONDS_NANO_DIR="$REPO" \
    -DENABLE_LTO_RELEASE=ON -DMELONDS_STRIP=OFF \
    -DMELONDS_PGO_GENERATE= -DMELONDS_PGO_USE="$PGO_USE" \
    >/dev/null
"$NINJA" -C "$BUILD" -j "${MELONDS_NANO_JOBS:-$(nproc)}" melonds-nano

PLAIN_BIN="$(find "$BUILD" -name melonds-nano -type f -perm -u+x -not -path '*/CMakeFiles/*' | head -1)"
if [ -z "$PLAIN_BIN" ]; then
    echo "bolt-train: built executable not found under $BUILD" >&2
    exit 1
fi

if [ "${BOLT_BUILD_ONLY:-0}" = 1 ]; then
    echo "bolt-train: adding the counters"
    COUNTS_DEV="$DEV_DIR/counts.fdata"
    RT_REL="$(realpath --relative-to="$LLVM_BIN/../lib" "$RT_LIB")"
    "$LLVM_BIN/llvm-bolt" "$PLAIN_BIN" -instrument \
        -runtime-instrumentation-lib="$RT_REL" \
        -instrumentation-file="$COUNTS_DEV" \
        -o "$BUILD/melonds-nano.counting" >"$BUILD/bolt.log" 2>&1 || { tail -20 "$BUILD/bolt.log" >&2; exit 1; }
    echo "bolt-train: counting executable $BUILD/melonds-nano.counting (counts go to $COUNTS_DEV on the device)"
    exit 0
fi

TMP="$(mktemp -d)"
cleanup() {
    dev shell "rm -rf $DEV_DIR" >/dev/null 2>&1 || \
        echo "bolt-train: warning, could not remove $DEV_DIR on the device" >&2
    rm -rf "$TMP"
}
trap cleanup EXIT

# llvm-bolt looks the runtime up relative to its own lib directory
RT_REL="$(realpath --relative-to="$LLVM_BIN/../lib" "$RT_LIB")"
COUNTS_DEV="$DEV_DIR/counts.fdata"
echo "bolt-train: adding the counters"
"$LLVM_BIN/llvm-bolt" "$PLAIN_BIN" -instrument \
    -runtime-instrumentation-lib="$RT_REL" \
    -instrumentation-file="$COUNTS_DEV" \
    -o "$TMP/melonds-nano.counting" >"$TMP/bolt.log" 2>&1 || { tail -20 "$TMP/bolt.log" >&2; exit 1; }
# The counting executable is pushed as llvm-bolt wrote it: the runtime reads the
# description of its counters back from a section of the file that is not loaded, so
# it must not be stripped. The file has a hole as large as the bss (about 150 MB on
# the device while training).

BIN_DEV="$DEV_DIR/melonds-nano-counting"
dev shell "rm -rf $DEV_DIR && mkdir -p $DEV_DIR"
dev push "$TMP/melonds-nano.counting" "$BIN_DEV" >/dev/null
dev shell "chmod 755 $BIN_DEV"

IFS=';' read -ra LIST <<< "$SCENES"
n=0
for scene in "${LIST[@]}"; do
    IFS='|' read -r rom secs extra <<< "$scene"
    n=$((n + 1))
    echo "bolt-train: $rom for $secs s $extra"
    dev shell "cd $DEV_DIR && rm -f $COUNTS_DEV && $BIN_DEV $rom --scale $SCALE --seconds $secs $extra >/dev/null 2>&1" || \
        echo "bolt-train: warning, $rom exited with an error (its counts may be missing)"
    dev pull "$COUNTS_DEV" "$TMP/scene$n.fdata" >/dev/null 2>&1 || \
        echo "bolt-train: warning, no counts came back for $rom" >&2
done
if [ -n "${BOLT_EXTRA_FDATA:-}" ]; then
    k=0
    for f in "$BOLT_EXTRA_FDATA"/*.fdata; do
        [ -f "$f" ] || continue
        k=$((k + 1))
        cp "$f" "$TMP/scene_extra$k.fdata"
    done
    echo "bolt-train: $k more count file(s) from $BOLT_EXTRA_FDATA"
fi
if ! ls "$TMP"/scene*.fdata >/dev/null 2>&1; then
    echo "bolt-train: no counts came back" >&2
    exit 1
fi
mkdir -p "$(dirname "$OUT")"
"$LLVM_BIN/merge-fdata" "$TMP"/scene*.fdata -o "$OUT.tmp" 2>/dev/null
mv -f "$OUT.tmp" "$OUT"
echo "bolt-train: wrote ${OUT#$REPO/}"
