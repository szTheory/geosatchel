"""Prove every derived copy of the version agrees with the authored version.txt."""
import re
import subprocess
import sys
from pathlib import Path


def test_authored(path):
    lines = path.read_text().splitlines()
    assert len(lines) == 1, (
        f"{path}: expected one version line, got {len(lines)}: {lines!r}")
    authored = lines[0].strip()
    assert re.fullmatch(r"\d+\.\d+\.\d+", authored), (
        f"{path}: expected MAJOR.MINOR.PATCH, got {authored!r}")
    return authored


def test_cmake_version(project_version, authored):
    assert project_version == authored, (
        f"CMake PROJECT_VERSION {project_version!r} != {authored!r} from version.txt")


def test_core_version(probe, authored):
    done = subprocess.run([str(probe), authored], capture_output=True, text=True)
    assert done.returncode == 0, (
        f"{probe}: probe exited {done.returncode}: {done.stderr.strip()}")
    expected = f"version: {authored}"
    assert expected in done.stdout, (
        f"{probe}: expected {expected!r} in stdout, got {done.stdout!r}")


def test_info_version(info_path, authored):
    lines = info_path.read_text().splitlines()
    matches = [line for line in lines if line.startswith("display_version")]
    assert len(matches) == 1, (
        f"{info_path}: expected one display_version line, got {matches!r}")
    match = re.search(r'"([^"]*)"', matches[0])
    assert match is not None, (
        f"{info_path}: display_version line has no quoted value: {matches[0]!r}")
    got = match.group(1)
    assert got == authored, (
        f"{info_path}: display_version {got!r} != {authored!r} from version.txt")


def main():
    authored_path = Path(sys.argv[1]).resolve()
    info_path = Path(sys.argv[2]).resolve()
    docs_path = Path(sys.argv[3]).resolve()
    script_path = Path(sys.argv[4]).resolve()
    probe_path = Path(sys.argv[5]).resolve()
    project_version = sys.argv[6]

    authored = test_authored(authored_path)
    test_cmake_version(project_version, authored)
    test_core_version(probe_path, authored)
    test_info_version(info_path, authored)


if __name__ == "__main__":
    main()
