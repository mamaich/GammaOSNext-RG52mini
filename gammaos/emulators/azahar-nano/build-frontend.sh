#!/bin/bash
# Builds the azahar-nano frontend (frontend/) and installs it as prebuilt/azahar-nano.
#
# It is a platform program, built with the Android NDK's compiler against the platform
# headers and library stubs in common/platform, so this repository alone is enough: no
# GammaOS tree is needed. The NDK (r27c), CMake and Ninja are found or fetched by
# common/tools/toolchain.sh.
#
# Environment:
#   AZAHAR_NANO_SKIP_BUILD=1  keep the program already in prebuilt/
#   AZAHAR_NANO_JOBS=N        parallel jobs (default: nproc)
#   AZAHAR_NANO_WORK=<dir>    where to build (default: out/azahar-nano of the GammaOS tree this
#                             repository sits in, else .build/ here)

set -euo pipefail

if [ "${AZAHAR_NANO_SKIP_BUILD:-0}" = "1" ]; then
    echo "azahar-nano: AZAHAR_NANO_SKIP_BUILD=1, keeping the prebuilt frontend"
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
JOBS="${AZAHAR_NANO_JOBS:-$(nproc)}"
BUILD="$WORK/build-frontend"

. "$REPO/common/tools/toolchain.sh" "$WORK"

if [ ! -f "$BUILD/build.ninja" ]; then
    "$NANO_CMAKE" -S "$REPO/frontend" -B "$BUILD" -G Ninja \
        -DCMAKE_MAKE_PROGRAM="$NANO_NINJA" \
        -DCMAKE_TOOLCHAIN_FILE="$REPO/common/platform/toolchain.cmake" \
        -DANDROID_NDK="$NANO_NDK"
fi
echo "azahar-nano: building the frontend (${JOBS} jobs)"
"$NANO_NINJA" -C "$BUILD" -j "$JOBS" azahar-nano

mkdir -p "$REPO/prebuilt"
"$NANO_LLVM/bin/llvm-strip" -o "$REPO/prebuilt/azahar-nano.tmp" "$BUILD/azahar-nano"
chmod 0755 "$REPO/prebuilt/azahar-nano.tmp"
mv -f "$REPO/prebuilt/azahar-nano.tmp" "$REPO/prebuilt/azahar-nano"
echo "azahar-nano: frontend installed into prebuilt/azahar-nano"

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
