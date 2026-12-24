"""Prove the probe's structured cause and the lag6 6-to-4 response shift.

Two public fixtures stand in for the Deck diagnosis:
  * lag6-witness.ngc with the authored BIOS measures found0=[6], found2=[4];
  * a console file written by the witness firmware is refused when the probe
    runs the foreign BIOS, named as firmware-mismatch with a foreign refusal.

The all-null reproduction needs retail firmware and stays in the private run;
per 43-RESEARCH.md Pitfall 3 the authored witness cart completes setup and
responds even when its console file is refused, so this test asserts only the
structured cause and the refusal.
"""
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path


def clean_env(**extra):
    """The caller's GS_PROBE_* values never leak into a case."""
    env = {name: value for name, value in os.environ.items()
           if not name.startswith("GS_PROBE_")}
    env.update(extra)
    return env


def probe_run(probe, arguments, env):
    return subprocess.run([probe, *arguments], capture_output=True, text=True, env=env)


def parse_case(done):
    lines = [line for line in done.stdout.splitlines() if line.startswith("{")]
    assert lines, f"no JSON case in probe output:\n{done.stdout}\n{done.stderr}"
    return json.loads(lines[-1])


def lag6_shift(probe, fixtures, cart, boot):
    done = probe_run(probe, [
        "--firmware", str(boot), "--buttons", "a", "--start", "40",
        "--offsets", "1", "--hold", "12", "--ahead", "0,2", "--require-measured",
        str(fixtures), str(cart)], clean_env())
    assert done.returncode == 0, (
        f"lag6 probe exited {done.returncode}\n{done.stdout}\n{done.stderr}")
    case = parse_case(done)
    assert case["cause"] is None, case
    assert case["found0"]["a"] == [6], case
    assert case["found2"]["a"] == [4], case


def firmware_mismatch(probe, fixtures, witness_bios, foreign_bios, cart):
    with tempfile.TemporaryDirectory(prefix="geosatchel-probe-response-") as save:
        # A fresh run with the witness firmware writes a real console file.
        done = probe_run(probe, ["--firmware", str(witness_bios), str(fixtures), str(cart)],
                         clean_env(GS_PROBE_SAVE_DIRECTORY=save,
                                   GS_PROBE_VARIABLES="geosatchel_console_memory=enabled,"
                                                      "geosatchel_auto_power=disabled"))
        assert done.returncode == 0, (
            f"console write exited {done.returncode}\n{done.stdout}\n{done.stderr}")
        console = Path(save) / "geosatchel-console.gsc"
        assert console.is_file(), (
            f"the witness run did not write a console file:\n{done.stdout}\n{done.stderr}")
        # The foreign firmware mismatches the file's embedded digest, so the
        # cause is named before launch and the adapter refuses the console.
        # auto_power stays disabled: the pending power-on defect would otherwise
        # defeat the clean quit (Phase 44 fixes it).
        done = probe_run(probe, ["--firmware", str(foreign_bios), "--buttons", "a",
                                 str(fixtures), str(cart)],
                         clean_env(GS_PROBE_SAVE_DIRECTORY=save,
                                   GS_PROBE_VARIABLES="geosatchel_auto_power=disabled"))
        case = parse_case(done)
        assert case["cause"] == "firmware-mismatch", case
        assert case["adapter_refusal"] == "foreign", case


def seed_console(probe, fixtures, bios, cart, save):
    """A positional run writes a valid console file into save."""
    done = probe_run(probe, ["--firmware", str(bios), str(fixtures), str(cart)],
                     clean_env(GS_PROBE_SAVE_DIRECTORY=save,
                               GS_PROBE_VARIABLES="geosatchel_console_memory=enabled,"
                                                  "geosatchel_auto_power=disabled"))
    assert done.returncode == 0, (
        f"console write exited {done.returncode}\n{done.stdout}\n{done.stderr}")
    console = Path(save) / "geosatchel-console.gsc"
    assert console.is_file(), (
        f"the witness run did not write a console file:\n{done.stdout}\n{done.stderr}")
    return console


def flip(console, offset):
    data = bytearray(console.read_bytes())
    data[offset] ^= 0xFF
    console.write_bytes(data)


def response_case(probe, fixtures, bios, cart, save):
    return probe_run(probe, ["--firmware", str(bios), "--buttons", "a",
                             str(fixtures), str(cart)],
                     clean_env(GS_PROBE_SAVE_DIRECTORY=save,
                               GS_PROBE_VARIABLES="geosatchel_auto_power=disabled"))


def refusal_classes(probe, fixtures, bios, cart):
    """The adapter logs one message for both refusals; the probe must classify.

    A flipped signature byte is damage, and a flipped firmware-digest byte
    leaves the signature valid so the file belongs to other firmware.
    """
    with tempfile.TemporaryDirectory(prefix="geosatchel-probe-damaged-") as save:
        flip(seed_console(probe, fixtures, bios, cart, save), 0)
        case = parse_case(response_case(probe, fixtures, bios, cart, save))
        assert case["adapter_refusal"] == "damaged", case
        assert case["cause"] == "refused-damaged", case
    with tempfile.TemporaryDirectory(prefix="geosatchel-probe-foreign-") as save:
        flip(seed_console(probe, fixtures, bios, cart, save), 8)
        case = parse_case(response_case(probe, fixtures, bios, cart, save))
        assert case["adapter_refusal"] == "foreign", case
        assert case["cause"] == "firmware-mismatch", case


def main(probe, fixture_dir, witness_bios, foreign_bios, cart, lag6_cart, boot):
    fixtures = Path(fixture_dir)
    lag6_shift(probe, fixtures, Path(lag6_cart), Path(boot))
    firmware_mismatch(probe, fixtures, Path(witness_bios), Path(foreign_bios), Path(cart))
    refusal_classes(probe, fixtures, Path(witness_bios), Path(cart))
    print("probe-response: lag6 6-to-4 shift, the firmware-mismatch cause and the "
          "damaged/foreign refusals passed")


if __name__ == "__main__":
    main(*sys.argv[1:])
