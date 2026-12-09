#!/usr/bin/env python3
"""Test for scripts/motion_variants.py (CTest `plana_motion_variants_test`): labels, the comparison with the baseline
and the page of a batch folder. Standard library only; does not run the engine or ffmpeg."""

import json
import os
import shutil
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import motion_variants  # noqa: E402


def write_json(path, value):
    with open(path, "w", encoding="utf-8") as handle:
        json.dump(value, handle)


class MotionVariantsTest(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.folder, ignore_errors=True)

    def test_labels_follow_file_order(self):
        for name in ("b_turn", "a_scene"):
            write_json(os.path.join(self.folder, name + ".variant.json"), {"title": name})
        write_json(os.path.join(self.folder, "notes.json"), {})
        ids = motion_variants.variant_ids(self.folder)
        self.assertEqual(ids, ["a_scene", "b_turn"])
        self.assertEqual(motion_variants.labels_for(ids, "C"), {"a_scene": "C1", "b_turn": "C2"})

    def test_too_many_or_no_variants_are_refused(self):
        with self.assertRaises(ValueError):
            motion_variants.variant_ids(self.folder)
        for index in range(motion_variants.MAX_VARIANTS + 1):
            write_json(os.path.join(self.folder, f"v{index:02}.variant.json"), {"title": "t"})
        with self.assertRaises(ValueError):
            motion_variants.variant_ids(self.folder)

    def test_compare_uses_the_test_tolerances(self):
        baseline = {"walk.foot_slide_max_step_cm": 2.0, "walk.knee_deg": 10.0, "walk.stop_sec": 0.5}
        metrics = {"walk.foot_slide_max_step_cm": 3.0, "walk.knee_deg": 5.0, "walk.stop_sec": 0.52, "new_cm": 1.0}
        worse, better, same = motion_variants.compare(metrics, baseline)
        self.assertEqual([row[0] for row in worse], ["walk.foot_slide_max_step_cm"])
        self.assertEqual([row[0] for row in better], ["walk.knee_deg"])
        self.assertEqual([row[0] for row in same], ["walk.stop_sec"])
        with self.assertRaises(ValueError):
            motion_variants.tolerance("walk.speed_mps")

    def test_page_shows_each_variant_with_label_video_and_numbers(self):
        write_json(
            os.path.join(self.folder, "slow_turn.variant.json"),
            {
                "title": "느린 회전",
                "tuning_patches": [{"domain": "character", "fields": {"turn_speed_deg_per_sec": 360.0}}],
            },
        )
        write_json(os.path.join(self.folder, "unmeasured.variant.json"), {"title": "아직"})
        results = os.path.join(self.folder, "results")
        os.makedirs(results)
        moment = {"animation": "Grounded: walk", "start_stand_ticks": 10, "tick": 30, "time_sec": 0.5, "value": 9.0}
        write_json(
            os.path.join(results, "slow_turn.metrics.json"),
            {"metrics": {"walk.foot_slide_max_step_cm": 9.0}, "worst_moments": {"walk.foot_slide_max_step_cm": moment}},
        )
        with open(os.path.join(results, "slow_turn.mp4"), "wb") as handle:
            handle.write(b"mp4")
        baseline = os.path.join(self.folder, "base.json")
        write_json(baseline, {"metrics": {"walk.foot_slide_max_step_cm": 2.0}})

        page_path = motion_variants.build_page(self.folder, "B", baseline)
        with open(page_path, encoding="utf-8") as handle:
            page = handle.read()
        self.assertIn('id="B1"', page)
        self.assertIn('src="B1.mp4"', page)
        self.assertIn("turn_speed_deg_per_sec = 360.0", page)
        self.assertIn("나빠짐 1", page)
        self.assertIn("0.50초, 시작 +10틱, Grounded: walk", page)
        self.assertIn('id="B2"', page)
        self.assertIn("결과 없음", page)
        self.assertTrue(os.path.isfile(os.path.join(self.folder, "page", "B1.mp4")))


if __name__ == "__main__":
    unittest.main()
