#!/usr/bin/env python3
"""Turn a GitHub Actions run's job intervals into measured timeout budgets.

    gh run view <run-id> --json jobs > run.json
    python3 -I tools/ci-budgets.py --run-json run.json
    python3 -I tools/ci-budgets.py --run-id <run-id>
    python3 -I tools/ci-budgets.py --run-json run.json --steps

Each job prints `name`, its `startedAt`-`completedAt` interval in seconds and
`max(5, ceil(seconds * 1.5 / 60))` as the timeout in whole minutes. The job
interval is the measurement, never the queue-inclusive run total. A job whose
timestamps are missing or null prints `ci-budgets: incomplete job <name>` and
makes the command exit 1, because a queued or cancelled job cannot set a
timeout. A run with no jobs also exits 1, so an empty or mistyped run cannot be
recorded as a valid measurement. With `--steps` each step that has both
timestamps prints its job, step name and seconds in input order.

The 1.5x margin is the locked Phase 35 decision: a whole-minute ceiling with a
5-minute floor, so the cushion scales with the job.
"""
import argparse
from datetime import datetime
import json
import math
from pathlib import Path
import subprocess
import sys


class IncompleteJob(Exception):
    """A job without both timestamps cannot contribute a timeout."""

    def __init__(self, name):
        super().__init__(name)
        self.name = name


def timeout_minutes(seconds):
    """1.5x the measured seconds, rounded up to a minute, with a 5-minute floor."""
    return max(5, math.ceil(seconds * 1.5 / 60))


def parse_timestamp(value):
    """Parse an ISO-8601 timestamp, accepting the `Z` UTC suffix."""
    return datetime.fromisoformat(value.replace("Z", "+00:00"))


def job_seconds(started, completed):
    """Whole seconds between two ISO-8601 timestamps."""
    return int((parse_timestamp(completed) - parse_timestamp(started)).total_seconds())


def job_rows(jobs):
    """(name, seconds, timeout-minutes) per job in input order."""
    rows = []
    for job in jobs:
        name = job.get("name", "")
        started = job.get("startedAt")
        completed = job.get("completedAt")
        if not started or not completed:
            raise IncompleteJob(name)
        seconds = job_seconds(started, completed)
        rows.append((name, seconds, timeout_minutes(seconds)))
    return rows


def step_rows(jobs):
    """(job, step, seconds) for every step with both timestamps, in input order."""
    rows = []
    for job in jobs:
        name = job.get("name", "")
        for step in job.get("steps") or []:
            started = step.get("startedAt")
            completed = step.get("completedAt")
            if started and completed:
                rows.append((name, step.get("name", ""), job_seconds(started, completed)))
    return rows


def load_run(args):
    if args.run_json is not None:
        return json.loads(args.run_json.read_text())
    done = subprocess.run(["gh", "run", "view", args.run_id, "--json", "jobs"],
                          capture_output=True, check=True, text=True)
    return json.loads(done.stdout)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--run-json", type=Path,
                        help="file holding a `gh run view --json jobs` object")
    source.add_argument("--run-id", help="GitHub Actions run id to read with gh")
    parser.add_argument("--steps", action="store_true",
                        help="print job, step and seconds for each step interval")
    args = parser.parse_args()

    jobs = load_run(args).get("jobs") or []
    if not jobs:
        print("ci-budgets: no jobs in run", file=sys.stderr)
        return 1
    try:
        rows = step_rows(jobs) if args.steps else job_rows(jobs)
    except IncompleteJob as incomplete:
        print(f"ci-budgets: incomplete job {incomplete.name}", file=sys.stderr)
        return 1
    for row in rows:
        print("\t".join(str(value) for value in row))
    return 0


if __name__ == "__main__":
    sys.exit(main())
