#!/usr/bin/env python3
"""Test for the look-dev scripts.

Checks that the committed look-dev kit is exactly what its generator writes (so a hand edit or a generator change
without regenerating fails here), that lookdev_capture.py builds one capture per
preset x shot x view with the right camera switches, and that lookdev_compare.py builds a page from two
capture folders. No engine run; only the texture tests need numpy and Pillow.
"""

import argparse
import filecmp
import importlib
import io
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from importlib.util import find_spec
from pathlib import Path
from unittest import mock

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
CAPTURE_DIRECTORY = os.path.join(ROOT, "scripts", "capture")
sys.path.insert(0, os.path.join(ROOT, "scripts", "content"))
sys.path.insert(0, CAPTURE_DIRECTORY)
import city_alley_kit  # noqa: E402
import fetch_city_alley  # noqa: E402
import fetch_material_samples  # noqa: E402
import generate_lookdev_kit  # noqa: E402
import lookdev_capture  # noqa: E402


def write_png(path, rgb):
    raw = b"".join(b"\x00" + bytes(rgb) * 4 for _ in range(2))

    def chunk(tag, payload):
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload))

    with open(path, "wb") as handle:
        handle.write(
            b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 2, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw))
            + chunk(b"IEND", b"")
        )


class LookDevGeneratorsTest(unittest.TestCase):
    def test_committed_kit_matches_generator(self):
        original = generate_lookdev_kit.MODEL_DIRECTORY
        with tempfile.TemporaryDirectory() as temporary_directory:
            generate_lookdev_kit.MODEL_DIRECTORY = temporary_directory
            try:
                generate_lookdev_kit.main()
            finally:
                generate_lookdev_kit.MODEL_DIRECTORY = original
            for name in ("lookdev_kit.gltf", "lookdev_kit.bin"):
                self.assertTrue(
                    filecmp.cmp(os.path.join(temporary_directory, name), os.path.join(original, name), shallow=False),
                    f"{name} differs; rerun scripts/content/generate_lookdev_kit.py",
                )

    def test_kit_has_color_chart_and_balls(self):
        materials = generate_lookdev_kit.build_materials()
        chart = [name for name in materials if name.startswith("LookDev_Chart") and name != "LookDev_ChartBoard"]
        self.assertEqual(len(chart), 24)
        gray = materials["LookDev_GrayBall"]["pbrMetallicRoughness"]
        self.assertEqual(gray["baseColorFactor"][:3], [0.18, 0.18, 0.18])
        self.assertEqual(materials["LookDev_ChromeBall"]["pbrMetallicRoughness"]["metallicFactor"], 1.0)


class LookDevCaptureTest(unittest.TestCase):
    def test_commands_switch_cameras_and_capture_every_combination(self):
        args = argparse.Namespace(
            patch=[["render", "{}"]],
            presets=["day", "night"],
            shots=["full", "kit"],
            views=["Lit", "WorldNormal"],
            scene_dir="engine://scenes",
            warmup_ticks=30,
            settle=3,
        )
        commands, images = lookdev_capture.build_commands(args, os.path.join(ROOT, "engine", "content"))
        self.assertEqual(len(images), 2 * 2 * 2)
        self.assertEqual(
            {image["file"] for image in images if image["view"] == "Lit"},
            {"day_full.png", "day_kit.png", "night_full.png", "night_kit.png"},
        )
        saved = [c for c in commands if c["method"] == "render_capture" and c["params"].get("Path")]
        self.assertEqual(len(saved), len(images))
        self.assertEqual(sum(1 for c in commands if c["method"] == "render_capture"), len(images) * 3)
        self.assertEqual(
            [c["params"]["Path"] for c in commands if c["method"] == "scene_load"],
            ["engine://scenes/lookdev_night.scene.json"],
        )
        self.assertEqual(commands[0]["method"], "tuning_patch")
        index = next(i for i, c in enumerate(commands) if c["params"].get("Path") == "capture/day_kit.png")
        patches = [c for c in commands[:index] if c["method"] == "entity_patch"][-4:]
        cameras = lookdev_capture.shot_cameras(
            os.path.join(ROOT, "engine", "content", "scenes", "lookdev_day.scene.json"),
            os.path.join(ROOT, "engine", "content"),
        )
        active = [c["params"]["Uuid"] for c in patches if c["params"]["Components"]["Camera"]["IsActive"]]
        self.assertEqual(active, [cameras["kit"]])


class MaterialSamplesTest(unittest.TestCase):
    def test_shader_ball_preserves_geometry_and_tiles_the_original_uvs(self):
        source = fetch_material_samples.SHADER_BALL
        template = json.loads(source.read_text(encoding="utf-8"))
        original = source.with_name(template["buffers"][0]["uri"]).read_bytes()
        material = next(item for item in fetch_material_samples.MATERIALS if item.name == "car_paint")
        with tempfile.TemporaryDirectory() as directory:
            path = fetch_material_samples.write_gltf(material, Path(directory), "orm.png")
            model = json.loads(path.read_text(encoding="utf-8"))
            data = path.with_name(model["buffers"][0]["uri"]).read_bytes()
        self.assertEqual(model["materials"][0]["extensions"], material.extensions)
        self.assertEqual(model["meshes"][0]["primitives"][0]["material"], 0)
        self.assertEqual(model["accessors"], template["accessors"])
        self.assertEqual(model["bufferViews"], template["bufferViews"])
        self.assertEqual(len(data), model["buffers"][0]["byteLength"])
        positions, normals, uvs, indices = model["accessors"]
        self.assertEqual(positions["min"][1], 0.0)
        self.assertAlmostEqual(positions["max"][1], 0.84, places=5)
        self.assertEqual(positions["count"], normals["count"])
        self.assertEqual(positions["count"], uvs["count"])
        self.assertEqual(indices["count"] % 3, 0)
        view = model["bufferViews"][uvs["bufferView"]]
        start = view["byteOffset"]
        end = start + view["byteLength"]
        self.assertEqual(original[:start], data[:start])
        self.assertEqual(original[end:], data[end:])
        for offset in range(start, end, 4):
            expected = struct.unpack_from("<f", original, offset)[0] * material.repeats
            self.assertAlmostEqual(struct.unpack_from("<f", data, offset)[0], expected, places=6)

    def test_shader_ball_triangles_face_outward(self):
        source = fetch_material_samples.SHADER_BALL
        model = json.loads(source.read_text(encoding="utf-8"))
        data = source.with_name(model["buffers"][0]["uri"]).read_bytes()
        primitive = model["meshes"][0]["primitives"][0]

        def unpack(index, layout):
            accessor = model["accessors"][index]
            view = model["bufferViews"][accessor["bufferView"]]
            start = view["byteOffset"]
            self.assertEqual(view["byteLength"], accessor["count"] * struct.calcsize(layout))
            return list(struct.iter_unpack(layout, data[start : start + view["byteLength"]]))

        positions = unpack(primitive["attributes"]["POSITION"], "<3f")
        normals = unpack(primitive["attributes"]["NORMAL"], "<3f")
        indices = [index for (index,) in unpack(primitive["indices"], "<H")]
        for first in range(0, len(indices), 3):
            a, b, c = (positions[index] for index in indices[first : first + 3])
            ab = [b[i] - a[i] for i in range(3)]
            ac = [c[i] - a[i] for i in range(3)]
            cross = [ab[(i + 1) % 3] * ac[(i + 2) % 3] - ab[(i + 2) % 3] * ac[(i + 1) % 3] for i in range(3)]
            self.assertGreaterEqual(sum(cross[i] * normals[indices[first]][i] for i in range(3)), -1e-9)

    def test_level_shows_every_material_and_is_captured(self):
        scene = fetch_material_samples.build_scene()
        self.assertEqual(set(lookdev_capture.LOCAL_PRESETS), {scene["SceneName"]})
        shown = [entity["Components"].get("Mesh", {}).get("MeshAssetPath") for entity in scene["Entities"]]
        for material in fetch_material_samples.MATERIALS:
            self.assertEqual(shown.count(f"engine://materials/{material.name}"), 1)
        with tempfile.TemporaryDirectory() as content_root:
            logical, physical = lookdev_capture.scene_file(content_root, "engine://scenes", scene["SceneName"])
            self.assertEqual(
                os.path.join(ROOT, "engine", "content", logical.removeprefix("engine://")).replace("\\", "/"),
                fetch_material_samples.SCENE_PATH.as_posix(),
            )
            os.makedirs(os.path.dirname(physical))
            with open(physical, "w", encoding="utf-8") as handle:
                json.dump(scene, handle)
            self.assertEqual(len(lookdev_capture.shot_cameras(physical, content_root)), 8)


class MaterialLibraryTest(unittest.TestCase):
    def setUp(self):
        self.library = importlib.import_module("material_library")

    def test_every_scan_is_pinned_and_nothing_else_is(self):
        scans = {base.scan for base in self.library.LIBRARY_BASES if base.scan is not None}
        self.assertEqual(scans, set(self.library.PINS))
        for scan in scans:
            downloads = self.library.Scan(scan).downloads()
            self.assertEqual(len({name for name, _, _ in downloads}), len(self.library.SCAN_MAPS))
            for name, url, sha256 in downloads:
                self.assertTrue(url.endswith(f"/{scan}/{name}"), url)
                self.assertRegex(sha256, "^[0-9a-f]{64}$")

    def test_variants_share_the_textures_of_their_scan(self):
        for base in self.library.LIBRARY_BASES:
            materials = [self.library.material_of(base, variant, "game://library") for variant in base.variants]
            self.assertEqual(len({json.dumps(material) for material in materials}), len(materials), base.name)
            for material in materials:
                shader = material["CustomShader"].removeprefix("engine://")
                self.assertTrue(os.path.isfile(os.path.join(ROOT, "engine", "content", shader)), shader)
                self.assertEqual(material.get("AlbedoTexture"), materials[0].get("AlbedoTexture"))

    def test_a_game_gets_only_what_it_picks(self):
        picked = self.library.pick_variants("brick/wet, ceramic_tile,brick/worn")
        names = {base.name: [variant.name for variant in variants] for base, variants in picked}
        self.assertEqual(names["brick"], ["wet", "worn"])
        self.assertEqual(len(names["ceramic_tile"]), 4)
        self.assertEqual(len(names), 2)
        for wrong in ("bricks", "brick/shiny"):
            with self.assertRaises(SystemExit):
                self.library.pick_variants(wrong)

    def test_maps_glb_holds_its_images(self):
        images = [("image/png", b"color"), ("image/jpeg", b"normal!"), ("image/jpeg", b"orm")]
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "maps.glb"
            self.library.write_maps_glb(path, images)
            data = path.read_bytes()
        magic, version, length = struct.unpack_from("<4sII", data)
        self.assertEqual((magic, version, length), (b"glTF", 2, len(data)))
        header_length = struct.unpack_from("<I", data, 12)[0]
        gltf = json.loads(data[20 : 20 + header_length])
        binary = data[20 + header_length + 8 :]
        self.assertEqual(gltf["buffers"][0]["byteLength"], len(binary))
        for image, (media, expected) in zip(gltf["images"], images, strict=True):
            view = gltf["bufferViews"][image["bufferView"]]
            self.assertEqual(image["mimeType"], media)
            self.assertTrue(binary[view["byteOffset"] :].startswith(expected))

    @unittest.skipUnless(find_spec("numpy") and find_spec("PIL"), "needs numpy and Pillow")
    def test_no_packed_map_is_wider_than_the_texture_size(self):
        from PIL import Image  # noqa: PLC0415

        maps = importlib.import_module("material_library_maps")
        with tempfile.TemporaryDirectory() as directory:
            sources = [Path(directory) / f"{name}.jpg" for name in self.library.SCAN_MAPS]
            for source in sources:
                Image.linear_gradient("L").convert("RGB").save(source)
            for texture_size, widths in ((2048, [256, 256, 128]), (64, [64, 64, 32])):
                packed = maps.pack_maps(sources, (1.0, 1.0, 1.0), False, texture_size)
                self.assertEqual([Image.open(io.BytesIO(data)).width for _, data in packed], widths)
                self.assertEqual([media for media, _ in packed], ["image/png", "image/jpeg", "image/jpeg"])

    @unittest.skipUnless(find_spec("numpy") and find_spec("PIL"), "needs numpy and Pillow")
    def test_bricks_are_set_further_apart_than_in_the_scan_and_joints_stay(self):
        import numpy as np  # noqa: PLC0415
        from PIL import Image  # noqa: PLC0415

        maps = importlib.import_module("material_library_maps")
        color = np.full((128, 128, 3), 150, np.uint8)
        height = np.zeros((128, 128), np.uint8)
        for left, brick in ((4, (150, 60, 40)), (68, (100, 40, 27))):
            color[8:120, left : left + 56] = brick
            height[8:120, left : left + 56] = 200
        spread, darkened = maps.spread_pieces(Image.fromarray(color), Image.fromarray(height), 4.0, 0.8)
        spread = np.asarray(spread).astype(int)
        self.assertGreater(spread[64, 32, 0], 160)
        self.assertLess(spread[64, 96, 0], 92)
        self.assertLess(darkened[64, 32], 0.0)
        self.assertGreater(darkened[64, 96], 0.0)
        self.assertAlmostEqual(spread[64, 0, 0], 150, delta=1)

    @unittest.skipUnless(find_spec("numpy") and find_spec("PIL"), "needs numpy and Pillow")
    def test_yellow_paint_gets_the_new_color_and_rust_stays(self):
        import numpy as np  # noqa: PLC0415
        from PIL import Image  # noqa: PLC0415

        maps = importlib.import_module("material_library_maps")
        scan = np.full((8, 8, 3), (190, 150, 60), np.uint8)
        scan[:, 4:] = (110, 50, 25)
        painted = np.asarray(maps.paint_over_yellow(Image.fromarray(scan), (0.06, 0.16, 0.12))).astype(int)
        self.assertGreater(painted[0, 0, 1], painted[0, 0, 0] + 30)
        self.assertLessEqual(abs(painted[0, 7] - scan[0, 7]).max(), 1)

    def test_showroom_has_a_camera_for_every_material(self):
        with tempfile.TemporaryDirectory() as directory, mock.patch.object(self.library, "SCENES", Path(directory)):
            self.library.write_scene("day", 14.3, self.library.day_lights())
            path = os.path.join(directory, "lookdev_day.scene.json")
            cameras = lookdev_capture.shot_cameras(path, directory)
        self.assertEqual(len(cameras), 2 * len(self.library.LIBRARY_BASES))


@unittest.skipUnless(find_spec("numpy") and find_spec("PIL"), "needs numpy and Pillow")
class SurfaceAgingTest(unittest.TestCase):
    """A 1 m wide, 1 m high metal plate whose upper half stands 5 cm out."""

    RECIPE = {
        "charts": [{"depth": [-0.5, 0.5], "handle": None, "right": [0.0, 1.0], "up": [0.0, 1.0], "view": "front"}],
        "models": {"plate": "painted"},
        "models_directory": "models",
        "occluders": [],
        "output": "materials/plate_aging.png",
        "width": 128,
    }

    def write_plate(self, directory):
        faces = (
            ([(0, 0.5, 0.05), (1, 0.5, 0.05), (1, 1, 0.05), (0, 1, 0.05)], (0, 0, 1)),
            ([(0, 0.5, 0), (1, 0.5, 0), (1, 0.5, 0.05), (0, 0.5, 0.05)], (0, -1, 0)),
            ([(0, 0, 0), (1, 0, 0), (1, 0.5, 0), (0, 0.5, 0)], (0, 0, 1)),
        )
        positions = [value for corners, _ in faces for corner in corners for value in corner]
        normals = [value for _, normal in faces for _ in range(4) for value in normal]
        indices = [4 * face + corner for face in range(3) for corner in (0, 1, 2, 0, 2, 3)]
        parts = [
            struct.pack("<36f", *positions),
            struct.pack("<36f", *normals),
            struct.pack("<24f", *([0.0] * 24)),
            struct.pack("<18H", *indices),
        ]
        views = [
            {"buffer": 0, "byteLength": len(part), "byteOffset": sum(map(len, parts[:index]))}
            for index, part in enumerate(parts)
        ]
        kinds = (("VEC3", 5126, 12), ("VEC3", 5126, 12), ("VEC2", 5126, 12), ("SCALAR", 5123, 18))
        document = {
            "accessors": [
                {"bufferView": index, "componentType": component, "count": count, "type": kind}
                for index, (kind, component, count) in enumerate(kinds)
            ],
            "bufferViews": views,
            "meshes": [{"primitives": [{"attributes": {"NORMAL": 1, "POSITION": 0, "TEXCOORD_1": 2}, "indices": 3}]}],
        }
        text = json.dumps(document).encode()
        text += b" " * (-len(text) % 4)
        binary = b"".join(parts)
        path = directory / "models" / "plate" / "plate.glb"
        path.parent.mkdir(parents=True)
        path.write_bytes(
            struct.pack("<4sIIII", b"glTF", 2, 28 + len(text) + len(binary), len(text), 0x4E4F534A)
            + text
            + struct.pack("<II", len(binary), 0x004E4942)
            + binary
        )
        return path

    def test_wear_starts_at_the_edge_and_a_second_bake_is_the_same(self):
        import numpy as np  # noqa: PLC0415
        from PIL import Image  # noqa: PLC0415

        baker = importlib.import_module("bake_surface_aging")
        mesh_module = importlib.import_module("surface_aging_mesh")
        with tempfile.TemporaryDirectory() as directory:
            content = Path(directory)
            model = self.write_plate(content)
            baker.bake(self.RECIPE, content)
            texture = content / self.RECIPE["output"]
            first = (model.read_bytes(), texture.read_bytes())
            baker.bake(self.RECIPE, content)
            self.assertEqual(first, (model.read_bytes(), texture.read_bytes()))
            order = np.asarray(Image.open(texture))[..., 0].astype(float)
            dirt = np.asarray(Image.open(texture))[..., 2]
            mesh = mesh_module.GlbMesh(model)
            coordinates = mesh.accessor(mesh.attributes["TEXCOORD_1"])
        self.assertGreater(order[62:64].mean(), order[20:44].mean() + 30.0)
        # Over half (188 in sRGB) is the damp foot: along the ground only.
        self.assertGreater(dirt[-1].min(), 188)
        self.assertLessEqual(dirt[:64].max(), 188)
        # The underside is unfolded onto the plate above it, 5 cm deep.
        self.assertAlmostEqual(float(coordinates[4, 1]), 0.45, delta=0.02)
        self.assertAlmostEqual(float(coordinates[7, 1]), 0.5, delta=0.02)

    def test_a_wearer_gets_the_layout_and_leaves_the_texture_alone(self):
        baker = importlib.import_module("bake_surface_aging")
        with tempfile.TemporaryDirectory() as directory:
            content = Path(directory)
            model = self.write_plate(content)
            wearer = content / "models" / "wearer" / "wearer.glb"
            wearer.parent.mkdir()
            wearer.write_bytes(model.read_bytes())
            baker.bake(self.RECIPE, content)
            texture = (content / self.RECIPE["output"]).read_bytes()
            baker.bake(self.RECIPE | {"wearers": ["wearer"]}, content)
            self.assertEqual(wearer.read_bytes(), model.read_bytes())
            self.assertEqual((content / self.RECIPE["output"]).read_bytes(), texture)


@unittest.skipUnless(find_spec("numpy") and find_spec("PIL"), "needs numpy and Pillow")
class PieceTonesTest(unittest.TestCase):
    def test_a_board_has_one_tone_and_boards_differ(self):
        import numpy as np  # noqa: PLC0415

        tones = importlib.import_module("surface_aging_mesh").piece_tones(np.array([0, 0, 1, 1, 2]), 0.5)
        self.assertTrue((tones[0] == tones[1]).all() and (tones[2] == tones[3]).all())
        self.assertGreater(np.ptp(tones[[0, 2, 4], 1]), 0.05)
        self.assertTrue(((tones >= 0.4) & (tones <= 1.0)).all())


class CityAlleyTest(unittest.TestCase):
    def test_kit_triangles_face_outward(self):
        for name, build in city_alley_kit.PARTS.items():
            for positions, normals, uvs, indices in build().primitives.values():
                self.assertEqual({len(positions)}, {len(normals), len(uvs)})
                for first in range(0, len(indices), 3):
                    a, b, c = (positions[index] for index in indices[first : first + 3])
                    face = city_alley_kit.cross(city_alley_kit.sub(b, a), city_alley_kit.sub(c, a))
                    normal = normals[indices[first]]
                    self.assertGreater(sum(x * y for x, y in zip(face, normal, strict=True)), 0.0, name)

    def test_euler_degrees_reads_back_the_rotation(self):
        for angles in ((20.0, -130.0, 45.0), (-60.0, 15.0, -170.0), (90.0, 25.0, 0.0), (0.0, 180.0, 0.0)):
            turn = fetch_city_alley.rotation_matrix(*angles)
            again = fetch_city_alley.rotation_matrix(*fetch_city_alley.euler_degrees(turn))
            for row, row_again in zip(turn, again, strict=True):
                for value, value_again in zip(row, row_again, strict=True):
                    self.assertAlmostEqual(value, value_again, places=6)

    def test_every_model_file_has_one_place_and_a_pin(self):
        for asset, model in fetch_city_alley.MODELS.items():
            names = [name for name, _, _ in model.downloads()]
            self.assertEqual(len(names), len(set(names)))
            self.assertIn(f"{asset}/{asset}_2k.gltf", names)
            for _, _, sha256 in model.downloads():
                self.assertRegex(sha256, "^[0-9a-f]{64}$")
        self.assertLessEqual(set(fetch_city_alley.MATERIAL_EDITS), set(fetch_city_alley.MODELS))


class LookDevCompareTest(unittest.TestCase):
    def test_page_lists_both_runs(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            for label, rgb in (("before", (10, 20, 30)), ("after", (12, 20, 30))):
                folder = os.path.join(temporary_directory, label)
                os.makedirs(folder)
                write_png(os.path.join(folder, "day_full.png"), rgb)
                manifest = {
                    "label": label,
                    "git": "abc",
                    "exe": "plana",
                    "width": 4,
                    "height": 2,
                    "patches": [],
                    "seconds": 1.0,
                    "images": [{"preset": "day", "shot": "full", "view": "Lit", "file": "day_full.png"}],
                }
                with open(os.path.join(folder, "manifest.json"), "w", encoding="utf-8") as handle:
                    json.dump(manifest, handle)
            out = os.path.join(temporary_directory, "page")
            subprocess.run(
                [
                    sys.executable,
                    "-B",
                    os.path.join(CAPTURE_DIRECTORY, "lookdev_compare.py"),
                    "--before",
                    os.path.join(temporary_directory, "before"),
                    "--after",
                    os.path.join(temporary_directory, "after"),
                    "--out",
                    out,
                ],
                check=True,
                capture_output=True,
            )
            with open(os.path.join(out, "index.html"), encoding="utf-8") as handle:
                page = handle.read()
            self.assertIn("<title>before vs after</title>", page)
            self.assertNotIn("__DATA__", page)
            self.assertTrue(os.path.isfile(os.path.join(out, "before", "day_full.png")))
            self.assertTrue(os.path.isfile(os.path.join(out, "after", "day_full.png")))


if __name__ == "__main__":
    unittest.main()
