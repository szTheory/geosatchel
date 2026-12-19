"""Drive the corpus sweep end to end and check the audio rung separates fixtures."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

repo = Path(__file__).resolve().parents[1]
tools_path = repo / "tools" / "sweep.py"


def read_results(out):
    lines = (out / "results.tsv").read_text().splitlines()
    header = lines[0].split("\t")
    return header, [dict(zip(header, line.split("\t"))) for line in lines[1:]]


def main(probe, fixture_dir, boot_cart, lag3_cart):
    build = Path(probe).resolve().parents[2]
    with tempfile.TemporaryDirectory(prefix="geosatchel-sweep-test-") as root:
        root = Path(root)
        carts = root / "carts"
        carts.mkdir()
        for cart in (boot_cart, lag3_cart):
            shutil.copy(cart, carts / Path(cart).name)
        out = root / "out"
        done = subprocess.run(
            [sys.executable, "-I", str(tools_path), "--build", str(build),
             "--system", str(fixture_dir), "--carts", str(carts), "--out", str(out),
             "--calls", "1050", "--capture-every", "525", "--jobs", "1"],
            capture_output=True, text=True)
        assert done.returncode == 0, (
            f"sweep exited {done.returncode}\n{done.stdout}\n{done.stderr}")
        header, cases = read_results(out)

    for column in ("audio-rms", "audio-peak", "audio-rung"):
        assert column in header, f"results.tsv header lacks {column}: {header}"
    by_name = {case["cartridge"]: case for case in cases}

    boot = by_name["boot-witness.ngc"]
    assert int(boot["audio-peak"]) > 0, (
        f"boot-witness.ngc audio-peak={boot['audio-peak']}")
    assert boot["audio-rung"] != "silent", (
        f"boot-witness.ngc audio-rung={boot['audio-rung']}")
    assert boot["final-frame"] != "-", (
        f"boot-witness.ngc final-frame={boot['final-frame']}")

    lag3 = by_name["lag3-witness.ngc"]
    assert lag3["audio-rung"] == "silent", (
        f"lag3-witness.ngc audio-rung={lag3['audio-rung']}")


if __name__ == "__main__":
    main(*sys.argv[1:])
