#!/usr/bin/env python3
"""Rewrite old scene, prefab, model cook.json and input binding files to the current format, after saving a backup, and
rename old .cook.json files to <file>.cook.json (hero.cook.json to hero.glb.cook.json).

CI never sees the gitignored scenes under content/local/, so a format change cannot update them in its own commit.
scripts/dev/smoke_scenes.ps1 (which scripts/dev/build.ps1 runs after every build) calls this on each local scene that no
longer loads. This is the only scene migrator: a change that renames or removes a reflected field, or changes the scene
format in another way, adds its step here in the same commit. A step is deleted once every committed file has passed it
and no uncommitted old file is left.

    python scripts/content/migrate_scenes.py content/local
    python scripts/content/migrate_scenes.py path/to/file.scene.json
    python scripts/content/migrate_scenes.py content/local/models   (then cook those models again)
"""

from __future__ import annotations

import functools
import json
import re
import shutil
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "check"))
from format_json import to_canonical_text  # noqa: E402

INPUT_BINDINGS_NAME = "input_bindings.json"
SIDECAR_SUFFIX = ".cook.json"
SIDECAR_SOURCES = (".gltf", ".glb", ".vrm", ".fbx", ".png", ".jpg", ".jpeg", ".tga", ".hdr")

ROOT = Path(__file__).resolve().parents[2]
BACKUP_ROOT = ROOT / "scratch" / "scene_backups"

# {component: {old JSON key: new key, or None when the field was removed}}
RENAMED_FIELDS: dict[str, dict[str, str | None]] = {
    "Toon": {
        "shading_direct_light_scale": "light_direct_scale",
        "shading_ambient_scale": "light_ambient_scale",
        "shading_light_max_ratio": "light_max_ratio",
        "shading_ibl_flatten_blend": "light_ibl_flatten_blend",
        "shading_min_shadow_light_ratio": "light_min_shadow_ratio",
        "shading_indirect_camera_pull_blend": "light_indirect_camera_pull_blend",
        "shading_indirect_head_spherical_blend": "light_indirect_head_spherical_blend",
        "shading_indirect_max_saturation": "light_indirect_max_saturation",
        "shading_indirect_skin_saturation": "light_indirect_skin_saturation",
        "shading_indirect_min_value_ratio": "light_indirect_min_value_ratio",
        "shading_indirect_max_value_ratio": "light_indirect_max_value_ratio",
        "shading_shadow_cool_tint": None,
        "shading_shadow_cool_blend": None,
        "shading_screen_ao_strength": "light_screen_ao_strength",
        "shading_local_light_value_preserve_blend": "light_local_value_preserve_blend",
        "shading_sss_tint": "skin_glow_tint",
        "shading_sss_strength": "skin_glow_strength",
        "shading_rim_enabled": "rim_enabled",
        "shading_rim_color": "rim_color",
        "shading_rim_strength": "rim_strength",
        "shading_rim_width_pixels": "rim_width_pixels",
        "shading_rim_depth_threshold_m": "rim_depth_threshold_m",
        "shading_rim_shadow_side_scale": "rim_shadow_side_scale",
        "shading_rim_light_facing_blend": "rim_light_facing_blend",
        "shading_rim_fresnel_exponent": "rim_fresnel_exponent",
        "shading_rim_dark_strength": "rim_dark_strength",
        "shading_face_sdf_softness_ratio": "face_sdf_softness_ratio",
        "shading_face_spherical_normal_blend": "face_spherical_normal_blend",
        "shading_face_center_height_m": "face_center_height_m",
        "shading_face_radius_m": "face_radius_m",
        "shading_face_nose_line_strength": "face_nose_line_strength",
        "shading_hair_shadow_enabled": "bangs_shadow_enabled",
        "shading_hair_shadow_offset_pixels": "bangs_shadow_offset_pixels",
        "shading_hair_shadow_strength": "bangs_shadow_strength",
        "shading_hair_shadow_max_depth_m": "bangs_shadow_max_depth_m",
        "shading_hair_specular_strength": "hair_shine_strength",
        "shading_hair_specular_exponent": "hair_shine_exponent",
        "shading_hair_specular_shift_ratio": "hair_shine_shift_ratio",
        "shading_hair_spherical_blend": "hair_shine_spherical_blend",
        "shading_hair_secondary_strength": "hair_shine_secondary_strength",
        "shading_hair_secondary_exponent": "hair_shine_secondary_exponent",
        "shading_hair_secondary_shift_ratio": "hair_shine_secondary_shift_ratio",
        "shading_hair_view_lock_blend": "hair_shine_view_lock_blend",
        "shading_eye_parallax_depth_uv": "eyes_parallax_depth_uv",
        "shading_eye_highlight_strength": "eyes_highlight_strength",
        "shading_eye_highlight_exponent": "eyes_highlight_exponent",
        "shading_eye_always_lit_ratio": "eyes_always_lit_ratio",
        "shading_see_through_enabled": "eyes_through_hair_enabled",
        "shading_see_through_brow_opacity": "eyes_through_hair_brow_opacity",
        "shading_see_through_eye_opacity": "eyes_through_hair_eye_opacity",
        "shading_see_through_max_depth_m": "eyes_through_hair_max_depth_m",
        "shading_see_through_horizontal_angle_deg": "eyes_through_hair_horizontal_angle_deg",
        "shading_see_through_vertical_angle_deg": "eyes_through_hair_vertical_angle_deg",
        "shading_specular_strength": "shine_specular_strength",
        "shading_mat_cap_strength": "shine_mat_cap_strength",
        "shading_mat_cap_shadow_scale": "shine_mat_cap_shadow_scale",
        "shading_fabric_sheen_strength": "shine_fabric_sheen_strength",
        "shading_fabric_rim_darkening_strength": "shine_fabric_rim_darkening_strength",
        "shading_outline_enabled": "outline_enabled",
        "shading_outline_width_pixels": "outline_width_pixels",
        "shading_outline_max_width_m": "outline_max_width_m",
        "shading_outline_fade_start_m": "outline_fade_start_m",
        "shading_outline_fade_length_m": "outline_fade_length_m",
        "shading_outline_depth_bias_ndc": "outline_depth_bias_ndc",
        "shading_outline_flatten_view_zblend": "outline_flatten_view_zblend",
        "shading_outline_dark_tint": "outline_tint",
        "ramp_default_shadow_threshold_ratio": "other_first_shade_amount_ratio",
        "ramp_default_shadow_softness_ratio": "other_first_shade_softness_ratio",
        "ramp_default_deep_shadow_threshold_ratio": "other_second_shade_amount_ratio",
        "ramp_default_deep_shadow_softness_ratio": "other_second_shade_softness_ratio",
        "ramp_default_shadow_tint": "other_first_shade_tint",
        "ramp_default_deep_shadow_tint": "other_second_shade_tint",
        "ramp_skin_shadow_threshold_ratio": "skin_first_shade_amount_ratio",
        "ramp_skin_shadow_softness_ratio": "skin_first_shade_softness_ratio",
        "ramp_skin_deep_shadow_threshold_ratio": "skin_second_shade_amount_ratio",
        "ramp_skin_deep_shadow_softness_ratio": "skin_second_shade_softness_ratio",
        "ramp_skin_shadow_tint": "skin_first_shade_tint",
        "ramp_skin_deep_shadow_tint": "skin_second_shade_tint",
        "ramp_hair_shadow_threshold_ratio": "hair_first_shade_amount_ratio",
        "ramp_hair_shadow_softness_ratio": "hair_first_shade_softness_ratio",
        "ramp_hair_deep_shadow_threshold_ratio": "hair_second_shade_amount_ratio",
        "ramp_hair_deep_shadow_softness_ratio": "hair_second_shade_softness_ratio",
        "ramp_hair_shadow_tint": "hair_first_shade_tint",
        "ramp_hair_deep_shadow_tint": "hair_second_shade_tint",
        "ramp_cloth_shadow_threshold_ratio": "cloth_first_shade_amount_ratio",
        "ramp_cloth_shadow_softness_ratio": "cloth_first_shade_softness_ratio",
        "ramp_cloth_deep_shadow_threshold_ratio": "cloth_second_shade_amount_ratio",
        "ramp_cloth_deep_shadow_softness_ratio": "cloth_second_shade_softness_ratio",
        "ramp_cloth_shadow_tint": "cloth_first_shade_tint",
        "ramp_cloth_deep_shadow_tint": "cloth_second_shade_tint",
        "ramp_metal_shadow_threshold_ratio": "metal_first_shade_amount_ratio",
        "ramp_metal_shadow_softness_ratio": "metal_first_shade_softness_ratio",
        "ramp_metal_deep_shadow_threshold_ratio": "metal_second_shade_amount_ratio",
        "ramp_metal_deep_shadow_softness_ratio": "metal_second_shade_softness_ratio",
        "ramp_metal_shadow_tint": "metal_first_shade_tint",
        "ramp_metal_deep_shadow_tint": "metal_second_shade_tint",
    },
}

REMOVED_COMPONENTS = (
    "CrouchPose",
    "FootLock",
    "FootPlacement",
    "LandingAbsorption",
    "LocomotionLean",
    "StrideWarping",
)

# {component: {JSON key: {old enum value: new value}}}
RENAMED_VALUES: dict[str, dict[str, dict[str, str]]] = {}


def drop_removed_components(scene: dict) -> None:
    for entity in scene.get("entities", []):
        for component in REMOVED_COMPONENTS:
            entity.get("components", {}).pop(component, None)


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


def check_schema_version(scene: dict) -> None:
    """Every older schema_version has been migrated away; a file still on one is reported, not guessed at."""
    version = scene.get("schema_version", CURRENT_SCHEMA_VERSION)
    if version != CURRENT_SCHEMA_VERSION:
        raise ValueError(
            f"scene schema_version {version!r} is not {CURRENT_SCHEMA_VERSION}; its migration steps were deleted"
        )


def migrate_input_bindings(bindings: dict) -> None:
    """Axis 'use_*' switches became the 'sources' list; the context a player's input is read in left the file for the
    Player component."""
    bindings.pop("active_context", None)
    for context in bindings.get("contexts", {}).values():
        for axis in context.get("axes", {}).values():
            for name in ("move_axis_x", "move_axis_y", "left_trigger", "right_trigger", "left_stick_x", "left_stick_y"):
                if axis.pop(f"use_{name}", False):
                    axis.setdefault("sources", []).append(name.title().replace("_", ""))


def migrate_cook_sidecar(sidecar: dict) -> None:
    """The four numbers of 'toon_params' became fields of their own."""
    names = ("outline_width_scale", "rim_scale", "specular_scale", "shadow_scale")
    for rule in sidecar.get("materials", []):
        for name, value in zip(names, rule.pop("toon_params", []), strict=False):
            if value != 1.0:
                rule.setdefault(name, value)


MODEL_PART = r"/(?:mesh_|anim_|mat_|tex_|orm_mat_|skeleton|avatar)"


@functools.cache
def cooked_paths(content: Path, root: str) -> tuple[re.Pattern[str], dict[str, str]]:
    """A pattern of the old paths of the cooked files in `content`, which left the extension out, and the new ones."""
    renamed = {}
    models = set()
    for file in content.rglob("*"):
        relative = file.relative_to(content).as_posix()
        match = re.fullmatch(
            r"(.+?)(\.material\.json|\.water\.json|\.(?:gltf|glb|vrm|fbx|png|jpg|jpeg|tga|hdr|ies|mp4|mov|webm|mkv))",
            relative,
        )
        if match is None or relative.startswith(("local/", "cooked/")):
            continue
        old = match[1]
        folder, _, name = old.rpartition("/")
        if root == "engine://" and folder.startswith(("models/", "editor/models/", "skies/")):
            if folder.rpartition("/")[2] != name:
                continue
            old = folder
        renamed[root + old] = root + relative
        if match[2] in (".gltf", ".glb", ".vrm", ".fbx", ".water.json"):
            models.add(root + old)
    parts = [
        re.escape(old) + (f"(?={MODEL_PART}|/surface|(?![\\w./-]))" if old in models else r"(?![\w./-])")
        for old in sorted(renamed, key=len, reverse=True)
    ]
    return re.compile("|".join(parts) or r"(?!)"), renamed


def name_files_with_extension(value: object, contents: list[tuple[Path, str]]) -> object:
    """A cooked asset's path is its file's own path: engine://decals/arrow became engine://decals/arrow.png."""
    if isinstance(value, dict):
        return {key: name_files_with_extension(item, contents) for key, item in value.items()}
    if isinstance(value, list):
        return [name_files_with_extension(item, contents) for item in value]
    if isinstance(value, str):
        for content, root in contents:
            pattern, renamed = cooked_paths(content, root)
            value = pattern.sub(lambda match, names=renamed: names[match[0]], value)
    return value


def contents_of(path: Path) -> list[tuple[Path, str]]:
    """The content folders the paths in the file name: the engine's, and the game's that holds the file."""
    found = [(ROOT / "content", "engine://")]
    for folder in path.resolve().parents:
        if folder.name == "content" and folder != ROOT / "content":
            found.append((folder, "game://"))
            break
    return found


def name_sidecar_after_its_file(sidecar: Path) -> Path | None:
    """The new path of a .cook.json that left out the extension of the model or image it describes."""
    described = sidecar.name.removesuffix(SIDECAR_SUFFIX)
    if (sidecar.parent / described).exists():
        return None
    files = [
        file for file in sidecar.parent.iterdir() if file.stem == described and file.suffix.lower() in SIDECAR_SOURCES
    ]
    if len(files) != 1:
        raise ValueError(f"it describes one of {sorted(file.name for file in files)}; name it <file>{SIDECAR_SUFFIX}")
    renamed = sidecar.with_name(files[0].name + SIDECAR_SUFFIX)
    if renamed.exists():
        raise ValueError(f"{renamed.name} is there already")
    return sidecar.rename(renamed)


STEPS = [
    check_schema_version,
    drop_removed_components,
    rename_fields,
    rename_values,
]


def migrate(path: Path, backup_directory: Path) -> bool:
    text = path.read_text(encoding="utf-8")
    scene = json.loads(text)
    before = json.dumps(scene, sort_keys=True)
    steps = STEPS
    if path.name == INPUT_BINDINGS_NAME:
        steps = [migrate_input_bindings]
    elif path.name.endswith(SIDECAR_SUFFIX):
        steps = [migrate_cook_sidecar]
    for step in steps:
        step(scene)
    scene = name_files_with_extension(scene, contents_of(path))
    if json.dumps(scene, sort_keys=True) == before:
        return False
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
        for sidecar in sorted(root.rglob(f"*{SIDECAR_SUFFIX}")):
            try:
                if renamed := name_sidecar_after_its_file(sidecar):
                    print(f"renamed {sidecar} to {renamed.name}")
            except (OSError, ValueError) as error:
                print(f"skipped {sidecar}: {error}", file=sys.stderr)
        patterns = ("*.scene.json", "*.prefab.json", f"*{SIDECAR_SUFFIX}", INPUT_BINDINGS_NAME)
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
