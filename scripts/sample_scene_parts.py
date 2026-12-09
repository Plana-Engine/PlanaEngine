"""Scene JSON building blocks shared by the sample game scene scripts (build_*_sample_scene.py).

Each function returns plain dicts in the scene file format (snake_case component fields, schema_version 5).
"""

import math
import uuid
from pathlib import Path

from format_json import write_canonical

ZERO_UUID = "00000000-0000-0000-0000-000000000000"
IDENTITY = (1.0, 0.0, 0.0, 0.0)

GRAY_LIGHT = (0.8, 0.79, 0.77, 1.0)
GRAY_MID = (0.6, 0.59, 0.57, 1.0)
ACCENT_BLUE = (0.22, 0.5, 0.92, 1.0)
ACCENT_ORANGE = (0.95, 0.55, 0.18, 1.0)
GOAL_GREEN = (0.3, 0.85, 0.45, 1.0)


# Every entity in a committed scene has uuid = entity_uuid(scene_name, entity_name): the same each time a script runs,
# and different from every entity of every other scene, so scenes can later be mixed (prefabs, streamed cells).
SCENE_ENTITY_NAMESPACE = uuid.UUID("6f1d2b1e-4c1a-5d0e-9a57-91a2c3e4f5a6")


def entity_uuid(scene_name, entity_name):
    return str(uuid.uuid5(SCENE_ENTITY_NAMESPACE, f"{scene_name}/{entity_name}"))


def assign_entity_uuids(scene):
    """Gives every entity its entity_uuid and rewrites every reference to its old uuid (ChildOf parents, camera targets,
    timeline tracks...). Entity names must be unique within the scene."""
    names = [entity["name"] for entity in scene["entities"]]
    repeated = sorted({name for name in names if names.count(name) > 1})
    if repeated:
        raise ValueError(f"scene {scene['scene_name']}: entity names must be unique, repeated: {repeated}")
    renamed = {entity["uuid"]: entity_uuid(scene["scene_name"], entity["name"]) for entity in scene["entities"]}

    def rewrite(value):
        if isinstance(value, dict):
            return {key: rewrite(item) for key, item in value.items()}
        if isinstance(value, list):
            return [rewrite(item) for item in value]
        return renamed.get(value, value) if isinstance(value, str) else value

    scene["entities"] = rewrite(scene["entities"])
    return scene


def write_scene(path, scene):
    """Writes a generated scene file. The uuids a script gives its entities only link them to each other; this replaces
    each one with entity_uuid(scene_name, entity_name)."""
    write_canonical(Path(path), assign_entity_uuids(scene))


def player(slot, controlled_uuid, placeholder_uuid=ZERO_UUID):
    """A person playing (the Player component): input slot `slot` steers the entity `controlled_uuid`. The name is
    PlayerSlot<slot>, so a scene holds one per slot."""
    return {
        "name": f"PlayerSlot{slot}",
        "uuid": placeholder_uuid,
        "components": {"Player": {"controlled": controlled_uuid, "slot": slot}},
    }


def stable_uuid(base, index):
    """A placeholder uuid a scene script uses to link entities before write_scene names them."""
    return f"00000000-0000-4000-8000-{base + index:012x}"


def normalize(v):
    length = math.sqrt(sum(c * c for c in v))
    return [c / length for c in v]


class UuidAllocator:
    """Hands out placeholder uuids (stable_uuid) in order; write_scene replaces them."""

    def __init__(self, base):
        self.base = base
        self.next_index = 1

    def __call__(self):
        value = stable_uuid(self.base, self.next_index)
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


def _cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def facing_rotation(forward):
    """Quaternion [w, x, y, z] turning the engine's forward (-Z) onto forward without roll (core::RotationFacing):
    up stays as close to +Y as it can, and straight up or down -Z takes its place."""
    back = [-c for c in normalize(forward)]
    up_hint = [0.0, 0.0, -1.0] if abs(back[1]) > 0.9999 else [0.0, 1.0, 0.0]
    right = normalize(_cross(up_hint, back))
    up = _cross(back, right)
    # Columns right, up, back; Shepperd's method picks the largest diagonal term for precision.
    m00, m10, m20 = right
    m01, m11, m21 = up
    m02, m12, m22 = back
    trace = m00 + m11 + m22
    if trace > 0.0:
        s = 2.0 * math.sqrt(trace + 1.0)
        quaternion = [0.25 * s, (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s]
    elif m00 > m11 and m00 > m22:
        s = 2.0 * math.sqrt(1.0 + m00 - m11 - m22)
        quaternion = [(m21 - m12) / s, 0.25 * s, (m01 + m10) / s, (m02 + m20) / s]
    elif m11 > m22:
        s = 2.0 * math.sqrt(1.0 + m11 - m00 - m22)
        quaternion = [(m02 - m20) / s, (m01 + m10) / s, 0.25 * s, (m12 + m21) / s]
    else:
        s = 2.0 * math.sqrt(1.0 + m22 - m00 - m11)
        quaternion = [(m10 - m01) / s, (m02 + m20) / s, (m12 + m21) / s, 0.25 * s]
    if quaternion[0] < 0.0:
        quaternion = [-c for c in quaternion]
    return [round(c, 7) + 0.0 for c in normalize(quaternion)]


def sun_transform(toward_sun):
    """Transform of a DirectionalLight entity: it shines along its forward, so it faces away from the sun."""
    return transform((0.0, 0.0, 0.0), facing_rotation([-c for c in toward_sun]))


def transform(position, rotation=IDENTITY, scale=(1.0, 1.0, 1.0)):
    return {
        "position": [round(c, 4) for c in position],
        "rotation": list(rotation),
        "scale": [round(c, 4) for c in scale],
    }


def child_of(parent_uuid):
    """ChildOf component: the entity's Transform is then relative to the parent (parent axes: -Z forward, +X right,
    +Y up; scale multiplies the parent's)."""
    return {"parent": parent_uuid}


def mesh(
    mesh_asset_path,
    cast_shadows=True,
    material="",
    tint=(1.0, 1.0, 1.0, 1.0),
    uv_scale=(1.0, 1.0),
    shading="FromMaterial",
):
    """The Mesh component and, when the material differs from the mesh's own, a MaterialOverride: spread it into an
    entity's components ({**mesh(...), "Transform": ...})."""
    components = {"Mesh": {"cast_shadows": cast_shadows, "mesh_asset_path": mesh_asset_path}}
    material_override = {
        "material_asset_path": material,
        "shading_model": shading,
        "tint_color": list(tint),
        "uv_scale": list(uv_scale),
    }
    if material_override != {
        "material_asset_path": "",
        "shading_model": "FromMaterial",
        "tint_color": [1.0, 1.0, 1.0, 1.0],
        "uv_scale": [1.0, 1.0],
    }:
        components["MaterialOverride"] = material_override
    return components


def static_mesh(shape, tint, uv_scale=(1.0, 1.0), checker=False, shading="FromMaterial", cast_shadows=True):
    """Mesh (and MaterialOverride) components of a built-in engine primitive."""
    return mesh(
        f"engine://primitives/{shape}",
        cast_shadows,
        "engine://materials/checker" if checker else "",
        tint,
        uv_scale,
        shading,
    )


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
        "continuous_collision_detection": False,
        "enabled": True,
        "gravity_factor": 1.0,
        "initial_angular_velocity_rad_per_sec": [0.0, 0.0, 0.0],
        "initial_linear_velocity_mps": [0.0, 0.0, 0.0],
        "layer": "DynamicProp",
        "linear_damping": linear_damping,
        "mass_kg": mass_kg,
        "motion_kind": "Dynamic",
    }


def solid_box(new_uuid, name, center, size, tint, rotation=IDENTITY, checker=False, tag="Course"):
    uv_scale = (max(size[0], size[2]), max(size[1], 1.0)) if checker else (1.0, 1.0)
    return {
        "name": name,
        "uuid": new_uuid(),
        "components": {
            "Tag": {"tag": tag},
            "Collider": box_collider(),
            **static_mesh("box", tint, uv_scale, checker),
            "Transform": transform(center, rotation, size),
        },
    }


def dynamic_box(new_uuid, name, center, size, mass_kg, tint, surface="Wood"):
    return {
        "name": name,
        "uuid": new_uuid(),
        "components": {
            "Tag": {"tag": "DynamicProp"},
            "Collider": box_collider(surface),
            "RigidBody": dynamic_body(mass_kg),
            **static_mesh("box", tint),
            "Transform": transform(center, IDENTITY, size),
        },
    }


def sun_and_sky(new_uuid):
    """Clear midday: the sun outshines the sky several times, and the "outdoor_day" look keeps the picture bright."""
    return {
        "name": "SunAndSky",
        "uuid": new_uuid(),
        "components": {
            "Tag": {"tag": "Environment"},
            "DirectionalLight": {
                "color": [1.0, 0.94, 0.84],
                "illuminance_lux": 105000.0,
                "shadow_cascade_count": 4,
                "shadow_map_resolution": 1024,
                "shadow_max_distance_m": 80.0,
                "shadow_normal_bias": 0.025,
            },
            "Environment": {
                "ground_color": [0.16, 0.15, 0.14],
                "post_process_profile": "outdoor_day",
                "sky_horizon_color": [0.7, 0.84, 1.0],
                "sky_luminance_nits": 17000.0,
                "sky_zenith_color": [0.18, 0.42, 0.9],
            },
            "Transform": sun_transform([-0.45, 0.78, 0.43]),
        },
    }


def checker_ground(new_uuid, center_z_m=-10.0, size_m=80.0):
    """Flat checker ground; its box collider sits just below y = 0."""
    return {
        "name": "Ground",
        "uuid": new_uuid(),
        "components": {
            "Tag": {"tag": "Course"},
            "Collider": dict(box_collider(), local_offset=[0.0, -0.5, 0.0]),
            **static_mesh("plane", GRAY_MID, (size_m * 0.5, size_m * 0.5), checker=True),
            "Transform": transform((0.0, 0.0, center_z_m), IDENTITY, (size_m, 1.0, size_m)),
        },
    }


def particle_effect(effect_path, enabled=True):
    """ParticleEffect component playing the .particle.json file at effect_path (a game:// or engine:// path)."""
    return {"effect_path": effect_path, "enabled": enabled}
