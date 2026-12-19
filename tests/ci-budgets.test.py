"""Pin the CI-budget formula, timestamp parsing and CLI output."""
import importlib.util
import json
import subprocess
import sys
import tempfile
from pathlib import Path

tool_path = Path(sys.argv[1]).resolve()


def load_tool():
    spec = importlib.util.spec_from_file_location("ci_budgets", tool_path)
    tool = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tool)
    return tool


def test_timeout_minutes(tool):
    cases = [(0, 5), (199, 5), (200, 5), (201, 6), (400, 10), (401, 11)]
    for seconds, expected in cases:
        got = tool.timeout_minutes(seconds)
        assert got == expected, f"timeout_minutes({seconds}) = {got}, expected {expected}"


def test_job_seconds(tool):
    equal = tool.job_seconds("2026-12-19T10:00:00Z", "2026-12-19T10:00:00Z")
    assert equal == 0, f"job_seconds(equal) = {equal}"
    measured = tool.job_seconds("2026-12-19T10:00:00Z", "2026-12-19T10:07:56Z")
    assert measured == 476, f"job_seconds(10:00:00Z, 10:07:56Z) = {measured}"


def run_cli(payload, *extra):
    with tempfile.TemporaryDirectory(prefix="geosatchel-ci-budgets-") as root:
        run_json = Path(root) / "run.json"
        run_json.write_text(json.dumps(payload))
        return subprocess.run(
            [sys.executable, "-I", str(tool_path), "--run-json", str(run_json), *extra],
            capture_output=True, text=True)


def test_job_output():
    payload = {"jobs": [
        {"name": "diagnostic", "startedAt": "2026-12-19T10:00:00Z",
         "completedAt": "2026-12-19T10:07:56Z"},
    ]}
    done = run_cli(payload)
    assert done.returncode == 0, f"exit {done.returncode}\n{done.stderr}"
    assert done.stdout == "diagnostic\t476\t12\n", f"stdout = {done.stdout!r}"

    # Equal timestamps and input order: the second job listed prints second.
    ordered = {"jobs": [
        {"name": "second", "startedAt": "2026-12-19T10:00:00Z",
         "completedAt": "2026-12-19T10:00:00Z"},
        {"name": "first", "startedAt": "2026-12-19T10:00:00Z",
         "completedAt": "2026-12-19T10:00:00Z"},
    ]}
    done = run_cli(ordered)
    assert done.returncode == 0, f"exit {done.returncode}\n{done.stderr}"
    assert done.stdout == "second\t0\t5\nfirst\t0\t5\n", f"stdout = {done.stdout!r}"


def test_incomplete_job():
    payload = {"jobs": [
        {"name": "complete", "startedAt": "2026-12-19T10:00:00Z",
         "completedAt": "2026-12-19T10:00:05Z"},
        {"name": "queued", "startedAt": None,
         "completedAt": "2026-12-19T10:00:05Z"},
    ]}
    done = run_cli(payload)
    assert done.returncode == 1, f"exit {done.returncode}, expected 1"
    assert "ci-budgets: incomplete job queued" in done.stderr, (
        f"stderr = {done.stderr!r}")
    assert done.stdout == "", f"incomplete run printed rows: {done.stdout!r}"

    missing = {"jobs": [{"name": "canceled", "completedAt": "2026-12-19T10:00:05Z"}]}
    done = run_cli(missing)
    assert done.returncode == 1, f"missing timestamp exit {done.returncode}"
    assert "ci-budgets: incomplete job canceled" in done.stderr, (
        f"stderr = {done.stderr!r}")


def test_empty_run():
    for payload in ({"jobs": []}, {}):
        done = run_cli(payload)
        assert done.returncode == 1, (
            f"empty run exit {done.returncode}, expected 1 for {payload}")
        assert "ci-budgets: no jobs in run" in done.stderr, (
            f"stderr = {done.stderr!r}")
        assert done.stdout == "", f"empty run printed rows: {done.stdout!r}"


def test_steps_output():
    payload = {"jobs": [
        {"name": "diagnostic", "startedAt": "2026-12-19T10:00:00Z",
         "completedAt": "2026-12-19T10:07:56Z", "steps": [
             {"name": "Build", "startedAt": "2026-12-19T10:00:00Z",
              "completedAt": "2026-12-19T10:02:00Z"},
             {"name": "queued step", "startedAt": None,
              "completedAt": "2026-12-19T10:02:00Z"},
             {"name": "Test", "startedAt": "2026-12-19T10:02:00Z",
              "completedAt": "2026-12-19T10:07:56Z"},
         ]},
    ]}
    done = run_cli(payload, "--steps")
    assert done.returncode == 0, f"exit {done.returncode}\n{done.stderr}"
    assert done.stdout == (
        "diagnostic\tBuild\t120\n"
        "diagnostic\tTest\t356\n"
    ), f"stdout = {done.stdout!r}"


def main():
    tool = load_tool()
    test_timeout_minutes(tool)
    test_job_seconds(tool)
    test_job_output()
    test_incomplete_job()
    test_empty_run()
    test_steps_output()


if __name__ == "__main__":
    main()
