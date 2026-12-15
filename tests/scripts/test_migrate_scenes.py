#!/usr/bin/env python3
"""Test for scripts/migrate_scenes.py (CTest `plana_migrate_scenes_test`): old keys are renamed or removed once, with a
backup, current scenes stay untouched, asset keys gain their content root (scenes and scene generators), parented
transforms become relative to the parent (schema_version 4), the world turns to face -Z (schema_version 5), the
camera lens moves to its own components, and an Animator's mode becomes its player component."""

import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts"))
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

    def test_converts_the_removed_locomotion_blend_mode(self):
        scene = {"entities": [{"components": {"Animator": {"mode": "LocomotionBlend", "idle_clip_path": "x"}}}]}
        for step in migrate_scenes.STEPS:
            step(scene)
        blend_space = "engine://animation_graphs/humanoid_blend_space.animgraph.json"
        self.assertEqual(
            scene["entities"][0]["components"],
            {"AnimationGraphPlayer": {"graph": blend_space}, "Animator": {}},
        )

    def test_camera_rigs_drop_their_tuning_profile(self):
        rigs = {"FirstPersonCamera": {"tuning_profile": "first_person"}, "ThirdPersonCamera": {"tuning_profile": "x"}}
        scene = {"entities": [{"components": rigs}]}
        migrate_scenes.rename_fields(scene)
        self.assertEqual(scene["entities"][0]["components"], {"FirstPersonCamera": {}, "ThirdPersonCamera": {}})

    def test_post_process_profiles_become_camera_components(self):
        environment = {"components": {"Environment": {"post_process_profile": "outdoor_day"}}}
        camera = {"components": {"Camera": {"is_active": True}}}
        scene = {"entities": [environment, camera]}
        migrate_scenes.post_process_component(scene)
        self.assertEqual(environment["components"]["Environment"], {})
        self.assertEqual(camera["components"]["PostProcess"], {"exposure_compensation_ev": 1.0})

        plain_camera = {"components": {"Camera": {}}}
        migrate_scenes.post_process_component(
            {"entities": [{"components": {"Environment": {"post_process_profile": "default"}}}, plain_camera]}
        )
        self.assertNotIn("PostProcess", plain_camera["components"])
        for refused in (
            {"entities": [{"components": {"Environment": {"post_process_profile": "nope"}}}, plain_camera]},
            {"entities": [{"components": {"Environment": {"post_process_profile": "stage_show"}}}]},
        ):
            with self.assertRaises(ValueError):
                migrate_scenes.post_process_component(refused)

    def test_fog_profiles_become_the_fog_component(self):
        hazy = {"components": {"Environment": {"fog_profile": "stage_show", "sky_luminance_nits": 3.0}}}
        clear = {"components": {"Environment": {"fog_profile": "default"}}}
        scene = {"entities": [hazy, clear]}
        migrate_scenes.fog_component(scene)
        self.assertEqual(hazy["components"]["Environment"], {"sky_luminance_nits": 3.0})
        self.assertEqual(hazy["components"]["Fog"], migrate_scenes.OLD_FOG_PROFILES["stage_show"])
        self.assertEqual(clear["components"], {"Environment": {}})
        with self.assertRaises(ValueError):
            migrate_scenes.fog_component({"entities": [{"components": {"Environment": {"fog_profile": "nope"}}}]})

    def test_toon_profiles_become_the_toon_component(self):
        closeup = {"components": {"Environment": {"toon_profile": "closeup", "sky_luminance_nits": 3.0}}}
        plain = {"components": {"Environment": {"toon_profile": "default"}}}
        scene = {"entities": [closeup, plain]}
        migrate_scenes.toon_component(scene)
        self.assertEqual(closeup["components"]["Environment"], {"sky_luminance_nits": 3.0})
        self.assertEqual(closeup["components"]["Toon"], migrate_scenes.OLD_TOON_PROFILES["closeup"])
        self.assertEqual(plain["components"], {"Environment": {}})
        with self.assertRaises(ValueError):
            migrate_scenes.toon_component({"entities": [{"components": {"Environment": {"toon_profile": "nope"}}}]})

    def test_ragdolls_drop_their_tuning_profile(self):
        scene = {"entities": [{"components": {"Ragdoll": {"enabled": True, "tuning_profile": "default"}}}]}
        migrate_scenes.rename_fields(scene)
        self.assertEqual(scene["entities"][0]["components"], {"Ragdoll": {"enabled": True}})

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

    def test_game_header_holds_the_game_folder_name(self):
        scene = {"required_game_module": "ThirdPersonSample", "entities": []}
        migrate_scenes.game_name_in_header(scene)
        self.assertEqual(scene["required_game_module"], "third_person_sample")
        migrate_scenes.game_name_in_header(scene)
        self.assertEqual(scene["required_game_module"], "third_person_sample")

    def test_splits_the_camera_lens_like_bevy(self):
        camera = {
            "exposure_ev100": 5.0,
            "fov_y_degrees": 40.0,
            "free_fly": True,
            "near_plane": 0.05,
            "primary": False,
            "focus_mode": "TrackTarget",
            "focus_smoothing_speed": 4.0,
            "current_focus_distance_m": 1.5,
        }
        scene = {"entities": [{"components": {"Camera": camera}}, {"components": {"Camera": {}}}]}
        migrate_scenes.split_camera_lens(scene)
        self.assertEqual(
            scene["entities"][0]["components"],
            {
                "Camera": {"is_active": False},
                "Projection": {"fov_y_deg": 40.0, "near_plane_m": 0.05},
                "Exposure": {"ev100": 5.0},
                "DepthOfField": {"focus_mode": "TrackTarget", "focus_smoothing_per_sec": 4.0},
                "FreeFlyCamera": {},
            },
        )
        self.assertEqual(scene["entities"][1]["components"], {"Camera": {}, "Projection": {}})
        before = json.dumps(scene, sort_keys=True)
        migrate_scenes.split_camera_lens(scene)
        self.assertEqual(json.dumps(scene, sort_keys=True), before)

    def test_camera_rigs_keep_only_their_start_look(self):
        scene = {
            "entities": [
                {"components": {"ThirdPersonCamera": {"orbit_yaw_deg": 30.0, "orbit_pitch_deg": 10.0}}},
                {"components": {"FirstPersonCamera": {"yaw_deg": -5.0, "pitch_deg": 2.0}}},
            ]
        }
        migrate_scenes.camera_rig_start_look(scene)
        third, first = (entity["components"] for entity in scene["entities"])
        self.assertEqual(third["ThirdPersonCamera"], {"start_yaw_deg": 30.0, "start_pitch_deg": 10.0})
        self.assertEqual(first["FirstPersonCamera"], {"start_yaw_deg": -5.0, "start_pitch_deg": 2.0})

    def test_drops_the_removed_vehicle_components(self):
        car = {
            "RigidBody": {"layer": "VehicleChassis", "mass_kg": 1420.0},
            "Vehicle": {"throttle_input": 0.0},
            "VehicleWheelVisual": {"vehicle": "00000000-0000-4000-8000-000000000001"},
        }
        scene = {"entities": [{"components": car}]}
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual(scene["entities"][0]["components"], {"RigidBody": {"layer": "DynamicProp", "mass_kg": 1420.0}})

    def test_drops_the_removed_engine_components(self):
        scene = {
            "entities": [
                {
                    "components": {
                        "DebugWireBox": {},
                        "KinematicMotion": {},
                        "TransformInterpolation": {"enabled": False},
                        "Mesh": {"mesh_asset_path": "engine://models/m"},
                    }
                }
            ]
        }
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual(scene["entities"][0]["components"], {"Mesh": {"mesh_asset_path": "engine://models/m"}})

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

    def test_gives_asset_keys_their_content_root(self):
        mesh = {
            "mesh_asset_path": "wuwa_chisa",
            "skeleton_asset_path": "wuwa_chisa/skeleton",
            "avatar_asset_path": "engine://models/wuwa_chisa/avatar",
            "material_override_path": "",
        }
        timeline = {"clip_path": "motions/zamza_dance", "audio_path": "music/zamza"}
        scene = {"entities": [{"components": {"SkeletalMesh": mesh, "Timeline": timeline}}]}
        migrate_scenes.prefix_asset_keys(scene)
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
            generator = Path(directory) / "generate_scenes.py"
            generator.write_bytes(source.encode("utf-8"))
            backups = Path(directory) / "backups"
            self.assertTrue(migrate_scenes.migrate_generator(generator, backups))
            self.assertFalse(migrate_scenes.migrate_generator(generator, backups))
            self.assertEqual(
                generator.read_bytes().decode("utf-8"),
                'MESH = {\r\n    "mesh_asset_path": "engine://models/wuwa_chisa",\r\n'
                "    \"clip_path\": 'engine://motions/zamza_dance',\r\n}\r\n",
            )

    def test_makes_child_transforms_relative_to_the_parent(self):
        zero = "00000000-0000-0000-0000-000000000000"
        parent = "00000000-0000-4000-8000-000000000001"
        root_transform = {
            "local_offset": [0.0, 0.0, 0.0],
            "local_rotation": [1.0, 0.0, 0.0, 0.0],
            "parent_uuid": zero,
            "position": [10.0, 0.0, 0.0],
            "rotation": [0.7071068, 0.0, 0.7071068, 0.0],
            "scale": [2.0, 4.0, 1.0],
        }
        child_transform = {
            "local_offset": [0.0, 1.0, 0.5],
            "local_rotation": [0.9659258, 0.2588190, 0.0, 0.0],
            "parent_uuid": parent,
            "position": [10.5, 4.0, 0.0],
            "rotation": [0.683, 0.183, 0.683, -0.183],
            "scale": [1.0, 2.0, 3.0],
        }
        scene = {
            "schema_version": 3,
            "entities": [
                {"uuid": parent, "components": {"Transform": root_transform}},
                {"uuid": "00000000-0000-4000-8000-000000000002", "components": {"Transform": child_transform}},
            ],
        }
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual(scene["schema_version"], migrate_scenes.CURRENT_SCHEMA_VERSION)
        root, child = (entity["components"]["Transform"] for entity in scene["entities"])
        self.assertEqual(
            root,
            {
                "position": [-10.0, 0.0, 0.0],
                "rotation": [0.0, 90.0, 0.0],
                "scale": [2.0, 4.0, 1.0],
            },
        )
        self.assertEqual(
            child,
            {
                "position": [0.0, 1.0, -0.5],
                "rotation": [-30.0, 0.0, 0.0],
                "scale": [0.5, 0.5, 3.0],
            },
        )
        self.assertNotIn("ChildOf", scene["entities"][0]["components"])
        self.assertEqual(scene["entities"][1]["components"]["ChildOf"], {"parent": parent})
        before = json.dumps(scene, sort_keys=True)
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual(json.dumps(scene, sort_keys=True), before)

    def test_turns_v4_scenes_to_face_negative_z(self):
        scene = {
            "schema_version": 4,
            "entities": [
                {"components": {"Transform": {"position": [0.0, 1.5, 3.0], "rotation": [0.0, 0.0, 1.0, 0.0]}}},
                {"components": {"CameraRig": {"eye_offset": [0.1, 1.6, 0.2], "start_yaw_deg": 30.0}}},
                {"components": {"DirectionalLight": {"direction": [0.5, 0.7, 0.5], "color": [1.0, 0.9, 0.8]}}},
                {"components": {"Collider": {"half_extents": [1.0, 2.0, 3.0], "local_rotation": [0.9, 0.1, 0.2, 0.3]}}},
            ],
        }
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual(scene["schema_version"], migrate_scenes.CURRENT_SCHEMA_VERSION)
        camera, rig, sun, collider = (entity["components"] for entity in scene["entities"])
        self.assertEqual(camera["Transform"], {"position": [0.0, 1.5, -3.0], "rotation": [0.0, 180.0, 0.0]})
        self.assertEqual(rig["CameraRig"], {"eye_offset": [-0.1, 1.6, -0.2], "start_yaw_deg": 30.0})
        self.assertEqual(sun["DirectionalLight"], {"direction": [-0.5, 0.7, -0.5], "color": [1.0, 0.9, 0.8]})
        self.assertEqual(
            collider["Collider"], {"half_extents": [1.0, 2.0, 3.0], "local_rotation": [-3.6211, 26.2948, -37.716]}
        )
        before = json.dumps(scene, sort_keys=True)
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual(json.dumps(scene, sort_keys=True), before)

    def test_moves_axis_locks_to_locked_axes(self):
        scene = {
            "schema_version": 5,
            "entities": [
                {"components": {"RigidBody": {"mass_kg": 2.0, "lock_rotation_x": True, "lock_rotation_z": False}}},
                {"components": {"RigidBody": {"lock_rotation_y": False}}},
            ],
        }
        for step in migrate_scenes.STEPS:
            step(scene)
        locked, free = (entity["components"] for entity in scene["entities"])
        self.assertEqual(locked["RigidBody"], {"mass_kg": 2.0})
        self.assertEqual(locked["LockedAxes"], {"lock_rotation_x": True})
        self.assertEqual(free, {"RigidBody": {}})
        before = json.dumps(scene, sort_keys=True)
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual(json.dumps(scene, sort_keys=True), before)

    def test_players_leave_the_scene_and_their_characters_stay(self):
        steered = "00000000-0000-4000-8000-000000000003"
        scene = {
            "schema_version": 5,
            "entities": [
                {"name": "Steered", "uuid": steered, "components": {"CharacterMoveInput": {}}},
                {"name": "Host", "components": {"Player": {"slot": 0, "controlled": steered}}},
                {"name": "Guest", "components": {"Player": {"slot": 1}}},
            ],
        }
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual([entity["name"] for entity in scene["entities"]], ["Steered"])
        self.assertEqual(scene["entities"][0]["components"], {"CharacterMoveInput": {}})
        before = json.dumps(scene, sort_keys=True)
        for step in migrate_scenes.STEPS:
            step(scene)
        self.assertEqual(json.dumps(scene, sort_keys=True), before)

    def test_character_profile_and_player_speeds_become_controller_fields(self):
        scene = {
            "entities": [
                {
                    "components": {
                        "CharacterController": {"enabled": True, "tuning_profile": "third_person"},
                        "PlayerCharacterControl": {"walk_speed_mps": 2.0},
                    }
                },
                {"components": {"CharacterController": {"tuning_profile": "default"}}},
                {"components": {"CharacterController": {"jump_takeoff_delay_sec": 0.2}}},
            ]
        }
        for _ in range(2):  # a second run changes nothing
            migrate_scenes.character_controller_fields(scene)
        self.assertEqual(
            [entity["components"] for entity in scene["entities"]],
            [
                {
                    "CharacterController": {
                        "enabled": True,
                        "ground_acceleration_mps2": 12.0,
                        "ground_deceleration_mps2": 13.0,
                        "jump_takeoff_delay_sec": 0.13,
                        "walk_speed_mps": 2.0,
                    }
                },
                {"CharacterController": {}},
                {"CharacterController": {"jump_takeoff_delay_sec": 0.2}},
            ],
        )
        unknown = {"entities": [{"components": {"CharacterController": {"tuning_profile": "no_such"}}}]}
        with self.assertRaises(ValueError):
            migrate_scenes.character_controller_fields(unknown)

    def test_free_fly_camera_is_on_while_present(self):
        scene = {
            "entities": [
                {"components": {"Camera": {}, "FreeFlyCamera": {"enabled": True}}},
                {"components": {"Camera": {}, "FreeFlyCamera": {"enabled": False}}},
            ]
        }
        migrate_scenes.free_fly_camera_presence(scene)
        self.assertEqual(scene["entities"][0]["components"], {"Camera": {}, "FreeFlyCamera": {}})
        self.assertEqual(scene["entities"][1]["components"], {"Camera": {}})

    def test_depth_of_field_is_on_while_present_and_keeps_each_scene_look(self):
        target = "00000000-0000-4000-8000-000000000001"

        def scene_with(profile, lens):
            return {
                "entities": [
                    {"components": {"Environment": {"post_process_profile": profile}}},
                    {"components": {"Camera": {}, "DepthOfField": lens}},
                ]
            }

        tracked = scene_with("stage_show", {"focus_mode": "TrackTarget", "focus_target": target})
        manual = scene_with("character_closeup", {"focus_mode": "Manual", "focus_target": target})
        unblurred = scene_with("character_showcase", {"focus_mode": "Manual"})
        for scene in (tracked, manual, unblurred):
            for _ in range(2):  # a second run changes nothing
                migrate_scenes.depth_of_field_presence(scene)
        self.assertEqual(tracked["entities"][1]["components"]["DepthOfField"], {"focus_target": target})
        self.assertEqual(
            manual["entities"][1]["components"]["DepthOfField"], {"focus_target": migrate_scenes.ZERO_UUID}
        )
        self.assertEqual(unblurred["entities"][1]["components"], {"Camera": {}})
        migrated = {"entities": [{"components": {"Environment": {}}}, {"components": {"DepthOfField": {}}}]}
        migrate_scenes.depth_of_field_presence(migrated)
        self.assertEqual(migrated["entities"][1]["components"], {"DepthOfField": {}})

    def test_animator_mode_becomes_its_player_component(self):
        clip = {"mode": "SingleClip", "clip_asset_path": "a", "looping": False, "animation_graph_profile": "default"}
        graph = {"mode": "AnimationGraph", "animation_graph_profile": "p", "override_clip_path": "o", "looping": True}
        scene = {
            "entities": [
                {"components": {"Animator": {**clip, "playback_speed": 2.0}}},
                {"components": {"Animator": {**graph, "start_time_sec": 0.5}}},
                {"components": {"Animator": {"custom_state_name": "Sit"}}},  # no mode: the old default, a graph
                {"components": {"Animator": {"playing": False}}},  # current: no player, the bind pose
            ]
        }
        for _ in range(2):  # a second run changes nothing
            migrate_scenes.animator_players(scene)
        components = [entity["components"] for entity in scene["entities"]]
        self.assertEqual(
            components[0],
            {"AnimationClipPlayer": {"clip_asset_path": "a", "looping": False}, "Animator": {"playback_speed": 2.0}},
        )
        self.assertEqual(
            components[1],
            {"AnimationGraphPlayer": {"profile": "p", "override_clip_path": "o"}, "Animator": {"start_time_sec": 0.5}},
        )
        self.assertEqual(components[2], {"AnimationGraphPlayer": {"custom_state_name": "Sit"}, "Animator": {}})
        self.assertEqual(components[3], {"Animator": {"playing": False}})

    def test_static_and_skeletal_meshes_become_mesh_components(self):
        leader = "00000000-0000-4000-8000-000000000001"
        default_static = {
            "cast_shadows": True,
            "material_override_path": "",
            "mesh_asset_path": "engine://primitives/box",
            "shading_override": "FromMaterial",
            "tint_color": [1.0, 1.0, 1.0, 1.0],
            "uv_scale": [1.0, 1.0],
            "visible": True,
            "wireframe_debug": False,
        }
        scene = {
            "entities": [
                {"components": {"StaticMesh": default_static}},
                {
                    "components": {
                        "StaticMesh": {
                            **default_static,
                            "tint_color": [0.5, 0.5, 0.5, 1.0],
                            "visible": False,
                            "wireframe_debug": True,
                        }
                    }
                },
                {
                    "components": {
                        "SkeletalMesh": {
                            "avatar_asset_path": "a",
                            "cast_shadows": False,
                            "master_pose": leader,
                            "mesh_asset_path": "m",
                            "skeleton_asset_path": "s",
                        }
                    }
                },
                {"components": {"Mesh": {"mesh_asset_path": "m"}}},  # current
            ]
        }
        for _ in range(2):  # a second run changes nothing
            migrate_scenes.mesh_components(scene)
        components = [entity["components"] for entity in scene["entities"]]
        self.assertEqual(components[0], {"Mesh": {"cast_shadows": True, "mesh_asset_path": "engine://primitives/box"}})
        self.assertEqual(
            components[1],
            {
                "MaterialOverride": {
                    "material_asset_path": "",
                    "shading_model": "FromMaterial",
                    "tint_color": [0.5, 0.5, 0.5, 1.0],
                    "uv_scale": [1.0, 1.0],
                },
                "Mesh": {"cast_shadows": True, "mesh_asset_path": "engine://primitives/box"},
                "Visibility": {"value": "Hidden"},
            },
        )
        self.assertEqual(
            components[2],
            {
                "LeaderPose": {"leader": leader},
                "Mesh": {"cast_shadows": False, "mesh_asset_path": "m"},
                "SkinnedMesh": {"avatar_asset_path": "a", "skeleton_asset_path": "s"},
            },
        )
        self.assertEqual(components[3], {"Mesh": {"mesh_asset_path": "m"}})

    def test_character_intent_moves_to_character_move_input(self):
        scene = {
            "entities": [
                {
                    "components": {
                        "CharacterController": {
                            "crouch": True,
                            "enabled": True,
                            "external_control_active": True,
                            "move_input": [0.0, 1.0],
                            "move_speed_mps": 3.0,
                            "reference_yaw_rad": 0.5,
                            "tuning_profile": "default",
                        }
                    }
                },
                {"components": {"CharacterController": {"enabled": True}, "PlayerCharacterControl": {}}},
                {"components": {"CharacterController": {"external_control_active": False}}},
            ]
        }
        for _ in range(2):  # a second run changes nothing
            migrate_scenes.character_move_input(scene)
        components = [entity["components"] for entity in scene["entities"]]
        self.assertEqual(
            components[0],
            {
                "CharacterController": {"enabled": True, "tuning_profile": "default"},
                "CharacterExternalControl": {},
                "CharacterMoveInput": {
                    "crouch": True,
                    "move_input": [0.0, 1.0],
                    "move_speed_mps": 3.0,
                    "reference_yaw_rad": 0.5,
                },
            },
        )
        self.assertEqual(
            components[1],
            {"CharacterController": {"enabled": True}, "CharacterMoveInput": {}, "PlayerCharacterControl": {}},
        )
        self.assertEqual(components[2], {"CharacterController": {}})

    def test_animation_graph_profile_becomes_its_graph_file(self):
        blend_space = "engine://animation_graphs/humanoid_blend_space.animgraph.json"
        scene = {
            "entities": [
                {"components": {"AnimationGraphPlayer": {"profile": "motion_matching_o3de"}}},
                {"components": {"AnimationGraphPlayer": {"custom_state_name": "Sit"}}},  # no profile: the default one
                {"components": {"Animator": {}}},
            ]
        }
        for _ in range(2):  # a second run changes nothing
            migrate_scenes.animation_graph_files(scene)
        components = [entity["components"] for entity in scene["entities"]]
        self.assertEqual(
            components[0],
            {
                "AnimationGraphPlayer": {
                    "graph": "engine://animation_graphs/humanoid_motion_matching.animgraph.json",
                }
            },
        )
        self.assertEqual(components[1], {"AnimationGraphPlayer": {"custom_state_name": "Sit", "graph": blend_space}})
        self.assertEqual(components[2], {"Animator": {}})
        unknown = {"entities": [{"components": {"AnimationGraphPlayer": {"profile": "tank"}}}]}
        with self.assertRaises(ValueError):
            migrate_scenes.animation_graph_files(unknown)

    def test_socket_attachment_becomes_a_bone_socket_child(self):
        humanoid = "00000000-0000-4000-8000-000000000001"
        scene = {
            "entities": [
                {
                    "components": {
                        "SocketAttachment": {
                            "enabled": True,
                            "local_offset": [0.0, 0.1, 0.0],
                            "local_rotation": [1.0, 0.0, 0.0, 0.0],
                            "local_scale": [1.0, 1.0, 1.0],
                            "socket_name": "RightHandSocket",
                            "target": humanoid,
                        },
                        "Transform": {"position": [3.0, 0.0, 0.0]},
                    }
                },
                {"components": {"SocketAttachment": {"enabled": False, "target": humanoid}, "Transform": {}}},
            ]
        }
        for _ in range(2):  # a second run changes nothing
            migrate_scenes.bone_socket_children(scene)
        components = [entity["components"] for entity in scene["entities"]]
        self.assertEqual(
            components[0],
            {
                "BoneSocket": {"socket_name": "RightHandSocket"},
                "ChildOf": {"parent": humanoid},
                "Transform": {"position": [0.0, 0.1, 0.0], "rotation": [1.0, 0.0, 0.0, 0.0], "scale": [1.0, 1.0, 1.0]},
            },
        )
        self.assertEqual(components[1], {"Transform": {}})

    def test_sun_direction_becomes_the_light_entity_rotation(self):
        scene = {
            "entities": [
                {"components": {"DirectionalLight": {"enabled": True, "sun_direction": [0.0, 1.0, 0.0]}}},
                {"components": {"DirectionalLight": {}}},  # the old default direction
                {
                    "components": {
                        "DirectionalLight": {"sun_direction": [0.0, 0.0, 1.0]},
                        "Transform": {"position": [1.0, 2.0, 3.0], "rotation": [1.0, 0.0, 0.0, 0.0]},
                    }
                },
            ]
        }
        for _ in range(2):  # a second run changes nothing
            migrate_scenes.directional_light_rotation(scene)
        components = [entity["components"] for entity in scene["entities"]]
        self.assertEqual(components[0]["DirectionalLight"], {"enabled": True})
        self.assertEqual(components[0]["Transform"]["rotation"], [-90.0, 0.0, 0.0])
        self.assertEqual(components[0]["Transform"]["position"], [0.0, 0.0, 0.0])
        self.assertEqual(
            components[1]["Transform"]["rotation"],
            migrate_scenes.facing_rotation([0.55, -0.80, 0.65]),
        )
        self.assertEqual(components[2]["Transform"], {"position": [1.0, 2.0, 3.0], "rotation": [0.0, 0.0, 0.0]})

    def test_entity_tag_becomes_the_tag_component(self):
        scene = {
            "entities": [
                {"name": "Sun", "tag": "Environment", "components": {"Transform": {}}},
                {"name": "Crate", "tag": "", "components": {}},
                {"name": "Bare", "tag": "Course"},
            ]
        }
        for _ in range(2):  # a second run changes nothing
            migrate_scenes.tag_component(scene)
        self.assertEqual(
            scene["entities"],
            [
                {"name": "Sun", "components": {"Tag": {"tag": "Environment"}, "Transform": {}}},
                {"name": "Crate", "components": {}},
                {"name": "Bare", "components": {"Tag": {"tag": "Course"}}},
            ],
        )

    def test_renamed_fields_name_their_unit(self):
        scene = {
            "entities": [
                {
                    "components": {
                        "DirectionalLight": {"shadow_max_distance": 40.0},
                        "KinematicMotion": {"angular_velocity_rad": [0.0, 1.0, 0.0]},
                        "ReflectionProbe": {"recapture_counter": 2},
                        "RigidBody": {"angular_velocity_rad": [1.0, 0.0, 0.0]},
                        "ThirdPersonCamera": {"focus": "00000000-0000-4000-8000-000000000001"},
                    }
                }
            ]
        }
        migrate_scenes.rename_fields(scene)
        self.assertEqual(
            scene["entities"][0]["components"],
            {
                "DirectionalLight": {"shadow_max_distance_m": 40.0},
                "KinematicMotion": {"angular_velocity_rad_per_sec": [0.0, 1.0, 0.0]},
                "ReflectionProbe": {"recapture_serial": 2},
                "RigidBody": {"initial_angular_velocity_rad_per_sec": [1.0, 0.0, 0.0]},
                "ThirdPersonCamera": {"pivot_override": "00000000-0000-4000-8000-000000000001"},
            },
        )

    def test_split_moves_every_inline_entity_into_a_prefab(self):
        camera, target, crate_a, crate_b, sun, lamp, bulb = (
            "00000000-0000-4000-8000-00000000000" + str(index) for index in range(1, 8)
        )
        transform = {"position": [1.0, 0.0, 0.0], "rotation": [1.0, 0.0, 0.0, 0.0], "scale": [1.0, 1.0, 1.0]}
        scene = {
            "schema_version": 5,
            "scene_name": "yard",
            "entities": [
                {"name": "Cam", "uuid": camera, "components": {"Camera": {}, "DepthOfField": {"focus_target": target}}},
                {"name": "Hero", "uuid": target, "components": {"Mesh": {"mesh_asset_path": "engine://hero"}}},
                {"name": "Crate1", "uuid": crate_a, "components": {"Transform": transform, "RigidBody": {}}},
                {"name": "Crate2", "uuid": crate_b, "components": {"RigidBody": {}}},
                {"name": "Sun", "uuid": sun, "components": {"DirectionalLight": {}}},
                {"name": "Lamp", "uuid": lamp, "components": {"PointLight": {}}},
                {"name": "Bulb", "uuid": bulb, "components": {"PointLight": {"range_m": 2.0}}},
            ],
        }
        files = migrate_scenes.split_into_prefabs(scene, Path("tests/scenes/yard.scene.json"))
        by_name = {path.name: document for path, document in files.items()}
        self.assertEqual(
            sorted(by_name), ["cam.prefab.json", "crate.prefab.json", "hero.prefab.json", "lights.prefab.json"]
        )
        entries = {entry["name"]: entry for entry in scene["entities"]}
        self.assertTrue(all("Prefab" in entry["components"] for entry in entries.values()))

        self.assertEqual(entries["Cam"]["uuid"], camera)
        self.assertEqual(entries["Cam"]["components"]["DepthOfField"], {"focus_target": target})
        camera_root = by_name["cam.prefab.json"]["entities"][0]
        self.assertEqual(camera_root["components"]["DepthOfField"]["focus_target"], migrate_scenes.ZERO_UUID)
        self.assertEqual(entries["Hero"]["uuid"], target)

        crate = "engine://prefabs/tests/yard/crate.prefab.json"
        self.assertEqual(entries["Crate1"]["components"]["Prefab"]["path"], crate)
        self.assertEqual(entries["Crate2"]["components"]["Prefab"]["path"], crate)
        self.assertEqual(entries["Crate1"]["components"]["Transform"], transform)

        lights = by_name["lights.prefab.json"]["entities"]
        self.assertEqual([entity["uuid"] for entity in lights[1:]], [sun, lamp, bulb])
        self.assertTrue(all(entity["components"]["ChildOf"]["parent"] == lights[0]["uuid"] for entity in lights[1:]))
        self.assertNotIn("Sun", entries)

        self.assertEqual(migrate_scenes.split_into_prefabs(scene, Path("tests/scenes/yard.scene.json")), {})

    def test_split_refuses_inline_entities_with_a_parent(self):
        scene = {
            "entities": [
                {"name": "A", "uuid": "00000000-0000-4000-8000-000000000001", "components": {"Mesh": {}}},
                {
                    "name": "B",
                    "uuid": "00000000-0000-4000-8000-000000000002",
                    "components": {"ChildOf": {"parent": "00000000-0000-4000-8000-000000000001"}},
                },
            ]
        }
        with self.assertRaisesRegex(ValueError, "has a parent"):
            migrate_scenes.split_into_prefabs(scene, Path("tests/scenes/pair.scene.json"))


if __name__ == "__main__":
    unittest.main()
