#!/usr/bin/env python3
"""Test for scripts/clean_build.py (CTest `plana_clean_build_test`): in a throwaway git repository, finished
worktrees, idle build folders and old scratch/ outputs are listed as leftovers; worktrees in use or with uncommitted
changes, recent outputs, quick_check and unknown files are kept. Listing never deletes anything.
--remove-empty-dirs removes nested empty folders but never enters .git, git-ignored folders or nested repositories.
Standard library and git only."""

import contextlib
import io
import os
import subprocess
import sys
import tempfile
import time
import unittest

sys.dont_write_bytecode = True
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import clean_build  # noqa: E402

OLD_SEC = 30 * 24 * 3600


def git(cwd, *args):
    subprocess.run(
        ["git", "-c", "user.name=test", "-c", "user.email=test@example.com", *args],
        cwd=cwd,
        check=True,
        capture_output=True,
    )


def write(path, text="x", age_sec=0):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text)
    stamp = time.time() - age_sec
    os.utime(path, (stamp, stamp))
    os.utime(os.path.dirname(path), (stamp, stamp))


class CleanBuildTest(unittest.TestCase):
    def test_lists_leftovers_without_deleting(self):
        with tempfile.TemporaryDirectory() as temporary:
            # Long path form: on Windows the temp folder can come as an 8.3 short name, git prints long names.
            repo = os.path.realpath(temporary)
            git(repo, "init", "-q", "-b", "main")
            write(os.path.join(repo, ".gitignore"), "build/\n")
            git(repo, "add", ".")
            git(repo, "commit", "-q", "-m", "base")
            build = os.path.join(repo, "build")
            scratch = os.path.join(repo, "scratch")
            # Merged branch: its tip is in main.
            git(repo, "branch", "merged-work")
            git(repo, "worktree", "add", "-q", os.path.join(build, "wt_merged"), "merged-work")
            # Branch with a commit main does not have: in use.
            git(repo, "worktree", "add", "-q", "-b", "active-work", os.path.join(build, "wt_active"))
            write(os.path.join(build, "wt_active", "new.txt"))
            git(os.path.join(build, "wt_active"), "add", ".")
            git(os.path.join(build, "wt_active"), "commit", "-q", "-m", "work")
            # Merged, but with an uncommitted file: never removed.
            git(repo, "branch", "dirty-work")
            git(repo, "worktree", "add", "-q", os.path.join(build, "wt_dirty"), "dirty-work")
            write(os.path.join(build, "wt_dirty", "unsaved.txt"))

            write(os.path.join(build, "old-preset", "CMakeCache.txt"), age_sec=OLD_SEC)
            write(os.path.join(build, "windows-debug", "CMakeCache.txt"))
            write(os.path.join(scratch, "captures", "old.png"), age_sec=OLD_SEC)
            write(os.path.join(scratch, "captures", "new.png"))
            write(os.path.join(scratch, "old_note.txt"), age_sec=OLD_SEC)
            write(os.path.join(build, "quick_check", "tool.txt"), age_sec=OLD_SEC)
            write(os.path.join(build, "notes.txt"), age_sec=OLD_SEC)

            original_root = clean_build.REPO_ROOT
            clean_build.REPO_ROOT = repo
            try:
                leftovers, kept = clean_build.collect(build, scratch, 14.0, 7.0, time.time())
                names = sorted(os.path.relpath(item["path"], repo) for item in leftovers)
                expected = [
                    os.path.join("build", "wt_merged"),
                    os.path.join("build", "old-preset"),
                    os.path.join("scratch", "captures", "old.png"),
                    os.path.join("scratch", "old_note.txt"),
                ]
                self.assertEqual(names, sorted(expected))
                kept_names = {os.path.relpath(item["path"], build) for item in kept}
                for name in ("wt_active", "wt_dirty", "windows-debug", "quick_check", "notes.txt"):
                    self.assertIn(name, kept_names)

                with contextlib.redirect_stdout(io.StringIO()) as warning:
                    clean_build.main(["--warn", "--build-dir", build, "--scratch-dir", scratch])
                self.assertIn("1 finished worktrees", warning.getvalue())

                with contextlib.redirect_stdout(io.StringIO()) as listing:
                    clean_build.main(["--build-dir", build, "--scratch-dir", scratch])
                self.assertIn("old-preset", listing.getvalue())
            finally:
                clean_build.REPO_ROOT = original_root

            for name in ("wt_merged", "old-preset", "wt_active", "notes.txt"):
                self.assertTrue(os.path.exists(os.path.join(build, name)), name)
            self.assertTrue(os.path.exists(os.path.join(scratch, "captures", "old.png")))
            worktree_list = subprocess.run(["git", "worktree", "list"], cwd=repo, capture_output=True, text=True)
            self.assertIn("wt_merged", worktree_list.stdout)

    def test_remove_empty_dirs_skips_git_and_ignored_folders(self):
        with tempfile.TemporaryDirectory() as temporary:
            repo = os.path.realpath(temporary)
            git(repo, "init", "-q", "-b", "main")
            write(os.path.join(repo, ".gitignore"), "build/\n/content/local/\n")
            write(os.path.join(repo, "docs", "keep.md"))
            git(repo, "add", ".")
            git(repo, "commit", "-q", "-m", "base")
            empty_folders = [
                os.path.join("docs", "old", "nested", "deeper"),
                os.path.join("scripts", "moved"),
            ]
            kept_folders = [
                os.path.join("build", "windows-debug", "empty"),
                os.path.join("content", "local", "models", "empty"),
                os.path.join("vendor", "library", "empty"),
                os.path.join("content", "with_file"),
            ]
            for folder in empty_folders + kept_folders:
                os.makedirs(os.path.join(repo, folder))
            write(os.path.join(repo, "content", "with_file", "data.json"))
            git(os.path.join(repo, "vendor", "library"), "init", "-q")  # nested repository: its .git is never entered
            git_empty = os.path.join(repo, ".git", "refs", "tags")
            os.makedirs(git_empty, exist_ok=True)

            original_root = clean_build.REPO_ROOT
            clean_build.REPO_ROOT = repo
            try:
                with contextlib.redirect_stdout(io.StringIO()) as output:
                    clean_build.main(["--remove-empty-dirs"])
            finally:
                clean_build.REPO_ROOT = original_root

            for folder in empty_folders:
                self.assertFalse(os.path.exists(os.path.join(repo, folder)), folder)
                self.assertIn(folder, output.getvalue())
            self.assertFalse(os.path.exists(os.path.join(repo, "docs", "old")))
            self.assertFalse(os.path.exists(os.path.join(repo, "scripts")))
            self.assertTrue(os.path.isfile(os.path.join(repo, "docs", "keep.md")))
            for folder in kept_folders:
                self.assertTrue(os.path.isdir(os.path.join(repo, folder)), folder)
            self.assertTrue(os.path.isdir(git_empty))


if __name__ == "__main__":
    unittest.main()
