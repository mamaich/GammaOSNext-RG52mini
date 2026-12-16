#!/bin/bash
# Refreshes the profile build-core.sh optimises melonds-nano with
# (pgo/melonds-nano.profdata, used when MELONDS_NANO_PGO is not 0).
#
#   1. builds an instrumented melonds-nano (-fprofile-generate) in out/melonds-nano/pgo-gen,
#   2. runs it on a device over adb for every scene below (each run writes a .profraw
#      into the profile directory on the device when it exits normally),
#   3. pulls the .profraw files and merges them with the NDK llvm-profdata.
#
# Run it again whenever the emulation core changed a lot; a stale profile still builds
# (functions that changed keep their static estimates) but loses part of the gain.
#
# Environment:
#   ADB="adb -s <serial>"        device to train on (default: adb)
#   PGO_DEVICE_DIR=/data/local/tmp/melonds-nano-pgo   writable directory on the device
#   PGO_SCENES="rom|seconds|extra args;..."           scenes, paths as seen on the device;
#                                                     default: the ones below in
#                                                     /data/local/tmp/mvk (rom/, states/)
#   PGO_SCALE=4                   render scale the scenes run at
#   MELONDS_NANO_JOBS=N           parallel jobs of the build (default: nproc)
# The scenes need the panels free (stop gammaos-nano first) and the screens on.
# Every adb call holds PGO_DEVICE_LOCK (default /tmp/melonds_device.lock) so training
# never overlaps another run on the same device; the device directory is removed on any exit.
# Needs the same NDK and CMake as build-core.sh (ANDROID_NDK, or out/melonds-nano/).
#   PGO_BUILD_ONLY=1              build the instrumented binary, print its path and stop (for
#                                 runs the scenes cannot make, such as a Netplay session
#                                 between two consoles: run it there with its profile
#                                 directory, PGO_DEVICE_DIR, created on each console)
#   PGO_EXTRA_RAW=<dir>           .profraw files of such runs, merged in with the scenes'
#   PGO_HOST_TMP=<dir>            where files go on their way to and from the device (default
#                                 a new temporary directory); an adb that is a Windows program
#                                 run from WSL reaches only Windows folders (under /mnt/c), and
#                                 every adb call runs from inside this directory

set -euo pipefail

. "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"
BUILD="$WORK/pgo-gen"
ADB="${ADB:-adb}"
DEV_DIR="${PGO_DEVICE_DIR:-/data/local/tmp/melonds-nano-pgo}"
SCALE="${PGO_SCALE:-4}"
SCENES="${PGO_SCENES:-/data/local/tmp/mvk/rom/gsun.nds|45|--load-state /data/local/tmp/mvk/states/g3_gs9750.mst;/data/local/tmp/mvk/rom/gsun.nds|45|--load-state /data/local/tmp/mvk/states/bench_gs_u1.mst;/data/local/tmp/mvk/rom/gsun.nds|40|--load-state /data/local/tmp/mvk/states/bench_gsun_user.mst;/data/local/tmp/mvk/rom/pkw2.nds|50|--load-state /data/local/tmp/mvk/states/bench_pkw2.mst;/data/local/tmp/mvk/rom/sonicrush.nds|50|;/data/local/tmp/mvk/rom/gsun.nds|90|}"
OUT="$REPO/pgo/melonds-nano.profdata"
LOCK="${PGO_DEVICE_LOCK:-/tmp/melonds_device.lock}"

# adb under the shared device lock, one short section per call, run from the transfer
# directory (TMP, below) with files named relative to it
dev() { (cd "$TMP" && flock "$LOCK" $ADB "$@"); }

PROFDATA="$LLVM_BIN/llvm-profdata"

echo "pgo-train: building the instrumented binary"
"$REPO/tools/source-tree.sh" stage "$SRC"
# a build folder configured for another source tree (the layout before this repository) starts over
if [ -f "$BUILD/CMakeCache.txt" ] && ! grep -qxF "CMAKE_HOME_DIRECTORY:INTERNAL=$SRC" "$BUILD/CMakeCache.txt"; then
    rm -rf "$BUILD"
fi
"$CMAKE" -S "$SRC" -B "$BUILD" -G Ninja \
    -DCMAKE_MAKE_PROGRAM="$NINJA" \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_NDK="$NDK" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 \
    -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS="-mcpu=cortex-a55" -DCMAKE_CXX_FLAGS="-mcpu=cortex-a55" \
    -DBUILD_QT_SDL=OFF -DENABLE_GDBSTUB=OFF -DENABLE_OGLRENDERER=OFF \
    -DENABLE_JIT=ON -DENABLE_VKRENDERER=ON -DBUILD_MELONDS_NANO=ON -DMELONDS_NANO_DIR="$REPO" \
    -DENABLE_LTO_RELEASE=ON -DMELONDS_STRIP=ON \
    -DMELONDS_PGO_GENERATE="$DEV_DIR" -DMELONDS_PGO_USE= \
    >/dev/null
"$NINJA" -C "$BUILD" -j "${MELONDS_NANO_JOBS:-$(nproc)}" melonds-nano

BIN_DEV="$DEV_DIR/melonds-nano-instr"
INSTR_BIN="$(find "$BUILD" -name melonds-nano -type f -perm -u+x -not -path '*/CMakeFiles/*' | head -1)"
if [ -z "$INSTR_BIN" ]; then
    echo "pgo-train: built executable not found under $BUILD" >&2
    exit 1
fi
if [ "${PGO_BUILD_ONLY:-0}" = 1 ]; then
    echo "pgo-train: instrumented binary $INSTR_BIN (profiles go to $DEV_DIR on the device)"
    exit 0
fi

if [ -n "${PGO_HOST_TMP:-}" ]; then
    mkdir -p "$PGO_HOST_TMP"
    TMP="$(mktemp -d -p "$PGO_HOST_TMP")"
else
    TMP="$(mktemp -d)"
fi
cleanup() {
    dev shell "rm -rf $DEV_DIR" >/dev/null 2>&1 || \
        echo "pgo-train: warning, could not remove $DEV_DIR on the device" >&2
    rm -rf "$TMP"
}
trap cleanup EXIT

dev shell "rm -rf $DEV_DIR && mkdir -p $DEV_DIR"
cp "$INSTR_BIN" "$TMP/melonds-nano-instr"
dev push melonds-nano-instr "$BIN_DEV" >/dev/null
rm -f "$TMP/melonds-nano-instr"
dev shell "chmod 755 $BIN_DEV"

IFS=';' read -ra LIST <<< "$SCENES"
for scene in "${LIST[@]}"; do
    IFS='|' read -r rom secs extra <<< "$scene"
    echo "pgo-train: $rom for $secs s $extra"
    dev shell "cd $DEV_DIR && $BIN_DEV $rom --scale $SCALE --seconds $secs $extra >/dev/null 2>&1" || \
        echo "pgo-train: warning, $rom exited with an error (its profile may be missing)"
done

PROFRAWS="$(dev shell "ls $DEV_DIR/*.profraw 2>/dev/null" | tr -d '\r' || true)"
while read -r f; do
    case "$f" in *.profraw) ;; *) continue ;; esac
    dev pull "$f" . >/dev/null || echo "pgo-train: warning, could not pull $f" >&2
done <<< "$PROFRAWS"
if [ -n "${PGO_EXTRA_RAW:-}" ]; then
    n=0
    for f in "$PGO_EXTRA_RAW"/*.profraw; do
        [ -f "$f" ] || continue
        cp "$f" "$TMP/extra_$n.profraw"
        n=$((n + 1))
    done
    echo "pgo-train: $n more profile(s) from $PGO_EXTRA_RAW"
fi
if ! ls "$TMP"/*.profraw >/dev/null 2>&1; then
    echo "pgo-train: no profiles came back" >&2
    exit 1
fi
mkdir -p "$(dirname "$OUT")"
"$PROFDATA" merge -o "$TMP/merged.profdata" "$TMP"/*.profraw
# checked in with the files named from "<core>/" and "<repo>/", so it fits wherever the
# sources lie (common/tools/pgo-names.sh)
"$REPO/common/tools/pgo-names.sh" portable "$PROFDATA" "$TMP/merged.profdata" "$OUT" "${PGO_NAMES[@]}"
echo "pgo-train: wrote ${OUT#$REPO/}"
