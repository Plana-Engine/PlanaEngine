#!/usr/bin/env python3
"""Test for scripts/dev/built_program.py: which program of a checkout the scripts run, and when it is too old."""

import os
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts", "dev"))
import built_program  # noqa: E402

EXE = ".exe" if os.name == "nt" else ""


class BuiltProgramTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.checkout = temporary.name

    def write(self, name, modified_sec, text=""):
        path = os.path.join(self.checkout, *name.split("/"))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(text)
        os.utime(path, (modified_sec, modified_sec))
        return path

    def find(self, profile=""):
        return built_program.find_built_program("plana", profile, self.checkout)

    def test_without_a_build_it_says_how_to_make_one(self):
        program, why_not = self.find()
        self.assertIsNone(program)
        self.assertIn("cargo build", why_not)

    def test_the_newest_program_is_taken_unless_a_profile_is_named(self):
        debug = self.write("target/debug/plana" + EXE, 1000)
        release = self.write("target/release/plana" + EXE, 2000)
        self.assertEqual(self.find(), (release, None))
        self.assertEqual(self.find("debug"), (debug, None))
        self.assertEqual(self.find("shipping"), (release, None))

    def test_a_program_older_than_a_source_or_the_engine_library_is_refused(self):
        program = self.write("target/release/plana" + EXE, 2000)
        source = self.write("engine/a folder/lib.rs", 1000)
        self.write("target/release/plana.d", 2000, f"{program}: {source.replace(' ', chr(92) + ' ')}\n")
        library = self.write("target/release/libplana_engine_library.so", 1500)
        self.assertEqual(self.find(), (program, None))
        for changed in (source, library):
            os.utime(changed, (3000, 3000))
            found, why_not = self.find()
            self.assertIsNone(found)
            self.assertIn(changed, why_not)
            self.assertIn("--profile release", why_not)
            os.utime(changed, (1000, 1000))


if __name__ == "__main__":
    unittest.main()
