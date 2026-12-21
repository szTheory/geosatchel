"""Prove install.sh --check, --rollback and every refusal path.

Every case runs with a fake $HOME, a fixture release served over file:// and a
GS_LATEST_TAG seam, so nothing under the real home directory is read or
written. The INST-06 sentinels prove the installer never touches saves, states
or ROMs.
"""
import hashlib
import io
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

root = Path(sys.argv[1]).resolve()
install_sh = root / "install.sh"

OLD = "v0.0.0-test"
NEW = "v0.0.1-test"
COMMIT = "0123456789abcdef0123456789abcdef01234567"
INFO = "geosatchel_libretro.info"
BIOS = "geosatchel-boot.bios"

HOSTS = {
    ("Linux", "x86_64"): (
        "geosatchel-libretro-linux-x86_64.tar.gz",
        "geosatchel_libretro.so"),
    ("Darwin", "arm64"): (
        "geosatchel-libretro-macos-arm64.tar.gz",
        "geosatchel_libretro.dylib"),
}


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def default_dest(home):
    return Path(home) / ".local" / "share" / "geosatchel"


def new_home(fixture, name):
    home = fixture / "homes" / name
    home.mkdir(parents=True)
    return home


def snapshot(directory):
    """Relative path -> kind and digest/link target for everything under it."""
    found = {}
    base = Path(directory)
    for path in sorted(base.rglob("*")):
        relative = path.relative_to(base).as_posix()
        if path.is_symlink():
            found[relative] = ("link", os.readlink(path))
        elif path.is_dir():
            found[relative] = ("dir", "")
        else:
            found[relative] = ("file", sha256(path))
    return found


def make_sentinels(home):
    """Files outside the install directory that must never change."""
    found = {}
    for kind, name in (("saves", "save.sav"),
                       ("states", "state.state"),
                       ("roms", "rom.ngc")):
        directory = Path(home) / kind
        directory.mkdir(parents=True, exist_ok=True)
        path = directory / name
        path.write_bytes(f"sentinel {kind}\n".encode())
        found[path] = sha256(path)
    return found


def assert_sentinels(sentinels):
    for path, digest in sentinels.items():
        assert path.is_file(), f"the installer removed {path}"
        assert sha256(path) == digest, f"the installer changed {path}"


def build_release(fixture, tag, version, asset, core,
                  source_extra=(), inner_omit=None, inner_bad=None):
    """A fixture release directory holding the host archive and its SHA256SUMS."""
    release = fixture / "download" / tag
    release.mkdir(parents=True)
    stem = asset[:-len(".tar.gz")]
    stage = fixture / "stage" / tag / stem
    stage.mkdir(parents=True)
    seed = f"{tag} {version}"
    (stage / core).write_bytes(f"fake geosatchel core {seed}\n".encode())
    (stage / INFO).write_text(
        f'display_name = "Fake {seed}"\n', encoding="utf-8")
    (stage / BIOS).write_bytes(f"fake boot firmware {seed}\n".encode())
    source = [
        f"version={version}",
        f"source_commit={COMMIT}",
        "platform=linux-x86_64",
        "source=https://example.com/geosatchel",
        *source_extra,
    ]
    (stage / "SOURCE.txt").write_text(
        "\n".join(source) + "\n", encoding="utf-8")
    lines = []
    for name in (core, INFO, BIOS, "SOURCE.txt"):
        if name == inner_omit:
            continue
        value = sha256(stage / name)
        if name == inner_bad:
            value = "0" * 64
        lines.append(f"{value}  {name}")
    (stage / "SHA256SUMS").write_text(
        "\n".join(lines) + "\n", encoding="utf-8")
    archive = release / asset
    subprocess.run(
        ["tar", "-czf", str(archive), "-C", str(stage.parent), stem],
        check=True)
    (release / "SHA256SUMS").write_text(
        f"{sha256(archive)}  {asset}\n", encoding="utf-8")
    return release


def build_escape_release(fixture, asset, core):
    """An archive that carries a ../escape member after a valid layout."""
    tag = "v0.0.2-test"
    release = fixture / "download" / tag
    release.mkdir(parents=True)
    stem = asset[:-len(".tar.gz")]
    archive = release / asset
    members = [
        (core, b"fake core\n"),
        (INFO, b'display_name = "Fake"\n'),
        (BIOS, b"fake boot firmware\n"),
        ("SOURCE.txt", f"version=0.0.2\nsource_commit={COMMIT}\n".encode()),
        ("SHA256SUMS", b""),
        ("../escape", b"escape"),
    ]
    with tarfile.open(archive, "w:gz") as handle:
        directory = tarfile.TarInfo(stem)
        directory.type = tarfile.DIRTYPE
        directory.mode = 0o755
        handle.addfile(directory)
        for name, data in members:
            info = tarfile.TarInfo(f"{stem}/{name}" if name != "../escape"
                                   else name)
            info.size = len(data)
            handle.addfile(info, io.BytesIO(data))
    (release / "SHA256SUMS").write_text(
        f"{sha256(archive)}  {asset}\n", encoding="utf-8")
    return release


def run(fixture, args, home, dest=None, extra=None, base=None):
    env = dict(os.environ)
    env["HOME"] = str(home)
    env["GS_BASE_URL"] = (Path(base) if base else fixture).as_uri()
    env["GS_INSTALL_DIR"] = str(dest if dest is not None else default_dest(home))
    env.pop("GS_LATEST_TAG", None)
    env.update(extra or {})
    return subprocess.run(
        ["sh", str(install_sh), *args], env=env, capture_output=True, text=True)


def install(fixture, home, tag, dest=None, extra=None):
    done = run(fixture, ["--version", tag], home, dest=dest, extra=extra)
    assert done.returncode == 0, (
        f"install {tag}: rc={done.returncode} stderr={done.stderr!r}")
    return done


def check(fixture, home, sentinels, extra=None, base=None, dest=None):
    """Run --check and prove the install directory and home did not change."""
    before = snapshot(home)
    done = run(fixture, ["--check"], home, dest=dest, extra=extra, base=base)
    assert done.returncode == 0, (
        f"--check: rc={done.returncode} stderr={done.stderr!r}")
    assert snapshot(home) == before, "--check must not write anything"
    assert_sentinels(sentinels)
    return done.stdout.strip()


def test_check_states(fixture, asset, core):
    home = new_home(fixture, "check-states")
    sentinels = make_sentinels(home)
    install(fixture, home, OLD)
    assert_sentinels(sentinels)

    line = check(fixture, home, sentinels, extra={"GS_LATEST_TAG": OLD})
    assert line == f"geosatchel: up to date ({OLD})", line

    line = check(fixture, home, sentinels, extra={"GS_LATEST_TAG": NEW})
    assert line == f"geosatchel: update available ({OLD} -> {NEW})", line

    line = check(fixture, home, sentinels,
                 extra={"GS_LATEST_TAG": "v9.9.9"})
    assert line == f"geosatchel: update available ({OLD} -> v9.9.9)", line

    line = check(fixture, home, sentinels, base=fixture / "missing")
    assert line == "geosatchel: unknown (could not resolve releases/latest)", line

    home = new_home(fixture, "check-newer")
    sentinels = make_sentinels(home)
    install(fixture, home, NEW)
    line = check(fixture, home, sentinels, extra={"GS_LATEST_TAG": OLD})
    assert line == (
        f"geosatchel: unknown (installed {NEW} is newer than "
        f"releases/latest {OLD})"), line

    home = new_home(fixture, "check-none")
    sentinels = make_sentinels(home)
    line = check(fixture, home, sentinels, extra={"GS_LATEST_TAG": OLD})
    expected = f"geosatchel: unknown (no receipt at {default_dest(home)}/receipt.json)"
    assert line == expected, line

    home = new_home(fixture, "check-truncated")
    sentinels = make_sentinels(home)
    install(fixture, home, OLD)
    (default_dest(home) / "receipt.json").write_text(
        '{"schema": "geosatchel-install-receipt/v1"', encoding="utf-8")
    line = check(fixture, home, sentinels, extra={"GS_LATEST_TAG": OLD})
    assert line == "geosatchel: unknown (receipt is unreadable)", line

    home = new_home(fixture, "check-flipped")
    sentinels = make_sentinels(home)
    install(fixture, home, OLD)
    with (default_dest(home) / core).open("ab") as handle:
        handle.write(b"\x00")
    line = check(fixture, home, sentinels, extra={"GS_LATEST_TAG": OLD})
    assert line == (
        "geosatchel: unknown (installed files do not match the receipt)"), line


def test_refusals(fixture, asset, core):
    home = new_home(fixture, "refuse-scope")
    sentinels = make_sentinels(home)
    outside = Path("/usr/local/geosatchel")
    done = run(fixture, ["--version", OLD], home, dest=outside)
    assert done.returncode != 0, "a non-user scope must be refused"
    assert f"install.sh: refusing a non-user scope: {outside} " \
           "(must be under $HOME)" in done.stderr, done.stderr
    assert not (home / ".local").exists(), (
        "a non-user scope refusal must create nothing under HOME")
    assert_sentinels(sentinels)

    home = new_home(fixture, "refuse-symlink")
    sentinels = make_sentinels(home)
    elsewhere = home / "elsewhere"
    elsewhere.mkdir()
    linked = home / "linked"
    linked.symlink_to(elsewhere, target_is_directory=True)
    done = run(fixture, ["--version", OLD], home, dest=linked)
    assert done.returncode != 0, "a symlinked destination must be refused"
    assert f"install.sh: destination is a symbolic link: {linked}" in done.stderr, (
        done.stderr)
    assert not any(elsewhere.iterdir()), (
        "a symlinked destination refusal must write nothing")
    assert_sentinels(sentinels)

    home = new_home(fixture, "refuse-platform")
    sentinels = make_sentinels(home)
    bin_dir = fixture / "fakebin"
    bin_dir.mkdir(exist_ok=True)
    uname = bin_dir / "uname"
    uname.write_text(
        '#!/bin/sh\n'
        'case "$1" in\n'
        '  -s) echo FreeBSD ;;\n'
        '  -m) echo x86_64 ;;\n'
        '  *) echo FreeBSD ;;\n'
        'esac\n', encoding="utf-8")
    uname.chmod(0o755)
    path = str(bin_dir) + os.pathsep + os.environ["PATH"]
    done = run(fixture, ["--version", OLD], home, extra={"PATH": path})
    assert done.returncode == 2, (
        f"an unsupported platform must exit 2: rc={done.returncode}")
    assert "unsupported platform: FreeBSD/x86_64" in done.stderr, done.stderr
    assert not default_dest(home).exists(), (
        "an unsupported platform refusal must install nothing")
    assert_sentinels(sentinels)

    home = new_home(fixture, "refuse-corrupt-receipt")
    sentinels = make_sentinels(home)
    install(fixture, home, OLD)
    receipt = default_dest(home) / "receipt.json"
    receipt.write_text("{ not json\n", encoding="utf-8")
    before = snapshot(home)
    done = run(fixture, ["--version", OLD], home)
    assert done.returncode != 0, "a corrupt receipt must refuse the install"
    assert f"install.sh: install receipt is corrupt: {receipt}" in done.stderr, (
        done.stderr)
    assert snapshot(home) == before, (
        "a corrupt receipt refusal must change nothing")
    assert_sentinels(sentinels)

    home = new_home(fixture, "refuse-escape")
    sentinels = make_sentinels(home)
    build_escape_release(fixture, asset, core)
    done = run(fixture, ["--version", "v0.0.2-test"], home)
    assert done.returncode != 0, "an unsafe archive member must be refused"
    assert "install.sh: archive member is not allowed: ../escape" in done.stderr, (
        done.stderr)
    assert not default_dest(home).exists(), (
        "an unsafe member refusal must install nothing")
    assert_sentinels(sentinels)

    home = new_home(fixture, "refuse-dirty-source")
    sentinels = make_sentinels(home)
    build_release(fixture, "v0.0.3-test", "0.0.3", asset, core,
                  source_extra=("dirty=true",))
    done = run(fixture, ["--version", "v0.0.3-test"], home)
    assert done.returncode != 0, "a dirty SOURCE.txt must be refused"
    assert "install.sh: SOURCE.txt is missing, incomplete or dirty" in done.stderr, (
        done.stderr)
    assert not default_dest(home).exists()
    assert_sentinels(sentinels)

    home = new_home(fixture, "refuse-inner-missing")
    sentinels = make_sentinels(home)
    build_release(fixture, "v0.0.4-test", "0.0.4", asset, core,
                  inner_omit=core)
    done = run(fixture, ["--version", "v0.0.4-test"], home)
    assert done.returncode != 0, "a missing inner checksum line must be refused"
    assert f"install.sh: inner SHA256SUMS has no entry for {core}" in done.stderr, (
        done.stderr)
    assert not default_dest(home).exists()
    assert_sentinels(sentinels)

    home = new_home(fixture, "refuse-inner-mismatch")
    sentinels = make_sentinels(home)
    build_release(fixture, "v0.0.5-test", "0.0.5", asset, core,
                  inner_bad=core)
    done = run(fixture, ["--version", "v0.0.5-test"], home)
    assert done.returncode != 0, "an inner digest mismatch must be refused"
    assert f"install.sh: inner digest mismatch for {core}" in done.stderr, (
        done.stderr)
    assert not default_dest(home).exists()
    assert_sentinels(sentinels)


def test_sentinels(fixture, asset, core):
    home = new_home(fixture, "sentinels")
    sentinels = make_sentinels(home)
    install(fixture, home, OLD)
    assert_sentinels(sentinels)
    check(fixture, home, sentinels, extra={"GS_LATEST_TAG": OLD})
    assert_sentinels(sentinels)


def test_rollback(fixture, asset, core):
    home = new_home(fixture, "rollback")
    sentinels = make_sentinels(home)
    dest = default_dest(home)
    install(fixture, home, OLD)
    older = {name: (dest / name).read_bytes()
             for name in (core, INFO, BIOS)}
    older_receipt = (dest / "receipt.json").read_bytes()
    older_data = json.loads(older_receipt)

    install(fixture, home, NEW)
    assert_sentinels(sentinels)
    assert (dest / "previous").is_dir(), "the second install must save previous/"
    for name in (core, INFO, BIOS):
        assert (dest / "previous" / name).read_bytes() == older[name], (
            f"previous/{name} must hold the older bytes")
    assert (dest / "receipt.previous.json").read_bytes() == older_receipt, (
        "receipt.previous.json must hold the older receipt")
    assert (dest / core).read_bytes() != older[core], (
        "the newer install must replace the core")
    assert json.loads((dest / "receipt.json").read_text())["tag"] == NEW

    done = run(fixture, ["--rollback"], home)
    assert done.returncode == 0, (
        f"--rollback: rc={done.returncode} stderr={done.stderr!r}")
    assert done.stdout.strip() == f"geosatchel: rolled back to {OLD}", (
        done.stdout)
    for name in (core, INFO, BIOS):
        assert (dest / name).read_bytes() == older[name], (
            f"--rollback must restore {name} byte-for-byte")
    assert (dest / "receipt.json").read_bytes() == older_receipt, (
        "--rollback must restore the previous receipt byte-for-byte")
    restored = json.loads((dest / "receipt.json").read_text())
    assert restored["tag"] == OLD
    assert restored["core_sha256"] == older_data["core_sha256"]
    assert restored["launcher_pin"] == older_data["launcher_pin"]
    assert not (dest / "previous").exists(), (
        "--rollback must remove previous/")
    assert not (dest / "receipt.previous.json").exists(), (
        "--rollback must remove receipt.previous.json")
    assert_sentinels(sentinels)

    before = snapshot(home)
    done = run(fixture, ["--rollback"], home)
    assert done.returncode != 0, "a second --rollback must refuse"
    assert f"install.sh: no previous receipt to roll back to: " \
           f"{dest}/receipt.previous.json" in done.stderr, done.stderr
    assert snapshot(home) == before, (
        "a refused --rollback must change nothing")
    assert_sentinels(sentinels)

    home = new_home(fixture, "rollback-none")
    sentinels = make_sentinels(home)
    dest = default_dest(home)
    install(fixture, home, OLD)
    before = snapshot(home)
    done = run(fixture, ["--rollback"], home)
    assert done.returncode != 0, "--rollback without a previous receipt must refuse"
    assert f"install.sh: no previous receipt to roll back to: " \
           f"{dest}/receipt.previous.json" in done.stderr, done.stderr
    assert snapshot(home) == before
    assert_sentinels(sentinels)

    home = new_home(fixture, "rollback-corrupt")
    sentinels = make_sentinels(home)
    dest = default_dest(home)
    install(fixture, home, OLD)
    install(fixture, home, NEW)
    previous = dest / "receipt.previous.json"
    previous.write_text("{ not json\n", encoding="utf-8")
    before = snapshot(home)
    done = run(fixture, ["--rollback"], home)
    assert done.returncode != 0, "a corrupt previous receipt must refuse"
    assert f"install.sh: previous receipt is corrupt: {previous}" in done.stderr, (
        done.stderr)
    assert snapshot(home) == before
    assert_sentinels(sentinels)

    home = new_home(fixture, "rollback-flipped")
    sentinels = make_sentinels(home)
    dest = default_dest(home)
    install(fixture, home, OLD)
    install(fixture, home, NEW)
    with (dest / "previous" / core).open("ab") as handle:
        handle.write(b"\x00")
    before = snapshot(home)
    done = run(fixture, ["--rollback"], home)
    assert done.returncode != 0, "a flipped previous file must refuse"
    assert "install.sh: installed files do not match the receipt" in done.stderr, (
        done.stderr)
    assert snapshot(home) == before
    assert_sentinels(sentinels)


def test_invoked():
    """The receipt proof must run where the gate is enforced."""
    pattern = re.compile(
        r"^\s*run:\s*python3 -I tests/install-receipt\.test\.py\b",
        re.MULTILINE)
    for name in ("build.yml", "ci.yml"):
        text = (root / ".github" / "workflows" / name).read_text(
            encoding="utf-8")
        assert pattern.search(text), (
            f"{name} must run tests/install-receipt.test.py")
    cmake = (root / "CMakeLists.txt").read_text(encoding="utf-8")
    assert "add_test(NAME install-receipt" in cmake, (
        "CMakeLists.txt must register the install-receipt test")


def main():
    os_name = platform.system()
    arch = platform.machine()
    if (os_name, arch) in HOSTS:
        asset, core = HOSTS[(os_name, arch)]
        fixture = Path(tempfile.mkdtemp(prefix="geosatchel-install-receipt-"))
        try:
            build_release(fixture, OLD, "0.0.0", asset, core)
            build_release(fixture, NEW, "0.0.1", asset, core)
            test_check_states(fixture, asset, core)
            test_refusals(fixture, asset, core)
            test_sentinels(fixture, asset, core)
            test_rollback(fixture, asset, core)
        finally:
            shutil.rmtree(fixture, ignore_errors=True)
        message = ("install-receipt: check states, every refusal path, "
                   "INST-06 sentinels and rollback passed")
    else:
        message = (f"install-receipt: skipped execution cases on {os_name}/{arch} "
                   "(supported: Linux x86_64 and macOS arm64)")
    test_invoked()
    print(message)


if __name__ == "__main__":
    main()
