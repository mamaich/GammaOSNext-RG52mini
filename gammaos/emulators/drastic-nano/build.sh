#!/bin/bash
# Builds drastic-nano and installs it as prebuilt/drastic-nano.
#
# It is a platform program, built with the Android NDK's compiler against the platform
# headers and library stubs in common/platform (nano-common), so this repository alone is
# enough: no GammaOS tree is needed. The NDK (r27c), CMake and Ninja are found or fetched by
# common/tools/toolchain.sh (set ANDROID_NDK to use an NDK r27c you already have).
#
# Environment:
#   DRASTIC_NANO_SKIP_BUILD=1  keep the program already in prebuilt/
#   DRASTIC_NANO_JOBS=N        parallel jobs (default: nproc)
#   DRASTIC_NANO_WORK=<dir>    where to build (default: out/drastic-nano of the GammaOS tree
#                              this repository sits in, else .build/ here)

set -euo pipefail

if [ "${DRASTIC_NANO_SKIP_BUILD:-0}" = "1" ]; then
    echo "drastic-nano: DRASTIC_NANO_SKIP_BUILD=1, keeping the prebuilt program"
    exit 0
fi

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [ ! -f "$REPO/common/tools/toolchain.sh" ]; then
    git -C "$REPO" submodule update --init common
fi
TOP="$(cd "$REPO/../../.." && pwd)"
if [ -n "${DRASTIC_NANO_WORK:-}" ]; then
    WORK="$DRASTIC_NANO_WORK"
elif [ -f "$TOP/build/envsetup.sh" ] && [ "$REPO" = "$TOP/gammaos/emulators/drastic-nano" ]; then
    WORK="$TOP/out/drastic-nano"
else
    WORK="$REPO/.build"
fi
JOBS="${DRASTIC_NANO_JOBS:-$(nproc)}"
BUILD="$WORK/build"

. "$REPO/common/tools/toolchain.sh" "$WORK"

if [ ! -f "$BUILD/build.ninja" ]; then
    "$NANO_CMAKE" -S "$REPO" -B "$BUILD" -G Ninja \
        -DCMAKE_MAKE_PROGRAM="$NANO_NINJA" \
        -DCMAKE_TOOLCHAIN_FILE="$REPO/common/platform/toolchain.cmake" \
        -DANDROID_NDK="$NANO_NDK"
fi
echo "drastic-nano: building (${JOBS} jobs)"
"$NANO_NINJA" -C "$BUILD" -j "$JOBS" drastic-nano

"$NANO_LLVM/bin/llvm-strip" -o "$REPO/prebuilt/drastic-nano.tmp" "$BUILD/drastic-nano"
chmod 0755 "$REPO/prebuilt/drastic-nano.tmp"
mv -f "$REPO/prebuilt/drastic-nano.tmp" "$REPO/prebuilt/drastic-nano"
echo "drastic-nano: installed into prebuilt/drastic-nano"

# The signed record of what prebuilt/ holds (common/tools/module-pack.py): the image installs
# it. It is renewed only when a built file changed, and only where the signing key is: the
# file MODULE_SIGNING_KEY names, else ~/.gammaos/module_signing_key.pem. Without a key a
# changed build keeps its old record, and the image build says so.
if ! python3 "$REPO/common/tools/module-pack.py" check --repo "$REPO" >/dev/null 2>&1; then
    RECORD_KEY="${MODULE_SIGNING_KEY:-$HOME/.gammaos/module_signing_key.pem}"
    if [ -f "$RECORD_KEY" ]; then
        python3 "$REPO/common/tools/module-pack.py" record --repo "$REPO" --key "$RECORD_KEY" \
            || echo "drastic-nano: prebuilt/module.record could not be renewed"
    else
        echo "drastic-nano: no signing key, prebuilt/module.record does not match this build"
    fi
fi
