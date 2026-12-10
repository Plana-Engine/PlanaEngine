"""Scene JSON building blocks shared by the scene generator scripts (generate_*_scene.py) and migrate_scenes.py.

Each function returns plain dicts in the scene file format (snake_case component fields, schema_version 5).
"""

import math
import uuid
from pathlib import Path

from format_json import write_canonical

ZERO_UUID = "00000000-0000-0000-0000-000000000000"
IDENTITY = (1.0, 0.0, 0.0, 0.0)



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
















