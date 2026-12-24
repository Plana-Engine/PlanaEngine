#!/usr/bin/env python3
"""Test for what a game package is made from (CTest `plana_package_game_test`): cmake/MirrorContent.cmake, which every
build runs to stage content, and the checks of scripts/dev/package_game.py. CI's shipping steps make and run the real
packages. Standard library only.
"""

import pathlib
import subprocess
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


class MirrorContent(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.source = pathlib.Path(temporary.name) / "source"
        self.staged = pathlib.Path(temporary.name) / "bin" / "content"

    def mirror(self) -> None:
        subprocess.run(
            [
                "cmake",
                f"-DPLANA_SOURCE={self.source.as_posix()}",
                f"-DPLANA_DESTINATION={self.staged.as_posix()}",
                "-DPLANA_COOKED_EXTENSIONS=glb,json.gz,material.json",
                "-P",
                str(REPO_ROOT / "cmake" / "MirrorContent.cmake"),
            ],
            check=True,
        )

    def test_holds_only_what_a_game_reads_uncooked(self) -> None:
        cooked_only = ("models/a.glb", "models/clips/walk.json.gz", "materials/a.material.json")
        for name in ("scenes/a.scene.json", "ui/font.otf", *cooked_only):
            write(self.source / name, "source")
        write(self.source / "local" / "scenes" / "private.scene.json", "private")
        write(self.source / "cooked" / "asset_manifest.json", "the checkout's")
        write(self.staged / "cooked" / "asset_manifest.json", "the cooker's")
        self.mirror()
        self.assertEqual(list_files(self.staged), ["cooked/asset_manifest.json", "scenes/a.scene.json", "ui/font.otf"])
        self.assertEqual((self.staged / "cooked" / "asset_manifest.json").read_text(encoding="utf-8"), "the cooker's")

    def test_follows_edited_and_deleted_files(self) -> None:
        write(self.source / "scenes" / "a.scene.json", "old")
        write(self.source / "scenes" / "b.scene.json", "deleted later")
        self.mirror()
        write(self.source / "scenes" / "a.scene.json", "new text")
        (self.source / "scenes" / "b.scene.json").unlink()
        self.mirror()
        self.assertEqual(list_files(self.staged), ["scenes/a.scene.json"])
        self.assertEqual((self.staged / "scenes" / "a.scene.json").read_text(encoding="utf-8"), "new text")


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
