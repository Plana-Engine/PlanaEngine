#!/usr/bin/env python3
"""Test for the checks of scripts/dev/package_game.py. scripts/release/check_release.py makes the packages."""

import pathlib
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "dev"))
import package_game  # noqa: E402


def write(path: pathlib.Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


class PackageGame(unittest.TestCase):
    def test_finds_every_game(self) -> None:
        games = package_game.find_games(REPO_ROOT / "games")
        self.assertEqual(games["template_3d"], REPO_ROOT / "games" / "template_3d")

    def test_refuses_an_output_that_would_hide_or_mix_files(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = pathlib.Path(folder).resolve()
            checkout = root / "checkout"
            write(root / "used" / "old.exe", "")
            self.assertIn("inside the checkout", package_game.output_problem(checkout / "package", checkout))
            self.assertIn("already holds files", package_game.output_problem(root / "used", checkout))
            self.assertEqual(package_game.output_problem(root / "new", checkout), "")


if __name__ == "__main__":
    unittest.main()
