#!/usr/bin/env python3
"""Test for scripts/capture/particle_preview.py: the once/looping guess, the clip
length, the camera placement, where an effect file is played from, the preview scene and the ffmpeg commands. Standard
library only; runs neither the engine nor ffmpeg."""

import argparse
import json
import os
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts", "capture"))
import particle_preview  # noqa: E402


def emitter(spawn, lifetime=None):
    start_modules = [] if lifetime is None else [{"type": "Lifetime", "sec": lifetime}]
    return {"spawn": spawn, "init": start_modules}


def preview_args(**overrides):
    values = {"fps": 30, "seconds": 2.0, "height": 720}
    values.update(overrides)
    return argparse.Namespace(**values)


class PlaysOnceTest(unittest.TestCase):
    def test_a_rate_without_duration_keeps_playing(self):
        effect = {"emitters": [emitter({"burst_count": 20}), emitter({"rate_per_sec": 10.0})]}
        self.assertFalse(particle_preview.plays_once(effect))

    def test_a_burst_interval_without_duration_keeps_playing(self):
        effect = {"emitters": [emitter({"burst_count": 5, "burst_interval_sec": 0.5})]}
        self.assertFalse(particle_preview.plays_once(effect))

    def test_bursts_and_timed_emission_play_once(self):
        effect = {"emitters": [emitter({"burst_count": 40}), emitter({"rate_per_sec": 30.0, "duration_sec": 0.4})]}
        self.assertTrue(particle_preview.plays_once(effect))


class OnceLengthTest(unittest.TestCase):
    def test_longest_duration_plus_lifetime_plus_tail(self):
        effect = {
            "emitters": [
                emitter({"burst_count": 40}, lifetime={"random": [0.5, 1.2]}),
                emitter({"rate_per_sec": 30.0, "duration_sec": 0.4}, lifetime=0.6),
            ]
        }
        self.assertAlmostEqual(particle_preview.once_length_sec(effect), 1.2 + particle_preview.ONCE_TAIL_SEC)

    def test_a_delayed_emitter_plays_to_its_end(self):
        effect = {"emitters": [emitter({"burst_count": 5, "delay_sec": 3.0}, lifetime=0.5)]}
        self.assertAlmostEqual(particle_preview.once_length_sec(effect), 3.5 + particle_preview.ONCE_TAIL_SEC)

    def test_missing_lifetime_counts_the_engine_default_of_one_second(self):
        effect = {"emitters": [emitter({"burst_count": 1, "duration_sec": 0.5})]}
        self.assertAlmostEqual(particle_preview.once_length_sec(effect), 1.5 + particle_preview.ONCE_TAIL_SEC)


class CameraTest(unittest.TestCase):
    def test_level_camera_sits_on_plus_z_at_the_target_height(self):
        camera = particle_preview.camera_transform(6.0, 1.5, 0.0)
        self.assertEqual(camera, {"position": [0.0, 1.5, 6.0], "rotation": [-0.0, 0.0, 0.0]})

    def test_tilted_camera_rises_and_looks_down(self):
        camera = particle_preview.camera_transform(2.0, 1.0, 30.0)
        self.assertEqual(camera["position"], [0.0, 2.0, 1.7321])
        self.assertEqual(camera["rotation"], [-30.0, 0.0, 0.0])


class SceneTest(unittest.TestCase):
    def test_scene_holds_stage_prefabs_and_the_effect_pointing_up(self):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "scenes", "fire.scene.json")
            camera = particle_preview.camera_transform(6.0, 1.5, 8.0)
            particle_preview.write_scene(path, "day", "game://particles/fire.particle.json", True, camera, 0.5)
            with open(path, encoding="utf-8") as handle:
                scene = json.load(handle)
        entities = {entity["name"]: entity["components"] for entity in scene["entities"]}
        self.assertEqual(
            entities["PreviewCamera"]["Prefab"]["path"],
            "engine://editor/prefabs/particle_preview/day_camera.prefab.json",
        )
        self.assertEqual(
            entities["Stage"]["Prefab"]["path"], "engine://editor/prefabs/particle_preview/day_stage.prefab.json"
        )
        self.assertEqual(
            entities["Effect"]["ParticleEffect"],
            {"effect_path": "game://particles/fire.particle.json", "playback": "Once"},
        )
        self.assertEqual(entities["Effect"]["Transform"]["rotation"], [90.0, 0.0, 0.0])

    def test_stage_prefabs_exist(self):
        for stage in particle_preview.STAGES:
            for kind in ("camera", "stage"):
                path = os.path.join(
                    ROOT, "engine", "content", "editor", "prefabs", "particle_preview", f"{stage}_{kind}.prefab.json"
                )
                self.assertTrue(os.path.isfile(path), path)

    def test_looping_effect_leaves_once_out(self):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "loop.scene.json")
            camera = particle_preview.camera_transform(6.0, 1.5, 8.0)
            particle_preview.write_scene(path, "night", "engine://particles/x.particle.json", False, camera, 0.0)
            with open(path, encoding="utf-8") as handle:
                scene = json.load(handle)
        self.assertEqual(
            scene["entities"][2]["components"]["ParticleEffect"], {"effect_path": "engine://particles/x.particle.json"}
        )
        self.assertEqual(len(scene["entities"]), 3)

    def test_backdrop_adds_a_checkered_wall_behind_the_effect(self):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "wall.scene.json")
            camera = particle_preview.camera_transform(5.0, 1.2, 8.0)
            particle_preview.write_scene(path, "day", "game://particles/haze.particle.json", False, camera, 0.0, True)
            with open(path, encoding="utf-8") as handle:
                scene = json.load(handle)
        wall = scene["entities"][3]
        self.assertEqual(wall["name"], "Backdrop")
        self.assertLess(wall["components"]["Transform"]["position"][2], 0.0)

    def test_a_once_effect_ends_after_playing(self):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "spark.scene.json")
            camera = particle_preview.camera_transform(5.0, 1.2, 8.0)
            particle_preview.write_scene(path, "night", "game://spark.particle.json", True, camera, 0.0)
            with open(path, encoding="utf-8") as handle:
                scene = json.load(handle)
        self.assertEqual(
            scene["entities"][2]["components"]["ParticleEffect"],
            {"effect_path": "game://spark.particle.json", "playback": "Once"},
        )


class EffectContentTest(unittest.TestCase):
    def test_a_file_plays_where_it_is_so_saving_it_reaches_the_engine(self):
        path, root = particle_preview.effect_content(os.path.join("scratch", "fx", "fire_a.particle.json"))
        self.assertEqual(path, "game://fire_a.particle.json")
        self.assertEqual(root, os.path.abspath(os.path.join("scratch", "fx")))

    def test_an_engine_path_needs_no_game_content_root(self):
        source = "engine://particles/campfire.particle.json"
        self.assertEqual(particle_preview.effect_content(source), (source, None))


class LabelTest(unittest.TestCase):
    def test_labels_drop_the_extension_and_stay_unique(self):
        used = set()
        first = particle_preview.effect_label("a/fire.particle.json", used)
        second = particle_preview.effect_label("b/fire.particle.json", used)
        self.assertEqual((first, second), ("fire", "fire_2"))


class FfmpegCommandTest(unittest.TestCase):
    def test_short_clip_repeats_to_fill_the_length_beside_a_looping_one(self):
        columns = [
            ("out/burst", {"frame_count": 25, "frame_pattern": "frame_%06d.png"}),
            ("out/fire", {"frame_count": 60, "frame_pattern": "frame_%06d.png"}),
        ]
        command = particle_preview.build_preview_command(preview_args(), columns, None, "out/preview.mp4")
        burst = command.index(os.path.join("out/burst", "frame_%06d.png"))
        fire = command.index(os.path.join("out/fire", "frame_%06d.png"))
        self.assertEqual(command[burst - 5 : burst - 3], ["-stream_loop", "2"])
        self.assertEqual(command[fire - 5 : fire - 3], ["-stream_loop", "0"])
        self.assertTrue(command[command.index("-filter_complex") + 1].endswith("[c0][c1]hstack=inputs=2[v]"))
        self.assertEqual(command[command.index("-frames:v") + 1], "60")
        self.assertEqual(command[-1], "out/preview.mp4")

    def test_reference_image_is_held_and_scaled_to_the_same_height(self):
        columns = [("out/fire", {"frame_count": 60, "frame_pattern": "frame_%06d.png"})]
        command = particle_preview.build_preview_command(preview_args(), columns, "ref/fire.png", "out/preview.mp4")
        self.assertEqual(command[command.index("ref/fire.png") - 5], "-loop")
        graph = command[command.index("-filter_complex") + 1]
        self.assertIn("[1:v]fps=30,scale=-2:720,setsar=1[c1]", graph)

    def test_reference_video_loops(self):
        columns = [("out/fire", {"frame_count": 60, "frame_pattern": "frame_%06d.png"})]
        command = particle_preview.build_preview_command(preview_args(), columns, "ref/fire.mp4", "out/preview.mp4")
        at = command.index("ref/fire.mp4")
        self.assertEqual(command[at - 3 : at], ["-stream_loop", "-1", "-i"])

    def test_sheet_picks_evenly_spaced_stills(self):
        command = particle_preview.build_sheet_command(preview_args(seconds=8.0, fps=10), "p.mp4", "sheet.jpg", 1)
        video = command[command.index("-vf") + 1]
        self.assertIn("eq(n\\,5)+eq(n\\,15)", video)
        self.assertIn("tile=4x2", video)
        self.assertEqual(command[-5:], ["-frames:v", "1", "-q:v", "3", "sheet.jpg"])

    def test_sheet_of_several_columns_puts_fewer_stills_a_row(self):
        for column_count, tile in ((2, "tile=2x4"), (3, "tile=1x8"), (5, "tile=1x8")):
            command = particle_preview.build_sheet_command(preview_args(), "p.mp4", "sheet.jpg", column_count)
            self.assertIn(tile, command[command.index("-vf") + 1])


if __name__ == "__main__":
    unittest.main()
