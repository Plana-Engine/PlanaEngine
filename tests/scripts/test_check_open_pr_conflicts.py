#!/usr/bin/env python3
"""Test for scripts/check_open_pr_conflicts.py (CTest `plana_check_open_pr_conflicts_test`): in a throwaway git
repository, a pull request that edits the same lines as the current branch is reported with the file, one that edits
other lines or other files is not, and one that conflicts with main only in files the current branch leaves alone is
not reported either. Standard library and git only."""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import check_open_pr_conflicts  # noqa: E402


def git(cwd, *args):
    subprocess.run(["git", *args], cwd=cwd, check=True, capture_output=True)


class OpenPullRequestConflictsTest(unittest.TestCase):
    def setUp(self):
        self.repository = tempfile.mkdtemp(prefix="plana_open_pr_conflicts_")
        self.previous_directory = os.getcwd()
        git(self.repository, "init", "--quiet", "--initial-branch=main")
        git(self.repository, "config", "user.email", "test@example.com")
        git(self.repository, "config", "user.name", "Test")
        self.write("shared.txt", "one\ntwo\nthree\nfour\nfive\nsix\n")
        self.write("other.txt", "base\n")
        self.commit("base")
        os.chdir(self.repository)

    def tearDown(self):
        os.chdir(self.previous_directory)
        shutil.rmtree(self.repository, ignore_errors=True)

    def write(self, name, text):
        with open(os.path.join(self.repository, name), "w", encoding="utf-8", newline="\n") as file:
            file.write(text)

    def commit(self, message):
        git(self.repository, "add", "-A")
        git(self.repository, "commit", "--quiet", "-m", message)

    def branch(self, name, edits):
        git(self.repository, "switch", "--quiet", "-c", name, "main")
        for file_name, text in edits.items():
            self.write(file_name, text)
        self.commit(name)

    def make_current_branch(self):
        self.branch("mine", {"shared.txt": "ONE\ntwo\nthree\nfour\nfive\nsix\n"})

    def test_same_lines_conflict_names_the_file(self):
        self.branch("theirs", {"shared.txt": "uno\ntwo\nthree\nfour\nfive\nsix\n"})
        self.make_current_branch()
        self.assertEqual(check_open_pr_conflicts.conflicts_with("theirs", "main"), ["shared.txt"])

    def test_other_lines_and_other_files_merge(self):
        self.branch("theirs", {"shared.txt": "one\ntwo\nthree\nfour\nfive\nSIX\n", "other.txt": "changed\n"})
        self.make_current_branch()
        self.assertEqual(check_open_pr_conflicts.conflicts_with("theirs", "main"), [])

    def test_conflict_with_main_outside_this_branch_is_not_reported(self):
        self.branch("theirs", {"other.txt": "theirs\n"})
        git(self.repository, "switch", "--quiet", "main")
        self.write("other.txt", "main moved on\n")
        self.commit("main moves")
        self.make_current_branch()
        self.assertEqual(check_open_pr_conflicts.conflicting_files("HEAD", "theirs"), ["other.txt"])
        self.assertEqual(check_open_pr_conflicts.conflicts_with("theirs", "main"), [])


if __name__ == "__main__":
    unittest.main()
