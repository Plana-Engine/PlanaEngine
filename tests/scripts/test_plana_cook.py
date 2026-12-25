"""Tests that cmake/PlanaCook.cmake refuses two source assets that cook to one path."""

import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]

PROJECT = """
cmake_minimum_required(VERSION 3.25)
project(cook NONE)
add_executable(plana_cooker IMPORTED)
set_target_properties(plana_cooker PROPERTIES IMPORTED_LOCATION "${CMAKE_COMMAND}")
include("@CMAKE_DIR@/PlanaCook.cmake")
@COOKS@
add_custom_target(cook_all DEPENDS ${stamps})
"""


def configure(assets: list[tuple[str, str]]) -> subprocess.CompletedProcess[str]:
    cooks = "\n".join(
        f'plana_cook_asset(stamps SOURCE "{source}" KEY "{key}" COOKED_DIR cooked STAMP_DIR stamps)'
        for source, key in assets
    )
    text = PROJECT.replace("@CMAKE_DIR@", (REPO_ROOT / "cmake").as_posix()).replace("@COOKS@", cooks)
    with tempfile.TemporaryDirectory() as folder:
        (Path(folder) / "CMakeLists.txt").write_text(text, encoding="utf-8")
        return subprocess.run(
            ["cmake", "-S", folder, "-B", f"{folder}/build"], check=False, capture_output=True, encoding="utf-8"
        )


class PlanaCookTest(unittest.TestCase):
    def test_different_paths_pass(self) -> None:
        result = configure([("models/hero.glb", "game://models/hero"), ("ui/hero.png", "game://ui/hero")])
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_error_names_both_files_of_one_path(self) -> None:
        result = configure([("ui/hero.glb", "game://ui/hero"), ("ui/hero.png", "game://ui/hero")])
        self.assertNotEqual(result.returncode, 0)
        for expected in ("cook to the same path 'game://ui/hero'", "ui/hero.glb", "ui/hero.png"):
            self.assertIn(expected, result.stderr)


if __name__ == "__main__":
    unittest.main()
