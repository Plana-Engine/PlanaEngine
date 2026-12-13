#!/usr/bin/env python3
"""Test for scripts/check_changed_files.py (CTest `plana_check_changed_files_test`): the flags clang-tidy gets for the
compile commands of each compiler. Standard library only.
"""

import pathlib
import sys
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts"))
import check_changed_files  # noqa: E402


def command(msvc: bool) -> list[str]:
    return check_changed_files.tidy_command(
        "engine/core/src/Uuid.cpp", pathlib.Path("config.yaml"), pathlib.Path("build"), msvc
    )


class TidyCommand(unittest.TestCase):
    def test_gcc_only_warning_flags_are_not_findings(self) -> None:
        self.assertIn("--extra-arg=-Wno-unknown-warning-option", command(msvc=False))

    def test_cl_flags_only_for_msvc_compile_commands(self) -> None:
        self.assertIn("--extra-arg=-Wno-unused-command-line-argument", command(msvc=True))
        self.assertNotIn("--extra-arg=-Wno-unused-command-line-argument", command(msvc=False))


if __name__ == "__main__":
    unittest.main()
