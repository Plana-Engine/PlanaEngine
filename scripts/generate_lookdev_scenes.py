#!/usr/bin/env python3
"""Generates the look-dev scenes: one character + the look-dev kit under three lighting presets.

Every shader / lighting / post-process change is compared before and after in these scenes (docs/LOOKDEV.md):
  lookdev_day     clear sky: sun 94,500 lux + sky 27,800 nits, EV100 14.5
  lookdev_night   street lamp (toon key spot) + cool moon fill + dark sky, EV100 5.5
  lookdev_indoor  ceiling track spot (toon key) + warm table lamp + dim bounce "sky", walls, EV100 7.0

Each scene holds the same five shot cameras (Shot_Medium, Shot_Full, Shot_Face, Shot_Feet, Shot_Kit; Shot_Medium is
primary: character from the knees up beside the kit, the framing of the day goldens).
scripts/lookdev_capture.py switches between them and captures every preset x shot in one headless run.

  lookdev_materials  background Lit PBR without a character: the PBR material kit (scripts/generate_pbr_material_kit.py:
                     rough metals, clear coat, glass, IOR, wet floor with a detail normal) in a walled courtyard under
                     the day sun, with a box reflection probe. Its own shots: Shot_Wide (primary), Shot_Floor (grazing
                     view of the wet floor, where screen-space reflections show), Shot_Metals, Shot_Specials.

Light values are physical (ARCHITECTURE 3.3). Each preset's EV100 was set by eye on the first captures (the toon
character lit by the key spot read about one stop hotter than the physical 18%-gray estimate), so the three presets
read at comparable brightness. The night moon
is stylized (8 lux; a real full moon is 0.3 lux) so the side the lamp misses still reads as moonlit.

Usage:
  python scripts/generate_lookdev_scenes.py      # committed scenes (content/scenes, public VRoid sample character)
  python scripts/generate_lookdev_scenes.py --character <cooked model key> --out-dir content/local/scenes/lookdev
      # the same scenes with a local-only character (gitignored output, AGENTS rule `local-only-content`)
"""

import argparse
import math
import os
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from generate_character_closeup_scene import look_at_quat, transform  # noqa: E402
from sample_scene_parts import mesh, normalize, stable_uuid, write_scene  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PRESETS = ("day", "night", "indoor")
SHOTS = ("Full", "Face", "Feet", "Kit", "Medium")  # index = camera uuid slot, so new shots go last
PRIMARY_SHOT = "Medium"
KIT_POSITION = (-0.62, 0.0, -0.1)  # lookdev_kit pedestal base, beside the character's left hand (screen right)
SUN_DIRECTION = [
    -0.5503027497914861,
    0.600330272499803,
    -0.5803192634164761,
]  # same sun as the character close-up scene


def uuid(preset_index, n):
    return stable_uuid(0x1700 + preset_index * 0x40, n)


def spot_lumens_from_fixture(fixture_lm, outer_deg):
    """Python twin of light_units::SpotLumensFromFixtureLumens (engine/world/include/plana/world/LightUnits.h)."""
    return round(2.0 * fixture_lm / (1.0 - math.cos(math.radians(outer_deg))), 1)


def shot_cameras(preset_index, eye_height, exposure_ev100):
    """(name, eye, target, fov) per shot; the character stands at the origin facing -Z."""
    kx, _, kz = KIT_POSITION
    shots = {
        "Full": ([-0.95, 1.05, -3.7], [-0.32, 0.82, 0.0], 30.0),
        "Face": ([-0.24, eye_height + 0.01, -0.72], [0.0, eye_height - 0.04, 0.0], 30.0),
        "Feet": ([-0.75, 0.42, -1.55], [-0.3, 0.14, 0.0], 36.0),
        "Kit": ([kx - 0.12, 1.05, kz - 1.3], [kx, 0.88, kz], 30.0),
        # Knees up, slightly from above: face, chart and balls read at 320 x 240, the pedestal top shows the balls'
        # contact shadows and the floor on the left the character's sun (CSM) shadow.
        "Medium": ([-0.75, 1.4, -2.6], [-0.33, 1.0, 0.0], 30.0),
    }
    entities = []
    for index, name in enumerate(SHOTS):
        eye, target, fov = shots[name]
        entities.append(
            {
                "name": f"Shot_{name}",
                "tag": "",
                "uuid": uuid(preset_index, index),
                "components": {
                    "Camera": {"is_active": name == PRIMARY_SHOT},
                    "Exposure": {"ev100": exposure_ev100},
                    "Projection": {"far_plane_m": 300.0, "fov_y_deg": fov, "near_plane_m": 0.05},
                    "Transform": transform(eye, look_at_quat(eye, target)),
                }
                | ({"FreeFlyCamera": {}} if name == PRIMARY_SHOT else {}),
            }
        )
    return entities


def environment(preset_index, sun_lux, sun_color, sun_direction, sky_nits, zenith, horizon, ground):
    return {
        "name": "SunAndSky",
        "tag": "Environment",
        "uuid": uuid(preset_index, 8),
        "components": {
            "DirectionalLight": {
                "color": sun_color,
                "contact_shadow_length_m": 0.15,
                "illuminance_lux": sun_lux,
                "shadow_cascade_count": 4,
                "shadow_map_resolution": 2048,
                "shadow_max_distance_m": 40.0,
                "shadow_normal_bias": 0.012,
                "sun_direction": normalize(sun_direction),
            },
            "Environment": {
                "ground_color": ground,
                "post_process_profile": "character_showcase",
                "sky_horizon_color": horizon,
                "sky_luminance_nits": sky_nits,
                "sky_zenith_color": zenith,
                "toon_profile": "default",
            },
        },
    }


def box(preset_index, n, name, position, scale, tint):
    return {
        "name": name,
        "tag": "",
        "uuid": uuid(preset_index, n),
        "components": {
            **mesh("engine://primitives/box", tint=tint + [1.0]),
            "Transform": transform(position, scale=scale),
        },
    }


def spot(preset_index, n, name, position, target, fixture_lm, inner_deg, outer_deg, color, toon_key):
    return {
        "name": name,
        "tag": "",
        "uuid": uuid(preset_index, n),
        "components": {
            "SpotLight": {
                "cast_shadows": True,
                "color": color,
                "enabled": True,
                "inner_cone_deg": inner_deg,
                "intensity_lm": spot_lumens_from_fixture(fixture_lm, outer_deg),
                "outer_cone_deg": outer_deg,
                "range_m": 12.0,
                "toon_key_light": toon_key,
                "volumetric_scale": 0.0,
            },
            "Transform": transform(position, look_at_quat(position, target)),
        },
    }


def point(preset_index, n, name, position, lumens, range_m, color):
    return {
        "name": name,
        "tag": "",
        "uuid": uuid(preset_index, n),
        "components": {
            "PointLight": {
                "cast_shadows": False,
                "color": color,
                "enabled": True,
                "intensity_lm": lumens,
                "range_m": range_m,
                "volumetric_scale": 0.0,
            },
            "Transform": transform(position),
        },
    }


def preset_entities(preset, preset_index):
    """(exposure EV100, lighting + set entities) of one preset."""
    if preset == "day":
        return 14.5, [
            environment(
                preset_index,
                94500.0,
                [1.0, 0.96, 0.9],
                SUN_DIRECTION,
                27800.0,
                [0.12, 0.3, 0.7],
                [0.62, 0.76, 0.94],
                [0.2, 0.18, 0.17],
            ),
        ]
    if preset == "night":
        # Street lamp: 3,000 lm fixture, 55 deg half-angle, 3.6 m from the chest -> ~86 lux key.
        return 5.5, [
            environment(
                preset_index,
                8.0,
                [0.62, 0.72, 1.0],
                [0.45, 0.6, 0.65],
                0.5,
                [0.02, 0.04, 0.12],
                [0.08, 0.1, 0.2],
                [0.05, 0.05, 0.06],
            ),
            spot(
                preset_index,
                9,
                "StreetLamp",
                [1.3, 3.4, -1.9],
                [0.0, 1.1, 0.0],
                3000.0,
                35.0,
                55.0,
                [1.0, 0.82, 0.58],
                True,
            ),
        ]
    if preset == "indoor":
        # Ceiling track spot: 3,000 lm fixture, 40 deg half-angle, 2.4 m from the chest -> ~345 lux key.
        return 7.0, [
            environment(
                preset_index,
                0.0,
                [1.0, 1.0, 1.0],
                SUN_DIRECTION,
                15.0,
                [0.5, 0.48, 0.45],
                [0.62, 0.58, 0.52],
                [0.25, 0.2, 0.16],
            ),
            spot(
                preset_index,
                9,
                "CeilingSpot",
                [-0.9, 2.8, -1.6],
                [0.0, 1.2, 0.0],
                3000.0,
                25.0,
                40.0,
                [1.0, 0.95, 0.88],
                True,
            ),
            point(preset_index, 10, "TableLamp", [1.4, 1.5, -0.8], 800.0, 6.0, [1.0, 0.75, 0.5]),
            box(preset_index, 11, "BackWall", [0.0, 1.6, 2.2], [7.0, 3.2, 0.1], [0.42, 0.4, 0.37]),
            box(preset_index, 12, "SideWall", [2.6, 1.6, -0.6], [0.1, 3.2, 5.6], [0.42, 0.4, 0.37]),
        ]
    raise ValueError(preset)


def character(preset_index, model_key, idle_clip):
    return {
        "name": "Character",
        "tag": "",
        "uuid": uuid(preset_index, 16),
        "components": {
            "AnimationClipPlayer": {"clip_asset_path": idle_clip, "looping": True},
            "Animator": {
                "start_time_sec": 0.0,
                "enable_root_motion": False,
                "playback_speed": 1.0,
                "playing": True,
            },
            "Expression": {"auto_blink_enabled": False, "blink": 0.0},
            **mesh(model_key),
            "SkinnedMesh": {
                "avatar_asset_path": f"{model_key}/avatar",
                "skeleton_asset_path": f"{model_key}/skeleton",
            },
            "SpringBone": {
                "drag_scale": 1.0,
                "enabled": True,
                "gravity_scale": 1.0,
                "stiffness_scale": 1.0,
                "wind_scale": 0.0,
            },
            "Transform": transform([0.0, 0.0, 0.0]),
        },
    }


def build_scene(preset, output_directory, model_key, idle_clip, eye_height):
    preset_index = PRESETS.index(preset)
    exposure, lighting = preset_entities(preset, preset_index)
    entities = (
        shot_cameras(preset_index, eye_height, exposure)
        + lighting
        + [
            {
                "name": "Floor",
                "tag": "",
                "uuid": uuid(preset_index, 13),
                "components": {
                    **mesh("engine://primitives/plane", tint=(0.18, 0.18, 0.18, 1.0)),
                    "Transform": transform([0.0, 0.0, 0.0], scale=(24.0, 1.0, 24.0)),
                },
            },
            {
                "name": "LookDevKit",
                "tag": "",
                "uuid": uuid(preset_index, 14),
                "components": {
                    **mesh("engine://models/lookdev_kit"),
                    "Transform": transform(KIT_POSITION),
                },
            },
            character(preset_index, model_key, idle_clip),
        ]
    )
    name = f"lookdev_{preset}"
    path = os.path.join(output_directory, f"{name}.scene.json")
    write_scene(path, {"schema_version": 5, "scene_name": name, "entities": entities})
    print(f"[generate_lookdev_scenes] wrote {path}")


MATERIALS_SCENE_INDEX = len(PRESETS)


def build_materials_scene(output_directory):
    index = MATERIALS_SCENE_INDEX
    exposure = 14.0
    shots = (
        ("Wide", [0.0, 1.6, -3.6], [0.0, 0.35, 0.4], 40.0),
        ("Floor", [1.7, 0.3, -1.7], [-0.4, 0.15, 0.9], 50.0),
        ("Metals", [0.0, 0.8, -0.55], [0.0, 0.34, 0.55], 45.0),
        ("Specials", [0.0, 0.62, -1.5], [0.0, 0.34, -0.25], 40.0),
    )
    entities = []
    for shot_index, (name, eye, target, fov) in enumerate(shots):
        entities.append(
            {
                "name": f"Shot_{name}",
                "tag": "",
                "uuid": uuid(index, shot_index),
                "components": {
                    "Camera": {"is_active": name == "Wide"},
                    "Exposure": {"ev100": exposure},
                    "Projection": {"far_plane_m": 300.0, "fov_y_deg": fov, "near_plane_m": 0.05},
                    "Transform": transform(eye, look_at_quat(eye, target)),
                }
                | ({"FreeFlyCamera": {}} if name == "Wide" else {}),
            }
        )
    # The sun comes over the open (camera) side so the walls do not shade the kit; the wet floor then mirrors the
    # lit spheres and walls rather than the sun itself.
    entities.append(
        environment(
            index,
            60000.0,
            [1.0, 0.93, 0.82],
            [-0.35, 0.62, -0.7],
            20000.0,
            [0.12, 0.3, 0.7],
            [0.62, 0.76, 0.94],
            [0.2, 0.18, 0.17],
        )
    )
    entities += [
        box(index, 9, "SideWallLeft", [-2.05, 1.2, 0.0], [0.1, 2.4, 3.0], [0.55, 0.5, 0.45]),
        box(index, 10, "SideWallRight", [2.05, 1.2, 0.0], [0.1, 2.4, 3.0], [0.25, 0.3, 0.38]),
        {
            "name": "Ground",
            "tag": "",
            "uuid": uuid(index, 11),
            "components": {
                **mesh("engine://primitives/plane", tint=(0.18, 0.18, 0.18, 1.0)),
                "Transform": transform([0.0, -0.052, 0.0], scale=(24.0, 1.0, 24.0)),
            },
        },
        {
            "name": "MaterialKit",
            "tag": "",
            "uuid": uuid(index, 12),
            "components": {**mesh("engine://models/pbr_material_kit"), "Transform": transform([0.0, 0.0, 0.0])},
        },
        {
            "name": "CourtyardProbe",
            "tag": "",
            "uuid": uuid(index, 13),
            "components": {
                "ReflectionProbe": {
                    "blend_distance_m": 0.5,
                    "enabled": True,
                    "half_extents_m": [2.0, 1.3, 1.6],
                    "intensity_scale": 1.0,
                    "recapture_serial": 0,
                },
                "Transform": transform([0.0, 1.2, 0.0]),
            },
        },
    ]
    path = os.path.join(output_directory, "lookdev_materials.scene.json")
    write_scene(path, {"schema_version": 5, "scene_name": "lookdev_materials", "entities": entities})
    print(f"[generate_lookdev_scenes] wrote {path}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument(
        "--character",
        default="engine://models/vroid_sample_a",
        help="cooked model key; <key>/avatar and <key>/skeleton must exist (default: %(default)s)",
    )
    parser.add_argument(
        "--idle-clip",
        default="engine://models/mpfb2_human/anim_Idle",
        help="humanoid clip played in place; empty = bind pose (default: %(default)s)",
    )
    parser.add_argument(
        "--eye-height",
        type=float,
        default=1.41,
        help="character eye height in meters, frames Shot_Face (default: %(default)s)",
    )
    parser.add_argument("--out-dir", default=os.path.join(ROOT, "content", "scenes"))
    args = parser.parse_args()
    os.makedirs(args.out_dir, exist_ok=True)
    for preset in PRESETS:
        build_scene(preset, args.out_dir, args.character, args.idle_clip, args.eye_height)
    build_materials_scene(args.out_dir)


if __name__ == "__main__":
    main()
