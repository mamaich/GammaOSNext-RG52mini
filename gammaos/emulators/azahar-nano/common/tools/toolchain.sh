# Finds the build tools every nano repository builds with, fetching what is missing.
# Source it from a build script:
#
#   . "$REPO/common/tools/toolchain.sh" <folder for downloads>
#
# It sets:
#   NANO_NDK     Android NDK r27c
#   NANO_LLVM    its LLVM folder (bin/clang, bin/llvm-strip, ...)
#   NANO_CMAKE   cmake, 3.25 or newer
#   NANO_NINJA   ninja
#
# An NDK is taken from ANDROID_NDK (ANDROID_NDK_HOME, ANDROID_NDK_ROOT) when one is set, else
# from the downloads folder, a GammaOS tree's out/ folders or the Android SDK, and downloaded
# into the downloads folder as the last resort. cmake and ninja come from the host when they
# are there.

NANO_NDK_RELEASE="r27c"
NANO_NDK_PACKAGE="27.2.12479018"
NANO_CMAKE_RELEASE="3.31.6"
NANO_NINJA_RELEASE="1.12.1"

nano_toolchain_fetch() {   # url, file
    if command -v curl >/dev/null 2>&1; then
        curl -fL --retry 3 -o "$2" "$1"
    else
        wget -O "$2" "$1"
    fi
}

nano_toolchain_is_ndk() {
    [ -n "$1" ] && [ -x "$1/toolchains/llvm/prebuilt/linux-x86_64/bin/clang" ]
}

nano_toolchain() {
    local downloads="$1" candidate
    [ -n "$downloads" ] || { echo "toolchain.sh: no downloads folder given" >&2; return 1; }
    mkdir -p "$downloads"

    NANO_NDK=""
    for candidate in "${ANDROID_NDK:-}" "${ANDROID_NDK_HOME:-}" "${ANDROID_NDK_ROOT:-}" \
                     "$downloads/android-ndk-$NANO_NDK_RELEASE" \
                     "$downloads"/../*/android-ndk-"$NANO_NDK_RELEASE" \
                     "${ANDROID_HOME:-$HOME/Android/Sdk}/ndk/$NANO_NDK_PACKAGE"; do
        if nano_toolchain_is_ndk "$candidate"; then
            NANO_NDK="$(cd "$candidate" && pwd)"
            break
        fi
    done
    if [ -z "$NANO_NDK" ]; then
        echo "nano: downloading Android NDK $NANO_NDK_RELEASE (once) into $downloads"
        nano_toolchain_fetch "https://dl.google.com/android/repository/android-ndk-$NANO_NDK_RELEASE-linux.zip" "$downloads/ndk.zip"
        unzip -q -o "$downloads/ndk.zip" -d "$downloads"
        rm -f "$downloads/ndk.zip"
        NANO_NDK="$downloads/android-ndk-$NANO_NDK_RELEASE"
    fi
    NANO_LLVM="$NANO_NDK/toolchains/llvm/prebuilt/linux-x86_64"

    NANO_CMAKE=""
    if command -v cmake >/dev/null 2>&1; then
        local version major minor
        version="$(cmake --version | head -1 | awk '{print $3}')"
        major="${version%%.*}"; minor="${version#*.}"; minor="${minor%%.*}"
        if [ "$major" -gt 3 ] || { [ "$major" -eq 3 ] && [ "$minor" -ge 25 ]; }; then
            NANO_CMAKE="$(command -v cmake)"
        fi
    fi
    if [ -z "$NANO_CMAKE" ]; then
        for candidate in "$downloads" "$downloads"/../*; do
            if [ -x "$candidate/cmake-$NANO_CMAKE_RELEASE-linux-x86_64/bin/cmake" ]; then
                NANO_CMAKE="$candidate/cmake-$NANO_CMAKE_RELEASE-linux-x86_64/bin/cmake"
                break
            fi
        done
    fi
    if [ -z "$NANO_CMAKE" ]; then
        echo "nano: downloading CMake $NANO_CMAKE_RELEASE (once) into $downloads"
        nano_toolchain_fetch "https://github.com/Kitware/CMake/releases/download/v$NANO_CMAKE_RELEASE/cmake-$NANO_CMAKE_RELEASE-linux-x86_64.tar.gz" "$downloads/cmake.tar.gz"
        tar -xzf "$downloads/cmake.tar.gz" -C "$downloads"
        rm -f "$downloads/cmake.tar.gz"
        NANO_CMAKE="$downloads/cmake-$NANO_CMAKE_RELEASE-linux-x86_64/bin/cmake"
    fi

    NANO_NINJA=""
    if command -v ninja >/dev/null 2>&1; then
        NANO_NINJA="$(command -v ninja)"
    else
        # a GammaOS tree has one: this repository sits three or four folders below its top
        for candidate in "$downloads/ninja" "$downloads"/../../prebuilts/build-tools/linux-x86/bin/ninja; do
            if [ -x "$candidate" ]; then
                NANO_NINJA="$(cd "$(dirname "$candidate")" && pwd)/ninja"
                break
            fi
        done
    fi
    if [ -z "$NANO_NINJA" ]; then
        echo "nano: downloading Ninja $NANO_NINJA_RELEASE (once) into $downloads"
        nano_toolchain_fetch "https://github.com/ninja-build/ninja/releases/download/v$NANO_NINJA_RELEASE/ninja-linux.zip" "$downloads/ninja.zip"
        unzip -q -o "$downloads/ninja.zip" -d "$downloads"
        rm -f "$downloads/ninja.zip"
        NANO_NINJA="$downloads/ninja"
    fi
    export NANO_NDK NANO_LLVM NANO_CMAKE NANO_NINJA
}

nano_toolchain "$1"
