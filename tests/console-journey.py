"""Prove the console file journey through fresh libretro adapter processes.

Each case gets its own temporary system and save directory. The harness runs
one load and one unload per process, so every console file on disk was written
by a real adapter unload and read by the next process.
"""
import hashlib
import os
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
REFUSED = "saved console refused; starting from setup"
RESTORE_REFUSED = "saved console refused (status"
BACKUP_FAILED = "console settings backup failed; keeping the previous settings"


def run(harness, system, save, cart, *args, auto_power=None):
    env = None
    if auto_power is not None:
        env = {**os.environ, "GEOSATCHEL_AUTO_POWER": auto_power}
    return subprocess.run(
        [harness, str(system), str(save), str(cart), *args],
        capture_output=True, text=True, env=env)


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


def power_on_pending(harness, fixtures):
    # The Phase 43 reproduction with its assertions inverted. A fresh launch with
    # auto_power enabled leaves the power-on request pending; a busy-spinning
    # cart never consumes it, so before the fix the power-off NMI re-armed and
    # the console was never stored. gs_power_off now cancels the request, so a
    # clean quit powers off and writes the file. The fix and this proof share
    # one commit.
    base, system, save = make_root(fixtures, "console-witness.bios")
    try:
        result = run(harness, system, save, fixtures / "console-witness.ngc",
                     "witness", "2", auto_power="enabled")
        assert result.returncode == 0, result
        assert count(result.stderr, POWER_OFF) == 0, result.stderr
        assert count(result.stderr, REFUSED) == 0, result.stderr
        assert (save / CONSOLE_NAME).exists()
    finally:
        shutil.rmtree(base, ignore_errors=True)


def foreign(harness, fixtures):
    # A file written by other firmware is refused and never re-keyed, even
    # though a clean quit would otherwise store whatever firmware is loaded.
    cart = fixtures / "console-witness.ngc"
    base, system, save = make_root(fixtures, "console-witness.bios")
    try:
        console = save / CONSOLE_NAME
        backup = save / (CONSOLE_NAME + ".bak")
        result = run(harness, system, save, cart, "witness", "2")
        assert result.returncode == 0, result
        original = console.read_bytes()
        assert len(original) == FILE_BYTES
        # The same witness firmware with one unreferenced byte changed: the
        # digest differs but the behavior does not, so this is foreign, not
        # damage.
        shutil.copyfile(fixtures / "console-foreign.bios",
                        system / "geosatchel-boot.bios")
        result = run(harness, system, save, cart, "witness", "2",
                     auto_power="disabled")
        assert result.returncode == 0, result
        assert console.read_bytes() == original
        assert count(result.stderr, REFUSED) == 1, result.stderr
        assert count(result.stderr, POWER_OFF) == 0, result.stderr
        assert not backup.exists()
    finally:
        shutil.rmtree(base, ignore_errors=True)


def damaged(harness, fixtures):
    # A damaged console is preserved byte-for-byte in .bak before the new file
    # replaces it, and the first backup wins on a later failure.
    cart = fixtures / "console-witness.ngc"
    base, system, save = make_root(fixtures, "console-witness.bios")
    try:
        console = save / CONSOLE_NAME
        backup = save / (CONSOLE_NAME + ".bak")
        result = run(harness, system, save, cart, "witness", "2")
        assert result.returncode == 0, result
        original = console.read_bytes()
        assert len(original) == FILE_BYTES
        # Flip a state-digest byte: the signature and firmware digest still
        # match, so this is damage rather than a foreign file.
        damaged_bytes = bytearray(original)
        damaged_bytes[71] ^= 1
        console.write_bytes(damaged_bytes)
        result = run(harness, system, save, cart, "witness", "2",
                     auto_power="disabled")
        assert result.returncode == 0, result
        assert count(result.stderr, POWER_OFF) == 0, result.stderr
        assert backup.read_bytes() == bytes(damaged_bytes)
        replaced = console.read_bytes()
        assert len(replaced) == FILE_BYTES
        assert replaced != bytes(damaged_bytes)
        assert replaced[:8] == SIGNATURE
        assert replaced[40:72] == hashlib.sha256(replaced[72:]).digest()
        # The replacement is loadable, so a resumed launch skips setup.
        result = run(harness, system, save, cart, "witness", "1")
        assert result.returncode == 0, result
        # Re-damage at a different offset: the first backup still wins.
        redamaged = bytearray(replaced)
        redamaged[40] ^= 1
        console.write_bytes(redamaged)
        result = run(harness, system, save, cart, "witness", "2",
                     auto_power="disabled")
        assert result.returncode == 0, result
        assert backup.read_bytes() == bytes(damaged_bytes)
    finally:
        shutil.rmtree(base, ignore_errors=True)


def restore_refused(harness, fixtures):
    # A file the loader accepts as READ but gs_console_restore rejects must be
    # preserved in .bak before the new console replaces it, never overwritten
    # with no backup. Flip only the state version byte (file offset 72 + 4) and
    # re-sign the state digest so the load still passes; the restore then
    # rejects the state, which the adapter must treat as damage.
    cart = fixtures / "console-witness.ngc"
    base, system, save = make_root(fixtures, "console-witness.bios")
    try:
        console = save / CONSOLE_NAME
        backup = save / (CONSOLE_NAME + ".bak")
        result = run(harness, system, save, cart, "witness", "2")
        assert result.returncode == 0, result
        original = console.read_bytes()
        assert len(original) == FILE_BYTES
        tampered = bytearray(original)
        tampered[72 + 4] ^= 0xFF
        tampered[40:72] = hashlib.sha256(bytes(tampered[72:])).digest()
        console.write_bytes(tampered)
        result = run(harness, system, save, cart, "witness", "2",
                     auto_power="disabled")
        assert result.returncode == 0, result
        assert count(result.stderr, RESTORE_REFUSED) == 1, result.stderr
        assert count(result.stderr, POWER_OFF) == 0, result.stderr
        assert backup.read_bytes() == bytes(tampered)
        replaced = console.read_bytes()
        assert replaced != bytes(tampered)
        assert len(replaced) == FILE_BYTES
        assert replaced[:8] == SIGNATURE
        assert replaced[40:72] == hashlib.sha256(replaced[72:]).digest()
        # The replacement is loadable, so a resumed launch skips setup.
        result = run(harness, system, save, cart, "witness", "1")
        assert result.returncode == 0, result
    finally:
        shutil.rmtree(base, ignore_errors=True)


def backup_failure(harness, fixtures):
    # When the backup cannot be written the store is refused and the previous
    # file stays byte-identical, with exactly one marker line.
    cart = fixtures / "console-witness.ngc"
    base, system, save = make_root(fixtures, "console-witness.bios")
    try:
        console = save / CONSOLE_NAME
        firmware_digest = hashlib.sha256(
            (fixtures / "console-witness.bios").read_bytes()).digest()
        damaged_bytes = bytearray(FILE_BYTES)
        damaged_bytes[:8] = SIGNATURE
        damaged_bytes[8:40] = firmware_digest
        # The state digest stays zero, so it cannot match the all-zero state.
        console.write_bytes(damaged_bytes)
        mode = save.stat().st_mode
        try:
            save.chmod(0o555)
            result = run(harness, system, save, cart, "witness", "2",
                         auto_power="disabled")
            assert result.returncode == 0, result
            assert console.read_bytes() == bytes(damaged_bytes)
            assert count(result.stderr, BACKUP_FAILED) == 1, result.stderr
            assert not (save / (CONSOLE_NAME + ".bak")).exists()
        finally:
            save.chmod(mode & 0o7777)
    finally:
        shutil.rmtree(base, ignore_errors=True)


def reset_fresh(harness, fixtures):
    # A fresh session keeps the value written before retro_reset through the
    # reset and the next frame; the adapter exits nonzero otherwise.
    base, system, save = make_root(fixtures, "console-witness.bios")
    try:
        result = run(harness, system, save, fixtures / "console-witness.ngc",
                     "reset-fresh")
        assert result.returncode == 0, result
    finally:
        shutil.rmtree(base, ignore_errors=True)


def reset_resumed(harness, fixtures):
    # A restored session writes a new value after launch; the reset keeps that
    # value instead of reverting to the launch-time console.
    cart = fixtures / "console-witness.ngc"
    base, system, save = make_root(fixtures, "console-witness.bios")
    try:
        result = run(harness, system, save, cart, "play-a")
        assert result.returncode == 0, result
        result = run(harness, system, save, cart, "reset-resumed")
        assert result.returncode == 0, result
    finally:
        shutil.rmtree(base, ignore_errors=True)


def expect_reset_mutation(harness, fixtures):
    # The mutation restores the old reset path, so both reset proofs must fail:
    # the entry never re-runs (witness stays 2) and the backdrop is not the one
    # a preserving reset would show.
    cart = fixtures / "console-witness.ngc"
    base, system, save = make_root(fixtures, "console-witness.bios")
    try:
        result = run(harness, system, save, cart, "reset-fresh")
        assert result.returncode != 0, result
        assert "pixel=" in result.stderr, result.stderr
        assert "expected=110000" in result.stderr, result.stderr
        assert "expected-witness=1" in result.stderr, result.stderr
    finally:
        shutil.rmtree(base, ignore_errors=True)
    base, system, save = make_root(fixtures, "console-witness.bios")
    try:
        result = run(harness, system, save, cart, "play-a")
        assert result.returncode == 0, result
        result = run(harness, system, save, cart, "reset-resumed")
        assert result.returncode != 0, result
        assert "pixel=" in result.stderr, result.stderr
        assert "expected=bb5500" in result.stderr, result.stderr
    finally:
        shutil.rmtree(base, ignore_errors=True)
    print("console-journey: reset mutation rejected")


def expect_power_on_mutation(harness, fixtures):
    # The mutation keeps the pending power-on request, so the same run must
    # reproduce the pre-fix defect: exactly one power-off line and no console
    # file. If the fixed behaviour appears here the mutation asserts nothing.
    base, system, save = make_root(fixtures, "console-witness.bios")
    try:
        result = run(harness, system, save, fixtures / "console-witness.ngc",
                     "witness", "2", auto_power="enabled")
        assert result.returncode == 0, result
        assert count(result.stderr, POWER_OFF) == 1, result.stderr
        assert not (save / CONSOLE_NAME).exists()
    finally:
        shutil.rmtree(base, ignore_errors=True)
    print("console-journey: pending power-on mutation rejected")


def main():
    args = sys.argv[1:]
    expect_mutation = "--expect-reset-mutation" in args
    args = [arg for arg in args if arg != "--expect-reset-mutation"]
    expect_power_mutation = "--expect-power-on-mutation" in args
    args = [arg for arg in args if arg != "--expect-power-on-mutation"]
    harness, fixture_dir = args
    fixtures = Path(fixture_dir)
    if expect_mutation:
        expect_reset_mutation(harness, fixtures)
        return
    if expect_power_mutation:
        expect_power_on_mutation(harness, fixtures)
        return
    journey(harness, fixtures)
    power_off_fail(harness, fixtures)
    guest_fault(harness, fixtures)
    power_on_pending(harness, fixtures)
    foreign(harness, fixtures)
    damaged(harness, fixtures)
    restore_refused(harness, fixtures)
    backup_failure(harness, fixtures)
    reset_fresh(harness, fixtures)
    reset_resumed(harness, fixtures)
    print("console-journey: load, play, restore, safe power-off failures, "
          "foreign refusal, damaged backup, refused-restore backup, "
          "failed-backup refusal and reset preservation passed")


if __name__ == "__main__":
    main()
