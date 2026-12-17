"""Verify independently decoded flash records through fresh frontend processes."""
import hashlib
from pathlib import Path
import resource
import signal
import subprocess
import sys
import tempfile


def limit_file_size():
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (1024, 1024))


def main():
    harness, system, cart, geometry, flash_offset = sys.argv[1:]
    flash_offset = int(flash_offset, 0)
    original = Path(cart).read_bytes()
    content = hashlib.sha256(original).digest()
    with tempfile.TemporaryDirectory(prefix="geosatchel-save-test-") as root:
        backing = Path(root) / f"geosatchel-{content.hex()}.gsf"

        def run(button, expected, limit=None):
            subprocess.run([harness, system, root, cart, button, expected],
                           check=True, preexec_fn=limit)

        run("none", "black")
        assert not backing.exists()
        run("a", "secondary")
        assert not backing.exists()
        run("a", "settle")
        copy = backing.with_name(backing.name + ".before-state")
        assert copy.read_bytes()[:8] == backing.read_bytes()[:8]
        copy.unlink()
        backing.unlink()
        run("a", "red")
        good = backing.read_bytes()
        payload = good[72:]
        assert good[:8] == b"GSFL\x01\x01" + bytes((int(geometry), 0))
        assert good[8:40] == content
        assert good[40:72] == hashlib.sha256(payload).digest()
        expected = bytearray(original)
        expected[flash_offset] = 0xfe
        assert payload == expected
        run("none", "red")

        for offset in (4, 5, 6, 8, 40, len(good) - 1):
            bad = bytearray(good)
            bad[offset] ^= 1
            backing.write_bytes(bad)
            run("none", "reject")
            assert backing.read_bytes() == bad
        for bad in (good[:71], good[:-1], good + b"\0"):
            backing.write_bytes(bad)
            run("none", "reject")
            assert backing.read_bytes() == bad

        backing.write_bytes(good)
        run("b", "red", limit_file_size)
        assert backing.read_bytes() == good
        assert list(Path(root).iterdir()) == [backing]
        run("none", "red")
        run("b", "red")
        expected[flash_offset] = 0xfc
        assert backing.read_bytes()[72:] == expected
    assert hashlib.sha256(Path(cart).read_bytes()).digest() == content


if __name__ == "__main__":
    main()
