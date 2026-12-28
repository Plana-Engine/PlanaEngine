#!/usr/bin/env python3
"""Builds the campfire model: a scanned ring of stones around generated firewood and coals.

    python scripts/content/generate_campfire_model.py  # about 30 s; needs numpy, scipy and Pillow (pip install)

Output: engine/content/models/campfire/ (glTF, origin on the ground in the middle of the ring) with three meshes, which
engine/content/prefabs/campfire/campfire.prefab.json shows with the flames, the smoke and the light:
  mesh_0 fire_pit  Poly Haven's scan, its stones blackened where they face the fire
  mesh_1 wood      logs and sticks, bark at one end and burnt with glowing cracks at the other
  mesh_2 coal      broken coals, glowing in the middle and gray at the rim, on a bed of ash

Sources: https://polyhaven.com/a/stone_fire_pit and https://polyhaven.com/a/bark_brown_02 (CC0 1.0). The downloads are
kept in downloads/campfire/ and checked against their sha256.
"""

import math
import pathlib
import sys
from dataclasses import dataclass

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter, map_coordinates
from scipy.spatial import cKDTree

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from cc0_assets import ROOT, PolyHaven, PolyHavenModel, download_all  # noqa: E402
from downloads_directory import downloads_directory  # noqa: E402
from gltf_mesh import GltfWriter, Part, grid_triangles, join, read_parts, smooth_normals  # noqa: E402
from no_arguments import refuse_arguments  # noqa: E402

DOWNLOADS = downloads_directory() / "campfire"
OUTPUT = ROOT / "engine/content" / "models" / "campfire"

FIRE_PIT = PolyHavenModel(
    "stone_fire_pit",
    {
        "gltf/2k/stone_fire_pit/stone_fire_pit_2k.gltf": (
            "ec9fbcbde245600ee8ea7c53de99599c1877e1fe10760cf90faac6988048c56c"
        ),
        "gltf/4k/stone_fire_pit/stone_fire_pit.bin": "83528a314ac1ff67a583a59640612e7f8dca803dbb581188b8226d9b661ef0d6",
        "jpg/2k/stone_fire_pit/stone_fire_pit_arm_2k.jpg": (
            "e710477110468a6f154ca8a106ce3a8dc33007be418c45565cdcae092de58400"
        ),
        "jpg/2k/stone_fire_pit/stone_fire_pit_diff_2k.jpg": (
            "79a4a9a09d1654077fd07b354b95ed6996a0670171bfad8aa320f348d3c73c7e"
        ),
        "jpg/2k/stone_fire_pit/stone_fire_pit_nor_gl_2k.jpg": (
            "abb35b4c48a221f5ca5a4ca4f3ae63cfa12a3cf5002021a90e9b96bb780f8134"
        ),
    },
)
BARK = PolyHaven(
    "bark_brown_02",
    (
        "285051e34826ace29f4ab438ad35cc1201b2aae0a6157a5f3c0bf6667bbc539e",
        "aaba4529c3167a7811b4dbf5b4327d054a166c2fc8ea08ebd249a2692adace41",
        "d04abcb75755426cb9ae4f3190d5149f631ac35d100b921caeb565e44cd7365a",
    ),
)

# The wood texture stacks one strip per way a log has burnt: u runs along the log, v around it. A log is burnt from
# u = 0 (the end in the fire) to about WOOD_BURNT_TO, so the last strip is burnt through.
WOOD_BURNT_TO = (0.60, 0.42, 0.74, 1.4)
STRIP_COUNT = len(WOOD_BURNT_TO)
STRIP_PIXELS = (2048, 512)
STRIP_M = (0.66, 0.29)
# The upper half of the coal texture is coals, hot at u = 0 and burnt out at u = 1, the lower half is ash.
COAL_PIXELS = 1024
COAL_M = 0.50
ASH_M = 1.0

GROUND_Y = -0.06

# Dimmer than real embers (thousands of nits), so that the glow keeps its color at the night exposure (EV 5.6) that
# the lights and flames of the campfire are made for.
WOOD_GLOW_NITS = 116.0
COAL_GLOW_NITS = 145.0


def smoothstep(start, end, value):
    t = np.clip((value - start) / (end - start), 0, 1)
    return t * t * (3 - 2 * t)


def fractal_noise(width, height, cells, octaves, seed):
    """Tileable noise around 0.5; `cells` counts the largest bumps across and down."""
    random = np.random.default_rng(seed)
    result = np.zeros((height, width), np.float32)
    amplitude, total = 1, 0
    across, down = cells
    for _ in range(octaves):
        grid = random.random((down, across)).astype(np.float32)
        y, x = np.meshgrid(np.arange(height) * down / height, np.arange(width) * across / width, indexing="ij")
        result += amplitude * map_coordinates(grid, [y, x], order=3, mode="grid-wrap")
        total += amplitude
        amplitude *= 0.5
        across *= 2
        down *= 2
    return result / total


def crack_pattern(width, height, size_m, cell_m, seed, warp_m, jitter=0.85):
    """Splits a tileable rectangle into irregular cells: distance to the cell's center and to its crack (both in
    meters) and the cell's index, per pixel."""
    random = np.random.default_rng(seed)
    size_x, size_y = size_m
    count_x, count_y = round(size_x / cell_m[0]), round(size_y / cell_m[1])
    column, row = np.meshgrid(np.arange(count_x), np.arange(count_y))
    x = (column + (row % 2) * 0.5 + 0.5 + (random.random(column.shape) - 0.5) * jitter) * size_x / count_x
    y = (row + 0.5 + (random.random(column.shape) - 0.5) * jitter) * size_y / count_y
    centers = np.stack([x.ravel() % size_x, y.ravel()], 1)
    shifts = [(a * size_x, b * size_y) for a in (-1, 0, 1) for b in (-1, 0, 1)]
    aspect = cell_m[0] / cell_m[1]
    tree = cKDTree(np.concatenate([centers + shift for shift in shifts]) * [1, aspect])
    x, y = np.meshgrid((np.arange(width) + 0.5) * size_x / width, (np.arange(height) + 0.5) * size_y / height)
    x = x + (fractal_noise(width, height, (24, 10), 3, seed + 5) - 0.5) * warp_m
    y = y + (fractal_noise(width, height, (24, 10), 3, seed + 6) - 0.5) * warp_m
    distance, nearest = tree.query(np.stack([x.ravel(), y.ravel() * aspect], 1), k=2, workers=-1)
    to_center = distance[:, 0].reshape(height, width).astype(np.float32)
    to_crack = (distance[:, 1] - distance[:, 0]).reshape(height, width).astype(np.float32)
    return to_center, to_crack, nearest[:, 0].reshape(height, width) % len(centers)


def random_per_cell(cell, seed):
    return np.random.default_rng(seed).random(cell.max() + 1)[cell]


def gray(red, green, blue, amount):
    return np.array([red, green, blue], np.float32) * amount[..., None]


def normal_map(height, pixel_x_m, pixel_y_m):
    down, across = np.gradient(gaussian_filter(height, 0.6, mode="wrap"))
    normal = np.stack([-across / pixel_x_m, down / pixel_y_m, np.ones_like(height)], -1)
    return normal / np.linalg.norm(normal, axis=-1, keepdims=True) * 0.5 + 0.5


def to_srgb(linear):
    return np.clip(linear, 0, 1) ** (1 / 2.2)


def read_image(path):
    return np.asarray(Image.open(path).convert("RGB"), np.float32) / 255


def write_image(name, values, quality):
    pixels = (np.clip(values, 0, 1) * 255 + 0.5).astype(np.uint8)
    Image.fromarray(pixels).save(OUTPUT / "textures" / f"{name}.jpg", quality=quality, subsampling=0)


def write_material_maps(name, base, normal, orm, glow):
    write_image(f"{name}_base", to_srgb(base), 92)
    write_image(f"{name}_normal", normal, 86)
    write_image(f"{name}_orm", orm, 86)
    write_image(f"{name}_emissive", to_srgb(glow), 90)


def wood_strip(index, burnt_to, bark, bark_occlusion):
    """Base color, height in meters, occlusion, roughness and glow of one strip."""
    width, height = STRIP_PIXELS

    def noise(cells, octaves, seed):
        return fractal_noise(width, height, cells, octaves, seed + index)

    u = np.linspace(0, 1, width)[None, :]
    edge_noise = noise((6, 3), 5, 10)
    mottle = noise((40, 10), 4, 20)
    grain = noise((10, 150), 3, 60)
    powder = noise((70, 24), 4, 90)
    burnt = smoothstep(-0.09, 0.09, (burnt_to - u) + (edge_noise - 0.5) * 0.55)

    # Charcoal breaks into blocks, and each block into smaller ones.
    _, block_edge, block = crack_pattern(width, height, STRIP_M, (0.021, 0.030), 30 + index, warp_m=0.012)
    _, chip_edge, _ = crack_pattern(width, height, STRIP_M, (0.0075, 0.011), 40 + index, warp_m=0.006)
    block_crack = 1 - smoothstep(0, 0.0030, block_edge)
    chip_crack = 1 - smoothstep(0, 0.0014, chip_edge)
    block_random = random_per_cell(block, 50 + index)
    dome = smoothstep(0, 0.008, block_edge)
    charcoal_height = 0.0022 * dome + 0.0008 * smoothstep(0, 0.003, chip_edge)
    charcoal_height = charcoal_height + 0.0008 * (grain - 0.5) + 0.0022 * (block_random - 0.5)

    rows = (np.arange(height) * 1100 // height + index * 230) % bark.shape[0]
    columns = (np.arange(width) + index * 511) % bark.shape[1]
    bark_color = bark[rows][:, columns]
    bark_depth = bark_occlusion[rows][:, columns]
    luminance = bark_color.mean(-1, keepdims=True)
    bark_color = (luminance + (bark_color - luminance) * 0.55) * np.array([0.95, 0.80, 0.66]) * 0.8
    scorched = smoothstep(0.30, -0.02, (u - burnt_to) + (edge_noise - 0.5) * 0.4)
    bark_color = bark_color * (1 - 0.86 * scorched[..., None])

    ash_near_edge = 0.16 * (1 - smoothstep(0, 0.5, np.abs(u - burnt_to * 0.55)))
    ash = smoothstep(0.44, 0.80, mottle * 0.62 + block_random * 0.12 + powder * 0.28 + ash_near_edge - 0.06)
    ash = ash * (0.35 + 0.65 * dome) * (1 - chip_crack * 0.35) * (0.45 + 0.55 * powder)
    ash_brightness = 0.05 + 0.41 * smoothstep(0.25, 0.6, np.broadcast_to(u, ash.shape))
    charcoal_color = gray(0.013, 0.012, 0.012, 0.6 + 0.9 * grain) * (1 - ash[..., None] * 0.8)
    charcoal_color = charcoal_color + gray(0.26, 0.25, 0.24, ash * ash_brightness * (0.6 + 0.8 * mottle))

    base = bark_color * (1 - burnt[..., None]) + charcoal_color * burnt[..., None]
    relief = (bark_depth - 0.5) * 0.006 * (1 - burnt) + charcoal_height * burnt - 0.0025 * burnt
    roughness = 0.92 * (1 - burnt)
    roughness = roughness + burnt * (0.62 + 0.33 * np.maximum(ash, block_crack) + 0.12 * (grain - 0.5))
    occlusion = (0.35 + 0.65 * bark_depth) * (1 - burnt)
    occlusion = occlusion + burnt * (1 - 0.75 * block_crack) * (1 - 0.4 * chip_crack)

    # The glow sits deep in some of the cracks, on a few whole faces, and at the tip.
    heat = noise((9, 5), 4, 70) * 0.75 + 0.30 * (1 - smoothstep(0, burnt_to * 0.85, u))
    heat = burnt * smoothstep(0.40, 0.68, heat)
    vary = smoothstep(0.34, 0.70, noise((34, 14), 3, 97))
    crack_width = 0.0007 + 0.0040 * smoothstep(0.40, 0.75, noise((16, 8), 4, 95))
    deep = np.exp(-((block_edge / crack_width) ** 2)) * vary + 0.22 * np.exp(-((chip_edge / 0.0009) ** 2)) * vary**2
    face = smoothstep(0.70, 0.95, noise((14, 8), 4, 80) * 0.8 + heat * 0.35 + 0.15 * (block_random - 0.5))
    face = face * heat * 0.55 * (0.3 + 0.7 * powder) * vary
    patches = smoothstep(0.42, 0.66, noise((12, 7), 4, 99))
    tip = 0.38 * burnt * smoothstep(0.13, 0, u) * (0.15 + 0.9 * smoothstep(0.42, 0.68, mottle))
    glow = tip * (0.8 + 0.25 * block_crack) + heat * (deep * 0.85 + face * 1.5) * (0.12 + 0.88 * patches)
    glow = np.clip(glow, 0, 1.2)
    stops = (0, 0.5, 1)
    colors = ((0.55, 0.02, 0.0), (1, 0.13, 0.012), (1.0, 0.36, 0.06))
    glow_color = np.stack([np.interp(glow * 0.9, stops, channel) for channel in np.transpose(colors)], -1)
    return base, relief, occlusion, roughness, glow_color * (glow**1.6)[..., None]


def write_wood_textures():
    """Returns the height map, which the logs are displaced by."""
    color, _, arm = (DOWNLOADS / name for name, _, _ in BARK.downloads())
    bark = np.rot90(read_image(color) ** 2.2)
    bark_occlusion = np.rot90(read_image(arm)[..., 0])
    strips = [wood_strip(index, burnt_to, bark, bark_occlusion) for index, burnt_to in enumerate(WOOD_BURNT_TO)]
    base, relief, occlusion, roughness, glow = (np.concatenate(maps) for maps in zip(*strips, strict=True))
    normal = normal_map(relief, STRIP_M[0] / STRIP_PIXELS[0], STRIP_M[1] / STRIP_PIXELS[1])
    write_material_maps("wood", base, normal, np.stack([occlusion, roughness, np.zeros_like(occlusion)], -1), glow)
    return relief


def coal_half():
    """Base color, normal, occlusion, roughness and glow of the coals."""
    width, height = COAL_PIXELS, COAL_PIXELS // 2
    size_m = (COAL_M, COAL_M / 2)
    u = np.linspace(0, 1, width)[None, :]
    large = fractal_noise(width, height, (10, 5), 4, 401)
    medium = fractal_noise(width, height, (28, 14), 4, 402)
    fine = fractal_noise(width, height, (120, 60), 3, 403)
    fibers = fractal_noise(width, height, (14, 150), 3, 404)
    _, edge, block = crack_pattern(width, height, size_m, (0.016, 0.014), 405, warp_m=0.012)
    _, chip_edge, _ = crack_pattern(width, height, size_m, (0.0055, 0.005), 406, warp_m=0.004)
    crack = np.exp(-((edge / 0.0016) ** 2))
    chip_crack = np.exp(-((chip_edge / 0.0006) ** 2))
    ash = medium * 0.5 + fine * 0.25 + random_per_cell(block, 407) * 0.22 + 0.42 * (u - 0.42)
    ash = smoothstep(0.36, 0.72, ash)
    base = gray(0.016, 0.014, 0.013, 0.6 + 0.9 * fibers) * (1 - ash[..., None])
    base = base + gray(0.36, 0.345, 0.33, ash * (0.55 + 0.6 * fine) * (1 - 0.5 * crack))

    heat = np.clip(1.15 - 1.45 * u + (large - 0.5) * 1.1, 0, 1)
    patches = smoothstep(0.35, 0.65, fractal_noise(width, height, (20, 10), 3, 408))
    glow = 0.34 + 0.75 * smoothstep(0.30, 0.75, medium) + (0.34 * crack + 0.10 * chip_crack) * patches
    glow = np.clip(heat * glow * (1 - 0.80 * ash), 0, 1.25)
    stops = (0, 0.25, 0.55, 0.9, 1.25)
    colors = ((0.35, 0.006, 0), (0.75, 0.035, 0.002), (1, 0.13, 0.012), (1, 0.27, 0.035), (1, 0.42, 0.08))
    glow_color = np.stack([np.interp(glow, stops, channel) for channel in np.transpose(colors)], -1)

    relief = 0.0016 * smoothstep(0, 0.005, edge) + 0.0005 * fibers + 0.0006 * fine + 0.0008 * ash * medium
    normal = normal_map(relief, size_m[0] / width, size_m[1] / height)
    return base, normal, 1 - 0.6 * crack, np.clip(0.72 + 0.25 * ash, 0, 1), glow_color * (glow**1.9)[..., None]


def ash_half():
    """Base color, normal, occlusion, roughness and glow of the ash bed: powder with bits of charcoal in it."""
    width, height = COAL_PIXELS, COAL_PIXELS // 2
    size_m = (ASH_M, ASH_M / 2)
    clumps = fractal_noise(width, height, (9, 5), 5, 411)
    powder = fractal_noise(width, height, (170, 90), 3, 412)
    dust = fractal_noise(width, height, (300, 150), 2, 416)
    to_center, _, cell = crack_pattern(width, height, size_m, (0.018, 0.018), 413, warp_m=0.01, jitter=1)
    chance = random_per_cell(cell, 414)
    size = random_per_cell(cell, 417) ** 2
    distance = to_center + 0.007 * (powder - 0.5) + 0.004 * (dust - 0.5)
    bits = (chance > 0.45) * smoothstep(0.0010 + 0.0055 * size, 0.0006 + 0.0035 * size, distance)
    brightness = 0.30 + 0.70 * smoothstep(0.30, 0.70, clumps) + 0.9 * (powder - 0.5) + 0.6 * (dust - 0.5)
    base = np.maximum(gray(0.17, 0.158, 0.148, brightness), 0.01) * (1 - 0.93 * bits[..., None])
    sparks = (chance > 0.93) * smoothstep(0.005, 0.001, to_center)
    sparks = sparks * smoothstep(0.45, 0.7, fractal_noise(width, height, (6, 3), 3, 415))
    relief = 0.004 * clumps + 0.0012 * powder + 0.0025 * bits
    normal = normal_map(relief, size_m[0] / width, size_m[1] / height)
    return base, normal, 1 - 0.3 * bits, np.full_like(clumps, 0.97), gray(1, 0.16, 0.015, sparks * 0.8)


def write_coal_textures():
    base, normal, occlusion, roughness, glow = (
        np.concatenate(halves) for halves in zip(coal_half(), ash_half(), strict=True)
    )
    write_material_maps("coal", base, normal, np.stack([occlusion, roughness, np.zeros_like(occlusion)], -1), glow)


def smooth_part(positions, uvs, triangles):
    positions = positions.astype(np.float32)
    return Part(positions, smooth_normals(positions, triangles, decimals=5), uvs, triangles)


def around(radius, degrees, y):
    angle = math.radians(degrees)
    return np.array([radius * math.cos(angle), y, radius * math.sin(angle)])


@dataclass(frozen=True)
class Log:
    """`start` lies in the fire and burns, `strip` picks how far (see WOOD_BURNT_TO)."""

    start: np.ndarray
    end: np.ndarray
    start_radius: float
    end_radius: float
    strip: int
    seed: int
    bend: float = 0.03
    rings: int = 80
    sides: int = 40


def build_log(log, wood_height):
    random = np.random.default_rng(log.seed)
    axis = log.end - log.start
    length = np.linalg.norm(axis)
    axis = axis / length
    side = np.cross([0, 1, 0] if abs(axis[1]) < 0.9 else [1, 0, 0], axis)
    side /= np.linalg.norm(side)
    up = np.cross(axis, side)

    row = log.sides + 1  # The first and the last vertex of a ring share a place, not a uv.
    along = np.linspace(0, 1, log.rings + 1)[:, None]
    angle = np.linspace(0, 2 * np.pi, row)[None, :]
    roll = random.random()
    phase = random.random(6) * 6.28
    bend_side = log.bend * length * (np.sin(along * 3.1 + phase[0]) * 0.6 + np.sin(along * 7 + phase[1]) * 0.2)
    bend_up = log.bend * length * (np.sin(along * 2.7 + phase[2]) * 0.6 + np.sin(along * 6 + phase[3]) * 0.2)
    radius = log.start_radius + (log.end_radius - log.start_radius) * along
    radius = radius * (1 + 0.07 * np.sin(along * 9 + phase[4]) + 0.04 * np.sin(along * 23 + phase[5]))
    lumps = 1 + 0.10 * np.cos(2 * angle + phase[1] + along * 2) + 0.06 * np.cos(3 * angle + phase[2] - along * 3)

    thickest = max(log.start_radius, log.end_radius)
    turns = max(0.4, 2 * np.pi * thickest / STRIP_M[1]) if thickest > 0.03 else 0.5
    u = np.broadcast_to(along * min(1, length / STRIP_M[0]), lumps.shape)
    v = np.broadcast_to(angle / (2 * np.pi) * turns + roll, lumps.shape)
    pixel_x = (u * (STRIP_PIXELS[0] - 1)).astype(int)
    pixel_y = ((log.strip + v % 1) * STRIP_PIXELS[1]).astype(int)
    displacement = wood_height[pixel_y, pixel_x]
    displacement[:, -1] = displacement[:, 0]
    distance = radius * lumps + displacement
    center = log.start + axis * length * along + side * bend_side + up * bend_up
    ring_offsets = np.cos(angle)[..., None] * side + np.sin(angle)[..., None] * up
    rings = center[:, None, :] + ring_offsets * distance[..., None]

    positions = [rings.reshape(-1, 3)]
    uvs = [np.stack([u, v], -1).reshape(-1, 2)]
    triangles = [grid_triangles(log.rings, log.sides)]

    # Rough, rounded ends.
    end_rings = 5
    for ring, outward in ((0, -1), (log.rings, 1)):
        rim = rings[ring]
        middle = rim[:-1].mean(0)
        size = np.linalg.norm(rim[:-1] - middle, axis=1).mean()
        first = sum(len(part) for part in positions)
        for step in range(end_rings + 1):
            inward = step / end_rings
            bumps = (random.random(row) - 0.5) * 0.10 * size * (step > 0)
            bumps[-1] = bumps[0]
            if step == end_rings:
                bumps[:] = bumps[0]
            swell = outward * size * 0.10 * math.sin(math.pi * 0.5 * inward)
            positions.append(middle + (rim - middle) * (1 - inward) + np.outer(bumps + swell, axis))
            end_u = np.clip(u[ring] - (0.02 + 0.07 * inward) * outward, 0, 1)
            uvs.append(np.stack([end_u, v[ring]], 1))
        cap = grid_triangles(end_rings, log.sides, first)
        triangles.append(cap if outward > 0 else cap[:, ::-1])

    uvs = np.concatenate(uvs)
    if uvs[:, 1].max() > 1 or uvs[:, 1].min() < 0:  # The strips do not wrap around: mirror v into the strip.
        uvs[:, 1] = 1 - np.abs((uvs[:, 1] % 2) - 1)
    uvs[:, 1] = (log.strip + 0.004 + uvs[:, 1] * 0.992) / STRIP_COUNT
    return smooth_part(np.concatenate(positions), uvs, np.concatenate(triangles))


def build_wood(random, wood_height):
    logs = []
    # Five logs lean into the fire with their burnt ends up in the middle.
    leaning = (
        (8, 0.40, 0.050, 0.044, 0),
        (97, 0.42, 0.044, 0.040, 1),
        (171, 0.39, 0.054, 0.046, 2),
        (262, 0.43, 0.046, 0.040, 0),
        (318, 0.40, 0.040, 0.036, 2),
    )
    for index, (degrees, distance, start_radius, end_radius, strip) in enumerate(leaning):
        top = around(0.055, degrees + 168 + random.uniform(-25, 25), 0.30 + random.uniform(-0.03, 0.05))
        bottom = around(distance, degrees, GROUND_Y + 0.055)
        logs.append(Log(top, bottom, start_radius * 0.72, end_radius * 1.08, strip, 100 + index))
    # Three burnt through ones lie in the coals.
    lying = ((40, 0.30, 0.0, 0.050), (130, 0.27, 0.02, 0.045), (205, 0.31, -0.005, 0.042))
    for index, (degrees, distance, y, radius) in enumerate(lying):
        start = around(distance, degrees, y + GROUND_Y + 0.06)
        end = around(distance * 0.95, degrees + 160, y + GROUND_Y + 0.045)
        logs.append(Log(start, end, radius, radius * 0.92, 3, 200 + index))
    for index in range(11):
        degrees = random.uniform(0, 360)
        distance = random.uniform(0.26, 0.40)
        top = around(0.04 + random.random() * 0.10, degrees + random.uniform(120, 240), random.uniform(0.10, 0.27))
        stick = Log(
            top,
            around(distance, degrees, GROUND_Y + 0.03),
            random.uniform(0.008, 0.014),
            random.uniform(0.011, 0.018),
            int(random.integers(0, STRIP_COUNT)),
            300 + index,
            bend=0.07,
            rings=28,
            sides=12,
        )
        logs.append(stick)
    return join([build_log(log, wood_height) for log in logs])


def build_coal(center, size, seed, burnt_out):
    """A block of charcoal with broken faces; `burnt_out` from 0 (glowing) to 1 (gray)."""
    random = np.random.default_rng(seed)
    cells = 5 if size > 0.017 else 3
    line = np.linspace(-1, 1, cells + 1)
    across, down = (grid.ravel() for grid in np.meshgrid(line, line))
    positions, triangles = [], []
    for axis in range(3):
        for sign in (-1, 1):
            face = np.zeros((len(across), 3))
            face[:, axis] = sign
            face[:, (axis + 1) % 3] = across
            face[:, (axis + 2) % 3] = down
            part = grid_triangles(cells, cells, len(positions) * len(across))
            positions.append(face)
            triangles.append(part if sign > 0 else part[:, ::-1])
    shape = np.concatenate(positions)
    shape = (shape + shape / np.linalg.norm(shape, axis=1, keepdims=True)) * 0.55
    for _ in range(7):
        normal = random.normal(size=3)
        normal /= np.linalg.norm(normal)
        shape = shape - np.outer(np.maximum(shape @ normal - random.uniform(0.55, 0.85), 0), normal)
    waves = random.normal(size=(3, 3)) * 3
    shape = shape * (1 + 0.05 * np.sin(shape @ waves[0]) + 0.04 * np.sin(shape @ waves[1] * 2))[:, None]
    turn = np.linalg.qr(random.normal(size=(3, 3)))[0]
    if np.linalg.det(turn) < 0:
        turn[:, 0] *= -1
    shape = (shape * size * np.array([1, 0.75, 0.6]) * random.uniform(0.8, 1.2, 3)) @ turn.T
    x, y, z = (shape @ turn[:, axis] for axis in range(3))
    u = np.clip(burnt_out + (x + 0.3 * z) / COAL_M, 0.01, 0.99)
    v = np.clip(random.uniform(0.1, 0.4) + (y + 0.4 * z) / COAL_M, 0.008, 0.492)
    return smooth_part(shape + center, np.stack([u, v], 1), np.concatenate(triangles))


def build_ash_bed():
    cells = 72
    line = np.linspace(-1, 1, cells + 1)
    x, z = np.meshgrid(line, line)
    to_circle = np.maximum(np.abs(x), np.abs(z)) / np.maximum(np.hypot(x, z), 1e-6) * 0.47
    x, z = (x * to_circle).ravel(), (z * to_circle).ravel()
    distance = np.hypot(x, z)
    y = GROUND_Y - 0.004 + 0.045 * np.exp(-((distance / 0.24) ** 2)) - 0.05 * np.clip((distance - 0.38) / 0.09, 0, 1)
    y = y + 0.007 * np.sin(x * 31 + 1) * np.sin(z * 27 + 2) + 0.004 * np.sin(x * 71) * np.sin(z * 63 + 1)
    uvs = np.stack([0.5 + x / ASH_M, 0.75 + z * 0.5 / ASH_M], 1)
    return smooth_part(np.stack([x, y, z], 1), uvs, grid_triangles(cells, cells)[:, ::-1])


def build_coal_pile(random):
    parts = []
    pile_radius = 0.34
    for index in range(230):
        distance = pile_radius * math.sqrt(random.random())
        degrees = random.uniform(0, 360)
        pile = 0.055 * (1 - (distance / 0.36) ** 2)
        center = around(distance, degrees, GROUND_Y + random.uniform(-0.01, 0.014) + pile)
        size = random.uniform(0.012, 0.030) * (1.15 - 0.8 * distance)
        burnt_out = 0.05 + (distance / pile_radius) ** 2 * 0.55 + random.normal(0, 0.13)
        parts.append(build_coal(center, size, 1000 + index, min(0.8, max(0.08, burnt_out))))
    for index in range(60):
        distance = random.uniform(pile_radius, 0.50)
        degrees = random.uniform(0, 360)
        center = around(distance, degrees, GROUND_Y + random.uniform(-0.004, 0.006))
        parts.append(build_coal(center, random.uniform(0.006, 0.015), 3000 + index, random.uniform(0.6, 0.95)))
    return join([*parts, build_ash_bed()])


def bake_surface(part, side):
    """Where each texel lies on the model and which way it faces, in side x side texels; `hit` marks the used ones."""
    triangles = part.triangles
    corners = part.uvs[triangles]
    longest = np.linalg.norm(corners - np.roll(corners, 1, 1), axis=2).max(1) * side
    position = np.zeros((side, side, 3), np.float32)
    normal = np.zeros((side, side, 3), np.float32)
    hit = np.zeros((side, side), bool)
    most = int(min(longest.max() * 1.6 + 2, 60))
    for shortest, end, samples in ((0, 4, 6), (4, 12, 18), (12, math.inf, most)):
        chosen = triangles[(longest >= shortest) & (longest < end)]
        for a in range(samples + 1):
            for b in range(samples + 1 - a):
                weights = np.array([a, b, samples - a - b], np.float32)[:, None] / samples
                texel = (part.uvs[chosen] * weights).sum(1) * side
                x, y = texel[:, 0].astype(int) % side, texel[:, 1].astype(int) % side
                position[y, x] = (part.positions[chosen] * weights).sum(1)
                normal[y, x] = (part.normals[chosen] * weights).sum(1)
                hit[y, x] = True
    return position, normal, hit


def write_fire_pit_textures(fire_pit):
    """The scan is of an unused ring: blacken what faces the fire."""
    textures = DOWNLOADS / FIRE_PIT.asset / "textures"
    color = read_image(textures / "stone_fire_pit_diff_2k.jpg") ** 2.2
    position, normal, hit = bake_surface(fire_pit, 512)
    distance = np.hypot(position[..., 0], position[..., 2])
    toward_fire = -(position[..., 0] * normal[..., 0] + position[..., 2] * normal[..., 2]) / np.maximum(distance, 1e-3)
    soot = smoothstep(0.66, 0.42, distance) * 0.95
    soot = soot + smoothstep(-0.15, 0.6, toward_fire) * smoothstep(1.05, 0.55, distance)
    soot = gaussian_filter(np.clip(soot * hit, 0, 1), 1.5).astype(np.float32)
    side = color.shape[0]
    soot = np.asarray(Image.fromarray(soot).resize((side, side), Image.BICUBIC))
    soot = np.clip(soot * (0.5 + fractal_noise(side, side, (24, 24), 5, 500)), 0, 1)[..., None]
    luminance = color.mean(-1, keepdims=True)
    write_image("pit_base", to_srgb(color * (1 - soot * 0.86) + luminance * 0.05 * soot), 88)
    write_image("pit_normal", read_image(textures / "stone_fire_pit_nor_gl_2k.jpg"), 86)
    write_image("pit_orm", read_image(textures / "stone_fire_pit_arm_2k.jpg"), 86)


def write_model(fire_pit, wood, coal):
    writer = GltfWriter(pathlib.Path(__file__).name)
    for name, part, textures, glow in (
        ("fire_pit", fire_pit, "pit", None),
        ("wood", wood, "wood", WOOD_GLOW_NITS),
        ("coal", coal, "coal", COAL_GLOW_NITS),
    ):
        maps = [f"textures/{textures}_{suffix}.jpg" for suffix in ("base", "normal", "orm")]
        emissive = f"textures/{textures}_emissive.jpg" if glow else None
        part.material = writer.add_material(name, *maps, emissive=emissive, emissive_nits=glow)
        writer.add_mesh(name, part)
    writer.write(OUTPUT / "campfire.gltf")


def main():
    download_all([FIRE_PIT, BARK], DOWNLOADS)
    (OUTPUT / "textures").mkdir(parents=True, exist_ok=True)
    [(_, fire_pit)] = read_parts(DOWNLOADS / FIRE_PIT.asset / "stone_fire_pit_2k.gltf")
    write_fire_pit_textures(fire_pit)
    wood_height = write_wood_textures()
    write_coal_textures()
    random = np.random.default_rng(7)
    wood = build_wood(random, wood_height)
    write_model(fire_pit, wood, build_coal_pile(random))


if __name__ == "__main__":
    refuse_arguments(__doc__)
    main()
