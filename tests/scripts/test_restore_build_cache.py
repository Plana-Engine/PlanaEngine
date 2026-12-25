#!/usr/bin/env python3
"""Test for scripts/ci/restore_build_cache.py (CTest `plana_restore_build_cache_test`): which earlier runs' build caches
a CI job starts from, on hand-made artifact data. No network needed. Standard library only.
"""

import pathlib
import sys
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import restore_build_cache  # noqa: E402

REPOSITORY = 1
FORK = 2


def artifact(commit: str, branch: str, repository: int = REPOSITORY, expired: bool = False) -> dict:
    run = {"head_sha": commit, "head_branch": branch, "head_repository_id": repository, "repository_id": REPOSITORY}
    return {"expired": expired, "workflow_run": run}


class ChooseTest(unittest.TestCase):
    def test_takes_the_nearest_commit_of_the_main_line_that_has_a_cache(self):
        older = artifact("main1", "gh-readonly-queue/main/pr-1")
        newer = artifact("main2", "gh-readonly-queue/main/pr-2")
        chosen = restore_build_cache.choose([older, newer], ["main3", "main2", "main1"], "feature")
        self.assertEqual(chosen, (newer, None))

    def test_takes_the_last_run_of_the_same_pull_request(self):
        last = artifact("push2", "feature")
        first = artifact("push1", "feature")
        other = artifact("other", "another")
        self.assertEqual(restore_build_cache.choose([other, last, first], ["main1"], "feature"), (None, last))

    def test_never_takes_an_expired_cache_or_one_a_fork_uploaded(self):
        artifacts = [artifact("main1", "feature", expired=True), artifact("main1", "feature", repository=FORK)]
        self.assertEqual(restore_build_cache.choose(artifacts, ["main1"], "feature"), (None, None))

    def test_a_run_outside_a_pull_request_takes_no_pull_request_cache(self):
        self.assertEqual(restore_build_cache.choose([artifact("push1", "")], [], ""), (None, None))


if __name__ == "__main__":
    unittest.main()
