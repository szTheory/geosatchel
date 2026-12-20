"""Pin the line-ratio category map and its commit-versus-working-tree counts."""
import importlib.util
import subprocess
import sys
import tempfile
from pathlib import Path

tool_path = Path(sys.argv[1]).resolve()

# path -> bytes. src/a.c deliberately has no trailing newline.
FIXTURES = {
    "src/a.c": b"a\nb\nc",
    "tests/b.py": b"x\ny\n",
    "docs/c.md": b"d\n",
    "README.md": b"r\n",
    ".gitignore": b"g\n",
    "tools/sweep.py": b"s1\ns2\n",
    "tools/check.sh": b"c1\nc2\n",
    "tools/libretro-probe.c": b"p1\np2\np3\np4\n",
    "sdk/web-player/index.html": b"h\n",
    "CMakeLists.txt": b"c\n",
}


def load_tool():
    spec = importlib.util.spec_from_file_location("line_ratio", tool_path)
    tool = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tool)
    return tool


def test_category(tool):
    cases = {
        "tests/b.py": "verification",
        "tools/check.sh": "verification",
        "tools/check-fuzz.sh": "verification",
        "tools/test-public-tree.sh": "verification",
        "tools/libretro-probe.c": "verification",
        "tools/package-check.c": "verification",
        "tools/sweep.py": "verification",
        "tools/line-ratio.py": "verification",
        "tools/ci-budgets.py": "verification",
        "tools/release-preflight.sh": "verification",
        "tools/check-glibc.py": "verification",
        "tools/check-windows-crt.py": "verification",
        "tools/check-macos-arch.py": "verification",
        ".github/workflows/build.yml": "verification",
        ".githooks/pre-commit": "verification",
        "src/a.c": "source",
        "include/geosatchel.h": "source",
        "adapters/libretro/libretro.c": "source",
        "sdk/web-player/index.html": "source",
        "tools/other.c": "source",
        "tools/package-preview.sh": "source",
        "tools/package.py": "source",
        "CMakeLists.txt": "source",
        "adapters/libretro/CMakeLists.txt": "source",
        "docs/c.md": "docs",
        "README.md": "docs",
        "AGENTS.md": "docs",
        "CLAUDE.md": "docs",
        "LICENSE": "docs",
        "tools/README.md": "docs",
        ".gitignore": "other",
    }
    for path, expected in cases.items():
        got = tool.category(path)
        assert got == expected, f"category({path!r}) = {got!r}, expected {expected!r}"


def build_repo(root):
    subprocess.run(["git", "init", "-q", "-b", "main", str(root)], check=True)
    for name, data in FIXTURES.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
    subprocess.run(["git", "-C", str(root), "add", "-A"], check=True)
    subprocess.run(
        ["git", "-C", str(root), "-c", "user.name=Test", "-c", "user.email=test@example.com",
         "-c", "commit.gpgsign=false", "commit", "-qm", "fixture"], check=True)
    done = subprocess.run(["git", "-C", str(root), "rev-parse", "HEAD"],
                          capture_output=True, check=True, text=True)
    return done.stdout.strip()


def run_tool(repo, *extra):
    return subprocess.run(
        [sys.executable, "-I", str(tool_path), "--repo", str(repo), *extra],
        capture_output=True, check=True, text=True)


def parse(output):
    lines = output.splitlines()
    field, sha = lines[0].split("\t")
    assert field in ("commit", "worktree"), f"first field = {field!r}"
    rows = {}
    for line in lines[1:]:
        name, files, count, percent = line.split("\t")
        rows[name] = (int(files), int(count), percent)
    return field, sha, rows


def test_counts(repo, sha):
    done = run_tool(repo, "--commit", "HEAD")
    field, got_sha, rows = parse(done.stdout)
    assert done.stdout.splitlines()[0] == f"commit\t{sha}", (
        f"first line = {done.stdout.splitlines()[0]!r}, expected commit\\t{sha}")
    assert field == "commit", f"--commit field = {field!r}"
    assert got_sha == sha, f"reported sha = {got_sha!r}, expected {sha!r}"
    assert rows["source"] == (3, 5, "27.8"), f"source = {rows['source']}"
    assert rows["verification"] == (4, 10, "55.6"), f"verification = {rows['verification']}"
    assert rows["docs"] == (2, 2, "11.1"), f"docs = {rows['docs']}"
    assert rows["other"] == (1, 1, "5.6"), f"other = {rows['other']}"
    assert rows["total"] == (10, 18, "100.0"), f"total = {rows['total']}"


def test_commit_versus_working_tree(repo, sha):
    # Extend the working tree to 10 lines; the commit must still report 3.
    (repo / "src/a.c").write_bytes(b"".join(f"l{i}\n".encode() for i in range(1, 11)))
    at_commit = run_tool(repo, "--commit", "HEAD")
    field, got_sha, rows = parse(at_commit.stdout)
    assert field == "commit", f"--commit field = {field!r}"
    assert got_sha == sha
    assert rows["source"] == (3, 5, "27.8"), (
        f"--commit HEAD source = {rows['source']}, expected the committed 3 files/5 lines")
    working = run_tool(repo)
    field, working_sha, rows = parse(working.stdout)
    assert field == "worktree", f"working-tree field = {field!r}, expected worktree"
    assert working_sha == sha
    assert rows["source"] == (3, 12, "48.0"), (
        f"working-tree source = {rows['source']}, expected 3 files/12 lines")


def test_deleted_working_tree_file(repo, sha):
    # git ls-files still lists tests/b.py after it is deleted from the working
    # tree; the default mode must count it as zero lines, not crash.
    (repo / "tests/b.py").unlink()
    working = run_tool(repo)
    field, working_sha, rows = parse(working.stdout)
    assert field == "worktree", f"working-tree field = {field!r}"
    assert working_sha == sha
    assert rows["verification"] == (4, 8, "34.8"), (
        f"deleted-file verification = {rows['verification']}, "
        "expected the tracked file with 0 lines")
    at_commit = run_tool(repo, "--commit", "HEAD")
    field, _, rows = parse(at_commit.stdout)
    assert field == "commit"
    assert rows["verification"] == (4, 10, "55.6"), (
        f"--commit HEAD verification = {rows['verification']}, expected 4 files/10 lines")


def main():
    tool = load_tool()
    test_category(tool)
    with tempfile.TemporaryDirectory(prefix="geosatchel-line-ratio-") as root:
        repo = Path(root)
        sha = build_repo(repo)
        test_counts(repo, sha)
        test_commit_versus_working_tree(repo, sha)
        test_deleted_working_tree_file(repo, sha)


if __name__ == "__main__":
    main()
