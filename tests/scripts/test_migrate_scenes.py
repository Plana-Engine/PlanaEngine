#!/usr/bin/env python3
"""Test for scripts/content/migrate_scenes.py (CTest `plana_migrate_scenes_test`): old keys are renamed or removed once,
with a backup, current scenes stay untouched, and a scene on an older schema_version is refused."""

import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts", "content"))
import migrate_scenes  # noqa: E402


class MigrateScenesTest(unittest.TestCase):
    def test_renames_old_keys_once_and_keeps_a_backup(self):
        old = {"entities": [{"components": {"Animator": {"old_speed": 2.0, "gone": 1, "playing": True}}}]}
        renames = {"Animator": {"old_speed": "playback_speed", "gone": None}}
        with tempfile.TemporaryDirectory() as directory:
            scene = Path(directory) / "old.scene.json"
            scene.write_text(json.dumps(old), encoding="utf-8")
            backups = Path(directory) / "backups"
            with mock.patch.object(migrate_scenes, "RENAMED_FIELDS", renames):
                self.assertTrue(migrate_scenes.migrate(scene, backups))
                self.assertFalse(migrate_scenes.migrate(scene, backups))
            animator = json.loads(scene.read_text(encoding="utf-8"))["entities"][0]["components"]["Animator"]
            self.assertEqual(animator, {"playback_speed": 2.0, "playing": True})
            saved = list(backups.rglob("old.scene.json"))
            self.assertEqual([json.loads(path.read_text(encoding="utf-8")) for path in saved], [old])

    def test_drops_removed_components(self):
        with tempfile.TemporaryDirectory() as directory:
            scene = Path(directory) / "old.scene.json"
            old = {"entities": [{"components": {"Animator": {}, "FootLock": {"enabled": False}, "CrouchPose": {}}}]}
            scene.write_text(json.dumps(old), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(scene, Path(directory) / "backups"))
            migrated = json.loads(scene.read_text(encoding="utf-8"))
        self.assertEqual(migrated["entities"][0]["components"], {"Animator": {}})

    def test_turns_axis_switches_into_a_source_list(self):
        def bindings(axis: dict) -> dict:
            return {"contexts": {"Default": {"axes": {"steer": axis}}}}

        old = bindings({"use_left_stick_x": True, "use_right_trigger": False, "max_value": 1.0})
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "input_bindings.json"
            path.write_text(json.dumps({"active_context": "Default"} | old), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(path, Path(directory) / "backups"))
            self.assertFalse(migrate_scenes.migrate(path, Path(directory) / "backups"))
            migrated = json.loads(path.read_text(encoding="utf-8"))
        self.assertEqual(migrated, bindings({"sources": ["LeftStickX"], "max_value": 1.0}))

    def test_gives_the_numbers_of_toon_params_their_names(self):
        old = {"materials": [{"match": "Hair", "toon_params": [0.6, 1.0, 0.0]}, {"match": "Skin", "outline": True}]}
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "model.cook.json"
            path.write_text(json.dumps(old), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(path, Path(directory) / "backups"))
            self.assertFalse(migrate_scenes.migrate(path, Path(directory) / "backups"))
            migrated = json.loads(path.read_text(encoding="utf-8"))
        hair = {"match": "Hair", "outline_width_scale": 0.6, "specular_scale": 0.0}
        self.assertEqual(migrated, {"materials": [hair, {"match": "Skin", "outline": True}]})

    def test_gives_cooked_asset_paths_their_file_extension(self):
        with tempfile.TemporaryDirectory() as directory:
            content = Path(directory) / "content"
            files = (
                "ui/hero.png",
                "ui/hero/hair.png",
                "models/hero.glb",
                "materials/gold.material.json",
                "water/a.water.json",
            )
            for file in files:
                (content / file).parent.mkdir(parents=True, exist_ok=True)
                (content / file).touch()
            scene = content / "scenes" / "old.scene.json"
            scene.parent.mkdir()
            renamed = {
                "game://ui/hero": "game://ui/hero.png",
                "game://ui/hero/hair": "game://ui/hero/hair.png",
                "game://models/hero": "game://models/hero.glb",
                "game://models/hero/mesh_0": "game://models/hero.glb/mesh_0",
                "game://materials/gold": "game://materials/gold.material.json",
                "game://water/a/surface": "game://water/a.water.json/surface",
                "engine://decals/painted_arrow": "engine://decals/painted_arrow.png",
                "engine://models/campfire/mesh_1": "engine://models/campfire/campfire.gltf/mesh_1",
                "engine://primitives/box": "engine://primitives/box",
                "game://ui/unknown": "game://ui/unknown",
            }
            scene.write_text(json.dumps({"entities": [{"paths": list(renamed)}]}), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(scene, Path(directory) / "backups"))
            self.assertFalse(migrate_scenes.migrate(scene, Path(directory) / "backups"))
            migrated = json.loads(scene.read_text(encoding="utf-8"))
        self.assertEqual(migrated["entities"][0]["paths"], list(renamed.values()))

    def test_names_a_cook_sidecar_after_its_whole_file(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            for file in ("hero.glb", "hero.cook.json", "noise.png", "noise.png.cook.json", "gone.cook.json"):
                (folder / file).touch()
            renamed = migrate_scenes.name_sidecar_after_its_file(folder / "hero.cook.json")
            self.assertEqual(renamed, folder / "hero.glb.cook.json")
            self.assertFalse((folder / "hero.cook.json").exists())
            self.assertIsNone(migrate_scenes.name_sidecar_after_its_file(folder / "hero.glb.cook.json"))
            self.assertIsNone(migrate_scenes.name_sidecar_after_its_file(folder / "noise.png.cook.json"))
            with self.assertRaises(ValueError):
                migrate_scenes.name_sidecar_after_its_file(folder / "gone.cook.json")
            (folder / "hero.cook.json").touch()
            (folder / "hero.png").touch()
            with self.assertRaises(ValueError):
                migrate_scenes.name_sidecar_after_its_file(folder / "hero.cook.json")

    def test_refuses_old_schema_versions(self):
        crate = {"components": {"Transform": {}}}
        migrate_scenes.check_schema_version({"entities": [crate]})
        migrate_scenes.check_schema_version({"schema_version": 5, "entities": [crate]})
        for version in (1, 4, "5"):
            with self.assertRaises(ValueError):
                migrate_scenes.check_schema_version({"schema_version": version, "entities": [crate]})


if __name__ == "__main__":
    unittest.main()
