#!/usr/bin/env python3
"""Generates the background PBR material kit (CC0, fully procedural, standard library only).

Output (deterministic, re-runnable):
  content/models/pbr_material_kit/pbr_material_kit.gltf + .bin
  content/models/pbr_material_kit/pbr_material_kit.cook.json   (detail normal on the wet floor)
  content/models/pbr_material_kit/tile_detail_normal.png       (tiling 4 x 4 tile normal map)

The props of the lookdev_materials scene (docs/LOOKDEV.md), which checks the
Lit PBR features the background uses. Origin = center of the wet floor slab, rows run along X. Like every glTF
model the kit faces +Z (camera side +Z, back wall at -Z); the cooker turns it to face the engine's -Z:
  - metal row     5 iron spheres, roughness 0.1 / 0.3 / 0.5 / 0.7 / 0.9: multiple-scattering energy compensation
                  (rough metal must not go dark) and probe / SSR reflections on the smooth ones
  - special row   car paint (red base + KHR_materials_clearcoat), glass (alpha blend, KHR_materials_ior 1.5),
                  cloth (rough, KHR_materials_specular 0.3), gem (KHR_materials_ior 2.4, bright F0)
  - wet floor     dark tile slab with a mirror-like clear coat and the tile detail normal map: SSR on the coat,
                  detail normal tiling
  - back wall     light rough plaster: what the floor and spheres reflect

Usage: python scripts/content/generate_pbr_material_kit.py
"""

import json
import math
import os
import struct
import sys
import zlib

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "check"))
from format_json import write_canonical  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MODEL_NAME = "pbr_material_kit"
MODEL_DIRECTORY = os.path.join(ROOT, "content", "models", MODEL_NAME)
DETAIL_NORMAL_FILE = "tile_detail_normal.png"

FLOOR_SIZE = (4.0, 0.05, 3.0)  # x, y, z; top face at y = 0
WALL_SIZE = (4.0, 2.4, 0.1)
WALL_Z = -1.5
SPHERE_RADIUS = 0.22
METAL_ROW_Z = -0.55
SPECIAL_ROW_Z = 0.25
PLINTH_HEIGHT = 0.12

METAL_F0 = (0.56, 0.57, 0.58)  # iron
METAL_ROUGHNESS = (0.1, 0.3, 0.5, 0.7, 0.9)


def pbr(base, metallic, roughness, alpha=1.0, extensions=None, alpha_mode=None):
    material = {
        "pbrMetallicRoughness": {
            "baseColorFactor": [round(c, 6) for c in base] + [alpha],
            "metallicFactor": metallic,
            "roughnessFactor": roughness,
        }
    }
    if extensions:
        material["extensions"] = extensions
    if alpha_mode:
        material["alphaMode"] = alpha_mode
    return material


class MeshBuilder:
    def __init__(self):
        self.positions = []
        self.normals = []
        self.uvs = []
        self.indices = []

    def vertex(self, position, normal, uv):
        self.positions.append(tuple(float(c) for c in position))
        self.normals.append(tuple(float(c) for c in normal))
        self.uvs.append((float(uv[0]), float(uv[1])))
        return len(self.positions) - 1

    def quad(self, corners, normal, uvs):
        """corners counter-clockwise seen from the side `normal` points to."""
        base = [self.vertex(p, normal, uv) for p, uv in zip(corners, uvs, strict=True)]
        self.indices.extend((base[0], base[1], base[2], base[0], base[2], base[3]))


def add_box(mesh, center, size, uv_per_m=1.0):
    """Box whose UVs are world-scaled (uv_per_m), so tiling textures keep their size on every face."""
    half = tuple(s * 0.5 for s in size)
    for axis in range(3):
        for sign in (-1.0, 1.0):
            normal = [0.0, 0.0, 0.0]
            normal[axis] = sign
            u_axis, v_axis = (axis + 1) % 3, (axis + 2) % 3
            corners = []
            uvs = []
            for du, dv in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
                p = list(center)
                p[axis] += sign * half[axis]
                p[u_axis] += du * half[u_axis] * sign
                p[v_axis] += dv * half[v_axis]
                corners.append(tuple(p))
                uvs.append((p[u_axis] * uv_per_m, p[v_axis] * uv_per_m))
            mesh.quad(corners, tuple(normal), uvs)


def add_sphere(mesh, center, radius, segments=40, rings=20):
    first = len(mesh.positions)
    for ring in range(rings + 1):
        theta = math.pi * ring / rings
        for segment in range(segments + 1):
            phi = 2.0 * math.pi * segment / segments
            d = (math.sin(theta) * math.sin(phi), math.cos(theta), math.sin(theta) * math.cos(phi))
            mesh.vertex(tuple(center[i] + d[i] * radius for i in range(3)), d, (segment / segments, ring / rings))
    stride = segments + 1
    for ring in range(rings):
        for segment in range(segments):
            a = first + ring * stride + segment
            b = a + stride
            mesh.indices.extend((a, b, a + 1, a + 1, b, b + 1))


def row_x(index, count, spacing=0.7):
    """Rows run toward -X in glTF, so after the cooker's turn the first item is on the engine's -X (left from the
    camera)."""
    return ((count - 1) * 0.5 - index) * spacing


def build_parts():
    parts = []
    floor = MeshBuilder()
    add_box(floor, (0.0, -FLOOR_SIZE[1] * 0.5, 0.0), FLOOR_SIZE, uv_per_m=0.5)
    parts.append(("WetFloor", "Pbr_WetTile", floor))

    wall = MeshBuilder()
    add_box(wall, (0.0, WALL_SIZE[1] * 0.5, WALL_Z), WALL_SIZE)
    parts.append(("BackWall", "Pbr_Plaster", wall))

    plinths = MeshBuilder()
    for row_z in (METAL_ROW_Z, SPECIAL_ROW_Z):
        add_box(plinths, (0.0, PLINTH_HEIGHT * 0.5, row_z), (3.6, PLINTH_HEIGHT, 0.5))
    parts.append(("Plinths", "Pbr_Plinth", plinths))

    center_y = PLINTH_HEIGHT + SPHERE_RADIUS
    for index, roughness in enumerate(METAL_ROUGHNESS):
        sphere = MeshBuilder()
        add_sphere(sphere, (row_x(index, len(METAL_ROUGHNESS)), center_y, METAL_ROW_Z), SPHERE_RADIUS)
        parts.append((f"Metal_R{int(roughness * 10):02d}", f"Pbr_Iron_R{int(roughness * 10):02d}", sphere))

    specials = ("CarPaint", "Glass", "Cloth", "Gem")
    for index, name in enumerate(specials):
        sphere = MeshBuilder()
        add_sphere(sphere, (row_x(index, len(specials), 0.85), center_y, SPECIAL_ROW_Z), SPHERE_RADIUS)
        parts.append((name, f"Pbr_{name}", sphere))
    return parts


def build_materials():
    materials = {
        "Pbr_WetTile": pbr(
            (0.06, 0.06, 0.065),
            0.0,
            0.65,
            extensions={"KHR_materials_clearcoat": {"clearcoatFactor": 1.0, "clearcoatRoughnessFactor": 0.04}},
        ),
        "Pbr_Plaster": pbr((0.62, 0.58, 0.52), 0.0, 0.9),
        "Pbr_Plinth": pbr((0.12, 0.12, 0.12), 0.0, 0.5),
        "Pbr_CarPaint": pbr(
            (0.45, 0.02, 0.03),
            0.0,
            0.45,
            extensions={"KHR_materials_clearcoat": {"clearcoatFactor": 1.0, "clearcoatRoughnessFactor": 0.03}},
        ),
        "Pbr_Glass": pbr(
            (0.9, 0.95, 1.0), 0.0, 0.02, alpha=0.2, alpha_mode="BLEND", extensions={"KHR_materials_ior": {"ior": 1.5}}
        ),
        "Pbr_Cloth": pbr((0.08, 0.1, 0.3), 0.0, 0.95, extensions={"KHR_materials_specular": {"specularFactor": 0.3}}),
        "Pbr_Gem": pbr((0.05, 0.3, 0.12), 0.0, 0.05, extensions={"KHR_materials_ior": {"ior": 2.4}}),
    }
    for roughness in METAL_ROUGHNESS:
        materials[f"Pbr_Iron_R{int(roughness * 10):02d}"] = pbr(METAL_F0, 1.0, roughness)
    return materials


def write_png_rgb(path, width, height, pixel):
    rows = bytearray()
    for y in range(height):
        rows.append(0)  # filter: none
        for x in range(width):
            rows.extend(pixel(x, y))

    def chunk(kind, data):
        payload = kind + data
        return struct.pack(">I", len(data)) + payload + struct.pack(">I", zlib.crc32(payload) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    with open(path, "wb") as handle:
        handle.write(b"\x89PNG\r\n\x1a\n")
        handle.write(chunk(b"IHDR", header))
        handle.write(chunk(b"IDAT", zlib.compress(bytes(rows), 9)))
        handle.write(chunk(b"IEND", b""))


def tile_height(u, v):
    """Height field of 4 x 4 tiles per texture repeat: flat tops with beveled grout lines and a gentle bulge."""
    tiles = 4.0
    fu, fv = (u * tiles) % 1.0, (v * tiles) % 1.0
    edge = min(fu, 1.0 - fu, fv, 1.0 - fv)
    grout = min(edge / 0.06, 1.0)
    bulge = 0.15 * math.sin(math.pi * fu) * math.sin(math.pi * fv)
    return grout * (0.85 + bulge)


def write_detail_normal(path, size=256):
    strength = 6.0
    step = 1.0 / size

    def pixel(x, y):
        u, v = (x + 0.5) * step, (y + 0.5) * step
        dx = (tile_height(u + step, v) - tile_height(u - step, v)) * strength
        dy = (tile_height(u, v + step) - tile_height(u, v - step)) * strength
        n = (-dx, -dy, 1.0)
        length = math.sqrt(sum(c * c for c in n))
        return bytes(round((c / length * 0.5 + 0.5) * 255.0) for c in n)

    write_png_rgb(path, size, size, pixel)


def write_gltf(parts, materials):
    binary = bytearray()
    buffer_views = []
    accessors = []
    meshes = []
    nodes = []
    material_names = list(materials.keys())

    def push_view(payload, target):
        while len(binary) % 4 != 0:
            binary.append(0)
        buffer_views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(payload), "target": target})
        binary.extend(payload)
        return len(buffer_views) - 1

    def push_accessor(view, component_type, count, accessor_type, extra=None):
        accessor = {"bufferView": view, "componentType": component_type, "count": count, "type": accessor_type}
        if extra:
            accessor.update(extra)
        accessors.append(accessor)
        return len(accessors) - 1

    for name, material_name, mesh in parts:
        count = len(mesh.positions)
        mins = [round(min(p[i] for p in mesh.positions), 6) for i in range(3)]
        maxs = [round(max(p[i] for p in mesh.positions), 6) for i in range(3)]
        attributes = {
            "POSITION": push_accessor(
                push_view(b"".join(struct.pack("<3f", *p) for p in mesh.positions), 34962),
                5126,
                count,
                "VEC3",
                {"min": mins, "max": maxs},
            ),
            "NORMAL": push_accessor(
                push_view(b"".join(struct.pack("<3f", *n) for n in mesh.normals), 34962), 5126, count, "VEC3"
            ),
            "TEXCOORD_0": push_accessor(
                push_view(b"".join(struct.pack("<2f", *uv) for uv in mesh.uvs), 34962), 5126, count, "VEC2"
            ),
        }
        indices = push_accessor(
            push_view(b"".join(struct.pack("<I", i) for i in mesh.indices), 34963), 5125, len(mesh.indices), "SCALAR"
        )
        meshes.append(
            {
                "name": name,
                "primitives": [
                    {"attributes": attributes, "indices": indices, "material": material_names.index(material_name)}
                ],
            }
        )
        nodes.append({"name": name, "mesh": len(meshes) - 1})

    used = sorted({extension for material in materials.values() for extension in material.get("extensions", {})})
    gltf = {
        "asset": {
            "version": "2.0",
            "generator": "PlanaEngine scripts/content/generate_pbr_material_kit.py",
            "copyright": "CC0-1.0",
        },
        "extensionsUsed": used,
        "scene": 0,
        "scenes": [{"name": "PbrMaterialKit", "nodes": list(range(len(nodes)))}],
        "nodes": nodes,
        "meshes": meshes,
        "materials": [dict(name=name, **materials[name]) for name in material_names],
        "buffers": [{"uri": f"{MODEL_NAME}.bin", "byteLength": len(binary)}],
        "bufferViews": buffer_views,
        "accessors": accessors,
    }
    with open(os.path.join(MODEL_DIRECTORY, f"{MODEL_NAME}.bin"), "wb") as handle:
        handle.write(bytes(binary))
    with open(os.path.join(MODEL_DIRECTORY, f"{MODEL_NAME}.gltf"), "w", encoding="utf-8", newline="\n") as handle:
        json.dump(gltf, handle, indent=1)
        handle.write("\n")


def write_cook_sidecar():
    sidecar = {
        "materials": [
            {"name": "Pbr_WetTile", "detail_normal": DETAIL_NORMAL_FILE, "detail_uv_scale": 1.0},
        ]
    }
    write_canonical(os.path.join(MODEL_DIRECTORY, f"{MODEL_NAME}.cook.json"), sidecar)


def main():
    os.makedirs(MODEL_DIRECTORY, exist_ok=True)
    write_gltf(build_parts(), build_materials())
    write_detail_normal(os.path.join(MODEL_DIRECTORY, DETAIL_NORMAL_FILE))
    write_cook_sidecar()
    print(f"[generate_pbr_material_kit] wrote {MODEL_DIRECTORY}")


if __name__ == "__main__":
    main()
