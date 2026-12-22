#!/usr/bin/env python3
"""Test for scripts/ci/coverage_diff.py (CTest `plana_coverage_diff_test`): which added lines leave the changed-line
count, on a hand-made diff. Standard library only.
"""

import contextlib
import io
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import coverage_diff  # noqa: E402


def counted_lines(file: str, hunk: list[str]) -> list[str]:
    """The added lines of one hunk that are still counted."""
    diff = [f"diff --git a/{file} b/{file}", "@@ -1,9 +1,9 @@", *hunk]
    with tempfile.TemporaryDirectory() as folder:
        output = pathlib.Path(folder) / "changed.diff"
        with (
            mock.patch.object(coverage_diff, "git_diff", return_value=diff),
            mock.patch.object(sys, "argv", ["coverage_diff.py", "main", str(output)]),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            coverage_diff.main()
        return [line for line in output.read_text(encoding="utf-8").split("\n") if line.startswith("+")]


class GpuFailureReturns(unittest.TestCase):
    def test_the_whole_statement_leaves_the_count(self) -> None:
        hunk = ["-    return Old();", "+    return core::Fail(", '+        "device"', "+    );", "+    Next();"]
        self.assertEqual(counted_lines("engine/rhi/src/A.cpp", hunk), ["+    Next();"])
        self.assertEqual(len(counted_lines("engine/world/src/A.cpp", hunk)), 4)

    def test_the_statement_ends_at_an_unchanged_line(self) -> None:
        hunk = [
            "-    return core::Error(",
            "+    return core::Fail(",
            '         "device"',
            "     );",
            "+    if (New()) {",
        ]
        self.assertEqual(counted_lines("engine/render/src/A.cpp", hunk), ["+    if (New()) {"])


if __name__ == "__main__":
    unittest.main()
