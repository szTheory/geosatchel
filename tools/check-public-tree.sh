#!/bin/sh
set -eu

root=$(git rev-parse --show-toplevel)
cd "$root"

case "${1:-}" in
    --index) [ "$#" -eq 1 ] ;;
    --history)
        [ "$#" -eq 2 ]
        revision=$(git rev-parse --verify --end-of-options "$2^{commit}")
        if [ "$(git rev-parse --is-shallow-repository)" != false ]; then
            printf '%s\n' 'The public history check requires a full checkout.' >&2
            exit 1
        fi
        ;;
    *) printf '%s\n' "Usage: $0 --index | --history <commit>" >&2; exit 2 ;;
esac

set -- "$@" ':(top,icase).planning' ':(top,icase).local' ':(top,icase).gsd'
mode=$1
shift
if [ "$mode" = --index ]; then
    blocked=$(git ls-files -- "$@")
else
    shift
    blocked=$(git log --full-history -1 --format=%H "$revision" -- "$@")
fi

if [ -n "$blocked" ]; then
    printf '%s\n' 'Public Git contains a reserved private path (.planning, .local or .gsd).' >&2
    exit 1
fi

# Tracked text must not name a user's home directory. CI's own runner home is fine.
pattern='/(Users|home)/[A-Za-z0-9_][A-Za-z0-9._-]*'
if [ "$mode" = --index ]; then
    set -- --cached -e "$pattern"
else
    set -- -e "$pattern" "$revision"
fi
status=0
named=$(git grep -I -n -o -E "$@" -- . ':!tools/check-public-tree.sh' ':!tools/test-public-tree.sh') || status=$?
[ "$status" -le 1 ] || exit "$status"
if printf '%s\n' "$named" | grep -v '/home/runner$' | grep .; then
    printf '%s\n' 'Public Git names a home directory.' >&2
    exit 1
fi
