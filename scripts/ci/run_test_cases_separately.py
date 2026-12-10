"""Runs each Catch2 test case of a test program in its own process, as CTest does (catch_discover_tests).

    python3 scripts/ci/run_test_cases_separately.py [--stop-at-first-failure] [--case-timeout-sec <seconds>]
        <test program> <test specification> [<option>...]

Lists the test cases the specification selects, then runs each one alone with the same options. Prints the output
of the cases that fail and exits 1 when any fails or the specification selects none. The mutation job runs the tests
through this script, so a test passes there exactly when it passes under CTest: one process per test case means a
test that leaves global state behind (a logger level, a static cache) cannot make a later test case fail or pass.

--stop-at-first-failure ends the run at the first failing test case. mull-runner runs the tests once per mutant and
only reads whether they all passed, so the cases after the first failure cannot change its verdict.
--case-timeout-sec stops a test case that runs longer and counts it as failed: a mutant can make a test wait forever
(seen: a multithreaded replay at 0% CPU for 20 min), and mull-runner's own timeout did not end that process.
"""

from __future__ import annotations

import subprocess
import sys
import time

# Characters with a meaning in a Catch2 test specification; a backslash makes the next character literal.
TEST_SPECIFICATION_SPECIAL_CHARACTERS = '\\"[],~*!'
# Catch2 exits with 4 when every test case it ran skipped (a GPU test without a GPU); catch_discover_tests gives CTest
# the same code as SKIP_RETURN_CODE, so a skipped test case is not a failure there either.
ALL_SKIPPED_EXIT_CODE = 4


def exact_name_specification(name: str) -> str:
    return "".join(
        f"\\{character}" if character in TEST_SPECIFICATION_SPECIAL_CHARACTERS else character for character in name
    )


def list_test_cases(program: str, specification: str, options: list[str]) -> list[str]:
    listing = subprocess.run(
        [program, *options, "--list-tests", "--verbosity", "quiet", specification],
        capture_output=True,
        text=True,
        check=False,
    )
    if listing.returncode != 0:
        print(listing.stdout, listing.stderr, sep="\n")
        return []
    return [line for line in listing.stdout.splitlines() if line.strip()]


def main() -> int:
    arguments = sys.argv[1:]
    stop_at_first_failure = False
    case_timeout_sec: float | None = None
    while arguments[:1] in (["--stop-at-first-failure"], ["--case-timeout-sec"]):
        if arguments[0] == "--stop-at-first-failure":
            stop_at_first_failure = True
            arguments = arguments[1:]
        else:
            case_timeout_sec = float(arguments[1])
            arguments = arguments[2:]
    if len(arguments) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    program, specification, options = arguments[0], arguments[1], arguments[2:]
    names = list_test_cases(program, specification, options)
    if not names:
        print(f"error: no test case matches {specification}")
        return 1
    started = time.monotonic()
    failed: list[str] = []
    skipped = 0
    run_count = 0
    for name in names:
        if failed and stop_at_first_failure:
            break
        run_count += 1
        # --warn UnmatchedTestSpec: a name the escaped specification does not match fails instead of passing with
        # zero test cases.
        try:
            run = subprocess.run(
                [program, *options, "--warn", "UnmatchedTestSpec", exact_name_specification(name)],
                capture_output=True,
                text=True,
                check=False,
                timeout=case_timeout_sec,
            )
        except subprocess.TimeoutExpired:
            failed.append(name)
            print(f"timed out after {case_timeout_sec:.0f} s: {name}")
            continue
        if run.returncode == ALL_SKIPPED_EXIT_CODE:
            skipped += 1
        elif run.returncode != 0:
            failed.append(name)
            print(run.stdout, run.stderr, sep="\n")
    passed = run_count - len(failed) - skipped
    not_run = len(names) - run_count
    print(
        f"test cases: {len(names)} run one per process | {passed} passed | {skipped} skipped | {len(failed)} failed"
        f" | {not_run} not run"
    )
    print(f"time: {time.monotonic() - started:.1f} s")
    for name in failed:
        print(f"failed: {name}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
