#!/usr/bin/env python3
"""Test for scripts/content/generate_particle_textures.py (CTest `plana_generate_particle_textures_test`): every texture
the generator lists is committed under content/particles/textures, the tiling noise repeats, and small builds return
images of the asked size. Standard library only; writes nothing."""

import os
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts", "content"))
import generate_particle_textures as textures  # noqa: E402


class ParticleTexturesTest(unittest.TestCase):
    def test_every_listed_texture_is_committed(self):
        for name in textures.TEXTURES:
            self.assertTrue(os.path.isfile(os.path.join(textures.OUTPUT_DIRECTORY, name)), name)

    def test_tiled_noise_repeats_after_its_period(self):
        for x, y in ((0.3, 0.7), (2.25, 5.5), (7.9, 0.1)):
            self.assertAlmostEqual(
                textures.tiled_fbm(3, x, y, 8), textures.tiled_fbm(3, x + 8.0, y + 16.0, 8), places=9
            )

    def test_small_builds_have_the_asked_size(self):
        for build, arguments, size in (
            (textures.soft_circle, {"size": 8}, (8, 8)),
            (textures.ring, {"size": 8}, (8, 8)),
            (textures.explosion_flipbook, {"cell": 4}, (16, 16)),
            (textures.lightning_flipbook, {"cell": 8}, (32, 32)),
            (textures.noise_perlin, {"size": 8}, (8, 8)),
            (textures.noise_voronoi, {"size": 8}, (8, 8)),
        ):
            width, height, pixels = build(**arguments)
            self.assertEqual((width, height), size, build.__name__)
            self.assertEqual(len(pixels), width * height * 4, build.__name__)

    def test_soft_circle_is_opaque_in_the_middle_and_clear_at_the_corner(self):
        width, _, pixels = textures.soft_circle(size=16)
        self.assertGreater(pixels[(8 * width + 8) * 4 + 3], 200)
        self.assertEqual(pixels[3], 0)


if __name__ == "__main__":
    unittest.main()
