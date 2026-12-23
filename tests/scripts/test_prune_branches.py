#!/usr/bin/env python3
"""Test for scripts/ci/prune_branches.py (CTest `plana_prune_branches_test`): which branches it deletes, keeps or
lists as stale, and which Actions caches it deletes, on hand-made pull request data. No network needed. Standard
library only.
"""

import contextlib
import datetime
import io
import pathlib
import sys
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import prune_branches  # noqa: E402

NOW = datetime.datetime(2026, 12, 7, 0, 0, tzinfo=datetime.timezone.utc)


def days_ago(days: float) -> datetime.datetime:
    return NOW - datetime.timedelta(days=days)


def pull(number: int, state: str, merged: bool = False, closed_days_ago: float = 3.0, sha: str = "tip") -> dict:
    closed = days_ago(closed_days_ago).isoformat().replace("+00:00", "Z") if state == "closed" else None
    return {
        "number": number,
        "state": state,
        "merged_at": closed if merged else None,
        "closed_at": closed,
        "head": {"sha": sha},
    }


class Decide(unittest.TestCase):
    def verdict(self, name: str, pulls: list[dict], commit_days_ago: float = 0.0) -> str:
        return prune_branches.decide(name, "tip", pulls, days_ago(commit_days_ago), NOW)[0]

    def test_main_and_merge_queue_are_never_deleted(self) -> None:
        self.assertEqual(self.verdict("main", [pull(1, "closed", merged=True)], 30), "keep")
        self.assertEqual(self.verdict("gh-readonly-queue/main/pr-5-abc", [], 30), "keep")

    def test_open_pull_request_keeps_the_branch(self) -> None:
        self.assertEqual(self.verdict("claude/a", [pull(1, "closed", merged=True), pull(2, "open")]), "keep")

    def test_merged_pull_request_deletes_the_branch(self) -> None:
        self.assertEqual(self.verdict("claude/a", [pull(1, "closed", merged=True, closed_days_ago=0.1)]), "delete")

    def test_closed_without_merging_waits_a_day(self) -> None:
        self.assertEqual(self.verdict("claude/a", [pull(1, "closed", closed_days_ago=0.5)]), "keep")
        self.assertEqual(self.verdict("claude/a", [pull(1, "closed", closed_days_ago=1.5)]), "delete")

    def test_commits_pushed_after_the_pull_request_keep_the_branch(self) -> None:
        merged = pull(1, "closed", merged=True, closed_days_ago=30, sha="old")
        self.assertEqual(self.verdict("claude/a", [merged]), "keep")
        self.assertEqual(self.verdict("claude/a", [merged], 10), "stale")
        self.assertEqual(self.verdict("scratch/a", [merged], 2), "keep")

    def test_a_merged_pull_request_does_not_hide_a_just_closed_one(self) -> None:
        merged = pull(1, "closed", merged=True, sha="old")
        self.assertEqual(self.verdict("claude/a", [merged, pull(2, "closed", closed_days_ago=0.1)]), "keep")
        self.assertEqual(self.verdict("claude/a", [merged, pull(2, "closed", closed_days_ago=2)]), "delete")

    def test_scratch_branch_without_pull_request_goes_after_a_day(self) -> None:
        self.assertEqual(self.verdict("scratch/images", [], 0.5), "keep")
        self.assertEqual(self.verdict("scratch/images", [], 2), "delete")

    def test_other_branch_without_pull_request_is_only_listed(self) -> None:
        self.assertEqual(self.verdict("claude/work", [], 3), "keep")
        self.assertEqual(self.verdict("claude/work", [], 10), "stale")


class Main(unittest.TestCase):
    def run_main(self, pages) -> tuple[int, str]:
        output = io.StringIO()
        with (
            mock.patch.object(prune_branches, "get_pages", side_effect=pages),
            mock.patch.object(prune_branches, "get_json", return_value=None),
            mock.patch.object(prune_branches, "github", side_effect=AssertionError("nothing may be deleted")),
            contextlib.redirect_stdout(output),
        ):
            return prune_branches.main(["--repository", "o/r"]), output.getvalue()

    def test_a_branch_whose_pull_requests_cannot_be_listed_is_kept(self) -> None:
        scratch = {"name": "scratch/a", "commit": {"sha": "tip"}}
        status, output = self.run_main(
            lambda path, field=None: [scratch] if path.endswith("/branches") else None,
        )
        self.assertEqual(status, 0)
        self.assertIn("failed: scratch/a", output)

    def test_no_branch_list_is_a_failure(self) -> None:
        self.assertEqual(self.run_main(lambda path, field=None: None)[0], 1)


class DecideCache(unittest.TestCase):
    def verdict(self, ref: str) -> str:
        return prune_branches.decide_cache(ref, open_pull_numbers={7}, branch_names={"main", "claude/live"})[0]

    def test_main_and_merge_queue_caches_are_never_deleted(self) -> None:
        self.assertEqual(self.verdict("refs/heads/main"), "keep")
        self.assertEqual(self.verdict("refs/heads/gh-readonly-queue/main/pr-5-abc"), "keep")

    def test_pull_request_cache_goes_once_the_pull_request_is_not_open(self) -> None:
        self.assertEqual(self.verdict("refs/pull/7/merge"), "keep")
        self.assertEqual(self.verdict("refs/pull/8/merge"), "delete")

    def test_branch_cache_goes_once_the_branch_is_deleted(self) -> None:
        self.assertEqual(self.verdict("refs/heads/claude/live"), "keep")
        self.assertEqual(self.verdict("refs/heads/claude/gone"), "delete")

    def test_other_refs_are_kept(self) -> None:
        self.assertEqual(self.verdict("refs/tags/v1"), "keep")


if __name__ == "__main__":
    unittest.main()
