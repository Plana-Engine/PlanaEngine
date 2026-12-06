#!/usr/bin/env python3
"""Test for scripts/convert_x_to_gltf.py (CTest `plana_x_converter_test`).

Writes a tiny text .x file (a translated frame holding one quad and one triangle, a named and an inline
material, normals, UVs, and an MMD "texture*sphere" name pointing at a BMP), converts it, and checks the
glTF: frame change to meters with Z negated, flipped winding, per-material primitives, and the BMP turned
into PNG. Standard library only.
"""

import json
import os
import struct
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
SCRIPTS_DIRECTORY = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts")
sys.path.insert(0, os.path.abspath(SCRIPTS_DIRECTORY))
import convert_x_to_gltf  # noqa: E402

X_TEXT = """xof 0302txt 0064
template Header {
 <3D82AB43-62DA-11cf-AB39-0020AF71E433>
 WORD major;
}

Header{
1;
0;
1;
}

Material Red {
 1.000000;0.000000;0.000000;1.000000;;
 5.000000;
 0.000000;0.000000;0.000000;;
 0.000000;0.000000;0.000000;;
}

Frame Root {
 FrameTransformMatrix {
  1.0,0.0,0.0,0.0,0.0,1.0,0.0,0.0,0.0,0.0,1.0,0.0,10.0,0.0,0.0,1.0;;
 }
 Mesh {
  5;
  0.0;0.0;0.0;,
  0.0;1.0;0.0;,
  1.0;1.0;0.0;,
  1.0;0.0;0.0;,
  0.0;0.0;5.0;;
  2;
  4;0,1,2,3;,
  3;0,4,1;;
  MeshMaterialList {
   2;
   2;
   0,
   1;;
   {Red}
   Material {
    0.500000;0.500000;0.500000;0.500000;;
    5.000000;
    0.000000;0.000000;0.000000;;
    0.000000;0.000000;0.000000;;
    TextureFilename {
     "tex\\\\wall.bmp*tex\\\\metal.sph";
    }
   }
  }
  MeshNormals {
   2;
   0.0;0.0;-1.0;,
   -1.0;0.0;0.0;;
   2;
   4;0,0,0,0;,
   3;1,1,1;;
  }
  MeshTextureCoords {
   5;
   0.0;1.0;,
   0.0;0.0;,
   1.0;0.0;,
   1.0;1.0;,
   0.5;0.5;;
  }
 }
}
"""


def make_bmp_1x1():
    pixels = bytes((0, 0, 255, 0))  # one red pixel, row padded to 4 bytes
    header = struct.pack("<IiiHHIIiiII", 40, 1, 1, 1, 24, 0, len(pixels), 0, 0, 0, 0)
    return b"BM" + struct.pack("<IHHI", 54 + len(pixels), 0, 0, 54) + header + pixels


class XConverterTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary_directory = tempfile.TemporaryDirectory()
        root = cls.temporary_directory.name
        os.makedirs(os.path.join(root, "tex"))
        with open(os.path.join(root, "tex", "wall.bmp"), "wb") as handle:
            handle.write(make_bmp_1x1())
        source = os.path.join(root, "stage.x")
        with open(source, "w", encoding="cp932", newline="\n") as handle:
            handle.write(X_TEXT)
        cls.out = os.path.join(root, "out")
        convert_x_to_gltf.convert(source, cls.out, "stage")
        with open(os.path.join(cls.out, "stage.gltf"), encoding="utf-8") as handle:
            cls.gltf = json.load(handle)
        with open(os.path.join(cls.out, "stage.bin"), "rb") as handle:
            cls.bin = handle.read()

    @classmethod
    def tearDownClass(cls):
        cls.temporary_directory.cleanup()

    def read(self, accessor_index):
        accessor = self.gltf["accessors"][accessor_index]
        view = self.gltf["bufferViews"][accessor["bufferView"]]
        size = {"SCALAR": 1, "VEC2": 2, "VEC3": 3}[accessor["type"]]
        struct_format = f"<{accessor['count'] * size}{'I' if accessor['componentType'] == 5125 else 'f'}"
        values = struct.unpack_from(struct_format, self.bin, view["byteOffset"])
        return [values[i : i + size] for i in range(0, len(values), size)] if size > 1 else list(values)

    def test_one_primitive_per_material(self):
        primitives = self.gltf["meshes"][0]["primitives"]
        self.assertEqual(len(primitives), 2)
        red, gray = (self.gltf["materials"][p["material"]] for p in primitives)
        self.assertEqual(red["pbrMetallicRoughness"]["baseColorFactor"], [1.0, 0.0, 0.0, 1.0])
        self.assertEqual(gray["alphaMode"], "BLEND")
        self.assertTrue(gray["doubleSided"])
        self.assertNotIn("skins", self.gltf)

    def test_quad_is_fanned_with_flipped_winding_in_meters(self):
        quad = self.gltf["meshes"][0]["primitives"][0]
        positions = self.read(quad["attributes"]["POSITION"])
        indices = self.read(quad["indices"])
        self.assertEqual(len(indices), 6)
        triangle = [positions[i] for i in indices[:3]]
        # Source triangle (0,1,2) after the frame's +10 X translation, scaled by 0.08 and Z negated,
        # written as (a, c, b).
        expected = [(0.8, 0.0, 0.0), (0.88, 0.08, 0.0), (0.8, 0.08, 0.0)]
        for got, want in zip(triangle, expected, strict=True):
            for g, w in zip(got, want, strict=True):
                self.assertAlmostEqual(g, w, places=5)
        normals = self.read(quad["attributes"]["NORMAL"])
        for normal in normals:
            self.assertAlmostEqual(normal[2], 1.0, places=5)  # -Z in MMD space -> +Z in glTF

    def test_bmp_texture_becomes_png_and_sphere_map_is_dropped(self):
        self.assertEqual([image["uri"] for image in self.gltf["images"]], ["tex_0.png"])
        with open(os.path.join(self.out, "tex_0.png"), "rb") as handle:
            self.assertEqual(handle.read(8), b"\x89PNG\r\n\x1a\n")
        triangle = self.gltf["meshes"][0]["primitives"][1]
        uvs = self.read(triangle["attributes"]["TEXCOORD_0"])
        self.assertIn((0.5, 0.5), [tuple(round(c, 5) for c in uv) for uv in uvs])

    def test_binary_x_is_rejected(self):
        with self.assertRaises(ValueError):
            convert_x_to_gltf.parse_x("xof 0302bin 0032....")


if __name__ == "__main__":
    unittest.main(verbosity=2)
