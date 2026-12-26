#!/usr/bin/env python3
"""CI only: the slowest tests of one CI run, read from the logs of its test jobs. Never fails a run.

    slow_tests.py <run id>                   # the ten slowest tests, as a table in the job summary
    slow_tests.py <run id> --base HEAD^1     # and a warning for each new test over BUDGET_SEC

Every test runs in the merge queue of every pull request, so one slow test costs each of them. Tests share a runner's
cores and runners differ by up to half, so a time is a rough one.

Needs GH_TOKEN (actions: read).
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

BUDGET_SEC = 30.0
SHOWN = 10
TEST_JOB = re.compile(r"^(?:Linux \(headless-debug\) tests |Windows \(windows-debug\) build$)")
RESULT = re.compile(r"Test +#\d+: (?P<name>.+?) \.*\s*(?:Passed|\*+Failed)\s+(?P<time_sec>[\d.]+) sec")


@dataclass
class TestTime:
    name: str
    system: str
    time_sec: float


def github(path: str, *arguments: str) -> str:
    command = ["gh", "api", path, *arguments]
    return subprocess.run(command, capture_output=True, encoding="utf-8", errors="replace", check=True).stdout


def job_log(repository: str, job_id: int) -> str:
    # The gh of the CI runners refuses a log with colors without this option, which older versions do not know.
    options = ["--allow-escape-sequences"] if "GITHUB_ACTIONS" in os.environ else []
    return github(f"repos/{repository}/actions/jobs/{job_id}/logs", *options)


def read_times(log: str, system: str) -> list[TestTime]:
    return [TestTime(match["name"], system, float(match["time_sec"])) for match in RESULT.finditer(log)]


def test_times(repository: str, run_id: int) -> list[TestTime]:
    """The time of every test of a run, slowest first."""
    jobs = json.loads(github(f"repos/{repository}/actions/runs/{run_id}/jobs?per_page=100"))["jobs"]
    times: list[TestTime] = []
    for job in jobs:
        if TEST_JOB.match(job["name"]) and job["status"] == "completed" and job["conclusion"] != "skipped":
            times += read_times(job_log(repository, job["id"]), job["name"].split()[0])
    return sorted(times, key=lambda time: -time.time_sec)


def table(times: list[TestTime]) -> str:
    lines = ["| Test | On | Seconds |", "|---|---|---:|"]
    lines += [f"| {time.name.replace('|', chr(92) + '|')} | {time.system} | {time.time_sec:.0f} |" for time in times]
    return "\n".join(lines)


def new_slow_tests(times: list[TestTime], added_lines: str) -> list[TestTime]:
    return [time for time in times if time.time_sec > BUDGET_SEC and f'"{time.name}"' in added_lines]


def added_test_lines(base: str) -> str:
    diff = subprocess.run(
        ["git", "diff", "--unified=0", base, "HEAD", "--", "tests"], capture_output=True, encoding="utf-8", check=True
    ).stdout
    return "\n".join(line for line in diff.splitlines() if line.startswith("+"))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("run_id", type=int)
    parser.add_argument("--base", help="also warn about slow tests added since this commit")
    args = parser.parse_args()
    try:
        times = test_times(os.environ["GITHUB_REPOSITORY"], args.run_id)
        added = added_test_lines(args.base) if args.base else ""
    except subprocess.CalledProcessError as error:
        print(f"::notice::Test times not read: {error} {error.stderr or ''}")
        return 0
    text = f"## Slowest tests\n\n{table(times[:SHOWN])}\n"
    print(text)
    if summary := os.environ.get("GITHUB_STEP_SUMMARY"):
        with Path(summary).open("a", encoding="utf-8") as file:
            file.write(text)
    for time in new_slow_tests(times, added):
        print(
            f"::warning title=Slow new test::{time.name} takes {time.time_sec:.0f} s on {time.system} "
            f"(budget {BUDGET_SEC:.0f} s). Every pull request waits for it: simulate fewer frames, draw smaller, or "
            "read less state per frame."
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
