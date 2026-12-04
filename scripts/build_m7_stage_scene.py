#!/usr/bin/env python3
"""Generates the M7 stage lighting showcase scene (m7_stage_showcase).

A procedural night stage (CC0: only engine primitives) with the VRoid sample heroine at center stage, lit by
more than 100 local lights: a truss of colored spot lights (the front ones cast shadows, all of them scatter
in the froxel haze), a row of footlights and two rows of bulb point lights. The heroine gets the Toon key light
from one front spot. Volumetric haze uses the "stage_show" environment profile (froxels plus analytic beams since
M8) and the camera keeps the heroine's face in focus for the Bloom + DoF close look ("stage_show" post-process
profile).

Usage: python scripts/build_m7_stage_scene.py
"""

import math
import os
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from build_m6_showcase_scenes import look_at_quat, normalize, primitive, transform  # noqa: E402
from format_json import write_canonical  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCENE_DIR = os.path.join(ROOT, "content", "scenes")
ZERO_UUID = "00000000-0000-0000-0000-000000000000"

# Saturated stage gel colors, cycled over the truss.
GELS = [
    [1.0, 0.25, 0.55],
    [0.25, 0.55, 1.0],
    [0.65, 0.3, 1.0],
    [1.0, 0.75, 0.3],
    [0.3, 1.0, 0.8],
    [1.0, 1.0, 1.0],
]


def uuid(index):
    return f"00000000-0000-4000-8000-{0x700000 + index:012x}"


class SceneBuilder:
    def __init__(self):
        self.entities = []

    def add(self, name, tag, components):
        self.entities.append({"uuid": uuid(len(self.entities) + 1), "name": name, "tag": tag, "components": components})
        return self.entities[-1]["uuid"]

    def box(self, name, position, scale, tint):
        self.add(
            name,
            "Stage",
            {
                "StaticMesh": primitive("box", tint),
                "Transform": transform(position, scale=scale),
            },
        )

    def spot(
        self,
        name,
        position,
        target,
        color,
        intensity_lm,
        range_m,
        outer_deg,
        inner_deg,
        cast_shadows=False,
        volumetric_scale=1.0,
        toon_key_light=False,
    ):
        self.add(
            name,
            "Lighting",
            {
                "SpotLight": {
                    "cast_shadows": cast_shadows,
                    "color": color,
                    "enabled": True,
                    "inner_cone_deg": inner_deg,
                    "intensity_lm": intensity_lm,
                    "outer_cone_deg": outer_deg,
                    "range_m": range_m,
                    "toon_key_light": toon_key_light,
                    "volumetric_scale": volumetric_scale,
                },
                "Transform": transform(position, look_at_quat(position, target)),
            },
        )

    def point(self, name, position, color, intensity_lm, range_m, volumetric_scale=0.3):
        self.add(
            name,
            "Lighting",
            {
                "PointLight": {
                    "cast_shadows": False,
                    "color": color,
                    "enabled": True,
                    "intensity_lm": intensity_lm,
                    "range_m": range_m,
                    "volumetric_scale": volumetric_scale,
                },
                "Transform": transform(position),
            },
        )


def build():
    scene = SceneBuilder()
    heroine_uuid = uuid(4)
    camera_eye = [1.6, 1.75, 6.8]
    camera_target = [0.0, 1.45, 0.0]
    scene.add(
        "StageCamera",
        "FreeCamera",
        {
            "Camera": {
                # Night stage exposure (physical light units, ARCHITECTURE 3.3).
                "exposure_ev100": 5.0,
                "far_plane": 300.0,
                "fov_y_degrees": 38.0,
                "near_plane": 0.05,
                "primary": True,
                "focus_mode": "TrackTarget",
                "focus_target_uuid": heroine_uuid,
                "focus_distance_m": 6.8,
                "aperture_f_stop": 2.8,
                "sensor_height_mm": 24.0,
                "focus_smoothing_speed": 0.0,
            },
            "Transform": transform(camera_eye, look_at_quat(camera_eye, camera_target)),
        },
    )
    scene.add(
        "NightSky",
        "Environment",
        {
            "DirectionalLight": {
                "color": [0.5, 0.58, 0.85],
                "illuminance_lux": 1.54,
                "shadow_cascade_count": 2,
                "shadow_map_resolution": 1024,
                "shadow_max_distance": 30.0,
                "shadow_normal_bias": 0.02,
                "sun_direction": normalize([0.3, 0.85, 0.4]),
            },
            "Environment": {
                "fog_profile": "stage_show",
                "ground_color": [0.02, 0.02, 0.025],
                "sky_luminance_nits": 3.07,
                "post_process_profile": "stage_show",
                "sky_horizon_color": [0.03, 0.035, 0.06],
                "sky_zenith_color": [0.005, 0.008, 0.02],
                "toon_profile": "default",
            },
        },
    )
    scene.add(
        "Ground",
        "Environment",
        {
            "StaticMesh": primitive("plane", [0.18, 0.18, 0.2, 1.0], (30.0, 30.0), True),
            "Transform": transform([0.0, 0.0, 0.0], scale=[60.0, 1.0, 60.0]),
        },
    )
    assert (
        scene.add(
            "VrmHeroine",
            "",
            {
                "Animator": {
                    "animation_graph_profile": "default",
                    "clip_asset_path": "mpfb2_human/anim_Idle",
                    "current_time_sec": 0.0,
                    "enable_root_motion": False,
                    "idle_clip_path": "mpfb2_human/anim_Idle",
                    "looping": True,
                    "mode": "SingleClip",
                    "playback_speed": 1.0,
                    "playing": True,
                },
                "Expression": {"auto_blink_enabled": False, "blink": 0.0, "happy": 0.4, "relaxed": 0.1},
                "SkeletalMesh": {
                    "avatar_asset_path": "vroid_sample_a/avatar",
                    "cast_shadows": True,
                    "master_pose": ZERO_UUID,
                    "material_override_path": "",
                    "mesh_asset_path": "vroid_sample_a",
                    "skeleton_asset_path": "vroid_sample_a/skeleton",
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
                "Transform": transform([0.0, 0.5, 0.0]),
            },
        )
        == heroine_uuid
    )

    # Stage deck, back wall with LED-style panels, side towers and the overhead truss.
    scene.box("StageDeck", [0.0, 0.25, -0.5], [12.0, 0.5, 6.0], [0.12, 0.12, 0.14, 1.0])
    scene.box("BackWall", [0.0, 3.0, -3.6], [12.0, 6.0, 0.2], [0.05, 0.05, 0.07, 1.0])
    for index in range(5):
        x = -4.8 + index * 2.4
        scene.box(f"LedPanel{index}", [x, 3.2, -3.45], [2.0, 2.4, 0.06], GELS[index % len(GELS)] + [1.0])
    for side in (-1.0, 1.0):
        scene.box(f"Tower{'L' if side < 0 else 'R'}", [side * 6.3, 3.0, 0.0], [0.4, 6.0, 0.4], [0.2, 0.2, 0.22, 1.0])
    scene.box("TrussFront", [0.0, 5.8, 1.4], [12.6, 0.3, 0.3], [0.2, 0.2, 0.22, 1.0])
    scene.box("TrussBack", [0.0, 5.8, -2.2], [12.6, 0.3, 0.3], [0.2, 0.2, 0.22, 1.0])

    # Key light for the Toon face shadow: a warm front spot aimed at the heroine.
    scene.spot(
        "KeySpot",
        [1.2, 5.6, 4.0],
        [0.0, 1.5, 0.0],
        [1.0, 0.92, 0.85],
        77200.0,
        14.0,
        14.0,
        9.0,
        cast_shadows=True,
        volumetric_scale=1.0,
        toon_key_light=True,
    )

    # Front truss: 15 spots sweeping the stage floor (the outer ones cast shadows).
    for index in range(15):
        x = -5.6 + index * 0.8
        target = [x * 0.35 + 0.6 * math.sin(index * 1.7), 0.5, -0.5 + 0.8 * math.cos(index * 1.3)]
        scene.spot(
            f"FrontSpot{index:02d}",
            [x, 5.6, 1.4],
            target,
            GELS[index % len(GELS)],
            33800.0,
            9.0,
            11.0,
            7.0,
            cast_shadows=index in (0, 3, 7, 11, 14),
            volumetric_scale=1.0,
        )
    # Back truss: 15 spots fanned toward the audience (back-light beams through the haze).
    for index in range(15):
        x = -5.6 + index * 0.8
        target = [x * 1.4, 0.0, 6.0 + 1.5 * math.sin(index * 0.9)]
        scene.spot(
            f"BackSpot{index:02d}",
            [x, 5.6, -2.2],
            target,
            GELS[(index + 2) % len(GELS)],
            29000.0,
            12.0,
            9.0,
            5.0,
            volumetric_scale=1.2,
        )
    # Floor wash spots on the side towers.
    for index in range(10):
        side = -1.0 if index < 5 else 1.0
        y = 1.2 + (index % 5) * 1.0
        target = [-side * 2.0, 0.5, -0.5 + (index % 5) * 0.4 - 0.8]
        scene.spot(
            f"TowerSpot{index:02d}",
            [side * 6.0, y, 0.4],
            target,
            GELS[(index + 4) % len(GELS)],
            19300.0,
            10.0,
            16.0,
            10.0,
            volumetric_scale=0.6,
        )
    # Footlights along the stage lip.
    for index in range(24):
        x = -5.75 + index * 0.5
        scene.point(f"Footlight{index:02d}", [x, 0.6, 2.35], GELS[index % len(GELS)], 1210.0, 2.0)
    # Two rows of bulb lights on the back wall frame.
    for row in range(2):
        for index in range(20):
            x = -5.7 + index * 0.6
            scene.point(f"Bulb{row}_{index:02d}", [x, 1.0 + row * 4.6, -3.35], [1.0, 0.85, 0.6], 724.0, 1.6)

    data = {"schema_version": 3, "scene_name": "m7_stage_showcase", "entities": scene.entities}
    path = os.path.join(SCENE_DIR, "m7_stage_showcase.scene.json")
    write_canonical(path, data)
    lights = sum(1 for e in scene.entities if "SpotLight" in e["components"] or "PointLight" in e["components"])
    print(f"[build_m7_stage_scene] wrote {path} ({lights} local lights)")


if __name__ == "__main__":
    build()
