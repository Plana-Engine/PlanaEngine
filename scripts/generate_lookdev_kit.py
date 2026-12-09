#!/usr/bin/env python3
"""Generates the look-dev reference kit (CC0, fully procedural, standard library only).

Output (deterministic, re-runnable):
  content/models/lookdev_kit/lookdev_kit.gltf + .bin

One prop for the look-dev scenes (scripts/generate_lookdev_scenes.py, docs/LOOKDEV.md): a dark pedestal with an
18% gray diffuse ball and a chrome ball on top and a 24-patch color chart on its front face. Origin = pedestal base
center on the floor, chart facing +Z. Every material is plain glTF PBR (no textures), so the kit shows how the
lighting, exposure and tone mapping treat known albedos:
  - gray ball   linear albedo 0.18 (middle gray), dielectric, roughness 0.6: diffuse light direction and falloff
  - chrome ball metal, roughness 0.05: what the environment / IBL reflects
  - chart       the classic 6 x 4 color checker (sRGB values below, converted to linear albedo)

Usage: python scripts/generate_lookdev_kit.py
"""

import json
import math
import os
import struct

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MODEL_DIRECTORY = os.path.join(ROOT, "content", "models", "lookdev_kit")

# Sized to read in the 320 x 240 look-dev goldens: balls at chest height, chart patches 5 cm.
PEDESTAL_SIZE = (0.42, 1.0, 0.26)
BALL_RADIUS = 0.1
CHART_CENTER_Y = 0.7
PATCH_SIZE = 0.05
PATCH_GAP = 0.006

# Color checker patches, row-major from the top-left (sRGB 8-bit, the commonly published D65 values).
CHART_SRGB = [
    ("DarkSkin", (115, 82, 68)),
    ("LightSkin", (194, 150, 130)),
    ("BlueSky", (98, 122, 157)),
    ("Foliage", (87, 108, 67)),
    ("BlueFlower", (133, 128, 177)),
    ("BluishGreen", (103, 189, 170)),
    ("Orange", (214, 126, 44)),
    ("PurplishBlue", (80, 91, 166)),
    ("ModerateRed", (193, 90, 99)),
    ("Purple", (94, 60, 108)),
    ("YellowGreen", (157, 188, 64)),
    ("OrangeYellow", (224, 163, 46)),
    ("Blue", (56, 61, 150)),
    ("Green", (70, 148, 73)),
    ("Red", (175, 54, 60)),
    ("Yellow", (231, 199, 31)),
    ("Magenta", (187, 86, 149)),
    ("Cyan", (8, 133, 161)),
    ("White", (243, 243, 242)),
    ("Neutral8", (200, 200, 200)),
    ("Neutral65", (160, 160, 160)),
    ("Neutral5", (122, 122, 121)),
    ("Neutral35", (85, 85, 85)),
    ("Black", (52, 52, 52)),
]


def srgb_to_linear(byte_value):
    c = byte_value / 255.0
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def pbr(base, metallic, roughness):
    return {
        "pbrMetallicRoughness": {
            "baseColorFactor": [round(c, 6) for c in base] + [1.0],
            "metallicFactor": metallic,
            "roughnessFactor": roughness,
        }
    }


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

    def quad(self, corners, normal):
        """corners counter-clockwise seen from the side `normal` points to."""
        base = [self.vertex(p, normal, uv) for p, uv in zip(corners, ((0, 1), (1, 1), (1, 0), (0, 0)), strict=True)]
        self.indices.extend((base[0], base[1], base[2], base[0], base[2], base[3]))


def add_box(mesh, center, size):
    cx, cy, cz = center
    hx, hy, hz = (s * 0.5 for s in size)
    for axis in range(3):
        for sign in (-1.0, 1.0):
            normal = [0.0, 0.0, 0.0]
            normal[axis] = sign
            # Two tangent axes so that (u x v) points along the normal.
            u_axis, v_axis = (axis + 1) % 3, (axis + 2) % 3
            half = (hx, hy, hz)
            corners = []
            for du, dv in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
                p = [cx, cy, cz]
                p[axis] += sign * half[axis]
                p[u_axis] += du * half[u_axis] * sign
                p[v_axis] += dv * half[v_axis]
                corners.append(tuple(p))
            mesh.quad(corners, tuple(normal))


def add_sphere(mesh, center, radius, segments=48, rings=24):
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


def build_parts():
    width, height, depth = PEDESTAL_SIZE
    parts = []

    pedestal = MeshBuilder()
    add_box(pedestal, (0.0, height * 0.5, 0.0), PEDESTAL_SIZE)
    parts.append(("Pedestal", "LookDev_Pedestal", pedestal))

    for name, x in (("GrayBall", -0.105), ("ChromeBall", 0.105)):
        ball = MeshBuilder()
        add_sphere(ball, (x, height + BALL_RADIUS, 0.0), BALL_RADIUS)
        parts.append((name, f"LookDev_{name}", ball))

    chart_w = 6 * PATCH_SIZE + 7 * PATCH_GAP
    chart_h = 4 * PATCH_SIZE + 5 * PATCH_GAP
    face_z = depth * 0.5
    board = MeshBuilder()
    add_box(board, (0.0, CHART_CENTER_Y, face_z + 0.002), (chart_w, chart_h, 0.004))
    parts.append(("ChartBoard", "LookDev_ChartBoard", board))

    patch_z = face_z + 0.0045
    top = CHART_CENTER_Y + chart_h * 0.5
    left = -chart_w * 0.5
    for index, (name, _) in enumerate(CHART_SRGB):
        row, col = divmod(index, 6)
        x0 = left + PATCH_GAP + col * (PATCH_SIZE + PATCH_GAP)
        y1 = top - PATCH_GAP - row * (PATCH_SIZE + PATCH_GAP)
        x1, y0 = x0 + PATCH_SIZE, y1 - PATCH_SIZE
        patch = MeshBuilder()
        patch.quad(((x0, y0, patch_z), (x1, y0, patch_z), (x1, y1, patch_z), (x0, y1, patch_z)), (0.0, 0.0, 1.0))
        parts.append((f"Chart{index + 1:02d}_{name}", f"LookDev_Chart{index + 1:02d}_{name}", patch))
    return parts


def build_materials():
    materials = {
        "LookDev_Pedestal": pbr((0.05, 0.05, 0.05), 0.0, 0.7),
        "LookDev_GrayBall": pbr((0.18, 0.18, 0.18), 0.0, 0.6),
        "LookDev_ChromeBall": pbr((0.95, 0.95, 0.95), 1.0, 0.05),
        "LookDev_ChartBoard": pbr((0.02, 0.02, 0.02), 0.0, 0.9),
    }
    for index, (name, rgb) in enumerate(CHART_SRGB):
        materials[f"LookDev_Chart{index + 1:02d}_{name}"] = pbr([srgb_to_linear(c) for c in rgb], 0.0, 0.9)
    return materials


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

    gltf = {
        "asset": {"version": "2.0", "generator": "PlanaEngine scripts/generate_lookdev_kit.py", "copyright": "CC0-1.0"},
        "scene": 0,
        "scenes": [{"name": "LookDevKit", "nodes": list(range(len(nodes)))}],
        "nodes": nodes,
        "meshes": meshes,
        "materials": [dict(name=name, **materials[name]) for name in material_names],
        "buffers": [{"uri": "lookdev_kit.bin", "byteLength": len(binary)}],
        "bufferViews": buffer_views,
        "accessors": accessors,
    }
    os.makedirs(MODEL_DIRECTORY, exist_ok=True)
    with open(os.path.join(MODEL_DIRECTORY, "lookdev_kit.bin"), "wb") as handle:
        handle.write(bytes(binary))
    with open(os.path.join(MODEL_DIRECTORY, "lookdev_kit.gltf"), "w", encoding="utf-8", newline="\n") as handle:
        json.dump(gltf, handle, indent=1)
        handle.write("\n")


def main():
    write_gltf(build_parts(), build_materials())
    print(f"[generate_lookdev_kit] wrote {MODEL_DIRECTORY}")


if __name__ == "__main__":
    main()
