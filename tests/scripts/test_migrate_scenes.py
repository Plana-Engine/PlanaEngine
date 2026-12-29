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
        old = {"Entities": [{"Components": {"Animator": {"OldSpeed": 2.0, "Gone": 1, "Playing": True}}}]}
        renames = {"Animator": {"OldSpeed": "PlaybackSpeed", "Gone": None}}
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

    def test_renames_components_and_the_fields_inside_their_lists(self):
        old = {
            "CharacterController": {"CrouchCapsuleHalfHeightM": 0.3},
            "UiClip": {"PlayCount": 1},
            "Interactable": {"Actions": [{"Action": "take", "OneTakerPerTick": True}]},
        }
        with tempfile.TemporaryDirectory() as directory:
            scene = Path(directory) / "old.scene.json"
            scene.write_text(json.dumps({"Entities": [{"Components": old}]}), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(scene, Path(directory) / "backups"))
            migrated = json.loads(scene.read_text(encoding="utf-8"))
        expected = {
            "CharacterMovement": {"crouch_cylinder_half_height_m": 0.3},
            "UiAnimation": {"replay_trigger": 1},
            "Interactable": {"actions": [{"action": "take"}]},
        }
        self.assertEqual(migrated["entities"][0]["components"], expected)

    def test_drops_removed_components(self):
        with tempfile.TemporaryDirectory() as directory:
            scene = Path(directory) / "old.scene.json"
            old = {"Entities": [{"Components": {"Animator": {}, "FootLock": {"Enabled": False}, "CrouchPose": {}}}]}
            scene.write_text(json.dumps(old), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(scene, Path(directory) / "backups"))
            migrated = json.loads(scene.read_text(encoding="utf-8"))
        self.assertEqual(migrated["entities"][0]["components"], {"Animator": {}})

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
            migrated = json.loads(graph.read_text(encoding="utf-8"))["motion_matching"]
        turns = ["Start", "Turn", "TurnBack"]
        clips = {
            "a/anim_walk": {},
            "a/anim_turn": {"situations": turns, "aim_situations": turns, "cost": 2},
            "a/anim_strafe": {"aim_situations": ["Stand", "Start", "Go", "Turn", "TurnBack", "Stop"]},
        }
        self.assertEqual(migrated, {"clips": clips})

    def test_a_mirrored_clip_of_motion_matching_is_listed_once(self):
        def migrated(clips):
            graph = {"motion_matching": {"clips": clips}}
            migrate_scenes.list_mirrored_clips_once(graph)
            return graph["motion_matching"]["clips"]

        turn = {"situations": ["Turn"], "cost": 2}
        once = {"a/anim_turn": turn, "a/anim_idle": {"mirrored": False}}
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
            entities = json.loads(path.read_text(encoding="utf-8"))["entities"]
        self.assertEqual(
            [entity["components"]["Collider"] for entity in entities],
            [
                {"shape": "Capsule", "radius_m": 0.1, "cylinder_half_height_m": 0.3, "surface": "Wood"},
                {"shape": "ConvexHull", "surface": "Wood", "mesh_asset_path": mesh["MeshAssetPath"]},
                {"half_extents_m": [0.3, 0.4, 0.3], "surface": "Wood"},
            ],
        )

    def test_moves_root_motion_to_the_component_that_names_the_clip(self):
        def scene(is_enabled: bool) -> dict:
            parts = {"Animator": {"EnableRootMotion": is_enabled}, "AnimationClipPlayer": {"Looping": False}}
            return {"Entities": [{"Components": parts}]}

        for is_enabled, player in (
            (False, {"looping": False}),
            (True, {"looping": False, "extract_root_motion": True}),
        ):
            with tempfile.TemporaryDirectory() as directory:
                path = Path(directory) / "old.scene.json"
                path.write_text(json.dumps(scene(is_enabled)), encoding="utf-8")
                self.assertTrue(migrate_scenes.migrate(path, Path(directory) / "backups"))
                migrated = json.loads(path.read_text(encoding="utf-8"))
            self.assertEqual(migrated["entities"][0]["components"], {"Animator": {}, "AnimationClipPlayer": player})

    def test_gives_the_numbers_of_toon_params_their_names(self):
        old = {"Materials": [{"Match": "Hair", "ToonParams": [0.6, 1.0, 0.0]}, {"Match": "Skin", "Outline": True}]}
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "model.cook.json"
            path.write_text(json.dumps(old), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(path, Path(directory) / "backups"))
            self.assertFalse(migrate_scenes.migrate(path, Path(directory) / "backups"))
            migrated = json.loads(path.read_text(encoding="utf-8"))
        hair = {"match": "Hair", "outline_width_scale": 0.6, "specular_scale": 0.0}
        self.assertEqual(migrated, {"materials": [hair, {"match": "Skin", "outline": True}]})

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
        self.assertEqual(migrated["entities"][0]["paths"], list(renamed.values()))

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

    def test_names_keys_like_the_fields_and_keeps_chosen_names(self):
        old = {
            "SchemaVersion": 5,
            "Entities": [
                {
                    "Name": "Hud",
                    "Components": {
                        "Node": {"Margin.Left": "4px"},
                        "Text": {"Key": "hud.ammo", "Args": {"Count": "3"}},
                        "UiBind": {"Fields": [{"From": "Hud.AmmoCount", "To": "Text.Args.Count"}]},
                    },
                }
            ],
            "States": {"Jumping": {"PlaybackScale": 1.0}},
            "Check": {"Path": "/Entities/0/Components/Door/IsOpen"},
        }
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "hud.ui.json"
            path.write_text(json.dumps(old), encoding="utf-8")
            self.assertTrue(migrate_scenes.migrate(path, Path(directory) / "backups"))
            self.assertFalse(migrate_scenes.migrate(path, Path(directory) / "backups"))
            migrated = json.loads(path.read_text(encoding="utf-8"))
        expected = {
            "schema_version": 5,
            "entities": [
                {
                    "name": "Hud",
                    "components": {
                        "Node": {"margin.left": "4px"},
                        "Text": {"key": "hud.ammo", "args": {"Count": "3"}},
                        "UiBind": {"fields": [{"from": "Hud.ammo_count", "to": "Text.args.Count"}]},
                    },
                }
            ],
            "states": {"Jumping": {"playback_scale": 1.0}},
            "check": {"path": "/entities/0/components/Door/is_open"},
        }
        self.assertEqual(migrated, expected)

    def test_refuses_old_schema_versions(self):
        crate = {"Components": {"Transform": {}}}
        migrate_scenes.check_schema_version({"Entities": [crate]})
        migrate_scenes.check_schema_version({"SchemaVersion": 5, "Entities": [crate]})
        for version in (1, 4, "5"):
            with self.assertRaises(ValueError):
                migrate_scenes.check_schema_version({"SchemaVersion": version, "Entities": [crate]})


if __name__ == "__main__":
    unittest.main()
