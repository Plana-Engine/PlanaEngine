"""Meshes and glTF files for the scripts that generate models. The same input always writes the same bytes. Standard
library only."""

import json
import os
import struct

ARRAY_BUFFER = 34962
ELEMENT_ARRAY_BUFFER = 34963
UNSIGNED_INT = 5125
FLOAT = 5126
WHITE = (1.0, 1.0, 1.0, 1.0)


class MeshBuilder:
    def __init__(self):
        self.positions = []
        self.normals = []
        self.uvs = []
        self.colors = []
        self.indices = []

    def vertex(self, position, normal, uv, color=WHITE):
        self.positions.append(tuple(float(c) for c in position))
        self.normals.append(tuple(float(c) for c in normal))
        self.uvs.append((float(uv[0]), float(uv[1])))
        self.colors.append(tuple(float(c) for c in color))
        return len(self.positions) - 1

    def quad(self, corners, normal, uvs=((0, 1), (1, 1), (1, 0), (0, 0))):
        """corners counter-clockwise seen from the side `normal` points to."""
        base = [self.vertex(p, normal, uv) for p, uv in zip(corners, uvs, strict=True)]
        self.indices.extend((base[0], base[1], base[2], base[0], base[2], base[3]))


class BinaryBuffer:
    """The .bin file of a glTF, with the views and accessors that say what is in it."""

    def __init__(self):
        self.data = bytearray()
        self.views = []
        self.accessors = []

    def push(self, values, component_type, accessor_type, target, bounds=None):
        """Adds the tuples of numbers in values; returns the index of their accessor."""
        letter = "f" if component_type == FLOAT else "I"
        payload = b"".join(struct.pack(f"<{len(value)}{letter}", *value) for value in values)
        self.data.extend(b"\0" * (-len(self.data) % 4))
        self.views.append({"buffer": 0, "byteOffset": len(self.data), "byteLength": len(payload), "target": target})
        self.data.extend(payload)
        self.accessors.append(
            {
                "bufferView": len(self.views) - 1,
                "componentType": component_type,
                "count": len(values),
                "type": accessor_type,
                **(bounds or {}),
            }
        )
        return len(self.accessors) - 1

    def push_mesh(self, mesh, material):
        """Adds a mesh's vertices and triangles; returns its glTF primitive."""
        lows = [round(min(p[i] for p in mesh.positions), 6) for i in range(3)]
        highs = [round(max(p[i] for p in mesh.positions), 6) for i in range(3)]
        attributes = {
            "POSITION": self.push(mesh.positions, FLOAT, "VEC3", ARRAY_BUFFER, {"min": lows, "max": highs}),
            "NORMAL": self.push(mesh.normals, FLOAT, "VEC3", ARRAY_BUFFER),
            "TEXCOORD_0": self.push(mesh.uvs, FLOAT, "VEC2", ARRAY_BUFFER),
        }
        if any(color != WHITE for color in mesh.colors):
            attributes["COLOR_0"] = self.push(mesh.colors, FLOAT, "VEC4", ARRAY_BUFFER)
        indices = self.push([(index,) for index in mesh.indices], UNSIGNED_INT, "SCALAR", ELEMENT_ARRAY_BUFFER)
        return {"attributes": attributes, "indices": indices, "material": material}


def write_gltf(directory, name, scene_name, meshes, materials, texture_keys=None, script=None):
    """Writes <name>.gltf and <name>.bin into directory, for the script generate_<name>.py if `script` names no other.

    meshes: (mesh and node name, [(material name, MeshBuilder), ...]) each; materials: {name: glTF material};
    texture_keys: the glTF's textures, images and samplers."""
    material_names = list(materials)
    buffer = BinaryBuffer()
    written_meshes = [
        {
            "name": mesh_name,
            "primitives": [buffer.push_mesh(mesh, material_names.index(material)) for material, mesh in primitives],
        }
        for mesh_name, primitives in meshes
    ]
    extensions = sorted({extension for material in materials.values() for extension in material.get("extensions", {})})
    gltf = {
        "asset": {
            "version": "2.0",
            "generator": f"PlanaEngine scripts/content/{script or f'generate_{name}.py'}",
            "copyright": "CC0-1.0",
        },
        **({"extensionsUsed": extensions} if extensions else {}),
        "scene": 0,
        "scenes": [{"name": scene_name, "nodes": list(range(len(written_meshes)))}],
        "nodes": [{"name": mesh["name"], "mesh": index} for index, mesh in enumerate(written_meshes)],
        "meshes": written_meshes,
        "materials": [{"name": material_name, **material} for material_name, material in materials.items()],
        **(texture_keys or {}),
        "buffers": [{"uri": f"{name}.bin", "byteLength": len(buffer.data)}],
        "bufferViews": buffer.views,
        "accessors": buffer.accessors,
    }
    os.makedirs(directory, exist_ok=True)
    with open(os.path.join(directory, f"{name}.bin"), "wb") as handle:
        handle.write(bytes(buffer.data))
    with open(os.path.join(directory, f"{name}.gltf"), "w", encoding="utf-8", newline="\n") as handle:
        json.dump(gltf, handle, indent=1)
        handle.write("\n")
