#!/usr/bin/env python3
"""Test for scripts/dev/build_helpers.ps1 (CTest `plana_build_helpers_test`): Remove-StaleCompilerCache removes a build
folder's CMake cache only when the compiler it names no longer exists, as after a Visual Studio update replaces its
MSVC folder, and Test-ExeStale compares the recorded build of an executable with the sources it is built from.
Windows only."""

import os
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))


def run_helper(command):
    helpers = os.path.join(ROOT, "scripts", "dev", "build_helpers.ps1")
    script = f". '{helpers}'\n{command}"
    result = subprocess.run(
        ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", script], capture_output=True, check=True
    )
    return result.stdout.decode("utf-8").strip()


def remove_stale_compiler_cache(build_directory):
    return run_helper(f"Remove-StaleCompilerCache -BuildDirectory '{build_directory}'")


def make_build_directory(root, compiler):
    build_directory = os.path.join(root, "build")
    os.makedirs(os.path.join(build_directory, "CMakeFiles"))
    with open(os.path.join(build_directory, "CMakeCache.txt"), "w", encoding="utf-8") as handle:
        handle.write(f"CMAKE_BUILD_TYPE:STRING=Debug\nCMAKE_CXX_COMPILER:FILEPATH={compiler}\n")
    return build_directory


@unittest.skipUnless(sys.platform == "win32", "the build helpers are Windows PowerShell")
class RemoveStaleCompilerCacheTest(unittest.TestCase):
    def test_a_missing_compiler_removes_the_cache(self):
        with tempfile.TemporaryDirectory() as temporary:
            missing = os.path.join(temporary, "MSVC", "14.51.36231", "cl.exe").replace("\\", "/")
            build_directory = make_build_directory(temporary, missing)
            self.assertEqual(remove_stale_compiler_cache(build_directory), missing)
            self.assertFalse(os.path.exists(os.path.join(build_directory, "CMakeCache.txt")))
            self.assertFalse(os.path.exists(os.path.join(build_directory, "CMakeFiles")))

    def test_an_existing_compiler_keeps_the_cache(self):
        with tempfile.TemporaryDirectory() as temporary:
            compiler = os.path.join(temporary, "cl.exe")
            open(compiler, "w").close()
            build_directory = make_build_directory(temporary, compiler.replace("\\", "/"))
            self.assertEqual(remove_stale_compiler_cache(build_directory), "")
            self.assertTrue(os.path.exists(os.path.join(build_directory, "CMakeCache.txt")))
            self.assertTrue(os.path.exists(os.path.join(build_directory, "CMakeFiles")))

    def test_a_folder_without_a_cache_is_left_alone(self):
        with tempfile.TemporaryDirectory() as temporary:
            self.assertEqual(remove_stale_compiler_cache(temporary), "")


@unittest.skipUnless(sys.platform == "win32", "the build helpers are Windows PowerShell")
class ExeStaleTest(unittest.TestCase):
    def test_a_newer_test_source_makes_only_the_tests_stale(self):
        with tempfile.TemporaryDirectory() as temporary:
            for path, modified_sec in (("engine/Engine.cpp", 1000), ("built.exe", 500), ("tests/Test.cpp", 3000)):
                full = os.path.join(temporary, *path.split("/"))
                os.makedirs(os.path.dirname(full), exist_ok=True)
                open(full, "w").close()
                os.utime(full, (modified_sec, modified_sec))
            with open(os.path.join(temporary, "built.exe.built"), "w", encoding="utf-8") as handle:
                handle.write("2000.5\n")
            check = f"Test-ExeStale -Exe '{os.path.join(temporary, 'built.exe')}' -RepoRoot '{temporary}'"
            self.assertEqual(run_helper(check), "False")
            self.assertEqual(run_helper(check + " -SourceFolders ($EngineSourceFolders + 'tests')"), "True")

    def test_a_source_saved_after_the_build_started_makes_the_executable_stale(self):
        with tempfile.TemporaryDirectory() as temporary:
            for path, modified_sec in (("engine/Engine.cpp", 2001), ("built.exe", 3000)):
                full = os.path.join(temporary, *path.split("/"))
                os.makedirs(os.path.dirname(full), exist_ok=True)
                open(full, "w").close()
                os.utime(full, (modified_sec, modified_sec))
            check = f"Test-ExeStale -Exe '{os.path.join(temporary, 'built.exe')}' -RepoRoot '{temporary}'"
            self.assertEqual(run_helper(check), "True")
            for start, stale in (("2000.5", "True"), ("2001.5", "False")):
                with open(os.path.join(temporary, "built.exe.built"), "w", encoding="utf-8") as handle:
                    handle.write(start + "\n")
                self.assertEqual(run_helper(check), stale)


if __name__ == "__main__":
    unittest.main()
