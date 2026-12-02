#!/usr/bin/env python3
"""Remove the engine's old Ragdoll `auto_trigger_on_high_impact` field from .scene.json files (M7 W2).

Hit knockdown moved from the engine into the vehicle sandbox game module (`vehicle_sandbox.ragdoll_impact`,
`PedestrianImpact` component). The engine `Ragdoll` component no longer has the field and rejects scenes
that still carry it. `true` (the old default) is simply dropped: the module adds `PedestrianImpact` to every
ragdoll entity on scene load. `false` becomes `"PedestrianImpact": {"enabled": false}` on the same entity.
Scenes that drop the field keep their formatting; run scripts/format_json.py afterwards when a
`PedestrianImpact` component was added.

Usage:
  python scripts/migrate_scene_ragdoll_impact.py <scene.json | directory> [...]
  python scripts/migrate_scene_ragdoll_impact.py content/local/scenes
  python scripts/migrate_scene_ragdoll_impact.py --check content/scenes   # exit 1 if anything needs migrating
"""

import json
import os
import re
import sys

FIELD = "auto_trigger_on_high_impact"
FIELD_LINE = re.compile(r'\n[ \t]*"' + FIELD + r'"\s*:\s*(true|false)\s*,?(?=\n)')


def migrate_text(text):
    """Returns (new_text, changed_entity_count)."""
    root = json.loads(text)
    disabled = 0
    changed = 0
    for entity in root.get("entities", []):
        components = entity.get("components", {})
        ragdoll = components.get("Ragdoll")
        if not isinstance(ragdoll, dict) or FIELD not in ragdoll:
            continue
        changed += 1
        if ragdoll.pop(FIELD) is False:
            components.setdefault("PedestrianImpact", {"enabled": False})
            disabled += 1
    if changed == 0:
        return text, 0
    if disabled > 0:
        return json.dumps(root, indent=2, ensure_ascii=False) + "\n", changed

    # Only `true` values: drop the lines so the rest of the file keeps its layout.
    def drop(match):
        return ""

    new_text = FIELD_LINE.sub(drop, text)
    # A dropped last member leaves a trailing comma on the previous line.
    new_text = re.sub(r",(\s*\n[ \t]*\})", r"\1", new_text)
    json.loads(new_text)
    return new_text, changed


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
    for path in iter_scene_files(paths):
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
        new_text, changed = migrate_text(text)
        if changed == 0:
            continue
        pending += 1
        if check:
            print(f"needs migration: {path} ({changed} ragdoll entities)")
            continue
        with open(path, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(new_text)
        print(f"migrated: {path} ({changed} ragdoll entities)")
    if check and pending > 0:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
