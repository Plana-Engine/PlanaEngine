#!/usr/bin/env python3
"""Rewrite old scene, prefab and input binding files to the current format, after saving a backup, and rename old
.cook.json files to <file>.cook.json (hero.cook.json to hero.glb.cook.json).

CI never sees the gitignored scenes under content/local/, so a format change cannot update them in its own commit.
scripts/dev/smoke_scenes.ps1 (which scripts/dev/build.ps1 runs after every build) calls this on each local scene that no
longer loads. This is the only scene migrator: a change that renames or removes a reflected field, or changes the scene
format in another way, adds its step here in the same commit. A step is deleted once every committed file has passed it
and no uncommitted old file is left.

    python scripts/content/migrate_scenes.py content/local
    python scripts/content/migrate_scenes.py path/to/file.scene.json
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

RENAMED_COMPONENTS = {"InteractorAffordances": "InteractorOverrides", "UiClip": "UiAnimation"}

# {component: {old JSON key at any depth: new key, or None when the field was removed}}
RENAMED_FIELDS: dict[str, dict[str, str | None]] = {
    "CharacterController": {
        "crouch_capsule_half_height_m": "crouch_cylinder_half_height_m",
        "standing_capsule_half_height_m": "standing_cylinder_half_height_m",
    },
    "Collider": {"half_height_m": "cylinder_half_height_m"},
    "Interactable": {"one_taker_per_tick": "once_per_tick"},
    "Interactor": {"cycle_action": "cycle_input_action"},
    "LightFlicker": {"swing_ratio": "brightness_swing_ratio"},
    "LookAtIk": {"target_world": "target_world_position"},
    "Ragdoll": {
        "hip_cone_deg": "hip_swing_limit_deg",
        "neck_cone_deg": "neck_swing_limit_deg",
        "shoulder_cone_deg": "shoulder_swing_limit_deg",
        "spine_cone_deg": "spine_swing_limit_deg",
    },
    "RigidBody": {"gravity_factor": "gravity_scale"},
    "UiAnimation": {"play_count": "replay_trigger"},
}

RENAMED_BINDING_FIELDS: dict[str, str | None] = {
    "signed_axis_response_exponent": "axis_response_exponent",
    "use_signed_axis_curve": "use_axis_response_exponent",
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


def rename_components(scene: dict) -> None:
    for entity in scene.get("entities", []):
        components = entity.get("components", {})
        for old, new in RENAMED_COMPONENTS.items():
            if old in components:
                components.setdefault(new, components.pop(old))


def rename_keys(value: object, renames: dict[str, str | None]) -> None:
    for item in value.values() if isinstance(value, dict) else value if isinstance(value, list) else ():
        rename_keys(item, renames)
    if not isinstance(value, dict):
        return
    for old_key, new_key in renames.items():
        if old_key not in value:
            continue
        item = value.pop(old_key)
        if new_key is not None:
            value.setdefault(new_key, item)


def rename_fields(scene: dict) -> None:
    for entity in scene.get("entities", []):
        for component, fields in entity.get("components", {}).items():
            rename_keys(fields, RENAMED_FIELDS.get(component, {}))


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
    rename_keys(bindings, RENAMED_BINDING_FIELDS)
    for context in bindings.get("contexts", {}).values():
        for axis in context.get("axes", {}).values():
            for name in ("move_axis_x", "move_axis_y", "left_trigger", "right_trigger", "left_stick_x", "left_stick_y"):
                if axis.pop(f"use_{name}", False):
                    axis.setdefault("sources", []).append(name.title().replace("_", ""))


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
    rename_components,
    rename_fields,
    rename_values,
]


def migrate(path: Path, backup_directory: Path) -> bool:
    text = path.read_text(encoding="utf-8")
    scene = json.loads(text)
    before = json.dumps(scene, sort_keys=True)
    for step in [migrate_input_bindings] if path.name == INPUT_BINDINGS_NAME else STEPS:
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
