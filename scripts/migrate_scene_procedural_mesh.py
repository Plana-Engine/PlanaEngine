#!/usr/bin/env python3
"""Replace the removed `ProceduralMesh` component with `StaticMesh` built-in primitives in .scene.json files.

Box, sphere and plane are now built-in engine meshes that `StaticMesh` names by key
(`engine://primitives/box`, `engine://primitives/sphere`, `engine://primitives/plane`). The old checker texture
is the built-in `engine://materials/checker` material; a primitive with no material override uses the default
solid material. The engine no longer knows `ProceduralMesh` and rejects scenes that still carry it.

Field mapping (missing old fields take the old defaults):
  shape: Box | Sphere | Plane          -> mesh_asset_path: engine://primitives/<shape>
  use_checker_texture: true (default)  -> material_override_path: engine://materials/checker
  use_checker_texture: false           -> material_override_path: ""
  tint_color, uv_scale, visible, wireframe_debug -> same fields
  (new) cast_shadows: true, shading_override: FromMaterial

Migrated files are rewritten in the canonical JSON layout (scripts/format_json.py).

Usage:
  python scripts/migrate_scene_procedural_mesh.py <scene.json | directory> [...]
  python scripts/migrate_scene_procedural_mesh.py content/local/scenes
  python scripts/migrate_scene_procedural_mesh.py --check content games   # exit 1 if anything needs migrating
"""

import json
import os
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from format_json import to_canonical_text  # noqa: E402

OLD_COMPONENT = "ProceduralMesh"
NEW_COMPONENT = "StaticMesh"
SHAPE_PATHS = {
    "Box": "engine://primitives/box",
    "Sphere": "engine://primitives/sphere",
    "Plane": "engine://primitives/plane",
}
CHECKER_MATERIAL = "engine://materials/checker"


def to_static_mesh(old):
    shape = old.get("shape", "Box")
    if shape not in SHAPE_PATHS:
        raise ValueError(f"unknown ProceduralMesh shape '{shape}'")
    return {
        "cast_shadows": True,
        "material_override_path": CHECKER_MATERIAL if old.get("use_checker_texture", True) else "",
        "mesh_asset_path": SHAPE_PATHS[shape],
        "shading_override": "FromMaterial",
        "tint_color": old.get("tint_color", [1.0, 1.0, 1.0, 1.0]),
        "uv_scale": old.get("uv_scale", [1.0, 1.0]),
        "visible": old.get("visible", True),
        "wireframe_debug": old.get("wireframe_debug", False),
    }


def migrate_node(node, where):
    """Converts every `components` object below node. Returns the converted component count."""
    changed = 0
    if isinstance(node, dict):
        components = node.get("components")
        if isinstance(components, dict) and isinstance(components.get(OLD_COMPONENT), dict):
            if NEW_COMPONENT in components:
                raise ValueError(f"{where}: entity has both ProceduralMesh and StaticMesh; split it by hand")
            components[NEW_COMPONENT] = to_static_mesh(components.pop(OLD_COMPONENT))
            changed += 1
        for key, value in node.items():
            changed += migrate_node(value, where)
    elif isinstance(node, list):
        for value in node:
            changed += migrate_node(value, where)
    return changed


def migrate_text(text, where="<text>"):
    """Returns (new_text, converted_component_count)."""
    if f'"{OLD_COMPONENT}"' not in text:
        return text, 0
    root = json.loads(text)
    changed = migrate_node(root, where)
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
            print(f"needs migration: {path} ({changed} ProceduralMesh components)")
            continue
        with open(path, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(new_text)
        print(f"migrated: {path} ({changed} ProceduralMesh components)")
    if errors > 0 or (check and pending > 0):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
