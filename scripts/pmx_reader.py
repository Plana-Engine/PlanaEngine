"""Minimal PMX 2.0 / 2.1 (MikuMikuDance model) reader.

Parses vertices, faces, textures, materials, bones (IK chains, append / "付与" bones, deform layers),
morphs (vertex, group, flip, bone, material, impulse; UV morph data is skipped), display frames,
rigid bodies, and joints. PMX 2.1 soft bodies are not parsed. Standard library only.

Values are returned exactly as stored: left-handed, +Y up, model facing -Z, ~0.08 m per unit,
angles in radians. `convert_pmx_to_gltf.py` owns the conversion to the engine frame.
"""

import struct
from dataclasses import dataclass, field

# Bone flag bits (PMX 2.0 specification).
BONE_TAIL_IS_BONE = 0x0001
BONE_IK = 0x0020
BONE_APPEND_LOCAL = 0x0080
BONE_APPEND_ROTATION = 0x0100
BONE_APPEND_TRANSLATION = 0x0200
BONE_FIXED_AXIS = 0x0400
BONE_LOCAL_AXIS = 0x0800
BONE_AFTER_PHYSICS = 0x1000
BONE_EXTERNAL_PARENT = 0x2000

MORPH_GROUP = 0
MORPH_VERTEX = 1
MORPH_BONE = 2
MORPH_UV_FIRST = 3
MORPH_UV_LAST = 7
MORPH_MATERIAL = 8
MORPH_FLIP = 9
MORPH_IMPULSE = 10
MORPH_KIND_NAMES = {
    0: "group",
    1: "vertex",
    2: "bone",
    3: "uv",
    4: "uv1",
    5: "uv2",
    6: "uv3",
    7: "uv4",
    8: "material",
    9: "flip",
    10: "impulse",
}


@dataclass
class PmxVertex:
    position: tuple
    normal: tuple
    uv: tuple
    bones: tuple
    weights: tuple
    edge_scale: float


@dataclass
class PmxMaterial:
    name: str
    name_en: str
    diffuse: tuple
    specular: tuple
    shininess: float
    ambient: tuple
    flags: int
    edge_color: tuple
    edge_size: float
    texture_index: int
    sphere_index: int
    sphere_mode: int
    toon_shared: int
    toon_index: int
    memo: str
    index_count: int

    @property
    def double_sided(self):
        return (self.flags & 0x01) != 0

    @property
    def has_edge(self):
        return (self.flags & 0x10) != 0


@dataclass
class PmxIkLink:
    bone: int
    has_limit: bool = False
    limit_min: tuple = (0.0, 0.0, 0.0)
    limit_max: tuple = (0.0, 0.0, 0.0)


@dataclass
class PmxIk:
    target: int
    loop_count: int
    limit_angle: float
    links: list = field(default_factory=list)  # [PmxIkLink], effector side first


@dataclass
class PmxBone:
    name: str
    name_en: str
    position: tuple
    parent: int
    layer: int
    flags: int
    tail_bone: int = -1
    tail_offset: tuple = (0.0, 0.0, 0.0)
    append_parent: int = -1
    append_ratio: float = 0.0
    fixed_axis: tuple = None
    local_axis_x: tuple = None
    local_axis_z: tuple = None
    external_parent_key: int = 0
    ik: PmxIk = None

    @property
    def is_ik(self):
        return self.ik is not None

    @property
    def after_physics(self):
        return (self.flags & BONE_AFTER_PHYSICS) != 0

    @property
    def append_rotation(self):
        return (self.flags & BONE_APPEND_ROTATION) != 0

    @property
    def append_translation(self):
        return (self.flags & BONE_APPEND_TRANSLATION) != 0

    @property
    def append_local(self):
        return (self.flags & BONE_APPEND_LOCAL) != 0


@dataclass
class PmxBoneMorphOffset:
    bone: int
    translation: tuple
    rotation: tuple  # quaternion (x, y, z, w)


@dataclass
class PmxMaterialMorphOffset:
    material: int  # -1 = every material
    operation: int  # 0 = multiply, 1 = add
    diffuse: tuple
    specular: tuple
    shininess: float
    ambient: tuple
    edge_color: tuple
    edge_size: float
    texture_tint: tuple
    sphere_tint: tuple
    toon_tint: tuple


@dataclass
class PmxImpulseMorphOffset:
    rigid_body: int
    local: bool
    velocity: tuple
    torque: tuple


@dataclass
class PmxMorph:
    name: str
    name_en: str
    panel: int
    kind: int
    vertex_offsets: list = field(default_factory=list)  # [(vertex_index, (dx, dy, dz))]
    group_offsets: list = field(default_factory=list)  # [(morph_index, ratio)] for group and flip morphs
    bone_offsets: list = field(default_factory=list)  # [PmxBoneMorphOffset]
    material_offsets: list = field(default_factory=list)  # [PmxMaterialMorphOffset]
    impulse_offsets: list = field(default_factory=list)  # [PmxImpulseMorphOffset]
    uv_offset_count: int = 0

    @property
    def kind_name(self):
        return MORPH_KIND_NAMES.get(self.kind, "unknown")


@dataclass
class PmxDisplayFrame:
    name: str
    name_en: str
    special: bool
    elements: list = field(default_factory=list)  # [(0 = bone / 1 = morph, index)]


@dataclass
class PmxRigidBody:
    name: str
    name_en: str
    bone: int
    group: int
    collision_mask: int  # bit i set = collides with group i (MMD's non-collision checkboxes are the cleared bits)
    shape: int  # 0 sphere, 1 box, 2 capsule
    size: tuple  # sphere (radius, -, -), box half extents, capsule (radius, height, -)
    position: tuple  # model space
    rotation: tuple  # Euler radians, applied Y then X then Z (R = Ry * Rx * Rz)
    mass: float
    linear_damping: float
    angular_damping: float
    restitution: float
    friction: float
    mode: int  # 0 follows bone (kinematic), 1 dynamic, 2 dynamic with bone position alignment


@dataclass
class PmxJoint:
    name: str
    name_en: str
    kind: int  # 0 = 6DOF spring (PMX 2.0 only defines this one)
    rigid_a: int
    rigid_b: int
    position: tuple
    rotation: tuple
    translation_min: tuple
    translation_max: tuple
    rotation_min: tuple
    rotation_max: tuple
    spring_translation: tuple
    spring_rotation: tuple


@dataclass
class PmxModel:
    version: float = 2.0
    name: str = ""
    name_en: str = ""
    comment: str = ""
    vertices: list = field(default_factory=list)
    indices: list = field(default_factory=list)
    textures: list = field(default_factory=list)
    materials: list = field(default_factory=list)
    bones: list = field(default_factory=list)
    morphs: list = field(default_factory=list)
    display_frames: list = field(default_factory=list)
    rigid_bodies: list = field(default_factory=list)
    joints: list = field(default_factory=list)


class _Reader:
    def __init__(self, data):
        self.data = data
        self.offset = 0
        self.encoding = "utf-16-le"

    def unpack(self, struct_format):
        size = struct.calcsize(struct_format)
        values = struct.unpack_from(struct_format, self.data, self.offset)
        self.offset += size
        return values

    def one(self, struct_format):
        return self.unpack(struct_format)[0]

    def text(self):
        length = self.one("<i")
        raw = self.data[self.offset : self.offset + length]
        self.offset += length
        return raw.decode(self.encoding, errors="replace")

    def index(self, size, signed=True):
        if size == 1:
            return self.one("<b" if signed else "<B")
        if size == 2:
            return self.one("<h" if signed else "<H")
        return self.one("<i")

    def at_end(self):
        return self.offset >= len(self.data)


def _read_bone(reader, bone_size):
    name, name_en = reader.text(), reader.text()
    position = reader.unpack("<3f")
    parent = reader.index(bone_size)
    layer = reader.one("<i")
    flags = reader.one("<H")
    bone = PmxBone(name, name_en, position, parent, layer, flags)
    if flags & BONE_TAIL_IS_BONE:
        bone.tail_bone = reader.index(bone_size)
    else:
        bone.tail_offset = reader.unpack("<3f")
    if flags & (BONE_APPEND_ROTATION | BONE_APPEND_TRANSLATION):
        bone.append_parent = reader.index(bone_size)
        bone.append_ratio = reader.one("<f")
    if flags & BONE_FIXED_AXIS:
        bone.fixed_axis = reader.unpack("<3f")
    if flags & BONE_LOCAL_AXIS:
        bone.local_axis_x = reader.unpack("<3f")
        bone.local_axis_z = reader.unpack("<3f")
    if flags & BONE_EXTERNAL_PARENT:
        bone.external_parent_key = reader.one("<i")
    if flags & BONE_IK:
        ik = PmxIk(reader.index(bone_size), reader.one("<i"), reader.one("<f"))
        for _ in range(reader.one("<i")):
            link = PmxIkLink(reader.index(bone_size))
            if reader.one("<B"):
                link.has_limit = True
                link.limit_min = reader.unpack("<3f")
                link.limit_max = reader.unpack("<3f")
            ik.links.append(link)
        bone.ik = ik
    return bone


def _read_morph(reader, path, sizes):
    vertex_size, bone_size, material_size, morph_size, rigid_size = sizes
    name, name_en = reader.text(), reader.text()
    panel = reader.one("<B")
    kind = reader.one("<B")
    morph = PmxMorph(name, name_en, panel, kind)
    for _ in range(reader.one("<i")):
        if kind in (MORPH_GROUP, MORPH_FLIP):
            morph.group_offsets.append((reader.index(morph_size), reader.one("<f")))
        elif kind == MORPH_VERTEX:
            vertex_index = reader.index(vertex_size, signed=False)
            morph.vertex_offsets.append((vertex_index, reader.unpack("<3f")))
        elif kind == MORPH_BONE:
            morph.bone_offsets.append(
                PmxBoneMorphOffset(reader.index(bone_size), reader.unpack("<3f"), reader.unpack("<4f"))
            )
        elif MORPH_UV_FIRST <= kind <= MORPH_UV_LAST:
            reader.index(vertex_size, signed=False)
            reader.offset += 16
            morph.uv_offset_count += 1
        elif kind == MORPH_MATERIAL:
            material = reader.index(material_size)
            operation = reader.one("<B")
            values = reader.unpack("<28f")
            morph.material_offsets.append(
                PmxMaterialMorphOffset(
                    material,
                    operation,
                    values[0:4],
                    values[4:7],
                    values[7],
                    values[8:11],
                    values[11:15],
                    values[15],
                    values[16:20],
                    values[20:24],
                    values[24:28],
                )
            )
        elif kind == MORPH_IMPULSE:
            rigid = reader.index(rigid_size)
            local = reader.one("<B") != 0
            morph.impulse_offsets.append(
                PmxImpulseMorphOffset(rigid, local, reader.unpack("<3f"), reader.unpack("<3f"))
            )
        else:
            raise ValueError(f"{path}: unknown morph type {kind}")
    return morph


def read_pmx(path):
    with open(path, "rb") as handle:
        reader = _Reader(handle.read())

    if reader.data[:4] != b"PMX ":
        raise ValueError(f"{path}: not a PMX file")
    reader.offset = 4
    version = reader.one("<f")
    if version < 2.0:
        raise ValueError(f"{path}: unsupported PMX version {version}")
    globals_count = reader.one("<B")
    settings = reader.unpack(f"<{globals_count}B")
    reader.encoding = "utf-8" if settings[0] == 1 else "utf-16-le"
    extra_uv_count, vertex_size, texture_size, material_size, bone_size, morph_size, rigid_size = settings[1:8]

    model = PmxModel(version=version)
    model.name = reader.text()
    model.name_en = reader.text()
    model.comment = reader.text()
    reader.text()  # English comment

    for _ in range(reader.one("<i")):
        position = reader.unpack("<3f")
        normal = reader.unpack("<3f")
        uv = reader.unpack("<2f")
        reader.offset += 16 * extra_uv_count
        deform = reader.one("<B")
        if deform == 0:
            bones, weights = (reader.index(bone_size),), (1.0,)
        elif deform == 1:
            first, second = reader.index(bone_size), reader.index(bone_size)
            weight = reader.one("<f")
            bones, weights = (first, second), (weight, 1.0 - weight)
        elif deform in (2, 4):
            bones = tuple(reader.index(bone_size) for _ in range(4))
            weights = reader.unpack("<4f")
        elif deform == 3:
            first, second = reader.index(bone_size), reader.index(bone_size)
            weight = reader.one("<f")
            reader.offset += 36  # SDEF C / R0 / R1 (treated as linear BDEF2)
            bones, weights = (first, second), (weight, 1.0 - weight)
        else:
            raise ValueError(f"{path}: unknown vertex deform type {deform}")
        edge_scale = reader.one("<f")
        model.vertices.append(PmxVertex(position, normal, uv, bones, weights, edge_scale))

    index_count = reader.one("<i")
    model.indices = [reader.index(vertex_size, signed=False) for _ in range(index_count)]

    model.textures = [reader.text() for _ in range(reader.one("<i"))]

    for _ in range(reader.one("<i")):
        name, name_en = reader.text(), reader.text()
        diffuse = reader.unpack("<4f")
        specular = reader.unpack("<3f")
        shininess = reader.one("<f")
        ambient = reader.unpack("<3f")
        flags = reader.one("<B")
        edge_color = reader.unpack("<4f")
        edge_size = reader.one("<f")
        texture_index = reader.index(texture_size)
        sphere_index = reader.index(texture_size)
        sphere_mode = reader.one("<B")
        toon_shared = reader.one("<B")
        toon_index = reader.one("<B") if toon_shared else reader.index(texture_size)
        memo = reader.text()
        surface_count = reader.one("<i")
        model.materials.append(
            PmxMaterial(
                name,
                name_en,
                diffuse,
                specular,
                shininess,
                ambient,
                flags,
                edge_color,
                edge_size,
                texture_index,
                sphere_index,
                sphere_mode,
                toon_shared,
                toon_index,
                memo,
                surface_count,
            )
        )

    model.bones = [_read_bone(reader, bone_size) for _ in range(reader.one("<i"))]

    sizes = (vertex_size, bone_size, material_size, morph_size, rigid_size)
    model.morphs = [_read_morph(reader, path, sizes) for _ in range(reader.one("<i"))]

    for _ in range(reader.one("<i")):
        frame = PmxDisplayFrame(reader.text(), reader.text(), reader.one("<B") != 0)
        for _ in range(reader.one("<i")):
            target = reader.one("<B")
            frame.elements.append((target, reader.index(morph_size if target == 1 else bone_size)))
        model.display_frames.append(frame)

    if reader.at_end():  # Some exporters stop after the display frames.
        return model
    for _ in range(reader.one("<i")):
        name, name_en = reader.text(), reader.text()
        bone = reader.index(bone_size)
        group = reader.one("<B")
        mask = reader.one("<H")
        shape = reader.one("<B")
        size, position, rotation = reader.unpack("<3f"), reader.unpack("<3f"), reader.unpack("<3f")
        mass, linear_damping, angular_damping, restitution, friction = reader.unpack("<5f")
        mode = reader.one("<B")
        model.rigid_bodies.append(
            PmxRigidBody(
                name,
                name_en,
                bone,
                group,
                mask,
                shape,
                size,
                position,
                rotation,
                mass,
                linear_damping,
                angular_damping,
                restitution,
                friction,
                mode,
            )
        )

    if reader.at_end():
        return model
    for _ in range(reader.one("<i")):
        name, name_en = reader.text(), reader.text()
        kind = reader.one("<B")
        rigid_a, rigid_b = reader.index(rigid_size), reader.index(rigid_size)
        vectors = [reader.unpack("<3f") for _ in range(8)]
        model.joints.append(PmxJoint(name, name_en, kind, rigid_a, rigid_b, *vectors))

    return model
