#!/usr/bin/env python3
"""Move the sun's cascaded shadow map settings from `Environment` to `DirectionalLight` in .scene.json files.

Shadow settings now live on the light they belong to (`shadow_max_distance`, `shadow_normal_bias`,
`shadow_cascade_count`, `shadow_map_resolution`); `Environment` keeps the sky and look profiles. The engine
rejects scenes whose `Environment` still carries these fields.

The renderer uses the first `Environment` and the first `DirectionalLight` in entity (file) order, so the
first Environment's shadow fields move to the first DirectionalLight. Shadow fields on any other Environment
never had an effect and are dropped. A scene with shadow fields but no DirectionalLight is reported as an error
(add the sun first). Fields already set on the DirectionalLight are kept.

Migrated files are rewritten in the canonical JSON layout (scripts/format_json.py).

Usage:
  python scripts/migrate_scene_sun_shadow.py <scene.json | directory> [...]
  python scripts/migrate_scene_sun_shadow.py content/local/scenes
  python scripts/migrate_scene_sun_shadow.py --check content games   # exit 1 if anything needs migrating
"""

import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from format_json import to_canonical_text  # noqa: E402

SHADOW_FIELDS = ("shadow_max_distance", "shadow_normal_bias", "shadow_cascade_count", "shadow_map_resolution")


def iter_component_maps(node):
    """Yields every `components` object below node, in document order."""
    if isinstance(node, dict):
        components = node.get("components")
        if isinstance(components, dict):
            yield components
        for value in node.values():
            yield from iter_component_maps(value)
    elif isinstance(node, list):
        for value in node:
            yield from iter_component_maps(value)


def migrate_root(root, where):
    """Moves shadow fields in place. Returns the number of moved or dropped fields."""
    component_maps = list(iter_component_maps(root))
    environments = [c["Environment"] for c in component_maps if isinstance(c.get("Environment"), dict)]
    suns = [c["DirectionalLight"] for c in component_maps if isinstance(c.get("DirectionalLight"), dict)]
    changed = 0
    for index, env in enumerate(environments):
        moved = {key: env.pop(key) for key in SHADOW_FIELDS if key in env}
        if not moved:
            continue
        changed += len(moved)
        if index != 0:
            continue
        if not suns:
            raise ValueError(f"{where}: Environment has shadow settings but the scene has no DirectionalLight")
        for key, value in moved.items():
            suns[0].setdefault(key, value)
    return changed


def migrate_text(text, where="<text>"):
    """Returns (new_text, changed_field_count)."""
    if not any(f'"{key}"' in text for key in SHADOW_FIELDS):
        return text, 0
    root = json.loads(text)
    changed = migrate_root(root, where)
    if changed == 0:
        return text, 0
    return to_canonical_text(root), changed


def iter_scene_files(paths):
    for path in paths:
        if os.path.isdir(path):
            for dirpath, _dirnames, filenames in os.walk(path):
                for name in sorted(filenames):
                    if name.endswith(".json"):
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
    errors = 0
    for path in iter_scene_files(paths):
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
        try:
            new_text, changed = migrate_text(text, path)
        except (ValueError, json.JSONDecodeError) as err:
            print(f"error: {path}: {err}")
            errors += 1
            continue
        if changed == 0:
            continue
        pending += 1
        if check:
            print(f"needs migration: {path} ({changed} shadow fields)")
            continue
        with open(path, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(new_text)
        print(f"migrated: {path} ({changed} shadow fields)")
    if errors > 0 or (check and pending > 0):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
