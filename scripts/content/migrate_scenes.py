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

ROOT = Path(__file__).resolve().parents[2]
BACKUP_ROOT = ROOT / "scratch" / "scene_backups"

# {component: {old JSON key: new key, or None when the field was removed}}
RENAMED_FIELDS: dict[str, dict[str, str | None]] = {}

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


STEPS = [
    check_schema_version,
    rename_fields,
    rename_values,
]


def migrate(path: Path, backup_directory: Path) -> bool:
    text = path.read_text(encoding="utf-8")
    scene = json.loads(text)
    before = json.dumps(scene, sort_keys=True)
    is_input_bindings = path.name == INPUT_BINDINGS_NAME
    for step in [migrate_input_bindings] if is_input_bindings else STEPS:
        step(scene)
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
