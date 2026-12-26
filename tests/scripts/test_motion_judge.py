#!/usr/bin/env python3
"""Test for scripts/capture/motion_judge.py and the modules it uses (CTest `plana_motion_judge_test`): a motion like
the reference scores as human, sliding and pops do not, and a move nobody recorded is named. Needs numpy and Pillow
(CI's Linux jobs install them); does not run the engine."""

import json
import os
import shutil
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts", "capture"))

try:
    import motion_judge
    import motion_trace
    import numpy as np
except ImportError as missing:
    print(f"skipped: needs numpy and Pillow ({missing})")
    sys.exit(0)

HZ = 60.0
CONTROLLER = {
    "walk_speed_mps": 1.25,
    "sprint_speed_mps": 4.0,
    "ground_acceleration_mps2": 3.0,
    "ground_full_speed_sec": 0.0,
    "ground_deceleration_mps2": 3.0,
    "turn_speed_deg_per_sec": 270.0,
    "ground_turn_friction_per_sec": 3.0,
    "face_before_accelerating": True,
}


def walk(duration_sec, speed_mps, stride_hz, phase=0.0):
    """A stick figure walking along +Z: legs and arms swing at stride_hz."""
    time = np.arange(round(duration_sec * HZ)) / HZ
    swing = 0.45 * np.sin(2.0 * np.pi * stride_hz * time + phase)
    hips = np.stack([np.zeros_like(time), np.full_like(time, 0.9), speed_mps * time], axis=1)
    bones = {"Hips": hips}
    for name, height in (("Spine", 0.1), ("Chest", 0.2), ("UpperChest", 0.35), ("Neck", 0.5), ("Head", 0.6)):
        bones[name] = hips + [0.0, height, 0.0]
    for side, sign in (("Left", 1.0), ("Right", -1.0)):

        def hang(start, length, angle):
            return start + length * np.stack([0.0 * angle, -np.cos(angle), np.sin(angle)], axis=1)

        bones[f"{side}UpperLeg"] = hips + [0.1 * sign, 0.0, 0.0]
        bones[f"{side}LowerLeg"] = hang(bones[f"{side}UpperLeg"], 0.42, sign * swing)
        bones[f"{side}Foot"] = hang(bones[f"{side}LowerLeg"], 0.42, sign * swing - 0.1)
        bones[f"{side}Toes"] = bones[f"{side}Foot"] + [0.0, -0.05, 0.15]
        bones[f"{side}Shoulder"] = bones["UpperChest"] + [0.05 * sign, 0.1, 0.0]
        bones[f"{side}UpperArm"] = bones["UpperChest"] + [0.18 * sign, 0.1, 0.0]
        bones[f"{side}LowerArm"] = hang(bones[f"{side}UpperArm"], 0.27, -sign * swing)
        bones[f"{side}Hand"] = hang(bones[f"{side}LowerArm"], 0.25, 0.2 - sign * swing)
    return bones


def write_trace(path, bones, name="walk"):
    names = list(bones)
    ticks = len(bones["Hips"])
    scenario = {
        "name": name,
        "start_stand_ticks": 0,
        "action_tick": 10,
        "animation": [name] * ticks,
        "grounded": [True] * ticks,
        "clip": [0] * ticks,
        "search_cost": [0.0] * ticks,
        "capsule_m": (bones["Hips"] * [1.0, 0.0, 1.0]).ravel().tolist(),
        "bones_m": np.stack([bones[name] for name in names], axis=1).ravel().tolist(),
    }
    with open(path, "w", encoding="utf-8") as handle:
        json.dump({"tick_sec": 1.0 / HZ, "bones": names, "controller": CONTROLLER, "scenarios": [scenario]}, handle)


class MotionJudgeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.judge = motion_judge.Judge(
            [
                ("MM_A", "person a", walk(6.0, 1.2, 0.9), HZ),
                ("MM_B", "person b", walk(6.0, 1.3, 0.95, 1.0), HZ),
                ("MM_C", "person c", walk(6.0, 1.25, 0.92, 2.0), HZ),
            ]
        )

    def setUp(self):
        self.folder = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.folder, ignore_errors=True)

    def judged(self, bones):
        trace = os.path.join(self.folder, "v.trace.json")
        write_trace(trace, bones)
        sheet = os.path.join(self.folder, "v.sheet.png")
        result = self.judge.judge(trace, sheet, "v")
        self.assertTrue(os.path.isfile(sheet))
        return result

    def test_a_walk_like_the_recordings_is_human(self):
        self.assertLess(self.judged(walk(4.0, 1.25, 0.92, 0.5))["metrics"]["walk.unlike_human_time_pct"], 10.0)

    def test_legs_too_slow_for_the_speed_are_called_sliding(self):
        result = self.judged(walk(4.0, 3.0, 0.92))
        self.assertGreater(result["metrics"]["walk.unlike_human_time_pct"], 90.0)
        self.assertEqual(result["moments"][0]["cause"], "travel")

    def test_a_step_with_no_input_is_measured(self):
        bones = walk(4.0, 0.0, 0.92)
        still = {name: np.repeat(positions[:1], len(positions), axis=0) for name, positions in bones.items()}
        lifted = still | {"LeftFoot": still["LeftFoot"] + np.outer(np.arange(240) // 200, [0.0, 0.08, 0.0])}
        for motion, expected in ((still, 0.0), (lifted, 8.0)):
            trace = os.path.join(self.folder, "v.trace.json")
            write_trace(trace, motion, "idle")
            metrics = self.judge.judge(trace, os.path.join(self.folder, "v.sheet.png"), "v")["metrics"]
            self.assertAlmostEqual(metrics["idle.unasked_step_cm"], expected, places=1)

    def test_a_pop_is_found_at_its_tick(self):
        bones, other = walk(4.0, 1.25, 0.92), walk(4.0, 1.25, 0.92, np.pi)
        popped = {name: np.concatenate([bones[name][:120], other[name][120:]]) for name in bones}
        moment = self.judged(popped)["moments"][0]
        self.assertEqual(moment["cause"], "pose_speed")
        self.assertLessEqual(abs(moment["tick"] - 120), 1)

    def test_a_move_without_a_recording_is_named(self):
        moves = {move["label"]: move["recordings"] for move in self.judged(walk(4.0, 1.25, 0.92))["moves"]}
        self.assertEqual(moves["걷기 유지"], 3)
        self.assertEqual(moves["달리기 중 180° 방향 전환"], 0)
        gap = {"coverage": {"recordings": 0, "closest_path_cm": 40.0, "closest_facing_deg": 60.0}, "cause": "travel"}
        self.assertIn("no recording makes this move", motion_judge.next_step(gap))

    def test_a_blind_sheet_hides_which_variant_is_on_top(self):
        results = os.path.join(self.folder, "results")
        os.makedirs(results)
        for name in ("old", "new"):
            write_trace(os.path.join(results, f"{name}.trace.json"), walk(2.0, 1.25, 0.92))
        sheet = motion_judge.blind_pair(self.folder, "old", "new", self.judge)
        self.assertNotIn("old", os.path.basename(sheet))
        with open(os.path.join(results, "blind.json"), encoding="utf-8") as handle:
            self.assertEqual(sorted(json.load(handle).values()), ["new", "old"])


class MannequinTakesTest(unittest.TestCase):
    def test_the_committed_takes_stand_on_the_ground(self):
        directory = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, directory, ignore_errors=True)
        name = "MM_100STYLE_Neutral_ID.json.gz"
        shutil.copy(os.path.join(motion_trace.CLIP_DIRECTORY, name), directory)
        cache, motion_trace.CACHE_DIRECTORY = motion_trace.CACHE_DIRECTORY, os.path.join(directory, "cache")
        self.addCleanup(setattr, motion_trace, "CACHE_DIRECTORY", cache)
        for _ in range(2):  # The second time reads the cache.
            ((_, performance, bones, hz),) = motion_trace.load_takes(directory)
            self.assertIn("100STYLE", performance)
            self.assertAlmostEqual(hz, 30.0, places=1)
            self.assertLess(abs(float(np.median(bones["LeftToes"][:, 1]))), 0.05)
            self.assertGreater(float(np.median(bones["Head"][:, 1])), 1.3)


if __name__ == "__main__":
    unittest.main()
