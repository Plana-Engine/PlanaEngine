#!/usr/bin/env python3
"""Test for scripts/ci/run_test_cases_separately.py (CTest `plana_run_test_cases_separately_test`): which test cases
it runs and what it exits with, with and without --stop-at-first-failure and --case-timeout-sec, on a stand-in for
the Catch2 program. No build needed. Standard library only.
"""

import contextlib
import io
import pathlib
import subprocess
import sys
import unittest
from unittest import mock

sys.dont_write_bytecode = True
REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import run_test_cases_separately  # noqa: E402

PROGRAM = "plana_tests"
SPECIFICATION = "[#TestCooker]"
HANGS = -1


class Run(unittest.TestCase):
    def run_cases(self, exit_codes: dict[str, int], *leading: str) -> tuple[int, list[str]]:
        """Runs the script on test cases named by exit_codes (listed in that order; HANGS: the case outlives its
        timeout); returns its exit code and the test cases it started."""
        started: list[str] = []

        def fake_run(command: list[str], **_: object) -> subprocess.CompletedProcess:
            if "--list-tests" in command:
                return subprocess.CompletedProcess(command, 0, stdout="\n".join(exit_codes) + "\n", stderr="")
            name = command[-1]
            started.append(name)
            if exit_codes[name] == HANGS:
                raise subprocess.TimeoutExpired(command, 1.0)
            return subprocess.CompletedProcess(command, exit_codes[name], stdout="", stderr="")

        arguments = ["run_test_cases_separately.py", *leading, PROGRAM, SPECIFICATION, "--filenames-as-tags"]
        with (
            mock.patch.object(run_test_cases_separately.subprocess, "run", fake_run),
            mock.patch.object(sys, "argv", arguments),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            return run_test_cases_separately.main(), started

    def test_runs_every_case_without_the_option(self) -> None:
        code, started = self.run_cases({"a": 0, "b": 1, "c": 0, "d": 1})
        self.assertEqual(code, 1)
        self.assertEqual(started, ["a", "b", "c", "d"])

    def test_stops_at_the_first_failure(self) -> None:
        code, started = self.run_cases({"a": 0, "b": 1, "c": 0, "d": 1}, "--stop-at-first-failure")
        self.assertEqual(code, 1)
        self.assertEqual(started, ["a", "b"])

    def test_passing_run_runs_every_case_with_the_option(self) -> None:
        all_skipped = run_test_cases_separately.ALL_SKIPPED_EXIT_CODE
        code, started = self.run_cases({"a": 0, "b": all_skipped, "c": 0}, "--stop-at-first-failure")
        self.assertEqual(code, 0)
        self.assertEqual(started, ["a", "b", "c"])

    def test_a_case_past_its_timeout_fails_the_run(self) -> None:
        code, started = self.run_cases({"a": 0, "b": HANGS, "c": 0}, "--case-timeout-sec", "1")
        self.assertEqual(code, 1)
        self.assertEqual(started, ["a", "b", "c"])

    def test_a_timed_out_case_stops_a_fail_fast_run(self) -> None:
        options = ("--case-timeout-sec", "1", "--stop-at-first-failure")
        code, started = self.run_cases({"a": HANGS, "b": 0}, *options)
        self.assertEqual(code, 1)
        self.assertEqual(started, ["a"])

    def test_options_after_the_specification_reach_the_program(self) -> None:
        commands: list[list[str]] = []

        def fake_run(command: list[str], **_: object) -> subprocess.CompletedProcess:
            commands.append(command)
            stdout = "a\n" if "--list-tests" in command else ""
            return subprocess.CompletedProcess(command, 0, stdout=stdout, stderr="")

        arguments = ["x", "--stop-at-first-failure", PROGRAM, SPECIFICATION, "--filenames-as-tags"]
        with (
            mock.patch.object(run_test_cases_separately.subprocess, "run", fake_run),
            mock.patch.object(sys, "argv", arguments),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            self.assertEqual(run_test_cases_separately.main(), 0)
        self.assertTrue(all(command[0] == PROGRAM and "--filenames-as-tags" in command for command in commands))
        self.assertFalse(any("--stop-at-first-failure" in command for command in commands))


if __name__ == "__main__":
    unittest.main()
