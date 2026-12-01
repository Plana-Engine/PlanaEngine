"""Minimal PMX 2.0 / 2.1 (MikuMikuDance model) reader: vertices, faces, textures, materials, bones, morphs.

Standard library only. Display frames, rigid bodies, joints, and soft bodies are not parsed (the
engine's secondary motion uses SpringBone data, not MMD rigid bodies). Coordinates are returned
exactly as stored (left-handed, Y up, model facing -Z, ~0.08 m per unit).
"""

import struct
from dataclasses import dataclass, field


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
class PmxBone:
    name: str
    name_en: str
    position: tuple
    parent: int
    layer: int
    flags: int
    tail_bone: int = -1
    tail_offset: tuple = (0.0, 0.0, 0.0)
    is_ik: bool = False


@dataclass
class PmxMorph:
    name: str
    name_en: str
    panel: int
    kind: int
    vertex_offsets: list = field(default_factory=list)  # [(vertex_index, (dx, dy, dz))]


@dataclass
class PmxModel:
    name: str = ""
    name_en: str = ""
    comment: str = ""
    vertices: list = field(default_factory=list)
    indices: list = field(default_factory=list)
    textures: list = field(default_factory=list)
    materials: list = field(default_factory=list)
    bones: list = field(default_factory=list)
    morphs: list = field(default_factory=list)


class _Reader:
    def __init__(self, data):
        self.data = data
        self.offset = 0
        self.encoding = "utf-16-le"

    def unpack(self, fmt):
        size = struct.calcsize(fmt)
        values = struct.unpack_from(fmt, self.data, self.offset)
        self.offset += size
        return values

    def one(self, fmt):
        return self.unpack(fmt)[0]

    def text(self):
        length = self.one("<i")
        raw = self.data[self.offset:self.offset + length]
        self.offset += length
        return raw.decode(self.encoding, errors="replace")

    def index(self, size, signed=True):
        if size == 1:
            return self.one("<b" if signed else "<B")
        if size == 2:
            return self.one("<h" if signed else "<H")
        return self.one("<i")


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

    model = PmxModel()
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
        model.materials.append(PmxMaterial(
            name, name_en, diffuse, specular, shininess, ambient, flags, edge_color, edge_size,
            texture_index, sphere_index, sphere_mode, toon_shared, toon_index, memo, surface_count))

    for _ in range(reader.one("<i")):
        name, name_en = reader.text(), reader.text()
        position = reader.unpack("<3f")
        parent = reader.index(bone_size)
        layer = reader.one("<i")
        flags = reader.one("<H")
        bone = PmxBone(name, name_en, position, parent, layer, flags)
        if flags & 0x0001:
            bone.tail_bone = reader.index(bone_size)
        else:
            bone.tail_offset = reader.unpack("<3f")
        if flags & 0x0300:
            reader.index(bone_size)
            reader.one("<f")
        if flags & 0x0400:
            reader.offset += 12
        if flags & 0x0800:
            reader.offset += 24
        if flags & 0x2000:
            reader.one("<i")
        if flags & 0x0020:
            bone.is_ik = True
            reader.index(bone_size)
            reader.one("<i")
            reader.one("<f")
            for _ in range(reader.one("<i")):
                reader.index(bone_size)
                if reader.one("<B"):
                    reader.offset += 24
        model.bones.append(bone)

    for _ in range(reader.one("<i")):
        name, name_en = reader.text(), reader.text()
        panel = reader.one("<B")
        kind = reader.one("<B")
        morph = PmxMorph(name, name_en, panel, kind)
        for _ in range(reader.one("<i")):
            if kind == 0 or kind == 9:
                reader.index(morph_size)
                reader.one("<f")
            elif kind == 1:
                vertex_index = reader.index(vertex_size, signed=False)
                morph.vertex_offsets.append((vertex_index, reader.unpack("<3f")))
            elif kind == 2:
                reader.index(bone_size)
                reader.offset += 28
            elif 3 <= kind <= 7:
                reader.index(vertex_size, signed=False)
                reader.offset += 16
            elif kind == 8:
                reader.index(material_size)
                reader.offset += 1 + 112
            elif kind == 10:
                reader.index(rigid_size)
                reader.offset += 1 + 24
            else:
                raise ValueError(f"{path}: unknown morph type {kind}")
        model.morphs.append(morph)

    return model
