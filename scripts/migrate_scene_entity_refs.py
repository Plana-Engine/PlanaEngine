#!/usr/bin/env python3
"""Turn old uuid-or-name entity links into one saved Uuid field in .scene.json files.

Cross-entity links are saved only as the linked entity's Uuid (world::EntityRef, AGENTS.md rule 9). These
components used to accept `<x>_entity_uuid` or, as a fallback, `<x>_entity_name`; each now has a single
EntityRef field and rejects scenes that still carry the old keys:
  VehicleWheelVisual: vehicle_entity_uuid / vehicle_entity_name -> vehicle
  ThirdPersonCamera:  target_entity_uuid / target_entity_name   -> target
  SocketAttachment:   target_entity_uuid / target_entity_name   -> target
  SkeletalMesh:       master_pose_entity_uuid                   -> master_pose
A name is looked up among the scene's own entities (the first entity with that name, as the engine did).
Rewritten files are written in the canonical JSON layout (scripts/format_json.py).

Usage:
  python scripts/migrate_scene_entity_refs.py <scene.json | directory> [...]
  python scripts/migrate_scene_entity_refs.py content/local/scenes
  python scripts/migrate_scene_entity_refs.py --check content/scenes   # exit 1 if anything needs migrating
"""

import json
import os
import sys

sys.dont_write_bytecode = True
sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from format_json import to_canonical_text  # noqa: E402

ZERO_UUID = "00000000-0000-0000-0000-000000000000"
# (component, old uuid key, old name key, new EntityRef key)
LINKS = (
    ("VehicleWheelVisual", "vehicle_entity_uuid", "vehicle_entity_name", "vehicle"),
    ("ThirdPersonCamera", "target_entity_uuid", "target_entity_name", "target"),
    ("SocketAttachment", "target_entity_uuid", "target_entity_name", "target"),
    ("SkeletalMesh", "master_pose_entity_uuid", None, "master_pose"),
)


def migrate_root(root):
    """Migrates the parsed scene in place. Returns (changed_component_count, error_messages)."""
    first_uuid_by_name = {}
    for entity in root.get("entities", []):
        name = entity.get("name")
        if name and name not in first_uuid_by_name and entity.get("uuid"):
            first_uuid_by_name[name] = entity["uuid"]

    changed = 0
    errors = []
    for entity in root.get("entities", []):
        for component_name, old_uuid_key, old_name_key, new_key in LINKS:
            component = entity.get("components", {}).get(component_name)
            if not isinstance(component, dict) or (old_uuid_key not in component and old_name_key not in component):
                continue
            changed += 1
            uuid = component.pop(old_uuid_key, ZERO_UUID) or ZERO_UUID
            name = component.pop(old_name_key, "") if old_name_key else ""
            if uuid == ZERO_UUID and name:
                uuid = first_uuid_by_name.get(name, ZERO_UUID)
                if uuid == ZERO_UUID:
                    errors.append(
                        f"entity '{entity.get('name', '')}' {component_name}: no entity named '{name}' in this scene"
                    )
            if uuid != ZERO_UUID and new_key not in component:
                component[new_key] = uuid
    return changed, errors


def iter_scene_files(paths):
    for path in paths:
        if os.path.isdir(path):
            for dirpath, _dirnames, filenames in os.walk(path):
                for name in sorted(filenames):
                    if name.endswith(".scene.json"):
                        yield os.path.join(dirpath, name)
        else:
            yield path


def main(argv):
    check = "--check" in argv
    paths = [arg for arg in argv if arg != "--check"]
    if not paths:
        print(__doc__)
        return 2
    pending = 0
    failed = False
    for path in iter_scene_files(paths):
        with open(path, encoding="utf-8") as handle:
            root = json.load(handle)
        changed, errors = migrate_root(root)
        for message in errors:
            print(f"warning: {path}: {message} (link left unset)")
        if changed == 0:
            continue
        pending += 1
        if check:
            print(f"needs migration: {path} ({changed} components)")
            continue
        with open(path, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(to_canonical_text(root))
        print(f"migrated: {path} ({changed} components)")
        failed = failed or bool(errors)
    if check and pending > 0:
        return 1
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
