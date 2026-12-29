#!/bin/sh
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/geosatchel-san.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
trap 'exit 1' HUP INT TERM

CFLAGS='-O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all' \
    LDFLAGS='-fsanitize=address,undefined' cmake -S "$root" -B "$work" -DGS_BUILD_LIBRETRO=ON
cmake --build "$work" --parallel
ctest --parallel "$(getconf _NPROCESSORS_ONLN)" --test-dir "$work" --output-on-failure --no-tests=error
