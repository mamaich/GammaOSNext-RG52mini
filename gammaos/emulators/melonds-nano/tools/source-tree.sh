#!/bin/bash
# The source tree as the build sees it: upstream/melonDS with patches/ applied and core/ added.
# See common/tools/source-tree.sh, which this runs for this repository:
#
#   tools/source-tree.sh stage [dir]     assemble the build tree (the build scripts call this)
#   tools/source-tree.sh update [dir]    fold the build tree's edits back into patches/ and core/
#   tools/source-tree.sh status [dir]    list the files edited in the build tree
#   tools/source-tree.sh path            print the default build tree
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [ ! -f "$REPO/common/tools/source-tree.sh" ]; then
    git -C "$REPO" submodule update --init common
fi
NANO_REPO="$REPO" exec "$REPO/common/tools/source-tree.sh" "$@"
