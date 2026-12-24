#!/usr/bin/env python3
"""Pin the published-release recovery record in the maintainer workflow.

The `verify` job runs only inside the release train, so REL-01's recovery is the
recorded manual sequence. This test keeps that sequence complete and clean:
removing a step, dropping the observed result, or leaking a private path fails
here instead of quietly rotting the only re-runnable proof for a published tag.
"""

import sys
from pathlib import Path

HEADING = "### Re-verifying a published release"

REQUIRED = [
    "gh release download",
    "sha256sum -c",
    "shasum -a 256 -c",
    "tools/check-package.sh",
    "install.sh",
    "--version",
    "--check",
    "GS_LATEST_TAG",
    "Observed result:",
]

# Built from pieces so the public-tree check does not read this fixture as a
# real home directory.
PRIVATE = ["/Users" + "/", "/home" + "/", "C:\\", ".local/"]


def section(text, heading):
    """The lines from heading up to the next level-3 heading, or None."""
    lines = text.splitlines()
    start = next((i for i, line in enumerate(lines) if line.strip() == heading),
                 None)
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
        print(f"release-recovery-doc: missing {path}", file=sys.stderr)
        return 1
    body = section(path.read_text(), HEADING)
    if body is None:
        print(f"release-recovery-doc: missing section: {HEADING}",
              file=sys.stderr)
        return 1
    for phrase in REQUIRED:
        if phrase not in body:
            print(f"release-recovery-doc: missing required phrase: {phrase}",
                  file=sys.stderr)
            return 1
    for phrase in PRIVATE:
        if phrase in body:
            print(f"release-recovery-doc: private path present: {phrase}",
                  file=sys.stderr)
            return 1
    print("release-recovery-doc: recovery sequence, observed result and path "
          "hygiene match")
    return 0


if __name__ == "__main__":
    sys.exit(main(Path(sys.argv[1])))
