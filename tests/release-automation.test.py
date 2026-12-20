"""Pin the release PR automation: trigger, filter, exact-SHA gate, tag skip and merge."""
import re
import sys
from pathlib import Path

root = Path(sys.argv[1]).resolve()
workflows = root / ".github" / "workflows"

WORKFLOW = "release-pr-automation.yml"
RELEASE_PLEASE = "release-please.yml"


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
    assert triggers == ["workflow_run", "pull_request"], (
        f"{WORKFLOW} triggers = {triggers}, "
        "expected exactly ['workflow_run', 'pull_request']")
    completed = "\n".join(nested_block(lines, "on", "workflow_run") or [])
    assert 'workflows: ["CI gate"]' in completed, (
        "workflow_run must watch exactly the 'CI gate' workflow")
    assert "types: [completed]" in completed, (
        "workflow_run must trigger only when the gate completes")
    armed = "\n".join(nested_block(lines, "on", "pull_request") or [])
    assert "labeled" in armed, "pull_request must trigger on labeled"
    assert "ready_for_review" in armed, (
        "pull_request must trigger on ready_for_review")


def test_structure():
    text = (workflows / WORKFLOW).read_text()
    required = [
        "release-please--",
        "check-runs",
        "ci-gate",
        "github-actions",
        "completed",
        "success",
        "--match-head-commit",
        "chore(main): release",
        "git/ref/tags",
        "GH_REPO",
        "actions/create-github-app-token@"
        "acaece7d8da19e4b5d04e168913c70a76932682e # v3.5.0",
        "app-id: ${{ secrets.RELEASE_PLEASE_APP_ID }}",
        "private-key: ${{ secrets.RELEASE_PLEASE_APP_PRIVATE_KEY }}",
        "id: app-token",
        "steps.app-token.outputs.token",
    ]
    for phrase in required:
        assert phrase in text, f"{WORKFLOW} is missing {phrase!r}"
    assert "RELEASE_PLEASE_TOKEN" not in text, (
        "the workflow must mint the App token per run, not use a stored token")
    for forbidden in ("contents: write", "pull-requests: write", "issues: write"):
        assert forbidden not in text, (
            f"the workflow token must stay read-only; found {forbidden!r}")


def test_candidate_step():
    job = jobs(load(WORKFLOW))["merge"]
    run = step_run(job, "Resolve the release pull request and skip a tagged release")
    assert "pull_request" in run, (
        "the candidate step must branch on the pull_request event")
    assert "git/ref/tags" in run, (
        "the candidate step must check the release tag for both trigger paths")


def test_gate_step():
    job = jobs(load(WORKFLOW))["merge"]
    body = step_body(job, "Require ci-gate success on the exact head SHA")
    assert body is not None, "the exact-SHA gate step is missing"
    assert "steps.candidate.outputs.head_sha" in "\n".join(body), (
        "the gate must read the exact head SHA")
    run = step_run(job, "Require ci-gate success on the exact head SHA")
    assert 'name == "ci-gate"' in run, "the gate must require the ci-gate check"
    assert 'app.slug == "github-actions"' in run, (
        "the gate must require the check to come from GitHub Actions")
    assert "completed" in run and "success" in run, (
        "the gate must require status completed and conclusion success")
    assert "refusing to merge" in run, (
        "a missing or non-green ci-gate must refuse with diagnostics")


def test_merge_step():
    job = jobs(load(WORKFLOW))["merge"]
    assert field(job, "timeout-minutes") is not None, (
        "the merge job must declare timeout-minutes")
    body = step_body(job, "Merge on the verified head SHA")
    assert body is not None, "the merge step is missing"
    body_text = "\n".join(body)
    assert "steps.app-token.outputs.token" in body_text, (
        "the merge must use the minted App installation token")
    assert "github.token" not in body_text, (
        "the merge must not use the workflow token")
    run = step_run(job, "Merge on the verified head SHA")
    assert "--match-head-commit" in run, (
        "the merge must bind to the verified head SHA with --match-head-commit")
    assert "moved" in run, (
        "a moved head must be refused with the expected and actual SHAs")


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


def test_release_please_token():
    """release-please must use only the per-run minted App installation token."""
    text = (workflows / RELEASE_PLEASE).read_text()
    required = [
        "Require the GitHub App credentials",
        'test -n "$RELEASE_PLEASE_APP_ID"',
        'test -n "$RELEASE_PLEASE_APP_PRIVATE_KEY"',
        "actions/create-github-app-token@"
        "acaece7d8da19e4b5d04e168913c70a76932682e # v3.5.0",
        "app-id: ${{ secrets.RELEASE_PLEASE_APP_ID }}",
        "private-key: ${{ secrets.RELEASE_PLEASE_APP_PRIVATE_KEY }}",
        "id: app-token",
        "token: ${{ steps.app-token.outputs.token }}",
    ]
    for phrase in required:
        assert phrase in text, f"{RELEASE_PLEASE} is missing {phrase!r}"
    assert "RELEASE_PLEASE_TOKEN" not in text, (
        "release-please must mint the App token per run, not use a stored token")
    assert "github.token" not in text, (
        "release-please must not fall back to the workflow token")
    assert "contents: read" in text, (
        "the release-please workflow token must stay read-only")
    for forbidden in ("contents: write", "pull-requests: write", "issues: write"):
        assert forbidden not in text, (
            f"the release-please workflow token must stay read-only; "
            f"found {forbidden!r}")
    assert re.search(r"^\s*timeout-minutes:\s*\d+\s*$", text, re.MULTILINE), (
        "the release-please job must keep its timeout-minutes")
    assert re.search(
        r"uses:\s*googleapis/release-please-action@[0-9a-f]{40}\s+#\s+v\S+",
        text), (
        "release-please-action must stay pinned to a 40-hex SHA with a "
        "'# vX.Y.Z' comment")


def test_docs(path):
    """The maintainer docs must record the App prerequisite, policy and rehearsal."""
    assert path.is_file(), f"missing {path}"
    text = path.read_text()
    required = [
        "RELEASE_PLEASE_APP_ID",
        "RELEASE_PLEASE_APP_PRIVATE_KEY",
        "create-github-app-token",
        "steps.app-token.outputs.token",
        "Contents",
        "Pull requests",
        "Issues",
        "release-please--",
        "chore(main): release",
        "--match-head-commit",
        "GITHUB_TOKEN",
        "no downstream",
        "Release PR automation",
        "GITHUB_TOKEN-only rehearsal",
    ]
    for phrase in required:
        assert phrase in text, (
            f"docs/maintainer-workflow.md is missing {phrase!r}")
    for stale in ("RELEASE_PLEASE_TOKEN", "github.token"):
        assert stale not in text, (
            "docs/maintainer-workflow.md still documents the removed token "
            f"path: {stale!r}")


def test_invoked():
    """The structural test must run before the build and where the gate is enforced."""
    pattern = re.compile(
        r"^\s*run:\s*python3 -I tests/release-automation\.test\.py\b",
        re.MULTILINE)
    for name in ("build.yml", "ci.yml"):
        text = (workflows / name).read_text()
        assert pattern.search(text), (
            f"{name} must run tests/release-automation.test.py")


def main():
    test_triggers()
    test_structure()
    test_candidate_step()
    test_gate_step()
    test_merge_step()
    test_pinned_actions()
    test_release_please_token()
    test_docs(root / "docs" / "maintainer-workflow.md")
    test_invoked()
    print("release-automation: release pull requests merge only on the "
          "exact head SHA's green ci-gate")


if __name__ == "__main__":
    main()
