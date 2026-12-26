#!/usr/bin/env python3
"""Test for scripts/ci/playtests.py (CTest `plana_playtests_test`): finding the scenarios, reading the game's JSON-RPC
output and writing the report rows. The game runs themselves are the nightly CI step. Standard library only.
"""

import json
import pathlib
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
SCRIPT = REPO_ROOT / "scripts" / "ci" / "playtests.py"
sys.path.insert(0, str(SCRIPT.parent))
import playtests  # noqa: E402

PASSED = {
    "Passed": True,
    "SimSec": 29.68,
    "WallSec": 4.53,
    "Performance": {"FrameWallTimeMs": {"AvgMs": 2.406, "MaxMs": 167.1}},
}
FAILED = {
    "Passed": False,
    "SimSec": 12.0,
    "WallSec": 2.0,
    "Failure": {"Step": 7, "Reason": "fail_if met: /game_state equals Caught"},
}


class Scenarios(unittest.TestCase):
    def test_every_game_playtest_is_found_in_order(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            games = pathlib.Path(folder)
            for game, name in (("b_game", "run"), ("a_game", "walk"), ("a_game", "escape")):
                path = games / game / "content" / "playtests" / f"{name}.playtest.json"
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("{}", encoding="utf-8")
            (games / "a_game" / "content" / "playtests" / "notes.json").write_text("{}", encoding="utf-8")
            self.assertEqual(
                playtests.find_scenarios(games), [("a_game", "escape"), ("a_game", "walk"), ("b_game", "run")]
            )

    def test_the_repository_has_the_three_sample_scenarios(self) -> None:
        games = {game for game, _ in playtests.find_scenarios(REPO_ROOT / "games")}
        self.assertTrue({"first_person_sample", "third_person_sample", "horror_sample"} <= games)


class Responses(unittest.TestCase):
    def test_responses_are_read_by_id_and_other_lines_skipped(self) -> None:
        stdout = "\n".join(
            [
                "loading...",
                json.dumps({"jsonrpc": "2.0", "id": 1, "result": PASSED}),
                "{not json",
                json.dumps({"jsonrpc": "2.0", "id": 2, "result": {"Path": "capture/escape.replay.json"}}),
            ]
        )
        responses = playtests.read_responses(stdout)
        self.assertEqual(sorted(responses), [1, 2])
        self.assertTrue(playtests.report_from(responses, 0)["Passed"])

    def test_a_missing_or_failed_call_is_a_failed_report(self) -> None:
        self.assertFalse(playtests.report_from({}, 1)["Passed"])
        self.assertIn("crash", playtests.report_from({}, 1)["Failure"]["Reason"])
        errored = playtests.report_from({1: {"id": 1, "error": {"code": -32602, "message": "no such scenario"}}}, 1)
        self.assertEqual(errored, {"Passed": False, "Failure": {"Reason": "no such scenario"}})

    def test_a_game_that_dies_after_its_answer_fails(self) -> None:
        report = playtests.report_from({1: {"id": 1, "result": PASSED}}, -11)
        self.assertFalse(report["Passed"])
        self.assertIn("exit code -11", report["Failure"]["Reason"])
        failed = playtests.report_from({1: {"id": 1, "result": FAILED}}, 1)
        self.assertEqual(failed["Failure"], FAILED["Failure"])


class Report(unittest.TestCase):
    def test_rows_carry_result_times_and_failure(self) -> None:
        passed = playtests.row("horror_sample", "escape", PASSED, "video.mp4")
        self.assertEqual(
            (passed["passed"], passed["sim_sec"], passed["avg_frame_ms"], passed["max_frame_ms"]),
            (True, 29.7, 2.41, 167.1),
        )
        failed = playtests.row("horror_sample", "escape", FAILED, "")
        self.assertFalse(failed["passed"])
        self.assertEqual(failed["reason"], "step 7: fail_if met: /game_state equals Caught")
        self.assertIn("FAILED (step 7", playtests.line(failed))

    def test_markdown_has_one_row_per_scenario(self) -> None:
        text = playtests.markdown([playtests.row("a", "x", PASSED, "video.mp4"), playtests.row("b", "y", FAILED, "")])
        rows = [line for line in text.splitlines() if line.startswith("| a ") or line.startswith("| b ")]
        self.assertEqual(len(rows), 2)
        self.assertIn("✅ passed", rows[0])
        self.assertIn("❌ step 7", rows[1])

    def test_rows_carry_soak_runs_and_frame_budget(self) -> None:
        soaked = {
            "Passed": True,
            "SimSec": 89.04,
            "WallSec": 11.2,
            "Soak": {"RunsRequested": 3, "RunsPassed": 3},
            "FrameBudget": {
                "AverageFrameMs": 2.15,
                "P95FrameMs": 3.4,
                "MaxFrameMs": 9.8,
                "LongFrames": 2,
                "TimedFrames": 5340,
            },
        }
        entry = playtests.row("horror_sample", "escape", soaked, "video.mp4", 3)
        self.assertEqual((entry["runs"], entry["p95_frame_ms"], entry["long_frames"]), ("3/3", 3.4, 2))
        self.assertIn("runs 3/3", playtests.line(entry))


if __name__ == "__main__":
    unittest.main()
