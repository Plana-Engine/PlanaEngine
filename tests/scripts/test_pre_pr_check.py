#!/usr/bin/env python3
"""Test for scripts/check/pre_pr_check.ps1 (CTest `plana_pre_pr_check_test`): step 0 (`committed`) rejects modified,
staged, and untracked files immediately before any merge, build, or WSL check runs, while ignoring `.gitignore` paths.
Windows only."""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))


def run_git(repository: str, *arguments: str) -> None:
    subprocess.run(["git", *arguments], cwd=repository, capture_output=True, check=True)


def make_test_repository(temporary: str) -> str:
    for group, name in (("check", "pre_pr_check.ps1"), ("dev", "build_helpers.ps1"), ("dev", "clean_build.py")):
        os.makedirs(os.path.join(temporary, "scripts", group), exist_ok=True)
        shutil.copy2(os.path.join(ROOT, "scripts", group, name), os.path.join(temporary, "scripts", group, name))
    with open(os.path.join(temporary, ".gitignore"), "w", encoding="utf-8") as handle:
        handle.write("/scratch/\n")
    with open(os.path.join(temporary, "tracked.txt"), "w", encoding="utf-8") as handle:
        handle.write("initial\n")
    run_git(temporary, "init", "--quiet")
    run_git(temporary, "config", "user.email", "test@example.com")
    run_git(temporary, "config", "user.name", "Test")
    run_git(temporary, "add", ".gitignore", "tracked.txt", "scripts")
    run_git(temporary, "commit", "--quiet", "-m", "initial")
    return os.path.join(temporary, "scripts", "check", "pre_pr_check.ps1")


def run_pre_pr_check(script_path: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script_path],
        capture_output=True,
        text=True,
        check=False,
    )


@unittest.skipUnless(sys.platform == "win32", "pre_pr_check.ps1 is Windows PowerShell")
class PrePrCheckCommittedGateTest(unittest.TestCase):
    def test_modified_tracked_file_fails_immediately(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            script_path = make_test_repository(temporary)
            with open(os.path.join(temporary, "tracked.txt"), "w", encoding="utf-8") as handle:
                handle.write("edited\n")
            result = run_pre_pr_check(script_path)
            self.assertEqual(result.returncode, 1)
            self.assertIn("FAIL committed", result.stdout)
            self.assertIn("tracked.txt", result.stdout)
            self.assertIn("scripts/check/format.ps1", result.stdout)
            self.assertNotIn("--- stack ---", result.stdout)

    def test_staged_uncommitted_file_fails_immediately(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            script_path = make_test_repository(temporary)
            staged_file = os.path.join(temporary, "staged.txt")
            with open(staged_file, "w", encoding="utf-8") as handle:
                handle.write("staged\n")
            run_git(temporary, "add", "staged.txt")
            result = run_pre_pr_check(script_path)
            self.assertEqual(result.returncode, 1)
            self.assertIn("FAIL committed", result.stdout)
            self.assertIn("staged.txt", result.stdout)
            self.assertNotIn("--- stack ---", result.stdout)

    def test_untracked_file_fails_while_gitignored_scratch_passes_committed_gate(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            script_path = make_test_repository(temporary)
            os.makedirs(os.path.join(temporary, "scratch"), exist_ok=True)
            with open(os.path.join(temporary, "scratch", "ignored.txt"), "w", encoding="utf-8") as handle:
                handle.write("ignored\n")
            untracked = os.path.join(temporary, "leftover.txt")
            with open(untracked, "w", encoding="utf-8") as handle:
                handle.write("untracked\n")

            dirty_result = run_pre_pr_check(script_path)
            self.assertEqual(dirty_result.returncode, 1)
            self.assertIn("FAIL committed", dirty_result.stdout)
            self.assertIn("leftover.txt", dirty_result.stdout)

            os.remove(untracked)
            with open(
                os.path.join(temporary, "scripts", "check", "check_pr_stack.py"), "w", encoding="utf-8"
            ) as handle:
                handle.write("import sys\nsys.exit(1)\n")
            run_git(temporary, "add", "scripts/check/check_pr_stack.py")
            run_git(temporary, "commit", "--quiet", "-m", "add stub stack check")

            clean_result = run_pre_pr_check(script_path)
            self.assertIn("PASS committed", clean_result.stdout)
            self.assertIn("--- stack ---", clean_result.stdout)


if __name__ == "__main__":
    unittest.main()
