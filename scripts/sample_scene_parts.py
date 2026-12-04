"""Scene JSON building blocks shared by the sample game scene scripts (build_*_sample_scene.py).

Each function returns plain dicts in the scene file format (snake_case component fields, schema_version 3).
"""

import math

ZERO_UUID = "00000000-0000-0000-0000-000000000000"
IDENTITY = (1.0, 0.0, 0.0, 0.0)

GRAY_LIGHT = (0.8, 0.79, 0.77, 1.0)
GRAY_MID = (0.6, 0.59, 0.57, 1.0)
ACCENT_BLUE = (0.22, 0.5, 0.92, 1.0)
ACCENT_ORANGE = (0.95, 0.55, 0.18, 1.0)
GOAL_GREEN = (0.3, 0.85, 0.45, 1.0)


class UuidAllocator:
    """Stable uuids 00000000-0000-4000-8000-<base + n>, so regenerating a scene keeps every entity's uuid."""

    def __init__(self, base):
        self.base = base
        self.next_index = 1

    def __call__(self):
        value = f"00000000-0000-4000-8000-{self.base + self.next_index:012x}"
        self.next_index += 1
        return value


def rotation_y(degrees):
    """Quaternion [w, x, y, z] turning about +Y."""
    half = math.radians(degrees) * 0.5
    return (round(math.cos(half), 7), 0.0, round(math.sin(half), 7), 0.0)


def rotation_x(degrees):
    """Quaternion [w, x, y, z] turning about +X (+90 turns local +Y into +Z)."""
    half = math.radians(degrees) * 0.5
    return (round(math.cos(half), 7), round(math.sin(half), 7), 0.0, 0.0)


def transform(position, rotation=IDENTITY, scale=(1.0, 1.0, 1.0)):
    return {
        "local_offset": [0.0, 0.0, 0.0],
        "local_rotation": [1.0, 0.0, 0.0, 0.0],
        "parent_uuid": ZERO_UUID,
        "position": [round(c, 4) for c in position],
        "rotation": list(rotation),
        "scale": [round(c, 4) for c in scale],
    }


def child_transform(parent_uuid, local_offset, local_rotation=IDENTITY, scale=(1.0, 1.0, 1.0)):
    """Transform that follows parent_uuid at local_offset (parent axes: +Z forward, -X right, +Y up)."""
    value = transform((0.0, 0.0, 0.0), IDENTITY, scale)
    value["parent_uuid"] = parent_uuid
    value["local_offset"] = [round(c, 4) for c in local_offset]
    value["local_rotation"] = list(local_rotation)
    return value


def static_mesh(shape, tint, uv_scale=(1.0, 1.0), checker=False, shading="FromMaterial", cast_shadows=True):
    return {
        "cast_shadows": cast_shadows,
        "material_override_path": "engine://materials/checker" if checker else "",
        "mesh_asset_path": f"engine://primitives/{shape}",
        "shading_override": shading,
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
    """Convex hull of a built-in primitive (ramp, cone); the Transform scale sizes it like the mesh."""
    collider = box_collider(surface)
    collider["mesh_asset_path"] = f"engine://primitives/{shape}"
    collider["shape"] = "ConvexHull"
    return collider


def dynamic_body(mass_kg, angular_damping=0.15, linear_damping=0.08):
    return {
        "allow_sleeping": True,
        "angular_damping": angular_damping,
        "angular_velocity_rad": [0.0, 0.0, 0.0],
        "continuous_collision_detection": False,
        "enabled": True,
        "gravity_factor": 1.0,
        "layer": "DynamicProp",
        "linear_damping": linear_damping,
        "linear_velocity": [0.0, 0.0, 0.0],
        "lock_rotation_x": False,
        "lock_rotation_y": False,
        "lock_rotation_z": False,
        "mass_kg": mass_kg,
        "motion_kind": "Dynamic",
    }


def solid_box(new_uuid, name, center, size, tint, rotation=IDENTITY, checker=False, tag="Course"):
    uv_scale = (max(size[0], size[2]), max(size[1], 1.0)) if checker else (1.0, 1.0)
    return {
        "name": name,
        "tag": tag,
        "uuid": new_uuid(),
        "components": {
            "Collider": box_collider(),
            "StaticMesh": static_mesh("box", tint, uv_scale, checker),
            "Transform": transform(center, rotation, size),
        },
    }


def dynamic_box(new_uuid, name, center, size, mass_kg, tint, surface="Wood"):
    return {
        "name": name,
        "tag": "DynamicProp",
        "uuid": new_uuid(),
        "components": {
            "Collider": box_collider(surface),
            "RigidBody": dynamic_body(mass_kg),
            "StaticMesh": static_mesh("box", tint),
            "Transform": transform(center, IDENTITY, size),
        },
    }


def sun_and_sky(new_uuid):
    """Clear midday: the sun outshines the sky several times, and the "outdoor_day" look keeps the picture bright."""
    return {
        "name": "SunAndSky",
        "tag": "Environment",
        "uuid": new_uuid(),
        "components": {
            "DirectionalLight": {
                "color": [1.0, 0.94, 0.84],
                "illuminance_lux": 105000.0,
                "shadow_cascade_count": 4,
                "shadow_map_resolution": 1024,
                "shadow_max_distance": 80.0,
                "shadow_normal_bias": 0.025,
                "sun_direction": [0.45, 0.78, -0.43],
            },
            "Environment": {
                "ground_color": [0.16, 0.15, 0.14],
                "post_process_profile": "outdoor_day",
                "sky_horizon_color": [0.7, 0.84, 1.0],
                "sky_luminance_nits": 17000.0,
                "sky_zenith_color": [0.18, 0.42, 0.9],
            },
        },
    }


def checker_ground(new_uuid, center_z_m=10.0, size_m=80.0):
    """Flat checker ground; its box collider sits just below y = 0."""
    return {
        "name": "Ground",
        "tag": "Course",
        "uuid": new_uuid(),
        "components": {
            "Collider": dict(box_collider(), local_offset=[0.0, -0.5, 0.0]),
            "StaticMesh": static_mesh("plane", GRAY_MID, (size_m * 0.5, size_m * 0.5), checker=True),
            "Transform": transform((0.0, 0.0, center_z_m), IDENTITY, (size_m, 1.0, size_m)),
        },
    }


def particle_emitter(**fields):
    """ParticleEmitter component: engine defaults overridden by fields (snake_case keys, e.g. burst_count=12)."""
    emitter = {
        "acceleration_mps2": [0.0, 0.0, 0.0],
        "blend_mode": "AlphaBlend",
        "burst_count": 16,
        "cone_angle_deg": 25.0,
        "drag_per_sec": 0.0,
        "emissive_nits": 0.0,
        "enabled": True,
        "end_color": [1.0, 1.0, 1.0, 0.0],
        "end_size_m": 0.2,
        "lifetime_sec": 1.0,
        "lifetime_variation_ratio": 0.25,
        "lit": True,
        "max_particles": 256,
        "spawn_radius_m": 0.0,
        "spawn_rate_per_sec": 0.0,
        "speed_mps": 2.0,
        "speed_variation_ratio": 0.3,
        "start_color": [1.0, 1.0, 1.0, 1.0],
        "start_size_m": 0.1,
    }
    for key, value in fields.items():
        if key not in emitter:
            raise KeyError(f"unknown ParticleEmitter field: {key}")
        emitter[key] = list(value) if isinstance(value, tuple) else value
    return emitter
