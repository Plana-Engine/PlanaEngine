#!/usr/bin/env python3
"""Test for scripts/ci/slow_tests.py (CTest `plana_slow_tests_test`): test times read from a CTest log, and which of
them belong to a new test. No network needed. Standard library only.
"""

import pathlib
import sys
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts" / "ci"))
import slow_tests  # noqa: E402

LOG = """2026-12-24T01:00:00Z  12/239 Test #1094: Probe GI: light, twice .........   Passed   57.67 sec
2026-12-24T01:00:01Z  13/239 Test #1095: Jump (long) lands ...***Failed    0.51 sec
2026-12-24T01:00:02Z        Start 1096: Not finished yet
"""


class SlowTests(unittest.TestCase):
    def setUp(self) -> None:
        self.times = slow_tests.read_times(LOG, "Linux")

    def test_reads_name_and_time(self) -> None:
        read = [(time.name, time.time_sec) for time in self.times]
        self.assertEqual(read, [("Probe GI: light, twice", 57.67), ("Jump (long) lands", 0.51)])

    def test_warns_only_about_slow_tests_the_change_adds(self) -> None:
        added = '+TEST_CASE("Probe GI: light, twice", "[render]") {\n+TEST_CASE("Jump (long) lands", "[anim]") {'
        self.assertEqual(slow_tests.new_slow_tests(self.times, added), self.times[:1])
        self.assertEqual(slow_tests.new_slow_tests(self.times, '+    Run("another test");'), [])


if __name__ == "__main__":
    unittest.main()
