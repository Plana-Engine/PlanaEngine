#!/usr/bin/env python3
"""Builds the cloud towers that stand near the horizon of a sky with SkyAtmosphere (self-made, no outside source).
Writes content/skies/cloud_towers.png, a strip that wraps around the camera and starts at the horizon:

- red and green: which way the surface faces, to the right and up (0.5 = toward the viewer),
- blue: how open a place is to the sky, dark in the folds and at the feet,
- alpha: how much of the light behind it the cloud stops.

Every tower is a heap of round puffs, and each puff carries smaller ones on its surface, as in a cauliflower. The sun
and the sky light it in SkyClouds.slang, so one picture serves every time of day. The colors are stored as sRGB, as in
every color texture.

Run from the repository root (about a minute):
    pip install numpy
    python scripts/content/generate_cloud_towers.py
--scale 0.25 writes a quick draft; --output writes somewhere else.
"""

import argparse
import os

import numpy as np

from png_writer import write_png

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUTPUT_PATH = os.path.join(REPO_ROOT, "content", "skies", "cloud_towers.png")

# CloudTowersWidth and CloudTowersHeight in engine/render/shaders/GpuTypes.slang.
WIDTH = 4096
HEIGHT = 512
SEED = 20261226

# (center of the foot, half width, height), in heights of the strip. The strip is 8 heights wide.
TOWERS = (
    (0.75, 0.62, 0.80),
    (1.85, 0.40, 0.36),
    (2.90, 0.55, 0.55),
    (4.35, 0.80, 0.93),
    (5.55, 0.38, 0.30),
    (6.55, 0.50, 0.62),
    (7.45, 0.36, 0.26),
)
LOW_BANK_CLOUDS = 26
CHILDREN = (9, 8, 6)
CHILD_SHRINK = (0.50, 0.46, 0.44)
# How deep a puff has to be, in heights of the strip, to stop about two thirds of the light.
SOFT_DEPTH = 0.012


def add_puffs(rng, puffs, center, radius, generation):
    """A puff and the smaller ones on the side of it that faces the viewer and the sky."""
    puffs.append((*center, radius))
    if generation == len(CHILDREN):
        return
    for _ in range(CHILDREN[generation]):
        around = rng.uniform(-0.25 * np.pi, 1.25 * np.pi)
        toward_viewer = rng.uniform(-0.2, 0.9)
        flat = np.sqrt(1.0 - toward_viewer**2)
        offset = np.array([np.cos(around) * flat, np.sin(around) * flat, toward_viewer]) * radius * 0.85
        size = radius * CHILD_SHRINK[generation] * rng.uniform(0.7, 1.25)
        add_puffs(rng, puffs, center + offset, size, generation + 1)


def pile_tower(rng, foot, half_width, height):
    """Broad at the foot, with a few heads of different heights that lean together."""
    puffs = []
    lean = rng.uniform(-0.12, 0.12)
    heads = [(0.0, 1.0)]
    for side in (-1.0, 1.0):
        heads.append((side * rng.uniform(0.3, 0.55), rng.uniform(0.4, 0.75)))
    for side, share in heads:
        top = height * share
        up = 0.0
        while up < top:
            grown = up / height
            radius = half_width * (0.42 - 0.20 * grown) * rng.uniform(0.8, 1.15) * (1.0 if side == 0.0 else 0.8)
            radius = min(radius, max(top - up, 0.25 * radius))
            x = foot + half_width * side * (1.0 - 0.4 * grown) + lean * up + rng.uniform(-0.12, 0.12) * half_width
            add_puffs(rng, puffs, np.array([x, up, rng.uniform(-0.1, 0.1) * half_width]), radius, 0)
            up += radius * 0.75
    return puffs


def pile_bank(rng, strip_width):
    """Small flat clouds between the towers."""
    puffs = []
    for _ in range(LOW_BANK_CLOUDS):
        foot = rng.uniform(0.0, strip_width)
        length = rng.uniform(0.10, 0.34)
        base = rng.uniform(0.02, 0.16)
        for _ in range(4):
            x = foot + rng.uniform(-1.0, 1.0) * length
            add_puffs(rng, puffs, np.array([x, base, -0.5]), rng.uniform(0.02, 0.05), 1)
    return puffs


def draw_puffs(puffs, width, height):
    """The nearest surface, the way it faces, and how much cloud lies along each line of sight."""
    front = np.full((height, width), -1e9, np.float32)
    facing = np.zeros((height, width, 2), np.float32)
    depth = np.zeros((height, width), np.float32)
    for x, y, z, radius in puffs:
        reach = radius * height
        low, high = max(int(np.floor(y * height - reach)), 0), min(int(np.ceil(y * height + reach)) + 1, height)
        left, right = int(np.floor(x * height - reach)), int(np.ceil(x * height + reach)) + 1
        if low >= high:
            continue
        rows = np.arange(low, high)
        columns = np.arange(left, right)
        across = ((columns + 0.5) / height - x)[None, :] / radius
        up = ((rows + 0.5) / height - y)[:, None] / radius
        inside = 1.0 - across**2 - up**2
        hit = inside > 0.0
        half = np.sqrt(np.maximum(inside, 0.0)) * radius
        place = np.ix_(rows, columns % width)
        depth[place] += np.where(hit, 2.0 * half, 0.0)
        surface = np.where(hit, z + half, -1e9)
        nearer = surface > front[place]
        front[place] = np.where(nearer, surface, front[place])
        old = facing[place]
        new = np.stack(np.broadcast_arrays(across, up), axis=-1)
        facing[place] = np.where(nearer[..., None], new, old)
    return front, facing, depth


def blur(image, radius):
    """Three box blurs, which come close to a Gaussian. The strip wraps sideways."""
    radius = max(int(round(radius)), 1)
    size = 2 * radius + 1
    for _ in range(3):
        wide = np.concatenate([image[:, -radius - 1 :], image, image[:, :radius]], axis=1)
        total = np.cumsum(wide, axis=1, dtype=np.float64)
        image = (total[:, size:] - total[:, :-size]) / size
        tall = np.concatenate([np.repeat(image[:1], radius + 1, 0), image, np.repeat(image[-1:], radius, 0)])
        total = np.cumsum(tall, axis=0, dtype=np.float64)
        image = (total[size:] - total[:-size]) / size
    return image.astype(np.float32)


def openness(front, covered, height):
    """Lower where the cloud around a place stands nearer to the viewer: folds are dark, heads are bright."""
    floor = float(front[covered].min())
    surface = np.where(covered, front, floor)
    weight = covered.astype(np.float32)
    fold = np.zeros_like(surface)
    for share, reach in ((0.45, 0.012), (0.35, 0.035), (0.20, 0.09)):
        around = blur(surface * weight, reach * height) / np.maximum(blur(weight, reach * height), 1e-3)
        fold += share * np.clip((around - surface) / (reach * 1.6), -1.0, 1.0)
    return np.clip(0.72 - 0.55 * fold, 0.0, 1.0)


def to_srgb(linear):
    linear = np.clip(linear, 0.0, 1.0)
    return np.where(linear <= 0.0031308, 12.92 * linear, 1.055 * linear ** (1.0 / 2.4) - 0.055)


def build_strip(width, height):
    rng = np.random.default_rng(SEED)
    puffs = pile_bank(rng, width / height)
    for foot, half_width, tower_height in TOWERS:
        puffs += pile_tower(rng, foot, half_width, tower_height)
    front, facing, depth = draw_puffs(puffs, width, height)
    covered = depth > 0.0
    up = ((np.arange(height) + 0.5) / height)[:, None]
    open_sky = openness(front, covered, height) * (0.55 + 0.45 * np.clip(up / 0.35, 0.0, 1.0))
    # A little blur takes the hard line between two puffs away; the color must not bleed in from outside the cloud.
    weight = covered.astype(np.float32)
    soft = np.maximum(blur(weight, 0.0025 * height), 1e-3)
    facing = np.stack([blur(facing[..., axis] * weight, 0.0025 * height) / soft for axis in range(2)], axis=-1)
    open_sky = blur(open_sky * weight, 0.0025 * height) / soft
    opacity = 1.0 - np.exp(-depth / SOFT_DEPTH)
    # The top row stays empty: from there on up the sky has no towers.
    opacity *= np.clip((1.0 - up) / 0.03 - 0.1, 0.0, 1.0)
    colors = to_srgb(np.dstack([facing * 0.5 + 0.5, open_sky]))
    strip = np.dstack([colors, opacity])[::-1]
    return (np.clip(strip, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--scale", type=float, default=1.0)
    parser.add_argument("--output", default=OUTPUT_PATH)
    options = parser.parse_args()
    width, height = round(WIDTH * options.scale), round(HEIGHT * options.scale)
    os.makedirs(os.path.dirname(os.path.abspath(options.output)), exist_ok=True)
    write_png(options.output, width, height, build_strip(width, height).tobytes())
    print(f"Wrote {options.output} ({width} x {height})")


if __name__ == "__main__":
    main()
