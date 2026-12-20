"""Prove every derived copy of the version agrees with the authored version.txt."""
import re
import shutil
import subprocess
import sys
import tempfile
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


def test_docs_version(docs_path, authored):
    lines = [line for line in docs_path.read_text().splitlines()
             if "x-release-please-version" in line]
    assert len(lines) == 1, (
        f"{docs_path}: expected one x-release-please-version line, got {len(lines)}")
    match = re.search(r"\d+\.\d+\.\d+", lines[0])
    assert match is not None, (
        f"{docs_path}: annotated line has no version: {lines[0]!r}")
    got = match.group(0)
    assert got == authored, (
        f"{docs_path}: annotated version {got!r} != {authored!r} from version.txt")


def test_packaging(script_path, authored):
    script = script_path.read_text()
    assert 'version=$(cat "$src/version.txt")' in script, (
        f'{script_path}: missing version=$(cat "$src/version.txt")')
    assert "version=%s" in script, f"{script_path}: missing version=%s"
    hardcoded = re.findall(r"\b\d+\.\d+\.\d+\b", script)
    assert hardcoded == [], (
        f"{script_path}: hardcoded semantic version(s) {hardcoded!r}; "
        "read version.txt instead")


def test_packaging_tool(path, authored):
    script = path.read_text()
    assert "version.txt" in script, (
        f"{path}: does not read version.txt")
    assert "SOURCE.txt" in script, (
        f"{path}: does not write SOURCE.txt")
    assert "version=" in script, (
        f"{path}: does not write a version= line into SOURCE.txt")
    hardcoded = re.findall(r"\b\d+\.\d+\.\d+\b", script)
    assert hardcoded == [], (
        f"{path}: hardcoded semantic version(s) {hardcoded!r}; "
        "read version.txt instead")


def check_raises(func, *args):
    try:
        func(*args)
    except AssertionError:
        return
    raise AssertionError(
        f"{func.__name__} did not reject the mutated copy: {args!r}")


def test_cmake_derivation(repo, mutated_authored):
    """Reconfigure the mutated copy and prove CMake reads version.txt.

    A hardcoded project(VERSION ...) or GS_VERSION would leave the configured
    PROJECT_VERSION and generated .info at the original value, so this case
    fails instead of passing on two copies of the same stale build.
    """
    cmake = shutil.which("cmake")
    assert cmake is not None, "cmake is required to prove the version derivation"
    build_dir = repo / "build-check"
    done = subprocess.run(
        [cmake, "-S", str(repo), "-B", str(build_dir),
         "-DGS_BUILD_LIBRETRO=OFF"],
        capture_output=True, text=True)
    assert done.returncode == 0, (
        f"cmake configure of the mutated copy failed: {done.stderr.strip()}")
    cache = (build_dir / "CMakeCache.txt").read_text()
    match = re.search(
        r"^CMAKE_PROJECT_VERSION:[A-Z]+=(.*)$", cache, re.MULTILINE)
    assert match is not None, "configured tree has no CMAKE_PROJECT_VERSION"
    got = match.group(1).strip()
    assert got == mutated_authored, (
        f"configured PROJECT_VERSION {got!r} != {mutated_authored!r} "
        "from version.txt")
    test_info_version(
        build_dir / "adapters/libretro/geosatchel_libretro.info", mutated_authored)


def copy_repo(repo_root, destination):
    def ignore(directory, names):
        return [name for name in names
                if name in (".git", ".planning", ".local")
                or name.startswith("build")]

    shutil.copytree(repo_root, destination, ignore=ignore)


def test_mutations(authored, authored_path, info_path, docs_path, script_path,
                   project_version, package_path):
    with tempfile.TemporaryDirectory(
            prefix="geosatchel-version-consistency-") as root:
        repo = Path(root) / "repo"
        copy_repo(authored_path.parent, repo)
        temp_authored_path = repo / "version.txt"
        temp_info_path = repo / "build/adapters/libretro/geosatchel_libretro.info"
        temp_info_path.parent.mkdir(parents=True)
        shutil.copyfile(info_path, temp_info_path)
        temp_docs_path = repo / "docs/maintainer-workflow.md"
        temp_script_path = repo / "tools/package-preview.sh"
        temp_package_path = repo / "tools/package.py"

        # Change only the authored copy: the derived CMake and .info copies must reject it.
        original_authored = temp_authored_path.read_text()
        temp_authored_path.write_text("9.9.9\n")
        mutated_authored = test_authored(temp_authored_path)
        check_raises(test_cmake_version, project_version, mutated_authored)
        check_raises(test_info_version, temp_info_path, mutated_authored)
        test_cmake_derivation(repo, mutated_authored)
        temp_authored_path.write_text(original_authored)

        # Change only the generated .info copy.
        original_info = temp_info_path.read_text()
        temp_info_path.write_text(re.sub(
            r'^display_version = ".*"$', 'display_version = "9.9.9"',
            original_info, count=1, flags=re.MULTILINE))
        check_raises(test_info_version, temp_info_path, authored)
        temp_info_path.write_text(original_info)

        # Change only the docs annotated line.
        original_docs = temp_docs_path.read_text()
        mutated_lines = []
        for line in original_docs.splitlines(keepends=True):
            if "x-release-please-version" in line:
                line = re.sub(r"\d+\.\d+\.\d+", "9.9.9", line, count=1)
            mutated_lines.append(line)
        temp_docs_path.write_text("".join(mutated_lines))
        check_raises(test_docs_version, temp_docs_path, authored)
        temp_docs_path.write_text(original_docs)

        # Change only the packaging copy: a hardcoded version must be rejected.
        original_script = temp_script_path.read_text()
        temp_script_path.write_text(original_script.replace(
            'version=$(cat "$src/version.txt")', "version=9.9.9", 1))
        check_raises(test_packaging, temp_script_path, authored)
        temp_script_path.write_text(original_script)

        # Change only the Python packager: a hardcoded version must be rejected.
        original_package = temp_package_path.read_text()
        temp_package_path.write_text(original_package.replace(
            "version = read_version(source)", 'version = "9.9.9"', 1))
        check_raises(test_packaging_tool, temp_package_path, authored)
        temp_package_path.write_text(original_package)


def main():
    authored_path = Path(sys.argv[1]).resolve()
    info_path = Path(sys.argv[2]).resolve()
    docs_path = Path(sys.argv[3]).resolve()
    script_path = Path(sys.argv[4]).resolve()
    probe_path = Path(sys.argv[5]).resolve()
    project_version = sys.argv[6]
    package_path = Path(sys.argv[7]).resolve()

    authored = test_authored(authored_path)
    test_cmake_version(project_version, authored)
    test_core_version(probe_path, authored)
    test_info_version(info_path, authored)
    test_docs_version(docs_path, authored)
    test_packaging(script_path, authored)
    test_packaging_tool(package_path, authored)
    test_mutations(authored, authored_path, info_path, docs_path, script_path,
                   project_version, package_path)
    print(f"version-consistency: {authored}")


if __name__ == "__main__":
    main()
