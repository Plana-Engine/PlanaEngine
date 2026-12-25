#!/usr/bin/env python3
"""Test for scripts/content/draft_face_shadows.py (CTest `plana_draft_face_shadows_test`): the images of a round face
have a shadow that only grows as the light turns, from the character's right, and painted images are not replaced. Needs numpy and
Pillow (CI's Linux jobs install them)."""

import contextlib
import io
import json
import math
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

SCRIPTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts", "content")
sys.path.insert(0, SCRIPTS)

try:
    import draft_face_shadows
    import numpy as np
    from PIL import Image
except ImportError as missing:
    print(f"skipped: needs numpy and Pillow ({missing})")
    sys.exit(0)

CELLS = 16
RADIUS_M = 0.1


def write_round_face(path: Path) -> None:
    """The front of a ball facing +Z, laid flat in the texture as seen from the front."""
    positions, normals, places, indices = bytearray(), bytearray(), bytearray(), bytearray()
    for row in range(CELLS + 1):
        for column in range(CELLS + 1):
            x, y = 1.2 * column / CELLS - 0.6, 1.2 * row / CELLS - 0.6
            normal = (x, y, math.sqrt(1.0 - x * x - y * y))
            normals += struct.pack("<3f", *normal)
            positions += struct.pack("<3f", *(RADIUS_M * value for value in normal))
            places += struct.pack("<2f", column / CELLS, 1.0 - row / CELLS)
    for row in range(CELLS):
        for column in range(CELLS):
            corner = row * (CELLS + 1) + column
            above = corner + CELLS + 1
            indices += struct.pack("<6I", corner, corner + 1, above, corner + 1, above + 1, above)
    chunks = [positions, normals, places, indices]
    count = (CELLS + 1) ** 2
    layout = [(5126, "VEC3", count), (5126, "VEC3", count), (5126, "VEC2", count), (5125, "SCALAR", CELLS**2 * 6)]
    starts = [sum(len(chunk) for chunk in chunks[:index]) for index in range(4)]
    gltf = {
        "buffers": [{"uri": "face.bin", "byteLength": sum(map(len, chunks))}],
        "bufferViews": [
            {"buffer": 0, "byteOffset": start, "byteLength": len(chunk)}
            for start, chunk in zip(starts, chunks, strict=True)
        ],
        "accessors": [
            {"bufferView": view, "componentType": component, "type": kind, "count": number}
            for view, (component, kind, number) in enumerate(layout)
        ],
        "materials": [{"name": "Hero_Face"}],
        "meshes": [
            {"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}
        ],
    }
    path.with_name("face.bin").write_bytes(b"".join(chunks))
    path.write_text(json.dumps(gltf), encoding="utf-8")


def run(*arguments: str) -> int:
    with (
        mock.patch.object(sys, "argv", ["draft_face_shadows.py", *arguments]),
        contextlib.redirect_stdout(io.StringIO()),
        contextlib.redirect_stderr(io.StringIO()),
    ):
        return draft_face_shadows.main()


class DraftFaceShadowsTest(unittest.TestCase):
    def test_shadow_grows_from_the_right_and_paintings_are_kept(self):
        with tempfile.TemporaryDirectory() as directory:
            model = Path(directory) / "hero.gltf"
            write_round_face(model)
            arguments = (str(model), "--material", "face", "--size", "64", "--angles", "60", "90", "120")
            self.assertEqual(run(*arguments), 0)
            files = sorted((Path(directory) / "face_shadows").iterdir())
            self.assertEqual(
                [file.name for file in files], [f"face_shadow_{angle}.png" for angle in ("060", "090", "120")]
            )
            images = [np.asarray(Image.open(file)) > 0 for file in files]
            for before, after in zip(images, images[1:], strict=False):
                self.assertLess(after.sum(), before.sum())
                self.assertFalse(np.any(after & ~before))
            # The light goes to the character's left, which is the right half of the texture.
            self.assertTrue(images[1][32, 56])
            self.assertFalse(images[1][32, 8])
            self.assertEqual(run(*arguments), 1)
            self.assertEqual(run(*arguments, "--overwrite"), 0)

    def test_an_unknown_material_is_named_with_the_known_ones(self):
        with tempfile.TemporaryDirectory() as directory:
            model = Path(directory) / "hero.gltf"
            write_round_face(model)
            with self.assertRaisesRegex(SystemExit, "Hero_Face"):
                run(str(model), "--material", "Hair")


if __name__ == "__main__":
    unittest.main()
