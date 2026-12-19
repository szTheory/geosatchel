"""Drive the corpus sweep end to end and pin its audio classifier helpers."""
import importlib.util
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

repo = Path(__file__).resolve().parents[1]
tools_path = repo / "tools" / "sweep.py"


def load_sweep():
    spec = importlib.util.spec_from_file_location("sweep", tools_path)
    sweep = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(sweep)
    return sweep


def read_results(out):
    lines = (out / "results.tsv").read_text().splitlines()
    header = lines[0].split("\t")
    return header, [dict(zip(header, line.split("\t"))) for line in lines[1:]]


def test_audio_rung(sweep):
    cases = [((0, 0), "silent"), ((255, 255), "quiet"), ((256, 256), "audible"),
             ((300, 29491), "audible"), ((300, 29492), "hot"), ((29492, 0), "silent")]
    for (rms, peak), expected in cases:
        got = sweep.audio_rung(rms, peak)
        assert got == expected, f"audio_rung({rms}, {peak}) = {got!r}, expected {expected!r}"


def test_audio_stats(sweep):
    with tempfile.TemporaryDirectory(prefix="geosatchel-audio-") as root:
        root = Path(root)
        full = root / "four.raw"
        full.write_bytes(struct.pack("<hhhh", 0, 100, -100, 1000))
        got = sweep.audio_stats(full)
        assert got == (504, 1000), f"audio_stats(four samples) = {got!r}"
        odd = root / "odd.raw"
        odd.write_bytes(b"\x00\x00\x01")
        got = sweep.audio_stats(odd)
        assert got == (0, 0), f"audio_stats(three bytes) = {got!r}"
        empty = root / "empty.raw"
        empty.write_bytes(b"")
        got = sweep.audio_stats(empty)
        assert got == (0, 0), f"audio_stats(empty) = {got!r}"
        got = sweep.audio_stats(root / "missing.raw")
        assert got is None, f"audio_stats(missing) = {got!r}"


def test_case_name(sweep):
    cases = {"..": "_", "a b": "a_b", ".hidden": "hidden",
             "ok-name.ngc": "ok-name.ngc", "...": "_"}
    for stem, expected in cases.items():
        got = sweep.case_name(stem)
        assert got == expected, f"case_name({stem!r}) = {got!r}, expected {expected!r}"


def test_case_dir_unique(sweep):
    # These names sanitize to the same directory name; the directories must not.
    # The last pair shares a stem, which is why the digest covers the suffix too.
    names = ["a b.ngc", "a_b.ngc", "Foo.ngc", "foo.ngc", "game.ngc", "game.ngp"]
    dirs = [sweep.case_dir(name) for name in names]
    assert len(set(dirs)) == len(names), f"case directories collide: {dirs}"
    for name, dirname in zip(names, dirs):
        assert dirname.startswith(sweep.case_name(Path(name).stem)), (
            f"case_dir({name!r}) = {dirname!r} lost the sanitized stem")


def test_change_counts(sweep):
    static = {525: b"a", 1050: b"a"}
    moving = {525: b"a", 1050: b"b"}
    assert sweep.changed(static) == 0, f"changed(static) = {sweep.changed(static)}"
    assert sweep.changed(moving) == 1, f"changed(moving) = {sweep.changed(moving)}"
    assert sweep.paired_changes(static, static) == 0
    assert sweep.paired_changes(moving, static) == 1
    # Only checkpoints present in both runs are compared.
    assert sweep.paired_changes({525: b"a"}, {1050: b"a"}) == 0


def test_run_missing_capture(sweep):
    if os.name == "nt":
        # The fake probe is a POSIX shell script; the rest of this test drives
        # the native probe and stays portable.
        return
    with tempfile.TemporaryDirectory(prefix="geosatchel-run-") as root:
        root = Path(root)
        probe = root / "fake-probe"
        # Write one checkpoint so the control is a valid quiet run; omit the
        # audio file so the input run exercises the missing-capture path.
        probe.write_text(
            "#!/bin/sh\n"
            'if [ -n "$GS_PROBE_CAPTURE_DIRECTORY" ]; then\n'
            '  out="$GS_PROBE_CAPTURE_DIRECTORY/case-1-frame-525.ppm"\n'
            "  printf 'P6\\n160 152\\n255\\n' > \"$out\"\n"
            "  head -c 72960 /dev/zero >> \"$out\"\n"
            "fi\n"
            "exit 0\n")
        probe.chmod(0o755)
        carts = root / "carts"
        carts.mkdir()
        # A stem of ".." cannot name a regular file, so reach it as a path
        # component: Path("..").stem is ".." on every Python. On Python 3.13
        # and older a file named "...ngc" also has that stem, but 3.14+ treats
        # a leading-dot name as suffixless.
        cart = carts / ".."
        out = root / "out"
        out.mkdir()
        result = sweep.run(probe, root / "system", cart, out)
        assert result["result"] == "audio capture missing", (
            f"result = {result['result']!r}")
        assert result["audio_rung"] == "missing", f"audio_rung = {result['audio_rung']!r}"
        assert (out / "cases" / sweep.case_dir("..")).is_dir(), (
            "case directory out/cases/<sanitized>-<digest> was not created")


def test_jobs_validation():
    with tempfile.TemporaryDirectory(prefix="geosatchel-sweep-jobs-") as root:
        root = Path(root)
        for jobs in ("0", "-1"):
            done = subprocess.run(
                [sys.executable, "-I", str(tools_path), "--build", str(root),
                 "--system", str(root), "--carts", str(root), "--out", str(root),
                 "--jobs", jobs],
                capture_output=True, text=True)
            assert done.returncode == 2, (
                f"--jobs {jobs}: sweep exited {done.returncode}, expected 2\n"
                f"{done.stderr}")
            assert "--jobs must be positive" in done.stderr, (
                f"--jobs {jobs}: stderr = {done.stderr!r}")


def test_probe_clears_ambient_inputs(sweep):
    if os.name == "nt":
        # The fake probe is a POSIX shell script.
        return
    # Scripted inputs are per-run and must not leak into the control, while
    # core-option overrides apply to both runs.
    with tempfile.TemporaryDirectory(prefix="geosatchel-probe-env-") as root:
        root = Path(root)
        record = root / "env.txt"
        probe = root / "env-probe"
        probe.write_text(
            "#!/bin/sh\n"
            f'printf "%s|%s" "${{GS_PROBE_OPTION_RANGE-unset}}" '
            f'"${{GS_PROBE_VARIABLES-unset}}" > "{record}"\n')
        probe.chmod(0o755)
        capture = root / "capture"
        capture.mkdir()
        previous = {name: os.environ.get(name) for name in
                    ("GS_PROBE_OPTION_RANGE", "GS_PROBE_VARIABLES")}
        os.environ["GS_PROBE_OPTION_RANGE"] = "100:200"
        os.environ["GS_PROBE_VARIABLES"] = "k=v"
        try:
            sweep.probe_run(probe, root / "system", root / "cart", capture,
                            str(root / "save"), 1050, 525, "", None)
        finally:
            for name, value in previous.items():
                if value is None:
                    os.environ.pop(name, None)
                else:
                    os.environ[name] = value
        assert record.read_text() == "unset|k=v", (
            f"probe environment = {record.read_text()!r}")


def sweep_run(probe, fixture_dir, carts, out, extra, jobs="1"):
    build = Path(probe).resolve().parents[2]
    return subprocess.run(
        [sys.executable, "-I", str(tools_path), "--build", str(build),
         "--system", str(fixture_dir), "--carts", str(carts), "--out", str(out),
         "--calls", "1050", "--capture-every", "525", "--jobs", jobs, *extra],
        capture_output=True, text=True)


def test_colliding_case_names(probe, fixture_dir, boot_cart):
    with tempfile.TemporaryDirectory(prefix="geosatchel-sweep-collision-") as root:
        root = Path(root)
        carts = root / "carts"
        carts.mkdir()
        for name in ("a b.ngc", "a_b.ngc"):
            shutil.copy(boot_cart, carts / name)
        out = root / "out"
        done = sweep_run(probe, fixture_dir, carts, out,
                         ["--require-quiet-control"], jobs="2")
        assert done.returncode == 0, (
            f"colliding stems: sweep exited {done.returncode}\n"
            f"{done.stdout}\n{done.stderr}")
        _, cases = read_results(out)
        assert {case["cartridge"] for case in cases} == {"a b.ngc", "a_b.ngc"}, (
            f"results.tsv cartridges = {[case['cartridge'] for case in cases]}")
        dirs = sorted(path.name for path in (out / "cases").iterdir())
        assert len(dirs) == 2 and len(set(dirs)) == 2, (
            f"case directories = {dirs}, expected two distinct names")


def test_control_failure(fixture_dir, boot_cart):
    if os.name == "nt":
        # The fake probe is a POSIX shell script; the rest of this test drives
        # the native probe and stays portable.
        return
    # The fake probe succeeds only for the scripted input run, so the control
    # exits 1 without writing checkpoints. That must be a case failure, not a
    # quiet control.
    with tempfile.TemporaryDirectory(prefix="geosatchel-sweep-control-") as root:
        root = Path(root)
        build = root / "build"
        probe_dir = build / "adapters" / "libretro"
        probe_dir.mkdir(parents=True)
        probe = probe_dir / "gs-libretro-probe"
        probe.write_text(
            '#!/bin/sh\nif [ -n "$GS_PROBE_INPUT" ]; then exit 0; fi\nexit 1\n')
        probe.chmod(0o755)
        carts = root / "carts"
        carts.mkdir()
        shutil.copy(boot_cart, carts / "case.ngc")
        out = root / "out"
        done = subprocess.run(
            [sys.executable, "-I", str(tools_path), "--build", str(build),
             "--system", str(fixture_dir), "--carts", str(carts), "--out", str(out),
             "--calls", "1050", "--capture-every", "525", "--jobs", "1",
             "--require-quiet-control"],
            capture_output=True, text=True)
        assert done.returncode == 1, (
            f"failed control: sweep exited {done.returncode}, expected 1\n"
            f"{done.stdout}\n{done.stderr}")
        assert "sweep: control failed for case.ngc" in done.stderr, (
            f"stderr = {done.stderr!r}")
        _, cases = read_results(out)
        assert cases[0]["result"] == "control harness failure, exit 1", (
            f"result = {cases[0]['result']!r}")
        assert cases[0]["control-rung"] == "failed", (
            f"control-rung = {cases[0]['control-rung']!r}")


def test_plant_and_guards(probe, fixture_dir, boot_cart, lag3_cart, control_active_cart):
    with tempfile.TemporaryDirectory(prefix="geosatchel-sweep-guards-") as root:
        root = Path(root)
        positive = root / "positive"
        positive.mkdir()
        for cart in (boot_cart, lag3_cart):
            shutil.copy(cart, positive / Path(cart).name)
        plant_carts = root / "plant"
        plant_carts.mkdir()
        shutil.copy(control_active_cart, plant_carts / Path(control_active_cart).name)
        empty = root / "empty"
        empty.mkdir()
        cases = [
            ("plant-active", plant_carts, ["--plant", "control-active"], 1,
             "sweep: plant control-active control active"),
            ("zero-cases", empty, [], 2, "sweep: no cases ran"),
            ("wrong-count", positive, ["--expect-cases", "3"], 2,
             "sweep: expected 3 cases, ran 2"),
            ("count-ok", positive,
             ["--expect-cases", "2", "--require-quiet-control"], 0, None),
            ("quiet-control", plant_carts, ["--require-quiet-control"], 1,
             "sweep: control active for control-active.ngc"),
            ("quiet-plant", positive, ["--plant", "boot-witness"], 3,
             "sweep: plant boot-witness stayed quiet"),
        ]
        for name, carts, extra, expected, marker in cases:
            done = sweep_run(probe, fixture_dir, carts, root / name, extra)
            assert done.returncode == expected, (
                f"{name}: sweep exited {done.returncode}, expected {expected}\n"
                f"{done.stdout}\n{done.stderr}")
            if marker is not None:
                assert marker in done.stderr, (
                    f"{name}: missing {marker!r} in stderr\n{done.stderr}")


def main(probe, fixture_dir, boot_cart, lag3_cart, control_active_cart=None):
    sweep = load_sweep()
    test_audio_rung(sweep)
    test_audio_stats(sweep)
    test_case_name(sweep)
    test_case_dir_unique(sweep)
    test_change_counts(sweep)
    test_run_missing_capture(sweep)
    test_jobs_validation()
    test_probe_clears_ambient_inputs(sweep)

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
             "--calls", "1050", "--capture-every", "525", "--jobs", "1",
             "--require-quiet-control"],
            capture_output=True, text=True)
        assert done.returncode == 0, (
            f"sweep exited {done.returncode}\n{done.stdout}\n{done.stderr}")
        header, cases = read_results(out)

    for column in ("audio-rms", "audio-peak", "audio-rung",
                   "input-changes", "input-rung", "control-changes", "control-rung"):
        assert column in header, f"results.tsv header lacks {column}: {header}"
    by_name = {case["cartridge"]: case for case in cases}

    boot = by_name["boot-witness.ngc"]
    assert int(boot["audio-peak"]) > 0, (
        f"boot-witness.ngc audio-peak={boot['audio-peak']}")
    assert boot["audio-rung"] != "silent", (
        f"boot-witness.ngc audio-rung={boot['audio-rung']}")
    assert boot["final-frame"] != "-", (
        f"boot-witness.ngc final-frame={boot['final-frame']}")
    assert boot["input-rung"] == "no response", (
        f"boot-witness.ngc input-rung={boot['input-rung']}")
    assert boot["control-rung"] == "quiet", (
        f"boot-witness.ngc control-rung={boot['control-rung']}")

    lag3 = by_name["lag3-witness.ngc"]
    assert lag3["audio-rung"] == "silent", (
        f"lag3-witness.ngc audio-rung={lag3['audio-rung']}")
    assert lag3["input-rung"] == "responded", (
        f"lag3-witness.ngc input-rung={lag3['input-rung']}")
    assert int(lag3["input-changes"]) > 0, (
        f"lag3-witness.ngc input-changes={lag3['input-changes']}")
    assert lag3["control-rung"] == "quiet", (
        f"lag3-witness.ngc control-rung={lag3['control-rung']}")

    test_colliding_case_names(probe, fixture_dir, boot_cart)
    test_control_failure(fixture_dir, boot_cart)

    if control_active_cart is not None:
        test_plant_and_guards(probe, fixture_dir, boot_cart, lag3_cart,
                              control_active_cart)


if __name__ == "__main__":
    main(*sys.argv[1:])
