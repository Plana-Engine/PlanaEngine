#!/usr/bin/env python3
"""Test for scripts/content/height_from_normal.py (CTest `plana_height_from_normal_test`): the height comes back from
the normal map made of it. Needs numpy and Pillow (CI's Linux jobs install them)."""

import os
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts", "content"))

try:
    import height_from_normal
    import numpy as np
    from PIL import Image
except ImportError as missing:
    print(f"skipped: needs numpy and Pillow ({missing})")
    sys.exit(0)

SIZE = 256
TILE_M = 1.0


def bumps():
    """Meters: waves across and down that differ, so that a swapped or mirrored axis shows."""
    across, down = np.meshgrid(np.arange(SIZE) / SIZE, np.arange(SIZE) / SIZE)
    return 0.004 * np.sin(2 * np.pi * 5 * across) + 0.002 * np.cos(2 * np.pi * (7 * down + 3 * across) + 0.5)


def normal_map_of(heights):
    texel_m = TILE_M / SIZE
    slope_x = (np.roll(heights, -1, axis=1) - np.roll(heights, 1, axis=1)) / (2 * texel_m)
    slope_down = (np.roll(heights, -1, axis=0) - np.roll(heights, 1, axis=0)) / (2 * texel_m)
    normals = np.stack([-slope_x, slope_down, np.ones_like(heights)], axis=-1)
    normals /= np.linalg.norm(normals, axis=-1, keepdims=True)
    return Image.fromarray(np.round((normals + 1.0) * 127.5).astype(np.uint8))


class HeightFromNormalTest(unittest.TestCase):
    def test_height_comes_back_in_meters(self):
        heights = bumps()
        found = height_from_normal.integrate_normals(normal_map_of(heights), TILE_M / SIZE, 0.0)
        self.assertLess(np.abs(found - heights).max(), 0.0004)

    def test_color_carries_the_height_and_the_depth_fits_it(self):
        heights = bumps()
        with tempfile.TemporaryDirectory() as folder:
            color, normal, out = (Path(folder) / name for name in ("color.png", "normal.png", "out.png"))
            Image.new("RGB", (SIZE, SIZE), (200, 100, 50)).save(color)
            normal_map_of(heights).save(normal)
            depth_m = height_from_normal.write_color_with_height(out, color, normal, TILE_M, 0.0)
            pixels = np.asarray(Image.open(out).convert("RGBA"))
        self.assertTrue((pixels[..., :3] == (200, 100, 50)).all())
        self.assertAlmostEqual(depth_m, np.subtract(*np.percentile(heights, (99, 10))), delta=0.0004)
        self.assertGreater(pixels[..., 3][heights > np.percentile(heights, 99.5)].min(), 250)
        self.assertLess(pixels[..., 3][heights < np.percentile(heights, 5)].max(), 5)


if __name__ == "__main__":
    unittest.main()
