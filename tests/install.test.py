"""Prove install.sh against a fixture release served over file://."""
import hashlib
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(sys.argv[1]).resolve()
install_sh = root / "install.sh"
readme = root / "README.md"

INSTALL_LINE = (
    "curl -fsSL "
    "https://github.com/szTheory/geosatchel/releases/latest/download/install.sh | sh")
RELEASES_LITERAL = "releases/latest/download/install.sh"
TAG = "v0.0.0-test"

HOSTS = {
    ("Linux", "x86_64"): (
        "geosatchel-libretro-linux-x86_64.tar.gz",
        "geosatchel_libretro.so"),
    ("Darwin", "arm64"): (
        "geosatchel-libretro-macos-arm64.tar.gz",
        "geosatchel_libretro.dylib"),
}


def test_readme_and_script():
    text = readme.read_text(encoding="utf-8")
    assert INSTALL_LINE in text, (
        f"README.md must carry the exact install line: {INSTALL_LINE}")
    assert RELEASES_LITERAL in text, (
        "README.md must reference releases/latest/download/install.sh")
    script = install_sh.read_text(encoding="utf-8")
    assert "set -eu" in script, "install.sh must start with set -eu"
    assert "sudo" not in script, "install.sh must never require sudo"
    assert not re.search(r"curl[^\n|]*\|\s*(?:/bin/)?sh\b", script), (
        "install.sh must not pipe curl into sh")
    assert "supported: Linux x86_64 and macOS arm64" in script, (
        "install.sh must name the supported platform pairs")


def build_release(fixture, asset, core):
    """A fixture release directory holding the host archive and its SHA256SUMS."""
    release = fixture / "download" / TAG
    release.mkdir(parents=True)
    stem = asset[:-len(".tar.gz")]
    stage = fixture / "stage" / stem
    stage.mkdir(parents=True)
    (stage / core).write_bytes(b"fake geosatchel core\n")
    (stage / "geosatchel_libretro.info").write_text(
        'display_name = "Fake"\n', encoding="utf-8")
    archive = release / asset
    subprocess.run(
        ["tar", "-czf", str(archive), "-C", str(stage.parent), stem],
        check=True)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    (release / "SHA256SUMS").write_text(
        f"{digest}  {asset}\n", encoding="utf-8")
    return release


def run_install(fixture, dest):
    env = dict(os.environ)
    env["GS_BASE_URL"] = fixture.as_uri()
    env["GS_INSTALL_DIR"] = str(dest)
    return subprocess.run(
        ["sh", str(install_sh), "--version", TAG],
        env=env, capture_output=True, text=True)


def test_installs_fixture(fixture, release, asset, core):
    dest = fixture / "install"
    done = run_install(fixture, dest)
    assert done.returncode == 0, (
        f"fixture install: rc={done.returncode} stderr={done.stderr!r}")
    assert (dest / core).is_file(), f"installer did not place {core}"
    assert (dest / "geosatchel_libretro.info").is_file(), (
        "installer did not place geosatchel_libretro.info")
    assert TAG in done.stdout, (
        f"installer must print the resolved tag: {done.stdout!r}")


def test_digest_mismatch(fixture, release, asset, core):
    with (release / asset).open("ab") as handle:
        handle.write(b"\x00")
    dest = fixture / "tampered"
    done = run_install(fixture, dest)
    assert done.returncode != 0, "a flipped archive byte must fail the install"
    assert "digest mismatch" in done.stderr, (
        f"tampered archive stderr = {done.stderr!r}")
    assert not (dest / core).exists(), (
        "a tampered archive must not install a core")


def test_missing_checksum_line(fixture, release, asset):
    (release / "SHA256SUMS").write_text(
        f"{'0' * 64}  geosatchel-libretro-windows-x86_64.tar.gz\n",
        encoding="utf-8")
    dest = fixture / "missing"
    done = run_install(fixture, dest)
    assert done.returncode != 0, "a missing SHA256SUMS line must fail the install"
    assert "SHA256SUMS has no entry" in done.stderr, (
        f"missing checksum line stderr = {done.stderr!r}")


def test_invoked():
    """The installer proof must run where the gate is enforced."""
    pattern = re.compile(
        r"^\s*run:\s*python3 -I tests/install\.test\.py\b", re.MULTILINE)
    for name in ("build.yml", "ci.yml"):
        text = (root / ".github" / "workflows" / name).read_text(
            encoding="utf-8")
        assert pattern.search(text), f"{name} must run tests/install.test.py"
    cmake = (root / "CMakeLists.txt").read_text(encoding="utf-8")
    assert "add_test(NAME install" in cmake, (
        "CMakeLists.txt must register the install test")


def main():
    test_readme_and_script()
    os_name = platform.system()
    arch = platform.machine()
    if (os_name, arch) in HOSTS:
        asset, core = HOSTS[(os_name, arch)]
        fixture = Path(tempfile.mkdtemp(prefix="geosatchel-install-"))
        try:
            release = build_release(fixture, asset, core)
            test_installs_fixture(fixture, release, asset, core)
            test_digest_mismatch(fixture, release, asset, core)
            test_missing_checksum_line(fixture, release, asset)
        finally:
            shutil.rmtree(fixture, ignore_errors=True)
        message = ("install: fixture install, digest mismatch and missing "
                   "checksum line passed")
    else:
        message = (f"install: skipped execution cases on {os_name}/{arch} "
                   "(supported: Linux x86_64 and macOS arm64)")
    test_invoked()
    print(message)


if __name__ == "__main__":
    main()
