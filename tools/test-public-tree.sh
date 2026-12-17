#!/bin/sh
# Planted paths that check-public-tree.sh must reject, and one it must accept.
set -eu

guard=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)/check-public-tree.sh
work=$(mktemp -d "${TMPDIR:-/tmp}/geosatchel-guard.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
cd "$work"
git init -q

try() {
    printf '%s\n' "$1" > planted.txt
    git add planted.txt
    "$guard" --index >/dev/null 2>&1
}
for line in '/Users/JSmith/x' '/Users/john.smith/x' 'cd /home/alice' \
    'copy /home/runner/a to /Users/alice/b' '/home/runnerx/a'; do
    if try "$line"; then
        printf 'Accepted a planted path: %s\n' "$line" >&2
        exit 1
    fi
done
try 'cache in /home/runner/work' || { printf '%s\n' 'Rejected the CI runner home.' >&2; exit 1; }
if mkdir .planning && : > .planning/x && git add -f .planning/x && "$guard" --index >/dev/null 2>&1; then
    printf '%s\n' 'Accepted a planted planning file.' >&2
    exit 1
fi
printf '%s\n' 'Public tree guard rejected every planted case.'
