#!/usr/bin/env python3
"""Test for the checks of scripts/dev/package_game.py. Standard library only."""

import pathlib
import sys
import tempfile
import unittest
import unittest.mock

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "dev"))
import package_game  # noqa: E402


def write(path: pathlib.Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def list_files(root: pathlib.Path) -> list[str]:
    return sorted(path.relative_to(root).as_posix() for path in root.rglob("*") if path.is_file())


class PackageGame(unittest.TestCase):
    def test_finds_every_game_with_its_executable(self) -> None:
        games = package_game.find_games(REPO_ROOT / "games")
        self.assertEqual(games["template_3d"], ("plana_template_3d", REPO_ROOT / "games" / "template_3d"))

    def test_refuses_an_output_that_would_hide_or_mix_files(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = pathlib.Path(folder).resolve()
            checkout = root / "checkout"
            write(root / "used" / "old.exe", "")
            self.assertIn("inside the checkout", package_game.output_problem(checkout / "package", checkout))
            self.assertIn("already holds files", package_game.output_problem(root / "used", checkout))
            self.assertEqual(package_game.output_problem(root / "new", checkout), "")

    def test_configures_again_after_a_failed_configure(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = pathlib.Path(folder)
            build = root / "build" / "x"
            write(build / "CMakeCache.txt", "")
            with (
                unittest.mock.patch.object(package_game, "REPO_ROOT", root),
                unittest.mock.patch.object(package_game, "WINDOWS", False),
                unittest.mock.patch.object(package_game, "run") as run,
            ):
                package_game.build("x", ["game"])
                self.assertEqual(run.call_count, 2)
                write(build / "build.ninja", "")
                package_game.build("x", ["game"])
                self.assertEqual(run.call_count, 3)

    def test_windows_builds_in_the_visual_studio_shell(self) -> None:
        self.assertEqual(package_game.cmake_command(["--preset", "x"], windows=False), ["cmake", "--preset", "x"])
        script = package_game.cmake_command(["--preset", "x"], windows=True)[-1]
        self.assertIn("Enter-VsDevShellIfNeeded; cmake '--preset' 'x'; exit $LASTEXITCODE", script)


if __name__ == "__main__":
    unittest.main()
