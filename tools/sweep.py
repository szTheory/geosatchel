#!/usr/bin/env python3
"""Run a private cartridge corpus headlessly and report how far each one gets.

    python3 -I tools/sweep.py --build .local/sweep/build \\
        --system SYSTEM-DIR --carts CART-DIR --out .local/sweep/results

Each cartridge runs twice, each in its own process with an empty save
directory: once with the scripted A presses and once as a matched no-input
control that keeps the Power press so the console still boots. Two facts are
reported separately: how far the cartridge got (what its picture was doing)
and whether the run completed without a load refusal or guest fault. The audio
columns report the integer RMS and peak of the run's capture and the rung those
values fall in. The input columns compare the scripted checkpoints against the
control, and the control columns report the control's own activity. None of
this says the game is playable; look at the contact sheets for that.

Keep cartridges, firmware and results under .local/ or outside the checkout.
"""
import argparse
import array
import concurrent.futures
import hashlib
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

CALLS, EVERY, POWER_AT = 4200, 525, 22
PRESSES = (125, 365, 510, 700, 920, 1380, 1420, 1460, 1500, 1540, 1580, 1620,
           1660, 2300, 2700, 3100, 3500)
WIDTH, HEIGHT, PAGE = 160, 152, 10
AUDIO_QUIET_RMS = 256
AUDIO_HOT_PEAK = 29491


def read_ppm(path):
    return path.read_bytes().split(b"\n", 3)[3]


def audio_stats(path):
    """Integer RMS and peak of a raw int16 capture, or None when it is missing."""
    if not path.exists():
        return None
    data = path.read_bytes()
    samples = array.array("h")
    samples.frombytes(data[:len(data) // 2 * 2])
    if not samples:
        return 0, 0
    peak = total = 0
    for value in samples:
        value = -value if value < 0 else value
        peak = max(peak, value)
        total += value * value
    return math.isqrt(total // len(samples)), peak


def audio_rung(rms, peak):
    if peak == 0:
        return "silent"
    if peak > AUDIO_HOT_PEAK:
        return "hot"
    if rms < AUDIO_QUIET_RMS:
        return "quiet"
    return "audible"


def case_name(stem):
    """A cartridge stem reduced to a safe single directory name."""
    return re.sub(r"[^A-Za-z0-9._-]", "_", stem).lstrip(".") or "_"


def case_dir(name):
    """A unique case directory name for a cartridge file name.

    Sanitizing alone can map two different names to one directory (`a b.ngc`
    and `a_b.ngc`, `Foo.ngc` and `foo.ngc` on a case-insensitive filesystem,
    or `game.ngc` and `game.ngp`, which share a stem), so a short digest of
    the full file name keeps every case's captures in its own directory.
    """
    digest = hashlib.sha256(name.encode("utf-8")).hexdigest()[:8]
    return f"{case_name(Path(name).stem)}-{digest}"


def changed(frames):
    """Adjacent checkpoint pairs that differ: a run's own activity."""
    keys = sorted(frames)
    return sum(frames[a] != frames[b] for a, b in zip(keys, keys[1:]))


def paired_changes(input_frames, control_frames):
    """Checkpoints where the scripted run differs from the matched control."""
    return sum(input_frames[n] != control_frames[n]
               for n in input_frames.keys() & control_frames.keys())


def capture_frames(capture):
    return {int(path.stem.rsplit("-", 1)[1]): read_ppm(path)
            for path in capture.glob("case-1-frame-*.ppm")}


def probe_run(probe, system, cart, capture, save, calls, every, scripted, audio):
    """One probe process writing its checkpoints into `capture`."""
    env = dict(os.environ, GS_PROBE_CALLS=str(calls), GS_PROBE_POWER_AT=str(POWER_AT),
               GS_PROBE_CAPTURE_EVERY=str(every), GS_PROBE_SAVE_DIRECTORY=save,
               GS_PROBE_CAPTURE_DIRECTORY=str(capture))
    # Scripted inputs are per-run: the control must inherit none of them.
    # GS_PROBE_VARIABLES (core-option overrides) intentionally stays on both
    # runs, so the pair differs only in the scripted input.
    env.pop("GS_PROBE_INPUT", None)
    env.pop("GS_PROBE_OPTION_RANGE", None)
    env.pop("GS_PROBE_AUDIO_FILE", None)
    if scripted:
        env["GS_PROBE_INPUT"] = scripted
    if audio:
        env["GS_PROBE_AUDIO_FILE"] = str(audio)
    try:
        done = subprocess.run([probe, system, cart], env=env, capture_output=True,
                              text=True, errors="replace", timeout=300)
        return done.stdout + done.stderr, done.returncode
    except subprocess.TimeoutExpired:
        return "timeout\n", "timeout"


def run(probe, system, cart, out, calls=CALLS, every=EVERY):
    case = out / "cases" / case_dir(cart.name)
    shutil.rmtree(case, ignore_errors=True)
    case.mkdir(parents=True)
    scripted = ",".join(f"{p}:{p + 4}:a" for p in PRESSES if p + 4 <= calls)
    captures = {"input": case / "input", "control": case / "control"}
    logs = {}
    for name, capture in captures.items():
        capture.mkdir()
        with tempfile.TemporaryDirectory() as save:
            audio = capture / "audio.raw" if name == "input" else None
            log, code = probe_run(probe, system, cart, capture, save, calls, every,
                                  scripted if name == "input" else "", audio)
        (case / ("run.log" if name == "input" else "control.log")).write_text(log)
        logs[name] = (log, code)

    log, code = logs["input"]
    control_log, control_code = logs["control"]
    frames = capture_frames(captures["input"])
    control_frames = capture_frames(captures["control"])
    colors = {n: len({px[i:i + 3] for i in range(0, len(px), 3)}) for n, px in frames.items()}
    refused = re.search(r"load refused \(status (\d+)\)", log)
    fault = re.search(r"frame failed status=\d+ frame=(\d+).*?cpu=(\S+) pc=(\S+) opcode=(\S+)", log)
    if refused:
        result = f"load refusal, status {refused[1]}"
    elif fault:
        result = f"guest fault at frame {fault[1]}, {fault[2]} pc={fault[3]} opcode={fault[4]}"
    elif code != 0:
        result = f"harness failure, exit {code}"
    else:
        result = "completed"

    stats = audio_stats(captures["input"] / "audio.raw")
    if stats is None:
        result = "audio capture missing"
        audio_rms = audio_peak = 0
        audio_rung_name = "missing"
    else:
        audio_rms, audio_peak = stats
        audio_rung_name = audio_rung(audio_rms, audio_peak)

    control_changes = changed(control_frames)
    if control_code != 0:
        control_failure = f"control harness failure, exit {control_code}"
    elif not control_frames:
        control_failure = "control harness failure, no frames"
    else:
        control_failure = None
    if control_failure and result in ("completed", "audio capture missing"):
        # A control that never produced a usable run is a case failure, not a
        # quiet control: otherwise the quiet-control and plant gates are
        # vacuous. Keep an input-side failure (load refusal, guest fault) when
        # one was already reported.
        result = control_failure
    control_rung_name = ("failed" if control_failure else
                         "quiet" if control_changes == 0 else "active")
    input_changes = paired_changes(frames, control_frames)
    if input_changes > 0:
        input_rung_name = "responded"
    elif control_rung_name == "quiet":
        input_rung_name = "no response"
    else:
        input_rung_name = "unattributed"

    pictured = [n for n in sorted(frames) if colors[n] > 1]
    distinct = len({frames[n] for n in pictured})
    if refused:
        progress = "not started"
    elif not pictured:
        progress = "no picture"
    elif distinct == 1:
        progress = "one still picture"
    elif pictured[-1] == calls and frames[calls] != frames.get(calls - every):
        progress = f"{distinct} pictures, changing at the end"
    else:
        progress = f"{distinct} pictures, then still or blank"
    final = hashlib.sha256(frames[calls]).hexdigest()[:16] if calls in frames else "-"
    return dict(cart=cart, kib=cart.stat().st_size // 1024, progress=progress,
                result=result, final=final, frames=frames, audio_rms=audio_rms,
                audio_peak=audio_peak, audio_rung=audio_rung_name,
                input_changes=input_changes, input_rung=input_rung_name,
                control_changes=control_changes, control_rung=control_rung_name)


def write_png(path, width, height, rows):
    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    raw = b"".join(b"\0" + row for row in rows)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" +
                     chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def contact_sheets(out, results, calls=CALLS, every=EVERY):
    """One row per cartridge, one column per checkpoint; magenta means no frame."""
    checkpoints = range(every, calls + 1, every)
    gap, missing = 4, b"\xff\x00\xff" * WIDTH
    width = len(checkpoints) * (WIDTH + gap)
    for page in range(0, len(results), PAGE):
        rows = []
        for result in results[page:page + PAGE]:
            for y in range(HEIGHT):
                row = b""
                for n in checkpoints:
                    frame = result["frames"].get(n)
                    row += frame[y * WIDTH * 3:(y + 1) * WIDTH * 3] if frame else missing
                    row += b"\x80" * gap * 3
                rows.append(row)
            rows.extend([b"\x80" * width * 3] * gap)
        write_png(out / f"sheet-{page // PAGE + 1}.png", width, len(rows), rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--build", required=True, type=Path,
                        help="CMake build made with -DGS_BUILD_LIBRETRO=ON")
    parser.add_argument("--system", required=True, type=Path,
                        help="directory holding geosatchel-boot.bios")
    parser.add_argument("--carts", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--match", default="", help="only carts whose name contains this")
    parser.add_argument("--jobs", type=int, default=min(6, os.cpu_count() or 1),
                        help="concurrent cases (default: min(6, cpu count))")
    parser.add_argument("--calls", type=int, default=CALLS,
                        help="calls per run, 1 through 36000")
    parser.add_argument("--capture-every", type=int, default=EVERY,
                        help="capture every Nth call")
    parser.add_argument("--require-quiet-control", action="store_true",
                        help="fail when a case's no-input control changes within the run")
    parser.add_argument("--expect-cases", type=int, default=None,
                        help="fail unless exactly this many cartridges match")
    parser.add_argument("--plant", default="",
                        help="fail unless this case's no-input control is active")
    args = parser.parse_args()
    if not 1 <= args.calls <= 36000:
        parser.error("--calls must be between 1 and 36000")
    if args.calls <= POWER_AT:
        parser.error("--calls must be above the Power press")
    if args.capture_every < 1:
        parser.error("--capture-every must be positive")
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.calls % args.capture_every:
        parser.error("--calls must be a multiple of --capture-every")

    probe = (args.build / "adapters/libretro/gs-libretro-probe").resolve()
    carts = sorted(p.resolve() for p in args.carts.iterdir()
                   if p.suffix.lower() in (".ngc", ".ngp") and args.match in p.name)
    if not probe.is_file():
        parser.error("need a built probe")
    if not carts:
        print("sweep: no cases ran", file=sys.stderr)
        return 2
    if args.expect_cases is not None and args.expect_cases != len(carts):
        print(f"sweep: expected {args.expect_cases} cases, ran {len(carts)}", file=sys.stderr)
        return 2
    if args.plant and not any(cart.stem == args.plant for cart in carts):
        print(f"sweep: plant {args.plant} missing", file=sys.stderr)
        return 2
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(
            lambda c: run(probe, args.system.resolve(), c, out, args.calls, args.capture_every),
            carts))

    lines = ["cartridge\tKiB\tprogress\tresult\tfinal-frame\taudio-rms\taudio-peak\taudio-rung"
             "\tinput-changes\tinput-rung\tcontrol-changes\tcontrol-rung"]
    lines += ["\t".join((r["cart"].name, str(r["kib"]), r["progress"], r["result"], r["final"],
                         str(r["audio_rms"]), str(r["audio_peak"]), r["audio_rung"],
                         str(r["input_changes"]), r["input_rung"],
                         str(r["control_changes"]), r["control_rung"]))
              for r in results]
    (out / "results.tsv").write_text("\n".join(lines) + "\n")
    contact_sheets(out, results, args.calls, args.capture_every)
    print("\n".join(lines))
    if args.plant:
        planted = next(r for r in results if r["cart"].stem == args.plant)
        if planted["control_rung"] == "quiet":
            print(f"sweep: plant {args.plant} stayed quiet", file=sys.stderr)
            return 3
        if planted["control_rung"] == "failed":
            print(f"sweep: plant {args.plant} control failed", file=sys.stderr)
            return 2
        print(f"sweep: plant {args.plant} control active", file=sys.stderr)
        return 1
    if args.require_quiet_control:
        active = [r["cart"].name for r in results if r["control_rung"] == "active"]
        failed = [r["cart"].name for r in results if r["control_rung"] == "failed"]
        for name in active:
            print(f"sweep: control active for {name}", file=sys.stderr)
        for name in failed:
            print(f"sweep: control failed for {name}", file=sys.stderr)
        if active or failed:
            return 1
    completed = sum(r["result"] == "completed" for r in results)
    print(f"\n{completed} of {len(results)} completed {args.calls} frames without a fault")
    return 0 if completed == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
