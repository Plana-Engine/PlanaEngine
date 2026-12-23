#!/usr/bin/env python3
"""Test for scripts/check/check_changed_files.py (CTest `plana_check_changed_files_test`): the flags clang-tidy gets for
the compile commands of each compiler and the source files a changed header reaches. Standard library only.
"""

import contextlib
import io
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "check"))
import check_changed_files  # noqa: E402


def command(msvc: bool) -> list[str]:
    return check_changed_files.tidy_command(
        "engine/core/src/Uuid.cpp", pathlib.Path("config.yaml"), pathlib.Path("build"), msvc
    )


class TidyCommand(unittest.TestCase):
    def test_gcc_only_warning_flags_are_not_findings(self) -> None:
        self.assertIn("--extra-arg=-Wno-unknown-warning-option", command(msvc=False))

    def test_cl_flags_only_for_msvc_compile_commands(self) -> None:
        self.assertIn("--extra-arg=-Wno-unused-command-line-argument", command(msvc=True))
        self.assertNotIn("--extra-arg=-Wno-unused-command-line-argument", command(msvc=False))

    def test_cl_precompiled_header_is_not_read_by_clang(self) -> None:
        self.assertIn("--extra-arg=/Y-", command(msvc=True))
        self.assertNotIn("--extra-arg=/Y-", command(msvc=False))


class RunTidy(unittest.TestCase):
    def run_python(self, code: str) -> tuple[str, list[str]]:
        status, _, lines = check_changed_files.run_tidy("X.cpp", [sys.executable, "-c", code])
        return status, lines

    def test_a_clang_tidy_that_ends_badly_is_a_failure(self) -> None:
        status, lines = self.run_python("import sys; print('Error while processing X.cpp.'); sys.exit(3)")
        self.assertEqual((status, lines), ("fail", ["clang-tidy ended with 3", "Error while processing X.cpp."]))
        self.assertEqual(self.run_python("print('fine')"), ("ok", []))

    def test_a_missing_third_party_header_is_skipped(self) -> None:
        self.assertEqual(self.run_python("import sys; sys.exit(\"'a.h' file not found\")")[0], "skip")


BUILD = REPO_ROOT / "build" / "fake"
DEPS = """games/demo/CMakeFiles/demo_lib.dir/src/Doors.cpp.obj: #deps 2, deps mtime 1 (VALID)
    ../../games/demo/include/Doors.h
    ../../engine/core/include/plana/core/Math.h

games/demo/CMakeFiles/demo_lib.dir/src/Keys.cpp.obj: #deps 1, deps mtime 1 (VALID)
    ../../engine/core/include/plana/core/Math.h

games/demo/CMakeFiles/demo_lib.dir/cmake_pch.cxx.obj: #deps 2, deps mtime 1 (VALID)
    games/demo/CMakeFiles/demo_lib.dir/cmake_pch.hxx
    ../../engine/world/include/plana/world/World.h

engine/core/CMakeFiles/core.dir/src/Uuid.cpp.obj: #deps 1, deps mtime 1 (VALID)
    ../../engine/core/include/plana/core/Uuid.h
"""


def entry(source: str, output: str) -> dict:
    return {"directory": str(BUILD), "file": str(REPO_ROOT / source), "output": output}


ENTRIES = [
    entry("games/demo/src/Doors.cpp", "games/demo/CMakeFiles/demo_lib.dir/src/Doors.cpp.obj"),
    entry("games/demo/src/Keys.cpp", "games/demo/CMakeFiles/demo_lib.dir/src/Keys.cpp.obj"),
    {
        "directory": str(BUILD),
        "file": str(BUILD / "games/demo/CMakeFiles/demo_lib.dir/cmake_pch.cxx"),
        "output": "games/demo/CMakeFiles/demo_lib.dir/cmake_pch.cxx.obj",
    },
    entry("engine/core/src/Uuid.cpp", "engine/core/CMakeFiles/core.dir/src/Uuid.cpp.obj"),
]


def reached(*headers: str) -> list[str]:
    return check_changed_files.sources_reached(list(headers), DEPS, ENTRIES, BUILD)


class SourcesReached(unittest.TestCase):
    def test_only_sources_whose_object_read_the_header(self) -> None:
        self.assertEqual(reached("games/demo/include/Doors.h"), ["games/demo/src/Doors.cpp"])
        self.assertEqual(
            reached("engine/core/include/plana/core/Math.h"), ["games/demo/src/Doors.cpp", "games/demo/src/Keys.cpp"]
        )

    def test_header_in_precompiled_header_reaches_every_source_of_its_target(self) -> None:
        self.assertEqual(
            reached("engine/world/include/plana/world/World.h"), ["games/demo/src/Doors.cpp", "games/demo/src/Keys.cpp"]
        )

    def test_header_no_object_read_reaches_nothing(self) -> None:
        self.assertEqual(reached("engine/core/include/plana/core/Log.h"), [])


class SkipDependents(unittest.TestCase):
    def checked(self, with_dependents: bool) -> list[str]:
        files: list[str] = []
        with (
            tempfile.TemporaryDirectory() as build,
            mock.patch.object(check_changed_files, "write_tidy_config", return_value=pathlib.Path("config.yaml")),
            mock.patch.object(check_changed_files, "sources_including", return_value=["games/demo/src/Doors.cpp"]),
            mock.patch.object(
                check_changed_files, "run_tidy", side_effect=lambda file, _: (files.append(file), "ok", file, [])[1:]
            ),
            contextlib.redirect_stdout(io.StringIO()),
        ):
            (pathlib.Path(build) / "compile_commands.json").write_text("[]", encoding="utf-8")
            passed = check_changed_files.check_tidy(
                ["games/demo/include/Doors.h"], pathlib.Path(build), with_dependents
            )
        self.assertTrue(passed)
        return sorted(files)

    def test_unchanged_sources_a_header_reaches_are_checked_unless_skipped(self) -> None:
        self.assertEqual(self.checked(True), ["games/demo/include/Doors.h", "games/demo/src/Doors.cpp"])
        self.assertEqual(self.checked(False), ["games/demo/include/Doors.h"])


if __name__ == "__main__":
    unittest.main()
