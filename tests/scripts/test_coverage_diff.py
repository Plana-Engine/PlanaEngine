#!/usr/bin/env python3
"""Test for scripts/ci/coverage_diff.py: which added lines leave the changed-line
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


def counted_lines(plain: list[str], colored: list[str]) -> list[str]:
    """The added lines of one hunk that are still counted."""
    header = ["diff --git a/engine/rhi/src/a.rs b/engine/rhi/src/a.rs", "@@ -1,9 +1,9 @@"]
    with tempfile.TemporaryDirectory() as folder:
        output = pathlib.Path(folder) / "changed.diff"
        with (
            mock.patch.object(coverage_diff, "git_diff", side_effect=[header + plain, header + colored]),
            mock.patch.object(sys, "argv", ["coverage_diff.py", "main", str(output)]),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            coverage_diff.main()
        return [line for line in output.read_text(encoding="utf-8").split("\n") if line.startswith("+")]


class CountedLines(unittest.TestCase):
    def test_only_moved_lines_leave_the_count(self) -> None:
        moved = "+    moved();"
        failure = '+    bail!("device");'
        colored = [coverage_diff.MOVED_COLOR + moved, "\x1b[32m" + failure]
        self.assertEqual(counted_lines([moved, failure], colored), [failure])

    def test_calls_of_the_log_macros_leave_the_count(self) -> None:
        added = [
            '+log::warn!("one line");',
            "+after();",
            "+    log::error!(",
            '+        "{name}",',
            "+    );",
            "+last();",
        ]
        self.assertEqual(counted_lines(added, added), ["+after();", "+last();"])


if __name__ == "__main__":
    unittest.main()
