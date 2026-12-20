"""Prove the GLIBC, Windows CRT and macOS arch checks on captured output."""
import subprocess
import sys
import tempfile
from pathlib import Path

glibc_path, windows_path, macos_path = (
    Path(argument).resolve() for argument in sys.argv[1:4])

GLIBC_AT_FLOOR = """\
0000000000000000      DF *UND*\t0000000000000000  GLIBC_2.35 memcpy
0000000000000000  w   DF *UND*\t0000000000000000  GLIBC_2.2.5 __libc_start_main
"""
GLIBC_ABOVE_FLOOR = """\
0000000000000000      DF *UND*\t0000000000000000  GLIBC_2.38 memcpy
"""
GLIBC_ABSENT = "no dynamic symbol version here\n"

IMPORTS_STATIC = "KERNEL32.dll\nUSER32.dll\n"
IMPORTS_VCRUNTIME = "KERNEL32.dll\nVCRUNTIME140.dll\n"
IMPORTS_CRT = "KERNEL32.dll\napi-ms-win-crt-runtime-l1-1-0.dll\n"

ARCHS_ARM64 = "arm64\n"
ARCHS_X86_64 = "x86_64\n"
ARCHS_ARM64E = "arm64e\n"
ARCHS_UNIVERSAL = "x86_64 arm64\n"


def run(tool, *arguments):
    return subprocess.run(
        [sys.executable, "-I", str(tool), *arguments],
        capture_output=True, text=True)


def expect_pass(done, label):
    assert done.returncode == 0, (
        f"{label}: exited {done.returncode}\n{done.stderr}")


def expect_fail(done, label):
    assert done.returncode == 1, (
        f"{label}: exited {done.returncode}, expected 1\n{done.stderr}")
    assert done.stderr.strip(), f"{label}: no diagnostic on stderr"


def write(directory, name, text):
    path = directory / name
    path.write_text(text, encoding="utf-8")
    return path


def test_glibc(directory):
    floor = write(directory, "glibc-floor.txt", GLIBC_AT_FLOOR)
    above = write(directory, "glibc-above.txt", GLIBC_ABOVE_FLOOR)
    absent = write(directory, "glibc-absent.txt", GLIBC_ABSENT)

    expect_pass(run(glibc_path, "--symbols", str(floor), "--max", "2.35"),
                "glibc at 2.35")
    expect_fail(run(glibc_path, "--symbols", str(above), "--max", "2.35"),
                "glibc above 2.35")
    done = run(glibc_path, "--symbols", str(absent), "--max", "2.35")
    expect_pass(done, "glibc absent")
    assert "no GLIBC" in done.stdout, (
        f"glibc absent: no note in output\n{done.stdout}")


def test_windows(directory):
    static = write(directory, "imports-static.txt", IMPORTS_STATIC)
    vcruntime = write(directory, "imports-vcruntime.txt", IMPORTS_VCRUNTIME)
    crt = write(directory, "imports-crt.txt", IMPORTS_CRT)

    expect_pass(run(windows_path, "--imports", str(static)),
                "static CRT imports")
    expect_fail(run(windows_path, "--imports", str(vcruntime)),
                "VCRUNTIME import")
    expect_fail(run(windows_path, "--imports", str(crt)),
                "api-ms-win-crt import")

    core = directory / "core.dll"
    core.write_bytes(b"not a real core\n")
    expect_fail(run(windows_path, "--core", str(core),
                    "--linker", sys.executable),
                "non-zero linker exit")


def test_macos(directory):
    arm64 = write(directory, "archs-arm64.txt", ARCHS_ARM64)
    x86_64 = write(directory, "archs-x86_64.txt", ARCHS_X86_64)
    arm64e = write(directory, "archs-arm64e.txt", ARCHS_ARM64E)
    universal = write(directory, "archs-universal.txt", ARCHS_UNIVERSAL)

    expect_pass(run(macos_path, "--archs", str(arm64), "--expect", "arm64"),
                "arm64")
    expect_fail(run(macos_path, "--archs", str(x86_64), "--expect", "arm64"),
                "x86_64")
    expect_fail(run(macos_path, "--archs", str(arm64e), "--expect", "arm64"),
                "arm64e")
    expect_fail(run(macos_path, "--archs", str(universal), "--expect", "arm64"),
                "universal")


def test_usage():
    for tool in (glibc_path, windows_path, macos_path):
        done = run(tool)
        assert done.returncode == 2, (
            f"{tool.name}: no arguments exited {done.returncode}, "
            "expected 2")


def main():
    with tempfile.TemporaryDirectory(
            prefix="geosatchel-platform-checks-") as root:
        directory = Path(root)
        test_glibc(directory)
        test_windows(directory)
        test_macos(directory)
    test_usage()
    print("platform checks: glibc floor, static CRT and arm64 only")


if __name__ == "__main__":
    main()
