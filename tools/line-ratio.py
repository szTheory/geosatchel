#!/usr/bin/env python3
"""Count tracked source, verification and docs lines at a named commit.

    python3 -I tools/line-ratio.py
    python3 -I tools/line-ratio.py --repo . --commit <sha>

Files are enumerated with `git ls-files` (or `git ls-tree -r` at `--commit`),
so untracked files never count, and lines are counted with `splitlines()`, so a
file without a trailing newline is not undercounted. With `--commit` each file
is read through `git show <commit>:<path>`, so a working-tree edit cannot
change the recorded ratio. A tracked file deleted from the working tree is
counted as zero lines rather than aborting the default mode.

The category map is applied in this order; the first match wins:

verification: `tests/`, `.github/workflows/`, `.githooks/`, `tools/check*`,
  `tools/test-public-tree.sh`, `tools/libretro-probe.c`, `tools/package-check.c`,
  `tools/sweep.py`, `tools/line-ratio.py`, `tools/ci-budgets.py`,
  `tools/release-preflight.sh`
source: `src/`, `include/`, `adapters/`, `sdk/`, remaining `tools/*.c`,
  `tools/package-preview.sh`, `tools/package.py`, `CMakeLists.txt`, any
  `*/CMakeLists.txt`
docs: `docs/`, `README.md`, `AGENTS.md`, `CLAUDE.md`, `LICENSE`, any `*/README.md`
other: everything else

Verification is checked before source, so `tools/libretro-probe.c` counts as
verification rather than as a `tools/*.c` source file. With `--commit` the
first output line is `commit<TAB><full sha>`; without it the first line is
`worktree<TAB><HEAD sha>`, because the counts come from the working tree and
are not addressed by that commit. The following rows are
`category<TAB>files<TAB>lines<TAB>percent` for source, verification, docs and
other, then a `total` row. Percent is one decimal of the line share.
"""
import argparse
import subprocess
import sys
from pathlib import Path

CATEGORIES = ("source", "verification", "docs", "other")
VERIFICATION_PREFIXES = ("tests/", ".github/workflows/", ".githooks/")
VERIFICATION_TOOLS = frozenset({
    "tools/test-public-tree.sh", "tools/libretro-probe.c", "tools/package-check.c",
    "tools/sweep.py", "tools/line-ratio.py", "tools/ci-budgets.py",
    "tools/release-preflight.sh",
})
SOURCE_PREFIXES = ("src/", "include/", "adapters/", "sdk/")
SOURCE_TOOLS = frozenset({"tools/package-preview.sh", "tools/package.py"})
DOC_FILES = frozenset({"README.md", "AGENTS.md", "CLAUDE.md", "LICENSE"})


def category(path):
    """Classify a repository-relative path by the documented map and precedence."""
    if path.startswith(VERIFICATION_PREFIXES):
        return "verification"
    if path.startswith("tools/check") or path in VERIFICATION_TOOLS:
        return "verification"
    if path.startswith(SOURCE_PREFIXES):
        return "source"
    if path.startswith("tools/") and path.endswith(".c"):
        return "source"
    if path in SOURCE_TOOLS:
        return "source"
    if path == "CMakeLists.txt" or path.endswith("/CMakeLists.txt"):
        return "source"
    if path.startswith("docs/") or path in DOC_FILES or path.endswith("/README.md"):
        return "docs"
    return "other"


def resolve_commit(repo, commit):
    """The full SHA for `commit`, or HEAD when no commit was named."""
    revision = commit or "HEAD"
    done = subprocess.run(
        ["git", "-C", str(repo), "rev-parse", "--verify", f"{revision}^{{commit}}"],
        capture_output=True, check=True, text=True)
    return done.stdout.strip()


def tracked(repo, commit):
    """Repository-relative tracked paths at `commit`, or in the index if None."""
    cmd = (["git", "-C", str(repo), "ls-tree", "-r", "--name-only", "-z", commit]
           if commit else ["git", "-C", str(repo), "ls-files", "-z"])
    out = subprocess.run(cmd, capture_output=True, check=True).stdout
    return [name.decode() for name in out.split(b"\0") if name]


def read_file(repo, path, commit):
    """Bytes for `path` at `commit`, or from the working tree if None."""
    if commit:
        return subprocess.run(
            ["git", "-C", str(repo), "show", f"{commit}:{path}"],
            capture_output=True, check=True).stdout
    target = Path(repo) / path
    if not target.is_file():
        # `git ls-files` still lists a tracked file deleted from the working
        # tree. Count it as zero lines instead of aborting the measurement.
        return b""
    return target.read_bytes()


def counts(repo, commit):
    """Per-category [files, lines] over the tracked set."""
    totals = {name: [0, 0] for name in CATEGORIES}
    for path in tracked(repo, commit):
        entry = totals[category(path)]
        entry[0] += 1
        entry[1] += len(read_file(repo, path, commit).splitlines())
    return totals


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--repo", type=Path, default=Path("."),
                        help="git repository to count (default: .)")
    parser.add_argument("--commit", default=None,
                        help="count tracked files at this commit instead of the working tree")
    args = parser.parse_args()

    sha = resolve_commit(args.repo, args.commit)
    totals = counts(args.repo, sha if args.commit else None)
    total_files = sum(entry[0] for entry in totals.values())
    total_lines = sum(entry[1] for entry in totals.values())

    print(f"{'commit' if args.commit else 'worktree'}\t{sha}")
    for name in CATEGORIES:
        files, lines = totals[name]
        percent = 100 * lines / total_lines if total_lines else 0.0
        print(f"{name}\t{files}\t{lines}\t{percent:.1f}")
    percent = 100.0 if total_lines else 0.0
    print(f"total\t{total_files}\t{total_lines}\t{percent:.1f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
