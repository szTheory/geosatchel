#!/usr/bin/env python3
"""Prove tools/release-commits.py against throwaway git repositories.

release-please derives the release from the commit types on the branch, so the
pre-merge gate must fail on every way the milestone could publish the wrong
version. Each rule gets its own failing range; one range proves the passing
shape, including a merge commit that must be ignored and a type that only the
config makes hidden, so a hardcoded list would fail here.
"""

import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

tool = Path(sys.argv[1]).resolve()

GIT_IDENTITY = [
    "-c", "user.name=Test", "-c", "user.email=test@example.com",
    "-c", "commit.gpgsign=false",
]

CONFIG = {
    "$schema": "https://raw.githubusercontent.com/googleapis/release-please/"
               "main/schemas/config.json",
    "release-type": "simple",
    "changelog-sections": [
        {"type": "feat", "section": "Features"},
        {"type": "fix", "section": "Bug Fixes"},
        {"type": "perf", "section": "Performance Improvements"},
        {"type": "revert", "section": "Reverts"},
        {"type": "docs", "section": "Documentation", "hidden": True},
        {"type": "chore", "section": "Miscellaneous Chores", "hidden": True},
        {"type": "ci", "section": "Continuous Integration", "hidden": True},
        {"type": "test", "section": "Tests", "hidden": True},
        {"type": "build", "section": "Build System", "hidden": True},
        {"type": "refactor", "section": "Code Refactoring", "hidden": True},
        {"type": "style", "section": "Styles", "hidden": True},
        # Not a type the real train uses: only the config makes it hidden.
        {"type": "noise", "section": "Noise", "hidden": True},
    ],
}


def git(repo, *args):
    return subprocess.run(
        ["git", "-C", str(repo), *args], capture_output=True, text=True,
        check=True)


def commit(repo, name, message, body=None):
    (repo / name).write_text(name + "\n")
    git(repo, "add", name)
    args = [*GIT_IDENTITY, "commit", "-qm", message]
    if body is not None:
        args += ["-m", body]
    git(repo, *args)
    return git(repo, "rev-parse", "HEAD").stdout.strip()


def commit_verbatim(repo, name, message):
    (repo / name).write_text(name + "\n")
    git(repo, "add", name)
    git(repo, *GIT_IDENTITY, "commit", "-q", "--cleanup=verbatim",
        "-m", message)
    return git(repo, "rev-parse", "HEAD").stdout.strip()


def run(repo, *args):
    return subprocess.run(
        [str(tool), *args], cwd=str(repo), capture_output=True, text=True)


def build_repo(root):
    repo = root / "repo"
    repo.mkdir()
    git(repo, "init", "-q", "-b", "main")
    (repo / ".release-please-config.json").write_text(json.dumps(CONFIG))
    git(repo, "add", ".release-please-config.json")
    git(repo, *GIT_IDENTITY, "commit", "-qm", "chore: base")
    base = git(repo, "rev-parse", "HEAD").stdout.strip()
    return repo, base


def start(repo, base, branch):
    git(repo, "checkout", "-q", "-B", branch, base)


def test_passing_range(repo, base):
    start(repo, base, "passing")
    commit(repo, "passing-test.txt", "test: prove the pending power-on case")
    # Only the config hides `noise`; a hardcoded list would reject it.
    commit(repo, "passing-noise.txt", "noise: a type the config hides")
    commit(repo, "passing-docs.txt", "docs: record the release")
    commit(repo, "passing-feat.txt",
           "feat: keep your console settings safe when you quit a game",
           "Release-As: 0.23.0")
    # A merge commit must be ignored, not counted as a second feat or a type.
    git(repo, "checkout", "-q", "-b", "side", "HEAD~1")
    commit(repo, "side.txt", "chore: side work")
    git(repo, "checkout", "-q", "passing")
    git(repo, *GIT_IDENTITY, "merge", "-q", "--no-ff",
        "-m", "Merge branch 'side'", "side")

    done = run(repo, base, "HEAD")
    assert done.returncode == 0, (
        f"passing: rc={done.returncode} stdout={done.stdout!r} "
        f"stderr={done.stderr!r}")
    assert "1 feat" in done.stdout, done.stdout
    assert "4 hidden" in done.stdout, done.stdout
    assert "feat: keep your console settings safe" in done.stdout, done.stdout
    assert "Merge branch" not in done.stdout, (
        "the merge commit must be skipped, not printed")
    inspected = [line for line in done.stdout.splitlines()
                 if re.match(r"^[0-9a-f]{7} \S+ ", line)]
    assert len(inspected) == 5, (
        f"expected 5 inspected commits (merge skipped), got {inspected}")


def expect_failure(repo, base, branch, commits, needle):
    start(repo, base, branch)
    for entry in commits:
        if len(entry) == 3:
            commit(repo, *entry)
        else:
            commit_verbatim(repo, *entry)
    done = run(repo, base, "HEAD")
    assert done.returncode == 1, (
        f"{branch}: rc={done.returncode} stdout={done.stdout!r} "
        f"stderr={done.stderr!r}")
    assert needle in done.stderr, (
        f"{branch}: expected {needle!r} in stderr, got {done.stderr!r}")


def test_two_feats(repo, base):
    expect_failure(repo, base, "two-feats", [
        ("a.txt", "feat: keep your settings safe", "Release-As: 0.23.0"),
        ("b.txt", "feat: also change something else", "Release-As: 0.23.0"),
    ], "expected exactly one feat, found 2")


def test_fix(repo, base):
    expect_failure(repo, base, "fix", [
        ("a.txt", "fix: repair the console save path"),
    ], "fix commit present")


def test_visible_type(repo, base):
    expect_failure(repo, base, "perf", [
        ("a.txt", "perf: speed the boot"),
    ], "visible type 'perf' is not hidden")


def test_scoped_feat(repo, base):
    expect_failure(repo, base, "scoped", [
        ("a.txt", "feat(core): keep your settings safe",
         "Release-As: 0.23.0"),
    ], "feat subject has a scope")


def test_breaking_marker(repo, base):
    expect_failure(repo, base, "bang", [
        ("a.txt", "feat!: keep your settings safe",
         "Release-As: 0.23.0"),
    ], "feat subject has a breaking-change marker")


def test_empty_description(repo, base):
    expect_failure(repo, base, "empty", [
        ("a.txt", "feat: "),
    ], "feat subject has an empty description")


def test_internal_symbol(repo, base):
    expect_failure(repo, base, "internal", [
        ("a.txt", "feat: cancel gs_power_off on quit",
         "Release-As: 0.23.0"),
    ], "feat subject names an internal symbol 'gs_'")


def test_missing_release_as(repo, base):
    expect_failure(repo, base, "no-release-as", [
        ("a.txt", "feat: keep your console settings safe"),
    ], "feat body has no Release-As footer")


def test_wrong_release_as(repo, base):
    expect_failure(repo, base, "wrong-release-as", [
        ("a.txt", "feat: keep your console settings safe",
         "Release-As: 0.22.1"),
    ], "feat body Release-As 0.22.1 != 0.23.0")


def test_private_path(repo, base):
    # Split the literal so the public-tree check does not read this fixture as
    # a real home directory; the subject built at runtime is the real thing.
    home = "/Users" + "/someone/settings"
    expect_failure(repo, base, "private", [
        ("a.txt", "docs: note " + home),
    ], "subject names a private path")


def test_zero_feats(repo, base):
    expect_failure(repo, base, "zero", [
        ("a.txt", "docs: nothing releasable"),
    ], "expected exactly one feat, found 0")


def test_release_as_override(repo, base):
    start(repo, base, "override")
    commit(repo, "a.txt", "feat: keep your console settings safe",
           "Release-As: 0.24.0")
    done = run(repo, "--release-as", "0.24.0", base, "HEAD")
    assert done.returncode == 0, (
        f"override: rc={done.returncode} stderr={done.stderr!r}")
    default = run(repo, base, "HEAD")
    assert default.returncode == 1, (
        f"default target must reject 0.24.0: rc={default.returncode}")
    assert "Release-As 0.24.0 != 0.23.0" in default.stderr, default.stderr


def test_usage_errors(repo):
    assert run(repo).returncode == 2, "no arguments must exit 2"
    assert run(repo, "a", "b", "c").returncode == 2, (
        "too many arguments must exit 2")
    assert run(repo, "--release-as").returncode == 2, (
        "a missing --release-as value must exit 2")
    assert run(repo, "--bogus", "HEAD").returncode == 2, (
        "an unknown option must exit 2")
    assert run(repo, "no-such-ref", "HEAD").returncode == 2, (
        "an unresolvable ref must exit 2")


def main():
    with tempfile.TemporaryDirectory(
            prefix="geosatchel-release-commits-") as root:
        repo, base = build_repo(Path(root))
        test_passing_range(repo, base)
        test_two_feats(repo, base)
        test_fix(repo, base)
        test_visible_type(repo, base)
        test_scoped_feat(repo, base)
        test_breaking_marker(repo, base)
        test_empty_description(repo, base)
        test_internal_symbol(repo, base)
        test_missing_release_as(repo, base)
        test_wrong_release_as(repo, base)
        test_private_path(repo, base)
        test_zero_feats(repo, base)
        test_release_as_override(repo, base)
        test_usage_errors(repo)
    print("release-commits: all cases passed")


if __name__ == "__main__":
    main()
