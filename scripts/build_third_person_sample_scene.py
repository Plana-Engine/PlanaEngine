#!/usr/bin/env python3
"""Generates the Third Person Sample course scene (games/third_person_sample/content/scenes/).

The player, the standard mannequin (ual_mannequin: Quaternius UAL1, playing the mpfb2_human clips through
humanoid retargeting), starts at the origin facing +Z, behind a spring-arm camera. Straight ahead is a staircase of
0.6 m risers up to the goal platform; to the left are stairs and a ramp, then a slope station of 10, 20 and 30 degree
ramps for checking foot placement IK on sloped ground; to the right pushable crates and a low arch that pulls the
camera in. Further left are a row of ledges at and around the step-up limit, drop platforms of 1, 2 and 3 m and a
50 degree slope steeper than the walkable limit; behind the start is a patch of uneven ground: slabs and pebbles.

Usage: python scripts/build_third_person_sample_scene.py
"""

import math
import os
import random
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from format_json import write_canonical  # noqa: E402
from sample_scene_parts import (  # noqa: E402
    ACCENT_BLUE,
    ACCENT_ORANGE,
    GOAL_GREEN,
    GRAY_LIGHT,
    GRAY_MID,
    IDENTITY,
    ZERO_UUID,
    UuidAllocator,
    box_collider,
    checker_ground,
    dynamic_box,
    hull_collider,
    particle_effect,
    rotation_x,
    rotation_y,
    solid_box,
    static_mesh,
    sun_and_sky,
    transform,
)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCENE_PATH = os.path.join(ROOT, "games", "third_person_sample", "content", "scenes", "third_person_sample.scene.json")

# Course measurements. One riser (0.6 m) stays well under the character's jump height (about 1.19 m with the default
# character tuning) and above its step-up height (0.42 m), so each riser needs a jump.
RISER_M = 0.6
TREAD_M = 2.0
RISER_COUNT = 4
FIRST_RISER_Z_M = 4.0
COURSE_WIDTH_M = 3.0
GOAL_PLATFORM_DEPTH_M = 4.0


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
                    "lock_mouse": True,
                    "orbit_yaw_deg": 0.0,
                    "target": player_uuid,
                    "tuning_profile": "default",
                },
                "Transform": transform((0.0, 2.6, -3.6)),
            },
        },
        sun_and_sky(new_uuid),
        checker_ground(new_uuid),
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
            "CharacterController": {"enabled": True, "player_controlled": True, "tuning_profile": "third_person"},
            "CourseRunner": {"enabled": True},
            "CrouchPose": {
                "enabled": True,
                "half_life_sec": 0.07,
                "head_up_fraction": 0.75,
                "hips_back_m": 0.08,
                "hips_drop_m": 0.24,
                "spine_bend_deg": 32.0,
            },
            "FootLock": {
                "ball_contact_height_m": 0.05,
                "contact_height_m": 0.13,
                "contact_speed_mps": 0.9,
                "enabled": True,
                "release_half_life_sec": 0.06,
                "swing_clearance_m": 0.06,
                "unlock_distance_m": 0.16,
            },
            "FootPlacement": {
                "enabled": True,
                "knee_swivel_angle_deg": 4.0,
                "max_pelvis_drop_m": 0.4,
                "pelvis_interp_speed": 22.0,
                "ray_down_margin_m": 0.65,
                "ray_up_margin_m": 0.52,
                "sole_height_m": 0.06,
            },
            "LandingAbsorption": {
                "enabled": True,
                "fall_speed_fraction": 1.0,
                "hard_landing_speed_mps": 9.0,
                "max_drop_m": 0.32,
                "recover_half_life_sec": 0.13,
                "running_scale": 0.5,
                "running_speed_mps": 4.0,
                "spine_bend_deg_per_m": 70.0,
            },
            "LocomotionLean": {
                "enabled": True,
                "lean_deg_per_mps2": 1.6,
                "lean_half_life_sec": 0.12,
                "max_lean_deg": 9.0,
                "spine_fraction": 0.6,
                "uphill_fraction": 0.35,
            },
            # The standard mannequin (docs/ARCHITECTURE.md "표준 휴머노이드"), retargeted from the standard clips.
            "SkeletalMesh": {
                "avatar_asset_path": "ual_mannequin/avatar",
                "cast_shadows": True,
                "master_pose": ZERO_UUID,
                "material_override_path": "",
                "mesh_asset_path": "ual_mannequin/mesh_0",
                "skeleton_asset_path": "ual_mannequin/skeleton",
                "tint_color": [1.0, 1.0, 1.0, 1.0],
                "uv_scale": [1.0, 1.0],
                "visible": True,
            },
            "StrideWarping": {"enabled": True, "max_stride_ratio": 1.5, "min_speed_mps": 0.3, "min_stride_ratio": 0.7},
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
            dynamic_box(new_uuid, f"Crate{index + 1}", (crate_x_m + dx, y, dz), (0.8, 0.8, 0.8), 18.0, ACCENT_ORANGE)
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


# Slope station, left of the stairs: three side-by-side ramps that all rise toward +Z to one shared platform, so the
# character can walk up one slope, cross the platform and come down another, or stand across a slope sideways.
SLOPE_ANGLES_DEG = (10.0, 20.0, 30.0)
SLOPE_WIDTH_M = 3.0
SLOPE_FIRST_X_M = 12.0
SLOPE_TOP_M = 1.5
SLOPE_TOP_Z_M = 12.0
SLOPE_PLATFORM_DEPTH_M = 3.0


def slope_center_x_m(index):
    return SLOPE_FIRST_X_M + SLOPE_WIDTH_M * index


def slope_start_z_m(angle_deg):
    """Where a slope of angle_deg meets the ground (its top edge is at SLOPE_TOP_Z_M)."""
    return SLOPE_TOP_Z_M - SLOPE_TOP_M / math.tan(math.radians(angle_deg))


def build_slope_station(new_uuid):
    entities = []
    for index, angle_deg in enumerate(SLOPE_ANGLES_DEG):
        run_m = SLOPE_TOP_M / math.tan(math.radians(angle_deg))
        slope_length_m = math.hypot(run_m, SLOPE_TOP_M)
        tint = GRAY_LIGHT if index % 2 == 0 else ACCENT_BLUE
        entities.append(
            {
                "name": f"Slope{int(angle_deg)}Deg",
                "tag": "Course",
                "uuid": new_uuid(),
                "components": {
                    "Collider": hull_collider("ramp"),
                    # Checker squares of about 1 m along the slope make its angle easy to read on screen.
                    "StaticMesh": static_mesh("ramp", tint, (SLOPE_WIDTH_M, slope_length_m), checker=True),
                    "Transform": transform(
                        (slope_center_x_m(index), SLOPE_TOP_M * 0.5, SLOPE_TOP_Z_M - run_m * 0.5),
                        IDENTITY,
                        (SLOPE_WIDTH_M, SLOPE_TOP_M, run_m),
                    ),
                },
            }
        )
    platform_width_m = SLOPE_WIDTH_M * len(SLOPE_ANGLES_DEG)
    entities.append(
        solid_box(
            new_uuid,
            "SlopePlatform",
            (
                SLOPE_FIRST_X_M + SLOPE_WIDTH_M * (len(SLOPE_ANGLES_DEG) - 1) * 0.5,
                SLOPE_TOP_M * 0.5,
                SLOPE_TOP_Z_M + SLOPE_PLATFORM_DEPTH_M * 0.5,
            ),
            (platform_width_m, SLOPE_TOP_M, SLOPE_PLATFORM_DEPTH_M),
            ACCENT_BLUE,
        )
    )
    return entities


# Movement test stations further left. Values the tests rely on (tests/TestThirdPersonStations.cpp) are named here.
# Ledges around what the character walks onto. max_step_height_m is 0.42 (content/config/character_tuning.json), but the
# round bottom of the capsule then rides up an edge about 0.1 m higher, so 0.45 m is still walked onto; 0.6 m (like the
# risers) needs a jump.
LEDGE_HEIGHTS_M = (0.3, 0.45, 0.6)
LEDGE_FIRST_X_M = 23.0
LEDGE_SPACING_M = 2.0
LEDGE_START_Z_M = 6.0
LEDGE_DEPTH_M = 2.0
# Drop platforms: walk up a 25 degree ramp, cross the platform and walk off its +Z edge to land on the ground.
DROP_HEIGHTS_M = (1.0, 2.0, 3.0)
DROP_FIRST_X_M = 31.0
DROP_SPACING_M = 3.0
DROP_WIDTH_M = 2.4
DROP_RAMP_ANGLE_DEG = 25.0
DROP_PLATFORM_START_Z_M = 8.0
DROP_PLATFORM_DEPTH_M = 2.0
# A slope steeper than the walkable limit (max_slope_angle_deg 45), backed by a block of the same height.
STEEP_SLOPE_ANGLE_DEG = 50.0
STEEP_SLOPE_X_M = 25.0
STEEP_SLOPE_WIDTH_M = 4.0
STEEP_SLOPE_HEIGHT_M = 2.0
STEEP_SLOPE_START_Z_M = 12.0
# Uneven ground behind the start: low slabs, some tilted, scattered over a rectangle (seeded, so stable).
UNEVEN_MIN_X_M = -5.0
UNEVEN_MAX_X_M = 5.0
UNEVEN_MIN_Z_M = -16.0
UNEVEN_MAX_Z_M = -5.0
UNEVEN_SEED = 7


def quaternion_multiply(a, b):
    """Quaternion product a * b, both [w, x, y, z]."""
    aw, ax, ay, az = a
    bw, bx, by, bz = b
    return (
        aw * bw - ax * bx - ay * by - az * bz,
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
    )


def rotation_z(degrees):
    """Quaternion [w, x, y, z] turning about +Z."""
    half = math.radians(degrees) * 0.5
    return (math.cos(half), 0.0, 0.0, math.sin(half))


def ramp_entity(new_uuid, name, center, size, tint, checker_length_m):
    return {
        "name": name,
        "tag": "Course",
        "uuid": new_uuid(),
        "components": {
            "Collider": hull_collider("ramp"),
            "StaticMesh": static_mesh("ramp", tint, (size[0], checker_length_m), checker=True),
            "Transform": transform(center, IDENTITY, size),
        },
    }


def build_ledge_row(new_uuid):
    entities = []
    for index, height_m in enumerate(LEDGE_HEIGHTS_M):
        center = (
            LEDGE_FIRST_X_M + LEDGE_SPACING_M * index,
            height_m * 0.5,
            LEDGE_START_Z_M + LEDGE_DEPTH_M * 0.5,
        )
        tint = ACCENT_ORANGE if height_m > 0.5 else GRAY_LIGHT
        name = f"Ledge{round(height_m * 100)}Cm"
        entities.append(solid_box(new_uuid, name, center, (1.6, height_m, LEDGE_DEPTH_M), tint))
    return entities


def build_drop_platforms(new_uuid):
    entities = []
    for index, height_m in enumerate(DROP_HEIGHTS_M):
        x_m = DROP_FIRST_X_M + DROP_SPACING_M * index
        run_m = height_m / math.tan(math.radians(DROP_RAMP_ANGLE_DEG))
        name = f"Drop{int(height_m)}M"
        entities.append(
            ramp_entity(
                new_uuid,
                f"{name}Ramp",
                (x_m, height_m * 0.5, DROP_PLATFORM_START_Z_M - run_m * 0.5),
                (DROP_WIDTH_M, height_m, run_m),
                GRAY_LIGHT,
                math.hypot(run_m, height_m),
            )
        )
        entities.append(
            solid_box(
                new_uuid,
                f"{name}Platform",
                (x_m, height_m * 0.5, DROP_PLATFORM_START_Z_M + DROP_PLATFORM_DEPTH_M * 0.5),
                (DROP_WIDTH_M, height_m, DROP_PLATFORM_DEPTH_M),
                ACCENT_BLUE,
            )
        )
    return entities


def build_steep_slope(new_uuid):
    run_m = STEEP_SLOPE_HEIGHT_M / math.tan(math.radians(STEEP_SLOPE_ANGLE_DEG))
    top_z_m = STEEP_SLOPE_START_Z_M + run_m
    return [
        ramp_entity(
            new_uuid,
            f"Steep{int(STEEP_SLOPE_ANGLE_DEG)}DegSlope",
            (STEEP_SLOPE_X_M, STEEP_SLOPE_HEIGHT_M * 0.5, STEEP_SLOPE_START_Z_M + run_m * 0.5),
            (STEEP_SLOPE_WIDTH_M, STEEP_SLOPE_HEIGHT_M, run_m),
            ACCENT_ORANGE,
            math.hypot(run_m, STEEP_SLOPE_HEIGHT_M),
        ),
        solid_box(
            new_uuid,
            "SteepSlopeBlock",
            (STEEP_SLOPE_X_M, STEEP_SLOPE_HEIGHT_M * 0.5, top_z_m + 1.0),
            (STEEP_SLOPE_WIDTH_M, STEEP_SLOPE_HEIGHT_M, 2.0),
            GRAY_LIGHT,
        ),
    ]


def build_uneven_ground(new_uuid):
    """Slabs 3-15 cm high on a jittered 0.9 m grid, turned at random and some tilted up to 6 degrees."""
    generator = random.Random(UNEVEN_SEED)
    entities = []
    spacing_m = 0.9
    column_count = int((UNEVEN_MAX_X_M - UNEVEN_MIN_X_M) / spacing_m)
    row_count = int((UNEVEN_MAX_Z_M - UNEVEN_MIN_Z_M) / spacing_m)
    for row in range(row_count):
        for column in range(column_count):
            if generator.random() < 0.3:
                continue
            x_m = UNEVEN_MIN_X_M + spacing_m * (column + 0.5) + generator.uniform(-0.25, 0.25)
            z_m = UNEVEN_MIN_Z_M + spacing_m * (row + 0.5) + generator.uniform(-0.25, 0.25)
            height_m = generator.uniform(0.03, 0.15)
            size = (generator.uniform(0.45, 0.95), height_m, generator.uniform(0.45, 0.95))
            rotation = rotation_y(generator.uniform(0.0, 90.0))
            if generator.random() < 0.4:
                tilt = quaternion_multiply(
                    rotation_x(generator.uniform(-6.0, 6.0)), rotation_z(generator.uniform(-6.0, 6.0))
                )
                rotation = quaternion_multiply(rotation, tilt)
            rotation = tuple(round(component, 7) for component in rotation)
            tint = GRAY_LIGHT if generator.random() < 0.5 else GRAY_MID
            entities.append(
                solid_box(new_uuid, f"UnevenSlab{len(entities) + 1}", (x_m, height_m * 0.5, z_m), size, tint, rotation)
            )
    return entities


def build_gravel(new_uuid):
    """Pebbles over the uneven ground: spheres 10-30 cm across, sunk so 3-12 cm of each sticks out (seeded)."""
    generator = random.Random(UNEVEN_SEED + 1)
    entities = []
    for index in range(140):
        x_m = generator.uniform(UNEVEN_MIN_X_M, UNEVEN_MAX_X_M)
        z_m = generator.uniform(UNEVEN_MIN_Z_M, UNEVEN_MAX_Z_M)
        radius_m = generator.uniform(0.05, 0.15)
        above_ground_m = generator.uniform(0.03, min(0.12, radius_m * 1.6))
        diameter_m = radius_m * 2.0
        tint = GRAY_MID if generator.random() < 0.6 else GRAY_LIGHT
        collider = dict(box_collider(), shape="Sphere")
        entities.append(
            {
                "name": f"Pebble{index + 1}",
                "tag": "Course",
                "uuid": new_uuid(),
                "components": {
                    "Collider": collider,
                    "StaticMesh": static_mesh("sphere", tint),
                    "Transform": transform(
                        (x_m, above_ground_m - radius_m, z_m), IDENTITY, (diameter_m, diameter_m, diameter_m)
                    ),
                },
            }
        )
    return entities


def build_effects(new_uuid):
    """Particle effect: sparkles rising from the goal platform."""
    goal_top_m = RISER_M * RISER_COUNT
    goal_center_z = FIRST_RISER_Z_M + TREAD_M * (RISER_COUNT - 1) + GOAL_PLATFORM_DEPTH_M * 0.5
    sparkles = {
        "name": "GoalSparkles",
        "tag": "Effect",
        "uuid": new_uuid(),
        "components": {
            # Continuous small glowing motes rising over the goal marker (turned so local +Z points up).
            "ParticleEffect": particle_effect("game://particles/goal_sparkles.particle.json"),
            "Transform": transform((0.0, goal_top_m + 0.1, goal_center_z), rotation_x(-90.0)),
        },
    }
    return [sparkles]


def main():
    new_uuid = UuidAllocator(0xA00)
    camera_and_world = build_environment(new_uuid, player_uuid="00000000-0000-4000-8000-000000000a00")
    entities = camera_and_world + [build_player("00000000-0000-4000-8000-000000000a00")]
    entities += build_riser_course(new_uuid)
    entities += build_side_stations(new_uuid)
    # Added after the rest so existing entities keep their uuids.
    entities += build_effects(new_uuid)
    entities += build_slope_station(new_uuid)
    entities += build_ledge_row(new_uuid)
    entities += build_drop_platforms(new_uuid)
    entities += build_steep_slope(new_uuid)
    entities += build_uneven_ground(new_uuid)
    entities += build_gravel(new_uuid)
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
