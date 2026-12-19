#!/bin/bash
# Builds the azahar-nano core (Azahar 3DS emulator with the GammaOS changes) and installs
# the libraries the image ships into prebuilt/:
#   libazahar-nano-core.so, libc++_shared.so and the libadrenotools hook libraries
#   (libmain_hook.so, libhook_impl.so, libfile_redirect_hook.so, libgsl_alloc_hook.so).
#
# Azahar itself is the submodule upstream/azahar (with its own submodules) and is never
# edited. tools/source-tree.sh copies it to the work folder's src/, applies patches/ there
# and adds the files of core/; that tree is what CMake configures.
#
# Needs only this repository: in a GammaOS tree (where gammaos/build-nano-cores.sh runs it
# before the image build) it works in out/azahar-nano, in a lone clone in .build/ here.
# The Android NDK r27c, CMake (3.25 or newer) and Ninja are found or fetched by
# common/tools/toolchain.sh (set ANDROID_NDK to use an NDK r27c you already have).
#
# Environment:
#   AZAHAR_NANO_SKIP_BUILD=1  keep the libraries already in prebuilt/
#   AZAHAR_NANO_JOBS=N        parallel jobs (default: nproc)
#   AZAHAR_NANO_WORK=<dir>    where to build (default: see above)
#   AZAHAR_NANO_LDFLAGS=...   extra link flags for the shared libraries
#                             (default -Wl,-z,keep-text-section-prefix)

set -euo pipefail

if [ "${AZAHAR_NANO_SKIP_BUILD:-0}" = "1" ]; then
    echo "azahar-nano: AZAHAR_NANO_SKIP_BUILD=1, keeping the prebuilt libraries"
    exit 0
fi

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [ ! -f "$REPO/common/tools/toolchain.sh" ]; then
    git -C "$REPO" submodule update --init common
fi
TOP="$(cd "$REPO/../../.." && pwd)"
if [ -n "${AZAHAR_NANO_WORK:-}" ]; then
    WORK="$AZAHAR_NANO_WORK"
elif [ -f "$TOP/build/envsetup.sh" ] && [ "$REPO" = "$TOP/gammaos/emulators/azahar-nano" ]; then
    WORK="$TOP/out/azahar-nano"
else
    WORK="$REPO/.build"
fi
SRC="$WORK/src"
BUILD="$WORK/build"
DEST="$REPO/prebuilt"
JOBS="${AZAHAR_NANO_JOBS:-$(nproc)}"

# --- NDK r27c, CMake and Ninja: found or fetched -----------------------------------
. "$REPO/common/tools/toolchain.sh" "$WORK"
NDK="$NANO_NDK"
CMAKE="$NANO_CMAKE"
NINJA="$NANO_NINJA"

# The Azahar commit the core is built from goes into every save state (core/savestate.cpp,
# StateLine): a state made by a core built on another Azahar has another layout and is refused.
# upstream/azahar.pin names it. upstream/azahar is a folder of this repository, not a repository
# of its own: git there answers with this repository's commit, which changed the line with every
# commit here and refused the states of the build before (19.12.2026). git is asked only when
# the folder is a repository itself.
UPSTREAM_BASE=""
if [ -f "$REPO/upstream/azahar.pin" ]; then
    UPSTREAM_BASE="$(head -c 12 "$REPO/upstream/azahar.pin")"
elif [ "$(git -C "$REPO/upstream/azahar" rev-parse --show-toplevel 2>/dev/null)" = \
      "$(cd "$REPO/upstream/azahar" && pwd -P)" ]; then
    UPSTREAM_BASE="$(git -C "$REPO/upstream/azahar" rev-parse --short=12 HEAD)"
fi
BASE_FLAG="${UPSTREAM_BASE:+-DGAMMAOS_UPSTREAM_BASE=$UPSTREAM_BASE}"

# --- Profile-guided optimization ----------------------------------------------------
# AZAHAR_NANO_PGO=generate builds an instrumented core into out/azahar-nano/build-pgogen
# (installed to out/azahar-nano/pgogen-lib, never into the shipped prebuilts) that writes
# its profile to /data/local/tmp/azpgo on the device (sys.gammaos.azahar_nano.pgo_dump=1).
# Otherwise, when pgo/azahar-nano.profdata exists the core is optimized with it.
# The checked-in profile names the source files from "<core>/" (the assembled source tree)
# and "<ndk>/", because the compiler names static functions by source path; the build uses a
# copy with its own folders filled in. A newly merged profile goes through
#   common/tools/pgo-names.sh portable <llvm-profdata> <merged> pgo/azahar-nano.profdata \
#       core=<work>/src ndk=<the NDK>
# before it is checked in.
PGO_MODE="${AZAHAR_NANO_PGO:-use}"
PGO_PROFILE="$REPO/pgo/azahar-nano.profdata"
EXTRA_FLAGS=""
if [ "$PGO_MODE" = "generate" ]; then
    BUILD="$WORK/build-pgogen"
    DEST="$WORK/pgogen-lib"
    EXTRA_FLAGS="-fprofile-generate=/data/local/tmp/azpgo -DGAMMAOS_PGO_GENERATE=1"
elif [ "$PGO_MODE" = "use" ] && [ -f "$PGO_PROFILE" ]; then
    PGO_LOCAL="$WORK/azahar-nano.local.profdata"
    "$REPO/common/tools/pgo-names.sh" local "$NANO_LLVM/bin/llvm-profdata" \
        "$PGO_PROFILE" "$PGO_LOCAL" "core=$SRC" "ndk=$NDK"
    EXTRA_FLAGS="-fprofile-use=$PGO_LOCAL -Wno-profile-instr-out-of-date -Wno-profile-instr-unprofiled -Wno-backend-plugin"
fi

EXTRA_FLAGS="${EXTRA_FLAGS:+$EXTRA_FLAGS }$BASE_FLAG"

# Extra flags for the link of the shared libraries only (a change relinks, nothing recompiles).
# Default: keep the compiler's .text.hot / .text.unlikely grouping in the output, so the
# emulation thread's hot code shares pages (the core shipped since the RG DS drive was linked
# with it; set AZAHAR_NANO_LDFLAGS to override, an empty value drops it).
LINK_FLAGS="${AZAHAR_NANO_LDFLAGS--Wl,-z,keep-text-section-prefix}"

# --- The source tree: upstream/azahar with patches/ applied and core/ added ------------
NANO_REPO="$REPO" "$REPO/common/tools/source-tree.sh" stage "$SRC"

# --- Configure (when new or the flags changed) and build ----------------------------
# a build folder configured for another source tree (the layout before this repository) starts over
if [ -f "$BUILD/CMakeCache.txt" ] && ! grep -qxF "CMAKE_HOME_DIRECTORY:INTERNAL=$SRC" "$BUILD/CMakeCache.txt"; then
    rm -rf "$BUILD"
fi
FLAGS_STAMP="$BUILD/.gammaos_extra_flags"
if [ ! -f "$BUILD/build.ninja" ] || [ "$(cat "$FLAGS_STAMP" 2>/dev/null)" != "$EXTRA_FLAGS|$LINK_FLAGS" ]; then
    echo "azahar-nano: configuring (extra flags: ${EXTRA_FLAGS:-none}, link flags: ${LINK_FLAGS:-none})"
    "$CMAKE" -S "$SRC" -B "$BUILD" -G Ninja \
        -DCMAKE_C_FLAGS="$EXTRA_FLAGS" \
        -DCMAKE_CXX_FLAGS="$EXTRA_FLAGS" \
        -DCMAKE_SHARED_LINKER_FLAGS="$EXTRA_FLAGS $LINK_FLAGS" \
        -DCMAKE_MAKE_PROGRAM="$NINJA" \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=arm64-v8a \
        -DANDROID_PLATFORM=android-31 \
        -DANDROID_ARM_NEON=true \
        -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
        -DCMAKE_BUILD_TYPE=Release \
        -DENABLE_QT=OFF \
        -DENABLE_SDL2=OFF \
        -DENABLE_WEB_SERVICE=OFF \
        -DENABLE_SCRIPTING=OFF \
        -DENABLE_TESTS=OFF \
        -DENABLE_LTO=ON \
        -DCITRA_ENABLE_BUNDLED_FFMPEG=OFF \
        -DENABLE_FFMPEG_VIDEO_DUMPER=OFF \
        -DENABLE_COMPATIBILITY_LIST_DOWNLOAD=OFF \
        -DCITRA_WARNINGS_AS_ERRORS=OFF
    mkdir -p "$BUILD"
    printf '%s' "$EXTRA_FLAGS|$LINK_FLAGS" > "$FLAGS_STAMP"
fi

# A new profile changes the code of every object, but ninja does not see it (the flags stay the
# same): objects built with the old profile and the new one would meet at the link, which then
# fails (conflicting profile summaries). A changed profile cleans the build first.
PGO_STAMP="$BUILD/.gammaos_pgo_profile"
PGO_KEY="$( [ -n "${PGO_LOCAL:-}" ] && sha256sum "$PGO_LOCAL" | cut -d' ' -f1 || echo none)"
if [ -f "$BUILD/build.ninja" ] && [ "$(cat "$PGO_STAMP" 2>/dev/null)" != "$PGO_KEY" ]; then
    echo "azahar-nano: the optimisation profile changed, rebuilding every object"
    "$NINJA" -C "$BUILD" -t clean > /dev/null
fi
printf '%s' "$PGO_KEY" > "$PGO_STAMP"

echo "azahar-nano: building the core (${JOBS} jobs)"
"$NINJA" -C "$BUILD" -j "$JOBS" azahar-nano-core main_hook hook_impl file_redirect_hook gsl_alloc_hook

# --- Install (stripped) into the image's prebuilt folder --------------------------
STRIP="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"
mkdir -p "$DEST"
install_lib() {   # source, name
    "$STRIP" -o "$DEST/$2" "$1"
}
install_lib "$BUILD/src/android/app/src/main/jni/libazahar-nano-core.so" libazahar-nano-core.so
for hook in main_hook hook_impl file_redirect_hook gsl_alloc_hook; do
    install_lib "$BUILD/externals/libadrenotools/src/hook/lib${hook}.so" "lib${hook}.so"
done
cp "$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" \
    "$DEST/libc++_shared.so"
"$STRIP" "$DEST/libc++_shared.so"

echo "azahar-nano: libraries installed into prebuilt/"

# The signed record of what prebuilt/ holds (common/tools/module-pack.py): the image installs
# it. It is renewed only when a built file changed, and only where the signing key is: the
# file MODULE_SIGNING_KEY names, else ~/.gammaos/module_signing_key.pem. Without a key a
# changed build keeps its old record, and the image build says so.
# (common/ may be pinned to a nano-common from before the tool knew records: in a GammaOS tree
# the home's copy is used then, as the image build does.)
RECORD_TOOL="$REPO/common/tools/module-pack.py"
if ! grep -q "'record'" "$RECORD_TOOL" 2>/dev/null \
    && [ -f "$TOP/frameworks/base/cmds/gammaos-nano/common/tools/module-pack.py" ]; then
    RECORD_TOOL="$TOP/frameworks/base/cmds/gammaos-nano/common/tools/module-pack.py"
fi
if ! python3 "$RECORD_TOOL" check --repo "$REPO" >/dev/null 2>&1; then
    RECORD_KEY="${MODULE_SIGNING_KEY:-$HOME/.gammaos/module_signing_key.pem}"
    if [ -f "$RECORD_KEY" ]; then
        python3 "$RECORD_TOOL" record --repo "$REPO" --key "$RECORD_KEY" \
            || echo "azahar-nano: prebuilt/module.record could not be renewed"
    else
        echo "azahar-nano: no signing key, prebuilt/module.record does not match this build"
    fi
fi
