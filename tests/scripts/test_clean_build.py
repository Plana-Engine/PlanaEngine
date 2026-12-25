#!/usr/bin/env python3
"""Test for scripts/dev/clean_build.py (CTest `plana_clean_build_test`): in a throwaway git repository, finished
worktrees (next to the repository, or in build/ for older ones), idle build folders and old scratch/ outputs are
listed as leftovers; worktrees in use or with uncommitted changes, recent outputs, check_tools and unknown files
are kept. Listing never deletes anything.
--remove-finished-worktrees removes only clean, fully pushed worktrees whose branch is merged or whose upstream is
gone, with their branches, and unlinks links inside without touching their targets; local-only, fresh, dirty and
detached worktrees, worktrees with commits made after the last push, build/ and scratch/ stay.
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

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts", "dev"))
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
            repo = os.path.join(os.path.realpath(temporary), "repo")
            os.makedirs(repo)
            git(repo, "init", "-q", "-b", "main")
            write(os.path.join(repo, ".gitignore"), "build/\n")
            git(repo, "add", ".")
            git(repo, "commit", "-q", "-m", "base")
            build = os.path.join(repo, "build")
            scratch = os.path.join(repo, "scratch")
            trees = os.path.join(os.path.realpath(temporary), "repo.worktrees")
            git(repo, "branch", "merged-work")
            git(repo, "worktree", "add", "-q", os.path.join(trees, "merged"), "merged-work")
            git(repo, "worktree", "add", "-q", "-b", "active-work", os.path.join(trees, "active"))
            write(os.path.join(trees, "active", "new.txt"))
            git(os.path.join(trees, "active"), "add", ".")
            git(os.path.join(trees, "active"), "commit", "-q", "-m", "work")
            git(repo, "branch", "dirty-work")
            git(repo, "worktree", "add", "-q", os.path.join(build, "wt_dirty"), "dirty-work")
            write(os.path.join(build, "wt_dirty", "unsaved.txt"))

            write(os.path.join(build, "old-preset", "CMakeCache.txt"), age_sec=OLD_SEC)
            write(os.path.join(build, "windows-debug", "CMakeCache.txt"))
            write(os.path.join(scratch, "captures", "old.png"), age_sec=OLD_SEC)
            write(os.path.join(scratch, "captures", "new.png"))
            write(os.path.join(scratch, "old_note.txt"), age_sec=OLD_SEC)
            write(os.path.join(build, "check_tools", "tool.txt"), age_sec=OLD_SEC)
            write(os.path.join(build, "notes.txt"), age_sec=OLD_SEC)

            original_root = clean_build.REPO_ROOT
            clean_build.REPO_ROOT = repo
            try:
                leftovers, kept = clean_build.collect(build, scratch, 14.0, 7.0, time.time())
                names = sorted(os.path.relpath(item["path"], repo) for item in leftovers)
                expected = [
                    os.path.join("..", "repo.worktrees", "merged"),
                    os.path.join("build", "old-preset"),
                    os.path.join("scratch", "captures", "old.png"),
                    os.path.join("scratch", "old_note.txt"),
                ]
                self.assertEqual(names, sorted(expected))
                kept_names = {os.path.relpath(item["path"], repo) for item in kept}
                for name in (
                    os.path.join("..", "repo.worktrees", "active"),
                    os.path.join("build", "wt_dirty"),
                    os.path.join("build", "windows-debug"),
                    os.path.join("build", "check_tools"),
                    os.path.join("build", "notes.txt"),
                ):
                    self.assertIn(name, kept_names)

                with contextlib.redirect_stdout(io.StringIO()) as warning:
                    clean_build.main(["--warn", "--build-dir", build, "--scratch-dir", scratch])
                self.assertIn("1 finished worktrees", warning.getvalue())

                with contextlib.redirect_stdout(io.StringIO()) as listing:
                    clean_build.main(["--build-dir", build, "--scratch-dir", scratch])
                self.assertIn("old-preset", listing.getvalue())
            finally:
                clean_build.REPO_ROOT = original_root

            for path in (
                os.path.join(trees, "merged"),
                os.path.join(trees, "active"),
                os.path.join(build, "old-preset"),
                os.path.join(build, "notes.txt"),
            ):
                self.assertTrue(os.path.exists(path), path)
            self.assertTrue(os.path.exists(os.path.join(scratch, "captures", "old.png")))
            worktree_list = subprocess.run(["git", "worktree", "list"], cwd=repo, capture_output=True, text=True)
            self.assertIn("repo.worktrees", worktree_list.stdout)

    def test_remove_finished_worktrees_keeps_unfinished_work(self):
        with tempfile.TemporaryDirectory() as temporary:
            base = os.path.realpath(temporary)
            origin = os.path.join(base, "origin.git")
            repo = os.path.join(base, "repo")
            trees = os.path.join(base, "repo.worktrees")
            git(base, "init", "-q", "--bare", "-b", "main", origin)
            git(base, "clone", "-q", origin, repo)
            write(
                os.path.join(repo, ".gitignore"), "build/\nscratch/\ndownloads/\ncontent/local\ngames/*/content/local\n"
            )
            git(repo, "add", ".")
            git(repo, "commit", "-q", "-m", "base")
            git(repo, "push", "-q", "-u", "origin", "main")

            def add_tree(name, *options, start=None):
                path = os.path.join(trees, name)
                git(repo, "worktree", "add", "-q", *options, path, *([start] if start else []))
                return path

            merged = add_tree("merged", "-b", "merged-work")
            git(merged, "push", "-q", "-u", "origin", "merged-work")
            fresh = add_tree("fresh", "-b", "fresh-work", start="origin/main")
            squashed = add_tree("squashed", "-b", "squashed-work")
            write(os.path.join(squashed, "change.txt"))
            git(squashed, "add", ".")
            git(squashed, "commit", "-q", "-m", "work")
            git(squashed, "push", "-q", "-u", "origin", "squashed-work")
            git(squashed, "push", "-q", "origin", "squashed-work:refs/pull/1/head")  # GitHub makes and keeps this ref
            git(repo, "push", "-q", "origin", "--delete", "squashed-work")
            follow_up = add_tree("follow_up", "-b", "follow-up-work")
            write(os.path.join(follow_up, "change.txt"))
            git(follow_up, "add", ".")
            git(follow_up, "commit", "-q", "-m", "work")
            git(follow_up, "push", "-q", "-u", "origin", "follow-up-work")
            git(follow_up, "push", "-q", "origin", "follow-up-work:refs/pull/2/head")
            git(repo, "push", "-q", "origin", "--delete", "follow-up-work")
            write(os.path.join(follow_up, "later.txt"))
            git(follow_up, "add", ".")
            git(follow_up, "commit", "-q", "-m", "never pushed")
            experiment = add_tree("experiment", "-b", "experiment-work")
            write(os.path.join(experiment, "idea.txt"))
            git(experiment, "add", ".")
            git(experiment, "commit", "-q", "-m", "idea")
            dirty = add_tree("dirty", "-b", "dirty-work")
            write(os.path.join(dirty, "unsaved.txt"))
            local_files = {}
            for name, file in (
                ("local-scene", "content/local/scenes/mine.scene.json"),
                ("game-scene", "games/pong/content/local/mine.scene.json"),
                ("download", "downloads/walk.fbx"),
            ):
                local_files[name] = os.path.join(add_tree(name, "-b", name), *file.split("/"))
                write(local_files[name])
                git(os.path.join(trees, name), "push", "-q", "-u", "origin", name)
            write(os.path.join(merged, "scratch", "capture.png"))
            detached = add_tree("detached", "--detach")
            write(os.path.join(repo, "scratch", "measure.py"), age_sec=OLD_SEC)
            write(os.path.join(repo, "build", "old-preset", "CMakeCache.txt"), age_sec=OLD_SEC)

            shared = os.path.join(base, "shared_models")
            write(os.path.join(shared, "model.bin"))
            link = os.path.join(merged, "content", "local")
            os.makedirs(os.path.dirname(link))
            linked = True
            try:
                if os.name == "nt":
                    subprocess.run(["cmd", "/c", "mklink", "/J", link, shared], check=True, capture_output=True)
                else:
                    os.symlink(shared, link, target_is_directory=True)
            except (OSError, subprocess.CalledProcessError):
                linked = False

            original_root = clean_build.REPO_ROOT
            clean_build.REPO_ROOT = repo
            try:
                with contextlib.redirect_stdout(io.StringIO()) as output:
                    self.assertEqual(clean_build.main(["--remove-finished-worktrees"]), 0)
            finally:
                clean_build.REPO_ROOT = original_root

            for path in (merged, squashed):
                self.assertFalse(os.path.exists(path), path)
                self.assertIn(path, output.getvalue())
            self.assertIn("Freed", output.getvalue())
            self.assertIn(f"Kept worktree {follow_up}: follow-up-work has 1 commits", output.getvalue())
            for path in (experiment, dirty, detached, fresh, follow_up):
                self.assertTrue(os.path.isdir(path), path)
            for name, file in local_files.items():
                self.assertTrue(os.path.isfile(file), file)
                kept = f"Kept worktree {os.path.join(trees, name)}: {os.path.relpath(file, os.path.join(trees, name))}"
                self.assertIn(kept, output.getvalue())
            branches = subprocess.run(
                ["git", "branch", "--format=%(refname:short)"], cwd=repo, capture_output=True, text=True
            ).stdout.split()
            self.assertNotIn("merged-work", branches)
            self.assertNotIn("squashed-work", branches)
            self.assertIn("follow-up-work", branches)
            self.assertIn("experiment-work", branches)
            self.assertIn("dirty-work", branches)
            self.assertIn("fresh-work", branches)
            self.assertTrue(os.path.isfile(os.path.join(repo, "scratch", "measure.py")))
            self.assertTrue(os.path.isfile(os.path.join(repo, "build", "old-preset", "CMakeCache.txt")))
            if linked:
                self.assertTrue(os.path.isfile(os.path.join(shared, "model.bin")))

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
