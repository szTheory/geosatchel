"""Build and verify deterministic, version-free geosatchel libretro archives.

Python 3 standard library only. The archive contract is fixed: sorted member
names, mtime 0, uid/gid 0, empty owner names, fixed modes and a gzip header
with no timestamp. A repeat run over the same source and build must produce
byte-identical archives.
"""
import argparse
import gzip
import hashlib
import io
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

SOURCE_URL = "https://github.com/szTheory/geosatchel"
ARCHIVE_PREFIX = "geosatchel-libretro"
CORE_NAMES = {
    "linux-x86_64": "geosatchel_libretro.so",
    "macos-arm64": "geosatchel_libretro.dylib",
    "windows-x86_64": "geosatchel_libretro.dll",
}
KNOWN_ARCHIVES = tuple(
    f"{ARCHIVE_PREFIX}-{platform}.tar.gz" for platform in CORE_NAMES)
LIMITS = {
    "linux-x86_64": (
        "Built on Ubuntu 22.04; requires glibc {glibc_max} or newer."),
    "macos-arm64": (
        "Apple Silicon (arm64) only; there is no Intel or universal build."),
    "windows-x86_64": (
        "Static C runtime; no Visual C++ redistributable is required. "
        "There is no cartridge flash persistence until `save.c` is ported."),
}
MAX_MEMBERS = 16
MAX_MEMBER_BYTES = 256 * 1024 * 1024
MAX_TOTAL_BYTES = 512 * 1024 * 1024


def fail(message, code=2):
    print(f"package: {message}", file=sys.stderr)
    raise SystemExit(code)


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def write_text_lf(path, text):
    """Write staged text with LF endings on every platform.

    Path.write_text translates newlines on Windows, which would make the same
    commit produce different archive bytes and break the anchored SOURCE.txt
    assertions in tests/package.test.py.
    """
    with path.open("w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def require_file(path, label):
    if not path.is_file():
        fail(f"missing {label}: {path}")
    return path


def read_version(source):
    path = source / "version.txt"
    if not path.is_file():
        fail(f"missing version.txt: {path}")
    lines = path.read_text(encoding="utf-8").splitlines()
    if len(lines) != 1:
        fail("version.txt must contain exactly one MAJOR.MINOR.PATCH line")
    version = lines[0].strip()
    if not re.fullmatch(r"\d+\.\d+\.\d+", version):
        fail(f"version.txt must be MAJOR.MINOR.PATCH, got {version!r}")
    return version


def resolve_provenance(source):
    inside = subprocess.run(
        ["git", "-C", str(source), "rev-parse", "--is-inside-work-tree"],
        capture_output=True, text=True)
    if inside.returncode == 0 and inside.stdout.strip() == "true":
        status = subprocess.run(
            ["git", "-C", str(source), "status", "--porcelain"],
            capture_output=True, text=True)
        if status.returncode != 0:
            fail("cannot read the source tree status")
        head = subprocess.run(
            ["git", "-C", str(source), "rev-parse", "HEAD"],
            capture_output=True, text=True)
        if head.returncode != 0:
            fail("cannot resolve the source tree HEAD commit")
        dirty = bool(status.stdout.strip())
        if dirty and os.environ.get("GS_ALLOW_DIRTY_SOURCE") != "1":
            fail("the source tree is dirty; package a clean checkout or set "
                 "GS_ALLOW_DIRTY_SOURCE=1")
        if dirty:
            print("package: warning: packaging a dirty source tree", file=sys.stderr)
        return head.stdout.strip(), dirty
    if os.environ.get("GS_ALLOW_EXPORTED_SOURCE") != "1":
        fail("the source tree is not a git work tree; set "
             "GS_ALLOW_EXPORTED_SOURCE=1 to package an exported tree")
    return os.environ.get("GS_SOURCE_COMMIT") or "exported", False


def locate_core(build, core_name):
    matches = sorted(
        path for path in build.rglob(core_name)
        if path.is_file() and not path.is_symlink())
    if not matches:
        fail(f"missing core: no {core_name} under {build}")
    if len(matches) > 1:
        fail(f"found {len(matches)} {core_name} files under {build}: "
             f"{[str(path) for path in matches]}")
    return matches[0]


def render_third_party_notices(header_path):
    lines = header_path.read_text(encoding="utf-8").splitlines()
    marker = None
    for index, line in enumerate(lines):
        if "@paragraph LICENSE" in line:
            marker = index
            break
    if marker is None:
        fail(f"missing @paragraph LICENSE block in {header_path}")
    block = []
    for line in lines[marker + 1:]:
        stripped = line.strip()
        if stripped == "*/":
            break
        if not stripped.startswith("*"):
            break
        content = line.lstrip()[1:]
        if content.startswith(" "):
            content = content[1:]
        block.append(content)
    while block and not block[0].strip():
        block.pop(0)
    if block and block[0].startswith("The following license statement"):
        block.pop(0)
    while block and not block[0].strip():
        block.pop(0)
    while block and not block[-1].strip():
        block.pop()
    if not block:
        fail(f"empty MIT licence block in {header_path}")
    block.append("")
    block.append(
        "SHA-256 implementation from libfuturo (Apache-2.0, see LICENSE).")
    return "\n".join(block) + "\n"


def render_readme(template_path, version, platform, core_name, glibc_max):
    template = template_path.read_text(encoding="utf-8")
    for placeholder in ("@VERSION@", "@PLATFORM@", "@CORE@", "@LIMITS@"):
        if placeholder not in template:
            fail(f"README template is missing {placeholder}: {template_path}")
    limits = LIMITS[platform]
    if "{glibc_max}" in limits:
        limits = limits.format(glibc_max=glibc_max)
    return (template
            .replace("@VERSION@", version)
            .replace("@PLATFORM@", platform)
            .replace("@CORE@", core_name)
            .replace("@LIMITS@", limits))


def _tar_info(name, type_, mode, size):
    info = tarfile.TarInfo(name)
    info.type = type_
    info.mode = mode
    info.size = size
    info.mtime = 0
    info.uid = 0
    info.gid = 0
    info.uname = ""
    info.gname = ""
    return info


def write_archive(stage, stem):
    """Return the deterministic gzip-compressed tar bytes for a staged tree."""
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w",
                      format=tarfile.USTAR_FORMAT) as tar:
        tar.addfile(_tar_info(stem, tarfile.DIRTYPE, 0o755, 0))
        for path in sorted(stage.iterdir(), key=lambda item: item.name):
            if not path.is_file():
                fail(f"staged entry is not a regular file: {path}")
            data = path.read_bytes()
            tar.addfile(
                _tar_info(f"{stem}/{path.name}", tarfile.REGTYPE, 0o644,
                          len(data)),
                io.BytesIO(data))
    compressed = io.BytesIO()
    with gzip.GzipFile(fileobj=compressed, mode="wb", compresslevel=9,
                       mtime=0) as handle:
        handle.write(raw.getvalue())
    return compressed.getvalue()


def write_atomic(path, data):
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_bytes(data)
    os.replace(temporary, path)


def write_checksums(directory, exclude):
    lines = []
    for path in sorted(directory.iterdir(), key=lambda item: item.name):
        if path.name == exclude:
            continue
        if not path.is_file():
            fail(f"staged entry is not a regular file: {path}")
        lines.append(f"{sha256_file(path)}  {path.name}")
    write_text_lf(directory / exclude, "\n".join(lines) + "\n")


def write_outer_sums(out):
    names = sorted(name for name in KNOWN_ARCHIVES if (out / name).is_file())
    lines = [f"{sha256_file(out / name)}  {name}" for name in names]
    write_atomic(out / "SHA256SUMS", ("\n".join(lines) + "\n").encode())


def command_package(args):
    source = Path(args.source).resolve()
    build = Path(args.build).resolve()
    out = Path(args.out).resolve()
    platform = args.platform
    core_name = CORE_NAMES[platform]
    version = read_version(source)
    commit, dirty = resolve_provenance(source)
    core = locate_core(build, core_name)
    info = require_file(
        build / "adapters/libretro/geosatchel_libretro.info", "generated .info")
    fixtures = [
        require_file(build / "fixtures" / name, "fixture")
        for name in ("geosatchel-boot.bios", "boot-witness.ngc",
                     "progress-witness.ngc")
    ]
    license_path = require_file(source / "LICENSE", "LICENSE")
    template = require_file(source / "docs/package-readme.md.in", "README template")
    header = require_file(
        build / "adapters/libretro/include/libretro.h", "libretro API header")

    stem = f"{ARCHIVE_PREFIX}-{platform}"
    with tempfile.TemporaryDirectory(prefix="geosatchel-package-") as work:
        stage = Path(work) / stem
        stage.mkdir()
        shutil.copyfile(core, stage / core_name)
        shutil.copyfile(info, stage / "geosatchel_libretro.info")
        for fixture in fixtures:
            shutil.copyfile(fixture, stage / fixture.name)
        shutil.copyfile(license_path, stage / "LICENSE")
        write_text_lf(stage / "THIRD-PARTY-NOTICES",
                      render_third_party_notices(header))
        write_text_lf(stage / "README.md",
                      render_readme(template, version, platform, core_name,
                                    args.glibc_max))
        source_lines = [
            f"version={version}",
            f"source_commit={commit}",
            f"platform={platform}",
            f"source={SOURCE_URL}",
        ]
        if dirty:
            source_lines.append("dirty=true")
        write_text_lf(stage / "SOURCE.txt",
                      "\n".join(source_lines) + "\n")
        write_checksums(stage, "SHA256SUMS")
        archive = write_archive(stage, stem)

    out.mkdir(parents=True, exist_ok=True)
    write_atomic(out / f"{stem}.tar.gz", archive)
    write_outer_sums(out)
    print(f"package: {stem}.tar.gz")


def parse_sums(text, label):
    sums = {}
    for number, line in enumerate(text.splitlines(), 1):
        if not line:
            continue
        parts = line.split("  ", 1)
        if len(parts) != 2 or not re.fullmatch(r"[0-9a-f]{64}", parts[0]):
            fail(f"{label}: malformed line {number}: {line!r}", 1)
        name = parts[1]
        if name in sums:
            fail(f"{label}: duplicate entry {name!r}", 1)
        sums[name] = parts[0]
    return sums


def verify_archive(path, archive, release):
    stem = archive[:-len(".tar.gz")]
    platform = stem[len(ARCHIVE_PREFIX) + 1:]
    core_name = CORE_NAMES[platform]
    expected_files = {
        core_name,
        "geosatchel_libretro.info",
        "geosatchel-boot.bios",
        "boot-witness.ngc",
        "progress-witness.ngc",
        "LICENSE",
        "THIRD-PARTY-NOTICES",
        "README.md",
        "SOURCE.txt",
        "SHA256SUMS",
    }
    data = path.read_bytes()
    try:
        with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as tar:
            members = tar.getmembers()
            if len(members) > MAX_MEMBERS:
                fail(f"{archive}: {len(members)} members exceeds "
                     f"{MAX_MEMBERS}", 1)
            directories = []
            files = {}
            total = 0
            for member in members:
                raw = member.name
                if raw.startswith("/") or re.match(r"^[A-Za-z]:", raw):
                    fail(f"{archive}: absolute member name {raw!r}", 1)
                normalized = raw.rstrip("/")
                parts = normalized.split("/")
                if "" in parts or ".." in parts:
                    fail(f"{archive}: unsafe member name {raw!r}", 1)
                if member.isdir():
                    if normalized != stem:
                        fail(f"{archive}: unexpected directory {raw!r}", 1)
                    directories.append(normalized)
                    continue
                if not member.isfile():
                    fail(f"{archive}: unsupported member type {raw!r}", 1)
                if len(parts) != 2 or parts[0] != stem:
                    fail(f"{archive}: member outside the top directory "
                         f"{raw!r}", 1)
                name = parts[1]
                if name in files:
                    fail(f"{archive}: duplicate member {name!r}", 1)
                if name not in expected_files:
                    fail(f"{archive}: unexpected member {name!r}", 1)
                if member.size > MAX_MEMBER_BYTES:
                    fail(f"{archive}: member {name!r} exceeds "
                         f"{MAX_MEMBER_BYTES} bytes", 1)
                total += member.size
                if total > MAX_TOTAL_BYTES:
                    fail(f"{archive}: members exceed {MAX_TOTAL_BYTES} bytes", 1)
                files[name] = member
            if directories != [stem]:
                fail(f"{archive}: expected one top-level directory {stem!r}, "
                     f"got {directories!r}", 1)
            missing = sorted(expected_files - set(files))
            if missing:
                fail(f"{archive}: missing member(s) {missing}", 1)
            digests = {}
            contents = {}
            for name, member in files.items():
                handle = tar.extractfile(member)
                if handle is None:
                    fail(f"{archive}: cannot read member {name!r}", 1)
                content = handle.read()
                if len(content) != member.size:
                    fail(f"{archive}: short read for member {name!r}", 1)
                digests[name] = sha256_bytes(content)
                contents[name] = content
    except tarfile.TarError as exc:
        fail(f"{archive}: unreadable archive ({exc})", 1)
    inner = parse_sums(contents["SHA256SUMS"].decode("utf-8", "replace"),
                       f"{archive} inner SHA256SUMS")
    expected_inner = expected_files - {"SHA256SUMS"}
    if set(inner) != expected_inner:
        fail(f"{archive}: inner SHA256SUMS does not list exactly the archive "
             f"members", 1)
    for name in expected_inner:
        if inner[name] != digests[name]:
            fail(f"{archive}: inner SHA256SUMS digest mismatch for {name!r}", 1)
    if release and any(line.strip() == "dirty=true"
                       for line in contents["SOURCE.txt"].decode(
                           "utf-8", "replace").splitlines()):
        fail(f"{archive}: release archive contains dirty=true in SOURCE.txt", 1)


def verify_outer_sums(out, archives, release):
    sums = parse_sums((out / "SHA256SUMS").read_text(encoding="utf-8"),
                      "SHA256SUMS")
    expected = set(archives)
    if release:
        expected.add("install.sh")
    if set(sums) != expected:
        fail("SHA256SUMS does not list exactly the expected assets", 1)
    for name in expected:
        if sha256_file(out / name) != sums[name]:
            fail(f"SHA256SUMS digest mismatch for {name!r}", 1)


def command_verify(args):
    out = Path(args.out).resolve()
    if not out.is_dir():
        fail(f"not a directory: {out}")
    entries = sorted(out.iterdir(), key=lambda item: item.name)
    for entry in entries:
        if entry.is_symlink():
            fail(f"symlink in output directory: {entry.name}", 1)
        if not entry.is_file():
            fail(f"not a regular file: {entry.name}", 1)
        if entry.stat().st_size == 0:
            fail(f"zero-byte asset: {entry.name}", 1)
    names = {entry.name for entry in entries}
    if args.assets == "release":
        expected = set(KNOWN_ARCHIVES) | {"install.sh", "SHA256SUMS"}
        if names != expected:
            fail(f"release assets mismatch (missing "
                 f"{sorted(expected - names)}, extra "
                 f"{sorted(names - expected)})", 1)
        archives = list(KNOWN_ARCHIVES)
    else:
        allowed = set(KNOWN_ARCHIVES) | {"SHA256SUMS"}
        unexpected = sorted(names - allowed)
        if unexpected:
            fail(f"unexpected asset(s) {unexpected}", 1)
        if "SHA256SUMS" not in names:
            fail("missing SHA256SUMS", 1)
        archives = [name for name in KNOWN_ARCHIVES if name in names]
        if not archives:
            fail("no known archive in output directory", 1)
    for archive in archives:
        verify_archive(out / archive, archive, args.assets == "release")
    verify_outer_sums(out, archives, args.assets == "release")
    print("verify: " + " ".join(sorted(names)))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)

    package = subparsers.add_parser(
        "package", help="stage and write one deterministic archive")
    package.add_argument("--source", required=True)
    package.add_argument("--build", required=True)
    package.add_argument("--platform", required=True, choices=tuple(CORE_NAMES))
    package.add_argument("--out", required=True)
    package.add_argument("--glibc-max", default="2.35")
    package.set_defaults(handler=command_package)

    verify = subparsers.add_parser(
        "verify", help="enforce the archive allowlist and both checksum layers")
    verify.add_argument("--out", required=True)
    verify.add_argument("--assets", choices=("package", "release"),
                        default="package")
    verify.set_defaults(handler=command_verify)

    args = parser.parse_args(argv)
    args.handler(args)


if __name__ == "__main__":
    main()
