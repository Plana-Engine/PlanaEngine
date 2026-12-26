#!/usr/bin/env python3
"""Test for scripts/capture/motion_clips.py and motion_clip_effect.py (CTest `plana_motion_clips_test`): the quick
pelvis reader agrees with the retargeter, faults are judged against people at the same speed, and a clip that is never
played or never missed is called out. Needs numpy and Pillow (CI's Linux jobs install them); does not run the engine."""

import os
import pathlib
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "..", "scripts", "capture"))

try:
    import motion_clip_effect
    import motion_clips
    import motion_trace
    import numpy as np
except ImportError as missing:
    print(f"skipped: needs numpy and Pillow ({missing})")
    sys.exit(0)

import test_retarget_humanoid_clips as bvh  # noqa: E402

HZ = 60.0


def moving(speed_mps, shake_m=0.0, slide_mps=0.0):
    """Hips at speed_mps over feet that stay planted, with one hand that shakes."""
    time = np.arange(300) / HZ
    zero = np.zeros_like(time)
    foot = np.stack([zero, zero, slide_mps * time], axis=1)
    hips = np.stack([zero, zero + 0.9, speed_mps * time], axis=1)
    shake = shake_m * np.random.default_rng(1).normal(size=len(time))
    return {
        "Hips": hips,
        "LeftToes": foot + [0.1, 0.0, 0.0],
        "RightToes": foot - [0.1, 0.0, 0.0],
        "LeftHand": hips + np.stack([zero + 0.3, shake, zero], axis=1),
    }


class MotionClipsTest(unittest.TestCase):
    def test_the_quick_reader_finds_the_pelvis_where_the_retargeter_does(self):
        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder) / "walk.bvh"
            bvh.write_bvh(path)
            quick, hz = motion_clips.pelvis_bones(motion_clips.read_take((None, str(path))))
            take = motion_trace.retargeter().read_bvh(path, hz)
        for bone, joint in (("Hips", "Hips"), ("LeftUpperLeg", "LeftHip"), ("RightUpperLeg", "RightHip")):
            index = take.names.index(joint)
            expected = np.array(
                [
                    take.world(translation, rotation)[0][index]
                    for translation, rotation in zip(take.frame_translation, take.frame_rotation, strict=True)
                ]
            )
            count = min(len(expected), len(quick[bone]))
            scale = np.linalg.norm(quick[bone][0]) / np.linalg.norm(expected[0])
            np.testing.assert_allclose(quick[bone][:count], expected[:count] * scale, atol=1e-6)

    def test_shaking_is_compared_with_people_at_the_same_speed(self):
        takes = [("MM_A", "a", moving(1.0, 0.001), HZ), ("MM_B", "b", moving(3.6, 0.004), HZ)]
        limits = motion_clips.FaultLimits(takes)
        self.assertEqual(limits.reasons(moving(3.6, 0.0035), HZ), [])
        self.assertIn("jitter", limits.reasons(moving(1.0, 0.0035), HZ)[0])
        self.assertIn("foot_slide", limits.reasons(moving(1.0, 0.0, 0.5), HZ)[0])

    def test_a_foot_under_the_floor_is_rejected(self):
        limits = motion_clips.FaultLimits([("MM_A", "a", moving(1.0, 0.001), HZ)])
        sunk = moving(1.0)
        sunk["LeftToes"] = sunk["LeftToes"] - [0.0, 0.05, 0.0]
        self.assertEqual(limits.reasons(sunk, HZ), ["foot 5 cm under the floor"])


class ClipEffectTest(unittest.TestCase):
    VARIANT = {
        "player_components": {
            "AnimationGraphPlayer": {"graph": "engine://animation_graphs/humanoid_motion_matching.animgraph.json"}
        },
        "graph_patch": {"motion_matching": {"past_trajectory_weight": 0.25}},
    }

    def test_each_clip_is_left_out_once_with_its_mirror(self):
        variants = motion_clip_effect.variants_of(self.VARIANT, ["SYN_A", "SYN_B"])
        clips = {name: variant["graph_patch"]["motion_matching"]["clips"] for name, variant in variants.items()}
        old = clips[motion_clip_effect.NO_CLIP]
        self.assertGreater(len(old), 0)
        added = [f"{motion_clip_effect.CLIP_URL}SYN_B", f"{motion_clip_effect.CLIP_URL}SYN_BMirror"]
        self.assertEqual(clips["SYN_A"], old + added)
        self.assertEqual(len(clips[motion_clip_effect.EVERY_CLIP]), len(old) + 4)
        self.assertEqual(variants["SYN_A"]["graph_patch"]["motion_matching"]["past_trajectory_weight"], 0.25)
        self.assertNotIn("clips", self.VARIANT["graph_patch"]["motion_matching"])

    def test_only_a_clip_that_is_played_and_missed_is_kept(self):
        shares = {
            motion_clip_effect.NO_CLIP: {"walk": 10.0, "sprint_turn180": 60.0},
            motion_clip_effect.EVERY_CLIP: {"walk": 10.0, "sprint_turn180": 20.0},
            "SYN_Used": {"walk": 10.0, "sprint_turn180": 60.0},
            "SYN_Spare": {"walk": 9.0, "sprint_turn180": 20.0},
            "SYN_Idle": {"walk": 10.0, "sprint_turn180": 20.0},
        }
        played = {"SYN_Used": {"sprint_turn180": 1.5}, "SYN_Spare": {"walk": 0.5}}
        faults = dict.fromkeys(shares, {"foot_slide_mps": 0.5, "jitter_mps3": 1.0})
        text = "\n".join(motion_clip_effect.report(["SYN_Used", "SYN_Spare", "SYN_Idle"], shares, faults, played))
        self.assertIn("sprint_turn180 60 -> 20%", text)
        self.assertIn("SYN_Idle: never played. Leave it out", text)
        self.assertIn("worth keeping: SYN_Used\n", text)


if __name__ == "__main__":
    unittest.main()
