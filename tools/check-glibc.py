#!/usr/bin/env python3
"""Fail when a core needs a GLIBC symbol version above the configured maximum.

    check-glibc.py --core build/geosatchel_libretro.so --max 2.35
    check-glibc.py --symbols captured-objdump.txt --max 2.35

The live mode runs `objdump -T` on the core. The captured mode reads that
output from a file, so the check is testable without a Linux host. Exit codes:
2 for usage, 1 for a failed check, 0 for a pass.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

GLIBC_VERSION = re.compile(r"GLIBC_(\d+)\.(\d+)(?:\.(\d+))?")


def fail(message):
    print(f"check-glibc: {message}", file=sys.stderr)
    raise SystemExit(1)


def read_symbols(args):
    if args.symbols:
        try:
            return Path(args.symbols).read_text(
                encoding="utf-8", errors="replace")
        except OSError as exc:
            fail(f"cannot read {args.symbols}: {exc}")
    try:
        done = subprocess.run(
            ["objdump", "-T", args.core], capture_output=True, text=True)
    except OSError as exc:
        fail(f"cannot run objdump: {exc}")
    if done.returncode != 0:
        detail = done.stderr.strip() or "no output"
        fail(f"objdump exited {done.returncode}: {detail}")
    return done.stdout


def version_tuple(text):
    return tuple(int(part) for part in text.split("."))


def exceeds(found, maximum):
    width = max(len(found), len(maximum))
    padded_found = found + (0,) * (width - len(found))
    padded_maximum = maximum + (0,) * (width - len(maximum))
    return padded_found > padded_maximum


def check(text, maximum_text, label):
    maximum = version_tuple(maximum_text)
    versions = 0
    for line in text.splitlines():
        for match in GLIBC_VERSION.finditer(line):
            versions += 1
            version = ".".join(part for part in match.groups() if part)
            if not exceeds(version_tuple(version), maximum):
                continue
            fields = line.split()
            symbol = fields[-1] if fields else "<unknown>"
            fail(f"{label}: symbol {symbol!r} requires GLIBC_{version}, "
                 f"above {maximum_text}")
    if versions == 0:
        print(f"check-glibc: no GLIBC symbol version found in {label}")
    else:
        print(f"check-glibc: GLIBC versions at or below {maximum_text} in "
              f"{label}")


def main():
    parser = argparse.ArgumentParser(
        description="Fail when a core needs a newer GLIBC than --max.",
        allow_abbrev=False)
    parser.add_argument("--core", help="core to inspect with objdump -T")
    parser.add_argument("--symbols", help="captured objdump -T output")
    parser.add_argument("--max", required=True,
                        help="maximum allowed GLIBC version, e.g. 2.35")
    args = parser.parse_args()
    if bool(args.core) == bool(args.symbols):
        parser.error("give exactly one of --core or --symbols")
    label = args.symbols or args.core
    check(read_symbols(args), args.max, label)
    return 0


if __name__ == "__main__":
    sys.exit(main())
