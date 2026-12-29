#!/bin/sh
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/geosatchel-check.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
trap 'exit 1' HUP INT TERM

cmake -S "$root" -B "$work/build" -DCMAKE_BUILD_TYPE=Release -DGS_BUILD_LIBFUTURO=ON -DGS_BUILD_LIBRETRO=ON
cmake --build "$work/build" --parallel
ctest --parallel "$(getconf _NPROCESSORS_ONLN)" --test-dir "$work/build" --output-on-failure --no-tests=error

native=$("$work/build/gs-native-test" "$work/build/fixtures/color-diagnostic.ngc" \
    "$work/build/fixtures/flash-witness.ngc")
source_sdk=$("$work/build/sdk/consumer/gs-sdk-consumer" "$work/build/fixtures/color-diagnostic.ngc")
package_native=$("$work/build/gs-package-native" "$work/build/fixtures/geosatchel-boot.bios" \
    "$work/build/fixtures/boot-witness.ngc")
package_source=$("$work/build/sdk/consumer/gs-sdk-package" "$work/build/fixtures/geosatchel-boot.bios" \
    "$work/build/fixtures/boot-witness.ngc")
original_bios="$work/build/fixtures/original-diagnostic.bios"
original_cart="$work/build/fixtures/original-diagnostic.ngp"
original_native=$("$work/build/geosatchel-diagnostic" --original-firmware "$original_bios" "$original_cart")
original_source=$("$work/build/sdk/consumer/gs-sdk-package" --original "$original_bios" "$original_cart")
test "$(printf '%s\n' "$original_native" | sed '/^original: digest=/d')" = 'frame=1 ticks=78280 overlap=#000000 audio_frames=611
frame=2 ticks=180765 overlap=#dbdbdb audio_frames=801
frame=3 ticks=283250 overlap=#dbdbdb audio_frames=800
frame=4 ticks=385735 overlap=#000000 audio_frames=801
frame=5 ticks=488220 overlap=#000000 audio_frames=801'
if "$work/build/geosatchel-diagnostic" --firmware "$work/build/fixtures/geosatchel-boot.bios" \
    "$original_cart" >"$work/wrong-profile.log" 2>&1; then
    printf '%s\n' 'Color unexpectedly accepted the Original Pocket diagnostic.' >&2
    exit 1
fi
grep -F 'Diagnostic media do not match the selected profile' "$work/wrong-profile.log"

cp "$original_bios" "$original_cart" "$work/"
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
original_installed=$("$work/consumer-build/gs-sdk-package" --original \
    "$work/original-diagnostic.bios" "$work/original-diagnostic.ngp")
printf '%s\n' "$original_native" "source $original_source" "installed $original_installed"
test "${original_native#*digest=}" = "${original_source#*digest=}"
test "$original_source" = "$original_installed"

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

cmake -S "$root" -B "$work/reset-mutation" -DCMAKE_BUILD_TYPE=Release \
    -DGS_TEST_RESET_MUTATION=ON -DGS_BUILD_LIBRETRO=ON -DBUILD_TESTING=ON
cmake --build "$work/reset-mutation" --parallel --target gs-libretro-console-test
python3 -I "$root/tests/console-journey.py" \
    "$work/reset-mutation/adapters/libretro/gs-libretro-console-test" \
    "$work/reset-mutation/fixtures" --expect-reset-mutation

cmake -S "$root" -B "$work/power-on-mutation" -DCMAKE_BUILD_TYPE=Release \
    -DGS_TEST_POWER_ON_MUTATION=ON -DGS_BUILD_LIBRETRO=ON -DBUILD_TESTING=ON
cmake --build "$work/power-on-mutation" --parallel --target gs-libretro-console-test
python3 -I "$root/tests/console-journey.py" \
    "$work/power-on-mutation/adapters/libretro/gs-libretro-console-test" \
    "$work/power-on-mutation/fixtures" --expect-power-on-mutation
printf '%s\n' 'Pending power-on mutation rejected by the inverted Phase 43 case.'

cp "$root/docs/diagnostic.md" "$work/diagnostic-retired.md"
printf '\nWith separately loaded firmware the console keeps its settings and clock\nacross cartridges.\n' \
    >> "$work/diagnostic-retired.md"
if python3 -I "$root/tests/diagnostic-doc.test.py" "$work/diagnostic-retired.md" \
        > "$work/doc-mutation.log" 2>&1; then
    printf '%s\n' 'The retired clock claim mutation unexpectedly passed.' >&2
    exit 1
fi
grep -F 'retired clock claim' "$work/doc-mutation.log"
printf '%s\n' 'Retired clock claim rejected by the documentation test.'
