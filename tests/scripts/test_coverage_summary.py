#!/usr/bin/env python3
"""Test for scripts/ci/coverage_summary.py: whole-engine and per-module line
coverage from hand-made lcov reports. Standard library only.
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


def report(name: str, counts: list[int]) -> str:
    lines = "".join(f"DA:{number},{count}\n" for number, count in enumerate(counts, start=1))
    return f"SF:{REPO_ROOT / name}\nFN:1,first\n{lines}LF:{len(counts)}\nend_of_record\n"


REPORTS = [
    report("engine/world/src/world.rs", [1, 0, 0, 0]) + report("tools/editor/src/panel.rs", [0, 0]),
    report("engine/world/src/world.rs", [2, 5, 0, 0]) + report("games/horror_sample/src/game.rs", [1, 0]),
]


class Summarize(unittest.TestCase):
    def test_modules_are_the_first_two_path_parts(self) -> None:
        self.assertEqual(coverage.module_of("engine/world/src/world.rs"), "engine/world")
        self.assertEqual(coverage.module_of("games/horror_sample/src/game.rs"), "games/horror_sample")

    def test_a_line_that_one_job_ran_is_covered(self) -> None:
        files = coverage.merge_reports(REPORTS)
        self.assertEqual(files["engine/world/src/world.rs"], {1: 3, 2: 5, 3: 0, 4: 0})
        result = coverage.summarize(files)
        self.assertEqual((result["line_covered"], result["line_total"]), (3, 8))
        self.assertEqual(result["line_percent"], 37.5)
        by_module = {m["module"]: m for m in result["modules"]}
        self.assertEqual(by_module["engine/world"]["line_percent"], 50.0)
        self.assertEqual(by_module["tools/editor"]["line_percent"], 0.0)
        self.assertEqual([m["module"] for m in result["modules"]], sorted(by_module))

    def test_no_lines_is_zero_percent(self) -> None:
        self.assertEqual(coverage.summarize({})["line_percent"], 0.0)


class CommandLine(unittest.TestCase):
    def test_writes_every_report(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = pathlib.Path(folder)
            inputs = [root / f"{index}.lcov" for index in range(len(REPORTS))]
            for path, text in zip(inputs, REPORTS, strict=True):
                path.write_text(text, encoding="utf-8")
            command = [sys.executable, "-B", str(SCRIPT), *map(str, inputs), "--merged", str(root / "merged.info")]
            command += ["--summary", str(root / "summary.md"), "--json", str(root / "out.json")]
            completed = subprocess.run(command, capture_output=True, text=True, check=True)
            self.assertIn("Engine line coverage: 37.5%", completed.stdout)
            self.assertIn("| engine/world | 2 | 4 | 50.0 |", (root / "summary.md").read_text(encoding="utf-8"))
            self.assertEqual(json.loads((root / "out.json").read_text(encoding="utf-8"))["line_total"], 8)
            self.assertIn(
                "SF:engine/world/src/world.rs\nDA:1,3\nDA:2,5\nDA:3,0\n",
                (root / "merged.info").read_text(encoding="utf-8"),
            )


if __name__ == "__main__":
    unittest.main()
