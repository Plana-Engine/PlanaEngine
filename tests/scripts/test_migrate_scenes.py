#!/usr/bin/env python3
"""Test for scripts/content/migrate_scenes.py: old keys are renamed or removed once,
with a backup, current scenes stay untouched, and a scene on an older SchemaVersion is refused."""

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
        renames = {"Animator": {"OldSpeed": "PlaybackSpeed", "Gone": None}}
        with tempfile.TemporaryDirectory() as directory:
            scene = Path(directory) / "old.scene.json"
            scene.write_text(json.dumps(old), encoding="utf-8")
            backups = Path(directory) / "backups"
            with mock.patch.object(migrate_scenes, "RENAMED_FIELDS", renames):
                self.assertTrue(migrate_scenes.migrate(scene, backups))
                self.assertFalse(migrate_scenes.migrate(scene, backups))
            animator = json.loads(scene.read_text(encoding="utf-8"))["Entities"][0]["Components"]["Animator"]
            self.assertEqual(animator, {"PlaybackSpeed": 2.0, "Playing": True})
            saved = list(backups.rglob("old.scene.json"))
            self.assertEqual([json.loads(path.read_text(encoding="utf-8")) for path in saved], [old])

    def test_renames_components_and_the_fields_inside_their_lists(self):
        old = {
            "CharacterController": {"CrouchCapsuleHalfHeightM": 0.3},
            "UiClip": {"play_count": 1},
            "Interactable": {"actions": [{"action": "take", "one_taker_per_tick": True}]},
        }
        with tempfile.TemporaryDirectory() as directory:
            scene = Path(directory) / "old.scene.json"
            scene.write_text(json.dumps({"Entities": [{"Components": old}]}), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(scene, Path(directory) / "backups"))
            migrated = json.loads(scene.read_text(encoding="utf-8"))
        expected = {
            "CharacterMovement": {"CrouchCylinderHalfHeightM": 0.3},
            "UiAnimation": {"ReplayTrigger": 1},
            "Interactable": {"Actions": [{"Action": "take"}]},
        }
        self.assertEqual(migrated["Entities"][0]["Components"], expected)

    def test_drops_removed_components(self):
        with tempfile.TemporaryDirectory() as directory:
            scene = Path(directory) / "old.scene.json"
            old = {"entities": [{"components": {"Animator": {}, "FootLock": {"enabled": False}, "CrouchPose": {}}}]}
            scene.write_text(json.dumps(old), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(scene, Path(directory) / "backups"))
            migrated = json.loads(scene.read_text(encoding="utf-8"))
        self.assertEqual(migrated["Entities"][0]["Components"], {"Animator": {}})

    def test_groups_the_clips_of_a_motion_matching_graph_by_situation(self):
        old = {
            "Clips": ["a/anim_walk", "a/anim_turn", "a/anim_strafe"],
            "TurnClips": ["a/anim_turn"],
            "TurnClipMinDeg": 90,
            "AimClips": ["a/anim_strafe"],
            "ClipCosts": {"a/anim_turn": 2, "a/anim_walk": 0},
        }
        with tempfile.TemporaryDirectory() as directory:
            graph = Path(directory) / "old.animgraph.json"
            graph.write_text(json.dumps({"MotionMatching": old}), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(graph, Path(directory) / "backups"))
            self.assertFalse(migrate_scenes.migrate(graph, Path(directory) / "backups"))
            migrated = json.loads(graph.read_text(encoding="utf-8"))["MotionMatching"]
        turns = ["Start", "Turn", "TurnBack"]
        clips = {
            "a/anim_walk": {},
            "a/anim_turn": {"Situations": turns, "AimSituations": turns, "Cost": 2},
            "a/anim_strafe": {"AimSituations": ["Stand", "Start", "Go", "Turn", "TurnBack", "Stop"]},
        }
        self.assertEqual(migrated, {"Clips": clips})

    def test_a_mirrored_clip_of_motion_matching_is_listed_once(self):
        def migrated(clips):
            graph = {"MotionMatching": {"Clips": clips}}
            migrate_scenes.list_mirrored_clips_once(graph)
            return graph["MotionMatching"]["Clips"]

        turn = {"Situations": ["Turn"], "Cost": 2}
        once = {"a/anim_turn": turn, "a/anim_idle": {"Mirrored": False}}
        self.assertEqual(migrated({"a/anim_turn": turn, "a/anim_turnMirror": dict(turn), "a/anim_idle": {}}), once)
        self.assertEqual(migrated({"a/anim_turn": turn}), {"a/anim_turn": turn})
        with self.assertRaisesRegex(ValueError, "a/anim_turn and its mirror differ"):
            migrated({"a/anim_turn": turn, "a/anim_turnMirror": {}})

    def test_a_cylinder_collider_becomes_a_capsule_a_hull_or_a_box(self):
        mesh = {"MeshAssetPath": "game://models/barrel.glb/mesh_0"}
        cylinder = {"Shape": "Cylinder", "RadiusM": 0.3, "CylinderHalfHeightM": 0.4, "Surface": "Wood"}
        long = {"Collider": cylinder | {"RadiusM": 0.1}, "Mesh": mesh}
        flat = {"Collider": cylinder | {"LocalOffsetM": [0, 0.4, 0]}, "Mesh": mesh}
        scene = {"Entities": [{"Components": part} for part in (long, flat, {"Collider": dict(cylinder)})]}
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "old.scene.json"
            path.write_text(json.dumps(scene), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(path, Path(directory) / "backups"))
            entities = json.loads(path.read_text(encoding="utf-8"))["Entities"]
        self.assertEqual(
            [entity["Components"]["Collider"] for entity in entities],
            [
                {"Shape": "Capsule", "RadiusM": 0.1, "CylinderHalfHeightM": 0.3, "Surface": "Wood"},
                {"Shape": "ConvexHull", "Surface": "Wood"} | mesh,
                {"HalfExtentsM": [0.3, 0.4, 0.3], "Surface": "Wood"},
            ],
        )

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
        self.assertEqual(
            migrated, {"Contexts": {"Default": {"Axes": {"steer": {"Sources": ["LeftStickX"], "MaxValue": 1.0}}}}}
        )

    def test_gives_the_numbers_of_toon_params_their_names(self):
        old = {"materials": [{"match": "Hair", "toon_params": [0.6, 1.0, 0.0]}, {"match": "Skin", "outline": True}]}
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "model.cook.json"
            path.write_text(json.dumps(old), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(path, Path(directory) / "backups"))
            self.assertFalse(migrate_scenes.migrate(path, Path(directory) / "backups"))
            migrated = json.loads(path.read_text(encoding="utf-8"))
        hair = {"Match": "Hair", "OutlineWidthScale": 0.6, "SpecularScale": 0.0}
        self.assertEqual(migrated, {"Materials": [hair, {"Match": "Skin", "Outline": True}]})

    def test_gives_meshes_their_names_and_leaves_what_has_none(self):
        meshes = [{"name": "Body"}, {"name": "left leg.001"}, {}, {"name": "Body"}]
        with tempfile.TemporaryDirectory() as directory:
            content = Path(directory) / "content"
            content.mkdir()
            (content / "hero.gltf").write_text(json.dumps({"meshes": meshes}), encoding="utf-8")
            scene = content / "level.scene.json"
            renamed = {
                "game://hero.gltf/mesh_0": "game://hero.gltf/mesh_Body",
                "game://hero.gltf/mesh_1": "game://hero.gltf/mesh_left_leg_001",
                "game://hero.gltf/mesh_2": "game://hero.gltf/mesh_2",
                "game://hero.gltf/mesh_3": "game://hero.gltf/mesh_Body_1",
                "game://hero.gltf/mesh_4": "game://hero.gltf/mesh_4",
                "game://other.glb/mesh_0": "game://other.glb/mesh_0",
            }
            scene.write_text(json.dumps({"Entities": [{"Paths": list(renamed)}]}), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(scene, Path(directory) / "backups"))
            self.assertFalse(migrate_scenes.migrate(scene, Path(directory) / "backups"))
            migrated = json.loads(scene.read_text(encoding="utf-8"))
        self.assertEqual(migrated["Entities"][0]["Paths"], list(renamed.values()))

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
                "engine://models/campfire/mesh_1": "engine://models/campfire/campfire.gltf/mesh_wood",
                "engine://primitives/box": "engine://primitives/box",
                "game://ui/unknown": "game://ui/unknown",
            }
            scene.write_text(json.dumps({"Entities": [{"paths": list(renamed)}]}), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(scene, Path(directory) / "backups"))
            self.assertFalse(migrate_scenes.migrate(scene, Path(directory) / "backups"))
            migrated = json.loads(scene.read_text(encoding="utf-8"))
        self.assertEqual(migrated["Entities"][0]["Paths"], list(renamed.values()))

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

    def test_names_keys_like_the_fields_and_keeps_chosen_names(self):
        old = {
            "schema_version": 5,
            "entities": [
                {
                    "name": "hud",
                    "components": {
                        "Node": {"margin_left": "4px"},
                        "Text": {"key": "hud.ammo", "args": {"count": "3"}},
                        "UiBind": {"fields": [{"from": "Hud.ammo_count", "to": "Text.args.count"}]},
                    },
                }
            ],
        }
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "hud.ui.json"
            path.write_text(json.dumps(old), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(path, Path(directory) / "backups"))
            self.assertFalse(migrate_scenes.migrate(path, Path(directory) / "backups"))
            entity = json.loads(path.read_text(encoding="utf-8"))["Entities"][0]
        self.assertEqual(entity["Name"], "hud")
        self.assertEqual(
            entity["Components"],
            {
                "Node": {"Margin.Left": "4px"},
                "Text": {"Key": "hud.ammo", "Args": {"count": "3"}},
                "UiBind": {"Fields": [{"From": "Hud.AmmoCount", "To": "Text.Args.count"}]},
            },
        )

    def test_refuses_old_schema_versions(self):
        crate = {"Components": {"Transform": {}}}
        migrate_scenes.check_schema_version({"Entities": [crate]})
        migrate_scenes.check_schema_version({"SchemaVersion": 5, "Entities": [crate]})
        for version in (1, 4, "5"):
            with self.assertRaises(ValueError):
                migrate_scenes.check_schema_version({"SchemaVersion": version, "Entities": [crate]})


if __name__ == "__main__":
    unittest.main()
