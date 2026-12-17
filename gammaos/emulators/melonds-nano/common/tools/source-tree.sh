#!/bin/bash
# The emulator's source as the build sees it.
#
# The upstream emulator is a git submodule (upstream/<name>) and is never edited. (In a source
# bundle it is that folder's files without git, with the commits they are in a file beside
# it, upstream/<name>.pin; "stage" then works without git.) The GammaOS
# changes live beside it in two forms:
#   patches/*.patch   changes to files upstream has
#   core/             files upstream does not have, at the path they take in the tree
# This script puts the three together into a build tree outside the checkout, and turns edits
# made in that build tree back into patches/ and core/.
#
#   tools/source-tree.sh stage [dir]     assemble the build tree (the build scripts call this)
#   tools/source-tree.sh update [dir]    fold the build tree's edits back into patches/ and core/
#   tools/source-tree.sh status [dir]    list the files edited in the build tree since it was assembled
#   tools/source-tree.sh path            print the default build tree
#
# The default build tree is out/<project>/src of the Android tree this repository sits in
# (gammaos/emulators/<project>), or .build/src inside the repository when it is cloned alone.
#
# Editing a file upstream has: edit it in the build tree, build, then run "update". A file of
# ours (core/) can be edited in core/ (the next "stage" copies it over) or in the build tree
# ("update" brings it back). "stage" stops rather than overwrite edits made in the build tree.
#
# patches/groups names the patch each upstream file's changes go to: one line per rule,
# "<patch file> <path prefix>", the first match wins. "update" stops on a changed file no rule
# covers, so a new change is always filed on purpose.
#
# Environment:
#   SOURCE_TREE_DISCARD=1   "stage" throws away edits made in the build tree instead of stopping

set -euo pipefail

# the emulator repository: the one this file is called for (NANO_REPO, set by the wrapper
# tools/source-tree.sh of each repository), else the folder above this one
REPO="${NANO_REPO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}"
PROJECT="$(basename "$REPO")"
STAMP_NAME=".gammaos-source-tree"

die() { echo "$PROJECT: $*" >&2; exit 1; }

upstream_dir() {
    local found=""
    for d in "$REPO"/upstream/*/; do
        [ -d "$d" ] || continue
        [ -z "$found" ] || die "more than one folder in upstream/"
        found="${d%/}"
    done
    [ -n "$found" ] || die "no upstream folder in upstream/"
    echo "$found"
}

default_tree() {
    local top
    top="$(cd "$REPO/../../.." && pwd)"
    if [ -f "$top/build/envsetup.sh" ] && [ "$REPO" = "$top/gammaos/emulators/$PROJECT" ]; then
        echo "$top/out/$PROJECT/src"
    else
        echo "$REPO/.build/src"
    fi
}

# The submodule and the submodules it has in turn, checked out at the commits they are pinned to.
ensure_upstream() {
    local up="$1" rel="${1#$REPO/}"
    # a source bundle: the files are there as they are, nothing to check out
    if [ ! -e "$up/.git" ] && [ -f "$up.pin" ]; then return 0; fi
    if [ ! -e "$up/.git" ] || git -C "$REPO" submodule status --recursive -- "$rel" | grep -q '^[-+]'; then
        echo "$PROJECT: checking out $rel"
        git -C "$REPO" submodule update --init --recursive -- "$rel"
    fi
}

# What the build tree is made of: upstream's commits, the patches and our files.
tree_key() {
    local up="$1"
    {
        if [ ! -e "$up/.git" ] && [ -f "$up.pin" ]; then
            cat "$up.pin"
        else
            git -C "$up" rev-parse HEAD
            git -C "$up" submodule status --recursive
        fi
        (cd "$REPO" && find patches core -type f -print0 2>/dev/null | LC_ALL=C sort -z | xargs -0 -r sha256sum)
    } | sha256sum | cut -d' ' -f1
}

# Files changed in the build tree after it was assembled.
edited_files() {
    local tree="$1"
    [ -f "$tree/$STAMP_NAME" ] || return 0
    (cd "$tree" && find . -type f -newer "$STAMP_NAME" ! -name "$STAMP_NAME" ! -name '*.pyc' ! -name '*.orig' ! -name '*.rej' | sed 's|^\./||' | LC_ALL=C sort)
}

cmd_stage() {
    local tree="${1:-$(default_tree)}" up key
    up="$(upstream_dir)"
    ensure_upstream "$up"
    key="$(tree_key "$up")"
    if [ -f "$tree/$STAMP_NAME" ] && [ "$(cat "$tree/$STAMP_NAME")" = "$key" ]; then
        return 0
    fi
    if [ "${SOURCE_TREE_DISCARD:-0}" != "1" ]; then
        local edits
        edits="$(edited_files "$tree")"
        if [ -n "$edits" ]; then
            echo "$PROJECT: patches/ or core/ changed, and these files were edited in $tree:" >&2
            echo "$edits" | sed 's/^/    /' >&2
            die "run tools/source-tree.sh update to keep the edits, or set SOURCE_TREE_DISCARD=1 to drop them"
        fi
    fi

    echo "$PROJECT: assembling the source tree in $tree"
    local fresh="$tree.fresh"
    rm -rf "$fresh"
    mkdir -p "$fresh" "$tree"
    rsync -a --exclude=.git "$up/" "$fresh/"
    local p
    for p in "$REPO"/patches/*.patch; do
        [ -f "$p" ] || continue
        (cd "$fresh" && patch -p1 --forward --batch --quiet --no-backup-if-mismatch -E < "$p") \
            || die "patches/$(basename "$p") does not apply to upstream"
    done
    if [ -d "$REPO/core" ]; then
        rsync -a "$REPO/core/" "$fresh/"
    fi
    # only files whose content changed are rewritten, so the next build recompiles just those
    rsync -rlpc --delete --exclude="/$STAMP_NAME" "$fresh/" "$tree/"
    rm -rf "$fresh"
    printf '%s\n' "$key" > "$tree/$STAMP_NAME"
}

# The patch file a changed upstream file belongs to (patches/groups).
patch_for() {
    local path="$1" name prefix
    while read -r name prefix; do
        case "$name" in ''|'#'*) continue ;; esac
        case "$path" in "$prefix"*) echo "$name"; return 0 ;; esac
    done < "$REPO/patches/groups"
    return 1
}

cmd_update() {
    local tree="${1:-$(default_tree)}" up
    up="$(upstream_dir)"
    ensure_upstream "$up"
    [ -f "$tree/$STAMP_NAME" ] || die "$tree is not an assembled source tree (run stage first)"
    [ -f "$REPO/patches/groups" ] || die "patches/groups is missing"

    local work
    work="$(mktemp -d)"
    trap 'rm -rf "$work"' RETURN
    (cd "$up" && find . \( -name .git -prune \) -o \( -type f -o -type l \) -print | sed 's|^\./||' | LC_ALL=C sort) > "$work/up.list"
    (cd "$tree" && find . \( -type f -o -type l \) ! -name "$STAMP_NAME" ! -name '*.pyc' ! -name '*.orig' ! -name '*.rej' -print | sed 's|^\./||' | grep -v '/__pycache__/' | LC_ALL=C sort) > "$work/tree.list"

    mkdir -p "$work/patches" "$work/core"
    local f name unfiled=0
    # files upstream has: changed or removed ones go to their patch
    while read -r f; do
        if [ -L "$up/$f" ] || [ -L "$tree/$f" ]; then
            # a link is kept as upstream has it
            [ -L "$up/$f" ] && [ -L "$tree/$f" ] && [ "$(readlink "$up/$f")" = "$(readlink "$tree/$f")" ] && continue
            die "$f: a symbolic link of upstream was changed or removed, which a patch cannot hold"
        fi
        if [ -e "$tree/$f" ]; then
            cmp -s "$up/$f" "$tree/$f" && continue
        fi
        if ! name="$(patch_for "$f")"; then
            echo "$PROJECT: no rule in patches/groups for $f" >&2
            unfiled=1
            continue
        fi
        if [ -e "$tree/$f" ]; then
            diff -u --label "a/$f" --label "b/$f" "$up/$f" "$tree/$f" >> "$work/patches/$name" || [ $? -eq 1 ] \
                || die "cannot diff $f (a binary file cannot be patched: replace it through core/ instead)"
        else
            diff -u --label "a/$f" --label /dev/null "$up/$f" /dev/null >> "$work/patches/$name" || [ $? -eq 1 ] \
                || die "cannot diff $f"
        fi
    done < "$work/up.list"
    [ "$unfiled" = 0 ] || die "add the files above to patches/groups and run update again"

    # files upstream does not have are ours
    LC_ALL=C comm -13 "$work/up.list" "$work/tree.list" > "$work/ours.list"
    rsync -a --files-from="$work/ours.list" "$tree/" "$work/core/"

    mkdir -p "$REPO/patches" "$REPO/core"
    find "$REPO/patches" -maxdepth 1 -name '*.patch' -delete
    cp "$work"/patches/*.patch "$REPO/patches/" 2>/dev/null || true
    rsync -rlpc --delete "$work/core/" "$REPO/core/"

    # the build tree now matches patches/ and core/ again
    tree_key "$up" > "$tree/$STAMP_NAME"
    echo "$PROJECT: patches/ and core/ match $tree"
}

cmd_status() {
    local tree="${1:-$(default_tree)}"
    [ -f "$tree/$STAMP_NAME" ] || die "$tree is not an assembled source tree (run stage first)"
    edited_files "$tree"
}

case "${1:-}" in
    stage)  shift; cmd_stage "$@" ;;
    update) shift; cmd_update "$@" ;;
    status) shift; cmd_status "$@" ;;
    path)   default_tree ;;
    *) sed -n '2,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//' >&2; exit 2 ;;
esac
