#!/usr/bin/env python3
"""Generates the engine's sample decal textures into content/decals/ (self-made, CC0-equivalent).

The build cooks every PNG there to the texture key engine://decals/<name> (tools/cooker/CMakeLists.txt), which a
Decal names in its base_color_texture_path. The image's alpha is the decal's coverage and its top points toward the
decal's local +Y.

- painted_arrow.png: a white road-marking arrow with slightly worn paint.
- grime_stain.png: a dark, irregular grime patch whose edge breaks up into specks.
- splatter.png (512x512): a blood splash: a pool of merged round lobes, thick and dark in the middle with a darker
  dried rim, drops thrown out along a few rays, stretched and tailed the way they flew, and a mist of fine specks.

Run from the repository root: python scripts/generate_decal_textures.py
The output is deterministic, so running it again rewrites the same files.
"""

import math
import os
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from generate_toon_test_kit import smoothstep, to_byte, write_png  # noqa: E402

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUTPUT_DIRECTORY = os.path.join(REPO_ROOT, "content", "decals")
SIZE = 256
# The splatter's drops are a few texels wide at 256, so it gets more resolution.
SPLATTER_SIZE = 512


def _hash_noise(x, y, seed):
    """Smooth value noise in [0, 1] on a unit lattice."""

    def corner(ix, iy):
        value = math.sin(ix * 127.1 + iy * 311.7 + seed * 74.7) * 43758.5453
        return value - math.floor(value)

    ix, iy = math.floor(x), math.floor(y)
    fx, fy = x - ix, y - iy
    sx, sy = fx * fx * (3.0 - 2.0 * fx), fy * fy * (3.0 - 2.0 * fy)
    top = corner(ix, iy) + (corner(ix + 1, iy) - corner(ix, iy)) * sx
    bottom = corner(ix, iy + 1) + (corner(ix + 1, iy + 1) - corner(ix, iy + 1)) * sx
    return top + (bottom - top) * sy


def _fractal_noise(x, y, seed):
    total, amplitude, frequency = 0.0, 0.5, 1.0
    for octave in range(4):
        total += amplitude * _hash_noise(x * frequency, y * frequency, seed + octave)
        amplitude *= 0.5
        frequency *= 2.0
    return total / 0.9375


def _write_rgba(name, shade, size=SIZE):
    """shade(u, v) gives (r, g, b, a) in [0, 1] at the pixel center; u, v in [-1, 1], v up."""
    pixels = bytearray()
    for row in range(size):
        v = 1.0 - 2.0 * (row + 0.5) / size
        for column in range(size):
            u = 2.0 * (column + 0.5) / size - 1.0
            pixels.extend(to_byte(channel) for channel in shade(u, v))
    path = os.path.join(OUTPUT_DIRECTORY, name)
    write_png(path, size, size, pixels)
    print(f"wrote {os.path.relpath(path, REPO_ROOT)}")


def _painted_arrow(u, v):
    pixel = 2.0 / SIZE
    shaft = min(0.16 - abs(u), v + 0.85, 0.15 - v)
    head = min(v - 0.1, (0.8 - v) * 0.8 - abs(u))
    shape = smoothstep(-pixel, pixel, max(shaft, head))
    wear = smoothstep(0.25, 0.55, _fractal_noise(u * 9.0 + 3.0, v * 9.0, 1))
    return (0.92, 0.92, 0.88, shape * (0.75 + 0.25 * wear))


def _grime_stain(u, v):
    radius = math.hypot(u, v)
    edge = 0.62 + 0.25 * (_fractal_noise(u * 3.0, v * 3.0, 7) - 0.5) * 2.0
    body = 1.0 - smoothstep(edge - 0.12, edge, radius)
    specks = smoothstep(0.62, 0.7, _fractal_noise(u * 14.0, v * 14.0, 9)) * (1.0 - smoothstep(edge, 0.98, radius))
    darkness = 0.06 + 0.05 * _fractal_noise(u * 6.0, v * 6.0, 11)
    return (darkness * 1.1, darkness, darkness * 0.8, min(1.0, body * 0.85 + specks * 0.7))


def _smooth_union(first, second, blend):
    """Smooth maximum of two signed distances (positive inside), merging shapes like liquid."""
    mix = min(max(0.5 + 0.5 * (first - second) / blend, 0.0), 1.0)
    return second + (first - second) * mix + blend * mix * (1.0 - mix)


# Directions the splash threw drops along.
SPLATTER_RAYS = [ray * 0.897598 + 0.25 * math.sin(ray * 3.1) for ray in range(7)]


def _splatter_shapes():
    """Circles that merge into the pool, and drops thrown out along a few rays: (u, v, radius, stretch, tail)."""
    pool = [(0.0, 0.0, 0.2, 1.0, 0.0)]
    for index in range(11):
        angle = index * 2.399963 + 0.3
        distance = 0.12 + 0.2 * ((index * 0.618034) % 1.0)
        radius = 0.05 + 0.08 * ((index * 0.381966 + 0.2) % 1.0)
        pool.append((math.cos(angle) * distance, math.sin(angle) * distance, radius, 1.0, 0.0))
    drops = []
    for ray, ray_angle in enumerate(SPLATTER_RAYS):
        count = 2 + (ray * 5) % 4
        for step in range(count):
            angle = ray_angle + 0.12 * math.sin(ray * 7.3 + step * 4.1)
            distance = 0.4 + 0.13 * step + 0.05 * ((ray * 0.618 + step * 0.382) % 1.0)
            radius = max(0.008, 0.035 - 0.007 * step - 0.006 * ((ray * 0.7548) % 1.0))
            stretch = 1.0 + 0.9 * distance
            drops.append((math.cos(angle) * distance, math.sin(angle) * distance, radius, stretch, radius * 2.5))
    for index in range(30):
        angle = index * 2.399963 + 1.1
        distance = 0.35 + 0.6 * ((index * 0.618034 + 0.41) % 1.0)
        radius = 0.005 + 0.006 * ((index * 0.381966) % 1.0)
        drops.append((math.cos(angle) * distance, math.sin(angle) * distance, radius, 1.0, 0.0))
    return pool, drops


SPLATTER_POOL, SPLATTER_DROPS = _splatter_shapes()


def _splatter(u, v):
    pixel = 2.0 / SPLATTER_SIZE
    # The pool: overlapping circles merged like liquid, their edge roughened a little.
    roughness = 0.03 * (_fractal_noise(u * 7.0, v * 7.0, 33) - 0.5) * 2.0
    roughness += 0.01 * (_fractal_noise(u * 25.0, v * 25.0, 36) - 0.5) * 2.0
    pool = -1.0
    for center_u, center_v, radius, _, _ in SPLATTER_POOL:
        pool = _smooth_union(pool, radius - math.hypot(u - center_u, v - center_v), 0.14)
    # Short fingers where the splash ran out toward each ray of drops, tapering to a point.
    for ray, ray_angle in enumerate(SPLATTER_RAYS):
        along = u * math.cos(ray_angle) + v * math.sin(ray_angle)
        across = -u * math.sin(ray_angle) + v * math.cos(ray_angle)
        finger_length = 0.12 + 0.12 * ((ray * 0.618034) % 1.0)
        finger_t = min(max((along - 0.22) / finger_length, 0.0), 1.0)
        finger = 0.045 * (1.0 - finger_t) - math.hypot(along - (0.22 + finger_length * finger_t), across)
        pool = _smooth_union(pool, finger, 0.04)
    pool += roughness
    # Drops stretched along the way they flew, each with a thin tail running on past it.
    drops = -1.0
    for drop_u, drop_v, drop_radius, stretch, tail in SPLATTER_DROPS:
        length = math.hypot(drop_u, drop_v)
        along_u, along_v = drop_u / length, drop_v / length
        du, dv = u - drop_u, v - drop_v
        along = du * along_u + dv * along_v
        across = -du * along_v + dv * along_u
        drops = max(drops, drop_radius - math.hypot(along / stretch, across))
        if tail > 0.0:
            tail_t = min(max(along / tail, 0.0), 1.0)
            drops = max(drops, drop_radius * 0.3 * (1.0 - tail_t) - math.hypot(along - tail_t * tail, across))
    coverage = smoothstep(-pixel, pixel, max(pool, drops))
    # Darker where the pool is thick (blotchy, not following the lobes), thinner at its edge, with a darker rim where
    # it dried first.
    depth = smoothstep(0.0, 0.06, pool) * (0.4 + 0.6 * _fractal_noise(u * 3.0 + 9.0, v * 3.0, 35))
    rim = smoothstep(-pixel, pixel, pool) * (1.0 - smoothstep(0.004, 0.02, pool))
    variation = _fractal_noise(u * 6.0, v * 6.0, 34) - 0.5
    red = 0.46 - 0.22 * depth - 0.1 * rim + 0.06 * variation
    alpha = coverage * (0.85 + 0.15 * max(depth, rim))
    return (red, red * 0.12, red * 0.05, min(1.0, alpha))


def main():
    os.makedirs(OUTPUT_DIRECTORY, exist_ok=True)
    _write_rgba("painted_arrow.png", _painted_arrow)
    _write_rgba("grime_stain.png", _grime_stain)
    _write_rgba("splatter.png", _splatter, SPLATTER_SIZE)


if __name__ == "__main__":
    main()
