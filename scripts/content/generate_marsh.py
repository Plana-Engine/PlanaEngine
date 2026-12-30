#!/usr/bin/env python3
"""Generates the marsh of samples/showcase: its terrain, the ground materials on it, the reeds and the dry grass.

    python scripts/content/generate_marsh.py  # needs Pillow and numpy

The scans come from Poly Haven, which publishes under CC0 1.0. The same input always writes the same files.
"""

import argparse
import math
import os
import pathlib
import sys
from dataclasses import dataclass

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "check"))
from cc0_assets import POLY_HAVEN_FILES, ROOT, download_all  # noqa: E402
from downloads_directory import downloads_directory  # noqa: E402
from format_json import write_canonical  # noqa: E402
from gltf_mesh import GltfWriter, Part, join  # noqa: E402

DOWNLOADS = downloads_directory() / "marsh"
CONTENT = ROOT / "samples/showcase/content"
MODELS = CONTENT / "models/marsh_showcase"
TERRAIN = CONTENT / "terrains/marsh"

SAMPLES = 513
CELL_M = 0.25
LOWEST_M, HIGHEST_M = -2.0, 14.0
JPEG_QUALITY = 88


@dataclass(frozen=True)
class GroundScan:
    asset: str
    sha256: tuple[str, str, str, str]
    relief: float = 1.0

    def downloads(self):
        base = f"{POLY_HAVEN_FILES}/Textures/jpg/1k/{self.asset}"
        names = [f"{self.asset}_{suffix}_1k.jpg" for suffix in ("diff", "nor_gl", "arm", "disp")]
        return [(name, f"{base}/{name}", sha256) for name, sha256 in zip(names, self.sha256, strict=True)]


@dataclass(frozen=True)
class ScannedModel:
    asset: str
    sha256: tuple[str, str, str, str, str]

    def files(self):
        textures = [f"textures/{self.asset}_{suffix}_1k.jpg" for suffix in ("diff", "nor_gl", "arm")]
        return [f"{self.asset}_1k.gltf", f"{self.asset}.bin", *textures]

    def downloads(self):
        base = f"{POLY_HAVEN_FILES}/Models"
        urls = [f"{base}/gltf/1k/{self.asset}/{self.asset}_1k.gltf", f"{base}/gltf/8k/{self.asset}/{self.asset}.bin"]
        urls += [f"{base}/jpg/1k/{self.asset}/{name.split('/')[1]}" for name in self.files()[2:]]
        return [(name, url, sha256) for name, url, sha256 in zip(self.files(), urls, self.sha256, strict=True)]


# In the order of the terrain's layers.
GROUNDS = (
    GroundScan(
        "withered_grass",
        (
            "8bebfb639ef74f651bc445526c46c845beee52a86d831848b82eb2bbbf2d98ee",
            "5afc122862b4c91fa5fc4d4290e1b61d5abfdfa36a2ae05b754b5a8e32e9a110",
            "94107e39002fd6de0c9993107b50e5a4379db15144a90009e3d4da2d11ab94d3",
            "a49673e103a735d0ffecae1cd63d2bb7aba76316bab6dc50b12051537271cbee",
        ),
    ),
    GroundScan(
        "brown_mud",
        (
            "df3f135c899f10a3b018738343b222cbc67d13e7c76c5d8da834a3d34c984417",
            "ac517ca39eb507ae0f27e2b3db431c60888f9b5c3c52bec49d2c0775da0920cb",
            "40a5ac438f23ea454ff45f3f62f0fe4ac5b89c42fd070d10e7d41c51252caf88",
            "3f39beb6caf6e5547902d01703e57f1da207bb2f3f7b423efc0cae755fcf5b4d",
        ),
        relief=0.35,  # Wet, the full relief of the scan mirrors the sky like waves.
    ),
    GroundScan(
        "brown_mud_leaves_01",
        (
            "c598c555f13cd5328409fd5e2a45496a26e319e52299e3959042f1449c2f1b06",
            "8dd5166ddcc293cefd331d491ce6b9162bc9202ddd999ac1e4141697560d38e0",
            "136cbc6870e1d4d818f739af077b0c0700536b7eb4663c3b68bdb112d1940c82",
            "8b0974a73980650d4c365734b823ecb37853511c7f0a7a39e10f4809bdcca888",
        ),
    ),
)
SCANNED_MODELS = (
    ScannedModel(
        "dead_tree_trunk_02",
        (
            "b486ab1f0c7f4972e0eec97b19de53b26a34d09f07da5f9c2a70f8621f9e574c",
            "2b1b7ca07d98396ddc1987e367dcff9734df16b62e997c14837512d134687ded",
            "fac23e81ab5639dcde93db605e5dd94c65e0aa2b1fb4a303f37de9afbb9af5b4",
            "9b26c29b89afced0ddb91dbe6f917e59038bed5ba6076dfceb8d1b4b00ca04f7",
            "ea15561ce36572ebd0db3c997f70d68a76d4bcbfef7efb4f91c8fd3b5f766e62",
        ),
    ),
    ScannedModel(
        "tree_stump_01",
        (
            "9c66ba87d693f35eb404acaa96e0eeff831c295b61a0a903795584cbcc3527c9",
            "b4d9ca70b3c908c4a638fbd6a23ed96c84055bbbf14cf44b89e31ad59fa21e0a",
            "781ebe420ac4d84f2e44b9e9937a596e3d5d90711d978a1392f8bf3771b5bf31",
            "425117514b0386bb6df41cb64a61a624d2596472e05777483d4021b3285e3ceb",
            "d845cd6ab45288c546267d059ebe1f8a737e174330fe9375e5f99e753f2f95d8",
        ),
    ),
)


def smoothstep(low, high, value):
    share = np.clip((value - low) / (high - low), 0.0, 1.0)
    return share * share * (3.0 - 2.0 * share)


def value_noise(x, z, cell_m, seed):
    """Smooth noise from -1 to 1."""
    grid = np.random.default_rng(seed).uniform(-1.0, 1.0, (256, 256))
    x, z = x / cell_m + 100.0, z / cell_m + 100.0
    column, row = np.floor(x).astype(int), np.floor(z).astype(int)
    u, v = x - column, z - row
    u, v = u * u * (3.0 - 2.0 * u), v * v * (3.0 - 2.0 * v)
    at = lambda down, right: grid[(row + down) % 256, (column + right) % 256]  # noqa: E731
    return (at(0, 0) * (1 - u) + at(0, 1) * u) * (1 - v) + (at(1, 0) * (1 - u) + at(1, 1) * u) * v


def make_ground():
    """The heights in meters and the share of each layer. +X is east, +Z south."""
    side = (np.arange(SAMPLES) - (SAMPLES - 1) / 2) * CELL_M
    x, z = np.meshgrid(side, side)
    broad = value_noise(x, z, 17.0, 1)
    rough = value_noise(x, z, 3.1, 2)
    fine = value_noise(x, z, 0.8, 3)

    # A ditch winds through the marsh from west to east, and a path comes down to it from the south.
    ditch_z = -3.0 + 2.6 * np.sin(x * 0.11 + 0.6) + 1.1 * np.sin(x * 0.27)
    from_ditch = np.abs(z - ditch_z) + 0.9 * rough
    ditch = 1.0 - smoothstep(1.2, 5.2, from_ditch)
    path_x = 1.6 * np.sin(z * 0.17) + 0.5 * np.sin(z * 0.41)
    from_path = np.abs(x - path_x) + 0.35 * rough + 0.2 * fine
    path = (1.0 - smoothstep(0.5, 1.5, from_path)) * smoothstep(-6.0, -2.0, z)
    reeds = smoothstep(1.4, 3.4, ditch_z - z + 1.2 * rough) * (1.0 - smoothstep(16.0, 21.0, ditch_z - z + 2.0 * broad))

    rim = smoothstep(34.0, 64.0, np.hypot(x, z) + 4.0 * broad)
    height = 0.45 * broad + 0.10 * rough + 0.035 * fine
    height += (
        0.9 * smoothstep(5.0, 24.0, z - ditch_z)
        - (0.75 * ditch + 0.07 * path) * (1.0 - rim)
        + rim * (5.0 + 3.0 * broad)
    )
    # Tussocks stand out of the wet ground among the reeds.
    height += 0.08 * reeds * np.maximum(value_noise(x, z, 0.9, 4), 0.0)

    mud = np.clip(np.maximum(ditch * 1.35 - 0.12, path * 1.1) + 0.12 * fine, 0.0, 1.0)
    mud *= 1.0 - smoothstep(0.0, 0.35, rim + 0.1 * rough)  # The hills around are dry.
    litter = np.clip(reeds * 1.2 + 0.2 * rough * reeds, 0.0, 1.0) * (1.0 - mud)
    shares = np.stack([1.0 - mud - litter, mud, litter, np.zeros_like(mud)], axis=-1)
    return height, np.clip(shares, 0.0, 1.0)


def write_terrain():
    TERRAIN.parent.mkdir(parents=True, exist_ok=True)
    height, shares = make_ground()
    levels = np.round((height - LOWEST_M) / (HIGHEST_M - LOWEST_M) * 65535.0)
    if levels.min() < 0 or levels.max() > 65535:
        sys.exit(f"the ground reaches from {height.min():.2f} to {height.max():.2f} m, beyond the range of the image")
    Image.fromarray(levels.astype(np.uint16)).save(f"{TERRAIN}.terrain.heights.png")
    Image.fromarray(np.round(shares * 255.0).astype(np.uint8), "RGBA").save(f"{TERRAIN}.terrain.layers.png")
    ground = "game://models/marsh_showcase/ground/ground.gltf"
    layers = [
        {"material_asset_path": f"{ground}/mat_0"},
        {"material_asset_path": f"{ground}/mat_1", "mud_depth_m": 0.075},
        {"material_asset_path": f"{ground}/mat_2", "tile_size_m": 1.3},
    ]
    description = {"cell_size_m": CELL_M, "lowest_m": LOWEST_M, "highest_m": HIGHEST_M, "layers": layers}
    write_canonical(pathlib.Path(f"{TERRAIN}.terrain.json"), description)


def write_grounds():
    """One triangle per ground carries its material: the terrain uses only the materials."""
    directory = MODELS / "ground"
    directory.mkdir(parents=True, exist_ok=True)
    gltf = GltfWriter("generate_marsh.py")
    corners = np.array([[0, 0, 0], [0, 0, 1], [1, 0, 0]], float)
    for scan in GROUNDS:
        color, normal, orm, relief = (Image.open(DOWNLOADS / name) for name, _, _ in scan.downloads())
        # The terrain mixes its layers by the height in the alpha.
        heights = np.asarray(relief.convert("L"), float)
        low, high = np.percentile(heights, (1, 99))
        heights = np.clip((heights - low) / (high - low), 0.0, 1.0)
        color = color.convert("RGB")
        color.putalpha(Image.fromarray(np.round(heights * 255).astype(np.uint8)))
        color.save(directory / f"{scan.asset}_color.png")
        normal.convert("RGB").save(directory / f"{scan.asset}_normal.jpg", quality=JPEG_QUALITY)
        orm.convert("RGB").save(directory / f"{scan.asset}_orm.jpg", quality=JPEG_QUALITY)
        maps = (f"{scan.asset}_color.png", f"{scan.asset}_normal.jpg", f"{scan.asset}_orm.jpg")
        material = gltf.add_material(scan.asset, *maps, relief=scan.relief)
        up = np.tile([0.0, 1.0, 0.0], (3, 1))
        gltf.add_mesh(scan.asset, Part(corners, up, corners[:, [0, 2]], np.array([[0, 1, 2]]), material))
    gltf.write(directory / "ground.gltf")


def copy_scanned_models():
    for scan in SCANNED_MODELS:
        for name in scan.files():
            target = MODELS / scan.asset / name.replace("_1k.gltf", ".gltf")
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes((DOWNLOADS / name).read_bytes())


# Where things lie in the texture of the plants: left, top, right, bottom, from 0 to 1.
STALK = (0.0, 0.0, 0.06, 1.0)
LEAVES = [(0.07 + 0.09 * leaf, 0.0, 0.155 + 0.09 * leaf, 1.0) for leaf in range(4)]
EARS = [(0.45, 0.0, 0.72, 1.0), (0.73, 0.0, 1.0, 1.0)]
PLANT_TEXELS = 1024


def paint_stalk(random, width, height):
    across = np.linspace(-1, 1, width)[None, :]
    along = np.linspace(0, 1, height)[:, None]
    fibers = random.normal(0, 1, (1, width)) * 0.05 + random.normal(0, 1, (height, width)) * 0.02
    shade = 1.0 - 0.25 * across**2 + fibers
    knots = np.exp(-(((along * 7.0) % 1.0 - 0.5) ** 2) / 0.0006)
    color = np.array([0.66, 0.53, 0.33])[None, None] * shade[..., None]
    color *= (1.0 - 0.45 * knots)[..., None] * (0.82 + 0.18 * np.sin(along * 40.0) ** 2)[..., None]
    return color, np.ones((height, width))


def paint_leaf(random, width, height):
    across = np.linspace(-1, 1, width)[None, :]
    along = np.linspace(1, 0, height)[:, None]  # the tip is at the top
    half_width = np.minimum(1.0, (1.0 - along) * 2.6) ** 0.75 * (0.55 + 0.45 * np.minimum(along * 5.0, 1.0)) * 0.92
    frays = np.cumsum(random.normal(0, 0.012, (height, 1)), axis=0)
    frays -= np.linspace(frays[0, 0], frays[-1, 0], height)[:, None]
    alpha = np.clip((half_width - np.abs(across - 0.3 * frays)) * width * 0.4, 0.0, 1.0)
    veins = np.sin(across * 26.0 + random.uniform(0, 6)) * 0.06 - 0.16 * np.exp(-((across / 0.07) ** 2))
    spots = np.asarray(
        Image.fromarray((random.uniform(0, 255, (height // 24, 4))).astype(np.uint8)).resize((width, height), 3), float
    )
    tone = 0.80 + veins + 0.24 * (spots / 255.0 - 0.5) + random.normal(0, 0.015, (height, width))
    pale, brown = np.array([0.72, 0.60, 0.39]), np.array([0.47, 0.34, 0.19])
    old = np.clip(0.25 + 0.9 * (along - 0.55) + 0.8 * (spots / 255.0 - 0.6), 0.0, 1.0)[..., None]
    return (pale * (1.0 - old) + brown * old) * tone[..., None], alpha


def paint_ear(random, width, height):
    """The plume of a reed: branches with fine hairs that hang to one side."""
    scale = 2
    picture = Image.new("L", (width * scale, height * scale), 0)
    shade = Image.new("L", (width * scale, height * scale), 128)
    draw, draw_shade = ImageDraw.Draw(picture), ImageDraw.Draw(shade)

    def stroke(points, thickness, tone):
        points = [(x * width * scale, y * height * scale) for x, y in points]
        draw.line(points, fill=255, width=thickness)
        draw_shade.line(points, fill=tone, width=thickness)

    middle = lambda y: 0.5 + 0.05 * math.sin(y * 3.0)  # noqa: E731
    stroke([(middle(y), y) for y in np.linspace(0.06, 1.0, 20)], 4, 90)
    for _ in range(180):
        start = random.uniform(0.07, 0.93)
        side = random.choice([-1, 1])
        # Thin at both ends, or the small pictures of the far ears are plain bars.
        fullness = math.sin(math.pi * start)
        length = random.uniform(0.10, 0.28) * fullness**0.6
        reach = random.uniform(0.06, 0.44) * fullness**0.9
        tone = int(random.uniform(70, 235))
        branch = []
        for t in np.linspace(0, 1, 9):
            x = middle(start) + side * reach * t**0.8
            branch.append((x, start - length * (t - 0.75 * t * t)))
        stroke(branch, 2, tone)
        for x, y in branch[2:]:
            for _ in range(4):
                away = random.uniform(-0.05, 0.05), random.uniform(-0.012, 0.03)
                stroke([(x, y), (x + away[0], y + away[1])], 2, int(np.clip(tone + random.uniform(-40, 40), 0, 255)))
    # Hairs thinner than a texel would break into dots up close.
    soft = picture.filter(ImageFilter.GaussianBlur(1.3))
    alpha = np.asarray(soft.resize((width, height), Image.LANCZOS), float) / 255.0
    tone = np.asarray(shade.resize((width, height), Image.LANCZOS), float) / 255.0
    color = np.array([0.52, 0.41, 0.30])[None, None] * (0.3 + 1.25 * tone)[..., None]
    return color, np.clip(alpha * 1.1, 0.0, 1.0)


def write_plant_textures(directory):
    random = np.random.default_rng(7)
    side = PLANT_TEXELS
    color, alpha = np.zeros((side, side, 3)), np.zeros((side, side))
    color[:] = (0.58, 0.47, 0.30)
    painters = [(STALK, paint_stalk)] + [(leaf, paint_leaf) for leaf in LEAVES] + [(ear, paint_ear) for ear in EARS]
    for (left, top, right, bottom), paint in painters:
        columns, rows = slice(int(left * side), int(right * side)), slice(int(top * side), int(bottom * side))
        part_color, part_alpha = paint(random, columns.stop - columns.start, rows.stop - rows.start)
        # What the edge of a leaf fades into has the color of the leaf.
        weight = np.asarray(
            Image.fromarray(np.round(part_alpha * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(3)), float
        )
        mean = (part_color * part_alpha[..., None]).sum((0, 1)) / part_alpha.sum()
        inside = np.clip(weight / 255.0 * 2.0, 0.0, 1.0)[..., None]
        color[rows, columns] = part_color * inside + mean * (1.0 - inside)
        alpha[rows, columns] = part_alpha
    pixels = np.concatenate([np.clip(color, 0, 1), alpha[..., None]], axis=-1)
    Image.fromarray(np.round(pixels * 255).astype(np.uint8), "RGBA").save(directory / "plants_color.png")

    relief = color.mean(-1)
    slope_x, slope_y = np.gradient(relief, axis=1) * 6.0, np.gradient(relief, axis=0) * 2.0
    normal = np.stack([-slope_x, slope_y, np.ones_like(relief)], axis=-1)
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    Image.fromarray(np.round((normal * 0.5 + 0.5) * 255).astype(np.uint8)).save(
        directory / "plants_normal.jpg", quality=JPEG_QUALITY
    )
    Image.new("RGB", (4, 4), (255, 190, 0)).save(directory / "plants_orm.png")


def place_in(box, u, v):
    left, top, right, bottom = box
    return np.stack([left + (right - left) * u, top + (bottom - top) * v], -1)


def ribbon(points, sides, normals, half_widths, box):
    """A band along `points`, with the picture's foot at the first point."""
    rows = len(points)
    positions = np.concatenate([points - sides * half_widths[:, None], points + sides * half_widths[:, None]])
    along = np.linspace(1.0, 0.0, rows)
    uvs = np.concatenate([place_in(box, np.zeros(rows), along), place_in(box, np.ones(rows), along)])
    left, right = np.arange(rows - 1), np.arange(rows - 1) + rows
    triangles = np.concatenate([np.stack([left, right, right + 1], 1), np.stack([left, right + 1, left + 1], 1)])
    return Part(positions, np.concatenate([normals, normals]), uvs, triangles)


def stalk(points, radii):
    """A prism with three sides that ends in a tip."""
    turns = np.array([0.0, 2.0, 4.0]) * math.pi / 3.0
    parts = []
    for side in range(3):
        a, b = turns[side], turns[(side + 1) % 3]
        out_a, out_b = np.array([math.cos(a), 0, math.sin(a)]), np.array([math.cos(b), 0, math.sin(b)])
        rows = len(points)
        positions = np.concatenate([points + out_a * radii[:, None], points + out_b * radii[:, None]])
        normals = np.concatenate([np.tile(out_a, (rows, 1)), np.tile(out_b, (rows, 1))])
        along = np.linspace(1.0, 0.0, rows)
        uvs = np.concatenate([place_in(STALK, np.full(rows, 0.1), along), place_in(STALK, np.full(rows, 0.9), along)])
        low, high = np.arange(rows - 1), np.arange(rows - 1) + rows
        triangles = np.concatenate([np.stack([low, low + 1, high], 1), np.stack([high, low + 1, high + 1], 1)])
        parts.append(Part(positions, normals, uvs, triangles))
    return join(parts)


def curved_leaf(random, start, heading, length, width, rise, droop, box, rows=6):
    """Rises from the stalk and hangs over."""
    along = np.linspace(0.0, 1.0, rows)
    ahead = np.array([math.cos(heading), 0.0, math.sin(heading)])
    pitch = rise - droop * along**1.4
    steps = np.stack([np.cos(pitch), np.sin(pitch)], -1) * (length / (rows - 1))
    offsets = np.concatenate([[[0.0, 0.0]], np.cumsum(steps[:-1], axis=0)])
    points = start + offsets[:, :1] * ahead + offsets[:, 1:] * np.array([0.0, 1.0, 0.0])
    twist = random.uniform(-0.9, 0.9) * along
    aside = np.array([-ahead[2], 0.0, ahead[0]])
    up = np.stack([-np.sin(pitch) * ahead[0], np.cos(pitch), -np.sin(pitch) * ahead[2]], -1)
    sides = aside * np.cos(twist)[:, None] + up * np.sin(twist)[:, None]
    normals = up * np.cos(twist)[:, None] - aside * np.sin(twist)[:, None]
    return ribbon(points, sides, normals, np.full(rows, width / 2), box)


def reed(random, root, height):
    heading = random.uniform(0, math.tau)
    ahead = np.array([math.cos(heading), 0.0, math.sin(heading)])
    lean = random.uniform(0.02, 0.10) * height
    along = np.linspace(0.0, 1.0, 7)
    points = root + np.array([0.0, height, 0.0]) * along[:, None] + ahead * (lean * along**2)[:, None]
    is_broken = random.uniform() < 0.12
    if is_broken:
        # Snapped by the snow: the upper part hangs down.
        points[4:] = points[3] + (points[4:] - points[3]) * [0.2, -0.55, 0.2] + ahead * np.arange(1, 4)[:, None] * 0.16
    bends = slice(None) if is_broken else slice(None, None, 2)
    parts = [stalk(points[bends], np.linspace(0.0042, 0.0016, 7)[bends])]
    first = random.uniform(0, math.tau)
    for leaf in range(int(random.integers(4, 7))):
        share = 0.22 + 0.62 * (leaf + random.uniform(0, 0.8)) / 6.0
        start = points[0] + (points[3 if is_broken else 6] - points[0]) * share + ahead * lean * (share**2 - share)
        length = random.uniform(0.28, 0.52)
        turn = first + leaf * math.pi + random.uniform(-0.5, 0.5)
        box = LEAVES[random.integers(len(LEAVES))]
        droop = random.uniform(1.0, 2.6)
        parts.append(curved_leaf(random, start, turn, length, random.uniform(0.016, 0.028), 1.05, droop, box))
    if not is_broken and random.uniform() < 0.7:
        box = EARS[random.integers(len(EARS))]
        length = random.uniform(0.20, 0.29)
        for turn in (0.0, math.pi / 2):
            aside = np.array([math.cos(heading + turn), 0.0, math.sin(heading + turn)])
            rows = 3
            t = np.linspace(0.0, 1.0, rows)
            hang = ahead * (0.30 * length * t**2)[:, None]
            ear = points[-1] + np.array([0.0, -0.05, 0.0]) + np.array([0.0, length, 0.0]) * t[:, None] + hang
            facing = np.cross(aside, [0.0, 1.0, 0.0])
            normals = np.tile(facing * 0.6 + np.array([0.0, 0.8, 0.0]), (rows, 1))
            parts.append(ribbon(ear, np.tile(aside, (rows, 1)), normals, np.full(rows, 0.03), box))
    return join(parts)


def reed_clump(seed, count, radius_m):
    random = np.random.default_rng(seed)
    parts = []
    for _ in range(count):
        turn, away = random.uniform(0, math.tau), radius_m * math.sqrt(random.uniform())
        root = np.array([math.cos(turn) * away, -0.04, math.sin(turn) * away])
        parts.append(reed(random, root, random.uniform(1.1, 1.75)))
    return join(parts)


def dry_tuft(seed, count):
    random = np.random.default_rng(seed)
    parts = []
    for _ in range(count):
        turn, away = random.uniform(0, math.tau), 0.05 * math.sqrt(random.uniform())
        root = np.array([math.cos(turn) * away, -0.02, math.sin(turn) * away])
        length, droop = random.uniform(0.14, 0.38), random.uniform(0.7, 2.3)
        box = LEAVES[random.integers(len(LEAVES))]
        heading = turn + random.uniform(-0.7, 0.7)
        rise = random.uniform(1.05, 1.5)
        parts.append(curved_leaf(random, root, heading, length, random.uniform(0.005, 0.009), rise, droop, box, rows=5))
    return join(parts)


def write_plants():
    directory = MODELS / "plants"
    directory.mkdir(parents=True, exist_ok=True)
    write_plant_textures(directory)
    maps = ("plants_color.png", "plants_normal.jpg", "plants_orm.png")
    for name, parts in {
        "reeds": [("reeds_a", reed_clump(11, 5, 0.13)), ("reeds_b", reed_clump(12, 4, 0.12))],
        "dry_grass": [("tuft_a", dry_tuft(21, 22)), ("tuft_b", dry_tuft(22, 16))],
    }.items():
        gltf = GltfWriter("generate_marsh.py")
        gltf.add_material(name, *maps, alpha_cutoff=0.4)
        for mesh, part in parts:
            gltf.add_mesh(mesh, part)
            print(f"{mesh}: {len(part.triangles)} triangles")
        gltf.write(directory / f"{name}.gltf")
    soft = {"match": "*", "translucency": 0.45}
    write_canonical(
        directory / "reeds.gltf.cook.json", {"materials": [soft | {"wind_bend": 0.06, "wind_flutter_m": 0.012}]}
    )
    write_canonical(
        directory / "dry_grass.gltf.cook.json", {"materials": [soft | {"wind_bend": 0.7, "wind_flutter_m": 0.006}]}
    )


def main():
    argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter).parse_args()
    sources = [*GROUNDS, *SCANNED_MODELS]
    download_all(sources, DOWNLOADS)
    write_terrain()
    write_grounds()
    copy_scanned_models()
    write_plants()


if __name__ == "__main__":
    main()
