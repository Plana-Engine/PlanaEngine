#!/usr/bin/env python3
"""Test for scripts/check_pr_stack.py (CTest `plana_check_pr_stack_test`): in a throwaway git repository, a branch
stacked on another pull request's branch is recognized as stacked from either side, still carries the lower pull
request's commits after main squash-merges it, and the printed `git rebase --onto` point leaves only its own commit;
the stack rules (base main, upper pull requests are drafts) on hand-made pull request data. Standard library and git
only."""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import check_pr_stack  # noqa: E402
from check_open_pr_conflicts import PullRequest, carried_commits, own_commits  # noqa: E402


def git(cwd, *args):
    return subprocess.run(["git", *args], cwd=cwd, check=True, capture_output=True, text=True).stdout.strip()


class StackedBranchTest(unittest.TestCase):
    def setUp(self):
        self.repository = tempfile.mkdtemp(prefix="plana_pr_stack_")
        self.previous_directory = os.getcwd()
        git(self.repository, "init", "--quiet", "--initial-branch=main")
        git(self.repository, "config", "user.email", "test@example.com")
        git(self.repository, "config", "user.name", "Test")
        self.commit({"shared.txt": "one\ntwo\nthree\n"}, "base")
        os.chdir(self.repository)
        git(self.repository, "switch", "--quiet", "-c", "lower")
        self.commit({"shared.txt": "ONE\ntwo\nthree\n"}, "lower 1")
        self.commit({"shared.txt": "ONE\nTWO\nthree\n"}, "lower 2")
        self.lower_commits = tuple(git(self.repository, "rev-list", "main..lower").split())
        git(self.repository, "switch", "--quiet", "-c", "upper")
        self.commit({"shared.txt": "ONE\nTWO\nTHREE\n"}, "upper")
        self.lower = PullRequest(1, "lower", "lower", commits=self.lower_commits)

    def tearDown(self):
        os.chdir(self.previous_directory)
        shutil.rmtree(self.repository, ignore_errors=True)

    def commit(self, files, message):
        for name, text in files.items():
            with open(os.path.join(self.repository, name), "w", encoding="utf-8", newline="\n") as file:
                file.write(text)
        git(self.repository, "add", "--", *files)
        git(self.repository, "commit", "--quiet", "-m", message)

    def squash_merge_lower(self):
        git(self.repository, "switch", "--quiet", "main")
        git(self.repository, "merge", "--quiet", "--squash", "lower")
        git(self.repository, "commit", "--quiet", "-m", "lower (#1)")
        git(self.repository, "switch", "--quiet", "upper")

    def test_stacked_branches_share_commits_from_either_side(self):
        upper = PullRequest(2, "upper", "upper", commits=tuple(git(self.repository, "rev-list", "main..upper").split()))
        self.assertTrue(carried_commits(self.lower, own_commits("main", "upper")))
        self.assertTrue(carried_commits(upper, own_commits("main", "lower")))

    def test_after_the_squash_merge_the_rebase_point_drops_the_lower_commits(self):
        self.squash_merge_lower()
        carried = check_pr_stack.merged_carried([self.lower], own_commits("main"))
        self.assertEqual(carried, [(self.lower, git(self.repository, "rev-parse", "lower"))])
        git(self.repository, "rebase", "--quiet", "--onto", "main", carried[0][1])
        self.assertEqual(git(self.repository, "log", "--format=%s", "main..HEAD"), "upper")
        self.assertEqual(check_pr_stack.merged_carried([self.lower], own_commits("main")), [])

    def test_an_unrelated_merged_pull_request_is_not_carried(self):
        git(self.repository, "switch", "--quiet", "-c", "alone", "main")
        self.commit({"other.txt": "alone\n"}, "alone")
        self.squash_merge_lower()
        git(self.repository, "switch", "--quiet", "alone")
        self.assertEqual(check_pr_stack.merged_carried([self.lower], own_commits("main")), [])


class StackRulesTest(unittest.TestCase):
    OWN = ["upper", "lower2", "lower1"]
    LOWER = PullRequest(1, "lower", "lower", commits=("lower1", "lower2"))

    def test_a_base_other_than_main_is_refused(self):
        current = PullRequest(2, "upper", "upper", base="lower", draft=True)
        problems = check_pr_stack.stacked_problems(current, [], self.OWN)
        self.assertEqual(len(problems), 1)
        self.assertIn("gh pr edit 2 --base main", problems[0])

    def test_an_upper_pull_request_on_a_ready_one_must_be_a_draft(self):
        ready = PullRequest(2, "upper", "upper")
        self.assertIn("--undo", check_pr_stack.stacked_problems(ready, [self.LOWER], self.OWN)[0])
        self.assertIn("--draft", check_pr_stack.stacked_problems(None, [self.LOWER], self.OWN)[0])
        draft = PullRequest(2, "upper", "upper", draft=True)
        self.assertEqual(check_pr_stack.stacked_problems(draft, [self.LOWER], self.OWN), [])

    def test_the_lower_ready_pull_request_with_a_draft_on_top_is_fine(self):
        upper = PullRequest(2, "upper", "upper", draft=True, commits=("lower1", "lower2", "upper"))
        self.assertEqual(check_pr_stack.stacked_problems(self.LOWER, [upper], ["lower2", "lower1"]), [])

    def test_unrelated_ready_pull_requests_are_fine(self):
        other = PullRequest(3, "other", "other", commits=("other1",))
        self.assertEqual(check_pr_stack.stacked_problems(None, [other], self.OWN), [])


if __name__ == "__main__":
    unittest.main()
