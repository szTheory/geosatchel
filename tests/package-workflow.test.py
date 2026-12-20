"""Pin the three-platform packaging workflow: jobs, flags, determinism, pins.

The packaging workflow is the only place the native archives are produced, so a
silent edit that drops a platform, the container, the determinism comparison,
a platform flag or an action pin must fail here before the build runs.
"""
import re
import sys
from pathlib import Path

root = Path(sys.argv[1]).resolve()
workflows = root / ".github" / "workflows"
JOB_IDS = ["linux", "macos", "windows"]


def indentation(line):
    return len(line) - len(line.lstrip())


def load(name):
    """Significant lines of a workflow file; blank and comment lines dropped."""
    path = workflows / name
    assert path.is_file(), f"missing {path}"
    return [line for line in path.read_text().splitlines()
            if line.strip() and not line.lstrip().startswith("#")]


def top_level_block(lines, key):
    """Children of a top-level `key:` mapping, or None when the key is absent."""
    for index, line in enumerate(lines):
        if indentation(line) != 0:
            continue
        stripped = line.strip()
        if stripped == f"{key}:":
            block = []
            for child in lines[index + 1:]:
                if indentation(child) == 0:
                    break
                block.append(child)
            return block
        if stripped.startswith(f"{key}:"):
            return []
    return None


def trigger_keys(lines):
    """The top-level trigger keys under `on:`."""
    block = top_level_block(lines, "on")
    assert block is not None, "workflow has no top-level on: mapping"
    keys = []
    for line in block:
        if indentation(line) == 2 and not line.strip().startswith("-"):
            match = re.match(r"([A-Za-z0-9_.-]+):", line.strip())
            if match:
                keys.append(match.group(1))
    return keys


def jobs(lines):
    """Map of job ID to its block lines under the top-level `jobs:` key."""
    block = top_level_block(lines, "jobs")
    assert block is not None, "workflow has no top-level jobs: mapping"
    found = {}
    current = None
    for line in block:
        if indentation(line) == 2 and not line.strip().startswith("-"):
            match = re.match(r"([A-Za-z0-9_.-]+):\s*$", line.strip())
            if match:
                current = match.group(1)
                found[current] = []
                continue
        if current is not None:
            found[current].append(line)
    return found


def field(job_lines, name):
    """The value of a job-level `name:` key (indented four spaces)."""
    prefix = "    " + name + ":"
    for line in job_lines:
        if line.startswith(prefix):
            return line[len(prefix):].strip()
    return None


def test_triggers():
    triggers = trigger_keys(load("package.yml"))
    assert triggers == ["workflow_call"], (
        f"package.yml triggers = {triggers}, expected exactly ['workflow_call']")


def test_permissions():
    lines = load("package.yml")
    block = top_level_block(lines, "permissions")
    assert block is not None, "package.yml has no top-level permissions:"
    assert "contents: read" in "\n".join(block), (
        "package.yml must request only contents: read")


def test_jobs():
    found = jobs(load("package.yml"))
    assert list(found) == JOB_IDS, (
        f"package.yml job ids = {list(found)}, expected {JOB_IDS}")
    for job_id in JOB_IDS:
        assert field(found[job_id], "timeout-minutes") is not None, (
            f"package.yml job {job_id} has no timeout-minutes")


def test_linux():
    block = "\n".join(jobs(load("package.yml"))["linux"])
    assert "container: ubuntu:22.04" in block, (
        "the linux job must run in the ubuntu:22.04 container")
    assert re.search(r"^\s*apt-get install\b.*\bmake\b", block, re.MULTILINE), (
        "the linux job must install make for the CMake generator")


def test_platform_flags():
    found = jobs(load("package.yml"))
    assert "CMAKE_OSX_ARCHITECTURES=arm64" in "\n".join(found["macos"]), (
        "the macos job must build arm64 only")
    assert "CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded" in "\n".join(
        found["windows"]), "the windows job must use the static CRT"


def test_each_job_packages_verifies_and_uploads():
    found = jobs(load("package.yml"))
    for job_id in JOB_IDS:
        block = "\n".join(found[job_id])
        assert "tools/package.py package" in block, (
            f"the {job_id} job must package with tools/package.py")
        assert "tools/package.py verify" in block, (
            f"the {job_id} job must verify with tools/package.py")
        assert re.search(r"uses:\s*actions/upload-artifact@[0-9a-f]{40}", block), (
            f"the {job_id} job must upload with actions/upload-artifact")
        assert re.search(r"if-no-files-found:\s*error", block), (
            f"the {job_id} job must fail when the archive is missing")


def test_determinism_comparison():
    found = jobs(load("package.yml"))
    for job_id in JOB_IDS:
        block = "\n".join(found[job_id])
        assert "SHA256SUMS" in block, (
            f"the {job_id} job must compare the two SHA256SUMS files")
        assert "$RUNNER_TEMP/repeat" in block or "RUNNER_TEMP/repeat" in block, (
            f"the {job_id} job must package a second time into RUNNER_TEMP/repeat")


def test_pinned_actions():
    for line in load("package.yml"):
        match = re.match(r"\s*(?:-\s+)?uses:\s*(\S+)(.*)$", line)
        if not match:
            continue
        reference, rest = match.groups()
        if reference.startswith("./"):
            continue
        assert re.fullmatch(r"[^@\s]+@[0-9a-f]{40}", reference), (
            f"package.yml: uses {reference!r} is not pinned to a 40-hex SHA")
        assert re.fullmatch(r"\s+#\s+v\S+", rest), (
            f"package.yml: uses {reference!r} has no '# vX.Y.Z' comment")


def test_preview_path():
    release = workflows / "release.yml"
    assert release.is_file(), f"missing {release}"
    assert "tools/package-preview.sh" in release.read_text(), (
        "release.yml must keep the tools/package-preview.sh preview path")
    assert (root / "tools" / "package-preview.sh").is_file(), (
        "tools/package-preview.sh must remain in the tree")


def cmake_glibc_default(root):
    """The configured GS_GLIBC_MAX default, read from its CMake definition."""
    text = (root / "CMakeLists.txt").read_text()
    match = re.search(r'set\(GS_GLIBC_MAX "([0-9]+(?:\.[0-9]+)+)"', text)
    assert match is not None, (
        'CMakeLists.txt has no set(GS_GLIBC_MAX "<version>") line')
    return match.group(1)


def test_docs(root):
    """The maintainer doc records the packaging contract and platform limits."""
    path = root / "docs" / "maintainer-workflow.md"
    assert path.is_file(), f"missing {path}"
    text = path.read_text()
    required = [
        "tools/package.py",
        "gs-package",
        "geosatchel-libretro-linux-x86_64.tar.gz",
        "geosatchel-libretro-macos-arm64.tar.gz",
        "geosatchel-libretro-windows-x86_64.tar.gz",
        "GS_GLIBC_MAX",
        "arm64",
        "static C runtime",
        "cartridge flash persistence",
        "install.sh",
        "release mode",
        "tools/package-preview.sh",
    ]
    for phrase in required:
        assert phrase in text, (
            f"docs/maintainer-workflow.md is missing {phrase!r}")
    baseline = cmake_glibc_default(root)
    assert baseline in text, (
        "docs/maintainer-workflow.md does not record the configured "
        f"GS_GLIBC_MAX {baseline!r}")
    assert "exactly `ci-gate`" in text, (
        "docs/maintainer-workflow.md lost the required-check phrase")
    release_please = [line for line in text.splitlines()
                      if "x-release-please-version" in line]
    assert len(release_please) == 1, (
        "docs/maintainer-workflow.md must keep exactly one "
        f"x-release-please-version line, got {len(release_please)}")


def test_release_notes(root):
    """The release-notes source states the limits and stays version-free."""
    path = root / "docs" / "release-notes.md"
    assert path.is_file(), f"missing {path}"
    text = path.read_text()
    required = [
        "arm64",
        "static C runtime",
        "cartridge flash persistence",
        "Ubuntu 22.04",
    ]
    for phrase in required:
        assert phrase in text, (
            f"docs/release-notes.md is missing {phrase!r}")
    baseline = cmake_glibc_default(root)
    assert baseline in text, (
        "docs/release-notes.md does not state the configured glibc floor "
        f"{baseline!r}")
    assert "@" not in text, (
        "docs/release-notes.md still carries an @ placeholder")
    assert not re.search(r"\bv\d+\.\d+\.\d+", text), (
        "docs/release-notes.md carries a project-version tag literal")


def main():
    test_triggers()
    test_permissions()
    test_jobs()
    test_linux()
    test_platform_flags()
    test_each_job_packages_verifies_and_uploads()
    test_determinism_comparison()
    test_pinned_actions()
    test_preview_path()
    test_docs(root)
    test_release_notes(root)
    print("package-workflow: three native packaging jobs with determinism, "
          "verification and upload, the packaging contract and the "
          "release-notes limits")


if __name__ == "__main__":
    main()
