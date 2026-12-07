#!/usr/bin/env python3
"""Test for the look-dev scripts (CTest `plana_lookdev_scripts_test`, docs/LOOKDEV.md).

Checks that the committed look-dev scenes and kit are exactly what their generators write (so a hand edit or a
generator change without regenerating fails here), that lookdev_capture.py builds one capture per
preset x shot x view with the right camera switches, and that lookdev_compare.py builds a page from two
capture folders. Standard library only; no engine run.
"""

import argparse
import filecmp
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

sys.dont_write_bytecode = True
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
SCRIPTS_DIRECTORY = os.path.join(ROOT, "scripts")
sys.path.insert(0, SCRIPTS_DIRECTORY)
import generate_lookdev_kit  # noqa: E402
import generate_lookdev_scenes  # noqa: E402
import lookdev_capture  # noqa: E402


def write_png(path, rgb):
    raw = b"".join(b"\x00" + bytes(rgb) * 4 for _ in range(2))

    def chunk(tag, payload):
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload))

    with open(path, "wb") as handle:
        handle.write(
            b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 2, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw))
            + chunk(b"IEND", b"")
        )


class LookDevGeneratorsTest(unittest.TestCase):
    def test_committed_scenes_match_generator(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            for preset in generate_lookdev_scenes.PRESETS:
                generate_lookdev_scenes.build_scene(
                    preset,
                    temporary_directory,
                    "engine://models/vroid_sample_a",
                    "engine://models/mpfb2_human/anim_Idle",
                    1.41,
                )
                name = f"lookdev_{preset}.scene.json"
                self.assertTrue(
                    filecmp.cmp(
                        os.path.join(temporary_directory, name),
                        os.path.join(ROOT, "content", "scenes", name),
                        shallow=False,
                    ),
                    f"{name} differs; rerun scripts/generate_lookdev_scenes.py",
                )

    def test_committed_kit_matches_generator(self):
        original = generate_lookdev_kit.MODEL_DIRECTORY
        with tempfile.TemporaryDirectory() as temporary_directory:
            generate_lookdev_kit.MODEL_DIRECTORY = temporary_directory
            try:
                generate_lookdev_kit.main()
            finally:
                generate_lookdev_kit.MODEL_DIRECTORY = original
            for name in ("lookdev_kit.gltf", "lookdev_kit.bin"):
                self.assertTrue(
                    filecmp.cmp(os.path.join(temporary_directory, name), os.path.join(original, name), shallow=False),
                    f"{name} differs; rerun scripts/generate_lookdev_kit.py",
                )

    def test_kit_has_color_chart_and_balls(self):
        materials = generate_lookdev_kit.build_materials()
        chart = [name for name in materials if name.startswith("LookDev_Chart") and name != "LookDev_ChartBoard"]
        self.assertEqual(len(chart), 24)
        gray = materials["LookDev_GrayBall"]["pbrMetallicRoughness"]
        self.assertEqual(gray["baseColorFactor"][:3], [0.18, 0.18, 0.18])
        self.assertEqual(materials["LookDev_ChromeBall"]["pbrMetallicRoughness"]["metallicFactor"], 1.0)


class LookDevCaptureTest(unittest.TestCase):
    def test_commands_switch_cameras_and_capture_every_combination(self):
        args = argparse.Namespace(
            patch=[["toon", "{}"]],
            presets=["day", "night"],
            shots=["full", "kit"],
            views=["Lit", "WorldNormal"],
            scene_dir="engine://scenes",
            warmup_ticks=30,
            settle=3,
        )
        commands, images = lookdev_capture.build_commands(args, os.path.join(ROOT, "content"))
        self.assertEqual(len(images), 2 * 2 * 2)
        self.assertEqual(
            {image["file"] for image in images if image["view"] == "Lit"},
            {"day_full.png", "day_kit.png", "night_full.png", "night_kit.png"},
        )
        saved = [c for c in commands if c["method"] == "render_capture" and c["params"].get("output_path")]
        self.assertEqual(len(saved), len(images))
        self.assertEqual(sum(1 for c in commands if c["method"] == "render_capture"), len(images) * 3)
        self.assertEqual(
            [c["params"]["path"] for c in commands if c["method"] == "scene_load"],
            ["engine://scenes/lookdev_night.scene.json"],
        )
        self.assertEqual(commands[0]["method"], "tuning_patch")
        # The camera made primary right before day_kit.png is Shot_Kit, and only that one.
        index = next(i for i, c in enumerate(commands) if c["params"].get("output_path") == "captures/day_kit.png")
        patches = [c for c in commands[:index] if c["method"] == "entity_patch"][-4:]
        cameras = lookdev_capture.shot_cameras(os.path.join(ROOT, "content", "scenes", "lookdev_day.scene.json"))
        primary = [c["params"]["uuid"] for c in patches if c["params"]["components"]["Camera"]["primary"]]
        self.assertEqual(primary, [cameras["kit"]])


class LookDevCompareTest(unittest.TestCase):
    def test_page_lists_both_runs(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            for label, rgb in (("before", (10, 20, 30)), ("after", (12, 20, 30))):
                folder = os.path.join(temporary_directory, label)
                os.makedirs(folder)
                write_png(os.path.join(folder, "day_full.png"), rgb)
                manifest = {
                    "label": label,
                    "git": "abc",
                    "exe": "plana",
                    "width": 4,
                    "height": 2,
                    "patches": [],
                    "seconds": 1.0,
                    "images": [{"preset": "day", "shot": "full", "view": "Lit", "file": "day_full.png"}],
                }
                with open(os.path.join(folder, "manifest.json"), "w", encoding="utf-8") as handle:
                    json.dump(manifest, handle)
            out = os.path.join(temporary_directory, "page")
            subprocess.run(
                [
                    sys.executable,
                    "-B",
                    os.path.join(SCRIPTS_DIRECTORY, "lookdev_compare.py"),
                    "--before",
                    os.path.join(temporary_directory, "before"),
                    "--after",
                    os.path.join(temporary_directory, "after"),
                    "--out",
                    out,
                ],
                check=True,
                capture_output=True,
            )
            with open(os.path.join(out, "index.html"), encoding="utf-8") as handle:
                page = handle.read()
            self.assertIn("<title>before vs after</title>", page)
            self.assertNotIn("__DATA__", page)
            self.assertTrue(os.path.isfile(os.path.join(out, "before", "day_full.png")))
            self.assertTrue(os.path.isfile(os.path.join(out, "after", "day_full.png")))


if __name__ == "__main__":
    unittest.main()
