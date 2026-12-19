#!/bin/sh
set -eu

if [ "$#" -ne 0 ]; then
    printf '%s\n' "usage: $0" >&2
    exit 2
fi

root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/geosatchel-fuzz.XXXXXXXX")
# The save plant dies on its guard-page fault, so the gate owns the plant
# directory it leaves behind under the same TMPDIR root.
cleanup() {
    rm -rf -- "$work"
    rm -rf -- "${TMPDIR:-/tmp}"/geosatchel-fuzz-plant-*
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

cmake -S "$root" -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
    -DGS_BUILD_LIBRETRO=ON -DBUILD_TESTING=ON
cmake --build "$work/build" --parallel --target gs-fuzz-test

fuzz="$work/build/adapters/libretro/gs-fuzz-test"
fixtures="$work/build/fixtures"
cases=${GS_FUZZ_CASES:-200}

# The positive run must pass and report exactly one case per target.
if ! "$fuzz" "$fixtures" --cases "$cases" >"$work/positive.log" 2>"$work/positive.err"; then
    printf '%s\n' 'the positive fuzz run failed' >&2
    cat "$work/positive.log" "$work/positive.err" >&2
    exit 1
fi
if ! grep -q -F 'fuzz: passed' "$work/positive.log"; then
    printf '%s\n' 'the positive run did not report fuzz: passed' >&2
    cat "$work/positive.log" >&2
    exit 1
fi
reported=$(sed -n 's/^fuzz: cases=\([0-9][0-9]*\) .*/\1/p' "$work/positive.log" | head -n 1)
expected=$((cases * 5))
if [ -z "$reported" ]; then
    printf '%s\n' 'the positive run did not report a case count' >&2
    exit 1
fi
if [ "$reported" -ne "$expected" ]; then
    printf 'expected %s fuzz cases, ran %s\n' "$expected" "$reported" >&2
    exit 1
fi
if [ -n "${GS_FUZZ_REQUIRE_LIMITS:-}" ]; then
    if ! grep -q -F 'memory-limit=256MB' "$work/positive.log"; then
        printf '%s\n' 'the memory limit was required but not applied' >&2
        cat "$work/positive.log" >&2
        exit 1
    fi
elif ! grep -q -E 'memory-limit=(256MB|unavailable|skipped-asan)' "$work/positive.log"; then
    printf '%s\n' 'the positive run did not report a memory limit' >&2
    exit 1
fi

# Each plant must exit non-zero and leave its fault marker on stderr.
for target in cartridge console save; do
    rc=0
    "$fuzz" "$fixtures" --plant "$target" \
        >"$work/plant-$target.log" 2>"$work/plant-$target.err" || rc=$?
    if [ "$rc" -eq 0 ]; then
        printf 'the %s plant unexpectedly exited zero\n' "$target" >&2
        exit 1
    fi
    if ! grep -q -F "fuzz: plant=$target faulted" "$work/plant-$target.err"; then
        printf 'the %s plant did not report its fault marker\n' "$target" >&2
        cat "$work/plant-$target.err" >&2
        exit 1
    fi
done

# A run that executes zero cases must be an error.
rc=0
"$fuzz" "$fixtures" --cases 0 >"$work/zero.log" 2>"$work/zero.err" || rc=$?
if [ "$rc" -eq 0 ]; then
    printf '%s\n' 'the zero-case run unexpectedly exited zero' >&2
    exit 1
fi
if ! grep -q -F 'fuzz: no cases ran' "$work/zero.err"; then
    printf '%s\n' 'the zero-case run did not report fuzz: no cases ran' >&2
    cat "$work/zero.err" >&2
    exit 1
fi

printf '%s\n' 'fuzz gate: positive, three plants and zero-case guard passed'
