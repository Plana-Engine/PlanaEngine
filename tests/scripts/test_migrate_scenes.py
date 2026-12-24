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

    def test_refuses_old_schema_versions(self):
        crate = {"components": {"Transform": {}}}
        migrate_scenes.check_schema_version({"entities": [crate]})
        migrate_scenes.check_schema_version({"schema_version": 5, "entities": [crate]})
        for version in (1, 4, "5"):
            with self.assertRaises(ValueError):
                migrate_scenes.check_schema_version({"schema_version": version, "entities": [crate]})

    def test_moves_rigid_body_layer_to_collider_layer(self):
        scene = {
            "schema_version": 5,
            "entities": [
                {
                    "name": "Prop",
                    "components": {
                        "Collider": {"shape": "Box"},
                        "RigidBody": {"layer": "DynamicProp", "mass_kg": 10.0},
                    },
                },
                {
                    "name": "WeakPoint",
                    "components": {
                        "Collider": {"shape": "Sphere"},
                        "RigidBody": {"layer": "Hitbox", "motion_kind": "Kinematic"},
                    },
                },
            ],
        }
        migrate_scenes.migrate_collider_layers(scene)
        self.assertEqual(
            scene["entities"][0]["components"],
            {"Collider": {"shape": "Box"}, "RigidBody": {"mass_kg": 10.0}},
        )
        self.assertEqual(
            scene["entities"][1]["components"],
            {
                "Collider": {"shape": "Sphere", "layer": "hitbox"},
                "RigidBody": {"motion_kind": "Kinematic"},
            },
        )

    def test_interactable_prompt_becomes_an_action_entry(self):
        old = {
            "schema_version": 5,
            "entities": [{"name": "Door", "components": {"Interactable": {"max_distance_m": 2.5, "prompt": "p.door"}}}],
        }
        with tempfile.TemporaryDirectory() as directory:
            scene = Path(directory) / "door.prefab.json"
            scene.write_text(json.dumps(old), encoding="utf-8")
            backups = Path(directory) / "backups"
            self.assertTrue(migrate_scenes.migrate(scene, backups))
            self.assertFalse(migrate_scenes.migrate(scene, backups))
            interactable = json.loads(scene.read_text(encoding="utf-8"))["entities"][0]["components"]["Interactable"]
            self.assertEqual(
                interactable,
                {"max_distance_m": 2.5, "actions": [{"action": "interact", "prompt": "p.door"}]},
            )

    def test_timeline_becomes_a_sequence_player_and_file(self):
        timeline = {
            "audio_offset_sec": -0.5,
            "audio_path": "engine://music/zamza_music",
            "camera": "00000000-0000-4000-8000-000000520001",
            "camera_clip_path": "engine://motions/zamza_camera",
            "clip_path": "engine://motions/zamza_dance",
            "light": "00000000-0000-0000-0000-000000000000",
            "performer": "00000000-0000-4000-8000-000000520010",
            "playing": True,
        }
        scene = {"entities": [{"components": {"Tag": {"tag": "Timeline"}, "Timeline": timeline}}]}
        with tempfile.TemporaryDirectory() as directory:
            scene_path = Path(directory) / "content" / "local" / "scenes" / "stage1" / "night.scene.json"
            files = migrate_scenes.timeline_sequences(scene, scene_path)
            sequence_path = Path(directory).resolve() / "content" / "local" / "sequences" / "night.sequence.json"
            self.assertEqual(list(files), [sequence_path])
        self.assertEqual(
            files[sequence_path],
            {
                "schema_version": 1,
                "hold_at_end": True,
                "tracks": [
                    {"name": "Performer", "type": "Animation", "clip": "engine://motions/zamza_dance"},
                    {"name": "Camera", "type": "Camera", "clip": "engine://motions/zamza_camera"},
                    {"type": "Audio", "sound": "engine://music/zamza_music", "offset_sec": -0.5},
                ],
            },
        )
        self.assertEqual(
            scene["entities"][0]["components"],
            {
                "Tag": {"tag": "Timeline"},
                "SequencePlayer": {
                    "sequence": "engine://local/sequences/night.sequence.json",
                    "bindings": {
                        "Performer": "00000000-0000-4000-8000-000000520010",
                        "Camera": "00000000-0000-4000-8000-000000520001",
                    },
                    "play_on_start": True,
                },
            },
        )


if __name__ == "__main__":
    unittest.main()
