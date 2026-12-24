#!/usr/bin/env python3
"""Test for scripts/check/format_code.py (CTest `plana_format_code_test`): each kind of file goes to its own formatter,
a file that needs formatting fails --check unchanged, and formatting it makes the check pass. Kinds whose formatter
(clang-format, ruff) is not installed are skipped."""

import contextlib
import io
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts" / "check"))
import format_code  # noqa: E402

UNFORMATTED = {
    "engine/wide.cpp": "int   Value=1;\n",
    "content/scenes/flat.scene.json": '{"b":1,"a":[1,2]}',
    "docs/two_sentences.md": "One sentence. Another one.\n",
    "scripts/spaced.py": "value   =  1\n",
}


def installed_clang_format() -> str | None:
    clang_format = format_code.find_clang_format()
    return clang_format if format_code.clang_format_major(clang_format) else None


class FormatCodeTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        shutil.copytree(ROOT / "scripts" / "check", self.root / "scripts" / "check")
        shutil.copy2(ROOT / "pyproject.toml", self.root / "pyproject.toml")
        # Not the repository's own style: an older clang-format, as CI machines have, does not know all of its options.
        (self.root / ".clang-format").write_text("BasedOnStyle: LLVM\n", encoding="utf-8")
        for name, text in UNFORMATTED.items():
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8", newline="\n")
        patcher = mock.patch.object(format_code, "REPO_ROOT", self.root)
        patcher.start()
        self.addCleanup(patcher.stop)

    def format(self, file: str, check: bool) -> bool:
        with contextlib.redirect_stdout(io.StringIO()):
            return format_code.format_files([file], check, installed_clang_format() or "", "ruff")

    def assert_check_fails_until_formatted(self, file: str) -> None:
        self.assertFalse(self.format(file, check=True))
        self.assertEqual((self.root / file).read_text(encoding="utf-8"), UNFORMATTED[file])
        self.assertTrue(self.format(file, check=False))
        self.assertNotEqual((self.root / file).read_text(encoding="utf-8"), UNFORMATTED[file])
        self.assertTrue(self.format(file, check=True))

    @unittest.skipUnless(installed_clang_format(), "clang-format is not installed")
    def test_cpp(self):
        self.assert_check_fails_until_formatted("engine/wide.cpp")

    def test_json_data(self):
        self.assert_check_fails_until_formatted("content/scenes/flat.scene.json")

    def test_markdown(self):
        self.assert_check_fails_until_formatted("docs/two_sentences.md")

    @unittest.skipUnless(shutil.which("ruff"), "ruff is not installed")
    def test_python(self):
        self.assert_check_fails_until_formatted("scripts/spaced.py")

    def test_other_files_are_left_out(self):
        for name in ("CMakePresets.json", "engine/shader.slang"):
            path = self.root / name
            path.write_text('{"b":1,   "a":2}', encoding="utf-8")
            self.assertTrue(self.format(name, check=False))
            self.assertEqual(path.read_text(encoding="utf-8"), '{"b":1,   "a":2}')


if __name__ == "__main__":
    unittest.main()
