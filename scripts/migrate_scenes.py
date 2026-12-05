#!/usr/bin/env python3
"""Rewrite old scene files to the current format, after saving a backup.

CI never sees the gitignored scenes under content/local/, so a format change cannot update them in its own commit.
scripts/smoke_scenes.ps1 (which scripts/build.ps1 runs after every build) calls this on each local scene that no longer
loads. This is the only scene migrator: a change that renames or removes a reflected field, or changes the scene format
in another way, adds its step here in the same commit and never deletes it.

    python scripts/migrate_scenes.py content/local/scenes
    python scripts/migrate_scenes.py path/to/file.scene.json
"""

from __future__ import annotations

import json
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


# Run in order on every scene; a step leaves scenes that are already current unchanged.
STEPS = [rename_fields, rename_values]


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
                if migrate(path, backup_dir):
                    print(f"migrated {path}")
                    changed += 1
            except (OSError, ValueError) as error:
                print(f"skipped {path}: {error}", file=sys.stderr)
    if changed:
        print(f"{changed} file(s) migrated, originals in {backup_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
