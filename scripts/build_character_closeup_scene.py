#!/usr/bin/env python3
"""Generates the character close-up scene (VRoid heroine with SpringBone hair + the procedural toon_test_kit
bust, TrackTarget focus with depth of field). General lighting comparisons use the look-dev scenes
(scripts/build_lookdev_scenes.py); this scene covers the close-up lens and Toon pass features.

Written to tests/scenes/ (test-only, not listed by the launcher or DevTools).

Usage: python scripts/build_character_closeup_scene.py
"""

import math
import os
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from format_json import write_canonical  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCENE_DIR = os.path.join(ROOT, "tests", "scenes")  # Test-only scene, loaded by physical path.
ZERO_UUID = "00000000-0000-0000-0000-000000000000"


def uuid(index):
    return f"00000000-0000-4000-8000-{0x600 + index:012x}"


def normalize(v):
    length = math.sqrt(sum(c * c for c in v))
    return [c / length for c in v]


def look_at_quat(eye, target):
    """Quaternion [w, x, y, z] turning an entity (+Z forward, +Y up, -X right; cameras included) toward target."""
    forward = normalize([target[i] - eye[i] for i in range(3)])
    left = normalize([forward[2], 0.0, -forward[0]])  # cross(up=(0,1,0), forward) = local +X
    up = [
        forward[1] * left[2] - forward[2] * left[1],
        forward[2] * left[0] - forward[0] * left[2],
        forward[0] * left[1] - forward[1] * left[0],
    ]
    m = [[left[0], up[0], forward[0]], [left[1], up[1], forward[1]], [left[2], up[2], forward[2]]]
    trace = m[0][0] + m[1][1] + m[2][2]
    if trace > 0.0:
        s = math.sqrt(trace + 1.0) * 2.0
        quat = [0.25 * s, (m[2][1] - m[1][2]) / s, (m[0][2] - m[2][0]) / s, (m[1][0] - m[0][1]) / s]
    elif m[0][0] > m[1][1] and m[0][0] > m[2][2]:
        s = math.sqrt(1.0 + m[0][0] - m[1][1] - m[2][2]) * 2.0
        quat = [(m[2][1] - m[1][2]) / s, 0.25 * s, (m[0][1] + m[1][0]) / s, (m[0][2] + m[2][0]) / s]
    elif m[1][1] > m[2][2]:
        s = math.sqrt(1.0 + m[1][1] - m[0][0] - m[2][2]) * 2.0
        quat = [(m[0][2] - m[2][0]) / s, (m[0][1] + m[1][0]) / s, 0.25 * s, (m[1][2] + m[2][1]) / s]
    else:
        s = math.sqrt(1.0 + m[2][2] - m[0][0] - m[1][1]) * 2.0
        quat = [(m[1][0] - m[0][1]) / s, (m[0][2] + m[2][0]) / s, (m[1][2] + m[2][1]) / s, 0.25 * s]
    return [round(c, 7) for c in quat]


def transform(position, rotation=(1.0, 0.0, 0.0, 0.0), scale=(1.0, 1.0, 1.0)):
    return {
        "local_offset": [0.0, 0.0, 0.0],
        "local_rotation": [1.0, 0.0, 0.0, 0.0],
        "parent_uuid": ZERO_UUID,
        "position": list(position),
        "rotation": list(rotation),
        "scale": list(scale),
    }


def primitive(shape, tint, uv_scale=(1.0, 1.0), checker=False):
    """StaticMesh of a built-in engine primitive (shape: "box" | "sphere" | "plane")."""
    return {
        "cast_shadows": True,
        "material_override_path": "engine://materials/checker" if checker else "",
        "mesh_asset_path": f"engine://primitives/{shape}",
        "shading_override": "FromMaterial",
        "tint_color": list(tint),
        "uv_scale": list(uv_scale),
        "visible": True,
        "wireframe_debug": False,
    }


def build_scene(
    name, camera_eye, camera_target, fov, sun_direction, sun_lux, toon_profile, post_profile, track_heroine_focus=False
):
    entities = [
        {
            "uuid": uuid(1),
            "name": "ShowcaseCamera",
            "tag": "FreeCamera",
            "components": {
                "Camera": {
                    "far_plane": 300.0,
                    "fov_y_degrees": fov,
                    "near_plane": 0.05,
                    "primary": True,
                    # Lens: the close-up keeps the heroine's face in focus wherever the camera moves.
                    "exposure_ev100": 14.5,  # sunny day (physical light units, ARCHITECTURE 3.3)
                    "focus_mode": "TrackTarget" if track_heroine_focus else "Manual",
                    "focus_target_uuid": uuid(7) if track_heroine_focus else ZERO_UUID,
                    "focus_distance_m": 0.75 if track_heroine_focus else 2.0,
                    "aperture_f_stop": 2.0,
                    "sensor_height_mm": 24.0,
                    "focus_smoothing_speed": 0.0,
                },
                "Transform": transform(camera_eye, look_at_quat(camera_eye, camera_target)),
            },
        },
        {
            "uuid": uuid(2),
            "name": "SunAndIblSky",
            "tag": "Environment",
            "components": {
                "DirectionalLight": {
                    "color": [1.0, 0.96, 0.90],
                    "illuminance_lux": sun_lux,
                    "shadow_cascade_count": 4,
                    "shadow_map_resolution": 2048,
                    "shadow_max_distance": 40.0,
                    "shadow_normal_bias": 0.012,
                    "sun_direction": normalize(sun_direction),
                },
                "Environment": {
                    "ground_color": [0.20, 0.18, 0.17],
                    "sky_luminance_nits": 27800.0,
                    "sky_horizon_color": [0.62, 0.76, 0.94],
                    "sky_zenith_color": [0.12, 0.30, 0.70],
                    "toon_profile": toon_profile,
                    "post_process_profile": post_profile,
                },
            },
        },
        {
            "uuid": uuid(3),
            "name": "StudioFloor",
            "tag": "",
            "components": {
                "StaticMesh": primitive("plane", [0.62, 0.62, 0.66, 1.0], (24.0, 24.0), True),
                "Transform": transform([0.0, 0.0, 0.0], scale=[24.0, 1.0, 24.0]),
            },
        },
        {
            "uuid": uuid(4),
            "name": "BackdropWall",
            "tag": "",
            "components": {
                "StaticMesh": primitive("box", [0.78, 0.72, 0.80, 1.0]),
                "Transform": transform([0.0, 1.5, -1.6], scale=[6.0, 3.0, 0.12]),
            },
        },
        {
            "uuid": uuid(5),
            "name": "BustPedestal",
            "tag": "",
            "components": {
                "StaticMesh": primitive("box", [0.30, 0.30, 0.36, 1.0]),
                "Transform": transform([0.42, 0.48, 0.0], scale=[0.30, 0.96, 0.30]),
            },
        },
        {
            "uuid": uuid(6),
            "name": "ToonTestKitBust",
            "tag": "",
            "components": {
                "StaticMesh": {
                    "cast_shadows": True,
                    "material_override_path": "",
                    "mesh_asset_path": "engine://models/toon_test_kit",
                    "shading_override": "FromMaterial",
                    "tint_color": [1.0, 1.0, 1.0, 1.0],
                    "uv_scale": [1.0, 1.0],
                    "visible": True,
                },
                "Transform": transform([0.42, 1.43, 0.0]),
            },
        },
        {
            "uuid": uuid(7),
            "name": "VrmHeroine",
            "tag": "",
            "components": {
                "Animator": {
                    "animation_graph_profile": "default",
                    "clip_asset_path": "engine://models/mpfb2_human/anim_Idle",
                    "current_time_sec": 0.0,
                    "enable_root_motion": False,
                    "looping": True,
                    "mode": "SingleClip",
                    "playback_speed": 1.0,
                    "playing": True,
                },
                "Expression": {"auto_blink_enabled": False, "blink": 0.0, "happy": 0.35, "relaxed": 0.2},
                "SkeletalMesh": {
                    "avatar_asset_path": "engine://models/vroid_sample_a/avatar",
                    "cast_shadows": True,
                    "master_pose": ZERO_UUID,
                    "material_override_path": "",
                    "mesh_asset_path": "engine://models/vroid_sample_a",
                    "skeleton_asset_path": "engine://models/vroid_sample_a/skeleton",
                    "tint_color": [1.0, 1.0, 1.0, 1.0],
                    "uv_scale": [1.0, 1.0],
                    "visible": True,
                },
                "SpringBone": {
                    "enabled": True,
                    "wind_scale": 1.0,
                    "stiffness_scale": 1.0,
                    "gravity_scale": 1.0,
                    "drag_scale": 1.0,
                },
                "Transform": transform([-0.38, 0.0, 0.0]),
            },
        },
    ]
    scene = {"schema_version": 3, "scene_name": name, "entities": entities}
    path = os.path.join(SCENE_DIR, f"{name}.scene.json")
    write_canonical(path, scene)
    print(f"[build_character_closeup_scene] wrote {path}")


def main():
    build_scene(
        "character_closeup",
        [-0.20, 1.38, 0.72],
        [-0.38, 1.33, 0.02],
        30.0,
        [0.55, 0.60, 0.58],
        94500.0,
        "closeup",
        "character_closeup",
        track_heroine_focus=True,
    )


if __name__ == "__main__":
    main()
