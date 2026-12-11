#!/usr/bin/env python3
"""Generates the engine's sample decal textures into content/decals/ (self-made, CC0-equivalent).

The build cooks every PNG there to the texture key engine://decals/<name> (tools/cooker/CMakeLists.txt), which a
Decal names in its base_color_texture_path. The image's alpha is the decal's coverage and its top points toward the
decal's local +Y.

- painted_arrow.png: a white road-marking arrow with slightly worn paint.
- grime_stain.png: a dark, irregular grime patch whose edge breaks up into specks.
- splatter.png: a dark red splash with droplets thrown around it.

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


def _write_rgba(name, shade):
    """shade(u, v) gives (r, g, b, a) in [0, 1] at the pixel center; u, v in [-1, 1], v up."""
    pixels = bytearray()
    for row in range(SIZE):
        v = 1.0 - 2.0 * (row + 0.5) / SIZE
        for column in range(SIZE):
            u = 2.0 * (column + 0.5) / SIZE - 1.0
            pixels.extend(to_byte(channel) for channel in shade(u, v))
    path = os.path.join(OUTPUT_DIRECTORY, name)
    write_png(path, SIZE, SIZE, pixels)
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


def _splatter(u, v):
    radius = math.hypot(u, v)
    angle = math.atan2(v, u)
    lobes = 0.38 + 0.1 * math.sin(angle * 7.0 + 1.3) + 0.06 * math.sin(angle * 13.0)
    core = 1.0 - smoothstep(lobes - 0.03, lobes + 0.03, radius)
    droplets = 0.0
    for index in range(14):
        drop_angle = index * 2.399963 + 0.4
        drop_distance = 0.55 + 0.3 * ((index * 0.618034) % 1.0)
        drop_radius = 0.025 + 0.03 * ((index * 0.381966) % 1.0)
        dx = u - math.cos(drop_angle) * drop_distance
        dy = v - math.sin(drop_angle) * drop_distance
        droplets = max(droplets, 1.0 - smoothstep(drop_radius - 0.01, drop_radius + 0.01, math.hypot(dx, dy)))
    shade = 0.75 + 0.25 * _fractal_noise(u * 5.0, v * 5.0, 21)
    return (0.32 * shade, 0.02 * shade, 0.03 * shade, max(core, droplets))


def main():
    os.makedirs(OUTPUT_DIRECTORY, exist_ok=True)
    _write_rgba("painted_arrow.png", _painted_arrow)
    _write_rgba("grime_stain.png", _grime_stain)
    _write_rgba("splatter.png", _splatter)


if __name__ == "__main__":
    main()
