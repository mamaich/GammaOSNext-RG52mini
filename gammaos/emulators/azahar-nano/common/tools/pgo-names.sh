#!/bin/bash
# Makes a PGO profile independent of where the sources are checked out.
#
# The compiler names a static function by the path of the file it is compiled from, so a
# profile only fits a build whose sources sit at the very paths the profile was taken with.
# A profile kept in a repository therefore names its files from placeholders ("<repo>/",
# "<core>/", "<common>/"...) instead of folders, and each build gets a copy with its own
# folders filled in.
#
#   pgo-names.sh local    <llvm-profdata> <checked-in profile> <profile for this build> <name>=<folder>...
#   pgo-names.sh portable <llvm-profdata> <profile taken here> <profile to check in>    <name>=<folder>...
#
# Each <name>=<folder> pair says which folder the placeholder <name> stands for in this
# build, for example repo=/work/melonds-nano core=/work/melonds-nano/.stage/src. A folder
# inside another one (common/ inside the repository) is matched first.
#
# "local" leaves the output alone when it is already up to date.

set -euo pipefail

MODE="${1:-}"; PROFDATA="${2:-}"; IN="${3:-}"; OUT="${4:-}"
if [ $# -lt 5 ] || { [ "$MODE" != "local" ] && [ "$MODE" != "portable" ]; }; then
    sed -n '2,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//' >&2
    exit 2
fi
shift 4

# a path may hold any character sed gives a meaning to
pattern() { printf '%s' "$1" | sed 's/[][\\.*^$|]/\\&/g'; }
replacement() { printf '%s' "$1" | sed 's/[\\&|]/\\&/g'; }

# longest folder first, so a folder inside another one wins
PAIRS="$(for pair in "$@"; do
    name="${pair%%=*}"; folder="${pair#*=}"; folder="${folder%/}"
    printf '%d\t%s\t%s\n' "${#folder}" "$name" "$folder"
done | sort -rn | cut -f2-)"

SCRIPT=""
while IFS=$'\t' read -r name folder; do
    [ -n "$name" ] || continue
    if [ "$MODE" = "local" ]; then
        SCRIPT="$SCRIPT;s|^<$(pattern "$name")>/|$(replacement "$folder")/|"
    else
        SCRIPT="$SCRIPT;/^</!s|^$(pattern "$folder")/|<$(replacement "$name")>/|"
    fi
done <<< "$PAIRS"

if [ "$MODE" = "local" ]; then
    STAMP="$OUT.from"
    KEY="$(sha256sum "$IN" | cut -d' ' -f1) $PAIRS"
    if [ -f "$OUT" ] && [ "$(cat "$STAMP" 2>/dev/null)" = "$KEY" ]; then
        exit 0
    fi
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
"$PROFDATA" merge -text -o "$TMP/in.txt" "$IN"
# names start a line: a function's own, and the targets of its indirect calls
sed "${SCRIPT#;}" "$TMP/in.txt" > "$TMP/out.txt"
"$PROFDATA" merge -o "$TMP/out.profdata" "$TMP/out.txt"
mkdir -p "$(dirname "$OUT")"
mv -f "$TMP/out.profdata" "$OUT"
if [ "$MODE" = "local" ]; then
    printf '%s' "$KEY" > "$STAMP"
fi
