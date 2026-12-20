#!/bin/sh
set -eu

if [ "$(uname -s)/$(uname -m)" != Linux/x86_64 ] || [ "$#" -ne 3 ]; then
    printf '%s\n' 'Usage on Linux x86_64: tools/package-preview.sh CLEAN_SOURCE SOURCE_COMMIT OUTPUT_DIR' >&2
    exit 2
fi

src=$(CDPATH='' cd -- "$1" && pwd)
revision=$2
out=$(CDPATH='' cd -- "$3" && pwd)
case "$revision" in
    ''|*[!0-9a-f]*) printf '%s\n' 'Supply a hexadecimal source commit.' >&2; exit 2 ;;
esac
if [ "${#revision}" -ne 40 ]; then
    printf '%s\n' 'Supply the full source commit.' >&2
    exit 2
fi
# SOURCE.txt names the exact tree behind the archive, so refuse to stamp a
# caller-supplied commit that is not HEAD or to package a dirty work tree.
# An exported (non-git) source tree is allowed only with an explicit opt-out.
if git -C "$src" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    head=$(git -C "$src" rev-parse HEAD 2>/dev/null) || {
        printf '%s\n' 'Cannot resolve the source tree HEAD commit.' >&2
        exit 2
    }
    if [ "$head" != "$revision" ]; then
        printf '%s\n' "SOURCE_COMMIT $revision is not the source tree HEAD ($head)." >&2
        exit 2
    fi
    if [ -n "$(git -C "$src" status --porcelain 2>/dev/null)" ]; then
        printf '%s\n' 'The source tree is dirty; package a clean checkout.' >&2
        exit 2
    fi
elif [ "${GS_ALLOW_EXPORTED_SOURCE:-}" != 1 ]; then
    printf '%s\n' 'The source tree is not a git work tree; set GS_ALLOW_EXPORTED_SOURCE=1 to package an exported tree.' >&2
    exit 2
fi
version=$(cat "$src/version.txt")
old_ifs=$IFS
IFS=.
set -f
set -- $version
set +f
IFS=$old_ifs
if [ "$#" -ne 3 ] || [ -z "$1" ] || [ -z "$2" ] || [ -z "$3" ]; then
    printf '%s\n' 'version.txt must be MAJOR.MINOR.PATCH.' >&2
    exit 2
fi
case "$1$2$3" in
    *[!0-9]*) printf '%s\n' 'version.txt must be MAJOR.MINOR.PATCH.' >&2; exit 2 ;;
esac
work=$(mktemp -d "${TMPDIR:-/tmp}/geosatchel-preview.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
trap 'exit 1' HUP INT TERM
name=geosatchel-$version-authored-preview-linux-x86_64
stage="$work/$name"
if [ -e "$out/$name.tar.gz" ] || [ -e "$out/$name.tar.gz.sha256" ]; then
    printf '%s\n' 'The preview already exists in the output directory.' >&2
    exit 1
fi
mkdir "$stage"
cmake -S "$src" -B "$work/build" -DCMAKE_BUILD_TYPE=Release -DGS_BUILD_LIBRETRO=ON
cmake --build "$work/build" --parallel
ctest --test-dir "$work/build" --output-on-failure --no-tests=error
cp "$work/build/adapters/libretro/geosatchel_libretro.so" "$stage/"
cp "$work/build/adapters/libretro/geosatchel_libretro.info" "$stage/"
for fixture in geosatchel-boot.bios boot-witness.ngc progress-witness.ngc; do
    cp "$work/build/fixtures/$fixture" "$stage/"
done
cp "$src/LICENSE" "$stage/"
cp "$src/docs/authored-preview.md" "$stage/README.md"
{
    printf '%s\n\n' 'libretro API header'
    sed -n '12,27p' "$work/build/adapters/libretro/include/libretro.h" | sed 's/^ \* \{0,1\}//'
    printf '\n%s\n' 'SHA-256 implementation from libfuturo (Apache-2.0, see LICENSE).'
} > "$stage/THIRD-PARTY-NOTICES"
printf 'version=%s\nsource_commit=%s\nplatform=linux-x86_64\nsource=https://github.com/szTheory/geosatchel\n' "$version" "$revision" > "$stage/SOURCE.txt"
(
    cd "$stage"
    sha256sum LICENSE README.md SOURCE.txt THIRD-PARTY-NOTICES geosatchel_libretro.so geosatchel_libretro.info geosatchel-boot.bios \
        boot-witness.ngc progress-witness.ngc > SHA256SUMS
)
LC_ALL=C tar --sort=name --mtime='@0' --owner=0 --group=0 --numeric-owner \
    -C "$work" -cf "$work/preview.tar" "$name"
gzip -n "$work/preview.tar"
mv "$work/preview.tar.gz" "$out/$name.tar.gz"
(
    cd "$out"
    sha256sum "$name.tar.gz" > "$name.tar.gz.sha256"
)
