#!/usr/bin/env python3
"""Upgrade .scene.json files from schema_version 1 to 2 (cameras face +Z).

Engine axis convention (AGENTS.md): right-handed, +Y up, every entity faces local +Z, local -X is its
right, meters. Schema v1 stored camera rotations with the old -Z camera forward, so each Camera entity's
rotation is turned 180 degrees about its own +Y axis (q' = q * (0, 0, 1, 0) in [w, x, y, z]), which keeps
the exact same view. Non-camera entities are untouched. Only the edited numbers change; the rest of the
file keeps its formatting.

Usage:
  python scripts/migrate_scene_camera_forward.py <scene.json | directory> [...]
  python scripts/migrate_scene_camera_forward.py content/local/scenes
  python scripts/migrate_scene_camera_forward.py --check content/scenes   # exit 1 if anything needs migrating
"""

import json
import os
import re
import sys

TARGET_VERSION = 2
ZERO_UUID = "00000000-0000-0000-0000-000000000000"


def turn_about_local_y(quat):
    """[w, x, y, z] * (w=0, x=0, y=1, z=0) -> [-y, -z, w, x]."""
    w, x, y, z = quat
    return [-y, -z, w, x]


def fmt(value):
    if value == 0.0:
        return "0.0"
    return repr(float(value))


def replace_array(text, start, key, new_values):
    """Replace the first `"key": [...]` at or after `start`, keeping single- or multi-line layout."""
    pattern = re.compile(r'("' + re.escape(key) + r'"\s*:\s*\[)([^\]]*)(\])', re.S)
    match = pattern.search(text, start)
    if match is None:
        return None
    body = match.group(2)
    tokens = re.findall(r"-?[0-9][0-9eE+\-.]*", body)
    if len(tokens) != 4:
        return None
    # Reuse the original separators so the layout (one line or one number per line) is preserved.
    parts = re.split(r"-?[0-9][0-9eE+\-.]*", body)
    rebuilt = parts[0]
    for idx, value in enumerate(new_values):
        rebuilt += fmt(value) + parts[idx + 1]
    return text[: match.start(2)] + rebuilt + text[match.end(2) :]


def migrate_text(text):
    """Returns (new_text, changed_camera_count) or raises ValueError."""
    root = json.loads(text)
    version = root.get("schema_version")
    if version == TARGET_VERSION:
        return text, 0
    if version not in (None, 1):
        raise ValueError(f"unsupported schema_version {version}")

    needs_rewrite = version is None
    cameras = 0
    for entity in root.get("entities", []):
        components = entity.get("components", {})
        if "Camera" not in components:
            continue
        cameras += 1
        stored_keys = set(components.get("Transform", {}).keys())
        transform = components.setdefault("Transform", {})
        parented = transform.get("parent_uuid", ZERO_UUID) not in ("", ZERO_UUID)
        keys = ["rotation"] + (["local_rotation"] if parented else [])
        for key in keys:
            old = transform.get(key, [1.0, 0.0, 0.0, 0.0])
            new = turn_about_local_y([float(c) for c in old])
            transform[key] = new
            if needs_rewrite or key not in stored_keys:
                needs_rewrite = True
                continue
            anchor = text.find('"' + entity["uuid"] + '"') if "uuid" in entity else -1
            if anchor < 0:
                needs_rewrite = True
                continue
            # Search within this entity's Transform object (after the uuid, then after "Transform").
            transform_at = text.find('"Transform"', anchor)
            if transform_at < 0:
                needs_rewrite = True
                continue
            patched = replace_array(text, transform_at, key, new)
            if patched is None:
                needs_rewrite = True
                continue
            text = patched

    root["schema_version"] = TARGET_VERSION
    if needs_rewrite:
        return json.dumps(root, indent=2) + "\n", cameras

    bumped, count = re.subn(r'("schema_version"\s*:\s*)1\b', r"\g<1>" + str(TARGET_VERSION), text, count=1)
    if count != 1:
        return json.dumps(root, indent=2) + "\n", cameras
    # Safety net: the textual edit must equal the structural one.
    if json.loads(bumped) != root:
        return json.dumps(root, indent=2) + "\n", cameras
    return bumped, cameras


def iter_scene_files(paths):
    for path in paths:
        if os.path.isdir(path):
            for dirpath, _dirs, files in os.walk(path):
                for name in sorted(files):
                    if name.endswith(".scene.json"):
                        yield os.path.join(dirpath, name)
        else:
            yield path


def main(argv):
    check_only = "--check" in argv
    paths = [a for a in argv if a != "--check"]
    if not paths:
        print(__doc__)
        return 2
    pending = 0
    for path in iter_scene_files(paths):
        with open(path, "r", encoding="utf-8") as handle:
            original = handle.read()
        try:
            migrated, cameras = migrate_text(original)
        except (ValueError, json.JSONDecodeError) as err:
            print(f"[migrate_scene_camera_forward] SKIP {path}: {err}")
            continue
        if migrated == original:
            continue
        pending += 1
        if check_only:
            print(f"[migrate_scene_camera_forward] needs migration: {path}")
            continue
        with open(path, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(migrated)
        print(f"[migrate_scene_camera_forward] upgraded {path} to schema_version {TARGET_VERSION} ({cameras} camera(s))")
    return 1 if (check_only and pending) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
