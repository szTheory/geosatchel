#!/usr/bin/env python3
"""Fail when a Windows core imports a dynamic C runtime.

    check-windows-crt.py --core geosatchel_libretro.dll --linker link.exe
    check-windows-crt.py --imports captured-imports.txt

The live mode runs `<linker> /dump /imports <core>` and rejects a non-zero
linker exit instead of reading an empty import list as a pass. The captured
mode reads that output from a file. Exit codes: 2 for usage, 1 for a failed
check, 0 for a pass.
"""
import argparse
import subprocess
import sys
from pathlib import Path

DYNAMIC_CRT = ("vcruntime", "api-ms-win-crt-")


def fail(message):
    print(f"check-windows-crt: {message}", file=sys.stderr)
    raise SystemExit(1)


def read_imports(args):
    if args.imports:
        try:
            return Path(args.imports).read_text(
                encoding="utf-8", errors="replace")
        except OSError as exc:
            fail(f"cannot read {args.imports}: {exc}")
    try:
        done = subprocess.run(
            [args.linker, "/dump", "/imports", args.core],
            capture_output=True, text=True)
    except OSError as exc:
        fail(f"cannot run {args.linker}: {exc}")
    if done.returncode != 0:
        detail = done.stderr.strip() or done.stdout.strip() or "no output"
        fail(f"{args.linker} exited {done.returncode}: {detail}")
    return done.stdout + "\n" + done.stderr


def check(text, label):
    lowered = text.lower()
    for token in DYNAMIC_CRT:
        if token in lowered:
            fail(f"{label}: dynamic CRT import {token!r} is not allowed")
    print(f"check-windows-crt: static CRT imports only in {label}")


def main():
    parser = argparse.ArgumentParser(
        description="Fail when a core imports VCRUNTIME or api-ms-win-crt-*.",
        allow_abbrev=False)
    parser.add_argument("--core", help="Windows core to inspect with link /dump")
    parser.add_argument("--linker", help="link.exe used to dump imports")
    parser.add_argument("--imports", help="captured link /dump /imports output")
    args = parser.parse_args()
    if bool(args.core) == bool(args.imports):
        parser.error("give exactly one of --core or --imports")
    if args.core and not args.linker:
        parser.error("--core requires --linker")
    label = args.imports or args.core
    check(read_imports(args), label)
    return 0


if __name__ == "__main__":
    sys.exit(main())
