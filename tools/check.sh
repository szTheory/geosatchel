#!/bin/sh
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/geosatchel-check.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
trap 'exit 1' HUP INT TERM

cmake -S "$root" -B "$work/build" -DCMAKE_BUILD_TYPE=Release -DGS_BUILD_LIBFUTURO=ON -DGS_BUILD_LIBRETRO=ON
cmake --build "$work/build" --parallel
ctest --test-dir "$work/build" --output-on-failure

native=$("$work/build/gs-native-test" "$work/build/fixtures/color-diagnostic.ngc" \
    "$work/build/fixtures/flash-witness.ngc")
source_sdk=$("$work/build/sdk/consumer/gs-sdk-consumer" "$work/build/fixtures/color-diagnostic.ngc")
package_native=$("$work/build/gs-package-native" "$work/build/fixtures/geosatchel-boot.bios" \
    "$work/build/fixtures/boot-witness.ngc")
package_source=$("$work/build/sdk/consumer/gs-sdk-package" "$work/build/fixtures/geosatchel-boot.bios" \
    "$work/build/fixtures/boot-witness.ngc")

cp "$work/build/fixtures/color-diagnostic.ngc" "$work/diagnostic.ngc"
cp "$work/build/fixtures/geosatchel-boot.bios" "$work/boot.bios"
cp "$work/build/fixtures/boot-witness.ngc" "$work/witness.ngc"
cp "$work/build/fixtures/progress-witness.ngc" "$work/progress.ngc"
cmake --install "$work/build" --prefix "$work/staging"
mv "$work/staging" "$work/relocated"
cp -R "$root/sdk/consumer" "$work/consumer"
rm -rf -- "$work/build"
cmake -S "$work/consumer" -B "$work/consumer-build" \
    "-DSDK_PREFIX=$work/relocated" \
    "-DCMAKE_IGNORE_PREFIX_PATH=$root;$work/build;$work/staging"
cmake --build "$work/consumer-build" --parallel
installed=$("$work/consumer-build/gs-sdk-consumer" "$work/diagnostic.ngc")
printf '%s\n' "$native" "source $source_sdk" "installed $installed"
test "${native#*digest=}" = "${source_sdk#*digest=}"
test "$source_sdk" = "$installed"
package_installed=$("$work/consumer-build/gs-sdk-package" "$work/boot.bios" "$work/witness.ngc")
"$work/consumer-build/gs-sdk-package" "$work/boot.bios" "$work/witness.ngc" "$work/progress.ngc" 0x78100 >/dev/null
printf '%s\n' "$package_native" "source $package_source" "installed $package_installed"
test "${package_native#*digest=}" = "${package_source#*digest=}"
test "$package_source" = "$package_installed"

cmake -S "$root" -B "$work/mutation" -DCMAKE_BUILD_TYPE=Release -DGS_TEST_VBLANK_MUTATION=ON
cmake --build "$work/mutation" --parallel --target gs-native-test
if "$work/mutation/gs-native-test" "$work/mutation/fixtures/color-diagnostic.ngc" \
    "$work/mutation/fixtures/flash-witness.ngc" > "$work/mutation.log" 2>&1; then
    printf '%s\n' 'The vblank timing mutation unexpectedly passed.' >&2
    exit 1
fi
if ! grep -F 'm->run.trace.first_vblank == 78280' "$work/mutation.log"; then
    cat "$work/mutation.log" >&2
    exit 1
fi
printf '%s\n' 'One-tick vblank mutation rejected by the expected assertion.'
