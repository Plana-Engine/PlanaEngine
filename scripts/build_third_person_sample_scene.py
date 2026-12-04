#!/usr/bin/env python3
"""Generates the Third Person Sample course scene (games/third_person_sample/content/scenes/).

The player, the standard mannequin (mpfb2_human/mesh_7: the CC0 body in one plain gray material), starts at the
origin facing +Z, behind a spring-arm camera. Straight ahead is a staircase of 0.6 m risers up to the goal platform; to the left are
stairs and a ramp, to the right pushable crates and a low arch that pulls the camera in.

Usage: python scripts/build_third_person_sample_scene.py
"""

import math
import os
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from format_json import write_canonical  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCENE_PATH = os.path.join(ROOT, "games", "third_person_sample", "content", "scenes", "third_person_sample.scene.json")
ZERO_UUID = "00000000-0000-0000-0000-000000000000"
IDENTITY = (1.0, 0.0, 0.0, 0.0)

# Course measurements. One riser (0.6 m) stays well under the character's jump height (about 1.19 m with the default
# character tuning) and above its step-up height (0.42 m), so each riser needs a jump.
RISER_M = 0.6
TREAD_M = 2.0
RISER_COUNT = 4
FIRST_RISER_Z_M = 4.0
COURSE_WIDTH_M = 3.0
GOAL_PLATFORM_DEPTH_M = 4.0

GRAY_LIGHT = (0.78, 0.79, 0.81, 1.0)
GRAY_MID = (0.55, 0.57, 0.6, 1.0)
ACCENT_BLUE = (0.22, 0.5, 0.92, 1.0)
ACCENT_ORANGE = (0.95, 0.55, 0.18, 1.0)
GOAL_GREEN = (0.3, 0.85, 0.45, 1.0)


class UuidAllocator:
    def __init__(self):
        self.next_index = 1

    def __call__(self):
        value = f"00000000-0000-4000-8000-{0xA00 + self.next_index:012x}"
        self.next_index += 1
        return value


def rotation_y(degrees):
    """Quaternion [w, x, y, z] turning about +Y."""
    half = math.radians(degrees) * 0.5
    return (round(math.cos(half), 7), 0.0, round(math.sin(half), 7), 0.0)


def transform(position, rotation=IDENTITY, scale=(1.0, 1.0, 1.0)):
    return {
        "local_offset": [0.0, 0.0, 0.0],
        "local_rotation": [1.0, 0.0, 0.0, 0.0],
        "parent_uuid": ZERO_UUID,
        "position": [round(c, 4) for c in position],
        "rotation": list(rotation),
        "scale": [round(c, 4) for c in scale],
    }


def static_mesh(shape, tint, uv_scale=(1.0, 1.0), checker=False):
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


def box_collider(surface="Concrete"):
    """Unit box collider; the entity's Transform scale sizes it like the box primitive."""
    return {
        "enabled": True,
        "friction_override": -1.0,
        "half_extents": [0.5, 0.5, 0.5],
        "half_height": 0.5,
        "is_trigger": False,
        "local_offset": [0.0, 0.0, 0.0],
        "local_rotation": [1.0, 0.0, 0.0, 0.0],
        "mesh_asset_path": "",
        "radius": 0.5,
        "restitution_override": -1.0,
        "shape": "Box",
        "surface": surface,
    }


def hull_collider(shape, surface="Concrete"):
    """Convex hull of a built-in primitive (ramp, cone); the entity's Transform scale sizes it like the mesh."""
    collider = box_collider(surface)
    collider["mesh_asset_path"] = f"engine://primitives/{shape}"
    collider["shape"] = "ConvexHull"
    return collider


def solid_box(new_uuid, name, center, size, tint, rotation=IDENTITY, checker=False):
    uv_scale = (max(size[0], size[2]), max(size[1], 1.0)) if checker else (1.0, 1.0)
    return {
        "name": name,
        "tag": "Course",
        "uuid": new_uuid(),
        "components": {
            "Collider": box_collider(),
            "StaticMesh": static_mesh("box", tint, uv_scale, checker),
            "Transform": transform(center, rotation, size),
        },
    }


def dynamic_crate(new_uuid, name, center, size, mass_kg, tint):
    return {
        "name": name,
        "tag": "DynamicProp",
        "uuid": new_uuid(),
        "components": {
            "Collider": box_collider("Wood"),
            "RigidBody": {
                "allow_sleeping": True,
                "angular_damping": 0.15,
                "angular_velocity_rad": [0.0, 0.0, 0.0],
                "continuous_collision_detection": False,
                "enabled": True,
                "gravity_factor": 1.0,
                "layer": "DynamicProp",
                "linear_damping": 0.08,
                "linear_velocity": [0.0, 0.0, 0.0],
                "lock_rotation_x": False,
                "lock_rotation_y": False,
                "lock_rotation_z": False,
                "mass_kg": mass_kg,
                "motion_kind": "Dynamic",
            },
            "StaticMesh": static_mesh("box", tint),
            "Transform": transform(center, IDENTITY, size),
        },
    }


def build_environment(new_uuid, player_uuid):
    return [
        {
            "name": "PlayerCamera",
            "tag": "PlayerCamera",
            "uuid": new_uuid(),
            "components": {
                "Camera": {
                    "exposure_ev100": 14.5,
                    "far_plane": 600.0,
                    "fov_y_degrees": 58.0,
                    "near_plane": 0.1,
                    "primary": True,
                },
                # Yaw 0 puts the camera behind the player, so "forward" walks toward +Z (the riser course).
                "ThirdPersonCamera": {
                    "enabled": True,
                    "orbit_pitch_deg": 15.0,
                    "orbit_yaw_deg": 0.0,
                    "target": player_uuid,
                    "tuning_profile": "default",
                },
                "Transform": transform((0.0, 2.6, -3.6)),
            },
        },
        {
            "name": "SunAndSky",
            "tag": "Environment",
            "uuid": new_uuid(),
            "components": {
                "DirectionalLight": {
                    "color": [1.0, 0.96, 0.9],
                    "illuminance_lux": 97300.0,
                    "shadow_cascade_count": 4,
                    "shadow_map_resolution": 1024,
                    "shadow_max_distance": 80.0,
                    "shadow_normal_bias": 0.025,
                    "sun_direction": [0.45, 0.78, -0.43],
                },
                "Environment": {
                    "ground_color": [0.16, 0.15, 0.14],
                    "sky_horizon_color": [0.6, 0.76, 0.95],
                    "sky_luminance_nits": 27800.0,
                    "sky_zenith_color": [0.1, 0.28, 0.7],
                },
            },
        },
        {
            "name": "Ground",
            "tag": "Course",
            "uuid": new_uuid(),
            "components": {
                "Collider": dict(box_collider(), local_offset=[0.0, -0.5, 0.0]),
                "StaticMesh": static_mesh("plane", GRAY_MID, (40.0, 40.0), checker=True),
                "Transform": transform((0.0, 0.0, 10.0), IDENTITY, (80.0, 1.0, 80.0)),
            },
        },
    ]


def build_player(player_uuid):
    return {
        "name": "PlayerMannequin",
        "tag": "Player",
        "uuid": player_uuid,
        "components": {
            "Animator": {
                "animation_graph_profile": "default",
                "clip_asset_path": "mpfb2_human/anim_Idle",
                "current_time_sec": 0.0,
                "enable_root_motion": False,
                "idle_clip_path": "mpfb2_human/anim_Idle",
                "jump_clip_path": "mpfb2_human/anim_Jump",
                "locomotion_speed_mps": 0.0,
                "locomotion_state": "Grounded",
                "looping": True,
                "mode": "AnimationGraph",
                "override_clip_path": "",
                "playback_speed": 1.0,
                "playing": True,
                "run_clip_path": "mpfb2_human/anim_RunFwd",
                "run_reference_speed_mps": 6.0,
                "state_blend_duration": 0.18,
                "upper_body_action": "",
                "upper_body_weight": 0.0,
                "walk_clip_path": "mpfb2_human/anim_WalkFwd",
                "walk_reference_speed_mps": 2.4,
            },
            "CharacterController": {"enabled": True, "player_controlled": True, "tuning_profile": "default"},
            "CourseRunner": {"enabled": True},
            "FootPlacement": {
                "enabled": True,
                "knee_swivel_angle_deg": 4.0,
                "max_pelvis_drop_m": 0.4,
                "pelvis_interp_speed": 22.0,
                "ray_down_margin_m": 0.65,
                "ray_up_margin_m": 0.52,
                "sole_height_m": 0.06,
            },
            # The standard mannequin (docs/ARCHITECTURE.md "Standard humanoid"): mpfb2_human's whole body in plain gray.
            "SkeletalMesh": {
                "avatar_asset_path": "mpfb2_human/avatar",
                "cast_shadows": True,
                "master_pose": ZERO_UUID,
                "material_override_path": "",
                "mesh_asset_path": "mpfb2_human/mesh_7",
                "skeleton_asset_path": "mpfb2_human/skeleton",
                "tint_color": [1.0, 1.0, 1.0, 1.0],
                "uv_scale": [1.0, 1.0],
                "visible": True,
            },
            "Transform": transform((0.0, 0.0, 0.0)),
        },
    }


def build_riser_course(new_uuid):
    """Straight ahead: risers of RISER_M up to the goal platform, each tread TREAD_M deep, solid down to the ground."""
    entities = []
    for index in range(RISER_COUNT):
        top_m = RISER_M * (index + 1)
        start_z = FIRST_RISER_Z_M + TREAD_M * index
        is_goal = index == RISER_COUNT - 1
        depth_m = GOAL_PLATFORM_DEPTH_M if is_goal else TREAD_M
        name = "GoalPlatform" if is_goal else f"Riser{index + 1}"
        tint = ACCENT_BLUE if index % 2 == 0 else GRAY_LIGHT
        entities.append(
            solid_box(
                new_uuid, name, (0.0, top_m * 0.5, start_z + depth_m * 0.5), (COURSE_WIDTH_M, top_m, depth_m), tint
            )
        )

    goal_top_m = RISER_M * RISER_COUNT
    goal_center_z = FIRST_RISER_Z_M + TREAD_M * (RISER_COUNT - 1) + GOAL_PLATFORM_DEPTH_M * 0.5
    entities.append(
        {
            "name": "CourseGoal",
            "tag": "Goal",
            "uuid": new_uuid(),
            "components": {
                # Trigger volume over the whole goal platform, tall enough to hold the character's capsule.
                "Collider": dict(
                    box_collider(),
                    half_extents=[COURSE_WIDTH_M * 0.5, 1.0, GOAL_PLATFORM_DEPTH_M * 0.5],
                    is_trigger=True,
                ),
                "CourseGoal": {"enabled": True},
                "Transform": transform((0.0, goal_top_m + 1.0, goal_center_z)),
            },
        }
    )
    # A flat marker on the goal platform (visual only, no collider).
    entities.append(
        {
            "name": "GoalMarker",
            "tag": "Goal",
            "uuid": new_uuid(),
            "components": {
                "StaticMesh": static_mesh("box", GOAL_GREEN),
                "Transform": transform((0.0, goal_top_m + 0.02, goal_center_z), IDENTITY, (1.6, 0.04, 1.6)),
            },
        }
    )
    return entities


def build_side_stations(new_uuid):
    entities = []
    # Left: stairs that the character walks up without jumping (0.2 m steps), then a ramp back down.
    step_rise_m = 0.2
    step_run_m = 0.45
    stairs_x_m = 7.0
    for index in range(6):
        top_m = step_rise_m * (index + 1)
        entities.append(
            solid_box(
                new_uuid,
                f"Stair{index + 1}",
                (stairs_x_m, top_m * 0.5, 3.0 + step_run_m * (index + 0.5)),
                (3.0, top_m, step_run_m),
                GRAY_LIGHT,
            )
        )
    landing_top_m = step_rise_m * 6
    landing_start_z = 3.0 + step_run_m * 6
    entities.append(
        solid_box(
            new_uuid,
            "StairLanding",
            (stairs_x_m, landing_top_m * 0.5, landing_start_z + 1.5),
            (3.0, landing_top_m, 3.0),
            ACCENT_BLUE,
        )
    )
    # 20 degree ramp from the landing down to the ground (+Z side). The ramp primitive rises toward its local +Z,
    # so it is turned 180 degrees to descend toward world +Z.
    ramp_angle_deg = 20.0
    ramp_run_m = landing_top_m / math.tan(math.radians(ramp_angle_deg))
    ramp_center_z = landing_start_z + 3.0 + ramp_run_m * 0.5
    entities.append(
        {
            "name": "Ramp",
            "tag": "Course",
            "uuid": new_uuid(),
            "components": {
                "Collider": hull_collider("ramp"),
                "StaticMesh": static_mesh("ramp", GRAY_LIGHT),
                "Transform": transform(
                    (stairs_x_m, landing_top_m * 0.5, ramp_center_z),
                    rotation_y(180.0),
                    (3.0, landing_top_m, ramp_run_m),
                ),
            },
        }
    )

    # Right: crates the character can push, and a low arch that makes the camera pull in.
    crate_x_m = -6.0
    for index, (dx, dz) in enumerate(((0.0, 3.0), (1.1, 3.0), (0.55, 3.0))):
        y = 0.4 if index < 2 else 1.2
        entities.append(
            dynamic_crate(new_uuid, f"Crate{index + 1}", (crate_x_m + dx, y, dz), (0.8, 0.8, 0.8), 18.0, ACCENT_ORANGE)
        )
    arch_z_m = 9.0
    entities.append(
        solid_box(new_uuid, "ArchLeftPillar", (crate_x_m + 1.6, 1.1, arch_z_m), (0.5, 2.2, 0.5), GRAY_LIGHT)
    )
    entities.append(
        solid_box(new_uuid, "ArchRightPillar", (crate_x_m - 1.6, 1.1, arch_z_m), (0.5, 2.2, 0.5), GRAY_LIGHT)
    )
    entities.append(solid_box(new_uuid, "ArchBeam", (crate_x_m, 2.45, arch_z_m), (3.7, 0.5, 2.0), ACCENT_BLUE))
    # A long wall behind the arch for the camera to bump into.
    entities.append(solid_box(new_uuid, "BackWall", (crate_x_m - 4.0, 1.5, 12.0), (0.5, 3.0, 12.0), GRAY_LIGHT))
    return entities


def main():
    new_uuid = UuidAllocator()
    camera_and_world = build_environment(new_uuid, player_uuid="00000000-0000-4000-8000-000000000a00")
    entities = camera_and_world + [build_player("00000000-0000-4000-8000-000000000a00")]
    entities += build_riser_course(new_uuid)
    entities += build_side_stations(new_uuid)
    scene = {
        "entities": entities,
        "required_game_module": "ThirdPersonSample",
        "scene_name": "third_person_sample",
        "schema_version": 3,
    }
    os.makedirs(os.path.dirname(SCENE_PATH), exist_ok=True)
    write_canonical(SCENE_PATH, scene)
    print(f"wrote {os.path.relpath(SCENE_PATH, ROOT)} ({len(entities)} entities)")


if __name__ == "__main__":
    main()
