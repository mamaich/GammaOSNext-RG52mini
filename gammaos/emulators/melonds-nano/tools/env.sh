# Where melonds-nano's build scripts work and what they build with. Sourced by build-core.sh,
# tools/pgo-train.sh and tools/bolt-train.sh, so the three agree.
#
# Sets:
#   REPO      this repository
#   WORK      the work folder: out/melonds-nano of the GammaOS tree this repository sits in
#             (gammaos/emulators/melonds-nano), else .build/ here; MELONDS_NANO_WORK overrides
#   SRC       the assembled source tree, $WORK/src (tools/source-tree.sh)
#   NDK, LLVM_BIN, CMAKE, NINJA   the tools (common/tools/toolchain.sh finds or fetches them)
#   PGO_NAMES the folders the placeholders in the checked-in PGO profile stand for here

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [ ! -f "$REPO/common/tools/toolchain.sh" ]; then
    git -C "$REPO" submodule update --init common
fi
_top="$(cd "$REPO/../../.." && pwd)"
if [ -n "${MELONDS_NANO_WORK:-}" ]; then
    WORK="$MELONDS_NANO_WORK"
elif [ -f "$_top/build/envsetup.sh" ] && [ "$REPO" = "$_top/gammaos/emulators/melonds-nano" ]; then
    WORK="$_top/out/melonds-nano"
else
    WORK="$REPO/.build"
fi
unset _top
SRC="$WORK/src"

. "$REPO/common/tools/toolchain.sh" "$WORK"
NDK="$NANO_NDK"
LLVM_BIN="$NANO_LLVM/bin"
CMAKE="$NANO_CMAKE"
NINJA="$NANO_NINJA"

# The profile names its files from "<core>/" (the assembled melonDS tree) and "<repo>/" (the
# frontend, and common/ with rcheevos and the LZMA decoder).
PGO_NAMES=("core=$SRC" "repo=$REPO")
