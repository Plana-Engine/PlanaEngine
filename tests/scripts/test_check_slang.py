#!/usr/bin/env python3
"""Test for scripts/check/check_slang.py: names, long lines, and comments and strings, which are not checked."""

import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts" / "check"))
import check_slang  # noqa: E402


class CheckSlangTest(unittest.TestCase):
    def test_comments_and_strings_are_not_names(self):
        source = 'import "Idx";\n// Prev\n/* Buf\n   Opt */\nint RealValue = 1;\n'
        self.assertEqual(check_slang.find_abbreviations(source), [])

    def test_abbreviations_are_found_and_whole_words_are_not(self):
        source = (
            "int Dt; int OptVertices; int Vec3Scale; int Mat4Identity; int Rec709Color; int MatCapWeight; RayDesc Ray;"
        )
        errors = check_slang.find_abbreviations(source)
        self.assertEqual(len(errors), 2)
        self.assertIn("write DeltaSec instead of Dt", errors[0])
        self.assertIn("banned abbreviation Opt", errors[1])

    def test_long_lines_and_file_names(self):
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(check_slang, "REPO_ROOT", Path(folder)):
            (Path(folder) / "snake_case.slang").write_text("float A;\nfloat " + "A" * 120 + ";\n", encoding="utf-8")
            errors = check_slang.check_file("snake_case.slang")
        self.assertEqual(len(errors), 2)
        self.assertIn("snake_case.slang:2", errors[0])


if __name__ == "__main__":
    unittest.main()
