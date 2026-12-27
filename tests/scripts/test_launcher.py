#!/usr/bin/env python3
"""Test for functions of scripts/dev/launcher.ps1, each run on its own. Windows only; opens no window."""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))


def run_launcher_function(name, command, build=""):
    with open(os.path.join(ROOT, "scripts", "dev", "launcher.ps1"), encoding="utf-8-sig") as handle:
        function = re.search(rf"^function {name} \{{.*?^\}}", handle.read(), re.M | re.S).group(0)
    script = f"$RepoRoot = '{ROOT}'\n$BuildDir = '{build}'\n{function}\n{command}"
    result = subprocess.run(["powershell", "-NoProfile", "-Command", script], capture_output=True, check=True)
    return result.stdout.decode("ascii").split()


@unittest.skipUnless(sys.platform == "win32", "the launcher is Windows PowerShell")
class LauncherTest(unittest.TestCase):
    def test_selecting_a_project_by_name_returns_only_that_project(self):
        project = "Get-GameProjects | Where-Object { $_.Name -eq 'third_person_sample' }"
        self.assertEqual(run_launcher_function("Get-GameProjects", f"({project}).Name"), ["third_person_sample"])

    def test_a_program_that_runs_can_be_replaced(self):
        with tempfile.TemporaryDirectory() as build:
            program = os.path.join(build, "program.exe")
            shutil.copyfile(os.path.join(os.environ["SystemRoot"], "System32", "ping.exe"), program)
            os.utime(program, (1_000_000_000, 1_000_000_000))
            with subprocess.Popen([program, "-n", "100", "127.0.0.1"], stdout=subprocess.DEVNULL) as running:
                try:
                    with self.assertRaises(PermissionError):
                        open(program, "ab").close()
                    run_launcher_function("Unlock-BuiltFiles", "Unlock-BuiltFiles", build)
                    self.assertEqual(os.path.getmtime(program), 1_000_000_000)
                    open(program, "ab").close()
                    self.assertIsNone(running.poll())
                finally:
                    running.kill()
            run_launcher_function("Unlock-BuiltFiles", "Unlock-BuiltFiles", build)
            self.assertEqual(os.listdir(build), ["program.exe"])

    def test_an_argument_with_spaces_reaches_the_process_whole(self):
        with tempfile.TemporaryDirectory(prefix="with space ") as temporary:
            program = os.path.join(temporary, "print arguments.py")
            with open(program, "w", encoding="utf-8") as handle:
                handle.write("import json, sys\nprint(json.dumps(sys.argv[1:]).replace(' ', '|'))\n")
            # Start-Process -Wait fails when the process ends before PowerShell opens it; WaitForExit does not.
            printed = run_launcher_function(
                "ConvertTo-QuotedArguments",
                f"$Arguments = ConvertTo-QuotedArguments @('{program}', '--content-root', '{temporary}', '--editor')\n"
                f"$Child = Start-Process -FilePath '{sys.executable}' -ArgumentList $Arguments -NoNewWindow -PassThru\n"
                "$Child.WaitForExit()",
            )
            arguments = json.loads(printed[0].replace("|", " "))
            self.assertEqual(arguments, ["--content-root", temporary, "--editor"])

    def test_a_prefab_window_is_told_from_an_editor(self):
        for arguments, expected in (
            ("--editor --scene engine://scenes/default_sandbox.scene.json --maximized", "False"),
            ("--editor --scene game://prefabs/door.prefab.json --width 1440", "True"),
            ('--editor --scene "game://my effects/fire.particle.json" --width 1440', "True"),
            ("--editor --scene game://scenes/prefab.json.scene.json", "False"),
        ):
            command = f"Test-FileWindowCommandLine 'plana.exe {arguments}'"
            self.assertEqual(run_launcher_function("Test-FileWindowCommandLine", command), [expected], arguments)


if __name__ == "__main__":
    unittest.main()
