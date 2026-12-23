#!/usr/bin/env python3
"""Test for scripts/ci/mutation_changed_lines.py (CTest `plana_mutation_changed_lines_test`): how one test case is
run, when a mutant counts as noticed, survived or not checked, and the exit code and summary of the report. Uses a
stand-in for the Catch2 program; no build or Mull needed. Standard library only.
"""

import contextlib
import io
import os
import pathlib
import sys
import tempfile
import time
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import mutation_changed_lines as mutation  # noqa: E402

MUTANT = mutation.Mutant("cxx_lt_to_le:/x/World.cpp:7:3:7:4", "engine/world/src/World.cpp", 7, "cxx_lt_to_le")


@unittest.skipIf(os.name == "nt", "the stand-in program is a shell script; the mutation job runs on Linux")
class RunCase(unittest.TestCase):
    def run_program(self, script: str, name: str = "a case", timeout_sec: float = 30.0) -> mutation.CaseRun:
        with tempfile.TemporaryDirectory() as directory:
            program = pathlib.Path(directory) / "plana_tests"
            program.write_text("#!/bin/sh\n" + script, encoding="utf-8")
            program.chmod(0o755)
            tests = mutation.TestProgram(program, pathlib.Path(directory), dict(os.environ))
            return tests.run_case(name, {"PLANA_FAKE_MUTANT": "1"}, timeout_sec)

    def test_exit_codes(self) -> None:
        self.assertTrue(self.run_program("exit 0").passed)
        self.assertTrue(self.run_program(f"exit {mutation.ALL_SKIPPED_EXIT_CODE}").passed)
        self.assertFalse(self.run_program("exit 1").passed)

    def test_passes_the_mutant_and_the_exact_name(self) -> None:
        case_run = self.run_program('echo "$PLANA_FAKE_MUTANT $3"', "a, [b]")
        self.assertEqual(case_run.output.strip(), "1 a\\, \\[b\\]")

    def test_a_case_past_its_timeout_fails_even_when_it_leaves_a_process_behind(self) -> None:
        started = time.monotonic()
        self.assertFalse(self.run_program("sleep 20 &\nsleep 20", timeout_sec=0.2).passed)
        self.assertLess(time.monotonic() - started, 10.0)


class IsNoticed(unittest.TestCase):
    def check(self, passed: dict[str, bool], seconds_left: float = 60.0) -> tuple[bool | None, list[str]]:
        started: list[str] = []

        def run_case(name: str, *_: object) -> mutation.CaseRun:
            started.append(name)
            return mutation.CaseRun(passed[name], 0.0, "")

        tests = mock.Mock(run_case=run_case)
        deadline = time.monotonic() + seconds_left
        return mutation.is_noticed(tests, MUTANT, list(passed), dict.fromkeys(passed, 0.1), deadline), started

    def test_stops_at_the_first_failing_case(self) -> None:
        self.assertEqual(self.check({"a": True, "b": False, "c": True}), (True, ["a", "b"]))

    def test_survives_when_every_case_passes(self) -> None:
        self.assertEqual(self.check({"a": True, "b": True}), (False, ["a", "b"]))

    def test_is_not_checked_after_the_deadline(self) -> None:
        self.assertEqual(self.check({"a": False}, seconds_left=-1.0), (None, []))


class Report(unittest.TestCase):
    def report(self, results: list[bool | None], failed_cases: list[str]) -> tuple[int, str]:
        mutants = {
            mutation.Mutant(f"m{index}", MUTANT.file, index, MUTANT.mutator): result
            for index, result in enumerate(results)
        }
        output = io.StringIO()
        with (
            mock.patch.dict(os.environ),
            contextlib.redirect_stdout(output),
            contextlib.redirect_stderr(io.StringIO()),
        ):
            os.environ.pop("GITHUB_STEP_SUMMARY", None)
            return mutation.report([MUTANT.file], mutants, [], failed_cases), output.getvalue()

    def test_score_counts_only_checked_mutants(self) -> None:
        code, text = self.report([True, True, True, False, None, None], [])
        self.assertEqual(code, 0)
        self.assertIn("Score: 75% (3 of 4 checked mutants noticed)", text)
        self.assertIn(f"- {MUTANT.file}: 2", text)
        self.assertIn(f"::warning file={MUTANT.file},line=3::", text)

    def test_fails_below_the_minimum_score(self) -> None:
        self.assertEqual(self.report([True, False], [])[0], 1)

    def test_fails_when_nothing_was_checked_in_time(self) -> None:
        self.assertEqual(self.report([None], [])[0], 1)

    def test_passes_without_mutants(self) -> None:
        self.assertEqual(self.report([], [])[0], 0)

    def test_names_the_cases_that_fail_without_a_mutant_and_fails(self) -> None:
        code, text = self.report([True], ["flaky case"])
        self.assertEqual(code, 1)
        self.assertIn("- flaky case", text)


if __name__ == "__main__":
    unittest.main()
