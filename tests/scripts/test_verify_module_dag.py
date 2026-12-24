"""Tests cmake/VerifyModuleDag.cmake on an empty target graph with the real module list and two games."""

import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]

PROJECT = """
cmake_minimum_required(VERSION 3.25)
project(module_dag NONE)
include("@CMAKE_DIR@/ModuleDependencies.cmake")
foreach(module IN LISTS PLANA_MODULE_TARGETS)
    string(REPLACE "plana::" "plana_" library "${module}")
    add_library(${library} INTERFACE)
    add_library(${module} ALIAS ${library})
    plana_module_dependencies(dependencies "${module}")
    foreach(dependency IN LISTS dependencies)
        if(TARGET ${dependency})
            target_link_libraries(${library} INTERFACE ${dependency})
        endif()
    endforeach()
endforeach()
foreach(game IN ITEMS first second)
    add_library(plana_${game}_lib INTERFACE)
    add_library(plana::games::${game} ALIAS plana_${game}_lib)
    target_link_libraries(plana_${game}_lib INTERFACE plana::gameplay)
    add_library(plana_${game} INTERFACE)
    target_link_libraries(plana_${game} INTERFACE plana_${game}_lib plana::cli_lib)
    set_property(GLOBAL APPEND PROPERTY PLANA_GAME_PROJECTS ${game})
    set_property(GLOBAL PROPERTY PLANA_GAME_PROJECT_${game}_module_target plana_${game}_lib)
    set_property(GLOBAL PROPERTY PLANA_GAME_PROJECT_${game}_executable plana_${game})
endforeach()
@EXTRA_LINK@
include("@CMAKE_DIR@/VerifyModuleDag.cmake")
"""


FORBIDDEN_LINKS = [  # (target, what it links, the name the error gives)
    ("plana_gameplay", "plana::games::first", "plana_first_lib"),
    ("plana_gameplay", "plana_first_lib", "plana_first_lib"),
    ("plana_second_lib", "plana::games::first", "plana_first_lib"),
    ("plana_second_lib", "plana_first_lib", "plana_first_lib"),
    ("plana_second", "plana_first_lib", "plana_first_lib"),
    ("plana_second_lib", "plana::render", "plana::render"),
]


def configure(extra_link: str) -> subprocess.CompletedProcess[str]:
    text = PROJECT.replace("@CMAKE_DIR@", (REPO_ROOT / "cmake").as_posix()).replace("@EXTRA_LINK@", extra_link)
    with tempfile.TemporaryDirectory() as folder:
        (Path(folder) / "CMakeLists.txt").write_text(text, encoding="utf-8")
        return subprocess.run(
            ["cmake", "-S", folder, "-B", f"{folder}/build"], check=False, capture_output=True, encoding="utf-8"
        )


class VerifyModuleDagTest(unittest.TestCase):
    def test_listed_links_pass(self) -> None:
        result = configure("")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_forbidden_links_fail(self) -> None:
        for target, linked, named in FORBIDDEN_LINKS:
            with self.subTest(target=target, linked=linked):
                result = configure(f"target_link_libraries({target} INTERFACE {linked})")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("Module DAG violation", result.stderr)
                self.assertIn(f"'{named}'", result.stderr)


if __name__ == "__main__":
    unittest.main()
