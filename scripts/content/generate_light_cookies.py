#!/usr/bin/env python3
"""Generates the engine's spot light cookies into content/lights/cookies/ (self-made, CC0-equivalent).

The build cooks every PNG there to the texture key engine://lights/cookies/<name> (tools/cooker/CMakeLists.txt),
which a SpotLight names in its cookie_texture_path. The square image fits around the outer cone: its edge circle is
the cone edge, and the image's top points toward the light's local +Y.

- flashlight.png: a handheld flashlight's beam, a hot center inside a darker ring and a brighter reflector ring that
  fades out toward the cone edge, with the faint streaks of a scuffed reflector.
- window_blinds.png: light through horizontal window blinds, bright slats between dark bars inside a round fade.

Run from the repository root: python scripts/content/generate_light_cookies.py
The output is deterministic, so running it again rewrites the same files.
"""

import math
import os
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from generate_toon_test_kit import smoothstep, to_byte, write_png  # noqa: E402

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUTPUT_DIRECTORY = os.path.join(REPO_ROOT, "content", "lights", "cookies")
SIZE = 256


def _write_gray(name, shade):
    """shade(u, v) gives the brightness in [0, 1] at the pixel center; u, v in [-1, 1], v up."""
    pixels = bytearray()
    for row in range(SIZE):
        v = 1.0 - 2.0 * (row + 0.5) / SIZE
        for column in range(SIZE):
            u = 2.0 * (column + 0.5) / SIZE - 1.0
            value = to_byte(shade(u, v))
            pixels.extend((value, value, value, 255))
    path = os.path.join(OUTPUT_DIRECTORY, name)
    write_png(path, SIZE, SIZE, pixels)
    print(f"wrote {os.path.relpath(path, REPO_ROOT)}")


def _flashlight(u, v):
    radius = math.hypot(u, v)
    angle = math.atan2(v, u)
    core = 1.0 - smoothstep(0.0, 0.32, radius) * 0.45
    dark_ring = 1.0 - 0.35 * math.exp(-(((radius - 0.38) / 0.06) ** 2))
    reflector_ring = 0.25 * math.exp(-(((radius - 0.62) / 0.07) ** 2))
    streaks = 1.0 - 0.08 * (0.5 + 0.5 * math.sin(angle * 23.0 + radius * 9.0)) * smoothstep(0.3, 0.7, radius)
    edge = 1.0 - smoothstep(0.78, 1.0, radius)
    return max(0.0, min(1.0, (core * dark_ring + reflector_ring) * streaks * edge))


def _window_blinds(u, v):
    radius = math.hypot(u, v)
    slat = 0.5 + 0.5 * math.cos(v * math.pi * 7.0)
    bars = smoothstep(0.25, 0.55, slat)
    edge = 1.0 - smoothstep(0.8, 1.0, radius)
    return bars * edge


def main():
    os.makedirs(OUTPUT_DIRECTORY, exist_ok=True)
    _write_gray("flashlight.png", _flashlight)
    _write_gray("window_blinds.png", _window_blinds)


if __name__ == "__main__":
    main()
