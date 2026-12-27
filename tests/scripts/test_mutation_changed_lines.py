#!/usr/bin/env python3
"""Test for scripts/ci/mutation_changed_lines.py: the score, on a hand-made result of cargo-mutants."""

import contextlib
import io
import json
import pathlib
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import mutation_changed_lines as mutation  # noqa: E402


def outcome(summary: str) -> dict:
    mutant = {"name": "replace < with <=", "file": "engine/core/src/time.rs", "span": {"start": {"line": 7}}}
    return {"scenario": {"Mutant": mutant}, "summary": summary}


class Score(unittest.TestCase):
    def score(self, *summaries: str) -> tuple[int, str]:
        outcomes = [{"scenario": "Baseline", "summary": "Success"}, *map(outcome, summaries)]
        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder)
            (path / "outcomes.json").write_text(json.dumps({"outcomes": outcomes}), encoding="utf-8")
            with contextlib.redirect_stdout(io.StringIO()) as output:
                return mutation.report(*mutation.read_outcomes(path)), output.getvalue()

    def test_a_fault_that_breaks_the_build_does_not_count(self) -> None:
        code, text = self.score("CaughtMutant", "Timeout", "MissedMutant", "Unviable")
        self.assertEqual(code, 0)
        self.assertIn("2 of 3 faults", text)
        self.assertIn("file=engine/core/src/time.rs,line=7::", text)

    def test_too_few_noticed_faults_fail(self) -> None:
        self.assertEqual(self.score("CaughtMutant", "MissedMutant")[0], 1)

    def test_no_fault_to_try_passes(self) -> None:
        self.assertEqual(self.score()[0], 0)


if __name__ == "__main__":
    unittest.main()
