#!/usr/bin/env python3
"""Upgrade .scene.json files from schema_version 2 to 3 (physical light units, AGENTS.md rule 20).

v2 light values were unitless multipliers of what the renderer saw. v3 stores physical units and the camera
exposure, and the runtime multiplies every light by exposure = 1 / (1.2 * 2^EV100). Picking an EV100 for the
scene and scaling every light by K = 1.2 * 2^EV100 therefore keeps the rendered image the same:

  DirectionalLight.intensity      -> illuminance_lux     = intensity * K
  PointLight/SpotLight.intensity  -> intensity_lm        = intensity * K * 4 pi   (cd = lm / 4 pi)
  Environment.ibl_intensity       -> ibl_luminance_nits  = ibl_intensity * K
  Camera                          -> exposure_ev100      = EV100

EV100 per scene: --ev100 if given; otherwise 5 (night stage) when the scene has point/spot lights or a sun
below 0.5, else 14.5 (sunny day). A scene without a camera always uses the camera default (14.5), since that
is what the runtime falls back to. Converted values keep 3 significant digits.

Usage:
  python scripts/migrate_scene_light_units.py <scene.json | directory> [...]
  python scripts/migrate_scene_light_units.py --ev100 8 content/local/scenes/my_room.scene.json
  python scripts/migrate_scene_light_units.py --check content/scenes   # exit 1 if anything needs migrating

Run scripts/migrate_scene_camera_forward.py first on schema_version 1 scenes.
"""

import json
import math
import os
import sys

sys.dont_write_bytecode = True  # no __pycache__ next to the scripts
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from format_json import to_canonical_text  # noqa: E402

SOURCE_VERSION = 2
TARGET_VERSION = 3
DEFAULT_CAMERA_EV100 = 14.5
DAY_EV100 = 14.5
NIGHT_STAGE_EV100 = 5.0
LIGHT_COMPONENTS = ("DirectionalLight", "PointLight", "SpotLight", "Environment")


def round_sig(value, digits=3):
    if value == 0.0:
        return 0.0
    magnitude = math.floor(math.log10(abs(value)))
    return float(round(value, digits - 1 - magnitude))


def pick_ev100(entities):
    for entity in entities:
        components = entity.get("components", {})
        if "PointLight" in components or "SpotLight" in components:
            return NIGHT_STAGE_EV100
        sun = components.get("DirectionalLight")
        if sun is not None and float(sun.get("intensity", 1.0)) < 0.5:
            return NIGHT_STAGE_EV100
    return DAY_EV100


def migrate_root(root, forced_ev100):
    """Returns (changed, ev100, light_count) or raises ValueError."""
    version = root.get("schema_version")
    if version == TARGET_VERSION:
        return False, None, 0
    if version != SOURCE_VERSION:
        raise ValueError(
            f"unsupported schema_version {version} (run migrate_scene_camera_forward.py first on v1 scenes)"
        )
    entities = root.get("entities", [])
    has_camera = any("Camera" in e.get("components", {}) for e in entities)
    ev100 = forced_ev100 if forced_ev100 is not None else pick_ev100(entities)
    if not has_camera:
        ev100 = DEFAULT_CAMERA_EV100
    scale = 1.2 * (2.0 ** ev100)

    lights = 0
    for entity in entities:
        components = entity.get("components", {})
        if "Camera" in components:
            components["Camera"]["exposure_ev100"] = float(ev100)
        sun = components.get("DirectionalLight")
        if sun is not None:
            sun["illuminance_lux"] = round_sig(float(sun.pop("intensity", 1.0)) * scale)
            lights += 1
        point = components.get("PointLight")
        if point is not None:
            point["intensity_lm"] = round_sig(float(point.pop("intensity", 10.0)) * scale * 4.0 * math.pi)
            lights += 1
        spot = components.get("SpotLight")
        if spot is not None:
            spot["intensity_lm"] = round_sig(float(spot.pop("intensity", 20.0)) * scale * 4.0 * math.pi)
            lights += 1
        env = components.get("Environment")
        if env is not None:
            env["ibl_luminance_nits"] = round_sig(float(env.pop("ibl_intensity", 1.0)) * scale)
    root["schema_version"] = TARGET_VERSION
    return True, ev100, lights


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
    check_only = False
    forced_ev100 = None
    paths = []
    args = iter(argv)
    for arg in args:
        if arg == "--check":
            check_only = True
        elif arg == "--ev100":
            forced_ev100 = float(next(args))
        else:
            paths.append(arg)
    if not paths:
        print(__doc__)
        return 2
    pending = 0
    for path in iter_scene_files(paths):
        with open(path, "r", encoding="utf-8") as handle:
            original = handle.read()
        try:
            root = json.loads(original)
            changed, ev100, lights = migrate_root(root, forced_ev100)
        except (ValueError, json.JSONDecodeError) as err:
            print(f"[migrate_scene_light_units] SKIP {path}: {err}")
            continue
        if not changed:
            continue
        pending += 1
        if check_only:
            print(f"[migrate_scene_light_units] needs migration: {path}")
            continue
        with open(path, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(to_canonical_text(root))
        print(
            f"[migrate_scene_light_units] upgraded {path} to schema_version {TARGET_VERSION} "
            f"(EV100 {ev100}, {lights} light(s))"
        )
    return 1 if (check_only and pending) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
