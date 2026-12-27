#!/usr/bin/env python3
"""Test for scripts/ci/coverage_counts.py (CTest `plana_coverage_counts_test`): which objects the changed-line check
reads. Standard library and git only.
"""

import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import coverage_counts  # noqa: E402


def git(folder: pathlib.Path, *arguments: str) -> None:
    identity = ["-c", "user.name=test", "-c", "user.email=test@example.invalid"]
    subprocess.run(["git", "-C", str(folder), *identity, *arguments], check=True, capture_output=True)


class ChangedObjects(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = pathlib.Path(temporary.name)

    def test_changed_files_are_those_the_check_counts(self) -> None:
        git(self.folder, "init", "-q")
        for name in ("engine/core/src/Json.cpp", "engine/core/src/Name.cpp", "docs/Plan.md"):
            path = self.folder / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("1\n")
        git(self.folder, "add", "-A")
        git(self.folder, "commit", "-q", "-m", "base")
        for name in ("engine/core/src/Json.cpp", "docs/Plan.md"):
            (self.folder / name).write_text("2\n")
        git(self.folder, "commit", "-q", "-a", "-m", "change")
        self.addCleanup(os.chdir, os.getcwd())
        os.chdir(self.folder)
        self.assertEqual(coverage_counts.changed_file_names("HEAD^1"), [b"Json.cpp"])

    def test_an_object_counts_for_every_file_its_notes_name(self) -> None:
        counts = self.folder / "World.cpp.gcda"
        counts.write_bytes(b"")
        counts.with_suffix(".gcno").write_bytes(b"\x00/r/engine/world/src/World.cpp\x00/r/engine/core/Json.h\x00")
        self.assertTrue(coverage_counts.holds_code_of(counts, [b"Other.h", b"Json.h"]))
        self.assertFalse(coverage_counts.holds_code_of(counts, [b"Other.h"]))
        self.assertFalse(coverage_counts.holds_code_of(counts, []))


if __name__ == "__main__":
    unittest.main()
