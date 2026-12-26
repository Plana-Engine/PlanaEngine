#!/usr/bin/env python3
"""Test for scripts/ci/cancel_removed_queue_runs.py (CTest `plana_cancel_removed_queue_runs_test`): which merge queue
runs it cancels, with GitHub replaced by hand-made answers. No network needed. Standard library only.
"""

import pathlib
import subprocess
import sys
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import cancel_removed_queue_runs  # noqa: E402


def run(run_id: int, branch: str) -> dict:
    return {"id": run_id, "head_branch": f"gh-readonly-queue/main/{branch}", "html_url": "https://run"}


class CancelRemovedQueueRunsTest(unittest.TestCase):
    def cancelled(self, refused: tuple[int, ...] = ()) -> list[str]:
        """The runs it asks GitHub to cancel, while the queue holds only pr-2 on its new branch."""
        asked = []

        def answer(path: str, *arguments: str):
            if path.startswith("actions/runs?event=merge_group&status=in_progress"):
                return {"workflow_runs": [run(1, "pr-1-old"), run(2, "pr-2-old"), run(3, "pr-2-new")]}
            if path.startswith("actions/runs?event=merge_group"):
                return {"workflow_runs": [run(4, "pr-4-old")] if "status=queued" in path else []}
            if path.startswith("git/matching-refs/"):
                return [{"ref": "refs/heads/gh-readonly-queue/main/pr-2-new"}]
            self.assertEqual(arguments, ("-X", "POST"))
            asked.append(path)
            if any(path == f"actions/runs/{run_id}/cancel" for run_id in refused):
                raise subprocess.CalledProcessError(1, "gh")
            return None

        with mock.patch.object(cancel_removed_queue_runs, "api", answer):
            self.assertEqual(cancel_removed_queue_runs.main(), 0)
        return asked

    def test_only_runs_whose_branch_is_gone_are_cancelled(self) -> None:
        self.assertEqual(self.cancelled(), [f"actions/runs/{run_id}/cancel" for run_id in (1, 2, 4)])

    def test_a_run_that_has_just_ended_does_not_stop_the_others(self) -> None:
        self.assertEqual(len(self.cancelled(refused=(1,))), 3)


if __name__ == "__main__":
    unittest.main()
