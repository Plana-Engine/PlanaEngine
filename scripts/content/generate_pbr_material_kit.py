#!/usr/bin/env python3
"""Generates the background PBR material kit (CC0, fully procedural, standard library only).

Output (deterministic, re-runnable):
  engine/content/models/pbr_material_kit/pbr_material_kit.gltf + .bin
  engine/content/models/pbr_material_kit/pbr_material_kit.gltf.cook.json   (detail normal on the wet floor)
  engine/content/models/pbr_material_kit/tile_detail_normal.png       (tiling 4 x 4 tile normal map)

The props of the lookdev_materials scene, which checks the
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

import math
import os
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "check"))
from format_json import write_canonical  # noqa: E402
from gltf_kit import MeshBuilder, add_box, add_sphere, pbr, write_gltf  # noqa: E402
from no_arguments import refuse_arguments  # noqa: E402
from png_writer import write_png  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MODEL_NAME = "pbr_material_kit"
MODEL_DIRECTORY = os.path.join(ROOT, "engine", "content", "models", MODEL_NAME)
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


def row_x(index, count, spacing=0.7):
    """Rows run toward -X in glTF, so after the cooker's turn the first item is on the engine's -X (left from the
    camera)."""
    return ((count - 1) * 0.5 - index) * spacing


def build_meshes():
    meshes = []
    floor = MeshBuilder()
    add_box(floor, (0.0, -FLOOR_SIZE[1] * 0.5, 0.0), FLOOR_SIZE, uv_per_m=0.5)
    meshes.append(("WetFloor", [("Pbr_WetTile", floor)]))

    wall = MeshBuilder()
    add_box(wall, (0.0, WALL_SIZE[1] * 0.5, WALL_Z), WALL_SIZE, uv_per_m=1.0)
    meshes.append(("BackWall", [("Pbr_Plaster", wall)]))

    plinths = MeshBuilder()
    for row_z in (METAL_ROW_Z, SPECIAL_ROW_Z):
        add_box(plinths, (0.0, PLINTH_HEIGHT * 0.5, row_z), (3.6, PLINTH_HEIGHT, 0.5), uv_per_m=1.0)
    meshes.append(("Plinths", [("Pbr_Plinth", plinths)]))

    center_y = PLINTH_HEIGHT + SPHERE_RADIUS
    for index, roughness in enumerate(METAL_ROUGHNESS):
        sphere = MeshBuilder()
        add_sphere(sphere, (row_x(index, len(METAL_ROUGHNESS)), center_y, METAL_ROW_Z), SPHERE_RADIUS, 40, 20)
        meshes.append((f"Metal_R{int(roughness * 10):02d}", [(f"Pbr_Iron_R{int(roughness * 10):02d}", sphere)]))

    specials = ("CarPaint", "Glass", "Cloth", "Gem")
    for index, name in enumerate(specials):
        sphere = MeshBuilder()
        add_sphere(sphere, (row_x(index, len(specials), 0.85), center_y, SPECIAL_ROW_Z), SPHERE_RADIUS, 40, 20)
        meshes.append((name, [(f"Pbr_{name}", sphere)]))
    return meshes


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

    write_png(path, size, size, b"".join(pixel(x, y) for y in range(size) for x in range(size)))


def write_cook_sidecar():
    sidecar = {
        "Materials": [
            {"Name": "Pbr_WetTile", "DetailNormal": DETAIL_NORMAL_FILE, "DetailUvScale": 1.0},
        ]
    }
    write_canonical(os.path.join(MODEL_DIRECTORY, f"{MODEL_NAME}.gltf.cook.json"), sidecar)


def main():
    os.makedirs(MODEL_DIRECTORY, exist_ok=True)
    write_gltf(MODEL_DIRECTORY, MODEL_NAME, "PbrMaterialKit", build_meshes(), build_materials())
    write_detail_normal(os.path.join(MODEL_DIRECTORY, DETAIL_NORMAL_FILE))
    write_cook_sidecar()
    print(f"[generate_pbr_material_kit] wrote {MODEL_DIRECTORY}")


if __name__ == "__main__":
    refuse_arguments(__doc__)
    main()
