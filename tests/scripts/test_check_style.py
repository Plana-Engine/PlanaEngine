#!/usr/bin/env python3
"""Test for scripts/check/check_style.py (CTest `plana_check_style_test`): C++ and Slang file names, Slang line length,
banned abbreviations, axis literals and comment/string stripping work as expected, and the repository passes.
Standard library only."""

import contextlib
import io
import os
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts", "check"))
import check_style  # noqa: E402


class CheckStyleTest(unittest.TestCase):
    def test_strip_comments_and_strings(self):
        source = (
            'const char* Plain = "Idx Opt // not comment";\n'
            "const char Quote = 'X';\n"
            'const char* Raw = R"TAG(Idx BroadPhase "Opt")TAG";\n'
            "// Prev line comment\n"
            "/* Multi-line\n"
            "   Buf comment */\n"
            "int RealValue = 1;\n"
        )
        stripped = check_style.strip_comments_and_strings(source)
        self.assertIn("RealValue", stripped)
        for token in ("Idx", "Opt", "BroadPhase", "Prev", "Buf"):
            self.assertNotIn(token, stripped)

    def test_abbreviation_detection_and_exceptions(self):
        source = (
            "int Dt = 1;\n"
            "int OptVertices = 2;\n"
            "int Vec3Scale = 3;\n"
            "int Mat4Identity = 4;\n"
            "int Rec709Color = 5;\n"
            "int MatCapWeight = 6;\n"
            "int SDL_InitFlag = 7;\n"
            "int TempAllocator = 8;\n"
        )
        errors = check_style.find_abbreviation_errors("engine/Sample.cpp", source)
        self.assertEqual(len(errors), 2)
        self.assertIn("write DeltaSec instead of Dt", errors[0])
        self.assertIn("banned abbreviation Opt", errors[1])

    def test_axis_literals(self):
        source = (
            "const core::Vec3 Up = core::Vec3{0.0f, 1.0f, 0.0f};\n"
            "const glm::vec3 Down(0, -1, 0);\n"
            "const core::Vec3 Scale = core::Vec3{1.0f, 1.0f, 1.0f};\n"
            "const core::Vec3 Zero = core::Vec3{0.0f, 0.0f, 0.0f};\n"
            "const core::Vec3 Slope = core::Vec3{0.0f, 1.0f, -1.0f};\n"
            "const core::Vec3 Named = core::Vec3{X, 1.0f, 0.0f};\n"
            "core::Vec3 PivotOffsetM{0.0f, 1.0f, 0.0f};\n"
            "// core::Vec3{0.0f, 0.0f, -1.0f} in a comment\n"
        )
        errors = check_style.find_axis_literal_errors("engine/Sample.cpp", source)
        self.assertEqual(len(errors), 2)
        self.assertIn("engine/Sample.cpp:1", errors[0])
        self.assertIn("engine/Sample.cpp:2", errors[1])
        self.assertEqual(check_style.find_axis_literal_errors("tests/Sample.cpp", source), [])
        self.assertEqual(check_style.find_axis_literal_errors(check_style.AXIS_DEFINITION_FILE, source), [])

    def test_slang_line_length(self):
        short_line = "float Value = 1.0;\n"
        long_line = "float " + ("A" * 120) + " = 1.0;\n"
        self.assertEqual(check_style.find_slang_line_errors("engine/Test.slang", short_line), [])
        errors = check_style.find_slang_line_errors("engine/Test.slang", short_line + long_line)
        self.assertEqual(len(errors), 1)
        self.assertIn("engine/Test.slang:2", errors[0])

    def test_file_name_validation(self):
        with tempfile.TemporaryDirectory() as temporary_root:
            bad_folder = os.path.join(temporary_root, "engine", "core")
            os.makedirs(bad_folder)
            with open(os.path.join(bad_folder, "snake_case.cpp"), "w", encoding="utf-8") as handle:
                handle.write("int Value = 1;\n")
            with contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(check_style.check_repository(temporary_root), 1)

    def test_repository_passes(self):
        self.assertEqual(check_style.check_repository(ROOT), 0)


if __name__ == "__main__":
    unittest.main()
