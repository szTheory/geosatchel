#!/usr/bin/env python3
"""Prove a release range carries exactly one releasable commit.

release-please derives the next version from the commit types on the default
branch: one `feat` bumps the minor, any `fix` would publish a patch, and a
visible type adds an unplanned changelog entry. This check runs before the
merge and again after it. It reads the hidden types from
.release-please-config.json so the gate follows the release train instead of a
second list that can drift from it.

Usage: release-commits.py [--release-as VERSION] BASE [HEAD]

Exit 2 on usage errors, 1 when a rule is violated, 0 when the range is clean.
"""

import json
import re
import subprocess
import sys
from pathlib import Path

DEFAULT_RELEASE_AS = "0.23.0"

CONVENTIONAL = re.compile(
    r"^(?P<type>[A-Za-z][A-Za-z0-9-]*)"
    r"(?:\((?P<scope>[^()]*)\))?"
    r"(?P<bang>!)?"
    r": (?P<description>.*)$")

# A type with nothing after the colon is still that type; git strips the
# trailing space, so a bare `feat:` must report an empty description rather
# than masquerade as a non-conventional subject.
BARE_TYPE = re.compile(
    r"^(?P<type>[A-Za-z][A-Za-z0-9-]*)"
    r"(?:\((?P<scope>[^()]*)\))?"
    r"(?P<bang>!)?:\s*$")

PRIVATE_PATH = re.compile(r"/Users/|/home/|\.local/|[A-Za-z]:[\\/]")

# The feat subject is player-facing. An internal symbol or a source path there
# would reach the changelog and the release body. `_` comes last so a more
# specific token wins the message.
INTERNAL_TOKENS = ("gs_", "0x", "src/", "tests/", "adapters/", "io[", "_")


def git(root, *args):
    return subprocess.run(
        ["git", "-C", str(root), *args], capture_output=True, text=True)


def usage(message):
    print(f"release-commits: {message}", file=sys.stderr)
    print(
        "usage: release-commits.py [--release-as VERSION] BASE [HEAD]",
        file=sys.stderr)
    return 2


def parse_args(argv):
    """Return (release_as, [BASE, HEAD?]) or raise ValueError with a message."""
    release_as = DEFAULT_RELEASE_AS
    positional = []
    index = 0
    while index < len(argv):
        arg = argv[index]
        if arg == "--release-as":
            index += 1
            if index >= len(argv):
                raise ValueError("missing value for --release-as")
            release_as = argv[index]
        elif arg.startswith("--release-as="):
            release_as = arg.split("=", 1)[1]
        elif arg.startswith("-"):
            raise ValueError(f"unknown option {arg}")
        else:
            positional.append(arg)
        index += 1
    if len(positional) not in (1, 2):
        raise ValueError("expected BASE and an optional HEAD")
    release_as = release_as.strip()
    if not release_as:
        raise ValueError("--release-as must not be empty")
    head = positional[1] if len(positional) == 2 else "HEAD"
    return release_as, positional[0], head


def normalize_version(value):
    value = value.strip()
    return value[1:] if value.startswith("v") else value


def release_as_footer(body):
    for line in body.splitlines():
        match = re.match(r"^Release-As:\s*(\S+)\s*$", line)
        if match:
            return match.group(1)
    return None


def hidden_types(root):
    """The types the release-please config hides from the changelog."""
    path = root / ".release-please-config.json"
    try:
        config = json.loads(path.read_text())
    except OSError as error:
        raise ValueError(f"cannot read {path}: {error}") from error
    except ValueError as error:
        raise ValueError(f"invalid JSON in {path}: {error}") from error
    sections = config.get("changelog-sections")
    if not isinstance(sections, list):
        raise ValueError(f"{path} has no changelog-sections list")
    hidden = set()
    for section in sections:
        if isinstance(section, dict) and section.get("hidden") is True:
            hidden.add(section.get("type"))
    hidden.discard(None)
    return hidden


def inspect(root, base, head, hidden, expected):
    """Return (inspected rows, feat count, violations) for BASE..HEAD."""
    log = git(root, "log", "--format=%H%x1f%P%x1f%s%x1f%b%x1e",
              f"{base}..{head}")
    if log.returncode != 0:
        raise ValueError(
            f"cannot list {base}..{head}: {log.stderr.strip()}")

    rows = []
    feats = []
    violations = []
    for record in log.stdout.split("\x1e"):
        record = record.strip("\n")
        if not record:
            continue
        full, parents, subject, body = record.split("\x1f", 3)
        # release-please ignores merge commits; so does this check.
        if len(parents.split()) > 1:
            continue
        short = full[:7]
        match = CONVENTIONAL.match(subject) or BARE_TYPE.match(subject)
        commit_type = match.group("type") if match else None
        rows.append((short, commit_type or "-", subject))

        if PRIVATE_PATH.search(subject):
            violations.append(
                f"subject names a private path: {short} {subject}")
        if commit_type is None:
            violations.append(
                f"subject is not a conventional commit: {short} {subject}")
            continue
        if commit_type == "fix":
            violations.append(f"fix commit present: {short} {subject}")
        elif commit_type != "feat" and commit_type not in hidden:
            violations.append(
                f"visible type '{commit_type}' is not hidden: {short} {subject}")
        if commit_type == "feat":
            feats.append((short, subject, body, match))

    if len(feats) != 1:
        violations.append(
            f"expected exactly one feat, found {len(feats)}")
    for short, subject, body, match in feats:
        if match.group("scope") is not None:
            violations.append(
                f"feat subject has a scope: {short} {subject}")
        if match.group("bang"):
            violations.append(
                f"feat subject has a breaking-change marker: {short} {subject}")
        description = match.groupdict().get("description") or ""
        if not description.strip():
            violations.append(
                f"feat subject has an empty description: {short} {subject}")
        else:
            for token in INTERNAL_TOKENS:
                if token in description:
                    violations.append(
                        f"feat subject names an internal symbol '{token}': "
                        f"{short} {subject}")
                    break
        found = release_as_footer(body)
        if found is None:
            violations.append(f"feat body has no Release-As footer: {short}")
        elif normalize_version(found) != normalize_version(expected):
            violations.append(
                f"feat body Release-As {found} != {expected}: {short}")
    return rows, len(feats), violations


def main(argv):
    try:
        expected, base, head = parse_args(argv)
    except ValueError as error:
        return usage(str(error))

    top = git(Path("."), "rev-parse", "--show-toplevel")
    if top.returncode != 0:
        print("release-commits: run inside a git checkout.", file=sys.stderr)
        return 2
    root = Path(top.stdout.strip())

    shallow = git(root, "rev-parse", "--is-shallow-repository")
    if shallow.stdout.strip() != "false":
        print(
            "release-commits: a full checkout is required "
            "(fetch-depth: 0).",
            file=sys.stderr)
        return 1

    for ref in (base, head):
        verify = git(root, "rev-parse", "--verify", "--quiet",
                     f"{ref}^{{commit}}")
        if verify.returncode != 0:
            print(
                f"release-commits: cannot resolve {ref} to a commit.",
                file=sys.stderr)
            return 2

    try:
        hidden = hidden_types(root)
        rows, feat_count, violations = inspect(
            root, base, head, hidden, expected)
    except ValueError as error:
        print(f"release-commits: {error}", file=sys.stderr)
        return 2

    for short, commit_type, subject in rows:
        print(f"{short} {commit_type} {subject}")
    hidden_count = sum(1 for _, commit_type, _ in rows
                       if commit_type in hidden)
    other_count = len(rows) - feat_count - hidden_count
    print(
        f"release-commits: {feat_count} feat, {hidden_count} hidden, "
        f"{other_count} other across {len(rows)} commit(s) in {base}..{head}")

    if violations:
        for violation in violations:
            print(f"release-commits: {violation}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
