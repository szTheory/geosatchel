"""Prove the packager writes byte-identical archives and enforces its contract."""
import hashlib
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

tool_path = Path(sys.argv[1]).resolve()
template_path = Path(sys.argv[2]).resolve()
license_path = template_path.parent.parent / "LICENSE"

AUTHORED_VERSION = "0.19.0"
ZERO_COMMIT = "0" * 40
PLATFORM_CORES = {
    "linux-x86_64": "geosatchel_libretro.so",
    "macos-arm64": "geosatchel_libretro.dylib",
    "windows-x86_64": "geosatchel_libretro.dll",
}
ARCHIVES = tuple(
    f"geosatchel-libretro-{platform}.tar.gz" for platform in PLATFORM_CORES)
LIMIT_TEXT = {
    "linux-x86_64": ("2.35", "Ubuntu 22.04"),
    "macos-arm64": ("arm64", "Apple Silicon"),
    "windows-x86_64": ("static C runtime", "Visual C++ redistributable",
                       "cartridge flash persistence"),
}
INSTALL_SH = "#!/bin/sh\nset -eu\nprintf '%s\\n' 'geosatchel install fixture'\n"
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


def make_source(root):
    source = root / "source"
    (source / "docs").mkdir(parents=True)
    (source / "version.txt").write_text(AUTHORED_VERSION + "\n")
    shutil.copyfile(license_path, source / "LICENSE")
    shutil.copyfile(template_path, source / "docs/package-readme.md.in")
    return source


def make_build(root, platforms):
    build = root / "build"
    (build / "adapters/libretro/include").mkdir(parents=True)
    (build / "fixtures").mkdir(parents=True)
    for platform in platforms:
        (build / PLATFORM_CORES[platform]).write_bytes(
            f"core:{platform}\n".encode())
    (build / "adapters/libretro/geosatchel_libretro.info").write_text(
        'display_name = "geosatchel"\n')
    for name in ("geosatchel-boot.bios", "boot-witness.ngc",
                 "progress-witness.ngc"):
        (build / "fixtures" / name).write_bytes(f"fixture:{name}\n".encode())
    (build / "adapters/libretro/include/libretro.h").write_text(
        LIBRETRO_HEADER)
    return build


def make_fixtures(root, platforms):
    return make_source(root), make_build(root, platforms)


def run_tool(*arguments, extra_env=None):
    environment = dict(os.environ)
    environment["GS_ALLOW_EXPORTED_SOURCE"] = "1"
    environment["GS_SOURCE_COMMIT"] = ZERO_COMMIT
    if extra_env:
        environment.update(extra_env)
    return subprocess.run(
        [sys.executable, "-I", str(tool_path), *arguments],
        capture_output=True, text=True, env=environment)


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def expect_ok(done, label):
    assert done.returncode == 0, (
        f"{label}: exited {done.returncode}\n{done.stderr}")


def expect_fail(done, label, *fragments):
    assert done.returncode == 1, (
        f"{label}: exited {done.returncode}, expected 1\n{done.stderr}")
    assert done.stderr.strip(), f"{label}: no diagnostic on stderr"
    for fragment in fragments:
        assert fragment in done.stderr, (
            f"{label}: diagnostic lacks {fragment!r}\n{done.stderr}")


def package_platform(source, build, platform, out):
    done = run_tool("package", "--source", str(source), "--build", str(build),
                    "--platform", platform, "--out", str(out))
    expect_ok(done, f"package {platform}")
    return out / f"geosatchel-libretro-{platform}.tar.gz"


def write_release_sums(directory):
    names = sorted(
        name for name in (*ARCHIVES, "install.sh")
        if (directory / name).is_file())
    lines = [f"{sha256_file(directory / name)}  {name}" for name in names]
    (directory / "SHA256SUMS").write_text(
        "\n".join(lines) + "\n", encoding="utf-8")


def test_platform(platform, root):
    source, build = make_fixtures(root, (platform,))
    first = root / "out-first"
    second = root / "out-second"
    archive = f"geosatchel-libretro-{platform}.tar.gz"

    for out in (first, second):
        package_platform(source, build, platform, out)
        assert (out / archive).is_file(), f"{platform}: missing {archive}"

    first_bytes = (first / archive).read_bytes()
    second_bytes = (second / archive).read_bytes()
    assert first_bytes == second_bytes, (
        f"{platform}: repeat package produced different archive bytes")
    assert (first / "SHA256SUMS").read_bytes() == (
        second / "SHA256SUMS").read_bytes(), (
        f"{platform}: repeat package produced a different outer SHA256SUMS")
    assert AUTHORED_VERSION not in archive, (
        f"{platform}: archive name embeds a version: {archive}")

    expect_ok(run_tool("verify", "--out", str(first)),
              f"{platform}: package-mode verify")
    return archive


def test_allowlist(root):
    source, build = make_fixtures(root / "fixtures", tuple(PLATFORM_CORES))
    release = root / "release"
    for platform in PLATFORM_CORES:
        package_platform(source, build, platform, release)
    (release / "install.sh").write_text(INSTALL_SH)
    write_release_sums(release)
    expect_ok(run_tool("verify", "--out", str(release), "--assets", "release"),
              "release baseline")

    def mutate(name, apply):
        copy = root / name
        shutil.copytree(release, copy)
        apply(copy)
        return copy

    missing_archive = mutate(
        "missing-archive", lambda copy: (copy / ARCHIVES[0]).unlink())
    expect_fail(
        run_tool("verify", "--out", str(missing_archive), "--assets", "release"),
        "missing archive", "missing", "release assets mismatch")

    extra_asset = mutate(
        "extra-asset",
        lambda copy: (copy / "extra.txt").write_text("extra\n"))
    expect_fail(
        run_tool("verify", "--out", str(extra_asset), "--assets", "release"),
        "extra asset", "extra", "release assets mismatch")

    renamed_archive = mutate(
        "renamed-archive",
        lambda copy: (copy / ARCHIVES[1]).rename(
            copy / "geosatchel-libretro-unknown.tar.gz"))
    expect_fail(
        run_tool("verify", "--out", str(renamed_archive), "--assets", "release"),
        "renamed archive", "missing", "extra")

    zero_byte_archive = mutate(
        "zero-byte-archive", lambda copy: (copy / ARCHIVES[2]).write_bytes(b""))
    expect_fail(
        run_tool("verify", "--out", str(zero_byte_archive),
                 "--assets", "release"),
        "zero-byte archive", "zero-byte asset")

    missing_install = mutate(
        "missing-install", lambda copy: (copy / "install.sh").unlink())
    expect_fail(
        run_tool("verify", "--out", str(missing_install), "--assets", "release"),
        "missing install.sh", "missing", "release assets mismatch")

    single = root / "single"
    package_platform(source, build, "linux-x86_64", single)
    expect_ok(run_tool("verify", "--out", str(single)),
              "package mode accepts one archive")
    (single / "extra.txt").write_text("extra\n")
    expect_fail(run_tool("verify", "--out", str(single)),
                "package mode rejects an extra file", "unexpected asset")
    return source, build, release


def tamper_inner_archive(tool, directory, archive, work):
    stem = archive[:-len(".tar.gz")]
    with tarfile.open(directory / archive, "r:gz") as tar:
        contents = {}
        for member in tar.getmembers():
            if not member.isfile():
                continue
            handle = tar.extractfile(member)
            assert handle is not None, f"cannot read member {member.name!r}"
            contents[member.name] = handle.read()

    target = f"{stem}/boot-witness.ngc"
    assert target in contents, f"missing staged member {target!r}"
    contents[target] += b"tampered\n"

    lines = []
    for name in sorted(contents):
        if name == f"{stem}/SHA256SUMS":
            continue
        leaf = name.split("/", 1)[1]
        if name == target:
            digest = "0" * 64
        else:
            digest = hashlib.sha256(contents[name]).hexdigest()
        lines.append(f"{digest}  {leaf}")
    contents[f"{stem}/SHA256SUMS"] = ("\n".join(lines) + "\n").encode()

    stage = work / stem
    stage.mkdir(parents=True)
    for name, content in contents.items():
        (stage / name.split("/", 1)[1]).write_bytes(content)
    (directory / archive).write_bytes(tool.write_archive(stage, stem))


def test_checksums(root, tool, release):
    baseline = root / "baseline"
    shutil.copytree(release, baseline)
    expect_ok(run_tool("verify", "--out", str(baseline), "--assets", "release"),
              "untouched release directory")

    outer = root / "outer"
    shutil.copytree(release, outer)
    lines = []
    for line in (outer / "SHA256SUMS").read_text(encoding="utf-8").splitlines():
        digest, name = line.split("  ", 1)
        if name == ARCHIVES[0]:
            digest = "0" * 64
        lines.append(f"{digest}  {name}")
    (outer / "SHA256SUMS").write_text(
        "\n".join(lines) + "\n", encoding="utf-8")
    expect_fail(run_tool("verify", "--out", str(outer), "--assets", "release"),
                "tampered outer digest", "digest mismatch")

    inner = root / "inner"
    shutil.copytree(release, inner)
    tamper_inner_archive(tool, inner, ARCHIVES[0], root / "inner-stage")
    write_release_sums(inner)
    expect_fail(run_tool("verify", "--out", str(inner), "--assets", "release"),
                "tampered inner digest", "inner SHA256SUMS digest mismatch")


def make_dirty_source(root):
    source = make_source(root)
    subprocess.run(["git", "init", "-q", "-b", "main", str(source)],
                   check=True)
    subprocess.run(["git", "-C", str(source), "add", "-A"], check=True)
    subprocess.run(
        ["git", "-C", str(source), "-c", "user.name=Test",
         "-c", "user.email=test@example.com", "-c", "commit.gpgsign=false",
         "commit", "-qm", "fixture"], check=True)
    with (source / "docs/package-readme.md.in").open("a") as handle:
        handle.write("\n<!-- dirty -->\n")
    return source


def test_dirty(root, build, release):
    dirty_source = make_dirty_source(root / "source")
    dirty_out = root / "out"
    done = run_tool(
        "package", "--source", str(dirty_source), "--build", str(build),
        "--platform", "linux-x86_64", "--out", str(dirty_out),
        extra_env={"GS_ALLOW_DIRTY_SOURCE": "1"})
    expect_ok(done, "package a dirty source")

    archive = "geosatchel-libretro-linux-x86_64.tar.gz"
    assert (dirty_out / archive).is_file(), f"missing dirty archive {archive}"
    expect_ok(run_tool("verify", "--out", str(dirty_out)),
              "package mode accepts a dirty archive alone")

    complete = root / "release"
    shutil.copytree(release, complete)
    shutil.copyfile(dirty_out / archive, complete / archive)
    write_release_sums(complete)
    done = run_tool("verify", "--out", str(complete), "--assets", "release")
    expect_fail(done, "release mode rejects a dirty archive", archive,
                "dirty=true")


def test_readmes(release):
    for platform, core in PLATFORM_CORES.items():
        archive = f"geosatchel-libretro-{platform}.tar.gz"
        with tarfile.open(release / archive, "r:gz") as tar:
            stem = archive[:-len(".tar.gz")]
            readme = tar.extractfile(f"{stem}/README.md").read().decode("utf-8")
            source_text = tar.extractfile(
                f"{stem}/SOURCE.txt").read().decode("utf-8")
        for fragment in (AUTHORED_VERSION, platform, core,
                         *LIMIT_TEXT[platform]):
            assert fragment.lower() in readme.lower(), (
                f"{platform}: README lacks {fragment!r}")
        assert "@" not in readme, (
            f"{platform}: README kept a template placeholder")
        assert f"version={AUTHORED_VERSION}" in source_text, (
            f"{platform}: SOURCE.txt lacks the authored version")
        assert re.search(r"^source_commit=[0-9a-f]{40}$", source_text,
                         re.MULTILINE), (
            f"{platform}: SOURCE.txt lacks a forty-hex source_commit")
        assert f"platform={platform}" in source_text, (
            f"{platform}: SOURCE.txt lacks the platform id")


def main():
    tool = load_tool()
    assert callable(getattr(tool, "write_archive", None)), (
        f"{tool_path}: write_archive is not importable")
    with tempfile.TemporaryDirectory(
            prefix="geosatchel-package-") as root:
        root = Path(root)
        for platform in PLATFORM_CORES:
            test_platform(platform, root / "determinism" / platform)
        source, build, release = test_allowlist(root / "allowlist")
        test_checksums(root / "checksums", tool, release)
        test_dirty(root / "dirty", build, release)
        test_readmes(release)
    print("package: deterministic archives, allowlist, checksums, "
          "provenance and README limits")


if __name__ == "__main__":
    main()
