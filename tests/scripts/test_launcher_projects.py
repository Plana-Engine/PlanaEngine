#!/usr/bin/env python3
"""Test for scripts/dev/launcher.ps1 (CTest `plana_launcher_projects_test`): Get-GameProjects hands over one project per
pipeline item, so `-Action game:<name>` opens that project and not the whole list. Windows only; opens no window."""

import os
import re
import subprocess
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))


@unittest.skipUnless(sys.platform == "win32", "the launcher is Windows PowerShell")
class LauncherProjectsTest(unittest.TestCase):
    def test_selecting_a_project_by_name_returns_only_that_project(self):
        with open(os.path.join(ROOT, "scripts", "dev", "launcher.ps1"), encoding="utf-8-sig") as handle:
            function = re.search(r"^function Get-GameProjects \{.*?^\}", handle.read(), re.M | re.S).group(0)
        script = (
            f"$RepoRoot = '{ROOT}'\n{function}\n"
            "(Get-GameProjects | Where-Object { $_.Name -eq 'third_person_sample' }).Executable"
        )
        result = subprocess.run(["powershell", "-NoProfile", "-Command", script], capture_output=True, check=True)
        self.assertEqual(result.stdout.decode("ascii").split(), ["plana_third_person_sample"])


if __name__ == "__main__":
    unittest.main()
