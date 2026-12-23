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
POWER_OFF = "console did not power off; keeping the previous settings"


def run(harness, system, save, cart, *args):
    return subprocess.run(
        [harness, str(system), str(save), str(cart), *args],
        capture_output=True, text=True)


def count(stderr, marker):
    return sum(1 for line in stderr.splitlines() if marker in line)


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


def power_off_fail(harness, fixtures):
    # The boot firmware never enables the power switch NMI, so the 600-frame
    # power-off attempt times out and the seeded console must survive.
    base, system, save = make_root(fixtures, "geosatchel-boot.bios")
    try:
        seeded = bytes([0xAB]) * 32
        console = save / CONSOLE_NAME
        console.write_bytes(seeded)
        result = run(harness, system, save, fixtures / "boot-witness.ngc",
                     "power-off-fail")
        assert result.returncode == 0, result
        assert console.read_bytes() == seeded
        assert count(result.stderr, POWER_OFF) == 1, result.stderr
        assert not (save / (CONSOLE_NAME + ".bak")).exists()
    finally:
        shutil.rmtree(base, ignore_errors=True)


def guest_fault(harness, fixtures):
    # The guest faults on its first instruction during the power-off attempt;
    # the seeded console must survive and the marker must be logged once.
    base, system, save = make_root(fixtures, "console-witness.bios")
    try:
        seeded = bytes([0xAB]) * 32
        console = save / CONSOLE_NAME
        console.write_bytes(seeded)
        result = run(harness, system, save, fixtures / "console-witness.ngc", "fault")
        assert result.returncode == 0, result
        assert console.read_bytes() == seeded
        assert count(result.stderr, POWER_OFF) == 1, result.stderr
        assert not (save / (CONSOLE_NAME + ".bak")).exists()
    finally:
        shutil.rmtree(base, ignore_errors=True)


def main():
    harness, fixture_dir = sys.argv[1:]
    fixtures = Path(fixture_dir)
    journey(harness, fixtures)
    power_off_fail(harness, fixtures)
    guest_fault(harness, fixtures)
    print("console-journey: load, play, restore, absent-file and two safe power-off failures passed")


if __name__ == "__main__":
    main()
