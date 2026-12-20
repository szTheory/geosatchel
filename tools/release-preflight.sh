#!/bin/sh
set -eu

if [ "$#" -ne 1 ]; then
    printf '%s\n' 'usage: tools/release-preflight.sh SHA' >&2
    exit 2
fi

sha=$1
case "$sha" in
    ''|*[!0-9a-f]*) printf '%s\n' 'release-preflight: SHA must be lowercase hexadecimal.' >&2; exit 2 ;;
esac
if [ "${#sha}" -ne 40 ]; then
    printf '%s\n' 'release-preflight: SHA must be the full 40-character commit.' >&2
    exit 2
fi

root=$(git rev-parse --show-toplevel 2>/dev/null) || {
    printf '%s\n' 'release-preflight: run inside a git checkout.' >&2
    exit 2
}
cd "$root"

if [ "$(git rev-parse --is-shallow-repository)" != false ]; then
    printf '%s\n' 'release-preflight: a full checkout is required (fetch-depth: 0).' >&2
    exit 1
fi
if ! git fetch --no-tags --prune origin '+refs/heads/main:refs/remotes/origin/main'; then
    printf '%s\n' 'release-preflight: cannot fetch origin/main.' >&2
    exit 1
fi
if ! git cat-file -e "$sha^{commit}" 2>/dev/null; then
    printf 'release-preflight: %s is not a local commit.\n' "$sha" >&2
    exit 1
fi
if ! git merge-base --is-ancestor "$sha" refs/remotes/origin/main; then
    printf 'release-preflight: %s is not an ancestor of origin/main.\n' "$sha" >&2
    exit 1
fi
if git show-ref --verify --quiet refs/heads/main; then
    ahead=$(git rev-list --count refs/remotes/origin/main..refs/heads/main)
    if [ "$ahead" -ne 0 ]; then
        printf 'release-preflight: local main is %s commit(s) ahead of origin/main.\n' "$ahead" >&2
        exit 1
    fi
fi
printf 'release-preflight: %s is pushed and contained in origin/main.\n' "$sha"
