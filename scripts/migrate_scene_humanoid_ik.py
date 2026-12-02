#!/usr/bin/env python3
"""Split the removed `HumanoidIk` component into `FootPlacement`, `LookAtIk` and `HandIk` in .scene.json files.

Each IK feature is now its own component: attaching it turns the feature on (its `enabled` field pauses it).
The engine no longer knows `HumanoidIk` or `ModularCharacter` and rejects scenes that still carry them.

Field mapping (fields missing in the old component stay missing, so the new component's defaults apply):
  enable_foot_placement: true (default) -> FootPlacement with
      foot_ray_up_margin_m -> ray_up_margin_m, foot_ray_down_margin_m -> ray_down_margin_m,
      foot_sole_height_m -> sole_height_m, foot_ik_max_speed_mps -> max_speed_mps,
      foot_ik_stride_start_speed_mps -> stride_start_speed_mps,
      foot_ik_stride_speed_range_mps -> stride_speed_range_mps,
      foot_ik_stride_weight_drop -> stride_weight_drop, foot_ik_blend_out_speed -> blend_out_speed,
      max_pelvis_drop_m, max_pelvis_raise_m, pelvis_interp_speed, knee_swivel_angle_deg -> same names
  enable_look_at: true (default false)  -> LookAtIk with
      look_at_target_world -> target_world, look_at_weight -> weight,
      look_at_max_yaw_deg -> max_yaw_deg, look_at_max_pitch_deg -> max_pitch_deg
  enable_hand_ik: true (default)        -> HandIk with
      left_hand_target_model -> left_target_model, right_hand_target_model -> right_target_model,
      left_hand_pole_model -> left_pole_model, right_hand_pole_model -> right_pole_model,
      hand_ik_weight -> weight
  ModularCharacter -> error: make one SkeletalMesh entity per part whose master_pose_entity_uuid names the body.

Migrated files are rewritten in the canonical JSON layout (scripts/format_json.py).

Usage:
  python scripts/migrate_scene_humanoid_ik.py <scene.json | directory> [...]
  python scripts/migrate_scene_humanoid_ik.py content/local/scenes
  python scripts/migrate_scene_humanoid_ik.py --check content games   # exit 1 if anything needs migrating
"""

import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from format_json import to_canonical_text  # noqa: E402

OLD_COMPONENT = "HumanoidIk"
REMOVED_MODULAR = "ModularCharacter"

FOOT_FIELDS = {
    "foot_ray_up_margin_m": "ray_up_margin_m",
    "foot_ray_down_margin_m": "ray_down_margin_m",
    "foot_sole_height_m": "sole_height_m",
    "max_pelvis_drop_m": "max_pelvis_drop_m",
    "max_pelvis_raise_m": "max_pelvis_raise_m",
    "pelvis_interp_speed": "pelvis_interp_speed",
    "knee_swivel_angle_deg": "knee_swivel_angle_deg",
    "foot_ik_max_speed_mps": "max_speed_mps",
    "foot_ik_stride_start_speed_mps": "stride_start_speed_mps",
    "foot_ik_stride_speed_range_mps": "stride_speed_range_mps",
    "foot_ik_stride_weight_drop": "stride_weight_drop",
    "foot_ik_blend_out_speed": "blend_out_speed",
}
LOOK_AT_FIELDS = {
    "look_at_target_world": "target_world",
    "look_at_weight": "weight",
    "look_at_max_yaw_deg": "max_yaw_deg",
    "look_at_max_pitch_deg": "max_pitch_deg",
}
HAND_FIELDS = {
    "left_hand_target_model": "left_target_model",
    "right_hand_target_model": "right_target_model",
    "left_hand_pole_model": "left_pole_model",
    "right_hand_pole_model": "right_pole_model",
    "hand_ik_weight": "weight",
}
FEATURES = (
    # (enable flag, enabled by default, new component, field map)
    ("enable_foot_placement", True, "FootPlacement", FOOT_FIELDS),
    ("enable_look_at", False, "LookAtIk", LOOK_AT_FIELDS),
    ("enable_hand_ik", True, "HandIk", HAND_FIELDS),
)
KNOWN_FIELDS = {flag for flag, _default, _name, _fields in FEATURES}
for _flag, _default, _name, _fields in FEATURES:
    KNOWN_FIELDS.update(_fields)


def split_humanoid_ik(old, where):
    unknown = sorted(set(old) - KNOWN_FIELDS)
    if unknown:
        raise ValueError(f"{where}: unknown HumanoidIk fields {unknown}")
    out = {}
    for flag, default, name, fields in FEATURES:
        if not old.get(flag, default):
            continue
        component = {"enabled": True}
        for old_key, new_key in fields.items():
            if old_key in old:
                component[new_key] = old[old_key]
        out[name] = component
    return out


def migrate_node(node, where):
    """Converts every `components` object below node. Returns the converted component count."""
    changed = 0
    if isinstance(node, dict):
        components = node.get("components")
        if isinstance(components, dict):
            if REMOVED_MODULAR in components:
                raise ValueError(
                    f"{where}: ModularCharacter was removed; make one SkeletalMesh entity per part with "
                    "master_pose_entity_uuid set to the body entity"
                )
            if isinstance(components.get(OLD_COMPONENT), dict):
                for name, component in split_humanoid_ik(components.pop(OLD_COMPONENT), where).items():
                    if name in components:
                        raise ValueError(f"{where}: entity already has {name}; merge it by hand")
                    components[name] = component
                changed += 1
        for value in node.values():
            changed += migrate_node(value, where)
    elif isinstance(node, list):
        for value in node:
            changed += migrate_node(value, where)
    return changed


def migrate_text(text, where="<text>"):
    """Returns (new_text, converted_component_count)."""
    if f'"{OLD_COMPONENT}"' not in text and f'"{REMOVED_MODULAR}"' not in text:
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
            print(f"needs migration: {path} ({changed} HumanoidIk components)")
            continue
        with open(path, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(new_text)
        print(f"migrated: {path} ({changed} HumanoidIk components)")
    if errors > 0 or (check and pending > 0):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
