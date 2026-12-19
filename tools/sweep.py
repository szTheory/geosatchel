#!/usr/bin/env python3
"""Run a private cartridge corpus headlessly and report how far each one gets.

    python3 -I tools/sweep.py --build .local/sweep/build \\
        --system SYSTEM-DIR --carts CART-DIR --out .local/sweep/results

Each cartridge runs in its own process with an empty save directory. Two facts
are reported separately: how far the cartridge got (what its picture was doing)
and whether the run completed without a load refusal or guest fault. The audio
columns report the integer RMS and peak of the run's capture and the rung those
values fall in. None of this says the game is playable; look at the contact
sheets for that.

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


def run(probe, system, cart, out, calls=CALLS, every=EVERY):
    case = out / "cases" / case_name(cart.stem)
    shutil.rmtree(case, ignore_errors=True)
    case.mkdir(parents=True)
    capture = case / "input"
    capture.mkdir()
    scripted = ",".join(f"{p}:{p + 4}:a" for p in PRESSES if p + 4 <= calls)
    with tempfile.TemporaryDirectory() as save:
        env = dict(os.environ, GS_PROBE_CALLS=str(calls), GS_PROBE_POWER_AT=str(POWER_AT),
                   GS_PROBE_CAPTURE_EVERY=str(every), GS_PROBE_SAVE_DIRECTORY=save,
                   GS_PROBE_CAPTURE_DIRECTORY=str(capture),
                   GS_PROBE_AUDIO_FILE=str(capture / "audio.raw"))
        if scripted:
            env["GS_PROBE_INPUT"] = scripted
        else:
            env.pop("GS_PROBE_INPUT", None)
        try:
            done = subprocess.run([probe, system, cart], env=env, capture_output=True,
                                  text=True, errors="replace", timeout=300)
            log, code = done.stdout + done.stderr, done.returncode
        except subprocess.TimeoutExpired:
            log, code = "timeout\n", "timeout"
    (case / "run.log").write_text(log)

    frames = {}
    for path in capture.glob("case-1-frame-*.ppm"):
        frames[int(path.stem.rsplit("-", 1)[1])] = read_ppm(path)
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

    stats = audio_stats(capture / "audio.raw")
    if stats is None:
        result = "audio capture missing"
        audio_rms = audio_peak = 0
        audio_rung_name = "missing"
    else:
        audio_rms, audio_peak = stats
        audio_rung_name = audio_rung(audio_rms, audio_peak)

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
                audio_peak=audio_peak, audio_rung=audio_rung_name)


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
    parser.add_argument("--jobs", type=int, default=min(6, os.cpu_count() or 1))
    parser.add_argument("--calls", type=int, default=CALLS,
                        help="calls per run, 1 through 36000")
    parser.add_argument("--capture-every", type=int, default=EVERY,
                        help="capture every Nth call")
    args = parser.parse_args()
    if not 1 <= args.calls <= 36000:
        parser.error("--calls must be between 1 and 36000")
    if args.calls <= POWER_AT:
        parser.error("--calls must be above the Power press")
    if args.capture_every < 1:
        parser.error("--capture-every must be positive")
    if args.calls % args.capture_every:
        parser.error("--calls must be a multiple of --capture-every")

    probe = (args.build / "adapters/libretro/gs-libretro-probe").resolve()
    carts = sorted(p.resolve() for p in args.carts.iterdir()
                   if p.suffix.lower() in (".ngc", ".ngp") and args.match in p.name)
    if not probe.is_file() or not carts:
        parser.error("need a built probe and at least one .ngc or .ngp cartridge")
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(
            lambda c: run(probe, args.system.resolve(), c, out, args.calls, args.capture_every),
            carts))

    lines = ["cartridge\tKiB\tprogress\tresult\tfinal-frame\taudio-rms\taudio-peak\taudio-rung"]
    lines += ["\t".join((r["cart"].name, str(r["kib"]), r["progress"], r["result"], r["final"],
                         str(r["audio_rms"]), str(r["audio_peak"]), r["audio_rung"]))
              for r in results]
    (out / "results.tsv").write_text("\n".join(lines) + "\n")
    contact_sheets(out, results, args.calls, args.capture_every)
    print("\n".join(lines))
    completed = sum(r["result"] == "completed" for r in results)
    print(f"\n{completed} of {len(results)} completed {args.calls} frames without a fault")
    return 0 if completed == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
