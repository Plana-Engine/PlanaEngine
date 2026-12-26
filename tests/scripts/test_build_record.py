#!/usr/bin/env python3
"""Test for cmake/BuildRecord.cmake (CTest `plana_build_record_test`): in a tiny project that builds a host executable
and a library it loads, as a game's DLL is, the relay of scripts/dev/plana_mcp.py tells an executable that is up to date
from one that lacks a change."""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts", "dev"))

import plana_mcp  # noqa: E402

COMPILER = next(filter(None, map(shutil.which, ("cl", "c++", "g++", "clang++"))), None)
PROJECT = f"""cmake_minimum_required(VERSION 3.25)
project(build_record CXX)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/bin")
include("{ROOT.replace(os.sep, "/")}/cmake/BuildRecord.cmake")
add_executable(plana engine/main.cpp)
add_library(doors MODULE games/doors.cpp)
add_dependencies(doors plana)
add_dependencies(plana plana_build_start)
plana_record_build(plana doors)
"""


@unittest.skipUnless(
    shutil.which("cmake") and shutil.which("ninja") and COMPILER, "needs CMake, Ninja and a C++ compiler"
)
class BuildRecordTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.checkout = temporary.name
        self.build_directory = os.path.join(self.checkout, "build", "debug")
        self.write("CMakeLists.txt", PROJECT)
        self.write("engine/main.cpp", "int main(void) { return 0; }\n")
        self.write("games/doors.cpp", "int doors(void) { return 1; }\n")
        self.run_cmake(
            "-G", "Ninja", f"-DCMAKE_CXX_COMPILER={COMPILER}", "-S", self.checkout, "-B", self.build_directory
        )
        self.build()
        name = "plana.exe" if os.name == "nt" else "plana"
        self.executable = os.path.join(self.build_directory, "bin", name)

    def write(self, name, text):
        path = os.path.join(self.checkout, *name.split("/"))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(text)
        return path

    def run_cmake(self, *arguments):
        return subprocess.run(
            ["cmake", *arguments], capture_output=True, encoding="utf-8", errors="replace", check=True
        ).stdout

    def build(self):
        return self.run_cmake("--build", self.build_directory)

    def is_current(self):
        executable, _ = plana_mcp.find_own_executable(self.checkout, self.executable)
        return executable is not None

    def test_a_build_that_links_only_the_library_makes_the_executable_current(self):
        self.assertTrue(self.is_current())
        linked_sec = os.path.getmtime(self.executable)
        self.write("games/doors.cpp", "int doors(void) { return 2; }\n")
        self.assertFalse(self.is_current())
        self.build()
        self.assertTrue(self.is_current())
        self.assertEqual(os.path.getmtime(self.executable), linked_sec)

    def test_a_build_with_nothing_to_do_compiles_and_links_nothing(self):
        output = self.build()
        self.assertNotIn("Building", output)
        self.assertNotIn("Linking", output)

    def test_a_source_saved_while_the_build_ran_is_not_in_the_executable(self):
        start_sec = plana_mcp.build_start_sec(self.executable)
        linked_sec = os.path.getmtime(self.executable)
        self.assertLess(start_sec, linked_sec)
        saved_sec = (start_sec + linked_sec) / 2
        os.utime(os.path.join(self.checkout, "engine", "main.cpp"), (saved_sec, saved_sec))
        self.assertFalse(self.is_current())

    def test_a_failed_build_leaves_the_record_of_the_last_finished_one(self):
        start_sec = plana_mcp.build_start_sec(self.executable)
        self.write("engine/main.cpp", "int main(void) { return 1; }\n")
        self.write("games/doors.cpp", "not C++\n")
        with self.assertRaises(subprocess.CalledProcessError):
            self.build()
        self.assertEqual(plana_mcp.build_start_sec(self.executable), start_sec)
        self.assertFalse(self.is_current())

    def test_a_commit_links_nothing_and_is_in_the_record(self):
        def git(*arguments):
            identity = ("-c", "user.name=test", "-c", "user.email=test@example.com", "-c", "commit.gpgsign=false")
            return subprocess.run(
                ["git", *identity, *arguments], cwd=self.checkout, capture_output=True, text=True, check=True
            ).stdout.strip()

        def record():
            with open(self.executable + ".built", encoding="utf-8") as handle:
                return handle.read().split()[1:]

        self.assertEqual(record(), ["unknown", "unchanged"])
        git("init")
        git("add", "engine", "games")
        git("commit", "-m", "first")
        output = self.build()
        self.assertNotIn("Building", output)
        self.assertNotIn("Linking", output)
        self.assertEqual(record(), [git("rev-parse", "HEAD"), "unchanged"])

        linked_sec = os.path.getmtime(self.executable)
        self.write("games/doors.cpp", "int doors(void) { return 3; }\n")
        self.build()
        self.assertEqual(record(), [git("rev-parse", "HEAD"), "changed"])
        self.assertEqual(os.path.getmtime(self.executable), linked_sec)


if __name__ == "__main__":
    unittest.main()
