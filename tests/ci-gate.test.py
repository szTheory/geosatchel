"""Pin the one-entry-point CI gate: triggers, caller jobs, needs and pinning."""
import re
import sys
from pathlib import Path

root = Path(sys.argv[1]).resolve()
workflows = root / ".github" / "workflows"

# The caller job ID in ci.yml and the local reusable workflow it must use.
CALLERS = {
    "diagnostic": "build.yml",
    "private-paths": "public-history.yml",
    "package": "package.yml",
}
CALLER_IDS = list(CALLERS)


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


def needs_list(job_lines):
    """The job IDs in a job-level `needs:`, inline or block form."""
    value = field(job_lines, "needs")
    if value is None:
        return None
    if value.startswith("["):
        return [item.strip() for item in value.strip("[]").split(",") if item.strip()]
    items = []
    started = False
    for line in job_lines:
        if line.strip() == "needs:":
            started = True
            continue
        if not started:
            continue
        if indentation(line) == 6 and line.strip().startswith("- "):
            items.append(line.strip()[2:].strip())
        else:
            break
    return items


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


def test_one_entry_point():
    triggers = trigger_keys(load("ci.yml"))
    assert triggers == ["pull_request"], (
        f"ci.yml triggers = {triggers}, expected exactly ['pull_request']")
    text = (workflows / "ci.yml").read_text()
    assert not re.search(r"^\s+(?:paths|paths-ignore):", text, re.MULTILINE), (
        "ci.yml must not path-filter the pull request")


def test_called_triggers():
    for name in ("build.yml", "public-history.yml"):
        triggers = trigger_keys(load(name))
        assert "push" in triggers, f"{name} must keep its push trigger"
        assert "workflow_call" in triggers, f"{name} must declare workflow_call"
        for forbidden in ("pull_request", "pull_request_target"):
            assert forbidden not in triggers, f"{name} must not declare {forbidden}"
    triggers = trigger_keys(load("package.yml"))
    assert triggers == ["workflow_call"], (
        f"package.yml triggers = {triggers}, expected exactly ['workflow_call']")


def test_no_privileged_pr_trigger():
    """pull_request_target is a second, write-scoped pull-request entry point."""
    for name in ("ci.yml", "build.yml", "public-history.yml", "package.yml"):
        triggers = trigger_keys(load(name))
        assert "pull_request_target" not in triggers, (
            f"{name} must not declare pull_request_target")


def test_callers():
    ci_jobs = jobs(load("ci.yml"))
    for job_id, workflow in CALLERS.items():
        assert job_id in ci_jobs, f"ci.yml is missing the {job_id} caller job"
        uses = field(ci_jobs[job_id], "uses")
        assert uses == f"./.github/workflows/{workflow}", (
            f"{job_id} uses {uses!r}, expected ./.github/workflows/{workflow}")
        assert "workflow_call" in trigger_keys(load(workflow)), (
            f"{workflow} must declare workflow_call")


def test_gate():
    ci_jobs = jobs(load("ci.yml"))
    assert "ci-gate" in ci_jobs, "ci.yml is missing the ci-gate job"
    gate = ci_jobs["ci-gate"]
    declared = needs_list(gate)
    assert declared == CALLER_IDS, (
        f"ci-gate needs = {declared}, expected {CALLER_IDS}")
    for target in declared:
        assert target in ci_jobs, f"ci-gate needs undeclared job {target}"
    assert field(gate, "if") == "always()", (
        f"ci-gate if = {field(gate, 'if')!r}, expected always()")
    body = "\n".join(gate)
    for expression in ("needs.diagnostic.result",
                       "needs['private-paths'].result",
                       "needs.package.result"):
        assert expression in body, f"ci-gate is missing the {expression} expression"
    assert body.count("= success") == 3, (
        f"ci-gate has {body.count('= success')} success comparisons, expected 3")


def test_failure_semantics():
    """A green ci-gate must mean every constituent actually succeeded."""
    for name in ("ci.yml", "build.yml", "public-history.yml", "package.yml"):
        for job_id, block in jobs(load(name)).items():
            for line in block:
                match = re.match(r"\s*continue-on-error:\s*(\S+)", line)
                if match is None:
                    continue
                assert match.group(1).lower() == "false", (
                    f"{name} job {job_id} must not set "
                    f"continue-on-error: {match.group(1)}")
    run = step_run(jobs(load("ci.yml"))["ci-gate"],
                   "Require every constituent to succeed")
    assert run.count("= success") == 3, (
        f"the gate has {run.count('= success')} success comparisons, expected 3")
    assert "|| true" not in run, (
        "the success comparisons must not end in || true")
    assert not re.search(r";\s*true\b", run), (
        "the success comparisons must not be followed by ; true")
    assert run.count("&&") == 2, (
        "the success comparisons must be &&-chained so the step can fail")


def test_invoked():
    """The structural test must run where the gate is enforced."""
    pattern = re.compile(
        r"^\s*run:\s*python3 -I tests/ci-gate\.test\.py\b", re.MULTILINE)
    for name in ("build.yml", "ci.yml"):
        text = (workflows / name).read_text()
        assert pattern.search(text), (
            f"{name} must run tests/ci-gate.test.py")


def test_timeouts():
    ci_jobs = jobs(load("ci.yml"))
    for job_id, block in ci_jobs.items():
        if field(block, "uses") is not None:
            continue
        assert field(block, "timeout-minutes") is not None, (
            f"ci.yml job {job_id} has no timeout-minutes")
    for name in ("build.yml", "public-history.yml", "package.yml"):
        for job_id, block in jobs(load(name)).items():
            assert field(block, "timeout-minutes") is not None, (
                f"{name} job {job_id} has no timeout-minutes")


def test_pinned_actions():
    for name in ("ci.yml", "build.yml", "public-history.yml", "package.yml"):
        for line in load(name):
            match = re.match(r"\s*(?:-\s+)?uses:\s*(\S+)(.*)$", line)
            if not match:
                continue
            reference, rest = match.groups()
            if reference.startswith("./"):
                continue
            assert re.fullmatch(r"[^@\s]+@[0-9a-f]{40}", reference), (
                f"{name}: uses {reference!r} is not pinned to a 40-hex SHA")
            assert re.fullmatch(r"\s+#\s+v\S+", rest), (
                f"{name}: uses {reference!r} has no '# vX.Y.Z' comment")


def test_docs(path):
    """The maintainer docs must record the active check and the exact command."""
    assert path.is_file(), f"missing {path}"
    text = path.read_text()
    required = [
        "exactly `ci-gate`",
        "gh api -X PATCH "
        "repos/szTheory/geosatchel/branches/main/protection/required_status_checks",
        '"contexts": ["ci-gate"]',
        '"strict": false',
        "replaced",
        "tests/ci-gate.test.py",
    ]
    for phrase in required:
        assert phrase in text, (
            f"docs/maintainer-workflow.md is missing {phrase!r}")
    stale = [
        "requiring exactly those two",
        "the `diagnostic` and `private-paths` checks",
    ]
    for phrase in stale:
        assert phrase not in text, (
            f"docs/maintainer-workflow.md still names the old required set: "
            f"{phrase!r}")


def main():
    test_one_entry_point()
    test_called_triggers()
    test_no_privileged_pr_trigger()
    test_callers()
    test_gate()
    test_failure_semantics()
    test_invoked()
    test_timeouts()
    test_pinned_actions()
    test_docs(root / "docs" / "maintainer-workflow.md")
    print("ci-gate: one pull-request entry point with three reusable constituents")


if __name__ == "__main__":
    main()
