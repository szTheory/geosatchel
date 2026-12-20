"""Prove the packager writes byte-identical version-free archives."""
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

tool_path = Path(sys.argv[1]).resolve()
template_path = Path(sys.argv[2]).resolve()
license_path = template_path.parent.parent / "LICENSE"

ZERO_COMMIT = "0" * 40
PLATFORM_CORES = {
    "linux-x86_64": "geosatchel_libretro.so",
    "macos-arm64": "geosatchel_libretro.dylib",
    "windows-x86_64": "geosatchel_libretro.dll",
}
LIBRETRO_HEADER = """/*!
 * libretro.h is a simple API for games and emulators.
 *
 * @paragraph LICENSE
 * The following license statement only applies to this libretro API header (libretro.h).
 *
 * Copyright (C) 2010-2024 The RetroArch team
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND.
 */

#ifndef LIBRETRO_H__
#define LIBRETRO_H__
#endif
"""


def load_tool():
    spec = importlib.util.spec_from_file_location("package_tool", tool_path)
    tool = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tool)
    return tool


def make_fixtures(root, platform):
    source = root / "source"
    build = root / "build"
    (source / "docs").mkdir(parents=True)
    (source / "version.txt").write_text("0.19.0\n")
    shutil.copyfile(license_path, source / "LICENSE")
    shutil.copyfile(template_path, source / "docs/package-readme.md.in")

    (build / "adapters/libretro/include").mkdir(parents=True)
    (build / "fixtures").mkdir(parents=True)
    (build / PLATFORM_CORES[platform]).write_bytes(
        f"core:{platform}\n".encode())
    (build / "adapters/libretro/geosatchel_libretro.info").write_text(
        'display_name = "geosatchel"\n')
    for name in ("geosatchel-boot.bios", "boot-witness.ngc",
                 "progress-witness.ngc"):
        (build / "fixtures" / name).write_bytes(f"fixture:{name}\n".encode())
    (build / "adapters/libretro/include/libretro.h").write_text(
        LIBRETRO_HEADER)
    return source, build


def run_tool(*arguments):
    environment = dict(os.environ)
    environment["GS_ALLOW_EXPORTED_SOURCE"] = "1"
    environment["GS_SOURCE_COMMIT"] = ZERO_COMMIT
    return subprocess.run(
        [sys.executable, "-I", str(tool_path), *arguments],
        capture_output=True, text=True, env=environment)


def test_platform(platform, root):
    source, build = make_fixtures(root, platform)
    first = root / "out-first"
    second = root / "out-second"
    archive = f"geosatchel-libretro-{platform}.tar.gz"

    for out in (first, second):
        done = run_tool("package", "--source", str(source), "--build",
                        str(build), "--platform", platform, "--out", str(out))
        assert done.returncode == 0, (
            f"{platform}: package exited {done.returncode}\n{done.stderr}")
        assert (out / archive).is_file(), f"{platform}: missing {archive}"

    first_bytes = (first / archive).read_bytes()
    second_bytes = (second / archive).read_bytes()
    assert first_bytes == second_bytes, (
        f"{platform}: repeat package produced different archive bytes")
    assert (first / "SHA256SUMS").read_bytes() == (
        second / "SHA256SUMS").read_bytes(), (
        f"{platform}: repeat package produced a different outer SHA256SUMS")
    assert "0.19.0" not in archive, (
        f"{platform}: archive name embeds a version: {archive}")

    done = run_tool("verify", "--out", str(first))
    assert done.returncode == 0, (
        f"{platform}: verify exited {done.returncode}\n{done.stderr}")
    return archive


def main():
    tool = load_tool()
    assert callable(getattr(tool, "write_archive", None)), (
        f"{tool_path}: write_archive is not importable")
    with tempfile.TemporaryDirectory(
            prefix="geosatchel-package-") as root:
        for platform in PLATFORM_CORES:
            test_platform(platform, Path(root) / platform)
    print("package: deterministic archives for three platforms")


if __name__ == "__main__":
    main()
