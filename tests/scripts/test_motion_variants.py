#!/usr/bin/env python3
"""Test for scripts/capture/motion_variants.py (CTest `plana_motion_variants_test`): labels, the comparison with the
baseline and the page of a batch folder. Standard library only; does not run the engine or ffmpeg."""

import json
import os
import shutil
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts", "capture"))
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
            write_json(os.path.join(self.folder, name + ".variant.json"), {"Title": name})
        write_json(os.path.join(self.folder, "notes.json"), {})
        ids = motion_variants.variant_ids(self.folder)
        self.assertEqual(ids, ["a_scene", "b_turn"])
        self.assertEqual(motion_variants.labels_for(ids, "C"), {"a_scene": "C1", "b_turn": "C2"})

    def test_too_many_or_no_variants_are_refused(self):
        with self.assertRaises(ValueError):
            motion_variants.variant_ids(self.folder)
        for index in range(motion_variants.MAX_VARIANTS + 1):
            write_json(os.path.join(self.folder, f"v{index:02}.variant.json"), {"Title": "t"})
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
                "Title": "느린 회전",
                "TuningPatches": [{"Domain": "animation", "Fields": {"lod_enabled": False}}],
                "GraphPatch": {"BlendWeightHalfLifeSec": 0.1},
            },
        )
        write_json(os.path.join(self.folder, "unmeasured.variant.json"), {"Title": "아직"})
        results = os.path.join(self.folder, "results")
        os.makedirs(results)
        moment = {"Animation": "Grounded: walk", "StartStandTicks": 10, "Tick": 30, "TimeSec": 0.5, "Value": 9.0}
        write_json(
            os.path.join(results, "slow_turn.metrics.json"),
            {"Metrics": {"walk.foot_slide_max_step_cm": 9.0}, "WorstMoments": {"walk.foot_slide_max_step_cm": moment}},
        )
        with open(os.path.join(results, "slow_turn.mp4"), "wb") as handle:
            handle.write(b"mp4")
        baseline = os.path.join(self.folder, "base.json")
        write_json(baseline, {"Metrics": {"walk.foot_slide_max_step_cm": 2.0}})

        page_path = motion_variants.build_page(self.folder, "B", baseline)
        with open(page_path, encoding="utf-8") as handle:
            page = handle.read()
        self.assertIn('id="B1"', page)
        self.assertIn('src="B1.mp4"', page)
        self.assertIn("graph: BlendWeightHalfLifeSec = 0.1", page)
        self.assertIn("animation: lod_enabled = False", page)
        self.assertIn("나빠짐 1", page)
        self.assertIn("0.50초, 시작 +10틱, Grounded: walk", page)
        self.assertIn('id="B2"', page)
        self.assertIn("결과 없음", page)
        self.assertTrue(os.path.isfile(os.path.join(self.folder, "page", "B1.mp4")))

    def test_worst_buttons_find_the_movie_frames(self):
        timeline = {
            "FrameSec": 1.0 / 60.0,
            "Segments": [
                {"Scenarios": ["walk_start", "walk"], "FirstFrame": 0},
                {"Scenarios": ["walk_turn90"], "FirstFrame": 100},
            ],
            "Frames": [{"LeftFootCm": 0.0, "RightFootCm": 0.0, "SpeedMps": 0.0, "Animation": "a", "BodyPopCm": 0.0}]
            * 150,
        }
        timeline["Frames"][120] = dict(timeline["Frames"][120], BodyPopCm=12.0)
        moments = {
            "walk.foot_slide_max_step_cm": {"Tick": 40, "Value": 2.0},
            "walk_turn90.foot_slide_max_step_cm": {"Tick": 11, "Value": 5.0},
            "stairs_up_walk.foot_slide_max_step_cm": {"Tick": 3, "Value": 9.0},
            "walk.jerk_max_mps3": {"Tick": 61, "Value": 800.0},
        }
        self.assertEqual(
            motion_variants.worst_frames(timeline, moments),
            [("최악 미끄러짐", 110), ("최악 흔들림", 60), ("최대 튐 12.0cm", 120)],
        )
        self.assertEqual(motion_variants.worst_frames(None, moments), [])

    def test_page_draws_the_timeline_under_the_video(self):
        write_json(os.path.join(self.folder, "a.variant.json"), {"Title": "a"})
        results = os.path.join(self.folder, "results")
        os.makedirs(results)
        write_json(os.path.join(results, "a.metrics.json"), {"Metrics": {}, "WorstMoments": {}})
        frame = {"LeftFootCm": 1.0, "RightFootCm": 2.0, "SpeedMps": 1.5, "Animation": "x", "BodyPopCm": 0.5}
        write_json(
            os.path.join(results, "a.timeline.json"),
            {
                "FrameSec": 1.0 / 60.0,
                "Segments": [{"Scenarios": ["walk"], "FirstFrame": 0}],
                "Frames": [frame, dict(frame, Animation="y")],
            },
        )
        baseline = os.path.join(self.folder, "base.json")
        write_json(baseline, {"Metrics": {}})
        with open(motion_variants.build_page(self.folder, "C", baseline), encoding="utf-8") as handle:
            page = handle.read()
        self.assertIn('<canvas class="graph" data-video="C1"', page)
        self.assertIn('"switches":[1]', page)
        self.assertIn("최대 튐 0.5cm", page)
        self.assertIn('id="play-all"', page)

    def test_page_compares_with_the_first_variant_by_default(self):
        results = os.path.join(self.folder, "results")
        os.makedirs(results)
        for variant_id, slide in (("a_base", 2.0), ("b_try", 9.0)):
            write_json(os.path.join(self.folder, f"{variant_id}.variant.json"), {"Title": variant_id})
            write_json(
                os.path.join(results, f"{variant_id}.metrics.json"),
                {"Metrics": {"walk.foot_slide_max_step_cm": slide}, "WorstMoments": {}},
            )
        with open(motion_variants.build_page(self.folder, "D"), encoding="utf-8") as handle:
            page = handle.read()
        self.assertIn("기준: a_base.metrics.json", page)
        self.assertEqual(page.count("나빠짐 1"), 1)

    def test_a_verdict_names_the_winner_once(self):
        os.makedirs(os.path.join(self.folder, "batch", "results"))
        batch = os.path.join(self.folder, "batch")
        write_json(os.path.join(batch, "results", "blind.json"), {"top": "new", "bottom": "old"})
        self.assertIn("new", motion_variants.record_verdict(batch, "top", "the feet stay put"))
        (record,) = motion_variants.read_history(batch)
        self.assertEqual((record["winner"], record["pair"]), ("new", ["new", "old"]))
        with self.assertRaises(ValueError):
            motion_variants.record_verdict(batch, "top", "again")

    def test_the_title_does_not_make_a_variant_new(self):
        settings = {"Title": "a", "PlayerComponents": {"Animator": {"TransitionHalfLifeSec": 0.1}}}
        key = motion_variants.variant_key(settings, "no_such_build")
        self.assertEqual(key, motion_variants.variant_key(settings | {"Title": "b"}, "no_such_build"))
        self.assertNotEqual(key, motion_variants.variant_key({"Title": "a"}, "no_such_build"))


if __name__ == "__main__":
    unittest.main()
