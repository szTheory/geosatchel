#!/bin/sh
# geosatchel installer: resolve a release tag, verify the host archive against
# the release SHA256SUMS, verify every archive member and the inner checksums,
# and install the libretro core, its .info and the authored boot firmware into
# a user-scope directory. The install writes a receipt last; --check reports
# the install state without writing and --rollback restores the previous
# receipt's files and launcher pin.
#
# Test seams: GS_BASE_URL points at any release directory layout (the tests
# serve a fixture over file://); GS_INSTALL_DIR changes the destination;
# GS_LATEST_TAG substitutes the resolved latest tag so a test never needs the
# network.
set -eu

DEFAULT_BASE_URL=https://github.com/szTheory/geosatchel/releases
BASE_URL=${GS_BASE_URL:-$DEFAULT_BASE_URL}
INSTALL_DIR=${GS_INSTALL_DIR:-"${HOME}/.local/share/geosatchel"}
RECEIPT=$INSTALL_DIR/receipt.json
PREVIOUS_RECEIPT=$INSTALL_DIR/receipt.previous.json
PREVIOUS_DIR=$INSTALL_DIR/previous
INFO=geosatchel_libretro.info
FIRMWARE=geosatchel-boot.bios

usage() {
    cat <<'EOF'
Usage: install.sh [--version TAG | --tag TAG] [--check | --rollback] [--help]

Installs the geosatchel libretro core, geosatchel_libretro.info and the
authored geosatchel-boot.bios firmware into
${GS_INSTALL_DIR:-~/.local/share/geosatchel}, then writes receipt.json.

  --version TAG  install a pinned release tag (for example v0.20.0)
  --tag TAG      alias for --version
  --check        report up to date, update available or unknown; writes nothing
  --rollback     restore the previous receipt's files and launcher pin
  --help         show this message

Environment:
  GS_INSTALL_DIR  destination directory
  GS_BASE_URL     release base URL (default https://github.com/szTheory/geosatchel/releases)
  GS_LATEST_TAG   test seam: use this tag as releases/latest instead of resolving it
EOF
}

tag=
mode=install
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
        --check)
            mode=check
            shift
            ;;
        --rollback)
            mode=rollback
            shift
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

if ! command -v python3 >/dev/null 2>&1; then
    echo "install.sh: python3 is required for the install receipt" >&2
    exit 1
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

# The receipt helper is one embedded stdlib Python program shared by install,
# --check and --rollback. It runs from stdin so --check never creates a file.
gs_python() {
    python3 -I - "$@" <<'PY'
import hashlib
import json
import os
import re
import sys

SCHEMA = "geosatchel-install-receipt/v1"
TAG = re.compile(r"^v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$")
VERSION = re.compile(r"^[0-9]+\.[0-9]+\.[0-9]+$")
HEX64 = re.compile(r"^[0-9a-f]{64}$")
HEX40 = re.compile(r"^[0-9a-f]{40}$")
INSTALLED = ("geosatchel_libretro.info", "geosatchel-boot.bios")


class Corrupt(Exception):
    pass


def no_duplicates(pairs):
    found = {}
    for key, value in pairs:
        if key in found:
            raise Corrupt("duplicate key")
        found[key] = value
    return found


def load(path):
    try:
        with open(path, "r", encoding="utf-8") as handle:
            return json.load(handle, object_pairs_hook=no_duplicates)
    except (OSError, ValueError, Corrupt):
        raise Corrupt("unreadable")


def digest(path):
    sha = hashlib.sha256()
    try:
        with open(path, "rb") as handle:
            for block in iter(lambda: handle.read(65536), b""):
                sha.update(block)
    except OSError:
        return None
    return sha.hexdigest()


def validate(path, core):
    try:
        data = load(path)
    except Corrupt:
        return False
    if not isinstance(data, dict):
        return False
    if data.get("schema") != SCHEMA:
        return False
    if not isinstance(data.get("version"), str) \
            or not VERSION.fullmatch(data["version"]):
        return False
    if not isinstance(data.get("tag"), str) \
            or not TAG.fullmatch(data["tag"]):
        return False
    if not isinstance(data.get("source_commit"), str) \
            or not HEX40.fullmatch(data["source_commit"]):
        return False
    if not isinstance(data.get("core_sha256"), str) \
            or not HEX64.fullmatch(data["core_sha256"]):
        return False
    if not isinstance(data.get("launcher_pin"), str) \
            or not HEX64.fullmatch(data["launcher_pin"]):
        return False
    if not isinstance(data.get("installed_at"), str) \
            or not data["installed_at"].strip():
        return False
    files = data.get("files")
    expected = {core, INSTALLED[0], INSTALLED[1]}
    if not isinstance(files, dict) or set(files) != expected:
        return False
    for value in files.values():
        if not isinstance(value, str) or not HEX64.fullmatch(value):
            return False
    return files[core] == data["core_sha256"]


def status(path, directory, core):
    """0 = valid and every file matches; 1 = corrupt; 2 = a file mismatch."""
    if not validate(path, core):
        return 1
    data = load(path)
    for name, value in data["files"].items():
        if digest(os.path.join(directory, name)) != value:
            print(name)
            return 2
    return 0


def write(out, version, tag, commit, core_sha, pin, installed_at, *entries):
    files = {}
    for entry in entries:
        name, _, value = entry.partition("=")
        files[name] = value
    data = {
        "schema": SCHEMA,
        "version": version,
        "tag": tag,
        "source_commit": commit,
        "core_sha256": core_sha,
        "launcher_pin": pin,
        "installed_at": installed_at,
        "files": files,
    }
    with open(out, "w", encoding="utf-8", newline="\n") as handle:
        json.dump(data, handle, indent=2)
        handle.write("\n")
    return 0


def numbers(tag):
    return tuple(int(part) for part in tag[1:].split("-", 1)[0].split("."))


command = sys.argv[1]
if command == "validate":
    sys.exit(0 if validate(sys.argv[2], sys.argv[3]) else 1)
elif command == "status":
    sys.exit(status(sys.argv[2], sys.argv[3], sys.argv[4]))
elif command == "tag":
    data = load(sys.argv[2])
    print(data["tag"])
elif command == "write":
    sys.exit(write(*sys.argv[2:]))
elif command == "compare":
    first, second = sys.argv[2], sys.argv[3]
    if not (TAG.fullmatch(first) and TAG.fullmatch(second)):
        print("unknown")
    elif numbers(first) == numbers(second):
        print("equal")
    elif numbers(second) > numbers(first):
        print("newer")
    else:
        print("older")
else:
    sys.exit("unknown helper command")
PY
}

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{ print $1 }'
    else
        shasum -a 256 "$1" | awk '{ print $1 }'
    fi
}

require_user_scope() {
    case "$HOME" in
        /*) ;;
        *)
            echo "install.sh: refusing a non-user scope: $INSTALL_DIR (must be under \$HOME)" >&2
            exit 1
            ;;
    esac
    if printf '%s' "$HOME" | grep -q "[\"'|]"; then
        echo "install.sh: refusing a non-user scope: $INSTALL_DIR (must be under \$HOME)" >&2
        exit 1
    fi
    if [ "$(printf '%s' "$HOME" | wc -l | tr -d ' ')" != "0" ]; then
        echo "install.sh: refusing a non-user scope: $INSTALL_DIR (must be under \$HOME)" >&2
        exit 1
    fi
    case "$INSTALL_DIR" in
        "$HOME"|"$HOME"/*) ;;
        *)
            echo "install.sh: refusing a non-user scope: $INSTALL_DIR (must be under \$HOME)" >&2
            exit 1
            ;;
    esac
    if [ -L "$INSTALL_DIR" ]; then
        echo "install.sh: destination is a symbolic link: $INSTALL_DIR" >&2
        exit 1
    fi
}

resolve_tag() {
    if [ -n "$tag" ]; then
        case "$tag" in
            v[0-9]*) ;;
            *)
                echo "install.sh: invalid tag: $tag (expected vX.Y.Z)" >&2
                exit 2
                ;;
        esac
        return
    fi
    if [ -n "${GS_LATEST_TAG:-}" ]; then
        tag=$GS_LATEST_TAG
    else
        if ! resolved=$(curl -fsSL -o /dev/null -w '%{url_effective}' "$BASE_URL/latest"); then
            echo "install.sh: could not resolve a release tag from $BASE_URL/latest" >&2
            exit 1
        fi
        tag=${resolved##*/}
    fi
    case "$tag" in
        v[0-9]*) ;;
        *)
            echo "install.sh: could not resolve a release tag from $BASE_URL/latest" >&2
            exit 1
            ;;
    esac
}

check_members() {
    archive=$1
    stem=$2
    tar -tzf "$archive" > "$work/members"
    tar -tvzf "$archive" > "$work/types"
    bad=$(awk -v stem="$stem" \
        -v allowed="$core $INFO $FIRMWARE boot-witness.ngc progress-witness.ngc LICENSE THIRD-PARTY-NOTICES README.md SOURCE.txt SHA256SUMS" '
        BEGIN {
            count = split(allowed, names, " ")
            for (i = 1; i <= count; i++) {
                ok[names[i]] = 1
            }
        }
        function refuse(name) {
            print name
            bad = 1
            exit
        }
        {
            raw = $0
            name = raw
            sub(/\/$/, "", name)
            if (name == "") refuse(raw)
            if (name ~ /^\// || name ~ /^[A-Za-z]:/) refuse(raw)
            parts = split(name, segment, "/")
            if (parts < 1 || segment[1] != stem) refuse(raw)
            if (seen[name]++) refuse(raw)
            if (parts == 1) {
                if (raw !~ /\/$/) refuse(raw)
                dirs++
                next
            }
            if (parts != 2) refuse(raw)
            if (!(segment[2] in ok)) refuse(raw)
            if (raw ~ /\/$/) refuse(raw)
        }
        END {
            if (!bad && dirs != 1) print stem
        }' "$work/members")
    if [ -n "$bad" ]; then
        echo "install.sh: archive member is not allowed: $bad" >&2
        exit 1
    fi
    types=$(cut -c1 "$work/types")
    if printf '%s\n' "$types" | grep -qv '^[-d]$'; then
        echo "install.sh: archive member is not allowed: $stem" >&2
        exit 1
    fi
    if [ "$(printf '%s\n' "$types" | grep -c '^d$' || true)" != "1" ]; then
        echo "install.sh: archive member is not allowed: $stem" >&2
        exit 1
    fi
}

inner_checksum() {
    awk -v n="$1" '$2 == n { print $1 }' "$top/SHA256SUMS"
}

verify_inner() {
    name=$1
    expected=$(inner_checksum "$name")
    if ! printf '%s\n' "$expected" | grep -Eq '^[0-9a-f]{64}$'; then
        echo "install.sh: inner SHA256SUMS has no entry for $name" >&2
        exit 1
    fi
    actual=$(sha256_of "$top/$name")
    if [ "$actual" != "$expected" ]; then
        echo "install.sh: inner digest mismatch for $name: expected $expected, got $actual" >&2
        exit 1
    fi
}

work=
stage=
cleanup() {
    if [ -n "$work" ]; then
        rm -rf "$work"
    fi
    if [ -n "$stage" ]; then
        rm -rf "$stage"
    fi
}
trap cleanup EXIT INT TERM

check_release() {
    if [ ! -e "$RECEIPT" ]; then
        echo "geosatchel: unknown (no receipt at $RECEIPT)"
        return 0
    fi
    if out=$(gs_python status "$RECEIPT" "$INSTALL_DIR" "$core"); then
        :
    else
        rc=$?
        if [ "$rc" = "1" ]; then
            echo "geosatchel: unknown (receipt is unreadable)"
        else
            echo "geosatchel: unknown (installed files do not match the receipt)"
        fi
        return 0
    fi
    installed_tag=$(gs_python tag "$RECEIPT")
    latest=
    if [ -n "${GS_LATEST_TAG:-}" ]; then
        latest=$GS_LATEST_TAG
    else
        if resolved=$(curl -fsSL -o /dev/null -w '%{url_effective}' "$BASE_URL/latest" 2>/dev/null); then
            latest=${resolved##*/}
        fi
    fi
    case "$latest" in
        v[0-9]*) ;;
        *)
            echo "geosatchel: unknown (could not resolve releases/latest)"
            return 0
            ;;
    esac
    result=$(gs_python compare "$installed_tag" "$latest")
    case "$result" in
        equal)
            echo "geosatchel: up to date ($installed_tag)"
            ;;
        newer)
            echo "geosatchel: update available ($installed_tag -> $latest)"
            ;;
        unknown)
            echo "geosatchel: unknown (could not resolve releases/latest)"
            ;;
        *)
            echo "geosatchel: unknown (installed $installed_tag is newer than releases/latest $latest)"
            ;;
    esac
    return 0
}

rollback_release() {
    require_user_scope
    if [ ! -e "$PREVIOUS_RECEIPT" ]; then
        echo "install.sh: no previous receipt to roll back to: $PREVIOUS_RECEIPT" >&2
        exit 1
    fi
    if ! gs_python validate "$PREVIOUS_RECEIPT" "$core"; then
        echo "install.sh: previous receipt is corrupt: $PREVIOUS_RECEIPT" >&2
        exit 1
    fi
    if out=$(gs_python status "$PREVIOUS_RECEIPT" "$PREVIOUS_DIR" "$core"); then
        :
    else
        echo "install.sh: installed files do not match the receipt: $out" >&2
        exit 1
    fi
    previous_tag=$(gs_python tag "$PREVIOUS_RECEIPT")
    stage=$(mktemp -d "$INSTALL_DIR/.rollback.XXXXXX")
    for name in "$core" "$INFO" "$FIRMWARE"; do
        cp "$PREVIOUS_DIR/$name" "$stage/$name"
        mv -f "$stage/$name" "$INSTALL_DIR/$name"
    done
    cp "$PREVIOUS_RECEIPT" "$stage/receipt.json"
    mv -f "$stage/receipt.json" "$RECEIPT"
    if ! gs_python status "$RECEIPT" "$INSTALL_DIR" "$core" >/dev/null; then
        echo "install.sh: restored files do not match the receipt" >&2
        exit 1
    fi
    rm -rf "$PREVIOUS_DIR"
    rm -f "$PREVIOUS_RECEIPT"
    echo "geosatchel: rolled back to $previous_tag"
}

install_release() {
    require_user_scope

    existing_receipt=0
    if [ -e "$RECEIPT" ]; then
        if out=$(gs_python status "$RECEIPT" "$INSTALL_DIR" "$core"); then
            existing_receipt=1
        else
            rc=$?
            if [ "$rc" = "1" ]; then
                echo "install.sh: install receipt is corrupt: $RECEIPT" >&2
                exit 1
            fi
            echo "install.sh: installed files do not match the receipt: $out" >&2
            exit 1
        fi
    fi

    warn_no_receipt=0
    if [ "$existing_receipt" = "0" ] && [ -d "$INSTALL_DIR" ] \
            && [ -n "$(ls -A "$INSTALL_DIR")" ]; then
        warn_no_receipt=1
    fi

    resolve_tag

    work=$(mktemp -d)
    curl -fsSL -o "$work/SHA256SUMS" "$BASE_URL/download/$tag/SHA256SUMS"
    curl -fsSL -o "$work/$asset" "$BASE_URL/download/$tag/$asset"

    expected=$(awk -v n="$asset" '$2 == n { print $1 }' "$work/SHA256SUMS")
    if ! printf '%s\n' "$expected" | grep -Eq '^[0-9a-f]{64}$'; then
        echo "SHA256SUMS has no entry for $asset" >&2
        exit 1
    fi

    actual=$(sha256_of "$work/$asset")
    if [ "$actual" != "$expected" ]; then
        echo "digest mismatch for $asset: expected $expected, got $actual" >&2
        exit 1
    fi

    printf 'installing geosatchel %s (sha256 %s)\n' "$tag" "$expected"

    check_members "$work/$asset" "${asset%.tar.gz}"

    mkdir "$work/extract"
    tar -xzf "$work/$asset" -C "$work/extract"
    top="$work/extract/${asset%.tar.gz}"

    if [ ! -f "$top/SOURCE.txt" ]; then
        echo "install.sh: SOURCE.txt is missing, incomplete or dirty" >&2
        exit 1
    fi
    source_version=$(awk -F= '$1 == "version" { print $2 }' "$top/SOURCE.txt")
    source_commit=$(awk -F= '$1 == "source_commit" { print $2 }' "$top/SOURCE.txt")
    if ! printf '%s\n' "$source_version" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$'; then
        echo "install.sh: SOURCE.txt is missing, incomplete or dirty" >&2
        exit 1
    fi
    if ! printf '%s\n' "$source_commit" | grep -Eq '^[0-9a-f]{40}$'; then
        echo "install.sh: SOURCE.txt is missing, incomplete or dirty" >&2
        exit 1
    fi
    if grep -q 'dirty=true' "$top/SOURCE.txt"; then
        echo "install.sh: SOURCE.txt is missing, incomplete or dirty" >&2
        exit 1
    fi
    if [ ! -f "$top/SHA256SUMS" ]; then
        echo "install.sh: inner SHA256SUMS is missing" >&2
        exit 1
    fi
    verify_inner "$core"
    verify_inner "$INFO"
    verify_inner "$FIRMWARE"

    mkdir -p "$INSTALL_DIR"
    if [ "$warn_no_receipt" = "1" ]; then
        echo "install.sh: warning: no install receipt; this install has no rollback point" >&2
    fi

    if [ "$existing_receipt" = "1" ]; then
        rm -rf "$PREVIOUS_DIR"
        rm -f "$PREVIOUS_RECEIPT"
        mkdir "$PREVIOUS_DIR"
        for name in "$core" "$INFO" "$FIRMWARE"; do
            cp -p "$INSTALL_DIR/$name" "$PREVIOUS_DIR/$name"
        done
        cp -p "$RECEIPT" "$PREVIOUS_RECEIPT"
    fi

    stage=$(mktemp -d "$INSTALL_DIR/.stage.XXXXXX")
    for name in "$core" "$INFO" "$FIRMWARE"; do
        cp "$top/$name" "$stage/$name"
    done
    sha_core=$(sha256_of "$stage/$core")
    sha_info=$(sha256_of "$stage/$INFO")
    sha_firmware=$(sha256_of "$stage/$FIRMWARE")
    if [ "$sha_core" != "$(inner_checksum "$core")" ] \
            || [ "$sha_info" != "$(inner_checksum "$INFO")" ] \
            || [ "$sha_firmware" != "$(inner_checksum "$FIRMWARE")" ]; then
        echo "install.sh: staged files do not match the archive checksums" >&2
        exit 1
    fi

    mkdir "$stage/backup"
    for name in "$core" "$INFO" "$FIRMWARE"; do
        if [ -e "$INSTALL_DIR/$name" ]; then
            cp -p "$INSTALL_DIR/$name" "$stage/backup/$name"
        fi
    done
    for name in "$core" "$INFO" "$FIRMWARE"; do
        if ! mv -f "$stage/$name" "$INSTALL_DIR/$name"; then
            for restore in "$core" "$INFO" "$FIRMWARE"; do
                if [ -e "$stage/backup/$restore" ]; then
                    mv -f "$stage/backup/$restore" "$INSTALL_DIR/$restore" || true
                else
                    rm -f "$INSTALL_DIR/$restore" || true
                fi
            done
            echo "install.sh: could not install $name into $INSTALL_DIR" >&2
            exit 1
        fi
    done

    installed_at=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    gs_python write "$stage/receipt.json" "$source_version" "$tag" \
        "$source_commit" "$sha_core" "$sha_core" "$installed_at" \
        "$core=$sha_core" "$INFO=$sha_info" "$FIRMWARE=$sha_firmware"
    mv -f "$stage/receipt.json" "$RECEIPT"

    printf 'installed %s and geosatchel_libretro.info into %s\n' "$core" "$INSTALL_DIR"
    printf 'installed %s into %s\n' "$FIRMWARE" "$INSTALL_DIR"
    printf 'wrote install receipt %s\n' "$RECEIPT"
}

case "$mode" in
    check)
        check_release
        ;;
    rollback)
        rollback_release
        ;;
    install)
        install_release
        ;;
esac
