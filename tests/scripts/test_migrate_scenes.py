#!/usr/bin/env python3
"""Test for scripts/migrate_scenes.py (CTest `plana_migrate_scenes_test`): old keys are renamed or removed once, with a
backup, current scenes stay untouched, and asset keys gain their content root (scenes and scene generators)."""

import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts"))
import migrate_scenes  # noqa: E402


class MigrateScenesTest(unittest.TestCase):
    def test_renames_old_keys_once_and_keeps_a_backup(self):
        old = {"entities": [{"components": {"Animator": {"anim_graph_profile": "x", "gone": 1, "looping": True}}}]}
        renames = {"Animator": {"anim_graph_profile": "animation_graph_profile", "gone": None}}
        with tempfile.TemporaryDirectory() as directory:
            scene = Path(directory) / "old.scene.json"
            scene.write_text(json.dumps(old), encoding="utf-8")
            backups = Path(directory) / "backups"
            with mock.patch.object(migrate_scenes, "RENAMED_FIELDS", renames):
                self.assertTrue(migrate_scenes.migrate(scene, backups))
                self.assertFalse(migrate_scenes.migrate(scene, backups))
            animator = json.loads(scene.read_text(encoding="utf-8"))["entities"][0]["components"]["Animator"]
            self.assertEqual(animator, {"animation_graph_profile": "x", "looping": True})
            saved = list(backups.rglob("old.scene.json"))
            self.assertEqual([json.loads(path.read_text(encoding="utf-8")) for path in saved], [old])

    def test_converts_the_removed_locomotion_blend_mode(self):
        scene = {"entities": [{"components": {"Animator": {"mode": "LocomotionBlend", "idle_clip_path": "x"}}}]}
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual(scene["entities"][0]["components"]["Animator"], {"mode": "AnimationGraph"})

    def test_brings_old_schema_versions_to_the_current_one(self):
        crate = {"components": {"Transform": {}}}
        for version in (None, 1, 2):
            scene = {"entities": [crate]} if version is None else {"schema_version": version, "entities": [crate]}
            migrate_scenes.set_current_schema_version(scene)
            self.assertEqual(scene["schema_version"], migrate_scenes.CURRENT_SCHEMA_VERSION)
        with self.assertRaises(ValueError):
            migrate_scenes.set_current_schema_version(
                {"schema_version": 1, "entities": [{"components": {"Camera": {}}}]}
            )
        with self.assertRaises(ValueError):
            migrate_scenes.set_current_schema_version(
                {"schema_version": 2, "entities": [{"components": {"PointLight": {"intensity": 1.0}}}]}
            )

    def test_renames_renamed_engine_assets(self):
        timeline = {"clip_path": "engine://motions/m8_stage_camera", "audio_path": "engine://audio/m8_stage_tone.wav"}
        scene = {"entities": [{"components": {"Timeline": timeline}}]}
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual(
            scene["entities"][0]["components"]["Timeline"],
            {
                "clip_path": "engine://motions/stage_timeline_camera",
                "audio_path": "engine://audio/stage_timeline_tone.wav",
            },
        )

    def test_gives_asset_keys_their_content_root(self):
        mesh = {
            "mesh_asset_path": "wuwa_chisa",
            "skeleton_asset_path": "wuwa_chisa/skeleton",
            "avatar_asset_path": "engine://models/wuwa_chisa/avatar",
            "material_override_path": "",
        }
        timeline = {"clip_path": "motions/zamza_dance", "audio_path": "music/zamza"}
        scene = {"entities": [{"components": {"SkeletalMesh": mesh, "Timeline": timeline}}]}
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual(
            scene["entities"][0]["components"],
            {
                "SkeletalMesh": {
                    "mesh_asset_path": "engine://models/wuwa_chisa",
                    "skeleton_asset_path": "engine://models/wuwa_chisa/skeleton",
                    "avatar_asset_path": "engine://models/wuwa_chisa/avatar",
                    "material_override_path": "",
                },
                "Timeline": {"clip_path": "engine://motions/zamza_dance", "audio_path": "engine://music/zamza"},
            },
        )

    def test_rewrites_asset_literals_in_a_scene_generator(self):
        source = (
            'MESH = {\r\n    "mesh_asset_path": "wuwa_chisa",\r\n    "clip_path": \'motions/zamza_dance\',\r\n}\r\n'
        )
        with tempfile.TemporaryDirectory() as directory:
            generator = Path(directory) / "build_scenes.py"
            generator.write_bytes(source.encode("utf-8"))
            backups = Path(directory) / "backups"
            self.assertTrue(migrate_scenes.migrate_generator(generator, backups))
            self.assertFalse(migrate_scenes.migrate_generator(generator, backups))
            self.assertEqual(
                generator.read_bytes().decode("utf-8"),
                'MESH = {\r\n    "mesh_asset_path": "engine://models/wuwa_chisa",\r\n'
                "    \"clip_path\": 'engine://motions/zamza_dance',\r\n}\r\n",
            )


if __name__ == "__main__":
    unittest.main()
