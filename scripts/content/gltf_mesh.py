"""Writes triangle meshes that a script made as numpy arrays into a glTF file."""

import json
from dataclasses import dataclass

import numpy as np

COMPONENT_TYPES = {5125: "<u4", 5126: "<f4"}
COMPONENT_COUNTS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3}


@dataclass
class Part:
    """`triangles` indexes the vertices, three per row; `material` is the material's index in its glTF file."""

    positions: np.ndarray
    normals: np.ndarray
    uvs: np.ndarray
    triangles: np.ndarray
    material: int = 0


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

    def add_material(self, name, base_color, normal, orm, *, relief=1.0, alpha_cutoff=None):
        """Takes image paths relative to the glTF file, `orm` as occlusion, roughness and metallic; returns the index
        for Part.material. `relief` scales the slopes of the normals."""
        orm_texture = self._add_texture(orm)
        material = {
            "name": name,
            "normalTexture": self._add_texture(normal) | {"scale": relief},
            "occlusionTexture": orm_texture,
            "pbrMetallicRoughness": {
                "baseColorTexture": self._add_texture(base_color),
                "metallicRoughnessTexture": orm_texture,
            },
        }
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
