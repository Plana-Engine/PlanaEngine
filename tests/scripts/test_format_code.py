#!/usr/bin/env python3
"""Test for scripts/check/format_code.py: each kind of file goes to its own formatter, a file that needs formatting
fails --check unchanged, and formatting it makes the check pass. Python is skipped where ruff is not installed."""

import contextlib
import io
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts" / "check"))
import format_code  # noqa: E402

UNFORMATTED = {
    "engine/content/scenes/flat.scene.json": '{"b":1,"a":[1,2]}',
    "samples/pond/pond.plana": '{"b":1,"a":[1,2]}',
    "docs/two_sentences.md": "One sentence. Another one.\n",
    "scripts/spaced.py": "value   =  1\n",
}


class FormatCodeTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        shutil.copytree(ROOT / "scripts" / "check", self.root / "scripts" / "check")
        shutil.copy2(ROOT / "pyproject.toml", self.root / "pyproject.toml")
        for name, text in UNFORMATTED.items():
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8", newline="\n")
        patcher = mock.patch.object(format_code, "REPO_ROOT", self.root)
        patcher.start()
        self.addCleanup(patcher.stop)

    def format(self, file: str, check: bool) -> bool:
        with contextlib.redirect_stdout(io.StringIO()):
            return format_code.format_files([file], check, "ruff")

    def assert_check_fails_until_formatted(self, file: str) -> None:
        self.assertFalse(self.format(file, check=True))
        self.assertEqual((self.root / file).read_text(encoding="utf-8"), UNFORMATTED[file])
        self.assertTrue(self.format(file, check=False))
        self.assertNotEqual((self.root / file).read_text(encoding="utf-8"), UNFORMATTED[file])
        self.assertTrue(self.format(file, check=True))

    def test_rust(self):
        with mock.patch.object(format_code.subprocess, "run") as run:
            run.return_value.returncode = 0
            self.assertTrue(self.format("engine/core/src/lib.rs", check=True))
        run.assert_called_once_with(["cargo", "fmt", "--all", "--check"], cwd=self.root, check=False)

    def test_slang(self):
        (self.root / "engine").mkdir(exist_ok=True)
        (self.root / "engine/Mesh.slang").write_text("int Idx;\n", encoding="utf-8")
        self.assertFalse(self.format("engine/Mesh.slang", check=True))

    def test_json_data(self):
        self.assert_check_fails_until_formatted("engine/content/scenes/flat.scene.json")
        self.assert_check_fails_until_formatted("samples/pond/pond.plana")

    def test_markdown(self):
        self.assert_check_fails_until_formatted("docs/two_sentences.md")

    @unittest.skipUnless(shutil.which("ruff"), "ruff is not installed")
    def test_python(self):
        self.assert_check_fails_until_formatted("scripts/spaced.py")

    def test_new_files_are_found_and_ignored_ones_are_not(self):
        subprocess.run(["git", "init", "-q"], cwd=self.root, check=True)
        (self.root / ".gitignore").write_text("/docs/\n", encoding="utf-8")
        files = format_code.repository_files()
        self.assertIn("engine/content/scenes/flat.scene.json", files)
        self.assertNotIn("docs/two_sentences.md", files)

    def test_other_files_are_left_out(self):
        for name in ("package.json",):
            path = self.root / name
            path.write_text('{"b":1,   "a":2}', encoding="utf-8")
            self.assertTrue(self.format(name, check=False))
            self.assertEqual(path.read_text(encoding="utf-8"), '{"b":1,   "a":2}')


if __name__ == "__main__":
    unittest.main()
