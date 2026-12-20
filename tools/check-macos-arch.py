#!/usr/bin/env python3
"""Fail unless a macOS core is exactly one expected architecture.

    check-macos-arch.py --core geosatchel_libretro.dylib --expect arm64
    check-macos-arch.py --archs captured-lipo.txt --expect arm64

The live mode runs `lipo -archs` on the core. The captured mode reads that
output from a file. A universal core, an x86_64 core and an arm64e core all
fail because the reported list is not exactly the expected value. Exit codes:
2 for usage, 1 for a failed check, 0 for a pass.
"""
import argparse
import subprocess
import sys
from pathlib import Path


def fail(message):
    print(f"check-macos-arch: {message}", file=sys.stderr)
    raise SystemExit(1)


def read_archs(args):
    if args.archs:
        try:
            return Path(args.archs).read_text(
                encoding="utf-8", errors="replace")
        except OSError as exc:
            fail(f"cannot read {args.archs}: {exc}")
    try:
        done = subprocess.run(
            ["lipo", "-archs", args.core], capture_output=True, text=True)
    except OSError as exc:
        fail(f"cannot run lipo: {exc}")
    if done.returncode != 0:
        detail = done.stderr.strip() or "no output"
        fail(f"lipo exited {done.returncode}: {detail}")
    return done.stdout + "\n" + done.stderr


def check(text, expect, label):
    archs = text.split()
    if archs != [expect]:
        fail(f"{label}: architecture list {archs!r} is not exactly "
             f"[{expect!r}]")
    print(f"check-macos-arch: {expect} only in {label}")


def main():
    parser = argparse.ArgumentParser(
        description="Fail unless a macOS core reports exactly one architecture.",
        allow_abbrev=False)
    parser.add_argument("--core", help="macOS core to inspect with lipo -archs")
    parser.add_argument("--archs", help="captured lipo -archs output")
    parser.add_argument("--expect", default="arm64",
                        help="the only accepted architecture (default: arm64)")
    args = parser.parse_args()
    if bool(args.core) == bool(args.archs):
        parser.error("give exactly one of --core or --archs")
    label = args.archs or args.core
    check(read_archs(args), args.expect, label)
    return 0


if __name__ == "__main__":
    sys.exit(main())
