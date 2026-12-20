#!/bin/sh
# geosatchel installer: resolve a release tag, verify the host archive against
# the release SHA256SUMS, and install the libretro core and its .info into a
# user-scope directory.
#
# Test seams: GS_BASE_URL points at any release directory layout (the tests
# serve a fixture over file://); GS_INSTALL_DIR changes the destination.
set -eu

DEFAULT_BASE_URL=https://github.com/szTheory/geosatchel/releases
BASE_URL=${GS_BASE_URL:-$DEFAULT_BASE_URL}
INSTALL_DIR=${GS_INSTALL_DIR:-"${HOME}/.local/share/geosatchel"}

usage() {
    cat <<'EOF'
Usage: install.sh [--version TAG | --tag TAG] [--help]

Installs the geosatchel libretro core and geosatchel_libretro.info into
${GS_INSTALL_DIR:-~/.local/share/geosatchel}.

  --version TAG  install a pinned release tag (for example v0.20.0)
  --tag TAG      alias for --version
  --help         show this message

Environment:
  GS_INSTALL_DIR  destination directory
  GS_BASE_URL     release base URL (default https://github.com/szTheory/geosatchel/releases)
EOF
}

tag=
while [ "$#" -gt 0 ]; do
    case "$1" in
        --version|--tag)
            if [ "$#" -lt 2 ]; then
                echo "install.sh: $1 requires a tag" >&2
                exit 2
            fi
            tag=$2
            shift 2
            ;;
        --help|-h)
            usage
            exit 0
            ;;
        *)
            echo "install.sh: unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

if [ -n "$tag" ]; then
    case "$tag" in
        v[0-9]*) ;;
        *)
            echo "install.sh: invalid tag: $tag (expected vX.Y.Z)" >&2
            exit 2
            ;;
    esac
else
    resolved=$(curl -fsSL -o /dev/null -w '%{url_effective}' "$BASE_URL/latest")
    tag=${resolved##*/}
    case "$tag" in
        v*) ;;
        *)
            echo "install.sh: could not resolve a release tag from $BASE_URL/latest" >&2
            exit 1
            ;;
    esac
fi

os=$(uname -s)
arch=$(uname -m)
case "$os/$arch" in
    Linux/x86_64)
        asset=geosatchel-libretro-linux-x86_64.tar.gz
        core=geosatchel_libretro.so
        ;;
    Darwin/arm64)
        asset=geosatchel-libretro-macos-arm64.tar.gz
        core=geosatchel_libretro.dylib
        ;;
    *)
        echo "unsupported platform: $os/$arch; supported: Linux x86_64 and macOS arm64" >&2
        exit 2
        ;;
esac

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

curl -fsSL -o "$work/SHA256SUMS" "$BASE_URL/download/$tag/SHA256SUMS"
curl -fsSL -o "$work/$asset" "$BASE_URL/download/$tag/$asset"

expected=$(awk -v n="$asset" '$2 == n { print $1 }' "$work/SHA256SUMS")
if ! printf '%s\n' "$expected" | grep -Eq '^[0-9a-f]{64}$'; then
    echo "SHA256SUMS has no entry for $asset" >&2
    exit 1
fi

if command -v sha256sum >/dev/null 2>&1; then
    actual=$(sha256sum "$work/$asset" | awk '{ print $1 }')
else
    actual=$(shasum -a 256 "$work/$asset" | awk '{ print $1 }')
fi

if [ "$actual" != "$expected" ]; then
    echo "digest mismatch for $asset: expected $expected, got $actual" >&2
    exit 1
fi

printf 'installing geosatchel %s (sha256 %s)\n' "$tag" "$expected"

mkdir "$work/extract"
tar -xzf "$work/$asset" -C "$work/extract"
top="$work/extract/${asset%.tar.gz}"
mkdir -p "$INSTALL_DIR"
cp "$top/$core" "$INSTALL_DIR/$core"
cp "$top/geosatchel_libretro.info" "$INSTALL_DIR/geosatchel_libretro.info"
printf 'installed %s and geosatchel_libretro.info into %s\n' "$core" "$INSTALL_DIR"
