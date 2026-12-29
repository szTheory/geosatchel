"""Pin the push-to-main release train: trigger, jobs, release-please call,
package ref, exact five assets, release-ID upload, the re-download check, the
curated-notes body patch, the validation-gated publish, the published-byte
re-verification and the release record.

The train is the only place a public release is assembled, so a silent edit
that drops the release-created condition, packages the workflow head instead of
the release sha, weakens release-mode verification, uploads by tag instead of
release ID, skips the curated release notes, publishes outside the release
environment or an unvalidated draft, skips the published-byte re-hash, or drops
the README line or the record must fail here before the run.
"""
import json
import re
import subprocess
import sys
import tempfile
import textwrap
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
PLATFORM_LIMITS = ["macOS arm64", "flash persistence"]
NOTES_MARKER = "<!-- geosatchel-release-notes -->"
TEST_TAG = "v9.9.9"
README_LINE = ("curl -fsSL https://github.com/szTheory/geosatchel/"
               "releases/latest/download/install.sh | sh")
README_EXTRACT = (r"^curl -fsSL https://github\.com/szTheory/geosatchel/"
                  r"releases/latest/download/install\.sh \| sh$")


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


def composer_source(run_text):
    """The python3 heredoc embedded in the body-patch step, dedented."""
    lines = run_text.splitlines()
    for index, line in enumerate(lines):
        if "<<'PY'" in line:
            body = []
            for child in lines[index + 1:]:
                if child.strip() == "PY":
                    return textwrap.dedent("\n".join(body)) + "\n"
                body.append(child)
    raise AssertionError("the body-patch step has no python3 heredoc")


def compose(source, notes, changelog, marker=NOTES_MARKER):
    """Run the embedded composer against files in a throwaway directory."""
    with tempfile.TemporaryDirectory() as tmp:
        notes_path = Path(tmp) / "notes.md"
        body_path = Path(tmp) / "body.md"
        script_path = Path(tmp) / "compose.py"
        notes_path.write_text(notes, encoding="utf-8")
        body_path.write_text(changelog, encoding="utf-8")
        script_path.write_text(source, encoding="utf-8")
        return subprocess.run(
            [sys.executable, "-I", str(script_path), str(notes_path),
             str(body_path), marker, TEST_TAG],
            capture_output=True, text=True)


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
    for job_id in ("release-please", "package", "assemble", "publish", "verify"):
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
    for job_id in ("assemble", "publish", "verify"):
        value = field(found[job_id], "timeout-minutes")
        assert value is not None, (
            f"the {job_id} job must declare timeout-minutes")
        assert value.isdigit() and int(value) >= 5, (
            f"the {job_id} timeout {value!r} must be an integer of at least 5")
    text = (workflows / WORKFLOW).read_text()
    assert "https://github.com/szTheory/geosatchel/actions/runs/" in text, (
        "each measured timeout must cite the run URL it came from")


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
    assert "draft_tag" in block and "refusing to publish an untagged release" in block, (
        "assemble must refuse a draft whose tag_name is not the release tag")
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


def test_curated_notes_body():
    job = jobs(load(WORKFLOW))["assemble"]
    patch = step_run(job, "Prepend the curated release notes to the draft body")
    for phrase in (
            "docs/release-notes.md",
            'gh api "repos/$REPO/releases/$RELEASE_ID" --jq .body',
            "--method PATCH",
            "--input -",
            "python3 -I",
            NOTES_MARKER,
            "sys.exit(10)",
            '"macOS arm64"',
            '"flash persistence"'):
        assert phrase in patch, f"the body-patch step is missing {phrase!r}"
    assert "-f body" not in patch, (
        "the body must be sent as JSON on stdin, not with -f body=")
    assert "github.token" not in patch, (
        "the body patch must use the minted App token")

    notes = (root / "docs" / "release-notes.md").read_text(encoding="utf-8")
    changelog = ("## [0.21.0](https://example.test/compare)\n\n"
                 "### Features\n\n"
                 "* **41:** install with a receipt "
                 "([#15](https://example.test/15))\n")
    source = composer_source(patch)
    first = compose(source, notes, changelog)
    assert first.returncode == 0, first.stderr
    composed = json.loads(first.stdout)["body"]
    assert composed.startswith(notes.rstrip("\n")), (
        "the composed body must start with the curated notes")
    assert NOTES_MARKER in composed, (
        "the composed body must carry the idempotency marker")
    assert "\n\n---\n\n" in composed, (
        "the notes and changelog must be separated by a rule")
    assert composed.rstrip("\n").endswith(changelog.rstrip("\n")), (
        "the generated changelog must stay intact below the notes")
    for phrase in PLATFORM_LIMITS:
        assert phrase in composed, (
            f"the composed body is missing the limit {phrase!r}")

    assert json.loads(first.stdout)["tag_name"] == TEST_TAG, (
        "a release PATCH without tag_name renames the draft untagged-<sha>")
    assert "patched_tag" in patch, "the body patch must re-check the tag"

    again = compose(source, notes, composed)
    assert again.returncode == 10, (
        "a second pass over a composed body must be a no-op")
    assert again.stdout == "", (
        "the idempotent pass must emit no patch JSON")

    legacy = compose(source, notes,
                     notes.rstrip("\n") + "\n\n## Changelog\n\n* one\n")
    assert legacy.returncode == 10, (
        "a body already starting with the notes must not gain a second copy")


def test_publish():
    job = jobs(load(WORKFLOW))["publish"]
    block = "\n".join(job)
    assert field(job, "environment") == "release", (
        "publish must run in the release environment")
    for entry in (
            "GH_REPO: ${{ github.repository }}",
            "REPO: ${{ github.repository }}",
            "TAG: ${{ needs.release-please.outputs.tag }}",
            "RELEASE_ID: ${{ needs.release-please.outputs.id }}",
            "SHA: ${{ needs.release-please.outputs.sha }}"):
        assert entry in block, f"the publish job env is missing {entry!r}"
    assert "immutable: ${{ steps.immutability.outputs.immutable }}" in block, (
        "the publish job must expose the immutability proof as an output")
    mint = step_body(job, "Mint the GitHub App installation token")
    assert mint is not None, "the publish job has no token step"
    mint = "\n".join(mint)
    for phrase in ("app-id: ${{ secrets.RELEASE_PLEASE_APP_ID }}",
                   "private-key: ${{ secrets.RELEASE_PLEASE_APP_PRIVATE_KEY }}"):
        assert phrase in mint, f"the publish token step is missing {phrase!r}"
    pre = step_run(job, "Require a draft with exactly the five assets")
    for phrase in (".draft", ".prerelease", "true false"):
        assert phrase in pre, (
            f"the pre-publish check is missing {phrase!r}")
    for phrase in PLATFORM_LIMITS:
        assert phrase in pre, (
            f"the pre-publish check must require the platform limit {phrase!r}")
    assert "missing" in pre and "::error::" in pre, (
        "the pre-publish limit check must fail with a diagnostic naming what "
        "is missing")
    assert "draft_tag" in pre, "publish must refuse a draft with another tag"
    publish = step_run(job, "Publish the release")
    for phrase in ('-f tag_name="$TAG"', "-F draft=false", "-F prerelease=false",
                   "-f make_latest=true", "false false"):
        assert phrase in publish, (
            f"the publish step is missing {phrase!r}")
    latest = step_run(job, "Assert releases/latest resolves to the tag")
    for phrase in ("releases/latest", ".tag_name", "for "):
        assert phrase in latest, (
            f"the latest assertion is missing {phrase!r}")
    proof = step_run(job, "Prove immutability or record the fallback")
    for phrase in ("gh release verify", "immutable=true", "immutable=false"):
        assert phrase in proof, (
            f"the immutability step is missing {phrase!r}")


def test_verify():
    job = jobs(load(WORKFLOW))["verify"]
    block = "\n".join(job)
    for entry in (
            "GH_REPO: ${{ github.repository }}",
            "REPO: ${{ github.repository }}",
            "TAG: ${{ needs.release-please.outputs.tag }}",
            "RELEASE_ID: ${{ needs.release-please.outputs.id }}",
            "SHA: ${{ needs.release-please.outputs.sha }}"):
        assert entry in block, f"the verify job env is missing {entry!r}"
    mint = step_body(job, "Mint the GitHub App installation token")
    assert mint is not None, "the verify job has no token step"
    mint = "\n".join(mint)
    for phrase in ("app-id: ${{ secrets.RELEASE_PLEASE_APP_ID }}",
                   "private-key: ${{ secrets.RELEASE_PLEASE_APP_PRIVATE_KEY }}"):
        assert phrase in mint, f"the verify token step is missing {phrase!r}"
    for phrase in (
            "mkdir -p docs/releases", "gh release download", "sha256sum -c",
            "cmp tested/SHA256SUMS published/SHA256SUMS",
            "tools/check-package.sh", "README.md",
            "releases/latest/download/install.sh", "bash -o pipefail",
            "docs/releases/", "$TAG.md", "GITHUB_STEP_SUMMARY", "git push",
            "x-access-token", "needs.publish.outputs.immutable",
            "release-record/$TAG", "gh pr create", "gh pr merge",
            "--auto --squash", "--match-head-commit"):
        assert phrase in block, f"the verify job is missing {phrase!r}"
    record = step_run(job, "Write the release record")
    assert "<!-- geosatchel-release-notes -->" in record, (
        "the record must skip the curated notes when picking the change")
    assert "changelog=$(printf" in record, (
        "the record must derive the change from the changelog below the marker")
    for phrase in ("/Users/", ".local/"):
        assert phrase in record, (
            f"the record's private-path guard is missing {phrase!r}")
    limits = step_run(
        job, "Require the published body to carry the platform limits")
    for phrase in PLATFORM_LIMITS + ["::error::"]:
        assert phrase in limits, (
            f"the published-body limit check is missing {phrase!r}")
    guard = re.search(r"grep -Eq '([^']+)' \"docs/releases/\$TAG\.md\"", record)
    assert guard, "the record's private-path guard pattern is not extractable"
    pattern = guard.group(1)
    assert not re.search(pattern, "https://example.com/geosatchel"), (
        "the private-path guard must not treat a URL as a Windows path")
    assert re.search(pattern, "C:\\Users\\alice\\geosatchel"), (
        "the private-path guard must still catch a Windows drive path")


def test_readme_line():
    readme = (root / "README.md").read_text()
    assert README_LINE in readme, (
        "README.md must carry the exact install line")
    matches = re.findall(README_EXTRACT, readme, re.MULTILINE)
    assert len(matches) == 1, (
        f"the workflow's extraction regex matched {len(matches)} README lines")
    workflow = (workflows / WORKFLOW).read_text()
    assert README_EXTRACT in workflow, (
        "the verify job must extract the README line with the same regex")


def test_invoked():
    pattern = re.compile(
        r"^\s*run:\s*python3 -I tests/release-publish\.test\.py\b",
        re.MULTILINE)
    for name in ("build.yml", "ci.yml"):
        text = (workflows / name).read_text()
        assert pattern.search(text), (
            f"{name} must run tests/release-publish.test.py")
    cmake = (root / "CMakeLists.txt").read_text()
    assert "add_test(NAME release-publish" in cmake, (
        "CMakeLists.txt must register the release-publish test")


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


def test_docs(path):
    """The maintainer docs must record the publish train, environment and recovery."""
    assert path.is_file(), f"missing {path}"
    text = path.read_text()
    required = [
        "release-publish.yml",
        "environment: release",
        "no required reviewers",
        "immutable-releases",
        "gh release verify",
        "docs/releases/",
        "releases/latest/download/install.sh",
        "cleanup-tag",
        "gh release delete",
        "autorelease: pending",
        "Release-As",
        "Release train and publishing",
        "Release environment and immutability",
        "max(5, ceil(seconds * 1.5 / 60))",
    ]
    for phrase in required:
        assert phrase in text, (
            f"docs/maintainer-workflow.md is missing {phrase!r}")


def main():
    test_triggers()
    test_jobs()
    test_release_please()
    test_assemble()
    test_curated_notes_body()
    test_publish()
    test_verify()
    test_readme_line()
    test_invoked()
    test_package_ref()
    test_pinned_actions()
    test_docs(root / "docs" / "maintainer-workflow.md")
    print("release-publish: the draft train packages the release sha, "
          "validates exactly five assets, uploads by release ID, re-hashes "
          "the draft, publishes under the release environment and re-verifies "
          "the published bytes and README line")


if __name__ == "__main__":
    main()
