"""Where rain and dirt mark the houses of the city alley, and the images of the marks (fetch_city_alley.py):
runs from the ends of window sills and from cornices, leaks at the joints of the rain pipes, splashes at the ground."""

import json
import math

import numpy as np
from material_library_maps import evenly_spread, tileable_noise
from mesh_parts import mesh_parts
from PIL import Image

SIZE = 512
SEED = 7
RUNS = ("run_0", "run_1", "run_2")
SPLASHES = ("splash_0", "splash_1")
LEAKS = ("leak_0", "leak_1")
MUD = (0.10, 0.085, 0.065)
SOOT = (0.03, 0.027, 0.023)
DEPTH_M = 0.16


def smoothstep(start, end, value):
    t = np.clip((value - start) / (end - start), 0, 1)
    return t * t * (3 - 2 * t)


def noise(random_source, falloff, stretch=1.0):
    return evenly_spread(tileable_noise(random_source, falloff, stretch=(1.0, stretch)))


def noise_per_column(random_source, falloff):
    """One value from 0 to 1 for each column, close for columns that are close."""
    spectrum = np.fft.rfft(random_source.standard_normal(SIZE))
    spectrum *= np.r_[0.0, np.arange(1, SIZE // 2 + 1) ** -falloff]
    ranks = np.argsort(np.argsort(np.fft.irfft(spectrum, SIZE)))
    return (ranks / (SIZE - 1.0))[None, :]


def run_coverage(random_source, u, v):
    """Streaks of different lengths from the top, dense at both ends, where a sill sheds its water."""
    at_ends = np.exp(-(((u - 0.1) / 0.07) ** 2)) + np.exp(-(((u - 0.9) / 0.07) ** 2))
    broad, fine = noise_per_column(random_source, 0.75), noise_per_column(random_source, 0.35)
    grain = noise(random_source, 1.5, 5.0)
    length = np.clip(0.2 + 0.62 * broad**1.5 + 0.4 * at_ends, 0.05, 0.98)
    strength = (0.25 + 0.75 * np.clip(0.55 * broad + 0.6 * at_ends, 0, 1)) * (0.55 + 0.45 * fine)
    sides = smoothstep(0, 0.05, u) * smoothstep(0, 0.05, 1 - u)
    top = smoothstep(0, 0.10, v + 0.05 * (fine - 0.5))
    return (1 - smoothstep(0.25 * length, length, v)) * strength * (0.6 + 0.4 * grain) * sides * top


def splash_coverage(random_source, u, v):
    """Damp and mud, densest at the ground, with a ragged top."""
    top = 0.35 + 0.5 * noise(random_source, 1.7)
    grain = noise(random_source, 1.1)
    sides = smoothstep(0, 0.12, u) * smoothstep(0, 0.12, 1 - u)
    return (1 - smoothstep(0.3 * top, top, 1 - v)) * (0.55 + 0.45 * grain) * sides


def leak_coverage(random_source, u, v):
    """A ragged stain that starts and ends softly around the middle, where the pipe stands."""
    broad, grain = noise(random_source, 1.6, 2.5), noise(random_source, 1.1, 3.0)
    width = 0.45 + 0.75 * broad
    across = 1 - smoothstep(0.55 * width, width, np.abs(u - 0.5) * 2.1 + 0.12 * grain)
    along = smoothstep(0, 0.3, v + 0.18 * (broad - 0.5)) * (1 - smoothstep(0.55, 0.97, v + 0.2 * (broad - 0.5)))
    ends = smoothstep(0, 0.06, v) * smoothstep(0, 0.06, 1 - v)
    sides = smoothstep(0, 0.05, u) * smoothstep(0, 0.05, 1 - u)
    return across * along * (0.5 + 0.5 * grain) * ends * sides


def write_images(directory):
    """Returns {name: path}. Cook them without compression: the blocks of BC7 would show as squares on a flat wall."""
    random_source = np.random.default_rng(SEED)
    v, u = np.mgrid[0:SIZE, 0:SIZE] / (SIZE - 1.0)
    directory.mkdir(parents=True, exist_ok=True)
    paths = {}
    for names, coverage_of in ((RUNS, run_coverage), (SPLASHES, splash_coverage), (LEAKS, leak_coverage)):
        for name in names:
            alpha = np.clip(coverage_of(random_source, u, v), 0, 1) ** 0.62
            shade = 0.8 + 0.2 * noise(random_source, 1.6)
            pixels = np.dstack([shade, shade, shade, alpha])
            paths[name] = directory / f"{name}.png"
            Image.fromarray((pixels * 255 + 0.5).astype(np.uint8), "RGBA").save(paths[name])
    return paths


class Meshes:
    """The vertices of a glTF model's meshes, in the model's own axes."""

    def __init__(self, gltf_path):
        self.gltf = json.loads(gltf_path.read_text(encoding="utf-8"))
        self.data = (gltf_path.parent / self.gltf["buffers"][0]["uri"]).read_bytes()

    def positions(self, index):
        parts = []
        for primitive in self.gltf["meshes"][index]["primitives"]:
            accessor = self.gltf["accessors"][primitive["attributes"]["POSITION"]]
            view = self.gltf["bufferViews"][accessor["bufferView"]]
            stride = view.get("byteStride", 12) // 4
            offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
            floats = np.frombuffer(self.data, "<f4", (accessor["count"] - 1) * stride + 3, offset)
            parts.append(np.stack([floats[axis::stride][: accessor["count"]] for axis in range(3)], -1))
        return np.concatenate(parts)


def sill_of(positions):
    """The vertices that stick out furthest near the bottom of a window."""
    low = positions[positions[:, 1] < positions[:, 1].min() + 0.35]
    return low[low[:, 2] > low[:, 2].max() - 0.03]


def place_stains(level, houses, side, color, gltf_path, texture_key):
    """Adds the stains of every wall piece of `houses` and of the rain pipes on them to `level`. The houses' side of the
    alley is -1 at -X and 1 at +X."""
    meshes = Meshes(gltf_path(houses))
    parts = mesh_parts(gltf_path(houses))
    mesh_of_key = {f"engine://models/{houses}/{part}": index for index, part in enumerate(parts)}
    rain_pipe = f"engine://models/modular_metal_gutter/{mesh_parts(gltf_path('modular_metal_gutter'))[1]}"
    random_source = np.random.default_rng(3)

    def put(position, yaw, along, height, size, name, opacity):
        turn = math.radians(yaw)
        level.add(
            "Stain",
            {
                "Decal": {
                    "base_color_texture_path": f"{texture_key}/{name}",
                    "color": list(color),
                    "opacity": round(opacity, 3),
                    "roughness": 0.9,
                    "roughness_blend": 0.6,
                    "size_m": [round(float(size[0]), 3), round(float(size[1]), 3), DEPTH_M],
                },
                "Transform": {
                    "position": [
                        round(float(position[0] + along * math.cos(turn)), 3),
                        round(float(position[1] + height), 3),
                        round(float(position[2] - along * math.sin(turn)), 3),
                    ],
                    # A decal shines along -Z: into the wall.
                    "rotation": [0.0, (yaw + 360) % 360 - 180.0, 0.0],
                },
            },
        )

    for entity in list(level.entities):
        components = entity["components"]
        key = components.get("Mesh", {}).get("mesh_asset_path", "")
        position = components["Transform"].get("position", (0.0, 0.0, 0.0))
        if key == rain_pipe and position[0] * side > 0:
            height = random_source.uniform(1.4, 2.4)
            name = LEAKS[random_source.integers(len(LEAKS))]
            # Behind the pipe, on the wall.
            put(
                [side * 2.9, position[1], position[2]],
                side * 90.0,
                side * 0.3,
                0.45 - height / 2,
                (0.96, height),
                name,
                1.0,
            )
        if key not in mesh_of_key:
            continue
        yaw = components["Transform"].get("rotation", (0.0, 0.0, 0.0))[1]
        vertices = meshes.positions(mesh_of_key[key])
        is_window = entity["name"].startswith("window")
        if is_window:
            vertices = sill_of(vertices)
        low, high = vertices.min(0), vertices.max(0)
        width = high[0] - low[0]
        along = -(low[0] + high[0]) / 2  # The cooker turns models by 180 degrees about +Y.
        if is_window and random_source.random() < 0.8:
            height = random_source.uniform(0.9, 1.5)
            name = RUNS[random_source.integers(len(RUNS))]
            size = (width - 0.04, height)
            put(position, yaw, along, low[1] + 0.03 - height / 2, size, name, random_source.uniform(0.7, 1.0))
        if entity["name"].startswith("crown"):
            height = random_source.uniform(0.6, 1.4)
            name = RUNS[random_source.integers(len(RUNS))]
            size = (width * 1.02, height)
            put(position, yaw, along, low[1] + 0.02 - height / 2, size, name, random_source.uniform(0.6, 0.95))
        if entity["name"].startswith("wall") and position[1] < 0.5:
            height = random_source.uniform(1.0, 1.7)
            name = SPLASHES[random_source.integers(len(SPLASHES))]
            size = (width * 1.25, height)
            put(position, yaw, along, height / 2 - 0.05, size, name, random_source.uniform(0.6, 0.85))
