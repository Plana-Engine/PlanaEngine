#!/usr/bin/env python3
"""Builds the cloud towers that stand near the horizon of a sky with SkyAtmosphere (self-made, no outside source).
Writes engine/content/skies/cloud_towers.png, a strip that wraps around the camera and starts at the horizon:

- red and green: which way the surface faces, to the right and up (0.5 = toward the viewer),
- blue: how open a place is to the sky, dark in the folds and at the feet,
- alpha: how much of the light behind it the cloud stops.

Every tower is a heap of round puffs, and each puff carries smaller ones on its surface, as in a cauliflower. Noise
bends the heap and frays its rim, and the facing mixes the small puffs with the large masses they sit on. The sun and
the sky light it in SkyClouds.slang, so one picture serves every time of day. The values are stored as sRGB, as in every
color texture.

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
OUTPUT_PATH = os.path.join(REPO_ROOT, "engine", "content", "skies", "cloud_towers.png")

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
# Lengths below are in heights of the strip. SOFT_DEPTH of cloud stops about two thirds of the light.
SOFT_DEPTH = 0.022
FRAYED_DEPTH = 0.075
BENDS = ((0.030, 3.0), (0.009, 14.0))
# (share, blur) of the surfaces whose facings are added up, from single puffs to whole sides of a tower.
FACING_MIX = ((0.20, 0.0025), (0.35, 0.011), (0.45, 0.045))


def add_puffs(random, puffs, center, radius, generation):
    """A puff and the smaller ones on the side of it that faces the viewer and the sky."""
    puffs.append((*center, radius))
    if generation == len(CHILDREN):
        return
    for _ in range(CHILDREN[generation]):
        around = random.uniform(-0.25 * np.pi, 1.25 * np.pi)
        toward_viewer = random.uniform(-0.2, 0.9)
        flat = np.sqrt(1.0 - toward_viewer**2)
        offset = np.array([np.cos(around) * flat, np.sin(around) * flat, toward_viewer]) * radius * 0.85
        size = radius * CHILD_SHRINK[generation] * random.uniform(0.7, 1.25)
        add_puffs(random, puffs, center + offset, size, generation + 1)


def pile_tower(random, foot, half_width, height):
    """Broad at the foot, with a few heads of different heights that lean together."""
    puffs = []
    lean = random.uniform(-0.12, 0.12)
    heads = [(0.0, 1.0)]
    for side in (-1.0, 1.0):
        heads.append((side * random.uniform(0.3, 0.55), random.uniform(0.4, 0.75)))
    for side, share in heads:
        top = height * share
        up = 0.0
        while up < top:
            grown = up / height
            radius = half_width * (0.42 - 0.20 * grown) * random.uniform(0.8, 1.15) * (1.0 if side == 0.0 else 0.8)
            radius = min(radius, max(top - up, 0.25 * radius))
            x = foot + half_width * side * (1.0 - 0.4 * grown) + lean * up + random.uniform(-0.12, 0.12) * half_width
            add_puffs(random, puffs, np.array([x, up, random.uniform(-0.1, 0.1) * half_width]), radius, 0)
            up += radius * 0.75
    return puffs


def pile_bank(random, strip_width):
    """Small flat clouds between the towers."""
    puffs = []
    for _ in range(LOW_BANK_CLOUDS):
        foot = random.uniform(0.0, strip_width)
        length = random.uniform(0.10, 0.34)
        base = random.uniform(0.02, 0.16)
        for _ in range(4):
            x = foot + random.uniform(-1.0, 1.0) * length
            add_puffs(random, puffs, np.array([x, base, -0.5]), random.uniform(0.02, 0.05), 1)
    return puffs


def draw_puffs(puffs, width, height):
    """The nearest surface, and how much cloud lies along each line of sight."""
    front = np.full((height, width), -1e9, np.float32)
    depth = np.zeros((height, width), np.float32)
    for x, y, z, radius in puffs:
        reach = radius * height
        low, high = max(int(np.floor(y * height - reach)), 0), min(int(np.ceil(y * height + reach)) + 1, height)
        if low >= high:
            continue
        rows = np.arange(low, high)
        columns = np.arange(int(np.floor(x * height - reach)), int(np.ceil(x * height + reach)) + 1)
        across = ((columns + 0.5) / height - x)[None, :] / radius
        up = ((rows + 0.5) / height - y)[:, None] / radius
        inside = 1.0 - across**2 - up**2
        half = np.sqrt(np.maximum(inside, 0.0)) * radius
        place = np.ix_(rows, columns % width)
        depth[place] += 2.0 * half
        front[place] = np.maximum(front[place], np.where(inside > 0.0, z + half, -1e9))
    return front, depth


def make_noise(random, width, height, waves, roughness=1.6):
    """Noise around 0 with a spread of about 1 that wraps sideways. waves: how many large bumps fit the height."""
    across = np.fft.rfftfreq(width) * height
    up = np.fft.fftfreq(2 * height)[:, None] * height
    waves_here = np.sqrt(across**2 + up**2)
    spectrum = np.where(waves_here >= waves, np.maximum(waves_here, 1e-6) ** -(1.0 + roughness * 0.5), 0.0)
    phases = np.exp(2j * np.pi * random.random(spectrum.shape))
    field = np.fft.irfft2(spectrum * phases, s=(2 * height, width))[:height]
    return (field / field.std()).astype(np.float32)


def sample(image, rows, columns):
    """The image between its pixels. It wraps sideways and repeats its last rows."""
    height, width = image.shape
    rows = np.clip(rows, 0.0, height - 1.001)
    row, column = np.floor(rows).astype(np.int64), np.floor(columns).astype(np.int64)
    down, right = rows - row, columns - column
    left, beside = column % width, (column + 1) % width
    above = image[row, left] * (1.0 - right) + image[row, beside] * right
    below = image[row + 1, left] * (1.0 - right) + image[row + 1, beside] * right
    return (above * (1.0 - down) + below * down).astype(np.float32)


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


def smooth_inside(image, weight, radius):
    """A blur that takes nothing from outside the cloud."""
    return blur(image * weight, radius) / np.maximum(blur(weight, radius), 1e-3)


def surface_facing(surface, weight, height):
    """The facing of the surface to the right and up, summed over FACING_MIX."""
    facing = np.zeros((*surface.shape, 2), np.float32)
    for share, reach in FACING_MIX:
        smooth = smooth_inside(surface, weight, reach * height)
        right = (np.roll(smooth, -1, 1) - np.roll(smooth, 1, 1)) * 0.5 * height
        up = np.gradient(smooth, axis=0) * height
        # The surface curves away at the rim, where no neighbor inside the cloud tells it to.
        rim = blur(weight, reach * height)
        right += (np.roll(rim, -1, 1) - np.roll(rim, 1, 1)) * 0.5 * height * reach * 2.0
        up += np.gradient(rim, axis=0) * height * reach * 2.0
        length = np.sqrt(right**2 + up**2 + 1.0)
        facing += share * np.stack([-right / length, -up / length], axis=-1)
    return np.clip(facing * 1.25, -0.98, 0.98)


def openness(surface, weight, height):
    """Lower where the cloud around a place stands nearer to the viewer: folds are dark, heads are bright."""
    fold = np.zeros_like(surface)
    for share, reach in ((0.25, 0.010), (0.35, 0.035), (0.40, 0.10)):
        around = smooth_inside(surface, weight, reach * height)
        fold += share * np.clip((around - surface) / (reach * 1.2), -1.0, 1.0)
    return np.clip(0.70 - 0.65 * fold, 0.0, 1.0)


def to_srgb(linear):
    linear = np.clip(linear, 0.0, 1.0)
    return np.where(linear <= 0.0031308, 12.92 * linear, 1.055 * linear ** (1.0 / 2.4) - 0.055)


def build_strip(width, height):
    random = np.random.default_rng(SEED)
    puffs = pile_bank(random, width / height)
    for foot, half_width, tower_height in TOWERS:
        puffs += pile_tower(random, foot, half_width, tower_height)
    front, depth = draw_puffs(puffs, width, height)
    weight = (depth > 0.0).astype(np.float32)
    surface = np.where(depth > 0.0, front, float(front[depth > 0.0].min()))
    rows, columns = np.meshgrid(np.arange(height), np.arange(width), indexing="ij")
    bent_rows, bent_columns = rows.astype(np.float64), columns.astype(np.float64)
    for strength, waves in BENDS:
        bent_rows += make_noise(random, width, height, waves) * strength * 0.5 * height
        bent_columns += make_noise(random, width, height, waves) * strength * 0.5 * height
    surface, depth, weight = (sample(image, bent_rows, bent_columns) for image in (surface, depth, weight))
    up = ((np.arange(height) + 0.5) / height)[:, None]
    fray = 0.5 + 0.35 * make_noise(random, width, height, 9.0, 1.2)
    depth = np.maximum(blur(depth, 0.0015 * height) - FRAYED_DEPTH * np.clip(fray, 0.0, 1.5), 0.0)
    opacity = 1.0 - np.exp(-depth / SOFT_DEPTH)
    surface += 0.004 * make_noise(random, width, height, 12.0)
    facing = surface_facing(surface, weight, height)
    open_sky = openness(surface, weight, height) * (0.55 + 0.45 * np.clip(up / 0.35, 0.0, 1.0))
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
