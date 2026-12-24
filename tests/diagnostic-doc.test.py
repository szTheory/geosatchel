#!/usr/bin/env python3
"""The diagnostic docs must state the clock policy the host actually applies.

The libretro core restores the saved console and then replaces its clock with
host local time at every launch, so settings persist and the clock does not.
libfuturo has no host clock and keeps the saved clock on import. This test
pins that wording and rejects the retired "settings and clock" claim.
"""

import sys
from pathlib import Path

REQUIRED = [
    "host's local time",
    "1999-01-01 00:00",
    "`geosatchel_clock` is `fixed`",
    "restored first and then replaced",
    "libfuturo has no host clock",
    "including its clock",
]

RETIRED = [
    "keeps its settings and clock",
    "settings and clock across",
]


def main(path):
    if not path.is_file():
        print(f"diagnostic-doc: missing {path}", file=sys.stderr)
        return 1
    text = path.read_text()
    for phrase in REQUIRED:
        if phrase not in text:
            print(f"diagnostic-doc: missing required phrase: {phrase}", file=sys.stderr)
            return 1
    for phrase in RETIRED:
        if phrase in text:
            print(f"diagnostic-doc: retired clock claim present: {phrase}")
            return 1
    print("diagnostic-doc: clock policy matches the host and libfuturo")
    return 0


if __name__ == "__main__":
    sys.exit(main(Path(sys.argv[1])))
