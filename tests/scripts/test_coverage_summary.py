#!/usr/bin/env python3
"""Test for scripts/ci/coverage_summary.py: whole-engine and per-module line
coverage from a hand-made summary of cargo-llvm-cov. Standard library only.
"""

import json
import pathlib
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
SCRIPT = REPO_ROOT / "scripts" / "ci" / "coverage_summary.py"
sys.path.insert(0, str(SCRIPT.parent))
import coverage_summary as coverage  # noqa: E402


def file(name: str, covered: int, count: int) -> dict:
    return {"filename": str(REPO_ROOT / name), "summary": {"lines": {"covered": covered, "count": count}}}


SUMMARY = {
    "data": [
        {
            "files": [
                file("engine/world/src/world.rs", 80, 100),
                file("engine/world/src/lib.rs", 10, 20),
                file("tools/editor/src/panel.rs", 0, 30),
                file("games/third_person_sample/src/game.rs", 5, 10),
            ]
        }
    ]
}


class Summarize(unittest.TestCase):
    def test_modules_are_the_first_two_path_parts(self) -> None:
        self.assertEqual(coverage.module_of("engine/world/src/world.rs"), "engine/world")
        self.assertEqual(coverage.module_of("games/third_person_sample/src/game.rs"), "games/third_person_sample")

    def test_totals_and_modules(self) -> None:
        result = coverage.summarize(SUMMARY)
        self.assertEqual((result["line_covered"], result["line_total"]), (95, 160))
        self.assertEqual(result["line_percent"], 59.4)
        by_module = {m["module"]: m for m in result["modules"]}
        self.assertEqual(by_module["engine/world"]["line_percent"], 75.0)
        self.assertEqual(by_module["tools/editor"]["line_percent"], 0.0)
        self.assertEqual([m["module"] for m in result["modules"]], sorted(by_module))

    def test_no_lines_is_zero_percent(self) -> None:
        self.assertEqual(coverage.summarize({"data": [{"files": []}]})["line_percent"], 0.0)


class CommandLine(unittest.TestCase):
    def test_writes_summary_and_json(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = pathlib.Path(folder)
            (root / "llvm.json").write_text(json.dumps(SUMMARY), encoding="utf-8")
            completed = subprocess.run(
                [
                    sys.executable,
                    "-B",
                    str(SCRIPT),
                    str(root / "llvm.json"),
                    "--summary",
                    str(root / "summary.md"),
                    "--json",
                    str(root / "out.json"),
                ],
                capture_output=True,
                text=True,
                check=True,
            )
            self.assertIn("Engine line coverage: 59.4%", completed.stdout)
            self.assertIn("| engine/world | 90 | 120 | 75.0 |", (root / "summary.md").read_text(encoding="utf-8"))
            self.assertEqual(json.loads((root / "out.json").read_text(encoding="utf-8"))["line_total"], 160)


if __name__ == "__main__":
    unittest.main()
