#!/usr/bin/env python3
"""Rewrite old scene files to the current format, after saving a backup.

CI never sees the gitignored scenes under content/local/, so a format change cannot update them in its own commit.
scripts/smoke_scenes.ps1 (which scripts/build.ps1 runs after every build) calls this on each local scene that no longer
loads. This is the only scene migrator: a change that renames or removes a reflected field, or changes the scene format
in another way, adds its step here in the same commit and never deletes it.

    python scripts/migrate_scenes.py content/local/scenes
    python scripts/migrate_scenes.py path/to/file.scene.json
    python scripts/migrate_scenes.py path/to/generate_my_scenes.py   (asset fields written as literals in a generator)
    python scripts/migrate_scenes.py --into-prefabs path/to/file.scene.json   (also move inline entities into prefabs)

Committed scenes hold only prefab instances (CTest plana_committed_scenes_are_prefab_instances_test); --into-prefabs
moves the entities a scene writes inline into prefab files next to it (split_into_prefabs).

A generator that builds asset keys some other way (variables, f-strings) is not rewritten: check it by hand.
"""

from __future__ import annotations

import copy
import json
import math
import re
import shutil
import sys
import time
import uuid
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from format_json import to_canonical_text  # noqa: E402

ZERO_UUID = "00000000-0000-0000-0000-000000000000"


def normalize(v):
    length = math.sqrt(sum(c * c for c in v))
    return [c / length for c in v]


def _cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def pitch_yaw_roll_degrees(quaternion):
    """Degrees [pitch, yaw, roll] of a quaternion [w, x, y, z], as the engine writes a rotation
    (core::PitchYawRollDegOf and FieldCodec<Quat>): x, y, z axes, right-hand rule, applied yaw, then pitch, then
    roll; rounded to 1e-4 and -180 written as 180."""
    w, x, y, z = normalize(quaternion)
    m21 = 2.0 * (y * z - w * x)
    m20 = 2.0 * (x * z + w * y)
    m22 = 1.0 - 2.0 * (x * x + y * y)
    m01 = 2.0 * (x * y + w * z)
    m11 = 1.0 - 2.0 * (x * x + z * z)
    m02 = 2.0 * (x * z - w * y)
    m00 = 1.0 - 2.0 * (y * y + z * z)
    sin_pitch = max(-1.0, min(1.0, -m21))
    pitch = math.asin(sin_pitch)
    if abs(sin_pitch) < 0.9999999:
        yaw = math.atan2(m20, m22)
        roll = math.atan2(m01, m11)
    else:
        yaw = math.atan2(-m02, m00)
        roll = 0.0

    def text_value(radians):
        degrees = round(math.degrees(radians), 4) + 0.0
        return 180.0 if degrees == -180.0 else degrees

    return [text_value(pitch), text_value(yaw), text_value(roll)]


def facing_rotation(forward):
    """Rotation [pitch, yaw, roll] in degrees turning the engine's forward (-Z) onto forward without roll
    (core::RotationFacing): up stays as close to +Y as it can, and straight up or down -Z takes its place."""
    back = [-c for c in normalize(forward)]
    up_hint = [0.0, 0.0, -1.0] if abs(back[1]) > 0.9999 else [0.0, 1.0, 0.0]
    right = normalize(_cross(up_hint, back))
    up = _cross(back, right)
    m00, m10, m20 = right
    m01, m11, m21 = up
    m02, m12, m22 = back
    trace = m00 + m11 + m22
    if trace > 0.0:
        s = 2.0 * math.sqrt(trace + 1.0)
        quaternion = [0.25 * s, (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s]
    elif m00 > m11 and m00 > m22:
        s = 2.0 * math.sqrt(1.0 + m00 - m11 - m22)
        quaternion = [(m21 - m12) / s, 0.25 * s, (m01 + m10) / s, (m02 + m20) / s]
    elif m11 > m22:
        s = 2.0 * math.sqrt(1.0 + m11 - m00 - m22)
        quaternion = [(m02 - m20) / s, (m01 + m10) / s, 0.25 * s, (m12 + m21) / s]
    else:
        s = 2.0 * math.sqrt(1.0 + m22 - m00 - m11)
        quaternion = [(m10 - m01) / s, (m02 + m20) / s, (m12 + m21) / s, 0.25 * s]
    if quaternion[0] < 0.0:
        quaternion = [-c for c in quaternion]
    return pitch_yaw_roll_degrees(quaternion)


ROOT = Path(__file__).resolve().parent.parent
BACKUP_ROOT = ROOT / "scratch" / "scene_backups"

RENAMED_FIELDS: dict[str, dict[str, str | None]] = {
    "ProjectileLauncher": {
        "impact_effect_path": None,
    },
    "Animator": {
        "anim_graph_profile": "animation_graph_profile",
        "current_time_seconds": "current_time_sec",
        "idle_clip_path": None,
        "jump_clip_path": None,
        "run_clip_path": None,
        "run_reference_speed_mps": None,
        "state_blend_duration": None,
        "takeoff_transition_half_life_sec": None,
        "transition_mode": None,
        "walk_clip_path": None,
        "walk_reference_speed_mps": None,
        "current_time_sec": "start_time_sec",
        "locomotion_speed_mps": None,
    },
    "Camera": {
        "focus_target_uuid": "focus_target",
    },
    "DirectionalLight": {
        "shadow_max_distance": "shadow_max_distance_m",
        "shadow_map_resolution": None,
    },
    "KinematicMotion": {
        "angular_velocity_rad": "angular_velocity_rad_per_sec",
    },
    "ReflectionProbe": {
        "recapture_counter": "recapture_serial",
        "intensity_scale": None,
    },
    "RigidBody": {
        "angular_velocity_rad": "initial_angular_velocity_rad",
        "linear_velocity": "initial_linear_velocity_mps",
        "initial_angular_velocity_rad": "initial_angular_velocity_rad_per_sec",
    },
    "ThirdPersonCamera": {
        "focus": "pivot_override",
        "tuning_profile": None,
    },
    "FirstPersonCamera": {
        "tuning_profile": None,
    },
    "Timeline": {
        "audio_offset_seconds": "audio_offset_sec",
    },
    "Ragdoll": {
        "tuning_profile": None,
    },
    "Chaser": {
        "restart_delay_sec": None,
        "walk_speed_mps": "chase_speed_mps",
    },
    "ExitZone": {
        "half_extents_m": None,
    },
    # What a memo says is the string-table entry "memo.<memo>".
    "Memo": {
        "text": None,
    },
    # The parking brake is held by physics until the driver first throttles or brakes (VehicleRuntime).
    "Vehicle": {
        "parking_brake_engaged": None,
    },
}

RENAMED_VALUES: dict[str, dict[str, dict[str, str]]] = {
    "Animator": {"mode": {"LocomotionBlend": "AnimationGraph"}},
}


def rename_fields(scene: dict) -> None:
    for entity in scene.get("entities", []):
        for component, fields in entity.get("components", {}).items():
            for old_key, new_key in RENAMED_FIELDS.get(component, {}).items():
                if old_key not in fields:
                    continue
                value = fields.pop(old_key)
                if new_key is not None:
                    fields.setdefault(new_key, value)


def rename_values(scene: dict) -> None:
    for entity in scene.get("entities", []):
        for component, fields in entity.get("components", {}).items():
            for key, values in RENAMED_VALUES.get(component, {}).items():
                if fields.get(key) in values:
                    fields[key] = values[fields[key]]


CURRENT_SCHEMA_VERSION = 5  # world::SceneSerializer::CurrentSchemaVersion
LIGHT_COMPONENTS = ("DirectionalLight", "PointLight", "SpotLight", "Environment")


def set_current_schema_version(scene: dict) -> None:
    """Brings a scene to the current schema_version one version at a time. No schema_version means v3 (written before
    v4). v1/v2 -> v3 changes nothing, but v1 cameras faced -Z and v1/v2 lights had unitless values: such scenes cannot
    be converted and are reported. v3 -> v4: transform_local_only. v4 -> v5: turn_to_negative_z_forward."""
    version = scene.get("schema_version", 3)
    if version == CURRENT_SCHEMA_VERSION:
        return
    if not isinstance(version, int) or not 1 <= version < CURRENT_SCHEMA_VERSION:
        raise ValueError(f"unknown scene schema_version {version!r}")
    if version < 3:
        for entity in scene.get("entities", []):
            components = entity.get("components", {})
            if version < 2 and "Camera" in components:
                raise ValueError("schema_version 1 camera faces -Z; recreate the camera in a current scene")
            for light in LIGHT_COMPONENTS:
                if light in components:
                    raise ValueError(
                        f"schema_version {version} {light} has unitless values; recreate it in a current scene"
                    )
    if version < 4:
        transform_local_only(scene)
    turn_to_negative_z_forward(scene)
    scene["schema_version"] = CURRENT_SCHEMA_VERSION


def transform_local_only(scene: dict) -> None:
    """v3 -> v4: a child's Transform holds its pose relative to the parent. v3 stored the world pose in
    position / rotation / scale plus local_offset / local_rotation, and did not inherit scale."""
    transforms = {}
    for entity in scene.get("entities", []):
        transform = entity.get("components", {}).get("Transform")
        if isinstance(transform, dict):
            transforms[entity.get("uuid")] = transform
    old_scales = {uuid: list(transform.get("scale", [1.0, 1.0, 1.0])) for uuid, transform in transforms.items()}
    for transform in transforms.values():
        offset = transform.pop("local_offset", [0.0, 0.0, 0.0])
        rotation = transform.pop("local_rotation", [1.0, 0.0, 0.0, 0.0])
        parent = transform.get("parent_uuid", "")
        if not parent or parent.strip("0-") == "":
            continue
        transform["position"] = offset
        transform["rotation"] = rotation
        parent_scale = old_scales.get(parent)
        if parent_scale is not None:
            scale = transform.get("scale", [1.0, 1.0, 1.0])
            transform["scale"] = [
                value / divisor if divisor != 0.0 else value for value, divisor in zip(scale, parent_scale, strict=True)
            ]


UNTURNED_VECTOR_WORDS = ("color", "radiance", "scale", "extents", "albedo", "tint")


def turned_value(key: str, value):
    """value turned 180 degrees about +Y when it is a place, direction or rotation: [x, y, z] -> [-x, y, -z] and a
    quaternion [w, x, y, z] -> [w, -x, y, -z]; anything else as it is."""
    if isinstance(value, dict):
        return {child_key: turned_value(child_key, child) for child_key, child in value.items()}
    if isinstance(value, list) and value and all(isinstance(item, dict) for item in value):
        return [turned_value(key, item) for item in value]
    numbers = isinstance(value, list) and all(
        isinstance(item, (int, float)) and not isinstance(item, bool) for item in value
    )
    if not numbers or any(word in key for word in UNTURNED_VECTOR_WORDS):
        return value

    def negated(number):
        return 0.0 - number if number != 0 else number

    if len(value) == 3:
        return [negated(value[0]), value[1], negated(value[2])]
    if len(value) == 4 and "rotation" in key:
        return [value[0], negated(value[1]), value[2], negated(value[3])]
    return value


def turn_to_negative_z_forward(scene: dict) -> None:
    """v4 -> v5: entities, cameras and models faced +Z; now they face -Z (Bevy / Godot convention). The cooker turns
    every model 180 degrees about +Y, so the scene turns the same way: places and directions [x, y, z] become
    [-x, y, -z], rotations [w, x, y, z] become [w, -x, y, -z] (an unturned entity stays unturned and faces the other
    way, like its model) and yaw angles keep their value. Colors, scales and box extents stay."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        for name, component in components.items():
            components[name] = turned_value(name, component)


def rotation_value_in_degrees(value):
    if isinstance(value, dict):
        for key, child in value.items():
            is_quaternion = (
                "rotation" in key
                and isinstance(child, list)
                and len(child) == 4
                and all(isinstance(item, (int, float)) and not isinstance(item, bool) for item in child)
            )
            value[key] = pitch_yaw_roll_degrees(child) if is_quaternion else rotation_value_in_degrees(child)
    elif isinstance(value, list):
        return [rotation_value_in_degrees(item) for item in value]
    return value


def rotation_degrees(scene: dict) -> None:
    """A rotation (Transform.rotation, Collider.local_rotation, ...) was a quaternion [w, x, y, z]; it is degrees
    [pitch, yaw, roll] (pitch_yaw_roll_degrees)."""
    for entity in scene.get("entities", []):
        rotation_value_in_degrees(entity.get("components", {}))


ASSET_FIELDS = {
    "audio_path",
    "avatar_asset_path",
    "camera_clip_path",
    "clip_asset_path",
    "clip_path",
    "effect_path",
    "external_clip_path",
    "impact_effect_path",
    "lut_path",
    "material_asset_path",
    "material_override_path",
    "mesh_asset_path",
    "override_clip_path",
    "skeleton_asset_path",
}


UUID_PATTERN = re.compile(r"[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}")
FIELD_NAMES = "|".join(sorted(ASSET_FIELDS))
GENERATOR_FIELD_PATTERN = re.compile(rf"""(["'](?:{FIELD_NAMES})["']\s*:\s*)(["'])([^"'\n]*)\2""")


def prefixed_asset_key(value: str) -> str:
    """Old asset key -> the key with its content root: "vroid_sample_a/avatar" -> "engine://models/vroid_sample_a/avatar",
    "motions/x" and "music/x" -> "engine://motions/x" and "engine://music/x". Keys with a root stay as they are."""
    if not value or "://" in value or UUID_PATTERN.fullmatch(value):
        return value  # A content-hash key has no name to keep; the scene smoke test reports it.
    key = value.replace("\\", "/").lstrip("/")
    first = key.split("/", 1)[0]
    return f"engine://{key}" if first in ("models", "motions", "music") else f"engine://models/{key}"


def prefix_asset_keys(scene: dict) -> None:
    for entity in scene.get("entities", []):
        for fields in entity.get("components", {}).values():
            for key in ASSET_FIELDS & fields.keys():
                if isinstance(fields[key], str):
                    fields[key] = prefixed_asset_key(fields[key])


RENAMED_ASSET_KEYS = {
    "engine://audio/m8_stage_tone.wav": "engine://audio/stage_timeline_tone.wav",
    "engine://music/m8_stage_tone": "engine://music/stage_timeline_tone",
    "engine://motions/m8_stage_camera": "engine://motions/stage_timeline_camera",
}


def rename_asset_keys(scene: dict) -> None:
    for entity in scene.get("entities", []):
        for fields in entity.get("components", {}).values():
            for key in ASSET_FIELDS & fields.keys():
                if isinstance(fields[key], str):
                    fields[key] = RENAMED_ASSET_KEYS.get(fields[key], fields[key])


def free_fly_camera_flag(scene: dict) -> None:
    """The free-fly camera used to be found by the entity tag "FreeCamera"; it is now the Camera field free_fly."""
    for entity in scene.get("entities", []):
        camera = entity.get("components", {}).get("Camera")
        if entity.get("tag") == "FreeCamera" and camera is not None:
            camera["free_fly"] = True
            entity["tag"] = ""


def animator_custom_state_only(scene: dict) -> None:
    """Animator.locomotion_state left the scene (the engine sets the posture): a non-empty custom_state_name now plays
    by itself, so it is kept only where locomotion_state was CustomState. An unnamed CustomState played the
    override clip; it gets a name the graph does not have, which still plays override_clip_path."""
    for entity in scene.get("entities", []):
        animator = entity.get("components", {}).get("Animator")
        if animator is None or "locomotion_state" not in animator:
            continue
        state = animator.pop("locomotion_state")
        if state != "CustomState":
            if animator.get("custom_state_name"):
                animator["custom_state_name"] = ""
        elif not animator.get("custom_state_name"):
            animator["custom_state_name"] = "OverrideClip"


RENAMED_GAMES = {
    "FirstPersonSample": "first_person_sample",
    "ThirdPersonSample": "third_person_sample",
}


def game_name_in_header(scene: dict) -> None:
    """required_game_module holds the game's folder name, not a separate CamelCase module name."""
    required = scene.get("required_game_module")
    if isinstance(required, str):
        scene["required_game_module"] = RENAMED_GAMES.get(required, required)


REMOVED_COMPONENTS = ("Vehicle", "VehicleRuntime", "VehicleWheelVisual")


def drop_vehicle_components(scene: dict) -> None:
    """Vehicle support left the engine: its components are dropped, and a body on the VehicleChassis layer becomes an
    ordinary DynamicProp (the layer is gone too)."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        for name in REMOVED_COMPONENTS:
            components.pop(name, None)
        rigid_body = components.get("RigidBody")
        if isinstance(rigid_body, dict) and rigid_body.get("layer") == "VehicleChassis":
            rigid_body["layer"] = "DynamicProp"


def parent_in_child_of(scene: dict) -> None:
    """The parent left Transform (parent_uuid) for its own component: ChildOf {"parent": uuid}."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        transform = components.get("Transform")
        if not isinstance(transform, dict) or "parent_uuid" not in transform:
            continue
        parent = transform.pop("parent_uuid")
        if isinstance(parent, str) and parent.strip("0-") != "":
            components.setdefault("ChildOf", {"parent": parent})


CAMERA_LENS_FIELDS = {
    "Projection": {"fov_y_degrees": "fov_y_deg", "near_plane": "near_plane_m", "far_plane": "far_plane_m"},
    "Exposure": {"exposure_ev100": "ev100"},
    "DepthOfField": {
        "focus_mode": "focus_mode",
        "focus_distance_m": "focus_distance_m",
        "aperture_f_stop": "aperture_f_stop",
        "sensor_height_mm": "sensor_height_mm",
        "focus_target": "focus_target",
        "focus_smoothing_speed": "focus_smoothing_per_sec",
    },
}


def split_camera_lens(scene: dict) -> None:
    """Camera split like Bevy's: the lens moved to Projection, Exposure and DepthOfField beside it, primary became
    is_active (the active camera is the is_active one with the highest order), free_fly became the FreeFlyCamera
    component, the runtime-only current_focus_distance_m left the scene, and the moved fields name their unit. Every
    camera gets a Projection, which the camera rigs and timeline camera clips drive."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        camera = components.get("Camera")
        if not isinstance(camera, dict):
            continue
        for component, fields in CAMERA_LENS_FIELDS.items():
            moved = {new: camera.pop(old) for old, new in fields.items() if old in camera}
            if moved or (component == "Projection" and component not in components):
                components.setdefault(component, {}).update(moved)
        if "primary" in camera:
            camera["is_active"] = camera.pop("primary")
        if camera.pop("free_fly", False):
            components.setdefault("FreeFlyCamera", {})
        camera.pop("current_focus_distance_m", None)


LOCKED_ROTATION_FIELDS = ("lock_rotation_x", "lock_rotation_y", "lock_rotation_z")


def locked_axes_component(scene: dict) -> None:
    """Axis locks left RigidBody for the LockedAxes component (Bevy/Avian), which also locks translation. A body with
    no axis locked gets no LockedAxes."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        rigid_body = components.get("RigidBody")
        if not isinstance(rigid_body, dict):
            continue
        locked = {key: rigid_body.pop(key) for key in LOCKED_ROTATION_FIELDS if key in rigid_body}
        if any(locked.values()):
            components.setdefault("LockedAxes", {}).update({key: True for key, value in locked.items() if value})


def camera_rig_start_look(scene: dict) -> None:
    """The rigs own their look direction at run time (ThirdPersonCameraRuntime / FirstPersonCameraRuntime); the scene
    keeps only where it starts: ThirdPersonCamera orbit_yaw_deg / orbit_pitch_deg and FirstPersonCamera yaw_deg /
    pitch_deg became start_yaw_deg / start_pitch_deg."""
    renames = {
        "ThirdPersonCamera": {"orbit_yaw_deg": "start_yaw_deg", "orbit_pitch_deg": "start_pitch_deg"},
        "FirstPersonCamera": {"yaw_deg": "start_yaw_deg", "pitch_deg": "start_pitch_deg"},
    }
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        for component, fields in renames.items():
            rig = components.get(component)
            if not isinstance(rig, dict):
                continue
            for old, new in fields.items():
                if old in rig:
                    rig[new] = rig.pop(old)


def player_character_control(scene: dict) -> None:
    """Who steers a character and the speeds of its buttons are game code: CharacterController player_controlled true
    became the PlayerCharacterControl component (false: none), crouch_held became crouch, and the sprint_held /
    jump_held inputs left (the game input system picks move_speed_mps). Saved scenes always wrote player_controlled."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        character = components.get("CharacterController")
        if not isinstance(character, dict):
            continue
        if character.pop("player_controlled", False) is True and "PlayerCharacterControl" not in components:
            components["PlayerCharacterControl"] = {}
            entity["components"] = dict(sorted(components.items()))
        if "crouch_held" in character:
            character["crouch"] = character.pop("crouch_held")
        character.pop("sprint_held", None)
        character.pop("jump_held", None)


def players_leave_scenes(scene: dict) -> None:
    """A scene holds no Player any more: the engine makes one when a player joins (gameplay::JoinPlayer), and the
    game gives it a character at a PlayerStart. The Player entities a scene held leave it; the characters they steered
    stay, uncontrolled."""
    entities = scene.get("entities", [])
    if any("Player" in entity.get("components", {}) for entity in entities):
        scene["entities"] = [entity for entity in entities if "Player" not in entity.get("components", {})]


RENAMED_COMPONENTS = {"TransformInterpolation": "RenderInterpolation"}


def rename_components(scene: dict) -> None:
    """The render interpolation opt-out also covers the skeletal pose: TransformInterpolation became
    RenderInterpolation."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        renamed = False
        for old, new in RENAMED_COMPONENTS.items():
            if old in components and new not in components:
                components[new] = components.pop(old)
                renamed = True
        if renamed:
            entity["components"] = dict(sorted(components.items()))


def free_fly_camera_presence(scene: dict) -> None:
    """FreeFlyCamera lost its enabled field: the component being there turns the controls on, so a camera with
    enabled false loses the component."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        free_fly = components.get("FreeFlyCamera")
        if not isinstance(free_fly, dict):
            continue
        if free_fly.pop("enabled", True) is False:
            del components["FreeFlyCamera"]


DEPTH_OF_FIELD_PROFILES = ("character_closeup", "stage_show")


def depth_of_field_presence(scene: dict) -> None:
    """Bokeh depth of field is on wherever the active camera has a DepthOfField component; it used to also need
    dof_enabled in the scene's post_process profile. A file whose first Environment names a profile that had it off
    loses its DepthOfField components, so it looks as before. A file that names no profile is left alone: that is also
    every file post_process_component already ran on, which keeps its lenses. focus_mode left too: a set focus_target
    is tracked, so a Manual lens drops its target."""
    profile = next(
        (
            entity["components"]["Environment"].get("post_process_profile")
            for entity in scene.get("entities", [])
            if "Environment" in entity.get("components", {})
        ),
        None,
    )
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        lens = components.get("DepthOfField")
        if not isinstance(lens, dict):
            continue
        if profile is not None and profile not in DEPTH_OF_FIELD_PROFILES:
            del components["DepthOfField"]
            continue
        if "focus_mode" in lens and lens.pop("focus_mode") != "TrackTarget" and "focus_target" in lens:
            lens["focus_target"] = ZERO_UUID


CLIP_PLAYER_FIELDS = {"clip_asset_path": "clip_asset_path", "looping": "looping"}
GRAPH_PLAYER_FIELDS = {
    "animation_graph_profile": "profile",
    "custom_state_name": "custom_state_name",
    "override_clip_path": "override_clip_path",
}


def animator_players(scene: dict) -> None:
    """Animator.mode left: what an Animator plays is a component of its own. mode SingleClip becomes an
    AnimationClipPlayer (clip_asset_path, looping), AnimationGraph (the old default) an AnimationGraphPlayer (profile,
    custom_state_name, override_clip_path); the other mode's fields go. An Animator with none of these keys is
    current (without a player it holds the bind pose)."""
    moved = {"mode", *CLIP_PLAYER_FIELDS, *GRAPH_PLAYER_FIELDS}
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        animator = components.get("Animator")
        if not isinstance(animator, dict) or not moved & animator.keys():
            continue
        single_clip = animator.pop("mode", "AnimationGraph") == "SingleClip"
        clip = {new: animator.pop(old) for old, new in CLIP_PLAYER_FIELDS.items() if old in animator}
        graph = {new: animator.pop(old) for old, new in GRAPH_PLAYER_FIELDS.items() if old in animator}
        if "AnimationClipPlayer" not in components and "AnimationGraphPlayer" not in components:
            if single_clip:
                components["AnimationClipPlayer"] = clip
            else:
                components["AnimationGraphPlayer"] = graph
            entity["components"] = dict(sorted(components.items()))


MATERIAL_OVERRIDE_FIELDS = {
    "material_override_path": "material_asset_path",
    "tint_color": "tint_color",
    "uv_scale": "uv_scale",
    "shading_override": "shading_model",
}
MATERIAL_OVERRIDE_DEFAULTS = {
    "material_asset_path": "",
    "tint_color": [1.0, 1.0, 1.0, 1.0],
    "uv_scale": [1.0, 1.0],
    "shading_model": "FromMaterial",
}


def mesh_components(scene: dict) -> None:
    """StaticMesh and SkeletalMesh left: every drawn mesh is a Mesh (mesh_asset_path, cast_shadows), and a skinned one
    also a SkinnedMesh (skeleton_asset_path, avatar_asset_path). Material fields that differ from the defaults go to a
    MaterialOverride, a set master_pose to a LeaderPose (leader) and visible false to a Visibility of
    Hidden; the rest go."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        changed = False
        for old in ("StaticMesh", "SkeletalMesh"):
            fields = components.pop(old, None)
            if not isinstance(fields, dict):
                continue
            changed = True
            components.setdefault(
                "Mesh", {key: fields[key] for key in ("cast_shadows", "mesh_asset_path") if key in fields}
            )
            if old == "SkeletalMesh":
                skinned = {key: fields[key] for key in ("avatar_asset_path", "skeleton_asset_path") if key in fields}
                components.setdefault("SkinnedMesh", skinned)
                if fields.get("master_pose", ZERO_UUID) != ZERO_UUID:
                    components.setdefault("LeaderPose", {"leader": fields["master_pose"]})
            material = {
                new: fields.get(key, MATERIAL_OVERRIDE_DEFAULTS[new]) for key, new in MATERIAL_OVERRIDE_FIELDS.items()
            }
            if material != MATERIAL_OVERRIDE_DEFAULTS:
                components.setdefault("MaterialOverride", material)
            if fields.get("visible") is False:
                components.setdefault("Visibility", {"value": "Hidden"})
        if changed:
            entity["components"] = dict(sorted(components.items()))


CHARACTER_MOVE_INPUT_FIELDS = ("crouch", "move_input", "move_speed_mps", "reference_yaw_rad")


def character_move_input(scene: dict) -> None:
    """What a character is asked to do each tick left CharacterController (which keeps its settings): move_input,
    reference_yaw_rad, move_speed_mps and crouch went to a CharacterMoveInput, which every PlayerCharacterControl
    character needs, and external_control_active true became a CharacterExternalControl marker."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        character = components.get("CharacterController")
        if not isinstance(character, dict):
            continue
        before = set(components)
        move_input = {key: character.pop(key) for key in CHARACTER_MOVE_INPUT_FIELDS if key in character}
        if move_input or "PlayerCharacterControl" in components:
            components.setdefault("CharacterMoveInput", {}).update(move_input)
        if character.pop("external_control_active", False) is True:
            components.setdefault("CharacterExternalControl", {})
        if set(components) != before:
            entity["components"] = dict(sorted(components.items()))


IDENTITY_ROTATION = [0.0, 0.0, 0.0]


def bone_socket_children(scene: dict) -> None:
    """SocketAttachment left: an entity on a bone socket is a ChildOf child of the humanoid (target) with a BoneSocket
    (socket_name), and its Transform is the offset from the socket (local_offset, local_rotation, local_scale). A
    disabled attachment or one without a target only goes."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        attachment = components.pop("SocketAttachment", None)
        if not isinstance(attachment, dict):
            continue
        target = attachment.get("target", ZERO_UUID)
        if attachment.get("enabled", True) is True and target != ZERO_UUID:
            components["ChildOf"] = {"parent": target}
            components["BoneSocket"] = {"socket_name": attachment.get("socket_name", "")}
            components["Transform"] = {
                "position": attachment.get("local_offset", [0.0, 0.0, 0.0]),
                "rotation": attachment.get("local_rotation", IDENTITY_ROTATION),
                "scale": attachment.get("local_scale", [1.0, 1.0, 1.0]),
            }
        entity["components"] = dict(sorted(components.items()))


OLD_DEFAULT_SUN_DIRECTION = [-0.55, 0.80, -0.65]


def directional_light_rotation(scene: dict) -> None:
    """A DirectionalLight shines along its entity's forward (-Z): sun_direction (toward the sun, the old default when
    absent) became the rotation of the light entity's Transform, which every DirectionalLight needs."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        light = components.get("DirectionalLight")
        if not isinstance(light, dict):
            continue
        toward_sun = light.pop("sun_direction", None)
        if toward_sun is None and "Transform" in components:
            continue
        rotation = facing_rotation([-c for c in (toward_sun or OLD_DEFAULT_SUN_DIRECTION)])
        transform = components.setdefault(
            "Transform", {"position": [0.0, 0.0, 0.0], "rotation": rotation, "scale": [1.0, 1.0, 1.0]}
        )
        transform["rotation"] = rotation
        entity["components"] = dict(sorted(components.items()))


def tag_component(scene: dict) -> None:
    """An entity's "tag" left its header for the Tag component (authoring only; game systems cannot read it). An empty
    tag only goes."""
    for entity in scene.get("entities", []):
        if "tag" not in entity:
            continue
        tag = entity.pop("tag")
        if tag:
            components = entity.setdefault("components", {})
            components["Tag"] = {"tag": tag}
            entity["components"] = dict(sorted(components.items()))


OLD_POST_PROCESS_PROFILES: dict[str, dict] = {
    "character_closeup": {
        "ao_enabled": True,
        "bloom_enabled": True,
        "bloom_intensity": 0.08,
        "bloom_threshold": 1.0,
        "color_grading_enabled": True,
        "dof_max_coc_radius_pixels": 14.0,
        "highlight_tint": [1.04, 1.01, 0.96],
        "saturation": 1.06,
        "shadow_tint": [0.95, 0.97, 1.06],
    },
    "character_showcase": {
        "ao_enabled": True,
        "bloom_enabled": True,
        "bloom_intensity": 0.08,
        "bloom_threshold": 1.0,
        "color_grading_enabled": True,
        "highlight_tint": [1.04, 1.01, 0.96],
        "saturation": 1.06,
        "shadow_tint": [0.95, 0.97, 1.06],
    },
    "outdoor_day": {"exposure_compensation_ev": 1.0},
    "stage_show": {
        "ao_enabled": True,
        "bloom_enabled": True,
        "bloom_intensity": 0.1,
        "bloom_threshold": 1.0,
        "color_grading_enabled": True,
        "contrast": 1.06,
        "dof_max_coc_radius_pixels": 10.0,
        "saturation": 1.1,
    },
}


OLD_FOG_PROFILES: dict[str, dict] = {
    "light_haze": {
        "ambient_radiance": [0.01, 0.012, 0.018],
        "anisotropy": 0.35,
        "fog_density": 0.012,
        "fog_enabled": True,
        "froxel_slices": 96,
        "froxel_tile_size_pixels": 8,
        "height_fog_base_y": 0.0,
        "height_fog_density": 0.025,
        "height_fog_falloff": 0.5,
        "local_light_scatter_scale": 3.0,
        "max_distance_m": 60.0,
        "spot_beams_enabled": False,
        "sun_scatter_scale": 1.0,
        "temporal_blend": 0.85,
    },
    "stage_haze": {
        "ambient_radiance": [0.01, 0.012, 0.018],
        "anisotropy": 0.35,
        "fog_density": 0.05,
        "fog_enabled": True,
        "froxel_slices": 96,
        "froxel_tile_size_pixels": 8,
        "height_fog_base_y": 0.0,
        "height_fog_density": 0.05,
        "height_fog_falloff": 0.4,
        "local_light_scatter_scale": 3.0,
        "max_distance_m": 40.0,
        "spot_beams_enabled": False,
        "sun_scatter_scale": 1.0,
        "temporal_blend": 0.85,
    },
    "stage_haze_beams": {
        "ambient_radiance": [0.01, 0.012, 0.018],
        "anisotropy": 0.35,
        "beam_max_lights": 16,
        "beam_method": "Raymarch",
        "beam_steps": 24,
        "fog_density": 0.05,
        "fog_enabled": True,
        "froxel_slices": 64,
        "froxel_tile_size_pixels": 16,
        "height_fog_base_y": 0.0,
        "height_fog_density": 0.05,
        "height_fog_falloff": 0.4,
        "local_light_scatter_scale": 3.0,
        "max_distance_m": 40.0,
        "spot_beams_enabled": True,
        "sun_scatter_scale": 1.0,
        "temporal_blend": 0.85,
    },
    "stage_haze_beams_analytic": {
        "ambient_radiance": [0.01, 0.012, 0.018],
        "anisotropy": 0.35,
        "beam_max_lights": 16,
        "beam_method": "Analytic",
        "beam_steps": 24,
        "fog_density": 0.05,
        "fog_enabled": True,
        "froxel_slices": 64,
        "froxel_tile_size_pixels": 16,
        "height_fog_base_y": 0.0,
        "height_fog_density": 0.05,
        "height_fog_falloff": 0.4,
        "local_light_scatter_scale": 3.0,
        "max_distance_m": 40.0,
        "spot_beams_enabled": True,
        "sun_scatter_scale": 1.0,
        "temporal_blend": 0.85,
    },
    "stage_show": {
        "ambient_radiance": [0.008, 0.01, 0.016],
        "anisotropy": 0.4,
        "beam_max_lights": 8,
        "beam_method": "Analytic",
        "beam_steps": 24,
        "fog_density": 0.035,
        "fog_enabled": True,
        "froxel_slices": 96,
        "froxel_tile_size_pixels": 8,
        "height_fog_base_y": 0.0,
        "height_fog_density": 0.04,
        "height_fog_falloff": 0.35,
        "local_light_scatter_scale": 2.0,
        "max_distance_m": 40.0,
        "spot_beams_enabled": True,
        "sun_scatter_scale": 1.0,
        "temporal_blend": 0.85,
    },
    "street_night_beams": {
        "ambient_radiance": [0.0005, 0.0006, 0.001],
        "anisotropy": 0.4,
        "beam_max_lights": 8,
        "beam_method": "Analytic",
        "beam_steps": 24,
        "fog_density": 0.02,
        "fog_enabled": True,
        "froxel_slices": 96,
        "froxel_tile_size_pixels": 8,
        "height_fog_base_y": 0.0,
        "height_fog_density": 0.02,
        "height_fog_falloff": 0.35,
        "local_light_scatter_scale": 2.0,
        "max_distance_m": 40.0,
        "spot_beams_enabled": True,
        "sun_scatter_scale": 0.05,
        "temporal_blend": 0.85,
    },
}


def post_process_component(scene: dict) -> None:
    """The Environment field post_process_profile named a profile of the "post_process" tuning domain; post-processing
    is now the PostProcess component on each camera, with the profile's values (no profile or "default": the component
    defaults, so no component). A file whose profile has values but no camera is refused, so nothing is lost."""
    profile = ""
    for entity in scene.get("entities", []):
        environment = entity.get("components", {}).get("Environment")
        if isinstance(environment, dict) and "post_process_profile" in environment:
            profile = profile or environment.pop("post_process_profile")
    if profile in ("", "default"):
        return
    if profile not in OLD_POST_PROCESS_PROFILES:
        raise ValueError(f"post_process_profile '{profile}' is no profile the post_process domain had")
    cameras = [entity for entity in scene.get("entities", []) if "Camera" in entity.get("components", {})]
    if not cameras:
        raise ValueError(f"post_process_profile '{profile}' has no camera to carry its PostProcess component")
    for camera in cameras:
        components = camera["components"]
        components.setdefault("PostProcess", dict(OLD_POST_PROCESS_PROFILES[profile]))
        camera["components"] = dict(sorted(components.items()))


def fog_component(scene: dict) -> None:
    """The Environment field fog_profile named a profile of the "environment" tuning domain; the fog is now the Fog
    component on the environment entity with the profile's values (no profile or "default": no fog, no component)."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        environment = components.get("Environment")
        if not isinstance(environment, dict) or "fog_profile" not in environment:
            continue
        profile = environment.pop("fog_profile")
        if profile in ("", "default"):
            continue
        if profile not in OLD_FOG_PROFILES:
            raise ValueError(f"fog_profile '{profile}' is no profile the environment domain had")
        components.setdefault("Fog", dict(OLD_FOG_PROFILES[profile]))
        entity["components"] = dict(sorted(components.items()))


OLD_TOON_PROFILES: dict[str, dict] = {
    "closeup": {
        "shading_hair_shadow_offset_pixels": 9.0,
        "shading_outline_width_pixels": 2.0,
        "shading_rim_strength": 0.45,
    },
    "daylight": {"shading_light_max": 0.7},
}


def toon_component(scene: dict) -> None:
    """The Environment field toon_profile named a profile of the "toon" tuning domain; the look is now the Toon
    component on the environment entity with the profile's values (no profile or "default": the component defaults, no
    component)."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        environment = components.get("Environment")
        if not isinstance(environment, dict) or "toon_profile" not in environment:
            continue
        profile = environment.pop("toon_profile")
        if profile in ("", "default"):
            continue
        if profile not in OLD_TOON_PROFILES:
            raise ValueError(f"toon_profile '{profile}' is no profile the toon domain had")
        components.setdefault("Toon", dict(OLD_TOON_PROFILES[profile]))
        entity["components"] = dict(sorted(components.items()))


DROPPED_COMPONENTS = ("DebugWireBox", "KinematicMotion", "RenderInterpolation")


OLD_CHARACTER_PROFILES: dict[str, dict] = {
    "default": {},
    "third_person": {
        "ground_acceleration_mps2": 12.0,
        "ground_deceleration_mps2": 13.0,
        "jump_takeoff_delay_sec": 0.13,
    },
    "motion_matching_o3de": {
        "face_before_accelerating": True,
        "ground_acceleration_mps2": 3.0,
        "ground_deceleration_mps2": 3.0,
        "ground_turn_friction_per_sec": 3.0,
        "jump_takeoff_delay_sec": 0.13,
        "turn_speed_deg_per_sec": 270.0,
    },
    "motion_matching_o3de_follow": {
        "face_before_accelerating": True,
        "ground_acceleration_mps2": 5.0,
        "ground_deceleration_mps2": 5.0,
        "ground_turn_friction_per_sec": 3.0,
        "jump_takeoff_delay_sec": 0.13,
        "turn_follows_animation_blend": 1.0,
        "turn_speed_deg_per_sec": 270.0,
    },
}


def character_controller_fields(scene: dict) -> None:
    """A character's size and movement values are CharacterController fields: tuning_profile became the values its
    profile held, and PlayerCharacterControl left, its walk, sprint and crouch speeds with it (a character is the
    player's while a Player controls it)."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        speeds = components.pop("PlayerCharacterControl", None)
        character = components.get("CharacterController")
        if not isinstance(character, dict):
            continue
        profile = character.pop("tuning_profile", "default")
        if profile not in OLD_CHARACTER_PROFILES:
            raise ValueError(f"CharacterController tuning_profile {profile!r} is unknown; set its fields by hand")
        for key, value in {**OLD_CHARACTER_PROFILES[profile], **(speeds or {})}.items():
            character.setdefault(key, value)


OLD_ANIMATION_GRAPH_PROFILES = {
    "default": "engine://animation_graphs/humanoid_blend_space.animgraph.json",
    "hybrid_o3de": "engine://animation_graphs/humanoid_hybrid.animgraph.json",
    "motion_matching": "engine://animation_graphs/humanoid_motion_matching_basic.animgraph.json",
    "motion_matching_o3de": "engine://animation_graphs/humanoid_motion_matching.animgraph.json",
}


def animation_graph_files(scene: dict) -> None:
    """An AnimationGraphPlayer names its graph file; profile (left out: "default") named a part of one config file."""
    for entity in scene.get("entities", []):
        player = entity.get("components", {}).get("AnimationGraphPlayer")
        if not isinstance(player, dict) or "graph" in player:
            continue
        profile = player.pop("profile", "default")
        if profile not in OLD_ANIMATION_GRAPH_PROFILES:
            raise ValueError(f"AnimationGraphPlayer profile {profile!r} is unknown; set its graph by hand")
        player["graph"] = OLD_ANIMATION_GRAPH_PROFILES[profile]


def drop_removed_components(scene: dict) -> None:
    """Components the engine no longer has are dropped: DebugWireBox (unused debug marker), KinematicMotion (constant
    velocity; a game system moves a kinematic body by its Transform), RenderInterpolation (every entity is drawn
    blended between ticks)."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        for name in DROPPED_COMPONENTS:
            components.pop(name, None)


def sensor_component(scene: dict) -> None:
    """Collider.is_trigger left for the Sensor marker component (Bevy/Avian): a trigger collider gets a Sensor."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        collider = components.get("Collider")
        if isinstance(collider, dict) and collider.pop("is_trigger", False):
            components.setdefault("Sensor", {})


def sequence_folder_of(scene_path: Path) -> tuple[Path, str]:
    """Where a scene's timelines go as .sequence.json files: (folder on disk, its content path); like prefab_folder_of,
    with content/local/... scenes writing to the gitignored content/local/sequences/."""
    absolute = scene_path.resolve()
    content = next((parent for parent in absolute.parents if parent.name == "content"), None)
    if content is None:
        return ROOT / "content" / "sequences" / "tests", "engine://sequences/tests/"
    scheme = "game://" if (content.parent / "plana_project.json").exists() else "engine://"
    if absolute.relative_to(content).parts[0] == "local":
        return content / "local" / "sequences", "engine://local/sequences/"
    return content / "sequences", f"{scheme}sequences/"


def timeline_sequences(scene: dict, scene_path: Path) -> dict[Path, dict]:
    """A Timeline (performer clip, camera and light clip, music, playing) left for a SequencePlayer playing a
    .sequence.json written next to the scene's content: a Performer Animation track, a Camera track, a Light track
    and an Audio track, each linked to the entity the Timeline named; playing became play_on_start. Returns the
    sequence files to write."""
    files: dict[Path, dict] = {}
    folder, content_path = sequence_folder_of(scene_path)
    scene_name = scene_path.name.removesuffix(".scene.json").removesuffix(".prefab.json")
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        timeline = components.pop("Timeline", None)
        components.pop("TimelineRuntime", None)
        if not isinstance(timeline, dict):
            continue
        clip = timeline.get("clip_path", "")
        camera_clip = timeline.get("camera_clip_path", "") or clip
        tracks = []
        bindings = {}
        for name, kind, track_clip, link in (
            ("Performer", "Animation", clip, timeline.get("performer")),
            ("Camera", "Camera", camera_clip, timeline.get("camera")),
            ("Light", "Light", camera_clip, timeline.get("light")),
        ):
            if track_clip and link and link != ZERO_UUID:
                tracks.append({"name": name, "type": kind, "clip": track_clip})
                bindings[name] = link
        if timeline.get("audio_path"):
            audio = {"type": "Audio", "sound": timeline["audio_path"]}
            if timeline.get("audio_offset_sec", 0.0):
                audio["offset_sec"] = timeline["audio_offset_sec"]
            tracks.append(audio)
        file_name = scene_name if len(files) == 0 else f"{scene_name}_{len(files)}"
        files[folder / f"{file_name}.sequence.json"] = {"schema_version": 1, "hold_at_end": True, "tracks": tracks}
        player = {"sequence": f"{content_path}{file_name}.sequence.json"}
        if bindings:
            player["bindings"] = bindings
        if timeline.get("playing"):
            player["play_on_start"] = True
        components["SequencePlayer"] = player
    return files


STEPS = [
    set_current_schema_version,
    rotation_degrees,
    rename_fields,
    rename_values,
    prefix_asset_keys,
    rename_asset_keys,
    free_fly_camera_flag,
    animator_custom_state_only,
    game_name_in_header,
    drop_vehicle_components,
    parent_in_child_of,
    split_camera_lens,
    camera_rig_start_look,
    locked_axes_component,
    player_character_control,
    players_leave_scenes,
    rename_components,
    free_fly_camera_presence,
    depth_of_field_presence,
    animator_players,
    mesh_components,
    character_move_input,
    bone_socket_children,
    directional_light_rotation,
    tag_component,
    post_process_component,
    fog_component,
    toon_component,
    character_controller_fields,
    animation_graph_files,
    drop_removed_components,
    sensor_component,
]


ROOT_ONLY_COMPONENTS = {
    "Animator",
    "CharacterController",
    "Collider",
    "FirstPersonCamera",
    "Fog",
    "Player",
    "PlayerStart",
    "Ragdoll",
    "RigidBody",
    "ThirdPersonCamera",
    "Toon",
}
BUNDLE_KINDS = [
    ("DirectionalLight", "lights"),
    ("PointLight", "lights"),
    ("SpotLight", "lights"),
    ("ReflectionProbe", "lights"),
    ("ParticleEffect", "effects"),
    ("Environment", "environment"),
    ("Mesh", "props"),
]
IDENTITY_TRANSFORM = {"position": [0.0, 0.0, 0.0], "rotation": [0.0, 0.0, 0.0], "scale": [1.0, 1.0, 1.0]}
PREFAB_NAMESPACE = uuid.UUID("6f1d4f5e-5a7b-4c0e-9a51-2c4b8f1e7d33")


def prefab_folder_of(scene_path: Path) -> tuple[Path, str]:
    """Where the prefabs a scene is split into live: (folder on disk, its content path).

    A scene under a content folder writes to that folder's prefabs/<scene>/ (game:// for a game project's content,
    engine:// otherwise; content/local/scenes/x to the gitignored content/local/prefabs/x/). A scene outside every
    content folder (tests/scenes) writes to the engine content's prefabs/tests/<scene>/.
    """
    absolute = scene_path.resolve()
    scene_name = absolute.name.removesuffix(".scene.json")
    content = next((parent for parent in absolute.parents if parent.name == "content"), None)
    if content is None:
        return ROOT / "content" / "prefabs" / "tests" / scene_name, f"engine://prefabs/tests/{scene_name}/"
    scheme = "game://" if (content.parent / "plana_project.json").exists() else "engine://"
    relative = absolute.relative_to(content)
    if relative.parts[0] == "local":
        return content / "local" / "prefabs" / scene_name, f"engine://local/prefabs/{scene_name}/"
    return content / "prefabs" / scene_name, f"{scheme}prefabs/{scene_name}/"


def name_words(name: str) -> list[str]:
    """ "Drop1MRamp" -> ["Drop", "1", "M", "Ramp"]: the words of an entity name, trailing numbers dropped."""
    trimmed = re.sub(r"[\d_\s]+$", "", name) or name
    return re.findall(r"[A-Z]+(?![a-z])|[A-Z]?[a-z]+|\d+", trimmed) or ["entity"]


def shared_name(names: list[str]) -> list[str]:
    """The words every name starts with ("PillarLeft", "PillarRight" -> ["Pillar"]), else the first name's words."""
    words = [name_words(name) for name in names]
    common = []
    for column in zip(*words, strict=False):
        if any(word != column[0] for word in column):
            break
        common.append(column[0])
    return common or words[0]


def scene_references(components: dict, uuids: set[str]) -> dict[str, dict[str, str]]:
    """The reference fields of components that name another entity of the scene: {component: {field: uuid}}.

    Only a component's own fields are links here; a uuid nested deeper is refused (no such field exists yet).
    """
    references: dict[str, dict[str, str]] = {}
    for component, value in components.items():
        if component == "ChildOf" or not isinstance(value, dict):
            continue
        for field, field_value in value.items():
            if isinstance(field_value, str) and field_value in uuids:
                references.setdefault(component, {})[field] = field_value
            elif isinstance(field_value, (dict, list)) and any(
                uuid_text in json.dumps(field_value) for uuid_text in uuids
            ):
                raise ValueError(f"{component}.{field} holds an entity link inside a list or object")
    return references


def without_references(components: dict, references: dict[str, dict[str, str]]) -> dict:
    """Components with every reference field unset: a prefab cannot know the entities of the scene it is placed in."""
    stripped = copy.deepcopy(components)
    for component, fields in references.items():
        for field in fields:
            stripped[component][field] = ZERO_UUID
    return stripped


def prefab_document(scene: dict, name: str, entities: list[dict]) -> dict:
    document = {key: value for key, value in scene.items() if key != "entities"}
    document["scene_name"] = name
    document["entities"] = entities
    return document


def instance_entry(uuid_text: str, name: str, transform: dict, path: str, references: dict) -> dict:
    components = {"Prefab": {"path": path}, "Transform": copy.deepcopy(transform)}
    components.update(copy.deepcopy(references))
    return {"name": name, "uuid": uuid_text, "components": components}


def split_into_prefabs(scene: dict, scene_path: Path) -> dict[Path, dict]:
    """A scene holds only prefab instances: every entity written inline moves into a prefab file.

    An entity that must stay a root keeps its own instance, sharing one prefab with every such entity whose components
    match apart from Transform and reference fields (the instance keeps the entity's uuid, name, Transform and
    reference fields). That is an entity with a root-only component, a camera (tools switch cameras by uuid), one with
    reference fields (only an instance root's scene entry can set them) and one a reference names (its uuid must stay).
    The others go into bundle prefabs, one per kind (lights, props, ...), as children of an unmoved root that keep their
    names and placement; a kind with one entity becomes a prefab of that entity. Returns the new prefab files; the
    scene is rewritten in place.
    """
    entities = scene.get("entities", [])
    inline = [entity for entity in entities if "Prefab" not in entity.get("components", {})]
    if not inline:
        return {}
    folder, content_path = prefab_folder_of(scene_path)
    scene_name = scene_path.name.removesuffix(".scene.json")
    uuids = {entity["uuid"] for entity in entities}
    if any("ChildOf" in entity.get("components", {}) for entity in inline):
        raise ValueError(f"{scene_path}: an entity written inline has a parent; move the pair into a prefab by hand")

    references = {entity["uuid"]: scene_references(entity.get("components", {}), uuids) for entity in inline}
    referenced = {target for fields in references.values() for values in fields.values() for target in values.values()}
    referenced |= {
        entity["components"]["ChildOf"]["parent"] for entity in entities if "ChildOf" in entity["components"]
    }

    def stays_root(entity: dict) -> bool:
        components = set(entity.get("components", {}))
        stays = bool(ROOT_ONLY_COMPONENTS & components) or "Camera" in components
        return stays or bool(references[entity["uuid"]]) or entity["uuid"] in referenced

    files: dict[Path, dict] = {}
    used_names: set[str] = set()

    def file_name(words: list[str]) -> str:
        base = "_".join(word.lower() for word in words)
        name = base
        index = 2
        while name in used_names:
            name = f"{base}_{index}"
            index += 1
        used_names.add(name)
        return name

    def prefab_components(entity: dict) -> dict:
        components = without_references(entity["components"], references[entity["uuid"]])
        components["Transform"] = copy.deepcopy(IDENTITY_TRANSFORM)
        return components

    replacement: dict[str, list[dict]] = {}

    roots = [entity for entity in inline if stays_root(entity)]
    names_of_signature: dict[str, list[str]] = {}
    for entity in roots:
        names_of_signature.setdefault(json.dumps(prefab_components(entity), sort_keys=True), []).append(entity["name"])
    shared: dict[str, str] = {}
    for entity in roots:
        components = prefab_components(entity)
        signature = json.dumps(components, sort_keys=True)
        if signature not in shared:
            words = shared_name(names_of_signature[signature])
            name = file_name(words)
            root = {"name": "".join(words), "uuid": str(uuid.uuid5(PREFAB_NAMESPACE, f"{content_path}{name}"))}
            root["components"] = components
            files[folder / f"{name}.prefab.json"] = prefab_document(scene, name, [root])
            shared[signature] = f"{content_path}{name}.prefab.json"
        transform = entity["components"].get("Transform", IDENTITY_TRANSFORM)
        replacement[entity["uuid"]] = [
            instance_entry(entity["uuid"], entity["name"], transform, shared[signature], references[entity["uuid"]])
        ]

    def kind_of(entity: dict) -> str:
        components = entity.get("components", {})
        return next((kind for component, kind in BUNDLE_KINDS if component in components), "props")

    bundles: dict[str, list[dict]] = {}
    for entity in inline:
        if not stays_root(entity):
            bundles.setdefault(kind_of(entity), []).append(entity)
    for kind, members in bundles.items():
        first = members[0]
        if len(members) == 1:
            name = file_name(name_words(first["name"]))
            root = {"name": first["name"], "uuid": first["uuid"], "components": prefab_components(first)}
            files[folder / f"{name}.prefab.json"] = prefab_document(scene, name, [root])
            transform = first["components"].get("Transform", IDENTITY_TRANSFORM)
            path = f"{content_path}{name}.prefab.json"
            replacement[first["uuid"]] = [instance_entry(first["uuid"], first["name"], transform, path, {})]
            continue
        name = file_name([kind])
        root_uuid = str(uuid.uuid5(PREFAB_NAMESPACE, f"{content_path}{name}"))
        root_name = kind.capitalize()
        bundle_entities = [
            {"name": root_name, "uuid": root_uuid, "components": {"Transform": copy.deepcopy(IDENTITY_TRANSFORM)}}
        ]
        for member in members:
            components = copy.deepcopy(member["components"])
            components["ChildOf"] = {"parent": root_uuid}
            bundle_entities.append({"name": member["name"], "uuid": member["uuid"], "components": components})
        files[folder / f"{name}.prefab.json"] = prefab_document(scene, name, bundle_entities)
        instance_uuid = str(uuid.uuid5(PREFAB_NAMESPACE, f"{scene_name}/{name}"))
        path = f"{content_path}{name}.prefab.json"
        replacement[first["uuid"]] = [instance_entry(instance_uuid, root_name, IDENTITY_TRANSFORM, path, {})]
        for member in members[1:]:
            replacement[member["uuid"]] = []

    rewritten = []
    for entity in entities:
        rewritten.extend(replacement.get(entity["uuid"], [entity]))
    scene["entities"] = rewritten
    return files


def migrate(path: Path, backup_directory: Path, into_prefabs: bool = False) -> bool:
    text = path.read_text(encoding="utf-8")
    scene = json.loads(text)
    before = json.dumps(scene, sort_keys=True)
    for step in STEPS:
        step(scene)
    prefabs = timeline_sequences(scene, path)
    if into_prefabs and path.name.endswith(".scene.json"):
        prefabs.update(split_into_prefabs(scene, path))
    if json.dumps(scene, sort_keys=True) == before:
        return False
    for prefab_path, prefab in prefabs.items():
        text = to_canonical_text(prefab)
        if prefab_path.exists() and prefab_path.read_text(encoding="utf-8") != text:
            raise ValueError(f"{prefab_path} exists with other content; move it away and migrate again")
    for prefab_path, prefab in prefabs.items():
        prefab_path.parent.mkdir(parents=True, exist_ok=True)
        prefab_path.write_text(to_canonical_text(prefab), encoding="utf-8", newline="\n")
    absolute = path.resolve()
    relative = absolute.relative_to(ROOT) if absolute.is_relative_to(ROOT) else Path(absolute.name)
    backup = backup_directory / relative
    backup.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(path, backup)
    path.write_text(to_canonical_text(scene), encoding="utf-8", newline="\n")
    return True


def migrate_generator(path: Path, backup_directory: Path) -> bool:
    """A scene generator script (.py): rewrites the asset fields written as literals ("mesh_asset_path": "x")."""
    with path.open(encoding="utf-8", newline="") as handle:
        text = handle.read()
    updated = GENERATOR_FIELD_PATTERN.sub(
        lambda match: (
            match.group(1)
            + match.group(2)
            + RENAMED_ASSET_KEYS.get(prefixed_asset_key(match.group(3)), prefixed_asset_key(match.group(3)))
            + match.group(2)
        ),
        text,
    )
    if updated == text:
        return False
    absolute = path.resolve()
    relative = absolute.relative_to(ROOT) if absolute.is_relative_to(ROOT) else Path(absolute.name)
    backup = backup_directory / relative
    backup.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(path, backup)
    with path.open("w", encoding="utf-8", newline="") as handle:
        handle.write(updated)
    return True


def main(argv: list[str]) -> int:
    if not argv:
        print(__doc__)
        return 2
    into_prefabs = "--into-prefabs" in argv
    argv = [arg for arg in argv if arg != "--into-prefabs"]
    backup_directory = BACKUP_ROOT / time.strftime("%Y%m%d_%H%M%S")
    changed = 0
    for arg in argv:
        root = Path(arg)
        files = sorted([*root.rglob("*.scene.json"), *root.rglob("*.prefab.json")]) if root.is_dir() else [root]
        for path in files:
            try:
                if path.suffix == ".py":
                    migrated = migrate_generator(path, backup_directory)
                else:
                    migrated = migrate(path, backup_directory, into_prefabs)
                if migrated:
                    print(f"migrated {path}")
                    changed += 1
            except (OSError, ValueError) as error:
                print(f"skipped {path}: {error}", file=sys.stderr)
    if changed:
        print(f"{changed} file(s) migrated, originals in {backup_directory}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
