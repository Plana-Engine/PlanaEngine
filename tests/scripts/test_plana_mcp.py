#!/usr/bin/env python3
"""Test for scripts/plana_mcp.py (CTest `plana_plana_mcp_test`): the newest plana of the first checkout that has a
build is picked, the bridge runs from a copy next to it, and the copy is refreshed only when plana is newer.
Standard library only."""

import os
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import plana_mcp  # noqa: E402


def write_executable(checkout, preset, text, modified_sec):
    path = os.path.join(checkout, "build", preset, "bin", "plana" + plana_mcp.EXECUTABLE_SUFFIX)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text)
    os.utime(path, (modified_sec, modified_sec))
    return path


def read(path):
    with open(path, encoding="utf-8") as handle:
        return handle.read()


class PlanaMcpTest(unittest.TestCase):
    def test_newest_executable_of_the_first_checkout_with_a_build(self):
        with tempfile.TemporaryDirectory() as worktree, tempfile.TemporaryDirectory() as main_checkout:
            write_executable(main_checkout, "windows-release", "release", 1000)
            newer = write_executable(main_checkout, "windows-debug", "debug", 2000)
            self.assertEqual(plana_mcp.find_newest_executable([main_checkout]), newer)
            # A worktree without a build falls back to the main checkout; one with a build uses its own.
            self.assertEqual(plana_mcp.find_newest_executable([worktree, main_checkout]), newer)
            own = write_executable(worktree, "windows-debug", "own", 500)
            self.assertEqual(plana_mcp.find_newest_executable([worktree, main_checkout]), own)
            self.assertIsNone(plana_mcp.find_newest_executable([os.path.join(worktree, "missing")]))

    def test_bridge_copy_is_refreshed_only_when_plana_is_newer(self):
        with tempfile.TemporaryDirectory() as checkout:
            executable = write_executable(checkout, "windows-debug", "first", 1000)
            bridge = plana_mcp.stage_bridge(executable)
            self.assertEqual(os.path.dirname(bridge), os.path.dirname(executable))
            self.assertEqual(read(bridge), "first")
            with open(bridge, "w", encoding="utf-8") as handle:
                handle.write("kept")
            os.utime(bridge, (1000, 1000))
            self.assertEqual(read(plana_mcp.stage_bridge(executable)), "kept")
            write_executable(checkout, "windows-debug", "rebuilt", 2000)
            self.assertEqual(read(plana_mcp.stage_bridge(executable)), "rebuilt")

    def test_main_checkout_of_this_repository(self):
        main_checkout = plana_mcp.find_main_checkout(ROOT)
        self.assertIsNotNone(main_checkout)
        self.assertTrue(os.path.isdir(os.path.join(main_checkout, ".git")))


if __name__ == "__main__":
    unittest.main()
