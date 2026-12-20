"""Prove tools/release-preflight.sh against throwaway local bare remotes."""
import subprocess
import sys
import tempfile
from pathlib import Path

script = Path(sys.argv[1]).resolve()

# CI has no global identity and may sign by default, so every commit carries the
# same explicit identity the other throwaway-repo tests use.
GIT_IDENTITY = [
    "-c", "user.name=Test", "-c", "user.email=test@example.com",
    "-c", "commit.gpgsign=false",
]


def git(repo, *args):
    return subprocess.run(
        ["git", "-C", str(repo), *args], capture_output=True, text=True, check=True)


def commit(repo, name, text, message):
    (repo / name).write_text(text)
    git(repo, "add", name)
    git(repo, *GIT_IDENTITY, "commit", "-qm", message)
    return git(repo, "rev-parse", "HEAD").stdout.strip()


def preflight(repo, *args):
    return subprocess.run(
        [str(script), *args], cwd=str(repo), capture_output=True, text=True)


def build_clone(root):
    """A bare origin whose default branch is main, plus a clone of it."""
    origin = root / "origin.git"
    subprocess.run(
        ["git", "init", "--bare", "-q", "-b", "main", str(origin)], check=True)
    clone = root / "clone"
    subprocess.run(["git", "clone", "-q", str(origin), str(clone)], check=True)
    return clone


def test_pushed_commit_passes(clone):
    a = commit(clone, "a.txt", "a\n", "a")
    git(clone, "push", "-q", "origin", "main")
    done = preflight(clone, a)
    assert done.returncode == 0, (
        f"pushed A: rc={done.returncode} stderr={done.stderr!r}")
    assert "is pushed and contained in origin/main" in done.stdout, done.stdout
    return a


def test_unpushed_commit_fails(clone):
    b = commit(clone, "a.txt", "a\nb\n", "b")
    done = preflight(clone, b)
    assert done.returncode == 1, (
        f"unpushed B: rc={done.returncode} stderr={done.stderr!r}")
    assert "not an ancestor" in done.stderr, done.stderr
    return b


def test_ahead_local_main_fails(clone, a):
    # B is still unpushed, so local main is ahead of origin/main.
    done = preflight(clone, a)
    assert done.returncode == 1, (
        f"ahead main: rc={done.returncode} stderr={done.stderr!r}")
    assert "ahead" in done.stderr, done.stderr


def test_push_then_passes(clone, b):
    git(clone, "push", "-q", "origin", "main")
    done = preflight(clone, b)
    assert done.returncode == 0, (
        f"pushed B: rc={done.returncode} stderr={done.stderr!r}")


def test_divergent_commit_fails(clone):
    git(clone, "checkout", "-q", "-b", "divergent")
    c = commit(clone, "c.txt", "c\n", "c")
    done = preflight(clone, c)
    assert done.returncode == 1, (
        f"divergent C: rc={done.returncode} stderr={done.stderr!r}")
    assert "not an ancestor" in done.stderr, done.stderr


def test_absent_sha_fails(clone):
    absent = "0123456789abcdef0123456789abcdef01234567"
    done = preflight(clone, absent)
    assert done.returncode == 1, (
        f"absent sha: rc={done.returncode} stderr={done.stderr!r}")
    assert "not a local commit" in done.stderr, done.stderr


def test_malformed_input_exits_two(clone):
    for value in ("abc123", "0123456789abcdef0123456789abcdef0123456z"):
        done = preflight(clone, value)
        assert done.returncode == 2, (
            f"malformed {value!r}: rc={done.returncode} stderr={done.stderr!r}")
    done = preflight(clone)
    assert done.returncode == 2, (
        f"missing argument: rc={done.returncode} stderr={done.stderr!r}")


def main():
    if sys.platform == "win32":
        print("release-preflight: skipped on Windows (POSIX sh)")
        return
    with tempfile.TemporaryDirectory(prefix="geosatchel-release-preflight-") as root:
        clone = build_clone(Path(root))
        a = test_pushed_commit_passes(clone)
        b = test_unpushed_commit_fails(clone)
        test_ahead_local_main_fails(clone, a)
        test_push_then_passes(clone, b)
        test_divergent_commit_fails(clone)
        test_absent_sha_fails(clone)
        test_malformed_input_exits_two(clone)
    print("release-preflight: all cases passed")


if __name__ == "__main__":
    main()
