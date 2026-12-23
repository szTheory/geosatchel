"""Prove the console file journey through fresh libretro adapter processes.

Each case gets its own temporary system and save directory. The harness runs
one load and one unload per process, so every console file on disk was written
by a real adapter unload and read by the next process.
"""
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

CONSOLE_NAME = "geosatchel-console.gsc"
SIGNATURE = b"GSCF\x01\x00\x00\x00"
STATE_BYTES = 16739
FILE_BYTES = 72 + STATE_BYTES


def run(harness, system, save, cart, *args):
    return subprocess.run(
        [harness, str(system), str(save), str(cart), *args],
        capture_output=True, text=True)


def make_root(fixtures, firmware):
    base = Path(tempfile.mkdtemp(prefix="geosatchel-console-"))
    system = base / "system"
    save = base / "save"
    system.mkdir()
    save.mkdir()
    shutil.copyfile(fixtures / firmware, system / "geosatchel-boot.bios")
    return base, system, save


def journey(harness, fixtures):
    cart = fixtures / "console-witness.ngc"
    base, system, save = make_root(fixtures, "console-witness.bios")
    try:
        console = save / CONSOLE_NAME
        # A fresh process runs setup and writes the console on unload.
        result = run(harness, system, save, cart, "witness", "2")
        assert result.returncode == 0, result
        assert console.exists(), result
        data = console.read_bytes()
        assert len(data) == FILE_BYTES
        assert data[:8] == SIGNATURE
        assert data[8:40] == hashlib.sha256(
            (fixtures / "console-witness.bios").read_bytes()).digest()
        assert data[40:72] == hashlib.sha256(data[72:]).digest()
        # A second process restores it and skips setup.
        result = run(harness, system, save, cart, "witness", "1")
        assert result.returncode == 0, result
        # Without the file setup runs again, and its unload writes a fresh one.
        console.unlink()
        result = run(harness, system, save, cart, "witness", "2")
        assert result.returncode == 0, result
        # Delete again: a stale file would let this run restore instead of
        # running setup, so the file must be absent right before the run.
        console.unlink()
        assert not console.exists()
        result = run(harness, system, save, cart, "witness", "1")
        assert result.returncode != 0, result
        assert "witness=2 expected=1" in result.stderr, result.stderr
    finally:
        shutil.rmtree(base, ignore_errors=True)


def main():
    harness, fixture_dir = sys.argv[1:]
    fixtures = Path(fixture_dir)
    journey(harness, fixtures)
    print("console-journey: load, play, restore and the absent-file negative passed")


if __name__ == "__main__":
    main()
