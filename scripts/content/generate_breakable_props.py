#!/usr/bin/env python3
"""Makes the concrete wall and column and the framed glass that the `destruction` level of samples/showcase breaks.

python scripts/content/generate_breakable_props.py  # numpy

The concrete is a Poly Haven texture (CC0), downloaded once and checked against its sha256."""

import json
import shutil
import sys
from pathlib import Path

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
import numpy as np  # noqa: E402
from cc0_assets import ROOT, download_all  # noqa: E402
from gltf_kit import MeshBuilder, write_gltf  # noqa: E402
from material_library import DOWNLOADS, Scan  # noqa: E402
from no_arguments import refuse_arguments  # noqa: E402

FOLDER = ROOT / "samples/showcase/content/models/destruction_showcase"
CONCRETE = Scan("concrete_wall_008")
TILE_M = 2.71
MAPS = {"color": "concrete_color.jpg", "normal": "concrete_normal.jpg", "arm": "concrete_arm.jpg"}


def bumps(points, seed):
    """Smooth noise of about -1 to 1 whose waves are 0.1 to 1 m long."""
    random_source = np.random.default_rng(seed)
    total = np.zeros(len(points))
    for wave_m in (0.9, 0.45, 0.22, 0.11):
        for _ in range(4):
            direction = random_source.normal(size=3)
            direction /= np.linalg.norm(direction)
            phase = random_source.uniform(0, 2 * np.pi)
            total += np.sin(points @ direction * 2 * np.pi / wave_m + phase) * wave_m**0.5
    return total / 3.0


def grid_lines(size, edge):
    """Along one side: close together at the edges, which are rounded, and 0.12 m apart between them."""
    middle = np.linspace(edge, size - edge, max(2, round((size - 2 * edge) / 0.12) + 1))
    start = np.linspace(0, edge, 4)[:-1]
    return np.concatenate([start, middle, size - start[::-1]])


def add_worn_box(mesh, low, size, edge, seed):
    """A closed box whose edges are rounded more in some places than in others."""
    low, size = np.array(low, float), np.array(size, float)
    lines = [grid_lines(side, edge) for side in size]
    for axis in range(3):
        u, v = (axis + 1) % 3, (axis + 2) % 3
        for side in (0.0, 1.0):
            grid_v, grid_u = np.meshgrid(lines[v], lines[u], indexing="ij")
            flat = np.empty((grid_u.size, 3))
            flat[:, u], flat[:, v], flat[:, axis] = grid_u.ravel(), grid_v.ravel(), side * size[axis]
            radius = edge * np.clip(0.45 + 0.45 * bumps(flat + low, seed), 0.12, 1.0)[:, None]
            core = np.clip(flat, radius, size - radius)
            outward = flat - core
            normal = outward / np.linalg.norm(outward, axis=1, keepdims=True)
            place = core + normal * radius + low
            # Upright faces take the texture upright; every face is as large in it as in the world.
            across, up = (2, 1) if axis == 0 else (0, 1) if axis == 2 else (0, 2)
            uv = np.stack([place[:, across] + 0.37 * seed, -place[:, up]], axis=1) / TILE_M
            base = len(mesh.positions)
            for corner in range(len(flat)):
                mesh.vertex(place[corner], normal[corner], uv[corner])
            columns = len(lines[u])
            for row in range(len(lines[v]) - 1):
                for column in range(columns - 1):
                    a = base + row * columns + column
                    b, c, d = a + 1, a + columns + 1, a + columns
                    mesh.indices.extend((a, b, c, a, c, d) if side else (a, c, b, a, d, c))


def add_bar(mesh, low, size):
    low, size = np.array(low, float), np.array(size, float)
    for axis in range(3):
        u, v = np.eye(3)[(axis + 1) % 3], np.eye(3)[(axis + 2) % 3]
        for sign in (-1.0, 1.0):
            normal = np.eye(3)[axis] * sign
            middle = low + size / 2 + normal * size / 2
            u_half, v_half = u * size / 2 * sign, v * size / 2
            corners = (-u_half - v_half, u_half - v_half, u_half + v_half, -u_half + v_half)
            mesh.quad([middle + corner for corner in corners], normal)


def concrete_material():
    material = {
        "pbrMetallicRoughness": {
            # The scan is yellower than concrete in the sun.
            "baseColorFactor": [0.78, 0.84, 1.0, 1.0],
            "metallicFactor": 0.0,
            "baseColorTexture": {"index": 0},
            "metallicRoughnessTexture": {"index": 2},
        },
        "normalTexture": {"index": 1},
        "occlusionTexture": {"index": 2},
    }
    texture_keys = {
        "textures": [{"source": index, "sampler": 0} for index in range(len(MAPS))],
        "samplers": [{"wrapS": 10497, "wrapT": 10497}],
        "images": [{"uri": file} for file in MAPS.values()],
    }
    return {"concrete": material}, texture_keys


def write_model(name, mesh, materials, texture_keys, fracture):
    (material,) = materials
    script = Path(__file__).name
    write_gltf(FOLDER, name, name, [(name, [(material, mesh)])], materials, texture_keys, script)
    if fracture:
        text = json.dumps({"fracture": {"material": fracture}}, indent=2) + "\n"
        (FOLDER / f"{name}.gltf.cook.json").write_text(text, encoding="utf-8", newline="\n")


def main():
    refuse_arguments(__doc__)
    FOLDER.mkdir(parents=True, exist_ok=True)
    download_all([CONCRETE], DOWNLOADS)
    for (name, _, _), role in zip(CONCRETE.downloads(), ("color", "normal", "arm", "height"), strict=True):
        if role in MAPS:
            shutil.copyfile(DOWNLOADS / name, FOLDER / MAPS[role])

    concrete, textures = concrete_material()
    wall = MeshBuilder()
    add_worn_box(wall, (-2.4, 0.0, -0.14), (4.8, 2.6, 0.28), 0.035, 1)
    add_worn_box(wall, (-2.46, 2.58, -0.2), (4.92, 0.12, 0.4), 0.03, 2)
    write_model("concrete_wall", wall, concrete, textures, "Stone")

    column = MeshBuilder()
    add_worn_box(column, (-0.36, 0.0, -0.36), (0.72, 0.26, 0.72), 0.04, 3)
    add_worn_box(column, (-0.23, 0.24, -0.23), (0.46, 3.0, 0.46), 0.04, 4)
    add_worn_box(column, (-0.33, 3.2, -0.33), (0.66, 0.22, 0.66), 0.04, 5)
    write_model("concrete_column", column, concrete, textures, "Stone")

    pane = MeshBuilder()
    add_bar(pane, (-0.8, 0.12, -0.005), (1.6, 2.0, 0.01))
    glass = {
        "alphaMode": "BLEND",
        "pbrMetallicRoughness": {
            "baseColorFactor": [0.62, 0.72, 0.7, 0.12],
            "metallicFactor": 0,
            "roughnessFactor": 0.03,
        },
    }
    write_model("glass_pane", pane, {"glass": glass}, None, "Glass")

    frame = MeshBuilder()
    for low, size in (
        ((-0.87, 0.0, -0.05), (0.08, 2.2, 0.1)),
        ((0.79, 0.0, -0.05), (0.08, 2.2, 0.1)),
        ((-0.79, 0.05, -0.05), (1.58, 0.08, 0.1)),
        ((-0.79, 2.11, -0.05), (1.58, 0.08, 0.1)),
        ((-0.95, 0.0, -0.35), (0.16, 0.05, 0.7)),
        ((0.79, 0.0, -0.35), (0.16, 0.05, 0.7)),
    ):
        add_bar(frame, low, size)
    steel = {"pbrMetallicRoughness": {"baseColorFactor": [0.05, 0.06, 0.065, 1], "metallicFactor": 0}}
    steel["pbrMetallicRoughness"]["roughnessFactor"] = 0.45
    write_model("glass_frame", frame, {"painted_steel": steel}, None, None)


if __name__ == "__main__":
    main()
