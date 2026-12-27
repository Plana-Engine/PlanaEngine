#!/usr/bin/env python3
"""Test for scripts/ci/object_shard.py (CTest `plana_object_shard_test`): what an object of a CI shard still waits for.
Standard library only.
"""

import pathlib
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import object_shard  # noqa: E402


class ObjectShardTest(unittest.TestCase):
    def after(self, line: str) -> str:
        with tempfile.TemporaryDirectory() as folder:
            build_file = pathlib.Path(folder) / "build.ninja"
            build_file.write_text(line + "\n", encoding="utf-8")
            object_shard.remove_steps_no_object_needs(build_file)
            return build_file.read_text(encoding="utf-8").rstrip("\n")

    def test_objects_wait_only_for_what_they_read(self) -> None:
        waits = "build cmake_object_order_depends_target_plana_tests: phony ||"
        for step in (
            "plana_cook_shaders",
            r"games\showcase\plana_stage_showcase",
            r"bin\plana_cooker.exe",
            r"tests\plana_engine_exports.def",
            r"tests\plana_engine_exports_definition",
            "tests/CMakeFiles/plana_engine_exports_definition",
        ):
            with self.subTest(step=step):
                self.assertEqual(self.after(f"{waits} {step} plana_build_record"), f"{waits} plana_build_record")

    def test_other_steps_keep_what_they_wait_for(self) -> None:
        link = r"build bin\game.dll: CXX_SHARED_LIBRARY_LINKER game.obj | tests\plana_engine_exports.def"
        self.assertEqual(self.after(link), link)


if __name__ == "__main__":
    unittest.main()
