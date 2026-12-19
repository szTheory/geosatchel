#!/bin/sh
set -eu

if [ "$#" -ne 1 ]; then
    printf '%s\n' "usage: $0 ARCHIVE-OR-DIRECTORY" >&2
    exit 2
fi

input=$1
root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/geosatchel-package-check.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
trap 'exit 1' HUP INT TERM

if [ -d "$input" ]; then
    package=$(CDPATH='' cd -- "$input" && pwd)
elif [ -f "$input" ]; then
    mkdir "$work/extract"
    tar -xzf "$input" -C "$work/extract"
    package=$(find "$work/extract" -mindepth 1 -maxdepth 1 -type d | head -1)
else
    printf '%s\n' "not an archive or directory: $input" >&2
    exit 2
fi
if [ -z "$package" ]; then
    printf '%s\n' 'no package directory' >&2
    exit 1
fi

cmake -S "$root" -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
    -DGS_BUILD_LIBRETRO=ON -DBUILD_TESTING=ON
cmake --build "$work/build" --parallel --target gs-package-check

host="$work/build/adapters/libretro/gs-package-check"
cases=0
cases=$((cases + 1))
"$host" "$package"
printf '%s\n' "package check: $cases cases passed"
