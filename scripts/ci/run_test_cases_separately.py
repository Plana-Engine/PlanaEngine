"""Runs each Catch2 test case of a test program in its own process, as CTest does (catch_discover_tests).

    python3 scripts/ci/run_test_cases_separately.py <test program> <test specification> [<option>...]

Lists the test cases the specification selects, then runs each one alone with the same options. Prints the output
of the cases that fail and exits 1 when any fails or the specification selects none. The mutation job runs the tests
through this script, so a test passes there exactly when it passes under CTest: one process per test case means a
test that leaves global state behind (a logger level, a static cache) cannot make a later test case fail or pass.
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
    if len(sys.argv) < 3:
        print(__doc__, file=sys.stderr)
        return 2
    program, specification, options = sys.argv[1], sys.argv[2], sys.argv[3:]
    names = list_test_cases(program, specification, options)
    if not names:
        print(f"error: no test case matches {specification}")
        return 1
    started = time.monotonic()
    failed: list[str] = []
    skipped = 0
    for name in names:
        # --warn UnmatchedTestSpec: a name the escaped specification does not match fails instead of passing with
        # zero test cases.
        run = subprocess.run(
            [program, *options, "--warn", "UnmatchedTestSpec", exact_name_specification(name)],
            capture_output=True,
            text=True,
            check=False,
        )
        if run.returncode == ALL_SKIPPED_EXIT_CODE:
            skipped += 1
        elif run.returncode != 0:
            failed.append(name)
            print(run.stdout, run.stderr, sep="\n")
    passed = len(names) - len(failed) - skipped
    print(f"test cases: {len(names)} run one per process | {passed} passed | {skipped} skipped | {len(failed)} failed")
    print(f"time: {time.monotonic() - started:.1f} s")
    for name in failed:
        print(f"failed: {name}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
