#!/usr/bin/env python3
"""Test for the scripts/content/generate_*.py scripts (CTest `plana_generator_arguments_test`): --help and an unknown
argument write no file. Runs a copy of scripts/ in a temporary folder, so a script that fails this writes there.
Standard library only; a script whose packages are missing here stops before it reads its arguments."""

import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class GeneratorArgumentsTest(unittest.TestCase):
    def test_help_and_unknown_arguments_write_nothing(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = pathlib.Path(temporary)
            shutil.copytree(ROOT / "scripts", root / "scripts", ignore=shutil.ignore_patterns("__pycache__"))
            scripts = sorted((root / "scripts" / "content").glob("generate_*.py"))
            before = set(root.rglob("*"))
            running = [
                (
                    script.name,
                    argument,
                    subprocess.Popen(
                        [sys.executable, "-B", script, argument],
                        cwd=root,
                        stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT,
                        text=True,
                    ),
                )
                for script in scripts
                for argument in ("--help", "--no-such-option")
            ]
            for name, argument, process in running:
                output, _ = process.communicate(timeout=60)
                with self.subTest(script=name, argument=argument):
                    if "ModuleNotFoundError" in output:
                        continue
                    if argument == "--help":
                        self.assertEqual(process.returncode, 0, output)
                    else:
                        self.assertNotEqual(process.returncode, 0, output)
            self.assertEqual(set(root.rglob("*")) - before, set())


if __name__ == "__main__":
    unittest.main()
