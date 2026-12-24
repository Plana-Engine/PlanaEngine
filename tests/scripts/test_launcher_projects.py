#!/usr/bin/env python3
"""Test for scripts/dev/launcher.ps1 (CTest `plana_launcher_projects_test`): Get-GameProjects hands over one project per
pipeline item, so `-Action game:<name>` opens that project and not the whole list, and Get-WindowTargets names only what
the window to open runs. Windows only; opens no window."""

import os
import re
import subprocess
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))


def run_launcher_function(name, command):
    with open(os.path.join(ROOT, "scripts", "dev", "launcher.ps1"), encoding="utf-8-sig") as handle:
        function = re.search(rf"^function {name} \{{.*?^\}}", handle.read(), re.M | re.S).group(0)
    script = f"$RepoRoot = '{ROOT}'\n{function}\n{command}"
    result = subprocess.run(["powershell", "-NoProfile", "-Command", script], capture_output=True, check=True)
    return result.stdout.decode("ascii").split()


@unittest.skipUnless(sys.platform == "win32", "the launcher is Windows PowerShell")
class LauncherProjectsTest(unittest.TestCase):
    def test_selecting_a_project_by_name_returns_only_that_project(self):
        project = "Get-GameProjects | Where-Object { $_.Name -eq 'third_person_sample' }"
        self.assertEqual(
            run_launcher_function("Get-GameProjects", f"({project}).Executable"), ["plana_third_person_sample"]
        )

    def test_a_window_needs_the_engine_and_its_own_game_only(self):
        self.assertEqual(run_launcher_function("Get-WindowTargets", "Get-WindowTargets"), ["plana_cli"])
        project = "[pscustomobject]@{ Executable = 'plana_a' }"
        self.assertEqual(
            run_launcher_function("Get-WindowTargets", f"Get-WindowTargets -Project ({project})"),
            ["plana_cli", "plana_a"],
        )


if __name__ == "__main__":
    unittest.main()
