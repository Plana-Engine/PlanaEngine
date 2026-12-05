#!/usr/bin/env python3
"""Rewrite old scene files to the current format, after saving a backup.

CI never sees the gitignored scenes under content/local/, so a format change cannot update them in its own commit.
scripts/smoke_scenes.ps1 (which scripts/build.ps1 runs after every build) calls this on each local scene that no longer
loads. This is the only scene migrator: a change that renames or removes a reflected field, or changes the scene format
in another way, adds its step here in the same commit and never deletes it.

    python scripts/migrate_scenes.py content/local/scenes
    python scripts/migrate_scenes.py path/to/file.scene.json
    python scripts/migrate_scenes.py path/to/build_my_scenes.py   (asset fields written as literals in a generator)

A generator that builds asset keys some other way (variables, f-strings) is not rewritten: check it by hand.
"""

from __future__ import annotations

import json
import re
import shutil
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from format_json import to_canonical_text  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
BACKUP_ROOT = ROOT / "scratch" / "scene_backups"

# Component -> {old key: new key, or None when the field was removed}.
RENAMED_FIELDS: dict[str, dict[str, str | None]] = {
    "Animator": {
        "anim_graph_profile": "animation_graph_profile",
        "current_time_seconds": "current_time_sec",
        "idle_clip_path": None,
        "jump_clip_path": None,
        "run_clip_path": None,
        "run_reference_speed_mps": None,
        "state_blend_duration": None,
        "transition_mode": None,
        "walk_clip_path": None,
        "walk_reference_speed_mps": None,
    },
    "Camera": {
        "focus_target_uuid": "focus_target",
    },
    "Timeline": {
        "audio_offset_seconds": "audio_offset_sec",
    },
}

# Component -> {current field key: {old value: new value}}.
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


CURRENT_SCHEMA_VERSION = 3  # world::SceneSerializer::CurrentSchemaVersion
LIGHT_COMPONENTS = ("DirectionalLight", "PointLight", "SpotLight", "Environment")


def set_current_schema_version(scene: dict) -> None:
    """A scene without schema_version, or a v1/v2 scene whose meaning did not change, becomes v3. v1 cameras faced -Z
    and v1/v2 lights had unitless values: such scenes cannot be converted and are reported."""
    version = scene.get("schema_version", CURRENT_SCHEMA_VERSION)
    if version == CURRENT_SCHEMA_VERSION:
        scene["schema_version"] = CURRENT_SCHEMA_VERSION
        return
    if not isinstance(version, int) or not 1 <= version < CURRENT_SCHEMA_VERSION:
        raise ValueError(f"unknown scene schema_version {version!r}")
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        if version < 2 and "Camera" in components:
            raise ValueError("schema_version 1 camera faces -Z; recreate the camera in a current scene")
        for light in LIGHT_COMPONENTS:
            if light in components:
                raise ValueError(
                    f"schema_version {version} {light} has unitless values; recreate it in a current scene"
                )
    scene["schema_version"] = CURRENT_SCHEMA_VERSION


# Scene fields that hold an asset key or a content path (snake_case of the reflected *Path fields).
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


# Old asset key -> new asset key, for engine content files that were renamed.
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


# Run in order on every scene; a step leaves scenes that are already current unchanged.
STEPS = [
    set_current_schema_version,
    rename_fields,
    rename_values,
    prefix_asset_keys,
    rename_asset_keys,
    free_fly_camera_flag,
]


def migrate(path: Path, backup_dir: Path) -> bool:
    text = path.read_text(encoding="utf-8")
    scene = json.loads(text)
    before = json.dumps(scene, sort_keys=True)
    for step in STEPS:
        step(scene)
    if json.dumps(scene, sort_keys=True) == before:
        return False
    absolute = path.resolve()
    relative = absolute.relative_to(ROOT) if absolute.is_relative_to(ROOT) else Path(absolute.name)
    backup = backup_dir / relative
    backup.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(path, backup)
    path.write_text(to_canonical_text(scene), encoding="utf-8", newline="\n")
    return True


def migrate_generator(path: Path, backup_dir: Path) -> bool:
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
    backup = backup_dir / relative
    backup.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(path, backup)
    with path.open("w", encoding="utf-8", newline="") as handle:
        handle.write(updated)
    return True


def main(argv: list[str]) -> int:
    if not argv:
        print(__doc__)
        return 2
    backup_dir = BACKUP_ROOT / time.strftime("%Y%m%d_%H%M%S")
    changed = 0
    for arg in argv:
        root = Path(arg)
        for path in sorted(root.rglob("*.scene.json")) if root.is_dir() else [root]:
            try:
                if (migrate_generator if path.suffix == ".py" else migrate)(path, backup_dir):
                    print(f"migrated {path}")
                    changed += 1
            except (OSError, ValueError) as error:
                print(f"skipped {path}: {error}", file=sys.stderr)
    if changed:
        print(f"{changed} file(s) migrated, originals in {backup_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
