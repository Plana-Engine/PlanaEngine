#!/usr/bin/env python3
"""Test for which assets a build cooks again after a change (CTest `plana_cook_rebuild_test`): cmake/PlanaCook.cmake and
the game content rules of cmake/PlanaGameProject.cmake, run with the real cooker on a small game. PLANA_COOKER names the
cooker. Standard library only.
"""

import json
import os
import pathlib
import re
import struct
import subprocess
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
COOKER = os.environ.get("PLANA_COOKER", "")

PROJECT = f"""cmake_minimum_required(VERSION 3.25)
project(cook_rebuild LANGUAGES NONE)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/bin")
add_executable(plana_cooker IMPORTED GLOBAL)
set_target_properties(plana_cooker PROPERTIES IMPORTED_LOCATION "{pathlib.Path(COOKER).as_posix()}")
set(PLANA_COOKER_STAMP "${{CMAKE_SOURCE_DIR}}/cooker.stamp")
add_custom_target(plana_cooker_stamp)
add_custom_target(demo_module ALL)
include("{REPO_ROOT.as_posix()}/cmake/PlanaCook.cmake")
include("{REPO_ROOT.as_posix()}/cmake/PlanaGameProject.cmake")
_plana_cook_game_content(demo demo_module "${{CMAKE_SOURCE_DIR}}/content")
"""

TRIANGLE_FBX = """; FBX 7.4.0 project file
FBXHeaderExtension:  {
    FBXVersion: 7400
}
Objects:  {
    Geometry: 10, "Geometry::Crate", "Mesh" {
        Vertices: *9 {
            a: 0,0,0,1,0,0,0,1,0
        }
        PolygonVertexIndex: *3 {
            a: 0,1,-3
        }
    }
    Model: 20, "Model::Crate", "Mesh" {
        Version: 232
    }
}
Connections:  {
    C: "OO",20,0
    C: "OO",10,20
}
"""


def tga(blue: int) -> bytes:
    return struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, 1, 1, 24, 0) + bytes([blue, 0, 0])


def triangle(height: float) -> bytes:
    return struct.pack("<9f3H", 0, 0, 0, 1, 0, 0, 0, height, 0, 0, 1, 2)


def model(name: str) -> str:
    view = {"buffer": 0}
    return json.dumps(
        {
            "asset": {"version": "2.0"},
            "scenes": [{"nodes": [0]}],
            "nodes": [{"mesh": 0}],
            "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}]}],
            "materials": [{"name": "Paint", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],
            "textures": [{"source": 0}],
            "images": [{"uri": f"textures/{name}.tga"}],
            "buffers": [{"uri": f"{name}.bin", "byteLength": 42}],
            "bufferViews": [view | {"byteLength": 36}, view | {"byteOffset": 36, "byteLength": 6}],
            "accessors": [
                {
                    "bufferView": 0,
                    "componentType": 5126,
                    "count": 3,
                    "type": "VEC3",
                    "min": [0, 0, 0],
                    "max": [1, 1, 0],
                },
                {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"},
            ],
        }
    )


@unittest.skipUnless(COOKER, "PLANA_COOKER names no cooker")
class CookRebuild(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = pathlib.Path(temporary.name)
        self.write("CMakeLists.txt", PROJECT)
        self.write("cooker.stamp", "")
        for name in ("chair", "table"):
            self.write(f"content/models/{name}.gltf", model(name))
            self.write(f"content/models/{name}.bin", triangle(1.0))
            self.write(f"content/models/textures/{name}.tga", tga(1))
        self.write("content/models/chair.gltf.cook.json", '{"materials": [{"match": "*", "ramp": "ramps/warm.tga"}]}')
        self.write("content/models/ramps/warm.tga", tga(2))
        self.write("content/imported/crate.fbx", TRIANGLE_FBX)
        self.write("content/imported/images/crate.tga", tga(3))
        self.write("content/materials/base.material.json", '{"roughness": 0.5}')
        self.write("content/materials/middle.material.json", '{"parent": "base.material.json"}')
        self.write("content/materials/child.material.json", '{"parent": "middle.material.json"}')
        self.write("content/materials/other.material.json", '{"roughness": 0.25}')
        subprocess.run(
            ["cmake", "-G", "Ninja", "-S", self.root, "-B", self.root / "build"], check=True, stdout=subprocess.DEVNULL
        )
        self.all_assets = self.build()

    def write(self, name: str, content: str | bytes) -> None:
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content.encode() if isinstance(content, str) else content)

    def build(self) -> set[str]:
        """The files that one build cooks."""
        built = subprocess.run(
            ["cmake", "--build", self.root / "build"], check=False, capture_output=True, text=True, encoding="utf-8"
        )
        self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
        return set(re.findall(r"Cooking game://(\S+)", built.stdout))

    def manifest(self) -> dict[str, dict]:
        return json.loads((self.root / "content/cooked/asset_manifest.json").read_text(encoding="utf-8"))["assets"]

    def test_first_build_cooks_everything_and_the_next_nothing(self) -> None:
        self.assertEqual(len(self.all_assets), 11)
        self.assertEqual(self.build(), set())

    def test_change_cooks_again_exactly_what_reads_the_file(self) -> None:
        for changed, content, readers in (
            ("models/textures/chair.tga", tga(9), {"models/textures/chair.tga", "models/chair.gltf"}),
            ("models/ramps/warm.tga", tga(9), {"models/ramps/warm.tga", "models/chair.gltf"}),
            ("models/table.bin", triangle(0.5), {"models/table.gltf"}),
            ("models/table.gltf", model("table") + "\n", {"models/table.gltf"}),
            ("models/chair.gltf.cook.json", '{"materials": [{"match": "*", "roughness": 0.1}]}', {"models/chair.gltf"}),
            ("imported/images/crate.tga", tga(9), {"imported/images/crate.tga", "imported/crate.fbx"}),
            (
                "materials/base.material.json",
                '{"roughness": 0.75}',
                {f"materials/{name}.material.json" for name in ("base", "middle", "child")},
            ),
        ):
            with self.subTest(changed):
                self.write(f"content/{changed}", content)
                self.assertEqual(self.build(), readers)

    def test_changed_image_reaches_the_cooked_model(self) -> None:
        texture = "game://models/chair.gltf/tex_0_albedo"
        before = self.manifest()[texture]["content_hash"]
        self.write("content/models/textures/chair.tga", tga(200))
        self.build()
        self.assertNotEqual(self.manifest()[texture]["content_hash"], before)

    def test_new_sidecar_and_new_image_beside_an_fbx_cook_again(self) -> None:
        self.write("content/models/table.gltf.cook.json", '{"materials": [{"match": "*", "roughness": 0.1}]}')
        self.assertEqual(self.build(), {"models/table.gltf"})
        self.write("content/imported/late.tga", tga(4))
        self.assertEqual(self.build(), {"imported/late.tga", "imported/crate.fbx"})

    def test_changed_cooker_cooks_everything(self) -> None:
        self.write("cooker.stamp", "new")
        self.assertEqual(self.build(), self.all_assets)


if __name__ == "__main__":
    unittest.main()
