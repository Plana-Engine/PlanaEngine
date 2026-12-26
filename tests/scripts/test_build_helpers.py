#!/usr/bin/env python3
"""Test for scripts/dev/build_helpers.ps1 (CTest `plana_build_helpers_test`): Remove-StaleCompilerCache removes a build
folder's CMake cache only when the compiler it names no longer exists, as after a Visual Studio update replaces its
MSVC folder, Test-ConfigureNeeded says when Ninja alone would build with old presets or cache entries, Test-ExeStale
compares the recorded build of an executable with the sources it is built from, Set-RunningExecutablesAside lets a
build replace an executable that runs, ConvertTo-QuotedArguments keeps arguments with spaces whole, and
rebuild_and_restart.ps1 reads its plan as UTF-8. Windows only."""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))


def run_powershell(*arguments):
    result = subprocess.run(
        ["powershell", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", *arguments], capture_output=True
    )
    if result.returncode != 0:
        printed = (result.stdout + result.stderr).decode("utf-8", errors="replace")
        raise AssertionError(f"PowerShell exited with {result.returncode}:\n{printed}")
    return result.stdout


def run_helper(command):
    helpers = os.path.join(ROOT, "scripts", "dev", "build_helpers.ps1")
    return run_powershell("-Command", f". '{helpers}'\n{command}").decode("utf-8").strip()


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
class ConfigureNeededTest(unittest.TestCase):
    def test_only_a_configured_folder_with_the_current_presets_and_entries_is_ready(self):
        with tempfile.TemporaryDirectory() as temporary:
            presets = os.path.join(temporary, "CMakePresets.json")
            build_file = os.path.join(temporary, "build.ninja")
            check = f"Test-ConfigureNeeded -BuildDirectory '{temporary}' -PresetsFile '{presets}' -CacheEntries "
            open(presets, "w").close()
            self.assertEqual(run_helper(check + "@('PCH=ON')"), "True")
            open(build_file, "w").close()
            with open(os.path.join(temporary, "CMakeCache.txt"), "w", encoding="utf-8") as handle:
                handle.write("PCH:BOOL=ON\n")
            os.utime(presets, (1000, 1000))
            os.utime(build_file, (2000, 2000))
            self.assertEqual(run_helper(check + "@('PCH=ON')"), "False")
            self.assertEqual(run_helper(check + "@('PCH=OFF')"), "True")
            self.assertEqual(run_helper(check + "@('OTHER=ON')"), "True")
            os.utime(presets, (3000, 3000))
            self.assertEqual(run_helper(check + "@('PCH=ON')"), "True")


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


@unittest.skipUnless(sys.platform == "win32", "the build helpers are Windows PowerShell")
class StartedProcessTest(unittest.TestCase):
    def test_an_argument_with_spaces_reaches_the_process_whole(self):
        with tempfile.TemporaryDirectory(prefix="with space ") as temporary:
            program = os.path.join(temporary, "print arguments.py")
            with open(program, "w", encoding="utf-8") as handle:
                handle.write("import json, sys\nprint(json.dumps(sys.argv[1:]))\n")
            # Start-Process -Wait fails when the process ends before PowerShell opens it; WaitForExit does not.
            printed = run_helper(
                f"$Arguments = ConvertTo-QuotedArguments @('{program}', '--content-root', '{temporary}', '--editor')\n"
                f"$Child = Start-Process -FilePath '{sys.executable}' -ArgumentList $Arguments -NoNewWindow -PassThru\n"
                "$Child.WaitForExit()"
            )
            self.assertEqual(json.loads(printed), ["--content-root", temporary, "--editor"])


@unittest.skipUnless(sys.platform == "win32", "the restart script is Windows PowerShell")
class RestartPlanTest(unittest.TestCase):
    def test_a_plan_with_korean_paths_is_read(self):
        with tempfile.TemporaryDirectory(prefix="프라나 ") as temporary:
            plan = {
                "wait_process_id": 0,
                "build_directory": os.path.join(temporary, "no build here"),
                "targets": [],
                "executable": sys.executable,
                "argument_line": "--version",
                "working_directory": ROOT,
                "log_path": os.path.join(temporary, "build.log"),
                "result_path": os.path.join(temporary, "result.json"),
            }
            plan_path = os.path.join(temporary, "plan.json")
            with open(plan_path, "w", encoding="utf-8") as handle:
                json.dump(plan, handle, ensure_ascii=False)
            script = os.path.join(ROOT, "scripts", "dev", "rebuild_and_restart.ps1")
            run_powershell("-File", script, "-PlanPath", plan_path)
            with open(plan["result_path"], encoding="ascii") as handle:
                self.assertNotEqual(json.load(handle)["build_exit_code"], 0)


@unittest.skipUnless(sys.platform == "win32", "needs Windows PowerShell")
class RunningEditorTest(unittest.TestCase):
    def test_a_build_can_replace_an_executable_that_runs(self):
        with tempfile.TemporaryDirectory() as temporary:
            running, idle = (os.path.join(temporary, name) for name in ("plana.exe", "plana_tests.exe"))
            for path in (running, idle):
                shutil.copy(os.path.join(os.environ["SystemRoot"], "System32", "PING.EXE"), path)
            process = subprocess.Popen([running, "-n", "60", "127.0.0.1"], stdout=subprocess.DEVNULL)
            try:
                with self.assertRaises(PermissionError):
                    open(running, "r+b").close()
                run_helper(f"Set-RunningExecutablesAside -BinDirectory '{temporary}'")
                with open(running, "wb") as handle:
                    handle.write(b"the next build")
                self.assertIsNone(process.poll())
            finally:
                process.kill()
                process.wait()
            self.assertEqual(len(os.listdir(temporary)), 3)
            run_helper(f"Set-RunningExecutablesAside -BinDirectory '{temporary}'")
            self.assertEqual(sorted(os.listdir(temporary)), ["plana.exe", "plana_tests.exe"])

    def test_a_prefab_window_is_told_from_an_editor(self):
        for arguments, expected in (
            ("--editor --scene engine://scenes/default_sandbox.scene.json --maximized", "False"),
            ("--editor --scene game://prefabs/door.prefab.json --width 1440", "True"),
            ('--editor --scene "game://my effects/fire.particle.json" --width 1440', "True"),
            ("--editor --scene game://scenes/prefab.json.scene.json", "False"),
        ):
            self.assertEqual(run_helper(f"Test-FileWindowCommandLine 'plana.exe {arguments}'"), expected, arguments)


if __name__ == "__main__":
    unittest.main()
