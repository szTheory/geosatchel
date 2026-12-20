"""Pin the push-to-main draft train: trigger, jobs, release-please call,
package ref, exact five assets, release-ID upload and the re-download check.

The train is the only place a public release is assembled, so a silent edit
that drops the release-created condition, packages the workflow head instead of
the release sha, weakens release-mode verification, uploads by tag instead of
release ID, or stops re-hashing the draft must fail here before the run.
"""
import re
import sys
from pathlib import Path

root = Path(sys.argv[1]).resolve()
workflows = root / ".github" / "workflows"

WORKFLOW = "release-publish.yml"
PACKAGE = "package.yml"
RELEASE_PLEASE = "release-please.yml"
ASSETS = [
    "geosatchel-libretro-linux-x86_64.tar.gz",
    "geosatchel-libretro-macos-arm64.tar.gz",
    "geosatchel-libretro-windows-x86_64.tar.gz",
    "install.sh",
    "SHA256SUMS",
]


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


def top_level_key_value(lines, key):
    """Mapping of a top-level block's direct children to their values."""
    block = top_level_block(lines, key)
    assert block is not None, f"missing top-level {key}:"
    found = {}
    for line in block:
        if indentation(line) != 2 or line.strip().startswith("-"):
            continue
        name, separator, value = line.strip().partition(":")
        if separator:
            found[name] = value.strip()
    return found


def nested_block(lines, parent_key, child_key):
    """Children of `child_key:` nested inside the top-level `parent_key:` mapping."""
    parent = top_level_block(lines, parent_key)
    assert parent is not None, f"missing top-level {parent_key}:"
    for index, line in enumerate(parent):
        if indentation(line) == 2 and line.strip() == f"{child_key}:":
            block = []
            for child in parent[index + 1:]:
                if indentation(child) <= 2:
                    break
                block.append(child)
            return block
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


def step_body(job_lines, step_name):
    """Significant lines of a named step inside a job block."""
    marker = "- name: " + step_name
    for index, line in enumerate(job_lines):
        if line.strip() != marker:
            continue
        base = indentation(line)
        body = []
        for child in job_lines[index + 1:]:
            if indentation(child) <= base and child.lstrip().startswith("- "):
                break
            body.append(child)
        return body
    return None


def step_run(job_lines, step_name):
    """The run script of a named step, whether inline or a block scalar."""
    body = step_body(job_lines, step_name)
    assert body is not None, f"missing step {step_name!r}"
    for index, line in enumerate(body):
        match = re.match(r"\s*run:\s*(.*)$", line)
        if match is None:
            continue
        value = match.group(1).strip()
        if value and value != "|":
            return value
        return "\n".join(body[index + 1:])
    raise AssertionError(f"step {step_name!r} has no run")


def test_triggers():
    lines = load(WORKFLOW)
    triggers = trigger_keys(lines)
    assert triggers == ["push"], (
        f"{WORKFLOW} triggers = {triggers}, expected exactly ['push']")
    push = "\n".join(nested_block(lines, "on", "push") or [])
    assert "branches: [main]" in push, (
        "the train must trigger only on pushes to main")
    concurrency = top_level_key_value(lines, "concurrency")
    assert concurrency.get("group") == "release-publish", (
        "the train must be serialized by the release-publish group")
    assert concurrency.get("cancel-in-progress") == "false", (
        "the train must not cancel an in-flight release")


def test_jobs():
    found = jobs(load(WORKFLOW))
    for job_id in ("release-please", "package", "assemble"):
        assert job_id in found, f"{WORKFLOW} is missing the {job_id} job"
    release_please = found["release-please"]
    assert field(release_please, "uses") == \
        "./.github/workflows/release-please.yml", (
        "release-please must be the local reusable workflow call")
    assert field(release_please, "secrets") == "inherit", (
        "the release-please call must inherit the App secrets")
    assert field(release_please, "timeout-minutes") is None, (
        "a reusable-workflow call cannot carry a job timeout")
    package = found["package"]
    assert field(package, "uses") == "./.github/workflows/package.yml", (
        "package must be the local reusable workflow call")
    assert field(package, "timeout-minutes") is None, (
        "a reusable-workflow call cannot carry a job timeout")
    assert field(found["assemble"], "timeout-minutes") is not None, (
        "the assemble job must declare timeout-minutes")


def test_release_please():
    text = (workflows / WORKFLOW).read_text()
    assert "googleapis/release-please-action" not in text, (
        "the train must not duplicate the release-please action; it inherits "
        "the reusable call's secrets")
    job = "\n".join(jobs(load(WORKFLOW))["release-please"])
    assert "RELEASE_PLEASE_APP_PRIVATE_KEY" not in job, (
        "the release-please job must not handle the App private key itself")

    reusable = load(RELEASE_PLEASE)
    assert trigger_keys(reusable) == ["workflow_call"], (
        "release-please.yml must be reusable with no direct trigger")
    call = "\n".join(nested_block(reusable, "on", "workflow_call") or [])
    assert "outputs:" in call, (
        "release-please.yml must declare workflow_call outputs")
    for output in ("released", "tag", "sha", "id"):
        assert re.search(rf"^\s+{output}:\s*$", call, re.MULTILINE), (
            f"release-please.yml must expose the {output} output")
    reusable_text = (workflows / RELEASE_PLEASE).read_text()
    required = [
        "googleapis/release-please-action@"
        "27f1e904f8f8f51ba798e71484ab92895a74d0dc # v5.0.4",
        "token: ${{ steps.app-token.outputs.token }}",
        "config-file: .release-please-config.json",
        "manifest-file: .release-please-manifest.json",
    ]
    for phrase in required:
        assert phrase in reusable_text, (
            f"{RELEASE_PLEASE} is missing {phrase!r}")
    assert "skip-github-release" not in reusable_text, (
        "release-please must create the draft release")

    package = "\n".join(jobs(load(WORKFLOW))["package"])
    assert "needs.release-please.outputs.released == 'true'" in package, (
        "packaging must wait for a created release")
    assert "ref: ${{ needs.release-please.outputs.sha }}" in package, (
        "packaging must run at the release-please sha")


def test_assemble():
    job = jobs(load(WORKFLOW))["assemble"]
    block = "\n".join(job)
    for asset in ASSETS:
        assert asset in block, f"the assemble job is missing {asset!r}"
    verify = step_run(job, "Verify the release assets")
    assert "python3 -I tools/package.py verify --out dist --assets release" \
        in verify, "the assembled directory must be verified in release mode"
    upload = step_run(job, "Upload the five assets by release ID")
    for phrase in ("releases/$RELEASE_ID/assets", "--input",
                   "Content-Type: application/octet-stream", "upload_url"):
        assert phrase in upload, f"the upload step is missing {phrase!r}"
    assert "gh release upload" not in upload, (
        "the upload must address the draft by release ID, not by tag")
    assertion = step_run(job, "Assert the draft carries exactly the five assets")
    assert ".name" in assertion and "size" in assertion, (
        "the draft asset list must be read back by name and size")
    redownload = step_run(job, "Re-download the draft and re-hash every asset")
    assert "gh release download" in redownload, (
        "the draft must be re-downloaded")
    assert "sha256sum -c" in redownload, (
        "the re-downloaded draft must be re-hashed against the tested digests")
    assert "release-tested-digests" in block, (
        "the tested SHA256SUMS must be preserved as an artifact")
    for entry in (
            "GH_REPO: ${{ github.repository }}",
            "REPO: ${{ github.repository }}",
            "RELEASE_ID: ${{ needs.release-please.outputs.id }}",
            "TAG: ${{ needs.release-please.outputs.tag }}",
            "SHA: ${{ needs.release-please.outputs.sha }}"):
        assert entry in block, f"the assemble job env is missing {entry!r}"


def test_package_ref():
    text = (workflows / PACKAGE).read_text()
    call = "\n".join(nested_block(load(PACKAGE), "on", "workflow_call") or [])
    assert "inputs:" in call, "package.yml must declare workflow_call inputs"
    assert re.search(r"^\s+ref:\s*$", call, re.MULTILINE), (
        "package.yml must declare the ref input")
    assert "required: false" in call, "the ref input must be optional"
    assert text.count("ref: ${{ inputs.ref }}") == 3, (
        "all three checkouts must take the ref input")


def test_pinned_actions():
    for line in load(WORKFLOW):
        match = re.match(r"\s*(?:-\s+)?uses:\s*(\S+)(.*)$", line)
        if not match:
            continue
        reference, rest = match.groups()
        if reference.startswith("./"):
            continue
        assert re.fullmatch(r"[^@\s]+@[0-9a-f]{40}", reference), (
            f"{WORKFLOW}: uses {reference!r} is not pinned to a 40-hex SHA")
        assert re.fullmatch(r"\s+#\s+v\S+", rest), (
            f"{WORKFLOW}: uses {reference!r} has no '# vX.Y.Z' comment")


def main():
    test_triggers()
    test_jobs()
    test_release_please()
    test_assemble()
    test_package_ref()
    test_pinned_actions()
    print("release-publish: the draft train packages the release sha, "
          "validates exactly five assets, uploads by release ID and re-hashes "
          "the draft")


if __name__ == "__main__":
    main()
