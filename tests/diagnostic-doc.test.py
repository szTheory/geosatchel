#!/usr/bin/env python3
"""The diagnostic docs must state the clock policy the host actually applies.

The libretro core restores the saved console and then replaces its clock with
host local time at every launch, so settings persist and the clock does not.
libfuturo has no host clock and keeps the saved clock on import. This test
pins that wording and rejects the retired "settings and clock" claim.

It also pins the recorded run-ahead receipt: the published core, authored BIOS
and lag6 fixture digests and the found0/found2 response, with no private
`.local/` path in that subsection. The receipt is the Phase 46 handoff, so a
wrong digest must fail here rather than pass silently.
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

# The recorded v0.22.0 receipt, as it appears in docs/diagnostic.md.
RECEIPT_DIGESTS = {
    "the published core": "e1ac7d5f939950da9c548886c1d8d55b1ccb7e935ce0311dce11216ed48d9a94",
    "the authored BIOS": "d42628062ce777e6e7ad2844ce0958e821e728adfdccaab7d7aeb9313b3d59d1",
    "the lag6-witness fixture": "065899b19556a4398819b5f6cdd4557a454054609e3fea461c8bb2bcf243bad6",
}

RECEIPT_CLAIMS = {
    "the found0=6 response": '"found0":{"a":[6]}',
    "the found2=4 response": '"found2":{"a":[4]}',
}

RUN_AHEAD_HEADING = "### Run-ahead response"


def subsection(text, heading):
    """The lines from heading up to the next level-3 heading, or None."""
    lines = text.splitlines()
    start = next((i for i, line in enumerate(lines) if line.strip() == heading), None)
    if start is None:
        return None
    end = len(lines)
    for i in range(start + 1, len(lines)):
        if lines[i].startswith("### "):
            end = i
            break
    return "\n".join(lines[start:end])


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
    for label, digest in RECEIPT_DIGESTS.items():
        if digest not in text:
            print(f"diagnostic-doc: missing recorded digest for {label}: {digest}",
                  file=sys.stderr)
            return 1
    for label, claim in RECEIPT_CLAIMS.items():
        if claim not in text:
            print(f"diagnostic-doc: missing recorded claim for {label}: {claim}",
                  file=sys.stderr)
            return 1
    receipt = subsection(text, RUN_AHEAD_HEADING)
    if receipt is None:
        print(f"diagnostic-doc: missing subsection: {RUN_AHEAD_HEADING}", file=sys.stderr)
        return 1
    if ".local/" in receipt:
        print(f"diagnostic-doc: {RUN_AHEAD_HEADING} must not reference a .local/ path",
              file=sys.stderr)
        return 1
    print("diagnostic-doc: clock policy and run-ahead receipt match")
    return 0


if __name__ == "__main__":
    sys.exit(main(Path(sys.argv[1])))
