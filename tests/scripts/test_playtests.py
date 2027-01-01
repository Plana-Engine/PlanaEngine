#!/usr/bin/env python3
"""Test for scripts/ci/playtests.py: finding the scenarios, reading the game's JSON-RPC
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
    "passed": True,
    "sim_sec": 29.68,
    "wall_sec": 4.53,
    "performance": {"frame_wall_time_ms": {"avg_ms": 2.406, "max_ms": 167.1}},
}
FAILED = {
    "passed": False,
    "sim_sec": 12.0,
    "wall_sec": 2.0,
    "failure": {"Step": 7, "reason": "fail_if met: /game_state equals Caught"},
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
        games = {game for game, _ in playtests.find_scenarios(REPO_ROOT / "samples")}
        self.assertTrue({"first_person_sample", "third_person_sample", "showcase"} <= games)

    def test_the_parts_share_out_every_scenario_once(self) -> None:
        scenarios = [("game", str(number)) for number in range(7)]
        parts = [playtests.part_of(scenarios, part, 3) for part in (1, 2, 3)]
        self.assertEqual(sorted(sum(parts, [])), scenarios)
        self.assertEqual([len(part) for part in parts], [3, 2, 2])
        self.assertEqual(playtests.part_of(scenarios, 1, 1), scenarios)


class Responses(unittest.TestCase):
    def test_responses_are_read_by_id_and_other_lines_skipped(self) -> None:
        stdout = "\n".join(
            [
                "loading...",
                json.dumps({"jsonrpc": "2.0", "id": 1, "result": PASSED}),
                "{not json",
                json.dumps({"jsonrpc": "2.0", "id": 2, "result": {"path": "capture/escape.replay.json"}}),
            ]
        )
        responses = playtests.read_responses(stdout)
        self.assertEqual(sorted(responses), [1, 2])
        self.assertTrue(playtests.report_from(responses, 0)["passed"])

    def test_a_missing_or_failed_call_is_a_failed_report(self) -> None:
        self.assertFalse(playtests.report_from({}, 1)["passed"])
        self.assertIn("crash", playtests.report_from({}, 1)["failure"]["reason"])
        errored = playtests.report_from({1: {"id": 1, "error": {"code": -32602, "message": "no such scenario"}}}, 1)
        self.assertEqual(errored, {"passed": False, "failure": {"reason": "no such scenario"}})

    def test_a_game_that_dies_after_its_answer_fails(self) -> None:
        report = playtests.report_from({1: {"id": 1, "result": PASSED}}, -11)
        self.assertFalse(report["passed"])
        self.assertIn("exit code -11", report["failure"]["reason"])
        failed = playtests.report_from({1: {"id": 1, "result": FAILED}}, 1)
        self.assertEqual(failed["failure"], FAILED["failure"])


class Report(unittest.TestCase):
    def test_rows_carry_result_times_and_failure(self) -> None:
        passed = playtests.row("showcase", "escape", PASSED, "video.mp4")
        self.assertEqual(
            (passed["passed"], passed["sim_sec"], passed["avg_frame_ms"], passed["max_frame_ms"]),
            (True, 29.7, 2.41, 167.1),
        )
        failed = playtests.row("showcase", "escape", FAILED, "")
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
            "passed": True,
            "sim_sec": 89.04,
            "wall_sec": 11.2,
            "soak": {"runs_requested": 3, "runs_passed": 3},
            "frame_budget": {
                "average_frame_ms": 2.15,
                "p95_frame_ms": 3.4,
                "max_frame_ms": 9.8,
                "long_frames": 2,
                "timed_frames": 5340,
            },
        }
        entry = playtests.row("showcase", "escape", soaked, "video.mp4", 3)
        self.assertEqual((entry["runs"], entry["p95_frame_ms"], entry["long_frames"]), ("3/3", 3.4, 2))
        self.assertIn("runs 3/3", playtests.line(entry))


if __name__ == "__main__":
    unittest.main()
