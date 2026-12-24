"""Triangle meshes as numpy arrays: smooth normals, reading the parts of a glTF file and writing one, for the scripts
that build models out of scans and generated shapes."""

import json
from dataclasses import dataclass

import numpy as np

COMPONENT_TYPES = {5121: "u1", 5123: "<u2", 5125: "<u4", 5126: "<f4"}
COMPONENT_COUNTS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}


@dataclass
class Part:
    """`triangles` indexes the vertices, three per row; `material` is the material's index in its glTF file."""

    positions: np.ndarray
    normals: np.ndarray
    uvs: np.ndarray
    triangles: np.ndarray
    material: int = 0


def smooth_normals(positions, triangles, decimals):
    """Averages the triangles around each place, also across the vertices there that only differ in uv."""
    a, b, c = (positions[triangles[:, corner]] for corner in range(3))
    shared = np.unique(np.round(positions, decimals), axis=0, return_inverse=True)[1].ravel()
    normals = np.zeros((shared.max() + 1, 3))
    for corner in range(3):
        np.add.at(normals, shared[triangles[:, corner]], np.cross(b - a, c - a))
    normals = normals[shared]
    return normals / np.maximum(np.linalg.norm(normals, axis=1, keepdims=True), 1e-12)


def join(parts):
    """One part out of several, with the first one's material."""
    first_vertex = np.cumsum([0] + [len(part.positions) for part in parts])
    return Part(
        np.concatenate([part.positions for part in parts]),
        np.concatenate([part.normals for part in parts]),
        np.concatenate([part.uvs for part in parts]),
        np.concatenate([part.triangles + first for part, first in zip(parts, first_vertex[:-1], strict=True)]),
        parts[0].material,
    )


def grid_triangles(rows, columns, first=0):
    """Two triangles per cell of a grid with rows x columns cells whose vertices lie row by row."""
    row, column = np.meshgrid(np.arange(rows), np.arange(columns), indexing="ij")
    corner = first + (row * (columns + 1) + column).ravel()
    below = corner + columns + 1
    return np.stack([corner, corner + 1, below, corner + 1, below + 1, below], 1).reshape(-1, 3)


def read_parts(path):
    """[(mesh name, part)] for every primitive in a glTF file, without the nodes' placement."""
    document = json.loads(path.read_text(encoding="utf-8"))
    buffers = [(path.parent / buffer["uri"]).read_bytes() for buffer in document["buffers"]]

    def read(index):
        accessor = document["accessors"][index]
        view = document["bufferViews"][accessor["bufferView"]]
        kind, width = np.dtype(COMPONENT_TYPES[accessor["componentType"]]), COMPONENT_COUNTS[accessor["type"]]
        if view.get("byteStride", kind.itemsize * width) != kind.itemsize * width:
            raise ValueError(f"{path}: interleaved vertices are not supported")
        offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
        return np.frombuffer(buffers[view["buffer"]], kind, accessor["count"] * width, offset).reshape(-1, width)

    parts = []
    for mesh in document["meshes"]:
        for primitive in mesh["primitives"]:
            attributes = primitive["attributes"]
            part = Part(
                read(attributes["POSITION"]),
                read(attributes["NORMAL"]),
                read(attributes["TEXCOORD_0"]),
                read(primitive["indices"]).reshape(-1, 3).astype(np.int64),
                primitive.get("material", 0),
            )
            parts.append((mesh["name"], part))
    return parts


class GltfWriter:
    """Every mesh gets a node of its own at the origin."""

    def __init__(self, generator):
        self.binary = bytearray()
        self.document = {
            "asset": {"version": "2.0", "generator": generator},
            "scene": 0,
            "scenes": [{"nodes": []}],
            "nodes": [],
            "meshes": [],
            "materials": [],
            "images": [],
            "samplers": [{"wrapS": 10497, "wrapT": 10497}],
            "textures": [],
            "accessors": [],
            "bufferViews": [],
        }

    def add_material(self, name, base_color, normal, orm, *, emissive=None, emissive_strength=1.0, alpha_cutoff=None):
        """Takes image paths relative to the glTF file, `orm` as occlusion, roughness and metallic; returns the index
        for Part.material."""
        orm_texture = self._add_texture(orm)
        material = {
            "name": name,
            "normalTexture": self._add_texture(normal),
            "occlusionTexture": orm_texture,
            "pbrMetallicRoughness": {
                "baseColorTexture": self._add_texture(base_color),
                "metallicRoughnessTexture": orm_texture,
            },
        }
        if emissive:
            extension = "KHR_materials_emissive_strength"
            material["emissiveTexture"] = self._add_texture(emissive)
            material["emissiveFactor"] = [1, 1, 1]
            material["extensions"] = {extension: {"emissiveStrength": emissive_strength}}
            self.document["extensionsUsed"] = [extension]
        if alpha_cutoff is not None:
            material.update({"alphaMode": "MASK", "alphaCutoff": alpha_cutoff, "doubleSided": True})
        self.document["materials"].append(material)
        return len(self.document["materials"]) - 1

    def add_mesh(self, name, part):
        position = self._add_accessor(part.positions, "<f4", 34962)
        self.document["accessors"][position]["min"] = part.positions.astype("<f4").min(0).tolist()
        self.document["accessors"][position]["max"] = part.positions.astype("<f4").max(0).tolist()
        attributes = {
            "POSITION": position,
            "NORMAL": self._add_accessor(part.normals, "<f4", 34962),
            "TEXCOORD_0": self._add_accessor(part.uvs, "<f4", 34962),
        }
        indices = self._add_accessor(part.triangles.reshape(-1, 1), "<u4", 34963)
        primitive = {"attributes": attributes, "indices": indices, "material": part.material}
        index = len(self.document["meshes"])
        self.document["meshes"].append({"name": name, "primitives": [primitive]})
        self.document["nodes"].append({"mesh": index, "name": name})
        self.document["scenes"][0]["nodes"].append(index)

    def write(self, path):
        """Writes the .gltf and the .bin beside it."""
        binary = path.with_suffix(".bin")
        self.document["buffers"] = [{"byteLength": len(self.binary), "uri": binary.name}]
        binary.write_bytes(self.binary)
        path.write_text(json.dumps(self.document, indent=2) + "\n", encoding="utf-8", newline="\n")

    def _add_accessor(self, values, kind, target):
        values = values.astype(kind)
        self.binary.extend(b"\0" * (-len(self.binary) % 4))
        view = {"buffer": 0, "byteOffset": len(self.binary), "byteLength": values.nbytes, "target": target}
        self.document["bufferViews"].append(view)
        self.binary.extend(values.tobytes())
        accessor = {
            "bufferView": len(self.document["bufferViews"]) - 1,
            "componentType": next(key for key, value in COMPONENT_TYPES.items() if value == kind),
            "count": len(values),
            "type": next(key for key, value in COMPONENT_COUNTS.items() if value == values.shape[1]),
        }
        self.document["accessors"].append(accessor)
        return len(self.document["accessors"]) - 1

    def _add_texture(self, uri):
        self.document["images"].append({"uri": uri})
        self.document["textures"].append({"source": len(self.document["images"]) - 1, "sampler": 0})
        return {"index": len(self.document["textures"]) - 1}
