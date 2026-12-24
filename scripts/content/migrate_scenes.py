#!/usr/bin/env python3
"""Rewrite old scene, prefab and input binding files to the current format, after saving a backup.

CI never sees the gitignored scenes under content/local/, so a format change cannot update them in its own commit.
scripts/dev/smoke_scenes.ps1 (which scripts/dev/build.ps1 runs after every build) calls this on each local scene that no
longer loads. This is the only scene migrator: a change that renames or removes a reflected field, or changes the scene
format in another way, adds its step here in the same commit. A step is deleted once every committed file has passed it
and no uncommitted old file is left.

    python scripts/content/migrate_scenes.py content/local/scenes
    python scripts/content/migrate_scenes.py path/to/file.scene.json
"""

from __future__ import annotations

import json
import shutil
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "check"))
from format_json import to_canonical_text  # noqa: E402

INPUT_BINDINGS_NAME = "input_bindings.json"
ZERO_UUID = "00000000-0000-0000-0000-000000000000"

ROOT = Path(__file__).resolve().parents[2]
BACKUP_ROOT = ROOT / "scratch" / "scene_backups"

# {component: {old JSON key: new key, or None when the field was removed}}
RENAMED_FIELDS: dict[str, dict[str, str | None]] = {
    "NavigationObstacle": {"half_extents": "half_extents_m"},
    # The horror sample's escaped screen returns to the title when the ending video ends, not after a timer.
    "ExitZone": {"title_timer": None},
    # Fog and PostProcess hold the renderer's settings structs; their keys follow the nested C++ names.
    "Fog": {
        "height_fog_density": "fog_height_density_per_m",
        "height_fog_base_y": "fog_base_height_m",
        "height_fog_falloff": "fog_height_falloff_per_m",
        "anisotropy": "fog_anisotropy",
        "sun_scatter_scale": "fog_sun_scatter_scale",
        "local_light_scatter_scale": "fog_local_light_scatter_scale",
        "ambient_radiance": "fog_ambient_radiance_nits",
        "max_distance_m": "fog_max_distance_m",
        "froxel_tile_size_pixels": "fog_froxel_tile_size_pixels",
        "froxel_slices": "fog_froxel_slices",
        "temporal_blend": "fog_temporal_blend",
        "spot_beams_enabled": "fog_spot_beams_enabled",
        "beam_max_lights": "fog_beam_max_lights",
        "beam_steps": "fog_beam_steps",
        "beam_method": "fog_beam_method",
        # Reflected measurements name their unit (AGENTS.md rule `names`).
        "fog_density": "fog_density_per_m",
        "fog_height_density": "fog_height_density_per_m",
        "fog_height_base_y": "fog_base_height_m",
        "fog_height_falloff": "fog_height_falloff_per_m",
        "fog_ambient_radiance": "fog_ambient_radiance_nits",
    },
    "PostProcess": {
        "shadow_tint": "color_grading_shadow_tint",
        "midtone_tint": "color_grading_midtone_tint",
        "highlight_tint": "color_grading_highlight_tint",
        "shadow_mid_pivot": "color_grading_shadow_mid_pivot",
        "mid_highlight_pivot": "color_grading_mid_highlight_pivot",
        "saturation": "color_grading_saturation",
        "contrast": "color_grading_contrast",
        "lut_strength": "color_grading_lut_strength",
        "vignette_strength": "screen_effects_vignette_strength",
        "vignette_start_fraction": "screen_effects_vignette_start_fraction",
        "film_grain_strength": "screen_effects_film_grain_strength",
        "bloom_threshold": "bloom_threshold_ratio",
        "bloom_soft_knee": "bloom_soft_knee_ratio",
        "bloom_intensity": "bloom_intensity_scale",
        "bloom_scatter": "bloom_scatter_fraction",
        "ao_falloff_range": "ao_falloff_range_fraction",
        "ao_power": "ao_power_exponent",
    },
    "Toon": {
        "ramp_default_shadow_threshold": "ramp_default_shadow_threshold_ratio",
        "ramp_default_shadow_softness": "ramp_default_shadow_softness_ratio",
        "ramp_default_deep_shadow_threshold": "ramp_default_deep_shadow_threshold_ratio",
        "ramp_default_deep_shadow_softness": "ramp_default_deep_shadow_softness_ratio",
        "ramp_skin_shadow_threshold": "ramp_skin_shadow_threshold_ratio",
        "ramp_skin_shadow_softness": "ramp_skin_shadow_softness_ratio",
        "ramp_skin_deep_shadow_threshold": "ramp_skin_deep_shadow_threshold_ratio",
        "ramp_skin_deep_shadow_softness": "ramp_skin_deep_shadow_softness_ratio",
        "ramp_hair_shadow_threshold": "ramp_hair_shadow_threshold_ratio",
        "ramp_hair_shadow_softness": "ramp_hair_shadow_softness_ratio",
        "ramp_hair_deep_shadow_threshold": "ramp_hair_deep_shadow_threshold_ratio",
        "ramp_hair_deep_shadow_softness": "ramp_hair_deep_shadow_softness_ratio",
        "ramp_cloth_shadow_threshold": "ramp_cloth_shadow_threshold_ratio",
        "ramp_cloth_shadow_softness": "ramp_cloth_shadow_softness_ratio",
        "ramp_cloth_deep_shadow_threshold": "ramp_cloth_deep_shadow_threshold_ratio",
        "ramp_cloth_deep_shadow_softness": "ramp_cloth_deep_shadow_softness_ratio",
        "ramp_metal_shadow_threshold": "ramp_metal_shadow_threshold_ratio",
        "ramp_metal_shadow_softness": "ramp_metal_shadow_softness_ratio",
        "ramp_metal_deep_shadow_threshold": "ramp_metal_deep_shadow_threshold_ratio",
        "ramp_metal_deep_shadow_softness": "ramp_metal_deep_shadow_softness_ratio",
        "shading_ibl_flatten": "shading_ibl_flatten_blend",
        "shading_min_shadow_light": "shading_min_shadow_light_ratio",
        "shading_light_max": "shading_light_max_ratio",
        "shading_rim_light_facing": "shading_rim_light_facing_blend",
        "shading_indirect_camera_pull": "shading_indirect_camera_pull_blend",
        "shading_indirect_head_spherical": "shading_indirect_head_spherical_blend",
        "shading_face_sdf_softness": "shading_face_sdf_softness_ratio",
        "shading_hair_specular_shift": "shading_hair_specular_shift_ratio",
        "shading_hair_secondary_shift": "shading_hair_secondary_shift_ratio",
        "shading_eye_parallax_depth": "shading_eye_parallax_depth_uv",
        "shading_outline_depth_bias": "shading_outline_depth_bias_ndc",
    },
    "DirectionalLight": {
        "shadow_normal_bias": "shadow_normal_bias_m",
    },
    "RigidBody": {
        "linear_damping": "linear_damping_per_sec",
        "angular_damping": "angular_damping_per_sec",
    },
    "Ragdoll": {
        "linear_damping": "linear_damping_per_sec",
        "angular_damping": "angular_damping_per_sec",
    },
    "Collider": {
        "half_extents": "half_extents_m",
        "radius": "radius_m",
        "half_height": "half_height_m",
        "local_offset": "local_offset_m",
        "friction_override": "override_friction",
        "restitution_override": "override_restitution",
    },
    "Animator": {
        "playback_speed": "playback_speed_scale",
    },
    "FootPlacement": {
        "pelvis_interp_speed": "pelvis_interp_per_sec",
        "blend_out_speed": "blend_out_per_sec",
    },
    "HandIk": {
        "left_target_model": "left_target_model_m",
        "right_target_model": "right_target_model_m",
        "left_pole_model": "left_pole_model_direction",
        "right_pole_model": "right_pole_model_direction",
    },
    "Expression": {
        "happy": "happy_weight",
        "angry": "angry_weight",
        "sad": "sad_weight",
        "relaxed": "relaxed_weight",
        "surprised": "surprised_weight",
        "blink": "blink_weight",
        "aa": "aa_weight",
        "ih": "ih_weight",
        "ou": "ou_weight",
        "ee": "ee_weight",
        "oh": "oh_weight",
    },
}

# {component: {JSON key: {old enum value: new value}}}
RENAMED_VALUES: dict[str, dict[str, dict[str, str]]] = {}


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


def migrate_interactable_actions(scene: dict) -> None:
    """Interactable moved its single 'prompt' field into 'actions' affordance entries."""
    for entity in scene.get("entities", []):
        interactable = entity.get("components", {}).get("Interactable")
        if not isinstance(interactable, dict) or "prompt" not in interactable:
            continue
        prompt = interactable.pop("prompt")
        if "actions" not in interactable and isinstance(prompt, str) and prompt:
            interactable["actions"] = [{"action": "interact", "prompt": prompt}]


CURRENT_SCHEMA_VERSION = 5  # world::SceneSerializer::CurrentSchemaVersion


def check_schema_version(scene: dict) -> None:
    """Every older schema_version has been migrated away; a file still on one is reported, not guessed at."""
    version = scene.get("schema_version", CURRENT_SCHEMA_VERSION)
    if version != CURRENT_SCHEMA_VERSION:
        raise ValueError(
            f"scene schema_version {version!r} is not {CURRENT_SCHEMA_VERSION}; its migration steps were deleted"
        )


OLD_PHYSICS_LAYERS: dict[str, str | None] = {
    "StaticWorld": None,
    "DynamicProp": None,
    "TriggerSensor": None,
    "default": None,
    "Character": "character",
    "Debris": "debris",
    "Ragdoll": "ragdoll",
    "Hitbox": "hitbox",
}


def migrate_collider_layers(scene: dict) -> None:
    """RigidBody.layer moved to Collider.layer as a named physics_layers StringId ('default' omitted)."""
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        rigid_body = components.get("RigidBody")
        collider = components.get("Collider")
        raw_layer = rigid_body.pop("layer", None) if isinstance(rigid_body, dict) else None
        if isinstance(collider, dict):
            existing = collider.get("layer", raw_layer)
            mapped = OLD_PHYSICS_LAYERS.get(existing, existing) if isinstance(existing, str) else None
            if mapped:
                collider["layer"] = mapped
            else:
                collider.pop("layer", None)


def migrate_input_bindings(bindings: dict) -> None:
    """Axis 'use_*' switches became the 'sources' list; the context a player's input is read in left the file for the
    Player component."""
    bindings.pop("active_context", None)
    for context in bindings.get("contexts", {}).values():
        for axis in context.get("axes", {}).values():
            for name in ("move_axis_x", "move_axis_y", "left_trigger", "right_trigger", "left_stick_x", "left_stick_y"):
                if axis.pop(f"use_{name}", False):
                    axis.setdefault("sources", []).append(name.title().replace("_", ""))


STEPS = [
    check_schema_version,
    rename_fields,
    rename_values,
    migrate_collider_layers,
    migrate_interactable_actions,
]


# Kept until the gitignored content/local MMD scenes made before SequencePlayer have been migrated.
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


def migrate(path: Path, backup_directory: Path) -> bool:
    text = path.read_text(encoding="utf-8")
    scene = json.loads(text)
    before = json.dumps(scene, sort_keys=True)
    is_input_bindings = path.name == INPUT_BINDINGS_NAME
    for step in [migrate_input_bindings] if is_input_bindings else STEPS:
        step(scene)
    sequences = {} if is_input_bindings else timeline_sequences(scene, path)
    if json.dumps(scene, sort_keys=True) == before:
        return False
    for sequence_path, sequence in sequences.items():
        text = to_canonical_text(sequence)
        if sequence_path.exists() and sequence_path.read_text(encoding="utf-8") != text:
            raise ValueError(f"{sequence_path} exists with other content; move it away and migrate again")
    for sequence_path, sequence in sequences.items():
        sequence_path.parent.mkdir(parents=True, exist_ok=True)
        sequence_path.write_text(to_canonical_text(sequence), encoding="utf-8", newline="\n")
    absolute = path.resolve()
    relative = absolute.relative_to(ROOT) if absolute.is_relative_to(ROOT) else Path(absolute.name)
    backup = backup_directory / relative
    backup.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(path, backup)
    path.write_text(to_canonical_text(scene), encoding="utf-8", newline="\n")
    return True


def main(argv: list[str]) -> int:
    if not argv:
        print(__doc__)
        return 2
    backup_directory = BACKUP_ROOT / time.strftime("%Y%m%d_%H%M%S")
    changed = 0
    for arg in argv:
        root = Path(arg)
        patterns = ("*.scene.json", "*.prefab.json", INPUT_BINDINGS_NAME)
        files = sorted(path for pattern in patterns for path in root.rglob(pattern)) if root.is_dir() else [root]
        for path in files:
            try:
                migrated = migrate(path, backup_directory)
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
