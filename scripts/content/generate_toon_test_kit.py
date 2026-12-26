#!/usr/bin/env python3
"""Generates the first-party Toon test kit (CC0, fully procedural, standard library only).

Outputs (deterministic, re-runnable):
  content/models/toon_test_kit/toon_test_kit.gltf + .bin   stylized bust: face / hair / eyes / brows / cloth / metal
  content/models/toon_test_kit/toon_test_kit.gltf.cook.json     cooker sidecar: Toon part roles + LUT / control textures
  content/models/toon_test_kit/face_sdf.png                face map (R = SDF threshold, G = nose line, B = cheek blush)
  content/models/toon_test_kit/ramp_cloth.png              3-band material ramp (multi-layer Ramp LUT)
  content/models/toon_test_kit/toon_control_cloth.png      per-pixel NPR control map (specular/shadow/threshold/sheen)
  content/models/toon_test_kit/matcap_gold.png             metal MatCap
  content/models/toon_test_kit/iris.png                    parallax iris albedo

The model is authored with the head center at the origin, +Z = face forward, +X = face right, so
the renderer's default (object-transform) face frame matches the FaceSdf texture orientation.

Usage: python scripts/content/generate_toon_test_kit.py
"""

import math
import os
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "check"))
from format_json import write_canonical  # noqa: E402
from gltf_kit import WHITE, MeshBuilder, write_gltf  # noqa: E402
from no_arguments import refuse_arguments  # noqa: E402
from png_writer import write_png  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MODEL_DIRECTORY = os.path.join(ROOT, "content", "models", "toon_test_kit")

HEAD_RADIUS = 0.11


def to_byte(value):
    return max(0, min(255, int(round(value * 255.0))))


def smoothstep(edge0, edge1, value):
    if edge1 <= edge0:
        return 1.0 if value >= edge1 else 0.0
    t = max(0.0, min(1.0, (value - edge0) / (edge1 - edge0)))
    return t * t * (3.0 - 2.0 * t)


def build_face_sdf(size=256):
    """Threshold map authored for light arriving from +FaceRight (+U).

    The shader lights a texel when Sdf > (1 - cos(azimuth)) / 2, so each texel stores the largest
    light azimuth (front = 0, behind = pi) at which it is still lit, remapped to [0, 1].
    """
    pixels = bytearray(size * size * 4)
    for py in range(size):
        for px in range(size):
            x = ((px + 0.5) / size) * 2.0 - 1.0
            y = 1.0 - ((py + 0.5) / size) * 2.0
            radius_squared = min(x * x + y * y, 0.9999)
            z = math.sqrt(1.0 - radius_squared)
            if x > 1e-4:
                phi = math.pi - math.atan(z / x)
            elif x < -1e-4:
                phi = math.atan(z / -x)
            else:
                phi = math.pi * 0.5
            value = (1.0 - math.cos(phi)) * 0.5

            cheek = math.exp(-(((x + 0.36) / 0.20) ** 2 + ((y + 0.16) / 0.17) ** 2))
            nose = math.exp(-(((x + 0.11) / 0.07) ** 2 + ((y + 0.06) / 0.15) ** 2))
            value = value + 0.16 * cheek - 0.13 * nose
            value = 0.82 * value + 0.18 * (0.5 + 0.5 * x)
            sdf_byte = to_byte(max(0.0, min(1.0, value)))
            nose_line = math.exp(-((x / 0.016) ** 2 + ((y + 0.03) / 0.075) ** 2))
            blush = math.exp(-((((abs(x) - 0.34) / 0.15) ** 2) + (((y + 0.13) / 0.11) ** 2)))
            base = (py * size + px) * 4
            pixels[base : base + 4] = bytes((sdf_byte, to_byte(nose_line * 0.85), to_byte(blush * 0.75), 255))
    return size, size, bytes(pixels)


def build_toon_control_cloth(size=64):
    """Per-pixel NPR control map (R = specular/rim mask, G = shadow bias, B = specular threshold, A = sheen/outline)."""
    pixels = bytearray(size * size * 4)
    for py in range(size):
        v = (py + 0.5) / size
        collar_shadow = 1.0 - smoothstep(0.04, 0.18, v)
        hem_highlight = smoothstep(0.84, 0.96, v)
        trim_band = math.exp(-(((v - 0.32) / 0.06) ** 2))
        for px in range(size):
            u = (px + 0.5) / size
            seam = 0.5 + 0.5 * math.cos(2.0 * math.pi * u * 4.0)
            specular_rim = min(1.0, 0.55 + 0.45 * trim_band)
            shadow_bias = 0.5 * (1.0 - collar_shadow) + 0.02 * collar_shadow
            shadow_bias = shadow_bias * (1.0 - hem_highlight) + 0.98 * hem_highlight
            specular_threshold = min(1.0, 0.45 + 0.45 * trim_band + 0.08 * seam)
            sheen_mask = max(0.25, 0.85 - 0.30 * collar_shadow)
            base = (py * size + px) * 4
            pixels[base : base + 4] = bytes(
                (to_byte(specular_rim), to_byte(shadow_bias), to_byte(specular_threshold), to_byte(sheen_mask))
            )
    return size, size, bytes(pixels)


def build_ramp_cloth(width=256):
    """3-band cloth ramp: deep shadow (cool) -> shadow -> lit (white), sRGB encoded."""
    deep = (0.36, 0.38, 0.62)
    shadow = (0.66, 0.66, 0.86)
    lit = (1.0, 1.0, 1.0)
    pixels = bytearray(width * 4)
    for px in range(width):
        u = (px + 0.5) / width
        a = smoothstep(0.17, 0.23, u)
        b = smoothstep(0.47, 0.53, u)
        color = [deep[i] + (shadow[i] - deep[i]) * a for i in range(3)]
        color = [color[i] + (lit[i] - color[i]) * b for i in range(3)]
        pixels[px * 4 : px * 4 + 4] = bytes((to_byte(color[0]), to_byte(color[1]), to_byte(color[2]), 255))
    return width, 1, bytes(pixels)


def build_matcap_gold(size=64):
    key = (-0.45, 0.55, 0.70)
    key_length = math.sqrt(sum(c * c for c in key))
    key = tuple(c / key_length for c in key)
    pixels = bytearray(size * size * 4)
    for py in range(size):
        for px in range(size):
            nx = ((px + 0.5) / size) * 2.0 - 1.0
            ny = 1.0 - ((py + 0.5) / size) * 2.0
            radius_squared = min(nx * nx + ny * ny, 1.0)
            nz = math.sqrt(1.0 - radius_squared)
            diffuse = max(nx * key[0] + ny * key[1] + nz * key[2], 0.0)
            rx, ry, rz = 2.0 * nz * nx, 2.0 * nz * ny, 2.0 * nz * nz - 1.0
            highlight = max(rx * key[0] + ry * key[1] + rz * key[2], 0.0) ** 18.0
            band = smoothstep(0.35, 0.45, diffuse) * 0.25
            fresnel = (1.0 - nz) ** 3.0
            value = 0.14 + 0.30 * diffuse + band + 0.70 * highlight + 0.20 * fresnel
            color = (value * 1.00, value * 0.86, value * 0.52)
            base = (py * size + px) * 4
            pixels[base : base + 4] = bytes((to_byte(color[0]), to_byte(color[1]), to_byte(color[2]), 255))
    return size, size, bytes(pixels)


def build_iris(size=64):
    pixels = bytearray(size * size * 4)
    for py in range(size):
        for px in range(size):
            x = ((px + 0.5) / size) * 2.0 - 1.0
            y = 1.0 - ((py + 0.5) / size) * 2.0
            r = math.sqrt(x * x + y * y)
            sclera = (0.96, 0.96, 0.98)
            iris_outer = (0.10, 0.22, 0.42)
            iris_inner = (0.30, 0.62, 0.86)
            t = smoothstep(0.15, 0.62, r)
            iris = [iris_inner[i] + (iris_outer[i] - iris_inner[i]) * t for i in range(3)]
            glow = max(0.0, -y) * (1.0 - smoothstep(0.2, 0.62, r)) * 0.35
            iris = [min(1.0, c + glow) for c in iris]
            pupil = 1.0 - smoothstep(0.16, 0.22, r)
            iris = [c * (1.0 - pupil) + 0.03 * pupil for c in iris]
            edge = smoothstep(0.62, 0.70, r)
            color = [iris[i] + (sclera[i] - iris[i]) * edge for i in range(3)]
            base = (py * size + px) * 4
            pixels[base : base + 4] = bytes((to_byte(color[0]), to_byte(color[1]), to_byte(color[2]), 255))
    return size, size, bytes(pixels)


def normalized(vector):
    length = math.sqrt(sum(c * c for c in vector))
    return tuple(c / length for c in vector)


def face_uv(position):
    """Front planar projection matching face_sdf.png (+U = +X = face right)."""
    return (0.5 + position[0] / (2.0 * HEAD_RADIUS), 0.5 - position[1] / (2.0 * HEAD_RADIUS))


def add_ellipsoid(mesh, center, radii, segments, rings, uv_function=None, keep_function=None, color_function=None):
    """UV sphere (CCW outward). keep_fn(unit_dir) drops triangles; color_fn(unit_dir) -> rgba."""
    grid = []
    for ring in range(rings + 1):
        theta = math.pi * ring / rings
        row = []
        for segment in range(segments + 1):
            phi = 2.0 * math.pi * segment / segments
            direction = (math.sin(theta) * math.sin(phi), math.cos(theta), math.sin(theta) * math.cos(phi))
            position = tuple(center[i] + direction[i] * radii[i] for i in range(3))
            normal = normalized(tuple(direction[i] / radii[i] for i in range(3)))
            uv = uv_function(position) if uv_function else (segment / segments, ring / rings)
            color = color_function(direction) if color_function else WHITE
            row.append((mesh.vertex(position, normal, uv, color), direction))
        grid.append(row)
    for ring in range(rings):
        for segment in range(segments):
            a, da = grid[ring][segment]
            b, db = grid[ring + 1][segment]
            c, dc = grid[ring + 1][segment + 1]
            d, dd = grid[ring][segment + 1]
            if keep_function and not all(keep_function(direction) for direction in (da, db, dc, dd)):
                continue
            if ring != 0:
                mesh.indices.extend((a, b, d))
            if ring != rings - 1:
                mesh.indices.extend((b, c, d))


def add_cylinder(mesh, y_top, y_bottom, radius_top, radius_bottom, segments):
    rows = []
    for y, radius in ((y_top, radius_top), (y_bottom, radius_bottom)):
        row = []
        for segment in range(segments + 1):
            phi = 2.0 * math.pi * segment / segments
            direction = (math.sin(phi), 0.0, math.cos(phi))
            slope = (radius_bottom - radius_top) / max(y_top - y_bottom, 1e-6)
            normal = normalized((direction[0], slope, direction[2]))
            position = (direction[0] * radius, y, direction[2] * radius)
            row.append(mesh.vertex(position, normal, (segment / segments, 0.0 if y == y_top else 1.0)))
        rows.append(row)
    for segment in range(segments):
        a, b = rows[0][segment], rows[1][segment]
        c, d = rows[1][segment + 1], rows[0][segment + 1]
        mesh.indices.extend((a, b, d))
        mesh.indices.extend((b, c, d))


def add_disc(mesh, center, radius, segments):
    """Disc facing +Z with radial UVs centered at (0.5, 0.5)."""
    hub = mesh.vertex(center, (0.0, 0.0, 1.0), (0.5, 0.5))
    rim = []
    for segment in range(segments + 1):
        phi = 2.0 * math.pi * segment / segments
        offset = (math.cos(phi) * radius, math.sin(phi) * radius)
        rim.append(
            mesh.vertex(
                (center[0] + offset[0], center[1] + offset[1], center[2]),
                (0.0, 0.0, 1.0),
                (0.5 + 0.5 * math.cos(phi), 0.5 - 0.5 * math.sin(phi)),
            )
        )
    for segment in range(segments):
        mesh.indices.extend((hub, rim[segment], rim[segment + 1]))


def add_quad(mesh, center, half_width, half_height, tilt):
    corners = [
        (-half_width, -half_height),
        (half_width, -half_height),
        (half_width, half_height),
        (-half_width, half_height),
    ]
    ids = []
    for cx, cy in corners:
        ids.append(
            mesh.vertex(
                (center[0] + cx, center[1] + cy + cx * tilt, center[2]),
                (0.0, 0.0, 1.0),
                (0.5 + cx / (2.0 * half_width), 0.5 - cy / (2.0 * half_height)),
            )
        )
    mesh.indices.extend((ids[0], ids[1], ids[2]))
    mesh.indices.extend((ids[0], ids[2], ids[3]))


def build_meshes():
    meshes = []

    face = MeshBuilder()
    add_ellipsoid(face, (0.0, 0.0, 0.0), (HEAD_RADIUS, HEAD_RADIUS * 1.08, HEAD_RADIUS), 48, 32, uv_function=face_uv)
    meshes.append(("Face", [("Kit_Face_SKIN", face)]))

    skin = MeshBuilder()
    add_cylinder(skin, -0.095, -0.155, 0.036, 0.042, 24)
    meshes.append(("Neck", [("Kit_Body_SKIN", skin)]))

    hair = MeshBuilder()

    def hair_keep(direction):
        azimuth_front = max(direction[2], 0.0)  # 1 at the face front, 0 at the sides / back
        cut = -0.62 + 0.86 * (azimuth_front**1.6)
        return direction[1] > cut

    def hair_color(direction):
        tip = smoothstep(0.35, -0.55, direction[1])
        return (1.0, 1.0, 1.0, 1.0 - 0.65 * tip)

    hair_radius = HEAD_RADIUS * 1.07
    add_ellipsoid(
        hair,
        (0.0, 0.004, -0.002),
        (hair_radius, hair_radius * 1.10, hair_radius),
        48,
        32,
        keep_function=hair_keep,
        color_function=hair_color,
    )
    meshes.append(("Hair", [("Kit_Hair_HAIR", hair)]))

    eyes = MeshBuilder()
    for side in (-1.0, 1.0):
        add_disc(eyes, (side * 0.040, 0.004, 0.1035), 0.021, 24)
    meshes.append(("Eyes", [("Kit_EyeIris_EYE", eyes)]))

    brows = MeshBuilder()
    for side in (-1.0, 1.0):
        add_quad(brows, (side * 0.040, 0.036, 0.1010), 0.019, 0.0035, -side * 0.12)
    meshes.append(("Brows", [("Kit_FaceBrow_FACE", brows)]))

    cloth = MeshBuilder()
    add_cylinder(cloth, -0.150, -0.200, 0.050, 0.118, 32)
    add_cylinder(cloth, -0.200, -0.470, 0.118, 0.104, 32)
    meshes.append(("Tops", [("Kit_Tops_CLOTH", cloth)]))

    metal = MeshBuilder()
    add_ellipsoid(metal, (0.0, -0.285, 0.118), (0.028, 0.028, 0.016), 24, 16)
    meshes.append(("Buckle", [("Kit_Buckle_METAL", metal)]))
    return meshes


MATERIALS = {
    "Kit_Face_SKIN": {
        "pbrMetallicRoughness": {
            "baseColorFactor": [1.0, 0.86, 0.78, 1.0],
            "metallicFactor": 0.0,
            "roughnessFactor": 0.8,
        }
    },
    "Kit_Body_SKIN": {
        "pbrMetallicRoughness": {
            "baseColorFactor": [1.0, 0.86, 0.78, 1.0],
            "metallicFactor": 0.0,
            "roughnessFactor": 0.8,
        }
    },
    "Kit_Hair_HAIR": {
        "pbrMetallicRoughness": {
            "baseColorFactor": [0.36, 0.20, 0.42, 1.0],
            "metallicFactor": 0.0,
            "roughnessFactor": 0.45,
        },
        "doubleSided": True,
    },
    "Kit_EyeIris_EYE": {
        "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 0.3}
    },
    "Kit_FaceBrow_FACE": {
        "pbrMetallicRoughness": {
            "baseColorFactor": [0.09, 0.05, 0.11, 0.95],
            "metallicFactor": 0.0,
            "roughnessFactor": 0.9,
        },
        "alphaMode": "BLEND",
    },
    "Kit_Tops_CLOTH": {
        "pbrMetallicRoughness": {
            "baseColorFactor": [0.90, 0.92, 0.98, 1.0],
            "metallicFactor": 0.0,
            "roughnessFactor": 0.55,
        }
    },
    "Kit_Buckle_METAL": {
        "pbrMetallicRoughness": {
            "baseColorFactor": [1.0, 0.80, 0.42, 1.0],
            "metallicFactor": 1.0,
            "roughnessFactor": 0.28,
        }
    },
}


TEXTURE_KEYS = {
    "textures": [{"source": 0, "sampler": 0}],
    "images": [{"uri": "iris.png"}],
    "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 33071, "wrapT": 33071}],
}

COOK_SIDECAR = {
    "outline_normals": True,
    "materials": [
        {"match": "*", "shading_model": "Toon"},
        {"match": "Kit_Face_SKIN", "role": "Face", "face_sdf": "face_sdf.png", "face_feature_map": True},
        {"match": "Kit_Body_SKIN", "role": "Skin"},
        {"match": "Kit_Hair_HAIR", "role": "Hair"},
        {"match": "Kit_EyeIris_EYE", "role": "Eye", "eye_parallax": True},
        {"match": "Kit_FaceBrow_FACE", "role": "Brow"},
        {
            "match": "Kit_Tops_CLOTH",
            "role": "Cloth",
            "ramp": "ramp_cloth.png",
            "toon_control": "toon_control_cloth.png",
            "fabric_sheen": True,
            "outline_color": [0.20, 0.22, 0.45, 1.0],
        },
        {
            "match": "Kit_Buckle_METAL",
            "role": "Metal",
            "matcap": "matcap_gold.png",
            "toon_params": [0.6, 1.0, 1.0, 1.0],
        },
    ],
}


def main():
    os.makedirs(MODEL_DIRECTORY, exist_ok=True)
    write_png(os.path.join(MODEL_DIRECTORY, "face_sdf.png"), *build_face_sdf())
    write_png(os.path.join(MODEL_DIRECTORY, "ramp_cloth.png"), *build_ramp_cloth())
    write_png(os.path.join(MODEL_DIRECTORY, "toon_control_cloth.png"), *build_toon_control_cloth())
    write_png(os.path.join(MODEL_DIRECTORY, "matcap_gold.png"), *build_matcap_gold())
    write_png(os.path.join(MODEL_DIRECTORY, "iris.png"), *build_iris())
    write_gltf(MODEL_DIRECTORY, "toon_test_kit", "ToonTestKit", build_meshes(), MATERIALS, TEXTURE_KEYS)
    write_canonical(os.path.join(MODEL_DIRECTORY, "toon_test_kit.gltf.cook.json"), COOK_SIDECAR)
    print(f"[generate_toon_test_kit] wrote {MODEL_DIRECTORY}")


if __name__ == "__main__":
    refuse_arguments(__doc__)
    main()
