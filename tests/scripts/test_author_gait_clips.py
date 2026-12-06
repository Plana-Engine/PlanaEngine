#!/usr/bin/env python3
"""Test for scripts/author_gait_clips.py and scripts/author_jump_clips.py (CTest `plana_author_gait_clips_test`).

Every gait must close its loop, keep the planted foot moving back at exactly the clip's speed (no sliding), keep both
feet above the ground and bend every knee forward. Jumps must land with a foot at the ground and bend the knees
forward. Standard library only.
"""

import pathlib
import sys
import unittest

sys.dont_write_bytecode = True
REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts"))
import author_gait_clips as gaits  # noqa: E402
import author_jump_clips as jumps  # noqa: E402
from retarget_humanoid_clips import Mannequin, leg_segments, v_add  # noqa: E402

MANNEQUIN_GLB = REPO_ROOT / "content" / "models" / "mpfb2_human" / "mpfb2_human.glb"


class GaitClips(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mannequin = Mannequin(MANNEQUIN_GLB)

    def leg(self, walker: gaits.Walker, phase: float, side: str):
        hips, pose = walker.pose(phase)
        hip, thigh, shin, foot, _ = leg_segments(hips, pose, self.mannequin, side)
        ankle = v_add(v_add(hip, thigh), shin)
        return thigh, shin, ankle, v_add(ankle, foot)

    def test_planted_ball_moves_back_at_the_clip_speed(self) -> None:
        for gait in gaits.GAITS:
            walker = gaits.Walker(gait, self.mannequin)
            # Sole flat on the ground: the middle of the stance.
            first, last = 0.25 * gait.duty, 0.42 * gait.duty
            for side, offset in (("left", 0.0), ("right", 0.5)):
                start = self.leg(walker, first + offset, side)[3]
                end = self.leg(walker, last + offset, side)[3]
                duration_sec = (last - first) * gait.cycle_frames / gaits.FPS
                self.assertAlmostEqual((start[2] - end[2]) / duration_sec, gait.speed_mps, delta=0.03, msg=gait.name)

    def test_feet_stay_above_the_ground_and_knees_bend_forward(self) -> None:
        for gait in gaits.GAITS:
            walker = gaits.Walker(gait, self.mannequin)
            for frame in range(gait.cycle_frames):
                thigh, shin, _, ball = self.leg(walker, frame / gait.cycle_frames, "left")
                self.assertGreater(ball[1], self.mannequin.ball_height_m["left"] - 0.008, f"{gait.name} {frame}")
                # Positive when the shin points further back than the thigh.
                self.assertGreater(thigh[2] * -shin[1] - shin[2] * -thigh[1], 0.0, f"{gait.name} {frame}")

    def test_loops_close(self) -> None:
        for gait in gaits.GAITS:
            clip = gaits.build_clip(gait, self.mannequin)
            self.assertEqual(len(clip["frames"]), gait.cycle_frames + 1)
            self.assertEqual(clip["frames"][0], clip["frames"][-1])

    def test_jumps_land_on_a_foot_with_knees_bending_forward(self) -> None:
        to_metres = self.mannequin.pelvis_height_m / jumps.STANDING_HIPS_NORMALIZED
        for clip in jumps.build_clips(self.mannequin):
            lowest = float("inf")
            for frame in clip["frames"]:
                hips = [v * to_metres for v in frame["hips"]]
                balls = []
                for side in ("left", "right"):
                    hip, thigh, shin, foot, _ = leg_segments(hips, frame["rotations"], self.mannequin, side)
                    balls.append(v_add(v_add(v_add(hip, thigh), shin), foot)[1])
                    self.assertGreater(thigh[2] * -shin[1] - shin[2] * -thigh[1], 0.0, f"{clip['name']} {side}")
                lowest = min(lowest, *balls)
            self.assertAlmostEqual(lowest, self.mannequin.ball_height_m["left"], delta=0.05, msg=clip["name"])


if __name__ == "__main__":
    unittest.main()
