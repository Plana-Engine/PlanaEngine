#!/usr/bin/env python3
"""Generates the look-dev reference kit (CC0, fully procedural, standard library only).

Output (deterministic, re-runnable):
  engine/content/models/lookdev_kit/lookdev_kit.gltf + .bin

One prop for the look-dev scenes (engine/content/scenes/lookdev_*.scene.json): a dark pedestal with an
18% gray diffuse ball and a chrome ball on top and a 24-patch color chart on its front face. Origin = pedestal base
center on the floor, chart facing +Z. Every material is plain glTF PBR (no textures), so the kit shows how the
lighting, exposure and tone mapping treat known albedos:
  - gray ball   linear albedo 0.18 (middle gray), dielectric, roughness 0.6: diffuse light direction and falloff
  - chrome ball metal, roughness 0.05: what the environment / IBL reflects
  - chart       the classic 6 x 4 color checker (sRGB values below, converted to linear albedo)

Usage: python scripts/content/generate_lookdev_kit.py
"""

import os
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gltf_kit import MeshBuilder, add_box, add_sphere, pbr, write_gltf  # noqa: E402
from no_arguments import refuse_arguments  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MODEL_DIRECTORY = os.path.join(ROOT, "engine", "content", "models", "lookdev_kit")

PEDESTAL_SIZE = (0.42, 1.0, 0.26)
BALL_RADIUS = 0.1
CHART_CENTER_Y = 0.7
PATCH_SIZE = 0.05
PATCH_GAP = 0.006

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


def build_meshes():
    width, height, depth = PEDESTAL_SIZE
    meshes = []

    pedestal = MeshBuilder()
    add_box(pedestal, (0.0, height * 0.5, 0.0), PEDESTAL_SIZE)
    meshes.append(("Pedestal", [("LookDev_Pedestal", pedestal)]))

    for name, x in (("GrayBall", -0.105), ("ChromeBall", 0.105)):
        ball = MeshBuilder()
        add_sphere(ball, (x, height + BALL_RADIUS, 0.0), BALL_RADIUS, 48, 24)
        meshes.append((name, [(f"LookDev_{name}", ball)]))

    chart_w = 6 * PATCH_SIZE + 7 * PATCH_GAP
    chart_h = 4 * PATCH_SIZE + 5 * PATCH_GAP
    face_z = depth * 0.5
    board = MeshBuilder()
    add_box(board, (0.0, CHART_CENTER_Y, face_z + 0.002), (chart_w, chart_h, 0.004))
    meshes.append(("ChartBoard", [("LookDev_ChartBoard", board)]))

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
        meshes.append((f"Chart{index + 1:02d}_{name}", [(f"LookDev_Chart{index + 1:02d}_{name}", patch)]))
    return meshes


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


def main():
    write_gltf(MODEL_DIRECTORY, "lookdev_kit", "LookDevKit", build_meshes(), build_materials())
    print(f"[generate_lookdev_kit] wrote {MODEL_DIRECTORY}")


if __name__ == "__main__":
    refuse_arguments(__doc__)
    main()
