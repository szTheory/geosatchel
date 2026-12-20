"""Pin the release-please config, manifest and push workflow semantics."""
import json
import re
import subprocess
import sys
from pathlib import Path

version_path = Path(sys.argv[1]).resolve()
config_path = Path(sys.argv[2]).resolve()
manifest_path = Path(sys.argv[3]).resolve()
workflow_path = Path(sys.argv[4]).resolve()

HIDDEN_TYPES = {"docs", "chore", "ci", "test", "build", "refactor", "style"}
VISIBLE_TYPES = {"feat", "fix", "perf", "revert"}


def effective(config, key, default):
    """The package-level value wins over the top-level value, as release-please merges them."""
    return config["packages"]["."].get(key, config.get(key, default))


def test_config(config):
    package = config["packages"]["."]
    assert package["release-type"] == "simple", (
        f'packages["."].release-type = {package["release-type"]!r}, expected "simple"')
    assert package["package-name"] == "geosatchel", (
        f'packages["."].package-name = {package["package-name"]!r}, expected "geosatchel"')
    assert "package-name" not in config, "package-name belongs inside packages['.'], not top level"
    assert effective(config, "include-component-in-tag", True) is False, (
        "include-component-in-tag must resolve false or tags gain a component prefix")
    assert effective(config, "bump-minor-pre-major", False) is True, (
        "bump-minor-pre-major must resolve true so pre-1.0 breaking changes stay minor")
    assert "last-release-sha" not in config, (
        "last-release-sha would pin the changelog baseline forever; use bootstrap-sha")
    assert "release-as" not in config, (
        "release-as is deprecated; the Release-As commit footer carries the milestone cut")
    assert config["extra-files"] == ["docs/maintainer-workflow.md"], (
        f"extra-files = {config['extra-files']!r}, expected the docs annotation")
    sections = config["changelog-sections"]
    hidden = {section["type"] for section in sections if section.get("hidden")}
    visible = {section["type"] for section in sections if not section.get("hidden")}
    assert hidden == HIDDEN_TYPES, f"hidden changelog types = {sorted(hidden)}"
    assert VISIBLE_TYPES <= visible, f"visible changelog types = {sorted(visible)}"


def test_manifest(manifest, authored):
    assert manifest["."] == authored, (
        f'manifest["."] = {manifest["."]!r}, expected the authored {authored!r}')


def test_bootstrap(config):
    sha = config["bootstrap-sha"]
    assert re.fullmatch(r"[0-9a-f]{40}", sha), (
        f"bootstrap-sha = {sha!r}, expected 40 lowercase hexadecimal characters")
    root = version_path.parent
    shallow = subprocess.run(
        ["git", "-C", str(root), "rev-parse", "--is-shallow-repository"],
        capture_output=True, text=True, check=True).stdout.strip()
    assert shallow in ("true", "false"), f"is-shallow-repository = {shallow!r}"
    if shallow == "false":
        done = subprocess.run(
            ["git", "-C", str(root), "merge-base", "--is-ancestor", sha, "HEAD"],
            capture_output=True, text=True)
        assert done.returncode == 0, (
            f"bootstrap-sha {sha} is not an ancestor of HEAD: {done.stderr.strip()}")


def with_block(text):
    lines = text.splitlines()
    for index, line in enumerate(lines):
        if line.strip() != "with:":
            continue
        indent = len(line) - len(line.lstrip())
        block = []
        for following in lines[index + 1:]:
            if not following.strip():
                continue
            if len(following) - len(following.lstrip()) <= indent:
                break
            block.append(following)
        return block
    return None


def test_workflow(text):
    assert re.search(r"^\s*push:\s*$", text, re.MULTILINE), "workflow must trigger on push"
    assert "branches: [main]" in text, "push must target main"
    assert re.search(r"^\s*timeout-minutes:\s*\d+\s*$", text, re.MULTILINE), (
        "the job must declare timeout-minutes")
    uses = re.search(
        r"uses:\s*googleapis/release-please-action@([0-9a-f]{40})\s+#\s+v\S+",
        text)
    assert uses, (
        "release-please-action must be pinned to a full 40-hex SHA with a # vX.Y.Z comment")
    assert "config-file: .release-please-config.json" in text, (
        "the workflow must pass the dotfile config explicitly")
    assert "manifest-file: .release-please-manifest.json" in text, (
        "the workflow must pass the manifest explicitly")
    assert "skip-github-release: true" in text, (
        "Phase 36 must not be able to create a tag or release")
    block = with_block(text)
    assert block is not None, "the action step must have a with: block"
    assert not any(re.match(r"^\s*release-type:", line) for line in block), (
        "passing release-type to the action makes it ignore the config file")


def main():
    authored = version_path.read_text().strip()
    assert re.fullmatch(r"\d+\.\d+\.\d+", authored), (
        f"version.txt = {authored!r}, expected MAJOR.MINOR.PATCH")
    config = json.loads(config_path.read_text())
    manifest = json.loads(manifest_path.read_text())
    workflow = workflow_path.read_text()
    test_config(config)
    test_manifest(manifest, authored)
    test_bootstrap(config)
    test_workflow(workflow)
    print(f"release-config: {authored}")


if __name__ == "__main__":
    main()
