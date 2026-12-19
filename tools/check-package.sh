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
    dirs=$(find "$work/extract" -mindepth 1 -maxdepth 1 -type d)
    count=$(printf '%s\n' "$dirs" | awk 'NF { n++ } END { print n + 0 }')
    if [ "$count" -ne 1 ]; then
        printf 'expected one package directory, found %s\n' "$count" >&2
        exit 1
    fi
    package=$dirs
else
    printf '%s\n' "not an archive or directory: $input" >&2
    exit 2
fi

cmake -S "$root" -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
    -DGS_BUILD_LIBRETRO=ON -DBUILD_TESTING=ON
cmake --build "$work/build" --parallel --target gs-package-check

host="$work/build/adapters/libretro/gs-package-check"
cases=0
cases=$((cases + 1))
"$host" "$package"

if [ -f "$package/geosatchel_libretro.so" ]; then
    core=geosatchel_libretro.so
elif [ -f "$package/geosatchel_libretro.dylib" ]; then
    core=geosatchel_libretro.dylib
else
    printf 'no core found in %s\n' "$package" >&2
    exit 1
fi

for name in "$core" geosatchel_libretro.info geosatchel-boot.bios; do
    copy="$work/missing-$name"
    cp -R "$package" "$copy"
    rm -f "$copy/$name"
    cases=$((cases + 1))
    if "$host" "$copy"; then
        printf 'expected failure for missing %s\n' "$name" >&2
        exit 1
    fi
done

if ! [ "$cases" -gt 0 ]; then
    printf '%s\n' 'no package check cases ran' >&2
    exit 1
fi

printf 'package check: %s cases passed\n' "$cases"
