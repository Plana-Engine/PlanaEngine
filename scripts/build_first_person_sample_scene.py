#!/usr/bin/env python3
"""Generates the First Person Sample range scene (games/first_person_sample/content/scenes/).

The player, an invisible character capsule, starts at the origin facing +Z with a first-person camera at eye height.
The camera carries a ball launcher and a simple gun model (no crosshair: it is UI and comes with the UI foundation).
Ahead stand stacks of wooden blocks (a wall, a pyramid and a tower) to knock over; to the left a ramp leads up to a
balcony to shoot from above.

Usage: python scripts/build_first_person_sample_scene.py
"""

import os
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
from format_json import write_canonical  # noqa: E402
from sample_scene_parts import (  # noqa: E402
    ACCENT_BLUE,
    ACCENT_ORANGE,
    GRAY_LIGHT,
    IDENTITY,
    UuidAllocator,
    box_collider,
    checker_ground,
    child_transform,
    dynamic_box,
    hull_collider,
    particle_emitter,
    rotation_x,
    solid_box,
    static_mesh,
    sun_and_sky,
    transform,
)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCENE_PATH = os.path.join(ROOT, "games", "first_person_sample", "content", "scenes", "first_person_sample.scene.json")
PLAYER_UUID = "00000000-0000-4000-8000-000000000b00"

EYE_HEIGHT_M = 1.6
BLOCK_M = 0.5
BLOCK_MASS_KG = 6.0
WOOD_LIGHT = (0.86, 0.72, 0.5, 1.0)
WOOD_DARK = (0.66, 0.5, 0.32, 1.0)
GUN_GRAY = (0.3, 0.31, 0.33, 1.0)
GUN_DARK = (0.1, 0.1, 0.11, 1.0)


def build_player():
    """The player: a character capsule with no visible mesh (the camera sits inside its head)."""
    return {
        "name": "Player",
        "tag": "Player",
        "uuid": PLAYER_UUID,
        "components": {
            "CharacterController": {"enabled": True, "player_controlled": True, "tuning_profile": "default"},
            "Transform": transform((0.0, 0.0, 0.0)),
        },
    }


def build_camera(camera_uuid):
    return {
        "name": "PlayerCamera",
        "tag": "PlayerCamera",
        "uuid": camera_uuid,
        "components": {
            "Camera": {
                "exposure_ev100": 14.5,
                "far_plane": 600.0,
                "fov_y_degrees": 75.0,
                "near_plane": 0.05,
                "primary": True,
            },
            # Yaw 0 looks toward +Z (the block stacks); the "first_person" profile allows looking almost straight
            # up and down.
            "FirstPersonCamera": {
                "enabled": True,
                "eye_offset_m": [0.0, EYE_HEIGHT_M, 0.0],
                "lock_mouse": True,
                "pitch_deg": 0.0,
                "target": PLAYER_UUID,
                "tuning_profile": "first_person",
                "yaw_deg": 0.0,
            },
            "ProjectileLauncher": {"enabled": True},
            "Transform": transform((0.0, EYE_HEIGHT_M, 0.0)),
        },
    }


def view_part(new_uuid, camera_uuid, name, shape, local_offset, scale, tint, local_rotation=IDENTITY):
    """A mesh that follows the camera (the gun); no collider, no shadow."""
    return {
        "name": name,
        "tag": "ViewModel",
        "uuid": new_uuid(),
        "components": {
            "StaticMesh": static_mesh(shape, tint, cast_shadows=False),
            "Transform": child_transform(camera_uuid, local_offset, local_rotation, scale),
        },
    }


def build_view_model(new_uuid, camera_uuid):
    # A slim pistol at the lower right of the view (camera local -X is right), small enough to leave the view open.
    gun_x_m = -0.19
    return [
        view_part(new_uuid, camera_uuid, "GunSlide", "box", (gun_x_m, -0.17, 0.45), (0.028, 0.03, 0.19), GUN_GRAY),
        view_part(new_uuid, camera_uuid, "GunFrame", "box", (gun_x_m, -0.195, 0.435), (0.024, 0.022, 0.15), GUN_DARK),
        view_part(
            new_uuid,
            camera_uuid,
            "GunGrip",
            "box",
            (gun_x_m, -0.235, 0.375),
            (0.026, 0.09, 0.04),
            GUN_DARK,
            local_rotation=rotation_x(14.0),
        ),
        view_part(new_uuid, camera_uuid, "GunSight", "box", (gun_x_m, -0.151, 0.535), (0.005, 0.009, 0.008), GUN_DARK),
        # The cylinder primitive stands along +Y; turned 90 degrees about X it points forward (+Z).
        view_part(
            new_uuid,
            camera_uuid,
            "GunBarrel",
            "cylinder",
            (gun_x_m, -0.17, 0.555),
            (0.018, 0.025, 0.018),
            ACCENT_ORANGE,
            local_rotation=rotation_x(90.0),
        ),
    ]


def build_shot_effects(new_uuid, camera_uuid):
    """Particle emitters the launcher bursts: a flash at the barrel tip and wood debris where a ball hits."""
    muzzle = {
        "name": "MuzzleFlash",
        "tag": "Effect",
        "uuid": new_uuid(),
        "components": {
            # Short hot sparks along the view (camera +Z), glowing on their own (unlit, additive).
            "ParticleEmitter": particle_emitter(
                blend_mode="Additive",
                burst_count=10,
                cone_angle_deg=14.0,
                drag_per_sec=6.0,
                emissive_nits=150000.0,
                end_color=(1.0, 0.42, 0.08, 0.0),
                end_size_m=0.11,
                lifetime_sec=0.07,
                lifetime_variation_ratio=0.3,
                lit=False,
                spawn_radius_m=0.006,
                speed_mps=3.0,
                start_color=(1.0, 0.78, 0.4, 1.0),
                start_size_m=0.05,
            ),
            "Transform": child_transform(camera_uuid, (-0.19, -0.17, 0.59)),
        },
    }
    impact = {
        "name": "ImpactDebris",
        "tag": "Effect",
        "uuid": new_uuid(),
        "components": {
            # Wood chips and dust thrown back from the hit surface, falling under gravity.
            "ParticleEmitter": particle_emitter(
                acceleration_mps2=(0.0, -9.81, 0.0),
                burst_count=16,
                cone_angle_deg=55.0,
                drag_per_sec=1.5,
                end_color=(0.72, 0.62, 0.48, 0.0),
                end_size_m=0.03,
                lifetime_sec=0.8,
                speed_mps=3.2,
                speed_variation_ratio=0.5,
                start_color=(0.78, 0.66, 0.5, 1.0),
                start_size_m=0.07,
            ),
            "Transform": transform((0.0, 0.0, 0.0)),
        },
    }
    return [muzzle, impact]


def block(new_uuid, name, x, y_bottom, z, tint):
    center = (x, y_bottom + BLOCK_M * 0.5, z)
    return dynamic_box(new_uuid, name, center, (BLOCK_M, BLOCK_M, BLOCK_M), BLOCK_MASS_KG, tint)


def build_block_stacks(new_uuid):
    entities = []
    # Straight ahead: a wall 6 blocks wide and 4 high.
    wall_z_m = 10.0
    for row in range(4):
        for column in range(6):
            x = (column - 2.5) * BLOCK_M
            tint = WOOD_LIGHT if (row + column) % 2 == 0 else WOOD_DARK
            entities.append(block(new_uuid, f"WallBlock{row + 1}_{column + 1}", x, row * BLOCK_M, wall_z_m, tint))
    # Front left: a pyramid of 4 + 3 + 2 + 1 blocks.
    pyramid_x_m = -4.5
    pyramid_z_m = 12.0
    for row in range(4):
        count = 4 - row
        for column in range(count):
            x = pyramid_x_m + (column - (count - 1) * 0.5) * BLOCK_M
            tint = WOOD_LIGHT if row % 2 == 0 else WOOD_DARK
            entities.append(block(new_uuid, f"PyramidBlock{row + 1}_{column + 1}", x, row * BLOCK_M, pyramid_z_m, tint))
    # Front right: a tower of 6 blocks.
    for row in range(6):
        tint = ACCENT_BLUE if row % 2 == 0 else GRAY_LIGHT
        entities.append(block(new_uuid, f"TowerBlock{row + 1}", 4.5, row * BLOCK_M, 12.0, tint))
    return entities


def build_range(new_uuid):
    entities = []
    # Left: a ramp up to a balcony (1.5 m high) for shooting from above. The ramp rises toward its local +Z.
    balcony_x_m = -9.0
    balcony_top_m = 1.5
    ramp_run_m = 4.0
    entities.append(
        {
            "name": "BalconyRamp",
            "tag": "Course",
            "uuid": new_uuid(),
            "components": {
                "Collider": hull_collider("ramp"),
                "StaticMesh": static_mesh("ramp", GRAY_LIGHT),
                "Transform": transform(
                    (balcony_x_m, balcony_top_m * 0.5, ramp_run_m * 0.5), IDENTITY, (3.0, balcony_top_m, ramp_run_m)
                ),
            },
        }
    )
    entities.append(
        solid_box(
            new_uuid,
            "Balcony",
            (balcony_x_m, balcony_top_m * 0.5, ramp_run_m + 2.0),
            (3.0, balcony_top_m, 4.0),
            ACCENT_BLUE,
        )
    )
    # Two pillars between the player and the stacks to shoot around.
    for name, x in (("PillarLeft", -2.5), ("PillarRight", 2.5)):
        entities.append(
            {
                "name": name,
                "tag": "Course",
                "uuid": new_uuid(),
                "components": {
                    "Collider": dict(box_collider(), shape="Cylinder"),
                    "StaticMesh": static_mesh("cylinder", GRAY_LIGHT),
                    "Transform": transform((x, 1.5, 6.0), IDENTITY, (0.8, 3.0, 0.8)),
                },
            }
        )
    # A backstop behind the stacks.
    entities.append(solid_box(new_uuid, "Backstop", (0.0, 2.0, 20.0), (24.0, 4.0, 0.6), GRAY_LIGHT, checker=True))
    return entities


def main():
    new_uuid = UuidAllocator(0xB00)
    camera_uuid = new_uuid()
    entities = [sun_and_sky(new_uuid), checker_ground(new_uuid), build_player(), build_camera(camera_uuid)]
    entities += build_view_model(new_uuid, camera_uuid)
    entities += build_block_stacks(new_uuid)
    entities += build_range(new_uuid)
    # Added after the rest so existing entities keep their uuids.
    effects = build_shot_effects(new_uuid, camera_uuid)
    launcher = entities[3]["components"]["ProjectileLauncher"]
    launcher["muzzle_flash"] = effects[0]["uuid"]
    launcher["impact_effect"] = effects[1]["uuid"]
    entities += effects
    scene = {
        "entities": entities,
        "required_game_module": "FirstPersonSample",
        "scene_name": "first_person_sample",
        "schema_version": 3,
    }
    os.makedirs(os.path.dirname(SCENE_PATH), exist_ok=True)
    write_canonical(SCENE_PATH, scene)
    print(f"wrote {os.path.relpath(SCENE_PATH, ROOT)} ({len(entities)} entities)")


if __name__ == "__main__":
    main()
