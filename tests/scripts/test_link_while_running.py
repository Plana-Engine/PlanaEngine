#!/usr/bin/env python3
"""Test for cmake/LinkWhileRunning.cmake (CTest `plana_link_while_running_test`): in a tiny project a build replaces an
executable while programs run from it, again and again, and each next one starts from the executable's own name."""

import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
COMPILER = next(filter(None, map(shutil.which, ("cl", "c++", "g++", "clang++"))), None)
PROJECT = f"""cmake_minimum_required(VERSION 3.25)
project(link_while_running CXX)
include("{ROOT.replace(os.sep, "/")}/cmake/LinkWhileRunning.cmake")
add_executable(plana main.cpp)
plana_link_while_running(plana)
"""
# Prints its number, then runs until its input ends.
PROGRAM = """#include <cstdio>
int main() {
    std::puts("%d");
    std::fflush(stdout);
    while (std::getchar() != EOF) {
    }
    return 0;
}
"""


@unittest.skipUnless(
    shutil.which("cmake") and shutil.which("ninja") and COMPILER, "needs CMake, Ninja and a C++ compiler"
)
class LinkWhileRunningTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.source_directory = temporary.name
        self.build_directory = os.path.join(self.source_directory, "build")
        self.executable = os.path.join(self.build_directory, "plana.exe" if os.name == "nt" else "plana")
        with open(os.path.join(self.source_directory, "CMakeLists.txt"), "w", encoding="utf-8") as handle:
            handle.write(PROJECT)
        self.write_program(0)
        self.run_cmake(
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Debug",
            f"-DCMAKE_CXX_COMPILER={COMPILER}",
            "-S",
            self.source_directory,
            "-B",
            self.build_directory,
        )
        self.build()

    def write_program(self, number):
        with open(os.path.join(self.source_directory, "main.cpp"), "w", encoding="utf-8") as handle:
            handle.write(PROGRAM % number)

    def run_cmake(self, *arguments):
        result = subprocess.run(["cmake", *arguments], capture_output=True, encoding="utf-8", errors="replace")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def build(self):
        self.run_cmake("--build", self.build_directory)

    def start(self):
        process = subprocess.Popen([self.executable], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.addCleanup(self.stop, process)
        return process, int(process.stdout.readline())

    def stop(self, process):
        if process.poll() is None:
            process.communicate()

    def other_files(self):
        return [name for name in os.listdir(self.build_directory) if ".running_" in name or name.endswith(".copy")]

    def test_a_build_replaces_an_executable_that_runs(self):
        running = []
        for number in range(3):
            process, printed = self.start()
            self.assertEqual(printed, number)
            running.append(process)
            self.write_program(number + 1)
            self.build()
        self.assertTrue(all(process.poll() is None for process in running))
        self.assertEqual(self.start()[1], 3)

    def test_a_build_after_the_programs_ended_leaves_no_other_files(self):
        process, _ = self.start()
        self.write_program(1)
        self.build()
        self.stop(process)
        self.write_program(2)
        self.build()
        self.assertEqual(self.other_files(), [])
        self.assertEqual(self.start()[1], 2)

    def test_the_file_the_linker_replaces_keeps_its_bytes_and_time(self):
        os.utime(self.executable, (1000, 1000))
        with open(self.executable, "rb") as handle:
            bytes_before = handle.read()
        script = os.path.join(ROOT, "cmake", "LinkWhileRunning.cmake")
        self.run_cmake(f"-DPLANA_EXECUTABLE={self.executable}", "-P", script)
        self.assertEqual(os.path.getmtime(self.executable), 1000)
        with open(self.executable, "rb") as handle:
            self.assertEqual(handle.read(), bytes_before)
        self.assertEqual(self.other_files(), [])


if __name__ == "__main__":
    unittest.main()
